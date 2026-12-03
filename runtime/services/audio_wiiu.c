// audren:u and audout:u Horizon Audio Services backed by Wii U sndcore2 (AX DSP 48 kHz, TV + DRC GamePad).
// Runs on Core 2 (WIIU_CORE_IO): decodes PCM16, PCM float32, and 4-bit Nintendo DSP-ADPCM with hardware-compatible
// coefficients, supports splitters/submixes/voice biquads, and omits heavy software I3DL2/reverb to keep Espresso fast!
// 100% Big-Endian safe guest parsing; 32-byte aligned AX buffers + DCFlushRange + 512 MiB bank boundary guard.
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __WIIU__
#include <coreinit/cache.h>
#include <coreinit/core.h>
#include <coreinit/memorymap.h>
#include <malloc.h>
#include <sndcore2/core.h>
#include <sndcore2/device.h>
#include <sndcore2/voice.h>
extern void AXUserBegin(void);
extern void AXUserEnd(void);
#endif

#include "cpu.h"
#include "guest_mem.h"
#include "hle_registry.h"
#include "rt.h"
#include "wiiu_platform.h"

#define WB_COUNT         4
#define MIXBUF_MAX       24
#define SPLIT_DESTS_MAX  16
#define MAX_EFFECTS      64u
#define HIST_LEN         4
#define AX_RING_SAMPLES  4096u // ~85 ms at 48 kHz (power of 2)
#define AX_RING_MASK     (AX_RING_SAMPLES - 1u)
#define AX_FULL_VOL      0x8000u

// ============================================================================
// 1. Wii U sndcore2 (AX) Stereo Streamer (48 kHz, TV + DRC GamePad output)
// ============================================================================
typedef struct {
    int16_t *ring_l; // 32-byte aligned planar Left ring (native BE int16_t on Wii U)
    int16_t *ring_r; // 32-byte aligned planar Right ring
    uint32_t write_pos;
    bool     started;
#ifdef __WIIU__
    AXVoice *voice_l;
    AXVoice *voice_r;
#endif
} AxStereoStream;

static bool      g_ax_inited;
static WiiuMutex *g_ax_lock;

static void *ax_alloc_safe_buffer(uint32_t bytes) {
    uint32_t alloc_sz = (bytes + 63u) & ~31u;
#ifdef __WIIU__
    void *held[8] = {0};
    int nheld = 0;
    void *res = NULL;
    for (int attempt = 0; attempt < 8; attempt++) {
        void *p = memalign(32, alloc_sz);
        if (!p) break;
        uint32_t phys = OSEffectiveToPhysical((uint32_t)(uintptr_t)p);
        uint32_t s = phys ? phys : (uint32_t)(uintptr_t)p;
        uint32_t e = s + alloc_sz - 1u;
        if ((s >> 29) == (e >> 29)) {
            res = p;
            break;
        }
        held[nheld++] = p;
    }
    for (int i = 0; i < nheld; i++) free(held[i]);
    if (res) {
        memset(res, 0, alloc_sz);
        DCFlushRange(res, alloc_sz);
    }
    return res;
#else
    void *p = calloc(1, alloc_sz);
    return p;
#endif
}

static void ax_ensure_init(void) {
    if (!g_ax_lock) g_ax_lock = wiiu_mutex_create();
    wiiu_mutex_lock(g_ax_lock);
    if (!g_ax_inited) {
        g_ax_inited = true;
#ifdef __WIIU__
        if (!AXIsInit()) {
            AXInitParams params;
            memset(&params, 0, sizeof params);
            params.renderer = AX_INIT_RENDERER_48KHZ;
            params.pipeline = AX_INIT_PIPELINE_SINGLE;
            AXInitWithParams(&params);
        }
        LOG("[audio] sndcore2 AX 48 kHz initialized on Core %d (TV + DRC GamePad stereo)\n",
            (int)OSGetCoreId());
#else
        LOG("[audio] sndcore2 AX 48 kHz initialized (TV + DRC GamePad stereo)\n");
#endif
    }
    wiiu_mutex_unlock(g_ax_lock);
}

static void ax_stream_close(AxStereoStream *st) {
    if (!st) return;
#ifdef __WIIU__
    if (st->voice_l) { AXSetVoiceState(st->voice_l, AX_VOICE_STATE_STOPPED); AXFreeVoice(st->voice_l); st->voice_l = NULL; }
    if (st->voice_r) { AXSetVoiceState(st->voice_r, AX_VOICE_STATE_STOPPED); AXFreeVoice(st->voice_r); st->voice_r = NULL; }
#endif
    free(st->ring_l); st->ring_l = NULL;
    free(st->ring_r); st->ring_r = NULL;
    st->started = false;
}

static bool ax_stream_open(AxStereoStream *st, uint32_t sample_rate) {
    ax_ensure_init();
    memset(st, 0, sizeof *st);
    st->ring_l = (int16_t *)ax_alloc_safe_buffer(AX_RING_SAMPLES * sizeof(int16_t));
    st->ring_r = (int16_t *)ax_alloc_safe_buffer(AX_RING_SAMPLES * sizeof(int16_t));
    if (!st->ring_l || !st->ring_r) {
        ax_stream_close(st);
        return false;
    }
    st->write_pos = 1024u; // ~21 ms lead ahead of playback cursor

#ifdef __WIIU__
    st->voice_l = AXAcquireVoice(16u, NULL, NULL);
    st->voice_r = AXAcquireVoice(16u, NULL, NULL);
    if (!st->voice_l || !st->voice_r) {
        ax_stream_close(st);
        return false;
    }

    float ratio = (sample_rate > 0 ? (float)sample_rate : 48000.0f) / 48000.0f;
    AXVoice *vs[2] = {st->voice_l, st->voice_r};
    int16_t *bs[2] = {st->ring_l, st->ring_r};

    // Configure both voices STOPPED first, then start L+R back-to-back for lock-step stereo phase
    for (int ch = 0; ch < 2; ch++) {
        AXVoice *v = vs[ch];
        AXVoiceBegin(v);
        AXSetVoiceType(v, AX_VOICE_TYPE_UNKNOWN);

        AXVoiceVeData ve = {AX_FULL_VOL, 0};
        AXSetVoiceVe(v, &ve);

        AXVoiceDeviceMixData mix[6];
        memset(mix, 0, sizeof mix);
        mix[ch].bus[0].volume = AX_FULL_VOL;
        AXSetVoiceDeviceMix(v, AX_DEVICE_TYPE_TV,  0, mix);
        AXSetVoiceDeviceMix(v, AX_DEVICE_TYPE_DRC, 0, mix);

        AXVoiceSrc src;
        memset(&src, 0, sizeof src);
        src.ratio = (uint32_t)(ratio * 65536.0f + 0.5f);
        AXSetVoiceSrc(v, &src);
        if (sample_rate != 48000u) {
            AXSetVoiceSrcType(v, AX_VOICE_SRC_TYPE_LINEAR);
            AXSetVoiceSrcRatio(v, ratio);
        } else {
            AXSetVoiceSrcType(v, AX_VOICE_SRC_TYPE_NONE);
            AXSetVoiceSrcRatio(v, 1.0f);
        }

        AXVoiceOffsets off;
        memset(&off, 0, sizeof off);
        off.dataType       = AX_VOICE_FORMAT_LPCM16;
        off.loopingEnabled = AX_VOICE_LOOP_ENABLED;
        off.loopOffset     = 0;
        off.endOffset      = AX_RING_SAMPLES - 1u;
        off.currentOffset  = 0;
        off.data           = bs[ch];
        AXSetVoiceOffsets(v, &off);

        AXSetVoiceState(v, AX_VOICE_STATE_STOPPED);
        AXVoiceEnd(v);
    }
    AXUserBegin();
    AXVoiceBegin(st->voice_l);
    AXSetVoiceState(st->voice_l, AX_VOICE_STATE_PLAYING);
    AXVoiceEnd(st->voice_l);
    AXVoiceBegin(st->voice_r);
    AXSetVoiceState(st->voice_r, AX_VOICE_STATE_PLAYING);
    AXVoiceEnd(st->voice_r);
    AXUserEnd();
#else
    (void)sample_rate;
#endif
    st->started = true;
    return true;
}

static void ax_ring_zero_range(AxStereoStream *st, uint32_t start, uint32_t count) {
    if (!st->ring_l || !st->ring_r || count == 0) return;
    uint32_t pos = start & AX_RING_MASK;
    uint32_t first = AX_RING_SAMPLES - pos;
    if (first > count) first = count;
    memset(st->ring_l + pos, 0, first * sizeof(int16_t));
    memset(st->ring_r + pos, 0, first * sizeof(int16_t));
#ifdef __WIIU__
    DCFlushRange(st->ring_l + pos, first * sizeof(int16_t));
    DCFlushRange(st->ring_r + pos, first * sizeof(int16_t));
#endif
    if (count > first) {
        uint32_t rem = count - first;
        memset(st->ring_l, 0, rem * sizeof(int16_t));
        memset(st->ring_r, 0, rem * sizeof(int16_t));
#ifdef __WIIU__
        DCFlushRange(st->ring_l, rem * sizeof(int16_t));
        DCFlushRange(st->ring_r, rem * sizeof(int16_t));
#endif
    }
}

static void ax_stream_push_planar(AxStereoStream *st, const int16_t *l, const int16_t *r, uint32_t n) {
    if (!st->started || !st->ring_l || !st->ring_r || n == 0) return;
    uint32_t pos = st->write_pos;
    uint32_t first = AX_RING_SAMPLES - pos;
    if (first > n) first = n;
    memcpy(st->ring_l + pos, l, first * sizeof(int16_t));
    memcpy(st->ring_r + pos, r, first * sizeof(int16_t));
#ifdef __WIIU__
    DCFlushRange(st->ring_l + pos, first * sizeof(int16_t));
    DCFlushRange(st->ring_r + pos, first * sizeof(int16_t));
#endif
    if (n > first) {
        uint32_t rem = n - first;
        memcpy(st->ring_l, l + first, rem * sizeof(int16_t));
        memcpy(st->ring_r, r + first, rem * sizeof(int16_t));
#ifdef __WIIU__
        DCFlushRange(st->ring_l, rem * sizeof(int16_t));
        DCFlushRange(st->ring_r, rem * sizeof(int16_t));
#endif
    }
    st->write_pos = (pos + n) & AX_RING_MASK;
}

static uint32_t ax_stream_queued_samples_cur(AxStereoStream *st, uint32_t *out_cur) {
#ifdef __WIIU__
    if (st->started && st->voice_l) {
        AXVoiceOffsets off;
        AXGetVoiceOffsets(st->voice_l, &off);
        uint32_t cur = off.currentOffset & AX_RING_MASK;
        if (out_cur) *out_cur = cur;
        uint32_t q = (st->write_pos - cur) & AX_RING_MASK;
        // Detect underrun wrap-around (DSP cursor overtook write_pos): zero & flush skipped [cur..cur+240]
        if (q > (AX_RING_SAMPLES * 3u) / 4u) {
            ax_ring_zero_range(st, cur, 240u);
            st->write_pos = (cur + 240u) & AX_RING_MASK;
            return 0;
        }
        return q;
    }
#endif
    if (out_cur) *out_cur = 0u;
    (void)st;
    return 0;
}

static uint32_t ax_stream_queued_samples(AxStereoStream *st) {
    return ax_stream_queued_samples_cur(st, NULL);
}

// ============================================================================
// 2. audren:u Audio Renderer (PCM16 + 4-bit Nintendo DSP-ADPCM + Splitters)
// ============================================================================
typedef struct {
    uint64_t addr, size, ctx;
    uint32_t start, end, loop_start, loop_end;
    int32_t  loop_count;
    uint8_t  loop, eos, sent;
} WaveBuf;

typedef struct {
    uint8_t  valid[WB_COUNT];
    uint32_t wb_index, consumed;
    uint64_t played;
    int32_t  offset, loop_count;
    float    fraction;
    int16_t  hist[HIST_LEN];
    int16_t  pred_scale, h0, h1;
    float    bq[2][2];
} ChanState;

typedef struct {
    float   mix[MIXBUF_MAX];
    float   prev[MIXBUF_MAX];
    uint8_t used;
    uint8_t raw_valid;
} ChanRes;

typedef struct {
    uint8_t  in_use, is_new, play_state;
    uint8_t  fmt, chans, drop;
    uint32_t rate, wb_count, flush;
    float    pitch, volume, prev_volume;
    int32_t  mix_id;
    uint32_t splitter_id;
    uint32_t chan_ids[6];
    uint64_t ds_addr;
    uint64_t cached_ds_addr;
    int16_t  adpcm_coefs[16];
    uint8_t  has_adpcm_coefs;
    uint16_t behaviour;
    uint8_t  bq_on[2], bq_reset[2];
    float    bq[2][5];
    WaveBuf  wb[WB_COUNT];
} Voice;

typedef struct {
    uint8_t  used;
    uint8_t  raw_valid;
    uint8_t  raw_bufs;
    float    volume;
    uint32_t bufs;
    int32_t  dest;
    uint32_t dest_splitter;
    float    vol[MIXBUF_MAX * MIXBUF_MAX];
    float   *buf;
    uint32_t active_mask;
    int32_t  depth;
    uint8_t  fx_count;
    uint8_t  fx_idxs[MAX_EFFECTS];
} Mix;

typedef struct {
    int32_t mix;
    float   vol[MIXBUF_MAX];
    float   prev[MIXBUF_MAX];
    uint8_t used;
    uint8_t raw_valid;
} SplitDest;

typedef struct {
    uint32_t ndest;
    int32_t  dest[SPLIT_DESTS_MAX];
} Splitter;

typedef struct {
    uint8_t  type;
    uint8_t  enabled;
    uint8_t  raw_valid;
    int32_t  mix_id;
    uint32_t order;
    uint32_t ch;
    uint8_t  in[MIXBUF_MAX];
    uint8_t  out[MIXBUF_MAX];
    uint64_t send_info;
    uint64_t return_info;
    float    bm_vol[MIXBUF_MAX];
    float    bq_b[3];
    float    bq_a[2];
    float    bq_s[6][2];
} Effect;

typedef struct {
    uint32_t       sample_rate, sample_count, mix_buffers, submixes;
    uint32_t       voices, sinks, effects, perf_frames;
    uint32_t       splitters, split_dests, revision;
    Splitter      *split;
    SplitDest     *sdest;
    Effect         fx[MAX_EFFECTS];
    uint32_t       nfx;
    float         *fx_tmp;
    uint64_t       elapsed_frames;
    uint32_t       event_handle;
    uint32_t       state; // 0 started, 1 stopped
    WiiuMutex     *lock;
    volatile uint32_t update_waiting;
    uint8_t        topo_dirty;
    uint8_t        aux_fx_count;
    uint8_t        aux_fx_idxs[MAX_EFFECTS];
    // Raw guest-LE dirty caches (allocated once per renderer; ~72-90 KiB MEM2)
    uint8_t       *raw_mix;    // nmix * 0x900 B (vol matrix)
    uint8_t       *raw_chres;  // voices * 0x60 B (mix[24])
    uint8_t       *raw_sdest;  // split_dests * 0x60 B (vol[24])
    uint8_t       *raw_fx;     // raw_fx_cap * 0xC0 B
    uint32_t       raw_fx_cap;
    Voice         *voice;
    ChanRes       *chres;
    ChanState     *chst;
    Mix           *mix;
    uint32_t       nmix;
    int32_t        max_mix_depth;
    uint8_t        sink_used, sink_inputs, sink_input[6];
    AxStereoStream ax;
    WiiuThread    *thread;
    volatile bool  quit;
    // Scratch buffers moved off Core 2 worker thread stack (~12.6 KiB saved!)
    int16_t        out_l[1024];
    int16_t        out_r[1024];
    int16_t        dec_tmp[HIST_LEN + 2048];
    float          dec_smp[1024] __attribute__((aligned(16)));
} AudioRenderer;

// Atomic inc/dec for r->update_waiting with strict rA == 0 on lwarx/stwcx. (Cemu 2.6 JIT invariant)
static inline void audren_waiting_inc(volatile uint32_t *p) {
#ifdef __WIIU__
    uint32_t tmp;
    __asm__ __volatile__(
        "1: lwarx  %0, 0, %2\n\t"
        "   addi   %0, %0, 1\n\t"
        "   stwcx. %0, 0, %2\n\t"
        "   bne-   1b\n\t"
        "   isync"
        : "=&b"(tmp), "+m"(*p)
        : "b"(p)
        : "cc", "memory"
    );
#else
    __atomic_add_fetch(p, 1u, __ATOMIC_SEQ_CST);
#endif
}

static inline void audren_waiting_dec(volatile uint32_t *p) {
#ifdef __WIIU__
    uint32_t tmp;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %2\n\t"
        "   addi   %0, %0, -1\n\t"
        "   stwcx. %0, 0, %2\n\t"
        "   bne-   1b"
        : "=&b"(tmp), "+m"(*p)
        : "b"(p)
        : "cc", "memory"
    );
#else
    __atomic_sub_fetch(p, 1u, __ATOMIC_SEQ_CST);
#endif
}

static float *audio_alloc_f32_aligned(size_t count) {
    size_t bytes = count * sizeof(float);
    if (bytes == 0u) bytes = 16u;
#ifdef __WIIU__
    float *p = (float *)memalign(16, (bytes + 15u) & ~(size_t)15u);
    if (p) memset(p, 0, bytes);
    return p;
#else
    return (float *)calloc(count ? count : 1u, sizeof(float));
#endif
}

static float clampf_val(float v, float lo, float hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

// 4-bit Nintendo DSP-ADPCM block decoder: 32-bit offset math + 14-sample full-frame unrolling
// (2.5-3x faster on 32-bit PPC750CL while remaining 100% bit-exact for partial/EOF frames).
#define ADPCM_DECODE_NIBBLE(NIB) do { \
    int _v = ((NIB) * scale + c0 * h0 + c1 * h1 + 1024) >> 11; \
    if (_v > 32767) _v = 32767; \
    else if (_v < -32768) _v = -32768; \
    h1 = h0; \
    h0 = _v; \
    *dst++ = (int16_t)_v; \
} while (0)

static int decode_adpcm_samples(const uint8_t *data, uint64_t size, uint32_t start_sample,
                                int want, const int16_t coefs[16], ChanState *cs, int16_t *out) {
    if (want <= 0) return want;
    uint32_t sz32  = (size > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)size;
    uint32_t frame = start_sample / 14u;
    uint32_t fpos  = start_sample - frame * 14u; // 0..13
    if (frame > 0x1FFFFFFFu || frame * 8u >= sz32) {
        memset(out, 0, (size_t)want * sizeof(int16_t));
        return want;
    }
    uint32_t byte_off = frame * 8u;
    int h0 = (int)cs->h0;
    int h1 = (int)cs->h1;
    int rem = want;
    int16_t *dst = out;

    // 1. Partial leading frame (fpos != 0)
    if (fpos != 0u) {
        uint8_t ps = data[byte_off];
        int scale = 2048 << (ps & 15u);
        int ci = (ps >> 4) & 7;
        int c0 = (int)coefs[ci * 2];
        int c1 = (int)coefs[ci * 2 + 1];
        int head = (int)(14u - fpos);
        if (head > rem) head = rem;
        for (int i = 0; i < head; i++, fpos++) {
            uint32_t bo = byte_off + 1u + (fpos >> 1);
            if (bo >= sz32) {
                *dst++ = 0;
            } else {
                uint8_t b = data[bo];
                int nib = (fpos & 1u) ? ((int8_t)(b << 4) >> 4) : ((int8_t)b >> 4);
                ADPCM_DECODE_NIBBLE(nib);
            }
        }
        rem -= head;
        byte_off += 8u;
    }

    // 2. Full 14-sample frames (zero per-sample bounds checks, 7-byte unrolled loop)
    while (rem >= 14 && byte_off + 8u <= sz32) {
        const uint8_t *fp = data + byte_off;
        uint8_t ps = fp[0];
        int scale = 2048 << (ps & 15u);
        int ci = (ps >> 4) & 7;
        int c0 = (int)coefs[ci * 2];
        int c1 = (int)coefs[ci * 2 + 1];

        uint8_t b1 = fp[1];
        ADPCM_DECODE_NIBBLE((int8_t)b1 >> 4);
        ADPCM_DECODE_NIBBLE((int8_t)(b1 << 4) >> 4);
        uint8_t b2 = fp[2];
        ADPCM_DECODE_NIBBLE((int8_t)b2 >> 4);
        ADPCM_DECODE_NIBBLE((int8_t)(b2 << 4) >> 4);
        uint8_t b3 = fp[3];
        ADPCM_DECODE_NIBBLE((int8_t)b3 >> 4);
        ADPCM_DECODE_NIBBLE((int8_t)(b3 << 4) >> 4);
        uint8_t b4 = fp[4];
        ADPCM_DECODE_NIBBLE((int8_t)b4 >> 4);
        ADPCM_DECODE_NIBBLE((int8_t)(b4 << 4) >> 4);
        uint8_t b5 = fp[5];
        ADPCM_DECODE_NIBBLE((int8_t)b5 >> 4);
        ADPCM_DECODE_NIBBLE((int8_t)(b5 << 4) >> 4);
        uint8_t b6 = fp[6];
        ADPCM_DECODE_NIBBLE((int8_t)b6 >> 4);
        ADPCM_DECODE_NIBBLE((int8_t)(b6 << 4) >> 4);
        uint8_t b7 = fp[7];
        ADPCM_DECODE_NIBBLE((int8_t)b7 >> 4);
        ADPCM_DECODE_NIBBLE((int8_t)(b7 << 4) >> 4);

        byte_off += 8u;
        rem -= 14;
    }

    // 3. Trailing partial frame or past-EOF zero-fill
    while (rem > 0) {
        if (byte_off >= sz32) {
            memset(dst, 0, (size_t)rem * sizeof(int16_t));
            break;
        }
        uint8_t ps = data[byte_off];
        int scale = 2048 << (ps & 15u);
        int ci = (ps >> 4) & 7;
        int c0 = (int)coefs[ci * 2];
        int c1 = (int)coefs[ci * 2 + 1];
        int tail = rem < 14 ? rem : 14;
        for (uint32_t fp_i = 0; fp_i < (uint32_t)tail; fp_i++) {
            uint32_t bo = byte_off + 1u + (fp_i >> 1);
            if (bo >= sz32) {
                *dst++ = 0;
            } else {
                uint8_t b = data[bo];
                int nib = (fp_i & 1u) ? ((int8_t)(b << 4) >> 4) : ((int8_t)b >> 4);
                ADPCM_DECODE_NIBBLE(nib);
            }
        }
        rem -= tail;
        byte_off += 8u;
    }

    cs->h0 = (int16_t)h0;
    cs->h1 = (int16_t)h1;
    return want;
}
#undef ADPCM_DECODE_NIBBLE

static void wb_mark_end(ChanState *cs, const WaveBuf *wb, uint32_t *idx) {
    cs->valid[*idx] = 0;
    *idx = (*idx + 1u) % WB_COUNT;
    cs->loop_count = 0;
    cs->consumed++;
    if (wb->eos) cs->played = 0;
}

static int decode_voice_samples(Voice *v, int ch, ChanState *cs, int16_t *out, int need) {
    int y = 0;
    uint32_t idx = cs->wb_index;

    while (y < need) {
        if (!cs->valid[idx]) break;
        WaveBuf *wb = &v->wb[idx];
        if (cs->offset == 0 && v->fmt == 6 && wb->ctx >= GUEST_LO && wb->ctx + 6 <= GUEST_HI) {
            const uint8_t *ctxp = (const uint8_t *)g_cptr(wb->ctx);
            cs->pred_scale = (int16_t)le_ld16(ctxp + 0);
            cs->h0         = (int16_t)le_ld16(ctxp + 2);
            cs->h1         = (int16_t)le_ld16(ctxp + 4);
        }
        uint32_t start = wb->start, end = wb->end;
        if (cs->loop_count > 0 && wb->loop_start && wb->loop_end && wb->loop_start <= wb->loop_end) {
            start = wb->loop_start;
            end = wb->loop_end;
        }
        int total = (int)end - (int)start;
        int avail = total - cs->offset;
        if (avail < 0) avail = 0;
        int want = (need - y < avail) ? (need - y) : avail;
        int n = 0;
        if (wb->addr >= GUEST_LO && wb->addr + wb->size <= GUEST_HI && wb->size) {
            const uint8_t *data = (const uint8_t *)g_cptr(wb->addr);
            if (v->fmt == 2) { // PCM16 LE interleaved
                uint64_t nsamp = wb->size / (2u * (uint64_t)v->chans);
                for (; n < want; n++) {
                    uint64_t s = (uint64_t)start + (uint64_t)cs->offset + (uint64_t)n;
                    if (s >= nsamp) break;
                    out[y + n] = (int16_t)le_ld16(data + (s * v->chans + (uint64_t)ch) * 2u);
                }
            } else if (v->fmt == 6 && v->has_adpcm_coefs) { // 4-bit DSP-ADPCM (cached BE coefs)
                n = decode_adpcm_samples(data, wb->size, start + (uint32_t)cs->offset, want, v->adpcm_coefs, cs, out + y);
            } else if (v->fmt == 3) { // PCM float32 LE interleaved
                uint64_t nsamp = wb->size / (4u * (uint64_t)v->chans);
                for (; n < want; n++) {
                    uint64_t s = (uint64_t)start + (uint64_t)cs->offset + (uint64_t)n;
                    if (s >= nsamp) break;
                    float fv = le_ldf32(data + (s * v->chans + (uint64_t)ch) * 4u);
                    out[y + n] = (int16_t)clampf_val(fv * 32767.0f, -32768.0f, 32767.0f);
                }
            }
        }
        y += n;
        cs->offset += n;
        cs->played += (uint64_t)n;
        if (cs->offset >= total || n == 0) {
            cs->offset = 0;
            if (wb->loop) {
                cs->loop_count++;
                if (wb->loop_count >= 0 && (n == 0 || cs->loop_count > wb->loop_count)) {
                    wb_mark_end(cs, wb, &idx);
                }
                if (n == 0) break;
                if (v->behaviour & 1u) cs->played = 0;
            } else {
                wb_mark_end(cs, wb, &idx);
            }
        }
    }
    cs->wb_index = idx;
    return y;
}

static int voice_prepare(AudioRenderer *r, Voice *v) {
    int nch = v->chans > 6 ? 6 : v->chans;
    if (nch <= 0) return 0;
    if (v->is_new) {
        for (int c = 0; c < nch; c++) memset(&r->chst[v->chan_ids[c] % r->voices], 0, sizeof(ChanState));
        v->prev_volume = v->volume;
        v->is_new = 0;
    }
    if (v->flush) {
        uint32_t wi = 0;
        for (uint32_t i = 0; i < v->flush; i++) {
            for (int c = 0; c < nch; c++) {
                ChanState *cs = &r->chst[v->chan_ids[c] % r->voices];
                if (i == 0) wi = cs->wb_index;
                cs->valid[(wi + i) % WB_COUNT] = 0;
                cs->wb_index = (cs->wb_index + 1u) % WB_COUNT;
                cs->consumed++;
            }
            v->wb[(wi + i) % WB_COUNT].sent = 1;
        }
        v->flush = 0;
    }
    if (v->play_state == 0) {
        for (int i = 0; i < WB_COUNT; i++) {
            if (v->wb[i].sent) continue;
            for (int c = 0; c < nch; c++) r->chst[v->chan_ids[c] % r->voices].valid[i] = 1;
            v->wb[i].sent = 1;
        }
        ChanState *p = &r->chst[v->chan_ids[0] % r->voices];
        for (int i = 0; i < WB_COUNT; i++) if (p->valid[i]) return 1;
        return 0;
    }
    if (v->play_state == 2) {
        for (int i = 0; i < WB_COUNT; i++) {
            v->wb[i].sent = 1;
            for (int c = 0; c < nch; c++) {
                ChanState *cs = &r->chst[v->chan_ids[c] % r->voices];
                if (cs->valid[i]) { cs->wb_index = (cs->wb_index + 1u) % WB_COUNT; cs->consumed++; }
                cs->valid[i] = 0;
            }
        }
        for (int c = 0; c < nch; c++) {
            ChanState *cs = &r->chst[v->chan_ids[c] % r->voices];
            cs->offset = 0; cs->played = 0; cs->fraction = 0; cs->loop_count = 0;
            memset(cs->hist, 0, sizeof cs->hist);
            cs->pred_scale = cs->h0 = cs->h1 = 0;
        }
        v->play_state = 1;
    }
    return 0;
}

static Mix *find_mix(AudioRenderer *r, int32_t id) {
    return (id >= 0 && (uint32_t)id < r->nmix && r->mix[id].used) ? &r->mix[id] : NULL;
}

static SplitDest *split_dest(AudioRenderer *r, uint32_t split, uint32_t k, bool *more) {
    *more = false;
    if (split >= r->splitters || k >= r->split[split].ndest) return NULL;
    *more = true;
    uint32_t id = (uint32_t)r->split[split].dest[k];
    if (id >= r->split_dests) return NULL;
    SplitDest *d = &r->sdest[id];
    return (d->used && d->mix != 0x7FFFFFFF) ? d : NULL;
}

// PPC750CL Paired Singles accelerated float32 multiply-accumulate (2x throughput, alignment/tail guarded).
static void mix_acc_const(float *dst, const float *src, uint32_t N, float g) {
    uint32_t i = 0u;
#ifdef __WIIU__
    if ((((uintptr_t)dst | (uintptr_t)src) & 7u) == 0u && N >= 4u) {
        uint32_t quads = N >> 2;
        float *d = dst;
        const float *s = src;
        double t0, t1, t2, t3;
        __asm__ volatile(
            "mtctr     %[cnt]\n\t"
            "1:\n\t"
            "psq_l     %[t0], 0(%[s]), 0, 0\n\t"
            "psq_l     %[t1], 8(%[s]), 0, 0\n\t"
            "psq_l     %[t2], 0(%[d]), 0, 0\n\t"
            "psq_l     %[t3], 8(%[d]), 0, 0\n\t"
            "ps_madds0 %[t2], %[t0], %[gain], %[t2]\n\t"
            "ps_madds0 %[t3], %[t1], %[gain], %[t3]\n\t"
            "psq_st    %[t2], 0(%[d]), 0, 0\n\t"
            "psq_st    %[t3], 8(%[d]), 0, 0\n\t"
            "addi      %[s], %[s], 16\n\t"
            "addi      %[d], %[d], 16\n\t"
            "bdnz      1b\n\t"
            : [s] "+b"(s), [d] "+b"(d),
              [t0] "=&f"(t0), [t1] "=&f"(t1), [t2] "=&f"(t2), [t3] "=&f"(t3)
            : [cnt] "r"(quads), [gain] "f"(g)
            : "ctr", "memory"
        );
        i = quads << 2;
    }
#endif
    for (; i < N; i++) dst[i] += src[i] * g;
}

static void mix_acc_ramp(float *dst, const float *src, uint32_t N, float g0, float dg) {
    uint32_t i = 0u;
    float g = g0;
#ifdef __WIIU__
    if ((((uintptr_t)dst | (uintptr_t)src) & 7u) == 0u && N >= 2u) {
        uint32_t pairs = N >> 1;
        float __attribute__((aligned(8))) gv_arr[2]   = { g0, g0 + dg };
        float __attribute__((aligned(8))) step_arr[2] = { dg + dg, dg + dg };
        float *d = dst;
        const float *s = src;
        double vg, vstep, vs, vd;
        __asm__ volatile(
            "psq_l   %[vg], 0(%[gp]), 0, 0\n\t"
            "psq_l   %[vstep], 0(%[sp]), 0, 0\n\t"
            "mtctr   %[cnt]\n\t"
            "1:\n\t"
            "psq_l   %[vs], 0(%[s]), 0, 0\n\t"
            "psq_l   %[vd], 0(%[d]), 0, 0\n\t"
            "ps_madd %[vd], %[vs], %[vg], %[vd]\n\t"
            "ps_add  %[vg], %[vg], %[vstep]\n\t"
            "psq_st  %[vd], 0(%[d]), 0, 0\n\t"
            "addi    %[s], %[s], 8\n\t"
            "addi    %[d], %[d], 8\n\t"
            "bdnz    1b\n\t"
            : [s] "+b"(s), [d] "+b"(d),
              [vg] "=&f"(vg), [vstep] "=&f"(vstep), [vs] "=&f"(vs), [vd] "=&f"(vd)
            : [cnt] "r"(pairs), [gp] "b"(gv_arr), [sp] "b"(step_arr),
              "m"(gv_arr), "m"(step_arr)
            : "ctr", "memory"
        );
        i = pairs << 1;
        g = g0 + dg * (float)i;
    }
#endif
    for (; i < N; i++, g += dg) dst[i] += src[i] * g;
}

static inline float *mix_buf_for_write(Mix *m, uint32_t b, uint32_t N) {
    float *p = m->buf + b * N;
    uint32_t bit = 1u << b;
    if (!(m->active_mask & bit)) {
        memset(p, 0, (size_t)N * sizeof(float));
        m->active_mask |= bit;
    }
    return p;
}

static void mix_into(Mix *t, const float *smp, uint32_t N,
                     const float *g0, const float *g1, float v0, float v1) {
    if (!t->buf) return;
    float inv_n = 1.0f / (float)N;
    for (uint32_t b = 0; b < t->bufs && b < MIXBUF_MAX; b++) {
        float a = v0 * g0[b];
        float z = v1 * g1[b];
        if (a == 0.0f && z == 0.0f) continue;
        float *o = mix_buf_for_write(t, b, N);
        if (a == z) {
            mix_acc_const(o, smp, N, a);
        } else {
            mix_acc_ramp(o, smp, N, a, (z - a) * inv_n);
        }
    }
}

static int mix_depth(AudioRenderer *r, uint32_t m, int guard) {
    if (m == 0 || guard > 16) return 0;
    Mix *s = &r->mix[m];
    int d = 0;
    if (find_mix(r, s->dest)) d = 1 + mix_depth(r, (uint32_t)s->dest, guard + 1);
    bool more = true;
    for (uint32_t k = 0; more; k++) {
        SplitDest *sd = split_dest(r, s->dest_splitter, k, &more);
        if (sd && find_mix(r, sd->mix) && sd->mix != (int32_t)m) {
            int x = 1 + mix_depth(r, (uint32_t)sd->mix, guard + 1);
            if (x > d) d = x;
        }
    }
    return d ? d : 1;
}

static inline bool mix_has_biquad_tail(const AudioRenderer *r, const Mix *ms) {
    for (uint32_t k = 0; k < ms->fx_count; k++) {
        const Effect *fx = &r->fx[ms->fx_idxs[k]];
        if (fx->type == 6u && fx->enabled) {
            uint32_t ch = fx->ch > 6u ? 6u : fx->ch;
            for (uint32_t c = 0; c < ch; c++) {
                if (fx->bq_s[c][0] != 0.0f || fx->bq_s[c][1] != 0.0f) return true;
            }
        }
    }
    return false;
}

static void effect_copy_bypass(AudioRenderer *r, const Effect *fx, Mix *ms, uint32_t N) {
    uint32_t ch = fx->ch;
    if (ch == 0u || ch > MIXBUF_MAX) return;
    bool any_diff = false;
    for (uint32_t c = 0; c < ch; c++) {
        if (fx->in[c] < ms->bufs && fx->out[c] < ms->bufs && fx->in[c] != fx->out[c]) {
            any_diff = true;
            break;
        }
    }
    if (!any_diff || !r->fx_tmp) return;
    uint32_t in_mask = ms->active_mask;
    for (uint32_t c = 0; c < ch; c++) {
        uint8_t ib = fx->in[c], ob = fx->out[c];
        if (ib < ms->bufs && ob < ms->bufs && (in_mask & (1u << ib))) {
            memcpy(r->fx_tmp + c * N, ms->buf + (uint32_t)ib * N, N * sizeof(float));
        }
    }
    for (uint32_t c = 0; c < ch; c++) {
        uint8_t ib = fx->in[c], ob = fx->out[c];
        if (ib < ms->bufs && ob < ms->bufs) {
            if (in_mask & (1u << ib)) {
                memcpy(ms->buf + (uint32_t)ob * N, r->fx_tmp + c * N, N * sizeof(float));
                ms->active_mask |= (1u << ob);
            } else {
                ms->active_mask &= ~(1u << ob);
            }
        }
    }
}

static void apply_effects(AudioRenderer *r, Mix *ms) {
    if (!ms || !ms->buf || ms->bufs == 0u || ms->fx_count == 0u) return;
    uint32_t N = r->sample_count > 1024u ? 1024u : r->sample_count;
    if (N == 0u) return;

    for (uint32_t k = 0; k < ms->fx_count; k++) {
        Effect *fx = &r->fx[ms->fx_idxs[k]];
        if (fx->type == 2u) { // Aux: zero send/return info headers and bypass in->out
            if (fx->send_info >= GUEST_LO && fx->send_info + 0x50ull <= GUEST_HI) {
                g_st32(fx->send_info + 0x40ull, 0u);
                g_st32(fx->send_info + 0x44ull, 0u);
                g_st32(fx->send_info + 0x4Cull, 0u);
            }
            if (fx->return_info >= GUEST_LO && fx->return_info + 0x50ull <= GUEST_HI) {
                g_st32(fx->return_info + 0x40ull, 0u);
                g_st32(fx->return_info + 0x44ull, 0u);
                g_st32(fx->return_info + 0x4Cull, 0u);
            }
            effect_copy_bypass(r, fx, ms, N);
        } else if (fx->type == 3u || fx->type == 4u || fx->type == 5u) { // Delay, Reverb, I3dl2Reverb
            effect_copy_bypass(r, fx, ms, N);
        } else if (fx->type == 6u) { // BiquadFilter
            if (!fx->enabled) {
                effect_copy_bypass(r, fx, ms, N);
            } else if (fx->ch > 0u) {
                uint32_t ch = fx->ch > 6u ? 6u : fx->ch;
                uint32_t in_mask = ms->active_mask;
                bool need_tmp = false;
                uint32_t seen = 0u;
                for (uint32_t c = 0; c < ch; c++) {
                    uint8_t ib = fx->in[c], ob = fx->out[c];
                    if (ib >= ms->bufs || ob >= ms->bufs) continue;
                    if (ib != ob || (seen & (1u << ib))) {
                        need_tmp = true;
                        break;
                    }
                    seen |= (1u << ib);
                }
                if (need_tmp) {
                    if (!r->fx_tmp) continue;
                    for (uint32_t c = 0; c < ch; c++) {
                        uint8_t ib = fx->in[c], ob = fx->out[c];
                        if (ib < ms->bufs && ob < ms->bufs && (in_mask & (1u << ib))) {
                            memcpy(r->fx_tmp + c * N, ms->buf + (uint32_t)ib * N, N * sizeof(float));
                        }
                    }
                }
                float b0 = fx->bq_b[0], b1 = fx->bq_b[1], b2 = fx->bq_b[2];
                float a1 = fx->bq_a[0], a2 = fx->bq_a[1];
                for (uint32_t c = 0; c < ch; c++) {
                    uint8_t ib = fx->in[c], ob = fx->out[c];
                    if (ib >= ms->bufs || ob >= ms->bufs) continue;
                    bool in_active = (in_mask & (1u << ib)) != 0u;
                    float s0 = fx->bq_s[c][0];
                    float s1 = fx->bq_s[c][1];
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
                        if (!isfinite(s0) || !isfinite(s1)) {
                            s0 = 0.0f;
                            s1 = 0.0f;
                            memset(dst, 0, (size_t)N * sizeof(float));
                        } else {
                            if (fabsf(s0) < 1e-20f) s0 = 0.0f;
                            if (fabsf(s1) < 1e-20f) s1 = 0.0f;
                        }
                    } else {
                        const float *src = need_tmp ? (r->fx_tmp + c * N) : (ms->buf + (uint32_t)ib * N);
                        for (uint32_t i = 0; i < N; i++) {
                            float x = src[i];
                            float y = x * b0 + s0;
                            s0 = x * b1 + y * a1 + s1;
                            s1 = x * b2 + y * a2;
                            dst[i] = y;
                        }
                        if (!isfinite(s0) || !isfinite(s1)) {
                            s0 = 0.0f;
                            s1 = 0.0f;
                            for (uint32_t i = 0; i < N; i++) {
                                if (!isfinite(dst[i])) dst[i] = need_tmp ? src[i] : 0.0f;
                            }
                        } else {
                            if (fabsf(s0) < 1e-20f) s0 = 0.0f;
                            if (fabsf(s1) < 1e-20f) s1 = 0.0f;
                        }
                    }
                    ms->active_mask |= (1u << ob);
                    fx->bq_s[c][0] = s0;
                    fx->bq_s[c][1] = s1;
                }
            }
        } else if (fx->type == 1u) { // BufferMixer
            if (fx->enabled && fx->ch > 0u && ms->active_mask != 0u) {
                uint32_t ch = fx->ch > MIXBUF_MAX ? MIXBUF_MAX : fx->ch;
                uint32_t in_mask = ms->active_mask;
                bool any_work = false;
                bool need_tmp = false;
                uint32_t out_written = 0u;
                for (uint32_t c = 0; c < ch; c++) {
                    uint8_t ib = fx->in[c], ob = fx->out[c];
                    if (fx->bm_vol[c] == 0.0f || ib >= ms->bufs || ob >= ms->bufs) continue;
                    if (!(in_mask & (1u << ib))) continue;
                    any_work = true;
                    if (out_written & (1u << ib)) need_tmp = true;
                    out_written |= (1u << ob);
                }
                if (!any_work) continue;
                if (need_tmp) {
                    if (!r->fx_tmp) continue;
                    for (uint32_t c = 0; c < ch; c++) {
                        uint8_t ib = fx->in[c], ob = fx->out[c];
                        if (fx->bm_vol[c] != 0.0f && ib < ms->bufs && ob < ms->bufs && (in_mask & (1u << ib))) {
                            memcpy(r->fx_tmp + c * N, ms->buf + (uint32_t)ib * N, N * sizeof(float));
                        }
                    }
                }
                for (uint32_t c = 0; c < ch; c++) {
                    float vol = fx->bm_vol[c];
                    uint8_t ib = fx->in[c], ob = fx->out[c];
                    if (vol == 0.0f || ib >= ms->bufs || ob >= ms->bufs) continue;
                    if (!(in_mask & (1u << ib))) continue;
                    const float *src = need_tmp ? (r->fx_tmp + c * N) : (ms->buf + (uint32_t)ib * N);
                    float *dst = mix_buf_for_write(ms, ob, N);
                    mix_acc_const(dst, src, N, vol);
                }
            }
        }
    }
}

static void render_audren_frame(AudioRenderer *r, int16_t *out_l, int16_t *out_r) {
    uint32_t N = r->sample_count > 1024 ? 1024 : r->sample_count;
    // Lazy-zero mix buffers on first write via active_mask (eliminates ~78 MB/s unconditional memset on Core 2 L2!)
    for (uint32_t m = 0; m < r->nmix; m++) {
        r->mix[m].active_mask = 0u;
    }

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

            // Fast 1:1 copy path when ratio == 1.0 (no resampling), else 16.16 fixed-point linear interpolation
            // (eliminates per-sample (int)pos fctiwz stack bounce on PPC750CL).
            if (step16 == 65536u && pos16 == 0u && need >= (int)N) {
                for (uint32_t i = 0; i < N; i++) {
                    smp[i] = (float)tmp[i + 1];
                }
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
                    // Convex combination fits strictly in int32_t [-2^31, +2^31-1]: 1 int->float vs 4!
                    int32_t interp = y1 * (65536 - frac) + y2 * frac;
                    smp[i] = (float)interp * inv65536;
                }
                cs->fraction = (float)(end16 & 0xFFFFu) * inv65536;
            }

            // Per-voice biquad filters (lightweight and essential for ACNH muffling/indoors)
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
                st[0] = s0;
                st[1] = s1;
            }
            memcpy(cs->hist, tmp + need, sizeof cs->hist);

            if (dst) {
                mix_into(dst, smp, N, cr->prev, cr->mix, v->prev_volume, v->volume);
            } else if (v->splitter_id != 0xFFFFFFFFu) {
                bool more = true;
                for (uint32_t k = (uint32_t)c; more; k += (uint32_t)nch) {
                    SplitDest *sd = split_dest(r, v->splitter_id, k, &more);
                    Mix *t = sd ? find_mix(r, sd->mix) : NULL;
                    if (t) mix_into(t, smp, N, sd->prev, sd->vol, v->prev_volume, v->volume);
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

    // Submixes (deepest first using precomputed depth; skip completely silent mixes!)
    for (int32_t d = r->max_mix_depth; d >= 1; d--) {
        for (uint32_t m = 1; m < r->nmix; m++) {
            Mix *s = &r->mix[m];
            if (!s->used || s->depth != d) continue;
            if (s->active_mask == 0u && !mix_has_biquad_tail(r, s)) continue;
            if (s->fx_count > 0u) apply_effects(r, s);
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
                        mix_acc_const(dst_j, src, N, g);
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
                    mix_acc_const(dst_j, src_i, N, g);
                }
            }
        }
    }
    for (uint32_t i = 0; i < r->split_dests; i++) {
        if (r->sdest[i].used) memcpy(r->sdest[i].prev, r->sdest[i].vol, sizeof r->sdest[i].prev);
    }

    // Final mix -> Stereo planar native int16_t (TV + GamePad)
    Mix *f = find_mix(r, 0);
    if (f && f->fx_count > 0u && (f->active_mask != 0u || mix_has_biquad_tail(r, f))) {
        apply_effects(r, f);
    }
    if (!f || !f->buf || !r->sink_used || f->active_mask == 0u || f->volume == 0.0f) {
        memset(out_l, 0, (size_t)N * sizeof(int16_t));
        memset(out_r, 0, (size_t)N * sizeof(int16_t));
        return;
    }
    const float vol = f->volume;
    const float *chp[6] = {NULL, NULL, NULL, NULL, NULL, NULL};
    int n_in = r->sink_inputs < 6 ? r->sink_inputs : 6;
    for (int c = 0; c < n_in; c++) {
        uint8_t bi = r->sink_input[c];
        if (bi < f->bufs && (f->active_mask & (1u << bi))) {
            chp[c] = f->buf + (uint32_t)bi * N;
        }
    }
    const float *p0 = chp[0];
    const float *p1 = chp[1];
    if (n_in < 6 || (!chp[2] && !chp[3] && !chp[4] && !chp[5])) {
        if (p0 && p1) {
            for (uint32_t i = 0; i < N; i++) {
                out_l[i] = (int16_t)clampf_val(p0[i] * vol, -32768.0f, 32767.0f);
                out_r[i] = (int16_t)clampf_val(p1[i] * vol, -32768.0f, 32767.0f);
            }
        } else {
            if (p0) {
                for (uint32_t i = 0; i < N; i++) {
                    out_l[i] = (int16_t)clampf_val(p0[i] * vol, -32768.0f, 32767.0f);
                }
            } else {
                memset(out_l, 0, (size_t)N * sizeof(int16_t));
            }
            if (p1) {
                for (uint32_t i = 0; i < N; i++) {
                    out_r[i] = (int16_t)clampf_val(p1[i] * vol, -32768.0f, 32767.0f);
                }
            } else {
                memset(out_r, 0, (size_t)N * sizeof(int16_t));
            }
        }
    } else {
        const float *p2 = chp[2], *p3 = chp[3], *p4 = chp[4], *p5 = chp[5];
        const float w2 = 0.707f * vol, w3 = 0.251f * vol, w45 = 0.707f * vol;
        for (uint32_t i = 0; i < N; i++) {
            float L = p0 ? (p0[i] * vol) : 0.0f;
            float R = p1 ? (p1[i] * vol) : 0.0f;
            if (p2) { float c2 = p2[i] * w2; L += c2; R += c2; }
            if (p3) { float c3 = p3[i] * w3; L += c3; R += c3; }
            if (p4) L += p4[i] * w45;
            if (p5) R += p5[i] * w45;
            out_l[i] = (int16_t)clampf_val(L, -32768.0f, 32767.0f);
            out_r[i] = (int16_t)clampf_val(R, -32768.0f, 32767.0f);
        }
    }
}

static void audren_worker_main(void *arg) {
    AudioRenderer *r = (AudioRenderer *)arg;
    // Always open sndcore2 AX on Core 2 (WIIU_CORE_IO): initializing AX on Core 0/1 freezes DSP DMA on real Wii U!
    ax_stream_open(&r->ax, r->sample_rate);
    int16_t *out_l = r->out_l;
    int16_t *out_r = r->out_r;
    uint32_t N = r->sample_count > 1024 ? 1024 : (r->sample_count ? r->sample_count : 240);
    uint32_t target_q = (N * 4u > AX_RING_SAMPLES / 2u) ? (AX_RING_SAMPLES / 2u) : (N * 4u);
    uint64_t period_ns = (uint64_t)N * 1000000000ull / (r->sample_rate ? r->sample_rate : 48000u);
    uint64_t next_ns = wiiu_time_ns();
    uint32_t last_cur = 0u;
    uint64_t last_cur_ns = next_ns;
    uint32_t ax_cur_delta = 0u;
    int32_t  win_peak = 0;
    uint32_t win_frames = 0u;
    uint32_t win_count = 0u;
    bool     logged_nonzero = false;

    while (!r->quit) {
        // Pace against AX ring buffer lead (capped at AX_RING_SAMPLES/2) on Wii U,
        // falling back to monotonic period_ns if AX DSP cursor stops moving for > 20 ms
        // so r->event_handle NEVER stalls!
        bool use_monotonic = !r->ax.started;
        if (r->ax.started) {
            uint32_t cur = 0u;
            uint32_t q = ax_stream_queued_samples_cur(&r->ax, &cur);
            uint64_t now = wiiu_time_ns();
            if (cur != last_cur) {
                ax_cur_delta += (cur - last_cur) & AX_RING_MASK;
                last_cur = cur;
                last_cur_ns = now;
            }
            if (now - last_cur_ns > 20000000ull) {
                use_monotonic = true;
            } else if (q >= target_q) {
                uint64_t sr = r->sample_rate ? (uint64_t)r->sample_rate : 48000ull;
                uint64_t sleep_ns = ((uint64_t)(q - target_q + 240u) * 1000000000ull) / sr;
                if (sleep_ns < 2000000ull) sleep_ns = 2000000ull;
                else if (sleep_ns > 6000000ull) sleep_ns = 6000000ull;
                wiiu_sleep_ns(sleep_ns);
                continue;
            }
        }
        if (use_monotonic) {
            next_ns += period_ns;
            uint64_t now = wiiu_time_ns();
            if (next_ns > now) wiiu_sleep_ns(next_ns - now);
            else if (now - next_ns > period_ns * 4) next_ns = now;
        } else {
            next_ns = wiiu_time_ns();
        }

        uint32_t active_voices = 0u, active_sdests = 0u, active_effects = 0u;
        bool need_stats = false;

        wiiu_mutex_lock(r->lock);
        if (r->state == 0) {
            render_audren_frame(r, out_l, out_r);
            r->elapsed_frames++;
            for (uint32_t i = 0; i < N; i++) {
                int32_t al = out_l[i] < 0 ? -(int32_t)out_l[i] : (int32_t)out_l[i];
                int32_t ar = out_r[i] < 0 ? -(int32_t)out_r[i] : (int32_t)out_r[i];
                if (al > win_peak) win_peak = al;
                if (ar > win_peak) win_peak = ar;
            }
        } else {
            memset(out_l, 0, N * sizeof(int16_t));
            memset(out_r, 0, N * sizeof(int16_t));
        }
        win_frames++;
        bool first_audio = (!logged_nonzero && win_peak > 0);
        bool window_done = (win_frames >= 1000u);
        if (first_audio || (window_done && ((win_count + 1u) % 2u) == 0u)) {
            need_stats = true;
            for (uint32_t i = 0; i < r->voices; i++) {
                if (r->voice[i].in_use) active_voices++;
            }
            for (uint32_t i = 0; i < r->split_dests; i++) {
                if (r->sdest[i].used && r->sdest[i].mix != 0x7FFFFFFF) active_sdests++;
            }
            uint32_t nfx = r->nfx < MAX_EFFECTS ? r->nfx : MAX_EFFECTS;
            for (uint32_t i = 0; i < nfx; i++) {
                if (r->fx[i].type != 0u) active_effects++;
            }
        }
        wiiu_mutex_unlock(r->lock);

        if (need_stats) {
            if (first_audio) logged_nonzero = true;
            LOG("[audio] audren peak=%d voices=%u split_dests=%u effects=%u ax_cur_delta=%u\n",
                (int)win_peak, (unsigned)active_voices, (unsigned)active_sdests,
                (unsigned)active_effects, (unsigned)ax_cur_delta);
            static bool s_dumped_zero = false;
            if (!s_dumped_zero && active_voices >= 1u && win_peak == 0) {
                s_dumped_zero = true;
                wiiu_mutex_lock(r->lock);
                LOG("[audio-diag] state=%u sink_used=%u sink_in=%u [%u,%u,%u,%u,%u,%u] mix0_used=%u mix0_bufs=%u mix0_vol=%.2f\n",
                    r->state, r->sink_used, r->sink_inputs,
                    r->sink_input[0], r->sink_input[1], r->sink_input[2],
                    r->sink_input[3], r->sink_input[4], r->sink_input[5],
                    r->nmix ? r->mix[0].used : 0u, r->nmix ? r->mix[0].bufs : 0u,
                    r->nmix ? r->mix[0].volume : 0.0f);
                int shown = 0;
                for (uint32_t i = 0; i < r->voices && shown < 4; i++) {
                    Voice *v = &r->voice[i];
                    if (!v->in_use) continue;
                    LOG("[audio-diag] v%u ps=%u fmt=%u rate=%u ch=%u vol=%.2f mix=%d split=0x%x wbc=%u wb0=%llx[%u..%u] drop=%u\n",
                        i, v->play_state, v->fmt, v->rate, v->chans, v->volume,
                        v->mix_id, v->splitter_id, v->wb_count,
                        (unsigned long long)v->wb[0].addr, v->wb[0].start, v->wb[0].end, v->drop);
                    shown++;
                }
                wiiu_mutex_unlock(r->lock);
            }
            ax_cur_delta = 0u;
        }
        if (window_done) {
            win_count++;
            win_peak = 0;
            win_frames = 0u;
        }

        ax_stream_push_planar(&r->ax, out_l, out_r, N);
        if (r->event_handle) hle_event_signal(r->event_handle);
        if (r->update_waiting != 0u) {
            wiiu_thread_yield();
        }
    }
    ax_stream_close(&r->ax);
}

static void update_voice_be(AudioRenderer *r, Voice *v, const uint8_t *p, uint8_t *out) {
    uint8_t is_new = p[8];
    if (is_new) {
        memset(v, 0, sizeof *v);
        v->play_state = 1;
        v->mix_id = -1;
        v->splitter_id = 0xFFFFFFFFu;
        for (int i = 0; i < WB_COUNT; i++) v->wb[i].sent = 1;
        v->is_new = 1;
    }
    v->in_use = 1;
    uint8_t ps = p[10];
    if (ps == 0) v->play_state = 0;
    else if (ps == 1) { if (v->play_state != 1) v->play_state = 2; }
    else if (ps == 2) v->play_state = 3;

    v->fmt         = p[11];
    v->rate        = le_ld32(p + 12);
    uint32_t ch    = le_ld32(p + 24);
    v->chans       = ch > 6 ? 6 : (uint8_t)ch;
    v->pitch       = le_ldf32(p + 28);
    v->volume      = le_ldf32(p + 32);
    v->wb_count    = le_ld32(p + 60);
    v->ds_addr     = le_ld64(p + 72);
    if (v->fmt == 6 && v->ds_addr >= GUEST_LO && v->ds_addr + 32 <= GUEST_HI) {
        if (!v->has_adpcm_coefs || v->cached_ds_addr != v->ds_addr) {
            const uint8_t *cp = (const uint8_t *)g_cptr(v->ds_addr);
            for (int i = 0; i < 16; i++) v->adpcm_coefs[i] = (int16_t)le_ld16(cp + i * 2);
            v->cached_ds_addr = v->ds_addr;
            v->has_adpcm_coefs = 1;
        }
    } else {
        v->has_adpcm_coefs = 0;
        v->cached_ds_addr = 0;
    }
    v->mix_id      = (int32_t)le_ld32(p + 88);
    v->splitter_id = le_ld32(p + 92);
    for (int i = 0; i < 6; i++) v->chan_ids[i] = le_ld32(p + 320 + i * 4);
    v->flush      += p[345];
    v->behaviour   = le_ld16(p + 348);
    if (p[344]) v->drop = 0;

    const float inv16384 = 1.0f / 16384.0f;
    for (int f = 0; f < 2; f++) {
        const uint8_t *b = p + 36 + f * 12;
        if (b[0]) {
            if (!v->bq_on[f]) v->bq_reset[f] = 1;
            v->bq_on[f] = b[0];
            for (int k = 0; k < 5; k++) {
                int16_t coef = (int16_t)le_ld16(b + 2 + k * 2);
                v->bq[f][k] = (float)coef * inv16384;
            }
        } else {
            v->bq_on[f] = 0;
        }
    }

    ChanState *cs0 = &r->chst[v->chan_ids[0] % r->voices];
    if (is_new) {
        for (int c = 0; c < v->chans; c++) {
            memset(r->chst[v->chan_ids[c] % r->voices].valid, 0, WB_COUNT);
        }
    }
    for (int i = 0; i < WB_COUNT; i++) {
        const uint8_t *w = p + 96 + i * 0x38;
        WaveBuf *wb = &v->wb[i];
        if (!cs0->valid[i] && wb->sent) wb->addr = 0;
        if (!w[26]) {
            wb->addr       = le_ld64(w + 0);
            wb->size       = le_ld64(w + 8);
            wb->start      = le_ld32(w + 16);
            wb->end        = le_ld32(w + 20);
            wb->loop       = w[24];
            wb->eos        = w[25];
            wb->loop_count = (int32_t)le_ld32(w + 28);
            wb->ctx        = le_ld64(w + 32);
            wb->loop_start = le_ld32(w + 48);
            wb->loop_end   = le_ld32(w + 52);
            if (((r->revision >> 24) & 0xFFu) - '0' < 8u) {
                wb->loop_count = -1;
                wb->loop_start = wb->loop_end = 0;
            }
            wb->sent = 0;
        }
    }

    if (is_new || v->is_new) {
        memset(out, 0, 0x10);
    } else {
        le_st64(out + 0, cs0->played);
        le_st32(out + 8, cs0->consumed);
        out[12] = v->drop;
        out[13] = 0u;
        out[14] = 0u;
        out[15] = 0u;
    }
}

static void update_splitters_be(AudioRenderer *r, const uint8_t *p) {
    uint32_t nsplit = le_ld32(p + 4);
    uint32_t ndest  = le_ld32(p + 8);
    const uint8_t *q = p + 0x20;
    static int s_sp_diag = 0;
    for (uint32_t i = 0; i < nsplit; i++) {
        uint32_t magic = le_ld32(q);
        if (magic != 0x49444E53u) { // "SNDI"
            if (s_sp_diag < 4) {
                s_sp_diag++;
                LOG("[audio-diag] SNDI mismatch at i=%u/%u got=0x%08x\n", i, nsplit, magic);
            }
            break;
        }
        uint32_t id = le_ld32(q + 4);
        uint32_t n  = le_ld32(q + 12);
        if (n > 4096u) break;
        if (id < r->splitters) {
            Splitter *sp = &r->split[id];
            uint32_t new_ndest = n < SPLIT_DESTS_MAX ? n : SPLIT_DESTS_MAX;
            if (sp->ndest != new_ndest) {
                sp->ndest = new_ndest;
                r->topo_dirty = 1u;
            }
            for (uint32_t k = 0; k < new_ndest; k++) {
                int32_t d = (int32_t)le_ld32(q + 16 + k * 4);
                if (sp->dest[k] != d) {
                    sp->dest[k] = d;
                    r->topo_dirty = 1u;
                }
            }
        }
        // ACNH v1.0.0 SplitterInfo::GetInParameterSize(n) = 0x1C + n*4 (even when n == 0!)
        q += 0x1Cu + n * 4u;
    }
    for (uint32_t i = 0; i < ndest; i++, q += 0x70) {
        uint32_t magic = le_ld32(q);
        if (magic != 0x44444E53u) { // "SNDD"
            if (s_sp_diag < 4) {
                s_sp_diag++;
                LOG("[audio-diag] SNDD mismatch at i=%u/%u got=0x%08x (off=0x%zx)\n",
                    i, ndest, magic, (size_t)(q - p));
            }
            break;
        }
        uint32_t id = le_ld32(q + 4);
        if (id >= r->split_dests) continue;
        SplitDest *d = &r->sdest[id];
        uint8_t used = q[0x6C];
        if (!used) {
            if (d->used) {
                d->used = 0;
                d->raw_valid = 0;
                r->topo_dirty = 1u;
            }
            continue;
        }
        int32_t new_mix = (int32_t)le_ld32(q + 0x68);
        uint8_t *raw_dst = r->raw_sdest ? (r->raw_sdest + (size_t)id * 0x60u) : NULL;
        if (!d->used) {
            if (raw_dst) {
                memcpy(raw_dst, q + 8, 0x60u);
                d->raw_valid = 1u;
            }
            d->mix = new_mix;
            for (int k = 0; k < MIXBUF_MAX; k++) d->vol[k] = le_ldf32(q + 8 + k * 4);
            memcpy(d->prev, d->vol, sizeof d->prev);
            d->used = used;
            r->topo_dirty = 1u;
        } else {
            if (d->mix != new_mix) {
                d->mix = new_mix;
                r->topo_dirty = 1u;
            }
            d->used = used;
            if (!raw_dst || !d->raw_valid || memcmp(raw_dst, q + 8, 0x60u) != 0) {
                if (raw_dst) {
                    memcpy(raw_dst, q + 8, 0x60u);
                    d->raw_valid = 1u;
                }
                for (int k = 0; k < MIXBUF_MAX; k++) d->vol[k] = le_ldf32(q + 8 + k * 4);
            }
        }
    }
}

static void update_mix_be(AudioRenderer *r, const uint8_t *p, int id) {
    if (id < 0 || (uint32_t)id >= r->nmix) return;
    Mix *m = &r->mix[id];
    uint8_t used = p[12];
    if (!used) {
        if (m->used) {
            m->used = 0;
            m->raw_valid = 0;
            m->raw_bufs = 0;
            r->topo_dirty = 1u;
        }
        return;
    }
    uint8_t old_used = m->used;
    int32_t old_dest = m->dest;
    uint32_t old_split = m->dest_splitter;

    uint32_t bufs = le_ld32(p + 8);
    if (bufs > MIXBUF_MAX) bufs = MIXBUF_MAX;
    int32_t dest = (int32_t)le_ld32(p + 0x924);
    uint32_t dest_splitter = le_ld32(p + 0x928);

    m->used          = used;
    m->volume        = le_ldf32(p + 0);
    m->bufs          = bufs;
    m->dest          = dest;
    m->dest_splitter = dest_splitter;
    if (!old_used || dest != old_dest || dest_splitter != old_split) {
        r->topo_dirty = 1u;
    }

    if (id != 0 && dest >= 0 && (uint32_t)dest < r->nmix && bufs > 0u) {
        size_t vol_bytes = (size_t)bufs * (MIXBUF_MAX * 4u);
        uint8_t *raw_dst = r->raw_mix ? (r->raw_mix + (size_t)id * 0x900u) : NULL;
        if (!raw_dst || !m->raw_valid || m->raw_bufs < bufs || memcmp(raw_dst, p + 0x24, vol_bytes) != 0) {
            if (raw_dst) {
                memcpy(raw_dst, p + 0x24, vol_bytes);
                m->raw_valid = 1u;
                m->raw_bufs  = (uint8_t)bufs;
            }
            for (uint32_t row = 0; row < bufs; row++) {
                float *dst_row = m->vol + row * MIXBUF_MAX;
                const uint8_t *src_row = p + 0x24 + row * MIXBUF_MAX * 4u;
                for (int col = 0; col < MIXBUF_MAX; col++) {
                    dst_row[col] = le_ldf32(src_row + col * 4);
                }
            }
        }
    }
    if (!m->buf) m->buf = audio_alloc_f32_aligned((size_t)MIXBUF_MAX * r->sample_count);
}

static void audren_request_update(AudioRenderer *r, HleIpcReq *req) {
    HleIpcBuf *in = ipc_in_buf(req, 0);
    HleIpcBuf *out = ipc_out_buf(req, 0);
    if (!in || !out || !in->addr || !out->addr || in->size < 0x40 || out->size < 0x40) return;

    const uint8_t *ip = (const uint8_t *)g_cptr(in->addr);
    uint8_t *op = (uint8_t *)g_ptr(out->addr);
    uint32_t rev         = le_ld32(ip + 0);
    uint32_t behavior_sz = le_ld32(ip + 4);
    uint32_t pools_sz    = le_ld32(ip + 8);
    uint32_t voices_sz   = le_ld32(ip + 12);
    uint32_t chans_sz    = le_ld32(ip + 16);
    uint32_t effects_sz  = le_ld32(ip + 20);
    uint32_t mixes_sz    = le_ld32(ip + 24);
    uint32_t sinks_sz    = le_ld32(ip + 28);
    uint32_t perf_sz     = le_ld32(ip + 32);
    uint32_t total_in    = le_ld32(ip + 60);

    uint32_t npools   = pools_sz / 0x20u;
    uint32_t nvoices  = voices_sz / 0x170u;
    uint32_t neffects = effects_sz / 0xC0u;
    uint32_t nchans   = chans_sz / 0x70u;
    uint32_t nsinks   = sinks_sz / 0x140u;
    if (nvoices > r->voices) nvoices = r->voices;
    if (nchans > r->voices) nchans = r->voices;

    // Targeted zeroing of output header + memory pools before taking r->lock
    memset(op, 0, 0x40u);
    le_st32(op + 0, rev);
    uint32_t o = 0x40u;

    const uint8_t *pin = ip + 0x40u + behavior_sz;
    le_st32(op + 8, npools * 0x10u);
    for (uint32_t i = 0; i < npools && o + 0x10u <= out->size; i++, o += 0x10u) {
        uint32_t st = le_ld32(pin + i * 0x20u + 0x10u);
        le_st32(op + o, st == 4u ? 5u : (st == 2u ? 3u : st));
        le_st32(op + o + 4u, 0u);
        le_st64(op + o + 8u, 0ull);
    }

    audren_waiting_inc(&r->update_waiting);
    wiiu_mutex_lock(r->lock);
    audren_waiting_dec(&r->update_waiting);

    // Channel resources (raw-LE dirty tracking skips unchanged 24-float rows)
    const uint8_t *cin = pin + pools_sz;
    for (uint32_t i = 0; i < nchans; i++) {
        const uint8_t *c = cin + i * 0x70u;
        uint32_t id = le_ld32(c);
        if (id >= r->voices) continue;
        ChanRes *cr = &r->chres[id];
        uint8_t used = c[0x64];
        cr->used = used;
        if (used) {
            uint8_t *raw_dst = r->raw_chres ? (r->raw_chres + (size_t)id * 0x60u) : NULL;
            if (!raw_dst || !cr->raw_valid || memcmp(raw_dst, c + 4, 0x60u) != 0) {
                if (raw_dst) {
                    memcpy(raw_dst, c + 4, 0x60u);
                    cr->raw_valid = 1u;
                }
                for (int k = 0; k < MIXBUF_MAX; k++) cr->mix[k] = le_ldf32(c + 4 + k * 4);
            }
        }
    }

    // Voices
    const uint8_t *vin = cin + chans_sz;
    uint32_t v_start = o;
    for (uint32_t i = 0; i < r->voices; i++) r->voice[i].in_use = 0;
    for (uint32_t i = 0; i < nvoices && o + 0x10u <= out->size; i++, o += 0x10u) {
        const uint8_t *v = vin + i * 0x170u;
        if (v[9]) {
            update_voice_be(r, &r->voice[i], v, op + o);
        } else {
            le_st64(op + o + 0u, 0ull);
            le_st64(op + o + 8u, 0ull);
        }
    }
    le_st32(op + 12, o - v_start);

    // Effects (raw-LE dirty tracking skips static EffectInParameter records)
    const uint8_t *ein = vin + voices_sz;
    uint32_t e_start = o;
    uint32_t parsed_fx = 0u;
    const float inv16384 = 1.0f / 16384.0f;
    for (uint32_t i = 0; i < neffects && o + 0x10u <= out->size; i++, o += 0x10u) {
        const uint8_t *e = ein + i * 0xC0u;
        le_st64(op + o + 0u, 0ull);
        le_st64(op + o + 8u, 0ull);
        op[o] = e[2] ? 3u : 4u;
        if (i >= MAX_EFFECTS) continue;
        parsed_fx = i + 1u;
        Effect *fx = &r->fx[i];
        uint8_t type   = e[0];
        uint8_t is_new = e[1];
        if (type == 0u && is_new == 0u && fx->type == 0u) continue;
        uint8_t *raw_dst = (r->raw_fx && i < r->raw_fx_cap) ? (r->raw_fx + (size_t)i * 0xC0u) : NULL;
        if (!is_new && raw_dst && fx->raw_valid && memcmp(raw_dst, e, 0xC0u) == 0) {
            continue;
        }
        uint8_t  old_type   = fx->type;
        int32_t  old_mix_id = fx->mix_id;
        uint32_t old_order  = fx->order;
        uint8_t  en         = e[2];
        if (is_new || fx->type != type) {
            memset(fx, 0, sizeof *fx);
        }
        if (raw_dst) {
            memcpy(raw_dst, e, 0xC0u);
            fx->raw_valid = 1u;
        }
        fx->type    = type;
        fx->enabled = en;
        fx->mix_id  = (int32_t)le_ld32(e + 4);
        fx->order   = le_ld32(e + 0x18);
        if (fx->type != old_type || fx->mix_id != old_mix_id || fx->order != old_order) {
            r->topo_dirty = 1u;
        }
        const uint8_t *d = e + 0x20;
        if (type == 1u) { // BufferMixer
            memcpy(fx->in,  d + 0x00, 24);
            memcpy(fx->out, d + 0x18, 24);
            for (int c = 0; c < 24; c++) fx->bm_vol[c] = le_ldf32(d + 0x30 + c * 4);
            uint32_t ch = le_ld32(d + 0x90);
            fx->ch = ch > 24u ? 24u : ch;
        } else if (type == 2u) { // Aux
            memcpy(fx->in,  d + 0x00, 24);
            memcpy(fx->out, d + 0x18, 24);
            uint32_t ch = le_ld32(d + 0x30);
            fx->ch          = ch > 24u ? 24u : ch;
            fx->send_info   = le_ld64(d + 0x40);
            fx->return_info = le_ld64(d + 0x50);
        } else if (type == 3u || type == 4u || type == 5u) { // Delay, Reverb, I3dl2Reverb
            memcpy(fx->in,  d + 0x00, 6);
            memcpy(fx->out, d + 0x06, 6);
            uint32_t ch = le_ld16(d + 0x0E);
            fx->ch = ch > 6u ? 6u : ch;
        } else if (type == 6u) { // BiquadFilter
            memcpy(fx->in,  d + 0x00, 6);
            memcpy(fx->out, d + 0x06, 6);
            if (en) {
                for (int k = 0; k < 3; k++) fx->bq_b[k] = (float)(int16_t)le_ld16(d + 0x0C + k * 2) * inv16384;
                for (int k = 0; k < 2; k++) fx->bq_a[k] = (float)(int16_t)le_ld16(d + 0x12 + k * 2) * inv16384;
            }
            uint32_t ch = d[0x16];
            fx->ch = ch > 6u ? 6u : ch;
            if (is_new) memset(fx->bq_s, 0, sizeof fx->bq_s);
        } else {
            fx->ch = 0u;
        }
    }
    if (r->nfx != parsed_fx) {
        r->nfx = parsed_fx;
        r->topo_dirty = 1u;
    }
    le_st32(op + 20, o - e_start);

    // Splitters
    const uint8_t *min = ein + effects_sz;
    static int s_hdr_diag = 0;
    if (r->splitters && le_ld32(min) == 0x48444E53u) { // "SNDH"
        update_splitters_be(r, min);
    } else if (s_hdr_diag < 2 && r->splitters) {
        s_hdr_diag++;
        LOG("[audio-diag] at ein+effects_sz: magic=0x%08x (want SNDH) splitters=%u dests=%u effects_sz=%u mixes_sz=%u\n",
            le_ld32(min), r->splitters, r->split_dests, effects_sz, mixes_sz);
    }

    // Mixes & Sinks
    if (total_in <= in->size && total_in >= perf_sz + sinks_sz + mixes_sz) {
        const uint8_t *sin = ip + total_in - perf_sz - sinks_sz;
        min = sin - mixes_sz;
        if ((((r->revision >> 24) & 0xFFu) - '0') >= 7u && le_ld32(min) == 0xCAFEBABEu) {
            uint32_t n = le_ld32(min + 4);
            for (uint32_t i = 0; i < n; i++) {
                const uint8_t *m = min + 0x20u + i * 0x930u;
                update_mix_be(r, m, (int32_t)le_ld32(m + 16));
            }
        } else {
            for (uint32_t i = 0; i < mixes_sz / 0x930u; i++) {
                update_mix_be(r, min + i * 0x930u, (int)i);
            }
        }
        uint32_t sink_out_bytes = nsinks * 0x20u;
        le_st32(op + 28, sink_out_bytes);
        if (o < out->size && sink_out_bytes > 0u) {
            uint32_t avail = (uint32_t)(out->size - o);
            memset(op + o, 0, sink_out_bytes < avail ? sink_out_bytes : avail);
        }
        for (uint32_t i = 0; i < nsinks; i++, o += 0x20u) {
            const uint8_t *s = sin + i * 0x140u;
            if (s[0] == 1) {
                r->sink_used = s[1];
                uint32_t n = le_ld32(s + 0x120u);
                r->sink_inputs = n > 6 ? 6 : (uint8_t)n;
                memcpy(r->sink_input, s + 0x124u, 6);
            }
        }
    }

    // Recompute mix_depth, per-mix sorted effect indices, and Aux list ONLY when topology changed
    if (r->topo_dirty != 0u) {
        int32_t maxd = 0;
        for (uint32_t m = 0; m < r->nmix; m++) {
            r->mix[m].fx_count = 0u;
            if (m == 0u || !r->mix[m].used) {
                r->mix[m].depth = 0;
            } else {
                int32_t d = (int32_t)mix_depth(r, m, 0);
                r->mix[m].depth = d;
                if (d > maxd) maxd = d;
            }
        }
        r->max_mix_depth = maxd;
        r->aux_fx_count = 0u;
        uint32_t nfx = r->nfx < MAX_EFFECTS ? r->nfx : MAX_EFFECTS;
        for (uint32_t i = 0; i < nfx; i++) {
            Effect *fx = &r->fx[i];
            if (fx->type == 0u) continue;
            if (fx->type == 2u && r->aux_fx_count < MAX_EFFECTS) {
                r->aux_fx_idxs[r->aux_fx_count++] = (uint8_t)i;
            }
            if (fx->mix_id >= 0 && (uint32_t)fx->mix_id < r->nmix) {
                Mix *ms = &r->mix[fx->mix_id];
                if (ms->fx_count < MAX_EFFECTS) {
                    ms->fx_idxs[ms->fx_count++] = (uint8_t)i;
                }
            }
        }
        for (uint32_t m = 0; m < r->nmix; m++) {
            Mix *ms = &r->mix[m];
            for (uint32_t i = 1; i < ms->fx_count; i++) {
                uint8_t key = ms->fx_idxs[i];
                uint32_t key_ord = r->fx[key].order;
                int32_t j = (int32_t)i - 1;
                while (j >= 0 && r->fx[ms->fx_idxs[j]].order > key_ord) {
                    ms->fx_idxs[j + 1] = ms->fx_idxs[j];
                    j--;
                }
                ms->fx_idxs[j + 1] = key;
            }
        }
        r->topo_dirty = 0u;
    }

    // Keep Aux send/return headers zeroed even when mix is silent and topology is unchanged
    for (uint32_t k = 0; k < r->aux_fx_count; k++) {
        Effect *fx = &r->fx[r->aux_fx_idxs[k]];
        if (fx->send_info >= GUEST_LO && fx->send_info + 0x50ull <= GUEST_HI) {
            g_st32(fx->send_info + 0x40ull, 0u);
            g_st32(fx->send_info + 0x44ull, 0u);
            g_st32(fx->send_info + 0x4Cull, 0u);
        }
        if (fx->return_info >= GUEST_LO && fx->return_info + 0x50ull <= GUEST_HI) {
            g_st32(fx->return_info + 0x40ull, 0u);
            g_st32(fx->return_info + 0x44ull, 0u);
            g_st32(fx->return_info + 0x4Cull, 0u);
        }
    }

    uint64_t elapsed = r->elapsed_frames;
    wiiu_mutex_unlock(r->lock);

    uint32_t perf_out = perf_sz ? 0x10u : 0u;
    uint32_t tail_zero = perf_out + 0xB0u;
    if (o < out->size) {
        uint32_t avail = (uint32_t)(out->size - o);
        memset(op + o, 0, tail_zero < avail ? tail_zero : avail);
    }
    le_st32(op + 32, perf_out);
    o += perf_out;
    le_st32(op + 4, 0xB0u); // behavior/error info
    o += 0xB0u;
    if ((((r->revision >> 24) & 0xFFu) - '0') >= 5u) {
        le_st32(op + 40, 0x10u);
        if (o + 0x10u <= out->size) {
            le_st64(op + o, elapsed);
            le_st64(op + o + 8u, 0ull);
        }
        o += 0x10u;
    }
    le_st32(op + 60, o);
}

static AudioRenderer *g_active_renderers[4];
typedef struct AudioOut AudioOut;
static AudioOut *g_active_audouts[4];

static void audren_close(HleService *s) {
    AudioRenderer *r = (AudioRenderer *)s->state;
    if (!r) return;
    r->quit = true;
    if (r->thread) { wiiu_thread_join(r->thread); r->thread = NULL; }
    ax_stream_close(&r->ax);
    for (int i = 0; i < 4; i++) if (g_active_renderers[i] == r) g_active_renderers[i] = NULL;
    for (uint32_t m = 0; m < r->nmix; m++) free(r->mix[m].buf);
    free(r->voice); free(r->chres); free(r->chst); free(r->mix);
    free(r->split); free(r->sdest); free(r->fx_tmp);
    free(r->raw_mix); free(r->raw_chres); free(r->raw_sdest); free(r->raw_fx);
    if (r->lock) wiiu_mutex_destroy(r->lock);
    free(r);
    s->state = NULL;
}

static void audio_renderer_handler(HleService *s, HleIpcReq *req, HleIpcResp *resp) {
    AudioRenderer *r = (AudioRenderer *)s->state;
    switch (req->cmd) {
    case 0: ipc_out_u32(resp, 0, r->sample_rate); break;
    case 1: ipc_out_u32(resp, 0, r->sample_count); break;
    case 2: ipc_out_u32(resp, 0, r->mix_buffers); break;
    case 3: ipc_out_u32(resp, 0, r->state); break;
    case 4: case 10: audren_request_update(r, req); break;
    case 5: r->state = 0; break;
    case 6: r->state = 1; break;
    case 7: resp->copy_handles[resp->ncopy++] = r->event_handle; break;
    case 8: break;
    case 9: ipc_out_u32(resp, 0, 100u); break;
    default: break;
    }
}

static uint32_t g_auddev_evs[3];

static void audio_device_handler(HleService *s, HleIpcReq *req, HleIpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 0: case 6: {
        HleIpcBuf *b = ipc_out_buf(req, 0);
        if (b && b->addr && b->size >= 0x100) {
            g_zero(b->addr, 0x100);
            g_write(b->addr, "AudioTvOutput", 14);
        }
        ipc_out_u32(resp, 0, 1u);
        break;
    }
    case 3: case 10: {
        HleIpcBuf *b = ipc_out_buf(req, 0);
        if (b && b->addr && b->size >= 14) g_write(b->addr, "AudioTvOutput", 14);
        break;
    }
    case 4: case 11: case 12: {
        int idx = (req->cmd == 4) ? 0 : (req->cmd == 11 ? 1 : 2);
        if (!g_auddev_evs[idx]) g_auddev_evs[idx] = hle_event_create(false);
        resp->copy_handles[resp->ncopy++] = g_auddev_evs[idx];
        break;
    }
    case 5: ipc_out_u32(resp, 0, 2u); break;
    case 8: ipc_out_f32(resp, 0, 1.0f); break;
    default: break;
    }
}

static void audren_u_handler(HleService *s, HleIpcReq *req, HleIpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 0: { // OpenAudioRenderer
        AudioRenderer *r = (AudioRenderer *)calloc(1, sizeof *r);
        r->sample_rate  = ipc_in_u32(req, 0);  if (!r->sample_rate) r->sample_rate = 48000u;
        r->sample_count = ipc_in_u32(req, 4);  if (!r->sample_count) r->sample_count = 240u;
        r->mix_buffers  = ipc_in_u32(req, 8);
        r->submixes     = ipc_in_u32(req, 12);
        r->voices       = ipc_in_u32(req, 16); if (r->voices == 0 || r->voices > 256u) r->voices = 128u;
        r->sinks        = ipc_in_u32(req, 20);
        r->effects      = ipc_in_u32(req, 24);
        r->perf_frames  = ipc_in_u32(req, 28);
        r->splitters    = ipc_in_u32(req, 36); if (r->splitters > 512u) r->splitters = 512u;
        r->split_dests  = ipc_in_u32(req, 40); if (r->split_dests > 2048u) r->split_dests = 2048u;
        r->revision     = ipc_in_u32(req, 48);
        r->state        = 1;
        r->nmix         = r->submixes + 1u;
        r->lock         = wiiu_mutex_create();
        r->voice        = (Voice *)calloc(r->voices, sizeof(Voice));
        r->chres        = (ChanRes *)calloc(r->voices, sizeof(ChanRes));
        r->chst         = (ChanState *)calloc(r->voices, sizeof(ChanState));
        r->mix          = (Mix *)calloc(r->nmix, sizeof(Mix));
        r->split        = (Splitter *)calloc(r->splitters ? r->splitters : 1u, sizeof(Splitter));
        r->sdest        = (SplitDest *)calloc(r->split_dests ? r->split_dests : 1u, sizeof(SplitDest));
        r->topo_dirty   = 1u;
        r->raw_mix      = (uint8_t *)calloc(r->nmix, 0x900u);
        r->raw_chres    = (uint8_t *)calloc(r->voices, 0x60u);
        r->raw_sdest    = (uint8_t *)calloc(r->split_dests ? r->split_dests : 1u, 0x60u);
        r->raw_fx_cap   = (r->effects > 0u && r->effects < MAX_EFFECTS) ? r->effects : MAX_EFFECTS;
        r->raw_fx       = (uint8_t *)calloc(r->raw_fx_cap, 0xC0u);
        uint32_t fx_n   = r->sample_count > 1024u ? 1024u : r->sample_count;
        r->fx_tmp       = audio_alloc_f32_aligned((size_t)MIXBUF_MAX * fx_n);
        for (uint32_t i = 0; i < r->split_dests; i++) r->sdest[i].mix = 0x7FFFFFFF;
        r->event_handle = hle_event_create(false);

        // ax_stream_open() runs inside audren_worker_main() on Core 2 (WIIU_CORE_IO)
        r->thread = wiiu_thread_create("ACNHAudrenC2", audren_worker_main, r, 32768, 11, WIIU_CORE_IO);
        for (int i = 0; i < 4; i++) if (!g_active_renderers[i]) { g_active_renderers[i] = r; break; }

        LOG("[audren] opened %u Hz, %u smp/frame, %u voices, %u mixes, %u splitters (%u dests), %u fx, rev=0x%08x (Core 2 AX)\n",
            r->sample_rate, r->sample_count, r->voices, r->nmix, r->splitters, r->split_dests, r->effects, r->revision);
        HleService *svc = hle_service_new("IAudioRenderer", audio_renderer_handler, r);
        svc->on_close = audren_close;
        hle_ipc_return_object(resp, svc);
        break;
    }
    case 1: { // GetWorkBufferSize
        uint64_t samples = ipc_in_u32(req, 4);
        uint64_t mbufs   = ipc_in_u32(req, 8);
        uint64_t voices  = ipc_in_u32(req, 16);
        uint64_t effects = ipc_in_u32(req, 24);
        uint64_t size = 0x10000ull + voices * 0x1000ull + (mbufs + 6ull) * samples * 8ull + effects * 0x4000ull;
        ipc_out_u64(resp, 0, (size + 0xFFFull) & ~0xFFFull);
        break;
    }
    case 2: case 4:
        hle_ipc_return_object(resp, hle_service_new("IAudioDevice", audio_device_handler, NULL));
        break;
    default:
        break;
    }
}

// ============================================================================
// 3. audout:u (Direct PCM16 output backed by Wii U AX voices on Core 2)
// ============================================================================
struct AudioOut {
    uint32_t       rate, channels, state;
    uint64_t       tags[32], sizes[32], datas[32];
    int            queued, released_n;
    uint64_t       released[32];
    uint32_t       ev_handle;
    uint64_t       played;
    WiiuMutex     *lock;
    WiiuCond      *cv;
    AxStereoStream ax;
    WiiuThread    *thread;
    volatile bool  quit;
};

static void audout_worker_main(void *arg) {
    AudioOut *a = (AudioOut *)arg;
    // Always open sndcore2 AX on Core 2 (WIIU_CORE_IO)
    ax_stream_open(&a->ax, a->rate);
    int16_t lbuf[1024], rbuf[1024];
    int16_t zbuf[240];
    memset(zbuf, 0, sizeof zbuf);
    uint32_t ch = a->channels ? a->channels : 2u;
    // AX ring starts zeroed; only drain silence after non-zero audio has been pushed.
    uint32_t silence_rem = 0u;

    while (!a->quit) {
        wiiu_mutex_lock(a->lock);
        uint64_t sz = 0, tag = 0, data_ga = 0;
        while (!a->quit && (a->state != 0u || a->queued == 0)) {
            if (!a->ax.started || silence_rem == 0u) {
                wiiu_cond_wait(a->cv, a->lock);
                continue;
            }
            // Ring still has tail audio: break out to feed silence until the 4096-sample ring is clean
            break;
        }
        if (a->quit) {
            wiiu_mutex_unlock(a->lock);
            break;
        }
        if (a->state == 0u && a->queued > 0) {
            sz = a->sizes[0];
            tag = a->tags[0];
            data_ga = a->datas[0];
        }
        wiiu_mutex_unlock(a->lock);

        if (!sz) {
            // Drain silence through the looping AX ring so stale audio never replays, then sleep on condvar
            if (a->ax.started && silence_rem > 0u) {
                if (ax_stream_queued_samples(&a->ax) < 960u) {
                    ax_stream_push_planar(&a->ax, zbuf, zbuf, 240u);
                    silence_rem = (silence_rem > 240u) ? (silence_rem - 240u) : 0u;
                }
                wiiu_mutex_lock(a->lock);
                if (!a->quit && (a->state != 0u || a->queued == 0) && silence_rem > 0u) {
                    wiiu_cond_timedwait_ns(a->cv, a->lock, 5000000ull);
                }
                wiiu_mutex_unlock(a->lock);
            }
            continue;
        }
        uint64_t total_frames = sz / (2u * ch);
        uint64_t done = 0;
        const uint8_t *src = (data_ga >= GUEST_LO && data_ga + sz <= GUEST_HI) ? (const uint8_t *)g_cptr(data_ga) : NULL;

        while (done < total_frames && !a->quit) {
            uint32_t chunk = (uint32_t)((total_frames - done) > 1024u ? 1024u : (total_frames - done));
            if (src) {
                for (uint32_t i = 0; i < chunk; i++) {
                    const uint8_t *p = src + (done + i) * ch * 2u;
                    lbuf[i] = (int16_t)le_ld16(p);
                    rbuf[i] = (ch >= 2) ? (int16_t)le_ld16(p + 2) : lbuf[i];
                }
            } else {
                memset(lbuf, 0, chunk * sizeof(int16_t));
                memset(rbuf, 0, chunk * sizeof(int16_t));
            }
            if (a->ax.started) {
                while (ax_stream_queued_samples(&a->ax) > (AX_RING_SAMPLES / 2u) && !a->quit) {
                    wiiu_sleep_ns(2000000ull);
                }
                ax_stream_push_planar(&a->ax, lbuf, rbuf, chunk);
                silence_rem = AX_RING_SAMPLES;
            } else {
                wiiu_sleep_ns((uint64_t)chunk * 1000000000ull / (a->rate ? a->rate : 48000u));
            }
            done += chunk;
        }

        wiiu_mutex_lock(a->lock);
        if (a->queued > 0 && a->tags[0] == tag) {
            if (a->released_n < 32) a->released[a->released_n++] = tag;
            memmove(a->tags,  a->tags  + 1, (size_t)(a->queued - 1) * 8u);
            memmove(a->sizes, a->sizes + 1, (size_t)(a->queued - 1) * 8u);
            memmove(a->datas, a->datas + 1, (size_t)(a->queued - 1) * 8u);
            a->queued--;
            a->played += total_frames;
        }
        wiiu_mutex_unlock(a->lock);
        if (a->ev_handle) hle_event_signal(a->ev_handle);
    }
}

static void audout_close(HleService *s) {
    AudioOut *a = (AudioOut *)s->state;
    if (!a) return;
    if (a->lock) wiiu_mutex_lock(a->lock);
    a->quit = true;
    if (a->cv) wiiu_cond_broadcast(a->cv);
    if (a->lock) wiiu_mutex_unlock(a->lock);
    if (a->thread) { wiiu_thread_join(a->thread); a->thread = NULL; }
    ax_stream_close(&a->ax);
    for (int i = 0; i < 4; i++) if (g_active_audouts[i] == a) g_active_audouts[i] = NULL;
    if (a->cv) wiiu_cond_destroy(a->cv);
    if (a->lock) wiiu_mutex_destroy(a->lock);
    free(a);
    s->state = NULL;
}

static void audio_out_handler(HleService *s, HleIpcReq *req, HleIpcResp *resp) {
    AudioOut *a = (AudioOut *)s->state;
    switch (req->cmd) {
    case 0: ipc_out_u32(resp, 0, a->state); break;
    case 1:
        wiiu_mutex_lock(a->lock);
        a->state = 0;
        wiiu_cond_signal(a->cv);
        wiiu_mutex_unlock(a->lock);
        break;
    case 2:
        wiiu_mutex_lock(a->lock);
        a->state = 1;
        wiiu_cond_signal(a->cv);
        wiiu_mutex_unlock(a->lock);
        break;
    case 3: case 7: { // AppendAudioOutBuffer(tag) <- {next, samples, capacity, size, offset}
        HleIpcBuf *b = ipc_in_buf(req, 0);
        uint64_t tag = ipc_in_u64(req, 0);
        uint64_t samples = 0, size = 4096, offset = 0;
        if (b && b->addr && b->size >= 0x28) {
            samples = g_ld64(b->addr + 8);
            size    = g_ld64(b->addr + 24);
            offset  = g_ld64(b->addr + 32);
        }
        wiiu_mutex_lock(a->lock);
        if (a->queued < 32) {
            a->tags[a->queued]  = tag;
            a->sizes[a->queued] = size ? size : 4096u;
            a->datas[a->queued] = size ? (samples + offset) : 0;
            a->queued++;
            wiiu_cond_signal(a->cv);
        }
        wiiu_mutex_unlock(a->lock);
        break;
    }
    case 4: resp->copy_handles[resp->ncopy++] = a->ev_handle; break;
    case 5: case 8: { // GetReleasedAudioOutBuffers
        HleIpcBuf *b = ipc_out_buf(req, 0);
        wiiu_mutex_lock(a->lock);
        int n = a->released_n;
        int max_n = b ? (int)(b->size / 8u) : 0;
        if (n > max_n) n = max_n;
        if (b && b->addr && b->size) g_zero(b->addr, (size_t)b->size);
        for (int i = 0; b && b->addr && i < n; i++) g_st64(b->addr + (uint64_t)i * 8u, a->released[i]);
        memmove(a->released, a->released + n, (size_t)(a->released_n - n) * 8u);
        a->released_n -= n;
        wiiu_mutex_unlock(a->lock);
        ipc_out_u32(resp, 0, (uint32_t)n);
        break;
    }
    case 6:  ipc_out_u8(resp, 0, 0u); break;
    case 9:  ipc_out_u32(resp, 0, (uint32_t)a->queued); break;
    case 10: ipc_out_u64(resp, 0, a->played); break;
    case 11: ipc_out_u8(resp, 0, 1u); break;
    case 12: break;
    case 13: ipc_out_f32(resp, 0, 1.0f); break;
    default: break;
    }
}

static void audout_u_handler(HleService *s, HleIpcReq *req, HleIpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 0: case 2: { // ListAudioOuts
        HleIpcBuf *b = ipc_out_buf(req, 0);
        if (b && b->addr && b->size >= 0x100) {
            g_zero(b->addr, 0x100);
            g_write(b->addr, "DeviceOut", 10);
        }
        ipc_out_u32(resp, 0, 1u);
        break;
    }
    case 1: case 3: { // OpenAudioOut
        AudioOut *a = (AudioOut *)calloc(1, sizeof *a);
        a->rate = ipc_in_u32(req, 0);
        if (!a->rate) a->rate = 48000u;
        a->channels = ipc_in_u16(req, 4);
        if (a->channels != 1 && a->channels != 2 && a->channels != 6) a->channels = 2u;
        a->state = 1;
        a->lock = wiiu_mutex_create();
        a->cv = wiiu_cond_create();
        a->ev_handle = hle_event_create(false);
        // ax_stream_open() runs inside audout_worker_main() on Core 2 (WIIU_CORE_IO)
        a->thread = wiiu_thread_create("ACNHAudoutC2", audout_worker_main, a, 32768, 12, WIIU_CORE_IO);
        for (int i = 0; i < 4; i++) if (!g_active_audouts[i]) { g_active_audouts[i] = a; break; }

        HleIpcBuf *b = ipc_out_buf(req, 0);
        if (b && b->addr && b->size >= 10) g_write(b->addr, "DeviceOut", 10);
        ipc_out_u32(resp, 0, a->rate);
        ipc_out_u32(resp, 4, a->channels);
        ipc_out_u32(resp, 8, 2u); // PCM16
        ipc_out_u32(resp, 12, 1u); // stopped
        HleService *svc = hle_service_new("IAudioOut", audio_out_handler, a);
        svc->on_close = audout_close;
        hle_ipc_return_object(resp, svc);
        break;
    }
    default:
        break;
    }
}

void audio_wiiu_shutdown(void) {
    for (int i = 0; i < 4; i++) {
        if (g_active_renderers[i]) {
            g_active_renderers[i]->quit = true;
            if (g_active_renderers[i]->thread) {
                wiiu_thread_join(g_active_renderers[i]->thread);
                g_active_renderers[i]->thread = NULL;
            }
            ax_stream_close(&g_active_renderers[i]->ax);
            g_active_renderers[i] = NULL;
        }
        if (g_active_audouts[i]) {
            AudioOut *ao = g_active_audouts[i];
            if (ao->lock) wiiu_mutex_lock(ao->lock);
            ao->quit = true;
            if (ao->cv) wiiu_cond_broadcast(ao->cv);
            if (ao->lock) wiiu_mutex_unlock(ao->lock);
            if (ao->thread) {
                wiiu_thread_join(ao->thread);
                ao->thread = NULL;
            }
            ax_stream_close(&ao->ax);
            g_active_audouts[i] = NULL;
        }
    }
#ifdef __WIIU__
    if (g_ax_inited && AXIsInit()) {
        AXQuit();
        g_ax_inited = false;
    }
#endif
}

void svc_audio_register(void) {
    if (!g_ax_lock) g_ax_lock = wiiu_mutex_create();
    hle_register_ipc_service("audren:u", audren_u_handler);
    hle_register_ipc_service("audout:u", audout_u_handler);
}
