// Native C HLE implementations of Tier-30 (Wave 2B + Wave C2 + Wave C+ + Wave F2) ACNH v1.0.0
// Baseline Walking & Dialogue UI Draw (`GAP`) + `eui` / `nn::ui2d` / `nn::font` HLE Pack — 60 registered PCs:
//
//  Priority 1 (Baseline Walking + Dialogue GAP, runs EVERY frame):
//    1. 0x02a27e80: agl::lyr::RenderDisplay::draw (88i COLD main_p6)
//    2. 0x01fe5d70: MainScene::calc entry wrapper (18i COLD main_p4)
//
//  Priority 2 (eui::Draw + nn::ui2d + nn::font::RectDrawer Draw Stack):
//    3. 0x02c805d0: UI RenderStep draw callback (56i COLD main_p7)
//    4. 0x02dd44c0: eui::Draw (38i COLD main_p7)
//    5. 0x02dd4560: eui::Draw inner (10i COLD main_p7)
//    6. 0x02da4db0: eui::ScreenMgr::draw (41i COLD main_p7; inlines ReadWriteLock + direct-calls Screen::draw)
//    7. 0x02b58190: eui::TextBox::DrawSelf (5i COLD main_p7)
//    8. 0x0293c550: nn::ui2d::TextBox::DrawSelf (39i COLD main_p6)
//    9. 0x0292d2b0: nn::ui2d::Material::SetupGX (49i COLD main_p6)
//   10. 0x0290f010: nn::font::RectDrawer::Draw (72i COLD main_p6)
//   11. 0x0290f130: nn::font::RectDrawer::DrawImpl (167i COLD main_p6)
//   12. 0x029369e0: nn::ui2d::Picture::DrawSelf inner helper (80i COLD main_p6)
//   13. 0x0294bee0: nn::ui2d::Window::DrawSelf (10i COLD main_p6)
//   14. 0x0294baf0: nn::ui2d::Window::DrawSelf (batched/split path, 166i COLD main_p6)
//   15. 0x0294bd90: nn::ui2d::Window::DrawSelf (per-frame path, 84i COLD main_p6)
//   16. 0x02b57f30: eui::TextBox::Calculate (51i COLD main_p7)
//   17. 0x0293bc60: nn::ui2d::TextBox::Calculate (126i COLD main_p6)
//   18. 0x0292fb20: nn::ui2d::Pane::Draw (63i t2 cold in hot_0, 0 direct calls in hot_0)
//
//  Priority 3 (Wave C2: Cold eui::Calc + agl::lyr::RenderDisplay Helpers):
//   19. 0x02d9f660: eui::Calc callee #1 (30i COLD main_p7)
//   20. 0x02dd3b00: eui::Calc callee #2 (21i COLD main_p7)
//   21. 0x02b78c00: eui::Calc callee #2 frame-rate/delta step (47i pure FP leaf, COLD main_p7)
//   22. 0x02b73f80: eui::Calc callee #3 (27i COLD main_p7)
//   23. 0x02b73ff0: eui::Calc callee #8 (1i leaf no-op, COLD main_p7)
//   24. 0x02da4cd0: eui::Calc callee #4 recursive tree walk (54i COLD main_p7; inlines ReadWriteLock)
//   25. 0x02da6790: eui::Calc callee #4 list append helper (14i COLD main_p7)
//   26. 0x02da6600: eui::Calc callee #5 refcount + flush (53i)
//   27. 0x02da66e0: eui::Calc callee #5 recursive refcount walk (42i COLD main_p7)
//   28. 0x02a27dd0: agl::lyr::RenderDisplay::clear helper (44i COLD main_p6)
//   29. 0x02a2b790: agl::lyr::RenderDisplay draw-info init (12i pure leaf, COLD main_p6)
//
//  Priority 4 (Wave C+: Cold nn::ui2d / nn::font + eui::JobMgr Hotspots):
//   30. 0x0292f4c0: nn::ui2d::Pane ext-userdata updater (120i COLD main_p6_030)
//   31. 0x0293b810: nn::ui2d::TextBox::Calculate tail (175i COLD main_p6_030)
//   32. 0x0290b720: nn::font::TextWriterBase::CalcStringRectImpl flags wrapper (33i COLD main_p6_029)
//   33. 0x0290b690: nn::font::TextWriterBase::CalcStringRectImpl default wrapper (36i COLD main_p6_029)
//   34. 0x02da6870: eui::Job::beginRun (64i COLD main_p7)
//   35. 0x02da6970: eui::Job::run (39i COLD main_p7; includes main-thread [eui-prof] top-8 target profiler)
//   36. 0x02da6a10: eui::Job::endRun (80i COLD main_p7)
//   37. 0x02da6b50: eui::Job::isReady (64i COLD main_p7)
//   38. 0x02da7430: eui::JobMgr::pushJob thunk -> 0x02da7440 (1i)
//   39. 0x02da7440: eui::JobMgr::pushJob impl (88i COLD main_p7)
//   40. 0x02da75a0: eui::JobMgr::wakeWorkers (33i COLD main_p7)
//
//  Priority 5 (Wave F2: ReadWriteLock + eui/Layout + TextBox/DispStringBuffer + Picture/Material Draw):
//   41. 0x029a3520: sead::ReadWriteLock::readLock (38i; inlined in 0x02da4cd0 & 0x02da4db0)
//   42. 0x029a35d0: sead::ReadWriteLock::readUnlock (16i; inlined in 0x02da4cd0 & 0x02da4db0)
//   43. 0x02da5680: eui::Screen::buildJobDag (33i COLD main_p7, 143 vtables)
//   44. 0x02da5780: eui::Screen::draw (54i COLD main_p7, 143 vtables)
//   45. 0x02cf1740: eui::LayoutEx::draw (38i COLD main_p7)
//   46. 0x0291c2e0: nn::ui2d::Layout::Calculate (32i COLD main_p6)
//   47. 0x0291c360: nn::ui2d::Layout::Draw (24i COLD main_p6)
//   48. 0x0291b2b0: nn::ui2d::Layout::postCalc (50i COLD main_p6; weak direct-calls Material::Calculate)
//   49. 0x02930240: nn::ui2d::Pane::IsHiddenForCalc (67i hot_0_zzz_slow -Os, pure leaf)
//   50. 0x0293b610: nn::ui2d::TextBox::FillDispStringColors (126i COLD main_p6, pure FP leaf)
//   51. 0x029028d0: nn::font::DispStringBuffer::BuildConstantBuffer (143i)
//   52. 0x02902b10: nn::font::DispStringBuffer::WriteConstBufEntry (95i PURE NEON 4x4 matmul leaf)
//   53. 0x02902c90: nn::font::DispStringBuffer::ReserveAndBinGlyphs (97i)
//   54. 0x02902e20: nn::font::DispStringBuffer::BuildVertexBuffer (161i hot_0_t2 -Os)
//   55. 0x029030b0: nn::font::DispStringBuffer::EmitShadowGlyph (162i pure leaf, per-char)
//   56. 0x02903340: nn::font::DispStringBuffer::EmitMainGlyph (181i pure leaf, per-char)
//   57. 0x02936b20: nn::ui2d::Picture::DrawSelf (163i)
//   58. 0x0292b810: nn::ui2d::Material::Bind (80i COLD main_p6)
//   59. 0x0292cd70: nn::ui2d::Material::SetupGX_full (103i COLD main_p6)
//   60. 0x0292d010: nn::ui2d::Material::SetupBlend (55i COLD main_p6)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso.
// FP contraction is disabled so separate ARM64 fmul+fadd stay 0-ULP bit-exact (fmaf used ONLY for ARM64 fmla).
// Pure replacement HLEs ONLY (ZERO own-PC dispatch_lookup fallbacks).
// ZERO lwarx/stwcx. or 64-bit atomics emitted in this TU.
// ZERO __thread / TLS variables.
// ZERO eieio / dcbt / dcbtst / dcbi instructions.
// All callee-saved guest registers (x[19]..x[29], x[30], d[8]..d[15], sp) are strictly preserved.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

#ifndef ACNH_HOT_O3
#if defined(__GNUC__) && !defined(__clang__)
#define ACNH_HOT_O3 __attribute__((optimize("O3", "fp-contract=off", "no-jump-tables")))
#else
#define ACNH_HOT_O3
#endif
#endif

#ifndef GAME_HOT_HLE_STANDALONE
#include <stdio.h>
#include "acnh_perf_hooks.h"
#include "acnh_render_trace.h"
#include "kernel.h"
#include "nn_os_hot_hle.h"
#include "rt.h"
#include "simd.h"
#include "wiiu_platform.h"
#ifdef __WIIU__
// Wave Q4 E4: Weak fallback for Eng 3's per-screen EMA tracker in t12_sys.c (ZERO undefined weak relocs!)
__attribute__((weak)) void t12_eui_record_screen_ema(uint32_t screen_va, uint32_t ticks) {
    (void)screen_va;
    (void)ticks;
}
#else
__attribute__((weak)) AcnhC1Tel g_acnh_c1_tel = { { 0 }, NULL, 0u };
#endif
// Wave Q9 Eng 3/6 interface contract: weak fallback (ZERO undefined weak relocs;
// strongly defined by Eng 3 in t12_sys.c). Idempotent; call ONLY on Core 1 (main_cpu == c)!
__attribute__((weak)) void t12_eui_calc_join_if_pending(void) {}
__attribute__((weak)) uint32_t fontll_hle_get_epoch(void) { return 0u; }
__attribute__((weak)) uint32_t loader_font_update_epoch(void) { return 0u; }
__attribute__((weak)) void     loader_font_space_sub_reset(uint32_t core) { (void)core; }
__attribute__((weak)) bool     loader_font_space_sub_occurred(uint32_t core) { (void)core; return false; }
// Weak fallback bodies for cross-TU HLEs (ZERO undefined weak relocations!)
__attribute__((weak)) void hle_game_01794d20(Cpu *c) { c->pc = 0x01794d20ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_01fe5dc0(Cpu *c) { c->pc = 0x01fe5dc0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02929e10(Cpu *c) { c->pc = 0x02929e10ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_0292edc0(Cpu *c) { c->pc = 0x0292edc0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_029a6380(Cpu *c) { c->pc = 0x029a6380ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_029a6c70(Cpu *c) { c->pc = 0x029a6c70ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_029a9960(Cpu *c) { c->pc = 0x029a9960ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02a26100(Cpu *c) { c->pc = 0x02a26100ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02b63320(Cpu *c) { c->pc = 0x02b63320ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02b64b30(Cpu *c) { c->pc = 0x02b64b30ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02b64e00(Cpu *c) { c->pc = 0x02b64e00ull; rt_dispatch(c); }
// Wave F Eng 4 nn::gfx::CommandBuffer HLEs
__attribute__((weak)) void hle_game_028fa270(Cpu *c) { c->pc = 0x028fa270ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_028fb070(Cpu *c) { c->pc = 0x028fb070ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_028faff0(Cpu *c) { c->pc = 0x028faff0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_028fa490(Cpu *c) { c->pc = 0x028fa490ull; rt_dispatch(c); }
// Wave K Eng 4 nn::gfx + EUI layout/draw HLEs (t45_render_eui_k.c)
__attribute__((weak)) void hle_game_028fa680(Cpu *c) { c->pc = 0x028fa680ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_028fa620(Cpu *c) { c->pc = 0x028fa620ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_028fa0e0(Cpu *c) { c->pc = 0x028fa0e0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_028fa790(Cpu *c) { c->pc = 0x028fa790ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_028fa2f0(Cpu *c) { c->pc = 0x028fa2f0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_028fb0e0(Cpu *c) { c->pc = 0x028fb0e0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02909490(Cpu *c) { c->pc = 0x02909490ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02909e00(Cpu *c) { c->pc = 0x02909e00ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02909d70(Cpu *c) { c->pc = 0x02909d70ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_029324a0(Cpu *c) { c->pc = 0x029324a0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02cb0900(Cpu *c) { c->pc = 0x02cb0900ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_0292fe30(Cpu *c) { c->pc = 0x0292fe30ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_029236a0(Cpu *c) { c->pc = 0x029236a0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02924130(Cpu *c) { c->pc = 0x02924130ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_029242e0(Cpu *c) { c->pc = 0x029242e0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02924da0(Cpu *c) { c->pc = 0x02924da0ull; rt_dispatch(c); }
// Wave Q3: Additional strong cross-TU HLEs (t36_jq_nngfx.c & t39_field_jq_hot.c)
__attribute__((weak)) void hle_game_029a25a0(Cpu *c) { c->pc = 0x029a25a0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_029a25c0(Cpu *c) { c->pc = 0x029a25c0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_02a2b710(Cpu *c) { c->pc = 0x02a2b710ull; rt_dispatch(c); }
__attribute__((weak)) void hle_game_01b12d20(Cpu *c) { c->pc = 0x01b12d20ull; rt_dispatch(c); }
// fontll_hle.c direct HLEs (0x0290afe0, 0x029048e0, 0x02904d00)
__attribute__((weak)) void hle_font_calc_string_rect_impl(Cpu *c)    { c->pc = 0x0290afe0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_font_scalable_get_char_width(Cpu *c)  { c->pc = 0x029048e0ull; rt_dispatch(c); }
__attribute__((weak)) void hle_font_scalable_get_kerning(Cpu *c)     { c->pc = 0x02904d00ull; rt_dispatch(c); }
__attribute__((weak)) bool acnh_perf_dense_island_active(void)       { return false; }
__attribute__((weak)) bool acnh_perf_is_cam_cut_cooldown(void)       { return false; }
__attribute__((weak)) uint64_t wiiu_input_buttons_now(void)          { return 0ull; }
extern volatile uint32_t g_gx2_replaying;
__attribute__((weak)) volatile uint32_t g_gx2_fifo_pending = 0u;
static inline uint32_t t30_gx2_replaying(void) {
#ifdef __WIIU__
    uint32_t v = g_gx2_replaying;
    __asm__ __volatile__("lwsync" ::: "memory");
    return v;
#else
    return __atomic_load_n(&g_gx2_replaying, __ATOMIC_ACQUIRE);
#endif
}
static inline uint32_t t30_gx2_fifo_pending(void) {
#ifdef __WIIU__
    uint32_t v = g_gx2_fifo_pending;
    __asm__ __volatile__("lwsync" ::: "memory");
    return v;
#else
    return __atomic_load_n(&g_gx2_fifo_pending, __ATOMIC_ACQUIRE);
#endif
}

ACNH_ALWAYS_INLINE uint32_t t30_core_idx3(void) {
#if defined(__WIIU__)
    uint32_t core = (uint32_t)wiiu_current_core();
    return (core < 3u) ? core : 0u;
#else
    return 0u;
#endif
}

ACNH_ALWAYS_INLINE bool t30_va_ok(uint32_t va, uint32_t len) {
    uint32_t sz = (g_guest_arena_size != 0u && g_guest_arena_size < (size_t)(GUEST_HI - GUEST_LO))
        ? (uint32_t)g_guest_arena_size
        : (uint32_t)(GUEST_HI - GUEST_LO);
    uint32_t off = va - (uint32_t)GUEST_LO;
    return (va >= (uint32_t)GUEST_LO && len <= sz && off <= sz - len);
}

// ============================================================================
// Wave Q5 E2b/E2c: Per-core lockless EUI visible-draw & idle-anim tracking
// (ZERO __thread, ZERO lwarx/stwcx. — each core writes ONLY to its own [core] bank;
//  EUI worker join barrier orders calcLayout/calcAnim writes before Core 1 eui::Draw).
// ============================================================================
typedef struct T30VisDrawEnt {
    uint32_t obj_va;
    uint32_t gen_vis; // (calc_gen << 1) | has_visible_draw (bit 0)
    uint32_t heap_epoch;
} T30VisDrawEnt;

typedef struct T30AnimIdleEnt {
    uint32_t scr_va;
    uint32_t state48;
    uint32_t gen_flags; // (calc_gen << 2) | (anim_active ? 1 : 0) | (stable_idle ? 2 : 0)
    uint32_t heap_epoch;
} T30AnimIdleEnt;

static uint32_t       s_t30_eui_calc_gen = 1u;
static T30VisDrawEnt  s_t30_scr_vis[3][128];
static T30VisDrawEnt  s_t30_lx_vis[3][128];
static T30VisDrawEnt  s_t30_lay_vis[3][128];
static uint8_t        s_t30_last_layout_noop[3];
static uint8_t        s_t30_last_lx_vis[3];
static T30AnimIdleEnt s_t30_anim_idle[3][128];
static uint64_t       s_t30_prev_input_btns = 0ull;
static uint32_t       s_t30_input_cooldown  = 0u;

// Wave Q8 Rank 4.1: Double-buffered lock-free per-core screen record banks (ZERO hash
// collisions, ZERO cross-frame read/write races, net -35.6 KiB BSS vs [3][32]).
#define T30_SCR_REC_PER_CORE  16u
#define T30_SCR_REC_MAX_ITEMS 96u
#define T30_SCR_REC_MAX_LX    8u
#define T30_SCR_REC_MAX_TBS   24u

typedef struct T30ScrAllocItem {
    uint32_t src_va;   // guest CPU VA inside previous frame's immutable GpuBuffer[prev_idx]
    uint32_t dst_va;   // guest field VA receiving newly allocated ring offset
    uint32_t sz_flags; // bits[23:0]=aligned sz, bit24=ring_id, bit25=is_u64, bit26=is_bwd
} T30ScrAllocItem;

typedef struct T30ScrRecEnt {
    uint32_t        heap_epoch;
    uint32_t        scr_va;
    uint32_t        gen;
    uint32_t        state48;
    uint32_t        pass_id;
    uint32_t        ring0;
    uint32_t        ring1;
    uint32_t        base0;
    uint32_t        base1;
    uint32_t        font_mgr_va;
    uint32_t        font_mgr_gen;
    uint32_t        state_h1;
    uint32_t        state_h2;
    uint32_t        lx_va[T30_SCR_REC_MAX_LX];
    uint32_t        lx_di[T30_SCR_REC_MAX_LX];
    uint32_t        tb_vas[T30_SCR_REC_MAX_TBS];
    uint16_t        count;
    uint8_t         n_lx;
    uint8_t         n_tbs;
    uint8_t         lx_vis[T30_SCR_REC_MAX_LX];
    uint8_t         scr_vis;
    uint8_t         uses_ring1;
    uint8_t         aborted;
    uint8_t         valid;
    T30ScrAllocItem items[T30_SCR_REC_MAX_ITEMS];
} T30ScrRecEnt;

static T30ScrRecEnt  s_t30_scr_rec[2][3][T30_SCR_REC_PER_CORE];
static uint32_t      s_t30_scr_rec_va[2][3][T30_SCR_REC_PER_CORE];
static uint32_t      s_t30_scr_rec_n[2][3];
static T30ScrRecEnt *s_t30_scr_rec_active[3];

ACNH_ALWAYS_INLINE uint32_t t30_eui_load_gen(void) {
#ifdef __WIIU__
    uint32_t v = s_t30_eui_calc_gen;
    __asm__ __volatile__("lwsync" ::: "memory");
    return v;
#else
    return __atomic_load_n(&s_t30_eui_calc_gen, __ATOMIC_ACQUIRE);
#endif
}

ACNH_ALWAYS_INLINE void t30_eui_bump_gen(void) {
    uint32_t next = s_t30_eui_calc_gen + 1u;
    if (next == 0u || (next & 0x3fffffffu) == 0u) {
        next = 1u;
    }
    uint32_t next_bank = next & 1u;
    s_t30_scr_rec_n[next_bank][0] = 0u;
    s_t30_scr_rec_n[next_bank][1] = 0u;
    s_t30_scr_rec_n[next_bank][2] = 0u;
    uint64_t btn = wiiu_input_buttons_now();
    if (btn != s_t30_prev_input_btns) {
        s_t30_prev_input_btns = btn;
        s_t30_input_cooldown  = 4u;
    } else if (s_t30_input_cooldown != 0u) {
        s_t30_input_cooldown--;
    }
#ifdef __WIIU__
    __asm__ __volatile__("lwsync" ::: "memory");
    s_t30_eui_calc_gen = next;
#else
    __atomic_store_n(&s_t30_eui_calc_gen, next, __ATOMIC_RELEASE);
#endif
}

static inline bool t30_in_event_cutscene(const uint8_t *m) {
    uint32_t slot = le_ld32(m + 0x042d3d98u);
    if (slot < (uint32_t)GUEST_LO || slot >= (uint32_t)GUEST_HI) return false;
    uint32_t efm = le_ld32(m + slot);
    if (efm < (uint32_t)GUEST_LO || efm + 0x1da8u > (uint32_t)GUEST_HI) return false;
    return le_ld64_off(m, efm + 0x1da0u) != 0ull;
}

static inline uint32_t t30_layout_ex_has_active_anim(const uint8_t *m, uint32_t lx) {
    uint64_t head = (uint64_t)lx + 0x60ull;
    uint64_t node = le_ld64_off(m, lx + 0x68u);
    if (node == head) return 0u;
    int64_t  off     = (int64_t)(int32_t)le_ld32(m + lx + 0x74u);
    uint64_t end_obj = head - (uint64_t)off;
    uint64_t cur_obj = node - (uint64_t)off;
    uint32_t guard   = 0u;
    do {
        if (++guard > 64u) return 1u;
        uint32_t obj = le_ld32(m + (uint32_t)cur_obj + 0x10u);
        if (obj < (uint32_t)GUEST_LO) return 1u;
        if (le_ld64_off(m, obj + 0x78u) != ((uint64_t)obj + 0x70ull)) {
            return 1u;
        }
        uint64_t next_node = le_ld64_off(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
        cur_obj = next_node - (uint64_t)off;
    } while (cur_obj != end_obj);
    return 0u;
}

// Bounded iterative check matching nn::ui2d::Pane::Draw (0x0292fb20) exact visibility rules.
// Returns 1 conservatively on any custom DrawSelf, capture pane, or stack/node limit.
static __attribute__((noinline)) uint32_t t30_layout_has_visible_draw(const uint8_t *m, uint32_t layout32) {
    if (layout32 < (uint32_t)GUEST_LO) return 1u;
    uint32_t root = le_ld32(m + layout32 + 0x18u);
    if (root < (uint32_t)GUEST_LO) return 0u;
    uint32_t stk[128];
    uint32_t sp = 0u;
    uint32_t visited = 0u;
    stk[sp++] = root;
    while (sp != 0u) {
        if (++visited > 256u) return 1u;
        uint32_t p = stk[--sp];
        uint8_t fl58 = m[p + 0x58u];
        if ((fl58 & 0x81u) != 0x81u) {
            continue;
        }
        uint8_t alpha = m[p + 0x5au];
        if ((m[p + 0x5cu] & 0x10u) != 0u && alpha != 0u) {
            if ((m[p + 0x62u] & 2u) != 0u) {
                return 1u;
            }
            uint32_t vt = le_ld32(m + p);
            if (vt < (uint32_t)GUEST_LO) return 1u;
            uint64_t draw_fn = le_ld64_off(m, vt + 0xa8u);
            if (draw_fn != 0x0292fc90ull && draw_fn != 0x02922380ull) {
                if (draw_fn == 0x02b58190ull) {
                    if (m[p + 0x15cu] == 2u && le_ld16(m + p + 0x112u) != 0u &&
                        le_ld64_off(m, p + 0xf0u) != 0ull && le_ld64_off(m, p + 0x140u) != 0ull) {
                        return 1u;
                    }
                } else {
                    return 1u;
                }
            }
        }
        if ((fl58 & 2u) != 0u && alpha == 0u) {
            continue;
        }
        uint32_t head = p + 0x20u;
        uint32_t cur  = le_ld32(m + p + 0x28u);
        while (cur != head) {
            if (sp >= 128u || cur < (uint32_t)GUEST_LO) return 1u;
            stk[sp++] = cur - 8u;
            cur = le_ld32(m + cur + 8u);
        }
    }
    return 0u;
}

ACNH_ALWAYS_INLINE uint32_t t30_vis_slot(uint32_t va) {
    return ((va >> 5) ^ (va >> 12)) & 127u;
}

// Wave Q9 Eng 6: Per-core lock-free animated-screen backoff for Rank 4.1 CB-Replay
// (after 2 consecutive content-hash misses on a screen, back off hashing for 8 frames so
// active Island dialogue / animated panes never pay repeated tree hash walks).
typedef struct T30ScrBackoffEnt {
    uint32_t scr_va;
    uint32_t last_gen;
    uint32_t skip_until_gen;
    uint32_t heap_epoch;
    uint8_t  miss_streak;
    uint8_t  pad[3];
} T30ScrBackoffEnt;

static T30ScrBackoffEnt s_t30_scr_backoff[3][128];

static inline int t30_scr_backoff_is_active(uint32_t scr32, uint32_t eui_gen) {
    uint32_t slot = t30_vis_slot(scr32);
    uint32_t cur_ep = rt_heap_destroy_epoch();
    const T30ScrBackoffEnt *best = NULL;
    for (uint32_t k = 0u; k < 3u; k++) {
        const T30ScrBackoffEnt *e = &s_t30_scr_backoff[k][slot];
        if (e->scr_va == scr32 && e->heap_epoch == cur_ep && e->last_gen != 0u) {
            if (best == NULL || (int32_t)(e->last_gen - best->last_gen) > 0) {
                best = e;
            }
        }
    }
    if (best != NULL && best->skip_until_gen != 0u &&
        (int32_t)(eui_gen - best->skip_until_gen) < 0) {
        return 1;
    }
    return 0;
}

static inline void t30_scr_backoff_record_hit(uint32_t core, uint32_t scr32, uint32_t eui_gen) {
    uint32_t slot = t30_vis_slot(scr32);
    T30ScrBackoffEnt *e = &s_t30_scr_backoff[core][slot];
    e->scr_va         = scr32;
    e->last_gen       = eui_gen;
    e->skip_until_gen = 0u;
    e->heap_epoch     = rt_heap_destroy_epoch();
    e->miss_streak    = 0u;
}

static inline void t30_scr_backoff_record_miss(uint32_t core, uint32_t scr32, uint32_t eui_gen) {
    uint32_t slot = t30_vis_slot(scr32);
    uint32_t cur_ep = rt_heap_destroy_epoch();
    const T30ScrBackoffEnt *best = NULL;
    for (uint32_t k = 0u; k < 3u; k++) {
        const T30ScrBackoffEnt *cand = &s_t30_scr_backoff[k][slot];
        if (cand->scr_va == scr32 && cand->heap_epoch == cur_ep && cand->last_gen != 0u) {
            if (best == NULL || (int32_t)(cand->last_gen - best->last_gen) > 0) {
                best = cand;
            }
        }
    }
    uint32_t streak = 1u;
    if (best != NULL && best->miss_streak != 0u &&
        (uint32_t)(eui_gen - best->last_gen) <= 2u) {
        streak = (uint32_t)best->miss_streak + 1u;
    }
    T30ScrBackoffEnt *e = &s_t30_scr_backoff[core][slot];
    e->scr_va     = scr32;
    e->last_gen   = eui_gen;
    e->heap_epoch = cur_ep;
    if (streak >= 2u) {
        e->skip_until_gen = eui_gen + 8u;
        e->miss_streak    = 0u;
    } else {
        e->skip_until_gen = 0u;
        e->miss_streak    = (uint8_t)streak;
    }
}

static inline void t30_scr_backoff_force(uint32_t core, uint32_t scr32, uint32_t eui_gen) {
    uint32_t slot = t30_vis_slot(scr32);
    T30ScrBackoffEnt *e = &s_t30_scr_backoff[core][slot];
    e->scr_va         = scr32;
    e->last_gen       = eui_gen;
    e->skip_until_gen = eui_gen + 8u;
    e->heap_epoch     = rt_heap_destroy_epoch();
    e->miss_streak    = 0u;
}

static inline void t30_vis_record(T30VisDrawEnt tbl[3][128], uint32_t core,
                                  uint32_t va, uint32_t gen, uint32_t has_vis) {
    uint32_t slot = t30_vis_slot(va);
    tbl[core][slot].obj_va     = va;
    tbl[core][slot].gen_vis    = (gen << 1) | (has_vis & 1u);
    tbl[core][slot].heap_epoch = rt_heap_destroy_epoch();
}

// Returns 1 ONLY if at least one core proved has_visible_draw==0 for THIS calc_gen
// and NO core recorded has_visible_draw==1 for THIS calc_gen.
static inline int t30_vis_is_zero(const T30VisDrawEnt tbl[3][128], uint32_t va, uint32_t gen) {
    uint32_t slot   = t30_vis_slot(va);
    uint32_t cur_ep = rt_heap_destroy_epoch();
    uint32_t want0  = (gen << 1);
    uint32_t want1  = (gen << 1) | 1u;
    int      saw0   = 0;
    for (uint32_t c = 0u; c < 3u; c++) {
        if (tbl[c][slot].obj_va == va && tbl[c][slot].heap_epoch == cur_ep) {
            uint32_t gv = tbl[c][slot].gen_vis;
            if (gv == want1) {
                return 0;
            }
            if (gv == want0) {
                saw0 = 1;
            }
        }
    }
    return saw0;
}

static inline void t30_anim_record(uint32_t core, uint32_t scr_va, uint32_t state48,
                                   uint32_t gen, uint32_t anim_active) {
    uint32_t slot   = t30_vis_slot(scr_va);
    uint32_t cur_ep = rt_heap_destroy_epoch();
    uint32_t stable = 0u;
    if (anim_active == 0u && gen > 1u) {
        uint32_t prev_gen = gen - 1u;
        for (uint32_t c = 0u; c < 3u; c++) {
            const T30AnimIdleEnt *pe = &s_t30_anim_idle[c][slot];
            if (pe->scr_va == scr_va && pe->heap_epoch == cur_ep && pe->state48 == state48 &&
                (pe->gen_flags >> 2) == prev_gen && (pe->gen_flags & 1u) == 0u) {
                stable = 2u;
                break;
            }
        }
    }
    s_t30_anim_idle[core][slot].scr_va     = scr_va;
    s_t30_anim_idle[core][slot].state48    = state48;
    s_t30_anim_idle[core][slot].gen_flags  = (gen << 2) | (anim_active & 1u) | stable;
    s_t30_anim_idle[core][slot].heap_epoch = cur_ep;
}

static inline int t30_anim_is_stable_idle(uint32_t scr_va, uint32_t state48, uint32_t gen) {
    uint32_t slot   = t30_vis_slot(scr_va);
    uint32_t cur_ep = rt_heap_destroy_epoch();
    uint32_t want   = (gen << 2) | 2u; // anim_active==0 && stable_idle==1
    for (uint32_t c = 0u; c < 3u; c++) {
        const T30AnimIdleEnt *e = &s_t30_anim_idle[c][slot];
        if (e->scr_va == scr_va && e->heap_epoch == cur_ep && (e->gen_flags >> 2) == gen) {
            return (e->state48 == state48 && e->gen_flags == want) ? 1 : 0;
        }
    }
    return 0;
}

static inline void t30_rec_add_alloc_ex(const uint8_t *m, uint32_t core, uint64_t ring_va,
                                        uint32_t dst_va, uint64_t old_off, uint64_t sz,
                                        uint32_t is_u64, uint32_t is_bwd) {
    T30ScrRecEnt *rec = s_t30_scr_rec_active[core];
    if (__builtin_expect(rec == NULL || rec->aborted != 0u, 1)) {
        return;
    }
    uint32_t r32 = (uint32_t)ring_va;
    uint32_t ring_id;
    uint32_t base;
    if (r32 == rec->ring0) {
        ring_id = 0u;
        base    = rec->base0;
    } else if (r32 == rec->ring1) {
        ring_id = 1u;
        base    = rec->base1;
        rec->uses_ring1 = 1u;
    } else {
        rec->aborted = 1u;
        return;
    }
    if (sz == 0ull || sz > 0x100000ull || base < (uint32_t)GUEST_LO ||
        rec->count >= T30_SCR_REC_MAX_ITEMS) {
        rec->aborted = 1u;
        return;
    }
    if (le_ld32(m + r32 + 0x38u) != base) {
        rec->aborted = 1u;
        return;
    }
    uint32_t src_va = base + (uint32_t)old_off;
    if (!t30_va_ok(src_va, (uint32_t)sz) || !t30_va_ok(dst_va, (is_u64 != 0u) ? 8u : 4u)) {
        rec->aborted = 1u;
        return;
    }
    uint32_t fl = ring_id | ((is_u64 != 0u) ? 2u : 0u) | ((is_bwd != 0u) ? 4u : 0u);
    T30ScrAllocItem *it = &rec->items[rec->count++];
    it->src_va   = src_va;
    it->dst_va   = dst_va;
    it->sz_flags = ((uint32_t)sz & 0x00ffffffu) | (fl << 24);
}

static inline const T30ScrRecEnt *t30_scr_rec_find(uint32_t bank, uint32_t scr32,
                                                   uint32_t want_gen, uint32_t cur_epoch) {
    for (uint32_t k = 0u; k < 3u; k++) {
        uint32_t cnt = s_t30_scr_rec_n[bank][k];
        if (cnt > T30_SCR_REC_PER_CORE) cnt = T30_SCR_REC_PER_CORE;
        for (uint32_t i = 0u; i < cnt; i++) {
            if (s_t30_scr_rec_va[bank][k][i] == scr32) {
                const T30ScrRecEnt *cand = &s_t30_scr_rec[bank][k][i];
                if (cand->valid != 0u && cand->aborted == 0u &&
                    cand->heap_epoch == cur_epoch &&
                    cand->scr_va == scr32 && cand->gen == want_gen) {
                    return cand;
                }
            }
        }
    }
    return NULL;
}

static inline T30ScrRecEnt *t30_scr_rec_alloc_slot(uint32_t bank, uint32_t core, uint32_t scr32) {
    uint32_t cnt = s_t30_scr_rec_n[bank][core];
    if (cnt > T30_SCR_REC_PER_CORE) cnt = T30_SCR_REC_PER_CORE;
    for (uint32_t i = 0u; i < cnt; i++) {
        if (s_t30_scr_rec_va[bank][core][i] == scr32) {
            return &s_t30_scr_rec[bank][core][i];
        }
    }
    if (cnt >= T30_SCR_REC_PER_CORE) {
        return NULL;
    }
    s_t30_scr_rec_va[bank][core][cnt] = scr32;
    s_t30_scr_rec_n[bank][core]       = cnt + 1u;
    return &s_t30_scr_rec[bank][core][cnt];
}

static inline void t30_rec_add_alloc(const uint8_t *m, uint32_t core, uint64_t ring_va,
                                     uint32_t dst_va, uint64_t old_off, uint64_t sz, uint32_t is_u64) {
    t30_rec_add_alloc_ex(m, core, ring_va, dst_va, old_off, sz, is_u64, 0u);
}

static inline void t30_rec_add_tb(uint32_t core, uint32_t tb_va) {
    T30ScrRecEnt *rec = s_t30_scr_rec_active[core];
    if (__builtin_expect(rec == NULL || rec->aborted != 0u, 1)) {
        return;
    }
    if (rec->n_tbs >= T30_SCR_REC_MAX_TBS) {
        rec->aborted = 1u;
        return;
    }
    rec->tb_vas[rec->n_tbs++] = tb_va;
}

static inline void t30_rec_abort(uint32_t core) {
    T30ScrRecEnt *rec = s_t30_scr_rec_active[core];
    if (__builtin_expect(rec != NULL, 0)) {
        rec->aborted = 1u;
    }
}
#else
void guest_call(Cpu *c, uint64_t addr);
#endif

// Forward declarations for intra-TU direct HLE calls and table export
void hle_game_02a27e80(Cpu *c);
void hle_game_01fe5d70(Cpu *c);
void hle_game_02c805d0(Cpu *c);
void hle_game_02dd44c0(Cpu *c);
void hle_game_02dd4560(Cpu *c);
void hle_game_02da4db0(Cpu *c);
void hle_game_02b58190(Cpu *c);
void hle_game_0293c550(Cpu *c);
void hle_game_0292d2b0(Cpu *c);
void hle_game_0290f010(Cpu *c);
void hle_game_0290f130(Cpu *c);
void hle_game_029369e0(Cpu *c);
void hle_game_0294bee0(Cpu *c);
void hle_game_0294baf0(Cpu *c);
void hle_game_0294bd90(Cpu *c);
void hle_game_02b57f30(Cpu *c);
void hle_game_0293bc60(Cpu *c);
void hle_game_0292fb20(Cpu *c);
void hle_game_02d9f660(Cpu *c);
void hle_game_02dd3b00(Cpu *c);
void hle_game_02b78c00(Cpu *c);
void hle_game_02b73f80(Cpu *c);
void hle_game_02b73ff0(Cpu *c);
void hle_game_02da4cd0(Cpu *c);
void hle_game_02da6790(Cpu *c);
void hle_game_02da6600(Cpu *c);
void hle_game_02da66e0(Cpu *c);
void hle_game_02a27dd0(Cpu *c);
void hle_game_02a2b790(Cpu *c);
void hle_game_0292f4c0(Cpu *c);
void hle_game_0293b810(Cpu *c);
void hle_game_0290b720(Cpu *c);
void hle_game_0290b690(Cpu *c);
void hle_game_02da6870(Cpu *c);
void hle_game_02da6970(Cpu *c);
void hle_game_02da6a10(Cpu *c);
void hle_game_02da6b50(Cpu *c);
void hle_game_02da7430(Cpu *c);
void hle_game_02da7440(Cpu *c);
void hle_game_02da75a0(Cpu *c);
// Wave F2 (20 new PCs)
void hle_game_029a3520(Cpu *c);
void hle_game_029a35d0(Cpu *c);
void hle_game_02da5680(Cpu *c);
void hle_game_02da5780(Cpu *c);
void hle_game_02cf1740(Cpu *c);
void hle_game_0291c2e0(Cpu *c);
void hle_game_0291c360(Cpu *c);
void hle_game_0291b2b0(Cpu *c);
void hle_game_02930240(Cpu *c);
void hle_game_0293b610(Cpu *c);
void hle_game_029028d0(Cpu *c);
void hle_game_02902b10(Cpu *c);
void hle_game_02902c90(Cpu *c);
void hle_game_02902e20(Cpu *c);
void hle_game_029030b0(Cpu *c);
void hle_game_02903340(Cpu *c);
void hle_game_02936b20(Cpu *c);
void hle_game_0292b810(Cpu *c);
void hle_game_0292cd70(Cpu *c);
void hle_game_0292d010(Cpu *c);
// Wave F Eng 5 (Part 1: 0x02da50f0 chain + 0x02da51f0/0x02cb0850 + Part 3: eui::Draw COLD)
void hle_game_02da50f0(Cpu *c);
void hle_game_02cf1590(Cpu *c);
void hle_game_02b6b600(Cpu *c);
void hle_game_02cf1860(Cpu *c);
void hle_game_02910ad0(Cpu *c);
void hle_game_02b69d50(Cpu *c);
void hle_game_0266ed00(Cpu *c);
void hle_game_02145260(Cpu *c);
void hle_game_02308160(Cpu *c);
void hle_game_02da51f0(Cpu *c);
void hle_game_02cb0850(Cpu *c);
void hle_game_0292d0f0(Cpu *c);
void hle_game_02916eb0(Cpu *c);
void hle_game_02916ec0(Cpu *c);
void hle_game_02b61fe0(Cpu *c);
void hle_game_02b62820(Cpu *c);
// Wave F Eng 5 (Part 2: 0x02da5170 + Picture::Calculate + Window::Calculate — 14 PCs)
void hle_game_02da5170(Cpu *c);
void hle_game_02cf1600(Cpu *c);
void hle_game_02935620(Cpu *c);
void hle_game_0292ca00(Cpu *c);
void hle_game_02930430(Cpu *c);
void hle_game_02935c10(Cpu *c);
void hle_game_02935d90(Cpu *c);
void hle_game_029288f0(Cpu *c);
void hle_game_0294b020(Cpu *c);
void hle_game_0294b310(Cpu *c);
void hle_game_0294b6e0(Cpu *c);
void hle_game_0294ba20(Cpu *c);
void hle_game_02930350(Cpu *c);
void hle_game_029235f0(Cpu *c);
// Wave F Eng 5 (Part 2b: Dialogue TextBox Builders — 6 PCs; 0x0290afe0 owned by fontll_hle.c)
void hle_game_02b58000(Cpu *c);
void hle_game_029096c0(Cpu *c);
void hle_game_02909e90(Cpu *c);
void hle_game_0290a7d0(Cpu *c);
void hle_game_0290b7b0(Cpu *c);
void hle_game_0290c0f0(Cpu *c);
// Wave G Eng 3 (Top 10 Live-X-Ray EUI HLEs)
void hle_game_0292df90(Cpu *c);
void hle_game_0292e210(Cpu *c);
void hle_game_0293d030(Cpu *c);
void hle_game_0293d070(Cpu *c);
void hle_game_0293e610(Cpu *c);
void hle_game_0293e7a0(Cpu *c);
void hle_game_02910cb0(Cpu *c);
void hle_game_02911eb0(Cpu *c);
void hle_game_029165e0(Cpu *c);
void hle_game_029165f0(Cpu *c);
void hle_game_02da6c70(Cpu *c);
void hle_game_02da4000(Cpu *c);
void hle_game_02da5620(Cpu *c);
void hle_game_02da5710(Cpu *c);
void hle_game_02cb0660(Cpu *c);
void hle_game_02cb0710(Cpu *c);
void hle_game_02cd51a0(Cpu *c);
void hle_game_02cd51e0(Cpu *c);
void hle_game_02cd5680(Cpu *c);
void hle_game_0292acb0(Cpu *c);
void hle_game_02935010(Cpu *c);
void hle_game_02b58da0(Cpu *c);
void hle_game_02b581b0(Cpu *c);
void hle_game_02902330(Cpu *c);
void hle_game_029023e0(Cpu *c);
// Wave H Eng 3 (EUI LayoutEx/ScreenBase callees + Pane subclass vfn_98 + TextBox COLD callees)
void hle_game_02dd44a0(Cpu *c);
void hle_game_02b74000(Cpu *c);
void hle_game_02efde80(Cpu *c);
void hle_game_02931f70(Cpu *c);
void hle_game_029a34f0(Cpu *c);
void hle_game_02da6c80(Cpu *c);
void hle_game_02cac6a0(Cpu *c);
void hle_game_029679b0(Cpu *c);
void hle_game_02967a20(Cpu *c);
void hle_game_02967c90(Cpu *c);
void hle_game_0294b010(Cpu *c);
void hle_game_0292a1a0(Cpu *c);
void hle_game_0292ac90(Cpu *c);
void hle_game_02cd6480(Cpu *c);
void hle_game_02b61410(Cpu *c);
void hle_game_02b62470(Cpu *c);
void hle_game_02b67fd0(Cpu *c);
void hle_game_02b79630(Cpu *c);
void hle_game_02920500(Cpu *c);
void hle_game_0249bd80(Cpu *c);
void hle_game_024c2740(Cpu *c);
void hle_game_024c28b0(Cpu *c);
void hle_game_02930000(Cpu *c);
void hle_game_029907a0(Cpu *c);
void hle_game_02b56ee0(Cpu *c);
void hle_game_02b5fdf0(Cpu *c);
void hle_game_0290ac80(Cpu *c);
void hle_game_02b58870(Cpu *c);
void hle_game_0290d4d0(Cpu *c);
void hle_game_0290acd0(Cpu *c);

const GameHotHleEntry *game_hot_hle_t30_ui_draw_entries(uint32_t *out_count);
void game_hot_hle_t30_ui_draw_register(void);

// ============================================================================
// Common endian-safe memory and dispatch helpers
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

#ifdef __WIIU__
// Espresso PPC750CL Paired-Singles (0-ULP IEEE-754 single-precision, GQR0 = 0 unscaled f32)
// with batched LE/BE integer staging to eliminate per-element GPR<->stack<->FPR stalls.
typedef union __attribute__((aligned(8))) {
    float    f[4];
    uint32_t u[4];
} T30PsVec4;

ACNH_ALWAYS_INLINE void t30_ps_stage_in4(const uint8_t *m, uint32_t va, T30PsVec4 *dst) {
    const uint8_t *p = m + va;
    dst->u[0] = le_ld32(p + 0u);
    dst->u[1] = le_ld32(p + 4u);
    dst->u[2] = le_ld32(p + 8u);
    dst->u[3] = le_ld32(p + 12u);
}

ACNH_ALWAYS_INLINE void t30_ps_stage_out4(uint8_t *m, uint32_t va, const T30PsVec4 *src) {
    uint8_t *p = m + va;
    le_st32(p + 0u,  src->u[0]);
    le_st32(p + 4u,  src->u[1]);
    le_st32(p + 8u,  src->u[2]);
    le_st32(p + 12u, src->u[3]);
}

// dst[0..3] = src[0..3] * { a[0], a[1], a[2], {0,0,0,1} } (safe for dst == src; 12 volatile FPRs)
static inline void t30_ps_mul_4x4_m3id(T30PsVec4 dst[4], const T30PsVec4 src[4], const T30PsVec4 a[3]) {
    static const T30PsVec4 k_id3 = { .f = { 0.0f, 0.0f, 0.0f, 1.0f } };
    const T30PsVec4 *id = &k_id3;
    double a00, a01, a10, a11, a20, a21, z, e, s01, s23, t0, t1;
    __asm__ volatile(
        "psq_l     %[a00],  0(%[a]),   0, 0\n\t"
        "psq_l     %[a01],  8(%[a]),   0, 0\n\t"
        "psq_l     %[a10], 16(%[a]),   0, 0\n\t"
        "psq_l     %[a11], 24(%[a]),   0, 0\n\t"
        "psq_l     %[a20], 32(%[a]),   0, 0\n\t"
        "psq_l     %[a21], 40(%[a]),   0, 0\n\t"
        "psq_l     %[z],    0(%[id]),  0, 0\n\t"
        "psq_l     %[e],    8(%[id]),  0, 0\n\t"
        // Row 0
        "psq_l     %[s01],  0(%[src]), 0, 0\n\t"
        "psq_l     %[s23],  8(%[src]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[a00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[a01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[a10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[a11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[a20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[a21], %[s23], %[t1]\n\t"
        "ps_madds1 %[t0],  %[z],   %[s23], %[t0]\n\t"
        "ps_madds1 %[t1],  %[e],   %[s23], %[t1]\n\t"
        "psq_st    %[t0],   0(%[dst]), 0, 0\n\t"
        "psq_st    %[t1],   8(%[dst]), 0, 0\n\t"
        // Row 1
        "psq_l     %[s01], 16(%[src]), 0, 0\n\t"
        "psq_l     %[s23], 24(%[src]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[a00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[a01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[a10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[a11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[a20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[a21], %[s23], %[t1]\n\t"
        "ps_madds1 %[t0],  %[z],   %[s23], %[t0]\n\t"
        "ps_madds1 %[t1],  %[e],   %[s23], %[t1]\n\t"
        "psq_st    %[t0],  16(%[dst]), 0, 0\n\t"
        "psq_st    %[t1],  24(%[dst]), 0, 0\n\t"
        // Row 2
        "psq_l     %[s01], 32(%[src]), 0, 0\n\t"
        "psq_l     %[s23], 40(%[src]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[a00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[a01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[a10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[a11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[a20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[a21], %[s23], %[t1]\n\t"
        "ps_madds1 %[t0],  %[z],   %[s23], %[t0]\n\t"
        "ps_madds1 %[t1],  %[e],   %[s23], %[t1]\n\t"
        "psq_st    %[t0],  32(%[dst]), 0, 0\n\t"
        "psq_st    %[t1],  40(%[dst]), 0, 0\n\t"
        // Row 3
        "psq_l     %[s01], 48(%[src]), 0, 0\n\t"
        "psq_l     %[s23], 56(%[src]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[a00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[a01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[a10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[a11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[a20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[a21], %[s23], %[t1]\n\t"
        "ps_madds1 %[t0],  %[z],   %[s23], %[t0]\n\t"
        "ps_madds1 %[t1],  %[e],   %[s23], %[t1]\n\t"
        "psq_st    %[t0],  48(%[dst]), 0, 0\n\t"
        "psq_st    %[t1],  56(%[dst]), 0, 0"
        : [a00] "=&f"(a00), [a01] "=&f"(a01), [a10] "=&f"(a10), [a11] "=&f"(a11),
          [a20] "=&f"(a20), [a21] "=&f"(a21), [z]   "=&f"(z),   [e]   "=&f"(e),
          [s01] "=&f"(s01), [s23] "=&f"(s23), [t0]  "=&f"(t0),  [t1]  "=&f"(t1),
          "=m"(*(T30PsVec4 (*)[4])dst)
        : [a] "b"(a), [id] "b"(id), [src] "b"(src), [dst] "b"(dst),
          "m"(*(const T30PsVec4 (*)[3])a), "m"(*id), "m"(*(const T30PsVec4 (*)[4])src));
}

// dst[r][k] = ((k==3)?src[r][3]:0) + fmaf(m[2][k], src[r][2], fmaf(m[1][k], src[r][1], m[0][k]*src[r][0]))
// for r = 0..2 (12 volatile FPRs)
static inline void t30_ps_mul_3x4_m3_addw(T30PsVec4 dst[3], const T30PsVec4 src[3], const T30PsVec4 m[3]) {
    static const T30PsVec4 k_zero = { .f = { 0.0f, 0.0f, 0.0f, 0.0f } };
    const T30PsVec4 *zp = &k_zero;
    double m00, m01, m10, m11, m20, m21, z, s01, s23, t0, t1, w;
    __asm__ volatile(
        "psq_l      %[m00],  0(%[m]),   0, 0\n\t"
        "psq_l      %[m01],  8(%[m]),   0, 0\n\t"
        "psq_l      %[m10], 16(%[m]),   0, 0\n\t"
        "psq_l      %[m11], 24(%[m]),   0, 0\n\t"
        "psq_l      %[m20], 32(%[m]),   0, 0\n\t"
        "psq_l      %[m21], 40(%[m]),   0, 0\n\t"
        "psq_l      %[z],    0(%[zp]),  0, 0\n\t"
        // Row 0
        "psq_l      %[s01],  0(%[src]), 0, 0\n\t"
        "psq_l      %[s23],  8(%[src]), 0, 0\n\t"
        "ps_muls0   %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0   %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1  %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1  %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0  %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0  %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_merge11 %[w],   %[z],   %[s23]\n\t"
        "ps_add     %[t0],  %[z],   %[t0]\n\t"
        "ps_add     %[t1],  %[w],   %[t1]\n\t"
        "psq_st     %[t0],   0(%[dst]), 0, 0\n\t"
        "psq_st     %[t1],   8(%[dst]), 0, 0\n\t"
        // Row 1
        "psq_l      %[s01], 16(%[src]), 0, 0\n\t"
        "psq_l      %[s23], 24(%[src]), 0, 0\n\t"
        "ps_muls0   %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0   %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1  %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1  %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0  %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0  %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_merge11 %[w],   %[z],   %[s23]\n\t"
        "ps_add     %[t0],  %[z],   %[t0]\n\t"
        "ps_add     %[t1],  %[w],   %[t1]\n\t"
        "psq_st     %[t0],  16(%[dst]), 0, 0\n\t"
        "psq_st     %[t1],  24(%[dst]), 0, 0\n\t"
        // Row 2
        "psq_l      %[s01], 32(%[src]), 0, 0\n\t"
        "psq_l      %[s23], 40(%[src]), 0, 0\n\t"
        "ps_muls0   %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0   %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1  %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1  %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0  %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0  %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_merge11 %[w],   %[z],   %[s23]\n\t"
        "ps_add     %[t0],  %[z],   %[t0]\n\t"
        "ps_add     %[t1],  %[w],   %[t1]\n\t"
        "psq_st     %[t0],  32(%[dst]), 0, 0\n\t"
        "psq_st     %[t1],  40(%[dst]), 0, 0"
        : [m00] "=&f"(m00), [m01] "=&f"(m01), [m10] "=&f"(m10), [m11] "=&f"(m11),
          [m20] "=&f"(m20), [m21] "=&f"(m21), [z]   "=&f"(z),   [s01] "=&f"(s01),
          [s23] "=&f"(s23), [t0]  "=&f"(t0),  [t1]  "=&f"(t1),  [w]   "=&f"(w),
          "=m"(*(T30PsVec4 (*)[3])dst)
        : [m] "b"(m), [zp] "b"(zp), [src] "b"(src), [dst] "b"(dst),
          "m"(*(const T30PsVec4 (*)[3])m), "m"(*zp), "m"(*(const T30PsVec4 (*)[3])src));
}

// Same as above for 4 rows r = 0..3 (12 volatile FPRs)
static inline void t30_ps_mul_4x4_m3_addw(T30PsVec4 dst[4], const T30PsVec4 src[4], const T30PsVec4 m[3]) {
    static const T30PsVec4 k_zero = { .f = { 0.0f, 0.0f, 0.0f, 0.0f } };
    const T30PsVec4 *zp = &k_zero;
    double m00, m01, m10, m11, m20, m21, z, s01, s23, t0, t1, w;
    __asm__ volatile(
        "psq_l      %[m00],  0(%[m]),   0, 0\n\t"
        "psq_l      %[m01],  8(%[m]),   0, 0\n\t"
        "psq_l      %[m10], 16(%[m]),   0, 0\n\t"
        "psq_l      %[m11], 24(%[m]),   0, 0\n\t"
        "psq_l      %[m20], 32(%[m]),   0, 0\n\t"
        "psq_l      %[m21], 40(%[m]),   0, 0\n\t"
        "psq_l      %[z],    0(%[zp]),  0, 0\n\t"
        // Row 0
        "psq_l      %[s01],  0(%[src]), 0, 0\n\t"
        "psq_l      %[s23],  8(%[src]), 0, 0\n\t"
        "ps_muls0   %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0   %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1  %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1  %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0  %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0  %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_merge11 %[w],   %[z],   %[s23]\n\t"
        "ps_add     %[t0],  %[z],   %[t0]\n\t"
        "ps_add     %[t1],  %[w],   %[t1]\n\t"
        "psq_st     %[t0],   0(%[dst]), 0, 0\n\t"
        "psq_st     %[t1],   8(%[dst]), 0, 0\n\t"
        // Row 1
        "psq_l      %[s01], 16(%[src]), 0, 0\n\t"
        "psq_l      %[s23], 24(%[src]), 0, 0\n\t"
        "ps_muls0   %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0   %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1  %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1  %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0  %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0  %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_merge11 %[w],   %[z],   %[s23]\n\t"
        "ps_add     %[t0],  %[z],   %[t0]\n\t"
        "ps_add     %[t1],  %[w],   %[t1]\n\t"
        "psq_st     %[t0],  16(%[dst]), 0, 0\n\t"
        "psq_st     %[t1],  24(%[dst]), 0, 0\n\t"
        // Row 2
        "psq_l      %[s01], 32(%[src]), 0, 0\n\t"
        "psq_l      %[s23], 40(%[src]), 0, 0\n\t"
        "ps_muls0   %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0   %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1  %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1  %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0  %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0  %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_merge11 %[w],   %[z],   %[s23]\n\t"
        "ps_add     %[t0],  %[z],   %[t0]\n\t"
        "ps_add     %[t1],  %[w],   %[t1]\n\t"
        "psq_st     %[t0],  32(%[dst]), 0, 0\n\t"
        "psq_st     %[t1],  40(%[dst]), 0, 0\n\t"
        // Row 3
        "psq_l      %[s01], 48(%[src]), 0, 0\n\t"
        "psq_l      %[s23], 56(%[src]), 0, 0\n\t"
        "ps_muls0   %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0   %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1  %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1  %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0  %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0  %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_merge11 %[w],   %[z],   %[s23]\n\t"
        "ps_add     %[t0],  %[z],   %[t0]\n\t"
        "ps_add     %[t1],  %[w],   %[t1]\n\t"
        "psq_st     %[t0],  48(%[dst]), 0, 0\n\t"
        "psq_st     %[t1],  56(%[dst]), 0, 0"
        : [m00] "=&f"(m00), [m01] "=&f"(m01), [m10] "=&f"(m10), [m11] "=&f"(m11),
          [m20] "=&f"(m20), [m21] "=&f"(m21), [z]   "=&f"(z),   [s01] "=&f"(s01),
          [s23] "=&f"(s23), [t0]  "=&f"(t0),  [t1]  "=&f"(t1),  [w]   "=&f"(w),
          "=m"(*(T30PsVec4 (*)[4])dst)
        : [m] "b"(m), [zp] "b"(zp), [src] "b"(src), [dst] "b"(dst),
          "m"(*(const T30PsVec4 (*)[3])m), "m"(*zp), "m"(*(const T30PsVec4 (*)[4])src));
}

// dst[r][k] = fmaf(m[3][k], src[r][3], fmaf(m[2][k], src[r][2], fmaf(m[1][k], src[r][1], m[0][k]*src[r][0])))
// for r = 0..2 (12 volatile FPRs)
static inline void t30_ps_mul_3x4_m4(T30PsVec4 dst[3], const T30PsVec4 src[3], const T30PsVec4 m[4]) {
    double m00, m01, m10, m11, m20, m21, m30, m31, s01, s23, t0, t1;
    __asm__ volatile(
        "psq_l     %[m00],  0(%[m]),   0, 0\n\t"
        "psq_l     %[m01],  8(%[m]),   0, 0\n\t"
        "psq_l     %[m10], 16(%[m]),   0, 0\n\t"
        "psq_l     %[m11], 24(%[m]),   0, 0\n\t"
        "psq_l     %[m20], 32(%[m]),   0, 0\n\t"
        "psq_l     %[m21], 40(%[m]),   0, 0\n\t"
        "psq_l     %[m30], 48(%[m]),   0, 0\n\t"
        "psq_l     %[m31], 56(%[m]),   0, 0\n\t"
        // Row 0
        "psq_l     %[s01],  0(%[src]), 0, 0\n\t"
        "psq_l     %[s23],  8(%[src]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_madds1 %[t0],  %[m30], %[s23], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m31], %[s23], %[t1]\n\t"
        "psq_st    %[t0],   0(%[dst]), 0, 0\n\t"
        "psq_st    %[t1],   8(%[dst]), 0, 0\n\t"
        // Row 1
        "psq_l     %[s01], 16(%[src]), 0, 0\n\t"
        "psq_l     %[s23], 24(%[src]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_madds1 %[t0],  %[m30], %[s23], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m31], %[s23], %[t1]\n\t"
        "psq_st    %[t0],  16(%[dst]), 0, 0\n\t"
        "psq_st    %[t1],  24(%[dst]), 0, 0\n\t"
        // Row 2
        "psq_l     %[s01], 32(%[src]), 0, 0\n\t"
        "psq_l     %[s23], 40(%[src]), 0, 0\n\t"
        "ps_muls0  %[t0],  %[m00], %[s01]\n\t"
        "ps_muls0  %[t1],  %[m01], %[s01]\n\t"
        "ps_madds1 %[t0],  %[m10], %[s01], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m11], %[s01], %[t1]\n\t"
        "ps_madds0 %[t0],  %[m20], %[s23], %[t0]\n\t"
        "ps_madds0 %[t1],  %[m21], %[s23], %[t1]\n\t"
        "ps_madds1 %[t0],  %[m30], %[s23], %[t0]\n\t"
        "ps_madds1 %[t1],  %[m31], %[s23], %[t1]\n\t"
        "psq_st    %[t0],  32(%[dst]), 0, 0\n\t"
        "psq_st    %[t1],  40(%[dst]), 0, 0"
        : [m00] "=&f"(m00), [m01] "=&f"(m01), [m10] "=&f"(m10), [m11] "=&f"(m11),
          [m20] "=&f"(m20), [m21] "=&f"(m21), [m30] "=&f"(m30), [m31] "=&f"(m31),
          [s01] "=&f"(s01), [s23] "=&f"(s23), [t0]  "=&f"(t0),  [t1]  "=&f"(t1),
          "=m"(*(T30PsVec4 (*)[3])dst)
        : [m] "b"(m), [src] "b"(src), [dst] "b"(dst),
          "m"(*(const T30PsVec4 (*)[4])m), "m"(*(const T30PsVec4 (*)[3])src));
}
#endif

ACNH_ALWAYS_INLINE float t30_u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

ACNH_ALWAYS_INLINE uint32_t t30_f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

ACNH_ALWAYS_INLINE float t30_fneg_f32(float f) {
#ifdef __WIIU__
    float r;
    __asm__("fneg %0, %1" : "=f"(r) : "f"(f));
    return r;
#else
    return t30_u32_to_f32(t30_f32_to_u32(f) ^ 0x80000000u);
#endif
}

ACNH_ALWAYS_INLINE uint32_t t30_div255_u32(uint32_t prod) {
    return (uint32_t)(((uint64_t)prod * 0x80808081ull) >> 39);
}

ACNH_ALWAYS_INLINE uint32_t t30_v_get_u32(const Cpu *c, uint32_t reg) {
    return le_ld32(c->v[reg].b);
}

ACNH_ALWAYS_INLINE uint64_t t30_v_get_u64(const Cpu *c, uint32_t reg) {
    return le_ld64(c->v[reg].b);
}

ACNH_ALWAYS_INLINE uint64_t t30_f64_to_u64(double d) {
    uint64_t u;
    memcpy(&u, &d, sizeof u);
    return u;
}

ACNH_ALWAYS_INLINE double t30_u64_to_f64(uint64_t u) {
    double d;
    memcpy(&d, &u, sizeof d);
    return d;
}

ACNH_ALWAYS_INLINE int32_t t30_fcvtzs_i32_f32(float f) {
    if (__builtin_expect(f > -2147483648.0f && f < 2147483648.0f, 1)) {
        return (int32_t)f;
    }
    if (!(f == f)) return 0;
    if (f >= 2147483648.0f) return 0x7fffffff;
    return (-0x7fffffff - 1);
}

ACNH_ALWAYS_INLINE int64_t t30_fcvtzs_i64_f32(float f) {
    if (__builtin_expect(f > -2147483648.0f && f < 2147483648.0f, 1)) {
        return (int64_t)(int32_t)f;
    }
    if (!(f == f)) return 0;
    if (f >= 9223372036854775808.0f) return 0x7fffffffffffffffll;
    if (f <= -9223372036854775808.0f) return (-0x7fffffffffffffffll - 1ll);
    return (int64_t)f;
}

ACNH_ALWAYS_INLINE float t30_fmax_f32(float a, float b) {
    if (!(a == a)) return t30_u32_to_f32(t30_f32_to_u32(a) | 0x00400000u);
    if (!(b == b)) return t30_u32_to_f32(t30_f32_to_u32(b) | 0x00400000u);
    if (a > b) return a;
    if (a < b) return b;
    return t30_u32_to_f32(t30_f32_to_u32(a) & t30_f32_to_u32(b));
}

ACNH_ALWAYS_INLINE float t30_fmin_f32(float a, float b) {
    if (!(a == a)) return t30_u32_to_f32(t30_f32_to_u32(a) | 0x00400000u);
    if (!(b == b)) return t30_u32_to_f32(t30_f32_to_u32(b) | 0x00400000u);
    if (a < b) return a;
    if (a > b) return b;
    return t30_u32_to_f32(t30_f32_to_u32(a) | t30_f32_to_u32(b));
}

ACNH_ALWAYS_INLINE float t30_fmaxnm_f32(float a, float b) {
    if (!(a == a)) {
        if (!(b == b)) return t30_u32_to_f32(t30_f32_to_u32(a) | 0x00400000u);
        return b;
    }
    if (!(b == b)) return a;
    if (a > b) return a;
    if (a < b) return b;
    return t30_u32_to_f32(t30_f32_to_u32(a) & t30_f32_to_u32(b));
}

ACNH_ALWAYS_INLINE void t30_dmb_ish(void) {
#if defined(__PPC__) && !defined(__PPC64__)
    __asm__ __volatile__("sync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

ACNH_ALWAYS_INLINE uint8_t t30_ldarb(const uint8_t *m, uint32_t a) {
    uint8_t v = m_ld8(m, a);
#if defined(__PPC__) && !defined(__PPC64__)
    __asm__ __volatile__("isync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    return v;
}

ACNH_ALWAYS_INLINE uint32_t t30_atomic_fetch_add32(Cpu *c, uint64_t addr, uint32_t delta) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint8_t *m = c->mem;
    uint32_t old = m_ld32(m, (uint32_t)addr);
    m_st32(m, (uint32_t)addr, old + delta);
    return old;
#else
    uint32_t old;
    do {
        old = (uint32_t)ldx32(c, addr);
    } while (stx32(c, addr, (uint64_t)(old + delta)) != 0u);
    return old;
#endif
}

ACNH_ALWAYS_INLINE uint64_t t30_atomic_fetch_add64(Cpu *c, uint64_t addr, uint64_t delta) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint8_t *m = c->mem;
    uint64_t old = m_ld64(m, (uint32_t)addr);
    m_st64(m, (uint32_t)addr, old + delta);
    return old;
#else
    uint64_t old;
    do {
        old = ldx64(c, addr);
    } while (stx64(c, addr, old + delta) != 0u);
    return old;
#endif
}

ACNH_ALWAYS_INLINE void t30_atomic_add32(Cpu *c, uint64_t addr, uint32_t delta) {
    (void)t30_atomic_fetch_add32(c, addr, delta);
}

ACNH_ALWAYS_INLINE void t30_atomic_inc32(Cpu *c, uint64_t addr) {
    t30_atomic_add32(c, addr, 1u);
}

ACNH_ALWAYS_INLINE int t30_cas32(Cpu *c, uint64_t addr, uint32_t expected, uint32_t desired) {
#ifdef GAME_HOT_HLE_STANDALONE
    uint8_t *m = c->mem;
    if (m_ld32(m, (uint32_t)addr) != expected) {
        return 0;
    }
    m_st32(m, (uint32_t)addr, desired);
    return 1;
#else
    for (;;) {
        uint32_t cur = (uint32_t)ldx32(c, addr);
        if (cur != expected) {
            return 0;
        }
        if (stx32(c, addr, (uint64_t)desired) == 0u) {
            return 1;
        }
    }
#endif
}

ACNH_ALWAYS_INLINE uint64_t t30_smulh64(uint64_t a, uint64_t b) {
#ifdef GAME_HOT_HLE_STANDALONE
    __int128 prod = (__int128)(int64_t)a * (__int128)(int64_t)b;
    return (uint64_t)(prod >> 64);
#else
    return smulh64(a, b);
#endif
}

ACNH_ALWAYS_INLINE void v_set_u32_zero_hi(Cpu *c, uint32_t reg, uint32_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st32(dst, bits);
    *(acnh_u32u *)(dst + 4) = 0u;
    *(acnh_u64u *)(dst + 8) = 0ull;
}

ACNH_ALWAYS_INLINE void v_set_u64_zero_hi(Cpu *c, uint32_t reg, uint64_t bits) {
    uint8_t *dst = c->v[reg].b;
    le_st64(dst, bits);
    *(acnh_u64u *)(dst + 8) = 0ull;
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q4 E4: Inline 0x02d9f220 (eui::getCurrentCoreSlot) & 0x02935010 (Parts::HasLayout / Picture::GetMaterialNum)
ACNH_ALWAYS_INLINE void t30_inline_02d9f220(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t slot_ptr = m_ldp32(m, 0x042d2198u);
    uint32_t slot     = m_ld32(m, slot_ptr);
    const KThread *kt = (const KThread *)c->thread;
    uint32_t ttype    = (kt && kt->nn_ttype_ga)
                            ? (uint32_t)kt->nn_ttype_ga
                            : m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
    uint64_t tls_val  = m_ld64(m, ttype + 0x80u + (slot << 3));
    uint32_t cid      = (tls_val != 0ull)
                            ? ((uint32_t)tls_val - 1u)
                            : (kt ? (uint32_t)kt->core : 0u);
    uint32_t tbl      = m_ldp32(m, 0x04321de8u);
    uint32_t idx      = (cid < 3u) ? cid : 0u;
    c->x[0]           = (uint64_t)m_ld32(m, tbl + (idx << 2));
}
#endif

ACNH_ALWAYS_INLINE void t30_call(Cpu *c, uint64_t addr, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (addr == 0x02c78c20ull) {
        return;
    }
    if (addr == 0x02935010ull) {
        c->x[0] = (m_ld64(c->mem, (uint32_t)c->x[0] + 0xd8u) != 0ull) ? 1ull : 0ull;
        return;
    }
    if (addr == 0x02d9f220ull) {
        t30_inline_02d9f220(c);
        return;
    }
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
    c->pc = addr;
    rt_dispatch(c);
    c->x[30] = saved_lr;
#else
    c->x[30] = ret_lr;
    guest_call(c, addr);
#endif
}

ACNH_ALWAYS_INLINE void t30_tailcall(Cpu *c, uint64_t addr) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (addr == 0x02c78c20ull) {
        return;
    }
    if (addr == 0x02935010ull) {
        c->x[0] = (m_ld64(c->mem, (uint32_t)c->x[0] + 0xd8u) != 0ull) ? 1ull : 0ull;
        return;
    }
    if (addr == 0x02d9f220ull) {
        t30_inline_02d9f220(c);
        return;
    }
    c->pc = addr;
    rt_dispatch(c);
#else
    guest_call(c, addr);
#endif
}

#ifndef GAME_HOT_HLE_STANDALONE
ACNH_ALWAYS_INLINE void t30_call_hle(Cpu *c, void (*fn)(Cpu *), uint64_t addr, uint64_t ret_lr) {
    (void)addr;
    c->x[30] = ret_lr;
    fn(c);
}

ACNH_ALWAYS_INLINE void t30_tailcall_hle(Cpu *c, void (*fn)(Cpu *), uint64_t addr) {
    (void)addr;
    fn(c);
}

// ============================================================================
// Wave F2 Inlined Tiny Leaf Helpers (ONLY active in Wii U / full runtime builds;
// standalone Unicorn tests invoke exact guest_call stubs for 100% call-log parity).
// ============================================================================

// Inline 0x029a3520: sead::ReadWriteLock::readLock (38i, zero dispatch_lookup)
ACNH_ALWAYS_INLINE void t30_rwlock_read_lock_inline(Cpu *c, uint64_t rw) {
    uint64_t gate = rw + 0x50ull;
    if (__builtin_expect(t30_atomic_fetch_add32(c, gate, 1u) != 0u, 0)) {
        c->x[0] = rw + 8ull;
        t30_call(c, 0x029a3860ull, 0x029a3558ull);
    }
    if (t30_atomic_fetch_add32(c, rw, 1u) == 0u) {
        if (__builtin_expect(t30_atomic_fetch_add32(c, rw + 0xa0ull, 1u) != 0u, 0)) {
            c->x[0] = rw + 0x58ull;
            t30_call(c, 0x029a3860ull, 0x029a358cull);
        }
    }
    if (__builtin_expect(t30_atomic_fetch_add32(c, gate, 0xffffffffu) != 1u, 0)) {
        c->x[0] = rw + 8ull;
        t30_call(c, 0x029a3870ull, 0x029a35c8ull);
    }
}

// Inline 0x029a35d0: sead::ReadWriteLock::readUnlock (16i, zero dispatch_lookup)
ACNH_ALWAYS_INLINE void t30_rwlock_read_unlock_inline(Cpu *c, uint64_t rw) {
    if (t30_atomic_fetch_add32(c, rw, 0xffffffffu) == 1u) {
        if (__builtin_expect(t30_atomic_fetch_add32(c, rw + 0xa0ull, 0xffffffffu) != 1u, 0)) {
            c->x[0] = rw + 0x58ull;
            t30_call(c, 0x029a3870ull, 0x029a3610ull);
        }
    }
}

// Inline 0x02967c40: sead::ListNode::insertFront (6i)
ACNH_ALWAYS_INLINE void t30_list_insert_front_inline(uint8_t *m, uint64_t list_va, uint64_t node_va) {
    uint64_t old_prev = m_ld64(m, (uint32_t)list_va);
    m_st64(m, (uint32_t)list_va, node_va);
    m_st64(m, (uint32_t)node_va, old_prev);
    m_st64(m, (uint32_t)node_va + 8u, list_va);
    if (old_prev != 0ull) {
        m_st64(m, (uint32_t)old_prev + 8u, node_va);
    }
}

// Inline 0x02967ce0: sead::OffsetList::popFront (20i)
ACNH_ALWAYS_INLINE uint64_t t30_offset_list_pop_front_inline(uint8_t *m, uint64_t list_va) {
    int32_t cnt = (int32_t)m_ld32(m, (uint32_t)list_va + 0x10u);
    if (cnt < 1) {
        return 0ull;
    }
    uint64_t node = m_ld64(m, (uint32_t)list_va + 8u);
    uint64_t prev = m_ld64(m, (uint32_t)node);
    if (prev != 0ull) {
        m_st64(m, (uint32_t)prev + 8u, m_ld64(m, (uint32_t)node + 8u));
    }
    uint64_t next = m_ld64(m, (uint32_t)node + 8u);
    if (next != 0ull) {
        m_st64(m, (uint32_t)next, m_ld64(m, (uint32_t)node));
    }
    m_st64(m, (uint32_t)node, 0ull);
    m_st64(m, (uint32_t)node + 8u, 0ull);
    m_st32(m, (uint32_t)list_va + 0x10u, m_ld32(m, (uint32_t)list_va + 0x10u) - 1u);
    return node;
}

// Inline 0x02917f90: nn::ui2d::GraphicsRes::GetBlendState (4i)
ACNH_ALWAYS_INLINE uint64_t t30_get_blend_state_inline(uint64_t gfx_res, uint32_t idx) {
    return gfx_res + ((uint64_t)idx * 0x28ull) + 0x270ull;
}

// Inline 0x02916c60: nn::ui2d::DrawInfo::ResetShaderCache (3i)
ACNH_ALWAYS_INLINE void t30_drawinfo_reset_cache_inline(uint8_t *m, uint64_t draw_info) {
    m_st64(m, (uint32_t)draw_info + 0x190u, 0ull);
    m_st16(m, (uint32_t)draw_info + 0x198u, 0u);
}

// Inline 0x02916d90: nn::ui2d::DrawInfo::CheckAndUpdateShaderCache (13i)
ACNH_ALWAYS_INLINE uint32_t t30_drawinfo_check_shader_inline(uint8_t *m, uint64_t draw_info,
                                                             uint64_t shader, uint16_t var_idx) {
    if (m_ld64(m, (uint32_t)draw_info + 0x190u) == shader &&
        m_ld16(m, (uint32_t)draw_info + 0x198u) == var_idx) {
        return 0u;
    }
    m_st64(m, (uint32_t)draw_info + 0x190u, shader);
    m_st16(m, (uint32_t)draw_info + 0x198u, var_idx);
    return 1u;
}

// Stateless inline of 0x0292d380 -> 0x02938280 (ShaderInfo::SetupShader)
// (Wave Q9 Eng 6: reverted Rank 4.3 s_t30_draw_state NVN dedup; cmdbuf.c handles dedup!)
ACNH_ALWAYS_INLINE void t30_mat_setup_shader_inline(Cpu *c, uint64_t mat, uint64_t cmd,
                                                    uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint64_t sh      = m_ld64(m, (uint32_t)mat + 0x20u);
    uint32_t var_idx = (uint32_t)m_ld16(m, (uint32_t)mat + 0x4au);
    c->x[0] = m_ld64(m, (uint32_t)sh);
    t30_call(c, 0x032101b0ull, 0x029382a4ull);
    uint64_t r0      = c->x[0];
    uint64_t base_20 = m_ld64(m, (uint32_t)r0 + 0x20u);
    uint32_t idx_8   = m_ld32(m, (uint32_t)sh + 8u) & 7u;
    uint64_t tbl     = m_ld64(m, 0x04318ad0u);
    uint64_t off_9   = m_ld64(m, (uint32_t)tbl + (idx_8 << 3));
    int64_t  svar    = (int64_t)(int32_t)var_idx;
    uint64_t sh_obj  = m_ld64(m, (uint32_t)(base_20 + ((uint64_t)svar << 6) + off_9));
    uint64_t sh_ptr  = m_ld64(m, (uint32_t)sh_obj + 0x68u);
    uint64_t vtx_ptr = m_ld64(m, (uint32_t)sh + 0x10u) + ((uint64_t)svar << 5);
    c->x[0] = cmd;
    c->x[1] = sh_ptr;
    c->x[2] = 0x3full;
    t30_call_hle(c, hle_game_028fa680, 0x028fa680ull, 0x029382d8ull);
    c->x[0] = cmd;
    c->x[1] = vtx_ptr;
    t30_call_hle(c, hle_game_028fa620, 0x028fa620ull, ret_lr);
}

// Inline 0x02916d70: nn::ui2d::DrawInfo::SetupVertexBufferIfDirty (6i)
ACNH_ALWAYS_INLINE void t30_drawinfo_setup_vb_inline(Cpu *c, uint64_t draw_info, uint64_t cmd) {
    uint8_t *m = c->mem;
    if (__builtin_expect(m_ld8(m, (uint32_t)draw_info + 0x18cu) != 0u, 0)) {
        m_st8(m, (uint32_t)draw_info + 0x18cu, 0u);
        c->x[0] = cmd;
        c->x[1] = 0ull;
        c->x[2] = m_ld64(m, (uint32_t)draw_info + 0xb8u) + 0x1f0ull;
        c->x[3] = 8ull;
        c->x[4] = 0x20ull;
        t30_call_hle(c, hle_game_028fa790, 0x028fa790ull, 0x02916d84ull);
    }
}

// Inline 0x02916840: nn::ui2d::DrawInfo::DrawQuad (7i)
ACNH_ALWAYS_INLINE void t30_drawinfo_draw_quad_inline(Cpu *c, uint64_t cmd, uint64_t draw_info) {
    c->x[0] = cmd;
    c->x[1] = 3ull;
    c->x[2] = 1ull;
    c->x[3] = m_ld64(c->mem, (uint32_t)draw_info + 0xb8u) + 0x248ull;
    c->x[4] = 6ull;
    c->x[5] = 0ull;
    t30_call_hle(c, hle_game_028fa270, 0x028fa270ull, 0x0291685cull);
}

// Inline 0x02930690: nn::ui2d::Pane::SetupClipBlend (12i)
ACNH_ALWAYS_INLINE void t30_pane_setup_clip_blend_inline(Cpu *c, uint64_t cmd, uint64_t draw_info) {
    uint64_t st = t30_get_blend_state_inline(m_ld64(c->mem, (uint32_t)draw_info + 0xb8u), 1u);
    c->x[0] = cmd;
    c->x[1] = st;
    t30_call_hle(c, hle_game_028fa490, 0x028fa490ull, 0x029306c0ull);
}

// Inline 0x029167d0: nn::ui2d::DrawInfo::SetupMaterial (25i -> direct-calls hle_game_0292cd70)
ACNH_ALWAYS_INLINE void t30_drawinfo_setup_material_inline(Cpu *c, uint64_t cmd, uint64_t draw_info, uint64_t mat) {
    uint8_t *m = c->mem;
    if (t30_drawinfo_check_shader_inline(m, draw_info,
                                         m_ld64(m, (uint32_t)mat + 0x20u),
                                         m_ld16(m, (uint32_t)mat + 0x4au)) != 0u) {
        t30_mat_setup_shader_inline(c, mat, cmd, 0x0291680cull);
    }
    t30_drawinfo_setup_vb_inline(c, draw_info, cmd);
    c->x[0] = mat;
    c->x[1] = cmd;
    c->x[2] = draw_info;
    hle_game_0292cd70(c);
}

// Inline 0x0292cf10: nn::ui2d::Material::SetupUB_vtx (31i)
ACNH_ALWAYS_INLINE void t30_mat_setup_ub_vtx_inline(Cpu *c, uint64_t mat, uint64_t cmd, uint64_t draw_info) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t sp       = saved_sp - 0x20ull;
    c->sp             = sp;
    uint64_t c8    = m_ld64(m, (uint32_t)draw_info + 0xc8u);
    int64_t  idx30 = (int64_t)(int32_t)m_ld32(m, (uint32_t)c8 + 0x30u);
    uint64_t entry = m_ld64(m, (uint32_t)c8 + 0x10u) + ((uint64_t)idx30 << 4);
    uint64_t e0    = m_ld64(m, (uint32_t)entry);
    uint64_t e1    = m_ld64(m, (uint32_t)entry + 8u);
    m_st64(m, (uint32_t)sp, e0 + (uint64_t)m_ld32(m, (uint32_t)mat + 0x30u));
    m_st64(m, (uint32_t)sp + 8u, e1);
    uint64_t p38 = m_ld64(m, (uint32_t)mat + 0x38u);
    uint64_t sz  = (p38 != 0ull) ? ((uint64_t)m_ld32(m, (uint32_t)p38) + 0x230ull) : 0x230ull;
    uint32_t idx4a = m_ld16(m, (uint32_t)mat + 0x4au);
    uint64_t arr18 = m_ld64(m, m_ldp32(m, (uint32_t)mat + 0x20u) + 0x18u);
    c->x[0] = cmd;
    c->x[1] = (uint64_t)m_ld32(m, (uint32_t)arr18 + (idx4a << 2));
    c->x[2] = 0ull;
    c->x[3] = sp;
    c->x[4] = sz;
    t30_call_hle(c, hle_game_028fb070, 0x028fb070ull, 0x0292cf80ull);
    c->sp = saved_sp;
}

// Inline 0x0292cf90: nn::ui2d::Material::SetupUB_frag (29i)
ACNH_ALWAYS_INLINE void t30_mat_setup_ub_frag_inline(Cpu *c, uint64_t mat, uint64_t cmd, uint64_t draw_info) {
    uint8_t *m   = c->mem;
    uint64_t p38 = m_ld64(m, (uint32_t)mat + 0x38u);
    if (p38 == 0ull || m_ld32(m, (uint32_t)p38 + 0xcu) == 0u) {
        return;
    }
    uint64_t saved_sp = c->sp;
    uint64_t sp       = saved_sp - 0x20ull;
    c->sp             = sp;
    uint64_t c8    = m_ld64(m, (uint32_t)draw_info + 0xc8u);
    int64_t  idx30 = (int64_t)(int32_t)m_ld32(m, (uint32_t)c8 + 0x30u);
    uint64_t entry = m_ld64(m, (uint32_t)c8 + 0x10u) + ((uint64_t)idx30 << 4);
    uint64_t e0    = m_ld64(m, (uint32_t)entry);
    uint64_t e1    = m_ld64(m, (uint32_t)entry + 8u);
    uint32_t sz    = m_ld32(m, (uint32_t)p38 + 8u);
    uint32_t off_c = m_ld32(m, (uint32_t)p38 + 0xcu);
    m_st64(m, (uint32_t)sp, e0 + (uint64_t)off_c);
    m_st64(m, (uint32_t)sp + 8u, e1);
    uint32_t idx4a = m_ld16(m, (uint32_t)mat + 0x4au);
    uint64_t arr20 = m_ld64(m, m_ldp32(m, (uint32_t)mat + 0x20u) + 0x20u);
    c->x[0] = cmd;
    c->x[1] = (uint64_t)m_ld32(m, (uint32_t)arr20 + (idx4a << 2));
    c->x[2] = 3ull;
    c->x[3] = sp;
    c->x[4] = (uint64_t)sz;
    t30_call_hle(c, hle_game_028fb070, 0x028fb070ull, 0x0292cff8ull);
    c->sp = saved_sp;
}

// Inline 0x0292e990: nn::ui2d::Pane::GetVertexPos (25i pure FP leaf)
ACNH_ALWAYS_INLINE void t30_pane_get_vtx_pos_inline(const uint8_t *m, uint32_t pane,
                                                    float *out_x, float *out_y) {
    uint8_t  b5b = m_ld8(m, pane + 0x5bu);
    uint32_t hx  = b5b & 3u;
    float    vx;
    if (hx == 2u) {
        vx = t30_fneg_f32(m_ldf32(m, pane + 0x50u));
    } else if (hx == 0u) {
        vx = m_ldf32(m, pane + 0x50u) * -0.5f;
    } else {
        vx = 0.0f;
    }
    uint32_t vy_sel = (b5b >> 2) & 3u;
    float    vy;
    if (vy_sel == 2u) {
        vy = m_ldf32(m, pane + 0x54u);
    } else if (vy_sel == 0u) {
        vy = m_ldf32(m, pane + 0x54u) * 0.5f;
    } else {
        vy = 0.0f;
    }
    *out_x = vx;
    *out_y = vy;
}
#else
#define t30_call_hle(c, fn, addr, ret_lr) t30_call((c), (addr), (ret_lr))
#define t30_tailcall_hle(c, fn, addr)     t30_tailcall((c), (addr))
#endif

// ============================================================================
// 1. 0x02a27e80: agl::lyr::RenderDisplay::draw (88 insns, COLD main_p6)
// ============================================================================
void hle_game_02a27e80(Cpu *c) {
#if !defined(GAME_HOT_HLE_STANDALONE)
    const int ph_main = (g_acnh_phase_timers.main_cpu == (const void *)c);
    if (ph_main) {
        t12_eui_calc_join_if_pending();
    }
#if ACNH_PHASE_TIMERS
    const int      ph_on = ph_main;
    const uint64_t ph_t0 = ph_on ? wiiu_time_ns() : 0ull;
#endif
#endif
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xb0ull;
    c->sp             = sp;

    uint64_t x20     = c->x[0];
    uint64_t x23     = c->x[1];
    uint64_t x19     = c->x[2];
    uint64_t x3_orig = c->x[3];
    uint32_t w21     = (uint32_t)x3_orig;
    uint64_t x22     = x20 + 0x10ull;

    uint32_t flags = m_ld32(m, (uint32_t)x20 + 0x710u);
    c->x[0] = sp + 8ull;
    c->x[1] = x23;
    c->x[2] = (uint64_t)m_ld8(m, (uint32_t)x20 + 8u);
    c->x[3] = x3_orig;
    c->x[4] = x22;
    c->x[5] = (uint64_t)((flags >> 3) & 1u);
    c->x[6] = x19;
    t30_call_hle(c, hle_game_02a2b710, 0x02a2b710ull, 0x02a27eccull);

    c->x[0] = x19 + 0x50ull;
    c->x[1] = x23;
    c->x[2] = x22;
    t30_call_hle(c, hle_game_029a9960, 0x029a9960ull, 0x02a27edcull);

    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x48u);
        c->x[0] = x19;
        c->x[1] = sp + 8ull;
        t30_call(c, fn, 0x02a27ef0ull);
    }

    c->x[0] = x19;
    c->x[1] = sp + 8ull;
    t30_call(c, 0x02a26080ull, 0x02a27efcull);

    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x20u);
        c->x[0] = x19;
        t30_call(c, fn, 0x02a27f0cull);
    }

    int32_t step_cnt = (int32_t)(uint32_t)c->x[0];
    if (step_cnt >= 1) {
        uint32_t w24 = (uint32_t)step_cnt;
        uint32_t w25 = 0u;
        do {
            uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x80u);
            c->x[0] = x19;
            c->x[1] = (uint64_t)w25;
            t30_call(c, fn, 0x02a27f30ull);

            uint32_t fl = m_ld32(m, (uint32_t)x20 + 0x710u);
            c->x[0] = sp + 8ull;
            c->x[1] = x23;
            c->x[2] = (uint64_t)m_ld8(m, (uint32_t)x20 + 8u);
            c->x[3] = (uint64_t)w21;
            c->x[4] = x22;
            c->x[5] = (uint64_t)((fl >> 3) & 1u);
            c->x[6] = x19;
            t30_call_hle(c, hle_game_02a2b710, 0x02a2b710ull, 0x02a27f54ull);

            m_st32(m, (uint32_t)sp + 8u, w25);
            c->x[0] = x19;
            c->x[1] = sp + 8ull;
            t30_call_hle(c, hle_game_02a26100, 0x02a26100ull, 0x02a27f64ull);

            w25 += 1u;
        } while (w25 != w24);
    }

    {
        uint32_t fl = m_ld32(m, (uint32_t)x20 + 0x710u);
        c->x[0] = sp + 8ull;
        c->x[1] = x23;
        c->x[2] = (uint64_t)m_ld8(m, (uint32_t)x20 + 8u);
        c->x[3] = (uint64_t)w21;
        c->x[4] = x22;
        c->x[5] = (uint64_t)((fl >> 3) & 1u);
        c->x[6] = x19;
        t30_call_hle(c, hle_game_02a2b710, 0x02a2b710ull, 0x02a27f94ull);
    }

    if ((m_ld32(m, (uint32_t)x20 + 0x710u) & 0x28u) == 0x28u) {
        c->x[0] = x19;
        c->x[1] = sp + 8ull;
        t30_call(c, 0x02a261f0ull, 0x02a27fb0ull);
    }

    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x70u);
        c->x[0] = x19;
        c->x[1] = sp + 8ull;
        t30_call(c, fn, 0x02a27fc4ull);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
#if !defined(GAME_HOT_HLE_STANDALONE) && ACNH_PHASE_TIMERS
    if (ph_on) {
        acnh_phase_acc(ACNH_PH_RDR_DRAW, wiiu_time_ns() - ph_t0);
    }
#endif
}

// ============================================================================
// 2. 0x01fe5d70: MainScene::calc entry wrapper (18 insns, COLD main_p4)
// ============================================================================
void hle_game_01fe5d70(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0780u));
    t30_call_hle(c, hle_game_01794d20, 0x01794d20ull, 0x01fe5d90ull);

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0f28u));
    t30_call_hle(c, hle_game_01b12d20, 0x01b12d20ull, 0x01fe5da0ull);

    uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x90u);
    c->x[0]  = x19;
    c->x[30] = saved_lr;
#ifndef GAME_HOT_HLE_STANDALONE
    if (fn == 0x01fe5dc0ull) {
        hle_game_01fe5dc0(c);
        return;
    }
#endif
    t30_tailcall(c, fn);
}

// ============================================================================
// 3. 0x02c805d0: UI RenderStep draw callback (56 insns, COLD main_p7)
// ============================================================================
#ifndef GAME_HOT_HLE_STANDALONE
// Wave M M3.7: Read-only iterative visible-screen check for eui::Draw pass_id.
// Returns 0 ONLY when provably 0 screens in the screen tree will emit any draw
// work for pass_id (allowing 0x02c805d0 / 0x02dd44c0 to skip GraphicsContext
// 0x029a62e0 + 0x029a6380 init/apply and ScreenMgr::draw rwlock churn).
static int t30_has_visible_screen_for_pass(const uint8_t *m, uint32_t root_scr, uint32_t pass_id) {
    if (root_scr < (uint32_t)GUEST_LO) {
        return 1;
    }
    uint32_t stk[64];
    uint32_t sp_idx = 0u;
    stk[sp_idx++] = root_scr;
    while (sp_idx > 0u) {
        uint32_t s = stk[--sp_idx];
        if (s < (uint32_t)GUEST_LO) {
            return 1;
        }
        if (m_ld32(m, s + 0x48u) == 3u) {
            continue; // Exact ScreenMgr::draw:1055 hidden-subtree skip
        }
        uint32_t vt = m_ldp32(m, s);
        if (vt < (uint32_t)GUEST_LO) {
            return 1;
        }
        uint64_t fn = m_ld64(m, vt + 0x78u);
        if (fn != 0x02da5780ull) {
            return 1; // Custom Screen::draw override -> conservatively draw
        }
        if (m_ld8(m, s + 0x21eu) != 0u && m_ld32(m, s + 0x218u) == pass_id) {
            if (m_ld8(m, s + 0x21cu) != 0u) {
                if (m_ld64(m, s + 0x1d0u) != ((uint64_t)s + 0x1c8ull)) {
                    return 1;
                }
            } else {
                if (m_ld64(m, s + 0x1e8u) != ((uint64_t)s + 0x1e0ull) &&
                    !t30_vis_is_zero(s_t30_scr_vis, s, t30_eui_load_gen())) {
                    return 1;
                }
            }
        }
        uint64_t head = (uint64_t)s + 0x60ull;
        uint64_t node = m_ld64(m, s + 0x68u);
        if (node != head) {
            int64_t  off     = (int64_t)(int32_t)m_ld32(m, s + 0x74u);
            uint64_t end_obj = head - (uint64_t)off;
            uint64_t cur_obj = node - (uint64_t)off;
            uint32_t guard   = 0u;
            do {
                if (sp_idx >= 64u || ++guard > 128u) {
                    return 1;
                }
                stk[sp_idx++] = (uint32_t)cur_obj;
                uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
                cur_obj = next_node - (uint64_t)off;
            } while (cur_obj != end_obj);
        }
    }
    return 0;
}
#endif

void hle_game_02c805d0(Cpu *c) {
    uint8_t *m = c->mem;
    if (m_ld8(m, m_ldp32(m, 0x0431d460u)) != 0u) {
        return;
    }

    uint64_t x20  = c->x[0];
    uint64_t x19  = c->x[1];
#ifndef GAME_HOT_HLE_STANDALONE
    if (g_acnh_phase_timers.main_cpu == (const void *)c) {
        t12_eui_calc_join_if_pending();
    }
    {
        uint32_t ui_mgr   = m_ldp32(m, m_ldp32(m, 0x042d0c80u));
        uint32_t root_scr = (ui_mgr >= (uint32_t)GUEST_LO) ? m_ldp32(m, ui_mgr + 0x448u) : 0u;
        uint32_t pass_id  = m_ld32(m, (uint32_t)x19 + 0x28u);
        if (root_scr >= (uint32_t)GUEST_LO &&
            !t30_has_visible_screen_for_pass(m, root_scr, pass_id)) {
            return;
        }
    }
#endif
    uint32_t diff = (uint32_t)m_ld8(m, (uint32_t)x20 + 0x202u) - 1u;
    if (diff > 1u) {
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0c80u));
        c->x[1] = x19;
        c->x[2] = 0ull;
        t30_tailcall_hle(c, hle_game_02dd44c0, 0x02dd44c0ull);
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x100ull;
    c->sp             = sp;

    uint64_t x21 = sp + 0x58ull;
    c->x[0] = x21;
    t30_call(c, 0x029a62e0ull, 0x02c80618ull);

    m_st16(m, (uint32_t)sp + 0x58u, 0u);
    m_st8(m, (uint32_t)sp + 0xbdu, 0u);

    c->x[0] = x21;
    c->x[1] = m_ld64(m, (uint32_t)x19 + 0x50u);
    t30_call_hle(c, hle_game_029a6380, 0x029a6380ull, 0x02c8062cull);

    m_st64(m, (uint32_t)sp + 0x40u, 0ull);
    m_st64(m, (uint32_t)sp + 0x48u, m_ld64(m, (uint32_t)x19 + 0x50u));
    m_st8(m, (uint32_t)sp + 0x50u, 0u);

    uint64_t p220 = m_ld64(m, (uint32_t)x20 + 0x220u);
    uint64_t base = (p220 == 0ull) ? x20 : p220;
    uint64_t cam  = base + 0x380ull;
    m_st64(m, (uint32_t)sp + 0x28u, cam);
    m_st64(m, (uint32_t)sp + 0x30u, x21);

    c->x[0] = sp;
    c->x[1] = cam;
    t30_call(c, 0x029a9880ull, 0x02c80658ull);

    m_st64(m, (uint32_t)sp + 0x38u, sp);

    c->x[0] = m_ld64(m, m_ldp32(m, 0x042d0c80u));
    c->x[1] = x19;
    c->x[2] = sp + 0x28ull;
    t30_call_hle(c, hle_game_02dd4560, 0x02dd4560ull, 0x02c80674ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 4. 0x02dd44c0: eui::Draw (38 insns, COLD main_p7)
// ============================================================================
void hle_game_02dd44c0(Cpu *c) {
#if !defined(GAME_HOT_HLE_STANDALONE)
    const int ph_main = (g_acnh_phase_timers.main_cpu == (const void *)c);
    if (ph_main) {
        t12_eui_calc_join_if_pending();
    }
    bool     _c1_ui      = ACNH_C1_IS_MAIN_CPU(c);
    ACNH_C1_BEGIN();
#if ACNH_PHASE_TIMERS
    const uint64_t ph_t0 = ph_main ? wiiu_time_ns() : 0ull;
#endif
#endif
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xf0ull;
    c->sp             = sp;

    uint64_t x20 = c->x[0];
    uint64_t x19 = c->x[1];
    uint64_t x21 = c->x[2];
#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint32_t root_scr = m_ldp32(m, (uint32_t)x20 + 0x448u);
        uint32_t pass_id  = m_ld32(m, (uint32_t)x19 + 0x28u);
        if (root_scr >= (uint32_t)GUEST_LO &&
            !t30_has_visible_screen_for_pass(m, root_scr, pass_id)) {
            c->sp    = saved_sp;
            c->x[30] = saved_lr;
#if ACNH_PHASE_TIMERS
            if (ph_main) acnh_phase_acc(ACNH_PH_EUI_DRAW, wiiu_time_ns() - ph_t0);
#endif
            if (_c1_ui) ACNH_C1_END(ACNH_C1_UI);
            return;
        }
    }
#endif

    c->x[0] = sp + 0x48ull;
    t30_call(c, 0x029a62e0ull, 0x02dd44e8ull);

    if (x21 == 0ull) {
        m_st16(m, (uint32_t)sp + 0x48u, 0u);
        m_st8(m, (uint32_t)sp + 0xadu, 0u);
        x21 = sp + 0x48ull;
        c->x[0] = x21;
        c->x[1] = m_ld64(m, (uint32_t)x19 + 0x50u);
        t30_call_hle(c, hle_game_029a6380, 0x029a6380ull, 0x02dd4504ull);
    }

    m_st8(m, (uint32_t)sp + 0x40u, 0u);
    m_st64(m, (uint32_t)sp + 0x30u, 0ull);
    uint64_t p10 = m_ld64(m, (uint32_t)x19 + 0x10u);
    uint64_t p18 = m_ld64(m, (uint32_t)x19 + 0x18u);
    uint64_t cam = (p18 == 0ull) ? p10 : p18;
    m_st64(m, (uint32_t)sp + 0x18u, cam);
    m_st64(m, (uint32_t)sp + 0x20u, x21);
    m_st64(m, (uint32_t)sp + 0x28u, m_ld64(m, (uint32_t)x19 + 0x20u) + 0x28ull);
    m_st64(m, (uint32_t)sp + 0x38u, m_ld64(m, (uint32_t)x19 + 0x50u));
    m_st64(m, (uint32_t)sp + 8u, x19);
    m_st64(m, (uint32_t)sp + 0x10u, sp + 0x18ull);

    c->x[0] = m_ld64(m, (uint32_t)x20 + 0x448u);
    c->x[1] = sp + 8ull;
    t30_call_hle(c, hle_game_02da4db0, 0x02da4db0ull, 0x02dd4544ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
#if !defined(GAME_HOT_HLE_STANDALONE)
#if ACNH_PHASE_TIMERS
    if (ph_main) acnh_phase_acc(ACNH_PH_EUI_DRAW, wiiu_time_ns() - ph_t0);
#endif
    if (_c1_ui) ACNH_C1_END(ACNH_C1_UI);
#endif
}

// ============================================================================
// 5. 0x02dd4560: eui::Draw inner (10 insns, COLD main_p7)
// ============================================================================
void hle_game_02dd4560(Cpu *c) {
#if !defined(GAME_HOT_HLE_STANDALONE)
    const int ph_main = (g_acnh_phase_timers.main_cpu == (const void *)c);
    if (ph_main) {
        t12_eui_calc_join_if_pending();
    }
    bool     _c1_ui      = ACNH_C1_IS_MAIN_CPU(c);
    ACNH_C1_BEGIN();
#if ACNH_PHASE_TIMERS
    const uint64_t ph_t0 = ph_main ? wiiu_time_ns() : 0ull;
#endif
#endif
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x20ull;
    c->sp             = sp;

    uint64_t ui_mgr_va = c->x[0];
    m_st64(m, (uint32_t)sp, c->x[1]);
    m_st64(m, (uint32_t)sp + 8u, c->x[2]);
    c->x[0] = m_ld64(m, (uint32_t)ui_mgr_va + 0x448u);
    c->x[1] = sp;
    t30_call_hle(c, hle_game_02da4db0, 0x02da4db0ull, 0x02dd457cull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
#if !defined(GAME_HOT_HLE_STANDALONE)
#if ACNH_PHASE_TIMERS
    if (ph_main) acnh_phase_acc(ACNH_PH_EUI_DRAW, wiiu_time_ns() - ph_t0);
#endif
    if (_c1_ui) ACNH_C1_END(ACNH_C1_UI);
#endif
}

// ============================================================================
// 6. 0x02da4db0: eui::ScreenMgr::draw (41 insns, COLD main_p7)
// ============================================================================
void hle_game_02da4db0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x21     = c->x[0];
    if (m_ld32(m, (uint32_t)x21 + 0x48u) == 3u) {
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[1];
    uint64_t x20      = x21 + 0x110ull;

#ifndef GAME_HOT_HLE_STANDALONE
    c->x[0] = x20;
    t30_rwlock_read_lock_inline(c, x20);

    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x21) + 0x78u);
        c->x[0] = x21;
        c->x[1] = x19;
        if (fn == 0x02da5780ull) {
            c->x[30] = 0x02da4dfcull;
            hle_game_02da5780(c);
        } else {
            t30_call(c, fn, 0x02da4dfcull);
        }
    }
#else
    c->x[0] = x20;
    t30_call(c, 0x029a3520ull, 0x02da4de8ull);

    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x21) + 0x78u);
        c->x[0] = x21;
        c->x[1] = x19;
        t30_call(c, fn, 0x02da4dfcull);
    }
#endif

    uint64_t head = x21 + 0x60ull;
    uint64_t node = m_ld64(m, (uint32_t)x21 + 0x68u);
    if (node != head) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x21 + 0x74u);
        uint64_t end_obj = head - (uint64_t)off;
        uint64_t cur_obj = node - (uint64_t)off;
        do {
            c->x[0] = cur_obj;
            c->x[1] = x19;
            t30_call_hle(c, hle_game_02da4db0, 0x02da4db0ull, 0x02da4e28ull);

            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    c->x[30] = saved_lr;
#ifndef GAME_HOT_HLE_STANDALONE
    c->x[0] = x20;
    t30_rwlock_read_unlock_inline(c, x20);
#else
    c->x[0] = x20;
    t30_tailcall(c, 0x029a35d0ull);
#endif
}

// ============================================================================
// 7. 0x02b58190: eui::TextBox::DrawSelf (5 insns, COLD main_p7)
// ============================================================================
void hle_game_02b58190(Cpu *c) {
    if (m_ld8(c->mem, (uint32_t)c->x[0] + 0x15cu) != 2u) {
        return;
    }
    t30_tailcall_hle(c, hle_game_0293c550, 0x0293c550ull);
}

// ============================================================================
// 8. 0x0293c550: nn::ui2d::TextBox::DrawSelf (39 insns, COLD main_p6)
// ============================================================================
void hle_game_0293c550(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x21 = c->x[0];

    if (m_ld16(m, (uint32_t)x21 + 0x112u) == 0u) {
        return;
    }
    if (m_ld64(m, (uint32_t)x21 + 0xf0u) == 0ull) {
        return;
    }
    uint64_t mat = m_ld64(m, (uint32_t)x21 + 0x140u);
    if (mat == 0ull) {
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[1];
    uint64_t x20      = c->x[2];

    c->x[0] = mat;
    c->x[1] = x20;
    t30_call_hle(c, hle_game_0292d2b0, 0x0292d2b0ull, 0x0293c58cull);

    if ((m_ld8(m, (uint32_t)x21 + 0x62u) & 2u) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        uint64_t r = t30_get_blend_state_inline(m_ld64(m, (uint32_t)x19 + 0xb8u), 1u);
        c->x[0] = x20;
        c->x[1] = r;
        t30_call_hle(c, hle_game_028fa490, 0x028fa490ull, 0x0293c5acull);
#else
        c->x[0] = m_ld64(m, (uint32_t)x19 + 0xb8u);
        c->x[1] = 1ull;
        t30_call(c, 0x02917f90ull, 0x0293c5a0ull);
        uint64_t r = c->x[0];
        c->x[0] = x20;
        c->x[1] = r;
        t30_call(c, 0x028fa490ull, 0x0293c5acull);
#endif
    }

    uint64_t x22 = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0xb8u) + 0x80u);
#ifndef GAME_HOT_HLE_STANDALONE
    t30_drawinfo_reset_cache_inline(m, x19);
#else
    c->x[0] = x19;
    t30_call(c, 0x02916c60ull, 0x0293c5bcull);
#endif

    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x22) + 0x20u);
        c->x[0] = x22;
        c->x[1] = x20;
        c->x[2] = m_ld64(m, (uint32_t)x21 + 0x148u);
#ifndef GAME_HOT_HLE_STANDALONE
        if (fn == 0x0290f010ull) {
            c->x[30] = 0x0293c5d4ull;
            hle_game_0290f010(c);
        } else {
            t30_call(c, fn, 0x0293c5d4ull);
        }
#else
        t30_call(c, fn, 0x0293c5d4ull);
#endif
    }

    m_st8(m, (uint32_t)x19 + 0x18cu, 1u);
    c->x[30] = saved_lr;
}

// ============================================================================
// 9. 0x0292d2b0: nn::ui2d::Material::SetupGX (49 insns, COLD main_p6)
// ============================================================================
void hle_game_0292d2b0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x19     = c->x[0];
    uint64_t x20     = c->x[1];
    uint32_t w8      = m_ld32(m, (uint32_t)x19 + 0x10u);

    if ((w8 & (1u << 9)) == 0u) {
        c->x[0] = x20;
        c->x[1] = m_ld64(m, (uint32_t)x19 + 0x40u);
        t30_tailcall_hle(c, hle_game_028fa490, 0x028fa490ull);
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t x10      = ((uint64_t)(w8 & 3u)) << 4;
    uint64_t x11      = (uint64_t)((w8 >> 2) & 3u);
    uint64_t off      = x11 * 0x14ull + (x10 + (uint64_t)(w8 & 0x30u));
    uint64_t x21      = m_ld64(m, (uint32_t)x19 + 0x18u) + off;
    uint64_t x22      = m_ld64(m, 0x043184e8u);

    uint32_t idx = m_ld8(m, (uint32_t)x21);
    c->x[0] = m_ld64(m, (uint32_t)x19 + 0x40u) + 8ull;
    c->x[1] = (uint64_t)m_ld32(m, 0x039ee840u + (idx << 2));
    t30_call(c, m_ld64(m, (uint32_t)x22), 0x0292d330ull);

    {
        uint64_t fn2 = m_ld64(m, m_ldp32(m, 0x04318858u));
        v_set_u32_zero_hi(c, 0u, m_ld32(m, (uint32_t)x21 + 4u));
        c->x[0] = m_ld64(m, (uint32_t)x20 + 0xb8u);
        t30_call(c, fn2, 0x0292d348ull);
    }

    c->x[0] = x20;
    c->x[1] = m_ld64(m, (uint32_t)x19 + 0x40u);
    t30_call_hle(c, hle_game_028fa490, 0x028fa490ull, 0x0292d354ull);

    uint64_t fn3 = m_ld64(m, (uint32_t)x22);
    c->x[0]  = m_ld64(m, (uint32_t)x19 + 0x40u) + 8ull;
    c->x[1]  = 8ull;
    c->x[2]  = fn3;
    c->x[30] = saved_lr;
    t30_tailcall(c, fn3);
}

// ============================================================================
// 10. 0x0290f010: nn::font::RectDrawer::Draw (72 insns, COLD main_p6)
// ============================================================================
void hle_game_0290f010(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x20 = c->x[0];
    uint64_t x19 = c->x[1];
    uint64_t x22 = c->x[2];

    if ((int32_t)m_ld32(m, (uint32_t)x22 + 0x98u) < 1) {
        return;
    }
    uint64_t p_b0 = m_ld64(m, (uint32_t)x22 + 0xb0u);
    if ((m_ld8(m, (uint32_t)p_b0) & 2u) != 0u) {
        return;
    }
    if ((int32_t)m_ld32(m, (uint32_t)x20 + 0x8cu) < (int32_t)m_ld32(m, (uint32_t)x22 + 0x9cu)) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x60ull;
    c->sp             = sp;

    uint64_t p10   = m_ld64(m, (uint32_t)p_b0 + 0x10u);
    int64_t  idx30 = (int64_t)(int32_t)m_ld32(m, (uint32_t)p_b0 + 0x30u);
    uint64_t entry = p10 + ((uint64_t)idx30 << 4);
    uint64_t e0    = m_ld64(m, (uint32_t)entry);
    uint64_t e1    = m_ld64(m, (uint32_t)entry + 8u);

    uint64_t x21  = x22 + 0x10ull;
    uint32_t off0 = m_ld32(m, (uint32_t)x22);
    uint32_t off4 = m_ld32(m, (uint32_t)x22 + 4u);
    uint32_t w23  = m_ld32(m, (uint32_t)x22 + 8u);

    m_st64(m, (uint32_t)sp + 0x10u, e0 + (uint64_t)off0);
    m_st64(m, (uint32_t)sp + 0x18u, e1);
    m_st64(m, (uint32_t)sp, e0 + (uint64_t)off4);
    m_st64(m, (uint32_t)sp + 8u, e1);

    if (m_ld8(m, (uint32_t)x22 + 0xb9u) != 0u) {
        c->x[0] = x20;
        c->x[1] = x19;
        c->x[2] = x21;
        c->x[3] = (uint64_t)(w23 & 0xfffffffeu);
        c->x[4] = sp + 0x10ull;
        c->x[5] = sp;
        t30_call_hle(c, hle_game_0290f130, 0x0290f130ull, 0x0290f0c0ull);

        uint64_t align   = m_ld64(m, m_ldp32(m, (uint32_t)x22 + 0xb0u) + 0x20u);
        uint64_t aligned = (align + 0x7full) & (0ull - align);
        m_st64(m, (uint32_t)sp + 0x10u, aligned + m_ld64(m, (uint32_t)sp + 0x10u));

        c->x[0] = x20;
        c->x[1] = x19;
        c->x[2] = x21;
        c->x[3] = (uint64_t)(w23 | 1u);
        c->x[4] = sp + 0x10ull;
        c->x[5] = sp;
        t30_call_hle(c, hle_game_0290f130, 0x0290f130ull, 0x0290f118ull);
    } else {
        c->x[0] = x20;
        c->x[1] = x19;
        c->x[2] = x21;
        c->x[3] = (uint64_t)w23;
        c->x[4] = sp + 0x10ull;
        c->x[5] = sp;
        t30_call_hle(c, hle_game_0290f130, 0x0290f130ull, 0x0290f118ull);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 11. 0x0290f130: nn::font::RectDrawer::DrawImpl (167 insns, COLD main_p6)
// ============================================================================
void hle_game_0290f130(Cpu *c) {
    uint8_t *m      = c->mem;
    uint64_t x22    = c->x[0];
    uint64_t x21    = c->x[1];
    uint64_t x2_arg = c->x[2];
    uint32_t w20    = (uint32_t)c->x[3];
    uint64_t x4_arg = c->x[4];
    uint64_t x5_arg = c->x[5];

    uint32_t cnt = m_ld32(m, (uint32_t)x2_arg + 0x80u);
    if (cnt == 0u) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xd0ull;
    c->sp             = sp;

    m_st64(m, (uint32_t)sp + 0x60u, m_ld64(m, (uint32_t)x5_arg));
    m_st64(m, (uint32_t)sp + 0x68u, m_ld64(m, (uint32_t)x5_arg + 8u));

    uint32_t w26        = ((w20 & 1u) != 0u) ? 2u : 1u;
    uint64_t stride_mul = ((w20 & 4u) != 0u) ? 0x60ull : 0x40ull;
    uint32_t shift_amt  = (w20 >> 1) & 1u;
    uint32_t w25        = 4u | (w20 & 1u);

    uint64_t p_270 = x22 + 0x270ull;
    uint64_t p_408 = x22 + 0x408ull;
    uint64_t p_300 = x22 + 0x300ull;
    uint64_t p_348 = x22 + 0x348ull;
    uint64_t p_2b8 = x22 + 0x2b8ull;

    uint64_t x19 = x2_arg + 8ull;
    uint32_t w24 = 7u;
    uint64_t x23 = (uint64_t)cnt;

    do {
        uint32_t w8 = m_ld32(m, (uint32_t)x19);
        if (w8 != 0u) {
            uint32_t flags = m_ld32(m, (uint32_t)x19 + 4u);
            uint32_t w28;
            if ((w20 & 4u) != 0u) {
                w28 = ((flags & 2u) == 0u) ? 3u : w25;
            } else {
                w28 = ((flags & 2u) != 0u) ? w26 : 0u;
            }
            uint32_t w27 = w28;

            if (w28 != w24) {
                c->x[0] = m_ld64(m, (uint32_t)x22 + 8u);
                t30_call(c, 0x032101b0ull, 0x0290f210ull);
                uint64_t r0 = c->x[0];

                uint64_t base_20 = m_ld64(m, (uint32_t)r0 + 0x20u);
                uint32_t idx_10  = m_ld32(m, (uint32_t)x22 + 0x10u);
                uint64_t tbl     = m_ld64(m, 0x04318ad0u);
                uint64_t off_9   = m_ld64(m, (uint32_t)tbl + (idx_10 << 3));
                uint64_t sh_obj  = m_ld64(m, (uint32_t)(base_20 + ((uint64_t)w27 << 6) + off_9));

                c->x[0] = x21;
                c->x[1] = m_ld64(m, (uint32_t)sh_obj + 0x68u);
                c->x[2] = 0x3full;
                t30_call_hle(c, hle_game_028fa680, 0x028fa680ull, 0x0290f240ull);

                c->x[0] = x21;
                c->x[1] = x22 + ((uint64_t)w27 << 5) + 0x90ull;
                t30_call_hle(c, hle_game_028fa620, 0x028fa620ull, 0x0290f250ull);

                m_st64(m, (uint32_t)sp + 0x50u, 0ull);
                m_st64(m, (uint32_t)sp + 0x58u, 0ull);
                c->x[0] = p_270;
                c->x[1] = sp + 0x50ull;
                t30_call_hle(c, hle_game_028fa0e0, 0x028fa0e0ull, 0x0290f260ull);

                uint32_t slot28 = (uint32_t)x22 + (w28 << 2);
                c->x[0] = x21;
                c->x[1] = (uint64_t)m_ld32(m, slot28 + 0x14u);
                c->x[2] = sp + 0x50ull;
                c->x[3] = 0x1cull;
                c->x[4] = 0x70ull;
                t30_call_hle(c, hle_game_028fa790, 0x028fa790ull, 0x0290f27cull);

                c->x[0] = x21;
                c->x[1] = (uint64_t)m_ld32(m, slot28 + 0x14u);
                c->x[2] = 0ull;
                c->x[3] = x4_arg;
                c->x[4] = 0x80ull;
                t30_call_hle(c, hle_game_028fb070, 0x028fb070ull, 0x0290f2a4ull);

                c->x[0] = x21;
                c->x[1] = (uint64_t)m_ld32(m, slot28 + 0x44u);
                c->x[2] = 4ull;
                c->x[3] = x4_arg;
                c->x[4] = 0x80ull;
                t30_call_hle(c, hle_game_028fb070, 0x028fb070ull, 0x0290f2ccull);

                w8  = m_ld32(m, (uint32_t)x19);
                w24 = w28;
            }

            uint64_t vbuf_sz = (stride_mul * (uint64_t)w8) << shift_amt;
            uint32_t slot27  = (uint32_t)x22 + (w27 << 2);
            c->x[0] = x21;
            c->x[1] = (uint64_t)m_ld32(m, slot27 + 0x2cu);
            c->x[2] = 0ull;
            c->x[3] = sp + 0x60ull;
            c->x[4] = vbuf_sz;
            t30_call_hle(c, hle_game_028fb0e0, 0x028fb0e0ull, 0x0290f304ull);

            m_st64(m, (uint32_t)sp + 0x60u, m_ld64(m, (uint32_t)sp + 0x60u) + vbuf_sz);

            uint64_t tex_obj = m_ld64(m, (uint32_t)x19 - 8u);
            c->x[0] = x21;
            c->x[1] = (uint64_t)m_ld32(m, slot27 + 0x74u);
            c->x[2] = 4ull;
            c->x[3] = tex_obj + 0x20ull;
            c->x[4] = p_408;
            t30_call_hle(c, hle_game_028faff0, 0x028faff0ull, 0x0290f32cull);

            m_st64(m, (uint32_t)sp + 0x50u, 0ull);
            m_st64(m, (uint32_t)sp + 0x58u, 0ull);
            c->x[0] = ((m_ld8(m, (uint32_t)x19 + 4u) & 1u) != 0u) ? p_300 : p_348;
            c->x[1] = sp + 0x50ull;
            t30_call_hle(c, hle_game_028fa0e0, 0x028fa0e0ull, 0x0290f34cull);

            c->x[0] = x21;
            c->x[1] = (uint64_t)m_ld32(m, slot27 + 0x5cu);
            c->x[2] = 4ull;
            c->x[3] = sp + 0x50ull;
            c->x[4] = 4ull;
            t30_call_hle(c, hle_game_028fb070, 0x028fb070ull, 0x0290f364ull);

            m_st64(m, (uint32_t)sp + 0x50u, 0ull);
            m_st64(m, (uint32_t)sp + 0x58u, 0ull);
            c->x[0] = p_2b8;
            c->x[1] = sp + 0x50ull;
            t30_call_hle(c, hle_game_028fa0e0, 0x028fa0e0ull, 0x0290f374ull);

            uint32_t inst_cnt = m_ld32(m, (uint32_t)x19) << shift_amt;
            c->x[0] = x21;
            c->x[1] = 3ull;
            c->x[2] = 1ull;
            c->x[3] = sp + 0x50ull;
            c->x[4] = 6ull;
            c->x[5] = 0ull;
            c->x[6] = (uint64_t)inst_cnt;
            c->x[7] = 0ull;
            t30_call_hle(c, hle_game_028fa2f0, 0x028fa2f0ull, 0x0290f3a0ull);
        }

        x19 += 0x10ull;
        x23 -= 1ull;
    } while (x23 != 0ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 12. 0x029369e0: nn::ui2d::Picture::DrawSelf inner helper (80 insns, COLD main_p6)
// ============================================================================
void hle_game_029369e0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x50ull;
    c->sp             = sp;

    uint64_t x21    = c->x[0];
    uint64_t x19    = c->x[1];
    uint64_t x20    = c->x[2];
    uint64_t x3_arg = c->x[3];
    uint64_t x22    = c->x[4];

    uint32_t d      = (uint32_t)m_ld8(m, (uint32_t)x3_arg + 0xau) - 1u;
    uint32_t w1_val = 0u;
    if (d <= 2u) {
        w1_val = m_ld32(m, 0x03a3bc18u + (d << 2));
    }

#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint64_t r = t30_get_blend_state_inline(m_ld64(m, (uint32_t)x19 + 0xb8u), w1_val);
        c->x[0] = x20;
        c->x[1] = r;
        t30_call_hle(c, hle_game_028fa490, 0x028fa490ull, 0x02936a44ull);
    }
#else
    c->x[0] = m_ld64(m, (uint32_t)x19 + 0xb8u);
    c->x[1] = (uint64_t)w1_val;
    t30_call(c, 0x02917f90ull, 0x02936a38ull);
    {
        uint64_t r = c->x[0];
        c->x[0] = x20;
        c->x[1] = r;
        t30_call(c, 0x028fa490ull, 0x02936a44ull);
    }
#endif

    {
        uint64_t c8    = m_ld64(m, (uint32_t)x19 + 0xc8u);
        int64_t  idx30 = (int64_t)(int32_t)m_ld32(m, (uint32_t)c8 + 0x30u);
        uint64_t entry = m_ld64(m, (uint32_t)c8 + 0x10u) + ((uint64_t)idx30 << 4);
        uint64_t e0    = m_ld64(m, (uint32_t)entry);
        uint64_t e1    = m_ld64(m, (uint32_t)entry + 8u);
        int64_t  off_c = (int64_t)(int32_t)m_ld32(m, (uint32_t)x22 + 0xcu);
        m_st64(m, (uint32_t)sp, e0 + (uint64_t)off_c);
        m_st64(m, (uint32_t)sp + 8u, e1);
    }

    c->x[0] = x21;
    t30_call(c, 0x0292ff10ull, 0x02936a70ull);
    uint64_t x23 = m_ld64(m, (uint32_t)c->x[0] + 0x20u);

    c->x[0] = x21;
    t30_call(c, 0x0292ff10ull, 0x02936a7cull);
    uint32_t idx4a = m_ld16(m, (uint32_t)c->x[0] + 0x4au);
    uint64_t arr18 = m_ld64(m, (uint32_t)x23 + 0x18u);

    c->x[0] = x20;
    c->x[1] = (uint64_t)m_ld32(m, (uint32_t)arr18 + (idx4a << 2));
    c->x[2] = 0ull;
    c->x[3] = sp;
    c->x[4] = 0x230ull;
    t30_call_hle(c, hle_game_028fb070, 0x028fb070ull, 0x02936a9cull);

    {
        uint64_t c8     = m_ld64(m, (uint32_t)x19 + 0xc8u);
        int64_t  idx30  = (int64_t)(int32_t)m_ld32(m, (uint32_t)c8 + 0x30u);
        uint64_t entry  = m_ld64(m, (uint32_t)c8 + 0x10u) + ((uint64_t)idx30 << 4);
        uint64_t e0     = m_ld64(m, (uint32_t)entry);
        uint64_t e1     = m_ld64(m, (uint32_t)entry + 8u);
        int64_t  off_10 = (int64_t)(int32_t)m_ld32(m, (uint32_t)x22 + 0x10u);
        m_st64(m, (uint32_t)sp, e0 + (uint64_t)off_10);
        m_st64(m, (uint32_t)sp + 8u, e1);
    }

    c->x[0] = x20;
    c->x[1] = (uint64_t)m_ld32(m, (uint32_t)x22 + 4u);
    c->x[2] = 4ull;
    c->x[3] = sp;
    c->x[4] = 0x120ull;
    t30_call_hle(c, hle_game_028fb070, 0x028fb070ull, 0x02936ad8ull);

#ifndef GAME_HOT_HLE_STANDALONE
    t30_drawinfo_draw_quad_inline(c, x20, x19);
#else
    c->x[0] = x20;
    c->x[1] = x19;
    t30_call(c, 0x02916840ull, 0x02936ae4ull);
#endif

    c->x[0] = x21;
    t30_call(c, 0x0292ff10ull, 0x02936aecull);
    c->x[1] = x20;
    t30_call_hle(c, hle_game_0292d2b0, 0x0292d2b0ull, 0x02936af4ull);

    c->x[0] = x21;
    t30_call(c, 0x0292ff10ull, 0x02936afcull);
#ifndef GAME_HOT_HLE_STANDALONE
    t30_mat_setup_ub_vtx_inline(c, c->x[0], x20, x19);
#else
    c->x[1] = x20;
    c->x[2] = x19;
    t30_call(c, 0x0292cf10ull, 0x02936b08ull);
#endif

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 13. 0x0294bee0: nn::ui2d::Window::DrawSelf (10 insns, COLD main_p6)
// ============================================================================
void hle_game_0294bee0(Cpu *c) {
    const uint8_t *m = c->mem;
    if ((m_ld8(m, m_ldp32(m, (uint32_t)c->x[1] + 0xc8u)) & 2u) != 0u) {
        return;
    }
    uint32_t x0 = (uint32_t)c->x[0];
    if ((m_ld8(m, x0 + 0x10au) & 2u) != 0u || m_ld32(m, x0 + 0x128u) != 0u) {
        t30_tailcall_hle(c, hle_game_0294baf0, 0x0294baf0ull);
    } else {
        t30_tailcall_hle(c, hle_game_0294bd90, 0x0294bd90ull);
    }
}

// ============================================================================
// 14. 0x0294baf0: nn::ui2d::Window::DrawSelf (batched/split path, 166 insns)
// ============================================================================
void hle_game_0294baf0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x60ull;
    c->sp             = sp;

    uint64_t x21 = c->x[0];
    uint64_t x19 = c->x[1];
    uint64_t x20 = c->x[2];

    uint64_t x22 = m_ld64(m, m_ldp32(m, (uint32_t)x21 + 0x110u) + 8u);
    if ((m_ld8(m, (uint32_t)x22 + 0x14u) & 3u) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        if (t30_drawinfo_check_shader_inline(m, x19,
                                             m_ld64(m, (uint32_t)x22 + 0x20u),
                                             m_ld16(m, (uint32_t)x22 + 0x4au)) != 0u) {
            t30_mat_setup_shader_inline(c, x22, x20, 0x0294bb4cull);
        }
        t30_drawinfo_setup_vb_inline(c, x19, x20);
#else
        c->x[0] = x19;
        c->x[1] = m_ld64(m, (uint32_t)x22 + 0x20u);
        c->x[2] = (uint64_t)m_ld16(m, (uint32_t)x22 + 0x4au);
        t30_call(c, 0x02916d90ull, 0x0294bb3cull);

        if ((c->x[0] & 1ull) != 0ull) {
            c->x[0] = x22;
            c->x[1] = x20;
            t30_call(c, 0x0292d380ull, 0x0294bb4cull);
        }

        c->x[0] = x19;
        c->x[1] = x20;
        t30_call(c, 0x02916d70ull, 0x0294bb58ull);
#endif

        c->x[0] = x22;
        c->x[1] = x20;
        c->x[2] = x19;
        t30_call_hle(c, hle_game_0292d010, 0x0292d010ull, 0x0294bb68ull);

        c->x[0] = x22;
        c->x[1] = x20;
        t30_call_hle(c, hle_game_0292d2b0, 0x0292d2b0ull, 0x0294bb74ull);

        if ((m_ld8(m, (uint32_t)x21 + 0x62u) & 2u) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
            t30_pane_setup_clip_blend_inline(c, x20, x19);
#else
            c->x[0] = x21;
            c->x[1] = x20;
            c->x[2] = x19;
            t30_call(c, 0x02930690ull, 0x0294bb8cull);
#endif
        }

        if (m_ld32(m, (uint32_t)x21 + 0x128u) != 0u) {
            c->x[0] = x22;
            c->x[1] = x19;
            c->x[2] = x20;
            t30_call_hle(c, hle_game_0292b810, 0x0292b810ull, 0x0294bba4ull);

#ifndef GAME_HOT_HLE_STANDALONE
            t30_mat_setup_ub_vtx_inline(c, x22, x20, x19);
            t30_mat_setup_ub_frag_inline(c, x22, x20, x19);
            t30_drawinfo_draw_quad_inline(c, x20, x19);
#else
            c->x[0] = x22;
            c->x[1] = x20;
            c->x[2] = x19;
            t30_call(c, 0x0292cf10ull, 0x0294bbb4ull);

            c->x[0] = x22;
            c->x[1] = x20;
            c->x[2] = x19;
            t30_call(c, 0x0292cf90ull, 0x0294bbc4ull);

            c->x[0] = x20;
            c->x[1] = x19;
            t30_call(c, 0x02916840ull, 0x0294bbd0ull);
#endif

            if (m_ld32(m, (uint32_t)x21 + 0x128u) != 0u) {
                uint64_t x23 = m_ld64(m, (uint32_t)x19 + 0xb8u) + 0x248ull;
                uint64_t x25 = 0ull;
                do {
                    uint64_t c8    = m_ld64(m, (uint32_t)x19 + 0xc8u);
                    int64_t  idx30 = (int64_t)(int32_t)m_ld32(m, (uint32_t)c8 + 0x30u);
                    uint64_t entry = m_ld64(m, (uint32_t)c8 + 0x10u) + ((uint64_t)idx30 << 4);
                    uint64_t e0    = m_ld64(m, (uint32_t)entry);
                    uint64_t e1    = m_ld64(m, (uint32_t)entry + 8u);
                    uint32_t u_off = m_ld32(m, m_ldp32(m, (uint32_t)x21 + 0x120u) + (uint32_t)(x25 << 2));
                    m_st64(m, (uint32_t)sp, e0 + (uint64_t)u_off);
                    m_st64(m, (uint32_t)sp + 8u, e1);

                    uint32_t idx4a = m_ld16(m, (uint32_t)x22 + 0x4au);
                    uint64_t arr18 = m_ld64(m, m_ldp32(m, (uint32_t)x22 + 0x20u) + 0x18u);
                    c->x[0] = x20;
                    c->x[1] = (uint64_t)m_ld32(m, (uint32_t)arr18 + (idx4a << 2));
                    c->x[2] = 0ull;
                    c->x[3] = sp;
                    c->x[4] = 0x230ull;
                    t30_call_hle(c, hle_game_028fb070, 0x028fb070ull, 0x0294bc38ull);

                    c->x[0] = x20;
                    c->x[1] = 3ull;
                    c->x[2] = 1ull;
                    c->x[3] = x23;
                    c->x[4] = 6ull;
                    c->x[5] = 0ull;
                    t30_call_hle(c, hle_game_028fa270, 0x028fa270ull, 0x0294bc54ull);

                    x25 += 1ull;
                } while (x25 < (uint64_t)m_ld32(m, (uint32_t)x21 + 0x128u));
            }
        } else {
            int8_t fcnt = (int8_t)m_ld8(m, (uint32_t)x21 + 0x109u);
            if (fcnt >= 1) {
                int64_t  i   = 0;
                uint32_t off = 8u;
                for (;;) {
                    uint64_t x24  = m_ld64(m, (uint32_t)x21 + 0x110u);
                    uint64_t fmat = m_ld64(m, (uint32_t)x24 + off);
                    if ((m_ld8(m, (uint32_t)fmat + 0x14u) & 3u) != 0u) {
                        c->x[0] = fmat;
                        c->x[1] = x19;
                        c->x[2] = x20;
                        t30_call_hle(c, hle_game_0292b810, 0x0292b810ull, 0x0294bc9cull);

#ifndef GAME_HOT_HLE_STANDALONE
                        t30_mat_setup_ub_vtx_inline(c, m_ld64(m, (uint32_t)x24 + off), x20, x19);
                        t30_mat_setup_ub_frag_inline(c, m_ld64(m, (uint32_t)x24 + off), x20, x19);
                        t30_drawinfo_draw_quad_inline(c, x20, x19);
#else
                        c->x[0] = m_ld64(m, (uint32_t)x24 + off);
                        c->x[1] = x20;
                        c->x[2] = x19;
                        t30_call(c, 0x0292cf10ull, 0x0294bcacull);

                        c->x[0] = m_ld64(m, (uint32_t)x24 + off);
                        c->x[1] = x20;
                        c->x[2] = x19;
                        t30_call(c, 0x0292cf90ull, 0x0294bcbcull);

                        c->x[0] = x20;
                        c->x[1] = x19;
                        t30_call(c, 0x02916840ull, 0x0294bcc8ull);
#endif

                        fcnt = (int8_t)m_ld8(m, (uint32_t)x21 + 0x109u);
                    }
                    i   += 1;
                    off += 0x10u;
                    if (i >= (int64_t)fcnt) {
                        break;
                    }
                }
            }
        }
    }

    if ((m_ld8(m, (uint32_t)x21 + 0x10au) & 4u) == 0u) {
        uint8_t mode = m_ld8(m, (uint32_t)x21 + 0x108u);
        if (mode == 0u) {
            c->x[0] = m_ld64(m, (uint32_t)x21 + 0x118u);
            c->x[1] = x19;
            c->x[2] = x20;
            t30_call_hle(c, hle_game_0292b810, 0x0292b810ull, 0x0294bd04ull);

#ifndef GAME_HOT_HLE_STANDALONE
            t30_drawinfo_setup_material_inline(c, x20, x19, m_ld64(m, (uint32_t)x21 + 0x118u));
            if ((m_ld8(m, (uint32_t)x21 + 0x62u) & 2u) != 0u) {
                t30_pane_setup_clip_blend_inline(c, x20, x19);
            }
            t30_drawinfo_draw_quad_inline(c, x20, x19);
#else
            c->x[0] = x20;
            c->x[1] = x19;
            c->x[2] = m_ld64(m, (uint32_t)x21 + 0x118u);
            t30_call(c, 0x029167d0ull, 0x0294bd14ull);

            if ((m_ld8(m, (uint32_t)x21 + 0x62u) & 2u) != 0u) {
                c->x[0] = x21;
                c->x[1] = x20;
                c->x[2] = x19;
                t30_call(c, 0x02930690ull, 0x0294bd2cull);
            }

            c->x[0] = x20;
            c->x[1] = x19;
            t30_call(c, 0x02916840ull, 0x0294bd6cull);
#endif
        } else if (mode == 1u) {
            c->x[0] = m_ld64(m, (uint32_t)x21 + 0x118u);
            c->x[1] = x19;
            c->x[2] = x20;
            t30_call_hle(c, hle_game_0292b810, 0x0292b810ull, 0x0294bd40ull);

#ifndef GAME_HOT_HLE_STANDALONE
            t30_mat_setup_ub_vtx_inline(c, m_ld64(m, (uint32_t)x21 + 0x118u), x20, x19);
            t30_mat_setup_ub_frag_inline(c, m_ld64(m, (uint32_t)x21 + 0x118u), x20, x19);
            t30_drawinfo_draw_quad_inline(c, x20, x19);
#else
            c->x[0] = m_ld64(m, (uint32_t)x21 + 0x118u);
            c->x[1] = x20;
            c->x[2] = x19;
            t30_call(c, 0x0292cf10ull, 0x0294bd50ull);

            c->x[0] = m_ld64(m, (uint32_t)x21 + 0x118u);
            c->x[1] = x20;
            c->x[2] = x19;
            t30_call(c, 0x0292cf90ull, 0x0294bd60ull);

            c->x[0] = x20;
            c->x[1] = x19;
            t30_call(c, 0x02916840ull, 0x0294bd6cull);
#endif
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 15. 0x0294bd90: nn::ui2d::Window::DrawSelf (per-frame path, 84 insns)
// ============================================================================
void hle_game_0294bd90(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x21      = c->x[0];
    uint64_t x19      = c->x[1];
    uint64_t x20      = c->x[2];

    int8_t fcnt = (int8_t)m_ld8(m, (uint32_t)x21 + 0x109u);
    if (fcnt >= 1) {
        int64_t  i   = 0;
        uint32_t off = 8u;
        for (;;) {
            uint64_t x25 = m_ld64(m, (uint32_t)x21 + 0x110u);
            uint64_t x22 = m_ld64(m, (uint32_t)x25 + off);
            if ((m_ld8(m, (uint32_t)x22 + 0x14u) & 3u) != 0u) {
                c->x[0] = x22;
                c->x[1] = x19;
                c->x[2] = x20;
                t30_call_hle(c, hle_game_0292b810, 0x0292b810ull, 0x0294bdecull);

#ifndef GAME_HOT_HLE_STANDALONE
                if (t30_drawinfo_check_shader_inline(m, x19,
                                                     m_ld64(m, (uint32_t)x22 + 0x20u),
                                                     m_ld16(m, (uint32_t)x22 + 0x4au)) != 0u) {
                    t30_mat_setup_shader_inline(c, x22, x20, 0x0294be0cull);
                }
                t30_drawinfo_setup_vb_inline(c, x19, x20);
#else
                c->x[0] = x19;
                c->x[1] = m_ld64(m, (uint32_t)x22 + 0x20u);
                c->x[2] = (uint64_t)m_ld16(m, (uint32_t)x22 + 0x4au);
                t30_call(c, 0x02916d90ull, 0x0294bdfcull);

                if ((c->x[0] & 1ull) != 0ull) {
                    c->x[0] = x22;
                    c->x[1] = x20;
                    t30_call(c, 0x0292d380ull, 0x0294be0cull);
                }

                c->x[0] = x19;
                c->x[1] = x20;
                t30_call(c, 0x02916d70ull, 0x0294be18ull);
#endif

                c->x[0] = m_ld64(m, (uint32_t)x25 + off);
                c->x[1] = x20;
                c->x[2] = x19;
                t30_call_hle(c, hle_game_0292cd70, 0x0292cd70ull, 0x0294be28ull);

                if ((m_ld8(m, (uint32_t)x21 + 0x62u) & 2u) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
                    t30_pane_setup_clip_blend_inline(c, x20, x19);
#else
                    c->x[0] = m_ld64(m, (uint32_t)x19 + 0xb8u);
                    c->x[1] = 1ull;
                    t30_call(c, 0x02917f90ull, 0x0294be3cull);
                    uint64_t r = c->x[0];
                    c->x[0] = x20;
                    c->x[1] = r;
                    t30_call(c, 0x028fa490ull, 0x0294be48ull);
#endif
                }

#ifndef GAME_HOT_HLE_STANDALONE
                t30_drawinfo_draw_quad_inline(c, x20, x19);
#else
                c->x[0] = x20;
                c->x[1] = x19;
                t30_call(c, 0x02916840ull, 0x0294be54ull);
#endif

                fcnt = (int8_t)m_ld8(m, (uint32_t)x21 + 0x109u);
            }
            i   += 1;
            off += 0x10u;
            if (i >= (int64_t)fcnt) {
                break;
            }
        }
    }

    if ((m_ld8(m, (uint32_t)x21 + 0x10au) & 4u) == 0u) {
        c->x[0] = m_ld64(m, (uint32_t)x21 + 0x118u);
        c->x[1] = x19;
        c->x[2] = x20;
        t30_call_hle(c, hle_game_0292b810, 0x0292b810ull, 0x0294be80ull);

#ifndef GAME_HOT_HLE_STANDALONE
        t30_drawinfo_setup_material_inline(c, x20, x19, m_ld64(m, (uint32_t)x21 + 0x118u));
        if ((m_ld8(m, (uint32_t)x21 + 0x62u) & 2u) != 0u) {
            t30_pane_setup_clip_blend_inline(c, x20, x19);
        }
        t30_drawinfo_draw_quad_inline(c, x20, x19);
        c->x[30] = saved_lr;
        return;
#else
        c->x[0] = x20;
        c->x[1] = x19;
        c->x[2] = m_ld64(m, (uint32_t)x21 + 0x118u);
        t30_call(c, 0x029167d0ull, 0x0294be90ull);

        if ((m_ld8(m, (uint32_t)x21 + 0x62u) & 2u) != 0u) {
            c->x[0] = x21;
            c->x[1] = x20;
            c->x[2] = x19;
            t30_call(c, 0x02930690ull, 0x0294bea8ull);
        }

        c->x[0]  = x20;
        c->x[1]  = x19;
        c->x[30] = saved_lr;
        t30_tailcall(c, 0x02916840ull);
        return;
#endif
    }

    c->x[30] = saved_lr;
}

#ifndef GAME_HOT_HLE_STANDALONE
// Latest observed eui::FontMgr epoch (*(uint32_t*)(x1_mgr + 0x38)), updated in
// eui::TextBox::Calculate (0x02b57f30) and mixed into s_t30_tb_print_cache keys.
static volatile uint32_t s_t30_x1_mgr_epoch = 0u;
#endif

// ============================================================================
// 16. 0x02b57f30: eui::TextBox::Calculate (51 insns, COLD main_p7)
// ============================================================================
void hle_game_02b57f30(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x22      = c->x[0];
    uint64_t x20      = c->x[1];
    uint64_t x19      = c->x[2];
    uint32_t w21      = (uint32_t)c->x[3];

    uint32_t p      = m_ldp32(m, (uint32_t)x19 + 0x20u);
    p               = m_ldp32(m, p + 0x40u);
    p               = m_ldp32(m, p + 0x10u);
    uint64_t x1_mgr = m_ld64(m, p + 0x38u);

    uint8_t state = m_ld8(m, (uint32_t)x22 + 0x15cu);
    if (state == 0u) {
        c->x[0] = x22;
        c->x[1] = x1_mgr;
        t30_call_hle(c, hle_game_02b58000, 0x02b58000ull, 0x02b57fc8ull);
    } else {
        uint32_t w8 = m_ld32(m, (uint32_t)x22 + 0x160u);
        uint32_t w9 = m_ld32(m, (uint32_t)x1_mgr + 0x38u);
        if (state == 1u) {
            if (w8 < w9) {
                if ((uint32_t)(w8 + 1u) < w9) {
                    c->x[0] = x22;
                    c->x[1] = x1_mgr;
                    t30_call_hle(c, hle_game_02b58000, 0x02b58000ull, 0x02b57fc8ull);
                } else {
                    m_st8(m, (uint32_t)x22 + 0x15cu, 2u);
                    m_st32(m, (uint32_t)x22 + 0x160u, m_ld32(m, (uint32_t)x1_mgr + 0x38u));
                    m_st16(m, (uint32_t)x22 + 0x114u,
                           (uint16_t)(m_ld16(m, (uint32_t)x22 + 0x114u) | 4u));
                }
            }
        } else {
            if (w8 < w9) {
                c->x[0] = x22;
                c->x[1] = x1_mgr;
                t30_call_hle(c, hle_game_02b58000, 0x02b58000ull, 0x02b57fc8ull);
            }
        }
    }

    if (m_ld8(m, (uint32_t)x22 + 0x15cu) != 2u) {
        m_st8(m, (uint32_t)x19 + 0x28u, 1u);
    }
#ifndef GAME_HOT_HLE_STANDALONE
    if (x1_mgr >= (uint64_t)GUEST_LO && x1_mgr < (uint64_t)GUEST_HI &&
        t30_va_ok((uint32_t)x1_mgr, 0x3cu)) {
        __atomic_store_n(&s_t30_x1_mgr_epoch, m_ld32(m, (uint32_t)x1_mgr + 0x38u),
                         __ATOMIC_RELEASE);
    }
#endif

    c->x[0]  = x22;
    c->x[1]  = x20;
    c->x[2]  = x19;
    c->x[3]  = (uint64_t)(w21 & 1u);
    c->x[30] = saved_lr;
    t30_tailcall_hle(c, hle_game_0293bc60, 0x0293bc60ull);
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q9 Eng 6 (Cut Q9-4A): Per-TextBox unchanged-string skip before PrintImpl_u16 (0x0290b7b0)
// in nn::ui2d::TextBox::Calculate (0x0293bc60). Per-core ([3][128], ZERO __thread!) with 32-bit
// even/odd seqlock cross-core probing (zero tearing, zero 64-bit atomics, zero lwarx/stwcx.).
// Verifies EVERY TextBox/Font/TagProcessor input AND verifies live DispStringBuffer (gcnt, lh,
// full glyph buffer FNV-1a) is still intact in guest RAM before skipping PrintImpl_u16!
#define T30_TB_PRINT_SLOTS 128u
#define T30_TB_PRINT_MASK  (T30_TB_PRINT_SLOTS - 1u)

typedef struct T30TbPrintCacheEnt {
    uint64_t str_hash;
    uint64_t out_glyph_hash;
    uint32_t seq;            // even = quiescent, odd = write in progress
    uint32_t heap_epoch;
    uint32_t tb_va;
    uint32_t disp_va;
    uint32_t disp_cap;
    uint32_t glyphs_ptr;
    uint32_t font_va;
    uint32_t font_vt;
    uint32_t font_epoch;
    uint32_t font_update_epoch;
    uint32_t font_mgr_epoch;
    uint32_t font_props;
    uint32_t tp_va;
    uint32_t tp_vt;
    uint32_t tp_orig_sy;
    uint32_t str_va;
    uint32_t fs_x;
    uint32_t fs_y;
    uint32_t box_w;
    uint32_t line_sp;
    uint32_t char_sp;
    uint32_t col_e8;
    uint32_t col_ec;
    uint32_t italic_118;
    uint32_t out_gcnt;
    uint32_t out_lh;
    uint32_t out_tp_2c;
    uint32_t out_tp_30;
    uint16_t str_len;
    uint16_t f114_clean;
    uint8_t  b115_bit0;
    uint8_t  b116;
    uint8_t  tp_flags;       // bit0=DialogTP(+0x70/74), bit1=LayoutTP(0x02b5a730), bit2=(tp_depth!=0)
    uint8_t  valid;
} T30TbPrintCacheEnt;

static T30TbPrintCacheEnt s_t30_tb_print_cache[3][T30_TB_PRINT_SLOTS];

static inline uint32_t t30_tb_print_mix_font_epoch(uint32_t f_ep, uint32_t u_ep,
                                                   uint32_t mgr_ep) {
    return f_ep ^ (u_ep * 0x9e3779b1u) ^ (mgr_ep * 0x85ebca6bu);
}

static inline uint64_t t30_tb_print_fnv1a_bytes(const uint8_t *p, uint32_t len) {
    uint64_t h = 0xcbf29ce484222325ull;
    uint32_t i = 0u;
    for (; i + 4u <= len; i += 4u) {
        h ^= (uint64_t)le_ld32(p + i);
        h *= 0x100000001b3ull;
    }
    for (; i < len; i++) {
        h ^= (uint64_t)p[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

// Hash UTF-16 string ONLY when 100% plain printable text (allows '\n'=0x0a and '\t'=0x09;
// rejects ANY control code <= 0x1f including 0x000e/0x000f tags -> returns 0ull!).
static inline uint64_t t30_tb_print_hash_utf16_plain(const uint8_t *m, uint32_t str_va,
                                                     uint32_t len) {
    uint64_t h = 0xcbf29ce484222325ull;
    const uint8_t *p = m + str_va;
    for (uint32_t i = 0u; i < len; i++) {
        uint32_t ch = (uint32_t)p[i * 2u] | ((uint32_t)p[i * 2u + 1u] << 8);
        if (__builtin_expect(ch <= 0x1fu, 0)) {
            if (ch != 0x0au && ch != 0x09u) {
                return 0ull;
            }
        }
        h ^= (uint64_t)ch;
        h *= 0x100000001b3ull;
    }
    return (h == 0ull) ? 1ull : h;
}

static inline int t30_tb_print_font_props(const uint8_t *m, uint32_t font_va, uint32_t f_vt,
                                          uint32_t *out_props) {
    int is_scalable = (m_ld64(m, f_vt + 0xb8u) == 0x02904d60ull &&
                       m_ld64(m, f_vt + 0x28u) == 0x029047b0ull &&
                       m_ld64(m, f_vt + 0x80u) == 0x029048e0ull &&
                       m_ld64(m, f_vt + 0xb0u) == 0x02904d00ull &&
                       m_ld64(m, f_vt + 0x58u) == 0x02904810ull);
    int is_res      = (!is_scalable &&
                       m_ld64(m, f_vt + 0xb8u) == 0x0290e460ull &&
                       m_ld64(m, f_vt + 0x28u) == 0x0290dda0ull &&
                       m_ld64(m, f_vt + 0x80u) == 0x0290e050ull &&
                       m_ld64(m, f_vt + 0x88u) == 0x0290e070ull &&
                       m_ld64(m, f_vt + 0xb0u) == 0x0290e2d0ull &&
                       m_ld64(m, f_vt + 0x58u) == 0x0290de80ull &&
                       m_ldp32(m, font_va + 0x20u) >= (uint32_t)GUEST_LO);
    if (!is_scalable && !is_res) {
        return 0;
    }
    uint32_t fp;
    if (is_scalable) {
        fp = 2166136261u;
        fp = (fp ^ m_ld32(m, font_va + 0x10u)) * 16777619u;
        fp = (fp ^ m_ld32(m, font_va + 0x18u)) * 16777619u;
        fp = (fp ^ m_ld32(m, font_va + 0x1cu)) * 16777619u;
        fp = (fp ^ m_ld32(m, font_va + 0x24u)) * 16777619u;
        fp = (fp ^ m_ld32(m, font_va + 0x28u)) * 16777619u;
        fp = (fp ^ m_ld32(m, font_va + 0x34u)) * 16777619u;
        fp = (fp ^ ((uint32_t)m_ld16(m, font_va + 0x08u) |
                    ((uint32_t)m_ld8(m, font_va + 0x2fu) << 16) |
                    ((uint32_t)m_ld8(m, font_va + 0x30u) << 24))) * 16777619u;
        fp = (fp ^ (uint32_t)m_ld16(m, font_va + 0x32u)) * 16777619u;
    } else {
        uint32_t res_info = m_ldp32(m, font_va + 0x20u);
        fp = 2166136261u ^ 0x52455346u;
        fp = (fp ^ m_ld32(m, font_va + 0x18u)) * 16777619u;
        fp = (fp ^ res_info) * 16777619u;
        fp = (fp ^ m_ld32(m, font_va + 0x60u)) * 16777619u;
        fp = (fp ^ m_ld32(m, font_va + 0x80u)) * 16777619u;
        fp = (fp ^ m_ld32(m, res_info + 0x00u)) * 16777619u;
        fp = (fp ^ m_ld32(m, res_info + 0x0cu)) * 16777619u;
        fp = (fp ^ ((uint32_t)m_ld16(m, font_va + 0x08u) |
                    ((uint32_t)m_ld8(m, res_info + 0x0bu) << 24))) * 16777619u;
        fp = (fp ^ (uint32_t)m_ld16(m, res_info + 0x04u)) * 16777619u;
    }
    *out_props = fp;
    return 1;
}

static inline int t30_tb_print_match(const uint8_t *m, const T30TbPrintCacheEnt *e,
                                     const T30TbPrintCacheEnt *k) {
    if (e->valid == 0u ||
        e->heap_epoch != k->heap_epoch ||
        e->tb_va != k->tb_va ||
        e->str_hash != k->str_hash ||
        e->disp_va != k->disp_va ||
        e->disp_cap != k->disp_cap ||
        e->glyphs_ptr != k->glyphs_ptr ||
        e->font_va != k->font_va ||
        e->font_vt != k->font_vt ||
        e->font_epoch != k->font_epoch ||
        e->font_update_epoch != k->font_update_epoch ||
        e->font_mgr_epoch != k->font_mgr_epoch ||
        e->font_props != k->font_props ||
        e->tp_va != k->tp_va ||
        e->tp_vt != k->tp_vt ||
        e->tp_orig_sy != k->tp_orig_sy ||
        e->str_va != k->str_va ||
        e->str_len != k->str_len ||
        e->fs_x != k->fs_x ||
        e->fs_y != k->fs_y ||
        e->box_w != k->box_w ||
        e->line_sp != k->line_sp ||
        e->char_sp != k->char_sp ||
        e->col_e8 != k->col_e8 ||
        e->col_ec != k->col_ec ||
        e->italic_118 != k->italic_118 ||
        e->f114_clean != k->f114_clean ||
        e->b115_bit0 != k->b115_bit0 ||
        e->b116 != k->b116 ||
        e->tp_flags != k->tp_flags) {
        return 0;
    }
    if (e->out_gcnt > k->disp_cap || e->out_gcnt > 512u ||
        m_ld32(m, k->disp_va + 0x9cu) != e->out_gcnt ||
        m_ld32(m, k->disp_va + 0xbcu) != e->out_lh) {
        return 0;
    }
    uint64_t gbytes = (uint64_t)e->out_gcnt * 0x38ull;
    if ((uint64_t)k->glyphs_ptr + gbytes > (uint64_t)GUEST_HI) {
        return 0;
    }
    return (t30_tb_print_fnv1a_bytes(m + k->glyphs_ptr, (uint32_t)gbytes) == e->out_glyph_hash) ? 1 : 0;
}

static inline void t30_tb_print_publish(uint32_t core, uint32_t slot,
                                        const T30TbPrintCacheEnt *src) {
    T30TbPrintCacheEnt *e = &s_t30_tb_print_cache[core][slot];
    uint32_t s_odd = (e->seq + 1u) | 1u;
    __atomic_store_n(&e->seq, s_odd, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    e->valid          = 0u;
    e->heap_epoch     = src->heap_epoch;
    e->str_hash       = src->str_hash;
    e->out_glyph_hash = src->out_glyph_hash;
    e->tb_va          = src->tb_va;
    e->disp_va        = src->disp_va;
    e->disp_cap       = src->disp_cap;
    e->glyphs_ptr     = src->glyphs_ptr;
    e->font_va           = src->font_va;
    e->font_vt           = src->font_vt;
    e->font_epoch        = src->font_epoch;
    e->font_update_epoch = src->font_update_epoch;
    e->font_mgr_epoch    = src->font_mgr_epoch;
    e->font_props        = src->font_props;
    e->tp_va          = src->tp_va;
    e->tp_vt          = src->tp_vt;
    e->tp_orig_sy     = src->tp_orig_sy;
    e->str_va         = src->str_va;
    e->fs_x           = src->fs_x;
    e->fs_y           = src->fs_y;
    e->box_w          = src->box_w;
    e->line_sp        = src->line_sp;
    e->char_sp        = src->char_sp;
    e->col_e8         = src->col_e8;
    e->col_ec         = src->col_ec;
    e->italic_118     = src->italic_118;
    e->out_gcnt       = src->out_gcnt;
    e->out_lh         = src->out_lh;
    e->out_tp_2c      = src->out_tp_2c;
    e->out_tp_30      = src->out_tp_30;
    e->str_len        = src->str_len;
    e->f114_clean     = src->f114_clean;
    e->b115_bit0      = src->b115_bit0;
    e->b116           = src->b116;
    e->tp_flags       = src->tp_flags;
    e->valid          = 1u;
    __atomic_store_n(&e->seq, s_odd + 1u, __ATOMIC_RELEASE);
}

static inline void t30_tb_print_replay_tp(uint8_t *m, const T30TbPrintCacheEnt *e) {
    uint32_t tp = e->tp_va;
    if ((e->tp_flags & 2u) != 0u) {
        uint32_t c0 = e->col_e8;
        uint32_t c1 = e->col_ec;
        m_st8(m, tp + 0x0bu, (uint8_t)(c0));
        m_st8(m, tp + 0x0au, (uint8_t)(c0 >> 8));
        m_st8(m, tp + 0x09u, (uint8_t)(c0 >> 16));
        m_st8(m, tp + 0x08u, (uint8_t)(c0 >> 24));
        m_st8(m, tp + 0x0fu, (uint8_t)(c1));
        m_st8(m, tp + 0x0eu, (uint8_t)(c1 >> 8));
        m_st8(m, tp + 0x0du, (uint8_t)(c1 >> 16));
        m_st8(m, tp + 0x0cu, (uint8_t)(c1 >> 24));
        m_st8(m, tp + 0x49u, 0xffu);
        m_st8(m, tp + 0x4au, (uint8_t)(c0 >> 24));
        m_st8(m, tp + 0x4bu, (uint8_t)(c1 >> 24));
        m_st64(m, tp + 0x18u, (uint64_t)e->font_va);
        if (m_ld32(m, tp + 0x34u) == 0u) {
            m_st64(m, tp + 0x10u, (uint64_t)e->font_va);
            m_st32(m, tp + 0x2cu, e->out_tp_2c);
            m_st32(m, tp + 0x30u, e->out_tp_30);
        }
    }
    if ((e->tp_flags & 1u) != 0u) {
        m_st8(m, tp + 0x70u, 0u);
        m_st32(m, tp + 0x74u, 100u);
    }
}
#endif

// ============================================================================
// 17. 0x0293bc60: nn::ui2d::TextBox::Calculate (126 insns, COLD main_p6)
// ============================================================================
void hle_game_0293bc60(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x20 = c->x[1];
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q3: Fast hidden-TextBox early-out BEFORE hle_game_0292edc0 (100% bit-exact, ZERO UI skip).
    // Wave Q5 E2a: Also inline clean-leaf Pane::Calculate (0x0292edc0) for visible static leaf TextBoxes.
    bool did_pane_calc = false;
    {
        uint32_t p32   = (uint32_t)x19;
        uint32_t ctx32 = (uint32_t)c->x[2];
        uint8_t  fl    = m_ld8(m, p32 + 0x58u);
        if ((fl & 1u) == 0u &&
            m_ld8(m, ctx32 + 0x1du) == 0u &&
            (m_ld8(m, p32 + 0x62u) & 2u) == 0u) {
            if ((c->x[3] & 1ull) != 0ull) {
                fl |= 0x10u;
            }
            m_st8(m, p32 + 0x58u, (uint8_t)(fl & 0x7fu));
            if ((fl & 2u) == 0u ||
                m_ld16(m, p32 + 0x112u) == 0u ||
                m_ld64(m, p32 + 0xf0u) == 0ull ||
                m_ld64(m, p32 + 0x140u) == 0ull) {
                m_st8(m, p32 + 0x5cu, (uint8_t)(m_ld8(m, p32 + 0x5cu) & 0xefu));
            }
            return;
        }
        if ((fl & 1u) != 0u &&
            (fl & 0x70u) == 0u &&
            (c->x[3] & 1ull) == 0ull &&
            (m_ld8(m, p32 + 0x62u) & 2u) == 0u &&
            m_ldp32(m, p32 + 0x28u) == (p32 + 0x20u)) {
            uint8_t alpha_out;
            if (m_ld8(m, ctx32 + 0x1fu) != 0u && m_ld64(m, p32 + 0x18u) != 0ull) {
                float a = m_ldf32(m, ctx32 + 0x18u) * (float)m_ld8(m, p32 + 0x59u);
                alpha_out = (uint8_t)t30_fcvtzs_i32_f32(a);
            } else {
                alpha_out = m_ld8(m, p32 + 0x59u);
            }
            m_st8(m, p32 + 0x5au, alpha_out);
            if ((fl & 2u) != 0u && alpha_out == 0u && m_ld8(m, ctx32 + 0x1eu) == 0u) {
                m_st8(m, p32 + 0x58u, (uint8_t)(fl & 0x7fu));
            } else {
                m_st8(m, p32 + 0x58u, (uint8_t)(fl | 0x80u));
                m_st8(m, p32 + 0x5cu, (uint8_t)(m_ld8(m, p32 + 0x5cu) | 0x10u));
            }
            did_pane_calc = true;
        }
    }
#endif
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x90ull;
    c->sp             = sp;

#ifndef GAME_HOT_HLE_STANDALONE
    if (!did_pane_calc) {
        c->x[3] = (uint64_t)((uint32_t)c->x[3] & 1u);
        t30_call_hle(c, hle_game_0292edc0, 0x0292edc0ull, 0x0293bc80ull);
    }
#else
    c->x[3] = (uint64_t)((uint32_t)c->x[3] & 1u);
    t30_call_hle(c, hle_game_0292edc0, 0x0292edc0ull, 0x0293bc80ull);
#endif

    if (m_ld16(m, (uint32_t)x19 + 0x112u) == 0u ||
        m_ld64(m, (uint32_t)x19 + 0xf0u) == 0ull ||
        m_ld64(m, (uint32_t)x19 + 0x140u) == 0ull) {
        m_st8(m, (uint32_t)x19 + 0x5cu, (uint8_t)(m_ld8(m, (uint32_t)x19 + 0x5cu) & 0xefu));
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = x19;
    t30_call_hle(c, hle_game_02930240, 0x02930240ull, 0x0293bca0ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

#ifndef GAME_HOT_HLE_STANDALONE
    m_st64(m, m_ldp32(m, (uint32_t)x19 + 0x148u) + 0xb0u, m_ld64(m, (uint32_t)x20 + 0xd0u));
    {
        uint64_t mat = m_ld64(m, (uint32_t)x19 + 0x140u);
        if (__builtin_expect(m_ld64(m, (uint32_t)mat + 0x40u) == 0ull, 0)) {
            c->x[0] = mat;
            c->x[1] = x20;
            t30_call_hle(c, hle_game_029288f0, 0x029288f0ull, 0x0293bcbcull);
        }
    }
#else
    c->x[0] = m_ld64(m, (uint32_t)x19 + 0x148u);
    c->x[1] = m_ld64(m, (uint32_t)x20 + 0xd0u);
    t30_call(c, 0x029028c0ull, 0x0293bcb0ull);

    c->x[0] = m_ld64(m, (uint32_t)x19 + 0x140u);
    c->x[1] = x20;
    t30_call(c, 0x029288f0ull, 0x0293bcbcull);
#endif

    uint16_t f114 = m_ld16(m, (uint32_t)x19 + 0x114u);
    if ((f114 & 4u) == 0u) {
        c->x[0]  = x19;
        c->x[1]  = x20;
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        t30_tailcall_hle(c, hle_game_0293b810, 0x0293b810ull);
        return;
    }

    m_st16(m, (uint32_t)x19 + 0x114u, (uint16_t)(f114 & 0xfffbu));

    if (m_ld8(m, (uint32_t)x19 + 0x117u) != 0u) {
        c->x[0] = sp + 8ull;
        t30_call_hle(c, hle_game_02909490, 0x02909490ull, 0x0293bd10ull);

        m_st8(m, (uint32_t)sp + 0x68u, m_ld8(m, (uint32_t)x19 + 0x115u) & 1u);

        {
            uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x130u);
            c->x[0] = x19;
            c->x[1] = sp + 8ull;
            t30_call(c, fn, 0x0293bd30ull);
        }

        m_st64(m, (uint32_t)sp + 0x38u, m_ld64(m, (uint32_t)x19 + 0x148u));
#ifndef GAME_HOT_HLE_STANDALONE
        m_st32(m, m_ldp32(m, (uint32_t)sp + 0x38u) + 0x9cu, 0u);
#else
        c->x[0] = sp + 8ull;
        t30_call(c, 0x029026e0ull, 0x0293bd40ull);
#endif

        uint64_t p138 = m_ld64(m, (uint32_t)x19 + 0x138u);
        uint64_t strp = m_ld64(m, (uint32_t)x19 + 0xd8u);
        uint32_t slen = m_ld16(m, (uint32_t)x19 + 0x112u);
        if (p138 != 0ull) {
            c->x[0] = sp + 8ull;
            c->x[1] = strp;
            c->x[2] = (uint64_t)slen;
            c->x[3] = 0x10ull;
            c->x[5] = m_ld64(m, (uint32_t)p138);
            c->x[4] = m_ld64(m, (uint32_t)p138 + 8u);
            t30_call_hle(c, hle_game_02909e00, 0x02909e00ull, 0x0293bd60ull);

#ifdef GAME_HOT_HLE_STANDALONE
            c->x[0] = sp + 8ull;
            t30_call(c, 0x029026f0ull, 0x0293bd68ull);
#endif
        } else {
            c->x[0] = sp + 8ull;
            c->x[1] = strp;
            c->x[2] = (uint64_t)slen;
            t30_call_hle(c, hle_game_02909d70, 0x02909d70ull, 0x0293bde8ull);

#ifdef GAME_HOT_HLE_STANDALONE
            c->x[0] = sp + 8ull;
            t30_call(c, 0x029026f0ull, 0x0293bdf0ull);
#endif
        }

        if ((m_ld8(m, (uint32_t)x19 + 0x114u) & 0x80u) != 0u) {
            c->x[0] = x19;
            c->x[1] = m_ld64(m, (uint32_t)sp + 0x60u);
            t30_call(c, 0x0293be60ull, 0x0293be04ull);
        }

#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = sp + 8ull;
        t30_call(c, 0x029094e0ull, 0x0293be0cull);
#endif
    } else {
#ifndef GAME_HOT_HLE_STANDALONE
        int                pc_elig = 0;
        int                pc_hit  = 0;
        uint32_t           pc_core = 0u;
        uint32_t           pc_slot = 0u;
        T30TbPrintCacheEnt pc_key;
        {
            uint32_t tb32    = (uint32_t)x19;
            uint16_t f114_cl = (uint16_t)(f114 & 0xfffbu);
            uint32_t slen0   = (uint32_t)m_ld16(m, tb32 + 0x112u);
            uint32_t f_ep    = fontll_hle_get_epoch();
            uint32_t u_ep    = loader_font_update_epoch();
            uint32_t mgr_ep  = __atomic_load_n(&s_t30_x1_mgr_epoch, __ATOMIC_ACQUIRE);
            if ((f114_cl & 0x80u) == 0u &&
                m_ld64(m, tb32 + 0x138u) == 0ull &&
                !acnh_render_trace_active() &&
                (f_ep & 1u) == 0u &&
                slen0 > 0u && slen0 <= 512u &&
                m_ld64(m, 0x04318b00u) == 0x029052c0ull &&
                m_ld64(m, m_ldp32(m, tb32) + 0x128u) == 0x0293cdf0ull) {
                uint32_t str_va  = m_ldp32(m, tb32 + 0xd8u);
                uint32_t disp_va = m_ldp32(m, tb32 + 0x148u);
                uint32_t font_va = m_ldp32(m, tb32 + 0xf0u);
                uint32_t tp_va   = m_ldp32(m, tb32 + 0x108u);
                if (tp_va == 0u) {
                    tp_va = m_ldp32(m, 0x042f4d68u);
                }
                if (str_va >= (uint32_t)GUEST_LO &&
                    (uint64_t)str_va + ((uint64_t)slen0 << 1) <= (uint64_t)GUEST_HI &&
                    disp_va >= (uint32_t)GUEST_LO && font_va >= (uint32_t)GUEST_LO &&
                    tp_va >= (uint32_t)GUEST_LO) {
                    uint32_t glyphs_ptr = m_ldp32(m, disp_va + 0xa0u);
                    uint32_t font_vt    = m_ldp32(m, font_va);
                    uint32_t tp_vt      = m_ldp32(m, tp_va);
                    uint32_t font_props = 0u;
                    if (glyphs_ptr >= (uint32_t)GUEST_LO &&
                        font_vt >= (uint32_t)GUEST_LO && tp_vt >= (uint32_t)GUEST_LO &&
                        t30_tb_print_font_props(m, font_va, font_vt, &font_props)) {
                        uint64_t fn18 = m_ld64(m, tp_vt + 0x18u);
                        uint64_t fn28 = m_ld64(m, tp_vt + 0x28u);
                        uint64_t fn30 = m_ld64(m, tp_vt + 0x30u);
                        uint64_t fn38 = m_ld64(m, tp_vt + 0x38u);
                        uint64_t fn50 = m_ld64(m, tp_vt + 0x50u);
                        uint64_t fn58 = m_ld64(m, tp_vt + 0x58u);
                        int fn18_ok = (fn18 == 0x029057a0ull || fn18 == 0x0290c780ull ||
                                       (fn18 == 0x02b5a700ull &&
                                        m_ld64(m, tp_vt + 0xc8u) == 0x02b5b290ull));
                        int fn28_ok = (fn28 == 0x02905a30ull || fn28 == 0x02b5a820ull ||
                                       fn28 == 0x01b1c560ull);
                        int fn30_dl = (fn30 == 0x01b1c8b0ull);
                        int fn30_ok = (fn30_dl || fn30 == 0x02905a40ull);
                        int fn50_ly = (fn50 == 0x02b5a730ull && fn58 == 0x02b5a7c0ull);
                        int fn50_np = (fn50 == 0x02905a80ull && fn58 == 0x02905a90ull);
                        if (fn18_ok && fn28_ok && fn30_ok && fn38 == 0x02905a50ull &&
                            (fn50_ly || fn50_np)) {
                            uint64_t sh = t30_tb_print_hash_utf16_plain(m, str_va, slen0);
                            if (sh != 0ull) {
                                uint32_t tp_depth = m_ld32(m, tp_va + 0x34u);
                                memset(&pc_key, 0, sizeof(pc_key));
                                pc_key.heap_epoch = rt_heap_destroy_epoch();
                                pc_key.str_hash   = sh;
                                pc_key.tb_va      = tb32;
                                pc_key.disp_va    = disp_va;
                                pc_key.disp_cap   = m_ld32(m, disp_va + 0x98u);
                                pc_key.glyphs_ptr = glyphs_ptr;
                                pc_key.font_va           = font_va;
                                pc_key.font_vt           = font_vt;
                                pc_key.font_epoch        = t30_tb_print_mix_font_epoch(f_ep, u_ep, mgr_ep);
                                pc_key.font_update_epoch = u_ep;
                                pc_key.font_mgr_epoch    = mgr_ep;
                                pc_key.font_props        = font_props;
                                pc_key.tp_va      = tp_va;
                                pc_key.tp_vt      = tp_vt;
                                pc_key.tp_orig_sy = (fn50_ly && tp_depth == 0u)
                                                        ? 0u
                                                        : m_ld32(m, tp_va + 0x30u);
                                pc_key.str_va     = str_va;
                                pc_key.fs_x       = m_ld32(m, tb32 + 0xf8u);
                                pc_key.fs_y       = m_ld32(m, tb32 + 0xfcu);
                                pc_key.box_w      = ((f114_cl & 0x40u) != 0u)
                                                        ? m_ld32(m, tb32 + 0x50u)
                                                        : 0u;
                                pc_key.line_sp    = m_ld32(m, tb32 + 0x100u);
                                pc_key.char_sp    = m_ld32(m, tb32 + 0x104u);
                                pc_key.col_e8     = m_ld32(m, tb32 + 0xe8u);
                                pc_key.col_ec     = m_ld32(m, tb32 + 0xecu);
                                pc_key.italic_118 = m_ld32(m, tb32 + 0x118u);
                                pc_key.str_len    = (uint16_t)slen0;
                                pc_key.f114_clean = f114_cl;
                                pc_key.b115_bit0  = m_ld8(m, tb32 + 0x115u) & 1u;
                                pc_key.b116       = m_ld8(m, tb32 + 0x116u);
                                pc_key.tp_flags   = (uint8_t)((fn30_dl ? 1u : 0u) |
                                                              (fn50_ly ? 2u : 0u) |
                                                              ((tp_depth != 0u) ? 4u : 0u));
                                pc_elig = 1;
                                pc_core = t30_core_idx3();
                                pc_slot = ((tb32 >> 5) ^ (tb32 >> 12)) & T30_TB_PRINT_MASK;

                                const T30TbPrintCacheEnt *loc = &s_t30_tb_print_cache[pc_core][pc_slot];
                                if (t30_tb_print_match(m, loc, &pc_key)) {
                                    t30_tb_print_replay_tp(m, loc);
                                    pc_hit = 1;
                                } else {
                                    for (uint32_t other = 0u; other < 3u && !pc_hit; other++) {
                                        if (other == pc_core) continue;
                                        const T30TbPrintCacheEnt *src = &s_t30_tb_print_cache[other][pc_slot];
                                        uint32_t s0 = __atomic_load_n(&src->seq, __ATOMIC_ACQUIRE);
                                        if (s0 == 0u || (s0 & 1u) != 0u) continue;
                                        T30TbPrintCacheEnt snap;
                                        memcpy(&snap, src, sizeof(snap));
                                        __atomic_thread_fence(__ATOMIC_ACQUIRE);
                                        uint32_t s1 = __atomic_load_n(&src->seq, __ATOMIC_RELAXED);
                                        if (s1 != s0) continue;
                                        if (t30_tb_print_match(m, &snap, &pc_key)) {
                                            t30_tb_print_publish(pc_core, pc_slot, &snap);
                                            t30_tb_print_replay_tp(m, &snap);
                                            pc_hit = 1;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        if (!pc_hit) {
#endif
        c->x[0] = sp + 8ull;
        t30_call_hle(c, hle_game_0290ac80, 0x0290ac80ull, 0x0293bd7cull);

        m_st8(m, (uint32_t)sp + 0x68u, m_ld8(m, (uint32_t)x19 + 0x115u) & 1u);

        {
            uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x128u);
            c->x[0] = x19;
            c->x[1] = sp + 8ull;
            t30_call(c, fn, 0x0293bd9cull);
        }

        m_st64(m, (uint32_t)sp + 0x38u, m_ld64(m, (uint32_t)x19 + 0x148u));
#ifndef GAME_HOT_HLE_STANDALONE
        m_st32(m, m_ldp32(m, (uint32_t)sp + 0x38u) + 0x9cu, 0u);
#else
        c->x[0] = sp + 8ull;
        t30_call(c, 0x029026e0ull, 0x0293bdacull);
#endif

        uint64_t p138 = m_ld64(m, (uint32_t)x19 + 0x138u);
        uint64_t strp = m_ld64(m, (uint32_t)x19 + 0xd8u);
        uint32_t slen = m_ld16(m, (uint32_t)x19 + 0x112u);
#ifndef GAME_HOT_HLE_STANDALONE
        if (pc_elig) {
            loader_font_space_sub_reset(pc_core);
        }
#endif
        if (p138 != 0ull) {
            c->x[0] = sp + 8ull;
            c->x[1] = strp;
            c->x[2] = (uint64_t)slen;
            c->x[3] = 0x10ull;
            c->x[5] = m_ld64(m, (uint32_t)p138);
            c->x[4] = m_ld64(m, (uint32_t)p138 + 8u);
            t30_call_hle(c, hle_game_0290b720, 0x0290b720ull, 0x0293bdccull);

#ifdef GAME_HOT_HLE_STANDALONE
            c->x[0] = sp + 8ull;
            t30_call(c, 0x029026f0ull, 0x0293bdd4ull);
#endif
        } else {
            c->x[0] = sp + 8ull;
            c->x[1] = strp;
            c->x[2] = (uint64_t)slen;
            t30_call_hle(c, hle_game_0290b690, 0x0290b690ull, 0x0293be18ull);

#ifdef GAME_HOT_HLE_STANDALONE
            c->x[0] = sp + 8ull;
            t30_call(c, 0x029026f0ull, 0x0293be20ull);
#endif
        }

        if ((m_ld8(m, (uint32_t)x19 + 0x114u) & 0x80u) != 0u) {
            c->x[0] = x19;
            c->x[1] = m_ld64(m, (uint32_t)sp + 0x60u);
            t30_call(c, 0x0293c1e0ull, 0x0293be34ull);
        }

#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = sp + 8ull;
        t30_call(c, 0x0290acd0ull, 0x0293be3cull);
#else
        if (pc_elig) {
            if (loader_font_space_sub_occurred(pc_core)) {
                t30_rec_abort(pc_core);
            } else {
                uint32_t f_ep2   = fontll_hle_get_epoch();
                uint32_t u_ep2   = loader_font_update_epoch();
                uint32_t mgr_ep2 = __atomic_load_n(&s_t30_x1_mgr_epoch, __ATOMIC_ACQUIRE);
                if (rt_heap_destroy_epoch() == pc_key.heap_epoch &&
                    (f_ep2 & 1u) == 0u &&
                    u_ep2 == pc_key.font_update_epoch &&
                    mgr_ep2 == pc_key.font_mgr_epoch &&
                    t30_tb_print_mix_font_epoch(f_ep2, u_ep2, mgr_ep2) == pc_key.font_epoch &&
                    m_ldp32(m, pc_key.disp_va + 0xa0u) == pc_key.glyphs_ptr) {
                    uint32_t gcnt = m_ld32(m, pc_key.disp_va + 0x9cu);
                    uint64_t gbytes = (uint64_t)gcnt * 0x38ull;
                    if (gcnt <= pc_key.disp_cap && gcnt <= 512u &&
                        (uint64_t)pc_key.glyphs_ptr + gbytes <= (uint64_t)GUEST_HI) {
                        pc_key.out_gcnt       = gcnt;
                        pc_key.out_lh         = m_ld32(m, pc_key.disp_va + 0xbcu);
                        pc_key.out_glyph_hash = t30_tb_print_fnv1a_bytes(m + pc_key.glyphs_ptr, (uint32_t)gbytes);
                        pc_key.out_tp_2c      = m_ld32(m, pc_key.tp_va + 0x2cu);
                        pc_key.out_tp_30      = m_ld32(m, pc_key.tp_va + 0x30u);
                        pc_key.valid          = 1u;
                        t30_tb_print_publish(pc_core, pc_slot, &pc_key);
                    }
                }
            }
        }
        }
#endif
    }

    c->x[0] = x19;
    c->x[1] = x20;
    t30_call_hle(c, hle_game_0293b810, 0x0293b810ull, 0x0293be48ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 18. 0x0292fb20: nn::ui2d::Pane::Draw (63 insns, 0 direct calls in hot_0)
// ============================================================================
void hle_game_0292fb20(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x21     = c->x[0];
    if ((m_ld8(m, (uint32_t)x21 + 0x58u) & 0x81u) != 0x81u) {
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[1];
    uint64_t x19      = c->x[2];

    if ((m_ld8(m, (uint32_t)x21 + 0x5cu) & 0x10u) != 0u &&
        m_ld8(m, (uint32_t)x21 + 0x5au) != 0u) {
        if ((m_ld8(m, (uint32_t)x21 + 0x62u) & 2u) == 0u) {
            uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x21) + 0xa8u);
#ifndef GAME_HOT_HLE_STANDALONE
            // 0x0292fc90 (Pane::DrawSelf, 25 vtables) & 0x02922380 (Parts/Bound::DrawSelf, 5 vtables)
            // are 1-instruction `ret` no-ops; skip dispatch completely.
            if (fn != 0x0292fc90ull && fn != 0x02922380ull) {
                c->x[0] = x21;
                c->x[1] = x20;
                c->x[2] = x19;
                if (fn == 0x02936b20ull) {
                    c->x[30] = 0x0292fb7cull;
                    hle_game_02936b20(c);
                } else if (fn == 0x02b58190ull) {
                    c->x[30] = 0x0292fb7cull;
                    hle_game_02b58190(c);
                } else if (fn == 0x0293c550ull) {
                    c->x[30] = 0x0292fb7cull;
                    hle_game_0293c550(c);
                } else if (fn == 0x0294bee0ull) {
                    c->x[30] = 0x0292fb7cull;
                    hle_game_0294bee0(c);
                } else {
                    t30_call(c, fn, 0x0292fb7cull);
                }
            }
#else
            c->x[0] = x21;
            c->x[1] = x20;
            c->x[2] = x19;
            t30_call(c, fn, 0x0292fb7cull);
#endif
        } else {
            uint64_t base = m_ld64(m, (uint32_t)x21 + 0xa8u);
            uint64_t x9   = base + 0xcull;
            uint32_t w8   = m_ld32(m, (uint32_t)base + 0x10u);
            uint64_t x10  = (uint64_t)w8 + 4ull;
            uint32_t w11  = m_ld32(m, (uint32_t)(x9 + x10)) + w8;
            int64_t  s11  = (int64_t)(int8_t)m_ld8(m, (uint32_t)(x9 + (uint64_t)w11) + 0xcu);
            x10          += (uint64_t)(s11 << 2);
            uint32_t w8_2 = m_ld32(m, (uint32_t)(x9 + x10)) + w8;
            c->x[0] = m_ld64(m, (uint32_t)(x9 + (uint64_t)w8_2) + 8u);
            c->x[1] = x20;
            c->x[2] = x19;
            t30_call_hle(c, hle_game_029324a0, 0x029324a0ull, 0x0292fbd0ull);
        }
    }

    if ((m_ld8(m, (uint32_t)x21 + 0x58u) & 2u) != 0u &&
        m_ld8(m, (uint32_t)x21 + 0x5au) == 0u) {
        c->x[30] = saved_lr;
        return;
    }

    uint64_t x22        = x21 + 0x20ull;
    uint64_t child_node = m_ld64(m, (uint32_t)x21 + 0x28u);
    while (child_node != x22) {
        uint64_t child = child_node - 8ull;
#ifndef GAME_HOT_HLE_STANDALONE
        uint32_t cvt = 0u;
        uint64_t fn  = 0ull;
        if (__builtin_expect(child_node < (uint64_t)GUEST_LO + 8ull ||
                             child_node >= (uint64_t)GUEST_HI ||
                             (cvt = m_ldp32(m, (uint32_t)child)) < (uint32_t)GUEST_LO ||
                             cvt >= (uint32_t)GUEST_HI ||
                             (fn = m_ld64(m, cvt + 0xa0u)) == 0ull, 0)) {
            static uint32_t s_bad_pane_log = 0u;
            if (s_bad_pane_log < 4u) {
                s_bad_pane_log++;
                LOG("[t30/guard] Pane::Draw bad child=0x%llx vt=0x%x fn=0x%llx parent=0x%llx\n",
                    (unsigned long long)child, (unsigned)cvt,
                    (unsigned long long)fn, (unsigned long long)x21);
            }
            break;
        }
        if (fn == 0x0292fb20ull) {
            // Safe hidden-pane short-circuit: 0x0292fb20 returns immediately on entry when
            // (flags58 & 0x81) != 0x81 without touching any state or children.
            uint8_t cfl58 = m_ld8(m, (uint32_t)child + 0x58u);
            if ((cfl58 & 0x81u) == 0x81u) {
                uint8_t calpha = m_ld8(m, (uint32_t)child + 0x5au);
                // Fast-prune zero-alpha InfluencedAlpha subtrees & empty no-op containers in O(1)
                if ((cfl58 & 2u) != 0u && calpha == 0u) {
                    // Self skipped (alpha==0) and children skipped (InfluencedAlpha && alpha==0)
                } else {
                    c->x[0]  = child;
                    c->x[1]  = x20;
                    c->x[2]  = x19;
                    c->x[30] = 0x0292fc00ull;
                    hle_game_0292fb20(c);
                }
            }
        } else {
            c->x[0] = child;
            c->x[1] = x20;
            c->x[2] = x19;
            t30_call(c, fn, 0x0292fc00ull);
        }
        uint64_t next_node = m_ld64(m, (uint32_t)child + 0x10u);
        if (__builtin_expect(next_node == child_node ||
                             next_node < (uint64_t)GUEST_LO ||
                             next_node >= (uint64_t)GUEST_HI, 0)) {
            static uint32_t s_bad_pane_next_log = 0u;
            if (s_bad_pane_next_log < 4u) {
                s_bad_pane_next_log++;
                LOG("[t30/guard] Pane::Draw bad next=0x%llx child_node=0x%llx parent=0x%llx\n",
                    (unsigned long long)next_node, (unsigned long long)child_node,
                    (unsigned long long)x21);
            }
            break;
        }
        child_node = next_node;
#else
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)child) + 0xa0u);
        c->x[0] = child;
        c->x[1] = x20;
        c->x[2] = x19;
        t30_call(c, fn, 0x0292fc00ull);
        child_node = m_ld64(m, (uint32_t)child + 0x10u);
#endif
    }

    c->x[30] = saved_lr;
}

// ============================================================================
// 19. 0x02d9f660: eui::Calc callee #1 (30 insns, COLD main_p7)
// ============================================================================
void hle_game_02d9f660(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x19      = x20 + 0x58ull;

    c->x[0] = x19;
    t30_call_hle(c, hle_game_029a25a0, 0x029a25a0ull, 0x02d9f680ull);

    uint64_t x8 = m_ld64(m, (uint32_t)x20 + 0x10u);
    if (x8 != 0ull) {
        uint8_t  w22 = m_ld8(m, (uint32_t)x8 + 0x3eu);
        uint64_t x21 = x20 + 0x98ull;

        c->x[0] = x21;
        t30_call_hle(c, hle_game_029a25a0, 0x029a25a0ull, 0x02d9f698ull);

        c->x[0] = m_ld64(m, (uint32_t)x20 + 0x10u);
        t30_call(c, 0x02b574a0ull, 0x02d9f6a0ull);

        c->x[0] = x21;
        t30_call_hle(c, hle_game_029a25c0, 0x029a25c0ull, 0x02d9f6a8ull);

        if (w22 != 0u) {
            uint64_t obj = m_ld64(m, m_ldp32(m, 0x042d0a60u));
            uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0xb0u);
            c->x[0] = obj;
            t30_call(c, fn, 0x02d9f6c4ull);
        }
    }

    c->x[0]  = x19;
    c->x[30] = saved_lr;
    t30_tailcall_hle(c, hle_game_029a25c0, 0x029a25c0ull);
}

// ============================================================================
// 20. 0x02dd3b00: eui::Calc callee #2 (21 insns, COLD main_p7)
// ============================================================================
void hle_game_02dd3b00(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x19     = c->x[0];
    uint64_t x0      = m_ld64(m, (uint32_t)x19 + 8u);
    if (x0 == 0ull) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t x8       = m_ld64(m, (uint32_t)x19 + 0x20u);
    if (x8 != 0ull) {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x8));
        c->x[0] = x8;
        c->x[1] = x19 + 0x10ull;
        t30_call(c, fn, 0x02dd3b34ull);
        x0 = m_ld64(m, (uint32_t)x19 + 8u);
    }

    c->x[0]  = x0;
    c->x[1]  = x19 + 0x10ull;
    c->x[30] = saved_lr;
    t30_tailcall_hle(c, hle_game_02b78c00, 0x02b78c00ull);
}

// ============================================================================
// 21. 0x02b78c00: eui::Calc callee #2 frame-rate/delta step (47 insns, pure FP leaf)
// ============================================================================
void hle_game_02b78c00(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];

    uint32_t s0_bits = m_ld32(m, x1);
    float    s0      = t30_u32_to_f32(s0_bits);
    float    s1;

    if (s0 == 0.0f) {
        uint32_t w8 = m_ld32(m, x0 + 4u);
        m_st32(m, x0 + 0xcu, w8);
        s1 = t30_u32_to_f32(w8);
    } else {
        float s2 = m_ldf32(m, x0 + 8u);
        // ARM64 `fcmp s0, s2; b.ge 0x2b78c34`: taken iff ordered s0 >= s2 (NOT taken on NaN).
        if (s0 >= s2) {
            s1 = m_ldf32(m, x0 + 0xcu);
            s0 = s2;
        } else {
            s1 = s0;
            m_st32(m, x0 + 0xcu, s0_bits);
        }
    }

    float s2 = (float)(int32_t)m_ld32(m, x0);
    float s3 = t30_u32_to_f32(0x42700000u); // 60.0f (0x039d6108)
    float s4 = s1 / (s2 * s3);
    s1       = s3 / s1;
    m_stf32(m, x0 + 0x10u, s4);

    if (s0 == 0.0f) {
        float d  = (1.0f / s2) * m_ldf32(m, x1 + 8u);
        float p  = m_ldf32(m, x0 + 0x14u);
        s0       = (s1 * (1.0f - p)) - d;
        float s2_add = s1 + s0;
        // ARM64 `fcmp s0, #0.0; fcsel s0, s2, s0, mi`: mi (N==1) iff ordered s0 < 0.0f.
        s0 = (s0 < 0.0f) ? s2_add : s0;
    } else {
        s0 = m_ldf32(m, x1 + 4u);
    }

    s0 = (s1 - s0) / s1;
    float lim = t30_u32_to_f32(0x3f7fbe77u); // 0.9990000128746033f (0x039d6390)
    // ARM64 `fcmp s0, lim; fcsel s0, s0, +0.0f, lt`: lt (N!=V) is TRUE for s0 < lim OR NaN!
    // Hence selects +0.0f iff ordered s0 >= lim.
    s0 = (s0 >= lim) ? 0.0f : s0;
    m_stf32(m, x0 + 0x14u, s0);
}

// ============================================================================
// 22. 0x02b73f80: eui::Calc callee #3 (27 insns, COLD main_p7)
// ============================================================================
void hle_game_02b73f80(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

    if (m_ld8(m, (uint32_t)x19 + 0x1c9u) != 0u) {
        uint64_t x20 = x19 + 0x120ull;
        c->x[0] = x20;
        t30_call(c, 0x029044b0ull, 0x02b73fa4ull);

        uint32_t w1 = (uint32_t)(int32_t)(int8_t)m_ld8(m, (uint32_t)x19 + 0x1c8u);
        m_st32(m, (uint32_t)x19 + 0x150u, w1);
        c->x[0] = x20;
        c->x[1] = (uint64_t)w1;
        t30_call(c, 0x02904430ull, 0x02b73fb4ull);
    }

    if (m_ld8(m, (uint32_t)x19 + 0x1cau) != 0u) {
        uint64_t x20 = x19 + 0x170ull;
        c->x[0] = x20;
        t30_call(c, 0x029044b0ull, 0x02b73fc8ull);

        uint32_t w1 = (uint32_t)(int32_t)(int8_t)m_ld8(m, (uint32_t)x19 + 0x1c8u);
        m_st32(m, (uint32_t)x19 + 0x1a0u, w1);
        c->x[0]  = x20;
        c->x[1]  = (uint64_t)w1;
        c->x[30] = saved_lr;
        t30_tailcall(c, 0x02904430ull);
        return;
    }

    c->x[30] = saved_lr;
}

// ============================================================================
// 23. 0x02b73ff0: eui::Calc callee #8 (1 insn pure no-op leaf, COLD main_p7)
// ============================================================================
void hle_game_02b73ff0(Cpu *c) {
    (void)c;
}

// ============================================================================
// 24. 0x02da4cd0: eui::Calc callee #4 recursive tree walk (54 insns, COLD main_p7)
// ============================================================================
void hle_game_02da4cd0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x22      = c->x[1];
    uint64_t x21      = c->x[2];
    uint64_t x19      = x20 + 0x110ull;

    c->x[0] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
    t30_rwlock_read_lock_inline(c, x19);
#else
    t30_call(c, 0x029a3520ull, 0x02da4d00ull);
#endif

    uint64_t head = x20 + 0x60ull;
    uint64_t node = m_ld64(m, (uint32_t)head);
    if (node != head) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)head + 0x14u);
        uint64_t end_obj = head - (uint64_t)off;
        uint64_t cur_obj = node - (uint64_t)off;
        do {
            c->x[0] = cur_obj;
            c->x[1] = x22;
            c->x[2] = x21;
            t30_call_hle(c, hle_game_02da4cd0, 0x02da4cd0ull, 0x02da4d30ull);

            uint64_t prev_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off));
            cur_obj = prev_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    uint64_t vfn = 0ull;
    uint32_t w2  = 0u;
    if (m_ld8(m, (uint32_t)x20 + 0x50u) != 0u) {
        c->x[0] = m_ld64(m, (uint32_t)x21);
        x22     = x20 + 0x78ull;
        c->x[1] = x22;
        t30_call_hle(c, hle_game_02da6790, 0x02da6790ull, 0x02da4d58ull);

        m_st64(m, (uint32_t)x21, x22);
        vfn = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x70u);
        w2  = (uint32_t)m_ld8(m, (uint32_t)x20 + 0x50u);
    } else {
        vfn = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x70u);
        w2  = 0u;
    }

    c->x[0] = x20;
    c->x[1] = x22;
    c->x[2] = (uint64_t)w2;
#ifndef GAME_HOT_HLE_STANDALONE
    if (vfn == 0x02da5680ull) {
        c->x[30] = 0x02da4d8cull;
        hle_game_02da5680(c);
    } else {
        t30_call(c, vfn, 0x02da4d8cull);
    }
#else
    t30_call(c, vfn, 0x02da4d8cull);
#endif

    c->x[0]  = x19;
    c->x[30] = saved_lr;
#ifndef GAME_HOT_HLE_STANDALONE
    t30_rwlock_read_unlock_inline(c, x19);
#else
    t30_tailcall(c, 0x029a35d0ull);
#endif
}

// ============================================================================
// 25. 0x02da6790: eui::Calc callee #4 list append helper (14 insns, COLD main_p7)
// ============================================================================
void hle_game_02da6790(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    int64_t  off      = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + 0x2cu);

#ifndef GAME_HOT_HLE_STANDALONE
    t30_list_insert_front_inline(m, x19 + 0x18ull, c->x[1] + (uint64_t)off);
#else
    c->x[0] = x19 + 0x18ull;
    c->x[1] = c->x[1] + (uint64_t)off;
    t30_call(c, 0x02967c40ull, 0x02da67b0ull);
#endif

    m_st32(m, (uint32_t)x19 + 0x28u, m_ld32(m, (uint32_t)x19 + 0x28u) + 1u);
    c->x[30] = saved_lr;
}

// ============================================================================
// 26. 0x02da6600: eui::Calc callee #5 refcount + flush (53 insns)
// ============================================================================
void hle_game_02da6600(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    t30_eui_bump_gen();
#endif
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];

    uint64_t mgr = m_ld64(m, m_ldp32(m, 0x042d0c80u));
    uint64_t x19 = m_ld64(m, (uint32_t)mgr + 0x420u);

    uint64_t head30 = x20 + 0x30ull;
    uint64_t node38 = m_ld64(m, (uint32_t)x20 + 0x38u);
    if (node38 != head30) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x20 + 0x44u);
        uint64_t end_obj = head30 - (uint64_t)off;
        uint64_t cur_obj = node38 - (uint64_t)off;
        do {
            uint64_t rc_addr = m_ld64(m, (uint32_t)cur_obj + 0x10u) + 8ull;
            t30_atomic_inc32(c, rc_addr);

            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    uint64_t head18 = x20 + 0x18ull;
    uint64_t node20 = m_ld64(m, (uint32_t)x20 + 0x20u);
    if (node20 != head18) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x20 + 0x2cu);
        uint64_t end_obj = head18 - (uint64_t)off;
        uint64_t cur_obj = node20 - (uint64_t)off;
        do {
            c->x[0] = cur_obj;
            t30_call_hle(c, hle_game_02da66e0, 0x02da66e0ull, 0x02da669cull);

            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    c->x[0] = x19;
    c->x[1] = x20;
    t30_call_hle(c, hle_game_02da7430, 0x02da7430ull, 0x02da66bcull);

    c->x[0]  = x19;
    c->x[30] = saved_lr;
    t30_tailcall_hle(c, hle_game_02da75a0, 0x02da75a0ull);
}

// ============================================================================
// 27. 0x02da66e0: eui::Calc callee #5 recursive refcount walk (42 insns, COLD main_p7)
// ============================================================================
void hle_game_02da66e0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x0_this  = c->x[0];

    uint64_t head30 = x0_this + 0x30ull;
    uint64_t node38 = m_ld64(m, (uint32_t)x0_this + 0x38u);
    if (node38 != head30) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x0_this + 0x44u);
        uint64_t end_obj = head30 - (uint64_t)off;
        uint64_t cur_obj = node38 - (uint64_t)off;
        do {
            uint64_t rc_addr = m_ld64(m, (uint32_t)cur_obj + 0x10u) + 8ull;
            t30_atomic_inc32(c, rc_addr);

            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    uint64_t head18 = x0_this + 0x18ull;
    uint64_t node20 = m_ld64(m, (uint32_t)x0_this + 0x20u);
    if (node20 != head18) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x0_this + 0x2cu);
        uint64_t end_obj = head18 - (uint64_t)off;
        uint64_t cur_obj = node20 - (uint64_t)off;
        do {
            c->x[0] = cur_obj;
            t30_call_hle(c, hle_game_02da66e0, 0x02da66e0ull, 0x02da6764ull);

            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    c->x[30] = saved_lr;
}

// ============================================================================
// 28. 0x02a27dd0: agl::lyr::RenderDisplay::clear helper (44 insns, COLD main_p6)
// ============================================================================
void hle_game_02a27dd0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x90ull;
    c->sp             = sp;

    uint64_t x21 = c->x[0];
    uint64_t x19 = c->x[1];
    uint64_t x20 = x21 + 0x10ull;

    c->x[0] = sp + 8ull;
    c->x[1] = x19;
    c->x[2] = (uint64_t)m_ld8(m, (uint32_t)x21 + 8u);
    c->x[3] = x20;
    t30_call_hle(c, hle_game_02a2b790, 0x02a2b790ull, 0x02a27e00ull);

    uint64_t cb_obj = m_ld64(m, (uint32_t)x21 + 0xc58u);
    if (cb_obj != 0ull) {
        m_st32(m, (uint32_t)sp + 8u, 0u);
        if ((m_ld8(m, (uint32_t)cb_obj + 0x38u) & 1u) != 0u) {
            uint64_t sub = cb_obj + 0x3cull;
            uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)sub));
            c->x[0] = sub;
            c->x[1] = sp + 8ull;
            t30_call(c, fn, 0x02a27e24ull);
        }
    }

    uint32_t w8  = m_ld32(m, (uint32_t)x21 + 0x738u);
    uint64_t x9  = m_ld64(m, (uint32_t)x21 + 0x70u);
    uint32_t w22 = (x9 == 0ull) ? (w8 & 0xfffffffdu) : w8;

    c->x[0] = x20;
    c->x[1] = x19;
    t30_call(c, 0x029a6140ull, 0x02a27e44ull);

    v_set_u32_zero_hi(c, 0u, m_ld32(m, (uint32_t)x21 + 0x74cu));
    c->x[0] = x20;
    c->x[1] = x19;
    c->x[2] = 0ull;
    c->x[3] = (uint64_t)w22;
    c->x[4] = x21 + 0x73cull;
    c->x[5] = (uint64_t)m_ld32(m, (uint32_t)x21 + 0x750u);
    c->x[6] = x21 + 0x6e8ull;
    c->x[7] = 1ull;
    t30_call(c, 0x029d0c00ull, 0x02a27e6cull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 29. 0x02a2b790: agl::lyr::RenderDisplay draw-info init (12 insns, pure leaf)
// ============================================================================
void hle_game_02a2b790(Cpu *c) {
    uint8_t *m = c->mem;
    uint32_t p = (uint32_t)c->x[0];

    m_st64(m, p + 0x00u, 0ull);
    m_st8(m,  p + 0x08u, (uint8_t)c->x[2]);
    m_st64(m, p + 0x10u, c->x[3]);
    m_st64(m, p + 0x18u, 0ull);
    m_st64(m, p + 0x20u, 0ull);
    m_st32(m, p + 0x28u, 0xffffffffu);
    m_st64(m, p + 0x30u, 0ull);
    m_st64(m, p + 0x38u, 0ull);
    m_st64(m, p + 0x40u, 0ull);
    m_st8(m,  p + 0x48u, 1u);
    m_st64(m, p + 0x50u, c->x[1]);
}

// ============================================================================
// 30. 0x0292f4c0: nn::ui2d::Pane ext-userdata updater (120 insns, COLD main_p6_030)
// ============================================================================
void hle_game_0292f4c0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t w1       = (uint32_t)c->x[1];
    uint64_t x20      = c->x[2];
    uint32_t w3       = (uint32_t)c->x[3];
    uint32_t w4       = (uint32_t)c->x[4];

    uint64_t x21 = m_ld64(m, (uint32_t)x19 + 0xa8u);
    if (x21 == 0ull) {
        uint32_t w22  = w3 + 0x20u;
        int64_t  sx21 = (int64_t)(int32_t)w3;
        c->x[0]       = (uint64_t)w22;
        t30_call(c, 0x02919600ull, 0x0292f548ull);
        uint64_t buf = c->x[0];
        m_st32(m, (uint32_t)buf + 0x00u, 0x31647375u); // "usd1"
        m_st32(m, (uint32_t)buf + 0x04u, w22);
        m_st16(m, (uint32_t)buf + 0x08u, 1u);
        m_st64(m, (uint32_t)buf + 0x0cu, 0x0000000c00000000ull);
        m_st32(m, (uint32_t)buf + 0x14u, 0x00030001u);
        m_st64(m, (uint32_t)buf + 0x18u, 0x0000000800010000ull);
        uint8_t fl = m_ld8(m, (uint32_t)x19 + 0x5cu);
        m_st64(m, (uint32_t)x19 + 0xa8u, buf);
        m_st8(m, (uint32_t)x19 + 0x5cu, fl | 0x40u);
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = buf + 0x20ull;
        c->x[1] = x20;
        c->x[2] = (uint64_t)sx21;
        t30_call(c, 0x0320e430ull, 0x0292f59cull);
#else
        if (sx21 != 0) {
            memcpy(m + (uint32_t)(buf + 0x20ull), m + (uint32_t)x20, (size_t)sx21);
        }
#endif
    } else {
        uint8_t w8 = m_ld8(m, (uint32_t)x19 + 0x5cu);
        if ((w8 & 0x44u) == 0u) {
            x21 = 0ull;
        } else if ((w8 & 0x40u) != 0u && m_ld32(m, (uint32_t)x19 + 0x60u) != 0u) {
            uint32_t w9  = m_ld32(m, (uint32_t)x21 + 0x10u);
            uint64_t x8  = x21 + 0xcull;
            uint32_t w10 = m_ld32(m, (uint32_t)(x8 + (uint64_t)w9) + 4u);
            w9          += w10;
            x8          += (uint64_t)w9;
            if (m_ld32(m, (uint32_t)x8) == 0x15u) {
                int32_t w1_s = (int32_t)w1;
                int32_t idx  = (w1_s > 0xf) ? (w1_s - 9) : w1_s;
                int8_t  b    = (int8_t)m_ld8(m, (uint32_t)(x8 + (uint64_t)(int64_t)idx) + 4u);
                if (b >= 0) {
                    c->x[30] = saved_lr;
                    return;
                }
            }
        }

        if (m_ld32(m, (uint32_t)x19 + 0x60u) == 0u) {
            c->x[0] = x19;
            c->x[1] = x20;
            c->x[2] = (uint64_t)w3;
            t30_call(c, 0x0292f6a0ull, 0x0292f698ull);
        } else {
            c->x[0] = x19;
            c->x[1] = x20;
            c->x[2] = (uint64_t)w3;
            c->x[3] = (uint64_t)(w4 & 1u);
            t30_call(c, 0x0292f810ull, 0x0292f5c4ull);
        }

        if (x21 != 0ull) {
            c->x[0] = x21;
            t30_call(c, 0x02919620ull, 0x0292f5d0ull);
        }
    }

    m_st8(m, (uint32_t)x19 + 0x5cu, m_ld8(m, (uint32_t)x19 + 0x5cu) | 0x40u);
    uint64_t x8 = m_ld64(m, (uint32_t)x19 + 0xa8u);
    if (x8 != 0ull && m_ld8(m, (uint32_t)x8 + 0x16u) == 3u) {
        uint32_t w16      = m_ld32(m, (uint32_t)x8 + 0x10u);
        uint64_t x9       = x8 + 0xcull;
        uint64_t x11_base = x9 + (uint64_t)w16;
        uint32_t cnt      = (uint32_t)m_ld16(m, (uint32_t)x11_base + 2u);
        if (cnt != 0u) {
            uint32_t w11 = m_ld32(m, (uint32_t)x11_base + 4u) + w16;
            uint64_t x11 = x9 + (uint64_t)w11;
            uint64_t x13 = x8 + 0x10ull;
            uint64_t x12 = x11 + 4ull;
            for (uint32_t i = 0u; i < cnt; i++) {
                if (i != 0u) {
                    w16 = m_ld32(m, (uint32_t)x8 + 0x10u);
                }
                uint64_t x17_base = x13 + (uint64_t)w16;
                uint32_t w17      = m_ld32(m, (uint32_t)(x17_base + ((uint64_t)i << 2)));
                uint32_t off16    = w17 + w16;
                uint32_t bit      = m_ld32(m, (uint32_t)(x9 + (uint64_t)off16));
                uint32_t mask     = m_ld32(m, (uint32_t)x19 + 0x60u) | (1u << (bit & 31u));
                m_st32(m, (uint32_t)x19 + 0x60u, mask);
                if (m_ld32(m, (uint32_t)x11) == 0x15u) {
                    int32_t ks   = (int32_t)m_ld32(m, (uint32_t)(x9 + (uint64_t)off16));
                    int32_t slot = (ks > 0xf) ? (ks - 9) : ks;
                    m_st8(m, (uint32_t)(x12 + (uint64_t)(int64_t)slot), (uint8_t)i);
                }
            }
        }
    }

    c->x[30] = saved_lr;
}

#ifndef GAME_HOT_HLE_STANDALONE
// ============================================================================
// Wave Q5 E2a: Per-core (ZERO __thread, ZERO locks!) static visible TextBox
// CB + Glyph-Instance-Buffer cache for nn::ui2d::TextBox::Calculate tail
// (0x0293b810). ALWAYS allocates fresh double-buffered ring offsets from
// [disp+0xb0] on EVERY frame (ZERO stale GPU ring memory!), and memcpy's
// cached uniform CB + binned glyph VB ONLY when 100% of observable fields
// (dirty flags, alpha, pane/proj matrices, material colors, shadow params,
//  font size, UTF-16 string hash, full glyph array hash, sheet flags) match!
// ============================================================================
#define T30_TB_CB_SLOTS     32u
#define T30_TB_MAX_GLYPHS   96u
#define T30_TB_MAX_VB_BYTES (T30_TB_MAX_GLYPHS * 64u) // 6144 bytes (static BSS, zero stack!)

typedef struct T30TbCbSig {
    uint64_t str_hash;
    uint64_t glyph_hash;
    uint32_t heap_epoch;
    uint32_t tb_va;
    uint32_t disp_va;
    uint32_t mat_va;
    uint32_t font_va;
    uint32_t font_vt;
    uint32_t str_ptr;
    uint32_t glyphs_ptr;
    uint32_t sidx_ptr;
    uint32_t pool_align;
    uint32_t pane_w;
    uint32_t pane_h;
    uint32_t font_sx;
    uint32_t font_sy;
    uint32_t vtx_col0;
    uint32_t vtx_col1;
    uint32_t disp_bc;
    uint32_t gcnt;
    uint32_t mat_col0;
    uint32_t mat_col1;
    uint32_t mat_w10;
    uint32_t sh_params[7];
    uint16_t str_len;
    uint16_t h114;
    uint8_t  b116;
    uint8_t  p138_null;
    uint8_t  alpha;
    uint8_t  pane_orig;
    uint8_t  sh_b9;
    uint8_t  mat_fl49;
    uint8_t  mat_sh_col[8]; // 7 bytes at col+0..6 when (mat_w10 & 0x8000) != 0, else 0
} T30TbCbSig;

typedef struct T30TbCbCacheEnt {
    T30TbCbSig sig;
    uint32_t   out_flags_08;
    uint32_t   sheets;
    uint32_t   vb_bytes;
    uint32_t   sheet_tex_w0[8];
    uint8_t    valid;
    uint8_t    sheet_tex_fl[8];
    uint8_t    sidx[T30_TB_MAX_GLYPHS];
    uint8_t    pane_mtx[48];
    uint8_t    proj_mtx[64];
    uint8_t    sheet_tbl[8 * 16];
    uint8_t    cb0[0x80];
    uint8_t    cb1[0x80];
    uint8_t    glyph_vb[T30_TB_MAX_VB_BYTES];
} T30TbCbCacheEnt;

static T30TbCbCacheEnt s_t30_tb_cb_cache[3][T30_TB_CB_SLOTS];

static uint64_t t30_fnv1a_bytes(const uint8_t *p, uint32_t len) {
    uint64_t h = 0xcbf29ce484222325ull;
    uint32_t i = 0u;
    for (; i + 4u <= len; i += 4u) {
        h ^= (uint64_t)le_ld32(p + i);
        h *= 0x100000001b3ull;
    }
    for (; i < len; i++) {
        h ^= (uint64_t)p[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

static bool t30_tb_try_build_sig(const uint8_t *m, uint32_t tb, uint32_t di,
                                 T30TbCbSig *k, uint32_t *out_pool,
                                 uint32_t *out_pool_base, uint32_t *out_vb_bytes) {
    if (acnh_render_trace_active()) return false;
    if ((m_ld8(m, tb + 0x58u) & 0x10u) != 0u) return false;
    if ((m_ld8(m, tb + 0x62u) & 2u) != 0u) return false;
    uint16_t h114 = m_ld16(m, tb + 0x114u);
    if ((h114 & 0x84u) != 0u) return false; // dirty bit2 or per-char anim bit7
    if ((t30_ldarb(m, 0x04a72e78u) & 1u) == 0u) return false;

    uint32_t disp = m_ldp32(m, tb + 0x148u);
    uint32_t mat  = m_ldp32(m, tb + 0x140u);
    uint32_t font = m_ldp32(m, tb + 0xf0u);
    if (!t30_va_ok(disp, 0xc0u) || !t30_va_ok(mat, 0x50u) || !t30_va_ok(font, 0x40u)) return false;
    uint32_t font_vt = m_ldp32(m, font);
    if (!t30_va_ok(font_vt, 8u)) return false;
    if (m_ld8(m, disp + 0xbau) != 0u) return false; // standard 0x40 glyph stride only
    uint8_t sh_b9 = m_ld8(m, disp + 0xb9u);
    if (sh_b9 > 1u) return false;

    int32_t gcap = (int32_t)m_ld32(m, disp + 0x98u);
    uint32_t gcnt = m_ld32(m, disp + 0x9cu);
    uint32_t max_g = ((h114 & 8u) != 0u) ? (T30_TB_MAX_GLYPHS / 2u) : T30_TB_MAX_GLYPHS;
    if (gcap < 1 || gcnt == 0u || gcnt > max_g) return false;

    uint32_t pool = m_ldp32(m, disp + 0xb0u);
    if (!t30_va_ok(pool, 0x50u)) return false;
    uint32_t pool_base = m_ldp32(m, pool + 0x38u);
    if (!t30_va_ok(pool_base, 0x80u)) return false;
    uint64_t align64 = m_ld64(m, pool + 0x20u);
    if (align64 == 0ull || align64 > 0x10000ull || (align64 & (align64 - 1ull)) != 0ull) return false;

    uint32_t glyphs_ptr = m_ldp32(m, disp + 0xa0u);
    uint32_t sidx_ptr   = m_ldp32(m, disp + 0xa8u);
    uint32_t str_ptr    = m_ldp32(m, tb + 0xd8u);
    uint16_t str_len    = m_ld16(m, tb + 0x112u);
    if (str_len == 0u || str_len > 256u) {
        return false;
    }
    uint32_t str_bytes = (uint32_t)str_len * ((m_ld8(m, tb + 0x117u) != 0u) ? 1u : 2u);
    if (!t30_va_ok(glyphs_ptr, gcnt * 0x38u) || !t30_va_ok(sidx_ptr, gcnt) ||
        !t30_va_ok(str_ptr, str_bytes)) {
        return false;
    }

    uint8_t mat_fl49 = m_ld8(m, mat + 0x49u);
    if ((mat_fl49 & 0x18u) != 0u) return false;
    uint32_t mat_w10 = m_ld32(m, mat + 0x10u);

    memset(k, 0, sizeof(*k));
    if ((mat_w10 & 0x8000u) != 0u) {
        uint32_t blob = m_ldp32(m, mat + 0x18u);
        uint32_t x10 = (((mat_w10 & 3u) << 4) + (mat_w10 & 0x30u)) | ((mat_w10 >> 6) & 8u);
        uint32_t x12 = ((mat_w10 >> 4) & 0x1cu) + ((mat_w10 >> 8) & 0xcu) + (((mat_w10 >> 12) & 1u) * 0xcu);
        uint32_t off = (((mat_w10 >> 13) & 3u) + ((mat_w10 >> 2) & 3u)) * 0x14u + (x12 + x10);
        if (!t30_va_ok(blob, off + 7u)) return false;
        memcpy(k->mat_sh_col, m + blob + off, 7u);
    }

    k->heap_epoch = rt_heap_destroy_epoch();
    k->str_hash   = t30_fnv1a_bytes(m + str_ptr, str_bytes);
    k->glyph_hash = t30_fnv1a_bytes(m + glyphs_ptr, gcnt * 0x38u);
    k->tb_va      = tb;
    k->disp_va    = disp;
    k->mat_va     = mat;
    k->font_va    = font;
    k->font_vt    = font_vt;
    k->str_ptr    = str_ptr;
    k->glyphs_ptr = glyphs_ptr;
    k->sidx_ptr   = sidx_ptr;
    k->pool_align = (uint32_t)align64;
    k->pane_w     = m_ld32(m, tb + 0x50u);
    k->pane_h     = m_ld32(m, tb + 0x54u);
    k->font_sx    = m_ld32(m, tb + 0xf8u);
    k->font_sy    = m_ld32(m, tb + 0xfcu);
    k->vtx_col0   = m_ld32(m, tb + 0xe0u);
    k->vtx_col1   = m_ld32(m, tb + 0xe4u);
    k->disp_bc    = m_ld32(m, disp + 0xbcu);
    k->gcnt       = gcnt;
    k->mat_col0   = m_ld32(m, mat + 0x08u);
    k->mat_col1   = m_ld32(m, mat + 0x0cu);
    k->mat_w10    = mat_w10;
    if ((h114 & 8u) != 0u) {
        for (uint32_t j = 0u; j < 7u; j++) {
            k->sh_params[j] = m_ld32(m, tb + 0x11cu + (j << 2));
        }
    } else {
        memset(k->sh_params, 0, sizeof(k->sh_params));
    }
    k->str_len   = str_len;
    k->h114      = h114;
    k->b116      = m_ld8(m, tb + 0x116u);
    k->p138_null = (m_ld64(m, tb + 0x138u) == 0ull) ? 1u : 0u;
    k->alpha     = m_ld8(m, tb + 0x5au);
    k->pane_orig = m_ld8(m, tb + 0x5bu);
    k->sh_b9     = sh_b9;
    k->mat_fl49  = mat_fl49;

    (void)di;
    *out_pool      = pool;
    *out_pool_base = pool_base;
    *out_vb_bytes  = gcnt * (((h114 & 8u) != 0u) ? 0x80u : 0x40u);
    return true;
}

static bool t30_tb_cb_matches(const uint8_t *m, uint32_t tb, uint32_t di,
                              const T30TbCbCacheEnt *e, const T30TbCbSig *k) {
    if (e->valid == 0u || e->sheets > 7u || memcmp(&e->sig, k, sizeof(*k)) != 0) {
        return false;
    }
    if (!t30_va_ok(e->sig.font_va, 0x40u) || m_ldp32(m, e->sig.font_va) != e->sig.font_vt) {
        return false;
    }
    if (memcmp(m + tb + 0x70u, e->pane_mtx, 48u) != 0 ||
        memcmp(m + di + 0x10u, e->proj_mtx, 64u) != 0) {
        return false;
    }
    for (uint32_t s = 0u; s < e->sheets; s++) {
        uint32_t tex = le_ld32(e->sheet_tbl + (s << 4));
        if (!t30_va_ok(tex, 0x20u) ||
            m_ldp32(m, tex) != e->sheet_tex_w0[s] ||
            m_ld8(m, tex + 0x17u) != e->sheet_tex_fl[s]) {
            return false;
        }
    }
    return true;
}
#endif

// ============================================================================
// 31. 0x0293b810: nn::ui2d::TextBox::Calculate tail (175 insns, COLD main_p6_030)
// ============================================================================
void hle_game_0293b810(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t x19      = c->x[0];
    uint64_t x20      = c->x[1];
#ifndef GAME_HOT_HLE_STANDALONE
    bool             tb_memo_ok   = false;
    T30TbCbCacheEnt *tb_slot      = NULL;
    T30TbCbSig       tb_key;
    uint32_t         tb_pool      = 0u;
    uint32_t         tb_pool_base = 0u;
    uint32_t         tb_vb_bytes  = 0u;
    {
        uint32_t tb32 = (uint32_t)x19;
        uint32_t di32 = (uint32_t)x20;
        uint32_t core = t30_core_idx3();
        t30_rec_add_tb(core, tb32);
        if (t30_tb_try_build_sig(m, tb32, di32, &tb_key, &tb_pool, &tb_pool_base, &tb_vb_bytes)) {
            uint32_t idx  = ((tb32 >> 5) ^ (tb32 >> 12)) & (T30_TB_CB_SLOTS - 1u);
            tb_slot = &s_t30_tb_cb_cache[core][idx];
            tb_memo_ok = true;
            if (t30_tb_cb_matches(m, tb32, di32, tb_slot, &tb_key)) {
                uint64_t align  = (uint64_t)tb_key.pool_align;
                uint64_t mask   = 0ull - align;
                uint64_t x24    = (align + 0x7full) & mask;
                uint64_t sz_req = ((x24 << tb_key.sh_b9) + align - 1ull) & mask;
                uint64_t old1;
                if ((m_ld8(m, tb_pool) & 1u) != 0u) {
                    old1 = t30_atomic_fetch_add64(c, m_ld64(m, tb_pool + 0x40u), sz_req);
                } else {
                    old1 = m_ld64(m, tb_pool + 0x40u);
                    m_st64(m, tb_pool + 0x40u, old1 + sz_req);
                }
                m_st32(m, tb_key.disp_va + 0x00u, (uint32_t)old1);
                t30_rec_add_alloc(m, core, (uint64_t)tb_pool, tb_key.disp_va + 0x00u, old1, sz_req, 0u);
                memcpy(m + tb_pool_base + (uint32_t)old1, tb_slot->cb0, 0x80u);
                if (tb_key.sh_b9 != 0u) {
                    memcpy(m + tb_pool_base + (uint32_t)old1 + (uint32_t)x24, tb_slot->cb1, 0x80u);
                }

                uint64_t aligned_vb = ((uint64_t)tb_vb_bytes + align - 1ull) & mask;
                uint64_t old2;
                if ((m_ld8(m, tb_pool) & 1u) != 0u) {
                    old2 = t30_atomic_fetch_add64(c, m_ld64(m, tb_pool + 0x40u), aligned_vb);
                } else {
                    old2 = m_ld64(m, tb_pool + 0x40u);
                    m_st64(m, tb_pool + 0x40u, old2 + aligned_vb);
                }
                m_st32(m, tb_key.disp_va + 0x04u, (uint32_t)old2);
                t30_rec_add_alloc(m, core, (uint64_t)tb_pool, tb_key.disp_va + 0x04u, old2, aligned_vb, 0u);
                m_st32(m, tb_key.disp_va + 0x90u, tb_slot->sheets);
                if (tb_slot->sheets != 0u) {
                    memcpy(m + tb_key.disp_va + 0x10u, tb_slot->sheet_tbl, tb_slot->sheets << 4);
                }
                memcpy(m + tb_key.sidx_ptr, tb_slot->sidx, tb_key.gcnt);
                memcpy(m + tb_pool_base + (uint32_t)old2, tb_slot->glyph_vb, tb_vb_bytes);
                m_st32(m, tb_key.disp_va + 0x08u, tb_slot->out_flags_08);
                return;
            }
        }
    }
#endif
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x170ull;
    c->sp             = sp;

    uint32_t sp32 = (uint32_t)sp;

    // Initialize local struct at [sp + 0xc8 .. sp + 0x13b] (exact [x29, #-0x98..-0x28])
    m_st64(m, sp32 + 0xc8u, 0ull);
    m_st64(m, sp32 + 0xd0u, 0ull);
    m_st64(m, sp32 + 0xd8u, 0ull);
    m_st64(m, sp32 + 0xe0u, 0ull);
    m_st64(m, sp32 + 0xe8u, 0ull);
    m_st64(m, sp32 + 0xf0u, 0ull);
    m_st64(m, sp32 + 0xf8u, 0ull);
    m_st32(m, sp32 + 0x100u, 0x3f800000u);
    m_st64(m, sp32 + 0x104u, 0x3f8000003f800000ull);
    m_st32(m, sp32 + 0x10cu, 0x3f800000u);
    m_st8(m,  sp32 + 0x110u, 0xffu);
    m_st32(m, sp32 + 0x114u, 0u);
    m_st64(m, sp32 + 0x118u, 0ull);
    m_st64(m, sp32 + 0x120u, 0x3f80000000000000ull);
    m_st64(m, sp32 + 0x128u, 0x3f8000003f800000ull);
    m_st32(m, sp32 + 0x130u, 0x3f800000u);
    m_st8(m,  sp32 + 0x134u, 0xffu);
    m_st32(m, sp32 + 0x138u, 0u);

    float s0, s1;
    if ((m_ld8(m, (uint32_t)x19 + 0x62u) & 2u) == 0u) {
        memcpy(m + sp32 + 0x90u, m + (uint32_t)x19 + 0x70u, 0x30u);
#ifndef GAME_HOT_HLE_STANDALONE
        t30_pane_get_vtx_pos_inline(m, (uint32_t)x19, &s0, &s1);
#else
        c->x[0] = x19;
        t30_call(c, 0x0292e990ull, 0x0293b8b4ull);
        s0 = t30_u32_to_f32(t30_v_get_u32(c, 0u));
        s1 = t30_u32_to_f32(t30_v_get_u32(c, 1u));
#endif
    } else {
        c->x[0] = sp + 0x90ull;
        c->x[1] = x20;
        t30_call(c, 0x0293f010ull, 0x0293b8d8ull);
#ifndef GAME_HOT_HLE_STANDALONE
        t30_pane_get_vtx_pos_inline(m, (uint32_t)x19, &s0, &s1);
#else
        c->x[0] = x19;
        t30_call(c, 0x0292e990ull, 0x0293b8e0ull);
        s0 = t30_u32_to_f32(t30_v_get_u32(c, 0u));
        s1 = t30_u32_to_f32(t30_v_get_u32(c, 1u));
#endif
    }
    float    s5, s6;
    uint16_t h114;

    if (m_ld64(m, (uint32_t)x19 + 0x138u) != 0ull) {
        h114 = m_ld16(m, (uint32_t)x19 + 0x114u);
        s5   = 0.0f;
        s6   = 0.0f;
    } else {
        uint8_t  b116 = m_ld8(m, (uint32_t)x19 + 0x116u);
        uint32_t ha   = b116 & 3u;
        if (ha == 0u) {
            s5 = m_ldf32(m, (uint32_t)x19 + 0x50u) * 0.5f;
        } else if (ha == 2u) {
            s5 = m_ldf32(m, (uint32_t)x19 + 0x50u);
        } else {
            s5 = 0.0f;
        }
        h114 = m_ld16(m, (uint32_t)x19 + 0x114u);
        if ((h114 & 0x1000u) != 0u) {
            s6 = m_ldf32(m, (uint32_t)x19 + 0x54u) * 0.5f;
        } else {
            uint32_t va = (b116 >> 2) & 3u;
            if (va == 0u) {
                s6 = m_ldf32(m, (uint32_t)x19 + 0x54u) * 0.5f;
            } else if (va == 2u) {
                s6 = m_ldf32(m, (uint32_t)x19 + 0x54u);
            } else {
                s6 = 0.0f;
            }
        }
    }

    s0 = s0 + s5;
    s1 = s1 - s6;

    // 3x4 identity at [sp + 0x60..0x8f]
    m_st32(m, sp32 + 0x60u, 0x3f800000u);
    m_st32(m, sp32 + 0x64u, 0u);
    m_st64(m, sp32 + 0x68u, 0ull);
    m_st32(m, sp32 + 0x70u, 0u);
    m_st32(m, sp32 + 0x74u, 0x3f800000u);
    m_st64(m, sp32 + 0x78u, 0ull);
    m_st64(m, sp32 + 0x80u, 0ull);
    m_st32(m, sp32 + 0x88u, 0x3f800000u);
    m_st32(m, sp32 + 0x8cu, 0u);

    // Update [sp + 0x90..0xbf] 3x4 matrix: col3 += s0*col0 + s1*col1, col1 = -col1 (exact IEEE bit-order)
#ifdef __WIIU__
    {
        T30PsVec4 c0v, c1v, c3v;
        c0v.u[0] = le_ld32(m + sp32 + 0x90u);
        c0v.u[1] = le_ld32(m + sp32 + 0xa0u);
        c0v.u[2] = le_ld32(m + sp32 + 0xb0u);
        c0v.u[3] = 0u;
        c1v.u[0] = le_ld32(m + sp32 + 0x94u);
        c1v.u[1] = le_ld32(m + sp32 + 0xa4u);
        c1v.u[2] = le_ld32(m + sp32 + 0xb4u);
        c1v.u[3] = 0u;
        c3v.u[0] = le_ld32(m + sp32 + 0x9cu);
        c3v.u[1] = le_ld32(m + sp32 + 0xacu);
        c3v.u[2] = le_ld32(m + sp32 + 0xbcu);
        c3v.u[3] = 0u;
        double a0, a1, b0, b1, t0, t1, d0, d1;
        __asm__ volatile(
            "psq_l    %[a0], 0(%[c0]), 0, 0\n\t"
            "psq_l    %[a1], 8(%[c0]), 0, 0\n\t"
            "psq_l    %[b0], 0(%[c1]), 0, 0\n\t"
            "psq_l    %[b1], 8(%[c1]), 0, 0\n\t"
            "ps_muls0 %[t0], %[a0], %[s0]\n\t"
            "ps_muls0 %[t1], %[a1], %[s0]\n\t"
            "ps_muls0 %[d0], %[b0], %[s1]\n\t"
            "ps_muls0 %[d1], %[b1], %[s1]\n\t"
            "ps_add   %[t0], %[t0], %[d0]\n\t"
            "ps_add   %[t1], %[t1], %[d1]\n\t"
            "ps_neg   %[b0], %[b0]\n\t"
            "ps_neg   %[b1], %[b1]\n\t"
            "psq_st   %[b0], 0(%[c1]), 0, 0\n\t"
            "psq_st   %[b1], 8(%[c1]), 0, 0\n\t"
            "psq_l    %[d0], 0(%[c3]), 0, 0\n\t"
            "psq_l    %[d1], 8(%[c3]), 0, 0\n\t"
            "ps_add   %[d0], %[d0], %[t0]\n\t"
            "ps_add   %[d1], %[d1], %[t1]\n\t"
            "psq_st   %[d0], 0(%[c3]), 0, 0\n\t"
            "psq_st   %[d1], 8(%[c3]), 0, 0\n\t"
            : [a0] "=&f"(a0), [a1] "=&f"(a1), [b0] "=&f"(b0), [b1] "=&f"(b1),
              [t0] "=&f"(t0), [t1] "=&f"(t1), [d0] "=&f"(d0), [d1] "=&f"(d1),
              "+m"(c1v), "+m"(c3v)
            : [c0] "b"(&c0v), [c1] "b"(&c1v), [c3] "b"(&c3v),
              [s0] "f"(s0), [s1] "f"(s1), "m"(c0v)
        );
        le_st32(m + sp32 + 0x94u, c1v.u[0]);
        le_st32(m + sp32 + 0x9cu, c3v.u[0]);
        le_st32(m + sp32 + 0xa4u, c1v.u[1]);
        le_st32(m + sp32 + 0xacu, c3v.u[1]);
        le_st32(m + sp32 + 0xb4u, c1v.u[2]);
        le_st32(m + sp32 + 0xbcu, c3v.u[2]);
    }
#else
    float r00 = m_ldf32(m, sp32 + 0x90u);
    float r01 = m_ldf32(m, sp32 + 0x94u);
    float r03 = m_ldf32(m, sp32 + 0x9cu);
    float r10 = m_ldf32(m, sp32 + 0xa0u);
    float r11 = m_ldf32(m, sp32 + 0xa4u);
    float r13 = m_ldf32(m, sp32 + 0xacu);
    float r20 = m_ldf32(m, sp32 + 0xb0u);
    float r21 = m_ldf32(m, sp32 + 0xb4u);
    float r23 = m_ldf32(m, sp32 + 0xbcu);

    float d0 = (s0 * r00) + (s1 * r01);
    float d1 = (s0 * r10) + (s1 * r11);
    float d2 = (s0 * r20) + (s1 * r21);

    m_st32(m,  sp32 + 0x94u, t30_f32_to_u32(r01) ^ 0x80000000u);
    m_stf32(m, sp32 + 0x9cu, r03 + d0);
    m_st32(m,  sp32 + 0xa4u, t30_f32_to_u32(r11) ^ 0x80000000u);
    m_stf32(m, sp32 + 0xacu, r13 + d1);
    m_st32(m,  sp32 + 0xb4u, t30_f32_to_u32(r21) ^ 0x80000000u);
    m_stf32(m, sp32 + 0xbcu, r23 + d2);
#endif

    m_st64(m, sp32 + 0xe0u, sp + 0x90ull);
    m_st64(m, sp32 + 0xe8u, sp + 0x60ull);

    if ((h114 & 8u) != 0u) {
        m_st32(m, sp32 + 0x40u, m_ld32(m, (uint32_t)x19 + 0x12cu));
        m_st32(m, sp32 + 0x44u, m_ld32(m, (uint32_t)x19 + 0x130u));
        m_st64(m, sp32 + 0x48u, m_ld64(m, (uint32_t)x19 + 0x11cu));
        m_st64(m, sp32 + 0x50u, m_ld64(m, (uint32_t)x19 + 0x124u));
        float sh = m_ldf32(m, (uint32_t)x19 + 0x134u) * m_ldf32(m, (uint32_t)x19 + 0xf8u);
        m_stf32(m, sp32 + 0x58u, sh);
        m_st64(m, sp32 + 0xc8u, sp + 0x40ull);
    }

    c->x[0] = x19;
    c->x[1] = sp + 0xc8ull;
    t30_call_hle(c, hle_game_0293b610, 0x0293b610ull, 0x0293ba58ull);

    uint64_t draw_mtx;
    if ((m_ld8(m, (uint32_t)x19 + 0x62u) & 2u) == 0u) {
        draw_mtx = x20 + 0x10ull;
    } else {
        draw_mtx = sp;
        c->x[0] = x19;
        c->x[1] = sp;
        t30_call_hle(c, hle_game_02930350, 0x02930350ull, 0x0293ba78ull);
        c->x[0] = x19;
        t30_call(c, 0x0292ed20ull, 0x0293ba80ull);
        if ((c->x[0] & 1ull) != 0ull) {
            m_st8(m, sp32 + 0x110u, 0xffu);
        }
    }

    uint16_t h114_2 = m_ld16(m, (uint32_t)x19 + 0x114u);
    c->x[0] = m_ld64(m, (uint32_t)x19 + 0x148u);
    c->x[1] = draw_mtx;
    c->x[2] = sp + 0xc8ull;
    c->x[3] = (uint64_t)((h114_2 >> 11) & 1u);
    c->x[4] = (uint64_t)((h114_2 >> 12) & 1u);
    t30_call_hle(c, hle_game_029028d0, 0x029028d0ull, 0x0293bab8ull);

#ifndef GAME_HOT_HLE_STANDALONE
    if (tb_memo_ok && tb_slot != NULL && rt_heap_destroy_epoch() == tb_key.heap_epoch) {
        uint32_t sheets = m_ld32(m, tb_key.disp_va + 0x90u);
        uint32_t pb_now = m_ldp32(m, tb_pool + 0x38u);
        if (sheets <= 7u && pb_now == tb_pool_base) {
            uint32_t off1  = m_ld32(m, tb_key.disp_va + 0x00u);
            uint32_t off2  = m_ld32(m, tb_key.disp_va + 0x04u);
            uint64_t align = (uint64_t)tb_key.pool_align;
            uint64_t x24   = (align + 0x7full) & (0ull - align);
            uint32_t cb_need = (tb_key.sh_b9 != 0u) ? ((uint32_t)x24 + 0x80u) : 0x80u;
            bool tex_ok = (t30_va_ok(tb_pool_base + off1, cb_need) &&
                           t30_va_ok(tb_pool_base + off2, tb_vb_bytes));
            uint32_t tmp_w0[8];
            uint8_t  tmp_fl[8];
            for (uint32_t s = 0u; s < sheets && tex_ok; s++) {
                uint32_t tex = m_ldp32(m, tb_key.disp_va + 0x10u + (s << 4));
                if (!t30_va_ok(tex, 0x20u)) {
                    tex_ok = false;
                    break;
                }
                tmp_w0[s] = m_ldp32(m, tex);
                tmp_fl[s] = m_ld8(m, tex + 0x17u);
            }
            if (tex_ok) {
                tb_slot->valid        = 0u;
                tb_slot->sig          = tb_key;
                tb_slot->out_flags_08 = m_ld32(m, tb_key.disp_va + 0x08u);
                tb_slot->sheets       = sheets;
                tb_slot->vb_bytes     = tb_vb_bytes;
                for (uint32_t s = 0u; s < sheets; s++) {
                    tb_slot->sheet_tex_w0[s] = tmp_w0[s];
                    tb_slot->sheet_tex_fl[s] = tmp_fl[s];
                }
                memcpy(tb_slot->pane_mtx, m + (uint32_t)x19 + 0x70u, 48u);
                memcpy(tb_slot->proj_mtx, m + (uint32_t)x20 + 0x10u, 64u);
                if (sheets != 0u) {
                    memcpy(tb_slot->sheet_tbl, m + tb_key.disp_va + 0x10u, sheets << 4);
                }
                memcpy(tb_slot->sidx, m + tb_key.sidx_ptr, tb_key.gcnt);
                memcpy(tb_slot->cb0, m + tb_pool_base + off1, 0x80u);
                if (tb_key.sh_b9 != 0u) {
                    memcpy(tb_slot->cb1, m + tb_pool_base + off1 + (uint32_t)x24, 0x80u);
                }
                memcpy(tb_slot->glyph_vb, m + tb_pool_base + off2, tb_vb_bytes);
                tb_slot->valid = 1u;
            }
        }
    }
#endif

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 32. 0x0290b720: nn::font::TextWriterBase::CalcStringRectImpl flags wrapper (33 insns)
// ============================================================================
void hle_game_0290b720(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x90ull;
    c->sp             = sp;

    uint64_t x19 = c->x[0];
    memcpy(m + (uint32_t)sp + 8u, m + (uint32_t)x19, 0x68u);

    c->x[0] = sp + 8ull;
    t30_call_hle(c, hle_game_0290b7b0, 0x0290b7b0ull, 0x0290b778ull);

    V128     saved_v0 = c->v[0];
    uint32_t w9       = m_ld32(m, (uint32_t)sp + 0x1cu);
    uint32_t w8       = m_ld32(m, (uint32_t)sp + 0x20u);
    m_st32(m, (uint32_t)x19 + 0x14u, w9);
    m_st32(m, (uint32_t)x19 + 0x18u, w8);

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = sp + 8ull;
    t30_call(c, 0x02902200ull, 0x0290b78cull);
#endif

    c->v[0]  = saved_v0;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 33. 0x0290b690: nn::font::TextWriterBase::CalcStringRectImpl default wrapper (36 insns)
// ============================================================================
void hle_game_0290b690(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x90ull;
    c->sp             = sp;

    uint64_t x19 = c->x[0];
    memcpy(m + (uint32_t)sp + 8u, m + (uint32_t)x19, 0x68u);

    c->x[0] = sp + 8ull;
    c->x[3] = 0ull;
    c->x[4] = 0ull;
    c->x[5] = 0ull;
    t30_call_hle(c, hle_game_0290b7b0, 0x0290b7b0ull, 0x0290b6f4ull);

    V128     saved_v0 = c->v[0];
    uint32_t w9       = m_ld32(m, (uint32_t)sp + 0x1cu);
    uint32_t w8       = m_ld32(m, (uint32_t)sp + 0x20u);
    m_st32(m, (uint32_t)x19 + 0x14u, w9);
    m_st32(m, (uint32_t)x19 + 0x18u, w8);

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = sp + 8ull;
    t30_call(c, 0x02902200ull, 0x0290b708ull);
#endif

    c->v[0]  = saved_v0;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 34. 0x02da6870: eui::Job::beginRun (64 insns, COLD main_p7)
// ============================================================================
void hle_game_02da6870(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x0      = c->x[0];

    uint64_t head30 = x0 + 0x30ull;
    uint64_t node38 = m_ld64(m, (uint32_t)x0 + 0x38u);
    if (node38 != head30) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x0 + 0x44u);
        uint64_t end_obj = head30 - (uint64_t)off;
        uint64_t cur_obj = node38 - (uint64_t)off;
        do {
            uint64_t p = m_ld64(m, (uint32_t)cur_obj + 0x10u);
            t30_atomic_add32(c, p, 1u);
            t30_dmb_ish();
            p = m_ld64(m, (uint32_t)cur_obj + 0x10u);
            t30_atomic_add32(c, p + 8ull, 0xffffffffu);
            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    uint64_t head48 = x0 + 0x48ull;
    uint64_t node50 = m_ld64(m, (uint32_t)x0 + 0x50u);
    if (node50 != head48) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x0 + 0x5cu);
        uint64_t end_obj = head48 - (uint64_t)off;
        uint64_t cur_obj = node50 - (uint64_t)off;
        do {
            uint64_t p = m_ld64(m, (uint32_t)cur_obj + 0x10u);
            t30_atomic_add32(c, p + 4ull, 1u);
            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    uint64_t head60 = x0 + 0x60ull;
    uint64_t node68 = m_ld64(m, (uint32_t)x0 + 0x68u);
    if (node68 != head60) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x0 + 0x74u);
        uint64_t end_obj = head60 - (uint64_t)off;
        uint64_t cur_obj = node68 - (uint64_t)off;
        do {
            uint64_t p = m_ld64(m, (uint32_t)cur_obj + 0x10u);
            t30_atomic_add32(c, p + 4ull, 1u);
            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }
}

// ============================================================================
// 35. 0x02da6970: eui::Job::run (39 insns, COLD main_p7)
//     Wave F2: Core 1 main-thread Top-8 target profiler + inlined 0x02967ce0.
//     Wave H: [eui-prof] gated strictly on ACNH_DIAG_PROFILERS (0 overhead in prod!).
// ============================================================================
#if !defined(GAME_HOT_HLE_STANDALONE) && ACNH_DIAG_PROFILERS
typedef struct T30EuiProfSlot {
    uint32_t target_pc;
    uint32_t calls;
    uint64_t total_ns;
} T30EuiProfSlot;

static T30EuiProfSlot s_t30_eui_prof[16];
static uint32_t       s_t30_eui_prof_n = 0u;
static uint32_t       s_t30_eui_prof_ovf = 0u;

static void __attribute__((noinline, cold)) t30_eui_prof_dump_and_reset(void) {
    // Select top 8 targets by total_ns (tiny 16-slot selection sort, zero stack bloat)
    uint32_t order[8];
    uint32_t used_mask = 0u;
    uint32_t count = 0u;
    for (uint32_t k = 0u; k < 8u; k++) {
        uint32_t best_idx = 16u;
        uint64_t best_ns  = 0ull;
        for (uint32_t i = 0u; i < 16u; i++) {
            if ((used_mask & (1u << i)) != 0u || s_t30_eui_prof[i].target_pc == 0u) {
                continue;
            }
            if (best_idx == 16u || s_t30_eui_prof[i].total_ns > best_ns) {
                best_idx = i;
                best_ns  = s_t30_eui_prof[i].total_ns;
            }
        }
        if (best_idx == 16u) {
            break;
        }
        order[count++] = best_idx;
        used_mask |= (1u << best_idx);
    }

    uint64_t sum_ns = 0ull;
    for (uint32_t i = 0u; i < 16u; i++) {
        sum_ns += s_t30_eui_prof[i].total_ns;
    }

    char   buf[384];
    int    pos = snprintf(buf, sizeof buf, "[eui-prof] n=%u ovf=%u sum=%.2fms top:",
                          (unsigned)s_t30_eui_prof_n, (unsigned)s_t30_eui_prof_ovf,
                          (double)sum_ns * 1e-6);
    for (uint32_t k = 0u; k < count && pos > 0 && (size_t)pos < sizeof buf - 2u; k++) {
        const T30EuiProfSlot *s = &s_t30_eui_prof[order[k]];
        int n = snprintf(buf + pos, sizeof buf - (size_t)pos, " %08x=%.2fms(%u)",
                         (unsigned)s->target_pc, (double)s->total_ns * 1e-6, (unsigned)s->calls);
        if (n > 0) {
            pos += n;
        }
    }
    LOG("%s\n", buf);

    memset(s_t30_eui_prof, 0, sizeof s_t30_eui_prof);
    s_t30_eui_prof_n   = 0u;
    s_t30_eui_prof_ovf = 0u;
}

ACNH_ALWAYS_INLINE uint32_t t30_eui_prof_resolve_key(const uint8_t *m, uint64_t job, uint64_t fn) {
    uint32_t key = (uint32_t)fn;
    if (fn == 0x02da6c70ull) {
        // eui::DelegateJob::run -> resolve sead::Delegate::invoke (0x02da6410 / 0x02da6380) real target
        uint32_t del_vt = m_ldp32(m, (uint32_t)job + 0x78u);
        uint64_t del_fn = m_ld64(m, del_vt);
        if (del_fn == 0x02da6410ull || del_fn == 0x02da6380ull) {
            uint64_t obj   = m_ld64(m, (uint32_t)job + 0x80u);
            uint64_t mfn   = m_ld64(m, (uint32_t)job + 0x88u);
            uint64_t delta = m_ld64(m, (uint32_t)job + 0x90u);
            if (obj != 0ull && ((delta & 1ull) | mfn) != 0ull) {
                if ((delta & 1ull) == 0ull) {
                    key = (uint32_t)mfn;
                } else {
                    uint64_t adj = obj + (uint64_t)((int64_t)delta >> 1);
                    key = (uint32_t)m_ld64(m, m_ldp32(m, (uint32_t)adj) + (uint32_t)mfn);
                }
            }
        } else {
            key = (uint32_t)del_fn;
        }
    }
    return key;
}

ACNH_ALWAYS_INLINE void t30_eui_prof_record(uint32_t key, uint64_t dt_ns) {
    for (uint32_t i = 0u; i < 16u; i++) {
        if (s_t30_eui_prof[i].target_pc == key) {
            s_t30_eui_prof[i].calls++;
            s_t30_eui_prof[i].total_ns += dt_ns;
            goto done;
        }
        if (s_t30_eui_prof[i].target_pc == 0u) {
            s_t30_eui_prof[i].target_pc = key;
            s_t30_eui_prof[i].calls     = 1u;
            s_t30_eui_prof[i].total_ns  = dt_ns;
            goto done;
        }
    }
    s_t30_eui_prof_ovf++;
done:
    if (__builtin_expect(++s_t30_eui_prof_n >= 600u, 0)) {
        t30_eui_prof_dump_and_reset();
    }
}
#endif

void hle_game_02da6970(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x10u);
#ifndef GAME_HOT_HLE_STANDALONE
#if ACNH_DIAG_PROFILERS
        const int      prof_on = (g_acnh_phase_timers.main_cpu == (const void *)c);
        const uint32_t key     = prof_on ? t30_eui_prof_resolve_key(m, x19, fn) : 0u;
        const uint64_t t0      = prof_on ? wiiu_time_ns() : 0ull;
#endif
        if (fn == 0x02da6c70ull) {
            // Inline 0x02da6c70 (eui::DelegateJob::run) -> 0x02da6410 / 0x02da6380 (sead::Delegate::invoke)
            // eliminates 2 cross-RPL trampolines into COLD main_p7 per UI job!
            uint64_t del    = x19 + 0x78ull;
            uint64_t del_fn = m_ld64(m, m_ldp32(m, (uint32_t)del));
            if (del_fn == 0x02da6410ull || del_fn == 0x02da6380ull) {
                uint64_t obj   = m_ld64(m, (uint32_t)del + 8u);
                uint64_t mfn   = m_ld64(m, (uint32_t)del + 0x10u);
                uint64_t delta = m_ld64(m, (uint32_t)del + 0x18u);
                if (obj != 0ull && ((delta & 1ull) | mfn) != 0ull) {
                    uint64_t adj = obj + (uint64_t)((int64_t)delta >> 1);
                    uint64_t tgt = ((delta & 1ull) != 0ull)
                                       ? m_ld64(m, m_ldp32(m, (uint32_t)adj) + (uint32_t)mfn)
                                       : mfn;
                    c->x[0] = adj;
                    if (tgt == 0x02da50f0ull) {
                        c->x[30] = 0x02da6990ull;
                        hle_game_02da50f0(c);
                    } else if (tgt == 0x02da5170ull) {
                        c->x[30] = 0x02da6990ull;
                        hle_game_02da5170(c);
                    } else if (tgt == 0x02da51f0ull) {
                        c->x[30] = 0x02da6990ull;
                        hle_game_02da51f0(c);
                    } else if (tgt == 0x02da4000ull) {
                        c->x[30] = 0x02da6990ull;
                        hle_game_02da4000(c);
                    } else if (tgt == 0x02da5620ull) {
                        c->x[30] = 0x02da6990ull;
                        hle_game_02da5620(c);
                    } else if (tgt == 0x02da5710ull) {
                        c->x[30] = 0x02da6990ull;
                        hle_game_02da5710(c);
                    } else {
                        t30_call(c, tgt, 0x02da6990ull);
                    }
                }
            } else if (del_fn != 0x010219d0ull) {
                c->x[0] = del;
                t30_call(c, del_fn, 0x02da6990ull);
            }
        } else {
            c->x[0] = x19;
            t30_call(c, fn, 0x02da6990ull);
        }
#if ACNH_DIAG_PROFILERS
        if (prof_on) {
            t30_eui_prof_record(key, wiiu_time_ns() - t0);
        }
#endif
#else
        c->x[0] = x19;
        t30_call(c, fn, 0x02da6990ull);
#endif
    }

    if (m_ld32(m, (uint32_t)x19 + 0x28u) == 0u) {
        c->x[30] = saved_lr;
        return;
    }

    uint64_t mgr = m_ld64(m, m_ldp32(m, 0x042d0c80u));
    uint64_t x20 = m_ld64(m, (uint32_t)mgr + 0x420u);
    uint64_t x21 = x19 + 0x18ull;

    do {
#ifndef GAME_HOT_HLE_STANDALONE
        uint64_t popped = t30_offset_list_pop_front_inline(m, x21);
#else
        c->x[0] = x21;
        t30_call(c, 0x02967ce0ull, 0x02da69b4ull);
        uint64_t popped = c->x[0];
#endif
        if (popped != 0ull) {
            int64_t off = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + 0x2cu);
            c->x[0]     = x20;
            c->x[1]     = popped - (uint64_t)off;
            t30_call_hle(c, hle_game_02da7430, 0x02da7430ull, 0x02da69c8ull);
        } else {
            c->x[0] = x20;
            c->x[1] = 0ull;
            t30_call_hle(c, hle_game_02da7430, 0x02da7430ull, 0x02da69e0ull);
        }
    } while (m_ld32(m, (uint32_t)x19 + 0x28u) != 0u);

    c->x[0]  = x20;
    c->x[30] = saved_lr;
    t30_tailcall_hle(c, hle_game_02da75a0, 0x02da75a0ull);
}

// ============================================================================
// 36. 0x02da6a10: eui::Job::endRun (80 insns, COLD main_p7)
// ============================================================================
void hle_game_02da6a10(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x0      = c->x[0];
    uint32_t w8      = 0u;

    uint64_t head30 = x0 + 0x30ull;
    uint64_t node38 = m_ld64(m, (uint32_t)x0 + 0x38u);
    if (node38 != head30) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x0 + 0x44u);
        uint64_t end_obj = head30 - (uint64_t)off;
        uint64_t cur_obj = node38 - (uint64_t)off;
        do {
            uint64_t p = m_ld64(m, (uint32_t)cur_obj + 0x10u);
            t30_atomic_add32(c, p, 0xffffffffu);
            p = m_ld64(m, (uint32_t)cur_obj + 0x10u);
            if (m_ld32(m, (uint32_t)p) == 0u) {
                w8 |= 1u;
            }
            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    uint64_t head48 = x0 + 0x48ull;
    uint64_t node50 = m_ld64(m, (uint32_t)x0 + 0x50u);
    if (node50 != head48) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x0 + 0x5cu);
        uint64_t end_obj = head48 - (uint64_t)off;
        uint64_t cur_obj = node50 - (uint64_t)off;
        do {
            uint64_t p = m_ld64(m, (uint32_t)cur_obj + 0x10u);
            t30_atomic_add32(c, p + 4ull, 0xffffffffu);
            p = m_ld64(m, (uint32_t)cur_obj + 0x10u);
            if (m_ld32(m, (uint32_t)p + 4u) == 0u) {
                w8 |= 1u;
            }
            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    uint64_t head60 = x0 + 0x60ull;
    uint64_t node68 = m_ld64(m, (uint32_t)x0 + 0x68u);
    if (node68 != head60) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x0 + 0x74u);
        uint64_t end_obj = head60 - (uint64_t)off;
        uint64_t cur_obj = node68 - (uint64_t)off;
        do {
            uint64_t p = m_ld64(m, (uint32_t)cur_obj + 0x10u);
            t30_atomic_add32(c, p + 4ull, 0xffffffffu);
            p = m_ld64(m, (uint32_t)cur_obj + 0x10u);
            if (m_ld32(m, (uint32_t)p + 4u) == 0u) {
                w8 |= 1u;
            }
            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    c->x[0] = (uint64_t)(w8 & 1u);
}

// ============================================================================
// 37. 0x02da6b50: eui::Job::isReady (64 insns, COLD main_p7)
// ============================================================================
void hle_game_02da6b50(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x0      = c->x[0];

    uint64_t head30 = x0 + 0x30ull;
    uint64_t node38 = m_ld64(m, (uint32_t)x0 + 0x38u);
    if (node38 != head30) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x0 + 0x44u);
        uint64_t end_obj = head30 - (uint64_t)off;
        uint64_t cur_obj = node38 - (uint64_t)off;
        do {
            uint32_t p = m_ldp32(m, (uint32_t)cur_obj + 0x10u);
            if (m_ld32(m, p + 4u) != 0u) {
                c->x[0] = 0ull;
                return;
            }
            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    uint64_t head48 = x0 + 0x48ull;
    uint64_t node50 = m_ld64(m, (uint32_t)x0 + 0x50u);
    if (node50 != head48) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x0 + 0x5cu);
        uint64_t end_obj = head48 - (uint64_t)off;
        uint64_t cur_obj = node50 - (uint64_t)off;
        do {
            uint32_t p = m_ldp32(m, (uint32_t)cur_obj + 0x10u);
            if (m_ld32(m, p) != 0u) {
                c->x[0] = 0ull;
                return;
            }
            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    uint64_t head60 = x0 + 0x60ull;
    uint64_t node68 = m_ld64(m, (uint32_t)x0 + 0x68u);
    if (node68 != head60) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x0 + 0x74u);
        uint64_t end_obj = head60 - (uint64_t)off;
        uint64_t cur_obj = node68 - (uint64_t)off;
        do {
            uint32_t p   = m_ldp32(m, (uint32_t)cur_obj + 0x10u);
            uint32_t v8  = m_ld32(m, p + 8u);
            uint32_t lim = (uint32_t)m_ld8(m, (uint32_t)cur_obj + 0x18u);
            if (v8 > lim) {
                c->x[0] = 0ull;
                return;
            }
            t30_dmb_ish();
            p = m_ldp32(m, (uint32_t)cur_obj + 0x10u);
            if (m_ld32(m, p) != 0u) {
                c->x[0] = 0ull;
                return;
            }
            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    c->x[0] = 1ull;
}

// ============================================================================
// 38. 0x02da7430: eui::JobMgr::pushJob thunk -> 0x02da7440 (1 insn)
// ============================================================================
void hle_game_02da7430(Cpu *c) {
    t30_tailcall_hle(c, hle_game_02da7440, 0x02da7440ull);
}

// ============================================================================
// 39. 0x02da7440: eui::JobMgr::pushJob impl (88 insns, COLD main_p7)
// ============================================================================
void hle_game_02da7440(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x19      = c->x[1];

    uint32_t core_id;
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)m_ld32(m, m_ldp32(m, 0x042d2198u));
    t30_call(c, 0x0320e5c0ull, 0x02da7474ull);
    if (c->x[0] != 0ull) {
        core_id = (uint32_t)c->x[0] - 1u;
    } else {
        t30_call(c, 0x0320e5e0ull, 0x02da7484ull);
        core_id = (uint32_t)c->x[0];
    }
#else
    {
        uint32_t slot_ptr = m_ldp32(m, 0x042d2198u);
        uint32_t slot     = m_ld32(m, slot_ptr);
        uint32_t tp       = m_ldp32(m, (uint32_t)c->tpidrro + 0x1f8u);
        uint64_t tls_val  = m_ld64(m, tp + 0x80u + (slot << 3));
        if (tls_val != 0ull) {
            core_id = (uint32_t)tls_val - 1u;
        } else {
            core_id = rt_current_core(c);
        }
    }
#endif

#ifdef GAME_HOT_HLE_STANDALONE
    int64_t freq = (int64_t)m_ld64(m, m_ldp32(m, 0x042d1150u));
    int64_t hi   = (int64_t)t30_smulh64((uint64_t)freq, 0x431bde82d7b634dbull);
    int64_t x25  = (hi >> 18) + (int64_t)((uint64_t)hi >> 63);
#endif

    uint32_t qva = (uint32_t)x20 + 0x850u;
    uint32_t w23 = core_id & 0xffu;
    uint32_t x24 = core_id & 0xfu;

    uint32_t w9, w8_locked;
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t spins = 0u;
#endif
    for (;;) {
        w9             = m_ld32(m, qva);
        uint32_t owner = (w9 >> 16) & 0xfu;
        if (owner == 0xfu) {
            uint32_t hi16 = ((w9 >> 16) & 0xfff0u) | x24;
            w8_locked     = (w9 & 0xffffu) | (hi16 << 16);
            if (t30_cas32(c, (uint64_t)qva, w9, w8_locked)) {
                break;
            }
            continue;
        }
        if (owner == w23) {
#ifdef GAME_HOT_HLE_STANDALONE
            if ((t30_ldarb(m, 0x04a90e38u) & 1u) == 0u) {
                c->x[0] = 0x04a90e38ull;
                t30_call(c, 0x0320e3e0ull, 0x02da752cull);
                if ((uint32_t)c->x[0] != 0u) {
                    m_st64(m, 0x04a90e30u, (uint64_t)x25);
                    c->x[0] = 0x04a90e38ull;
                    t30_call(c, 0x0320e3f0ull, 0x02da753cull);
                }
            }
            c->x[0] = m_ld64(m, 0x04a90e30u);
            t30_call(c, 0x029a2f90ull, 0x02da74d8ull);
#else
            wiiu_thread_yield();
#endif
        } else {
#ifndef GAME_HOT_HLE_STANDALONE
            if (++spins >= 64u) {
                spins = 0u;
                wiiu_thread_yield();
            } else {
                __asm__ __volatile__("" ::: "memory");
            }
#endif
        }
    }

    uint32_t slot = (w9 + (w9 >> 8)) & 0xffu;
    m_st64(m, (uint32_t)x20 + (slot << 3) + 0x50u, x19);

    uint32_t w11   = ((w9 + 0x100u) & 0xff00u) | (w9 & 0xffu);
    uint32_t w10   = (w9 + 0x00100000u) & 0xfff00000u;
    t30_dmb_ish();
    uint32_t new_v = w11 | w10 | 0x000f0000u;
    (void)t30_cas32(c, (uint64_t)qva, w8_locked, new_v);

    c->x[30] = saved_lr;
}

// ============================================================================
// 40. 0x02da75a0: eui::JobMgr::wakeWorkers (33 insns, COLD main_p7)
// ============================================================================
#ifndef GAME_HOT_HLE_STANDALONE
// Wave I Fix 1A/1C: Strongly overridden by game_hot_hle_t12_sys.c (3-state cancellable-wake);
// weak fallback uses ldx32/stx32 atomic OR so standalone/partial links have ZERO undefined weak relocs.
__attribute__((weak)) void t12_eui_wake_workers(Cpu *c, uint32_t mgr, uint32_t mask) {
    uint8_t *m    = c->mem;
    uint32_t bits = mask & 6u;
    if (bits == 0u) {
        return;
    }
    uint32_t prev;
    do {
        prev = (uint32_t)ldx32(c, (uint64_t)(mgr + 0x858u));
    } while (stx32(c, (uint64_t)(mgr + 0x858u), (uint64_t)(prev | bits)) != 0u);
    t30_dmb_ish();
    uint32_t to_wake = bits & ~prev;
    if ((to_wake & 2u) != 0u) {
        c->x[0] = m_ld64(m, mgr + 0x08u) + 0x160ull;
        hle_nn_os_signal_light_event(c);
    }
    if ((to_wake & 4u) != 0u) {
        c->x[0] = m_ld64(m, mgr + 0x10u) + 0x160ull;
        hle_nn_os_signal_light_event(c);
    }
}
#endif

void hle_game_02da75a0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];

    if ((m_ld32(m, (uint32_t)x19 + 0x48u) & 0xfffffffeu) != 2u) {
        return;
    }
    if ((m_ld32(m, (uint32_t)x19 + 0x850u) & 0xff00u) == 0u) {
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint32_t w20      = m_ld32(m, (uint32_t)x19 + 0x854u);
#ifdef GAME_HOT_HLE_STANDALONE
    m_st32(m, (uint32_t)x19 + 0x858u, w20);
    t30_dmb_ish();

    if ((w20 & 1u) != 0u) {
        uint64_t ev = m_ld64(m, (uint32_t)x19 + 0x00u) + 0x140ull;
        c->x[0] = ev;
        t30_call(c, 0x029a2810ull, 0x02da75fcull);
    }
    if ((w20 & 2u) != 0u) {
        uint64_t ev = m_ld64(m, (uint32_t)x19 + 0x08u) + 0x140ull;
        c->x[0] = ev;
        t30_call(c, 0x029a2810ull, 0x02da760cull);
    }
    if ((w20 & 4u) != 0u) {
        uint64_t ev = m_ld64(m, (uint32_t)x19 + 0x10u) + 0x140ull;
        c->x[0]  = ev;
        c->x[30] = saved_lr;
        t30_tailcall(c, 0x029a2810ull);
        return;
    }
#else
    // Wave I Fix 1A/1C + Wave M EUI-1: Replace non-atomic m_st32([mgr+0x858], w20) with
    // GX2-gated atomic OR + 3-state cancellable-wake via t12_eui_wake_workers (never wake
    // w0/bit 0, and never wake Core 0/bit 1 while GX2 is replaying OR FIFO-pending!).
    uint32_t wake_mask = w20 & 6u;
    if (t30_gx2_replaying() != 0u || t30_gx2_fifo_pending() != 0u) {
        wake_mask &= ~2u;
    }
    if (wake_mask != 0u) {
        t12_eui_wake_workers(c, (uint32_t)x19, wake_mask);
    }
#endif

    c->x[30] = saved_lr;
}

// ============================================================================
// Wave F2 (20 New 0-ULP Native C HLEs: ReadWriteLock + eui/Layout + TextBox/
//          DispStringBuffer + Picture/Material Draw)
// ============================================================================

// ============================================================================
// 41. 0x029a3520: sead::ReadWriteLock::readLock (38 insns)
// ============================================================================
void hle_game_029a3520(Cpu *c) {
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x21      = x20 + 0x50ull;
    uint64_t x19      = x20 + 8ull;

    if (__builtin_expect(t30_atomic_fetch_add32(c, x21, 1u) != 0u, 0)) {
        c->x[0] = x19;
        t30_call(c, 0x029a3860ull, 0x029a3558ull);
    }

    if (t30_atomic_fetch_add32(c, x20, 1u) == 0u) {
        if (__builtin_expect(t30_atomic_fetch_add32(c, x20 + 0xa0ull, 1u) != 0u, 0)) {
            c->x[0] = x20 + 0x58ull;
            t30_call(c, 0x029a3860ull, 0x029a358cull);
        }
    }

    if (__builtin_expect(t30_atomic_fetch_add32(c, x21, 0xffffffffu) != 1u, 0)) {
        c->x[0]  = x19;
        c->x[30] = saved_lr;
        t30_tailcall(c, 0x029a3870ull);
        return;
    }

    c->x[30] = saved_lr;
}

// ============================================================================
// 42. 0x029a35d0: sead::ReadWriteLock::readUnlock (16 insns)
// ============================================================================
void hle_game_029a35d0(Cpu *c) {
    uint64_t x0 = c->x[0];
    if (t30_atomic_fetch_add32(c, x0, 0xffffffffu) == 1u) {
        if (__builtin_expect(t30_atomic_fetch_add32(c, x0 + 0xa0ull, 0xffffffffu) != 1u, 0)) {
            c->x[0] = x0 + 0x58ull;
            t30_tailcall(c, 0x029a3870ull);
            return;
        }
    }
}

// ============================================================================
// 43. 0x02da5680: eui::Screen::buildJobDag (33 insns, COLD main_p7, 143 vtables)
// ============================================================================
void hle_game_02da5680(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint64_t x1_arg   = c->x[1];
    uint32_t w2       = (uint32_t)c->x[2];

    if ((w2 & 1u) != 0u) {
        uint64_t x20 = x19 + 0x220ull;
        c->x[0]      = x1_arg;
        c->x[1]      = x20;
        t30_call_hle(c, hle_game_02da6790, 0x02da6790ull, 0x02da56a8ull);

        uint64_t x21 = x19 + 0x2b8ull;
        c->x[0]      = x20;
        c->x[1]      = x21;
        t30_call_hle(c, hle_game_02da6790, 0x02da6790ull, 0x02da56b8ull);

        c->x[0]  = x21;
        c->x[1]  = x19 + 0x350ull;
        c->x[30] = saved_lr;
        t30_tailcall_hle(c, hle_game_02da6790, 0x02da6790ull);
        return;
    }

    if (m_ld8(m, (uint32_t)x19 + 0x21eu) != 0u) {
        c->x[0]  = x1_arg;
        c->x[1]  = x19 + 0x2b8ull;
        c->x[30] = saved_lr;
        t30_tailcall_hle(c, hle_game_02da6790, 0x02da6790ull);
        return;
    }

    c->x[30] = saved_lr;
}

// ============================================================================
// 44. 0x02da5780: eui::Screen::draw (54 insns, COLD main_p7, 143 vtables)
// ============================================================================
void hle_game_02da5780(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self    = c->x[0];
    if (m_ld8(m, (uint32_t)self + 0x21eu) == 0u) {
        return;
    }

    uint64_t x19     = c->x[1];
    uint64_t draw_a0 = m_ld64(m, (uint32_t)x19);
    if (m_ld32(m, (uint32_t)draw_a0 + 0x28u) != m_ld32(m, (uint32_t)self + 0x218u)) {
        return;
    }

    uint64_t saved_lr = c->x[30];
    if (m_ld8(m, (uint32_t)self + 0x21cu) != 0u) {
        uint64_t head = self + 0x1c8ull;
        uint64_t node = m_ld64(m, (uint32_t)self + 0x1d0u);
        if (node != head) {
            int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)self + 0x1dcu);
            uint64_t end_obj = head - (uint64_t)off;
            uint64_t cur_obj = node - (uint64_t)off;
            do {
                c->x[0] = cur_obj;
                c->x[1] = x19;
                t30_call_hle(c, hle_game_02cb0900, 0x02cb0900ull, 0x02da57e8ull);
                uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
                cur_obj = next_node - (uint64_t)off;
            } while (cur_obj != end_obj);
        }
    } else {
#ifndef GAME_HOT_HLE_STANDALONE
        uint32_t eui_gen = t30_eui_load_gen();
        if (!acnh_render_trace_active() &&
            t30_vis_is_zero(s_t30_scr_vis, (uint32_t)self, eui_gen)) {
            c->x[30] = saved_lr;
            return;
        }
#endif
        uint64_t head = self + 0x1e0ull;
        uint64_t node = m_ld64(m, (uint32_t)self + 0x1e8u);
        if (node != head) {
            int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)self + 0x1f4u);
            uint64_t end_obj = head - (uint64_t)off;
            uint64_t cur_obj = node - (uint64_t)off;
            int      first   = 1;
            do {
                uint64_t a1 = first ? draw_a0 : m_ld64(m, (uint32_t)x19);
                first = 0;
                c->x[0] = cur_obj;
                c->x[1] = a1;
                c->x[2] = m_ld64(m, (uint32_t)x19 + 8u);
                t30_call_hle(c, hle_game_02cf1740, 0x02cf1740ull, 0x02da5834ull);
                uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
                cur_obj = next_node - (uint64_t)off;
            } while (cur_obj != end_obj);
        }
    }

    c->x[30] = saved_lr;
}

// ============================================================================
// 45. 0x02cf1740: eui::LayoutEx::draw (38 insns, COLD main_p7)
// ============================================================================
void hle_game_02cf1740(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint64_t x20      = c->x[1];

    uint64_t dinfo = m_ld64(m, (uint32_t)x19 + 0x28u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (!acnh_render_trace_active() &&
        t30_vis_is_zero(s_t30_lx_vis, (uint32_t)x19, t30_eui_load_gen()) &&
        m_ld64(m, (uint32_t)dinfo + 0x1b0u) == (dinfo + 0x1a8ull)) {
        m_st64(m, (uint32_t)dinfo + 0x1a0u, 0ull);
        c->x[30] = saved_lr;
        return;
    }
#endif
    m_st64(m, (uint32_t)dinfo + 0x1a0u, c->x[2]);

    uint64_t head = x19 + 0x60ull;
    uint64_t node = m_ld64(m, (uint32_t)x19 + 0x68u);
    if (node != head) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + 0x74u);
        uint64_t end_obj = head - (uint64_t)off;
        uint64_t cur_obj = node - (uint64_t)off;
        do {
#ifndef GAME_HOT_HLE_STANDALONE
            uint64_t cur_node = cur_obj + (uint64_t)off;
            uint64_t layout   = 0ull;
            uint32_t lvt      = 0u;
            uint64_t fn       = 0ull;
            if (__builtin_expect(cur_obj < (uint64_t)GUEST_LO || cur_obj >= (uint64_t)GUEST_HI ||
                                 cur_node < (uint64_t)GUEST_LO || cur_node >= (uint64_t)GUEST_HI ||
                                 (layout = m_ld64(m, (uint32_t)cur_obj + 0x18u)) < (uint64_t)GUEST_LO ||
                                 layout >= (uint64_t)GUEST_HI ||
                                 (lvt = m_ldp32(m, (uint32_t)layout)) < (uint32_t)GUEST_LO ||
                                 lvt >= (uint32_t)GUEST_HI ||
                                 (fn = m_ld64(m, lvt + 0x60u)) == 0ull, 0)) {
                static uint32_t s_bad_lx_log = 0u;
                if (s_bad_lx_log < 4u) {
                    s_bad_lx_log++;
                    LOG("[t30/guard] LayoutEx::draw bad cur_obj=0x%llx layout=0x%llx vt=0x%x fn=0x%llx lx=0x%llx\n",
                        (unsigned long long)cur_obj, (unsigned long long)layout,
                        (unsigned)lvt, (unsigned long long)fn, (unsigned long long)x19);
                }
                break;
            }
            uint64_t cmd = m_ld64(m, (uint32_t)x20 + 0x50u) + 8ull;
            c->x[0] = layout;
            c->x[1] = m_ld64(m, (uint32_t)x19 + 0x28u);
            c->x[2] = cmd;
            if (fn == 0x0291c360ull) {
                if (!acnh_render_trace_active() &&
                    t30_vis_is_zero(s_t30_lay_vis, (uint32_t)layout, t30_eui_load_gen())) {
                    // Exact beginLayout/endLayout side effects when layout has 0 visible drawables
                    uint32_t di32 = (uint32_t)c->x[1];
                    m_st8(m,  di32 + 0x18cu, 1u);
                    m_st64(m, di32 + 0x190u, 0ull);
                    m_st16(m, di32 + 0x198u, 0u);
                    m_st64(m, di32 + 0xc0u,  0ull);
                } else {
                    c->x[30] = 0x02cf17a0ull;
                    hle_game_0291c360(c);
                }
            } else {
                t30_call(c, fn, 0x02cf17a0ull);
            }
            uint64_t next_node = m_ld64(m, (uint32_t)cur_node + 8u);
            if (__builtin_expect(next_node == cur_node ||
                                 next_node < (uint64_t)GUEST_LO ||
                                 next_node >= (uint64_t)GUEST_HI, 0)) {
                static uint32_t s_bad_lx_next_log = 0u;
                if (s_bad_lx_next_log < 4u) {
                    s_bad_lx_next_log++;
                    LOG("[t30/guard] LayoutEx::draw bad next=0x%llx cur_node=0x%llx lx=0x%llx\n",
                        (unsigned long long)next_node, (unsigned long long)cur_node,
                        (unsigned long long)x19);
                }
                break;
            }
            cur_obj = next_node - (uint64_t)off;
#else
            uint64_t layout = m_ld64(m, (uint32_t)cur_obj + 0x18u);
            uint64_t cmd    = m_ld64(m, (uint32_t)x20 + 0x50u) + 8ull;
            uint64_t fn     = m_ld64(m, m_ldp32(m, (uint32_t)layout) + 0x60u);
            c->x[0] = layout;
            c->x[1] = m_ld64(m, (uint32_t)x19 + 0x28u);
            c->x[2] = cmd;
            t30_call(c, fn, 0x02cf17a0ull);
            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
#endif
        } while (cur_obj != end_obj);
    }

    {
        uint64_t di_end = m_ld64(m, (uint32_t)x19 + 0x28u);
#ifndef GAME_HOT_HLE_STANDALONE
        if (m_ld64(m, (uint32_t)di_end + 0x1b0u) != (di_end + 0x1a8ull)) {
            c->x[0] = di_end;
            t30_call_hle(c, hle_game_02b61fe0, 0x02b61fe0ull, 0x02cf17bcull);
        }
#else
        c->x[0] = di_end;
        t30_call_hle(c, hle_game_02b61fe0, 0x02b61fe0ull, 0x02cf17bcull);
#endif
    }

    m_st64(m, m_ldp32(m, (uint32_t)x19 + 0x28u) + 0x1a0u, 0ull);
    c->x[30] = saved_lr;
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave Q4 E4 (Hole A): Verify Layout::postCalc (0x0291b2b0) is a provable no-op.
// Checks mPartsList ([layout+0x50] == layout+0x48) is empty AND every entry in
// mDynamicRenderingTextureList ([layout+0x58]) has a provably no-op vt[+0x20]
// (0x029168c0 DynamicRenderingTexture/CaptureTexture ret, or inactive 0x02949e40 VectorGraphicsTexture).
static int t30_postcalc_is_noop(const uint8_t *m, uint32_t layout32) {
    if (m_ld64(m, layout32 + 0x50u) != ((uint64_t)layout32 + 0x48ull)) {
        return 0;
    }
    uint64_t plist = m_ld64(m, layout32 + 0x58u);
    if (plist == 0ull) {
        return 1;
    }
    uint64_t arr = m_ld64(m, (uint32_t)plist + 8u);
    int32_t  cnt = (int32_t)m_ld32(m, (uint32_t)plist + 4u);
    if (arr == 0ull || cnt < 1) {
        return 1;
    }
    if (cnt > 64) {
        return 0;
    }
    uint32_t arr32 = (uint32_t)arr;
    for (int32_t i = 0; i < cnt; i++) {
        uint32_t elem = m_ldp32(m, arr32 + (uint32_t)(i << 3));
        uint64_t efn  = m_ld64(m, m_ldp32(m, elem) + 0x20u);
        if (efn == 0x029168c0ull) {
            continue;
        }
        if (efn == 0x02949e40ull) {
            if ((m_ld8(m, elem + 0x158u) & 3u) != 3u || m_ld64(m, elem + 0x28u) == 0ull) {
                continue;
            }
        }
        return 0;
    }
    return 1;
}

typedef struct {
    uint32_t pane;
    uint8_t  kind;     // 0=stopped-pane, 1=stopped-textbox, 2=stopped-pic/win, 3=stopped-align, 4=vis-container
    uint8_t  subflags; // bit0=zero_alpha, bit1=clear_5c_bit4, bit2=copy_vtb8, bit3=root_dirty
} T30SkipNode;

typedef struct {
    T30SkipNode nodes[96];
    uint32_t    count;
    uint32_t    layout32;
    uint32_t    eui_tb_mgr_gen;
    uint8_t     eui_tb_mgr_state; // 0=uninit, 1=valid, 2=invalid
    uint8_t     di_fl;
    uint8_t     draw_noop;        // 1 iff every visited node provably emits 0 draws
} T30SkipPlan;

static int t30_skip_get_eui_tb_gen(const uint8_t *m, T30SkipPlan *plan) {
    if (plan->eui_tb_mgr_state != 0u) {
        return plan->eui_tb_mgr_state == 1u;
    }
    uint32_t p40 = m_ldp32(m, plan->layout32 + 0x40u);
    if (p40 < GUEST_LO) { plan->eui_tb_mgr_state = 2u; return 0; }
    uint32_t p10 = m_ldp32(m, p40 + 0x10u);
    if (p10 < GUEST_LO) { plan->eui_tb_mgr_state = 2u; return 0; }
    uint32_t mgr = m_ldp32(m, p10 + 0x38u);
    if (mgr < GUEST_LO) { plan->eui_tb_mgr_state = 2u; return 0; }
    plan->eui_tb_mgr_gen   = m_ld32(m, mgr + 0x38u);
    plan->eui_tb_mgr_state = 1u;
    return 1;
}

// Wave Q4 E4 (Hole B): Depth-3 hidden/zero-alpha subtree verifier across
// Pane, eui::Pane, Picture, eui::Picture, Window, eui::Window, nn::ui2d::TextBox,
// eui::TextBox, and Alignment. 100% bit-exact state updates; ZERO UI skip!
static int t30_plan_hidden_node(const uint8_t *m, T30SkipPlan *plan,
                                uint32_t p, uint32_t depth, uint32_t w3) {
    uint8_t  fl     = m_ld8(m, p + 0x58u);
    uint8_t  di_fl  = plan->di_fl;
    uint64_t cvfn   = m_ld64(m, m_ldp32(m, p) + 0x98u);
    int      is_hid = ((fl & 1u) == 0u && (di_fl & 2u) == 0u);
    int      is_za  = (!is_hid && (fl & 1u) != 0u && (fl & 2u) != 0u &&
                       (di_fl & 4u) == 0u && m_ld8(m, p + 0x59u) == 0u);
    uint8_t  dirty_f = (w3 != 0u) ? 8u : 0u;

    if (is_hid || is_za) {
        if (m_ld64(m, m_ldp32(m, p) + 0xa0u) != 0x0292fb20ull) {
            plan->draw_noop = 0u;
        }
        uint8_t za_f = is_za ? 1u : 0u;
        if (cvfn == 0x0292edc0ull || cvfn == 0x02b63320ull) {
            if (plan->count >= 96u) return 0;
            plan->nodes[plan->count].pane     = p;
            plan->nodes[plan->count].kind     = 0u;
            plan->nodes[plan->count].subflags = (uint8_t)(za_f | dirty_f);
            plan->count++;
            return 1;
        }
        if (cvfn == 0x02935620ull ||
            (cvfn == 0x02b64e00ull && m_ld64(m, p + 0x100u) == 0ull)) {
            if ((m_ld8(m, p + 0x62u) & 2u) != 0u) return 0;
            if (m_ld64(m, p + 0xd8u) == 0ull) {
                if (plan->count >= 96u) return 0;
                plan->nodes[plan->count].pane     = p;
                plan->nodes[plan->count].kind     = 0u;
                plan->nodes[plan->count].subflags = (uint8_t)(za_f | dirty_f);
                plan->count++;
                return 1;
            }
            uint64_t vtb8 = m_ld64(m, m_ldp32(m, p) + 0xb8u);
            if (vtb8 == 0x0292fdf0ull ||
                (vtb8 == 0x02935270ull && (m_ld8(m, p + 0x60u) & 2u) == 0u) ||
                vtb8 == 0x0293cde0ull) {
                if (plan->count >= 96u) return 0;
                uint8_t clr5c  = ((fl & 2u) == 0u) ? 2u : 0u;
                uint8_t do_v8  = (vtb8 != 0x0293cde0ull) ? 4u : 0u;
                plan->nodes[plan->count].pane     = p;
                plan->nodes[plan->count].kind     = 2u;
                plan->nodes[plan->count].subflags = (uint8_t)(za_f | clr5c | do_v8 | dirty_f);
                plan->count++;
                return 1;
            }
            return 0;
        }
        if (cvfn == 0x0294b020ull ||
            (cvfn == 0x02b64b30ull && m_ld64(m, p + 0x130u) == 0ull)) {
            if ((m_ld8(m, p + 0x62u) & 2u) != 0u) return 0;
            uint64_t vtb8 = m_ld64(m, m_ldp32(m, p) + 0xb8u);
            if (vtb8 == 0x0292fdf0ull || vtb8 == 0x0293cde0ull) {
                if (plan->count >= 96u) return 0;
                uint8_t clr5c = ((fl & 2u) == 0u) ? 2u : 0u;
                uint8_t do_v8 = (vtb8 != 0x0293cde0ull) ? 4u : 0u;
                plan->nodes[plan->count].pane     = p;
                plan->nodes[plan->count].kind     = 2u;
                plan->nodes[plan->count].subflags = (uint8_t)(za_f | clr5c | do_v8 | dirty_f);
                plan->count++;
                return 1;
            }
            return 0;
        }
        if (cvfn == 0x0293bc60ull || cvfn == 0x02b57f30ull) {
            if ((m_ld8(m, p + 0x62u) & 2u) != 0u) return 0;
            if (cvfn == 0x02b57f30ull) {
                if (m_ld8(m, p + 0x15cu) != 2u ||
                    !t30_skip_get_eui_tb_gen(m, plan) ||
                    m_ld32(m, p + 0x160u) < plan->eui_tb_mgr_gen) {
                    return 0;
                }
            }
            if (plan->count >= 96u) return 0;
            uint8_t clr5c = ((fl & 2u) == 0u ||
                             m_ld16(m, p + 0x112u) == 0u ||
                             m_ld64(m, p + 0xf0u) == 0ull ||
                             m_ld64(m, p + 0x140u) == 0ull) ? 2u : 0u;
            plan->nodes[plan->count].pane     = p;
            plan->nodes[plan->count].kind     = 1u;
            plan->nodes[plan->count].subflags = (uint8_t)(za_f | clr5c | dirty_f);
            plan->count++;
            return 1;
        }
        if (cvfn == 0x029235f0ull) {
            if ((m_ld8(m, p + 0xddu) & 1u) != 0u) return 0;
            uint64_t vtb8 = m_ld64(m, m_ldp32(m, p) + 0xb8u);
            if (vtb8 == 0x0292fdf0ull ||
                (vtb8 == 0x02935270ull && (m_ld8(m, p + 0x60u) & 2u) == 0u) ||
                vtb8 == 0x0293cde0ull) {
                if (plan->count >= 96u) return 0;
                uint8_t do_v8 = (vtb8 != 0x0293cde0ull) ? 4u : 0u;
                plan->nodes[plan->count].pane     = p;
                plan->nodes[plan->count].kind     = 3u;
                plan->nodes[plan->count].subflags = (uint8_t)(za_f | do_v8 | dirty_f);
                plan->count++;
                return 1;
            }
            return 0;
        }
        return 0;
    }

    // Visible clean container: recurse up to depth 3 if no matrix/alpha/capture side-effects
    if (depth >= 3u || w3 != 0u || (fl & 1u) == 0u || (fl & 0x70u) != 0u ||
        ((fl & 2u) != 0u && m_ld8(m, p + 0x59u) != 0xffu) ||
        (m_ld8(m, p + 0x62u) & 2u) != 0u) {
        return 0;
    }
    uint8_t do_v8 = 0u;
    {
        uint32_t pvt  = m_ldp32(m, p);
        uint64_t d_fn = m_ld64(m, pvt + 0xa0u);
        uint64_t s_fn = m_ld64(m, pvt + 0xa8u);
        if (d_fn != 0x0292fb20ull || (s_fn != 0x0292fc90ull && s_fn != 0x02922380ull)) {
            plan->draw_noop = 0u;
        }
    }
    if (cvfn == 0x0292edc0ull || cvfn == 0x02b63320ull) {
        do_v8 = 0u;
    } else if (cvfn == 0x029235f0ull && (m_ld8(m, p + 0xddu) & 1u) == 0u) {
        uint64_t vtb8 = m_ld64(m, m_ldp32(m, p) + 0xb8u);
        if (vtb8 == 0x0292fdf0ull ||
            (vtb8 == 0x02935270ull && (m_ld8(m, p + 0x60u) & 2u) == 0u)) {
            do_v8 = 4u;
        } else if (vtb8 == 0x0293cde0ull) {
            do_v8 = 0u;
        } else {
            return 0;
        }
    } else {
        return 0;
    }

    uint32_t head = p + 0x20u;
    uint32_t cur  = m_ldp32(m, p + 0x28u);
    while (cur != head) {
        uint32_t child = cur - 8u;
        if (!t30_plan_hidden_node(m, plan, child, depth + 1u, 0u)) {
            return 0;
        }
        cur = m_ldp32(m, child + 0x10u);
    }
    if (plan->count >= 96u) return 0;
    plan->nodes[plan->count].pane     = p;
    plan->nodes[plan->count].kind     = 4u;
    plan->nodes[plan->count].subflags = do_v8;
    plan->count++;
    return 1;
}

static __attribute__((noinline)) int t30_try_skip_hidden_layout_tree(
    uint8_t *m, uint32_t layout32, uint32_t root32, uint32_t di32,
    uint32_t w21, int check_postcalc) {
    if (check_postcalc) {
        uint64_t pfn = m_ld64(m, m_ldp32(m, layout32) + 0xb8u);
        if (pfn != 0x0291b2b0ull || !t30_postcalc_is_noop(m, layout32)) {
            return 0;
        }
    }
    T30SkipPlan plan;
    plan.count            = 0u;
    plan.layout32         = layout32;
    plan.eui_tb_mgr_gen   = 0u;
    plan.eui_tb_mgr_state = 0u;
    plan.di_fl            = m_ld8(m, di32 + 0x18eu);
    plan.draw_noop        = 1u;

    if (!t30_plan_hidden_node(m, &plan, root32, 0u, w21 & 1u)) {
        return 0;
    }

    uint32_t last_vtb8_pane = 0u;
    for (uint32_t i = 0u; i < plan.count; i++) {
        uint32_t p  = plan.nodes[i].pane;
        uint8_t  k  = plan.nodes[i].kind;
        uint8_t  sf = plan.nodes[i].subflags;
        if (k == 4u) {
            m_st8(m, p + 0x5au, m_ld8(m, p + 0x59u));
            m_st8(m, p + 0x58u, (uint8_t)(m_ld8(m, p + 0x58u) | 0x80u));
            m_st8(m, p + 0x5cu, (uint8_t)(m_ld8(m, p + 0x5cu) | 0x10u));
        } else {
            uint8_t fl = m_ld8(m, p + 0x58u);
            if ((sf & 1u) != 0u) {
                m_st8(m, p + 0x5au, 0u);
            }
            if ((sf & 8u) != 0u) {
                fl |= 0x10u;
            }
            m_st8(m, p + 0x58u, (uint8_t)(fl & 0x7fu));
            if ((sf & 2u) != 0u) {
                m_st8(m, p + 0x5cu, (uint8_t)(m_ld8(m, p + 0x5cu) & 0xefu));
            }
        }
        if ((sf & 4u) != 0u) {
            last_vtb8_pane = p;
        }
    }
    if (last_vtb8_pane != 0u) {
        memcpy(m + di32 + 0x80u, m + last_vtb8_pane + 0x70u, 48u);
        m_st8(m, di32 + 0x18bu, 0u);
    }
    m_st64(m, di32 + 0xc0u, 0ull);
    s_t30_last_layout_noop[t30_core_idx3()] = plan.draw_noop;
    return 1;
}

// Inline 0x02b661a0: eui::Layout::Calculate (identical to 0x0291c2e0 minus postCalc + zero ctx+0x28)
static void t30_layout_calculate_02b661a0_inline(Cpu *c) {
    uint8_t *m     = c->mem;
    uint64_t x21   = c->x[0];
    uint64_t root0 = m_ld64(m, (uint32_t)x21 + 0x18u);
    if (root0 == 0ull) {
        s_t30_last_layout_noop[t30_core_idx3()] = 1u;
        return;
    }
    uint64_t x19 = c->x[1];
    uint32_t w20 = (uint32_t)c->x[2];

    if (t30_try_skip_hidden_layout_tree(m, (uint32_t)x21, (uint32_t)root0,
                                        (uint32_t)x19, w20, 0)) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x60ull;
    c->sp             = sp;

    {
        uint32_t ctx = (uint32_t)sp;
        uint32_t di  = (uint32_t)x19;
        uint8_t  b   = m_ld8(m, di + 0x18eu);
        m_st8(m,  ctx + 0x28u, 0u);
        m_st64(m, ctx + 0x00u, m_ld64(m, m_ldp32(m, di + 0xb8u) + 0x80u));
        m_st64(m, ctx + 0x08u, x19 + 0x50ull);
        m_st64(m, ctx + 0x10u, m_ld64(m, di + 0xb0u));
        m_st32(m, ctx + 0x18u, 0x3f800000u);
        m_st8(m,  ctx + 0x1cu, b & 1u);
        m_st8(m,  ctx + 0x1du, (b >> 1) & 1u);
        m_st8(m,  ctx + 0x1eu, (b >> 2) & 1u);
        m_st8(m,  ctx + 0x1fu, 0u);
        m_st64(m, ctx + 0x20u, x21);
    }

    m_st64(m, (uint32_t)x19 + 0xc0u, x21);

    {
        uint64_t root = m_ld64(m, (uint32_t)x21 + 0x18u);
        uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)root) + 0x98u);
        c->x[0] = root;
        c->x[1] = x19;
        c->x[2] = sp;
        c->x[3] = (uint64_t)(w20 & 1u);
        if (fn == 0x0292edc0ull) {
            c->x[30] = 0x02b66204ull;
            hle_game_0292edc0(c);
        } else if (fn == 0x02935620ull) {
            c->x[30] = 0x02b66204ull;
            hle_game_02935620(c);
        } else if (fn == 0x0294b020ull) {
            c->x[30] = 0x02b66204ull;
            hle_game_0294b020(c);
        } else if (fn == 0x0293bc60ull) {
            c->x[30] = 0x02b66204ull;
            hle_game_0293bc60(c);
        } else if (fn == 0x02b57f30ull) {
            c->x[30] = 0x02b66204ull;
            hle_game_02b57f30(c);
        } else if (fn == 0x029235f0ull) {
            c->x[30] = 0x02b66204ull;
            hle_game_029235f0(c);
        } else if (fn == 0x02b63320ull) {
            c->x[30] = 0x02b66204ull;
            hle_game_02b63320(c);
        } else if (fn == 0x02b64e00ull) {
            c->x[30] = 0x02b66204ull;
            hle_game_02b64e00(c);
        } else if (fn == 0x02b64b30ull) {
            c->x[30] = 0x02b66204ull;
            hle_game_02b64b30(c);
        } else if (fn == 0x02cd6480ull) {
            c->x[30] = 0x02b66204ull;
            hle_game_02cd6480(c);
        } else if (fn == 0x02b61410ull) {
            c->x[30] = 0x02b66204ull;
            hle_game_02b61410(c);
        } else if (fn == 0x02b62470ull) {
            c->x[30] = 0x02b66204ull;
            hle_game_02b62470(c);
        } else if (fn == 0x02b67fd0ull) {
            c->x[30] = 0x02b66204ull;
            hle_game_02b67fd0(c);
        } else if (fn == 0x02b79630ull) {
            c->x[30] = 0x02b66204ull;
            hle_game_02b79630(c);
        } else if (fn == 0x02920500ull) {
            c->x[30] = 0x02b66204ull;
            hle_game_02920500(c);
        } else if (fn == 0x0249bd80ull) {
            c->x[30] = 0x02b66204ull;
            hle_game_0249bd80(c);
        } else if (fn == 0x024c2740ull) {
            c->x[30] = 0x02b66204ull;
            hle_game_024c2740(c);
        } else {
            t30_call(c, fn, 0x02b66204ull);
        }
    }

    m_st64(m, (uint32_t)x19 + 0xc0u, 0ull);
    {
        uint64_t r_end = m_ld64(m, (uint32_t)x21 + 0x18u);
        if (r_end == 0ull ||
            ((m_ld8(m, (uint32_t)r_end + 0x58u) & 0x81u) != 0x81u &&
             m_ld64(m, m_ldp32(m, (uint32_t)r_end) + 0xa0u) == 0x0292fb20ull)) {
            s_t30_last_layout_noop[t30_core_idx3()] = 1u;
        }
    }
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}
#endif

// ============================================================================
// 46. 0x0291c2e0: nn::ui2d::Layout::Calculate (32 insns, COLD main_p6)
// ============================================================================
void hle_game_0291c2e0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x20 = c->x[0];
    uint64_t root0 = m_ld64(m, (uint32_t)x20 + 0x18u);
    if (root0 == 0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
        s_t30_last_layout_noop[t30_core_idx3()] = 1u;
#endif
        return;
    }

    uint64_t x19 = c->x[1];
    uint32_t w21 = (uint32_t)c->x[2];

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q4 E4: Unified Hole A + Hole B hidden/zero-alpha layout skip (depth 0..3).
    // 100% bit-exact state update on every visited pane; ZERO UI skip!
    if (t30_try_skip_hidden_layout_tree(m, (uint32_t)x20, (uint32_t)root0,
                                        (uint32_t)x19, w21, 1)) {
        return;
    }
#endif

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x60ull;
    c->sp             = sp;

#ifndef GAME_HOT_HLE_STANDALONE
    // Inline 0x029306c0: nn::ui2d::PaneCalcCtx::ctor (20i)
    {
        uint32_t ctx = (uint32_t)sp + 8u;
        uint32_t di  = (uint32_t)x19;
        uint8_t  b   = m_ld8(m, di + 0x18eu);
        m_st64(m, ctx + 0x00u, m_ld64(m, m_ldp32(m, di + 0xb8u) + 0x80u));
        m_st64(m, ctx + 0x08u, x19 + 0x50ull);
        m_st64(m, ctx + 0x10u, m_ld64(m, di + 0xb0u));
        m_st32(m, ctx + 0x18u, 0x3f800000u);
        m_st8(m,  ctx + 0x1cu, b & 1u);
        m_st8(m,  ctx + 0x1du, (b >> 1) & 1u);
        m_st8(m,  ctx + 0x1eu, (b >> 2) & 1u);
        m_st8(m,  ctx + 0x1fu, 0u);
        m_st64(m, ctx + 0x20u, x20);
    }
#else
    c->x[0] = sp + 8ull;
    c->x[1] = x19;
    c->x[2] = x20;
    t30_call(c, 0x029306c0ull, 0x0291c314ull);
#endif

    m_st64(m, (uint32_t)x19 + 0xc0u, x20);

    {
        uint64_t root = m_ld64(m, (uint32_t)x20 + 0x18u);
        uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)root) + 0x98u);
        c->x[0] = root;
        c->x[1] = x19;
        c->x[2] = sp + 8ull;
        c->x[3] = (uint64_t)(w21 & 1u);
#ifndef GAME_HOT_HLE_STANDALONE
        if (fn == 0x0292edc0ull) {
            c->x[30] = 0x0291c334ull;
            hle_game_0292edc0(c);
        } else if (fn == 0x02935620ull) {
            c->x[30] = 0x0291c334ull;
            hle_game_02935620(c);
        } else if (fn == 0x0294b020ull) {
            c->x[30] = 0x0291c334ull;
            hle_game_0294b020(c);
        } else if (fn == 0x0293bc60ull) {
            c->x[30] = 0x0291c334ull;
            hle_game_0293bc60(c);
        } else if (fn == 0x02b57f30ull) {
            c->x[30] = 0x0291c334ull;
            hle_game_02b57f30(c);
        } else if (fn == 0x029235f0ull) {
            c->x[30] = 0x0291c334ull;
            hle_game_029235f0(c);
        } else if (fn == 0x02b63320ull) {
            c->x[30] = 0x0291c334ull;
            hle_game_02b63320(c);
        } else if (fn == 0x02b64e00ull) {
            c->x[30] = 0x0291c334ull;
            hle_game_02b64e00(c);
        } else if (fn == 0x02b64b30ull) {
            c->x[30] = 0x0291c334ull;
            hle_game_02b64b30(c);
        } else if (fn == 0x02cd6480ull) {
            c->x[30] = 0x0291c334ull;
            hle_game_02cd6480(c);
        } else if (fn == 0x02b61410ull) {
            c->x[30] = 0x0291c334ull;
            hle_game_02b61410(c);
        } else if (fn == 0x02b62470ull) {
            c->x[30] = 0x0291c334ull;
            hle_game_02b62470(c);
        } else if (fn == 0x02b67fd0ull) {
            c->x[30] = 0x0291c334ull;
            hle_game_02b67fd0(c);
        } else if (fn == 0x02b79630ull) {
            c->x[30] = 0x0291c334ull;
            hle_game_02b79630(c);
        } else if (fn == 0x02920500ull) {
            c->x[30] = 0x0291c334ull;
            hle_game_02920500(c);
        } else if (fn == 0x0249bd80ull) {
            c->x[30] = 0x0291c334ull;
            hle_game_0249bd80(c);
        } else if (fn == 0x024c2740ull) {
            c->x[30] = 0x0291c334ull;
            hle_game_024c2740(c);
        } else {
            t30_call(c, fn, 0x0291c334ull);
        }
#else
        t30_call(c, fn, 0x0291c334ull);
#endif
    }

    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0xb8u);
        c->x[0] = x20;
        c->x[1] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
        if (fn == 0x0291b2b0ull) {
            c->x[30] = 0x0291c348ull;
            hle_game_0291b2b0(c);
        } else {
            t30_call(c, fn, 0x0291c348ull);
        }
#else
        t30_call(c, fn, 0x0291c348ull);
#endif
    }

    m_st64(m, (uint32_t)x19 + 0xc0u, 0ull);
#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint64_t r_end = m_ld64(m, (uint32_t)x20 + 0x18u);
        if (r_end == 0ull ||
            ((m_ld8(m, (uint32_t)r_end + 0x58u) & 0x81u) != 0x81u &&
             m_ld64(m, m_ldp32(m, (uint32_t)r_end) + 0xa0u) == 0x0292fb20ull)) {
            s_t30_last_layout_noop[t30_core_idx3()] = 1u;
        }
    }
#endif
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 47. 0x0291c360: nn::ui2d::Layout::Draw (24 insns, COLD main_p6)
// ============================================================================
void hle_game_0291c360(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x21 = c->x[0];
    if (m_ld64(m, (uint32_t)x21 + 0x18u) == 0ull) {
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[1];
    uint64_t x20      = c->x[2];

#ifndef GAME_HOT_HLE_STANDALONE
    // Inline 0x02916c10: DrawInfo::beginLayout (6i)
    m_st8(m,  (uint32_t)x19 + 0x18cu, 1u);
    m_st64(m, (uint32_t)x19 + 0x190u, 0ull);
    m_st16(m, (uint32_t)x19 + 0x198u, 0u);
    m_st64(m, (uint32_t)x19 + 0xc0u,  x21);
#else
    c->x[0] = x19;
    c->x[1] = x21;
    t30_call(c, 0x02916c10ull, 0x0291c390ull);
#endif

    {
        uint64_t root = m_ld64(m, (uint32_t)x21 + 0x18u);
        uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)root) + 0xa0u);
        c->x[0] = root;
        c->x[1] = x19;
        c->x[2] = x20;
#ifndef GAME_HOT_HLE_STANDALONE
        if (fn == 0x0292fb20ull) {
            c->x[30] = 0x0291c3a8ull;
            hle_game_0292fb20(c);
        } else {
            t30_call(c, fn, 0x0291c3a8ull);
        }
#else
        t30_call(c, fn, 0x0291c3a8ull);
#endif
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // Inline 0x02916c50: DrawInfo::endLayout (2i)
    m_st64(m, (uint32_t)x19 + 0xc0u, 0ull);
    c->x[30] = saved_lr;
#else
    c->x[0]  = x19;
    c->x[30] = saved_lr;
    t30_tailcall(c, 0x02916c50ull);
#endif
}

// ============================================================================
// 48. 0x0291b2b0: nn::ui2d::Layout::postCalc (50 insns, COLD main_p6)
// ============================================================================
void hle_game_0291b2b0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x19      = c->x[1];

    uint64_t x21 = x20 + 0x48ull;
    uint64_t x22 = m_ld64(m, (uint32_t)x20 + 0x50u);
    while (x22 != x21) {
        uint64_t sub = m_ld64(m, (uint32_t)x22 + 0x10u);
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)sub) + 0xb8u);
        c->x[0] = sub;
        c->x[1] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
        if (fn == 0x0291b2b0ull) {
            c->x[30] = 0x0291b2ecull;
            hle_game_0291b2b0(c);
        } else {
            t30_call(c, fn, 0x0291b2ecull);
        }
#else
        t30_call(c, fn, 0x0291b2ecull);
#endif
        x22 = m_ld64(m, (uint32_t)x22 + 8u);
    }

    uint64_t list = m_ld64(m, (uint32_t)x20 + 0x58u);
    if (list != 0ull) {
        uint64_t arr = m_ld64(m, (uint32_t)list + 8u);
        if (arr != 0ull && (int32_t)m_ld32(m, (uint32_t)list + 4u) >= 1) {
            {
                uint64_t mat = m_ld64(m, (uint32_t)arr);
                uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)mat) + 0x20u);
                c->x[0] = mat;
                c->x[1] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
                if (fn == 0x02929e10ull) {
                    c->x[30] = 0x0291b328ull;
                    hle_game_02929e10(c);
                } else {
                    t30_call(c, fn, 0x0291b328ull);
                }
#else
                t30_call(c, fn, 0x0291b328ull);
#endif
            }

            uint64_t list2 = m_ld64(m, (uint32_t)x20 + 0x58u);
            if ((int32_t)m_ld32(m, (uint32_t)list2 + 4u) >= 2) {
                int64_t i = 1;
                for (;;) {
                    uint64_t arr2 = m_ld64(m, (uint32_t)list2 + 8u);
                    uint64_t mat  = m_ld64(m, (uint32_t)arr2 + (uint32_t)(i << 3));
                    uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)mat) + 0x20u);
                    c->x[0] = mat;
                    c->x[1] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
                    if (fn == 0x02929e10ull) {
                        c->x[30] = 0x0291b354ull;
                        hle_game_02929e10(c);
                    } else {
                        t30_call(c, fn, 0x0291b354ull);
                    }
#else
                    t30_call(c, fn, 0x0291b354ull);
#endif
                    list2 = m_ld64(m, (uint32_t)x20 + 0x58u);
                    int64_t lim = (int64_t)(int32_t)m_ld32(m, (uint32_t)list2 + 4u);
                    i += 1;
                    if (i >= lim) {
                        break;
                    }
                }
            }
        }
    }

    c->x[30] = saved_lr;
}

// ============================================================================
// 49. 0x02930240: nn::ui2d::Pane::IsHiddenForCalc (67 insns, pure leaf)
// ============================================================================
void hle_game_02930240(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint8_t  w9  = m_ld8(m, x0 + 0x58u);
    uint32_t w10 = ((w9 & 1u) != 0u) ? ((m_ld8(m, x0 + 0x5au) != 0u) ? 1u : 0u) : 0u;
    uint32_t w11 = 0u;

    if ((m_ld8(m, x0 + 0x62u) & 2u) != 0u) {
        uint64_t base  = m_ld64(m, x0 + 0xa8u);
        uint64_t x12_b = base + 0xcull;
        uint32_t w11_o = m_ld32(m, (uint32_t)base + 0x10u);
        uint64_t x13   = (uint64_t)w11_o + 4ull;
        uint32_t w14   = m_ld32(m, (uint32_t)(x12_b + x13)) + w11_o;
        int64_t  s14   = (int64_t)(int8_t)m_ld8(m, (uint32_t)(x12_b + (uint64_t)w14) + 0xcu);
        x13           += (uint64_t)(s14 << 2);
        uint32_t w11_2 = m_ld32(m, (uint32_t)(x12_b + x13)) + w11_o;
        uint64_t obj   = m_ld64(m, (uint32_t)(x12_b + (uint64_t)w11_2) + 8u);

        uint64_t p58 = m_ld64(m, (uint32_t)obj + 0x58u);
        if (p58 != 0ull && (m_ld8(m, (uint32_t)p58 + 8u) & 0x20u) != 0u) {
            w11 = (m_ld8(m, (uint32_t)obj + 0x98u) == 0u) ? 1u : 0u;
        }
        uint64_t p8 = m_ld64(m, (uint32_t)obj + 8u);
        if (p8 != 0ull && (m_ld8(m, (uint32_t)p8 + 4u) & 2u) != 0u) {
            if (m_ld8(m, (uint32_t)obj + 0x54u) == 0u) {
                w11 |= 1u;
            }
        }
    }

    if (((w10 | w11) & 1u) != 0u) {
        c->x[0] = 0ull;
        return;
    }

    if ((w9 & 2u) != 0u) {
        m_st8(m, x0 + 0x58u, (uint8_t)(w9 & 0x7fu));
    } else {
        m_st8(m, x0 + 0x5cu, (uint8_t)(m_ld8(m, x0 + 0x5cu) & 0xefu));
    }
    c->x[0] = 1ull;
}

// ============================================================================
// 50. 0x0293b610: nn::ui2d::TextBox::FillDispStringColors (126 insns, COLD main_p6, pure FP leaf)
// ============================================================================
void hle_game_0293b610(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];

    if ((m_ld8(m, x0 + 0x114u) & 0x10u) != 0u) {
        m_st32(m, x1 + 0x70u, m_ld32(m, x1 + 0x70u) | 1u);
    }

    const float inv255 = t30_u32_to_f32(0x3b808081u); // [0x039d5bd8]
    uint32_t    mat    = m_ldp32(m, x0 + 0x140u);
    uint8_t     fl49   = m_ld8(m, mat + 0x49u);

#ifdef __WIIU__
    if ((fl49 & 0x10u) != 0u) {
        uint32_t ext = m_ldp32(m, mat + 8u);
        memcpy(m + x1 + 0x38u, m + ext + 0x10u, 16u);
    } else {
        T30PsVec4 wv;
        wv.f[0] = (float)m_ld8(m, mat + 0xcu);
        wv.f[1] = (float)m_ld8(m, mat + 0xdu);
        wv.f[2] = (float)m_ld8(m, mat + 0xeu);
        wv.f[3] = (float)m_ld8(m, mat + 0xfu);
        double a0, a1;
        __asm__ volatile(
            "psq_l    %[a0], 0(%[p]), 0, 0\n\t"
            "psq_l    %[a1], 8(%[p]), 0, 0\n\t"
            "ps_muls0 %[a0], %[a0], %[s]\n\t"
            "ps_muls0 %[a1], %[a1], %[s]\n\t"
            "psq_st   %[a0], 0(%[p]), 0, 0\n\t"
            "psq_st   %[a1], 8(%[p]), 0, 0\n\t"
            : [a0] "=&f"(a0), [a1] "=&f"(a1), "+m"(wv)
            : [p] "b"(&wv), [s] "f"(inv255)
        );
        t30_ps_stage_out4(m, x1 + 0x38u, &wv);
    }

    if ((fl49 & 8u) != 0u) {
        uint32_t ext = m_ldp32(m, mat + 8u);
        memcpy(m + x1 + 0x28u, m + ext + 0x0u, 12u);
        m_st32(m, x1 + 0x34u, 0u);
    } else {
        T30PsVec4 bv;
        bv.f[0] = (float)m_ld8(m, mat + 0x8u);
        bv.f[1] = (float)m_ld8(m, mat + 0x9u);
        bv.f[2] = (float)m_ld8(m, mat + 0xau);
        bv.f[3] = 0.0f;
        double a0, a1;
        __asm__ volatile(
            "psq_l    %[a0], 0(%[p]), 0, 0\n\t"
            "psq_l    %[a1], 8(%[p]), 0, 0\n\t"
            "ps_muls0 %[a0], %[a0], %[s]\n\t"
            "ps_muls0 %[a1], %[a1], %[s]\n\t"
            "psq_st   %[a0], 0(%[p]), 0, 0\n\t"
            "psq_st   %[a1], 8(%[p]), 0, 0\n\t"
            : [a0] "=&f"(a0), [a1] "=&f"(a1), "+m"(bv)
            : [p] "b"(&bv), [s] "f"(inv255)
        );
        bv.u[3] = 0u;
        t30_ps_stage_out4(m, x1 + 0x28u, &bv);
    }
    m_st8(m, x1 + 0x48u, m_ld8(m, x0 + 0x5au));
#else
    float s0, s1, s2, s3;
    if ((fl49 & 0x10u) != 0u) {
        uint32_t ext = m_ldp32(m, mat + 8u);
        s0 = m_ldf32(m, ext + 0x10u);
        s1 = m_ldf32(m, ext + 0x14u);
        s2 = m_ldf32(m, ext + 0x18u);
        s3 = m_ldf32(m, ext + 0x1cu);
    } else {
        s0 = (float)m_ld8(m, mat + 0xcu) * inv255;
        s1 = (float)m_ld8(m, mat + 0xdu) * inv255;
        s2 = (float)m_ld8(m, mat + 0xeu) * inv255;
        s3 = (float)m_ld8(m, mat + 0xfu) * inv255;
    }

    float s4, s5, s6;
    if ((fl49 & 8u) != 0u) {
        uint32_t ext = m_ldp32(m, mat + 8u);
        s4 = m_ldf32(m, ext + 0x0u);
        s5 = m_ldf32(m, ext + 0x4u);
        s6 = m_ldf32(m, ext + 0x8u);
    } else {
        s4 = (float)m_ld8(m, mat + 0x8u) * inv255;
        s5 = (float)m_ld8(m, mat + 0x9u) * inv255;
        s6 = (float)m_ld8(m, mat + 0xau) * inv255;
    }

    m_stf32(m, x1 + 0x28u, s4);
    m_stf32(m, x1 + 0x2cu, s5);
    m_stf32(m, x1 + 0x30u, s6);
    m_st32(m,  x1 + 0x34u, 0u);
    m_stf32(m, x1 + 0x38u, s0);
    m_stf32(m, x1 + 0x3cu, s1);
    m_stf32(m, x1 + 0x40u, s2);
    m_stf32(m, x1 + 0x44u, s3);
    m_st8(m,   x1 + 0x48u, m_ld8(m, x0 + 0x5au));
#endif

    uint32_t mat2 = m_ldp32(m, x0 + 0x140u);
    uint32_t w8   = m_ld32(m, mat2 + 0x10u);
    if ((w8 & 0x8000u) == 0u) {
        m_st64(m, x1 + 0x54u, 0ull);
        m_st64(m, x1 + 0x4cu, 0ull);
        m_st64(m, x1 + 0x5cu, 0x3f8000003f800000ull);
        m_st64(m, x1 + 0x64u, 0x3f8000003f800000ull);
        m_st8(m,  x1 + 0x6cu, m_ld8(m, x0 + 0x5au));
    } else {
        uint64_t x10 = (((uint64_t)(w8 & 3u) << 4) + (uint64_t)(w8 & 0x30u))
                     | (((uint64_t)w8 >> 6) & 8ull);
        uint64_t x12 = (((uint64_t)w8 >> 4) & 0x1cull)
                     + (((uint64_t)w8 >> 8) & 0xcull)
                     + (((uint64_t)w8 >> 12) & 1ull) * 0xcull;
        uint64_t x11 = ((uint64_t)w8 >> 2) & 3ull;
        uint64_t x8c = ((uint64_t)w8 >> 13) & 3ull;
        uint64_t off = (x8c + x11) * 0x14ull + (x12 + x10);
        uint32_t col = m_ldp32(m, mat2 + 0x18u) + (uint32_t)off;

        m_stf32(m, x1 + 0x4cu, (float)m_ld8(m, col + 0u) * inv255);
        m_stf32(m, x1 + 0x50u, (float)m_ld8(m, col + 1u) * inv255);
        m_stf32(m, x1 + 0x54u, (float)m_ld8(m, col + 2u) * inv255);
        m_st32(m,  x1 + 0x58u, 0u);
        m_stf32(m, x1 + 0x5cu, (float)m_ld8(m, col + 3u) * inv255);
        m_stf32(m, x1 + 0x60u, (float)m_ld8(m, col + 4u) * inv255);
        m_stf32(m, x1 + 0x64u, (float)m_ld8(m, col + 5u) * inv255);
        m_stf32(m, x1 + 0x68u, (float)m_ld8(m, col + 6u) * inv255);
        m_st8(m,   x1 + 0x6cu, m_ld8(m, x0 + 0x5au));
    }

    if ((m_ld8(m, x0 + 0x114u) & 0x80u) != 0u) {
        uint32_t p150 = m_ldp32(m, x0 + 0x150u);
        m_st64(m, x1 + 8u,   m_ld64(m, p150 + 8u));
        m_st32(m, x1 + 0x10u, (uint32_t)m_ld8(m, p150 + 0x11u));
        m_st32(m, x1 + 0x14u, m_ld32(m, p150 + 0x14u));
    }
}

// ============================================================================
// 51. 0x029028d0: nn::font::DispStringBuffer::BuildConstantBuffer (143 insns)
// ============================================================================
void hle_game_029028d0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xc0ull;
    c->sp             = sp;

    uint64_t x19 = c->x[0];
    uint64_t x22 = c->x[1];
    uint64_t x23 = c->x[2];
    uint32_t w21 = (uint32_t)c->x[3];
    uint32_t w20 = (uint32_t)c->x[4];

    if (__builtin_expect((t30_ldarb(m, 0x04a72e78u) & 1u) == 0u, 0)) {
        c->x[0] = 0x04a72e78ull;
        t30_call(c, 0x0320e3e0ull, 0x02902aacull);
        if ((uint32_t)c->x[0] != 0u) {
            uint32_t g = 0x04a72e78u;
            m_st8(m,  g + 0x50u, 0xffu);
            m_st8(m,  g + 0x74u, 0xffu);
            m_st64(m, g + 0x44u, 0x3f8000003f800000ull);
            m_st64(m, g + 0x68u, 0x3f8000003f800000ull);
            m_st64(m, g + 0x18u, 0ull);
            m_st64(m, g + 0x20u, 0ull);
            m_st32(m, g + 0x78u, 0u);
            m_st64(m, g + 0x28u, 0ull);
            m_st32(m, g + 0x40u, 0x3f800000u);
            m_st32(m, g + 0x54u, 0u);
            m_st32(m, g + 0x4cu, 0x3f800000u);
            m_st32(m, g + 0x70u, 0x3f800000u);
            m_st64(m, g + 0x08u, 0ull);
            m_st64(m, g + 0x10u, 0ull);
            m_st64(m, g + 0x30u, 0ull);
            m_st64(m, g + 0x38u, 0ull);
            m_st64(m, g + 0x58u, 0ull);
            m_st64(m, g + 0x60u, 0x3f80000000000000ull);
            c->x[0] = 0x04a72e78ull;
            t30_call(c, 0x0320e3f0ull, 0x02902b00ull);
        }
    }

    uint64_t pool = m_ld64(m, (uint32_t)x19 + 0xb0u);
    if (pool == 0ull || (int32_t)m_ld32(m, (uint32_t)x19 + 0x98u) < 1) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint64_t align  = m_ld64(m, (uint32_t)pool + 0x20u);
    uint64_t mask   = 0ull - align;
    uint64_t x24    = (align + 0x7full) & mask;
    uint8_t  sh_b9  = m_ld8(m, (uint32_t)x19 + 0xb9u);
    uint64_t sz_req = ((x24 << (sh_b9 & 63u)) + align - 1ull) & mask;

    if (x23 == 0ull) {
        x23 = 0x04a72e80ull;
    }

    uint64_t old_off;
    if ((m_ld8(m, (uint32_t)pool) & 1u) != 0u) {
        uint64_t ptr = m_ld64(m, (uint32_t)pool + 0x40u);
        old_off = t30_atomic_fetch_add64(c, ptr, sz_req);
    } else {
        old_off = m_ld64(m, (uint32_t)pool + 0x40u);
        m_st64(m, (uint32_t)pool + 0x40u, old_off + sz_req);
    }
    m_st32(m, (uint32_t)x19, (uint32_t)old_off);
#ifndef GAME_HOT_HLE_STANDALONE
    t30_rec_add_alloc(m, t30_core_idx3(), pool, (uint32_t)x19, old_off, sz_req, 0u);
#endif

    uint64_t pool_base = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0xb0u) + 0x38u);
    if (pool_base != 0ull) {
        uint64_t dst = pool_base + (uint64_t)(uint32_t)old_off;
        if (m_ld8(m, (uint32_t)x19 + 0xb9u) != 0u) {
            memcpy(m + (uint32_t)sp + 8u, m + (uint32_t)x23, 0x70u);
            m_st64(m, (uint32_t)sp + 0x40u, m_ld64(m, (uint32_t)x23 + 0x28u));
            m_st32(m, (uint32_t)sp + 0x48u, m_ld32(m, (uint32_t)x23 + 0x30u));
            m_st8(m,  (uint32_t)sp + 0x50u, 0xffu);
            m_st64(m, (uint32_t)sp + 0x64u, m_ld64(m, (uint32_t)x23 + 0x4cu));
            m_st32(m, (uint32_t)sp + 0x6cu, m_ld32(m, (uint32_t)x23 + 0x54u));

            c->x[0] = x19;
            c->x[1] = dst;
            c->x[2] = x22;
            c->x[3] = sp + 8ull;
            t30_call_hle(c, hle_game_02902b10, 0x02902b10ull, 0x02902a24ull);

            uint64_t pb2 = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0xb0u) + 0x38u);
            dst = pb2 + (x24 + (uint64_t)m_ld32(m, (uint32_t)x19));
        }
        c->x[0] = x19;
        c->x[1] = dst;
        c->x[2] = x22;
        c->x[3] = x23;
        t30_call_hle(c, hle_game_02902b10, 0x02902b10ull, 0x02902a48ull);
    }

    c->x[0] = x19;
    c->x[1] = x23;
    c->x[2] = (uint64_t)(w21 & 1u);
    c->x[3] = (uint64_t)(w20 & 1u);
    t30_call_hle(c, hle_game_02902c90, 0x02902c90ull, 0x02902a5cull);

    uint32_t flags = m_ld32(m, (uint32_t)x23 + 0x70u);
    if (m_ld64(m, (uint32_t)x23) != 0ull) {
        flags |= 2u;
    }
    if (m_ld64(m, (uint32_t)x23 + 8u) != 0ull) {
        flags |= 4u;
    }
    m_st32(m, (uint32_t)x19 + 8u, flags);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 52. 0x02902b10: nn::font::DispStringBuffer::WriteConstBufEntry (95 insns, pure NEON 4x4 matmul leaf)
// ============================================================================
void hle_game_02902b10(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    if ((int32_t)m_ld32(m, x0 + 0x98u) < 1) {
        return;
    }

    uint32_t x1 = (uint32_t)c->x[1];
    uint32_t x2 = (uint32_t)c->x[2];
    uint32_t x3 = (uint32_t)c->x[3];

#ifdef __WIIU__
    T30PsVec4 r[4];
    uint64_t m_a = m_ld64(m, x3 + 0x18u);
    if (m_a != 0ull) {
        uint32_t ma = (uint32_t)m_a;
        T30PsVec4 a[3], s[4];
        t30_ps_stage_in4(m, ma + 0x00u, &a[0]);
        t30_ps_stage_in4(m, ma + 0x10u, &a[1]);
        t30_ps_stage_in4(m, ma + 0x20u, &a[2]);
        t30_ps_stage_in4(m, x2 + 0x00u, &s[0]);
        t30_ps_stage_in4(m, x2 + 0x10u, &s[1]);
        t30_ps_stage_in4(m, x2 + 0x20u, &s[2]);
        t30_ps_stage_in4(m, x2 + 0x30u, &s[3]);
        t30_ps_mul_4x4_m3id(r, s, a);
    } else {
        t30_ps_stage_in4(m, x2 + 0x00u, &r[0]);
        t30_ps_stage_in4(m, x2 + 0x10u, &r[1]);
        t30_ps_stage_in4(m, x2 + 0x20u, &r[2]);
        t30_ps_stage_in4(m, x2 + 0x30u, &r[3]);
    }

    uint64_t m_b = m_ld64(m, x3 + 0x20u);
    if (m_b != 0ull) {
        uint32_t mb = (uint32_t)m_b;
        T30PsVec4 b[3];
        t30_ps_stage_in4(m, mb + 0x00u, &b[0]);
        t30_ps_stage_in4(m, mb + 0x10u, &b[1]);
        t30_ps_stage_in4(m, mb + 0x20u, &b[2]);
        t30_ps_mul_4x4_m3id(r, r, b);
    }

    t30_ps_stage_out4(m, x1 + 0x00u, &r[0]);
    t30_ps_stage_out4(m, x1 + 0x10u, &r[1]);
    t30_ps_stage_out4(m, x1 + 0x20u, &r[2]);
    t30_ps_stage_out4(m, x1 + 0x30u, &r[3]);
#else
    float r0[4], r1[4], r2[4], r3[4];
    uint64_t m_a = m_ld64(m, x3 + 0x18u);
    if (m_a != 0ull) {
        uint32_t ma = (uint32_t)m_a;
        float a0[4], a1[4], a2[4];
        for (uint32_t k = 0u; k < 4u; k++) {
            a0[k] = m_ldf32(m, ma + 0x00u + (k << 2));
            a1[k] = m_ldf32(m, ma + 0x10u + (k << 2));
            a2[k] = m_ldf32(m, ma + 0x20u + (k << 2));
        }
        const float id3[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        float *dst_rows[4] = { r0, r1, r2, r3 };
        for (uint32_t row = 0u; row < 4u; row++) {
            uint32_t src = x2 + (row << 4);
            float m0 = m_ldf32(m, src + 0x0u);
            float m1 = m_ldf32(m, src + 0x4u);
            float m2 = m_ldf32(m, src + 0x8u);
            float m3 = m_ldf32(m, src + 0xcu);
            for (uint32_t k = 0u; k < 4u; k++) {
                float acc = a0[k] * m0;
                acc = fmaf(a1[k], m1, acc);
                acc = fmaf(a2[k], m2, acc);
                acc = fmaf(id3[k], m3, acc);
                dst_rows[row][k] = acc;
            }
        }
    } else {
        for (uint32_t k = 0u; k < 4u; k++) {
            r0[k] = m_ldf32(m, x2 + 0x00u + (k << 2));
            r1[k] = m_ldf32(m, x2 + 0x10u + (k << 2));
            r2[k] = m_ldf32(m, x2 + 0x20u + (k << 2));
            r3[k] = m_ldf32(m, x2 + 0x30u + (k << 2));
        }
    }

    uint64_t m_b = m_ld64(m, x3 + 0x20u);
    if (m_b != 0ull) {
        uint32_t mb = (uint32_t)m_b;
        float b0[4], b1[4], b2[4];
        for (uint32_t k = 0u; k < 4u; k++) {
            b0[k] = m_ldf32(m, mb + 0x00u + (k << 2));
            b1[k] = m_ldf32(m, mb + 0x10u + (k << 2));
            b2[k] = m_ldf32(m, mb + 0x20u + (k << 2));
        }
        const float id3[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        float *rows[4]     = { r0, r1, r2, r3 };
        for (uint32_t row = 0u; row < 4u; row++) {
            float v0 = rows[row][0], v1 = rows[row][1], v2 = rows[row][2], v3 = rows[row][3];
            for (uint32_t k = 0u; k < 4u; k++) {
                float acc = b0[k] * v0;
                acc = fmaf(b1[k], v1, acc);
                acc = fmaf(b2[k], v2, acc);
                acc = fmaf(id3[k], v3, acc);
                rows[row][k] = acc;
            }
        }
    }

    for (uint32_t k = 0u; k < 4u; k++) {
        m_stf32(m, x1 + 0x00u + (k << 2), r0[k]);
        m_stf32(m, x1 + 0x10u + (k << 2), r1[k]);
        m_stf32(m, x1 + 0x20u + (k << 2), r2[k]);
        m_stf32(m, x1 + 0x30u + (k << 2), r3[k]);
    }
#endif

    const float inv255 = t30_u32_to_f32(0x3b808081u); // [0x039d5bd8]
#ifdef __WIIU__
    {
        T30PsVec4 bv, wv, sbv, swv, ov, sov;
        t30_ps_stage_in4(m, x3 + 0x28u, &bv);
        t30_ps_stage_in4(m, x3 + 0x38u, &wv);
        t30_ps_stage_in4(m, x3 + 0x4cu, &sbv);
        t30_ps_stage_in4(m, x3 + 0x5cu, &swv);
        float a1 = (float)m_ld8(m, x3 + 0x48u) * inv255;
        float a2 = (float)m_ld8(m, x3 + 0x6cu) * inv255;
        double d0, d1, e0, e1;
        __asm__ volatile(
            "psq_l  %[d0], 0(%[wp]),  0, 0\n\t"
            "psq_l  %[d1], 8(%[wp]),  0, 0\n\t"
            "psq_l  %[e0], 0(%[bp]),  0, 0\n\t"
            "psq_l  %[e1], 8(%[bp]),  0, 0\n\t"
            "ps_sub %[d0], %[d0], %[e0]\n\t"
            "ps_sub %[d1], %[d1], %[e1]\n\t"
            "psq_st %[d0], 0(%[op]),  0, 0\n\t"
            "psq_st %[d1], 8(%[op]),  0, 0\n\t"
            "psq_l  %[d0], 0(%[swp]), 0, 0\n\t"
            "psq_l  %[d1], 8(%[swp]), 0, 0\n\t"
            "psq_l  %[e0], 0(%[sbp]), 0, 0\n\t"
            "psq_l  %[e1], 8(%[sbp]), 0, 0\n\t"
            "ps_sub %[d0], %[d0], %[e0]\n\t"
            "ps_sub %[d1], %[d1], %[e1]\n\t"
            "psq_st %[d0], 0(%[sop]), 0, 0\n\t"
            "psq_st %[d1], 8(%[sop]), 0, 0\n\t"
            : [d0] "=&f"(d0), [d1] "=&f"(d1), [e0] "=&f"(e0), [e1] "=&f"(e1),
              "=m"(ov), "=m"(sov)
            : [wp] "b"(&wv), [bp] "b"(&bv), [op] "b"(&ov),
              [swp] "b"(&swv), [sbp] "b"(&sbv), [sop] "b"(&sov),
              "m"(wv), "m"(bv), "m"(swv), "m"(sbv)
        );
        ov.f[3]  = wv.f[3] * a1;
        bv.u[3]  = 0u;
        sov.f[3] = swv.f[3] * a2;
        sbv.u[3] = 0u;
        t30_ps_stage_out4(m, x1 + 0x40u, &ov);
        t30_ps_stage_out4(m, x1 + 0x50u, &bv);
        t30_ps_stage_out4(m, x1 + 0x60u, &sov);
        t30_ps_stage_out4(m, x1 + 0x70u, &sbv);
    }
#else
    float b0 = m_ldf32(m, x3 + 0x28u);
    float b1 = m_ldf32(m, x3 + 0x2cu);
    float b2 = m_ldf32(m, x3 + 0x30u);
    float w0 = m_ldf32(m, x3 + 0x38u);
    float w1 = m_ldf32(m, x3 + 0x3cu);
    float w2 = m_ldf32(m, x3 + 0x40u);
    float w3 = m_ldf32(m, x3 + 0x44u);
    float a1 = (float)m_ld8(m, x3 + 0x48u) * inv255;

    float sb0 = m_ldf32(m, x3 + 0x4cu);
    float sb1 = m_ldf32(m, x3 + 0x50u);
    float sb2 = m_ldf32(m, x3 + 0x54u);
    float sw0 = m_ldf32(m, x3 + 0x5cu);
    float sw1 = m_ldf32(m, x3 + 0x60u);
    float sw2 = m_ldf32(m, x3 + 0x64u);
    float sw3 = m_ldf32(m, x3 + 0x68u);
    float a2  = (float)m_ld8(m, x3 + 0x6cu) * inv255;

    m_stf32(m, x1 + 0x40u, w0 - b0);
    m_stf32(m, x1 + 0x44u, w1 - b1);
    m_stf32(m, x1 + 0x48u, w2 - b2);
    m_stf32(m, x1 + 0x4cu, w3 * a1);
    m_stf32(m, x1 + 0x50u, b0);
    m_stf32(m, x1 + 0x54u, b1);
    m_stf32(m, x1 + 0x58u, b2);
    m_st32(m,  x1 + 0x5cu, 0u);

    m_stf32(m, x1 + 0x60u, sw0 - sb0);
    m_stf32(m, x1 + 0x64u, sw1 - sb1);
    m_stf32(m, x1 + 0x68u, sw2 - sb2);
    m_stf32(m, x1 + 0x6cu, sw3 * a2);
    m_stf32(m, x1 + 0x70u, sb0);
    m_stf32(m, x1 + 0x74u, sb1);
    m_stf32(m, x1 + 0x78u, sb2);
    m_st32(m,  x1 + 0x7cu, 0u);
#endif
}

// ============================================================================
// 53. 0x02902c90: nn::font::DispStringBuffer::ReserveAndBinGlyphs (97 insns)
// ============================================================================
void hle_game_02902c90(Cpu *c) {
    uint8_t *m  = c->mem;
    uint64_t x0 = c->x[0];
    uint64_t x1 = c->x[1];
    uint32_t w2 = (uint32_t)c->x[2];
    uint32_t w3 = (uint32_t)c->x[3];

    uint64_t stride  = (m_ld8(m, (uint32_t)x0 + 0xbau) == 0u) ? 0x40ull : 0x60ull;
    int64_t  gcnt_s  = (int64_t)(int32_t)m_ld32(m, (uint32_t)x0 + 0x9cu);
    uint64_t bytes   = stride * (uint64_t)gcnt_s;
    uint64_t sh_ptr  = m_ld64(m, (uint32_t)x1);
    uint64_t pool    = m_ld64(m, (uint32_t)x0 + 0xb0u);
    uint64_t align   = m_ld64(m, (uint32_t)pool + 0x20u);
    uint64_t raw_sz  = (sh_ptr != 0ull) ? (bytes << 1) : bytes;
    uint64_t aligned = (raw_sz + align - 1ull) & (0ull - align);

    uint64_t old_off;
    if ((m_ld8(m, (uint32_t)pool) & 1u) != 0u) {
        uint64_t ptr = m_ld64(m, (uint32_t)pool + 0x40u);
        old_off = t30_atomic_fetch_add64(c, ptr, aligned);
    } else {
        old_off = m_ld64(m, (uint32_t)pool + 0x40u);
        m_st64(m, (uint32_t)pool + 0x40u, old_off + aligned);
    }
    m_st32(m, (uint32_t)x0 + 4u, (uint32_t)old_off);
#ifndef GAME_HOT_HLE_STANDALONE
    t30_rec_add_alloc(m, t30_core_idx3(), pool, (uint32_t)x0 + 4u, old_off, aligned, 0u);
#endif

    uint32_t s0_bits = m_ld32(m, (uint32_t)x1 + 0x14u);
    uint32_t align_m = m_ld32(m, (uint32_t)x1 + 0x10u);
    uint64_t x4_sh   = m_ld64(m, (uint32_t)x1);
    uint64_t x9_anim = m_ld64(m, (uint32_t)x1 + 8u);
    uint32_t gcnt    = m_ld32(m, (uint32_t)x0 + 0x9cu);
    uint32_t sheets  = 0u;

    if (gcnt != 0u) {
        uint64_t glyphs = m_ld64(m, (uint32_t)x0 + 0xa0u);
        uint64_t sidx   = m_ld64(m, (uint32_t)x0 + 0xa8u);
        for (uint64_t i = 0ull; i < (uint64_t)gcnt; i++) {
            uint64_t gptr    = glyphs + i * 0x38ull;
            uint64_t raw_tex = m_ld64(m, (uint32_t)gptr + 0x28u);
            uint64_t tex     = raw_tex & ~1ull;
            uint32_t slot    = 0u;
            int      found   = 0;
            while (slot < sheets) {
                if (m_ld64(m, (uint32_t)x0 + ((slot & 0xffu) << 4) + 0x10u) == tex) {
                    found = 1;
                    break;
                }
                slot += 1u;
            }
            if (found) {
                uint32_t ea = (uint32_t)x0 + ((slot & 0xffu) << 4) + 0x18u;
                m_st32(m, ea, m_ld32(m, ea) + 1u);
            } else {
                uint32_t ea = (uint32_t)x0 + (sheets << 4);
                m_st64(m, ea + 0x10u, tex);
                m_st64(m, ea + 0x18u, 1ull);
                uint32_t fl = (uint32_t)m_ld8(m, (uint32_t)tex + 0x17u);
                if ((raw_tex & 1ull) != 0ull) {
                    fl |= 2u;
                }
                m_st32(m, ea + 0x1cu, fl);
                sheets += 1u;
                if (sheets > 7u) {
                    break;
                }
            }
            m_st8(m, (uint32_t)sidx + (uint32_t)i, (uint8_t)slot);
        }
        old_off = (uint64_t)m_ld32(m, (uint32_t)x0 + 4u);
    }

    m_st32(m, (uint32_t)x0 + 0x90u, sheets);

    v_set_u32_zero_hi(c, 0u, s0_bits);
    c->x[0] = x0;
    c->x[1] = (uint64_t)(uint32_t)old_off;
    c->x[2] = x9_anim;
    c->x[3] = (uint64_t)align_m;
    c->x[4] = x4_sh;
    c->x[5] = (uint64_t)(w2 & 1u);
    c->x[6] = (uint64_t)(w3 & 1u);
    t30_tailcall_hle(c, hle_game_02902e20, 0x02902e20ull);
}

// ============================================================================
// Core Per-Character Vertex Emitters (shared by 0x02902e20, 0x029030b0, 0x02903340)
// ============================================================================
ACNH_ALWAYS_INLINE void t30_emit_shadow_glyph_core(uint8_t *m, uint64_t x0, uint64_t x1,
                                                   uint64_t x2, uint32_t w3, uint64_t x4,
                                                   uint32_t prefix_val, uint64_t x6,
                                                   uint32_t w7, float s0_in,
                                                   uint32_t cur_val, int32_t glyph_idx,
                                                   uint8_t fixed_center) {
    uint64_t glyphs = m_ld64(m, (uint32_t)x0 + 0xa0u);
    uint32_t idx_el = prefix_val * w7 + cur_val;

    uint64_t v_stride = (x2 == 0ull) ? 0x40ull : 0x60ull;
    uint32_t dst      = (uint32_t)(x6 + (v_stride * (uint64_t)idx_el + x1));
    uint32_t g        = (uint32_t)(glyphs + (uint64_t)(int64_t)glyph_idx * 0x38ull);

    float gw  = m_ldf32(m, g + 0x0u);
    float gh  = m_ldf32(m, g + 0x4u);
    float ssx = m_ldf32(m, (uint32_t)x4 + 0x10u);
    float ssy = m_ldf32(m, (uint32_t)x4 + 0x14u);
    float s3  = gw * ssx;
    float s1  = gh * ssy;
    float s2  = ((fixed_center & 1u) != 0u) ? (s3 * -0.5f) : m_ldf32(m, g + 0x8u);

    float sx_off  = m_ldf32(m, (uint32_t)x4 + 0x8u);
    float sy_off  = m_ldf32(m, (uint32_t)x4 + 0xcu);
    float s7_dh   = gh - s1;
    float s_ital  = m_ldf32(m, (uint32_t)x4 + 0x18u);
    uint32_t w11  = m_ld32(m, (uint32_t)x4 + 0x0u);
    uint32_t w12  = m_ld32(m, (uint32_t)x4 + 0x4u);
    float s5      = (ssx * s_ital) + (float)(int32_t)(int16_t)m_ld16(m, g + 0x30u);
    s2            = s2 + sx_off;
    float s4      = s7_dh + (m_ldf32(m, g + 0xcu) - sy_off);
    float s6      = (gh * s5) / m_ldf32(m, (uint32_t)x0 + 0xbcu);

    uint32_t ga   = (uint32_t)m_ld8(m, g + 0x33u);
    uint32_t a15  = t30_div255_u32((w11 >> 24) * ga);
    uint32_t a13  = t30_div255_u32((w12 >> 24) * ga);

    if (x2 == 0ull) {
        uint32_t b32 = ~((uint32_t)m_ld8(m, g + 0x32u));
        w11 = (w11 & 0x00ffffffu) | ((a15 & 0xffu) << 24);
        w12 = (w12 & 0x00ffffffu) | ((a13 & 0xffu) << 24);
        m_stf32(m, dst + 0x00u, s3);
        m_stf32(m, dst + 0x04u, s1);
        m_stf32(m, dst + 0x08u, s2);
        m_stf32(m, dst + 0x0cu, s4);
        m_st64(m,  dst + 0x10u, m_ld64(m, g + 0x18u));
        m_st64(m,  dst + 0x18u, m_ld64(m, g + 0x20u));
        m_st32(m,  dst + 0x20u, w11);
        m_st32(m,  dst + 0x24u, w12);
        m_st32(m,  dst + 0x28u, b32);
        m_stf32(m, dst + 0x2cu, s6);
        m_stf32(m, dst + 0x3cu, s5);
        return;
    }

    float s0_cx = ((s3 + (s2 + s2)) + s5) * 0.5f;
    float s7_cy = s4;
    if ((fixed_center & 1u) == 0u) {
        if (w3 == 0u) {
            s7_cy = ((s1 + (s4 + s4)) * 0.5f) - s0_in;
        } else if (w3 == 1u) {
            s7_cy = (s1 + s4) - s0_in;
        } else {
            s7_cy = 0.0f - s0_in;
        }
    }

    uint32_t anim = (uint32_t)(x2 + (uint64_t)(int64_t)glyph_idx * 0x34ull);
    float a00 = m_ldf32(m, anim + 0x00u);
    float a04 = m_ldf32(m, anim + 0x04u);
    float a08 = m_ldf32(m, anim + 0x08u);
    float a0c = m_ldf32(m, anim + 0x0cu);
    float a10 = m_ldf32(m, anim + 0x10u);
    float a14 = m_ldf32(m, anim + 0x14u);
    float a18 = m_ldf32(m, anim + 0x18u);
    float a1c = m_ldf32(m, anim + 0x1cu);
    uint32_t w17_u = m_ld32(m, anim + 0x20u);
    float    a24   = m_ldf32(m, anim + 0x24u);
    uint32_t w14_u = m_ld32(m, anim + 0x28u);

    float t24  = a0c * a1c;
    float t21  = a0c * a10;
    float t18a = a14 * a18;
    float t25  = (a10 * t18a) + (a1c * a08);
    float t26  = (a10 * a08) - (a1c * t18a);
    float t18c = a18 * a08;
    float t17  = a10 * t18c;
    float t27  = a1c * t18c;
    float t19a = a10 * a14;
    float t22a = a1c * a14;
    float t18  = t19a + t27;

    float o21 = t21 * a00;
    float o19 = t30_fneg_f32(t24 * a00);
    float o16 = ((fixed_center & 1u) != 0u) ? ((a24 - s7_cy) - sy_off) : a24;
    float o17 = t22a - t17;
    float o22 = t25 * a04;
    float o20 = t26 * a04;

    if (m_ld8(m, (uint32_t)x0 + 0xbbu) != 0u) {
        a15 = t30_div255_u32((a15 & 0xffu) * (uint32_t)m_ld8(m, anim + 0x2fu));
        a13 = t30_div255_u32((a13 & 0xffu) * (uint32_t)m_ld8(m, anim + 0x33u));
    }

    uint32_t b32 = ~((uint32_t)m_ld8(m, g + 0x32u));
    w11 = (w11 & 0x00ffffffu) | ((a15 & 0xffu) << 24);
    w12 = (w12 & 0x00ffffffu) | ((a13 & 0xffu) << 24);

    m_stf32(m, dst + 0x00u, s3);
    m_stf32(m, dst + 0x04u, s1);
    m_stf32(m, dst + 0x08u, s2);
    m_stf32(m, dst + 0x0cu, s4);
    m_st64(m,  dst + 0x10u, m_ld64(m, g + 0x18u));
    m_st64(m,  dst + 0x18u, m_ld64(m, g + 0x20u));
    m_st32(m,  dst + 0x20u, w11);
    m_st32(m,  dst + 0x24u, w12);
    m_st32(m,  dst + 0x28u, b32);
    m_stf32(m, dst + 0x2cu, s6);
    m_st32(m,  dst + 0x30u, w17_u);
    m_stf32(m, dst + 0x34u, o16);
    m_st32(m,  dst + 0x38u, w14_u);
    m_stf32(m, dst + 0x3cu, s5);
    m_stf32(m, dst + 0x40u, o21);
    m_stf32(m, dst + 0x44u, o22);
    m_stf32(m, dst + 0x48u, o17);
    m_stf32(m, dst + 0x4cu, s0_cx);
    m_stf32(m, dst + 0x50u, o19);
    m_stf32(m, dst + 0x54u, o20);
    m_stf32(m, dst + 0x58u, t18);
    m_stf32(m, dst + 0x5cu, s7_cy);
}

ACNH_ALWAYS_INLINE void t30_emit_main_glyph_core(uint8_t *m, uint64_t x0, uint64_t x1,
                                                 uint64_t x2, uint32_t w3,
                                                 uint32_t prefix_val, uint64_t x5,
                                                 uint32_t w6, float s0_in,
                                                 uint32_t cur_val, int32_t glyph_idx,
                                                 uint8_t fixed_center) {
    uint64_t glyphs = m_ld64(m, (uint32_t)x0 + 0xa0u);
    uint32_t idx_el = prefix_val * w6 + cur_val;

    uint64_t v_stride = (x2 == 0ull) ? 0x40ull : 0x60ull;
    uint32_t dst      = (uint32_t)(x5 + (v_stride * (uint64_t)idx_el + x1));
    uint32_t g        = (uint32_t)(glyphs + (uint64_t)(int64_t)glyph_idx * 0x38ull);

    float s4_w = m_ldf32(m, g + 0x0u);
    float s3_h = m_ldf32(m, g + 0x4u);
    float s5_x = ((fixed_center & 1u) != 0u) ? (s4_w * -0.5f) : m_ldf32(m, g + 0x8u);
    float s1_sh = (float)(int32_t)(int16_t)m_ld16(m, g + 0x30u);
    float s2_it = (s3_h * s1_sh) / m_ldf32(m, (uint32_t)x0 + 0xbcu);
    float s7_y  = m_ldf32(m, g + 0xcu);

    if (x2 == 0ull) {
        m_stf32(m, dst + 0x00u, s4_w);
        m_stf32(m, dst + 0x04u, s3_h);
        m_stf32(m, dst + 0x08u, s5_x);
        m_stf32(m, dst + 0x0cu, s7_y);
        m_st64(m,  dst + 0x10u, m_ld64(m, g + 0x18u));
        m_st64(m,  dst + 0x18u, m_ld64(m, g + 0x20u));
        m_st32(m,  dst + 0x20u, m_ld32(m, g + 0x10u));
        m_st32(m,  dst + 0x24u, m_ld32(m, g + 0x14u));
        m_st32(m,  dst + 0x28u, (uint32_t)m_ld8(m, g + 0x32u));
        m_stf32(m, dst + 0x2cu, s2_it);
        m_stf32(m, dst + 0x3cu, s1_sh);
        return;
    }

    float s6_cx  = ((s4_w + (s5_x + s5_x)) + s1_sh) * 0.5f;
    float s16_cy = s7_y;
    if ((fixed_center & 1u) == 0u) {
        if (w3 == 0u) {
            s16_cy = ((s3_h + (s7_y + s7_y)) * 0.5f) - s0_in;
        } else if (w3 == 1u) {
            s16_cy = (s3_h + s7_y) - s0_in;
        } else {
            s16_cy = 0.0f - s0_in;
        }
    }

    uint32_t anim = (uint32_t)(x2 + (uint64_t)(int64_t)glyph_idx * 0x34ull);
    float a00 = m_ldf32(m, anim + 0x00u);
    float a04 = m_ldf32(m, anim + 0x04u);
    float a08 = m_ldf32(m, anim + 0x08u);
    float a0c = m_ldf32(m, anim + 0x0cu);
    float a10 = m_ldf32(m, anim + 0x10u);
    float a14 = m_ldf32(m, anim + 0x14u);
    float a18 = m_ldf32(m, anim + 0x18u);
    float a1c = m_ldf32(m, anim + 0x1cu);
    uint32_t w11_u = m_ld32(m, anim + 0x20u);
    float    a24   = m_ldf32(m, anim + 0x24u);
    uint32_t w15_u = m_ld32(m, anim + 0x28u);

    float t24  = a1c * a08;
    float t23  = a14 * a18;
    float t25  = a10 * a08;
    float t18a = a18 * a08;
    float t17  = a0c * a10;
    float t19a = a1c * a14;
    float t22  = a10 * a14;
    float t26  = a10 * t23;
    float t23b = a1c * t23;
    float t21a = a10 * t18a;
    float t0a  = a0c * a1c;
    float t18b = a1c * t18a;

    float t20  = t26 + t24;
    float t23c = t25 - t23b;
    float t19  = t19a - t21a;
    float o0   = t30_fneg_f32(t0a * a00);
    float o_ty = ((fixed_center & 1u) != 0u) ? ((a24 - s16_cy) + 0.0f) : a24;
    float o18  = t22 + t18b;
    float o4   = t17 * a00;
    float o17  = t20 * a04;
    float o3   = t23c * a04;

    uint32_t top_r = t30_div255_u32((uint32_t)m_ld8(m, anim + 0x2cu) * (uint32_t)m_ld8(m, g + 0x10u));
    uint32_t top_g = t30_div255_u32((uint32_t)m_ld8(m, anim + 0x2du) * (uint32_t)m_ld8(m, g + 0x11u));
    uint32_t top_b = t30_div255_u32((uint32_t)m_ld8(m, anim + 0x2eu) * (uint32_t)m_ld8(m, g + 0x12u));
    uint32_t top_a = t30_div255_u32((uint32_t)m_ld8(m, anim + 0x2fu) * (uint32_t)m_ld8(m, g + 0x13u));
    uint32_t bot_r = t30_div255_u32((uint32_t)m_ld8(m, anim + 0x30u) * (uint32_t)m_ld8(m, g + 0x14u));
    uint32_t bot_g = t30_div255_u32((uint32_t)m_ld8(m, anim + 0x31u) * (uint32_t)m_ld8(m, g + 0x15u));
    uint32_t bot_b = t30_div255_u32((uint32_t)m_ld8(m, anim + 0x32u) * (uint32_t)m_ld8(m, g + 0x16u));
    uint32_t bot_a = t30_div255_u32((uint32_t)m_ld8(m, anim + 0x33u) * (uint32_t)m_ld8(m, g + 0x17u));

    uint32_t top_c = (top_r & 0xffu) | ((top_g & 0xffu) << 8)
                   | ((top_b & 0xffu) << 16) | ((top_a & 0xffu) << 24);
    uint32_t bot_c = (bot_r & 0xffu) | ((bot_g & 0xffu) << 8)
                   | ((bot_b & 0xffu) << 16) | ((bot_a & 0xffu) << 24);

    m_stf32(m, dst + 0x00u, s4_w);
    m_stf32(m, dst + 0x04u, s3_h);
    m_stf32(m, dst + 0x08u, s5_x);
    m_stf32(m, dst + 0x0cu, s7_y);
    m_st64(m,  dst + 0x10u, m_ld64(m, g + 0x18u));
    m_st64(m,  dst + 0x18u, m_ld64(m, g + 0x20u));
    m_st32(m,  dst + 0x20u, top_c);
    m_st32(m,  dst + 0x24u, bot_c);
    m_st32(m,  dst + 0x28u, (uint32_t)m_ld8(m, g + 0x32u));
    m_stf32(m, dst + 0x2cu, s2_it);
    m_st32(m,  dst + 0x30u, w11_u);
    m_stf32(m, dst + 0x34u, o_ty);
    m_st32(m,  dst + 0x38u, w15_u);
    m_stf32(m, dst + 0x3cu, s1_sh);
    m_stf32(m, dst + 0x40u, o4);
    m_stf32(m, dst + 0x44u, o17);
    m_stf32(m, dst + 0x48u, t19);
    m_stf32(m, dst + 0x4cu, s6_cx);
    m_stf32(m, dst + 0x50u, o0);
    m_stf32(m, dst + 0x54u, o3);
    m_stf32(m, dst + 0x58u, o18);
    m_stf32(m, dst + 0x5cu, s16_cy);
}

// ============================================================================
// 54. 0x02902e20: nn::font::DispStringBuffer::BuildVertexBuffer (161 insns, hot_0_t2 -Os)
// ============================================================================
void hle_game_02902e20(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x24 = c->x[1];
    uint64_t x23 = c->x[2];
    uint32_t w22 = (uint32_t)c->x[3];
    uint64_t x4  = c->x[4];
    uint32_t w5  = (uint32_t)c->x[5];
    uint32_t w21 = (uint32_t)c->x[6];
    uint32_t s0b = t30_v_get_u32(c, 0u);

    uint64_t x20 = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0xb0u) + 0x38u);
    if (x20 == 0ull) {
        return;
    }

    int32_t sheet_cnt = (int32_t)m_ld32(m, (uint32_t)x19 + 0x90u);
    int32_t gcnt      = (int32_t)m_ld32(m, (uint32_t)x19 + 0x9cu);
    if (gcnt < 1) {
        return;
    }

    uint32_t w27 = (x4 != 0ull) ? 2u : 1u;
    uint8_t  fc  = (uint8_t)(w21 & 1u);

#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t prefix[8] = { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u };
    uint32_t cursor[8] = { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u };
    {
        uint32_t acc = 0u;
        int32_t  lim = (sheet_cnt > 8) ? 8 : sheet_cnt;
        for (int32_t k = 0; k < lim; k++) {
            prefix[k] = acc;
            acc += m_ld32(m, (uint32_t)x19 + ((uint32_t)k << 4) + 0x18u);
        }
    }
    float    s0_f = t30_u32_to_f32(s0b);
    uint64_t sidx = m_ld64(m, (uint32_t)x19 + 0xa8u);
    if (x4 != 0ull) {
        if ((w5 & 1u) != 0u) {
            for (int32_t i = gcnt - 1; i >= 0; i--) {
                uint32_t sh_i = (uint32_t)m_ld8(m, (uint32_t)(sidx + (uint64_t)(int64_t)i)) & 7u;
                uint32_t cur  = cursor[sh_i]++;
                t30_emit_shadow_glyph_core(m, x19, x24, x23, w22, x4, prefix[sh_i], x20, w27, s0_f, cur, i, fc);
            }
        } else {
            for (int32_t i = 0; i < gcnt; i++) {
                uint32_t sh_i = (uint32_t)m_ld8(m, (uint32_t)(sidx + (uint64_t)(int64_t)i)) & 7u;
                uint32_t cur  = cursor[sh_i]++;
                t30_emit_shadow_glyph_core(m, x19, x24, x23, w22, x4, prefix[sh_i], x20, w27, s0_f, cur, i, fc);
            }
        }
    }
    if ((w5 & 1u) != 0u) {
        for (int32_t i = gcnt - 1; i >= 0; i--) {
            uint32_t sh_i = (uint32_t)m_ld8(m, (uint32_t)(sidx + (uint64_t)(int64_t)i)) & 7u;
            uint32_t cur  = cursor[sh_i]++;
            t30_emit_main_glyph_core(m, x19, x24, x23, w22, prefix[sh_i], x20, w27, s0_f, cur, i, fc);
        }
    } else {
        for (int32_t i = 0; i < gcnt; i++) {
            uint32_t sh_i = (uint32_t)m_ld8(m, (uint32_t)(sidx + (uint64_t)(int64_t)i)) & 7u;
            uint32_t cur  = cursor[sh_i]++;
            t30_emit_main_glyph_core(m, x19, x24, x23, w22, prefix[sh_i], x20, w27, s0_f, cur, i, fc);
        }
    }
#else
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xd0ull;
    c->sp             = sp;
    uint32_t sp32     = (uint32_t)sp;

    memset(m + sp32 + 0x20u, 0, 0x40u);
    {
        uint32_t acc = 0u;
        int32_t  lim = (sheet_cnt > 8) ? 8 : sheet_cnt;
        for (int32_t k = 0; k < lim; k++) {
            m_st32(m, sp32 + 0x40u + ((uint32_t)k << 2), acc);
            acc += m_ld32(m, (uint32_t)x19 + ((uint32_t)k << 4) + 0x18u);
        }
    }

    if (x4 != 0ull) {
        if ((w5 & 1u) != 0u) {
            for (int32_t i = gcnt - 1; i >= 0; i--) {
                v_set_u32_zero_hi(c, 0u, s0b);
                c->x[0] = x19;
                c->x[1] = x24;
                c->x[2] = x23;
                c->x[3] = (uint64_t)w22;
                c->x[4] = x4;
                c->x[5] = sp + 0x40ull;
                c->x[6] = x20;
                c->x[7] = (uint64_t)w27;
                m_st64(m, sp32 + 0x00u, sp + 0x20ull);
                m_st32(m, sp32 + 0x08u, (uint32_t)i);
                m_st8(m,  sp32 + 0x10u, fc);
                t30_call(c, 0x029030b0ull, 0x02902f58ull);
            }
        } else {
            for (int32_t i = 0; i < gcnt; i++) {
                v_set_u32_zero_hi(c, 0u, s0b);
                c->x[0] = x19;
                c->x[1] = x24;
                c->x[2] = x23;
                c->x[3] = (uint64_t)w22;
                c->x[4] = x4;
                c->x[5] = sp + 0x40ull;
                c->x[6] = x20;
                c->x[7] = (uint64_t)w27;
                m_st64(m, sp32 + 0x00u, sp + 0x20ull);
                m_st32(m, sp32 + 0x08u, (uint32_t)i);
                m_st8(m,  sp32 + 0x10u, fc);
                t30_call(c, 0x029030b0ull, 0x02902fa8ull);
            }
        }
    }

    if ((w5 & 1u) != 0u) {
        for (int32_t i = gcnt - 1; i >= 0; i--) {
            v_set_u32_zero_hi(c, 0u, s0b);
            c->x[0] = x19;
            c->x[1] = x24;
            c->x[2] = x23;
            c->x[3] = (uint64_t)w22;
            c->x[4] = sp + 0x40ull;
            c->x[5] = x20;
            c->x[6] = (uint64_t)w27;
            c->x[7] = sp + 0x20ull;
            m_st32(m, sp32 + 0x00u, (uint32_t)i);
            m_st8(m,  sp32 + 0x08u, fc);
            t30_call(c, 0x02903340ull, 0x02903014ull);
        }
    } else {
        for (int32_t i = 0; i < gcnt; i++) {
            v_set_u32_zero_hi(c, 0u, s0b);
            c->x[0] = x19;
            c->x[1] = x24;
            c->x[2] = x23;
            c->x[3] = (uint64_t)w22;
            c->x[4] = sp + 0x40ull;
            c->x[5] = x20;
            c->x[6] = (uint64_t)w27;
            c->x[7] = sp + 0x20ull;
            m_st32(m, sp32 + 0x00u, (uint32_t)i);
            m_st8(m,  sp32 + 0x08u, fc);
            t30_call(c, 0x02903340ull, 0x02903074ull);
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
#endif
}

// ============================================================================
// 55. 0x029030b0: nn::font::DispStringBuffer::EmitShadowGlyph (162 insns, pure leaf)
// ============================================================================
void hle_game_029030b0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t sp32     = (uint32_t)c->sp;
    uint64_t cur_va   = m_ld64(m, sp32 + 0x0u);
    int32_t  gidx     = (int32_t)m_ld32(m, sp32 + 0x8u);
    uint8_t  fc       = m_ld8(m, sp32 + 0x10u);
    uint32_t pref_va  = (uint32_t)c->x[5];
    uint64_t sidx     = m_ld64(m, (uint32_t)c->x[0] + 0xa8u);
    uint32_t sh_i     = (uint32_t)m_ld8(m, (uint32_t)(sidx + (uint64_t)(int64_t)gidx));

    uint32_t pref_val = m_ld32(m, pref_va + (sh_i << 2));
    uint32_t cur_val  = m_ld32(m, (uint32_t)cur_va + (sh_i << 2));
    m_st32(m, (uint32_t)cur_va + (sh_i << 2), cur_val + 1u);

    t30_emit_shadow_glyph_core(m, c->x[0], c->x[1], c->x[2], (uint32_t)c->x[3], c->x[4],
                               pref_val, c->x[6], (uint32_t)c->x[7],
                               t30_u32_to_f32(t30_v_get_u32(c, 0u)),
                               cur_val, gidx, fc);
}

// ============================================================================
// 56. 0x02903340: nn::font::DispStringBuffer::EmitMainGlyph (181 insns, pure leaf)
// ============================================================================
void hle_game_02903340(Cpu *c) {
    uint8_t *m        = c->mem;
    uint32_t sp32     = (uint32_t)c->sp;
    int32_t  gidx     = (int32_t)m_ld32(m, sp32 + 0x0u);
    uint8_t  fc       = m_ld8(m, sp32 + 0x8u);
    uint32_t pref_va  = (uint32_t)c->x[4];
    uint32_t cur_va   = (uint32_t)c->x[7];
    uint64_t sidx     = m_ld64(m, (uint32_t)c->x[0] + 0xa8u);
    uint32_t sh_i     = (uint32_t)m_ld8(m, (uint32_t)(sidx + (uint64_t)(int64_t)gidx));

    uint32_t pref_val = m_ld32(m, pref_va + (sh_i << 2));
    uint32_t cur_val  = m_ld32(m, cur_va + (sh_i << 2));
    m_st32(m, cur_va + (sh_i << 2), cur_val + 1u);

    t30_emit_main_glyph_core(m, c->x[0], c->x[1], c->x[2], (uint32_t)c->x[3],
                             pref_val, c->x[5], (uint32_t)c->x[6],
                             t30_u32_to_f32(t30_v_get_u32(c, 0u)),
                             cur_val, gidx, fc);
}

// ============================================================================
// 57. 0x02936b20: nn::ui2d::Picture::DrawSelf (163 insns)
// ============================================================================
void hle_game_02936b20(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x21 = c->x[0];
    uint64_t mat = m_ld64(m, (uint32_t)x21 + 0xd8u);
    if (mat == 0ull) {
        return;
    }

    uint64_t x20 = c->x[1];
    if ((m_ld8(m, m_ldp32(m, (uint32_t)x20 + 0xc8u)) & 2u) != 0u) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x50ull;
    c->sp             = sp;

    uint64_t x19 = c->x[2];

    c->x[0] = mat;
    c->x[1] = x20;
    c->x[2] = x19;
    t30_call_hle(c, hle_game_0292b810, 0x0292b810ull, 0x02936b60ull);

    uint8_t shape = m_ld8(m, (uint32_t)x21 + 0xf0u);
    mat           = m_ld64(m, (uint32_t)x21 + 0xd8u);

    if (shape <= 3u) {
#ifndef GAME_HOT_HLE_STANDALONE
        t30_drawinfo_setup_material_inline(c, x19, x20, mat);
#else
        c->x[0] = x19;
        c->x[1] = x20;
        c->x[2] = mat;
        t30_call(c, 0x029167d0ull, 0x02936b7cull);
#endif
        uint32_t w8 = m_ld32(m, (uint32_t)x21 + 0x60u);
        if ((w8 & (1u << 18)) != 0u) {
            c->x[0] = x21;
            c->x[1] = 0x12ull;
            t30_call_hle(c, hle_game_0292e210, 0x0292e210ull, 0x02936b90ull);
            uint64_t x23 = c->x[0];
            if (x23 != 0ull) {
                c->x[0] = x21;
                c->x[1] = 6ull;
                t30_call_hle(c, hle_game_0292df90, 0x0292df90ull, 0x02936ba4ull);
                uint64_t x22 = c->x[0];

                if ((m_ld8(m, (uint32_t)x21 + 0x62u) & 2u) == 0u &&
                    (m_ld8(m, (uint32_t)x22 + 4u) & 0x10u) != 0u &&
                    m_ldf32(m, (uint32_t)x22 + 0xdcu) > 0.0f) {
                    c->x[0] = x21;
                    c->x[1] = x20;
                    c->x[2] = x19;
                    c->x[3] = x22;
                    c->x[4] = x23;
                    t30_call_hle(c, hle_game_029369e0, 0x029369e0ull, 0x02936bdcull);
                }

                {
                    uint64_t c8    = m_ld64(m, (uint32_t)x20 + 0xc8u);
                    int64_t  idx30 = (int64_t)(int32_t)m_ld32(m, (uint32_t)c8 + 0x30u);
                    uint64_t entry = m_ld64(m, (uint32_t)c8 + 0x10u) + ((uint64_t)idx30 << 4);
                    uint64_t e0    = m_ld64(m, (uint32_t)entry);
                    uint64_t e1    = m_ld64(m, (uint32_t)entry + 8u);
                    m_st64(m, (uint32_t)sp, e0 + (uint64_t)m_ld32(m, (uint32_t)x23 + 8u));
                    m_st64(m, (uint32_t)sp + 8u, e1);
                }

                uint32_t slot = m_ld32(m, (uint32_t)x23 + 4u);
                if ((slot & 0x80000000u) == 0u) {
                    c->x[0] = x19;
                    c->x[1] = (uint64_t)slot;
                    c->x[2] = 4ull;
                    c->x[3] = sp;
                    c->x[4] = 0x120ull;
                    t30_call_hle(c, hle_game_028fb070, 0x028fb070ull, 0x02936c1cull);
                }

                if ((m_ld8(m, (uint32_t)x21 + 0x62u) & 2u) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
                    t30_pane_setup_clip_blend_inline(c, x19, x20);
#else
                    c->x[0] = x21;
                    c->x[1] = x19;
                    c->x[2] = x20;
                    t30_call(c, 0x02930690ull, 0x02936c34ull);
#endif
                }

                if ((m_ld8(m, (uint32_t)x22 + 4u) & 0x9fu) != 0x90u) {
#ifndef GAME_HOT_HLE_STANDALONE
                    t30_drawinfo_draw_quad_inline(c, x19, x20);
#else
                    c->x[0] = x19;
                    c->x[1] = x20;
                    t30_call(c, 0x02916840ull, 0x02936c50ull);
#endif
                }
                c->sp    = saved_sp;
                c->x[30] = saved_lr;
                return;
            }
            w8 = m_ld32(m, (uint32_t)x21 + 0x60u);
        }

        if ((w8 & (1u << 17)) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
            t30_pane_setup_clip_blend_inline(c, x19, x20);
#else
            c->x[0] = x21;
            c->x[1] = x19;
            c->x[2] = x20;
            t30_call(c, 0x02930690ull, 0x02936d8cull);
#endif
        }

        c->sp    = saved_sp;
        c->x[30] = saved_lr;
#ifndef GAME_HOT_HLE_STANDALONE
        t30_drawinfo_draw_quad_inline(c, x19, x20);
#else
        c->x[0] = x19;
        c->x[1] = x20;
        t30_tailcall(c, 0x02916840ull);
#endif
        return;
    }

    // Custom mesh path (shape > 3)
#ifndef GAME_HOT_HLE_STANDALONE
    if (t30_drawinfo_check_shader_inline(m, x20,
                                         m_ld64(m, (uint32_t)mat + 0x20u),
                                         m_ld16(m, (uint32_t)mat + 0x4au)) != 0u) {
        t30_mat_setup_shader_inline(c, m_ld64(m, (uint32_t)x21 + 0xd8u), x19, 0x02936c74ull);
    }
#else
    c->x[0] = x20;
    c->x[1] = m_ld64(m, (uint32_t)mat + 0x20u);
    c->x[2] = (uint64_t)m_ld16(m, (uint32_t)mat + 0x4au);
    t30_call(c, 0x02916d90ull, 0x02936c64ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = m_ld64(m, (uint32_t)x21 + 0xd8u);
        c->x[1] = x19;
        t30_call(c, 0x0292d380ull, 0x02936c74ull);
    }
#endif

    {
        uint64_t c8    = m_ld64(m, (uint32_t)x20 + 0xc8u);
        int64_t  idx30 = (int64_t)(int32_t)m_ld32(m, (uint32_t)c8 + 0x30u);
        uint64_t entry = m_ld64(m, (uint32_t)c8 + 0x10u) + ((uint64_t)idx30 << 4);
        uint64_t e0    = m_ld64(m, (uint32_t)entry);
        uint64_t e1    = m_ld64(m, (uint32_t)entry + 8u);
        uint64_t mesh  = m_ld64(m, (uint32_t)x21 + 0xf8u);
        m_st64(m, (uint32_t)sp, e0 + m_ld64(m, (uint32_t)mesh + 8u));
        m_st64(m, (uint32_t)sp + 8u, e1);

        c->x[0] = m_ld64(m, (uint32_t)mesh + 0x18u);
        t30_call(c, 0x02966fe0ull, 0x02936cacull);
        uint64_t x22 = c->x[0];

        c->x[0] = m_ld64(m, m_ldp32(m, (uint32_t)x21 + 0xf8u) + 0x18u);
        t30_call(c, 0x02967010ull, 0x02936cbcull);
        uint64_t sz = c->x[0];

        c->x[0] = x19;
        c->x[1] = 0ull;
        c->x[2] = sp;
        c->x[3] = x22;
        c->x[4] = sz;
        t30_call_hle(c, hle_game_028fa790, 0x028fa790ull, 0x02936cd4ull);
    }

    m_st8(m, (uint32_t)x20 + 0x18cu, 1u);

    c->x[0] = m_ld64(m, (uint32_t)x21 + 0xd8u);
    c->x[1] = x19;
    c->x[2] = x20;
    t30_call_hle(c, hle_game_0292cd70, 0x0292cd70ull, 0x02936cecull);

    if ((m_ld8(m, (uint32_t)x21 + 0x62u) & 2u) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        t30_pane_setup_clip_blend_inline(c, x19, x20);
#else
        c->x[0] = x21;
        c->x[1] = x19;
        c->x[2] = x20;
        t30_call(c, 0x02930690ull, 0x02936d04ull);
#endif
    }

    {
        uint64_t c8    = m_ld64(m, (uint32_t)x20 + 0xc8u);
        int64_t  idx30 = (int64_t)(int32_t)m_ld32(m, (uint32_t)c8 + 0x30u);
        uint64_t entry = m_ld64(m, (uint32_t)c8 + 0x10u) + ((uint64_t)idx30 << 4);
        uint64_t e0    = m_ld64(m, (uint32_t)entry);
        uint64_t e1    = m_ld64(m, (uint32_t)entry + 8u);
        uint64_t mesh  = m_ld64(m, (uint32_t)x21 + 0xf8u);
        m_st64(m, (uint32_t)sp, e0 + m_ld64(m, (uint32_t)mesh + 0x10u));
        m_st64(m, (uint32_t)sp + 8u, e1);

        c->x[0] = m_ld64(m, (uint32_t)mesh + 0x18u);
        t30_call(c, 0x02967040ull, 0x02936d30ull);
        uint32_t w20_f = (uint32_t)c->x[0];

        c->x[0] = m_ld64(m, m_ldp32(m, (uint32_t)x21 + 0xf8u) + 0x18u);
        t30_call(c, 0x02967060ull, 0x02936d40ull);
        uint32_t w4_cnt = (uint32_t)c->x[0];

        c->x[0] = x19;
        c->x[1] = 3ull;
        c->x[2] = (uint64_t)w20_f;
        c->x[3] = sp;
        c->x[4] = (uint64_t)w4_cnt;
        c->x[5] = 0ull;
        t30_call_hle(c, hle_game_028fa270, 0x028fa270ull, 0x02936d5cull);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 58. 0x0292b810: nn::ui2d::Material::Bind (80 insns, COLD main_p6)
// ============================================================================
void hle_game_0292b810(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x60ull;
    c->sp             = sp;

    uint64_t x21 = c->x[0];
    uint64_t x20 = c->x[1];
    uint64_t x19 = c->x[2];

    uint32_t w8 = m_ld32(m, (uint32_t)x21 + 0x14u);
    uint32_t w9 = w8 & 3u;
    if (w9 != 0u) {
        int32_t s10 = ((int32_t)(int8_t)(m_ld8(m, (uint32_t)x21 + 0x48u) << 4)) >> 4;
        int32_t cnt = ((int32_t)w9 > s10) ? s10 : (int32_t)w9;
        if (cnt >= 1) {
            for (int64_t x24 = 0; x24 < (int64_t)cnt; x24++) {
                uint64_t x26 = m_ld64(m, (uint32_t)x21 + 0x18u);
                uint64_t sh  = m_ld64(m, (uint32_t)x21 + 0x20u);
                uint32_t w22 = m_ld16(m, (uint32_t)x21 + 0x4au);
                uint64_t x27 = m_ld64(m, (uint32_t)sh + 0x30u);

                uint32_t sh_cnt;
#ifndef GAME_HOT_HLE_STANDALONE
                sh_cnt = (m_ld32(m, (uint32_t)sh + 8u) >> 4) & 0xfu;
#else
                c->x[0] = sh;
                t30_call(c, 0x02938300ull, 0x0292b878ull);
                sh_cnt = (uint32_t)c->x[0];
#endif
                int32_t  mul8  = (int32_t)(sh_cnt * w22);
                uint64_t sbase = x27 + (uint64_t)((int64_t)mul8 << 2);
                uint32_t slot  = m_ld32(m, (uint32_t)(sbase + ((uint64_t)x24 << 2)));

                uint64_t tex_ent = x26 + ((uint64_t)x24 << 4);
                uint16_t flags   = m_ld16(m, (uint32_t)tex_ent);
                uint32_t f1 = flags & 3u;
                uint32_t f2 = (flags >> 2) & 3u;
                uint32_t f3 = (flags >> 4) & 7u;
                uint32_t f4 = (flags >> 7) & 1u;

                uint64_t smp_ptr;
#ifndef GAME_HOT_HLE_STANDALONE
                {
                    uint64_t gr  = m_ld64(m, (uint32_t)x20 + 0xb8u);
                    int32_t  idx = (int32_t)(f1 * 12u + (f2 << 2) + f3 + (f4 << 1));
                    smp_ptr      = m_ld64(m, (uint32_t)gr + 0x260u) + (uint64_t)((int64_t)idx << 3);
                }
#else
                c->x[0] = m_ld64(m, (uint32_t)x20 + 0xb8u);
                c->x[1] = (uint64_t)f1;
                c->x[2] = (uint64_t)f2;
                c->x[3] = (uint64_t)f3;
                c->x[4] = (uint64_t)f4;
                t30_call(c, 0x02919030ull, 0x0292b8a4ull);
                smp_ptr = c->x[0];
#endif
                m_st64(m, (uint32_t)sp + 8u, m_ld64(m, (uint32_t)smp_ptr));
                uint64_t tex_obj = m_ld64(m, (uint32_t)tex_ent + 8u);
                c->x[0] = x19;
                c->x[1] = (uint64_t)slot;
                c->x[2] = 4ull;
                c->x[3] = tex_obj + 8ull;
                c->x[4] = sp + 8ull;
                t30_call_hle(c, hle_game_028faff0, 0x028faff0ull, 0x0292b8c8ull);
            }
            w8 = m_ld32(m, (uint32_t)x21 + 0x14u);
        }
    }

    if ((w8 & (1u << 17)) != 0u) {
        c->x[0] = m_ld64(m, (uint32_t)x21 + 0x20u);
        c->x[1] = (uint64_t)m_ld16(m, (uint32_t)x21 + 0x4au);
        t30_call(c, 0x02937df0ull, 0x0292b8ecull);

        c->x[1] = 4ull;
        c->x[2] = 2ull;
        c->x[3] = 0x03961fbcull; // "uTexture3"
        t30_call(c, 0x02900370ull, 0x0292b900ull);

        uint32_t slot = (uint32_t)c->x[0];
        if ((slot & 0x80000000u) == 0u) {
            c->x[0] = x20;
            t30_call_hle(c, hle_game_02916eb0, 0x02916eb0ull, 0x0292b910ull);
            uint64_t x22 = c->x[0];

            c->x[0] = x20;
            t30_call_hle(c, hle_game_02916ec0, 0x02916ec0ull, 0x0292b91cull);
            uint64_t x4_s = c->x[0];

            c->x[0] = x19;
            c->x[1] = (uint64_t)slot;
            c->x[2] = 4ull;
            c->x[3] = x22;
            c->x[4] = x4_s;
            t30_call_hle(c, hle_game_028faff0, 0x028faff0ull, 0x0292b934ull);
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 59. 0x0292cd70: nn::ui2d::Material::SetupGX_full (103 insns, COLD main_p6)
// ============================================================================
void hle_game_0292cd70(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x50ull;
    c->sp             = sp;

    uint64_t x21 = c->x[0];
    uint64_t x20 = c->x[1];
    uint64_t x19 = c->x[2];
    uint32_t w8  = m_ld32(m, (uint32_t)x21 + 0x10u);

    if ((w8 & (1u << 9)) == 0u) {
        c->x[0] = x20;
        c->x[1] = m_ld64(m, (uint32_t)x21 + 0x40u);
        t30_call_hle(c, hle_game_028fa490, 0x028fa490ull, 0x0292cda8ull);
    } else {
        uint64_t x10 = ((uint64_t)(w8 & 3u)) << 4;
        uint64_t x11 = (uint64_t)((w8 >> 2) & 3u);
        uint64_t off = x11 * 0x14ull + (x10 + (uint64_t)(w8 & 0x30u));
        uint64_t x22 = m_ld64(m, (uint32_t)x21 + 0x18u) + off;
        uint64_t x23 = m_ld64(m, 0x043184e8u);

        uint32_t idx = m_ld8(m, (uint32_t)x22);
        c->x[0] = m_ld64(m, (uint32_t)x21 + 0x40u) + 8ull;
        c->x[1] = (uint64_t)m_ld32(m, 0x039ee840u + (idx << 2));
        t30_call(c, m_ld64(m, (uint32_t)x23), 0x0292cdf4ull);

        {
            uint64_t fn2 = m_ld64(m, m_ldp32(m, 0x04318858u));
            v_set_u32_zero_hi(c, 0u, m_ld32(m, (uint32_t)x22 + 4u));
            c->x[0] = m_ld64(m, (uint32_t)x20 + 0xb8u);
            t30_call(c, fn2, 0x0292ce0cull);
        }

        c->x[0] = x20;
        c->x[1] = m_ld64(m, (uint32_t)x21 + 0x40u);
        t30_call_hle(c, hle_game_028fa490, 0x028fa490ull, 0x0292ce18ull);

        c->x[0] = m_ld64(m, (uint32_t)x21 + 0x40u) + 8ull;
        c->x[1] = 8ull;
        t30_call(c, m_ld64(m, (uint32_t)x23), 0x0292ce2cull);
    }

    {
        uint64_t c8    = m_ld64(m, (uint32_t)x19 + 0xc8u);
        int64_t  idx30 = (int64_t)(int32_t)m_ld32(m, (uint32_t)c8 + 0x30u);
        uint64_t entry = m_ld64(m, (uint32_t)c8 + 0x10u) + ((uint64_t)idx30 << 4);
        uint64_t e0    = m_ld64(m, (uint32_t)entry);
        uint64_t e1    = m_ld64(m, (uint32_t)entry + 8u);
        m_st64(m, (uint32_t)sp, e0 + (uint64_t)m_ld32(m, (uint32_t)x21 + 0x30u));
        m_st64(m, (uint32_t)sp + 8u, e1);

        uint64_t p38 = m_ld64(m, (uint32_t)x21 + 0x38u);
        uint64_t sz  = (p38 != 0ull) ? ((uint64_t)m_ld32(m, (uint32_t)p38) + 0x230ull) : 0x230ull;
        uint32_t idx4a = m_ld16(m, (uint32_t)x21 + 0x4au);
        uint64_t arr18 = m_ld64(m, m_ldp32(m, (uint32_t)x21 + 0x20u) + 0x18u);
        c->x[0] = x20;
        c->x[1] = (uint64_t)m_ld32(m, (uint32_t)arr18 + (idx4a << 2));
        c->x[2] = 0ull;
        c->x[3] = sp;
        c->x[4] = sz;
        t30_call_hle(c, hle_game_028fb070, 0x028fb070ull, 0x0292ce8cull);
    }

    {
        uint64_t p38 = m_ld64(m, (uint32_t)x21 + 0x38u);
        if (p38 != 0ull && m_ld32(m, (uint32_t)p38 + 0xcu) != 0u) {
            uint64_t c8    = m_ld64(m, (uint32_t)x19 + 0xc8u);
            int64_t  idx30 = (int64_t)(int32_t)m_ld32(m, (uint32_t)c8 + 0x30u);
            uint64_t entry = m_ld64(m, (uint32_t)c8 + 0x10u) + ((uint64_t)idx30 << 4);
            uint64_t e0    = m_ld64(m, (uint32_t)entry);
            uint64_t e1    = m_ld64(m, (uint32_t)entry + 8u);
            uint32_t sz    = m_ld32(m, (uint32_t)p38 + 8u);
            uint32_t off_c = m_ld32(m, (uint32_t)p38 + 0xcu);
            m_st64(m, (uint32_t)sp, e0 + (uint64_t)off_c);
            m_st64(m, (uint32_t)sp + 8u, e1);

            uint32_t idx4a = m_ld16(m, (uint32_t)x21 + 0x4au);
            uint64_t arr20 = m_ld64(m, m_ldp32(m, (uint32_t)x21 + 0x20u) + 0x20u);
            c->x[0] = x20;
            c->x[1] = (uint64_t)m_ld32(m, (uint32_t)arr20 + (idx4a << 2));
            c->x[2] = 3ull;
            c->x[3] = sp;
            c->x[4] = (uint64_t)sz;
            t30_call_hle(c, hle_game_028fb070, 0x028fb070ull, 0x0292cee4ull);
        }
    }

    c->x[0] = x21;
    c->x[1] = x20;
    c->x[2] = x19;
    t30_call_hle(c, hle_game_0292d010, 0x0292d010ull, 0x0292cef4ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// 60. 0x0292d010: nn::ui2d::Material::SetupBlend (55 insns, COLD main_p6)
// ============================================================================
void hle_game_0292d010(Cpu *c) {
    uint8_t *m  = c->mem;
    uint64_t x0 = c->x[0];
    uint32_t w8 = m_ld32(m, (uint32_t)x0 + 0x10u);

    if ((w8 & 0x30000u) == 0u) {
        t30_tailcall_hle(c, hle_game_0292d0f0, 0x0292d0f0ull);
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x20ull;
    c->sp             = sp;

    uint64_t x1    = c->x[1];
    uint64_t x2    = c->x[2];
    uint64_t c8    = m_ld64(m, (uint32_t)x2 + 0xc8u);
    int64_t  idx30 = (int64_t)(int32_t)m_ld32(m, (uint32_t)c8 + 0x30u);
    uint64_t entry = m_ld64(m, (uint32_t)c8 + 0x10u) + ((uint64_t)idx30 << 4);
    uint64_t e0    = m_ld64(m, (uint32_t)entry);
    uint64_t e1    = m_ld64(m, (uint32_t)entry + 8u);
    m_st64(m, (uint32_t)sp, e0 + (uint64_t)m_ld32(m, (uint32_t)x0 + 0x34u));
    m_st64(m, (uint32_t)sp + 8u, e1);

    uint32_t idx4a = m_ld16(m, (uint32_t)x0 + 0x4au);
    uint64_t arr28 = m_ld64(m, m_ldp32(m, (uint32_t)x0 + 0x20u) + 0x28u);
    c->x[0] = x1;
    c->x[1] = (uint64_t)m_ld32(m, (uint32_t)arr28 + (idx4a << 2));
    c->x[2] = 4ull;
    c->x[3] = sp;
    c->x[4] = ((w8 & 0x10000u) != 0u) ? 0xe0ull : 0x220ull;
    t30_call_hle(c, hle_game_028fb070, 0x028fb070ull, ((w8 & 0x10000u) != 0u) ? 0x0292d084ull : 0x0292d0e0ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Wave F Eng 5 — Part 1: 0x02da50f0 chain (11 PCs) + Part 3: eui::Draw COLD (5 PCs)
// ============================================================================

// 61. 0x02da50f0: eui::Screen::calcAnim (32 insns, Job #1)
void hle_game_02da50f0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t anim_act = (m_ld8(m, (uint32_t)x19 + 0x21du) != 0u) ? 1u : 0u;
#endif

    uint64_t head = x19 + 0x1e0ull;
    uint64_t node = m_ld64(m, (uint32_t)x19 + 0x1e8u);
    if (node != head) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + 0x1f4u);
        uint64_t end_obj = head - (uint64_t)off;
        uint64_t cur_obj = node - (uint64_t)off;
        do {
#ifndef GAME_HOT_HLE_STANDALONE
            if (anim_act == 0u && t30_layout_ex_has_active_anim(m, (uint32_t)cur_obj) != 0u) {
                anim_act = 1u;
            }
#endif
            c->x[0] = cur_obj;
            t30_call_hle(c, hle_game_02cf1590, 0x02cf1590ull, 0x02da5130ull);
#ifndef GAME_HOT_HLE_STANDALONE
            if (anim_act == 0u && t30_layout_ex_has_active_anim(m, (uint32_t)cur_obj) != 0u) {
                anim_act = 1u;
            }
#endif
            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0xb0u);
        c->x[0] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
        if (fn == 0x0266ed00ull) {
            c->x[30] = 0x02da5154ull;
            hle_game_0266ed00(c);
        } else if (fn == 0x02145260ull) {
            c->x[30] = 0x02da5154ull;
            hle_game_02145260(c);
        } else if (fn == 0x02308160ull) {
            c->x[30] = 0x02da5154ull;
            hle_game_02308160(c);
        } else {
            t30_call(c, fn, 0x02da5154ull);
        }
#else
        t30_call(c, fn, 0x02da5154ull);
#endif
    }

    m_st8(m, (uint32_t)x19 + 0x21eu, 1u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (m_ld8(m, (uint32_t)x19 + 0x21du) != 0u) {
        anim_act = 1u;
    }
    t30_anim_record(t30_core_idx3(), (uint32_t)x19, m_ld32(m, (uint32_t)x19 + 0x48u),
                    t30_eui_load_gen(), anim_act);
#endif
    c->x[30] = saved_lr;
}

// 62. 0x02cf1590: eui::LayoutEx::calcAnim (25 insns, COLD)
void hle_game_02cf1590(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t self     = c->x[0];

    uint64_t head = self + 0x60ull;
    uint64_t node = m_ld64(m, (uint32_t)self + 0x68u);
    if (node != head) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)self + 0x74u);
        uint64_t end_obj = head - (uint64_t)off;
        uint64_t cur_obj = node - (uint64_t)off;
        do {
            uint64_t obj = m_ld64(m, (uint32_t)cur_obj + 0x10u);
            uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)obj) + 0x210u);
            c->x[0] = obj;
#ifndef GAME_HOT_HLE_STANDALONE
            if (fn == 0x02b6b600ull) {
                c->x[30] = 0x02cf15d0ull;
                hle_game_02b6b600(c);
            } else {
                t30_call(c, fn, 0x02cf15d0ull);
            }
#else
            t30_call(c, fn, 0x02cf15d0ull);
#endif
            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    c->x[30] = saved_lr;
}

// 63. 0x02b6b600: eui::LayoutEx::Animate (92 insns, COLD)
void hle_game_02b6b600(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t self     = c->x[0];

    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)self) + 0x128u);
        c->x[0] = self;
#ifndef GAME_HOT_HLE_STANDALONE
        if (fn == 0x02cf1860ull) {
            c->x[30] = 0x02b6b628ull;
            hle_game_02cf1860(c);
        } else {
            t30_call(c, fn, 0x02b6b628ull);
        }
#else
        t30_call(c, fn, 0x02b6b628ull);
#endif
    }

    uint64_t x20 = self + 0x70ull;
    uint64_t x22 = m_ld64(m, (uint32_t)self + 0x78u);
    if (x20 == x22) {
        c->x[30] = saved_lr;
        return;
    }

    V128 v8 = c->v[0];
    uint64_t x21 = x22;
    for (;;) {
        uint64_t x19 = x22 - 0x40ull;
        uint64_t x23 = x21;
        x21 = m_ld64(m, (uint32_t)x19 + 0x48u);

        {
            uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x28u);
            c->x[0] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
            if (fn == 0x02910ad0ull) {
                c->x[30] = 0x02b6b65cull;
                hle_game_02910ad0(c);
            } else {
                t30_call(c, fn, 0x02b6b65cull);
            }
#else
            t30_call(c, fn, 0x02b6b65cull);
#endif
        }

        float spd = m_ldf32(m, (uint32_t)x19 + 0x50u);
        if (!(spd == 0.0f) && m_ld8(m, (uint32_t)x19 + 0x24u) != 0u) {
            uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x18u);
            c->v[0] = v8;
            c->x[0] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
            if (fn == 0x02b69d50ull) {
                c->x[30] = 0x02b6b684ull;
                hle_game_02b69d50(c);
            } else {
                t30_call(c, fn, 0x02b6b684ull);
            }
#else
            t30_call(c, fn, 0x02b6b684ull);
#endif
        } else {
            uint8_t b57 = m_ld8(m, (uint32_t)x19 + 0x57u);
            if ((b57 & 2u) != 0u) {
                if (x20 != x22) {
                    uint64_t p      = m_ld64(m, (uint32_t)x22);
                    uint64_t n      = m_ld64(m, (uint32_t)x22 + 8u);
                    uint64_t n_prev = m_ld64(m, (uint32_t)n);
                    m_st64(m, (uint32_t)p + 8u, n);
                    uint64_t p2 = m_ld64(m, (uint32_t)x23);
                    m_st64(m, (uint32_t)n, p2);
                    m_st64(m, (uint32_t)n_prev + 8u, x22);
                    b57 = m_ld8(m, (uint32_t)x22 + 0x17u);
                    m_st64(m, (uint32_t)x22, n_prev);
                }
                m_st8(m, (uint32_t)x19 + 0x57u, (uint8_t)(b57 & 0xf0u));
            } else {
#ifndef GAME_HOT_HLE_STANDALONE
                // Inline 0x0290fc30(x19, 0): [x19+0x24] = 0 (3i)
                m_st8(m, (uint32_t)x19 + 0x24u, 0u);
#else
                c->x[0] = x19;
                c->x[1] = 0ull;
                t30_call(c, 0x0290fc30ull, 0x02b6b6a8ull);
#endif
                uint64_t owner = m_ld64(m, (uint32_t)x22 + 0x18u);
                m_st32(m, (uint32_t)x22 + 0x10u, 0u);
                uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)owner) + 0xc0u);
                c->x[0] = owner;
                c->x[1] = x19;
                t30_call(c, fn, 0x02b6b6c0ull);

                uint8_t w9 = m_ld8(m, (uint32_t)x22 + 0x17u);
                uint8_t w8 = (uint8_t)(w9 & 0xf0u);
                m_st8(m, (uint32_t)x22 + 0x17u, w8);
                if ((w9 & 1u) != 0u) {
                    m_st8(m, (uint32_t)x19 + 0x57u, (uint8_t)(w8 | 2u));
                } else if (x20 != x22) {
                    uint64_t p      = m_ld64(m, (uint32_t)x22);
                    uint64_t n      = m_ld64(m, (uint32_t)x22 + 8u);
                    uint64_t n_prev = m_ld64(m, (uint32_t)n);
                    m_st64(m, (uint32_t)p + 8u, n);
                    uint64_t p2 = m_ld64(m, (uint32_t)x23);
                    m_st64(m, (uint32_t)n, p2);
                    m_st64(m, (uint32_t)n_prev + 8u, x22);
                    m_st64(m, (uint32_t)x22, n_prev);
                }
            }
        }

        if (x20 == x21) {
            break;
        }
        x22 = x21;
    }

    c->x[30] = saved_lr;
}

// 64. 0x02cf1860: eui::LayoutEx::getAnimStep (5 insns, COLD pure FP leaf)
void hle_game_02cf1860(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t self    = (uint32_t)c->x[0];
    uint32_t p20     = m_ldp32(m, self + 0x20u);
    float    s0      = m_ldf32(m, p20 + 0x408u);
    float    s1      = m_ldf32(m, self + 0x100u);
    v_set_u32_zero_hi(c, 0u, t30_f32_to_u32(s0 * s1));
}

// 65. 0x02910ad0: nn::ui2d::AnimTransformBasic::Animate (47 insns, COLD)
void hle_game_02910ad0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t x19     = c->x[0];
    if (m_ld8(m, (uint32_t)x19 + 0x24u) == 0u) {
        return;
    }
    uint32_t cnt = m_ld16(m, (uint32_t)x19 + 0x38u);
    if (cnt == 0u) {
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t x21      = (uint64_t)cnt << 4;
    static const uint32_t k_voff[5] = { 0x98u, 0xa0u, 0xa8u, 0x98u, 0xb0u };

    for (uint64_t x20 = 0ull; x20 != x21; x20 += 0x10ull) {
        uint64_t arr  = m_ld64(m, (uint32_t)x19 + 0x30u);
        uint64_t x2   = m_ld64(m, (uint32_t)(arr + x20) + 8u);
        uint8_t  kind = m_ld8(m, (uint32_t)x2 + 0x1du);
        if (kind <= 4u) {
            c->x[1] = m_ld64(m, (uint32_t)(arr + x20));
            c->x[2] = x2;
            uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + k_voff[kind]);
            c->x[0] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
            if (fn == 0x02910cb0ull) {
                c->x[30] = 0x02910b70ull;
                hle_game_02910cb0(c);
            } else if (fn == 0x02911eb0ull) {
                c->x[30] = 0x02910b70ull;
                hle_game_02911eb0(c);
            } else {
                t30_call(c, fn, 0x02910b70ull);
            }
#else
            t30_call(c, fn, 0x02910b70ull);
#endif
        }
    }

    c->x[30] = saved_lr;
}

// Helper for 0x02b69d50: call or inline 0x0290fc10 (3i: [ [x0+0x18] + 8 ] u16)
ACNH_ALWAYS_INLINE uint16_t t30_anim_get_max_frame(Cpu *c, uint64_t anim, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    const uint8_t *m = c->mem;
    return m_ld16(m, m_ldp32(m, (uint32_t)anim + 0x18u) + 8u);
#else
    c->x[0] = anim;
    t30_call(c, 0x0290fc10ull, ret_lr);
    return (uint16_t)(c->x[0] & 0xffffull);
#endif
}

// 66. 0x02b69d50: eui::Animator::updateFrame (184 insns, HOT0)
void hle_game_02b69d50(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x20 = x19 + 0x50ull;

    float   s1 = m_ldf32(m, (uint32_t)x20);
    uint8_t w9 = m_ld8(m, (uint32_t)x20 + 7u);
    uint8_t w8 = (uint8_t)(w9 & 0xf0u);
    m_st8(m, (uint32_t)x20 + 7u, w8);
    if (s1 == 0.0f) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x40ull;
    c->sp             = sp;
    uint32_t fslot    = (uint32_t)sp + 0x1cu; // x29 - 0x14

    float    s0  = t30_u32_to_f32(t30_v_get_u32(c, 0u));
    float    s2  = m_ldf32(m, (uint32_t)x19 + 0x20u);
    float    s8  = (s1 * s0) + s2;
    uint32_t w21 = t30_f32_to_u32(s8);
    m_st32(m, fslot, w21);

    if (s1 > 0.0f) {
        float fmax = (float)t30_anim_get_max_frame(c, x19, 0x02b69da8ull);
        if (s8 >= fmax) {
            uint8_t mode = m_ld8(m, (uint32_t)x19 + 0x56u);
            if (mode == 0u) {
                float f2 = (float)t30_anim_get_max_frame(c, x19, 0x02b69dd8ull);
                w21 = t30_f32_to_u32(f2);
                m_st32(m, fslot, w21);
                m_st32(m, (uint32_t)x19 + 0x50u, 0u);
                uint8_t cur57 = m_ld8(m, (uint32_t)x19 + 0x57u);
                m_st8(m, (uint32_t)x19 + 0x57u, (uint8_t)(cur57 | 1u));
                if ((cur57 & 0x40u) != 0u) {
                    uint64_t p60   = m_ld64(m, (uint32_t)x19 + 0x60u);
                    uint32_t off14 = m_ld32(m, (uint32_t)p60 + 0x14u);
                    if (off14 != 0u) {
                        c->x[0] = p60 + (uint64_t)off14;
                        c->x[1] = 0x0394469eull; // "CommandPlayEnd"
                        t30_call(c, 0x02b5cd70ull, 0x02b69e18ull);
                        uint64_t res = c->x[0];
                        if (res != 0ull && m_ld8(m, (uint32_t)res + 0xau) == 0u) {
                            uint64_t dst  = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0x58u) + 0x88u);
                            uint32_t off4 = m_ld32(m, (uint32_t)res + 4u);
                            uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)dst) + 0x90u);
                            c->x[0] = dst;
                            c->x[1] = x19;
                            c->x[2] = 0ull;
                            c->x[3] = res + (uint64_t)off4;
                            c->x[4] = (uint64_t)m_ld16(m, (uint32_t)res + 8u);
                            t30_call(c, fn, 0x02b69e50ull);
                        }
                    }
                }
            } else if (mode == 1u) {
                float fm    = (float)t30_anim_get_max_frame(c, x19, 0x02b69f20ull);
                float f_sub = s8 - fm;
                m_stf32(m, fslot, f_sub);
                uint8_t cur57 = (uint8_t)(m_ld8(m, (uint32_t)x19 + 0x57u) | 4u);
                m_st8(m, (uint32_t)x19 + 0x57u, cur57);
                if ((cur57 & 0x80u) != 0u) {
                    uint64_t p88 = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0x58u) + 0x88u);
                    uint64_t p20 = m_ld64(m, (uint32_t)p88 + 0x20u);
                    uint64_t cb  = m_ld64(m, (uint32_t)p20 + 0x400u);
                    if (cb != 0ull) {
                        c->x[0] = cb;
                        c->x[1] = (uint64_t)fslot;
                        c->x[2] = x20;
                        c->x[3] = x19;
                        t30_call(c, 0x02b78d00ull, 0x02b69f68ull);
                    }
                }
                uint64_t dst = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0x58u) + 0x88u);
                uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)dst) + 0x60u);
                c->x[0] = dst;
                c->x[1] = 7ull;
                c->x[2] = x19;
                t30_call(c, fn, 0x02b69f84ull);
                w21 = m_ld32(m, fslot);
            } else if (mode == 2u) {
                float s9 = (float)t30_anim_get_max_frame(c, x19, 0x02b69ec4ull);
                float fm = (float)t30_anim_get_max_frame(c, x19, 0x02b69ed4ull);
                s8 = (fm - s8) + s9;
                m_stf32(m, fslot, s8);
                float   spd = t30_fneg_f32(m_ldf32(m, (uint32_t)x19 + 0x50u));
                uint8_t c57 = (uint8_t)(m_ld8(m, (uint32_t)x19 + 0x57u) | 4u);
                m_st8(m, (uint32_t)x19 + 0x57u, c57);
                m_stf32(m, (uint32_t)x19 + 0x50u, spd);
                uint64_t dst = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0x58u) + 0x88u);
                uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)dst) + 0x60u);
                c->x[0] = dst;
                c->x[1] = 7ull;
                c->x[2] = x19;
                t30_call(c, fn, 0x02b69fe0ull);
                w21 = t30_f32_to_u32(s8);
            }
        }
    } else {
        if (s8 <= 0.0f) {
            uint8_t mode = m_ld8(m, (uint32_t)x19 + 0x56u);
            if (mode == 0u) {
                w21 = 0u;
                m_st32(m, fslot, 0u);
                m_st32(m, (uint32_t)x19 + 0x50u, 0u);
                m_st8(m, (uint32_t)x19 + 0x57u, (uint8_t)(w8 | 1u));
                if ((w9 & 0x40u) != 0u) {
                    uint64_t p60   = m_ld64(m, (uint32_t)x19 + 0x60u);
                    uint32_t off14 = m_ld32(m, (uint32_t)p60 + 0x14u);
                    if (off14 != 0u) {
                        c->x[0] = p60 + (uint64_t)off14;
                        c->x[1] = 0x0394469eull;
                        t30_call(c, 0x02b5cd70ull, 0x02b69ea8ull);
                        uint64_t res = c->x[0];
                        if (res != 0ull && m_ld8(m, (uint32_t)res + 0xau) == 0u) {
                            uint64_t dst  = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0x58u) + 0x88u);
                            uint32_t off4 = m_ld32(m, (uint32_t)res + 4u);
                            uint64_t fn   = m_ld64(m, m_ldp32(m, (uint32_t)dst) + 0x90u);
                            c->x[0] = dst;
                            c->x[1] = x19;
                            c->x[2] = 0ull;
                            c->x[3] = res + (uint64_t)off4;
                            c->x[4] = (uint64_t)m_ld16(m, (uint32_t)res + 8u);
                            t30_call(c, fn, 0x02b6a028ull);
                        }
                    }
                }
            } else if (mode == 1u) {
                float fm = (float)t30_anim_get_max_frame(c, x19, 0x02b69fa8ull);
                s8 = s8 + fm;
                m_stf32(m, fslot, s8);
                uint8_t cur57 = (uint8_t)(m_ld8(m, (uint32_t)x19 + 0x57u) | 8u);
                m_st8(m, (uint32_t)x19 + 0x57u, cur57);
                uint64_t dst = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0x58u) + 0x88u);
                uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)dst) + 0x60u);
                c->x[0] = dst;
                c->x[1] = 6ull;
                c->x[2] = x19;
                t30_call(c, fn, 0x02b69fe0ull);
                w21 = t30_f32_to_u32(s8);
            } else if (mode == 2u) {
                s8 = t30_fneg_f32(s8);
                float neg_s1 = t30_fneg_f32(s1);
                m_stf32(m, fslot, s8);
                m_stf32(m, (uint32_t)x19 + 0x50u, neg_s1);
                m_st8(m, (uint32_t)x19 + 0x57u, (uint8_t)(w8 | 8u));
                uint64_t dst = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0x58u) + 0x88u);
                uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)dst) + 0x60u);
                c->x[0] = dst;
                c->x[1] = 6ull;
                c->x[2] = x19;
                t30_call(c, fn, 0x02b69fe0ull);
                w21 = t30_f32_to_u32(s8);
            }
        }
    }

    m_st32(m, (uint32_t)x19 + 0x20u, w21);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 67. 0x0266ed00: vt[+0x118] tail-jump thunk (3 insns, COLD)
void hle_game_0266ed00(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t fn      = m_ld64(m, m_ldp32(m, (uint32_t)c->x[0]) + 0x118u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (fn == 0x02145260ull) {
        hle_game_02145260(c);
        return;
    }
    if (fn == 0x02308160ull) {
        hle_game_02308160(c);
        return;
    }
#endif
    t30_tailcall(c, fn);
}

// 68. 0x02145260: Screen RTTI check + tailcall 0x02308160 (40 insns, COLD)
void hle_game_02145260(Cpu *c) {
    uint8_t *m  = c->mem;
    uint64_t x0 = c->x[0];
    if (m_ld8(m, (uint32_t)x0 + 0x569u) == 0u) {
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t x19      = m_ld64(m, m_ldp32(m, (uint32_t)x0 + 0x3f8u));
    uint64_t guard    = m_ld64(m, 0x04303708u);
    if ((t30_ldarb(m, (uint32_t)guard) & 1u) == 0u) {
        c->x[0] = guard;
        t30_call(c, 0x0320e3e0ull, 0x021452c8ull);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t v   = m_ld64(m, 0x04303628u) + 0x10ull;
            uint64_t dst = m_ld64(m, 0x04303710u);
            m_st64(m, (uint32_t)dst, v);
            c->x[0] = m_ld64(m, 0x04303708u);
            t30_call(c, 0x0320e3f0ull, 0x021452f0ull);
        }
    }

    if (x19 == 0ull) {
        c->x[30] = saved_lr;
        return;
    }

    uint64_t vfn0 = m_ld64(m, m_ldp32(m, (uint32_t)x19));
    c->x[0] = x19;
    c->x[1] = m_ld64(m, 0x04303710u);
    t30_call(c, vfn0, 0x021452a8ull);
    c->x[30] = saved_lr;
    if ((c->x[0] & 1ull) != 0ull) {
        c->x[0] = x19;
        t30_tailcall_hle(c, hle_game_02308160, 0x02308160ull);
    }
}

// 69. 0x02308160: Screen sound/state update (41 insns, COLD)
void hle_game_02308160(Cpu *c) {
    uint8_t *m  = c->mem;
    uint64_t x0 = c->x[0];
    uint64_t p  = m_ld64(m, (uint32_t)x0 + 0x240u);
    if (p == 0ull || m_ld64(m, (uint32_t)p + 8u) == 0ull) {
        return;
    }

    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x30ull;
    c->sp             = sp;
    uint64_t x19      = x0;

    c->x[0] = x19;
    t30_call(c, 0x02db07b0ull, 0x02308188ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = x19;
    t30_call(c, 0x02db07d0ull, 0x02308194ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint64_t o240 = m_ld64(m, (uint32_t)x19 + 0x240u);
    m_st64(m, (uint32_t)sp, m_ld64(m, 0x042f51d8u) + 0x10ull);
    m_st32(m, (uint32_t)sp + 8u, 0x29u);

    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)o240) + 0x20u);
        c->x[0] = o240;
        c->x[1] = sp;
        t30_call(c, fn, 0x023081c8ull);
    }

    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)o240 + 0x18u) + 0x2b0u);
        c->x[0] = sp;
        c->x[1] = m_ld64(m, (uint32_t)o240 + 8u);
        t30_call(c, fn, 0x023081dcull);
    }

    t30_call(c, 0x02565eb0ull, 0x023081e0ull);
    uint32_t w9 = m_ld32(m, (uint32_t)sp);
    uint32_t w8 = m_ld32(m, (uint32_t)sp + 4u);
    m_st32(m, (uint32_t)sp + 0x18u, w9);
    m_st32(m, (uint32_t)sp + 0x1cu, w8);
    c->x[1] = 1ull;
    c->x[2] = sp + 0x18ull;
    t30_call(c, 0x02566b30ull, 0x023081f4ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 70. 0x02da51f0: eui::Screen::calcParts (23 insns, Job #3)
void hle_game_02da51f0(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t self     = c->x[0];

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave M EUI-2: Hidden-screen skip (ZERO UI stall — calcSelf 0x02da4000 & calcAnim
    // 0x02da50f0 ALWAYS run; exact ScreenMgr::draw:1055 hidden state == 3 && force_calc == 0).
    uint32_t scr_state = m_ld32(m, (uint32_t)self + 0x48u);
    uint8_t  scr_force = m_ld8(m, (uint32_t)self + 0x21du);
    if (scr_state == 3u && scr_force == 0u) {
        return;
    }
    // Wave Q8 Rank 4.1: Across ALL scenes (incl. ev=1), skip calcParts on odd frames when
    // stable idle with no controller input edge (calcSelf/calcAnim stay 30 Hz, input stays 30 Hz).
    {
        uint32_t eui_gen = t30_eui_load_gen();
        if ((eui_gen & 1u) != 0u &&
            scr_force == 0u &&
            s_t30_input_cooldown == 0u &&
            !acnh_render_trace_active() &&
            !acnh_perf_is_cam_cut_cooldown() &&
            t30_anim_is_stable_idle((uint32_t)self, scr_state, eui_gen)) {
            return;
        }
    }
#endif

    uint64_t head = self + 0x1c8ull;
    uint64_t node = m_ld64(m, (uint32_t)self + 0x1d0u);
    if (node != head) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)self + 0x1dcu);
        uint64_t end_obj = head - (uint64_t)off;
        uint64_t cur_obj = node - (uint64_t)off;
        do {
            c->x[0] = cur_obj;
            t30_call_hle(c, hle_game_02cb0850, 0x02cb0850ull, 0x02da5228ull);
            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    c->x[30] = saved_lr;
}

// 71. 0x02cb0850: eui::Parts::calcRecursive (41 insns, COLD)
void hle_game_02cb0850(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

    {
        uint64_t head = x19 + 0x190ull;
        uint64_t node = m_ld64(m, (uint32_t)x19 + 0x198u);
        if (node != head) {
            int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + 0x1a4u);
            uint64_t end_obj = head - (uint64_t)off;
            uint64_t cur_obj = node - (uint64_t)off;
            do {
#ifndef GAME_HOT_HLE_STANDALONE
                // Proven early-out in 0x02ef3270 (0x02ef328c..0x02ef329c -> 0x02ef3464):
                // Returns immediately with 0 writes when [cur+0xb9]==0 && [cur+0xba]==0.
                if (m_ld8(m, (uint32_t)cur_obj + 0xb9u) != 0u ||
                    m_ld8(m, (uint32_t)cur_obj + 0xbau) != 0u) {
                    c->x[0] = cur_obj;
                    t30_call(c, 0x02ef3270ull, 0x02cb0890ull);
                }
#else
                c->x[0] = cur_obj;
                t30_call(c, 0x02ef3270ull, 0x02cb0890ull);
#endif
                uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
                cur_obj = next_node - (uint64_t)off;
            } while (cur_obj != end_obj);
        }
    }

    {
        uint64_t head = x19 + 0x38ull;
        uint64_t node = m_ld64(m, (uint32_t)x19 + 0x40u);
        if (node != head) {
            int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + 0x4cu);
            uint64_t end_obj = head - (uint64_t)off;
            uint64_t cur_obj = node - (uint64_t)off;
            do {
                c->x[0] = cur_obj;
                t30_call_hle(c, hle_game_02cb0850, 0x02cb0850ull, 0x02cb08ccull);
                uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
                cur_obj = next_node - (uint64_t)off;
            } while (cur_obj != end_obj);
        }
    }

    c->x[30] = saved_lr;
}

// 72. 0x0292d0f0: nn::ui2d::Material::SetupBlend tail (110 insns, COLD)
void hle_game_0292d0f0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x40ull;
    c->sp             = sp;

    uint64_t x22 = c->x[0];
    uint64_t x19 = c->x[1];
    uint64_t x21 = c->x[2];

    m_st64(m, (uint32_t)sp, 0ull);
    m_st64(m, (uint32_t)sp + 8u, 0ull);

    {
        uint64_t c8    = m_ld64(m, (uint32_t)x21 + 0xc8u);
        int64_t  idx30 = (int64_t)(int32_t)m_ld32(m, (uint32_t)c8 + 0x30u);
        uint64_t entry = m_ld64(m, (uint32_t)c8 + 0x10u) + ((uint64_t)idx30 << 4);
        uint64_t e0    = m_ld64(m, (uint32_t)entry);
        uint64_t e1    = m_ld64(m, (uint32_t)entry + 8u);
        m_st64(m, (uint32_t)sp, e0 + (uint64_t)m_ld32(m, (uint32_t)x22 + 0x34u));
        m_st64(m, (uint32_t)sp + 8u, e1);
    }

    uint64_t p38 = m_ld64(m, (uint32_t)x22 + 0x38u);
    uint64_t x20 = (p38 != 0ull) ? ((uint64_t)m_ld32(m, (uint32_t)p38 + 4u) + 0x90ull) : 0x90ull;

    {
        uint32_t idx4a = m_ld16(m, (uint32_t)x22 + 0x4au);
        uint64_t arr28 = m_ld64(m, m_ldp32(m, (uint32_t)x22 + 0x20u) + 0x28u);
        c->x[0] = x19;
        c->x[1] = (uint64_t)m_ld32(m, (uint32_t)arr28 + (idx4a << 2));
        c->x[2] = 4ull;
        c->x[3] = sp;
        c->x[4] = x20;
        t30_call_hle(c, hle_game_028fb070, 0x028fb070ull, 0x0292d174ull);
    }

    uint32_t w14 = m_ld32(m, (uint32_t)x22 + 0x14u);
    if ((w14 & 3u) != 0u) {
        uint32_t w10   = m_ld32(m, (uint32_t)x22 + 0x10u);
        uint64_t x12   = (uint64_t)(w10 & 3u) << 4;
        uint64_t x11   = (uint64_t)((w10 >> 2) & 3u);
        uint64_t base8 = m_ld64(m, (uint32_t)x22 + 0x18u);
        uint64_t x13   = base8 + x11 * 0x14ull + x12;
        uint32_t ntex  = w14 & 3u;
        int      hit   = (m_ld8(m, (uint32_t)x13 + 0x01u) == 7u);
        if (!hit && ntex > 1u) {
            hit = (m_ld8(m, (uint32_t)x13 + 0x11u) == 7u);
            if (!hit && ntex == 3u) {
                hit = (m_ld8(m, (uint32_t)x13 + 0x21u) == 7u);
            }
        }
        if (hit) {
            uint64_t c8    = m_ld64(m, (uint32_t)x21 + 0xc8u);
            int64_t  idx30 = (int64_t)(int32_t)m_ld32(m, (uint32_t)c8 + 0x30u);
            uint64_t entry = m_ld64(m, (uint32_t)c8 + 0x10u) + ((uint64_t)idx30 << 4);
            uint64_t e0    = m_ld64(m, (uint32_t)entry);
            uint64_t e1    = m_ld64(m, (uint32_t)entry + 8u);
            m_st64(m, (uint32_t)sp, e0);
            m_st64(m, (uint32_t)sp + 8u, e1);

            uint32_t w12   = ((uint32_t)x12 + (w10 & 0x30u)) | ((w10 >> 6) & 8u);
            uint32_t w13   = ((w10 >> 4) & 0x1cu) + ((w10 >> 8) & 0xcu);
            w13           += (w10 >> 12) & 8u;
            w13           += (w10 >> 13) & 0x60u;
            w13           += ((w10 >> 12) & 1u) * 0xcu;
            w13           += ((w10 >> 16) & 1u) * 0x1cu;
            w13           += ((w10 >> 12) & 0x10u) * ((w10 >> 6) & 7u);
            uint32_t w10_r = ((w10 >> 17) & 1u) * 0x74u + w13 + w12;
            uint32_t w11_r = ((w10 >> 13) & 3u) + (uint32_t)x11;
            int32_t  off9  = (int32_t)(w11_r * 0x14u + w10_r);
            uint64_t ptr   = base8 + (uint64_t)(int64_t)off9;

            m_st64(m, (uint32_t)sp, e0 + m_ld64(m, (uint32_t)ptr));
            c->x[0] = x19;
            c->x[1] = (uint64_t)m_ld32(m, (uint32_t)ptr + 8u);
            c->x[2] = 4ull;
            c->x[3] = sp;
            c->x[4] = x20;
            t30_call_hle(c, hle_game_028fb070, 0x028fb070ull, 0x0292d294ull);
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 73. 0x02916eb0: nn::ui2d::DrawInfo::GetCaptureTexDescriptor (2 insns, COLD)
void hle_game_02916eb0(Cpu *c) {
    c->x[0] = m_ld64(c->mem, (uint32_t)c->x[0] + 0xe8u);
}

// 74. 0x02916ec0: nn::ui2d::DrawInfo::GetCaptureSamplerDescriptor (2 insns, COLD)
void hle_game_02916ec0(Cpu *c) {
    c->x[0] = m_ld64(c->mem, (uint32_t)c->x[0] + 0xf0u);
}

// 75. 0x02b61fe0: eui::LayoutEx::draw end cleanup (27 insns, COLD)
void hle_game_02b61fe0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x0       = c->x[0];
    uint64_t x19      = x0 + 0x1a8ull;
    uint64_t x20      = m_ld64(m, (uint32_t)x0 + 0x1b0u);

    while (x20 != x19) {
        uint64_t x21 = m_ld64(m, (uint32_t)x20 + 8u);
        c->x[0] = x20 - 0xd8ull;
        t30_call_hle(c, hle_game_02b62820, 0x02b62820ull, 0x02b6200cull);
        if (x19 != x20) {
            uint64_t p      = m_ld64(m, (uint32_t)x20);
            uint64_t n      = m_ld64(m, (uint32_t)x20 + 8u);
            uint64_t n_prev = m_ld64(m, (uint32_t)n);
            m_st64(m, (uint32_t)p + 8u, n);
            uint64_t p2 = m_ld64(m, (uint32_t)x20);
            m_st64(m, (uint32_t)n, p2);
            m_st64(m, (uint32_t)n_prev + 8u, x20);
            m_st64(m, (uint32_t)x20, n_prev);
        }
        x20 = x21;
    }

    c->x[30] = saved_lr;
}

// 76. 0x02b62820: eui::LayoutEx::draw end item release (22 insns, COLD)
void hle_game_02b62820(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint64_t p_f8     = m_ld64(m, (uint32_t)x19 + 0xf8u);

    if (p_f8 != 0ull && m_ld64(m, (uint32_t)p_f8 + 0x570u) != 0ull) {
        c->x[0] = p_f8;
        t30_call(c, 0x02a44cc0ull, 0x02b62844ull);
    } else {
        c->x[0] = m_ld64(m, m_ldp32(m, 0x042e70c0u));
        c->x[1] = m_ld64(m, (uint32_t)x19 + 0x118u);
        t30_call(c, 0x02a08b80ull, 0x02b62868ull);
    }

    m_st64(m, (uint32_t)x19 + 0x118u, 0ull);
    c->x[30] = saved_lr;
}

// ============================================================================
// Wave F Eng 5 — Part 2 Helpers (inline tiny leaf getters in Wii U builds)
// ============================================================================

// Forward bump allocation on DrawInfo->mConstantBuffer (+0x40), exact ARM64 atomic/non-atomic semantics
ACNH_ALWAYS_INLINE uint64_t t30_cb_alloc_fwd(Cpu *c, uint64_t cb_ring, uint64_t aligned_sz) {
    uint8_t *m = c->mem;
    if ((m_ld8(m, (uint32_t)cb_ring) & 1u) == 0u) {
        uint64_t old = m_ld64(m, (uint32_t)cb_ring + 0x40u);
        m_st64(m, (uint32_t)cb_ring + 0x40u, old + aligned_sz);
        return old;
    }
    uint64_t atomic_ptr = m_ld64(m, (uint32_t)cb_ring + 0x40u);
    return t30_atomic_fetch_add64(c, atomic_ptr, aligned_sz);
}

// Backward bump allocation on DrawInfo->mConstantBuffer (+0x48), returns [cb_ring+0x18] - (old + aligned_sz)
ACNH_ALWAYS_INLINE uint64_t t30_cb_alloc_bwd(Cpu *c, uint64_t cb_ring, uint64_t aligned_sz) {
    uint8_t *m = c->mem;
    uint64_t new_val;
    if ((m_ld8(m, (uint32_t)cb_ring) & 1u) == 0u) {
        new_val = m_ld64(m, (uint32_t)cb_ring + 0x48u) + aligned_sz;
        m_st64(m, (uint32_t)cb_ring + 0x48u, new_val);
    } else {
        uint64_t atomic_ptr = m_ld64(m, (uint32_t)cb_ring + 0x48u);
        new_val = t30_atomic_fetch_add64(c, atomic_ptr, aligned_sz) + aligned_sz;
    }
    return m_ld64(m, (uint32_t)cb_ring + 0x18u) - new_val;
}

ACNH_ALWAYS_INLINE uint64_t t30_mat_get_vtx_cb(Cpu *c, uint64_t mat, uint64_t di, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    const uint8_t *m = c->mem;
    uint64_t base = m_ld64(m, m_ldp32(m, (uint32_t)di + 0xc8u) + 0x38u);
    return (base != 0ull) ? (base + (uint64_t)m_ld32(m, (uint32_t)mat + 0x30u)) : 0ull;
#else
    c->x[0] = mat;
    c->x[1] = di;
    t30_call(c, 0x0292a1a0ull, ret_lr);
    return c->x[0];
#endif
}

ACNH_ALWAYS_INLINE uint64_t t30_mat_get_pix_cb(Cpu *c, uint64_t mat, uint64_t di, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    const uint8_t *m = c->mem;
    uint64_t base = m_ld64(m, m_ldp32(m, (uint32_t)di + 0xc8u) + 0x38u);
    return (base != 0ull) ? (base + (uint64_t)m_ld32(m, (uint32_t)mat + 0x34u)) : 0ull;
#else
    c->x[0] = mat;
    c->x[1] = di;
    t30_call(c, 0x0292ac90ull, ret_lr);
    return c->x[0];
#endif
}

ACNH_ALWAYS_INLINE uint64_t t30_pane_get_ext_data(Cpu *c, uint64_t pane, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    const uint8_t *m = c->mem;
    uint64_t p = m_ld64(m, (uint32_t)pane + 0xa8u);
    if (p == 0ull) return 0ull;
    if (m_ld32(m, (uint32_t)pane + 0x60u) == 0u) return p + 0xcull;
    if (m_ld16(m, (uint32_t)p + 8u) == 1u) return 0ull;
    return p + 0x18ull;
#else
    c->x[0] = pane;
    t30_call(c, 0x0292ffc0ull, ret_lr);
    return c->x[0];
#endif
}

ACNH_ALWAYS_INLINE uint32_t t30_pane_get_ext_cnt(Cpu *c, uint64_t pane, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)ret_lr;
    const uint8_t *m = c->mem;
    uint64_t p = m_ld64(m, (uint32_t)pane + 0xa8u);
    if (p == 0ull) return 0u;
    uint32_t n = (uint32_t)m_ld16(m, (uint32_t)p + 8u);
    uint32_t sub = (m_ld32(m, (uint32_t)pane + 0x60u) != 0u) ? 1u : 0u;
    return n - sub;
#else
    c->x[0] = pane;
    t30_call(c, 0x0292ff90ull, ret_lr);
    return (uint32_t)c->x[0];
#endif
}

ACNH_ALWAYS_INLINE void t30_call_mat_setup_cb(Cpu *c, uint64_t mat, uint64_t ret_lr) {
    uint64_t fn = m_ld64(c->mem, m_ldp32(c->mem, (uint32_t)mat) + 0x20u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (fn == 0x02929e10ull) {
        c->x[30] = ret_lr;
        hle_game_02929e10(c);
        return;
    }
#endif
    t30_call(c, fn, ret_lr);
}

// Fast-inline Pane::vt[+0xb8] (SetDrawInfoViewMtx):
//   0x0292fdf0 (Pane/Window/Alignment): 14i copy [pane+0x70..0x9f]->[di+0x80..0xaf], [di+0x18b]=0
//   0x02935270 (Picture/PictureEx): identical when ([pane+0x60] & 2) == 0
//   0x0293cde0 (TextBox): 1i ret no-op
ACNH_ALWAYS_INLINE void t30_call_pane_vtb8(Cpu *c, uint64_t pane, uint64_t di, uint64_t ret_lr) {
    uint8_t *m  = c->mem;
    uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)pane) + 0xb8u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (fn == 0x0292fdf0ull ||
        (fn == 0x02935270ull && (m_ld8(m, (uint32_t)pane + 0x60u) & 2u) == 0u)) {
        memcpy(m + (uint32_t)di + 0x80u, m + (uint32_t)pane + 0x70u, 48u);
        m_st8(m, (uint32_t)di + 0x18bu, 0u);
        return;
    }
    if (fn == 0x0293cde0ull) {
        return;
    }
#endif
    c->x[0] = pane;
    c->x[1] = di;
    t30_call(c, fn, ret_lr);
}

// ============================================================================
// Wave F Eng 5 — Part 2: 0x02da5170 + 0x02cf1600 + Picture::Calculate + Window::Calculate (14 PCs)
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE
static inline bool t30_eui_get_cur_rings(const uint8_t *m, uint32_t *out_r0, uint32_t *out_r1) {
    uint32_t g9d8 = m_ldp32(m, 0x042e79d8u);
    if (g9d8 < (uint32_t)GUEST_LO || g9d8 >= (uint32_t)GUEST_HI) return false;
    uint32_t o9d8 = m_ldp32(m, g9d8);
    if (o9d8 < (uint32_t)GUEST_LO || o9d8 + 0x244u > (uint32_t)GUEST_HI) return false;
    uint8_t  b242 = m_ld8(m, o9d8 + 0x242u);
    uint32_t x0_b;
    if (((~b242) & 3u) == 0u) {
        uint32_t gc80 = m_ldp32(m, 0x042d0c80u);
        if (gc80 < (uint32_t)GUEST_LO || gc80 >= (uint32_t)GUEST_HI) return false;
        uint32_t eui  = m_ldp32(m, gc80);
        if (eui < (uint32_t)GUEST_LO || eui + 0x438u > (uint32_t)GUEST_HI) return false;
        x0_b = m_ldp32(m, eui + 0x430u);
    } else {
        uint32_t g518 = m_ldp32(m, 0x0431b518u);
        if (g518 < (uint32_t)GUEST_LO || g518 >= (uint32_t)GUEST_HI) return false;
        uint32_t o518 = m_ldp32(m, g518);
        if (o518 < (uint32_t)GUEST_LO || o518 + 0x440u > (uint32_t)GUEST_HI) return false;
        x0_b = m_ldp32(m, o518 + 0x438u);
    }
    if (x0_b < (uint32_t)GUEST_LO || x0_b + 0x1d0u > (uint32_t)GUEST_HI) return false;
    *out_r0 = x0_b + 0x120u;
    *out_r1 = x0_b + 0x170u;
    return true;
}

static inline void t30_h32_mix(uint32_t *h1, uint32_t *h2, uint32_t v) {
    uint32_t a = (*h1 ^ v) * 0x85ebca6bu;
    *h1 = a ^ (a >> 13);
    uint32_t b = (*h2 + v) * 0xc2b2ae35u;
    *h2 = b ^ (b >> 16);
}

static inline void t30_hash_material(const uint8_t *m, uint32_t mat, uint32_t *h1, uint32_t *h2) {
    t30_h32_mix(h1, h2, mat);
    if (mat < (uint32_t)GUEST_LO || mat + 0x4cu > (uint32_t)GUEST_HI) return;
    t30_h32_mix(h1, h2, m_ld32(m, mat + 0x08u)); // black color
    t30_h32_mix(h1, h2, m_ld32(m, mat + 0x0cu)); // white color
    uint32_t w10 = m_ld32(m, mat + 0x10u);
    uint32_t w14 = m_ld32(m, mat + 0x14u);
    uint32_t p18 = m_ldp32(m, mat + 0x18u);
    uint32_t p38 = m_ldp32(m, mat + 0x38u);
    t30_h32_mix(h1, h2, w10);
    t30_h32_mix(h1, h2, w14);
    t30_h32_mix(h1, h2, p18);
    t30_h32_mix(h1, h2, p38);
    t30_h32_mix(h1, h2, m_ld32(m, mat + 0x48u)); // flags + shader idx
    if (p18 >= (uint32_t)GUEST_LO) {
        uint32_t ntex = w10 & 3u;
        uint32_t nsrt = (w10 >> 2) & 3u;
        uint32_t nwords = ntex * 4u + nsrt * 5u;
        if (nwords != 0u && p18 + (nwords << 2) <= (uint32_t)GUEST_HI) {
            for (uint32_t i = 0u; i < nwords; i++) {
                t30_h32_mix(h1, h2, m_ld32(m, p18 + (i << 2)));
            }
        }
    }
}

// Verify every LayoutEx, Layout, and reachable Pane in Screen `scr` belongs to our
// 100% allocation-tracked HLE set AND compute an exact 64-bit (h1, h2) fingerprint
// over Screen header, DrawInfo proj/view matrices, every Pane's visibility/flags/SRT/size,
// Picture/Window colors & Materials (incl. texmaps & texSRTs), and TextBox strings/colors!
static __attribute__((noinline)) bool t30_screen_walk_and_hash(
    const uint8_t *m, uint32_t scr, uint32_t *out_font_mgr, uint32_t *out_font_gen,
    uint32_t *out_h1, uint32_t *out_h2,
    const uint32_t *check_tbs, uint32_t n_check_tbs, uint32_t *out_tb_mask) {
    uint32_t fmgr = 0u;
    uint32_t fgen = 0u;
    uint32_t h1   = 0x243f6a88u;
    uint32_t h2   = 0x85a308d3u;
    uint32_t tb_seen_mask = 0u;
    if (!t30_va_ok(scr, 0x220u)) return false;
    t30_h32_mix(&h1, &h2, m_ld32(m, scr + 0x48u));
    t30_h32_mix(&h1, &h2, m_ld32(m, scr + 0x218u));
    t30_h32_mix(&h1, &h2, (uint32_t)m_ld16(m, scr + 0x21cu));

    uint64_t head = (uint64_t)scr + 0x1e0ull;
    uint64_t node = m_ld64(m, scr + 0x1e8u);
    if (node == head) {
        *out_font_mgr = 0u;
        *out_font_gen = 0u;
        *out_h1       = h1;
        *out_h2       = h2;
        if (out_tb_mask != NULL) *out_tb_mask = 0u;
        return true;
    }
    int64_t  off     = (int64_t)(int32_t)m_ld32(m, scr + 0x1f4u);
    uint64_t end_obj = head - (uint64_t)off;
    uint64_t cur_obj = node - (uint64_t)off;
    uint32_t n_lx    = 0u;
    uint32_t stk[128];

    do {
        if (++n_lx > T30_SCR_REC_MAX_LX) return false;
        uint32_t lx32 = (uint32_t)cur_obj;
        if (!t30_va_ok(lx32, 0x78u)) return false;
        uint32_t di32 = m_ldp32(m, lx32 + 0x28u);
        if (!t30_va_ok(di32, 0x1b8u)) return false;
        if (m_ld64(m, di32 + 0x1b0u) != ((uint64_t)di32 + 0x1a8ull)) return false;
        if (m_ld64(m, di32 + 0x168u) != 0ull) return false;
        if ((m_ld8(m, di32 + 0x18eu) & 2u) != 0u) return false;

        t30_h32_mix(&h1, &h2, lx32);
        t30_h32_mix(&h1, &h2, di32);
        // Hash DrawInfo projection & view matrices (+0x00..+0x7f) — catches camera/ortho changes!
        for (uint32_t dw = 0u; dw < 32u; dw++) {
            t30_h32_mix(&h1, &h2, m_ld32(m, di32 + (dw << 2)));
        }

        uint64_t lhead = (uint64_t)lx32 + 0x60ull;
        uint64_t lnode = m_ld64(m, lx32 + 0x68u);
        if (lnode != lhead) {
            int64_t  loff = (int64_t)(int32_t)m_ld32(m, lx32 + 0x74u);
            uint64_t lend = lhead - (uint64_t)loff;
            uint64_t lcur = lnode - (uint64_t)loff;
            uint32_t lguard = 0u;
            do {
                if (++lguard > 32u) return false;
                uint32_t layout = m_ldp32(m, (uint32_t)lcur + 0x18u);
                if (layout < (uint32_t)GUEST_LO) return false;
                uint32_t lvt = m_ldp32(m, layout);
                if (lvt < (uint32_t)GUEST_LO) return false;
                uint64_t calc_fn = m_ld64(m, lvt + 0xa8u);
                if (calc_fn == 0x0291c2e0ull) {
                    if (m_ld64(m, lvt + 0xb8u) != 0x0291b2b0ull || !t30_postcalc_is_noop(m, layout)) {
                        return false;
                    }
                } else if (calc_fn != 0x02b661a0ull) {
                    return false;
                }
                t30_h32_mix(&h1, &h2, layout);

                uint32_t root = m_ldp32(m, layout + 0x18u);
                if (root >= (uint32_t)GUEST_LO) {
                    uint32_t sp_i    = 0u;
                    uint32_t visited = 0u;
                    stk[sp_i++] = root;
                    while (sp_i != 0u) {
                        if (++visited > 256u) return false;
                        uint32_t p = stk[--sp_i];
                        if (!t30_va_ok(p, 0x168u)) return false;
                        if ((m_ld8(m, p + 0x62u) & 2u) != 0u) return false;
                        uint32_t pvt = m_ldp32(m, p);
                        if (!t30_va_ok(pvt, 0xc0u)) return false;
                        uint64_t vtb8 = m_ld64(m, pvt + 0xb8u);
                        if (vtb8 != 0x0292fdf0ull && vtb8 != 0x0293cde0ull && vtb8 != 0x02935270ull) {
                            return false;
                        }
                        // Hash pane address + flags/alpha/ext BEFORE skipping hidden children
                        // so ANY hidden<->visible toggle in calcSelf immediately mismatches!
                        uint32_t fl58 = m_ld32(m, p + 0x58u);
                        t30_h32_mix(&h1, &h2, p);
                        t30_h32_mix(&h1, &h2, fl58);
                        t30_h32_mix(&h1, &h2, m_ld32(m, p + 0x5cu));
                        t30_h32_mix(&h1, &h2, m_ld32(m, p + 0x60u));

                        uint64_t cvfn = m_ld64(m, pvt + 0x98u);
                        if (cvfn == 0x0292edc0ull || cvfn == 0x02b63320ull) {
                            // Pure Pane container
                        } else if (cvfn == 0x029235f0ull) {
                            if ((m_ld8(m, p + 0xddu) & 1u) != 0u) return false;
                        } else if (cvfn == 0x02935620ull || cvfn == 0x02b64e00ull) {
                            if (cvfn == 0x02b64e00ull && m_ld64(m, p + 0x100u) != 0ull) return false;
                            if (m_ld8(m, p + 0xf0u) > 3u) {
                                uint32_t f8 = m_ldp32(m, p + 0xf8u);
                                if (f8 < (uint32_t)GUEST_LO) return false;
                                uint32_t shp = m_ldp32(m, f8 + 0x18u);
                                if (shp < (uint32_t)GUEST_LO) return false;
                            }
                        } else if (cvfn == 0x0294b020ull || cvfn == 0x02b64b30ull) {
                            if (cvfn == 0x02b64b30ull && m_ld64(m, p + 0x130u) != 0ull) return false;
                            uint8_t wk   = m_ld8(m, p + 0x108u);
                            int8_t  fcnt = (int8_t)m_ld8(m, p + 0x109u);
                            bool fcnt_ok = (fcnt == 0) ||
                                           (wk == 0u && (fcnt == 4 || fcnt == 8)) ||
                                           ((wk == 1u || wk == 2u) && fcnt == 2);
                            if (wk > 2u || !fcnt_ok || m_ld32(m, p + 0x60u) != 0u) return false;
                        } else if (cvfn == 0x0293bc60ull || cvfn == 0x02b57f30ull) {
                            if (check_tbs != NULL) {
                                for (uint32_t ti = 0u; ti < n_check_tbs; ti++) {
                                    if (check_tbs[ti] == p) {
                                        tb_seen_mask |= (1u << ti);
                                    }
                                }
                            }
                            if ((m_ld16(m, p + 0x114u) & 0x84u) != 0u) return false;
                            if (cvfn == 0x02b57f30ull) {
                                if (m_ld8(m, p + 0x15cu) != 2u) return false;
                                uint32_t p40 = m_ldp32(m, layout + 0x40u);
                                if (p40 < (uint32_t)GUEST_LO) return false;
                                uint32_t p10 = m_ldp32(m, p40 + 0x10u);
                                if (p10 < (uint32_t)GUEST_LO) return false;
                                uint32_t mgr = m_ldp32(m, p10 + 0x38u);
                                if (mgr < (uint32_t)GUEST_LO) return false;
                                uint32_t mgen = m_ld32(m, mgr + 0x38u);
                                if (m_ld32(m, p + 0x160u) < mgen) return false;
                                if (fmgr == 0u) {
                                    fmgr = mgr;
                                    fgen = mgen;
                                } else if (fmgr != mgr) {
                                    return false;
                                }
                            }
                        } else {
                            return false;
                        }

                        if ((fl58 & 1u) == 0u) {
                            continue;
                        }

                        // Visible pane: hash SRT + Size (+0x30..+0x57, 10 u32s)
                        for (uint32_t w = 0u; w < 10u; w++) {
                            t30_h32_mix(&h1, &h2, m_ld32(m, p + 0x30u + (w << 2)));
                        }
                        if (cvfn == 0x02935620ull || cvfn == 0x02b64e00ull) {
                            // Picture vertex colors (+0xe0..+0xef), shape (+0xf0/+0xf8), Material (+0xd8)
                            t30_h32_mix(&h1, &h2, m_ld32(m, p + 0xe0u));
                            t30_h32_mix(&h1, &h2, m_ld32(m, p + 0xe4u));
                            t30_h32_mix(&h1, &h2, m_ld32(m, p + 0xe8u));
                            t30_h32_mix(&h1, &h2, m_ld32(m, p + 0xecu));
                            t30_h32_mix(&h1, &h2, m_ld32(m, p + 0xf0u));
                            uint32_t f8 = m_ldp32(m, p + 0xf8u);
                            t30_h32_mix(&h1, &h2, f8);
                            if (m_ld8(m, p + 0xf0u) > 3u && f8 >= (uint32_t)GUEST_LO) {
                                uint32_t shp = m_ldp32(m, f8 + 0x18u);
                                t30_h32_mix(&h1, &h2, shp);
                                if (shp >= (uint32_t)GUEST_LO) {
                                    t30_h32_mix(&h1, &h2, m_ld32(m, shp + 0x08u));
                                    t30_h32_mix(&h1, &h2, m_ld32(m, shp + 0x10u));
                                    t30_h32_mix(&h1, &h2, m_ld32(m, shp + 0x30u));
                                    t30_h32_mix(&h1, &h2, m_ld32(m, shp + 0x38u));
                                }
                            }
                            t30_hash_material(m, m_ldp32(m, p + 0xd8u), &h1, &h2);
                        } else if (cvfn == 0x0294b020ull || cvfn == 0x02b64b30ull) {
                            // Window inflation/content colors (+0xdc..+0xf7), mode (+0x108), mats
                            for (uint32_t w = 0u; w < 7u; w++) {
                                t30_h32_mix(&h1, &h2, m_ld32(m, p + 0xdcu + (w << 2)));
                            }
                            t30_h32_mix(&h1, &h2, m_ld32(m, p + 0x108u));
                            t30_hash_material(m, m_ldp32(m, p + 0x118u), &h1, &h2);
                            int8_t   fcnt = (int8_t)m_ld8(m, p + 0x109u);
                            uint32_t arr  = (fcnt > 0) ? m_ldp32(m, p + 0x110u) : 0u;
                            if (fcnt > 0 && arr >= (uint32_t)GUEST_LO) {
                                for (int32_t fi = 0; fi < (int32_t)fcnt; fi++) {
                                    t30_h32_mix(&h1, &h2, (uint32_t)m_ld8(m, arr + ((uint32_t)fi << 4)));
                                    t30_hash_material(m, m_ldp32(m, arr + ((uint32_t)fi << 4) + 8u), &h1, &h2);
                                }
                            }
                        } else if (cvfn == 0x0293bc60ull || cvfn == 0x02b57f30ull) {
                            // TextBox string ptr (+0xd8! NOT +0xe8), vertex colors (+0xe0/e4),
                            // len/flags/shadow/font/disp/mat + exact UTF-8/UTF-16 string bytes!
                            uint32_t str_ptr = m_ldp32(m, p + 0xd8u);
                            uint32_t font_p  = m_ldp32(m, p + 0xf0u);
                            uint32_t disp_p  = m_ldp32(m, p + 0x148u);
                            uint16_t str_len = m_ld16(m, p + 0x112u);
                            uint8_t  is_utf8 = m_ld8(m, p + 0x117u);
                            t30_h32_mix(&h1, &h2, str_ptr);
                            t30_h32_mix(&h1, &h2, m_ld32(m, p + 0xe0u));
                            t30_h32_mix(&h1, &h2, m_ld32(m, p + 0xe4u));
                            t30_h32_mix(&h1, &h2, m_ld32(m, p + 0xe8u));
                            t30_h32_mix(&h1, &h2, m_ld32(m, p + 0xecu));
                            t30_h32_mix(&h1, &h2, font_p);
                            t30_h32_mix(&h1, &h2, disp_p);
                            // Font scale, line/char space, text len/flags (+0xf8..+0x137)
                            for (uint32_t w = 0u; w < 16u; w++) {
                                t30_h32_mix(&h1, &h2, m_ld32(m, p + 0xf8u + (w << 2)));
                            }
                            if (disp_p >= (uint32_t)GUEST_LO && disp_p + 0xc0u <= (uint32_t)GUEST_HI) {
                                t30_h32_mix(&h1, &h2, m_ld32(m, disp_p + 0x9cu));
                                t30_h32_mix(&h1, &h2, m_ld32(m, disp_p + 0xb8u));
                                t30_h32_mix(&h1, &h2, m_ld32(m, disp_p + 0xbcu));
                            }
                            t30_hash_material(m, m_ldp32(m, p + 0x140u), &h1, &h2);
                            if (str_len != 0u) {
                                uint32_t str_bytes = (uint32_t)str_len * ((is_utf8 != 0u) ? 1u : 2u);
                                if (str_len > 256u || str_ptr < (uint32_t)GUEST_LO ||
                                    str_ptr + str_bytes > (uint32_t)GUEST_HI) {
                                    return false;
                                }
                                uint32_t n4 = str_bytes >> 2;
                                for (uint32_t ci = 0u; ci < n4; ci++) {
                                    t30_h32_mix(&h1, &h2, m_ld32(m, str_ptr + (ci << 2)));
                                }
                                uint32_t rem = str_bytes & 3u;
                                if (rem != 0u) {
                                    uint32_t tail = 0u;
                                    uint32_t base_r = str_ptr + (n4 << 2);
                                    for (uint32_t bi = 0u; bi < rem; bi++) {
                                        tail |= ((uint32_t)m_ld8(m, base_r + bi)) << (bi << 3);
                                    }
                                    t30_h32_mix(&h1, &h2, tail);
                                }
                            }
                        }

                        uint32_t chead = p + 0x20u;
                        uint32_t ccur  = m_ldp32(m, p + 0x28u);
                        while (ccur != chead) {
                            if (sp_i >= 128u || ccur < (uint32_t)GUEST_LO) return false;
                            stk[sp_i++] = ccur - 8u;
                            ccur = m_ldp32(m, ccur + 8u);
                        }
                    }
                }
                uint64_t lnext = m_ld64(m, (uint32_t)(lcur + (uint64_t)loff) + 8u);
                lcur = lnext - (uint64_t)loff;
            } while (lcur != lend);
        }

        uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
        cur_obj = next_node - (uint64_t)off;
    } while (cur_obj != end_obj);

    *out_font_mgr = fmgr;
    *out_font_gen = fgen;
    *out_h1       = h1;
    *out_h2       = h2;
    if (out_tb_mask != NULL) *out_tb_mask = tb_seen_mask;
    return true;
}

static __attribute__((noinline)) int t30_try_replay_steady_screen(
    Cpu *c, uint32_t core, uint32_t scr32, uint32_t eui_gen, int *out_walk_status) {
    *out_walk_status = 0;
    if (eui_gen <= 1u) return 0;
    uint8_t *m         = c->mem;
    uint32_t cur_epoch = rt_heap_destroy_epoch();
    uint32_t pass_id   = m_ld32(m, scr32 + 0x218u);
    uint32_t prev_bank = (eui_gen - 1u) & 1u;
    const T30ScrRecEnt *rec = t30_scr_rec_find(prev_bank, scr32, eui_gen - 1u, cur_epoch);
    if (rec == NULL || rec->state48 != 2u || rec->pass_id != pass_id ||
        rec->count > T30_SCR_REC_MAX_ITEMS || rec->n_lx > T30_SCR_REC_MAX_LX ||
        rec->n_tbs > T30_SCR_REC_MAX_TBS) {
        return 0;
    }

    uint32_t ring0 = 0u, ring1 = 0u;
    if (!t30_eui_get_cur_rings(m, &ring0, &ring1)) return 0;
    if (ring0 != rec->ring0 || ring1 != rec->ring1) return 0;

    uint32_t cur_base0 = m_ldp32(m, ring0 + 0x38u);
    uint32_t cur_base1 = m_ldp32(m, ring1 + 0x38u);
    if (!t30_va_ok(cur_base0, 8u) || !t30_va_ok(cur_base1, 8u)) return 0;
    if ((m_ld8(m, ring0) & 2u) != 0u || (m_ld8(m, ring1) & 2u) != 0u) return 0;
    // Double-buffer invariant proof: prev frame's buffer base MUST differ from current frame's base!
    if (rec->count != 0u && cur_base0 == rec->base0) return 0;
    if (rec->uses_ring1 != 0u && cur_base1 == rec->base1) return 0;

    // Verify ring capacities, cached item pointer bounds, & available space BEFORE mutating anything!
    uint64_t r0_cap = m_ld64(m, ring0 + 0x18u);
    uint64_t r1_cap = m_ld64(m, ring1 + 0x18u);
    if (rec->count != 0u) {
        if (r0_cap == 0ull || r0_cap > 0x04000000ull ||
            !t30_va_ok(cur_base0, (uint32_t)r0_cap)) {
            return 0;
        }
    }
    if (rec->uses_ring1 != 0u) {
        if (r1_cap == 0ull || r1_cap > 0x04000000ull ||
            !t30_va_ok(cur_base1, (uint32_t)r1_cap)) {
            return 0;
        }
    }
    uint64_t need_r0 = 0ull, need_r1 = 0ull;
    for (uint32_t j = 0u; j < rec->count; j++) {
        const T30ScrAllocItem *it = &rec->items[j];
        uint32_t szf = it->sz_flags;
        uint32_t sz  = szf & 0x00ffffffu;
        uint32_t fl  = szf >> 24;
        if (sz == 0u || sz > 0x100000u ||
            !t30_va_ok(it->src_va, sz) ||
            !t30_va_ok(it->dst_va, ((fl & 2u) != 0u) ? 8u : 4u)) {
            return 0;
        }
        if ((fl & 1u) != 0u) need_r1 += (uint64_t)sz;
        else                 need_r0 += (uint64_t)sz;
    }
    if (need_r0 != 0ull) {
        uint64_t r0_fwd = ((m_ld8(m, ring0) & 1u) == 0u)
                              ? m_ld64(m, ring0 + 0x40u)
                              : ldx64(c, m_ld64(m, ring0 + 0x40u));
        uint64_t r0_bwd = ((m_ld8(m, ring0) & 1u) == 0u)
                              ? m_ld64(m, ring0 + 0x48u)
                              : ldx64(c, m_ld64(m, ring0 + 0x48u));
        if (r0_fwd > r0_cap || r0_bwd > r0_cap || r0_fwd + r0_bwd + need_r0 > r0_cap) {
            return 0;
        }
    }
    if (need_r1 != 0ull) {
        uint64_t r1_fwd = ((m_ld8(m, ring1) & 1u) == 0u)
                              ? m_ld64(m, ring1 + 0x40u)
                              : ldx64(c, m_ld64(m, ring1 + 0x40u));
        uint64_t r1_bwd = ((m_ld8(m, ring1) & 1u) == 0u)
                              ? m_ld64(m, ring1 + 0x48u)
                              : ldx64(c, m_ld64(m, ring1 + 0x48u));
        if (r1_fwd > r1_cap || r1_bwd > r1_cap || r1_fwd + r1_bwd + need_r1 > r1_cap) {
            return 0;
        }
    }

    // Verify LayoutEx list topology & DrawInfo pointers are completely unchanged
    uint64_t head = (uint64_t)scr32 + 0x1e0ull;
    uint64_t node = m_ld64(m, scr32 + 0x1e8u);
    uint32_t idx  = 0u;
    if (node != head) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, scr32 + 0x1f4u);
        uint64_t end_obj = head - (uint64_t)off;
        uint64_t cur_obj = node - (uint64_t)off;
        do {
            if (idx >= rec->n_lx || (uint32_t)cur_obj != rec->lx_va[idx] ||
                !t30_va_ok((uint32_t)cur_obj, 0x30u)) {
                return 0;
            }
            uint32_t di = m_ldp32(m, (uint32_t)cur_obj + 0x28u);
            if (di != rec->lx_di[idx] || !t30_va_ok(di, 0x1b8u) ||
                m_ld64(m, di + 0x1b0u) != ((uint64_t)di + 0x1a8ull)) {
                return 0;
            }
            idx++;
            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }
    if (idx != rec->n_lx) return 0;

    // Exact 64-bit pane-tree state fingerprint proof + live tree membership check for EVERY
    // cached TextBox pointer and font_mgr BEFORE dereferencing ANY cached struct pointer!
    uint32_t cur_fmgr = 0u, cur_fgen = 0u, cur_h1 = 0u, cur_h2 = 0u, tb_seen_mask = 0u;
    if (!t30_screen_walk_and_hash(m, scr32, &cur_fmgr, &cur_fgen, &cur_h1, &cur_h2,
                                  rec->tb_vas, rec->n_tbs, &tb_seen_mask)) {
        *out_walk_status = 2;
        return 0;
    }
    if (cur_fmgr != rec->font_mgr_va || cur_fgen != rec->font_mgr_gen ||
        cur_h1 != rec->state_h1 || cur_h2 != rec->state_h2) {
        *out_walk_status = 1;
        return 0;
    }
    uint32_t want_tb_mask = (rec->n_tbs == 0u) ? 0u : ((1u << rec->n_tbs) - 1u);
    if (tb_seen_mask != want_tb_mask) {
        return 0;
    }

    // Every rec->tb_vas[t] is now proven to belong to this screen's live pane tree & valid bounds.
    for (uint32_t t = 0u; t < rec->n_tbs; t++) {
        uint32_t tb = rec->tb_vas[t];
        if (!t30_va_ok(tb, 0x150u) ||
            (m_ld16(m, tb + 0x114u) & 0x84u) != 0u || (m_ld8(m, tb + 0x58u) & 0x10u) != 0u) {
            return 0;
        }
    }

    // Allocate FRESH offsets in current frame's GpuBuffer[cur_idx] and validate EVERY offset
    // BEFORE mutating ANY DrawInfo, dst_va, or copying payloads!
    uint64_t new_offs[T30_SCR_REC_MAX_ITEMS];
    for (uint32_t j = 0u; j < rec->count; j++) {
        uint32_t szf  = rec->items[j].sz_flags;
        uint32_t sz   = szf & 0x00ffffffu;
        uint32_t fl   = szf >> 24;
        uint32_t ring = ((fl & 1u) != 0u) ? ring1 : ring0;
        uint64_t cap  = ((fl & 1u) != 0u) ? r1_cap : r0_cap;
        uint32_t base = ((fl & 1u) != 0u) ? cur_base1 : cur_base0;
        uint64_t noff = ((fl & 4u) != 0u)
                            ? t30_cb_alloc_bwd(c, (uint64_t)ring, (uint64_t)sz)
                            : t30_cb_alloc_fwd(c, (uint64_t)ring, (uint64_t)sz);
        if (noff > cap || noff + (uint64_t)sz > cap ||
            !t30_va_ok(base + (uint32_t)noff, sz)) {
            return 0;
        }
        new_offs[j] = noff;
    }

    // Refresh DrawInfo ring pointers & visibility tables for every LayoutEx in this Screen
    for (uint32_t i = 0u; i < rec->n_lx; i++) {
        uint32_t di = rec->lx_di[i];
        m_st64(m, di + 0xc8u, (uint64_t)ring0);
        m_st64(m, di + 0xd0u, (uint64_t)ring1);
        t30_vis_record(s_t30_lx_vis, core, rec->lx_va[i], eui_gen, rec->lx_vis[i]);
    }

    // Chain-update into current frame's bank (cur_bank = eui_gen & 1) so the NEXT frame
    // copies from THIS freshly populated ring buffer (not an evicted 2-frames-old buffer!)
    uint32_t      cur_bank = eui_gen & 1u;
    T30ScrRecEnt *dst      = t30_scr_rec_alloc_slot(cur_bank, core, scr32);
    if (dst != NULL) {
        dst->valid        = 0u;
        dst->heap_epoch   = cur_epoch;
        dst->scr_va       = scr32;
        dst->gen          = eui_gen;
        dst->state48      = rec->state48;
        dst->pass_id      = rec->pass_id;
        dst->ring0        = ring0;
        dst->ring1        = ring1;
        dst->base0        = cur_base0;
        dst->base1        = cur_base1;
        dst->font_mgr_va  = rec->font_mgr_va;
        dst->font_mgr_gen = rec->font_mgr_gen;
        dst->state_h1     = rec->state_h1;
        dst->state_h2     = rec->state_h2;
        dst->count        = rec->count;
        dst->n_lx         = rec->n_lx;
        dst->n_tbs        = rec->n_tbs;
        dst->scr_vis      = rec->scr_vis;
        dst->uses_ring1   = rec->uses_ring1;
        dst->aborted      = 0u;
        for (uint32_t i = 0u; i < rec->n_lx; i++) {
            dst->lx_va[i]  = rec->lx_va[i];
            dst->lx_di[i]  = rec->lx_di[i];
            dst->lx_vis[i] = rec->lx_vis[i];
        }
        for (uint32_t t = 0u; t < rec->n_tbs; t++) {
            dst->tb_vas[t] = rec->tb_vas[t];
        }
    }

    // Copy exact CB/VB/IB payloads from immutable GpuBuffer[prev_idx] -> GpuBuffer[cur_idx]
    // and update mat+0x30/34 & disp+0x00/04 + chained src_va!
    for (uint32_t j = 0u; j < rec->count; j++) {
        const T30ScrAllocItem *it = &rec->items[j];
        uint32_t szf  = it->sz_flags;
        uint32_t sz   = szf & 0x00ffffffu;
        uint32_t fl   = szf >> 24;
        uint32_t base = ((fl & 1u) != 0u) ? cur_base1 : cur_base0;
        uint64_t noff = new_offs[j];
        uint32_t dst_buf_va = base + (uint32_t)noff;
        memcpy(m + dst_buf_va, m + it->src_va, sz);
        if ((fl & 2u) != 0u) {
            m_st64(m, it->dst_va, noff);
        } else {
            m_st32(m, it->dst_va, (uint32_t)noff);
        }
        if (dst != NULL) {
            dst->items[j].src_va   = dst_buf_va;
            dst->items[j].dst_va   = it->dst_va;
            dst->items[j].sz_flags = szf;
        }
    }

    if (dst != NULL && rt_heap_destroy_epoch() == cur_epoch) {
        dst->valid = 1u;
    }

    m_st8(m, scr32 + 0x21du, 0u);
    t30_vis_record(s_t30_scr_vis, core, scr32, eui_gen, rec->scr_vis);
    return 1;
}
#endif

// 77. 0x02da5170: eui::Screen::calcLayout (29 insns, Job #2)
void hle_game_02da5170(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t core      = t30_core_idx3();
    uint32_t eui_gen   = t30_eui_load_gen();
    uint32_t scr_state = m_ld32(m, (uint32_t)x19 + 0x48u);
    uint8_t  fc_pre    = m_ld8(m, (uint32_t)x19 + 0x21du);
    // Wave M EUI-2: Hidden-screen skip (ZERO UI stall — calcSelf 0x02da4000 & calcAnim
    // 0x02da50f0 ALWAYS run; exact ScreenMgr::draw:1055 hidden state == 3 && force_calc == 0).
    if (scr_state == 3u && fc_pre == 0u) {
        t30_vis_record(s_t30_scr_vis, core, (uint32_t)x19, eui_gen, 0u);
#ifdef __WIIU__
        t12_eui_record_screen_ema((uint32_t)x19, 0u);
#endif
        return;
    }
    if (fc_pre != 0u) {
        // Prevent E2c from skipping calcParts after calcLayout clears [x19+0x21d] to 0.
        t30_anim_record(core, (uint32_t)x19, scr_state, eui_gen, 1u);
    }
    uint32_t scr_vis = (m_ld8(m, (uint32_t)x19 + 0x21cu) != 0u) ? 1u : 0u;
#ifdef __WIIU__
    uint32_t ema_tb0 = wiiu_tb32();
#endif
    // Wave Q8 Rank 4.1 + Wave Q9 Eng 6: Multi-frame consecutive calcLayout CB-Replay across
    // ALL scenes (Airport, CharaMake, Flyover, Island, Swkbd static overlays)!
    // Guarantees t30_screen_walk_and_hash() runs AT MOST 1x per screen per frame, with an
    // 8-frame backoff after 2 consecutive content-hash misses (or immediately on ineligible
    // screens) so active Island dialogue never pays repeated hash walks!
    T30ScrRecEnt *rec_ent = NULL;
    uint32_t rec_start_epoch = 0u;
    if (scr_state == 2u && fc_pre == 0u && scr_vis == 0u &&
        !acnh_render_trace_active() &&
        !acnh_perf_is_cam_cut_cooldown() &&
        t30_anim_is_stable_idle((uint32_t)x19, scr_state, eui_gen) &&
        !t30_scr_backoff_is_active((uint32_t)x19, eui_gen)) {
        int walk_status = 0;
        if (t30_try_replay_steady_screen(c, core, (uint32_t)x19, eui_gen, &walk_status)) {
            t30_scr_backoff_record_hit(core, (uint32_t)x19, eui_gen);
#ifdef __WIIU__
            t12_eui_record_screen_ema((uint32_t)x19, (uint32_t)(wiiu_tb32() - ema_tb0));
#endif
            c->x[30] = saved_lr;
            return;
        }
        if (walk_status == 1) {
            // Content-hash miss: already walked 1x this frame -> record streak & skip re-record!
            t30_scr_backoff_record_miss(core, (uint32_t)x19, eui_gen);
        } else if (walk_status == 2) {
            // Ineligible screen: back off for 8 frames immediately!
            t30_scr_backoff_force(core, (uint32_t)x19, eui_gen);
        } else {
            // No prev_bank record (0 walks so far this frame): record allocations cheaply
            // during calcLayout, then run t30_screen_walk_and_hash() ONCE after calcLayout!
            uint32_t r0 = 0u, r1 = 0u;
            if (t30_eui_get_cur_rings(m, &r0, &r1) &&
                (m_ld8(m, r0) & 2u) == 0u && (m_ld8(m, r1) & 2u) == 0u) {
                uint32_t b0 = m_ldp32(m, r0 + 0x38u);
                uint32_t b1 = m_ldp32(m, r1 + 0x38u);
                if (b0 >= (uint32_t)GUEST_LO && b1 >= (uint32_t)GUEST_LO) {
                    rec_ent = t30_scr_rec_alloc_slot(eui_gen & 1u, core, (uint32_t)x19);
                    if (rec_ent != NULL) {
                        rec_start_epoch       = rt_heap_destroy_epoch();
                        rec_ent->valid        = 0u;
                        rec_ent->heap_epoch   = rec_start_epoch;
                        rec_ent->scr_va       = (uint32_t)x19;
                        rec_ent->gen          = eui_gen;
                        rec_ent->state48      = scr_state;
                        rec_ent->pass_id      = m_ld32(m, (uint32_t)x19 + 0x218u);
                        rec_ent->ring0        = r0;
                        rec_ent->ring1        = r1;
                        rec_ent->base0        = b0;
                        rec_ent->base1        = b1;
                        rec_ent->font_mgr_va  = 0u;
                        rec_ent->font_mgr_gen = 0u;
                        rec_ent->state_h1     = 0u;
                        rec_ent->state_h2     = 0u;
                        rec_ent->count        = 0u;
                        rec_ent->n_lx         = 0u;
                        rec_ent->n_tbs        = 0u;
                        rec_ent->uses_ring1   = 0u;
                        rec_ent->aborted      = 0u;
                        s_t30_scr_rec_active[core] = rec_ent;
                    }
                }
            }
        }
    }
#endif

    uint64_t head = x19 + 0x1e0ull;
    uint64_t node = m_ld64(m, (uint32_t)x19 + 0x1e8u);
    if (node != head) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + 0x1f4u);
        uint64_t end_obj = head - (uint64_t)off;
        uint64_t cur_obj = node - (uint64_t)off;
        do {
#ifndef GAME_HOT_HLE_STANDALONE
            s_t30_last_lx_vis[core] = 1u;
#endif
            c->x[0] = cur_obj;
            c->x[1] = (uint64_t)m_ld32(m, (uint32_t)x19 + 0x218u);
            c->x[2] = (uint64_t)m_ld8(m, (uint32_t)x19 + 0x21du);
            t30_call_hle(c, hle_game_02cf1600, 0x02cf1600ull, 0x02da51b8ull);
#ifndef GAME_HOT_HLE_STANDALONE
            if (s_t30_last_lx_vis[core] != 0u) {
                scr_vis = 1u;
            }
            if (rec_ent != NULL && rec_ent->aborted == 0u) {
                if (rec_ent->n_lx < T30_SCR_REC_MAX_LX) {
                    uint8_t li = rec_ent->n_lx++;
                    rec_ent->lx_va[li]  = (uint32_t)cur_obj;
                    rec_ent->lx_di[li]  = m_ldp32(m, (uint32_t)cur_obj + 0x28u);
                    rec_ent->lx_vis[li] = s_t30_last_lx_vis[core];
                } else {
                    rec_ent->aborted = 1u;
                }
            }
#endif
            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    m_st8(m, (uint32_t)x19 + 0x21du, 0u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (rec_ent != NULL) {
        s_t30_scr_rec_active[core] = NULL;
        if (rec_ent->aborted == 0u && rt_heap_destroy_epoch() == rec_start_epoch) {
            uint32_t post_fmgr = 0u, post_fgen = 0u, post_h1 = 0u, post_h2 = 0u;
            if (t30_screen_walk_and_hash(m, (uint32_t)x19, &post_fmgr, &post_fgen,
                                         &post_h1, &post_h2, NULL, 0u, NULL)) {
                rec_ent->font_mgr_va  = post_fmgr;
                rec_ent->font_mgr_gen = post_fgen;
                rec_ent->state_h1     = post_h1;
                rec_ent->state_h2     = post_h2;
                rec_ent->scr_vis      = (uint8_t)scr_vis;
                rec_ent->valid        = 1u;
            } else {
                t30_scr_backoff_force(core, (uint32_t)x19, eui_gen);
            }
        } else {
            t30_scr_backoff_force(core, (uint32_t)x19, eui_gen);
        }
    }
    t30_vis_record(s_t30_scr_vis, core, (uint32_t)x19, eui_gen, scr_vis);
#ifdef __WIIU__
    t12_eui_record_screen_ema((uint32_t)x19, (uint32_t)(wiiu_tb32() - ema_tb0));
#endif
#endif
    c->x[30] = saved_lr;
}

// 78. 0x02cf1600: eui::LayoutEx::calcLayout (79 insns, COLD)
void hle_game_02cf1600(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t w1       = (uint32_t)c->x[1];
    uint32_t w20      = (uint32_t)c->x[2];

    c->x[0] = (uint64_t)w1;
    t30_call_hle(c, hle_game_02efde80, 0x02efde80ull, 0x02cf1624ull);
    uint64_t x21 = c->x[0];
    if (x21 != 0ull) {
        uint64_t x23 = m_ld64(m, 0x042d0a60u);
        uint64_t x22 = m_ld64(m, (uint32_t)x19 + 0x28u);

        {
            uint64_t mgr = m_ld64(m, (uint32_t)x23);
            uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)mgr) + 0x108u);
            c->x[0] = mgr;
            c->x[1] = x21;
            t30_call(c, fn, 0x02cf164cull);
            uint64_t mtx_src = c->x[0];
#ifndef GAME_HOT_HLE_STANDALONE
            // Inline 0x02916d20(x22, mtx_src): copies 64 bytes to [x22+0x10..0x4f]
            memcpy(m + (uint32_t)x22 + 0x10u, m + (uint32_t)mtx_src, 64u);
#else
            c->x[0] = x22;
            c->x[1] = mtx_src;
            t30_call(c, 0x02916d20ull, 0x02cf1658ull);
#endif
        }

        {
            uint64_t mgr = m_ld64(m, (uint32_t)x23);
            uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)mgr) + 0x110u);
            x22 = m_ld64(m, (uint32_t)x19 + 0x28u);
            c->x[0] = mgr;
            c->x[1] = x21;
            t30_call(c, fn, 0x02cf1670ull);
            uint64_t src = c->x[0];
            // Copy 48 bytes from [src + 0x00..0x2f] to [x22 + 0x50..0x7f] (zero byte-swaps!)
            memmove(m + (uint32_t)x22 + 0x50u, m + (uint32_t)src, 48u);
        }

        uint8_t  b242 = m_ld8(m, m_ldp32(m, m_ldp32(m, 0x042e79d8u)) + 0x242u);
        uint64_t eui  = m_ld64(m, m_ldp32(m, 0x042d0c80u));
        uint64_t x0_b;
        if (((~b242) & 3u) == 0u) {
            x0_b = m_ld64(m, (uint32_t)eui + 0x430u);
        } else {
#ifndef GAME_HOT_HLE_STANDALONE
            // Inline 0x02dd44a0 (5i): *(*(u64*)0x0431b518) + 0x438
            x0_b = m_ld64(m, m_ldp32(m, m_ldp32(m, 0x0431b518u)) + 0x438u);
#else
            c->x[0] = eui;
            t30_call(c, 0x02dd44a0ull, 0x02cf16d0ull);
            x0_b = c->x[0];
#endif
        }
#ifndef GAME_HOT_HLE_STANDALONE
        // Inline 0x02b74000 (4i): stp (x0_b+0x120), (x0_b+0x170), [di+0xc8]
        {
            uint32_t di = m_ldp32(m, (uint32_t)x19 + 0x28u);
            m_st64(m, di + 0xc8u, x0_b + 0x120ull);
            m_st64(m, di + 0xd0u, x0_b + 0x170ull);
        }
#else
        c->x[0] = x0_b;
        c->x[1] = m_ld64(m, (uint32_t)x19 + 0x28u);
        t30_call(c, 0x02b74000ull, 0x02cf16d8ull);
#endif
    }

    uint64_t head = x19 + 0x60ull;
    uint64_t node = m_ld64(m, (uint32_t)x19 + 0x68u);
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t core    = t30_core_idx3();
    uint32_t eui_gen = t30_eui_load_gen();
    uint32_t lx_vis  = 0u;
#endif
    if (node != head) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + 0x74u);
        uint64_t end_obj = head - (uint64_t)off;
        uint64_t cur_obj = node - (uint64_t)off;
        uint32_t flag    = w20 & 1u;
        do {
            uint64_t layout = m_ld64(m, (uint32_t)cur_obj + 0x18u);
            uint64_t fn     = m_ld64(m, m_ldp32(m, (uint32_t)layout) + 0xa8u);
            c->x[0] = layout;
            c->x[1] = m_ld64(m, (uint32_t)x19 + 0x28u);
            c->x[2] = (uint64_t)flag;
#ifndef GAME_HOT_HLE_STANDALONE
            s_t30_last_layout_noop[core] = 0u;
            if (fn == 0x0291c2e0ull) {
                c->x[30] = 0x02cf1714ull;
                hle_game_0291c2e0(c);
            } else if (fn == 0x02b661a0ull) {
                c->x[30] = 0x02cf1714ull;
                t30_layout_calculate_02b661a0_inline(c);
            } else {
                t30_call(c, fn, 0x02cf1714ull);
            }
            {
                uint64_t draw_fn = m_ld64(m, m_ldp32(m, (uint32_t)layout) + 0x60u);
                uint32_t lay_vis = 1u;
                if (draw_fn == 0x0291c360ull) {
                    if (s_t30_last_layout_noop[core] != 0u ||
                        t30_layout_has_visible_draw(m, (uint32_t)layout) == 0u) {
                        lay_vis = 0u;
                    }
                }
                t30_vis_record(s_t30_lay_vis, core, (uint32_t)layout, eui_gen, lay_vis);
                if (lay_vis != 0u) {
                    lx_vis = 1u;
                }
            }
#else
            t30_call(c, fn, 0x02cf1714ull);
#endif
            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint64_t dinfo = m_ld64(m, (uint32_t)x19 + 0x28u);
        if (dinfo < GUEST_LO || m_ld64(m, (uint32_t)dinfo + 0x1b0u) != (dinfo + 0x1a8ull)) {
            lx_vis = 1u;
        }
        s_t30_last_lx_vis[core] = (uint8_t)lx_vis;
        t30_vis_record(s_t30_lx_vis, core, (uint32_t)x19, eui_gen, lx_vis);
    }
#endif
    c->x[30] = saved_lr;
}

// 79. 0x0292ca00: nn::ui2d::Material::ReserveConstantBuffer (183 insns)
void hle_game_0292ca00(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t mat = c->x[0];
    uint64_t di  = c->x[1];

    uint64_t align = m_ld64(m, m_ldp32(m, (uint32_t)di + 0xb8u) + 0x68u);
    uint64_t mask  = (uint64_t)(-(int64_t)align);
    uint64_t c8    = m_ld64(m, (uint32_t)di + 0xc8u);

    // 1. Vertex shader CB (+0x30)
    uint64_t p38    = m_ld64(m, (uint32_t)mat + 0x38u);
    uint64_t vtx_sz = (p38 != 0ull) ? ((uint64_t)m_ld32(m, (uint32_t)p38) + 0x230ull) : 0x230ull;
    uint64_t vtx_al = ((align - 1ull) + vtx_sz) & mask;
    uint64_t vtx_of = t30_cb_alloc_fwd(c, c8, vtx_al);
    uint32_t w11    = m_ld32(m, (uint32_t)mat + 0x10u);
    m_st32(m, (uint32_t)mat + 0x30u, (uint32_t)vtx_of);
#ifndef GAME_HOT_HLE_STANDALONE
    t30_rec_add_alloc(m, t30_core_idx3(), c8, (uint32_t)mat + 0x30u, vtx_of, vtx_al, 0u);
#endif

    // 2. Pixel shader CB (+0x34)
    c8 = m_ld64(m, (uint32_t)di + 0xc8u);
    uint64_t pix_al;
    if ((w11 & 0x10000u) != 0u) {
        pix_al = (align + 0xdfull) & mask;
    } else if ((w11 & 0x20000u) != 0u) {
        pix_al = (align + 0x21full) & mask;
    } else {
        uint64_t p38_2 = m_ld64(m, (uint32_t)mat + 0x38u);
        uint64_t base_sz = (p38_2 != 0ull) ? ((uint64_t)m_ld32(m, (uint32_t)p38_2 + 4u) + 0x8full) : 0x8full;
        pix_al = (base_sz + align) & mask;
    }
    uint64_t pix_of = t30_cb_alloc_fwd(c, c8, pix_al);
    m_st32(m, (uint32_t)mat + 0x34u, (uint32_t)pix_of);
#ifndef GAME_HOT_HLE_STANDALONE
    t30_rec_add_alloc(m, t30_core_idx3(), c8, (uint32_t)mat + 0x34u, pix_of, pix_al, 0u);
#endif

    // 3. Optional extra shader CB ([mat+0x38]+0xc)
    p38 = m_ld64(m, (uint32_t)mat + 0x38u);
    if (p38 != 0ull) {
        uint32_t ext_sz = m_ld32(m, (uint32_t)p38 + 8u);
        if (ext_sz != 0u) {
            c8 = m_ld64(m, (uint32_t)di + 0xc8u);
            uint64_t ext_al = ((align - 1ull) + (uint64_t)ext_sz) & mask;
            uint64_t ext_of = t30_cb_alloc_fwd(c, c8, ext_al);
            p38 = m_ld64(m, (uint32_t)mat + 0x38u);
            m_st32(m, (uint32_t)p38 + 0xcu, (uint32_t)ext_of);
#ifndef GAME_HOT_HLE_STANDALONE
            t30_rec_add_alloc(m, t30_core_idx3(), c8, (uint32_t)p38 + 0xcu, ext_of, ext_al, 0u);
#endif
        }
    }

    // 4. Optional texture-combiner stage CB (if any active texture slot has mode == 7)
    uint32_t w12  = m_ld32(m, (uint32_t)mat + 0x14u);
    uint32_t ntex = w12 & 3u;
    if (ntex != 0u) {
        uint32_t w10  = m_ld32(m, (uint32_t)mat + 0x10u);
        uint64_t x13  = (uint64_t)(w10 & 3u) << 4;
        uint64_t x14  = (uint64_t)((w10 >> 2) & 3u);
        uint64_t base = m_ld64(m, (uint32_t)mat + 0x18u);
        uint64_t ptr  = base + x14 * 0x14ull + x13;
        int      hit  = (m_ld8(m, (uint32_t)ptr + 0x01u) == 7u);
        if (!hit && ntex > 1u) {
            hit = (m_ld8(m, (uint32_t)ptr + 0x11u) == 7u);
            if (!hit && ntex == 3u) {
                hit = (m_ld8(m, (uint32_t)ptr + 0x21u) == 7u);
            }
        }
        if (hit) {
            c8 = m_ld64(m, (uint32_t)di + 0xc8u);
            uint64_t t_al = (align + 0xbfull) & mask;
            uint64_t t_of = t30_cb_alloc_fwd(c, c8, t_al);

            uint32_t f11   = m_ld32(m, (uint32_t)mat + 0x10u);
            uint32_t f12   = (((f11 & 3u) << 4) + (f11 & 0x30u)) | ((f11 >> 6) & 8u);
            uint32_t f14   = ((f11 >> 4) & 0x1cu) + ((f11 >> 8) & 0xcu);
            f14           += (f11 >> 12) & 8u;
            f14           += (f11 >> 13) & 0x60u;
            f14           += ((f11 >> 12) & 1u) * 0xcu;
            f14           += ((f11 >> 16) & 1u) * 0x1cu;
            f14           += ((f11 >> 12) & 0x10u) * ((f11 >> 6) & 7u);
            uint32_t f_res = ((f11 >> 17) & 1u) * 0x74u + f14 + f12;
            uint32_t f13   = ((f11 >> 13) & 3u) + ((f11 >> 2) & 3u);
            int32_t  off10 = (int32_t)(f13 * 0x14u + f_res);
            uint64_t dst   = m_ld64(m, (uint32_t)mat + 0x18u) + (uint64_t)(int64_t)off10;
            m_st64(m, (uint32_t)dst, t_of);
#ifndef GAME_HOT_HLE_STANDALONE
            t30_rec_add_alloc(m, t30_core_idx3(), c8, (uint32_t)dst, t_of, t_al, 1u);
#endif
        }
    }
}

// 80. 0x029288f0: nn::ui2d::Material::SetupBlendStateCache (38 insns)
void hle_game_029288f0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    if (m_ld64(m, (uint32_t)x19 + 0x40u) != 0ull) {
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[1];
    uint32_t w9       = m_ld32(m, (uint32_t)x19 + 0x10u);
    uint32_t w8       = w9 & 0xc00u;
    uint32_t b_idx;

    if (w8 != 0u) {
        uint64_t x11 = (uint64_t)(w9 & 3u) << 4;
        uint64_t x12 = (uint64_t)((w9 >> 2) & 3u);
        uint64_t x14 = (uint64_t)(w9 & 0x30u);
        uint64_t x9  = (((uint64_t)w9 >> 6) & 8ull) | (x11 + x14);
        x9           = x12 * 0x14ull + x9;
        uint64_t x10 = m_ld64(m, (uint32_t)x19 + 0x18u);
        uint64_t a0  = x10 + x9;
        uint64_t a1  = (w8 == 0x800u) ? (x10 + (uint64_t)((uint32_t)x9 + 4u)) : a0;
        c->x[0] = a0;
        c->x[1] = a1;
        t30_call(c, 0x02917fa0ull, 0x0292895cull);
        b_idx = (uint32_t)c->x[0];
    } else {
        b_idx = m_ld32(m, m_ldp32(m, 0x04318e58u));
    }

    uint64_t gfx_res = m_ld64(m, (uint32_t)x20 + 0xb8u);
#ifndef GAME_HOT_HLE_STANDALONE
    uint64_t blend_st = t30_get_blend_state_inline(gfx_res, b_idx);
#else
    c->x[0] = gfx_res;
    c->x[1] = (uint64_t)b_idx;
    t30_call(c, 0x02917f90ull, 0x02928978ull);
    uint64_t blend_st = c->x[0];
#endif
    m_st64(m, (uint32_t)x19 + 0x40u, blend_st);
    c->x[30] = saved_lr;
}

// 81. 0x02930350: nn::ui2d::Pane::CalcCaptureOrthoMtx (53 insns, COLD pure FP leaf)
void hle_game_02930350(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t pane = (uint32_t)c->x[0];
    uint32_t dst  = (uint32_t)c->x[1];

    uint8_t  b5b = m_ld8(m, pane + 0x5bu);
    float    s1  = m_ldf32(m, pane + 0x50u);
    float    s2  = m_ldf32(m, pane + 0x54u);
    uint32_t hx  = b5b & 3u;
    float    s0;
    if (hx == 2u) {
        s0 = t30_fneg_f32(s1);
    } else if (hx == 0u) {
        s0 = s1 * -0.5f;
    } else {
        s0 = 0.0f;
    }
    uint32_t vy_sel = (b5b >> 2) & 3u;
    float    s3;
    if (vy_sel == 2u) {
        s3 = s2;
    } else if (vy_sel == 0u) {
        s3 = s2 * 0.5f;
    } else {
        s3 = 0.0f;
    }

    float x1     = s1 + s0;
    float y1     = s3 - s2;
    float dx     = x1 - s0;
    float dy     = y1 - s3;
    float sum_y  = s3 + y1;
    float inv_dx = 1.0f / dx;
    float sum_x  = s0 + x1;
    float tx     = t30_fneg_f32(sum_x * inv_dx);
    float inv_dy = 1.0f / dy;
    float sx     = inv_dx + inv_dx;
    float sy     = inv_dy + inv_dy;
    float ty     = t30_fneg_f32(sum_y * inv_dy);

    // Row 0: [sx, 0, 0, tx]
    m_stf32(m, dst + 0x00u, sx);
    m_st32(m,  dst + 0x04u, 0u);
    m_st32(m,  dst + 0x08u, 0u);
    m_stf32(m, dst + 0x0cu, tx);
    // Row 1: [0, sy, 0, ty]
    m_st32(m,  dst + 0x10u, 0u);
    m_stf32(m, dst + 0x14u, sy);
    m_st32(m,  dst + 0x18u, 0u);
    m_stf32(m, dst + 0x1cu, ty);
    // Row 2: [0, 0, -0.002f (0xbb03126f), -0.0f (0x80000000)] ([0x039d5660])
    m_st64(m,  dst + 0x20u, 0ull);
    m_st32(m,  dst + 0x28u, 0xbb03126fu);
    m_st32(m,  dst + 0x2cu, 0x80000000u);
    // Row 3: [0, 0, 0, 1.0f] ([0x039d5a00])
    m_st64(m,  dst + 0x30u, 0ull);
    m_st32(m,  dst + 0x38u, 0u);
    m_st32(m,  dst + 0x3cu, 0x3f800000u);
}

// 82. 0x02930430: nn::ui2d::Pane::SetupCaptureConstantBuffers (150 insns)
void hle_game_02930430(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xd0ull;
    c->sp             = sp;

    uint64_t x20 = c->x[0];
    uint64_t x19 = c->x[1];

    uint8_t  b5b = m_ld8(m, (uint32_t)x20 + 0x5bu);
    float    s8  = m_ldf32(m, (uint32_t)x20 + 0x50u);
    float    s9  = m_ldf32(m, (uint32_t)x20 + 0x54u);
    uint32_t hx  = b5b & 3u;
    float    s10;
    if (hx == 2u) {
        s10 = t30_fneg_f32(s8);
    } else if (hx == 0u) {
        s10 = s8 * -0.5f;
    } else {
        s10 = 0.0f;
    }
    uint32_t vy_sel = (b5b >> 2) & 3u;
    float    s11;
    if (vy_sel == 2u) {
        s11 = s9;
    } else if (vy_sel == 0u) {
        s11 = s9 * 0.5f;
    } else {
        s11 = 0.0f;
    }

    c->x[0] = sp + 0x40ull;
    c->x[1] = x19;
    t30_call(c, 0x0293f010ull, 0x029304c0ull);

    uint32_t w22;
    {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x50u);
        c->x[0] = x20;
        t30_call(c, fn, 0x029304d0ull);
        w22 = (uint32_t)c->x[0] & 0xffu;
    }

    if (w22 != 0u) {
        float x1     = s8 + s10;
        float dx     = x1 - s10;
        float inv_dx = 1.0f / dx;
        float tx     = t30_fneg_f32((s10 + x1) * inv_dx);
        float sx     = inv_dx + inv_dx;
        float y1     = s11 - s9;
        float dy     = y1 - s11;
        float inv_dy = 1.0f / dy;
        float sy     = inv_dy + inv_dy;
        float ty     = t30_fneg_f32((s11 + y1) * inv_dy);

        uint32_t m_r0[4] = { t30_f32_to_u32(sx), 0u, 0u, t30_f32_to_u32(tx) };
        uint32_t m_r1[4] = { 0u, t30_f32_to_u32(sy), 0u, t30_f32_to_u32(ty) };

        for (uint32_t w21 = 0u; w21 != w22; w21++) {
            uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x58u);
            c->x[0] = x20;
            c->x[1] = (uint64_t)w21;
            t30_call(c, fn, 0x02930570ull);
            uint64_t mat = c->x[0];

            uint64_t cb = t30_mat_get_vtx_cb(c, mat, x19, 0x02930578ull);
            uint32_t dst = (uint32_t)cb;
            // Row 0
            m_st32(m, dst + 0x00u, m_r0[0]);
            m_st32(m, dst + 0x04u, 0u);
            m_st32(m, dst + 0x08u, 0u);
            m_st32(m, dst + 0x0cu, m_r0[3]);
            // Row 1
            m_st32(m, dst + 0x10u, 0u);
            m_st32(m, dst + 0x14u, m_r1[1]);
            m_st32(m, dst + 0x18u, 0u);
            m_st32(m, dst + 0x1cu, m_r1[3]);
            // Row 2 ([0x039d5660])
            m_st64(m, dst + 0x20u, 0ull);
            m_st32(m, dst + 0x28u, 0xbb03126fu);
            m_st32(m, dst + 0x2cu, 0x80000000u);
            // Row 3 ([0x039d5a00])
            m_st64(m, dst + 0x30u, 0ull);
            m_st32(m, dst + 0x38u, 0u);
            m_st32(m, dst + 0x3cu, 0x3f800000u);
            // Copy 48 bytes from [sp+0x40..0x6f] to [dst+0x40..0x6f]
            memcpy(m + dst + 0x40u, m + (uint32_t)sp + 0x40u, 48u);

            if ((m_ld8(m, (uint32_t)x20 + 0x62u) & 2u) != 0u) {
                uint64_t b8  = m_ld64(m, (uint32_t)x20 + 0xa8u);
                uint32_t w10 = m_ld32(m, (uint32_t)b8 + 0x10u);
                uint64_t b9  = b8 + 0xcull;
                uint64_t x11 = (uint64_t)w10 + 4ull;
                uint32_t w12 = m_ld32(m, (uint32_t)(b9 + x11)) + w10;
                int64_t  sb  = (int64_t)(int8_t)m_ld8(m, (uint32_t)(b8 + (uint64_t)w12) + 0x18u);
                x11         += (uint64_t)(sb << 2);
                uint32_t w9  = m_ld32(m, (uint32_t)(b9 + x11)) + w10;
                uint64_t cap = m_ld64(m, (uint32_t)(b8 + (uint64_t)w9) + 0x14u);

                uint32_t f_a = 0u;
                uint64_t p58 = m_ld64(m, (uint32_t)cap + 0x58u);
                if (p58 != 0ull && (m_ld8(m, (uint32_t)p58 + 8u) & 0x20u) != 0u) {
                    f_a = (m_ld8(m, (uint32_t)cap + 0x98u) == 0u) ? 1u : 0u;
                }
                uint32_t f_b = 0u;
                uint64_t p8  = m_ld64(m, (uint32_t)cap + 8u);
                if (p8 != 0ull && (m_ld8(m, (uint32_t)p8 + 4u) & 2u) != 0u) {
                    f_b = (m_ld8(m, (uint32_t)cap + 0x54u) == 0u) ? 1u : 0u;
                }
                if (f_a != 0u || f_b != 0u) {
                    m_st32(m, dst + 0xdcu, 0x3b808081u);
                }
            }
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 83. 0x02935c10: nn::ui2d::Picture::UploadShapeBuffers (94 insns)
void hle_game_02935c10(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint64_t x20      = c->x[1];

    uint64_t gr  = m_ld64(m, (uint32_t)x20 + 0xb8u);
    uint64_t x22 = m_ld64(m, (uint32_t)gr + 0x70u);
    uint64_t x23 = m_ld64(m, (uint32_t)gr + 0x78u);
    uint64_t x21 = m_ld64(m, (uint32_t)x20 + 0xc8u);

    // 1. Vertex buffer upload
    uint64_t vb_sz;
    {
        uint64_t shp = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0xf8u) + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
        vb_sz = m_ld64(m, (uint32_t)shp + 0x30u); // inline 0x02967010 (2i)
#else
        c->x[0] = shp;
        t30_call(c, 0x02967010ull, 0x02935c44ull);
        vb_sz = c->x[0];
#endif
    }
    uint64_t vb_al  = ((x22 + vb_sz) - 1ull) & (uint64_t)(-(int64_t)x22);
    uint64_t vb_off = t30_cb_alloc_bwd(c, x21, vb_al);
    uint32_t f8_vb  = m_ldp32(m, (uint32_t)x19 + 0xf8u);
    m_st64(m, f8_vb + 8u, vb_off);
#ifndef GAME_HOT_HLE_STANDALONE
    t30_rec_add_alloc_ex(m, t30_core_idx3(), x21, f8_vb + 8u, vb_off, vb_al, 1u, 1u);
#endif

    x21 = m_ld64(m, (uint32_t)x20 + 0xc8u);
    uint64_t buf_base = m_ld64(m, (uint32_t)x21 + 0x38u);
    if (buf_base != 0ull) {
        uint64_t dst = buf_base + vb_off;
        uint64_t src, sz;
#ifndef GAME_HOT_HLE_STANDALONE
        uint64_t shp = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0xf8u) + 0x18u);
        src = m_ld64(m, (uint32_t)shp + 0x10u); // inline 0x02966fd0 (2i)
        sz  = m_ld64(m, (uint32_t)shp + 0x30u); // inline 0x02967010 (2i)
        if (sz != 0ull) {
            memcpy(m + (uint32_t)dst, m + (uint32_t)src, (size_t)sz);
        }
#else
        c->x[0] = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0xf8u) + 0x18u);
        t30_call(c, 0x02966fd0ull, 0x02935cacull);
        src = c->x[0];
        c->x[0] = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0xf8u) + 0x18u);
        t30_call(c, 0x02967010ull, 0x02935cbcull);
        sz = c->x[0];
        c->x[0] = dst;
        c->x[1] = src;
        c->x[2] = sz;
        t30_call(c, 0x0320e430ull, 0x02935cccull);
#endif
        x21 = m_ld64(m, (uint32_t)x20 + 0xc8u);
    }

    // 2. Index buffer upload
    uint64_t ib_sz;
    {
        uint64_t shp = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0xf8u) + 0x18u);
#ifndef GAME_HOT_HLE_STANDALONE
        ib_sz = m_ld64(m, (uint32_t)shp + 0x38u); // inline 0x02967020 (2i)
#else
        c->x[0] = shp;
        t30_call(c, 0x02967020ull, 0x02935cdcull);
        ib_sz = c->x[0];
#endif
    }
    uint64_t ib_al  = ((x23 + ib_sz) - 1ull) & (uint64_t)(-(int64_t)x23);
    uint64_t ib_off = t30_cb_alloc_bwd(c, x21, ib_al);
    uint32_t f8_ib  = m_ldp32(m, (uint32_t)x19 + 0xf8u);
    m_st64(m, f8_ib + 0x10u, ib_off);
#ifndef GAME_HOT_HLE_STANDALONE
    t30_rec_add_alloc_ex(m, t30_core_idx3(), x21, f8_ib + 0x10u, ib_off, ib_al, 1u, 1u);
#endif

    uint64_t buf_base2 = m_ld64(m, m_ldp32(m, (uint32_t)x20 + 0xc8u) + 0x38u);
    if (buf_base2 != 0ull) {
        uint64_t dst = buf_base2 + ib_off;
#ifndef GAME_HOT_HLE_STANDALONE
        uint64_t shp = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0xf8u) + 0x18u);
        uint64_t src = m_ld64(m, (uint32_t)shp + 8u);    // inline 0x02966fc0 (2i)
        uint64_t sz  = m_ld64(m, (uint32_t)shp + 0x38u); // inline 0x02967020 (2i)
        if (sz != 0ull) {
            memcpy(m + (uint32_t)dst, m + (uint32_t)src, (size_t)sz);
        }
        c->x[30] = saved_lr;
#else
        c->x[0] = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0xf8u) + 0x18u);
        t30_call(c, 0x02966fc0ull, 0x02935d44ull);
        uint64_t src = c->x[0];
        c->x[0] = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0xf8u) + 0x18u);
        t30_call(c, 0x02967020ull, 0x02935d54ull);
        uint64_t sz = c->x[0];
        c->x[0]  = dst;
        c->x[1]  = src;
        c->x[2]  = sz;
        c->x[30] = saved_lr;
        t30_tailcall(c, 0x0320e430ull);
#endif
        return;
    }

    c->x[30] = saved_lr;
}

// 84. 0x02935d90: nn::ui2d::Picture::SetupDropShadowShader (199 insns)
void hle_game_02935d90(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x70ull;
    c->sp             = sp;

    uint64_t x20 = c->x[0];
    uint64_t x19 = c->x[1];

    c->x[0] = x20;
    c->x[1] = 6ull;
    t30_call_hle(c, hle_game_0292df90, 0x0292df90ull, 0x02935dc0ull);
    uint64_t x21 = c->x[0];

    c->x[0] = x20;
    c->x[1] = 0x12ull;
    t30_call_hle(c, hle_game_0292e210, 0x0292e210ull, 0x02935dd0ull);
    uint64_t x22 = c->x[0];
    if (x22 == 0ull) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint64_t cb_base = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0xc8u) + 0x38u);
    if (cb_base != 0ull) {
        uint64_t x23 = cb_base + (uint64_t)m_ld32(m, (uint32_t)x22 + 8u);
        c->x[0] = x20;
        c->x[1] = x23;
        c->x[2] = x21;
        t30_call(c, 0x029360c0ull, 0x02935dfcull);
        float s8 = t30_u32_to_f32(t30_v_get_u32(c, 0u));

        uint8_t flg4 = m_ld8(m, (uint32_t)x21 + 4u);
        if ((flg4 & 1u) != 0u) {
            m_st32(m, (uint32_t)x23 + 0x60u, m_ld32(m, (uint32_t)x21 + 0x3cu));
            float m_88 = m_ldf32(m, (uint32_t)x20 + 0x88u);
            float m_78 = m_ldf32(m, (uint32_t)x20 + 0x78u);
            float m_94 = m_ldf32(m, (uint32_t)x20 + 0x94u);
            float m_74 = m_ldf32(m, (uint32_t)x20 + 0x74u);
            float m_80 = m_ldf32(m, (uint32_t)x20 + 0x80u);
            float m_90 = m_ldf32(m, (uint32_t)x20 + 0x90u);
            float s0_val;
            if (m_88 == 0.0f && m_78 == 0.0f && m_94 == 0.0f &&
                m_74 == 0.0f && m_80 == 0.0f && m_90 == 0.0f) {
                s0_val = 1000000.0f; // [0x039d648c]
            } else {
                float p3c = m_ldf32(m, (uint32_t)x21 + 0x3cu);
                float c70 = t30_u32_to_f32(0x3f333333u); // 0.7f [0x039d5ed0]
                s0_val    = 1.0f / (c70 / p3c);
            }
            m_stf32(m, (uint32_t)x23 + 0x64u, s0_val);
            m_st32(m,  (uint32_t)x23 + 0x50u, (uint32_t)m_ld8(m, (uint32_t)x21 + 5u));
            const float f255 = 255.0f;
            m_stf32(m, (uint32_t)x23 + 0x70u, m_ldf32(m, (uint32_t)x21 + 0x40u) / f255);
            m_stf32(m, (uint32_t)x23 + 0x74u, m_ldf32(m, (uint32_t)x21 + 0x44u) / f255);
            m_stf32(m, (uint32_t)x23 + 0x78u, m_ldf32(m, (uint32_t)x21 + 0x48u) / f255);
            m_stf32(m, (uint32_t)x23 + 0x7cu, m_ldf32(m, (uint32_t)x21 + 0x4cu) / f255);
        } else {
            m_st32(m, (uint32_t)x23 + 0x7cu, 0u);
        }

        float    s11 = m_ldf32(m, (uint32_t)x21 + 0x60u);
        uint8_t  w8  = m_ld8(m, (uint32_t)x21 + 4u);
        uint32_t w9  = m_ld32(m, (uint32_t)x21 + 0x64u);
        uint32_t w10 = m_ld32(m, (uint32_t)x21 + 0x68u);
        uint32_t w25 = (uint32_t)m_ld8(m, (uint32_t)x21 + 6u);
        uint32_t w24 = (uint32_t)m_ld8(m, (uint32_t)x21 + 7u);
        m_st32(m, (uint32_t)sp + 0x28u, w9);
        m_st32(m, (uint32_t)sp + 0x2cu, w10);

        if ((w8 & 2u) != 0u) {
            const uint32_t f100_bits = 0x42c80000u; // 100.0f [0x039d6408]
            v_set_u32_zero_hi(c, 0u, 0u);
            v_set_u32_zero_hi(c, 1u, f100_bits);
            c->x[0] = sp + 0x2cull;
            t30_call(c, 0x0293f290ull, 0x02935f60ull);

            float v2c = m_ldf32(m, (uint32_t)sp + 0x2cu);
            m_st32(m, (uint32_t)x23 + 0x54u, w25);
            float eps = t30_u32_to_f32(0x3727c5acu); // 1e-5f [0x039d5fe4]
            m_stf32(m, (uint32_t)x23 + 0x80u, (v2c / s8) + eps);

            v_set_u32_zero_hi(c, 0u, 0u);
            v_set_u32_zero_hi(c, 1u, f100_bits);
            c->x[0] = sp + 0x28ull;
            t30_call(c, 0x0293f290ull, 0x02935f8cull);

            float pi_v  = m_ldf32(m, m_ldp32(m, 0x04317890u));
            float deg_v = m_ldf32(m, m_ldp32(m, 0x043178e0u));
            float ang   = s11 * (pi_v / deg_v);
            uint32_t ang_bits = t30_f32_to_u32(ang);

            v_set_u32_zero_hi(c, 0u, ang_bits);
            t30_call(c, 0x0320e590ull, 0x02935fb4ull);
            float trig1 = t30_u32_to_f32(t30_v_get_u32(c, 0u));
            float d28_1 = m_ldf32(m, (uint32_t)sp + 0x28u) / m_ldf32(m, (uint32_t)x20 + 0x50u);
            float p1    = trig1 * d28_1;
            m_stf32(m, (uint32_t)x23 + 0x84u, p1 + p1);

            v_set_u32_zero_hi(c, 0u, ang_bits);
            t30_call(c, 0x0320e580ull, 0x02935fd4ull);
            float trig2 = t30_u32_to_f32(t30_v_get_u32(c, 0u));
            float d28_2 = m_ldf32(m, (uint32_t)sp + 0x28u) / m_ldf32(m, (uint32_t)x20 + 0x54u);
            m_stf32(m, (uint32_t)x23 + 0x88u, (trig2 * d28_2) * -2.0f);

            const float f255 = 255.0f;
            m_st32(m,  (uint32_t)x23 + 0xa0u, 0u);
            m_stf32(m, (uint32_t)x23 + 0x90u, m_ldf32(m, (uint32_t)x21 + 0x50u) / f255);
            m_st32(m,  (uint32_t)x23 + 0xa4u, 0u);
            m_stf32(m, (uint32_t)x23 + 0x94u, m_ldf32(m, (uint32_t)x21 + 0x54u) / f255);
            m_st32(m,  (uint32_t)x23 + 0xa8u, 0u);
            m_stf32(m, (uint32_t)x23 + 0x98u, m_ldf32(m, (uint32_t)x21 + 0x58u) / f255);
            m_st32(m,  (uint32_t)x23 + 0xacu, 0u);
            m_stf32(m, (uint32_t)x23 + 0x9cu, m_ldf32(m, (uint32_t)x21 + 0x5cu) / f255);
            m_st32(m,  (uint32_t)x23 + 0xa0u + (w24 << 2), 0x3f800000u);
            m_st32(m,  (uint32_t)x23 + 0x8cu, 0u);
        } else {
            m_st32(m, (uint32_t)x23 + 0x9cu, 0u);
        }

        if ((m_ld8(m, (uint32_t)x21 + 4u) & 4u) != 0u) {
            m_st32(m,  (uint32_t)x23 + 0x58u, (uint32_t)m_ld8(m, (uint32_t)x21 + 8u));
            const float f255 = 255.0f;
            m_stf32(m, (uint32_t)x23 + 0xb0u, m_ldf32(m, (uint32_t)x21 + 0x6cu) / f255);
            m_stf32(m, (uint32_t)x23 + 0xb4u, m_ldf32(m, (uint32_t)x21 + 0x70u) / f255);
            m_stf32(m, (uint32_t)x23 + 0xb8u, m_ldf32(m, (uint32_t)x21 + 0x74u) / f255);
            m_stf32(m, (uint32_t)x23 + 0xbcu, m_ldf32(m, (uint32_t)x21 + 0x78u) / f255);
        } else {
            m_st32(m, (uint32_t)x23 + 0xbcu, 0u);
        }

        c->x[0] = x20;
        c->x[1] = x23;
        c->x[2] = x21;
        t30_call(c, 0x029365e0ull, 0x02936070ull);
    }

    if ((m_ld8(m, (uint32_t)x21 + 4u) & 0x10u) != 0u) {
        c->x[0] = x20;
        c->x[1] = x19;
        c->x[2] = x21;
        c->x[3] = x22;
        t30_call(c, 0x02936830ull, 0x0293608cull);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

#ifndef GAME_HOT_HLE_STANDALONE
// Wave N A4 + Wave Q5 E2a: Per-core (ZERO __thread, ZERO locks!) static-pane uniform-buffer
// memoization (256 slots/core) shared by nn::ui2d::Picture::Calculate (0x02935620) and
// nn::ui2d::Window::Calculate (0x0294b020). ALWAYS allocates the new frame's ring CB via
// hle_game_0292ca00 first (never reuses stale GPU ring memory!), and memcpy's cached VS/PS CB
// bytes ONLY when EVERY pane/material/transform/alpha/color/UV/SRT/TEV/window input is bit-exact!
#define T30_PIC_CB_SLOTS 256u

typedef struct T30PicCbSig {
    uint64_t win_sig;
    uint32_t heap_epoch;
    uint32_t pane_va;
    uint32_t mat_va;
    uint32_t blob_va;
    uint32_t uv_ptr;
    uint32_t tex0_va;
    uint32_t mat_w10;
    uint32_t mat_w14;
    uint32_t mat_col0;
    uint32_t mat_col1;
    uint32_t pane_w;
    uint32_t pane_h;
    uint32_t vtx_col[4];
    uint32_t srt[15];
    uint32_t uv[24];
    uint32_t ind_mtx[3];
    uint32_t tev_mask;
    uint32_t tcg_sig;
    uint16_t tex0_w;
    uint16_t tex0_h;
    uint16_t mat_h4a_out;
    uint8_t  alpha_out;
    uint8_t  pane_orig;
    uint8_t  uv_cnt;
    uint8_t  n_srt;
    uint8_t  flg48_out;
    uint8_t  flg49;
} T30PicCbSig;

typedef struct T30PicCbCacheEnt {
    T30PicCbSig sig;
    uint8_t     di_tcg[3];
    uint8_t     valid;
    uint8_t     vs_cb[0x230];
    uint8_t     ps_cb[0x90];
} T30PicCbCacheEnt;

static T30PicCbCacheEnt s_t30_pic_cb_cache[3][T30_PIC_CB_SLOTS];

ACNH_ALWAYS_INLINE uint32_t t30_pic_cb_slot(uint32_t pane, uint32_t mat) {
    return ((pane >> 5) ^ (mat >> 5) ^ (mat >> 13)) & (T30_PIC_CB_SLOTS - 1u);
}

static inline bool t30_pic_try_build_sig_ex(const uint8_t *m, uint32_t pane, uint32_t mat,
                                            uint32_t vtx_col_off, uint32_t uv_cnt_off,
                                            uint32_t uv_ptr_off, uint64_t win_sig,
                                            T30PicCbSig *k) {
    if (m_ld64(m, mat + 0x38u) != 0ull) return false;
    if (m_ld64(m, mat + 0x20u) == 0ull) return false;
    uint32_t mat_vt = m_ldp32(m, mat);
    if (mat_vt < GUEST_LO || m_ld64(m, mat_vt + 0x20u) != 0x02929e10ull) return false;

    uint32_t w10   = m_ld32(m, mat + 0x10u);
    uint32_t w14   = m_ld32(m, mat + 0x14u);
    uint8_t  flg49 = m_ld8(m, mat + 0x49u);
    if ((w10 & 0x30000u) != 0u || (w14 & 0xf0000u) != 0u || (flg49 & 0x1au) != 0u) {
        return false;
    }

    uint32_t uv_cnt = (uv_cnt_off != 0u) ? (uint32_t)m_ld8(m, pane + uv_cnt_off) : 0u;
    if (uv_cnt > 3u) return false;

    uint32_t blob = m_ldp32(m, mat + 0x18u);
    uint32_t ntex = w14 & 3u;
    uint32_t nsrt = (w14 >> 2) & 3u;
    uint32_t ntcg = (w14 >> 4) & 3u;
    if (ntex > 3u || nsrt > 3u || ntcg > 3u) return false;
    if ((ntex != 0u || ntcg != 0u) && blob < GUEST_LO) return false;

    uint32_t tex_off = (w10 & 3u) << 4;
    uint32_t tcg_off = ((w10 >> 2) & 3u) * 0x14u + tex_off;

    // Bail out on any indirect/projection texgen (src in 3..7) so 0292a8e0 has zero callbacks
    uint32_t check_g = (ntex > ntcg) ? ntex : ntcg;
    uint32_t tcg_sig = 0x00ffffffu;
    for (uint32_t i = 0u; i < check_g; i++) {
        uint8_t g = m_ld8(m, blob + tcg_off + (i << 4) + 1u);
        if (g >= 3u && g <= 7u) return false;
        if (i < ntcg) {
            tcg_sig = (tcg_sig & ~(0xffu << (i * 8u))) | ((uint32_t)g << (i * 8u));
        }
    }

    uint32_t tex0 = 0u;
    uint16_t tw = 0u, th = 0u;
    if (ntex != 0u) {
        tex0 = m_ldp32(m, blob + 8u);
        if (tex0 != 0u) {
            if (tex0 < GUEST_LO) return false;
            uint32_t tvt = m_ldp32(m, tex0);
            if (tvt < GUEST_LO) return false;
            uint64_t vfn = m_ld64(m, tvt + 0x20u);
            if (vfn == 0x0247c8e0ull) {
                tw = m_ld16(m, tex0 + 0x10u);
                th = m_ld16(m, tex0 + 0x12u);
            } else if (vfn == 0x024a09f0ull) {
                uint32_t res = m_ldp32(m, tex0 + 0x10u);
                if (res < GUEST_LO) return false;
                tw = m_ld16(m, res + 0x24u);
                th = m_ld16(m, res + 0x28u);
            } else if (vfn == 0x0293e1e0ull) {
                tw = 0u;
                th = 0u;
            } else {
                return false;
            }
        }
    }

    uint32_t n_srt = (ntex < nsrt) ? ntex : nsrt;
    for (uint32_t i = 0u; i < n_srt; i++) {
        uint32_t s = blob + tex_off + i * 0x14u;
        k->srt[i * 5u + 0u] = m_ld32(m, s + 0u);
        k->srt[i * 5u + 1u] = m_ld32(m, s + 4u);
        k->srt[i * 5u + 2u] = m_ld32(m, s + 8u);
        k->srt[i * 5u + 3u] = m_ld32(m, s + 12u);
        k->srt[i * 5u + 4u] = m_ld32(m, s + 16u);
    }

    uint32_t uv_ptr = (uv_ptr_off != 0u) ? m_ldp32(m, pane + uv_ptr_off) : 0u;
    if (uv_cnt != 0u && uv_ptr != 0u) {
        if (uv_ptr < GUEST_LO) return false;
        for (uint32_t i = 0u; i < uv_cnt * 8u; i++) {
            k->uv[i] = m_ld32(m, uv_ptr + (i << 2));
        }
    }

    uint32_t tev_mask = 0u;
    uint32_t ind0 = 0u, ind1 = 0u, ind2 = 0u;
    if ((w14 & 0x1c0u) != 0u && ntex >= 2u) {
        uint32_t cnt = (w14 >> 6) & 7u;
        if (cnt != 0u) {
            uint32_t x12 = (((w10 & 3u) << 4) + (w10 & 0x30u)) | ((w10 >> 6) & 8u);
            uint32_t x13 = ((w10 >> 2) & 3u) * 0x14u + ((w10 >> 8) & 0xcu);
            uint32_t off = (((w10 >> 12) & 1u) * 0xcu + x13) + x12;
            uint32_t tev = blob + off;
            if (m_ld8(m, tev + 0x01u) == 1u) tev_mask |= 0x80u;
            if (cnt >= 2u && m_ld8(m, tev + 0x05u) == 1u) tev_mask |= 0x8000u;
            if (cnt >= 3u && m_ld8(m, tev + 0x09u) == 1u) tev_mask |= 0x800000u;
            if (cnt >= 4u && m_ld8(m, tev + 0x0du) == 1u) tev_mask |= 0x80000000u;
            if (cnt >= 5u && m_ld8(m, tev + 0x11u) == 1u) tev_mask = 0xffffffffu;
            if (cnt >= 6u && m_ld8(m, tev + 0x15u) == 1u) tev_mask = 0xffffffffu;
            if (cnt >= 7u && m_ld8(m, tev + 0x19u) == 1u) tev_mask = 0xffffffffu;
        }
        if ((w10 & 0x1000u) != 0u) {
            uint32_t x11 = ((w10 >> 2) & 3u) * 0x14u + ((w10 >> 8) & 0xcu);
            uint32_t x13 = (((w10 & 3u) << 4) + (w10 & 0x30u)) | ((w10 >> 6) & 8u);
            uint32_t ind = blob + x11 + x13;
            ind0 = m_ld32(m, ind + 0u);
            ind1 = m_ld32(m, ind + 4u);
            ind2 = m_ld32(m, ind + 8u);
        }
    }

    k->win_sig     = win_sig;
    k->heap_epoch  = rt_heap_destroy_epoch();
    k->pane_va     = pane;
    k->mat_va      = mat;
    k->blob_va     = blob;
    k->uv_ptr      = uv_ptr;
    k->tex0_va     = tex0;
    k->mat_w10     = w10;
    k->mat_w14     = w14;
    k->mat_col0    = m_ld32(m, mat + 0x08u);
    k->mat_col1    = m_ld32(m, mat + 0x0cu);
    k->pane_w      = m_ld32(m, pane + 0x50u);
    k->pane_h      = m_ld32(m, pane + 0x54u);
    if (vtx_col_off != 0u) {
        k->vtx_col[0] = m_ld32(m, pane + vtx_col_off + 0u);
        k->vtx_col[1] = m_ld32(m, pane + vtx_col_off + 4u);
        k->vtx_col[2] = m_ld32(m, pane + vtx_col_off + 8u);
        k->vtx_col[3] = m_ld32(m, pane + vtx_col_off + 12u);
    } else {
        k->vtx_col[0] = 0u;
        k->vtx_col[1] = 0u;
        k->vtx_col[2] = 0u;
        k->vtx_col[3] = 0u;
    }
    k->ind_mtx[0]  = ind0;
    k->ind_mtx[1]  = ind1;
    k->ind_mtx[2]  = ind2;
    k->tev_mask    = tev_mask;
    k->tcg_sig     = tcg_sig;
    k->tex0_w      = tw;
    k->tex0_h      = th;
    k->mat_h4a_out = m_ld16(m, mat + 0x4au);
    k->alpha_out   = m_ld8(m, pane + 0x5au);
    k->pane_orig   = m_ld8(m, pane + 0x5bu);
    k->uv_cnt      = (uint8_t)uv_cnt;
    k->n_srt       = (uint8_t)n_srt;
    k->flg48_out   = m_ld8(m, mat + 0x48u);
    k->flg49       = flg49;
    return true;
}

static inline bool t30_pic_try_build_sig(const uint8_t *m, uint32_t pane, uint32_t mat,
                                         T30PicCbSig *k) {
    return t30_pic_try_build_sig_ex(m, pane, mat, 0xe0u, 0xf1u, 0xf8u, 0ull, k);
}

static inline uint64_t t30_win_geom_sig(const uint8_t *m, uint32_t p32,
                                        uint8_t win_kind, uint8_t fcnt, uint32_t tag) {
    uint64_t h = 0xcbf29ce484222325ull ^ ((uint64_t)tag << 32) ^
                 ((uint64_t)win_kind << 16) ^ ((uint64_t)fcnt << 8) ^
                 (uint64_t)m_ld8(m, p32 + 0x10au);
    h *= 0x100000001b3ull;
    h ^= (uint64_t)m_ld32(m, p32 + 0xd2u); h *= 0x100000001b3ull;
    h ^= (uint64_t)m_ld32(m, p32 + 0xd6u); h *= 0x100000001b3ull;
    h ^= (uint64_t)m_ld32(m, p32 + 0xdau); h *= 0x100000001b3ull;
    h ^= (uint64_t)m_ld32(m, p32 + 0xdeu); h *= 0x100000001b3ull;
    return (h == 0ull) ? 1ull : h;
}

static inline bool t30_pic_sig_match(const uint8_t *m, uint32_t di,
                                     const T30PicCbCacheEnt *e, const T30PicCbSig *k) {
    const T30PicCbSig *s = &e->sig;
    if (e->valid == 0u ||
        s->heap_epoch  != k->heap_epoch ||
        s->win_sig     != k->win_sig ||
        s->pane_va     != k->pane_va ||
        s->mat_va      != k->mat_va ||
        s->alpha_out   != k->alpha_out ||
        s->blob_va     != k->blob_va ||
        s->uv_ptr      != k->uv_ptr ||
        s->tex0_va     != k->tex0_va ||
        s->mat_w10     != k->mat_w10 ||
        s->mat_w14     != k->mat_w14 ||
        s->mat_col0    != k->mat_col0 ||
        s->mat_col1    != k->mat_col1 ||
        s->pane_w      != k->pane_w ||
        s->pane_h      != k->pane_h ||
        s->vtx_col[0]  != k->vtx_col[0] ||
        s->vtx_col[1]  != k->vtx_col[1] ||
        s->vtx_col[2]  != k->vtx_col[2] ||
        s->vtx_col[3]  != k->vtx_col[3] ||
        s->tev_mask    != k->tev_mask ||
        s->tcg_sig     != k->tcg_sig ||
        s->tex0_w      != k->tex0_w ||
        s->tex0_h      != k->tex0_h ||
        s->mat_h4a_out != k->mat_h4a_out ||
        s->pane_orig   != k->pane_orig ||
        s->uv_cnt      != k->uv_cnt ||
        s->n_srt       != k->n_srt ||
        s->flg48_out   != k->flg48_out ||
        s->flg49       != k->flg49 ||
        s->ind_mtx[0]  != k->ind_mtx[0] ||
        s->ind_mtx[1]  != k->ind_mtx[1] ||
        s->ind_mtx[2]  != k->ind_mtx[2]) {
        return false;
    }
    if (k->n_srt != 0u &&
        memcmp(s->srt, k->srt, (size_t)k->n_srt * 5u * sizeof(uint32_t)) != 0) {
        return false;
    }
    if (k->uv_cnt != 0u && k->uv_ptr != 0u &&
        memcmp(s->uv, k->uv, (size_t)k->uv_cnt * 8u * sizeof(uint32_t)) != 0) {
        return false;
    }
    // Verify live DrawInfo proj mtx ([di+0x10..0x4f]) & view/pane mtx ([di+0x80..0xaf])
    // directly against cached vs_cb[0x00..0x3f] & vs_cb[0x40..0x6f] (100% bit-exact!).
    if (memcmp(m + di + 0x10u, e->vs_cb + 0x00u, 64u) != 0 ||
        memcmp(m + di + 0x80u, e->vs_cb + 0x40u, 48u) != 0) {
        return false;
    }
    return true;
}
#endif

// 85. 0x02935620: nn::ui2d::Picture::Calculate (379 insns)
void hle_game_02935620(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x19 = c->x[0];
    uint64_t x20 = c->x[1];
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q3: Fast hidden-Picture early-out BEFORE hle_game_0292edc0 (100% bit-exact).
    {
        uint32_t p32 = (uint32_t)x19;
        uint8_t  fl  = m_ld8(m, p32 + 0x58u);
        if ((fl & 1u) == 0u &&
            m_ld8(m, (uint32_t)c->x[2] + 0x1du) == 0u &&
            (m_ld8(m, p32 + 0x62u) & 2u) == 0u) {
            if (m_ld64(m, p32 + 0xd8u) == 0ull) {
                if ((c->x[3] & 1ull) != 0ull) fl |= 0x10u;
                m_st8(m, p32 + 0x58u, (uint8_t)(fl & 0x7fu));
                return;
            }
            uint64_t vtb8 = m_ld64(m, m_ldp32(m, p32) + 0xb8u);
            if (vtb8 == 0x0292fdf0ull ||
                (vtb8 == 0x02935270ull && (m_ld8(m, p32 + 0x60u) & 2u) == 0u) ||
                vtb8 == 0x0293cde0ull) {
                if ((c->x[3] & 1ull) != 0ull) fl |= 0x10u;
                m_st8(m, p32 + 0x58u, (uint8_t)(fl & 0x7fu));
                if ((fl & 2u) == 0u) {
                    m_st8(m, p32 + 0x5cu, (uint8_t)(m_ld8(m, p32 + 0x5cu) & 0xefu));
                }
                if (vtb8 != 0x0293cde0ull) {
                    m_st8(m, (uint32_t)x20 + 0x18bu, 0u);
                }
                return;
            }
        }
    }
#endif
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x70ull;
    c->sp             = sp;

    c->x[3] = (uint64_t)((uint32_t)c->x[3] & 1u);
    t30_call_hle(c, hle_game_0292edc0, 0x0292edc0ull, 0x0293564cull);

    if (m_ld64(m, (uint32_t)x19 + 0xd8u) == 0ull) {
        m_st8(m, (uint32_t)x19 + 0x58u, (uint8_t)(m_ld8(m, (uint32_t)x19 + 0x58u) & 0x7fu));
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    t30_call_pane_vtb8(c, x19, x20, 0x02935668ull);

    c->x[0] = x19;
    t30_call_hle(c, hle_game_02930240, 0x02930240ull, 0x02935670ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = m_ld64(m, (uint32_t)x19 + 0xd8u);
    c->x[1] = x20;
    t30_call_hle(c, hle_game_0292ca00, 0x0292ca00ull, 0x02935680ull);

    c->x[0] = m_ld64(m, (uint32_t)x19 + 0xd8u);
    c->x[1] = x20;
    t30_call_hle(c, hle_game_029288f0, 0x029288f0ull, 0x0293568cull);

    uint32_t w26 = m_ld32(m, (uint32_t)x19 + 0x60u);
    if ((w26 & (1u << 18)) != 0u) {
        c->x[0] = x19;
        c->x[1] = 6ull;
        t30_call_hle(c, hle_game_0292df90, 0x0292df90ull, 0x029356a0ull);
        uint64_t x21 = c->x[0];

        c->x[0] = x19;
        c->x[1] = 0x12ull;
        t30_call_hle(c, hle_game_0292e210, 0x0292e210ull, 0x029356b0ull);
        uint64_t x0_ext = c->x[0];
        if (x0_ext != 0ull) {
            uint64_t align = m_ld64(m, m_ldp32(m, (uint32_t)x20 + 0xb8u) + 0x68u);
            uint64_t mask  = (uint64_t)(-(int64_t)align);
            uint64_t sz120 = (align + 0x11full) & mask;
            uint64_t c8    = m_ld64(m, (uint32_t)x20 + 0xc8u);
            uint64_t eo0   = t30_cb_alloc_fwd(c, c8, sz120);
            m_st32(m, (uint32_t)x0_ext + 8u, (uint32_t)eo0);
#ifndef GAME_HOT_HLE_STANDALONE
            t30_rec_add_alloc(m, t30_core_idx3(), c8, (uint32_t)x0_ext + 8u, eo0, sz120, 0u);
#endif

            if ((m_ld8(m, (uint32_t)x21 + 4u) & 0x10u) != 0u) {
                uint64_t sz230 = (align + 0x22full) & mask;
                c8 = m_ld64(m, (uint32_t)x20 + 0xc8u);
                uint64_t eo1 = t30_cb_alloc_fwd(c, c8, sz230);
                m_st32(m, (uint32_t)x0_ext + 0xcu, (uint32_t)eo1);
#ifndef GAME_HOT_HLE_STANDALONE
                t30_rec_add_alloc(m, t30_core_idx3(), c8, (uint32_t)x0_ext + 0xcu, eo1, sz230, 0u);
#endif

                c8 = m_ld64(m, (uint32_t)x20 + 0xc8u);
                uint64_t eo2 = t30_cb_alloc_fwd(c, c8, sz120);
                m_st32(m, (uint32_t)x0_ext + 0x10u, (uint32_t)eo2);
#ifndef GAME_HOT_HLE_STANDALONE
                t30_rec_add_alloc(m, t30_core_idx3(), c8, (uint32_t)x0_ext + 0x10u, eo2, sz120, 0u);
#endif
            }
        }
    }

    uint64_t vtx_cb64 = t30_mat_get_vtx_cb(c, m_ld64(m, (uint32_t)x19 + 0xd8u), x20, 0x029357acull);
    if (vtx_cb64 == 0ull) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }
    uint64_t pix_cb64 = t30_mat_get_pix_cb(c, m_ld64(m, (uint32_t)x19 + 0xd8u), x20, 0x029357bcull);
    if (pix_cb64 == 0ull) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint8_t  shape_type = m_ld8(m, (uint32_t)x19 + 0xf0u);
    uint64_t x21_mat    = m_ld64(m, (uint32_t)x19 + 0xd8u);

#ifndef GAME_HOT_HLE_STANDALONE
    bool pic_memo_eligible = false;
    bool pic_memo_hit      = false;
    T30PicCbCacheEnt *pic_slot = NULL;
    T30PicCbSig       pic_key;
    if (shape_type <= 3u &&
        (w26 & ((1u << 18) | 3u)) == 0u &&
        (m_ld8(m, (uint32_t)x19 + 0x62u) & 2u) == 0u &&
        vtx_cb64 >= GUEST_LO && pix_cb64 >= GUEST_LO &&
        !acnh_render_trace_active()) {
        uint32_t p32  = (uint32_t)x19;
        uint32_t m32  = (uint32_t)x21_mat;
        uint32_t di32 = (uint32_t)x20;
        if (t30_pic_try_build_sig(m, p32, m32, &pic_key)) {
            uint32_t core = t30_core_idx3();
            uint32_t idx  = t30_pic_cb_slot(p32, m32);
            pic_slot = &s_t30_pic_cb_cache[core][idx];
            pic_memo_eligible = true;
            if (t30_pic_sig_match(m, di32, pic_slot, &pic_key)) {
                memcpy(m + (uint32_t)vtx_cb64, pic_slot->vs_cb, 0x230u);
                memcpy(m + (uint32_t)pix_cb64, pic_slot->ps_cb, 0x90u);
                m_st8(m, di32 + 0x18du, (uint8_t)(pic_key.mat_w14 & 3u));
                m_st8(m, di32 + 0x18bu, 1u);
                if ((pic_key.mat_w14 & 0x30u) == 0u) {
                    m_st8(m, di32 + 0x188u, 0xffu);
                } else {
                    m_st8(m, di32 + 0x188u, pic_slot->di_tcg[0]);
                    m_st8(m, di32 + 0x189u, pic_slot->di_tcg[1]);
                    m_st8(m, di32 + 0x18au, pic_slot->di_tcg[2]);
                }
                pic_memo_hit = true;
            }
        }
    }
    if (!pic_memo_hit) {
#endif
    if (shape_type > 3u) {
        uint8_t  w24 = m_ld8(m, (uint32_t)x19 + 0x5au);
        uint64_t x25 = t30_pane_get_ext_data(c, x19, 0x02935a8cull);
        uint32_t cnt = t30_pane_get_ext_cnt(c, x19, 0x02935a98ull);
        m_st16(m, (uint32_t)sp, (uint16_t)cnt);
        c->x[0] = x21_mat;
        c->x[1] = x20;
        c->x[2] = (uint64_t)w24;
        c->x[3] = 2ull;
        c->x[4] = 1ull;
        c->x[5] = x19 + 0x70ull;
        c->x[6] = x19 + 0x50ull;
        c->x[7] = x25;
        t30_call_mat_setup_cb(c, x21_mat, 0x02935ac8ull);

        c->x[0] = x19;
        c->x[1] = x20;
        t30_call_hle(c, hle_game_02935c10, 0x02935c10ull, 0x02935ad4ull);

        uint64_t cb = t30_mat_get_vtx_cb(c, m_ld64(m, (uint32_t)x19 + 0xd8u), x20, 0x02935ae0ull);
        m_stf32(m, (uint32_t)cb + 0x210u, m_ldf32(m, (uint32_t)x19 + 0x50u) * 0.5f);
        m_st64(m,  (uint32_t)cb + 0x218u, 0ull);
        m_stf32(m, (uint32_t)cb + 0x214u, m_ldf32(m, (uint32_t)x19 + 0x54u) * 0.5f);

#ifndef GAME_HOT_HLE_STANDALONE
        // Inline 0x02916e80(x20, cb + 0x40) (10i)
        if (m_ld8(m, (uint32_t)x20 + 0x18bu) == 0u) {
            m_st8(m, (uint32_t)x20 + 0x18bu, 1u);
            memcpy(m + (uint32_t)cb + 0x40u, m + (uint32_t)x20 + 0x80u, 48u);
        }
#else
        c->x[0] = x20;
        c->x[1] = cb + 0x40ull;
        t30_call(c, 0x02916e80ull, 0x02935b0cull);
#endif
    } else {
        int all_ff = ((m_ld8(m, (uint32_t)x21_mat + 0x12u) & 2u) == 0u);
        if (all_ff) {
            uint32_t p32 = (uint32_t)x19;
            if ((m_ld32(m, p32 + 0xe0u) & m_ld32(m, p32 + 0xe4u) &
                 m_ld32(m, p32 + 0xe8u) & m_ld32(m, p32 + 0xecu)) != 0xffffffffu ||
                m_ld8(m, p32 + 0x5au) != 0xffu) {
                all_ff = 0;
            }
        }

        if (all_ff) {
            uint64_t x24 = t30_pane_get_ext_data(c, x19, 0x02935b80ull);
            uint32_t cnt = t30_pane_get_ext_cnt(c, x19, 0x02935b8cull);
            m_st16(m, (uint32_t)sp, (uint16_t)cnt);
            c->x[0] = x21_mat;
            c->x[1] = x20;
            c->x[2] = 0xffull;
            c->x[3] = 1ull;
            c->x[4] = 1ull;
            c->x[5] = x19 + 0x70ull;
            c->x[6] = x19 + 0x50ull;
            c->x[7] = x24;
            t30_call_mat_setup_cb(c, x21_mat, 0x02935bbcull);
        } else {
            uint8_t  w24 = m_ld8(m, (uint32_t)x19 + 0x5au);
            uint64_t x25 = t30_pane_get_ext_data(c, x19, 0x029358b8ull);
            uint32_t cnt = t30_pane_get_ext_cnt(c, x19, 0x029358c4ull);
            m_st16(m, (uint32_t)sp, (uint16_t)cnt);
            c->x[0] = x21_mat;
            c->x[1] = x20;
            c->x[2] = (uint64_t)w24;
            c->x[3] = 0ull;
            c->x[4] = 1ull;
            c->x[5] = x19 + 0x70ull;
            c->x[6] = x19 + 0x50ull;
            c->x[7] = x25;
            t30_call_mat_setup_cb(c, x21_mat, 0x029358f4ull);

            uint64_t cb = t30_mat_get_vtx_cb(c, m_ld64(m, (uint32_t)x19 + 0xd8u), x20, 0x02935900ull);
            for (uint32_t k = 0u; k < 16u; k++) {
                m_stf32(m, (uint32_t)cb + 0x1d0u + (k << 2), (float)m_ld8(m, (uint32_t)x19 + 0xe0u + k));
            }
        }

        if ((m_ld8(m, (uint32_t)x19 + 0x60u) & 3u) != 0u) {
            c->x[0] = x19;
            c->x[1] = 0ull;
            t30_call_hle(c, hle_game_0292df90, 0x0292df90ull, 0x029359d8ull);
            uint64_t x21 = c->x[0];
            if (x21 == 0ull) {
                c->x[0] = x19;
                c->x[1] = 1ull;
                t30_call_hle(c, hle_game_0292df90, 0x0292df90ull, 0x029359ecull);
                x21 = c->x[0];
            }
            float vx, vy;
#ifndef GAME_HOT_HLE_STANDALONE
            t30_pane_get_vtx_pos_inline(m, (uint32_t)x19, &vx, &vy);
#else
            c->x[0] = x19;
            t30_call(c, 0x0292e990ull, 0x029359f8ull);
            vx = t30_u32_to_f32(t30_v_get_u32(c, 0u));
            vy = t30_u32_to_f32(t30_v_get_u32(c, 1u));
#endif
            float pw = m_ldf32(m, (uint32_t)x19 + 0x50u);
            float ph = m_ldf32(m, (uint32_t)x19 + 0x54u);
            m_stf32(m, (uint32_t)sp + 0x18u, vx + (m_ldf32(m, (uint32_t)x21 + 0x0cu) * pw));
            m_stf32(m, (uint32_t)sp + 0x1cu, vy - (m_ldf32(m, (uint32_t)x21 + 0x10u) * ph));
            m_stf32(m, (uint32_t)sp + 0x10u, m_ldf32(m, (uint32_t)x21 + 0x04u) * pw);
            m_stf32(m, (uint32_t)sp + 0x14u, m_ldf32(m, (uint32_t)x21 + 0x08u) * ph);

            uint64_t cb = t30_mat_get_vtx_cb(c, m_ld64(m, (uint32_t)x19 + 0xd8u), x20, 0x02935a50ull);
            c->x[0] = x20;
            c->x[1] = cb;
            c->x[2] = sp + 0x18ull;
            c->x[3] = sp + 0x10ull;
            c->x[4] = (uint64_t)m_ld8(m, (uint32_t)x19 + 0xf1u);
            c->x[5] = m_ld64(m, (uint32_t)x19 + 0xf8u);
            t30_call_hle(c, hle_game_029165e0, 0x029165e0ull, 0x02935a6cull);
        } else {
            uint64_t cb = t30_mat_get_vtx_cb(c, m_ld64(m, (uint32_t)x19 + 0xd8u), x20, 0x02935bd4ull);
            float vx, vy;
#ifndef GAME_HOT_HLE_STANDALONE
            t30_pane_get_vtx_pos_inline(m, (uint32_t)x19, &vx, &vy);
#else
            c->x[0] = x19;
            t30_call(c, 0x0292e990ull, 0x02935be0ull);
            vx = t30_u32_to_f32(t30_v_get_u32(c, 0u));
            vy = t30_u32_to_f32(t30_v_get_u32(c, 1u));
#endif
            m_stf32(m, (uint32_t)sp + 0x18u, vx);
            m_stf32(m, (uint32_t)sp + 0x1cu, vy);
            c->x[0] = x20;
            c->x[1] = cb;
            c->x[2] = sp + 0x18ull;
            c->x[3] = x19 + 0x50ull;
            c->x[4] = (uint64_t)m_ld8(m, (uint32_t)x19 + 0xf1u);
            c->x[5] = m_ld64(m, (uint32_t)x19 + 0xf8u);
            t30_call_hle(c, hle_game_029165e0, 0x029165e0ull, 0x02935c00ull);
        }
    }
#ifndef GAME_HOT_HLE_STANDALONE
    }
    if (pic_memo_eligible && !pic_memo_hit && pic_slot != NULL) {
        uint32_t m32  = (uint32_t)x21_mat;
        uint32_t di32 = (uint32_t)x20;
        pic_key.flg48_out   = m_ld8(m, m32 + 0x48u);
        pic_key.mat_h4a_out = m_ld16(m, m32 + 0x4au);
        pic_slot->sig       = pic_key;
        pic_slot->di_tcg[0] = m_ld8(m, di32 + 0x188u);
        pic_slot->di_tcg[1] = m_ld8(m, di32 + 0x189u);
        pic_slot->di_tcg[2] = m_ld8(m, di32 + 0x18au);
        memcpy(pic_slot->vs_cb, m + (uint32_t)vtx_cb64, 0x230u);
        memcpy(pic_slot->ps_cb, m + (uint32_t)pix_cb64, 0x90u);
        pic_slot->valid     = 1u;
    }
#endif

    if ((m_ld8(m, (uint32_t)x19 + 0x62u) & 2u) != 0u) {
        c->x[0] = x19;
        c->x[1] = x20;
        t30_call_hle(c, hle_game_02930430, 0x02930430ull, 0x02935b20ull);
    }

    if ((w26 & (1u << 18)) != 0u) {
        c->x[0] = x19;
        c->x[1] = x20;
        t30_call_hle(c, hle_game_02935d90, 0x02935d90ull, 0x02935b64ull);
    }

    uint64_t hook_fn = m_ld64(m, (uint32_t)x20 + 0x168u);
    if (hook_fn != 0ull) {
        c->x[0] = x20;
        c->x[1] = x19;
        c->x[2] = m_ld64(m, (uint32_t)x20 + 0x170u);
        t30_call(c, hook_fn, 0x02935b3cull);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 86. 0x0294b020: nn::ui2d::Window::Calculate (185 insns, COLD)
void hle_game_0294b020(Cpu *c) {
    uint8_t *m   = c->mem;
    uint64_t x20 = c->x[0];
    uint64_t x19 = c->x[1];
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q3: Fast hidden-Window early-out BEFORE hle_game_0292edc0 (100% bit-exact).
    {
        uint32_t p32 = (uint32_t)x20;
        uint8_t  fl  = m_ld8(m, p32 + 0x58u);
        if ((fl & 1u) == 0u &&
            m_ld8(m, (uint32_t)c->x[2] + 0x1du) == 0u &&
            (m_ld8(m, p32 + 0x62u) & 2u) == 0u) {
            uint64_t vtb8 = m_ld64(m, m_ldp32(m, p32) + 0xb8u);
            if (vtb8 == 0x0292fdf0ull || vtb8 == 0x0293cde0ull) {
                if ((c->x[3] & 1ull) != 0ull) fl |= 0x10u;
                m_st8(m, p32 + 0x58u, (uint8_t)(fl & 0x7fu));
                if ((fl & 2u) == 0u) {
                    m_st8(m, p32 + 0x5cu, (uint8_t)(m_ld8(m, p32 + 0x5cu) & 0xefu));
                }
                if (vtb8 != 0x0293cde0ull) {
                    m_st8(m, (uint32_t)x19 + 0x18bu, 0u);
                }
                return;
            }
        }
    }
#endif
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xa0ull;
    c->sp             = sp;

    c->x[3] = (uint64_t)((uint32_t)c->x[3] & 1u);
    t30_call_hle(c, hle_game_0292edc0, 0x0292edc0ull, 0x0294b044ull);

    t30_call_pane_vtb8(c, x20, x19, 0x0294b058ull);

    c->x[0] = x20;
    t30_call_hle(c, hle_game_02930240, 0x02930240ull, 0x0294b060ull);
    if ((c->x[0] & 1ull) != 0ull) {
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    c->x[0] = m_ld64(m, (uint32_t)x20 + 0x118u);
    c->x[1] = x19;
    t30_call_hle(c, hle_game_0292ca00, 0x0292ca00ull, 0x0294b070ull);

    c->x[0] = m_ld64(m, (uint32_t)x20 + 0x118u);
    c->x[1] = x19;
    t30_call_hle(c, hle_game_029288f0, 0x029288f0ull, 0x0294b07cull);

    if ((int8_t)m_ld8(m, (uint32_t)x20 + 0x109u) >= 1) {
        int64_t  x21 = 0;
        uint64_t x22 = 8ull;
        for (;;) {
            uint64_t arr = m_ld64(m, (uint32_t)x20 + 0x110u);
            c->x[0] = m_ld64(m, (uint32_t)(arr + x22));
            c->x[1] = x19;
            t30_call_hle(c, hle_game_0292ca00, 0x0292ca00ull, 0x0294b0a0ull);

            arr = m_ld64(m, (uint32_t)x20 + 0x110u);
            c->x[0] = m_ld64(m, (uint32_t)(arr + x22));
            c->x[1] = x19;
            t30_call_hle(c, hle_game_029288f0, 0x029288f0ull, 0x0294b0b0ull);

            x21 += 1;
            x22 += 0x10ull;
            if (x21 >= (int64_t)(int8_t)m_ld8(m, (uint32_t)x20 + 0x109u)) {
                break;
            }
        }
    }

    if (t30_mat_get_vtx_cb(c, m_ld64(m, (uint32_t)x20 + 0x118u), x19, 0x0294b0d0ull) == 0ull ||
        t30_mat_get_pix_cb(c, m_ld64(m, (uint32_t)x20 + 0x118u), x19, 0x0294b0e0ull) == 0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
        t30_rec_abort(t30_core_idx3());
#endif
        uint64_t c8  = m_ld64(m, (uint32_t)x19 + 0xc8u);
        uint32_t w12 = m_ld32(m, (uint32_t)c8);
        if ((w12 & 2u) != 0u && m_ld8(m, (uint32_t)x20 + 0x109u) == 1u) {
            int64_t kind = (int64_t)(int8_t)m_ld8(m, (uint32_t)x20 + 0x108u);
            if ((uint64_t)kind <= 2ull) {
                static const uint32_t k_cnt[3] = { 3u, 1u, 1u }; // [0x03a3bff0]
                uint32_t n_alloc = k_cnt[kind];
                uint64_t align   = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0xb8u) + 0x68u);
                uint64_t sz230   = (align + 0x22full) & (uint64_t)(-(int64_t)align);
                for (uint32_t k = 0u; k < n_alloc; k++) {
                    c8 = m_ld64(m, (uint32_t)x19 + 0xc8u);
                    (void)t30_cb_alloc_fwd(c, c8, sz230);
                }
            }
        }
        c->sp    = saved_sp;
        c->x[30] = saved_lr;
        return;
    }

    uint8_t win_kind = m_ld8(m, (uint32_t)x20 + 0x108u);
#ifndef GAME_HOT_HLE_STANDALONE
    // Wave Q5 E2a: Share s_t30_pic_cb_cache[3][256] with nn::ui2d::Window::Calculate (0x0294b020)
    // for all zero-extra-CB-alloc Window configurations (fcnt in {0, 2, 4, 8}; fcnt == 1 shares
    // its content CB cache inside CalculateAround/CalculateHorizontal below!).
    bool     win_memo_elig = false;
    bool     win_memo_hit  = false;
    uint32_t win_nmats     = 0u;
    uint32_t win_mats[9];
    uint32_t win_vcbs[9];
    uint32_t win_pcbs[9];
    uint64_t win_sigs[9];
    T30PicCbCacheEnt *win_slots[9];
    uint8_t  win_is_content[9];
    {
        uint32_t p32  = (uint32_t)x20;
        uint32_t di32 = (uint32_t)x19;
        int8_t   fcnt = (int8_t)m_ld8(m, p32 + 0x109u);
        bool fcnt_ok  = (fcnt == 0) ||
                        (win_kind == 0u && (fcnt == 4 || fcnt == 8)) ||
                        ((win_kind == 1u || win_kind == 2u) && fcnt == 2);
        if (win_kind <= 2u && fcnt_ok &&
            (m_ld8(m, p32 + 0x62u) & 2u) == 0u &&
            m_ld32(m, p32 + 0x60u) == 0u &&
            !acnh_render_trace_active()) {
            uint32_t core = t30_core_idx3();
            uint32_t arr  = (fcnt > 0) ? m_ldp32(m, p32 + 0x110u) : 0u;
            bool ok = (fcnt == 0 || arr >= (uint32_t)GUEST_LO);
            T30PicCbSig wk;
            bool all_hit = true;
            for (int32_t fi = 0; fi < (int32_t)fcnt && ok; fi++) {
                uint32_t fm = m_ldp32(m, arr + ((uint32_t)fi << 4) + 8u);
                if (fm < (uint32_t)GUEST_LO || (m_ld32(m, fm + 0x14u) & 3u) == 0u) {
                    ok = false;
                    break;
                }
                uint64_t vcb = t30_mat_get_vtx_cb(c, (uint64_t)fm, x19, 0x0294b100ull);
                uint64_t pcb = t30_mat_get_pix_cb(c, (uint64_t)fm, x19, 0x0294b100ull);
                if (vcb < GUEST_LO || pcb < GUEST_LO) {
                    ok = false;
                    break;
                }
                uint32_t flip_tag = 0x100u | ((uint32_t)fi << 16) | (uint32_t)m_ld8(m, arr + ((uint32_t)fi << 4));
                uint64_t wsig     = t30_win_geom_sig(m, p32, win_kind, (uint8_t)fcnt, flip_tag);
                if (!t30_pic_try_build_sig_ex(m, p32, fm, 0u, 0u, 0u, wsig, &wk)) {
                    ok = false;
                    break;
                }
                T30PicCbCacheEnt *sl = &s_t30_pic_cb_cache[core][t30_pic_cb_slot(p32, fm)];
                win_mats[win_nmats]       = fm;
                win_vcbs[win_nmats]       = (uint32_t)vcb;
                win_pcbs[win_nmats]       = (uint32_t)pcb;
                win_sigs[win_nmats]       = wsig;
                win_slots[win_nmats]      = sl;
                win_is_content[win_nmats] = 0u;
                if (all_hit && !t30_pic_sig_match(m, di32, sl, &wk)) {
                    all_hit = false;
                }
                win_nmats++;
            }
            if (ok && win_kind <= 1u && (m_ld8(m, p32 + 0x10au) & 4u) == 0u) {
                uint32_t cm  = m_ldp32(m, p32 + 0x118u);
                uint64_t vcb = t30_mat_get_vtx_cb(c, (uint64_t)cm, x19, 0x0294b100ull);
                uint64_t pcb = t30_mat_get_pix_cb(c, (uint64_t)cm, x19, 0x0294b100ull);
                uint64_t wsig = t30_win_geom_sig(m, p32, win_kind, (uint8_t)fcnt, 0x200u);
                if (cm < (uint32_t)GUEST_LO || vcb < GUEST_LO || pcb < GUEST_LO ||
                    !t30_pic_try_build_sig_ex(m, p32, cm, 0xe8u, 0xf9u, 0x100u, wsig, &wk)) {
                    ok = false;
                } else {
                    T30PicCbCacheEnt *sl = &s_t30_pic_cb_cache[core][t30_pic_cb_slot(p32, cm)];
                    win_mats[win_nmats]       = cm;
                    win_vcbs[win_nmats]       = (uint32_t)vcb;
                    win_pcbs[win_nmats]       = (uint32_t)pcb;
                    win_sigs[win_nmats]       = wsig;
                    win_slots[win_nmats]      = sl;
                    win_is_content[win_nmats] = 1u;
                    if (all_hit && !t30_pic_sig_match(m, di32, sl, &wk)) {
                        all_hit = false;
                    }
                    win_nmats++;
                }
            }
            if (ok && win_nmats != 0u) {
                win_memo_elig = true;
                if (all_hit) {
                    if (win_kind == 1u || win_kind == 2u) {
                        m_stf32(m, p32 + 0x54u, (float)m_ld16(m, p32 + 0xdeu));
                        m_st8(m,   p32 + 0x58u, (uint8_t)(m_ld8(m, p32 + 0x58u) | 0x10u));
                    }
                    for (uint32_t mi = 0u; mi < win_nmats; mi++) {
                        const T30PicCbCacheEnt *sl = win_slots[mi];
                        memcpy(m + win_vcbs[mi], sl->vs_cb, 0x230u);
                        memcpy(m + win_pcbs[mi], sl->ps_cb, 0x90u);
                    }
                    const T30PicCbCacheEnt *last_sl = win_slots[win_nmats - 1u];
                    m_st8(m, di32 + 0x18du, (uint8_t)(last_sl->sig.mat_w14 & 3u));
                    m_st8(m, di32 + 0x18bu, 1u);
                    if ((last_sl->sig.mat_w14 & 0x30u) == 0u) {
                        m_st8(m, di32 + 0x188u, 0xffu);
                    } else {
                        m_st8(m, di32 + 0x188u, last_sl->di_tcg[0]);
                        m_st8(m, di32 + 0x189u, last_sl->di_tcg[1]);
                        m_st8(m, di32 + 0x18au, last_sl->di_tcg[2]);
                    }
                    win_memo_hit = true;
                }
            }
        }
    }
    if (!win_memo_hit) {
#endif
    if (win_kind == 0u) {
        c->x[0] = x20;
        c->x[1] = x19;
        t30_call_hle(c, hle_game_0294b310, 0x0294b310ull, 0x0294b108ull);
    } else if (win_kind == 1u) {
        c->x[0] = x20;
        c->x[1] = x19;
        t30_call_hle(c, hle_game_0294b6e0, 0x0294b6e0ull, 0x0294b2d0ull);
    } else if (win_kind == 2u) {
        c->x[0] = x20;
        c->x[1] = x19;
        t30_call_hle(c, hle_game_0294ba20, 0x0294ba20ull, 0x0294b2b8ull);
    }
#ifndef GAME_HOT_HLE_STANDALONE
    }
    if (win_memo_elig && !win_memo_hit) {
        uint32_t p32  = (uint32_t)x20;
        uint32_t di32 = (uint32_t)x19;
        T30PicCbSig wk;
        for (uint32_t mi = 0u; mi < win_nmats; mi++) {
            uint32_t fm = win_mats[mi];
            uint32_t vc = win_is_content[mi] ? 0xe8u : 0u;
            uint32_t uc = win_is_content[mi] ? 0xf9u : 0u;
            uint32_t up = win_is_content[mi] ? 0x100u : 0u;
            if (t30_pic_try_build_sig_ex(m, p32, fm, vc, uc, up, win_sigs[mi], &wk)) {
                T30PicCbCacheEnt *sl = win_slots[mi];
                wk.flg48_out   = m_ld8(m, fm + 0x48u);
                wk.mat_h4a_out = m_ld16(m, fm + 0x4au);
                sl->sig        = wk;
                sl->di_tcg[0]  = m_ld8(m, di32 + 0x188u);
                sl->di_tcg[1]  = m_ld8(m, di32 + 0x189u);
                sl->di_tcg[2]  = m_ld8(m, di32 + 0x18au);
                memcpy(sl->vs_cb, m + win_vcbs[mi], 0x230u);
                memcpy(sl->ps_cb, m + win_pcbs[mi], 0x90u);
                sl->valid = 1u;
            }
        }
    }
#endif

    if ((m_ld8(m, (uint32_t)x20 + 0x62u) & 2u) != 0u) {
        c->x[0] = x20;
        c->x[1] = x19;
        t30_call_hle(c, hle_game_02930430, 0x02930430ull, 0x0294b11cull);

        c->x[0] = x20;
        c->x[1] = sp + 0x30ull;
        t30_call_hle(c, hle_game_02930350, 0x02930350ull, 0x0294b128ull);

        static const uint32_t k_id3[12] = {
            0x3f800000u, 0u, 0u, 0u,
            0u, 0x3f800000u, 0u, 0u,
            0u, 0u, 0x3f800000u, 0u,
        };
        if ((int8_t)m_ld8(m, (uint32_t)x20 + 0x109u) >= 1) {
            int64_t  x21 = 0;
            uint64_t x22 = 8ull;
            for (;;) {
                uint64_t mat = m_ld64(m, (uint32_t)(m_ld64(m, (uint32_t)x20 + 0x110u) + x22));
                uint64_t cb  = t30_mat_get_vtx_cb(c, mat, x19, 0x0294b170ull);
                memcpy(m + (uint32_t)cb, m + (uint32_t)sp + 0x30u, 64u);
                for (uint32_t j = 0u; j < 12u; j++) {
                    m_st32(m, (uint32_t)cb + 0x40u + (j << 2), k_id3[j]);
                }
                x21 += 1;
                x22 += 0x10ull;
                if (x21 >= (int64_t)(int8_t)m_ld8(m, (uint32_t)x20 + 0x109u)) {
                    break;
                }
            }
        }

        uint32_t cnt128 = m_ld32(m, (uint32_t)x20 + 0x128u);
        for (uint32_t i = 0u; i < cnt128; i++) {
            uint64_t base  = m_ld64(m, m_ldp32(m, (uint32_t)x19 + 0xc8u) + 0x38u);
            uint64_t arr   = m_ld64(m, (uint32_t)x20 + 0x120u);
            uint64_t dst64 = base + (uint64_t)m_ld32(m, (uint32_t)arr + (i << 2));
            memcpy(m + (uint32_t)dst64, m + (uint32_t)sp + 0x30u, 64u);
            for (uint32_t j = 0u; j < 12u; j++) {
                m_st32(m, (uint32_t)dst64 + 0x40u + (j << 2), k_id3[j]);
            }
            cnt128 = m_ld32(m, (uint32_t)x20 + 0x128u);
        }
    }

    uint64_t hook_fn = m_ld64(m, (uint32_t)x19 + 0x168u);
    if (hook_fn != 0ull) {
        c->x[0] = x19;
        c->x[1] = x20;
        c->x[2] = m_ld64(m, (uint32_t)x19 + 0x170u);
        t30_call(c, hook_fn, 0x0294b2f0ull);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 87. 0x0294b310: nn::ui2d::Window::CalculateAround (243 insns, COLD)
void hle_game_0294b310(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x90ull;
    c->sp             = sp;

    uint64_t x20 = c->x[0];
    uint64_t x19 = c->x[1];

    float s8  = (float)m_ld16(m, (uint32_t)x20 + 0xdau);
    float s9  = (float)m_ld16(m, (uint32_t)x20 + 0xdcu);
    float s10 = (float)m_ld16(m, (uint32_t)x20 + 0xdeu);
    float s11 = (float)m_ld16(m, (uint32_t)x20 + 0xe0u);
    m_stf32(m, (uint32_t)sp + 0x10u, s8);
    m_stf32(m, (uint32_t)sp + 0x14u, s9);
    m_stf32(m, (uint32_t)sp + 0x18u, s10);
    m_stf32(m, (uint32_t)sp + 0x1cu, s11);

    float vx, vy;
#ifndef GAME_HOT_HLE_STANDALONE
    t30_pane_get_vtx_pos_inline(m, (uint32_t)x20, &vx, &vy);
#else
    c->x[0] = x20;
    t30_call(c, 0x0292e990ull, 0x0294b368ull);
    vx = t30_u32_to_f32(t30_v_get_u32(c, 0u));
    vy = t30_u32_to_f32(t30_v_get_u32(c, 1u));
#endif
    uint64_t pos_slot = sp + 0x48ull; // x29 - 0x38 = sp + 0x80 - 0x38 = sp + 0x48
    m_stf32(m, (uint32_t)pos_slot,      vx);
    m_stf32(m, (uint32_t)pos_slot + 4u, vy);

    int8_t fcnt = (int8_t)m_ld8(m, (uint32_t)x20 + 0x109u);
    if (fcnt == 1 || fcnt == 4 || fcnt == 8) {
        c->x[0] = x20;
        c->x[1] = x19;
        c->x[2] = pos_slot;
        c->x[3] = m_ld64(m, (uint32_t)x20 + 0x110u);
        c->x[4] = sp + 0x10ull;
        c->x[5] = (uint64_t)m_ld8(m, (uint32_t)x20 + 0x5au);
        if (fcnt == 1) {
            t30_call(c, 0x0294bf10ull, 0x0294b3a4ull);
        } else if (fcnt == 4) {
            t30_call(c, 0x0294c530ull, 0x0294b51cull);
        } else {
            t30_call(c, 0x0294c9d0ull, 0x0294b544ull);
        }
    }

    if ((m_ld8(m, (uint32_t)x20 + 0x10au) & 4u) == 0u) {
        uint64_t x21_mat = m_ld64(m, (uint32_t)x20 + 0x118u);
        int all_ff = ((m_ld8(m, (uint32_t)x21_mat + 0x12u) & 2u) == 0u);
        if (all_ff) {
            for (uint32_t k = 0u; k < 16u; k++) {
                if (m_ld8(m, (uint32_t)x20 + 0xe8u + k) != 0xffu) {
                    all_ff = 0;
                    break;
                }
            }
            if (all_ff && m_ld8(m, (uint32_t)x20 + 0x5au) != 0xffu) {
                all_ff = 0;
            }
        }

        uint32_t w21_flag;
        if (all_ff) {
            uint64_t x24 = t30_pane_get_ext_data(c, x20, 0x0294b698ull);
            uint32_t cnt = t30_pane_get_ext_cnt(c, x20, 0x0294b6a4ull);
            m_st16(m, (uint32_t)sp, (uint16_t)cnt);
            c->x[0] = x21_mat;
            c->x[1] = x19;
            c->x[2] = 0xffull;
            c->x[3] = 1ull;
            c->x[4] = 1ull;
            c->x[5] = x20 + 0x70ull;
            c->x[6] = x20 + 0x50ull;
            c->x[7] = x24;
            t30_call_mat_setup_cb(c, x21_mat, 0x0294b6d4ull);
            w21_flag = 0u;
        } else {
            uint8_t  w24 = m_ld8(m, (uint32_t)x20 + 0x5au);
            uint64_t x25 = t30_pane_get_ext_data(c, x20, 0x0294b498ull);
            uint32_t cnt = t30_pane_get_ext_cnt(c, x20, 0x0294b4a4ull);
            m_st16(m, (uint32_t)sp, (uint16_t)cnt);
            c->x[0] = x21_mat;
            c->x[1] = x19;
            c->x[2] = (uint64_t)w24;
            c->x[3] = 0ull;
            c->x[4] = 1ull;
            c->x[5] = x20 + 0x70ull;
            c->x[6] = x20 + 0x50ull;
            c->x[7] = x25;
            t30_call_mat_setup_cb(c, x21_mat, 0x0294b4d4ull);

            uint8_t  f10a = m_ld8(m, (uint32_t)x20 + 0x10au);
            uint64_t cb   = t30_mat_get_vtx_cb(c, m_ld64(m, (uint32_t)x20 + 0x118u), x19, 0x0294b4e4ull);
            if ((f10a & 1u) != 0u) {
                m_st32(m,  (uint32_t)cb + 0x1b0u, m_ld32(m, (uint32_t)x20 + 0x50u));
                m_st32(m,  (uint32_t)cb + 0x1b4u, m_ld32(m, (uint32_t)x20 + 0x54u));
                m_stf32(m, (uint32_t)cb + 0x1a0u, s8);
                m_stf32(m, (uint32_t)cb + 0x1a4u, s9);
                m_stf32(m, (uint32_t)cb + 0x1a8u, s10);
                m_stf32(m, (uint32_t)cb + 0x1acu, s11);
                cb       = t30_mat_get_vtx_cb(c, m_ld64(m, (uint32_t)x20 + 0x118u), x19, 0x0294b57cull);
                w21_flag = 0xd00u;
            } else {
                w21_flag = 0u;
            }
            for (uint32_t k = 0u; k < 16u; k++) {
                m_stf32(m, (uint32_t)cb + 0x1d0u + (k << 2), (float)m_ld8(m, (uint32_t)x20 + 0xe8u + k));
            }
        }

        uint64_t cb2 = t30_mat_get_vtx_cb(c, m_ld64(m, (uint32_t)x20 + 0x118u), x19, 0x0294b64cull);
        m_st32(m, (uint32_t)cb2 + 0x22cu, w21_flag);

        c->x[0] = x20;
        c->x[1] = x19;
        c->x[2] = pos_slot;
        c->x[3] = sp + 0x10ull;
        t30_call(c, 0x0294cea0ull, 0x0294b664ull);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 88. 0x0294b6e0: nn::ui2d::Window::CalculateHorizontal (208 insns, COLD)
void hle_game_0294b6e0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x80ull;
    c->sp             = sp;

    uint64_t x20 = c->x[0];
    uint64_t x19 = c->x[1];

    float s8 = (float)m_ld16(m, (uint32_t)x20 + 0xdau);
    float s9 = (float)m_ld16(m, (uint32_t)x20 + 0xdcu);
    m_st64(m,  (uint32_t)sp + 0x18u, 0ull);
    m_stf32(m, (uint32_t)sp + 0x10u, s8);
    m_stf32(m, (uint32_t)sp + 0x14u, s9);

    float h_de = (float)m_ld16(m, (uint32_t)x20 + 0xdeu);
    m_stf32(m, (uint32_t)x20 + 0x54u, h_de);
    m_st8(m,   (uint32_t)x20 + 0x58u, (uint8_t)(m_ld8(m, (uint32_t)x20 + 0x58u) | 0x10u));

    float vx, vy;
#ifndef GAME_HOT_HLE_STANDALONE
    t30_pane_get_vtx_pos_inline(m, (uint32_t)x20, &vx, &vy);
#else
    c->x[0] = x20;
    t30_call(c, 0x0292e990ull, 0x0294b73cull);
    vx = t30_u32_to_f32(t30_v_get_u32(c, 0u));
    vy = t30_u32_to_f32(t30_v_get_u32(c, 1u));
#endif
    m_stf32(m, (uint32_t)sp + 0x08u, vx);
    m_stf32(m, (uint32_t)sp + 0x0cu, vy);

    int8_t fcnt = (int8_t)m_ld8(m, (uint32_t)x20 + 0x109u);
    if (fcnt == 1 || fcnt == 2) {
        c->x[0] = x20;
        c->x[1] = x19;
        c->x[2] = sp + 0x08ull;
        c->x[3] = m_ld64(m, (uint32_t)x20 + 0x110u);
        c->x[4] = sp + 0x10ull;
        c->x[5] = (uint64_t)m_ld8(m, (uint32_t)x20 + 0x5au);
        if (fcnt == 1) {
            t30_call(c, 0x0294cfa0ull, 0x0294b770ull);
        } else {
            t30_call(c, 0x0294d3d0ull, 0x0294b9e8ull);
        }
    }

    if ((m_ld8(m, (uint32_t)x20 + 0x10au) & 4u) == 0u) {
        uint64_t x22_mat = m_ld64(m, (uint32_t)x20 + 0x118u);
        uint32_t has_col = ((m_ld8(m, (uint32_t)x22_mat + 0x12u) & 2u) != 0u) ? 1u : 0u;
        if (has_col == 0u) {
            uint32_t p32 = (uint32_t)x20;
            if ((m_ld32(m, p32 + 0xe8u) & m_ld32(m, p32 + 0xecu) &
                 m_ld32(m, p32 + 0xf0u) & m_ld32(m, p32 + 0xf4u)) != 0xffffffffu ||
                m_ld8(m, p32 + 0x5au) != 0xffu) {
                has_col = 1u;
            }
        }
        uint32_t w23 = has_col ^ 1u;
        uint8_t  w25 = m_ld8(m, (uint32_t)x20 + 0x5au);
        uint64_t x26 = t30_pane_get_ext_data(c, x20, 0x0294b860ull);
        uint32_t cnt = t30_pane_get_ext_cnt(c, x20, 0x0294b86cull);
        m_st16(m, (uint32_t)sp, (uint16_t)cnt);
        c->x[0] = x22_mat;
        c->x[1] = x19;
        c->x[2] = (uint64_t)w25;
        c->x[3] = (uint64_t)w23;
        c->x[4] = 0ull;
        c->x[5] = x20 + 0x70ull;
        c->x[6] = x20 + 0x50ull;
        c->x[7] = x26;
        t30_call_mat_setup_cb(c, x22_mat, 0x0294b89cull);

        if (w23 == 0u) {
            uint64_t cb = t30_mat_get_vtx_cb(c, m_ld64(m, (uint32_t)x20 + 0x118u), x19, 0x0294b8acull);
            m_st32(m,  (uint32_t)cb + 0x1b0u, m_ld32(m, (uint32_t)x20 + 0x50u));
            m_st32(m,  (uint32_t)cb + 0x1b4u, m_ld32(m, (uint32_t)x20 + 0x54u));
            m_stf32(m, (uint32_t)cb + 0x1a0u, s8);
            m_stf32(m, (uint32_t)cb + 0x1a4u, s9);
            m_st64(m,  (uint32_t)cb + 0x1a8u, 0ull);
            cb = t30_mat_get_vtx_cb(c, m_ld64(m, (uint32_t)x20 + 0x118u), x19, 0x0294b8d4ull);
            for (uint32_t k = 0u; k < 16u; k++) {
                m_stf32(m, (uint32_t)cb + 0x1d0u + (k << 2), (float)m_ld8(m, (uint32_t)x20 + 0xe8u + k));
            }
        }

        uint32_t w21 = ((m_ld8(m, (uint32_t)x20 + 0x10au) & 1u) != 0u) ? 0xd00u : 0u;
        uint64_t cb2 = t30_mat_get_vtx_cb(c, m_ld64(m, (uint32_t)x20 + 0x118u), x19, 0x0294b9b0ull);
        m_st32(m, (uint32_t)cb2 + 0x22cu, w21);

        c->x[0] = x20;
        c->x[1] = x19;
        c->x[2] = sp + 0x08ull;
        c->x[3] = sp + 0x10ull;
        t30_call(c, 0x0294cea0ull, 0x0294b9c8ull);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 89. 0x0294ba20: nn::ui2d::Window::CalculateHorizontalNoContent (48 insns, COLD)
void hle_game_0294ba20(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x40ull;
    c->sp             = sp;

    uint64_t x20 = c->x[0];
    uint64_t x19 = c->x[1];

    float f_dc = (float)m_ld16(m, (uint32_t)x20 + 0xdcu);
    m_stf32(m, (uint32_t)sp + 0x14u, f_dc);
    m_st64(m,  (uint32_t)sp + 0x18u, 0ull);
    m_stf32(m, (uint32_t)sp + 0x10u, m_ldf32(m, (uint32_t)x20 + 0x50u) - f_dc);

    float f_de = (float)m_ld16(m, (uint32_t)x20 + 0xdeu);
    m_stf32(m, (uint32_t)x20 + 0x54u, f_de);
    m_st8(m,   (uint32_t)x20 + 0x58u, (uint8_t)(m_ld8(m, (uint32_t)x20 + 0x58u) | 0x10u));

    float vx, vy;
#ifndef GAME_HOT_HLE_STANDALONE
    t30_pane_get_vtx_pos_inline(m, (uint32_t)x20, &vx, &vy);
#else
    c->x[0] = x20;
    t30_call(c, 0x0292e990ull, 0x0294ba70ull);
    vx = t30_u32_to_f32(t30_v_get_u32(c, 0u));
    vy = t30_u32_to_f32(t30_v_get_u32(c, 1u));
#endif
    m_stf32(m, (uint32_t)sp + 0x08u, vx);
    m_stf32(m, (uint32_t)sp + 0x0cu, vy);

    int8_t fcnt = (int8_t)m_ld8(m, (uint32_t)x20 + 0x109u);
    if (fcnt == 1 || fcnt == 2) {
        c->x[0] = x20;
        c->x[1] = x19;
        c->x[2] = sp + 0x08ull;
        c->x[3] = m_ld64(m, (uint32_t)x20 + 0x110u);
        c->x[4] = sp + 0x10ull;
        c->x[5] = (uint64_t)m_ld8(m, (uint32_t)x20 + 0x5au);
        if (fcnt == 1) {
            t30_call(c, 0x0294d850ull, 0x0294baa4ull);
        } else {
            t30_call(c, 0x0294dc80ull, 0x0294bad0ull);
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 90. 0x029235f0: nn::ui2d::Alignment::Calculate (44 insns, COLD)
void hle_game_029235f0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x19      = c->x[1];
    uint64_t x21      = c->x[2];
    uint32_t w22      = (uint32_t)c->x[3];

    uint8_t bdd = m_ld8(m, (uint32_t)x20 + 0xddu);
    if ((bdd & 1u) != 0u) {
        m_st8(m, (uint32_t)x20 + 0xddu, (uint8_t)(bdd & 0xfeu));
        c->x[0] = x20;
        c->x[1] = x21;
        c->x[2] = 1ull;
        t30_call_hle(c, hle_game_0292fe30, 0x0292fe30ull, 0x02923630ull);

        uint32_t mode = m_ld32(m, (uint32_t)x20 + 0xd4u);
        uint8_t  fl   = m_ld8(m, (uint32_t)x20 + 0xddu);
        c->x[0] = x20;
        if ((fl & 2u) == 0u) {
            if (mode <= 1u) {
                t30_call_hle(c, hle_game_029236a0, 0x029236a0ull, 0x0292364cull);
            } else {
                t30_call_hle(c, hle_game_02924130, 0x02924130ull, 0x02923660ull);
            }
        } else {
            if (mode <= 1u) {
                t30_call_hle(c, hle_game_029242e0, 0x029242e0ull, 0x02923658ull);
            } else {
                t30_call_hle(c, hle_game_02924da0, 0x02924da0ull, 0x02923668ull);
            }
        }
    }

    c->x[0] = x20;
    c->x[1] = x19;
    c->x[2] = x21;
    c->x[3] = (uint64_t)(w22 & 1u);
    t30_call_hle(c, hle_game_0292edc0, 0x0292edc0ull, 0x0292367cull);

    uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0xb8u);
    c->x[30] = saved_lr;
#ifndef GAME_HOT_HLE_STANDALONE
    if (fn == 0x0292fdf0ull ||
        (fn == 0x02935270ull && (m_ld8(m, (uint32_t)x20 + 0x60u) & 2u) == 0u)) {
        memcpy(m + (uint32_t)x19 + 0x80u, m + (uint32_t)x20 + 0x70u, 48u);
        m_st8(m, (uint32_t)x19 + 0x18bu, 0u);
        return;
    }
    if (fn == 0x0293cde0ull) {
        return;
    }
#endif
    c->x[0] = x20;
    c->x[1] = x19;
    t30_tailcall(c, fn);
}

// ============================================================================
// Wave F Eng 5 — Part 2b: Dialogue TextBox Builders (6 PCs)
//   (0x0290afe0 is already owned & cached by runtime/hle/fontll_hle.c;
//    wired via weak extern hle_font_calc_string_rect_impl!)
// ============================================================================

ACNH_ALWAYS_INLINE uint32_t t30_is_drawable_char(Cpu *c, uint32_t ch, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    (void)c;
    (void)ret_lr;
    if ((ch & 0xffffff00u) != 0x2000u) {
        return 1u;
    }
    if (ch == 0x200bu || ch == 0x200eu || ch == 0x200fu ||
        (ch >= 0x202au && ch <= 0x202eu) || ch == 0x2060u ||
        (ch >= 0x2066u && ch <= 0x2069u)) {
        return 0u;
    }
    return 1u;
#else
    c->x[0] = (uint64_t)ch;
    t30_call(c, 0x0290a760ull, ret_lr);
    return (uint32_t)c->x[0] & 1u;
#endif
}

ACNH_ALWAYS_INLINE void t30_font_init_strm_reader(Cpu *c, uint64_t font, uint64_t sret_va,
                                                  int is_u16, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    uint8_t *m  = c->mem;
    uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)font) + 0xb8u);
    c->x[0] = font;
    c->x[1] = 0ull;
    t30_call(c, fn, is_u16 ? 0x029051ccull : 0x0290515cull);
    uint32_t enc = (uint32_t)c->x[0];
    uint64_t mfp = 0ull;
    if (is_u16) {
        if (enc == 1u) {
            mfp = m_ld64(m, 0x04318b00u);
        }
    } else {
        if (enc == 3u) {
            mfp = m_ld64(m, 0x04318af8u);
        } else if (enc == 2u) {
            mfp = m_ld64(m, 0x04318ae8u);
        } else if (enc == 1u) {
            mfp = m_ld64(m, 0x04318af0u);
        }
    }
    m_st64(m, (uint32_t)sret_va + 0x00u, 0ull);
    m_st64(m, (uint32_t)sret_va + 0x08u, mfp);
    m_st64(m, (uint32_t)sret_va + 0x10u, 0ull);
    (void)ret_lr;
#else
    c->x[0] = font;
    c->x[1] = 0ull;
    c->x[8] = sret_va;
    t30_call(c, is_u16 ? 0x029051b0ull : 0x02905140ull, ret_lr);
#endif
}

ACNH_ALWAYS_INLINE uint32_t t30_char_strm_read_next(Cpu *c, uint64_t reader_va, uint64_t ret_lr) {
    uint8_t *m  = c->mem;
    uint64_t x8 = m_ld64(m, (uint32_t)reader_va + 0x08u);
    int64_t  x9 = (int64_t)m_ld64(m, (uint32_t)reader_va + 0x10u);
    uint64_t x0 = reader_va + (uint64_t)(x9 >> 1);
    if ((x9 & 1ll) != 0ll) {
        uint64_t vt = m_ld64(m, (uint32_t)x0);
        x8 = m_ld64(m, (uint32_t)(vt + x8));
    }
#ifndef GAME_HOT_HLE_STANDALONE
    if (x8 == 0x029052c0ull) {
        uint64_t p  = m_ld64(m, (uint32_t)x0);
        uint32_t ch = m_ld16(m, (uint32_t)p);
        m_st64(m, (uint32_t)x0, p + 2ull);
        return ch;
    }
    if (x8 == 0x029052e0ull) {
        uint64_t p  = m_ld64(m, (uint32_t)x0);
        uint32_t ch = m_ld8(m, (uint32_t)p);
        m_st64(m, (uint32_t)x0, p + 1ull);
        return ch;
    }
    if (x8 == 0x02905300ull) {
        uint64_t p  = m_ld64(m, (uint32_t)x0);
        uint32_t b0 = m_ld8(m, (uint32_t)p);
        if (b0 >= 0x81u && b0 <= 0x9fu) {
            uint32_t b1 = m_ld8(m, (uint32_t)p + 1u);
            m_st64(m, (uint32_t)x0, p + 2ull);
            return (b0 << 8) | b1;
        }
        if (b0 >= 0xe0u) {
            uint32_t b1 = m_ld8(m, (uint32_t)p + 1u);
            m_st64(m, (uint32_t)x0, p + 2ull);
            return (b0 << 8) | b1;
        }
        m_st64(m, (uint32_t)x0, p + 1ull);
        return b0;
    }
#endif
    c->x[0] = x0;
    t30_call(c, x8, ret_lr);
    return (uint32_t)c->x[0];
}

ACNH_ALWAYS_INLINE int32_t t30_font_get_kerning(Cpu *c, uint64_t font, uint32_t c1, uint32_t c2,
                                                uint64_t ret_lr) {
    uint64_t fn = m_ld64(c->mem, m_ldp32(c->mem, (uint32_t)font) + 0xb0u);
    c->x[0] = font;
    c->x[1] = (uint64_t)c1;
    c->x[2] = (uint64_t)c2;
#ifndef GAME_HOT_HLE_STANDALONE
    if (fn == 0x02904d00ull) {
        c->x[30] = ret_lr;
        hle_font_scalable_get_kerning(c);
        return (int32_t)(uint32_t)c->x[0];
    }
#endif
    t30_call(c, fn, ret_lr);
    return (int32_t)(uint32_t)c->x[0];
}

ACNH_ALWAYS_INLINE int32_t t30_font_get_char_width(Cpu *c, uint64_t font, uint32_t ch,
                                                   uint64_t ret_lr) {
    uint64_t fn = m_ld64(c->mem, m_ldp32(c->mem, (uint32_t)font) + 0x80u);
    c->x[0] = font;
    c->x[1] = (uint64_t)ch;
#ifndef GAME_HOT_HLE_STANDALONE
    if (fn == 0x029048e0ull) {
        c->x[30] = ret_lr;
        hle_font_scalable_get_char_width(c);
        return (int32_t)(uint32_t)c->x[0];
    }
#endif
    t30_call(c, fn, ret_lr);
    return (int32_t)(uint32_t)c->x[0];
}

ACNH_ALWAYS_INLINE void t30_call_calc_rect_impl(Cpu *c, int is_u16, uint64_t ret_lr) {
    if (is_u16) {
        t30_call_hle(c, hle_font_calc_string_rect_impl, 0x0290afe0ull, ret_lr);
    } else {
        t30_call_hle(c, hle_game_029096c0, 0x029096c0ull, ret_lr);
    }
}

// 91. 0x02b58000: eui::TextBox::updateTag (85 insns, COLD)
void hle_game_02b58000(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint64_t x20      = c->x[1];

    uint64_t x21;
#ifndef GAME_HOT_HLE_STANDALONE
    x21 = m_ld64(m, (uint32_t)x19 + 0xf0u); // inline 0x0293cb70 (2i)
#else
    c->x[0] = x19;
    t30_call(c, 0x0293cb70ull, 0x02b5801cull);
    x21 = c->x[0];
#endif

    uint64_t g1 = m_ld64(m, 0x042f48b8u);
    if ((t30_ldarb(m, (uint32_t)g1) & 1u) == 0u) {
        c->x[0] = g1;
        t30_call(c, 0x0320e3e0ull, 0x02b580ecull);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t g2 = m_ld64(m, 0x042f48c8u);
            if ((t30_ldarb(m, (uint32_t)g2) & 1u) == 0u) {
                c->x[0] = g2;
                t30_call(c, 0x0320e3e0ull, 0x02b58134ull);
                if ((uint32_t)c->x[0] != 0u) {
                    m_st64(m, m_ldp32(m, 0x042f48d0u), 0ull);
                    c->x[0] = m_ld64(m, 0x042f48c8u);
                    t30_call(c, 0x0320e3f0ull, 0x02b58150ull);
                }
            }
            m_st64(m, m_ldp32(m, 0x042f48c0u), m_ld64(m, 0x042f48d0u));
            c->x[0] = m_ld64(m, 0x042f48b8u);
            t30_call(c, 0x0320e3f0ull, 0x02b58120ull);
        }
    }

    if (x21 != 0ull) {
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)x21));
        c->x[0] = x21;
        t30_call(c, fn, 0x02b58044ull);
        uint64_t rtti = c->x[0];
        uint64_t tgt  = m_ld64(m, 0x042f48c0u);
        int      ok   = 0;
        while (rtti != 0ull) {
            if (rtti == tgt) {
                ok = 1;
                break;
            }
            rtti = m_ld64(m, (uint32_t)rtti);
        }
        if (!ok) {
            x21 = 0ull;
        }
    }

    c->x[0] = x20;
    c->x[1] = m_ld64(m, (uint32_t)x19 + 0xd8u);
    c->x[2] = (uint64_t)m_ld16(m, (uint32_t)x19 + 0x112u);
    c->x[3] = x21;
    t30_call(c, 0x02b576e0ull, 0x02b58078ull);

    if ((c->x[0] & 1ull) != 0ull) {
        m_st8(m,  (uint32_t)x19 + 0x15cu, 2u);
        m_st16(m, (uint32_t)x19 + 0x114u, (uint16_t)(m_ld16(m, (uint32_t)x19 + 0x114u) | 4u));
        m_st32(m, (uint32_t)x19 + 0x160u, m_ld32(m, (uint32_t)x20 + 0x38u));
        c->x[30] = saved_lr;
        return;
    }

    if (m_ld8(m, (uint32_t)x20 + 0x3du) == 0u) {
        c->x[0] = x20;
        c->x[1] = x19;
        t30_call(c, 0x02b57990ull, 0x02b580ccull);
        m_st64(m, (uint32_t)x19 + 0x168u, c->x[0]);
    }

    c->x[30] = saved_lr;
}

// 92. 0x029096c0: nn::font::TextWriterBase<char>::CalcStringRectImpl (425 insns, COLD)
void hle_game_029096c0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x1f0ull;
    c->sp             = sp;

    uint64_t x20 = c->x[0];
    uint64_t x21 = c->x[1];
    uint64_t x23 = c->x[2];
    int64_t  x24 = (int64_t)(int32_t)(uint32_t)c->x[3];

    uint32_t skip_kern = (m_ld8(m, (uint32_t)x20 + 0x38u) != 0u &&
                          m_ld8(m, (uint32_t)x20 + 0x63u) != 0u) ? 1u : 0u;

    uint64_t x19 = m_ld64(m, (uint32_t)x23);
    uint64_t x26 = x19 + (uint64_t)x24;
    float    s8  = m_ldf32(m, (uint32_t)x20 + 0x3cu);

    // Exact guest stack frame addresses (x29 = sp + 0x1e0):
    //   reader    = sp + 0xf8  (x29 - 0xe8, 0x18B)
    //   cur_w_va  = sp + 0x114 (x29 - 0xcc, 4B)
    //   ctx_va    = sp + 0x118 (x29 - 0xc8, 0x30B)
    //   tag_rect  = sp + 0xe0  (0x10B)
    //   prb_rect  = sp + 0x38  (0x10B)
    //   tw_copy   = sp + 0x48  (0x68B)
    //   prb_ctx   = sp + 0xb0  (0x30B)
    uint64_t reader_va = sp + 0xf8ull;
    uint64_t cur_w_va  = sp + 0x114ull;
    uint64_t ctx_va    = sp + 0x118ull;

    m_st64(m, (uint32_t)ctx_va + 0x00u, x20);
    m_st64(m, (uint32_t)ctx_va + 0x08u, x19);
    m_st64(m, (uint32_t)ctx_va + 0x10u, x26);
    m_st64(m, (uint32_t)ctx_va + 0x18u, 0ull);
    m_st32(m, (uint32_t)ctx_va + 0x20u, m_ld32(m, (uint32_t)x20 + 0x0cu));
    m_st32(m, (uint32_t)ctx_va + 0x24u, m_ld32(m, (uint32_t)x20 + 0x10u));
    m_st64(m, (uint32_t)ctx_va + 0x28u, 0ull);
    m_st32(m, (uint32_t)cur_w_va, 0u);

    t30_font_init_strm_reader(c, m_ld64(m, (uint32_t)x20 + 0x28u), reader_va, 0, 0x02909758ull);

    float h0;
    {
        uint64_t w_ptr = m_ld64(m, (uint32_t)ctx_va);
#ifndef GAME_HOT_HLE_STANDALONE
        uint64_t fnt = m_ld64(m, (uint32_t)w_ptr + 0x28u);
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)fnt) + 0x28u);
        c->x[0] = fnt;
        t30_call(c, fn, 0x029022d0ull);
        h0 = m_ldf32(m, (uint32_t)w_ptr + 0x10u) * (float)(int32_t)(uint32_t)c->x[0];
#else
        c->x[0] = w_ptr;
        t30_call(c, 0x029022b0ull, 0x02909760ull);
        h0 = t30_u32_to_f32(t30_v_get_u32(c, 0u));
#endif
    }

    m_st32(m, (uint32_t)x21 + 0x00u, 0u);
    m_st32(m, (uint32_t)x21 + 0x08u, 0u);
    m_stf32(m, (uint32_t)x21 + 0x04u, (h0 < 0.0f) ? h0 : 0.0f);
    m_stf32(m, (uint32_t)x21 + 0x0cu, (h0 > 0.0f) ? h0 : 0.0f);

    m_st64(m, (uint32_t)reader_va, x19);

    {
        uint64_t tp = m_ld64(m, (uint32_t)x20 + 0x58u);
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)tp) + 0x40u);
        c->x[0] = tp;
        c->x[1] = ctx_va;
        t30_call(c, fn, 0x029097b8ull);
    }

    uint32_t w22 = t30_char_strm_read_next(c, reader_va, 0x029097d0ull);
    uint64_t x25 = m_ld64(m, (uint32_t)reader_va);

    uint32_t ret_wrapped = 0u;
    float    s11         = 0.0f;

    if (x25 <= x26) {
        const float flt_max = t30_u32_to_f32(0x7f7fffffu);
        float    s13        = 0.0f;
        uint32_t w19_f      = 0u;
        uint32_t w28        = 0u;
        uint64_t x27        = 0ull;
        uint32_t wrapped    = 0u;

        for (;;) {
            float    s12      = m_ldf32(m, (uint32_t)cur_w_va);
            uint32_t can_wrap = ((s8 < flt_max) && (x27 != 0ull)) ? 1u : 0u;
            uint32_t w24_fl   = (~w28) & 1u;

        reprocess_char_96c0:
            if (w22 <= 0x1fu) {
                if (w22 == 0x0au && m_ld8(m, (uint32_t)x20 + 0x61u) == 0u) {
                    if (skip_kern == 0u) {
                        int32_t k = t30_font_get_kerning(c, m_ld64(m, (uint32_t)x20 + 0x28u),
                                                         m_ld32(m, (uint32_t)ctx_va + 0x2cu), 0u,
                                                         0x02909918ull);
                        s12   = s13 + (m_ldf32(m, (uint32_t)x20 + 0x0cu) * (float)k);
                        w19_f = t30_f32_to_u32(s12);
                        x25   = m_ld64(m, (uint32_t)reader_va);
                        s11   = s12;
                    }
                    m_st32(m, (uint32_t)ctx_va + 0x2cu, 0u);
                }

                m_st32(m, (uint32_t)sp + 0xe0u, w19_f);
                m_st64(m, (uint32_t)sp + 0xe4u, 0ull);
                m_st32(m, (uint32_t)sp + 0xecu, 0u);
                m_st64(m, (uint32_t)ctx_va + 0x08u, x25);
                m_st32(m, (uint32_t)ctx_va + 0x28u, w24_fl);
                m_st32(m, (uint32_t)x20 + 0x14u, w19_f);

                if (x27 != 0ull && (s8 < flt_max) && w22 != 0x0au) {
                    memcpy(m + (uint32_t)sp + 0xb0u, m + (uint32_t)ctx_va, 0x30u);
                    memcpy(m + (uint32_t)sp + 0x48u, m + (uint32_t)x20, 0x68u);
                    m_st64(m, (uint32_t)sp + 0xb0u, sp + 0x48ull);
                    m_st64(m, (uint32_t)sp + 0x38u, 0ull);
                    m_st64(m, (uint32_t)sp + 0x40u, 0ull);

                    uint64_t tp = m_ld64(m, (uint32_t)x20 + 0x58u);
                    uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)tp) + 0x20u);
                    c->x[0] = tp;
                    c->x[1] = sp + 0x38ull;
                    c->x[2] = sp + 0xb0ull;
                    c->x[3] = (uint64_t)w22;
                    t30_call(c, fn, 0x029099dcull);

                    float pw = m_ldf32(m, (uint32_t)sp + 0x40u) - m_ldf32(m, (uint32_t)sp + 0x38u);
                    int do_wrap = 0;
                    if (pw > 0.0f) {
                        float dx = m_ldf32(m, (uint32_t)sp + 0x5cu) -
                                   m_ldf32(m, (uint32_t)ctx_va + 0x18u);
                        if (dx > m_ldf32(m, (uint32_t)x20 + 0x3cu)) {
                            do_wrap = 1;
                        }
                    }

                    if (do_wrap) {
                        w22     = 0x0au;
                        wrapped = 1u;
                        m_st64(m, (uint32_t)reader_va, x27);
#ifdef GAME_HOT_HLE_STANDALONE
                        c->x[0] = sp + 0x48ull;
                        t30_call(c, 0x02902200ull, 0x02909a24ull);
#endif
                        x25 = m_ld64(m, (uint32_t)reader_va);
                        s13 = t30_u32_to_f32(w19_f);
                        if (x25 <= x26) {
                            goto reprocess_char_96c0;
                        }
                        m_stf32(m, (uint32_t)cur_w_va, s12);
                        ret_wrapped = wrapped;
                        goto finish_96c0;
                    }
#ifdef GAME_HOT_HLE_STANDALONE
                    c->x[0] = sp + 0x48ull;
                    t30_call(c, 0x02902200ull, 0x02909a94ull);
#endif
                }

                m_stf32(m, (uint32_t)cur_w_va, s12);
                uint32_t tp_ret;
                {
                    uint64_t tp = m_ld64(m, (uint32_t)x20 + 0x58u);
                    uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)tp) + 0x20u);
                    c->x[0] = tp;
                    c->x[1] = sp + 0xe0ull;
                    c->x[2] = ctx_va;
                    c->x[3] = (uint64_t)w22;
                    t30_call(c, fn, 0x02909b70ull);
                    tp_ret = (uint32_t)c->x[0];
                }

                if (w22 == 0x0au && m_ld8(m, (uint32_t)x20 + 0x62u) != 0u) {
                    float cy = m_ldf32(m, (uint32_t)x20 + 0x18u);
                    float rb = m_ldf32(m, (uint32_t)x21 + 0x0cu);
                    if (cy < rb) {
                        m_stf32(m, (uint32_t)x20 + 0x18u, rb);
                    }
                }

                x25 = m_ld64(m, (uint32_t)ctx_va + 0x08u);
                m_st64(m, (uint32_t)reader_va, x25);

                float tr0 = m_ldf32(m, (uint32_t)sp + 0xe0u);
                float r0  = m_ldf32(m, (uint32_t)x21 + 0x00u);
                float r1  = m_ldf32(m, (uint32_t)x21 + 0x04u);
                m_stf32(m, (uint32_t)x21 + 0x00u, (tr0 < r0) ? tr0 : r0);
                float tr1 = m_ldf32(m, (uint32_t)sp + 0xe4u);
                m_stf32(m, (uint32_t)x21 + 0x04u, (tr1 < r1) ? tr1 : r1);
                float r2  = m_ldf32(m, (uint32_t)x21 + 0x08u);
                float r3  = m_ldf32(m, (uint32_t)x21 + 0x0cu);
                float tr2 = m_ldf32(m, (uint32_t)sp + 0xe8u);
                m_stf32(m, (uint32_t)x21 + 0x08u, (r2 < tr2) ? tr2 : r2);
                float tr3 = m_ldf32(m, (uint32_t)sp + 0xecu);
                m_stf32(m, (uint32_t)x21 + 0x0cu, (r3 < tr3) ? tr3 : r3);

                w19_f = m_ld32(m, (uint32_t)x20 + 0x14u);
                s11   = t30_u32_to_f32(w19_f);
                m_st32(m, (uint32_t)cur_w_va, w19_f);

                if (tp_ret == 1u) {
                    w28 = 0u;
                    s13 = s11;
                } else if (tp_ret == 2u) {
                    w28 = 1u;
                    s13 = s11;
                } else if (tp_ret == 3u) {
                    ret_wrapped = wrapped;
                    goto finish_96c0;
                } else if (tp_ret == 4u) {
                    m_st64(m, (uint32_t)x23, m_ld64(m, (uint32_t)x23) + (uint64_t)x24);
                    c->x[0]  = 0ull;
                    c->sp    = saved_sp;
                    c->x[30] = saved_lr;
                    return;
                } else {
                    s13 = s11;
                }
            } else {
                if (t30_is_drawable_char(c, w22, 0x02909a4cull) == 0u) {
                    m_stf32(m, (uint32_t)cur_w_va, s12);
                } else {
                    float s14 = s13;
                    if ((w28 & 1u) != 0u) {
                        s14 = s13 + m_ldf32(m, (uint32_t)x20 + 0x40u);
                    }
                    float s15;
                    if (m_ld8(m, (uint32_t)x20 + 0x38u) != 0u) {
                        s15 = s14 + m_ldf32(m, (uint32_t)x20 + 0x20u);
                    } else {
                        int32_t cw = t30_font_get_char_width(c, m_ld64(m, (uint32_t)x20 + 0x28u),
                                                             w22, 0x02909ab0ull);
                        s15 = s14 + (m_ldf32(m, (uint32_t)x20 + 0x0cu) * (float)cw);
                    }
                    float s14_k;
                    if (skip_kern != 0u) {
                        s14_k = 0.0f;
                        s15   = s15 + s14_k;
                    } else {
                        int32_t k1 = t30_font_get_kerning(c, m_ld64(m, (uint32_t)x20 + 0x28u),
                                                          m_ld32(m, (uint32_t)ctx_va + 0x2cu), w22,
                                                          0x02909ae0ull);
                        s15 = s15 + (m_ldf32(m, (uint32_t)x20 + 0x0cu) * (float)k1);
                        int32_t k2 = t30_font_get_kerning(c, m_ld64(m, (uint32_t)x20 + 0x28u),
                                                          w22, 0u, 0x02909b08ull);
                        s14_k = m_ldf32(m, (uint32_t)x20 + 0x0cu) * (float)k2;
                        s15   = s15 + s14_k;
                    }

                    if (can_wrap != 0u &&
                        (s15 + m_ldf32(m, (uint32_t)x20 + 0x48u)) > m_ldf32(m, (uint32_t)x20 + 0x3cu)) {
                        wrapped = 1u;
                        x25     = x27;
                        w22     = 0x0au;
                        m_st64(m, (uint32_t)reader_va, x27);
                        if (x25 <= x26) {
                            goto reprocess_char_96c0;
                        }
                        m_stf32(m, (uint32_t)cur_w_va, s12);
                        ret_wrapped = wrapped;
                        goto finish_96c0;
                    }

                    m_stf32(m, (uint32_t)cur_w_va, s15);
                    float cur_r0 = m_ldf32(m, (uint32_t)x21 + 0x00u);
                    if (s15 < cur_r0) {
                        m_stf32(m, (uint32_t)x21 + 0x00u, s15);
                    }
                    float cur_r2 = m_ldf32(m, (uint32_t)x21 + 0x08u);
                    if (cur_r2 < s15) {
                        m_stf32(m, (uint32_t)x21 + 0x08u, s15);
                    }

                    if (m_ld8(m, (uint32_t)x20 + 0x62u) != 0u) {
                        float cy     = m_ldf32(m, (uint32_t)x20 + 0x18u);
                        float cur_r1 = m_ldf32(m, (uint32_t)x21 + 0x04u);
                        if (cy < cur_r1) {
                            m_stf32(m, (uint32_t)x21 + 0x04u, cy);
                        }
                        uint64_t tp = m_ld64(m, (uint32_t)x20 + 0x58u);
                        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)tp) + 0x28u);
                        c->x[0] = tp;
                        c->x[1] = x20;
                        t30_call(c, fn, 0x02909c9cull);
                        float bot    = cy + t30_u32_to_f32(t30_v_get_u32(c, 0u));
                        float cur_r3 = m_ldf32(m, (uint32_t)x21 + 0x0cu);
                        if (cur_r3 < bot) {
                            m_stf32(m, (uint32_t)x21 + 0x0cu, bot);
                        }
                    }

                    s11   = s15 - s14_k;
                    x25   = m_ld64(m, (uint32_t)reader_va);
                    w19_f = t30_f32_to_u32(s11);
                    m_st32(m, (uint32_t)ctx_va + 0x2cu, w22);
                    m_stf32(m, (uint32_t)cur_w_va, s11);
                    w28 = 1u;
                    s13 = s11;
                }
            }

            if (s8 < flt_max) {
                x27 = x25;
            }
            w22 = t30_char_strm_read_next(c, reader_va, 0x02909d08ull);
            x25 = m_ld64(m, (uint32_t)reader_va);
            if (x25 > x26) {
                ret_wrapped = wrapped;
                break;
            }
        }
    }

finish_96c0:
    if (skip_kern == 0u) {
        int32_t k = t30_font_get_kerning(c, m_ld64(m, (uint32_t)x20 + 0x28u),
                                         m_ld32(m, (uint32_t)ctx_va + 0x2cu), 0u,
                                         0x02909804ull);
        s11 = s11 + (m_ldf32(m, (uint32_t)x20 + 0x0cu) * (float)k);
        x25 = m_ld64(m, (uint32_t)reader_va);
        m_stf32(m, (uint32_t)cur_w_va, s11);
    }

    {
        float r0 = m_ldf32(m, (uint32_t)x21 + 0x00u);
        m_stf32(m, (uint32_t)x21 + 0x00u, (s11 < r0) ? s11 : r0);
        float r2 = m_ldf32(m, (uint32_t)x21 + 0x08u);
        m_stf32(m, (uint32_t)x21 + 0x08u, (r2 < s11) ? s11 : r2);
    }
    m_st64(m, (uint32_t)x23, x25);

    {
        uint64_t tp = m_ld64(m, (uint32_t)x20 + 0x58u);
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)tp) + 0x48u);
        c->x[0] = tp;
        c->x[1] = ctx_va;
        t30_call(c, fn, 0x02909854ull);
    }

    c->x[0]  = (uint64_t)(ret_wrapped & 1u);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// Shared implementation for 0x0290a7d0 (AdjustCursor<char>) & 0x0290c0f0 (AdjustCursor<u16>)
ACNH_ALWAYS_INLINE void t30_adjust_cursor_common(Cpu *c, int is_u16) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0xe0ull;
    c->sp             = sp;

    uint64_t x19 = c->x[0];
    uint64_t x21 = c->x[1];
    uint64_t x20 = c->x[2];
    uint64_t x23 = c->x[3];
    uint32_t w22 = (uint32_t)c->x[4];

    // Exact guest stack frame (x29 = sp + 0xd0):
    //   tw_copy = sp + 0x00 (0x68B)
    //   rect    = sp + 0x68 (0x10B)
    //   cur_str = sp + 0x78 (x29 - 0x58, 8B)
    uint32_t w8 = m_ld32(m, (uint32_t)x19 + 0x50u);
    uint32_t w9 = w8 & 0x333u;
    float    s8 = 0.0f;
    float    s0 = 0.0f;

    if (w9 != 0u && w9 != 0x300u) {
        if (x23 != 0ull) {
            memcpy(m + (uint32_t)sp, m + (uint32_t)x19, 0x68u);
            m_st64(m, (uint32_t)sp + 0x14u, 0ull);
            m_st64(m, (uint32_t)sp + 0x78u, x23);

            int64_t  len64   = (int64_t)(int32_t)w22;
            uint64_t end_ptr = x23 + (uint64_t)(is_u16 ? (len64 << 1) : len64);
            float    s9 = 0.0f, s10 = 0.0f, s11 = 0.0f;
            int32_t  rem = (int32_t)w22;

            do {
                m_st64(m, (uint32_t)sp + 0x68u, 0ull);
                m_st64(m, (uint32_t)sp + 0x70u, 0ull);
                c->x[0] = sp;
                c->x[1] = sp + 0x68ull;
                c->x[2] = sp + 0x78ull;
                c->x[3] = (uint64_t)(uint32_t)rem;
                t30_call_calc_rect_impl(c, is_u16, is_u16 ? 0x0290c1e8ull : 0x0290a8c8ull);

                float r0 = m_ldf32(m, (uint32_t)sp + 0x68u);
                float r1 = m_ldf32(m, (uint32_t)sp + 0x6cu);
                float r2 = m_ldf32(m, (uint32_t)sp + 0x70u);
                float r3 = m_ldf32(m, (uint32_t)sp + 0x74u);
                if (r0 < s11) s11 = r0;
                if (r1 < s10) s10 = r1;
                if (s8 < r2)  s8  = r2;
                if (s9 < r3)  s9  = r3;

                if (is_u16) {
                    uint64_t cur = m_ld64(m, (uint32_t)sp + 0x78u);
                    rem = (int32_t)((uint32_t)((end_ptr - cur) >> 1));
                } else {
                    uint32_t cur32 = m_ld32(m, (uint32_t)sp + 0x78u);
                    rem = (int32_t)((uint32_t)end_ptr - cur32);
                }
            } while (rem > 0);

#ifdef GAME_HOT_HLE_STANDALONE
            c->x[0] = sp;
            t30_call(c, 0x02902200ull, is_u16 ? 0x0290c22cull : 0x0290a908ull);
#endif
            w8 = m_ld32(m, (uint32_t)x19 + 0x50u);
            s8 = s8 - s11;
            s0 = s9 - s10;
        }
    }

    uint32_t hbox = w8 & 0x30u;
    if (hbox == 0x20u) {
        m_stf32(m, (uint32_t)x21, m_ldf32(m, (uint32_t)x21) - s8);
    } else if (hbox == 0x10u) {
        float h = s8 * 0.5f;
        if (m_ld8(m, (uint32_t)x19 + 0x60u) != 0u) {
            h = ceilf(h);
        }
        m_stf32(m, (uint32_t)x21, m_ldf32(m, (uint32_t)x21) - h);
    }

    uint32_t vbox = m_ld32(m, (uint32_t)x19 + 0x50u) & 0x300u;
    if (vbox == 0x200u) {
        m_stf32(m, (uint32_t)x20, m_ldf32(m, (uint32_t)x20) - s0);
    } else if (vbox == 0x100u) {
        float v = s0 * 0.5f;
        if (m_ld8(m, (uint32_t)x19 + 0x60u) != 0u) {
            v = ceilf(v);
        }
        m_stf32(m, (uint32_t)x20, m_ldf32(m, (uint32_t)x20) - v);
    }

    if (m_ld8(m, (uint32_t)x19 + 0x62u) != 0u) {
        float s9 = m_ldf32(m, (uint32_t)x20);
        memcpy(m + (uint32_t)sp, m + (uint32_t)x19, 0x68u);
        m_st64(m, (uint32_t)sp + 0x14u, 0ull);
        m_st64(m, (uint32_t)sp + 0x78u, x23);
        m_st64(m, (uint32_t)sp + 0x68u, 0ull);
        m_st64(m, (uint32_t)sp + 0x70u, 0ull);

        c->x[0] = sp;
        c->x[1] = sp + 0x68ull;
        c->x[2] = sp + 0x78ull;
        c->x[3] = (uint64_t)w22;
        t30_call_calc_rect_impl(c, is_u16, is_u16 ? 0x0290c308ull : 0x0290a9e4ull);

        float s10 = m_ldf32(m, (uint32_t)sp + 0x74u) - m_ldf32(m, (uint32_t)sp + 0x6cu);
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = sp;
        t30_call(c, 0x02902200ull, is_u16 ? 0x0290c31cull : 0x0290a9f8ull);
#endif
        uint64_t tp = m_ld64(m, (uint32_t)x19 + 0x58u);
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)tp) + 0x28u);
        c->x[0] = tp;
        c->x[1] = x19;
        t30_call(c, fn, is_u16 ? 0x0290c330ull : 0x0290aa0cull);
        float lh = t30_u32_to_f32(t30_v_get_u32(c, 0u));
        m_stf32(m, (uint32_t)x20, s9 + (s10 - lh));
    }

    uint32_t line_al = m_ld32(m, (uint32_t)x19 + 0x50u) & 3u;
    if (line_al == 1u || line_al == 2u) {
        memcpy(m + (uint32_t)sp, m + (uint32_t)x19, 0x68u);
        m_st64(m, (uint32_t)sp + 0x14u, 0ull);
        m_st64(m, (uint32_t)sp + 0x78u, x23);
        m_st64(m, (uint32_t)sp + 0x68u, 0ull);
        m_st64(m, (uint32_t)sp + 0x70u, 0ull);

        c->x[0] = sp;
        c->x[1] = sp + 0x68ull;
        c->x[2] = sp + 0x78ull;
        c->x[3] = (uint64_t)w22;
        uint64_t lr_cr = (line_al == 1u)
                             ? (is_u16 ? 0x0290c3acull : 0x0290aa88ull)
                             : (is_u16 ? 0x0290c450ull : 0x0290ab2cull);
        t30_call_calc_rect_impl(c, is_u16, lr_cr);

        float s9 = m_ldf32(m, (uint32_t)sp + 0x70u) - m_ldf32(m, (uint32_t)sp + 0x68u);
#ifdef GAME_HOT_HLE_STANDALONE
        uint64_t lr_dt = (line_al == 1u)
                             ? (is_u16 ? 0x0290c3c0ull : 0x0290aa9cull)
                             : (is_u16 ? 0x0290c464ull : 0x0290ab40ull);
        c->x[0] = sp;
        t30_call(c, 0x02902200ull, lr_dt);
#endif
        if (line_al == 1u) {
            float a = s8 * 0.5f;
            float b = s9 * 0.5f;
            if (m_ld8(m, (uint32_t)x19 + 0x60u) != 0u) {
                a = ceilf(a);
                b = ceilf(b);
            }
            m_stf32(m, (uint32_t)x19 + 0x14u, m_ldf32(m, (uint32_t)x21) + (a - b));
        } else {
            m_stf32(m, (uint32_t)x19 + 0x14u, (s8 - s9) + m_ldf32(m, (uint32_t)x21));
        }
    } else {
        m_st32(m, (uint32_t)x19 + 0x14u, m_ld32(m, (uint32_t)x21));
    }

    float s9_y = m_ldf32(m, (uint32_t)x20);
    if (((~m_ld32(m, (uint32_t)x19 + 0x50u)) & 0x300u) != 0u) {
#ifndef GAME_HOT_HLE_STANDALONE
        uint64_t fnt = m_ld64(m, (uint32_t)x19 + 0x28u);
        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)fnt) + 0x30u);
        c->x[0] = fnt;
        t30_call(c, fn, 0x02902310ull);
        s9_y = s9_y + (m_ldf32(m, (uint32_t)x19 + 0x10u) * (float)(int32_t)(uint32_t)c->x[0]);
#else
        c->x[0] = x19;
        t30_call(c, 0x029022f0ull, is_u16 ? 0x0290c49cull : 0x0290ab78ull);
        s9_y = s9_y + t30_u32_to_f32(t30_v_get_u32(c, 0u));
#endif
    }
    m_stf32(m, (uint32_t)x19 + 0x18u, s9_y);

    v_set_u32_zero_hi(c, 0u, t30_f32_to_u32(s8));
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 93. 0x0290a7d0: nn::font::TextWriterBase<char>::AdjustCursor (245 insns, COLD)
void hle_game_0290a7d0(Cpu *c) {
    t30_adjust_cursor_common(c, 0);
}

// 94. 0x0290c0f0: nn::font::TextWriterBase<uint16_t>::AdjustCursor (246 insns, HOT0)
void hle_game_0290c0f0(Cpu *c) {
    t30_adjust_cursor_common(c, 1);
}

// Shared implementation for 0x02909e90 (PrintImpl<char>) & 0x0290b7b0 (PrintImpl<u16>)
ACNH_ALWAYS_INLINE void t30_print_impl_common(Cpu *c, int is_u16) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x200ull;
    c->sp             = sp;

    uint64_t x19      = c->x[0];
    uint64_t x20      = c->x[1];
    uint32_t len32    = (uint32_t)c->x[2];
    int32_t  line_cnt = (int32_t)(uint32_t)c->x[3];
    uint64_t line_x   = c->x[4];
    uint64_t line_w   = c->x[5];

    uint32_t skip_kern = (m_ld8(m, (uint32_t)x19 + 0x38u) != 0u &&
                          m_ld8(m, (uint32_t)x19 + 0x63u) != 0u) ? 1u : 0u;

    m_st32(m, (uint32_t)sp + 0xecu, m_ld32(m, (uint32_t)x19 + 0x14u));
    float s9 = m_ldf32(m, (uint32_t)x19 + 0x18u);
    m_stf32(m, (uint32_t)sp + 0xe8u, s9);

    float    s11     = m_ldf32(m, (uint32_t)x19 + 0x3cu);
    int64_t  len64   = (int64_t)(int32_t)len32;
    uint64_t end_ptr = x20 + (uint64_t)(is_u16 ? (len64 << 1) : len64);

    // 1. TagProcessor::BeginPrintWhole (vt[+0x50])
    {
        uint64_t tp = m_ld64(m, (uint32_t)x19 + 0x58u);
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)tp) + 0x50u);
        c->x[0] = tp;
        c->x[1] = x19;
        c->x[2] = x20;
        c->x[3] = end_ptr;
        t30_call(c, fn, is_u16 ? 0x0290b848ull : 0x02909f2cull);
    }

    // 2. AdjustCursor
    c->x[0] = x19;
    c->x[1] = sp + 0xecull;
    c->x[2] = sp + 0xe8ull;
    c->x[3] = x20;
    c->x[4] = (uint64_t)len32;
    if (is_u16) {
        t30_call_hle(c, hle_game_0290c0f0, 0x0290c0f0ull, 0x0290b860ull);
    } else {
        t30_call_hle(c, hle_game_0290a7d0, 0x0290a7d0ull, 0x02909f44ull);
    }
    float s8     = t30_u32_to_f32(t30_v_get_u32(c, 0u));
    float orig_y = m_ldf32(m, (uint32_t)x19 + 0x18u);

    // 3. Init PrintContext at [sp + 0xb8 .. 0xe7]
    uint64_t reader_va = sp + 0xa0ull;
    uint64_t ctx_va    = sp + 0xb8ull;
    m_st64(m, (uint32_t)ctx_va + 0x00u, x19);
    m_st64(m, (uint32_t)ctx_va + 0x08u, x20);
    m_st64(m, (uint32_t)ctx_va + 0x10u, end_ptr);
    m_st32(m, (uint32_t)ctx_va + 0x18u, m_ld32(m, (uint32_t)sp + 0xecu));
    m_st32(m, (uint32_t)ctx_va + 0x1cu, m_ld32(m, (uint32_t)sp + 0xe8u));
    m_st32(m, (uint32_t)ctx_va + 0x20u, m_ld32(m, (uint32_t)x19 + 0x0cu));
    m_st32(m, (uint32_t)ctx_va + 0x24u, m_ld32(m, (uint32_t)x19 + 0x10u));
    m_st64(m, (uint32_t)ctx_va + 0x28u, 0ull);

    if (line_cnt != 0) {
        float lx0 = (line_cnt >= 1) ? m_ldf32(m, (uint32_t)line_x) : 0.0f;
        m_stf32(m, (uint32_t)x19 + 0x14u, lx0);
    }

    // 4. Init CharStrmReader at [sp + 0xa0 .. 0xb7]
    t30_font_init_strm_reader(c, m_ld64(m, (uint32_t)x19 + 0x28u), reader_va, is_u16,
                              is_u16 ? 0x0290b8c8ull : 0x02909fa4ull);
    m_st64(m, (uint32_t)reader_va, x20);

    // 5. TagProcessor::BeginPrint (vt[+0x30])
    {
        uint64_t tp = m_ld64(m, (uint32_t)x19 + 0x58u);
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)tp) + 0x30u);
        c->x[0] = tp;
        c->x[1] = ctx_va;
        t30_call(c, fn, is_u16 ? 0x0290b8e0ull : 0x02909fbcull);
    }

    // 6. Read first char
    uint32_t w26     = t30_char_strm_read_next(c, reader_va, is_u16 ? 0x0290b8fcull : 0x02909fd8ull);
    uint64_t cur_ptr = m_ld64(m, (uint32_t)reader_va);
    int64_t  adv0    = is_u16 ? (((int64_t)(cur_ptr - x20)) >> 1) : (int64_t)(cur_ptr - x20);

    if (adv0 <= len64) {
        const float flt_max = t30_u32_to_f32(0x7f7fffffu);
        uint32_t no_limit   = (s11 < flt_max) ? 0u : 1u;
        int32_t  line_idx   = 0;
        uint32_t has_prev   = 0u;
        float    s15        = 0.0f;
        uint64_t sp50_prev  = x20;
        uint64_t sp28_line  = x20;

        for (;;) {
            uint32_t at_line_start = (line_idx >= line_cnt && sp50_prev == sp28_line) ? 1u : 0u;
            int64_t  lidx64        = (int64_t)line_idx;
            uint32_t w27_fl        = (~has_prev) & 1u;
            uint32_t w24_nowrap    = at_line_start | no_limit;

        reprocess_char_print:
            if (w26 <= 0x1fu) {
                m_st64(m, (uint32_t)ctx_va + 0x08u, cur_ptr);
                m_st32(m, (uint32_t)ctx_va + 0x28u, w27_fl);

                if (at_line_start == 0u && (s11 < flt_max) && w26 != 0x0au) {
                    memcpy(m + (uint32_t)sp + 0x70u, m + (uint32_t)ctx_va, 0x30u);
                    memcpy(m + (uint32_t)sp + 0xf0u, m + (uint32_t)x19, 0x68u);
                    m_st64(m, (uint32_t)sp + 0x70u, sp + 0xf0ull);
                    m_st64(m, (uint32_t)sp + 0x60u, 0ull);
                    m_st64(m, (uint32_t)sp + 0x68u, 0ull);

                    uint64_t tp = m_ld64(m, (uint32_t)x19 + 0x58u);
                    uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)tp) + 0x20u);
                    c->x[0] = tp;
                    c->x[1] = sp + 0x60ull;
                    c->x[2] = sp + 0x70ull;
                    c->x[3] = (uint64_t)w26;
                    t30_call(c, fn, is_u16 ? 0x0290ba1cull : 0x0290a0fcull);

                    float pw = m_ldf32(m, (uint32_t)sp + 0x68u) - m_ldf32(m, (uint32_t)sp + 0x60u);
                    int do_wrap = 0;
                    if (pw > 0.0f) {
                        float dx  = m_ldf32(m, (uint32_t)sp + 0x104u) -
                                    m_ldf32(m, (uint32_t)ctx_va + 0x18u);
                        float ext = (line_idx < line_cnt)
                                        ? m_ldf32(m, (uint32_t)(line_w + ((uint64_t)lidx64 << 2)))
                                        : 0.0f;
                        if (dx > (m_ldf32(m, (uint32_t)x19 + 0x3cu) + ext)) {
                            do_wrap = 1;
                        }
                    }

                    if (do_wrap) {
                        w26 = 0x0au;
                        m_st32(m, (uint32_t)ctx_va + 0x2cu, 0u);
                        m_st64(m, (uint32_t)reader_va, sp50_prev);
#ifdef GAME_HOT_HLE_STANDALONE
                        c->x[0] = sp + 0xf0ull;
                        t30_call(c, 0x02902200ull, is_u16 ? 0x0290ba80ull : 0x0290a160ull);
#endif
                        cur_ptr = m_ld64(m, (uint32_t)reader_va);
                        int64_t adv = is_u16 ? (((int64_t)(cur_ptr - x20)) >> 1)
                                             : (int64_t)(cur_ptr - x20);
                        if (adv <= len64) {
                            goto reprocess_char_print;
                        }
                        break;
                    }
#ifdef GAME_HOT_HLE_STANDALONE
                    c->x[0] = sp + 0xf0ull;
                    t30_call(c, 0x02902200ull, is_u16 ? 0x0290bb1cull : 0x0290a1fcull);
#endif
                }

                // TagProcessor::Process (vt[+0x18])
                uint32_t tp_ret;
                {
                    uint64_t tp = m_ld64(m, (uint32_t)x19 + 0x58u);
                    uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)tp) + 0x18u);
                    c->x[0] = tp;
                    c->x[1] = (uint64_t)w26;
                    c->x[2] = ctx_va;
                    t30_call(c, fn, is_u16 ? 0x0290bc08ull : 0x0290a2e8ull);
                    tp_ret = (uint32_t)c->x[0];
                }

                float s15_tag = m_ldf32(m, (uint32_t)x19 + 0x14u);
                float s12_tag = m_ldf32(m, (uint32_t)sp + 0xecu);

                if (w26 == 0x0au && m_ld8(m, (uint32_t)x19 + 0x61u) == 0u) {
                    m_st32(m, (uint32_t)ctx_va + 0x2cu, 0u);
                    if (m_ld8(m, (uint32_t)x19 + 0x62u) != 0u) {
                        float    saved_cy = m_ldf32(m, (uint32_t)x19 + 0x18u);
                        uint64_t r_str    = m_ld64(m, (uint32_t)reader_va);
                        m_st64(m, (uint32_t)sp + 0x60u, r_str);
                        m_st64(m, (uint32_t)sp + 0x70u, 0ull);
                        m_st64(m, (uint32_t)sp + 0x78u, 0ull);
                        memcpy(m + (uint32_t)sp + 0xf0u, m + (uint32_t)x19, 0x68u);
                        m_st64(m, (uint32_t)sp + 0x104u, 0ull);

                        uint32_t rem_len = is_u16
                                               ? (len32 - (uint32_t)((r_str - x20) >> 1))
                                               : (len32 + (uint32_t)(x20 - r_str));
                        c->x[0] = sp + 0xf0ull;
                        c->x[1] = sp + 0x70ull;
                        c->x[2] = sp + 0x60ull;
                        c->x[3] = (uint64_t)rem_len;
                        t30_call_calc_rect_impl(c, is_u16, is_u16 ? 0x0290bca4ull : 0x0290a380ull);

                        float rh = m_ldf32(m, (uint32_t)sp + 0x7cu) - m_ldf32(m, (uint32_t)sp + 0x74u);
#ifdef GAME_HOT_HLE_STANDALONE
                        c->x[0] = sp + 0xf0ull;
                        t30_call(c, 0x02902200ull, is_u16 ? 0x0290bcb8ull : 0x0290a394ull);
#endif
                        uint64_t tp = m_ld64(m, (uint32_t)x19 + 0x58u);
                        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)tp) + 0x28u);
                        c->x[0] = tp;
                        c->x[1] = x19;
                        t30_call(c, fn, is_u16 ? 0x0290bcccull : 0x0290a3a8ull);
                        float lh = t30_u32_to_f32(t30_v_get_u32(c, 0u));
                        m_stf32(m, (uint32_t)x19 + 0x18u, saved_cy + (rh - lh));
                    }
                }

                if (tp_ret == 1u) {
                    has_prev = 0u;
                } else if (tp_ret == 2u) {
                    has_prev = 1u;
                } else if (tp_ret == 3u) {
                    int64_t next_lidx = lidx64 + 1;
                    line_idx          = (int32_t)next_lidx;
                    float lx = (line_idx < line_cnt)
                                   ? m_ldf32(m, (uint32_t)(line_x + ((uint64_t)next_lidx << 2)))
                                   : 0.0f;
                    uint32_t al = m_ld32(m, (uint32_t)x19 + 0x50u) & 3u;
                    if (al == 1u || al == 2u) {
                        uint64_t c_str = m_ld64(m, (uint32_t)ctx_va + 0x08u);
                        m_st64(m, (uint32_t)sp + 0x60u, c_str);
                        m_st64(m, (uint32_t)sp + 0x70u, 0ull);
                        m_st64(m, (uint32_t)sp + 0x78u, 0ull);
                        memcpy(m + (uint32_t)sp + 0xf0u, m + (uint32_t)x19, 0x68u);
                        m_st64(m, (uint32_t)sp + 0x104u, 0ull);

                        uint32_t rem_len = is_u16
                                               ? (len32 - (uint32_t)((c_str - x20) >> 1))
                                               : (len32 + (uint32_t)(x20 - c_str));
                        c->x[0] = sp + 0xf0ull;
                        c->x[1] = sp + 0x70ull;
                        c->x[2] = sp + 0x60ull;
                        c->x[3] = (uint64_t)rem_len;
                        uint64_t lr_cr = (al == 1u)
                                             ? (is_u16 ? 0x0290bdd4ull : 0x0290a4acull)
                                             : (is_u16 ? 0x0290bef4ull : 0x0290a5c8ull);
                        t30_call_calc_rect_impl(c, is_u16, lr_cr);

                        float lw = m_ldf32(m, (uint32_t)sp + 0x78u) - m_ldf32(m, (uint32_t)sp + 0x70u);
#ifdef GAME_HOT_HLE_STANDALONE
                        uint64_t lr_dt = (al == 1u)
                                             ? (is_u16 ? 0x0290bde8ull : 0x0290a4c0ull)
                                             : (is_u16 ? 0x0290bf08ull : 0x0290a5dcull);
                        c->x[0] = sp + 0xf0ull;
                        t30_call(c, 0x02902200ull, lr_dt);
#endif
                        float dx;
                        if (al == 1u) {
                            float a = s8 * 0.5f;
                            float b = lw * 0.5f;
                            if (m_ld8(m, (uint32_t)x19 + 0x60u) != 0u) {
                                a = ceilf(a);
                                b = ceilf(b);
                            }
                            dx = a - b;
                        } else {
                            dx = s8 - lw;
                        }
                        float nx = lx + (m_ldf32(m, (uint32_t)ctx_va + 0x18u) + dx);
                        m_stf32(m, (uint32_t)x19 + 0x14u, nx);
                    } else {
                        float cx0 = m_ldf32(m, (uint32_t)ctx_va + 0x18u);
                        float d   = m_ldf32(m, (uint32_t)x19 + 0x14u) - cx0;
                        if (s8 < d) {
                            s8 = d;
                        }
                        m_stf32(m, (uint32_t)x19 + 0x14u, lx + cx0);
                    }
                    has_prev = 0u;
                    if (s11 < flt_max) {
                        sp28_line = m_ld64(m, (uint32_t)reader_va);
                    }
                } else if (tp_ret == 4u) {
                    break;
                }

                cur_ptr = m_ld64(m, (uint32_t)ctx_va + 0x08u);
                s15     = s15_tag - s12_tag;
                m_st64(m, (uint32_t)reader_va, cur_ptr);
            } else {
                if (t30_is_drawable_char(c, w26, is_u16 ? 0x0290ba90ull : 0x0290a170ull) != 0u) {
                    uint32_t saved_y_bits = m_ld32(m, (uint32_t)x19 + 0x18u);
                    float    s10          = 0.0f;
                    if (skip_kern == 0u) {
                        int32_t k = t30_font_get_kerning(c, m_ld64(m, (uint32_t)x19 + 0x28u),
                                                         m_ld32(m, (uint32_t)ctx_va + 0x2cu), w26,
                                                         is_u16 ? 0x0290bab8ull : 0x0290a198ull);
                        s10 = m_ldf32(m, (uint32_t)x19 + 0x0cu) * (float)k;
                    }

                    // Font::GetGlyph (vt[+0x90])
                    {
                        uint64_t fnt = m_ld64(m, (uint32_t)x19 + 0x28u);
                        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)fnt) + 0x90u);
                        c->x[0] = fnt;
                        c->x[1] = sp + 0xf0ull;
                        c->x[2] = (uint64_t)w26;
                        t30_call(c, fn, is_u16 ? 0x0290badcull : 0x0290a1bcull);
                    }

                    uint32_t g_w = m_ld16(m, (uint32_t)sp + 0x100u);
                    uint32_t g_m = m_ld16(m, (uint32_t)sp + 0x106u);
                    if (g_w > g_m) {
                        w26     = t30_char_strm_read_next(c, reader_va,
                                                          is_u16 ? 0x0290bb08ull : 0x0290a1e8ull);
                        cur_ptr = m_ld64(m, (uint32_t)reader_va);
                        int64_t adv = is_u16 ? (((int64_t)(cur_ptr - x20)) >> 1)
                                             : (int64_t)(cur_ptr - x20);
                        if (adv <= len64) {
                            goto reprocess_char_print;
                        }
                        break;
                    }

                    float s0_sp = ((has_prev & 1u) != 0u)
                                      ? (s15 + m_ldf32(m, (uint32_t)x19 + 0x40u))
                                      : s15;
                    float s0_cw;
                    if (m_ld8(m, (uint32_t)x19 + 0x38u) != 0u) {
                        s0_cw = s0_sp + m_ldf32(m, (uint32_t)x19 + 0x20u);
                    } else {
                        float gw = (float)(uint32_t)m_ld16(m, (uint32_t)sp + 0xfcu);
                        s0_cw    = s0_sp + (m_ldf32(m, (uint32_t)x19 + 0x0cu) * gw);
                    }
                    float s12 = s10 + s0_cw;

                    float s0_tr = 0.0f;
                    if (skip_kern == 0u) {
                        int32_t kt = t30_font_get_kerning(c, m_ld64(m, (uint32_t)x19 + 0x28u),
                                                          w26, 0u,
                                                          is_u16 ? 0x0290bb6cull : 0x0290a24cull);
                        s0_tr = m_ldf32(m, (uint32_t)x19 + 0x0cu) * (float)kt;
                    }
                    float s1_tot = s12 + s0_tr;

                    if (w24_nowrap == 0u) {
                        float ext = (line_idx < line_cnt)
                                        ? m_ldf32(m, (uint32_t)(line_w + ((uint64_t)lidx64 << 2)))
                                        : 0.0f;
                        if (s1_tot > (m_ldf32(m, (uint32_t)x19 + 0x3cu) + ext)) {
                            m_st32(m, (uint32_t)ctx_va + 0x2cu, 0u);
                            w26 = 0x0au;
                            m_st64(m, (uint32_t)reader_va, sp50_prev);
                            cur_ptr = m_ld64(m, (uint32_t)reader_va);
                            int64_t adv = is_u16 ? (((int64_t)(cur_ptr - x20)) >> 1)
                                                 : (int64_t)(cur_ptr - x20);
                            if (adv <= len64) {
                                goto reprocess_char_print;
                            }
                            break;
                        }
                    }

                    float cx = m_ldf32(m, (uint32_t)x19 + 0x14u);
                    if ((has_prev & 1u) != 0u) {
                        cx = m_ldf32(m, (uint32_t)x19 + 0x40u) + cx;
                        m_stf32(m, (uint32_t)x19 + 0x14u, cx);
                    }
                    s15 = s1_tot - s0_tr;
                    m_stf32(m, (uint32_t)x19 + 0x14u, s10 + cx);

                    int32_t base_pos;
                    {
                        uint64_t fnt = m_ld64(m, (uint32_t)x19 + 0x28u);
                        uint64_t fn  = m_ld64(m, m_ldp32(m, (uint32_t)fnt) + 0xc0u);
                        c->x[0] = fnt;
                        t30_call(c, fn, is_u16 ? 0x0290be3cull : 0x0290a514ull);
                        base_pos = (int32_t)(uint32_t)c->x[0];
                    }

                    int32_t dy_i = -(base_pos + (int32_t)(int16_t)m_ld16(m, (uint32_t)sp + 0x118u));
                    float   ny   = m_ldf32(m, (uint32_t)x19 + 0x18u) +
                                   (m_ldf32(m, (uint32_t)x19 + 0x10u) * (float)dy_i);
                    m_stf32(m, (uint32_t)x19 + 0x18u, ny);

                    c->x[0] = x19;
                    c->x[1] = sp + 0xf0ull;
                    t30_call_hle(c, hle_game_02902330, 0x02902330ull, is_u16 ? 0x0290be6cull : 0x0290a544ull);

                    m_st32(m, (uint32_t)x19 + 0x18u, saved_y_bits);
                    cur_ptr = m_ld64(m, (uint32_t)reader_va);
                    m_st32(m, (uint32_t)ctx_va + 0x2cu, w26);
                    has_prev = 1u;
                }
            }

            if (s11 < flt_max) {
                sp50_prev = cur_ptr;
            }
            w26     = t30_char_strm_read_next(c, reader_va, is_u16 ? 0x0290bf98ull : 0x0290a66cull);
            cur_ptr = m_ld64(m, (uint32_t)reader_va);
            int64_t adv = is_u16 ? (((int64_t)(cur_ptr - x20)) >> 1) : (int64_t)(cur_ptr - x20);
            if (adv > len64) {
                break;
            }
        }
    }

    // 7. Epilogue: trailing kerning, final max width, cursor_y restore, EndPrint + EndPrintWhole
    float cx_fin;
    if (skip_kern != 0u) {
        cx_fin = m_ldf32(m, (uint32_t)x19 + 0x14u);
    } else {
        int32_t k = t30_font_get_kerning(c, m_ld64(m, (uint32_t)x19 + 0x28u),
                                         m_ld32(m, (uint32_t)ctx_va + 0x2cu), 0u,
                                         is_u16 ? 0x0290bfd0ull : 0x0290a6a4ull);
        cx_fin = m_ldf32(m, (uint32_t)x19 + 0x14u) + (m_ldf32(m, (uint32_t)x19 + 0x0cu) * (float)k);
        m_stf32(m, (uint32_t)x19 + 0x14u, cx_fin);
    }

    {
        float d = cx_fin - m_ldf32(m, (uint32_t)ctx_va + 0x18u);
        if (s8 < d) {
            s8 = d;
        }
    }

    uint32_t vflag = m_ld32(m, (uint32_t)x19 + 0x50u) & 0x300u;
    if (vflag != 0x100u && vflag != 0x200u) {
        s9 = (s9 - orig_y) + m_ldf32(m, (uint32_t)x19 + 0x18u);
    }
    m_stf32(m, (uint32_t)x19 + 0x18u, s9);

    {
        uint64_t tp = m_ld64(m, (uint32_t)x19 + 0x58u);
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)tp) + 0x38u);
        c->x[0] = tp;
        c->x[1] = ctx_va;
        t30_call(c, fn, is_u16 ? 0x0290c03cull : 0x0290a710ull);
    }
    {
        uint64_t tp = m_ld64(m, (uint32_t)x19 + 0x58u);
        uint64_t fn = m_ld64(m, m_ldp32(m, (uint32_t)tp) + 0x58u);
        c->x[0] = tp;
        c->x[1] = x19;
        c->x[2] = x20;
        c->x[3] = end_ptr;
        t30_call(c, fn, is_u16 ? 0x0290c058ull : 0x0290a72cull);
    }

    v_set_u32_zero_hi(c, 0u, t30_f32_to_u32(s8));
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 95. 0x02909e90: nn::font::TextWriterBase<char>::PrintImpl (589 insns, COLD)
void hle_game_02909e90(Cpu *c) {
    t30_print_impl_common(c, 0);
}

// 96. 0x0290b7b0: nn::font::TextWriterBase<uint16_t>::PrintImpl (567 insns, HOT0)
void hle_game_0290b7b0(Cpu *c) {
    t30_print_impl_common(c, 1);
}

// ============================================================================
// Wave G Eng 3 — Group 1: 0x02910cb0 (AnimTransformBasic::AnimatePaneImpl) +
// 6 hot callees (0x0292df90, 0x0292e210, 0x0293d030, 0x0293d070, 0x0293e610,
// 0x0293e7a0) + 0x02911eb0 (AnimateExtUserDataImpl)
// ============================================================================

ACNH_ALWAYS_INLINE int32_t t30_strcmp_guest(Cpu *c, uint64_t a, uint64_t b, uint64_t ret_lr) {
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(a != 0ull && b != 0ull, 1)) {
        const uint8_t *m = c->mem;
        return (int32_t)strcmp((const char *)(m + (uint32_t)a), (const char *)(m + (uint32_t)b));
    }
#endif
    c->x[0] = a;
    c->x[1] = b;
    t30_call(c, 0x0320f030ull, ret_lr);
    return (int32_t)(uint32_t)c->x[0];
}

// Common exact implementation for 0x0292df90 (const) and 0x0292e210 (mut)
ACNH_ALWAYS_INLINE uint64_t t30_pane_find_ext_data(const uint8_t *m, uint64_t pane, int32_t kind) {
    if (m_ld32(m, (uint32_t)pane + 0x60u) == 0u) {
        return 0ull;
    }
    uint64_t p_a8 = m_ld64(m, (uint32_t)pane + 0xa8u);
    uint64_t base = p_a8 + 0xcull;
    uint32_t off0 = m_ld32(m, (uint32_t)p_a8 + 0x10u);
    uint32_t off1 = m_ld32(m, (uint32_t)(base + (uint64_t)off0) + 4u);
    uint32_t sum1 = off1 + off0;
    uint64_t tbl  = base + (uint64_t)sum1;
    if (m_ld32(m, (uint32_t)tbl) != 0x15u) {
        return 0ull;
    }
    int32_t idx = (kind > 15) ? (kind - 9) : kind;
    int8_t slot = (int8_t)m_ld8(m, (uint32_t)(tbl + (uint64_t)(int64_t)idx) + 4u);
    if (slot < 0) {
        return 0ull;
    }
    uint64_t slot_off = (uint64_t)off0 + ((uint64_t)(uint8_t)slot << 2);
    uint32_t off2     = m_ld32(m, (uint32_t)(base + slot_off) + 4u);
    uint32_t sum2     = off2 + off0;
    return base + (uint64_t)sum2;
}

// 97. 0x0292df90: nn::ui2d::Pane::FindExtData (const, 30 insns, pure leaf)
void hle_game_0292df90(Cpu *c) {
    c->x[0] = t30_pane_find_ext_data(c->mem, c->x[0], (int32_t)(uint32_t)c->x[1]);
}

// 98. 0x0292e210: nn::ui2d::Pane::FindExtData (mut, 29 insns, pure leaf)
void hle_game_0292e210(Cpu *c) {
    c->x[0] = t30_pane_find_ext_data(c->mem, c->x[0], (int32_t)(uint32_t)c->x[1]);
}

// 99. 0x0293d030: nn::ui2d::TextBox::SetPerCharTransformParam (15 insns, pure leaf)
void hle_game_0293d030(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t tb = (uint32_t)c->x[0];
    uint32_t w1 = (uint32_t)c->x[1];
    if (w1 == 1u) {
        m_st32(m, m_ldp32(m, tb + 0x150u) + 4u, t30_v_get_u32(c, 0u));
    } else if (w1 == 0u) {
        m_st32(m, m_ldp32(m, tb + 0x150u), t30_v_get_u32(c, 0u));
    }
    m_st16(m, tb + 0x114u, (uint16_t)(m_ld16(m, tb + 0x114u) | 4u));
}

// 100. 0x0293d070: nn::ui2d::TextBox::GetPerCharTransformParam (11 insns, pure leaf)
void hle_game_0293d070(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t tb      = (uint32_t)c->x[0];
    uint32_t w1      = (uint32_t)c->x[1];
    uint32_t bits    = 0u;
    if (w1 == 0u) {
        bits = m_ld32(m, m_ldp32(m, tb + 0x150u));
    } else if (w1 == 1u) {
        bits = m_ld32(m, m_ldp32(m, tb + 0x150u) + 4u);
    }
    v_set_u32_zero_hi(c, 0u, bits);
}

// 101. 0x0293e610: nn::ui2d::detail::HermiteCurveEval (98 insns, pure FP leaf)
void hle_game_0293e610(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t keys    = c->x[0];
    uint32_t count   = (uint32_t)c->x[1];
    float    frame   = t30_u32_to_f32(t30_v_get_u32(c, 0u));

    if (count == 1u || m_ldf32(m, (uint32_t)keys) >= frame) {
        v_set_u32_zero_hi(c, 0u, m_ld32(m, (uint32_t)keys + 4u));
        return;
    }

    int64_t  last64 = (int64_t)(int32_t)count - 1ll;
    uint32_t last32 = (uint32_t)last64;
    uint32_t p_last = (uint32_t)(keys + (uint64_t)(last64 * 12ll));
    if (m_ldf32(m, p_last) <= frame) {
        v_set_u32_zero_hi(c, 0u, m_ld32(m, p_last + 4u));
        return;
    }

    uint32_t idx_lo;
    uint32_t idx_hi;
    if (count == 2u) {
        idx_lo = 0u;
        idx_hi = last32;
    } else {
        int32_t lo = 0;
        int32_t hi = (int32_t)last32;
        do {
            int32_t sum = lo + hi;
            int32_t mid = (sum < 0 ? sum + 1 : sum) >> 1;
            float   km  = m_ldf32(m, (uint32_t)(keys + (uint64_t)((int64_t)mid * 12ll)));
            if (km < frame) {
                lo = mid;
            } else {
                hi = mid;
            }
        } while (lo != hi - 1 && lo != hi);
        idx_lo = (uint32_t)lo;
        idx_hi = (uint32_t)hi;
    }

    uint32_t p_hi    = (uint32_t)(keys + (uint64_t)idx_hi * 12ull);
    float    t_hi    = m_ldf32(m, p_hi);
    float    diff    = frame - t_hi;
    float    eps_neg = t30_u32_to_f32(0xba83126fu); // -0.001f [0x039d5bb8]
    float    eps_pos = t30_u32_to_f32(0x3a83126fu); // +0.001f [0x039d6404]
    if (diff > eps_neg && diff < eps_pos) {
        if (idx_hi < last32) {
            uint32_t nxt  = idx_hi + 1u;
            uint32_t p_nx = (uint32_t)(keys + (uint64_t)nxt * 12ull);
            if (t_hi == m_ldf32(m, p_nx)) {
                v_set_u32_zero_hi(c, 0u, m_ld32(m, p_nx + 4u));
                return;
            }
        }
        v_set_u32_zero_hi(c, 0u, m_ld32(m, p_hi + 4u));
        return;
    }

    uint32_t p_lo = (uint32_t)(keys + (uint64_t)idx_lo * 12ull);
    float s2_t0 = m_ldf32(m, p_lo);
    float s3_v0 = m_ldf32(m, p_lo + 4u);
    float s4_m0 = m_ldf32(m, p_lo + 8u);
    float s5_v1 = m_ldf32(m, p_hi + 4u);
    float s6_m1 = m_ldf32(m, p_hi + 8u);

    float dt    = t_hi - s2_t0;
    float t     = frame - s2_t0;
    float invdt = 1.0f / dt;
    float t2    = t * t;
    float s7    = t2 * invdt;
    float u2    = invdt * s7;
    float s17   = t * u2;
    float u2_3  = u2 * 3.0f;
    float u3    = invdt * s17;
    float u3_2  = u3 + u3;
    float s18   = u3_2 - u2_3;
    float h01   = u2_3 - u3_2;
    float h00   = s18 + 1.0f;
    float term0 = s3_v0 * h00;
    float term1 = s5_v1 * h01;
    float acc1  = term1 + term0;
    float s7_2  = s7 + s7;
    float h10_b = s17 - s7_2;
    float h10   = t + h10_b;
    float term2 = s4_m0 * h10;
    float acc2  = term2 + acc1;
    float h11   = s17 - s7;
    float term3 = s6_m1 * h11;
    float res   = term3 + acc2;
    v_set_u32_zero_hi(c, 0u, t30_f32_to_u32(res));
}

// 102. 0x0293e7a0: nn::ui2d::detail::EasingCurveEval (29i + tail 0x0293e820 317i)
void hle_game_0293e7a0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t curve   = c->x[0];
    float    frame   = t30_u32_to_f32(t30_v_get_u32(c, 0u));
    uint32_t cnt     = m_ld16(m, (uint32_t)curve);

    uint64_t seg = 0ull;
    float    s2_start = 0.0f;
    float    s5_dur   = 0.0f;
    for (uint32_t i = 0u; i < cnt; i++) {
        uint64_t cand = curve + (uint64_t)m_ld32(m, (uint32_t)curve + 4u + (i << 2));
        float st  = m_ldf32(m, (uint32_t)cand + 0x10u);
        float dur = m_ldf32(m, (uint32_t)cand + 0x14u);
        float end = st + dur;
        if (st <= frame && end >= frame) {
            seg      = cand;
            s2_start = st;
            s5_dur   = dur;
            break;
        }
    }
    if (seg == 0ull) {
        c->v[0] = c->v[1];
        return;
    }

    uint8_t mode    = m_ld8(m, (uint32_t)seg);
    float   v_start = m_ldf32(m, (uint32_t)seg + 8u);
    float   v_end   = m_ldf32(m, (uint32_t)seg + 12u);
    float   dt      = frame - s2_start;
    float   ratio   = dt / s5_dur;
    float   cl_dt   = t30_fmaxnm_f32(dt, 0.0f);
    if (cl_dt > s5_dur) {
        cl_dt = s5_dur;
    }
    float cl_ratio = t30_fmin_f32(t30_fmaxnm_f32(ratio, 0.0f), 1.0f);

    // Inline tail 0x0293e820(mode, cl_dt, s5_dur, cl_ratio, v_start, v_end)
    uint64_t saved_lr = c->x[30];
    float s8  = v_start;
    float s9  = s5_dur;
    float s1  = cl_dt;
    float s2  = cl_ratio;
    float s11 = v_end - v_start;
    float res = 0.0f;

    switch (mode) {
    case 0u: // Linear
        res = (s11 * s2) + s8;
        break;
    case 1u: { // SineIn
        float pi  = m_ldf32(m, m_ldp32(m, 0x04317900u));
        float ang = (pi * 0.5f) * s2;
        v_set_u32_zero_hi(c, 0u, t30_f32_to_u32(ang));
        t30_call(c, 0x0320e590ull, 0x0293e984ull);
        float cv = t30_u32_to_f32(t30_v_get_u32(c, 0u));
        res = s11 + (s8 - (s11 * cv));
        break;
    }
    case 2u: { // SineOut
        float pi  = m_ldf32(m, m_ldp32(m, 0x04317900u));
        float ang = (pi * 0.5f) * s2;
        v_set_u32_zero_hi(c, 0u, t30_f32_to_u32(ang));
        t30_call(c, 0x0320e580ull, 0x0293ea5cull);
        float sv = t30_u32_to_f32(t30_v_get_u32(c, 0u));
        res = (s11 * sv) + s8;
        break;
    }
    case 3u: { // SineInOut
        float pi   = m_ldf32(m, m_ldp32(m, 0x04317900u));
        float hneg = s11 * -0.5f;
        float ang  = pi * s2;
        v_set_u32_zero_hi(c, 0u, t30_f32_to_u32(ang));
        t30_call(c, 0x0320e590ull, 0x0293ea80ull);
        float cv = t30_u32_to_f32(t30_v_get_u32(c, 0u));
        res = s8 + (hneg * (cv + -1.0f));
        break;
    }
    case 4u: { // CubicIn
        float p0 = s11 * s2;
        float p1 = p0 * s2;
        res = (p1 * s2) + s8;
        break;
    }
    case 5u: { // CubicOut
        float t  = s2 + -1.0f;
        float t2 = t * t;
        float t3 = t * t2;
        res = (s11 * (t3 + 1.0f)) + s8;
        break;
    }
    case 6u: { // CubicInOut
        float t = s1 / (s9 * 0.5f);
        if (!(t < 1.0f)) {
            float u  = t + -2.0f;
            float h  = s11 * 0.5f;
            float u2 = u * u;
            float u3 = u * u2;
            res = (h * (u3 + 2.0f)) + s8;
        } else {
            float h  = s11 * 0.5f;
            float p1 = t * h;
            float p2 = t * p1;
            float p3 = t * p2;
            res = p3 + s8;
        }
        break;
    }
    case 7u: { // QuintIn
        float t  = s1 / s9;
        float t2 = t * t;
        float t3 = t * t2;
        float t4 = t * t3;
        float t5 = t * t4;
        res = (s11 * t5) + s8;
        break;
    }
    case 8u: { // QuintOut
        float t  = (s1 / s9) + -1.0f;
        float t2 = t * t;
        float t3 = t * t2;
        float t4 = t * t3;
        float t5 = t * t4;
        res = (s11 * (t5 + 1.0f)) + s8;
        break;
    }
    case 9u: { // QuintInOut
        float t = s1 / (s9 * 0.5f);
        if (!(t < 1.0f)) {
            float u  = t + -2.0f;
            float h  = s11 * 0.5f;
            float u2 = u * u;
            float u3 = u * u2;
            float u4 = u * u3;
            float u5 = u * u4;
            res = (h * (u5 + 2.0f)) + s8;
        } else {
            float h  = s11 * 0.5f;
            float p1 = t * h;
            float p2 = t * p1;
            float p3 = t * p2;
            float p4 = t * p3;
            float p5 = t * p4;
            res = p5 + s8;
        }
        break;
    }
    case 10u: { // BackIn
        float t  = s1 / s9;
        float c1 = t30_u32_to_f32(0x402ce6b0u); // 2.70158005f
        float c2 = t30_u32_to_f32(0xbfd9cd60u); // -1.70158005f
        float p1 = t * s11;
        float p2 = t * p1;
        float q  = (t * c1) + c2;
        res = (q * p2) + s8;
        break;
    }
    case 11u: { // BackOut
        float t  = (s1 / s9) + -1.0f;
        float c1 = t30_u32_to_f32(0x402ce6b0u); // 2.70158005f
        float c2 = t30_u32_to_f32(0x3fd9cd60u); // +1.70158005f
        float t2 = t * t;
        float q  = (t * c1) + c2;
        res = (s11 * ((t2 * q) + 1.0f)) + s8;
        break;
    }
    case 12u: { // BackInOut
        float t  = s1 / (s9 * 0.5f);
        float c1 = t30_u32_to_f32(0x406612ffu); // 3.59490943f
        if (!(t < 1.0f)) {
            float c2 = t30_u32_to_f32(0x402612ffu); // +2.59490943f
            float u  = t + -2.0f;
            float h  = s11 * 0.5f;
            float u2 = u * u;
            float q  = (u * c1) + c2;
            res = (h * ((u2 * q) + 2.0f)) + s8;
        } else {
            float c2 = t30_u32_to_f32(0xc02612ffu); // -2.59490943f
            float h  = s11 * 0.5f;
            float t2 = t * t;
            float q  = (t * c1) + c2;
            res = (h * (t2 * q)) + s8;
        }
        break;
    }
    case 13u: { // ElasticIn
        if (s1 == 0.0f) {
            res = s8;
        } else {
            float u = s1 / s9;
            if (u == 1.0f) {
                res = s11 + s8;
            } else {
                float  p   = s9 * t30_u32_to_f32(0x3e99999au);
                float  s15 = p * -0.25f;
                float  s13 = u + -1.0f;
                double d0  = (double)s13 * 10.0;
                double d11 = (double)s11;
                v_set_u64_zero_hi(c, 0u, t30_f64_to_u64(d0));
                t30_call(c, 0x032101d0ull, 0x0293e8c4ull);
                double d_exp = t30_u64_to_f64(t30_v_get_u64(c, 0u));
                d11          = d_exp * d11;
                float  pi    = m_ldf32(m, m_ldp32(m, 0x04317900u));
                float  s_arg = (s13 * s9) + s15;
                double d_pi2 = (double)pi + (double)pi;
                double d_sa  = (d_pi2 * (double)s_arg) / (double)p;
                v_set_u64_zero_hi(c, 0u, t30_f64_to_u64(d_sa));
                t30_call(c, 0x032101e0ull, 0x0293e8f8ull);
                double d_sin = t30_u64_to_f64(t30_v_get_u64(c, 0u));
                res = s8 - (float)(d11 * d_sin);
            }
        }
        break;
    }
    case 14u: { // ElasticOut
        if (s1 == 0.0f) {
            res = s8;
        } else {
            float u = s1 / s9;
            if (u == 1.0f) {
                res = s11 + s8;
            } else {
                float  p   = s9 * t30_u32_to_f32(0x3e99999au);
                float  s14 = p * -0.25f;
                double d0  = (double)u * -10.0;
                v_set_u64_zero_hi(c, 0u, t30_f64_to_u64(d0));
                t30_call(c, 0x032101d0ull, 0x0293eb38ull);
                double d_exp = t30_u64_to_f64(t30_v_get_u64(c, 0u));
                float  pi    = m_ldf32(m, m_ldp32(m, 0x04317900u));
                float  s_arg = (u * s9) + s14;
                double d_pi2 = (double)pi + (double)pi;
                double d_sa  = (d_pi2 * (double)s_arg) / (double)p;
                v_set_u64_zero_hi(c, 0u, t30_f64_to_u64(d_sa));
                t30_call(c, 0x032101e0ull, 0x0293eb6cull);
                double d_sin = t30_u64_to_f64(t30_v_get_u64(c, 0u));
                res = s11 + ((s11 * (float)(d_exp * d_sin)) + s8);
            }
        }
        break;
    }
    case 15u: { // ElasticInOut
        if (s1 == 0.0f) {
            res = s8;
        } else {
            float u = s1 / (s9 * 0.5f);
            if (u == 2.0f) {
                res = s11 + s8;
            } else {
                float  p   = (s9 * t30_u32_to_f32(0x3e99999au)) * 1.5f;
                float  s12 = p * 0.25f;
                float  s14 = u + -1.0f;
                double d1  = (double)s14;
                float  amp;
                if (u < 1.0f) {
                    v_set_u64_zero_hi(c, 0u, t30_f64_to_u64(d1 * 10.0));
                    t30_call(c, 0x032101d0ull, 0x0293ec90ull);
                    double d_exp = t30_u64_to_f64(t30_v_get_u64(c, 0u));
                    amp = (s11 * (float)d_exp) * -0.5f;
                } else {
                    v_set_u64_zero_hi(c, 0u, t30_f64_to_u64(d1 * -10.0));
                    t30_call(c, 0x032101d0ull, 0x0293ecb0ull);
                    double d_exp = t30_u64_to_f64(t30_v_get_u64(c, 0u));
                    s8  = s11 + s8;
                    amp = (s11 * (float)d_exp) * 0.5f;
                }
                float  pi    = m_ldf32(m, m_ldp32(m, 0x04317900u));
                float  s_arg = (s14 * s9) - s12;
                double d_pi2 = (double)pi + (double)pi;
                double d_sa  = (d_pi2 * (double)s_arg) / (double)p;
                v_set_u64_zero_hi(c, 0u, t30_f64_to_u64(d_sa));
                t30_call(c, 0x032101e0ull, 0x0293ecf0ull);
                double d_sin = t30_u64_to_f64(t30_v_get_u64(c, 0u));
                res = s8 + (amp * (float)d_sin);
            }
        }
        break;
    }
    case 16u:
    case 17u:
    case 18u:
        res = 0.0f;
        break;
    default:
        c->x[0] = 0x039b9d8full;
        c->x[1] = 0x039b9d8full;
        c->x[2] = 0ull;
        t30_call(c, 0x0320ff00ull, 0x0293ed14ull);
        res = 0.0f;
        break;
    }

    c->x[30] = saved_lr;
    v_set_u32_zero_hi(c, 0u, t30_f32_to_u32(res));
}

// Helper for 0x02910cb0 FSMA static RTTI guard init (0x02911230 / 0x02911324)
static void t30_anim_ensure_parts_rtti(Cpu *c, uint64_t guard_va, uint64_t rtti_va, int site) {
    uint8_t *m = c->mem;
    if ((t30_ldarb(m, (uint32_t)guard_va) & 1u) != 0u) {
        return;
    }
    c->x[0] = guard_va;
    t30_call(c, 0x0320e3e0ull, site ? 0x0291132cull : 0x02911238ull);
    if ((uint32_t)c->x[0] == 0u) {
        return;
    }
    uint64_t g2 = m_ld64(m, 0x0430e060u);
    if ((t30_ldarb(m, (uint32_t)g2) & 1u) == 0u) {
        c->x[0] = g2;
        t30_call(c, 0x0320e3e0ull, site ? 0x02911364ull : 0x02911270ull);
        if ((uint32_t)c->x[0] != 0u) {
            m_st64(m, m_ldp32(m, 0x0430e068u), 0ull);
            c->x[0] = g2;
            t30_call(c, 0x0320e3f0ull, site ? 0x02911380ull : 0x0291128cull);
        }
    }
    m_st64(m, (uint32_t)rtti_va, m_ld64(m, 0x0430e068u));
    c->x[0] = guard_va;
    t30_call(c, 0x0320e3f0ull, site ? 0x02911354ull : 0x02911260ull);
}

// 103. 0x02910cb0: nn::ui2d::AnimTransformBasic::AnimatePaneImpl (630 insns, #1 Live-X-Ray PC!)
void hle_game_02910cb0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint64_t self = c->x[0];
    uint64_t x20  = c->x[1]; // Pane*
    uint64_t x2   = c->x[2]; // ResAnimationContent*

    uint8_t kind = m_ld8(m, (uint32_t)x2 + 0x1du);
    uint32_t hdr_off = (kind == 4u || kind == 2u) ? m_ld32(m, (uint32_t)x2 + 0x20u) : 0x20u;
    uint32_t n_tags  = m_ld8(m, (uint32_t)x2 + 0x1cu);
    if (n_tags == 0u) {
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t tags_arr = x2 + (uint64_t)hdr_off;
    uint64_t x24_grd  = m_ld64(m, 0x0430e180u);
    uint64_t x25_rtti = m_ld64(m, 0x0430e188u);

    const float c_0p1    = t30_u32_to_f32(0x3dcccccdU); // 0.1f [0x039d5e88]
    const float c_255    = 255.0f;                      // [0x039d6060]
    const float c_eps_p  = t30_u32_to_f32(0x3a83126fu); // +0.001f [0x039d6404]
    const float c_eps_n  = t30_u32_to_f32(0xba83126fu); // -0.001f [0x039d5bb8]

    for (uint32_t t_idx = 0u; t_idx < n_tags; t_idx++) {
        uint32_t tag_off = m_ld32(m, (uint32_t)(tags_arr + ((uint64_t)t_idx << 2)));
        uint64_t x26     = x2 + (uint64_t)tag_off;
        uint32_t fourcc  = m_ld32(m, (uint32_t)x26);
        uint64_t x14     = x26 + 8ull;

        if (fourcc == 0x41504c46u) {
            // 'FLPA': Pane SRT animation (hottest tag on the island!)
            uint32_t n_sub = m_ld8(m, (uint32_t)x26 + 4u);
            if (n_sub != 0u) {
                uint32_t frame_bits = m_ld32(m, (uint32_t)self + 0x20u);
                for (uint32_t i = 0u; i < n_sub; i++) {
                    uint64_t x22 = x26 + (uint64_t)m_ld32(m, (uint32_t)(x14 + ((uint64_t)i << 2)));
                    uint8_t  ct  = m_ld8(m, (uint32_t)x22 + 2u);
                    uint64_t dat = x22 + (uint64_t)m_ld32(m, (uint32_t)x22 + 8u);
                    if (ct == 3u) {
                        uint8_t idx = m_ld8(m, (uint32_t)x22 + 1u);
                        v_set_u32_zero_hi(c, 0u, frame_bits);
                        v_set_u32_zero_hi(c, 1u, m_ld32(m, (uint32_t)x20 + 0x30u + ((uint32_t)idx << 2)));
                        c->x[0] = dat;
                        t30_call_hle(c, hle_game_0293e7a0, 0x0293e7a0ull, 0x02910f18ull);
                    } else {
                        v_set_u32_zero_hi(c, 0u, frame_bits);
                        c->x[0] = dat;
                        c->x[1] = m_ld16(m, (uint32_t)x22 + 4u);
                        t30_call_hle(c, hle_game_0293e610, 0x0293e610ull, 0x02910f28ull);
                    }
                    uint8_t dst_idx = m_ld8(m, (uint32_t)x22 + 1u);
                    m_st32(m, (uint32_t)x20 + 0x30u + ((uint32_t)dst_idx << 2), t30_v_get_u32(c, 0u));
                    m_st8(m, (uint32_t)x20 + 0x58u, (uint8_t)(m_ld8(m, (uint32_t)x20 + 0x58u) | 0x10u));
                }
            }
        } else if (fourcc == 0x49564c46u) {
            // 'FLVI': Pane visibility step-key animation
            uint32_t n_sub = m_ld8(m, (uint32_t)x26 + 4u);
            if (n_sub != 0u) {
                float frame = m_ldf32(m, (uint32_t)self + 0x20u);
                for (uint32_t i = 0u; i < n_sub; i++) {
                    uint64_t x10   = x26 + (uint64_t)m_ld32(m, (uint32_t)(x14 + ((uint64_t)i << 2)));
                    uint32_t n_key = m_ld16(m, (uint32_t)x10 + 4u);
                    uint64_t keys  = x10 + (uint64_t)m_ld32(m, (uint32_t)x10 + 8u);
                    uint64_t elem;
                    uint32_t last = n_key - 1u;
                    if (last == 0u || m_ldf32(m, (uint32_t)keys) >= frame) {
                        elem = keys;
                    } else if (m_ldf32(m, (uint32_t)(keys + ((uint64_t)last << 3))) <= frame) {
                        elem = keys + ((uint64_t)last << 3);
                    } else {
                        int32_t lo;
                        int32_t hi;
                        if (n_key == 2u) {
                            lo = 0;
                            hi = 1;
                        } else {
                            lo = 0;
                            hi = (int32_t)last;
                            do {
                                int32_t sum = hi + lo;
                                int32_t mid = (sum < 0 ? sum + 1 : sum) >> 1;
                                float   km  = m_ldf32(m, (uint32_t)(keys + (uint64_t)((int64_t)mid << 3)));
                                if (km > frame) {
                                    hi = mid;
                                } else {
                                    lo = mid;
                                }
                            } while (lo != hi && lo != hi - 1);
                        }
                        float d = frame - m_ldf32(m, (uint32_t)(keys + (uint64_t)((int64_t)hi << 3)));
                        int64_t pick = (d < c_eps_p && d > c_eps_n) ? (int64_t)hi : (int64_t)lo;
                        elem = keys + (uint64_t)(pick << 3);
                    }
                    uint16_t vis = m_ld16(m, (uint32_t)elem + 4u);
                    uint8_t  fl  = (uint8_t)(m_ld8(m, (uint32_t)x20 + 0x58u) & 0xfeu);
                    m_st8(m, (uint32_t)x20 + 0x58u, (uint8_t)(fl | (vis != 0u ? 1u : 0u)));
                }
            }
        } else if (fourcc == 0x43564c46u) {
            // 'FLVC': Vertex color animation
            uint32_t n_sub = m_ld8(m, (uint32_t)x26 + 4u);
            if (n_sub != 0u) {
                uint32_t frame_bits = m_ld32(m, (uint32_t)self + 0x20u);
                for (uint32_t i = 0u; i < n_sub; i++) {
                    uint64_t x22 = x26 + (uint64_t)m_ld32(m, (uint32_t)(x14 + ((uint64_t)i << 2)));
                    uint8_t  ct  = m_ld8(m, (uint32_t)x22 + 2u);
                    uint64_t dat = x22 + (uint64_t)m_ld32(m, (uint32_t)x22 + 8u);
                    if (ct == 3u) {
                        c->x[0] = x20;
                        c->x[1] = m_ld8(m, (uint32_t)x22 + 1u);
                        t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x30u), 0x02911418ull);
                        float cur_c = (float)(uint32_t)(c->x[0] & 0xffu);
                        v_set_u32_zero_hi(c, 0u, frame_bits);
                        v_set_u32_zero_hi(c, 1u, t30_f32_to_u32(cur_c));
                        c->x[0] = dat;
                        t30_call_hle(c, hle_game_0293e7a0, 0x0293e7a0ull, 0x0291142cull);
                    } else {
                        v_set_u32_zero_hi(c, 0u, frame_bits);
                        c->x[0] = dat;
                        c->x[1] = m_ld16(m, (uint32_t)x22 + 4u);
                        t30_call_hle(c, hle_game_0293e610, 0x0293e610ull, 0x02911440ull);
                    }
                    float v = t30_u32_to_f32(t30_v_get_u32(c, 0u)) + 0.5f;
                    v = t30_fmin_f32(t30_fmax_f32(v, 0.0f), c_255);
                    uint32_t w2_val = (uint32_t)t30_fcvtzs_i32_f32(v);
                    c->x[0] = x20;
                    c->x[1] = m_ld8(m, (uint32_t)x22 + 1u);
                    c->x[2] = (uint64_t)w2_val;
                    t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x38u), 0x02911464ull);
                }
            }
        } else if (fourcc == 0x544d4c46u) {
            // 'FLMT': ExtData kind 3 animation
            uint32_t n_sub = m_ld8(m, (uint32_t)x26 + 4u);
            if (n_sub != 0u) {
                uint32_t frame_bits = m_ld32(m, (uint32_t)self + 0x20u);
                for (uint32_t i = 0u; i < n_sub; i++) {
                    uint64_t x22 = x26 + (uint64_t)m_ld32(m, (uint32_t)(x14 + ((uint64_t)i << 2)));
                    uint8_t  ct  = m_ld8(m, (uint32_t)x22 + 2u);
                    uint64_t dat = x22 + (uint64_t)m_ld32(m, (uint32_t)x22 + 8u);
                    if (ct == 3u) {
                        uint8_t idx = m_ld8(m, (uint32_t)x22 + 1u);
                        c->x[0] = x20;
                        c->x[1] = 3ull;
                        t30_call_hle(c, hle_game_0292df90, 0x0292df90ull, 0x02910e3cull);
                        uint32_t cur_bits = m_ld32(m, (uint32_t)c->x[0] + 0x18u + ((uint32_t)idx << 2));
                        v_set_u32_zero_hi(c, 0u, frame_bits);
                        v_set_u32_zero_hi(c, 1u, cur_bits);
                        c->x[0] = dat;
                        t30_call_hle(c, hle_game_0293e7a0, 0x0293e7a0ull, 0x02910e54ull);
                    } else {
                        v_set_u32_zero_hi(c, 0u, frame_bits);
                        c->x[0] = dat;
                        c->x[1] = m_ld16(m, (uint32_t)x22 + 4u);
                        t30_call_hle(c, hle_game_0293e610, 0x0293e610ull, 0x02910e68ull);
                    }
                    uint32_t val_bits = t30_v_get_u32(c, 0u);
                    uint8_t  dst_idx  = m_ld8(m, (uint32_t)x22 + 1u);
                    c->x[0] = x20;
                    c->x[1] = 3ull;
                    t30_call_hle(c, hle_game_0292e210, 0x0292e210ull, 0x02910e7cull);
                    if (c->x[0] != 0ull) {
                        m_st32(m, (uint32_t)c->x[0] + 0x18u + ((uint32_t)dst_idx << 2), val_bits);
                    }
                }
            }
        } else if (fourcc == 0x53504c46u) {
            // 'FLPS': ExtData kind 6 animation
            uint32_t n_sub = m_ld8(m, (uint32_t)x26 + 4u);
            if (n_sub != 0u) {
                uint32_t frame_bits = m_ld32(m, (uint32_t)self + 0x20u);
                for (uint32_t i = 0u; i < n_sub; i++) {
                    uint64_t x22 = x26 + (uint64_t)m_ld32(m, (uint32_t)(x14 + ((uint64_t)i << 2)));
                    uint8_t  ct  = m_ld8(m, (uint32_t)x22 + 2u);
                    uint64_t dat = x22 + (uint64_t)m_ld32(m, (uint32_t)x22 + 8u);
                    if (ct == 3u) {
                        uint8_t idx = m_ld8(m, (uint32_t)x22 + 1u);
                        c->x[0] = x20;
                        c->x[1] = 6ull;
                        t30_call_hle(c, hle_game_0292df90, 0x0292df90ull, 0x029114c0ull);
                        uint32_t cur_bits = (c->x[0] != 0ull)
                                                ? m_ld32(m, (uint32_t)c->x[0] + 0x1cu + ((uint32_t)idx << 2))
                                                : 0u;
                        v_set_u32_zero_hi(c, 0u, frame_bits);
                        v_set_u32_zero_hi(c, 1u, cur_bits);
                        c->x[0] = dat;
                        t30_call_hle(c, hle_game_0293e7a0, 0x0293e7a0ull, 0x029114dcull);
                    } else {
                        v_set_u32_zero_hi(c, 0u, frame_bits);
                        c->x[0] = dat;
                        c->x[1] = m_ld16(m, (uint32_t)x22 + 4u);
                        t30_call_hle(c, hle_game_0293e610, 0x0293e610ull, 0x029114f4ull);
                    }
                    uint32_t val_bits = t30_v_get_u32(c, 0u);
                    uint8_t  dst_idx  = m_ld8(m, (uint32_t)x22 + 1u);
                    c->x[0] = x20;
                    c->x[1] = 6ull;
                    t30_call_hle(c, hle_game_0292e210, 0x0292e210ull, 0x02911508ull);
                    if (c->x[0] != 0ull) {
                        m_st32(m, (uint32_t)c->x[0] + 0x1cu + ((uint32_t)dst_idx << 2), val_bits);
                    }
                }
            }
        } else if (fourcc == 0x54434c46u) {
            // 'FLCT': TextBox Per-Character Transform animation
            uint32_t n_sub = m_ld8(m, (uint32_t)x26 + 4u);
            if (n_sub != 0u) {
                uint32_t frame_bits = m_ld32(m, (uint32_t)self + 0x20u);
                for (uint32_t i = 0u; i < n_sub; i++) {
                    uint64_t x22 = x26 + (uint64_t)m_ld32(m, (uint32_t)(x14 + ((uint64_t)i << 2)));
                    uint8_t  ct  = m_ld8(m, (uint32_t)x22 + 2u);
                    uint64_t dat = x22 + (uint64_t)m_ld32(m, (uint32_t)x22 + 8u);
                    if (ct == 3u) {
                        c->x[0] = x20;
                        c->x[1] = m_ld8(m, (uint32_t)x22 + 1u);
                        t30_call_hle(c, hle_game_0293d070, 0x0293d070ull, 0x02911600ull);
                        c->v[1] = c->v[0];
                        v_set_u32_zero_hi(c, 0u, frame_bits);
                        c->x[0] = dat;
                        t30_call_hle(c, hle_game_0293e7a0, 0x0293e7a0ull, 0x02911610ull);
                    } else {
                        v_set_u32_zero_hi(c, 0u, frame_bits);
                        c->x[0] = dat;
                        c->x[1] = m_ld16(m, (uint32_t)x22 + 4u);
                        t30_call_hle(c, hle_game_0293e610, 0x0293e610ull, 0x02911624ull);
                    }
                    c->x[0] = x20;
                    c->x[1] = m_ld8(m, (uint32_t)x22 + 1u);
                    t30_call_hle(c, hle_game_0293d030, 0x0293d030ull, 0x02911630ull);
                }
            }
        } else if (fourcc == 0x4e574c46u) {
            // 'FLWN': Window inflation animation
            uint32_t n_sub = m_ld8(m, (uint32_t)x26 + 4u);
            if (n_sub != 0u) {
                uint32_t frame_bits = m_ld32(m, (uint32_t)self + 0x20u);
                static const uint32_t k_wn_off[4] = { 0xdeu, 0xe0u, 0xdau, 0xdcu };
                for (uint32_t i = 0u; i < n_sub; i++) {
                    uint64_t x22 = x26 + (uint64_t)m_ld32(m, (uint32_t)(x14 + ((uint64_t)i << 2)));
                    uint64_t dat = x22 + (uint64_t)m_ld32(m, (uint32_t)x22 + 8u);
                    v_set_u32_zero_hi(c, 0u, frame_bits);
                    c->x[0] = dat;
                    c->x[1] = m_ld16(m, (uint32_t)x22 + 4u);
                    t30_call_hle(c, hle_game_0293e610, 0x0293e610ull, 0x02911560ull);
                    uint8_t idx = m_ld8(m, (uint32_t)x22 + 1u);
                    if (idx <= 3u) {
                        int32_t iv = t30_fcvtzs_i32_f32(t30_u32_to_f32(t30_v_get_u32(c, 0u)));
                        if (iv < 0) iv = 0;
                        m_st16(m, (uint32_t)x20 + k_wn_off[idx], (uint16_t)(uint32_t)iv);
                    }
                }
            }
        } else if (fourcc == 0x53444c46u) {
            // 'FLDS': Drop shadow animation (ExtData kind 4)
            uint32_t n_sub = m_ld8(m, (uint32_t)x26 + 4u);
            if (n_sub != 0u) {
                uint32_t frame_bits = m_ld32(m, (uint32_t)self + 0x20u);
                for (uint32_t i = 0u; i < n_sub; i++) {
                    uint64_t x22 = x26 + (uint64_t)m_ld32(m, (uint32_t)(x14 + ((uint64_t)i << 2)));
                    uint64_t dat = x22 + (uint64_t)m_ld32(m, (uint32_t)x22 + 8u);
                    v_set_u32_zero_hi(c, 0u, frame_bits);
                    c->x[0] = dat;
                    c->x[1] = m_ld16(m, (uint32_t)x22 + 4u);
                    t30_call_hle(c, hle_game_0293e610, 0x0293e610ull, 0x029110bcull);
                    uint32_t val_bits = t30_v_get_u32(c, 0u);
                    uint8_t  dst_idx  = m_ld8(m, (uint32_t)x22 + 1u);
                    c->x[0] = x20;
                    c->x[1] = 4ull;
                    t30_call_hle(c, hle_game_0292e210, 0x0292e210ull, 0x029110d0ull);
                    if (c->x[0] != 0ull) {
                        m_st32(m, (uint32_t)c->x[0] + 0x20u + ((uint32_t)dst_idx << 2), val_bits);
                    }
                }
            }
        } else if (fourcc == 0x414d5346u) {
            // 'FSMA': State Machine Action trigger
            uint32_t n_sub = m_ld8(m, (uint32_t)x26 + 4u);
            if (n_sub != 0u) {
                float frame = m_ldf32(m, (uint32_t)self + 0x20u);
                for (uint32_t sub = 0u; sub < n_sub; sub++) {
                    uint64_t blk  = x26 + (uint64_t)m_ld32(m, (uint32_t)(x14 + ((uint64_t)sub << 2)));
                    uint64_t list = blk + (uint64_t)m_ld32(m, (uint32_t)blk + 8u);
                    uint32_t n_ev = m_ld16(m, (uint32_t)list);
                    for (uint32_t ev = 0u; ev < n_ev; ev++) {
                        uint64_t act = list + (uint64_t)m_ld32(m, (uint32_t)(list + 4ull + ((uint64_t)ev << 2)));
                        float t0 = m_ldf32(m, (uint32_t)act + 0x10u);
                        float t1 = t0 + c_0p1;
                        if (!(t0 <= frame && t1 >= frame)) {
                            continue;
                        }
                        uint64_t s_arr = m_ld64(m, (uint32_t)act + 8u);
                        uint64_t s0_va = m_ld64(m, (uint32_t)s_arr);
                        if (s0_va == 0ull && m_ld64(m, (uint32_t)s_arr + 8u) == 0ull &&
                            m_ld64(m, (uint32_t)s_arr + 0x10u) == 0ull) {
                            continue;
                        }
                        uint64_t ext13 = 0ull;
                        if (t30_strcmp_guest(c, s0_va, 0x0398f78aull, 0x02911150ull) != 0) {
                            t30_anim_ensure_parts_rtti(c, x24_grd, x25_rtti, 1);
                            c->x[0] = x20;
                            t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x10u), 0x0291116cull);
                            uint64_t rtti = c->x[0];
                            while (rtti != x25_rtti) {
                                rtti = m_ld64(m, (uint32_t)rtti);
                            }
                            uint64_t p_e8 = m_ld64(m, (uint32_t)x20 + 0xe8u);
                            c->x[0] = m_ld64(m, (uint32_t)p_e8 + 0x18u);
                            c->x[1] = 0x13ull;
                            t30_call_hle(c, hle_game_0292df90, 0x0292df90ull, 0x02911190ull);
                            ext13 = c->x[0];
                        } else {
                            uint64_t cur = x20;
                            uint64_t found = 0ull;
                            while (cur != 0ull) {
                                if (t30_strcmp_guest(c, cur + 0xb0ull, 0x03921d39ull, 0x0291129cull) == 0) {
                                    c->x[0] = cur;
                                    c->x[1] = 0x13ull;
                                    t30_call_hle(c, hle_game_0292df90, 0x0292df90ull, 0x029112acull);
                                    if (c->x[0] != 0ull && m_ld64(m, (uint32_t)c->x[0] + 8u) != 0ull) {
                                        found = cur;
                                        break;
                                    }
                                }
                                t30_anim_ensure_parts_rtti(c, x24_grd, x25_rtti, 0);
                                c->x[0] = cur;
                                t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)cur) + 0x10u), 0x029112d0ull);
                                uint64_t rtti = c->x[0];
                                int is_parts = 0;
                                while (rtti != 0ull) {
                                    if (rtti == x25_rtti) {
                                        is_parts = 1;
                                        break;
                                    }
                                    rtti = m_ld64(m, (uint32_t)rtti);
                                }
                                if (is_parts) {
                                    uint64_t p_e8 = m_ld64(m, (uint32_t)cur + 0xe8u);
                                    c->x[0] = m_ld64(m, (uint32_t)p_e8 + 0x18u);
                                    c->x[1] = 0x13ull;
                                    t30_call_hle(c, hle_game_0292df90, 0x0292df90ull, 0x029112f8ull);
                                    if (c->x[0] != 0ull && m_ld64(m, (uint32_t)c->x[0] + 8u) != 0ull) {
                                        found = cur;
                                        break;
                                    }
                                }
                                cur = m_ld64(m, (uint32_t)cur + 0x18u);
                            }
                            if (found != 0ull) {
                                c->x[0] = found;
                                c->x[1] = 0x13ull;
                                t30_call_hle(c, hle_game_0292df90, 0x0292df90ull, 0x0291131cull);
                                ext13 = c->x[0];
                            }
                        }
                        if (ext13 == 0ull) {
                            continue;
                        }
                        uint64_t sm = m_ld64(m, (uint32_t)ext13 + 8u);
                        if (sm == 0ull) {
                            continue;
                        }
                        uint32_t op = (uint32_t)m_ld8(m, (uint32_t)act) - 0x10u;
                        if (op >= 3u) {
                            c->x[0] = 0x039b9d8full;
                            c->x[1] = 0x039b9d8full;
                            c->x[2] = 0ull;
                            t30_call(c, 0x0320ff00ull, 0x0291169cull);
                            c->x[30] = saved_lr;
                            return;
                        }
                        uint64_t node = m_ld64(m, (uint32_t)sm + 0x98u);
                        if (node != sm + 0x90ull) {
                            uint64_t payload = m_ld64(m, (uint32_t)act + 8u);
                            uint64_t n_prev  = m_ld64(m, (uint32_t)node);
                            uint64_t n_next  = m_ld64(m, (uint32_t)node + 8u);
                            uint64_t nx_prev = m_ld64(m, (uint32_t)n_next);
                            uint64_t p0      = m_ld64(m, (uint32_t)payload);
                            uint64_t p1      = m_ld64(m, (uint32_t)payload + 8u);
                            uint64_t p2      = m_ld64(m, (uint32_t)payload + 0x10u);
                            m_st64(m, (uint32_t)n_prev + 8u, n_next);
                            n_prev = m_ld64(m, (uint32_t)node);
                            m_st64(m, (uint32_t)n_next, n_prev);
                            m_st64(m, (uint32_t)nx_prev + 8u, node);
                            m_st64(m, (uint32_t)node, nx_prev);
                            m_st32(m, (uint32_t)node + 0x10u, (op & 0xffu) + 8u);
                            m_st64(m, (uint32_t)node + 0x18u, p0);
                            m_st64(m, (uint32_t)node + 0x20u, p1);
                            m_st64(m, (uint32_t)node + 0x28u, p2);
                            m_st32(m, (uint32_t)node + 0x30u, 0u);
                            uint64_t dst_list = sm + 0x80ull;
                            uint64_t d_prev   = m_ld64(m, (uint32_t)dst_list);
                            m_st64(m, (uint32_t)node, d_prev);
                            m_st64(m, (uint32_t)nx_prev + 8u, dst_list);
                            d_prev = m_ld64(m, (uint32_t)dst_list);
                            m_st64(m, (uint32_t)d_prev + 8u, node);
                            m_st64(m, (uint32_t)dst_list, nx_prev);
                        }
                    }
                }
            }
        }
    }

    c->x[30] = saved_lr;
}

// 104. 0x02911eb0: nn::ui2d::AnimTransformBasic::AnimateExtUserDataImpl (77 insns)
void hle_game_02911eb0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint64_t self = c->x[0];
    uint64_t eud  = c->x[1];
    uint64_t x19  = c->x[2];

    uint8_t  kind    = m_ld8(m, (uint32_t)x19 + 0x1du);
    uint32_t hdr_off = (kind == 4u || kind == 2u) ? m_ld32(m, (uint32_t)x19 + 0x20u) : 0x20u;
    uint32_t n_tags  = m_ld8(m, (uint32_t)x19 + 0x1cu);
    if (n_tags == 0u) {
        return;
    }

    uint64_t saved_lr = c->x[30];
    uint64_t tags_arr = x19 + (uint64_t)hdr_off;
    for (uint32_t i = 0u; i < n_tags; i++) {
        uint32_t tag_off = m_ld32(m, (uint32_t)(tags_arr + ((uint64_t)i << 2)));
        uint64_t x25     = x19 + (uint64_t)tag_off;
        uint32_t n_sub   = m_ld8(m, (uint32_t)x25 + 4u);
        if (n_sub == 0u) {
            continue;
        }
        uint32_t frame_bits = m_ld32(m, (uint32_t)self + 0x20u);
        uint64_t sub_arr    = x25 + 8ull;
        for (uint32_t j = 0u; j < n_sub; j++) {
            uint64_t x28 = x25 + (uint64_t)m_ld32(m, (uint32_t)(sub_arr + ((uint64_t)j << 2)));
            uint64_t dat = x28 + (uint64_t)m_ld32(m, (uint32_t)x28 + 8u);
            uint8_t  ty  = m_ld8(m, (uint32_t)eud + 0xau);
            if (ty == 2u) {
                v_set_u32_zero_hi(c, 0u, frame_bits);
                c->x[0] = dat;
                c->x[1] = m_ld16(m, (uint32_t)x28 + 4u);
                t30_call_hle(c, hle_game_0293e610, 0x0293e610ull, 0x02911f94ull);
                uint32_t base = (uint32_t)eud + m_ld32(m, (uint32_t)eud + 4u);
                uint8_t  idx  = m_ld8(m, (uint32_t)x28);
                m_st32(m, base + ((uint32_t)idx << 2), t30_v_get_u32(c, 0u));
            } else if (ty == 1u) {
                v_set_u32_zero_hi(c, 0u, frame_bits);
                c->x[0] = dat;
                c->x[1] = m_ld16(m, (uint32_t)x28 + 4u);
                t30_call_hle(c, hle_game_0293e610, 0x0293e610ull, 0x02911f60ull);
                int32_t  iv   = t30_fcvtzs_i32_f32(t30_u32_to_f32(t30_v_get_u32(c, 0u)));
                uint32_t base = (uint32_t)eud + m_ld32(m, (uint32_t)eud + 4u);
                uint8_t  idx  = m_ld8(m, (uint32_t)x28);
                m_st32(m, base + ((uint32_t)idx << 2), (uint32_t)iv);
            }
        }
    }

    c->x[30] = saved_lr;
}

// ============================================================================
// Wave G Eng 3 — Group 3: 0x029165e0 & 0x029165f0 (DrawInfo::SetupShapeConstBuf)
// ============================================================================

// 105. 0x029165f0: nn::ui2d::DrawInfo::SetupShapeConstBuf (117i + 10i tail 0x02916e80, pure leaf)
void hle_game_029165f0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];
    uint32_t x2 = (uint32_t)c->x[2];
    uint32_t x3 = (uint32_t)c->x[3];
    int32_t  w4 = (int32_t)(uint32_t)c->x[4];
    uint64_t x5 = c->x[5];

    uint32_t s0_u = t30_v_get_u32(c, 0u);
    uint32_t s1_u = t30_v_get_u32(c, 1u);

    if (w4 >= 1 && x5 != 0ull) {
        if (s0_u == 0u && s1_u == 0u) {
            // Zero-offset fast path (99% of calls via 0x029165e0): copy finite non-(-0.0) UV
            // words raw with zero byte-swaps / zero FP adds (100% 0-ULP bit-exact!).
            for (uint32_t ch = 0u; ch < 3u; ch++) {
                int8_t idx = (int8_t)m_ld8(m, x0 + 0x188u + ch);
                if (idx < 0) break;
                if ((int32_t)idx < w4) {
                    uint32_t src = (uint32_t)x5 + ((uint32_t)(uint8_t)idx << 5);
                    uint32_t dst = x1 + 0xe0u + (ch << 6);
                    for (uint32_t v = 0u; v < 4u; v++) {
                        uint32_t so = src + (v << 3);
                        uint32_t doff = dst + (v << 4);
#ifdef __WIIU__
                        uint32_t r0 = *(const acnh_u32u *)(m + so + 0u);
                        uint32_t r1 = *(const acnh_u32u *)(m + so + 4u);
                        if (__builtin_expect(r0 != 0x00000080u && (r0 & 0x0000807fu) != 0x0000807fu &&
                                             r1 != 0x00000080u && (r1 & 0x0000807fu) != 0x0000807fu, 1)) {
                            *(acnh_u32u *)(m + doff + 0u) = r0;
                            *(acnh_u32u *)(m + doff + 4u) = r1;
                        } else {
                            m_stf32(m, doff + 0u, m_ldf32(m, so + 0u) + 0.0f);
                            m_stf32(m, doff + 4u, m_ldf32(m, so + 4u) + 0.0f);
                        }
#else
                        uint32_t u0 = m_ld32(m, so + 0u);
                        uint32_t u1 = m_ld32(m, so + 4u);
                        if (__builtin_expect(u0 != 0x80000000u && (u0 & 0x7f800000u) != 0x7f800000u &&
                                             u1 != 0x80000000u && (u1 & 0x7f800000u) != 0x7f800000u, 1)) {
                            m_st32(m, doff + 0u, u0);
                            m_st32(m, doff + 4u, u1);
                        } else {
                            m_stf32(m, doff + 0u, t30_u32_to_f32(u0) + 0.0f);
                            m_stf32(m, doff + 4u, t30_u32_to_f32(u1) + 0.0f);
                        }
#endif
                        m_st64(m, doff + 8u, 0x3f80000000000000ull);
                    }
                }
            }
        } else {
            float s0 = t30_u32_to_f32(s0_u);
            float s1 = t30_u32_to_f32(s1_u);
#ifdef __WIIU__
            T30PsVec4 off_v;
            off_v.f[0] = s0;
            off_v.f[1] = s1;
            off_v.f[2] = 0.0f;
            off_v.f[3] = 0.0f;
            for (uint32_t ch = 0u; ch < 3u; ch++) {
                int8_t idx = (int8_t)m_ld8(m, x0 + 0x188u + ch);
                if (idx < 0) break;
                if ((int32_t)idx < w4) {
                    uint32_t src = (uint32_t)x5 + ((uint32_t)(uint8_t)idx << 5);
                    uint32_t dst = x1 + 0xe0u + (ch << 6);
                    T30PsVec4 u01, u23;
                    t30_ps_stage_in4(m, src + 0x00u, &u01);
                    t30_ps_stage_in4(m, src + 0x10u, &u23);
                    double ov, v0, v1, v2, v3;
                    __asm__ volatile(
                        "psq_l  %[ov], 0(%[op]),  0, 0\n\t"
                        "psq_l  %[v0], 0(%[p01]), 0, 0\n\t"
                        "psq_l  %[v1], 8(%[p01]), 0, 0\n\t"
                        "psq_l  %[v2], 0(%[p23]), 0, 0\n\t"
                        "psq_l  %[v3], 8(%[p23]), 0, 0\n\t"
                        "ps_add %[v0], %[v0], %[ov]\n\t"
                        "ps_add %[v1], %[v1], %[ov]\n\t"
                        "ps_add %[v2], %[v2], %[ov]\n\t"
                        "ps_add %[v3], %[v3], %[ov]\n\t"
                        "psq_st %[v0], 0(%[p01]), 0, 0\n\t"
                        "psq_st %[v1], 8(%[p01]), 0, 0\n\t"
                        "psq_st %[v2], 0(%[p23]), 0, 0\n\t"
                        "psq_st %[v3], 8(%[p23]), 0, 0\n\t"
                        : [ov] "=&f"(ov), [v0] "=&f"(v0), [v1] "=&f"(v1),
                          [v2] "=&f"(v2), [v3] "=&f"(v3), "+m"(u01), "+m"(u23)
                        : [op] "b"(&off_v), [p01] "b"(&u01), [p23] "b"(&u23), "m"(off_v)
                    );
                    le_st32(m + dst + 0x00u, u01.u[0]); le_st32(m + dst + 0x04u, u01.u[1]);
                    m_st64(m, dst + 0x08u, 0x3f80000000000000ull);
                    le_st32(m + dst + 0x10u, u01.u[2]); le_st32(m + dst + 0x14u, u01.u[3]);
                    m_st64(m, dst + 0x18u, 0x3f80000000000000ull);
                    le_st32(m + dst + 0x20u, u23.u[0]); le_st32(m + dst + 0x24u, u23.u[1]);
                    m_st64(m, dst + 0x28u, 0x3f80000000000000ull);
                    le_st32(m + dst + 0x30u, u23.u[2]); le_st32(m + dst + 0x34u, u23.u[3]);
                    m_st64(m, dst + 0x38u, 0x3f80000000000000ull);
                }
            }
#else
            for (uint32_t ch = 0u; ch < 3u; ch++) {
                int8_t idx = (int8_t)m_ld8(m, x0 + 0x188u + ch);
                if (idx < 0) break;
                if ((int32_t)idx < w4) {
                    uint32_t src = (uint32_t)x5 + ((uint32_t)(uint8_t)idx << 5);
                    uint32_t dst = x1 + 0xe0u + (ch << 6);
                    for (uint32_t v = 0u; v < 4u; v++) {
                        m_stf32(m, dst + (v << 4) + 0u, m_ldf32(m, src + (v << 3) + 0u) + s0);
                        m_stf32(m, dst + (v << 4) + 4u, m_ldf32(m, src + (v << 3) + 4u) + s1);
                        m_st64(m,  dst + (v << 4) + 8u, 0x3f80000000000000ull);
                    }
                }
            }
#endif
        }
    }

    memcpy(m + x1 + 0x210u, m + x3, 8u);
    memcpy(m + x1 + 0x218u, m + x2, 8u);

    // Inline tail 0x02916e80(x0, x1 + 0x40) (10i pure leaf)
    if (m_ld8(m, x0 + 0x18bu) == 0u) {
        m_st8(m, x0 + 0x18bu, 1u);
        memcpy(m + x1 + 0x40u, m + x0 + 0x80u, 0x30u);
    }
}

// 106. 0x029165e0: nn::ui2d::DrawInfo::SetupShapeConstBufZeroOffset (3i -> 0x029165f0)
void hle_game_029165e0(Cpu *c) {
    v_set_u32_zero_hi(c, 0u, 0u);
    v_set_u32_zero_hi(c, 1u, 0u);
    hle_game_029165f0(c);
}

// ============================================================================
// Wave G Eng 3 — Group 4: 0x02da6c70 -> 0x02da4000 -> 0x02da5620/0x02da5710
// -> 0x02cb0660/0x02cb0710 -> 0x02cd51a0/0x02cd51e0 -> 0x02cd5680
// ============================================================================

// 107. 0x02da6c70: eui::DelegateJob::run (3 insns, COLD main_p7)
ACNH_HOT_O3 void hle_game_02da6c70(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t del     = c->x[0] + 0x78ull;
    uint64_t del_fn  = m_ld64(m, m_ldp32(m, (uint32_t)del));
#ifndef GAME_HOT_HLE_STANDALONE
    if (del_fn == 0x02da6410ull || del_fn == 0x02da6380ull) {
        uint64_t obj   = m_ld64(m, (uint32_t)del + 8u);
        uint64_t mfn   = m_ld64(m, (uint32_t)del + 0x10u);
        uint64_t delta = m_ld64(m, (uint32_t)del + 0x18u);
        if (obj != 0ull && ((delta & 1ull) | mfn) != 0ull) {
            uint64_t adj = obj + (uint64_t)((int64_t)delta >> 1);
            uint64_t tgt = ((delta & 1ull) != 0ull)
                               ? m_ld64(m, m_ldp32(m, (uint32_t)adj) + (uint32_t)mfn)
                               : mfn;
            c->x[0] = adj;
            if (tgt == 0x02da50f0ull) {
                hle_game_02da50f0(c);
            } else if (tgt == 0x02da5170ull) {
                hle_game_02da5170(c);
            } else if (tgt == 0x02da51f0ull) {
                hle_game_02da51f0(c);
            } else if (tgt == 0x02da4000ull) {
                hle_game_02da4000(c);
            } else if (tgt == 0x02da5620ull) {
                hle_game_02da5620(c);
            } else if (tgt == 0x02da5710ull) {
                hle_game_02da5710(c);
            } else {
                t30_tailcall(c, tgt);
            }
        }
        return;
    }
    if (del_fn == 0x010219d0ull) {
        return;
    }
#endif
    c->x[0] = del;
    t30_tailcall(c, del_fn);
}

// 108. 0x02da4000: eui::ScreenBase::calcJob (17 insns, COLD main_p7)
void hle_game_02da4000(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

    uint64_t v60 = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x60u);
    c->x[0] = x19;
#ifndef GAME_HOT_HLE_STANDALONE
    if (v60 == 0x02da5620ull) {
        c->x[30] = 0x02da401cull;
        hle_game_02da5620(c);
    } else {
        t30_call(c, v60, 0x02da401cull);
    }
#else
    t30_call(c, v60, 0x02da401cull);
#endif

    uint64_t va8 = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0xa8u);
#ifndef GAME_HOT_HLE_STANDALONE
    if (va8 != 0x02da5ee0ull) {
        c->x[0] = x19;
        t30_call(c, va8, 0x02da402cull);
    }
#else
    c->x[0] = x19;
    t30_call(c, va8, 0x02da402cull);
#endif

    uint64_t v68 = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x68u);
    c->x[0]  = x19;
    c->x[30] = saved_lr;
#ifndef GAME_HOT_HLE_STANDALONE
    if (v68 == 0x02da5710ull) {
        hle_game_02da5710(c);
    } else {
        t30_tailcall(c, v68);
    }
#else
    t30_tailcall(c, v68);
#endif
}

// 109. 0x02da5620: eui::Screen::calcPartsState (22 insns, COLD main_p7, 143 vtables)
void hle_game_02da5620(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self    = c->x[0];
    uint64_t head    = self + 0x1c8ull;
    uint64_t node    = m_ld64(m, (uint32_t)self + 0x1c8u); // reverse walk via prev (+0)
    if (node == head) {
        return;
    }
    uint64_t saved_lr = c->x[30];
    int64_t  off      = (int64_t)(int32_t)m_ld32(m, (uint32_t)self + 0x1dcu);
    uint64_t end_obj  = head - (uint64_t)off;
    uint64_t cur_obj  = node - (uint64_t)off;
    do {
        c->x[0] = cur_obj;
        t30_call_hle(c, hle_game_02cb0660, 0x02cb0660ull, 0x02da5658ull);
        uint64_t prev_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off));
        cur_obj = prev_node - (uint64_t)off;
    } while (cur_obj != end_obj);
    c->x[30] = saved_lr;
}

// 110. 0x02da5710: eui::Screen::calcPartsPost (23 insns, COLD main_p7)
void hle_game_02da5710(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t self    = c->x[0];
    uint64_t head    = self + 0x1c8ull;
    uint64_t node    = m_ld64(m, (uint32_t)self + 0x1d0u); // forward walk via next (+8)
    if (node == head) {
        return;
    }
    uint64_t saved_lr = c->x[30];
    int64_t  off      = (int64_t)(int32_t)m_ld32(m, (uint32_t)self + 0x1dcu);
    uint64_t end_obj  = head - (uint64_t)off;
    uint64_t cur_obj  = node - (uint64_t)off;
    do {
        c->x[0] = cur_obj;
        t30_call_hle(c, hle_game_02cb0710, 0x02cb0710ull, 0x02da5748ull);
        uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
        cur_obj = next_node - (uint64_t)off;
    } while (cur_obj != end_obj);
    c->x[30] = saved_lr;
}

// 111. 0x02cb0660: eui::Parts::calcStateRecursive (43 insns, COLD)
void hle_game_02cb0660(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

    // Walk state machines list forward (+0x60 head, +0x68 first, +0x74 offset)
    uint64_t sm_head = x19 + 0x60ull;
    uint64_t sm_node = m_ld64(m, (uint32_t)x19 + 0x68u);
    if (sm_node != sm_head) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + 0x74u);
        uint64_t end_obj = sm_head - (uint64_t)off;
        uint64_t cur_obj = sm_node - (uint64_t)off;
        do {
            c->x[0] = cur_obj;
            t30_call_hle(c, hle_game_02cd51a0, 0x02cd51a0ull, 0x02cb06a0ull);
            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    // Walk child parts list in reverse (+0x38 head, +0x38 prev, +0x4c offset)
    uint64_t ch_head = x19 + 0x38ull;
    uint64_t ch_node = m_ld64(m, (uint32_t)x19 + 0x38u);
    if (ch_node != ch_head) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + 0x4cu);
        uint64_t end_obj = ch_head - (uint64_t)off;
        uint64_t cur_obj = ch_node - (uint64_t)off;
        do {
            c->x[0] = cur_obj;
            t30_call_hle(c, hle_game_02cb0660, 0x02cb0660ull, 0x02cb06dcull);
            uint64_t prev_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off));
            cur_obj = prev_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    uint64_t v58 = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x58u);
    c->x[0]  = x19;
    c->x[30] = saved_lr;
    t30_tailcall(c, v58);
}

// 112. 0x02cb0710: eui::Parts::calcPostRecursive (79 insns, COLD)
void hle_game_02cb0710(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

    // List 1: embedded at x19 + 0x150
    {
        uint64_t head = x19 + 0x150ull;
        uint64_t node = m_ld64(m, (uint32_t)x19 + 0x158u);
        if (node != head) {
            int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + 0x164u);
            uint64_t end_obj = head - (uint64_t)off;
            uint64_t cur_obj = node - (uint64_t)off;
            do {
                c->x[0] = cur_obj;
                t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)cur_obj) + 0x20u), 0x02cb0758ull);
                uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
                cur_obj = next_node - (uint64_t)off;
            } while (cur_obj != end_obj);
        }
    }

    // List 2: pointer at x19 + 0x168
    {
        uint64_t head = m_ld64(m, (uint32_t)x19 + 0x168u);
        if (head != 0ull) {
            uint64_t node = m_ld64(m, (uint32_t)head + 8u);
            if (node != head) {
                int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)head + 0x14u);
                uint64_t end_obj = head - (uint64_t)off;
                uint64_t cur_obj = node - (uint64_t)off;
                do {
                    c->x[0] = cur_obj;
                    t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)cur_obj) + 0x20u), 0x02cb07a0ull);
                    uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
                    cur_obj = next_node - (uint64_t)off;
                } while (cur_obj != end_obj);
            }
        }
    }

    // List 3: pointer at x19 + 0x170
    {
        uint64_t head = m_ld64(m, (uint32_t)x19 + 0x170u);
        if (head != 0ull) {
            uint64_t node = m_ld64(m, (uint32_t)head + 8u);
            if (node != head) {
                int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)head + 0x14u);
                uint64_t end_obj = head - (uint64_t)off;
                uint64_t cur_obj = node - (uint64_t)off;
                do {
                    c->x[0] = cur_obj;
                    t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)cur_obj) + 0x20u), 0x02cb07e8ull);
                    uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
                    cur_obj = next_node - (uint64_t)off;
                } while (cur_obj != end_obj);
            }
        }
    }

    // Children list: forward walk (+0x38 head, +0x40 first, +0x4c offset)
    {
        uint64_t head = x19 + 0x38ull;
        uint64_t node = m_ld64(m, (uint32_t)x19 + 0x40u);
        if (node != head) {
            int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + 0x4cu);
            uint64_t end_obj = head - (uint64_t)off;
            uint64_t cur_obj = node - (uint64_t)off;
            do {
                c->x[0] = cur_obj;
                t30_call_hle(c, hle_game_02cb0710, 0x02cb0710ull, 0x02cb0824ull);
                uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
                cur_obj = next_node - (uint64_t)off;
            } while (cur_obj != end_obj);
        }
    }

    c->x[30] = saved_lr;
}

// 113. 0x02cd5680: eui::StateMachine::changeState (94 insns, COLD)
void hle_game_02cd5680(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint32_t w21      = (uint32_t)c->x[1];

    uint32_t w20 = m_ld32(m, (uint32_t)x19 + 0x24u);
    uint32_t w2  = m_ld32(m, (uint32_t)x19 + 0x28u);
    m_st16(m, (uint32_t)x19 + 0x20u, 1u);
    uint32_t w30 = m_ld32(m, (uint32_t)x19 + 0x30u);
    m_st32(m, (uint32_t)x19 + 0x24u, w2);
    m_st32(m, (uint32_t)x19 + 0x38u, w30);
    if (w20 != w2) {
        m_st32(m, (uint32_t)x19 + 0x40u, w30);
    }
    if (m_ld32(m, (uint32_t)x19 + 0x2cu) == w2) {
        m_st32(m, (uint32_t)x19 + 0x2cu, 0x80000000u);
    }

    c->x[0] = x19;
    c->x[1] = (uint64_t)w20;
    c->x[2] = (uint64_t)w2;
    c->x[3] = (uint64_t)(w21 & 1u);
    t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x40u), 0x02cd56f0ull);

    uint64_t head = x19 + 0x48ull;
    uint64_t node = m_ld64(m, (uint32_t)x19 + 0x50u);
    w2            = m_ld32(m, (uint32_t)x19 + 0x24u);
    if (node != head) {
        int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + 0x5cu);
        uint64_t end_obj = head - (uint64_t)off;
        uint64_t cur_obj = node - (uint64_t)off;
        do {
            c->x[0] = cur_obj;
            c->x[1] = (uint64_t)w20;
            c->x[2] = (uint64_t)w2;
            c->x[3] = (uint64_t)(w21 & 1u);
            t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)cur_obj) + 0x10u), 0x02cd572cull);
            uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
            w2      = m_ld32(m, (uint32_t)x19 + 0x24u);
            cur_obj = next_node - (uint64_t)off;
        } while (cur_obj != end_obj);
    }

    c->x[0] = x19;
    c->x[1] = (uint64_t)w20;
    c->x[2] = (uint64_t)w2;
    c->x[3] = (uint64_t)m_ld32(m, (uint32_t)x19 + 0x2cu);
    t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x60u), 0x02cd575cull);
    uint32_t nxt_st = (uint32_t)c->x[0];
    if (nxt_st != 0x80000000u) {
        uint32_t v30 = m_ld32(m, (uint32_t)x19 + 0x30u);
        uint32_t v34 = m_ld32(m, (uint32_t)x19 + 0x34u);
        m_st32(m, (uint32_t)x19 + 0x34u, v30);
        m_st8(m,  (uint32_t)x19 + 0x20u, 0u);
        m_st32(m, (uint32_t)x19 + 0x28u, nxt_st);
        m_st32(m, (uint32_t)x19 + 0x3cu, v34);

        c->x[0] = x19;
        c->x[1] = (uint64_t)m_ld32(m, (uint32_t)x19 + 0x24u);
        c->x[2] = (uint64_t)nxt_st;
        t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x38u), 0x02cd5798ull);

        uint64_t n2 = m_ld64(m, (uint32_t)x19 + 0x50u);
        if (n2 != head) {
            int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + 0x5cu);
            uint64_t end_obj = head - (uint64_t)off;
            uint64_t cur_obj = n2 - (uint64_t)off;
            do {
                c->x[0] = cur_obj;
                c->x[1] = (uint64_t)m_ld32(m, (uint32_t)x19 + 0x24u);
                c->x[2] = (uint64_t)nxt_st;
                t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)cur_obj) + 8u), 0x02cd57ccull);
                uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
                cur_obj = next_node - (uint64_t)off;
            } while (cur_obj != end_obj);
        }
    }

    c->x[30] = saved_lr;
}

// 114. 0x02cd51e0: eui::StateMachine::calcTransitionLoop (109 insns, COLD)
void hle_game_02cd51e0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

    int32_t ring[16];
    int32_t r_cnt = 0;
    int     first = 1;
    for (;;) {
        if (!first) {
            ring[r_cnt++] = (int32_t)m_ld32(m, (uint32_t)x19 + 0x24u);
        }
        first = 0;

        if (m_ld8(m, (uint32_t)x19 + 0x20u) == 0u) {
            c->x[0] = x19;
            c->x[1] = (uint64_t)m_ld32(m, (uint32_t)x19 + 0x24u);
            c->x[2] = (uint64_t)m_ld32(m, (uint32_t)x19 + 0x28u);
            t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x50u), 0x02cd526cull);
            if ((c->x[0] & 1ull) == 0ull) {
                break;
            }
            if (r_cnt >= 2) {
                int32_t cur_st = (int32_t)m_ld32(m, (uint32_t)x19 + 0x24u);
                int     dup    = 0;
                for (int32_t k = 0; k < r_cnt - 1; k++) {
                    if (ring[k] == cur_st) {
                        dup = 1;
                        break;
                    }
                }
                if (dup) {
                    break;
                }
            }
            c->x[0] = x19;
            c->x[1] = 0ull;
            t30_call_hle(c, hle_game_02cd5680, 0x02cd5680ull, 0x02cd52c8ull);
            if (m_ld8(m, (uint32_t)x19 + 0x20u) == 0u) {
                if (r_cnt < 16) {
                    continue;
                }
                break;
            }
        }

        uint32_t w2 = m_ld32(m, (uint32_t)x19 + 0x2cu);
        if (w2 == 0x80000000u) {
            break;
        }
        c->x[0] = x19;
        c->x[1] = (uint64_t)m_ld32(m, (uint32_t)x19 + 0x24u);
        c->x[2] = (uint64_t)w2;
        t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x68u), 0x02cd52f0ull);
        uint32_t w20 = (uint32_t)c->x[0];
        uint32_t v30 = m_ld32(m, (uint32_t)x19 + 0x30u);
        uint32_t v34 = m_ld32(m, (uint32_t)x19 + 0x34u);
        m_st32(m, (uint32_t)x19 + 0x34u, v30);
        m_st8(m,  (uint32_t)x19 + 0x20u, 0u);
        m_st32(m, (uint32_t)x19 + 0x28u, w20);
        m_st32(m, (uint32_t)x19 + 0x3cu, v34);

        c->x[0] = x19;
        c->x[1] = (uint64_t)m_ld32(m, (uint32_t)x19 + 0x24u);
        c->x[2] = (uint64_t)w20;
        t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x38u), 0x02cd5320ull);

        uint64_t head = x19 + 0x48ull;
        uint64_t node = m_ld64(m, (uint32_t)x19 + 0x50u);
        if (node != head) {
            int64_t  off     = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + 0x5cu);
            uint64_t end_obj = head - (uint64_t)off;
            uint64_t cur_obj = node - (uint64_t)off;
            do {
                c->x[0] = cur_obj;
                c->x[1] = (uint64_t)m_ld32(m, (uint32_t)x19 + 0x24u);
                c->x[2] = (uint64_t)w20;
                t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)cur_obj) + 8u), 0x02cd5354ull);
                uint64_t next_node = m_ld64(m, (uint32_t)(cur_obj + (uint64_t)off) + 8u);
                cur_obj = next_node - (uint64_t)off;
            } while (cur_obj != end_obj);
        }

        if (r_cnt >= 16) {
            break;
        }
    }

    c->x[30] = saved_lr;
}

// 115. 0x02cd51a0: eui::StateMachine::calc (14i + tail 0x02cd51e0, COLD)
void hle_game_02cd51a0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    m_st32(m, (uint32_t)x19 + 0x30u, m_ld32(m, (uint32_t)x19 + 0x30u) + 1u);
    c->x[0] = x19;
    t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x30u), 0x02cd51c8ull);
    c->x[0]  = x19;
    c->x[30] = saved_lr;
    hle_game_02cd51e0(c);
}

// ============================================================================
// Wave G Eng 3 — Group 5: Remaining Live-X-Ray EUI Hotspots
//   - 0x0292acb0: nn::ui2d::Material::SetupProjectionTexGen
//   - 0x02935010: nn::ui2d::Parts::HasLayout (4i leaf)
//   - 0x02b58da0: eui::TextBox::BuildTextImpl (234i)
//   - 0x02b581b0: eui::TextBox::BuildText wrapper (14i)
//   - 0x02902330: nn::font::CharWriter::PrintGlyph (41i)
//   - 0x029023e0: nn::font::CharWriter::PrintGlyphImpl (137i)
// ============================================================================

// 116. 0x0292acb0: nn::ui2d::Material::SetupProjectionTexGen (all 4 modes: 3..6)
void hle_game_0292acb0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x100ull;
    c->sp             = sp;

    uint64_t x19 = c->x[0];
    uint64_t x20 = c->x[1];
    uint64_t x22 = c->x[2];
    uint64_t x3  = c->x[3];
    uint64_t x23 = c->x[4];
    int32_t  w21 = (int32_t)(uint32_t)c->x[5];

    uint8_t w27 = m_ld8(m, (uint32_t)x23 + 0x10u);
    float   s2, s1;
    if ((w27 & 1u) != 0u) {
        uint64_t p_c0 = m_ld64(m, (uint32_t)x20 + 0xc0u);
        s2 = m_ldf32(m, (uint32_t)p_c0 + 0x28u);
        s1 = m_ldf32(m, (uint32_t)p_c0 + 0x2cu);
    } else if ((w27 & 2u) != 0u) {
        s2 = m_ldf32(m, (uint32_t)x3);
        s1 = m_ldf32(m, (uint32_t)x3 + 4u);
    } else {
        uint64_t arr = m_ld64(m, (uint32_t)x19 + 0x18u);
        uint64_t tex = m_ld64(m, (uint32_t)(arr + (uint64_t)((int64_t)w21 << 4)) + 8u);
        if (tex != 0ull) {
            c->x[0] = tex;
            c->x[8] = sp + 0x90ull; // x29 - 0x60
            t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)tex) + 0x20u), 0x0292ad14ull);
            s2 = (float)(uint32_t)m_ld16(m, (uint32_t)sp + 0x90u);
            s1 = (float)(uint32_t)m_ld16(m, (uint32_t)sp + 0x92u);
        } else {
            s1 = 0.0f;
            s2 = 0.0f;
        }
    }

    uint32_t m10     = m_ld32(m, (uint32_t)x19 + 0x10u);
    uint64_t x10_off = (uint64_t)(m10 & 3u) << 4;
    uint64_t x9_off  = ((uint64_t)((m10 >> 2) & 3u) * 0x14ull) + x10_off;
    uint64_t x8_base = m_ld64(m, (uint32_t)x19 + 0x18u);
    uint8_t  gen_ty  = m_ld8(m, (uint32_t)(x8_base + x9_off + (uint64_t)((int64_t)w21 << 4)) + 1u);
    uint32_t mode    = (uint32_t)gen_ty - 3u;

    float q1[4], q2[4], q3[4], q0[4];
    if (mode > 3u) {
        // Mode out of 3..6: preserve exact ARM64 fall-through to store path
        for (uint32_t k = 0u; k < 4u; k++) {
            q0[k] = t30_u32_to_f32(le_ld32(c->v[0].b + (k << 2)));
            q1[k] = (k == 0u) ? s1 : 0.0f;
            q2[k] = (k == 0u) ? s2 : 0.0f;
            q3[k] = t30_u32_to_f32(le_ld32(c->v[3].b + (k << 2)));
        }
    } else {
        float g0[4], g1[4];
        for (uint32_t k = 0u; k < 4u; k++) {
            g0[k] = m_ldf32(m, (uint32_t)x22 + (k << 2));
            g1[k] = m_ldf32(m, (uint32_t)x22 + 0x10u + (k << 2));
        }
        uint64_t x26 = x8_base + x10_off;
        uint64_t x24 = x26 + (uint64_t)((int64_t)w21 * 0x14ll);
        float    s4  = s2 * 0.5f;
        float    s3  = s1 * 0.5f;

        if (mode == 0u) {
            // gen_type == 3 (0x0292ada8)
            float s5_sx  = m_ldf32(m, (uint32_t)x23 + 8u);
            float s6_sy  = m_ldf32(m, (uint32_t)x23 + 0xcu);
            float s7_px  = m_ldf32(m, (uint32_t)x23);
            float s16_py = m_ldf32(m, (uint32_t)x23 + 4u);

            float s0_nh  = t30_fneg_f32(s3) - s3;
            float s3_z   = s3 - s3;
            float s2_tx  = 0.5f - ((s7_px / s5_sx) / s2);
            float s1_ty  = ((s16_py / s6_sy) / s1) + 0.5f;
            float s7_w   = s4 + s4;
            float s4_z   = s4 - s4;
            float inv_w  = 1.0f / s7_w;
            float s4_p   = s4_z * inv_w;
            float s17_sx = inv_w + inv_w;
            float hsx    = 0.5f / s5_sx;
            s2_tx        = s2_tx - (s4_p * hsx);
            s17_sx       = s17_sx * hsx;

            float inv_h  = 1.0f / s0_nh;
            float s16_sy = inv_h + inv_h;
            float s0_p   = s3_z * inv_h;
            float hsy    = 0.5f / s6_sy;
            s16_sy       = s16_sy * hsy;
            float s0_ty  = s1_ty - (s0_p * hsy);

#ifdef __WIIU__
            T30PsVec4 mv[3], lhs[3], q_ps[3];
            t30_ps_stage_in4(m, (uint32_t)x20 + 0x80u, &mv[0]);
            t30_ps_stage_in4(m, (uint32_t)x20 + 0x90u, &mv[1]);
            t30_ps_stage_in4(m, (uint32_t)x20 + 0xa0u, &mv[2]);
            lhs[0].f[0] = s17_sx; lhs[0].f[1] = 0.0f;   lhs[0].f[2] = 0.0f; lhs[0].f[3] = s2_tx;
            lhs[1].f[0] = 0.0f;   lhs[1].f[1] = s16_sy; lhs[1].f[2] = 0.0f; lhs[1].f[3] = s0_ty;
            lhs[2].f[0] = 0.0f;   lhs[2].f[1] = 0.0f;   lhs[2].f[2] = 0.0f; lhs[2].f[3] = 1.0f;
            t30_ps_mul_3x4_m3_addw(q_ps, lhs, mv);
            q0[0] = 0.0f; q0[1] = 0.0f; q0[2] = 0.0f; q0[3] = 1.0f;
            memcpy(q1, q_ps[0].f, 16u);
            memcpy(q2, q_ps[1].f, 16u);
            memcpy(q3, q_ps[2].f, 16u);
#else
            float mv0[4], mv1[4], mv2[4];
            for (uint32_t k = 0u; k < 4u; k++) {
                mv0[k] = m_ldf32(m, (uint32_t)x20 + 0x80u + (k << 2));
                mv1[k] = m_ldf32(m, (uint32_t)x20 + 0x90u + (k << 2));
                mv2[k] = m_ldf32(m, (uint32_t)x20 + 0xa0u + (k << 2));
            }
            for (uint32_t k = 0u; k < 4u; k++) {
                float r19 = fmaf(0.0f, mv2[k], fmaf(0.0f, mv1[k], mv0[k] * 0.0f));
                float r17 = fmaf(mv2[k], 0.0f, fmaf(0.0f, mv1[k], mv0[k] * s17_sx));
                float r2  = fmaf(mv2[k], 0.0f, fmaf(mv1[k], s16_sy, mv0[k] * 0.0f));
                q0[k]     = (k == 3u) ? 1.0f : 0.0f;
                q1[k]     = ((k == 3u) ? s2_tx : 0.0f) + r17;
                q2[k]     = ((k == 3u) ? s0_ty : 0.0f) + r2;
                q3[k]     = r19 + q0[k];
            }
#endif
        } else if (mode == 1u) {
            // gen_type == 4 (0x0292af18)
            float s18_sx = m_ldf32(m, (uint32_t)x23 + 8u);
            float s7_sy  = m_ldf32(m, (uint32_t)x23 + 0xcu);
            float s19_px = m_ldf32(m, (uint32_t)x23);
            float s6_hsy = 0.5f / s7_sy;
            float s17_nh = t30_fneg_f32(s3);
            float s16_hsx = 0.5f / s18_sx;

            float v0_r[4], v2_r[4], v3_r[4];
            if ((w27 & 4u) == 0u) {
                float s5_tx = 0.5f - (((g0[3] + s19_px) / s18_sx) / s2);
                float s0_ty = (((g1[3] + m_ldf32(m, (uint32_t)x23 + 4u)) / s7_sy) / s1) + 0.5f;
                float s7_nh = s17_nh - s3;
                float inv_w = 1.0f / (s4 + s4);
                float s4_z  = s4 - s4;
                float msx   = (inv_w + inv_w) * s16_hsx;
                float mtx   = s5_tx - ((s4_z * inv_w) * s16_hsx);
                float inv_h = 1.0f / s7_nh;
                float s3_z  = s3 - s3;
                float msy   = (inv_h + inv_h) * s6_hsy;
                float mty   = s0_ty - ((s3_z * inv_h) * s6_hsy);
                v0_r[0] = msx;  v0_r[1] = 0.0f; v0_r[2] = 0.0f; v0_r[3] = mtx;
                v2_r[0] = 0.0f; v2_r[1] = msy;  v2_r[2] = 0.0f; v2_r[3] = mty;
                v3_r[0] = 0.0f; v3_r[1] = 0.0f; v3_r[2] = 0.0f; v3_r[3] = 1.0f;
            } else {
                // 0x0292b370: invert paneGlbMtx and compose
                float g2[4];
                for (uint32_t k = 0u; k < 4u; k++) {
                    g2[k] = m_ldf32(m, (uint32_t)x22 + 0x20u + (k << 2));
                }
                float py     = m_ldf32(m, (uint32_t)x23 + 4u);
                float s7_d   = py / s7_sy;
                float s17_d  = s17_nh - s3;
                float s2_tx  = 0.5f - ((s19_px / s18_sx) / s2);
                float s18_ty = (s7_d / s1) + 0.5f;
                float inv_w  = 1.0f / (s4 + s4);
                float s4_z   = s4 - s4;
                float msx    = (inv_w + inv_w) * s16_hsx;
                float mtx    = s2_tx - ((s4_z * inv_w) * s16_hsx);
                float inv_h  = 1.0f / s17_d;
                float s3_z   = s3 - s3;
                float msy    = (inv_h + inv_h) * s6_hsy;
                float mty    = s18_ty - ((s3_z * inv_h) * s6_hsy);

                float s28 = g0[1] * g1[2];
                float s24 = g0[2] * g1[0];
                float s18 = g0[0] * g1[1];
                float s25 = g1[1] * g2[0];
                float det = (s18 * g2[2]) + (s28 * g2[0]);
                det       = (s24 * g2[1]) + det;
                det       = det - (s25 * g0[2]);
                float s20 = g0[1] * g1[0];
                det       = det - (s20 * g2[2]);
                float s27 = g0[0] * g2[1];
                det       = det - (s27 * g1[2]);
                float inv = (det == 0.0f) ? 0.0f : (1.0f / det);

                float i00 = ((g1[1] * g2[2]) - (g1[2] * g2[1])) * inv;
                float i01 = ((g0[2] * g2[1]) - (g0[1] * g2[2])) * inv;
                float i02 = (s28 - (g0[2] * g1[1])) * inv;
                float i03 = (t30_fneg_f32(g0[3] * i00) - (i01 * g1[3])) - (i02 * g2[3]);

                float i10 = ((g1[2] * g2[0]) - (g1[0] * g2[2])) * inv;
                float i11 = ((g0[0] * g2[2]) - (g0[2] * g2[0])) * inv;
                float i12 = (s24 - (g0[0] * g1[2])) * inv;
                float i13 = (t30_fneg_f32(g0[3] * i10) - (i11 * g1[3])) - (i12 * g2[3]);

                float i20 = ((g1[0] * g2[1]) - s25) * inv;
                float i21 = ((g0[1] * g2[0]) - s27) * inv;
                float i22 = (s18 - s20) * inv;
                float i23 = (t30_fneg_f32(g0[3] * i20) - (i21 * g1[3])) - (i22 * g2[3]);

#ifdef __WIIU__
                T30PsVec4 inv_m[3], lhs[3], vr_ps[3];
                inv_m[0].f[0] = i00; inv_m[0].f[1] = i01; inv_m[0].f[2] = i02; inv_m[0].f[3] = i03;
                inv_m[1].f[0] = i10; inv_m[1].f[1] = i11; inv_m[1].f[2] = i12; inv_m[1].f[3] = i13;
                inv_m[2].f[0] = i20; inv_m[2].f[1] = i21; inv_m[2].f[2] = i22; inv_m[2].f[3] = i23;
                lhs[0].f[0] = msx;  lhs[0].f[1] = 0.0f; lhs[0].f[2] = 0.0f; lhs[0].f[3] = mtx;
                lhs[1].f[0] = 0.0f; lhs[1].f[1] = msy;  lhs[1].f[2] = 0.0f; lhs[1].f[3] = mty;
                lhs[2].f[0] = 0.0f; lhs[2].f[1] = 0.0f; lhs[2].f[2] = 0.0f; lhs[2].f[3] = 1.0f;
                t30_ps_mul_3x4_m3_addw(vr_ps, lhs, inv_m);
                memcpy(v0_r, vr_ps[0].f, 16u);
                memcpy(v2_r, vr_ps[1].f, 16u);
                memcpy(v3_r, vr_ps[2].f, 16u);
#else
                float r7[4]  = { i00, i01, i02, i03 };
                float r16[4] = { i10, i11, i12, i13 };
                float r17[4] = { i20, i21, i22, i23 };
                for (uint32_t k = 0u; k < 4u; k++) {
                    float c0 = fmaf(r17[k], 0.0f, fmaf(r16[k], 0.0f, r7[k] * msx));
                    float c5 = fmaf(0.0f, r17[k], fmaf(0.0f, r16[k], r7[k] * 0.0f));
                    float c2 = fmaf(r17[k], 0.0f, fmaf(r16[k], msy, r7[k] * 0.0f));
                    v0_r[k]  = ((k == 3u) ? mtx : 0.0f) + c0;
                    v3_r[k]  = c5 + ((k == 3u) ? 1.0f : 0.0f);
                    v2_r[k]  = ((k == 3u) ? mty : 0.0f) + c2;
                }
#endif
            }

            // Common tail 0x0292b588: multiply (v0_r, v2_r, v3_r) * DrawInfo[+0x80..+0xa0]
#ifdef __WIIU__
            T30PsVec4 mv[3], vr_in[3], q_ps[3];
            t30_ps_stage_in4(m, (uint32_t)x20 + 0x80u, &mv[0]);
            t30_ps_stage_in4(m, (uint32_t)x20 + 0x90u, &mv[1]);
            t30_ps_stage_in4(m, (uint32_t)x20 + 0xa0u, &mv[2]);
            memcpy(vr_in[0].f, v0_r, 16u);
            memcpy(vr_in[1].f, v2_r, 16u);
            memcpy(vr_in[2].f, v3_r, 16u);
            t30_ps_mul_3x4_m3_addw(q_ps, vr_in, mv);
            q0[0] = 0.0f; q0[1] = 0.0f; q0[2] = 0.0f; q0[3] = 1.0f;
            memcpy(q1, q_ps[0].f, 16u);
            memcpy(q2, q_ps[1].f, 16u);
            memcpy(q3, q_ps[2].f, 16u);
#else
            float mv0[4], mv1[4], mv2[4];
            for (uint32_t k = 0u; k < 4u; k++) {
                mv0[k] = m_ldf32(m, (uint32_t)x20 + 0x80u + (k << 2));
                mv1[k] = m_ldf32(m, (uint32_t)x20 + 0x90u + (k << 2));
                mv2[k] = m_ldf32(m, (uint32_t)x20 + 0xa0u + (k << 2));
            }
            for (uint32_t k = 0u; k < 4u; k++) {
                float p1 = fmaf(mv2[k], v0_r[2], fmaf(mv1[k], v0_r[1], mv0[k] * v0_r[0]));
                float p2 = fmaf(mv2[k], v2_r[2], fmaf(mv1[k], v2_r[1], mv0[k] * v2_r[0]));
                float p3 = fmaf(mv2[k], v3_r[2], fmaf(mv1[k], v3_r[1], mv0[k] * v3_r[0]));
                q1[k]    = ((k == 3u) ? v0_r[3] : 0.0f) + p1;
                q2[k]    = ((k == 3u) ? v2_r[3] : 0.0f) + p2;
                q3[k]    = ((k == 3u) ? v3_r[3] : 0.0f) + p3;
                q0[k]    = (k == 3u) ? 1.0f : 0.0f;
            }
#endif
        } else {
            // gen_type == 5 (mode == 2, 0x0292afd4) or gen_type == 6 (mode == 3, 0x0292b064)
            float px = m_ldf32(m, (uint32_t)x23);
            float py = m_ldf32(m, (uint32_t)x23 + 4u);
            float sx = m_ldf32(m, (uint32_t)x23 + 8u);
            float sy = m_ldf32(m, (uint32_t)x23 + 0xcu);
            float tx, ty;
            if (mode == 2u) {
                tx = 0.5f - ((px / sx) / s2);
                ty = ((py / sy) / s1) + 0.5f;
            } else {
                tx = 0.5f - (((g0[3] + px) / sx) / s2);
                ty = (((g1[3] + py) / sy) / s1) + 0.5f;
            }
            float fx = ((m_ldf32(m, (uint32_t)x20 + 0x108u) / s2) * 0.5f) / sx;
            float fy = ((m_ldf32(m, (uint32_t)x20 + 0x10cu) / s1) * -0.5f) / sy;

            float ps0[4] = { fx, 0.0f, 0.0f, tx };
            float ps1[4] = { 0.0f, fy, 0.0f, ty };
            float ps2[4] = { 0.0f, 0.0f, 1.0f, 0.0f };

            // Call 0x02939900(sp + 0x90) (7i leaf)
#ifndef GAME_HOT_HLE_STANDALONE
            m_st16(m, (uint32_t)sp + 0x90u, (uint16_t)((m_ld16(m, (uint32_t)sp + 0x90u) & 0xe000u) | 0x90u));
            m_st64(m, (uint32_t)sp + 0x98u, 0ull);
#else
            c->x[0] = sp + 0x90ull;
            t30_call(c, 0x02939900ull, 0x0292b114ull);
#endif

            // TexSRT 2D transform via SinCosSampleTable (0x0292b114..0x0292b22c)
            float    half_f = (float)m_ld32(m, m_ldp32(m, 0x043179e0u));
            float    deg_f  = m_ldf32(m, m_ldp32(m, 0x043178e0u));
            float    rot    = m_ldf32(m, (uint32_t)x24 + 8u);
            int64_t  ang64  = t30_fcvtzs_i64_f32(rot * (half_f / deg_f));
            uint32_t tidx   = (uint32_t)((uint64_t)ang64 >> 24) & 0xffu;
            float    frac   = (float)((uint32_t)ang64 & 0xffffffu) * t30_u32_to_f32(0x33800000u);
            uint32_t tab    = m_ldp32(m, 0x043179e8u) + (tidx << 4);
            float    c_val  = m_ldf32(m, tab + 0u) + (m_ldf32(m, tab + 8u) * frac);
            float    s_val  = m_ldf32(m, tab + 4u) + (m_ldf32(m, tab + 12u) * frac);

            float ts_tx = m_ldf32(m, (uint32_t)x24) + 0.5f;
            float ts_ty = m_ldf32(m, (uint32_t)x24 + 4u) + 0.5f;
            float ts_sx = m_ldf32(m, (uint32_t)x24 + 0xcu);
            float ts_sy = m_ldf32(m, (uint32_t)x24 + 0x10u);

            float a00 = ts_sx * c_val;       // s5
            float a10 = t30_fneg_f32(ts_sy * s_val); // s16
            float a01 = ts_sx * s_val;       // s17
            float a11 = ts_sy * c_val;       // s7
            float tx2 = ((ts_sy * s_val) * 0.5f) + (ts_tx - (a00 * 0.5f)); // s6
            float ty2 = 1.0f - (((a11 * 0.5f) - (ts_ty - (a01 * 0.5f))) + 1.0f); // s0

            // Call 0x02939980(sp + 0x90) (1i ret)
#ifdef GAME_HOT_HLE_STANDALONE
            c->x[0] = sp + 0x90ull;
            t30_call(c, 0x02939980ull, 0x0292b230ull);
#endif

            // Multiply DrawInfo[+0x10..+0x40] (proj) * DrawInfo[+0x80..+0xa0] (mv) -> (pm0, pm1, pm2, pm3)
#ifdef __WIIU__
            T30PsVec4 mv[3], pr[4], pm[4], ps_m[3], srt[3], v_tmp[3], q_ps[3];
            t30_ps_stage_in4(m, (uint32_t)x20 + 0x80u, &mv[0]);
            t30_ps_stage_in4(m, (uint32_t)x20 + 0x90u, &mv[1]);
            t30_ps_stage_in4(m, (uint32_t)x20 + 0xa0u, &mv[2]);
            t30_ps_stage_in4(m, (uint32_t)x20 + 0x10u, &pr[0]);
            t30_ps_stage_in4(m, (uint32_t)x20 + 0x20u, &pr[1]);
            t30_ps_stage_in4(m, (uint32_t)x20 + 0x30u, &pr[2]);
            t30_ps_stage_in4(m, (uint32_t)x20 + 0x40u, &pr[3]);
            t30_ps_mul_4x4_m3_addw(pm, pr, mv);

            memcpy(ps_m[0].f, ps0, 16u);
            memcpy(ps_m[1].f, ps1, 16u);
            memcpy(ps_m[2].f, ps2, 16u);
            srt[0].f[0] = a00;  srt[0].f[1] = a10;  srt[0].f[2] = 0.0f; srt[0].f[3] = tx2;
            srt[1].f[0] = a01;  srt[1].f[1] = a11;  srt[1].f[2] = 0.0f; srt[1].f[3] = ty2;
            srt[2].f[0] = 0.0f; srt[2].f[1] = 0.0f; srt[2].f[2] = 0.0f; srt[2].f[3] = 0.0f;
            t30_ps_mul_3x4_m3_addw(v_tmp, srt, ps_m);

            t30_ps_mul_3x4_m4(q_ps, v_tmp, pm);
            memcpy(q1, q_ps[0].f, 16u);
            memcpy(q2, q_ps[1].f, 16u);
            memcpy(q3, q_ps[2].f, 16u);
            memcpy(q0, pm[3].f,   16u);
#else
            float mv0[4], mv1[4], mv2[4];
            float pr0[4], pr1[4], pr2[4], pr3[4];
            for (uint32_t k = 0u; k < 4u; k++) {
                mv0[k] = m_ldf32(m, (uint32_t)x20 + 0x80u + (k << 2));
                mv1[k] = m_ldf32(m, (uint32_t)x20 + 0x90u + (k << 2));
                mv2[k] = m_ldf32(m, (uint32_t)x20 + 0xa0u + (k << 2));
                pr0[k] = m_ldf32(m, (uint32_t)x20 + 0x10u + (k << 2));
                pr1[k] = m_ldf32(m, (uint32_t)x20 + 0x20u + (k << 2));
                pr2[k] = m_ldf32(m, (uint32_t)x20 + 0x30u + (k << 2));
                pr3[k] = m_ldf32(m, (uint32_t)x20 + 0x40u + (k << 2));
            }
            float pm0[4], pm1[4], pm2[4], pm3[4];
            for (uint32_t k = 0u; k < 4u; k++) {
                pm0[k] = ((k == 3u) ? pr0[3] : 0.0f) + fmaf(mv2[k], pr0[2], fmaf(mv1[k], pr0[1], mv0[k] * pr0[0]));
                pm1[k] = ((k == 3u) ? pr1[3] : 0.0f) + fmaf(mv2[k], pr1[2], fmaf(mv1[k], pr1[1], mv0[k] * pr1[0]));
                pm2[k] = ((k == 3u) ? pr2[3] : 0.0f) + fmaf(mv2[k], pr2[2], fmaf(mv1[k], pr2[1], mv0[k] * pr2[0]));
                pm3[k] = ((k == 3u) ? pr3[3] : 0.0f) + fmaf(mv2[k], pr3[2], fmaf(mv1[k], pr3[1], mv0[k] * pr3[0]));
            }

            // Multiply TexSRT * (ps0, ps1, ps2) -> (v6, v7, v16)
            float v6[4], v7[4], v16[4];
            for (uint32_t k = 0u; k < 4u; k++) {
                v6[k]  = ((k == 3u) ? tx2 : 0.0f) + fmaf(ps2[k], 0.0f, fmaf(ps1[k], a10, ps0[k] * a00));
                v7[k]  = ((k == 3u) ? ty2 : 0.0f) + fmaf(0.0f, ps2[k], fmaf(ps1[k], a11, ps0[k] * a01));
                v16[k] = 0.0f + fmaf(ps2[k], 0.0f, fmaf(ps1[k], 0.0f, ps0[k] * 0.0f));
            }

            // Multiply (v6, v7, v16) * (pm0, pm1, pm2, pm3) -> (q1, q2, q3), q0 = pm3
            for (uint32_t k = 0u; k < 4u; k++) {
                q1[k] = fmaf(pm3[k], v6[3],  fmaf(pm2[k], v6[2],  fmaf(pm1[k], v6[1],  pm0[k] * v6[0])));
                q2[k] = fmaf(pm3[k], v7[3],  fmaf(pm2[k], v7[2],  fmaf(pm1[k], v7[1],  pm0[k] * v7[0])));
                q3[k] = fmaf(pm3[k], v16[3], fmaf(pm2[k], v16[2], fmaf(pm1[k], v16[1], pm0[k] * v16[0])));
                q0[k] = pm3[k];
            }
#endif
        }
    }

    if ((uint32_t)w21 <= 2u) {
        static const uint32_t k_cb_off[3] = { 0xe0u, 0x120u, 0x160u };
        uint64_t cb = m_ld64(m, m_ldp32(m, (uint32_t)x20 + 0xc8u) + 0x38u);
        if (cb != 0ull) {
            cb += (uint64_t)m_ld32(m, (uint32_t)x19 + 0x30u);
        }
        uint32_t dst = (uint32_t)cb + k_cb_off[(uint32_t)w21];
        for (uint32_t k = 0u; k < 4u; k++) {
            m_stf32(m, dst + 0x00u + (k << 2), q1[k]);
            m_stf32(m, dst + 0x10u + (k << 2), q2[k]);
            m_stf32(m, dst + 0x20u + (k << 2), q3[k]);
            m_stf32(m, dst + 0x30u + (k << 2), q0[k]);
        }
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 117. 0x02935010: nn::ui2d::Parts::HasLayout (4 insns, COLD pure leaf)
void hle_game_02935010(Cpu *c) {
    c->x[0] = (m_ld64(c->mem, (uint32_t)c->x[0] + 0xd8u) != 0ull) ? 1ull : 0ull;
}

// 118. 0x02b58da0: eui::TextBox::BuildTextImpl (234 insns, COLD)
void hle_game_02b58da0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x29      = saved_sp - 0x10ull;
    uint64_t sp       = saved_sp - 0x2110ull;
    c->sp             = sp;

    uint64_t x23      = c->x[0];
#ifndef GAME_HOT_HLE_STANDALONE
    {
        uint32_t tb32 = (uint32_t)x23;
        uint32_t idx  = ((tb32 >> 5) ^ (tb32 >> 12)) & (T30_TB_CB_SLOTS - 1u);
        for (uint32_t ci = 0u; ci < 3u; ci++) {
            if (s_t30_tb_cb_cache[ci][idx].sig.tb_va == tb32) {
                s_t30_tb_cb_cache[ci][idx].valid = 0u;
            }
        }
    }
#endif
    uint64_t x24      = c->x[1];
    uint64_t x19_out  = c->x[2];
    uint64_t x25      = c->x[3];
    uint64_t x28_src  = c->x[4];
    uint32_t w26      = (uint32_t)c->x[5];
    uint32_t w6_arg   = (uint32_t)c->x[6];
    uint32_t w21_flag = (uint32_t)c->x[7] & 1u;
    uint64_t x19_arg9 = m_ld64(m, (uint32_t)x29 + 0x10u); // [orig_sp]
    uint64_t x22      = m_ld64(m, (uint32_t)x23 + 0x108u);
    uint64_t x20      = x29 - 0x80ull;

    // 0x02b58df4: font = 0x0293cb70(x23)
    uint64_t font;
#ifndef GAME_HOT_HLE_STANDALONE
    font = m_ld64(m, (uint32_t)x23 + 0xf0u);
#else
    c->x[0] = x23;
    t30_call(c, 0x0293cb70ull, 0x02b58df8ull);
    font = c->x[0];
#endif

    uint32_t w28_lines = 1u;
    if (font != 0ull) {
        float s8 = m_ldf32(m, (uint32_t)x23 + 0x54u);
        c->x[0] = font;
        t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)font) + 0x58u), 0x02b58e18ull);
        float s9  = (float)(int32_t)(uint32_t)c->x[0];
        float s10 = m_ldf32(m, (uint32_t)x23 + 0xfcu);
        c->x[0] = font;
        t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)font) + 0x28u), 0x02b58e30ull);
        float s0_fh = (float)(int32_t)(uint32_t)c->x[0];
        float s0_lh = (s10 / s0_fh) * s9;
        float s1_rm = s8 - s0_lh;
        if (!(s1_rm < 0.0f)) {
            float   s2_sp = m_ldf32(m, (uint32_t)x23 + 0x100u);
            float   s0_q  = s1_rm / (s0_lh + s2_sp);
            int32_t w8_i  = t30_fcvtzs_i32_f32(s0_q);
            float   s1_f  = (float)w8_i;
            uint32_t dec  = (s0_q != s1_f && s0_q < 0.0f) ? 1u : 0u;
            w28_lines     = (uint32_t)(w8_i - (int32_t)dec + 1);
        }
    }

    m_st8(m, (uint32_t)x20 + 2u, 0u);
    m_st8(m, (uint32_t)x20, (uint8_t)w21_flag);
    c->x[0] = x23;
    c->x[1] = 0x0394c9f4ull; // "RubyOff"
    t30_call_hle(c, hle_game_02930000, 0x02930000ull, 0x02b58e9cull);
    m_st8(m, (uint32_t)x20 + 1u, (c->x[0] != 0ull) ? 1u : 0u);

    c->x[0] = x23;
    t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x23) + 0x178u), 0x02b58eb8ull);

    uint32_t w25_ret;
    if ((c->x[0] & 1ull) == 0ull) {
        c->x[0] = x24;
        t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x24) + 0x18u), 0x02b59074ull);

        m_st32(m, (uint32_t)sp, w28_lines);
        m_st64(m, (uint32_t)sp + 8u, x20);
        m_st64(m, (uint32_t)sp + 0x10u, x19_arg9);
        c->x[0] = x22;
        c->x[1] = m_ld64(m, (uint32_t)x24 + 8u);
        c->x[2] = x19_out;
        c->x[3] = x25;
        c->x[4] = (uint64_t)m_ld32(m, (uint32_t)x24 + 0x10u);
        c->x[5] = x28_src;
        c->x[6] = (uint64_t)w26;
        c->x[7] = (uint64_t)w6_arg;
        t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x22) + 0x78u), 0x02b590acull);
        w25_ret = (uint32_t)c->x[0];
    } else {
        m_st8(m, (uint32_t)x20 + 2u, 1u);
        uint64_t vt21 = m_ld64(m, 0x042d5c88u) + 0x10ull;
        uint64_t s1_o = sp + 0x1068ull;
        m_st64(m, (uint32_t)s1_o, vt21);
        m_st64(m, (uint32_t)s1_o + 8u, s1_o + 0x14ull);
        m_st32(m, (uint32_t)s1_o + 0x10u, 0x800u);
        c->x[0] = s1_o;
        t30_call_hle(c, hle_game_029907a0, 0x029907a0ull, 0x02b58ef8ull);

        uint16_t ch20 = m_ld16(m, m_ldp32(m, 0x042d14d0u));
        uint64_t vt27 = m_ld64(m, 0x0431b168u) + 0x10ull;
        m_st16(m, m_ldp32(m, (uint32_t)s1_o + 8u), ch20);
        m_st64(m, (uint32_t)s1_o, vt27);
        m_st32(m, (uint32_t)sp + 0x1064u, 0u);
        c->x[0] = s1_o;
        t30_call_hle(c, hle_game_029907a0, 0x029907a0ull, 0x02b58f2cull);

        m_st32(m, (uint32_t)sp, w28_lines);
        m_st64(m, (uint32_t)sp + 8u, x20);
        m_st64(m, (uint32_t)sp + 0x10u, x19_arg9);
        c->x[0] = x22;
        c->x[1] = m_ld64(m, (uint32_t)s1_o + 8u);
        c->x[2] = sp + 0x1064ull;
        c->x[3] = x25;
        c->x[4] = (uint64_t)m_ld32(m, (uint32_t)s1_o + 0x10u);
        c->x[5] = x28_src;
        c->x[6] = (uint64_t)w26;
        c->x[7] = 0xffffffffull;
        t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x22) + 0x78u), 0x02b58f70ull);

        if ((int32_t)w6_arg < 0) {
            w25_ret = (uint32_t)c->x[0];
            c->x[0] = x24;
            t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x24) + 0x18u), 0x02b590c8ull);
            uint64_t x20_p = m_ld64(m, (uint32_t)x24 + 8u);
            uint32_t w21_n = m_ld32(m, (uint32_t)x24 + 0x10u);
            uint32_t w22_l = m_ld32(m, (uint32_t)sp + 0x1064u);
            c->x[0] = s1_o;
            t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)s1_o) + 0x18u), 0x02b590e8ull);
            c->x[0] = sp + 0x48ull;
            c->x[1] = (uint64_t)w22_l;
            c->x[2] = m_ld64(m, (uint32_t)s1_o + 8u);
            t30_call_hle(c, hle_game_02b56ee0, 0x02b56ee0ull, 0x02b590f8ull);
            c->x[0] = x19_out;
            c->x[1] = x20_p;
            c->x[2] = (uint64_t)w21_n;
            c->x[3] = sp + 0x48ull;
            c->x[4] = x23;
            c->x[5] = 1ull;
            c->x[6] = 0ull;
            t30_call_hle(c, hle_game_02b5fdf0, 0x02b5fdf0ull, 0x02b59118ull);
        } else {
            uint64_t s2_o = sp + 0x48ull;
            m_st64(m, (uint32_t)s2_o, vt21);
            m_st64(m, (uint32_t)s2_o + 8u, s2_o + 0x14ull);
            m_st32(m, (uint32_t)s2_o + 0x10u, 0x800u);
            c->x[0] = s2_o;
            t30_call_hle(c, hle_game_029907a0, 0x029907a0ull, 0x02b58f98ull);
            m_st16(m, m_ldp32(m, (uint32_t)s2_o + 8u), ch20);
            m_st64(m, (uint32_t)s2_o, vt27);
            m_st32(m, (uint32_t)sp + 0x44u, 0u);
            c->x[0] = s2_o;
            t30_call_hle(c, hle_game_029907a0, 0x029907a0ull, 0x02b58fb0ull);

            uint64_t s2_buf = m_ld64(m, (uint32_t)s2_o + 8u);
            uint32_t s2_cap = m_ld32(m, (uint32_t)s2_o + 0x10u);
            uint32_t s1_len = m_ld32(m, (uint32_t)sp + 0x1064u);
            c->x[0] = s1_o;
            t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)s1_o) + 0x18u), 0x02b58fd0ull);
            c->x[0] = sp + 0x30ull;
            c->x[1] = (uint64_t)s1_len;
            c->x[2] = m_ld64(m, (uint32_t)s1_o + 8u);
            t30_call_hle(c, hle_game_02b56ee0, 0x02b56ee0ull, 0x02b58fe0ull);
            c->x[0] = sp + 0x44ull;
            c->x[1] = s2_buf;
            c->x[2] = (uint64_t)s2_cap;
            c->x[3] = sp + 0x30ull;
            c->x[4] = x23;
            c->x[5] = 0ull;
            c->x[6] = 0ull;
            t30_call_hle(c, hle_game_02b5fdf0, 0x02b5fdf0ull, 0x02b59000ull);

            c->x[0] = x24;
            t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x24) + 0x18u), 0x02b59010ull);
            uint64_t x24_buf = m_ld64(m, (uint32_t)x24 + 8u);
            uint32_t x24_cap = m_ld32(m, (uint32_t)x24 + 0x10u);
            c->x[0] = s2_o;
            t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)s2_o) + 0x18u), 0x02b59028ull);

            m_st32(m, (uint32_t)sp, w28_lines);
            m_st64(m, (uint32_t)sp + 8u, x20);
            m_st64(m, (uint32_t)sp + 0x10u, x19_arg9);
            c->x[0] = x22;
            c->x[1] = x24_buf;
            c->x[2] = x19_out;
            c->x[3] = x25;
            c->x[4] = (uint64_t)x24_cap;
            c->x[5] = m_ld64(m, (uint32_t)s2_o + 8u);
            c->x[6] = (uint64_t)m_ld32(m, (uint32_t)sp + 0x44u);
            c->x[7] = (uint64_t)w6_arg;
            t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x22) + 0x78u), 0x02b590acull);
            w25_ret = (uint32_t)c->x[0];
        }
    }

    c->x[0]  = (uint64_t)w25_ret;
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 119. 0x02b581b0: eui::TextBox::BuildText wrapper (14 insns, COLD)
void hle_game_02b581b0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t sp       = saved_sp - 0x30ull;
    c->sp             = sp;

    uint64_t x19  = c->x[0];
    uint64_t arg9 = m_ld64(m, (uint32_t)saved_sp);
    m_st64(m, (uint32_t)sp, arg9);
    c->x[7] &= 1ull;
    t30_call_hle(c, hle_game_02b58da0, 0x02b58da0ull, 0x02b581d4ull);
    m_st8(m, (uint32_t)x19 + 0x15cu, 0u);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 120. 0x029023e0: nn::font::CharWriter::PrintGlyphImpl (137 insns, COLD)
void hle_game_029023e0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x19      = c->x[1];
    float    s0       = t30_u32_to_f32(t30_v_get_u32(c, 0u));

    uint64_t font = m_ld64(m, (uint32_t)x20 + 0x28u);
    uint8_t  lin  = m_ld8(m, (uint32_t)font + 9u);
    uint32_t gx   = m_ld16(m, (uint32_t)x19 + 0x18u);
    float    s1   = (float)gx;
    float    s2, s3, s4, s5, s6, s7;

    if (lin != 0u) {
        uint32_t cw   = m_ld16(m, (uint32_t)x19 + 0xeu);
        float    tw   = (float)(uint32_t)m_ld16(m, (uint32_t)x19 + 0x14u);
        float    s4_t = (float)(int32_t)(cw + gx);
        uint32_t gy   = m_ld16(m, (uint32_t)x19 + 0x1au);
        float    s6_t = (float)gy;
        uint32_t ch   = m_ld16(m, (uint32_t)x19 + 0x12u);
        s1            = (s1 + -0.5f) / tw;
        s2            = (s4_t + 0.5f) / tw;
        float    s4_u = s6_t + -0.5f;
        float    s7_u = (float)(int32_t)(ch + gy) + 0.5f;
        float    sx   = m_ldf32(m, (uint32_t)x20 + 0xcu);
        float    sy   = m_ldf32(m, (uint32_t)x20 + 0x10u);
        s0            = s0 - (sx * 0.5f);
        s5            = sx * ((float)(uint32_t)m_ld16(m, (uint32_t)x19 + 0xau) + 1.0f);
        s6            = sy * ((float)(uint32_t)m_ld16(m, (uint32_t)x19 + 0x10u) + 1.0f);
        s3            = m_ldf32(m, (uint32_t)x20 + 0x18u) - (sy * 0.5f);
        float    th   = (float)(uint32_t)m_ld16(m, (uint32_t)x19 + 0x16u);
        s4            = s4_u / th;
        s7            = s7_u / th;
    } else {
        float    tw   = (float)(uint32_t)m_ld16(m, (uint32_t)x19 + 0x14u);
        uint32_t cw   = m_ld16(m, (uint32_t)x19 + 0xeu);
        uint32_t ch   = m_ld16(m, (uint32_t)x19 + 0x12u);
        float    s3_t = (float)(int32_t)(cw + gx);
        uint32_t gy   = m_ld16(m, (uint32_t)x19 + 0x1au);
        float    s4_u = (float)gy;
        float    s16  = (float)(int32_t)(ch + gy);
        s1            = s1 / tw;
        float    th   = (float)(uint32_t)m_ld16(m, (uint32_t)x19 + 0x16u);
        float    sx   = m_ldf32(m, (uint32_t)x20 + 0xcu);
        float    sy   = m_ldf32(m, (uint32_t)x20 + 0x10u);
        s2            = s3_t / tw;
        s5            = sx * (float)(uint32_t)m_ld16(m, (uint32_t)x19 + 0xau);
        s4            = s4_u / th;
        s6            = sy * (float)(uint32_t)m_ld16(m, (uint32_t)x19 + 0x10u);
        s3            = m_ldf32(m, (uint32_t)x20 + 0x18u);
        s7            = s16 / th;
    }

    uint64_t buf = m_ld64(m, (uint32_t)x20 + 0x30u);
    int32_t  cap = (int32_t)m_ld32(m, (uint32_t)buf + 0x98u);
    int32_t  cnt = (int32_t)m_ld32(m, (uint32_t)buf + 0x9cu);
    if (cnt >= cap) {
        c->x[30] = saved_lr;
        return;
    }
    m_st32(m, (uint32_t)buf + 0x9cu, (uint32_t)(cnt + 1));

    uint64_t arr = m_ld64(m, (uint32_t)m_ld64(m, (uint32_t)x20 + 0x30u) + 0xa0u);
    uint64_t dst = arr + (uint64_t)((int64_t)cnt * 0x38ll);
    m_stf32(m, (uint32_t)dst + 0x00u, s5);
    m_stf32(m, (uint32_t)dst + 0x04u, s6);
    m_stf32(m, (uint32_t)dst + 0x08u, s0);
    m_stf32(m, (uint32_t)dst + 0x0cu, s3);
    m_st32(m,  (uint32_t)dst + 0x10u, m_ld32(m, (uint32_t)x20));
    m_st32(m,  (uint32_t)dst + 0x14u, m_ld32(m, (uint32_t)x20 + 4u));
    m_st8(m,   (uint32_t)dst + 0x33u, m_ld8(m, (uint32_t)x20 + 0x39u));
    m_stf32(m, (uint32_t)dst + 0x18u, s1);
    m_stf32(m, (uint32_t)dst + 0x1cu, 1.0f - s4);
    m_stf32(m, (uint32_t)dst + 0x20u, s2);
    m_stf32(m, (uint32_t)dst + 0x24u, 1.0f - s7);

    uint64_t f0 = m_ld64(m, (uint32_t)x20 + 0x28u);
    float    s8 = m_ldf32(m, (uint32_t)x20 + 0x24u) * m_ldf32(m, (uint32_t)x20 + 0xcu);
    c->x[0] = f0;
    t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)f0) + 0x20u), 0x02902584ull);
    int32_t sh_x = t30_fcvtzs_i32_f32(s8 * (float)(int32_t)(uint32_t)c->x[0]);
    m_st16(m, (uint32_t)dst + 0x30u, (uint16_t)(uint32_t)sh_x);

    uint64_t f1 = m_ld64(m, (uint32_t)x20 + 0x28u);
    c->x[0] = f1;
    t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)f1) + 0x28u), 0x029025a4ull);
    float    sy_2  = m_ldf32(m, (uint32_t)x20 + 0x10u);
    uint64_t f2    = m_ld64(m, (uint32_t)x20 + 0x28u);
    uint64_t buf2  = m_ld64(m, (uint32_t)x20 + 0x30u);
    float    lh_0  = sy_2 * (float)(int32_t)(uint32_t)c->x[0];
    float    lh_1  = sy_2 + lh_0;
    float    lh_f  = (m_ld8(m, (uint32_t)f2 + 9u) == 0u) ? lh_0 : lh_1;
#ifndef GAME_HOT_HLE_STANDALONE
    m_stf32(m, (uint32_t)buf2 + 0xbcu, lh_f); // inline 0x02903620 (2i)
#else
    c->x[0] = buf2;
    v_set_u32_zero_hi(c, 0u, t30_f32_to_u32(lh_f));
    t30_call(c, 0x02903620ull, 0x029025c8ull);
#endif

    m_st8(m, (uint32_t)dst + 0x32u, m_ld8(m, (uint32_t)x19 + 0x1fu));

    uint64_t f3 = m_ld64(m, (uint32_t)x20 + 0x28u);
    c->x[0] = f3;
    t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)f3) + 0x110u), 0x029025e0ull);
    m_st64(m, (uint32_t)dst + 0x28u, m_ld64(m, (uint32_t)x19 + 0x20u) | (c->x[0] & 1ull));

    c->x[30] = saved_lr;
}

// 121. 0x02902330: nn::font::CharWriter::PrintGlyph (41 insns)
void hle_game_02902330(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint64_t x1       = c->x[1];

    float s0, s8;
    float sc = m_ldf32(m, (uint32_t)x19 + 0xcu);
    float cw = (float)(uint32_t)m_ld16(m, (uint32_t)x1 + 0xcu);
    float lb = (float)(int32_t)(int16_t)m_ld16(m, (uint32_t)x1 + 8u);
    if (m_ld8(m, (uint32_t)x19 + 0x38u) != 0u) {
        s8 = m_ldf32(m, (uint32_t)x19 + 0x20u);
        s0 = ((s8 - (sc * cw)) * 0.5f) + (sc * lb);
    } else {
        s8 = sc * cw;
        s0 = sc * lb;
    }

    float px = s0 + m_ldf32(m, (uint32_t)x19 + 0x14u);
    c->x[0]  = x19;
    c->x[1]  = x1;
    v_set_u32_zero_hi(c, 0u, t30_f32_to_u32(px));
    t30_call_hle(c, hle_game_029023e0, 0x029023e0ull, 0x029023b4ull);

    m_stf32(m, (uint32_t)x19 + 0x14u, s8 + m_ldf32(m, (uint32_t)x19 + 0x14u));
    v_set_u32_zero_hi(c, 0u, t30_f32_to_u32(s8));
    c->x[30] = saved_lr;
}

// ============================================================================
// Wave H Eng 3: EUI LayoutEx/ScreenBase Callees + Pane Subclass vfn_98 Overrides
//               + TextBox COLD Callees (30 new PCs in t30; +3 in t3.c)
// ============================================================================

// ---- Deliverable 2: LayoutEx::calcLayout & ScreenBase::calcJob COLD Callees

// 122. 0x02dd44a0: eui::System::getAltDrawContext (5 insns)
void hle_game_02dd44a0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint32_t p = m_ldp32(m, m_ldp32(m, 0x0431b518u));
    c->x[0] = m_ld64(m, p + 0x438u);
}

// 123. 0x02b74000: eui::DrawInfo::bindContextBuffers (4 insns)
void hle_game_02b74000(Cpu *c) {
    uint8_t *m  = c->mem;
    uint64_t x0 = c->x[0];
    uint32_t x1 = (uint32_t)c->x[1];
    m_st64(m, x1 + 0xc8u, x0 + 0x120ull);
    m_st64(m, x1 + 0xd0u, x0 + 0x170ull);
}

// 124. 0x02efde80: gsys::LayerMgr::getLayerChecked (46 insns, COLD)
void hle_game_02efde80(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint32_t w0       = (uint32_t)c->x[0];

    uint32_t mgr = m_ldp32(m, m_ldp32(m, 0x042e8158u));
    uint32_t cnt = m_ld32(m, mgr + 0x20u);
    uint64_t arr = m_ld64(m, mgr + 0x28u);
    uint64_t idx = (cnt > w0) ? (uint64_t)(int64_t)(int32_t)w0 : 0ull;
    uint64_t x19 = m_ld64(m, (uint32_t)(arr + (idx << 3)));

    uint64_t gva = m_ld64(m, 0x042e8160u);
    if ((t30_ldarb(m, (uint32_t)gva) & 1u) == 0u) {
        c->x[0] = gva;
        t30_call(c, 0x0320e3e0ull, 0x02efdefcull);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t vt = m_ld64(m, 0x042e8170u) + 0x10ull;
            m_st64(m, m_ldp32(m, 0x042e8168u), vt);
            c->x[0] = m_ld64(m, 0x042e8160u);
            t30_call(c, 0x0320e3f0ull, 0x02efdf24ull);
        }
    }

    if (x19 == 0ull) {
        c->x[0]  = 0ull;
        c->x[30] = saved_lr;
        return;
    }

    uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x10u);
    c->x[0] = x19;
    c->x[1] = m_ld64(m, 0x042e8168u);
    t30_call(c, vfn, 0x02efdedcull);
    c->x[0]  = ((c->x[0] & 1ull) != 0ull) ? x19 : 0ull;
    c->x[30] = saved_lr;
}

// 125. 0x02931f70: nn::ui2d::PaneCaptureEffect::Calculate (139 insns, COLD)
void hle_game_02931f70(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x19      = c->x[1];

    uint64_t p0 = m_ld64(m, (uint32_t)x20);
    uint64_t mtx0 = m_ld64(m, (uint32_t)p0 + 0x70u);
    uint64_t mtx1 = m_ld64(m, (uint32_t)p0 + 0x78u);
    uint64_t mtx2 = m_ld64(m, (uint32_t)p0 + 0x80u);
    uint64_t mtx3 = m_ld64(m, (uint32_t)p0 + 0x88u);
    uint64_t mtx4 = m_ld64(m, (uint32_t)p0 + 0x90u);
    uint64_t mtx5 = m_ld64(m, (uint32_t)p0 + 0x98u);

    if (m_ld64(m, (uint32_t)x20 + 8u) == 0ull) {
        c->x[0] = p0;
        c->x[1] = 3ull;
        t30_call_hle(c, hle_game_0292df90, 0x0292df90ull, 0x02931fc8ull);
        if (c->x[0] != 0ull) {
            c->x[0] = m_ld64(m, (uint32_t)x20);
            c->x[1] = 3ull;
            t30_call_hle(c, hle_game_0292df90, 0x0292df90ull, 0x02931fd8ull);
            m_st64(m, (uint32_t)x20 + 8u, c->x[0]);
        }
    }

    if (m_ld64(m, (uint32_t)x20 + 0x58u) == 0ull) {
        c->x[0] = m_ld64(m, (uint32_t)x20);
        c->x[1] = 4ull;
        t30_call_hle(c, hle_game_0292df90, 0x0292df90ull, 0x02931ff0ull);
        if (c->x[0] != 0ull) {
            c->x[0] = m_ld64(m, (uint32_t)x20);
            c->x[1] = 4ull;
            t30_call_hle(c, hle_game_0292df90, 0x0292df90ull, 0x02932000ull);
            m_st64(m, (uint32_t)x20 + 0x58u, c->x[0]);
        }
    }

    if (m_ld64(m, (uint32_t)x20 + 8u) != 0ull) {
        m_st64(m, (uint32_t)x19 + 0x80u, mtx0);
        m_st64(m, (uint32_t)x19 + 0x88u, mtx1);
        m_st64(m, (uint32_t)x19 + 0x90u, mtx2);
        m_st64(m, (uint32_t)x19 + 0x98u, mtx3);
        m_st64(m, (uint32_t)x19 + 0xa0u, mtx4);
        m_st64(m, (uint32_t)x19 + 0xa8u, mtx5);
        m_st8(m, (uint32_t)x19 + 0x18bu, 0u);
        c->x[0] = x20;
        c->x[1] = x19;
        t30_call(c, 0x029321a0ull, 0x0293204cull);

        uint64_t obj18 = m_ld64(m, (uint32_t)x20 + 0x18u);
        uint64_t x21   = 0ull;
        if (obj18 != 0ull) {
            uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)obj18) + 0x48u);
            c->x[0] = obj18;
            t30_call(c, vfn, 0x02932060ull);
            x21 = c->x[0];
        }

        uint64_t gva1 = m_ld64(m, 0x04318e68u);
        if ((t30_ldarb(m, (uint32_t)gva1) & 1u) == 0u) {
            c->x[0] = gva1;
            t30_call(c, 0x0320e3e0ull, 0x02932134ull);
            if ((uint32_t)c->x[0] != 0u) {
                uint64_t gva2 = m_ld64(m, 0x04318cb0u);
                if ((t30_ldarb(m, (uint32_t)gva2) & 1u) == 0u) {
                    c->x[0] = gva2;
                    t30_call(c, 0x0320e3e0ull, 0x0293217cull);
                    if ((uint32_t)c->x[0] != 0u) {
                        m_st64(m, m_ldp32(m, 0x04318cb8u), 0ull);
                        c->x[0] = m_ld64(m, 0x04318cb0u);
                        t30_call(c, 0x0320e3f0ull, 0x02932198ull);
                    }
                }
                m_st64(m, m_ldp32(m, 0x04318e60u), m_ld64(m, 0x04318cb8u));
                c->x[0] = m_ld64(m, 0x04318e68u);
                t30_call(c, 0x0320e3f0ull, 0x02932168ull);
            }
        }

        if (x21 != 0ull) {
            uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)x21));
            c->x[0] = x21;
            t30_call(c, vfn, 0x029320a0ull);
            uint64_t rtti   = c->x[0];
            uint64_t target = m_ld64(m, 0x04318e60u);
            while (rtti != 0ull) {
                if (rtti == target) {
                    m_st8(m, (uint32_t)x21 + 0x158u,
                          (uint8_t)(m_ld8(m, (uint32_t)x21 + 0x158u) | 2u));
                    break;
                }
                rtti = m_ld64(m, (uint32_t)rtti);
            }
        }
    }

    if (m_ld64(m, (uint32_t)x20 + 0x58u) != 0ull) {
        m_st64(m, (uint32_t)x19 + 0x80u, mtx0);
        m_st64(m, (uint32_t)x19 + 0x88u, mtx1);
        m_st64(m, (uint32_t)x19 + 0x90u, mtx2);
        m_st64(m, (uint32_t)x19 + 0x98u, mtx3);
        m_st64(m, (uint32_t)x19 + 0xa0u, mtx4);
        m_st64(m, (uint32_t)x19 + 0xa8u, mtx5);
        m_st8(m, (uint32_t)x19 + 0x18bu, 0u);
        c->x[0] = x20;
        c->x[1] = x19;
        t30_call(c, 0x02932360ull, 0x02932114ull);
    }

    c->x[30] = saved_lr;
}

// 126. 0x029a34f0: sead::ReadWriteLock::~ReadWriteLock (10 insns)
void hle_game_029a34f0(Cpu *c) {
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    c->x[0] = x19 + 0x58ull;
    t30_call(c, 0x029a37e0ull, 0x029a3508ull);
    c->x[0]  = x19 + 8ull;
    c->x[30] = saved_lr;
    t30_tailcall(c, 0x029a37e0ull);
}

// 127. 0x02967c90: sead::ListImpl::popBack (20 insns, pure leaf)
void hle_game_02967c90(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x8 = (uint32_t)c->x[0];
    if ((int32_t)m_ld32(m, x8 + 0x10u) < 1) {
        c->x[0] = 0ull;
        return;
    }
    uint64_t node = m_ld64(m, x8);
    uint64_t prev = m_ld64(m, (uint32_t)node);
    if (prev != 0ull) {
        m_st64(m, (uint32_t)prev + 8u, m_ld64(m, (uint32_t)node + 8u));
    }
    uint64_t next = m_ld64(m, (uint32_t)node + 8u);
    if (next != 0ull) {
        m_st64(m, (uint32_t)next, m_ld64(m, (uint32_t)node));
    }
    m_st64(m, (uint32_t)node, 0ull);
    m_st64(m, (uint32_t)node + 8u, 0ull);
    m_st32(m, x8 + 0x10u, m_ld32(m, x8 + 0x10u) - 1u);
    c->x[0] = node;
}

// Shared helper for 0x029679b0 (operator delete) & 0x02967a20 (operator delete[])
ACNH_ALWAYS_INLINE void t30_sead_delete_impl(Cpu *c, uint64_t find_ret_lr) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

    uint64_t mgr = m_ld64(m, m_ldp32(m, 0x042d08a8u));
    if (mgr == 0ull) {
        c->x[0]  = x19;
        c->x[30] = saved_lr;
        t30_tailcall(c, 0x028f9ca0ull);
        return;
    }
    if (x19 == 0ull) {
        c->x[30] = saved_lr;
        return;
    }
    c->x[0] = mgr;
    c->x[1] = x19;
    t30_call(c, 0x02988e90ull, find_ret_lr);
    uint64_t heap = c->x[0];
    if (heap == 0ull) {
        c->x[30] = saved_lr;
        return;
    }
    uint64_t free_fn = m_ld64(m, m_ldp32(m, (uint32_t)heap) + 0x38u);
    c->x[0]  = heap;
    c->x[1]  = x19;
    c->x[30] = saved_lr;
    t30_tailcall(c, free_fn);
}

// 128. 0x029679b0: sead::operator delete (25 insns)
void hle_game_029679b0(Cpu *c) {
    t30_sead_delete_impl(c, 0x029679dcull);
}

// 129. 0x02967a20: sead::operator delete[] (25 insns)
void hle_game_02967a20(Cpu *c) {
    t30_sead_delete_impl(c, 0x02967a4cull);
}

// 130. 0x02da6c80: eui::Job::~Job (47 insns)
void hle_game_02da6c80(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

    m_st64(m, (uint32_t)x19, m_ld64(m, 0x04321f30u) + 0x10ull);

    static const uint32_t k_lists[3][3] = {
        { 0x60u, 0x70u, 0x74u },
        { 0x48u, 0x58u, 0x5cu },
        { 0x30u, 0x40u, 0x44u },
    };
    static const uint64_t k_lrs[3][2] = {
        { 0x02da6cb4ull, 0x02da6cc8ull },
        { 0x02da6ce4ull, 0x02da6cf8ull },
        { 0x02da6d14ull, 0x02da6d28ull },
    };

    for (uint32_t li = 0u; li < 3u; li++) {
        uint32_t base_off = k_lists[li][0];
        uint32_t cnt_off  = k_lists[li][1];
        uint32_t node_off = k_lists[li][2];
        while (m_ld32(m, (uint32_t)x19 + cnt_off) != 0u) {
            c->x[0] = x19 + (uint64_t)base_off;
            t30_call_hle(c, hle_game_02967c90, 0x02967c90ull, k_lrs[li][0]);
            uint64_t node = c->x[0];
            if (node != 0ull) {
                int64_t  off = (int64_t)(int32_t)m_ld32(m, (uint32_t)x19 + node_off);
                uint64_t obj = node - (uint64_t)off;
                if (obj != 0ull) {
                    c->x[0] = obj;
                    t30_call_hle(c, hle_game_029679b0, 0x029679b0ull, k_lrs[li][1]);
                }
            }
        }
    }

    c->x[30] = saved_lr;
}

// 131. 0x02cac6a0: eui::PartsBuffer::finalize (16 insns)
void hle_game_02cac6a0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint64_t x0 = c->x[0];
    if (m_ld8(m, (uint32_t)x0 + 0x16u) == 0u) {
        return;
    }
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = x0;
    uint64_t vfn      = m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0x18u);
    c->x[0] = x19;
    t30_call(c, vfn, 0x02cac6c4ull);
    uint64_t p8 = m_ld64(m, (uint32_t)x19 + 8u);
    if (p8 != 0ull) {
        c->x[0] = p8;
        t30_call_hle(c, hle_game_02967a20, 0x02967a20ull, 0x02cac6d0ull);
    }
    m_st8(m, (uint32_t)x19 + 0x16u, 0u);
    c->x[30] = saved_lr;
}

// ---- Deliverable 3: Pane Subclass vfn_98 Overrides + Material CB Leaves

// 132. 0x0294b010: nn::ui2d::Window::vt[+0x78] thunk (4 insns, 13 vtables)
void hle_game_0294b010(Cpu *c) {
    uint64_t vfn = m_ld64(c->mem, m_ldp32(c->mem, (uint32_t)c->x[0]) + 0x70u);
    c->x[2] = (uint64_t)((uint32_t)c->x[2] & 1u);
    t30_tailcall(c, vfn);
}

// 133. 0x0292a1a0: nn::ui2d::Material::GetVertexUniformBuffer (8 insns)
void hle_game_0292a1a0(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t base = m_ld64(m, m_ldp32(m, (uint32_t)c->x[1] + 0xc8u) + 0x38u);
    c->x[0] = (base != 0ull) ? (base + (uint64_t)m_ld32(m, (uint32_t)c->x[0] + 0x30u)) : 0ull;
}

// 134. 0x0292ac90: nn::ui2d::Material::GetPixelUniformBuffer (8 insns)
void hle_game_0292ac90(Cpu *c) {
    const uint8_t *m = c->mem;
    uint64_t base = m_ld64(m, m_ldp32(m, (uint32_t)c->x[1] + 0xc8u) + 0x38u);
    c->x[0] = (base != 0ull) ? (base + (uint64_t)m_ld32(m, (uint32_t)c->x[0] + 0x34u)) : 0ull;
}

// 135. 0x02cd6480: eui::TextBoxEx::Calculate (74 insns, 4 vtables, vt[+0x98])
void hle_game_02cd6480(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x20      = c->x[0];
    uint64_t x19      = c->x[1];
    c->x[3] = (uint64_t)((uint32_t)c->x[3] & 1u);
    t30_call_hle(c, hle_game_0292edc0, 0x0292edc0ull, 0x02cd649cull);

    if (m_ld16(m, (uint32_t)x20 + 0x112u) == 0u) {
        c->x[30] = saved_lr;
        return;
    }

    uint64_t font;
#ifndef GAME_HOT_HLE_STANDALONE
    font = m_ld64(m, (uint32_t)x20 + 0xf0u);
#else
    c->x[0] = x20;
    t30_call(c, 0x0293cb70ull, 0x02cd64acull);
    font = c->x[0];
#endif
    if (font == 0ull) {
        c->x[30] = saved_lr;
        return;
    }

    {
        uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)x20) + 0x58u);
        c->x[0] = x20;
        c->x[1] = 0ull;
        t30_call(c, vfn, 0x02cd64c4ull);
        if (c->x[0] == 0ull) {
            c->x[30] = saved_lr;
            return;
        }
    }

    uint32_t w9  = (uint32_t)m_ld16(m, (uint32_t)x20 + 0x114u);
    uint32_t w10 = m_ld32(m, (uint32_t)x20 + 0x178u);
    uint32_t w8  = (w9 >> 2) & 1u;
    if (w10 == 2u) {
        uint32_t p10 = m_ldp32(m, m_ldp32(m, m_ldp32(m, m_ldp32(m, 0x042d0c80u)) + 0x400u) + 0x10u);
        if (m_ld8(m, p10 + 0x3du) == 0u) {
            uint32_t cmp_lo = (m_ld32(m, (uint32_t)x20 + 0x17cu) < m_ld32(m, p10 + 0x38u)) ? 1u : 0u;
            w8 = cmp_lo | ((w9 & 4u) >> 2);
        }
    } else if (w10 == 1u) {
        uint32_t p10 = m_ldp32(m, m_ldp32(m, m_ldp32(m, m_ldp32(m, 0x042d0c80u)) + 0x400u) + 0x10u);
        uint32_t eq0 = (m_ld8(m, p10 + 0x3du) == 0u) ? 1u : 0u;
        w8 = eq0 | ((w9 & 4u) >> 2);
    }

    uint64_t p188 = m_ld64(m, (uint32_t)x20 + 0x188u);
    if (p188 != 0ull) {
        w8 |= (m_ld8(m, (uint32_t)p188 + 0x1cu) != 0u) ? 1u : 0u;
    }

    if ((w8 & 1u) != 0u) {
        c->x[0] = x20;
        t30_call(c, 0x02cd65b0ull, 0x02cd6570ull);
    }

#ifndef GAME_HOT_HLE_STANDALONE
    m_st64(m, m_ldp32(m, (uint32_t)x20 + 0x148u) + 0xb0u, m_ld64(m, (uint32_t)x19 + 0xd0u));
#else
    c->x[0] = m_ld64(m, (uint32_t)x20 + 0x148u);
    c->x[1] = m_ld64(m, (uint32_t)x19 + 0xd0u);
    t30_call(c, 0x029028c0ull, 0x02cd657cull);
#endif

    c->x[0] = x20;
    t30_call(c, 0x0292ff10ull, 0x02cd6584ull);
    c->x[1] = x19;
    t30_call_hle(c, hle_game_029288f0, 0x029288f0ull, 0x02cd658cull);

    c->x[0]  = x20;
    c->x[1]  = x19;
    c->x[30] = saved_lr;
    t30_tailcall(c, 0x02cd6300ull);
}

// 136. 0x02b61410: eui::CapturePane::Calculate (93 insns, 4 vtables, vt[+0x98])
void hle_game_02b61410(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint64_t x21      = c->x[1];
    uint64_t x20      = c->x[2];
    uint32_t w22      = (uint32_t)c->x[3];

    if ((m_ld8(m, (uint32_t)x19 + 0xd3u) == 0u && m_ld8(m, (uint32_t)x19 + 0xd4u) == 0u) ||
        (m_ld8(m, (uint32_t)x19 + 0x58u) & 1u) == 0u ||
        m_ld8(m, (uint32_t)x19 + 0x59u) == 0u) {
        return;
    }

    uint64_t sp  = saved_sp - 0x170ull;
    uint64_t x29 = sp + 0x160ull;
    c->sp        = sp;

    m_st8(m, (uint32_t)x19 + 0xd5u, 1u);
    uint8_t w23 = m_ld8(m, (uint32_t)x20 + 0x1fu);
    m_st8(m, (uint32_t)x20 + 0x1fu, 0u);
    m_st8(m, (uint32_t)x20 + 0x28u, 0u);

    // Save 64-byte projection matrix [x21+0x10..0x4f] -> [x29-0x70]
    memcpy(m + (uint32_t)(x29 - 0x70ull), m + (uint32_t)x21 + 0x10u, 64u);

    float s5 = m_ldf32(m, (uint32_t)x19 + 0x50u) * 0.5f;
    float s2 = 0.0f;
    int   use_ortho = 0;
    if (s5 != 0.0f) {
        s2 = m_ldf32(m, (uint32_t)x19 + 0x54u) * 0.5f;
        if (s2 != 0.0f) {
            use_ortho = 1;
        }
    }

    if (use_ortho) {
        float s1 = m_ldf32(m, 0x039d6064u); // 300.0f
        v_set_u32_zero_hi(c, 0u, 0u);
        v_set_u32_zero_hi(c, 1u, t30_f32_to_u32(s1));
        v_set_u32_zero_hi(c, 2u, t30_f32_to_u32(s2));
        v_set_u32_zero_hi(c, 3u, t30_f32_to_u32(t30_fneg_f32(s2)));
        v_set_u32_zero_hi(c, 4u, t30_f32_to_u32(t30_fneg_f32(s5)));
        v_set_u32_zero_hi(c, 5u, t30_f32_to_u32(s5));
        c->x[0] = sp;
        t30_call(c, 0x029a75a0ull, 0x02b614d4ull);
        c->x[0] = sp;
        t30_call(c, 0x029a6ce0ull, 0x02b614dcull);
        memcpy(m + (uint32_t)sp + 0xb0u, m + (uint32_t)c->x[0], 64u);
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = sp;
        t30_call(c, 0x029a6c50ull, 0x02b614f4ull);
#endif
    } else {
        memcpy(m + (uint32_t)sp + 0xb0u, m + 0x039d5680u, 16u);
        memcpy(m + (uint32_t)sp + 0xc0u, m + 0x039d59a0u, 16u);
        memcpy(m + (uint32_t)sp + 0xd0u, m + 0x039d50f0u, 16u);
        memcpy(m + (uint32_t)sp + 0xe0u, m + 0x039d5a00u, 16u);
    }

#ifndef GAME_HOT_HLE_STANDALONE
    memcpy(m + (uint32_t)x21 + 0x10u, m + (uint32_t)sp + 0xb0u, 64u);
#else
    c->x[0] = x21;
    c->x[1] = sp + 0xb0ull;
    t30_call(c, 0x02916d20ull, 0x02b6152cull);
#endif

    c->x[0] = x19;
    c->x[1] = x21;
    c->x[2] = x20;
    c->x[3] = (uint64_t)(w22 & 1u);
    t30_call_hle(c, hle_game_0292edc0, 0x0292edc0ull, 0x02b61540ull);

#ifndef GAME_HOT_HLE_STANDALONE
    memcpy(m + (uint32_t)x21 + 0x10u, m + (uint32_t)(x29 - 0x70ull), 64u);
#else
    c->x[0] = x21;
    c->x[1] = x29 - 0x70ull;
    t30_call(c, 0x02916d20ull, 0x02b6154cull);
#endif

    m_st8(m, (uint32_t)x20 + 0x1fu, w23);
    uint8_t b28 = m_ld8(m, (uint32_t)x20 + 0x28u);
    uint8_t d2  = m_ld8(m, (uint32_t)x19 + 0xd2u);
    d2 = (b28 != 0u) ? (uint8_t)(d2 | 0x40u) : (uint8_t)(d2 & 0xbfu);
    m_st8(m, (uint32_t)x19 + 0xd2u, d2);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 137. 0x02b62470: eui::CapturePaneBase::Calculate (79 insns, 4 vtables, vt[+0x98])
void hle_game_02b62470(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x22      = c->x[0];
    uint64_t x20      = c->x[1];
    uint64_t x19      = c->x[2];
    uint32_t w21      = (uint32_t)c->x[3];

    if ((m_ld8(m, (uint32_t)x22 + 0x58u) & 1u) == 0u ||
        m_ld8(m, (uint32_t)x22 + 0x59u) == 0u) {
        return;
    }

    uint64_t sp  = saved_sp - 0x170ull;
    uint64_t x29 = sp + 0x160ull;
    c->sp        = sp;

    uint8_t w23 = m_ld8(m, (uint32_t)x19 + 0x1fu);
    m_st8(m, (uint32_t)x19 + 0x1fu, 0u);

    memcpy(m + (uint32_t)(x29 - 0x70ull), m + (uint32_t)x20 + 0x10u, 64u);

    float s5 = m_ldf32(m, (uint32_t)x22 + 0x50u) * 0.5f;
    float s2 = 0.0f;
    int   use_ortho = 0;
    if (s5 != 0.0f) {
        s2 = m_ldf32(m, (uint32_t)x22 + 0x54u) * 0.5f;
        if (s2 != 0.0f) {
            use_ortho = 1;
        }
    }

    if (use_ortho) {
        float s1 = m_ldf32(m, 0x039d6064u); // 300.0f
        v_set_u32_zero_hi(c, 0u, 0u);
        v_set_u32_zero_hi(c, 1u, t30_f32_to_u32(s1));
        v_set_u32_zero_hi(c, 2u, t30_f32_to_u32(s2));
        v_set_u32_zero_hi(c, 3u, t30_f32_to_u32(t30_fneg_f32(s2)));
        v_set_u32_zero_hi(c, 4u, t30_f32_to_u32(t30_fneg_f32(s5)));
        v_set_u32_zero_hi(c, 5u, t30_f32_to_u32(s5));
        c->x[0] = sp;
        t30_call(c, 0x029a75a0ull, 0x02b62518ull);
        c->x[0] = sp;
        t30_call(c, 0x029a6ce0ull, 0x02b62520ull);
        memcpy(m + (uint32_t)sp + 0xb0u, m + (uint32_t)c->x[0], 64u);
#ifdef GAME_HOT_HLE_STANDALONE
        c->x[0] = sp;
        t30_call(c, 0x029a6c50ull, 0x02b62538ull);
#endif
    } else {
        memcpy(m + (uint32_t)sp + 0xb0u, m + 0x039d5680u, 16u);
        memcpy(m + (uint32_t)sp + 0xc0u, m + 0x039d59a0u, 16u);
        memcpy(m + (uint32_t)sp + 0xd0u, m + 0x039d50f0u, 16u);
        memcpy(m + (uint32_t)sp + 0xe0u, m + 0x039d5a00u, 16u);
    }

#ifndef GAME_HOT_HLE_STANDALONE
    memcpy(m + (uint32_t)x20 + 0x10u, m + (uint32_t)sp + 0xb0u, 64u);
#else
    c->x[0] = x20;
    c->x[1] = sp + 0xb0ull;
    t30_call(c, 0x02916d20ull, 0x02b62570ull);
#endif

    c->x[0] = x22;
    c->x[1] = x20;
    c->x[2] = x19;
    c->x[3] = (uint64_t)(w21 & 1u);
    t30_call_hle(c, hle_game_0292edc0, 0x0292edc0ull, 0x02b62584ull);

#ifndef GAME_HOT_HLE_STANDALONE
    memcpy(m + (uint32_t)x20 + 0x10u, m + (uint32_t)(x29 - 0x70ull), 64u);
#else
    c->x[0] = x20;
    c->x[1] = x29 - 0x70ull;
    t30_call(c, 0x02916d20ull, 0x02b62590ull);
#endif

    m_st8(m, (uint32_t)x19 + 0x1fu, w23);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 138. 0x02b67fd0: eui::BlurPicture::Calculate (58 insns, 4 vtables, vt[+0x98])
void hle_game_02b67fd0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x22      = c->x[0];
    uint64_t x21      = c->x[1];
    uint64_t x20      = c->x[2];
    uint32_t w19      = (uint32_t)c->x[3];

    c->x[0] = x22;
    t30_call(c, 0x0292ff10ull, 0x02b67ff4ull);
    uint64_t mat = c->x[0];

    uint32_t w10 = m_ld32(m, (uint32_t)mat + 0x10u);
    uint32_t w11 = (((w10 & 3u) << 4) + (w10 & 0x30u)) | ((w10 >> 6) & 8u);
    uint32_t w17 = (w10 >> 4) & 0x1cu;
    uint32_t w13 = w17 + ((w10 >> 8) & 0xcu);
    uint32_t w14 = w10 >> 12;
    w13 += (w14 & 8u);
    w13 += ((w10 >> 12) & 1u) * 0xcu;
    w13 += ((w10 >> 16) & 1u) * 0x1cu;
    w13 += (w14 & 0x10u) * ((w10 >> 6) & 7u);
    uint32_t w12 = ((w10 >> 13) & 3u) + ((w10 >> 2) & 3u);
    uint32_t off = (((w10 >> 17) & 1u) * 0x74u + w13) + w11 + w12 * 0x14u;

    uint64_t x9  = m_ld64(m, (uint32_t)mat + 0x18u) + (uint64_t)(int64_t)(int32_t)off;
    uint64_t x8  = (uint64_t)m_ld8(m, (uint32_t)x22 + 0x378u) << 5;
    v_set_u32_zero_hi(c, 0u, m_ld32(m, (uint32_t)(x9 + x8)));
    c->x[0] = m_ld64(m, (uint32_t)x22 + 0x100u);
    c->x[1] = x21;
    t30_call(c, 0x02949600ull, 0x02b68098ull);

    c->x[0]  = x22;
    c->x[1]  = x21;
    c->x[2]  = x20;
    c->x[3]  = (uint64_t)(w19 & 1u);
    c->x[30] = saved_lr;
    t30_tailcall_hle(c, hle_game_02935620, 0x02935620ull);
}

// 139. 0x02b79630: eui::ScrollListPane::Calculate (70 insns, 4 vtables, vt[+0x98])
void hle_game_02b79630(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x22      = c->x[0];
    uint64_t x20      = c->x[1];
    uint64_t x19      = c->x[2];
    uint32_t w21      = (uint32_t)c->x[3];

    if (m_ld8(m, (uint32_t)x22 + 0xddu) != 0u &&
        (m_ld8(m, (uint32_t)x22 + 0x58u) & 1u) != 0u &&
        m_ld8(m, (uint32_t)x22 + 0x59u) != 0u) {
        c->x[0] = x22;
        if ((m_ld8(m, (uint32_t)x22 + 0xdfu) & 1u) == 0u) {
            t30_call(c, 0x02b79d20ull, 0x02b79678ull);
        } else {
            t30_call(c, 0x02b797e0ull, 0x02b7968cull);
        }
        if ((c->x[0] & 1ull) != 0ull) {
            if ((m_ld8(m, (uint32_t)x22 + 0x58u) & 4u) != 0u) {
                c->x[0] = x22;
                t30_call(c, 0x02b7a260ull, 0x02b796a0ull);
            }
            m_st8(m, (uint32_t)x22 + 0xddu, 0u);
        } else {
            m_st8(m, (uint32_t)x22 + 0xddu, 1u);
        }
    }

    float s0 = m_ldf32(m, (uint32_t)x22 + 0xd4u);
    float s1 = m_ldf32(m, (uint32_t)x22 + 0xd8u);
    if (!(s0 == s1)) {
        float    delta = s0 - s1;
        uint64_t head  = x22 + 0x20ull;
        uint64_t node  = m_ld64(m, (uint32_t)x22 + 0x28u);
        uint32_t foff  = ((m_ld8(m, (uint32_t)x22 + 0xdfu) & 1u) != 0u) ? 0x2cu : 0x28u;
        while (node != head) {
            float v = m_ldf32(m, (uint32_t)node + foff);
            m_st8(m, (uint32_t)node + 0x50u, (uint8_t)(m_ld8(m, (uint32_t)node + 0x50u) | 0x10u));
            m_stf32(m, (uint32_t)node + foff, delta + v);
            node = m_ld64(m, (uint32_t)node + 8u);
        }
        m_st32(m, (uint32_t)x22 + 0xd8u, m_ld32(m, (uint32_t)x22 + 0xd4u));
    }

    c->x[0]  = x22;
    c->x[1]  = x20;
    c->x[2]  = x19;
    c->x[3]  = (uint64_t)(w21 & 1u);
    c->x[30] = saved_lr;
    t30_tailcall_hle(c, hle_game_0292edc0, 0x0292edc0ull);
}

// 140. 0x02920500: nn::ui2d::CapturePane::Calculate (92 insns, 1 vtable, vt[+0x98])
void hle_game_02920500(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint64_t x20      = c->x[1];
    uint64_t x21      = c->x[2];
    uint32_t w22      = (uint32_t)c->x[3];

    uint64_t sp  = saved_sp - 0xe0ull;
    uint64_t x29 = sp + 0xd0ull;
    c->sp        = sp;

    // Save 64-byte projection matrix [x20+0x10..0x4f] -> [x29-0x60]
    memcpy(m + (uint32_t)(x29 - 0x60ull), m + (uint32_t)x20 + 0x10u, 64u);

    float s4_in = m_ldf32(m, (uint32_t)x19 + 0x50u);
    float s5_in = m_ldf32(m, (uint32_t)x19 + 0x54u);
    float s1    = s5_in * -0.5f;
    float s4    = s4_in * 0.5f;
    float s0    = s5_in * 0.5f;
    float s5    = s4 + s4;
    s1          = s1 - s0;
    s0          = s0 - s0;
    s5          = 1.0f / s5;
    s1          = 1.0f / s1;
    s4          = s4 - s4;
    float r1w   = t30_fneg_f32(s0 * s1);
    float r0w   = t30_fneg_f32(s4 * s5);
    float r0x   = s5 + s5;
    float r1y   = s1 + s1;

    // Row 0: { r0x, 0, 0, r0w }, Row 1: { 0, r1y, 0, r1w }
    m_stf32(m, (uint32_t)sp + 0x30u, r0x);
    m_st32(m,  (uint32_t)sp + 0x34u, 0u);
    m_st32(m,  (uint32_t)sp + 0x38u, 0u);
    m_stf32(m, (uint32_t)sp + 0x3cu, r0w);
    m_st32(m,  (uint32_t)sp + 0x40u, 0u);
    m_stf32(m, (uint32_t)sp + 0x44u, r1y);
    m_st32(m,  (uint32_t)sp + 0x48u, 0u);
    m_stf32(m, (uint32_t)sp + 0x4cu, r1w);
    memcpy(m + (uint32_t)sp + 0x50u, m + 0x039d5660u, 16u);
    memcpy(m + (uint32_t)sp + 0x60u, m + 0x039d5a00u, 16u);

#ifndef GAME_HOT_HLE_STANDALONE
    memcpy(m + (uint32_t)x20 + 0x10u, m + (uint32_t)sp + 0x30u, 64u);
    // Inline 0x0293f010(sp, x20) (15i pure leaf)
    memcpy(m + (uint32_t)sp + 0x00u, m + 0x039d5680u, 16u);
    memcpy(m + (uint32_t)sp + 0x10u,
           m + (((m_ld8(m, (uint32_t)x20 + 0x18eu) & 8u) != 0u) ? 0x039d5960u : 0x039d59a0u),
           16u);
    memcpy(m + (uint32_t)sp + 0x20u, m + 0x039d50f0u, 16u);
#else
    c->x[0] = x20;
    c->x[1] = sp + 0x30ull;
    t30_call(c, 0x02916d20ull, 0x029205dcull);
    c->x[0] = sp;
    c->x[1] = x20;
    t30_call(c, 0x0293f010ull, 0x029205e8ull);
#endif

    memcpy(m + (uint32_t)x19 + 0x70u, m + (uint32_t)sp, 48u);
    m_st8(m, (uint32_t)x19 + 0x58u, (uint8_t)(m_ld8(m, (uint32_t)x19 + 0x58u) | 0x40u));

    c->x[0] = x19;
    c->x[1] = x20;
    c->x[2] = x21;
    c->x[3] = (uint64_t)(w22 & 1u);
    t30_call_hle(c, hle_game_0292edc0, 0x0292edc0ull, 0x02920638ull);

#ifndef GAME_HOT_HLE_STANDALONE
    memcpy(m + (uint32_t)x20 + 0x10u, m + (uint32_t)(x29 - 0x60ull), 64u);
#else
    c->x[0] = x20;
    c->x[1] = x29 - 0x60ull;
    t30_call(c, 0x02916d20ull, 0x02920644ull);
#endif

    uint64_t cb = m_ld64(m, (uint32_t)x20 + 0x168u);
    if (cb != 0ull) {
        c->x[0] = x20;
        c->x[1] = x19;
        c->x[2] = m_ld64(m, (uint32_t)x20 + 0x170u);
        t30_call(c, cb, 0x0292065cull);
    }

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 141. 0x0249bd80: App::CustomPane::Calculate (36 insns, 1 vtable, vt[+0x98])
void hle_game_0249bd80(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x22      = c->x[0];
    uint64_t x20      = c->x[1];
    uint64_t x19      = c->x[2];
    uint32_t w21      = (uint32_t)c->x[3];

    uint64_t sp = saved_sp - 0x50ull;
    c->sp       = sp;

    uint64_t x8 = m_ld64(m, (uint32_t)x22 + 0xd8u);
    if (x8 != 0ull) {
        uint32_t s8_bits = m_ld32(m, (uint32_t)x8 + 0x50u);
        m_st64(m, (uint32_t)sp, 0ull);
        m_st32(m, (uint32_t)sp + 8u, 0u);
        m_st64(m, (uint32_t)sp + 0x18u, x8);
        c->x[0] = sp + 0x18ull;
        c->x[1] = sp;
        t30_call(c, 0x024c7f70ull, 0x0249bdccull);

        uint64_t x8_2 = m_ld64(m, (uint32_t)x22 + 0xd8u);
        v_set_u32_zero_hi(c, 0u, s8_bits);
        v_set_u32_zero_hi(c, 1u, m_ld32(m, (uint32_t)sp));
        c->x[0] = x22;
        c->x[1] = (uint64_t)m_ld8(m, (uint32_t)x8_2 + 0x5au);
        t30_call(c, 0x0249be10ull, 0x0249bde4ull);
    }

    c->x[0] = x22;
    c->x[1] = x20;
    c->x[2] = x19;
    c->x[3] = (uint64_t)(w21 & 1u);
    t30_call_hle(c, hle_game_0292edc0, 0x0292edc0ull, 0x0249bdf8ull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 142. 0x024c28b0: App::BalloonTextPane::CalculateImpl (190 insns, called by 0x024c2740)
void hle_game_024c28b0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x22      = c->x[0];
    uint64_t x19      = c->x[1];
    uint64_t x20      = c->x[2];
    uint32_t w21      = (uint32_t)c->x[3];

    uint64_t sp  = saved_sp - 0x1a0ull;
    uint64_t x29 = sp + 0x190ull;
    c->sp        = sp;

    uint64_t x23 = m_ld64(m, (uint32_t)x22 + 0x28u) - 8ull;

    uint64_t gva70 = m_ld64(m, 0x0430e070u);
    if ((t30_ldarb(m, (uint32_t)gva70) & 1u) == 0u) {
        c->x[0] = gva70;
        t30_call(c, 0x0320e3e0ull, 0x024c2b44ull);
        if ((uint32_t)c->x[0] != 0u) {
            uint64_t gva60 = m_ld64(m, 0x0430e060u);
            if ((t30_ldarb(m, (uint32_t)gva60) & 1u) == 0u) {
                c->x[0] = gva60;
                t30_call(c, 0x0320e3e0ull, 0x024c2b88ull);
                if ((uint32_t)c->x[0] != 0u) {
                    m_st64(m, m_ldp32(m, 0x0430e068u), 0ull);
                    c->x[0] = m_ld64(m, 0x0430e060u);
                    t30_call(c, 0x0320e3f0ull, 0x024c2ba4ull);
                }
            }
            m_st64(m, m_ldp32(m, 0x0430e078u), m_ld64(m, 0x0430e068u));
            c->x[0] = m_ld64(m, 0x0430e070u);
            t30_call(c, 0x0320e3f0ull, 0x024c2b78ull);
        }
    }

    {
        uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)x23) + 0x10u);
        c->x[0] = x23;
        t30_call(c, vfn, 0x024c2904ull);
        uint64_t rtti   = c->x[0];
        uint64_t target = m_ld64(m, 0x0430e078u);
        int      match  = 0;
        while (rtti != 0ull) {
            if (rtti == target) {
                match = 1;
                break;
            }
            rtti = m_ld64(m, (uint32_t)rtti);
        }
        if (!match) {
            x23 = 0ull;
        }
    }

    c->x[0] = x23;
    c->x[1] = 0x03976f9dull;
    t30_call_hle(c, hle_game_02930000, 0x02930000ull, 0x024c2934ull);
    uint64_t ud1 = c->x[0];
    int32_t  w8  = (ud1 != 0ull)
                       ? (int32_t)m_ld32(m, (uint32_t)(ud1 + (uint64_t)m_ld32(m, (uint32_t)ud1 + 4u)))
                       : 0;
    if (ud1 != 0ull && w8 != 0) {
        uint64_t tbl   = m_ld64(m, m_ldp32(m, 0x0430ecf8u)) + 0x3e18ull;
        uint64_t entry = ((uint32_t)w8 < 0x75u) ? (tbl + ((uint64_t)(int64_t)w8 << 2)) : tbl;
        uint64_t e0    = m_ld64(m, (uint32_t)x22 + 0xe0u);
        m_st32(m, (uint32_t)e0 + 0x90u, m_ld32(m, (uint32_t)entry));
    } else {
        c->x[0] = x23;
        c->x[1] = 0x0396728bull;
        t30_call_hle(c, hle_game_02930000, 0x02930000ull, 0x024c2984ull);
        uint64_t ud2 = c->x[0];
        uint64_t dp  = ud2 + (uint64_t)m_ld32(m, (uint32_t)ud2 + 4u);
        uint64_t e0  = m_ld64(m, (uint32_t)x22 + 0xe0u);
        m_st8(m, (uint32_t)e0 + 0x93u, (uint8_t)m_ld32(m, (uint32_t)dp + 0u));
        m_st8(m, (uint32_t)e0 + 0x92u, (uint8_t)m_ld32(m, (uint32_t)dp + 4u));
        m_st8(m, (uint32_t)e0 + 0x91u, (uint8_t)m_ld32(m, (uint32_t)dp + 8u));
        m_st8(m, (uint32_t)e0 + 0x90u, (uint8_t)m_ld32(m, (uint32_t)dp + 12u));
    }

    {
        uint64_t e0   = m_ld64(m, (uint32_t)x22 + 0xe0u);
        uint32_t c0   = (uint32_t)m_ld8(m, (uint32_t)e0 + 0x93u);
        uint32_t c1   = (uint32_t)m_ld8(m, (uint32_t)e0 + 0x92u);
        uint32_t c2   = (uint32_t)m_ld8(m, (uint32_t)e0 + 0x91u);
        uint32_t c3   = (uint32_t)m_ld8(m, (uint32_t)e0 + 0x90u);
        uint32_t col  = c0 | (c1 << 8) | (c2 << 16) | (c3 << 24);
        uint16_t f114 = m_ld16(m, (uint32_t)x23 + 0x114u);
        if (m_ld32(m, (uint32_t)x23 + 0xe8u) != col || m_ld32(m, (uint32_t)x23 + 0xecu) != col) {
            m_st16(m, (uint32_t)x23 + 0x114u, (uint16_t)(f114 | 4u));
            m_st32(m, (uint32_t)x23 + 0xe8u, col);
            m_st32(m, (uint32_t)x23 + 0xecu, col);
        }
    }

    memcpy(m + (uint32_t)(x29 - 0x80ull), m + (uint32_t)x19 + 0x10u, 64u);

    c->x[0] = sp;
    t30_call(c, 0x029a5400ull, 0x024c2aa0ull);
    uint64_t proj_sp = sp + 0x60ull;
    c->x[0] = proj_sp;
    t30_call(c, 0x029a7520ull, 0x024c2aacull);

    uint64_t e0_2 = m_ld64(m, (uint32_t)x22 + 0xe0u);
    uint64_t x24  = m_ld64(m, (uint32_t)e0_2 + 0x80u);
    uint64_t x25  = e0_2 + 0x98ull;
    t30_call(c, 0x0247d0a0ull, 0x024c2abcull);
    c->x[4] = c->x[0] & 1ull;
    c->x[0] = sp;
    c->x[1] = x24;
    c->x[2] = m_ld64(m, 0x042e8bf8u);
    c->x[3] = x25;
    t30_call(c, 0x024ce590ull, 0x024c2ad8ull);

    c->x[0] = proj_sp;
    t30_call_hle(c, hle_game_029a6c70, 0x029a6c70ull, 0x024c2ae0ull);
#ifndef GAME_HOT_HLE_STANDALONE
    memcpy(m + (uint32_t)x19 + 0x10u, m + (uint32_t)c->x[0], 64u);
#else
    c->x[1] = c->x[0];
    c->x[0] = x19;
    t30_call(c, 0x02916d20ull, 0x024c2aecull);
#endif

    c->x[0] = x22;
    c->x[1] = x19;
    c->x[2] = x20;
    c->x[3] = (uint64_t)(w21 & 1u);
    t30_call_hle(c, hle_game_0292edc0, 0x0292edc0ull, 0x024c2b00ull);

#ifndef GAME_HOT_HLE_STANDALONE
    memcpy(m + (uint32_t)x19 + 0x10u, m + (uint32_t)(x29 - 0x80ull), 64u);
#else
    c->x[0] = x19;
    c->x[1] = x29 - 0x80ull;
    t30_call(c, 0x02916d20ull, 0x024c2b0cull);
    c->x[0] = proj_sp;
    t30_call(c, 0x029a6c50ull, 0x024c2b14ull);
#endif

    c->x[0] = sp;
    t30_call(c, 0x029a4dd0ull, 0x024c2b1cull);

    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// 143. 0x024c2740: App::BalloonTextPane::Calculate (89 insns, 1 vtable, vt[+0x98])
void hle_game_024c2740(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];
    uint64_t x22      = c->x[1];
    uint64_t x21      = c->x[2];
    uint32_t w20      = (uint32_t)c->x[3];

    c->x[0] = m_ld64(m, m_ldp32(m, 0x0430e2d8u));
    t30_call(c, 0x024c4550ull, 0x024c2774ull);
    uint64_t x23 = c->x[0];

    c->x[0] = x19;
    t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x19) + 0xe0u), 0x024c2788ull);
    uint32_t w24 = (uint32_t)c->x[0];

    c->x[0] = x23;
    t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x23) + 0x50u), 0x024c279cull);
    if ((w24 & 1u) != 0u && (c->x[0] & 1ull) != 0ull) {
        c->x[0] = x23;
        t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)x23) + 0x48u), 0x024c27b4ull);
    }

    if (m_ld8(m, (uint32_t)x19 + 0xd2u) == 0u && m_ld8(m, (uint32_t)x19 + 0xd4u) != 0u) {
        uint8_t b58 = m_ld8(m, (uint32_t)x19 + 0x58u);
        if ((w20 & 1u) != 0u) {
            b58 |= 0x10u;
        }
        m_st8(m, (uint32_t)x19 + 0x58u, (uint8_t)(b58 & 0x7fu));
        c->x[30] = saved_lr;
        return;
    }

    if (m_ld64(m, (uint32_t)x19 + 0xe0u) != 0ull) {
        c->x[0]  = x19;
        c->x[1]  = x22;
        c->x[2]  = x21;
        c->x[3]  = (uint64_t)(w20 & 1u);
        c->x[30] = saved_lr;
        t30_tailcall_hle(c, hle_game_024c28b0, 0x024c28b0ull);
        return;
    }

    uint64_t ch = m_ld64(m, (uint32_t)x19 + 0x28u) - 8ull;
    c->x[0] = ch;
    t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)ch) + 0x10u), 0x024c2804ull);

    uint64_t gva60 = m_ld64(m, 0x0430e060u);
    if ((t30_ldarb(m, (uint32_t)gva60) & 1u) == 0u) {
        c->x[0] = gva60;
        t30_call(c, 0x0320e3e0ull, 0x024c284cull);
        if ((uint32_t)c->x[0] != 0u) {
            m_st64(m, m_ldp32(m, 0x0430e068u), 0ull);
            c->x[0] = m_ld64(m, 0x0430e060u);
            t30_call(c, 0x0320e3f0ull, 0x024c2868ull);
        }
    }

    if (m_ld8(m, (uint32_t)x19 + 0xd2u) == 0u && m_ld8(m, (uint32_t)x19 + 0xd4u) != 0u) {
        uint8_t b58 = m_ld8(m, (uint32_t)x19 + 0x58u);
        if ((w20 & 1u) != 0u) {
            b58 |= 0x10u;
        }
        m_st8(m, (uint32_t)x19 + 0x58u, (uint8_t)(b58 & 0x7fu));
        c->x[30] = saved_lr;
        return;
    }

    c->x[0]  = x19;
    c->x[1]  = x22;
    c->x[2]  = x21;
    c->x[3]  = (uint64_t)(w20 & 1u);
    c->x[30] = saved_lr;
    t30_tailcall_hle(c, hle_game_0292edc0, 0x0292edc0ull);
}

// ---- Deliverable 4: TextBox (0x02b58da0) COLD Callees

// 144. 0x02930000: nn::ui2d::Pane::FindUserData (39 insns, 145 callers)
void hle_game_02930000(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x0       = c->x[0];
    uint64_t x19      = c->x[1];

    uint64_t x10 = m_ld64(m, (uint32_t)x0 + 0xa8u);
    if (x10 == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    uint32_t w8  = m_ld32(m, (uint32_t)x0 + 0x60u);
    uint32_t w9  = (uint32_t)m_ld16(m, (uint32_t)x10 + 8u);
    uint64_t x20;
    if (w8 != 0u) {
        if (w9 == 1u) {
            c->x[0] = 0ull;
            return;
        }
        x20 = x10 + 0x18ull;
    } else {
        x20 = x10 + 0xcull;
    }
    uint32_t w21 = (w9 - (w8 != 0u ? 1u : 0u)) & 0xffffu;
    if (w21 == 0u) {
        c->x[0] = 0ull;
        return;
    }

    for (uint32_t i = 0u; i < w21; i++, x20 += 0xcull) {
        uint32_t off = m_ld32(m, (uint32_t)x20);
        uint64_t s1  = (off == 0u) ? 0ull : (x20 + (uint64_t)off);
#ifndef GAME_HOT_HLE_STANDALONE
        if (x19 != 0ull && s1 != 0ull) {
            if (strcmp((const char *)(m + (uint32_t)x19), (const char *)(m + (uint32_t)s1)) == 0) {
                c->x[0]  = x20;
                c->x[30] = saved_lr;
                return;
            }
            continue;
        }
#endif
        c->x[0] = x19;
        c->x[1] = s1;
        t30_call(c, 0x0320f030ull, 0x02930070ull);
        if ((uint32_t)c->x[0] == 0u) {
            c->x[0]  = x20;
            c->x[30] = saved_lr;
            return;
        }
    }

    c->x[0]  = 0ull;
    c->x[30] = saved_lr;
}

// 145. 0x029907a0: sead::BufferedSafeStringW::assureTerminationImpl (5 insns, 2584 callers)
void hle_game_029907a0(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t x0  = (uint32_t)c->x[0];
    uint64_t buf = m_ld64(m, x0 + 8u);
    int64_t  len = (int64_t)(int32_t)m_ld32(m, x0 + 0x10u);
    m_st16(m, (uint32_t)(buf + ((uint64_t)len << 1) - 2ull), 0u);
}

// 146. 0x02b56ee0: eui::TextSpan::init (3 insns, pure leaf)
void hle_game_02b56ee0(Cpu *c) {
    uint8_t *m  = c->mem;
    uint32_t x0 = (uint32_t)c->x[0];
    m_st64(m, x0, c->x[2]);
    m_st32(m, x0 + 8u, (uint32_t)c->x[1]);
}

// 147. 0x0290ac80: nn::font::TextWriterBase<u16>::TextWriterBase (18 insns)
void hle_game_0290ac80(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

#ifndef GAME_HOT_HLE_STANDALONE
    // Inline 0x029021d0: nn::font::CharWriter::CharWriter (12i pure leaf)
    m_st64(m, (uint32_t)x19 + 0x00u, 0xffffffffffffffffull);
    m_st32(m, (uint32_t)x19 + 0x08u, 0u);
    m_st64(m, (uint32_t)x19 + 0x0cu, 0x3f8000003f800000ull);
    m_st64(m, (uint32_t)x19 + 0x14u, 0ull);
    m_st32(m, (uint32_t)x19 + 0x1cu, 0u);
    m_st64(m, (uint32_t)x19 + 0x20u, 0ull);
    m_st64(m, (uint32_t)x19 + 0x28u, 0ull);
    m_st64(m, (uint32_t)x19 + 0x30u, 0ull);
    m_st16(m, (uint32_t)x19 + 0x38u, 0xff00u);
#else
    c->x[0] = x19;
    t30_call(c, 0x029021d0ull, 0x0290ac94ull);
#endif

    m_st64(m, (uint32_t)x19 + 0x3cu, 0x000000007f7fffffull);
    m_st64(m, (uint32_t)x19 + 0x44u, 0ull);
    m_st64(m, (uint32_t)x19 + 0x4cu, 4ull);
    m_st64(m, (uint32_t)x19 + 0x58u, m_ld64(m, 0x042f4d68u));
    m_st32(m, (uint32_t)x19 + 0x60u, 0x01000000u);

    c->x[30] = saved_lr;
}

// 148. 0x0290acd0: nn::font::TextWriterBase<u16>::~TextWriterBase (1 insn -> 0x02902200 no-op)
void hle_game_0290acd0(Cpu *c) {
#ifdef GAME_HOT_HLE_STANDALONE
    t30_tailcall(c, 0x02902200ull);
#else
    (void)c;
#endif
}

// 149. 0x02b58870: eui::TextBox::CalcMaxLineCount (44 insns)
void hle_game_02b58870(Cpu *c) {
    const uint8_t *m  = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t x19      = c->x[0];

    uint64_t font;
#ifndef GAME_HOT_HLE_STANDALONE
    font = m_ld64(m, (uint32_t)x19 + 0xf0u);
#else
    c->x[0] = x19;
    t30_call(c, 0x0293cb70ull, 0x02b5888cull);
    font = c->x[0];
#endif

    if (font == 0ull) {
        c->x[0]  = 1ull;
        c->x[30] = saved_lr;
        return;
    }

    float s8 = m_ldf32(m, (uint32_t)x19 + 0x54u);
    c->x[0] = font;
    t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)font) + 0x58u), 0x02b588a4ull);
    float s9  = (float)(int32_t)(uint32_t)c->x[0];
    float s10 = m_ldf32(m, (uint32_t)x19 + 0xfcu);
    c->x[0] = font;
    t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)font) + 0x28u), 0x02b588bcull);
    float s0_fh = (float)(int32_t)(uint32_t)c->x[0];
    float s0    = (s10 / s0_fh) * s9;
    float s1    = s8 - s0;
    if (s1 < 0.0f) {
        c->x[0]  = 1ull;
        c->x[30] = saved_lr;
        return;
    }

    float   s2  = m_ldf32(m, (uint32_t)x19 + 0x100u);
    float   q   = s1 / (s0 + s2);
    int32_t w8  = t30_fcvtzs_i32_f32(q);
    float   qf  = (float)w8;
    uint32_t adj = ((q != qf) && !(q >= 0.0f)) ? 1u : 0u;
    c->x[0]  = (uint64_t)(uint32_t)(w8 - (int32_t)adj + 1);
    c->x[30] = saved_lr;
}

// Helper for 0x0290d4d0: binary search on Unicode line-break table at 0x03a37b16 (0x7c2 entries)
ACNH_ALWAYS_INLINE int t30_ww_is_class_27(const uint8_t *m, uint16_t ch) {
    int32_t lo = 0;
    int32_t hi = 0x7c2;
    while (hi > lo) {
        int32_t  diff = hi - lo;
        int32_t  mid  = lo + ((diff < 0 ? (diff + 1) : diff) >> 1);
        uint32_t eva  = 0x03a37b16u + (uint32_t)(mid << 2);
        uint32_t key  = (uint32_t)m_ld16(m, eva);
        if ((uint32_t)(diff + 1) <= 2u) {
            uint32_t end_ch = (uint32_t)m_ld8(m, eva + 2u) + key;
            if (end_ch < (uint32_t)ch) {
                return 0;
            }
            return m_ld8(m, eva + 3u) == 0x27u;
        }
        if (key > (uint32_t)ch) {
            hi = mid;
        } else {
            lo = mid;
        }
    }
    return 0;
}

// 150. 0x0290d4d0: nn::font::WordWrapping::CalculateWordWrapping (171 insns)
void hle_game_0290d4d0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_lr = c->x[30];
    uint64_t out_len  = c->x[0];
    uint64_t dst_u16  = c->x[1];
    uint32_t cap      = (uint32_t)c->x[2];
    uint64_t cur      = c->x[3];
    uint32_t src_len  = (uint32_t)c->x[4];
    uint64_t cb       = c->x[5];
    uint64_t cfg      = c->x[6];

    if (out_len != 0ull) {
        m_st32(m, (uint32_t)out_len, 0u);
    }
    if (cap == 0u || dst_u16 == 0ull || cur == 0ull) {
        c->x[0] = 0ull;
        return;
    }
    m_st16(m, (uint32_t)dst_u16, 0u);
    if (src_len == 0u || m_ld16(m, (uint32_t)cur) == 0u) {
        c->x[0] = 1ull;
        return;
    }

    int32_t  cfg_max_init = (int32_t)m_ld32(m, (uint32_t)cfg);
    uint64_t src_end      = cur + ((uint64_t)src_len << 1);
    uint32_t line_idx     = 0u;
    uint32_t dst_pos      = 0u;

    for (;;) {
        c->x[0] = cur;
        c->x[1] = src_end;
        c->x[2] = cb;
        c->x[3] = cfg;
        t30_call(c, 0x0290cee0ull, 0x0290d564ull);
        uint64_t brk = c->x[0];

        uint32_t w9     = (uint32_t)((brk - cur) >> 1);
        uint32_t rem    = (~dst_pos) + cap;
        uint32_t w19    = w9 + 1u;
        uint32_t copy_n = ((int32_t)rem < (int32_t)w19) ? rem : (w9 + 1u);

        uint16_t last_ch = m_ld16(m, (uint32_t)(cur + ((uint64_t)(int64_t)(int32_t)copy_n << 1) - 2ull));
        if (t30_ww_is_class_27(m, last_ch)) {
            copy_n -= 1u;
            w19 = w9;
        }

        uint64_t dst_ptr = dst_u16 + ((uint64_t)(int64_t)(int32_t)dst_pos << 1);
        uint64_t nbytes  = (uint64_t)(int64_t)(int32_t)copy_n << 1;
#ifndef GAME_HOT_HLE_STANDALONE
        if (nbytes != 0ull) {
            memcpy(m + (uint32_t)dst_ptr, m + (uint32_t)cur, (size_t)nbytes);
        }
#else
        c->x[0] = dst_ptr;
        c->x[1] = cur;
        c->x[2] = nbytes;
        t30_call(c, 0x0320e430ull, 0x0290d614ull);
#endif
        int64_t new_end = (int64_t)(int32_t)copy_n + (int64_t)(int32_t)dst_pos;
        m_st16(m, (uint32_t)(dst_u16 + ((uint64_t)new_end << 1)), 0u);

        if (w19 != copy_n) {
            if (out_len != 0ull) {
                m_st32(m, (uint32_t)out_len, (uint32_t)new_end);
            }
            c->x[0] = 0ull;
            break;
        }

        cur = brk + 2ull;
        if (cur == src_end) {
            if (out_len != 0ull) {
                m_st32(m, (uint32_t)out_len, (uint32_t)new_end);
            }
            c->x[0] = 1ull;
            break;
        }

        line_idx += 1u;
        if (cfg_max_init >= 1 && (int32_t)line_idx >= (int32_t)m_ld32(m, (uint32_t)cfg)) {
            if (out_len != 0ull) {
                m_st32(m, (uint32_t)out_len, (uint32_t)new_end);
            }
            c->x[0] = 0ull;
            break;
        }

        if (m_ld16(m, (uint32_t)brk) == 0xau) {
            dst_pos = (uint32_t)new_end;
        } else {
            int64_t next_pos = (int64_t)(int32_t)new_end + 1;
            if ((uint32_t)next_pos >= cap) {
                if (out_len != 0ull) {
                    m_st32(m, (uint32_t)out_len, (uint32_t)new_end);
                }
                c->x[0] = 0ull;
                break;
            }
            m_st16(m, (uint32_t)(dst_u16 + ((uint64_t)new_end << 1)), 0xau);
            m_st16(m, (uint32_t)(dst_u16 + ((uint64_t)next_pos << 1)), 0u);
            dst_pos = (uint32_t)next_pos;
        }

        if (m_ld8(m, (uint32_t)cfg + 4u) != 0u) {
            int hit_end = 0;
            while (t30_ww_is_class_27(m, m_ld16(m, (uint32_t)cur))) {
                cur += 2ull;
                if (cur == src_end) {
                    uint32_t trimmed = dst_pos - 1u;
                    m_st16(m, (uint32_t)(dst_u16 + ((uint64_t)(int64_t)(int32_t)trimmed << 1)), 0u);
                    if (out_len != 0ull) {
                        m_st32(m, (uint32_t)out_len, trimmed);
                    }
                    c->x[0] = 1ull;
                    hit_end = 1;
                    break;
                }
            }
            if (hit_end) {
                break;
            }
        }
    }

    c->x[30] = saved_lr;
}

// 151. 0x02b5fdf0: eui::TextBox::FormatWrappedText (93 insns)
void hle_game_02b5fdf0(Cpu *c) {
    uint8_t *m        = c->mem;
    uint64_t saved_sp = c->sp;
    uint64_t saved_lr = c->x[30];
    uint64_t x21      = c->x[0];
    uint64_t x20      = c->x[1];
    uint32_t w19      = (uint32_t)c->x[2];
    uint64_t x22      = c->x[3];
    uint64_t x24      = c->x[4];
    uint32_t w25      = (uint32_t)c->x[5];
    uint32_t w23      = (uint32_t)c->x[6];

    uint64_t sp = saved_sp - 0x150ull;
    c->sp       = sp;

    c->x[0] = sp + 0x80ull;
    t30_call_hle(c, hle_game_0290ac80, 0x0290ac80ull, 0x02b5fe34ull);

    {
        uint64_t vfn = m_ld64(m, m_ldp32(m, (uint32_t)x24) + 0x128u);
        c->x[0] = x24;
        c->x[1] = sp + 0x80ull;
        t30_call(c, vfn, 0x02b5fe48ull);
    }

    m_st32(m, (uint32_t)sp + 0xbcu, m_ld32(m, (uint32_t)x24 + 0x50u));
    uint64_t x27 = m_ld64(m, 0x0431b2a8u) + 0x10ull;
    m_st64(m, (uint32_t)sp + 8u, x27);
    memcpy(m + (uint32_t)sp + 0x10u, m + (uint32_t)sp + 0x80u, 0x68u);
    m_st64(m, (uint32_t)sp + 0x78u, 0ull);

    uint64_t x26   = sp + 0x10ull;
    uint64_t obj0  = m_ld64(m, (uint32_t)sp + 0xd8u);
    c->x[0] = obj0;
    c->x[1] = x26;
    c->x[2] = 0ull;
    c->x[3] = 0ull;
    t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)obj0) + 0x60u), 0x02b5febcull);

    m_st32(m, (uint32_t)sp, 0u);
    m_st8(m, (uint32_t)sp + 6u, 0u);
    m_st16(m, (uint32_t)sp + 4u, 1u);
    if ((w25 & 1u) != 0u) {
        c->x[0] = x24;
        t30_call_hle(c, hle_game_02b58870, 0x02b58870ull, 0x02b5fed8ull);
        m_st32(m, (uint32_t)sp, (uint32_t)c->x[0]);
    }
    m_st8(m, (uint32_t)sp + 4u, (uint8_t)(w23 & 1u));
    m_st16(m, (uint32_t)sp + 5u, 0x0101u);

    c->x[0] = x21;
    c->x[1] = x20;
    c->x[2] = (uint64_t)w19;
    c->x[3] = m_ld64(m, (uint32_t)x22);
    c->x[4] = (uint64_t)m_ld32(m, (uint32_t)x22 + 8u);
    c->x[5] = sp + 8ull;
    c->x[6] = sp;
    t30_call_hle(c, hle_game_0290d4d0, 0x0290d4d0ull, 0x02b5ff0cull);
    uint32_t ret_w19 = (uint32_t)c->x[0];

    uint64_t p68 = m_ld64(m, (uint32_t)sp + 0x68u);
    m_st64(m, (uint32_t)sp + 8u, x27);
    c->x[0] = p68;
    c->x[1] = x26;
    c->x[2] = 0ull;
    c->x[3] = 0ull;
    t30_call(c, m_ld64(m, m_ldp32(m, (uint32_t)p68) + 0x68u), 0x02b5ff30ull);

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = x26;
    t30_call(c, 0x0290acd0ull, 0x02b5ff38ull);
    c->x[0] = sp + 0x80ull;
    t30_call(c, 0x0290acd0ull, 0x02b5ff40ull);
#endif

    c->x[0]  = (uint64_t)(ret_w19 & 1u);
    c->sp    = saved_sp;
    c->x[30] = saved_lr;
}

// ============================================================================
// Table & Registration
// ============================================================================
const GameHotHleEntry g_game_hot_hle_t30_ui_draw_table[] = {
    { 0x02a27e80u, hle_game_02a27e80, "game_02a27e80_agl_lyr_RenderDisplay_draw" },
    { 0x01fe5d70u, hle_game_01fe5d70, "game_01fe5d70_MainScene_calc_entry" },
    { 0x02c805d0u, hle_game_02c805d0, "game_02c805d0_ui_RenderStep_draw" },
    { 0x02dd44c0u, hle_game_02dd44c0, "game_02dd44c0_eui_Draw" },
    { 0x02dd4560u, hle_game_02dd4560, "game_02dd4560_eui_Draw_inner" },
    { 0x02da4db0u, hle_game_02da4db0, "game_02da4db0_eui_ScreenMgr_draw" },
    { 0x02b58190u, hle_game_02b58190, "game_02b58190_eui_TextBox_DrawSelf" },
    { 0x0293c550u, hle_game_0293c550, "game_0293c550_nn_ui2d_TextBox_DrawSelf" },
    { 0x0292d2b0u, hle_game_0292d2b0, "game_0292d2b0_nn_ui2d_Material_SetupGX" },
    { 0x0290f010u, hle_game_0290f010, "game_0290f010_nn_font_RectDrawer_Draw" },
    { 0x0290f130u, hle_game_0290f130, "game_0290f130_nn_font_RectDrawer_DrawImpl" },
    { 0x029369e0u, hle_game_029369e0, "game_029369e0_nn_ui2d_Picture_DrawSelf_inner" },
    { 0x0294bee0u, hle_game_0294bee0, "game_0294bee0_nn_ui2d_Window_DrawSelf" },
    { 0x0294baf0u, hle_game_0294baf0, "game_0294baf0_nn_ui2d_Window_DrawSelf_batched" },
    { 0x0294bd90u, hle_game_0294bd90, "game_0294bd90_nn_ui2d_Window_DrawSelf_frames" },
    { 0x02b57f30u, hle_game_02b57f30, "game_02b57f30_eui_TextBox_Calculate" },
    { 0x0293bc60u, hle_game_0293bc60, "game_0293bc60_nn_ui2d_TextBox_Calculate" },
    { 0x0292fb20u, hle_game_0292fb20, "game_0292fb20_nn_ui2d_Pane_Draw" },
    { 0x02d9f660u, hle_game_02d9f660, "game_02d9f660_eui_Calc_c1" },
    { 0x02dd3b00u, hle_game_02dd3b00, "game_02dd3b00_eui_Calc_c2" },
    { 0x02b78c00u, hle_game_02b78c00, "game_02b78c00_eui_Calc_c2_step" },
    { 0x02b73f80u, hle_game_02b73f80, "game_02b73f80_eui_Calc_c3" },
    { 0x02b73ff0u, hle_game_02b73ff0, "game_02b73ff0_eui_Calc_c8_noop" },
    { 0x02da4cd0u, hle_game_02da4cd0, "game_02da4cd0_eui_Calc_c4_tree" },
    { 0x02da6790u, hle_game_02da6790, "game_02da6790_eui_Calc_c4_append" },
    { 0x02da6600u, hle_game_02da6600, "game_02da6600_eui_Calc_c5_flush" },
    { 0x02da66e0u, hle_game_02da66e0, "game_02da66e0_eui_Calc_c5_refwalk" },
    { 0x02a27dd0u, hle_game_02a27dd0, "game_02a27dd0_agl_lyr_RenderDisplay_clear" },
    { 0x02a2b790u, hle_game_02a2b790, "game_02a2b790_agl_lyr_RenderDisplay_info_init" },
    { 0x0292f4c0u, hle_game_0292f4c0, "game_0292f4c0_nn_ui2d_Pane_extUserData" },
    { 0x0293b810u, hle_game_0293b810, "game_0293b810_nn_ui2d_TextBox_CalcTail" },
    { 0x0290b720u, hle_game_0290b720, "game_0290b720_nn_font_CalcStringRect_flags" },
    { 0x0290b690u, hle_game_0290b690, "game_0290b690_nn_font_CalcStringRect_def" },
    { 0x02da6870u, hle_game_02da6870, "game_02da6870_eui_Job_beginRun" },
    { 0x02da6970u, hle_game_02da6970, "game_02da6970_eui_Job_run" },
    { 0x02da6a10u, hle_game_02da6a10, "game_02da6a10_eui_Job_endRun" },
    { 0x02da6b50u, hle_game_02da6b50, "game_02da6b50_eui_Job_isReady" },
    { 0x02da7430u, hle_game_02da7430, "game_02da7430_eui_JobMgr_pushJob_thunk" },
    { 0x02da7440u, hle_game_02da7440, "game_02da7440_eui_JobMgr_pushJob" },
    { 0x02da75a0u, hle_game_02da75a0, "game_02da75a0_eui_JobMgr_wakeWorkers" },
    // Wave F2 (20 new PCs)
    { 0x029a3520u, hle_game_029a3520, "game_029a3520_sead_ReadWriteLock_readLock" },
    { 0x029a35d0u, hle_game_029a35d0, "game_029a35d0_sead_ReadWriteLock_readUnlock" },
    { 0x02da5680u, hle_game_02da5680, "game_02da5680_eui_Screen_buildJobDag" },
    { 0x02da5780u, hle_game_02da5780, "game_02da5780_eui_Screen_draw" },
    { 0x02cf1740u, hle_game_02cf1740, "game_02cf1740_eui_LayoutEx_draw" },
    { 0x0291c2e0u, hle_game_0291c2e0, "game_0291c2e0_nn_ui2d_Layout_Calculate" },
    { 0x0291c360u, hle_game_0291c360, "game_0291c360_nn_ui2d_Layout_Draw" },
    { 0x0291b2b0u, hle_game_0291b2b0, "game_0291b2b0_nn_ui2d_Layout_postCalc" },
    { 0x02930240u, hle_game_02930240, "game_02930240_nn_ui2d_Pane_IsHiddenForCalc" },
    { 0x0293b610u, hle_game_0293b610, "game_0293b610_nn_ui2d_TextBox_FillDispStringColors" },
    { 0x029028d0u, hle_game_029028d0, "game_029028d0_nn_font_DispStringBuffer_BuildConstBuf" },
    { 0x02902b10u, hle_game_02902b10, "game_02902b10_nn_font_DispStringBuffer_WriteConstBuf" },
    { 0x02902c90u, hle_game_02902c90, "game_02902c90_nn_font_DispStringBuffer_ReserveBin" },
    { 0x02902e20u, hle_game_02902e20, "game_02902e20_nn_font_DispStringBuffer_BuildVtxBuf" },
    { 0x029030b0u, hle_game_029030b0, "game_029030b0_nn_font_DispStringBuffer_EmitShadowGlyph" },
    { 0x02903340u, hle_game_02903340, "game_02903340_nn_font_DispStringBuffer_EmitMainGlyph" },
    { 0x02936b20u, hle_game_02936b20, "game_02936b20_nn_ui2d_Picture_DrawSelf" },
    { 0x0292b810u, hle_game_0292b810, "game_0292b810_nn_ui2d_Material_Bind" },
    { 0x0292cd70u, hle_game_0292cd70, "game_0292cd70_nn_ui2d_Material_SetupGX_full" },
    { 0x0292d010u, hle_game_0292d010, "game_0292d010_nn_ui2d_Material_SetupBlend" },
    // Wave F Eng 5 (Part 1: 0x02da50f0 chain + Part 3: eui::Draw COLD)
    { 0x02da50f0u, hle_game_02da50f0, "game_02da50f0_eui_Screen_calcAnim" },
    { 0x02cf1590u, hle_game_02cf1590, "game_02cf1590_eui_LayoutEx_calcAnim" },
    { 0x02b6b600u, hle_game_02b6b600, "game_02b6b600_eui_LayoutEx_Animate" },
    { 0x02cf1860u, hle_game_02cf1860, "game_02cf1860_eui_LayoutEx_getAnimStep" },
    { 0x02910ad0u, hle_game_02910ad0, "game_02910ad0_nn_ui2d_AnimTransform_Animate" },
    { 0x02b69d50u, hle_game_02b69d50, "game_02b69d50_eui_Animator_updateFrame" },
    { 0x0266ed00u, hle_game_0266ed00, "game_0266ed00_vt118_thunk" },
    { 0x02145260u, hle_game_02145260, "game_02145260_Screen_rtti_tail" },
    { 0x02308160u, hle_game_02308160, "game_02308160_Screen_soundUpdate" },
    { 0x02da51f0u, hle_game_02da51f0, "game_02da51f0_eui_Screen_calcParts" },
    { 0x02cb0850u, hle_game_02cb0850, "game_02cb0850_eui_Parts_calcRecursive" },
    { 0x0292d0f0u, hle_game_0292d0f0, "game_0292d0f0_nn_ui2d_Material_SetupBlendTail" },
    { 0x02916eb0u, hle_game_02916eb0, "game_02916eb0_nn_ui2d_DrawInfo_GetCapTex" },
    { 0x02916ec0u, hle_game_02916ec0, "game_02916ec0_nn_ui2d_DrawInfo_GetCapSmp" },
    { 0x02b61fe0u, hle_game_02b61fe0, "game_02b61fe0_eui_LayoutEx_drawEnd" },
    { 0x02b62820u, hle_game_02b62820, "game_02b62820_eui_LayoutEx_drawEndItem" },
    // Wave F Eng 5 (Part 2: 0x02da5170 + Picture::Calculate + Window::Calculate — 14 PCs)
    { 0x02da5170u, hle_game_02da5170, "game_02da5170_eui_Screen_calcLayout" },
    { 0x02cf1600u, hle_game_02cf1600, "game_02cf1600_eui_LayoutEx_calcLayout" },
    { 0x02935620u, hle_game_02935620, "game_02935620_nn_ui2d_Picture_Calculate" },
    { 0x0292ca00u, hle_game_0292ca00, "game_0292ca00_nn_ui2d_Material_ReserveCB" },
    { 0x02930430u, hle_game_02930430, "game_02930430_nn_ui2d_Pane_SetupCaptureCB" },
    { 0x02935c10u, hle_game_02935c10, "game_02935c10_nn_ui2d_Picture_UploadShapeBuf" },
    { 0x02935d90u, hle_game_02935d90, "game_02935d90_nn_ui2d_Picture_DropShadow" },
    { 0x029288f0u, hle_game_029288f0, "game_029288f0_nn_ui2d_Material_SetupBlendCache" },
    { 0x0294b020u, hle_game_0294b020, "game_0294b020_nn_ui2d_Window_Calculate" },
    { 0x0294b310u, hle_game_0294b310, "game_0294b310_nn_ui2d_Window_CalcAround" },
    { 0x0294b6e0u, hle_game_0294b6e0, "game_0294b6e0_nn_ui2d_Window_CalcHoriz" },
    { 0x0294ba20u, hle_game_0294ba20, "game_0294ba20_nn_ui2d_Window_CalcHorizNoCont" },
    { 0x02930350u, hle_game_02930350, "game_02930350_nn_ui2d_Pane_CalcCaptureOrtho" },
    { 0x029235f0u, hle_game_029235f0, "game_029235f0_nn_ui2d_Alignment_Calculate" },
    // Wave F Eng 5 (Part 2b: Dialogue TextBox Builders — 6 PCs)
    { 0x02b58000u, hle_game_02b58000, "game_02b58000_eui_TextBox_updateTag" },
    { 0x029096c0u, hle_game_029096c0, "game_029096c0_nn_font_CalcStringRectImpl_char" },
    { 0x0290a7d0u, hle_game_0290a7d0, "game_0290a7d0_nn_font_AdjustCursor_char" },
    { 0x0290c0f0u, hle_game_0290c0f0, "game_0290c0f0_nn_font_AdjustCursor_u16" },
    { 0x02909e90u, hle_game_02909e90, "game_02909e90_nn_font_PrintImpl_char" },
    { 0x0290b7b0u, hle_game_0290b7b0, "game_0290b7b0_nn_font_PrintImpl_u16" },
    // Wave G Eng 3 — Group 1: AnimTransformBasic::AnimatePaneImpl + 6 callees + AnimateExtUserDataImpl
    { 0x0292df90u, hle_game_0292df90, "game_0292df90_nn_ui2d_Pane_FindExtData_const" },
    { 0x0292e210u, hle_game_0292e210, "game_0292e210_nn_ui2d_Pane_FindExtData_mut" },
    { 0x0293d030u, hle_game_0293d030, "game_0293d030_nn_ui2d_TextBox_SetPerCharParam" },
    { 0x0293d070u, hle_game_0293d070, "game_0293d070_nn_ui2d_TextBox_GetPerCharParam" },
    { 0x0293e610u, hle_game_0293e610, "game_0293e610_nn_ui2d_HermiteCurveEval" },
    { 0x0293e7a0u, hle_game_0293e7a0, "game_0293e7a0_nn_ui2d_EasingCurveEval" },
    { 0x02910cb0u, hle_game_02910cb0, "game_02910cb0_nn_ui2d_AnimTransform_AnimatePane" },
    { 0x02911eb0u, hle_game_02911eb0, "game_02911eb0_nn_ui2d_AnimTransform_AnimateExtUserData" },
    // Wave G Eng 3 — Group 3: DrawInfo::SetupShapeConstBuf
    { 0x029165e0u, hle_game_029165e0, "game_029165e0_nn_ui2d_DrawInfo_SetupShapeCB_zero" },
    { 0x029165f0u, hle_game_029165f0, "game_029165f0_nn_ui2d_DrawInfo_SetupShapeCB" },
    // Wave G Eng 3 — Group 4: eui::DelegateJob -> ScreenBase::calcJob -> Parts/StateMachine chain
    { 0x02da6c70u, hle_game_02da6c70, "game_02da6c70_eui_DelegateJob_run" },
    { 0x02da4000u, hle_game_02da4000, "game_02da4000_eui_ScreenBase_calcJob" },
    { 0x02da5620u, hle_game_02da5620, "game_02da5620_eui_Screen_calcPartsState" },
    { 0x02da5710u, hle_game_02da5710, "game_02da5710_eui_Screen_calcPartsPost" },
    { 0x02cb0660u, hle_game_02cb0660, "game_02cb0660_eui_Parts_calcStateRecursive" },
    { 0x02cb0710u, hle_game_02cb0710, "game_02cb0710_eui_Parts_calcPostRecursive" },
    { 0x02cd51a0u, hle_game_02cd51a0, "game_02cd51a0_eui_StateMachine_calc" },
    { 0x02cd51e0u, hle_game_02cd51e0, "game_02cd51e0_eui_StateMachine_calcLoop" },
    { 0x02cd5680u, hle_game_02cd5680, "game_02cd5680_eui_StateMachine_changeState" },
    // Wave G Eng 3 — Group 5: Remaining Live-X-Ray EUI Hotspots
    { 0x0292acb0u, hle_game_0292acb0, "game_0292acb0_nn_ui2d_Material_SetupProjTexGen" },
    { 0x02935010u, hle_game_02935010, "game_02935010_nn_ui2d_Parts_HasLayout" },
    { 0x02b58da0u, hle_game_02b58da0, "game_02b58da0_eui_TextBox_BuildTextImpl" },
    { 0x02b581b0u, hle_game_02b581b0, "game_02b581b0_eui_TextBox_BuildText" },
    { 0x02902330u, hle_game_02902330, "game_02902330_nn_font_CharWriter_PrintGlyph" },
    { 0x029023e0u, hle_game_029023e0, "game_029023e0_nn_font_CharWriter_PrintGlyphImpl" },
    // Wave H Eng 3 — LayoutEx/ScreenBase callees + Pane subclass vfn_98 + TextBox COLD callees (30 PCs)
    { 0x02dd44a0u, hle_game_02dd44a0, "game_02dd44a0_eui_System_getAltDrawContext" },
    { 0x02b74000u, hle_game_02b74000, "game_02b74000_eui_DrawInfo_bindContextBuffers" },
    { 0x02efde80u, hle_game_02efde80, "game_02efde80_gsys_LayerMgr_getLayerChecked" },
    { 0x02931f70u, hle_game_02931f70, "game_02931f70_nn_ui2d_PaneCaptureEffect_Calc" },
    { 0x029a34f0u, hle_game_029a34f0, "game_029a34f0_sead_ReadWriteLock_dtor" },
    { 0x02967c90u, hle_game_02967c90, "game_02967c90_sead_ListImpl_popBack" },
    { 0x029679b0u, hle_game_029679b0, "game_029679b0_sead_operator_delete" },
    { 0x02967a20u, hle_game_02967a20, "game_02967a20_sead_operator_delete_arr" },
    { 0x02da6c80u, hle_game_02da6c80, "game_02da6c80_eui_Job_dtor" },
    { 0x02cac6a0u, hle_game_02cac6a0, "game_02cac6a0_eui_PartsBuffer_finalize" },
    { 0x0294b010u, hle_game_0294b010, "game_0294b010_nn_ui2d_Window_vt78_thunk" },
    { 0x0292a1a0u, hle_game_0292a1a0, "game_0292a1a0_nn_ui2d_Material_GetVtxCB" },
    { 0x0292ac90u, hle_game_0292ac90, "game_0292ac90_nn_ui2d_Material_GetPixCB" },
    { 0x02cd6480u, hle_game_02cd6480, "game_02cd6480_eui_TextBoxEx_Calculate" },
    { 0x02b61410u, hle_game_02b61410, "game_02b61410_eui_CapturePane_Calculate" },
    { 0x02b62470u, hle_game_02b62470, "game_02b62470_eui_CapturePaneBase_Calculate" },
    { 0x02b67fd0u, hle_game_02b67fd0, "game_02b67fd0_eui_BlurPicture_Calculate" },
    { 0x02b79630u, hle_game_02b79630, "game_02b79630_eui_ScrollListPane_Calculate" },
    { 0x02920500u, hle_game_02920500, "game_02920500_nn_ui2d_CapturePane_Calculate" },
    { 0x0249bd80u, hle_game_0249bd80, "game_0249bd80_App_CustomPane_Calculate" },
    { 0x024c28b0u, hle_game_024c28b0, "game_024c28b0_App_BalloonTextPane_CalcImpl" },
    { 0x024c2740u, hle_game_024c2740, "game_024c2740_App_BalloonTextPane_Calculate" },
    { 0x02930000u, hle_game_02930000, "game_02930000_nn_ui2d_Pane_FindUserData" },
    { 0x029907a0u, hle_game_029907a0, "game_029907a0_sead_BufferedSafeStringW_term" },
    { 0x02b56ee0u, hle_game_02b56ee0, "game_02b56ee0_eui_TextSpan_init" },
    { 0x0290ac80u, hle_game_0290ac80, "game_0290ac80_nn_font_TextWriterBase_ctor" },
    { 0x0290acd0u, hle_game_0290acd0, "game_0290acd0_nn_font_TextWriterBase_dtor" },
    { 0x02b58870u, hle_game_02b58870, "game_02b58870_eui_TextBox_CalcMaxLineCount" },
    { 0x0290d4d0u, hle_game_0290d4d0, "game_0290d4d0_nn_font_WordWrapping_Calc" },
    { 0x02b5fdf0u, hle_game_02b5fdf0, "game_02b5fdf0_eui_TextBox_FormatWrappedText" },
};

const uint32_t g_game_hot_hle_t30_ui_draw_count =
    (uint32_t)(sizeof(g_game_hot_hle_t30_ui_draw_table) /
               sizeof(g_game_hot_hle_t30_ui_draw_table[0]));

const GameHotHleEntry *game_hot_hle_t30_ui_draw_entries(uint32_t *out_count) {
    if (out_count != NULL) {
        *out_count = g_game_hot_hle_t30_ui_draw_count;
    }
    return g_game_hot_hle_t30_ui_draw_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t30_ui_draw_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t30_ui_draw_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t30_ui_draw_table[i].guest_pc,
                     g_game_hot_hle_t30_ui_draw_table[i].fn,
                     g_game_hot_hle_t30_ui_draw_table[i].name);
    }
}
#endif
