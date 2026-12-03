// Full HLE replacement for subsdk0 (nn::movie: Extractor, Decoder, Buffer, MediaData).
// Completely eliminates lifting subsdk0!
// On Wii U (__WIIU__), integrates Cafe OS hardware H.264 decoder (h264.rpl / <h264/decode.h>)
// to play pre-transcoded /vol/content/romfs_wiiu/Movie/OpeningMovie.h264 into NV12 frames,
// with graceful instant EOF if the movie file is absent or the player presses A / Plus to skip.
// 100% Big-Endian safe guest memory access.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __WIIU__
#include <coreinit/cache.h>
#include <h264/decode.h>
#include <malloc.h>
#endif

#include "cpu.h"
#include "guest_mem.h"
#include "hle_registry.h"
#include "rt.h"
#include "wiiu_platform.h"

#define MOVIE_STATUS_OK            0u
#define MOVIE_STATUS_EOS           1u
#define MOVIE_STATUS_ERR           0x100bu
#define MOVIE_STATUS_NO_OUT_BUF    0x100eu
#define MOVIE_STATUS_NO_IN_BUF     0x1011u
#define MOVIE_EOS_FLAG             4u

// ============================================================================
// 1. movie::MediaData (host-side key/value store referenced by slot id at self+0)
// ============================================================================
#define MD_MAX_OBJS    64
#define MD_MAX_ENTRIES 24

enum { MD_INT32 = 1, MD_INT64 = 2, MD_STRING = 3, MD_RECT = 4, MD_BUFFER = 5 };

typedef struct {
    char     key[32];
    int      kind;
    int32_t  i32;
    int64_t  i64;
    char     str[64];
    int32_t  rect[4];
    uint64_t buf_ga;
    uint64_t str_ga; // cached guest VA for FindString return pointer
} MdEntry;

typedef struct {
    bool    used;
    int     count;
    MdEntry entries[MD_MAX_ENTRIES];
} MediaDataObj;

static MediaDataObj g_md_pool[MD_MAX_OBJS];
static WiiuMutex   *g_md_lock;

static void md_ensure_lock(void) {
    if (!g_md_lock) g_md_lock = wiiu_mutex_create();
}

static MediaDataObj *md_from_guest(uint64_t ga, bool create) {
    if (!ga) return NULL;
    md_ensure_lock();
    uint32_t id = g_ld32(ga);
    if (id >= 1 && id <= MD_MAX_OBJS && g_md_pool[id - 1].used) {
        return &g_md_pool[id - 1];
    }
    if (!create) return NULL;
    wiiu_mutex_lock(g_md_lock);
    for (uint32_t i = 0; i < MD_MAX_OBJS; i++) {
        if (!g_md_pool[i].used) {
            memset(&g_md_pool[i], 0, sizeof g_md_pool[i]);
            g_md_pool[i].used = true;
            g_st32(ga, i + 1);
            wiiu_mutex_unlock(g_md_lock);
            return &g_md_pool[i];
        }
    }
    wiiu_mutex_unlock(g_md_lock);
    return NULL;
}

static MdEntry *md_find_or_add(MediaDataObj *m, const char *key, bool add) {
    if (!m || !key) return NULL;
    for (int i = 0; i < m->count; i++) {
        if (strcmp(m->entries[i].key, key) == 0) return &m->entries[i];
    }
    if (!add || m->count >= MD_MAX_ENTRIES) return NULL;
    MdEntry *e = &m->entries[m->count++];
    memset(e, 0, sizeof *e);
    snprintf(e->key, sizeof e->key, "%s", key);
    return e;
}

static void md_set_int32_host(uint64_t ga, const char *key, int32_t v) {
    MediaDataObj *m = md_from_guest(ga, true);
    MdEntry *e = md_find_or_add(m, key, true);
    if (e) { e->kind = MD_INT32; e->i32 = v; }
}

static void md_set_int64_host(uint64_t ga, const char *key, int64_t v) {
    MediaDataObj *m = md_from_guest(ga, true);
    MdEntry *e = md_find_or_add(m, key, true);
    if (e) { e->kind = MD_INT64; e->i64 = v; }
}

static void md_set_str_host(uint64_t ga, const char *key, const char *v) {
    MediaDataObj *m = md_from_guest(ga, true);
    MdEntry *e = md_find_or_add(m, key, true);
    if (e && v) {
        e->kind = MD_STRING;
        snprintf(e->str, sizeof e->str, "%s", v);
        if (!e->str_ga) e->str_ga = hle_alloc_guest(64);
        if (e->str_ga) g_write(e->str_ga, e->str, strlen(e->str) + 1);
    }
}

static void md_set_rect_host(uint64_t ga, const char *key, int32_t l, int32_t t, int32_t r, int32_t b) {
    MediaDataObj *m = md_from_guest(ga, true);
    MdEntry *e = md_find_or_add(m, key, true);
    if (e) {
        e->kind = MD_RECT;
        e->rect[0] = l; e->rect[1] = t; e->rect[2] = r; e->rect[3] = b;
    }
}

static bool md_get_int32_host(uint64_t ga, const char *key, int32_t *out) {
    MediaDataObj *m = md_from_guest(ga, false);
    MdEntry *e = md_find_or_add(m, key, false);
    if (!e || e->kind != MD_INT32) return false;
    if (out) *out = e->i32;
    return true;
}

static void hle_md_ctor(Cpu *c) { md_from_guest(c->x[0], true); }
static void hle_md_dtor(Cpu *c) {
    if (!c->x[0]) return;
    uint32_t id = g_ld32(c->x[0]);
    if (id >= 1 && id <= MD_MAX_OBJS) {
        md_ensure_lock();
        wiiu_mutex_lock(g_md_lock);
        g_md_pool[id - 1].used = false;
        g_md_pool[id - 1].count = 0;
        wiiu_mutex_unlock(g_md_lock);
        g_st32(c->x[0], 0);
    }
}
static void hle_md_clear(Cpu *c) {
    MediaDataObj *m = md_from_guest(c->x[0], false);
    if (m) m->count = 0;
}
static void hle_md_find_int32(Cpu *c) {
    const char *key = c->x[1] ? (const char *)g_cptr(c->x[1]) : NULL;
    int32_t v = 0;
    if (md_get_int32_host(c->x[0], key, &v)) {
        if (c->x[2]) g_st32(c->x[2], (uint32_t)v);
        c->x[0] = 1;
    } else {
        c->x[0] = 0;
    }
}
static void hle_md_find_int64(Cpu *c) {
    MediaDataObj *m = md_from_guest(c->x[0], false);
    const char *key = c->x[1] ? (const char *)g_cptr(c->x[1]) : NULL;
    MdEntry *e = md_find_or_add(m, key, false);
    if (e && (e->kind == MD_INT64 || e->kind == MD_INT32)) {
        if (c->x[2]) g_st64(c->x[2], (uint64_t)(e->kind == MD_INT64 ? e->i64 : (int64_t)e->i32));
        c->x[0] = 1;
    } else {
        c->x[0] = 0;
    }
}
static void hle_md_find_str(Cpu *c) {
    MediaDataObj *m = md_from_guest(c->x[0], false);
    const char *key = c->x[1] ? (const char *)g_cptr(c->x[1]) : NULL;
    MdEntry *e = md_find_or_add(m, key, false);
    if (e && e->kind == MD_STRING && e->str_ga) {
        if (c->x[2]) g_st64(c->x[2], e->str_ga);
        c->x[0] = 1;
    } else {
        c->x[0] = 0;
    }
}
static void hle_md_find_rect(Cpu *c) {
    MediaDataObj *m = md_from_guest(c->x[0], false);
    const char *key = c->x[1] ? (const char *)g_cptr(c->x[1]) : NULL;
    MdEntry *e = md_find_or_add(m, key, false);
    if (e && e->kind == MD_RECT) {
        if (c->x[2]) g_st32(c->x[2], (uint32_t)e->rect[0]);
        if (c->x[3]) g_st32(c->x[3], (uint32_t)e->rect[1]);
        if (c->x[4]) g_st32(c->x[4], (uint32_t)e->rect[2]);
        if (c->x[5]) g_st32(c->x[5], (uint32_t)e->rect[3]);
        c->x[0] = 1;
    } else {
        c->x[0] = 0;
    }
}
static void hle_md_find_buf(Cpu *c) {
    MediaDataObj *m = md_from_guest(c->x[0], false);
    const char *key = c->x[1] ? (const char *)g_cptr(c->x[1]) : NULL;
    MdEntry *e = md_find_or_add(m, key, false);
    if (e && e->kind == MD_BUFFER && e->buf_ga) {
        if (c->x[2]) g_st64(c->x[2], e->buf_ga);
        c->x[0] = 1;
    } else {
        c->x[0] = 0;
    }
}
static void hle_md_set_int32(Cpu *c) {
    const char *key = c->x[1] ? (const char *)g_cptr(c->x[1]) : NULL;
    md_set_int32_host(c->x[0], key, (int32_t)c->x[2]);
}
static void hle_md_set_str(Cpu *c) {
    const char *key = c->x[1] ? (const char *)g_cptr(c->x[1]) : NULL;
    const char *val = c->x[2] ? (const char *)g_cptr(c->x[2]) : NULL;
    md_set_str_host(c->x[0], key, val);
}

// ============================================================================
// 2. movie::Buffer (guest struct layout: 0x40 bytes, LE)
//   +0x00 int32 offset, +0x04 int32 size, +0x10 u8 owned,
//   +0x18 u64 capacity, +0x28 u64 base, +0x30 u64 nvn_dev, +0x38 u64 nvn_sync
// ============================================================================
static void hle_buf_ctor(Cpu *c) { if (c->x[0]) g_zero(c->x[0], 0x40); }
static void hle_buf_dtor(Cpu *c) { (void)c; }
static void hle_buf_set_data_cap(Cpu *c) {
    uint64_t b = c->x[0];
    if (!b) return;
    g_st64(b + 0x28, c->x[1]);
    g_st64(b + 0x18, c->x[2]);
    g_st32(b + 0x00, 0);
    g_st32(b + 0x04, (uint32_t)c->x[2]);
    g_st8(b + 0x10, 0);
}
static void hle_buf_set_range(Cpu *c) {
    uint64_t b = c->x[0];
    if (!b) return;
    g_st32(b + 0x00, (uint32_t)c->x[1]);
    g_st32(b + 0x04, (uint32_t)c->x[2]);
}
static void hle_buf_size(Cpu *c)   { c->x[0] = c->x[0] ? (uint64_t)(int64_t)(int32_t)g_ld32(c->x[0] + 0x04) : 0; }
static void hle_buf_offset(Cpu *c) { c->x[0] = c->x[0] ? (uint64_t)(int64_t)(int32_t)g_ld32(c->x[0] + 0x00) : 0; }
static void hle_buf_data(Cpu *c)   { c->x[0] = c->x[0] ? g_ld64(c->x[0] + 0x28) : 0; }
static void hle_buf_cap(Cpu *c)    { c->x[0] = c->x[0] ? g_ld64(c->x[0] + 0x18) : 0; }

// ============================================================================
// 3. movie::Extractor (streams pre-transcoded Annex-B OpeningMovie.h264 on Wii U)
// ============================================================================
#define MOVIE_RING_CAP (512u * 1024u)

typedef struct {
    bool     used;
    FILE    *fp;
    uint8_t *ring_buf;     // 512 KiB rolling read buffer (avoids 34 MiB MEM2 malloc!)
    size_t   ring_len;     // valid bytes currently in ring_buf
    size_t   ring_pos;     // read cursor inside ring_buf
    bool     file_eof;
    int32_t  width;
    int32_t  height;
    int64_t  sample_time_us;
    uint32_t frame_index;
    bool     eos;
    bool     selected;
    uint64_t prev_skip_btns; // edge-triggered skip (ignore A held from prior dialog)
    bool     skip_armed;
} WiiuExtractor;

#define MAX_EXTRACTORS 8
static WiiuExtractor g_extractors[MAX_EXTRACTORS];
static uint64_t      g_ext_vt_ga;

static WiiuExtractor *ext_from_self(uint64_t self_ga) {
    if (!self_ga) return NULL;
    uint32_t id = g_ld32(self_ga + 8);
    if (id >= 1 && id <= MAX_EXTRACTORS && g_extractors[id - 1].used) {
        return &g_extractors[id - 1];
    }
    return NULL;
}

static bool ext_user_requested_skip(WiiuExtractor *ex) {
    const uint64_t mask = (1ull << 0) | (1ull << 10); // A or Plus
    uint64_t cur = wiiu_input_buttons_now() & mask;
    if (!ex) return false;
    if (!ex->skip_armed) {
        // Wait until A/Plus is released at least once (or frame >= 15) before arming skip
        if (cur == 0 && ex->frame_index >= 15u) ex->skip_armed = true;
        ex->prev_skip_btns = cur;
        return false;
    }
    uint64_t rising = cur & ~ex->prev_skip_btns;
    ex->prev_skip_btns = cur;
    return rising != 0;
}

static void ext_refill_ring(WiiuExtractor *ex) {
    if (!ex || !ex->fp || !ex->ring_buf || ex->file_eof) return;
    if (ex->ring_pos > 0) {
        size_t rem = ex->ring_len - ex->ring_pos;
        if (rem > 0) memmove(ex->ring_buf, ex->ring_buf + ex->ring_pos, rem);
        ex->ring_len = rem;
        ex->ring_pos = 0;
    }
    size_t space = MOVIE_RING_CAP - ex->ring_len;
    if (space == 0) return;
    size_t got = fread(ex->ring_buf + ex->ring_len, 1, space, ex->fp);
    ex->ring_len += got;
    if (got < space) ex->file_eof = true;
}

static void ext_try_open_h264(WiiuExtractor *ex) {
    static const char *const kCandidates[] = {
        "/vol/content/romfs_wiiu/Movie/OpeningMovie.h264",
        "/vol/content/Movie/OpeningMovie.h264",
        "romfs_wiiu/Movie/OpeningMovie.h264",
        "Movie/OpeningMovie.h264",
        NULL
    };
    ex->width = 1280;
    ex->height = 720;
    ex->eos = true;
    ex->skip_armed = false;
    ex->prev_skip_btns = wiiu_input_buttons_now();
    for (int i = 0; kCandidates[i]; i++) {
        FILE *f = fopen(kCandidates[i], "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz > 16) {
            uint8_t *ring = (uint8_t *)malloc(MOVIE_RING_CAP);
            if (ring) {
                ex->fp = f;
                ex->ring_buf = ring;
                ex->ring_len = 0;
                ex->ring_pos = 0;
                ex->file_eof = false;
                ex->eos = false;
                ext_refill_ring(ex);
                LOG("[movie] streaming H.264 %s (%ld bytes, 512 KiB ring)\n", kCandidates[i], sz);
                return;
            }
        }
        fclose(f);
    }
    LOG("[movie] OpeningMovie.h264 not present — graceful EOF to title screen\n");
}

// Find next Annex-B access unit boundary (start code 00 00 01 or 00 00 00 01 for VCL/AUD/SPS)
static size_t find_next_au(const uint8_t *buf, size_t len, size_t pos) {
    bool seen_vcl = false;
    size_t i = pos;
    while (i + 4 < len) {
        size_t sc_len = 0;
        if (buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1) sc_len = 3;
        else if (buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 0 && buf[i + 3] == 1) sc_len = 4;
        if (sc_len) {
            uint8_t nalu = buf[i + sc_len] & 0x1Fu;
            if (i > pos && seen_vcl && (nalu == 1 || nalu == 5 || nalu == 7 || nalu == 9)) {
                return i;
            }
            if (nalu == 1 || nalu == 5) seen_vcl = true;
            i += sc_len + 1;
            continue;
        }
        i++;
    }
    return len;
}

static void ext_dtor(Cpu *c) {
    WiiuExtractor *ex = ext_from_self(c->x[0]);
    if (ex) {
        free(ex->ring_buf);
        if (ex->fp) fclose(ex->fp);
        memset(ex, 0, sizeof *ex);
        g_st32(c->x[0] + 8, 0);
    }
    c->x[0] = MOVIE_STATUS_OK;
}
static void ext_dtor_del(Cpu *c) {
    uint64_t self = c->x[0];
    ext_dtor(c);
    uint64_t del_fn = guest_sym("_ZdlPv");
    if (del_fn && self) {
        c->x[0] = self;
        guest_call(c, del_fn);
    }
    c->x[0] = MOVIE_STATUS_OK;
}
static void ext_set_source(Cpu *c) {
    WiiuExtractor *ex = ext_from_self(c->x[0]);
    if (ex && !ex->fp) ext_try_open_h264(ex);
    c->x[0] = MOVIE_STATUS_OK;
}
static void ext_get_track_count(Cpu *c) {
    WiiuExtractor *ex = ext_from_self(c->x[0]);
    // Always expose 1 video track even when OpeningMovie.h264 is absent so MovieMgr
    // configures the Decoder and receives a clean EndOfStream instead of hanging forever!
    int32_t cnt = ex ? 1 : 0;
    if (c->x[1]) g_st32(c->x[1], (uint32_t)cnt);
    LOG("[movie] Extractor::GetTrackCount -> %d (has_fp=%d)\n", (int)cnt, (ex && ex->fp) ? 1 : 0);
    c->x[0] = MOVIE_STATUS_OK;
}
static void ext_get_track_cfg(Cpu *c) {
    WiiuExtractor *ex = ext_from_self(c->x[0]);
    uint64_t md_ga = c->x[2];
    if (!ex || !md_ga) {
        c->x[0] = MOVIE_STATUS_ERR;
        return;
    }
    md_set_str_host(md_ga, "mime", "video/avc");
    md_set_int32_host(md_ga, "width", ex->width);
    md_set_int32_host(md_ga, "height", ex->height);
    md_set_int32_host(md_ga, "frame-rate", 30);
    md_set_int32_host(md_ga, "max-input-size", 262144);
    md_set_int64_host(md_ga, "durationUs", ex->fp ? 30000000ll : 66666ll);
    md_set_int32_host(md_ga, "wiiu-has-h264", ex->fp ? 1 : 0);
    md_set_rect_host(md_ga, "crop", 0, 0, ex->width - 1, ex->height - 1);
    c->x[0] = MOVIE_STATUS_OK;
}
static void ext_select_track(Cpu *c) {
    WiiuExtractor *ex = ext_from_self(c->x[0]);
    if (ex) {
        ex->selected = true;
        if (!ex->fp) {
            ex->eos = false;
            ex->frame_index = 0;
            ex->sample_time_us = 0;
        }
    }
    c->x[0] = MOVIE_STATUS_OK;
}
static void ext_unselect_track(Cpu *c) {
    WiiuExtractor *ex = ext_from_self(c->x[0]);
    if (ex) ex->selected = false;
    c->x[0] = MOVIE_STATUS_OK;
}
static void ext_seek_to(Cpu *c) {
    WiiuExtractor *ex = ext_from_self(c->x[0]);
    if (ex) {
        if (ex->fp) {
            fseek(ex->fp, 0, SEEK_SET);
            ex->ring_len = 0;
            ex->ring_pos = 0;
            ex->file_eof = false;
            ext_refill_ring(ex);
            ex->eos = false;
        } else {
            ex->eos = false;
        }
        ex->frame_index = 0;
        ex->sample_time_us = 0;
    }
    c->x[0] = MOVIE_STATUS_OK;
}
static void ext_get_track_idx(Cpu *c) {
    WiiuExtractor *ex = ext_from_self(c->x[0]);
    if (c->x[1]) g_st64(c->x[1], 0);
    c->x[0] = (ex && !ex->eos) ? MOVIE_STATUS_OK : MOVIE_STATUS_EOS;
}
static void ext_read(Cpu *c) {
    WiiuExtractor *ex = ext_from_self(c->x[0]);
    uint64_t buf_ga = c->x[1];
    if (!ex || !buf_ga) {
        c->x[0] = MOVIE_STATUS_ERR;
        return;
    }
    // Absent OpeningMovie.h264: emit 1 tiny dummy frame (frame 0), then clean EndOfStream!
    if (!ex->fp) {
        if (ex->eos || ex->frame_index >= 1u) {
            ex->eos = true;
            g_st32(buf_ga + 0x04, 0);
            c->x[0] = MOVIE_STATUS_EOS;
            return;
        }
        uint64_t base = g_ld64(buf_ga + 0x28);
        uint64_t cap  = g_ld64(buf_ga + 0x18);
        if (base && cap >= 4u) {
            static const uint8_t dummy_au[4] = { 0, 0, 0, 1 };
            g_write(base, dummy_au, 4);
            g_st32(buf_ga + 0x00, 0);
            g_st32(buf_ga + 0x04, 4u);
            ex->sample_time_us = 0;
            c->x[0] = MOVIE_STATUS_OK;
            return;
        }
        ex->eos = true;
        g_st32(buf_ga + 0x04, 0);
        c->x[0] = MOVIE_STATUS_EOS;
        return;
    }
    if (ex->eos || !ex->ring_buf || ext_user_requested_skip(ex)) {
        ex->eos = true;
        g_st32(buf_ga + 0x04, 0);
        c->x[0] = MOVIE_STATUS_EOS; // EndOfStream
        return;
    }
    if (ex->ring_len - ex->ring_pos < (MOVIE_RING_CAP / 2u) && !ex->file_eof) {
        ext_refill_ring(ex);
    }
    if (ex->ring_pos >= ex->ring_len) {
        ex->eos = true;
        g_st32(buf_ga + 0x04, 0);
        c->x[0] = MOVIE_STATUS_EOS;
        return;
    }
    size_t next = find_next_au(ex->ring_buf, ex->ring_len, ex->ring_pos);
    size_t n = next - ex->ring_pos;
    uint64_t base = g_ld64(buf_ga + 0x28);
    uint64_t cap  = g_ld64(buf_ga + 0x18);
    if (!base || n > cap) {
        if (cap && base) n = (size_t)cap;
        else { c->x[0] = MOVIE_STATUS_ERR; return; }
    }
    g_write(base, ex->ring_buf + ex->ring_pos, n);
    g_st32(buf_ga + 0x00, 0);
    g_st32(buf_ga + 0x04, (uint32_t)n);
    ex->sample_time_us = (int64_t)ex->frame_index * 33333ll;
    c->x[0] = MOVIE_STATUS_OK;
}
static void ext_advance(Cpu *c) {
    WiiuExtractor *ex = ext_from_self(c->x[0]);
    if (!ex) { c->x[0] = MOVIE_STATUS_ERR; return; }
    if (!ex->fp) {
        ex->frame_index++;
        ex->eos = true;
        c->x[0] = MOVIE_STATUS_EOS;
        return;
    }
    if (ex->eos || !ex->ring_buf || ext_user_requested_skip(ex)) {
        ex->eos = true;
        c->x[0] = MOVIE_STATUS_EOS;
        return;
    }
    ex->ring_pos = find_next_au(ex->ring_buf, ex->ring_len, ex->ring_pos);
    ex->frame_index++;
    if (ex->ring_len - ex->ring_pos < (MOVIE_RING_CAP / 2u) && !ex->file_eof) {
        ext_refill_ring(ex);
    }
    if (ex->ring_pos >= ex->ring_len && ex->file_eof) {
        ex->eos = true;
        c->x[0] = MOVIE_STATUS_EOS;
        return;
    }
    c->x[0] = MOVIE_STATUS_OK;
}
static void ext_get_sample_time(Cpu *c) {
    WiiuExtractor *ex = ext_from_self(c->x[0]);
    if (c->x[1]) g_st64(c->x[1], ex ? (uint64_t)ex->sample_time_us : 0);
    c->x[0] = MOVIE_STATUS_OK;
}
static void ext_get_sample_meta(Cpu *c) {
    // Flag sample 0 as keyframe (is-sync-frame = 1)
    if (c->x[1]) {
        md_set_int32_host(c->x[1], "is-sync-frame", 1);
    }
    c->x[0] = MOVIE_STATUS_OK;
}
static void ext_get_buffered_range(Cpu *c) {
    if (c->x[1]) g_st64(c->x[1], 0);
    if (c->x[2]) g_st64(c->x[2], 66666ull);
    c->x[0] = MOVIE_STATUS_OK;
}
static void ext_ok(Cpu *c) { c->x[0] = MOVIE_STATUS_OK; }

static void ext_construct(Cpu *c) {
    if (!g_ext_vt_ga) {
        // Exact _ZTVN5movie9ExtractorE slot order verified from ACNH subsdk0:
        //  0: ~Extractor(D2), 1: ~Extractor(D0),
        //  2: SetDataSource(const char*), 3: SetDataSource(const void*, int),
        //  4: GetTrackCount(int*), 5: GetTrackConfiguration(int, MediaData*),
        //  6: SelectTrack(int), 7: UnselectTrack(int), 8: SeekTo(int64_t),
        //  9: GetTrackIndexForAvailableData(size_t*), 10: Read(Buffer*),
        // 11: Advance(), 12: GetSampleTime(int64_t*),
        // 13: GetSampleMetaData(MediaData*), 14: GetBufferedRange(int64_t*, int64_t*),
        // 15: SetDataSource(ClientStreamReader*, const char*)
        static const HostFn vt[18] = {
            ext_dtor, ext_dtor_del, ext_set_source, ext_set_source,
            ext_get_track_count, ext_get_track_cfg, ext_select_track, ext_unselect_track,
            ext_seek_to, ext_get_track_idx, ext_read, ext_advance, ext_get_sample_time,
            ext_get_sample_meta, ext_get_buffered_range, ext_set_source, ext_ok, ext_ok
        };
        g_ext_vt_ga = hle_alloc_guest(24 * 8);
        for (int i = 0; i < 18; i++) {
            char nm[48];
            snprintf(nm, sizeof nm, "<movie::Extractor#%d>", i);
            g_st64(g_ext_vt_ga + (uint64_t)i * 8u, hle_register(nm, vt[i]));
        }
    }
    uint64_t self = c->x[0];
    uint32_t slot = 0;
    for (uint32_t i = 0; i < MAX_EXTRACTORS; i++) {
        if (!g_extractors[i].used) {
            memset(&g_extractors[i], 0, sizeof g_extractors[i]);
            g_extractors[i].used = true;
            g_extractors[i].eos = true;
            slot = i + 1;
            break;
        }
    }
    if (self) {
        g_st64(self + 0, g_ext_vt_ga);
        g_st32(self + 8, slot);
    }
}

// ============================================================================
// 4. movie::Decoder (Cafe OS hardware H.264 decoder via <h264/decode.h>)
// ============================================================================
// Keep DEC_NIN/DEC_NOUT compact and store NV12 frames in host MEM2 (freed on dtor)
// so movie playback NEVER exhausts the 3 MiB HLE_HEAP!
#define DEC_NIN  2
#define DEC_NOUT 2
#define MAX_DECODERS 4

typedef struct {
    int      idx;
    int64_t  time_us;
    uint32_t flags;
} DecReady;

typedef struct {
    bool      used;
    bool      stopped;
    bool      hw_open;
    bool      format_sent;
    int32_t   width;
    int32_t   height;
    int32_t   stride;
    uint64_t  events_ptr;
    uint64_t  events[4];
    uint64_t  in_ga[DEC_NIN];
    uint32_t  in_cap;
    bool      in_busy[DEC_NIN];
    uint8_t  *out_host[DEC_NOUT];
    uint32_t  out_cap;
    uint32_t  out_size[DEC_NOUT];
    bool      out_busy[DEC_NOUT];
    DecReady  ready[DEC_NOUT];
    int       nready;
    WiiuMutex *lock;
#ifdef __WIIU__
    void     *h264_mem;
    uint32_t  h264_mem_sz;
    uint8_t  *hw_frame_buf; // 256-byte aligned NV12 decode target
    uint32_t  hw_frame_sz;
    bool      hw_got_frame;
    bool      hw_submitted; // true only after >= 1 real H.264 AU was submitted to H264DECExecute
    int64_t   hw_last_pts;
#endif
} WiiuDecoder;

static uint64_t g_movie_shared_in_ga[DEC_NIN];
static uint32_t g_movie_shared_in_cap;

static WiiuDecoder g_decoders[MAX_DECODERS];
static uint64_t    g_dec_vt_ga;

static WiiuDecoder *dec_from_self(uint64_t self_ga) {
    if (!self_ga) return NULL;
    uint32_t id = g_ld32(self_ga + 8);
    if (id >= 1 && id <= MAX_DECODERS && g_decoders[id - 1].used) {
        return &g_decoders[id - 1];
    }
    return NULL;
}

static void dec_signal_guest_event(Cpu *c, WiiuDecoder *d, int which) {
    if (!d || d->stopped) return;
    uint64_t ev = d->events[which];
    if (d->events_ptr) {
        uint64_t cur = g_ld64(d->events_ptr + (uint64_t)which * 8u);
        if (cur >= GUEST_LO && cur < GUEST_HI && !(cur & 7u)) ev = cur;
    }
    if (!ev) return;
    uint64_t sig_fn = guest_sym("_ZN2nn2os11SignalEventEPNS0_9EventTypeE");
    if (!sig_fn) return;
    uint64_t saved[4];
    memcpy(saved, c->x, sizeof saved);
    c->x[0] = ev;
    guest_call(c, sig_fn);
    memcpy(c->x, saved, sizeof saved);
}

static void dec_emit_slot(WiiuDecoder *d, const uint8_t *nv12, uint32_t nv12_sz, int64_t pts, uint32_t flags) {
    int slot = -1;
    for (int i = 0; i < DEC_NOUT; i++) {
        if (!d->out_busy[i]) { slot = i; break; }
    }
    if (slot < 0 || d->nready >= DEC_NOUT) return;
    uint32_t sz = 0;
    if (nv12 && nv12_sz && d->out_host[slot] && !(flags & MOVIE_EOS_FLAG)) {
        sz = nv12_sz < d->out_cap ? nv12_sz : d->out_cap;
        memcpy(d->out_host[slot], nv12, sz);
    }
    d->out_busy[slot] = true;
    d->out_size[slot] = sz;
    d->ready[d->nready++] = (DecReady){slot, pts, flags};
}

#ifdef __WIIU__
static void *h264_alloc_unsegmented(uint32_t size) {
    void *held[8] = {0};
    int nheld = 0;
    void *res = NULL;
    for (int attempt = 0; attempt < 8; attempt++) {
        void *p = memalign(256, size);
        if (!p) break;
        if (H264DECCheckMemSegmentation(p, size) == H264_ERROR_OK) {
            res = p;
            break;
        }
        held[nheld++] = p;
    }
    for (int i = 0; i < nheld; i++) free(held[i]);
    return res;
}

static void h264_output_callback(H264DecodeOutput *out) {
    if (!out || !out->userMemory || out->frameCount <= 0) return;
    WiiuDecoder *d = (WiiuDecoder *)out->userMemory;
    for (int32_t i = 0; i < out->frameCount; i++) {
        H264DecodeResult *r = out->decodeResults[i];
        if (!r || !r->framebuffer) continue;
        int32_t w = r->width > 0 ? r->width : d->width;
        int32_t h = r->height > 0 ? r->height : d->height;
        int32_t pitch = r->nextLine > 0 ? r->nextLine : d->stride;
        int32_t aligned_h = (h + 15) & ~15;
        uint32_t y_bytes = (uint32_t)(pitch * aligned_h);
        uint32_t uv_bytes = (uint32_t)(pitch * (aligned_h / 2));
        uint32_t total = y_bytes + uv_bytes;
        DCInvalidateRange(r->framebuffer, total);
        d->width = w;
        d->height = h;
        d->stride = pitch;
        dec_emit_slot(d, (const uint8_t *)r->framebuffer, total, (int64_t)r->timestamp, 0);
        d->hw_got_frame = true;
    }
}

static void dec_hw_close(WiiuDecoder *d) {
    if (d->hw_open && d->h264_mem) {
        if (d->hw_submitted) H264DECFlush(d->h264_mem);
        H264DECEnd(d->h264_mem);
        H264DECClose(d->h264_mem);
    }
    d->hw_open = false;
    d->hw_submitted = false;
    if (d->h264_mem) { free(d->h264_mem); d->h264_mem = NULL; }
    if (d->hw_frame_buf) { free(d->hw_frame_buf); d->hw_frame_buf = NULL; }
}

static bool dec_hw_open(WiiuDecoder *d, int32_t w, int32_t h) {
    dec_hw_close(d);
    uint32_t req = 0;
    // Main profile (77), Level 4.0 (40) matches OpeningMovie.h264 (1280x720@30, lower work mem!)
    if (H264DECMemoryRequirement(77, 40, w, h, &req) != H264_ERROR_OK || req == 0) {
        LOG("[movie] H264DECMemoryRequirement failed for %dx%d\n", w, h);
        return false;
    }
    d->h264_mem = h264_alloc_unsegmented(req);
    d->h264_mem_sz = req;
    d->stride = (w + 255) & ~255;
    d->hw_frame_sz = (uint32_t)(d->stride * ((h + 15) & ~15) * 3 / 2);
    d->hw_frame_buf = (uint8_t *)h264_alloc_unsegmented(d->hw_frame_sz);
    if (!d->h264_mem || !d->hw_frame_buf) {
        LOG("[movie] H264DEC unsegmented alloc failed (req=%u frame=%u)\n", req, d->hw_frame_sz);
        dec_hw_close(d);
        return false;
    }
    void *user_ptr = d;
    if (H264DECInitParam((int32_t)req, d->h264_mem) != H264_ERROR_OK ||
        H264DECSetParam_FPTR_OUTPUT(d->h264_mem, h264_output_callback) != H264_ERROR_OK ||
        H264DECSetParam_OUTPUT_PER_FRAME(d->h264_mem, 1u) != H264_ERROR_OK ||
        H264DECSetParam_USER_MEMORY(d->h264_mem, &user_ptr) != H264_ERROR_OK ||
        H264DECOpen(d->h264_mem) != H264_ERROR_OK ||
        H264DECBegin(d->h264_mem) != H264_ERROR_OK) {
        LOG("[movie] Cafe OS H264DEC init/open failed\n");
        dec_hw_close(d);
        return false;
    }
    d->hw_open = true;
    LOG("[movie] Wii U hardware H.264 decoder opened (%dx%d Main L4.0, mem=%u KB)\n", w, h, req >> 10);
    return true;
}
#endif

static void dec_configure(Cpu *c) {
    WiiuDecoder *d = dec_from_self(c->x[0]);
    if (!d) { c->x[0] = MOVIE_STATUS_ERR; return; }
    int32_t w = 1280, h = 720;
    md_get_int32_host(c->x[1], "width", &w);
    md_get_int32_host(c->x[1], "height", &h);
    if (w <= 0) w = 1280;
    if (h <= 0) h = 720;
    d->width = w;
    d->height = h;
    d->stride = (w + 255) & ~255;
    d->in_cap = 256u * 1024u; // 2 x 256 KiB = 512 KiB total reusable HLE_HEAP!
    d->out_cap = (uint32_t)(d->stride * ((h + 15) & ~15) * 3 / 2);
    if (g_movie_shared_in_cap < d->in_cap) {
        for (int i = 0; i < DEC_NIN; i++) {
            g_movie_shared_in_ga[i] = hle_alloc_guest(d->in_cap);
        }
        g_movie_shared_in_cap = d->in_cap;
    }
    for (int i = 0; i < DEC_NIN; i++) {
        d->in_ga[i] = g_movie_shared_in_ga[i];
    }
    int32_t has_h264 = 0;
    md_get_int32_host(c->x[1], "wiiu-has-h264", &has_h264);
    for (int i = 0; i < DEC_NOUT; i++) {
        free(d->out_host[i]);
        d->out_host[i] = has_h264 ? (uint8_t *)malloc(d->out_cap) : NULL;
    }
#ifdef __WIIU__
    if (has_h264) {
        dec_hw_open(d, w, h);
    } else {
        dec_hw_close(d);
        LOG("[movie] skipping H264DEC open (no H.264 stream — saves 33 MiB MEM2 & avoids flush stall)\n");
    }
#endif
    c->x[0] = MOVIE_STATUS_OK;
}

static void dec_register_events(Cpu *c) {
    WiiuDecoder *d = dec_from_self(c->x[0]);
    if (d && c->x[1]) {
        d->events_ptr = c->x[1];
        for (int i = 0; i < 4; i++) d->events[i] = g_ld64(c->x[1] + (uint64_t)i * 8u);
    }
    c->x[0] = MOVIE_STATUS_OK;
}

static void dec_write_format(WiiuDecoder *d, uint64_t md_ga) {
    if (!d || !md_ga) return;
    MediaDataObj *m = md_from_guest(md_ga, true);
    if (m) m->count = 0;
    md_set_str_host(md_ga, "mime", "video/raw");
    md_set_int32_host(md_ga, "width", d->width);
    md_set_int32_host(md_ga, "height", d->height);
    md_set_int32_host(md_ga, "stride", d->stride);
    md_set_int32_host(md_ga, "slice-height", (d->height + 15) & ~15);
    md_set_int32_host(md_ga, "crop-left", 0);
    md_set_int32_host(md_ga, "crop-top", 0);
    md_set_int32_host(md_ga, "crop-right", d->width - 1);
    md_set_int32_host(md_ga, "crop-bottom", d->height - 1);
    md_set_rect_host(md_ga, "crop", 0, 0, d->width - 1, d->height - 1);
}

static void dec_get_out_format(Cpu *c)     { dec_write_format(dec_from_self(c->x[0]), c->x[1]); c->x[0] = MOVIE_STATUS_OK; }
static void dec_get_out_buf_format(Cpu *c) { dec_write_format(dec_from_self(c->x[0]), c->x[2]); c->x[0] = MOVIE_STATUS_OK; }

static void dec_start(Cpu *c) {
    WiiuDecoder *d = dec_from_self(c->x[0]);
    if (d) {
        wiiu_mutex_lock(d->lock);
        d->stopped = false;
        d->format_sent = false;
        wiiu_mutex_unlock(d->lock);
        LOG("[movie] Decoder::Start (%dx%d)\n", d->width, d->height);
        dec_signal_guest_event(c, d, 0);
    }
    c->x[0] = MOVIE_STATUS_OK;
}

static void dec_stop(Cpu *c) {
    WiiuDecoder *d = dec_from_self(c->x[0]);
    if (d) {
        wiiu_mutex_lock(d->lock);
        d->stopped = true;
        d->nready = 0;
        for (int i = 0; i < DEC_NIN; i++) d->in_busy[i] = false;
        for (int i = 0; i < DEC_NOUT; i++) d->out_busy[i] = false;
#ifdef __WIIU__
        if (d->hw_open && d->hw_submitted && d->h264_mem) H264DECFlush(d->h264_mem);
#endif
        wiiu_mutex_unlock(d->lock);
    }
    c->x[0] = MOVIE_STATUS_OK;
}

static void dec_flush(Cpu *c) {
    WiiuDecoder *d = dec_from_self(c->x[0]);
    if (d) {
        wiiu_mutex_lock(d->lock);
        d->nready = 0;
        for (int i = 0; i < DEC_NIN; i++) d->in_busy[i] = false;
        for (int i = 0; i < DEC_NOUT; i++) d->out_busy[i] = false;
#ifdef __WIIU__
        if (d->hw_open && d->hw_submitted && d->h264_mem) H264DECFlush(d->h264_mem);
#endif
        wiiu_mutex_unlock(d->lock);
        dec_signal_guest_event(c, d, 0);
    }
    c->x[0] = MOVIE_STATUS_OK;
}

static void dec_acquire_input(Cpu *c) {
    WiiuDecoder *d = dec_from_self(c->x[0]);
    if (!d) { c->x[0] = MOVIE_STATUS_ERR; return; }
    wiiu_mutex_lock(d->lock);
    if (d->stopped) {
        wiiu_mutex_unlock(d->lock);
        c->x[0] = MOVIE_STATUS_NO_IN_BUF;
        return;
    }
    int idx = -1, rem = 0;
    for (int i = 0; i < DEC_NIN; i++) {
        if (!d->in_busy[i]) {
            if (idx < 0) idx = i;
            else rem++;
        }
    }
    if (idx >= 0) d->in_busy[idx] = true;
    wiiu_mutex_unlock(d->lock);
    if (idx < 0) {
        if (c->x[1]) g_st32(c->x[1], (uint32_t)-1);
        if (c->x[2]) g_st32(c->x[2], 0);
        c->x[0] = MOVIE_STATUS_NO_IN_BUF;
        return;
    }
    if (c->x[1]) g_st32(c->x[1], (uint32_t)idx);
    if (c->x[2]) g_st32(c->x[2], (uint32_t)rem);
    c->x[0] = MOVIE_STATUS_OK;
}

static void dec_get_input_buf(Cpu *c) {
    WiiuDecoder *d = dec_from_self(c->x[0]);
    int idx = (int)(int32_t)c->x[1];
    uint64_t b = c->x[2];
    if (!d || idx < 0 || idx >= DEC_NIN || !b) { c->x[0] = MOVIE_STATUS_ERR; return; }
    g_st32(b + 0x00, 0);
    g_st32(b + 0x04, 0);
    g_st8(b + 0x10, 0);
    g_st64(b + 0x18, d->in_cap);
    g_st64(b + 0x28, d->in_ga[idx]);
    c->x[0] = MOVIE_STATUS_OK;
}

static void dec_send_input(Cpu *c) {
    WiiuDecoder *d = dec_from_self(c->x[0]);
    int idx = (int)(int32_t)c->x[1];
    int off = (int)(int32_t)c->x[2];
    int sz  = (int)(int32_t)c->x[3];
    int64_t pts = (int64_t)c->x[4];
    uint32_t flags = (uint32_t)c->x[5];
    if (!d) { c->x[0] = MOVIE_STATUS_ERR; return; }

    wiiu_mutex_lock(d->lock);
    bool produced = false;
#ifdef __WIIU__
    if (d->hw_open && sz > 0 && idx >= 0 && idx < DEC_NIN && !(flags & MOVIE_EOS_FLAG)) {
        uint8_t *bs = (uint8_t *)g_ptr(d->in_ga[idx] + (uint64_t)off);
        DCFlushRange(bs, (uint32_t)sz);
        d->hw_got_frame = false;
        if (H264DECSetBitstream(d->h264_mem, bs, (uint32_t)sz, (double)pts) == H264_ERROR_OK) {
            d->hw_submitted = true;
            H264DECExecute(d->h264_mem, d->hw_frame_buf);
            if (d->hw_got_frame) produced = true;
        }
    }
#endif
    if (flags & MOVIE_EOS_FLAG) {
        dec_emit_slot(d, NULL, 0, pts, MOVIE_EOS_FLAG);
        produced = true;
    } else if (!produced && sz == 0) {
        dec_emit_slot(d, NULL, 0, pts, MOVIE_EOS_FLAG);
        produced = true;
    } else if (!produced && sz > 0) {
        // Non-Wii U host or SW fallback without H264DEC: emit 1 blank frame so EOS follows cleanly
        dec_emit_slot(d, NULL, 0, pts, 0u);
        produced = true;
    }
    if (idx >= 0 && idx < DEC_NIN) d->in_busy[idx] = false;
    bool sig_fmt = false;
    if (produced && !d->format_sent) {
        d->format_sent = true;
        sig_fmt = true;
    }
    wiiu_mutex_unlock(d->lock);

    if (sig_fmt) dec_signal_guest_event(c, d, 2);
    if (produced) dec_signal_guest_event(c, d, 1);
    dec_signal_guest_event(c, d, 0);
    c->x[0] = MOVIE_STATUS_OK;
}

static void dec_acquire_output(Cpu *c) {
    WiiuDecoder *d = dec_from_self(c->x[0]);
    if (!d) { c->x[0] = MOVIE_STATUS_ERR; return; }
    wiiu_mutex_lock(d->lock);
    if (d->stopped || d->nready == 0) {
        wiiu_mutex_unlock(d->lock);
        if (c->x[1]) g_st32(c->x[1], (uint32_t)-1);
        if (c->x[4]) g_st32(c->x[4], 0);
        c->x[0] = MOVIE_STATUS_NO_OUT_BUF;
        return;
    }
    DecReady r = d->ready[0];
    memmove(&d->ready[0], &d->ready[1], (size_t)(--d->nready) * sizeof(DecReady));
    int rem = d->nready;
    wiiu_mutex_unlock(d->lock);

    if (c->x[1]) g_st32(c->x[1], (uint32_t)r.idx);
    if (c->x[2]) g_st64(c->x[2], (uint64_t)r.time_us);
    if (c->x[3]) g_st32(c->x[3], r.flags);
    if (c->x[4]) g_st32(c->x[4], (uint32_t)rem);
    c->x[0] = MOVIE_STATUS_OK;
}

static void dec_get_output_buf(Cpu *c) {
    WiiuDecoder *d = dec_from_self(c->x[0]);
    int idx = (int)(int32_t)c->x[1];
    uint64_t b = c->x[2];
    if (!d || idx < 0 || idx >= DEC_NOUT || !b) { c->x[0] = MOVIE_STATUS_ERR; return; }

    uint64_t base = g_ld64(b + 0x28);
    uint64_t cap  = g_ld64(b + 0x18);
    uint64_t sync = g_ld64(b + 0x38);
    if (base && cap == 8) {
        // Native NVN texture output mode
        if (d->out_size[idx] && d->out_host[idx]) {
            uint32_t uv_off = (uint32_t)(d->stride * ((d->height + 15) & ~15));
            hle_nvn_upload_nv12(base, d->out_host[idx],
                                (uint32_t)d->width, (uint32_t)d->height,
                                (uint32_t)d->stride, uv_off);
        }
        if (sync) hle_nvn_sync_signal(sync);
        c->x[0] = MOVIE_STATUS_OK;
        return;
    }
    if (base && cap) {
        uint32_t n = d->out_size[idx] < cap ? d->out_size[idx] : (uint32_t)cap;
        if (n && d->out_host[idx]) g_write(base, d->out_host[idx], n);
        g_st32(b + 0x00, 0);
        g_st32(b + 0x04, n);
        c->x[0] = MOVIE_STATUS_OK;
        return;
    }
    g_st32(b + 0x00, 0);
    g_st32(b + 0x04, d->out_size[idx]);
    g_st8(b + 0x10, 0);
    g_st64(b + 0x18, d->out_cap);
    g_st64(b + 0x28, 0);
    c->x[0] = MOVIE_STATUS_OK;
}

static void dec_get_out_buf_size(Cpu *c) {
    WiiuDecoder *d = dec_from_self(c->x[0]);
    if (c->x[1]) g_st32(c->x[1], DEC_NOUT);
    if (c->x[2]) g_st32(c->x[2], d ? d->out_cap : (1280u * 720u * 3u / 2u));
    c->x[0] = MOVIE_STATUS_OK;
}

static void dec_release_output(Cpu *c) {
    WiiuDecoder *d = dec_from_self(c->x[0]);
    int idx = (int)(int32_t)c->x[1];
    if (d) {
        wiiu_mutex_lock(d->lock);
        if (idx >= 0 && idx < DEC_NOUT) d->out_busy[idx] = false;
        wiiu_mutex_unlock(d->lock);
        dec_signal_guest_event(c, d, 0);
    }
    c->x[0] = MOVIE_STATUS_OK;
}

static void dec_dtor(Cpu *c) {
    WiiuDecoder *d = dec_from_self(c->x[0]);
    if (d) {
#ifdef __WIIU__
        dec_hw_close(d);
#endif
        for (int i = 0; i < DEC_NOUT; i++) { free(d->out_host[i]); d->out_host[i] = NULL; }
        if (d->lock) wiiu_mutex_destroy(d->lock);
        memset(d, 0, sizeof *d);
        g_st32(c->x[0] + 8, 0);
    }
    c->x[0] = MOVIE_STATUS_OK;
}

static void dec_dtor_del(Cpu *c) {
    uint64_t self = c->x[0];
    dec_dtor(c);
    uint64_t del_fn = guest_sym("_ZdlPv");
    if (del_fn && self) {
        c->x[0] = self;
        guest_call(c, del_fn);
    }
    c->x[0] = MOVIE_STATUS_OK;
}

static void dec_ok(Cpu *c) { c->x[0] = MOVIE_STATUS_OK; }

static void dec_construct(Cpu *c) {
    if (!g_dec_vt_ga) {
        static const HostFn vt[19] = {
            dec_dtor, dec_dtor_del, dec_configure, dec_register_events,
            dec_get_out_format, dec_start, dec_stop, dec_ok, dec_flush,
            dec_acquire_input, dec_get_input_buf, dec_send_input, dec_acquire_output,
            dec_get_output_buf, dec_get_out_buf_size, dec_release_output, dec_ok,
            dec_get_output_buf, dec_get_out_buf_format
        };
        g_dec_vt_ga = hle_alloc_guest(24 * 8);
        for (int i = 0; i < 19; i++) {
            char nm[48];
            snprintf(nm, sizeof nm, "<movie::Decoder#%d>", i);
            g_st64(g_dec_vt_ga + (uint64_t)i * 8u, hle_register(nm, vt[i]));
        }
    }
    uint64_t self = c->x[0];
    uint32_t slot = 0;
    for (uint32_t i = 0; i < MAX_DECODERS; i++) {
        if (!g_decoders[i].used) {
            memset(&g_decoders[i], 0, sizeof g_decoders[i]);
            g_decoders[i].used = true;
            g_decoders[i].stopped = true;
            g_decoders[i].lock = wiiu_mutex_create();
            slot = i + 1;
            break;
        }
    }
    if (self) {
        g_st64(self + 0, g_dec_vt_ga);
        g_st32(self + 8, slot);
    }
}

// Global movie:: configuration helpers
static int32_t g_movie_prio = 16;
static void hle_movie_set_core_mask(Cpu *c)    { (void)c; }
static void hle_movie_set_allocator(Cpu *c)    { (void)c; }
static void hle_movie_get_thread_prio(Cpu *c)  { c->x[0] = (uint64_t)(int64_t)g_movie_prio; }
static void hle_movie_set_thread_prio(Cpu *c)  { g_movie_prio = (int32_t)c->x[0]; }

void hle_movie_register(void) {
    md_ensure_lock();
    // Global movie:: utilities
    hle_register("_ZN5movie11SetCoreMaskEm", hle_movie_set_core_mask);
    hle_register("_ZN5movie12SetAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_", hle_movie_set_allocator);
    hle_register("_ZN5movie17GetThreadPriorityEv", hle_movie_get_thread_prio);
    hle_register("_ZN5movie17SetThreadPriorityEi", hle_movie_set_thread_prio);

    // movie::Buffer
    hle_register("_ZN5movie6BufferC1Ev",                     hle_buf_ctor);
    hle_register("_ZN5movie6BufferC2Ev",                     hle_buf_ctor);
    hle_register("_ZN5movie6BufferD1Ev",                     hle_buf_dtor);
    hle_register("_ZN5movie6BufferD2Ev",                     hle_buf_dtor);
    hle_register("_ZN5movie6Buffer18SetDataAndCapacityEPvm", hle_buf_set_data_cap);
    hle_register("_ZN5movie6Buffer8SetRangeEii",             hle_buf_set_range);
    hle_register("_ZNK5movie6Buffer4SizeEv",                 hle_buf_size);
    hle_register("_ZNK5movie6Buffer6OffsetEv",               hle_buf_offset);
    hle_register("_ZNK5movie6Buffer4DataEv",                 hle_buf_data);
    hle_register("_ZNK5movie6Buffer4BaseEv",                 hle_buf_data);
    hle_register("_ZNK5movie6Buffer8CapacityEv",             hle_buf_cap);

    // movie::MediaData
    hle_register("_ZN5movie9MediaDataC1Ev",                         hle_md_ctor);
    hle_register("_ZN5movie9MediaDataC2Ev",                         hle_md_ctor);
    hle_register("_ZN5movie9MediaDataD1Ev",                         hle_md_dtor);
    hle_register("_ZN5movie9MediaDataD2Ev",                         hle_md_dtor);
    hle_register("_ZN5movie9MediaData5ClearEv",                     hle_md_clear);
    hle_register("_ZNK5movie9MediaData9FindInt32EPKcPi",            hle_md_find_int32);
    hle_register("_ZNK5movie9MediaData9FindInt64EPKcPl",            hle_md_find_int64);
    hle_register("_ZNK5movie9MediaData10FindStringEPKcPS2_",        hle_md_find_str);
    hle_register("_ZNK5movie9MediaData8FindRectEPKcPiS3_S3_S3_",    hle_md_find_rect);
    hle_register("_ZNK5movie9MediaData10FindBufferEPKcPPNS_6BufferE", hle_md_find_buf);
    hle_register("_ZN5movie9MediaData8SetInt32EPKci",               hle_md_set_int32);
    hle_register("_ZN5movie9MediaData9SetStringEPKcS2_",            hle_md_set_str);

    // movie::Extractor
    hle_register("_ZN5movie9ExtractorC1ENS_13ContainerTypeENS_9CacheSizeE", ext_construct);
    hle_register("_ZN5movie9ExtractorC2ENS_13ContainerTypeENS_9CacheSizeE", ext_construct);
    hle_register("_ZN5movie9ExtractorD1Ev", ext_dtor);
    hle_register("_ZN5movie9ExtractorD2Ev", ext_dtor);
    hle_register("_ZN5movie9ExtractorD0Ev", ext_dtor_del);

    // movie::Decoder (direct + vtable)
    hle_register("_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi", dec_construct);
    hle_register("_ZN5movie7DecoderC2ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi", dec_construct);
    hle_register("_ZN5movie7DecoderD1Ev", dec_dtor);
    hle_register("_ZN5movie7DecoderD2Ev", dec_dtor);
    hle_register("_ZN5movie7DecoderD0Ev", dec_dtor_del);
    hle_register("_ZN5movie7Decoder9ConfigureEPNS_9MediaDataE", dec_configure);
    hle_register("_ZN5movie7Decoder20RegisterClientEventsEPNS_13DecoderEventsE", dec_register_events);
    hle_register("_ZN5movie7Decoder15GetOutputFormatEPNS_9MediaDataE", dec_get_out_format);
    hle_register("_ZN5movie7Decoder5StartEv", dec_start);
    hle_register("_ZN5movie7Decoder4StopEv", dec_stop);
    hle_register("_ZN5movie7Decoder5ResetEv", dec_ok);
    hle_register("_ZN5movie7Decoder5FlushEv", dec_flush);
    hle_register("_ZN5movie7Decoder23AcquireInputBufferIndexEPiS1_", dec_acquire_input);
    hle_register("_ZN5movie7Decoder14GetInputBufferEiPNS_6BufferE", dec_get_input_buf);
    hle_register("_ZN5movie7Decoder24SendInputBufferForDecodeEiiilj", dec_send_input);
    hle_register("_ZN5movie7Decoder24AcquireOutputBufferIndexEPiPlPjS1_", dec_acquire_output);
    hle_register("_ZN5movie7Decoder15GetOutputBufferEiPNS_6BufferE", dec_get_output_buf);
    hle_register("_ZN5movie7Decoder15GetOutputBufferEiPNS_6BufferEPNS_9MediaDataE", dec_get_output_buf);
    hle_register("_ZN5movie7Decoder19GetOutputBufferSizeEPiS1_", dec_get_out_buf_size);
    hle_register("_ZN5movie7Decoder24ReleaseOutputBufferIndexEi", dec_release_output);
    hle_register("_ZN5movie7Decoder12GetLastErrorEv", dec_ok);
    hle_register("_ZN5movie7Decoder21GetOutputBufferFormatEiPNS_9MediaDataE", dec_get_out_buf_format);
}
