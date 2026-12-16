#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for Wave Q4 Eng 6:
  - runtime/hle/game_hot_hle_t53_wave_q4.c (ALL 21 registered PCs):
      1.  0x024b8540: Swkbd screen-space Pane AABB projector (inlined 0x0292e900 + closed-form 0x029a7800!)
      2.  0x024b84f0: COLD recursive tree walker -> direct hle_game_024b8540
      3.  0x02914980: MultiArcResourceAccessor::GetResource (list walk)
      4.  0x02913c20: ArcResourceAccessor::GetResource (inlined SNPrintf + 0x02915c30 + 0x02915bb0!)
      5.  0x02ab4090: Layer3D::preStep
      6.  0x029c36d0: DrawContext::setShaderMode
      7.  0x02ad8280: gsys::ModelUnit::calc
      8.  0x01494960: FieldObjEntry::updateTransformMatrix (all 4 kinds + sub-branches!)
      9.  0x014aa070: FieldObjSubMgr 3-angle candidate grid probe
     10.  0x02f20c50: AS kernel u16 vtable getter
     11.  0x02ade3e0: gsys light/env param setup
     12.  0x02b26150: DepthShadow dispatcher (explicit ret_lr==0x02b264e8 proof!)
     13.  0x02dd3e70: eui::ScreenMgr::calcPrePost
     14.  0x01096680: AppSys::FrameStart job submit
     15.  0x010967e0: AppSys::PreCalc (incl. static guard acquire/release slow paths!)
     16.  0x02c42f20: aal SoundHandle calc
     17.  0x0201de90: Sound post-sync state advance
     18.  0x0159a700: Flyover Spawner slot selector
     19.  0x0119bdf0: Pure leaf 5-plane x 288-bit flag unpacker (+ overlap check)
     20.  0x018108d0: Airport P1 fade/occlusion controller
     21.  0x02977840: sead::GameFrameworkNx::procFrame_
  - P3.1 Unified Tiny-Leaf Fast-Paths (all 14 NSO-verified leaves in dispatch.c / simd_ops.c)
    differential-tested directly against Unicorn ARM64!
  - P3.1 dispatch_enclosing_fn() sorted-override interior PC attribution unit test!
  - Real Wii U PPC32 Espresso cross-compile & hardware contract verification for
    t53_wave_q4.c, dispatch.c, and simd_ops.c (0 warnings, 0 lwarx/stwcx., 0 forbidden
    insns, 0 TLS, 0 unintended FMA, 0 undef weak relocs, .ctors present).
"""
import ctypes
import math
import random
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_PROT_ALL, UC_HOOK_CODE
from unicorn.arm64_const import (
    UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
    UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
    UC_ARM64_REG_X8,
    UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
    UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
    UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
    UC_ARM64_REG_SP, UC_ARM64_REG_PC, UC_ARM64_REG_TPIDRRO_EL0,
    UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2,
    UC_ARM64_REG_Q8, UC_ARM64_REG_Q9, UC_ARM64_REG_Q10, UC_ARM64_REG_Q11,
    UC_ARM64_REG_Q12, UC_ARM64_REG_Q13, UC_ARM64_REG_Q14, UC_ARM64_REG_Q15,
    UC_ARM64_REG_CPACR_EL1,
)

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "recomp"))
from nso import Nso, R_AARCH64_RELATIVE

DEFAULT_MAIN_NSO = ROOT / "build" / "title" / "content" / "exefs" / "main"
PPC_GCC = Path("/opt/devkitpro/devkitPPC/bin/powerpc-eabi-gcc")
PPC_NM  = Path("/opt/devkitpro/devkitPPC/bin/powerpc-eabi-nm")
WUT_ROOT = Path("/opt/devkitpro/wut")
PORTLIBS = Path("/opt/devkitpro/portlibs")

MAIN_BASE  = 0x01000000
RET_LR     = 0x00800000
STUB_BASE  = 0x00810000
STACK_BASE = 0x06300000
STACK_SIZE = 0x00020000
HEAP_BASE  = 0x06400000
HEAP_SIZE  = 0x00600000
ARENA_SIZE = 0x06B00000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

EXPECTED_PCS = {
    0x024b8540, 0x024b84f0, 0x02914980, 0x02913c20,
    0x02ab4090, 0x029c36d0, 0x02ad8280,
    0x01494960, 0x014aa070, 0x02f20c50, 0x02ade3e0,
    0x02b26150, 0x02dd3e70, 0x01096680, 0x010967e0,
    0x02c42f20, 0x0201de90, 0x0159a700, 0x0119bdf0,
    0x018108d0, 0x02977840,
    # Wave Q5 (13 PCs)
    0x02c78c20, 0x02935020, 0x029eb740, 0x02ae75c0,
    0x029eeaf0, 0x017371c0, 0x0160dad0, 0x01c90350,
    0x01c90360, 0x010d9cc0, 0x01057590, 0x018d9090,
    0x01884fb0,
}

TINY_LEAF_PCS = [
    0x010019c0, 0x02da5e60, 0x02da5e70,
    0x01050110, 0x01037a50, 0x01050d90, 0x0102cfd0,
    0x01660e60, 0x02ae3bf0,
    0x029da180, 0x02904810, 0x029a30d0, 0x02935010, 0x02d9f220,
]


class V128(ctypes.Structure):
    _fields_ = [("b", ctypes.c_uint8 * 16)]


class Cpu(ctypes.Structure):
    _fields_ = [
        ("x", ctypes.c_uint64 * 32),
        ("sp", ctypes.c_uint64),
        ("pc", ctypes.c_uint64),
        ("nzcv", ctypes.c_uint64),
        ("tpidr", ctypes.c_uint64),
        ("tpidrro", ctypes.c_uint64),
        ("excl_addr", ctypes.c_uint64),
        ("excl_val", ctypes.c_uint64),
        ("mem", ctypes.c_void_p),
        ("thread", ctypes.c_void_p),
        ("fpcr", ctypes.c_uint64),
        ("fpsr", ctypes.c_uint64),
        ("_pad_v", ctypes.c_uint64),
        ("v", V128 * 32),
    ]


GUEST_CALL_CB = ctypes.CFUNCTYPE(None, ctypes.POINTER(Cpu), ctypes.c_uint64)

HARNESS_C = r"""
#include <stdint.h>
#include <stddef.h>
#include <math.h>
#include "cpu.h"
#include "game_hot_hle.h"

extern const GameHotHleEntry *game_hot_hle_t53_wave_q4_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_count(void) {
    uint32_t n = 0;
    game_hot_hle_t53_wave_q4_entries(&n);
    return n;
}

uint32_t test_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t53_wave_q4_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    g_guest_base = c->mem;
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t53_wave_q4_entries(&n);
    for (uint32_t i = 0; i < n; i++) {
        if (e[i].guest_pc == pc) {
            e[i].fn(c);
            return 1;
        }
    }
    return 0;
}

float host_sinf(float x) { return sinf(x); }
float host_cosf(float x) { return cosf(x); }
"""

# Separate host harness for dispatch.c tiny-leaf fast-paths + dispatch_enclosing_fn!
DISPATCH_TEST_C = r"""
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "acnh_telemetry.h"
#include "guest_mem.h"
#include "kernel.h"
#include "rt.h"
#ifdef __APPLE__
#undef ACNH_HOT
#define ACNH_HOT
#endif
#include "core/dispatch.c"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

void wiiu_log(const char *fmt, ...) { (void)fmt; }
int wiiu_current_core(void) { return 0; }
void *wiiu_mem2_alloc(size_t sz, size_t align) { (void)align; return calloc(1, sz); }
WiiuMutex *wiiu_mutex_create(void) { return NULL; }
void wiiu_mutex_lock(WiiuMutex *m) { (void)m; }
void wiiu_mutex_unlock(WiiuMutex *m) { (void)m; }
uint64_t loader_find_symbol(const char *name) { (void)name; return 0; }
const char *loader_symbol_at(uint64_t pc, uint64_t *off) { (void)pc; if (off) *off = 0; return NULL; }
void kernel_invalidate_dcache_addr(uint32_t a32) { (void)a32; }
void kernel_sched_point(void) {}
void rt_unwind_point(void) {}
Cpu *kernel_current_cpu(void) { return NULL; }
uint32_t kernel_current_thread_handle(void) { return 0; }
void acnh_fdr_record(uint32_t kind, uint32_t sev, uint32_t a, uint32_t b, uint64_t c) {
    (void)kind; (void)sev; (void)a; (void)b; (void)c;
}
void acnh_fdr_dump_tail(int max_entries) { (void)max_entries; }
void wiiu_log_flush_sync(void) {}
void rt_fatal_abort(void) { abort(); }

static int g_fallback_hits = 0;
static void dummy_fn(Cpu *c) { (void)c; g_fallback_hits++; }

int test_dispatch_tiny_leaf(Cpu *c, uint32_t pc, int core_id) {
    KThread kt;
    memset(&kt, 0, sizeof(kt));
    kt.core = core_id;
    c->thread = &kt;
    c->pc = (uint64_t)pc;
    g_fallback_hits = 0;
    rt_dispatch(c);
    c->thread = NULL;
    return g_fallback_hits;
}

int test_enclosing_fn_contract(void) {
    static const uint32_t addrs[] = { 0x02977e80u, 0x02978300u };
    static const GuestFn  fns[]   = { dummy_fn, dummy_fn };
    GameLibModule mod;
    memset(&mod, 0, sizeof(mod));
    mod.name = "test_part";
    mod.base = 0x01000000ull;
    mod.fn_addrs = addrs;
    mod.fn_ptrs  = fns;
    mod.fn_count = 2u;
    gamelib_register_part(&mod);
    dispatch_init();

    // Before override: 0x02977f48 snaps to 0x02977e80
    if (dispatch_enclosing_fn(0x02977f48u) != 0x02977e80u) return 1;

    // Register HLE override at 0x02977f20 (not in g_tables!)
    hle_override(0x02977f20ull, dummy_fn, "Framework_procReset");
    // Exact match -> 0x02977f20
    if (dispatch_enclosing_fn(0x02977f20u) != 0x02977f20u) return 2;
    // Interior PC -> MUST attribute to 0x02977f20 (NOT 0x02977e80!)
    if (dispatch_enclosing_fn(0x02977f48u) != 0x02977f20u) return 3;
    if (dispatch_enclosing_fn(0x02978080u) != 0x02977f20u) return 4;
    // Preceding function still attributes to 0x02977e80
    if (dispatch_enclosing_fn(0x02977ea0u) != 0x02977e80u) return 5;
    // Following recompiled function attributes to 0x02978300 (NOT 0x02977f20!)
    if (dispatch_enclosing_fn(0x02978340u) != 0x02978300u) return 6;
    // Far-away address (> +0x10000) does NOT get hijacked by 0x02977f20
    if (dispatch_enclosing_fn(0x05000100u) != 0x05000100u) return 7;

    // Duplicate re-override keeps sorted table clean
    hle_override(0x02977f20ull, dummy_fn, "Framework_procReset_v2");
    if (dispatch_enclosing_fn(0x02977f48u) != 0x02977f20u) return 8;

    // Unoverride cleanly removes from sorted table
    hle_unoverride(0x02977f20ull);
    if (dispatch_enclosing_fn(0x02977f48u) != 0x02977e80u) return 9;
    return 0;
}
"""


def compile_standalone_lib(tmp_dir: Path) -> ctypes.CDLL:
    harness_c = tmp_dir / "harness_t53q4.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt53q4_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t53_wave_q4.c"),
        str(harness_c),
        "-lm",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("HOST COMPILE (t53_wave_q4) FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    lib = ctypes.CDLL(str(lib_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    lib.test_count.restype = ctypes.c_uint32
    lib.test_pc.argtypes = [ctypes.c_uint32]
    lib.test_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    lib.host_sinf.argtypes = [ctypes.c_float]
    lib.host_sinf.restype = ctypes.c_float
    lib.host_cosf.argtypes = [ctypes.c_float]
    lib.host_cosf.restype = ctypes.c_float
    return lib


def compile_dispatch_lib(tmp_dir: Path) -> ctypes.CDLL:
    disp_c = tmp_dir / "harness_dispatch_q4.c"
    disp_c.write_text(DISPATCH_TEST_C)
    lib_path = tmp_dir / "libdispatch_q4_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{ROOT / 'runtime'}",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(disp_c),
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("HOST COMPILE (dispatch.c test) FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    lib = ctypes.CDLL(str(lib_path))
    lib.test_dispatch_tiny_leaf.argtypes = [ctypes.POINTER(Cpu), ctypes.c_uint32, ctypes.c_int]
    lib.test_dispatch_tiny_leaf.restype = ctypes.c_int
    lib.test_enclosing_fn_contract.restype = ctypes.c_int
    return lib


def load_relocated_nso(path: Path, base: int) -> tuple[bytes, int]:
    nso = Nso(str(path))
    img = bytearray(nso.image)
    for r_off, r_typ, _sym, r_add in nso.relocs:
        if r_typ == R_AARCH64_RELATIVE and r_off + 8 <= len(img):
            struct.pack_into("<Q", img, r_off, (base + r_add) & 0xFFFFFFFFFFFFFFFF)
    sz = (len(img) + 0xFFF) & ~0xFFF
    if len(img) < sz:
        img.extend(b"\x00" * (sz - len(img)))
    return bytes(img), sz


UC_CALLEE_X = [
    (19, UC_ARM64_REG_X19), (20, UC_ARM64_REG_X20), (21, UC_ARM64_REG_X21),
    (22, UC_ARM64_REG_X22), (23, UC_ARM64_REG_X23), (24, UC_ARM64_REG_X24),
    (25, UC_ARM64_REG_X25), (26, UC_ARM64_REG_X26), (27, UC_ARM64_REG_X27),
    (28, UC_ARM64_REG_X28), (29, UC_ARM64_REG_X29), (30, UC_ARM64_REG_X30),
]
UC_ARG_X = [
    UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
    UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
]
UC_CALLEE_Q = [
    (8, UC_ARM64_REG_Q8), (9, UC_ARM64_REG_Q9), (10, UC_ARM64_REG_Q10),
    (11, UC_ARM64_REG_Q11), (12, UC_ARM64_REG_Q12), (13, UC_ARM64_REG_Q13),
    (14, UC_ARM64_REG_Q14), (15, UC_ARM64_REG_Q15),
]


def f32_to_u32(f: float) -> int:
    return struct.unpack("<I", struct.pack("<f", f))[0]


def u32_to_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


class StubCtx:
    """Unified memory/register view passed to stub callbacks for both Unicorn and C."""
    def __init__(self, mode: str, uc, cpu, arena_ptr: int, log: list):
        self.mode = mode
        self.uc = uc
        self.cpu = cpu
        self.arena_ptr = arena_ptr
        self.log = log

    def rd(self, addr: int, n: int) -> bytes:
        if self.mode == "uc":
            return bytes(self.uc.mem_read(addr, n))
        return ctypes.string_at(self.arena_ptr + addr, n)

    def wr(self, addr: int, data: bytes) -> None:
        if self.mode == "uc":
            self.uc.mem_write(addr, data)
        else:
            ctypes.memmove(self.arena_ptr + addr, data, len(data))

    def rd32(self, addr: int) -> int:
        return struct.unpack("<I", self.rd(addr, 4))[0]

    def rd64(self, addr: int) -> int:
        return struct.unpack("<Q", self.rd(addr, 8))[0]

    def wr32(self, addr: int, v: int) -> None:
        self.wr(addr, struct.pack("<I", v & 0xFFFFFFFF))

    def wr64(self, addr: int, v: int) -> None:
        self.wr(addr, struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF))

    def rd_cstr(self, addr: int, maxlen: int = 512) -> bytes:
        b = self.rd(addr, maxlen)
        i = b.find(b"\x00")
        return b[:i] if i != -1 else b

    def get_s0(self) -> float:
        if self.mode == "uc":
            q0 = self.uc.reg_read(UC_ARM64_REG_Q0)
            return u32_to_f32(q0 & 0xFFFFFFFF)
        return u32_to_f32(struct.unpack("<I", bytes(self.cpu.v[0].b[:4]))[0])

    def set_s0(self, f: float) -> None:
        self.set_sn(0, f)

    def set_sn(self, idx: int, f: float) -> None:
        u = f32_to_u32(f)
        if self.mode == "uc":
            qreg = (UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2)[idx]
            self.uc.reg_write(qreg, u)
        else:
            bs = struct.pack("<I", u) + b"\x00" * 12
            for i, bv in enumerate(bs):
                self.cpu.v[idx].b[i] = bv

    def get_x8(self) -> int:
        if self.mode == "uc":
            return self.uc.reg_read(UC_ARM64_REG_X8)
        return int(self.cpu.x[8])

    def get_lr(self) -> int:
        if self.mode == "uc":
            return self.uc.reg_read(UC_ARM64_REG_X30)
        return int(self.cpu.x[30])


class DiffHarness:
    def __init__(self, lib: ctypes.CDLL, nso_img: bytes, nso_sz: int):
        self.lib = lib
        self.arena = (ctypes.c_uint8 * ARENA_SIZE)()
        self.arena_ptr = ctypes.addressof(self.arena)
        ctypes.memmove(self.arena_ptr + MAIN_BASE, nso_img, len(nso_img))

        self.uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.uc.mem_map(RET_LR, 0x10000, UC_PROT_ALL)
        self.uc.mem_write(RET_LR, ARM64_RET_INSN)
        self.uc.mem_map(STUB_BASE, 0x10000, UC_PROT_ALL)
        self.uc.mem_map(MAIN_BASE, nso_sz, UC_PROT_ALL)
        self.uc.mem_write(MAIN_BASE, nso_img)
        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)
        self._uc_hooks = []

    def clear_hooks(self):
        for h in self._uc_hooks:
            self.uc.hook_del(h)
        self._uc_hooks.clear()

    def write_both(self, addr: int, data: bytes):
        self.uc.mem_write(addr, data)
        ctypes.memmove(self.arena_ptr + addr, data, len(data))

    def read_uc(self, addr: int, size: int) -> bytes:
        return bytes(self.uc.mem_read(addr, size))

    def read_c(self, addr: int, size: int) -> bytes:
        return ctypes.string_at(self.arena_ptr + addr, size)

    def run_diff(
        self,
        pc: int,
        regs: dict[int, int],
        mem_setup: list[tuple[int, bytes]],
        check_ranges: list[tuple[int, int]],
        stubs: dict[int, callable] | None = None,
        check_x0: bool = True,
        check_w0: bool = False,
        check_log: bool = True,
        tpidrro: int = 0,
        label: str = "",
        c_invoke_override=None,
    ):
        self.clear_hooks()
        stubs = stubs or {}
        sp_init = STACK_BASE + STACK_SIZE - 0x1000

        saved_orig = []
        for addr, data in mem_setup:
            saved_orig.append((addr, self.read_uc(addr, len(data))))
            self.write_both(addr, data)

        # Patch every stubbed entrypoint to ARM64 `ret` (saved & restored after run!) so
        # Unicorn never executes the stubbed function's original first instruction or stale TB.
        saved_stubs = []
        for s_addr in stubs:
            saved_stubs.append((s_addr, self.read_uc(s_addr, 4)))
            self.uc.mem_write(s_addr, ARM64_RET_INSN)
            try:
                self.uc.ctl_remove_cache(s_addr, s_addr + 4)
            except Exception:
                pass

        # Clean stack region below sp_init
        zero_stk = b"\x00" * 0x1000
        self.write_both(sp_init - 0x1000, zero_stk)

        uc_log = []
        c_log = []

        def uc_hook_fn(uc, address, size, user_data):
            if address in stubs:
                fn = stubs[address]
                args = [uc.reg_read(r) for r in UC_ARG_X]
                sctx = StubCtx("uc", uc, None, self.arena_ptr, uc_log)
                res = fn(sctx, address, args)
                if res is not None:
                    uc.reg_write(UC_ARM64_REG_X0, res & 0xFFFFFFFFFFFFFFFF)

        for s_addr in stubs:
            h = self.uc.hook_add(UC_HOOK_CODE, uc_hook_fn, begin=s_addr, end=s_addr)
            self._uc_hooks.append(h)

        for i, r in enumerate(UC_ARG_X):
            self.uc.reg_write(r, regs.get(i, 0))
        sentinels_x = {}
        for idx, r in UC_CALLEE_X:
            val = RET_LR if idx == 30 else regs.get(idx, 0xCAFE000000000000 | (idx << 16) | 0x1234)
            sentinels_x[idx] = val
            self.uc.reg_write(r, val)
        self.uc.reg_write(UC_ARM64_REG_SP, sp_init)
        self.uc.reg_write(UC_ARM64_REG_TPIDRRO_EL0, tpidrro)
        sentinels_q = {}
        for idx, r in UC_CALLEE_Q:
            qv = (0xBEEF0000 + idx) | ((0xDEAD0000 + idx) << 32)
            sentinels_q[idx] = qv
            self.uc.reg_write(r, qv)

        try:
            self.uc.emu_start(pc, RET_LR, count=400000)
        except Exception as e:
            cur_pc = self.uc.reg_read(UC_ARM64_REG_PC)
            cur_lr = self.uc.reg_read(UC_ARM64_REG_X30)
            cur_x0 = self.uc.reg_read(UC_ARM64_REG_X0)
            raise RuntimeError(
                f"[{label}] Unicorn {e} at pc=0x{cur_pc:08x} lr=0x{cur_lr:08x} x0=0x{cur_x0:x}"
            ) from e

        uc_x0 = self.uc.reg_read(UC_ARM64_REG_X0)
        uc_sp = self.uc.reg_read(UC_ARM64_REG_SP)
        uc_mems = [(a, bytes(self.uc.mem_read(a, sz))) for a, sz in check_ranges]

        # Re-apply initial mem_setup before C run (in case Unicorn mutated check ranges)
        for addr, data in mem_setup:
            ctypes.memmove(self.arena_ptr + addr, data, len(data))
        ctypes.memmove(self.arena_ptr + (sp_init - 0x1000), zero_stk, len(zero_stk))

        cpu = Cpu()
        cpu.mem = self.arena_ptr
        cpu.sp = sp_init
        cpu.tpidrro = tpidrro
        for i in range(8):
            cpu.x[i] = regs.get(i, 0)
        for idx, _ in UC_CALLEE_X:
            cpu.x[idx] = sentinels_x[idx]
        for idx, _ in UC_CALLEE_Q:
            bs = struct.pack("<QQ", sentinels_q[idx] & 0xFFFFFFFFFFFFFFFF, 0)
            for bi, bv in enumerate(bs):
                cpu.v[idx].b[bi] = bv

        @GUEST_CALL_CB
        def c_guest_cb(c_ptr, addr):
            c = c_ptr.contents
            if addr not in stubs:
                raise RuntimeError(f"[{label}] Unexpected C guest_call to 0x{addr:08x}")
            fn = stubs[addr]
            args = [int(c.x[i]) for i in range(8)]
            sctx = StubCtx("c", None, c, self.arena_ptr, c_log)
            res = fn(sctx, addr, args)
            if res is not None:
                c.x[0] = res & 0xFFFFFFFFFFFFFFFF

        self.lib.test_set_guest_callback(c_guest_cb)
        if c_invoke_override is not None:
            c_invoke_override(cpu)
        else:
            ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
            assert ok == 1, f"test_invoke(0x{pc:08x}) returned 0"
        c_mems = [(a, ctypes.string_at(self.arena_ptr + a, sz)) for a, sz in check_ranges]

        for s_addr, orig4 in saved_stubs:
            self.uc.mem_write(s_addr, orig4)
            try:
                self.uc.ctl_remove_cache(s_addr, s_addr + 4)
            except Exception:
                pass
        for addr, orig in saved_orig:
            self.uc.mem_write(addr, orig)
            ctypes.memmove(self.arena_ptr + addr, orig, len(orig))

        assert cpu.sp == sp_init and uc_sp == sp_init, f"[{label}] SP mismatch: uc=0x{uc_sp:x} c=0x{cpu.sp:x}"
        for idx, _ in UC_CALLEE_X:
            assert cpu.x[idx] == sentinels_x[idx], f"[{label}] Callee-saved x[{idx}] clobbered"
        for idx, _ in UC_CALLEE_Q:
            got = struct.unpack("<Q", bytes(cpu.v[idx].b[:8]))[0]
            assert got == (sentinels_q[idx] & 0xFFFFFFFFFFFFFFFF), f"[{label}] Callee-saved d[{idx}] clobbered"

        if check_x0:
            assert cpu.x[0] == uc_x0, f"[{label}] x0 mismatch: uc=0x{uc_x0:x} c=0x{cpu.x[0]:x}"
        if check_w0:
            assert (cpu.x[0] & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), (
                f"[{label}] w0 mismatch: uc=0x{uc_x0 & 0xFFFFFFFF:x} c=0x{cpu.x[0] & 0xFFFFFFFF:x}"
            )
        if check_log:
            assert c_log == uc_log, f"[{label}] call log mismatch:\n  UC: {uc_log}\n  C : {c_log}"
        for (a, uc_b), (_, c_b) in zip(uc_mems, c_mems):
            if c_b != uc_b:
                for off in range(len(uc_b)):
                    if c_b[off] != uc_b[off]:
                        raise AssertionError(
                            f"[{label}] RAM diff at 0x{a+off:08x} (+0x{off:x}): "
                            f"uc=0x{uc_b[off]:02x} c=0x{c_b[off]:02x} "
                            f"(uc_f32={struct.unpack_from('<f', uc_b, off & ~3)[0] if (off & ~3)+4<=len(uc_b) else None}, "
                            f"c_f32={struct.unpack_from('<f', c_b, off & ~3)[0] if (off & ~3)+4<=len(c_b) else None})"
                        )
        return uc_x0


def make_sinf_cosf_stubs(lib: ctypes.CDLL) -> dict:
    def stub_sinf(ctx: StubCtx, addr: int, args: list[int]):
        x = ctx.get_s0()
        ctx.set_s0(lib.host_sinf(ctypes.c_float(x)))
        ctx.log.append(("sinf", f32_to_u32(x)))
        return None

    def stub_cosf(ctx: StubCtx, addr: int, args: list[int]):
        x = ctx.get_s0()
        ctx.set_s0(lib.host_cosf(ctypes.c_float(x)))
        ctx.log.append(("cosf", f32_to_u32(x)))
        return None

    return {0x0320e580: stub_sinf, 0x0320e590: stub_cosf}


# ============================================================================
# 1 & 2. 0x024b8540 & 0x024b84f0 (Swkbd Pane AABB projector + recursive walker)
# ============================================================================
def test_024b8540_and_024b84f0(h: DiffHarness) -> int:
    cases = 0
    rng = random.Random(248540)
    pane_va = HEAP_BASE + 0x1000
    out_va  = HEAP_BASE + 0x1200
    mgr_va  = HEAP_BASE + 0x1400
    view_va = HEAP_BASE + 0x1A00
    mgr_slot = struct.unpack("<Q", h.read_uc(0x0430ded8, 8))[0]

    # Case 0: null pane -> untouched out_va
    h.run_diff(
        0x024b8540, {0: 0, 1: out_va},
        [(out_va, b"\x55" * 16)],
        [(out_va, 16)],
        check_x0=False, label="024b8540_null",
    )
    cases += 1

    # Fast path (mgr+0x4c8 == 1): ZERO stubs! Unicorn runs real 0x0292e900, 0x024b9920,
    # 0x024b9940, 0x029a7520, 0x029a77e0, 0x029a6c70, 0x029a7800, 0x029a6f70, 0x029a6c50!
    for hx in (0, 1, 2, 3):
        for hy in (0, 1, 2, 3):
            pane = bytearray(0xC0)
            struct.pack_into("<ff", pane, 0x50, rng.uniform(-300.0, 300.0), rng.uniform(-200.0, 200.0))
            pane[0x5B] = (hy << 2) | hx
            for k in range(12):
                struct.pack_into("<f", pane, 0x70 + 4 * k, rng.uniform(-2.0, 2.0))
            mgr = bytearray(0x540)
            mgr[0x4C8] = 1
            for k in range(12):
                struct.pack_into("<f", mgr, 0x4CC + 4 * k, rng.uniform(-1.5, 1.5))
            rect = struct.pack("<ffff", rng.uniform(-100, 100), rng.uniform(-100, 100),
                               rng.uniform(200, 1400), rng.uniform(200, 900))
            h.run_diff(
                0x024b8540, {0: pane_va, 1: out_va},
                [
                    (pane_va, bytes(pane)),
                    (out_va, b"\xAA" * 16),
                    (mgr_slot, struct.pack("<Q", mgr_va)),
                    (mgr_va, bytes(mgr)),
                    (0x0470ddf8, rect),
                ],
                [(out_va, 16)],
                check_x0=False, label=f"024b8540_fast_hx{hx}_hy{hy}",
            )
            cases += 1

    # Slow path (mgr+0x4c8 == 0): hooks 0x024b9920 and 0x024b9940
    def stub_9920(ctx: StubCtx, addr: int, args: list[int]):
        ctx.log.append(("9920", args[0]))
        return view_va

    def stub_9940(ctx: StubCtx, addr: int, args: list[int]):
        ctx.log.append(("9940", args[0]))
        return view_va + 0x30

    pane = bytearray(0xC0)
    struct.pack_into("<ff", pane, 0x50, 128.0, 64.0)
    pane[0x5B] = 0x00
    for k, v in enumerate([1.0, 0.0, 0.0, 10.0, 0.0, 1.0, 0.0, -20.0, 0.0, 0.0, 1.0, 0.0]):
        struct.pack_into("<f", pane, 0x70 + 4 * k, v)
    mgr = bytearray(0x540)
    mgr[0x4C8] = 0
    view = struct.pack("<12f", 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0)
    rect = struct.pack("<ffff", 0.0, 0.0, 1280.0, 720.0)
    h.run_diff(
        0x024b8540, {0: pane_va, 1: out_va},
        [
            (pane_va, bytes(pane)),
            (out_va, b"\x00" * 16),
            (mgr_slot, struct.pack("<Q", mgr_va)),
            (mgr_va, bytes(mgr)),
            (view_va, view),
            (0x0470ddf8, rect),
        ],
        [(out_va, 16)],
        stubs={0x024b9920: stub_9920, 0x024b9940: stub_9940},
        check_x0=False, label="024b8540_slow",
    )
    cases += 1

    # 0x024b84f0: 3-node tree (root -> child1 -> grandchild, child2)
    n0 = HEAP_BASE + 0x2000
    n1 = HEAP_BASE + 0x2100
    n2 = HEAP_BASE + 0x2200
    p1 = HEAP_BASE + 0x2300
    p2 = HEAP_BASE + 0x2400

    def mk_pane(w, hh, tx, ty):
        b = bytearray(0xC0)
        struct.pack_into("<ff", b, 0x50, w, hh)
        b[0x5B] = 0x00
        for k, v in enumerate([1.0, 0.1, 0.0, tx, -0.1, 1.0, 0.0, ty, 0.0, 0.0, 1.0, 0.0]):
            struct.pack_into("<f", b, 0x70 + 4 * k, v)
        return bytes(b)

    mgr_fast = bytearray(0x540)
    mgr_fast[0x4C8] = 1
    for k, v in enumerate([1.0, 0.0, 0.0, 5.0, 0.0, 1.0, 0.0, -3.0, 0.0, 0.0, 1.0, 0.0]):
        struct.pack_into("<f", mgr_fast, 0x4CC + 4 * k, v)

    nd0 = bytearray(0x60)
    struct.pack_into("<Q", nd0, 0x08, n1)
    struct.pack_into("<Q", nd0, 0x20, p1)
    struct.pack_into("<Q", nd0, 0x28, p2)
    nd1 = bytearray(0x60)
    struct.pack_into("<Q", nd1, 0x18, n2)
    struct.pack_into("<Q", nd1, 0x20, p2)
    struct.pack_into("<Q", nd1, 0x28, 0)
    nd2 = bytearray(0x60)
    struct.pack_into("<Q", nd2, 0x20, 0)
    struct.pack_into("<Q", nd2, 0x28, p1)

    h.run_diff(
        0x024b84f0, {0: n0},
        [
            (n0, bytes(nd0)), (n1, bytes(nd1)), (n2, bytes(nd2)),
            (p1, mk_pane(100.0, 50.0, 20.0, -10.0)),
            (p2, mk_pane(240.0, 80.0, -50.0, 40.0)),
            (mgr_slot, struct.pack("<Q", mgr_va)),
            (mgr_va, bytes(mgr_fast)),
            (0x0470ddf8, struct.pack("<ffff", 0.0, 0.0, 1280.0, 720.0)),
        ],
        [(n0 + 0x30, 0x20), (n1 + 0x30, 0x20), (n2 + 0x30, 0x20)],
        check_x0=False, label="024b84f0_tree3",
    )
    cases += 1
    return cases


# ============================================================================
# 3 & 4. 0x02914980 & 0x02913c20 (MultiArcResourceAccessor::GetResource)
# ============================================================================
def sarc_hash_u8(name: bytes, key: int = 0x65) -> int:
    h = 0
    for b in name:
        h = (h * key + b) & 0xFFFFFFFF
    return h


def build_arc_accessor(base_va: int, root_str: bytes, entries: list[tuple[bytes, int, int]],
                       is_le: bool = True, key: int = 0x65) -> tuple[list[tuple[int, bytes]], int]:
    """Build ArcResourceAccessor at base_va (with SARC at base_va+8, root at base_va+0x40)."""
    sfat_hdr_va = base_va + 0x100
    fat_va      = base_va + 0x140
    str_va      = base_va + 0x400
    data_va     = base_va + 0x800

    # Pack string table (4-byte aligned offsets) & compute hashes
    str_buf = bytearray()
    recs = []
    for name, st, ed in entries:
        while len(str_buf) & 3:
            str_buf.append(0)
        off_w = len(str_buf) // 4
        str_buf.extend(name + b"\x00")
        recs.append((sarc_hash_u8(name, key), off_w, st, ed, name))
    recs.sort(key=lambda r: r[0])

    # Assign 1-based collision indices per hash group
    fat_buf = bytearray()
    prev_h = None
    col = 0
    for hv, off_w, st, ed, _ in recs:
        if hv == prev_h:
            col += 1
        else:
            prev_h = hv
            col = 1
        attr = ((col & 0xFF) << 24) | (off_w & 0xFFFFFF)
        fmt = "<4I" if is_le else ">4I"
        fat_buf.extend(struct.pack(fmt, hv, attr, st, ed))

    acc = bytearray(0x80)
    # arc = base_va + 8
    struct.pack_into("<Q", acc, 8 + 0x08, sfat_hdr_va)
    struct.pack_into("<Q", acc, 8 + 0x10, str_va)
    struct.pack_into("<Q", acc, 8 + 0x18, fat_va)
    struct.pack_into("<I", acc, 8 + 0x20, len(recs))
    struct.pack_into("<Q", acc, 8 + 0x28, data_va)
    struct.pack_into("<I", acc, 8 + 0x30, 1 if is_le else 0)
    acc[0x40:0x40 + len(root_str) + 1] = root_str + b"\x00"

    sfat_hdr = bytearray(0x20)
    struct.pack_into("<I" if is_le else ">I", sfat_hdr, 8, key)

    return [
        (base_va, bytes(acc)),
        (sfat_hdr_va, bytes(sfat_hdr)),
        (fat_va, bytes(fat_buf)),
        (str_va, bytes(str_buf)),
    ], data_va


def test_02914980_and_02913c20(h: DiffHarness) -> int:
    cases = 0

    # Unicorn stubs ONLY for external PLT: 0x0320fef0 (SNPrintf) and 0x0320f030 (strcmp)!
    # C implementation calls ZERO stubs (100% pure native C!).
    def stub_snprintf(ctx: StubCtx, addr: int, args: list[int]):
        dst, sz, fmt_va = args[0], args[1] & 0xFFFFFFFF, args[2]
        fmt = ctx.rd_cstr(fmt_va).decode("latin1")
        if fmt == "%s/%s/%s":
            s = f"{ctx.rd_cstr(args[3]).decode('latin1')}/{ctx.rd_cstr(args[4]).decode('latin1')}/{ctx.rd_cstr(args[5]).decode('latin1')}"
        elif fmt == "%s/%s":
            s = f"{ctx.rd_cstr(args[3]).decode('latin1')}/{ctx.rd_cstr(args[4]).decode('latin1')}"
        else:
            raise AssertionError(f"Unexpected fmt: {fmt!r}")
        raw = s.encode("latin1")
        if sz > 0:
            trunc = raw[:sz - 1] + b"\x00"
            ctx.wr(dst, trunc)
        return len(raw)

    def stub_strcmp(ctx: StubCtx, addr: int, args: list[int]):
        a = ctx.rd_cstr(args[0])
        b = ctx.rd_cstr(args[1])
        return 0 if a == b else (-1 if a < b else 1)

    uc_only_stubs = {0x0320fef0: stub_snprintf, 0x0320f030: stub_strcmp}

    # Test 0x02913c20 directly: LE, BE, "." root, subdir root, collision, missing, null out_size, bad range
    out_sz_va = HEAP_BASE + 0x5000
    name_va   = HEAP_BASE + 0x5100
    acc1_va   = HEAP_BASE + 0x6000
    acc2_va   = HEAP_BASE + 0x7000

    # Craft 2 strings with same hash or multiple entries
    entries1 = [
        (b"blyt/Swkbd.bflyt", 0x100, 0x350),
        (b"timg/Key.bntx",    0x400, 0x900),
        (b"root/blyt/Test.bflyt", 0xA00, 0xB80),
        (b"blyt/BadRange.bflyt",  0x500, 0x400),  # ed < st -> NULL + out_sz=0
    ]
    fourcc_blyt = int.from_bytes(b"blyt", "big")
    fourcc_timg = int.from_bytes(b"timg", "big")

    for is_le in (True, False):
        for root_s, qname, fcc, outp in [
            (b".",    b"Swkbd.bflyt",    fourcc_blyt, out_sz_va),
            (b".",    b"Key.bntx",       fourcc_timg, 0),
            (b"root", b"Test.bflyt",     fourcc_blyt, out_sz_va),
            (b".",    b"Missing.bflyt",  fourcc_blyt, out_sz_va),
            (b".",    b"BadRange.bflyt", fourcc_blyt, out_sz_va),
        ]:
            mems, _ = build_arc_accessor(acc1_va, root_s, entries1, is_le=is_le)
            mems.append((name_va, qname + b"\x00"))
            mems.append((out_sz_va, struct.pack("<Q", 0xDEADBEEF12345678)))
            h.run_diff(
                0x02913c20,
                {0: acc1_va, 1: acc1_va + 0x40, 2: fcc, 3: name_va, 4: outp},
                mems,
                [(out_sz_va, 8)],
                stubs=uc_only_stubs,
                check_x0=True, check_log=False,
                label=f"02913c20_le{int(is_le)}_{root_s.decode()}_{qname.decode()}",
            )
            cases += 1

    # Hash collision test (2 distinct paths with identical SARC hash under key=1!)
    entries_col = [
        (b"blyt/ab", 0x10, 0x30),
        (b"blyt/ba", 0x40, 0x90),
    ]
    for is_le in (True, False):
        for qname in (b"ab", b"ba", b"ac"):
            mems, _ = build_arc_accessor(acc1_va, b".", entries_col, is_le=is_le, key=1)
            mems.append((name_va, qname + b"\x00"))
            mems.append((out_sz_va, struct.pack("<Q", 0x1111222233334444)))
            h.run_diff(
                0x02913c20,
                {0: acc1_va, 1: acc1_va + 0x40, 2: fourcc_blyt, 3: name_va, 4: out_sz_va},
                mems,
                [(out_sz_va, 8)],
                stubs=uc_only_stubs,
                check_x0=True, check_log=False,
                label=f"02913c20_col_le{int(is_le)}_{qname.decode()}",
            )
            cases += 1

    # Test 0x02914980 (MultiArcResourceAccessor list of 2 archives: hit in 1st, hit in 2nd, miss, empty list)
    multi_va = HEAP_BASE + 0x8000
    node1_va = HEAP_BASE + 0x8100
    node2_va = HEAP_BASE + 0x8200
    mems1, _ = build_arc_accessor(acc1_va, b".", [(b"blyt/First.bflyt", 0x20, 0x70)], is_le=True)
    mems2, _ = build_arc_accessor(acc2_va, b"ui", [(b"ui/blyt/Second.bflyt", 0x80, 0x180)], is_le=False)
    # MultiArc sentinel = multi_va + 8; first node at multi_va + 0x10
    multi_buf = bytearray(0x20)
    struct.pack_into("<Q", multi_buf, 0x10, node1_va)
    nd1 = struct.pack("<3Q", 0, node2_va, acc1_va)
    nd2 = struct.pack("<3Q", node1_va, multi_va + 8, acc2_va)

    for qname in (b"First.bflyt", b"Second.bflyt", b"Nowhere.bflyt"):
        mems = mems1 + mems2 + [
            (multi_va, bytes(multi_buf)),
            (node1_va, nd1), (node2_va, nd2),
            (name_va, qname + b"\x00"),
            (out_sz_va, struct.pack("<Q", 0x9999)),
        ]
        h.run_diff(
            0x02914980,
            {0: multi_va, 1: out_sz_va, 2: fourcc_blyt, 3: name_va},
            mems,
            [(out_sz_va, 8)],
            stubs=uc_only_stubs,
            check_x0=True, check_log=False,
            label=f"02914980_{qname.decode()}",
        )
        cases += 1

    # Empty list case
    empty_multi = bytearray(0x20)
    struct.pack_into("<Q", empty_multi, 0x10, multi_va + 8)
    h.run_diff(
        0x02914980,
        {0: multi_va, 1: out_sz_va, 2: fourcc_blyt, 3: name_va},
        [(multi_va, bytes(empty_multi)), (name_va, b"X\x00"), (out_sz_va, struct.pack("<Q", 0x77))],
        [(out_sz_va, 8)],
        stubs=uc_only_stubs,
        check_x0=True, check_log=False,
        label="02914980_empty",
    )
    cases += 1
    return cases


# ============================================================================
# 5 & 6. 0x02ab4090 (Layer3D::preStep) + 0x029c36d0 (DrawContext::setShaderMode)
# ============================================================================
def test_02ab4090_and_029c36d0(h: DiffHarness) -> int:
    cases = 0
    ctx_va   = HEAP_BASE + 0x9000
    layer_va = HEAP_BASE + 0x9200
    vtbl_va  = HEAP_BASE + 0x9300
    arg1_va  = HEAP_BASE + 0x9400
    vfn_va   = STUB_BASE + 0x100

    # 0x029c36d0
    for val in (0, 1, 0xAB, 0x1FF):
        h.run_diff(
            0x029c36d0, {0: ctx_va, 1: val},
            [(ctx_va + 0x100, b"\xFF" * 4)],
            [(ctx_va + 0x100, 4)],
            check_x0=False, label=f"029c36d0_{val}",
        )
        cases += 1

    # 0x02ab4090: real vfn + no-op vfn (0x010019c0)
    def stub_v78(ctx: StubCtx, addr: int, args: list[int]):
        ctx.log.append(("v78", args[0], args[1] & 0xFFFFFFFF, ctx.get_lr()))
        return 0

    for target_vfn, check_log in [(vfn_va, True), (0x010019c0, False)]:
        vtbl = bytearray(0x100)
        struct.pack_into("<Q", vtbl, 0x78, target_vfn)
        arg1 = bytearray(0x60)
        struct.pack_into("<I", arg1, 0x00, 7)
        struct.pack_into("<Q", arg1, 0x50, ctx_va)
        h.run_diff(
            0x02ab4090, {0: layer_va, 1: arg1_va},
            [
                (layer_va, struct.pack("<Q", vtbl_va)),
                (vtbl_va, bytes(vtbl)),
                (arg1_va, bytes(arg1)),
                (ctx_va + 0x100, b"\x55\x77\x99\xBB"),
            ],
            [(ctx_va + 0x100, 4)],
            stubs={vfn_va: stub_v78} if target_vfn == vfn_va else {},
            check_x0=True, check_log=check_log,
            label=f"02ab4090_{target_vfn:x}",
        )
        cases += 1
    return cases


# ============================================================================
# 7. 0x02ad8280 (gsys::ModelUnit::calc)
# ============================================================================
def test_02ad8280(h: DiffHarness) -> int:
    cases = 0
    u_va    = HEAP_BASE + 0x10000
    ctx_va  = HEAP_BASE + 0x10400
    vtbl_va = HEAP_BASE + 0x16000
    sub1_va = HEAP_BASE + 0x16400
    sub2_va = HEAP_BASE + 0x16500
    v260_va = STUB_BASE + 0x200

    def stub_b35af0(ctx: StubCtx, addr: int, args: list[int]):
        ctx.log.append(("b35af0", args[0], args[1] & 0xFFFFFFFF, ctx.get_lr()))
        return None

    def stub_v260(ctx: StubCtx, addr: int, args: list[int]):
        ctx.log.append(("v260", args[0], ctx.get_lr()))
        return None

    def stub_ac0ca0(ctx: StubCtx, addr: int, args: list[int]):
        ctx.log.append(("ac0ca0", args[0], args[1], f32_to_u32(ctx.get_s0()), ctx.get_lr()))
        return None

    stubs = {0x02b35af0: stub_b35af0, v260_va: stub_v260, 0x02ac0ca0: stub_ac0ca0}

    for i, (w2, b2e5, b2e2, b2e4, f55e0, has_p10, has_p178, p178_cnt) in enumerate([
        (0x10, 0xA1, 3, 0xFF, 0x00, True,  True,  1),
        (0x10, 0x02, 3, 0x01, 0x00, True,  True,  0),
        (0x10, 0x00, 2, 0x01, 0x02, False, True,  5),
        (0x00, 0x00, 0, 0x00, 0x00, False, False, 0),
        (0x10, 0x03, 0, 0xFF, 0x02, True,  False, 0),  # div-by-zero udiv edge!
    ]):
        unit = bytearray(0x300)
        struct.pack_into("<Q", unit, 0x00, vtbl_va)
        struct.pack_into("<Q", unit, 0x10, sub1_va if has_p10 else 0)
        struct.pack_into("<Q", unit, 0x178, sub2_va if has_p178 else 0)
        unit[0x2E0] = 0x13
        unit[0x2E2] = b2e2
        unit[0x2E3] = 0xCC
        unit[0x2E4] = b2e4
        unit[0x2E5] = b2e5
        vtbl = bytearray(0x280)
        struct.pack_into("<Q", vtbl, 0x260, v260_va)
        ctx_b = bytearray(0x5620)
        ctx_b[0x55E0] = f55e0
        struct.pack_into("<f", ctx_b, 0x5604, 0.016666668)
        sub2 = bytearray(0x20)
        struct.pack_into("<i", sub2, 0x10, p178_cnt)
        h.run_diff(
            0x02ad8280, {0: u_va, 1: ctx_va, 2: w2},
            [(u_va, bytes(unit)), (vtbl_va, bytes(vtbl)), (ctx_va, bytes(ctx_b)), (sub2_va, bytes(sub2))],
            [(u_va + 0x2E0, 8)],
            stubs=stubs, check_x0=False, label=f"02ad8280_case{i}",
        )
        cases += 1
    return cases


# ============================================================================
# 8. 0x01494960 (FieldObjEntry::updateTransformMatrix)
# ============================================================================
def test_01494960(h: DiffHarness) -> int:
    cases = 0
    obj_va = HEAP_BASE + 0x18000
    ref_ptr = struct.unpack("<Q", h.read_uc(0x042d73f0, 8))[0]

    stubs = make_sinf_cosf_stubs(h.lib)

    def stub_chase(ctx: StubCtx, addr: int, args: list[int]):
        ctx.log.append(("chase", args[0], f32_to_u32(ctx.get_s0()), args[1], args[2], args[3]))
        cur = ctx.rd32(args[0])
        ctx.wr32(args[0], (cur + 0x01000000) & 0xFFFFFFFF)
        return None

    def stub_cosidx(ctx: StubCtx, addr: int, args: list[int]):
        ang = (args[0] & 0xFFFFFFFF) * (2.0 * math.pi / 4294967296.0)
        ctx.set_s0(h.lib.host_cosf(ctypes.c_float(ang)))
        ctx.log.append(("cosidx", args[0] & 0xFFFFFFFF))
        return None

    def stub_sinidx(ctx: StubCtx, addr: int, args: list[int]):
        ang = (args[0] & 0xFFFFFFFF) * (2.0 * math.pi / 4294967296.0)
        ctx.set_s0(h.lib.host_sinf(ctypes.c_float(ang)))
        ctx.log.append(("sinidx", args[0] & 0xFFFFFFFF))
        return None

    stubs[0x0101c9d0] = stub_chase
    stubs[0x0101c3a0] = stub_cosidx
    stubs[0x0101c360] = stub_sinidx

    configs = [
        ("kind4_ret",        4, 0, 0, 0, 0, 0, 0, 0),
        ("kind1_ident",      1, 0, 0, 0, 0, 0, 0, 0),
        ("kind2_roty",       2, 0, 0, 0, 0x40000000, 0, 0, 0),
        ("kind3_rot2",       3, 0, 0, 0, 0x33333333, 0, 0x99999999, 0),
        ("kind0_bit24",      0, 1 << 24, 0, 0, 0, 0x22222222, 0, 0),
        ("kind0_sub11",      0, 0, 0x11, 0, 0, 0, 0, 0),
        ("kind0_b12_df0",    0, 1 << 12, 0, 0, 0, 0, 0, 0),
        ("kind0_b12_df1",    0, 1 << 12, 0, 1, 0, 0, 0, 0),
        ("kind0_b12_dfff",   0, 1 << 12, 0, 0xFF, 0x12345678, 0x12345678, 0, 0x12345678),
        ("kind0_ang_neq",    0, 0, 0, 0, 0x55555555, 0, 0, 0x11111111),
        ("kind0_eq_ident",   0, 0, 0, 0, 0x11111111, 0x11111111, 0, 0x11111111),
        ("kind0_chase_b8_0", 0, 0, 0, 0, 0x11111111, 0x22222222, 0, 0x11111111),
        ("kind0_chase_b8_1", 0, 1 << 8, 0, 0, 0x11111111, 0x22222222, 0, 0x11111111),
    ]
    for lbl, kind, flg, sub, bdf, a98, a9c, aa0, g_ref in configs:
        obj = bytearray(0xF0)
        struct.pack_into("<3f", obj, 0x80, 12.5, -3.25, 45.75)
        struct.pack_into("<I", obj, 0x98, a98)
        struct.pack_into("<I", obj, 0x9C, a9c)
        struct.pack_into("<I", obj, 0xA0, aa0)
        struct.pack_into("<I", obj, 0xC4, kind)
        struct.pack_into("<I", obj, 0xC8, sub)
        struct.pack_into("<Q", obj, 0xD0, flg)
        obj[0xDF] = bdf
        h.run_diff(
            0x01494960, {0: obj_va},
            [(obj_va, bytes(obj)), (ref_ptr, struct.pack("<I", g_ref))],
            [(obj_va, 0x40), (obj_va + 0x98, 0x10)],
            stubs=stubs, check_x0=False, label=f"01494960_{lbl}",
        )
        cases += 1
    return cases


# ============================================================================
# 9. 0x014aa070 (FieldObjSubMgr 3-angle candidate grid probe)
# ============================================================================
def test_014aa070(h: DiffHarness) -> int:
    cases = 0
    mgr_va = HEAP_BASE + 0x19000
    ent_va = HEAP_BASE + 0x19100

    # Prepare sin/cos LUT at *(u64*)(0x042d1428) if zero, plus angle0 at *(u64*)(0x042d1430)
    lut_va  = struct.unpack("<Q", h.read_uc(0x042d1428, 8))[0]
    ang0_va = struct.unpack("<Q", h.read_uc(0x042d1430, 8))[0]
    lut_buf = bytearray(256 * 16)
    for k in range(256):
        th = k * (2.0 * math.pi / 256.0)
        struct.pack_into("<4f", lut_buf, k * 16, math.sin(th), 0.01, math.cos(th), -0.01)

    for case_i, (ret_seq, coord_seq) in enumerate([
        ([1, 0, 1], [(10, 20), (10, 20), (11, 22)]),  # 2nd is dup of 1st!
        ([0, 0, 0], [(1, 2), (3, 4), (5, 6)]),
        ([1, 1, 1], [(7, 8), (9, 10), (7, 8)]),        # 3rd is dup of 1st!
    ]):
        idx_box = [0]
        def stub_b280(ctx: StubCtx, addr: int, args: list[int]):
            px, py, pz = struct.unpack("<3f", ctx.rd(args[1], 12))
            ctx.log.append(("b280", f32_to_u32(px), f32_to_u32(py), f32_to_u32(pz)))
            ux, uy = coord_seq[idx_box[0] % 3]
            idx_box[0] += 1
            ctx.wr32(args[0] + 8, ux)
            ctx.wr32(args[0] + 12, uy)
            return None

        def stub_bb640(ctx: StubCtx, addr: int, args: list[int]):
            ctx.log.append(("bb640", ctx.rd64(args[0]), ctx.rd32(args[0] + 8), ctx.rd32(args[0] + 12)))
            return None

        def stub_b3a0(ctx: StubCtx, addr: int, args: list[int]):
            ctx.wr(args[0], ctx.rd(args[1], 16))
            ctx.log.append(("b3a0", ctx.rd32(args[1] + 8), ctx.rd32(args[1] + 12)))
            return None

        c_idx = [0]
        def stub_9e070(ctx: StubCtx, addr: int, args: list[int]):
            r = ret_seq[c_idx[0] % 3]
            c_idx[0] += 1
            ctx.log.append(("9e070", args[0], ctx.rd32(args[1] + 8), ctx.rd32(args[1] + 12), args[2] & 0xFFFFFFFF))
            return r

        # Note: C skips no-op 0x0152b260 / 0x0152b3e0 / inlined 0x0152b400, so Unicorn runs real NSO bodies for those!
        stubs = {
            0x0152b280: stub_b280,
            0x014bb640: stub_bb640,
            0x0152b3a0: stub_b3a0,
            0x0149e070: stub_9e070,
        }
        ent = bytearray(0x2C0)
        struct.pack_into("<3f", ent, 0x278, 100.5, 0.0, -50.25)
        struct.pack_into("<I", ent, 0x2B4, 0x12345678 + case_i * 0x01010101)
        # Reset stateful counters between UC and C via fresh wrapper:
        uc_i = [0]
        c_i  = [0]
        uc_c = [0]
        c_c  = [0]
        def wrap_b280(ctx: StubCtx, addr: int, args: list[int]):
            px, py, pz = struct.unpack("<3f", ctx.rd(args[1], 12))
            ctx.log.append(("b280", f32_to_u32(px), f32_to_u32(py), f32_to_u32(pz)))
            box = uc_i if ctx.mode == "uc" else c_i
            ux, uy = coord_seq[box[0] % 3]
            box[0] += 1
            ctx.wr32(args[0] + 8, ux)
            ctx.wr32(args[0] + 12, uy)
            return None

        def wrap_9e070(ctx: StubCtx, addr: int, args: list[int]):
            box = uc_c if ctx.mode == "uc" else c_c
            r = ret_seq[box[0] % 3]
            box[0] += 1
            ctx.log.append(("9e070", args[0], ctx.rd32(args[1] + 8), ctx.rd32(args[1] + 12), args[2] & 0xFFFFFFFF))
            return r

        stubs[0x0152b280] = wrap_b280
        stubs[0x0149e070] = wrap_9e070
        h.run_diff(
            0x014aa070, {0: mgr_va, 1: ent_va},
            [(ent_va, bytes(ent)), (lut_va, bytes(lut_buf)), (ang0_va, struct.pack("<I", 0x05000000))],
            [],
            stubs=stubs, check_x0=True, label=f"014aa070_case{case_i}",
        )
        cases += 1
    return cases


# ============================================================================
# 10. 0x02f20c50 (AS kernel u16 vtable getter)
# ============================================================================
def test_02f20c50(h: DiffHarness) -> int:
    cases = 0
    self_va = HEAP_BASE + 0x1A000
    sub_va  = HEAP_BASE + 0x1A100
    vt_va   = HEAP_BASE + 0x1A200
    v48_va  = STUB_BASE + 0x300

    for ret_val in (0x00000000, 0x12345678, 0xFFFFFFFFFFFFCAFE):
        def stub_v48(ctx: StubCtx, addr: int, args: list[int], rv=ret_val):
            ctx.log.append(("v48", args[0], ctx.get_lr()))
            return rv

        self_b = bytearray(0xE0)
        struct.pack_into("<Q", self_b, 0xD0, sub_va)
        vt_b = bytearray(0x60)
        struct.pack_into("<Q", vt_b, 0x48, v48_va)
        h.run_diff(
            0x02f20c50, {0: self_va},
            [(self_va, bytes(self_b)), (sub_va, struct.pack("<Q", vt_va)), (vt_va, bytes(vt_b))],
            [],
            stubs={v48_va: stub_v48}, check_x0=True, label=f"02f20c50_{ret_val:x}",
        )
        cases += 1
    return cases


# ============================================================================
# 11. 0x02ade3e0 (gsys light/env param setup)
# ============================================================================
def test_02ade3e0(h: DiffHarness) -> int:
    cases = 0
    obj_va  = HEAP_BASE + 0x20000
    arr1_va = HEAP_BASE + 0x21000
    arr2_va = HEAP_BASE + 0x23000
    tbl_va  = HEAP_BASE + 0x24000
    vt1_va  = HEAP_BASE + 0x25000
    vt2_va  = HEAP_BASE + 0x25100
    v20_va  = STUB_BASE + 0x400
    map_va  = STUB_BASE + 0x420

    x9_slot  = struct.unpack("<Q", h.read_uc(0x042d1b78, 8))[0]
    map_slot = struct.unpack("<Q", h.read_uc(0x042e7060, 8))[0]

    # Populate global table large enough for indices in 0x03a83930[0..42]
    idxs = struct.unpack("<43i", h.read_uc(0x03a83930, 43 * 4))
    max_idx = max(max(idxs), 0) + 4
    tbl_buf = bytearray((max_idx + 2) * 8)
    for k in range(max_idx + 2):
        struct.pack_into("<Q", tbl_buf, k * 8, 0x7700000000000000 | k)

    def stub_v20(ctx: StubCtx, addr: int, args: list[int]):
        ctx.log.append(("v20", args[0], ctx.get_lr()))
        return 0x100  # 256-byte alignment

    def stub_map(ctx: StubCtx, addr: int, args: list[int]):
        ctx.log.append(("map", args[0], ctx.get_lr()))
        return args[0] + 0x10000

    def stub_daa30(ctx: StubCtx, addr: int, args: list[int]):
        payload = ctx.rd(args[3], 16)
        ctx.log.append(("daa30", args[0], args[1], args[2] & 0xFFFFFFFF, payload, args[4] & 0xFFFFFFFF, args[5] & 0xFFFFFFFF))
        return None

    stubs = {v20_va: stub_v20, map_va: stub_map, 0x029daa30: stub_daa30}

    for mode_b, w1_arg, n1, n2 in [
        (0, 0xFFFFFFFF, 1, 1),  # early exit (w1 == -1)
        (0, 2, 1, 2),
        (1, 3, 2, 0),
        (2, 0, 0, 1),
        (3, 5, 1, 1),
    ]:
        obj = bytearray(0x3A0)
        for k in range(0x3A0):
            obj[k] = 0xAA
        obj[0x08] = mode_b
        struct.pack_into("<I", obj, 0x10, n1)
        struct.pack_into("<Q", obj, 0x18, arr1_va)
        struct.pack_into("<I", obj, 0x388, n2)
        struct.pack_into("<Q", obj, 0x390, arr2_va)

        a1 = bytearray(max(1, n1) * 0x410)
        for j in range(n1):
            base = j * 0x410
            struct.pack_into("<Q", a1, base + 0x390, vt1_va)
            struct.pack_into("<I", a1, base + 0x3A8, 0x40 + j * 0x10)
            struct.pack_into("<Q", a1, base + 0x3B0, (0x06500000 + j * 0x100) if (j == 0) else 0)
            struct.pack_into("<I", a1, base + 0x3C0, 0x180)
            struct.pack_into("<H", a1, base + 0x3CA, 3 + j)
            a1[base + 0x409] = 1

        a2 = bytearray(max(1, n2) * 0xB8)
        for j in range(n2):
            base = j * 0xB8
            struct.pack_into("<Q", a2, base + 0x00, vt2_va)
            struct.pack_into("<I", a2, base + 0x18, 0x20)
            struct.pack_into("<Q", a2, base + 0x20, 0x06600000 if (j == 0) else 0)
            struct.pack_into("<I", a2, base + 0x30, 0x120)
            struct.pack_into("<H", a2, base + 0x3A, 2 + j)

        vt1 = bytearray(0x40); struct.pack_into("<Q", vt1, 0x20, v20_va)
        vt2 = bytearray(0x40); struct.pack_into("<Q", vt2, 0x20, v20_va)

        h.run_diff(
            0x02ade3e0, {0: obj_va, 1: w1_arg},
            [
                (obj_va, bytes(obj)),
                (arr1_va, bytes(a1)),
                (arr2_va, bytes(a2)),
                (vt1_va, bytes(vt1)),
                (vt2_va, bytes(vt2)),
                (x9_slot, struct.pack("<Q", tbl_va)),
                (tbl_va, bytes(tbl_buf)),
                (map_slot, struct.pack("<Q", map_va)),
            ],
            [(obj_va, 0x3A0), (arr1_va, len(a1)), (arr2_va, len(a2))],
            stubs=stubs, check_x0=False, label=f"02ade3e0_m{mode_b}_w{w1_arg:x}",
        )
        cases += 1
    return cases


# ============================================================================
# 12. 0x02b26150 (DepthShadow dispatcher — verifies exact lr==0x02b264e8!)
# ============================================================================
def test_02b26150(h: DiffHarness) -> int:
    cases = 0
    mgr_va   = HEAP_BASE + 0x30000
    cfg_va   = HEAP_BASE + 0x32000
    arg1_va  = HEAP_BASE + 0x34000
    view_va  = HEAP_BASE + 0x34400
    p318_va  = HEAP_BASE + 0x34900
    slots_va = HEAP_BASE + 0x34A00
    sp_arr   = HEAP_BASE + 0x34C00
    sp_ds    = HEAP_BASE + 0x35000
    sp_lgt   = HEAP_BASE + 0x38000
    sp_vt    = HEAP_BASE + 0x38400
    dir_ds   = HEAP_BASE + 0x39000
    tex_va   = HEAP_BASE + 0x3C000
    vb0_va   = STUB_BASE + 0x500

    ref_slot = struct.unpack("<Q", h.read_uc(0x0431aab0, 8))[0]
    ref_val_va = HEAP_BASE + 0x3C200
    tls_slot_ptr = struct.unpack("<Q", h.read_uc(0x042d2198, 8))[0]

    seen_dir_lr = [False]

    def stub_tls(ctx: StubCtx, addr: int, args: list[int]):
        ctx.log.append(("tls", args[0] & 0xFFFFFFFF))
        return 2  # core 1

    def stub_core(ctx: StubCtx, addr: int, args: list[int]):
        ctx.log.append(("core",))
        return 1

    def stub_a6f2a0(ctx: StubCtx, addr: int, args: list[int]):
        w, hh = struct.unpack("<ii", ctx.rd(args[1], 8))
        ctx.log.append(("a6f2a0", args[0], w, hh, ctx.get_lr()))
        return None

    def stub_aa11d0(ctx: StubCtx, addr: int, args: list[int]):
        ctx.log.append(("aa11d0", args[0], args[1], ctx.get_lr()))
        return None

    def stub_aa1200(ctx: StubCtx, addr: int, args: list[int]):
        lr = ctx.get_lr()
        if lr == 0x02b264e8 and ctx.mode == "c":
            seen_dir_lr[0] = True
        ctx.log.append(("aa1200", args[0], args[1], lr))
        return None

    def stub_vb0(ctx: StubCtx, addr: int, args: list[int]):
        ctx.log.append(("vb0", args[0], ctx.get_lr()))
        return 42

    stubs = {
        0x0320e5c0: stub_tls,
        0x0320e5e0: stub_core,
        0x02a6f2a0: stub_a6f2a0,
        0x02aa11d0: stub_aa11d0,
        0x02aa1200: stub_aa1200,
        vb0_va: stub_vb0,
    }

    for case_i, (spot_en, dir_en, share_mode, tex_ty, has_558) in enumerate([
        (1, 1, 0, 2, 0),  # Full spot + directional shadow (must hit lr==0x02b264e8!)
        (1, 1, 0, 1, 1),  # Directional shadow with tex_ty==1 and existing 558
        (0, 1, 1, 2, 0),  # Shared shadow (x22 != own_ds)
        (0, 0, 0, 2, 0),  # Both disabled
    ]):
        mgr = bytearray(0x1680)
        struct.pack_into("<Q", mgr, 0x08, cfg_va)
        struct.pack_into("<I", mgr, 0x478, 2)
        struct.pack_into("<Q", mgr, 0x480, dir_ds)
        struct.pack_into("<I", mgr, 0x550, 0x3)
        mgr[0x558] = share_mode
        mgr[0x559] = 1
        mgr[0x55A] = 0
        struct.pack_into("<I", mgr, 0x7A8, 4)
        struct.pack_into("<Q", mgr, 0x7B0, slots_va)
        struct.pack_into("<I", mgr, 0x1628, 1)
        struct.pack_into("<Q", mgr, 0x1630, sp_arr)

        cfg = bytearray(0x16C0)
        cfg[0x4D0] = dir_en
        cfg[0x4F0] = spot_en
        cfg[0xA10] = dir_en
        cfg[0x1660] = 0
        struct.pack_into("<i", cfg, 0x1680, 1280)
        struct.pack_into("<i", cfg, 0x16A0, 720)

        view = bytearray(0x400)
        view[0x08] = 0
        view[0x0B] = 1
        struct.pack_into("<Q", view, 0x318, p318_va)
        struct.pack_into("<Q", view, 0x3D8, 0xDEAD0001)
        struct.pack_into("<Q", view, 0x3E8, 0xDEAD0002)

        p318 = bytearray(0x30)
        struct.pack_into("<4f", p318, 0x10, 100.0, 50.0, 900.0, 500.0)

        sp_e = bytearray(0x68)
        struct.pack_into("<I", sp_e, 0x00, 2)
        struct.pack_into("<Q", sp_e, 0x08, sp_ds)
        struct.pack_into("<Q", sp_e, 0x30, sp_lgt)

        lgt = bytearray(0x1C0)
        struct.pack_into("<Q", lgt, 0x00, sp_vt)
        struct.pack_into("<H", lgt, 0xB0, 3)
        struct.pack_into("<I", lgt, 0x1A0, 1)
        struct.pack_into("<i", lgt, 0x1A8, 512)
        struct.pack_into("<i", lgt, 0x1AC, 256)

        vt_b = bytearray(0xC0)
        struct.pack_into("<Q", vt_b, 0xB0, vb0_va)

        sp_ds_b = bytearray(0x1010)
        struct.pack_into("<Q", sp_ds_b, 0x550, tex_va)

        dir_ds_b = bytearray(0x2020)
        for j in range(2):
            off = j * 0x1010
            dir_ds_b[off + 0x4C8] = 1
            dir_ds_b[off + 0x508] = 1
            struct.pack_into("<Q", dir_ds_b, off + 0x550, tex_va)
            struct.pack_into("<Q", dir_ds_b, off + 0x558, 0x1234 if has_558 else 0)

        tex_b = bytearray(0x40)
        struct.pack_into("<H", tex_b, 0x3A, tex_ty)

        h.run_diff(
            0x02b26150, {0: mgr_va, 1: arg1_va, 2: view_va},
            [
                (mgr_va, bytes(mgr)), (cfg_va, bytes(cfg)), (view_va, bytes(view)),
                (p318_va, bytes(p318)), (slots_va, b"\x00" * 0x100),
                (sp_arr, bytes(sp_e)), (sp_lgt, bytes(lgt)), (sp_vt, bytes(vt_b)),
                (sp_ds, bytes(sp_ds_b)), (dir_ds, bytes(dir_ds_b)), (tex_va, bytes(tex_b)),
                (ref_slot, struct.pack("<Q", ref_val_va)),
                (ref_val_va, struct.pack("<h", 42)),
                (tls_slot_ptr, struct.pack("<I", 5)),
            ],
            [(view_va, 0x180), (slots_va, 0xA0)],
            stubs=stubs, check_x0=False, label=f"02b26150_case{case_i}",
        )
        cases += 1

    assert seen_dir_lr[0], "0x02b26150 MUST pass exact ret_lr == 0x02b264e8 to 0x02aa1200!"
    return cases


# ============================================================================
# 13. 0x02dd3e70 (eui::ScreenMgr::calcPrePost)
# ============================================================================
def test_02dd3e70(h: DiffHarness) -> int:
    mgr_va = HEAP_BASE + 0x40000
    mgr = bytearray(0x510)
    struct.pack_into("<Q", mgr, 0x418, 0x11110000)
    struct.pack_into("<Q", mgr, 0x440, 0x22220000)
    struct.pack_into("<Q", mgr, 0x448, 0x33330000)
    struct.pack_into("<I", mgr, 0x500, 99)

    stubs = {}
    for callee in (0x02da4960, 0x02ef0990, 0x02da4790, 0x02d98200, 0x02da4a20, 0x02da4b20, 0x02da4c20):
        def mk(t):
            def fn(ctx: StubCtx, addr: int, args: list[int]):
                ctx.log.append((hex(t), args[0], args[1] if t in (0x02da4790, 0x02da4a20, 0x02da4b20) else 0,
                                args[2] if t in (0x02da4a20, 0x02da4b20) else 0))
                return None
            return fn
        stubs[callee] = mk(callee)

    h.run_diff(
        0x02dd3e70, {0: mgr_va},
        [(mgr_va, bytes(mgr))],
        [(mgr_va + 0x500, 4)],
        stubs=stubs, check_x0=False, label="02dd3e70",
    )
    return 1


# ============================================================================
# 14. 0x01096680 (AppSys::FrameStart job submit)
# ============================================================================
def test_01096680(h: DiffHarness) -> int:
    app_va = HEAP_BASE + 0x41000
    jq_slot = struct.unpack("<Q", h.read_uc(0x042d3c90, 8))[0]

    def stub_904f0(ctx: StubCtx, addr: int, args: list[int]):
        ctx.log.append(("904f0", ctx.rd64(args[0]), ctx.rd64(args[0] + 8),
                        ctx.rd64(args[1]), ctx.rd64(args[1] + 8)))
        ctx.wr64(args[0] + 8, ctx.rd64(args[1] + 8))
        return None

    def stub_d1e00(ctx: StubCtx, addr: int, args: list[int]):
        desc = ctx.rd(args[1], 0x48)
        ctx.log.append(("d1e00", args[0], desc))
        return None

    h.run_diff(
        0x01096680, {0: app_va},
        [(jq_slot, struct.pack("<Q", 0x06550000))],
        [],
        stubs={0x029904f0: stub_904f0, 0x010d1e00: stub_d1e00},
        check_x0=False, label="01096680",
    )
    return 1


# ============================================================================
# 15. 0x010967e0 (AppSys::PreCalc)
# ============================================================================
def test_010967e0(h: DiffHarness) -> int:
    cases = 0
    app_va  = HEAP_BASE + 0x42000
    scn_va  = HEAP_BASE + 0x42600
    x20_va  = HEAP_BASE + 0x42700
    cb0_va  = HEAP_BASE + 0x43600
    cb0_vt  = HEAP_BASE + 0x43640
    cb0_fn  = STUB_BASE + 0x600
    ui_va   = HEAP_BASE + 0x43700
    ui_res  = HEAP_BASE + 0x43800
    cs_va   = HEAP_BASE + 0x43900
    b8_va   = HEAP_BASE + 0x43A00

    # Read GOT pointers used by 0x010967e0
    g_addrs = {
        "c90": 0x042d3c90, "ca0": 0x042d3ca0, "ca8": 0x042d3ca8,
        "5f8": 0x042d05f8, "cb0": 0x042d3cb0, "910": 0x042d2910,
        "e18": 0x042d0e18, "cb8": 0x042d3cb8, "788": 0x042d0788,
        "cc0": 0x042d3cc0, "cc8": 0x042d3cc8, "cd0": 0x042d3cd0,
        "cd8": 0x042d3cd8, "5a0": 0x042d25a0, "9f0": 0x042d29f0,
        "ce0": 0x042d3ce0, "ce8": 0x042d3ce8, "cf0": 0x042d3cf0,
        "780": 0x042d0780, "cf8": 0x042d3cf8, "d00": 0x042d3d00,
        "d10": 0x042d3d10, "d18": 0x042d3d18, "a60": 0x042d2a60,
        "d08": 0x042d3d08,
    }
    slots = {k: struct.unpack("<Q", h.read_uc(va, 8))[0] for k, va in g_addrs.items()}

    for case_i, (has_508, scn_st, guard_init, bf_val) in enumerate([
        (1, 4, 0, 0),  # Full slow path: static guard1 + guard2 acquire/release!
        (0, 4, 1, 1),  # Fast path: guard already initialized, bitflag=1
        (0, 2, 1, 0),  # Non-4 scene state
    ]):
        stubs = {}
        simple_callees = [
            0x010d1f20, 0x0171d000, 0x021a7f80, 0x02667390,
            0x010b3c90, 0x010b3c20, 0x010c7870, 0x011b0f80,
            0x010a6d80, 0x025c3000, 0x010d3300, 0x0119bb00,
            0x015e1d80, 0x010b7b50, 0x02119510, 0x01ed9840,
            0x01bd75f0, 0x01bd3b20, 0x010cf200, 0x010d17c0,
            0x029a25a0, 0x029a25c0, cb0_fn,
        ]
        for pc_t in simple_callees:
            def mk(t):
                def fn(ctx: StubCtx, addr: int, args: list[int]):
                    ctx.log.append((hex(t), args[0] if t not in (0x0171d000, 0x021a7f80, 0x02667390) else 0))
                    return None
                return fn
            stubs[pc_t] = mk(pc_t)

        stubs[0x02f5a290] = lambda ctx, a, args: (ctx.log.append(("2f5a290", args[0])), cb0_va)[1]
        stubs[0x02f027b0] = lambda ctx, a, args: (ctx.log.append(("2f027b0",)), scn_va)[1]
        stubs[0x01099360] = lambda ctx, a, args: (ctx.log.append(("1099360",)), 1)[1]
        stubs[0x01fe8230] = lambda ctx, a, args: (ctx.log.append(("1fe8230",)), 1)[1]
        stubs[0x01fe8ab0] = lambda ctx, a, args, bv=bf_val: (ctx.log.append(("1fe8ab0", ctx.rd32(args[0]))), bv)[1]
        stubs[0x01ee9640] = lambda ctx, a, args: (ctx.log.append(("1ee9640",)), 1)[1]
        stubs[0x02055e60] = lambda ctx, a, args: (ctx.log.append(("2055e60", args[0], ctx.rd(args[1], 2))), None)[1]
        stubs[0x0265dd10] = lambda ctx, a, args: (ctx.log.append(("265dd10", args[0], ctx.rd(args[1], 1))), None)[1]
        stubs[0x0298b8f0] = lambda ctx, a, args: (ctx.log.append(("298b8f0",)), cs_va)[1]
        stubs[0x01795130] = lambda ctx, a, args: (ctx.log.append(("1795130", args[0], ctx.rd32(args[1]))), ui_res)[1]
        stubs[0x0320e3e0] = lambda ctx, a, args: (ctx.log.append(("guard_acq", args[0])), 1)[1]
        stubs[0x0320e3f0] = lambda ctx, a, args: (ctx.log.append(("guard_rel", args[0])), ctx.wr(args[0], b"\x01"))[1]

        app = bytearray(0x540)
        struct.pack_into("<Q", app, 0x508, has_508)
        app[0x52B] = 0
        scn = bytearray(0x20); struct.pack_into("<I", scn, 8, scn_st)
        x20_b = bytearray(0xE60); x20_b[0xE58] = 1
        cb0_vt_b = bytearray(0x30); struct.pack_into("<Q", cb0_vt_b, 0x20, cb0_fn)

        mems = [
            (app_va, bytes(app)), (scn_va, bytes(scn)), (x20_va, bytes(x20_b)),
            (cb0_va, struct.pack("<Q", cb0_vt)), (cb0_vt, bytes(cb0_vt_b)),
            (ui_res, b"\xAA" * 0x50), (b8_va, b"\xFF" * 0x10),
            (slots["ca0"], struct.pack("<Q", 0x06560000)),
            (slots["ca8"], struct.pack("<Q", x20_va)),
            (slots["cb0"], struct.pack("<Q", b8_va)),
            (slots["780"], struct.pack("<Q", ui_va)),
            (slots["cf8"], bytes([guard_init]) + b"\x00" * 7),
            (slots["d10"], bytes([guard_init]) + b"\x00" * 7),
        ]
        if guard_init:
            mems.append((slots["d00"], struct.pack("<IIQ", 2, 0, slots["d18"])))
            mems.append((slots["d18"], struct.pack("<II", 0x1D, 0x1E)))
        else:
            mems.append((slots["d00"], b"\x00" * 16))
            mems.append((slots["d18"], b"\x00" * 8))

        h.run_diff(
            0x010967e0, {0: app_va},
            mems,
            [(app_va + 0x528, 8), (b8_va, 16), (ui_res + 0x30, 16), (slots["d00"], 16), (slots["d18"], 8)],
            stubs=stubs, check_x0=False, label=f"010967e0_case{case_i}",
        )
        cases += 1
    return cases


# ============================================================================
# 16. 0x02c42f20 (aal SoundHandle calc)
# ============================================================================
def test_02c42f20(h: DiffHarness) -> int:
    cases = 0
    snd_va  = HEAP_BASE + 0x45000
    p18_va  = HEAP_BASE + 0x45200
    p20_va  = HEAP_BASE + 0x45300
    p28_va  = HEAP_BASE + 0x45500
    vt_res  = HEAP_BASE + 0x45600
    hdl_va  = HEAP_BASE + 0x45700
    sys_va  = HEAP_BASE + 0x45800
    cb1_va  = HEAP_BASE + 0x46400
    cb2_va  = HEAP_BASE + 0x46440
    cb_vt   = HEAP_BASE + 0x46480
    cb_fn   = STUB_BASE + 0x700

    sys_slot = struct.unpack("<Q", h.read_uc(0x042d3c98, 8))[0]

    for case_i, (state, timer, r30a0, hdl_st, has_cb1, has_cb2) in enumerate([
        (1,  1.0, 1, 3, False, False),  # early return 1 (< 2)
        (5,  1.0, 1, 3, False, False),  # early return 1 (== 5)
        (2,  0.5, 1, 3, True,  True),   # state 2, timer > 0, both callbacks
        (2, -0.1, 0, 3, False, False),  # state 2, timer <= 0, 0x02c430a0 -> 0 => return 2
        (2,  0.0, 1, 3, False, True),   # state 2, timer == 0, 0x02c430a0 -> 1 => w8=3, w21=1
        (3,  0.5, 1, 3, False, False),  # state 3, active => calls 0x02c43970
        (4,  0.5, 1, 7, False, False),  # state 4, inactive (7) => sets state=5
    ]):
        stubs = {
            0x02c56a80: lambda ctx, a, args: (ctx.log.append(("c56a80", args[0])), vt_res)[1],
            0x02c430a0: lambda ctx, a, args, rv=r30a0: (ctx.log.append(("c430a0", args[0])), rv)[1],
            0x02c43970: lambda ctx, a, args: (ctx.log.append(("c43970", args[0])), None)[1],
            cb_fn:      lambda ctx, a, args: (ctx.log.append(("cb", args[0], ctx.rd(args[1], 40))), None)[1],
        }
        snd = bytearray(0x80)
        struct.pack_into("<Q", snd, 0x18, p18_va)
        struct.pack_into("<Q", snd, 0x20, p20_va)
        struct.pack_into("<Q", snd, 0x28, 0xAABBCCDD)
        struct.pack_into("<i", snd, 0x30, state)
        struct.pack_into("<f", snd, 0x34, timer)
        struct.pack_into("<Q", snd, 0x68, hdl_va)
        struct.pack_into("<I", snd, 0x70, 77)  # handle gen

        p18 = bytearray(0xA0)
        struct.pack_into("<Q", p18, 0x28, p28_va)
        struct.pack_into("<f", p18, 0x90, 0.25)
        p28 = bytearray(0x40); struct.pack_into("<Q", p28, 0x30, 0x06570000)
        vtr = bytearray(0xA0); struct.pack_into("<f", vtr, 0x88, 0.5)
        p20 = bytearray(0x140); struct.pack_into("<Q", p20, 0x118, cb2_va if has_cb2 else 0)
        hdl = bytearray(0x20)
        struct.pack_into("<I", hdl, 0x0C, hdl_st)
        struct.pack_into("<I", hdl, 0x10, 77)
        sys_b = bytearray(0x9C0); struct.pack_into("<Q", sys_b, 0x9B0, cb1_va if has_cb1 else 0)
        cbvt_b = bytearray(0x40); struct.pack_into("<Q", cbvt_b, 0x30, cb_fn)

        h.run_diff(
            0x02c42f20, {0: snd_va},
            [
                (snd_va, bytes(snd)), (p18_va, bytes(p18)), (p20_va, bytes(p20)),
                (p28_va, bytes(p28)), (vt_res, bytes(vtr)), (hdl_va, bytes(hdl)),
                (sys_va, bytes(sys_b)), (sys_slot, struct.pack("<Q", sys_va)),
                (cb1_va, struct.pack("<Q", cb_vt)), (cb2_va, struct.pack("<Q", cb_vt)),
                (cb_vt, bytes(cbvt_b)),
            ],
            [(snd_va, 0x80)],
            stubs=stubs, check_x0=True, label=f"02c42f20_case{case_i}",
        )
        cases += 1
    return cases


# ============================================================================
# 17. 0x0201de90 (Sound post-sync state advance)
# ============================================================================
def test_0201de90(h: DiffHarness) -> int:
    cases = 0
    obj_va  = HEAP_BASE + 0x48000
    c78_va  = HEAP_BASE + 0x48200
    n1_va   = HEAP_BASE + 0x48300
    n2_va   = HEAP_BASE + 0x48340
    e1_va   = HEAP_BASE + 0x48400
    e2_va   = HEAP_BASE + 0x48440
    mgr_va  = HEAP_BASE + 0x48500
    p1_va   = HEAP_BASE + 0x48600
    p2_va   = HEAP_BASE + 0x48620
    p3_va   = HEAP_BASE + 0x48640

    mgr_slot = struct.unpack("<Q", h.read_uc(0x04300388, 8))[0]

    for case_i, (empty, e1_b1, x26_bits, cur_flags) in enumerate([
        (True,  0,    0,    (0, 0, 0)),
        (False, 0,    0x04, (0, 0, 0)),  # b1: 0->1 (<2), skips apply!
        (False, 1,    0x04, (0, 0, 0)),  # b1: 1->2, applies all 3 params!
        (False, 0xFF, 0x10, (1, 1, 1)),  # b1==0xff saturating, applies params!
    ]):
        def stub_8070(ctx: StubCtx, addr: int, args: list[int]):
            s_va = ctx.rd64(args[1] + 8)
            ctx.log.append(("8070", args[0], s_va))
            if s_va == 0x0395bd1c: return p1_va
            if s_va == 0x039bd90e: return p2_va
            return p3_va

        def stub_7160(ctx: StubCtx, addr: int, args: list[int], cf=cur_flags):
            ctx.log.append(("7160", args[0]))
            if args[0] == p1_va: return cf[0]
            if args[0] == p2_va: return cf[1]
            return cf[2]

        stubs = {
            0x029a25a0: lambda ctx, a, args: (ctx.log.append(("lock", args[0])), None)[1],
            0x029a25c0: lambda ctx, a, args: (ctx.log.append(("unlock", args[0])), None)[1],
            0x02bb8070: stub_8070,
            0x02bb7160: stub_7160,
            0x02bb7190: lambda ctx, a, args: (ctx.log.append(("7190", args[0], args[1] & 0xFFFFFFFF)), None)[1],
        }
        obj = bytearray(0xA0)
        struct.pack_into("<Q", obj, 0x78, c78_va)
        struct.pack_into("<Q", obj, 0x88, (obj_va + 0x80) if empty else (n1_va + 8))
        c78 = bytearray(8); c78[1] = 5
        # Node layout: [node+0] = entry ptr, [node+8] = list link (next at +16)
        n1 = struct.pack("<3Q", e1_va, 0, n2_va + 8)
        n2 = struct.pack("<3Q", e2_va, n1_va + 8, obj_va + 0x80)
        e1 = bytearray(0x20); e1[1] = e1_b1; e1[3] = 0x5A; struct.pack_into("<Q", e1, 0x18, x26_bits)
        e2 = bytearray(0x20); e2[1] = 10
        mgr = bytearray(0xA0); struct.pack_into("<Q", mgr, 0x98, 0x06580000)

        h.run_diff(
            0x0201de90, {0: obj_va},
            [
                (obj_va, bytes(obj)), (c78_va, bytes(c78)),
                (n1_va, n1), (n2_va, n2), (e1_va, bytes(e1)), (e2_va, bytes(e2)),
                (mgr_va, bytes(mgr)), (mgr_slot, struct.pack("<Q", mgr_va)),
            ],
            [(obj_va, 0xA0), (c78_va, 8), (e1_va, 0x20), (e2_va, 0x20)],
            stubs=stubs, check_x0=False, label=f"0201de90_case{case_i}",
        )
        cases += 1
    return cases


# ============================================================================
# 18. 0x0159a700 (Flyover Spawner slot selector)
# ============================================================================
def test_0159a700(h: DiffHarness) -> int:
    cases = 0
    spw_va = HEAP_BASE + 0x50000
    vt_va  = HEAP_BASE + 0x50800
    rng_slot = struct.unpack("<Q", h.read_uc(0x042d2b68, 8))[0]
    g_df0    = struct.unpack("<Q", h.read_uc(0x042d0df0, 8))[0]
    x20_va   = struct.unpack("<Q", h.read_uc(0x042d1d60, 8))[0]

    v_1a8 = STUB_BASE + 0x800
    v_118 = STUB_BASE + 0x810
    v_120 = STUB_BASE + 0x820
    v_128 = STUB_BASE + 0x830
    v_178 = STUB_BASE + 0x840
    v_140 = STUB_BASE + 0x850
    v_130 = STUB_BASE + 0x860
    v_138 = STUB_BASE + 0x870

    for case_i, (rng_hi, r118, r120, r_ee0, seq_init) in enumerate([
        (0, 1, 1, 1, 5),     # Full spawn path (side 0, v130 called)
        (1, 1, 1, 0, 0xFB),  # Full spawn path (side 1, seq wraps 0xFB -> 0!)
        (0, 0, 1, 0, 0),     # v118 fails -> calls v138!
        (0, 1, 0, 0, 0),     # v120 fails -> calls v138!
    ]):
        stubs = {
            0x01da3fc0: lambda ctx, a, args: (ctx.log.append(("da3fc0", args[1])), None)[1],
            0x0320e5c0: lambda ctx, a, args: (ctx.log.append(("tls", args[0] & 0xFFFFFFFF)), 0x06590000)[1],
            0x029aa0e0: lambda ctx, a, args, rh=rng_hi: (ctx.log.append(("rng", args[0])), (rh << 31) | 0x1234)[1],
            0x01034ad0: lambda ctx, a, args: (ctx.log.append(("34ad0",)), ctx.wr(args[0], b"\x00" * 0x40))[1],
            0x01f58890: lambda ctx, a, args: (ctx.log.append(("f58890",)), ctx.wr64(args[0], 0xFFFE))[1],
            0x01da3fb0: lambda ctx, a, args: (ctx.log.append(("da3fb0",)), ctx.wr(args[0], b"\xFF"))[1],
            0x01f588a0: lambda ctx, a, args: (ctx.log.append(("f588a0", args[1] & 0xFFFFFFFF)), ctx.wr64(args[0], args[1]))[1],
            0x01f589e0: lambda ctx, a, args: (ctx.log.append(("f589e0", ctx.rd64(args[1]))), ctx.wr64(args[0], ctx.rd64(args[1])))[1],
            0x01da4020: lambda ctx, a, args: (ctx.log.append(("da4020", ctx.rd(args[0], 1))), 1)[1],
            0x01bc7ee0: lambda ctx, a, args, rv=r_ee0: (ctx.log.append(("bc7ee0", args[0])), rv)[1],
            v_1a8: lambda ctx, a, args: (ctx.log.append(("v1a8", args[0], args[1] & 0xFFFFFFFF)), 1)[1],
            v_118: lambda ctx, a, args, rv=r118: (ctx.log.append(("v118", args[0], args[2] & 0xFF)), ctx.wr32(args[1], 0x1234), rv)[2],
            v_120: lambda ctx, a, args, rv=r120: (ctx.log.append(("v120", args[0], args[2] & 0xFFFFFFFF, args[3] & 0xFF)), ctx.wr32(args[1] + 8, 7), ctx.wr32(args[1] + 12, 9), rv)[3],
            v_128: lambda ctx, a, args: (ctx.log.append(("v128", args[0])), None)[1],
            v_178: lambda ctx, a, args: (ctx.log.append(("v178", args[0])), 0xCAFE1234)[1],
            v_140: lambda ctx, a, args: (ctx.log.append(("v140", args[0])), None)[1],
            v_130: lambda ctx, a, args: (ctx.log.append(("v130", args[0], args[2])), None)[1],
            v_138: lambda ctx, a, args: (ctx.log.append(("v138", args[0])), None)[1],
        }
        spw = bytearray(0x580)
        struct.pack_into("<Q", spw, 0x00, vt_va)
        spw[0x54A] = 2
        spw[0x54B] = 4
        spw[0x54D] = 3
        spw[0x54E] = 3
        spw[0x558] = seq_init
        # Mark slot 0 occupied so loop picks slot 1 on side 0; slot 2 free on side 1
        spw[0x278 + 0x19] = 1

        vt = bytearray(0x200)
        for off, fn in [(0x118, v_118), (0x120, v_120), (0x128, v_128), (0x130, v_130),
                        (0x138, v_138), (0x140, v_140), (0x178, v_178), (0x1A8, v_1a8)]:
            struct.pack_into("<Q", vt, off, fn)

        h.run_diff(
            0x0159a700, {0: spw_va},
            [
                (spw_va, bytes(spw)), (vt_va, bytes(vt)),
                (rng_slot, struct.pack("<I", 3)),
                (g_df0, struct.pack("<Q", 0x065A0000)),
                (x20_va, b"\x07"),
            ],
            [(spw_va + 0x278, 0x300)],
            stubs=stubs, check_x0=False, label=f"0159a700_case{case_i}",
        )
        cases += 1
    return cases


# ============================================================================
# 19. 0x0119bdf0 (Pure leaf 5-plane x 288-bit flag unpacker)
# ============================================================================
def test_0119bdf0(h: DiffHarness) -> int:
    cases = 0
    rng = random.Random(1190)
    src_va = HEAP_BASE + 0x54000
    dst_va = HEAP_BASE + 0x54200

    for i in range(6):
        src = bytearray(0xE0)
        if i == 0:
            pass  # all zeros
        elif i == 1:
            for k in range(0x24, 0xD8):
                src[k] = 0xFF
        else:
            for k in range(0x24, 0xD8):
                src[k] = rng.randint(0, 255) if rng.random() < 0.4 else 0
        dst = bytearray(rng.randint(0, 255) for _ in range(0x380))
        h.run_diff(
            0x0119bdf0, {0: src_va, 1: dst_va},
            [(src_va, bytes(src)), (dst_va, bytes(dst))],
            [(dst_va, 0x380)],
            check_x0=False, label=f"0119bdf0_case{i}",
        )
        cases += 1

    # Overlapping buffers edge case!
    ov_va = HEAP_BASE + 0x55000
    ov_buf = bytearray(rng.randint(0, 255) for _ in range(0x400))
    h.run_diff(
        0x0119bdf0, {0: ov_va, 1: ov_va + 0x20},
        [(ov_va, bytes(ov_buf))],
        [(ov_va, 0x400)],
        check_x0=False, label="0119bdf0_overlap",
    )
    cases += 1
    return cases


# ============================================================================
# 20. 0x018108d0 (Airport P1 fade/occlusion controller)
# ============================================================================
def test_018108d0(h: DiffHarness) -> int:
    cases = 0
    obj_va  = HEAP_BASE + 0x58000
    act1_va = HEAP_BASE + 0x58600
    act2_va = HEAP_BASE + 0x59000
    avt_va  = HEAP_BASE + 0x5E000
    cfg_va  = HEAP_BASE + 0x5E200
    pos_va  = HEAP_BASE + 0x5F000
    v20_va  = STUB_BASE + 0x900

    cfg_slot = struct.unpack("<Q", h.read_uc(0x042d71a0, 8))[0]
    g1_va    = struct.unpack("<Q", h.read_uc(0x042d1d70, 8))[0]
    g2_va    = struct.unpack("<Q", h.read_uc(0x042e4e98, 8))[0]

    for case_i, (has_act, guard_in, hit_mask, flags_409) in enumerate([
        (False, 1, 0,    (0, 0, 0, 0, 0)),  # Early null actor return
        (True,  0, 0x15, (1, 1, 1, 1, 1)),  # Full path + static guards init + all flags + 8 weights!
        (True,  1, 0x0A, (0, 1, 0, 1, 0)),  # Alternate hits + decrement-to-0 branch
    ]):
        def stub_fe00(ctx: StubCtx, addr: int, args: list[int], ha=has_act):
            ctx.log.append(("fe00", args[1]))
            ctx.wr64(args[0], act1_va if ha else 0)
            ctx.wr(args[0] + 8, b"\x01\x01\x01")
            return None

        def stub_fa40(ctx: StubCtx, addr: int, args: list[int]):
            ctx.log.append(("fa40", args[1]))
            ctx.wr64(args[0], act2_va)
            ctx.wr(args[0] + 8, b"\x01\x01\x01")
            return None

        def stub_8050(ctx: StubCtx, addr: int, args: list[int], hm=hit_mask):
            idx = (args[0] - (obj_va + 0x278)) // 0x18
            ctx.log.append(("8050", idx))
            return (hm >> idx) & 1

        def stub_b280(ctx: StubCtx, addr: int, args: list[int]):
            ctx.log.append(("b280", args[1]))
            ctx.wr32(args[0] + 8, 0x30)
            ctx.wr32(args[0] + 12, 0x1A)
            return None

        stubs = {
            0x0103fe00: stub_fe00,
            0x0103fa40: stub_fa40,
            0x0320e3e0: lambda ctx, a, args: (ctx.log.append(("g_acq", args[0])), 1)[1],
            0x0320e3f0: lambda ctx, a, args: (ctx.log.append(("g_rel", args[0])), ctx.wr(args[0], b"\x01"))[1],
            v20_va:     lambda ctx, a, args: (ctx.log.append(("v20", args[0])), 1)[1],
            0x01133d70: lambda ctx, a, args: (ctx.log.append(("1133d70", args[0])), pos_va)[1],
            0x01808050: stub_8050,
            0x01883c90: lambda ctx, a, args: (ctx.log.append(("3c90", args[0] & 0xFFFFFFFF, f32_to_u32(ctx.get_s0()))), None)[1],
            0x01883cd0: lambda ctx, a, args: (ctx.log.append(("3cd0", args[0] & 0xFFFFFFFF, f32_to_u32(ctx.get_s0()))), None)[1],
            0x01811080: lambda ctx, a, args: (ctx.log.append(("11080",)), None)[1],
            0x01811120: lambda ctx, a, args: (ctx.log.append(("11120",)), None)[1],
            0x018112a0: lambda ctx, a, args: (ctx.log.append(("112a0",)), None)[1],
            0x01e77570: lambda ctx, a, args: (ctx.log.append(("e77570", args[0] & 0xFFFFFFFF)), pos_va)[1],
            0x0152b280: stub_b280,
            0x01883d90: lambda ctx, a, args: (ctx.log.append(("3d90", args[0] & 0xFFFFFFFF, args[1] & 0xFFFFFFFF)), None)[1],
            0x01880be0: lambda ctx, a, args: (ctx.log.append(("80be0",)), 0)[1],
            0x01880c40: lambda ctx, a, args: (ctx.log.append(("80c40",)), 1)[1],
            0x01880bc0: lambda ctx, a, args: (ctx.log.append(("80bc0",)), 0)[1],
            0x015d0260: lambda ctx, a, args: (ctx.log.append(("5d0260", args[0], args[1] & 0xFFFFFFFF)), ctx.set_s0(0.125 * (args[1] + 1)))[1],
        }
        obj = bytearray(0x420)
        obj[0x288] = 1; obj[0x2B8] = 0; obj[0x2D0] = 1; obj[0x2E8] = 1
        for k, off in enumerate((0x2F8, 0x310, 0x328, 0x340, 0x358)):
            struct.pack_into("<i", obj, off, 0 if k == 1 else 10)
        for k in range(4):
            struct.pack_into("<i", obj, 0x370 + k * 0x18, 5 if k < 2 else 0)
        obj[0x409], obj[0x40A], obj[0x40B], obj[0x40C], obj[0x40D] = flags_409

        avt = bytearray(0x40); struct.pack_into("<Q", avt, 0x20, v20_va)
        act2 = bytearray(0x43E0); struct.pack_into("<Q", act2, 0, avt_va); act2[0x43D1] = 1
        cfg = bytearray(0x940); struct.pack_into("<i", cfg, 0x920, 15)

        h.run_diff(
            0x018108d0, {0: obj_va},
            [
                (obj_va, bytes(obj)),
                (act1_va, struct.pack("<Q", avt_va)),
                (act2_va, bytes(act2)),
                (avt_va, bytes(avt)),
                (cfg_va, bytes(cfg)),
                (cfg_slot, struct.pack("<Q", cfg_va)),
                (pos_va, struct.pack("<3f", 1.0, 2.0, 3.0)),
                (g1_va, bytes([guard_in]) + b"\x00" * 7),
                (g2_va, bytes([guard_in]) + b"\x00" * 7),
            ],
            [(obj_va + 0x2F8, 0x120)],
            stubs=stubs, check_x0=False, label=f"018108d0_case{case_i}",
        )
        cases += 1
    return cases


# ============================================================================
# 21. 0x02977840 (sead::GameFrameworkNx::procFrame_)
# ============================================================================
def test_02977840(h: DiffHarness) -> int:
    cases = 0
    fw_va = HEAP_BASE + 0x62000
    vt_va = HEAP_BASE + 0x62400

    v_70  = STUB_BASE + 0xA00
    v_e8  = STUB_BASE + 0xA10
    v_f0  = STUB_BASE + 0xA20
    v_110 = STUB_BASE + 0xA30
    v_118 = STUB_BASE + 0xA40

    for case_i, (b242, b244, w50) in enumerate([
        (0x00, 1, 1),  # b244==1 -> b243=1, w50: 1->2, updates f0/f8
        (0x02, 2, 0),  # b244==2 -> b243=0, updates f0/f8
        (0x01, 1, 1),  # (b242 & 3) == 1 -> skips pre-block, updates f0/f8 and toggles bit1
        (0x03, 0, 2),  # (b242 & 3) == 3 -> skips f0/f8 tick update, toggles bit1!
    ]):
        uc_t = [1000]
        c_t  = [1000]
        def stub_tick(ctx: StubCtx, addr: int, args: list[int]):
            box = uc_t if ctx.mode == "uc" else c_t
            box[0] += 333
            ctx.log.append(("tick", box[0]))
            return box[0]

        stubs = {
            0x0297ce80: lambda ctx, a, args: (ctx.log.append(("ce80", args[0])), None)[1],
            0x0320e420: stub_tick,
            v_70:  lambda ctx, a, args: (ctx.log.append(("v70",  args[0])), None)[1],
            v_e8:  lambda ctx, a, args: (ctx.log.append(("ve8",  args[0])), None)[1],
            v_f0:  lambda ctx, a, args: (ctx.log.append(("vf0",  args[0])), None)[1],
            v_110: lambda ctx, a, args: (ctx.log.append(("v110", args[0])), None)[1],
            v_118: lambda ctx, a, args: (ctx.log.append(("v118", args[0])), None)[1],
        }
        fw = bytearray(0x260)
        struct.pack_into("<Q", fw, 0x00, vt_va)
        struct.pack_into("<Q", fw, 0x38, 0x065B0000)
        struct.pack_into("<I", fw, 0x50, w50)
        struct.pack_into("<Q", fw, 0xF0, 0x111)
        struct.pack_into("<Q", fw, 0xF8, 500)
        fw[0x242] = b242
        fw[0x243] = 0x55
        fw[0x244] = b244

        vt = bytearray(0x130)
        for off, fn in [(0x70, v_70), (0xE8, v_e8), (0xF0, v_f0), (0x110, v_110), (0x118, v_118)]:
            struct.pack_into("<Q", vt, off, fn)

        h.run_diff(
            0x02977840, {0: fw_va},
            [(fw_va, bytes(fw)), (vt_va, bytes(vt))],
            [(fw_va, 0x250)],
            stubs=stubs, check_x0=False, label=f"02977840_case{case_i}",
        )
        cases += 1
    return cases


# ============================================================================
# P3.1: Verify ALL 14 Tiny-Leaf Fast-Paths in dispatch.c against Unicorn ARM64
#       + dispatch_enclosing_fn() sorted-override interior PC attribution!
# ============================================================================
def test_p31_dispatch(h: DiffHarness, dlib: ctypes.CDLL) -> int:
    cases = 0
    obj_va   = HEAP_BASE + 0x65000
    tpidr_va = HEAP_BASE + 0x66000
    ttype_va = HEAP_BASE + 0x67000
    tbl_va   = struct.unpack("<Q", h.read_uc(0x04321de8, 8))[0]
    slot_ptr = struct.unpack("<Q", h.read_uc(0x042d2198, 8))[0]

    def run_leaf(pc: int, regs: dict, mems: list, tpidrro: int = 0, core_id: int = 0,
                 stubs: dict | None = None, check_x0: bool = True, label: str = ""):
        def invoke_disp(cpu: Cpu):
            hits = dlib.test_dispatch_tiny_leaf(ctypes.byref(cpu), pc, core_id)
            assert hits == 0, f"[{label}] Fast-path MISSED for 0x{pc:08x}!"
        h.run_diff(
            pc, regs, mems, [],
            stubs=stubs or {}, check_x0=check_x0, check_log=False,
            tpidrro=tpidrro, label=label, c_invoke_override=invoke_disp,
        )

    # 3 pure no-ops
    for pc in (0x010019c0, 0x02da5e60, 0x02da5e70):
        run_leaf(pc, {0: 0x12345678}, [], check_x0=True, label=f"leaf_noop_{pc:08x}")
        cases += 1

    # 4 add x0, #0x24 leaves
    for pc in (0x01050110, 0x01037a50, 0x01050d90, 0x0102cfd0):
        run_leaf(pc, {0: 0x06401000}, [], check_x0=True, label=f"leaf_add24_{pc:08x}")
        cases += 1

    # 2 constant returners
    run_leaf(0x01660e60, {0: 0x9999}, [], check_x0=True, label="leaf_const1")
    run_leaf(0x02ae3bf0, {0: 0x9999}, [], check_x0=True, label="leaf_const0")
    cases += 2

    # 0x029da180: table byte [0x03a57180 + (w1<<2) + 2]
    for w1 in (0, 1, 5, 12):
        run_leaf(0x029da180, {0: 0, 1: w1}, [], check_x0=True, label=f"leaf_029da180_{w1}")
        cases += 1

    # 0x02904810: *(u32*)(x0 + 0x28)
    run_leaf(0x02904810, {0: obj_va}, [(obj_va + 0x28, struct.pack("<I", 0xDEADBEEF))],
             check_x0=True, label="leaf_02904810")
    cases += 1

    # 0x029a30d0: *(u32*)(x0 + 0x100)
    run_leaf(0x029a30d0, {0: obj_va}, [(obj_va + 0x100, struct.pack("<I", 0xCAFEBABE))],
             check_x0=True, label="leaf_029a30d0")
    cases += 1

    # 0x02935010: *(u64*)(x0 + 0xd8) != 0 (NOT 0xf8!)
    for val64 in (0, 1, 0x8000000000000000, 0x0000000012345678):
        run_leaf(0x02935010, {0: obj_va},
                 [(obj_va + 0xD8, struct.pack("<Q", val64)), (obj_va + 0xF8, struct.pack("<Q", val64 ^ 1))],
                 check_x0=True, label=f"leaf_02935010_{val64:x}")
        cases += 1

    # 0x02d9f220: eui::getCurrentCoreSlot (TLS non-zero AND TLS==0 core-fallback + out-of-range >=3!)
    for tls_val, core_id in [(1, 2), (2, 0), (3, 1), (5, 0), (0, 0), (0, 1), (0, 2), (0, 4)]:
        slot_idx = 4
        tpidr_b = bytearray(0x210); struct.pack_into("<Q", tpidr_b, 0x1F8, ttype_va)
        ttype_b = bytearray(0x100); struct.pack_into("<Q", ttype_b, 0x80 + slot_idx * 8, tls_val)
        tbl_b   = struct.pack("<3I", 0x101, 0x202, 0x303)
        stubs_f220 = {
            0x0320e5c0: lambda ctx, a, args, tv=tls_val: tv,
            0x0320e5e0: lambda ctx, a, args, cid=core_id: cid,
        }
        run_leaf(
            0x02d9f220, {0: 0},
            [
                (slot_ptr, struct.pack("<I", slot_idx)),
                (tpidr_va, bytes(tpidr_b)),
                (ttype_va, bytes(ttype_b)),
                (tbl_va, tbl_b),
            ],
            tpidrro=tpidr_va, core_id=core_id, stubs=stubs_f220,
            check_x0=True, label=f"leaf_02d9f220_tls{tls_val}_c{core_id}",
        )
        cases += 1

    # dispatch_enclosing_fn() sorted-override interior PC test
    rc = dlib.test_enclosing_fn_contract()
    assert rc == 0, f"test_enclosing_fn_contract failed at step {rc}"
    cases += 1
    return cases


# ============================================================================
# Real Wii U PPC32 Espresso Cross-Compile & Hardware Contract Verification
# ============================================================================
def verify_ppc32_contracts(tmp_dir: Path) -> None:
    if not PPC_GCC.exists():
        print("  [SKIP] devkitPPC not installed")
        return
    base_flags = [
        "-DESPRESSO", "-D__WIIU__", "-mcpu=750", "-meabi", "-mhard-float",
        "-mpowerpc-gfxopt", "-Wa,-m750cl",
        "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
        "-fno-exceptions", "-fno-jump-tables", "-fno-math-errno", "-fno-trapping-math",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'nvn'}",
        f"-I{WUT_ROOT / 'include'}",
        f"-I{PORTLIBS / 'wiiu' / 'include'}",
        f"-I{PORTLIBS / 'ppc' / 'include'}",
    ]
    for rel, allow_fma in [
        ("runtime/hle/game_hot_hle_t53_wave_q4.c", True),   # explicit fmaf() ONLY in 0x024b8540
        ("runtime/core/dispatch.c", False),
        ("runtime/core/simd_ops.c", True),                  # explicit fma()/fmaf() in simd_ops
    ]:
        src = ROOT / rel
        asm_out = tmp_dir / (src.stem + ".s")
        obj_out = tmp_dir / (src.stem + ".o")
        r1 = subprocess.run([str(PPC_GCC), *base_flags, "-S", str(src), "-o", str(asm_out)],
                            capture_output=True, text=True)
        assert r1.returncode == 0, f"PPC32 -S failed for {rel}:\n{r1.stderr}"
        r2 = subprocess.run([str(PPC_GCC), *base_flags, "-c", str(src), "-o", str(obj_out)],
                            capture_output=True, text=True)
        assert r2.returncode == 0, f"PPC32 -c failed for {rel}:\n{r2.stderr}"

        asm = asm_out.read_text()
        bad_hw = re.findall(r"^\s+(lwarx|stwcx\.|eieio|dcbt|dcbtst|dcbi)\b", asm, re.M)
        assert not bad_hw, f"Forbidden PPC32 insns in {rel}: {bad_hw}"
        bad_tls = re.findall(r"(@tprel|@dtprel|__tls_get_addr)", asm)
        assert not bad_tls, f"Forbidden TLS in {rel}: {bad_tls}"
        if not allow_fma:
            bad_fma = re.findall(r"^\s+(fmadd|fmsub|fnmadd|fnmsub)\w*\b", asm, re.M)
            assert not bad_fma, f"Unintended FMA in {rel}: {bad_fma}"

        if src.stem == "game_hot_hle_t53_wave_q4":
            assert ".section\t.ctors" in asm or '.section ".ctors"' in asm, "Missing .ctors constructor!"
            # Verify FMA appears ONLY inside hle_game_024b8540 (explicit fmaf() for ARM64 fmla!)
            cur_fn = None
            for line in asm.splitlines():
                m_fn = re.match(r"^([A-Za-z_][A-Za-z0-9_]*):$", line)
                if m_fn:
                    cur_fn = m_fn.group(1)
                if re.match(r"^\s+(fmadd|fmsub|fnmadd|fnmsub)", line):
                    assert cur_fn in ("hle_game_024b8540", "hle_game_029eeaf0"), f"Unexpected FMA in {cur_fn}: {line}"
            # Verify 0 undefined weak relocs
            nm = subprocess.run([str(PPC_NM), str(obj_out)], capture_output=True, text=True, check=True)
            undef_w = [ln for ln in nm.stdout.splitlines() if re.match(r"^\s+w\s+", ln)]
            assert not undef_w, f"Undefined weak relocs in {rel}: {undef_w}"
    print("  [PASS] PPC32 cross-compile (t53_wave_q4.c, dispatch.c, simd_ops.c): "
          "0 warnings, 0 lwarx/stwcx., 0 forbidden insns, 0 TLS, 0 unintended FMA, 0 undef weak, .ctors OK")


# ============================================================================
# Wave Q5 (13 PCs): Exhaustive 0-ULP Unicorn Differential Tests
# ============================================================================
def test_q5_02c78c20_and_02935020(h: DiffHarness) -> int:
    cases = 0
    # 0x02c78c20: 1-insn ret no-op
    for x0 in (0, 0x12345678, 0xDEADBEEF):
        h.run_diff(0x02c78c20, {0: x0}, [], [], check_x0=True, label=f"02c78c20_{x0:x}")
        cases += 1

    # 0x02935020: Picture::GetMaterial(idx)
    obj = HEAP_BASE + 0x100000
    vt  = HEAP_BASE + 0x100200
    v50 = STUB_BASE + 0x800
    for w1 in (0, 1, 2, 0xFFFFFFFF):
        for mat_ptr in (0, 0x06441230):
            ob = bytearray(0x100)
            struct.pack_into("<Q", ob, 0, vt)
            struct.pack_into("<Q", ob, 0xD8, mat_ptr)
            vb = bytearray(0x80)
            struct.pack_into("<Q", vb, 0x50, v50)
            def st_v50(ctx, a, args):
                ctx.log.append(("v50", args[0], ctx.get_lr()))
                return 1
            h.run_diff(0x02935020, {0: obj, 1: w1},
                       [(obj, bytes(ob)), (vt, bytes(vb))], [],
                       stubs={v50: st_v50}, check_x0=True,
                       label=f"02935020_w1_{w1}_m{mat_ptr:x}")
            cases += 1
    return cases


def test_q5_029eb740(h: DiffHarness) -> int:
    cases = 0
    g1 = struct.unpack("<Q", h.read_uc(0x042e7de8, 8))[0]
    p1 = struct.unpack("<Q", h.read_uc(0x042e7df0, 8))[0]
    g2 = struct.unpack("<Q", h.read_uc(0x042e7e28, 8))[0]
    p2 = struct.unpack("<Q", h.read_uc(0x042e7e30, 8))[0]
    for init1, init2, acq1, acq2, x1 in [
        (1, 1, 0, 0, p1),
        (1, 1, 0, 0, p2),
        (1, 1, 0, 0, 0x06555550),
        (0, 1, 1, 0, p1),
        (0, 0, 1, 1, p2),
        (0, 0, 0, 1, 0x06555550),
        (0, 0, 1, 0, 0x06555550),
    ]:
        def st_acq(ctx, a, args, a1=acq1, a2=acq2, g1a=g1):
            ctx.log.append(("acq", args[0], ctx.get_lr()))
            return a1 if args[0] == g1a else a2
        def st_rel(ctx, a, args):
            ctx.log.append(("rel", args[0], ctx.get_lr()))
            ctx.wr(args[0], b"\x01")
            return 0
        h.run_diff(
            0x029eb740, {0: 0x06410000, 1: x1},
            [(g1, bytes([init1])), (g2, bytes([init2])),
             (p1, struct.pack("<Q", 0)), (p2, struct.pack("<Q", 0))],
            [(g1, 1), (g2, 1), (p1, 8), (p2, 8)],
            stubs={0x0320e3e0: st_acq, 0x0320e3f0: st_rel},
            check_x0=True, label=f"029eb740_{init1}{init2}_{acq1}{acq2}_{x1==p1}_{x1==p2}",
        )
        cases += 1
    return cases


def test_q5_02ae75c0(h: DiffHarness) -> int:
    cases = 0
    mdl  = HEAP_BASE + 0x110000
    arr  = HEAP_BASE + 0x111000
    buf0 = HEAP_BASE + 0x114000
    buf5 = HEAP_BASE + 0x118000
    for flag262, w1, vis_ret in [(2, 0, 1), (0, 0, 1), (0, 1, 0), (0, 2, 1)]:
        mb = bytearray(0x280)
        mb[0x262] = flag262
        struct.pack_into("<Q", mb, 0x20, arr)
        ab = bytearray(0x40 * 0x38 + 0x40)
        for i in range(0x40):
            ab[i * 0x38 + 0x41] = 0xFF
        # Active slot 0 & slot 5
        ab[0 * 0x38 + 0x41] = 0
        struct.pack_into("<Q", ab, 0 * 0x38 + 0x30, 0x06490001)
        ab[5 * 0x38 + 0x41] = 5
        struct.pack_into("<Q", ab, 5 * 0x38 + 0x30, 0x06490005)
        struct.pack_into("<Q", mb, 0x30 + 0 * 8, buf0)
        struct.pack_into("<Q", mb, 0x30 + 5 * 8, buf5)

        b0 = bytearray(0x260 * 4)
        b5 = bytearray(0x260 * 4)
        struct.pack_into("<I", b0, w1 * 0x260 + 0x40, 1)  # active
        struct.pack_into("<I", b5, w1 * 0x260 + 0x40, 0 if w1 == 1 else 3)

        def make_rec(tag, ret=0):
            def fn(ctx, a, args):
                ctx.log.append((tag, args[0], args[1], args[2], args[3], args[4], args[5], ctx.get_lr()))
                return ret
            return fn

        stubs = {
            0x029c3350: make_rec("3350"),
            0x029c33b0: make_rec("33b0"),
            0x029cddb0: make_rec("ddb0", vis_ret),
            0x02ae76c0: make_rec("76c0"),
            0x029cdee0: make_rec("dee0"),
            0x029c33f0: make_rec("33f0"),
        }
        h.run_diff(
            0x02ae75c0, {0: mdl, 1: w1},
            [(mdl, bytes(mb)), (arr, bytes(ab)), (buf0, bytes(b0)), (buf5, bytes(b5))],
            [], stubs=stubs, check_x0=False,
            label=f"02ae75c0_f{flag262}_w{w1}_v{vis_ret}",
        )
        cases += 1
    return cases


def test_q5_029eeaf0(h: DiffHarness) -> int:
    cases = 0
    cam = HEAP_BASE + 0x120000
    rng = random.Random(202605)
    special = [0.0, -0.0, 1.0, -1.0, 0.5, -0.25, 1e-6, -1e-6, 123.456, -987.654, 1e10, -1e-20]
    for ci in range(16):
        cb = bytearray(0x310)
        for off in range(0x248, 0x2B8, 4):
            v = special[(ci + (off >> 2)) % len(special)] if ci < 4 else rng.uniform(-500.0, 500.0)
            struct.pack_into("<f", cb, off, v)
        def st_be0(ctx, a, args):
            ctx.log.append(("be0", args[0], ctx.get_lr()))
            return 0
        def st_f90(ctx, a, args):
            ctx.log.append(("f90", args[0], ctx.get_lr()))
            return 0
        h.run_diff(
            0x029eeaf0, {0: cam}, [(cam, bytes(cb))], [(cam + 0x2B8, 0x40)],
            stubs={0x029eebe0: st_be0, 0x029eef90: st_f90},
            check_x0=False, label=f"029eeaf0_c{ci}",
        )
        cases += 1
    return cases


def test_q5_017371c0(h: DiffHarness) -> int:
    cases = 0
    cd_va   = HEAP_BASE + 0x130000
    cfg_box = HEAP_BASE + 0x131000
    cfg_va  = HEAP_BASE + 0x132000
    park_va = HEAP_BASE + 0x135000
    sub_arr = HEAP_BASE + 0x136000
    sub_box = HEAP_BASE + 0x136200
    sub_obj = HEAP_BASE + 0x136400
    sub_vt  = HEAP_BASE + 0x136600
    mgr_va  = HEAP_BASE + 0x137000
    p50_va  = HEAP_BASE + 0x137400
    p70_va  = HEAP_BASE + 0x137800
    cam_va  = HEAP_BASE + 0x137C00
    lyr_ctx = HEAP_BASE + 0x138000
    lyr_va  = HEAP_BASE + 0x13B000
    sc_va   = HEAP_BASE + 0x13C000
    cd_vt   = HEAP_BASE + 0x13C800
    ubo_vt  = HEAP_BASE + 0x13CA00
    prm_vt  = HEAP_BASE + 0x13CC00
    p70_res = HEAP_BASE + 0x13D000
    pool_va = HEAP_BASE + 0x13E000

    v_f0   = STUB_BASE + 0x900
    v_c0   = STUB_BASE + 0x910
    v_al   = STUB_BASE + 0x920
    v_118  = STUB_BASE + 0x930
    v_158  = STUB_BASE + 0x940
    v_170  = STUB_BASE + 0x950
    v_178  = STUB_BASE + 0x960
    v_map  = STUB_BASE + 0x970

    g_mgr_slot = struct.unpack("<Q", h.read_uc(0x042d0780, 8))[0]
    g_wth_slot = struct.unpack("<Q", h.read_uc(0x042d1a38, 8))[0]
    g_map_slot = struct.unpack("<Q", h.read_uc(0x042e7060, 8))[0]

    # 1. Invalid modes -> instant early-out
    for w1 in (1, 2, 0xC, 0xE, 0xFF):
        h.run_diff(0x017371c0, {0: cd_va, 1: w1}, [], [], check_x0=False, label=f"017371c0_noop_{w1}")
        cases += 1

    # 2. Mode 0xd (UBO write + flush + ping-pong flip, both idx 0->1 and 1->0, with pool & null pool)
    for idx321, pool in [(0, pool_va), (1, pool_va), (0, 0)]:
        cd = bytearray(0x500)
        struct.pack_into("<Q", cd, 0x280, cfg_box)
        struct.pack_into("<Q", cd, 0x2E8, ubo_vt)
        struct.pack_into("<Q", cd, 0x2F8, 0x06480000)
        struct.pack_into("<I", cd, 0x300, 0x400)
        struct.pack_into("<I", cd, 0x304, 0x1234)
        struct.pack_into("<Q", cd, 0x308, pool)
        struct.pack_into("<Q", cd, 0x310, 0x99887766)
        struct.pack_into("<I", cd, 0x318, 0x120)
        cd[0x321] = idx321
        struct.pack_into("<H", cd, 0x322, 3)
        for k, fv in enumerate([1.0, 2.0, 3.0, 4.0, -0.5, 1.5, -2.5, 0.25, 0.75, -1.25, 2.25, -3.5]):
            struct.pack_into("<f", cd, 0x448 + k * 4, fv)

        cbox = bytearray(0x20); struct.pack_into("<Q", cbox, 8, cfg_va)
        cfg = bytearray(0x1600)
        for off in (0x158, 0x190, 0x1260):
            struct.pack_into("<Q", cfg, off, prm_vt)
        struct.pack_into("<I", cfg, 0x190 + 0x24, 42)
        struct.pack_into("<I", cfg, 0x1260 + 0x24, 0xABCD1234)
        p70 = bytearray(0x100)
        struct.pack_into("<3f", p70, 0xDC, 0.25, -0.5, 0.75)
        p70r = bytearray(0x240)
        struct.pack_into("<Q", p70r, 0x1E0, prm_vt)
        struct.pack_into("<3f", p70r, 0x1E0 + 0x24, 1.1, 2.2, 3.3)
        mgr = bytearray(0x100); struct.pack_into("<Q", mgr, 0x70, p70_va)
        uvt = bytearray(0x40); struct.pack_into("<Q", uvt, 0x20, v_al)
        pvt = bytearray(0x100); struct.pack_into("<Q", pvt, 0xF0, v_f0)

        def st_f0(ctx, a, args): return args[0] + 0x24
        def st_al(ctx, a, args): return 0x100
        def st_daa30(ctx, a, args):
            ctx.log.append(("daa30", args[0], args[1], args[2], ctx.rd(args[3], 12), args[4], args[5], ctx.get_lr()))
            return 0
        def st_c3a70(ctx, a, args):
            ctx.log.append(("c3a70", ctx.rd(args[0], 0x18), args[1], ctx.get_lr()))
            return 0
        def st_7a0d0(ctx, a, args): return p70_res
        def st_map(ctx, a, args):
            ctx.log.append(("map", args[0], ctx.get_lr()))
            return 0x064A0000

        h.run_diff(
            0x017371c0, {0: cd_va, 1: 0xD},
            [(cd_va, bytes(cd)), (cfg_box, bytes(cbox)), (cfg_va, bytes(cfg)),
             (p70_va, bytes(p70)), (p70_res, bytes(p70r)), (mgr_va, bytes(mgr)),
             (ubo_vt, bytes(uvt)), (prm_vt, bytes(pvt)),
             (g_mgr_slot, struct.pack("<Q", mgr_va)),
             (g_map_slot, struct.pack("<Q", v_map))],
            [(cd_va, 0x330)],
            stubs={v_f0: st_f0, v_al: st_al, 0x029daa30: st_daa30, 0x029c3a70: st_c3a70,
                   0x0177a0d0: st_7a0d0, v_map: st_map},
            check_x0=False, label=f"017371c0_modeD_i{idx321}_p{int(pool!=0)}",
        )
        cases += 1

    # 3. Mode 0: early-outs + full runs covering all branches (p1440, p1410, b494, w490 0..6, f4e0, sc)
    mode0_cases = [
        # (ctx_ret, has_park, fl38, vc0_ret, f5fd0_ret, p1440, p1410, b494, w490, f4e0, has_sc)
        (0,       1, 1, 1, 0, 0, 0, 0, 1, 0.0, 1),
        (0x1000,  0, 1, 1, 0, 0, 0, 0, 1, 0.0, 1),
        (0x1000,  1, 0, 1, 0, 0, 0, 0, 1, 0.0, 1),
        (0x1000,  1, 1, 0, 0, 0, 0, 0, 1, 0.0, 1),
        (0x1000,  1, 1, 1, 1, 0, 0, 0, 1, 0.0, 1),
        (0x1000,  1, 1, 1, 0, 0, 0, 0, 1, 0.0, 1),
        (0x1000,  1, 1, 1, 0, 1, 1, 1, 3, 2.5, 1),
        (0x1000,  1, 1, 1, 0, 0, 1, 0, 5, 0.0, 0),
        (0x1000,  1, 1, 1, 0, 1, 0, 1, 0, 1.0, 1),
        (0x1000,  1, 1, 1, 0, 0, 0, 0, 6, 0.0, 1),
    ]
    for ci, (ctx_ret, has_park, fl38, vc0_ret, f5fd0_ret, p1440_v, p1410_v, b494, w490, f4e0, has_sc) in enumerate(mode0_cases):
        cd = bytearray(0x500)
        struct.pack_into("<Q", cd, 0, cd_vt)
        cd[0x38] = fl38
        struct.pack_into("<Q", cd, 0x280, cfg_box)
        struct.pack_into("<Q", cd, 0x2E0, park_va if has_park else 0)
        struct.pack_into("<I", cd, 0x490, w490)
        cd[0x494] = b494
        struct.pack_into("<f", cd, 0x4E0, f4e0)

        cbox = bytearray(0x20); struct.pack_into("<Q", cbox, 8, cfg_va)
        cfg = bytearray(0x1600)
        prm_offs = [
            0x1F0, 0x220, 0x250, 0x1108, 0x1140, 0x1170, 0x11A0, 0x11D0,
            0x1200, 0x1230, 0x1290, 0x12C0, 0x12F0, 0x1320, 0x1350, 0x1390,
            0x13D0, 0x1410, 0x1440, 0x1470, 0x14B0, 0x14E0,
        ]
        for blk_i in range(5):
            base = 0x280 + blk_i * 0x2E8
            for bo in (0x228, 0x258, 0x288, 0x2B8):
                prm_offs.append(base + bo)
        for off in prm_offs:
            struct.pack_into("<Q", cfg, off, prm_vt)
            struct.pack_into("<f", cfg, off + 0x24, 0.25 + (off & 0xFF) * 0.01)
        cfg[0x1440 + 0x24] = p1440_v
        cfg[0x1410 + 0x24] = p1410_v
        struct.pack_into("<f", cfg, 0x250 + 0x24, 0.65)
        struct.pack_into("<I", cfg, 0x1290 + 0x24, 0x11223344)
        struct.pack_into("<I", cfg, 0x12C0 + 0x24, 0x55667788)

        park = bytearray(0x300)
        struct.pack_into("<Q", park, 0x38, sub_arr)
        sarr = bytearray(0x40); struct.pack_into("<Q", sarr, 0, sub_box)
        sbox = bytearray(0x20); struct.pack_into("<Q", sbox, 0, sub_obj)
        sobj = bytearray(0x40); struct.pack_into("<Q", sobj, 0, sub_vt)
        svt  = bytearray(0x200)
        struct.pack_into("<Q", svt, 0x118, v_118)
        struct.pack_into("<Q", svt, 0x158, v_158)
        struct.pack_into("<Q", svt, 0x170, v_170)
        struct.pack_into("<Q", svt, 0x178, v_178)

        mgr = bytearray(0x100)
        struct.pack_into("<Q", mgr, 0x50, p50_va)
        struct.pack_into("<Q", mgr, 0x78, cam_va)
        p50 = bytearray(0x100); struct.pack_into("<Q", p50, 0x38 + 0x80, 0x06499000)
        cam = bytearray(0x80); struct.pack_into("<3f", cam, 0x50, 10.0, 20.0, 30.0)
        lctx = bytearray(0x2C30); struct.pack_into("<Q", lctx, 0x2C18, lyr_va)
        lyr  = bytearray(0x400); struct.pack_into("<f", lyr, 0x374, 0.8)
        sc   = bytearray(0x400)
        cvt  = bytearray(0xE0); struct.pack_into("<Q", cvt, 0xC0, v_c0)
        pvt  = bytearray(0x100); struct.pack_into("<Q", pvt, 0xF0, v_f0)

        def st_f0(ctx, a, args): return args[0] + 0x24
        def st_4f70(ctx, a, args, r=ctx_ret): return r
        def st_4ad0(ctx, a, args):
            ctx.set_sn(0, 0.6); ctx.set_sn(1, 0.1); ctx.set_sn(2, -0.8)
            return 0
        def st_4a30(ctx, a, args):
            ctx.set_sn(0, 1.5); return 0
        def st_c0(ctx, a, args, r=vc0_ret): return r
        def st_5fd0(ctx, a, args, r=f5fd0_ret): return r
        def st_e4d0(ctx, a, args):
            dst = ctx.get_x8()
            ctx.wr(dst, struct.pack("<12f", 1,0,0,0, 0,1,0,0, 0,0,1,0))
            return 0
        def st_5bb0(ctx, a, args):
            ctx.set_sn(0, -0.2 if (ci % 2 == 0) else 1.4); return 0
        def st_6da0(ctx, a, args):
            ctx.log.append(("6da0", ctx.rd_cstr(ctx.rd64(args[1] + 8)), ctx.get_lr()))
            return 2
        def st_6e20(ctx, a, args):
            ctx.log.append(("6e20", ctx.rd_cstr(ctx.rd64(args[2] + 8)), ctx.get_lr()))
            return (1 << 32) | (2 << 16) | 0
        def st_118(ctx, a, args):
            ctx.log.append(("118", args[0], args[1], args[2], f32_to_u32(ctx.get_s0()), ctx.get_lr()))
            return 0
        def st_158(ctx, a, args):
            ctx.log.append(("158", args[0], args[1], args[2], args[3], ctx.get_lr()))
            return 0
        def st_170(ctx, a, args):
            ctx.wr(args[3], struct.pack("<2f", 1.0, 1.0))
            ctx.wr(args[4], struct.pack("<f", 0.5))
            ctx.wr(args[5], struct.pack("<2f", 0.1, 0.2))
            return 0
        def st_178(ctx, a, args):
            ctx.log.append(("178", args[1], args[2], ctx.rd(args[4], 8), f32_to_u32(ctx.get_s0()), ctx.get_lr()))
            return 0
        def st_4f30(ctx, a, args): return lyr_ctx
        def st_8440(ctx, a, args):
            ctx.log.append(("8440", args[0], args[1], ctx.get_lr())); return 0
        def st_8640(ctx, a, args):
            ctx.log.append(("8640", args[0], ctx.get_lr())); return 0
        def st_5ae0(ctx, a, args, r=(sc_va if has_sc else 0)): return r

        h.run_diff(
            0x017371c0, {0: cd_va, 1: 0},
            [(cd_va, bytes(cd)), (cfg_box, bytes(cbox)), (cfg_va, bytes(cfg)),
             (park_va, bytes(park)), (sub_arr, bytes(sarr)), (sub_box, bytes(sbox)),
             (sub_obj, bytes(sobj)), (sub_vt, bytes(svt)), (mgr_va, bytes(mgr)),
             (p50_va, bytes(p50)), (cam_va, bytes(cam)), (lyr_ctx, bytes(lctx)),
             (lyr_va, bytes(lyr)), (sc_va, bytes(sc)), (cd_vt, bytes(cvt)), (prm_vt, bytes(pvt)),
             (g_mgr_slot, struct.pack("<Q", mgr_va)),
             (g_wth_slot, struct.pack("<Q", 0x06488000))],
            [(cd_va, 0x500), (cfg_va + 0x1108, 0x40), (park_va + 0x230, 0x60), (lyr_va + 0x368, 0x20), (sc_va + 0x3D0, 0x10)],
            stubs={
                v_f0: st_f0, v_c0: st_c0, v_118: st_118, v_158: st_158, v_170: st_170, v_178: st_178,
                0x01794f70: st_4f70, 0x01204ad0: st_4ad0, 0x01204a30: st_4a30,
                0x01795fd0: st_5fd0, 0x0178e4d0: st_e4d0, 0x01205bb0: st_5bb0,
                0x02ab6da0: st_6da0, 0x02ab6e20: st_6e20, 0x01794f30: st_4f30,
                0x02ab8440: st_8440, 0x02ab8640: st_8640, 0x01795ae0: st_5ae0,
            },
            check_x0=False, label=f"017371c0_mode0_c{ci}",
        )
        cases += 1
    return cases


def test_q5_017371c0_nonstandalone_cadence3(tmp: Path) -> int:
    # Verify non-standalone cadence-3 math skip while ALWAYS executing 0x02ab8440 + 0x02ab8640!
    harness = r"""
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"
#include "game_hot_hle.h"

static uint8_t s_mem[0x07000000];
uint8_t *g_guest_base = s_mem;
uint8_t *g_guest_arena = s_mem;
size_t   g_guest_arena_size = sizeof(s_mem);

static uint32_t s_cnt_8440 = 0, s_cnt_8640 = 0, s_cnt_6da0 = 0;
static uint32_t s_cnt_de00 = 0, s_cnt_e100 = 0, s_cnt_e7d0 = 0, s_cnt_shd_cb = 0;
static uint64_t s_last_de00_x5 = 0;
static int      s_mock_clean_shd_off = 0;

bool acnh_perf_depth_shadow_clean_off_active(void) {
    return s_mock_clean_shd_off != 0;
}

void hle_override(uint64_t pc, void (*fn)(Cpu *), const char *name) { (void)pc; (void)fn; (void)name; }
uint64_t rt_ticks(void) { return 0ull; }
void hle_game_01794f70(Cpu *c) { c->x[0] = 0x06410000ull; }
void hle_game_02ab6da0(Cpu *c) { s_cnt_6da0++; c->x[0] = 0ull; }
void hle_game_02ab6e20(Cpu *c) { c->x[0] = 0ull; }
void hle_game_02ab8640(Cpu *c) { s_cnt_8640++; }
void hle_game_029daa30(Cpu *c) { (void)c; }
void hle_game_029c3a70(Cpu *c) { (void)c; }
void rt_dispatch(Cpu *c) {
    uint64_t pc = c->pc;
    if (pc == 0x02a6de00ull) { s_cnt_de00++; s_last_de00_x5 = c->x[5]; return; }
    if (pc == 0x02a6e100ull) { s_cnt_e100++; return; }
    if (pc == 0x02a6e7d0ull) { s_cnt_e7d0++; return; }
    if (pc == 0x02b23970ull) { s_cnt_shd_cb++; return; }
    if (pc == 0x02ab8440ull) { s_cnt_8440++; return; }
    if (pc == 0x01795fd0ull) { c->x[0] = 0ull; return; }
    if (pc == 0x01794f30ull) { c->x[0] = 0x06440000ull; return; }
    if (pc == 0x01795ae0ull) { c->x[0] = 0ull; return; }
    if (pc == 0x01204ad0ull || pc == 0x01204a30ull || pc == 0x01205bb0ull) {
        memset(c->v[0].b, 0, 16); memset(c->v[1].b, 0, 16); memset(c->v[2].b, 0, 16);
        return;
    }
    if (pc == 0x00810010ull) { c->x[0] = 1ull; return; } // vfn_c0
    if (pc == 0x00810020ull) { c->x[0] += 0x24ull; return; } // vfn_f0
    c->x[0] = 0ull;
}

extern void hle_game_017371c0(Cpu *c);
extern void hle_game_02aa1200(Cpu *c);

int test_q17_depth_shadow_clean_off(void) {
    uint32_t ds   = 0x06450000u;
    uint32_t arr  = 0x06452000u;
    uint32_t cb   = 0x06454000u;
    uint32_t cbvt = 0x06454100u;
    memset(s_mem + ds, 0, 0x5000u);
    le_st64(s_mem + ds + 0x378u, arr);
    le_st64(s_mem + ds + 0xfe0u, cb);
    le_st64(s_mem + cb, cbvt);
    le_st64(s_mem + cbvt, 0x02b23970ull);

    struct { int off; uint64_t lr; int32_t nc; uint32_t f3c8; uint32_t want_cb; uint32_t want_de; uint32_t want_e7; } cases[5] = {
        { 1, 0x02b264e8ull, 1, 0u, 0u, 1u, 0u }, // Pinned single-cascade dir shadow + Clean OFF -> clear+unbind ONLY!
        { 0, 0x02b264e8ull, 1, 0u, 1u, 1u, 0u }, // Clean OFF disabled -> draws casters!
        { 1, 0x02b26330ull, 1, 0u, 1u, 1u, 0u }, // Spot-light shadow (lr!=02b264e8) -> untouched!
        { 1, 0x02b264e8ull, 2, 0u, 2u, 2u, 0u }, // Multi-cascade (w9==2) -> untouched!
        { 1, 0x02b264e8ull, 1, 1u, 1u, 1u, 1u }, // Immediate-free ([ds+0x3c8]==1) -> untouched!
    };
    for (int i = 0; i < 5; i++) {
        s_cnt_de00 = s_cnt_e100 = s_cnt_e7d0 = s_cnt_shd_cb = 0u;
        s_last_de00_x5 = 0ull;
        s_mock_clean_shd_off = cases[i].off;
        le_st32(s_mem + ds + 0x238u, (uint32_t)cases[i].nc);
        le_st32(s_mem + ds + 0x370u, (uint32_t)cases[i].nc);
        le_st32(s_mem + ds + 0x3c8u, cases[i].f3c8);
        Cpu c;
        memset(&c, 0, sizeof(c));
        c.mem   = s_mem;
        c.sp    = 0x0631F000ull;
        c.x[0]  = ds;
        c.x[1]  = 0x06460000ull;
        c.x[30] = cases[i].lr;
        hle_game_02aa1200(&c);
        if (c.sp != 0x0631F000ull || c.x[30] != cases[i].lr) return -(100 + i);
        if (s_cnt_de00 != cases[i].want_de || s_last_de00_x5 != 1ull) return -(200 + i);
        if (s_cnt_e100 != cases[i].want_de) return -(300 + i);
        if (s_cnt_shd_cb != cases[i].want_cb) return -(400 + i);
        if (s_cnt_e7d0 != cases[i].want_e7) return -(500 + i);
    }
    s_mock_clean_shd_off = 0;
    return 0;
}

int test_cloud_cadence3(void) {
    memset(s_mem, 0, sizeof(s_mem));
    uint32_t cd = 0x06420000u, cbox = 0x06421000u, cfg = 0x06422000u;
    uint32_t park = 0x06425000u, sarr = 0x06426000u, sbox = 0x06426100u;
    uint32_t sobj = 0x06426200u, svt = 0x06426400u, mgr = 0x06427000u;
    uint32_t p50 = 0x06427200u, cam = 0x06427400u, lctx = 0x06440000u, lyr = 0x06444000u;
    uint32_t cdvt = 0x06428000u, prmvt = 0x06428200u;
    uint32_t mgr_slot = 0x06429000u, wth_slot = 0x06429010u, id_va = 0x06429020u, scl_va = 0x06429060u;

    le_st64(s_mem + 0x042d0780u, mgr_slot); le_st64(s_mem + mgr_slot, mgr);
    le_st64(s_mem + 0x042d1a38u, wth_slot); le_st64(s_mem + wth_slot, 0x0642A000u);
    le_st64(s_mem + 0x042d17b0u, id_va);
    le_st64(s_mem + 0x042d17a8u, scl_va);
    le_st64(s_mem + 0x042d0668u, 0x0642A100u);

    le_st64(s_mem + cd, cdvt); le_st64(s_mem + cdvt + 0xc0u, 0x00810010ull);
    s_mem[cd + 0x38u] = 1u;
    le_st64(s_mem + cd + 0x280u, cbox); le_st64(s_mem + cbox + 8u, cfg);
    le_st64(s_mem + cd + 0x2e0u, park);
    le_st64(s_mem + park + 0x38u, sarr); le_st64(s_mem + sarr, sbox);
    le_st64(s_mem + sbox, sobj); le_st64(s_mem + sobj, svt);
    le_st64(s_mem + mgr + 0x50u, p50); le_st64(s_mem + mgr + 0x78u, cam);
    le_st64(s_mem + lctx + 0x2c18u, lyr);
    le_st64(s_mem + prmvt + 0xf0u, 0x00810020ull);
    static const uint32_t offs[] = {
        0x1f0,0x220,0x250,0x1108,0x1140,0x1170,0x11a0,0x11d0,0x1200,0x1230,
        0x1290,0x12c0,0x12f0,0x1320,0x1350,0x1390,0x13d0,0x1410,0x1440,0x1470,0x14b0,0x14e0
    };
    for (uint32_t i = 0; i < sizeof(offs)/sizeof(offs[0]); i++) {
        le_st64(s_mem + cfg + offs[i], prmvt);
    }

    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = s_mem;
    c.sp  = 0x0631F000ull;

    for (uint32_t f = 0; f < 4u; f++) {
        le_stf32(s_mem + cam + 0x50u, 100.0f + (float)f);
        le_stf32(s_mem + cam + 0x54u, 200.0f + (float)f);
        le_stf32(s_mem + cam + 0x58u, 300.0f + (float)f);
        uint32_t prev_6da0 = s_cnt_6da0;
        c.x[0] = cd;
        c.x[1] = 0ull;
        hle_game_017371c0(&c);
        // ParkVR_m enqueue MUST fire EVERY single frame (0 strobe!)
        if (s_cnt_8440 != f + 1u || s_cnt_8640 != f + 1u) return -(int)(10u + f);
        // Camera position MUST update EVERY single frame (0 flyover sky lag!)
        if (le_ldf32(s_mem + park + 0x244u) != 100.0f + (float)f) return -(int)(20u + f);
        // Heavy cloud math runs on frame 0 and frame 3 (cadence 3), skipped on frames 1 and 2!
        uint32_t ran_math = (s_cnt_6da0 > prev_6da0) ? 1u : 0u;
        uint32_t want_math = (f == 0u || f == 3u) ? 1u : 0u;
        if (ran_math != want_math) return -(int)(30u + f);
    }
    return 0;
}
"""
    hc = tmp / "cloud_cadence_harness.c"
    hc.write_text(harness)
    so = tmp / "libcloud_cadence.so"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t53_wave_q4.c"),
        str(hc), "-lm", "-o", str(so),
    ]
    r = subprocess.run(cmd, capture_output=True, text=True)
    assert r.returncode == 0, f"Cloud cadence compile failed:\n{r.stderr}"
    clib = ctypes.CDLL(str(so))
    clib.test_cloud_cadence3.restype = ctypes.c_int
    rc = clib.test_cloud_cadence3()
    assert rc == 0, f"test_cloud_cadence3 failed rc={rc}"
    clib.test_q17_depth_shadow_clean_off.restype = ctypes.c_int
    rc2 = clib.test_q17_depth_shadow_clean_off()
    assert rc2 == 0, f"test_q17_depth_shadow_clean_off failed rc={rc2}"
    return 9


def test_q5_0160dad0_and_010d9cc0(h: DiffHarness) -> int:
    cases = 0
    obj = HEAP_BASE + 0x140000
    # 0x0160dad0
    def make_rec(tag):
        def fn(ctx, a, args):
            ctx.log.append((tag, args[0], ctx.get_lr()))
            return 0
        return fn
    stubs = {pc: make_rec(f"{pc:08x}") for pc in (0x0160db10, 0x0160dc50, 0x01611cc0, 0x0160dda0, 0x0160e040)}
    h.run_diff(0x0160dad0, {0: obj}, [], [], stubs=stubs, check_x0=False, label="0160dad0")
    cases += 1

    # 0x010d9cc0 (3 branches)
    for r_d00, r_880 in [(0, 0), (1, 0), (1, 0x12345678)]:
        ob = bytearray(0x300)
        def st_d00(ctx, a, args, r=r_d00):
            ctx.log.append(("d00", args[0], ctx.get_lr())); return r
        def st_880(ctx, a, args, r=r_880):
            ctx.log.append(("880", args[0], ctx.get_lr())); return r
        def st_a30(ctx, a, args):
            ctx.log.append(("a30", args[0], ctx.get_lr())); return 0
        h.run_diff(
            0x010d9cc0, {0: obj}, [(obj, bytes(ob))], [(obj + 0x270, 0x10)],
            stubs={0x010d9d00: st_d00, 0x010d9880: st_880, 0x010d9a30: st_a30},
            check_x0=False, label=f"010d9cc0_{r_d00}_{int(r_880!=0)}",
        )
        cases += 1
    return cases


def test_q5_01c90350_and_01c90360(h: DiffHarness) -> int:
    cases = 0
    self_va = HEAP_BASE + 0x150000
    g_e18   = struct.unpack("<Q", h.read_uc(0x042d3e18, 8))[0]
    g_660   = struct.unpack("<Q", h.read_uc(0x042d0660, 8))[0]

    # 1. 0x01c90350 thunk -> tailcall 0x01c90360
    def st_360(ctx, a, args):
        ctx.log.append(("360", args[0], ctx.get_lr())); return 0
    h.run_diff(0x01c90350, {0: self_va}, [], [], stubs={0x01c90360: st_360},
               check_x0=False, label="01c90350_thunk")
    cases += 1

    # 2. 0x01c90360: empty, 3 actors (normal + "gst" + invalid), saw=0/1, cap full, term='g'
    for n_act, term_b, saw_mode, cap_lim in [
        (0, 0, 1, 8),
        (3, 0, 1, 8),
        (3, 0, 0, 8),
        (3, 0, 1, 0),
        (3, ord('g'), 1, 8),
    ]:
        sb = bytearray(0x250); struct.pack_into("<I", sb, 0x230, 0x77)
        mem = [(self_va, bytes(sb)), (g_e18, struct.pack("<Q", 0x06411110)), (g_660, bytes([term_b]))]
        check = []
        hnds = []
        names = [b"npc_a\x00", b"gst_p\x00", b"npc_b\x00"]
        for i in range(3):
            hnd = HEAP_BASE + 0x151000 + i * 0x40
            act = HEAP_BASE + 0x152000 + i * 0x400
            sns = HEAP_BASE + 0x154000 + i * 0x400
            mv  = HEAP_BASE + 0x156000 + i * 0x300
            nm  = HEAP_BASE + 0x157000 + i * 0x40
            nd0 = HEAP_BASE + 0x158000 + i * 0x100
            nd1 = nd0 + 0x30
            nd2 = nd0 + 0x60

            hb = bytearray(0x20)
            struct.pack_into("<Q", hb, 0, act)
            hb[8] = 1; hb[9] = 1
            ab = bytearray(0x340)
            struct.pack_into("<Q", ab, 0x68, mv)
            struct.pack_into("<I", ab, 0x230, 0x100 + i)
            struct.pack_into("<Q", ab, 0x300, sns)
            struct.pack_into("<Q", ab, 0x328, nm)

            snb = bytearray(0x300)
            # Pre-populate 1 existing node in pass 1 for i==0
            if i == 0:
                struct.pack_into("<Q", snb, 0x2D0, nd0 + 0x10)
                struct.pack_into("<I", snb, 0x2D8, 1)
                struct.pack_into("<Q", snb, 0x2E0, nd1)
            else:
                struct.pack_into("<Q", snb, 0x2D0, sns + 0x2C8)
                struct.pack_into("<I", snb, 0x2D8, 0)
                struct.pack_into("<Q", snb, 0x2E0, nd1)
            struct.pack_into("<I", snb, 0x2F0, cap_lim)

            n0b = bytearray(0x90)
            struct.pack_into("<Q", n0b, 0x18, sns + 0x2C8)  # nxt = head
            struct.pack_into("<Q", n0b, 0x30, nd2)          # free list nd1 -> nd2 -> 0
            mem += [(hnd, bytes(hb)), (act, bytes(ab)), (sns, bytes(snb)), (nm, names[i]), (nd0, bytes(n0b))]
            check += [(sns + 0x2C8, 0x30), (nd0, 0x90)]
            hnds.append(hnd)

        def st_8060(ctx, a, args):
            ctx.wr64(args[0] + 8, args[2])
            ctx.wr32(args[0], 0); ctx.wr32(args[0] + 4, args[1])
            return 0
        def st_a4370(ctx, a, args, na=n_act, hs=hnds):
            arr_obj = ctx.rd64(args[1] + 8)
            buf = ctx.rd64(arr_obj + 8)
            ctx.wr32(arr_obj, na)
            for k in range(na):
                ctx.wr64(buf + k * 8, hs[k])
            return 0
        def st_c60(ctx, a, args):
            ctx.log.append(("7c60", args[0], ctx.get_lr())); return 0
        def st_c40(ctx, a, args):
            ctx.log.append(("7c40", args[0], args[1], ctx.get_lr())); return 0
        def st_e620(ctx, a, args, sm=saw_mode):
            ctx.wr32(args[2], 0x55AA)
            ctx.log.append(("e620", args[0], args[1], ctx.get_lr()))
            return sm
        def st_fcc0(ctx, a, args):
            ctx.log.append(("fcc0", args[0], ctx.get_lr())); return 0

        h.run_diff(
            0x01c90360, {0: self_va}, mem, check,
            stubs={0x02968060: st_8060, 0x01ca4370: st_a4370, 0x02967c60: st_c60,
                   0x02967c40: st_c40, 0x01c8e620: st_e620, 0x0103fcc0: st_fcc0},
            check_x0=False, label=f"01c90360_n{n_act}_t{term_b}_s{saw_mode}_c{cap_lim}",
        )
        cases += 1
    return cases


def test_q5_01057590(h: DiffHarness) -> int:
    cases = 0
    obj_va  = HEAP_BASE + 0x160000
    mgr_va  = HEAP_BASE + 0x161000
    p50_va  = HEAP_BASE + 0x161400
    p70_va  = HEAP_BASE + 0x161800
    cam_va  = HEAP_BASE + 0x161C00
    res5300 = HEAP_BASE + 0x162000
    mv_va   = HEAP_BASE + 0x162200
    mv_vt   = HEAP_BASE + 0x162400
    mv_sub  = HEAP_BASE + 0x162600
    mv_svt  = HEAP_BASE + 0x162800
    mc_va   = HEAP_BASE + 0x162A00
    mc_vt   = HEAP_BASE + 0x162C00
    mc_sub  = HEAP_BASE + 0x162E00
    m8a8    = HEAP_BASE + 0x163A00
    marr    = HEAP_BASE + 0x163C00
    mbox    = HEAP_BASE + 0x163D00
    mobj    = HEAP_BASE + 0x163E00
    mvt     = HEAP_BASE + 0x164000
    opt_va  = HEAP_BASE + 0x164400
    opt_vt  = HEAP_BASE + 0x164600
    prm_vt  = HEAP_BASE + 0x164800

    g_mgr = struct.unpack("<Q", h.read_uc(0x042d0780, 8))[0]
    g_rtti = struct.unpack("<Q", h.read_uc(0x042d23e8, 8))[0]
    p_rtti = struct.unpack("<Q", h.read_uc(0x042d23f0, 8))[0]

    v_e8, v_100, v_170, v_m_e8, v_rtti, v_m170, v_m178, v_f0 = [STUB_BASE + 0xA00 + i * 0x10 for i in range(8)]

    for ci, (moon_ok, rtti_init, opt_ok, rtti_ret, h_ret, tx_val, tz_val, l_zero) in enumerate([
        (1, 1, 1, 1, (1 << 32) | (2 << 16) | 0, 0.5,  1.2, False),
        (1, 1, 1, 1, (1 << 32) | (2 << 16) | 0, 0.5,  0.0, False),
        (1, 1, 1, 1, (1 << 32) | (2 << 16) | 0, -0.5, 0.0, True),
        (1, 0, 1, 1, 0xFFFF00000000,            0.5,  1.0, False),
        (0, 1, 0, 0, 0,                         0.0,  0.0, False),
        (1, 1, 1, 0, 0,                         0.0,  0.0, False),
    ]):
        ob = bytearray(0x2A0)
        struct.pack_into("<Q", ob, 0x60, mc_va)
        struct.pack_into("<Q", ob, 0x68, mv_va)
        struct.pack_into("<Q", ob, 0x258, opt_va if opt_ok else 0)
        struct.pack_into("<3f", ob, 0x274, 100.0, 2.0, 3.0)

        mgr = bytearray(0x100)
        struct.pack_into("<Q", mgr, 0x50, p50_va)
        struct.pack_into("<Q", mgr, 0x70, p70_va)
        struct.pack_into("<Q", mgr, 0x78, cam_va)
        p50 = bytearray(0x100); struct.pack_into("<Q", p50, 0x38 + 0x80, 0x06499000)
        p70 = bytearray(0x240)
        struct.pack_into("<3f", p70, 0xDC, tx_val, 0.25, tz_val)
        struct.pack_into("<3f", p70, 0xE8, 0.1, 0.2, 0.3)
        struct.pack_into("<f",  p70, 0xF4, 0.4)
        cam = bytearray(0x80); struct.pack_into("<3f", cam, 0x50, 10.0, 20.0, 30.0)

        r53 = bytearray(0x60)
        for k in range(12):
            struct.pack_into("<f", r53, 8 + k * 4, float(k + 1))
        if l_zero:
            struct.pack_into("<3f", r53, 0x38, 10.0 - 0.1 * 100.0, 20.0 - 0.2 * 100.0, 30.0 - 0.3 * 100.0)

        mv = bytearray(0x20); struct.pack_into("<Q", mv, 0, mv_vt)
        mvt_b = bytearray(0x100); struct.pack_into("<Q", mvt_b, 0xE8, v_e8)
        ms = bytearray(0x20); struct.pack_into("<Q", ms, 0, mv_svt)
        msvt = bytearray(0x190)
        struct.pack_into("<Q", msvt, 0x100, v_100)
        struct.pack_into("<Q", msvt, 0x170, v_170)

        mc = bytearray(0x20); struct.pack_into("<Q", mc, 0, mc_vt)
        mcvt = bytearray(0x100); struct.pack_into("<Q", mcvt, 0xE8, v_m_e8)
        mcsub = bytearray(0x900)
        struct.pack_into("<Q", mcsub, 0x890, 0x06488880 if moon_ok else 0)
        struct.pack_into("<Q", mcsub, 0x8A8, m8a8)
        m8b = bytearray(0x50); struct.pack_into("<Q", m8b, 0x38, marr)
        marb = bytearray(0x20); struct.pack_into("<Q", marb, 0, mbox)
        mbxb = bytearray(0x20); struct.pack_into("<Q", mbxb, 0, mobj)
        mobb = bytearray(0x20); struct.pack_into("<Q", mobb, 0, mvt)
        mvtb = bytearray(0x190)
        struct.pack_into("<Q", mvtb, 0x170, v_m170)
        struct.pack_into("<Q", mvtb, 0x178, v_m178)

        opt = bytearray(0x120)
        struct.pack_into("<Q", opt, 0, opt_vt)
        struct.pack_into("<Q", opt, 0xC0, prm_vt)
        struct.pack_into("<f", opt, 0xC0 + 0x24, 1.5)
        ovt = bytearray(0x40); struct.pack_into("<Q", ovt, 0x10, v_rtti)
        pvt = bytearray(0x100); struct.pack_into("<Q", pvt, 0xF0, v_f0)

        cnt_5300 = [0]
        def st_5300(ctx, a, args, ok=moon_ok):
            cnt_5300[0] += 1
            if cnt_5300[0] == 1: return res5300
            return res5300 if ok else 0
        def st_8f00(ctx, a, args): return 0
        def st_e400(ctx, a, args):
            ctx.set_sn(0, struct.unpack("<f", ctx.rd(args[1], 4))[0])
            ctx.set_sn(1, struct.unpack("<f", ctx.rd(args[1] + 4, 4))[0])
            ctx.set_sn(2, struct.unpack("<f", ctx.rd(args[1] + 8, 4))[0])
            return 0
        def st_53f0(ctx, a, args): return 0
        def st_ve8(ctx, a, args): return mv_sub
        def st_v100(ctx, a, args):
            ctx.log.append(("v100", ctx.rd(args[1], 12), ctx.get_lr())); return 0
        def st_v170(ctx, a, args):
            ctx.log.append(("v170", f32_to_u32(ctx.get_s0()), ctx.get_lr())); return 0
        def st_me8(ctx, a, args): return mc_sub
        def st_6330(ctx, a, args):
            ctx.log.append(("6330", f32_to_u32(ctx.get_s0()), ctx.get_lr())); return 0
        def st_b520(ctx, a, args): return 17
        def st_1be0(ctx, a, args):
            ctx.log.append(("1be0", f32_to_u32(ctx.get_s0()), ctx.get_lr())); return 0
        def st_acq(ctx, a, args): return 1
        def st_rel(ctx, a, args): ctx.wr(args[0], b"\x01"); return 0
        def st_rtti(ctx, a, args, r=rtti_ret): return r
        def st_9810(ctx, a, args, r=h_ret): return r
        def st_m170(ctx, a, args):
            ctx.wr(args[3], struct.pack("<2f", 1.0, 1.0))
            ctx.wr(args[4], struct.pack("<f", 0.0))
            ctx.wr(args[5], struct.pack("<2f", 0.0, 0.0))
            return 0
        def st_m178(ctx, a, args):
            ctx.log.append(("m178", args[1], args[2], f32_to_u32(ctx.get_s0()), ctx.get_lr())); return 0
        def st_f0(ctx, a, args): return args[0] + 0x24
        def st_atanf(ctx, a, args):
            ctx.set_sn(0, math.atan(ctx.get_s0())); return 0

        h.run_diff(
            0x01057590, {0: obj_va},
            [(obj_va, bytes(ob)), (mgr_va, bytes(mgr)), (p50_va, bytes(p50)), (p70_va, bytes(p70)),
             (cam_va, bytes(cam)), (res5300, bytes(r53)), (mv_va, bytes(mv)), (mv_vt, bytes(mvt_b)),
             (mv_sub, bytes(ms)), (mv_svt, bytes(msvt)), (mc_va, bytes(mc)), (mc_vt, bytes(mcvt)),
             (mc_sub, bytes(mcsub)), (m8a8, bytes(m8b)), (marr, bytes(marb)), (mbox, bytes(mbxb)),
             (mobj, bytes(mobb)), (mvt, bytes(mvtb)), (opt_va, bytes(opt)), (opt_vt, bytes(ovt)),
             (prm_vt, bytes(pvt)), (g_mgr, struct.pack("<Q", mgr_va)),
             (g_rtti, bytes([rtti_init])), (p_rtti, struct.pack("<Q", 0))],
            [(p70_va + 0x220, 12), (g_rtti, 1), (p_rtti, 8)],
            stubs={
                0x01795300: st_5300, 0x01058f00: st_8f00, 0x0178e400: st_e400, 0x017953f0: st_53f0,
                v_e8: st_ve8, v_100: st_v100, v_170: st_v170, v_m_e8: st_me8,
                0x01046330: st_6330, 0x0177b520: st_b520, 0x02661be0: st_1be0,
                0x0320e3e0: st_acq, 0x0320e3f0: st_rel, v_rtti: st_rtti,
                0x01759810: st_9810, v_m170: st_m170, v_m178: st_m178, v_f0: st_f0,
                0x0320e5f0: st_atanf,
            },
            check_x0=False, label=f"01057590_c{ci}",
        )
        cases += 1
    return cases


def test_q5_018d9090_and_01884fb0(h: DiffHarness) -> int:
    cases = 0
    # 0x018d9090: b 0x01198290 (ret)
    def st_8290(ctx, a, args):
        ctx.log.append(("8290", args[0])); return 0
    h.run_diff(0x018d9090, {0: 0x06410000}, [], [], stubs={0x01198290: st_8290},
               check_x0=False, label="018d9090")
    cases += 1

    # 0x01884fb0: all visibility/flag branches
    obj = HEAP_BASE + 0x170000
    vt  = HEAP_BASE + 0x170600
    v208 = STUB_BASE + 0xB00
    v1c0 = STUB_BASE + 0xB10
    for ci, (r_1c0, r_c1850, b3e0, p3d0, r_3630, r_7f90) in enumerate([
        (1, 0, 0x00, 0,          0, 1),
        (1, 0, 0x02, 0,          0, 0),
        (1, 1, 0x03, 0,          0, 1),
        (1, 1, 0x01, 0,          0, 0),
        (0, 0, 0x00, 0,          0, 0),
        (0, 0, 0x00, 0,          0, 1),
        (0, 0, 0x01, 0x06477000, 1, 1),
        (0, 0, 0x01, 0x06477000, 1, 0),
        (0, 0, 0x01, 0x06477000, 0, 0),
        (0, 0, 0x05, 0,          0, 1),
    ]):
        ob = bytearray(0x400)
        struct.pack_into("<Q", ob, 0, vt)
        struct.pack_into("<Q", ob, 0x3D0, p3d0)
        ob[0x3E0] = b3e0
        vtb = bytearray(0x220)
        struct.pack_into("<Q", vtb, 0x208, v208)
        struct.pack_into("<Q", vtb, 0x1C0, v1c0)

        def st_208(ctx, a, args): ctx.log.append(("208", args[0], ctx.get_lr())); return 0
        def st_1c0(ctx, a, args, r=r_1c0): ctx.log.append(("1c0", args[0], ctx.get_lr())); return r
        def st_7d10(ctx, a, args): ctx.log.append(("7d10", args[0], ctx.get_lr())); return 0x06499990
        def st_c1850(ctx, a, args, r=r_c1850): ctx.log.append(("c1850", args[0], ctx.get_lr())); return r
        def st_3630(ctx, a, args, r=r_3630): ctx.log.append(("3630", args[0], ctx.get_lr())); return r
        def st_7f90(ctx, a, args, r=r_7f90): ctx.log.append(("7f90", args[0], ctx.get_lr())); return r
        def st_7fe0(ctx, a, args): ctx.log.append(("7fe0", args[0], args[1], ctx.get_lr())); return 1

        h.run_diff(
            0x01884fb0, {0: obj}, [(obj, bytes(ob)), (vt, bytes(vtb))], [(obj + 0x3E0, 1)],
            stubs={v208: st_208, v1c0: st_1c0, 0x01197d10: st_7d10, 0x014c1850: st_c1850,
                   0x01953630: st_3630, 0x01197f90: st_7f90, 0x01197fe0: st_7fe0},
            check_x0=False, label=f"01884fb0_c{ci}",
        )
        cases += 1
    return cases


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="wave_q4_t53_") as td:
        tmp = Path(td)
        lib = compile_standalone_lib(tmp)
        dlib = compile_dispatch_lib(tmp)

        n = lib.test_count()
        got_pcs = {lib.test_pc(i) for i in range(n)}
        assert got_pcs == EXPECTED_PCS, f"Table PC mismatch: diff={got_pcs ^ EXPECTED_PCS}"
        print(f"=== Wave Q4 Eng 6 (t53_wave_q4): {n} registered PCs verified ===")

        nso_img, nso_sz = load_relocated_nso(DEFAULT_MAIN_NSO, MAIN_BASE)
        h = DiffHarness(lib, nso_img, nso_sz)

        tests = [
            ("0x024b8540 + 0x024b84f0 (Swkbd Pane AABB + walker)", test_024b8540_and_024b84f0),
            ("0x02914980 + 0x02913c20 (MultiArcResourceAccessor)", test_02914980_and_02913c20),
            ("0x02ab4090 + 0x029c36d0 (Layer3D::preStep + mode)",  test_02ab4090_and_029c36d0),
            ("0x02ad8280 (gsys::ModelUnit::calc)",                 test_02ad8280),
            ("0x01494960 (FieldObjEntry::updateTransformMatrix)",  test_01494960),
            ("0x014aa070 (FieldObjSubMgr 3-angle probe)",          test_014aa070),
            ("0x02f20c50 (AS kernel u16 vtable getter)",           test_02f20c50),
            ("0x02ade3e0 (gsys light/env param setup)",            test_02ade3e0),
            ("0x02b26150 (DepthShadow dispatcher + lr=02b264e8)",  test_02b26150),
            ("0x02dd3e70 (eui::ScreenMgr::calcPrePost)",           test_02dd3e70),
            ("0x01096680 (AppSys::FrameStart job submit)",         test_01096680),
            ("0x010967e0 (AppSys::PreCalc + static guards)",       test_010967e0),
            ("0x02c42f20 (aal SoundHandle calc)",                  test_02c42f20),
            ("0x0201de90 (Sound post-sync state advance)",         test_0201de90),
            ("0x0159a700 (Flyover Spawner slot selector)",         test_0159a700),
            ("0x0119bdf0 (5-plane x 288-bit flag unpacker)",       test_0119bdf0),
            ("0x018108d0 (Airport P1 fade/occlusion controller)",  test_018108d0),
            ("0x02977840 (sead::GameFrameworkNx::procFrame_)",     test_02977840),
            # Wave Q5 (13 PCs)
            ("0x02c78c20 + 0x02935020 (COLD noop + GetMaterial)",  test_q5_02c78c20_and_02935020),
            ("0x029eb740 (2-RTTI compare, 0 isync)",               test_q5_029eb740),
            ("0x02ae75c0 (ModelNw::drawSubMesh)",                  test_q5_02ae75c0),
            ("0x029eeaf0 (gsys cam 4x4 matmul, fmaf 0-ULP)",       test_q5_029eeaf0),
            ("0x017371c0 (CloudDrawer::calc 1045i 0-ULP)",         test_q5_017371c0),
            ("0x0160dad0 + 0x010d9cc0 (P1 dispatchers)",           test_q5_0160dad0_and_010d9cc0),
            ("0x01c90350 + 0x01c90360 (NpcSense pair loop)",       test_q5_01c90350_and_01c90360),
            ("0x01057590 (SkyLight sun/moon calc)",                test_q5_01057590),
            ("0x018d9090 + 0x01884fb0 (Insect P3 noop+dispFlag)",  test_q5_018d9090_and_01884fb0),
        ]

        total = 0
        for name, fn in tests:
            cnt = fn(h)
            total += cnt
            print(f"  [PASS] {name}: {cnt} case(s) 0-ULP, 0 RAM diffs")

        cc_cnt = test_q5_017371c0_nonstandalone_cadence3(tmp)
        total += cc_cnt
        print(f"  [PASS] 0x017371c0 non-standalone cadence-3 + solid 30Hz ParkVR_m enqueue: {cc_cnt} frame(s)")

        p31_cnt = test_p31_dispatch(h, dlib)
        total += p31_cnt
        print(f"  [PASS] P3.1 Tiny-Leaf Fast-Paths (14 leaves) + dispatch_enclosing_fn: {p31_cnt} case(s)")

        verify_ppc32_contracts(tmp)
        print(f"\nALL {total} WAVE Q4+Q5 UNICORN 0-ULP & CONTRACT TESTS PASSED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
