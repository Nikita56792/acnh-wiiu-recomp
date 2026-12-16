// Native C HLE implementations of Tier-16 (Wave 21) ACNH v1.0.0 Core 1 hotspots:
//   1. 0x02b59f70: nn::ui2d::TextBox::GetTextDrawRect (UI text-box bounding-box calc)
//      - Inlines 0x0293cb70 (font getter), 0x0290ac80 + 0x029021d0 (TextWriterBase/CharWriter ctor),
//        0x0293cdf0 (TextBox::SetupTextWriter) + 0x02902210 (SetFontSize) + ScalableFont/ResFont
//        GetWidth/GetHeight, and 0x0290acd0 -> 0x02902200 (no-op dtor)
//      - Calls hle_0290ad70 (TextWriterBase::CalcStringRect) directly in C on Wii U!
//      - Falls back via rt_dispatch for any unknown virtual SetupTextWriter or Font subclass.
//   2. 0x01043e50: ModelComponent::calcPhase2 (COLD 124L in main_p0; runs on every model in Phase 2)
//      - Inlines 0x02990780, the 5-function state-name chain (0x01029b20 -> 0x01034f10 ->
//        0x01061a90 -> 0x01061d40 -> 0x01062870), SafeString::assureTerminationImpl_ (0x010019c0
//        no-op / 0x02990780), native C string copy, 0x01032310, and 0x02664c70 + 0x02660ff0
//        inactive/paused early-exit!
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// ZERO lwarx/stwcx. or 64-bit atomics emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t16_misc.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "fontll_hle.h"
#include "rt.h"
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe memory, vector, and dispatch helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)   { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint16_t m_ld16(const uint8_t *m, uint32_t a)  { return le_ld16(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a)  { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a)  { return le_ld64(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE float    m_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

ACNH_ALWAYS_INLINE void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
ACNH_ALWAYS_INLINE void m_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }
ACNH_ALWAYS_INLINE void m_stf32(uint8_t *m, uint32_t a, float v)   { le_stf32(m + a, v); }

// Writes 32-bit scalar float bits to V128 lane 0 (canonical LE) and zeroes bits 32..127,
// matching ARM64 scalar `s` register write + `mov vD.16b, vS.16b`.
ACNH_ALWAYS_INLINE void v_set_u32_zero_hi(Cpu *c, uint32_t reg, uint32_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, bits);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

static __attribute__((noinline)) void t16_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
    c->x[30] = saved_lr;
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t16_call_calc_string_rect(Cpu *c) {
    hle_0290ad70(c);
}

// Weak fallbacks overridden by strong definitions in game_hot_hle_t38_phive_as.c
__attribute__((weak)) void hle_game_02668d20(Cpu *c) {
    t16_call(c, 0x02668d20ull, 0x02664cacull);
}
__attribute__((weak)) void hle_game_02660ff0(Cpu *c) {
    t16_call(c, 0x02660ff0ull, 0x01044000ull);
}
__attribute__((weak)) bool acnh_perf_villager_bg_15hz_skip(const uint8_t *mem, uint64_t actor_va,
                                                           uint32_t mc_flags, bool allow_moving) {
    (void)mem;
    (void)actor_va;
    (void)mc_flags;
    (void)allow_moving;
    return false;
}
__attribute__((weak)) bool acnh_perf_villager_as_conserved_dt(const uint8_t *mem, uint64_t owner_va,
                                                              uint32_t mc_flags, float dt,
                                                              float *out_dt) {
    (void)mem;
    (void)owner_va;
    (void)mc_flags;
    if (out_dt != NULL) {
        *out_dt = dt;
    }
    return false;
}
__attribute__((weak)) uint32_t acnh_perf_get_frame_count32(void) {
    return 0u;
}
ACNH_ALWAYS_INLINE int t16_va_ok(uint64_t va, uint64_t len) {
#if defined(GUEST_LO) && defined(GUEST_HI)
    return (va >= GUEST_LO && len <= GUEST_HI && va <= GUEST_HI - len &&
            (g_guest_arena_size == 0u || (va - GUEST_LO) + len <= (uint64_t)g_guest_arena_size));
#else
    return (va >= 0x03200000ull && len <= 0x37800000ull && va <= 0x37800000ull - len);
#endif
}

// Wave Q4 (R5): Pure read-only live 3D camera frustum check against agl::lyr::Renderer::layer[0]->+0x78
// with WorldCurve Z-unshift (0x042d0780 -> +0x78), matching t11.c:225-263. Returns 1 ONLY when
// provably behind camera or strictly outside a wide lateral frustum margin (fail-safe 0!).
static int t16_actor_is_off_cam(const uint8_t *m, uint32_t xf32) {
    if (!t16_va_ok(0x042e8158ull, 8ull)) return 0;
    uint64_t got_va = m_ld64(m, 0x042e8158u);
    if (!t16_va_ok(got_va, 8ull)) return 0;
    uint64_t renderer = m_ld64(m, (uint32_t)got_va);
    if (!t16_va_ok(renderer, 0x30ull)) return 0;
    if (m_ld32(m, (uint32_t)renderer + 0x20u) == 0u) return 0;
    uint64_t layer_arr = m_ld64(m, (uint32_t)renderer + 0x28u);
    if (!t16_va_ok(layer_arr, 8ull)) return 0;
    uint64_t layer0 = m_ld64(m, (uint32_t)layer_arr);
    if (!t16_va_ok(layer0, 0x80ull)) return 0;
    uint64_t cam = m_ld64(m, (uint32_t)layer0 + 0x78u);
    if (!t16_va_ok(cam, 0x50ull)) return 0;

    uint32_t c32 = (uint32_t)cam;
    float px = m_ldf32(m, c32 + 0x38u);
    float py = m_ldf32(m, c32 + 0x3cu);
    float pz = m_ldf32(m, c32 + 0x40u);
    float tx = m_ldf32(m, c32 + 0x44u);
    float ty = m_ldf32(m, c32 + 0x48u);
    float tz = m_ldf32(m, c32 + 0x4cu);

    if (t16_va_ok(0x042d0780ull, 8ull)) {
        uint64_t ms = m_ld64(m, 0x042d0780u);
        if (t16_va_ok(ms, 8ull)) {
            uint64_t mgr = m_ld64(m, (uint32_t)ms);
            if (t16_va_ok(mgr, 0x80ull)) {
                uint64_t wc = m_ld64(m, (uint32_t)mgr + 0x78u);
                if (t16_va_ok(wc, 0x40ull) && m_ldf32(m, (uint32_t)wc + 0x3cu) != 0.0f) {
                    float z_off = m_ldf32(m, (uint32_t)wc + 0x38u);
                    if (isfinite(z_off)) {
                        pz -= z_off;
                        tz -= z_off;
                    }
                }
            }
        }
    }

    float ax = m_ldf32(m, xf32 + 0x278u);
    float ay = m_ldf32(m, xf32 + 0x27cu);
    float az = m_ldf32(m, xf32 + 0x280u);
    if (!isfinite(px) || !isfinite(py) || !isfinite(pz) ||
        !isfinite(tx) || !isfinite(ty) || !isfinite(tz) ||
        !isfinite(ax) || !isfinite(ay) || !isfinite(az)) {
        return 0;
    }

    float fdx = tx - px;
    float fdy = ty - py;
    float fdz = tz - pz;
    float fl2 = (fdx * fdx) + (fdy * fdy) + (fdz * fdz);
    if (!isfinite(fl2) || fl2 <= 1e-4f) return 0;
    float inv_fl = 1.0f / sqrtf(fl2);
    float fx = fdx * inv_fl;
    float fy = fdy * inv_fl;
    float fz = fdz * inv_fl;

    float rx2 = (fx * fx) + (fz * fz);
    if (!isfinite(rx2) || rx2 <= 1e-4f) return 0;
    float inv_r = 1.0f / sqrtf(rx2);
    float rx = (-fz) * inv_r;
    float rz = fx * inv_r;

    float dpx = ax - px;
    float dpy = ay - py;
    float dpz = az - pz;
    float nz  = (dpx * fx) + (dpy * fy) + (dpz * fz);
    float lat = fabsf((dpx * rx) + (dpz * rz));
    if (!isfinite(nz) || !isfinite(lat)) return 0;
    return (nz < -4.0f || lat > (0.90f * nz + 18.0f)) ? 1 : 0;
}

ACNH_ALWAYS_INLINE void t16_call_02668d20(Cpu *c) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = 0x02664cacull;
    hle_game_02668d20(c);
    c->x[30] = saved_lr;
}
ACNH_ALWAYS_INLINE void t16_call_02660ff0(Cpu *c) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = 0x01044000ull;
    hle_game_02660ff0(c);
    c->x[30] = saved_lr;
}
#else
ACNH_ALWAYS_INLINE void t16_call_calc_string_rect(Cpu *c) {
    t16_call(c, 0x0290ad70ull, 0x02b59fccull);
}
ACNH_ALWAYS_INLINE void t16_call_02668d20(Cpu *c) {
    t16_call(c, 0x02668d20ull, 0x02664cacull);
}
ACNH_ALWAYS_INLINE void t16_call_02660ff0(Cpu *c) {
    t16_call(c, 0x02660ff0ull, 0x01044000ull);
}
#endif

// ============================================================================
// 1. 0x02b59f70: nn::ui2d::TextBox::GetTextDrawRect
// ============================================================================
// Returns nn::util::Float2 { width, height } in v0.s[0], v1.s[0] (upper 96 bits zero).

ACNH_ALWAYS_INLINE int32_t t16_font_get_width(Cpu *c, uint8_t *m, uint64_t font64) {
    uint32_t font = (uint32_t)font64;
    uint32_t vtbl = m_ldp32(m, font);
    uint64_t fn   = m_ld64(m, vtbl + 0x20u);
    if (__builtin_expect(fn == 0x029047a0ull, 1)) {
        // ScalableFont::GetWidth -> *(int32_t*)(font + 0x18)
        return (int32_t)m_ld32(m, font + 0x18u);
    }
    if (fn == 0x0290dd90ull) {
        // ResFont::GetWidth -> *(uint8_t*)(*(ptr*)(font + 0x20) + 2)
        return (int32_t)m_ld8(m, m_ldp32(m, font + 0x20u) + 2u);
    }
    c->x[0] = font64;
    t16_call(c, fn, 0x0290223cull);
    return (int32_t)(uint32_t)c->x[0];
}

ACNH_ALWAYS_INLINE int32_t t16_font_get_height(Cpu *c, uint8_t *m, uint64_t font64) {
    uint32_t font = (uint32_t)font64;
    uint32_t vtbl = m_ldp32(m, font);
    uint64_t fn   = m_ld64(m, vtbl + 0x28u);
    if (__builtin_expect(fn == 0x029047b0ull, 1)) {
        // ScalableFont::GetHeight -> *(int32_t*)(font + 0x1c)
        return (int32_t)m_ld32(m, font + 0x1cu);
    }
    if (fn == 0x0290dda0ull) {
        // ResFont::GetHeight -> *(uint8_t*)(*(ptr*)(font + 0x20) + 1)
        return (int32_t)m_ld8(m, m_ldp32(m, font + 0x20u) + 1u);
    }
    c->x[0] = font64;
    t16_call(c, fn, 0x02902254ull);
    return (int32_t)(uint32_t)c->x[0];
}

// Inlined exact replica of 0x0293cdf0 (nn::ui2d::TextBox::SetupTextWriter) + 0x02902210.
static inline void t16_setup_text_writer_0293cdf0(Cpu *c, uint8_t *m,
                                                  uint32_t self, uint32_t writer_va) {
    // 0x0293cdfc..0x0293ce14
    m_st64(m, writer_va + 0x14u, 0ull);
    uint64_t font64 = m_ld64(m, self + 0xf0u);
    m_st64(m, writer_va + 0x28u, font64);
    font64 = m_ld64(m, self + 0xf0u);

    if (__builtin_expect(font64 != 0ull, 1)) {
        // 0x02902210: CharWriter::SetFontSize(writer, sz_x, sz_y)
        float sz_x = m_ldf32(m, self + 0xf8u);
        float sz_y = m_ldf32(m, self + 0xfcu);

        uint64_t wf1 = m_ld64(m, writer_va + 0x28u);
        int32_t  fw  = t16_font_get_width(c, m, wf1);
        float    sx  = sz_x / (float)fw;

        uint64_t wf2 = m_ld64(m, writer_va + 0x28u);
        int32_t  fh  = t16_font_get_height(c, m, wf2);
        float    sy  = sz_y / (float)fh;

        m_stf32(m, writer_va + 0x0cu, sx);
        m_stf32(m, writer_va + 0x10u, sy);

        // 0x0293ce24..0x0293ce48
        m_st32(m, writer_va + 0x44u, m_ld32(m, self + 0x100u));
        m_st32(m, writer_va + 0x40u, m_ld32(m, self + 0x104u));
        uint32_t width_limit = (m_ld8(m, self + 0x114u) & 0x40u)
                                   ? m_ld32(m, self + 0x50u)
                                   : 0x7f7fffffu;
        m_st32(m, writer_va + 0x3cu, width_limit);
    }

    // 0x0293ce4c..0x0293ce54
    uint64_t tp64 = m_ld64(m, self + 0x108u);
    if (tp64 != 0ull) {
        m_st64(m, writer_va + 0x58u, tp64);
    }

    // 0x0293ce58..0x0293ced8: compute drawFlag [writer + 0x50]
    uint32_t draw_flag;
    if (m_ld64(m, self + 0x138u) != 0ull) {
        draw_flag = 0u;
    } else {
        uint16_t f114 = m_ld16(m, self + 0x114u);
        uint32_t w8   = (uint32_t)(f114 & 3u) - 1u;
        if (w8 >= 3u) {
            uint32_t hpos = (uint32_t)(m_ld8(m, self + 0x116u) & 3u);
            w8 = (hpos == 2u) ? 2u : ((hpos == 0u) ? 1u : 0u);
        }
        uint8_t  b116 = m_ld8(m, self + 0x116u);
        uint32_t hpos = (uint32_t)(b116 & 3u);
        if (hpos == 2u) {
            w8 |= 0x20u;
        } else if (hpos == 0u) {
            w8 |= 0x10u;
        }
        if (f114 & 0x1000u) {
            w8 |= 0x100u;
        } else {
            uint32_t vpos = (uint32_t)((b116 >> 2) & 3u);
            if (vpos == 2u) {
                w8 |= 0x200u;
            } else if (vpos == 0u) {
                w8 |= 0x100u;
            }
        }
        draw_flag = w8;
    }
    m_st32(m, writer_va + 0x50u, draw_flag);

    // 0x0293cedc..0x0293cefc
    m_st32(m, writer_va + 0x00u, m_ld32(m, self + 0xe8u));
    m_st32(m, writer_va + 0x04u, m_ld32(m, self + 0xecu));
    m_st32(m, writer_va + 0x24u, m_ld32(m, self + 0x118u));
    m_st8(m, writer_va + 0x62u, (uint8_t)((m_ld16(m, self + 0x114u) >> 14) & 1u));
}

ACNH_HOT void hle_game_02b59f70(Cpu *c) {
    uint8_t *m      = c->mem;
    uint64_t self64 = c->x[0];
    uint32_t self   = (uint32_t)self64;

    // 0x02b59f84..0x02b59f94: early exit if textLen == 0 or font == NULL (inlined 0x0293cb70)
    uint16_t len = m_ld16(m, self + 0x112u);
    if (len == 0u || m_ld64(m, self + 0xf0u) == 0ull) {
        uint32_t zero_ptr = m_ldp32(m, 0x042d1748u);
        v_set_u32_zero_hi(c, 0u, m_ld32(m, zero_ptr + 0x00u));
        v_set_u32_zero_hi(c, 1u, m_ld32(m, zero_ptr + 0x04u));
        return;
    }

    // Allocate exact 0xb0-byte guest stack frame:
    //   sp_va + 0x08: rect   (16 bytes: left, top, right, bottom)
    //   sp_va + 0x18: writer (0x68 bytes: nn::font::TextWriterBase<uint16_t>)
    uint64_t saved_sp  = c->sp;
    uint32_t sp_va     = (uint32_t)(saved_sp - 0xb0ull);
    uint32_t rect_va   = sp_va + 0x08u;
    uint32_t writer_va = sp_va + 0x18u;
    c->sp = (uint64_t)sp_va;

    // Inlined 0x0290ac80 (TextWriterBase ctor) + 0x029021d0 (CharWriter ctor)
    m_st64(m, writer_va + 0x00u, 0xffffffffffffffffull);
    m_st32(m, writer_va + 0x08u, 0u);
    m_st64(m, writer_va + 0x0cu, 0x3f8000003f800000ull);
    m_st64(m, writer_va + 0x14u, 0ull);
    m_st32(m, writer_va + 0x1cu, 0u);
    m_st64(m, writer_va + 0x20u, 0ull);
    m_st64(m, writer_va + 0x28u, 0ull);
    m_st64(m, writer_va + 0x30u, 0ull);
    m_st16(m, writer_va + 0x38u, 0xff00u);
    m_st64(m, writer_va + 0x3cu, 0x000000007f7fffffull);
    m_st64(m, writer_va + 0x44u, 0ull);
    m_st64(m, writer_va + 0x4cu, 0x0000000000000004ull);
    m_st64(m, writer_va + 0x58u, m_ld64(m, 0x042f4d68u));
    m_st32(m, writer_va + 0x60u, 0x01000000u);

    // 0x02b59fa0..0x02b59fb0: virtual this->SetupTextWriter(&writer) (vtable[+0x128])
    uint32_t vtbl = m_ldp32(m, self);
    uint64_t vfn  = m_ld64(m, vtbl + 0x128u);
    if (__builtin_expect(vfn == 0x0293cdf0ull, 1)) {
        t16_setup_text_writer_0293cdf0(c, m, self, writer_va);
    } else {
        c->x[0] = self64;
        c->x[1] = (uint64_t)writer_va;
        t16_call(c, vfn, 0x02b59fb4ull);
    }

    // 0x02b59fb4..0x02b59fc8: zero rect and call TextWriterBase::CalcStringRect (0x0290ad70)
    m_st64(m, rect_va + 0x00u, 0ull);
    m_st64(m, rect_va + 0x08u, 0ull);
    c->x[0] = (uint64_t)writer_va;
    c->x[1] = (uint64_t)rect_va;
    c->x[2] = m_ld64(m, self + 0xd8u);
    c->x[3] = (uint64_t)m_ld16(m, self + 0x112u);
    t16_call_calc_string_rect(c);

    // 0x02b59fcc..0x02b59ff8: width = right - left (v0), height = bottom - top (v1)
    // (0x0290acd0 TextWriterBase dtor tail-calls 0x02902200 which is a pure `ret` no-op.)
    float left   = m_ldf32(m, rect_va + 0x00u);
    float top    = m_ldf32(m, rect_va + 0x04u);
    float right  = m_ldf32(m, rect_va + 0x08u);
    float bottom = m_ldf32(m, rect_va + 0x0cu);
    float width  = right - left;
    float height = bottom - top;

    uint32_t w_bits, h_bits;
    memcpy(&w_bits, &width, 4);
    memcpy(&h_bits, &height, 4);
    v_set_u32_zero_hi(c, 0u, w_bits);
    v_set_u32_zero_hi(c, 1u, h_bits);

    c->sp = saved_sp;
}

// ============================================================================
// 2. 0x01043e50: ModelComponent::calcPhase2
// ============================================================================

ACNH_ALWAYS_INLINE void t16_assure_termination(Cpu *c, uint8_t *m,
                                               uint64_t str_obj64, uint64_t fn18,
                                               uint64_t ret_lr) {
    if (__builtin_expect(fn18 == 0x010019c0ull, 1)) {
        // sead::SafeString::assureTerminationImpl_: pure `ret` no-op
        return;
    }
    if (fn18 == 0x02990780ull) {
        // sead::BufferedSafeString::assureTerminationImpl_: buf[cap - 1] = 0
        uint32_t obj = (uint32_t)str_obj64;
        uint32_t buf = m_ldp32(m, obj + 0x08u);
        int32_t  cap = (int32_t)m_ld32(m, obj + 0x10u);
        m_st8(m, (uint32_t)(buf + cap - 1), 0u);
        return;
    }
    c->x[0] = str_obj64;
    t16_call(c, fn18, ret_lr);
}

ACNH_HOT void hle_game_01043e50(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    // 0x01043e50..0x01043e54: early exit if m_model == NULL
    uint64_t model64 = m_ld64(m, self + 0x890u);
    if (model64 == 0ull) {
        return;
    }

    // Inlined 0x01029b20(actor) -> 0x01034f10 -> 0x01061a90 -> (0x01061d40 -> 0x01062870) | GOT[0x042d07a8]
    uint32_t actor = m_ldp32(m, self + 0x48u);
    uint32_t id    = m_ld32(m, actor + 0x15cu);
    uint64_t entry64 = (id <= 0x9du) ? m_ld64(m, 0x04346948u + (id << 3)) : 0ull;
    uint64_t src_obj64;
    if (entry64 != 0ull) {
        int32_t  name_idx = (int32_t)m_ld32(m, (uint32_t)entry64);
        uint64_t tbl_base = m_ld64(m, 0x042d2700u);
        src_obj64 = tbl_base + (uint64_t)((int64_t)name_idx << 4);
    } else {
        src_obj64 = m_ld64(m, 0x042d07a8u);
    }
    uint32_t src_obj  = (uint32_t)src_obj64;
    uint32_t src_vtbl = m_ldp32(m, src_obj);
    uint64_t fn18     = m_ld64(m, src_vtbl + 0x18u);

    uint32_t model = (uint32_t)model64;
    uint8_t  m_a6  = m_ld8(m, model + 0xa6u);
    uint8_t  m_ac  = m_ld8(m, model + 0xacu);

    // Zero-stack fast path: when assureTerminationImpl_ is pure no-op (0x010019c0) AND
    // 0x02664c70 / 0x02660ff0 both early-exit immediately (m_a6 == 0 || m_ac != 0),
    // the ONLY observable side effect is clearing [this + 0x898] = 0!
    if (fn18 == 0x010019c0ull && (m_a6 == 0u || m_ac != 0u)) {
        m_st8(m, self + 0x898u, 0u);
        return;
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave O (Cut 5): Stationary odd-frame Mode A background Villagers skip P0 ASModelCtrl::calc
    // (0x01043e50 -> 0x02660ff0 -> 0x02f27c00) ONLY when dt is cleanly banked via
    // acnh_perf_villager_as_conserved_dt() so the even frame steps ASController by exact 2*dt!
    if (fn18 == 0x010019c0ull &&
        m_ld8(m, model + 0x2b8u) == 0u &&
        m_ld8(m, self + 0x898u) == 0u &&
        t16_va_ok((uint64_t)self, 0x940u) &&
        t16_va_ok((uint64_t)actor, 0x250u) &&
        m_ldp32(m, actor) == 0x040d58a0u &&
        !(m_ld8(m, self + 0x936u) != 0u && ((m_ld32(m, actor + 0x248u) >> 7) & 1u) != 0u)) {
        uint64_t xf64 = m_ld64(m, actor + 0x68u);
        if (t16_va_ok(xf64, 0x2ccu) &&
            m_ldf32(m, (uint32_t)xf64 + 0x290u) == 0.0f &&
            m_ld8(m, (uint32_t)xf64 + 0x2c8u) == 0u) {
            uint32_t mc_flags = m_ld32(m, self + 0x8f8u);
            // Wave Q4 (R5): Allow strictly off-screen ((mc_flags & 0x600u) == 0u && off_cam)
            // stationary NPCs to enter acnh_perf_villager_as_conserved_dt() / odd-frame skip even when ev=1!
            int off_screen = ((mc_flags & 0x600u) == 0u && t16_actor_is_off_cam(m, (uint32_t)xf64)) ? 1 : 0;
            if (off_screen || acnh_perf_villager_bg_15hz_skip(m, (uint64_t)actor, mc_flags, false)) {
                uint64_t dt_ptr = t16_va_ok(0x043136f8ull, 8ull) ? m_ld64(m, 0x043136f8u) : 0ull;
                float    dt     = (dt_ptr != 0ull && t16_va_ok(dt_ptr, 4ull))
                                      ? m_ldf32(m, (uint32_t)dt_ptr)
                                      : (1.0f / 30.0f);
                if (isfinite(dt) && ((dt > 0.0f && dt <= 0.1f) || (dt >= 0.99f && dt <= 1.01f))) {
                    float dummy_dt = dt;
                    if (acnh_perf_villager_as_conserved_dt(m, (uint64_t)actor, mc_flags, dt, &dummy_dt)) {
                        return;
                    }
                    // On RUN frames, acnh_perf_villager_as_conserved_dt caches the flushed dt in
                    // VillagerAsEntry.last_flushed_dt/frame so hle_game_02f27c00 (t41) consumes the
                    // exact conserved 2x/3x/5x dt on the same frame without dropping a single tick!
                }
            }
        }
    }
#endif

    // Full path: exact 0xe0-byte guest stack frame matching 0x01043e58
    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0xe0ull);
    uint32_t dst_buf  = sp_va + 0x14u;
    c->sp = (uint64_t)sp_va;

    uint64_t vtbl2   = m_ld64(m, 0x042d1698u) + 0x10ull;
    uint8_t  null_ch = m_ld8(m, m_ldp32(m, 0x042d0660u));

    m_st64(m, sp_va + 0x00u, vtbl2);
    m_st64(m, sp_va + 0x08u, (uint64_t)dst_buf);
    m_st32(m, sp_va + 0x10u, 0x80u);
    m_st8(m, dst_buf + 0x7fu, 0u);
    if (__builtin_expect(dst_buf != 0x039d4e28u, 1)) {
        m_st8(m, dst_buf, null_ch);
    }
    m_st8(m, sp_va + 0x98u, 1u);

    // 1st virtual call: src_obj->assureTerminationImpl_() (0x01043f24)
    t16_assure_termination(c, m, src_obj64, fn18, 0x01043f28ull);

    uint64_t src_cstr_copy64 = m_ld64(m, src_obj + 0x08u);
    if (__builtin_expect(src_cstr_copy64 != (uint64_t)dst_buf, 1)) {
        // 2nd virtual call: src_obj->assureTerminationImpl_() (0x01043f40)
        uint32_t src_vtbl2 = m_ldp32(m, src_obj);
        uint64_t fn18_2    = m_ld64(m, src_vtbl2 + 0x18u);
        t16_assure_termination(c, m, src_obj64, fn18_2, 0x01043f44ull);

        uint32_t src_scan = m_ldp32(m, src_obj + 0x08u);
        uint8_t  nul2     = m_ld8(m, m_ldp32(m, 0x042d0660u));
        const uint8_t *p  = m + src_scan;

        // Exact bounded scan matching 0x01043f58..0x01043fb4:
        // scans indices 0..0x80000 inclusive (524289 bytes); clamps [0x80..0x80000] to 0x7f;
        // if not found in 0..0x80000, copy_len = 0.
        uint32_t copy_len = 0u;
        uint32_t i = 0u;
        for (; i < 0x80u; i++) {
            if (p[i] == nul2) {
                copy_len = i;
                break;
            }
        }
        if (__builtin_expect(i == 0x80u, 0)) {
            const uint8_t *hit = (const uint8_t *)memchr(p + 0x80u, (int)nul2, 0x80001u - 0x80u);
            copy_len = (hit != NULL) ? 0x7fu : 0u;
        }
        if (copy_len != 0u) {
            memcpy(m + dst_buf, m + (uint32_t)src_cstr_copy64, copy_len);
        }
        m_st8(m, dst_buf + copy_len, nul2);
    }

    // 0x01043fcc..0x01043ff0: compute [sp + 0x98] bool flag (inlined 0x01032310)
    uint8_t flag_val;
    if (m_ld8(m, self + 0x936u) != 0u &&
        ((m_ld32(m, m_ldp32(m, self + 0x48u) + 0x248u) >> 7) & 1u) != 0u) {
        flag_val = 0u;
    } else {
        flag_val = (uint8_t)(m_ld8(m, self + 0x898u) ^ 1u);
    }
    m_st8(m, sp_va + 0x98u, flag_val);

    // 0x01043ff4..0x01043ffc: inlined 0x02664c70 + 0x02660ff0 early-exit check
    model64 = m_ld64(m, self + 0x890u);
    model   = (uint32_t)model64;
    m_a6    = m_ld8(m, model + 0xa6u);
    m_ac    = m_ld8(m, model + 0xacu);
    if (m_a6 != 0u && m_ac == 0u) {
        if (m_ld8(m, model + 0x2b8u) != 0u) {
            m_st8(m, model + 0x2b8u, 0u);
            c->x[0] = model64 + 0xb8ull;
            c->x[1] = 0ull;
            t16_call_02668d20(c);
        }
        c->x[0] = model64;
        c->x[1] = (uint64_t)sp_va;
        t16_call_02660ff0(c);
    }

    // 0x01044000: clear [this + 0x898] = 0 and restore guest stack pointer
    m_st8(m, self + 0x898u, 0u);
    c->sp = saved_sp;
}

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t16_misc_table[] = {
    { 0x02b59f70u, hle_game_02b59f70, "game_02b59f70_ui2d_TextBox_GetTextDrawRect" },
    { 0x01043e50u, hle_game_01043e50, "game_01043e50_ModelComponent_calcPhase2" },
};

const uint32_t g_game_hot_hle_t16_misc_count = (uint32_t)(
    sizeof(g_game_hot_hle_t16_misc_table) / sizeof(g_game_hot_hle_t16_misc_table[0]));

const GameHotHleEntry *game_hot_hle_t16_misc_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t16_misc_count;
    }
    return g_game_hot_hle_t16_misc_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t16_misc_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t16_misc_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t16_misc_table[i].guest_pc,
                     g_game_hot_hle_t16_misc_table[i].fn,
                     g_game_hot_hle_t16_misc_table[i].name);
    }
}
#endif
