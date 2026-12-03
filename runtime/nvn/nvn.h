// Switch NVN API layer (100% Big-Endian safe for Wii U PPC32 and portable to 64-bit LE hosts).
// Guest NVN objects store a host pointer as a little-endian uint64_t at guest offset 0;
// builders and small state objects live directly in guest memory and are accessed via g_ld*/g_st*.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rt.h"

// ---- Tegra X1 texture format & block-linear (GOB) layout (formats.c, tegra.c)
typedef struct FormatInfo {
    uint8_t     bpb;     // bytes per block (or per texel for uncompressed)
    uint8_t     bw, bh;  // block dimensions in texels
    uint8_t     kind;    // FMT_COLOR, FMT_DEPTH, ...
    const char *name;
} FormatInfo;

enum {
    FMT_COLOR         = 0,
    FMT_DEPTH         = 1,
    FMT_STENCIL       = 2,
    FMT_DEPTH_STENCIL = 3,
    FMT_COMPRESSED    = 4
};

const FormatInfo *nvn_format_info(uint32_t nvn_format);
bool              nvn_format_is_depth(uint32_t nvn_format);
bool              nvn_format_has_stencil(uint32_t nvn_format);
bool              nvn_format_is_srgb(uint32_t nvn_format);
bool              nvn_format_is_compressed(uint32_t nvn_format);

typedef struct TexLayout {
    uint32_t          width, height, depth, layers, levels;
    const FormatInfo *fmt;
    uint32_t          block_height_log2;  // GOBs per block (log2) for level 0
    uint32_t          block_depth_log2;
} TexLayout;

typedef struct LevelLayout {
    uint64_t offset;  // from start of layer
    uint32_t w, h, d; // texel dimensions
    uint32_t wb, hb;  // block dimensions
    uint32_t block_height_log2, block_depth_log2;
} LevelLayout;

uint32_t    tegra_default_block_height_log2(uint32_t height_in_blocks);
void        tegra_layout_init(TexLayout *t);
LevelLayout tegra_level(const TexLayout *t, uint32_t level);
uint64_t    tegra_layer_size(const TexLayout *t);
uint64_t    tegra_total_size(const TexLayout *t);

void tegra_deswizzle(const uint8_t *src, uint8_t *dst, uint32_t wb, uint32_t hb, uint32_t d,
                     uint32_t bpb, uint32_t block_height_log2, uint32_t block_depth_log2);
void tegra_swizzle(const uint8_t *src, uint8_t *dst, uint32_t wb, uint32_t hb, uint32_t d,
                   uint32_t bpb, uint32_t block_height_log2, uint32_t block_depth_log2);
void tegra_swizzle_region(const uint8_t *src, uint8_t *dst, uint32_t wb, uint32_t hb,
                          uint32_t bpb, uint32_t bh_log2, uint32_t bd_log2,
                          uint32_t x0, uint32_t y0, uint32_t z0,
                          uint32_t w, uint32_t h, uint32_t d);

// ---- Endian-safe AArch64 ABI argument/return helpers
#define NVN_A(i)        (c->x[(i)])
#define NVN_AF(i)       (v_getf32(&c->v[(i)], 0))
#define NVN_RET(v)      (c->x[0] = (uint64_t)(v))
#define NVN_RETF(f)     do { memset(c->v[0].b, 0, 16); v_putf32(&c->v[0], 0, (f)); } while (0)

// Host-object pointer stored as little-endian u64 at offset 0 of a guest NVN object
static inline uint32_t nvn_lwbrx32(const uint8_t *base, uint32_t off) {
#ifdef __WIIU__
    uint32_t val;
    __asm__("lwbrx %0, %1, %2"
            : "=r"(val)
            : "b"(base), "r"(off), "m"(*(const uint8_t (*)[4])(base + off)));
    return val;
#else
    return le_ld32(base + off);
#endif
}
static inline void *nvn_get_host_ptr(uint64_t guest_obj) {
    if (!guest_obj) return NULL;
    return (void *)(uintptr_t)g_ld64(guest_obj);
}
static inline void *nvn_get_host_ptr_c(const Cpu *c, uint64_t guest_obj) {
    if (__builtin_expect(!guest_obj, 0)) return NULL;
#if UINTPTR_MAX == 0xFFFFFFFFu
    return (void *)(uintptr_t)nvn_lwbrx32(c->mem, (uint32_t)guest_obj);
#else
    return (void *)(uintptr_t)le_ld64(c->mem + (uint32_t)guest_obj);
#endif
}
static inline void nvn_set_host_ptr(uint64_t guest_obj, const void *host_ptr) {
    if (!guest_obj) return;
    g_st64(guest_obj, (uint64_t)(uintptr_t)host_ptr);
}

#define NVN_HOST(T, guest)        ((T *)nvn_get_host_ptr((guest)))
#define NVN_HOST_C(T, c, guest)   ((T *)nvn_get_host_ptr_c((c), (guest)))
#define NVN_SET_HOST(guest, p)    nvn_set_host_ptr((guest), (p))

// Host-only texture flag for NVN window swapchain images
#define NVN_TEX_HOST_WINDOW 0x80000000u
// LINEAR (0x10) and LINEAR_RENDER_TARGET (0x40)
#define NVN_TEX_LINEAR(flags) (((flags) & 0x50u) != 0)

// ---- Core NVN host-side objects
typedef struct NvnPool {
    uint64_t storage; // guest VA
    uint64_t size;
    uint32_t flags;
} NvnPool;

struct NvnTexEntry;

typedef struct NvnTexture {
    TexLayout layout;
    uint32_t  target, format, flags, width, height, depth, levels, samples, ds_mode;
    uint8_t   swizzle[4];
    uint64_t  stride;
    uint64_t  addr;   // guest VA of texel storage
    NvnPool  *pool;
    uint64_t  pool_offset;
    void     *backend; // Gx2TexBackend*
    struct NvnTexEntry *pool_entry_head;
    uint64_t  debug_id;
    uint32_t  pool_refs;
    int32_t   tracked_idx;
    bool      format_views;
    bool      packaged_layout;
    bool      tracked;
    char      label[64];
} NvnTexture;

typedef struct NvnSamplerDesc {
    uint32_t min_filter, mag_filter, wrap[3], compare_mode, compare_func, reduction;
    float    lod_min, lod_max, lod_bias, max_aniso;
    float    border[4];
    void    *backend; // Gx2SamplerBackend*
    volatile uint32_t gen; // even/odd seqlock for thread-safe pool updates
} NvnSamplerDesc;

typedef struct NvnTextureView {
    uint32_t setmask;  // bit 0: levels, 1: layers, 2: format, 3: swizzle, 4: ds_mode, 5: target
    uint16_t base_level, num_levels, min_layer, num_layers;
    uint32_t format, target, ds_mode;
    uint8_t  swizzle[4];
} NvnTextureView; // guest layout is 0x28 bytes

// Endian-safe guest <-> host texture view helpers
static inline void nvn_read_texture_view(uint64_t ga, NvnTextureView *out) {
    memset(out, 0, sizeof *out);
    if (!ga) return;
    out->setmask    = g_ld32(ga + 0x00);
    out->base_level = g_ld16(ga + 0x04);
    out->num_levels = g_ld16(ga + 0x06);
    out->min_layer  = g_ld16(ga + 0x08);
    out->num_layers = g_ld16(ga + 0x0A);
    out->format     = g_ld32(ga + 0x0C);
    out->target     = g_ld32(ga + 0x10);
    out->ds_mode    = g_ld32(ga + 0x14);
    out->swizzle[0] = g_ld8(ga + 0x18);
    out->swizzle[1] = g_ld8(ga + 0x19);
    out->swizzle[2] = g_ld8(ga + 0x1A);
    out->swizzle[3] = g_ld8(ga + 0x1B);
}

void backend_texture_view_format(NvnTexture *tex, uint32_t format);

static inline void nvn_texture_note_view(NvnTexture *t, const NvnTextureView *v) {
    if (t && v && (v->setmask & 4u) && v->format != t->format) {
        backend_texture_view_format(t, v->format);
    }
}

typedef struct NvnTexEntry {
    NvnTexture    *tex;
    struct NvnTexEntry *tex_prev;
    struct NvnTexEntry *tex_next;
    NvnTextureView view;
    bool           has_view;
    uint32_t       dead_format;
    void          *view_cache; // lazily allocated Gx2ViewCache*
    uint32_t       view_gen;
} NvnTexEntry;

void nvn_dead_slot_sampled(const NvnTexEntry *e, uint32_t slot);

typedef struct NvnDescPool {
    uint64_t addr;
    int      count;
    void    *entries; // NvnTexEntry[] or NvnSamplerDesc[]
} NvnDescPool;

typedef struct NvnShaderStage {
    uint32_t stage;         // 0=VS, 1=FS, 2=GS, 3=TCS, 4=TES, 5=CS
    uint64_t code_addr;     // guest VA of Maxwell shader blob
    uint64_t control_addr;  // guest VA of control section
    uint32_t const_offset;  // compiler constant offset within code blob
    uint32_t const_size;    // compiler constant size
    uint64_t hash;          // FNV-1a 64-bit hash of Maxwell code+constants
    void    *backend;
} NvnShaderStage;

typedef struct NvnProgram {
    NvnShaderStage stages[6];
    uint32_t       stage_mask;
    void          *backend; // Gx2ShaderProg*
} NvnProgram;

static inline NvnProgram *nvn_bind_program(NvnProgram *cur, uint32_t *bound, NvnProgram *p, uint32_t bits) {
    if (p) {
        *bound = (*bound & ~bits) | (p->stage_mask & bits);
        return p;
    }
    *bound &= ~bits;
    return ((*bound & 1u) || (*bound & 0x20u)) ? cur : NULL;
}

typedef struct NvnWindow {
    uint64_t textures[8]; // guest NVNtexture*
    int      num, active, interval, next;
    int      crop[4];
} NvnWindow;

typedef struct NvnSync {
    volatile int      signaled;
    volatile uint32_t pending;
    volatile uint64_t seq;
    volatile uint64_t batch_seq;
} NvnSync;

// ---- Command recording (CmdRec lives in host-endian runtime segments)
typedef struct NvnCmdBuf {
    uint8_t *mem;        // current host segment pointer
    uint32_t size;       // host segment capacity
    uint32_t used;       // host segment bytes used
    uint32_t chunk_size; // guest chunk size
    uint32_t vused;      // virtual NVN encoded bytes used
    uint8_t *start;      // first CmdRec of list being recorded
    bool     recording;
    bool     segment_pending;
    uint64_t callback;   // guest out-of-memory callback VA
    uint64_t callback_data;
    uint64_t guest;      // guest NVNcommandBuffer*
    uint64_t chunk;      // guest command memory chunk VA
    int      overflow_next;
    int      overflow_slot;
    void    *cached_ov;  // cached Overflow* for current chunk (avoids mutex+hash lookup)
    uint32_t cached_ov_gen;
    uint64_t copy_row_stride;
    uint64_t copy_image_stride;
} NvnCmdBuf;

typedef struct CmdRec {
    uint32_t op, size; // size includes header, multiple of 8
    uint64_t x[7];     // x1..x7 (host-endian)
    float    f[4];     // s0..s3 (host-endian)
    uint8_t  extra[];  // payload in host-endian (except raw guest UBO data)
} CmdRec;

// Fixed payload structs inside CmdRec::extra (all host-endian)
typedef struct NvnRtRec {
    NvnTexture    *tex[8];
    NvnTextureView views[8];
    uint8_t        has_view[8];
    NvnTexture    *depth;
    NvnTextureView dview;
    uint8_t        has_dview;
} NvnRtRec;

typedef struct NvnClearTexRec {
    NvnTexture    *tex;
    NvnTextureView view;
    uint8_t        has_view;
    int32_t        region[6];
    uint32_t       color_u32[4]; // float bits or int/uint values
} NvnClearTexRec;

typedef struct NvnTexRefRec {
    NvnTexture    *tex;
    NvnTextureView view;
    uint8_t        has_view;
    int32_t        region[6];
} NvnTexRefRec;

typedef struct NvnBufRange {
    uint64_t address;
    uint64_t size;
} NvnBufRange;

typedef struct NvnMultisampleStateRec {
    uint8_t  enable;
    uint32_t samples;
    uint32_t raster_samples;
    uint8_t  a2c;
    uint8_t  a2c_dither;
    uint8_t  cov2color;
    uint8_t  cov2color_output;
    uint8_t  cov_mod_mode;
} NvnMultisampleStateRec;

enum {
    CMD_END = 0, CMD_JUMP, CMD_CALL,
    CMD_BIND_PROGRAM, CMD_BIND_BLEND, CMD_BIND_CHANNEL_MASK, CMD_BIND_COLOR, CMD_BIND_DEPTH_STENCIL,
    CMD_BIND_MULTISAMPLE, CMD_BIND_POLYGON, CMD_BIND_VERTEX_ATTRIB, CMD_BIND_VERTEX_STREAM,
    CMD_BIND_VERTEX_BUFFERS, CMD_BIND_UNIFORM_BUFFERS, CMD_BIND_STORAGE_BUFFERS, CMD_BIND_TEXTURES,
    CMD_BIND_IMAGES, CMD_SET_TEXTURE_POOL, CMD_SET_SAMPLER_POOL, CMD_SET_RENDER_TARGETS,
    CMD_SET_VIEWPORTS, CMD_SET_SCISSORS, CMD_SET_DEPTH_RANGES, CMD_SET_BLEND_COLOR, CMD_SET_STENCIL,
    CMD_SET_PRIMITIVE_RESTART, CMD_SET_ALPHA_REF, CMD_SET_DEPTH_BOUNDS, CMD_SET_POLYGON_OFFSET,
    CMD_SET_LINE_WIDTH, CMD_SET_POINT_SIZE, CMD_SET_SAMPLE_MASK, CMD_SET_RENDER_ENABLE,
    CMD_SET_RENDER_ENABLE_CONDITIONAL,
    CMD_CLEAR_COLOR, CMD_CLEAR_DEPTH_STENCIL, CMD_CLEAR_TEXTURE, CMD_CLEAR_BUFFER,
    CMD_DRAW_ARRAYS, CMD_DRAW_ELEMENTS, CMD_DRAW_ARRAYS_INDIRECT, CMD_DRAW_ELEMENTS_INDIRECT,
    CMD_DISPATCH, CMD_DISPATCH_INDIRECT,
    CMD_COPY_BUFFER_TO_BUFFER, CMD_COPY_BUFFER_TO_TEXTURE, CMD_COPY_TEXTURE_TO_BUFFER,
    CMD_COPY_TEXTURE_TO_TEXTURE, CMD_DOWNSAMPLE, CMD_UPDATE_UNIFORM_BUFFER, CMD_FENCE_SYNC, CMD_WAIT_SYNC,
    CMD_BARRIER, CMD_SIGNAL_EVENT, CMD_WAIT_EVENT, CMD_REPORT_COUNTER, CMD_REPORT_VALUE, CMD_DISCARD_COLOR,
    CMD_DISCARD_DEPTH_STENCIL, CMD_SET_COPY_STRIDES, CMD_DRAW_TEXTURE, CMD_RESOLVE_DEPTH,
    CMD_COUNT
};

// ---- NVN Proc registration & lookup (for nvn_boot.c / nvnDeviceGetProcAddress)
typedef struct NvnProcEntry {
    const char *name;
    HostFn      fn;
} NvnProcEntry;

void   nvn_register_all(void);
HostFn nvn_lookup_proc(const char *name);

// Internal proc tables exported by objects.c and cmdbuf.c
extern const NvnProcEntry g_nvn_object_procs[];
extern const size_t       g_nvn_object_proc_count;
extern const NvnProcEntry g_nvn_cmdbuf_procs[];
extern const size_t       g_nvn_cmdbuf_proc_count;

// Internal direct C entrypoints for hot NVN draw/state/RT/UBO/tex bridge HLEs (cmdbuf.c / objects.c)
void hle_nvnCommandBufferSetRenderTargets(Cpu * __restrict c);
void hle_nvnCommandBufferSetRenderEnable(Cpu * __restrict c);
void hle_nvnCommandBufferBindTexture(Cpu * __restrict c);
void hle_nvnCommandBufferBarrier(Cpu * __restrict c);
void hle_nvnCommandBufferBindUniformBuffer(Cpu * __restrict c);
void hle_nvnCommandBufferCallCommands(Cpu * __restrict c);
void hle_nvnCommandBufferBindBlendState(Cpu * __restrict c);
void hle_nvnCommandBufferBindColorState(Cpu * __restrict c);
void hle_nvnCommandBufferSetBlendColor(Cpu * __restrict c);
void hle_nvnCommandBufferBindChannelMaskState(Cpu * __restrict c);
void hle_nvnCommandBufferBindDepthStencilState(Cpu * __restrict c);
void hle_nvnCommandBufferSetStencilValueMask(Cpu * __restrict c);
void hle_nvnCommandBufferSetStencilMask(Cpu * __restrict c);
void hle_nvnCommandBufferSetStencilRef(Cpu * __restrict c);
void hle_nvnCommandBufferBindPolygonState(Cpu * __restrict c);
void hle_nvnCommandBufferSetPolygonOffsetClamp(Cpu * __restrict c);
void hle_nvnCommandBufferSetDepthClamp(Cpu * __restrict c);

void hle_nvnDeviceGetTextureHandle(Cpu * __restrict c);
void hle_nvnTextureViewSetFormat(Cpu * __restrict c);
void hle_nvnBlendStateSetDefaults(Cpu * __restrict c);
void hle_nvnBlendStateSetBlendTarget(Cpu * __restrict c);
void hle_nvnBlendStateSetBlendFunc(Cpu * __restrict c);
void hle_nvnBlendStateSetBlendEquation(Cpu * __restrict c);
void hle_nvnColorStateSetDefaults(Cpu * __restrict c);
void hle_nvnColorStateSetBlendEnable(Cpu * __restrict c);
void hle_nvnColorStateSetLogicOp(Cpu * __restrict c);
void hle_nvnChannelMaskStateSetChannelMask(Cpu * __restrict c);
void hle_nvnDepthStencilStateSetDepthTestEnable(Cpu * __restrict c);
void hle_nvnDepthStencilStateSetDepthWriteEnable(Cpu * __restrict c);
void hle_nvnDepthStencilStateSetDepthFunc(Cpu * __restrict c);
void hle_nvnDepthStencilStateSetStencilTestEnable(Cpu * __restrict c);
void hle_nvnDepthStencilStateSetStencilFunc(Cpu * __restrict c);
void hle_nvnDepthStencilStateSetStencilOp(Cpu * __restrict c);
void hle_nvnPolygonStateSetCullFace(Cpu * __restrict c);
void hle_nvnPolygonStateSetFrontFace(Cpu * __restrict c);
void hle_nvnPolygonStateSetPolygonMode(Cpu * __restrict c);
void hle_nvnPolygonStateSetPolygonOffsetEnables(Cpu * __restrict c);

// Device & window state queries
extern volatile uint32_t g_nvn_window_origin;
extern volatile uint32_t g_nvn_depth_mode;
extern volatile uint32_t g_nvn_tex_pool_write_gen;
extern volatile uint32_t g_nvn_smp_pool_write_gen;
uint32_t nvn_window_origin(void);
uint32_t nvn_depth_mode(void);
int      nvn_pool_flags_at(uint64_t addr);
int      nvn_pool_range_coherency(uint64_t start, uint64_t size);
void     nvn_sync_signal(uint64_t guest_sync);
void     nvn_sync_mark_pending(uint64_t guest_sync);
void     nvn_sync_set_seq(uint64_t guest_sync, uint64_t seq);
void     nvn_sync_set_batch_seq(uint64_t guest_sync, uint64_t batch_seq);
void     nvn_pool_lock(void);
void     nvn_pool_unlock(void);
uint64_t nvn_shader_code_hash(const uint8_t *code, size_t n);
uint64_t nvn_shader_stage_hash(const NvnShaderStage *s);
void     nvn_cmdbuf_reset_overflow(void);
void     nvn_cmdbuf_trim_overflow(uint64_t cur_done_seq, uint64_t cur_frame);
void     nvn_cmdbuf_on_submit(const uint64_t *handles, int count, uint64_t batch_seq);

extern volatile uint64_t g_nvn_presents;
extern volatile uint32_t g_nvn_frame_draws;
extern volatile uint32_t g_nvn_last_frame_draws;
extern volatile int      g_present_interval;

// ---- Renderer backend hooks (implemented in runtime/nvn/gx2/)
void     backend_init(void);
void     backend_shutdown(void);
void     backend_execute(uint64_t handle);
void     backend_execute_batch(const uint64_t *handles, int count);
void     backend_present(NvnTexture *tex, const int crop[4]);
void     backend_texture_destroyed(NvnTexture *tex);
void     backend_sampler_destroyed(void *sampler_backend);
void     backend_program_destroyed(NvnProgram *prog);
void     backend_pool_written(uint64_t addr, uint64_t size);
void     backend_sync(void);
void     backend_drain_fifo(void);
void     backend_flush(void);
uint64_t backend_fence_seq(void);
bool     backend_seq_is_done(uint64_t seq);
void     backend_wait_seq(uint64_t seq);
uint64_t backend_batch_submit_seq(void);
uint64_t backend_batch_done_seq(void);
void     backend_wait_batch_seq(uint64_t seq);
void     backend_set_swap_interval(int interval);
