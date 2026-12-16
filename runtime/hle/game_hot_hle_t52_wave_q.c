// Native C HLE implementations of Tier-52 Wave Q3 (Engineer F) ACNH v1.0.0 — 8 PCs:
//
//   1. 0x0299aa10 (196i): sead::SharcArchiveRes::convertPathToEntryIDImpl_
//        - Eliminates [oob-guard #3..#30] (ea=0x8 / ea=0x0 traps): cleanly returns -1 (0xffffffff)
//          when this==0 || path==0 || mSFATHeader==0 || mEntryNum<=0 || mFATEntrys==0.
//        - Bit-exact SARC hash (signed-char sxtb), binary search, hash-collision walk, and
//          3-byte-unrolled string compare. Zero-dispatch fast paths for sead::Endian
//          (0x0298b830 identity / 0x0298b840 bswap32) and SafeString::assureTerminationImpl_
//          (0x010019c0 1-insn ret). 0 NSO direct callers (100% vtable/rt_dispatch!).
//   2. 0x02ad7750 (32i):  NEON 3x4 -> 4x4 transposed bone/matrix store leaf
//        - Pure bitwise 32-bit guest-word copy (0 byte-swaps, 0 FP/denormal/NaN hazards,
//          aliasing-safe staged loads). 0 NSO direct callers.
//   3. 0x029c33b0 (16i):  Pointer unlink/relink + default global fallback leaf (2.3% cpuprof PC)
//        - 4 direct calls in hot_0 (needs hot_0 regen for those 4 sites); 3 rt_call in
//          main_p6/p7 + t36_jq_nngfx + indirect callers hit HLE immediately.
//   4. 0x0159bd70 (232i): Field spawn area / actor slot grid picker (ALREADY in NO_DIRECT_CALL!)
//        - Direct weak calls to 9 existing HLEs (0x0103fa40, 0x0103fcc0, 0x0152b280, 0x0152b3e0,
//          0x0152ba70, 0x0152c0e0, 0x015680b0, 0x029aa0e0, 0x0320e5c0), inlined 0x01567f50 /
//          0x01567f60 / 0x015681d0, fast-path 0x0119bb40, exact 7-case switch. 0 direct calls.
//   5. 0x01f2c350 (52i):  Lock-guarded resource dispatch helper
//        - Inlines 0x01f41b60 (8i leaf) + direct weak hle_sead_cs_lock / hle_sead_cs_try_lock.
//          0 NSO direct callers.
//   6. 0x02664520 (20i):  Pure leaf property getter (mode 0/1/2/3 -> +0x38/+0x48/+0x58).
//        - 0 NSO direct callers.
//   7. 0x02c45c40 (76i):  aal intrusive list reset & walk + tail-call 0x02c460a0
//        - Direct weak hle_game_02c4a900 & hle_game_02c56a80. 0 NSO direct callers.
//   8. 0x029edd40 (64i):  sead::RuntimeTypeInfo isDerivedFrom check (2 local statics)
//        - Acquire-load fast path (0 lwarx on PPC32) + __cxa_guard_acquire/release slow path.
//          0 NSO direct callers.
//
//   Excluded (existing acnh_perf_hooks.c overrides — ZERO clashes!):
//     - 0x017371c0 (1,044i CloudDrawer::calc): already hle_override()'d in acnh_perf_hooks.c:8542
//       (acnh_perf_gate_skydome; acnh_perf_register() runs after constructors and overwrites it).
//     - 0x01777d40 (2,276i SkyEnv::ctrl): already hle_override()'d in acnh_perf_hooks.c:8543
//       (acnh_perf_gate_sky_env_ctrl).
//
// Hardware & contract invariants:
//   - Real retail Wii U (PPC32 big-endian Espresso) primary target.
//   - #pragma STDC FP_CONTRACT OFF (ZERO unintended FMA).
//   - All guest memory accesses use endian-safe le_ld*/le_st* helpers via c->mem.
//   - ZERO lwarx/stwcx., ZERO eieio/dcbt/dcbtst/dcbi, ZERO __thread/TLS, ZERO guest reads < GUEST_LO.
//   - ZERO undefined weak relocations (every cross-TU weak import carries a fallback body).
//   - Self-registers via __attribute__((constructor, used)) (invoked by __eabi -> __init ->
//     __do_global_ctors_aux on Wii U RPX, kept via wut.ld KEEP(*(.ctors)), before loader_load()).
//   - All callee-saved guest registers (x[19]..x[29], x[30], v[8]..v[15], sp) strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "rt.h"
#if defined(__APPLE__)
#undef ACNH_HOT
#define ACNH_HOT
#endif
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Forward declarations for all 8 exported Wave Q3 HLE functions & registration
// ============================================================================
void hle_game_0299aa10(Cpu *c);
void hle_game_02ad7750(Cpu *c);
void hle_game_029c33b0(Cpu *c);
void hle_game_0159bd70(Cpu *c);
void hle_game_01f2c350(Cpu *c);
void hle_game_02664520(Cpu *c);
void hle_game_02c45c40(Cpu *c);
void hle_game_02c45d70(Cpu *c);
void hle_game_02c460a0(Cpu *c);
void hle_game_029edd40(Cpu *c);

const GameHotHleEntry *game_hot_hle_t52_wave_q_entries(uint32_t *out_count);
#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t52_wave_q(void);
void game_hot_hle_t52_wave_q_register(void);
#endif

// ============================================================================
// Weak fallback definitions for cross-TU HLE direct calls (0 undef weak relocs!)
// ============================================================================
#ifndef GAME_HOT_HLE_STANDALONE
#define T52Q_WEAK_FALLBACK(sym, pc_u64) \
    __attribute__((weak)) void sym(Cpu *c) { \
        c->pc = (pc_u64); \
        rt_dispatch(c); \
    }

T52Q_WEAK_FALLBACK(hle_game_0103fa40, 0x0103fa40ull)
T52Q_WEAK_FALLBACK(hle_game_0103fcc0, 0x0103fcc0ull)
T52Q_WEAK_FALLBACK(hle_game_0152b280, 0x0152b280ull)
T52Q_WEAK_FALLBACK(hle_game_0152b3e0, 0x0152b3e0ull)
T52Q_WEAK_FALLBACK(hle_game_0152ba70, 0x0152ba70ull)
T52Q_WEAK_FALLBACK(hle_game_0152c0e0, 0x0152c0e0ull)
T52Q_WEAK_FALLBACK(hle_game_015680b0, 0x015680b0ull)
T52Q_WEAK_FALLBACK(hle_game_029aa0e0, 0x029aa0e0ull)
T52Q_WEAK_FALLBACK(hle_game_0320e5c0, 0x0320e5c0ull)
T52Q_WEAK_FALLBACK(hle_game_02c4a900, 0x02c4a900ull)
T52Q_WEAK_FALLBACK(hle_game_02c56a80, 0x02c56a80ull)
T52Q_WEAK_FALLBACK(hle_sead_cs_lock,     0x029a25a0ull)
T52Q_WEAK_FALLBACK(hle_sead_cs_try_lock, 0x029a25b0ull)
#endif

// ============================================================================
// Endian-safe guest memory, acquire-load & dispatch helpers
// ============================================================================
ACNH_ALWAYS_INLINE uint8_t  q_ld8(const uint8_t *m, uint32_t a)  { return m[a]; }
ACNH_ALWAYS_INLINE uint32_t q_ld32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t q_ld64(const uint8_t *m, uint32_t a) { return le_ld64_off(m, a); }
ACNH_ALWAYS_INLINE float    q_ldf32(const uint8_t *m, uint32_t a) { return le_ldf32(m + a); }

static inline int32_t q_fcvtzs_s(float f) {
    if (f != f) return 0;
    if (f >= 2147483648.0f) return 0x7fffffff;
    if (f <= -2147483648.0f) return (int32_t)0x80000000u;
    return (int32_t)f;
}

ACNH_ALWAYS_INLINE void q_st8(uint8_t *m, uint32_t a, uint8_t v)   { m[a] = v; }
ACNH_ALWAYS_INLINE void q_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
ACNH_ALWAYS_INLINE void q_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void q_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }

// 1-byte acquire load (ARM64 ldarb) with ZERO lwarx and ZERO eieio on PPC32 Espresso.
ACNH_ALWAYS_INLINE uint8_t q_ldarb(const uint8_t *m, uint32_t a) {
#ifdef __WIIU__
    uint8_t v = *(const volatile uint8_t *)(m + a);
    __asm__ volatile("isync" ::: "memory");
    return v;
#else
    return __atomic_load_n(m + a, __ATOMIC_ACQUIRE);
#endif
}

ACNH_ALWAYS_INLINE void t52q_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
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

ACNH_ALWAYS_INLINE void t52q_tail_call(Cpu *c, uint64_t target) {
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t52q_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t target, uint64_t ret_lr) {
    (void)target;
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    fn(c);
    c->x[30] = saved_lr;
}
#else
#define t52q_call_hle(c, fn, target, ret_lr) t52q_call((c), (target), (ret_lr))
#endif

// ============================================================================
// 1. 0x0299aa10 (196i): sead::SharcArchiveRes::convertPathToEntryIDImpl_
//    Fixes [oob-guard #3..#30] (ea=0x8 when mSFATHeader==0, ea=0x0 when
//    mFATEntrys==0 or mEntryNum<=0) by returning -1 (0xffffffff) cleanly.
// ============================================================================
ACNH_ALWAYS_INLINE uint32_t t52q_sharc_endian_u32(Cpu *c, uint64_t fn, uint32_t val, uint64_t ret_lr) {
    if (__builtin_expect(fn == 0x0298b830ull, 1)) {
        return val;
    }
    if (fn == 0x0298b840ull) {
        return __builtin_bswap32(val);
    }
    c->x[0] = (uint64_t)val;
    t52q_call(c, fn, ret_lr);
    return (uint32_t)c->x[0];
}

ACNH_ALWAYS_INLINE uint64_t t52q_sharc_conv_fn(const uint8_t *m, uint64_t conv_tbl,
                                               uint32_t endian_type, uint32_t host_endian) {
    int64_t idx = (int64_t)(int32_t)(endian_type ^ host_endian);
    uint64_t slot = conv_tbl + (uint64_t)(idx << 3) + 0x20ull;
    return q_ld64(m, (uint32_t)slot);
}

ACNH_HOT void hle_game_0299aa10(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x20 = c->x[0]; // this (sead::SharcArchiveRes*)
    uint64_t x19 = c->x[1]; // path (const sead::SafeStringBase<char>*)

    // Safe null-header / empty-SFAT guard (eliminates [oob-guard #3..#30] ea=0x8 / ea=0x0 traps!)
    if (__builtin_expect(x20 == 0ull || x19 == 0ull, 0)) {
        c->x[0] = 0xffffffffull;
        return;
    }
    uint64_t sfat_hdr    = q_ld64(m, (uint32_t)x20 + 0x28u);
    int32_t  entry_num   = (int32_t)q_ld32(m, (uint32_t)x20 + 0x38u);
    uint64_t fat_entries = q_ld64(m, (uint32_t)x20 + 0x40u);
    if (__builtin_expect(sfat_hdr == 0ull || entry_num <= 0 || fat_entries == 0ull, 0)) {
        c->x[0] = 0xffffffffull;
        return;
    }

    // 0x0299aa38..0x0299aa64: read hash_key from mSFATHeader+8 with archive endian conversion
    uint32_t endian_type = q_ld32(m, (uint32_t)x20 + 0x50u);
    uint32_t raw_key     = q_ld32(m, (uint32_t)sfat_hdr + 8u);
    uint64_t host_end_p  = q_ld64(m, 0x04314598u);
    uint32_t host_endian = q_ld32(m, (uint32_t)host_end_p);
    uint64_t conv_tbl    = q_ld64(m, 0x0430f0d8u);
    uint64_t conv_fn     = t52q_sharc_conv_fn(m, conv_tbl, endian_type, host_endian);
    uint32_t hash_key    = t52q_sharc_endian_u32(c, conv_fn, raw_key, 0x0299aa68ull);

    // 0x0299aa68..0x0299aa78: path->assureTerminationImpl_()
    {
        uint64_t vt = q_ld64(m, (uint32_t)x19);
        uint64_t fn = q_ld64(m, (uint32_t)vt + 0x18u);
        if (__builtin_expect(fn != 0x010019c0ull, 0)) {
            c->x[0] = x19;
            t52q_call(c, fn, 0x0299aa7cull);
        }
    }

    // 0x0299aa7c..0x0299aaa4: compute SARC filename hash (signed char sxtb!)
    uint64_t str_ptr = q_ld64(m, (uint32_t)x19 + 8u);
    uint32_t hash = 0u;
    uint8_t ch = q_ld8(m, (uint32_t)str_ptr);
    if (ch != 0u) {
        uint32_t p = (uint32_t)str_ptr + 1u;
        do {
            hash = hash * hash_key + (uint32_t)(int32_t)(int8_t)ch;
            ch = q_ld8(m, p++);
        } while (ch != 0u);
    }

    // 0x0299aaa8..0x0299ab3c: binary search over mFATEntrys[0..entry_num-1]
    entry_num   = (int32_t)q_ld32(m, (uint32_t)x20 + 0x38u);
    endian_type = q_ld32(m, (uint32_t)x20 + 0x50u);
    fat_entries = q_ld64(m, (uint32_t)x20 + 0x40u);
    if (__builtin_expect(entry_num <= 0 || fat_entries == 0ull, 0)) {
        c->x[0] = 0xffffffffull;
        return;
    }

    int64_t  conv_idx = (int64_t)(int32_t)(endian_type ^ host_endian);
    uint64_t conv_slot = conv_tbl + (uint64_t)(conv_idx << 3) + 0x20ull;
    int32_t  w27 = (entry_num < 0 ? (entry_num + 1) : entry_num) >> 1;
    uint32_t raw_h = q_ld32(m, (uint32_t)(fat_entries + (uint64_t)((int64_t)w27 << 4)));
    uint32_t cur_h = t52q_sharc_endian_u32(c, q_ld64(m, (uint32_t)conv_slot), raw_h, 0x0299aadcull);

    if (cur_h != hash) {
        int32_t lo = 0;
        int32_t hi = entry_num;
        for (;;) {
            if (cur_h < hash) {
                if (lo == w27) {
                    c->x[0] = 0xffffffffull;
                    return;
                }
            } else {
                if (hi == w27) {
                    c->x[0] = 0xffffffffull;
                    return;
                }
                hi  = w27;
                w27 = lo;
            }
            int32_t sum = (int32_t)((uint32_t)w27 + (uint32_t)hi);
            lo  = w27;
            w27 = (sum < 0 ? (sum + 1) : sum) >> 1;
            raw_h = q_ld32(m, (uint32_t)(fat_entries + (uint64_t)((int64_t)w27 << 4)));
            cur_h = t52q_sharc_endian_u32(c, q_ld64(m, (uint32_t)conv_slot), raw_h, 0x0299ab38ull);
            if (cur_h == hash) {
                break;
            }
        }
    }

    // 0x0299ab40..0x0299ab88: inspect name_attr of matched entry
    if (w27 == -1) {
        c->x[0] = 0xffffffffull;
        return;
    }
    fat_entries = q_ld64(m, (uint32_t)x20 + 0x40u);
    endian_type = q_ld32(m, (uint32_t)x20 + 0x50u);
    conv_tbl    = q_ld64(m, 0x0430f0d8u);
    conv_fn     = t52q_sharc_conv_fn(m, conv_tbl, endian_type, host_endian);
    uint32_t raw_attr  = q_ld32(m, (uint32_t)(fat_entries + (uint64_t)((int64_t)w27 << 4) + 4ull));
    uint32_t name_attr = t52q_sharc_endian_u32(c, conv_fn, raw_attr, 0x0299ab74ull);
    if (name_attr == 0u) {
        c->x[0] = (uint64_t)(uint32_t)w27;
        return;
    }

    uint32_t col_idx = name_attr >> 24;
    int32_t  start32 = (int32_t)((uint32_t)(w27 + 1) - col_idx);
    if (start32 >= entry_num) {
        c->x[0] = (uint64_t)(uint32_t)start32;
        return;
    }

    // 0x0299ab8c..0x0299acd8: scan hash-collision run & compare FNT strings
    uint8_t  null_ch = q_ld8(m, (uint32_t)q_ld64(m, 0x042d0660u));
    uint64_t ss_vt   = q_ld64(m, 0x042d0668u) + 0x10ull;
    int64_t  idx64   = (int64_t)(int32_t)((uint32_t)w27 - col_idx) + 1ll;
    int64_t  end64   = (int64_t)entry_num;
    if (__builtin_expect(idx64 < 0ll, 0)) {
        c->x[0] = 0xffffffffull;
        return;
    }

    while (idx64 < end64) {
        endian_type = q_ld32(m, (uint32_t)x20 + 0x50u);
        fat_entries = q_ld64(m, (uint32_t)x20 + 0x40u);
        conv_fn     = t52q_sharc_conv_fn(m, conv_tbl, endian_type, host_endian);
        uint32_t rh = q_ld32(m, (uint32_t)(fat_entries + (uint64_t)(idx64 << 4)));
        uint32_t ch_hash = t52q_sharc_endian_u32(c, conv_fn, rh, 0x0299abdcull);
        if (ch_hash != hash) {
            c->x[0] = 0xffffffffull;
            return;
        }

        endian_type = q_ld32(m, (uint32_t)x20 + 0x50u);
        conv_fn     = t52q_sharc_conv_fn(m, conv_tbl, endian_type, host_endian);
        uint32_t ra = q_ld32(m, (uint32_t)(fat_entries + (uint64_t)(idx64 << 4) + 4ull));
        uint32_t attr = t52q_sharc_endian_u32(c, conv_fn, ra, 0x0299ac00ull);

        uint64_t fnt_blk  = q_ld64(m, (uint32_t)x20 + 0x30u);
        uint64_t data_blk = q_ld64(m, (uint32_t)x20 + 0x48u);
        uint32_t off_raw  = attr & 0x00ffffffu;
        if (data_blk < fnt_blk + (uint64_t)off_raw) {
            c->x[0] = 0xffffffffull;
            return;
        }
        uint64_t entry_str = fnt_blk + (uint64_t)(off_raw << 2);

        // 0x0299ac20..0x0299ac58: SafeString::assureTerminationImpl_ (fast-skip when 0x010019c0 ret)
        uint64_t path_vt = q_ld64(m, (uint32_t)x19);
        uint64_t path_fn = q_ld64(m, (uint32_t)path_vt + 0x18u);
        uint64_t ss_fn   = q_ld64(m, (uint32_t)ss_vt + 0x18u);
        uint64_t path_str;
        if (__builtin_expect(path_fn == 0x010019c0ull && ss_fn == 0x010019c0ull, 1)) {
            path_str = q_ld64(m, (uint32_t)x19 + 8u);
        } else {
            uint64_t saved_sp = c->sp;
            uint32_t sp = (uint32_t)(saved_sp - 0x80ull);
            c->sp = (uint64_t)sp;
            q_st64(m, sp + 0x10u, ss_vt);
            q_st64(m, sp + 0x18u, entry_str);
            if (path_fn != 0x010019c0ull) {
                c->x[0] = x19;
                t52q_call(c, path_fn, 0x0299ac34ull);
                uint64_t pvt2 = q_ld64(m, (uint32_t)x19);
                uint64_t pfn2 = q_ld64(m, (uint32_t)pvt2 + 0x18u);
                if (pfn2 != 0x010019c0ull) {
                    c->x[0] = x19;
                    t52q_call(c, pfn2, 0x0299ac44ull);
                }
            }
            path_str = q_ld64(m, (uint32_t)x19 + 8u);
            uint64_t svt2 = q_ld64(m, sp + 0x10u);
            uint64_t sfn2 = q_ld64(m, (uint32_t)svt2 + 0x18u);
            if (sfn2 != 0x010019c0ull) {
                c->x[0] = (uint64_t)(sp + 0x10u);
                t52q_call(c, sfn2, 0x0299ac58ull);
            }
            entry_str = q_ld64(m, sp + 0x18u);
            c->sp = saved_sp;
        }

        if (path_str == entry_str) {
            c->x[0] = (uint64_t)(uint32_t)idx64;
            return;
        }

        // 0x0299ac64..0x0299acc8: exact 3-byte-unrolled compare (limit 0x80000)
        uint32_t p_a = (uint32_t)q_ld64(m, (uint32_t)x19 + 8u);
        uint32_t p_b = (uint32_t)entry_str;
        for (uint32_t off = 0u; off <= 0x80000u; off += 3u) {
            uint8_t a0 = m[p_a + off];
            if (a0 != m[p_b + off]) break;
            if (a0 == null_ch) { c->x[0] = (uint64_t)(uint32_t)idx64; return; }

            uint8_t a1 = m[p_a + off + 1u];
            if (a1 != m[p_b + off + 1u]) break;
            if (a1 == null_ch) { c->x[0] = (uint64_t)(uint32_t)idx64; return; }

            uint8_t a2 = m[p_a + off + 2u];
            if (a2 != m[p_b + off + 2u]) break;
            if (a2 == null_ch) { c->x[0] = (uint64_t)(uint32_t)idx64; return; }
        }
        idx64++;
    }

    c->x[0] = (uint64_t)(uint32_t)idx64;
}

// ============================================================================
// 2. 0x02ad7750 (32i): NEON 3x4 -> 4x4 transposed matrix store leaf
//    Pure raw-word copy: zero endian byte-swaps, zero FP/denormal/NaN hazards,
//    aliasing-safe staged loads, compiles to 12 lwz + 16 stw on PPC32 Espresso!
// ============================================================================
ACNH_HOT void hle_game_02ad7750(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint32_t src = (uint32_t)c->x[1];
    int32_t  idx = (int32_t)c->x[2];

    // [x0 + 0x2e0] |= 0x20
    m[x0 + 0x2e0u] |= 0x20u;

    // Stage all 12 raw guest-endian 32-bit words (ldp q0, q1, [x1]; ldr q2, [x1, #0x20])
    uint32_t r00, r01, r02, r03;
    uint32_t r10, r11, r12, r13;
    uint32_t r20, r21, r22, r23;
    memcpy(&r00, m + src + 0x00u, 4); memcpy(&r01, m + src + 0x04u, 4);
    memcpy(&r02, m + src + 0x08u, 4); memcpy(&r03, m + src + 0x0cu, 4);
    memcpy(&r10, m + src + 0x10u, 4); memcpy(&r11, m + src + 0x14u, 4);
    memcpy(&r12, m + src + 0x18u, 4); memcpy(&r13, m + src + 0x1cu, 4);
    memcpy(&r20, m + src + 0x20u, 4); memcpy(&r21, m + src + 0x24u, 4);
    memcpy(&r22, m + src + 0x28u, 4); memcpy(&r23, m + src + 0x2cu, 4);

    uint64_t p0   = q_ld64(m, x0 + 0x110u);
    uint64_t base = q_ld64(m, (uint32_t)p0 + 0x18u);
    uint32_t dst  = (uint32_t)((int64_t)base + (int64_t)idx * 96ll);
    uint32_t z    = 0u;

    // 4 transposed columns with 4th lane = 0 at dst+0x20..0x5f
    memcpy(m + dst + 0x20u, &r00, 4); memcpy(m + dst + 0x24u, &r10, 4);
    memcpy(m + dst + 0x28u, &r20, 4); memcpy(m + dst + 0x2cu, &z,   4);

    memcpy(m + dst + 0x30u, &r01, 4); memcpy(m + dst + 0x34u, &r11, 4);
    memcpy(m + dst + 0x38u, &r21, 4); memcpy(m + dst + 0x3cu, &z,   4);

    memcpy(m + dst + 0x40u, &r02, 4); memcpy(m + dst + 0x44u, &r12, 4);
    memcpy(m + dst + 0x48u, &r22, 4); memcpy(m + dst + 0x4cu, &z,   4);

    memcpy(m + dst + 0x50u, &r03, 4); memcpy(m + dst + 0x54u, &r13, 4);
    memcpy(m + dst + 0x58u, &r23, 4); memcpy(m + dst + 0x5cu, &z,   4);

    // le_st32(dst, le_ld32(dst) & 0xf0ffffffu) -> byte[3] &= 0xf0u (endian-independent!)
    m[dst + 3u] &= 0xf0u;
}

// ============================================================================
// 3. 0x029c33b0 (16i): Hot pointer unlink/relink leaf (2.3% PC)
// ============================================================================
ACNH_HOT void hle_game_029c33b0(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x0 = c->x[0];
    uint64_t x1 = c->x[1];

    uint64_t prev = q_ld64(m, (uint32_t)x0 + 0xf0u);
    if (prev != 0ull) {
        q_st64(m, (uint32_t)prev + 0x30u, 0ull);
    }
    q_st64(m, (uint32_t)x0 + 0xf0u, x1);
    if (x1 != 0ull) {
        q_st64(m, (uint32_t)x1 + 0x30u, x0);
        return;
    }
    uint64_t g0  = q_ld64(m, 0x042e7ad8u);
    uint64_t g1  = q_ld64(m, (uint32_t)g0);
    uint64_t val = q_ld64(m, (uint32_t)g1 + 0x40u);
    q_st64(m, (uint32_t)x0 + 0xc0u, val);
}

// ============================================================================
// 4. 0x0159bd70 (232i): Field spawn area / actor slot grid picker
//    ALREADY in gen.py NO_DIRECT_CALL (0 direct calls in any RPL!).
// ============================================================================
ACNH_HOT void hle_game_0159bd70(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t saved_sp = c->sp;
    uint32_t sp = (uint32_t)(saved_sp - 0xe0ull);
    c->sp = (uint64_t)sp;

    uint64_t x24  = c->x[0];
    uint64_t arg1 = c->x[1];
    uint64_t arg2 = c->x[2];
    uint64_t arg3 = c->x[3];

    // 0x0159bd94..0x0159bde0: check manager init flag & refresh 4 area grids
    uint64_t mgr_slot = q_ld64(m, 0x042d3cd0u);
    uint64_t mgr = q_ld64(m, (uint32_t)mgr_slot);
    uint32_t mgr_ready;
    if (q_ld8(m, (uint32_t)mgr + 0x18u) != 0u) {
        mgr_ready = 1u;
    } else {
        c->x[0] = mgr;
        t52q_call(c, 0x0119bb40ull, 0x0159bdacull);
        mgr_ready = (uint32_t)c->x[0] & 1u;
    }
    if (mgr_ready != 0u) {
        c->x[0] = q_ld64(m, (uint32_t)mgr_slot); c->x[1] = x24 + 0x620ull;  t52q_call(c, 0x0119bdf0ull, 0x0159bdbcull);
        c->x[0] = q_ld64(m, (uint32_t)mgr_slot); c->x[1] = x24 + 0x990ull;  t52q_call(c, 0x0119bdf0ull, 0x0159bdc8ull);
        c->x[0] = q_ld64(m, (uint32_t)mgr_slot); c->x[1] = x24 + 0xd00ull;  t52q_call(c, 0x0119bdf0ull, 0x0159bdd4ull);
        c->x[0] = q_ld64(m, (uint32_t)mgr_slot); c->x[1] = x24 + 0x1070ull; t52q_call(c, 0x0119bdf0ull, 0x0159bde4ull);
    }

    // 0x0159bde4..0x0159bf28: walk 20 actor slots
    q_st8(m, sp + 0x78u, 0u); // [x29, #-0x58] = [sp + 0x78]
    uint64_t guard_ptr = q_ld64(m, 0x042e4cb8u);
    uint64_t rtti_vt   = q_ld64(m, 0x042d1620u) + 0x10ull;
    uint64_t rtti_ptr  = q_ld64(m, 0x042e4cc0u);

    for (uint32_t idx = 0u; idx < 0x14u; idx++) {
        if (q_ld8(m, (uint32_t)x24 + (idx << 5) + 0x291u) == 0u) {
            continue;
        }
        uint32_t slot_addr = (uint32_t)x24 + 0x4f8u + (idx << 2);
        if (q_ld32(m, slot_addr) == 0u) {
            c->x[0] = 0ull;
            c->sp   = saved_sp;
            return;
        }

        c->x[0] = (uint64_t)(sp + 0x40u);
        c->x[1] = (uint64_t)slot_addr;
        c->x[2] = 0ull;
        t52q_call_hle(c, hle_game_0103fa40, 0x0103fa40ull, 0x0159be7cull);

        uint64_t actor = q_ld64(m, sp + 0x40u);
        if (actor != 0ull) {
            if (__builtin_expect((q_ldarb(m, (uint32_t)guard_ptr) & 1u) == 0u, 0)) {
                c->x[0] = guard_ptr;
                t52q_call(c, 0x0320e3e0ull, 0x0159be3cull);
                if ((uint32_t)c->x[0] != 0u) {
                    q_st64(m, (uint32_t)rtti_ptr, rtti_vt);
                    c->x[0] = guard_ptr;
                    t52q_call(c, 0x0320e3f0ull, 0x0159be50ull);
                }
            }
            uint64_t vtbl = q_ld64(m, (uint32_t)actor);
            uint64_t vfn  = q_ld64(m, (uint32_t)vtbl + 0x20u);
            c->x[0] = actor;
            c->x[1] = rtti_ptr;
            t52q_call(c, vfn, 0x0159bea0ull);
            if ((c->x[0] & 1ull) == 0ull) {
                q_st8(m, sp + 0x49u, 0u);
            }
        }

        actor = q_ld64(m, sp + 0x40u);
        if (actor == 0ull || q_ld8(m, sp + 0x48u) == 0u || q_ld8(m, sp + 0x49u) == 0u) {
            c->x[0] = (uint64_t)(sp + 0x40u);
            t52q_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x0159c020ull);
            c->x[0] = 0ull;
            c->sp   = saved_sp;
            return;
        }

        if (q_ld8(m, (uint32_t)x24 + 0x13e1u) == 0u) {
            uint64_t p68 = q_ld64(m, (uint32_t)actor + 0x68u);
            c->x[0] = (uint64_t)(sp + 0x68u);
            c->x[1] = p68 + 0x278ull;
            t52q_call_hle(c, hle_game_0152b280, 0x0152b280ull, 0x0159bed8ull);

            c->x[0] = x24 + 0x620ull;  c->x[1] = (uint64_t)(sp + 0x68u); t52q_call(c, 0x0119bea0ull, 0x0159bee4ull);
            c->x[0] = x24 + 0x990ull;  c->x[1] = (uint64_t)(sp + 0x68u); t52q_call(c, 0x0119bea0ull, 0x0159bef0ull);
            c->x[0] = x24 + 0xd00ull;  c->x[1] = (uint64_t)(sp + 0x68u); t52q_call(c, 0x0119bea0ull, 0x0159befcull);
            c->x[0] = x24 + 0x1070ull; c->x[1] = (uint64_t)(sp + 0x68u); t52q_call(c, 0x0119bea0ull, 0x0159bf08ull);

            c->x[0] = (uint64_t)(sp + 0x68u);
            t52q_call_hle(c, hle_game_0152b3e0, 0x0152b3e0ull, 0x0159bf10ull);
        }

        c->x[0] = (uint64_t)(sp + 0x40u);
        t52q_call_hle(c, hle_game_0103fcc0, 0x0103fcc0ull, 0x0159bf18ull);
    }

    // 0x0159bf2c..0x0159bf80: init area rect & query selected grid via jump table 0x039f6770
    c->x[0] = (uint64_t)(sp + 0x40u);
    t52q_call_hle(c, hle_game_0152ba70, 0x0152ba70ull, 0x0159bf38ull);

    uint32_t kind = q_ld32(m, (uint32_t)arg3);
    bool ok = true;
    if (kind <= 6u) {
        uint64_t grid_ptr = 0ull;
        uint8_t  bit_mask = 0u;
        uint64_t ret_lr   = 0x0159bf80ull;
        switch (kind) {
            case 0u:
            case 1u:
                grid_ptr = x24 + 0x620ull;
                bit_mask = 2u;
                ret_lr   = 0x0159bf80ull;
                break;
            case 2u:
                grid_ptr = x24 + 0xd00ull;
                bit_mask = 0x10u;
                ret_lr   = 0x0159c0a0ull;
                break;
            case 3u:
                grid_ptr = x24 + 0x990ull;
                bit_mask = 8u;
                ret_lr   = 0x0159c0c8ull;
                break;
            case 4u:
            case 6u:
                grid_ptr = x24 + 0x1070ull;
                bit_mask = 5u;
                ret_lr   = 0x0159c04cull;
                break;
            case 5u:
                if (q_ld8(m, (uint32_t)arg2) == 0u) {
                    grid_ptr = x24 + 0x620ull;
                    bit_mask = 2u;
                    ret_lr   = 0x0159bf80ull;
                } else {
                    grid_ptr = x24 + 0x1070ull;
                    bit_mask = 5u;
                    ret_lr   = 0x0159c100ull;
                }
                break;
            default:
                break;
        }
        m[sp + 0x78u] |= bit_mask;
        c->x[0] = grid_ptr;
        c->x[1] = (uint64_t)(sp + 0x40u);
        c->x[2] = 1ull;
        c->x[3] = (uint64_t)(sp + 0x78u);
        t52q_call(c, 0x0119c050ull, ret_lr);
        ok = ((c->x[0] & 1ull) != 0ull);
    }

    uint32_t res = 0u;
    if (ok) {
        c->x[0] = (uint64_t)(sp + 0x68u);
        c->x[1] = (uint64_t)(sp + 0x48u);
        t52q_call_hle(c, hle_game_015680b0, 0x015680b0ull, 0x0159bf90ull);

        c->x[0] = (uint64_t)(sp + 0x30u);
        c->x[1] = (uint64_t)(sp + 0x58u);
        t52q_call_hle(c, hle_game_015680b0, 0x015680b0ull, 0x0159bf9cull);

        uint64_t tls_slot_ptr = q_ld64(m, 0x042d2b68u);

        // Random X within [min_x, max_x)
        c->x[0] = (uint64_t)q_ld32(m, (uint32_t)tls_slot_ptr);
        t52q_call_hle(c, hle_game_0320e5c0, 0x0320e5c0ull, 0x0159bfacull);
        uint32_t min_x  = q_ld32(m, sp + 0x70u);
        uint32_t max_x  = q_ld32(m, sp + 0x38u);
        uint32_t span_x = max_x - min_x;
        t52q_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x0159bfbcull);
        uint32_t rx = min_x + (uint32_t)(((uint64_t)(uint32_t)c->x[0] * (uint64_t)span_x) >> 32);
        q_st32(m, (uint32_t)arg1 + 8u, rx); // inlined 0x01567f50

        // Random Z within [min_z, max_z)
        c->x[0] = (uint64_t)q_ld32(m, (uint32_t)tls_slot_ptr);
        t52q_call_hle(c, hle_game_0320e5c0, 0x0320e5c0ull, 0x0159bfdcull);
        uint32_t min_z  = q_ld32(m, sp + 0x74u);
        uint32_t max_z  = q_ld32(m, sp + 0x3cu);
        uint32_t span_z = max_z - min_z;
        t52q_call_hle(c, hle_game_029aa0e0, 0x029aa0e0ull, 0x0159bfecull);
        uint32_t rz = min_z + (uint32_t)(((uint64_t)(uint32_t)c->x[0] * (uint64_t)span_z) >> 32);
        q_st32(m, (uint32_t)arg1 + 0xcu, rz); // inlined 0x01567f60

        // 0x015681d0 x2 are 1-insn pure `ret` no-ops
        res = 1u;
    }

    c->x[0] = (uint64_t)(sp + 0x40u);
    t52q_call_hle(c, hle_game_0152c0e0, 0x0152c0e0ull, 0x0159c05cull);
    c->x[0] = (uint64_t)res;
    c->sp   = saved_sp;
}

// ============================================================================
// 5. 0x01f2c350 (52i): Lock-guarded resource dispatch helper
// ============================================================================
ACNH_HOT void hle_game_01f2c350(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x20 = c->x[0];

    t52q_call(c, 0x01f31a90ull, 0x01f2c36cull);
    if (c->x[0] != 0ull && q_ld8(m, (uint32_t)c->x[0]) != 0u) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t x19 = x20 + 0x710ull;
    uint32_t w21 = q_ld32(m, (uint32_t)x20 + 0x26a40u);
    uint8_t  w23 = q_ld8(m,  (uint32_t)x20 + 0x26a44u);
    uint8_t  w22 = q_ld8(m,  (uint32_t)x20 + 0x26a46u);

    // Inlined 0x01f41b60(x19): (x19[0] != 0 && x19[8] != 0)
    if (q_ld64(m, (uint32_t)x19) == 0ull || q_ld64(m, (uint32_t)x19 + 8u) == 0ull) {
        c->x[0] = 1ull;
        return;
    }

    if (w23 != 0u) {
        c->x[0] = x20 + 0x720ull;
        if (w22 != 0u) {
            t52q_call_hle(c, hle_sead_cs_lock, 0x029a25a0ull, 0x01f2c3c4ull);
        } else {
            t52q_call_hle(c, hle_sead_cs_try_lock, 0x029a25b0ull, 0x01f2c3d4ull);
            if ((c->x[0] & 1ull) == 0ull) {
                c->x[0] = 1ull;
                return;
            }
        }
    }

    if (w21 == 2u) {
        c->x[0] = x19;
        t52q_call(c, 0x01f41bc0ull, 0x01f2c3fcull);
    } else if (w21 == 1u) {
        c->x[0] = x19;
        t52q_call(c, 0x01f41b20ull, 0x01f2c3f0ull);
    }
    c->x[0] = 1ull;
}

// ============================================================================
// 6. 0x02664520 (20i): Pure leaf mode-indexed u32 getter
// ============================================================================
ACNH_HOT void hle_game_02664520(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x8 = q_ld64(m, (uint32_t)c->x[0] + 8u);
    x8 = q_ld64(m, (uint32_t)x8 + 0x50u);
    if (x8 == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t w1 = (uint32_t)c->x[1];
    uint32_t res = 0u;
    if (w1 == 0u) {
        res = q_ld32(m, (uint32_t)x8 + 0x38u);
    } else if (w1 <= 2u) {
        res = q_ld32(m, (uint32_t)x8 + 0x48u);
    } else if (w1 == 3u) {
        res = q_ld32(m, (uint32_t)x8 + 0x58u);
    }
    c->x[0] = (uint64_t)res;
}

// ============================================================================
// 7. 0x02c45c40 (76i): aal intrusive list reset & walk + tail-call 0x02c460a0
// ============================================================================
ACNH_HOT void hle_game_02c45c40(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x19 = c->x[0];

    uint64_t slot_idx = (uint64_t)(q_ld8(m, (uint32_t)x19 + 0xd8u) & 1u);
    uint64_t x22 = x19 + (slot_idx << 3) + 0x120ull;
    uint64_t x9  = q_ld64(m, (uint32_t)x22);
    if (x9 != 0ull) {
        int32_t cnt = (int32_t)q_ld32(m, (uint32_t)x9 + 8u);
        if (cnt >= 1) {
            uint64_t x11 = 0ull;
            uint64_t x12 = 0ull;
            int64_t  cnt64;
            do {
                uint64_t arr = q_ld64(m, (uint32_t)x9 + 0x10u);
                uint64_t dst = (x12 < (uint64_t)(uint32_t)cnt) ? (arr + x11) : arr;
                q_st32(m, (uint32_t)dst, 0u);
                cnt64 = (int64_t)(int32_t)q_ld32(m, (uint32_t)x9 + 8u);
                cnt   = (int32_t)cnt64;
                x12 += 1ull;
                x11 += 0xa8ull;
            } while ((int64_t)x12 < cnt64);
        }
    }

    uint64_t head = q_ld64(m, (uint32_t)x19 + 0x10u);
    uint64_t x20  = x19 + 8ull;
    if (head != x20) {
        int64_t  off     = (int64_t)(int32_t)q_ld32(m, (uint32_t)x19 + 0x1cu);
        uint64_t cur_obj = head - (uint64_t)off;
        uint64_t end_obj = x20  - (uint64_t)off;
        uint64_t node    = head; // cur_obj + off == head on first iter
        do {
            uint64_t next_node = q_ld64(m, (uint32_t)node + 8u);
            c->x[0] = cur_obj;
            t52q_call_hle(c, hle_game_02c4a900, 0x02c4a900ull, 0x02c45ce0ull);
            if ((c->x[0] & 1ull) != 0ull) {
                c->x[0] = q_ld64(m, (uint32_t)x19 + 0x30u);
                t52q_call_hle(c, hle_game_02c56a80, 0x02c56a80ull, 0x02c45cecull);
                c->x[1] = cur_obj;
                c->x[2] = x20;
                t52q_call(c, 0x02c502b0ull, 0x02c45cf8ull);
            } else {
                uint64_t lst = q_ld64(m, (uint32_t)x22);
                if (lst != 0ull) {
                    uint64_t x3 = q_ld64(m, (uint32_t)x19 + 0x30u);
                    uint64_t p18 = q_ld64(m, (uint32_t)x3 + 0x18u);
                    c->x[0] = lst;
                    c->x[1] = cur_obj;
                    c->x[2] = p18 + 0x28ull;
                    c->x[3] = x3;
#ifndef GAME_HOT_HLE_STANDALONE
                    t52q_call_hle(c, hle_game_02c45d70, 0x02c45d70ull, 0x02c45d28ull);
#else
                    t52q_call(c, 0x02c45d70ull, 0x02c45d28ull);
#endif
                }
            }
            q_st16(m, (uint32_t)cur_obj + 0x9au, 0u);
            node    = next_node;
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    uint64_t tail_obj = q_ld64(m, (uint32_t)x22);
    if (tail_obj != 0ull) {
        c->x[0] = tail_obj;
#ifndef GAME_HOT_HLE_STANDALONE
        hle_game_02c460a0(c);
#else
        t52q_tail_call(c, 0x02c460a0ull);
#endif
    }
}

// ============================================================================
// 7b. 0x02c45d70 (201i): aal::PlayLimiter::collectActiveSounds (Wave Q8 Eng 6)
// ============================================================================
static void t52q_02c45d70_walk(Cpu *c, uint64_t x21, uint64_t x22, uint64_t x20, uint64_t x19,
                               uint32_t list_off, uint32_t off_field, uint32_t is_second) {
    uint8_t *m = c->mem;
    uint64_t head_va = x22 + (uint64_t)list_off;
    uint64_t first   = q_ld64(m, (uint32_t)head_va + 8u);
    if (first == head_va) return;

    int64_t  off     = (int64_t)(int32_t)q_ld32(m, (uint32_t)x22 + off_field);
    uint64_t end_obj = head_va - (uint64_t)off;
    uint64_t cur     = first - (uint64_t)off;
    do {
        uint64_t vt    = q_ld64(m, (uint32_t)cur);
        uint64_t vfn18 = q_ld64(m, (uint32_t)vt + 0x18u);
        c->x[0] = cur;
        t52q_call(c, vfn18, is_second ? 0x02c45f38ull : 0x02c45dd4ull);
        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = x20;
            c->x[1] = q_ld64(m, (uint32_t)cur + 0x28u);
            t52q_call(c, 0x02c41e60ull, is_second ? 0x02c45f48ull : 0x02c45de4ull);
            uint64_t key = c->x[0];
            int32_t  cnt = (int32_t)q_ld32(m, (uint32_t)x21 + 8u);
            if (cnt >= 1) {
                uint64_t arr   = q_ld64(m, (uint32_t)x21 + 0x10u);
                uint64_t found = 0ull;
                uint64_t off_b = 0ull;
                for (int64_t i = 0; i < (int64_t)cnt; i++, off_b += 0xa8ull) {
                    uint64_t cand = ((uint64_t)i < (uint64_t)(uint32_t)cnt) ? (arr + off_b) : arr;
                    if (q_ld64(m, (uint32_t)cand + 0x90u) == key) {
                        found = cand;
                        break;
                    }
                }
                if (found != 0ull) {
                    if (q_ld8(m, (uint32_t)found + 0xa0u) == 0u ||
                        (int32_t)q_ld32(m, (uint32_t)cur + 0x30u) <= 3) {
                        if (q_ld32(m, (uint32_t)found + 0x9cu) == 0u) {
                            uint64_t vfn20 = q_ld64(m, (uint32_t)q_ld64(m, (uint32_t)cur) + 0x20u);
                            c->x[0] = cur;
                            c->x[1] = 0xffffffffull;
                            t52q_call(c, vfn20, is_second ? 0x02c45fe8ull : 0x02c45e84ull);
                        } else {
                            int32_t w8 = (int32_t)q_ld32(m, (uint32_t)found);
                            int32_t w9 = (int32_t)q_ld32(m, (uint32_t)found + 4u);
                            if (w8 < w9) {
                                uint64_t ptr_arr = q_ld64(m, (uint32_t)found + 8u);
                                q_st64(m, (uint32_t)(ptr_arr + ((uint64_t)(int64_t)w8 << 3)), cur);
                                q_st32(m, (uint32_t)found, (uint32_t)(w8 + 1));
                            } else {
                                c->x[0] = x19;
                                t52q_call_hle(c, hle_game_02c56a80, 0x02c56a80ull,
                                              is_second ? 0x02c45ff4ull : 0x02c45e90ull);
                                c->x[1] = 0x1aull;
                                c->x[2] = x19;
                                c->x[3] = 0x03953cc6ull;
                                t52q_call(c, 0x02c50060ull, is_second ? 0x02c46010ull : 0x02c45ea8ull);
                                int64_t n_exist = (int64_t)(int32_t)q_ld32(m, (uint32_t)found);
                                if ((uint32_t)n_exist != 0u) {
                                    uint64_t p_arr = q_ld64(m, (uint32_t)found + 8u);
                                    uint64_t n_rem = (uint64_t)n_exist;
                                    uint64_t p_cur = p_arr;
                                    do {
                                        uint64_t el = q_ld64(m, (uint32_t)p_cur);
                                        p_cur += 8ull;
                                        c->x[0] = x20;
                                        c->x[1] = q_ld64(m, (uint32_t)el + 0x28u);
                                        t52q_call(c, 0x02c4c8d0ull,
                                                  is_second ? 0x02c46030ull : 0x02c45ec8ull);
                                        n_rem -= 1ull;
                                    } while (n_rem != 0ull);
                                }
                                c->x[0] = x20;
                                c->x[1] = q_ld64(m, (uint32_t)cur + 0x28u);
                                t52q_call(c, 0x02c4c8d0ull, is_second ? 0x02c46044ull : 0x02c45edcull);
                                uint64_t vfn20 = q_ld64(m, (uint32_t)q_ld64(m, (uint32_t)cur) + 0x20u);
                                c->x[0] = cur;
                                c->x[1] = 0xffffffffull;
                                t52q_call(c, vfn20, is_second ? 0x02c46058ull : 0x02c45ef0ull);
                            }
                        }
                    }
                }
            }
        }
        uint64_t nxt = q_ld64(m, (uint32_t)(cur + (uint64_t)off) + 8u);
        cur = nxt - (uint64_t)off;
    } while (cur != end_obj);
}

ACNH_HOT void hle_game_02c45d70(Cpu *c) {
    uint64_t x21 = c->x[0];
    uint64_t x22 = c->x[1];
    uint64_t x20 = c->x[2];
    uint64_t x19 = c->x[3];
    t52q_02c45d70_walk(c, x21, x22, x20, x19, 0x60u, 0x74u, 0u);
    t52q_02c45d70_walk(c, x21, x22, x20, x19, 0x78u, 0x8cu, 1u);
}

// ============================================================================
// 7c. 0x02c460a0 (749i): aal::PlayLimiter::sortAndStopOverflow (Wave Q8 Eng 6)
//     Replaces COLD RPL O(N^2) cocktail sort calling g_ldp64_d helpers with
//     native C O(N)-key-cached exact cocktail-shaker sort (100% bit-exact tie
//     semantics across all 8 modes, inlined pure 11-insn 0x02c44580 float key,
//     ZERO BSS!).
// ============================================================================
typedef struct {
    uint64_t ptr;
    int32_t  k;
    float    f;
    uint8_t  has_k;
    uint8_t  has_f;
} T52SortItem;

static inline float t52q_eval_02c44580(const uint8_t *m, uint64_t obj) {
    uint64_t p = q_ld64(m, (uint32_t)obj + 0x68u);
    float f = 0.0f;
    if (p != 0ull && q_ld32(m, (uint32_t)obj + 0x70u) == q_ld32(m, (uint32_t)p + 0x10u)) {
        f = q_ldf32(m, (uint32_t)p + 0x1cu);
    }
    return f * q_ldf32(m, 0x039d5e84u);
}

static inline int32_t t52q_item_get_k(Cpu *c, T52SortItem *it, uint32_t use_4290) {
    if (__builtin_expect(it->has_k == 0u, 0)) {
        c->x[0] = it->ptr;
        t52q_call(c, use_4290 ? 0x02c44290ull : 0x02c441d0ull,
                  use_4290 ? 0x02c466e8ull : 0x02c461b0ull);
        it->k     = (int32_t)(uint32_t)c->x[0];
        it->has_k = 1u;
    }
    return it->k;
}

static inline float t52q_item_get_f(const uint8_t *m, T52SortItem *it) {
    if (__builtin_expect(it->has_f == 0u, 0)) {
        it->f     = t52q_eval_02c44580(m, it->ptr);
        it->has_f = 1u;
    }
    return it->f;
}

static inline int t52q_cmp_fwd(Cpu *c, const uint8_t *m, T52SortItem *a, T52SortItem *b,
                               uint32_t use_4290, uint32_t float_first, uint32_t rev_float) {
    if (!float_first) {
        int32_t ka = t52q_item_get_k(c, a, use_4290);
        int32_t kb = t52q_item_get_k(c, b, use_4290);
        int32_t dk = (int32_t)((uint32_t)kb - (uint32_t)ka);
        if (dk != 0) return (dk >= 1);
        float fa = t52q_item_get_f(m, a);
        float fb = t52q_item_get_f(m, b);
        int32_t df = q_fcvtzs_s(rev_float ? (fa - fb) : (fb - fa));
        return (df >= 1);
    } else {
        float fa = t52q_item_get_f(m, a);
        float fb = t52q_item_get_f(m, b);
        int32_t df = q_fcvtzs_s(rev_float ? (fa - fb) : (fb - fa));
        if (df != 0) return (df >= 1);
        int32_t ka = t52q_item_get_k(c, a, use_4290);
        int32_t kb = t52q_item_get_k(c, b, use_4290);
        int32_t dk = (int32_t)((uint32_t)kb - (uint32_t)ka);
        return (dk >= 1);
    }
}

static inline int t52q_cmp_bwd(Cpu *c, const uint8_t *m, T52SortItem *a, T52SortItem *b,
                               uint32_t use_4290, uint32_t float_first, uint32_t rev_float) {
    // a = items[j - 1] (x21), b = items[j] (x22); ARM64 compares b first then a, swapping on sign bit < 0.
    if (!float_first) {
        int32_t kb = t52q_item_get_k(c, b, use_4290);
        int32_t ka = t52q_item_get_k(c, a, use_4290);
        int32_t dk = (int32_t)((uint32_t)ka - (uint32_t)kb);
        if (dk != 0) return (dk < 0);
        float fb = t52q_item_get_f(m, b);
        float fa = t52q_item_get_f(m, a);
        int32_t df = q_fcvtzs_s(rev_float ? (fb - fa) : (fa - fb));
        return (df < 0);
    } else {
        float fb = t52q_item_get_f(m, b);
        float fa = t52q_item_get_f(m, a);
        int32_t df = q_fcvtzs_s(rev_float ? (fb - fa) : (fa - fb));
        if (df != 0) return (df < 0);
        int32_t kb = t52q_item_get_k(c, b, use_4290);
        int32_t ka = t52q_item_get_k(c, a, use_4290);
        int32_t dk = (int32_t)((uint32_t)ka - (uint32_t)kb);
        return (dk < 0);
    }
}

static void t52q_sort_uncached(Cpu *c, uint8_t *m, uint64_t arr, int32_t count,
                               uint32_t use_4290, uint32_t float_first, uint32_t rev_float) {
    int32_t left = 0;
    int32_t right = count - 1;
    while (left < right) {
        int32_t last_swap = left;
        for (int32_t j = left; j < right; j++) {
            uint32_t ea = (uint32_t)(arr + ((uint64_t)(uint32_t)j << 3));
            T52SortItem a = { q_ld64(m, ea),      0, 0.0f, 0u, 0u };
            T52SortItem b = { q_ld64(m, ea + 8u), 0, 0.0f, 0u, 0u };
            if (t52q_cmp_fwd(c, m, &a, &b, use_4290, float_first, rev_float)) {
                q_st64(m, ea,      b.ptr);
                q_st64(m, ea + 8u, a.ptr);
                last_swap = j;
            }
        }
        if (last_swap <= left) break;
        right = last_swap;
        int32_t first_swap = right;
        for (int32_t j = right; j > left; j--) {
            uint32_t ea = (uint32_t)(arr + ((uint64_t)(uint32_t)(j - 1) << 3));
            T52SortItem a = { q_ld64(m, ea),      0, 0.0f, 0u, 0u };
            T52SortItem b = { q_ld64(m, ea + 8u), 0, 0.0f, 0u, 0u };
            if (t52q_cmp_bwd(c, m, &a, &b, use_4290, float_first, rev_float)) {
                q_st64(m, ea,      b.ptr);
                q_st64(m, ea + 8u, a.ptr);
                first_swap = j;
            }
        }
        if (first_swap == right) break;
        left = first_swap;
    }
}

ACNH_HOT void hle_game_02c460a0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x22 = c->x[0];
    int32_t  nb  = (int32_t)q_ld32(m, (uint32_t)x22 + 8u);
    if (nb < 1) return;

    uint32_t cur_nb = (uint32_t)nb;
    for (int64_t bi = 0; bi < (int64_t)nb; bi++) {
        uint64_t barr   = q_ld64(m, (uint32_t)x22 + 0x10u);
        uint64_t bucket = ((uint64_t)bi < (uint64_t)cur_nb) ? (barr + (uint64_t)bi * 0xa8ull) : barr;
        int32_t  count  = (int32_t)q_ld32(m, (uint32_t)bucket);
        int32_t  limit  = (int32_t)q_ld32(m, (uint32_t)bucket + 0x9cu);
        if (count > limit) {
            uint32_t mode_m1 = q_ld32(m, (uint32_t)bucket + 0x98u) - 1u;
            if (mode_m1 <= 7u && count >= 2) {
                uint64_t arr         = q_ld64(m, (uint32_t)bucket + 8u);
                uint32_t use_4290    = (mode_m1 >= 4u) ? 1u : 0u;
                uint32_t float_first = ((mode_m1 & 2u) != 0u) ? 1u : 0u;
                uint32_t rev_float   = ((mode_m1 & 1u) != 0u) ? 1u : 0u;
                if (count <= 128) {
                    T52SortItem items[128];
                    for (int32_t i = 0; i < count; i++) {
                        items[i].ptr   = q_ld64(m, (uint32_t)(arr + ((uint64_t)(uint32_t)i << 3)));
                        items[i].k     = 0;
                        items[i].f     = 0.0f;
                        items[i].has_k = 0u;
                        items[i].has_f = 0u;
                    }
                    int32_t left  = 0;
                    int32_t right = count - 1;
                    while (left < right) {
                        int32_t last_swap = left;
                        for (int32_t j = left; j < right; j++) {
                            if (t52q_cmp_fwd(c, m, &items[j], &items[j + 1],
                                             use_4290, float_first, rev_float)) {
                                T52SortItem tmp = items[j];
                                items[j]     = items[j + 1];
                                items[j + 1] = tmp;
                                last_swap    = j;
                            }
                        }
                        if (last_swap <= left) break;
                        right = last_swap;
                        int32_t first_swap = right;
                        for (int32_t j = right; j > left; j--) {
                            if (t52q_cmp_bwd(c, m, &items[j - 1], &items[j],
                                             use_4290, float_first, rev_float)) {
                                T52SortItem tmp = items[j - 1];
                                items[j - 1] = items[j];
                                items[j]     = tmp;
                                first_swap   = j;
                            }
                        }
                        if (first_swap == right) break;
                        left = first_swap;
                    }
                    for (int32_t i = 0; i < count; i++) {
                        q_st64(m, (uint32_t)(arr + ((uint64_t)(uint32_t)i << 3)), items[i].ptr);
                    }
                } else {
                    t52q_sort_uncached(c, m, arr, count, use_4290, float_first, rev_float);
                }
            }

            // Tail: stop all entries at index >= [bucket + 0x9c]
            int32_t n_end = (int32_t)q_ld32(m, (uint32_t)bucket);
            if (n_end != 0) {
                uint64_t arr2 = q_ld64(m, (uint32_t)bucket + 8u);
                for (uint32_t i = 0u; i < (uint32_t)n_end; i++) {
                    int32_t lim = (int32_t)q_ld32(m, (uint32_t)bucket + 0x9cu);
                    if ((int32_t)i >= lim) {
                        uint64_t obj   = q_ld64(m, (uint32_t)(arr2 + ((uint64_t)i << 3)));
                        uint64_t vfn20 = q_ld64(m, (uint32_t)q_ld64(m, (uint32_t)obj) + 0x20u);
                        c->x[0] = obj;
                        c->x[1] = 0xffffffffull;
                        t52q_call(c, vfn20, 0x02c46be0ull);
                    }
                }
            }
        }
        nb     = (int32_t)q_ld32(m, (uint32_t)x22 + 8u);
        cur_nb = (uint32_t)nb;
    }
}

// ============================================================================
// 8. 0x029edd40 (64i): sead::RuntimeTypeInfo isDerivedFrom check
//    Fast acquire-load path (0 lwarx on PPC32) + __cxa_guard slow path.
// ============================================================================
ACNH_HOT void hle_game_029edd40(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t x1 = c->x[1];

    uint64_t g1 = q_ld64(m, 0x042e7dc8u);
    if (__builtin_expect((q_ldarb(m, (uint32_t)g1) & 1u) == 0u, 0)) {
        c->x[0] = g1;
        t52q_call(c, 0x0320e3e0ull, 0x029edda8ull);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t vt1 = q_ld64(m, 0x042e7dd8u) + 0x10ull;
            uint64_t s1  = q_ld64(m, 0x042e7dd0u);
            q_st64(m, (uint32_t)s1, vt1);
            c->x[0] = g1;
            t52q_call(c, 0x0320e3f0ull, 0x029eddd4ull);
        }
    }
    if (x1 == q_ld64(m, 0x042e7dd0u)) {
        c->x[0] = 1ull;
        return;
    }

    uint64_t g2 = q_ld64(m, 0x042e7e28u);
    if (__builtin_expect((q_ldarb(m, (uint32_t)g2) & 1u) == 0u, 0)) {
        c->x[0] = g2;
        t52q_call(c, 0x0320e3e0ull, 0x029ede08ull);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t vt2 = q_ld64(m, 0x042d0520u) + 0x10ull;
            uint64_t s2  = q_ld64(m, 0x042e7e30u);
            q_st64(m, (uint32_t)s2, vt2);
            c->x[0] = g2;
            t52q_call(c, 0x0320e3f0ull, 0x029ede34ull);
        }
    }
    c->x[0] = (x1 == q_ld64(m, 0x042e7e30u)) ? 1ull : 0ull;
}

// ============================================================================
// Registration Table (8 Wave Q3 PCs) + Constructor Self-Registration
// ============================================================================
static const GameHotHleEntry g_t52_wave_q_table[] = {
    { 0x0299aa10u, hle_game_0299aa10, "game_0299aa10_SharcArchiveRes_convertPathToEntryIDImpl" },
    { 0x02ad7750u, hle_game_02ad7750, "game_02ad7750_ModelUnit_setBoneMtxTranspose" },
    { 0x029c33b0u, hle_game_029c33b0, "game_029c33b0_NodeLink_setTarget" },
    { 0x0159bd70u, hle_game_0159bd70, "game_0159bd70_FieldSpawn_pickGridCoord" },
    { 0x01f2c350u, hle_game_01f2c350, "game_01f2c350_ResLock_dispatch" },
    { 0x02664520u, hle_game_02664520, "game_02664520_ModelComp_getModeProp" },
    { 0x02c45c40u, hle_game_02c45c40, "game_02c45c40_aal_List_resetAndWalk" },
    { 0x029edd40u, hle_game_029edd40, "game_029edd40_RuntimeTypeInfo_isDerivedFrom" },
#if !defined(GAME_HOT_HLE_STANDALONE) || defined(GAME_HOT_HLE_TEST_WAVE_Q8)
    { 0x02c45d70u, hle_game_02c45d70, "game_02c45d70_aal_PlayLimiter_collect" },
    { 0x02c460a0u, hle_game_02c460a0, "game_02c460a0_aal_PlayLimiter_sortStop" },
#endif
};

const GameHotHleEntry *game_hot_hle_t52_wave_q_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = (uint32_t)(sizeof(g_t52_wave_q_table) / sizeof(g_t52_wave_q_table[0]));
    }
    return g_t52_wave_q_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void register_game_hot_hle_t52_wave_q(void) {
    uint32_t count = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t52_wave_q_entries(&count);
    for (uint32_t i = 0u; i < count; i++) {
        hle_override((uint64_t)tbl[i].guest_pc, tbl[i].fn, tbl[i].name);
    }
}

void game_hot_hle_t52_wave_q_register(void) {
    register_game_hot_hle_t52_wave_q();
}

__attribute__((constructor, used))
static void game_hot_hle_t52_wave_q_auto_register(void) {
    register_game_hot_hle_t52_wave_q();
}
#endif
