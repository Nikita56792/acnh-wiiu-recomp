// Native C HLE implementations of Tier-31 ACNH v1.0.0 Doubutsugo (Animalese)
// TD-PSOLA & Voice-DSP Audio Hotspot HLE Pack — 12 registered PCs:
//
//    1. 0x020713c0: Doubutsugo TD-PSOLA Hann overlap-add synthesis loop (COLD main_p4_012)
//    2. 0x0204f540: Doubutsugo O(N^2) pitch-period autocorrelation / difference search (COLD main_p4_011)
//    3. 0x02011170: Doubutsugo decay/release envelope modulator step (76 insns, pure replacement)
//    4. 0x020112d0: Doubutsugo decay/release envelope getter (2 insns leaf)
//    5. 0x02013290: Doubutsugo pitch/glissando linear ramp modulator step (64 insns, pure replacement)
//    6. 0x02013410: Doubutsugo pitch/glissando linear ramp getter (2 insns leaf)
//    7. 0x0202f9a0: Doubutsugo 1-pole IIR low-pass filter (31 insns, eliminates ~16k/f cold sshll)
//    8. 0x0202f8c0: Doubutsugo 1-pole IIR filter coefficient init (54 insns, pure replacement)
//    9. 0x02bf8880: BWAV sample rate getter (101 insns, eliminates 6x/syllable guest_call in 0x020713c0)
//   10. 0x0201f4c0: Doubutsugo chunk modulator step + exp2f pitch/gain calc (83 insns)
//   11. 0x0201f350: Doubutsugo chunk TD-PSOLA driver (88 insns, direct-calls 0x020713c0)
//   12. 0x0201ef00: Doubutsugo syllable synthesizer orchestrator (~270 insns)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// Pure replacement HLEs ONLY (ZERO own-PC dispatch_lookup fallbacks).
// ZERO FMA (-ffp-contract=off + pragma FP_CONTRACT OFF) for 0-ULP IEEE single-precision parity.
// ZERO lwarx/stwcx. or 64-bit atomics emitted in this TU.
// ZERO __thread / TLS variables.
// PPC host stack frame < 1 KiB (the 64 KiB grain scratch buffer lives in guest stack memory).
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "game_hot_hle_t31_audio_dsp.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// Forward declarations for intra-TU direct calls
void hle_game_02bf8880(Cpu *c);
void hle_game_0202f8c0(Cpu *c);
void hle_game_0202f9a0(Cpu *c);
void hle_game_02011170(Cpu *c);
void hle_game_02013290(Cpu *c);
void hle_game_0201f4c0(Cpu *c);
void hle_game_0201f350(Cpu *c);
void hle_game_0201ef00(Cpu *c);

// ============================================================================
// Common endian-safe memory, arithmetic, and dispatch helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)   { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint16_t m_ld16(const uint8_t *m, uint32_t a)  { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a)  { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a)  { return le_ld64(m + a); }
ACNH_ALWAYS_INLINE float    m_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
ACNH_ALWAYS_INLINE void m_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }
ACNH_ALWAYS_INLINE void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

ACNH_ALWAYS_INLINE void v_set_u32(Cpu *c, uint32_t reg, uint32_t bits) {
    memset(&c->v[reg], 0, sizeof(c->v[reg]));
    le_st32(&c->v[reg].b[0], bits);
}

ACNH_ALWAYS_INLINE uint32_t v_get_u32(const Cpu *c, uint32_t reg) {
    return le_ld32(&c->v[reg].b[0]);
}

// Exact bit-pattern float constants from ACNH v1.0.0 main .rodata.
ACNH_ALWAYS_INLINE float f32_from_u32(uint32_t bits) {
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

ACNH_ALWAYS_INLINE uint32_t u32_from_f32(float f) {
    uint32_t bits;
    memcpy(&bits, &f, sizeof(bits));
    return bits;
}

ACNH_ALWAYS_INLINE void v_set_f32(Cpu *c, uint32_t reg, float v) {
    v_set_u32(c, reg, u32_from_f32(v));
}

ACNH_ALWAYS_INLINE float v_get_f32(const Cpu *c, uint32_t reg) {
    return f32_from_u32(v_get_u32(c, reg));
}

// Exact 0-ULP IEEE-754 float32 conversion for signed integers in [-65536, 65535]
// (e.g. s16 samples or s16-s16 differences). Eliminates PPC750 s32->double->float
// (stw 0x43300000 + xoris + lfd + fsub + frsp) inside hot DSP loops!
ACNH_ALWAYS_INLINE float s17_to_f32_exact(int32_t d) {
    uint32_t bits = 0x4b010000u + (uint32_t)d;
    return f32_from_u32(bits) - f32_from_u32(0x4b010000u);
}

#if defined(__GNUC__) && !defined(__clang__)
#define T31_HOT_O3 __attribute__((optimize("O3", "fp-contract=off", "no-jump-tables")))
#else
#define T31_HOT_O3
#endif

typedef union {
    uint32_t u[4];
    float    f[4];
} __attribute__((aligned(16))) T31Cvt4;

// Wave W.4: Software-pipelined 2x4-slot ping-pong autocorrelation sum (0-ULP bit-exact,
// zero FMA). Writes next 4 s17->f32 bit patterns to wr->u[0..3] while loading/accumulating
// the previous 4 floats from rd->f[0..3] (a completely distinct 16-byte stack slot written
// an entire loop iteration earlier), eliminating the PPC750CL 10-12 cycle single-slot
// stw->lfs LSU store-forwarding stall on every sample.
static T31_HOT_O3 __attribute__((noinline))
float t31_diff_sq_sum_fast(const uint8_t *pa, const uint8_t *pb, int32_t win_len) {
    const float bias = f32_from_u32(0x4b010000u);
    T31Cvt4 cvt[2];
    float sum = 0.0f;
    int32_t k = 0;

    if (win_len >= 4) {
        int32_t p0 = (int32_t)(int16_t)le_ld16(pa + 0) - (int32_t)(int16_t)le_ld16(pb + 0);
        int32_t p1 = (int32_t)(int16_t)le_ld16(pa + 2) - (int32_t)(int16_t)le_ld16(pb + 2);
        int32_t p2 = (int32_t)(int16_t)le_ld16(pa + 4) - (int32_t)(int16_t)le_ld16(pb + 4);
        int32_t p3 = (int32_t)(int16_t)le_ld16(pa + 6) - (int32_t)(int16_t)le_ld16(pb + 6);
        cvt[0].u[0] = 0x4b010000u + (uint32_t)p0;
        cvt[0].u[1] = 0x4b010000u + (uint32_t)p1;
        cvt[0].u[2] = 0x4b010000u + (uint32_t)p2;
        cvt[0].u[3] = 0x4b010000u + (uint32_t)p3;
        __asm__ volatile("" : "+m"(cvt[0]));
        pa += 8;
        pb += 8;
        k = 4;

        T31Cvt4 *rd = &cvt[0];
        T31Cvt4 *wr = &cvt[1];
        for (; k + 3 < win_len; k += 4, pa += 8, pb += 8) {
            int32_t d0_i = (int32_t)(int16_t)le_ld16(pa + 0) - (int32_t)(int16_t)le_ld16(pb + 0);
            int32_t d1_i = (int32_t)(int16_t)le_ld16(pa + 2) - (int32_t)(int16_t)le_ld16(pb + 2);
            int32_t d2_i = (int32_t)(int16_t)le_ld16(pa + 4) - (int32_t)(int16_t)le_ld16(pb + 4);
            int32_t d3_i = (int32_t)(int16_t)le_ld16(pa + 6) - (int32_t)(int16_t)le_ld16(pb + 6);
            wr->u[0] = 0x4b010000u + (uint32_t)d0_i;
            wr->u[1] = 0x4b010000u + (uint32_t)d1_i;
            wr->u[2] = 0x4b010000u + (uint32_t)d2_i;
            wr->u[3] = 0x4b010000u + (uint32_t)d3_i;
            float d0 = rd->f[0] - bias;
            float d1 = rd->f[1] - bias;
            float d2 = rd->f[2] - bias;
            float d3 = rd->f[3] - bias;
            __asm__ volatile("" : "+m"(*wr));
            sum = sum + (d0 * d0);
            sum = sum + (d1 * d1);
            sum = sum + (d2 * d2);
            sum = sum + (d3 * d3);
            T31Cvt4 *tmp = rd;
            rd = wr;
            wr = tmp;
        }

        float d0 = rd->f[0] - bias;
        float d1 = rd->f[1] - bias;
        float d2 = rd->f[2] - bias;
        float d3 = rd->f[3] - bias;
        sum = sum + (d0 * d0);
        sum = sum + (d1 * d1);
        sum = sum + (d2 * d2);
        sum = sum + (d3 * d3);
    }

    for (; k < win_len; k++, pa += 2, pb += 2) {
        int32_t d_i = (int32_t)(int16_t)le_ld16(pa) - (int32_t)(int16_t)le_ld16(pb);
        float d = s17_to_f32_exact(d_i);
        sum = sum + (d * d);
    }
    return sum;
}

// Exact 0-ULP IEEE-754 float32 conversion for unsigned integers in [0, 8388607] (< 2^23).
ACNH_ALWAYS_INLINE float u23_to_f32_exact(uint32_t u) {
    uint32_t bits = 0x4b000000u | u;
    return f32_from_u32(bits) - f32_from_u32(0x4b000000u);
}

// Safe sead::Buffer<s16>::operator[] read: returns buf[idx] if (uint32_t)idx < buf_len, else buf[0].
ACNH_ALWAYS_INLINE int16_t safe_ld_s16(const uint8_t *m, uint32_t buf_va, uint32_t buf_len, uint32_t idx) {
    uint32_t ea = (idx < buf_len) ? (buf_va + (idx << 1)) : buf_va;
    return (int16_t)le_ld16(m + ea);
}

// ARM64 UDIV Wd, Wn, Wm semantics (returns 0 on divide-by-zero).
ACNH_ALWAYS_INLINE uint32_t arm64_udiv32(uint32_t a, uint32_t b) {
    return (b != 0u) ? (a / b) : 0u;
}

// Portable arithmetic right shift by 1 matching ARM64 ASR Wd, Wn, #1.
ACNH_ALWAYS_INLINE int32_t arm64_asr32_1(int32_t v) {
    uint32_t u = (uint32_t)v;
    return (int32_t)((u >> 1) | (u & 0x80000000u));
}

// ARM64 FCVTZS Wd, Sn (round toward zero with saturation and NaN -> 0).
// Single-compare fast path: fabsf(f) < 2^31 is false for NaN, +-Inf, and |f| >= 2^31,
// and true for all finite floats whose truncation fits strictly in [INT32_MIN, INT32_MAX].
// Kept strictly inline (no out-of-line call) so hot leaf DSP loops keep coefficients in FPRs!
ACNH_ALWAYS_INLINE int32_t arm64_fcvtzs_s32(float f) {
    if (__builtin_expect(__builtin_fabsf(f) < 2147483648.0f, 1)) {
        return (int32_t)f;
    }
    if (f != f) {
        return 0;
    }
    return (f >= 2147483648.0f) ? INT32_MAX : INT32_MIN;
}

// Exact guest call helper preserving c->x[30].
ACNH_ALWAYS_INLINE void t31_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    guest_call(c, target);
    c->x[30] = saved_lr;
}

static inline float t31_cosf(Cpu *c, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    v_set_f32(c, 0u, x);
    t31_call(c, 0x0320e590ull, ret_lr);
    return v_get_f32(c, 0u);
#else
    (void)c;
    (void)ret_lr;
    return cosf(x);
#endif
}

static inline float t31_sqrtf_exact(Cpu *c, float x, uint64_t ret_lr) {
    float r = sqrtf(x);
#ifdef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(r != r, 0)) {
        v_set_f32(c, 0u, x);
        t31_call(c, 0x0320e570ull, ret_lr);
        r = v_get_f32(c, 0u);
    }
#else
    (void)c;
    (void)ret_lr;
#endif
    return r;
}

static inline float t31_exp2f(Cpu *c, float x, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    v_set_f32(c, 0u, x);
    t31_call(c, 0x0320ec90ull, ret_lr);
    return v_get_f32(c, 0u);
#else
    (void)c;
    (void)ret_lr;
    return exp2f(x);
#endif
}

// ============================================================================
// 1. 0x0204f540: Doubutsugo Pitch-Period Autocorrelation / Difference Search
// ============================================================================
// Pure 0-call leaf HLE (inlines the 6-insn local stack PtrArray init 0x02968060).
//
// Inputs:
//   x0 = self (pitch detector state: [self+0x08]=prev_period, [self+0x0c]=stable_count)
//   x1 = desc ({ u64 buf_ptr; s32 buf_len; s32 start_idx; s32 min_period; s32 max_period; })
// Outputs:
//   w0 = detected pitch period (zero-extended in x0)
//   updates [self+0x08] and [self+0x0c]
ACNH_HOT void hle_game_0204f540(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t self_va = (uint32_t)c->x[0];
    uint32_t desc_va = (uint32_t)c->x[1];

    uint64_t raw_buf_ptr = m_ld64(m, desc_va + 0x00u);
    int32_t  raw_buf_len = (int32_t)m_ld32(m, desc_va + 0x08u);
    int32_t  start_idx   = (int32_t)m_ld32(m, desc_va + 0x0cu);
    int32_t  min_period  = (int32_t)m_ld32(m, desc_va + 0x10u);
    int32_t  max_period  = (int32_t)m_ld32(m, desc_va + 0x14u);

    uint32_t buf_va  = (raw_buf_len > 0 && raw_buf_ptr != 0ull) ? (uint32_t)raw_buf_ptr : 0u;
    int32_t  buf_len = (raw_buf_len > 0 && raw_buf_ptr != 0ull) ? raw_buf_len : 0;

    int32_t stable_cnt = (int32_t)m_ld32(m, self_va + 0x0cu);
    int32_t max_search = max_period;
    if (stable_cnt >= 4) {
        int32_t prev = (int32_t)m_ld32(m, self_va + 0x08u);
        int32_t limit = (int32_t)(((uint32_t)prev & 0xfffffffeu) + (uint32_t)arm64_asr32_1(prev));
        if (limit <= max_search) {
            max_search = limit;
        }
    }

    int32_t end_pos = (int32_t)((uint32_t)max_search + (uint32_t)start_idx);
    if (end_pos > buf_len) {
        end_pos = buf_len;
    }

    int32_t cur_pos = (int32_t)((uint32_t)start_idx + (uint32_t)min_period);
    if (cur_pos >= end_pos) {
        m_st32(m, self_va + 0x08u, (uint32_t)min_period);
        m_st32(m, self_va + 0x0cu, 0u);
        c->x[0] = (uint64_t)(uint32_t)min_period;
        return;
    }

    const float kLargeInv = f32_from_u32(0x4b189680u); // 10000000.0f (@ 0x039d5e58)
    const float kPenaltyK = f32_from_u32(0x3d23d70au); // 0.04f       (@ 0x039d61a8)
    const float kThreshK  = f32_from_u32(0x3f4ccccdu); // 0.8f        (@ 0x039d5dbc)

    int32_t rem = (int32_t)((uint32_t)buf_len - (uint32_t)start_idx);
    int32_t half_max = arm64_asr32_1(max_period);
    int32_t win_len = (rem > half_max) ? half_max : rem;

    int16_t peak     = safe_ld_s16(m, buf_va, (uint32_t)buf_len, (uint32_t)cur_pos);
    int16_t prev_neg = 0;
    float   max_score = 0.0f;

    int32_t cand_pos[8];
    float   cand_score[8];
    int32_t cand_count = 0;

    int64_t pos64    = (int64_t)cur_pos;
    int64_t end64    = (int64_t)end_pos;
    int64_t min_p64  = (int64_t)min_period;
    int64_t blen64   = (int64_t)buf_len;
    uint32_t blen_u  = (uint32_t)buf_len;
    uint32_t start_u = (uint32_t)start_idx;

    // Pre-check whether [start_idx, start_idx + win_len) is strictly in-bounds.
    int start_in_bounds = (win_len >= 1) &&
                          (start_u < blen_u) &&
                          ((uint32_t)win_len <= blen_u - start_u);
    const uint8_t *start_ptr = start_in_bounds ? (m + buf_va + (start_u << 1)) : NULL;

    for (; pos64 < end64; pos64++) {
        if (cand_count >= 8) {
            break;
        }

        uint32_t cur_u = (uint32_t)pos64;
        int32_t sample = (int32_t)safe_ld_s16(m, buf_va, blen_u, cur_u);
        if (sample > (int32_t)peak) {
            peak = (int16_t)sample;
        }
        int16_t neg_sample = (int16_t)(0u - (uint32_t)sample);

        if (prev_neg < 0 && neg_sample >= 1) {
            if (peak < 129) {
                peak = 0;
                prev_neg = neg_sample;
                continue;
            }
            if (pos64 + min_p64 >= blen64) {
                break;
            }

            float inv_sum1;
            float inv_sum2;
            int32_t lag = (int32_t)(cur_u - start_u);

            if (win_len < 1) {
                inv_sum1 = kLargeInv;
                inv_sum2 = kLargeInv;
            } else {
                // First autocorrelation difference sum: lag = cur_pos - start_idx.
                // Software-pipelined 2x4-slot ping-pong (0-ULP bit-exact, zero stw->lfs stalls).
                float sum1 = 0.0f;
                if (start_in_bounds && cur_u < blen_u && (uint32_t)win_len <= blen_u - cur_u) {
                    sum1 = t31_diff_sq_sum_fast(start_ptr, m + buf_va + (cur_u << 1), win_len);
                } else {
                    for (int32_t k = 0; k < win_len; k++) {
                        int32_t a = (int32_t)safe_ld_s16(m, buf_va, blen_u, start_u + (uint32_t)k);
                        int32_t b = (int32_t)safe_ld_s16(m, buf_va, blen_u, cur_u + (uint32_t)k);
                        float d = s17_to_f32_exact(a - b);
                        sum1 = sum1 + (d * d);
                    }
                }
                inv_sum1 = (sum1 == 0.0f) ? kLargeInv : (1.0f / sum1);

                // Second autocorrelation difference sum: half-lag = (cur_pos - start_idx) / 2.
                int32_t half_lag = lag / 2;
                uint32_t half_u  = start_u + (uint32_t)half_lag;
                float sum2 = 0.0f;
                if (start_in_bounds && half_u < blen_u && (uint32_t)win_len <= blen_u - half_u) {
                    sum2 = t31_diff_sq_sum_fast(start_ptr, m + buf_va + (half_u << 1), win_len);
                } else {
                    for (int32_t k = 0; k < win_len; k++) {
                        int32_t a = (int32_t)safe_ld_s16(m, buf_va, blen_u, start_u + (uint32_t)k);
                        int32_t b = (int32_t)safe_ld_s16(m, buf_va, blen_u, half_u + (uint32_t)k);
                        float d = s17_to_f32_exact(a - b);
                        sum2 = sum2 + (d * d);
                    }
                }
                inv_sum2 = (sum2 == 0.0f) ? kLargeInv : (1.0f / sum2);
            }

            int32_t prev_p   = (int32_t)m_ld32(m, self_va + 0x08u);
            int32_t stab_now = (int32_t)m_ld32(m, self_va + 0x0cu);
            int32_t d_prev   = (int32_t)((uint32_t)lag - (uint32_t)prev_p);
            int32_t abs_diff = (d_prev < 0) ? (int32_t)(0u - (uint32_t)d_prev) : d_prev;
            float   weight   = (stab_now > 3) ? 10.0f : 1.0f;
            float   penalty  = ((float)abs_diff * kPenaltyK) * weight + 1.0f;
            float   score    = (inv_sum1 - inv_sum2) / penalty;

            if (score > max_score) {
                max_score = score;
            }

            cand_pos[cand_count]   = (int32_t)cur_u;
            cand_score[cand_count] = score;
            cand_count++;
            peak = 0;
        }

        prev_neg = neg_sample;
    }

    if (cand_count == 0) {
        m_st32(m, self_va + 0x08u, (uint32_t)min_period);
        m_st32(m, self_va + 0x0cu, 0u);
        c->x[0] = (uint64_t)(uint32_t)min_period;
        return;
    }

    float thresh = max_score * kThreshK;
    int32_t stab_final = (int32_t)m_ld32(m, self_va + 0x0cu);
    int32_t result = min_period;

    if (stab_final > 2) {
        for (int32_t i = cand_count - 1; i >= 0; i--) {
            if (cand_score[i] >= thresh) {
                result = (int32_t)((uint32_t)cand_pos[i] - start_u);
                break;
            }
        }
    } else {
        for (int32_t i = 0; i < cand_count; i++) {
            if (cand_score[i] >= thresh) {
                result = (int32_t)((uint32_t)cand_pos[i] - start_u);
                break;
            }
        }
    }

    uint32_t old_prev = m_ld32(m, self_va + 0x08u);
    uint32_t diff_u   = (uint32_t)result + 25u - old_prev;
    uint32_t new_stab = (diff_u > 50u) ? 0u : ((uint32_t)stab_final + 1u);
    m_st32(m, self_va + 0x08u, (uint32_t)result);
    m_st32(m, self_va + 0x0cu, new_stab);
    c->x[0] = (uint64_t)(uint32_t)result;
}

// ============================================================================
// 2. 0x020713c0: Doubutsugo TD-PSOLA Hann Overlap-Add Synthesis Loop
// ============================================================================
// Uses guest stack frame [sp + 0x48 .. sp + 0x10047] for the 32768-sample
// temporary Hann-windowed grain buffer, keeping the PPC host stack frame tiny (< 1 KiB).
//
// Inputs:
//   x0 = self   (TD-PSOLA state: +0x08 pitch detector, +0x18 phase_accum, +0x1c float[2048] Hann LUT)
//   x1 = out    (output summary struct written at epilogue: +0x08, +0x10, +0x20, +0x28)
//   x2 = params (synthesis params: +0x00 ch_count, +0x08 stride, +0x10 in_pos, +0x18 max_freq,
//                +0x1c min_freq, +0x20 pitch_scale, +0x24 tempo_scale, +0x28 gain,
//                +0x30 bwav_reader, +0x38 out_off, +0x40 out_buf_desc, +0x48 out_pos,
//                +0x50 max_out_frames, +0x58 zero_watermark)
ACNH_HOT void hle_game_020713c0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x100f0ull;
    c->sp             = sp;

    uint64_t self_ptr   = c->x[0];
    uint64_t out_ptr    = c->x[1];
    uint64_t params_ptr = c->x[2];
    uint32_t self_va    = (uint32_t)self_ptr;
    uint32_t out_va     = (uint32_t)out_ptr;
    uint32_t params_va  = (uint32_t)params_ptr;

    // Split destination buffer into primary (x25, w24) and overflow (x26, w27).
    uint32_t out_desc_va = (uint32_t)m_ld64(m, params_va + 0x40u);
    int32_t  out_off     = (int32_t)m_ld32(m, params_va + 0x38u);
    int32_t  total_len   = (int32_t)m_ld32(m, out_desc_va + 0x00u);

    uint32_t prim_len = 0u;
    uint64_t prim_ptr = 0ull;
    if (total_len > out_off) {
        int32_t req_len = (int32_t)m_ld32(m, params_va + 0x50u);
        int32_t end_req = (int32_t)((uint32_t)out_off + (uint32_t)req_len);
        int32_t avail   = (int32_t)((uint32_t)total_len - (uint32_t)out_off);
        int32_t take    = (end_req > total_len) ? avail : req_len;
        if ((uint32_t)total_len > (uint32_t)out_off) {
            uint64_t base = m_ld64(m, out_desc_va + 0x08u);
            uint64_t p    = base + ((uint64_t)(int64_t)out_off << 1);
            if (take > 0 && p != 0ull) {
                prim_len = (uint32_t)take;
                prim_ptr = p;
            }
        }
    }

    uint32_t ovf_start = prim_len + (uint32_t)out_off;
    uint64_t ovf_ptr   = 0ull;
    uint32_t ovf_len   = 0u;
    if (total_len > (int32_t)ovf_start && (uint32_t)total_len > ovf_start) {
        int32_t rem = (int32_t)((uint32_t)total_len - ovf_start);
        uint64_t base = m_ld64(m, out_desc_va + 0x08u);
        uint64_t p    = base + ((uint64_t)(int64_t)(int32_t)ovf_start << 1);
        if (rem > 0 && p != 0ull) {
            ovf_ptr = p;
            ovf_len = (uint32_t)rem;
        }
    }

    // Resolve input BWAV PCM buffer and query sample rate via 0x02bf8880.
    uint64_t bwav_reader = m_ld64(m, params_va + 0x30u);
    uint64_t bwav_hdr    = m_ld64(m, (uint32_t)bwav_reader);
    int32_t  raw_in_len  = (int32_t)m_ld32(m, (uint32_t)bwav_hdr + 0x18u);
    uint32_t pcm_off     = m_ld32(m, (uint32_t)bwav_hdr + 0x40u);
    uint64_t raw_in_pcm  = bwav_hdr + (uint64_t)pcm_off;
    int      in_valid    = (raw_in_len > 0 && raw_in_pcm != 0ull);
    uint64_t in_pcm_ptr  = in_valid ? raw_in_pcm : 0ull;
    uint32_t in_pcm_va   = (uint32_t)in_pcm_ptr;
    uint32_t in_len      = in_valid ? (uint32_t)raw_in_len : 0u;

    int32_t  out_pos        = (int32_t)m_ld32(m, params_va + 0x48u);
    int32_t  ch_count       = (int32_t)m_ld32(m, params_va + 0x00u);
    int64_t  zero_watermark = (int64_t)m_ld64(m, params_va + 0x58u);
    int32_t  in_pos         = (int32_t)m_ld32(m, params_va + 0x10u);

    c->x[0]  = bwav_reader;
    c->x[1]  = 0ull;
    c->x[2]  = 0ull;
    c->x[30] = 0x020714f4ull;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_02bf8880(c);
#else
    guest_call(c, 0x02bf8880ull);
#endif
    uint32_t sample_rate = (uint32_t)c->x[0];

    uint32_t init_min_freq  = m_ld32(m, params_va + 0x1cu);
    uint32_t min_rem_needed = arm64_udiv32(sample_rate, init_min_freq) << 1;
    uint32_t in_len_x2      = in_len << 1;

    const float k65536 = f32_from_u32(0x47800000u); // 65536.0f  (@ 0x039d60e8)
    const float k2048  = f32_from_u32(0x45000000u); // 2048.0f   (@ 0x039d5dfc)
    const float kS16Hi = f32_from_u32(0x46fffe00u); // 32767.0f  (@ 0x039d6358)
    const float kS16Lo = f32_from_u32(0xc7000000u); // -32768.0f (@ 0x039d62d0)

    float ch_count_f = (float)ch_count;
    float s12        = (float)(int32_t)in_len + k65536;

    int64_t  prim_len64 = (int64_t)(int32_t)prim_len;
    uint32_t prim_va    = (uint32_t)prim_ptr;
    uint32_t ovf_va     = (uint32_t)ovf_ptr;
    uint32_t hann_va    = self_va + 0x1cu;

    // Guest-stack scratch buffer for the current Hann-windowed grain (32768 x s16 = 64 KiB).
    // Lives on guest stack (sp + 0x48), keeping our PPC host stack frame tiny (< 1 KiB).
    // Note: sp + 0x48 is also the 24-byte arg struct for 0x0204f540, which is consumed before
    // the grain scratch is written in each outer iteration.
    uint32_t scratch_va = (uint32_t)(sp + 0x48ull);
    int16_t *scratch    = (int16_t *)(m + scratch_va);

    for (;;) {
        int32_t rem_in = (int32_t)(in_len - (uint32_t)in_pos);
        if (rem_in < (int32_t)min_rem_needed) {
            break;
        }

        // Prepare pitch detector descriptor at [sp + 0x48] and call 0x0204f540.
        uint32_t max_freq = m_ld32(m, params_va + 0x18u);
        uint32_t min_freq = m_ld32(m, params_va + 0x1cu);
        m_st64(m, scratch_va + 0x00u, in_pcm_ptr);
        m_st32(m, scratch_va + 0x08u, in_len_x2);
        m_st32(m, scratch_va + 0x0cu, (uint32_t)in_pos);
        m_st32(m, scratch_va + 0x10u, arm64_udiv32(sample_rate, max_freq));
        m_st32(m, scratch_va + 0x14u, arm64_udiv32(sample_rate, min_freq));

        c->x[0]  = self_ptr + 8ull;
        c->x[1]  = sp + 0x48ull;
        c->x[30] = 0x020715c4ull;
#ifndef GAME_HOT_HLE_STANDALONE
        hle_game_0204f540(c);
#else
        guest_call(c, 0x0204f540ull);
#endif
        uint32_t period = (uint32_t)c->x[0];

        // Compute grain length: ceil((float)(period << 1) / pitch_scale).
        float pitch_scale = m_ldf32(m, params_va + 0x20u);
        float raw_glen_f  = (float)(int32_t)(period << 1) / pitch_scale;
        int32_t trunc_gl  = arm64_fcvtzs_s32(raw_glen_f);
        int32_t ceil_inc  = (raw_glen_f >= 0.0f && raw_glen_f != (float)trunc_gl) ? 1 : 0;
        int32_t grain_len = (int32_t)((uint32_t)trunc_gl + (uint32_t)ceil_inc);
        float grain_len_f = (float)grain_len;

        // 1) Resample + Hann window grain into scratch[0..grain_len-1].
        if (grain_len >= 1) {
            float win_step   = k2048 / grain_len_f;
            float sample_pos = (float)in_pos;
            float win_pos    = 0.0f;
            float gain       = m_ldf32(m, params_va + 0x28u);
            int32_t g        = 0;

            // Fast path: hoist in-bounds PCM, Hann LUT, scratch slot, and fcvtzs checks
            // out of the inner grain loop (falls through to general loop at boundary/tail).
            if (__builtin_expect(grain_len <= 0x8000 && in_len >= 2u && in_len < 0x00800000u &&
                                 in_pos >= 0 && pitch_scale >= 0.0f && pitch_scale < 65536.0f, 1)) {
                const uint8_t *in_base   = m + in_pcm_va;
                const uint8_t *hann_base = m + hann_va;
                float in_len_m1_f        = (float)(int32_t)(in_len - 1u);

                for (; g < grain_len; g++) {
                    if (__builtin_expect(!(sample_pos < in_len_m1_f), 0)) {
                        break;
                    }
                    uint32_t win_u = (uint32_t)(int32_t)win_pos;
                    uint32_t src_u = (uint32_t)(int32_t)sample_pos;
                    uint32_t w_off = __builtin_expect(win_u < 0x800u, 1) ? (win_u << 2) : 0u;
                    float win_val  = le_ldf32(hann_base + w_off);

                    const uint8_t *sp_p = in_base + (src_u << 1);
                    int32_t sa = (int32_t)(int16_t)le_ld16(sp_p);
                    int32_t sb = (int32_t)(int16_t)le_ld16(sp_p + 2);
                    float frac     = sample_pos - u23_to_f32_exact(src_u);
                    float inv_frac = 1.0f - frac;
                    float interp   = (inv_frac * s17_to_f32_exact(sa)) + (frac * s17_to_f32_exact(sb));

                    float out_f = (win_val * interp) * gain;
                    int16_t out_s16;
                    if (__builtin_expect(__builtin_fabsf(out_f) < kS16Hi, 1)) {
                        out_s16 = (int16_t)(int32_t)out_f;
                    } else if (out_f >= kS16Hi) {
                        out_s16 = 32767;
                    } else if (out_f <= kS16Lo) {
                        out_s16 = -32768;
                    } else if (out_f == out_f) {
                        out_s16 = (int16_t)(int32_t)out_f;
                    } else {
                        out_s16 = 0;
                    }

                    sample_pos = pitch_scale + sample_pos;
                    win_pos    = win_step + win_pos;
                    scratch[g] = out_s16;
                }
            }

            // General / tail path: exact ARM64 semantics for boundary, negative, or oversized inputs.
            for (; g < grain_len; g++) {
                int32_t win_idx = arm64_fcvtzs_s32(win_pos);
                int32_t src_idx = arm64_fcvtzs_s32(sample_pos);
                if (src_idx >= (int32_t)in_len) {
                    grain_len   = g;
                    grain_len_f = (float)g;
                    break;
                }

                uint32_t w_off  = ((uint32_t)win_idx < 0x800u) ? ((uint32_t)win_idx << 2) : 0u;
                float win_val   = m_ldf32(m, hann_va + w_off);
                int32_t nxt_idx = (int32_t)((uint32_t)src_idx + 1u);
                float interp;
                if (nxt_idx < (int32_t)in_len) {
                    int16_t sa = safe_ld_s16(m, in_pcm_va, in_len, (uint32_t)src_idx);
                    int16_t sb = safe_ld_s16(m, in_pcm_va, in_len, (uint32_t)nxt_idx);
                    float frac     = sample_pos - (float)src_idx;
                    float inv_frac = 1.0f - frac;
                    interp = (inv_frac * (float)sa) + (frac * (float)sb);
                } else {
                    int16_t sa = safe_ld_s16(m, in_pcm_va, in_len, (uint32_t)src_idx);
                    interp = (float)sa;
                }

                float out_f = (win_val * interp) * gain;
                int16_t out_s16;
                if (__builtin_expect(__builtin_fabsf(out_f) < kS16Hi, 1)) {
                    out_s16 = (int16_t)(int32_t)out_f;
                } else if (out_f >= kS16Hi) {
                    out_s16 = 32767;
                } else if (out_f <= kS16Lo) {
                    out_s16 = -32768;
                } else if (out_f == out_f) {
                    out_s16 = (int16_t)(int32_t)out_f;
                } else {
                    out_s16 = 0;
                }

                sample_pos = pitch_scale + sample_pos;
                win_pos    = win_step + win_pos;
                uint32_t slot = ((uint32_t)g < 0x8000u) ? (uint32_t)g : 0u;
                scratch[slot] = out_s16;
            }
        }

        // 2) Update TD-PSOLA phase accumulator.
        uint32_t min_freq2   = m_ld32(m, params_va + 0x1cu);
        uint32_t max_per2    = arm64_udiv32(sample_rate, min_freq2);
        float tempo_scale    = m_ldf32(m, params_va + 0x24u);
        float period_f       = (float)(int32_t)period;
        float hop_f          = period_f / tempo_scale;
        int32_t tmp_i        = (int32_t)((uint32_t)arm64_fcvtzs_s32((float)max_per2 * 4.0f) + 1u);
        int32_t num_i        = arm64_fcvtzs_s32(s12 + (float)tmp_i);
        float ratio          = (float)num_i / grain_len_f;
        if (!(ratio < 1.0f)) {
            ratio = 1.0f; // fminnm(ratio, 1.0f)
        }
        float phase_inc_f    = ratio * period_f;
        int32_t phase_accum  = (int32_t)m_ld32(m, self_va + 0x18u);
        phase_accum          = arm64_fcvtzs_s32(phase_inc_f + (float)phase_accum);
        m_st32(m, self_va + 0x18u, (uint32_t)phase_accum);

        // 3) Overlap-add grain into output buffer (primary + optional overflow).
        if (hop_f <= (float)phase_accum) {
            float out_step_f = hop_f * ch_count_f;
            do {
                if (grain_len >= 1 && ch_count >= 1) {
                    int64_t total_writes = (int64_t)grain_len * (int64_t)ch_count;
                    if (grain_len <= 0x8000 && out_pos >= 0 &&
                        (int64_t)out_pos + total_writes <= prim_len64 &&
                        (ch_count == 1 || ch_count == 2)) {
                        // Fast path: all writes strictly in-bounds within primary buffer.
                        uint8_t *dst_base = m + prim_va;
                        int64_t idx = (int64_t)out_pos;
                        int64_t end_idx = idx + total_writes;

                        if (ch_count == 1) {
                            if (idx > zero_watermark) {
                                uint8_t *p = dst_base + ((uint32_t)idx << 1);
                                for (int32_t g = 0; g < grain_len; g++) {
                                    le_st16(p + ((uint32_t)g << 1), (uint16_t)scratch[g]);
                                }
                                zero_watermark = end_idx - 1;
                            } else {
                                int32_t ovl = (zero_watermark + 1 < end_idx)
                                              ? (int32_t)(zero_watermark + 1 - idx)
                                              : grain_len;
                                uint8_t *p = dst_base + ((uint32_t)idx << 1);
                                for (int32_t g = 0; g < ovl; g++) {
                                    uint8_t *q = p + ((uint32_t)g << 1);
                                    le_st16(q, (uint16_t)(le_ld16(q) + (uint16_t)scratch[g]));
                                }
                                for (int32_t g = ovl; g < grain_len; g++) {
                                    le_st16(p + ((uint32_t)g << 1), (uint16_t)scratch[g]);
                                }
                                if (end_idx - 1 > zero_watermark) {
                                    zero_watermark = end_idx - 1;
                                }
                            }
                        } else {
                            // ch_count == 2 (interleaved stereo L/R)
                            uint8_t *p = dst_base + ((uint32_t)idx << 1);
                            if (idx > zero_watermark) {
                                for (int32_t g = 0; g < grain_len; g++) {
                                    uint16_t s = (uint16_t)scratch[g];
                                    uint8_t *q = p + ((uint32_t)g << 2);
                                    le_st16(q, s);
                                    le_st16(q + 2, s);
                                }
                                zero_watermark = end_idx - 1;
                            } else if (zero_watermark >= end_idx - 1) {
                                for (int32_t g = 0; g < grain_len; g++) {
                                    uint16_t s = (uint16_t)scratch[g];
                                    uint8_t *q = p + ((uint32_t)g << 2);
                                    le_st16(q,     (uint16_t)(le_ld16(q) + s));
                                    le_st16(q + 2, (uint16_t)(le_ld16(q + 2) + s));
                                }
                            } else {
                                int64_t rem_ovl = zero_watermark + 1 - idx;
                                int32_t full_ovl = (int32_t)(rem_ovl >> 1);
                                for (int32_t g = 0; g < full_ovl; g++) {
                                    uint16_t s = (uint16_t)scratch[g];
                                    uint8_t *q = p + ((uint32_t)g << 2);
                                    le_st16(q,     (uint16_t)(le_ld16(q) + s));
                                    le_st16(q + 2, (uint16_t)(le_ld16(q + 2) + s));
                                }
                                int32_t g_fresh = full_ovl;
                                if ((rem_ovl & 1) != 0) {
                                    uint16_t s = (uint16_t)scratch[full_ovl];
                                    uint8_t *q = p + ((uint32_t)full_ovl << 2);
                                    le_st16(q, (uint16_t)(le_ld16(q) + s));
                                    le_st16(q + 2, s);
                                    g_fresh = full_ovl + 1;
                                }
                                for (int32_t g = g_fresh; g < grain_len; g++) {
                                    uint16_t s = (uint16_t)scratch[g];
                                    uint8_t *q = p + ((uint32_t)g << 2);
                                    le_st16(q, s);
                                    le_st16(q + 2, s);
                                }
                                zero_watermark = end_idx - 1;
                            }
                        }
                    } else {
                        // General path: exact ARM64 primary + overflow + clamping semantics.
                        int32_t dst_w = out_pos;
                        for (int32_t g = 0; g < grain_len; g++) {
                            uint32_t slot = ((uint32_t)g < 0x8000u) ? (uint32_t)g : 0u;
                            uint16_t smp  = (uint16_t)scratch[slot];
                            int64_t  idx  = (int64_t)dst_w;

                            if (ovf_ptr != 0ull) {
                                for (int32_t ch = 0; ch < ch_count; ch++) {
                                    uint32_t ea;
                                    if (idx < prim_len64) {
                                        ea = ((uint32_t)idx < prim_len)
                                             ? (prim_va + ((uint32_t)idx << 1))
                                             : prim_va;
                                    } else {
                                        uint32_t rel = (uint32_t)idx - prim_len;
                                        ea = (rel < ovf_len)
                                             ? (ovf_va + (rel << 1))
                                             : ovf_va;
                                    }
                                    if (zero_watermark < idx) {
                                        m_st16(m, ea, smp);
                                        zero_watermark = idx;
                                    } else {
                                        uint16_t cur = m_ld16(m, ea);
                                        m_st16(m, ea, (uint16_t)(cur + smp));
                                    }
                                    idx++;
                                }
                            } else {
                                for (int32_t ch = 0; ch < ch_count; ch++) {
                                    if (zero_watermark < idx) {
                                        zero_watermark = idx;
                                        if (idx < prim_len64) {
                                            uint32_t ea = ((uint32_t)idx < prim_len)
                                                          ? (prim_va + ((uint32_t)idx << 1))
                                                          : prim_va;
                                            m_st16(m, ea, smp);
                                        }
                                    } else if (idx < prim_len64) {
                                        uint32_t ea = ((uint32_t)idx < prim_len)
                                                      ? (prim_va + ((uint32_t)idx << 1))
                                                      : prim_va;
                                        uint16_t cur = m_ld16(m, ea);
                                        m_st16(m, ea, (uint16_t)(cur + smp));
                                    }
                                    idx++;
                                }
                            }
                            dst_w = (int32_t)idx;
                        }
                    }
                    phase_accum = (int32_t)m_ld32(m, self_va + 0x18u);
                } else if (grain_len >= 1) {
                    // ch_count < 1: loop body skipped, reloads phase_accum at 0x020718d4.
                    phase_accum = (int32_t)m_ld32(m, self_va + 0x18u);
                }

                float rem_phase = (float)phase_accum - hop_f;
                int32_t trunc_p = arm64_fcvtzs_s32(rem_phase);
                int32_t ceil_p  = (rem_phase >= 0.0f && rem_phase != (float)trunc_p) ? 1 : 0;
                phase_accum     = (int32_t)((uint32_t)trunc_p + (uint32_t)ceil_p);
                m_st32(m, self_va + 0x18u, (uint32_t)phase_accum);

                out_pos = arm64_fcvtzs_s32(out_step_f + (float)out_pos);
            } while (hop_f <= (float)phase_accum);
        }

        in_pos = (int32_t)(period + (uint32_t)in_pos);
        if (out_pos >= (int32_t)prim_len) {
            break;
        }
    }

    // Epilogue: write output summary struct [out_ptr + 0x08 / 0x10 / 0x20 / 0x28].
    m_st64(m, out_va + 0x08u, (uint64_t)(int64_t)in_pos);

    uint64_t stride_mul = m_ld64(m, params_va + 0x08u);
    uint64_t out_bytes;
    uint64_t ovf_out_pos;
    if (out_pos < (int32_t)prim_len) {
        out_bytes   = stride_mul * (uint64_t)(int64_t)out_pos;
        ovf_out_pos = 0ull;
    } else {
        int32_t diff_out = (int32_t)((uint32_t)out_pos - prim_len);
        out_bytes   = stride_mul * (uint64_t)prim_len64;
        ovf_out_pos = (uint64_t)(int64_t)diff_out;
    }

    int64_t wm_diff = (int64_t)((uint64_t)zero_watermark - (uint64_t)prim_len64);
    int64_t wm_t    = (wm_diff >= 0) ? wm_diff : -1;
    int64_t out_wm  = (zero_watermark < prim_len64) ? -1 : wm_t;

    m_st64(m, out_va + 0x10u, out_bytes);
    m_st64(m, out_va + 0x20u, ovf_out_pos);
    m_st64(m, out_va + 0x28u, (uint64_t)out_wm);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 3. 0x02011170: Doubutsugo Decay/Release Envelope Modulator Step (76 insns)
// ============================================================================
// Verified 0-ULP bit-exact from ACNH v1.0.0 main disassembly (0x02011170..0x0201129c).
// Pure replacement HLE; invokes 0x0204fb50 (Gaussian RNG) only on trigger (arg[1] != 0).
ACNH_HOT void hle_game_02011170(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t self_ptr = c->x[0];
    uint32_t self_va  = (uint32_t)self_ptr;
    uint32_t arg_va   = (uint32_t)c->x[1];

    if (m_ld8(m, arg_va) == 0u) {
        int32_t cnt = (int32_t)m_ld32(m, self_va + 0x38u);
        m_st32(m, self_va + 0x38u, (uint32_t)cnt + 1u);
        if (cnt >= 2) {
            m_st32(m, self_va + 0x0cu, 0u);
            m_st32(m, self_va + 0x14u, 0u);
            m_st32(m, self_va + 0x38u, 3u);
            m_st32(m, self_va + 0x24u, 0u);
            m_st32(m, self_va + 0x2cu, 0u);
        }
        return;
    }

    uint32_t s9_bits = m_ld32(m, self_va + 0x34u);
    uint32_t s1_bits = m_ld32(m, self_va + 0x1cu);
    uint32_t s0_bits = m_ld32(m, self_va + 0x20u);
    uint32_t s8_bits = m_ld32(m, self_va + 0x08u);
    m_st32(m, self_va + 0x38u, 0u);
    int32_t w21 = (int32_t)m_ld32(m, self_va + 0x10u);
    int32_t w20 = (int32_t)m_ld32(m, self_va + 0x28u);

    int32_t w8;
    if (m_ld8(m, arg_va + 1u) != 0u) {
        uint64_t saved_lr = c->x[30];
        v_set_u32(c, 0u, s1_bits);
        c->x[0]  = self_ptr + 0x4cull;
        c->x[30] = 0x020111bcull;
        guest_call(c, 0x0204fb50ull);
        s8_bits = v_get_u32(c, 0u);

        v_set_u32(c, 0u, s9_bits);
        c->x[0]  = self_ptr + 0x3cull;
        c->x[30] = 0x020111ccull;
        guest_call(c, 0x0204fb50ull);
        s0_bits = v_get_u32(c, 0u);
        c->x[30] = saved_lr;

        w8 = w21;
        m_st32(m, self_va + 0x0cu, s8_bits);
        m_st32(m, self_va + 0x24u, s0_bits);
        m_st32(m, self_va + 0x14u, (uint32_t)w21);
        m_st32(m, self_va + 0x2cu, (uint32_t)w20);
    } else {
        w8 = (int32_t)m_ld32(m, self_va + 0x14u);
    }

    if (w8 > 1) {
        float s8 = f32_from_u32(s8_bits);
        float r1 = (s8 / (float)w21) * (float)w8;
        m_stf32(m, self_va + 0x0cu, r1);
        m_st32(m, self_va + 0x14u, (uint32_t)(w8 - 1));
    } else if (w8 == 1) {
        m_st32(m, self_va + 0x14u, 0u);
        m_st32(m, self_va + 0x0cu, 0u);
    } else if (w8 == 0) {
        m_st32(m, self_va + 0x0cu, 0u);
    }

    int32_t w8_2 = (int32_t)m_ld32(m, self_va + 0x2cu);
    if (w8_2 > 1) {
        float s0 = f32_from_u32(s0_bits);
        float r2 = (s0 / (float)w20) * (float)w8_2;
        m_stf32(m, self_va + 0x24u, r2);
        m_st32(m, self_va + 0x2cu, (uint32_t)(w8_2 - 1));
    } else if (w8_2 == 1) {
        m_st32(m, self_va + 0x2cu, 0u);
        m_st32(m, self_va + 0x24u, 0u);
    } else if (w8_2 == 0) {
        m_st32(m, self_va + 0x24u, 0u);
    }
}

// ============================================================================
// 4. 0x020112d0: Doubutsugo Decay/Release Envelope Getter (2 insns leaf)
// ============================================================================
ACNH_HOT void hle_game_020112d0(Cpu *c) {
    uint32_t raw = m_ld32(c->mem, (uint32_t)c->x[0] + 0x0cu);
    v_set_u32(c, 0u, raw);
}

// ============================================================================
// 5. 0x02013290: Doubutsugo Pitch/Glissando Linear Ramp Step (64 insns)
// ============================================================================
// Verified 0-ULP bit-exact from ACNH v1.0.0 main disassembly (0x02013290..0x0201338c).
// Pure replacement HLE; invokes 0x0204fb50 (Gaussian RNG) only on idle reset (arg[0]==0 && cnt>=2).
ACNH_HOT void hle_game_02013290(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t self_ptr = c->x[0];
    uint32_t self_va  = (uint32_t)self_ptr;
    uint32_t arg_va   = (uint32_t)c->x[1];

    if (m_ld8(m, arg_va) == 0u) {
        int32_t cnt = (int32_t)m_ld32(m, self_va + 0x34u);
        m_st32(m, self_va + 0x34u, (uint32_t)cnt + 1u);
        if (cnt >= 2) {
            uint32_t s8_bits = m_ld32(m, self_va + 0x30u);
            uint32_t w20     = m_ld32(m, self_va + 0x20u);
            uint32_t w21     = m_ld32(m, self_va + 0x2cu);
            m_st32(m, self_va + 0x34u, 3u);

            uint64_t saved_lr = c->x[30];
            v_set_u32(c, 0u, s8_bits);
            c->x[0]  = self_ptr + 0x38ull;
            c->x[30] = 0x02013358ull;
            guest_call(c, 0x0204fb50ull);
            uint32_t ret_bits = v_get_u32(c, 0u);
            c->x[30] = saved_lr;

            uint8_t flags = (uint8_t)(m_ld8(m, self_va + 0x08u) & 0xfeu);
            m_st32(m, self_va + 0x0cu, 0u);
            m_st32(m, self_va + 0x18u, 0u);
            m_st32(m, self_va + 0x1cu, ret_bits);
            m_st32(m, self_va + 0x24u, 0u);
            m_st32(m, self_va + 0x28u, w20);
            m_st32(m, self_va + 0x2cu, w21);
            m_st32(m, self_va + 0x30u, s8_bits);
            m_st8(m, self_va + 0x08u, flags);
        }
        return;
    }

    float s0_14 = m_ldf32(m, self_va + 0x14u);
    m_st32(m, self_va + 0x34u, 0u);

    if (m_ld8(m, arg_va + 1u) != 0u) {
        uint8_t flags = m_ld8(m, self_va + 0x08u);
        if ((flags & 1u) == 0u) {
            uint32_t s1_bits = m_ld32(m, self_va + 0x18u);
            float    s1_18   = f32_from_u32(s1_bits);
            float    target  = s0_14 + s1_18;
            uint32_t dur     = m_ld32(m, arg_va + 4u);
            m_st32(m, self_va + 0x0cu, s1_bits);
            m_stf32(m, self_va + 0x1cu, target);
            m_st8(m, self_va + 0x08u, (uint8_t)(flags | 1u));
            m_st32(m, self_va + 0x24u, 0u);
            m_st32(m, self_va + 0x28u, dur);
        }
    }

    int32_t  step     = (int32_t)m_ld32(m, self_va + 0x24u);
    int32_t  dur      = (int32_t)m_ld32(m, self_va + 0x28u);
    uint32_t end_bits = m_ld32(m, self_va + 0x1cu);
    m_st32(m, self_va + 0x24u, (uint32_t)step + 1u);

    if (step < dur) {
        float start = m_ldf32(m, self_va + 0x0cu);
        float end   = f32_from_u32(end_bits);
        float frac  = ((end - start) / (float)dur) * (float)step;
        float out   = start + frac;
        m_stf32(m, self_va + 0x18u, out);
    } else {
        m_st32(m, self_va + 0x18u, end_bits);
    }
}

// ============================================================================
// 6. 0x02013410: Doubutsugo Pitch/Glissando Linear Ramp Getter (2 insns leaf)
// ============================================================================
ACNH_HOT void hle_game_02013410(Cpu *c) {
    uint32_t raw = m_ld32(c->mem, (uint32_t)c->x[0] + 0x18u);
    v_set_u32(c, 0u, raw);
}

// ============================================================================
// 7. 0x0202f9a0: Doubutsugo 1-Pole IIR Low-Pass Filter (31 insns leaf)
// ============================================================================
// Verified 0-ULP bit-exact from ACNH v1.0.0 main disassembly (0x0202f9a0..0x0202fa18).
// Eliminates ~16,000 calls/frame to cold simd_ops.c sshll on Core 2!
// Strictly non-FMA (FP_CONTRACT OFF): st = (a * (float)smp) + (b * st).
//
// Inputs:
//   x0 = self   ([+0x08] f32 a, [+0x0c] f32 b, [+0x10] f32 state)
//   x1 = params ([+0x00] s32 ch_count, [+0x08] u32 start_idx, [+0x10] desc*)
//   desc:       ([+0x00] u32 len, [+0x08] s16 *buf)
ACNH_HOT void hle_game_0202f9a0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t self_va  = (uint32_t)c->x[0];
    uint32_t param_va = (uint32_t)c->x[1];

    uint32_t desc_va = (uint32_t)m_ld64(m, param_va + 0x10u);
    uint32_t idx     = m_ld32(m, param_va + 0x08u);
    uint32_t len     = m_ld32(m, desc_va + 0x00u);
    if (len <= idx) {
        return;
    }

    uint32_t buf_va   = (uint32_t)m_ld64(m, desc_va + 0x08u);
    int32_t  ch_count = (int32_t)m_ld32(m, param_va + 0x00u);

    // Fast path: non-aliasing in-bounds stereo/mono PCM buffer with exact frame divisibility.
    uint32_t rem = len - idx;
    if (__builtin_expect((ch_count == 1 || ch_count == 2) &&
                         (int32_t)idx >= 0 && (int32_t)len >= 0 &&
                         (ch_count == 1 || (rem & 1u) == 0u), 1)) {
        uint32_t start_byte = buf_va + (idx << 1);
        uint32_t end_byte   = buf_va + (len << 1);
        int no_alias = (end_byte >= start_byte) &&
                       (end_byte <= self_va + 0x08u || start_byte >= self_va + 0x14u) &&
                       (end_byte <= param_va || start_byte >= param_va + 0x04u);
        if (__builtin_expect(no_alias, 1)) {
            float a  = m_ldf32(m, self_va + 0x08u);
            float b  = m_ldf32(m, self_va + 0x0cu);
            float st = m_ldf32(m, self_va + 0x10u);
            uint8_t *p = m + start_byte;

            if (ch_count == 1) {
                for (uint32_t i = 0u; i < rem; i++, p += 2) {
                    int32_t smp = (int32_t)(int16_t)le_ld16(p);
                    float t0 = a * s17_to_f32_exact(smp);
                    float t1 = b * st;
                    st = t0 + t1;
                    uint16_t out = (uint16_t)(uint32_t)arm64_fcvtzs_s32(st);
                    le_st16(p, out);
                }
            } else {
                uint32_t n_frames = rem >> 1;
                for (uint32_t i = 0u; i < n_frames; i++, p += 4) {
                    int32_t smp = (int32_t)(int16_t)le_ld16(p);
                    float t0 = a * s17_to_f32_exact(smp);
                    float t1 = b * st;
                    st = t0 + t1;
                    uint16_t out = (uint16_t)(uint32_t)arm64_fcvtzs_s32(st);
                    le_st16(p, out);
                    le_st16(p + 2, out);
                }
            }
            m_stf32(m, self_va + 0x10u, st);
            return;
        }
    }

    // General / aliasing / arbitrary channel-count path: exact ARM64 semantics.
    uint64_t buf_ptr = m_ld64(m, desc_va + 0x08u);
    do {
        int64_t  idx64 = (int64_t)(int32_t)idx;
        uint32_t ea    = (uint32_t)(buf_ptr + (uint64_t)(idx64 << 1));
        int32_t  smp   = (int32_t)(int16_t)m_ld16(m, ea);
        float a  = m_ldf32(m, self_va + 0x08u);
        float b  = m_ldf32(m, self_va + 0x0cu);
        float st = m_ldf32(m, self_va + 0x10u);
        float t0 = a * (float)smp;
        float t1 = b * st;
        float y  = t0 + t1;
        m_stf32(m, self_va + 0x10u, y);

        int32_t ch_cnt = (int32_t)m_ld32(m, param_va + 0x00u);
        if (ch_cnt >= 1) {
            uint16_t out = (uint16_t)(uint32_t)arm64_fcvtzs_s32(y);
            uint64_t ch  = 0ull;
            for (;;) {
                uint32_t dst_ea = (uint32_t)(buf_ptr + (uint64_t)(idx64 << 1) + (ch << 1));
                m_st16(m, dst_ea, out);
                int32_t lim = (int32_t)m_ld32(m, param_va + 0x00u);
                ch++;
                if ((int32_t)(uint32_t)ch >= lim) {
                    break;
                }
            }
            idx = idx + (uint32_t)ch;
        }
    } while (idx != len);
}

// ============================================================================
// 8. 0x0202f8c0: Doubutsugo 1-Pole IIR Filter Coefficient Init (54 insns)
// ============================================================================
// Verified 0-ULP bit-exact from ACNH v1.0.0 main disassembly (0x0202f8c0..0x0202f994).
//
// Inputs:
//   x0 = self   (writes [+0x08] f32 a, [+0x0c] f32 b)
//   x1 = params ([+0x00] u32 mode {0, 1}, [+0x04] f32 cutoff_hz, [+0x08] f32 sample_rate)
// Output:
//   x0 = 1
ACNH_HOT void hle_game_0202f8c0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t self_va  = (uint32_t)c->x[0];
    uint32_t param_va = (uint32_t)c->x[1];
    uint32_t mode     = m_ld32(m, param_va + 0x00u);

    const float kTwoPi = f32_from_u32(0x40c90fdbu); // 6.2831854820251465f (@ 0x039d5db8)

    if (mode == 0u) {
        float cutoff = m_ldf32(m, param_va + 0x04u);
        float sr     = m_ldf32(m, param_va + 0x08u);
        float w      = (cutoff * kTwoPi) / sr;
        float cw     = t31_cosf(c, w, 0x0202f8fcull);
        float s8     = cw + 2.0f;
        float s1     = (s8 * s8) + (-1.0f);
        float r      = t31_sqrtf_exact(c, s1, 0x0202f924ull);
        float s0     = s8 - r;
        float a      = s0 + (-1.0f);
        float b      = -s0;
        m_stf32(m, self_va + 0x08u, a);
        m_stf32(m, self_va + 0x0cu, b);
    } else if (mode == 1u) {
        float cutoff = m_ldf32(m, param_va + 0x04u);
        float sr     = m_ldf32(m, param_va + 0x08u);
        float w      = (cutoff * kTwoPi) / sr;
        float cw     = t31_cosf(c, w, 0x0202f94cull);
        float s8     = 2.0f - cw;
        float s1     = (s8 * s8) + (-1.0f);
        float r      = t31_sqrtf_exact(c, s1, 0x0202f974ull);
        float s0     = s8 - r;
        float a      = 1.0f - s0;
        float b      = s0;
        m_stf32(m, self_va + 0x08u, a);
        m_stf32(m, self_va + 0x0cu, b);
    }

    c->x[0] = 1ull;
}

// ============================================================================
// 9. 0x02bf8880: BWAV Sample Rate Getter (101 insns)
// ============================================================================
// Verified bit-exact from ACNH v1.0.0 main disassembly (0x02bf8880..0x02bf8a10).
// Eliminates 6x/syllable cold guest_call(0x02bf8880) in 0x020713c0 & 0x0201ef00!
//
// Inputs:
//   x0 = bwav_reader ([+0x00] bwav_hdr*, [+0x08] meta* with u8 track_count at +0x30)
//   w1 = track_idx
//   w2 = ch_idx
// Output:
//   x0 = sample_rate (uint32_t, or 0 on invalid header/index)
ACNH_HOT void hle_game_02bf8880(Cpu *c) {
    uint8_t *m         = c->mem;
    uint64_t self_ptr  = c->x[0];
    uint32_t self_va   = (uint32_t)self_ptr;
    uint32_t track_idx = (uint32_t)c->x[1];
    uint32_t ch_idx    = (uint32_t)c->x[2];

    uint64_t meta_ptr = m_ld64(m, self_va + 0x08u);
    if (meta_ptr == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t track_cnt = (uint32_t)m_ld8(m, (uint32_t)meta_ptr + 0x30u);
    if (track_cnt <= track_idx) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t ch_base = 0u;
    if ((int32_t)track_idx >= 1) {
        uint64_t saved_sp = c->sp;
        uint64_t sp       = saved_sp - 0x20ull;
        uint32_t sp_va    = (uint32_t)sp;
        c->sp             = sp;

        for (uint32_t t = 0u; t != track_idx; t++) {
            m_st64(m, sp_va + 0x06u, 0ull);
            m_st64(m, sp_va + 0x00u, 0ull);
            c->x[0] = self_ptr + 8ull;
            c->x[1] = sp;
            c->x[2] = (uint64_t)t;
            t31_call(c, 0x02bf9680ull, 0x02bf88e4ull);
            uint32_t ch_n = ((c->x[0] & 1ull) != 0ull) ? m_ld32(m, sp_va + 0x00u) : 0u;
            ch_base += ch_n;
        }
        c->sp = saved_sp;
    }

    uint64_t hdr_ptr = m_ld64(m, self_va + 0x00u);
    if (hdr_ptr == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t hdr_va = (uint32_t)hdr_ptr;
    if (m_ld32(m, hdr_va + 0x00u) != 0x56415742u) { // "BWAV"
        c->x[0] = 0ull;
        return;
    }

    uint32_t bom    = (uint32_t)m_ld16(m, hdr_va + 0x04u);
    uint32_t endian = (bom == 0xfffeu) ? 0u : 1u;
    uint32_t exp_va = (uint32_t)m_ld64(m, 0x04314598u);
    if (endian != m_ld32(m, exp_va)) {
        c->x[0] = 0ull;
        return;
    }
    if (m_ld16(m, hdr_va + 0x06u) != 1u) {
        c->x[0] = 0ull;
        return;
    }

    int32_t ch_abs = (int32_t)(ch_base + ch_idx);
    if (ch_abs < 0) {
        c->x[0] = 0ull;
        return;
    }
    int32_t total_ch = (int32_t)(uint32_t)m_ld16(m, hdr_va + 0x0eu);
    if (ch_abs >= total_ch) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t p_va = hdr_va + 0x10u;
    for (int32_t k = 0; k < ch_abs; k++) {
        uint32_t extra = (uint32_t)m_ld16(m, p_va + 0x38u);
        p_va += extra * 12u + 0x40u;
    }
    c->x[0] = (uint64_t)m_ld32(m, p_va + 0x04u);
}

// ============================================================================
// 10. 0x0201f4c0: Doubutsugo Chunk Modulator Step + exp2f Pitch/Gain Calc
// ============================================================================
// Verified 0-ULP bit-exact from ACNH v1.0.0 main disassembly (0x0201f4c0..0x0201f608).
// Direct-calls hle_game_02011170 / hle_game_02013290 and inlines leaf getters on Wii U.
ACNH_HOT void hle_game_0201f4c0(Cpu *c) {
    uint8_t *m         = c->mem;
    uint64_t saved_sp  = c->sp;
    uint64_t sp        = saved_sp - 0x80ull;
    uint32_t sp_va     = (uint32_t)sp;
    c->sp              = sp;

    uint32_t self_va   = (uint32_t)c->x[0];
    uint64_t decay_ptr = c->x[1];
    uint64_t ramp_ptr  = c->x[2];
    uint32_t state_va  = (uint32_t)c->x[3];
    uint32_t cnt_va    = (uint32_t)c->x[4];
    float    s9        = v_get_f32(c, 0u);
    float    s8        = v_get_f32(c, 1u);

    int32_t cnt = (int32_t)(int8_t)m_ld8(m, cnt_va);
    if (cnt >= 1) {
        cnt = cnt - 1;
        m_st8(m, cnt_va, (uint8_t)cnt);
    }
    uint8_t trig_decay = ((cnt & 0xff) == 0) ? 1u : 0u;

    // Step 1: decay/release envelope modulator (0x02011170)
    m_st8(m,  sp_va + 0x08u, 1u);
    m_st8(m,  sp_va + 0x09u, trig_decay);
    m_st8(m,  sp_va + 0x0au, 0u);
    m_st64(m, sp_va + 0x0cu, 0xffffffffffffffffull);
    c->x[0] = decay_ptr;
    c->x[1] = sp + 0x08ull;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_02011170(c);
#else
    t31_call(c, 0x02011170ull, 0x0201f538ull);
#endif

    // Step 2: pitch/glissando linear ramp modulator (0x02013290)
    uint8_t st_flag = m_ld8(m, state_va + 0x00u);
    uint32_t st_dur = m_ld32(m, state_va + 0x04u);
    m_st8(m,  sp_va + 0x08u, 1u);
    m_st8(m,  sp_va + 0x09u, (st_flag == 1u) ? 1u : 0u);
    m_st32(m, sp_va + 0x0cu, st_dur);
    m_st8(m,  sp_va + 0x10u, 0u);
    m_st64(m, sp_va + 0x14u, 0xffffffffffffffffull);
    m_st8(m,  state_va + 0x00u, 0u);
    c->x[0] = ramp_ptr;
    c->x[1] = sp + 0x08ull;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_02013290(c);
#else
    t31_call(c, 0x02013290ull, 0x0201f56cull);
#endif

    // Step 3: pitch tempo_scale ([self + 0x2070])
    float e0  = t31_exp2f(c, s9, 0x0201f574ull);
    float s10 = e0 + (-1.0f);

#ifndef GAME_HOT_HLE_STANDALONE
    float d_pitch = m_ldf32(m, (uint32_t)decay_ptr + 0x0cu);
    float r_pitch = m_ldf32(m, (uint32_t)ramp_ptr + 0x18u);
#else
    c->x[0] = decay_ptr;
    t31_call(c, 0x020112d0ull, 0x0201f584ull);
    float d_pitch = v_get_f32(c, 0u);
    c->x[0] = ramp_ptr;
    t31_call(c, 0x02013410ull, 0x0201f590ull);
    float r_pitch = v_get_f32(c, 0u);
#endif

    float e1        = t31_exp2f(c, d_pitch + r_pitch, 0x0201f598ull);
    float pitch_out = ((s10 + e1) + (-1.0f)) + 1.0f;
    m_stf32(m, self_va + 0x2070u, pitch_out);

    // Step 4: gain ([self + 0x2074]), clamped to [0.0f, 1.0f] (preserving NaN / -0.0f)
#ifndef GAME_HOT_HLE_STANDALONE
    float d_gain = m_ldf32(m, (uint32_t)decay_ptr + 0x24u);
    float r_gain = 0.0f;
#else
    c->x[0] = decay_ptr;
    t31_call(c, 0x020112c0ull, 0x0201f5b4ull);
    float d_gain = v_get_f32(c, 0u);
    c->x[0] = ramp_ptr;
    t31_call(c, 0x02013400ull, 0x0201f5c0ull);
    float r_gain = v_get_f32(c, 0u);
#endif

    float e2 = t31_exp2f(c, d_gain + r_gain, 0x0201f5c8ull);
    float g  = (e2 + s8) + (-1.0f);
    float gain_out;
    if (g > 1.0f) {
        gain_out = 1.0f;
    } else if (g < 0.0f) {
        gain_out = 0.0f;
    } else {
        gain_out = g;
    }
    m_stf32(m, self_va + 0x2074u, gain_out);

    c->sp = saved_sp;
}

// ============================================================================
// 11. 0x0201f350: Doubutsugo Chunk TD-PSOLA Driver (88 insns)
// ============================================================================
// Verified bit-exact from ACNH v1.0.0 main disassembly (0x0201f350..0x0201f4b0).
// Direct-calls hle_game_020713c0 on Wii U.
ACNH_HOT void hle_game_0201f350(Cpu *c) {
    uint8_t *m           = c->mem;
    uint64_t saved_sp    = c->sp;
    uint64_t sp          = saved_sp - 0xf0ull;
    uint32_t sp_va       = (uint32_t)sp;
    c->sp                = sp;

    uint64_t self_ptr    = c->x[0];
    uint32_t self_va     = (uint32_t)self_ptr;
    uint64_t arg1_u32    = (uint64_t)(uint32_t)c->x[1];
    uint64_t arg2_u32    = (uint64_t)(uint32_t)c->x[2];
    int32_t  chunk_len   = (int32_t)(uint32_t)c->x[3];
    uint64_t desc_ptr    = c->x[4] + 0x38ull;
    uint32_t desc_va     = (uint32_t)desc_ptr;
    uint32_t out_off_va  = (uint32_t)c->x[5];
    uint32_t tot_byte_va = (uint32_t)c->x[6];

    // Zero 48-byte TD-PSOLA output summary struct at [sp + 0x00 .. sp + 0x2f].
    memset(m + sp_va, 0, 0x30u);

    int32_t out_off = (int32_t)m_ld32(m, out_off_va);
    int32_t buf_len = (int32_t)m_ld32(m, desc_va);

    uint64_t new_in_pos  = 0ull;
    uint64_t add_bytes   = 0ull;
    uint64_t new_out_pos = 0ull;
    uint64_t new_wm      = 0ull;

    if (out_off < buf_len) {
        uint64_t prev_in_pos  = m_ld64(m, self_va + 0x2078u);
        uint64_t prev_out_pos = m_ld64(m, self_va + 0x2080u);
        uint64_t prev_wm      = m_ld64(m, self_va + 0x2088u);

        m_st32(m, sp_va + 0x50u, m_ld32(m, self_va + 0x08u));
        m_st64(m, sp_va + 0x58u, m_ld64(m, self_va + 0x10u));
        m_st64(m, sp_va + 0x60u, prev_in_pos);
        m_st64(m, sp_va + 0x80u, self_ptr + 0x2040ull);
        m_st32(m, sp_va + 0x88u, (uint32_t)out_off);
        m_st64(m, sp_va + 0x90u, desc_ptr);
        m_st64(m, sp_va + 0x98u, prev_out_pos);
        m_st64(m, sp_va + 0xa0u, (uint64_t)(int64_t)chunk_len);
        m_st64(m, sp_va + 0xa8u, prev_wm);

        // Query pitch_scale via 0x0201c9d0
        m_st32(m, sp_va + 0x30u, 0xffffffffu);
        m_st64(m, sp_va + 0x34u, 0ull);
        c->x[0] = m_ld64(m, self_va + 0x2090u);
        c->x[1] = sp + 0x30ull;
        c->x[2] = arg1_u32;
        c->x[3] = arg2_u32;
        t31_call(c, 0x0201c9d0ull, 0x0201f3f4ull);
        m_st32(m, sp_va + 0x70u, m_ld32(m, sp_va + 0x38u));
        m_st32(m, sp_va + 0x38u, 0u);

        // Query [min_freq, max_freq] via 0x0201ca10 (stored swapped at [sp+0x68/0x6c])
        m_st64(m, sp_va + 0x30u, 0xffffffffffffffffull);
        m_st64(m, sp_va + 0x40u, m_ld64(m, 0x042d0668u) + 0x10ull);
        m_st64(m, sp_va + 0x48u, m_ld64(m, 0x042d0660u));
        c->x[0] = m_ld64(m, self_va + 0x2090u);
        c->x[1] = sp + 0x30ull;
        c->x[2] = arg1_u32;
        c->x[3] = arg2_u32;
        t31_call(c, 0x0201ca10ull, 0x0201f434ull);
        uint32_t min_f = m_ld32(m, sp_va + 0x30u);
        uint32_t max_f = m_ld32(m, sp_va + 0x34u);
        m_st32(m, sp_va + 0x68u, max_f);
        m_st32(m, sp_va + 0x6cu, min_f);

        m_st32(m, sp_va + 0x74u, m_ld32(m, self_va + 0x2070u));
        m_st32(m, sp_va + 0x78u, m_ld32(m, self_va + 0x2074u));

        // Run TD-PSOLA synthesis (0x020713c0)
        c->x[0] = self_ptr + 0x18ull;
        c->x[1] = sp;
        c->x[2] = sp + 0x50ull;
#ifndef GAME_HOT_HLE_STANDALONE
        hle_game_020713c0(c);
#else
        t31_call(c, 0x020713c0ull, 0x0201f45cull);
#endif
        out_off     = (int32_t)m_ld32(m, out_off_va);
        new_in_pos  = m_ld64(m, sp_va + 0x08u);
        add_bytes   = m_ld64(m, sp_va + 0x10u);
        new_out_pos = m_ld64(m, sp_va + 0x20u);
        new_wm      = m_ld64(m, sp_va + 0x28u);
    }

    m_st32(m, out_off_va, (uint32_t)out_off + (uint32_t)chunk_len);
    m_st64(m, tot_byte_va, m_ld64(m, tot_byte_va) + add_bytes);
    m_st64(m, self_va + 0x2078u, new_in_pos);
    m_st64(m, self_va + 0x2080u, new_out_pos);
    m_st64(m, self_va + 0x2088u, new_wm);

    c->sp = saved_sp;
}

// ============================================================================
// 12. 0x0201ef00: Doubutsugo Syllable Synthesizer Orchestrator (~270 insns)
// ============================================================================
// Verified bit-exact from ACNH v1.0.0 main disassembly (0x0201ef00..0x0201f340).
// Direct-calls hle_game_0201f4c0, hle_game_0201f350, hle_game_02bf8880,
// hle_game_0202f8c0, and hle_game_0202f9a0 on Wii U!
ACNH_HOT void hle_game_0201ef00(Cpu *c) {
    uint8_t *m         = c->mem;
    uint64_t saved_sp  = c->sp;
    uint64_t sp        = saved_sp - 0xe0ull;
    uint32_t sp_va     = (uint32_t)sp;
    c->sp              = sp;

    uint64_t self_ptr  = c->x[0];
    uint32_t self_va   = (uint32_t)self_ptr;
    uint32_t args_va   = (uint32_t)c->x[1];

    uint64_t req_ptr   = m_ld64(m, args_va + 0x00u);
    uint32_t req_va    = (uint32_t)req_ptr;
    uint32_t s8_bits   = m_ld32(m, args_va + 0x08u);
    uint32_t s9_bits   = m_ld32(m, args_va + 0x0cu);
    uint64_t decay_ptr = m_ld64(m, args_va + 0x10u);
    uint64_t ramp_ptr  = m_ld64(m, args_va + 0x18u);
    uint32_t w21       = m_ld32(m, args_va + 0x20u);
    uint32_t w22       = m_ld32(m, args_va + 0x24u);
    uint64_t loader    = m_ld64(m, args_va + 0x28u);
    uint64_t dict_ptr  = m_ld64(m, args_va + 0x30u);

    m_st64(m, self_va + 0x2088u, 0xffffffffffffffffull);
    m_st64(m, self_va + 0x2080u, 0ull);
    m_st64(m, self_va + 0x2078u, 0ull);

    c->x[0] = self_ptr + 0x18ull;
    t31_call(c, 0x020719b0ull, 0x0201ef54ull);

    if ((m_ld8(m, req_va + 0x08u) & 0x0cu) != 0u) {
        c->x[0] = decay_ptr;
        t31_call(c, 0x020112a0ull, 0x0201ef68ull);

        c->x[0] = ramp_ptr;
        c->x[1] = 1ull;
        c->x[2] = (uint64_t)w22;
        c->x[3] = (uint64_t)w21;
        t31_call(c, 0x02013390ull, 0x0201ef7cull);
    }

    uint64_t ss_vtbl = m_ld64(m, 0x042d0668u) + 0x10ull;
    uint64_t empty_s = m_ld64(m, 0x042d0660u);
    m_st64(m, sp_va + 0x08u, ss_vtbl);
    m_st64(m, sp_va + 0x10u, empty_s);

    c->x[0] = dict_ptr;
    c->x[1] = m_ld64(m, req_va + 0x20u);
    t31_call(c, 0x02c4c760ull, 0x0201efa0ull);
    uint64_t key_res = c->x[0];
    int      loaded  = 0;
    if (key_res != 0ull) {
        c->x[0] = dict_ptr;
        c->x[1] = key_res;
        t31_call(c, 0x02c41de0ull, 0x0201efb0ull);
        m_st64(m, sp_va + 0x40u, ss_vtbl);
        m_st64(m, sp_va + 0x48u, c->x[0]);

        c->x[0] = sp + 0x08ull;
        c->x[1] = sp + 0x40ull;
        t31_call(c, 0x029904f0ull, 0x0201efc0ull);

        c->x[0] = sp + 0x40ull;
        t31_call(c, 0x02bf85e0ull, 0x0201efc8ull);

        uint64_t vfn = m_ld64(m, (uint32_t)m_ld64(m, (uint32_t)loader));
        c->x[0] = loader;
        c->x[1] = sp + 0x40ull;
        c->x[2] = sp + 0x08ull;
        t31_call(c, vfn, 0x0201efe0ull);
        if ((c->x[0] & 1ull) != 0ull) {
            loaded = 1;
        }
    }

    if (!loaded) {
        int32_t nc = (int32_t)(int8_t)m_ld8(m, req_va + 0x0cu);
        uint64_t out_bytes = 0ull;
        if (nc >= 1) {
            uint64_t dst_ptr = m_ld64(m, req_va + 0x40u);
#ifndef GAME_HOT_HLE_STANDALONE
            memset(m + (uint32_t)dst_ptr, 0, 0x3e80u);
#else
            c->x[0] = dst_ptr;
            c->x[1] = 0ull;
            c->x[2] = 0x3e80ull;
            t31_call(c, 0x0320e440ull, 0x0201f0a8ull);
#endif
            out_bytes = 0x3e80ull;
        }
        m_st64(m, req_va + 0x30u, out_bytes);
        c->sp = saved_sp;
        return;
    }

    // Copy 48-byte BWAV reader state [sp+0x40..sp+0x6f] -> [self+0x2040..self+0x206f].
    memcpy(m + self_va + 0x2040u, m + sp_va + 0x40u, 48u);

    uint32_t char_id = m_ld32(m, req_va + 0x10u);
    if ((uint32_t)(char_id - 0x1abu) <= 1u) {
        // Raw PCM pass-through copy (special IDs 0x1ab / 0x1ac)
        uint64_t bwav_hdr = m_ld64(m, self_va + 0x2040u);
        int32_t  raw_len  = (int32_t)m_ld32(m, (uint32_t)bwav_hdr + 0x18u);
        uint32_t pcm_off  = m_ld32(m, (uint32_t)bwav_hdr + 0x40u);
        uint64_t raw_pcm  = bwav_hdr + (uint64_t)pcm_off;
        int      valid    = (raw_len > 0 && raw_pcm != 0ull);
        int32_t  cnt      = valid ? raw_len : 0;
        uint32_t pcm_va   = valid ? (uint32_t)raw_pcm : 0u;
        uint32_t copied   = 0u;

        if (cnt >= 1) {
            int32_t  dst_len = (int32_t)m_ld32(m, req_va + 0x38u);
            uint32_t dst_va  = (uint32_t)m_ld64(m, req_va + 0x40u);
            if (dst_len > 0) {
                int32_t  n       = (cnt < dst_len) ? cnt : dst_len;
                uint32_t dst_end = dst_va + ((uint32_t)n << 1);
                int no_alias = (dst_end >= dst_va) &&
                               (dst_end <= req_va + 0x38u || dst_va >= req_va + 0x48u) &&
                               (dst_end <= pcm_va || dst_va >= pcm_va + ((uint32_t)n << 1));
                if (__builtin_expect(no_alias, 1)) {
                    memcpy(m + dst_va, m + pcm_va, (size_t)n * 2u);
                    copied = (uint32_t)n;
                } else {
                    for (int64_t i = 0; i < (int64_t)cnt; i++) {
                        int64_t cur_dlen = (int64_t)(int32_t)m_ld32(m, req_va + 0x38u);
                        if (i >= cur_dlen) {
                            break;
                        }
                        uint16_t s = m_ld16(m, pcm_va + ((uint32_t)i << 1));
                        uint32_t cur_dst = (uint32_t)m_ld64(m, req_va + 0x40u);
                        uint64_t idx = ((uint64_t)i < ((uint64_t)cur_dlen & 0xffffffffull)) ? (uint64_t)i : 0ull;
                        m_st16(m, cur_dst + ((uint32_t)idx << 1), s);
                        copied = (uint32_t)(i + 1);
                    }
                }
            }
        }
        m_st64(m, req_va + 0x30u, (uint64_t)(uint32_t)(copied << 1));
        c->sp = saved_sp;
        return;
    }

    // Normal multi-chunk TD-PSOLA synthesis
    m_st32(m, sp_va + 0x3cu, 0u);
    m_st64(m, sp_va + 0x30u, 0ull);
    m_st8(m,  sp_va + 0x2cu, m_ld8(m, req_va + 0x0du));

    if ((uint32_t)(char_id - 0x10cu) <= 0x68u) {
        c->x[0] = self_ptr;
        c->x[1] = (uint64_t)w22;
        c->x[2] = (uint64_t)w21;
        c->x[3] = 0x258ull;
        c->x[4] = req_ptr;
        c->x[5] = sp + 0x3cull;
        c->x[6] = sp + 0x30ull;
#ifndef GAME_HOT_HLE_STANDALONE
        hle_game_0201f350(c);
#else
        t31_call(c, 0x0201f350ull, 0x0201f114ull);
#endif
    }

#ifdef GAME_HOT_HLE_STANDALONE
    static const uint32_t kModRetLr[5] = {
        0x0201f140u, 0x0201f190u, 0x0201f1dcu, 0x0201f22cu, 0x0201f278u
    };
    static const uint32_t kChkRetLr[5] = {
        0x0201f164u, 0x0201f1b0u, 0x0201f200u, 0x0201f24cu, 0x0201f298u
    };
#endif
    for (int32_t stage = 1; stage <= 5; stage++) {
        if ((int32_t)(int8_t)m_ld8(m, req_va + 0x0cu) >= stage) {
            v_set_u32(c, 0u, s8_bits);
            v_set_u32(c, 1u, s9_bits);
            c->x[0] = self_ptr;
            c->x[1] = decay_ptr;
            c->x[2] = ramp_ptr;
            c->x[3] = req_ptr;
            c->x[4] = sp + 0x2cull;
#ifndef GAME_HOT_HLE_STANDALONE
            hle_game_0201f4c0(c);
#else
            t31_call(c, 0x0201f4c0ull, (uint64_t)kModRetLr[stage - 1]);
#endif
        }
        c->x[0] = self_ptr;
        c->x[1] = (uint64_t)w22;
        c->x[2] = (uint64_t)w21;
        c->x[3] = 0x640ull;
        c->x[4] = req_ptr;
        c->x[5] = sp + 0x3cull;
        c->x[6] = sp + 0x30ull;
#ifndef GAME_HOT_HLE_STANDALONE
        hle_game_0201f350(c);
#else
        t31_call(c, 0x0201f350ull, (uint64_t)kChkRetLr[stage - 1]);
#endif
    }

    m_st64(m, req_va + 0x30u, m_ld64(m, sp_va + 0x30u));

    // Post-synthesis 1-pole IIR filter pass
    m_st32(m, sp_va + 0x20u, 0u);
    m_st32(m, sp_va + 0x48u, 0u);
    m_st64(m, sp_va + 0x40u, 0xffffffffffffffffull);
    m_st64(m, sp_va + 0x50u, m_ld64(m, 0x042d0668u) + 0x10ull);
    m_st64(m, sp_va + 0x58u, empty_s);

    c->x[0] = m_ld64(m, self_va + 0x2090u);
    c->x[1] = sp + 0x40ull;
    c->x[2] = (uint64_t)w22;
    c->x[3] = (uint64_t)w21;
    t31_call(c, 0x0201ca10ull, 0x0201f2d4ull);

    uint32_t cutoff_u = m_ld32(m, sp_va + 0x48u);
    m_stf32(m, sp_va + 0x24u, (float)cutoff_u);

    c->x[0] = self_ptr + 0x2040ull;
    c->x[1] = 0ull;
    c->x[2] = 0ull;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_02bf8880(c);
#else
    t31_call(c, 0x02bf8880ull, 0x0201f2f0ull);
#endif
    uint32_t sr_u = (uint32_t)c->x[0];
    m_stf32(m, sp_va + 0x28u, (float)sr_u);

#ifndef GAME_HOT_HLE_STANDALONE
    // Inline 0x0202f880 (5-insn IIR filter ctor: vtable + zero a, b, state)
    m_st64(m, sp_va + 0x40u, m_ld64(m, 0x043006a0u) + 0x10ull);
    m_st64(m, sp_va + 0x48u, 0ull);
    m_st32(m, sp_va + 0x50u, 0u);
#else
    c->x[0] = sp + 0x40ull;
    t31_call(c, 0x0202f880ull, 0x0201f300ull);
#endif

    c->x[0] = sp + 0x40ull;
    c->x[1] = sp + 0x20ull;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_0202f8c0(c);
#else
    t31_call(c, 0x0202f8c0ull, 0x0201f30cull);
#endif

    m_st32(m, sp_va + 0x08u, m_ld32(m, self_va + 0x08u));
    m_st64(m, sp_va + 0x10u, 0ull);
    m_st64(m, sp_va + 0x18u, req_ptr + 0x38ull);

    c->x[0] = sp + 0x40ull;
    c->x[1] = sp + 0x08ull;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_0202f9a0(c);
#else
    t31_call(c, 0x0202f9a0ull, 0x0201f328ull);
    c->x[0] = sp + 0x40ull;
    t31_call(c, 0x0202f8a0ull, 0x0201f330ull);
#endif

    c->sp = saved_sp;
}

// ============================================================================
// Table & Registration
// ============================================================================
const GameHotHleEntry g_game_hot_hle_t31_audio_dsp_table[] = {
    { 0x020713c0u, hle_game_020713c0, "game_020713c0_Doubutsugo_TDPSOLA_synth" },
    { 0x0204f540u, hle_game_0204f540, "game_0204f540_Doubutsugo_pitch_autocorr" },
    { 0x02011170u, hle_game_02011170, "game_02011170_Doubutsugo_decay_env_step" },
    { 0x020112d0u, hle_game_020112d0, "game_020112d0_Doubutsugo_decay_env_get" },
    { 0x02013290u, hle_game_02013290, "game_02013290_Doubutsugo_pitch_ramp_step" },
    { 0x02013410u, hle_game_02013410, "game_02013410_Doubutsugo_pitch_ramp_get" },
    { 0x0202f9a0u, hle_game_0202f9a0, "game_0202f9a0_Doubutsugo_iir_lpf" },
    { 0x0202f8c0u, hle_game_0202f8c0, "game_0202f8c0_Doubutsugo_iir_init" },
    { 0x02bf8880u, hle_game_02bf8880, "game_02bf8880_BWAV_get_sample_rate" },
    { 0x0201f4c0u, hle_game_0201f4c0, "game_0201f4c0_Doubutsugo_mod_step_exp2" },
    { 0x0201f350u, hle_game_0201f350, "game_0201f350_Doubutsugo_chunk_psola" },
    { 0x0201ef00u, hle_game_0201ef00, "game_0201ef00_Doubutsugo_synth_syllable" },
};

const uint32_t g_game_hot_hle_t31_audio_dsp_count =
    (uint32_t)(sizeof(g_game_hot_hle_t31_audio_dsp_table) /
               sizeof(g_game_hot_hle_t31_audio_dsp_table[0]));

const GameHotHleEntry *game_hot_hle_t31_audio_dsp_entries(uint32_t *out_count) {
    if (out_count != NULL) {
        *out_count = g_game_hot_hle_t31_audio_dsp_count;
    }
    return g_game_hot_hle_t31_audio_dsp_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t31_audio_dsp_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t31_audio_dsp_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t31_audio_dsp_table[i].guest_pc,
                     g_game_hot_hle_t31_audio_dsp_table[i].fn,
                     g_game_hot_hle_t31_audio_dsp_table[i].name);
    }
}
#endif
