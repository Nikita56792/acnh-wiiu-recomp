// Native Wii U Latte GX2 command buffer replay engine.
// Replays host-endian CmdRec lists recorded by cmdbuf.c with zero-copy MEM2 buffers,
// hardware endian swap, strict out-of-pass texture uploads, and real-Wii-U depth clear re-assertion.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "acnh_perf_hooks.h"
#include "acnh_render_trace.h"
#include "gx2/gx2_backend.h"

#ifndef GX2_PROF
#define GX2_PROF         0
#endif
#ifndef GX2_PROF_SUBDRAW
#define GX2_PROF_SUBDRAW 0
#endif
#ifndef CMD_NOP
#define CMD_NOP          ((uint32_t)CMD_COUNT + 1u)
#endif
#if GX2_PROF
typedef struct ProfPass {
    uint32_t rt_count, w, h, fmt, depth_only, draws;
    uint64_t ns;
} ProfPass;

static struct {
    uint64_t replay_ns, draw_total_ns, shader_ns, pretouch_ns, vp_ns;
    uint64_t fetch_ns, ff_ns, ubo_tex_ns, vbo_ns, gx2_draw_ns, barrier_ns, rt_ns;
    uint64_t cb1_ns, tex2d_ns, bind_tex_ns, ubo_inval_ns, zc_guard_ns;
    uint64_t ubo_coh_ns, ubo_cpy_ns, ubo_set_ns, ubo_gmem_ns;
    uint64_t lin_sync_ns, upd_ubo_ns, clear_ns, copy_b2t_ns, copy_t2t_ns, copy_b2b_ns;
    uint32_t submits, draws, depth_only_draws, barriers, ubo_updates, ff_binds;
    uint32_t copy_b2t_cnt, copy_t2t_cnt, copy_b2b_cnt, clear_cnt;
    uint32_t tex2d_hits, tex2d_misses, tex_binds, cb1_lookups;
    uint32_t ubo_zc_hits, ubo_coh_zc_hits, ubo_cache_hits, ubo_ring_misses, ubo_inval_calls, same_sp_hits, same_sp_misses;
    uint32_t ubo_gx2_calls, gmem_hits, gmem_misses, ubo_wraps;
    uint32_t throttled_draws, throttled_env_passes, throttled_shadow_passes, throttle_aliased;
    uint32_t ring_bytes_frame, frames;
    ProfPass  passes[32];
    uint32_t  npasses;
    ProfPass *last_pass;
} s_prof;

static inline uint64_t prof_now(void) { return wiiu_time_ns(); }

static void prof_record_pass(uint32_t rt_count, uint32_t w, uint32_t h,
                             uint32_t fmt, uint32_t depth_only, uint64_t dt) {
    ProfPass *lp = s_prof.last_pass;
    if (__builtin_expect(lp != NULL &&
                         lp->rt_count == rt_count && lp->w == w && lp->h == h &&
                         lp->fmt == fmt && lp->depth_only == depth_only, 1)) {
        lp->draws++; lp->ns += dt; return;
    }
    for (uint32_t i = 0; i < s_prof.npasses; i++) {
        ProfPass *p = &s_prof.passes[i];
        if (p->rt_count == rt_count && p->w == w && p->h == h &&
            p->fmt == fmt && p->depth_only == depth_only) {
            p->draws++; p->ns += dt; s_prof.last_pass = p; return;
        }
    }
    if (s_prof.npasses < 32u) {
        ProfPass *p = &s_prof.passes[s_prof.npasses++];
        p->rt_count = rt_count; p->w = w; p->h = h;
        p->fmt = fmt; p->depth_only = depth_only; p->draws = 1u; p->ns = dt;
        s_prof.last_pass = p;
    }
}

static void prof_on_frame_end(uint64_t frame_count) {
    s_prof.frames++;
    if ((frame_count % 60u) != 0u || s_prof.frames == 0u) return;
    float inv = 1e-6f / (float)s_prof.frames;
    float f   = (float)s_prof.frames;
    LOG("[prof] replay=%.1fms (draw=%.1f: sh=%.1f pret=%.1f vp=%.1f fetch=%.1f ff=%.1f ubo+tex=%.1f[coh=%.1f cpy=%.1f set=%.1f uinv=%.1f gmem=%.1f tex2d=%.1f btex=%.1f] vbo=%.1f gx2draw=%.1f | rt=%.1f zcg=%.1f | lsync=%.1f upd=%.1f(%u) clr=%.1f(%u) b2t=%.1f(%u) t2t=%.1f(%u) b2b=%.1f(%u) bar=%.1f(%u) sub=%u)\n",
        s_prof.replay_ns * inv, s_prof.draw_total_ns * inv,
        s_prof.shader_ns * inv, s_prof.pretouch_ns * inv, s_prof.vp_ns * inv,
        s_prof.fetch_ns * inv, s_prof.ff_ns * inv, s_prof.ubo_tex_ns * inv,
        s_prof.ubo_coh_ns * inv, s_prof.ubo_cpy_ns * inv, s_prof.ubo_set_ns * inv,
        s_prof.ubo_inval_ns * inv, s_prof.ubo_gmem_ns * inv, s_prof.tex2d_ns * inv, s_prof.bind_tex_ns * inv,
        s_prof.vbo_ns * inv, s_prof.gx2_draw_ns * inv,
        s_prof.rt_ns * inv, s_prof.zc_guard_ns * inv,
        s_prof.lin_sync_ns * inv, s_prof.upd_ubo_ns * inv, s_prof.ubo_updates / s_prof.frames,
        s_prof.clear_ns * inv, s_prof.clear_cnt / s_prof.frames,
        s_prof.copy_b2t_ns * inv, s_prof.copy_b2t_cnt / s_prof.frames,
        s_prof.copy_t2t_ns * inv, s_prof.copy_t2t_cnt / s_prof.frames,
        s_prof.copy_b2b_ns * inv, s_prof.copy_b2b_cnt / s_prof.frames,
        s_prof.barrier_ns * inv, s_prof.barriers / s_prof.frames,
        s_prof.submits / s_prof.frames);
    LOG("[prof] cnts/f: draws=%.0f(dep=%.0f) skip=%.0f(env=%.1f shd=%.2f ali=%u) sp=%u/%u ubo(zc=%u czc=%u ch=%u miss=%u uinv=%u set=%u) tex2d=%u/%u gmem=%u/%u btex=%.0f ring=%uK wraps=%.2f drs=%u%%\n",
        s_prof.draws / f, s_prof.depth_only_draws / f,
        s_prof.throttled_draws / f, s_prof.throttled_env_passes / f,
        s_prof.throttled_shadow_passes / f, s_prof.throttle_aliased,
        s_prof.same_sp_hits / s_prof.frames, s_prof.same_sp_misses / s_prof.frames,
        s_prof.ubo_zc_hits / s_prof.frames, s_prof.ubo_coh_zc_hits / s_prof.frames,
        s_prof.ubo_cache_hits / s_prof.frames, s_prof.ubo_ring_misses / s_prof.frames,
        s_prof.ubo_inval_calls / s_prof.frames, s_prof.ubo_gx2_calls / s_prof.frames,
        s_prof.tex2d_hits / s_prof.frames, s_prof.tex2d_misses / s_prof.frames,
        s_prof.gmem_hits / s_prof.frames, s_prof.gmem_misses / s_prof.frames,
        s_prof.tex_binds / f, (s_prof.ring_bytes_frame / s_prof.frames) >> 10,
        s_prof.ubo_wraps / f,
        (unsigned)(g_gx2.frame_drs_scale * 100.0f + 0.5f));
    for (uint32_t i = 0; i < s_prof.npasses; i++) {
        ProfPass *p = &s_prof.passes[i];
        LOG("[prof/pass] rt=%u %ux%u fmt=0x%x dep=%u : draws=%.0f time=%.1fms\n",
            p->rt_count, p->w, p->h, p->fmt, p->depth_only, p->draws / f, p->ns * inv);
    }
    memset(&s_prof, 0, sizeof s_prof);
}
#endif

// ================================================================== Replay pipeline state
#define RSCALE_CACHE_CAP 16u

typedef struct RscaleUboSlot {
    bool     used;
    uint64_t key_hash;
    float    sx;
    float    sy;
    uint32_t tex_mask;
    float    tex_dx[SHADER_PAK_MAX_TEX];
    float    tex_dy[SHADER_PAK_MAX_TEX];
    uint32_t tex_w[SHADER_PAK_MAX_TEX];
    uint32_t tex_h[SHADER_PAK_MAX_TEX];
    float   *buf;
} RscaleUboSlot;

typedef struct LastTexSlot {
    uint64_t       handle;       // 0 = invalid/cleared
    Gx2TexBackend *tb;           // backing texture when handle != 0
    uint32_t       tex_pool_gen; // even pool gen at bind time (or 0)
    uint32_t       smp_pool_gen; // even pool gen at bind time (or 0)
    uint32_t       surf_gen;
    uint32_t       view_gen;
    uint32_t       smp_gen;
} LastTexSlot;

typedef struct CleanAttrSlot {
    uint32_t page;
    uint32_t gen;
    uint32_t dgen;
    uint8_t  coh;
} CleanAttrSlot;

typedef struct ReplayState {
    NvnProgram    *program;
    uint32_t       bound_stages;

    NvnDescPool   *tex_pool;
    NvnDescPool   *smp_pool;

    // Render targets (value-snapshotted per slot so multi-slice MRTs on the same texture,
    // e.g. 8-MRT 3D ColorCorrection LUT / 6-MRT EnvMap / 2-MRT LightMap, never alias &b->cb!)
    NvnTexture     *rt_color[8];
    NvnTextureView  rt_cview[8];
    uint8_t         rt_has_cview[8];
    GX2ColorBuffer  bound_cb_val[8];
    GX2ColorBuffer *bound_cb[8];
    int             rt_count;

    NvnTexture     *rt_depth;
    NvnTextureView  rt_dview;
    uint8_t         rt_has_dview;
    GX2DepthBuffer  bound_db_val;
    GX2DepthBuffer *bound_db;
    bool           pass_throttled;
    bool           has_any_rt;           // cached (bound_db != NULL || any bound_cb[i] != NULL)
    bool           pass_drew_any;        // skips empty-pass CB/DB->TEX invalidates in gx2_replay_end_active_pass()
    bool           pass_cb_marked_dirty; // skips redundant RT cb_inval_dirty loop on draws 2..N of a pass
    bool           pass_db_marked_dirty; // skips redundant DB db_inval_dirty/db_needs_expand on draws 2..N
    bool           pass_rt_dirty_done;   // single-byte fast-skip when both CB & DB dirty marks are complete
    bool           pass_is_win_rt;       // cached (rt_color[0] && (rt_color[0]->flags & NVN_TEX_HOST_WINDOW))
    bool           pass_counted;         // true once g_gx2.frame_passes++ has been counted for this pass
    bool           pass_drs_applied;     // skips redundant full-MRT apply_current_rt_drs() loops per pass
    bool           targets_dirty;        // defers GX2SetColorBuffer/GX2SetDepthBuffer/viewport until first draw!

    // Viewport / scissor / depth range / active RT scale
    float          vp[4];
    int32_t        scissor[4];
    float          depth_range[2];
    bool           vp_valid;
    bool           scissor_valid;
    float          cur_rt_drs_x;     // DRS scale for current bound 3D scene RT (1.0 for UI/swapchain/shadow)
    float          cur_rt_drs_y;
    float          cur_rscale_x;
    float          cur_rscale_y;

    // Fixed-function state
    uint8_t        blend[8][8];
    uint32_t       channel_mask;
    uint32_t       cur_fs_omap_target;
    uint8_t        color_state[4];   // [0]=blendEnableMask [1]=logicOp [2]=alphaTest
    uint8_t        ds_state[8];
    uint8_t        poly_state[4];    // [0]=cull [1]=frontFace [2]=polyMode [3]=offsetEnables
    float          poly_offset[3];   // [0]=factor (slope) [1]=units (constant) [2]=clamp
    NvnMultisampleStateRec ms_state;
    float          blend_color[4];
    float          alpha_ref;
    uint8_t        stencil_ref[2], stencil_mask[2], stencil_val_mask[2];
    bool           prim_restart_en;
    uint32_t       prim_restart_idx;
    bool           render_enable;

    // Vertex input & bindings
    uint32_t              attribs[16];
    int                   nattrib;
    uint32_t              streams[16][2]; // [0]=stride, [1]=divisor
    int                   nstream;
    NvnBufRange           vbos[16];
    uint32_t              used_streams;
    uint32_t              eff_used_streams; // used_streams ? used_streams : 1u
    const StreamSwapInfo *cur_stream_swap;
    uint16_t              cur_swap_streams_mask;
    uint32_t              cur_stream_stride[16];
    uint64_t              cur_stream_swap_sig[16];

    // Stage resources (0=VS, 1=FS, 5=CS)
    NvnBufRange    ubos[6][SHADER_PAK_MAX_CBUFS];
    NvnBufRange    ssbos[6][16];
    uint16_t       ssbo_bound_mask[2];
    uint64_t       tex_handles[6][32];
    uint64_t       img_handles[6][8];

    // Copy strides
    uint64_t       copy_row_stride;
    uint64_t       copy_image_stride;

    // Triple-buffered UBO / cbuf-as-2D-texture staging ring (3 x 768 KiB = 2.25 MiB, 256-byte aligned;
    // shader UBO size clamping + persistent static tex2d cache + cross-submit gmem cache keep ring <= 350 KiB/f!)
    uint8_t       *ubo_ring;
    uint32_t       ubo_ring_half_cap;
    uint32_t       ubo_ring_half;
    uint32_t       ubo_ring_pos;
    uint32_t       ubo_ring_dirty_start;  // UINT32_MAX when clean; flushed ONCE before draw/wrap/flip
    uint32_t       ubo_ring_dirty_end;
    uint32_t       ubo_ring_dirty_modes;
    uint32_t       ubo_half_hwm[3];
    OSTime         ubo_half_ts[3];

    // Persistent 256B-aligned GPU helper buffers
    uint8_t       *zero_ubo;           // 256B zeroed UBO for unbound / stripped cbufs
    uint8_t       *zero_cb0;           // 2 KiB static zeroed CB0 when no SSBOs are bound
    uint8_t       *zero_cbuf_tex_buf;  // backing buffer for zero_cbuf_tex
    GX2Texture     zero_cbuf_tex;      // 256x1 UINT_R32_G32_B32_A32 zeroed texture
    float         *rscale_step_ubo[7]; // 7 static pre-flushed MEM2 RScale UBOs for 62.5%..100% fast-path
    RscaleUboSlot  rscale_cache[RSCALE_CACHE_CAP]; // 16-slot static MEM2 cache for DRS composite/post-proc
    uint32_t       rscale_cache_rr;
    uint8_t       *dummy_vbo;          // 256B zeroed VBO for attribute-less / missing streams
    GX2Texture    *default_tex;        // cached gx2_default_texture() (B1)
    GX2Sampler    *default_smp_lin;    // cached gx2_default_sampler(true) (B1)
    GX2Sampler    *default_smp_pt;     // cached gx2_default_sampler(false) (B1)

    // Per-draw GX2 state/shader deduplication & static SQ GPR cache
    uint32_t         dirty_flags;
    uint8_t          dirty_blend_mask;     // per-RT bitmask of blend targets needing GX2SetBlendControl
    bool             last_equal_slack;
    // HW-value dedup keys for bind_fixed_function_state() (B5; invalidated in gx2_replay_invalidate_state_cache)
    bool             last_hw_cmask_valid;
    uint32_t         last_hw_cmask;
    bool             last_hw_color_ctrl_valid;
    uint16_t         last_hw_color_ctrl;   // [8]=targetEnable, [7:0]=blend_mask
    bool             last_hw_bcolor_valid;
    float            last_hw_bcolor[4];
    bool             last_hw_atest_valid;
    uint8_t          last_hw_atest;        // 0=disabled, 1..7=NVN compare func
    float            last_hw_aref;
    bool             last_hw_ds_only_valid;
    uint32_t         last_hw_ds_only;      // packed (d_test | d_write<<1 | d_func<<2) when !s_test
    bool             last_hw_poly_valid;
    uint32_t         last_hw_poly;         // packed (ff | cull_front | cull_back | pm | po_en)
    bool             last_hw_po_valid;
    float            last_hw_po_units;
    float            last_hw_po_factor;
    float            last_hw_po_clamp;
    bool             last_hw_a2c_valid;
    uint8_t          last_hw_a2c;
    bool             last_hw_line_width_valid;
    float            last_hw_line_width;
    bool             last_hw_point_size_valid;
    float            last_hw_point_size;
    bool             last_hw_cb_valid[8];
    GX2ColorBuffer   last_hw_cb[8];
    bool             last_hw_db_valid;
    GX2DepthBuffer   last_hw_db;
    uint8_t          last_active_rt_mask;
    bool             last_has_depth;
    bool             last_has_stencil;
    uint32_t         last_rt_w;
    uint32_t         last_rt_h;
    float            last_rt_drs_x;
    float            last_rt_drs_y;
    GX2FetchShader  *last_fs;
    GX2VertexShader *last_vs;
    GX2PixelShader  *last_ps;
    int8_t           last_gpr_tier;        // 0=static(0x30/0xC8), 1=high-VS(0x50/0xA8, only if vs_gprs>48)
    uint32_t         last_win_origin;
    bool             vp_cached;
    float            last_vp[6];           // vx, vy, vw, vh, zn, zf
    bool             scissor_cached;
    uint32_t         last_scissor[4];      // sx, sy, sw, sh
    bool             prim_restart_cached;
    uint32_t         last_prim_restart_idx;
    bool             line_width_cached;
    float            last_line_width;
    bool             point_size_cached;
    float            last_point_size;
    // Cached VS SSBO/GMem layout + hash across draws when SSBO bindings are unchanged
    bool             ssbo_dirty;
    bool             cached_gmem_is_tex;
    uint32_t         cached_gmem_ssbo_mask;
    uint32_t         cached_gmem_total;
    uint32_t         cached_vs_ssbo_off[16];
    uint32_t         cached_vs_ssbo_sz[16];
    uint64_t         cached_gmem_hash;
    struct {
        const void *ptr;
        uint32_t    size;
        const void *guest_src;
        uint32_t    guest_sz;
        uint32_t    guest_dgen;
        bool        guest_coh;
    } last_ubo[2][16];
    struct {
        const void *ptr;
        uint32_t    size;
        uint32_t    stride;
        uint64_t    guest_addr;
        uint64_t    guest_size;
        uint64_t    swap_sig;
        uint32_t    dirty_gen;
        bool        is_coh;
    } last_vbo[16];
    const GX2Texture *last_tex[2][16];
    const GX2Sampler *last_smp[2][16];
    LastTexSlot       last_tex_slot[2][16]; // 32B/slot (1 Espresso cache line!)
    uint32_t          rt_bound_tex_mask[2]; // bit u set when last_tex[st][u] aliases an RT/gpu_owned image
    uint32_t          cur_sub_gen;
    uint32_t          cur_tex_pool_gen;
    uint32_t          cur_smp_pool_gen;
    uint32_t          cur_tex_pool_gen_even; // cur_tex_pool_gen if non-zero even, else 0xFFFFFFFFu
    uint32_t          cur_smp_pool_gen_even; // cur_smp_pool_gen if non-zero even, else 0xFFFFFFFFu
    NvnProgram       *last_resolved_prog;
    Gx2ShaderProg    *last_resolved_sp;
    uint32_t          last_resolved_origin;
    uint32_t          last_resolved_dmode;
    bool              last_resolved_depth_only;
    struct {
        const uint8_t *src;
        uint64_t       size;
        uint32_t       sub_gen;
        uint32_t       pool_gen;
        uint32_t       tex_w;
        uint32_t       max_tex_h;
        bool           is_host_be;
    } last_tex2d[2][16];
    const Gx2ShaderProg *last_bound_sp;
    uint32_t             last_bind_ring_gen;
    uint32_t             last_bind_tex2d_gen;
    uint32_t             dirty_ubo_mask[2];
    uint32_t             dirty_tex_mask[2];
    uint32_t             dirty_vbo_mask;
    uint64_t             last_ibo_addr;
    uint64_t             last_ibo_bytes;
    uint32_t             last_ibo_sub;
    CleanAttrSlot        clean_attr[128]; // 128-entry direct-mapped clean 64 KiB page cache (16B/slot = 1 cache line)
    float                last_rscale_x;
    float                last_rscale_y;
} ReplayState;

static ReplayState s_st;

#define DIRTY_FF_BLEND     (1u << 0)
#define DIRTY_FF_CMASK     (1u << 1)
#define DIRTY_FF_ATEST     (1u << 2)
#define DIRTY_FF_BCOLOR    (1u << 3)
#define DIRTY_FF_COLOR     (DIRTY_FF_BLEND | DIRTY_FF_CMASK | DIRTY_FF_ATEST | DIRTY_FF_BCOLOR)
#define DIRTY_FF_DS        (1u << 4)
#define DIRTY_FF_POLY      (1u << 5)
#define DIRTY_FF_MISC      (1u << 6)
#define DIRTY_FF_ALL       (DIRTY_FF_COLOR | DIRTY_FF_DS | DIRTY_FF_POLY | DIRTY_FF_MISC)
#define DIRTY_FETCH        (1u << 7)
#define DIRTY_VP_SCISSOR   (1u << 8)
#define DIRTY_SHADER_BIND  (1u << 9)
#define DIRTY_PRIM_RESTART (1u << 10)
#define UBO_RING_SLOTS     3u
#define UBO_RING_HALF_SIZE (1024u << 10)
#define UBO_RING_SIZE      (UBO_RING_SLOTS * UBO_RING_HALF_SIZE)

#define RSCALE_STEP_COUNT  7u
#define RSCALE_STEP_FULL   6u
static const float s_rscale_steps[RSCALE_STEP_COUNT] = { 0.625f, 0.6875f, 0.75f, 0.8125f, 0.875f, 0.9375f, 1.0f };
static bool    s_drs_halfres_unsafe = false;
static bool    g_any_rt_drs_active  = false;
static uint8_t s_drs_active_ttl     = 0u;

typedef struct Gx2ViewCache {
    uint32_t       entry_gen;
    uint32_t       surf_gen;
    Gx2TexBackend *tb;
    GX2Texture     tex;
} Gx2ViewCache;

// ---- 64-bit FNV-1a helpers (PPC32-portable, no __uint128_t)
static inline uint64_t fnv64_init(void) { return 0xcbf29ce484222325ull; }
static inline uint64_t fnv64_u32(uint64_t h, uint32_t v) {
    return (h ^ (uint64_t)v) * 0x100000001B3ull;
}
static inline uint64_t fnv64_u64(uint64_t h, uint64_t v) {
    h = (h ^ (v & 0xFFFFFFFFull)) * 0x100000001B3ull;
    return (h ^ (v >> 32)) * 0x100000001B3ull;
}

// ================================================================== Per-half-ring, fixed-slot tex2d pools & static GPU caches
// 1. Per-half-ring generation-stamped caches (cleared on flip, wrap, CPU mutation, and compute dispatch)
static uint32_t s_ring_cache_gen = 1u;
static uint32_t s_tex2d_pool_gen = 1u;
static uint32_t s_tex2d_nonce    = 0u;
static uint32_t s_tex2d_dirty_pool_mask = 0u;
static uint32_t s_tex2d_wrap_count      = 0u;

// Dedicated fixed-slot, fixed-height, double-buffered MEM2 tex2d pools:
//   - Eliminates Cemu Vulkan 131,072 TextureSamplers descriptor exhaustion (bounded fixed addresses).
//   - Every dynamic slot has +1 extra sentinel row at y = data_rows filled with a monotonic per-upload
//     nonce (defeats Cemu v2.6 _quickStochasticHash() false cache hits; invisible to all integer
//     texelFetch() cb*_tex / gmem_tex shaders).
//   - Precomputes GX2Texture regs ONCE at init via gx2_init_texture_regs_cpu_be() (zero per-draw GX2InitTextureRegs).
//
// Eager MEM2 byte breakdown (width=256 UINT_R32_G32_B32_A32 LINEAR_ALIGNED -> 4,096 B/row):
//   Tier-XS (<=    4 KiB,  1 data row  + 1 sentinel = 256x2  ):     8 KiB (    8,192 B)
//   Tier-S  (<=   16 KiB,  4 data rows + 1 sentinel = 256x5  ):    20 KiB (   20,480 B)
//   Tier-M  (<=   64 KiB, 16 data rows + 1 sentinel = 256x17 ):    68 KiB (   69,632 B)
//   Tier-L  (<=  256 KiB, 64 data rows + 1 sentinel = 256x65 ):   260 KiB (  266,240 B; lazy GMem only)
//   Tier-XL (<= 1024 KiB,256 data rows + 1 sentinel = 256x257): 1,028 KiB (1,052,672 B; lazy GMem only)
//
// Stage-separated double-buffered pools (2 ping-pong halves each; W27 HWM-trimmed -6.0 MiB MEM2!):
//   Measured 3,600-frame full-island HWM: cb0=0/32, fs=8/48,0/16,1/8, vs=57/96,0/36,0/12, gmem=1/32,0/20,0/8
//   s_cb0_tex2d_pool : 2 * ( 8*8K)                  =   128 KiB ->  16 fixed LatteTextureVk
//   s_fs_tex2d_pool  : 2 * (24*8K +  4*20K + 4*68K) = 1,088 KiB ->  64 fixed LatteTextureVk
//   s_vs_tex2d_pool  : 2 * (72*8K +  8*20K + 4*68K) = 2,016 KiB -> 168 fixed LatteTextureVk
//   s_gmem_tex2d_pool: 2 * (32*8K +  4*20K + 2*68K) =   944 KiB ->  76 eager LatteTextureVk
//                      + lazy 2*2*260K (1,040 KiB, 4 slots) / 2*2*1028K (4,112 KiB, 4 slots) if GMem > 64 KiB
//   TOTAL EAGER MEM2 = 4,176 KiB (4.08 MiB, saving 5.84 MiB native MEM2 with zero mid-frame wraps!)
enum {
    TEX2D_TIER_XS    = 0u,
    TEX2D_TIER_S     = 1u,
    TEX2D_TIER_M     = 2u,
    TEX2D_TIER_L     = 3u,
    TEX2D_TIER_XL    = 4u,
    TEX2D_TIER_COUNT = 5u
};

static const uint32_t s_tex2d_tier_data_rows[TEX2D_TIER_COUNT] = { 1u, 4u, 16u, 64u, 256u };
static uint32_t s_tex2d_wrap_by_tier[4][TEX2D_TIER_COUNT];

typedef struct Tex2dPoolSlot {
    uint8_t   *buf;                // 256B-aligned fixed MEM2 address (never freed until shutdown)
    uint32_t   img_sz;             // surface.imageSize from GX2CalcSurfaceSizeAndAlignment
    uint32_t   dst_row;            // pitch * 16 (4096 B for width=256 LINEAR_ALIGNED)
    uint32_t   data_rows;          // 1, 4, 16, 64, 256
    uint32_t   tex_h;              // data_rows + 1 (includes sentinel nonce row)
    uint32_t   tex_bytes;          // used_sz = min(tex_h * dst_row, img_sz)
    uint32_t   prev_written_bytes; // high-water mark of non-zero data bytes in [0..data_rows*dst_row)
    GX2Texture tex;                // precomputed ONCE at pool init via gx2_init_texture_regs_cpu_be()
} Tex2dPoolSlot;

typedef struct Tex2dPoolTier {
    uint32_t       data_rows;
    uint32_t       tex_h;
    uint32_t       cap_per_half;
    bool           lazy;
    bool           allocated;
    uint8_t       *half_mem[2];
    Tex2dPoolSlot *half_slots[2];
    uint32_t       cursor[2];
    uint32_t       peak_hwm;    // peak cursor per-half over the current telemetry window (A5)
    uint32_t       dirty_start; // UINT32_MAX when clean
    uint32_t       dirty_end;
} Tex2dPoolTier;

typedef struct Tex2dPool {
    const char    *name;
    Tex2dPoolTier  tiers[TEX2D_TIER_COUNT];
    uint32_t       cur_half;
    uint32_t       pool_bit;
    uint32_t       dirty_tier_mask;
    bool           half_touched[2];
    bool           half_needs_wait[2];
    OSTime         half_ts[2];
    uint32_t       cache_gen;
    uint32_t       wraps_frame;
    Tex2dPoolSlot *all_slots;
    uint32_t       all_slots_cnt;
} Tex2dPool;

#define CB0_POOL_XS_CAP    8u
#define FS_POOL_XS_CAP    24u
#define FS_POOL_S_CAP      4u
#define FS_POOL_M_CAP      4u
#define VS_POOL_XS_CAP    72u
#define VS_POOL_S_CAP      8u
#define VS_POOL_M_CAP      4u
#define GMEM_POOL_XS_CAP  32u
#define GMEM_POOL_S_CAP    4u
#define GMEM_POOL_M_CAP    2u
#define GMEM_POOL_L_CAP    2u
#define GMEM_POOL_XL_CAP   2u

#define CB0_POOL_TOTAL_SLOTS  (2u * CB0_POOL_XS_CAP)
#define FS_POOL_TOTAL_SLOTS   (2u * (FS_POOL_XS_CAP + FS_POOL_S_CAP + FS_POOL_M_CAP))
#define VS_POOL_TOTAL_SLOTS   (2u * (VS_POOL_XS_CAP + VS_POOL_S_CAP + VS_POOL_M_CAP))
#define GMEM_POOL_TOTAL_SLOTS (2u * (GMEM_POOL_XS_CAP + GMEM_POOL_S_CAP + GMEM_POOL_M_CAP + GMEM_POOL_L_CAP + GMEM_POOL_XL_CAP))

static Tex2dPoolSlot s_cb0_tex2d_slots[CB0_POOL_TOTAL_SLOTS];
static Tex2dPoolSlot s_fs_tex2d_slots[FS_POOL_TOTAL_SLOTS];
static Tex2dPoolSlot s_vs_tex2d_slots[VS_POOL_TOTAL_SLOTS];
static Tex2dPoolSlot s_gmem_tex2d_slots[GMEM_POOL_TOTAL_SLOTS];

static Tex2dPool s_cb0_tex2d_pool;
static Tex2dPool s_fs_tex2d_pool;
static Tex2dPool s_vs_tex2d_pool;
static Tex2dPool s_gmem_tex2d_pool;

static inline uint32_t tex2d_tier_for_size(uint32_t bytes) {
    if (bytes <= 4096u)   return TEX2D_TIER_XS;
    if (bytes <= 16384u)  return TEX2D_TIER_S;
    if (bytes <= 65536u)  return TEX2D_TIER_M;
    if (bytes <= 262144u) return TEX2D_TIER_L;
    return TEX2D_TIER_XL;
}

typedef struct RingTex2dCacheEntry {
    // Hot lookup fields packed into the first 32-byte Espresso cache line
    uint32_t       gen;
    const uint8_t *src;
    uint32_t       src_size;   // clamped <= tex_w * max_tex_h * 16 (<= 65536u for 256x16)
    Tex2dPoolSlot *slot;
    uint32_t       sub_gen;
    uint16_t       mut_gen;    // s_cur_mut_gen at insert/validation time
    uint16_t       tex_w;
    uint16_t       max_tex_h;
    bool           is_host_be;
    bool           is_coh;
    bool           is_guest;
    // Cold validation fields
    uint32_t       p0;         // first 4 KiB guest page (0xFFFFFFFFu if non-guest)
    uint32_t       p1;         // last 4 KiB guest page
    uint32_t       dirty_gen;  // guest dirty_gen at staging time (for !is_coh fast path)
    uint64_t       quick_hash;
} RingTex2dCacheEntry;

#define RING_TEX2D_SETS       128u
#define RING_TEX2D_WAYS       4u
#define RING_TEX2D_CACHE_CAP  (RING_TEX2D_SETS * RING_TEX2D_WAYS)
static RingTex2dCacheEntry s_stage_tex2d_cache[2][RING_TEX2D_CACHE_CAP];
static uint8_t             s_stage_tex2d_rr[2][RING_TEX2D_SETS];
// Precomputed GX2Surface layouts for immutable CB1 & zero_cbuf_tex (tex_w=256, tex_h=1..16)
static GX2Surface          s_tex2d_256_surf[16];
static bool                s_tex2d_256_ready = false;

typedef struct GmemRingCacheEntry {
    uint32_t       gen;
    uint32_t       sub_gen;
    uint64_t       hash;
    uint32_t       gmem_total;
    bool           is_tex;
    uint8_t        ssbo_cnt;
    uint16_t       mut_gen;
    uint16_t       ssbo_coh_mask;
    uint64_t       ssbo_addr[16];
    uint32_t       ssbo_off[16];
    uint32_t       ssbo_sz[16];
    uint32_t       ssbo_p0[16];
    uint32_t       ssbo_p1[16];
    uint32_t       ssbo_dirty_gen[16];
    uint32_t       ubo_sz;
    uint8_t       *ubo_ptr;
    Tex2dPoolSlot *tex_slot;
} GmemRingCacheEntry;

#define GMEM_RING_SETS      16u
#define GMEM_RING_WAYS      4u
#define GMEM_RING_CACHE_CAP (GMEM_RING_SETS * GMEM_RING_WAYS)
static GmemRingCacheEntry s_gmem_ring_cache[GMEM_RING_CACHE_CAP];
static uint8_t            s_gmem_ring_rr[GMEM_RING_SETS];

typedef struct Cb0RingCacheEntry {
    uint32_t       ubo_gen;
    uint32_t       tex_gen;
    uint64_t       hash;
    uint8_t       *ubo_ptr;
    Tex2dPoolSlot *tex_slot;
} Cb0RingCacheEntry;

#define CB0_RING_SETS      8u
#define CB0_RING_WAYS      4u
#define CB0_RING_CACHE_CAP (CB0_RING_SETS * CB0_RING_WAYS)
static Cb0RingCacheEntry s_cb0_ring_cache[CB0_RING_CACHE_CAP];
static uint8_t           s_cb0_ring_rr[CB0_RING_SETS];
static uint8_t           s_cb0_scratch[0x800];

typedef struct RingUboCacheEntry {
    const uint8_t *src;
    uint32_t       gen;
    uint32_t       src_size;   // clamped <= 65536u (exact GPU bind read range)
    uint32_t       sz;         // 256B-aligned GPU bind size (<= 65536u)
    uint8_t       *dst;
    uint32_t       sub_gen;
    uint32_t       p0;         // first 4 KiB guest page (0xFFFFFFFFu if non-guest)
    uint16_t       mut_gen;    // s_cur_mut_gen at insert/validation time
    uint16_t       p1_delta;   // last 4 KiB guest page offset from p0 (<= 16 for <= 64 KiB)
} RingUboCacheEntry;

// Fingerprint the COMPLETE payload (100% full-content exact, 4x unrolled for Espresso).
// Sampling 64 bytes of a large coherent block misses interior bone matrices, UI transforms
// and animated material parameters. Four independent 32-bit accumulators process 16 bytes
// per iteration without software 64-bit multiplies on PPC32, with exact 4B and 1B tails.
static __attribute__((noinline)) uint64_t ubo_content_hash(const uint8_t *src, uint64_t sz, bool swapped) {
    uint32_t n  = (uint32_t)sz;
    uint32_t h0 = 2166136261u ^ n;
    uint32_t h1 = 0x9e3779b9u + n;
    uint32_t h2 = 0x85ebca6bu ^ (n * 0x27d4eb2du);
    uint32_t h3 = 0xc2b2ae35u + (n ^ (n >> 16));
    uint32_t i  = 0u;
    if (!swapped) {
        for (; i + 16u <= n; i += 16u) {
            uint32_t v0, v1, v2, v3;
            memcpy(&v0, src + i +  0u, 4u);
            memcpy(&v1, src + i +  4u, 4u);
            memcpy(&v2, src + i +  8u, 4u);
            memcpy(&v3, src + i + 12u, 4u);
            h0 = (h0 ^ v0) * 16777619u;
            h1 = (((h1 << 5) | (h1 >> 27)) ^ v1) * 0x85ebca6bu;
            h2 = (h2 ^ v2) * 0x27d4eb2du;
            h3 = (((h3 << 7) | (h3 >> 25)) ^ v3) * 0x165667b1u;
        }
        for (; i + 4u <= n; i += 4u) {
            uint32_t v;
            memcpy(&v, src + i, 4u);
            h0 = (h0 ^ v) * 16777619u;
            h1 = (((h1 << 5) | (h1 >> 27)) ^ v) * 0x85ebca6bu;
        }
    } else {
        for (; i + 16u <= n; i += 16u) {
            uint32_t v0, v1, v2, v3;
            memcpy(&v0, src + i +  0u, 4u);
            memcpy(&v1, src + i +  4u, 4u);
            memcpy(&v2, src + i +  8u, 4u);
            memcpy(&v3, src + i + 12u, 4u);
            v0 = __builtin_bswap32(v0);
            v1 = __builtin_bswap32(v1);
            v2 = __builtin_bswap32(v2);
            v3 = __builtin_bswap32(v3);
            h0 = (h0 ^ v0) * 16777619u;
            h1 = (((h1 << 5) | (h1 >> 27)) ^ v1) * 0x85ebca6bu;
            h2 = (h2 ^ v2) * 0x27d4eb2du;
            h3 = (((h3 << 7) | (h3 >> 25)) ^ v3) * 0x165667b1u;
        }
        for (; i + 4u <= n; i += 4u) {
            uint32_t v;
            memcpy(&v, src + i, 4u);
            v = __builtin_bswap32(v);
            h0 = (h0 ^ v) * 16777619u;
            h1 = (((h1 << 5) | (h1 >> 27)) ^ v) * 0x85ebca6bu;
        }
    }
    // copy_le32_to_be32 leaves a partial trailing word unchanged.
    for (; i < n; i++) {
        uint32_t b = src[i];
        h0 = (h0 ^ b) * 16777619u;
        h1 = (h1 ^ b) * 0x85ebca6bu;
    }
    uint32_t a = h0 ^ ((h2 << 13) | (h2 >> 19));
    uint32_t b = h1 ^ ((h3 << 17) | (h3 >> 15));
    a = (a ^ (a >> 16)) * 0x85ebca6bu;
    b = (b ^ (b >> 16)) * 0xc2b2ae35u;
    a ^= b >> 13;
    b ^= a >> 11;
    uint64_t h = ((uint64_t)a << 32) | (uint64_t)b;
    return h ? h : 1ull;
}

static uint64_t ubo_quick_hash(const uint8_t *src, uint64_t sz) {
    return ubo_content_hash(src, sz, false);
}

static uint64_t ubo_quick_hash_bswap32(const uint8_t *src, uint64_t sz) {
    return ubo_content_hash(src, sz, true);
}

// Direct byte-exact compare between guest-LE src and BE-swapped dst (matching copy_le32_to_be32).
// Early-exits on the FIRST differing 32-bit word (or trailing byte) with ZERO hashing!
static inline bool buf_eq_bswap32(const uint8_t *le_src, const uint8_t *be_dst, uint32_t nbytes) {
    uint32_t nwords = nbytes >> 2;
    uint32_t i = 0u;
    for (; i + 4u <= nwords; i += 4u) {
        uint32_t s0, s1, s2, s3, d0, d1, d2, d3;
        memcpy(&s0, le_src + (i + 0u) * 4u, 4u);
        memcpy(&d0, be_dst + (i + 0u) * 4u, 4u);
        if (__builtin_bswap32(s0) != d0) return false;
        memcpy(&s1, le_src + (i + 1u) * 4u, 4u);
        memcpy(&d1, be_dst + (i + 1u) * 4u, 4u);
        if (__builtin_bswap32(s1) != d1) return false;
        memcpy(&s2, le_src + (i + 2u) * 4u, 4u);
        memcpy(&d2, be_dst + (i + 2u) * 4u, 4u);
        if (__builtin_bswap32(s2) != d2) return false;
        memcpy(&s3, le_src + (i + 3u) * 4u, 4u);
        memcpy(&d3, be_dst + (i + 3u) * 4u, 4u);
        if (__builtin_bswap32(s3) != d3) return false;
    }
    for (; i < nwords; i++) {
        uint32_t s, d;
        memcpy(&s, le_src + i * 4u, 4u);
        memcpy(&d, be_dst + i * 4u, 4u);
        if (__builtin_bswap32(s) != d) return false;
    }
    uint32_t done = nwords << 2;
    if (done < nbytes) {
        if (memcmp(le_src + done, be_dst + done, nbytes - done) != 0) return false;
    }
    return true;
}

#define RING_UBO_SETS       512u
#define RING_UBO_WAYS       4u
#define RING_UBO_CACHE_CAP  (RING_UBO_SETS * RING_UBO_WAYS)
static RingUboCacheEntry s_ring_ubo_cache[RING_UBO_CACHE_CAP];
static uint8_t           s_ring_ubo_rr[RING_UBO_SETS];

// Per-submit snapshot of acnh_perf_get_stats() (avoids 60x/frame calls in pass_throttle_evaluate/skipping_tex)
static AcnhPerfStats     s_sub_perf_st;

// Aliasing-safe temporal pass throttling for expensive low-frequency offscreen passes:
//   - Pinned persistent 768x768 fmt=0x32 shadow map (s_shadow_persist in MEM1):
//     15 Hz normal (1/2 frames), 10 Hz static camera (1/3 frames), immediate on camera cut!
//   - Square RGBA16F (0x29) 256..512 ActorEnvMapField passes: cadence 16 (~2 Hz) with
//     per-face / per-subpass time-slicing across frames (ZERO 1,230-draw spikes, full warmup!).
typedef struct PassThrottleEntry {
    bool     used;
    uint64_t addr;
    uint64_t size;
    uint32_t debug_id;
    uint32_t w, h, fmt;
    uint8_t  is_depth;
    uint8_t  aliased;
    uint8_t  cadence;
    uint32_t warmup_renders;
    uint64_t last_drawn_frame;
    uint64_t seen_frame;
    uint32_t frame_sub_seq;
    uint32_t max_subs;
} PassThrottleEntry;

#define PASS_THROTTLE_CAP 64u
static PassThrottleEntry s_pass_throttle[PASS_THROTTLE_CAP];
static uint32_t          s_pass_throttle_rr           = 0u;
static uint32_t          s_pass_throttle_active_count = 0u;
static uint32_t          s_pass_throttle_max_used     = 0u;

typedef struct ColorLutThrottleState {
    bool     active;
    bool     aliased;
    uint64_t addr;
    uint64_t size;
    uint64_t debug_id;
    uint32_t w, h, depth;
    uint32_t warmup_renders;
    uint64_t last_drawn_frame;
    uint64_t last_eval_frame;
    bool     skip_this_frame;
    bool     has_prev_hash;
    uint64_t prev_ubo_hash;
} ColorLutThrottleState;

static ColorLutThrottleState s_clut_throttle;

static bool clut_peek_fs_ubo_hash(const uint8_t *next_p, uint64_t *out_hash) {
    uint64_t ubo_addr[2] = { 0ull, 0ull };
    uint64_t ubo_sz[2]   = { 0ull, 0ull };
    const uint8_t *stk_p[2] = { next_p, NULL };
    const CmdRec  *stk_call = NULL;
    uint32_t       stk_sub_i = 0u, stk_sub_n = 0u;
    int            sp = 0;
    for (int step = 0; sp >= 0 && step < 128; step++) {
        const uint8_t *p = stk_p[sp];
        if (!p) { sp--; continue; }
        const CmdRec *r = (const CmdRec *)p;
        if (r->op == CMD_END) {
            if (sp == 1 && stk_call && stk_sub_i < stk_sub_n) {
                const uint64_t *sub = (const uint64_t *)stk_call->extra;
                stk_p[1] = (const uint8_t *)(uintptr_t)sub[stk_sub_i++];
                continue;
            }
            sp--;
            continue;
        }
        if (r->op == CMD_SET_RENDER_TARGETS ||
            r->op == CMD_DRAW_ARRAYS || r->op == CMD_DRAW_ELEMENTS ||
            r->op == CMD_DRAW_ARRAYS_INDIRECT || r->op == CMD_DRAW_ELEMENTS_INDIRECT) {
            break;
        }
        if (r->op == CMD_JUMP) {
            stk_p[sp] = (const uint8_t *)(uintptr_t)r->x[0];
            continue;
        }
        if (r->op == CMD_CALL) {
            if (r->size < sizeof(CmdRec)) break;
            stk_p[sp] = p + r->size;
            uint32_t n = (uint32_t)r->x[0];
            if (sp == 0 && n > 0u) {
                const uint64_t *sub = (const uint64_t *)r->extra;
                stk_call  = r;
                stk_sub_i = 1u;
                stk_sub_n = n;
                stk_p[1]  = (const uint8_t *)(uintptr_t)sub[0];
                sp        = 1;
                continue;
            }
            break;
        }
        // FS CB3 = NVN UBO slot 0, FS CB4 = NVN UBO slot 1
        if (r->op == CMD_BIND_UNIFORM_BUFFERS && (uint32_t)r->x[0] == 1u) {
            uint32_t first = (uint32_t)r->x[1];
            uint32_t count = (uint32_t)r->x[2];
            const NvnBufRange *br = (const NvnBufRange *)r->extra;
            for (uint32_t i = 0; i < count; i++) {
                uint32_t sl = first + i;
                if (sl < 2u && br[i].address >= GUEST_LO && br[i].size > 0ull &&
                    br[i].address < GUEST_HI) {
                    ubo_addr[sl] = br[i].address;
                    ubo_sz[sl]   = br[i].size;
                }
            }
            if (ubo_addr[0] && ubo_addr[1]) break;
        }
        if (r->size < sizeof(CmdRec)) break;
        stk_p[sp] = p + r->size;
    }
    for (int sl = 0; sl < 2; sl++) {
        if (!ubo_addr[sl] && s_st.ubos[1][sl].address >= GUEST_LO &&
            s_st.ubos[1][sl].size > 0ull && s_st.ubos[1][sl].address < GUEST_HI) {
            ubo_addr[sl] = s_st.ubos[1][sl].address;
            ubo_sz[sl]   = s_st.ubos[1][sl].size;
        }
    }
    if (!ubo_addr[0] && !ubo_addr[1]) return false;
    uint64_t h = fnv64_init();
    for (int sl = 0; sl < 2; sl++) {
        if (!ubo_addr[sl]) { h = fnv64_u32(h, 0u); continue; }
        uint64_t avail = GUEST_HI - ubo_addr[sl];
        uint32_t len   = (ubo_sz[sl] < 64ull) ? (uint32_t)ubo_sz[sl] : 64u;
        if ((uint64_t)len > avail) len = (uint32_t)avail;
        const uint8_t *src = (const uint8_t *)g_cptr(ubo_addr[sl]);
        h = fnv64_u32(h, (uint32_t)ubo_sz[sl]);
        uint32_t i = 0u;
        for (; i + 4u <= len; i += 4u) {
            uint32_t v; memcpy(&v, src + i, 4);
            h = fnv64_u32(h, v);
        }
        for (; i < len; i++) h = (h ^ src[i]) * 0x100000001B3ull;
    }
    *out_hash = h ? h : 1ull;
    return true;
}

typedef struct ShadowThrottleState {
    uint32_t warmup_renders;
    uint64_t last_drawn_frame;
    uint64_t last_eval_frame;
    bool     skip_this_frame;
    uint8_t  prev_ubo_64[64];
    bool     has_prev_ubo;
} ShadowThrottleState;

static ShadowThrottleState s_shadow_throttle;

static inline bool is_pinned_shadow_rt(const NvnTexture *d0) {
    return d0 && d0->format == 0x32u && d0->width == 768u && d0->height == 768u &&
           d0->target == 1u && d0->levels <= 1u && d0->layout.layers <= 1u;
}

static bool shadow_peek_vs_ubo_64(const uint8_t *next_p, uint8_t out_64[64]) {
    uint64_t ubo_addr = 0ull;
    // Scan ahead up to 128 records (peeking 1 level into CMD_CALL) for first VS UBO slot 0/1 (>= 64B)
    const uint8_t *stk_p[2] = { next_p, NULL };
    const CmdRec  *stk_call = NULL;
    uint32_t       stk_sub_i = 0u, stk_sub_n = 0u;
    int            sp = 0;
    for (int step = 0; sp >= 0 && step < 128; step++) {
        const uint8_t *p = stk_p[sp];
        if (!p) { sp--; continue; }
        const CmdRec *r = (const CmdRec *)p;
        if (r->op == CMD_END) {
            if (sp == 1 && stk_call && stk_sub_i < stk_sub_n) {
                const uint64_t *sub = (const uint64_t *)stk_call->extra;
                stk_p[1] = (const uint8_t *)(uintptr_t)sub[stk_sub_i++];
                continue;
            }
            sp--;
            continue;
        }
        if (r->op == CMD_SET_RENDER_TARGETS ||
            r->op == CMD_DRAW_ARRAYS || r->op == CMD_DRAW_ELEMENTS ||
            r->op == CMD_DRAW_ARRAYS_INDIRECT || r->op == CMD_DRAW_ELEMENTS_INDIRECT) {
            break;
        }
        if (r->op == CMD_JUMP) {
            stk_p[sp] = (const uint8_t *)(uintptr_t)r->x[0];
            continue;
        }
        if (r->op == CMD_CALL) {
            if (r->size < sizeof(CmdRec)) break;
            stk_p[sp] = p + r->size;
            uint32_t n = (uint32_t)r->x[0];
            if (sp == 0 && n > 0u) {
                const uint64_t *sub = (const uint64_t *)r->extra;
                stk_call  = r;
                stk_sub_i = 1u;
                stk_sub_n = n;
                stk_p[1]  = (const uint8_t *)(uintptr_t)sub[0];
                sp        = 1;
                continue;
            }
            break;
        }
        if (r->op == CMD_BIND_UNIFORM_BUFFERS && (uint32_t)r->x[0] == 0u) {
            uint32_t first = (uint32_t)r->x[1];
            uint32_t count = (uint32_t)r->x[2];
            const NvnBufRange *br = (const NvnBufRange *)r->extra;
            for (uint32_t i = 0; i < count; i++) {
                uint32_t sl = first + i;
                if (sl <= 1u && br[i].address >= GUEST_LO && br[i].size >= 64ull &&
                    br[i].address + 64ull <= GUEST_HI) {
                    ubo_addr = br[i].address;
                    if (sl == 0u) break;
                }
            }
            if (ubo_addr) break;
        }
        if (r->size < sizeof(CmdRec)) break;
        stk_p[sp] = p + r->size;
    }
    if (!ubo_addr) {
        if (s_st.ubos[0][0].address >= GUEST_LO && s_st.ubos[0][0].size >= 64ull &&
            s_st.ubos[0][0].address + 64ull <= GUEST_HI) {
            ubo_addr = s_st.ubos[0][0].address;
        } else if (s_st.ubos[0][1].address >= GUEST_LO && s_st.ubos[0][1].size >= 64ull &&
                   s_st.ubos[0][1].address + 64ull <= GUEST_HI) {
            ubo_addr = s_st.ubos[0][1].address;
        }
    }
    if (!ubo_addr) return false;
    memcpy(out_64, g_cptr(ubo_addr), 64u);
    return true;
}

static float shadow_ubo_max_diff(const uint8_t a[64], const uint8_t b[64]) {
    if (memcmp(a, b, 64u) == 0) return 0.0f;
    float max_d = 0.0f;
    for (uint32_t i = 0; i < 16u; i++) {
        uint32_t ua = le_ld32(a + i * 4u);
        uint32_t ub = le_ld32(b + i * 4u);
        float fa, fb;
        memcpy(&fa, &ua, 4);
        memcpy(&fb, &ub, 4);
        if (!isfinite(fa) || !isfinite(fb)) continue;
        float d = fabsf(fa - fb);
        if (d > max_d) max_d = d;
    }
    return max_d > 0.0f ? max_d : 0.001f;
}

static inline uint64_t rt_approx_bytes(const NvnTexture *t, bool is_depth) {
    uint32_t bpb = (t->layout.fmt && t->layout.fmt->bpb) ? t->layout.fmt->bpb : (is_depth ? 2u : 4u);
    uint64_t sz  = (uint64_t)t->width * (uint64_t)t->height * (uint64_t)bpb;
    return sz ? sz : 4096ull;
}

static void pass_throttle_note_rt(const NvnTexture *t, bool is_depth) {
    bool clut_watch = (s_clut_throttle.active && !s_clut_throttle.aliased);
    if (__builtin_expect(s_pass_throttle_active_count == 0u && !clut_watch, 1)) return;
    if (!t || !t->addr) return;
    // Pinned 768x768 D16 shadow map has its own persistent MEM1 surface independent of guest pool aliasing
    if (is_depth && is_pinned_shadow_rt(t)) return;
    uint64_t t_end = t->addr + rt_approx_bytes(t, is_depth);
    if (clut_watch) {
        if (!(t->addr == s_clut_throttle.addr && t->width == s_clut_throttle.w &&
              t->height == s_clut_throttle.h && t->format == 0x3Fu && !is_depth)) {
            if (s_clut_throttle.addr < t_end &&
                (s_clut_throttle.addr + s_clut_throttle.size) > t->addr) {
                s_clut_throttle.aliased = true;
#if GX2_PROF
                s_prof.throttle_aliased++;
#endif
            }
        }
    }
    if (s_pass_throttle_active_count == 0u) return;
    for (uint32_t i = 0; i < s_pass_throttle_max_used; i++) {
        PassThrottleEntry *e = &s_pass_throttle[i];
        if (!e->used || e->aliased) continue;
        if (e->addr == t->addr && e->w == t->width && e->h == t->height &&
            e->fmt == t->format && e->is_depth == (uint8_t)is_depth) {
            continue;
        }
        uint64_t e_end = e->addr + e->size;
        if (e->addr < t_end && e_end > t->addr) {
            e->aliased = 1u;
            if (s_pass_throttle_active_count > 0u) s_pass_throttle_active_count--;
#if GX2_PROF
            s_prof.throttle_aliased++;
#endif
        }
    }
}

static bool pass_throttle_is_skipping_tex(const NvnTexture *t, bool is_depth, const NvnTextureView *view) {
    if (!t) return false;
    uint64_t fc = g_gx2.frame_count;
    if (fc == 0ull) return false;
    if (!is_depth && s_clut_throttle.active && !s_clut_throttle.aliased &&
        s_clut_throttle.warmup_renders >= 4u &&
        t->debug_id == s_clut_throttle.debug_id &&
        s_clut_throttle.last_eval_frame == fc) {
        return s_clut_throttle.skip_this_frame;
    }
    // Object shadows follow animated geometry every rendered frame. A static light/view
    // matrix says nothing about moving casters; never discard depth clears or draws here.
    if (is_depth) return false;
#ifdef ACNH_PERF_HAS_WORLDAO
    if (!is_depth && s_sub_perf_st.worldao_skips > 0ull && t->format == 0x29u &&
        t->width == t->height && t->width >= 300u && t->width <= 512u) {
        return false;
    }
#endif
    if (!t->addr || s_pass_throttle_active_count == 0u) return false;
    for (uint32_t i = 0; i < s_pass_throttle_max_used; i++) {
        const PassThrottleEntry *e = &s_pass_throttle[i];
        if (e->used && !e->aliased && e->warmup_renders >= 8u && e->cadence > 1u &&
            e->addr == t->addr && e->w == t->width && e->h == t->height &&
            e->fmt == t->format && e->is_depth == (uint8_t)is_depth &&
            e->debug_id == t->debug_id) {
            if (!is_depth && e->cadence >= 16u && view && (view->setmask & 2u) && t->layout.layers > 1u) {
                uint32_t total_subs = (t->layout.layers > 6u) ? 6u : t->layout.layers;
                uint32_t sub = view->min_layer % total_subs;
                uint32_t slot_frame = (sub * 16u) / total_subs;
                return ((fc % 16ull) != (uint64_t)slot_frame);
            }
            return (e->last_drawn_frame < fc && (fc - e->last_drawn_frame) < (uint64_t)e->cadence);
        }
    }
    return false;
}

static bool pass_throttle_evaluate(const NvnRtRec *rt, int n, const uint8_t *next_p) {
    // First record every bound RT so any DynamicTextureAllocator overlap immediately marks aliased=1
    for (int i = 0; i < n; i++) {
        if (rt->tex[i]) pass_throttle_note_rt(rt->tex[i], false);
    }
    if (rt->depth) pass_throttle_note_rt(rt->depth, true);

    uint64_t fc = g_gx2.frame_count;

    // If CPU-side pass gating in acnh_perf_hooks already skips shadow/WorldAoMap before NVN recording,
    // never double-skip the active frames that CPU explicitly chose to emit!
#ifdef ACNH_PERF_HAS_WORLDAO
    bool cpu_gates_worldao = (s_sub_perf_st.worldao_skips > 0ull);
#else
    bool cpu_gates_worldao = false;
#endif

    // Preserve the dedicated shadow target, but do not decimate GPU depth passes.
    // CPU and GPU gates used different cadences and the GPU gate only inspected camera
    // matrices, so visible animated casters acquired stale, stepping shadows.
    if (n == 0 && rt->depth) {
        if (is_pinned_shadow_rt(rt->depth))
            (void)gx2_tex_ensure_depth_target(rt->depth, rt->has_dview ? &rt->dview : NULL);
        return false;
    }

    // 1b. 8-MRT ColorCorrection 3D LUT pass (n == 8 && rt->tex[0]->format == 0x3Fu):
    //     Verify non-aliased, warmup 4 frames, hash FS CB3/CB4 UBO (64B peek),
    //     skip when unchanged (cadence 8 safety refresh, instant refresh on UBO delta / scene change)!
    if (n == 8 && rt->tex[0] && rt->tex[0]->format == 0x3Fu &&
        !(rt->tex[0]->flags & NVN_TEX_HOST_WINDOW) && rt->tex[0]->addr) {
        const NvnTexture *c0 = rt->tex[0];
        uint32_t d_slices = (c0->depth > 1u) ? c0->depth : (c0->layout.layers > 1u ? c0->layout.layers : 1u);
        uint64_t lut_sz   = rt_approx_bytes(c0, false) * (uint64_t)d_slices;
        bool scene_reset  = (!s_clut_throttle.active ||
                             s_clut_throttle.debug_id != c0->debug_id ||
                             s_clut_throttle.addr     != c0->addr ||
                             s_clut_throttle.w        != c0->width ||
                             s_clut_throttle.h        != c0->height ||
                             s_clut_throttle.depth    != d_slices ||
                             (s_clut_throttle.last_eval_frame > 0ull && fc > s_clut_throttle.last_eval_frame + 2ull));
        if (scene_reset) {
            memset(&s_clut_throttle, 0, sizeof s_clut_throttle);
            s_clut_throttle.active   = true;
            s_clut_throttle.addr     = c0->addr;
            s_clut_throttle.size     = lut_sz;
            s_clut_throttle.debug_id = c0->debug_id;
            s_clut_throttle.w        = c0->width;
            s_clut_throttle.h        = c0->height;
            s_clut_throttle.depth    = d_slices;
        }
        if (s_clut_throttle.aliased) return false;
        // All 8-MRT slice batches of the 3D LUT in the same frame stay strictly atomic
        if (s_clut_throttle.last_eval_frame == fc) {
            return s_clut_throttle.skip_this_frame;
        }
        uint64_t cur_hash = 0ull;
        bool has_hash = clut_peek_fs_ubo_hash(next_p, &cur_hash);
        if (s_clut_throttle.warmup_renders < 4u || fc == 0ull) {
            s_clut_throttle.warmup_renders++;
            s_clut_throttle.last_drawn_frame = fc;
            s_clut_throttle.last_eval_frame  = fc;
            s_clut_throttle.skip_this_frame  = false;
            if (has_hash) {
                s_clut_throttle.prev_ubo_hash = cur_hash;
                s_clut_throttle.has_prev_hash = true;
            }
            return false;
        }
        bool ubo_changed = (has_hash && s_clut_throttle.has_prev_hash && cur_hash != s_clut_throttle.prev_ubo_hash);
        if (!ubo_changed && s_clut_throttle.last_drawn_frame < fc &&
            (fc - s_clut_throttle.last_drawn_frame) < 8ull) {
            s_clut_throttle.last_eval_frame = fc;
            s_clut_throttle.skip_this_frame = true;
            return true;
        }
        s_clut_throttle.last_drawn_frame = fc;
        s_clut_throttle.last_eval_frame  = fc;
        s_clut_throttle.skip_this_frame  = false;
        if (has_hash) {
            s_clut_throttle.prev_ubo_hash = cur_hash;
            s_clut_throttle.has_prev_hash = true;
        }
        return false;
    }

    const NvnTexture *target = NULL;
    uint32_t cadence = 0u;
    bool is_depth = false;
    bool is_envmap = false;

    if (n == 1 && rt->tex[0]) {
        const NvnTexture *c0 = rt->tex[0];
        // WorldAoMap (386x386 / 384x384 / 320x320 RGBA16F fmt=0x29):
        // Only GPU-throttled if CPU WorldAoMap gating is NOT active (never double-skip!).
        if (!cpu_gates_worldao && c0->format == 0x29u && c0->width == c0->height &&
            c0->width >= 300u && c0->width <= 512u &&
            !(c0->flags & NVN_TEX_HOST_WINDOW)) {
            target    = c0;
            cadence   = 16u; // ~2 Hz GPU fallback for 386x386 WorldAoMap (1,453 draws)
            is_envmap = true;
        }
    }
    if (!target || cadence <= 1u || !target->addr) return false;

    uint64_t t_size = rt_approx_bytes(target, is_depth);
    PassThrottleEntry *e = NULL;
    for (uint32_t i = 0; i < PASS_THROTTLE_CAP; i++) {
        if (s_pass_throttle[i].used &&
            s_pass_throttle[i].addr == target->addr &&
            s_pass_throttle[i].w == target->width &&
            s_pass_throttle[i].h == target->height &&
            s_pass_throttle[i].fmt == target->format &&
            s_pass_throttle[i].is_depth == (uint8_t)is_depth) {
            e = &s_pass_throttle[i];
            break;
        }
    }
    if (!e) {
        uint32_t pick = s_pass_throttle_rr++ & (PASS_THROTTLE_CAP - 1u);
        for (uint32_t i = 0; i < PASS_THROTTLE_CAP; i++) {
            if (!s_pass_throttle[i].used) { pick = i; break; }
        }
        e = &s_pass_throttle[pick];
        if (e->used && !e->aliased && s_pass_throttle_active_count > 0u) {
            s_pass_throttle_active_count--;
        }
        memset(e, 0, sizeof *e);
        e->used     = true;
        e->addr     = target->addr;
        e->size     = t_size;
        e->debug_id = target->debug_id;
        e->w        = target->width;
        e->h        = target->height;
        e->fmt      = target->format;
        e->is_depth = (uint8_t)is_depth;
        e->cadence  = (uint8_t)cadence;
        s_pass_throttle_active_count++;
        if (pick + 1u > s_pass_throttle_max_used) s_pass_throttle_max_used = pick + 1u;
    } else if (e->debug_id != target->debug_id) {
        // Newly created texture object at same address -> reset warmup for clean scene transition
        if (e->aliased) s_pass_throttle_active_count++;
        e->debug_id         = target->debug_id;
        e->size             = t_size;
        e->cadence          = (uint8_t)cadence;
        e->warmup_renders   = 0u;
        e->aliased          = 0u;
        e->last_drawn_frame = 0ull;
        e->seen_frame       = 0ull;
        e->frame_sub_seq    = 0u;
        e->max_subs         = 0u;
    }

    if (e->aliased) return false;

    // Track subpass index (cubemap min_layer or sequential per-frame subpasses 0..5)
    uint32_t sub = 0u;
    uint32_t total_subs = 1u;
    if (is_envmap) {
        if (rt->has_view[0] && (rt->views[0].setmask & 2u) && target->layout.layers > 1u) {
            total_subs = (target->layout.layers > 6u) ? 6u : target->layout.layers;
            sub        = rt->views[0].min_layer % total_subs;
        } else {
            if (e->seen_frame != fc) {
                e->seen_frame    = fc;
                e->frame_sub_seq = 0u;
            }
            sub = e->frame_sub_seq++;
            if (sub + 1u > e->max_subs && sub < 6u) e->max_subs = sub + 1u;
            total_subs = (e->max_subs > 1u) ? e->max_subs : 1u;
            if (sub >= total_subs) sub %= total_subs;
        }
    }

    // Initial warmup: render ALL faces/subpasses completely so reflections are never black!
    if (e->warmup_renders < 8u || fc == 0ull) {
        if (e->last_drawn_frame != fc) {
            e->warmup_renders++;
            e->last_drawn_frame = fc;
        }
        return false;
    }

    // Time-sliced envmap subpasses: spread total_subs (e.g. 6 faces) evenly across 16 frames
    // so at most 1 face (~200 draws) runs every ~2.7 frames instead of a 1,230-draw spike!
    if (is_envmap && total_subs > 1u) {
        uint32_t slot_frame = (sub * 16u) / total_subs;
        if ((fc % 16ull) != (uint64_t)slot_frame) {
#if GX2_PROF
            s_prof.throttled_env_passes++;
#endif
            return true;
        }
        e->last_drawn_frame = fc;
        return false;
    }

    // Only skip if we rendered this exact unaliased RT within the last (cadence - 1) frames
    if (e->last_drawn_frame < fc && (fc - e->last_drawn_frame) < (uint64_t)cadence) {
#if GX2_PROF
        if (is_depth) s_prof.throttled_shadow_passes++;
        else          s_prof.throttled_env_passes++;
#endif
        return true;
    }
    e->last_drawn_frame = fc;
    return false;
}

static inline void dirty_all_res_masks(void) {
    s_st.last_bound_sp     = NULL;
    s_st.dirty_ubo_mask[0] = 0xFFFFFFFFu;
    s_st.dirty_ubo_mask[1] = 0xFFFFFFFFu;
    s_st.dirty_tex_mask[0] = 0xFFFFFFFFu;
    s_st.dirty_tex_mask[1] = 0xFFFFFFFFu;
}

// Zero-copy MEM2 UBO occupancy bitmap (4 KiB guest pages, ~26.8 KiB):
// - s_zc_ubo_pages: pages bound zero-copy since last GPU drain
// Per-page CPU mutation generation (4 KiB guest pages, ~419 KiB):
// - s_page_mut_gen / s_cur_mut_gen: O(1) zero-scan invalidation for s_ring_ubo_cache & s_ring_tex2d_cache
#define ZC_PAGE_SHIFT     12u
#define ZC_PAGE_SIZE      (1u << ZC_PAGE_SHIFT)
#define ZC_MAX_PAGES      ((uint32_t)((GUEST_SIZE + ZC_PAGE_SIZE - 1ull) >> ZC_PAGE_SHIFT))
#define ZC_PAGE_WORDS     ((ZC_MAX_PAGES + 31u) >> 5)

static uint32_t s_zc_ubo_pages[ZC_PAGE_WORDS];
static uint16_t s_page_mut_gen[ZC_MAX_PAGES];
static uint16_t s_cur_mut_gen    = 1u;
static uint32_t s_attr_cache_gen = 1u;

static inline void clean_attr_cache_invalidate(void) {
    if (__builtin_expect(++s_attr_cache_gen == 0u, 0)) {
        memset(s_st.clean_attr, 0, sizeof s_st.clean_attr);
        s_attr_cache_gen = 1u;
    }
}

// Coalesced pending dirty range for consecutive CMD_UPDATE_UNIFORM_BUFFER records
static uint64_t s_upd_dirty_lo      = 0ull;
static uint64_t s_upd_dirty_hi      = 0ull;
static bool     s_upd_dirty_pending = false;

static __attribute__((noinline)) void upd_ubo_flush_dirty_slow(void) {
    s_upd_dirty_pending = false;
    uint64_t lo = s_upd_dirty_lo;
    uint64_t hi = s_upd_dirty_hi;
    s_upd_dirty_lo = 0ull;
    s_upd_dirty_hi = 0ull;
    if (hi > lo) {
        void *hp = g_ptr(lo);
        uint32_t fsz = (uint32_t)(hi - lo);
        if (g_gx2.initialized) {
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU |
                          GX2_INVALIDATE_MODE_UNIFORM_BLOCK |
                          GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER |
                          GX2_INVALIDATE_MODE_TEXTURE,
                          hp, fsz);
        } else {
            DCFlushRange(hp, fsz);
        }
    }
}

static inline void upd_ubo_flush_dirty(void) {
    if (__builtin_expect(!s_upd_dirty_pending, 1)) return;
    upd_ubo_flush_dirty_slow();
}

static void tex2d_pool_bump_gen(Tex2dPool *pool) {
    pool->cache_gen++;
    if (__builtin_expect(pool->cache_gen == 0u, 0)) {
        if (pool == &s_vs_tex2d_pool) {
            memset(s_stage_tex2d_cache[0], 0, sizeof s_stage_tex2d_cache[0]);
        } else if (pool == &s_fs_tex2d_pool) {
            memset(s_stage_tex2d_cache[1], 0, sizeof s_stage_tex2d_cache[1]);
        } else if (pool == &s_cb0_tex2d_pool) {
            for (uint32_t i = 0u; i < CB0_RING_CACHE_CAP; i++) {
                s_cb0_ring_cache[i].tex_gen  = 0u;
                s_cb0_ring_cache[i].tex_slot = NULL;
            }
        } else if (pool == &s_gmem_tex2d_pool) {
            for (uint32_t i = 0u; i < GMEM_RING_CACHE_CAP; i++) {
                if (s_gmem_ring_cache[i].is_tex) {
                    s_gmem_ring_cache[i].gen      = 0u;
                    s_gmem_ring_cache[i].tex_slot = NULL;
                }
            }
        }
        pool->cache_gen = 1u;
    }
}

static inline void tex2d_pools_invalidate_caches(void) {
    tex2d_pool_bump_gen(&s_cb0_tex2d_pool);
    tex2d_pool_bump_gen(&s_fs_tex2d_pool);
    tex2d_pool_bump_gen(&s_vs_tex2d_pool);
    tex2d_pool_bump_gen(&s_gmem_tex2d_pool);
    s_tex2d_pool_gen++;
    if (__builtin_expect(s_tex2d_pool_gen == 0u, 0)) s_tex2d_pool_gen = 1u;
}

static inline void ubo_ring_caches_invalidate(void) {
    s_ring_cache_gen++;
    if (s_ring_cache_gen == 0u) {
        for (uint32_t i = 0u; i < GMEM_RING_CACHE_CAP; i++) {
            if (!s_gmem_ring_cache[i].is_tex) {
                s_gmem_ring_cache[i].gen     = 0u;
                s_gmem_ring_cache[i].ubo_ptr = NULL;
            }
        }
        for (uint32_t i = 0u; i < CB0_RING_CACHE_CAP; i++) {
            s_cb0_ring_cache[i].ubo_gen = 0u;
            s_cb0_ring_cache[i].ubo_ptr = NULL;
        }
        memset(s_ring_ubo_cache, 0, sizeof s_ring_ubo_cache);
        s_ring_cache_gen = 1u;
    }
    s_st.dirty_vbo_mask = 0xFFFFu;
    s_st.ssbo_dirty     = true;
    dirty_all_res_masks();
}

static inline void ring_caches_invalidate(void) {
    ubo_ring_caches_invalidate();
    tex2d_pools_invalidate_caches();
}

// 2. Static immutable CB1 (k=1) TEX_FLAG cache in MEM2 (160 entries; covers all 112 CB1 TEX_FLAG shaders with zero eviction)
typedef struct Cb1TexCacheEntry {
    bool           used;
    const uint8_t *src;
    uint32_t       src_size;
    void          *mem2_buf;
    GX2Texture     tex;
} Cb1TexCacheEntry;

#define CB1_TEX_CACHE_CAP 160u
static Cb1TexCacheEntry s_cb1_tex_cache[CB1_TEX_CACHE_CAP];

// 2b. Compact persistent static TEX_FLAG cbuf cache in MEM2 (24 fixed quantized slots: 8 XS + 8 S + 8 M, <= 768 KiB):
//     Promotes guest TEX_FLAG cbufs verified unchanged across 2 frames (dirty_gen + quick_hash),
//     keeping static lookup/bone tables out of dynamic pools with zero copy_le32_to_be32!
//     Backing MEM2 slots + GX2Texture regs are allocated at most ONCE per slot and reused across
//     evictions (with a +1 sentinel nonce row) so Cemu never leaks fresh LatteTextureVk addresses.
typedef struct StaticTex2dEntry {
    bool           used;
    bool           is_host_be;
    const uint8_t *src;
    uint64_t       guest_addr;
    uint32_t       src_size;
    uint32_t       tex_w;
    uint32_t       max_tex_h;
    uint32_t       p0;
    uint32_t       p1;
    uint16_t       mut_gen;
    uint32_t       dirty_gen;
    uint32_t       sub_gen;
    uint64_t       quick_hash;
    uint64_t       last_used_frame;
    uint32_t       tier;
    uint32_t       data_rows;
    uint32_t       dst_row;
    uint32_t       img_sz;
    uint32_t       tex_bytes;
    void          *mem2_buf;
    GX2Texture     tex;
} StaticTex2dEntry;

typedef struct StaticTex2dCand {
    const uint8_t *src;
    uint32_t       eff_sz;
    uint32_t       tex_w;
    uint32_t       max_tex_h;
    bool           is_host_be;
    uint32_t       dirty_gen;
    uint64_t       quick_hash;
    uint64_t       last_frame;
    uint8_t        stable_frames;
} StaticTex2dCand;

#define STATIC_TEX2D_XS_CAP    96u
#define STATIC_TEX2D_S_CAP     16u
#define STATIC_TEX2D_M_CAP      8u
#define STATIC_TEX2D_TIERS      3u
#define STATIC_TEX2D_CAP       (STATIC_TEX2D_XS_CAP + STATIC_TEX2D_S_CAP + STATIC_TEX2D_M_CAP)
#define STATIC_TEX2D_HT_CAP   256u
#define STATIC_TEX2D_CAND_CAP 128u
static const uint32_t s_static_tex2d_tier_base[STATIC_TEX2D_TIERS] = {
    0u,
    STATIC_TEX2D_XS_CAP,
    STATIC_TEX2D_XS_CAP + STATIC_TEX2D_S_CAP,
};
static const uint32_t s_static_tex2d_tier_cap[STATIC_TEX2D_TIERS] = {
    STATIC_TEX2D_XS_CAP,
    STATIC_TEX2D_S_CAP,
    STATIC_TEX2D_M_CAP,
};
static StaticTex2dEntry s_static_tex2d_cache[STATIC_TEX2D_CAP];
static int16_t          s_static_tex2d_ht[STATIC_TEX2D_HT_CAP]; // -1 = empty, 0..119 = slot index
static StaticTex2dCand  s_tex2d_cand[STATIC_TEX2D_CAND_CAP];
static uint32_t         s_static_tex2d_bytes = 0u;
static uint32_t         s_static_tex2d_count = 0u;
static uint32_t         s_tex2d_cand_rr      = 0u;

static inline uint32_t static_tex2d_ht_hash(const uint8_t *src) {
    uintptr_t v = (uintptr_t)src;
    return (uint32_t)(((v >> 6) ^ (v >> 13)) & (STATIC_TEX2D_HT_CAP - 1u));
}

static inline void static_tex2d_ht_insert(const uint8_t *src, uint32_t slot) {
    uint32_t mask = STATIC_TEX2D_HT_CAP - 1u;
    uint32_t h    = static_tex2d_ht_hash(src);
    for (uint32_t probe = 0u; probe < STATIC_TEX2D_HT_CAP; probe++) {
        uint32_t pos = (h + probe) & mask;
        if (s_static_tex2d_ht[pos] < 0) {
            s_static_tex2d_ht[pos] = (int16_t)slot;
            return;
        }
    }
}

static void static_tex2d_ht_rebuild(void) {
    memset(s_static_tex2d_ht, -1, sizeof s_static_tex2d_ht);
    for (uint32_t i = 0u; i < STATIC_TEX2D_CAP; i++) {
        if (s_static_tex2d_cache[i].used && s_static_tex2d_cache[i].src) {
            static_tex2d_ht_insert(s_static_tex2d_cache[i].src, i);
        }
    }
}

// 3. Static & coherent BE-swapped VBO LRU cache in MEM2 (2048 slots, 32 MiB cap, 4096-bucket hash index)
typedef struct SwappedVboEntry {
    bool     used;
    bool     is_coh;
    uint64_t addr;
    uint64_t size;
    uint32_t stride;
    uint64_t swap_sig;
    uint32_t dirty_gen;
    uint64_t coh_hash;
    uint64_t checked_submit;
    uint32_t max_end;
    uint32_t alloc_sz;
    uint32_t lru_tick;
    uint16_t bucket;
    int16_t  next;
    uint8_t *buf;
} SwappedVboEntry;

#define VBO_CACHE_CAP        2048u
#define VBO_CACHE_HT_BUCKETS 4096u
#define VBO_CACHE_MAX_BYTES  (14u * 1024u * 1024u)
#define VBO_CACHE_MAX_SINGLE (8u * 1024u * 1024u)
static SwappedVboEntry s_vbo_cache[VBO_CACHE_CAP];
static int16_t         s_vbo_ht[VBO_CACHE_HT_BUCKETS];
static uint32_t        s_vbo_cache_bytes = 0u;
static uint32_t        s_vbo_lru_clock   = 0u;
static uint32_t        s_vbo_hits        = 0u;
static uint32_t        s_vbo_misses      = 0u;
static uint32_t        s_vbo_evicts      = 0u;
static uint32_t        s_last_swapped_vbo_dgen = 0u;
static bool            s_last_swapped_vbo_coh  = false;

// 4. Static U32 Index Buffer LRU cache in MEM2 (64 slots, 4 MiB cap)
typedef struct SwappedIboEntry {
    bool      used;
    bool      is_coh;
    uint64_t  addr;
    uint32_t  count;
    uint32_t  dirty_gen;
    uint64_t  coh_hash;
    uint64_t  checked_submit;
    uint32_t  alloc_sz;
    uint32_t  lru_tick;
    uint32_t *buf;
} SwappedIboEntry;

#define IBO_CACHE_CAP       64u
#define IBO_CACHE_MAX_BYTES (4u * 1024u * 1024u)
static SwappedIboEntry s_ibo_cache[IBO_CACHE_CAP];
static uint32_t        s_ibo_cache_bytes = 0u;
static uint32_t        s_ibo_lru_clock   = 0u;

// Hardware-fenced Zero-Copy Coherent UBO tracker (4 KiB packed state pages + 64 KiB aligned slab flush):
// Safely unlocks zero-copy direct binding for multi-buffered guest UBO rings (e.g. gsys 24 MiB ring)
// while keeping single-buffered/frame-reused UI rings (e.g. nw::lyt) permanently in ubo_ring!
// Packed uint32_t s_coh_zc_entry[COH_MAX_PAGES]: [state:3 | last_frame:29] (1 cacheline instead of 2)
// State per 4 KiB page: 0=unknown, 1=observed1 (probing), 2=verified_safe_zc, 3=banned (also replaces s_no_zc_pages!), 4/5=strikes, 6=verified_noncoh
// Per-slab 64 KiB s_coh_zc_flushed_slab[] avoids 256 KiB over-flushing while coalescing nearby UBO invalidates!
#define COH_PAGE_SHIFT         12u
#define COH_PAGE_SIZE          (1u << COH_PAGE_SHIFT)
#define COH_FLUSH_SHIFT        16u
#define COH_FLUSH_SIZE         (1u << COH_FLUSH_SHIFT)
#define COH_MAX_PAGES          ((uint32_t)((GUEST_SIZE + COH_PAGE_SIZE - 1ull) >> COH_PAGE_SHIFT))
#define COH_MAX_SLABS          ((uint32_t)((GUEST_SIZE + COH_FLUSH_SIZE - 1ull) >> COH_FLUSH_SHIFT))
#define COH_ENT_STATE(e)       ((e) >> 29)
#define COH_ENT_FRAME(e)       ((e) & 0x1FFFFFFFu)
#define COH_ENT_PACK(st, fr)   (((uint32_t)(st) << 29) | ((uint32_t)(fr) & 0x1FFFFFFFu))

static uint32_t s_coh_zc_entry[COH_MAX_PAGES];
static uint32_t s_coh_zc_flushed_slab[COH_MAX_SLABS];
static uint32_t s_coh_ban_min_p = 0xFFFFFFFFu;
static uint32_t s_coh_ban_max_p = 0u;
static uint32_t s_coh_sub_gen = 1u;
static uint32_t s_last_pool_change_gen = 0u;
static OSTime   s_frame_end_ts[4];
static OSTime   s_retired_ts_cache = 0;

// Per-submit 2,048-entry (1024x2-way) verified clean non-coherent UBO cache:
// repeat binds of static non-coherent (ga, sz) within the current submit skip
// gx2_guest_dirty_gen_at() + gx2_flush_guest_buffer_noncoh() completely (0 external calls, 0 lwsyncs).
#define NC_UBO_CACHE_SETS 1024u
#define NC_UBO_CACHE_WAYS 2u
typedef struct NcUboCacheEntry {
    uint64_t ga;
    uint32_t sz;
    uint32_t dgen;
    uint32_t sub_gen;
    uint16_t mut_gen;
} NcUboCacheEntry;
static NcUboCacheEntry s_nc_ubo_cache[NC_UBO_CACHE_SETS * NC_UBO_CACHE_WAYS];
static uint8_t         s_nc_ubo_rr[NC_UBO_CACHE_SETS];

static inline uint32_t nc_ubo_cache_set(uint64_t ga) {
    // src is 256-byte aligned; 32-bit Fibonacci hash of (ga >> 8) -> [0, 1023]
    return (((uint32_t)(ga >> 8)) * 0x9e3779b1u) >> 22;
}

static inline void coh_zc_mark_banned_page(uint32_t p) {
    s_coh_zc_entry[p] = COH_ENT_PACK(3u, 0u);
    if (p < s_coh_ban_min_p) s_coh_ban_min_p = p;
    if (p > s_coh_ban_max_p) s_coh_ban_max_p = p;
}

static __attribute__((noinline)) void coh_zc_reset_bans(void) {
    if (s_coh_ban_min_p > s_coh_ban_max_p || s_coh_ban_min_p >= COH_MAX_PAGES) return;
    uint32_t end = s_coh_ban_max_p;
    if (end >= COH_MAX_PAGES) end = COH_MAX_PAGES - 1u;
    for (uint32_t p = s_coh_ban_min_p; p <= end; p++) {
        if (COH_ENT_STATE(s_coh_zc_entry[p]) == 3u) {
            s_coh_zc_entry[p] = 0u;
        }
    }
    s_coh_ban_min_p = 0xFFFFFFFFu;
    s_coh_ban_max_p = 0u;
}

static inline uint32_t coh_cur_frame(void) {
    uint32_t f = (uint32_t)((g_gx2.frame_count + 1ull) & 0x1FFFFFFFu);
    return f ? f : 1u;
}

static inline bool coh_page_range(uint64_t ga, uint64_t size, uint32_t *out_p0, uint32_t *out_p1) {
    if (!size || ga < GUEST_LO || ga >= GUEST_HI) return false;
    uint64_t end = ga + size;
    if (end > GUEST_HI) end = GUEST_HI;
    if (end <= ga) return false;
    uint32_t p0 = (uint32_t)((ga - GUEST_LO) >> COH_PAGE_SHIFT);
    uint32_t p1 = (uint32_t)(((end - 1ull) - GUEST_LO) >> COH_PAGE_SHIFT);
    if (p1 >= COH_MAX_PAGES) p1 = COH_MAX_PAGES - 1u;
    *out_p0 = p0;
    *out_p1 = p1;
    return true;
}

static inline void coh_zc_ban_range(uint64_t ga, uint64_t size) {
    uint32_t p0, p1;
    if (!coh_page_range(ga, size, &p0, &p1)) return;
    for (uint32_t p = p0; p <= p1; p++) {
        coh_zc_mark_banned_page(p);
    }
}

static inline bool mut_gen_pages_clean(uint32_t p0, uint32_t p1, uint16_t mut_gen) {
    if (__builtin_expect(s_cur_mut_gen == mut_gen || p0 == 0xFFFFFFFFu, 1)) {
        return true;
    }
    if (__builtin_expect(p0 == p1, 1)) {
        return s_page_mut_gen[p0] <= mut_gen;
    }
    for (uint32_t p = p0; p <= p1; p++) {
        if (s_page_mut_gen[p] > mut_gen) return false;
    }
    return true;
}

static __attribute__((noinline)) bool coh_zc_try_bind(uint64_t ga, uint32_t sz, bool flush_now) {
    uint32_t p0, p1;
    if (!coh_page_range(ga, sz, &p0, &p1)) return false;
    uint32_t cur_f = coh_cur_frame();
    bool refreshed_retired_ts = false;
    bool all_safe = true;
    for (uint32_t p = p0; p <= p1; p++) {
        uint32_t ent = s_coh_zc_entry[p];
        uint32_t st  = COH_ENT_STATE(ent);
        if (st == 3u) { all_safe = false; continue; }
        uint32_t lf  = COH_ENT_FRAME(ent);
        if (lf != cur_f) {
            if (lf == 0u) {
                s_coh_zc_entry[p] = COH_ENT_PACK(1u, cur_f);
                all_safe = false;
            } else {
                uint32_t gap = (cur_f - lf) & 0x1FFFFFFFu;
                // Exact retirement condition: gap >= 3 OR (gap >= 2 AND Latte retired frame lf).
                // Uses per-submit s_retired_ts_cache, refreshing GX2GetRetiredTimeStamp() only on miss.
                bool retired = (gap >= 3u);
                if (!retired && gap >= 2u) {
                    OSTime need_ts = s_frame_end_ts[lf & 3u];
                    if (need_ts > 0) {
                        if (s_retired_ts_cache >= need_ts) {
                            retired = true;
                        } else if (!refreshed_retired_ts) {
                            s_retired_ts_cache = g_gx2.initialized ? GX2GetRetiredTimeStamp() : 0;
                            refreshed_retired_ts = true;
                            retired = (s_retired_ts_cache >= need_ts);
                        }
                    }
                }
                if (!retired) {
                    uint32_t next_st;
                    if (gap <= 1u) {
                        // 3-strike consecutive gap<=1 rule (4 -> 5 -> 3 permanently banned in 3 frames)
                        next_st = (st < 4u) ? 4u : ((st == 4u) ? 5u : 3u);
                    } else {
                        // gap >= 2 && !retired: fall back to ubo_ring for THIS frame WITHOUT banning!
                        next_st = 1u;
                    }
                    if (next_st == 3u) {
                        coh_zc_mark_banned_page(p);
                    } else {
                        s_coh_zc_entry[p] = COH_ENT_PACK(next_st, cur_f);
                    }
                    all_safe = false;
                } else {
                    s_coh_zc_entry[p] = COH_ENT_PACK(2u, cur_f); // Verified multi-buffered & hardware-retired!
                }
            }
        } else if (st != 2u) {
            all_safe = false;
        }
    }
    if (!all_safe) return false;
    if (flush_now && g_guest_arena && g_guest_arena_size) {
        // 64 KiB aligned slab flush clamped to [GUEST_LO, GUEST_LO + g_guest_arena_size):
        // emits ONE GX2Invalidate(CPU | UNIFORM_BLOCK) per 64 KiB slab per submit!
        uint64_t arena_hi = GUEST_LO + (uint64_t)g_guest_arena_size;
        if (arena_hi > GUEST_HI) arena_hi = GUEST_HI;
        uint64_t r_end = ga + (uint64_t)sz;
        if (r_end > arena_hi) r_end = arena_hi;
        if (r_end > ga) {
            uint32_t sl0 = (uint32_t)((ga - GUEST_LO) >> COH_FLUSH_SHIFT);
            uint32_t sl1 = (uint32_t)(((r_end - 1ull) - GUEST_LO) >> COH_FLUSH_SHIFT);
            if (sl1 >= COH_MAX_SLABS) sl1 = COH_MAX_SLABS - 1u;
            uint64_t flush_lo = ~0ull;
            uint64_t flush_hi = 0ull;
            for (uint32_t sl = sl0; sl <= sl1; sl++) {
                if (s_coh_zc_flushed_slab[sl] != s_coh_sub_gen) {
                    s_coh_zc_flushed_slab[sl] = s_coh_sub_gen;
                    uint64_t s_lo = GUEST_LO + ((uint64_t)sl << COH_FLUSH_SHIFT);
                    uint64_t s_hi = s_lo + COH_FLUSH_SIZE;
                    if (s_lo < GUEST_LO) s_lo = GUEST_LO;
                    if (s_hi > arena_hi) s_hi = arena_hi;
                    if (s_hi > s_lo) {
                        if (s_lo < flush_lo) flush_lo = s_lo;
                        if (s_hi > flush_hi) flush_hi = s_hi;
                    }
                }
            }
            if (flush_hi > flush_lo) {
#if GX2_PROF && GX2_PROF_SUBDRAW
                uint64_t _tui0 = prof_now();
#endif
                GX2Invalidate(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK,
                              g_ptr(flush_lo), (uint32_t)(flush_hi - flush_lo));
#if GX2_PROF
                s_prof.ubo_inval_calls++;
#if GX2_PROF_SUBDRAW
                s_prof.ubo_inval_ns += prof_now() - _tui0;
#endif
#endif
            }
        }
    }
    return true;
}

static inline void ubo_ring_mark_dirty(const uint8_t *dst, uint32_t sz, GX2InvalidateMode mode) {
    if (!s_st.ubo_ring || !dst || sz == 0u) return;
    const uint8_t *base = s_st.ubo_ring + (size_t)s_st.ubo_ring_half * s_st.ubo_ring_half_cap;
    if (dst < base || dst >= base + s_st.ubo_ring_half_cap) return;
    uint32_t off = (uint32_t)(dst - base);
    uint32_t end = off + sz;
    if (end > s_st.ubo_ring_half_cap) end = s_st.ubo_ring_half_cap;
    if (s_st.ubo_ring_dirty_start == 0xFFFFFFFFu) {
        s_st.ubo_ring_dirty_start = off;
        s_st.ubo_ring_dirty_end   = end;
    } else {
        if (off < s_st.ubo_ring_dirty_start) s_st.ubo_ring_dirty_start = off;
        if (end > s_st.ubo_ring_dirty_end)   s_st.ubo_ring_dirty_end   = end;
    }
    s_st.ubo_ring_dirty_modes |= (uint32_t)mode;
}

static inline void ubo_ring_flush_dirty(void) {
    if (s_st.ubo_ring_dirty_start == 0xFFFFFFFFu || !s_st.ubo_ring) return;
    uint32_t start = s_st.ubo_ring_dirty_start;
    uint32_t end   = s_st.ubo_ring_dirty_end;
    uint32_t modes = s_st.ubo_ring_dirty_modes;
    s_st.ubo_ring_dirty_start = 0xFFFFFFFFu;
    s_st.ubo_ring_dirty_end   = 0u;
    s_st.ubo_ring_dirty_modes = 0u;
    if (end > start && modes) {
        uint8_t *base = s_st.ubo_ring + (size_t)s_st.ubo_ring_half * s_st.ubo_ring_half_cap;
#if GX2_PROF && GX2_PROF_SUBDRAW
        uint64_t _tui0 = prof_now();
#endif
        if (g_gx2_is_real_wiiu) {
#ifdef __WIIU__
            // Real Wii U: half-ring flip/wrap already invalidated GPU caches for the previously
            // used range, and bump allocations never overwrite active bytes in the current half.
            // Flush CPU D-cache without a per-draw PM4 SURFACE_SYNC stall.
            // Use `sync`: strict Espresso store barrier AND supported by Cemu 2.6 JIT!
            DCFlushRangeNoSync(base + start, end - start);
            __asm__ __volatile__("sync" ::: "memory");
#endif
        } else {
            // Cemu 2.6: MUST emit GX2Invalidate(CPU | modes) to notify LatteBufferCache
            // (bare dcache flush skips Cemu's buffer-cache invalidation, causing stale/zero UBOs!).
            GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | modes), base + start, end - start);
        }
#if GX2_PROF
        s_prof.ubo_inval_calls++;
#if GX2_PROF_SUBDRAW
        s_prof.ubo_inval_ns += prof_now() - _tui0;
#endif
#endif
    }
}

static __attribute__((noinline)) void ubo_ring_flush_dirty_slow(void) {
    ubo_ring_flush_dirty();
}

static inline void ubo_ring_flush_dirty_fast(void) {
    if (__builtin_expect(s_st.ubo_ring_dirty_start == 0xFFFFFFFFu, 1)) return;
    ubo_ring_flush_dirty_slow();
}

static inline bool zc_page_range(uint64_t ga, uint64_t size, uint32_t *out_p0, uint32_t *out_p1) {
    if (!size || ga < GUEST_LO || ga >= GUEST_HI) return false;
    uint64_t end = ga + size;
    if (end > GUEST_HI) end = GUEST_HI;
    if (end <= ga) return false;
    uint32_t p0 = (uint32_t)((ga - GUEST_LO) >> ZC_PAGE_SHIFT);
    uint32_t p1 = (uint32_t)(((end - 1ull) - GUEST_LO) >> ZC_PAGE_SHIFT);
    if (p1 >= ZC_MAX_PAGES) p1 = ZC_MAX_PAGES - 1u;
    *out_p0 = p0;
    *out_p1 = p1;
    return true;
}

static inline bool zc_pages_any(const uint32_t *bm, uint64_t ga, uint64_t size) {
    uint32_t p0, p1;
    if (!zc_page_range(ga, size, &p0, &p1)) return false;
    if (__builtin_expect(p0 == p1, 1)) {
        return (bm[p0 >> 5] & (1u << (p0 & 31u))) != 0u;
    }
    for (uint32_t p = p0; p <= p1; p++) {
        if ((bm[p >> 5] & (1u << (p & 31u))) != 0u) return true;
    }
    return false;
}

static inline void zc_pages_set(uint32_t *bm, uint64_t ga, uint64_t size) {
    uint32_t p0, p1;
    if (!zc_page_range(ga, size, &p0, &p1)) return;
    if (__builtin_expect(p0 == p1, 1)) {
        bm[p0 >> 5] |= (1u << (p0 & 31u));
        return;
    }
    for (uint32_t p = p0; p <= p1; p++) {
        bm[p >> 5] |= (1u << (p & 31u));
    }
}

static __attribute__((noinline)) void invalidate_last_tex_ptr(const GX2Texture *tex) {
    if (!tex) return;
    for (int st = 0; st < 2; st++) {
        for (int u = 0; u < 16; u++) {
            if (s_st.last_tex[st][u] == tex) {
                s_st.last_tex[st][u]             = NULL;
                s_st.last_tex_slot[st][u].handle = 0ull;
                s_st.last_tex_slot[st][u].tb     = NULL;
                s_st.last_tex2d[st][u].src       = NULL;
                s_st.rt_bound_tex_mask[st]      &= ~(1u << u);
            }
        }
    }
}

static void static_tex2d_evict_slot(uint32_t idx) {
    StaticTex2dEntry *e = &s_static_tex2d_cache[idx];
    if (!e->used) return;
    invalidate_last_tex_ptr(&e->tex);
    // Keep fixed quantized MEM2 backing + precomputed GX2Texture regs intact for reuse
    // (freed only in gx2_replay_shutdown()) so Cemu never leaks fresh LatteTextureVk addresses!
    if (s_static_tex2d_count > 0u) s_static_tex2d_count--;
    e->used = false;
    e->src  = NULL;
    static_tex2d_ht_rebuild();
}

static void static_tex2d_evict_all(void) {
    if (s_static_tex2d_count > 0u) {
        for (uint32_t i = 0u; i < STATIC_TEX2D_CAP; i++) {
            StaticTex2dEntry *e = &s_static_tex2d_cache[i];
            if (e->used) {
                invalidate_last_tex_ptr(&e->tex);
                e->used = false;
                e->src  = NULL;
            }
        }
        s_static_tex2d_count = 0u;
    }
    memset(s_static_tex2d_ht, -1, sizeof s_static_tex2d_ht);
    memset(s_tex2d_cand, 0, sizeof s_tex2d_cand);
    s_tex2d_cand_rr = 0u;
}

// Cross-frame direct-mapped caches for resolved texture pool IDs (512 entries) and sampler pool IDs (128 entries):
// eliminates 3 lwsync barriers + cross-TU gx2_sampler_get_or_create() on repeated binds across draws & frames!
#define TEX_ID_CACHE_CAP      512u
#define SMP_RESOLVE_CACHE_CAP 128u

typedef struct TexIdCacheEntry {
    uint32_t           gen;
    uint32_t           pool_gen;
    const NvnDescPool *pool;
    uint32_t           tex_id;
    uint32_t           vgen;
    uint32_t           surf_gen;
    const GX2Texture  *gtex;
    Gx2TexBackend     *tb;
    bool               is_r32f;
} TexIdCacheEntry;

typedef struct SmpResolveCacheEntry {
    uint32_t           gen;
    uint32_t           pool_gen;
    const NvnDescPool *pool;
    uint32_t           smp_id;
    uint32_t           sgen;
    GX2Sampler        *gs;
    GX2Sampler        *gs_point;
} SmpResolveCacheEntry;

static TexIdCacheEntry      s_tex_id_cache[TEX_ID_CACHE_CAP];
static uint32_t             s_tex_id_cache_gen = 1u;
static SmpResolveCacheEntry s_smp_resolve_cache[SMP_RESOLVE_CACHE_CAP];
static uint32_t             s_smp_cache_gen = 1u;
static bool                 s_last_smp_low_aniso = false;

static inline void tex_id_cache_invalidate(void) {
    if (__builtin_expect(++s_tex_id_cache_gen == 0u, 0)) {
        memset(s_tex_id_cache, 0, sizeof s_tex_id_cache);
        s_tex_id_cache_gen = 1u;
    }
}

static inline void smp_resolve_cache_invalidate(void) {
    if (__builtin_expect(++s_smp_cache_gen == 0u, 0)) {
        memset(s_smp_resolve_cache, 0, sizeof s_smp_resolve_cache);
        s_smp_cache_gen = 1u;
    }
}

void gx2_replay_forget_tex(const GX2Texture *tex) {
    tex_id_cache_invalidate();
    invalidate_last_tex_ptr(tex);
    if (tex && tex->surface.image) {
        const void *img = tex->surface.image;
        for (int i = 0; i < 8; i++) {
            if (s_st.last_hw_cb_valid[i] && s_st.last_hw_cb[i].surface.image == img) {
                s_st.last_hw_cb_valid[i] = false;
            }
        }
        if (s_st.last_hw_db_valid && s_st.last_hw_db.surface.image == img) {
            s_st.last_hw_db_valid = false;
        }
    }
    dirty_all_res_masks();
}

void gx2_replay_forget_sampler(const GX2Sampler *smp) {
    smp_resolve_cache_invalidate();
    if (!smp) return;
    for (int st = 0; st < 2; st++) {
        for (int u = 0; u < 16; u++) {
            if (s_st.last_smp[st][u] == smp) {
                s_st.last_smp[st][u]             = NULL;
                s_st.last_tex_slot[st][u].handle = 0ull;
            }
        }
    }
    dirty_all_res_masks();
}

void gx2_replay_forget_program(const NvnProgram *prog) {
    if (!prog) return;
    if (s_st.program == prog) {
        s_st.program      = NULL;
        s_st.bound_stages = 0u;
    }
    if (s_st.last_resolved_prog == prog) {
        s_st.last_resolved_prog = NULL;
        s_st.last_resolved_sp   = NULL;
    }
}

void gx2_replay_forget_shader_prog(const Gx2ShaderProg *sp) {
    if (!sp) return;
    if (s_st.last_bound_sp == sp) {
        s_st.last_bound_sp = NULL;
        s_st.dirty_flags  |= DIRTY_SHADER_BIND;
        dirty_all_res_masks();
    }
    if (s_st.last_resolved_sp == sp) {
        s_st.last_resolved_prog = NULL;
        s_st.last_resolved_sp   = NULL;
    }
    if (sp->vs && s_st.last_vs == sp->vs) { s_st.last_vs = NULL; s_st.dirty_flags |= DIRTY_SHADER_BIND; }
    if (sp->ps && s_st.last_ps == sp->ps) { s_st.last_ps = NULL; s_st.dirty_flags |= DIRTY_SHADER_BIND; }
}

void gx2_replay_mark_targets_dirty(void) {
    s_st.targets_dirty = true;
}

// O(1) zero-scan surgical range invalidation for CMD_UPDATE_UNIFORM_BUFFER / CLEAR_BUFFER / COPY_BUFFER:
// stamps per-4KiB-page s_page_mut_gen[p] instead of scanning s_ring_ubo_cache / s_ring_tex2d_cache,
// and preserves s_st.last_bound_sp via surgical dirty_ubo_mask[st] unless an active SSBO or tex2d cbuf overlapped!
static __attribute__((noinline)) void zc_guard_cpu_mutation(uint64_t ga, uint64_t size) {
#if GX2_PROF && GX2_PROF_SUBDRAW
    uint64_t _tz0 = prof_now();
#endif
    clean_attr_cache_invalidate();
    bool need_drain = false;
    uint32_t p0, p1;
    if (__builtin_expect(coh_page_range(ga, size, &p0, &p1), 1)) {
        // 1. O(1) ring-cache invalidation + single-pass drain check & 4 KiB page ban
        if (__builtin_expect(++s_cur_mut_gen == 0u, 0)) {
            memset(s_page_mut_gen, 0, sizeof s_page_mut_gen);
            ring_caches_invalidate();
            static_tex2d_evict_all();
            memset(s_st.last_ubo,   0, sizeof s_st.last_ubo);
            memset(s_st.last_tex2d, 0, sizeof s_st.last_tex2d);
            s_cur_mut_gen = 1u;
        }
        uint16_t mut_gen = s_cur_mut_gen;
        uint32_t cur_f   = coh_cur_frame();
        uint32_t prev_f  = (cur_f > 1u) ? (cur_f - 1u) : 0x1FFFFFFFu;
        for (uint32_t p = p0; p <= p1; p++) {
            s_page_mut_gen[p] = mut_gen;
            if (!need_drain) {
                if ((s_zc_ubo_pages[p >> 5] & (1u << (p & 31u))) != 0u) {
                    need_drain = true;
                } else {
                    uint32_t ent = s_coh_zc_entry[p];
                    if (COH_ENT_STATE(ent) == 2u) {
                        uint32_t lf = COH_ENT_FRAME(ent);
                        if (lf == cur_f || lf == prev_f) {
                            need_drain = true;
                        }
                    }
                }
            }
            coh_zc_mark_banned_page(p);
        }

        uint64_t g_end = ga + size;
        bool need_full_res_dirty = false;

        // 2. Active UBO / tex2d dedup & surgical dirty_ubo_mask (runs ~28x/frame -> tiny scan!)
        {
            uintptr_t lo = (uintptr_t)g_cptr(ga);
            uintptr_t hi = lo + (uintptr_t)size;
            for (int st = 0; st < 2; st++) {
                for (int sl = 0; sl < 16; sl++) {
                    if (s_st.last_ubo[st][sl].guest_src) {
                        uintptr_t elo = (uintptr_t)s_st.last_ubo[st][sl].guest_src;
                        uintptr_t ehi = elo + (uintptr_t)s_st.last_ubo[st][sl].size;
                        if (elo < hi && ehi > lo) {
                            s_st.last_ubo[st][sl].ptr       = NULL;
                            s_st.last_ubo[st][sl].guest_src = NULL;
                            s_st.last_ubo[st][sl].guest_sz  = 0u;
                        }
                    }
                    if (s_st.last_tex2d[st][sl].src) {
                        uintptr_t elo = (uintptr_t)s_st.last_tex2d[st][sl].src;
                        uint64_t  tsz = s_st.last_tex2d[st][sl].size;
                        if (tsz > 65536ull) tsz = 65536ull;
                        uintptr_t ehi = elo + (uintptr_t)tsz;
                        if (elo < hi && ehi > lo) {
                            s_st.last_tex2d[st][sl].src = NULL;
                            s_st.last_tex[st][sl]       = NULL;
                            need_full_res_dirty         = true;
                        }
                    }
                }
                uint32_t dirty_u = 0u;
                for (int u = 0; u < SHADER_PAK_MAX_CBUFS; u++) {
                    NvnBufRange br = s_st.ubos[st][u];
                    if (br.address && br.size) {
                        uint64_t usz = (br.size > 65536ull) ? 65536ull : br.size;
                        if (br.address < g_end && br.address + usz > ga) {
                            dirty_u |= (1u << u);
                        }
                    }
                }
                if (dirty_u) s_st.dirty_ubo_mask[st] |= dirty_u;
            }
        }

        // 3. Active SSBOs (zero iterations when ssbo_bound_mask[st] == 0)
        if ((s_st.ssbo_bound_mask[0] | s_st.ssbo_bound_mask[1]) != 0u) {
            for (int st = 0; st < 2; st++) {
                uint32_t sm = s_st.ssbo_bound_mask[st];
                while (sm) {
                    int sb = __builtin_ctz(sm);
                    sm &= sm - 1u;
                    NvnBufRange br = s_st.ssbos[st][sb];
                    if (br.address && br.size && br.address < g_end && br.address + br.size > ga) {
                        need_full_res_dirty = true;
                        s_st.ssbo_dirty     = true;
                        for (uint32_t gi = 0; gi < GMEM_RING_CACHE_CAP; gi++) {
                            GmemRingCacheEntry *ge = &s_gmem_ring_cache[gi];
                            uint32_t want_gen = ge->is_tex ? s_gmem_tex2d_pool.cache_gen : s_ring_cache_gen;
                            if (ge->gen != want_gen) continue;
                            for (uint32_t k = 0u; k < ge->ssbo_cnt; k++) {
                                if (ge->ssbo_p0[k] != 0xFFFFFFFFu && ge->ssbo_p0[k] <= p1 && ge->ssbo_p1[k] >= p0) {
                                    if (ge->is_tex && ge->tex_slot) {
                                        invalidate_last_tex_ptr(&ge->tex_slot->tex);
                                    }
                                    ge->gen = 0u;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        }
        if (need_full_res_dirty) dirty_all_res_masks();

        // 4. Active VBOs (runs ~28x/frame -> tiny 16-slot scan!)
        for (int s = 0; s < 16; s++) {
            if ((s_st.last_vbo[s].guest_addr &&
                 s_st.last_vbo[s].guest_addr < g_end &&
                 s_st.last_vbo[s].guest_addr + s_st.last_vbo[s].guest_size > ga) ||
                (s_st.vbos[s].address && s_st.vbos[s].size &&
                 s_st.vbos[s].address < g_end &&
                 s_st.vbos[s].address + s_st.vbos[s].size > ga)) {
                s_st.last_vbo[s].ptr        = NULL;
                s_st.last_vbo[s].guest_addr = 0ull;
                s_st.dirty_vbo_mask        |= (1u << s);
            }
        }

        // 5. Last bound IBO
        if (s_st.last_ibo_addr &&
            s_st.last_ibo_addr < g_end &&
            s_st.last_ibo_addr + s_st.last_ibo_bytes > ga) {
            s_st.last_ibo_addr = 0ull;
        }
    } else {
        ring_caches_invalidate();
        memset(s_st.last_ubo, 0, sizeof s_st.last_ubo);
        memset(s_st.last_vbo, 0, sizeof s_st.last_vbo);
        memset(s_st.last_tex, 0, sizeof s_st.last_tex);
        memset(s_st.last_smp, 0, sizeof s_st.last_smp);
        memset(s_st.last_tex_slot, 0, sizeof s_st.last_tex_slot);
        s_st.rt_bound_tex_mask[0] = 0u;
        s_st.rt_bound_tex_mask[1] = 0u;
        memset(s_st.last_tex2d, 0, sizeof s_st.last_tex2d);
        s_st.dirty_vbo_mask = 0xFFFFu;
        s_st.last_ibo_addr  = 0ull;
    }
    if (need_drain) {
        gx2_drain_completed();
        memset(s_zc_ubo_pages, 0, sizeof s_zc_ubo_pages);
    }
#if GX2_PROF && GX2_PROF_SUBDRAW
    s_prof.zc_guard_ns += prof_now() - _tz0;
#endif
}

void gx2_replay_invalidate_state_cache(void) {
    s_st.dirty_flags              = DIRTY_FF_ALL | DIRTY_FETCH | DIRTY_VP_SCISSOR | DIRTY_SHADER_BIND | DIRTY_PRIM_RESTART;
    s_st.dirty_blend_mask         = 0xFFu;
    s_st.last_hw_cmask_valid      = false;
    s_st.last_hw_color_ctrl_valid = false;
    s_st.last_hw_bcolor_valid     = false;
    s_st.last_hw_atest_valid      = false;
    s_st.last_hw_ds_only_valid    = false;
    s_st.last_hw_poly_valid       = false;
    s_st.last_hw_po_valid         = false;
    s_st.last_hw_a2c_valid        = false;
    s_st.last_hw_line_width_valid = false;
    s_st.last_hw_point_size_valid = false;
    memset(s_st.last_hw_cb_valid, 0, sizeof s_st.last_hw_cb_valid);
    s_st.last_hw_db_valid    = false;
    s_st.last_fs             = NULL;
    s_st.last_vs             = NULL;
    s_st.last_ps             = NULL;
    s_st.last_gpr_tier       = -1;
    s_st.vp_cached           = false;
    s_st.scissor_cached      = false;
    s_st.prim_restart_cached = false;
    s_st.line_width_cached   = false;
    s_st.point_size_cached   = false;
    memset(s_st.last_ubo, 0, sizeof s_st.last_ubo);
    memset(s_st.last_vbo, 0, sizeof s_st.last_vbo);
    memset(s_st.last_tex, 0, sizeof s_st.last_tex);
    memset(s_st.last_smp, 0, sizeof s_st.last_smp);
    memset(s_st.last_tex_slot, 0, sizeof s_st.last_tex_slot);
    s_st.rt_bound_tex_mask[0] = 0u;
    s_st.rt_bound_tex_mask[1] = 0u;
    memset(s_st.last_tex2d, 0, sizeof s_st.last_tex2d);
    s_st.last_resolved_prog = NULL;
    s_st.last_resolved_sp   = NULL;
    s_st.dirty_vbo_mask = 0xFFFFu;
    dirty_all_res_masks();
}

// Controlled A/B switch, read once at replay initialization. A leading1 opts
// into immutable guest UBO snapshots; absent/0 preserves the regular fast paths.
static bool s_force_guest_ubo_snapshot;
static bool s_force_draw_serial;
static bool s_gfx_snapshot_config_read;
static void read_gfx_snapshot_config(void) {
    if (s_gfx_snapshot_config_read) return;
    s_gfx_snapshot_config_read = true;
    FILE *serial = fopen("/vol/external01/acnh_gfx_draw_serial.txt", "rb");
    if (serial) { s_force_draw_serial = fgetc(serial) == '1'; fclose(serial); }
    LOG("[gx2/diag] serial_gpu_draw=%u\n", (unsigned)s_force_draw_serial);
    FILE *f = fopen("/vol/external01/acnh_gfx_snapshot.txt", "rb");
    if (f) {
        s_force_guest_ubo_snapshot = (fgetc(f) == '1');
        fclose(f);
    }
    LOG("[gx2/diag] guest_ubo_snapshot=%u (SD acnh_gfx_snapshot.txt)\n",
        (unsigned)s_force_guest_ubo_snapshot);
}

static __attribute__((noinline)) void diag_wait_after_draw_slow(void) {
    GX2Flush();
    gx2_drain_completed();
    OSTime ts = GX2GetLastSubmittedTimeStamp();
    if (GX2GetRetiredTimeStamp() < ts) GX2WaitTimeStamp(ts);
}

static inline void diag_wait_after_draw(void) {
    if (__builtin_expect(s_force_draw_serial, 0)) {
        diag_wait_after_draw_slow();
    }
}

static bool tex2d_pool_init_tier(Tex2dPool *pool, uint32_t tier_idx) {
    Tex2dPoolTier *t = &pool->tiers[tier_idx];
    if (t->allocated) return true;
    if (t->cap_per_half == 0u) return false;

    GX2Surface surf;
    memset(&surf, 0, sizeof surf);
    surf.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
    surf.width     = 256u;
    surf.height    = t->tex_h;
    surf.depth     = 1u;
    surf.mipLevels = 1u;
    surf.format    = GX2_SURFACE_FORMAT_UINT_R32_G32_B32_A32;
    surf.aa        = GX2_AA_MODE1X;
    surf.use       = GX2_SURFACE_USE_TEXTURE;
    surf.tileMode  = GX2_TILE_MODE_LINEAR_ALIGNED;
    GX2CalcSurfaceSizeAndAlignment(&surf);

    uint32_t img_sz  = surf.imageSize;
    uint32_t align   = surf.alignment ? surf.alignment : 256u;
    if (align < 256u) align = 256u;
    uint32_t stride  = (img_sz + align - 1u) & ~(align - 1u);
    uint32_t dst_row = (surf.pitch >= 256u ? surf.pitch : 256u) << 4;
    uint32_t used_sz = t->tex_h * dst_row;
    if (used_sz > img_sz) used_sz = img_sz;

    uint32_t half_bytes = stride * t->cap_per_half;
    for (uint32_t h = 0u; h < 2u; h++) {
        uint8_t *mem = (uint8_t *)wiiu_mem2_alloc(half_bytes, align);
        if (!mem) {
            if (h == 1u) {
                wiiu_mem2_free(t->half_mem[0]);
                t->half_mem[0] = NULL;
            }
            return false;
        }
        memset(mem, 0, half_bytes);
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, mem, half_bytes);
        t->half_mem[h] = mem;
        for (uint32_t i = 0u; i < t->cap_per_half; i++) {
            Tex2dPoolSlot *slot = &t->half_slots[h][i];
            memset(slot, 0, sizeof *slot);
            slot->buf                = mem + (size_t)i * stride;
            slot->img_sz             = img_sz;
            slot->dst_row            = dst_row;
            slot->data_rows          = t->data_rows;
            slot->tex_h              = t->tex_h;
            slot->tex_bytes          = used_sz;
            slot->tex.surface        = surf;
            slot->tex.surface.image  = slot->buf;
            slot->tex.viewFirstMip   = 0u;
            slot->tex.viewNumMips    = 1u;
            slot->tex.viewFirstSlice = 0u;
            slot->tex.viewNumSlices  = 1u;
            slot->tex.compMap        = GX2_COMP_MAP(GX2_SQ_SEL_R, GX2_SQ_SEL_G, GX2_SQ_SEL_B, GX2_SQ_SEL_A);
            gx2_init_texture_regs_tex2d(&slot->tex);
        }
        t->cursor[h] = 0u;
    }
    t->allocated = true;
    return true;
}

static void tex2d_pool_setup(Tex2dPool *pool, const char *name,
                             Tex2dPoolSlot *slot_storage, uint32_t total_slots,
                             const uint32_t caps[TEX2D_TIER_COUNT],
                             const bool lazy[TEX2D_TIER_COUNT]) {
    memset(pool, 0, sizeof *pool);
    memset(slot_storage, 0, sizeof(Tex2dPoolSlot) * total_slots);
    pool->name            = name;
    pool->cur_half        = 0u;
    pool->pool_bit        = (pool == &s_cb0_tex2d_pool) ? (1u << 0)
                          : (pool == &s_fs_tex2d_pool)  ? (1u << 1)
                          : (pool == &s_vs_tex2d_pool)  ? (1u << 2)
                                                        : (1u << 3);
    pool->dirty_tier_mask = 0u;
    pool->cache_gen       = 1u;
    pool->all_slots       = slot_storage;
    pool->all_slots_cnt   = total_slots;

    uint32_t off = 0u;
    for (uint32_t ti = 0u; ti < TEX2D_TIER_COUNT; ti++) {
        Tex2dPoolTier *t = &pool->tiers[ti];
        t->data_rows    = s_tex2d_tier_data_rows[ti];
        t->tex_h        = g_gx2_is_real_wiiu ? t->data_rows : (t->data_rows + 1u);
        t->cap_per_half = caps[ti];
        t->lazy         = lazy[ti];
        t->dirty_start  = 0xFFFFFFFFu;
        t->dirty_end    = 0u;
        if (caps[ti] > 0u) {
            t->half_slots[0] = &slot_storage[off];
            off += caps[ti];
            t->half_slots[1] = &slot_storage[off];
            off += caps[ti];
            if (!t->lazy) {
                tex2d_pool_init_tier(pool, ti);
            }
        }
    }
}

static void tex2d_pools_init(void) {
    static const uint32_t cb0_caps[TEX2D_TIER_COUNT]  = { CB0_POOL_XS_CAP, 0u, 0u, 0u, 0u };
    static const bool     no_lazy[TEX2D_TIER_COUNT]   = { false, false, false, false, false };
    static const uint32_t fs_caps[TEX2D_TIER_COUNT]   = { FS_POOL_XS_CAP, FS_POOL_S_CAP, FS_POOL_M_CAP, 0u, 0u };
    static const uint32_t vs_caps[TEX2D_TIER_COUNT]   = { VS_POOL_XS_CAP, VS_POOL_S_CAP, VS_POOL_M_CAP, 0u, 0u };
    static const uint32_t gmem_caps[TEX2D_TIER_COUNT] = { GMEM_POOL_XS_CAP, GMEM_POOL_S_CAP, GMEM_POOL_M_CAP, GMEM_POOL_L_CAP, GMEM_POOL_XL_CAP };
    static const bool     gmem_lazy[TEX2D_TIER_COUNT] = { false, false, false, true, true };

    s_tex2d_pool_gen        = 1u;
    s_tex2d_dirty_pool_mask = 0u;
    s_tex2d_wrap_count      = 0u;
    memset(s_tex2d_wrap_by_tier, 0, sizeof s_tex2d_wrap_by_tier);
    tex2d_pool_setup(&s_cb0_tex2d_pool,  "cb0",  s_cb0_tex2d_slots,  CB0_POOL_TOTAL_SLOTS,  cb0_caps,  no_lazy);
    tex2d_pool_setup(&s_fs_tex2d_pool,   "fs",   s_fs_tex2d_slots,   FS_POOL_TOTAL_SLOTS,   fs_caps,   no_lazy);
    tex2d_pool_setup(&s_vs_tex2d_pool,   "vs",   s_vs_tex2d_slots,   VS_POOL_TOTAL_SLOTS,   vs_caps,   no_lazy);
    tex2d_pool_setup(&s_gmem_tex2d_pool, "gmem", s_gmem_tex2d_slots, GMEM_POOL_TOTAL_SLOTS, gmem_caps, gmem_lazy);
}

static void tex2d_pools_shutdown(void) {
    Tex2dPool *pools[4] = {
        &s_cb0_tex2d_pool, &s_fs_tex2d_pool, &s_vs_tex2d_pool, &s_gmem_tex2d_pool
    };
    for (uint32_t pi = 0u; pi < 4u; pi++) {
        Tex2dPool *p = pools[pi];
        for (uint32_t ti = 0u; ti < TEX2D_TIER_COUNT; ti++) {
            wiiu_mem2_free(p->tiers[ti].half_mem[0]);
            wiiu_mem2_free(p->tiers[ti].half_mem[1]);
        }
        memset(p, 0, sizeof *p);
    }
    s_tex2d_dirty_pool_mask = 0u;
}

static inline void tex2d_pool_mark_dirty(Tex2dPool *pool, uint32_t tier_idx, const Tex2dPoolSlot *slot) {
    if (!pool || !slot || tier_idx >= TEX2D_TIER_COUNT) return;
    Tex2dPoolTier *t = &pool->tiers[tier_idx];
    uint8_t *base = t->half_mem[pool->cur_half];
    if (!base || slot->buf < base) return;
    uint32_t off = (uint32_t)(slot->buf - base);
    uint32_t end = off + slot->tex_bytes;
    if (t->dirty_start == 0xFFFFFFFFu) {
        t->dirty_start = off;
        t->dirty_end   = end;
    } else {
        if (off < t->dirty_start) t->dirty_start = off;
        if (end > t->dirty_end)   t->dirty_end   = end;
    }
    pool->dirty_tier_mask   |= (1u << tier_idx);
    s_tex2d_dirty_pool_mask |= pool->pool_bit;
}

static __attribute__((noinline)) void tex2d_pool_flush_dirty(Tex2dPool *pool) {
    uint32_t mask = pool->dirty_tier_mask;
    if (!mask) return;
    pool->dirty_tier_mask    = 0u;
    s_tex2d_dirty_pool_mask &= ~pool->pool_bit;
    uint32_t h = pool->cur_half;
    while (mask) {
        uint32_t ti = (uint32_t)__builtin_ctz(mask);
        mask &= mask - 1u;
        Tex2dPoolTier *t = &pool->tiers[ti];
        uint32_t start = t->dirty_start;
        uint32_t end   = t->dirty_end;
        t->dirty_start = 0xFFFFFFFFu;
        t->dirty_end   = 0u;
        if (start != 0xFFFFFFFFu && end > start && t->half_mem[h]) {
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, t->half_mem[h] + start, end - start);
#if defined(GX2_PROF) && GX2_PROF
            s_prof.ubo_inval_calls++;
#endif
        }
    }
}

static __attribute__((noinline)) void tex2d_pools_flush_dirty_slow(void) {
    uint32_t pm = s_tex2d_dirty_pool_mask;
    if (pm & (1u << 0)) tex2d_pool_flush_dirty(&s_cb0_tex2d_pool);
    if (pm & (1u << 1)) tex2d_pool_flush_dirty(&s_fs_tex2d_pool);
    if (pm & (1u << 2)) tex2d_pool_flush_dirty(&s_vs_tex2d_pool);
    if (pm & (1u << 3)) tex2d_pool_flush_dirty(&s_gmem_tex2d_pool);
}

static inline void tex2d_pools_flush_dirty(void) {
    if (__builtin_expect(s_tex2d_dirty_pool_mask == 0u, 1)) return;
    tex2d_pools_flush_dirty_slow();
}

static __attribute__((noinline)) void tex2d_pool_clear_last_tex(const Tex2dPool *pool) {
    if (!pool || !pool->all_slots || pool->all_slots_cnt == 0u) return;
    const uintptr_t lo = (uintptr_t)pool->all_slots;
    const uintptr_t hi = lo + (uintptr_t)pool->all_slots_cnt * sizeof(Tex2dPoolSlot);
    for (int st = 0; st < 2; st++) {
        for (int u = 0; u < 16; u++) {
            const GX2Texture *lt = s_st.last_tex[st][u];
            if (lt) {
                uintptr_t p = (uintptr_t)lt;
                if (p >= lo && p < hi) {
                    s_st.last_tex[st][u]             = NULL;
                    s_st.last_tex_slot[st][u].handle = 0ull;
                    s_st.last_tex_slot[st][u].tb     = NULL;
                    s_st.last_tex2d[st][u].src       = NULL;
                }
            } else {
                s_st.last_tex2d[st][u].src = NULL;
            }
        }
    }
}

static void tex2d_pool_wait_half(Tex2dPool *pool, uint32_t half) {
    if (!pool->half_needs_wait[half]) return;
    OSTime target_ts = pool->half_ts[half];
    if (target_ts > 0 && g_gx2.initialized && GX2GetRetiredTimeStamp() < target_ts) {
        uint64_t tw0 = wiiu_time_ns();
        GX2WaitTimeStamp(target_ts);
        uint64_t dt = wiiu_time_ns() - tw0;
        g_gx2.flip_wait_ns += dt;
    }
    pool->half_needs_wait[half] = false;
}

static __attribute__((noinline)) void tex2d_pool_wrap(Tex2dPool *pool, uint32_t tier_idx) {
    tex2d_pool_flush_dirty(pool);
    uint32_t old_h  = pool->cur_half;
    uint32_t next_h = old_h ^ 1u;
    if (g_gx2.initialized) {
        GX2Flush();
        OSTime ts = GX2GetLastSubmittedTimeStamp();
        pool->half_ts[old_h]         = ts;
        pool->half_needs_wait[old_h] = true;
    } else {
        pool->half_needs_wait[old_h] = false;
    }
    tex2d_pool_wait_half(pool, next_h);
    pool->cur_half = next_h;
    for (uint32_t ti = 0u; ti < TEX2D_TIER_COUNT; ti++) {
        pool->tiers[ti].cursor[next_h] = 0u;
    }
    pool->half_touched[next_h] = false;
    pool->wraps_frame++;
    s_tex2d_wrap_count++;
    uint32_t pidx = (pool == &s_cb0_tex2d_pool) ? 0u
                  : (pool == &s_fs_tex2d_pool)  ? 1u
                  : (pool == &s_vs_tex2d_pool)  ? 2u : 3u;
    if (tier_idx < TEX2D_TIER_COUNT) s_tex2d_wrap_by_tier[pidx][tier_idx]++;
    tex2d_pool_bump_gen(pool);
    s_tex2d_pool_gen++;
    if (__builtin_expect(s_tex2d_pool_gen == 0u, 0)) s_tex2d_pool_gen = 1u;
    tex2d_pool_clear_last_tex(pool);
    dirty_all_res_masks();
    if (pool == &s_gmem_tex2d_pool) {
        s_st.ssbo_dirty = true;
    }
}

static __attribute__((noinline)) Tex2dPoolSlot *tex2d_pool_alloc(Tex2dPool *pool, uint32_t tier_idx) {
    if (!pool || tier_idx >= TEX2D_TIER_COUNT) return NULL;
    Tex2dPoolTier *t = &pool->tiers[tier_idx];
    if (t->cap_per_half == 0u) return NULL;
    if (__builtin_expect(!t->allocated, 0)) {
        if (!t->lazy || !tex2d_pool_init_tier(pool, tier_idx)) return NULL;
    }
    uint32_t h = pool->cur_half;
    if (__builtin_expect(pool->half_needs_wait[h], 0)) {
        tex2d_pool_wait_half(pool, h);
    }
    if (__builtin_expect(t->cursor[h] >= t->cap_per_half, 0)) {
        tex2d_pool_wrap(pool, tier_idx);
        h = pool->cur_half;
    }
    uint32_t cur = t->cursor[h];
    Tex2dPoolSlot *slot = &t->half_slots[h][cur];
    cur++;
    t->cursor[h] = cur;
    if (cur > t->peak_hwm) t->peak_hwm = cur;
    pool->half_touched[h] = true;
    return slot;
}

static void tex2d_pools_end_frame(OSTime finished_ts) {
    tex2d_pools_flush_dirty();
    Tex2dPool *pools[4] = {
        &s_cb0_tex2d_pool, &s_fs_tex2d_pool, &s_vs_tex2d_pool, &s_gmem_tex2d_pool
    };
    for (uint32_t pi = 0u; pi < 4u; pi++) {
        Tex2dPool *p = pools[pi];
        uint32_t cur_h = p->cur_half;
        if (p->half_touched[cur_h] || p->wraps_frame != 0u) {
            if (p->wraps_frame != 0u) {
                p->half_ts[0] = p->half_ts[1] = finished_ts;
                p->half_needs_wait[0] = p->half_needs_wait[1] = true;
            } else {
                p->half_ts[cur_h]         = finished_ts;
                p->half_needs_wait[cur_h] = true;
            }
            uint32_t next_h = cur_h ^ 1u;
            p->cur_half = next_h;
            for (uint32_t ti = 0u; ti < TEX2D_TIER_COUNT; ti++) {
                p->tiers[ti].cursor[next_h] = 0u;
            }
            p->half_touched[next_h] = false;
            p->wraps_frame          = 0u;
            tex2d_pool_clear_last_tex(p);
        }
        tex2d_pool_bump_gen(p);
    }
    s_tex2d_pool_gen++;
    if (__builtin_expect(s_tex2d_pool_gen == 0u, 0)) s_tex2d_pool_gen = 1u;
}

void gx2_replay_init(void) {
    read_gfx_snapshot_config();
    memset(&s_st, 0, sizeof s_st);
    memset(&s_sub_perf_st, 0, sizeof s_sub_perf_st);
    memset(s_pass_throttle, 0, sizeof s_pass_throttle);
    memset(&s_shadow_throttle, 0, sizeof s_shadow_throttle);
    memset(&s_clut_throttle, 0, sizeof s_clut_throttle);
    s_pass_throttle_rr           = 0u;
    s_pass_throttle_active_count = 0u;
    s_pass_throttle_max_used     = 0u;
    g_any_rt_drs_active          = false;
    s_drs_active_ttl             = 0u;
    s_st.cur_rt_drs_x        = 1.0f;
    s_st.cur_rt_drs_y        = 1.0f;
    s_st.cur_rscale_x        = 1.0f;
    s_st.cur_rscale_y        = 1.0f;
    s_st.channel_mask        = 0xFFFFFFFFu;
    s_st.cur_fs_omap_target  = 0xFFFFFFFFu;
    s_st.color_state[1]      = 3u;   // COPY
    s_st.color_state[2]      = 8u;   // ALWAYS
    s_st.ds_state[1]         = 1u;   // depth write
    s_st.ds_state[2]         = 2u;   // LESS
    s_st.ds_state[4]         = 0x88; // ALWAYS
    s_st.ds_state[5]         = 0x11;
    s_st.ds_state[6]         = 0x11;
    s_st.ds_state[7]         = 0x11;
    s_st.poly_state[1]       = 1u;   // CCW
    s_st.poly_state[2]       = 2u;   // FILL
    s_st.depth_range[0]      = 0.0f;
    s_st.depth_range[1]      = 1.0f;
    s_st.stencil_mask[0]     = s_st.stencil_mask[1]     = 0xFFu;
    s_st.stencil_val_mask[0] = s_st.stencil_val_mask[1] = 0xFFu;
    s_st.render_enable       = true;
    for (int i = 0; i < 8; i++) {
        s_st.blend[i][1] = 2; s_st.blend[i][2] = 1;
        s_st.blend[i][3] = 2; s_st.blend[i][4] = 1;
        s_st.blend[i][5] = 1; s_st.blend[i][6] = 1;
    }
    s_st.ubo_ring             = (uint8_t *)wiiu_mem2_alloc(UBO_RING_SIZE, GX2_UNIFORM_BLOCK_ALIGNMENT);
    s_st.ubo_ring_half_cap    = s_st.ubo_ring ? UBO_RING_HALF_SIZE : 0u;
    s_st.ubo_ring_half        = 0u;
    s_st.ubo_ring_pos         = 0u;
    s_st.ubo_ring_dirty_start = 0xFFFFFFFFu;
    s_st.ubo_ring_dirty_end   = 0u;
    s_st.ubo_ring_dirty_modes = 0u;
    for (uint32_t i = 0; i < UBO_RING_SLOTS; i++) {
        s_st.ubo_half_ts[i]  = 0;
        s_st.ubo_half_hwm[i] = 0u;
    }
    if (s_st.ubo_ring) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU |
                      GX2_INVALIDATE_MODE_UNIFORM_BLOCK |
                      GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER,
                      s_st.ubo_ring, UBO_RING_SIZE);
    }

    // Persistent 256B zeroed UBO
    s_st.zero_ubo = (uint8_t *)wiiu_mem2_alloc(256u, GX2_UNIFORM_BLOCK_ALIGNMENT);
    if (s_st.zero_ubo) {
        memset(s_st.zero_ubo, 0, 256u);
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK, s_st.zero_ubo, 256u);
    }

    // Persistent 2 KiB zeroed CB0 for draws with no bound SSBOs (avoids per-draw ubo_ring alloc)
    s_st.zero_cb0 = (uint8_t *)wiiu_mem2_alloc(0x800u, GX2_UNIFORM_BLOCK_ALIGNMENT);
    if (s_st.zero_cb0) {
        memset(s_st.zero_cb0, 0, 0x800u);
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK, s_st.zero_cb0, 0x800u);
    }

    // Persistent 256x1 UINT_R32_G32_B32_A32 zeroed texture for unbound TEX_FLAG cbufs / GMem
    // Plus precomputed GX2Surface layouts for tex_w=256, tex_h=1..16
    for (uint32_t th = 1u; th <= 16u; th++) {
        GX2Surface *sf = &s_tex2d_256_surf[th - 1u];
        memset(sf, 0, sizeof *sf);
        sf->dim       = GX2_SURFACE_DIM_TEXTURE_2D;
        sf->width     = 256u;
        sf->height    = th;
        sf->depth     = 1u;
        sf->mipLevels = 1u;
        sf->format    = GX2_SURFACE_FORMAT_UINT_R32_G32_B32_A32;
        sf->aa        = GX2_AA_MODE1X;
        sf->use       = GX2_SURFACE_USE_TEXTURE;
        sf->tileMode  = GX2_TILE_MODE_LINEAR_ALIGNED;
        GX2CalcSurfaceSizeAndAlignment(sf);
    }
    s_tex2d_256_ready = true;

    memset(&s_st.zero_cbuf_tex, 0, sizeof s_st.zero_cbuf_tex);
    s_st.zero_cbuf_tex.surface = s_tex2d_256_surf[0];
    s_st.zero_cbuf_tex_buf = (uint8_t *)wiiu_mem2_alloc(
        s_st.zero_cbuf_tex.surface.imageSize,
        s_st.zero_cbuf_tex.surface.alignment ? s_st.zero_cbuf_tex.surface.alignment : 256u);
    if (s_st.zero_cbuf_tex_buf) {
        memset(s_st.zero_cbuf_tex_buf, 0, s_st.zero_cbuf_tex.surface.imageSize);
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_TEXTURE,
                      s_st.zero_cbuf_tex_buf, s_st.zero_cbuf_tex.surface.imageSize);
        s_st.zero_cbuf_tex.surface.image  = s_st.zero_cbuf_tex_buf;
        s_st.zero_cbuf_tex.viewFirstMip   = 0u;
        s_st.zero_cbuf_tex.viewNumMips    = 1u;
        s_st.zero_cbuf_tex.viewFirstSlice = 0u;
        s_st.zero_cbuf_tex.viewNumSlices  = 1u;
        s_st.zero_cbuf_tex.compMap        = GX2_COMP_MAP(GX2_SQ_SEL_R, GX2_SQ_SEL_G, GX2_SQ_SEL_B, GX2_SQ_SEL_A);
        gx2_init_texture_regs_tex2d(&s_st.zero_cbuf_tex);
    }

    // 6 static pre-flushed 1280B Little-Endian RScale UBOs for the 6 quantized DRS steps (68.75%..100%).
    // [0]={step,step,0,0}, [1..64]={1,1,1,1}, [65]={0,0,0,0}: covers 95% of draws with ZERO CPU writes/flushes!
    const uint32_t one_f32 = 0x3F800000u;
    for (uint32_t st = 0; st < RSCALE_STEP_COUNT; st++) {
        float *rbuf = (float *)wiiu_mem2_alloc(1280u, GX2_UNIFORM_BLOCK_ALIGNMENT);
        s_st.rscale_step_ubo[st] = rbuf;
        if (rbuf) {
            memset(rbuf, 0, 1280u);
            uint8_t *rb = (uint8_t *)rbuf;
            uint32_t s_bits;
            float sv = s_rscale_steps[st];
            memcpy(&s_bits, &sv, 4);
            le_st32(rb + 0, s_bits);
            le_st32(rb + 4, s_bits);
            for (uint32_t j = 1u; j <= 64u; j++) {
                uint8_t *row = rb + j * 16u;
                le_st32(row +  0, one_f32);
                le_st32(row +  4, one_f32);
                le_st32(row +  8, one_f32);
                le_st32(row + 12, one_f32);
            }
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK, rbuf, 1280u);
        }
    }

    // Persistent 256B zeroed dummy VBO + cached default texture & samplers (B1)
    s_st.dummy_vbo = (uint8_t *)wiiu_mem2_alloc(256u, GX2_VERTEX_BUFFER_ALIGNMENT);
    if (s_st.dummy_vbo) {
        memset(s_st.dummy_vbo, 0, 256u);
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, s_st.dummy_vbo, 256u);
    }
    s_st.default_tex     = gx2_default_texture();
    s_st.default_smp_lin = gx2_default_sampler(true);
    s_st.default_smp_pt  = gx2_default_sampler(false);

    // Fixed-slot double-buffered MEM2 tex2d pools (CB0/FS/VS/GMem, precomputed GX2Texture regs)
    tex2d_pools_init();

    // Reset all caches
    s_ring_cache_gen = 1u;
    memset(s_stage_tex2d_cache, 0, sizeof s_stage_tex2d_cache);
    memset(s_stage_tex2d_rr,    0, sizeof s_stage_tex2d_rr);
    memset(s_gmem_ring_cache,   0, sizeof s_gmem_ring_cache);
    memset(s_gmem_ring_rr,      0, sizeof s_gmem_ring_rr);
    memset(s_cb0_ring_cache,    0, sizeof s_cb0_ring_cache);
    memset(s_cb0_ring_rr,       0, sizeof s_cb0_ring_rr);
    memset(s_tex_id_cache,      0, sizeof s_tex_id_cache);
    s_tex_id_cache_gen          = 1u;
    memset(s_smp_resolve_cache, 0, sizeof s_smp_resolve_cache);
    s_smp_cache_gen             = 1u;
    s_last_smp_low_aniso        = false;
    memset(s_cb1_tex_cache,      0, sizeof s_cb1_tex_cache);
    memset(s_static_tex2d_cache, 0, sizeof s_static_tex2d_cache);
    memset(s_static_tex2d_ht,   -1, sizeof s_static_tex2d_ht);
    memset(s_tex2d_cand,         0, sizeof s_tex2d_cand);
    s_static_tex2d_bytes         = 0u;
    s_static_tex2d_count         = 0u;
    s_tex2d_cand_rr              = 0u;
    memset(s_vbo_cache,          0, sizeof s_vbo_cache);
    for (uint32_t i = 0; i < VBO_CACHE_HT_BUCKETS; i++) s_vbo_ht[i] = -1;
    for (uint32_t i = 0; i < VBO_CACHE_CAP; i++)        s_vbo_cache[i].next = -1;
    s_vbo_cache_bytes = 0u;
    s_vbo_lru_clock   = 0u;
    memset(s_ibo_cache,        0, sizeof s_ibo_cache);
    s_ibo_cache_bytes = 0u;
    s_ibo_lru_clock   = 0u;

    memset(s_zc_ubo_pages,        0, sizeof s_zc_ubo_pages);
    memset(s_page_mut_gen,        0, sizeof s_page_mut_gen);
    s_cur_mut_gen                = 1u;
    s_attr_cache_gen             = 1u;
    s_upd_dirty_lo               = 0ull;
    s_upd_dirty_hi               = 0ull;
    s_upd_dirty_pending          = false;
    memset(s_coh_zc_entry,        0, sizeof s_coh_zc_entry);
    memset(s_coh_zc_flushed_slab, 0, sizeof s_coh_zc_flushed_slab);
    memset(s_nc_ubo_cache,        0, sizeof s_nc_ubo_cache);
    memset(s_nc_ubo_rr,           0, sizeof s_nc_ubo_rr);
    s_coh_ban_min_p              = 0xFFFFFFFFu;
    s_coh_ban_max_p              = 0u;
    memset(s_frame_end_ts,        0, sizeof s_frame_end_ts);
    s_retired_ts_cache           = 0;
    s_coh_sub_gen                = 1u;
    s_last_pool_change_gen       = __atomic_load_n(&g_gx2_pool_change_gen, __ATOMIC_ACQUIRE);
    s_drs_halfres_unsafe         = false;
    s_st.cur_tex_pool_gen_even   = 0xFFFFFFFFu;
    s_st.cur_smp_pool_gen_even   = 0xFFFFFFFFu;
    s_st.eff_used_streams        = 1u;
    s_st.last_win_origin         = g_nvn_window_origin;
    s_st.last_gpr_tier           = 0; // Matches static 0x30/0xC8 set once in gx2_device_init_on_owner()
    s_st.ssbo_dirty              = true;
    gx2_replay_invalidate_state_cache();
}

void gx2_replay_shutdown(void) {
    for (uint32_t i = 0; i < RSCALE_CACHE_CAP; i++) {
        wiiu_mem2_free(s_st.rscale_cache[i].buf);
    }
    for (uint32_t i = 0; i < RSCALE_STEP_COUNT; i++) {
        wiiu_mem2_free(s_st.rscale_step_ubo[i]);
    }
    for (uint32_t i = 0; i < CB1_TEX_CACHE_CAP; i++) {
        if (s_cb1_tex_cache[i].used) {
            wiiu_mem2_free(s_cb1_tex_cache[i].mem2_buf);
        }
    }
    memset(s_cb1_tex_cache, 0, sizeof s_cb1_tex_cache);
    for (uint32_t i = 0; i < STATIC_TEX2D_CAP; i++) {
        if (s_static_tex2d_cache[i].mem2_buf) {
            wiiu_mem2_free(s_static_tex2d_cache[i].mem2_buf);
        }
    }
    memset(s_static_tex2d_cache, 0, sizeof s_static_tex2d_cache);
    memset(s_static_tex2d_ht,   -1, sizeof s_static_tex2d_ht);
    memset(s_tex2d_cand,         0, sizeof s_tex2d_cand);
    s_static_tex2d_bytes = 0u;
    s_static_tex2d_count = 0u;
    s_tex2d_cand_rr      = 0u;
    memset(s_tex_id_cache,      0, sizeof s_tex_id_cache);
    s_tex_id_cache_gen          = 1u;
    memset(s_smp_resolve_cache, 0, sizeof s_smp_resolve_cache);
    s_smp_cache_gen             = 1u;
    s_last_smp_low_aniso        = false;
    tex2d_pools_shutdown();
    for (uint32_t i = 0; i < VBO_CACHE_CAP; i++) {
        if (s_vbo_cache[i].used) {
            wiiu_mem2_free(s_vbo_cache[i].buf);
        }
    }
    memset(s_vbo_cache, 0, sizeof s_vbo_cache);
    for (uint32_t i = 0; i < VBO_CACHE_HT_BUCKETS; i++) s_vbo_ht[i] = -1;
    s_vbo_cache_bytes = 0u;
    s_vbo_lru_clock   = 0u;
    for (uint32_t i = 0; i < IBO_CACHE_CAP; i++) {
        if (s_ibo_cache[i].used) {
            wiiu_mem2_free(s_ibo_cache[i].buf);
        }
    }
    memset(s_ibo_cache, 0, sizeof s_ibo_cache);
    s_ibo_cache_bytes = 0u;
    s_ibo_lru_clock   = 0u;

    wiiu_mem2_free(s_st.ubo_ring);
    wiiu_mem2_free(s_st.zero_ubo);
    wiiu_mem2_free(s_st.zero_cb0);
    wiiu_mem2_free(s_st.zero_cbuf_tex_buf);
    wiiu_mem2_free(s_st.dummy_vbo);
    memset(&s_st, 0, sizeof s_st);
}

void gx2_replay_on_gpu_sync(void) {
    ubo_ring_flush_dirty();
    tex2d_pools_flush_dirty();
    ring_caches_invalidate();
    memset(s_st.last_ubo, 0, sizeof s_st.last_ubo);
    memset(s_st.last_vbo, 0, sizeof s_st.last_vbo);
    memset(s_st.last_tex, 0, sizeof s_st.last_tex);
    memset(s_st.last_smp, 0, sizeof s_st.last_smp);
    memset(s_st.last_tex_slot, 0, sizeof s_st.last_tex_slot);
    s_st.rt_bound_tex_mask[0] = 0u;
    s_st.rt_bound_tex_mask[1] = 0u;
    memset(s_st.last_tex2d, 0, sizeof s_st.last_tex2d);
    s_st.last_ibo_addr = 0ull;
    clean_attr_cache_invalidate();
    memset(s_zc_ubo_pages, 0, sizeof s_zc_ubo_pages);
}

// A draw can retain bindings from a half after allocation has moved on. The
// timestamp recorded when leaving that half therefore need not cover its last
// GPU read. At intra-frame wraps fence all submitted work before reusing storage.
static uint64_t s_ring_reuse_wait_ns;
static uint32_t s_ring_reuse_waits;
static OSTime ubo_ring_record_fence(bool cross_half_reads) {
    GX2Flush();
    OSTime ts = GX2GetLastSubmittedTimeStamp();
    if (cross_half_reads) {
        for (uint32_t i = 0u; i < UBO_RING_SLOTS; i++) s_st.ubo_half_ts[i] = ts;
    } else {
        s_st.ubo_half_ts[s_st.ubo_ring_half] = ts;
    }
    return ts;
}

static void ubo_ring_wait_reuse(uint32_t next_half) {
    OSTime target_ts = s_st.ubo_half_ts[next_half];
    // A never-written half has no GPU readers and needs no retirement wait.
    if (s_st.ubo_half_hwm[next_half] > 0u && target_ts > 0 &&
        GX2GetRetiredTimeStamp() < target_ts) {
        uint64_t tw0 = wiiu_time_ns();
        GX2WaitTimeStamp(target_ts);
        uint64_t dt = wiiu_time_ns() - tw0;
        g_gx2.flip_wait_ns += dt;
        s_ring_reuse_wait_ns += dt;
        s_ring_reuse_waits++;
    }
}

void gx2_replay_flip_ubo_ring(void) {
    if (!s_st.ubo_ring || !s_st.ubo_ring_half_cap) return;
    ubo_ring_flush_dirty();
    tex2d_pools_flush_dirty();
    uint32_t cur_half = s_st.ubo_ring_half;
    if (s_st.ubo_ring_pos > s_st.ubo_half_hwm[cur_half]) {
        s_st.ubo_half_hwm[cur_half] = s_st.ubo_ring_pos;
    }
    // Frame boundaries clear all ring bindings. Frames without an allocation
    // wrap therefore only reference their current half; wrapped frames can retain
    // late reads of any half and need the conservative all-half fence once more.
    OSTime finished_ts = ubo_ring_record_fence(g_gx2.frame_ubo_wraps != 0u);
    uint32_t cur_fid = (uint32_t)(g_gx2.frame_count + 1ull);
    s_frame_end_ts[cur_fid & 3u] = finished_ts;
    uint32_t next_half = (cur_half + 1u) % UBO_RING_SLOTS;
    ubo_ring_wait_reuse(next_half);
    s_st.ubo_ring_half = next_half;
    uint32_t prev_hwm = s_st.ubo_half_hwm[next_half];
    if (prev_hwm > 0u) {
        uint32_t inval_hwm = (prev_hwm + 255u) & ~255u;
        if (inval_hwm > s_st.ubo_ring_half_cap) inval_hwm = s_st.ubo_ring_half_cap;
        uint8_t *next_base = s_st.ubo_ring + (size_t)next_half * s_st.ubo_ring_half_cap;
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU |
                      GX2_INVALIDATE_MODE_UNIFORM_BLOCK |
                      GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER,
                      next_base, inval_hwm);
#if GX2_PROF
        s_prof.ubo_inval_calls++;
#endif
        s_st.ubo_half_hwm[next_half] = 0u;
    }
#if GX2_PROF
    s_prof.ring_bytes_frame += s_st.ubo_ring_pos;
    prof_on_frame_end(g_gx2.frame_count);
#endif
    s_st.ubo_ring_pos         = 0u;
    s_st.ubo_ring_dirty_start = 0xFFFFFFFFu;
    s_st.ubo_ring_dirty_end   = 0u;
    s_st.ubo_ring_dirty_modes = 0u;
    tex2d_pools_end_frame(finished_ts);
    ubo_ring_caches_invalidate();
    // Surgical frame-flip invalidation: clear only ubo_ring-backed and coherent slots;
    // flipped tex2d pools were already surgically cleared inside tex2d_pools_end_frame(),
    // leaving static game textures, samplers, and static VBO/UBO bindings intact.
    // Clear all last_ubo slots across frame flips so dynamic non-coherent UBOs
    // (e.g. FieldUnitModelMgr flushed on Core 1) never skip per-frame dirty checks.
    memset(s_st.last_ubo, 0, sizeof s_st.last_ubo);
    const uintptr_t ring_lo = (uintptr_t)s_st.ubo_ring;
    const uintptr_t ring_hi = ring_lo + (uintptr_t)UBO_RING_SIZE;
    for (int s = 0; s < 16; s++) {
        uintptr_t vp = (uintptr_t)s_st.last_vbo[s].ptr;
        if ((vp >= ring_lo && vp < ring_hi) || s_st.last_vbo[s].is_coh) {
            s_st.last_vbo[s].ptr        = NULL;
            s_st.last_vbo[s].size       = 0u;
            s_st.last_vbo[s].stride     = 0u;
            s_st.last_vbo[s].guest_addr = 0ull;
            s_st.last_vbo[s].guest_size = 0ull;
            s_st.last_vbo[s].swap_sig   = 0ull;
            s_st.last_vbo[s].dirty_gen  = 0u;
            s_st.last_vbo[s].is_coh     = false;
        }
    }
    s_st.last_ibo_addr = 0ull;
    clean_attr_cache_invalidate();
    // Reset 4 KiB COH_ENT_PACK(3u, 0u) page bans on scene transition (low-draw loading streak -> 3D scene)
    // so recycled static/multi-buffered UBO pages regain zero-copy across scene changes!
    {
        static uint32_t s_low_draw_streak = 0u;
        if (g_gx2.frame_draws < 48u) {
            if (s_low_draw_streak < 16u) s_low_draw_streak++;
        } else if (g_gx2.frame_draws >= 100u) {
            if (s_low_draw_streak >= 8u) {
                coh_zc_reset_bans();
            }
            s_low_draw_streak = 0u;
        }
    }
    if (g_gx2.frame_drs_scale >= 0.999f && s_drs_active_ttl > 0u) {
        if (--s_drs_active_ttl == 0u) g_any_rt_drs_active = false;
    }
    if (GX2GetRetiredTimeStamp() >= finished_ts) {
        memset(s_zc_ubo_pages, 0, sizeof s_zc_ubo_pages);
    }
    static uint32_t ring_diag_logs;
    if (g_gx2.frame_ubo_wraps != 0u &&
        (ring_diag_logs < 8u || (g_gx2.frame_count % 120u) == 0u)) {
        ring_diag_logs++;
        LOG("[gx2/ring] frame=%llu wraps=%u reuse_waits=%u wait_us=%llu\n",
            (unsigned long long)g_gx2.frame_count, g_gx2.frame_ubo_wraps,
            s_ring_reuse_waits, (unsigned long long)(s_ring_reuse_wait_ns / 1000ull));
    }
    s_ring_reuse_wait_ns = 0u;
    s_ring_reuse_waits = 0u;
    if ((g_gx2.frame_count % 60u) == 0u && (s_vbo_hits + s_vbo_misses) > 0u) {
        LOG("[gx2/vbo] cache=%u KiB hits=%u misses=%u evicts=%u\n",
            (unsigned)(s_vbo_cache_bytes >> 10), s_vbo_hits, s_vbo_misses, s_vbo_evicts);
        s_vbo_hits = s_vbo_misses = s_vbo_evicts = 0u;
    }
    static uint32_t s_tex2d_wrap_diag_logs;
    if (s_tex2d_wrap_count != 0u || (g_gx2.frame_count % 60u) == 0u) {
        bool is_60f = ((g_gx2.frame_count % 60u) == 0u);
        if (is_60f || s_tex2d_wrap_diag_logs < 8u) {
            if (s_tex2d_wrap_count != 0u) {
                s_tex2d_wrap_diag_logs++;
                static const char *const k_pool_names[4] = { "cb0", "fs", "vs", "gmem" };
                static const char *const k_tier_names[TEX2D_TIER_COUNT] = { "xs", "s", "m", "l", "xl" };
                char detail[160];
                int pos = 0;
                detail[0] = '\0';
                for (uint32_t pi = 0u; pi < 4u; pi++) {
                    for (uint32_t ti = 0u; ti < TEX2D_TIER_COUNT; ti++) {
                        uint32_t cnt = s_tex2d_wrap_by_tier[pi][ti];
                        if (cnt != 0u && pos < (int)(sizeof detail) - 20) {
                            int n = snprintf(detail + pos, sizeof detail - (size_t)pos,
                                             "%s%s:%s=%u", pos ? " " : "",
                                             k_pool_names[pi], k_tier_names[ti], cnt);
                            if (n > 0) pos += n;
                        }
                    }
                }
                LOG("[gx2/tex2d] frame=%llu t2w=%u (%s) hwm(cb0=%u/%u fs=%u/%u,%u/%u,%u/%u vs=%u/%u,%u/%u,%u/%u gmem=%u/%u,%u/%u,%u/%u,%u/%u,%u/%u)\n",
                    (unsigned long long)g_gx2.frame_count, s_tex2d_wrap_count, detail,
                    s_cb0_tex2d_pool.tiers[0].peak_hwm,  CB0_POOL_XS_CAP,
                    s_fs_tex2d_pool.tiers[0].peak_hwm,   FS_POOL_XS_CAP,
                    s_fs_tex2d_pool.tiers[1].peak_hwm,   FS_POOL_S_CAP,
                    s_fs_tex2d_pool.tiers[2].peak_hwm,   FS_POOL_M_CAP,
                    s_vs_tex2d_pool.tiers[0].peak_hwm,   VS_POOL_XS_CAP,
                    s_vs_tex2d_pool.tiers[1].peak_hwm,   VS_POOL_S_CAP,
                    s_vs_tex2d_pool.tiers[2].peak_hwm,   VS_POOL_M_CAP,
                    s_gmem_tex2d_pool.tiers[0].peak_hwm, GMEM_POOL_XS_CAP,
                    s_gmem_tex2d_pool.tiers[1].peak_hwm, GMEM_POOL_S_CAP,
                    s_gmem_tex2d_pool.tiers[2].peak_hwm, GMEM_POOL_M_CAP,
                    s_gmem_tex2d_pool.tiers[3].peak_hwm, GMEM_POOL_L_CAP,
                    s_gmem_tex2d_pool.tiers[4].peak_hwm, GMEM_POOL_XL_CAP);
                memset(s_tex2d_wrap_by_tier, 0, sizeof s_tex2d_wrap_by_tier);
            } else {
                LOG("[gx2/tex2d] frame=%llu t2w=0 hwm(cb0=%u/%u fs=%u/%u,%u/%u,%u/%u vs=%u/%u,%u/%u,%u/%u gmem=%u/%u,%u/%u,%u/%u,%u/%u,%u/%u)\n",
                    (unsigned long long)g_gx2.frame_count,
                    s_cb0_tex2d_pool.tiers[0].peak_hwm,  CB0_POOL_XS_CAP,
                    s_fs_tex2d_pool.tiers[0].peak_hwm,   FS_POOL_XS_CAP,
                    s_fs_tex2d_pool.tiers[1].peak_hwm,   FS_POOL_S_CAP,
                    s_fs_tex2d_pool.tiers[2].peak_hwm,   FS_POOL_M_CAP,
                    s_vs_tex2d_pool.tiers[0].peak_hwm,   VS_POOL_XS_CAP,
                    s_vs_tex2d_pool.tiers[1].peak_hwm,   VS_POOL_S_CAP,
                    s_vs_tex2d_pool.tiers[2].peak_hwm,   VS_POOL_M_CAP,
                    s_gmem_tex2d_pool.tiers[0].peak_hwm, GMEM_POOL_XS_CAP,
                    s_gmem_tex2d_pool.tiers[1].peak_hwm, GMEM_POOL_S_CAP,
                    s_gmem_tex2d_pool.tiers[2].peak_hwm, GMEM_POOL_M_CAP,
                    s_gmem_tex2d_pool.tiers[3].peak_hwm, GMEM_POOL_L_CAP,
                    s_gmem_tex2d_pool.tiers[4].peak_hwm, GMEM_POOL_XL_CAP);
            }
            s_tex2d_wrap_count = 0u;
            if (is_60f) {
                Tex2dPool *pools_hwm[4] = {
                    &s_cb0_tex2d_pool, &s_fs_tex2d_pool, &s_vs_tex2d_pool, &s_gmem_tex2d_pool
                };
                for (uint32_t pi = 0u; pi < 4u; pi++) {
                    for (uint32_t ti = 0u; ti < TEX2D_TIER_COUNT; ti++) {
                        pools_hwm[pi]->tiers[ti].peak_hwm = 0u;
                    }
                }
            }
        }
    }
}

static inline bool is_image_bound_in_last_tex(const void *img) {
    if (!img) return false;
    uint32_t m0 = s_st.rt_bound_tex_mask[0];
    uint32_t m1 = s_st.rt_bound_tex_mask[1];
    if (__builtin_expect((m0 | m1) == 0u, 1)) return false;
    uint32_t masks[2] = { m0, m1 };
    for (int st = 0; st < 2; st++) {
        uint32_t m = masks[st];
        while (m) {
            int u = __builtin_ctz(m);
            m &= m - 1u;
            if (s_st.last_tex[st][u] && s_st.last_tex[st][u]->surface.image == img) {
                return true;
            }
        }
    }
    return false;
}

static inline void invalidate_last_tex_for_image(const void *img) {
    if (!img) return;
    uint32_t m0 = s_st.rt_bound_tex_mask[0];
    uint32_t m1 = s_st.rt_bound_tex_mask[1];
    if (__builtin_expect((m0 | m1) == 0u, 1)) return;
    uint32_t masks[2] = { m0, m1 };
    for (int st = 0; st < 2; st++) {
        uint32_t m = masks[st];
        while (m) {
            int u = __builtin_ctz(m);
            m &= m - 1u;
            if (s_st.last_tex[st][u] && s_st.last_tex[st][u]->surface.image == img) {
                s_st.last_tex[st][u]             = NULL;
                s_st.last_tex_slot[st][u].handle = 0ull;
                s_st.last_tex_slot[st][u].tb     = NULL;
                s_st.last_tex2d[st][u].src       = NULL;
                s_st.rt_bound_tex_mask[st]      &= ~(1u << u);
                s_st.dirty_tex_mask[st]          = 0xFFFFFFFFu;
            }
        }
    }
}

void gx2_replay_end_active_pass(void) {
    // Lazy CB/DB->TEX invalidation + cross-pass FF/VP preservation:
    // - Do NOT emit eager GX2Invalidate(CB/DB|TEXTURE) here (cuts 30-40 GPU SURFACE_SYNC packets/frame!);
    //   instead cb_inval_dirty / db_inval_dirty flush lazily on first sample, copy, or present!
    // - Only invalidate last_tex slots that alias a just-written RT image, and preserve DIRTY_FF_* /
    //   vp_cached / scissor_cached across passes when !g_gx2.ctx_dirty!
    s_st.targets_dirty    = false;
    s_st.pass_drs_applied = false;
    if (!g_gx2.in_render_pass) {
        s_st.pass_drew_any        = false;
        s_st.pass_cb_marked_dirty = false;
        s_st.pass_db_marked_dirty = false;
        return;
    }
    if (s_st.pass_drew_any) {
        for (int i = 0; i < s_st.rt_count; i++) {
            if (s_st.bound_cb[i] && s_st.bound_cb[i]->surface.image) {
                Gx2TexBackend *cb_be = (s_st.rt_color[i] && s_st.rt_color[i]->backend)
                                     ? (Gx2TexBackend *)s_st.rt_color[i]->backend : NULL;
                if (!cb_be) {
                    GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                                  s_st.bound_cb[i]->surface.image, s_st.bound_cb[i]->surface.imageSize);
                }
                invalidate_last_tex_for_image(s_st.bound_cb[i]->surface.image);
            }
        }
        if (s_st.bound_db && s_st.bound_db->surface.image) {
            Gx2TexBackend *db_be = (s_st.rt_depth && s_st.rt_depth->backend)
                                 ? (Gx2TexBackend *)s_st.rt_depth->backend : NULL;
            if (!db_be) {
                GX2Invalidate(GX2_INVALIDATE_MODE_DEPTH_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                              s_st.bound_db->surface.image, s_st.bound_db->surface.imageSize);
            }
            invalidate_last_tex_for_image(s_st.bound_db->surface.image);
        }
    }
    s_st.pass_drew_any        = false;
    s_st.pass_cb_marked_dirty = false;
    s_st.pass_db_marked_dirty = false;
    g_gx2.in_render_pass      = false;
}

// ================================================================== NVN -> GX2 enum helpers
static GX2BlendMode map_blend_factor(uint8_t f) {
    switch (f) {
    case 1:    return GX2_BLEND_MODE_ZERO;
    case 2:    return GX2_BLEND_MODE_ONE;
    case 3:    return GX2_BLEND_MODE_SRC_COLOR;
    case 4:    return GX2_BLEND_MODE_INV_SRC_COLOR;
    case 5:    return GX2_BLEND_MODE_SRC_ALPHA;
    case 6:    return GX2_BLEND_MODE_INV_SRC_ALPHA;
    case 7:    return GX2_BLEND_MODE_DST_ALPHA;
    case 8:    return GX2_BLEND_MODE_INV_DST_ALPHA;
    case 9:    return GX2_BLEND_MODE_DST_COLOR;
    case 10:   return GX2_BLEND_MODE_INV_DST_COLOR;
    case 11:   return GX2_BLEND_MODE_SRC_ALPHA_SAT;
    case 0x10: return GX2_BLEND_MODE_SRC1_COLOR;
    case 0x11: return GX2_BLEND_MODE_INV_SRC1_COLOR;
    case 0x12: return GX2_BLEND_MODE_SRC1_ALPHA;
    case 0x13: return GX2_BLEND_MODE_INV_SRC1_ALPHA;
    case 0x61: return GX2_BLEND_MODE_BLEND_FACTOR;
    case 0x62: return GX2_BLEND_MODE_INV_BLEND_FACTOR;
    case 0x63: return GX2_BLEND_MODE_CONSTANT_ALPHA;
    case 0x64: return GX2_BLEND_MODE_INV_CONSTANT_ALPHA;
    default:   return GX2_BLEND_MODE_ONE;
    }
}

static GX2BlendCombineMode map_blend_op(uint8_t e) {
    switch (e) {
    case 2:  return GX2_BLEND_COMBINE_MODE_SUB;
    case 3:  return GX2_BLEND_COMBINE_MODE_REV_SUB;
    case 4:  return GX2_BLEND_COMBINE_MODE_MIN;
    case 5:  return GX2_BLEND_COMBINE_MODE_MAX;
    default: return GX2_BLEND_COMBINE_MODE_ADD;
    }
}

static GX2CompareFunction map_compare(uint8_t f) {
    switch (f) {
    case 1:  return GX2_COMPARE_FUNC_NEVER;
    case 2:  return GX2_COMPARE_FUNC_LESS;
    case 3:  return GX2_COMPARE_FUNC_EQUAL;
    case 4:  return GX2_COMPARE_FUNC_LEQUAL;
    case 5:  return GX2_COMPARE_FUNC_GREATER;
    case 6:  return GX2_COMPARE_FUNC_NOT_EQUAL;
    case 7:  return GX2_COMPARE_FUNC_GEQUAL;
    default: return GX2_COMPARE_FUNC_ALWAYS;
    }
}

static GX2StencilFunction map_stencil(uint8_t o) {
    switch (o) {
    case 2:  return GX2_STENCIL_FUNCTION_ZERO;
    case 3:  return GX2_STENCIL_FUNCTION_REPLACE;
    case 4:  return GX2_STENCIL_FUNCTION_INCR_CLAMP;
    case 5:  return GX2_STENCIL_FUNCTION_DECR_CLAMP;
    case 6:  return GX2_STENCIL_FUNCTION_INV;
    case 7:  return GX2_STENCIL_FUNCTION_INCR_WRAP;
    case 8:  return GX2_STENCIL_FUNCTION_DECR_WRAP;
    default: return GX2_STENCIL_FUNCTION_KEEP;
    }
}

static inline GX2PrimitiveMode map_primitive(uint32_t mode) {
    static const GX2PrimitiveMode s_prim_lut[9] = {
        GX2_PRIMITIVE_MODE_POINTS,
        GX2_PRIMITIVE_MODE_LINES,
        GX2_PRIMITIVE_MODE_LINE_LOOP,
        GX2_PRIMITIVE_MODE_LINE_STRIP,
        GX2_PRIMITIVE_MODE_TRIANGLES,
        GX2_PRIMITIVE_MODE_TRIANGLE_STRIP,
        GX2_PRIMITIVE_MODE_TRIANGLE_FAN,
        GX2_PRIMITIVE_MODE_QUADS,
        GX2_PRIMITIVE_MODE_QUAD_STRIP,
    };
    return __builtin_expect(mode < 9u, 1) ? s_prim_lut[mode] : GX2_PRIMITIVE_MODE_TRIANGLES;
}

// ================================================================== Render target & viewport re-assertion
// Fast cached shader lookup (zero disk I/O): returns already-materialized Gx2ShaderProg* or NULL.
static inline Gx2ShaderProg *shader_peek_cached(const NvnProgram *prog, bool depth_only) {
    if (!prog) return NULL;
    uint32_t key_flags = 0u;
    if (g_nvn_window_origin == 0u) key_flags |= SHADER_PAK_FLAG_FLIP_Y;
    if (g_nvn_depth_mode == 0u)    key_flags |= SHADER_PAK_FLAG_DEPTH_MINUS_ONE;
    uintptr_t want_tag = (uintptr_t)(key_flags | 0x80000000u);
    Gx2ShaderProg *sp = NULL;
    if (!depth_only) {
        if (prog->backend && (uintptr_t)prog->stages[0].backend == want_tag) {
            sp = (Gx2ShaderProg *)prog->backend;
        }
    } else {
        if (prog->stages[1].backend && (uintptr_t)prog->stages[2].backend == want_tag) {
            sp = (Gx2ShaderProg *)prog->stages[1].backend;
        }
    }
    return (sp && sp->vs != NULL) ? sp : NULL;
}

// Safely verify at CMD_SET_RENDER_TARGETS time that EVERY texture-sampling draw in a 512x288 Post-FX
// pass binds a shader with fs_rscale_bind != 0xFF (textureless shaders with fs_tex_count == 0 are safe).
static bool pass_all_shaders_have_rscale(const uint8_t *next_p, bool depth_only) {
    if (!next_p || s_drs_halfres_unsafe) return false;
    NvnProgram *cur_prog   = s_st.program;
    uint32_t    cur_stages = s_st.bound_stages;
    bool        saw_draw   = false;
    const uint8_t *stk_p[2] = { next_p, NULL };
    const CmdRec  *stk_call = NULL;
    uint32_t       stk_sub_i = 0u, stk_sub_n = 0u;
    int            sp = 0;

    for (int step = 0; sp >= 0 && step < 512; step++) {
        const uint8_t *p = stk_p[sp];
        if (!p) { sp--; continue; }
        const CmdRec *r = (const CmdRec *)p;
        if (r->op == CMD_END) {
            if (sp == 1 && stk_call && stk_sub_i < stk_sub_n) {
                const uint64_t *sub = (const uint64_t *)stk_call->extra;
                stk_p[1] = (const uint8_t *)(uintptr_t)sub[stk_sub_i++];
                continue;
            }
            sp--;
            continue;
        }
        if (r->op == CMD_SET_RENDER_TARGETS) break;
        if (r->op == CMD_JUMP) {
            stk_p[sp] = (const uint8_t *)(uintptr_t)r->x[0];
            continue;
        }
        if (r->op == CMD_CALL) {
            if (r->size < sizeof(CmdRec)) break;
            stk_p[sp] = p + r->size;
            uint32_t n = (uint32_t)r->x[0];
            if (sp == 0 && n > 0u) {
                const uint64_t *sub = (const uint64_t *)r->extra;
                stk_call  = r;
                stk_sub_i = 1u;
                stk_sub_n = n;
                stk_p[1]  = (const uint8_t *)(uintptr_t)sub[0];
                sp        = 1;
                continue;
            }
            return false; // nested call > depth 1 -> be conservative
        }
        if (r->op == CMD_BIND_PROGRAM) {
            cur_prog = nvn_bind_program(cur_prog, &cur_stages,
                                        (NvnProgram *)(uintptr_t)r->x[0], (uint32_t)r->x[1]);
        } else if (r->op == CMD_DRAW_ARRAYS || r->op == CMD_DRAW_ELEMENTS ||
                   r->op == CMD_DRAW_ARRAYS_INDIRECT || r->op == CMD_DRAW_ELEMENTS_INDIRECT) {
            bool draw_depth = depth_only || !(cur_stages & 2u);
            Gx2ShaderProg *prog = shader_peek_cached(cur_prog, draw_depth);
            if (!prog || !prog->has_pak_meta || prog->is_fallback ||
                (prog->pak.fs_tex_count > 0u && prog->pak.fs_rscale_bind == SHADER_PAK_BIND_NONE)) {
                return false;
            }
            saw_draw = true;
        }
        if (r->size < sizeof(CmdRec)) break;
        stk_p[sp] = p + r->size;
    }
    return saw_draw;
}

// Strict DRS 3D scene RT whitelist:
// - 1024x576 3D scene RTs (HDR fmt=0x3f, linear depth/NLD fmt=0x0a/0x05/0x11/0x16/0x29/0x40,
//   and paired 1024x576 depth/stencil prepass).
// - 512x288 half-res Post-FX RTs ({0x01, 0x3F, 0x11, 0x0A, 0x05, 0x29} + 512x288 depth-only)
//   ONLY when verified that every texture-sampling shader in the pass has fs_rscale_bind != 0xFF!
// NEVER scales 1280x720 fmt=0x3d UI, 1024x576 fmt=0x25/0x38 swapchain, shadow/envmap, or <=256x144 bloom!
static bool rt_is_drs_3d_scene(const NvnRtRec *rt, int n, const uint8_t *next_p) {
    if (!g_gx2.drs_enabled || g_gx2.frame_drs_scale >= 0.999f) return false;
    if (n > 0 && rt->tex[0]) {
        const NvnTexture *c0 = rt->tex[0];
        if (c0->flags & NVN_TEX_HOST_WINDOW) return false;
        if (rt->has_view[0] && (rt->views[0].setmask & 1u) && rt->views[0].base_level != 0u) return false;
        uint32_t fmt = c0->format;
        if (c0->width == 1024u && c0->height == 576u) {
            if (fmt == 0x3Fu || fmt == 0x0Au || fmt == 0x05u ||
                fmt == 0x11u || fmt == 0x16u || fmt == 0x29u || fmt == 0x40u) {
                return true;
            }
            return false;
        }
        if (c0->width == 512u && c0->height == 288u &&
            (fmt == 0x01u || fmt == 0x3Fu || fmt == 0x11u ||
             fmt == 0x0Au || fmt == 0x05u || fmt == 0x29u)) {
            return pass_all_shaders_have_rscale(next_p, false);
        }
        return false;
    }
    if (n == 0 && rt->depth) {
        const NvnTexture *d0 = rt->depth;
        if (rt->has_dview && (rt->dview.setmask & 1u) && rt->dview.base_level != 0u) return false;
        if (d0->width == 1024u && d0->height == 576u &&
            d0->format >= 0x32u && d0->format <= 0x36u) {
            return true;
        }
        if (d0->width == 512u && d0->height == 288u &&
            d0->format >= 0x32u && d0->format <= 0x36u) {
            return pass_all_shaders_have_rscale(next_p, true);
        }
    }
    return false;
}

// Returns false if effective viewport or scissor is empty (0x0 -> caller should skip draw).
static __attribute__((noinline)) bool apply_viewport_scissor(void) {
    uint32_t rtw = GX2_TV_WIDTH, rth = GX2_TV_HEIGHT;
    GX2ColorBuffer *first_cb = NULL;
    for (int i = 0; i < s_st.rt_count && i < 8; i++) {
        if (s_st.bound_cb[i]) { first_cb = s_st.bound_cb[i]; break; }
    }
    if (first_cb) {
        rtw = first_cb->surface.width  >> first_cb->viewMip;
        rth = first_cb->surface.height >> first_cb->viewMip;
        if (!rtw) rtw = 1u;
        if (!rth) rth = 1u;
    } else if (s_st.bound_db) {
        rtw = s_st.bound_db->surface.width  >> s_st.bound_db->viewMip;
        rth = s_st.bound_db->surface.height >> s_st.bound_db->viewMip;
        if (!rtw) rtw = 1u;
        if (!rth) rth = 1u;
    }

    bool flip_y = (g_nvn_window_origin == 0u); // NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT

    // Proportionally scale logical Switch viewports to fit [0..rtw, 0..rth], then apply
    // cur_rt_drs (75%..100% ONLY on whitelisted 1024x576 3D scene RTs; always 1.0 on UI/swapchain!).
    // Active DRS sub-rect is anchored at top-left [0..eff_w, 0..eff_h] so shader uvs() matches 100%!
    float map_sx = 1.0f, map_sy = 1.0f;
    if (s_st.vp_valid && (s_st.vp[2] > (float)rtw + 0.5f || s_st.vp[3] > (float)rth + 0.5f)) {
        if (s_st.vp[2] > (float)rtw + 0.5f) map_sx = (float)rtw / s_st.vp[2];
        if (s_st.vp[3] > (float)rth + 0.5f) map_sy = (float)rth / s_st.vp[3];
    }
    float rt_drs_x = s_st.cur_rt_drs_x;
    float rt_drs_y = s_st.cur_rt_drs_y;
    map_sx *= rt_drs_x;
    map_sy *= rt_drs_y;
    s_st.cur_rscale_x = map_sx;
    s_st.cur_rscale_y = map_sy;

    float eff_w = (float)rtw * rt_drs_x;
    float eff_h = (float)rth * rt_drs_y;
    int64_t eff_iw = (int64_t)(eff_w + 0.5f);
    int64_t eff_ih = (int64_t)(eff_h + 0.5f);
    if (eff_iw < 1) eff_iw = 1;
    if (eff_ih < 1) eff_ih = 1;
    if (eff_iw > (int64_t)rtw) eff_iw = (int64_t)rtw;
    if (eff_ih > (int64_t)rth) eff_ih = (int64_t)rth;

    float vx = 0.0f, vy = 0.0f, vw = eff_w, vh = eff_h;
    if (s_st.vp_valid) {
        vx = s_st.vp[0] * map_sx;
        vw = s_st.vp[2] * map_sx;
        vh = s_st.vp[3] * map_sy;
        float vy_raw = s_st.vp[1] * map_sy;
        vy = flip_y ? (eff_h - (vy_raw + vh)) : vy_raw;
        if (vw <= 0.0f || vh <= 0.0f) return false;
    }

    int64_t sx = 0, sy = 0, sw = eff_iw, sh = eff_ih;
    if (s_st.scissor_valid) {
        sx = (int64_t)(s_st.scissor[0] * map_sx);
        sw = (int64_t)(s_st.scissor[2] * map_sx + 0.5f);
        sh = (int64_t)(s_st.scissor[3] * map_sy + 0.5f);
        int64_t sy_raw = (int64_t)(s_st.scissor[1] * map_sy);
        sy = flip_y ? (eff_ih - (sy_raw + sh)) : sy_raw;
        if (sx < 0) { sw += sx; sx = 0; }
        if (sy < 0) { sh += sy; sy = 0; }
        if (sx >= eff_iw || sy >= eff_ih || sw <= 0 || sh <= 0) return false;
        if (sx + sw > eff_iw) sw = eff_iw - sx;
        if (sy + sh > eff_ih) sh = eff_ih - sy;
        if (sw <= 0 || sh <= 0) return false;
    }

    float zn = s_st.depth_range[0];
    float zf = s_st.depth_range[1];
    if (zn < 0.0f) zn = 0.0f; else if (zn > 1.0f) zn = 1.0f;
    if (zf < 0.0f) zf = 0.0f; else if (zf > 1.0f) zf = 1.0f;

    if (!s_st.vp_cached ||
        s_st.last_vp[0] != vx || s_st.last_vp[1] != vy ||
        s_st.last_vp[2] != vw || s_st.last_vp[3] != vh ||
        s_st.last_vp[4] != zn || s_st.last_vp[5] != zf) {
        GX2ViewportReg vreg;
        memset(&vreg, 0, sizeof vreg);
        GX2InitViewportReg(&vreg, vx, vy, vw, vh, zn, zf);
        float zscale  = zf - zn;
        float zoffset = zn;
        memcpy(&vreg.pa_cl_vport_zscale,  &zscale,  4);
        memcpy(&vreg.pa_cl_vport_zoffset, &zoffset, 4);
        GX2SetViewportReg(&vreg);
        s_st.last_vp[0] = vx; s_st.last_vp[1] = vy;
        s_st.last_vp[2] = vw; s_st.last_vp[3] = vh;
        s_st.last_vp[4] = zn; s_st.last_vp[5] = zf;
        s_st.vp_cached = true;
    }

    uint32_t usx = (uint32_t)sx, usy = (uint32_t)sy, usw = (uint32_t)sw, ush = (uint32_t)sh;
    if (!s_st.scissor_cached ||
        s_st.last_scissor[0] != usx || s_st.last_scissor[1] != usy ||
        s_st.last_scissor[2] != usw || s_st.last_scissor[3] != ush) {
        GX2SetScissor(usx, usy, usw, ush);
        s_st.last_scissor[0] = usx; s_st.last_scissor[1] = usy;
        s_st.last_scissor[2] = usw; s_st.last_scissor[3] = ush;
        s_st.scissor_cached = true;
    }
    return true;
}

// Propagate active pass DRS scale metadata onto bound RT backends once a pass actually draws/clears.
static inline void apply_current_rt_drs(void) {
    if (s_st.cur_rt_drs_x < 0.999f || s_st.cur_rt_drs_y < 0.999f) {
        g_any_rt_drs_active = true;
        s_drs_active_ttl    = 2u;
    }
    for (int i = 0; i < s_st.rt_count && i < 8; i++) {
        if (s_st.bound_cb[i] && s_st.rt_color[i] && s_st.rt_color[i]->backend) {
            Gx2TexBackend *ctb = (Gx2TexBackend *)s_st.rt_color[i]->backend;
            ctb->drs_x = s_st.cur_rt_drs_x;
            ctb->drs_y = s_st.cur_rt_drs_y;
        }
    }
    if (s_st.bound_db && s_st.rt_depth && s_st.rt_depth->backend) {
        Gx2TexBackend *dtb = (Gx2TexBackend *)s_st.rt_depth->backend;
        dtb->drs_x = s_st.cur_rt_drs_x;
        dtb->drs_y = s_st.cur_rt_drs_y;
    }
}

static inline bool gx2_cb_same(const GX2ColorBuffer *a, const GX2ColorBuffer *b) {
    return a->surface.image    == b->surface.image &&
           a->surface.mipmaps  == b->surface.mipmaps &&
           a->surface.width    == b->surface.width &&
           a->surface.height   == b->surface.height &&
           a->surface.format   == b->surface.format &&
           a->surface.tileMode == b->surface.tileMode &&
           a->viewMip          == b->viewMip &&
           a->viewFirstSlice   == b->viewFirstSlice &&
           a->viewNumSlices    == b->viewNumSlices;
}

static inline bool gx2_db_same(const GX2DepthBuffer *a, const GX2DepthBuffer *b) {
    return a->surface.image    == b->surface.image &&
           a->surface.width    == b->surface.width &&
           a->surface.height   == b->surface.height &&
           a->surface.format   == b->surface.format &&
           a->surface.tileMode == b->surface.tileMode &&
           a->hiZPtr           == b->hiZPtr &&
           a->viewMip          == b->viewMip &&
           a->viewFirstSlice   == b->viewFirstSlice &&
           a->viewNumSlices    == b->viewNumSlices;
}

// Proven WHB/GX2 real-hardware requirement: restore GX2ContextState + UNIFORM_BLOCK shader mode
// FIRST when clobbered by GX2Clear*/GX2CopySurface*/GX2CopyColorBufferToScanBuffer, then bind
// deduplicated color + depth targets before draw.
static __attribute__((noinline)) void reassert_render_targets_and_viewport(void) {
    if (g_gx2.ctx_dirty) {
        gx2_restore_context_state();
        s_st.last_gpr_tier = 0;
        memset(s_st.last_hw_cb_valid, 0, sizeof s_st.last_hw_cb_valid);
        s_st.last_hw_db_valid = false;
        s_st.vp_cached        = false;
        s_st.scissor_cached   = false;
        s_st.dirty_flags     |= DIRTY_VP_SCISSOR | DIRTY_SHADER_BIND;
    }
    for (int i = 0; i < s_st.rt_count && i < 8; i++) {
        if (s_st.bound_cb[i]) {
            if (!s_st.last_hw_cb_valid[i] || !gx2_cb_same(&s_st.last_hw_cb[i], s_st.bound_cb[i])) {
                GX2SetColorBuffer(s_st.bound_cb[i], (GX2RenderTarget)i);
                s_st.last_hw_cb[i]       = *s_st.bound_cb[i];
                s_st.last_hw_cb_valid[i] = true;
            }
        }
    }
    GX2DepthBuffer *want_db = s_st.bound_db ? s_st.bound_db : &g_gx2.tv_db;
    if (!s_st.last_hw_db_valid || !gx2_db_same(&s_st.last_hw_db, want_db)) {
        GX2SetDepthBuffer(want_db);
        s_st.last_hw_db       = *want_db;
        s_st.last_hw_db_valid = true;
    }
}

static __attribute__((noinline)) void bind_fixed_function_state(uint32_t ff_mask) {
    // 1. Fine-grained Color / ChannelMask / Blend / BlendColor / AlphaTest (with HW-value dedup)
    if (ff_mask & (DIRTY_FF_CMASK | DIRTY_FF_BLEND)) {
        uint8_t active_rt_mask = 0u;
        for (int i = 0; i < s_st.rt_count && i < 8; i++) {
            if (s_st.bound_cb[i]) active_rt_mask |= (uint8_t)(1u << i);
        }
        if (ff_mask & DIRTY_FF_CMASK) {
            uint32_t hw_cmask = 0u;
            if (active_rt_mask != 0u) {
                for (int i = 0; i < 8; i++) {
                    uint32_t ps_mask = (s_st.cur_fs_omap_target >> (i * 4)) & 0xFu;
                    if (((active_rt_mask >> i) & 1u) && ps_mask) {
                        hw_cmask |= ((s_st.channel_mask >> (i * 4)) & 0xFu) << (i * 4);
                    }
                }
            }
            if (!s_st.last_hw_cmask_valid || s_st.last_hw_cmask != hw_cmask) {
                GX2SetTargetChannelMasks(
                    (GX2ChannelMask)((hw_cmask >>  0) & 0xFu),
                    (GX2ChannelMask)((hw_cmask >>  4) & 0xFu),
                    (GX2ChannelMask)((hw_cmask >>  8) & 0xFu),
                    (GX2ChannelMask)((hw_cmask >> 12) & 0xFu),
                    (GX2ChannelMask)((hw_cmask >> 16) & 0xFu),
                    (GX2ChannelMask)((hw_cmask >> 20) & 0xFu),
                    (GX2ChannelMask)((hw_cmask >> 24) & 0xFu),
                    (GX2ChannelMask)((hw_cmask >> 28) & 0xFu));
                s_st.last_hw_cmask       = hw_cmask;
                s_st.last_hw_cmask_valid = true;
            }
        }
        if (ff_mask & DIRTY_FF_BLEND) {
            if (active_rt_mask == 0u) {
                uint16_t cc = 0u;
                if (!s_st.last_hw_color_ctrl_valid || s_st.last_hw_color_ctrl != cc) {
                    GX2SetColorControl(GX2_LOGIC_OP_COPY, 0, GX2_DISABLE, GX2_DISABLE);
                    s_st.last_hw_color_ctrl       = cc;
                    s_st.last_hw_color_ctrl_valid = true;
                }
            } else {
                uint8_t blend_mask = s_st.color_state[0] & active_rt_mask;
                uint16_t cc = (uint16_t)(0x100u | blend_mask);
                if (!s_st.last_hw_color_ctrl_valid || s_st.last_hw_color_ctrl != cc) {
                    GX2SetColorControl(GX2_LOGIC_OP_COPY, blend_mask, GX2_DISABLE, GX2_ENABLE);
                    s_st.last_hw_color_ctrl       = cc;
                    s_st.last_hw_color_ctrl_valid = true;
                }
                uint8_t emit_mask = blend_mask & s_st.dirty_blend_mask;
                if (emit_mask) {
                    for (int i = 0; i < s_st.rt_count && i < 8; i++) {
                        if ((emit_mask >> i) & 1u) {
                            const uint8_t *b = s_st.blend[i];
                            GX2SetBlendControl((GX2RenderTarget)i,
                                               map_blend_factor(b[1]), map_blend_factor(b[2]), map_blend_op(b[5]),
                                               GX2_ENABLE,
                                               map_blend_factor(b[3]), map_blend_factor(b[4]), map_blend_op(b[6]));
                        }
                    }
                    s_st.dirty_blend_mask &= (uint8_t)~emit_mask;
                }
            }
        }
    }
    if (ff_mask & DIRTY_FF_BCOLOR) {
        if (!s_st.last_hw_bcolor_valid ||
            memcmp(s_st.last_hw_bcolor, s_st.blend_color, 16) != 0) {
            GX2SetBlendConstantColor(s_st.blend_color[0], s_st.blend_color[1],
                                     s_st.blend_color[2], s_st.blend_color[3]);
            memcpy(s_st.last_hw_bcolor, s_st.blend_color, 16);
            s_st.last_hw_bcolor_valid = true;
        }
    }
    if (ff_mask & DIRTY_FF_ATEST) {
        uint8_t atest = s_st.color_state[2];
        uint8_t hw_at = (atest != 0u && atest != 8u) ? atest : 0u;
        float   hw_ar = hw_at ? s_st.alpha_ref : 0.0f;
        if (!s_st.last_hw_atest_valid || s_st.last_hw_atest != hw_at ||
            (hw_at && s_st.last_hw_aref != hw_ar)) {
            if (hw_at) {
                GX2SetAlphaTest(GX2_ENABLE, map_compare(hw_at), hw_ar);
            } else {
                GX2SetAlphaTest(GX2_DISABLE, GX2_COMPARE_FUNC_ALWAYS, 0.0f);
            }
            s_st.last_hw_atest       = hw_at;
            s_st.last_hw_aref        = hw_ar;
            s_st.last_hw_atest_valid = true;
        }
    }

    // 2. Depth & stencil
    bool has_depth   = (s_st.bound_db != NULL);
    BOOL d_test      = (has_depth && s_st.ds_state[0]) ? GX2_ENABLE : GX2_DISABLE;
    BOOL d_write     = (d_test && s_st.ds_state[1]) ? GX2_ENABLE : GX2_DISABLE;
    bool equal_slack = (d_test && !d_write && s_st.ds_state[2] == 3u);
    if (ff_mask & DIRTY_FF_DS) {
        bool has_stencil = has_depth && s_st.rt_depth && nvn_format_has_stencil(s_st.rt_depth->format);
        GX2CompareFunction d_func = d_test
                                  ? (equal_slack ? GX2_COMPARE_FUNC_LEQUAL : map_compare(s_st.ds_state[2]))
                                  : GX2_COMPARE_FUNC_ALWAYS;
        BOOL s_test  = (has_stencil && s_st.ds_state[3]) ? GX2_ENABLE : GX2_DISABLE;
        if (s_test) {
            s_st.last_hw_ds_only_valid = false;
            uint32_t ops = (uint32_t)s_st.ds_state[5]
                         | ((uint32_t)s_st.ds_state[6] << 8)
                         | ((uint32_t)s_st.ds_state[7] << 16);
            GX2SetDepthStencilControl(d_test, d_write, d_func, GX2_ENABLE, GX2_ENABLE,
                                      map_compare(s_st.ds_state[4] & 0xFu),
                                      map_stencil((uint8_t)((ops >> 8) & 0xFu)),
                                      map_stencil((uint8_t)((ops >> 4) & 0xFu)),
                                      map_stencil((uint8_t)(ops & 0xFu)),
                                      map_compare((uint8_t)(s_st.ds_state[4] >> 4)),
                                      map_stencil((uint8_t)((ops >> 20) & 0xFu)),
                                      map_stencil((uint8_t)((ops >> 16) & 0xFu)),
                                      map_stencil((uint8_t)((ops >> 12) & 0xFu)));
            GX2SetStencilMask(s_st.stencil_val_mask[0], s_st.stencil_mask[0], s_st.stencil_ref[0],
                              s_st.stencil_val_mask[1], s_st.stencil_mask[1], s_st.stencil_ref[1]);
        } else {
            uint32_t ds_key = ((uint32_t)(d_test != 0) << 0)
                            | ((uint32_t)(d_write != 0) << 1)
                            | ((uint32_t)d_func << 2);
            if (!s_st.last_hw_ds_only_valid || s_st.last_hw_ds_only != ds_key) {
                GX2SetDepthOnlyControl(d_test, d_write, d_func);
                s_st.last_hw_ds_only       = ds_key;
                s_st.last_hw_ds_only_valid = true;
            }
        }
        if (equal_slack != s_st.last_equal_slack) {
            s_st.last_equal_slack = equal_slack;
            ff_mask |= DIRTY_FF_POLY;
        }
    }

    // 3. Polygon, cull & offset state
    if (ff_mask & DIRTY_FF_POLY) {
        s_st.last_equal_slack = equal_slack;
        bool flip_y    = (g_nvn_window_origin == 0u);
        bool front_ccw = (s_st.poly_state[1] != 0u) != flip_y;
        GX2FrontFace ff = front_ccw ? GX2_FRONT_FACE_CCW : GX2_FRONT_FACE_CW;
        BOOL cull_front = (s_st.poly_state[0] == 1u || s_st.poly_state[0] == 3u) ? GX2_ENABLE : GX2_DISABLE;
        BOOL cull_back  = (s_st.poly_state[0] == 2u || s_st.poly_state[0] == 3u) ? GX2_ENABLE : GX2_DISABLE;
        GX2PolygonMode pm = (s_st.poly_state[2] == 0u) ? GX2_POLYGON_MODE_POINT
                          : (s_st.poly_state[2] == 1u) ? GX2_POLYGON_MODE_LINE
                          : GX2_POLYGON_MODE_TRIANGLE;
        uint8_t offset_bit = (s_st.poly_state[2] <= 2u) ? (uint8_t)(1u << s_st.poly_state[2]) : 4u;
        bool game_po = (s_st.poly_state[3] & offset_bit) != 0u;
        BOOL po_en   = (game_po || equal_slack) ? GX2_ENABLE : GX2_DISABLE;
        uint32_t poly_key = ((uint32_t)ff & 1u)
                          | ((uint32_t)(cull_front != 0) << 1)
                          | ((uint32_t)(cull_back  != 0) << 2)
                          | ((uint32_t)pm << 3)
                          | ((uint32_t)(po_en != 0) << 6);
        if (!s_st.last_hw_poly_valid || s_st.last_hw_poly != poly_key) {
            GX2SetPolygonControl(ff, cull_front, cull_back,
                                 pm != GX2_POLYGON_MODE_TRIANGLE ? GX2_ENABLE : GX2_DISABLE,
                                 pm, pm, po_en, po_en, GX2_DISABLE);
            s_st.last_hw_poly       = poly_key;
            s_st.last_hw_poly_valid = true;
        }
        if (po_en) {
            float factor = game_po ? s_st.poly_offset[0] : 0.0f;
            float units  = game_po ? s_st.poly_offset[1] : 0.0f;
            float clamp  = game_po ? s_st.poly_offset[2] : 0.0f;
            if (equal_slack) {
                units -= 8.0f; // covers 0..4 ULP Metal fastMath tolerance after R123 OP3 T-slot shader fix
                clamp  = 0.0f;
            }
            if (!s_st.last_hw_po_valid ||
                s_st.last_hw_po_units  != units ||
                s_st.last_hw_po_factor != factor ||
                s_st.last_hw_po_clamp  != clamp) {
                GX2SetPolygonOffset(units, factor, units, factor, clamp);
                s_st.last_hw_po_units  = units;
                s_st.last_hw_po_factor = factor;
                s_st.last_hw_po_clamp  = clamp;
                s_st.last_hw_po_valid  = true;
            }
        }
    }

    // 4. Misc (alpha-to-coverage + split line width / point size HW dedup)
    if (ff_mask & DIRTY_FF_MISC) {
        uint8_t hw_a2c = s_st.ms_state.a2c ? 1u : 0u;
        if (!s_st.last_hw_a2c_valid || s_st.last_hw_a2c != hw_a2c) {
            GX2SetAlphaToMask(hw_a2c ? GX2_ENABLE : GX2_DISABLE,
                              GX2_ALPHA_TO_MASK_MODE_DITHER_0);
            s_st.last_hw_a2c       = hw_a2c;
            s_st.last_hw_a2c_valid = true;
        }
        if (s_st.line_width_cached &&
            (!s_st.last_hw_line_width_valid || s_st.last_hw_line_width != s_st.last_line_width)) {
            GX2SetLineWidth(s_st.last_line_width);
            s_st.last_hw_line_width       = s_st.last_line_width;
            s_st.last_hw_line_width_valid = true;
        }
        if (s_st.point_size_cached &&
            (!s_st.last_hw_point_size_valid || s_st.last_hw_point_size != s_st.last_point_size)) {
            GX2SetPointSize(s_st.last_point_size, s_st.last_point_size);
            s_st.last_hw_point_size       = s_st.last_point_size;
            s_st.last_hw_point_size_valid = true;
        }
    }
}

static inline void copy_le32_to_be32(uint8_t *dst, const uint8_t *src, size_t nbytes) {
    size_t nwords = nbytes >> 2;
    uint32_t *dw = (uint32_t *)dst;
    size_t i = 0;
#ifdef __WIIU__
    const uint8_t *p = src;
    size_t n8 = nwords >> 3;
    if (n8) {
        uint32_t o4 = 4u, o8 = 8u, o12 = 12u;
        uint32_t *d = dw;
        for (size_t k = 0; k < n8; k++) {
            uint32_t w0, w1, w2, w3, w4, w5, w6, w7;
            const uint8_t *p1 = p + 16u;
            __asm__(
                "lwbrx %0, 0, %8\n\t"
                "lwbrx %1, %10, %8\n\t"
                "lwbrx %2, %11, %8\n\t"
                "lwbrx %3, %12, %8\n\t"
                "lwbrx %4, 0, %9\n\t"
                "lwbrx %5, %10, %9\n\t"
                "lwbrx %6, %11, %9\n\t"
                "lwbrx %7, %12, %9"
                : "=&r"(w0), "=&r"(w1), "=&r"(w2), "=&r"(w3),
                  "=&r"(w4), "=&r"(w5), "=&r"(w6), "=&r"(w7)
                : "r"(p), "r"(p1), "b"(o4), "b"(o8), "b"(o12),
                  "m"(*(const char (*)[32])p));
            d[0] = w0; d[1] = w1; d[2] = w2; d[3] = w3;
            d[4] = w4; d[5] = w5; d[6] = w6; d[7] = w7;
            p += 32u;
            d += 8u;
        }
        i = n8 << 3;
    }
    for (; i < nwords; i++) {
        uint32_t w;
        __asm__("lwbrx %0, 0, %1" : "=r"(w) : "r"(p), "m"(*(const uint32_t *)p));
        dw[i] = w;
        p += 4u;
    }
#else
    const uint32_t *sw = (const uint32_t *)src;
    for (; i + 4u <= nwords; i += 4u) {
        uint32_t w0 = __builtin_bswap32(sw[i + 0u]);
        uint32_t w1 = __builtin_bswap32(sw[i + 1u]);
        uint32_t w2 = __builtin_bswap32(sw[i + 2u]);
        uint32_t w3 = __builtin_bswap32(sw[i + 3u]);
        dw[i + 0u] = w0;
        dw[i + 1u] = w1;
        dw[i + 2u] = w2;
        dw[i + 3u] = w3;
    }
    for (; i < nwords; i++) {
        dw[i] = __builtin_bswap32(sw[i]);
    }
#endif
    size_t tail = nbytes & 3u;
    if (tail) memcpy(dst + (nwords << 2), src + (nwords << 2), tail);
}

static inline void set_stage_ubo_dedup(int stage, uint32_t slot, uint32_t size, const void *ptr) {
    if (!ptr || (uint32_t)stage >= 2u || slot >= 16u) return;
    if (s_st.last_ubo[stage][slot].ptr == ptr && s_st.last_ubo[stage][slot].size >= size) {
        return;
    }
    s_st.last_ubo[stage][slot].ptr       = ptr;
    s_st.last_ubo[stage][slot].size      = size;
    s_st.last_ubo[stage][slot].guest_src = NULL;
    s_st.last_ubo[stage][slot].guest_sz  = 0ull;
#if GX2_PROF
    s_prof.ubo_gx2_calls++;
#if GX2_PROF_SUBDRAW
    uint64_t _ts0 = prof_now();
#endif
#endif
    if (stage == 0) GX2SetVertexUniformBlock(slot, size, (void *)ptr);
    else            GX2SetPixelUniformBlock(slot, size, (void *)ptr);
#if GX2_PROF && GX2_PROF_SUBDRAW
    s_prof.ubo_set_ns += prof_now() - _ts0;
#endif
}

static inline void set_stage_tex_smp_dedup(int stage, uint32_t unit, const GX2Texture *tex, const GX2Sampler *smp) {
    if (stage >= 2 || unit >= 16u) return;
    if (tex && s_st.last_tex[stage][unit] != tex) {
        s_st.last_tex[stage][unit]       = tex;
        s_st.last_tex2d[stage][unit].src = NULL;
        if (stage == 0) GX2SetVertexTexture((GX2Texture *)tex, unit);
        else            GX2SetPixelTexture((GX2Texture *)tex, unit);
    }
    if (smp && s_st.last_smp[stage][unit] != smp) {
        s_st.last_smp[stage][unit] = smp;
        if (stage == 0) GX2SetVertexSampler((GX2Sampler *)smp, unit);
        else            GX2SetPixelSampler((GX2Sampler *)smp, unit);
    }
}

static inline void set_stage_aux_tex_smp_dedup(int stage, uint32_t unit, const GX2Texture *tex, const GX2Sampler *smp) {
    if (stage < 2 && unit < 16u) {
        s_st.last_tex_slot[stage][unit].handle = 0ull;
        s_st.last_tex_slot[stage][unit].tb     = NULL;
        s_st.rt_bound_tex_mask[stage]         &= ~(1u << unit);
    }
    set_stage_tex_smp_dedup(stage, unit, tex, smp);
}

static inline void set_attrib_buf_dedup(uint32_t slot, uint32_t size, uint32_t stride, const void *ptr) {
    if (!ptr) return;
    if (slot < 16u) {
        if (s_st.last_vbo[slot].ptr == ptr &&
            s_st.last_vbo[slot].size == size &&
            s_st.last_vbo[slot].stride == stride) {
            return;
        }
        s_st.last_vbo[slot].ptr        = ptr;
        s_st.last_vbo[slot].size       = size;
        s_st.last_vbo[slot].stride     = stride;
        s_st.last_vbo[slot].guest_addr = 0ull;
    }
    GX2SetAttribBuffer(slot, size, stride, (void *)ptr);
}

static __attribute__((noinline)) float *get_rscale_ubo_for_prog(const Gx2ShaderProg *sp, float sx, float sy) {
    // Fast path when no RT in this frame (or previous frame) has active DRS < 1.0:
    // skip the per-texture DRS scan completely!
    if (__builtin_expect(!g_any_rt_drs_active, 1)) {
        if (__builtin_expect(sx == 1.0f && sy == 1.0f && s_st.rscale_step_ubo[RSCALE_STEP_FULL], 1)) {
            return s_st.rscale_step_ubo[RSCALE_STEP_FULL];
        }
        if (sx == sy) {
            for (uint32_t st = 0; st < RSCALE_STEP_COUNT; st++) {
                if (sx == s_rscale_steps[st] && s_st.rscale_step_ubo[st]) {
                    return s_st.rscale_step_ubo[st];
                }
            }
        }
    }

    // Check if any bound FS texture for this program is a DRS-scaled RT (tb->drs_x/y < 1.0)
    uint32_t tex_mask = 0u;
    float    tex_dx[SHADER_PAK_MAX_TEX];
    float    tex_dy[SHADER_PAK_MAX_TEX];
    uint32_t tex_w[SHADER_PAK_MAX_TEX];
    uint32_t tex_h[SHADER_PAK_MAX_TEX];
    if (g_any_rt_drs_active && sp) {
        uint32_t tcnt = sp->tex_cnt[1];
        for (uint32_t i = 0; i < tcnt; i++) {
            uint8_t unit  = sp->tex_unit[1][i];
            uint8_t tslot = sp->tex_tslot[1][i];
            if (unit >= 16u || tslot >= SHADER_PAK_MAX_TEX) continue;
            Gx2TexBackend *tb = s_st.last_tex_slot[1][unit].tb;
            if (tb && (tb->drs_x < 0.999f || tb->drs_y < 0.999f)) {
                tex_mask      |= (1u << tslot);
                tex_dx[tslot]  = tb->drs_x;
                tex_dy[tslot]  = tb->drs_y;
                tex_w[tslot]   = tb->width;
                tex_h[tslot]   = tb->height;
            }
        }
    }

    // 95% fast path: no sampled DRS RTs -> pick one of the 7 static pre-flushed MEM2 step UBOs!
    if (tex_mask == 0u && sx == sy) {
        for (uint32_t st = 0; st < RSCALE_STEP_COUNT; st++) {
            if (sx == s_rscale_steps[st] && s_st.rscale_step_ubo[st]) {
                return s_st.rscale_step_ubo[st];
            }
        }
    }

    // Build hash key for 16-slot static MEM2 composite/post-process cache
    uint32_t sx_bits, sy_bits;
    memcpy(&sx_bits, &sx, 4);
    memcpy(&sy_bits, &sy, 4);
    uint64_t kh = fnv64_init();
    kh = fnv64_u32(kh, sx_bits);
    kh = fnv64_u32(kh, sy_bits);
    kh = fnv64_u32(kh, tex_mask);
    uint32_t m = tex_mask;
    while (m) {
        uint32_t ts = (uint32_t)__builtin_ctz(m);
        m &= m - 1u;
        uint32_t dxb, dyb;
        memcpy(&dxb, &tex_dx[ts], 4);
        memcpy(&dyb, &tex_dy[ts], 4);
        kh = fnv64_u32(kh, dxb);
        kh = fnv64_u32(kh, dyb);
        kh = fnv64_u32(kh, tex_w[ts]);
        kh = fnv64_u32(kh, tex_h[ts]);
    }

    for (uint32_t i = 0; i < RSCALE_CACHE_CAP; i++) {
        const RscaleUboSlot *e = &s_st.rscale_cache[i];
        if (!e->used || e->key_hash != kh || e->sx != sx || e->sy != sy || e->tex_mask != tex_mask) {
            continue;
        }
        bool match = true;
        uint32_t cm = tex_mask;
        while (cm) {
            uint32_t ts = (uint32_t)__builtin_ctz(cm);
            cm &= cm - 1u;
            if (e->tex_dx[ts] != tex_dx[ts] || e->tex_dy[ts] != tex_dy[ts] ||
                e->tex_w[ts] != tex_w[ts] || e->tex_h[ts] != tex_h[ts]) {
                match = false;
                break;
            }
        }
        if (match) return e->buf;
    }

    uint32_t slot = RSCALE_CACHE_CAP;
    for (uint32_t i = 0; i < RSCALE_CACHE_CAP; i++) {
        if (!s_st.rscale_cache[i].used) { slot = i; break; }
    }
    if (slot >= RSCALE_CACHE_CAP) {
        slot = s_st.rscale_cache_rr++ & (RSCALE_CACHE_CAP - 1u);
        if (s_st.rscale_cache[slot].buf) {
            OSTime ts = g_gx2.initialized ? (GX2GetLastSubmittedTimeStamp() + 1) : 0;
            gx2_defer_free_mem2(s_st.rscale_cache[slot].buf, ts);
            s_st.rscale_cache[slot].buf  = NULL;
            s_st.rscale_cache[slot].used = false;
        }
    }
    float *buf = (float *)wiiu_mem2_alloc(1280u, GX2_UNIFORM_BLOCK_ALIGNMENT);
    if (!buf) return s_st.rscale_step_ubo[RSCALE_STEP_FULL];
    if (s_st.rscale_step_ubo[RSCALE_STEP_FULL]) {
        memcpy(buf, s_st.rscale_step_ubo[RSCALE_STEP_FULL], 1280u);
    } else {
        memset(buf, 0, 1280u);
        uint8_t *rb = (uint8_t *)buf;
        const uint32_t one_f32 = 0x3F800000u;
        for (uint32_t j = 1u; j <= 64u; j++) {
            uint8_t *row = rb + j * 16u;
            le_st32(row +  0, one_f32);
            le_st32(row +  4, one_f32);
            le_st32(row +  8, one_f32);
            le_st32(row + 12, one_f32);
        }
    }
    uint8_t *rb = (uint8_t *)buf;
    le_st32(rb +  0, sx_bits);
    le_st32(rb +  4, sy_bits);
    le_st32(rb +  8, 0u);
    le_st32(rb + 12, 0u);

    // Populate rscale[tslot + 1] = (drs_x, drs_y, drs_x - 0.5/w, drs_y - 0.5/h) half-texel bilinear clamp!
    uint32_t pm = tex_mask;
    while (pm) {
        uint32_t ts = (uint32_t)__builtin_ctz(pm);
        pm &= pm - 1u;
        float dx = tex_dx[ts];
        float dy = tex_dy[ts];
        float cx = (dx < 0.999f && tex_w[ts] > 0u) ? (dx - 0.5f / (float)tex_w[ts]) : dx;
        float cy = (dy < 0.999f && tex_h[ts] > 0u) ? (dy - 0.5f / (float)tex_h[ts]) : dy;
        if (cx < 0.0f) cx = 0.0f;
        if (cy < 0.0f) cy = 0.0f;
        uint32_t b0, b1, b2, b3;
        memcpy(&b0, &dx, 4);
        memcpy(&b1, &dy, 4);
        memcpy(&b2, &cx, 4);
        memcpy(&b3, &cy, 4);
        uint8_t *row = rb + (ts + 1u) * 16u;
        le_st32(row +  0, b0);
        le_st32(row +  4, b1);
        le_st32(row +  8, b2);
        le_st32(row + 12, b3);
    }

    GX2Invalidate(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK, buf, 1280u);
    RscaleUboSlot *dst_slot = &s_st.rscale_cache[slot];
    dst_slot->used     = true;
    dst_slot->key_hash = kh;
    dst_slot->sx       = sx;
    dst_slot->sy       = sy;
    dst_slot->tex_mask = tex_mask;
    uint32_t sm = tex_mask;
    while (sm) {
        uint32_t ts = (uint32_t)__builtin_ctz(sm);
        sm &= sm - 1u;
        dst_slot->tex_dx[ts] = tex_dx[ts];
        dst_slot->tex_dy[ts] = tex_dy[ts];
        dst_slot->tex_w[ts]  = tex_w[ts];
        dst_slot->tex_h[ts]  = tex_h[ts];
    }
    dst_slot->buf = buf;
    return buf;
}

static __attribute__((noinline)) uint8_t *ubo_ring_alloc(uint32_t size, uint32_t align) {
    if (!s_st.ubo_ring || size == 0u || size > s_st.ubo_ring_half_cap) return NULL;
    if (align < 256u) align = 256u;
    uint32_t pos = (s_st.ubo_ring_pos + (align - 1u)) & ~(align - 1u);
    if (__builtin_expect(pos + size > s_st.ubo_ring_half_cap, 0)) {
        // Flush any dirty writes in the current half BEFORE GX2Flush() + ring flip!
        ubo_ring_flush_dirty();
#if GX2_PROF
        s_prof.ring_bytes_frame += s_st.ubo_ring_pos;
        s_prof.ubo_wraps++;
#endif
        uint32_t cur_half = s_st.ubo_ring_half;
        if (s_st.ubo_ring_pos > s_st.ubo_half_hwm[cur_half]) {
            s_st.ubo_half_hwm[cur_half] = s_st.ubo_ring_pos;
        }
        ubo_ring_record_fence(true);
        uint32_t next_half = (cur_half + 1u) % UBO_RING_SLOTS;
        ubo_ring_wait_reuse(next_half);
        s_st.ubo_ring_half = next_half;
        uint32_t prev_hwm = s_st.ubo_half_hwm[next_half];
        if (prev_hwm > 0u) {
            uint32_t inval_hwm = (prev_hwm + 255u) & ~255u;
            if (inval_hwm > s_st.ubo_ring_half_cap) inval_hwm = s_st.ubo_ring_half_cap;
            uint8_t *next_base = s_st.ubo_ring + (size_t)next_half * s_st.ubo_ring_half_cap;
#if GX2_PROF && GX2_PROF_SUBDRAW
            uint64_t _tui0 = prof_now();
#endif
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU |
                          GX2_INVALIDATE_MODE_UNIFORM_BLOCK |
                          GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER,
                          next_base, inval_hwm);
#if GX2_PROF
            s_prof.ubo_inval_calls++;
#if GX2_PROF_SUBDRAW
            s_prof.ubo_inval_ns += prof_now() - _tui0;
#endif
#endif
            s_st.ubo_half_hwm[next_half] = 0u;
        }
        g_gx2.frame_ubo_wraps++;
        ubo_ring_caches_invalidate();
        // Surgical wrap invalidation: only clear last_ubo/last_vbo slots backed by ubo_ring;
        // dynamic tex2d textures live in dedicated fixed-slot MEM2 pools and stay intact!
        const uintptr_t ring_lo = (uintptr_t)s_st.ubo_ring;
        const uintptr_t ring_hi = ring_lo + (uintptr_t)UBO_RING_SIZE;
        for (int st = 0; st < 2; st++) {
            for (int sl = 0; sl < 16; sl++) {
                uintptr_t up = (uintptr_t)s_st.last_ubo[st][sl].ptr;
                if (up >= ring_lo && up < ring_hi) {
                    s_st.last_ubo[st][sl].ptr       = NULL;
                    s_st.last_ubo[st][sl].size      = 0u;
                    s_st.last_ubo[st][sl].guest_src = NULL;
                    s_st.last_ubo[st][sl].guest_sz  = 0ull;
                }
            }
        }
        for (int s = 0; s < 16; s++) {
            uintptr_t vp = (uintptr_t)s_st.last_vbo[s].ptr;
            if (vp >= ring_lo && vp < ring_hi) {
                s_st.last_vbo[s].ptr        = NULL;
                s_st.last_vbo[s].size       = 0u;
                s_st.last_vbo[s].stride     = 0u;
                s_st.last_vbo[s].guest_addr = 0ull;
                s_st.last_vbo[s].guest_size = 0ull;
                s_st.last_vbo[s].swap_sig   = 0ull;
            }
        }
        pos = 0u;
    }
    uint8_t *dst = s_st.ubo_ring + (size_t)s_st.ubo_ring_half * s_st.ubo_ring_half_cap + pos;
    s_st.ubo_ring_pos = pos + size;
    return dst;
}

static __attribute__((noinline)) void bind_zero_cbuf(int stage, uint8_t bind) {
    if (bind & SHADER_PAK_BIND_TEX_FLAG) {
        uint32_t tex_slot = (uint32_t)(bind & 0x7Fu);
        if (tex_slot >= 16u || !s_st.zero_cbuf_tex_buf) return;
        GX2Sampler *pt = s_st.default_smp_pt ? s_st.default_smp_pt : gx2_default_sampler(false);
        set_stage_aux_tex_smp_dedup(stage, tex_slot, &s_st.zero_cbuf_tex, pt);
    } else {
        if (!s_st.zero_ubo) return;
        set_stage_ubo_dedup(stage, (uint32_t)bind, 256u, s_st.zero_ubo);
    }
}

// Stage a single UBO into ubo_ring + s_ring_ubo_cache and mark dirty range (no immediate GX2Invalidate!).
static __attribute__((noinline)) uint8_t *stage_ubo_into_ring_cached(const uint8_t *src, uint32_t eff_sz, uint32_t sz,
                                                                     uint32_t set, uint32_t base, int reuse_slot) {
    uint8_t *dst = ubo_ring_alloc(sz, GX2_UNIFORM_BLOCK_ALIGNMENT);
    if (!dst) return NULL;
    uint32_t copy_sz = (eff_sz < sz) ? eff_sz : sz;
#if GX2_PROF && GX2_PROF_SUBDRAW
    uint64_t _tm0 = prof_now();
#endif
    memcpy(dst, src, copy_sz);
    if (copy_sz < sz) memset(dst + copy_sz, 0, sz - copy_sz);
#if GX2_PROF && GX2_PROF_SUBDRAW
    s_prof.ubo_cpy_ns += prof_now() - _tm0;
#endif
#if GX2_PROF
    s_prof.ubo_ring_misses++;
#endif
    ubo_ring_mark_dirty(dst, sz, GX2_INVALIDATE_MODE_UNIFORM_BLOCK);

    uint32_t pick;
    if (reuse_slot >= 0) {
        pick = (uint32_t)reuse_slot;
    } else {
        pick = base + (s_ring_ubo_rr[set]++ & (RING_UBO_WAYS - 1u));
        for (uint32_t w = 0; w < RING_UBO_WAYS; w++) {
            if (s_ring_ubo_cache[base + w].gen != s_ring_cache_gen) { pick = base + w; break; }
        }
    }
    RingUboCacheEntry *e = &s_ring_ubo_cache[pick];
    e->gen      = s_ring_cache_gen;
    e->sub_gen  = s_coh_sub_gen;
    e->src      = src;
    e->src_size = eff_sz;
    e->sz       = sz;
    e->dst      = dst;
    e->mut_gen  = s_cur_mut_gen;
    uint32_t p0 = 0xFFFFFFFFu, p1 = 0u;
    if (g_guest_arena && src >= g_guest_arena && src < g_guest_arena + g_guest_arena_size) {
        if (!coh_page_range(g_to_guest(src), (uint64_t)copy_sz, &p0, &p1)) {
            p0 = 0xFFFFFFFFu;
        }
    }
    e->p0       = p0;
    e->p1_delta = (p0 != 0xFFFFFFFFu && p1 >= p0) ? (uint16_t)(p1 - p0) : 0u;
    return dst;
}

static inline RingUboCacheEntry *ring_ubo_cache_lookup(const uint8_t *src, uint32_t eff_sz,
                                                       uint32_t base, int *out_reuse_slot) {
    int reuse = -1;
    uint32_t cur_gen = s_ring_cache_gen;
    for (uint32_t w = 0; w < RING_UBO_WAYS; w++) {
        RingUboCacheEntry *e = &s_ring_ubo_cache[base + w];
        if (e->src == src && e->gen == cur_gen && e->dst) {
            if (e->src_size < eff_sz) {
                if (reuse < 0) reuse = (int)(base + w);
                continue;
            }
            uint32_t ep1 = (e->p0 != 0xFFFFFFFFu) ? (e->p0 + (uint32_t)e->p1_delta) : 0u;
            if (!mut_gen_pages_clean(e->p0, ep1, e->mut_gen)) {
                e->gen = 0u;
                if (reuse < 0) reuse = (int)(base + w);
                continue;
            }
            if (__builtin_expect(e->sub_gen == s_coh_sub_gen, 1)) {
                e->mut_gen = s_cur_mut_gen;
                return e;
            }
            uint32_t hsz = (e->src_size < e->sz) ? e->src_size : e->sz;
            // The ring already holds an exact byte snapshot; compare it directly.
            // A sampled fingerprint could falsely reuse this entry after an interior write.
            if (memcmp(src, e->dst, hsz) == 0) {
                e->sub_gen = s_coh_sub_gen;
                e->mut_gen = s_cur_mut_gen;
                return e;
            }
            // Coherent UBO overwritten between mid-frame submits: invalidate stale ring entry & reuse slot!
            e->gen = 0u;
            if (reuse < 0) reuse = (int)(base + w);
            continue;
        }
    }
    if (out_reuse_slot) *out_reuse_slot = reuse;
    return NULL;
}

// Fill the extra sentinel row at y = data_rows (4,096 B) with a monotonic per-upload nonce
// at 16-byte stride (256 stores vs 1,024): touches every 16-byte chunk read by Cemu v2.6's
// _quickStochasticHash() with 4x fewer stores while staying 100% invisible to texelFetch().
static inline void fill_tex2d_sentinel_row(uint8_t *row_dst, uint32_t row_bytes) {
    uint32_t n = ++s_tex2d_nonce;
    if (__builtin_expect(n == 0u, 0)) n = ++s_tex2d_nonce;
    uint32_t *w      = (uint32_t *)row_dst;
    uint32_t  nwords = row_bytes >> 2;
    uint32_t  c      = 0u;
    const uint32_t k = 0x9e3779b9u;
    for (uint32_t i = 0u; i < nwords; i += 4u) {
        w[i] = n ^ c;
        c += k;
    }
}

static __attribute__((noinline)) void fill_tex2d_rows(uint8_t *dst, uint32_t img_sz, uint32_t dst_row,
                            const uint8_t *src, uint64_t src_size, bool is_host_be,
                            uint32_t row_bytes, uint32_t data_rows, bool write_sentinel,
                            uint32_t *io_prev_written) {
    size_t data_bytes = (size_t)data_rows * (size_t)dst_row;
    if (data_bytes > (size_t)img_sz) data_bytes = (size_t)img_sz;
    // On real Wii U (SQ_ENDIAN_NONE = 0), tex2d buffers store native LE words:
    //   LE src (!is_host_be) -> memcpy; BE src (is_host_be) -> bswap32.
    // On Cemu 2.6 (!g_gx2_is_real_wiiu), tex2d buffers store BE words:
    //   LE src (!is_host_be) -> bswap32; BE src (is_host_be) -> memcpy.
    const bool need_bswap = (is_host_be == g_gx2_is_real_wiiu);
    if (dst_row == row_bytes) {
        size_t copy_sz = (src_size < (uint64_t)data_bytes) ? (size_t)src_size : data_bytes;
        if (need_bswap) copy_le32_to_be32(dst, src, copy_sz);
        else            memcpy(dst, src, copy_sz);
        if (io_prev_written) {
            size_t prev_sz = (size_t)(*io_prev_written);
            if (prev_sz > data_bytes) prev_sz = data_bytes;
            if (copy_sz < prev_sz) memset(dst + copy_sz, 0, prev_sz - copy_sz);
            *io_prev_written = (uint32_t)copy_sz;
        } else if (copy_sz < data_bytes) {
            memset(dst + copy_sz, 0, data_bytes - copy_sz);
        }
    } else {
        uint64_t rem = src_size;
        const uint8_t *sp = src;
        uint32_t y = 0u;
        for (; y < data_rows && rem > 0; y++) {
            uint32_t chunk = (rem < row_bytes) ? (uint32_t)rem : row_bytes;
            uint8_t *row_dst = dst + (size_t)y * dst_row;
            if (need_bswap) copy_le32_to_be32(row_dst, sp, chunk);
            else            memcpy(row_dst, sp, chunk);
            if (chunk < dst_row) memset(row_dst + chunk, 0, dst_row - chunk);
            sp  += chunk;
            rem -= chunk;
        }
        size_t written = (size_t)y * dst_row;
        if (io_prev_written) {
            size_t prev_sz = (size_t)(*io_prev_written);
            if (prev_sz > data_bytes) prev_sz = data_bytes;
            if (written < prev_sz) memset(dst + written, 0, prev_sz - written);
            *io_prev_written = (uint32_t)written;
        } else if (written < data_bytes) {
            memset(dst + written, 0, data_bytes - written);
        }
    }
    if (!g_gx2_is_real_wiiu && write_sentinel && data_bytes + (size_t)dst_row <= (size_t)img_sz) {
        fill_tex2d_sentinel_row(dst + data_bytes, dst_row);
    }
}

// Fast multiplicative-hash lookup into stage-separated s_stage_tex2d_cache[stage] (128x4 = 512 entries/stage)
// with O(1) s_page_mut_gen validation and single-cacheline hot hits.
// Cross-submit validation: O(1) dirty_gen hit for !coh guest buffers; early-exit bswap32/memcmp compare for coh!
static inline RingTex2dCacheEntry *ring_tex2d_lookup(int stage, const uint8_t *src, uint32_t eff_sz,
                                                     bool is_host_be, uint32_t tex_w, uint32_t max_tex_h,
                                                     uint32_t *out_set, uint32_t *out_base) {
    uint32_t st_idx = (stage == 0) ? 0u : 1u;
    Tex2dPool *pool = (stage == 0) ? &s_vs_tex2d_pool : &s_fs_tex2d_pool;
    uint32_t kh = (((uint32_t)(uintptr_t)src >> 4) ^ (eff_sz >> 4) ^ (is_host_be ? 1u : 0u)) * 0x9e3779b1u;
    uint32_t set  = (kh >> 25) & (RING_TEX2D_SETS - 1u);
    uint32_t base = set * RING_TEX2D_WAYS;
    if (out_set)  *out_set  = set;
    if (out_base) *out_base = base;
    RingTex2dCacheEntry *tbl = s_stage_tex2d_cache[st_idx];
    uint32_t want_gen = pool->cache_gen;
    for (uint32_t w = 0; w < RING_TEX2D_WAYS; w++) {
        RingTex2dCacheEntry *e = &tbl[base + w];
        if (e->src == src &&
            e->gen == want_gen &&
            e->src_size == eff_sz &&
            e->slot != NULL &&
            e->tex_w == (uint16_t)tex_w &&
            e->max_tex_h == (uint16_t)max_tex_h &&
            e->is_host_be == is_host_be) {
            if (!mut_gen_pages_clean(e->p0, e->p1, e->mut_gen)) {
                invalidate_last_tex_ptr(&e->slot->tex);
                e->gen = 0u;
                return NULL;
            }
            if (e->sub_gen == s_coh_sub_gen) {
                e->mut_gen = s_cur_mut_gen;
                return e;
            }
            if (e->is_guest && !e->is_coh) {
                bool coh = false;
                uint32_t dgen = gx2_guest_dirty_gen_at(g_to_guest(src), (uint64_t)eff_sz, &coh);
                if (!coh && dgen == e->dirty_gen) {
                    e->sub_gen = s_coh_sub_gen;
                    e->mut_gen = s_cur_mut_gen;
                    return e;
                }
                invalidate_last_tex_ptr(&e->slot->tex);
                e->gen = 0u;
                return NULL;
            }
            bool match;
            if (e->quick_hash == 0ull) {
                const uint8_t *img = e->slot->buf;
                const bool need_bswap = (e->is_host_be == g_gx2_is_real_wiiu);
                match = need_bswap
                    ? buf_eq_bswap32(src, img, eff_sz)
                    : (memcmp(src, img, (size_t)eff_sz) == 0);
            } else {
                match = (ubo_quick_hash(src, (uint64_t)eff_sz) == e->quick_hash);
            }
            if (match) {
                e->sub_gen = s_coh_sub_gen;
                e->mut_gen = s_cur_mut_gen;
                return e;
            }
            // Coherent UI/font UBO overwritten across mid-frame submits: invalidate stale tex2d entry!
            invalidate_last_tex_ptr(&e->slot->tex);
            e->gen = 0u;
            return NULL;
        }
    }
    return NULL;
}

static __attribute__((noinline)) RingTex2dCacheEntry *ring_tex2d_stage(int stage, const uint8_t *src, uint32_t eff_sz,
                                                                       bool is_host_be, uint32_t tex_w, uint32_t max_tex_h,
                                                                       uint32_t set, uint32_t base,
                                                                       uint32_t *out_img_sz) {
    uint32_t   st_idx = (stage == 0) ? 0u : 1u;
    Tex2dPool *pool   = (stage == 0) ? &s_vs_tex2d_pool : &s_fs_tex2d_pool;
    uint32_t   tier   = tex2d_tier_for_size(eff_sz);
    if (tier > TEX2D_TIER_M) tier = TEX2D_TIER_M;

    Tex2dPoolSlot *slot = tex2d_pool_alloc(pool, tier);
    if (!slot) return NULL;
    if (out_img_sz) *out_img_sz = slot->img_sz;

    uint32_t row_bytes = tex_w << 4;
    fill_tex2d_rows(slot->buf, slot->img_sz, slot->dst_row, src, (uint64_t)eff_sz,
                    is_host_be, row_bytes, slot->data_rows, true, &slot->prev_written_bytes);
    tex2d_pool_mark_dirty(pool, tier, slot);

    // Pick cache slot AFTER tex2d_pool_alloc (in case it wrapped and bumped pool->cache_gen)
    uint32_t cur_gen = pool->cache_gen;
    RingTex2dCacheEntry *tbl = s_stage_tex2d_cache[st_idx];
    uint32_t pick = base + (s_stage_tex2d_rr[st_idx][set]++ & (RING_TEX2D_WAYS - 1u));
    for (uint32_t w = 0; w < RING_TEX2D_WAYS; w++) {
        if (tbl[base + w].gen != cur_gen) {
            pick = base + w;
            break;
        }
    }
    RingTex2dCacheEntry *ce = &tbl[pick];
    ce->gen        = cur_gen;
    ce->sub_gen    = s_coh_sub_gen;
    ce->src        = src;
    ce->src_size   = eff_sz;
    // Direct compare against slot->buf[0..eff_sz) when contiguous; fallback hash only for non-contiguous layouts
    uint32_t data_bytes = slot->data_rows * slot->dst_row;
    ce->quick_hash = (slot->dst_row == row_bytes && (uint64_t)eff_sz <= (uint64_t)data_bytes)
                   ? 0ull : ubo_quick_hash(src, (uint64_t)eff_sz);
    ce->tex_w      = (uint16_t)tex_w;
    ce->max_tex_h  = (uint16_t)max_tex_h;
    ce->is_host_be = is_host_be;
    ce->mut_gen    = s_cur_mut_gen;
    uint32_t p0 = 0xFFFFFFFFu, p1 = 0u;
    bool is_guest = false;
    bool is_coh   = true;
    uint32_t dgen = 0u;
    if (g_guest_arena && src >= g_guest_arena && src < g_guest_arena + g_guest_arena_size) {
        uint64_t ga = g_to_guest(src);
        is_guest = true;
        dgen = gx2_guest_dirty_gen_at(ga, (uint64_t)eff_sz, &is_coh);
        if (!coh_page_range(ga, (uint64_t)eff_sz, &p0, &p1)) {
            p0 = 0xFFFFFFFFu;
        }
    }
    ce->p0        = p0;
    ce->p1        = p1;
    ce->is_guest  = is_guest;
    ce->is_coh    = is_coh;
    ce->dirty_gen = dgen;
    ce->slot      = slot;
    return ce;
}

static __attribute__((noinline)) void bind_raw_ubo_block(int stage, uint32_t gx2_slot,
                                                         const uint8_t *src, uint64_t src_size,
                                                         uint32_t max_sz) {
    if (!src || !src_size) {
        if (s_st.zero_ubo) {
            set_stage_ubo_dedup(stage, gx2_slot, 256u, s_st.zero_ubo);
        }
        return;
    }
    uint32_t clamp_sz = (max_sz && max_sz <= 65536u) ? max_sz : 65536u;
    uint32_t eff_sz   = (src_size > (uint64_t)clamp_sz) ? clamp_sz : (uint32_t)src_size;
    uint32_t sz       = (eff_sz + 255u) & ~255u;
    // Ultra-fast per-slot superset dedup BEFORE page table / flush / ring copy!
    if (stage < 2 && gx2_slot < 16u &&
        s_st.last_ubo[stage][gx2_slot].guest_src == src &&
        s_st.last_ubo[stage][gx2_slot].size >= sz &&
        s_st.last_ubo[stage][gx2_slot].guest_sz >= (uint64_t)eff_sz) {
        return;
    }

    // Zero-copy MEM2 UBO fast path (allows src_size > clamp_sz clamped to sz):
    // 1. Check packed 4 KiB s_coh_zc_entry[cp0] FIRST:
    //    - state == 3 (banned UI ring / CPU-mutated): jump straight to ring-cache fallback!
    //    - COH_ENT_FRAME(ent0) == cur_f && st0 != 2u (already probed/failed this frame): fast-skip
    //      gx2_guest_range_is_coherent() + coh_zc_try_bind() straight to ring-cache fallback!
    //    - ent == PACK(2, cur_f) && slab(s) flushed: straight to set_stage_ubo_dedup (0 lwsyncs, 0 external calls)!
    // 2. Static non-coherent pools not mutated mid-replay
    // 3. Multi-buffered coherent pools (e.g. gsys 24 MiB ring) verified retired across frames by coh_zc_try_bind()
    //    with 64 KiB slab flushing (single-buffered/reused UI rings like nw::lyt stay in ubo_ring!)
    if (!s_force_guest_ubo_snapshot && g_guest_arena &&
        src >= g_guest_arena &&
        src < g_guest_arena + g_guest_arena_size &&
        ((uintptr_t)src & 255u) == 0u &&
        (size_t)(src - g_guest_arena) + (size_t)sz <= g_guest_arena_size) {
        uint64_t ga   = g_to_guest(src);
        uint32_t cp0  = (uint32_t)((ga - GUEST_LO) >> COH_PAGE_SHIFT);
        uint32_t cp1  = (uint32_t)(((ga + (uint64_t)sz - 1ull) - GUEST_LO) >> COH_PAGE_SHIFT);
        uint32_t ent0 = (cp0 < COH_MAX_PAGES) ? s_coh_zc_entry[cp0] : COH_ENT_PACK(3u, 0u);
        uint32_t st0  = COH_ENT_STATE(ent0);
        if (__builtin_expect(st0 != 3u, 1)) {
            const bool have_noncoh_state6 = (COH_ENT_STATE(COH_ENT_PACK(6u, 0u)) == 6u);
            bool nc_mutated_to_ring = false;
            if (have_noncoh_state6 && cp0 == cp1 && st0 == 6u) {
                // State 6 packs the observed 64 KiB page dirty_gen (low 29 bits) when this
                // non-coherent page was first bound. Truly static BFRES UBOs never change dgen
                // and stay zero-copy; dynamic CPU_CACHED UBOs flushed every frame on Core 1
                // (e.g. FieldUnitModelMgr tree/weed env UBO) bump dirty_gen and are immediately
                // banned to ubo_ring so Core 1 never overwrites in-flight GPU UBO data!
                uint32_t gp0 = (uint32_t)((ga - GUEST_LO) >> 16);
                if (__builtin_expect(gp0 < GX2_DIRTY_PAGES &&
                                     __atomic_load_n(&g_gx2_pool_change_gen, __ATOMIC_RELAXED) == s_last_pool_change_gen, 1)) {
                    uint32_t dgen = __atomic_load_n(&g_gx2_page_dirty_gen[gp0], __ATOMIC_RELAXED);
                    if (__builtin_expect((dgen & 0x1FFFFFFFu) != COH_ENT_FRAME(ent0), 0)) {
                        coh_zc_mark_banned_page(cp0);
                        nc_mutated_to_ring = true;
                    } else {
                        uint32_t nc_set  = nc_ubo_cache_set(ga);
                        uint32_t nc_base = nc_set * NC_UBO_CACHE_WAYS;
                        for (uint32_t w = 0u; w < NC_UBO_CACHE_WAYS; w++) {
                            NcUboCacheEntry *nce = &s_nc_ubo_cache[nc_base + w];
                            if (nce->ga == ga && nce->sz >= sz &&
                                nce->sub_gen == s_coh_sub_gen && nce->mut_gen == s_cur_mut_gen) {
#if GX2_PROF
                                s_prof.ubo_zc_hits++;
#endif
                                set_stage_ubo_dedup(stage, gx2_slot, sz, src);
                                if (stage < 2 && gx2_slot < 16u) {
                                    if (s_st.last_ubo[stage][gx2_slot].guest_src != src ||
                                        s_st.last_ubo[stage][gx2_slot].guest_sz < (uint64_t)eff_sz) {
                                        s_st.last_ubo[stage][gx2_slot].guest_src  = src;
                                        s_st.last_ubo[stage][gx2_slot].guest_sz   = (uint64_t)eff_sz;
                                        s_st.last_ubo[stage][gx2_slot].guest_coh  = false;
                                        s_st.last_ubo[stage][gx2_slot].guest_dgen = nce->dgen;
                                    }
                                }
                                return;
                            }
                        }
                        gx2_flush_guest_buffer_noncoh(ga, sz);
                        uint32_t dgen_after = __atomic_load_n(&g_gx2_page_dirty_gen[gp0], __ATOMIC_RELAXED);
                        if (__builtin_expect((dgen_after & 0x1FFFFFFFu) != COH_ENT_FRAME(ent0), 0)) {
                            coh_zc_mark_banned_page(cp0);
                            nc_mutated_to_ring = true;
                        } else {
#if GX2_PROF
                            s_prof.ubo_zc_hits++;
#endif
                            zc_pages_set(s_zc_ubo_pages, ga, sz);
                            uint32_t pick = nc_base + (s_nc_ubo_rr[nc_set]++ & 1u);
                            for (uint32_t w = 0u; w < NC_UBO_CACHE_WAYS; w++) {
                                if (s_nc_ubo_cache[nc_base + w].ga == ga ||
                                    s_nc_ubo_cache[nc_base + w].sub_gen != s_coh_sub_gen) {
                                    pick = nc_base + w;
                                    break;
                                }
                            }
                            s_nc_ubo_cache[pick].ga      = ga;
                            s_nc_ubo_cache[pick].sz      = sz;
                            s_nc_ubo_cache[pick].dgen    = dgen;
                            s_nc_ubo_cache[pick].sub_gen = s_coh_sub_gen;
                            s_nc_ubo_cache[pick].mut_gen = s_cur_mut_gen;
                            set_stage_ubo_dedup(stage, gx2_slot, sz, src);
                            if (stage < 2 && gx2_slot < 16u) {
                                if (s_st.last_ubo[stage][gx2_slot].guest_src != src ||
                                    s_st.last_ubo[stage][gx2_slot].guest_sz < (uint64_t)eff_sz) {
                                    s_st.last_ubo[stage][gx2_slot].guest_src  = src;
                                    s_st.last_ubo[stage][gx2_slot].guest_sz   = (uint64_t)eff_sz;
                                    s_st.last_ubo[stage][gx2_slot].guest_coh  = false;
                                    s_st.last_ubo[stage][gx2_slot].guest_dgen = dgen;
                                }
                            }
                            return;
                        }
                    }
                }
            }

            uint32_t cur_f    = coh_cur_frame();
            uint32_t want_ent = COH_ENT_PACK(2u, cur_f);
            if (__builtin_expect(!nc_mutated_to_ring && ent0 == want_ent, 1)) {
                uint32_t sl0 = cp0 >> (COH_FLUSH_SHIFT - COH_PAGE_SHIFT);
                if (__builtin_expect(cp0 == cp1, 1)) {
                    if (__builtin_expect(s_coh_zc_flushed_slab[sl0] == s_coh_sub_gen, 1)) {
#if GX2_PROF
                        s_prof.ubo_coh_zc_hits++;
#endif
                        set_stage_ubo_dedup(stage, gx2_slot, sz, src);
                        if (stage < 2 && gx2_slot < 16u) {
                            if (s_st.last_ubo[stage][gx2_slot].guest_src != src ||
                                s_st.last_ubo[stage][gx2_slot].guest_sz < (uint64_t)eff_sz) {
                                s_st.last_ubo[stage][gx2_slot].guest_src  = src;
                                s_st.last_ubo[stage][gx2_slot].guest_sz   = (uint64_t)eff_sz;
                                s_st.last_ubo[stage][gx2_slot].guest_coh  = true;
                                s_st.last_ubo[stage][gx2_slot].guest_dgen = 0u;
                            }
                        }
                        return;
                    }
                } else if (cp1 < COH_MAX_PAGES) {
                    uint32_t sl1 = cp1 >> (COH_FLUSH_SHIFT - COH_PAGE_SHIFT);
                    if (s_coh_zc_flushed_slab[sl0] == s_coh_sub_gen &&
                        (sl1 == sl0 || s_coh_zc_flushed_slab[sl1] == s_coh_sub_gen)) {
                        bool all_hit = true;
                        for (uint32_t p = cp0 + 1u; p <= cp1; p++) {
                            if (s_coh_zc_entry[p] != want_ent) { all_hit = false; break; }
                        }
                        if (all_hit) {
#if GX2_PROF
                            s_prof.ubo_coh_zc_hits++;
#endif
                            set_stage_ubo_dedup(stage, gx2_slot, sz, src);
                            if (stage < 2 && gx2_slot < 16u) {
                                if (s_st.last_ubo[stage][gx2_slot].guest_src != src ||
                                    s_st.last_ubo[stage][gx2_slot].guest_sz < (uint64_t)eff_sz) {
                                    s_st.last_ubo[stage][gx2_slot].guest_src  = src;
                                    s_st.last_ubo[stage][gx2_slot].guest_sz   = (uint64_t)eff_sz;
                                    s_st.last_ubo[stage][gx2_slot].guest_coh  = true;
                                    s_st.last_ubo[stage][gx2_slot].guest_dgen = 0u;
                                }
                            }
                            return;
                        }
                    }
                }
            }
            // Fast-skip gx2_guest_dirty_gen_at() + coh_zc_try_bind() when page cp0 was
            // already probed/rejected for zero-copy on this frame (st0 != 2u && st0 != 6u)!
            if (__builtin_expect(!nc_mutated_to_ring && !(COH_ENT_FRAME(ent0) == cur_f && st0 != 2u && st0 != 6u), 1)) {
                bool banned = false;
                if (cp1 > cp0) {
                    uint32_t end_p = (cp1 < COH_MAX_PAGES) ? cp1 : (COH_MAX_PAGES - 1u);
                    for (uint32_t p = cp0 + 1u; p <= end_p; p++) {
                        if (COH_ENT_STATE(s_coh_zc_entry[p]) == 3u) { banned = true; break; }
                    }
                }
                if (!banned) {
#if GX2_PROF && GX2_PROF_SUBDRAW
                    uint64_t _tc0 = prof_now();
#endif
                    // Combine coherency + dirty_gen into ONE call (1 lwsync instead of 4!).
                    // Skip gx2_guest_dirty_gen_at() completely when page cp0 is already in a
                    // coherent-tracked state (1, 2, 4, 5) and no pool changed since submit start!
                    (void)gx2_guest_range_is_coherent;
                    bool is_coh = false;
                    uint32_t dgen = 0u;
                    if (__builtin_expect(cp0 == cp1 &&
                                         (st0 == 2u || st0 == 1u ||
                                          (have_noncoh_state6 && (st0 == 4u || st0 == 5u))) &&
                                         __atomic_load_n(&g_gx2_pool_change_gen, __ATOMIC_RELAXED) == s_last_pool_change_gen, 1)) {
                        is_coh = true;
                    } else {
                        dgen = gx2_guest_dirty_gen_at(ga, (uint64_t)sz, &is_coh);
                    }
#if GX2_PROF && GX2_PROF_SUBDRAW
                    s_prof.ubo_coh_ns += prof_now() - _tc0;
#endif
                    if (!is_coh) {
                        uint32_t end_p = (cp1 < COH_MAX_PAGES) ? cp1 : (COH_MAX_PAGES - 1u);
                        bool nc_dyn = false;
                        if (have_noncoh_state6) {
                            for (uint32_t p = cp0; p <= end_p; p++) {
                                uint32_t pe = s_coh_zc_entry[p];
                                uint32_t gp = p >> (16u - COH_PAGE_SHIFT);
                                if (COH_ENT_STATE(pe) == 6u && gp < GX2_DIRTY_PAGES) {
                                    uint32_t pd = __atomic_load_n(&g_gx2_page_dirty_gen[gp], __ATOMIC_RELAXED);
                                    if ((pd & 0x1FFFFFFFu) != COH_ENT_FRAME(pe)) {
                                        nc_dyn = true;
                                        break;
                                    }
                                }
                            }
                        }
                        if (!nc_dyn) {
                            gx2_flush_guest_buffer_noncoh(ga, sz);
                            if (have_noncoh_state6) {
                                for (uint32_t p = cp0; p <= end_p; p++) {
                                    uint32_t pe = s_coh_zc_entry[p];
                                    uint32_t gp = p >> (16u - COH_PAGE_SHIFT);
                                    if (COH_ENT_STATE(pe) == 6u && gp < GX2_DIRTY_PAGES) {
                                        uint32_t pd = __atomic_load_n(&g_gx2_page_dirty_gen[gp], __ATOMIC_RELAXED);
                                        if ((pd & 0x1FFFFFFFu) != COH_ENT_FRAME(pe)) {
                                            nc_dyn = true;
                                            break;
                                        }
                                    }
                                }
                            }
                        }
                        if (nc_dyn) {
                            for (uint32_t p = cp0; p <= end_p; p++) {
                                coh_zc_mark_banned_page(p);
                            }
                        } else {
#if GX2_PROF
                            s_prof.ubo_zc_hits++;
#endif
                            zc_pages_set(s_zc_ubo_pages, ga, sz);
                            if (have_noncoh_state6) {
                                for (uint32_t p = cp0; p <= end_p; p++) {
                                    uint32_t gp = p >> (16u - COH_PAGE_SHIFT);
                                    uint32_t pd = (gp < GX2_DIRTY_PAGES)
                                                ? __atomic_load_n(&g_gx2_page_dirty_gen[gp], __ATOMIC_RELAXED)
                                                : dgen;
                                    s_coh_zc_entry[p] = COH_ENT_PACK(6u, pd & 0x1FFFFFFFu);
                                }
                                if (cp0 == cp1 && cp0 < COH_MAX_PAGES) {
                                    uint32_t nc_set  = nc_ubo_cache_set(ga);
                                    uint32_t nc_base = nc_set * NC_UBO_CACHE_WAYS;
                                    uint32_t pick = nc_base + (s_nc_ubo_rr[nc_set]++ & 1u);
                                    for (uint32_t w = 0u; w < NC_UBO_CACHE_WAYS; w++) {
                                        if (s_nc_ubo_cache[nc_base + w].ga == ga ||
                                            s_nc_ubo_cache[nc_base + w].sub_gen != s_coh_sub_gen) {
                                            pick = nc_base + w;
                                            break;
                                        }
                                    }
                                    s_nc_ubo_cache[pick].ga      = ga;
                                    s_nc_ubo_cache[pick].sz      = sz;
                                    s_nc_ubo_cache[pick].dgen    = dgen;
                                    s_nc_ubo_cache[pick].sub_gen = s_coh_sub_gen;
                                    s_nc_ubo_cache[pick].mut_gen = s_cur_mut_gen;
                                }
                            }
                            set_stage_ubo_dedup(stage, gx2_slot, sz, src);
                            if (stage < 2 && gx2_slot < 16u) {
                                if (s_st.last_ubo[stage][gx2_slot].guest_src != src ||
                                    s_st.last_ubo[stage][gx2_slot].guest_sz < (uint64_t)eff_sz) {
                                    s_st.last_ubo[stage][gx2_slot].guest_src  = src;
                                    s_st.last_ubo[stage][gx2_slot].guest_sz   = (uint64_t)eff_sz;
                                    s_st.last_ubo[stage][gx2_slot].guest_coh  = false;
                                    s_st.last_ubo[stage][gx2_slot].guest_dgen = dgen;
                                }
                            }
                            return;
                        }
                    } else if (coh_zc_try_bind(ga, sz, true)) {
#if GX2_PROF
                        s_prof.ubo_coh_zc_hits++;
#endif
                        zc_pages_set(s_zc_ubo_pages, ga, sz);
                        set_stage_ubo_dedup(stage, gx2_slot, sz, src);
                        if (stage < 2 && gx2_slot < 16u) {
                            if (s_st.last_ubo[stage][gx2_slot].guest_src != src ||
                                s_st.last_ubo[stage][gx2_slot].guest_sz < (uint64_t)eff_sz) {
                                s_st.last_ubo[stage][gx2_slot].guest_src  = src;
                                s_st.last_ubo[stage][gx2_slot].guest_sz   = (uint64_t)eff_sz;
                                s_st.last_ubo[stage][gx2_slot].guest_coh  = true;
                                s_st.last_ubo[stage][gx2_slot].guest_dgen = 0u;
                            }
                        }
                        return;
                    }
                }
            }
        }
    }

    // Per-half-ring UBO copy cache keyed on src alone (accepts superset e->src_size >= eff_sz,
    // overwriting smaller same-src slot in-place on miss!) with O(1) mut_gen + cross-submit full-content validation.
    uint32_t set  = (uint32_t)((((uintptr_t)src >> 8) ^ ((uintptr_t)src >> 14)) & (RING_UBO_SETS - 1u));
    uint32_t base = set * RING_UBO_WAYS;
    int reuse_slot = -1;
    RingUboCacheEntry *e = ring_ubo_cache_lookup(src, eff_sz, base, &reuse_slot);
    if (e) {
#if GX2_PROF
        s_prof.ubo_cache_hits++;
#endif
        set_stage_ubo_dedup(stage, gx2_slot, e->sz, e->dst);
        if (stage < 2 && gx2_slot < 16u) {
            s_st.last_ubo[stage][gx2_slot].guest_src  = src;
            s_st.last_ubo[stage][gx2_slot].guest_sz   = (uint64_t)e->src_size;
            s_st.last_ubo[stage][gx2_slot].guest_coh  = true;
            s_st.last_ubo[stage][gx2_slot].guest_dgen = 0u;
        }
        return;
    }

    uint8_t *dst = stage_ubo_into_ring_cached(src, eff_sz, sz, set, base, reuse_slot);
    if (!dst) return;
    set_stage_ubo_dedup(stage, gx2_slot, sz, dst);
    if (stage < 2 && gx2_slot < 16u) {
        s_st.last_ubo[stage][gx2_slot].guest_src  = src;
        s_st.last_ubo[stage][gx2_slot].guest_sz   = (uint64_t)eff_sz;
        s_st.last_ubo[stage][gx2_slot].guest_coh  = true;
        s_st.last_ubo[stage][gx2_slot].guest_dgen = 0u;
    }
}

// Compact hot path for banned/already-rejected coherent UBOs (skips 4.8 KiB bind_raw_ubo_block!).
static __attribute__((noinline)) void bind_ring_ubo_block(int stage, uint32_t gx2_slot,
                                                          const uint8_t *src, uint32_t eff_sz, uint32_t sz) {
    uint32_t set  = (uint32_t)((((uintptr_t)src >> 8) ^ ((uintptr_t)src >> 14)) & (RING_UBO_SETS - 1u));
    uint32_t base = set * RING_UBO_WAYS;
    int reuse_slot = -1;
    RingUboCacheEntry *e = ring_ubo_cache_lookup(src, eff_sz, base, &reuse_slot);
    const void *bind_ptr;
    uint32_t    bind_sz;
    uint32_t    guest_sz;
    if (__builtin_expect(e != NULL, 1)) {
#if GX2_PROF
        s_prof.ubo_cache_hits++;
#endif
        bind_ptr = e->dst;
        bind_sz  = e->sz;
        guest_sz = e->src_size;
    } else {
        uint8_t *dst = stage_ubo_into_ring_cached(src, eff_sz, sz, set, base, reuse_slot);
        if (!dst) return;
        bind_ptr = dst;
        bind_sz  = sz;
        guest_sz = eff_sz;
    }
    if (__builtin_expect((uint32_t)stage < 2u && gx2_slot < 16u, 1)) {
        if (s_st.last_ubo[stage][gx2_slot].ptr != bind_ptr ||
            s_st.last_ubo[stage][gx2_slot].size < bind_sz) {
            s_st.last_ubo[stage][gx2_slot].ptr  = bind_ptr;
            s_st.last_ubo[stage][gx2_slot].size = bind_sz;
#if GX2_PROF
            s_prof.ubo_gx2_calls++;
#if GX2_PROF_SUBDRAW
            uint64_t _ts0 = prof_now();
#endif
#endif
            if (stage == 0) GX2SetVertexUniformBlock(gx2_slot, bind_sz, (void *)bind_ptr);
            else            GX2SetPixelUniformBlock(gx2_slot, bind_sz, (void *)bind_ptr);
#if GX2_PROF && GX2_PROF_SUBDRAW
            s_prof.ubo_set_ns += prof_now() - _ts0;
#endif
        }
        s_st.last_ubo[stage][gx2_slot].guest_src  = src;
        s_st.last_ubo[stage][gx2_slot].guest_sz   = guest_sz;
        s_st.last_ubo[stage][gx2_slot].guest_coh  = true;
        s_st.last_ubo[stage][gx2_slot].guest_dgen = 0u;
    }
}

static inline void bind_ubo_block_fast(int stage, uint32_t gx2_slot, NvnBufRange br, uint32_t max_sz,
                                       uint32_t cur_f, uint32_t want_ent) {
    if (__builtin_expect(!br.address || !br.size, 0)) {
        bind_raw_ubo_block(stage, gx2_slot, NULL, 0ull, max_sz);
        return;
    }
    const uint8_t *src = (const uint8_t *)g_cptr(br.address);
    uint32_t clamp_sz = (max_sz && max_sz <= 65536u) ? max_sz : 65536u;
    uint32_t eff_sz   = (br.size > (uint64_t)clamp_sz) ? clamp_sz : (uint32_t)br.size;
    uint32_t sz       = (eff_sz + 255u) & ~255u;
    if (__builtin_expect((uint32_t)stage < 2u && gx2_slot < 16u, 1)) {
        if (__builtin_expect(s_st.last_ubo[stage][gx2_slot].guest_src == src &&
                             s_st.last_ubo[stage][gx2_slot].size >= sz &&
                             s_st.last_ubo[stage][gx2_slot].guest_sz >= eff_sz, 1)) {
            return;
        }
        // Inline verified coherent zero-copy fast path (1-page & 2-page straddler!) +
        // direct fast-route to compact bind_ring_ubo_block() for banned/rejected pages!
        if (__builtin_expect(!s_force_guest_ubo_snapshot &&
                             (((uintptr_t)src & 255u) == 0u) &&
                             g_guest_arena != NULL, 1)) {
            uintptr_t off = (uintptr_t)src - (uintptr_t)g_guest_arena;
            if (__builtin_expect(off < g_guest_arena_size && (size_t)sz <= g_guest_arena_size - off, 1)) {
                uint32_t cp0 = (uint32_t)(off >> COH_PAGE_SHIFT);
                if (__builtin_expect(cp0 < COH_MAX_PAGES, 1)) {
                    uint32_t ent0 = s_coh_zc_entry[cp0];
                    if (__builtin_expect(ent0 == want_ent, 1)) {
                        uint32_t sl0 = cp0 >> (COH_FLUSH_SHIFT - COH_PAGE_SHIFT);
                        if (__builtin_expect(s_coh_zc_flushed_slab[sl0] == s_coh_sub_gen, 1)) {
                            uint32_t cp1 = (uint32_t)((off + (uintptr_t)sz - 1u) >> COH_PAGE_SHIFT);
                            bool pages_ok = (cp0 == cp1);
                            if (!pages_ok && cp1 == cp0 + 1u && cp1 < COH_MAX_PAGES) {
                                uint32_t sl1 = cp1 >> (COH_FLUSH_SHIFT - COH_PAGE_SHIFT);
                                pages_ok = (s_coh_zc_entry[cp1] == want_ent &&
                                            (sl1 == sl0 || s_coh_zc_flushed_slab[sl1] == s_coh_sub_gen));
                            }
                            if (__builtin_expect(pages_ok, 1)) {
#if GX2_PROF
                                s_prof.ubo_coh_zc_hits++;
#endif
                                if (__builtin_expect(s_st.last_ubo[stage][gx2_slot].ptr != src ||
                                                     s_st.last_ubo[stage][gx2_slot].size < sz, 1)) {
                                    s_st.last_ubo[stage][gx2_slot].ptr  = src;
                                    s_st.last_ubo[stage][gx2_slot].size = sz;
#if GX2_PROF
                                    s_prof.ubo_gx2_calls++;
#if GX2_PROF_SUBDRAW
                                    uint64_t _ts0 = prof_now();
#endif
#endif
                                    if (stage == 0) GX2SetVertexUniformBlock(gx2_slot, sz, (void *)src);
                                    else            GX2SetPixelUniformBlock(gx2_slot, sz, (void *)src);
#if GX2_PROF && GX2_PROF_SUBDRAW
                                    s_prof.ubo_set_ns += prof_now() - _ts0;
#endif
                                }
                                s_st.last_ubo[stage][gx2_slot].guest_src  = src;
                                s_st.last_ubo[stage][gx2_slot].guest_sz   = eff_sz;
                                s_st.last_ubo[stage][gx2_slot].guest_coh  = true;
                                s_st.last_ubo[stage][gx2_slot].guest_dgen = 0u;
                                return;
                            }
                        }
                    } else {
                        uint32_t st0 = COH_ENT_STATE(ent0);
                        if (__builtin_expect(st0 == 3u || (COH_ENT_FRAME(ent0) == cur_f && st0 != 2u && st0 != 6u), 1)) {
                            bind_ring_ubo_block(stage, gx2_slot, src, eff_sz, sz);
                            return;
                        }
                    }
                }
            }
        }
    }
    bind_raw_ubo_block(stage, gx2_slot, src, br.size, max_sz);
}

static inline void bind_ubo_block(int stage, uint32_t gx2_slot, NvnBufRange br, uint32_t max_sz) {
    uint32_t cur_f = coh_cur_frame();
    bind_ubo_block_fast(stage, gx2_slot, br, max_sz, cur_f, COH_ENT_PACK(2u, cur_f));
}

static inline void bind_tex2d_point(int stage, uint32_t tex_slot, GX2Texture *tex) {
    GX2Sampler *pt = s_st.default_smp_pt ? s_st.default_smp_pt : gx2_default_sampler(false);
    set_stage_aux_tex_smp_dedup(stage, tex_slot, tex, pt);
}

static inline GX2Texture *static_tex2d_lookup(const uint8_t *src, uint32_t eff_sz,
                                              bool is_host_be, uint32_t tex_w, uint32_t max_tex_h) {
    if (__builtin_expect(s_static_tex2d_count == 0u, 0)) return NULL;
    uint32_t mask = STATIC_TEX2D_HT_CAP - 1u;
    uint32_t h    = static_tex2d_ht_hash(src);
    for (uint32_t probe = 0u; probe < STATIC_TEX2D_HT_CAP; probe++) {
        int16_t idx = s_static_tex2d_ht[(h + probe) & mask];
        if (__builtin_expect(idx < 0, 1)) return NULL;
        StaticTex2dEntry *e = &s_static_tex2d_cache[(uint32_t)idx];
        if (e->src != src || e->src_size != eff_sz ||
            e->tex_w != tex_w || e->max_tex_h != max_tex_h || e->is_host_be != is_host_be) {
            continue;
        }
        if (!mut_gen_pages_clean(e->p0, e->p1, e->mut_gen)) {
            static_tex2d_evict_slot((uint32_t)idx);
            return NULL;
        }
        if (e->sub_gen == s_coh_sub_gen) {
            e->mut_gen         = s_cur_mut_gen;
            e->last_used_frame = g_gx2.frame_count;
            return &e->tex;
        }
        bool coh = false;
        uint32_t dgen = gx2_guest_dirty_gen_at(e->guest_addr, (uint64_t)eff_sz, &coh);
        if (dgen != e->dirty_gen ||
            (coh && (e->quick_hash == 0ull || ubo_quick_hash(src, (uint64_t)eff_sz) != e->quick_hash))) {
            static_tex2d_evict_slot((uint32_t)idx);
            return NULL;
        }
        e->sub_gen         = s_coh_sub_gen;
        e->mut_gen         = s_cur_mut_gen;
        e->last_used_frame = g_gx2.frame_count;
        return &e->tex;
    }
    return NULL;
}

static __attribute__((noinline)) GX2Texture *static_tex2d_maybe_promote(const uint8_t *src, uint32_t eff_sz,
                                                                        bool is_host_be, uint32_t tex_w, uint32_t max_tex_h) {
    if (!g_guest_arena || src < g_guest_arena || src >= g_guest_arena + g_guest_arena_size) {
        return NULL;
    }
    uint64_t ga   = g_to_guest(src);
    bool     coh  = false;
    uint32_t dgen = gx2_guest_dirty_gen_at(ga, (uint64_t)eff_sz, &coh);
    // Coherent dynamic ring buffers are NEVER static promotion candidates: bail BEFORE hashing!
    if (coh) return NULL;
    uint64_t fc   = g_gx2.frame_count;

    StaticTex2dCand *cand = NULL;
    for (uint32_t i = 0u; i < STATIC_TEX2D_CAND_CAP; i++) {
        StaticTex2dCand *c = &s_tex2d_cand[i];
        if (c->src == src && c->eff_sz == eff_sz &&
            c->tex_w == tex_w && c->max_tex_h == max_tex_h && c->is_host_be == is_host_be) {
            cand = c;
            break;
        }
    }
    if (!cand) {
        // Prefer empty, stale, or unstable (stable_frames == 0) candidate slots
        uint32_t pick = s_tex2d_cand_rr++ & (STATIC_TEX2D_CAND_CAP - 1u);
        for (uint32_t i = 0u; i < STATIC_TEX2D_CAND_CAP; i++) {
            if (!s_tex2d_cand[i].src) { pick = i; break; }
        }
        if (s_tex2d_cand[pick].src && s_tex2d_cand[pick].stable_frames > 0u) {
            for (uint32_t i = 0u; i < STATIC_TEX2D_CAND_CAP; i++) {
                if (s_tex2d_cand[i].stable_frames == 0u || s_tex2d_cand[i].last_frame + 2ull < fc) {
                    pick = i;
                    break;
                }
            }
        }
        cand = &s_tex2d_cand[pick];
        cand->src           = src;
        cand->eff_sz        = eff_sz;
        cand->tex_w         = tex_w;
        cand->max_tex_h     = max_tex_h;
        cand->is_host_be    = is_host_be;
        cand->dirty_gen     = dgen;
        cand->quick_hash    = 0ull;
        cand->last_frame    = fc;
        cand->stable_frames = 0u;
        return NULL;
    }

    if (cand->dirty_gen != dgen) {
        cand->dirty_gen     = dgen;
        cand->quick_hash    = 0ull;
        cand->last_frame    = fc;
        cand->stable_frames = 0u;
        return NULL;
    }
    if (cand->last_frame != fc) {
        cand->last_frame = fc;
        if (cand->stable_frames < 255u) cand->stable_frames++;
    }
    if (cand->stable_frames < 2u) {
        return NULL;
    }

    // Verified unchanged across 2 frames: promote into fixed quantized s_static_tex2d_cache slot
    // (96 XS + 16 S + 8 M = 120 fixed backing slots, each with +1 sentinel nonce row on Cemu;
    // backing MEM2 + GX2Texture regs are allocated once and reused across evictions!).
    if (tex_w != 256u) return NULL;
    uint32_t tier = tex2d_tier_for_size(eff_sz);
    if (tier >= STATIC_TEX2D_TIERS) return NULL;
    uint32_t t_base = s_static_tex2d_tier_base[tier];
    uint32_t t_end  = t_base + s_static_tex2d_tier_cap[tier];

    int slot = -1;
    // 1. Prefer a free, already-retired (or never-allocated) slot in this tier
    for (uint32_t i = t_base; i < t_end; i++) {
        StaticTex2dEntry *e = &s_static_tex2d_cache[i];
        if (!e->used && (!e->mem2_buf || e->last_used_frame + 2ull < fc)) {
            slot = (int)i;
            break;
        }
    }
    // 2. Otherwise evict the coldest LRU slot in this tier (> 4 frames unused -> guaranteed GPU-retired)
    if (slot < 0) {
        for (uint32_t i = t_base; i < t_end; i++) {
            StaticTex2dEntry *e = &s_static_tex2d_cache[i];
            if (!e->used) continue;
            if (e->last_used_frame + 4ull >= fc) continue;
            if (slot < 0 || e->last_used_frame < s_static_tex2d_cache[slot].last_used_frame) {
                slot = (int)i;
            }
        }
        if (slot < 0) return NULL;
        static_tex2d_evict_slot((uint32_t)slot);
    }

    StaticTex2dEntry *se = &s_static_tex2d_cache[slot];
    if (!se->mem2_buf) {
        uint32_t data_rows = s_tex2d_tier_data_rows[tier];
        uint32_t tex_h     = g_gx2_is_real_wiiu ? data_rows : (data_rows + 1u);
        GX2Texture tmp;
        memset(&tmp, 0, sizeof tmp);
        tmp.surface.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
        tmp.surface.width     = 256u;
        tmp.surface.height    = tex_h;
        tmp.surface.depth     = 1u;
        tmp.surface.mipLevels = 1u;
        tmp.surface.format    = GX2_SURFACE_FORMAT_UINT_R32_G32_B32_A32;
        tmp.surface.aa        = GX2_AA_MODE1X;
        tmp.surface.use       = GX2_SURFACE_USE_TEXTURE;
        tmp.surface.tileMode  = GX2_TILE_MODE_LINEAR_ALIGNED;
        GX2CalcSurfaceSizeAndAlignment(&tmp.surface);

        uint32_t img_sz = tmp.surface.imageSize;
        uint32_t align  = tmp.surface.alignment ? tmp.surface.alignment : 256u;
        if (align < 256u) align = 256u;
        uint8_t *dst    = (uint8_t *)wiiu_mem2_alloc(img_sz, align);
        if (!dst) return NULL;

        uint32_t dst_row = (tmp.surface.pitch >= 256u ? tmp.surface.pitch : 256u) << 4;
        uint32_t used_sz = tex_h * dst_row;
        if (used_sz > img_sz) used_sz = img_sz;

        tmp.surface.image  = dst;
        tmp.viewFirstMip   = 0u;
        tmp.viewNumMips    = 1u;
        tmp.viewFirstSlice = 0u;
        tmp.viewNumSlices  = 1u;
        tmp.compMap        = GX2_COMP_MAP(GX2_SQ_SEL_R, GX2_SQ_SEL_G, GX2_SQ_SEL_B, GX2_SQ_SEL_A);
        gx2_init_texture_regs_tex2d(&tmp);

        se->tier      = tier;
        se->data_rows = data_rows;
        se->dst_row   = dst_row;
        se->img_sz    = img_sz;
        se->tex_bytes = used_sz;
        se->mem2_buf  = dst;
        se->tex       = tmp;
        s_static_tex2d_bytes += img_sz;
    }

    uint32_t row_bytes = tex_w << 4;
    fill_tex2d_rows((uint8_t *)se->mem2_buf, se->img_sz, se->dst_row, src, (uint64_t)eff_sz,
                    is_host_be, row_bytes, se->data_rows, true, NULL);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, se->mem2_buf, se->tex_bytes);

    uint32_t p0 = 0xFFFFFFFFu, p1 = 0u;
    if (!coh_page_range(ga, (uint64_t)eff_sz, &p0, &p1)) {
        p0 = 0xFFFFFFFFu;
    }

    se->used            = true;
    se->is_host_be      = is_host_be;
    se->src             = src;
    se->guest_addr      = ga;
    se->src_size        = eff_sz;
    se->tex_w           = tex_w;
    se->max_tex_h       = max_tex_h;
    se->p0              = p0;
    se->p1              = p1;
    se->mut_gen         = s_cur_mut_gen;
    se->dirty_gen       = dgen;
    se->sub_gen         = s_coh_sub_gen;
    se->quick_hash      = 0ull;
    se->last_used_frame = fc;
    s_static_tex2d_count++;
    static_tex2d_ht_insert(src, (uint32_t)slot);
    // Clear candidate slot now that it is promoted
    cand->src           = NULL;
    cand->stable_frames = 0u;
    return &se->tex;
}

// Bind a host-BE or guest-LE buffer as a fixed-tier 2D UINT_R32_G32_B32_A32 texture
// when SHADER_PAK_BIND_TEX_FLAG (0x80) is set in vs_cbuf_map / fs_cbuf_map / vs_gmem_bind.
// Avoids R700 VFETCH RID:128..159 hangs on Latte hardware!
// Uses O(1) s_page_mut_gen + fixed-slot s_static_tex2d_cache + stage-separated fixed-slot MEM2 pools.
static __attribute__((noinline)) void bind_raw_as_tex2d(int stage, uint32_t tex_slot, const uint8_t *src, uint64_t src_size,
                                                        bool is_host_be, uint32_t tex_w, uint32_t max_tex_h) {
#if GX2_PROF && GX2_PROF_SUBDRAW
    uint64_t _pt0 = prof_now();
#endif
    if (!src || !src_size || tex_slot >= 16u) {
        bind_zero_cbuf(stage, (uint8_t)(SHADER_PAK_BIND_TEX_FLAG | (tex_slot & 0x7Fu)));
        return;
    }
    uint64_t   max_bytes = (uint64_t)tex_w * (uint64_t)max_tex_h * 16ull;
    uint32_t   eff_sz    = (src_size > max_bytes) ? (uint32_t)max_bytes : (uint32_t)src_size;
    Tex2dPool *pool      = (stage == 0) ? &s_vs_tex2d_pool : &s_fs_tex2d_pool;

    // Per-slot TEX_FLAG cbuf fast-dedup BEFORE static/pool lookup!
    if (stage < 2 &&
        s_st.last_tex2d[stage][tex_slot].src == src &&
        s_st.last_tex2d[stage][tex_slot].size == (uint64_t)eff_sz &&
        s_st.last_tex2d[stage][tex_slot].sub_gen == s_coh_sub_gen &&
        s_st.last_tex2d[stage][tex_slot].pool_gen == pool->cache_gen &&
        s_st.last_tex2d[stage][tex_slot].tex_w == tex_w &&
        s_st.last_tex2d[stage][tex_slot].max_tex_h == max_tex_h &&
        s_st.last_tex2d[stage][tex_slot].is_host_be == is_host_be &&
        s_st.last_tex[stage][tex_slot] != NULL) {
#if GX2_PROF
        s_prof.tex2d_hits++;
#if GX2_PROF_SUBDRAW
        s_prof.tex2d_ns += prof_now() - _pt0;
#endif
#endif
        return;
    }

    // Check persistent static tex2d cache (0 pool slots, 0 per-frame copy_le32_to_be32!)
    GX2Texture *stex = static_tex2d_lookup(src, eff_sz, is_host_be, tex_w, max_tex_h);
    if (stex) {
        bind_tex2d_point(stage, tex_slot, stex);
        if (stage < 2) {
            s_st.last_tex2d[stage][tex_slot].src        = src;
            s_st.last_tex2d[stage][tex_slot].size       = (uint64_t)eff_sz;
            s_st.last_tex2d[stage][tex_slot].sub_gen    = s_coh_sub_gen;
            s_st.last_tex2d[stage][tex_slot].pool_gen   = pool->cache_gen;
            s_st.last_tex2d[stage][tex_slot].tex_w      = tex_w;
            s_st.last_tex2d[stage][tex_slot].max_tex_h  = max_tex_h;
            s_st.last_tex2d[stage][tex_slot].is_host_be = is_host_be;
        }
#if GX2_PROF
        s_prof.tex2d_hits++;
#if GX2_PROF_SUBDRAW
        s_prof.tex2d_ns += prof_now() - _pt0;
#endif
#endif
        return;
    }

    uint32_t set = 0u, base = 0u;
    RingTex2dCacheEntry *hit = ring_tex2d_lookup(stage, src, eff_sz, is_host_be, tex_w, max_tex_h,
                                                 &set, &base);
    if (hit) {
        bind_tex2d_point(stage, tex_slot, &hit->slot->tex);
        if (stage < 2) {
            s_st.last_tex2d[stage][tex_slot].src        = src;
            s_st.last_tex2d[stage][tex_slot].size       = (uint64_t)eff_sz;
            s_st.last_tex2d[stage][tex_slot].sub_gen    = s_coh_sub_gen;
            s_st.last_tex2d[stage][tex_slot].pool_gen   = pool->cache_gen;
            s_st.last_tex2d[stage][tex_slot].tex_w      = tex_w;
            s_st.last_tex2d[stage][tex_slot].max_tex_h  = max_tex_h;
            s_st.last_tex2d[stage][tex_slot].is_host_be = is_host_be;
        }
#if GX2_PROF
        s_prof.tex2d_hits++;
#if GX2_PROF_SUBDRAW
        s_prof.tex2d_ns += prof_now() - _pt0;
#endif
#endif
        return;
    }
#if GX2_PROF
    s_prof.tex2d_misses++;
#endif

    // Promote guest TEX_FLAG cbuf verified unchanged across 2 frames into persistent MEM2 cache!
    GX2Texture *ptex = static_tex2d_maybe_promote(src, eff_sz, is_host_be, tex_w, max_tex_h);
    if (ptex) {
        bind_tex2d_point(stage, tex_slot, ptex);
        if (stage < 2) {
            s_st.last_tex2d[stage][tex_slot].src        = src;
            s_st.last_tex2d[stage][tex_slot].size       = (uint64_t)eff_sz;
            s_st.last_tex2d[stage][tex_slot].sub_gen    = s_coh_sub_gen;
            s_st.last_tex2d[stage][tex_slot].pool_gen   = pool->cache_gen;
            s_st.last_tex2d[stage][tex_slot].tex_w      = tex_w;
            s_st.last_tex2d[stage][tex_slot].max_tex_h  = max_tex_h;
            s_st.last_tex2d[stage][tex_slot].is_host_be = is_host_be;
        }
#if GX2_PROF && GX2_PROF_SUBDRAW
        s_prof.tex2d_ns += prof_now() - _pt0;
#endif
        return;
    }

    RingTex2dCacheEntry *ce = ring_tex2d_stage(stage, src, eff_sz, is_host_be, tex_w, max_tex_h,
                                               set, base, NULL);
    if (!ce) {
        bind_zero_cbuf(stage, (uint8_t)(SHADER_PAK_BIND_TEX_FLAG | (tex_slot & 0x7Fu)));
        return;
    }
    bind_tex2d_point(stage, tex_slot, &ce->slot->tex);
    if (stage < 2) {
        s_st.last_tex2d[stage][tex_slot].src        = src;
        s_st.last_tex2d[stage][tex_slot].size       = (uint64_t)eff_sz;
        s_st.last_tex2d[stage][tex_slot].sub_gen    = s_coh_sub_gen;
        s_st.last_tex2d[stage][tex_slot].pool_gen   = pool->cache_gen;
        s_st.last_tex2d[stage][tex_slot].tex_w      = tex_w;
        s_st.last_tex2d[stage][tex_slot].max_tex_h  = max_tex_h;
        s_st.last_tex2d[stage][tex_slot].is_host_be = is_host_be;
    }
#if GX2_PROF && GX2_PROF_SUBDRAW
    s_prof.tex2d_ns += prof_now() - _pt0;
#endif
}

// Static immutable CB1 (k=1) TEX_FLAG cache in MEM2 (160 entries; never touches dynamic pools!).
// Returns stable GX2Texture* cached in s_cb1_tex_cache (so caller caches it on Gx2ShaderProg->cb1_tex[stage]),
// or NULL if cache was full and it fell back to the stage dynamic tex2d pool.
static __attribute__((noinline)) GX2Texture *bind_cb1_as_tex2d(int stage, uint32_t tex_slot,
                                                               const uint8_t *cb1_raw, uint32_t cb1_sz) {
    if (!cb1_raw || !cb1_sz || tex_slot >= 16u) {
        bind_zero_cbuf(stage, (uint8_t)(SHADER_PAK_BIND_TEX_FLAG | (tex_slot & 0x7Fu)));
        return NULL;
    }
    int free_slot = -1;
    for (uint32_t i = 0; i < CB1_TEX_CACHE_CAP; i++) {
        if (s_cb1_tex_cache[i].used) {
            if (s_cb1_tex_cache[i].src == cb1_raw && s_cb1_tex_cache[i].src_size == cb1_sz) {
                bind_tex2d_point(stage, tex_slot, &s_cb1_tex_cache[i].tex);
                return &s_cb1_tex_cache[i].tex;
            }
        } else if (free_slot < 0) {
            free_slot = (int)i;
        }
    }
    if (free_slot >= 0) {
        const uint32_t tex_w     = 256u;
        const uint32_t max_tex_h = 16u;
        uint32_t row_bytes = tex_w * 16u;
        uint32_t tex_h = (cb1_sz + row_bytes - 1u) / row_bytes;
        if (tex_h < 1u) tex_h = 1u;
        if (tex_h > max_tex_h) tex_h = max_tex_h;

        Cb1TexCacheEntry *e = &s_cb1_tex_cache[free_slot];
        memset(&e->tex, 0, sizeof e->tex);
        if (s_tex2d_256_ready && tex_h <= 16u) {
            e->tex.surface = s_tex2d_256_surf[tex_h - 1u];
        } else {
            e->tex.surface.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
            e->tex.surface.width     = tex_w;
            e->tex.surface.height    = tex_h;
            e->tex.surface.depth     = 1u;
            e->tex.surface.mipLevels = 1u;
            e->tex.surface.format    = GX2_SURFACE_FORMAT_UINT_R32_G32_B32_A32;
            e->tex.surface.aa        = GX2_AA_MODE1X;
            e->tex.surface.use       = GX2_SURFACE_USE_TEXTURE;
            e->tex.surface.tileMode  = GX2_TILE_MODE_LINEAR_ALIGNED;
            GX2CalcSurfaceSizeAndAlignment(&e->tex.surface);
        }

        uint32_t img_sz = e->tex.surface.imageSize;
        uint32_t align  = e->tex.surface.alignment ? e->tex.surface.alignment : 256u;
        uint8_t *dst    = (uint8_t *)wiiu_mem2_alloc(img_sz, align);
        if (dst) {
            uint32_t dst_row = (e->tex.surface.pitch >= tex_w ? e->tex.surface.pitch : tex_w) * 16u;
            uint32_t used_sz = tex_h * dst_row;
            if (used_sz > img_sz) used_sz = img_sz;
            fill_tex2d_rows(dst, img_sz, dst_row, cb1_raw, cb1_sz, false, row_bytes, tex_h, false, NULL);
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, dst, used_sz);
            e->tex.surface.image  = dst;
            e->tex.viewFirstMip   = 0u;
            e->tex.viewNumMips    = 1u;
            e->tex.viewFirstSlice = 0u;
            e->tex.viewNumSlices  = 1u;
            e->tex.compMap        = GX2_COMP_MAP(GX2_SQ_SEL_R, GX2_SQ_SEL_G, GX2_SQ_SEL_B, GX2_SQ_SEL_A);
            gx2_init_texture_regs_tex2d(&e->tex);
            e->used     = true;
            e->src      = cb1_raw;
            e->src_size = cb1_sz;
            e->mem2_buf = dst;
            bind_tex2d_point(stage, tex_slot, &e->tex);
            return &e->tex;
        }
    }
    bind_raw_as_tex2d(stage, tex_slot, cb1_raw, cb1_sz, false, 256u, 16u);
    return NULL;
}

static inline void bind_buf_as_tex2d(int stage, uint32_t tex_slot, NvnBufRange br,
                                     uint32_t tex_w, uint32_t max_tex_h) {
    if (__builtin_expect(!br.address || !br.size || tex_slot >= 16u, 0)) {
        bind_zero_cbuf(stage, (uint8_t)(SHADER_PAK_BIND_TEX_FLAG | (tex_slot & 0x7Fu)));
        return;
    }
    const uint8_t *src = (const uint8_t *)g_cptr(br.address);
    if (__builtin_expect((uint32_t)stage < 2u &&
                         s_st.last_tex2d[stage][tex_slot].src == src &&
                         s_st.last_tex[stage][tex_slot] != NULL, 1)) {
        uint64_t   max_bytes = (uint64_t)tex_w * (uint64_t)max_tex_h * 16ull;
        uint32_t   eff_sz    = (br.size > max_bytes) ? (uint32_t)max_bytes : (uint32_t)br.size;
        Tex2dPool *pool      = (stage == 0) ? &s_vs_tex2d_pool : &s_fs_tex2d_pool;
        if (__builtin_expect(s_st.last_tex2d[stage][tex_slot].size == (uint64_t)eff_sz &&
                             s_st.last_tex2d[stage][tex_slot].sub_gen == s_coh_sub_gen &&
                             s_st.last_tex2d[stage][tex_slot].pool_gen == pool->cache_gen &&
                             s_st.last_tex2d[stage][tex_slot].tex_w == tex_w &&
                             s_st.last_tex2d[stage][tex_slot].max_tex_h == max_tex_h &&
                             !s_st.last_tex2d[stage][tex_slot].is_host_be, 1)) {
#if GX2_PROF
            s_prof.tex2d_hits++;
#endif
            return;
        }
    }
    bind_raw_as_tex2d(stage, tex_slot, src, br.size, false, tex_w, max_tex_h);
}

typedef struct TexEntrySnap {
    NvnTexture    *tex;
    NvnTextureView view;
    bool           has_view;
    uint32_t       dead_format;
    uint32_t       view_gen;
} TexEntrySnap;

static inline void snapshot_tex_entry(const NvnTexEntry *te, TexEntrySnap *out) {
    for (int tries = 0; tries < 64; tries++) {
        uint32_t g1 = __atomic_load_n(&te->view_gen, __ATOMIC_ACQUIRE);
        if (g1 & 1u) continue;
        out->tex         = te->tex;
        out->has_view    = te->has_view;
        if (out->has_view) out->view = te->view;
        out->dead_format = te->dead_format;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t g2 = __atomic_load_n(&te->view_gen, __ATOMIC_RELAXED);
        if (g1 == g2) {
            out->view_gen = g1;
            return;
        }
    }
    memset(out, 0, sizeof *out);
}

static inline void expand_depth_if_needed(Gx2TexBackend *b) {
    if (!b || !b->is_depth || !b->has_db || !b->db.hiZPtr || !b->db_needs_expand) return;
    if (g_gx2.in_render_pass) {
        gx2_replay_end_active_pass();
    }
    GX2ExpandDepthBuffer(&b->db);
    GX2Invalidate(GX2_INVALIDATE_MODE_DEPTH_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                  b->db.surface.image, b->db.surface.imageSize);
    invalidate_last_tex_for_image(b->db.surface.image);
    g_gx2.ctx_dirty = true;
    gx2_replay_invalidate_state_cache();
    s_st.targets_dirty = true;
    b->db_needs_expand = false;
    b->db_inval_dirty  = false;
}

// Lazy CB/DB->TEX coherency flush: emitted ONLY on first GPU sample/copy after render/clear!
static inline void ensure_tex_gpu_readable(Gx2TexBackend *b) {
    if (!b) return;
    if (__builtin_expect(b->db_needs_expand, 0)) {
        expand_depth_if_needed(b);
    }
    if (__builtin_expect(b->cb_inval_dirty, 0)) {
        if (b->tex.surface.image && b->tex.surface.imageSize) {
            GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                          b->tex.surface.image, b->tex.surface.imageSize);
        }
        if (b->cb_inval_mip_dirty && b->tex.surface.mipmaps && b->tex.surface.mipmapSize) {
            GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                          b->tex.surface.mipmaps, b->tex.surface.mipmapSize);
        }
        b->cb_inval_dirty     = false;
        b->cb_inval_mip_dirty = false;
    }
    if (__builtin_expect(b->db_inval_dirty, 0)) {
        if (b->tex.surface.image && b->tex.surface.imageSize) {
            GX2Invalidate(GX2_INVALIDATE_MODE_DEPTH_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                          b->tex.surface.image, b->tex.surface.imageSize);
        }
        b->db_inval_dirty = false;
    }
}

typedef struct ResolvedTex {
    const GX2Texture *gtex;
    const GX2Sampler *gsmp;
    Gx2TexBackend    *tb;
    uint64_t          handle;
    uint32_t          vgen;
    uint32_t          sgen;
    uint8_t           unit;
    uint8_t           skip;
} ResolvedTex;

// Ultra-fast inline texture handle dedup (1 cache line in s_st, zero pool derefs, zero lwsyncs):
// succeeds when the descriptor pool hasn't been written since the last bind on (stage, unit)
// and the backing texture surface is clean & ready.
static inline bool tex_handle_dedup_fast(int stage, uint32_t unit, uint64_t h, uint32_t cur_sub) {
    if (__builtin_expect(!h, 0)) return false;
    const LastTexSlot *ts = &s_st.last_tex_slot[stage][unit];
    if (__builtin_expect(ts->handle != h ||
                         ts->tex_pool_gen != s_st.cur_tex_pool_gen_even ||
                         ts->smp_pool_gen != s_st.cur_smp_pool_gen_even, 0)) {
        return false;
    }
    Gx2TexBackend *tb = ts->tb;
    if (__builtin_expect(tb->ready && !tb->dirty_upload &&
                         !tb->db_needs_expand && !tb->cb_inval_dirty && !tb->db_inval_dirty &&
                         tb->surf_gen == ts->surf_gen &&
                         (!tb->is_zc_linear || tb->last_zc_flush_sub == cur_sub), 1)) {
        if (__builtin_expect(tb->last_used_frame != g_gx2.frame_count, 0)) {
            tb->last_used_frame = g_gx2.frame_count;
            tb->last_used_ts    = g_gx2.submit_ts_cache;
        }
        return true;
    }
    return false;
}

// Outlined cold texture/sampler resolve path (pool-gen change, view_cache rebuild, or cache miss):
// keeps resolve_one_texture() < 512 bytes in Espresso L1i!
static __attribute__((noinline)) bool resolve_one_texture_cold(int stage, uint32_t unit, uint64_t h, uint32_t cur_sub,
                                                               bool tex_pool_quiescent, bool smp_pool_quiescent,
                                                               ResolvedTex *out) {
    if (stage < 2 && unit < 16u && h &&
        s_st.last_tex_slot[stage][unit].handle == h &&
        s_st.tex_pool && s_st.last_tex[stage][unit] != NULL) {
        LastTexSlot *ts = &s_st.last_tex_slot[stage][unit];
        uint32_t tid = (uint32_t)(h & 0xFFFFFull);
        uint32_t sid = (uint32_t)((h >> 20) & 0xFFFull);
        if ((int)tid < s_st.tex_pool->count) {
            bool tex_gen_ok;
            uint32_t cur_tpg = s_st.cur_tex_pool_gen;
            if (__builtin_expect((cur_tpg & 1u) == 0u && cur_tpg != 0u &&
                                 ts->tex_pool_gen == cur_tpg, 1)) {
                tex_gen_ok = true;
            } else {
                const NvnTexEntry *te = &((const NvnTexEntry *)s_st.tex_pool->entries)[tid];
                uint32_t vgen = __atomic_load_n(&te->view_gen, __ATOMIC_ACQUIRE);
                tex_gen_ok = (!(vgen & 1u) && vgen == ts->view_gen);
                if (tex_gen_ok && (cur_tpg & 1u) == 0u && cur_tpg != 0u) {
                    ts->tex_pool_gen = cur_tpg;
                }
            }
            if (tex_gen_ok) {
                Gx2TexBackend *tb = ts->tb;
                bool smp_ok = true;
                if (s_st.smp_pool && (int)sid < s_st.smp_pool->count) {
                    uint32_t cur_spg = s_st.cur_smp_pool_gen;
                    if (__builtin_expect((cur_spg & 1u) != 0u || cur_spg == 0u ||
                                         ts->smp_pool_gen != cur_spg, 0)) {
                        const NvnSamplerDesc *sd = &((const NvnSamplerDesc *)s_st.smp_pool->entries)[sid];
                        uint32_t sgen = __atomic_load_n(&sd->gen, __ATOMIC_ACQUIRE);
                        if ((sgen & 1u) || sgen != ts->smp_gen) smp_ok = false;
                        else if ((cur_spg & 1u) == 0u && cur_spg != 0u) {
                            ts->smp_pool_gen = cur_spg;
                        }
                    }
                }
                if (smp_ok && tb && tb->ready && !tb->dirty_upload &&
                    !tb->db_needs_expand && !tb->cb_inval_dirty && !tb->db_inval_dirty &&
                    tb->surf_gen == ts->surf_gen &&
                    (!tb->is_zc_linear || tb->last_zc_flush_sub == cur_sub)) {
                    if (tb->last_used_frame != g_gx2.frame_count) {
                        tb->last_used_frame = g_gx2.frame_count;
                        tb->last_used_ts    = g_gx2.submit_ts_cache;
                    }
                    return false;
                }
            }
        }
    }

    GX2Texture     *gtex = NULL;
    GX2Sampler     *gs   = NULL;
    NvnSamplerDesc *sd   = NULL;
    Gx2TexBackend  *bound_tb = NULL;
    uint32_t        bound_vgen = 0u;
    uint32_t        bound_sgen = 0u;
    bool            tex_is_r32f = false;

    if (h) {
        uint32_t tex_id = (uint32_t)(h & 0xFFFFFull);
        uint32_t smp_id = (uint32_t)((h >> 20) & 0xFFFull);
        if (s_st.tex_pool && (int)tex_id < s_st.tex_pool->count) {
            uint32_t cur_tpg = s_st.cur_tex_pool_gen;
            bool tex_cache_hit = false;
            TexIdCacheEntry *tce = &s_tex_id_cache[tex_id & (TEX_ID_CACHE_CAP - 1u)];
            if (__builtin_expect(tex_pool_quiescent && stage < 2 &&
                                 tce->gen == s_tex_id_cache_gen &&
                                 tce->tex_id == tex_id &&
                                 tce->pool == s_st.tex_pool &&
                                 tce->pool_gen == cur_tpg, 1)) {
                Gx2TexBackend *tb = tce->tb;
                if (__builtin_expect(tb && tb->ready && !tb->dirty_upload &&
                                     !tb->db_needs_expand && !tb->cb_inval_dirty && !tb->db_inval_dirty &&
                                     tb->surf_gen == tce->surf_gen &&
                                     (!tb->is_zc_linear || tb->last_zc_flush_sub == cur_sub), 1)) {
                    if (tb->last_used_frame != g_gx2.frame_count) {
                        tb->last_used_frame = g_gx2.frame_count;
                        tb->last_used_ts    = g_gx2.submit_ts_cache;
                    }
                    gtex          = (GX2Texture *)tce->gtex;
                    bound_tb      = tb;
                    bound_vgen    = tce->vgen;
                    tex_is_r32f   = tce->is_r32f;
                    tex_cache_hit = true;
                }
            }
            if (!tex_cache_hit) {
                NvnTexEntry *te = &((NvnTexEntry *)s_st.tex_pool->entries)[tex_id];
                TexEntrySnap snap;
                snapshot_tex_entry(te, &snap);
                bound_vgen = snap.view_gen;
                if (snap.tex) {
                    Gx2TexBackend *tb = (Gx2TexBackend *)snap.tex->backend;
                    if (__builtin_expect(tb && tb->ready && !tb->dirty_upload &&
                                         (tb->is_rt || (!tb->is_zc_linear && !NVN_TEX_LINEAR(snap.tex->flags))), 1)) {
                        if (tb->last_used_frame != g_gx2.frame_count) {
                            tb->last_used_frame = g_gx2.frame_count;
                            tb->last_used_ts    = g_gx2.submit_ts_cache;
                        }
                    } else if (!tb || !tb->ready || tb->dirty_upload || tb->last_used_frame != g_gx2.frame_count ||
                               (tb->is_zc_linear && tb->last_zc_flush_sub != cur_sub)) {
                        tb = gx2_tex_get_or_create(snap.tex, false);
                    }
                    if (tb) {
                        ensure_tex_gpu_readable(tb);
                    }
                    if (tb && tb->ready) {
                        bound_tb = tb;
                        bool stencil_mode = (snap.has_view && (snap.view.setmask & 16u))
                                          ? (snap.view.ds_mode == 1u)
                                          : (snap.tex->ds_mode == 1u);
                        uint32_t eff_fmt = (snap.has_view && (snap.view.setmask & 4u))
                                         ? snap.view.format : snap.tex->format;
                        bool is_stencil_view = stencil_mode && (eff_fmt == 0x35u || eff_fmt == 0x36u);
                        if (((snap.has_view && snap.view.setmask != 0u) || is_stencil_view) && stage < 2) {
                            Gx2ViewCache *vc = (Gx2ViewCache *)te->view_cache;
                            if (!vc) {
                                vc = (Gx2ViewCache *)calloc(1, sizeof *vc);
                                te->view_cache = vc;
                            }
                            if (vc) {
                                uint32_t cur_vgen = snap.view_gen;
                                if (vc->tb != tb || vc->entry_gen != cur_vgen || vc->surf_gen != tb->surf_gen) {
                                    tex_id_cache_invalidate();
                                    invalidate_last_tex_ptr(&vc->tex);
                                    const NvnTextureView *v = snap.has_view ? &snap.view : NULL;
                                    GX2Texture *vt = &vc->tex;
                                    *vt = tb->tex;
                                    bool alpha_one = false;
                                    if (v && (v->setmask & 1u)) {
                                        uint32_t fm = v->base_level;
                                        uint32_t nm = v->num_levels ? v->num_levels : 1u;
                                        if (fm >= tb->levels) fm = tb->levels ? (tb->levels - 1u) : 0u;
                                        if (fm + nm > tb->levels) nm = tb->levels - fm;
                                        vt->viewFirstMip = fm;
                                        vt->viewNumMips  = nm ? nm : 1u;
                                    }
                                    if (v && (v->setmask & 2u)) {
                                        uint32_t max_sl = vt->surface.depth ? vt->surface.depth : 1u;
                                        uint32_t fs = v->min_layer;
                                        uint32_t ns = v->num_layers ? v->num_layers : 1u;
                                        if (fs >= max_sl) fs = max_sl - 1u;
                                        if (fs + ns > max_sl) ns = max_sl - fs;
                                        vt->viewFirstSlice = fs;
                                        vt->viewNumSlices  = ns ? ns : 1u;
                                    }
                                    if (v && (v->setmask & 4u)) {
                                        GX2SurfaceFormat vf = gx2_format_from_nvn(v->format, tb->is_rt && !tb->is_depth, &alpha_one);
                                        vt->surface.format = vf;
                                    } else {
                                        (void)gx2_format_from_nvn(snap.tex->format, tb->is_rt && !tb->is_depth, &alpha_one);
                                    }
                                    if (v && (v->setmask & 32u)) {
                                        vt->surface.dim = gx2_dim_from_nvn(v->target);
                                    }
                                    if (v && (v->setmask & (4u | 8u))) {
                                        vt->compMap = gx2_comp_map_for_view(snap.tex, v, alpha_one);
                                    }
                                    if (is_stencil_view) {
                                        vt->surface.format = GX2_SURFACE_FORMAT_UINT_X24_G8;
                                        vt->compMap = GX2_COMP_MAP(GX2_SQ_SEL_G, GX2_SQ_SEL_0, GX2_SQ_SEL_0, GX2_SQ_SEL_1);
                                    }
                                    if (!tb->is_rt && !tb->gpu_owned) gx2_init_texture_regs_cpu_be(vt);
                                    else                              GX2InitTextureRegs(vt);
                                    vc->tb        = tb;
                                    vc->entry_gen = cur_vgen;
                                    vc->surf_gen  = tb->surf_gen;
                                }
                                gtex = &vc->tex;
                            } else {
                                gtex = &tb->tex;
                            }
                        } else {
                            gtex = &tb->tex;
                        }
                    }
                } else if (snap.dead_format) {
                    nvn_dead_slot_sampled(te, tex_id);
                }
                if (gtex) {
                    GX2SurfaceFormat fmt = gtex->surface.format;
                    tex_is_r32f = (fmt == GX2_SURFACE_FORMAT_FLOAT_R32 ||
                                   fmt == GX2_SURFACE_FORMAT_FLOAT_R32_G32 ||
                                   fmt == GX2_SURFACE_FORMAT_FLOAT_R32_G32_B32_A32);
                }
                if (tex_pool_quiescent && stage < 2 && bound_tb && bound_tb->ready && gtex &&
                    !(bound_vgen & 1u) && bound_tb->last_used_frame == g_gx2.frame_count &&
                    __atomic_load_n(&g_nvn_tex_pool_write_gen, __ATOMIC_RELAXED) == cur_tpg) {
                    tce->gen      = s_tex_id_cache_gen;
                    tce->pool_gen = cur_tpg;
                    tce->pool     = s_st.tex_pool;
                    tce->tex_id   = tex_id;
                    tce->vgen     = bound_vgen;
                    tce->surf_gen = bound_tb->surf_gen;
                    tce->gtex     = gtex;
                    tce->tb       = bound_tb;
                    tce->is_r32f  = tex_is_r32f;
                }
            }
        }
        if (s_st.smp_pool && (int)smp_id < s_st.smp_pool->count) {
            uint32_t cur_spg = s_st.cur_smp_pool_gen;
            SmpResolveCacheEntry *sce = &s_smp_resolve_cache[smp_id & (SMP_RESOLVE_CACHE_CAP - 1u)];
            if (__builtin_expect(smp_pool_quiescent &&
                                 sce->gen == s_smp_cache_gen &&
                                 sce->smp_id == smp_id &&
                                 sce->pool == s_st.smp_pool &&
                                 sce->pool_gen == cur_spg, 1)) {
                bound_sgen = sce->sgen;
                if (__builtin_expect(tex_is_r32f, 0)) {
                    if (!sce->gs_point) {
                        sd = &((NvnSamplerDesc *)s_st.smp_pool->entries)[smp_id];
                        sce->gs_point = gx2_sampler_get_point(sd);
                    }
                    gs = sce->gs_point;
                } else {
                    gs = sce->gs;
                }
            } else {
                sd = &((NvnSamplerDesc *)s_st.smp_pool->entries)[smp_id];
                bound_sgen = __atomic_load_n(&sd->gen, __ATOMIC_ACQUIRE);
                GX2Sampler *gs_norm = gx2_sampler_get_or_create(sd);
                GX2Sampler *gs_pt   = NULL;
                if (__builtin_expect(tex_is_r32f, 0)) {
                    gs_pt = gx2_sampler_get_point(sd);
                    gs    = gs_pt;
                } else {
                    gs = gs_norm;
                }
                if (smp_pool_quiescent && !(bound_sgen & 1u) && gs_norm &&
                    __atomic_load_n(&g_nvn_smp_pool_write_gen, __ATOMIC_RELAXED) == cur_spg) {
                    sce->gen      = s_smp_cache_gen;
                    sce->pool_gen = cur_spg;
                    sce->pool     = s_st.smp_pool;
                    sce->smp_id   = smp_id;
                    sce->sgen     = bound_sgen;
                    sce->gs       = gs_norm;
                    sce->gs_point = gs_pt;
                }
            }
        } else if (__builtin_expect(tex_is_r32f, 0)) {
            gs = s_st.default_smp_pt;
        }
    }
    if (__builtin_expect(!gtex, 0)) gtex = s_st.default_tex ? s_st.default_tex : gx2_default_texture();
    if (__builtin_expect(!gs, 0))   gs   = tex_is_r32f
        ? (s_st.default_smp_pt  ? s_st.default_smp_pt  : gx2_default_sampler(false))
        : (s_st.default_smp_lin ? s_st.default_smp_lin : gx2_default_sampler(true));
    out->unit   = (uint8_t)unit;
    out->skip   = 0u;
    out->handle = h;
    out->gtex   = gtex;
    out->gsmp   = gs;
    out->tb     = bound_tb;
    out->vgen   = bound_vgen;
    out->sgen   = bound_sgen;
    return true;
}

// Ultra-compact (< 512 B L1i) hot texture resolve: tex_id_cache + smp_resolve_cache direct hit!
static __attribute__((noinline)) bool resolve_one_texture(int stage, uint32_t unit, uint64_t h, uint32_t cur_sub,
                                                          bool tex_pool_quiescent, bool smp_pool_quiescent,
                                                          ResolvedTex *out) {
    if (__builtin_expect(stage < 2 && unit < 16u, 1)) {
        if (__builtin_expect(tex_handle_dedup_fast(stage, unit, h, cur_sub), 1)) {
            return false;
        }
        if (__builtin_expect(h != 0ull && tex_pool_quiescent && smp_pool_quiescent &&
                             s_st.tex_pool != NULL && s_st.smp_pool != NULL, 1)) {
            uint32_t tex_id = (uint32_t)(h & 0xFFFFFull);
            uint32_t smp_id = (uint32_t)((h >> 20) & 0xFFFull);
            if (__builtin_expect((int)tex_id < s_st.tex_pool->count &&
                                 (int)smp_id < s_st.smp_pool->count, 1)) {
                TexIdCacheEntry *tce = &s_tex_id_cache[tex_id & (TEX_ID_CACHE_CAP - 1u)];
                if (__builtin_expect(tce->gen == s_tex_id_cache_gen &&
                                     tce->tex_id == tex_id &&
                                     tce->pool == s_st.tex_pool &&
                                     tce->pool_gen == s_st.cur_tex_pool_gen, 1)) {
                    Gx2TexBackend *tb = tce->tb;
                    if (__builtin_expect(tb && tb->ready && !tb->dirty_upload &&
                                         !tb->db_needs_expand && !tb->cb_inval_dirty && !tb->db_inval_dirty &&
                                         tb->surf_gen == tce->surf_gen &&
                                         (!tb->is_zc_linear || tb->last_zc_flush_sub == cur_sub), 1)) {
                        SmpResolveCacheEntry *sce = &s_smp_resolve_cache[smp_id & (SMP_RESOLVE_CACHE_CAP - 1u)];
                        if (__builtin_expect(sce->gen == s_smp_cache_gen &&
                                             sce->smp_id == smp_id &&
                                             sce->pool == s_st.smp_pool &&
                                             sce->pool_gen == s_st.cur_smp_pool_gen, 1)) {
                            const GX2Sampler *gs = __builtin_expect(tce->is_r32f, 0) ? sce->gs_point : sce->gs;
                            if (__builtin_expect(gs != NULL && tce->gtex != NULL, 1)) {
                                if (__builtin_expect(tb->last_used_frame != g_gx2.frame_count, 0)) {
                                    tb->last_used_frame = g_gx2.frame_count;
                                    tb->last_used_ts    = g_gx2.submit_ts_cache;
                                }
                                out->unit   = (uint8_t)unit;
                                out->skip   = 0u;
                                out->handle = h;
                                out->gtex   = tce->gtex;
                                out->gsmp   = gs;
                                out->tb     = tb;
                                out->vgen   = tce->vgen;
                                out->sgen   = sce->sgen;
                                return true;
                            }
                        }
                    }
                }
            }
        }
    }
    return resolve_one_texture_cold(stage, unit, h, cur_sub, tex_pool_quiescent, smp_pool_quiescent, out);
}

static __attribute__((noinline)) void apply_resolved_tex_commit(int stage, const ResolvedTex *rt) {
    uint32_t unit = rt->unit;
    if (unit >= 16u) return;
#if GX2_PROF
    s_prof.tex_binds++;
#if GX2_PROF_SUBDRAW
    uint64_t _tbt0 = prof_now();
#endif
#endif
    if (rt->gtex) {
        set_stage_tex_smp_dedup(stage, unit, rt->gtex, rt->gsmp);
    } else if (rt->gsmp) {
        set_stage_tex_smp_dedup(stage, unit, NULL, rt->gsmp);
    }
    if (stage < 2) {
        LastTexSlot *ts = &s_st.last_tex_slot[stage][unit];
        ts->tb = rt->tb;
        if (rt->tb && (rt->tb->is_rt || rt->tb->gpu_owned)) {
            s_st.rt_bound_tex_mask[stage] |= (1u << unit);
        } else {
            s_st.rt_bound_tex_mask[stage] &= ~(1u << unit);
        }
        if (rt->handle && rt->tb && !(rt->sgen & 1u)) {
            ts->handle       = rt->handle;
            ts->view_gen     = rt->vgen;
            ts->surf_gen     = rt->tb->surf_gen;
            ts->smp_gen      = rt->sgen;
            ts->tex_pool_gen = ((s_st.cur_tex_pool_gen & 1u) == 0u) ? s_st.cur_tex_pool_gen : 0u;
            ts->smp_pool_gen = ((s_st.cur_smp_pool_gen & 1u) == 0u) ? s_st.cur_smp_pool_gen : 0u;
        } else {
            ts->handle       = 0ull;
            ts->tex_pool_gen = 0u;
            ts->smp_pool_gen = 0u;
        }
    }
#if GX2_PROF && GX2_PROF_SUBDRAW
    s_prof.bind_tex_ns += prof_now() - _tbt0;
#endif
}

static inline void apply_resolved_tex(int stage, const ResolvedTex *rt) {
    apply_resolved_tex_commit(stage, rt);
}

static ResolvedTex s_resolved_tex[2][16];

static __attribute__((noinline)) void resolve_stage_textures(const Gx2ShaderProg *sp, bool same_sp,
                                                             ResolvedTex resolved[2][16], uint8_t resolved_cnt[2]) {
    resolved_cnt[0] = 0u;
    resolved_cnt[1] = 0u;
    if (!sp) return;
    uint32_t cur_sub = s_st.cur_sub_gen;
    if (sp->has_pak_meta && !sp->is_fallback) {
        if (same_sp &&
            ((s_st.dirty_tex_mask[0] & sp->used_tex_mask[0]) |
             (s_st.dirty_tex_mask[1] & sp->used_tex_mask[1])) == 0u) {
            return;
        }
        uint32_t cur_tpg = s_st.cur_tex_pool_gen;
        uint32_t cur_spg = s_st.cur_smp_pool_gen;
        bool tex_pool_quiescent = ((cur_tpg & 1u) == 0u && cur_tpg != 0u &&
                                   __atomic_load_n(&g_nvn_tex_pool_write_gen, __ATOMIC_RELAXED) == cur_tpg);
        bool smp_pool_quiescent = ((cur_spg & 1u) == 0u && cur_spg != 0u &&
                                   __atomic_load_n(&g_nvn_smp_pool_write_gen, __ATOMIC_RELAXED) == cur_spg);
        for (int stage = 0; stage < 2; stage++) {
            uint32_t cnt = sp->tex_cnt[stage];
            if (cnt == 0u) continue;
            uint32_t dmask = same_sp ? (s_st.dirty_tex_mask[stage] & sp->used_tex_mask[stage]) : 0xFFFFFFFFu;
            if (!dmask) continue;
            uint8_t n = 0u;
            if (__builtin_expect(same_sp && sp->tex_slot_unique[stage], 1)) {
                const uint8_t *s2u = sp->tex_slot_to_unit[stage];
                while (dmask && n < 16u) {
                    uint32_t sl = (uint32_t)__builtin_ctz(dmask);
                    dmask &= dmask - 1u;
                    uint8_t unit = s2u[sl];
                    if (unit < 16u) {
                        uint64_t h = s_st.tex_handles[stage][sl];
                        if (__builtin_expect(tex_handle_dedup_fast(stage, (uint32_t)unit, h, cur_sub), 1)) {
                            continue;
                        }
                        if (resolve_one_texture(stage, (uint32_t)unit, h, cur_sub,
                                                tex_pool_quiescent, smp_pool_quiescent, &resolved[stage][n])) {
                            n++;
                        }
                    }
                }
            } else {
                const uint8_t *slots = sp->tex_slot[stage];
                const uint8_t *units = sp->tex_unit[stage];
                for (uint32_t i = 0; i < cnt && n < 16u; i++) {
                    uint8_t sl = slots[i];
                    if (sl < 32u && !((dmask >> sl) & 1u)) continue;
                    uint8_t unit = units[i];
                    uint64_t h = (sl < 32u) ? s_st.tex_handles[stage][sl] : 0ull;
                    if (__builtin_expect(unit < 16u && tex_handle_dedup_fast(stage, (uint32_t)unit, h, cur_sub), 1)) {
                        continue;
                    }
                    if (resolve_one_texture(stage, (uint32_t)unit, h, cur_sub,
                                            tex_pool_quiescent, smp_pool_quiescent, &resolved[stage][n])) {
                        n++;
                    }
                }
            }
            resolved_cnt[stage] = n;
        }
    } else {
        if (same_sp && ((s_st.dirty_tex_mask[0] | s_st.dirty_tex_mask[1]) & 0xFu) == 0u) return;
        uint32_t cur_tpg = s_st.cur_tex_pool_gen;
        uint32_t cur_spg = s_st.cur_smp_pool_gen;
        bool tex_pool_quiescent = ((cur_tpg & 1u) == 0u && cur_tpg != 0u &&
                                   __atomic_load_n(&g_nvn_tex_pool_write_gen, __ATOMIC_RELAXED) == cur_tpg);
        bool smp_pool_quiescent = ((cur_spg & 1u) == 0u && cur_spg != 0u &&
                                   __atomic_load_n(&g_nvn_smp_pool_write_gen, __ATOMIC_RELAXED) == cur_spg);
        for (int stage = 0; stage < 2; stage++) {
            uint32_t dmask = same_sp ? (s_st.dirty_tex_mask[stage] & 0xFu) : 0xFu;
            if (!dmask) continue;
            uint8_t n = 0u;
            for (uint32_t unit = 0; unit < 4u; unit++) {
                if (!((dmask >> unit) & 1u)) continue;
                uint64_t h = s_st.tex_handles[stage][unit];
                if (__builtin_expect(tex_handle_dedup_fast(stage, unit, h, cur_sub), 1)) {
                    continue;
                }
                if (resolve_one_texture(stage, unit, h, cur_sub,
                                        tex_pool_quiescent, smp_pool_quiescent, &resolved[stage][n])) {
                    n++;
                }
            }
            resolved_cnt[stage] = n;
        }
    }
}

static __attribute__((noinline)) void bind_texture_handle(int stage, uint32_t unit, uint64_t h) {
    ResolvedTex rt;
    uint32_t cur_tpg = s_st.cur_tex_pool_gen;
    uint32_t cur_spg = s_st.cur_smp_pool_gen;
    bool tex_pool_quiescent = ((cur_tpg & 1u) == 0u && cur_tpg != 0u &&
                               __atomic_load_n(&g_nvn_tex_pool_write_gen, __ATOMIC_RELAXED) == cur_tpg);
    bool smp_pool_quiescent = ((cur_spg & 1u) == 0u && cur_spg != 0u &&
                               __atomic_load_n(&g_nvn_smp_pool_write_gen, __ATOMIC_RELAXED) == cur_spg);
    if (resolve_one_texture(stage, unit, h, s_st.cur_sub_gen, tex_pool_quiescent, smp_pool_quiescent, &rt)) {
        apply_resolved_tex_commit(stage, &rt);
    }
}

// Outlined cold VS GMem/SSBO binding helper (runs only for shaders with vs_gmem_bind != NONE)
static __attribute__((noinline)) void bind_vs_gmem_buffer(const ShaderPakEntry *pak,
                                                          uint32_t gmem_total,
                                                          const uint32_t vs_ssbo_off[16],
                                                          const uint32_t vs_ssbo_sz[16],
                                                          bool gmem_hash_cached,
                                                          uint64_t cached_gh) {
#if GX2_PROF && GX2_PROF_SUBDRAW
    uint64_t _tg0 = prof_now();
#endif
    if (gmem_total > 0u) {
        bool is_tex = (pak->vs_gmem_bind & SHADER_PAK_BIND_TEX_FLAG) != 0u;
        uint64_t gh;
        if (gmem_hash_cached) {
            gh = cached_gh;
        } else {
            gh = fnv64_init();
            gh = fnv64_u32(gh, is_tex ? 1u : 0u);
            gh = fnv64_u32(gh, gmem_total);
            uint32_t sm = s_st.ssbo_bound_mask[0];
            gh = fnv64_u32(gh, sm);
            while (sm) {
                uint32_t i = (uint32_t)__builtin_ctz(sm);
                sm &= sm - 1u;
                if (vs_ssbo_sz[i] > 0u) {
                    gh = fnv64_u32(gh, (i << 24) ^ vs_ssbo_off[i]);
                    gh = fnv64_u32(gh, vs_ssbo_sz[i]);
                    gh = fnv64_u64(gh, s_st.ssbos[0][i].address);
                    gh = fnv64_u64(gh, s_st.ssbos[0][i].size);
                    uint32_t sg = gx2_guest_dirty_gen_at(s_st.ssbos[0][i].address, vs_ssbo_sz[i], NULL);
                    gh = fnv64_u32(gh, sg);
                }
            }
            s_st.ssbo_dirty            = false;
            s_st.cached_gmem_is_tex    = is_tex;
            s_st.cached_gmem_ssbo_mask = pak->vs_ssbo_read;
            s_st.cached_gmem_total     = gmem_total;
            s_st.cached_gmem_hash      = gh;
            memcpy(s_st.cached_vs_ssbo_off, vs_ssbo_off, sizeof s_st.cached_vs_ssbo_off);
            memcpy(s_st.cached_vs_ssbo_sz,  vs_ssbo_sz,  sizeof s_st.cached_vs_ssbo_sz);
        }

        uint32_t gset  = (uint32_t)((gh ^ (gh >> 32)) * 0x9e3779b1u >> 28) & (GMEM_RING_SETS - 1u);
        uint32_t gbase = gset * GMEM_RING_WAYS;
        GmemRingCacheEntry *ghit = NULL;
        uint32_t want_gen = is_tex ? s_gmem_tex2d_pool.cache_gen : s_ring_cache_gen;
        for (uint32_t gw = 0u; gw < GMEM_RING_WAYS; gw++) {
            GmemRingCacheEntry *ge = &s_gmem_ring_cache[gbase + gw];
            if (ge->gen == want_gen &&
                ge->hash == gh &&
                ge->gmem_total == gmem_total &&
                ge->is_tex == is_tex &&
                (!is_tex || ge->tex_slot != NULL)) {
                bool clean = true;
                if (__builtin_expect(s_cur_mut_gen != ge->mut_gen, 0)) {
                    for (uint32_t k = 0u; k < ge->ssbo_cnt; k++) {
                        if (!mut_gen_pages_clean(ge->ssbo_p0[k], ge->ssbo_p1[k], ge->mut_gen)) {
                            clean = false;
                            break;
                        }
                    }
                }
                if (!clean) {
                    if (ge->is_tex && ge->tex_slot) invalidate_last_tex_ptr(&ge->tex_slot->tex);
                    ge->gen = 0u;
                    continue;
                }
                if (ge->sub_gen != s_coh_sub_gen) {
                    const uint8_t *base_ptr = ge->is_tex ? ge->tex_slot->buf : ge->ubo_ptr;
                    bool same = true;
                    for (uint32_t k = 0u; k < ge->ssbo_cnt; k++) {
                        bool coh = false;
                        uint32_t dgen = gx2_guest_dirty_gen_at(ge->ssbo_addr[k], (uint64_t)ge->ssbo_sz[k], &coh);
                        if (!coh && !((ge->ssbo_coh_mask >> k) & 1u) && dgen == ge->ssbo_dirty_gen[k]) {
                            continue;
                        }
                        if (dgen != ge->ssbo_dirty_gen[k]) {
                            same = false;
                            break;
                        }
                        const uint8_t *src_k = (const uint8_t *)g_cptr(ge->ssbo_addr[k]);
                        const uint8_t *dst_k = base_ptr + ge->ssbo_off[k];
                        bool eq = (ge->is_tex && !g_gx2_is_real_wiiu)
                            ? buf_eq_bswap32(src_k, dst_k, ge->ssbo_sz[k])
                            : (memcmp(src_k, dst_k, (size_t)ge->ssbo_sz[k]) == 0);
                        if (!eq) {
                            same = false;
                            break;
                        }
                    }
                    if (!same) {
                        if (ge->is_tex && ge->tex_slot) invalidate_last_tex_ptr(&ge->tex_slot->tex);
                        ge->gen = 0u;
                        continue;
                    }
                    ge->sub_gen = s_coh_sub_gen;
                }
                ge->mut_gen = s_cur_mut_gen;
                ghit = ge;
                break;
            }
        }

        if (ghit) {
#if GX2_PROF
            s_prof.gmem_hits++;
#endif
            if (is_tex) {
                uint32_t tex_slot = (uint32_t)(pak->vs_gmem_bind & 0x7Fu);
                bind_tex2d_point(0, tex_slot, &ghit->tex_slot->tex);
            } else {
                set_stage_ubo_dedup(0, (uint32_t)pak->vs_gmem_bind, ghit->ubo_sz, ghit->ubo_ptr);
            }
        } else if (is_tex) {
#if GX2_PROF
            s_prof.gmem_misses++;
#endif
            uint32_t tex_slot = (uint32_t)(pak->vs_gmem_bind & 0x7Fu);
            uint32_t tier     = tex2d_tier_for_size(gmem_total);
            Tex2dPoolSlot *slot = tex2d_pool_alloc(&s_gmem_tex2d_pool, tier);
            if (slot) {
                uint8_t *dst        = slot->buf;
                uint32_t data_bytes = slot->data_rows * slot->dst_row;
                if (data_bytes > slot->img_sz) data_bytes = slot->img_sz;

                uint32_t written_end = 0u;
                uint8_t  rec_cnt = 0u;
                uint64_t rec_addr[16];
                uint32_t rec_off[16];
                uint32_t rec_sz[16];
                for (uint32_t i = 0; i < 16u; i++) {
                    if (vs_ssbo_sz[i] == 0u || vs_ssbo_off[i] >= data_bytes) continue;
                    if (vs_ssbo_off[i] > written_end) {
                        memset(dst + written_end, 0, vs_ssbo_off[i] - written_end);
                    }
                    uint32_t csz = vs_ssbo_sz[i];
                    if (vs_ssbo_off[i] + csz > data_bytes) csz = data_bytes - vs_ssbo_off[i];
                    if (g_gx2_is_real_wiiu) {
                        memcpy(dst + vs_ssbo_off[i],
                               (const uint8_t *)g_cptr(s_st.ssbos[0][i].address), csz);
                    } else {
                        copy_le32_to_be32(dst + vs_ssbo_off[i],
                                          (const uint8_t *)g_cptr(s_st.ssbos[0][i].address), csz);
                    }
                    rec_addr[rec_cnt] = s_st.ssbos[0][i].address;
                    rec_off[rec_cnt]  = vs_ssbo_off[i];
                    rec_sz[rec_cnt]   = csz;
                    rec_cnt++;
                    written_end = vs_ssbo_off[i] + csz;
                }
                if (written_end < slot->prev_written_bytes) {
                    uint32_t zend = (slot->prev_written_bytes < data_bytes) ? slot->prev_written_bytes : data_bytes;
                    if (written_end < zend) {
                        memset(dst + written_end, 0, zend - written_end);
                    }
                }
                slot->prev_written_bytes = written_end;
                if (!g_gx2_is_real_wiiu && data_bytes + slot->dst_row <= slot->img_sz) {
                    fill_tex2d_sentinel_row(dst + data_bytes, slot->dst_row);
                }
                tex2d_pool_mark_dirty(&s_gmem_tex2d_pool, tier, slot);

                uint32_t cur_gen = s_gmem_tex2d_pool.cache_gen;
                uint32_t pick = gbase + (s_gmem_ring_rr[gset]++ & (GMEM_RING_WAYS - 1u));
                for (uint32_t gw = 0u; gw < GMEM_RING_WAYS; gw++) {
                    uint32_t gi = gbase + gw;
                    uint32_t eg = s_gmem_ring_cache[gi].is_tex ? cur_gen : s_ring_cache_gen;
                    if (s_gmem_ring_cache[gi].gen != eg) { pick = gi; break; }
                }
                GmemRingCacheEntry *ge = &s_gmem_ring_cache[pick];
                ge->gen           = cur_gen;
                ge->sub_gen       = s_coh_sub_gen;
                ge->hash          = gh;
                ge->gmem_total    = gmem_total;
                ge->is_tex        = true;
                ge->ssbo_cnt      = rec_cnt;
                ge->mut_gen       = s_cur_mut_gen;
                ge->ssbo_coh_mask = 0u;
                for (uint32_t k = 0u; k < rec_cnt; k++) {
                    ge->ssbo_addr[k] = rec_addr[k];
                    ge->ssbo_off[k]  = rec_off[k];
                    ge->ssbo_sz[k]   = rec_sz[k];
                    uint32_t p0 = 0xFFFFFFFFu, p1 = 0u;
                    if (!coh_page_range(rec_addr[k], (uint64_t)rec_sz[k], &p0, &p1)) p0 = 0xFFFFFFFFu;
                    ge->ssbo_p0[k]   = p0;
                    ge->ssbo_p1[k]   = p1;
                    bool scoh = false;
                    ge->ssbo_dirty_gen[k] = gx2_guest_dirty_gen_at(rec_addr[k], (uint64_t)rec_sz[k], &scoh);
                    if (scoh) ge->ssbo_coh_mask |= (uint16_t)(1u << k);
                }
                ge->ubo_sz     = 0u;
                ge->ubo_ptr    = NULL;
                ge->tex_slot   = slot;
                bind_tex2d_point(0, tex_slot, &slot->tex);
            } else {
                bind_zero_cbuf(0, pak->vs_gmem_bind);
            }
        } else {
#if GX2_PROF
            s_prof.gmem_misses++;
#endif
            uint32_t sz = (gmem_total + 255u) & ~255u;
            if (sz > 65536u) sz = 65536u;
            uint8_t *dst = ubo_ring_alloc(sz, GX2_UNIFORM_BLOCK_ALIGNMENT);
            if (dst) {
                uint32_t written_end = 0u;
                uint8_t  rec_cnt = 0u;
                uint64_t rec_addr[16];
                uint32_t rec_off[16];
                uint32_t rec_sz[16];
                for (uint32_t i = 0; i < 16u; i++) {
                    if (vs_ssbo_sz[i] == 0u || vs_ssbo_off[i] >= sz) continue;
                    if (vs_ssbo_off[i] > written_end) {
                        memset(dst + written_end, 0, vs_ssbo_off[i] - written_end);
                    }
                    uint32_t csz = vs_ssbo_sz[i];
                    if (vs_ssbo_off[i] + csz > sz) csz = sz - vs_ssbo_off[i];
                    memcpy(dst + vs_ssbo_off[i],
                           (const uint8_t *)g_cptr(s_st.ssbos[0][i].address), csz);
                    rec_addr[rec_cnt] = s_st.ssbos[0][i].address;
                    rec_off[rec_cnt]  = vs_ssbo_off[i];
                    rec_sz[rec_cnt]   = csz;
                    rec_cnt++;
                    written_end = vs_ssbo_off[i] + csz;
                }
                if (written_end < sz) {
                    memset(dst + written_end, 0, sz - written_end);
                }
                ubo_ring_mark_dirty(dst, sz, GX2_INVALIDATE_MODE_UNIFORM_BLOCK);

                uint32_t pick = gbase + (s_gmem_ring_rr[gset]++ & (GMEM_RING_WAYS - 1u));
                for (uint32_t gw = 0u; gw < GMEM_RING_WAYS; gw++) {
                    uint32_t gi = gbase + gw;
                    uint32_t eg = s_gmem_ring_cache[gi].is_tex ? s_gmem_tex2d_pool.cache_gen : s_ring_cache_gen;
                    if (s_gmem_ring_cache[gi].gen != eg) { pick = gi; break; }
                }
                GmemRingCacheEntry *ge = &s_gmem_ring_cache[pick];
                ge->gen           = s_ring_cache_gen;
                ge->sub_gen       = s_coh_sub_gen;
                ge->hash          = gh;
                ge->gmem_total    = gmem_total;
                ge->is_tex        = false;
                ge->ssbo_cnt      = rec_cnt;
                ge->mut_gen       = s_cur_mut_gen;
                ge->ssbo_coh_mask = 0u;
                for (uint32_t k = 0u; k < rec_cnt; k++) {
                    ge->ssbo_addr[k] = rec_addr[k];
                    ge->ssbo_off[k]  = rec_off[k];
                    ge->ssbo_sz[k]   = rec_sz[k];
                    uint32_t p0 = 0xFFFFFFFFu, p1 = 0u;
                    if (!coh_page_range(rec_addr[k], (uint64_t)rec_sz[k], &p0, &p1)) p0 = 0xFFFFFFFFu;
                    ge->ssbo_p0[k]   = p0;
                    ge->ssbo_p1[k]   = p1;
                    bool scoh = false;
                    ge->ssbo_dirty_gen[k] = gx2_guest_dirty_gen_at(rec_addr[k], (uint64_t)rec_sz[k], &scoh);
                    if (scoh) ge->ssbo_coh_mask |= (uint16_t)(1u << k);
                }
                ge->ubo_sz     = sz;
                ge->ubo_ptr    = dst;
                ge->tex_slot   = NULL;
                set_stage_ubo_dedup(0, (uint32_t)pak->vs_gmem_bind, sz, dst);
            } else {
                bind_zero_cbuf(0, pak->vs_gmem_bind);
            }
        }
    } else {
        bind_zero_cbuf(0, pak->vs_gmem_bind);
    }
#if GX2_PROF && GX2_PROF_SUBDRAW
    s_prof.ubo_gmem_ns += prof_now() - _tg0;
#endif
}

// Cold full resource bind path (shader switch, ring/pool wrap, or fallback shader): outlined noinline
// so bind_stage_ubos_and_textures() keeps the 90%+ same_sp fast path in < 2 KiB of Espresso L1i!
static __attribute__((noinline)) void bind_stage_ubos_full(Gx2ShaderProg *sp,
                                                           const ResolvedTex resolved[2][16],
                                                           const uint8_t resolved_cnt[2],
                                                           bool have_resolved,
                                                           uint32_t gen_start,
                                                           uint32_t t2d_start) {
    if (sp->has_pak_meta && !sp->is_fallback) {
        const ShaderPakEntry *pak = &sp->pak;
#if GX2_PROF
        s_prof.same_sp_misses++;
#endif

        // Bounded 2-iteration retry: if any ubo_ring or tex2d pool wraps on slot k of a draw,
        // re-bind slots 0..k-1 cleanly from the fresh half BEFORE submitting GX2Draw*!
        for (int attempt = 0; attempt < 2; attempt++) {
            // 0. Plan packed VS SSBO layout inside gmem_tex (16-byte aligned offsets, capped at 1 MiB)
            // Skip memset(vs_ssbo_off/sz) completely when vs_gmem_bind == NONE or no VS SSBOs bound!
            uint32_t vs_ssbo_off[16];
            uint32_t vs_ssbo_sz[16];
            uint32_t gmem_total = 0u;
            bool     gmem_hash_cached = false;
            uint64_t cached_gh = 0ull;
            if (pak->vs_gmem_bind != SHADER_PAK_BIND_NONE && s_st.ssbo_bound_mask[0] != 0u) {
                bool is_tex_gmem = (pak->vs_gmem_bind & SHADER_PAK_BIND_TEX_FLAG) != 0u;
                if (!s_st.ssbo_dirty &&
                    s_st.cached_gmem_ssbo_mask == pak->vs_ssbo_read &&
                    s_st.cached_gmem_is_tex == is_tex_gmem) {
                    memcpy(vs_ssbo_off, s_st.cached_vs_ssbo_off, sizeof vs_ssbo_off);
                    memcpy(vs_ssbo_sz,  s_st.cached_vs_ssbo_sz,  sizeof vs_ssbo_sz);
                    gmem_total       = s_st.cached_gmem_total;
                    cached_gh        = s_st.cached_gmem_hash;
                    gmem_hash_cached = true;
                } else {
                    memset(vs_ssbo_off, 0, sizeof vs_ssbo_off);
                    memset(vs_ssbo_sz,  0, sizeof vs_ssbo_sz);
                    for (int pass = 0; pass < 2 && gmem_total == 0u; pass++) {
                        uint32_t sm = s_st.ssbo_bound_mask[0];
                        if (pass == 0 && pak->vs_ssbo_read) sm &= pak->vs_ssbo_read;
                        while (sm) {
                            uint32_t i = (uint32_t)__builtin_ctz(sm);
                            sm &= sm - 1u;
                            NvnBufRange sb = s_st.ssbos[0][i];
                            if (!sb.address || !sb.size) continue;
                            uint32_t cur = (gmem_total + 15u) & ~15u;
                            if (cur >= 1024u * 1024u) break;
                            uint32_t avail = (1024u * 1024u) - cur;
                            uint32_t sz    = (sb.size > avail) ? avail : (uint32_t)sb.size;
                            vs_ssbo_off[i] = cur;
                            vs_ssbo_sz[i]  = sz;
                            gmem_total     = cur + sz;
                        }
                    }
                }
            }

            bool vs_uses_ssbo = (pak->vs_gmem_bind != SHADER_PAK_BIND_NONE || pak->vs_ssbo_read != 0u);
            bool has_vs_ssbo  = (gmem_total > 0u) || (vs_uses_ssbo && s_st.ssbo_bound_mask[0] != 0u);
            bool has_fs_ssbo  = (pak->fs_cbuf_map[0] != SHADER_PAK_BIND_NONE) && (s_st.ssbo_bound_mask[1] != 0u);
            bool cb0_hash_ready = false;
            uint64_t cb0_hash   = 0ull;

            // 1. Bind VS and FS cbufs using precomputed compact binding lists (zero empty-slot scans):
            for (int stage = 0; stage < 2; stage++) {
                uint32_t ccnt = sp->cbuf_cnt[stage];
                const uint8_t *ck    = sp->cbuf_k[stage];
                const uint8_t *cbind = sp->cbuf_bind[stage];
                for (uint32_t ci_idx = 0; ci_idx < ccnt; ci_idx++) {
                    uint32_t k    = ck[ci_idx];
                    uint8_t  bind = cbind[ci_idx];

                    if (k == 0u) {
                        bool stage_any_ssbo = (stage == 0)
                            ? (vs_uses_ssbo && has_vs_ssbo)
                            : (has_fs_ssbo || (vs_uses_ssbo && has_vs_ssbo));
                        if (!stage_any_ssbo) {
                            if (bind & SHADER_PAK_BIND_TEX_FLAG) {
                                bind_zero_cbuf(stage, bind);
                            } else if (s_st.zero_cb0) {
                                set_stage_ubo_dedup(stage, (uint32_t)bind, 0x800u, s_st.zero_cb0);
                            } else {
                                bind_zero_cbuf(stage, bind);
                            }
                            continue;
                        }
                        if (!cb0_hash_ready) {
                            uint64_t ch = fnv64_init();
                            uint32_t vsm = (gmem_total > 0u || vs_uses_ssbo) ? s_st.ssbo_bound_mask[0] : 0u;
                            uint32_t fsm = has_fs_ssbo ? s_st.ssbo_bound_mask[1] : 0u;
                            ch = fnv64_u32(ch, (vsm << 16) | fsm);
                            while (vsm) {
                                uint32_t i = (uint32_t)__builtin_ctz(vsm);
                                vsm &= vsm - 1u;
                                if (gmem_total > 0u && vs_ssbo_sz[i] > 0u) {
                                    ch = fnv64_u32(ch, ((1u << 28) | (i << 24)) ^ vs_ssbo_off[i]);
                                    ch = fnv64_u32(ch, (uint32_t)s_st.ssbos[0][i].size);
                                } else if (vs_uses_ssbo && s_st.ssbos[0][i].address && s_st.ssbos[0][i].size) {
                                    ch = fnv64_u32(ch, (2u << 28) | i);
                                    ch = fnv64_u64(ch, s_st.ssbos[0][i].address);
                                    ch = fnv64_u32(ch, (uint32_t)s_st.ssbos[0][i].size);
                                }
                            }
                            while (fsm) {
                                uint32_t i = (uint32_t)__builtin_ctz(fsm);
                                fsm &= fsm - 1u;
                                if (s_st.ssbos[1][i].address && s_st.ssbos[1][i].size) {
                                    ch = fnv64_u32(ch, (3u << 28) | i);
                                    ch = fnv64_u64(ch, s_st.ssbos[1][i].address);
                                    ch = fnv64_u32(ch, (uint32_t)s_st.ssbos[1][i].size);
                                }
                            }
                            cb0_hash       = ch;
                            cb0_hash_ready = true;
                        }

                        bool is_tex = (bind & SHADER_PAK_BIND_TEX_FLAG) != 0u;
                        uint32_t cb0_tgen = s_cb0_tex2d_pool.cache_gen;
                        uint32_t cset  = (uint32_t)((cb0_hash ^ (cb0_hash >> 32)) * 0x9e3779b1u >> 29) & (CB0_RING_SETS - 1u);
                        uint32_t cbase = cset * CB0_RING_WAYS;
                        Cb0RingCacheEntry *hit = NULL;
                        for (uint32_t cw = 0u; cw < CB0_RING_WAYS; cw++) {
                            Cb0RingCacheEntry *cand_ce = &s_cb0_ring_cache[cbase + cw];
                            if (cand_ce->hash != cb0_hash) continue;
                            if (is_tex && cand_ce->tex_gen == cb0_tgen && cand_ce->tex_slot != NULL) {
                                hit = cand_ce;
                                break;
                            }
                            if (!is_tex && cand_ce->ubo_gen == s_ring_cache_gen && cand_ce->ubo_ptr != NULL) {
                                hit = cand_ce;
                                break;
                            }
                        }
                        if (hit) {
                            if (is_tex) {
                                bind_tex2d_point(stage, (uint32_t)(bind & 0x7Fu), &hit->tex_slot->tex);
                            } else {
                                set_stage_ubo_dedup(stage, (uint32_t)bind, 0x800u, hit->ubo_ptr);
                            }
                            continue;
                        }

                        // Populate VS/FS SSBO descriptors at 0x110+16*i / 0x510+16*i in Little-Endian
                        memset(s_cb0_scratch, 0, 0x800u);
                        for (uint32_t i = 0; i < 16u; i++) {
                            if (gmem_total > 0u && vs_ssbo_sz[i] > 0u) {
                                uint8_t *w = s_cb0_scratch + 0x110u + 16u * i;
                                le_st32(w +  0, vs_ssbo_off[i]);
                                le_st32(w +  4, 1u);
                                le_st32(w +  8, (uint32_t)s_st.ssbos[0][i].size);
                                le_st32(w + 12, 0u);
                            } else if (vs_uses_ssbo && s_st.ssbos[0][i].address && s_st.ssbos[0][i].size) {
                                uint8_t *w = s_cb0_scratch + 0x110u + 16u * i;
                                le_st32(w +  0, (uint32_t)(s_st.ssbos[0][i].address & 0xFFFFFFFFull));
                                le_st32(w +  4, (uint32_t)(s_st.ssbos[0][i].address >> 32));
                                le_st32(w +  8, (uint32_t)s_st.ssbos[0][i].size);
                                le_st32(w + 12, 0u);
                            }
                            if (has_fs_ssbo && s_st.ssbos[1][i].address && s_st.ssbos[1][i].size) {
                                uint8_t *w = s_cb0_scratch + 0x510u + 16u * i;
                                le_st32(w +  0, (uint32_t)(s_st.ssbos[1][i].address & 0xFFFFFFFFull));
                                le_st32(w +  4, (uint32_t)(s_st.ssbos[1][i].address >> 32));
                                le_st32(w +  8, (uint32_t)s_st.ssbos[1][i].size);
                                le_st32(w + 12, 0u);
                            }
                        }

                        if (is_tex) {
                            uint32_t tex_slot = (uint32_t)(bind & 0x7Fu);
                            Tex2dPoolSlot *slot = tex2d_pool_alloc(&s_cb0_tex2d_pool, TEX2D_TIER_XS);
                            if (!slot) {
                                bind_zero_cbuf(stage, bind);
                                continue;
                            }
                            fill_tex2d_rows(slot->buf, slot->img_sz, slot->dst_row, s_cb0_scratch,
                                            0x800u, false, 256u * 16u, slot->data_rows, true,
                                            &slot->prev_written_bytes);
                            tex2d_pool_mark_dirty(&s_cb0_tex2d_pool, TEX2D_TIER_XS, slot);

                            uint32_t cur_tgen = s_cb0_tex2d_pool.cache_gen;
                            Cb0RingCacheEntry *ce = NULL;
                            for (uint32_t cw = 0u; cw < CB0_RING_WAYS; cw++) {
                                uint32_t ci = cbase + cw;
                                if (s_cb0_ring_cache[ci].hash == cb0_hash &&
                                    (s_cb0_ring_cache[ci].ubo_gen == s_ring_cache_gen ||
                                     s_cb0_ring_cache[ci].tex_gen == cur_tgen)) {
                                    ce = &s_cb0_ring_cache[ci];
                                    break;
                                }
                            }
                            if (!ce) {
                                uint32_t pick = cbase + (s_cb0_ring_rr[cset]++ & (CB0_RING_WAYS - 1u));
                                for (uint32_t cw = 0u; cw < CB0_RING_WAYS; cw++) {
                                    uint32_t ci = cbase + cw;
                                    if (s_cb0_ring_cache[ci].ubo_gen != s_ring_cache_gen &&
                                        s_cb0_ring_cache[ci].tex_gen != cur_tgen) {
                                        pick = ci;
                                        break;
                                    }
                                }
                                ce = &s_cb0_ring_cache[pick];
                                ce->hash    = cb0_hash;
                                ce->ubo_gen = 0u;
                                ce->ubo_ptr = NULL;
                            }
                            ce->tex_gen  = cur_tgen;
                            ce->tex_slot = slot;
                            bind_tex2d_point(stage, tex_slot, &slot->tex);
                        } else {
                            uint8_t *cb0 = ubo_ring_alloc(0x800u, GX2_UNIFORM_BLOCK_ALIGNMENT);
                            if (!cb0) {
                                bind_zero_cbuf(stage, bind);
                                continue;
                            }
                            memcpy(cb0, s_cb0_scratch, 0x800u);
                            ubo_ring_mark_dirty(cb0, 0x800u, GX2_INVALIDATE_MODE_UNIFORM_BLOCK);

                            uint32_t cur_tgen = s_cb0_tex2d_pool.cache_gen;
                            Cb0RingCacheEntry *ce = NULL;
                            for (uint32_t cw = 0u; cw < CB0_RING_WAYS; cw++) {
                                uint32_t ci = cbase + cw;
                                if (s_cb0_ring_cache[ci].hash == cb0_hash &&
                                    (s_cb0_ring_cache[ci].ubo_gen == s_ring_cache_gen ||
                                     s_cb0_ring_cache[ci].tex_gen == cur_tgen)) {
                                    ce = &s_cb0_ring_cache[ci];
                                    break;
                                }
                            }
                            if (!ce) {
                                uint32_t pick = cbase + (s_cb0_ring_rr[cset]++ & (CB0_RING_WAYS - 1u));
                                for (uint32_t cw = 0u; cw < CB0_RING_WAYS; cw++) {
                                    uint32_t ci = cbase + cw;
                                    if (s_cb0_ring_cache[ci].ubo_gen != s_ring_cache_gen &&
                                        s_cb0_ring_cache[ci].tex_gen != cur_tgen) {
                                        pick = ci;
                                        break;
                                    }
                                }
                                ce = &s_cb0_ring_cache[pick];
                                ce->hash     = cb0_hash;
                                ce->tex_gen  = 0u;
                                ce->tex_slot = NULL;
                            }
                            ce->ubo_gen = s_ring_cache_gen;
                            ce->ubo_ptr = cb0;
                            set_stage_ubo_dedup(stage, (uint32_t)bind, 0x800u, cb0);
                        }
                        continue;
                    }

                    NvnBufRange br = { 0, 0 };
                    if (k == 1u) {
                        // Fast path: pre-resolved CB1 sidecar pointer + cached GX2Texture* on Gx2ShaderProg
                        const uint8_t *cb1_raw = sp->cb1_ptr[stage];
                        uint32_t       cb1_sz  = sp->cb1_sz[stage];
                        if (!cb1_raw && s_st.program) {
                            const NvnShaderStage *ss = &s_st.program->stages[stage];
                            if (ss->code_addr && ss->const_offset && ss->const_size) {
                                const uint8_t *code = (const uint8_t *)g_cptr(ss->code_addr);
                                bool is_wush = (le_ld32(code + 0x04) == 0x57555348u &&
                                                le_ld32(code + 0x18) == 0x48535557u);
                                if (!is_wush) {
                                    br.address = ss->code_addr + (uint64_t)ss->const_offset;
                                    br.size    = (uint64_t)ss->const_size;
                                }
                            }
                        }
                        if (cb1_raw && cb1_sz) {
                            if (bind & SHADER_PAK_BIND_TEX_FLAG) {
                                uint32_t tex_slot = (uint32_t)(bind & 0x7Fu);
                                GX2Texture *ctex = sp->cb1_tex[stage];
                                if (__builtin_expect(ctex != NULL, 1)) {
                                    bind_tex2d_point(stage, tex_slot, ctex);
                                } else {
                                    ctex = bind_cb1_as_tex2d(stage, tex_slot, cb1_raw, cb1_sz);
                                    if (ctex) sp->cb1_tex[stage] = ctex;
                                }
                            } else {
                                // CB1 sidecar entries are pre-aligned/padded to 256B & cache-flushed once at load
                                uint32_t max_sz  = ((uint32_t)bind < 16u && sp->ubo_max_sz[stage][bind])
                                                 ? (uint32_t)sp->ubo_max_sz[stage][bind] : 65536u;
                                uint32_t bind_sz = (cb1_sz > max_sz) ? max_sz : cb1_sz;
                                set_stage_ubo_dedup(stage, (uint32_t)bind, bind_sz, cb1_raw);
                            }
                            continue;
                        }
                    } else if (k >= 3u) {
                        br = (k - 3u < SHADER_PAK_MAX_CBUFS) ? s_st.ubos[stage][k - 3u] : (NvnBufRange){ 0, 0 };
                    }

                    if (!br.address || !br.size) {
                        bind_zero_cbuf(stage, bind);
                    } else if (bind & SHADER_PAK_BIND_TEX_FLAG) {
                        bind_buf_as_tex2d(stage, (uint32_t)(bind & 0x7Fu), br, 256u, 16u);
                    } else {
                        uint32_t max_sz = ((uint32_t)bind < 16u) ? (uint32_t)sp->ubo_max_sz[stage][bind] : 0u;
                        bind_ubo_block(stage, (uint32_t)bind, br, max_sz);
                    }
                }
            }

            // 2. Bind packed VS GMem buffer if shader accesses SSBO/GMem (32-entry cross-submit cache)
            if (pak->vs_gmem_bind != SHADER_PAK_BIND_NONE) {
                bind_vs_gmem_buffer(pak, gmem_total, vs_ssbo_off, vs_ssbo_sz, gmem_hash_cached, cached_gh);
            }

            if (__builtin_expect((s_ring_cache_gen != gen_start || s_tex2d_pool_gen != t2d_start) &&
                                 attempt == 0, 0)) {
                have_resolved = false;
                gen_start     = s_ring_cache_gen;
                t2d_start     = s_tex2d_pool_gen;
                continue;
            }
            break;
        }

        // 3. Bind VS and FS sampled textures BEFORE RScale so DRS-scaled RTs feed rscale[tslot + 1]!
        if (have_resolved && s_ring_cache_gen == gen_start && s_tex2d_pool_gen == t2d_start) {
            for (int stage = 0; stage < 2; stage++) {
                uint8_t n = resolved_cnt[stage];
                for (uint8_t i = 0; i < n; i++) {
                    apply_resolved_tex(stage, &resolved[stage][i]);
                }
            }
        } else {
            for (int stage = 0; stage < 2; stage++) {
                uint32_t tcnt = sp->tex_cnt[stage];
                const uint8_t *slots = sp->tex_slot[stage];
                const uint8_t *units = sp->tex_unit[stage];
                for (uint32_t i = 0; i < tcnt; i++) {
                    uint8_t sl = slots[i];
                    uint64_t h = (sl < 32u) ? s_st.tex_handles[stage][sl] : 0ull;
                    bind_texture_handle(stage, (uint32_t)units[i], h);
                }
            }
        }
        if (__builtin_expect(g_any_rt_drs_active && pak->fs_rscale_bind == SHADER_PAK_BIND_NONE &&
                             !s_drs_halfres_unsafe, 0)) {
            uint32_t tcnt = sp->tex_cnt[1];
            const uint8_t *units = sp->tex_unit[1];
            for (uint32_t i = 0; i < tcnt; i++) {
                uint8_t u = units[i];
                Gx2TexBackend *tb = (u < 16u) ? s_st.last_tex_slot[1][u].tb : NULL;
                if (tb && tb->width == 512u && tb->height == 288u &&
                    (tb->drs_x < 0.999f || tb->drs_y < 0.999f)) {
                    s_drs_halfres_unsafe = true;
                    LOG("[gx2/drs] half-res 512x288 Post-FX DRS disabled (consumer fs=%016llx has no rscale)\n",
                        (unsigned long long)sp->fs_hash);
                    break;
                }
            }
        }

        // 4. Bind RScale UBO for FS (7 static pre-flushed DRS steps fast-path + 16-slot DRS composite cache)
        if (pak->fs_rscale_bind != SHADER_PAK_BIND_NONE) {
            float *rsubo = get_rscale_ubo_for_prog(sp, s_st.cur_rscale_x, s_st.cur_rscale_y);
            if (rsubo) {
                set_stage_ubo_dedup(1, (uint32_t)pak->fs_rscale_bind, 1280u, rsubo);
            }
        }
        if (s_ring_cache_gen == gen_start && s_tex2d_pool_gen == t2d_start) {
            s_st.last_bound_sp       = sp;
            s_st.last_bind_ring_gen  = gen_start;
            s_st.last_bind_tex2d_gen = t2d_start;
            s_st.last_rscale_x       = s_st.cur_rscale_x;
            s_st.last_rscale_y       = s_st.cur_rscale_y;
            s_st.dirty_ubo_mask[0]   = 0u;
            s_st.dirty_ubo_mask[1]   = 0u;
            s_st.dirty_tex_mask[0]   = 0u;
            s_st.dirty_tex_mask[1]   = 0u;
        } else {
            dirty_all_res_masks();
        }
        return;
    }

    // Fallback bring-up path (no WSPK reflection metadata)
    for (int stage = 0; stage < 2; stage++) {
        for (uint32_t slot = 0; slot < 8u; slot++) {
            bind_ubo_block(stage, slot, s_st.ubos[stage][slot], 0u);
        }
        if (have_resolved && s_ring_cache_gen == gen_start && s_tex2d_pool_gen == t2d_start) {
            uint8_t n = resolved_cnt[stage];
            for (uint8_t i = 0; i < n; i++) {
                apply_resolved_tex(stage, &resolved[stage][i]);
            }
        } else {
            for (uint32_t unit = 0; unit < 4u; unit++) {
                bind_texture_handle(stage, unit, s_st.tex_handles[stage][unit]);
            }
        }
    }
}

// Ultra-compact (< 2 KiB L1i) 90%+ same_sp fast path; cold shader switches tail-call bind_stage_ubos_full().
static __attribute__((noinline)) void bind_stage_ubos_and_textures(Gx2ShaderProg *sp,
                                                                   const ResolvedTex resolved[2][16],
                                                                   const uint8_t resolved_cnt[2]) {
    uint32_t gen_start = s_ring_cache_gen;
    uint32_t t2d_start = s_tex2d_pool_gen;
    bool have_resolved = (resolved != NULL);
    if (__builtin_expect(sp == s_st.last_bound_sp &&
                         s_st.last_bind_ring_gen == gen_start &&
                         s_st.last_bind_tex2d_gen == t2d_start &&
                         sp->has_pak_meta && !sp->is_fallback, 1)) {
        const ShaderPakEntry *pak = &sp->pak;
#if GX2_PROF
        s_prof.same_sp_hits++;
#endif
        uint32_t dm_u0 = s_st.dirty_ubo_mask[0];
        uint32_t dm_u1 = s_st.dirty_ubo_mask[1];
        if ((dm_u0 | dm_u1) != 0u) {
            uint32_t u0 = dm_u0 & sp->used_ubo_mask[0];
            uint32_t u1 = dm_u1 & sp->used_ubo_mask[1];
            if ((u0 | u1) != 0u) {
                uint32_t cur_f    = coh_cur_frame();
                uint32_t want_ent = COH_ENT_PACK(2u, cur_f);
                uint32_t umasks[2] = { u0, u1 };
                for (int stage = 0; stage < 2; stage++) {
                    uint32_t m = umasks[stage];
                    while (m) {
                        uint32_t ubo_idx = (uint32_t)__builtin_ctz(m);
                        m &= m - 1u;
                        uint8_t bind = sp->ubo_to_bind[stage][ubo_idx];
                        NvnBufRange br = s_st.ubos[stage][ubo_idx];
                        if (__builtin_expect((bind & SHADER_PAK_BIND_TEX_FLAG) == 0u &&
                                             br.address != 0ull && br.size != 0ull, 1)) {
                            uint32_t max_sz = ((uint32_t)bind < 16u) ? (uint32_t)sp->ubo_max_sz[stage][bind] : 0u;
                            bind_ubo_block_fast(stage, (uint32_t)bind, br, max_sz, cur_f, want_ent);
                        } else if (!br.address || !br.size) {
                            bind_zero_cbuf(stage, bind);
                        } else {
                            bind_buf_as_tex2d(stage, (uint32_t)(bind & 0x7Fu), br, 256u, 16u);
                        }
                    }
                }
            }
        }
        bool fs_tex_changed = ((s_st.dirty_tex_mask[1] & sp->used_tex_mask[1]) != 0u);
        if (__builtin_expect(s_ring_cache_gen == gen_start && s_tex2d_pool_gen == t2d_start, 1)) {
            if (__builtin_expect(have_resolved, 1)) {
                if (__builtin_expect((resolved_cnt[0] | resolved_cnt[1]) != 0u, 0)) {
                    for (int stage = 0; stage < 2; stage++) {
                        uint8_t n = resolved_cnt[stage];
                        for (uint8_t i = 0; i < n; i++) {
                            apply_resolved_tex_commit(stage, &resolved[stage][i]);
                        }
                    }
                }
            } else if (((s_st.dirty_tex_mask[0] & sp->used_tex_mask[0]) |
                        (s_st.dirty_tex_mask[1] & sp->used_tex_mask[1])) != 0u) {
                for (int stage = 0; stage < 2; stage++) {
                    uint32_t dmask = s_st.dirty_tex_mask[stage] & sp->used_tex_mask[stage];
                    if (!dmask) continue;
                    if (__builtin_expect(sp->tex_slot_unique[stage], 1)) {
                        const uint8_t *s2u = sp->tex_slot_to_unit[stage];
                        while (dmask) {
                            uint32_t sl = (uint32_t)__builtin_ctz(dmask);
                            dmask &= dmask - 1u;
                            uint8_t unit = s2u[sl];
                            if (unit < 16u) {
                                bind_texture_handle(stage, (uint32_t)unit, s_st.tex_handles[stage][sl]);
                            }
                        }
                    } else {
                        uint32_t tcnt = sp->tex_cnt[stage];
                        const uint8_t *slots = sp->tex_slot[stage];
                        const uint8_t *units = sp->tex_unit[stage];
                        for (uint32_t i = 0; i < tcnt; i++) {
                            uint8_t sl = slots[i];
                            if (sl < 32u && !((dmask >> sl) & 1u)) continue;
                            uint64_t h = (sl < 32u) ? s_st.tex_handles[stage][sl] : 0ull;
                            bind_texture_handle(stage, (uint32_t)units[i], h);
                        }
                    }
                }
            }
            // Bind RScale AFTER textures so any newly bound DRS-scaled RT updates rscale[tslot + 1]
            if (__builtin_expect(pak->fs_rscale_bind != SHADER_PAK_BIND_NONE &&
                                 ((g_any_rt_drs_active && fs_tex_changed) ||
                                  s_st.cur_rscale_x != s_st.last_rscale_x ||
                                  s_st.cur_rscale_y != s_st.last_rscale_y), 0)) {
                float *rsubo = get_rscale_ubo_for_prog(sp, s_st.cur_rscale_x, s_st.cur_rscale_y);
                if (rsubo) {
                    set_stage_ubo_dedup(1, (uint32_t)pak->fs_rscale_bind, 1280u, rsubo);
                }
                s_st.last_rscale_x = s_st.cur_rscale_x;
                s_st.last_rscale_y = s_st.cur_rscale_y;
            }
            s_st.dirty_ubo_mask[0] = 0u;
            s_st.dirty_ubo_mask[1] = 0u;
            s_st.dirty_tex_mask[0] = 0u;
            s_st.dirty_tex_mask[1] = 0u;
            return;
        }
        // Ring or tex2d pool wrapped mid-update: fall through to full bind on the fresh half!
        have_resolved = false;
        gen_start     = s_ring_cache_gen;
        t2d_start     = s_tex2d_pool_gen;
    }
    bind_stage_ubos_full(sp, resolved, resolved_cnt, have_resolved, gen_start, t2d_start);
}

// ================================================================== Selective BE-Swapped VBO & U32 IBO LRU caches
// The frame extends the 32-bit replay submit generation across its wrap.
// Coherent guest writes need validation once per submit, including mid-frame submits.
static inline uint64_t swapped_buffer_submit_stamp(void) {
    return (g_gx2.frame_count << 32) | (uint64_t)s_coh_sub_gen;
}

static void vbo_swap_fields(uint8_t *dst, const uint8_t *src, uint64_t vb_size, uint32_t alloc_sz,
                            const StreamSwapInfo *si, uint32_t stride, uint32_t nverts) {
    uint32_t nf = si->num_fields;
    // Fast path for ACNH's dedicated non-interleaved BFRES streams (_n0: 4B 8_IN_32, _u0: 4B 8_IN_16)
    if (nf == 1u && si->fields[0].off == 0u && stride == si->fields[0].nbytes && stride > 0u) {
        if (si->fields[0].swap == (uint8_t)GX2_ENDIAN_SWAP_8_IN_32 && (stride & 3u) == 0u) {
            uint32_t nwords = (uint32_t)(vb_size >> 2);
            uint32_t *dw = (uint32_t *)dst;
            const uint32_t *sw = (const uint32_t *)src;
            for (uint32_t i = 0; i < nwords; i++) dw[i] = __builtin_bswap32(sw[i]);
            uint64_t done = (uint64_t)nwords << 2;
            if (done < vb_size) memcpy(dst + done, src + done, (size_t)(vb_size - done));
            if ((uint64_t)alloc_sz > vb_size) memset(dst + vb_size, 0, (size_t)((uint64_t)alloc_sz - vb_size));
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, dst, alloc_sz);
            return;
        }
        if (si->fields[0].swap == (uint8_t)GX2_ENDIAN_SWAP_8_IN_16 && (stride & 1u) == 0u) {
            uint32_t nhalves = (uint32_t)(vb_size >> 1);
            uint16_t *dh = (uint16_t *)dst;
            const uint16_t *sh = (const uint16_t *)src;
            for (uint32_t i = 0; i < nhalves; i++) dh[i] = __builtin_bswap16(sh[i]);
            uint64_t done = (uint64_t)nhalves << 1;
            if (done < vb_size) memcpy(dst + done, src + done, (size_t)(vb_size - done));
            if ((uint64_t)alloc_sz > vb_size) memset(dst + vb_size, 0, (size_t)((uint64_t)alloc_sz - vb_size));
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, dst, alloc_sz);
            return;
        }
    }

    memcpy(dst, src, (size_t)vb_size);
    if ((uint64_t)alloc_sz > vb_size) {
        memset(dst + vb_size, 0, (size_t)((uint64_t)alloc_sz - vb_size));
    }
    for (uint32_t v = 0; v < nverts; v++) {
        uint64_t base = stride ? ((uint64_t)v * (uint64_t)stride) : 0ull;
        for (uint32_t fi = 0; fi < nf; fi++) {
            uint64_t v_off  = base + (uint64_t)si->fields[fi].off;
            uint32_t nbytes = si->fields[fi].nbytes;
            if (v_off + (uint64_t)nbytes > vb_size) continue;
            uint8_t *p = dst + v_off;
            if (si->fields[fi].swap == (uint8_t)GX2_ENDIAN_SWAP_8_IN_16) {
                for (uint32_t b = 0; b + 2u <= nbytes; b += 2u) {
                    uint16_t val;
                    memcpy(&val, p + b, 2);
                    val = __builtin_bswap16(val);
                    memcpy(p + b, &val, 2);
                }
            } else {
                for (uint32_t b = 0; b + 4u <= nbytes; b += 4u) {
                    uint32_t val;
                    memcpy(&val, p + b, 4);
                    val = __builtin_bswap32(val);
                    memcpy(p + b, &val, 4);
                }
            }
        }
    }
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, dst, alloc_sz);
}

static inline uint32_t vbo_cache_bucket(uint64_t addr, uint64_t size, uint32_t stride, uint64_t swap_sig) {
    uint32_t k = (uint32_t)addr ^ (uint32_t)(addr >> 32) ^
                 (uint32_t)size ^ (stride << 16) ^
                 (uint32_t)swap_sig ^ (uint32_t)(swap_sig >> 32);
    return ((k * 0x9e3779b1u) >> 20) & (VBO_CACHE_HT_BUCKETS - 1u);
}

static inline uint64_t stream_swap_sig_mix(uint64_t base_sig, uint32_t stride) {
    uint64_t sig = base_sig ^ ((uint64_t)(stride * 0x9e3779b1u) << 32) ^ (uint64_t)stride;
    return sig ? sig : 1ull;
}

static void vbo_cache_evict_slot(int idx) {
    SwappedVboEntry *e = &s_vbo_cache[idx];
    if (!e->used) return;
    int16_t *pp = &s_vbo_ht[e->bucket];
    while (*pp >= 0) {
        if (*pp == (int16_t)idx) {
            *pp = e->next;
            break;
        }
        pp = &s_vbo_cache[*pp].next;
    }
    if (e->buf) {
        for (int s = 0; s < 16; s++) {
            if (s_st.last_vbo[s].ptr == e->buf) {
                s_st.last_vbo[s].ptr = NULL;
                s_st.dirty_vbo_mask |= (1u << s);
            }
        }
        OSTime ts = g_gx2.initialized ? (GX2GetLastSubmittedTimeStamp() + 1) : 0;
        gx2_defer_free_mem2(e->buf, ts);
    }
    if (s_vbo_cache_bytes >= e->alloc_sz) s_vbo_cache_bytes -= e->alloc_sz;
    else                                  s_vbo_cache_bytes = 0u;
    e->used = false;
    e->buf  = NULL;
    e->next = -1;
}

static int vbo_cache_find_lru(void) {
    int best = -1;
    for (int i = 0; i < (int)VBO_CACHE_CAP; i++) {
        if (!s_vbo_cache[i].used) continue;
        if (best < 0 || (int32_t)(s_vbo_cache[i].lru_tick - s_vbo_cache[best].lru_tick) < 0) {
            best = i;
        }
    }
    return best;
}

static __attribute__((noinline)) const void *resolve_swapped_vbo(NvnBufRange vb, const StreamSwapInfo *si,
                                                                 uint32_t stride, uint64_t swap_sig, uint32_t *out_size) {
    // Fast path: probe 4096-bucket hash table BEFORE external gx2_guest_dirty_gen_at() (lwsync)
    // and expensive PPC32 (vb32 + stride - 1) / stride division!
    uint32_t b = 0u;
    int16_t found_slot = -1;
    if (__builtin_expect(vb.size <= VBO_CACHE_MAX_SINGLE, 1)) {
        b = vbo_cache_bucket(vb.address, vb.size, stride, swap_sig);
        int16_t cur = s_vbo_ht[b];
        while (cur >= 0) {
            SwappedVboEntry *e = &s_vbo_cache[cur];
            if (e->used &&
                e->addr == vb.address &&
                e->size == vb.size &&
                e->stride == stride &&
                e->swap_sig == swap_sig) {
                found_slot = cur;
#ifdef GX2_DIRTY_PAGES
                // Single-page relaxed dirty_gen fast path (0 external calls, 0 lwsync):
                // Both gx2_guest_mark_dirty() and gx2_guest_pool_changed() advance g_gx2_page_dirty_gen[p0],
                // so neither page contents (non-coherent) nor coherency can change without bumping it.
                if (__builtin_expect(e->buf != NULL && e->max_end >= si->max_end &&
                                     (!e->is_coh || e->checked_submit == swapped_buffer_submit_stamp()) &&
                                     vb.size > 0ull && vb.address >= GUEST_LO && vb.address < GUEST_HI &&
                                     vb.size <= (GUEST_HI - vb.address), 1)) {
                    uint32_t p0 = (uint32_t)((vb.address - GUEST_LO) >> 16);
                    uint32_t p1 = (uint32_t)(((vb.address + vb.size - 1ull) - GUEST_LO) >> 16);
                    if (__builtin_expect(p0 == p1 && p0 < GX2_DIRTY_PAGES, 1)) {
                        uint32_t pg_gen = __atomic_load_n(&g_gx2_page_dirty_gen[p0], __ATOMIC_RELAXED);
                        if (__builtin_expect(pg_gen != 0u && e->dirty_gen == pg_gen, 1)) {
                            s_last_swapped_vbo_dgen = pg_gen;
                            s_last_swapped_vbo_coh  = e->is_coh;
                            e->lru_tick = ++s_vbo_lru_clock;
                            s_vbo_hits++;
                            *out_size = e->alloc_sz;
                            return e->buf;
                        }
                    } else if (!e->is_coh && p1 < GX2_DIRTY_PAGES && (p1 - p0) < 16u) {
                        uint32_t max_g = 0u;
                        bool all_nz = true;
                        for (uint32_t p = p0; p <= p1; p++) {
                            uint32_t pg = __atomic_load_n(&g_gx2_page_dirty_gen[p], __ATOMIC_RELAXED);
                            if (__builtin_expect(pg == 0u, 0)) { all_nz = false; break; }
                            if (pg > max_g) max_g = pg;
                        }
                        if (__builtin_expect(all_nz && max_g == e->dirty_gen, 1)) {
                            s_last_swapped_vbo_dgen = max_g;
                            s_last_swapped_vbo_coh  = false;
                            e->lru_tick = ++s_vbo_lru_clock;
                            s_vbo_hits++;
                            *out_size = e->alloc_sz;
                            return e->buf;
                        }
                    }
                }
#endif
                break;
            }
            cur = e->next;
        }
    }

    bool coh = false;
    uint32_t dgen = gx2_guest_dirty_gen_at(vb.address, vb.size, &coh);
    s_last_swapped_vbo_dgen = dgen;
    s_last_swapped_vbo_coh  = coh;
    const uint8_t *src = (const uint8_t *)g_cptr(vb.address);

    if (found_slot >= 0) {
        SwappedVboEntry *e = &s_vbo_cache[found_slot];
        bool valid = (e->max_end >= si->max_end && e->buf != NULL && e->is_coh == coh);
        if (valid) {
            if (e->dirty_gen != dgen) {
                valid = false;
            } else if (coh && e->checked_submit != swapped_buffer_submit_stamp()) {
                uint64_t ch = ubo_quick_hash(src, vb.size);
                valid = (ch == e->coh_hash);
                if (valid) e->checked_submit = swapped_buffer_submit_stamp();
            }
        }
        if (valid) {
            e->lru_tick = ++s_vbo_lru_clock;
            s_vbo_hits++;
            *out_size = e->alloc_sz;
            return e->buf;
        }
        s_vbo_evicts++;
        vbo_cache_evict_slot(found_slot);
    }

    // Cache miss: now compute nverts & padded alloc_sz
    uint32_t vb32   = (vb.size > 0x7FFFFFFFull) ? 0x7FFFFFFFu : (uint32_t)vb.size;
    uint32_t nverts = stride ? ((vb32 + stride - 1u) / stride) : 1u;
    if (nverts == 0u) nverts = 1u;
    uint64_t last_end = stride
        ? ((uint64_t)(nverts - 1u) * (uint64_t)stride + (uint64_t)si->max_end)
        : (uint64_t)si->max_end;
    uint64_t needed = (vb.size > last_end) ? vb.size : last_end;
    uint32_t alloc_sz = (uint32_t)((needed + 63ull) & ~63ull);
    if (alloc_sz < 64u) alloc_sz = 64u;
    *out_size = alloc_sz;

    // Static AND coherent VBOs <= 8 MiB: 2048-slot MEM2 LRU cache
    if (alloc_sz <= VBO_CACHE_MAX_SINGLE) {
        if (vb.size > VBO_CACHE_MAX_SINGLE) {
            b = vbo_cache_bucket(vb.address, vb.size, stride, swap_sig);
        }
        s_vbo_misses++;

        while (s_vbo_cache_bytes + alloc_sz > VBO_CACHE_MAX_BYTES) {
            int lru = vbo_cache_find_lru();
            if (lru < 0) break;
            s_vbo_evicts++;
            vbo_cache_evict_slot(lru);
        }

        int slot = -1;
        for (int i = 0; i < (int)VBO_CACHE_CAP; i++) {
            if (!s_vbo_cache[i].used) { slot = i; break; }
        }
        if (slot < 0) {
            slot = vbo_cache_find_lru();
            if (slot >= 0) { s_vbo_evicts++; vbo_cache_evict_slot(slot); }
        }

        if (slot >= 0) {
            uint8_t *buf = (uint8_t *)wiiu_mem2_alloc(alloc_sz, GX2_VERTEX_BUFFER_ALIGNMENT);
            while (!buf) {
                int lru = vbo_cache_find_lru();
                if (lru < 0) break;
                s_vbo_evicts++;
                vbo_cache_evict_slot(lru);
                buf = (uint8_t *)wiiu_mem2_alloc(alloc_sz, GX2_VERTEX_BUFFER_ALIGNMENT);
            }
            if (buf) {
                vbo_swap_fields(buf, src, vb.size, alloc_sz, si, stride, nverts);
                SwappedVboEntry *e = &s_vbo_cache[slot];
                e->used          = true;
                e->is_coh        = coh;
                e->addr          = vb.address;
                e->size          = vb.size;
                e->stride        = stride;
                e->swap_sig      = swap_sig;
                e->dirty_gen     = dgen;
                e->coh_hash      = coh ? ubo_quick_hash(src, vb.size) : 0ull;
                e->checked_submit = swapped_buffer_submit_stamp();
                e->max_end       = si->max_end;
                e->alloc_sz      = alloc_sz;
                e->lru_tick      = ++s_vbo_lru_clock;
                e->bucket        = (uint16_t)b;
                e->next          = s_vbo_ht[b];
                e->buf           = buf;
                s_vbo_ht[b]      = (int16_t)slot;
                s_vbo_cache_bytes += alloc_sz;
                return buf;
            }
        }
    }

    // Coherent, > 4 MiB, or cache fallback: stage in ubo_ring (or temp MEM2 + deferred free)
    if (alloc_sz <= s_st.ubo_ring_half_cap) {
        uint8_t *dst = ubo_ring_alloc(alloc_sz, GX2_VERTEX_BUFFER_ALIGNMENT);
        if (dst) {
            vbo_swap_fields(dst, src, vb.size, alloc_sz, si, stride, nverts);
            return dst;
        }
    }
    uint8_t *tmp = (uint8_t *)wiiu_mem2_alloc(alloc_sz, GX2_VERTEX_BUFFER_ALIGNMENT);
    if (tmp) {
        vbo_swap_fields(tmp, src, vb.size, alloc_sz, si, stride, nverts);
        OSTime ts = g_gx2.initialized ? (GX2GetLastSubmittedTimeStamp() + 1) : 0;
        gx2_defer_free_mem2(tmp, ts);
        return tmp;
    }

    // Last-resort raw bind
    *out_size = (uint32_t)vb.size;
    gx2_flush_guest_buffer(vb.address, vb.size, GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER);
    return src;
}

static void ibo_cache_evict_slot(int idx) {
    SwappedIboEntry *e = &s_ibo_cache[idx];
    if (!e->used) return;
    if (e->buf) {
        OSTime ts = g_gx2.initialized ? (GX2GetLastSubmittedTimeStamp() + 1) : 0;
        gx2_defer_free_mem2(e->buf, ts);
    }
    if (s_ibo_cache_bytes >= e->alloc_sz) s_ibo_cache_bytes -= e->alloc_sz;
    else                                  s_ibo_cache_bytes = 0u;
    e->used = false;
    e->buf  = NULL;
}

static int ibo_cache_find_lru(void) {
    int best = -1;
    for (int i = 0; i < (int)IBO_CACHE_CAP; i++) {
        if (!s_ibo_cache[i].used) continue;
        if (best < 0 || (int32_t)(s_ibo_cache[i].lru_tick - s_ibo_cache[best].lru_tick) < 0) {
            best = i;
        }
    }
    return best;
}

static __attribute__((noinline)) uint32_t *resolve_swapped_u32_ibo(uint64_t idx_addr, uint32_t count) {
    uint64_t raw_bytes = (uint64_t)count * 4ull;
    uint32_t bytes     = (uint32_t)((raw_bytes + 31ull) & ~31ull);
    bool coh = false;
    uint32_t dgen = gx2_guest_dirty_gen_at(idx_addr, raw_bytes, &coh);
    const uint8_t *src = (const uint8_t *)g_cptr(idx_addr);

    if (bytes <= IBO_CACHE_MAX_BYTES) {
        for (int i = 0; i < (int)IBO_CACHE_CAP; i++) {
            SwappedIboEntry *e = &s_ibo_cache[i];
            if (e->used && e->addr == idx_addr && e->count == count) {
                bool valid = (e->buf != NULL && e->dirty_gen == dgen && e->is_coh == coh);
                if (valid && coh && e->checked_submit != swapped_buffer_submit_stamp()) {
                    uint64_t ch = ubo_quick_hash(src, raw_bytes);
                    valid = (ch == e->coh_hash);
                    if (valid) e->checked_submit = swapped_buffer_submit_stamp();
                }
                if (valid) {
                    e->lru_tick = ++s_ibo_lru_clock;
                    return e->buf;
                }
                ibo_cache_evict_slot(i);
                break;
            }
        }
        while (s_ibo_cache_bytes + bytes > IBO_CACHE_MAX_BYTES) {
            int lru = ibo_cache_find_lru();
            if (lru < 0) break;
            ibo_cache_evict_slot(lru);
        }
        int slot = -1;
        for (int i = 0; i < (int)IBO_CACHE_CAP; i++) {
            if (!s_ibo_cache[i].used) { slot = i; break; }
        }
        if (slot < 0) {
            slot = ibo_cache_find_lru();
            if (slot >= 0) ibo_cache_evict_slot(slot);
        }
        if (slot >= 0) {
            uint32_t *wbuf = (uint32_t *)wiiu_mem2_alloc(bytes, GX2_INDEX_BUFFER_ALIGNMENT);
            if (wbuf) {
                for (uint32_t i = 0; i < count; i++) {
                    wbuf[i] = le_ld32(src + (size_t)i * 4u);
                }
                if (bytes > (uint32_t)raw_bytes) {
                    memset((uint8_t *)wbuf + raw_bytes, 0, bytes - (uint32_t)raw_bytes);
                }
                GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, wbuf, bytes);
                SwappedIboEntry *e = &s_ibo_cache[slot];
                e->used          = true;
                e->addr          = idx_addr;
                e->count         = count;
                e->dirty_gen     = dgen;
                e->coh_hash      = coh ? ubo_quick_hash(src, raw_bytes) : 0ull;
                e->is_coh        = coh;
                e->checked_submit = swapped_buffer_submit_stamp();
                e->alloc_sz      = bytes;
                e->lru_tick      = ++s_ibo_lru_clock;
                e->buf           = wbuf;
                s_ibo_cache_bytes += bytes;
                return wbuf;
            }
        }
    }

    uint32_t *wbuf = NULL;
    bool temp_mem2 = false;
    if (bytes <= s_st.ubo_ring_half_cap) {
        wbuf = (uint32_t *)ubo_ring_alloc(bytes, GX2_INDEX_BUFFER_ALIGNMENT);
    }
    if (!wbuf) {
        wbuf = (uint32_t *)wiiu_mem2_alloc(bytes, GX2_INDEX_BUFFER_ALIGNMENT);
        temp_mem2 = (wbuf != NULL);
    }
    if (!wbuf) return NULL;
    for (uint32_t i = 0; i < count; i++) {
        wbuf[i] = le_ld32(src + (size_t)i * 4u);
    }
    if (bytes > (uint32_t)raw_bytes) {
        memset((uint8_t *)wbuf + raw_bytes, 0, bytes - (uint32_t)raw_bytes);
    }
    if (temp_mem2) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, wbuf, bytes);
        OSTime ts = g_gx2.initialized ? (GX2GetLastSubmittedTimeStamp() + 1) : 0;
        gx2_defer_free_mem2(wbuf, ts);
    } else {
        ubo_ring_mark_dirty((const uint8_t *)wbuf, bytes, GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER);
    }
    return wbuf;
}

static inline void flush_guest_attr_cached(uint64_t ga, uint64_t size) {
    if (__builtin_expect(size > 0ull && ga >= GUEST_LO && ga < GUEST_HI && size <= (GUEST_HI - ga), 1)) {
        uint32_t p0 = (uint32_t)((ga - GUEST_LO) >> 16);
        uint32_t p1 = (uint32_t)(((ga + size - 1ull) - GUEST_LO) >> 16);
        if (__builtin_expect(p0 == p1 && p0 < GX2_DIRTY_PAGES, 1)) {
            // B3: inline single-page non-coherent clean fast-path (zero external call, zero lwsync!)
            uint32_t pg_gen = __atomic_load_n(&g_gx2_page_dirty_gen[p0], __ATOMIC_RELAXED);
            if (__builtin_expect(pg_gen != 0u && g_gx2_noncoh_attr_clean_gen[p0] == pg_gen, 1)) {
                return;
            }
            uint32_t slot = (p0 ^ (p0 >> 7)) & 127u;
            CleanAttrSlot *ca = &s_st.clean_attr[slot];
            if (__builtin_expect(ca->gen == s_attr_cache_gen && ca->page == p0, 1)) {
                return;
            }
            gx2_flush_guest_buffer(ga, size, GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER);
            ca->page = p0;
            ca->gen  = s_attr_cache_gen;
            ca->dgen = 0u;
            ca->coh  = 0u;
            return;
        }
    }
    gx2_flush_guest_buffer(ga, size, GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER);
}

static inline void flush_guest_attr_cached_ex(uint64_t ga, uint64_t size,
                                              uint32_t *out_dgen, bool *out_coh) {
    if (__builtin_expect(size > 0ull && ga >= GUEST_LO && ga < GUEST_HI && size <= (GUEST_HI - ga), 1)) {
        uint32_t p0 = (uint32_t)((ga - GUEST_LO) >> 16);
        uint32_t p1 = (uint32_t)(((ga + size - 1ull) - GUEST_LO) >> 16);
        if (__builtin_expect(p0 == p1 && p0 < GX2_DIRTY_PAGES, 1)) {
            // B3: inline single-page non-coherent clean fast-path (zero external call, zero lwsync!)
            uint32_t pg_gen = __atomic_load_n(&g_gx2_page_dirty_gen[p0], __ATOMIC_RELAXED);
            if (__builtin_expect(pg_gen != 0u && g_gx2_noncoh_attr_clean_gen[p0] == pg_gen, 1)) {
                *out_dgen = pg_gen;
                *out_coh  = false;
                return;
            }
            uint32_t slot = (p0 ^ (p0 >> 7)) & 127u;
            CleanAttrSlot *ca = &s_st.clean_attr[slot];
            if (__builtin_expect(ca->gen == s_attr_cache_gen && ca->page == p0, 1)) {
                // coh encoding: 0=unknown, 1=non-coherent, 2=coherent (handles dgen==0 too!)
                if (__builtin_expect(ca->coh != 0u, 1)) {
                    *out_dgen = ca->dgen;
                    *out_coh  = (ca->coh == 2u);
                    return;
                }
                bool coh = false;
                uint32_t dgen = gx2_guest_dirty_gen_at(ga, size, &coh);
                ca->dgen = dgen;
                ca->coh  = coh ? 2u : 1u;
                *out_dgen = dgen;
                *out_coh  = coh;
                return;
            }
            gx2_flush_guest_buffer(ga, size, GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER);
            bool coh = false;
            uint32_t dgen = gx2_guest_dirty_gen_at(ga, size, &coh);
            ca->page = p0;
            ca->gen  = s_attr_cache_gen;
            ca->dgen = dgen;
            ca->coh  = coh ? 2u : 1u;
            *out_dgen = dgen;
            *out_coh  = coh;
            return;
        }
    }
    // Multi-page VBO (>64 KiB or straddling 64 KiB page): flush without per-page lwsync dirty_gen scan!
    // Marking out_coh=true only re-validates on the next submit boundary (set_attrib_buf_dedup still skips HW bind).
    gx2_flush_guest_buffer(ga, size, GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER);
    *out_dgen = 0u;
    *out_coh  = true;
}

static __attribute__((noinline)) void execute_draw_trace_cold(const CmdRec *r, const Gx2ShaderProg *sp, bool indexed) {
    uint32_t frame = (uint32_t)g_gx2.frame_count, draw = g_gx2.frame_draws;
    uint64_t shaders[2] = {sp->vs_hash, sp->fs_hash};
    acnh_render_trace_emit(7u, frame, draw, s_st.cur_sub_gen, 0u, r->x, sizeof r->x);
    acnh_render_trace_emit(8u, frame, draw, indexed, 0u, shaders, sizeof shaders);
    for (unsigned st = 0; st < 2u; st++) for (unsigned sl = 0; sl < 16u; sl++) {
        uint32_t slot = (st << 16) | sl;
        NvnBufRange br = s_st.ubos[st][sl];
        if ((sp->used_ubo_mask[st] & (1u << sl)) && br.address >= GUEST_LO && br.address < GUEST_HI && br.size) {
            uint32_t n = br.size > 4096u ? 4096u : (uint32_t)br.size;
            if (n <= GUEST_HI - br.address)
                acnh_render_trace_emit(9u, frame, draw, slot, (uint32_t)br.address, g_cptr(br.address), n);
        }
        if (s_st.last_ubo[st][sl].ptr && s_st.last_ubo[st][sl].size)
            acnh_render_trace_emit(10u, frame, draw, slot, (uint32_t)(uintptr_t)s_st.last_ubo[st][sl].ptr,
                s_st.last_ubo[st][sl].ptr, s_st.last_ubo[st][sl].size);
        if (s_st.last_tex2d[st][sl].src && s_st.last_tex2d[st][sl].size)
            acnh_render_trace_emit(13u, frame, draw, slot, (uint32_t)(uintptr_t)s_st.last_tex2d[st][sl].src,
                s_st.last_tex2d[st][sl].src, (uint32_t)s_st.last_tex2d[st][sl].size);
        const GX2Texture *tex = s_st.last_tex[st][sl];
        if (tex) {
            uint64_t handle = s_st.last_tex_slot[st][sl].handle;
            uint32_t sid = (uint32_t)((handle >> 20) & 0xfffu);
            const NvnSamplerDesc *sd = (s_st.smp_pool && (int)sid < s_st.smp_pool->count)
                ? &((const NvnSamplerDesc *)s_st.smp_pool->entries)[sid] : NULL;
            uint32_t desc[10] = {tex->surface.format, tex->surface.width, tex->surface.height,
                tex->surface.tileMode, tex->surface.pitch, tex->viewFirstMip, tex->viewNumMips,
                sd ? sd->min_filter : 0xffffffffu, sd ? sd->mag_filter : 0xffffffffu, sid};
            acnh_render_trace_emit(19u, frame, draw, slot, (uint32_t)(uintptr_t)tex->surface.image, desc, sizeof desc);
            uint32_t tid=(uint32_t)(handle & 0xfffffu);
            if (s_st.tex_pool && (int)tid < s_st.tex_pool->count && handle) {
                TexEntrySnap snap;
                snapshot_tex_entry(&((NvnTexEntry *)s_st.tex_pool->entries)[tid], &snap);
                if (snap.tex) {
                    const NvnTexture *nt=snap.tex;
                    uint32_t alias[10]={(uint32_t)(uintptr_t)nt,(uint32_t)(nt->addr>>32),(uint32_t)nt->addr,
                        nt->debug_id,nt->format,nt->width,nt->height,nt->flags,
                        snap.has_view ? snap.view.base_level : 0u,snap.has_view ? snap.view.min_layer : 0u};
                    acnh_render_trace_emit(26u,frame,draw,slot,(uint32_t)(uintptr_t)tex->surface.image,alias,sizeof alias);
                }
            }
        }
        if (st == 0u && tex && tex->surface.image && tex->surface.imageSize)
            acnh_render_trace_emit(14u, frame, draw, slot, (uint32_t)(uintptr_t)tex->surface.image,
                tex->surface.image, tex->surface.imageSize);
    }
    uint32_t rtmeta[8] = {(uint32_t)s_st.rt_count, s_st.bound_cb[0] ? s_st.bound_cb[0]->surface.width : 0u,
        s_st.bound_cb[0] ? s_st.bound_cb[0]->surface.height : 0u,
        s_st.bound_cb[0] ? (uint32_t)(uintptr_t)s_st.bound_cb[0]->surface.image : 0u,
        sp->used_ubo_mask[0], sp->used_ubo_mask[1], sp->pak.vs_gmem_bind, sp->pak.vs_ssbo_read};
    acnh_render_trace_emit(16u, frame, draw, 0u, 0u, rtmeta, sizeof rtmeta);
    for (unsigned ri=0;ri<(unsigned)s_st.rt_count && ri<8u;ri++) {
        const NvnTexture *nt=s_st.rt_color[ri];
        if (nt && s_st.bound_cb[ri]) {
            uint32_t alias[10]={(uint32_t)(uintptr_t)nt,(uint32_t)(nt->addr>>32),(uint32_t)nt->addr,
                nt->debug_id,nt->format,nt->width,nt->height,nt->flags,
                s_st.bound_cb[ri]->viewMip,s_st.bound_cb[ri]->viewFirstSlice};
            acnh_render_trace_emit(28u,frame,draw,ri,(uint32_t)(uintptr_t)s_st.bound_cb[ri]->surface.image,alias,sizeof alias);
        }
    }
    acnh_render_trace_emit(17u, frame, draw, 0u, 0u, s_st.vp, sizeof s_st.vp);
    for (unsigned sl = 0; sl < 16u; sl++) {
        NvnBufRange br = s_st.ssbos[0][sl];
        if ((sp->pak.vs_ssbo_read & (1u << sl)) && br.address >= GUEST_LO && br.address < GUEST_HI && br.size) {
            uint32_t n = br.size > 4096u ? 4096u : (uint32_t)br.size;
            if (n <= GUEST_HI - br.address)
                acnh_render_trace_emit(15u, frame, draw, sl, (uint32_t)br.address, g_cptr(br.address), n);
        }
        br = s_st.vbos[sl];
        if (br.address >= GUEST_LO && br.address < GUEST_HI && br.size) {
            uint32_t n = br.size > 4096u ? 4096u : (uint32_t)br.size;
            if (n <= GUEST_HI - br.address)
                acnh_render_trace_emit(11u, frame, draw, sl, (uint32_t)br.address, g_cptr(br.address), n);
        }
        if (s_st.last_vbo[sl].ptr && s_st.last_vbo[sl].size)
            acnh_render_trace_emit(12u, frame, draw, sl, (uint32_t)(uintptr_t)s_st.last_vbo[sl].ptr,
                s_st.last_vbo[sl].ptr, s_st.last_vbo[sl].size);
    }
}

static __attribute__((noinline)) void execute_draw_flush_uploads_cold(const Gx2ShaderProg *sp, uint8_t resolved_cnt[2]) {
    gx2_replay_end_active_pass();
    gx2_tex_flush_pending_uploads();
    gx2_replay_invalidate_state_cache();
    resolve_stage_textures(sp, false, s_resolved_tex, resolved_cnt);
}

static __attribute__((noinline)) void execute_draw_enter_pass_cold(void) {
    if (!s_st.pass_counted) {
        g_gx2.frame_passes++;
        s_st.pass_counted = true;
    }
    if (!s_st.pass_drs_applied) {
        apply_current_rt_drs();
        s_st.pass_drs_applied = true;
    }
    reassert_render_targets_and_viewport();
    s_st.targets_dirty   = false;
    g_gx2.in_render_pass = true;
}

static __attribute__((noinline)) void bind_fetch_shader_slow(const Gx2ShaderProg *sp) {
    const StreamSwapInfo *cached_swap = NULL;
    uint32_t cached_used = 0u;
    uint16_t cached_swap_mask = 0u;
    GX2FetchShader *fs = gx2_fetch_shader_get_ex(sp->vs_hash, s_st.attribs, s_st.nattrib,
                                                 s_st.streams, s_st.nstream,
                                                 &cached_swap, &cached_used, &cached_swap_mask);
    if (fs && fs != s_st.last_fs) {
        GX2SetFetchShader(fs);
        s_st.last_fs = fs;
    }
    uint32_t old_used = s_st.used_streams;
    s_st.cur_stream_swap       = cached_swap;
    s_st.cur_swap_streams_mask = cached_swap_mask;
    s_st.used_streams          = cached_used;
    s_st.eff_used_streams      = cached_used ? cached_used : 1u;
    uint32_t check_s = cached_used | old_used | (uint32_t)cached_swap_mask |
                       ((s_st.nstream >= 16) ? 0xFFFFu : ((1u << s_st.nstream) - 1u));
    while (check_s) {
        int s = __builtin_ctz(check_s);
        check_s &= check_s - 1u;
        uint32_t new_stride = (s < s_st.nstream) ? s_st.streams[s][0] : 0u;
        uint64_t new_sig    = 0ull;
        if (cached_swap && ((cached_swap_mask >> s) & 1u)) {
            new_sig = stream_swap_sig_mix(cached_swap[s].swap_sig, new_stride);
        }
        if (s_st.cur_stream_swap_sig[s] != new_sig ||
            s_st.cur_stream_stride[s]   != new_stride ||
            (((cached_used ^ old_used) >> s) & 1u)) {
            s_st.cur_stream_stride[s]   = new_stride;
            s_st.cur_stream_swap_sig[s] = new_sig;
            s_st.dirty_vbo_mask        |= (1u << s);
        }
    }
    if (s_st.last_fs && s_st.cur_stream_swap) {
        s_st.dirty_flags &= ~DIRTY_FETCH;
    }
}

static __attribute__((noinline)) bool execute_draw_state_slow(const Gx2ShaderProg *sp, uint32_t cur_origin,
                                                              bool same_sp_bind) {
#if GX2_PROF && GX2_PROF_SUBDRAW
    uint64_t _ts0 = prof_now();
#endif
    if (__builtin_expect(cur_origin != s_st.last_win_origin, 0)) {
        s_st.last_win_origin = cur_origin;
        s_st.dirty_flags    |= DIRTY_FF_POLY | DIRTY_VP_SCISSOR;
    }
    if ((s_st.dirty_flags & DIRTY_VP_SCISSOR) || !s_st.vp_cached || !s_st.scissor_cached) {
        if (!apply_viewport_scissor()) return false;
        s_st.dirty_flags &= ~DIRTY_VP_SCISSOR;
    }
#if GX2_PROF && GX2_PROF_SUBDRAW
    uint64_t _ts1 = prof_now();
    s_prof.vp_ns += _ts1 - _ts0;
#endif
    if ((s_st.dirty_flags & DIRTY_FETCH) || !s_st.last_fs || !s_st.cur_stream_swap) {
        bind_fetch_shader_slow(sp);
    }
    if (!same_sp_bind || (s_st.dirty_flags & DIRTY_SHADER_BIND)) {
        if (sp->vs != s_st.last_vs) {
            GX2SetVertexShader(sp->vs);
            s_st.last_vs = sp->vs;
        }
        // Always bind PS regardless of depth_only (Latte HW requires a valid PS paired with VS)
        if (sp->ps && sp->ps != s_st.last_ps) {
            GX2SetPixelShader(sp->ps);
            s_st.last_ps = sp->ps;
        }
        // Static SQ GPR partition 0x30/0xC8 (tier 0) set once at init; only switch if a rare VS exceeds 48 GPRs!
        int8_t gpr_tier = sp->gpr_tier;
        if (gpr_tier != s_st.last_gpr_tier) {
            if (gpr_tier == 0) gx2_set_default_shader_mode();
            else               gx2_set_high_vs_shader_mode();
            s_st.last_gpr_tier = gpr_tier;
        }
        uint32_t fs_omap = (sp->has_pak_meta && !sp->is_fallback) ? sp->pak.fs_omap_target : 0xFFFFFFFFu;
        if (fs_omap != s_st.cur_fs_omap_target) {
            s_st.cur_fs_omap_target = fs_omap;
            s_st.dirty_flags |= DIRTY_FF_CMASK;
        }
        s_st.dirty_flags &= ~DIRTY_SHADER_BIND;
    }
#if GX2_PROF && GX2_PROF_SUBDRAW
    uint64_t _ts2 = prof_now();
    s_prof.fetch_ns += _ts2 - _ts1;
#endif
    uint32_t ff_mask = s_st.dirty_flags & DIRTY_FF_ALL;
    if (ff_mask) {
        bind_fixed_function_state(ff_mask);
        s_st.dirty_flags &= ~DIRTY_FF_ALL;
#if GX2_PROF
        s_prof.ff_binds++;
#endif
    }
    if (s_st.dirty_flags & DIRTY_PRIM_RESTART) {
        uint32_t pr_idx = s_st.prim_restart_en ? s_st.prim_restart_idx : 0xFFFFFFFFu;
        if (!s_st.prim_restart_cached || s_st.last_prim_restart_idx != pr_idx) {
            GX2SetPrimitiveRestartIndex(pr_idx);
            s_st.last_prim_restart_idx = pr_idx;
            s_st.prim_restart_cached   = true;
        }
        s_st.dirty_flags &= ~DIRTY_PRIM_RESTART;
    }
#if GX2_PROF && GX2_PROF_SUBDRAW
    s_prof.ff_ns += prof_now() - _ts2;
#endif
    return true;
}

static __attribute__((noinline)) void bind_vertex_buffers_slow(void) {
    if (__builtin_expect(s_st.nattrib == 0, 0)) {
        if (s_st.dummy_vbo) {
            set_attrib_buf_dedup(0u, 256u, 0u, s_st.dummy_vbo);
            // Slot 0 now holds dummy_vbo -> must rebind stream 0 on the next nattrib > 0 draw!
            s_st.dirty_vbo_mask |= 1u;
        }
        return;
    }
    uint32_t check_mask = s_st.dirty_vbo_mask & s_st.eff_used_streams & 0xFFFFu;
    if (!check_mask) return;
    // Only clear dirty bits for streams we actually process; preserve dirty bits for currently unused streams!
    s_st.dirty_vbo_mask &= ~check_mask;
    uint16_t swap_mask = s_st.cur_swap_streams_mask;
    const StreamSwapInfo *cs = s_st.cur_stream_swap;
    while (check_mask) {
        int s = __builtin_ctz(check_mask);
        check_mask &= check_mask - 1u;
        NvnBufRange vb = s_st.vbos[s];
        if (__builtin_expect(vb.address != 0ull && vb.size != 0ull, 1)) {
            uint32_t stride   = s_st.cur_stream_stride[s];
            uint64_t swap_sig = s_st.cur_stream_swap_sig[s];
            // Ultra-fast per-slot guest VBO dedup BEFORE flush or swapped-VBO lookup!
            if (s_st.last_vbo[s].guest_addr == vb.address &&
                s_st.last_vbo[s].guest_size == vb.size &&
                s_st.last_vbo[s].stride     == stride &&
                s_st.last_vbo[s].swap_sig   == swap_sig &&
                s_st.last_vbo[s].ptr        != NULL) {
                continue;
            }
            bool vbo_coh = false;
            uint32_t vbo_dgen = 0u;
            if (__builtin_expect(((swap_mask >> s) & 1u) == 0u || !cs, 1)) {
                flush_guest_attr_cached_ex(vb.address, vb.size, &vbo_dgen, &vbo_coh);
                set_attrib_buf_dedup((uint32_t)s, (uint32_t)vb.size, stride, g_cptr(vb.address));
            } else {
                uint32_t bind_sz = 0u;
                const void *ptr  = resolve_swapped_vbo(vb, &cs[s], stride, swap_sig, &bind_sz);
                vbo_dgen = s_last_swapped_vbo_dgen;
                vbo_coh  = s_last_swapped_vbo_coh;
                set_attrib_buf_dedup((uint32_t)s, bind_sz, stride, ptr);
            }
            s_st.last_vbo[s].guest_addr = vb.address;
            s_st.last_vbo[s].guest_size = vb.size;
            s_st.last_vbo[s].swap_sig   = swap_sig;
            s_st.last_vbo[s].dirty_gen  = vbo_dgen;
            s_st.last_vbo[s].is_coh     = vbo_coh;
        } else if (s_st.dummy_vbo) {
            set_attrib_buf_dedup((uint32_t)s, 256u, 0u, s_st.dummy_vbo);
            s_st.last_vbo[s].guest_addr = 0ull;
        }
    }
}

static __attribute__((noinline)) void execute_draw_mark_rt_dirty_cold(void) {
    if (!s_st.pass_cb_marked_dirty) {
        s_st.pass_cb_marked_dirty = true;
        for (int i = 0; i < s_st.rt_count && i < 8; i++) {
            if (s_st.bound_cb[i] && s_st.rt_color[i] && s_st.rt_color[i]->backend) {
                Gx2TexBackend *cb_be = (Gx2TexBackend *)s_st.rt_color[i]->backend;
                cb_be->cb_inval_dirty = true;
                if (s_st.bound_cb[i]->viewMip > 0u) cb_be->cb_inval_mip_dirty = true;
            }
        }
    }
    if (!s_st.pass_db_marked_dirty && s_st.bound_db && s_st.rt_depth && s_st.rt_depth->backend) {
        bool writes_depth   = (s_st.ds_state[0] && s_st.ds_state[1]);
        bool writes_stencil = (s_st.ds_state[3] && nvn_format_has_stencil(s_st.rt_depth->format));
        if (writes_depth || writes_stencil) {
            Gx2TexBackend *db_be = (Gx2TexBackend *)s_st.rt_depth->backend;
            if (writes_depth && db_be->db.hiZPtr) db_be->db_needs_expand = true;
            db_be->db_inval_dirty = true;
            if (writes_depth || !db_be->db.hiZPtr) {
                s_st.pass_db_marked_dirty = true;
            }
        }
    }
    if (s_st.pass_cb_marked_dirty && (s_st.pass_db_marked_dirty || !s_st.bound_db)) {
        s_st.pass_rt_dirty_done = true;
    }
}

static __attribute__((noinline)) void execute_draw_u8_cold(GX2PrimitiveMode prim, uint32_t count, uint64_t idx_addr,
                                                           uint32_t base_vtx, uint32_t inst_count, uint32_t base_inst) {
    // NVN_INDEX_TYPE_UNSIGNED_BYTE: widen 8-bit indices to 16-bit host-BE in ring buffer
    uint32_t bytes = (count * 2u + 31u) & ~31u;
    uint16_t *wbuf = (uint16_t *)ubo_ring_alloc(bytes, GX2_INDEX_BUFFER_ALIGNMENT);
    if (!wbuf) return;
    const uint8_t *src = (const uint8_t *)g_cptr(idx_addr);
    for (uint32_t i = 0; i < count; i++) {
        wbuf[i] = (s_st.prim_restart_en && src[i] == (uint8_t)s_st.prim_restart_idx)
                ? 0xFFFFu : (uint16_t)src[i];
    }
    if (s_st.prim_restart_en && (!s_st.prim_restart_cached || s_st.last_prim_restart_idx != 0xFFFFu)) {
        GX2SetPrimitiveRestartIndex(0xFFFFu);
        s_st.last_prim_restart_idx = 0xFFFFu;
        s_st.prim_restart_cached   = true;
        s_st.dirty_flags          |= DIRTY_PRIM_RESTART;
    }
    ubo_ring_mark_dirty((const uint8_t *)wbuf, bytes, GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER);
    ubo_ring_flush_dirty_fast();
    tex2d_pools_flush_dirty();
    GX2DrawIndexedEx2(prim, count, GX2_INDEX_TYPE_U16, wbuf, base_vtx, inst_count, base_inst);
}

static __attribute__((noinline)) void execute_draw_u32_cold(GX2PrimitiveMode prim, uint32_t count, uint64_t idx_addr,
                                                            uint32_t base_vtx, uint32_t inst_count, uint32_t base_inst) {
    uint64_t idx_bytes = (uint64_t)count * 4ull;
    const void *idx_ptr = (idx_addr >= GUEST_LO && idx_addr < GUEST_HI &&
                           idx_bytes <= (GUEST_HI - idx_addr))
                        ? g_cptr(idx_addr) : NULL;
    if (g_gx2_is_real_wiiu && idx_ptr && (((uintptr_t)idx_ptr & 3u) == 0u)) {
        // Real Wii U Latte HW: zero-copy 32-bit little-endian index fetch via GX2_INDEX_TYPE_U32_LE!
        if (s_st.last_ibo_addr != idx_addr ||
            s_st.last_ibo_bytes < idx_bytes ||
            s_st.last_ibo_sub != s_st.cur_sub_gen) {
            flush_guest_attr_cached(idx_addr, idx_bytes);
            s_st.last_ibo_addr  = idx_addr;
            s_st.last_ibo_bytes = idx_bytes;
            s_st.last_ibo_sub   = s_st.cur_sub_gen;
        }
        ubo_ring_flush_dirty_fast();
        tex2d_pools_flush_dirty();
        GX2DrawIndexedEx2(prim, count, GX2_INDEX_TYPE_U32_LE, idx_ptr, base_vtx, inst_count, base_inst);
    } else {
        // Cemu 2.6 (or unaligned fallback): byte-swap 32-bit LE indices to host-BE GX2_INDEX_TYPE_U32
        // using the 64-slot 4 MiB static LRU cache (or ubo_ring for coherent buffers).
        uint32_t *wbuf = resolve_swapped_u32_ibo(idx_addr, count);
        if (!wbuf) return;
        ubo_ring_flush_dirty_fast();
        tex2d_pools_flush_dirty();
        GX2DrawIndexedEx2(prim, count, GX2_INDEX_TYPE_U32, wbuf, base_vtx, inst_count, base_inst);
    }
}

static __attribute__((noinline)) void execute_draw(const CmdRec *r, bool indexed) {
    if (__builtin_expect(!g_gx2.initialized || !s_st.render_enable || !s_st.program, 0)) return;
    if (__builtin_expect(s_st.pass_throttled, 0)) {
#if GX2_PROF
        s_prof.throttled_draws++;
#endif
        return;
    }

    // Guard against drawing with no bound color or depth render target (cached in CMD_SET_RENDER_TARGETS)
    if (__builtin_expect(!s_st.has_any_rt, 0)) return;

    upd_ubo_flush_dirty();

#if GX2_PROF
#if GX2_PROF_SUBDRAW
    uint64_t _td0 = prof_now();
#endif
    s_prof.draws++;
#endif
    bool depth_only = (s_st.rt_count == 0) || !(s_st.bound_stages & 2u);
#if GX2_PROF
    if (depth_only) s_prof.depth_only_draws++;
#endif
    uint32_t cur_origin = g_nvn_window_origin;
    uint32_t cur_dmode  = g_nvn_depth_mode;
    Gx2ShaderProg *sp;
    if (__builtin_expect(s_st.last_resolved_prog == s_st.program &&
                         s_st.last_resolved_depth_only == depth_only &&
                         s_st.last_resolved_origin == cur_origin &&
                         s_st.last_resolved_dmode == cur_dmode &&
                         s_st.last_resolved_sp != NULL, 1)) {
        sp = s_st.last_resolved_sp;
    } else {
        sp = gx2_shader_resolve(s_st.program, depth_only);
        s_st.last_resolved_prog       = s_st.program;
        s_st.last_resolved_depth_only = depth_only;
        s_st.last_resolved_origin     = cur_origin;
        s_st.last_resolved_dmode      = cur_dmode;
        s_st.last_resolved_sp         = sp;
    }
    if (__builtin_expect(!sp || !sp->vs, 0)) return;
    g_gx2.last_vs_hash = sp->vs_hash;
    g_gx2.last_fs_hash = sp->fs_hash;
#if GX2_PROF && GX2_PROF_SUBDRAW
    uint64_t _td1 = prof_now();
    s_prof.shader_ns += _td1 - _td0;
#endif

    // Single-pass texture resolve into static s_resolved_tex:
    // fast-skipped when same_sp_tex && (no dirty textures OR ALL dirty bits pass inline tex_handle_dedup_fast)!
    uint8_t resolved_cnt[2];
    bool same_sp_bind = (sp == s_st.last_bound_sp);
    bool same_sp_tex  = (same_sp_bind && s_st.last_bind_ring_gen == s_ring_cache_gen);
    bool tex_resolved_skip = false;
    if (__builtin_expect(same_sp_tex, 1)) {
        uint32_t raw_d0 = s_st.dirty_tex_mask[0];
        uint32_t raw_d1 = s_st.dirty_tex_mask[1];
        if (__builtin_expect((raw_d0 | raw_d1) == 0u, 1)) {
            tex_resolved_skip = true;
        } else if (__builtin_expect(sp->has_pak_meta && !sp->is_fallback, 1)) {
            uint32_t d0 = raw_d0 & sp->used_tex_mask[0];
            uint32_t d1 = raw_d1 & sp->used_tex_mask[1];
            if (__builtin_expect((d0 | d1) == 0u, 1)) {
                tex_resolved_skip = true;
            } else {
                uint32_t cur_sub = s_st.cur_sub_gen;
                uint32_t miss0 = d0;
                if (__builtin_expect(d0 != 0u && sp->tex_slot_unique[0], 0)) {
                    const uint8_t *s2u0 = sp->tex_slot_to_unit[0];
                    uint32_t m = d0;
                    while (m) {
                        uint32_t sl = (uint32_t)__builtin_ctz(m);
                        m &= m - 1u;
                        uint8_t unit = s2u0[sl];
                        if (unit < 16u &&
                            tex_handle_dedup_fast(0, (uint32_t)unit, s_st.tex_handles[0][sl], cur_sub)) {
                            miss0 &= ~(1u << sl);
                        }
                    }
                    if (miss0 != d0) s_st.dirty_tex_mask[0] = (raw_d0 & ~d0) | miss0;
                }
                uint32_t miss1 = d1;
                if (__builtin_expect(d1 != 0u && sp->tex_slot_unique[1], 1)) {
                    const uint8_t *s2u1 = sp->tex_slot_to_unit[1];
                    uint32_t m = d1;
                    while (m) {
                        uint32_t sl = (uint32_t)__builtin_ctz(m);
                        m &= m - 1u;
                        uint8_t unit = s2u1[sl];
                        if (unit < 16u &&
                            tex_handle_dedup_fast(1, (uint32_t)unit, s_st.tex_handles[1][sl], cur_sub)) {
                            miss1 &= ~(1u << sl);
                        }
                    }
                    if (miss1 != d1) s_st.dirty_tex_mask[1] = (raw_d1 & ~d1) | miss1;
                }
                if ((miss0 | miss1) == 0u) {
                    tex_resolved_skip = true;
                }
            }
        } else if (((raw_d0 | raw_d1) & 0xFu) == 0u) {
            tex_resolved_skip = true;
        }
    }
    if (__builtin_expect(tex_resolved_skip, 1)) {
        resolved_cnt[0] = 0u;
        resolved_cnt[1] = 0u;
    } else {
        resolve_stage_textures(sp, same_sp_tex, s_resolved_tex, resolved_cnt);
        if (__builtin_expect(g_gx2_pending_uploads != 0u, 0)) {
            execute_draw_flush_uploads_cold(sp, resolved_cnt);
            same_sp_bind = false;
        }
    }
    if (__builtin_expect(!g_gx2.in_render_pass || s_st.targets_dirty || g_gx2.ctx_dirty, 0)) {
        execute_draw_enter_pass_cold();
    }
#if GX2_PROF && GX2_PROF_SUBDRAW
    uint64_t _td2 = prof_now();
    s_prof.pretouch_ns += _td2 - _td1;
#endif

    // Single predicted-not-taken branch skips ALL of vp, scissor, fetch, vs/ps/gpr, fs_omap, ff, and prim_restart!
    if (__builtin_expect((s_st.dirty_flags != 0u) | (cur_origin != s_st.last_win_origin) | !same_sp_bind, 0)) {
        if (!execute_draw_state_slow(sp, cur_origin, same_sp_bind)) return;
    }
#if GX2_PROF && GX2_PROF_SUBDRAW
    uint64_t _td5 = prof_now();
#endif
    bind_stage_ubos_and_textures(sp, s_resolved_tex, resolved_cnt);
#if GX2_PROF && GX2_PROF_SUBDRAW
    uint64_t _td6 = prof_now();
    s_prof.ubo_tex_ns += _td6 - _td5;
#endif

    // Single predicted-not-taken branch skips VBO binding completely when active streams are clean!
    if (__builtin_expect((s_st.dirty_vbo_mask & s_st.eff_used_streams) != 0u || s_st.nattrib == 0, 0)) {
        bind_vertex_buffers_slow();
    }
#if GX2_PROF && GX2_PROF_SUBDRAW
    uint64_t _td7 = prof_now();
    s_prof.vbo_ns += _td7 - _td6;
#endif

    GX2PrimitiveMode prim = map_primitive((uint32_t)r->x[0]);
    g_gx2.frame_draws++;
    if (__builtin_expect(acnh_render_trace_active(), 0)) {
        execute_draw_trace_cold(r, sp, indexed);
    }
    s_st.pass_drew_any = true;
    if (__builtin_expect(!s_st.pass_rt_dirty_done, 0)) {
        execute_draw_mark_rt_dirty_cold();
    }
    if (__builtin_expect(s_st.pass_is_win_rt, 0)) {
        g_gx2.frame_win_draws++;
    }
    if (__builtin_expect(indexed, 1)) {
        // DrawElements(mode=x0, type=x1, count=x2, indexAddr=x3, baseVtx=x4, baseInst=x5, instCount=x6)
        uint32_t idx_nvn    = (uint32_t)r->x[1];
        uint32_t count      = (uint32_t)r->x[2];
        uint64_t idx_addr   = r->x[3];
        uint32_t base_vtx   = (uint32_t)r->x[4];
        uint32_t base_inst  = (uint32_t)r->x[5];
        uint32_t inst_count = r->x[6] ? (uint32_t)r->x[6] : 1u;
        if (__builtin_expect(count == 0u || !idx_addr, 0)) return;

        if (__builtin_expect(idx_nvn == 1u, 1)) {
            // 95%+ hot path: zero-copy 16-bit LE index fetch via hardware GX2_INDEX_TYPE_U16_LE!
            uint64_t idx_bytes = (uint64_t)count * 2ull;
            if (s_st.last_ibo_addr != idx_addr ||
                s_st.last_ibo_bytes < idx_bytes ||
                s_st.last_ibo_sub != s_st.cur_sub_gen) {
                flush_guest_attr_cached(idx_addr, idx_bytes);
                s_st.last_ibo_addr  = idx_addr;
                s_st.last_ibo_bytes = idx_bytes;
                s_st.last_ibo_sub   = s_st.cur_sub_gen;
            }
            ubo_ring_flush_dirty_fast();
            tex2d_pools_flush_dirty();
            GX2DrawIndexedEx2(prim, count, GX2_INDEX_TYPE_U16_LE, g_cptr(idx_addr), base_vtx, inst_count, base_inst);
        } else if (idx_nvn == 2u) {
            execute_draw_u32_cold(prim, count, idx_addr, base_vtx, inst_count, base_inst);
        } else {
            execute_draw_u8_cold(prim, count, idx_addr, base_vtx, inst_count, base_inst);
        }
    } else {
        // DrawArrays(mode=x0, first=x1, count=x2, baseInst=x3, instCount=x4)
        uint32_t first      = (uint32_t)r->x[1];
        uint32_t count      = (uint32_t)r->x[2];
        uint32_t base_inst  = (uint32_t)r->x[3];
        uint32_t inst_count = r->x[4] ? (uint32_t)r->x[4] : 1u;
        if (count > 0u) {
            ubo_ring_flush_dirty_fast();
            tex2d_pools_flush_dirty();
            GX2DrawEx2(prim, count, first, inst_count, base_inst);
        }
    }
    // Diagnostic only: ensure no input/RT from this draw remains in flight
    // before replay can bind or modify resources for the next draw.
    diag_wait_after_draw();
#if GX2_PROF
    uint64_t _dt_pass = 0ull;
#if GX2_PROF_SUBDRAW
    uint64_t _td8 = prof_now();
    s_prof.gx2_draw_ns   += _td8 - _td7;
    s_prof.draw_total_ns += _td8 - _td0;
    _dt_pass = _td8 - _td0;
#endif
    uint32_t pw = 0u, ph = 0u, pfmt = 0u;
    if (s_st.rt_count > 0 && s_st.bound_cb[0]) {
        pw = s_st.bound_cb[0]->surface.width  >> s_st.bound_cb[0]->viewMip;
        ph = s_st.bound_cb[0]->surface.height >> s_st.bound_cb[0]->viewMip;
        pfmt = s_st.rt_color[0] ? s_st.rt_color[0]->format : 0u;
    } else if (s_st.bound_db) {
        pw = s_st.bound_db->surface.width  >> s_st.bound_db->viewMip;
        ph = s_st.bound_db->surface.height >> s_st.bound_db->viewMip;
        pfmt = s_st.rt_depth ? s_st.rt_depth->format : 0u;
    }
    prof_record_pass((uint32_t)s_st.rt_count, pw, ph, pfmt, depth_only ? 1u : 0u, _dt_pass);
#endif
}

// ================================================================== Inline alignment-safe state compare helpers
static inline bool eq4_u32(const void *a, const void *b) {
    return *(const acnh_u32u *)a == *(const acnh_u32u *)b;
}
static inline bool eq8_u32(const void *a, const void *b) {
    const acnh_u32u *pa = (const acnh_u32u *)a;
    const acnh_u32u *pb = (const acnh_u32u *)b;
    return ((pa[0] ^ pb[0]) | (pa[1] ^ pb[1])) == 0u;
}
static inline bool eq16_u32(const void *a, const void *b) {
    const acnh_u32u *pa = (const acnh_u32u *)a;
    const acnh_u32u *pb = (const acnh_u32u *)b;
    return ((pa[0] ^ pb[0]) | (pa[1] ^ pb[1]) | (pa[2] ^ pb[2]) | (pa[3] ^ pb[3])) == 0u;
}
static inline bool eq_u32n(const void *a, const void *b, uint32_t nwords) {
    const acnh_u32u *pa = (const acnh_u32u *)a;
    const acnh_u32u *pb = (const acnh_u32u *)b;
    for (uint32_t i = 0u; i < nwords; i++) {
        if (pa[i] != pb[i]) return false;
    }
    return true;
}

// ================================================================== Outlined cold replay_list handlers
static __attribute__((noinline)) void handle_bind_vertex_stream(const CmdRec *r) {
    int n = (int)r->x[0];
    if (n < 0)  n = 0;
    if (n > 16) n = 16;
    if (n == s_st.nstream && (n == 0 || eq_u32n(s_st.streams, r->extra, (uint32_t)n * 2u))) {
        return;
    }
    int old_n = s_st.nstream;
    int max_n = (n > old_n) ? n : old_n;
    const uint32_t (*ns)[2] = (const uint32_t (*)[2])r->extra;
    bool div_changed = false;
    uint32_t stride_changed_mask = 0u;
    for (int s = 0; s < max_n; s++) {
        uint32_t new_stride = (s < n)     ? ns[s][0] : 0u;
        uint32_t new_div    = (s < n)     ? ns[s][1] : 0u;
        uint32_t old_stride = (s < old_n) ? s_st.streams[s][0] : 0u;
        uint32_t old_div    = (s < old_n) ? s_st.streams[s][1] : 0u;
        if (new_div != old_div) div_changed = true;
        if (new_stride != old_stride || s >= old_n || s >= n) {
            stride_changed_mask |= (1u << s);
        }
    }
    s_st.nstream = n;
    if (n > 0) memcpy(s_st.streams, r->extra, (size_t)n * 8u);
    if (div_changed) {
        s_st.dirty_flags |= DIRTY_FETCH;
    } else if (stride_changed_mask) {
        // Only strides changed (divisors unchanged): update stride + swap_sig without DIRTY_FETCH!
        const StreamSwapInfo *cs = s_st.cur_stream_swap;
        uint16_t swap_mask = s_st.cur_swap_streams_mask;
        uint32_t m = stride_changed_mask;
        while (m) {
            int s = __builtin_ctz(m);
            m &= m - 1u;
            uint32_t new_stride = (s < n) ? s_st.streams[s][0] : 0u;
            uint64_t new_sig    = 0ull;
            if (cs && ((swap_mask >> s) & 1u)) {
                new_sig = stream_swap_sig_mix(cs[s].swap_sig, new_stride);
            }
            if (s_st.cur_stream_stride[s] != new_stride ||
                s_st.cur_stream_swap_sig[s] != new_sig) {
                s_st.cur_stream_stride[s]   = new_stride;
                s_st.cur_stream_swap_sig[s] = new_sig;
                s_st.dirty_vbo_mask        |= (1u << s);
            }
        }
    }
}

static __attribute__((noinline)) void handle_set_render_targets(const CmdRec *r, const uint8_t *p) {
#if GX2_PROF
    uint64_t _tr0 = prof_now();
#endif
    // End previous pass and flush all queued texture uploads BEFORE binding new targets!
    gx2_replay_end_active_pass();
    if (__builtin_expect(g_gx2_pending_uploads != 0u, 0)) {
        upd_ubo_flush_dirty();
        gx2_tex_flush_pending_uploads();
        gx2_replay_invalidate_state_cache();
    }

    const NvnRtRec *rt = (const NvnRtRec *)r->extra;
    int n = (int)r->x[0];
    if (n < 0) n = 0;
    if (n > 8) n = 8;
    const uint8_t *next_p = (r->size >= sizeof(CmdRec)) ? (p + r->size) : NULL;
    s_st.pass_throttled = pass_throttle_evaluate(rt, n, next_p);
    float rt_drs = (!s_st.pass_throttled && rt_is_drs_3d_scene(rt, n, next_p))
                 ? g_gx2.frame_drs_scale : 1.0f;
    s_st.cur_rt_drs_x         = rt_drs;
    s_st.cur_rt_drs_y         = rt_drs;
    s_st.pass_drew_any        = false;
    s_st.pass_cb_marked_dirty = false;
    s_st.pass_db_marked_dirty = false;
    s_st.pass_rt_dirty_done   = false;
    s_st.pass_is_win_rt       = false;
    s_st.pass_counted         = false;
    s_st.pass_drs_applied     = false;
    s_st.targets_dirty        = false;
    int prev_rt_count = s_st.rt_count;
    s_st.rt_count = n;
    bool any_rt = false;
    for (int i = 0; i < n; i++) {
        s_st.rt_color[i]     = rt->tex[i];
        s_st.rt_has_cview[i] = rt->has_view[i];
        if (rt->has_view[i]) s_st.rt_cview[i] = rt->views[i];
        GX2ColorBuffer *cb = (!s_st.pass_throttled && rt->tex[i])
            ? gx2_tex_ensure_color_target(rt->tex[i], rt->has_view[i] ? &rt->views[i] : NULL)
            : NULL;
        if (cb) {
            s_st.bound_cb_val[i] = *cb;
            s_st.bound_cb[i]     = &s_st.bound_cb_val[i];
            any_rt = true;
        } else {
            s_st.bound_cb[i] = NULL;
        }
    }
    for (int i = n; i < prev_rt_count && i < 8; i++) {
        s_st.rt_color[i]     = NULL;
        s_st.rt_has_cview[i] = 0;
        s_st.bound_cb[i]     = NULL;
    }
    s_st.rt_depth     = rt->depth;
    s_st.rt_has_dview = rt->has_dview;
    if (rt->has_dview) s_st.rt_dview = rt->dview;
    GX2DepthBuffer *db = (!s_st.pass_throttled && rt->depth)
        ? gx2_tex_ensure_depth_target(rt->depth, rt->has_dview ? &rt->dview : NULL)
        : NULL;
    if (db) {
        s_st.bound_db_val = *db;
        s_st.bound_db     = &s_st.bound_db_val;
        any_rt = true;
    } else {
        s_st.bound_db = NULL;
    }
    s_st.has_any_rt           = any_rt;
    s_st.pass_db_marked_dirty = (s_st.bound_db == NULL);
    s_st.pass_is_win_rt       = (s_st.rt_color[0] && (s_st.rt_color[0]->flags & NVN_TEX_HOST_WINDOW) != 0u);
    if (!s_st.pass_throttled && any_rt) {
        s_st.targets_dirty = true;
        uint8_t new_rt_mask = 0u;
        GX2ColorBuffer *first_cb = NULL;
        for (int i = 0; i < n && i < 8; i++) {
            if (s_st.bound_cb[i]) {
                new_rt_mask |= (uint8_t)(1u << i);
                if (!first_cb) first_cb = s_st.bound_cb[i];
            }
        }
        bool new_has_depth   = (s_st.bound_db != NULL);
        bool new_has_stencil = (new_has_depth && s_st.rt_depth && nvn_format_has_stencil(s_st.rt_depth->format));
        uint32_t new_rt_w = GX2_TV_WIDTH, new_rt_h = GX2_TV_HEIGHT;
        if (first_cb) {
            new_rt_w = first_cb->surface.width  >> first_cb->viewMip;
            new_rt_h = first_cb->surface.height >> first_cb->viewMip;
        } else if (s_st.bound_db) {
            new_rt_w = s_st.bound_db->surface.width  >> s_st.bound_db->viewMip;
            new_rt_h = s_st.bound_db->surface.height >> s_st.bound_db->viewMip;
        }
        if (!new_rt_w) new_rt_w = 1u;
        if (!new_rt_h) new_rt_h = 1u;

        if (new_rt_mask != s_st.last_active_rt_mask) {
            s_st.dirty_flags     |= DIRTY_FF_CMASK | DIRTY_FF_BLEND;
            s_st.dirty_blend_mask = 0xFFu;
        }
        if (new_has_depth != s_st.last_has_depth || new_has_stencil != s_st.last_has_stencil) {
            s_st.dirty_flags |= DIRTY_FF_DS;
        }
        if (new_rt_w != s_st.last_rt_w || new_rt_h != s_st.last_rt_h ||
            rt_drs != s_st.last_rt_drs_x || rt_drs != s_st.last_rt_drs_y) {
            s_st.dirty_flags |= DIRTY_VP_SCISSOR;
        }
        s_st.last_active_rt_mask = new_rt_mask;
        s_st.last_has_depth      = new_has_depth;
        s_st.last_has_stencil    = new_has_stencil;
        s_st.last_rt_w           = new_rt_w;
        s_st.last_rt_h           = new_rt_h;
        s_st.last_rt_drs_x       = rt_drs;
        s_st.last_rt_drs_y       = rt_drs;
    }
#if GX2_PROF
    s_prof.rt_ns += prof_now() - _tr0;
#endif
}

static __attribute__((noinline)) void handle_clear_color(const CmdRec *r) {
    if (acnh_render_trace_active()) {
        acnh_render_trace_emit(27u,(uint32_t)g_gx2.frame_count,g_gx2.frame_draws,(uint32_t)r->x[0],0u,r->x,sizeof r->x);
    }
#if GX2_PROF
    uint64_t _tcl0 = prof_now();
    s_prof.clear_cnt++;
#endif
    if (!s_st.render_enable || s_st.pass_throttled) return;
    int idx = (int)r->x[0];
    uint32_t cmask = (uint32_t)r->x[2] & 0xFu;
    if (cmask == 0u) return;
    if (idx >= 0 && idx < s_st.rt_count && s_st.bound_cb[idx]) {
        float col[4];
        if (r->x[5] == 0) {
            memcpy(col, r->extra, 16);
        } else if (r->x[5] == 1) {
            const int32_t *iv = (const int32_t *)r->extra;
            for (int k = 0; k < 4; k++) col[k] = (float)iv[k];
        } else {
            const uint32_t *uv = (const uint32_t *)r->extra;
            for (int k = 0; k < 4; k++) col[k] = (float)uv[k];
        }
        GX2ClearColor(s_st.bound_cb[idx], col[0], col[1], col[2], col[3]);
        if (s_st.rt_color[idx] && s_st.rt_color[idx]->backend) {
            Gx2TexBackend *cb_be = (Gx2TexBackend *)s_st.rt_color[idx]->backend;
            cb_be->cb_inval_dirty = true;
            if (s_st.bound_cb[idx]->viewMip > 0u) cb_be->cb_inval_mip_dirty = true;
            cb_be->drs_x = s_st.cur_rt_drs_x;
            cb_be->drs_y = s_st.cur_rt_drs_y;
        }
        if (s_st.cur_rt_drs_x < 0.999f || s_st.cur_rt_drs_y < 0.999f) {
            g_any_rt_drs_active = true;
            s_drs_active_ttl    = 2u;
        }
        g_gx2.frame_clears++;
        if (!s_st.pass_counted) {
            g_gx2.frame_passes++;
            s_st.pass_counted = true;
        }
        g_gx2.in_render_pass = true;
        s_st.pass_drew_any   = true;
        g_gx2.ctx_dirty      = true;
        s_st.targets_dirty   = true;
    }
#if GX2_PROF
    s_prof.clear_ns += prof_now() - _tcl0;
#endif
}

static __attribute__((noinline)) void handle_clear_depth_stencil(const CmdRec *r) {
#if GX2_PROF
    uint64_t _tcd0 = prof_now();
    s_prof.clear_cnt++;
#endif
    if (!s_st.render_enable || s_st.pass_throttled || !s_st.bound_db) return;
    float depth_val = r->f[0];
    bool  clr_d     = (r->x[0] != 0);
    uint8_t st_val  = (uint8_t)r->x[1];
    uint8_t st_mask = (uint8_t)r->x[2];
    GX2ClearFlags flags = (GX2ClearFlags)0;
    if (clr_d) flags = (GX2ClearFlags)(flags | GX2_CLEAR_FLAGS_DEPTH);
    if (st_mask && s_st.rt_depth && nvn_format_has_stencil(s_st.rt_depth->format)) {
        flags = (GX2ClearFlags)(flags | GX2_CLEAR_FLAGS_STENCIL);
    }
    if (flags) {
        GX2ClearDepthStencilEx(s_st.bound_db, depth_val, st_val, flags);
        if (s_st.rt_depth && s_st.rt_depth->backend) {
            Gx2TexBackend *db_be = (Gx2TexBackend *)s_st.rt_depth->backend;
            if (db_be->has_db) db_be->db = *s_st.bound_db;
            if (db_be->db.hiZPtr) db_be->db_needs_expand = true;
            db_be->db_inval_dirty = true;
            db_be->drs_x = s_st.cur_rt_drs_x;
            db_be->drs_y = s_st.cur_rt_drs_y;
        }
        if (s_st.cur_rt_drs_x < 0.999f || s_st.cur_rt_drs_y < 0.999f) {
            g_any_rt_drs_active = true;
            s_drs_active_ttl    = 2u;
        }
        if (!s_st.pass_counted) {
            g_gx2.frame_passes++;
            s_st.pass_counted = true;
        }
        g_gx2.in_render_pass = true;
        s_st.pass_drew_any   = true;
        g_gx2.ctx_dirty      = true;
        s_st.targets_dirty   = true;
    }
#if GX2_PROF
    s_prof.clear_ns += prof_now() - _tcd0;
#endif
}

static __attribute__((noinline)) void handle_clear_texture(const CmdRec *r) {
#if GX2_PROF
    uint64_t _tct0 = prof_now();
    s_prof.clear_cnt++;
#endif
    const NvnClearTexRec *ct = (const NvnClearTexRec *)r->extra;
    if (ct->tex && !nvn_format_is_depth(ct->tex->format)) {
        if (pass_throttle_is_skipping_tex(ct->tex, false, ct->has_view ? &ct->view : NULL)) return;
        GX2ColorBuffer *cb = gx2_tex_ensure_color_target(ct->tex, ct->has_view ? &ct->view : NULL);
        if (cb) {
            float col[4];
            if (r->x[6] == 0) {
                memcpy(col, ct->color_u32, 16);
            } else if (r->x[6] == 1) {
                for (int k = 0; k < 4; k++) col[k] = (float)(int32_t)ct->color_u32[k];
            } else {
                for (int k = 0; k < 4; k++) col[k] = (float)ct->color_u32[k];
            }
            GX2ClearColor(cb, col[0], col[1], col[2], col[3]);
            GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                          cb->surface.image, cb->surface.imageSize);
            if (ct->tex->backend) ((Gx2TexBackend *)ct->tex->backend)->cb_inval_dirty = false;
            g_gx2.frame_clears++;
            g_gx2.ctx_dirty = true;
            if (g_gx2.in_render_pass) s_st.targets_dirty = true;
        }
    } else if (ct->tex && nvn_format_is_depth(ct->tex->format)) {
        if (pass_throttle_is_skipping_tex(ct->tex, true, ct->has_view ? &ct->view : NULL)) return;
        GX2DepthBuffer *db = gx2_tex_ensure_depth_target(ct->tex, ct->has_view ? &ct->view : NULL);
        if (db) {
            float depth_val = 1.0f;
            if (r->x[6] == 0) {
                memcpy(&depth_val, &ct->color_u32[0], 4);
            } else if (r->x[6] == 1) {
                depth_val = (float)(int32_t)ct->color_u32[0];
            } else {
                depth_val = (float)ct->color_u32[0];
            }
            uint8_t st_val = (uint8_t)(ct->color_u32[1] & 0xFFu);
            GX2ClearFlags flags = nvn_format_has_stencil(ct->tex->format)
                                ? GX2_CLEAR_FLAGS_BOTH : GX2_CLEAR_FLAGS_DEPTH;
            GX2ClearDepthStencilEx(db, depth_val, st_val, flags);
            GX2Invalidate(GX2_INVALIDATE_MODE_DEPTH_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                          db->surface.image, db->surface.imageSize);
            if (ct->tex->backend) {
                Gx2TexBackend *db_be = (Gx2TexBackend *)ct->tex->backend;
                if (db_be->db.hiZPtr) {
                    db_be->db_needs_expand = true;
                    invalidate_last_tex_for_image(db->surface.image);
                }
                db_be->db_inval_dirty = false;
            }
            g_gx2.frame_clears++;
            g_gx2.ctx_dirty = true;
            if (g_gx2.in_render_pass) s_st.targets_dirty = true;
        }
    }
#if GX2_PROF
    s_prof.clear_ns += prof_now() - _tct0;
#endif
}

static __attribute__((noinline)) void handle_clear_buffer(const CmdRec *r) {
    upd_ubo_flush_dirty();
    uint64_t addr = r->x[0];
    uint64_t size = r->x[1];
    uint32_t val  = (uint32_t)r->x[2];
    if (addr >= GUEST_LO && size && addr + size <= GUEST_HI) {
        zc_guard_cpu_mutation(addr, size);
        uint32_t *dst = (uint32_t *)g_ptr(addr);
        uint32_t words = (uint32_t)(size / 4ull);
        for (uint32_t i = 0; i < words; i++) le_st32(dst + i, val);
        backend_pool_written(addr, size);
    }
}

static __attribute__((noinline)) void handle_draw_arrays_indirect(const CmdRec *r) {
    uint64_t ind = r->x[1];
    if (ind) {
        CmdRec syn = *r;
        syn.x[1] = g_ld32(ind + 8);  // first
        syn.x[2] = g_ld32(ind + 0);  // count
        syn.x[3] = g_ld32(ind + 12); // baseInstance
        syn.x[4] = g_ld32(ind + 4);  // instanceCount
        execute_draw(&syn, false);
    }
}

static __attribute__((noinline)) void handle_draw_elements_indirect(const CmdRec *r) {
    uint64_t ind = r->x[3];
    if (ind) {
        uint32_t idx_nvn = (uint32_t)r->x[1];
        uint64_t idx_sz  = (idx_nvn == 2u) ? 4ull : 2ull;
        CmdRec syn = *r;
        syn.x[2] = g_ld32(ind + 0);                                    // count
        syn.x[3] = r->x[2] + (uint64_t)g_ld32(ind + 8) * idx_sz;       // indexAddr + firstIndex
        syn.x[4] = g_ld32(ind + 12);                                   // baseVertex
        syn.x[5] = g_ld32(ind + 16);                                   // baseInstance
        syn.x[6] = g_ld32(ind + 4);                                    // instanceCount
        execute_draw(&syn, true);
    }
}

static __attribute__((noinline)) void handle_dispatch(const CmdRec *r) {
    upd_ubo_flush_dirty();
    if (!s_st.program || !(s_st.program->stage_mask & (1u << 5)) || !s_st.program->stages[5].hash) {
        return;
    }
    uint64_t cs_hash = s_st.program->stages[5].hash;
    if (gx2_shader_lookup_hashes(WSHP_HASH_CAS_VS, cs_hash) == NULL) {
        static uint64_t s_seen_noop_cs[32];
        static uint32_t s_seen_noop_cnt = 0u;
        bool seen = false;
        for (uint32_t i = 0; i < s_seen_noop_cnt; i++) {
            if (s_seen_noop_cs[i] == cs_hash) { seen = true; break; }
        }
        if (!seen) {
            if (s_seen_noop_cnt < 32u) s_seen_noop_cs[s_seen_noop_cnt++] = cs_hash;
            Gx2ComputeBindings cb;
            memset(&cb, 0, sizeof cb);
            memcpy(cb.ubos,     s_st.ubos[5],        sizeof cb.ubos);
            memcpy(cb.ssbos,    s_st.ssbos[5],       sizeof cb.ssbos);
            memcpy(cb.textures, s_st.tex_handles[5], sizeof cb.textures);
            memcpy(cb.images,   s_st.img_handles[5], sizeof cb.images);
            cb.tex_pool = s_st.tex_pool;
            cb.smp_pool = s_st.smp_pool;
            gx2_compute_dispatch(s_st.program, (uint32_t)r->x[0], (uint32_t)r->x[1], (uint32_t)r->x[2], &cb);
        }
        return;
    }
    gx2_replay_end_active_pass();
    gx2_tex_flush_pending_uploads();
    Gx2ComputeBindings cb;
    memset(&cb, 0, sizeof cb);
    memcpy(cb.ubos,     s_st.ubos[5],        sizeof cb.ubos);
    memcpy(cb.ssbos,    s_st.ssbos[5],       sizeof cb.ssbos);
    memcpy(cb.textures, s_st.tex_handles[5], sizeof cb.textures);
    memcpy(cb.images,   s_st.img_handles[5], sizeof cb.images);
    cb.tex_pool = s_st.tex_pool;
    cb.smp_pool = s_st.smp_pool;
    gx2_compute_dispatch(s_st.program, (uint32_t)r->x[0], (uint32_t)r->x[1], (uint32_t)r->x[2], &cb);
    ring_caches_invalidate();
    gx2_replay_invalidate_state_cache();
}

static __attribute__((noinline)) void handle_dispatch_indirect(const CmdRec *r) {
    upd_ubo_flush_dirty();
    uint64_t ind = r->x[0];
    if (!ind) return;
    if (!s_st.program || !(s_st.program->stage_mask & (1u << 5)) || !s_st.program->stages[5].hash) {
        return;
    }
    if (gx2_shader_lookup_hashes(WSHP_HASH_CAS_VS, s_st.program->stages[5].hash) == NULL) {
        return;
    }
    gx2_replay_end_active_pass();
    gx2_tex_flush_pending_uploads();
    Gx2ComputeBindings cb;
    memset(&cb, 0, sizeof cb);
    memcpy(cb.ubos,     s_st.ubos[5],        sizeof cb.ubos);
    memcpy(cb.ssbos,    s_st.ssbos[5],       sizeof cb.ssbos);
    memcpy(cb.textures, s_st.tex_handles[5], sizeof cb.textures);
    memcpy(cb.images,   s_st.img_handles[5], sizeof cb.images);
    cb.tex_pool = s_st.tex_pool;
    cb.smp_pool = s_st.smp_pool;
    gx2_compute_dispatch(s_st.program, g_ld32(ind + 0), g_ld32(ind + 4), g_ld32(ind + 8), &cb);
    ring_caches_invalidate();
    gx2_replay_invalidate_state_cache();
}

static __attribute__((noinline)) void handle_copy_b2b(const CmdRec *r) {
    upd_ubo_flush_dirty();
#if GX2_PROF
    uint64_t _tcb0 = prof_now();
    s_prof.copy_b2b_cnt++;
#endif
    uint64_t src = r->x[0], dst = r->x[1], sz = r->x[2];
    if (src >= GUEST_LO && dst >= GUEST_LO && sz &&
        src + sz <= GUEST_HI && dst + sz <= GUEST_HI) {
        zc_guard_cpu_mutation(dst, sz);
        memcpy(g_ptr(dst), g_cptr(src), (size_t)sz);
        backend_pool_written(dst, sz);
    }
#if GX2_PROF
    s_prof.copy_b2b_ns += prof_now() - _tcb0;
#endif
}

static __attribute__((noinline)) void handle_copy_b2t(const CmdRec *r) {
    upd_ubo_flush_dirty();
#if GX2_PROF
    uint64_t _tbt0 = prof_now();
    s_prof.copy_b2t_cnt++;
#endif
    gx2_replay_end_active_pass();
    const NvnTexRefRec *tr = (const NvnTexRefRec *)r->extra;
    if (tr->tex && r->x[0]) {
        uint32_t mip   = tr->has_view && (tr->view.setmask & 1u) ? tr->view.base_level : 0u;
        uint32_t slice = tr->has_view && (tr->view.setmask & 2u) ? tr->view.min_layer  : 0u;
        uint32_t w     = tr->region[3] > 0 ? (uint32_t)tr->region[3] : tr->tex->width;
        uint32_t h     = tr->region[4] > 0 ? (uint32_t)tr->region[4] : tr->tex->height;
        gx2_tex_upload_linear_region(tr->tex, (const uint8_t *)g_cptr(r->x[0]),
                                     (uint32_t)s_st.copy_row_stride,
                                     (uint32_t)tr->region[0], (uint32_t)tr->region[1],
                                     w, h, mip, slice);
    }
#if GX2_PROF
    s_prof.copy_b2t_ns += prof_now() - _tbt0;
#endif
}

static __attribute__((noinline)) void handle_copy_t2t(const CmdRec *r) {
    upd_ubo_flush_dirty();
#if GX2_PROF
    uint64_t _ttt0 = prof_now();
    s_prof.copy_t2t_cnt++;
#endif
    gx2_replay_end_active_pass();
    const NvnTexRefRec *tr = (const NvnTexRefRec *)r->extra;
    if (tr[0].tex && tr[1].tex) {
        if (tr[0].tex->backend) ensure_tex_gpu_readable((Gx2TexBackend *)tr[0].tex->backend);
        if (tr[1].tex->backend && tr[0].region[3] > 0 && tr[0].region[4] > 0) {
            ensure_tex_gpu_readable((Gx2TexBackend *)tr[1].tex->backend);
        }
        uint32_t smip = tr[0].has_view && (tr[0].view.setmask & 1u) ? tr[0].view.base_level : 0u;
        uint32_t ssl  = tr[0].has_view && (tr[0].view.setmask & 2u) ? tr[0].view.min_layer  : 0u;
        uint32_t dmip = tr[1].has_view && (tr[1].view.setmask & 1u) ? tr[1].view.base_level : 0u;
        uint32_t dsl  = tr[1].has_view && (tr[1].view.setmask & 2u) ? tr[1].view.min_layer  : 0u;
        if (tr[0].region[3] > 0 && tr[0].region[4] > 0) {
            gx2_tex_copy_surface_region_queued(
                tr[0].tex, smip, ssl,
                tr[0].region[0], tr[0].region[1], tr[0].region[3], tr[0].region[4],
                tr[1].tex, dmip, dsl,
                tr[1].region[0], tr[1].region[1]);
        } else {
            gx2_tex_copy_surface_queued(tr[0].tex, smip, ssl, tr[1].tex, dmip, dsl);
        }
    }
#if GX2_PROF
    s_prof.copy_t2t_ns += prof_now() - _ttt0;
#endif
}

static __attribute__((noinline)) void handle_downsample(const CmdRec *r) {
    upd_ubo_flush_dirty();
#if GX2_PROF
    uint64_t _tds0 = prof_now();
    s_prof.copy_t2t_cnt++;
#endif
    gx2_replay_end_active_pass();
    const NvnTexRefRec *tr = (const NvnTexRefRec *)r->extra;
    if (tr[0].tex && tr[1].tex) {
        if (tr[0].tex->backend) ensure_tex_gpu_readable((Gx2TexBackend *)tr[0].tex->backend);
        uint32_t smip = tr[0].has_view && (tr[0].view.setmask & 1u) ? tr[0].view.base_level : 0u;
        uint32_t ssl  = tr[0].has_view && (tr[0].view.setmask & 2u) ? tr[0].view.min_layer  : 0u;
        uint32_t dmip = tr[1].has_view && (tr[1].view.setmask & 1u) ? tr[1].view.base_level : 0u;
        uint32_t dsl  = tr[1].has_view && (tr[1].view.setmask & 2u) ? tr[1].view.min_layer  : 0u;
        gx2_tex_copy_surface_queued(tr[0].tex, smip, ssl, tr[1].tex, dmip, dsl);
    }
#if GX2_PROF
    s_prof.copy_t2t_ns += prof_now() - _tds0;
#endif
}

static __attribute__((noinline)) void handle_update_uniform_buffer(const CmdRec *r) {
#if GX2_PROF
    uint64_t _tu0 = prof_now();
    s_prof.ubo_updates++;
#endif
    // (buffer=x0, size=x1, offset=x2, dataSize=x3, extra=LE bytes)
    uint64_t addr = r->x[0] + r->x[2];
    uint64_t sz   = r->x[3];
    if (addr >= GUEST_LO && sz && addr + sz <= GUEST_HI) {
        zc_guard_cpu_mutation(addr, sz);
        void *hp = g_ptr(addr);
        memcpy(hp, r->extra, (size_t)sz);
        gx2_guest_mark_dirty(addr, sz);
        // Defer & coalesce CMD_UPDATE_UNIFORM_BUFFER GX2Invalidate across interleaved Bind*/Set*
        // state ops into [s_upd_dirty_lo, s_upd_dirty_hi) until an action op (Draw/Dispatch/Copy/
        // ClearBuffer/Fence/Call/End); flush early if gap > 16 KiB or span > 64 KiB to avoid
        // inflating invalidation size across disjoint ranges.
        uint64_t end = addr + sz;
        if (s_upd_dirty_pending) {
            uint64_t new_lo = (addr < s_upd_dirty_lo) ? addr : s_upd_dirty_lo;
            uint64_t new_hi = (end  > s_upd_dirty_hi) ? end  : s_upd_dirty_hi;
            uint64_t gap    = (addr > s_upd_dirty_hi) ? (addr - s_upd_dirty_hi)
                            : ((s_upd_dirty_lo > end) ? (s_upd_dirty_lo - end) : 0ull);
            if (gap > 16384ull || (new_hi - new_lo) > 65536ull) {
                upd_ubo_flush_dirty();
                s_upd_dirty_lo      = addr;
                s_upd_dirty_hi      = end;
                s_upd_dirty_pending = true;
            } else {
                s_upd_dirty_lo = new_lo;
                s_upd_dirty_hi = new_hi;
            }
        } else {
            s_upd_dirty_lo      = addr;
            s_upd_dirty_hi      = end;
            s_upd_dirty_pending = true;
        }
    }
#if GX2_PROF
    s_prof.upd_ubo_ns += prof_now() - _tu0;
#endif
}

static __attribute__((noinline)) void handle_barrier(void) {
    upd_ubo_flush_dirty();
#if GX2_PROF
    uint64_t _tbr0 = prof_now();
    s_prof.barriers++;
#endif
    if (g_gx2.initialized && g_gx2.in_render_pass && s_st.pass_drew_any) {
        for (int i = 0; i < s_st.rt_count; i++) {
            if (s_st.bound_cb[i] && s_st.bound_cb[i]->surface.image) {
                const void *img = s_st.bound_cb[i]->surface.image;
                Gx2TexBackend *cb_be = (s_st.rt_color[i] && s_st.rt_color[i]->backend)
                                     ? (Gx2TexBackend *)s_st.rt_color[i]->backend : NULL;
                if (!cb_be || (cb_be->cb_inval_dirty && is_image_bound_in_last_tex(img))) {
                    GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                                  (void *)img, s_st.bound_cb[i]->surface.imageSize);
                    if (cb_be) {
                        if (cb_be->cb_inval_mip_dirty && cb_be->tex.surface.mipmaps && cb_be->tex.surface.mipmapSize) {
                            GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                                          cb_be->tex.surface.mipmaps, cb_be->tex.surface.mipmapSize);
                        }
                        cb_be->cb_inval_dirty     = false;
                        cb_be->cb_inval_mip_dirty = false;
                    }
                    s_st.pass_cb_marked_dirty = false;
                }
            }
        }
        if (s_st.bound_db && s_st.bound_db->surface.image) {
            const void *img = s_st.bound_db->surface.image;
            Gx2TexBackend *db_be = (s_st.rt_depth && s_st.rt_depth->backend)
                                 ? (Gx2TexBackend *)s_st.rt_depth->backend : NULL;
            if (!db_be || (db_be->db_inval_dirty && is_image_bound_in_last_tex(img))) {
                GX2Invalidate(GX2_INVALIDATE_MODE_DEPTH_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                              (void *)img, s_st.bound_db->surface.imageSize);
                invalidate_last_tex_for_image(img);
                if (db_be) db_be->db_inval_dirty = false;
                s_st.pass_db_marked_dirty = false;
            }
        }
    }
#if GX2_PROF
    s_prof.barrier_ns += prof_now() - _tbr0;
#endif
}

// ================================================================== Command list execution
static void handle_fence_sync(const CmdRec *r) {
    // Replaying a fence on the CPU is not GPU completion. Publish a real GX2
    // retirement fence after all preceding staged writes and GPU commands.
    upd_ubo_flush_dirty();
    ubo_ring_flush_dirty();
    tex2d_pools_flush_dirty();
    nvn_sync_set_seq(r->x[0], backend_fence_seq());
    static uint32_t fence_diag_count;
    if (fence_diag_count++ < 4u) {
        LOG("[nvn/sync] command fence published with GPU retirement sequence\n");
    }
}

static __attribute__((noinline)) void replay_list_cold_op(const CmdRec *r, uint32_t op, const uint8_t *p) {
    switch (op) {
    case CMD_BIND_BLEND: {
        uint8_t tgt = r->extra[0] & 7u;
        if (!eq8_u32(s_st.blend[tgt], r->extra)) {
            memcpy(s_st.blend[tgt], r->extra, 8);
            s_st.dirty_flags      |= DIRTY_FF_BLEND;
            s_st.dirty_blend_mask |= (uint8_t)(1u << tgt);
        }
        break;
    }
    case CMD_BIND_CHANNEL_MASK: {
        uint32_t cm = *(const acnh_u32u *)r->extra;
        if (cm != s_st.channel_mask) {
            s_st.channel_mask = cm;
            s_st.dirty_flags |= DIRTY_FF_CMASK;
        }
        break;
    }
    case CMD_BIND_COLOR:
        if (!eq4_u32(s_st.color_state, r->extra)) {
            if (s_st.color_state[0] != r->extra[0] || s_st.color_state[1] != r->extra[1]) {
                s_st.dirty_flags |= DIRTY_FF_BLEND;
            }
            if (s_st.color_state[2] != r->extra[2]) {
                s_st.dirty_flags |= DIRTY_FF_ATEST;
            }
            *(acnh_u32u *)s_st.color_state = *(const acnh_u32u *)r->extra;
        }
        break;
    case CMD_BIND_DEPTH_STENCIL:
        if (!eq8_u32(s_st.ds_state, r->extra)) {
            memcpy(s_st.ds_state, r->extra, 8);
            s_st.dirty_flags |= DIRTY_FF_DS;
        }
        break;
    case CMD_BIND_MULTISAMPLE: {
        _Static_assert((sizeof(NvnMultisampleStateRec) & 3u) == 0u,
                       "NvnMultisampleStateRec must be 4-byte multiple");
        if (!eq_u32n(&s_st.ms_state, r->extra, (uint32_t)(sizeof s_st.ms_state / 4u))) {
            memcpy(&s_st.ms_state, r->extra, sizeof s_st.ms_state);
            s_st.dirty_flags |= DIRTY_FF_MISC;
        }
        break;
    }
    case CMD_BIND_POLYGON:
        if (!eq4_u32(s_st.poly_state, r->extra)) {
            *(acnh_u32u *)s_st.poly_state = *(const acnh_u32u *)r->extra;
            s_st.dirty_flags |= DIRTY_FF_POLY;
        }
        break;
    case CMD_BIND_VERTEX_ATTRIB: {
        int n = (int)r->x[0];
        if (n < 0)  n = 0;
        if (n > 16) n = 16;
        if (n != s_st.nattrib || (n > 0 && !eq_u32n(s_st.attribs, r->extra, (uint32_t)n))) {
            s_st.nattrib = n;
            const acnh_u32u *src_a = (const acnh_u32u *)r->extra;
            for (int i = 0; i < n; i++) s_st.attribs[i] = src_a[i];
            s_st.dirty_flags |= DIRTY_FETCH;
        }
        break;
    }
    case CMD_BIND_VERTEX_STREAM:
        handle_bind_vertex_stream(r);
        break;
    case CMD_BIND_STORAGE_BUFFERS: {
        uint32_t stg   = (uint32_t)r->x[0];
        uint32_t first = (uint32_t)r->x[1];
        uint32_t count = (uint32_t)r->x[2];
        const NvnBufRange *br = (const NvnBufRange *)r->extra;
        if (stg < 6u) {
            bool changed = false;
            for (uint32_t i = 0; i < count && (first + i) < 16u; i++) {
                uint32_t sl = first + i;
                if (s_st.ssbos[stg][sl].address != br[i].address ||
                    s_st.ssbos[stg][sl].size    != br[i].size) {
                    s_st.ssbos[stg][sl] = br[i];
                    changed = true;
                    if (stg < 2u) {
                        if (br[i].address && br[i].size) s_st.ssbo_bound_mask[stg] |=  (uint16_t)(1u << sl);
                        else                             s_st.ssbo_bound_mask[stg] &= (uint16_t)~(1u << sl);
                    }
                }
            }
            if (changed && stg < 2u) {
                s_st.ssbo_dirty = true;
                dirty_all_res_masks();
            }
        }
        break;
    }
    case CMD_BIND_IMAGES: {
        uint32_t stg   = (uint32_t)r->x[0];
        uint32_t first = (uint32_t)r->x[1];
        uint32_t count = (uint32_t)r->x[2];
        const uint64_t *hs = (const uint64_t *)r->extra;
        if (stg < 6u) {
            for (uint32_t i = 0; i < count && (first + i) < 8u; i++) {
                s_st.img_handles[stg][first + i] = hs[i];
            }
        }
        break;
    }
    case CMD_SET_TEXTURE_POOL: {
        NvnDescPool *np = (NvnDescPool *)(uintptr_t)r->x[0];
        if (np != s_st.tex_pool) {
            s_st.tex_pool = np;
            memset(s_st.last_tex_slot, 0, sizeof s_st.last_tex_slot);
            dirty_all_res_masks();
        }
        break;
    }
    case CMD_SET_SAMPLER_POOL: {
        NvnDescPool *np = (NvnDescPool *)(uintptr_t)r->x[0];
        if (np != s_st.smp_pool) {
            s_st.smp_pool = np;
            memset(s_st.last_tex_slot, 0, sizeof s_st.last_tex_slot);
            dirty_all_res_masks();
        }
        break;
    }
    case CMD_SET_RENDER_TARGETS:
        handle_set_render_targets(r, p);
        break;
    case CMD_SET_VIEWPORTS:
        if (r->x[0] == 0 && r->x[1] > 0) {
            if (!s_st.vp_valid || !eq16_u32(s_st.vp, r->extra)) {
                memcpy(s_st.vp, r->extra, 16);
                s_st.vp_valid     = true;
                s_st.dirty_flags |= DIRTY_VP_SCISSOR;
            }
        }
        break;
    case CMD_SET_SCISSORS:
        if (r->x[0] == 0 && r->x[1] > 0) {
            if (!s_st.scissor_valid || !eq16_u32(s_st.scissor, r->extra)) {
                memcpy(s_st.scissor, r->extra, 16);
                s_st.scissor_valid = true;
                s_st.dirty_flags  |= DIRTY_VP_SCISSOR;
            }
        }
        break;
    case CMD_SET_DEPTH_RANGES:
        if (r->x[0] == 0 && r->x[1] > 0) {
            if (!eq8_u32(s_st.depth_range, r->extra)) {
                memcpy(s_st.depth_range, r->extra, 8);
                s_st.dirty_flags |= DIRTY_VP_SCISSOR;
            }
        }
        break;
    case CMD_SET_BLEND_COLOR:
        if (!eq16_u32(s_st.blend_color, r->extra)) {
            memcpy(s_st.blend_color, r->extra, 16);
            s_st.dirty_flags |= DIRTY_FF_BCOLOR;
        }
        break;
    case CMD_SET_STENCIL: {
        int face = (int)r->x[0];
        uint8_t val = (uint8_t)r->x[1];
        bool changed = false;
        if (r->x[6] == 0) {
            if ((face & 1) && s_st.stencil_ref[0] != val) { s_st.stencil_ref[0] = val; changed = true; }
            if ((face & 2) && s_st.stencil_ref[1] != val) { s_st.stencil_ref[1] = val; changed = true; }
        } else if (r->x[6] == 1) {
            if ((face & 1) && s_st.stencil_mask[0] != val) { s_st.stencil_mask[0] = val; changed = true; }
            if ((face & 2) && s_st.stencil_mask[1] != val) { s_st.stencil_mask[1] = val; changed = true; }
        } else {
            if ((face & 1) && s_st.stencil_val_mask[0] != val) { s_st.stencil_val_mask[0] = val; changed = true; }
            if ((face & 2) && s_st.stencil_val_mask[1] != val) { s_st.stencil_val_mask[1] = val; changed = true; }
        }
        if (changed && s_st.ds_state[3] != 0u) {
            s_st.dirty_flags |= DIRTY_FF_DS;
        }
        break;
    }
    case CMD_SET_PRIMITIVE_RESTART: {
        bool en = (r->x[0] != 0);
        uint32_t idx = (uint32_t)r->x[1];
        if (s_st.prim_restart_en != en || (en && s_st.prim_restart_idx != idx)) {
            s_st.prim_restart_en  = en;
            s_st.prim_restart_idx = idx;
            s_st.dirty_flags     |= DIRTY_PRIM_RESTART;
        } else {
            s_st.prim_restart_idx = idx;
        }
        break;
    }
    case CMD_SET_ALPHA_REF:
        if (s_st.alpha_ref != r->f[0]) {
            s_st.alpha_ref = r->f[0];
            if (s_st.color_state[2] != 0u && s_st.color_state[2] != 8u) {
                s_st.dirty_flags |= DIRTY_FF_ATEST;
            }
        }
        break;
    case CMD_SET_POLYGON_OFFSET:
        if (s_st.poly_offset[0] != r->f[0] || s_st.poly_offset[1] != r->f[1] || s_st.poly_offset[2] != r->f[2]) {
            s_st.poly_offset[0] = r->f[0];
            s_st.poly_offset[1] = r->f[1];
            s_st.poly_offset[2] = r->f[2];
            if (s_st.poly_state[3] != 0u) {
                s_st.dirty_flags |= DIRTY_FF_POLY;
            }
        }
        break;
    case CMD_SET_LINE_WIDTH:
        if (!s_st.line_width_cached || s_st.last_line_width != r->f[0]) {
            s_st.last_line_width   = r->f[0];
            s_st.line_width_cached = true;
            s_st.dirty_flags      |= DIRTY_FF_MISC;
        }
        break;
    case CMD_SET_POINT_SIZE:
        if (!s_st.point_size_cached || s_st.last_point_size != r->f[0]) {
            s_st.last_point_size   = r->f[0];
            s_st.point_size_cached = true;
            s_st.dirty_flags      |= DIRTY_FF_MISC;
        }
        break;
    case CMD_SET_RENDER_ENABLE:
        s_st.render_enable = (r->x[0] != 0);
        break;
    case CMD_SET_RENDER_ENABLE_CONDITIONAL: {
        uint32_t mode = (uint32_t)r->x[0];
        uint64_t addr = r->x[1];
        if (addr >= GUEST_LO && addr + 32ull <= GUEST_HI) {
            uint64_t a0 = g_ld64(addr + 0);
            uint64_t b0 = g_ld64(addr + 16);
            bool eq = (a0 == b0);
            s_st.render_enable = (mode == 0u) ? eq : !eq;
        } else {
            s_st.render_enable = true;
        }
        break;
    }
    case CMD_SET_COPY_STRIDES:
        s_st.copy_row_stride   = r->x[0];
        s_st.copy_image_stride = r->x[1];
        break;
    case CMD_CLEAR_COLOR:
        handle_clear_color(r);
        break;
    case CMD_CLEAR_DEPTH_STENCIL:
        handle_clear_depth_stencil(r);
        break;
    case CMD_CLEAR_TEXTURE:
        handle_clear_texture(r);
        break;
    case CMD_CLEAR_BUFFER:
        handle_clear_buffer(r);
        break;
    case CMD_DRAW_ARRAYS:
        execute_draw(r, false);
        break;
    case CMD_DRAW_ARRAYS_INDIRECT:
        handle_draw_arrays_indirect(r);
        break;
    case CMD_DRAW_ELEMENTS_INDIRECT:
        handle_draw_elements_indirect(r);
        break;
    case CMD_DISPATCH:
        handle_dispatch(r);
        break;
    case CMD_DISPATCH_INDIRECT:
        handle_dispatch_indirect(r);
        break;
    case CMD_COPY_BUFFER_TO_BUFFER:
        handle_copy_b2b(r);
        break;
    case CMD_COPY_BUFFER_TO_TEXTURE:
        handle_copy_b2t(r);
        break;
    case CMD_COPY_TEXTURE_TO_TEXTURE:
        handle_copy_t2t(r);
        break;
    case CMD_DOWNSAMPLE:
        handle_downsample(r);
        break;
    case CMD_UPDATE_UNIFORM_BUFFER:
        handle_update_uniform_buffer(r);
        break;
    case CMD_FENCE_SYNC:
        handle_fence_sync(r);
        break;
    case CMD_SIGNAL_EVENT: {
        uint64_t ev_ga = r->x[0];
        if (ev_ga) {
            uint64_t ea = g_ld64(ev_ga);
            if (ea) g_st32(ea, (uint32_t)r->x[3]);
        }
        break;
    }
    case CMD_REPORT_COUNTER: {
        uint64_t dst = r->x[1];
        if (dst >= GUEST_LO && dst + 16ull <= GUEST_HI) {
            uint64_t ns    = rt_game_ns();
            uint64_t ticks = (ns / 625ull) * 384ull + ((ns % 625ull) * 384ull) / 625ull;
            g_st64(dst + 0, 0ull);
            g_st64(dst + 8, ticks);
        }
        break;
    }
    case CMD_REPORT_VALUE:
        if (r->x[1]) g_st32(r->x[1], (uint32_t)r->x[0]);
        break;
    case CMD_BARRIER:
        handle_barrier();
        break;
    default:
        break;
    }
}

static void replay_list(uint64_t handle, int depth) {
    if (!handle || depth > 8) return;
    const uint8_t *p = (const uint8_t *)(uintptr_t)handle;

    for (int guard = 0; p && guard < 1000000; guard++) {
        const CmdRec *r = (const CmdRec *)p;
        uint32_t op = r->op;

        // Ultra-compact (< 1.2 KiB L1i) hot dispatch for the top 8 ops; all cold ops outlined!
        if (__builtin_expect(op == CMD_BIND_UNIFORM_BUFFERS, 1)) {
            uint32_t stg   = (uint32_t)r->x[0];
            uint32_t first = (uint32_t)r->x[1];
            uint32_t count = (uint32_t)r->x[2];
            const NvnBufRange *br = (const NvnBufRange *)r->extra;
            if (__builtin_expect(count == 1u && stg < 2u && first < SHADER_PAK_MAX_CBUFS, 1)) {
                NvnBufRange b0 = br[0];
                NvnBufRange *dst = &s_st.ubos[stg][first];
                if (((dst->address ^ b0.address) | (dst->size ^ b0.size)) != 0ull) {
                    *dst = b0;
                    s_st.dirty_ubo_mask[stg] |= (1u << first);
                }
            } else if (stg < 6u) {
                uint32_t dmask = 0u;
                for (uint32_t i = 0; i < count && (first + i) < SHADER_PAK_MAX_CBUFS; i++) {
                    uint32_t sl = first + i;
                    NvnBufRange bi = br[i];
                    NvnBufRange *dst = &s_st.ubos[stg][sl];
                    if (((dst->address ^ bi.address) | (dst->size ^ bi.size)) != 0ull) {
                        *dst = bi;
                        if (sl < 32u) dmask |= (1u << sl);
                    }
                }
                if (stg < 2u && dmask) s_st.dirty_ubo_mask[stg] |= dmask;
            }
        } else if (op == CMD_BIND_TEXTURES) {
            uint32_t stg   = (uint32_t)r->x[0];
            uint32_t first = (uint32_t)r->x[1];
            uint32_t count = (uint32_t)r->x[2];
            const uint64_t *hs = (const uint64_t *)r->extra;
            if (__builtin_expect(count == 1u && stg < 2u && first < 32u, 1)) {
                uint64_t h0 = hs[0];
                if (s_st.tex_handles[stg][first] != h0) {
                    s_st.tex_handles[stg][first] = h0;
                    s_st.dirty_tex_mask[stg]    |= (1u << first);
                }
            } else if (stg < 6u) {
                uint32_t dmask = 0u;
                for (uint32_t i = 0; i < count && (first + i) < 32u; i++) {
                    uint32_t sl = first + i;
                    if (s_st.tex_handles[stg][sl] != hs[i]) {
                        s_st.tex_handles[stg][sl] = hs[i];
                        dmask |= (1u << sl);
                    }
                }
                if (stg < 2u && dmask) s_st.dirty_tex_mask[stg] |= dmask;
            }
        } else if (op == CMD_BIND_VERTEX_BUFFERS) {
            uint32_t first = (uint32_t)r->x[0];
            uint32_t count = (uint32_t)r->x[1];
            const NvnBufRange *br = (const NvnBufRange *)r->extra;
            if (__builtin_expect(count == 1u && first < 16u, 1)) {
                NvnBufRange b0 = br[0];
                NvnBufRange *dst = &s_st.vbos[first];
                if (((dst->address ^ b0.address) | (dst->size ^ b0.size)) != 0ull) {
                    *dst = b0;
                    s_st.dirty_vbo_mask |= (1u << first);
                }
            } else {
                uint32_t dmask = 0u;
                for (uint32_t i = 0; i < count && (first + i) < 16u; i++) {
                    uint32_t sl = first + i;
                    NvnBufRange bi = br[i];
                    NvnBufRange *dst = &s_st.vbos[sl];
                    if (((dst->address ^ bi.address) | (dst->size ^ bi.size)) != 0ull) {
                        *dst = bi;
                        dmask |= (1u << sl);
                    }
                }
                if (dmask) s_st.dirty_vbo_mask |= dmask;
            }
        } else if (op == CMD_DRAW_ELEMENTS) {
            execute_draw(r, true);
        } else if (op == CMD_BIND_PROGRAM) {
            NvnProgram *old_prog = s_st.program;
            uint32_t old_stages  = s_st.bound_stages;
            s_st.program = nvn_bind_program(s_st.program, &s_st.bound_stages,
                                            (NvnProgram *)(uintptr_t)r->x[0], (uint32_t)r->x[1]);
            if (s_st.program != old_prog || ((s_st.bound_stages ^ old_stages) & 2u)) {
                s_st.last_resolved_prog = NULL;
                s_st.last_resolved_sp   = NULL;
            }
        } else if (op == CMD_CALL) {
            upd_ubo_flush_dirty();
            uint32_t n = (uint32_t)r->x[0];
            const uint64_t *sub = (const uint64_t *)r->extra;
            for (uint32_t i = 0; i < n; i++) {
                replay_list(sub[i], depth + 1);
            }
        } else if (op == CMD_JUMP) {
            p = (const uint8_t *)(uintptr_t)r->x[0];
            continue;
        } else if (op == CMD_END) {
            upd_ubo_flush_dirty();
            return;
        } else {
            replay_list_cold_op(r, op, p);
        }

        if (__builtin_expect(r->size < sizeof(CmdRec), 0)) break;
        p += r->size;
    }
    upd_ubo_flush_dirty();
}

void gx2_replay_execute_batch_direct(const uint64_t *handles, int count) {
    uint64_t _te0 = wiiu_time_ns();
    uint64_t _rw0 = s_ring_reuse_wait_ns;
    if (g_gx2.t_first_gpu_kick_ns == 0ull) {
        g_gx2.t_first_gpu_kick_ns = _te0;
    }
#if GX2_PROF
    s_prof.submits++;
#endif
    g_gx2.submit_ts_cache = g_gx2.initialized ? GX2GetLastSubmittedTimeStamp() : 0;
    s_retired_ts_cache    = g_gx2.initialized ? GX2GetRetiredTimeStamp() : 0;
    gx2_guest_flush_begin_submit();
    uint32_t prev_tex_pool_gen = s_st.cur_tex_pool_gen;
    uint32_t prev_smp_pool_gen = s_st.cur_smp_pool_gen;
    s_st.cur_sub_gen           = gx2_guest_flush_cur_sub();
    s_st.cur_tex_pool_gen      = __atomic_load_n(&g_nvn_tex_pool_write_gen, __ATOMIC_ACQUIRE);
    s_st.cur_smp_pool_gen      = __atomic_load_n(&g_nvn_smp_pool_write_gen, __ATOMIC_ACQUIRE);
    s_st.cur_tex_pool_gen_even = ((s_st.cur_tex_pool_gen & 1u) == 0u && s_st.cur_tex_pool_gen != 0u)
                               ? s_st.cur_tex_pool_gen : 0xFFFFFFFFu;
    s_st.cur_smp_pool_gen_even = ((s_st.cur_smp_pool_gen & 1u) == 0u && s_st.cur_smp_pool_gen != 0u)
                               ? s_st.cur_smp_pool_gen : 0xFFFFFFFFu;
    {
        bool low_aniso = (g_gx2.last_frame_draws >= 250u || g_gx2.drs_step_idx <= 4u);
        if (__builtin_expect(low_aniso != s_last_smp_low_aniso, 0)) {
            s_last_smp_low_aniso = low_aniso;
            smp_resolve_cache_invalidate();
        }
    }
    acnh_perf_get_stats(&s_sub_perf_st);
    {
        uint32_t pcg = __atomic_load_n(&g_gx2_pool_change_gen, __ATOMIC_ACQUIRE);
        if (__builtin_expect(pcg != s_last_pool_change_gen, 0)) {
            s_last_pool_change_gen = pcg;
            memset(s_coh_zc_entry,        0, sizeof s_coh_zc_entry);
            memset(s_coh_zc_flushed_slab, 0, sizeof s_coh_zc_flushed_slab);
            s_coh_ban_min_p = 0xFFFFFFFFu;
            s_coh_ban_max_p = 0u;
            ring_caches_invalidate();
            static_tex2d_evict_all();
        }
    }
#if GX2_PROF
    uint64_t _tls0 = prof_now();
    gx2_tex_sync_dirty_linear_outside_pass();
    s_prof.lin_sync_ns += prof_now() - _tls0;
#else
    gx2_tex_sync_dirty_linear_outside_pass();
#endif
    if (++s_coh_sub_gen == 0u) {
        memset(s_coh_zc_flushed_slab, 0, sizeof s_coh_zc_flushed_slab);
        memset(s_nc_ubo_cache,        0, sizeof s_nc_ubo_cache);
        s_coh_sub_gen = 1u;
    }
    clean_attr_cache_invalidate();
    s_st.ssbo_dirty         = true;
    s_st.last_resolved_prog = NULL;
    s_st.last_resolved_sp   = NULL;
    // Preserve s_ring_ubo_cache, s_gmem_ring_cache, s_st.last_bound_sp (when no SSBOs active),
    // and non-coherent static last_ubo/last_vbo bindings across mid-frame submits; only clear
    // coherent or dirty_gen-changed entries and mark only invalidated UBO slots dirty!
    uint16_t inv_gx2_ubo[2] = { 0u, 0u };
    for (int st = 0; st < 2; st++) {
        for (int sl = 0; sl < 16; sl++) {
            const void *gsrc = s_st.last_ubo[st][sl].guest_src;
            if (!gsrc) continue;
            bool keep = false;
            if (!s_st.last_ubo[st][sl].guest_coh && g_guest_arena &&
                (const uint8_t *)gsrc >= g_guest_arena &&
                (const uint8_t *)gsrc < g_guest_arena + g_guest_arena_size) {
                bool coh = false;
                uint32_t dgen = gx2_guest_dirty_gen_at(g_to_guest(gsrc),
                                                       s_st.last_ubo[st][sl].guest_sz, &coh);
                if (!coh && dgen == s_st.last_ubo[st][sl].guest_dgen) {
                    keep = true;
                }
            }
            if (!keep) {
                s_st.last_ubo[st][sl].guest_src  = NULL;
                s_st.last_ubo[st][sl].guest_sz   = 0ull;
                s_st.last_ubo[st][sl].guest_dgen = 0u;
                s_st.last_ubo[st][sl].guest_coh  = true;
                inv_gx2_ubo[st] |= (uint16_t)(1u << sl);
            }
        }
    }
    const Gx2ShaderProg *prev_sp = s_st.last_bound_sp;
    if (prev_sp && prev_sp->has_pak_meta && !prev_sp->is_fallback &&
        prev_sp->pak.vs_ssbo_read == 0u && s_st.ssbo_bound_mask[1] == 0u) {
        for (int st = 0; st < 2; st++) {
            uint32_t um = prev_sp->used_ubo_mask[st];
            uint32_t dm = 0u;
            while (um) {
                uint32_t ubo_idx = (uint32_t)__builtin_ctz(um);
                um &= um - 1u;
                uint8_t bind = prev_sp->ubo_to_bind[st][ubo_idx];
                if (bind & SHADER_PAK_BIND_TEX_FLAG) {
                    dm |= (1u << ubo_idx);
                } else if (bind < 16u && ((inv_gx2_ubo[st] >> bind) & 1u)) {
                    dm |= (1u << ubo_idx);
                }
            }
            s_st.dirty_ubo_mask[st] |= dm;
        }
        if (s_st.cur_tex_pool_gen != prev_tex_pool_gen ||
            s_st.cur_smp_pool_gen != prev_smp_pool_gen) {
            s_st.dirty_tex_mask[0] = 0xFFFFFFFFu;
            s_st.dirty_tex_mask[1] = 0xFFFFFFFFu;
        } else {
            for (int st = 0; st < 2; st++) {
                uint32_t tcnt = prev_sp->tex_cnt[st];
                for (uint32_t i = 0u; i < tcnt; i++) {
                    uint8_t unit = prev_sp->tex_unit[st][i];
                    if (unit >= 16u) continue;
                    Gx2TexBackend *tb = s_st.last_tex_slot[st][unit].tb;
                    if (!tb || tb->is_zc_linear || tb->dirty_upload ||
                        tb->cb_inval_dirty || tb->db_inval_dirty || tb->db_needs_expand) {
                        uint8_t sl = prev_sp->tex_slot[st][i];
                        if (sl < 32u) s_st.dirty_tex_mask[st] |= (1u << sl);
                    }
                }
            }
        }
    } else {
        s_st.last_bound_sp     = NULL;
        s_st.dirty_ubo_mask[0] = 0xFFFFFFFFu;
        s_st.dirty_ubo_mask[1] = 0xFFFFFFFFu;
    }
    uint32_t dirty_vbo = 0u;
    for (int s = 0; s < 16; s++) {
        if (s_st.last_vbo[s].guest_addr != 0ull) {
            bool keep = false;
            if (!s_st.last_vbo[s].is_coh) {
                bool coh = false;
                uint32_t dgen = gx2_guest_dirty_gen_at(s_st.last_vbo[s].guest_addr,
                                                       s_st.last_vbo[s].guest_size, &coh);
                if (!coh && dgen == s_st.last_vbo[s].dirty_gen) {
                    keep = true;
                }
            }
            if (!keep) {
                s_st.last_vbo[s].guest_addr = 0ull;
                dirty_vbo |= (1u << s);
            }
        } else {
            dirty_vbo |= (1u << s);
        }
    }
    s_st.dirty_vbo_mask   |= dirty_vbo;
    for (int i = 0; i < count; i++) {
        if (handles[i]) replay_list(handles[i], 0);
    }
    upd_ubo_flush_dirty();
    uint64_t dt     = wiiu_time_ns() - _te0;
    uint64_t rw_dt  = s_ring_reuse_wait_ns - _rw0;
    uint64_t net_dt = (dt > rw_dt) ? (dt - rw_dt) : 0ull;
    g_gx2.cur_frame_replay_ns += net_dt;
#if GX2_PROF
    s_prof.replay_ns += net_dt;
#endif
}

void backend_execute(uint64_t handle) {
    if (!handle) return;
    gx2_enqueue_batch(&handle, 1);
}

void backend_execute_batch(const uint64_t *handles, int count) {
    if (!handles || count <= 0) return;
    gx2_enqueue_batch(handles, count);
}
