// 100% Big-Endian safe NVN command buffer recording.
// Converts all guest little-endian descriptors/arrays into host-endian CmdRec records at record time,
// so gx2_replay.c replays commands at native PPC32 speed with zero per-draw byte swapping.
//
// Hot-path architecture:
// - Fast/slow split: rec_try_fast() is a zero-frame inline leaf path; cold segment overflow &
//   guest OOM callback live in noinline rec_alloc_slow() so hot recorders never spill GPRs/LR.
// - Per-NvnCmdBufEx intra-command-buffer state deduplication skips identical redundant UBO,
//   texture, VBO, program, and fixed-function state binds within the same recording (strictly
//   invalidated across BeginRecording/EndRecording, CallCommands/CopyCommands, Barrier,
//   UpdateUniformBuffer, SetRenderTargets, SetTexturePool/SetSamplerPool, WaitSync/WaitEvent,
//   DispatchCompute, and buffer-mutation commands).
#include <stdlib.h>
#include <string.h>

#ifdef __WIIU__
#include <coreinit/fastmutex.h>
#endif

#include "nvn.h"

#define A(i)            NVN_A(i)
#define RET(v)          NVN_RET(v)
#define HOST(T, g)      NVN_HOST_C(T, c, (g))
#define SET_HOST(g, p)  NVN_SET_HOST(g, p)
#define NVN_FN(name)     static void hle_##name(Cpu * __restrict c)
#define NVN_PUB_FN(name) void hle_##name(Cpu * __restrict c)

#define JUMP_RESERVE      (sizeof(CmdRec) + 8u)
#define OVERFLOW_INIT_MAX 0x800u
#define OVERFLOW_MAX      0x4000u
#ifndef CMD_NOP
#define CMD_NOP         ((uint32_t)CMD_COUNT + 1u)
#endif

#define REC_SIZE(extra)  ((uint32_t)((sizeof(CmdRec) + (extra) + 7u) & ~7u))
#define REC_VSIZE(extra) ((uint32_t)((8u + (extra) + 7u) & ~7u))

enum {
    DEDUP_PROG    = 1u << 0,
    DEDUP_COLOR   = 1u << 1,
    DEDUP_DS      = 1u << 2,
    DEDUP_POLY    = 1u << 3,
    DEDUP_CMASK   = 1u << 4,
    DEDUP_VATTRIB = 1u << 5,
    DEDUP_VSTREAM = 1u << 6,
};

#define CBX_INLINE_CALLS  16u
#define CBX_INLINE_JUMPS   8u
#define CBX_INLINE_FENCES  8u

typedef struct OvfRef {
    uint64_t origin;
    uint32_t slot;
} OvfRef;

// Private extended command buffer struct (NvnCmdBuf is only ever allocated/freed here).
typedef struct NvnCmdBufEx {
    NvnCmdBuf base;
    uint32_t  rec_draws;        // per-recording draw count summed once per submit (zero per-draw atomics!)
    struct NvnCmdBufEx *live_prev;
    struct NvnCmdBufEx *live_next;
    uint64_t  active_origin;       // origin currently backing base.mem (synchronized under s_overflow_lock)
    uint32_t  active_synced_vused; // last vused synced into active_origin->used_bytes on EndRecording
    uint32_t  prev_vused;          // vused of active_origin saved across AddCommandMemory before next overflow_seg
    uint64_t  start_origin;        // origin of current recording's CMD_NOP header (recording-thread private)
    uint32_t  start_slot;          // slot of current recording's CMD_NOP header (recording-thread private)
    uint64_t  pinned_start_origin; // cross-origin start_origin pinned under s_overflow_lock until EndRecording
    uint32_t  pinned_start_slot;
    // Per-recording sidecar scratch for O(1) submit stamping (recording-thread private; zero locks!)
    uint32_t  rec_calls_n,  rec_calls_cap;
    uint32_t  rec_jumps_n,  rec_jumps_cap;
    uint32_t  rec_fences_n, rec_fences_cap;
    uint8_t   rec_meta_oom;
    uint64_t *rec_calls_ext;
    OvfRef   *rec_jumps_ext;
    uint64_t *rec_fences_ext;
    uint64_t  rec_calls_inline[CBX_INLINE_CALLS];
    OvfRef    rec_jumps_inline[CBX_INLINE_JUMPS];
    uint64_t  rec_fences_inline[CBX_INLINE_FENCES];
    // Compact intra-command-buffer state-bind dedup cache
    uint32_t  ubo_valid[2];     // VS(0), FS(1) bitmask for UBO slots 0..15
    uint32_t  tex_valid[2];     // VS(0), FS(1) bitmask for texture slots 0..31
    uint32_t  vbo_valid;        // bitmask for VBO slots 0..15
    uint32_t  blend_valid;      // bitmask for blend targets 0..7
    uint32_t  ff_valid;         // DEDUP_* bitmask
    uint32_t  ubo_addr[2][16];  // compact 32-bit guest VA (upper32 == 0)
    uint32_t  ubo_size[2][16];
    uint32_t  vbo_addr[16];
    uint32_t  vbo_size[16];
    uint64_t  tex_handle[2][32];
    uint64_t  last_prog;
    uint64_t  last_prog_stages;
    uint64_t  last_blend[8];
    uint64_t  last_ds;
    uint32_t  last_color;
    uint32_t  last_poly;
    uint32_t  last_cmask;
    uint32_t  last_nattrib;
    uint32_t  last_attribs[16];
    uint32_t  last_nstream;
    uint32_t  last_streams[32];
} NvnCmdBufEx;

static inline void dedup_reset(NvnCmdBufEx * __restrict cbx) {
    if (!cbx) return;
    cbx->ubo_valid[0] = 0u;
    cbx->ubo_valid[1] = 0u;
    cbx->tex_valid[0] = 0u;
    cbx->tex_valid[1] = 0u;
    cbx->vbo_valid    = 0u;
    cbx->blend_valid  = 0u;
    cbx->ff_valid     = 0u;
}

// Fast host-pointer fetch using c->mem directly (avoids global g_guest_base load; single lwbrx on PPC32).
static inline NvnCmdBufEx *cbx_of_c(const Cpu * __restrict c) {
    uint64_t guest = c->x[0];
    if (__builtin_expect(guest == 0ull, 0)) return NULL;
#if UINTPTR_MAX == 0xFFFFFFFFu
    return (NvnCmdBufEx *)(uintptr_t)nvn_lwbrx32(c->mem, (uint32_t)guest);
#else
    return (NvnCmdBufEx *)(uintptr_t)le_ld64(c->mem + (uint32_t)guest);
#endif
}

static inline NvnCmdBuf *cb_of_c(const Cpu * __restrict c, uint64_t guest) {
    return NVN_HOST_C(NvnCmdBuf, c, guest);
}

static inline void ppc_atomic_add_u32(volatile uint32_t *ptr, uint32_t val) {
#ifdef __WIIU__
    uint32_t tmp;
    __asm__ __volatile__(
        "lwsync\n"
        "1: lwarx  %0, 0, %2\n"
        "   add    %0, %0, %3\n"
        "   stwcx. %0, 0, %2\n"
        "   bne-   1b\n"
        : "=&r"(tmp), "+m"(*ptr)
        : "r"(ptr), "r"(val)
        : "cc", "memory");
#else
    __atomic_add_fetch(ptr, val, __ATOMIC_RELAXED);
#endif
}

static inline void note_draw(NvnCmdBufEx * __restrict cbx) {
    cbx->rec_draws++;
}

// Copy 64-bit guest register slots into CmdRec using 2 volatile GPRs at a time on PPC32
// so GCC never hoists 4-8 loads simultaneously and never spills r26..r31 or clobbers LR.
static inline __attribute__((always_inline)) void copy_u64_words(
    uint32_t * __restrict dst, const uint32_t * __restrict src, uint32_t n_u64) {
#ifdef __WIIU__
    __asm__ __volatile__("" ::: "memory");
    for (uint32_t k = 0; k < n_u64; k++) {
        uint32_t hi = src[k * 2u + 0u];
        uint32_t lo = src[k * 2u + 1u];
        dst[k * 2u + 0u] = hi;
        dst[k * 2u + 1u] = lo;
        __asm__ __volatile__("" ::: "memory");
    }
#else
    memcpy(dst, src, (size_t)n_u64 * 8u);
#endif
}

static CmdRec *raw_rec_zero(uint8_t *at, uint32_t op, uint32_t size) {
    CmdRec *r = (CmdRec *)at;
    memset(r, 0, sizeof *r);
    r->op   = op;
    r->size = size;
    return r;
}

// Per-chunk 3-slot ring-buffered host overflow segments keyed by guest chunk VA
// with monotonic Core 0 batch-completion fencing stamped accurately on submit so Core 1
// never stalls behind Core 0 replay, never overwrites in-flight CmdRecs, and bounds MEM2.
#define OVERFLOW_SLOTS 3
typedef struct Overflow {
    uint64_t         origin;
    uint32_t         slot;
    uint32_t         used_bytes;      // max virtual NVN bytes recorded in this chunk (for exact overlap check)
    uint64_t         alloc_seq;       // monotonic sequence bumped on each idx==0 use of this origin
    uint64_t         last_used_frame;
    uint64_t         overwritten_seq; // batch_submit_seq snapshot when a newer chunk overlapped this one
    uint64_t         slot_busy_seq[OVERFLOW_SLOTS];
    uint32_t         slot_bytes[OVERFLOW_SLOTS];
    int              n[OVERFLOW_SLOTS], cap[OVERFLOW_SLOTS];
    uint8_t        **segs[OVERFLOW_SLOTS];
    uint32_t        *sizes[OVERFLOW_SLOTS];
    // Per-slot sidecar arena for command lists spilling beyond 4 inline CALL/JUMP/FENCE refs.
    // Owned strictly by (Overflow*, slot): reset on slot reuse (idx==0), freed on overflow_free_slot().
    uint64_t        *meta_calls[OVERFLOW_SLOTS];
    uint32_t         meta_calls_n[OVERFLOW_SLOTS], meta_calls_cap[OVERFLOW_SLOTS];
    OvfRef          *meta_jumps[OVERFLOW_SLOTS];
    uint32_t         meta_jumps_n[OVERFLOW_SLOTS], meta_jumps_cap[OVERFLOW_SLOTS];
    uint64_t        *meta_fences[OVERFLOW_SLOTS];
    uint32_t         meta_fences_n[OVERFLOW_SLOTS], meta_fences_cap[OVERFLOW_SLOTS];
    uint8_t          ever_submitted;  // 1 if ever submitted via nvnQueueSubmitCommands
    uint8_t          overwritten;     // 1 if a newer Overflow overlapped [origin, origin+used_bytes)
    uint8_t          pinned_slots;    // transient scratch mask during nvn_cmdbuf_trim_overflow()
    struct Overflow *next;
} Overflow;

#define OVERFLOW_BUCKETS      1024u
#define OVERFLOW_TRIM_ARR_CAP 8192u
static Overflow   *s_overflow_tab[OVERFLOW_BUCKETS];
static Overflow   *s_trim_arr[OVERFLOW_TRIM_ARR_CAP];
static NvnCmdBufEx *s_live_cbs = NULL;
#ifdef __WIIU__
static OSFastMutex s_overflow_lock;
static bool        s_overflow_lock_inited = false;
#else
static WiiuMutex  *s_overflow_lock = NULL;
#endif
static uint32_t   s_overflow_gen         = 1u;
static uint32_t   s_overflow_total_bytes = 0u;
static uint64_t   s_overflow_cur_frame   = 0ull;
static uint64_t   s_overflow_alloc_seq   = 0ull;
static uint64_t   s_submit_stamp_gen     = 0ull;

static inline void overflow_lock_init(void) {
#ifdef __WIIU__
    if (!s_overflow_lock_inited) {
        OSFastMutex_Init(&s_overflow_lock, "nvn_ovf");
        s_overflow_lock_inited = true;
    }
#else
    if (!s_overflow_lock) s_overflow_lock = wiiu_mutex_create();
#endif
}

static inline bool overflow_lock_ready(void) {
#ifdef __WIIU__
    return s_overflow_lock_inited;
#else
    return s_overflow_lock != NULL;
#endif
}

static inline void overflow_lock(void) {
    overflow_lock_init();
#ifdef __WIIU__
    OSFastMutex_Lock(&s_overflow_lock);
#else
    wiiu_mutex_lock(s_overflow_lock);
#endif
}

static inline void overflow_unlock(void) {
#ifdef __WIIU__
    if (s_overflow_lock_inited) OSFastMutex_Unlock(&s_overflow_lock);
#else
    if (s_overflow_lock) wiiu_mutex_unlock(s_overflow_lock);
#endif
}

static inline uint64_t overflow_cur_frame_locked(void) {
    uint64_t f = (uint64_t)(uint32_t)g_nvn_presents;
    if (s_overflow_cur_frame > f) f = s_overflow_cur_frame;
    return f;
}

static void overflow_free_slot(Overflow *o, int s) {
    for (int k = 0; k < o->n[s]; k++) free(o->segs[s][k]);
    free(o->segs[s]);
    free(o->sizes[s]);
    o->segs[s]  = NULL;
    o->sizes[s] = NULL;
    o->n[s]     = 0;
    o->cap[s]   = 0;
    free(o->meta_calls[s]);
    free(o->meta_jumps[s]);
    free(o->meta_fences[s]);
    o->meta_calls[s]     = NULL;
    o->meta_jumps[s]     = NULL;
    o->meta_fences[s]    = NULL;
    o->meta_calls_n[s]   = 0u;
    o->meta_calls_cap[s] = 0u;
    o->meta_jumps_n[s]   = 0u;
    o->meta_jumps_cap[s] = 0u;
    o->meta_fences_n[s]  = 0u;
    o->meta_fences_cap[s] = 0u;
    uint32_t sb = o->slot_bytes[s];
    o->slot_bytes[s] = 0u;
    s_overflow_total_bytes = (s_overflow_total_bytes >= sb) ? (s_overflow_total_bytes - sb) : 0u;
}

static void overflow_free_node(Overflow *o) {
    for (int s = 0; s < OVERFLOW_SLOTS; s++) {
        overflow_free_slot(o, s);
    }
    free(o);
}

void nvn_cmdbuf_reset_overflow(void) {
    overflow_lock();
    s_overflow_gen++;
    for (uint32_t i = 0; i < OVERFLOW_BUCKETS; i++) {
        for (Overflow *o = s_overflow_tab[i], *next; o; o = next) {
            next = o->next;
            overflow_free_node(o);
        }
        s_overflow_tab[i] = NULL;
    }
    for (NvnCmdBufEx *cbx = s_live_cbs; cbx; cbx = cbx->live_next) {
        cbx->active_origin       = 0ull;
        cbx->active_synced_vused = 0u;
        cbx->pinned_start_origin = 0ull;
        cbx->prev_vused          = 0u;
    }
    s_overflow_total_bytes = 0u;
    overflow_unlock();
}

void nvn_cmdbuf_free_overflow_range(uint64_t base, uint64_t size) {
    if (!base || !size || !overflow_lock_ready()) return;
    uint64_t end = base + size;
    overflow_lock();
    bool freed_any = false;
    for (uint32_t i = 0; i < OVERFLOW_BUCKETS; i++) {
        Overflow **pp = &s_overflow_tab[i];
        while (*pp) {
            Overflow *o = *pp;
            if (o->origin >= base && o->origin < end) {
                *pp = o->next;
                overflow_free_node(o);
                freed_any = true;
            } else {
                pp = &o->next;
            }
        }
    }
    if (freed_any) {
        for (NvnCmdBufEx *cbx = s_live_cbs; cbx; cbx = cbx->live_next) {
            if (cbx->active_origin >= base && cbx->active_origin < end) {
                cbx->active_origin       = 0ull;
                cbx->active_synced_vused = 0u;
                cbx->prev_vused          = 0u;
            }
            if (cbx->pinned_start_origin >= base && cbx->pinned_start_origin < end) {
                cbx->pinned_start_origin = 0ull;
            }
        }
        s_overflow_gen++;
    }
    overflow_unlock();
}

static int ov_ptr_cmp_origin(const void *a, const void *b) {
    const Overflow *oa = *(const Overflow * const *)a;
    const Overflow *ob = *(const Overflow * const *)b;
    if (oa->origin < ob->origin) return -1;
    if (oa->origin > ob->origin) return  1;
    return 0;
}

void nvn_cmdbuf_trim_overflow(uint64_t cur_done_seq, uint64_t cur_frame) {
    if (!overflow_lock_ready()) return;
    overflow_lock();
    if (cur_frame > s_overflow_cur_frame) {
        s_overflow_cur_frame = cur_frame;
    }
    if (s_overflow_total_bytes == 0u) {
        overflow_unlock();
        return;
    }

    // Pin all Overflow nodes currently referenced by live NvnCmdBufEx objects
    // (protects Core 1 rec_try_fast() direct writes into cb->mem) and sync their vused.
    for (NvnCmdBufEx *cbx = s_live_cbs; cbx; cbx = cbx->live_next) {
        uint64_t aorig = cbx->active_origin;
        if (aorig != 0ull) {
            Overflow *po = s_overflow_tab[(aorig >> 4) & (OVERFLOW_BUCKETS - 1u)];
            while (po && po->origin != aorig) po = po->next;
            if (po) {
                po->pinned_slots |= 0x80u;
                int csl = cbx->base.overflow_slot;
                if (csl >= 0 && csl < OVERFLOW_SLOTS) {
                    po->pinned_slots |= (uint8_t)(1u << csl);
                }
                uint32_t vu = cbx->base.vused ? cbx->base.vused : cbx->prev_vused;
                if (vu > po->used_bytes) po->used_bytes = vu;
            }
        }
        uint64_t sorig = cbx->pinned_start_origin;
        if (sorig != 0ull && sorig != aorig) {
            Overflow *so = s_overflow_tab[(sorig >> 4) & (OVERFLOW_BUCKETS - 1u)];
            while (so && so->origin != sorig) so = so->next;
            if (so) {
                so->pinned_slots |= 0x80u;
                uint32_t ssl = cbx->pinned_start_slot;
                if (ssl < OVERFLOW_SLOTS) {
                    so->pinned_slots |= (uint8_t)(1u << ssl);
                }
            }
        }
    }

    // Detect ring-overwritten Overflow nodes (guest VA [origin, origin+used_bytes) overlapped
    // by a newer chunk with higher alloc_seq) while preserving non-overlapping static display lists.
    uint32_t n_nodes = 0u;
    for (uint32_t i = 0; i < OVERFLOW_BUCKETS; i++) {
        for (Overflow *o = s_overflow_tab[i]; o; o = o->next) {
            if (n_nodes < OVERFLOW_TRIM_ARR_CAP) {
                s_trim_arr[n_nodes++] = o;
            }
        }
    }
    if (n_nodes >= 2u) {
        qsort(s_trim_arr, n_nodes, sizeof(s_trim_arr[0]), ov_ptr_cmp_origin);
        uint64_t cur_sub = backend_batch_submit_seq();
        for (uint32_t i = 0; i < n_nodes; i++) {
            Overflow *oi = s_trim_arr[i];
            uint32_t  ui = oi->used_bytes ? oi->used_bytes : 8u;
            uint64_t  hi = oi->origin + (uint64_t)ui;
            for (uint32_t j = i + 1u; j < n_nodes; j++) {
                Overflow *oj = s_trim_arr[j];
                if (oj->origin >= hi) break;
                if (oi->alloc_seq < oj->alloc_seq) {
                    if (!oi->overwritten) {
                        oi->overwritten     = 1u;
                        oi->overwritten_seq = cur_sub;
                    }
                } else if (oj->alloc_seq < oi->alloc_seq) {
                    if (!oj->overwritten) {
                        oj->overwritten     = 1u;
                        oj->overwritten_seq = cur_sub;
                    }
                }
            }
        }
    }

    bool     freed_any     = false;
    uint32_t bytes_before  = s_overflow_total_bytes;
    uint32_t nodes_freed   = 0u;
    uint32_t slots_trimmed = 0u;

    for (uint32_t i = 0; i < OVERFLOW_BUCKETS; i++) {
        Overflow **pp = &s_overflow_tab[i];
        while (*pp) {
            Overflow *o = *pp;
            uint8_t pmask = o->pinned_slots;
            o->pinned_slots = 0u;
            bool pinned = (pmask != 0u);

            bool all_retired = true;
            for (int s = 0; s < OVERFLOW_SLOTS; s++) {
                if (o->slot_busy_seq[s] > cur_done_seq) {
                    all_retired = false;
                    break;
                }
            }

            bool can_reap_node = false;
            // A retired submit is NOT the end of a display list's lifetime: NVN lets
            // callers retain its handle and submit it again after arbitrarily many frames.
            // Only a newer recording overlapping its guest command memory invalidates it.
            if (!pinned && all_retired && cur_frame > o->last_used_frame + 4u &&
                o->overwritten && o->overwritten_seq <= cur_done_seq) {
                can_reap_node = true;
            }

            if (can_reap_node) {
                *pp = o->next;
                overflow_free_node(o);
                freed_any = true;
                nodes_freed++;
                continue;
            }

            // Non-current retired slot trimming:
            // - Overwritten nodes with total > 4 MiB can trim any retired non-current slot.
            // - Live multi-slot nodes where o->slot already holds a newer recording (o->n[o->slot] > 0)
            //   have superseded older slots s != o->slot at the same guest origin VA; trim those
            //   retired non-current slots once idle > 8 frames or total overflow > 4 MiB.
            bool can_trim_noncurrent =
                (o->overwritten && o->overwritten_seq <= cur_done_seq &&
                 s_overflow_total_bytes > (4u * 1024u * 1024u)) ||
                (o->slot < OVERFLOW_SLOTS && o->n[o->slot] > 0 &&
                 (cur_frame > o->last_used_frame + 8u || s_overflow_total_bytes > (4u << 20)));
            if (can_trim_noncurrent) {
                for (int s = 0; s < OVERFLOW_SLOTS; s++) {
                    if ((uint32_t)s != o->slot &&
                        (pmask & (uint8_t)(1u << s)) == 0u &&
                        o->n[s] > 0 &&
                        o->slot_busy_seq[s] <= cur_done_seq) {
                        overflow_free_slot(o, s);
                        slots_trimmed++;
                    }
                }
            }

            pp = &o->next;
        }
    }

    if (freed_any) {
        s_overflow_gen++;
    }
    uint32_t bytes_after = s_overflow_total_bytes;
    overflow_unlock();

    if (bytes_before > bytes_after) {
        uint32_t reclaimed = bytes_before - bytes_after;
        static uint32_t s_trim_logs = 0u;
        if (s_trim_logs < 8u || reclaimed >= (512u * 1024u)) {
            s_trim_logs++;
            LOG("[nvn] cmdbuf overflow trim: freed %u nodes, %u slots (-%u KiB, now %u KiB)\n",
                (unsigned)nodes_freed, (unsigned)slots_trimmed,
                (unsigned)(reclaimed >> 10), (unsigned)(bytes_after >> 10));
        }
    }
}

// A submitted list owns every segment reached through CALL and JUMP until replay retires.
// Record-time sidecar metadata stored in the CMD_NOP header (inline for <=4 total
// CALL/cross-origin JUMP/FENCE entries, or in the owning (Overflow*, slot) arena for
// larger lists) makes nvn_cmdbuf_on_submit() O(1) per segment/CALL/FENCE instead of
// scanning every draw/bind command in the byte stream.
//
// CMD_NOP header sidecar layout (fits in existing 80-byte CmdRec without changing size):
//   x[0]: start origin (guest chunk VA)
//   x[1]: start slot (0..OVERFLOW_SLOTS-1)
//   x[6]: last_stamp_gen (updated under s_overflow_lock for O(1) DAG/cycle dedup)
//   f[0]: uint32_t rec_draws (memcpy)
//   f[1]: uint32_t meta_tag (memcpy):
//           0                             -> legacy/synthetic list (fallback stream walk)
//           CMD_META_INLINE_MAGIC|counts  -> inline in x[2..5], f[2] (<=4 total entries)
//           CMD_META_EXT_MAGIC            -> slice in owner->meta_*[slot], off/cnt in x[2..4]
//   f[2]: uint32_t jump_slots_packed (2 bits per inline cross-origin jump, up to 4)
//   f[3]: uint32_t last_stamp_depth  (minimum depth already fully stamped for x[6])
#define CMD_META_MAGIC_MASK    0xFFFF0000u
#define CMD_META_INLINE_MAGIC  0xA5C10000u
#define CMD_META_EXT_MAGIC     0xA5C20000u
#define CMD_META_MAX_INLINE    4u

#define SUBMIT_WALK_MAX_RECORDS 1000000u
#define SUBMIT_WALK_MAX_DEPTH   8u

typedef struct SubmitWalk {
    uint64_t seq, frame, stamp_gen;
    uint32_t records;
    uint64_t path[SUBMIT_WALK_MAX_DEPTH + 1u];
} SubmitWalk;

static inline Overflow *overflow_find_origin_locked(uint64_t origin) {
    Overflow *o = s_overflow_tab[(origin >> 4) & (OVERFLOW_BUCKETS - 1u)];
    while (o && o->origin != origin) o = o->next;
    return o;
}

static inline void overflow_stamp_slot_locked(Overflow *o, uint32_t slot, const SubmitWalk *w) {
    o->ever_submitted = 1u;
    o->last_used_frame = w->frame;
    if (o->slot_busy_seq[slot] < w->seq) o->slot_busy_seq[slot] = w->seq;
}

static Overflow *overflow_header_owner_locked(const CmdRec *hdr, uint32_t *slot) {
    if (hdr->op != CMD_NOP || !hdr->x[0] || hdr->x[1] >= OVERFLOW_SLOTS) return NULL;
    Overflow *o = overflow_find_origin_locked(hdr->x[0]);
    if (o) *slot = (uint32_t)hdr->x[1];
    return o;
}

static bool overflow_segment_bounds_locked(const Overflow *o, uint32_t slot,
                                           const uint8_t *p, size_t bytes,
                                           uintptr_t *out_lo, uintptr_t *out_hi) {
    uintptr_t addr = (uintptr_t)p;
    for (int i = 0; i < o->n[slot]; i++) {
        uintptr_t base = (uintptr_t)o->segs[slot][i];
        size_t size = o->sizes[slot][i];
        if (addr >= base && bytes <= size && addr - base <= size - bytes) {
            if (out_lo) *out_lo = base;
            if (out_hi) *out_hi = base + size;
            return true;
        }
    }
    return false;
}

// Slow-path helper for legacy/synthetic lists without record-time sidecar metadata.
static Overflow *overflow_segment_owner_locked(const uint8_t *p, uint32_t *slot) {
    for (uint32_t b = 0u; b < OVERFLOW_BUCKETS; b++) {
        for (Overflow *o = s_overflow_tab[b]; o; o = o->next) {
            for (uint32_t sl = 0u; sl < OVERFLOW_SLOTS; sl++) {
                if (overflow_segment_bounds_locked(o, sl, p, sizeof(CmdRec), NULL, NULL)) {
                    *slot = sl;
                    return o;
                }
            }
        }
    }
    return NULL;
}

static void overflow_stamp_list_locked(uint64_t handle, uint32_t depth, SubmitWalk *w);

// Legacy full-stream fallback for synthetic/unfinalized lists whose CMD_NOP header has tag == 0.
static __attribute__((noinline)) void overflow_stamp_list_slow_locked(
    uint64_t handle, uint32_t depth, SubmitWalk *w) {
    const uint8_t *p = (const uint8_t *)(uintptr_t)handle;
    uint32_t slot = 0u;
    Overflow *owner = overflow_header_owner_locked((const CmdRec *)p, &slot);
    uintptr_t seg_lo = 0u, seg_hi = 0u;
    uint32_t prev_op = 0xffffffffu;
    if (owner) overflow_segment_bounds_locked(owner, slot, p, sizeof(CmdRec), &seg_lo, &seg_hi);
    for (;;) {
        if (!p) return;
        if (++w->records > SUBMIT_WALK_MAX_RECORDS) {
            FATAL("nvn: cyclic or oversized submitted command graph");
        }
        uintptr_t addr = (uintptr_t)p;
        if (addr < seg_lo || addr >= seg_hi || seg_hi - addr < sizeof(CmdRec)) {
            uint64_t prev_origin = owner ? owner->origin : 0ull;
            owner = overflow_segment_owner_locked(p, &slot);
            if (!owner || !overflow_segment_bounds_locked(owner, slot, p, sizeof(CmdRec), &seg_lo, &seg_hi)) {
                // Never dereference the unknown target merely to print its opcode.
                FATAL("nvn: submitted command segment has no live owner handle=%llx p=%p depth=%u "
                      "prev_origin=%llx prev_op=%u seq=%llu records=%u",
                    (unsigned long long)handle, (const void *)p, depth,
                    (unsigned long long)prev_origin, prev_op,
                    (unsigned long long)w->seq, w->records);
            }
            overflow_stamp_slot_locked(owner, slot, w);
        } else if (w->records == 1u || p == (const uint8_t *)(uintptr_t)handle) {
            overflow_stamp_slot_locked(owner, slot, w);
        }
        const CmdRec *r = (const CmdRec *)p;
        prev_op = r->op;
        if (r->op == CMD_END) return;
        if (r->op == CMD_JUMP) {
            p = (const uint8_t *)(uintptr_t)r->x[0];
            continue;
        }
        if (r->size < sizeof(CmdRec) || (size_t)r->size > seg_hi - addr) {
            FATAL("nvn: malformed submitted command record (op=%u size=%u)", r->op, r->size);
        }
        if (r->op == CMD_CALL) {
            uint64_t count = r->x[0];
            if (count > (r->size - sizeof(CmdRec)) / sizeof(uint64_t)) {
                FATAL("nvn: malformed CALL payload");
            }
            const uint64_t *handles = (const uint64_t *)r->extra;
            for (uint32_t i = 0u; i < (uint32_t)count; i++) {
                overflow_stamp_list_locked(handles[i], depth + 1u, w);
            }
        } else if (r->op == CMD_FENCE_SYNC) {
            nvn_sync_set_batch_seq(r->x[0], w->seq);
        }
        p += r->size;
    }
}

static void overflow_stamp_list_locked(uint64_t handle, uint32_t depth, SubmitWalk *w) {
    if (!handle || depth > SUBMIT_WALK_MAX_DEPTH) return; // same depth bound as replay_list
    for (uint32_t i = 0u; i < depth; i++) if (w->path[i] == handle) return;
    w->path[depth] = handle;

    CmdRec *hdr = (CmdRec *)(uintptr_t)handle;
    if (__builtin_expect(hdr->op == CMD_NOP, 1)) {
        uint32_t tag = 0u;
        memcpy(&tag, &hdr->f[1], 4u);
        uint32_t magic = tag & CMD_META_MAGIC_MASK;
        if (__builtin_expect(magic == CMD_META_INLINE_MAGIC || magic == CMD_META_EXT_MAGIC, 1)) {
            uint32_t prev_depth = 0u;
            memcpy(&prev_depth, &hdr->f[3], 4u);
            if (hdr->x[6] == w->stamp_gen && prev_depth <= depth) {
                return; // O(1) DAG/cycle dedup: already stamped for this submit at <= depth
            }
            uint32_t slot = 0u;
            Overflow *owner = overflow_header_owner_locked(hdr, &slot);
            if (__builtin_expect(!owner || owner->n[slot] <= 0, 0)) {
                FATAL("nvn: submitted command segment has no live owner handle=%llx origin=%llx slot=%u seq=%llu",
                    (unsigned long long)handle, (unsigned long long)hdr->x[0], slot,
                    (unsigned long long)w->seq);
            }
            overflow_stamp_slot_locked(owner, slot, w);
            hdr->x[6] = w->stamp_gen;
            memcpy(&hdr->f[3], &depth, 4u);

            if (__builtin_expect(magic == CMD_META_INLINE_MAGIC, 1)) {
                uint32_t n_calls  = (tag >> 0) & 0xFu;
                uint32_t n_jumps  = (tag >> 4) & 0xFu;
                uint32_t n_fences = (tag >> 8) & 0xFu;
                if (__builtin_expect((n_calls | n_jumps | n_fences) == 0u, 1)) {
                    return; // O(1) leaf display list fast exit (zero command scan!)
                }
                if (n_calls + n_jumps + n_fences > CMD_META_MAX_INLINE) {
                    FATAL("nvn: malformed inline cmdbuf metadata (tag=%08x)", tag);
                }
                if (n_jumps > 0u) {
                    uint32_t jslots = 0u;
                    memcpy(&jslots, &hdr->f[2], 4u);
                    uint32_t jidx = 2u + n_calls;
                    for (uint32_t i = 0u; i < n_jumps; i++) {
                        uint64_t jorig = hdr->x[jidx + i];
                        uint32_t jsl   = (jslots >> (i * 2u)) & 3u;
                        Overflow *jo   = overflow_find_origin_locked(jorig);
                        if (__builtin_expect(!jo || jsl >= OVERFLOW_SLOTS || jo->n[jsl] <= 0, 0)) {
                            FATAL("nvn: submitted cross-origin JUMP has no live owner handle=%llx origin=%llx slot=%u seq=%llu",
                                (unsigned long long)handle, (unsigned long long)jorig, jsl,
                                (unsigned long long)w->seq);
                        }
                        overflow_stamp_slot_locked(jo, jsl, w);
                    }
                }
                if (n_fences > 0u) {
                    uint32_t fidx = 2u + n_calls + n_jumps;
                    for (uint32_t i = 0u; i < n_fences; i++) {
                        nvn_sync_set_batch_seq(hdr->x[fidx + i], w->seq);
                    }
                }
                for (uint32_t i = 0u; i < n_calls; i++) {
                    overflow_stamp_list_locked(hdr->x[2u + i], depth + 1u, w);
                }
                return;
            }

            // External arena mode (CMD_META_EXT_MAGIC)
            uint32_t calls_off  = (uint32_t)(hdr->x[2] >> 32);
            uint32_t calls_cnt  = (uint32_t)hdr->x[2];
            uint32_t jumps_off  = (uint32_t)(hdr->x[3] >> 32);
            uint32_t jumps_cnt  = (uint32_t)hdr->x[3];
            uint32_t fences_off = (uint32_t)(hdr->x[4] >> 32);
            uint32_t fences_cnt = (uint32_t)hdr->x[4];

            if (jumps_cnt > 0u) {
                if (jumps_off > owner->meta_jumps_n[slot] ||
                    jumps_cnt > owner->meta_jumps_n[slot] - jumps_off) {
                    FATAL("nvn: malformed external JUMP metadata");
                }
                const OvfRef *jr = owner->meta_jumps[slot] + jumps_off;
                for (uint32_t i = 0u; i < jumps_cnt; i++) {
                    Overflow *jo = overflow_find_origin_locked(jr[i].origin);
                    uint32_t jsl = jr[i].slot;
                    if (__builtin_expect(!jo || jsl >= OVERFLOW_SLOTS || jo->n[jsl] <= 0, 0)) {
                        FATAL("nvn: submitted cross-origin JUMP has no live owner handle=%llx origin=%llx slot=%u seq=%llu",
                            (unsigned long long)handle, (unsigned long long)jr[i].origin, jsl,
                            (unsigned long long)w->seq);
                    }
                    overflow_stamp_slot_locked(jo, jsl, w);
                }
            }
            if (fences_cnt > 0u) {
                if (fences_off > owner->meta_fences_n[slot] ||
                    fences_cnt > owner->meta_fences_n[slot] - fences_off) {
                    FATAL("nvn: malformed external FENCE metadata");
                }
                const uint64_t *fr = owner->meta_fences[slot] + fences_off;
                for (uint32_t i = 0u; i < fences_cnt; i++) {
                    nvn_sync_set_batch_seq(fr[i], w->seq);
                }
            }
            if (calls_cnt > 0u) {
                if (calls_off > owner->meta_calls_n[slot] ||
                    calls_cnt > owner->meta_calls_n[slot] - calls_off) {
                    FATAL("nvn: malformed external CALL metadata");
                }
                const uint64_t *cr = owner->meta_calls[slot] + calls_off;
                for (uint32_t i = 0u; i < calls_cnt; i++) {
                    overflow_stamp_list_locked(cr[i], depth + 1u, w);
                }
            }
            return;
        }
    }

    overflow_stamp_list_slow_locked(handle, depth, w);
}

void nvn_cmdbuf_on_submit(const uint64_t *handles, int count, uint64_t batch_seq) {
    if (!handles || count <= 0 || !batch_seq) return;
    uint32_t batch_draws = 0u;
    for (int i = 0; i < count; i++) {
        if (!handles[i]) continue;
        const CmdRec *hdr = (const CmdRec *)(uintptr_t)handles[i];
        if (hdr->op == CMD_NOP) {
            uint32_t d = 0u;
            memcpy(&d, &hdr->f[0], 4u);
            batch_draws += d;
        }
    }
    if (batch_draws > 0u) ppc_atomic_add_u32(&g_nvn_frame_draws, batch_draws);
    if (!overflow_lock_ready()) return;
    overflow_lock();
    uint64_t stamp_gen = ++s_submit_stamp_gen;
    SubmitWalk walk = {
        .seq       = batch_seq,
        .frame     = overflow_cur_frame_locked(),
        .stamp_gen = stamp_gen,
        .records   = 0u,
    };
    for (int i = 0; i < count; i++) overflow_stamp_list_locked(handles[i], 0u, &walk);
    overflow_unlock();
}

// ================================================================== record-time sidecar helpers
static __attribute__((noinline)) void rec_note_call_slow(NvnCmdBufEx *cbx, uint64_t h) {
    uint32_t n = cbx->rec_calls_n;
    if (!cbx->rec_calls_ext) {
        uint32_t ncap = CBX_INLINE_CALLS * 2u;
        uint64_t *p = (uint64_t *)malloc((size_t)ncap * sizeof(uint64_t));
        if (!p) { cbx->rec_meta_oom = 1u; return; }
        if (n > 0u) memcpy(p, cbx->rec_calls_inline, (size_t)n * sizeof(uint64_t));
        cbx->rec_calls_ext = p;
        cbx->rec_calls_cap = ncap;
    }
    if (n > 0u && cbx->rec_calls_ext[n - 1u] == h) return;
    if (n == cbx->rec_calls_cap) {
        uint32_t ncap = cbx->rec_calls_cap * 2u;
        uint64_t *p = (uint64_t *)realloc(cbx->rec_calls_ext, (size_t)ncap * sizeof(uint64_t));
        if (!p) { cbx->rec_meta_oom = 1u; return; }
        cbx->rec_calls_ext = p;
        cbx->rec_calls_cap = ncap;
    }
    cbx->rec_calls_ext[n] = h;
    cbx->rec_calls_n = n + 1u;
}

static inline void rec_note_call(NvnCmdBufEx * __restrict cbx, uint64_t h) {
    if (__builtin_expect(!h || !cbx->base.recording, 0)) return;
    uint32_t n = cbx->rec_calls_n;
    if (__builtin_expect(cbx->rec_calls_ext == NULL && n < CBX_INLINE_CALLS, 1)) {
        if (n > 0u && cbx->rec_calls_inline[n - 1u] == h) return;
        cbx->rec_calls_inline[n] = h;
        cbx->rec_calls_n = n + 1u;
        return;
    }
    rec_note_call_slow(cbx, h);
}

static __attribute__((noinline)) void rec_note_jump(NvnCmdBufEx *cbx, uint64_t origin, uint32_t slot) {
    if (!origin || slot >= OVERFLOW_SLOTS) return;
    uint32_t n = cbx->rec_jumps_n;
    OvfRef *arr = cbx->rec_jumps_ext ? cbx->rec_jumps_ext : cbx->rec_jumps_inline;
    for (uint32_t i = 0u; i < n; i++) {
        if (arr[i].origin == origin && arr[i].slot == slot) return;
    }
    if (!cbx->rec_jumps_ext && n < CBX_INLINE_JUMPS) {
        cbx->rec_jumps_inline[n].origin = origin;
        cbx->rec_jumps_inline[n].slot   = slot;
        cbx->rec_jumps_n = n + 1u;
        return;
    }
    if (!cbx->rec_jumps_ext) {
        uint32_t ncap = CBX_INLINE_JUMPS * 2u;
        OvfRef *p = (OvfRef *)malloc((size_t)ncap * sizeof(OvfRef));
        if (!p) { cbx->rec_meta_oom = 1u; return; }
        if (n > 0u) memcpy(p, cbx->rec_jumps_inline, (size_t)n * sizeof(OvfRef));
        cbx->rec_jumps_ext = p;
        cbx->rec_jumps_cap = ncap;
    } else if (n == cbx->rec_jumps_cap) {
        uint32_t ncap = cbx->rec_jumps_cap * 2u;
        OvfRef *p = (OvfRef *)realloc(cbx->rec_jumps_ext, (size_t)ncap * sizeof(OvfRef));
        if (!p) { cbx->rec_meta_oom = 1u; return; }
        cbx->rec_jumps_ext = p;
        cbx->rec_jumps_cap = ncap;
    }
    cbx->rec_jumps_ext[n].origin = origin;
    cbx->rec_jumps_ext[n].slot   = slot;
    cbx->rec_jumps_n = n + 1u;
}

static __attribute__((noinline)) void rec_note_fence(NvnCmdBufEx *cbx, uint64_t guest_sync) {
    if (!guest_sync || !cbx->base.recording) return;
    uint32_t n = cbx->rec_fences_n;
    uint64_t *arr = cbx->rec_fences_ext ? cbx->rec_fences_ext : cbx->rec_fences_inline;
    for (uint32_t i = 0u; i < n; i++) {
        if (arr[i] == guest_sync) return;
    }
    if (!cbx->rec_fences_ext && n < CBX_INLINE_FENCES) {
        cbx->rec_fences_inline[n] = guest_sync;
        cbx->rec_fences_n = n + 1u;
        return;
    }
    if (!cbx->rec_fences_ext) {
        uint32_t ncap = CBX_INLINE_FENCES * 2u;
        uint64_t *p = (uint64_t *)malloc((size_t)ncap * sizeof(uint64_t));
        if (!p) { cbx->rec_meta_oom = 1u; return; }
        if (n > 0u) memcpy(p, cbx->rec_fences_inline, (size_t)n * sizeof(uint64_t));
        cbx->rec_fences_ext = p;
        cbx->rec_fences_cap = ncap;
    } else if (n == cbx->rec_fences_cap) {
        uint32_t ncap = cbx->rec_fences_cap * 2u;
        uint64_t *p = (uint64_t *)realloc(cbx->rec_fences_ext, (size_t)ncap * sizeof(uint64_t));
        if (!p) { cbx->rec_meta_oom = 1u; return; }
        cbx->rec_fences_ext = p;
        cbx->rec_fences_cap = ncap;
    }
    cbx->rec_fences_ext[n] = guest_sync;
    cbx->rec_fences_n = n + 1u;
}

static __attribute__((noinline)) void overflow_seg(
    NvnCmdBuf *cb, int idx, uint32_t min_bytes) {
    NvnCmdBufEx *cbx    = (NvnCmdBufEx *)cb;
    uint64_t origin     = cb->chunk;
    uint64_t chunk_size = cb->chunk_size;
    // Always hold s_overflow_lock when accessing Overflow* so nvn_cmdbuf_free_overflow_range(),
    // nvn_cmdbuf_trim_overflow(), or realloc(o->segs) on another core can never race or cause UAF;
    // cb->cached_ov skips the hash-bucket traversal in O(1) while safely synchronized.
retry_ov:
    overflow_lock();
    uint64_t cur_frame = overflow_cur_frame_locked();
    uint64_t prev_orig = cbx->active_origin;
    if (prev_orig != 0ull && prev_orig != origin && cbx->prev_vused > 0u) {
        Overflow *po = s_overflow_tab[(prev_orig >> 4) & (OVERFLOW_BUCKETS - 1u)];
        while (po && po->origin != prev_orig) po = po->next;
        if (po && cbx->prev_vused > po->used_bytes) {
            po->used_bytes = cbx->prev_vused;
        }
        cbx->prev_vused = 0u;
    }
    Overflow *o = (cb->cached_ov && cb->cached_ov_gen == s_overflow_gen &&
                   ((Overflow *)cb->cached_ov)->origin == origin)
                ? (Overflow *)cb->cached_ov : NULL;
    if (!o) {
        Overflow **b = &s_overflow_tab[(origin >> 4) & (OVERFLOW_BUCKETS - 1u)];
        o = *b;
        while (o && o->origin != origin) o = o->next;
        if (!o) {
            o = (Overflow *)calloc(1, sizeof *o);
            o->origin = origin;
            o->next   = *b;
            *b        = o;
        }
        cb->cached_ov     = o;
        cb->cached_ov_gen = s_overflow_gen;
    }
    o->last_used_frame = cur_frame;
    if (idx == 0) {
        if (prev_orig == origin && cbx->prev_vused > 0u) {
            if (cbx->prev_vused > o->used_bytes) o->used_bytes = cbx->prev_vused;
            cbx->prev_vused = 0u;
        }
        o->alloc_seq       = ++s_overflow_alloc_seq;
        o->overwritten     = 0u;
        o->overwritten_seq = 0ull;
        uint32_t prev_sl  = o->slot;
        uint64_t cur_sub  = backend_batch_submit_seq();
        uint64_t cur_done = backend_batch_done_seq();
        // Prefer an ALREADY-ALLOCATED retired slot first (minimizes MEM2 footprint!),
        // then an empty slot, before ever waiting on an in-flight slot.
        uint32_t next_sl  = (prev_sl + 1u) % OVERFLOW_SLOTS;
        uint64_t eff_wait = 0ull;
        bool     found    = false;
        for (int pass = 0; pass < 2 && !found; pass++) {
            for (uint32_t step = 1u; step <= OVERFLOW_SLOTS; step++) {
                uint32_t cand = (prev_sl + step) % OVERFLOW_SLOTS;
                if (pass == 0 && o->n[cand] == 0) continue;
                uint64_t wseq = o->slot_busy_seq[cand];
                uint64_t ew   = (wseq > cur_sub) ? cur_sub : wseq;
                if (ew <= cur_done) {
                    next_sl  = cand;
                    eff_wait = 0ull;
                    found    = true;
                    break;
                }
                if (pass == 1 && (step == 1u || ew < eff_wait)) {
                    next_sl  = cand;
                    eff_wait = ew;
                }
            }
        }
        if (!found && eff_wait > cur_done) {
            overflow_unlock();
            backend_wait_batch_seq(eff_wait);
            goto retry_ov;
        }
        // Conservative floor until nvn_cmdbuf_on_submit() stamps the exact submitted batch_seq.
        if (o->n[prev_sl] > 0 && o->slot_busy_seq[prev_sl] < cur_sub + 1ull) {
            o->slot_busy_seq[prev_sl] = cur_sub + 1ull;
        }
        o->slot = next_sl;
        o->meta_calls_n[next_sl]  = 0u;
        o->meta_jumps_n[next_sl]  = 0u;
        o->meta_fences_n[next_sl] = 0u;
        cb->overflow_slot = (int)next_sl;
    }
    int sl = cb->overflow_slot;
    if (sl < 0 || sl >= OVERFLOW_SLOTS) sl = 0;

    if (idx < o->n[sl] && o->sizes[sl][idx] < min_bytes) {
        uint64_t cur_sub  = backend_batch_submit_seq();
        uint64_t wait_seq = o->slot_busy_seq[sl];
        uint64_t eff_wait = (wait_seq > cur_sub) ? cur_sub : wait_seq;
        if (eff_wait > backend_batch_done_seq()) {
            overflow_unlock();
            backend_wait_batch_seq(eff_wait);
            goto retry_ov;
        }
        uint32_t old_sz = o->sizes[sl][idx];
        free(o->segs[sl][idx]);
        o->slot_bytes[sl]      = (o->slot_bytes[sl] >= old_sz) ? (o->slot_bytes[sl] - old_sz) : 0u;
        s_overflow_total_bytes = (s_overflow_total_bytes >= old_sz) ? (s_overflow_total_bytes - old_sz) : 0u;
        uint8_t *nb = (uint8_t *)malloc(min_bytes);
        o->segs[sl][idx]  = nb;
        o->sizes[sl][idx] = nb ? min_bytes : 0u;
        if (nb) {
            o->slot_bytes[sl]      += min_bytes;
            s_overflow_total_bytes += min_bytes;
        }
    }
    while (o->n[sl] <= idx) {
        if (o->n[sl] == o->cap[sl]) {
            o->cap[sl]   = o->cap[sl] ? o->cap[sl] * 2 : 4;
            o->segs[sl]  = (uint8_t **)realloc(o->segs[sl], sizeof(*o->segs[sl]) * (size_t)o->cap[sl]);
            o->sizes[sl] = (uint32_t *)realloc(o->sizes[sl], sizeof(*o->sizes[sl]) * (size_t)o->cap[sl]);
        }
        uint64_t sz;
        if (o->n[sl] == 0) {
            sz = (chunk_size * 2ull + 0xFFull) & ~0xFFull;
            if (sz < 512ull)            sz = 512ull;
            if (sz > OVERFLOW_INIT_MAX) sz = OVERFLOW_INIT_MAX;
        } else {
            sz = (uint64_t)o->sizes[sl][o->n[sl] - 1] * 2ull;
            if (sz < 512ull)       sz = 512ull;
            if (sz > OVERFLOW_MAX) sz = OVERFLOW_MAX;
        }
        if (sz < min_bytes)    sz = min_bytes;
        uint8_t *nb = (uint8_t *)malloc((size_t)sz);
        o->segs[sl][o->n[sl]]    = nb;
        o->sizes[sl][o->n[sl]++] = nb ? (uint32_t)sz : 0u;
        if (nb) {
            o->slot_bytes[sl]      += (uint32_t)sz;
            s_overflow_total_bytes += (uint32_t)sz;
        }
    }
    uint8_t *seg      = o->segs[sl][idx];
    uint32_t seg_size = o->sizes[sl][idx];
    if (seg) {
        if (cb->recording && cb->mem && cbx->active_origin != 0ull) {
            raw_rec_zero(cb->mem + cb->used, CMD_JUMP, (uint32_t)sizeof(CmdRec))->x[0] =
                (uint64_t)(uintptr_t)seg;
        }
        if (cb->recording && cb->start != NULL &&
            (origin != cbx->start_origin || (uint32_t)sl != cbx->start_slot)) {
            if (cbx->pinned_start_origin == 0ull && cbx->start_origin != 0ull) {
                cbx->pinned_start_origin = cbx->start_origin;
                cbx->pinned_start_slot   = cbx->start_slot;
            }
            rec_note_jump(cbx, origin, (uint32_t)sl);
        }
        cb->mem  = seg;
        cb->size = seg_size;
        cb->used = 0u;
        cbx->active_origin       = origin;
        cbx->active_synced_vused = o->used_bytes;
    }
    overflow_unlock();
    if (!seg) FATAL("nvn: OOM allocating overflow_seg (min=%u)", min_bytes);
}

// Cold path: handles guest OOM callback, segment overflow, and zeroing.
static __attribute__((noinline)) CmdRec *rec_alloc_slow(
    Cpu * __restrict c, NvnCmdBuf * __restrict cb, uint32_t op, uint32_t size, uint32_t vsize, bool zero_hdr) {
    for (int tries = 0;
         cb->callback && tries < 2 && (!cb->chunk || (uint64_t)cb->vused + (uint64_t)vsize > (uint64_t)cb->chunk_size);
         tries++) {
        uint64_t saved[8];
        memcpy(saved, c->x, sizeof saved);
        c->x[0] = cb->guest;
        c->x[1] = 0; // NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY
        c->x[2] = vsize;
        c->x[3] = cb->callback_data;
        guest_call(c, cb->callback);
        memcpy(c->x, saved, sizeof saved);
    }
    if (!cb->chunk) FATAL("nvn: command buffer recording without command memory");
    if (cb->segment_pending || (uint64_t)cb->used + (uint64_t)size + (uint64_t)JUMP_RESERVE > (uint64_t)cb->size) {
        cb->segment_pending = false;
        overflow_seg(cb, cb->overflow_next++, (uint32_t)(size + JUMP_RESERVE));
    }
    CmdRec * __restrict r = (CmdRec *)(cb->mem + cb->used);
    if (zero_hdr) {
        memset(r, 0, sizeof *r);
    }
    r->op   = op;
    r->size = size;
    cb->used  += size;
    cb->vused += vsize;
    return r;
}

// Ultra-fast leaf allocator: zero calls, zero stack spills, pure 32-bit arithmetic.
// Guarantees: segment_pending == false, chunk != 0 (AddCommandMemory sets segment_pending,
// Initialize sets size == 0), enough host segment space + JUMP_RESERVE, and vused within chunk_size.
static inline __attribute__((always_inline)) CmdRec *rec_try_fast(
    NvnCmdBuf * __restrict cb, uint32_t op, uint32_t size, uint32_t vsize) {
    uint32_t used   = cb->used;
    uint32_t seg_sz = cb->size;
    uint32_t vused  = cb->vused;
    uint32_t csz    = cb->chunk_size;
    if (__builtin_expect(!cb->segment_pending &&
                         size < 0x10000000u &&
                         used + size + (uint32_t)JUMP_RESERVE <= seg_sz &&
                         vused <= csz && vsize <= csz - vused, 1)) {
        CmdRec * __restrict r = (CmdRec *)(cb->mem + used);
        r->op   = op;
        r->size = size;
        cb->used  = used + size;
        cb->vused = vused + vsize;
        return r;
    }
    return NULL;
}

static inline CmdRec *rec_alloc(Cpu * __restrict c, NvnCmdBuf * __restrict cb, uint32_t op, uint32_t extra, bool zero_hdr) {
    uint32_t size  = REC_SIZE(extra);
    uint32_t vsize = REC_VSIZE(extra);
    if (!zero_hdr) {
        CmdRec *r = rec_try_fast(cb, op, size, vsize);
        if (__builtin_expect(r != NULL, 1)) return r;
    }
    return rec_alloc_slow(c, cb, op, size, vsize, zero_hdr);
}

static CmdRec *rec(Cpu * __restrict c, NvnCmdBuf * __restrict cb, uint32_t op, uint32_t extra) {
    return rec_alloc_slow(c, cb, op, REC_SIZE(extra), REC_VSIZE(extra), true);
}

// ================================================================== lifecycle
NVN_FN(nvnCommandBufferInitialize) {
    NvnCmdBufEx *cbx = (NvnCmdBufEx *)calloc(1, sizeof *cbx);
    cbx->base.guest = A(0);
    overflow_lock();
    cbx->live_next = s_live_cbs;
    if (s_live_cbs) s_live_cbs->live_prev = cbx;
    s_live_cbs = cbx;
    overflow_unlock();
    SET_HOST(A(0), &cbx->base);
    RET(1);
}
NVN_FN(nvnCommandBufferFinalize) {
    NvnCmdBufEx *cbx = (NvnCmdBufEx *)cb_of_c(c, A(0));
    if (cbx) {
        overflow_lock();
        if (cbx->live_prev) cbx->live_prev->live_next = cbx->live_next;
        else if (s_live_cbs == cbx) s_live_cbs = cbx->live_next;
        if (cbx->live_next) cbx->live_next->live_prev = cbx->live_prev;
        cbx->live_prev = NULL;
        cbx->live_next = NULL;
        if (cbx->active_origin != 0ull) {
            uint32_t vu = cbx->base.vused ? cbx->base.vused : cbx->prev_vused;
            Overflow *po = s_overflow_tab[(cbx->active_origin >> 4) & (OVERFLOW_BUCKETS - 1u)];
            while (po && po->origin != cbx->active_origin) po = po->next;
            if (po && vu > po->used_bytes) po->used_bytes = vu;
            cbx->active_origin = 0ull;
        }
        cbx->pinned_start_origin = 0ull;
        overflow_unlock();
        free(cbx->rec_calls_ext);
        free(cbx->rec_jumps_ext);
        free(cbx->rec_fences_ext);
        free(cbx);
    }
    SET_HOST(A(0), NULL);
}
NVN_FN(nvnCommandBufferSetDebugLabel) { (void)c; }

NVN_FN(nvnCommandBufferAddCommandMemory) {
    NvnCmdBufEx *cbx = cbx_of_c(c);
    if (!cbx) return;
    NvnCmdBuf *cb = &cbx->base;
    NvnPool *p = A(1) ? HOST(NvnPool, A(1)) : NULL;
    uint64_t mem    = p ? (p->storage + A(2)) : 0ull;
    uint64_t size64 = A(3);
    if (cb->vused > 0u) {
        cbx->prev_vused = cb->vused;
    }
    if (cb->chunk != mem) {
        cb->cached_ov     = NULL;
        cb->cached_ov_gen = 0u;
    }
    cb->chunk           = mem;
    cb->chunk_size      = (size64 > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)size64;
    cb->vused           = 0u;
    cb->overflow_next   = 0;
    cb->segment_pending = true;
}
NVN_FN(nvnCommandBufferAddControlMemory)     { (void)c; }
NVN_FN(nvnCommandBufferGetCommandMemorySize) { NvnCmdBuf *cb = cb_of_c(c, A(0)); RET(cb ? cb->chunk_size : 0u); }
NVN_FN(nvnCommandBufferGetCommandMemoryUsed) { NvnCmdBuf *cb = cb_of_c(c, A(0)); RET(cb ? cb->vused : 0u); }
NVN_FN(nvnCommandBufferGetCommandMemoryFree) {
    NvnCmdBuf *cb = cb_of_c(c, A(0));
    RET((cb && cb->chunk_size > cb->vused) ? (cb->chunk_size - cb->vused) : 0u);
}
NVN_FN(nvnCommandBufferGetControlMemorySize) { (void)c; RET(0x10000u); }
NVN_FN(nvnCommandBufferGetControlMemoryUsed) { (void)c; RET(0); }
NVN_FN(nvnCommandBufferGetControlMemoryFree) { (void)c; RET(0x10000u); }
NVN_FN(nvnCommandBufferSetMemoryCallback)     { NvnCmdBuf *cb = cb_of_c(c, A(0)); if (cb) cb->callback = A(1); }
NVN_FN(nvnCommandBufferGetMemoryCallback)     { NvnCmdBuf *cb = cb_of_c(c, A(0)); RET(cb ? cb->callback : 0); }
NVN_FN(nvnCommandBufferSetMemoryCallbackData) { NvnCmdBuf *cb = cb_of_c(c, A(0)); if (cb) cb->callback_data = A(1); }
NVN_FN(nvnCommandBufferGetMemoryCallbackData) { NvnCmdBuf *cb = cb_of_c(c, A(0)); RET(cb ? cb->callback_data : 0); }
NVN_FN(nvnCommandBufferSetCommandMemoryCallbackEnabled) { (void)c; }

static __attribute__((noinline)) void sync_active_origin_vused_slow(NvnCmdBufEx *cbx) {
    uint64_t aorig = cbx->active_origin;
    uint32_t vu    = cbx->base.vused;
    if (!aorig || !vu) return;
    overflow_lock();
    Overflow *o = (cbx->base.cached_ov && cbx->base.cached_ov_gen == s_overflow_gen &&
                   ((Overflow *)cbx->base.cached_ov)->origin == aorig)
                ? (Overflow *)cbx->base.cached_ov
                : overflow_find_origin_locked(aorig);
    if (o) {
        if (vu > o->used_bytes) o->used_bytes = vu;
        cbx->active_synced_vused = o->used_bytes;
    }
    overflow_unlock();
}

static __attribute__((noinline)) void begin_rec_slow(Cpu * __restrict c, NvnCmdBufEx * __restrict cbx) {
    NvnCmdBuf *cb = &cbx->base;
    CmdRec *hdr = rec_alloc_slow(c, cb, CMD_NOP, REC_SIZE(0), REC_VSIZE(0), true);
    hdr->x[0] = cb->chunk;
    hdr->x[1] = (uint64_t)(uint32_t)cb->overflow_slot;
    cbx->start_origin = cb->chunk;
    cbx->start_slot   = (uint32_t)cb->overflow_slot;
    cb->start         = (uint8_t *)hdr;
}
NVN_FN(nvnCommandBufferBeginRecording) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    if (__builtin_expect(!cbx, 0)) return;
    dedup_reset(cbx);
    cbx->rec_draws      = 0u;
    cbx->rec_calls_n    = 0u;
    cbx->rec_jumps_n    = 0u;
    cbx->rec_fences_n   = 0u;
    cbx->rec_meta_oom   = 0u;
    if (__builtin_expect(cbx->pinned_start_origin != 0ull, 0)) {
        overflow_lock();
        cbx->pinned_start_origin = 0ull;
        overflow_unlock();
    }
    cbx->base.start     = NULL;
    cbx->base.recording = true;
    CmdRec * __restrict hdr = rec_try_fast(&cbx->base, CMD_NOP, REC_SIZE(0), REC_VSIZE(0));
    if (__builtin_expect(hdr != NULL, 1)) {
        hdr->x[0] = cbx->base.chunk;
        hdr->x[1] = (uint64_t)(uint32_t)cbx->base.overflow_slot;
        hdr->x[2] = 0ull;
        hdr->x[3] = 0ull;
        hdr->x[4] = 0ull;
        hdr->x[5] = 0ull;
        hdr->x[6] = 0ull;
        hdr->f[0] = 0.0f;
        hdr->f[1] = 0.0f;
        hdr->f[2] = 0.0f;
        hdr->f[3] = 0.0f;
        cbx->start_origin = cbx->base.chunk;
        cbx->start_slot   = (uint32_t)cbx->base.overflow_slot;
        cbx->base.start   = (uint8_t *)hdr;
        return;
    }
    begin_rec_slow(c, cbx);
}

static __attribute__((noinline)) void finalize_rec_meta_slow(NvnCmdBufEx *cbx, CmdRec *hdr) {
    if (cbx->rec_meta_oom) {
        if (cbx->pinned_start_origin != 0ull) {
            overflow_lock();
            cbx->pinned_start_origin = 0ull;
            overflow_unlock();
        }
        return; // leave hdr->f[1] = 0 so submit falls back safely to stream scan
    }
    uint32_t nc = cbx->rec_calls_n;
    uint32_t nj = cbx->rec_jumps_n;
    uint32_t nf = cbx->rec_fences_n;
    const uint64_t *calls  = cbx->rec_calls_ext  ? cbx->rec_calls_ext  : cbx->rec_calls_inline;
    const OvfRef   *jumps  = cbx->rec_jumps_ext  ? cbx->rec_jumps_ext  : cbx->rec_jumps_inline;
    const uint64_t *fences = cbx->rec_fences_ext ? cbx->rec_fences_ext : cbx->rec_fences_inline;

    if (nc + nj + nf <= CMD_META_MAX_INLINE) {
        uint32_t idx = 2u;
        for (uint32_t i = 0u; i < nc; i++) hdr->x[idx++] = calls[i];
        uint32_t jslots = 0u;
        for (uint32_t i = 0u; i < nj; i++) {
            hdr->x[idx++] = jumps[i].origin;
            jslots |= (jumps[i].slot & 3u) << (i * 2u);
        }
        for (uint32_t i = 0u; i < nf; i++) hdr->x[idx++] = fences[i];
        uint32_t tag = CMD_META_INLINE_MAGIC | (nc << 0) | (nj << 4) | (nf << 8);
        memcpy(&hdr->f[2], &jslots, 4u);
        memcpy(&hdr->f[1], &tag, 4u);
        if (cbx->pinned_start_origin != 0ull) {
            overflow_lock();
            cbx->pinned_start_origin = 0ull;
            overflow_unlock();
        }
        return;
    }

    uint64_t sorig = hdr->x[0];
    uint32_t ssl   = (uint32_t)hdr->x[1];
    overflow_lock();
    cbx->pinned_start_origin = 0ull;
    Overflow *so = (sorig && ssl < OVERFLOW_SLOTS) ? overflow_find_origin_locked(sorig) : NULL;
    if (so && so->n[ssl] > 0) {
        uint32_t c_off = so->meta_calls_n[ssl];
        uint32_t j_off = so->meta_jumps_n[ssl];
        uint32_t f_off = so->meta_fences_n[ssl];
        bool ok = true;
        if (nc > 0u) {
            if (c_off + nc > so->meta_calls_cap[ssl]) {
                uint32_t ncap = so->meta_calls_cap[ssl] ? so->meta_calls_cap[ssl] * 2u : 16u;
                while (ncap < c_off + nc) ncap *= 2u;
                uint64_t *np = (uint64_t *)realloc(so->meta_calls[ssl], (size_t)ncap * sizeof(uint64_t));
                if (np) { so->meta_calls[ssl] = np; so->meta_calls_cap[ssl] = ncap; }
                else ok = false;
            }
            if (ok) {
                memcpy(so->meta_calls[ssl] + c_off, calls, (size_t)nc * sizeof(uint64_t));
                so->meta_calls_n[ssl] = c_off + nc;
            }
        }
        if (ok && nj > 0u) {
            if (j_off + nj > so->meta_jumps_cap[ssl]) {
                uint32_t ncap = so->meta_jumps_cap[ssl] ? so->meta_jumps_cap[ssl] * 2u : 8u;
                while (ncap < j_off + nj) ncap *= 2u;
                OvfRef *np = (OvfRef *)realloc(so->meta_jumps[ssl], (size_t)ncap * sizeof(OvfRef));
                if (np) { so->meta_jumps[ssl] = np; so->meta_jumps_cap[ssl] = ncap; }
                else ok = false;
            }
            if (ok) {
                memcpy(so->meta_jumps[ssl] + j_off, jumps, (size_t)nj * sizeof(OvfRef));
                so->meta_jumps_n[ssl] = j_off + nj;
            }
        }
        if (ok && nf > 0u) {
            if (f_off + nf > so->meta_fences_cap[ssl]) {
                uint32_t ncap = so->meta_fences_cap[ssl] ? so->meta_fences_cap[ssl] * 2u : 8u;
                while (ncap < f_off + nf) ncap *= 2u;
                uint64_t *np = (uint64_t *)realloc(so->meta_fences[ssl], (size_t)ncap * sizeof(uint64_t));
                if (np) { so->meta_fences[ssl] = np; so->meta_fences_cap[ssl] = ncap; }
                else ok = false;
            }
            if (ok) {
                memcpy(so->meta_fences[ssl] + f_off, fences, (size_t)nf * sizeof(uint64_t));
                so->meta_fences_n[ssl] = f_off + nf;
            }
        }
        if (ok) {
            hdr->x[2] = ((uint64_t)c_off << 32) | (uint64_t)nc;
            hdr->x[3] = ((uint64_t)j_off << 32) | (uint64_t)nj;
            hdr->x[4] = ((uint64_t)f_off << 32) | (uint64_t)nf;
            hdr->x[5] = 0ull;
            uint32_t tag = CMD_META_EXT_MAGIC;
            memcpy(&hdr->f[1], &tag, 4u);
        }
    }
    overflow_unlock();
}

static inline void finalize_rec_header(NvnCmdBufEx * __restrict cbx) {
    if (!cbx->base.start) return;
    CmdRec * __restrict hdr = (CmdRec *)cbx->base.start;
    if (__builtin_expect(hdr->op != CMD_NOP, 0)) return;
    memcpy(&hdr->f[0], &cbx->rec_draws, 4u);
    if (__builtin_expect((cbx->rec_calls_n | cbx->rec_jumps_n | cbx->rec_fences_n) == 0u &&
                         cbx->pinned_start_origin == 0ull && !cbx->rec_meta_oom, 1)) {
        uint32_t tag = CMD_META_INLINE_MAGIC;
        memcpy(&hdr->f[1], &tag, 4u);
        return;
    }
    finalize_rec_meta_slow(cbx, hdr);
}

static __attribute__((noinline)) void end_rec_slow(Cpu * __restrict c, NvnCmdBufEx * __restrict cbx) {
    rec_alloc_slow(c, &cbx->base, CMD_END, REC_SIZE(0), REC_VSIZE(0), false);
    finalize_rec_header(cbx);
    if (__builtin_expect(cbx->base.vused > cbx->active_synced_vused && cbx->active_origin != 0ull, 0)) {
        sync_active_origin_vused_slow(cbx);
    }
    cbx->base.recording = false;
    dedup_reset(cbx);
    RET((uint64_t)(uintptr_t)cbx->base.start);
}
NVN_FN(nvnCommandBufferEndRecording) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    if (__builtin_expect(!cbx, 0)) { RET(0); return; }
    CmdRec * __restrict r = rec_try_fast(&cbx->base, CMD_END, REC_SIZE(0), REC_VSIZE(0));
    if (__builtin_expect(r != NULL, 1)) {
        finalize_rec_header(cbx);
        if (__builtin_expect(cbx->base.vused > cbx->active_synced_vused && cbx->active_origin != 0ull, 0)) {
            sync_active_origin_vused_slow(cbx);
        }
        cbx->base.recording = false;
        dedup_reset(cbx);
        RET((uint64_t)(uintptr_t)cbx->base.start);
        return;
    }
    end_rec_slow(c, cbx);
}
NVN_FN(nvnCommandBufferIsRecording) { NvnCmdBuf *cb = cb_of_c(c, A(0)); RET(cb ? (uint64_t)cb->recording : 0); }

// ================================================================== snapshot & endian-safe helpers
typedef struct SnapFlt {
    uint64_t x[8];
    float    f[4];
} SnapFlt;

static SnapFlt snap_flt(const Cpu * __restrict c) {
    SnapFlt s;
    memcpy(s.x, c->x, sizeof s.x);
    for (int i = 0; i < 4; i++) s.f[i] = v_getf32(&c->v[i], 0);
    return s;
}

static inline CmdRec *record_int(Cpu * __restrict c, uint32_t op, uint32_t extra) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    CmdRec * __restrict r = rec_alloc(c, &cbx->base, op, extra, false);
    memcpy(r->x, c->x + 1, sizeof r->x);
    return r;
}

static CmdRec *record_flt(Cpu * __restrict c, uint32_t op, uint32_t extra, const SnapFlt *s) {
    CmdRec * __restrict r = rec_alloc(c, cb_of_c(c, s->x[0]), op, extra, false);
    memcpy(r->x, s->x + 1, sizeof r->x);
    memcpy(r->f, s->f, sizeof r->f);
    return r;
}

static CmdRec *record_raw_bytes(Cpu *c, uint32_t op, int arg, uint32_t len) {
    CmdRec *r = record_int(c, op, len);
    uint64_t ga = c->x[arg];
    if (ga && len) memcpy(r->extra, c->mem + (uint32_t)ga, len);
    else if (len)  memset(r->extra, 0, len);
    return r;
}

static CmdRec *record_u32_array(Cpu *c, uint32_t op, int arg, uint32_t count) {
    CmdRec *r = record_int(c, op, count * 4u);
    uint32_t *dst = (uint32_t *)r->extra;
    uint64_t ga = c->x[arg];
    if (ga) {
        const uint8_t *src = c->mem + (uint32_t)ga;
        for (uint32_t i = 0; i < count; i++) dst[i] = le_ld32(src + i * 4u);
    } else if (count) {
        memset(dst, 0, count * 4u);
    }
    return r;
}

static CmdRec *record_f32_array(Cpu *c, uint32_t op, int arg, uint32_t count) {
    CmdRec *r = record_int(c, op, count * 4u);
    float *dst = (float *)r->extra;
    uint64_t ga = c->x[arg];
    if (ga) {
        const uint8_t *src = c->mem + (uint32_t)ga;
        for (uint32_t i = 0; i < count; i++) dst[i] = le_ldf32(src + i * 4u);
    } else if (count) {
        memset(dst, 0, count * 4u);
    }
    return r;
}

static CmdRec *record_u64_array(Cpu *c, uint32_t op, int arg, uint32_t count) {
    CmdRec *r = record_int(c, op, count * 8u);
    uint64_t *dst = (uint64_t *)r->extra;
    uint64_t ga = c->x[arg];
    if (ga) {
        const uint8_t *src = c->mem + (uint32_t)ga;
        for (uint32_t i = 0; i < count; i++) dst[i] = le_ld64(src + i * 8u);
    } else if (count) {
        memset(dst, 0, count * 8u);
    }
    return r;
}

static CmdRec *record_buf_ranges(Cpu *c, uint32_t op, int arg, uint32_t count) {
    CmdRec *r = record_int(c, op, count * (uint32_t)sizeof(NvnBufRange));
    NvnBufRange *dst = (NvnBufRange *)r->extra;
    uint64_t base = c->x[arg];
    if (base) {
        const uint8_t *src = c->mem + (uint32_t)base;
        for (uint32_t i = 0; i < count; i++) {
            dst[i].address = le_ld64(src + i * 16u + 0u);
            dst[i].size    = le_ld64(src + i * 16u + 8u);
        }
    } else if (count) {
        memset(dst, 0, count * sizeof(NvnBufRange));
    }
    return r;
}

#define PLAIN_INT(name, op)     NVN_FN(name) { record_int(c, op, 0); }
#define PLAIN_FLT(name, op)     NVN_FN(name) { SnapFlt s = snap_flt(c); record_flt(c, op, 0, &s); }
#define PLAIN_INT_PUB(name, op) NVN_PUB_FN(name) { record_int(c, op, 0); }
#define PLAIN_FLT_PUB(name, op) NVN_PUB_FN(name) { SnapFlt s = snap_flt(c); record_flt(c, op, 0, &s); }

// ================================================================== state binding (hot zero-frame paths)

static __attribute__((noinline)) void bind_prog_slow(Cpu * __restrict c, NvnCmdBuf * __restrict cb) {
    uint64_t prog_ga = c->x[1];
    uint64_t prog_host = 0ull;
    if (prog_ga) {
#if UINTPTR_MAX == 0xFFFFFFFFu
        prog_host = (uint64_t)nvn_lwbrx32(c->mem, (uint32_t)prog_ga);
#else
        prog_host = le_ld64(c->mem + (uint32_t)prog_ga);
#endif
    }
    CmdRec * __restrict r = rec_alloc_slow(c, cb, CMD_BIND_PROGRAM, REC_SIZE(0), REC_VSIZE(0), false);
    r->x[0] = prog_host;
    r->x[1] = c->x[2];
}
NVN_FN(nvnCommandBufferBindProgram) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    uint64_t prog_ga = c->x[1];
    uint64_t prog_host = 0ull;
    if (__builtin_expect(prog_ga != 0ull, 1)) {
#if UINTPTR_MAX == 0xFFFFFFFFu
        prog_host = (uint64_t)nvn_lwbrx32(c->mem, (uint32_t)prog_ga);
#else
        prog_host = le_ld64(c->mem + (uint32_t)prog_ga);
#endif
    }
    uint64_t stages = c->x[2];
    if ((cbx->ff_valid & DEDUP_PROG) &&
        cbx->last_prog == prog_host && cbx->last_prog_stages == stages) {
        return;
    }
    cbx->ff_valid        |= DEDUP_PROG;
    cbx->last_prog        = prog_host;
    cbx->last_prog_stages = stages;
    CmdRec * __restrict r = rec_try_fast(&cbx->base, CMD_BIND_PROGRAM, REC_SIZE(0), REC_VSIZE(0));
    if (__builtin_expect(r != NULL, 1)) {
        r->x[0] = cbx->last_prog;
        r->x[1] = c->x[2];
        return;
    }
    bind_prog_slow(c, &cbx->base);
}

// Byte-packed state objects (endian-invariant) with intra-cmdbuf dedup
static __attribute__((noinline)) void bind_blend_slow(Cpu * __restrict c, NvnCmdBuf * __restrict cb) {
    uint64_t ga = c->x[1];
    uint64_t raw = 0ull;
    if (ga) memcpy(&raw, c->mem + (uint32_t)ga, 8u);
    CmdRec * __restrict r = rec_alloc_slow(c, cb, CMD_BIND_BLEND, REC_SIZE(8u), REC_VSIZE(8u), false);
    memcpy(r->extra, &raw, 8u);
}
NVN_PUB_FN(nvnCommandBufferBindBlendState) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    uint64_t ga = c->x[1];
    uint64_t raw = 0ull;
    if (__builtin_expect(ga != 0ull, 1)) {
        const uint8_t *src = c->mem + (uint32_t)ga;
        memcpy(&raw, src, 8u);
        uint32_t tgt = (uint32_t)(src[0] & 7u);
        uint32_t bit = 1u << tgt;
        if ((cbx->blend_valid & bit) && cbx->last_blend[tgt] == raw) return;
        cbx->blend_valid    |= bit;
        cbx->last_blend[tgt] = raw;
    } else {
        cbx->blend_valid &= ~1u;
    }
    CmdRec * __restrict r = rec_try_fast(&cbx->base, CMD_BIND_BLEND, REC_SIZE(8u), REC_VSIZE(8u));
    if (__builtin_expect(r != NULL, 1)) {
        memcpy(r->extra, &raw, 8u);
        return;
    }
    bind_blend_slow(c, &cbx->base);
}

static __attribute__((noinline)) void bind_u32_state_slow(Cpu * __restrict c, NvnCmdBuf * __restrict cb, uint32_t op) {
    uint64_t ga = c->x[1];
    uint32_t v = 0u;
    if (ga) {
        if (op == CMD_BIND_CHANNEL_MASK) v = nvn_lwbrx32(c->mem, (uint32_t)ga);
        else memcpy(&v, c->mem + (uint32_t)ga, 4u);
    }
    CmdRec * __restrict r = rec_alloc_slow(c, cb, op, REC_SIZE(4u), REC_VSIZE(4u), false);
    memcpy(r->extra, &v, 4u);
}
NVN_PUB_FN(nvnCommandBufferBindColorState) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    uint64_t ga = c->x[1];
    uint32_t raw = 0u;
    if (__builtin_expect(ga != 0ull, 1)) {
        memcpy(&raw, c->mem + (uint32_t)ga, 4u);
        if ((cbx->ff_valid & DEDUP_COLOR) && cbx->last_color == raw) return;
        cbx->ff_valid  |= DEDUP_COLOR;
        cbx->last_color = raw;
    } else {
        cbx->ff_valid &= ~DEDUP_COLOR;
    }
    CmdRec * __restrict r = rec_try_fast(&cbx->base, CMD_BIND_COLOR, REC_SIZE(4u), REC_VSIZE(4u));
    if (__builtin_expect(r != NULL, 1)) {
        memcpy(r->extra, &raw, 4u);
        return;
    }
    bind_u32_state_slow(c, &cbx->base, CMD_BIND_COLOR);
}

static __attribute__((noinline)) void bind_ds_slow(Cpu * __restrict c, NvnCmdBuf * __restrict cb) {
    uint64_t ga = c->x[1];
    uint64_t raw = 0ull;
    if (ga) memcpy(&raw, c->mem + (uint32_t)ga, 8u);
    CmdRec * __restrict r = rec_alloc_slow(c, cb, CMD_BIND_DEPTH_STENCIL, REC_SIZE(8u), REC_VSIZE(8u), false);
    memcpy(r->extra, &raw, 8u);
}
NVN_PUB_FN(nvnCommandBufferBindDepthStencilState) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    uint64_t ga = c->x[1];
    uint64_t raw = 0ull;
    if (__builtin_expect(ga != 0ull, 1)) {
        memcpy(&raw, c->mem + (uint32_t)ga, 8u);
        if ((cbx->ff_valid & DEDUP_DS) && cbx->last_ds == raw) return;
        cbx->ff_valid |= DEDUP_DS;
        cbx->last_ds   = raw;
    } else {
        cbx->ff_valid &= ~DEDUP_DS;
    }
    CmdRec * __restrict r = rec_try_fast(&cbx->base, CMD_BIND_DEPTH_STENCIL, REC_SIZE(8u), REC_VSIZE(8u));
    if (__builtin_expect(r != NULL, 1)) {
        memcpy(r->extra, &raw, 8u);
        return;
    }
    bind_ds_slow(c, &cbx->base);
}

NVN_PUB_FN(nvnCommandBufferBindPolygonState) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    uint64_t ga = c->x[1];
    uint32_t raw = 0u;
    if (__builtin_expect(ga != 0ull, 1)) {
        memcpy(&raw, c->mem + (uint32_t)ga, 4u);
        if ((cbx->ff_valid & DEDUP_POLY) && cbx->last_poly == raw) return;
        cbx->ff_valid |= DEDUP_POLY;
        cbx->last_poly = raw;
    } else {
        cbx->ff_valid &= ~DEDUP_POLY;
    }
    CmdRec * __restrict r = rec_try_fast(&cbx->base, CMD_BIND_POLYGON, REC_SIZE(4u), REC_VSIZE(4u));
    if (__builtin_expect(r != NULL, 1)) {
        memcpy(r->extra, &raw, 4u);
        return;
    }
    bind_u32_state_slow(c, &cbx->base, CMD_BIND_POLYGON);
}

NVN_PUB_FN(nvnCommandBufferBindChannelMaskState) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    uint64_t ga = c->x[1];
    uint32_t v = 0u;
    if (__builtin_expect(ga != 0ull, 1)) {
        v = nvn_lwbrx32(c->mem, (uint32_t)ga);
        if ((cbx->ff_valid & DEDUP_CMASK) && cbx->last_cmask == v) return;
        cbx->ff_valid  |= DEDUP_CMASK;
        cbx->last_cmask = v;
    } else {
        cbx->ff_valid &= ~DEDUP_CMASK;
    }
    CmdRec * __restrict r = rec_try_fast(&cbx->base, CMD_BIND_CHANNEL_MASK, REC_SIZE(4u), REC_VSIZE(4u));
    if (__builtin_expect(r != NULL, 1)) {
        memcpy(r->extra, &v, 4u);
        return;
    }
    bind_u32_state_slow(c, &cbx->base, CMD_BIND_CHANNEL_MASK);
}

NVN_FN(nvnCommandBufferBindMultisampleState) {
    NvnMultisampleStateRec ms;
    memset(&ms, 0, sizeof ms);
    uint64_t ga = c->x[1];
    if (ga) {
        const uint8_t *p = c->mem + (uint32_t)ga;
        ms.enable           = p[0x00];
        ms.samples          = le_ld32(p + 0x04);
        ms.raster_samples   = le_ld32(p + 0x08);
        ms.a2c              = p[0x0C];
        ms.a2c_dither       = p[0x0D];
        ms.cov2color        = p[0x0E];
        ms.cov2color_output = p[0x0F];
        ms.cov_mod_mode     = p[0x10];
    }
    CmdRec *r = record_int(c, CMD_BIND_MULTISAMPLE, (uint32_t)sizeof ms);
    memcpy(r->extra, &ms, sizeof ms);
}

NVN_FN(nvnCommandBufferBindVertexAttribState) {
    NvnCmdBufEx *cbx = cbx_of_c(c);
    uint32_t count = (uint32_t)c->x[1];
    uint64_t ga    = c->x[2];
    if (__builtin_expect(count <= 16u, 1)) {
        uint32_t tmp[16];
        if (ga && count) {
            const uint8_t *src = c->mem + (uint32_t)ga;
            for (uint32_t i = 0; i < count; i++) tmp[i] = le_ld32(src + i * 4u);
        } else if (count) {
            memset(tmp, 0, count * 4u);
        }
        if ((cbx->ff_valid & DEDUP_VATTRIB) && cbx->last_nattrib == count &&
            (count == 0u || memcmp(cbx->last_attribs, tmp, count * 4u) == 0)) {
            return;
        }
        cbx->ff_valid    |= DEDUP_VATTRIB;
        cbx->last_nattrib = count;
        if (count) memcpy(cbx->last_attribs, tmp, count * 4u);
        CmdRec *r = record_int(c, CMD_BIND_VERTEX_ATTRIB, count * 4u);
        if (count) memcpy(r->extra, tmp, count * 4u);
        return;
    }
    cbx->ff_valid &= ~DEDUP_VATTRIB;
    record_u32_array(c, CMD_BIND_VERTEX_ATTRIB, 2, count);
}
NVN_FN(nvnCommandBufferBindVertexStreamState) {
    NvnCmdBufEx *cbx = cbx_of_c(c);
    uint32_t n     = (uint32_t)c->x[1];
    uint64_t ga    = c->x[2];
    if (__builtin_expect(n <= 16u, 1)) {
        uint32_t count = n * 2u;
        uint32_t tmp[32];
        if (ga && count) {
            const uint8_t *src = c->mem + (uint32_t)ga;
            for (uint32_t i = 0; i < count; i++) tmp[i] = le_ld32(src + i * 4u);
        } else if (count) {
            memset(tmp, 0, count * 4u);
        }
        if ((cbx->ff_valid & DEDUP_VSTREAM) && cbx->last_nstream == n &&
            (count == 0u || memcmp(cbx->last_streams, tmp, count * 4u) == 0)) {
            return;
        }
        cbx->ff_valid    |= DEDUP_VSTREAM;
        cbx->last_nstream = n;
        if (count) memcpy(cbx->last_streams, tmp, count * 4u);
        CmdRec *r = record_int(c, CMD_BIND_VERTEX_STREAM, count * 4u);
        if (count) memcpy(r->extra, tmp, count * 4u);
        return;
    }
    cbx->ff_valid &= ~DEDUP_VSTREAM;
    record_u32_array(c, CMD_BIND_VERTEX_STREAM, 2, n * 2u);
}

NVN_FN(nvnCommandBufferBindVertexBuffers) {
    uint32_t first = (uint32_t)c->x[1];
    uint32_t count = (uint32_t)c->x[2];
    if (__builtin_expect(count == 0u, 0)) return;
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    uint64_t base = c->x[3];
    if (__builtin_expect(first < 16u && count <= 16u - first, 1)) {
        NvnBufRange tmp[16];
        bool all_same = true;
        if (__builtin_expect(base != 0ull, 1)) {
            const uint8_t * __restrict src = c->mem + (uint32_t)base;
            for (uint32_t i = 0; i < count; i++) {
                uint32_t sl   = first + i;
                uint64_t addr = le_ld64(src + i * 16u + 0u);
                uint64_t sz   = le_ld64(src + i * 16u + 8u);
                tmp[i].address = addr;
                tmp[i].size    = sz;
                uint32_t hi   = (uint32_t)(addr >> 32) | (uint32_t)(sz >> 32);
                uint32_t bit  = 1u << sl;
                if (__builtin_expect(hi == 0u, 1)) {
                    uint32_t a32 = (uint32_t)addr, z32 = (uint32_t)sz;
                    if (!(cbx->vbo_valid & bit) || cbx->vbo_addr[sl] != a32 || cbx->vbo_size[sl] != z32) {
                        all_same = false;
                        cbx->vbo_valid    |= bit;
                        cbx->vbo_addr[sl]  = a32;
                        cbx->vbo_size[sl]  = z32;
                    }
                } else {
                    all_same = false;
                    cbx->vbo_valid &= ~bit;
                }
            }
        } else {
            for (uint32_t i = 0; i < count; i++) {
                uint32_t sl  = first + i;
                uint32_t bit = 1u << sl;
                tmp[i].address = 0ull;
                tmp[i].size    = 0ull;
                if (!(cbx->vbo_valid & bit) || cbx->vbo_addr[sl] != 0u || cbx->vbo_size[sl] != 0u) {
                    all_same = false;
                    cbx->vbo_valid    |= bit;
                    cbx->vbo_addr[sl]  = 0u;
                    cbx->vbo_size[sl]  = 0u;
                }
            }
        }
        if (all_same) return;
        uint32_t extra = count * (uint32_t)sizeof(NvnBufRange);
        CmdRec * __restrict r = rec_alloc(c, &cbx->base, CMD_BIND_VERTEX_BUFFERS, extra, false);
        r->x[0] = c->x[1];
        r->x[1] = c->x[2];
        r->x[2] = c->x[3];
        memcpy(r->extra, tmp, extra);
        return;
    }
    for (uint32_t i = 0; i < count && (first + i) < 16u; i++) {
        cbx->vbo_valid &= ~(1u << (first + i));
    }
    record_buf_ranges(c, CMD_BIND_VERTEX_BUFFERS, 3, count);
}

static __attribute__((noinline)) void bind_vbo_slow(Cpu * __restrict c, NvnCmdBuf * __restrict cb) {
    CmdRec * __restrict r = rec_alloc_slow(c, cb, CMD_BIND_VERTEX_BUFFERS,
                                           REC_SIZE(sizeof(NvnBufRange)), REC_VSIZE(sizeof(NvnBufRange)), false);
    r->x[0] = c->x[1];
    r->x[1] = 1ull;
    NvnBufRange *br = (NvnBufRange *)r->extra;
    br->address = c->x[2];
    br->size    = c->x[3];
}
NVN_FN(nvnCommandBufferBindVertexBuffer) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    uint32_t idx_hi = (uint32_t)(c->x[1] >> 32);
    uint32_t idx_lo = (uint32_t)c->x[1];
    if (__builtin_expect(idx_hi == 0u && idx_lo < 16u, 1)) {
        uint32_t bit = 1u << idx_lo;
        uint32_t hi  = (uint32_t)(c->x[2] >> 32) | (uint32_t)(c->x[3] >> 32);
        if (__builtin_expect(hi == 0u, 1)) {
            uint32_t a32 = (uint32_t)c->x[2];
            uint32_t z32 = (uint32_t)c->x[3];
            if ((cbx->vbo_valid & bit) && cbx->vbo_addr[idx_lo] == a32 && cbx->vbo_size[idx_lo] == z32) {
                return;
            }
            cbx->vbo_valid       |= bit;
            cbx->vbo_addr[idx_lo] = a32;
            cbx->vbo_size[idx_lo] = z32;
        } else {
            cbx->vbo_valid &= ~bit;
        }
    }
#ifdef __WIIU__
    __asm__ __volatile__("" ::: "memory");
#endif
    CmdRec * __restrict r = rec_try_fast(&cbx->base, CMD_BIND_VERTEX_BUFFERS,
                                         REC_SIZE(sizeof(NvnBufRange)), REC_VSIZE(sizeof(NvnBufRange)));
    if (__builtin_expect(r != NULL, 1)) {
        copy_u64_words((uint32_t *)&r->x[0], (const uint32_t *)&c->x[1], 1u);
        r->x[1] = 1ull;
        copy_u64_words((uint32_t *)r->extra, (const uint32_t *)&c->x[2], 2u);
        return;
    }
    bind_vbo_slow(c, &cbx->base);
}

NVN_FN(nvnCommandBufferBindUniformBuffers) {
    uint64_t stg64 = c->x[1];
    uint32_t first = (uint32_t)c->x[2];
    uint32_t count = (uint32_t)c->x[3];
    if (__builtin_expect(count == 0u, 0)) return;
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    if (__builtin_expect((uint32_t)(stg64 >> 32) == 0u && (uint32_t)stg64 < 2u, 1)) {
        uint32_t s = (uint32_t)stg64;
        uint64_t base = c->x[4];
        if (__builtin_expect(first < 16u && count <= 16u - first, 1)) {
            NvnBufRange tmp[16];
            bool all_same = true;
            if (__builtin_expect(base != 0ull, 1)) {
                const uint8_t * __restrict src = c->mem + (uint32_t)base;
                for (uint32_t i = 0; i < count; i++) {
                    uint32_t sl   = first + i;
                    uint64_t addr = le_ld64(src + i * 16u + 0u);
                    uint64_t sz   = le_ld64(src + i * 16u + 8u);
                    tmp[i].address = addr;
                    tmp[i].size    = sz;
                    uint32_t hi   = (uint32_t)(addr >> 32) | (uint32_t)(sz >> 32);
                    uint32_t bit  = 1u << sl;
                    if (__builtin_expect(hi == 0u, 1)) {
                        uint32_t a32 = (uint32_t)addr, z32 = (uint32_t)sz;
                        if (!(cbx->ubo_valid[s] & bit) ||
                            cbx->ubo_addr[s][sl] != a32 || cbx->ubo_size[s][sl] != z32) {
                            all_same = false;
                            cbx->ubo_valid[s]   |= bit;
                            cbx->ubo_addr[s][sl] = a32;
                            cbx->ubo_size[s][sl] = z32;
                        }
                    } else {
                        all_same = false;
                        cbx->ubo_valid[s] &= ~bit;
                    }
                }
            } else {
                for (uint32_t i = 0; i < count; i++) {
                    uint32_t sl  = first + i;
                    uint32_t bit = 1u << sl;
                    tmp[i].address = 0ull;
                    tmp[i].size    = 0ull;
                    if (!(cbx->ubo_valid[s] & bit) ||
                        cbx->ubo_addr[s][sl] != 0u || cbx->ubo_size[s][sl] != 0u) {
                        all_same = false;
                        cbx->ubo_valid[s]   |= bit;
                        cbx->ubo_addr[s][sl] = 0u;
                        cbx->ubo_size[s][sl] = 0u;
                    }
                }
            }
            if (all_same) return;
            uint32_t extra = count * (uint32_t)sizeof(NvnBufRange);
            CmdRec * __restrict r = rec_alloc(c, &cbx->base, CMD_BIND_UNIFORM_BUFFERS, extra, false);
            r->x[0] = c->x[1];
            r->x[1] = c->x[2];
            r->x[2] = c->x[3];
            r->x[3] = c->x[4];
            memcpy(r->extra, tmp, extra);
            return;
        }
        for (uint32_t i = 0; i < count && (first + i) < 16u; i++) {
            cbx->ubo_valid[s] &= ~(1u << (first + i));
        }
    }
    record_buf_ranges(c, CMD_BIND_UNIFORM_BUFFERS, 4, count);
}

static __attribute__((noinline)) void bind_ubo_slow(Cpu * __restrict c, NvnCmdBuf * __restrict cb) {
    CmdRec * __restrict r = rec_alloc_slow(c, cb, CMD_BIND_UNIFORM_BUFFERS,
                                           REC_SIZE(sizeof(NvnBufRange)), REC_VSIZE(sizeof(NvnBufRange)), false);
    r->x[0] = c->x[1];
    r->x[1] = c->x[2];
    r->x[2] = 1ull;
    NvnBufRange *br = (NvnBufRange *)r->extra;
    br->address = c->x[3];
    br->size    = c->x[4];
}
NVN_PUB_FN(nvnCommandBufferBindUniformBuffer) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    uint32_t s_hi = (uint32_t)(c->x[1] >> 32) | (uint32_t)(c->x[2] >> 32);
    uint32_t s    = (uint32_t)c->x[1];
    uint32_t i    = (uint32_t)c->x[2];
    if (__builtin_expect(s_hi == 0u && s < 2u && i < 16u, 1)) {
        uint32_t bit = 1u << i;
        uint32_t hi  = (uint32_t)(c->x[3] >> 32) | (uint32_t)(c->x[4] >> 32);
        if (__builtin_expect(hi == 0u, 1)) {
            uint32_t a32 = (uint32_t)c->x[3];
            uint32_t z32 = (uint32_t)c->x[4];
            if ((cbx->ubo_valid[s] & bit) &&
                cbx->ubo_addr[s][i] == a32 && cbx->ubo_size[s][i] == z32) {
                return;
            }
            cbx->ubo_valid[s]  |= bit;
            cbx->ubo_addr[s][i] = a32;
            cbx->ubo_size[s][i] = z32;
        } else {
            cbx->ubo_valid[s] &= ~bit;
        }
    }
#ifdef __WIIU__
    __asm__ __volatile__("" ::: "memory");
#endif
    CmdRec * __restrict r = rec_try_fast(&cbx->base, CMD_BIND_UNIFORM_BUFFERS,
                                         REC_SIZE(sizeof(NvnBufRange)), REC_VSIZE(sizeof(NvnBufRange)));
    if (__builtin_expect(r != NULL, 1)) {
        copy_u64_words((uint32_t *)&r->x[0], (const uint32_t *)&c->x[1], 2u);
        r->x[2] = 1ull;
        copy_u64_words((uint32_t *)r->extra, (const uint32_t *)&c->x[3], 2u);
        return;
    }
    bind_ubo_slow(c, &cbx->base);
}

NVN_FN(nvnCommandBufferBindStorageBuffers) {
    uint32_t count = (uint32_t)A(3);
    if (__builtin_expect(count == 0u, 0)) return;
    record_buf_ranges(c, CMD_BIND_STORAGE_BUFFERS, 4, count);
}
static __attribute__((noinline)) void bind_ssbo_slow(Cpu * __restrict c, NvnCmdBuf * __restrict cb) {
    CmdRec * __restrict r = rec_alloc_slow(c, cb, CMD_BIND_STORAGE_BUFFERS,
                                           REC_SIZE(sizeof(NvnBufRange)), REC_VSIZE(sizeof(NvnBufRange)), false);
    r->x[0] = c->x[1];
    r->x[1] = c->x[2];
    r->x[2] = 1ull;
    NvnBufRange *br = (NvnBufRange *)r->extra;
    br->address = c->x[3];
    br->size    = c->x[4];
}
NVN_FN(nvnCommandBufferBindStorageBuffer) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    CmdRec * __restrict r = rec_try_fast(&cbx->base, CMD_BIND_STORAGE_BUFFERS,
                                         REC_SIZE(sizeof(NvnBufRange)), REC_VSIZE(sizeof(NvnBufRange)));
    if (__builtin_expect(r != NULL, 1)) {
        r->x[0] = c->x[1];
        r->x[1] = c->x[2];
        r->x[2] = 1ull;
        NvnBufRange *br = (NvnBufRange *)r->extra;
        br->address = c->x[3];
        br->size    = c->x[4];
        return;
    }
    bind_ssbo_slow(c, &cbx->base);
}

static void bind_textures_common(Cpu * __restrict c) {
    uint64_t stg64 = c->x[1];
    uint32_t first = (uint32_t)c->x[2];
    uint32_t count = (uint32_t)c->x[3];
    if (__builtin_expect(count == 0u, 0)) return;
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    if (__builtin_expect((uint32_t)(stg64 >> 32) == 0u && (uint32_t)stg64 < 2u, 1)) {
        uint32_t s = (uint32_t)stg64;
        uint64_t base = c->x[4];
        if (__builtin_expect(first < 32u && count <= 32u - first, 1)) {
            uint64_t tmp[32];
            bool all_same = true;
            if (__builtin_expect(base != 0ull, 1)) {
                const uint8_t * __restrict src = c->mem + (uint32_t)base;
                for (uint32_t i = 0; i < count; i++) {
                    uint32_t sl  = first + i;
                    uint64_t h   = le_ld64(src + i * 8u);
                    tmp[i]       = h;
                    uint32_t bit = 1u << sl;
                    if (!(cbx->tex_valid[s] & bit) || cbx->tex_handle[s][sl] != h) {
                        all_same = false;
                        cbx->tex_valid[s]     |= bit;
                        cbx->tex_handle[s][sl] = h;
                    }
                }
            } else {
                for (uint32_t i = 0; i < count; i++) {
                    uint32_t sl  = first + i;
                    uint32_t bit = 1u << sl;
                    tmp[i]       = 0ull;
                    if (!(cbx->tex_valid[s] & bit) || cbx->tex_handle[s][sl] != 0ull) {
                        all_same = false;
                        cbx->tex_valid[s]     |= bit;
                        cbx->tex_handle[s][sl] = 0ull;
                    }
                }
            }
            if (all_same) return;
            uint32_t extra = count * 8u;
            CmdRec * __restrict r = rec_alloc(c, &cbx->base, CMD_BIND_TEXTURES, extra, false);
            r->x[0] = c->x[1];
            r->x[1] = c->x[2];
            r->x[2] = c->x[3];
            r->x[3] = c->x[4];
            memcpy(r->extra, tmp, extra);
            return;
        }
        for (uint32_t i = 0; i < count && (first + i) < 32u; i++) {
            cbx->tex_valid[s] &= ~(1u << (first + i));
        }
    }
    record_u64_array(c, CMD_BIND_TEXTURES, 4, count);
}

static __attribute__((noinline)) void bind_tex_slow(Cpu * __restrict c, NvnCmdBuf * __restrict cb) {
    CmdRec * __restrict r = rec_alloc_slow(c, cb, CMD_BIND_TEXTURES, REC_SIZE(8u), REC_VSIZE(8u), false);
    r->x[0] = c->x[1];
    r->x[1] = c->x[2];
    r->x[2] = 1ull;
    uint64_t h = c->x[3];
    memcpy(r->extra, &h, 8u);
}

static inline void bind_texture_single(Cpu * __restrict c) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    uint32_t s_hi = (uint32_t)(c->x[1] >> 32) | (uint32_t)(c->x[2] >> 32);
    uint32_t s    = (uint32_t)c->x[1];
    uint32_t i    = (uint32_t)c->x[2];
    if (__builtin_expect(s_hi == 0u && s < 2u && i < 32u, 1)) {
        uint64_t h   = c->x[3];
        uint32_t bit = 1u << i;
        if ((cbx->tex_valid[s] & bit) && cbx->tex_handle[s][i] == h) {
            return;
        }
        cbx->tex_valid[s]    |= bit;
        cbx->tex_handle[s][i] = h;
    }
#ifdef __WIIU__
    __asm__ __volatile__("" ::: "memory");
#endif
    CmdRec * __restrict r = rec_try_fast(&cbx->base, CMD_BIND_TEXTURES, REC_SIZE(8u), REC_VSIZE(8u));
    if (__builtin_expect(r != NULL, 1)) {
        copy_u64_words((uint32_t *)&r->x[0], (const uint32_t *)&c->x[1], 2u);
        r->x[2] = 1ull;
        copy_u64_words((uint32_t *)r->extra, (const uint32_t *)&c->x[3], 1u);
        return;
    }
    bind_tex_slow(c, &cbx->base);
}

NVN_FN(nvnCommandBufferBindTextures)         { bind_textures_common(c); }
NVN_PUB_FN(nvnCommandBufferBindTexture)          { bind_texture_single(c); }
NVN_FN(nvnCommandBufferBindSeparateTextures) { bind_textures_common(c); }
NVN_FN(nvnCommandBufferBindSeparateTexture)  { bind_texture_single(c); }

NVN_FN(nvnCommandBufferBindImages) {
    record_u64_array(c, CMD_BIND_IMAGES, 4, (uint32_t)A(3));
}
NVN_FN(nvnCommandBufferBindImage) {
    CmdRec *r = record_int(c, CMD_BIND_IMAGES, 8);
    r->x[0] = c->x[1];
    r->x[1] = c->x[2];
    r->x[2] = 1;
    memcpy(r->extra, &c->x[3], 8);
}

NVN_FN(nvnCommandBufferBindSeparateSamplers)          { (void)c; }
NVN_FN(nvnCommandBufferBindSeparateSampler)           { (void)c; }
NVN_FN(nvnCommandBufferBindTransformFeedbackBuffers)  { (void)c; }
NVN_FN(nvnCommandBufferBindTransformFeedbackBuffer)   { (void)c; }
NVN_FN(nvnCommandBufferBindCoverageModulationTable)   { (void)c; }

NVN_FN(nvnCommandBufferSetTexturePool) {
    NvnCmdBufEx *cbx = cbx_of_c(c);
    dedup_reset(cbx);
    CmdRec *r = record_int(c, CMD_SET_TEXTURE_POOL, 0);
    r->x[0] = (uint64_t)(uintptr_t)HOST(NvnDescPool, c->x[1]);
}
NVN_FN(nvnCommandBufferSetSamplerPool) {
    NvnCmdBufEx *cbx = cbx_of_c(c);
    dedup_reset(cbx);
    CmdRec *r = record_int(c, CMD_SET_SAMPLER_POOL, 0);
    r->x[0] = (uint64_t)(uintptr_t)HOST(NvnDescPool, c->x[1]);
}

// SetRenderTargets(cmd, n, colors[], colorViews[], depth, depthView)
NVN_PUB_FN(nvnCommandBufferSetRenderTargets) {
    NvnCmdBufEx *cbx = cbx_of_c(c);
    dedup_reset(cbx);
    int n = (int)c->x[1];
    if (n < 0) n = 0;
    if (n > 8) n = 8;
    NvnRtRec rt;
    memset(&rt, 0, sizeof rt);
    uint64_t colors_ga = c->x[2];
    uint64_t views_ga  = c->x[3];
    for (int i = 0; i < n; i++) {
        uint64_t ctex_ga = colors_ga ? g_ld64(colors_ga + (uint64_t)i * 8ull) : 0ull;
        rt.tex[i] = ctex_ga ? HOST(NvnTexture, ctex_ga) : NULL;
        uint64_t v_ga = views_ga ? g_ld64(views_ga + (uint64_t)i * 8ull) : 0ull;
        if (v_ga) {
            rt.has_view[i] = 1;
            nvn_read_texture_view(v_ga, &rt.views[i]);
            nvn_texture_note_view(rt.tex[i], &rt.views[i]);
        }
    }
    rt.depth = c->x[4] ? HOST(NvnTexture, c->x[4]) : NULL;
    if (c->x[5]) {
        rt.has_dview = 1;
        nvn_read_texture_view(c->x[5], &rt.dview);
        nvn_texture_note_view(rt.depth, &rt.dview);
    }
    CmdRec *r = record_int(c, CMD_SET_RENDER_TARGETS, (uint32_t)sizeof rt);
    r->x[0] = (uint64_t)n;
    memcpy(r->extra, &rt, sizeof rt);
}

// Viewports / scissors / depth ranges
NVN_FN(nvnCommandBufferSetViewports) { record_f32_array(c, CMD_SET_VIEWPORTS, 3, (uint32_t)A(2) * 4u); }
NVN_FN(nvnCommandBufferSetViewport) {
    CmdRec *r = record_int(c, CMD_SET_VIEWPORTS, 16);
    float v[4] = {
        (float)(int32_t)c->x[1], (float)(int32_t)c->x[2],
        (float)(int32_t)c->x[3], (float)(int32_t)c->x[4]
    };
    r->x[0] = 0;
    r->x[1] = 1;
    memcpy(r->extra, v, 16);
}
NVN_FN(nvnCommandBufferSetScissors) { record_u32_array(c, CMD_SET_SCISSORS, 3, (uint32_t)A(2) * 4u); }
NVN_FN(nvnCommandBufferSetScissor) {
    CmdRec *r = record_int(c, CMD_SET_SCISSORS, 16);
    int32_t v[4] = { (int32_t)c->x[1], (int32_t)c->x[2], (int32_t)c->x[3], (int32_t)c->x[4] };
    r->x[0] = 0;
    r->x[1] = 1;
    memcpy(r->extra, v, 16);
}
NVN_FN(nvnCommandBufferSetDepthRanges) { record_f32_array(c, CMD_SET_DEPTH_RANGES, 3, (uint32_t)A(2) * 2u); }
NVN_FN(nvnCommandBufferSetDepthRange) {
    // Capture float args before potential OOM guest_call in rec_alloc_slow
    float dr[2] = { v_getf32(&c->v[0], 0), v_getf32(&c->v[1], 0) };
    CmdRec *r = record_int(c, CMD_SET_DEPTH_RANGES, 8);
    r->x[0] = 0;
    r->x[1] = 1;
    memcpy(r->extra, dr, 8);
}
NVN_PUB_FN(nvnCommandBufferSetBlendColor)      { record_f32_array(c, CMD_SET_BLEND_COLOR, 1, 4); }
NVN_PUB_FN(nvnCommandBufferSetStencilRef)      { CmdRec *r = record_int(c, CMD_SET_STENCIL, 0); r->x[6] = 0; }
NVN_PUB_FN(nvnCommandBufferSetStencilMask)     { CmdRec *r = record_int(c, CMD_SET_STENCIL, 0); r->x[6] = 1; }
NVN_PUB_FN(nvnCommandBufferSetStencilValueMask){ CmdRec *r = record_int(c, CMD_SET_STENCIL, 0); r->x[6] = 2; }

PLAIN_INT(nvnCommandBufferSetPrimitiveRestart,      CMD_SET_PRIMITIVE_RESTART)
PLAIN_FLT(nvnCommandBufferSetAlphaRef,              CMD_SET_ALPHA_REF)
PLAIN_FLT(nvnCommandBufferSetDepthBounds,           CMD_SET_DEPTH_BOUNDS)
PLAIN_FLT_PUB(nvnCommandBufferSetPolygonOffsetClamp, CMD_SET_POLYGON_OFFSET)
PLAIN_FLT(nvnCommandBufferSetLineWidth,             CMD_SET_LINE_WIDTH)
PLAIN_FLT(nvnCommandBufferSetPointSize,             CMD_SET_POINT_SIZE)
PLAIN_INT(nvnCommandBufferSetSampleMask,            CMD_SET_SAMPLE_MASK)
PLAIN_INT_PUB(nvnCommandBufferSetRenderEnable,      CMD_SET_RENDER_ENABLE)
PLAIN_INT(nvnCommandBufferSetRenderEnableConditional, CMD_SET_RENDER_ENABLE_CONDITIONAL)

NVN_PUB_FN(nvnCommandBufferSetDepthClamp)              { (void)c; }
NVN_FN(nvnCommandBufferSetRasterizerDiscard)       { (void)c; }
NVN_FN(nvnCommandBufferSetConservativeRasterEnable){ (void)c; }
NVN_FN(nvnCommandBufferSetConservativeRasterDilate){ (void)c; }
NVN_FN(nvnCommandBufferSetSubpixelPrecisionBias)   { (void)c; }
NVN_FN(nvnCommandBufferSetViewportSwizzles)        { (void)c; }
NVN_FN(nvnCommandBufferSetStencilCullCriteria)     { (void)c; }
NVN_FN(nvnCommandBufferSetColorReductionEnable)    { (void)c; }
NVN_FN(nvnCommandBufferSetColorReductionThresholds){ (void)c; }
NVN_FN(nvnCommandBufferSetTiledCacheAction)        { (void)c; }
NVN_FN(nvnCommandBufferSetTiledCacheTileSize)      { (void)c; }
NVN_FN(nvnCommandBufferSetShaderScratchMemory)     { (void)c; }
NVN_FN(nvnCommandBufferSetPatchSize)               { (void)c; }
NVN_FN(nvnCommandBufferSetInnerTessellationLevels) { (void)c; }
NVN_FN(nvnCommandBufferSetOuterTessellationLevels) { (void)c; }
NVN_FN(nvnCommandBufferSetProgramSubroutines)      { (void)c; }
NVN_FN(nvnCommandBufferSaveZCullData)              { (void)c; }
NVN_FN(nvnCommandBufferRestoreZCullData)           { (void)c; }

NVN_FN(nvnCommandBufferSetCopyRowStride) {
    NvnCmdBufEx *cbx = cbx_of_c(c);
    if (!cbx) return;
    cbx->base.copy_row_stride = c->x[1];
    CmdRec *r = record_int(c, CMD_SET_COPY_STRIDES, 0);
    r->x[0] = cbx->base.copy_row_stride;
    r->x[1] = cbx->base.copy_image_stride;
}
NVN_FN(nvnCommandBufferSetCopyImageStride) {
    NvnCmdBufEx *cbx = cbx_of_c(c);
    if (!cbx) return;
    cbx->base.copy_image_stride = c->x[1];
    CmdRec *r = record_int(c, CMD_SET_COPY_STRIDES, 0);
    r->x[0] = cbx->base.copy_row_stride;
    r->x[1] = cbx->base.copy_image_stride;
}
NVN_FN(nvnCommandBufferGetCopyRowStride)   { NvnCmdBuf *cb = cb_of_c(c, A(0)); RET(cb ? cb->copy_row_stride : 0ull); }
NVN_FN(nvnCommandBufferGetCopyImageStride) { NvnCmdBuf *cb = cb_of_c(c, A(0)); RET(cb ? cb->copy_image_stride : 0ull); }

// ================================================================== clears
NVN_FN(nvnCommandBufferClearColor)   { CmdRec *r = record_f32_array(c, CMD_CLEAR_COLOR, 2, 4); r->x[5] = 0; }
NVN_FN(nvnCommandBufferClearColori)  { CmdRec *r = record_u32_array(c, CMD_CLEAR_COLOR, 2, 4); r->x[5] = 1; }
NVN_FN(nvnCommandBufferClearColorui) { CmdRec *r = record_u32_array(c, CMD_CLEAR_COLOR, 2, 4); r->x[5] = 2; }
PLAIN_FLT(nvnCommandBufferClearDepthStencil, CMD_CLEAR_DEPTH_STENCIL)

static void clear_texture(Cpu *c, int kind) {
    NvnClearTexRec ct;
    memset(&ct, 0, sizeof ct);
    ct.tex = c->x[1] ? HOST(NvnTexture, c->x[1]) : NULL;
    if (c->x[2]) {
        ct.has_view = 1;
        nvn_read_texture_view(c->x[2], &ct.view);
        nvn_texture_note_view(ct.tex, &ct.view);
    }
    if (c->x[3]) {
        const uint8_t *rp = c->mem + (uint32_t)c->x[3];
        for (int i = 0; i < 6; i++) ct.region[i] = (int32_t)le_ld32(rp + i * 4u);
    }
    if (c->x[4]) {
        const uint8_t *cp = c->mem + (uint32_t)c->x[4];
        for (int i = 0; i < 4; i++) ct.color_u32[i] = le_ld32(cp + i * 4u);
    }
    CmdRec *r = record_int(c, CMD_CLEAR_TEXTURE, (uint32_t)sizeof ct);
    r->x[6] = (uint64_t)kind;
    memcpy(r->extra, &ct, sizeof ct);
}
NVN_FN(nvnCommandBufferClearTexture)   { clear_texture(c, 0); }
NVN_FN(nvnCommandBufferClearTexturei)  { clear_texture(c, 1); }
NVN_FN(nvnCommandBufferClearTextureui) { clear_texture(c, 2); }
NVN_FN(nvnCommandBufferClearBuffer) {
    dedup_reset(cbx_of_c(c));
    record_int(c, CMD_CLEAR_BUFFER, 0);
}

NVN_FN(nvnCommandBufferDiscardColor)        { (void)c; }
NVN_FN(nvnCommandBufferDiscardDepthStencil) { (void)c; }

// ================================================================== draws & compute (hot zero-frame paths)
static __attribute__((noinline)) void draw_arrays_slow(Cpu * __restrict c, NvnCmdBuf * __restrict cb, bool instanced) {
    CmdRec * __restrict r = rec_alloc_slow(c, cb, CMD_DRAW_ARRAYS, REC_SIZE(0), REC_VSIZE(0), false);
    r->x[0] = c->x[1];
    r->x[1] = c->x[2];
    r->x[2] = c->x[3];
    r->x[3] = instanced ? c->x[4] : 0ull;
    r->x[4] = instanced ? c->x[5] : 1ull;
}
NVN_FN(nvnCommandBufferDrawArrays) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    note_draw(cbx);
    CmdRec * __restrict r = rec_try_fast(&cbx->base, CMD_DRAW_ARRAYS, REC_SIZE(0), REC_VSIZE(0));
    if (__builtin_expect(r != NULL, 1)) {
        copy_u64_words((uint32_t *)&r->x[0], (const uint32_t *)&c->x[1], 3u);
        r->x[3] = 0ull;
        r->x[4] = 1ull;
        return;
    }
    draw_arrays_slow(c, &cbx->base, false);
}
NVN_FN(nvnCommandBufferDrawArraysInstanced) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    note_draw(cbx);
    CmdRec * __restrict r = rec_try_fast(&cbx->base, CMD_DRAW_ARRAYS, REC_SIZE(0), REC_VSIZE(0));
    if (__builtin_expect(r != NULL, 1)) {
        copy_u64_words((uint32_t *)&r->x[0], (const uint32_t *)&c->x[1], 5u);
        return;
    }
    draw_arrays_slow(c, &cbx->base, true);
}

static __attribute__((noinline)) void draw_elements_slow(Cpu * __restrict c, NvnCmdBuf * __restrict cb, uint32_t kind) {
    CmdRec * __restrict r = rec_alloc_slow(c, cb, CMD_DRAW_ELEMENTS, REC_SIZE(0), REC_VSIZE(0), false);
    r->x[0] = c->x[1];
    r->x[1] = c->x[2];
    r->x[2] = c->x[3];
    r->x[3] = c->x[4];
    if (kind == 0u) {
        r->x[4] = 0ull;
        r->x[5] = 0ull;
        r->x[6] = 1ull;
    } else if (kind == 1u) {
        r->x[4] = c->x[5];
        r->x[5] = 0ull;
        r->x[6] = 1ull;
    } else {
        r->x[4] = c->x[5];
        r->x[5] = c->x[6];
        r->x[6] = c->x[7];
    }
}
NVN_FN(nvnCommandBufferDrawElements) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    note_draw(cbx);
    CmdRec * __restrict r = rec_try_fast(&cbx->base, CMD_DRAW_ELEMENTS, REC_SIZE(0), REC_VSIZE(0));
    if (__builtin_expect(r != NULL, 1)) {
        copy_u64_words((uint32_t *)&r->x[0], (const uint32_t *)&c->x[1], 4u);
        r->x[4] = 0ull; // base vertex
        r->x[5] = 0ull; // base instance
        r->x[6] = 1ull; // instance count
        return;
    }
    draw_elements_slow(c, &cbx->base, 0u);
}
NVN_FN(nvnCommandBufferDrawElementsBaseVertex) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    note_draw(cbx);
    CmdRec * __restrict r = rec_try_fast(&cbx->base, CMD_DRAW_ELEMENTS, REC_SIZE(0), REC_VSIZE(0));
    if (__builtin_expect(r != NULL, 1)) {
        copy_u64_words((uint32_t *)&r->x[0], (const uint32_t *)&c->x[1], 5u);
        r->x[5] = 0ull;
        r->x[6] = 1ull;
        return;
    }
    draw_elements_slow(c, &cbx->base, 1u);
}
NVN_FN(nvnCommandBufferDrawElementsInstanced) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    note_draw(cbx);
    CmdRec * __restrict r = rec_try_fast(&cbx->base, CMD_DRAW_ELEMENTS, REC_SIZE(0), REC_VSIZE(0));
    if (__builtin_expect(r != NULL, 1)) {
        copy_u64_words((uint32_t *)&r->x[0], (const uint32_t *)&c->x[1], 7u);
        return;
    }
    draw_elements_slow(c, &cbx->base, 2u);
}
NVN_FN(nvnCommandBufferDrawArraysIndirect)   { note_draw(cbx_of_c(c)); record_int(c, CMD_DRAW_ARRAYS_INDIRECT, 0); }
NVN_FN(nvnCommandBufferDrawElementsIndirect) { note_draw(cbx_of_c(c)); record_int(c, CMD_DRAW_ELEMENTS_INDIRECT, 0); }
NVN_FN(nvnCommandBufferMultiDrawArraysIndirectCount)   { (void)c; }
NVN_FN(nvnCommandBufferMultiDrawElementsIndirectCount) { (void)c; }
NVN_FN(nvnCommandBufferDrawTransformFeedback)          { (void)c; }
NVN_FN(nvnCommandBufferDrawTexture)                    { (void)c; }
NVN_FN(nvnCommandBufferDispatchCompute) {
    dedup_reset(cbx_of_c(c));
    record_int(c, CMD_DISPATCH, 0);
}
NVN_FN(nvnCommandBufferDispatchComputeIndirect) {
    dedup_reset(cbx_of_c(c));
    record_int(c, CMD_DISPATCH_INDIRECT, 0);
}
NVN_FN(nvnCommandBufferBeginTransformFeedback)  { (void)c; }
NVN_FN(nvnCommandBufferEndTransformFeedback)    { (void)c; }
NVN_FN(nvnCommandBufferPauseTransformFeedback)  { (void)c; }
NVN_FN(nvnCommandBufferResumeTransformFeedback) { (void)c; }

// ================================================================== copies
static void tex_ref_fill(const Cpu * __restrict c, NvnTexRefRec *t, uint64_t tex_ga, uint64_t view_ga, uint64_t region_ga) {
    memset(t, 0, sizeof *t);
    t->tex = tex_ga ? HOST(NvnTexture, tex_ga) : NULL;
    if (view_ga) {
        t->has_view = 1;
        nvn_read_texture_view(view_ga, &t->view);
        nvn_texture_note_view(t->tex, &t->view);
    }
    if (region_ga) {
        const uint8_t *rp = c->mem + (uint32_t)region_ga;
        for (int i = 0; i < 6; i++) t->region[i] = (int32_t)le_ld32(rp + (uint32_t)i * 4u);
    }
}

NVN_FN(nvnCommandBufferCopyBufferToTexture) {
    NvnTexRefRec t;
    tex_ref_fill(c, &t, c->x[2], c->x[3], c->x[4]);
    CmdRec *r = record_int(c, CMD_COPY_BUFFER_TO_TEXTURE, (uint32_t)sizeof t);
    memcpy(r->extra, &t, sizeof t);
}
NVN_FN(nvnCommandBufferCopyTextureToBuffer) {
    dedup_reset(cbx_of_c(c));
    NvnTexRefRec t;
    tex_ref_fill(c, &t, c->x[1], c->x[2], c->x[3]);
    CmdRec *r = record_int(c, CMD_COPY_TEXTURE_TO_BUFFER, (uint32_t)sizeof t);
    memcpy(r->extra, &t, sizeof t);
}
NVN_FN(nvnCommandBufferCopyTextureToTexture) {
    NvnTexRefRec t[2];
    tex_ref_fill(c, &t[0], c->x[1], c->x[2], c->x[3]);
    tex_ref_fill(c, &t[1], c->x[4], c->x[5], c->x[6]);
    CmdRec *r = record_int(c, CMD_COPY_TEXTURE_TO_TEXTURE, (uint32_t)sizeof t);
    memcpy(r->extra, t, sizeof t);
}
NVN_FN(nvnCommandBufferCopyBufferToBuffer) {
    dedup_reset(cbx_of_c(c));
    record_int(c, CMD_COPY_BUFFER_TO_BUFFER, 0);
}
NVN_FN(nvnCommandBufferDownsample) {
    NvnTexRefRec t[2];
    tex_ref_fill(c, &t[0], c->x[1], 0, 0);
    tex_ref_fill(c, &t[1], c->x[2], 0, 0);
    CmdRec *r = record_int(c, CMD_DOWNSAMPLE, (uint32_t)sizeof t);
    memcpy(r->extra, t, sizeof t);
}
NVN_FN(nvnCommandBufferDownsampleTextureView) {
    NvnTexRefRec t[2];
    tex_ref_fill(c, &t[0], c->x[1], c->x[2], 0);
    tex_ref_fill(c, &t[1], c->x[3], c->x[4], 0);
    CmdRec *r = record_int(c, CMD_DOWNSAMPLE, (uint32_t)sizeof t);
    memcpy(r->extra, t, sizeof t);
}
NVN_FN(nvnCommandBufferTiledDownsample)            { (void)c; }
NVN_FN(nvnCommandBufferTiledDownsampleTextureView) { (void)c; }
NVN_FN(nvnCommandBufferResolveDepthBuffer)         { (void)c; }
// UpdateUniformBuffer: payload bytes are raw LE bytes written into guest UBO memory
NVN_FN(nvnCommandBufferUpdateUniformBuffer) {
    dedup_reset(cbx_of_c(c));
    record_raw_bytes(c, CMD_UPDATE_UNIFORM_BUFFER, 5, (uint32_t)A(4));
}

// ================================================================== sync & misc
NVN_FN(nvnCommandBufferFenceSync) {
    NvnCmdBufEx *cbx = cbx_of_c(c);
    nvn_sync_mark_pending(c->x[1]);
    if (cbx) rec_note_fence(cbx, c->x[1]);
    record_int(c, CMD_FENCE_SYNC, 0);
}
NVN_FN(nvnCommandBufferWaitSync)  { dedup_reset(cbx_of_c(c)); record_int(c, CMD_WAIT_SYNC, 0); }
NVN_PUB_FN(nvnCommandBufferBarrier)   { dedup_reset(cbx_of_c(c)); record_int(c, CMD_BARRIER, 0); }
PLAIN_INT(nvnCommandBufferSignalEvent, CMD_SIGNAL_EVENT)
NVN_FN(nvnCommandBufferWaitEvent) { dedup_reset(cbx_of_c(c)); record_int(c, CMD_WAIT_EVENT, 0); }
NVN_FN(nvnCommandBufferReportCounter) { record_int(c, CMD_REPORT_COUNTER, 0); }
NVN_FN(nvnCommandBufferReportValue)   { record_int(c, CMD_REPORT_VALUE, 0); }
NVN_FN(nvnCommandBufferResetCounter)  { (void)c; }

static __attribute__((noinline)) void call_cmd_1_slow(Cpu * __restrict c, NvnCmdBuf * __restrict cb) {
    uint64_t h = le_ld64(c->mem + (uint32_t)c->x[2]);
    CmdRec * __restrict r = rec_alloc_slow(c, cb, CMD_CALL, REC_SIZE(8u), REC_VSIZE(8u), false);
    r->x[0] = 1ull;
    memcpy(r->extra, &h, 8u);
}
NVN_PUB_FN(nvnCommandBufferCallCommands) {
    NvnCmdBufEx * __restrict cbx = cbx_of_c(c);
    dedup_reset(cbx);
    uint32_t n = (uint32_t)c->x[1];
    if (__builtin_expect(n == 1u && c->x[2] != 0ull, 1)) {
        uint64_t h = le_ld64(c->mem + (uint32_t)c->x[2]);
        if (h) {
            const CmdRec *sh = (const CmdRec *)(uintptr_t)h;
            if (sh->op == CMD_NOP) {
                uint32_t sd = 0u;
                memcpy(&sd, &sh->f[0], 4u);
                cbx->rec_draws += sd;
            }
            rec_note_call(cbx, h);
        }
        CmdRec * __restrict r = rec_try_fast(&cbx->base, CMD_CALL, REC_SIZE(8u), REC_VSIZE(8u));
        if (__builtin_expect(r != NULL, 1)) {
            r->x[0] = 1ull;
            memcpy(r->extra, &h, 8u);
            return;
        }
        call_cmd_1_slow(c, &cbx->base);
        return;
    }
    CmdRec *r = record_u64_array(c, CMD_CALL, 2, n);
    if (r) {
        const uint64_t *hs = (const uint64_t *)r->extra;
        for (uint32_t i = 0; i < n; i++) {
            if (!hs[i]) continue;
            const CmdRec *sh = (const CmdRec *)(uintptr_t)hs[i];
            if (sh->op == CMD_NOP) {
                uint32_t sd = 0u;
                memcpy(&sd, &sh->f[0], 4u);
                cbx->rec_draws += sd;
            }
            rec_note_call(cbx, hs[i]);
        }
    }
}
NVN_FN(nvnCommandBufferCopyCommands) {
    NvnCmdBufEx *cbx = cbx_of_c(c);
    if (!cbx) return;
    dedup_reset(cbx);
    NvnCmdBuf *cb = &cbx->base;
    uint32_t n    = (uint32_t)A(1);
    uint64_t handles_ga = A(2);
    if (!handles_ga) return;
    uint64_t handles[64];
    if (n > 64u) n = 64u;
    for (uint32_t i = 0; i < n; i++) handles[i] = g_ld64(handles_ga + (uint64_t)i * 8ull);
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *p = (uint8_t *)(uintptr_t)handles[i];
        if (p && ((const CmdRec *)p)->op == CMD_NOP) {
            uint32_t sd = 0u;
            memcpy(&sd, &((const CmdRec *)p)->f[0], 4u);
            cbx->rec_draws += sd;
        }
        for (int guard = 0; p && guard < 1000000; guard++) {
            const CmdRec *src = (const CmdRec *)p;
            if (src->op == CMD_END) break;
            if (src->op == CMD_JUMP) {
                p = (uint8_t *)(uintptr_t)src->x[0];
                continue;
            }
            uint32_t size = src->size;
            uint32_t op   = src->op;
            if (size < sizeof(CmdRec)) break;
            CmdRec *dst = rec(c, cb, op, size - (uint32_t)sizeof(CmdRec));
            memcpy(dst, p, size);
            if (op == CMD_CALL) {
                uint64_t cnt = dst->x[0];
                if (cnt <= (size - sizeof(CmdRec)) / sizeof(uint64_t)) {
                    const uint64_t *sub = (const uint64_t *)dst->extra;
                    for (uint32_t k = 0u; k < (uint32_t)cnt; k++) rec_note_call(cbx, sub[k]);
                }
            } else if (op == CMD_FENCE_SYNC) {
                rec_note_fence(cbx, dst->x[0]);
            }
            p += size;
        }
    }
}

NVN_FN(nvnCommandBufferInsertDebugMarker)        { (void)c; }
NVN_FN(nvnCommandBufferInsertDebugMarkerDynamic) { (void)c; }
NVN_FN(nvnCommandBufferInsertDebugMarkerStatic)  { (void)c; }
NVN_FN(nvnCommandBufferPushDebugGroup)           { (void)c; }
NVN_FN(nvnCommandBufferPushDebugGroupDynamic)    { (void)c; }
NVN_FN(nvnCommandBufferPushDebugGroupStatic)     { (void)c; }
NVN_FN(nvnCommandBufferPopDebugGroup)            { (void)c; }
NVN_FN(nvnCommandBufferPopDebugGroupId)          { (void)c; }

#define E(name) { #name, hle_##name }

const NvnProcEntry g_nvn_cmdbuf_procs[] = {
    E(nvnCommandBufferInitialize), E(nvnCommandBufferFinalize), E(nvnCommandBufferSetDebugLabel),
    E(nvnCommandBufferAddCommandMemory), E(nvnCommandBufferAddControlMemory),
    E(nvnCommandBufferGetCommandMemorySize), E(nvnCommandBufferGetCommandMemoryUsed),
    E(nvnCommandBufferGetCommandMemoryFree), E(nvnCommandBufferGetControlMemorySize),
    E(nvnCommandBufferGetControlMemoryUsed), E(nvnCommandBufferGetControlMemoryFree),
    E(nvnCommandBufferSetMemoryCallback), E(nvnCommandBufferGetMemoryCallback),
    E(nvnCommandBufferSetMemoryCallbackData), E(nvnCommandBufferGetMemoryCallbackData),
    E(nvnCommandBufferSetCommandMemoryCallbackEnabled),
    E(nvnCommandBufferBeginRecording), E(nvnCommandBufferEndRecording),
    E(nvnCommandBufferIsRecording),

    E(nvnCommandBufferBindProgram), E(nvnCommandBufferBindBlendState),
    E(nvnCommandBufferBindChannelMaskState), E(nvnCommandBufferBindColorState),
    E(nvnCommandBufferBindDepthStencilState), E(nvnCommandBufferBindMultisampleState),
    E(nvnCommandBufferBindPolygonState), E(nvnCommandBufferBindVertexAttribState),
    E(nvnCommandBufferBindVertexStreamState),
    E(nvnCommandBufferBindVertexBuffers), E(nvnCommandBufferBindVertexBuffer),
    E(nvnCommandBufferBindUniformBuffers), E(nvnCommandBufferBindUniformBuffer),
    E(nvnCommandBufferBindStorageBuffers), E(nvnCommandBufferBindStorageBuffer),
    E(nvnCommandBufferBindTextures), E(nvnCommandBufferBindTexture),
    E(nvnCommandBufferBindImages), E(nvnCommandBufferBindImage),
    E(nvnCommandBufferBindSeparateTextures), E(nvnCommandBufferBindSeparateTexture),
    E(nvnCommandBufferBindSeparateSamplers), E(nvnCommandBufferBindSeparateSampler),
    E(nvnCommandBufferBindTransformFeedbackBuffers), E(nvnCommandBufferBindTransformFeedbackBuffer),
    E(nvnCommandBufferBindCoverageModulationTable),
    E(nvnCommandBufferSetTexturePool), E(nvnCommandBufferSetSamplerPool),
    E(nvnCommandBufferSetRenderTargets),
    E(nvnCommandBufferSetViewports), E(nvnCommandBufferSetViewport),
    E(nvnCommandBufferSetScissors), E(nvnCommandBufferSetScissor),
    E(nvnCommandBufferSetDepthRanges), E(nvnCommandBufferSetDepthRange),
    E(nvnCommandBufferSetBlendColor), E(nvnCommandBufferSetStencilRef),
    E(nvnCommandBufferSetStencilMask), E(nvnCommandBufferSetStencilValueMask),
    E(nvnCommandBufferSetPrimitiveRestart), E(nvnCommandBufferSetAlphaRef),
    E(nvnCommandBufferSetDepthBounds), E(nvnCommandBufferSetPolygonOffsetClamp),
    E(nvnCommandBufferSetLineWidth), E(nvnCommandBufferSetPointSize),
    E(nvnCommandBufferSetSampleMask), E(nvnCommandBufferSetRenderEnable),
    E(nvnCommandBufferSetRenderEnableConditional),
    E(nvnCommandBufferSetDepthClamp), E(nvnCommandBufferSetRasterizerDiscard),
    E(nvnCommandBufferSetConservativeRasterEnable), E(nvnCommandBufferSetConservativeRasterDilate),
    E(nvnCommandBufferSetSubpixelPrecisionBias), E(nvnCommandBufferSetViewportSwizzles),
    E(nvnCommandBufferSetStencilCullCriteria), E(nvnCommandBufferSetColorReductionEnable),
    E(nvnCommandBufferSetColorReductionThresholds), E(nvnCommandBufferSetTiledCacheAction),
    E(nvnCommandBufferSetTiledCacheTileSize), E(nvnCommandBufferSetShaderScratchMemory),
    E(nvnCommandBufferSetPatchSize), E(nvnCommandBufferSetInnerTessellationLevels),
    E(nvnCommandBufferSetOuterTessellationLevels), E(nvnCommandBufferSetProgramSubroutines),
    E(nvnCommandBufferSaveZCullData), E(nvnCommandBufferRestoreZCullData),
    E(nvnCommandBufferSetCopyRowStride), E(nvnCommandBufferSetCopyImageStride),
    E(nvnCommandBufferGetCopyRowStride), E(nvnCommandBufferGetCopyImageStride),

    E(nvnCommandBufferClearColor), E(nvnCommandBufferClearColori), E(nvnCommandBufferClearColorui),
    E(nvnCommandBufferClearDepthStencil),
    E(nvnCommandBufferClearTexture), E(nvnCommandBufferClearTexturei), E(nvnCommandBufferClearTextureui),
    E(nvnCommandBufferClearBuffer),
    E(nvnCommandBufferDiscardColor), E(nvnCommandBufferDiscardDepthStencil),

    E(nvnCommandBufferDrawArrays), E(nvnCommandBufferDrawArraysInstanced),
    E(nvnCommandBufferDrawElements), E(nvnCommandBufferDrawElementsBaseVertex),
    E(nvnCommandBufferDrawElementsInstanced),
    E(nvnCommandBufferDrawArraysIndirect), E(nvnCommandBufferDrawElementsIndirect),
    E(nvnCommandBufferMultiDrawArraysIndirectCount), E(nvnCommandBufferMultiDrawElementsIndirectCount),
    E(nvnCommandBufferDrawTransformFeedback), E(nvnCommandBufferDrawTexture),
    E(nvnCommandBufferDispatchCompute), E(nvnCommandBufferDispatchComputeIndirect),
    E(nvnCommandBufferBeginTransformFeedback), E(nvnCommandBufferEndTransformFeedback),
    E(nvnCommandBufferPauseTransformFeedback), E(nvnCommandBufferResumeTransformFeedback),

    E(nvnCommandBufferCopyBufferToTexture), E(nvnCommandBufferCopyTextureToBuffer),
    E(nvnCommandBufferCopyTextureToTexture), E(nvnCommandBufferCopyBufferToBuffer),
    E(nvnCommandBufferDownsample), E(nvnCommandBufferDownsampleTextureView),
    E(nvnCommandBufferTiledDownsample), E(nvnCommandBufferTiledDownsampleTextureView),
    E(nvnCommandBufferResolveDepthBuffer), E(nvnCommandBufferUpdateUniformBuffer),

    E(nvnCommandBufferFenceSync), E(nvnCommandBufferWaitSync), E(nvnCommandBufferBarrier),
    E(nvnCommandBufferSignalEvent), E(nvnCommandBufferWaitEvent),
    E(nvnCommandBufferReportCounter), E(nvnCommandBufferReportValue),
    E(nvnCommandBufferResetCounter),
    E(nvnCommandBufferCallCommands), E(nvnCommandBufferCopyCommands),
    E(nvnCommandBufferInsertDebugMarker), E(nvnCommandBufferInsertDebugMarkerDynamic),
    E(nvnCommandBufferInsertDebugMarkerStatic), E(nvnCommandBufferPushDebugGroup),
    E(nvnCommandBufferPushDebugGroupDynamic), E(nvnCommandBufferPushDebugGroupStatic),
    E(nvnCommandBufferPopDebugGroup), E(nvnCommandBufferPopDebugGroupId),
};
const size_t g_nvn_cmdbuf_proc_count = sizeof(g_nvn_cmdbuf_procs) / sizeof(g_nvn_cmdbuf_procs[0]);
