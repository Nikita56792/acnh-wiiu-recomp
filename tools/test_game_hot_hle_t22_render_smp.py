#!/usr/bin/env python3
"""Verification suite for Tier-22 (Wave 25) 3-Core Parallel agl::lyr::Renderer
+ Per-RenderStep Fan-Out (runtime/hle/game_hot_hle_t22_render_smp.c):

Part A — Unicorn AArch64 Differential Verification against real ACNH v1.0.0 `main` NSO:
  1. 0x02a27fe0  agl::lyr::RenderDisplay::drawRenderSteps
  2. 0x02a282f0  agl::lyr::RenderDisplay::drawLayer
  3. 0x02b4ced0  gsys::ModelScene::calc
  4. 0x02b4e9a0  gsys::ModelScene::drawPrep

  Verifies bit-identical:
    - Exact sequence of mocked virtual/external calls (PC + arguments)
    - Exact guest memory mutations across all touched structs
    - Strict ABI preservation of ALL callee-saved registers (x19..x29, x30, sp)

Part B — Real 3-Thread Pthread SMP Concurrency & Determinism Stress Suite:
  Compiles runtime/hle/game_hot_hle_t22_render_smp.c WITHOUT GAME_HOT_HLE_STANDALONE
  backed by real POSIX pthreads (pthread_create / pthread_mutex / pthread_cond),
  simulating DisplayListPool's 3 per-core bump arenas (pool + cid*0x28) with strict
  per-core collision detection:
    1. 60-frame 3-core Per-RenderStep Fan-Out stress (4..24 steps, skips, empty DLs)
       -> proves helpers run on cores 1 & 2, 0 arena collisions, 100.00% bit-identical
          display+0xc30 order, sort keys, command payloads, and layer+0xc0 watermark!
    2. Stateful Layer3D (0x02ab4980 G-Buffer/SSAO/PostFX) automatic serial fallback
       -> proves 0x02ab4980 triggers safe serial fallback with zero races.
    3. Bottleneck A + B combined: ModelScene::calc widens Large/Middle/Small queues
       to core_mask=0x7 (when g_t22_render_smp_enable=1 && all_cores=0x7 && workers>=3)
       vs stock {0x6, 0x1, 0x1}; 3 real worker threads concurrently drain 20 frames x
       12 layers through drawLayer -> drawRenderSteps -> verifies 0 core-arena
       collisions and 100.00% bit-identical post-sort GPU DisplayList stream!
    4. Clean shutdown + re-initialization lifecycle stress test.
"""
import os
import ctypes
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
    UC_ARM64_REG_SP, UC_ARM64_REG_PC, UC_ARM64_REG_TPIDRRO_EL0, UC_ARM64_REG_CPACR_EL1,
)

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "recomp"))
from nso import Nso, R_AARCH64_RELATIVE

MAIN_NSO_CANDIDATES = [
    ROOT / "build" / "title" / "content" / "exefs" / "main",
    Path(os.environ.get("ACNH_GAME_DIR", "game/decrypted")) / "exefs/main",
]

MAIN_BASE  = 0x01000000
RET_LR     = 0x00800000
STUB_BASE  = 0x00810000
TLS_PAGE   = 0x04B40000
STACK_BASE = 0x06300000
STACK_SIZE = 0x00020000
HEAP_BASE  = 0x06400000
HEAP_SIZE  = 0x00200000
ARENA_SIZE = 0x06600000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

CALLEE_SAVED_REGS = [
    ("x19", 19, UC_ARM64_REG_X19),
    ("x20", 20, UC_ARM64_REG_X20),
    ("x21", 21, UC_ARM64_REG_X21),
    ("x22", 22, UC_ARM64_REG_X22),
    ("x23", 23, UC_ARM64_REG_X23),
    ("x24", 24, UC_ARM64_REG_X24),
    ("x25", 25, UC_ARM64_REG_X25),
    ("x26", 26, UC_ARM64_REG_X26),
    ("x27", 27, UC_ARM64_REG_X27),
    ("x28", 28, UC_ARM64_REG_X28),
    ("x29", 29, UC_ARM64_REG_X29),
    ("x30", 30, UC_ARM64_REG_X30),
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

DIFF_HARNESS_C = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"

extern volatile uint32_t g_t22_render_smp_enable;
const GameHotHleEntry *game_hot_hle_t22_render_smp_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }
void guest_call(Cpu *c, uint64_t addr) { if (g_cb) g_cb(c, addr); }
void test_set_smp_enable(uint32_t en) { g_t22_render_smp_enable = en; }

uint32_t test_entry_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_t22_render_smp_entries(&n);
    return n;
}

uint32_t test_entry_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t22_render_smp_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t22_render_smp_entries(&n);
    for (uint32_t i = 0; i < n; i++) {
        if (e[i].guest_pc == pc) {
            g_guest_base = c->mem;
            e[i].fn(c);
            return 1;
        }
    }
    return 0;
}
"""


def compile_diff_lib(tmpdir: Path) -> ctypes.CDLL:
    harness_c = tmpdir / "diff_harness.c"
    harness_c.write_text(DIFF_HARNESS_C)
    lib_path = tmpdir / "libgame_hot_hle_t22_diff.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t22_render_smp.c"),
        str(harness_c),
        "-lm",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("DIFF HOST COMPILE FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    lib = ctypes.CDLL(str(lib_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    lib.test_set_smp_enable.argtypes = [ctypes.c_uint32]
    lib.test_entry_count.restype = ctypes.c_uint32
    lib.test_entry_pc.argtypes = [ctypes.c_uint32]
    lib.test_entry_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    return lib


def find_main_nso() -> Path:
    for p in MAIN_NSO_CANDIDATES:
        if p.exists():
            return p
    raise FileNotFoundError("ACNH v1.0.0 main NSO not found")


def load_relocated_nso(path: Path, base: int) -> bytes:
    nso = Nso(str(path))
    img = bytearray(nso.image)
    for off, rtype, _sym, addend in nso.relocs:
        if rtype == R_AARCH64_RELATIVE and 0 <= off <= len(img) - 8:
            struct.pack_into("<Q", img, off, (base + addend) & 0xFFFFFFFFFFFFFFFF)
    return bytes(img)


class MemCtx:
    def __init__(self, mu=None, arena=None, cpu=None):
        self.mu = mu
        self.arena = arena
        self.cpu = cpu

    def r8(self, a: int) -> int:
        if self.mu is not None:
            return self.mu.mem_read(a, 1)[0]
        return self.arena[a]

    def r32(self, a: int) -> int:
        if self.mu is not None:
            return struct.unpack("<I", self.mu.mem_read(a, 4))[0]
        return struct.unpack_from("<I", self.arena, a)[0]

    def r64(self, a: int) -> int:
        if self.mu is not None:
            return struct.unpack("<Q", self.mu.mem_read(a, 8))[0]
        return struct.unpack_from("<Q", self.arena, a)[0]

    def w8(self, a: int, v: int):
        if self.mu is not None:
            self.mu.mem_write(a, bytes([v & 0xFF]))
        else:
            self.arena[a] = v & 0xFF

    def w32(self, a: int, v: int):
        b = struct.pack("<I", v & 0xFFFFFFFF)
        if self.mu is not None:
            self.mu.mem_write(a, b)
        else:
            self.arena[a:a + 4] = b

    def w64(self, a: int, v: int):
        b = struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF)
        if self.mu is not None:
            self.mu.mem_write(a, b)
        else:
            self.arena[a:a + 8] = b

    def get_x(self, i: int) -> int:
        if self.mu is not None:
            return self.mu.reg_read(UC_ARM64_REG_X0 + i)
        return int(self.cpu.x[i])

    def set_x(self, i: int, v: int):
        v &= 0xFFFFFFFFFFFFFFFF
        if self.mu is not None:
            self.mu.reg_write(UC_ARM64_REG_X0 + i, v)
        else:
            self.cpu.x[i] = v

    def tpidrro(self) -> int:
        if self.mu is not None:
            return self.mu.reg_read(UC_ARM64_REG_TPIDRRO_EL0)
        return int(self.cpu.tpidrro)


class DifferentialRunner:
    def __init__(self, nso_img: bytes, lib: ctypes.CDLL):
        self.nso_img = nso_img
        self.nso_len = (len(nso_img) + 0xFFF) & ~0xFFF
        self.lib = lib

        self.c_arena = (ctypes.c_uint8 * ARENA_SIZE)()
        self.c_arena_ptr = ctypes.addressof(self.c_arena)
        ctypes.memmove(self.c_arena_ptr + MAIN_BASE, nso_img, len(nso_img))

        self.mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.mu.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
        self.mu.mem_map(MAIN_BASE, self.nso_len, UC_PROT_ALL)
        self.mu.mem_write(MAIN_BASE, nso_img)
        self.mu.mem_map(TLS_PAGE, 0x10000, UC_PROT_ALL)
        self.mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.mu.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        for off in range(0, 0x10000, 4):
            self.mu.mem_write(STUB_BASE + off, ARM64_RET_INSN)

        self.uc_stubs = {}
        self.c_stubs = {}
        self._uc_hook = self.mu.hook_add(UC_HOOK_CODE, self._on_uc_code)
        self._c_cb_ref = GUEST_CALL_CB(self._on_c_call)
        self.lib.test_set_guest_callback(self._c_cb_ref)

    def _on_uc_code(self, uc: Uc, address: int, size: int, user_data):
        fn = self.uc_stubs.get(address)
        if fn is not None:
            ctx = MemCtx(mu=uc)
            fn(ctx, address)
            uc.reg_write(UC_ARM64_REG_PC, uc.reg_read(UC_ARM64_REG_X30))

    def _on_c_call(self, cpu_ptr, addr: int):
        fn = self.c_stubs.get(addr)
        if fn is None:
            raise RuntimeError(f"Unstubbed C guest_call to 0x{addr:08x}")
        ctx = MemCtx(arena=self.c_arena, cpu=cpu_ptr.contents)
        fn(ctx, addr)

    def write_both(self, addr: int, data: bytes):
        self.mu.mem_write(addr, data)
        ctypes.memmove(self.c_arena_ptr + addr, data, len(data))

    def zero_both(self, addr: int, size: int):
        self.write_both(addr, bytes(size))

    def w8(self, a: int, v: int):
        self.write_both(a, bytes([v & 0xFF]))

    def w32(self, a: int, v: int):
        self.write_both(a, struct.pack("<I", v & 0xFFFFFFFF))

    def w64(self, a: int, v: int):
        self.write_both(a, struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF))

    def run_diff(
        self,
        fn_pc: int,
        args_x=(),
        stubs=None,
        check_mem=(),
        label="",
        smp_enable: int = 0,
    ):
        self.lib.test_set_smp_enable(smp_enable)
        uc_map = {}
        c_map  = {}

        uc_log = []
        c_log  = []
        if stubs:
            for pc, factory in stubs.items():
                uc_map[pc] = factory(uc_log)
                c_map[pc]  = factory(c_log)

        self.uc_stubs = uc_map
        self.c_stubs  = c_map

        init_snaps = [(a, sz, bytes(self.mu.mem_read(a, sz))) for a, sz in check_mem]

        sp_init = STACK_BASE + STACK_SIZE - 0x400
        sentinels = {reg_idx: (0xCAFE000000000000 | (reg_idx << 8) | 0x5A) for _, reg_idx, _ in CALLEE_SAVED_REGS}
        sentinels[30] = RET_LR

        # --- Run Unicorn ---
        for i in range(8):
            self.mu.reg_write(UC_ARM64_REG_X0 + i, args_x[i] if i < len(args_x) else 0)
        for _, reg_idx, uc_reg in CALLEE_SAVED_REGS:
            self.mu.reg_write(uc_reg, sentinels[reg_idx])
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)
        self.mu.reg_write(UC_ARM64_REG_TPIDRRO_EL0, TLS_PAGE)

        try:
            self.mu.emu_start(fn_pc, RET_LR, timeout=5_000_000, count=2_000_000)
        except Exception as e:
            pc = self.mu.reg_read(UC_ARM64_REG_PC)
            raise RuntimeError(f"{label}: Unicorn fault at PC=0x{pc:08x}: {e}") from e

        uc_mem = [(a, sz, bytes(self.mu.mem_read(a, sz))) for a, sz in check_mem]

        for a, sz, snap in init_snaps:
            ctypes.memmove(self.c_arena_ptr + a, snap, sz)

        # --- Run Host C ---
        cpu = Cpu()
        cpu.mem = self.c_arena_ptr
        cpu.sp = sp_init
        cpu.tpidrro = TLS_PAGE
        for i in range(8):
            cpu.x[i] = args_x[i] if i < len(args_x) else 0
        for _, reg_idx, _ in CALLEE_SAVED_REGS:
            cpu.x[reg_idx] = sentinels[reg_idx]

        ok = self.lib.test_invoke(fn_pc, ctypes.byref(cpu))
        assert ok == 1, f"{label}: test_invoke(0x{fn_pc:08x}) failed"

        assert cpu.sp == sp_init, f"{label}: sp clobbered: 0x{cpu.sp:x} != 0x{sp_init:x}"
        for name, reg_idx, _ in CALLEE_SAVED_REGS:
            assert cpu.x[reg_idx] == sentinels[reg_idx], (
                f"{label}: callee-saved {name} clobbered: 0x{cpu.x[reg_idx]:x} != 0x{sentinels[reg_idx]:x}"
            )

        if uc_log != c_log:
            raise AssertionError(
                f"{label}: CALL TRACE MISMATCH!\n"
                f"  UC ({len(uc_log)}): {uc_log}\n"
                f"  C  ({len(c_log)}): {c_log}"
            )

        for a, sz, ubytes in uc_mem:
            cbytes = bytes(ctypes.string_at(self.c_arena_ptr + a, sz))
            if ubytes != cbytes:
                for off in range(sz):
                    if ubytes[off] != cbytes[off]:
                        raise AssertionError(
                            f"{label}: MEM MISMATCH at 0x{a+off:08x} (base+0x{off:x}): "
                            f"UC=0x{ubytes[off]:02x} C=0x{cbytes[off]:02x}"
                        )
        return uc_log, c_log


# ============================================================================
# Part A: Unicorn ARM64 Differential Tests
# ============================================================================

def test_diff_02a27fe0(dr: DifferentialRunner):
    """Unicorn vs C differential tests for 0x02a27fe0 (RenderDisplay::drawRenderSteps)."""
    BASE     = HEAP_BASE + 0x10000
    DISP     = BASE + 0x0000     # 0x1000
    LAYER    = BASE + 0x1000     # 0x0400
    LVTBL    = BASE + 0x1400     # 0x0200
    DCTX     = BASE + 0x1600     # 0x0200
    DL_POOL_OBJ = BASE + 0x1800
    EMPTY_OBJ   = BASE + 0x1900
    SS_VTBL     = BASE + 0x1A00
    DL_ARR      = BASE + 0x2000
    DL_OBJS     = BASE + 0x3000

    STUB_GET_NUM  = STUB_BASE + 0x0100
    STUB_GET_NAME = STUB_BASE + 0x0110
    STUB_IS_SKIP  = STUB_BASE + 0x0120
    STUB_IS_SUB   = STUB_BASE + 0x0130

    cases = [
        # (desc, nsteps, flags, rinfo_arg3, alloc_dl, sort_base, fail_step, empty_mask, layer89, skip_mask, sub_mask, dflags, init_c0)
        ("0 steps early exit",              0, 0x06, 0, 1, 0x10000, -1, 0x00, 0x04, 0x00, 0x00, 0x0008, 100),
        ("4 steps alloc_dl=0 serial",       4, 0x06, 1, 0, 0x10000, -1, 0x00, 0x04, 0x00, 0x00, 0x0008,  50),
        ("6 steps flags=6 (norm+sub)",      6, 0x06, 0, 1, 0x10100, -1, 0x00, 0x04, 0x02, 0x04, 0x0008,  10),
        ("6 steps flags=2 (norm only)",     6, 0x02, 0, 1, 0x10200, -1, 0x00, 0x04, 0x02, 0x04, 0x0000,  20),
        ("6 steps flags=4 (sub only)",      6, 0x04, 0, 1, 0x10300, -1, 0x00, 0x04, 0x02, 0x04, 0x0008,  20),
        ("6 steps flags=7 (skip_mode=1)",   6, 0x07, 1, 1, 0x10400, -1, 0x00, 0x04, 0x3F, 0x05, 0x0008,  20),
        ("6 steps flags=3 (skip_mode=1)",   6, 0x03, 0, 1, 0x10500, -1, 0x00, 0x04, 0x3F, 0x05, 0x0000,  20),
        ("6 steps flags=5 (skip_mode=1)",   6, 0x05, 0, 1, 0x10600, -1, 0x00, 0x04, 0x3F, 0x05, 0x0008,  20),
        ("5 steps layer89=0 (no push)",     5, 0x06, 0, 1, 0x10700, -1, 0x00, 0x00, 0x00, 0x00, 0x0008,   0),
        ("5 steps empty DLs + watermark",   5, 0x06, 0, 1, 0x10800, -1, 0x0A, 0x04, 0x00, 0x00, 0x0008, 300),
        ("5 steps alloc fail on step 2",    5, 0x06, 0, 1, 0x10900,  2, 0x00, 0x04, 0x00, 0x00, 0x0008,   0),
        ("5 steps flags=1 (none run)",      5, 0x01, 0, 1, 0x10A00, -1, 0x00, 0x04, 0x00, 0x00, 0x0008,  77),
    ]

    for idx, (desc, nsteps, flags, arg3, alloc_dl, sbase, fail_step, empty_m, l89, skip_m, sub_m, dflags, init_c0) in enumerate(cases):
        dr.zero_both(BASE, 0x8000)
        # GOTs
        dr.w64(0x042D0668, SS_VTBL - 0x10)
        dr.w64(0x042D07A8, EMPTY_OBJ)
        dr.w64(EMPTY_OBJ + 0x08, 0x03900001)
        # Display
        dr.w8(DISP + 0x08, 2)
        dr.w64(DISP + 0x6D8, DL_POOL_OBJ)
        dr.w32(DISP + 0x710, dflags)
        dr.w32(DISP + 0xC28, 0)
        dr.w64(DISP + 0xC30, DL_ARR)
        # Layer
        dr.w64(LAYER + 0x00, LVTBL)
        dr.w8(LAYER + 0x89, l89)
        dr.w32(LAYER + 0xC0, init_c0)
        dr.w64(LVTBL + 0x20, STUB_GET_NUM)
        dr.w64(LVTBL + 0x28, STUB_GET_NAME)
        dr.w64(LVTBL + 0x78, STUB_IS_SKIP)
        dr.w64(LVTBL + 0x80, STUB_IS_SUB)

        def make_stubs():
            def mk_num(log):
                def fn(ctx, pc):
                    log.append(("getNumRenderSteps", ctx.get_x(0)))
                    ctx.set_x(0, nsteps)
                return fn

            def mk_name(log):
                def fn(ctx, pc):
                    s = ctx.get_x(1) & 0xFFFFFFFF
                    sret = ctx.get_x(8)
                    ctx.w64(sret + 0, SS_VTBL)
                    ctx.w64(sret + 8, 0x03910000 + s)
                    log.append(("getStepName", ctx.get_x(0), s))
                return fn

            def mk_skip(log):
                def fn(ctx, pc):
                    s = ctx.get_x(1) & 0xFFFFFFFF
                    res = (skip_m >> s) & 1
                    log.append(("isSkipStep", s, res))
                    ctx.set_x(0, res)
                return fn

            def mk_sub(log):
                def fn(ctx, pc):
                    s = ctx.get_x(1) & 0xFFFFFFFF
                    res = (sub_m >> s) & 1
                    log.append(("isSubDrawStep", s, res))
                    ctx.set_x(0, res)
                return fn

            def mk_begin_dl(log):
                st = {"n": 0}
                def fn(ctx, pc):
                    pool = ctx.get_x(0)
                    dctx = ctx.get_x(1)
                    n1 = ctx.r64(ctx.get_x(2) + 8)
                    n2 = ctx.r64(ctx.get_x(3) + 8)
                    key = ctx.get_x(4) & 0xFFFFFFFF
                    step = key - sbase
                    if step == fail_step:
                        log.append(("beginDL_fail", pool, dctx, n1, n2, key))
                        ctx.set_x(0, 0xFFFFFFFF)
                        return
                    slot = st["n"]
                    st["n"] += 1
                    dl = DL_OBJS + slot * 0x300
                    ctx.w32(dl + 0x25C, key)
                    ctx.w32(dl + 0x24, 150 + step * 50)
                    non_empty = 0 if ((empty_m >> step) & 1) else 1
                    ctx.w8(dl + 0x258, non_empty)
                    log.append(("beginDL", pool, dctx, n1, n2, key, slot))
                    ctx.set_x(0, slot)
                return fn

            def mk_rinfo_init(log):
                def fn(ctx, pc):
                    # Check all 7 arguments except stack VA of rinfo (x0)
                    ri = ctx.get_x(0)
                    ctx.w32(ri + 0x00, 0xDEADBEEF)
                    ctx.w64(ri + 0x08, ctx.get_x(1))
                    log.append(("RenderInfo::init", ctx.get_x(1), ctx.get_x(2) & 0xFF,
                                ctx.get_x(3) & 0xFFFFFFFF, ctx.get_x(4),
                                ctx.get_x(5) & 0xFF, ctx.get_x(6)))
                return fn

            def mk_exec(log):
                def fn(ctx, pc):
                    ri = ctx.get_x(1)
                    log.append(("RenderStep::execute", ctx.get_x(0), ctx.r32(ri + 0x00), ctx.r64(ri + 0x08)))
                return fn

            def mk_end_dl(log):
                def fn(ctx, pc):
                    slot = ctx.get_x(1) & 0xFFFFFFFF
                    dl = DL_OBJS + slot * 0x300
                    log.append(("endDL", ctx.get_x(0), slot, dl))
                    ctx.set_x(0, dl)
                return fn

            return {
                STUB_GET_NUM:  mk_num,
                STUB_GET_NAME: mk_name,
                STUB_IS_SKIP:  mk_skip,
                STUB_IS_SUB:   mk_sub,
                0x02A29B80:    mk_begin_dl,
                0x02A2B710:    mk_rinfo_init,
                0x02A26100:    mk_exec,
                0x02A29D10:    mk_end_dl,
            }

        dr.run_diff(
            0x02A27FE0,
            args_x=(DISP, DCTX, LAYER, flags, arg3, alloc_dl, sbase),
            stubs=make_stubs(),
            check_mem=[
                (DISP + 0xC20, 0x20),
                (LAYER, 0xD0),
                (DL_ARR, 0x80),
                (DL_OBJS, 0x1800),
            ],
            label=f"0x02a27fe0[{idx}: {desc}]",
        )
    print(f"  [PASS] 0x02a27fe0 (RenderDisplay::drawRenderSteps): {len(cases)}/{len(cases)} Unicorn diff cases")


def test_diff_02a282f0(dr: DifferentialRunner):
    """Unicorn vs C differential tests for 0x02a282f0 (RenderDisplay::drawLayer)."""
    BASE        = HEAP_BASE + 0x20000
    DISP        = BASE + 0x0000
    LAYER       = BASE + 0x1000
    LVTBL       = BASE + 0x1400
    DL_POOL_OBJ = BASE + 0x1800
    EMPTY_OBJ   = BASE + 0x1900
    SS_VTBL     = BASE + 0x1A00
    DL_ARR      = BASE + 0x2000
    DL_OBJS     = BASE + 0x3000

    STUB_GET_NUM  = STUB_BASE + 0x0200
    STUB_PRE_DRAW = STUB_BASE + 0x0210
    STUB_POST_DRAW= STUB_BASE + 0x0220

    cases = [
        # (desc, dflags, l89, nsteps, pre_e, post_e, all_e, fail_alloc)
        ("per-step bit12=1 bit6=0",        0x1008, 0x04, 4, 0, 0, 0, -1),
        ("per-step bit12=1 bit6=1",        0x1048, 0x04, 4, 0, 0, 0, -1),
        ("per-step bit12=1 empty Pre/Post",0x1008, 0x04, 3, 1, 1, 0, -1),
        ("per-step bit12=1 Pre fail",      0x1008, 0x04, 3, 0, 0, 0,  0),
        ("per-step bit12=1 Post fail",     0x1008, 0x04, 3, 0, 0, 0,  1),
        ("single All bit12=0 bit6=0",      0x0008, 0x04, 4, 0, 0, 0, -1),
        ("single All bit12=0 bit6=1",      0x0048, 0x04, 4, 0, 0, 0, -1),
        ("single All bit12=0 empty DL",    0x0008, 0x04, 4, 0, 0, 1, -1),
        ("single All bit12=0 alloc fail",  0x0008, 0x04, 4, 0, 0, 0,  0),
        ("single All bit12=0 flags=0x28",  0x0028, 0x04, 4, 0, 0, 0, -1),
        ("per-step bit12=1 flags=0x1068",  0x1068, 0x00, 5, 0, 0, 0, -1),
    ]

    for idx, (desc, dflags, l89, nsteps, pre_e, post_e, all_e, fail_alloc) in enumerate(cases):
        dr.zero_both(BASE, 0x6000)
        dr.w64(0x042D0668, SS_VTBL - 0x10)
        dr.w64(0x042D07A8, EMPTY_OBJ)
        dr.w64(EMPTY_OBJ + 0x08, 0x03900002)

        dr.w8(DISP + 0x08, 1)
        dr.w64(DISP + 0x6D8, DL_POOL_OBJ)
        dr.w32(DISP + 0x710, dflags)
        dr.w32(DISP + 0xC28, 0)
        dr.w64(DISP + 0xC30, DL_ARR)

        dr.w64(LAYER + 0x00, LVTBL)
        dr.w8(LAYER + 0x89, l89)
        dr.w32(LAYER + 0xC0, 42)
        dr.w64(LVTBL + 0x20, STUB_GET_NUM)
        dr.w64(LVTBL + 0x48, STUB_PRE_DRAW)
        dr.w64(LVTBL + 0x70, STUB_POST_DRAW)

        def make_stubs():
            def mk_ctor(log):
                def fn(ctx, pc):
                    ctx.w64(ctx.get_x(0), 0xABCD1234)
                    log.append(("DrawContext::ctor",))
                return fn

            def mk_dtor(log):
                def fn(ctx, pc):
                    log.append(("DrawContext::dtor", ctx.r64(ctx.get_x(0))))
                return fn

            def mk_num(log):
                def fn(ctx, pc):
                    log.append(("getNumRenderSteps", ctx.get_x(0)))
                    ctx.set_x(0, nsteps)
                return fn

            def mk_pre(log):
                def fn(ctx, pc):
                    log.append(("layer::preDraw", ctx.get_x(0)))
                return fn

            def mk_post(log):
                def fn(ctx, pc):
                    log.append(("layer::postDraw", ctx.get_x(0)))
                return fn

            def mk_begin_dl(log):
                st = {"n": 0}
                def fn(ctx, pc):
                    ci = st["n"]
                    st["n"] += 1
                    n1 = ctx.r64(ctx.get_x(2) + 8)
                    n2 = ctx.r64(ctx.get_x(3) + 8)
                    key = ctx.get_x(4) & 0xFFFFFFFF
                    if ci == fail_alloc:
                        log.append(("beginDL_fail", ci, n1, n2, key))
                        ctx.set_x(0, 0xFFFFFFFF)
                        return
                    dl = DL_OBJS + ci * 0x300
                    ctx.w32(dl + 0x25C, key)
                    ctx.w32(dl + 0x24, 88 + ci * 55)
                    empty = (pre_e if ci == 0 else post_e) if (dflags & 0x1000) else all_e
                    ctx.w8(dl + 0x258, 0 if empty else 1)
                    log.append(("beginDL", ci, n1, n2, key, empty))
                    ctx.set_x(0, ci)
                return fn

            def mk_end_dl(log):
                def fn(ctx, pc):
                    slot = ctx.get_x(1) & 0xFFFFFFFF
                    dl = DL_OBJS + slot * 0x300
                    log.append(("endDL", ctx.get_x(0), slot))
                    ctx.set_x(0, dl)
                return fn

            def mk_rinfo_init(log):
                def fn(ctx, pc):
                    log.append(("RenderInfo::init", ctx.get_x(2) & 0xFF, ctx.get_x(3),
                                ctx.get_x(4), ctx.get_x(5) & 0xFF, ctx.get_x(6)))
                return fn

            def mk_vp(log):
                def fn(ctx, pc):
                    log.append(("Viewport::apply", ctx.get_x(0), ctx.get_x(2)))
                return fn

            def mk_pre2(log):
                def fn(ctx, pc):
                    log.append(("Layer::preDraw2", ctx.get_x(0)))
                return fn

            def mk_debug(log):
                def fn(ctx, pc):
                    log.append(("Layer::drawDebug", ctx.get_x(0)))
                return fn

            def mk_draw_steps(log):
                def fn(ctx, pc):
                    log.append(("drawRenderSteps", ctx.get_x(0), ctx.get_x(2),
                                ctx.get_x(3) & 0xFFFFFFFF, ctx.get_x(4) & 0xFFFFFFFF,
                                ctx.get_x(5) & 0xFFFFFFFF, ctx.get_x(6) & 0xFFFFFFFF))
                return fn

            return {
                0x029C3350:    mk_ctor,
                0x029C33F0:    mk_dtor,
                STUB_GET_NUM:  mk_num,
                STUB_PRE_DRAW: mk_pre,
                STUB_POST_DRAW:mk_post,
                0x02A29B80:    mk_begin_dl,
                0x02A29D10:    mk_end_dl,
                0x02A2B710:    mk_rinfo_init,
                0x029A9960:    mk_vp,
                0x02A26080:    mk_pre2,
                0x02A261F0:    mk_debug,
                0x02A27FE0:    mk_draw_steps,
            }

        dr.run_diff(
            0x02A282F0,
            args_x=(DISP, LAYER, 0xFFFF + 2 * 0x102),
            stubs=make_stubs(),
            check_mem=[
                (DISP + 0xC20, 0x20),
                (LAYER, 0xD0),
                (DL_ARR, 0x40),
                (DL_OBJS, 0x900),
            ],
            label=f"0x02a282f0[{idx}: {desc}]",
        )
    print(f"  [PASS] 0x02a282f0 (RenderDisplay::drawLayer): {len(cases)}/{len(cases)} Unicorn diff cases")


def test_diff_02b4ced0(dr: DifferentialRunner):
    """Unicorn vs C differential tests for 0x02b4ced0 (gsys::ModelScene::calc)."""
    BASE     = HEAP_BASE + 0x30000
    SELF     = BASE + 0x0000    # 0x600
    WMGR     = BASE + 0x0600    # 0x100
    RENDERER = BASE + 0x0800    # 0x600
    MDL      = BASE + 0x0E00    # 0x100
    P1       = BASE + 0x0F00
    P2       = BASE + 0x0F40
    PROF     = BASE + 0x0F80
    CB_OBJ   = BASE + 0x1000
    CB_VTBL  = BASE + 0x1100
    JQ_VTBL  = BASE + 0x1200
    SS_VTBL  = BASE + 0x1300
    JARR     = BASE + 0x1400
    GOTS     = BASE + 0x1500

    STUB_CB_EXEC = STUB_BASE + 0x0300
    STUB_JQ_NUM  = STUB_BASE + 0x0310
    STUB_SS_FMT  = STUB_BASE + 0x0320

    cases = [
        # (desc, f468, f469, f46c, f470, f472, f484, mc, has_w, has_m, has_p12, has_cb, jq_mask, all_cores)
        ("full pipeline core0",         0xFFFFFFFF, 1, 4, 0x80, 0, 0, 0,          1, 1, 1, 1, 0xF, 7),
        ("full pipeline core=-1",       0xFFFFFFFF, 1, 4, 0x80, 0, 1, 0xFFFFFFFF, 1, 1, 1, 1, 0xF, 7),
        ("wmgr=NULL (f468 bit2=0)",     0xFFFFFFFB, 1, 4, 0x00, 0, 0, 0,          1, 1, 1, 1, 0xF, 7),
        ("wmgr ptr NULL",               0xFFFFFFFF, 0, 4, 0x00, 0, 0, 0,          0, 1, 0, 0, 0xF, 7),
        ("early exit !f46c.2",          0xFFFFFFFF, 1, 0, 0x80, 0, 0, 0,          1, 1, 1, 1, 0xF, 7),
        ("minimal flags",               0x00000004, 0, 4, 0x00, 0, 1, 0,          1, 0, 0, 0, 0x0, 7),
        ("cb muted by f472 bit1",       0xFFFFFFFF, 1, 4, 0x80, 2, 0, 0,          1, 1, 1, 1, 0xF, 7),
        ("empty renderer job queues",   0xFFFFFFFF, 0, 4, 0x00, 0, 0, 0,          1, 1, 0, 0, 0x1, 7),
        ("bit22 off (no draw pushes)",  0x0001E604, 1, 4, 0x00, 0, 0, 0,          1, 1, 1, 1, 0xF, 7),
        ("partial renderer queues 0xB", 0xFFFFFFFF, 0, 4, 0x80, 0, 0, 1,          1, 1, 0, 0, 0xB, 7),
    ]

    for idx, (desc, f468, f469, f46c, f470, f472, f484, mc, has_w, has_m, has_p12, has_cb, jq_mask, all_cores) in enumerate(cases):
        dr.zero_both(BASE, 0x2000)

        dr.w64(0x0431A6E8, GOTS + 0x00); dr.w64(GOTS + 0x00, PROF)
        dr.w64(0x042D0668, SS_VTBL - 0x10)
        dr.w64(SS_VTBL + 0x18, STUB_SS_FMT)
        dr.w64(0x042E8158, GOTS + 0x10); dr.w64(GOTS + 0x10, RENDERER)
        dr.w64(0x042E8AA0, GOTS + 0x20); dr.w64(GOTS + 0x20, MDL if has_m else 0)
        dr.w64(0x042E7DB8, GOTS + 0x28); dr.w64(GOTS + 0x28, P1 if has_p12 else 0)
        dr.w64(0x0431A7B0, GOTS + 0x30); dr.w64(GOTS + 0x30, P2 if has_p12 else 0)
        dr.w64(0x04319908, GOTS + 0x38); dr.w32(GOTS + 0x38, all_cores)

        dr.w32(RENDERER + 0x190, 0x1FF)
        dr.w64(RENDERER + 0x1A8, JQ_VTBL)
        dr.w64(RENDERER + 0x270, JQ_VTBL)
        dr.w64(RENDERER + 0x338, JQ_VTBL)
        dr.w64(JQ_VTBL + 0x10, STUB_JQ_NUM)

        dr.w32(SELF + 0x450, mc)
        dr.w32(SELF + 0x468, f468)
        dr.w8(SELF + 0x469, f469)
        dr.w8(SELF + 0x46C, f46c)
        dr.w8(SELF + 0x470, f470)
        dr.w8(SELF + 0x472, f472)
        dr.w32(SELF + 0x484, f484)
        dr.w64(SELF + 0x498, WMGR if has_w else 0)
        dr.w64(SELF + 0x4A8, CB_OBJ if has_cb else 0)
        dr.w64(SELF + 0x4B0, 0xDEADBEEF)
        dr.w64(SELF + 0x4E0, JQ_VTBL)
        dr.w32(SELF + 0x4E0 + 0xB0, 8)
        dr.w64(SELF + 0x4E0 + 0xB8, JARR)
        dr.w32(SELF + 0x4E0 + 0xC0, 0)
        dr.w64(SELF + 0x5B0, 0x06551234)
        dr.w64(CB_OBJ + 0x00, CB_VTBL)
        dr.w64(CB_VTBL + 0x00, STUB_CB_EXEC)

        def make_stubs():
            def mk_simple(name, nargs):
                def factory(log):
                    def fn(ctx, pc):
                        log.append((name, tuple(ctx.get_x(i) for i in range(nargs))))
                    return fn
                return factory

            def mk_prof_begin(log):
                def fn(ctx, pc):
                    sp_str = ctx.get_x(1)
                    log.append(("profBegin", ctx.get_x(0), ctx.r64(sp_str + 0), ctx.r64(sp_str + 8), ctx.get_x(2)))
                return fn

            def mk_prof_end(log):
                def fn(ctx, pc):
                    log.append(("profEnd", ctx.get_x(0)))
                return fn

            def mk_cb(log):
                def fn(ctx, pc):
                    log.append(("sceneCb", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2)))
                return fn

            def mk_jq_num(log):
                def fn(ctx, pc):
                    jq = ctx.get_x(0)
                    if jq == SELF + 0x4E0:
                        bit, tag = 0, "self4e0"
                    elif jq == RENDERER + 0x1A8:
                        bit, tag = 1, "rend1a8"
                    elif jq == RENDERER + 0x270:
                        bit, tag = 2, "rend270"
                    else:
                        bit, tag = 3, "rend338"
                    val = 3 if ((jq_mask >> bit) & 1) else 0
                    log.append(("jq::num", tag, val))
                    ctx.set_x(0, val)
                return fn

            def mk_ss_fmt(log):
                def fn(ctx, pc):
                    s = ctx.get_x(0)
                    log.append(("ss::fmt", ctx.r64(s + 0), ctx.r64(s + 8)))
                return fn

            def mk_push(log):
                def fn(ctx, pc):
                    log.append(("pushJobQueue", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
                                ctx.get_x(3) & 0xFFFFFFFF, ctx.get_x(4), ctx.get_x(5)))
                return fn

            return {
                STUB_CB_EXEC: mk_cb,
                STUB_JQ_NUM:  mk_jq_num,
                STUB_SS_FMT:  mk_ss_fmt,
                0x02B44A80: mk_prof_begin,
                0x02B44B00: mk_prof_end,
                0x029B6380: mk_simple("jq::clear", 1),
                0x029B6B90: mk_push,
                0x02B4E5C0: mk_simple("stage0_serial", 1),
                0x029B6C90: mk_simple("WorkerMgr::run", 1),
                0x029B6E40: mk_simple("WorkerMgr::sync", 1),
                0x02AD0C80: mk_simple("mdl_s1", 2),
                0x02B52030: mk_simple("p1_s2", 2),
                0x02AC4220: mk_simple("p2_s2", 2),
                0x02AD0CD0: mk_simple("mdl_s2", 2),
                0x02AD0D50: mk_simple("mdl_s3", 2),
                0x02AD0DB0: mk_simple("mdl_s6", 2),
                0x02AD0E10: mk_simple("mdl_s7", 2),
                0x02A2AC80: mk_simple("Renderer::calc", 3),
                0x02AD0E70: mk_simple("mdl_s11", 2),
                0x02A2B0C0: mk_simple("Renderer::endCalc", 1),
            }

        dr.run_diff(
            0x02B4CED0,
            args_x=(SELF,),
            stubs=make_stubs(),
            check_mem=[(SELF, 0x600), (RENDERER, 0x400), (JARR, 0x40)],
            label=f"0x02b4ced0[{idx}: {desc}]",
        )
    print(f"  [PASS] 0x02b4ced0 (gsys::ModelScene::calc): {len(cases)}/{len(cases)} Unicorn diff cases")


def test_diff_02b4e9a0(dr: DifferentialRunner):
    """Unicorn vs C differential tests for 0x02b4e9a0 (gsys::ModelScene::drawPrep)."""
    BASE     = HEAP_BASE + 0x40000
    SELF     = BASE + 0x0000
    WMGR     = BASE + 0x0600
    RENDERER = BASE + 0x0800
    MDL      = BASE + 0x0E00
    PROF     = BASE + 0x0F80
    CB_OBJ   = BASE + 0x1000
    CB_VTBL  = BASE + 0x1100
    JQ_VTBL  = BASE + 0x1200
    SS_VTBL  = BASE + 0x1300
    GOTS     = BASE + 0x1500

    STUB_CB_EXEC = STUB_BASE + 0x0400
    STUB_JQ_NUM  = STUB_BASE + 0x0410

    cases = [
        ("full parallel",       0x80004, 1, 1, 1, 1, 1),
        ("wmgr=NULL",           0x80004, 1, 0, 1, 1, 1),
        ("f468 missing bit 2",  0x80000, 1, 1, 1, 1, 1),
        ("f468 missing bit 19", 0x00004, 1, 1, 1, 1, 1),
        ("f468 = 0",            0x00000, 0, 1, 1, 1, 1),
        ("jq empty",            0x80004, 1, 1, 0, 1, 1),
        ("mdl=NULL, cb=NULL",   0x80004, 0, 1, 1, 0, 0),
    ]

    for idx, (desc, f468, f469, has_w, jq_ne, has_m, has_cb) in enumerate(cases):
        dr.zero_both(BASE, 0x2000)
        dr.w64(0x0431A6E8, GOTS + 0x00); dr.w64(GOTS + 0x00, PROF)
        dr.w64(0x042D0668, SS_VTBL - 0x10)
        dr.w64(0x042E8158, GOTS + 0x10); dr.w64(GOTS + 0x10, RENDERER)
        dr.w64(0x042E8AA0, GOTS + 0x20); dr.w64(GOTS + 0x20, MDL if has_m else 0)
        dr.w64(0x04319908, GOTS + 0x38); dr.w32(GOTS + 0x38, 7)

        dr.w64(RENDERER + 0x400, JQ_VTBL)
        dr.w64(JQ_VTBL + 0x10, STUB_JQ_NUM)

        dr.w32(SELF + 0x468, f468)
        dr.w8(SELF + 0x469, f469)
        dr.w64(SELF + 0x498, WMGR if has_w else 0)
        dr.w64(SELF + 0x4A8, CB_OBJ if has_cb else 0)
        dr.w64(SELF + 0x4B0, 0x12345678)
        dr.w64(CB_OBJ + 0x00, CB_VTBL)
        dr.w64(CB_VTBL + 0x00, STUB_CB_EXEC)

        def make_stubs():
            def mk_simple(name, nargs):
                def factory(log):
                    def fn(ctx, pc):
                        log.append((name, tuple(ctx.get_x(i) for i in range(nargs))))
                    return fn
                return factory

            def mk_prof_begin(log):
                def fn(ctx, pc):
                    sp_str = ctx.get_x(1)
                    log.append(("profBegin", ctx.get_x(0), ctx.r64(sp_str + 0), ctx.r64(sp_str + 8), ctx.get_x(2)))
                return fn

            def mk_cb(log):
                def fn(ctx, pc):
                    log.append(("sceneCb", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2)))
                return fn

            def mk_jq_num(log):
                def fn(ctx, pc):
                    val = 4 if jq_ne else 0
                    log.append(("jq400::num", ctx.get_x(0) - RENDERER, val))
                    ctx.set_x(0, val)
                return fn

            return {
                STUB_CB_EXEC: mk_cb,
                STUB_JQ_NUM:  mk_jq_num,
                0x02B44A80: mk_prof_begin,
                0x02B44B00: mk_simple("profEnd", 1),
                0x02A2B130: mk_simple("Renderer::drawPrep", 2),
                0x029B6B90: mk_simple("pushJobQueue", 6),
                0x02AD0ED0: mk_simple("mdl_drawPrep", 2),
                0x029B6C90: mk_simple("WorkerMgr::run", 1),
                0x029B6E40: mk_simple("WorkerMgr::sync", 1),
            }

        dr.run_diff(
            0x02B4E9A0,
            args_x=(SELF,),
            stubs=make_stubs(),
            check_mem=[(SELF, 0x500)],
            label=f"0x02b4e9a0[{idx}: {desc}]",
        )
    print(f"  [PASS] 0x02b4e9a0 (gsys::ModelScene::drawPrep): {len(cases)}/{len(cases)} Unicorn diff cases")


# ============================================================================
# Part B: Real 3-Thread Pthread SMP Concurrency & Determinism Stress Suite
# ============================================================================
SMP_HARNESS_C = r"""
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "acnh_perf_hooks.h"
#include "cpu.h"
#include "game_hot_hle.h"
#include "guest_mem.h"
#include "kernel.h"
#include "rt.h"
#include "wiiu_platform.h"

extern volatile uint32_t g_t22_render_smp_enable;
extern void game_hot_hle_t22_render_smp_register(void);
extern void game_hot_hle_t22_render_smp_shutdown(void);
extern void game_hot_hle_t22_render_smp_get_stats(uint32_t *out_fanouts, uint32_t *out_helper_steps);
extern void game_hot_hle_t22_render_smp_get_ext_stats(uint32_t *out_fanouts, uint32_t *out_step_waves,
                                                      uint32_t *out_dm_waves, uint32_t *out_helper_work,
                                                      uint32_t *out_serial_fb);
extern void game_hot_hle_t22_render_smp_get_diag(uint32_t *out_wave_fanouts,
                                                 uint32_t *out_intra_step_fanouts,
                                                 uint32_t *out_helper_methods);
extern void game_hot_hle_t22_render_smp_get_ced0_stats(uint32_t *out_ced0_calls,
                                                       uint32_t *out_ced0_widens,
                                                       uint32_t *out_ced0_gx2_masked,
                                                       uint32_t *out_e9a0_calls,
                                                       uint32_t out_dl_cores[3]);
extern void game_hot_hle_t22_render_smp_get_helper_cores(uint32_t out_hw[3],
                                                         uint32_t *out_coarse_splits);

void wiiu_log(const char *fmt, ...) { (void)fmt; }

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;
volatile uint32_t g_gx2_replaying = 0u;
volatile uint32_t g_gx2_fifo_pending = 0u;
volatile uint32_t g_audren_active = 0u;
volatile uint32_t g_heap_destroy_epoch = 1u;
volatile uint32_t g_scene_destroy_epoch = 1u;
bool g_gx2_is_real_wiiu = false;
AcnhC1Tel g_acnh_c1_tel;
AcnhC0Tel g_acnh_c0_tel;
AcnhC2Tel g_acnh_c2_tel;
static volatile uint32_t s_mock_q17_shd_clean_off = 0u;
bool acnh_perf_depth_shadow_clean_off_active(void) {
    return __atomic_load_n(&s_mock_q17_shd_clean_off, __ATOMIC_ACQUIRE) != 0u;
}
extern volatile uint32_t g_t22_depth_shadow_c2_enable;
extern int t22_try_dispatch_depth_shadow_c2(Cpu *c, uint64_t ds_obj,
                                            uint32_t draw_ctx_va, uint32_t view_va);
extern void t22_join_depth_shadow_c2_if_active(Cpu *c);
static uint64_t          s_shd_hook_ds_obj     = 0ull;
static uint32_t          s_shd_hook_view_va    = 0u;
static volatile uint32_t s_shd_hook_dispatched = 0u;
static volatile uint32_t s_shd_exec_core_mask  = 0u;
static volatile uint32_t s_shd_exec_calls      = 0u;

static volatile uint32_t s_jq_push_override_cur   = 0u;
static volatile uint32_t s_jq_push_override_calls = 0u;
static volatile uint32_t s_jq_push_override_seen[16];
void t12_set_jq_push_mask_override(uint32_t mask) {
    s_jq_push_override_cur = mask;
    s_jq_push_override_calls++;
}

// --- POSIX wiiu_platform implementation (real pthreads!) ---
struct WiiuMutex { pthread_mutex_t m; };
struct WiiuCond  { pthread_cond_t  c; };
struct WiiuThread {
    pthread_t pt;
    WiiuThreadFn fn;
    void *arg;
    int core;
};

static pthread_key_t s_core_key;
static pthread_once_t s_key_once = PTHREAD_ONCE_INIT;
static void init_keys(void) { pthread_key_create(&s_core_key, NULL); }

static void *thread_trampoline(void *p) {
    WiiuThread *t = (WiiuThread *)p;
    pthread_once(&s_key_once, init_keys);
    pthread_setspecific(s_core_key, (void *)(intptr_t)(t->core + 1));
    t->fn(t->arg);
    return NULL;
}

uint64_t wiiu_time_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

WiiuMutex *wiiu_mutex_create(void) {
    WiiuMutex *m = (WiiuMutex *)calloc(1, sizeof(WiiuMutex));
    pthread_mutex_init(&m->m, NULL);
    return m;
}
void wiiu_mutex_destroy(WiiuMutex *m) { pthread_mutex_destroy(&m->m); free(m); }
void wiiu_mutex_lock(WiiuMutex *m)    { pthread_mutex_lock(&m->m); }
void wiiu_mutex_unlock(WiiuMutex *m)  { pthread_mutex_unlock(&m->m); }

WiiuCond *wiiu_cond_create(void) {
    WiiuCond *cv = (WiiuCond *)calloc(1, sizeof(WiiuCond));
    pthread_cond_init(&cv->c, NULL);
    return cv;
}
void wiiu_cond_destroy(WiiuCond *cv)  { pthread_cond_destroy(&cv->c); free(cv); }
void wiiu_cond_broadcast(WiiuCond *cv){ pthread_cond_broadcast(&cv->c); }
bool wiiu_cond_timedwait_ns(WiiuCond *cv, WiiuMutex *m, uint64_t timeout_ns) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t ns = (uint64_t)ts.tv_nsec + timeout_ns;
    ts.tv_sec += (time_t)(ns / 1000000000ull);
    ts.tv_nsec = (long)(ns % 1000000000ull);
    int rc = pthread_cond_timedwait(&cv->c, &m->m, &ts);
    return rc != ETIMEDOUT;
}

WiiuThread *wiiu_thread_create(const char *name, WiiuThreadFn fn, void *arg,
                               size_t stack_size, int priority, int core_affinity) {
    (void)name; (void)stack_size; (void)priority;
    WiiuThread *t = (WiiuThread *)calloc(1, sizeof(WiiuThread));
    t->fn = fn;
    t->arg = arg;
    t->core = core_affinity;
    int rc = pthread_create(&t->pt, NULL, thread_trampoline, t);
    assert(rc == 0);
    return t;
}
void wiiu_thread_join(WiiuThread *t) { pthread_join(t->pt, NULL); free(t); }
void wiiu_thread_yield(void) { sched_yield(); }
void wiiu_sleep_ns(uint64_t ns) {
    struct timespec ts;
    ts.tv_sec  = (time_t)(ns / 1000000000ull);
    ts.tv_nsec = (long)(ns % 1000000000ull);
    nanosleep(&ts, NULL);
}
int wiiu_current_core(void) {
    pthread_once(&s_key_once, init_keys);
    intptr_t v = (intptr_t)pthread_getspecific(s_core_key);
    return v ? (int)(v - 1) : WIIU_CORE_MAIN;
}

// --- Guest bump allocator, kernel handles, and real multi-threaded LL/SC ---
static pthread_mutex_t s_alloc_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t s_bump_va = 0x05000000u;
static uint32_t s_next_handle = 0x100u;

uint64_t hle_try_alloc_guest(uint64_t size, uint64_t min_reserve) {
    (void)min_reserve;
    pthread_mutex_lock(&s_alloc_mu);
    uint32_t a = (s_bump_va + 63u) & ~63u;
    s_bump_va = a + (uint32_t)size;
    pthread_mutex_unlock(&s_alloc_mu);
    return (uint64_t)a;
}

uint32_t kernel_new_handle(KObject *o) {
    (void)o;
    return __atomic_fetch_add(&s_next_handle, 1u, __ATOMIC_SEQ_CST);
}

uint64_t ldx32(Cpu *c, uint64_t addr) {
    uint32_t v = __atomic_load_n((volatile uint32_t *)(c->mem + (uint32_t)addr), __ATOMIC_ACQUIRE);
    c->excl_addr = addr;
    c->excl_val  = v;
    return (uint64_t)v;
}
uint32_t stx32(Cpu *c, uint64_t addr, uint64_t val) {
    if (c->excl_addr != addr) return 1u;
    uint32_t expected = (uint32_t)c->excl_val;
    bool ok = __atomic_compare_exchange_n(
        (volatile uint32_t *)(c->mem + (uint32_t)addr),
        &expected, (uint32_t)val, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    c->excl_addr = 0;
    return ok ? 0u : 1u;
}

static struct { uint32_t pc; GuestFn fn; } s_overrides[16];
static uint32_t s_num_overrides = 0;
void hle_override(uint64_t pc, GuestFn fn, const char *name) {
    (void)name;
    for (uint32_t i = 0; i < s_num_overrides; i++) {
        if (s_overrides[i].pc == (uint32_t)pc) { s_overrides[i].fn = fn; return; }
    }
    s_overrides[s_num_overrides].pc = (uint32_t)pc;
    s_overrides[s_num_overrides].fn = fn;
    s_num_overrides++;
}

// ============================================================================
// Simulated Engine + Strict Per-Core DisplayListPool Collision Detector
// ============================================================================
#define SIM_ARENA_SIZE    (96u * 1024u * 1024u)
#define SIM_TLS_SLOT_VA   0x01001000u
#define SIM_TLS_SLOT_IDX  3u
#define SIM_EMPTY_OBJ_VA  0x01001100u
#define SIM_SS_VTBL_VA    0x01001200u
#define SIM_NVN_CALL_SLOT 0x01001300u

#define SIM_DISPLAY_VA    0x02000000u
#define SIM_DL_POOL_OBJ   0x02002000u
#define SIM_DL_ARR_VA     0x02010000u
#define SIM_DL_OBJS_VA    0x02040000u
#define SIM_CMD_ARENA_0   0x02200000u
#define SIM_CMD_ARENA_1   0x02300000u
#define SIM_CMD_ARENA_2   0x02400000u

#define SIM_LAYERS_VA     0x02800000u
#define SIM_STEPBUFS_VA   0x02840000u  // 12 layers * 24 steps * 0x820 B
#define SIM_DMS_VA        0x02C00000u  // DrawMethod structs + ptr arrays
#define SIM_SCENE_VA      0x03000000u
#define SIM_MD_VA         0x03200000u  // ModelScene::draw (0x02adea80) test structures

#define PC_GET_NUM_STEPS  0x00810010u
#define PC_GET_STEP_NAME  0x00810018u
#define PC_IS_SKIP_STEP   0x00810020u
#define PC_IS_SUBDRAW     0x00810028u
#define PC_PRE_DRAW       0x00810030u
#define PC_POST_DRAW      0x00810038u
#define PC_DRAW_METHOD    0x00810040u
#define PC_STATEFUL_METH  0x02AB4980u
#define PC_JQ_NUM_JOBS    0x00810050u
#define PC_SS_FMT         0x00810058u
#define PC_SCENE_CB       0x00810060u
#define PC_NVN_CALL_CMD   0x00810068u
#define PC_MD_PASS_DM     0x00810070u
#define PC_MD_CB_FALSE    0x00810078u
#define PC_MD_NON_WL      0x00810080u
#define PC_PRE_LARGE0     0x00810088u
#define PC_DELEGATE_INV   0x01032490u

static volatile uint32_t s_pre_large0_runs = 0u;
static volatile uint32_t s_pre_large0_seen_c4_at_run = 0u;
static volatile uint32_t s_pre_large0_seen_done_at_sync = 0u;
static volatile uint32_t s_pre_large0_watch_jq8 = 0u;

static volatile uint32_t s_core_arena_in_use[3] = {0, 0, 0};
static volatile uint32_t s_core_arena_collisions = 0;
static volatile uint32_t s_core_arena_cmd_pos[3] = {0, 0, 0};
static volatile uint32_t s_dl_alloc_counter = 0;
static volatile uint32_t s_stateful_active[16] = {0};
static volatile uint32_t s_any_dm_active[16] = {0};
static volatile uint32_t s_stateful_races = 0;
static volatile uint32_t s_stale_shader_mode_hits = 0;
static volatile uint32_t s_check_shader_mode_reset = 0;
static volatile uint32_t s_force_fail_helper_dl = 0;
static volatile uint32_t s_force_fail_helper_dl_mask = 0;
static volatile uint32_t s_stall_helper_cid = 0xffffffffu;
static volatile uint32_t s_stall_helper_entered = 0;
static volatile uint32_t s_release_stalled_helper = 0;
static volatile uint32_t s_stall_dm_va = 0;
static volatile uint32_t s_stall_dm_concurrent_hits = 0;

// W32 Late-Join simulation hooks (used by SMP Test 12)
static uint32_t s_lj_hook_layer_va   = 0u;
static uint32_t s_lj_hook_base_key   = 0u;
static uint32_t s_lj_worker_c2_va    = 0u;
static uint32_t s_lj_worker_c0_va    = 0u;
static volatile uint32_t s_lj_dm_counter = 0u;
static uint32_t s_lj_c2_wake_at_dm   = 0u;
static uint32_t s_lj_c0_wake_at_dm   = 0u;
static uint32_t s_lj_gx2_clear_at_dm = 0u;
// Wave N (Arch 4): Deterministic deadlock-free 3-way barrier for Test 13A late-join
static uint32_t          s_lj_sync_3way        = 0u;
static uint32_t          s_lj_iter_lj0         = 0u;
static volatile uint32_t s_lj_helper_seen_mask = 0u; // bit 1 = C0 (wrk1), bit 2 = C2 (wrk2)

static inline void sim_mark_worker_dormant(uint8_t *m, uint32_t wva) {
    le_st32(m + wva + 0x108u, 0u);          // mState = 0
    le_st32(m + wva + 0x128u, 0u);          // mQueueCount = 0
    le_st64(m + wva + 0x138u, 0ull);        // mCurJobQueue = 0
    __atomic_thread_fence(__ATOMIC_RELEASE);
    le_st32(m + wva + 0x158u + 0x20u, 2u);  // mFinishEvent = 2 (signaled)
}
static volatile uint64_t s_last_post_draw_dirty_tex = 0;
static volatile uint32_t s_work_iters = 500;
static volatile uint32_t s_stage11_seen_core_mask = 0u;
static volatile uint32_t s_scene_cb_seen_mask[16];
static volatile uint32_t s_c2_ev_clears    = 0u;
static volatile uint32_t s_c2_mq_pushes    = 0u;
static volatile uint32_t s_c2_latch_marks  = 0u;
static volatile uint32_t s_c2_latch_wakes  = 0u;
static volatile uint32_t s_c2_latch_ret    = 1u;
static volatile uint32_t s_prof_begin_calls = 0u;
static volatile uint32_t s_prof_end_calls   = 0u;
static volatile uint32_t s_stage0_e5c0_calls = 0u;
static volatile uint64_t s_stage0_e5c0_arg0  = 0ull;
static volatile uint32_t s_scene_cb0_push_wmgr = 0u;
static volatile uint32_t s_ae3c20_dispatch_calls = 0u;
static volatile uint32_t s_stage2_test_wrk0  = 0u;
static volatile uint32_t s_stage2_test_eff_jq = 0u;
static volatile uint32_t s_stage2_test_other_jq = 0u;
static volatile uint32_t s_test18_c0_layer   = 0u;
static volatile uint32_t s_test18_c0_ran     = 0u;
static volatile uint32_t s_test18_c0_fan_delta = 0u;
static Cpu              *s_test18_c0_cpu     = NULL;

void hle_nn_os_clear_light_event(Cpu *c) {
    uint32_t ev = (uint32_t)c->x[0];
    if (ev != 0u) le_st32(c->mem + ev, 0u);
    s_c2_ev_clears++;
}
void hle_sead_mq_push(Cpu *c) {
    (void)c;
    s_c2_mq_pushes++;
}
void t10_worker_latch_mark_signaled(uint32_t worker_va) {
    (void)worker_va;
    s_c2_latch_marks++;
}
uint32_t t10_worker_latch_try_wake(uint32_t worker_va) {
    (void)worker_va;
    if (s_c2_latch_ret != 0u) {
        s_c2_latch_wakes++;
        return 1u;
    }
    return 0u;
}
extern volatile uint32_t g_nvn_last_frame_draws;
extern volatile uint32_t g_t22_coarse_min_draws;
extern volatile uint32_t g_t22_stage8_isolate_min_draws;
extern volatile uint32_t g_t22_coarse_3way_min_draws;
extern volatile uint32_t g_t22_max_coarse_cands;
extern volatile uint32_t g_t22_md_min_shapes;
extern volatile uint32_t g_t22_defer_c0_middle;
extern volatile uint64_t g_t22_helper_timeout_ns;
extern void t22_notify_gx2_idle(void);
extern void game_hot_hle_t22_render_smp_get_quarantine_stats(uint32_t *out_qmask,
                                                             uint32_t *out_core_active_mask,
                                                             uint32_t *out_timeouts,
                                                             uint32_t *out_3way_splits);
extern void game_hot_hle_t22_render_smp_get_late_join_stats(uint32_t *out_late_joins);
extern void game_hot_hle_t22_render_smp_get_last_coarse_topo(uint32_t *out_bm,
                                                             uint32_t *out_bw,
                                                             uint32_t *out_bact);
extern void game_hot_hle_t22_render_smp_get_skip_diag(uint32_t *out_c2_busy,
                                                      uint32_t *out_c0_gx2,
                                                      uint32_t *out_bm0);
extern void game_hot_hle_t22_render_smp_get_md_stats(uint32_t *out_splits,
                                                     uint32_t *out_3way,
                                                     uint32_t *out_late_joins,
                                                     uint32_t *out_helper_items);
extern void game_hot_hle_t22_render_smp_get_empty_stage_skips(uint32_t *out_skips);
extern uint32_t game_hot_hle_t22_in_layer_fanout(void);
extern int  t22_try_parallel_model_draw(Cpu *c, uint32_t scene,
                                        uint32_t draw_ctx, uint32_t arg_va);
extern int  t22_try_active_list_smp(
    Cpu *c, uint32_t self_va, uint32_t draw_ctx_va,
    const uint32_t *nodes, uint32_t n_active, uint32_t pass_idx,
    void (*exec_slice_fn)(Cpu *c, uint32_t self_va, uint32_t draw_ctx_va,
                          const uint32_t *nodes, uint32_t lo, uint32_t hi,
                          uint32_t pass_idx));
static volatile uint32_t s_q5_28b70_calls   = 0u;
static volatile uint64_t s_q5_28b70_last_x0 = 0ull;
static volatile uint32_t s_q5_in_lf_seen    = 0u;
static volatile uint32_t s_q5_al_active     = 0u;
static uint32_t          s_q5_al_count      = 240u;
static uint32_t          s_q6_al_repeat     = 1u;
static volatile uint32_t s_q6_al_wake_armed = 0u;
static uint32_t          s_q6_al_wake_c2_va = 0u;
static uint32_t          s_q6_al_clear_gx2  = 0u;
static uint32_t          s_q6_al_work_iters = 200u;
static volatile uint32_t s_q6_md_wake_armed = 0u;
static uint32_t          s_q6_md_wake_c2_va = 0u;
static uint32_t          s_q6_md_clear_gx2  = 0u;
static uint32_t          s_q6_md_work_iters = 0u;
static volatile uint32_t s_q6_inner_offcore = 0u;
static uint32_t          s_q5_al_nodes[240];
void hle_game_02a28b70(Cpu *c) {
    s_q5_28b70_calls++;
    s_q5_28b70_last_x0 = c->x[0];
}
static void q5_al_exec_slice(Cpu *c, uint32_t self_va, uint32_t draw_ctx_va,
                             const uint32_t *nodes, uint32_t lo, uint32_t hi,
                             uint32_t pass_idx) {
    (void)self_va; (void)pass_idx;
    uint8_t *m      = c->mem;
    uint32_t cur_dl = le_ld32(m + draw_ctx_va + 0x10u);
    uint32_t buf    = le_ld32(m + cur_dl + 0x08u);
    uint32_t n      = le_ld32(m + cur_dl + 0x0Cu);
    uint64_t dt     = le_ld64(m + draw_ctx_va + 0x108u);
    uint32_t witers = s_q6_al_work_iters;
    for (uint32_t i = lo; i < hi; i++) {
        uint32_t idx = nodes[i];
        le_st32(m + buf + n * 4u, 0xA1000000u | idx);
        n++;
        dt |= (1ull << (idx & 63u));
        volatile uint32_t sink = idx;
        for (uint32_t k = 0u; k < witers; k++) sink = sink * 1664525u + 1013904223u;
        (void)sink;
    }
    le_st32(m + cur_dl + 0x0Cu, n);
    if (n > 0u) le_st8(m + cur_dl + 0x258u, 1u);
    le_st64(m + draw_ctx_va + 0x108u, dt);
    if (lo == 0u && __atomic_exchange_n(&s_q6_al_wake_armed, 0u, __ATOMIC_ACQ_REL) != 0u) {
        if (s_q6_al_wake_c2_va != 0u) {
            sim_mark_worker_dormant(m, s_q6_al_wake_c2_va);
        }
        if (s_q6_al_clear_gx2 != 0u) {
            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            t22_notify_gx2_idle();
        }
    }
}
static uint32_t s_jq_num_jobs = 3u;

// ModelScene::draw (Test 15C) & WorkerMgr empty-stage skip (Test 15D) harness state
static uint32_t          s_md_test_scene_va   = 0u;
static uint32_t          s_md_test_arg_va     = 0u;
static uint64_t          s_md_expected_rb_f8  = 0ull;
static volatile uint32_t s_md_fog_prewarms    = 0u;
static volatile uint32_t s_md_fog_offcore     = 0u;
static volatile uint32_t s_md_non_wl_offcore  = 0u;
static volatile uint32_t s_md_bad_rb_f8       = 0u;
static uint32_t          s_sim_real_wmgr      = 0u;
static uint32_t          s_wmgr_run_calls     = 0u;
static uint32_t          s_wmgr_sync_calls    = 0u;
static uint64_t          s_sim_wmgr_tick      = 0x0000100000000000ull;

static uint32_t sim_get_sead_core(const Cpu *c) {
    uint32_t tp = le_ld32(c->mem + (uint32_t)c->tpidrro + 0x1F8u);
    uint64_t v  = le_ld64(c->mem + tp + 0x80u + (SIM_TLS_SLOT_IDX << 3));
    assert(v >= 1 && v <= 3);
    return (uint32_t)(v - 1u);
}

// Simulated agl::lyr::RenderDisplay::beginDisplayList (0x02a29b80)
// Matches real ACNH DisplayListPool guest layout:
//   pool + cid*0x28 + 0x98: u32 cmd_pos (per-core bump offset)
//   pool + cid*0x28 + 0x9c: u32 cmd_cap (per-core ring capacity = 0x80000)
#define SIM_CMD_ARENA_CAP 0x80000u

static void sim_begin_dl(Cpu *c) {
    uint32_t cid  = sim_get_sead_core(c);
    uint32_t pool = (uint32_t)c->x[0];
    if ((s_force_fail_helper_dl != 0u && cid == 2u) ||
        ((s_force_fail_helper_dl_mask & (1u << cid)) != 0u)) {
        c->x[0] = 0xffffffffull;
        return;
    }
    uint32_t prev = __atomic_fetch_add(&s_core_arena_in_use[cid], 1u, __ATOMIC_ACQ_REL);
    if (prev != 0u) {
        __atomic_fetch_add(&s_core_arena_collisions, 1u, __ATOMIC_SEQ_CST);
    }
    uint32_t dctx = (uint32_t)c->x[1];
    uint32_t key  = (uint32_t)c->x[4];
    uint32_t slot = __atomic_fetch_add(&s_dl_alloc_counter, 1u, __ATOMIC_ACQ_REL);
    uint32_t dl   = SIM_DL_OBJS_VA + slot * 0x300u;
    memset(c->mem + dl, 0, 0x300u);
    le_st32(c->mem + dl + 0x25Cu, key);
    le_st32(c->mem + dl + 0x04u, cid);
    uint32_t base_arena = (cid == 0u) ? SIM_CMD_ARENA_0 : ((cid == 1u) ? SIM_CMD_ARENA_1 : SIM_CMD_ARENA_2);
    uint32_t pos = le_ld32(c->mem + pool + cid * 0x28u + 0x98u); // intentionally non-atomic (matches real DisplayListPool!)
    uint32_t cap = le_ld32(c->mem + pool + cid * 0x28u + 0x9Cu);
    assert(cap == 0u || pos < cap);
    le_st32(c->mem + dl + 0x08u, base_arena + pos);
    le_st32(c->mem + dl + 0x0Cu, 0u);
    le_st32(c->mem + dl + 0x24u, 0u);
    le_st8(c->mem + dl + 0x258u, 0u);
    // Attach DL to thread-private DrawContext copy (and bind embedded cmdbuf at dctx+0x110!)
    le_st64(c->mem + dctx + 0x10u, (uint64_t)dl);
    le_st64(c->mem + dctx + 0xC0u, (uint64_t)(dctx + 0x110u));
    le_st64(c->mem + dctx + 0xF0u, (uint64_t)dl);
    le_st32(c->mem + dctx + 0x110u, dl);
    c->x[0] = (uint64_t)slot;
}

// Simulated agl::lyr::RenderDisplay::endDisplayList (0x02a29d10)
static void sim_end_dl(Cpu *c) {
    uint32_t cid  = sim_get_sead_core(c);
    uint32_t pool = (uint32_t)c->x[0];
    uint32_t slot = (uint32_t)c->x[1];
    uint32_t dl   = SIM_DL_OBJS_VA + slot * 0x300u;
    if (le_ld32(c->mem + dl + 0x04u) != cid) {
        __atomic_fetch_add(&s_core_arena_collisions, 100u, __ATOMIC_SEQ_CST);
    }
    uint32_t nwords = le_ld32(c->mem + dl + 0x0Cu);
    le_st32(c->mem + dl + 0x24u, nwords * 64u); // used size watermark
    if ((le_ld8(c->mem + dl + 0x258u) & 1u) != 0u) {
        le_st64(c->mem + dl + 0x250u, 0x80000000ull | (uint64_t)dl); // valid NVNcommandHandle
    } else {
        le_st64(c->mem + dl + 0x250u, 0ull);
    }
    uint32_t pos = le_ld32(c->mem + pool + cid * 0x28u + 0x98u);
    uint32_t nxt = (pos + (nwords + 4u) * 4u + 3u) & ~3u;
    le_st32(c->mem + pool + cid * 0x28u + 0x98u, nxt);
    s_core_arena_cmd_pos[cid] = nxt;
    uint32_t prev = __atomic_fetch_sub(&s_core_arena_in_use[cid], 1u, __ATOMIC_ACQ_REL);
    if (prev != 1u) {
        __atomic_fetch_add(&s_core_arena_collisions, 1u, __ATOMIC_SEQ_CST);
    }
    c->x[0] = (uint64_t)dl;
}

// Simulated nvnCommandBufferCallCommands (flattens sub-DL handles in exact order into wrapper DL)
static void sim_nvn_call_commands(Cpu *c) {
    uint32_t cmdbuf_va  = (uint32_t)c->x[0];
    uint32_t num_h      = (uint32_t)c->x[1];
    uint32_t handles_va = (uint32_t)c->x[2];
    uint32_t dst_dl     = le_ld32(c->mem + cmdbuf_va);
    assert(dst_dl != 0u);
    uint32_t dst_buf    = le_ld32(c->mem + dst_dl + 0x08u);
    uint32_t dst_n      = le_ld32(c->mem + dst_dl + 0x0Cu);
    for (uint32_t i = 0; i < num_h; i++) {
        uint64_t h = le_ld64(c->mem + handles_va + i * 8u);
        assert((h & 0x80000000ull) != 0ull);
        uint32_t src_dl  = (uint32_t)(h & 0x7FFFFFFFull);
        uint32_t src_buf = le_ld32(c->mem + src_dl + 0x08u);
        uint32_t src_n   = le_ld32(c->mem + src_dl + 0x0Cu);
        for (uint32_t w = 0; w < src_n; w++) {
            le_st32(c->mem + dst_buf + dst_n * 4u, le_ld32(c->mem + src_buf + w * 4u));
            dst_n++;
        }
    }
    le_st32(c->mem + dst_dl + 0x0Cu, dst_n);
    if (dst_n > 0u) {
        le_st8(c->mem + dst_dl + 0x258u, 1u);
    }
}

// Simulated RenderInfo::init (0x02a2b710)
static void sim_rinfo_init(Cpu *c) {
    uint32_t ri   = (uint32_t)c->x[0];
    uint32_t dctx = (uint32_t)c->x[1];
    uint32_t layer= (uint32_t)c->x[6];
    memset(c->mem + ri, 0, 0x58u);
    le_st64(c->mem + ri + 0x08u, (uint64_t)dctx);
    le_st64(c->mem + ri + 0x20u, (uint64_t)layer);
    le_st64(c->mem + ri + 0x50u, (uint64_t)dctx); // real RenderInfo::draw_ctx is at +0x50
}

static inline bool sim_is_stateful_pc(uint32_t fn_pc) {
    return (fn_pc == PC_STATEFUL_METH ||
            fn_pc == 0x0175AB10u ||
            fn_pc == 0x0247B340u ||
            fn_pc == 0x02C806D0u ||
            fn_pc == 0x0176A660u);
}

// Execute one simulated DrawMethod delegate (invoked by BOTH hle_game_02a26100 AND Delegate1::invoke!)
static void sim_run_one_dm(Cpu *c, uint32_t dm, uint32_t ri) {
    if (dm == 0u || (le_ld8(c->mem + dm + 0x38u) & 1u) == 0u) return;
    uint32_t step  = le_ld32(c->mem + ri + 0x00u);
    uint32_t dctx  = le_ld32(c->mem + ri + 0x08u);
    uint32_t layer = le_ld32(c->mem + ri + 0x20u);
    uint32_t dl    = le_ld32(c->mem + dctx + 0x10u);
    uint32_t lidx  = le_ld32(c->mem + layer + 0x08u);
    uint32_t fn_pc = le_ld32(c->mem + dm + 0x3Cu + 0x10u);
    uint32_t param = le_ld32(c->mem + dm + 0x20u);
    uint32_t dm_j  = le_ld32(c->mem + dm + 0x24u);

    uint32_t lslot = lidx & 15u;
    // Audit #3 stall injection: stall ONE targeted helper core on its first DM until released,
    // and assert that Core 1 NEVER concurrently re-executes that same DM while helper is stalled!
    {
        uint32_t cur_cid = sim_get_sead_core(c);
        uint32_t stall_cid = __atomic_load_n(&s_stall_helper_cid, __ATOMIC_ACQUIRE);
        if (stall_cid < 3u) {
            if (cur_cid == stall_cid &&
                __atomic_exchange_n(&s_stall_helper_entered, 1u, __ATOMIC_ACQ_REL) == 0u) {
                __atomic_store_n(&s_stall_dm_va, dm, __ATOMIC_RELEASE);
                while (__atomic_load_n(&s_release_stalled_helper, __ATOMIC_ACQUIRE) == 0u) {
                    wiiu_sleep_ns(1000000ull);
                }
                __atomic_store_n(&s_stall_dm_va, 0u, __ATOMIC_RELEASE);
            } else if (cur_cid != stall_cid &&
                       __atomic_load_n(&s_stall_dm_va, __ATOMIC_ACQUIRE) == dm) {
                __atomic_fetch_add(&s_stall_dm_concurrent_hits, 1u, __ATOMIC_SEQ_CST);
            }
        }
    }
    bool is_stateful = sim_is_stateful_pc(fn_pc);
    if (s_q5_al_active != 0u && fn_pc == PC_MD_PASS_DM) {
        s_q5_in_lf_seen = game_hot_hle_t22_in_layer_fanout();
        uint32_t cnt = s_q5_al_count;
        uint32_t rep = s_q6_al_repeat;
        for (uint32_t rp = 0u; rp < rep; rp++) {
            int handled = 0;
            if (g_t22_render_smp_enable != 0u) {
                handled = t22_try_active_list_smp(c, 0x05500000u, dctx, s_q5_al_nodes, cnt, rp,
                                                  q5_al_exec_slice);
            }
            if (!handled) {
                q5_al_exec_slice(c, 0x05500000u, dctx, s_q5_al_nodes, 0u, cnt, rp);
            }
        }
        return;
    }
    if (fn_pc == 0x02B08CD4u || fn_pc == 0x016630A8u || fn_pc == 0x016632F4u ||
        fn_pc == 0x02B08C70u || fn_pc == 0x01662E90u) {
        if (sim_get_sead_core(c) != 0u) {
            __atomic_fetch_add(&s_q6_inner_offcore, 1u, __ATOMIC_SEQ_CST);
        }
    }
    if (fn_pc == PC_MD_PASS_DM && s_md_test_scene_va != 0u && s_md_test_arg_va != 0u) {
        // Simulated gsys::Layer3D::draw_ -> 0x02af1670 -> t22_try_parallel_model_draw()!
        // Bind a sentinel mBoundRenderBuffer at draw_ctx+0xf8 so we prove mid-pass DL reset preserves +0xf8!
        le_st64(c->mem + dctx + 0xF8u, s_md_expected_rb_f8);
        int handled = 0;
        if (g_t22_render_smp_enable != 0u) {
            handled = t22_try_parallel_model_draw(c, s_md_test_scene_va, dctx, s_md_test_arg_va);
        }
        if (!handled) {
            // Exact serial reference execution of the same item list into caller's open DL
            uint32_t list   = le_ld32(c->mem + s_md_test_arg_va + 0x10u);
            uint32_t w3     = le_ld32(c->mem + s_md_test_arg_va + 0x18u);
            uint32_t count  = le_ld32(c->mem + list + 0x3Cu);
            uint32_t iptr   = le_ld32(c->mem + list + 0x28u);
            uint32_t subm   = le_ld32(c->mem + s_md_test_arg_va + 0x2Cu);
            uint32_t fsub   = (subm != 0xFFFFu) ? 1u : 0u;
            uint32_t cur_dl = le_ld32(c->mem + dctx + 0x10u);
            uint32_t buf    = le_ld32(c->mem + cur_dl + 0x08u);
            uint32_t n      = le_ld32(c->mem + cur_dl + 0x0Cu);
            for (uint32_t i = 0u; i < count; i++) {
                uint32_t item = le_ld32(c->mem + iptr + (i << 3));
                if ((w3 & le_ld32(c->mem + item + 0x08u)) == 0u) continue;
                if (fsub != 0u && (uint32_t)le_ld16(c->mem + item + 0x16u) != subm) continue;
                uint32_t model = le_ld32(c->mem + item);
                uint32_t mid   = le_ld32(c->mem + model + 0x40u);
                uint32_t sidx  = ((uint32_t)le_ld8(c->mem + item + 0x15u) >> 4) & 7u;
                uint32_t cmd   = 0x5D000000u | ((mid & 0xFFFFu) << 4) | (sidx & 0xFu);
                le_st32(c->mem + buf + n * 4u, cmd);
                n++;
                le_st64(c->mem + dctx + 0x108u,
                        le_ld64(c->mem + dctx + 0x108u) | (1ull << (mid & 63u)));
            }
            le_st32(c->mem + cur_dl + 0x0Cu, n);
            if (n > 0u) le_st8(c->mem + cur_dl + 0x258u, 1u);
        }
        return;
    }
    if (is_stateful) {
        // Real Layer3D vtables (0x041ae918 / 0x040815e8 / 0x041c39d0) jump-table no-op on steps 3, 6, 8, >=10
        // (and on all steps != 2 when layer+0xd49 bit 3 is set!)
        uint32_t lvt = le_ld32(c->mem + layer);
        if (fn_pc == PC_STATEFUL_METH &&
            (lvt == 0x041AE918u || lvt == 0x040815E8u || lvt == 0x041C39D0u)) {
            bool is_noop = ((le_ld8(c->mem + layer + 0xD49u) & 8u) != 0u)
                ? (step != 2u)
                : (step > 9u || (((0x2B7u >> step) & 1u) == 0u));
            if (is_noop) return;
        }
        uint32_t prev_st  = __atomic_fetch_add(&s_stateful_active[lslot], 1u, __ATOMIC_SEQ_CST);
        uint32_t prev_any = __atomic_fetch_add(&s_any_dm_active[lslot], 1u, __ATOMIC_SEQ_CST);
        if (prev_st != 0u || prev_any != 0u) {
            __atomic_fetch_add(&s_stateful_races, 1u, __ATOMIC_SEQ_CST);
        }
        // If this is the FIRST DrawMethod executed in a fresh DisplayList, verify
        // draw_ctx+0x0f8 (cached shader ptr), +0x101 (mShaderMode), and +0x102 were reset to 0!
        if (s_check_shader_mode_reset != 0u && dl != 0u && le_ld32(c->mem + dl + 0x18u) == 0u) {
            if (le_ld8(c->mem + dctx + 0x101u) != 0u ||
                (g_t22_render_smp_enable != 0u &&
                 (le_ld64(c->mem + dctx + 0xF8u) != 0ull || le_ld8(c->mem + dctx + 0x102u) != 0u))) {
                __atomic_fetch_add(&s_stale_shader_mode_hits, 1u, __ATOMIC_SEQ_CST);
            }
        }
        if (dl != 0u) {
            le_st32(c->mem + dl + 0x18u, 1u);
        }
        // Mutate draw_ctx+0x80 (G-Buffer/RenderBuffer state), RenderInfo+0x40 (viewport/RB),
        // cached shader state (+0x0f8/+0x101/+0x102), and dirty texture bitmask (+0x108)!
        le_st32(c->mem + dctx + 0x80u, 0x5A000000u | (step << 8) | (dm_j & 0xFFu));
        le_st32(c->mem + ri   + 0x40u, 0xBE000000u | (step << 8) | (dm_j & 0xFFu));
        le_st64(c->mem + dctx + 0xF8u, 0xDEAD0000ull | (uint64_t)step);
        le_st8(c->mem + dctx + 0x101u, 1u);
        le_st8(c->mem + dctx + 0x102u, 1u);
        le_st64(c->mem + dctx + 0x108u,
                le_ld64(c->mem + dctx + 0x108u) | (1ull << ((step * 7u + dm_j) & 63u)));
        if (s_shd_hook_ds_obj != 0ull && sim_get_sead_core(c) == 0u &&
            __atomic_load_n(&s_shd_hook_dispatched, __ATOMIC_RELAXED) == 0u) {
            int ret = t22_try_dispatch_depth_shadow_c2(c, s_shd_hook_ds_obj, dctx, s_shd_hook_view_va);
            if (ret != 0) {
                __atomic_store_n(&s_shd_hook_dispatched, 1u, __ATOMIC_RELEASE);
                dl = le_ld32(c->mem + dctx + 0x10u);
            }
        }
        volatile uint32_t acc = 0;
        for (uint32_t k = 0; k < s_work_iters; k++) acc += k ^ step;
        (void)acc;
        __atomic_fetch_sub(&s_any_dm_active[lslot], 1u, __ATOMIC_SEQ_CST);
        __atomic_fetch_sub(&s_stateful_active[lslot], 1u, __ATOMIC_SEQ_CST);
    } else {
        __atomic_fetch_add(&s_any_dm_active[lslot], 1u, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&s_stateful_active[lslot], __ATOMIC_SEQ_CST) != 0u) {
            __atomic_fetch_add(&s_stateful_races, 1u, __ATOMIC_SEQ_CST);
        }
        // W32 Late-Join trigger: transition busy Core 2 / Core 0 sead::Workers (or GX2 replay) to dormant mid-Layer3D!
        if ((s_lj_worker_c2_va != 0u || s_lj_worker_c0_va != 0u || s_lj_gx2_clear_at_dm != 0u) &&
            step >= s_lj_c2_wake_at_dm) {
            uint32_t n_dm = __atomic_fetch_add(&s_lj_dm_counter, 1u, __ATOMIC_SEQ_CST) + 1u;
            if (s_lj_worker_c2_va != 0u && n_dm == 1u) {
                sim_mark_worker_dormant(c->mem, s_lj_worker_c2_va);
            }
            if (s_lj_worker_c0_va != 0u && n_dm == s_lj_c0_wake_at_dm) {
                sim_mark_worker_dormant(c->mem, s_lj_worker_c0_va);
            }
            if (s_lj_gx2_clear_at_dm != 0u && n_dm == s_lj_gx2_clear_at_dm) {
                __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            }
        }
        if (s_lj_sync_3way != 0u) {
            uint32_t cid = sim_get_sead_core(c); // 0=Caller(C1), 1=wrk1(C0), 2=wrk2(C2)
            if (cid != 0u) {
                // Record that this helper actually claimed & entered a chunk, then wait until the
                // OTHER helper also enters (prevents a fast Core 2 from draining Chunks 2..5 before
                // Core 0 wakes!). Bounded 200 ms cap guarantees zero hang on regression.
                __atomic_fetch_or(&s_lj_helper_seen_mask, (1u << cid), __ATOMIC_SEQ_CST);
                for (uint32_t w = 0u; w < 2000u &&
                     (__atomic_load_n(&s_lj_helper_seen_mask, __ATOMIC_ACQUIRE) & 0x6u) != 0x6u; w++) {
                    wiiu_sleep_ns(100000ull);
                }
            } else {
                // Once BOTH helpers have been woken by t22_claim_coarse_helpers (lj >= lj0 + 2),
                // hold Caller in its current chunk (with >=2 chunks still unclaimed in coarse_next_chunk!)
                // until BOTH C0 and C2 have claimed a chunk and set bits 1 & 2!
                uint32_t lj_now = 0u;
                game_hot_hle_t22_render_smp_get_late_join_stats(&lj_now);
                if (lj_now >= s_lj_iter_lj0 + 2u) {
                    for (uint32_t w = 0u; w < 2000u &&
                         (__atomic_load_n(&s_lj_helper_seen_mask, __ATOMIC_ACQUIRE) & 0x6u) != 0x6u; w++) {
                        wiiu_sleep_ns(100000ull);
                    }
                }
            }
        }
        // Verify first DrawMethod in any fresh DisplayList sees +0x0f8/+0x101/+0x102 == 0!
        if (s_check_shader_mode_reset != 0u && dl != 0u && le_ld32(c->mem + dl + 0x18u) == 0u) {
            if (le_ld8(c->mem + dctx + 0x101u) != 0u ||
                (g_t22_render_smp_enable != 0u &&
                 (le_ld64(c->mem + dctx + 0xF8u) != 0ull || le_ld8(c->mem + dctx + 0x102u) != 0u))) {
                __atomic_fetch_add(&s_stale_shader_mode_hits, 1u, __ATOMIC_SEQ_CST);
            }
        }
        if (dl != 0u) {
            le_st32(c->mem + dl + 0x18u, 1u);
        }
        // Simulate gsys::ModelUnit::draw mutating cached shader state & dirty texture bitmask
        le_st64(c->mem + dctx + 0xF8u, 0xCAFE0000ull | (uint64_t)dm_j);
        le_st8(c->mem + dctx + 0x101u, 1u);
        le_st8(c->mem + dctx + 0x102u, 1u);
        le_st64(c->mem + dctx + 0x108u,
                le_ld64(c->mem + dctx + 0x108u) | (1ull << ((step * 7u + dm_j) & 63u)));
    }

    // Mix draw_ctx+0x80 AND RenderInfo+0x40 into command word to PROVE full state cloning!
    uint32_t ctx_tag = le_ld32(c->mem + dctx + 0x80u);
    uint32_t ri_tag  = le_ld32(c->mem + ri   + 0x40u);
    volatile uint32_t acc = 0x811c9dc5u ^ (lidx * 131u) ^ (step * 17u) ^ param ^ ctx_tag ^ ri_tag;
    for (uint32_t k = 0; k < s_work_iters; k++) {
        acc = (acc ^ (k + step)) * 16777619u;
    }
    if ((param & 0x80000000u) == 0u && dl != 0u) {
        uint32_t buf = le_ld32(c->mem + dl + 0x08u);
        uint32_t n   = le_ld32(c->mem + dl + 0x0Cu);
        uint32_t cmd = ((lidx & 0xFu) << 28) | ((step & 0xFFu) << 20) |
                       ((dm_j & 0xFu) << 16) | ((acc ^ param) & 0xFFFFu);
        le_st32(c->mem + buf + n * 4u, cmd);
        le_st32(c->mem + dl + 0x0Cu, n + 1u);
        le_st8(c->mem + dl + 0x258u, 1u);
    }

    if (!is_stateful) {
        __atomic_fetch_sub(&s_any_dm_active[lslot], 1u, __ATOMIC_SEQ_CST);
    }
}

// Simulated RenderStep::execute (0x02a26100)
void hle_game_02a26100(Cpu *c) {
    uint32_t layer = (uint32_t)c->x[0];
    uint32_t ri    = (uint32_t)c->x[1];
    uint32_t step  = le_ld32(c->mem + ri + 0x00u);

    uint32_t buf_arr  = le_ld32(c->mem + layer + 0xB8u);
    uint32_t step_buf = buf_arr + step * 0x820u;
    if ((le_ld8(c->mem + step_buf + 0x818u) & 1u) == 0u) return;

    // Invoke real layer->vtbl[+0x50] (preStep, e.g. Layer3D 0x02ab4090 -> draw_ctx+0x101 = 0)
    uint32_t lvt    = le_ld32(c->mem + layer);
    uint64_t fn_pre = (lvt != 0u) ? le_ld64(c->mem + lvt + 0x50u) : 0x010019C0ull;
    if (fn_pre != 0x010019C0ull) {
        c->x[0] = (uint64_t)layer;
        c->x[1] = (uint64_t)ri;
        c->pc   = fn_pre;
        rt_dispatch(c);
    }

    uint32_t count = le_ld32(c->mem + step_buf + 0x08u);
    uint32_t ptr   = le_ld32(c->mem + step_buf + 0x10u);

    for (uint32_t j = 0; j < count; j++) {
        uint32_t dm = le_ld32(c->mem + ptr + (j << 3));
        sim_run_one_dm(c, dm, ri);
    }
}

typedef struct { uint32_t jq_off; uint32_t core_mask; } PushRec;
static PushRec  s_pushes[16];
static uint32_t s_num_pushes = 0;

void hle_game_029b6c90(Cpu *c) {
    s_wmgr_run_calls++;
    if (s_pre_large0_watch_jq8 != 0u && c->x[30] == 0x02B4D584ull) {
        s_pre_large0_seen_c4_at_run = le_ld32(c->mem + s_pre_large0_watch_jq8 + 0xC4u);
    }
    if (s_sim_real_wmgr != 0u) {
        uint8_t *m    = c->mem;
        uint32_t self = (uint32_t)c->x[0];
        if (le_ld8(m + self + 0x8Cu) == 0u) {
            le_st32(m + self + 0x90u, le_ld32(m + self + 0x90u) + 1u);
            s_sim_wmgr_tick += 100ull;
            le_st64(m + self + 0x98u, s_sim_wmgr_tick);
        }
    }
}
void hle_game_029b6e40(Cpu *c) {
    s_wmgr_sync_calls++;
    if (s_pre_large0_watch_jq8 != 0u && c->x[30] == 0x02B4D58Cull) {
        s_pre_large0_seen_done_at_sync = le_ld32(c->mem + s_pre_large0_watch_jq8 + 0x70u);
    }
    if (s_sim_real_wmgr != 0u) {
        uint8_t *m    = c->mem;
        uint32_t self = (uint32_t)c->x[0];
        uint32_t warr = le_ld32(m + self + 0x70u);
        if (le_ld8(m + self + 0x8Du) == 0u && le_ld8(m + self + 0x8Cu) == 0u && warr != 0u) {
            uint32_t w0 = le_ld32(m + warr);
            if (w0 != 0u) {
                // Exact empty sead::Worker::proc_ (0x029b7460) updates for worker[0]
                le_st32(m + w0 + 0x148u, le_ld32(m + w0 + 0x148u) + 1u);
                s_sim_wmgr_tick += 100ull;
                le_st64(m + w0 + 0x150u, s_sim_wmgr_tick);
                le_st64(m + w0 + 0x138u, 0ull);
                le_st64(m + w0 + 0x140u, 0ull);
                le_st32(m + w0 + 0x108u, 0u);
            }
        }
        le_st32(m + self + 0x88u, 0u);
    }
    if (s_lj_hook_layer_va != 0u && c->x[30] == 0x02B4D58Cull) {
        uint64_t saved_x0 = c->x[0], saved_x1 = c->x[1], saved_x2 = c->x[2], saved_pc = c->pc;
        c->x[0] = SIM_DISPLAY_VA;
        c->x[1] = s_lj_hook_layer_va;
        c->x[2] = s_lj_hook_base_key;
        c->pc   = 0x02A282F0ull;
        rt_dispatch(c);
        c->x[0] = saved_x0; c->x[1] = saved_x1; c->x[2] = saved_x2; c->pc = saved_pc;
    }
}

void rt_dispatch(Cpu *c) {
    uint32_t pc = (uint32_t)c->pc;
    for (uint32_t i = 0; i < s_num_overrides; i++) {
        if (s_overrides[i].pc == pc) { s_overrides[i].fn(c); return; }
    }
    switch (pc) {
        case 0x02A29B80u: sim_begin_dl(c); return;
        case 0x02A29D10u: sim_end_dl(c); return;
        case 0x02A2B710u: sim_rinfo_init(c); return;
        case 0x02A26100u: hle_game_02a26100(c); return;
        case 0x02AA1200u: {
            uint32_t cid  = sim_get_sead_core(c);
            uint32_t dctx = (uint32_t)c->x[1];
            uint32_t dl   = (dctx != 0u) ? le_ld32(c->mem + dctx + 0x10u) : 0u;
            uint64_t t_end = wiiu_time_ns() + 3000ull;
            volatile uint32_t acc = 0u;
            do {
                for (uint32_t k = 0u; k < 2000u; k++) acc += k ^ cid;
            } while (wiiu_time_ns() < t_end);
            (void)acc;
            if (dl != 0u) {
                uint32_t buf = le_ld32(c->mem + dl + 0x08u);
                uint32_t n   = le_ld32(c->mem + dl + 0x0Cu);
                le_st32(c->mem + buf + n * 4u, 0x5AD00000u | cid);
                le_st32(c->mem + dl + 0x0Cu, n + 1u);
                le_st8(c->mem + dl + 0x258u, 1u);
            }
            __atomic_fetch_or(&s_shd_exec_core_mask, (1u << cid), __ATOMIC_SEQ_CST);
            __atomic_fetch_add(&s_shd_exec_calls, 1u, __ATOMIC_SEQ_CST);
            return;
        }
        case PC_NVN_CALL_CMD: sim_nvn_call_commands(c); return;
        case PC_DELEGATE_INV: {
            uint32_t dm = (uint32_t)c->x[0] - 0x3Cu;
            uint32_t ri = (uint32_t)c->x[1];
            sim_run_one_dm(c, dm, ri);
            return;
        }
        case 0x02AB4090u: {
            // Exact Layer3D::preStep (0x02ab4090 -> 0x029c36d0): resets draw_ctx+0x101 = 0!
            uint32_t ri   = (uint32_t)c->x[1];
            uint32_t dctx = le_ld32(c->mem + ri + 0x50u);
            if (dctx != 0u) {
                le_st8(c->mem + dctx + 0x101u, 0u);
            }
            return;
        }
        case 0x02AB40D0u:
        case 0x02AB40E0u:
        case 0x02AB40F0u:
        case 0x0247AB00u:
        case 0x0247AB10u:
        case 0x0247AB20u:
        case 0x0247AB30u:
            return;
        case 0x029C3350u: memset(c->mem + (uint32_t)c->x[0], 0, 0x110u); return;
        case 0x029C33F0u: return;
        case 0x029A9960u: return;
        case 0x02A26080u: return;
        case 0x02A261F0u: return;
        case 0x010019C0u: return;
        case PC_GET_NUM_STEPS:
            c->x[0] = (uint64_t)le_ld32(c->mem + (uint32_t)c->x[0] + 0xB0u);
            return;
        case PC_GET_STEP_NAME: {
            uint32_t sret = (uint32_t)c->x[8];
            le_st64(c->mem + sret + 0, SIM_SS_VTBL_VA);
            le_st64(c->mem + sret + 8, 0x03910000ull + (uint32_t)c->x[1]);
            return;
        }
        case PC_IS_SKIP_STEP: {
            uint32_t layer = (uint32_t)c->x[0];
            uint32_t step  = (uint32_t)c->x[1];
            c->x[0] = (uint64_t)((le_ld32(c->mem + layer + 0xD0u) >> step) & 1u);
            return;
        }
        case PC_IS_SUBDRAW: {
            uint32_t layer = (uint32_t)c->x[0];
            uint32_t step  = (uint32_t)c->x[1];
            c->x[0] = (uint64_t)((le_ld32(c->mem + layer + 0xD4u) >> step) & 1u);
            return;
        }
        case PC_PRE_DRAW:
        case PC_POST_DRAW: {
            uint32_t ri   = (uint32_t)c->x[1];
            uint32_t dctx = le_ld32(c->mem + ri + 0x08u);
            uint32_t dl   = le_ld32(c->mem + dctx + 0x10u);
            if (pc == PC_PRE_DRAW && dctx != 0u) {
                le_st64(c->mem + dctx + 0x108u, 0ull);
            } else if (pc == PC_POST_DRAW && dctx != 0u) {
                __atomic_store_n(&s_last_post_draw_dirty_tex, le_ld64(c->mem + dctx + 0x108u), __ATOMIC_RELEASE);
            }
            if (dl != 0u) {
                uint32_t buf = le_ld32(c->mem + dl + 0x08u);
                uint32_t n   = le_ld32(c->mem + dl + 0x0Cu);
                le_st32(c->mem + buf + n * 4u, (pc == PC_PRE_DRAW) ? 0xAA000001u : 0xBB000002u);
                le_st32(c->mem + dl + 0x0Cu, n + 1u);
                le_st8(c->mem + dl + 0x258u, 1u);
            }
            return;
        }
        case PC_JQ_NUM_JOBS:
            c->x[0] = (uint64_t)s_jq_num_jobs;
            return;
        case 0x029B6B90u: {
            uint32_t jq = (uint32_t)c->x[2];
            uint32_t cm = (uint32_t)c->x[3];
            if (jq >= SIM_SCENE_VA + 0x800u && s_num_pushes < 16u) {
                s_pushes[s_num_pushes].jq_off = jq - (SIM_SCENE_VA + 0x800u);
                s_pushes[s_num_pushes].core_mask = cm;
                s_num_pushes++;
            }
            return;
        }
        case PC_MD_CB_FALSE:
            c->x[0] = 0ull;
            return;
        case PC_PRE_LARGE0:
            s_pre_large0_runs++;
            if (s_test18_c0_layer != 0u && s_test18_c0_cpu != NULL) {
                uint32_t fa0 = 0u, hs0 = 0u, fa1 = 0u, hs1 = 0u;
                game_hot_hle_t22_render_smp_get_stats(&fa0, &hs0);
                s_test18_c0_cpu->x[0] = SIM_DISPLAY_VA;
                s_test18_c0_cpu->x[1] = (uint64_t)s_test18_c0_layer;
                s_test18_c0_cpu->x[2] = 0x24000ull;
                s_test18_c0_cpu->pc   = 0x02A282F0ull;
                rt_dispatch(s_test18_c0_cpu);
                game_hot_hle_t22_render_smp_get_stats(&fa1, &hs1);
                s_test18_c0_fan_delta = fa1 - fa0;
                s_test18_c0_ran++;
            }
            return;
        case 0x02AE3BF0u:
        case 0x02AE3C20u:
            __atomic_fetch_add(&s_ae3c20_dispatch_calls, 1u, __ATOMIC_SEQ_CST);
            c->x[0] = 0ull;
            return;
        case 0x02ADF3E0u: {
            // Lazy fog/env UBO pre-warm: MUST run only on caller core 0 before helpers wake!
            if (sim_get_sead_core(c) != 0u) {
                __atomic_fetch_add(&s_md_fog_offcore, 1u, __ATOMIC_SEQ_CST);
            }
            uint32_t sc   = (uint32_t)c->x[0];
            uint32_t fidx = (uint32_t)c->x[1];
            uint32_t arr  = le_ld32(c->mem + sc + 0x390u);
            uint32_t cnt  = le_ld32(c->mem + sc + 0x388u);
            uint32_t ent  = (cnt > fidx) ? (arr + fidx * 0xB8u) : arr;
            le_st8(c->mem + ent + 0xB0u, (uint8_t)(le_ld8(c->mem + ent + 0xB0u) & ~1u));
            __atomic_fetch_add(&s_md_fog_prewarms, 1u, __ATOMIC_SEQ_CST);
            return;
        }
        case 0x02ADC100u:
            return;
        case 0x02ADC220u: {
            uint32_t ctx = (uint32_t)c->x[0];
            uint32_t ptr = (uint32_t)c->x[1];
            le_st8(c->mem + ctx + 0x32u, le_ld8(c->mem + ptr));
            return;
        }
        case 0x02AE7B10u:
        case 0x02ADBA50u:
        case PC_MD_NON_WL: {
            uint32_t model = (uint32_t)c->x[0];
            uint32_t ctx   = (uint32_t)c->x[1];
            uint32_t sidx  = (uint32_t)c->x[2];
            if ((pc == PC_MD_NON_WL || pc == 0x02ADBA50u) && sim_get_sead_core(c) != 0u) {
                __atomic_fetch_add(&s_md_non_wl_offcore, 1u, __ATOMIC_SEQ_CST);
            }
            uint32_t dctx = le_ld32(c->mem + ctx + 0x18u);
            uint32_t dl   = le_ld32(c->mem + dctx + 0x10u);
            if (s_md_expected_rb_f8 != 0ull && le_ld64(c->mem + dctx + 0xF8u) != s_md_expected_rb_f8) {
                __atomic_fetch_add(&s_md_bad_rb_f8, 1u, __ATOMIC_SEQ_CST);
            }
            if (s_check_shader_mode_reset != 0u && dl != 0u && le_ld32(c->mem + dl + 0x18u) == 0u) {
                if (le_ld8(c->mem + dctx + 0x101u) != 0u || le_ld8(c->mem + dctx + 0x102u) != 0u) {
                    __atomic_fetch_add(&s_stale_shader_mode_hits, 1u, __ATOMIC_SEQ_CST);
                }
            }
            if (dl != 0u) {
                le_st32(c->mem + dl + 0x18u, 1u);
                le_st8(c->mem + dctx + 0x101u, 1u);
                le_st8(c->mem + dctx + 0x102u, 1u);
                uint32_t mid = le_ld32(c->mem + model + 0x40u);
                uint32_t buf = le_ld32(c->mem + dl + 0x08u);
                uint32_t n   = le_ld32(c->mem + dl + 0x0Cu);
                uint32_t cmd = 0x5D000000u | ((mid & 0xFFFFu) << 4) | (sidx & 0xFu);
                le_st32(c->mem + buf + n * 4u, cmd);
                le_st32(c->mem + dl + 0x0Cu, n + 1u);
                le_st8(c->mem + dl + 0x258u, 1u);
                le_st64(c->mem + dctx + 0x108u,
                        le_ld64(c->mem + dctx + 0x108u) | (1ull << (mid & 63u)));
                uint32_t mw = s_q6_md_work_iters;
                if (mw != 0u) {
                    volatile uint32_t sink = mid;
                    for (uint32_t k = 0u; k < mw; k++) sink = sink * 1664525u + 1013904223u;
                    (void)sink;
                }
                if (sim_get_sead_core(c) == 0u &&
                    __atomic_exchange_n(&s_q6_md_wake_armed, 0u, __ATOMIC_ACQ_REL) != 0u) {
                    if (s_q6_md_wake_c2_va != 0u) {
                        sim_mark_worker_dormant(c->mem, s_q6_md_wake_c2_va);
                    }
                    if (s_q6_md_clear_gx2 != 0u) {
                        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
                        t22_notify_gx2_idle();
                    }
                }
            }
            return;
        }
        case PC_SS_FMT:
            return;
        case PC_SCENE_CB: {
            uint32_t st = (uint32_t)c->x[1];
            uint32_t cm_ptr = le_ld32(c->mem + 0x04319908u);
            if (st < 16u) {
                s_scene_cb_seen_mask[st] = (cm_ptr != 0u) ? le_ld32(c->mem + cm_ptr) : 0u;
                s_jq_push_override_seen[st] = s_jq_push_override_cur;
            }
            if (st == 0u && s_scene_cb0_push_wmgr != 0u) {
                le_st32(c->mem + s_scene_cb0_push_wmgr + 0x88u, 1u);
            }
            return;
        }
        case 0x02B44A80u:
            s_prof_begin_calls++;
            return;
        case 0x02B44B00u:
            s_prof_end_calls++;
            return;
        case 0x029B6380u:
            return;
        case 0x02B4E5C0u:
            s_stage0_e5c0_calls++;
            s_stage0_e5c0_arg0 = c->x[0];
            return;
        case 0x02AD0C80u:
            return;
        case 0x02B52030u: {
            if (s_stage2_test_wrk0 != 0u) {
                uint32_t buf = le_ld32(c->mem + s_stage2_test_wrk0 + 0x118u);
                le_st32(c->mem + s_stage2_test_wrk0 + 0x124u, 0u);
                le_st32(c->mem + s_stage2_test_wrk0 + 0x128u, 2u);
                le_st64(c->mem + buf + 0x00u, (uint64_t)s_stage2_test_other_jq);
                le_st64(c->mem + buf + 0x08u, (uint64_t)s_stage2_test_eff_jq);
            }
            return;
        }
        case 0x02AC4220u:
        case 0x02AD0CD0u:
        case 0x02AD0D50u:
        case 0x02AD0DB0u:
        case 0x02AD0E10u:
        case 0x02A2AC80u:
            return;
        case 0x02AD0E70u: {
            uint32_t cm_ptr = le_ld32(c->mem + 0x04319908u);
            s_stage11_seen_core_mask = (cm_ptr != 0u) ? le_ld32(c->mem + cm_ptr) : 0u;
            return;
        }
        case 0x02A2B0C0u:
        case 0x02A2B130u:
        case 0x02AD0ED0u:
            return;
        default:
            fprintf(stderr, "UNHANDLED rt_dispatch pc=0x%08x\n", pc);
            abort();
    }
}

typedef struct {
    uint32_t key;
    uint32_t nwords;
    uint32_t words[512];
} DlSnap;

typedef struct {
    uint32_t count;
    uint32_t watermark;
    DlSnap   dls[512];
} FrameSnap;

// Real unstable binary max-HeapSort matching sead::PtrArrayImpl::heapSort (0x02a09530):
// if any two DisplayLists ever shared a duplicate sort_key, HeapSort would scramble their
// relative order just like real ACNH!
static void sim_heapsort_dls(DlSnap *a, uint32_t n) {
    if (n < 2u) return;
    for (int32_t start = (int32_t)(n / 2u) - 1; start >= 0; start--) {
        uint32_t root = (uint32_t)start;
        for (;;) {
            uint32_t child = root * 2u + 1u;
            if (child >= n) break;
            if (child + 1u < n && a[child].key < a[child + 1u].key) child++;
            if (a[root].key < a[child].key) {
                DlSnap tmp = a[root]; a[root] = a[child]; a[child] = tmp;
                root = child;
            } else {
                break;
            }
        }
    }
    for (uint32_t end = n - 1u; end > 0u; end--) {
        DlSnap tmp = a[0]; a[0] = a[end]; a[end] = tmp;
        uint32_t root = 0u;
        for (;;) {
            uint32_t child = root * 2u + 1u;
            if (child >= end) break;
            if (child + 1u < end && a[child].key < a[child + 1u].key) child++;
            if (a[root].key < a[child].key) {
                DlSnap t2 = a[root]; a[root] = a[child]; a[child] = t2;
                root = child;
            } else {
                break;
            }
        }
    }
}

static void capture_frame_snap(uint8_t *m, uint32_t display, uint32_t layer,
                               FrameSnap *out, bool sort_by_key) {
    memset(out, 0, sizeof(*out));
    uint32_t cnt = le_ld32(m + display + 0xC28u);
    assert(cnt <= 512u);
    out->count = cnt;
    out->watermark = layer ? le_ld32(m + layer + 0xC0u) : 0u;
    uint32_t arr = le_ld32(m + display + 0xC30u);
    for (uint32_t i = 0; i < cnt; i++) {
        uint32_t dl = le_ld32(m + arr + i * 8u);
        out->dls[i].key = le_ld32(m + dl + 0x25Cu);
        uint32_t nw = le_ld32(m + dl + 0x0Cu);
        assert(nw <= 512u);
        out->dls[i].nwords = nw;
        uint32_t buf = le_ld32(m + dl + 0x08u);
        for (uint32_t w = 0; w < nw; w++) {
            out->dls[i].words[w] = le_ld32(m + buf + w * 4u);
        }
    }
    if (sort_by_key && cnt > 1u) {
        sim_heapsort_dls(out->dls, cnt);
    }
}

// Compare two FrameSnaps for 100% bit-identical flat depth-1 GPU command stream:
//   1. Strictly increasing unique sort_keys (safe for unstable heapSort 0x02a09530!)
//   2. Optional sort_key range check [key_lo .. key_hi] (proves no bleed into next layer!)
//   3. Exact layer+0xc0 watermark match (when check_watermark == true)
//   4. 100% bit-identical concatenated GPU command word stream!
static int compare_gpu_streams(const FrameSnap *ser, const FrameSnap *smp,
                               bool check_watermark, uint32_t key_lo, uint32_t key_hi,
                               const char *tag, uint32_t frame) {
    if (check_watermark && ser->watermark != smp->watermark) {
        fprintf(stderr, "%s frame=%u WATERMARK MISMATCH: ser=%u vs smp=%u\n",
                tag, frame, ser->watermark, smp->watermark);
        return -1;
    }
    for (uint32_t i = 0; i < smp->count; i++) {
        uint32_t k = smp->dls[i].key;
        if (i > 0u && k <= smp->dls[i - 1u].key) {
            fprintf(stderr, "%s frame=%u NON-MONOTONIC/DUPLICATE sort_key at dl[%u]: prev=0x%x cur=0x%x\n",
                    tag, frame, i, smp->dls[i - 1u].key, k);
            return -2;
        }
        if (key_hi != 0u && (k < key_lo || k > key_hi)) {
            fprintf(stderr, "%s frame=%u sort_key OUT OF LAYER STRIDE at dl[%u]: 0x%x not in [0x%x..0x%x]\n",
                    tag, frame, i, k, key_lo, key_hi);
            return -3;
        }
    }
    static uint32_t ser_flat[65536];
    static uint32_t smp_flat[65536];
    uint32_t ser_n = 0u, smp_n = 0u;
    for (uint32_t i = 0; i < ser->count; i++) {
        for (uint32_t w = 0; w < ser->dls[i].nwords; w++) {
            assert(ser_n < 65536u);
            ser_flat[ser_n++] = ser->dls[i].words[w];
        }
    }
    for (uint32_t i = 0; i < smp->count; i++) {
        for (uint32_t w = 0; w < smp->dls[i].nwords; w++) {
            assert(smp_n < 65536u);
            smp_flat[smp_n++] = smp->dls[i].words[w];
        }
    }
    if (ser_n != smp_n) {
        fprintf(stderr, "%s frame=%u GPU STREAM LEN MISMATCH: ser=%u vs smp=%u (dls %u vs %u)\n",
                tag, frame, ser_n, smp_n, ser->count, smp->count);
        return -4;
    }
    for (uint32_t i = 0; i < ser_n; i++) {
        if (ser_flat[i] != smp_flat[i]) {
            fprintf(stderr, "%s frame=%u GPU STREAM WORD[%u] MISMATCH: ser=0x%08x vs smp=0x%08x\n",
                    tag, frame, i, ser_flat[i], smp_flat[i]);
            return -5;
        }
    }
    return 0;
}

static void setup_caller_cpu(Cpu *c, KThread *kt, uint8_t *m, uint32_t sw_core,
                             uint32_t tls_va, uint32_t sp_va) {
    memset(c, 0, sizeof(*c));
    memset(kt, 0, sizeof(*kt));
    kt->core = (int)sw_core;
    c->mem = m;
    c->thread = kt;
    c->tpidrro = tls_va;
    c->sp = sp_va;
    uint32_t tp = tls_va + 0x400u;
    le_st64(m + tls_va + 0x1F8u, tp);
    le_st64(m + tp + 0x80u + (SIM_TLS_SLOT_IDX << 3), (uint64_t)(sw_core + 1u));
}

static uint32_t build_layer(uint8_t *m, uint32_t layer_idx, uint32_t nsteps,
                            uint32_t seed, bool inject_stateful) {
    uint32_t layer   = SIM_LAYERS_VA + layer_idx * 0x400u;
    uint32_t lvtbl   = layer + 0x200u;
    uint32_t stepbuf = SIM_STEPBUFS_VA + layer_idx * (24u * 0x820u);
    uint32_t dm_base = SIM_DMS_VA + layer_idx * 0x10000u;

    memset(m + layer, 0, 0x400u);
    memset(m + stepbuf, 0, nsteps * 0x820u);
    memset(m + dm_base, 0, 0x10000u);

    le_st64(m + layer + 0x00u, lvtbl);
    le_st32(m + layer + 0x08u, layer_idx);
    le_st8(m + layer + 0x89u, 0x04u); // push finished DLs to display+0xc30
    le_st32(m + layer + 0xB0u, nsteps);
    le_st64(m + layer + 0xB8u, stepbuf);
    le_st32(m + layer + 0xC0u, 0u);
    le_st32(m + layer + 0xD0u, 0x00000002u); // step 1 skipped
    le_st32(m + layer + 0xD4u, 0x00000004u); // step 2 is subdraw

    le_st64(m + lvtbl + 0x20u, PC_GET_NUM_STEPS);
    le_st64(m + lvtbl + 0x28u, PC_GET_STEP_NAME);
    le_st64(m + lvtbl + 0x48u, PC_PRE_DRAW);
    le_st64(m + lvtbl + 0x50u, 0x010019C0ull);
    le_st64(m + lvtbl + 0x58u, 0x010019C0ull);
    le_st64(m + lvtbl + 0x60u, 0x010019C0ull);
    le_st64(m + lvtbl + 0x68u, 0x010019C0ull);
    le_st64(m + lvtbl + 0x70u, PC_POST_DRAW);
    le_st64(m + lvtbl + 0x78u, PC_IS_SKIP_STEP);
    le_st64(m + lvtbl + 0x80u, PC_IS_SUBDRAW);

    uint32_t dm_cursor = 0u;
    uint32_t dlg_vtbl  = dm_base + 0xF000u;
    le_st64(m + dlg_vtbl, 0x01032490ull); // standard Delegate1::invoke

    for (uint32_t s = 0; s < nsteps; s++) {
        uint32_t sb = stepbuf + s * 0x820u;
        uint32_t nmeth = 1u + ((seed + s * 3u) % 4u);
        uint32_t ptr_arr = dm_base + 0x8000u + s * 0x80u;
        le_st8(m + sb + 0x818u, 1u);
        le_st32(m + sb + 0x08u, nmeth);
        le_st64(m + sb + 0x10u, ptr_arr);

        for (uint32_t k = 0; k < nmeth; k++) {
            uint32_t dm = dm_base + dm_cursor * 0x80u;
            dm_cursor++;
            le_st64(m + ptr_arr + k * 8u, dm);
            le_st8(m + dm + 0x38u, 1u); // active
            le_st64(m + dm + 0x3Cu + 0x00u, dlg_vtbl);
            uint32_t fn_pc = PC_DRAW_METHOD;
            if (inject_stateful && s == 3u && k == 0u) {
                fn_pc = PC_STATEFUL_METH;
            }
            le_st64(m + dm + 0x3Cu + 0x10u, fn_pc);
            uint32_t param = (seed * 31u + s * 7u + k);
            if (((seed + s) % 5u) == 0u) param |= 0x80000000u; // ~20% empty DLs
            le_st32(m + dm + 0x20u, param);
            le_st32(m + dm + 0x24u, k);
        }
    }
    return layer;
}

// Build exact gsys::Layer3D wave-partitioned pattern:
//   11 steps (0..10) with stateful 0x02ab4980 at steps {0, 2, 4, 5, 7, 9}:
//   - Step 0: stateful (CalcView) + 1 stateless DM
//   - Step 1: heavy standalone stateless step (12..20 DMs) between stateful 0 and 2!
//   - Step 2: stateful (BG) + 10 stateless DMs after it!
//   - Step 3: stateless step (4..8 DMs)
//   - Step 4: HEAVY MIXED step (Opa): [4 stateless DMs] -> [0x02ab4980] -> [24..40 stateless DMs]
//   - Step 5: HEAVY MIXED step (Xlu): [0x02ab4980] -> [16..28 stateless DMs] -> [0x02ab4980] -> [8 stateless DMs]
//   - Step 6: stateless step (6 DMs)
//   - Step 7: stateful (PostEffect) ONLY (1 DM, pure barrier!)
//   - Step 8: stateless step (5 DMs)
//   - Step 9: stateful (FinalImage) ONLY
//   - Step 10: stateless step (10 DMs)
//   Also supports `use_real_layer3d_vtbl` (0x041AE918 with 0x02ab4980 registered in ALL 11 steps,
//   matching real Layer3D::initialize -> 0x02a24f40!) and `use_alt_ret_hooks` (0x0247AB00..30).
static uint32_t build_layer3d_wave_pattern_pc(uint8_t *m, uint32_t layer_idx, uint32_t seed,
                                              bool pure_stateful_only, bool use_real_layer3d_vtbl,
                                              bool use_alt_ret_hooks, uint32_t stateful_pc) {
    const uint32_t nsteps = 11u;
    uint32_t layer   = SIM_LAYERS_VA + layer_idx * 0x400u;
    uint32_t lvtbl   = use_real_layer3d_vtbl ? 0x041AE918u : (layer + 0x200u);
    uint32_t stepbuf = SIM_STEPBUFS_VA + layer_idx * (24u * 0x820u);
    uint32_t dm_base = SIM_DMS_VA + layer_idx * 0x40000u;

    memset(m + layer, 0, 0x400u);
    memset(m + stepbuf, 0, nsteps * 0x820u);
    memset(m + dm_base, 0, 0x40000u);

    le_st64(m + layer + 0x00u, lvtbl);
    le_st32(m + layer + 0x08u, layer_idx);
    le_st8(m + layer + 0x89u, 0x04u);
    le_st32(m + layer + 0xB0u, nsteps);
    le_st64(m + layer + 0xB8u, stepbuf);
    le_st32(m + layer + 0xC0u, 0u);
    le_st32(m + layer + 0xD0u, 0u); // no skipped steps (tests ALL 11 steps!)
    le_st32(m + layer + 0xD4u, 0u);

    le_st64(m + lvtbl + 0x20u, PC_GET_NUM_STEPS);
    le_st64(m + lvtbl + 0x28u, PC_GET_STEP_NAME);
    le_st64(m + lvtbl + 0x48u, PC_PRE_DRAW);
    if (use_real_layer3d_vtbl) {
        le_st64(m + lvtbl + 0x50u, 0x02AB4090ull);
        le_st64(m + lvtbl + 0x58u, 0x02AB40D0ull);
        le_st64(m + lvtbl + 0x60u, 0x02AB40E0ull);
        le_st64(m + lvtbl + 0x68u, 0x02AB40F0ull);
    } else if (use_alt_ret_hooks) {
        le_st64(m + lvtbl + 0x50u, 0x0247AB00ull);
        le_st64(m + lvtbl + 0x58u, 0x0247AB10ull);
        le_st64(m + lvtbl + 0x60u, 0x0247AB20ull);
        le_st64(m + lvtbl + 0x68u, 0x0247AB30ull);
    } else {
        le_st64(m + lvtbl + 0x50u, 0x010019C0ull);
        le_st64(m + lvtbl + 0x58u, 0x010019C0ull);
        le_st64(m + lvtbl + 0x60u, 0x010019C0ull);
        le_st64(m + lvtbl + 0x68u, 0x010019C0ull);
    }
    le_st64(m + lvtbl + 0x70u, PC_POST_DRAW);
    le_st64(m + lvtbl + 0x78u, PC_IS_SKIP_STEP);
    le_st64(m + lvtbl + 0x80u, PC_IS_SUBDRAW);

    uint32_t dm_cursor = 0u;
    uint32_t dlg_vtbl  = dm_base + 0x3F000u;
    le_st64(m + dlg_vtbl, PC_DELEGATE_INV);

    // Exact Layer3D stateful mask: steps {0, 2, 4, 5, 7, 9}
    const uint32_t stateful_step_mask = (1u << 0) | (1u << 2) | (1u << 4) |
                                        (1u << 5) | (1u << 7) | (1u << 9);

    for (uint32_t s = 0; s < nsteps; s++) {
        uint32_t sb      = stepbuf + s * 0x820u;
        uint32_t ptr_arr = dm_base + 0x20000u + s * 0x400u;
        uint32_t nmeth   = 0u;
        if (pure_stateful_only) {
            nmeth = 1u;
        } else {
            switch (s) {
                case 0:  nmeth = 2u; break;
                case 1:  nmeth = 12u + (seed % 9u); break;
                case 2:  nmeth = 11u; break;
                case 3:  nmeth = 4u + (seed % 5u); break;
                case 4:  nmeth = 29u + (seed % 17u); break; // heavy Opa mixed!
                case 5:  nmeth = 26u + (seed % 13u); break; // heavy Xlu double-barrier mixed!
                case 6:  nmeth = 6u; break;
                case 7:  nmeth = 1u; break; // pure barrier
                case 8:  nmeth = 5u; break;
                case 9:  nmeth = 1u; break; // pure barrier
                default: nmeth = 10u; break;
            }
        }
        le_st8(m + sb + 0x818u, 1u);
        le_st32(m + sb + 0x08u, nmeth);
        le_st64(m + sb + 0x10u, ptr_arr);

        for (uint32_t k = 0; k < nmeth; k++) {
            uint32_t dm = dm_base + dm_cursor * 0x80u;
            dm_cursor++;
            le_st64(m + ptr_arr + k * 8u, dm);
            // Sprinkle ~10% inactive DMs inside heavy steps to exercise balanced active slicing
            uint8_t active = (!pure_stateful_only && nmeth >= 10u && k > 4u && ((k + seed) % 11u) == 0u) ? 0u : 1u;
            uint32_t fn_pc = PC_DRAW_METHOD;
            if (pure_stateful_only) {
                fn_pc = stateful_pc;
                active = 1u;
            } else if (use_real_layer3d_vtbl && k == 0u) {
                // Real Layer3D::initialize pushes 0x02ab4980 into ALL 11 steps!
                fn_pc = stateful_pc;
                active = 1u;
            } else if ((stateful_step_mask >> s) & 1u) {
                if ((s == 4u && k == 4u) ||
                    (s == 5u && (k == 0u || k == 16u)) ||
                    (s != 4u && s != 5u && k == 0u)) {
                    fn_pc = stateful_pc;
                    active = 1u;
                }
            }
            le_st8(m + dm + 0x38u, active);
            le_st64(m + dm + 0x3Cu + 0x00u, dlg_vtbl);
            le_st64(m + dm + 0x3Cu + 0x10u, fn_pc);
            uint32_t param = (seed * 37u + s * 13u + k * 5u);
            if (!pure_stateful_only && s == 6u && (seed % 3u) == 0u) {
                param |= 0x80000000u; // empty DL step
            }
            le_st32(m + dm + 0x20u, param);
            le_st32(m + dm + 0x24u, k);
        }
    }
    return layer;
}

static uint32_t build_layer3d_wave_pattern(uint8_t *m, uint32_t layer_idx, uint32_t seed,
                                           bool pure_stateful_only, bool use_real_layer3d_vtbl,
                                           bool use_alt_ret_hooks) {
    return build_layer3d_wave_pattern_pc(m, layer_idx, seed, pure_stateful_only,
                                         use_real_layer3d_vtbl, use_alt_ret_hooks,
                                         PC_STATEFUL_METH);
}

static void reset_display(uint8_t *m, uint32_t dflags) {
    memset(m + SIM_DISPLAY_VA, 0, 0x1000u);
    le_st8(m + SIM_DISPLAY_VA + 0x08u, 1u);
    le_st64(m + SIM_DISPLAY_VA + 0x6D8u, SIM_DL_POOL_OBJ);
    le_st32(m + SIM_DISPLAY_VA + 0x710u, dflags);
    le_st32(m + SIM_DISPLAY_VA + 0xC28u, 0u);
    le_st64(m + SIM_DISPLAY_VA + 0xC30u, SIM_DL_ARR_VA);
    memset(m + SIM_DL_ARR_VA, 0, 0x2000u);
    memset(m + SIM_DL_POOL_OBJ, 0, 0x200u);
    for (uint32_t cid = 0u; cid < 3u; cid++) {
        le_st32(m + SIM_DL_POOL_OBJ + cid * 0x28u + 0x98u, 0u);
        le_st32(m + SIM_DL_POOL_OBJ + cid * 0x28u + 0x9Cu, SIM_CMD_ARENA_CAP);
    }
    s_dl_alloc_counter = 0;
    s_core_arena_cmd_pos[0] = 0;
    s_core_arena_cmd_pos[1] = 0;
    s_core_arena_cmd_pos[2] = 0;
}

typedef struct {
    uint8_t *m;
    uint32_t sw_core;
    uint32_t nlayers;
    volatile uint32_t *next_layer;
    uint32_t layer_vas[12];
} QueueWorkerArg;

static void queue_worker_fn(void *vp) {
    QueueWorkerArg *a = (QueueWorkerArg *)vp;
    Cpu c;
    KThread kt;
    uint32_t tls_va = 0x04A00000u + a->sw_core * 0x4000u;
    uint32_t sp_va  = 0x04B00000u + a->sw_core * 0x8000u + 0x7000u;
    setup_caller_cpu(&c, &kt, a->m, a->sw_core, tls_va, sp_va);

    for (;;) {
        uint32_t li = __atomic_fetch_add(a->next_layer, 1u, __ATOMIC_ACQ_REL);
        if (li >= a->nlayers) break;
        c.x[0] = SIM_DISPLAY_VA;
        c.x[1] = a->layer_vas[li];
        c.x[2] = 0xFFFFu + li * 0x102u;
        c.pc   = 0x02A282F0ull;
        rt_dispatch(&c);
    }
}

int main(void) {
    uint8_t *m = (uint8_t *)calloc(1, SIM_ARENA_SIZE);
    assert(m != NULL);
    g_guest_base = m;
    g_guest_arena = m;
    g_guest_arena_size = SIM_ARENA_SIZE;

    // Wire GOTs
    le_st64(m + 0x042D2198u, SIM_TLS_SLOT_VA);
    le_st32(m + SIM_TLS_SLOT_VA, SIM_TLS_SLOT_IDX);
    le_st64(m + 0x042D0668u, SIM_SS_VTBL_VA - 0x10u);
    le_st64(m + 0x042D07A8u, SIM_EMPTY_OBJ_VA);
    le_st64(m + SIM_EMPTY_OBJ_VA + 0x08u, 0x03900001ull);
    le_st64(m + 0x042E71C8u, SIM_NVN_CALL_SLOT);
    le_st64(m + SIM_NVN_CALL_SLOT, PC_NVN_CALL_CMD);
    // Populate base agl::lyr::Layer per-TU ARM64 `ret` stubs (0x0247ab00..30)
    le_st32(m + 0x0247AB00u, 0xD65F03C0u);
    le_st32(m + 0x0247AB10u, 0xD65F03C0u);
    le_st32(m + 0x0247AB20u, 0xD65F03C0u);
    le_st32(m + 0x0247AB30u, 0xD65F03C0u);

    game_hot_hle_t22_render_smp_register();

    Cpu main_cpu;
    KThread main_kt;
    setup_caller_cpu(&main_cpu, &main_kt, m, 0u, 0x04900000u, 0x04940000u);

    uint32_t dctx_va = 0x04950000u;
    memset(m + dctx_va, 0, 0x200u);

    // ------------------------------------------------------------------------
    // SMP Test 1: 60 frames of 3-Core Per-RenderStep Fan-Out (4..24 steps)
    // ------------------------------------------------------------------------
    s_core_arena_collisions = 0;
    for (uint32_t f = 0; f < 60u; f++) {
        uint32_t nsteps = 4u + (f % 21u); // 4..24 steps
        uint32_t layer  = build_layer(m, 0u, nsteps, f + 1u, false);

        // Serial reference
        reset_display(m, 0x1008u);
        le_st32(m + layer + 0xC0u, 0u);
        g_t22_render_smp_enable = 0u;
        main_cpu.x[0] = SIM_DISPLAY_VA;
        main_cpu.x[1] = dctx_va;
        main_cpu.x[2] = layer;
        main_cpu.x[3] = 6ull;
        main_cpu.x[4] = 0ull;
        main_cpu.x[5] = 1ull; // alloc_dl = 1
        main_cpu.x[6] = 0x10000ull;
        main_cpu.pc   = 0x02A27FE0ull;
        rt_dispatch(&main_cpu);
        FrameSnap serial_snap;
        capture_frame_snap(m, SIM_DISPLAY_VA, layer, &serial_snap, false);

        // 3-Core SMP fan-out
        reset_display(m, 0x1008u);
        le_st32(m + layer + 0xC0u, 0u);
        g_t22_render_smp_enable = 1u;
        main_cpu.x[0] = SIM_DISPLAY_VA;
        main_cpu.x[1] = dctx_va;
        main_cpu.x[2] = layer;
        main_cpu.x[3] = 6ull;
        main_cpu.x[4] = 0ull;
        main_cpu.x[5] = 1ull;
        main_cpu.x[6] = 0x10000ull;
        main_cpu.pc   = 0x02A27FE0ull;
        rt_dispatch(&main_cpu);
        FrameSnap smp_snap;
        capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp_snap, false);

        if (memcmp(&serial_snap, &smp_snap, sizeof(FrameSnap)) != 0) {
            fprintf(stderr, "SMP Test 1 MISMATCH frame=%u nsteps=%u: ser cnt=%u wm=%u vs smp cnt=%u wm=%u\n",
                    f, nsteps, serial_snap.count, serial_snap.watermark, smp_snap.count, smp_snap.watermark);
            return 1;
        }
    }
    uint32_t fanouts = 0, helper_steps = 0;
    game_hot_hle_t22_render_smp_get_stats(&fanouts, &helper_steps);
    if (s_core_arena_collisions != 0u || fanouts != 60u || helper_steps == 0u) {
        fprintf(stderr, "SMP Test 1 FAILED: collisions=%u fanouts=%u helper_steps=%u\n",
                s_core_arena_collisions, fanouts, helper_steps);
        return 2;
    }
    printf("  [PASS] SMP Test 1 (60 frames 3-Core Per-RenderStep Fan-Out): fanouts=%u helper_steps=%u collisions=0 100%% bit-identical order\n",
           fanouts, helper_steps);

    // ------------------------------------------------------------------------
    // SMP Test 2: Pure-stateful layer (ONLY 0x02ab4980 at every step) -> safe serial fallback
    // ------------------------------------------------------------------------
    uint32_t fanouts_before = fanouts;
    s_stateful_races = 0;
    for (uint32_t f = 0; f < 10u; f++) {
        uint32_t layer = build_layer3d_wave_pattern(m, 0u, f + 99u, true, false, false);

        reset_display(m, 0x1008u);
        memset(m + dctx_va, 0, 0x200u);
        g_t22_render_smp_enable = 0u;
        main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = dctx_va; main_cpu.x[2] = layer;
        main_cpu.x[3] = 6ull; main_cpu.x[4] = 0ull; main_cpu.x[5] = 1ull; main_cpu.x[6] = 0x10000ull;
        main_cpu.pc   = 0x02A27FE0ull;
        rt_dispatch(&main_cpu);
        FrameSnap ser;
        capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ser, false);

        reset_display(m, 0x1008u);
        memset(m + dctx_va, 0, 0x200u);
        le_st32(m + layer + 0xC0u, 0u);
        g_t22_render_smp_enable = 1u;
        main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = dctx_va; main_cpu.x[2] = layer;
        main_cpu.x[3] = 6ull; main_cpu.x[4] = 0ull; main_cpu.x[5] = 1ull; main_cpu.x[6] = 0x10000ull;
        main_cpu.pc   = 0x02A27FE0ull;
        rt_dispatch(&main_cpu);
        FrameSnap smp;
        capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp, false);

        if (memcmp(&ser, &smp, sizeof(FrameSnap)) != 0) {
            fprintf(stderr, "SMP Test 2 FAILED: pure-stateful mismatch\n");
            return 3;
        }
    }
    game_hot_hle_t22_render_smp_get_stats(&fanouts, &helper_steps);
    if (fanouts != fanouts_before || s_stateful_races != 0u) {
        fprintf(stderr, "SMP Test 2 FAILED: expected serial fallback! fanouts=%u/%u races=%u\n",
                fanouts, fanouts_before, s_stateful_races);
        return 4;
    }
    printf("  [PASS] SMP Test 2 (Pure-stateful 0x02ab4980 safe serial fallback): 10/10 fallbacks, 0 races, 100%% bit-identical\n");

    // ------------------------------------------------------------------------
    // SMP Test 3: Exact Layer3D Wave-Partitioned + Intra-Step Flat DM Fan-Out!
    //   120 frames via full drawLayer (0x02a282f0) rotating across ALL 5 stateful
    //   applyRenderBuffer PCs (0x02ab4980, 0x0175ab10, 0x0247b340, 0x02c806d0,
    //   0x0176a660) at steps {0, 2, 4, 5, 7, 9}, with heavy stateless draws in
    //   between AND inside mixed steps 4 & 5!
    //   Proves:
    //     - ZERO duplicate sort_keys across ALL DLs (Pre + steps/chunks + Post)!
    //     - "Pre" strictly first at base_key, "Post" strictly last <= base_key+0x101!
    //     - 100% bit-identical GPU command order, post-stateful draw_ctx propagation,
    //       0 arena collisions, 0 stateful/stateless overlap races!
    // ------------------------------------------------------------------------
    {
        static const uint32_t k_stateful_pcs[5] = {
            PC_STATEFUL_METH, 0x0175AB10u, 0x0247B340u, 0x02C806D0u, 0x0176A660u
        };
        uint32_t f_pre = 0, sw_pre = 0, dw_pre = 0, hw_pre = 0, fb_pre = 0;
        game_hot_hle_t22_render_smp_get_ext_stats(&f_pre, &sw_pre, &dw_pre, &hw_pre, &fb_pre);
        s_core_arena_collisions = 0;
        s_stateful_races = 0;

        for (uint32_t f = 0; f < 120u; f++) {
            uint32_t st_pc = k_stateful_pcs[f % 5u];
            uint32_t layer = build_layer3d_wave_pattern_pc(m, 0u, f + 1u, false, false, (f & 1u) != 0u, st_pc);
            uint32_t base_key = 0xFFFFu + (f % 7u) * 0x102u;

            reset_display(m, 0x1008u);
            g_t22_render_smp_enable = 0u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer; main_cpu.x[2] = base_key;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            FrameSnap ser;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ser, true);

            reset_display(m, 0x1008u);
            le_st32(m + layer + 0xC0u, 0u);
            g_t22_render_smp_enable = 1u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer; main_cpu.x[2] = base_key;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            FrameSnap smp;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp, true);

            if (compare_gpu_streams(&ser, &smp, true, base_key, base_key + 0x101u, "SMP Test 3", f) != 0) {
                return 7;
            }
            // Explicitly assert "Pre" is strictly FIRST at base_key and "Post" is strictly LAST!
            if (smp.count < 2u ||
                smp.dls[0].key != base_key || smp.dls[0].words[0] != 0xAA000001u ||
                smp.dls[smp.count - 1u].words[0] != 0xBB000002u ||
                smp.dls[smp.count - 1u].key <= smp.dls[smp.count - 2u].key ||
                smp.dls[smp.count - 1u].key > base_key + 0x101u) {
                fprintf(stderr, "SMP Test 3 frame=%u PRE/POST ORDER BUG: count=%u first=(0x%x,0x%x) last=(0x%x,0x%x)\n",
                        f, smp.count, smp.dls[0].key, smp.dls[0].words[0],
                        smp.dls[smp.count - 1u].key, smp.dls[smp.count - 1u].words[0]);
                return 7;
            }
        }

        uint32_t f_post = 0, sw_post = 0, dw_post = 0, hw_post = 0, fb_post = 0;
        game_hot_hle_t22_render_smp_get_ext_stats(&f_post, &sw_post, &dw_post, &hw_post, &fb_post);
        uint32_t d_dw = dw_post - dw_pre;
        uint32_t d_hw = hw_post - hw_pre;
        if (s_core_arena_collisions != 0u || s_stateful_races != 0u || d_dw < 120u || d_hw == 0u) {
            fprintf(stderr, "SMP Test 3 FAILED: collisions=%u races=%u dm_waves=%u helper_work=%u\n",
                    s_core_arena_collisions, s_stateful_races, d_dw, d_hw);
            return 8;
        }
        printf("  [PASS] SMP Test 3 (120 frames Layer3D all-5-stateful-PCs {0,2,4,5,7,9} + mixed flat DM fan-out + Pre/Post keys): dm_waves=%u helper_work=%u collisions=0 races=0 100%% unique keys & bit-identical\n",
               d_dw, d_hw);
    }

    // ------------------------------------------------------------------------
    // SMP Test 4: Real Layer3D vtable (0x041AE918, 0x02ab4980 registered on ALL 11 steps)
    //   + Symmetric 3-Core Caller Test (Core 0, Core 1, Core 2 all popping Layer3D so
    //     the 3rd helper on sw_core=0 [Wii U Core 1] actively joins!)
    // ------------------------------------------------------------------------
    {
        uint32_t f_pre = 0, sw_pre = 0, dw_pre = 0, hw_pre = 0, fb_pre = 0;
        game_hot_hle_t22_render_smp_get_ext_stats(&f_pre, &sw_pre, &dw_pre, &hw_pre, &fb_pre);
        s_core_arena_collisions = 0;
        s_stateful_races = 0;

        Cpu core_cpus[3];
        KThread core_kts[3];
        for (uint32_t cid = 0; cid < 3u; cid++) {
            setup_caller_cpu(&core_cpus[cid], &core_kts[cid], m, cid,
                             0x04A00000u + cid * 0x4000u,
                             0x04B00000u + cid * 0x8000u + 0x7000u);
        }

        for (uint32_t f = 0; f < 30u; f++) {
            uint32_t caller_cid = f % 3u; // rotates across sw_core 0 (Core 1), 1 (Core 0), 2 (Core 2)!
            Cpu *cc = &core_cpus[caller_cid];
            uint32_t layer = build_layer3d_wave_pattern(m, 0u, f + 500u, false, true, false);
            uint32_t base_key = 0xFFFFu + 3u * 0x102u;

            reset_display(m, 0x1008u);
            g_t22_render_smp_enable = 0u;
            cc->x[0] = SIM_DISPLAY_VA; cc->x[1] = layer; cc->x[2] = base_key;
            cc->pc   = 0x02A282F0ull;
            rt_dispatch(cc);
            FrameSnap ser;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ser, true);

            reset_display(m, 0x1008u);
            le_st32(m + layer + 0xC0u, 0u);
            g_t22_render_smp_enable = 1u;
            cc->x[0] = SIM_DISPLAY_VA; cc->x[1] = layer; cc->x[2] = base_key;
            cc->pc   = 0x02A282F0ull;
            rt_dispatch(cc);
            FrameSnap smp;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp, true);

            if (compare_gpu_streams(&ser, &smp, true, base_key, base_key + 0x101u, "SMP Test 4", f) != 0) {
                return 9;
            }
            if (smp.count < 2u ||
                smp.dls[0].key != base_key || smp.dls[0].words[0] != 0xAA000001u ||
                smp.dls[smp.count - 1u].words[0] != 0xBB000002u ||
                smp.dls[smp.count - 1u].key > base_key + 0x101u) {
                fprintf(stderr, "SMP Test 4 frame=%u caller=%u PRE/POST ORDER BUG\n", f, caller_cid);
                return 9;
            }
        }

        uint32_t f_post = 0, sw_post = 0, dw_post = 0, hw_post = 0, fb_post = 0;
        game_hot_hle_t22_render_smp_get_ext_stats(&f_post, &sw_post, &dw_post, &hw_post, &fb_post);
        if (s_core_arena_collisions != 0u || s_stateful_races != 0u || (dw_post - dw_pre) < 30u || (hw_post - hw_pre) == 0u) {
            fprintf(stderr, "SMP Test 4 FAILED: collisions=%u races=%u dm_waves=%u helper_work=%u\n",
                    s_core_arena_collisions, s_stateful_races, dw_post - dw_pre, hw_post - hw_pre);
            return 10;
        }
        printf("  [PASS] SMP Test 4 (30 frames real Layer3D vtable 0x041ae918 across ALL 3 caller cores 0/1/2): dm_waves=%u helper_work=%u collisions=0 races=0 100%% unique keys & bit-identical\n",
               dw_post - dw_pre, hw_post - hw_pre);
    }

    // ------------------------------------------------------------------------
    // SMP Test 5: Bottleneck A (ModelScene::calc 0x7 widening) + 3 concurrent
    //             worker pthreads draining 20 frames x 12 mixed layers!
    // ------------------------------------------------------------------------
    {
        uint32_t self     = SIM_SCENE_VA;
        uint32_t wmgr     = SIM_SCENE_VA + 0x600u;
        uint32_t renderer = SIM_SCENE_VA + 0x800u;
        uint32_t jq_vt    = SIM_SCENE_VA + 0xF00u;
        uint32_t prof     = SIM_SCENE_VA + 0xF40u;
        uint32_t warr     = SIM_SCENE_VA + 0xF80u;
        uint32_t jarr     = SIM_SCENE_VA + 0xFA0u;
        uint32_t gots     = SIM_SCENE_VA + 0x1000u;

        memset(m + SIM_SCENE_VA, 0, 0x1200u);
        le_st64(m + 0x0431A6E8u, gots + 0x00u); le_st64(m + gots + 0x00u, prof);
        le_st64(m + SIM_SS_VTBL_VA + 0x18u, PC_SS_FMT);
        le_st64(m + 0x042E8158u, gots + 0x10u); le_st64(m + gots + 0x10u, renderer);
        le_st64(m + 0x042E8AA0u, gots + 0x20u); le_st64(m + gots + 0x20u, 0ull);
        le_st64(m + 0x042E7DB8u, gots + 0x28u); le_st64(m + gots + 0x28u, 0ull);
        le_st64(m + 0x0431A7B0u, gots + 0x30u); le_st64(m + gots + 0x30u, 0ull);
        le_st64(m + 0x04319908u, gots + 0x38u); le_st32(m + gots + 0x38u, 7u);

        le_st64(m + renderer + 0x1A8u, jq_vt);
        le_st64(m + renderer + 0x270u, jq_vt);
        le_st64(m + renderer + 0x338u, jq_vt);
        le_st64(m + jq_vt + 0x10u, PC_JQ_NUM_JOBS);

        le_st32(m + wmgr + 0x68u, 3u); // 3 workers
        le_st64(m + wmgr + 0x70u, warr);
        le_st8(m + wmgr + 0x8Cu, 0u);

        le_st32(m + self + 0x450u, 0u); // main_core = 0 -> stock masks {6, 1, 1}
        le_st32(m + self + 0x468u, 0xFFFFFFFFu);
        le_st8(m + self + 0x46Cu, 4u);
        le_st64(m + self + 0x498u, wmgr);
        le_st64(m + self + 0x4E0u, jq_vt);
        le_st32(m + self + 0x4E0u + 0xB0u, 8u);
        le_st64(m + self + 0x4E0u + 0xB8u, jarr);

        // Verify stock {6, 1, 1} vs SMP {7, 7, 7}
        s_num_pushes = 0;
        g_t22_render_smp_enable = 0u;
        main_cpu.x[0] = self;
        main_cpu.pc   = 0x02B4CED0ull;
        rt_dispatch(&main_cpu);
        assert(s_num_pushes == 3u);
        assert(s_pushes[0].core_mask == 6u && s_pushes[1].core_mask == 1u && s_pushes[2].core_mask == 1u);

        s_num_pushes = 0;
        g_t22_render_smp_enable = 1u;
        main_cpu.x[0] = self;
        main_cpu.pc   = 0x02B4CED0ull;
        rt_dispatch(&main_cpu);
        assert(s_num_pushes == 3u);
        assert(s_pushes[0].core_mask == 7u && s_pushes[1].core_mask == 7u && s_pushes[2].core_mask == 7u);

        // 20 frames x 12 mixed layers drained concurrently by 3 real pthreads
        for (uint32_t f = 0; f < 20u; f++) {
            uint32_t layer_vas[12];
            for (uint32_t li = 0; li < 12u; li++) {
                layer_vas[li] = build_layer(m, li, 6u + (li % 5u), f * 17u + li, (li % 4u) == 0u);
            }

            // Serial reference
            reset_display(m, 0x1008u);
            g_t22_render_smp_enable = 0u;
            for (uint32_t li = 0; li < 12u; li++) {
                main_cpu.x[0] = SIM_DISPLAY_VA;
                main_cpu.x[1] = layer_vas[li];
                main_cpu.x[2] = 0xFFFFu + li * 0x102u;
                main_cpu.pc   = 0x02A282F0ull;
                rt_dispatch(&main_cpu);
            }
            FrameSnap ser_sorted;
            capture_frame_snap(m, SIM_DISPLAY_VA, 0u, &ser_sorted, true);

            // 3-core concurrent drain
            reset_display(m, 0x1008u);
            g_t22_render_smp_enable = 1u;
            volatile uint32_t next_layer = 0u;
            QueueWorkerArg wargs[3];
            for (uint32_t k = 0; k < 3u; k++) {
                wargs[k].m = m;
                wargs[k].sw_core = k;
                wargs[k].nlayers = 12u;
                wargs[k].next_layer = &next_layer;
                memcpy(wargs[k].layer_vas, layer_vas, sizeof(layer_vas));
            }
            WiiuThread *wt0 = wiiu_thread_create("QWrk1", queue_worker_fn, &wargs[1], 0, 16, WIIU_CORE_AUX);
            WiiuThread *wt1 = wiiu_thread_create("QWrk2", queue_worker_fn, &wargs[2], 0, 16, WIIU_CORE_IO);
            queue_worker_fn(&wargs[0]);
            wiiu_thread_join(wt0);
            wiiu_thread_join(wt1);

            FrameSnap smp_sorted;
            capture_frame_snap(m, SIM_DISPLAY_VA, 0u, &smp_sorted, true);
            if (compare_gpu_streams(&ser_sorted, &smp_sorted, false, 0u, 0u, "SMP Test 5", f) != 0) {
                return 5;
            }
        }
        if (s_core_arena_collisions != 0u || s_stateful_races != 0u) {
            fprintf(stderr, "SMP Test 5 FAILED: collisions=%u races=%u\n",
                    s_core_arena_collisions, s_stateful_races);
            return 6;
        }
        printf("  [PASS] SMP Test 5 (ModelScene::calc 0x6/1/1->0x7/7/7 + 20 frames x 12 layers 3-core drain): collisions=0 races=0 100%% bit-identical post-sort GPU stream\n");
    }

    // ------------------------------------------------------------------------
    // SMP Test 6: SubDraw split mode (dflags=0x1048: drawLayer flags=2 +
    //             drawLayerSub flags=4) + DrawContext+0x101 (mShaderMode) reset +
    //             Core 2 caller symmetric 3-core helper wakeup + diag counters!
    // ------------------------------------------------------------------------
    {
        Cpu core2_cpu;
        KThread core2_kt;
        setup_caller_cpu(&core2_cpu, &core2_kt, m, 2u, 0x04960000u, 0x049A0000u);

        s_core_arena_collisions   = 0;
        s_stateful_races          = 0;
        s_stale_shader_mode_hits  = 0;
        s_check_shader_mode_reset = 1;

        for (uint32_t f = 0; f < 20u; f++) {
            uint32_t layer = build_layer3d_wave_pattern(m, 0u, f + 900u, false, true, true);
            // Also inject a trailing INACTIVE DrawMethod at the end of Step 4 (Opa)
            // to prove inactive runs never consume a sort_key or emit a duplicate key!
            {
                uint32_t stepbuf = SIM_STEPBUFS_VA;
                uint32_t sb4     = stepbuf + 4u * 0x820u;
                uint32_t cnt4    = le_ld32(m + sb4 + 0x08u);
                uint32_t ptr4    = le_ld32(m + sb4 + 0x10u);
                uint32_t dm_in   = SIM_DMS_VA + 0xE800u;
                memset(m + dm_in, 0, 0x80u);
                le_st8(m + dm_in + 0x38u, 0u); // INACTIVE!
                le_st64(m + ptr4 + cnt4 * 8u, dm_in);
                le_st32(m + sb4 + 0x08u, cnt4 + 1u);
            }
            // Mark Step 2 as SubDraw (matches real Layer3D isSubDrawStep(2) == 1!)
            le_st32(m + layer + 0xD4u, (1u << 2));
            uint32_t base_key = 0xFFFFu + 5u * 0x102u;

            // Serial reference: drawLayer (dflags=0x1048 -> flags=2) + drawLayerSub (flags=4)
            reset_display(m, 0x1048u);
            g_t22_render_smp_enable = 0u;
            core2_cpu.x[0] = SIM_DISPLAY_VA; core2_cpu.x[1] = layer; core2_cpu.x[2] = base_key;
            core2_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&core2_cpu);
            memset(m + dctx_va, 0, 0x200u);
            core2_cpu.x[0] = SIM_DISPLAY_VA; core2_cpu.x[1] = dctx_va; core2_cpu.x[2] = layer;
            core2_cpu.x[3] = 4ull; core2_cpu.x[4] = 0ull; core2_cpu.x[5] = 1ull; core2_cpu.x[6] = base_key + 1u;
            core2_cpu.pc   = 0x02A27FE0ull;
            rt_dispatch(&core2_cpu);
            FrameSnap ser;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ser, true);

            // 3-Core SMP from Core 2 (sw_core=2 -> wakes Core 1 [sw_core=0] + Core 0 [sw_core=1]!)
            reset_display(m, 0x1048u);
            le_st32(m + layer + 0xC0u, 0u);
            g_t22_render_smp_enable = 1u;
            core2_cpu.x[0] = SIM_DISPLAY_VA; core2_cpu.x[1] = layer; core2_cpu.x[2] = base_key;
            core2_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&core2_cpu);
            memset(m + dctx_va, 0, 0x200u);
            core2_cpu.x[0] = SIM_DISPLAY_VA; core2_cpu.x[1] = dctx_va; core2_cpu.x[2] = layer;
            core2_cpu.x[3] = 4ull; core2_cpu.x[4] = 0ull; core2_cpu.x[5] = 1ull; core2_cpu.x[6] = base_key + 1u;
            core2_cpu.pc   = 0x02A27FE0ull;
            rt_dispatch(&core2_cpu);
            FrameSnap smp;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp, true);

            if (compare_gpu_streams(&ser, &smp, true, base_key, base_key + 0x101u, "SMP Test 6 (SubDraw+Core2)", f) != 0) {
                return 11;
            }
        }
        s_check_shader_mode_reset = 0;

        uint32_t diag_waves = 0, diag_intra = 0, diag_methods = 0;
        game_hot_hle_t22_render_smp_get_diag(&diag_waves, &diag_intra, &diag_methods);
        if (s_core_arena_collisions != 0u || s_stateful_races != 0u || s_stale_shader_mode_hits != 0u ||
            diag_waves == 0u || diag_intra == 0u || diag_methods == 0u) {
            fprintf(stderr, "SMP Test 6 FAILED: collisions=%u races=%u stale_shader_mode=%u waves=%u intra=%u helper_methods=%u\n",
                    s_core_arena_collisions, s_stateful_races, s_stale_shader_mode_hits,
                    diag_waves, diag_intra, diag_methods);
            return 12;
        }
        printf("  [PASS] SMP Test 6 (20 frames SubDraw dflags=0x1048 + Core2->Core1/0 + mShaderMode+0x101 reset + HeapSort unique keys): waves=%u intra=%u helper_methods=%u stale=0 collisions=0 races=0\n",
               diag_waves, diag_intra, diag_methods);
    }

    // ------------------------------------------------------------------------
    // SMP Test 7 (Wave 29 Zero-Bloat 2-Way Coarse Split of Retail bit12=0 Layer3D):
    //   Real ACNH clears display+0x710 bit 12 at RenderDisplay::RenderDisplay
    //   (0x02a26a84: and w8, w8, #0xffffefff). Instead of W27B's 20-DL per-step
    //   explosion (+64 MiB cmdbuf leak, +7 ms rep_ms), Wave 29 splits retail
    //   bit12=0 Layer3D (0x041ae918) into <= 3 total DLs (dl_all + dl_helper on
    //   Core 2 + optional dl_tail) with CONSTANT FIXED non-drifting guest origins
    //   across all 30 frames (ZERO origin drift even with jittering pre-layer
    //   cmd_pos on Core 2!), 100% bit-identical GPU command stream & watermark,
    //   0 stale mShaderMode, 0 collisions, 0 races, GX2 protection on Core 0,
    //   and tiny 1-DM layers staying in 1 stock "All" DL!
    // ------------------------------------------------------------------------
    {
        uint32_t f_pre = 0, sw_pre = 0, dw_pre = 0, hw_pre = 0, fb_pre = 0;
        uint32_t hw_cores_pre[3] = {0, 0, 0}, cs_pre = 0;
        game_hot_hle_t22_render_smp_get_ext_stats(&f_pre, &sw_pre, &dw_pre, &hw_pre, &fb_pre);
        game_hot_hle_t22_render_smp_get_helper_cores(hw_cores_pre, &cs_pre);
        s_stale_shader_mode_hits = 0u;
        s_check_shader_mode_reset = 1;
        s_core_arena_collisions = 0u;
        s_stateful_races = 0u;

        Cpu retail_cpus[3];
        KThread retail_kts[3];
        for (uint32_t cid = 0; cid < 3u; cid++) {
            setup_caller_cpu(&retail_cpus[cid], &retail_kts[cid], m, cid,
                             0x04A20000u + cid * 0x4000u,
                             0x04B40000u + cid * 0x8000u + 0x7000u);
        }

        const uint32_t expected_fixed_off   = ((SIM_CMD_ARENA_CAP * 8u) >> 4) & ~0xFFFu;
        const uint32_t expected_fixed_off_1 = ((SIM_CMD_ARENA_CAP * 9u) >> 4) & ~0xFFFu;
        uint32_t c1_seen_frames = 0u;
        uint32_t c1_dl0_origin  = 0u;
        uint32_t c1_dl1_origin  = 0u;
        uint32_t c1_dl2_origin  = 0u;
        uint32_t c1_dl3_origin  = 0u;
        uint32_t c1_dl4_origin  = 0u;
        uint32_t max_dls_seen   = 0u;

        // Verify default 3-way draw threshold was lowered to 400u (matching coarse_min_draws),
        // then temporarily raise to 700u inside Test 7 to exercise the explicit 2-way path!
        assert(g_t22_coarse_3way_min_draws == 400u);
        uint32_t saved_3way_thresh_t7 = g_t22_coarse_3way_min_draws;
        g_t22_coarse_3way_min_draws = 700u;
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        g_nvn_last_frame_draws = 600u; // Dense outdoor Island (>= 400 draws) -> coarse 2-way enabled!
        for (uint32_t f = 0; f < 30u; f++) {
            uint32_t caller_cid = f % 3u;
            uint32_t dflags     = (f & 1u) ? 0x0008u : 0x0048u; // bit 12 == 0!
            uint32_t layer      = build_layer3d_wave_pattern(m, 0u, 8000u + f, false, true, false);
            uint32_t base_key   = 0x0ffffu + (f & 7u) * 0x102u;
            Cpu *cc             = &retail_cpus[caller_cid];

            // Serial reference: stock single-"All" DisplayList (bit 12 == 0)
            reset_display(m, dflags);
            s_last_post_draw_dirty_tex = 0ull;
            g_t22_render_smp_enable = 0u;
            cc->x[0] = SIM_DISPLAY_VA; cc->x[1] = layer; cc->x[2] = base_key;
            cc->pc   = 0x02A282F0ull;
            rt_dispatch(cc);
            uint64_t ser_dirty_tex = s_last_post_draw_dirty_tex;
            FrameSnap ser;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ser, true);
            if (ser.count != 1u) {
                fprintf(stderr, "SMP Test 7 frame=%u expected stock ser.count==1 (All DL), got %u\n",
                        f, ser.count);
                return 13;
            }

            // SMP enabled: Zero-Bloat 2-Way Coarse Split (<= 3 DLs, constant fixed origins!)
            reset_display(m, dflags);
            s_last_post_draw_dirty_tex = 0ull;
            // Simulate jittering variable-size prior tiny layers on Core 2 every frame!
            le_st32(m + SIM_DL_POOL_OBJ + 2u * 0x28u + 0x98u, ((f + 1u) * 137u) & 0x3FFCu);
            le_st32(m + layer + 0xC0u, 0u);
            g_t22_render_smp_enable = 1u;
            cc->x[0] = SIM_DISPLAY_VA; cc->x[1] = layer; cc->x[2] = base_key;
            cc->pc   = 0x02A282F0ull;
            rt_dispatch(cc);
            uint64_t smp_dirty_tex = s_last_post_draw_dirty_tex;
            if (smp_dirty_tex != ser_dirty_tex) {
                fprintf(stderr, "SMP Test 7 frame=%u DIRTY TEX BITMASK MISMATCH! ser=0x%llx smp=0x%llx\n",
                        f, (unsigned long long)ser_dirty_tex, (unsigned long long)smp_dirty_tex);
                return 14;
            }
            FrameSnap smp;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp, true);
            if (smp.count < 4u || smp.count > 5u) {
                fprintf(stderr, "SMP Test 7 frame=%u expected 4..5 coarse-split DLs (2 splits x 2-way!), got %u\n",
                        f, smp.count);
                return 14;
            }
            if (smp.count > max_dls_seen) max_dls_seen = smp.count;

            // Verify CONSTANT FIXED guest origin addresses across all Core-1-caller frames!
            if (caller_cid == 0u) {
                uint32_t arr = le_ld32(m + SIM_DISPLAY_VA + 0xC30u);
                uint32_t o0 = le_ld32(m + le_ld32(m + arr + 0u)  + 0x08u);
                uint32_t o1 = le_ld32(m + le_ld32(m + arr + 8u)  + 0x08u);
                uint32_t o2 = le_ld32(m + le_ld32(m + arr + 16u) + 0x08u);
                uint32_t o3 = le_ld32(m + le_ld32(m + arr + 24u) + 0x08u);
                uint32_t o4 = (smp.count >= 5u) ? le_ld32(m + le_ld32(m + arr + 32u) + 0x08u) : 0u;
                if (o0 != SIM_CMD_ARENA_0 ||
                    o1 != (SIM_CMD_ARENA_2 + expected_fixed_off) ||
                    o2 != (SIM_CMD_ARENA_0 + expected_fixed_off) ||
                    o3 != (SIM_CMD_ARENA_2 + expected_fixed_off_1) ||
                    (smp.count >= 5u && o4 != (SIM_CMD_ARENA_0 + expected_fixed_off_1))) {
                    fprintf(stderr, "SMP Test 7 frame=%u NON-FIXED ORIGIN! o0=0x%x o1=0x%x o2=0x%x o3=0x%x o4=0x%x\n",
                            f, o0, o1, o2, o3, o4);
                    return 14;
                }
                if (c1_seen_frames == 0u) {
                    c1_dl0_origin = o0;
                    c1_dl1_origin = o1;
                    c1_dl2_origin = o2;
                    c1_dl3_origin = o3;
                    c1_dl4_origin = o4;
                } else if (o0 != c1_dl0_origin || o1 != c1_dl1_origin || o2 != c1_dl2_origin ||
                           o3 != c1_dl3_origin || (smp.count >= 5u && o4 != c1_dl4_origin)) {
                    fprintf(stderr, "SMP Test 7 frame=%u ORIGIN DRIFT DETECTED! "
                            "(0x%x,0x%x,0x%x,0x%x,0x%x) vs (0x%x,0x%x,0x%x,0x%x,0x%x)\n",
                            f, o0, o1, o2, o3, o4,
                            c1_dl0_origin, c1_dl1_origin, c1_dl2_origin, c1_dl3_origin, c1_dl4_origin);
                    return 14;
                }
                c1_seen_frames++;
            }

            if (compare_gpu_streams(&ser, &smp, true, base_key, base_key + 0x101u,
                                    "SMP Test 7 (Coarse 2-Way bit12=0)", f) != 0) {
                return 15;
            }
        }

        // Verify COARSE_SPLIT_STEPS path (layer+0xd49 bit3=1 -> only Step 2 stateful,
        // Steps 3..10 form an 8-step stateless run split 50/50 across Core 1 + Core 2
        // into <= 3 total DLs with constant fixed origins!)
        {
            uint32_t sw_s0 = 0, sw_s1 = 0, dw_s0 = 0, dw_s1 = 0, f_s0 = 0, f_s1 = 0, hw_s0 = 0, hw_s1 = 0, fb_s0 = 0, fb_s1 = 0;
            game_hot_hle_t22_render_smp_get_ext_stats(&f_s0, &sw_s0, &dw_s0, &hw_s0, &fb_s0);
            for (uint32_t f = 0; f < 10u; f++) {
                uint32_t layer = build_layer3d_wave_pattern(m, 0u, 8500u + f, false, true, false);
                le_st8(m + layer + 0xD49u, 8u); // Layer3D bit3=1: only Step 2 stateful!
                uint32_t base_key = 0x10200u + f * 0x102u;

                reset_display(m, 0x0048u);
                g_t22_render_smp_enable = 0u;
                retail_cpus[0].x[0] = SIM_DISPLAY_VA; retail_cpus[0].x[1] = layer; retail_cpus[0].x[2] = base_key;
                retail_cpus[0].pc   = 0x02A282F0ull;
                rt_dispatch(&retail_cpus[0]);
                FrameSnap ser_s;
                capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ser_s, true);
                assert(ser_s.count == 1u);

                reset_display(m, 0x0048u);
                le_st32(m + SIM_DL_POOL_OBJ + 2u * 0x28u + 0x98u, ((f + 3u) * 211u) & 0x3FFCu);
                le_st32(m + layer + 0xC0u, 0u);
                g_t22_render_smp_enable = 1u;
                retail_cpus[0].x[0] = SIM_DISPLAY_VA; retail_cpus[0].x[1] = layer; retail_cpus[0].x[2] = base_key;
                retail_cpus[0].pc   = 0x02A282F0ull;
                rt_dispatch(&retail_cpus[0]);
                FrameSnap smp_s;
                capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp_s, true);
                if (smp_s.count < 4u || smp_s.count > 5u) {
                    fprintf(stderr, "SMP Test 7 COARSE_STEPS frame=%u expected 4..5 DLs (2 splits), got %u\n",
                            f, smp_s.count);
                    return 15;
                }
                uint32_t arr = le_ld32(m + SIM_DISPLAY_VA + 0xC30u);
                uint32_t o0 = le_ld32(m + le_ld32(m + arr + 0u)  + 0x08u);
                uint32_t o1 = le_ld32(m + le_ld32(m + arr + 8u)  + 0x08u);
                uint32_t o2 = le_ld32(m + le_ld32(m + arr + 16u) + 0x08u);
                uint32_t o3 = le_ld32(m + le_ld32(m + arr + 24u) + 0x08u);
                uint32_t o4 = (smp_s.count >= 5u) ? le_ld32(m + le_ld32(m + arr + 32u) + 0x08u) : 0u;
                if (o0 != SIM_CMD_ARENA_0 ||
                    o1 != (SIM_CMD_ARENA_2 + expected_fixed_off) ||
                    o2 != (SIM_CMD_ARENA_0 + expected_fixed_off) ||
                    o3 != (SIM_CMD_ARENA_2 + expected_fixed_off_1) ||
                    (smp_s.count >= 5u && o4 != (SIM_CMD_ARENA_0 + expected_fixed_off_1))) {
                    fprintf(stderr, "SMP Test 7 COARSE_STEPS frame=%u NON-FIXED ORIGIN! o0=0x%x o1=0x%x o2=0x%x o3=0x%x o4=0x%x\n",
                            f, o0, o1, o2, o3, o4);
                    return 15;
                }
                if (compare_gpu_streams(&ser_s, &smp_s, true, base_key, base_key + 0x101u,
                                        "SMP Test 7 (Coarse Steps bit12=0)", f) != 0) {
                    return 15;
                }
            }
            game_hot_hle_t22_render_smp_get_ext_stats(&f_s1, &sw_s1, &dw_s1, &hw_s1, &fb_s1);
            if ((sw_s1 - sw_s0) != 10u) {
                fprintf(stderr, "SMP Test 7 COARSE_STEPS FAILED: expected 10 step_waves, got %u\n",
                        sw_s1 - sw_s0);
                return 15;
            }
        }

        // Verify GX2 protection (g_gx2_replaying == 1):
        //   - Core 1 caller (sw0) STILL splits onto dedicated Core 2 (sw2), NEVER Core 0 (sw1)!
        //   - Core 2 caller (sw2) NOW splits onto Core 1 (sw0, 2 MiB L2 via k_order={2,0,1}),
        //     and STILL NEVER touches GX2-busy Core 0 (sw1)!
        {
            uint32_t hw_gx0[3] = {0, 0, 0}, cs_gx0 = 0;
            uint32_t hw_gx1[3] = {0, 0, 0}, cs_gx1 = 0;
            uint32_t hw_gx2[3] = {0, 0, 0}, cs_gx2 = 0;
            game_hot_hle_t22_render_smp_get_helper_cores(hw_gx0, &cs_gx0);

            __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
            uint32_t layer = build_layer3d_wave_pattern(m, 0u, 8888u, false, true, false);
            reset_display(m, 0x0048u);
            g_t22_render_smp_enable = 1u;
            retail_cpus[0].x[0] = SIM_DISPLAY_VA; retail_cpus[0].x[1] = layer; retail_cpus[0].x[2] = 0x10000ull;
            retail_cpus[0].pc   = 0x02A282F0ull;
            rt_dispatch(&retail_cpus[0]);
            FrameSnap gx_c1;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &gx_c1, true);
            game_hot_hle_t22_render_smp_get_helper_cores(hw_gx1, &cs_gx1);
            if (gx_c1.count < 4u || gx_c1.count > 5u ||
                hw_gx1[2] != hw_gx0[2] + 2u || hw_gx1[1] != hw_gx0[1] || hw_gx1[0] != hw_gx0[0]) {
                fprintf(stderr, "SMP Test 7 GX2+Core1 FAILED: count=%u hw=(%u,%u,%u)\n",
                        gx_c1.count, hw_gx1[0]-hw_gx0[0], hw_gx1[1]-hw_gx0[1], hw_gx1[2]-hw_gx0[2]);
                return 15;
            }

            reset_display(m, 0x0048u);
            le_st32(m + layer + 0xC0u, 0u);
            retail_cpus[2].x[0] = SIM_DISPLAY_VA; retail_cpus[2].x[1] = layer; retail_cpus[2].x[2] = 0x10000ull;
            retail_cpus[2].pc   = 0x02A282F0ull;
            rt_dispatch(&retail_cpus[2]);
            FrameSnap gx_c2;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &gx_c2, true);
            game_hot_hle_t22_render_smp_get_helper_cores(hw_gx2, &cs_gx2);
            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            if (gx_c2.count < 4u || gx_c2.count > 5u ||
                hw_gx2[0] != hw_gx1[0] + 2u || hw_gx2[1] != hw_gx1[1] || hw_gx2[2] != hw_gx1[2]) {
                fprintf(stderr, "SMP Test 7 GX2+Core2 FAILED: expected Core1 fallback (4..5 DLs, c0=0), got count=%u hw=(%u,%u,%u)\n",
                        gx_c2.count, hw_gx2[0]-hw_gx1[0], hw_gx2[1]-hw_gx1[1], hw_gx2[2]-hw_gx1[2]);
                return 15;
            }
        }
        s_check_shader_mode_reset = 0;

        // Verify draw gating: 2D / loading screens (<48 draws, e.g. 24 draws) MUST stay in
        // exact 1-DL stock serial mode with ZERO coarse splits, while Wave Q3 unlocks 2-way
        // coarse RenderSMP at >= 48 draws (3D Airport ~89 draws)!
        {
            uint32_t hw_ap0[3] = {0, 0, 0}, cs_ap0 = 0;
            uint32_t hw_ap1[3] = {0, 0, 0}, cs_ap1 = 0;
            game_hot_hle_t22_render_smp_get_helper_cores(hw_ap0, &cs_ap0);
            g_nvn_last_frame_draws = 24u;
            uint32_t layer = build_layer3d_wave_pattern(m, 0u, 8999u, false, true, false);
            reset_display(m, 0x0048u);
            g_t22_render_smp_enable = 1u;
            retail_cpus[0].x[0] = SIM_DISPLAY_VA; retail_cpus[0].x[1] = layer; retail_cpus[0].x[2] = 0x10000ull;
            retail_cpus[0].pc   = 0x02A282F0ull;
            rt_dispatch(&retail_cpus[0]);
            FrameSnap ap_snap;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ap_snap, true);
            game_hot_hle_t22_render_smp_get_helper_cores(hw_ap1, &cs_ap1);
            g_nvn_last_frame_draws = 600u;
            if (ap_snap.count != 1u || cs_ap1 != cs_ap0) {
                fprintf(stderr, "SMP Test 7 low-draw gate (<48) FAILED: count=%u cs_delta=%u (expected 1, 0)\n",
                        ap_snap.count, cs_ap1 - cs_ap0);
                return 16;
            }
        }

        // Verify Helper DL-alloc failure fallback: if Helper returns dl_idx == 0xffffffff,
        // Caller MUST seamlessly run Half B serially into dl_all with ZERO dropped draws!
        {
            uint32_t layer = build_layer3d_wave_pattern(m, 0u, 8988u, false, true, false);
            reset_display(m, 0x0048u);
            g_t22_render_smp_enable = 0u;
            retail_cpus[0].x[0] = SIM_DISPLAY_VA; retail_cpus[0].x[1] = layer; retail_cpus[0].x[2] = 0x10000ull;
            retail_cpus[0].pc   = 0x02A282F0ull;
            rt_dispatch(&retail_cpus[0]);
            FrameSnap fb_ser;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &fb_ser, true);

            reset_display(m, 0x0048u);
            le_st32(m + layer + 0xC0u, 0u);
            g_t22_render_smp_enable = 1u;
            s_force_fail_helper_dl  = 1u;
            retail_cpus[0].x[0] = SIM_DISPLAY_VA; retail_cpus[0].x[1] = layer; retail_cpus[0].x[2] = 0x10000ull;
            retail_cpus[0].pc   = 0x02A282F0ull;
            rt_dispatch(&retail_cpus[0]);
            s_force_fail_helper_dl  = 0u;
            FrameSnap fb_smp;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &fb_smp, true);
            if (compare_gpu_streams(&fb_ser, &fb_smp, true, 0x10000u, 0x10101u,
                                    "SMP Test 7 (Helper DL-alloc failure fallback)", 0u) != 0) {
                return 16;
            }
        }

        // Verify tiny 1-DM layer (seed=9000 -> 1 step, 1 active DM) with dflags=0x0048 stays
        // in zero-overhead stock "All" mode
        {
            uint32_t tiny = build_layer(m, 0u, 1u, 9000u, false);
            reset_display(m, 0x0048u);
            g_t22_render_smp_enable = 1u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = tiny; main_cpu.x[2] = 0x10000ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            FrameSnap tiny_snap;
            capture_frame_snap(m, SIM_DISPLAY_VA, tiny, &tiny_snap, true);
            if (tiny_snap.count != 1u) {
                fprintf(stderr, "SMP Test 7 FAILED: expected tiny 1-DM layer to keep 1 All DL, got %u\n",
                        tiny_snap.count);
                return 16;
            }
        }

        uint32_t f_post = 0, sw_post = 0, dw_post = 0, hw_post = 0, fb_post = 0;
        uint32_t hw_cores_post[3] = {0, 0, 0}, cs_post = 0;
        game_hot_hle_t22_render_smp_get_ext_stats(&f_post, &sw_post, &dw_post, &hw_post, &fb_post);
        game_hot_hle_t22_render_smp_get_helper_cores(hw_cores_post, &cs_post);
        uint32_t d_c1 = hw_cores_post[0] - hw_cores_pre[0];
        uint32_t d_c0 = hw_cores_post[1] - hw_cores_pre[1];
        uint32_t d_c2 = hw_cores_post[2] - hw_cores_pre[2];
        uint32_t d_cs = cs_post - cs_pre;
        if (s_core_arena_collisions != 0u || s_stateful_races != 0u || s_stale_shader_mode_hits != 0u ||
            d_cs < 60u || d_c2 == 0u || d_c1 == 0u || max_dls_seen > 5u || c1_seen_frames != 10u) {
            fprintf(stderr, "SMP Test 7 FAILED: collisions=%u races=%u stale=%u coarse=%u hw=(c1:%u c0:%u c2:%u) max_dls=%u\n",
                    s_core_arena_collisions, s_stateful_races, s_stale_shader_mode_hits,
                    d_cs, d_c1, d_c0, d_c2, max_dls_seen);
            return 17;
        }
        g_t22_coarse_3way_min_draws = saved_3way_thresh_t7;
        printf("  [PASS] SMP Test 7 (30 frames retail bit12=0 Layer3D Zero-Bloat 2-Split x 2-Way Coarse Split): "
               "max_dls=%u<=5 coarse=%u hw=(c0:%u c1:%u c2:%u) origins=(0x%x,0x%x,0x%x,0x%x,0x%x FIXED/0-drift) "
               "stale=0 collisions=0 races=0 100%% bit-identical\n",
               max_dls_seen, d_cs, d_c0, d_c1, d_c2,
               c1_dl0_origin, c1_dl1_origin, c1_dl2_origin, c1_dl3_origin, c1_dl4_origin);
    }

    // ------------------------------------------------------------------------
    // SMP Test 9: W28 GX2-Aware Whole-"All"-DL Render SMP (ced0 + e9a0) &
    //             2-Core (Core 1 + Core 2) Zero-Bloat Whole-Layer Drain!
    //   - g_gx2_replaying == 0 -> ced0 pushes {7,7,7}, e9a0 pushes 7
    //   - g_gx2_replaying == 1 -> ced0 masks out Switch core 1 (Wii U Core 0 /
    //     GX2 owner!) -> {5,5,5}, e9a0 masks -> 5 (zero GX2 preemption stalls!)
    //   - 20 frames x 8 retail bit12=0 "All"-DL layers drained concurrently on
    //     Core 1 (sw0) + Core 2 (sw2): EXACTLY 8 DLs total (1 per layer, ZERO
    //     cmdbuf bloat!), 0 arena collisions, 100% bit-identical post-sort GPU stream,
    //     and diagnostic counters report ced0/widen/gx2m/e9a0/dl_cores[0,2]!
    // ------------------------------------------------------------------------
    {
        uint32_t self     = SIM_SCENE_VA;
        uint32_t wmgr     = SIM_SCENE_VA + 0x600u;
        uint32_t renderer = SIM_SCENE_VA + 0x800u;
        uint32_t jq_vt    = SIM_SCENE_VA + 0xF00u;
        uint32_t prof     = SIM_SCENE_VA + 0xF40u;
        uint32_t warr     = SIM_SCENE_VA + 0xF80u;
        uint32_t jarr     = SIM_SCENE_VA + 0xFA0u;
        uint32_t gots     = SIM_SCENE_VA + 0x1000u;

        memset(m + SIM_SCENE_VA, 0, 0x1200u);
        le_st64(m + 0x0431A6E8u, gots + 0x00u); le_st64(m + gots + 0x00u, prof);
        le_st64(m + SIM_SS_VTBL_VA + 0x18u, PC_SS_FMT);
        le_st64(m + 0x042E8158u, gots + 0x10u); le_st64(m + gots + 0x10u, renderer);
        le_st64(m + 0x042E8AA0u, gots + 0x20u); le_st64(m + gots + 0x20u, 0ull);
        le_st64(m + 0x042E7DB8u, gots + 0x28u); le_st64(m + gots + 0x28u, 0ull);
        le_st64(m + 0x0431A7B0u, gots + 0x30u); le_st64(m + gots + 0x30u, 0ull);
        le_st64(m + 0x04319908u, gots + 0x38u); le_st32(m + gots + 0x38u, 7u);

        le_st64(m + renderer + 0x1A8u, jq_vt);
        le_st64(m + renderer + 0x270u, jq_vt);
        le_st64(m + renderer + 0x338u, jq_vt);
        le_st64(m + renderer + 0x400u, jq_vt);
        le_st64(m + jq_vt + 0x10u, PC_JQ_NUM_JOBS);

        le_st32(m + wmgr + 0x68u, 3u);
        le_st64(m + wmgr + 0x70u, warr);
        le_st8(m + wmgr + 0x8Cu, 0u);

        le_st32(m + self + 0x450u, 0u);
        le_st32(m + self + 0x468u, 0xFFFFFFFFu);
        le_st8(m + self + 0x46Cu, 4u);
        le_st64(m + self + 0x498u, wmgr);
        le_st64(m + self + 0x4E0u, jq_vt);
        le_st32(m + self + 0x4E0u + 0xB0u, 8u);
        le_st64(m + self + 0x4E0u + 0xB8u, jarr);

        uint32_t c0 = 0, w0 = 0, gm0 = 0, e0 = 0, dl0[3] = {0, 0, 0};
        game_hot_hle_t22_render_smp_get_ced0_stats(&c0, &w0, &gm0, &e0, dl0);

        // Small room (draws < 400): GX2 idle -> {7,7,7} for ced0, 7 for e9a0;
        // GX2 replaying -> {5,5,5} for ced0, 5 for e9a0!
        g_nvn_last_frame_draws = 120u;
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        g_t22_render_smp_enable = 1u;
        s_num_pushes = 0;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        assert(s_num_pushes == 3u);
        assert(s_pushes[0].core_mask == 7u && s_pushes[1].core_mask == 7u && s_pushes[2].core_mask == 7u);
        s_num_pushes = 0;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4E9A0ull; rt_dispatch(&main_cpu);
        assert(s_num_pushes == 1u && s_pushes[0].jq_off == 0x400u && s_pushes[0].core_mask == 7u);

        // GX2 replaying on Wii U Core 0 (Switch core 1 = bit 1) -> {5,5,5} for ced0, 5 for e9a0!
        __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
        s_num_pushes = 0;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        assert(s_num_pushes == 3u);
        assert(s_pushes[0].core_mask == 5u && s_pushes[1].core_mask == 5u && s_pushes[2].core_mask == 5u);
        s_num_pushes = 0;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4E9A0ull; rt_dispatch(&main_cpu);
        assert(s_num_pushes == 1u && s_pushes[0].jq_off == 0x400u && s_pushes[0].core_mask == 5u);

        // Dense 3D scene (draws >= 400) — Wave G (P1 #3):
        //   - Dynamic g_gx2_replaying routing for Stage 8 (nj8>=2), Stage 9 (Middle), Stage 10 (Small),
        //     and Stage 11 (g11 global core mask [0x04319908])!
        //   - !g_gx2_replaying -> 0x7u (all 3 cores, allowing Core 0 to drain Middle/Small/Stage 11 & extra Large!)
        //   - g_gx2_replaying  -> 0x5u (Core 1 + Core 2 ONLY, protecting Core 0 GX2 replay!)
        //   - nj8 == 1: Stage 8 (Large) stays pinned to Core 1 (0x1u) so Core 1 starts Layer3D at t=0.
        g_nvn_last_frame_draws = 600u;
        le_st64(m + gots + 0x20u, SIM_SCENE_VA + 0x1800u); // non-null mdl so Stage 11 (0x02AD0E70) runs!
        s_jq_num_jobs = 1u;
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        s_num_pushes = 0;
        s_stage11_seen_core_mask = 0u;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        assert(s_num_pushes == 3u);
        assert(s_pushes[0].core_mask == 1u && s_pushes[1].core_mask == 7u && s_pushes[2].core_mask == 7u);
        assert(s_stage11_seen_core_mask == 7u);
        __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
        s_num_pushes = 0;
        s_stage11_seen_core_mask = 0u;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        assert(s_num_pushes == 3u);
        assert(s_pushes[0].core_mask == 1u && s_pushes[1].core_mask == 5u && s_pushes[2].core_mask == 5u);
        assert(s_stage11_seen_core_mask == 5u);

        s_jq_num_jobs = 2u;
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        s_num_pushes = 0;
        s_stage11_seen_core_mask = 0u;
        // Wave I (R1): Stage 8/9/10/11 ordering — when dense 3D scene has nj8>=2 && !gx2:
        //   - Stage 8 (Large) uses 0x5u (Core 1+2 only) and Core 1 pre-claims Large #0 ([jq8+0xc4]=1)
        //   - Stage 9 (Middle), Stage 10 (Small), and Stage 11 mask bit 2 (~0x4u -> 0x3u = Core 1+0)
        //     so Core 2 runs ONLY Large #1 at t=0, immediately goes dormant, and late-joins Large #0
        //     (eliminating c2_busy!), while Core 0 drains Middle/Small/Stage 11!
        //   - Global [0x04319908] mask is ALWAYS restored to 0x7u right after Stage 11 push BEFORE WorkerMgr::run!
        uint32_t jq8_va = renderer + 0x1A8u;
        uint32_t j0_va  = SIM_SCENE_VA + 0x1A00u;
        uint32_t j0_vt  = SIM_SCENE_VA + 0x1A40u;
        uint32_t ja8_va = SIM_SCENE_VA + 0x1A80u;
        le_st64(m + jq_vt + 0x08u, 0x029B6550ull);
        le_st32(m + jq8_va + 0x18u, 0u);
        le_st32(m + jq8_va + 0x64u, 1u);
        le_st32(m + jq8_va + 0x70u, 0u);
        le_st32(m + jq8_va + 0xB0u, 4u);
        le_st64(m + jq8_va + 0xB8u, ja8_va);
        le_st32(m + jq8_va + 0xC0u, 2u);
        le_st32(m + jq8_va + 0xC4u, 0u);
        le_st64(m + j0_va, j0_vt);
        le_st64(m + j0_vt + 0x10u, PC_PRE_LARGE0);
        le_st64(m + ja8_va + 0x00u, j0_va);
        s_pre_large0_runs = 0u;
        s_pre_large0_seen_c4_at_run = 0u;
        s_pre_large0_seen_done_at_sync = 0u;
        s_pre_large0_watch_jq8 = jq8_va;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        assert(s_num_pushes == 3u);
        assert(s_pushes[0].core_mask == 5u && s_pushes[1].core_mask == 3u && s_pushes[2].core_mask == 3u);
        assert(s_stage11_seen_core_mask == 3u);
        assert(le_ld32(m + gots + 0x38u) == 7u);
        assert(s_pre_large0_runs == 1u);
        assert(s_pre_large0_seen_c4_at_run == 1u);
        assert(s_pre_large0_seen_done_at_sync == 1u);
        // Verify pre_job0 safety guards: jq8+0x64==0 (Worker[0] not registered) skips pre_job0 cleanly!
        le_st32(m + jq8_va + 0x64u, 0u);
        le_st32(m + jq8_va + 0x70u, 0u);
        le_st32(m + jq8_va + 0xC4u, 0u);
        s_pre_large0_runs = 0u;
        s_num_pushes = 0;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        assert(s_pre_large0_runs == 0u);
        s_pre_large0_watch_jq8 = 0u;
        le_st32(m + jq8_va + 0xC0u, 0u);
        le_st32(m + jq8_va + 0xC4u, 0u);
        le_st32(m + jq8_va + 0x70u, 0u);
        le_st64(m + jq_vt + 0x08u, 0ull);
        __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
        s_num_pushes = 0;
        s_stage11_seen_core_mask = 0u;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        assert(s_num_pushes == 3u);
        assert(s_pushes[0].core_mask == 5u && s_pushes[1].core_mask == 5u && s_pushes[2].core_mask == 5u);
        assert(s_stage11_seen_core_mask == 5u);
        le_st64(m + gots + 0x20u, 0ull);
        s_jq_num_jobs = 3u;
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);

        // 20 frames x 8 retail bit12=0 whole "All"-DL layers drained concurrently on Core 1 (sw0) + Core 2 (sw2)
        s_core_arena_collisions = 0u;
        s_stateful_races = 0u;
        for (uint32_t f = 0; f < 20u; f++) {
            uint32_t layer_vas[12];
            for (uint32_t li = 0; li < 8u; li++) {
                layer_vas[li] = build_layer(m, li, 4u + (li % 4u), 9100u + f * 13u + li, (li % 3u) == 0u);
            }

            // Serial stock bit12=0 reference (dflags=0x0048)
            reset_display(m, 0x0048u);
            g_t22_render_smp_enable = 0u;
            for (uint32_t li = 0; li < 8u; li++) {
                main_cpu.x[0] = SIM_DISPLAY_VA;
                main_cpu.x[1] = layer_vas[li];
                main_cpu.x[2] = 0xFFFFu + li * 0x102u;
                main_cpu.pc   = 0x02A282F0ull;
                rt_dispatch(&main_cpu);
            }
            FrameSnap ser_sorted;
            capture_frame_snap(m, SIM_DISPLAY_VA, 0u, &ser_sorted, true);
            assert(ser_sorted.count == 8u);

            // 2-core (sw0 + sw2) concurrent whole-layer drain with bit12=0 (ZERO extra DLs!)
            g_nvn_last_frame_draws = 0u;
            reset_display(m, 0x0048u);
            g_t22_render_smp_enable = 1u;
            volatile uint32_t next_layer = 0u;
            QueueWorkerArg wargs[2];
            wargs[0].m = m; wargs[0].sw_core = 0u; wargs[0].nlayers = 8u; wargs[0].next_layer = &next_layer;
            wargs[1].m = m; wargs[1].sw_core = 2u; wargs[1].nlayers = 8u; wargs[1].next_layer = &next_layer;
            memcpy(wargs[0].layer_vas, layer_vas, sizeof(layer_vas));
            memcpy(wargs[1].layer_vas, layer_vas, sizeof(layer_vas));

            WiiuThread *wt2 = wiiu_thread_create("QWrk2All", queue_worker_fn, &wargs[1], 0, 16, WIIU_CORE_IO);
            queue_worker_fn(&wargs[0]);
            wiiu_thread_join(wt2);

            FrameSnap smp_sorted;
            capture_frame_snap(m, SIM_DISPLAY_VA, 0u, &smp_sorted, true);
            if (smp_sorted.count != 8u) {
                fprintf(stderr, "SMP Test 9 frame=%u expected 8 whole All-DLs (zero bloat), got %u\n",
                        f, smp_sorted.count);
                return 18;
            }
            if (compare_gpu_streams(&ser_sorted, &smp_sorted, false, 0u, 0u, "SMP Test 9 (Whole All-DL Core1+2)", f) != 0) {
                return 19;
            }
        }

        uint32_t c1 = 0, w1 = 0, gm1 = 0, e1 = 0, dl1[3] = {0, 0, 0};
        game_hot_hle_t22_render_smp_get_ced0_stats(&c1, &w1, &gm1, &e1, dl1);
        assert((c1 - c0) == 7u && (w1 - w0) == 21u && (gm1 - gm0) == 8u && (e1 - e0) == 2u);
        assert((dl1[0] - dl0[0]) > 0u && (dl1[2] - dl0[2]) > 0u);
        assert(s_core_arena_collisions == 0u && s_stateful_races == 0u);
        printf("  [PASS] SMP Test 9 (W28 GX2-aware 0x7->0x5 ced0/e9a0 + 20f x 8 retail bit12=0 whole All-DL Core1+2 drain): "
               "ced0=%u widen=%u gx2m=%u e9a0=%u dl=(c1:%u c2:%u) collisions=0 100%% bit-identical\n",
               c1 - c0, w1 - w0, gm1 - gm0, e1 - e0, dl1[0] - dl0[0], dl1[2] - dl0[2]);
    }

    // ------------------------------------------------------------------------
    // SMP Test 10 (P3 3-Way Coarse Layer3D SMP: Core 1 + Core 2 + Core 0 when draws >= 800):
    //   - Heavy Island frames (draws >= 800) with Core 0 idle (g_gx2_replaying == 0) split
    //     Layer3D 3-way (Core 1 + Core 2 + Core 0) in BOTH COARSE_DMS and COARSE_STEPS modes!
    //   - Verifies <= 4 DLs, FIXED CONSTANT non-drifting origins on ALL 3 cores (even with
    //     jittering pre-layer cmd_pos on Core 2 AND Core 0!), exact +0x108 dirty-tex OR-merge
    //     across both helpers, 100% bit-identical post-sort GPU stream, 0 stale mShaderMode,
    //     seamless 2-way fallback when g_gx2_replaying == 1, and partial DL-alloc fallback
    //     on either Core 0 or Core 2!
    // ------------------------------------------------------------------------
    {
        Cpu c1_cpu;
        KThread c1_kt;
        setup_caller_cpu(&c1_cpu, &c1_kt, m, 0u, 0x04A30000u, 0x04B68000u);

        uint32_t hw0[3] = {0, 0, 0}, cs0 = 0;
        uint32_t qm0 = 0, cam0 = 0, to0 = 0, cs3_0 = 0;
        game_hot_hle_t22_render_smp_get_helper_cores(hw0, &cs0);
        game_hot_hle_t22_render_smp_get_quarantine_stats(&qm0, &cam0, &to0, &cs3_0);

        const uint32_t expected_fixed_off   = ((SIM_CMD_ARENA_CAP * 8u) >> 4) & ~0xFFFu;
        const uint32_t expected_fixed_off_1 = ((SIM_CMD_ARENA_CAP * 9u) >> 4) & ~0xFFFu;
        s_stale_shader_mode_hits  = 0u;
        s_check_shader_mode_reset = 1;
        s_core_arena_collisions   = 0u;
        s_stateful_races          = 0u;
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        g_nvn_last_frame_draws    = 950u; // >= 800 draws -> P3 3-way enabled!

        // 10A. 15 frames of 3-way COARSE_DMS (mixed Layer3D Step 4 Opa / Step 5 Xlu)
        for (uint32_t f = 0; f < 15u; f++) {
            uint32_t layer    = build_layer3d_wave_pattern(m, 0u, 9500u + f, false, true, false);
            uint32_t base_key = 0x10500u + (f & 7u) * 0x102u;

            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            g_t22_render_smp_enable = 0u;
            c1_cpu.x[0] = SIM_DISPLAY_VA; c1_cpu.x[1] = layer; c1_cpu.x[2] = base_key;
            c1_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&c1_cpu);
            uint64_t ser_dt = s_last_post_draw_dirty_tex;
            FrameSnap ser;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ser, true);
            assert(ser.count == 1u);

            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            // Jitter BOTH Core 2 and Core 0 prior cmd_pos to prove ZERO origin drift!
            le_st32(m + SIM_DL_POOL_OBJ + 2u * 0x28u + 0x98u, ((f + 1u) * 193u) & 0x3FFCu);
            le_st32(m + SIM_DL_POOL_OBJ + 1u * 0x28u + 0x98u, ((f + 2u) * 257u) & 0x3FFCu);
            le_st32(m + layer + 0xC0u, 0u);
            g_t22_render_smp_enable = 1u;
            c1_cpu.x[0] = SIM_DISPLAY_VA; c1_cpu.x[1] = layer; c1_cpu.x[2] = base_key;
            c1_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&c1_cpu);
            uint64_t smp_dt = s_last_post_draw_dirty_tex;
            if (smp_dt != ser_dt) {
                fprintf(stderr, "SMP Test 10A frame=%u DIRTY TEX MISMATCH ser=0x%llx smp=0x%llx\n",
                        f, (unsigned long long)ser_dt, (unsigned long long)smp_dt);
                return 20;
            }
            FrameSnap smp;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp, true);
            if (smp.count < 6u || smp.count > 7u) {
                fprintf(stderr, "SMP Test 10A frame=%u expected 6..7 DLs for 2-split 3-way coarse, got %u\n",
                        f, smp.count);
                return 20;
            }
            // Verify CONSTANT FIXED guest origins on Core 1, Core 2, Core 0 across BOTH splits!
            uint32_t arr = le_ld32(m + SIM_DISPLAY_VA + 0xC30u);
            uint32_t o0 = le_ld32(m + le_ld32(m + arr + 0u)  + 0x08u);
            uint32_t o1 = le_ld32(m + le_ld32(m + arr + 8u)  + 0x08u);
            uint32_t o2 = le_ld32(m + le_ld32(m + arr + 16u) + 0x08u);
            uint32_t o3 = le_ld32(m + le_ld32(m + arr + 24u) + 0x08u);
            uint32_t o4 = le_ld32(m + le_ld32(m + arr + 32u) + 0x08u);
            uint32_t o5 = le_ld32(m + le_ld32(m + arr + 40u) + 0x08u);
            uint32_t o6 = (smp.count >= 7u) ? le_ld32(m + le_ld32(m + arr + 48u) + 0x08u) : 0u;
            if (o0 != SIM_CMD_ARENA_0 ||
                o1 != (SIM_CMD_ARENA_2 + expected_fixed_off) ||
                o2 != (SIM_CMD_ARENA_1 + expected_fixed_off) ||
                o3 != (SIM_CMD_ARENA_0 + expected_fixed_off) ||
                o4 != (SIM_CMD_ARENA_2 + expected_fixed_off_1) ||
                o5 != (SIM_CMD_ARENA_1 + expected_fixed_off_1) ||
                (smp.count >= 7u && o6 != (SIM_CMD_ARENA_0 + expected_fixed_off_1))) {
                fprintf(stderr, "SMP Test 10A frame=%u NON-FIXED 3-WAY ORIGINS: 0x%x 0x%x 0x%x 0x%x 0x%x 0x%x 0x%x\n",
                        f, o0, o1, o2, o3, o4, o5, o6);
                return 20;
            }
            if (compare_gpu_streams(&ser, &smp, true, base_key, base_key + 0x101u,
                                    "SMP Test 10A (3-Way COARSE_DMS)", f) != 0) {
                return 21;
            }
        }

        // 10B. 8 frames of 3-way COARSE_STEPS (layer+0xd49 bit3=1 -> 8-step stateless run)
        for (uint32_t f = 0; f < 8u; f++) {
            uint32_t layer = build_layer3d_wave_pattern(m, 0u, 9600u + f, false, true, false);
            le_st8(m + layer + 0xD49u, 8u);
            uint32_t base_key = 0x10800u + f * 0x102u;

            reset_display(m, 0x0048u);
            g_t22_render_smp_enable = 0u;
            c1_cpu.x[0] = SIM_DISPLAY_VA; c1_cpu.x[1] = layer; c1_cpu.x[2] = base_key;
            c1_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&c1_cpu);
            FrameSnap ser_s;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ser_s, true);

            reset_display(m, 0x0048u);
            le_st32(m + SIM_DL_POOL_OBJ + 2u * 0x28u + 0x98u, ((f + 3u) * 149u) & 0x3FFCu);
            le_st32(m + SIM_DL_POOL_OBJ + 1u * 0x28u + 0x98u, ((f + 5u) * 173u) & 0x3FFCu);
            le_st32(m + layer + 0xC0u, 0u);
            g_t22_render_smp_enable = 1u;
            c1_cpu.x[0] = SIM_DISPLAY_VA; c1_cpu.x[1] = layer; c1_cpu.x[2] = base_key;
            c1_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&c1_cpu);
            FrameSnap smp_s;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp_s, true);
            if (smp_s.count < 6u || smp_s.count > 7u) {
                fprintf(stderr, "SMP Test 10B frame=%u expected 6..7 DLs for 2-split 3-way steps, got %u\n",
                        f, smp_s.count);
                return 21;
            }
            if (compare_gpu_streams(&ser_s, &smp_s, true, base_key, base_key + 0x101u,
                                    "SMP Test 10B (3-Way COARSE_STEPS)", f) != 0) {
                return 21;
            }
        }

        // 10C. Seamless Core 0 GX2 protection when g_gx2_replaying == 1 (even at draws=950!):
        //      want_helpers stays 2u so Core 0 could late-join if GX2 finishes, while Core 0 is
        //      strictly skipped for the whole frame (hw[c0] == 0, s3 == 0) and Core 1 + Core 2
        //      execute bit-identically via the flat chunk queue!
        {
            uint32_t hw_g0[3] = {0, 0, 0}, cs_g0 = 0;
            uint32_t hw_g1[3] = {0, 0, 0}, cs_g1 = 0;
            uint32_t q_g0 = 0, c_g0 = 0, t_g0 = 0, s3_g0 = 0;
            uint32_t q_g1 = 0, c_g1 = 0, t_g1 = 0, s3_g1 = 0;
            game_hot_hle_t22_render_smp_get_helper_cores(hw_g0, &cs_g0);
            game_hot_hle_t22_render_smp_get_quarantine_stats(&q_g0, &c_g0, &t_g0, &s3_g0);

            uint32_t saved_wi_10c = s_work_iters;
            s_work_iters = 4000u; // Give Core 2 ample time to steal chunks from the multi-chunk queue!
            uint32_t layer = build_layer3d_wave_pattern(m, 0u, 9700u, false, true, false);
            reset_display(m, 0x0048u);
            g_t22_render_smp_enable = 0u;
            c1_cpu.x[0] = SIM_DISPLAY_VA; c1_cpu.x[1] = layer; c1_cpu.x[2] = 0x10900ull;
            c1_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&c1_cpu);
            FrameSnap gx2_ser;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &gx2_ser, true);

            __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
            reset_display(m, 0x0048u);
            le_st32(m + layer + 0xC0u, 0u);
            g_t22_render_smp_enable = 1u;
            c1_cpu.x[0] = SIM_DISPLAY_VA; c1_cpu.x[1] = layer; c1_cpu.x[2] = 0x10900ull;
            c1_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&c1_cpu);
            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            s_work_iters = saved_wi_10c;
            FrameSnap gx2_fb;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &gx2_fb, true);
            game_hot_hle_t22_render_smp_get_helper_cores(hw_g1, &cs_g1);
            game_hot_hle_t22_render_smp_get_quarantine_stats(&q_g1, &c_g1, &t_g1, &s3_g1);
            if (gx2_fb.count < 2u || gx2_fb.count > 16u ||
                hw_g1[2] <= hw_g0[2] || hw_g1[1] != hw_g0[1] || s3_g1 != s3_g0 ||
                compare_gpu_streams(&gx2_ser, &gx2_fb, true, 0x10900u, 0x10A01u,
                                    "SMP Test 10C (GX2 Protected Core 0)", 0u) != 0) {
                fprintf(stderr, "SMP Test 10C GX2 2-way fallback FAILED: count=%u hw=(c0:%u c2:%u) s3_delta=%u\n",
                        gx2_fb.count, hw_g1[1] - hw_g0[1], hw_g1[2] - hw_g0[2], s3_g1 - s3_g0);
                return 22;
            }
        }

        // 10D. Partial DL-alloc failure in 3-way mode: fail Core 0 (bit 1), then fail Core 2 (bit 2)
        for (uint32_t fail_mask = 2u; fail_mask <= 4u; fail_mask <<= 1) {
            uint32_t layer = build_layer3d_wave_pattern(m, 0u, 9750u + fail_mask, false, true, false);
            reset_display(m, 0x0048u);
            g_t22_render_smp_enable = 0u;
            c1_cpu.x[0] = SIM_DISPLAY_VA; c1_cpu.x[1] = layer; c1_cpu.x[2] = 0x10A00ull;
            c1_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&c1_cpu);
            FrameSnap p_ser;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &p_ser, true);

            reset_display(m, 0x0048u);
            le_st32(m + layer + 0xC0u, 0u);
            g_t22_render_smp_enable    = 1u;
            s_force_fail_helper_dl_mask = fail_mask;
            c1_cpu.x[0] = SIM_DISPLAY_VA; c1_cpu.x[1] = layer; c1_cpu.x[2] = 0x10A00ull;
            c1_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&c1_cpu);
            s_force_fail_helper_dl_mask = 0u;
            FrameSnap p_smp;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &p_smp, true);
            if (compare_gpu_streams(&p_ser, &p_smp, true, 0x10A00u, 0x10B01u,
                                    "SMP Test 10D (3-Way Partial DL-Alloc Fallback)", fail_mask) != 0) {
                return 23;
            }
        }
        s_check_shader_mode_reset = 0;

        uint32_t hw1[3] = {0, 0, 0}, cs1 = 0;
        uint32_t qm1 = 0, cam1 = 0, to1 = 0, cs3_1 = 0;
        game_hot_hle_t22_render_smp_get_helper_cores(hw1, &cs1);
        game_hot_hle_t22_render_smp_get_quarantine_stats(&qm1, &cam1, &to1, &cs3_1);
        uint32_t d_c0 = hw1[1] - hw0[1];
        uint32_t d_c2 = hw1[2] - hw0[2];
        uint32_t d_s3 = cs3_1 - cs3_0;
        if (s_core_arena_collisions != 0u || s_stateful_races != 0u || s_stale_shader_mode_hits != 0u ||
            d_s3 < 23u || d_c0 < 23u || d_c2 < 24u || qm1 != 0u || to1 != to0) {
            fprintf(stderr, "SMP Test 10 FAILED: collisions=%u races=%u stale=%u s3=%u hw=(c0:%u c2:%u) qm=0x%x to=%u\n",
                    s_core_arena_collisions, s_stateful_races, s_stale_shader_mode_hits,
                    d_s3, d_c0, d_c2, qm1, to1 - to0);
            return 24;
        }
        printf("  [PASS] SMP Test 10 (P3 3-Way Coarse Layer3D SMP draws>=800 + COARSE_DMS + COARSE_STEPS + GX2 2-way fallback + partial DL-alloc fallback): "
               "3way=%u hw=(c0:%u c2:%u) origins=FIXED/0-drift stale=0 collisions=0 races=0 100%% bit-identical\n",
               d_s3, d_c0, d_c2);
    }

    // ------------------------------------------------------------------------
    // SMP Test 11 (Audit #3 T22 SMP Timeout Quarantine):
    //   - Stalls Core 2 helper past g_t22_helper_timeout_ns (15 ms):
    //     1. Core 2 is QUARANTINED (quarantined_mask & 4 != 0, core_active_mask & 4 != 0!).
    //     2. Core 1 NEVER re-runs the timed-out Half B concurrently (concurrent_hits == 0!).
    //     3. Next frame while Core 2 is STILL stalled cleanly falls back to 1-DL serial
    //        (0 overwrites of pool / Core 2 arena, 100% bit-identical to serial!).
    //     4. Once stalled Core 2 unblocks & finishes, quarantine auto-reaps (qmask==0,
    //        core_active_mask==0) and subsequent frames resume full 3-way SMP cleanly!
    // ------------------------------------------------------------------------
    {
        Cpu c1_cpu;
        KThread c1_kt;
        setup_caller_cpu(&c1_cpu, &c1_kt, m, 0u, 0x04A34000u, 0x04B70000u);

        s_core_arena_collisions    = 0u;
        s_stateful_races           = 0u;
        s_stall_dm_concurrent_hits = 0u;
        s_stall_helper_entered     = 0u;
        s_release_stalled_helper   = 0u;
        s_stall_dm_va              = 0u;
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        g_nvn_last_frame_draws     = 600u; // 2-way onto Core 2
        g_t22_helper_timeout_ns    = 15000000ull; // 15 ms deterministic timeout for unit test

        uint32_t qm_pre = 0, cam_pre = 0, to_pre = 0, s3_pre = 0;
        game_hot_hle_t22_render_smp_get_quarantine_stats(&qm_pre, &cam_pre, &to_pre, &s3_pre);

        // Frame 1: Stall Core 2 helper -> must quarantine Core 2 WITHOUT clearing core_active_mask
        // and WITHOUT concurrently re-running Core 2's slice on Core 1!
        uint32_t layer1 = build_layer3d_wave_pattern(m, 0u, 9801u, false, true, false);
        reset_display(m, 0x0048u);
        g_t22_render_smp_enable = 1u;
        __atomic_store_n(&s_stall_helper_cid, 2u, __ATOMIC_RELEASE);
        c1_cpu.x[0] = SIM_DISPLAY_VA; c1_cpu.x[1] = layer1; c1_cpu.x[2] = 0x10C00ull;
        c1_cpu.pc   = 0x02A282F0ull;
        rt_dispatch(&c1_cpu);

        uint32_t qm_mid = 0, cam_mid = 0, to_mid = 0, s3_mid = 0;
        game_hot_hle_t22_render_smp_get_quarantine_stats(&qm_mid, &cam_mid, &to_mid, &s3_mid);
        if (s_stall_helper_entered == 0u ||
            (qm_mid & (1u << 2)) == 0u ||
            (cam_mid & (1u << 2)) == 0u ||
            to_mid != to_pre + 1u ||
            s_stall_dm_concurrent_hits != 0u ||
            s_core_arena_collisions != 0u) {
            __atomic_store_n(&s_release_stalled_helper, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_stall_helper_cid, 0xffffffffu, __ATOMIC_RELEASE);
            fprintf(stderr, "SMP Test 11 Frame 1 FAILED: entered=%u qm=0x%x cam=0x%x to=%u conc=%u coll=%u\n",
                    s_stall_helper_entered, qm_mid, cam_mid, to_mid - to_pre,
                    s_stall_dm_concurrent_hits, s_core_arena_collisions);
            return 25;
        }

        // Frame 2 (while Core 2 is STILL stalled!): MUST fall back to 1-DL serial without touching
        // s_t22_pool or Core 2's arena, producing 100% bit-identical GPU output!
        uint32_t layer2 = build_layer3d_wave_pattern(m, 1u, 9802u, false, true, false);
        reset_display(m, 0x0048u);
        g_nvn_last_frame_draws  = 950u;
        g_t22_render_smp_enable = 0u;
        c1_cpu.x[0] = SIM_DISPLAY_VA; c1_cpu.x[1] = layer2; c1_cpu.x[2] = 0x10D00ull;
        c1_cpu.pc   = 0x02A282F0ull;
        rt_dispatch(&c1_cpu);
        FrameSnap f2_ser;
        capture_frame_snap(m, SIM_DISPLAY_VA, layer2, &f2_ser, true);

        reset_display(m, 0x0048u);
        le_st32(m + layer2 + 0xC0u, 0u);
        g_t22_render_smp_enable = 1u;
        c1_cpu.x[0] = SIM_DISPLAY_VA; c1_cpu.x[1] = layer2; c1_cpu.x[2] = 0x10D00ull;
        c1_cpu.pc   = 0x02A282F0ull;
        rt_dispatch(&c1_cpu);
        FrameSnap f2_smp;
        capture_frame_snap(m, SIM_DISPLAY_VA, layer2, &f2_smp, true);

        if (f2_smp.count != 1u ||
            s_core_arena_collisions != 0u ||
            compare_gpu_streams(&f2_ser, &f2_smp, true, 0x10D00u, 0x10E01u,
                                "SMP Test 11 (Quarantined Serial Fallback)", 2u) != 0) {
            __atomic_store_n(&s_release_stalled_helper, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_stall_helper_cid, 0xffffffffu, __ATOMIC_RELEASE);
            fprintf(stderr, "SMP Test 11 Frame 2 FAILED: count=%u coll=%u\n",
                    f2_smp.count, s_core_arena_collisions);
            return 26;
        }

        // Release stalled Core 2 helper -> wait until auto-reaped -> verify clean 3-way recovery!
        __atomic_store_n(&s_release_stalled_helper, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&s_stall_helper_cid, 0xffffffffu, __ATOMIC_RELEASE);
        uint32_t qm_after = 0xffu, cam_after = 0xffu, to_after = 0u, s3_after = 0u;
        for (uint32_t wait_i = 0u; wait_i < 200u; wait_i++) {
            game_hot_hle_t22_render_smp_get_quarantine_stats(&qm_after, &cam_after, &to_after, &s3_after);
            if (qm_after == 0u && cam_after == 0u) break;
            wiiu_sleep_ns(1000000ull);
        }
        g_t22_helper_timeout_ns = 250000000ull;
        if (qm_after != 0u || cam_after != 0u) {
            fprintf(stderr, "SMP Test 11 Reap FAILED: qm=0x%x cam=0x%x\n", qm_after, cam_after);
            return 27;
        }

        // Frame 3: After reap, full 3-way SMP must resume cleanly!
        uint32_t layer3 = build_layer3d_wave_pattern(m, 0u, 9803u, false, true, false);
        reset_display(m, 0x0048u);
        g_t22_render_smp_enable = 0u;
        c1_cpu.x[0] = SIM_DISPLAY_VA; c1_cpu.x[1] = layer3; c1_cpu.x[2] = 0x10E00ull;
        c1_cpu.pc   = 0x02A282F0ull;
        rt_dispatch(&c1_cpu);
        FrameSnap f3_ser;
        capture_frame_snap(m, SIM_DISPLAY_VA, layer3, &f3_ser, true);

        reset_display(m, 0x0048u);
        le_st32(m + layer3 + 0xC0u, 0u);
        g_t22_render_smp_enable = 1u;
        c1_cpu.x[0] = SIM_DISPLAY_VA; c1_cpu.x[1] = layer3; c1_cpu.x[2] = 0x10E00ull;
        c1_cpu.pc   = 0x02A282F0ull;
        rt_dispatch(&c1_cpu);
        FrameSnap f3_smp;
        capture_frame_snap(m, SIM_DISPLAY_VA, layer3, &f3_smp, true);
        uint32_t qm_f3 = 0, cam_f3 = 0, to_f3 = 0, s3_f3 = 0;
        game_hot_hle_t22_render_smp_get_quarantine_stats(&qm_f3, &cam_f3, &to_f3, &s3_f3);

        if (f3_smp.count < 5u || f3_smp.count > 7u || s3_f3 != s3_after + 2u ||
            s_core_arena_collisions != 0u ||
            compare_gpu_streams(&f3_ser, &f3_smp, true, 0x10E00u, 0x10F01u,
                                "SMP Test 11 (Post-Reap 3-Way Recovery)", 3u) != 0) {
            fprintf(stderr, "SMP Test 11 Frame 3 Recovery FAILED: count=%u s3=%u coll=%u\n",
                    f3_smp.count, s3_f3 - s3_after, s_core_arena_collisions);
            return 28;
        }
        printf("  [PASS] SMP Test 11 (Audit #3 Timeout Quarantine + Zero Concurrent Re-Run + Serial Fallback + Auto-Reap + 3-Way Recovery): "
               "timeouts=%u conc_hits=0 collisions=0 post_reap_dls=%u 100%% bit-identical\n",
               to_f3 - to_pre, f3_smp.count);
    }

    // ------------------------------------------------------------------------
    // SMP Test 12 (W32 Dynamic Late-Join Multi-Chunk 3-Way Coarse Split +
    //              Deterministic Chunk 0..N-1 Commit Order):
    //   - Runs through real hle_game_02b4ced0 -> in_draw_wave=1 -> WorkerMgr::sync ->
    //     hle_game_02a282f0 (Layer3D) with BOTH Core 2 & Core 0 sead::Workers starting
    //     BUSY on Middle/Small layers at t=0 (mFinishEvent=0, mQueueCount=1, mState=1)!
    //   - Mid-Layer3D (during Chunk 0 & Chunk 1), Core 2 and Core 0 finish Middle/Small
    //     and become dormant -> dynamically late-join the live 6-chunk work-stealing queue!
    //   - Verifies BOTH COARSE_DMS and COARSE_STEPS:
    //     1. Both Core 2 & Core 0 late-join (lj_delta >= 2/frame, cs3_delta >= 1/frame)!
    //     2. 100% deterministic chunk 0 -> 1 -> ... -> N-1 DL commit order (bit-identical
    //        post-sort GPU command stream, strictly monotonic unique sort keys)!
    //     3. Exact +0x108 dirty-tex OR-merge, 0 stale mShaderMode, 0 collisions, 0 races!
    // ------------------------------------------------------------------------
    {
        uint32_t self     = SIM_SCENE_VA;
        uint32_t wmgr     = SIM_SCENE_VA + 0x600u;
        uint32_t renderer = SIM_SCENE_VA + 0x800u;
        uint32_t jq_vt    = SIM_SCENE_VA + 0xF00u;
        uint32_t prof     = SIM_SCENE_VA + 0xF40u;
        uint32_t warr     = SIM_SCENE_VA + 0xF80u;
        uint32_t jarr     = SIM_SCENE_VA + 0xFA0u;
        uint32_t gots     = SIM_SCENE_VA + 0x1000u;
        uint32_t wrk0     = SIM_SCENE_VA + 0x1200u;
        uint32_t wrk1     = SIM_SCENE_VA + 0x1400u;
        uint32_t wrk2     = SIM_SCENE_VA + 0x1600u;

        memset(m + SIM_SCENE_VA, 0, 0x1A00u);
        le_st64(m + 0x0431A6E8u, gots + 0x00u); le_st64(m + gots + 0x00u, prof);
        le_st64(m + SIM_SS_VTBL_VA + 0x18u, PC_SS_FMT);
        le_st64(m + 0x042E8158u, gots + 0x10u); le_st64(m + gots + 0x10u, renderer);
        le_st64(m + 0x042E8AA0u, gots + 0x20u); le_st64(m + gots + 0x20u, 0ull);
        le_st64(m + 0x042E7DB8u, gots + 0x28u); le_st64(m + gots + 0x28u, 0ull);
        le_st64(m + 0x0431A7B0u, gots + 0x30u); le_st64(m + gots + 0x30u, 0ull);
        le_st64(m + 0x04319908u, gots + 0x38u); le_st32(m + gots + 0x38u, 7u);

        le_st64(m + renderer + 0x1A8u, jq_vt);
        le_st64(m + renderer + 0x270u, jq_vt);
        le_st64(m + renderer + 0x338u, jq_vt);
        le_st64(m + jq_vt + 0x10u, PC_JQ_NUM_JOBS);

        le_st32(m + wmgr + 0x68u, 3u);
        le_st64(m + wmgr + 0x70u, warr);
        le_st8(m + wmgr + 0x8Cu, 0u);
        le_st64(m + warr + 0x00u, wrk0);
        le_st64(m + warr + 0x08u, wrk1); // sw_core=1 (Wii U Core 0)
        le_st64(m + warr + 0x10u, wrk2); // sw_core=2 (Wii U Core 2)

        le_st32(m + self + 0x450u, 0u);
        le_st32(m + self + 0x468u, 0xFFFFFFFFu);
        le_st8(m + self + 0x46Cu, 4u);
        le_st64(m + self + 0x498u, wmgr);
        le_st64(m + self + 0x4E0u, jq_vt);
        le_st32(m + self + 0x4E0u + 0xB0u, 8u);
        le_st64(m + self + 0x4E0u + 0xB8u, jarr);

        uint32_t hw0[3] = {0, 0, 0}, cs0 = 0;
        uint32_t qm0 = 0, cam0 = 0, to0 = 0, cs3_0 = 0, lj0 = 0;
        game_hot_hle_t22_render_smp_get_helper_cores(hw0, &cs0);
        game_hot_hle_t22_render_smp_get_quarantine_stats(&qm0, &cam0, &to0, &cs3_0);
        game_hot_hle_t22_render_smp_get_late_join_stats(&lj0);

        s_stale_shader_mode_hits  = 0u;
        s_check_shader_mode_reset = 1;
        s_core_arena_collisions   = 0u;
        s_stateful_races          = 0u;
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        g_nvn_last_frame_draws    = 950u; // Dense outdoor Island -> 3-way late-join target!
        uint32_t saved_work_iters = s_work_iters;
        s_work_iters = 60000u; // Give late-joining pthreads ample time to steal chunks even under -j16 load!

        for (uint32_t f = 0u; f < 10u; f++) {
            bool use_steps_mode = (f >= 6u);
            uint32_t layer = build_layer3d_wave_pattern(m, 0u, 9900u + f, false, true, false);
            if (use_steps_mode) {
                le_st8(m + layer + 0xD49u, 8u); // COARSE_STEPS late-join mode!
            }
            uint32_t base_key = 0x11000u + f * 0x102u;

            // Serial stock 1-DL reference
            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            s_lj_hook_layer_va = 0u;
            s_lj_worker_c2_va  = 0u;
            s_lj_worker_c0_va  = 0u;
            g_t22_render_smp_enable = 0u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer; main_cpu.x[2] = base_key;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            uint64_t ser_dt = s_last_post_draw_dirty_tex;
            FrameSnap ser;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ser, true);
            assert(ser.count == 1u);

            // Late-Join SMP via real hle_game_02b4ced0 -> in_draw_wave=1 -> WorkerMgr::sync:
            // BOTH Core 2 (wrk2) & Core 0 (wrk1) start BUSY on Middle/Small layers at t=0!
            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            le_st32(m + layer + 0xC0u, 0u);
            // Mark wrk1 (Core 0) & wrk2 (Core 2) BUSY at t=0
            le_st32(m + wrk1 + 0x108u, 1u); le_st32(m + wrk1 + 0x128u, 1u); le_st32(m + wrk1 + 0x158u + 0x20u, 0u);
            le_st32(m + wrk2 + 0x108u, 1u); le_st32(m + wrk2 + 0x128u, 1u); le_st32(m + wrk2 + 0x158u + 0x20u, 0u);
            sim_mark_worker_dormant(m, wrk0);

            s_lj_hook_layer_va = layer;
            s_lj_hook_base_key = base_key;
            s_lj_worker_c2_va  = wrk2;
            s_lj_worker_c0_va  = wrk1;
            __atomic_store_n(&s_lj_dm_counter, 0u, __ATOMIC_SEQ_CST);
            // Gate wake trigger to best_step_k (step 4 for COARSE_DMS, step 3 for COARSE_STEPS):
            // Core 2 becomes dormant during Chunk 0 (1st DM in split run), Core 0 during Chunk 1!
            s_lj_c2_wake_at_dm = use_steps_mode ? 3u : 4u;
            s_lj_c0_wake_at_dm = 3u;

            g_t22_render_smp_enable = 1u;
            main_cpu.x[0] = self;
            main_cpu.pc   = 0x02B4CED0ull;
            rt_dispatch(&main_cpu);

            s_lj_hook_layer_va = 0u;
            s_lj_worker_c2_va  = 0u;
            s_lj_worker_c0_va  = 0u;

            uint64_t smp_dt = s_last_post_draw_dirty_tex;
            if (smp_dt != ser_dt) {
                fprintf(stderr, "SMP Test 12 frame=%u DIRTY TEX MISMATCH ser=0x%llx smp=0x%llx\n",
                        f, (unsigned long long)ser_dt, (unsigned long long)smp_dt);
                return 29;
            }
            FrameSnap smp;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp, true);
            if (smp.count < 3u || smp.count > 14u) {
                fprintf(stderr, "SMP Test 12 frame=%u expected 3..14 flat late-join DLs (up to 2 splits), got %u\n",
                        f, smp.count);
                return 29;
            }
            if (compare_gpu_streams(&ser, &smp, true, base_key, base_key + 0x101u,
                                    "SMP Test 12 (Late-Join Multi-Chunk 3-Way)", f) != 0) {
                return 30;
            }
        }
        s_work_iters = saved_work_iters;
        s_check_shader_mode_reset = 0;

        uint32_t hw1[3] = {0, 0, 0}, cs1 = 0;
        uint32_t qm1 = 0, cam1 = 0, to1 = 0, cs3_1 = 0, lj1 = 0;
        game_hot_hle_t22_render_smp_get_helper_cores(hw1, &cs1);
        game_hot_hle_t22_render_smp_get_quarantine_stats(&qm1, &cam1, &to1, &cs3_1);
        game_hot_hle_t22_render_smp_get_late_join_stats(&lj1);
        uint32_t d_c0 = hw1[1] - hw0[1];
        uint32_t d_c2 = hw1[2] - hw0[2];
        uint32_t d_s3 = cs3_1 - cs3_0;
        uint32_t d_lj = lj1 - lj0;
        if (s_core_arena_collisions != 0u || s_stateful_races != 0u || s_stale_shader_mode_hits != 0u ||
            d_lj < 16u || d_s3 < 6u || d_c2 == 0u || d_c0 == 0u || qm1 != 0u || to1 != to0) {
            fprintf(stderr, "SMP Test 12 FAILED: lj=%u cs3=%u hw=(c0:%u c2:%u) stale=%u coll=%u races=%u qm=0x%x to=%u\n",
                    d_lj, d_s3, d_c0, d_c2, s_stale_shader_mode_hits,
                    s_core_arena_collisions, s_stateful_races, qm1, to1 - to0);
            return 31;
        }
        printf("  [PASS] SMP Test 12 (W32 Dynamic Late-Join Multi-Chunk 3-Way Coarse Split + Deterministic Commit Order): "
               "late_joins=%u 3way=%u hw=(c0:%u c2:%u) stale=0 collisions=0 races=0 100%% bit-identical\n",
               d_lj, d_s3, d_c0, d_c2);
    }

    // ------------------------------------------------------------------------
    // SMP Test 13 (Worker 7 T22 3-Way Layer3D SMP & Late-Join Unblockers):
    //   13A. Real Layer3D vtable 0x041C39D0 + Blocker 1 flattened 2-step / 3+ DM run
    //        (steps 10..11 with 4+3=7 active DMs -> best_mode=3, bw=7, bact=2):
    //        proves BOTH immediate 3-way cs3 AND late-join 3-way cs3 (100% bit-identical)!
    //   13B. n_helpers == 0 -> late-join with 2 chunks (max_lj_chunks == 2, peek_next < n_chunks):
    //        2 non-stateful steps with 1 DM each (bm=1, bw=2, bact=2); Core 2 busy at t=0,
    //        becomes dormant during Chunk 0 -> Core 2 late-joins & executes Chunk 1!
    //   13C. Removed t=0 max_non_gx2 clamp: g_gx2_replaying starts 1 at t=0 (draws=950),
    //        drops to 0 mid-Layer3D -> Core 0 dynamically late-joins for 3-way cs3!
    // ------------------------------------------------------------------------
    {
        uint32_t self     = SIM_SCENE_VA;
        uint32_t wrk0     = SIM_SCENE_VA + 0x1200u;
        uint32_t wrk1     = SIM_SCENE_VA + 0x1400u;
        uint32_t wrk2     = SIM_SCENE_VA + 0x1600u;

        // Helper lambda-style builder for 12-step Layer3D with vtable 0x041C39D0:
        //   Steps 0,1,2,4,5,7,9 have 1 stateful 0x02ab4980 DM;
        //   Steps 3,6,8 have 1 stateless DM (isolated single steps);
        //   Steps 10 & 11 (2 consecutive non-stateful steps!) have `dm10` and `dm11` active DMs
        //   (plus 0x02ab4980 registered on steps 10 & 11 too, proving 0x041C39D0 uses the 0x2b7 table!).
        uint32_t saved_work_iters = s_work_iters;
        s_work_iters = 25000u; // Give late-joining pthreads ample time to steal chunks cleanly!
        s_stale_shader_mode_hits  = 0u;
        s_check_shader_mode_reset = 1;
        s_core_arena_collisions   = 0u;
        s_stateful_races          = 0u;

        // --- 13A: Flattened 2-step (steps 10..11: 4 + 3 = 7 active DMs) with vtbl 0x041C39D0 ---
        {
            const uint32_t nsteps  = 12u;
            uint32_t layer   = SIM_LAYERS_VA + 0u * 0x400u;
            uint32_t lvtbl   = 0x041C39D0u;
            uint32_t stepbuf = SIM_STEPBUFS_VA;
            uint32_t dm_base = SIM_DMS_VA;
            memset(m + layer, 0, 0x400u);
            memset(m + stepbuf, 0, nsteps * 0x820u);
            memset(m + dm_base, 0, 0x40000u);
            le_st64(m + layer + 0x00u, lvtbl);
            le_st32(m + layer + 0x08u, 0u);
            le_st8(m + layer + 0x89u, 0x04u);
            le_st8(m + layer + 0xD49u, 0x00u);
            le_st32(m + layer + 0xB0u, nsteps);
            le_st64(m + layer + 0xB8u, stepbuf);
            le_st64(m + lvtbl + 0x20u, PC_GET_NUM_STEPS);
            le_st64(m + lvtbl + 0x28u, PC_GET_STEP_NAME);
            le_st64(m + lvtbl + 0x48u, PC_PRE_DRAW);
            le_st64(m + lvtbl + 0x50u, 0x02AB4090ull);
            le_st64(m + lvtbl + 0x58u, 0x02AB40D0ull);
            le_st64(m + lvtbl + 0x60u, 0x02AB40E0ull);
            le_st64(m + lvtbl + 0x68u, 0x02AB40F0ull);
            le_st64(m + lvtbl + 0x70u, PC_POST_DRAW);
            le_st64(m + lvtbl + 0x78u, PC_IS_SKIP_STEP);
            le_st64(m + lvtbl + 0x80u, PC_IS_SUBDRAW);

            uint32_t dlg_vtbl  = dm_base + 0x3F000u;
            le_st64(m + dlg_vtbl, PC_DELEGATE_INV);
            uint32_t dm_cursor = 0u;
            for (uint32_t s = 0u; s < nsteps; s++) {
                uint32_t sb      = stepbuf + s * 0x820u;
                uint32_t ptr_arr = dm_base + 0x20000u + s * 0x400u;
                uint32_t nmeth   = (s == 10u) ? 7u : ((s == 11u) ? 6u : 1u); // step 10: 6 active + 1 inactive; step 11: 6 active -> bw=12, bact=2
                le_st8(m + sb + 0x818u, 1u);
                le_st32(m + sb + 0x08u, nmeth);
                le_st64(m + sb + 0x10u, ptr_arr);
                for (uint32_t k = 0u; k < nmeth; k++) {
                    uint32_t dm = dm_base + (dm_cursor++) * 0x80u;
                    le_st64(m + ptr_arr + k * 8u, dm);
                    uint8_t active = (s == 10u && k == 2u) ? 0u : 1u;
                    le_st8(m + dm + 0x38u, active);
                    le_st64(m + dm + 0x3Cu, dlg_vtbl);
                    le_st64(m + dm + 0x44u, dm);
                    // Register 0x02ab4980 at k=0 of EVERY step (matching real Layer3D!):
                    // With 0x041C39D0 added to t22_dm_is_stateful(), steps 10 & 11 are non-stateful!
                    uint64_t mptr = (k == 0u) ? 0x02AB4980ull : 0x02123456ull;
                    le_st64(m + dm + 0x4Cu, mptr);
                    le_st64(m + dm + 0x54u, 0ull);
                    le_st32(m + dm + 0x60u, 13001u + s * 31u + k);
                    le_st32(m + dm + 0x64u, k);
                }
            }

            // Serial reference
            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            g_t22_render_smp_enable = 0u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer; main_cpu.x[2] = 0x12000ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            uint64_t ser_dt = s_last_post_draw_dirty_tex;
            FrameSnap ser13a;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ser13a, true);

            // Immediate 3-way cs3 on flattened 2-step run (Core 2 + Core 0 both idle at t=0!)
            uint32_t hw0[3] = {0, 0, 0}, cs0 = 0, q0 = 0, cam0 = 0, to0 = 0, cs3_0 = 0, lj0 = 0;
            game_hot_hle_t22_render_smp_get_helper_cores(hw0, &cs0);
            game_hot_hle_t22_render_smp_get_quarantine_stats(&q0, &cam0, &to0, &cs3_0);
            game_hot_hle_t22_render_smp_get_late_join_stats(&lj0);

            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            g_nvn_last_frame_draws = 950u;
            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            le_st32(m + layer + 0xC0u, 0u);
            g_t22_render_smp_enable = 1u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer; main_cpu.x[2] = 0x12000ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);

            uint32_t bm = 0, bw = 0, bact = 0;
            game_hot_hle_t22_render_smp_get_last_coarse_topo(&bm, &bw, &bact);
            uint32_t hw1[3] = {0, 0, 0}, cs1 = 0, q1 = 0, cam1 = 0, to1 = 0, cs3_1 = 0, lj1 = 0;
            game_hot_hle_t22_render_smp_get_helper_cores(hw1, &cs1);
            game_hot_hle_t22_render_smp_get_quarantine_stats(&q1, &cam1, &to1, &cs3_1);
            game_hot_hle_t22_render_smp_get_late_join_stats(&lj1);
            FrameSnap smp13a;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp13a, true);
            if (bm != 3u || bw != 12u || bact != 2u ||
                cs3_1 != cs3_0 + 1u || hw1[1] <= hw0[1] || hw1[2] <= hw0[2] ||
                s_last_post_draw_dirty_tex != ser_dt ||
                compare_gpu_streams(&ser13a, &smp13a, true, 0x12000u, 0x12101u,
                                    "SMP Test 13A (0x041C39D0 Flattened 2-Step 3-Way)", 0u) != 0) {
                fprintf(stderr, "SMP Test 13A (immediate 3-way) FAILED: bm=%u bw=%u bact=%u cs3=%u hw=(c0:%u c2:%u)\n",
                        bm, bw, bact, cs3_1 - cs3_0, hw1[1] - hw0[1], hw1[2] - hw0[2]);
                return 32;
            }

            // Late-join 3-way cs3 on the SAME flattened 2-step run (Core 2 & Core 0 busy at t=0!)
            // Run 8 frames so both late-joining helpers reliably claim chunks even under 16-way host CPU load.
            for (int lj_iter = 0; lj_iter < 8; lj_iter++) {
                reset_display(m, 0x0048u);
                s_last_post_draw_dirty_tex = 0ull;
                le_st32(m + layer + 0xC0u, 0u);
                le_st32(m + wrk1 + 0x108u, 1u); le_st32(m + wrk1 + 0x128u, 1u); le_st32(m + wrk1 + 0x158u + 0x20u, 0u);
                le_st32(m + wrk2 + 0x108u, 1u); le_st32(m + wrk2 + 0x128u, 1u); le_st32(m + wrk2 + 0x158u + 0x20u, 0u);
                sim_mark_worker_dormant(m, wrk0);
                s_lj_hook_layer_va   = layer;
                s_lj_hook_base_key   = 0x12102u + (uint32_t)lj_iter * 0x102u;
                s_lj_worker_c2_va    = wrk2;
                s_lj_worker_c0_va    = wrk1;
                s_lj_gx2_clear_at_dm = 0u;
                __atomic_store_n(&s_lj_dm_counter, 0u, __ATOMIC_SEQ_CST);
                s_lj_c2_wake_at_dm   = 10u; // wake Core 2 on 1st DM of step 10 (Chunk 0)
                s_lj_c0_wake_at_dm   = 2u;  // wake Core 0 on 2nd DM (Chunk 1)
                game_hot_hle_t22_render_smp_get_late_join_stats(&s_lj_iter_lj0);
                __atomic_store_n(&s_lj_helper_seen_mask, 0u, __ATOMIC_SEQ_CST);
                s_lj_sync_3way       = 1u;
                main_cpu.x[0] = self;
                main_cpu.pc   = 0x02B4CED0ull;
                rt_dispatch(&main_cpu);
                s_lj_sync_3way = 0u;
                s_lj_hook_layer_va = 0u; s_lj_worker_c2_va = 0u; s_lj_worker_c0_va = 0u;

                FrameSnap smp13a_lj;
                capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp13a_lj, true);
                if (s_last_post_draw_dirty_tex != ser_dt ||
                    compare_gpu_streams(&ser13a, &smp13a_lj, true,
                                        0x12102u + (uint32_t)lj_iter * 0x102u,
                                        0x12203u + (uint32_t)lj_iter * 0x102u,
                                        "SMP Test 13A (Flattened 2-Step Late-Join 3-Way)", 1u) != 0) {
                    fprintf(stderr, "SMP Test 13A (late-join 3-way) stream mismatch at iter=%d\n", lj_iter);
                    return 33;
                }
            }
            uint32_t hw2[3] = {0, 0, 0}, cs2 = 0, q2 = 0, cam2 = 0, to2 = 0, cs3_2 = 0, lj2 = 0;
            game_hot_hle_t22_render_smp_get_helper_cores(hw2, &cs2);
            game_hot_hle_t22_render_smp_get_quarantine_stats(&q2, &cam2, &to2, &cs3_2);
            game_hot_hle_t22_render_smp_get_late_join_stats(&lj2);
            if ((lj2 - lj1) < 2u || (cs3_2 - cs3_1) < 1u ||
                hw2[1] <= hw1[1] || hw2[2] <= hw1[2]) {
                fprintf(stderr, "SMP Test 13A (late-join 3-way) FAILED: lj=%u cs3=%u hw=(c0:%u c2:%u)\n",
                        lj2 - lj1, cs3_2 - cs3_1, hw2[1] - hw1[1], hw2[2] - hw1[2]);
                return 33;
            }
        }

        // --- 13B: n_helpers == 0 -> late-join with 2 chunks (max_lj_chunks == 2, peek_next < n_chunks) ---
        {
            const uint32_t nsteps  = 12u;
            uint32_t layer   = SIM_LAYERS_VA + 1u * 0x400u;
            uint32_t lvtbl   = 0x041C39D0u;
            uint32_t stepbuf = SIM_STEPBUFS_VA + 1u * (24u * 0x820u);
            uint32_t dm_base = SIM_DMS_VA + 1u * 0x40000u;
            memset(m + layer, 0, 0x400u);
            memset(m + stepbuf, 0, nsteps * 0x820u);
            memset(m + dm_base, 0, 0x40000u);
            le_st64(m + layer + 0x00u, lvtbl);
            le_st32(m + layer + 0x08u, 1u);
            le_st8(m + layer + 0x89u, 0x04u);
            le_st8(m + layer + 0xD49u, 0x00u);
            le_st32(m + layer + 0xB0u, nsteps);
            le_st64(m + layer + 0xB8u, stepbuf);
            uint32_t dlg_vtbl  = dm_base + 0x3F000u;
            le_st64(m + dlg_vtbl, PC_DELEGATE_INV);
            uint32_t dm_cursor = 0u;
            for (uint32_t s = 0u; s < nsteps; s++) {
                uint32_t sb      = stepbuf + s * 0x820u;
                uint32_t ptr_arr = dm_base + 0x20000u + s * 0x400u;
                le_st8(m + sb + 0x818u, 1u);
                le_st32(m + sb + 0x08u, 1u); // Exactly 1 DM per step -> steps 10..11 form bm=1, bw=2, bact=2!
                le_st64(m + sb + 0x10u, ptr_arr);
                uint32_t dm = dm_base + (dm_cursor++) * 0x80u;
                le_st64(m + ptr_arr, dm);
                le_st8(m + dm + 0x38u, 1u);
                le_st64(m + dm + 0x3Cu, dlg_vtbl);
                le_st64(m + dm + 0x44u, dm);
                le_st64(m + dm + 0x4Cu, (s >= 10u) ? 0x02123456ull : 0x02AB4980ull);
                le_st64(m + dm + 0x54u, 0ull);
                le_st32(m + dm + 0x60u, 13201u + s * 17u);
                le_st32(m + dm + 0x64u, 0u);
            }

            // Serial reference
            reset_display(m, 0x0048u);
            g_t22_render_smp_enable = 0u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer; main_cpu.x[2] = 0x12300ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            FrameSnap ser13b;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ser13b, true);

            // Core 2 starts BUSY at t=0 (n_helpers == 0), becomes dormant during Chunk 0 (step 10)
            // -> Core 1 arms the 2-chunk queue and Core 2 late-joins onto Chunk 1 (step 11)!
            uint32_t hw0[3] = {0, 0, 0}, cs0 = 0, lj0 = 0;
            game_hot_hle_t22_render_smp_get_helper_cores(hw0, &cs0);
            game_hot_hle_t22_render_smp_get_late_join_stats(&lj0);

            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            g_nvn_last_frame_draws = 600u; // want_helpers = 1u, max_lj_chunks = 2u!
            reset_display(m, 0x0048u);
            le_st32(m + layer + 0xC0u, 0u);
            le_st32(m + wrk1 + 0x108u, 1u); le_st32(m + wrk1 + 0x128u, 1u); le_st32(m + wrk1 + 0x158u + 0x20u, 0u);
            le_st32(m + wrk2 + 0x108u, 1u); le_st32(m + wrk2 + 0x128u, 1u); le_st32(m + wrk2 + 0x158u + 0x20u, 0u);
            sim_mark_worker_dormant(m, wrk0);
            s_lj_hook_layer_va   = layer;
            s_lj_hook_base_key   = 0x12300u;
            s_lj_worker_c2_va    = wrk2;
            s_lj_worker_c0_va    = 0u;
            s_lj_gx2_clear_at_dm = 0u;
            __atomic_store_n(&s_lj_dm_counter, 0u, __ATOMIC_SEQ_CST);
            s_lj_c2_wake_at_dm   = 10u; // wake Core 2 during Chunk 0 (step 10)!
            s_lj_c0_wake_at_dm   = 99u;
            g_t22_render_smp_enable = 1u;
            main_cpu.x[0] = self;
            main_cpu.pc   = 0x02B4CED0ull;
            rt_dispatch(&main_cpu);
            s_lj_hook_layer_va = 0u; s_lj_worker_c2_va = 0u;

            uint32_t bm = 0, bw = 0, bact = 0;
            game_hot_hle_t22_render_smp_get_last_coarse_topo(&bm, &bw, &bact);
            uint32_t hw1[3] = {0, 0, 0}, cs1 = 0, lj1 = 0;
            game_hot_hle_t22_render_smp_get_helper_cores(hw1, &cs1);
            game_hot_hle_t22_render_smp_get_late_join_stats(&lj1);
            FrameSnap smp13b;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp13b, true);
            if (bm != 1u || bw != 2u || bact != 2u ||
                (lj1 - lj0) != 1u || hw1[2] != hw0[2] + 1u ||
                compare_gpu_streams(&ser13b, &smp13b, true, 0x12300u, 0x12401u,
                                    "SMP Test 13B (2-Chunk Late-Join n_helpers=0)", 0u) != 0) {
                fprintf(stderr, "SMP Test 13B (2-chunk late-join) FAILED: bm=%u bw=%u bact=%u lj=%u hw_c2=%u\n",
                        bm, bw, bact, lj1 - lj0, hw1[2] - hw0[2]);
                return 34;
            }
        }

        // --- 13C: Removed t=0 max_non_gx2 clamp -> Core 0 dynamically late-joins when g_gx2_replaying 1->0 ---
        {
            uint32_t saved_wi_13c = s_work_iters;
            s_work_iters = 1200000u; // Ample per-DM work so Core 0 wakes reliably even under heavy host CPU saturation!
            uint32_t layer = build_layer3d_wave_pattern(m, 0u, 9955u, false, true, false);
            le_st8(m + layer + 0xD49u, 8u); // best_step_k=3 (steps 3..10 in 6-chunk run; steps 0..2 < 3 in Phase 2A)
            reset_display(m, 0x0048u);
            g_t22_render_smp_enable = 0u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer; main_cpu.x[2] = 0x12500ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            FrameSnap ser13c;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ser13c, true);

            uint32_t hw0[3] = {0, 0, 0}, cs0 = 0, q0 = 0, cam0 = 0, to0 = 0, cs3_0 = 0, lj0 = 0;
            game_hot_hle_t22_render_smp_get_helper_cores(hw0, &cs0);
            game_hot_hle_t22_render_smp_get_quarantine_stats(&q0, &cam0, &to0, &cs3_0);
            game_hot_hle_t22_render_smp_get_late_join_stats(&lj0);

            // Start with g_gx2_replaying == 1u at t=0, Core 2 idle, Core 0 dormant (blocked ONLY by GX2):
            // want_helpers MUST stay 2u (no permanent t=0 clamp!), Core 2 joins at t=0, and when
            // g_gx2_replaying drops to 0 mid-Chunk 0 (step 3), Core 0 dynamically late-joins -> cs3++!
            __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
            g_nvn_last_frame_draws = 950u;
            reset_display(m, 0x0048u);
            le_st32(m + layer + 0xC0u, 0u);
            sim_mark_worker_dormant(m, wrk0);
            sim_mark_worker_dormant(m, wrk1);
            sim_mark_worker_dormant(m, wrk2);
            s_lj_hook_layer_va   = layer;
            s_lj_hook_base_key   = 0x12500u;
            s_lj_worker_c2_va    = 0u;
            s_lj_worker_c0_va    = 0u;
            s_lj_gx2_clear_at_dm = 1u; // Clear g_gx2_replaying during Chunk 0 (step 3, after t=0 claim)!
            __atomic_store_n(&s_lj_dm_counter, 0u, __ATOMIC_SEQ_CST);
            s_lj_c2_wake_at_dm   = 3u;
            s_lj_c0_wake_at_dm   = 99u;
            g_t22_render_smp_enable = 1u;
            main_cpu.x[0] = self;
            main_cpu.pc   = 0x02B4CED0ull;
            rt_dispatch(&main_cpu);
            s_lj_hook_layer_va = 0u; s_lj_gx2_clear_at_dm = 0u;
            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            s_work_iters       = saved_wi_13c;

            uint32_t hw1[3] = {0, 0, 0}, cs1 = 0, q1 = 0, cam1 = 0, to1 = 0, cs3_1 = 0, lj1 = 0;
            game_hot_hle_t22_render_smp_get_helper_cores(hw1, &cs1);
            game_hot_hle_t22_render_smp_get_quarantine_stats(&q1, &cam1, &to1, &cs3_1);
            game_hot_hle_t22_render_smp_get_late_join_stats(&lj1);
            FrameSnap smp13c;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp13c, true);
            if ((lj1 - lj0) < 1u || (cs3_1 - cs3_0) < 1u ||
                hw1[1] <= hw0[1] || hw1[2] <= hw0[2] ||
                compare_gpu_streams(&ser13c, &smp13c, true, 0x12500u, 0x12601u,
                                    "SMP Test 13C (Dynamic GX2 1->0 Core 0 Late-Join)", 0u) != 0) {
                fprintf(stderr, "SMP Test 13C (GX2 1->0 late-join) FAILED: lj=%u cs3=%u hw=(c0:%u c2:%u)\n",
                        lj1 - lj0, cs3_1 - cs3_0, hw1[1] - hw0[1], hw1[2] - hw0[2]);
                return 35;
            }
        }

        s_work_iters = saved_work_iters;
        s_check_shader_mode_reset = 0;
        if (s_core_arena_collisions != 0u || s_stateful_races != 0u || s_stale_shader_mode_hits != 0u) {
            fprintf(stderr, "SMP Test 13 FAILED safety checks: coll=%u races=%u stale=%u\n",
                    s_core_arena_collisions, s_stateful_races, s_stale_shader_mode_hits);
            return 36;
        }
        printf("  [PASS] SMP Test 13 (0x041C39D0 + Flattened 2-Step 3-Way cs3 + 2-Chunk Late-Join n_helpers=0 + GX2 1->0 Core 0 Late-Join): "
               "stale=0 collisions=0 races=0 100%% bit-identical\n");
    }

    // ------------------------------------------------------------------------
    // SMP Test 14 (Island Multi-Core Scaling Fixes):
    //   14A. Concurrent 2-Core Stage 8 Large Layer3D Execution (Core 1 + Core 2 -> mask=0x5u
    //        when nj8 >= 2): 2 real pthreads concurrently drain 2 heavy retail bit12=0 Layer3D
    //        layers -> 0 arena collisions, 0 stateful races, 100% bit-identical post-sort GPU stream!
    //   14B. Same-Step Double-Barrier 2-Coarse-Split ([0x02ab4980] -> [12 DMs] -> [0x02ab4980] ->
    //        [10 DMs] inside Step 5): proves BOTH stateless runs split in strict chronological order
    //        with fixed non-drifting origins (0, 4/8, 5/8), exact draw_ctx+0x80 & RenderInfo+0x40
    //        barrier propagation across Split #0 -> barrier -> Split #1, exact +0x108 dirty-tex
    //        OR-merge, 0 stale mShaderMode, and 100% bit-identical GPU command stream!
    //   14C. Diagnostic Skip Counters (c2_busy, c0_gx2, bm0): verifies each counter increments
    //        under its exact skip condition (Core 2 busy vs Core 0 GX2 busy vs best_mode == 0)!
    // ------------------------------------------------------------------------
    {
        uint32_t self = SIM_SCENE_VA;
        uint32_t wrk0 = SIM_SCENE_VA + 0x1200u;
        uint32_t wrk1 = SIM_SCENE_VA + 0x1400u;
        uint32_t wrk2 = SIM_SCENE_VA + 0x1600u;

        s_core_arena_collisions   = 0u;
        s_stateful_races          = 0u;
        s_stale_shader_mode_hits  = 0u;
        s_check_shader_mode_reset = 1;
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        g_nvn_last_frame_draws    = 950u;

        // --- 14A: 2 Large retail bit12=0 Layer3D layers concurrently on Core 1 (sw0) + Core 2 (sw2) ---
        for (uint32_t f = 0u; f < 10u; f++) {
            uint32_t l0 = build_layer3d_wave_pattern(m, 0u, 14000u + f * 2u,      false, true, false);
            uint32_t l1 = build_layer3d_wave_pattern(m, 1u, 14000u + f * 2u + 1u, false, true, false);

            reset_display(m, 0x0048u);
            g_t22_render_smp_enable = 0u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = l0; main_cpu.x[2] = 0x14000ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = l1; main_cpu.x[2] = 0x14102ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            FrameSnap ser14a;
            capture_frame_snap(m, SIM_DISPLAY_VA, 0u, &ser14a, true);

            reset_display(m, 0x0048u);
            le_st32(m + l0 + 0xC0u, 0u);
            le_st32(m + l1 + 0xC0u, 0u);
            g_t22_render_smp_enable = 1u;
            volatile uint32_t next_l = 0u;
            QueueWorkerArg wargs[2];
            memset(wargs, 0, sizeof(wargs));
            wargs[0].m = m; wargs[0].sw_core = 0u; wargs[0].nlayers = 2u; wargs[0].next_layer = &next_l;
            wargs[0].layer_vas[0] = l0; wargs[0].layer_vas[1] = l1;
            wargs[1] = wargs[0]; wargs[1].sw_core = 2u;

            WiiuThread *wt2 = wiiu_thread_create("LargeC2", queue_worker_fn, &wargs[1], 0, 16, WIIU_CORE_IO);
            queue_worker_fn(&wargs[0]);
            wiiu_thread_join(wt2);

            FrameSnap smp14a;
            capture_frame_snap(m, SIM_DISPLAY_VA, 0u, &smp14a, true);
            if (compare_gpu_streams(&ser14a, &smp14a, false, 0u, 0u,
                                    "SMP Test 14A (2-Core Concurrent Large Layer3D)", f) != 0) {
                return 37;
            }
        }

        // --- 14B: Same-step double-barrier 2-coarse-split inside Step 5 ---
        {
            const uint32_t nsteps  = 8u;
            uint32_t layer   = SIM_LAYERS_VA + 0u * 0x400u;
            uint32_t lvtbl   = 0x041AE918u;
            uint32_t stepbuf = SIM_STEPBUFS_VA;
            uint32_t dm_base = SIM_DMS_VA;
            memset(m + layer, 0, 0x400u);
            memset(m + stepbuf, 0, nsteps * 0x820u);
            memset(m + dm_base, 0, 0x40000u);
            le_st64(m + layer + 0x00u, lvtbl);
            le_st32(m + layer + 0x08u, 0u);
            le_st8(m + layer + 0x89u, 0x04u);
            le_st8(m + layer + 0xD49u, 0x00u);
            le_st32(m + layer + 0xB0u, nsteps);
            le_st64(m + layer + 0xB8u, stepbuf);
            uint32_t dlg_vtbl = dm_base + 0x3F000u;
            le_st64(m + dlg_vtbl, PC_DELEGATE_INV);

            uint32_t dm_cursor = 0u;
            for (uint32_t s = 0u; s < nsteps; s++) {
                uint32_t sb      = stepbuf + s * 0x820u;
                uint32_t ptr_arr = dm_base + 0x20000u + s * 0x400u;
                // Step 5: [barrier0] -> [12 stateless] -> [barrier1] -> [10 stateless] -> [barrier2]
                // All other steps: 1 stateful barrier only!
                uint32_t nmeth   = (s == 5u) ? 25u : 1u;
                le_st8(m + sb + 0x818u, 1u);
                le_st32(m + sb + 0x08u, nmeth);
                le_st64(m + sb + 0x10u, ptr_arr);
                for (uint32_t k = 0u; k < nmeth; k++) {
                    uint32_t dm = dm_base + (dm_cursor++) * 0x80u;
                    le_st64(m + ptr_arr + k * 8u, dm);
                    le_st8(m + dm + 0x38u, 1u);
                    le_st64(m + dm + 0x3Cu + 0x00u, dlg_vtbl);
                    bool is_bar = (s != 5u) || (k == 0u || k == 13u || k == 24u);
                    le_st64(m + dm + 0x3Cu + 0x10u, is_bar ? PC_STATEFUL_METH : PC_DRAW_METHOD);
                    le_st32(m + dm + 0x20u, 14500u + s * 29u + k * 3u);
                    le_st32(m + dm + 0x24u, k);
                }
            }

            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            g_t22_render_smp_enable = 0u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer; main_cpu.x[2] = 0x14500ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            uint64_t ser_dt = s_last_post_draw_dirty_tex;
            FrameSnap ser14b;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ser14b, true);
            assert(ser14b.count == 1u);

            uint32_t hw0[3] = {0, 0, 0}, cs0 = 0, hw1[3] = {0, 0, 0}, cs1 = 0;
            game_hot_hle_t22_render_smp_get_helper_cores(hw0, &cs0);

            uint32_t saved_3way_thresh_14b = g_t22_coarse_3way_min_draws;
            g_t22_coarse_3way_min_draws = 700u;
            g_nvn_last_frame_draws = 600u; // 2-way x 2 same-step splits -> 5 fixed-origin DLs!
            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            le_st32(m + layer + 0xC0u, 0u);
            g_t22_render_smp_enable = 1u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer; main_cpu.x[2] = 0x14500ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            g_t22_coarse_3way_min_draws = saved_3way_thresh_14b;
            uint64_t smp_dt = s_last_post_draw_dirty_tex;
            FrameSnap smp14b;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp14b, true);
            game_hot_hle_t22_render_smp_get_helper_cores(hw1, &cs1);

            const uint32_t off0 = ((SIM_CMD_ARENA_CAP * 8u) >> 4) & ~0xFFFu;
            const uint32_t off1 = ((SIM_CMD_ARENA_CAP * 9u) >> 4) & ~0xFFFu;
            uint32_t arr = le_ld32(m + SIM_DISPLAY_VA + 0xC30u);
            uint32_t o0 = le_ld32(m + le_ld32(m + arr + 0u)  + 0x08u);
            uint32_t o1 = le_ld32(m + le_ld32(m + arr + 8u)  + 0x08u);
            uint32_t o2 = le_ld32(m + le_ld32(m + arr + 16u) + 0x08u);
            uint32_t o3 = le_ld32(m + le_ld32(m + arr + 24u) + 0x08u);
            uint32_t o4 = le_ld32(m + le_ld32(m + arr + 32u) + 0x08u);
            if ((cs1 - cs0) != 2u || smp14b.count != 5u || smp_dt != ser_dt ||
                o0 != SIM_CMD_ARENA_0 ||
                o1 != (SIM_CMD_ARENA_2 + off0) ||
                o2 != (SIM_CMD_ARENA_0 + off0) ||
                o3 != (SIM_CMD_ARENA_2 + off1) ||
                o4 != (SIM_CMD_ARENA_0 + off1) ||
                compare_gpu_streams(&ser14b, &smp14b, true, 0x14500u, 0x14601u,
                                    "SMP Test 14B (Same-Step Double-Barrier 2 Splits)", 0u) != 0) {
                fprintf(stderr, "SMP Test 14B FAILED: cs=%u cnt=%u dt=0x%llx/0x%llx origins=(0x%x,0x%x,0x%x,0x%x,0x%x)\n",
                        cs1 - cs0, smp14b.count,
                        (unsigned long long)smp_dt, (unsigned long long)ser_dt,
                        o0, o1, o2, o3, o4);
                return 38;
            }
        }

        // --- 14C: Diagnostic counters c2_busy, c0_gx2, bm0 ---
        {
            uint32_t c2b0 = 0, c0g0 = 0, bm0_0 = 0;
            uint32_t c2b1 = 0, c0g1 = 0, bm0_1 = 0;
            game_hot_hle_t22_render_smp_get_skip_diag(&c2b0, &c0g0, &bm0_0);

            // 1) Core 2 busy + Core 0 GX2 busy inside draw wave
            uint32_t layer_mix = build_layer3d_wave_pattern(m, 0u, 14900u, false, true, false);
            reset_display(m, 0x0048u);
            le_st32(m + wrk1 + 0x108u, 0u); le_st32(m + wrk1 + 0x128u, 0u); le_st32(m + wrk1 + 0x158u + 0x20u, 2u);
            le_st32(m + wrk2 + 0x108u, 1u); le_st32(m + wrk2 + 0x128u, 1u); le_st32(m + wrk2 + 0x158u + 0x20u, 0u);
            sim_mark_worker_dormant(m, wrk0);
            s_lj_hook_layer_va   = layer_mix;
            s_lj_hook_base_key   = 0x14800u;
            s_lj_worker_c2_va    = 0u;
            s_lj_worker_c0_va    = 0u;
            s_lj_gx2_clear_at_dm = 0u;
            __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
            g_nvn_last_frame_draws = 950u;
            g_t22_render_smp_enable = 1u;
            main_cpu.x[0] = self;
            main_cpu.pc   = 0x02B4CED0ull;
            rt_dispatch(&main_cpu);
            s_lj_hook_layer_va = 0u;
            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);

            // 2) Pure-stateful Layer3D (best_mode == 0)
            uint32_t layer_st = build_layer3d_wave_pattern(m, 0u, 14901u, true, true, false);
            reset_display(m, 0x0048u);
            g_nvn_last_frame_draws = 600u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer_st; main_cpu.x[2] = 0x14900ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);

            game_hot_hle_t22_render_smp_get_skip_diag(&c2b1, &c0g1, &bm0_1);
            if ((c2b1 - c2b0) < 2u || (c0g1 - c0g0) < 2u || (bm0_1 - bm0_0) != 1u) {
                fprintf(stderr, "SMP Test 14C diag counters FAILED: c2_busy=%u c0_gx2=%u bm0=%u\n",
                        c2b1 - c2b0, c0g1 - c0g0, bm0_1 - bm0_0);
                return 39;
            }
            s_check_shader_mode_reset = 0;
            if (s_core_arena_collisions != 0u || s_stateful_races != 0u || s_stale_shader_mode_hits != 0u) {
                fprintf(stderr, "SMP Test 14 safety FAILED: coll=%u races=%u stale=%u\n",
                        s_core_arena_collisions, s_stateful_races, s_stale_shader_mode_hits);
                return 40;
            }
            printf("  [PASS] SMP Test 14 (2-Core Large Layer3D 0x5 + Same-Step Double-Barrier 2-Split + Diag c2_busy=%u c0_gx2=%u bm0=%u): "
                   "stale=0 collisions=0 races=0 100%% bit-identical\n",
                   c2b1 - c2b0, c0g1 - c0g0, bm0_1 - bm0_0);
        }
    }

    // ------------------------------------------------------------------------
    // SMP Test 15 (Wave C1 3-Core Render SMP Unblockers + C5 Empty Stage Skip):
    //   15A. Root Cause A: 3-active-step bm=3 flattening (bact=3, bw=6 with an empty
    //        intermediate step -> 6 chunks!), immediate 3-way at draws=500 (default 400
    //        threshold) AND late-join 3-way cs3 >= 1 + bit-identical GPU stream, PLUS
    //        boundary check (bact=3, bw=3 stays bm=1).
    //   15B. Root Cause B: rem_chunks == 2 simultaneous late-join of Core 0 + Core 2
    //        (3 chunks, both busy at t=0, both dormant during Chunk 0 -> max_new=2,
    //        Caller yields last 2 chunks -> lj+=2, cs3+=1, 0 double-exec, 0 missed!).
    //   15C. Root Cause C: 2 disjoint whitelisted ModelScene::draw runs ([48 shapes] +
    //        [3 non-whitelisted] + [24 shapes]) at draws=500 -> BOTH split in parallel,
    //        md_3way >= 1 at >=48 shapes, dirty fog UBO pre-warm on both runs, fixed
    //        slots, +0xf8 preserved, +0x108 merged, 100% bit-identical draw order, PLUS
    //        16-shape min threshold (16 splits, 15 stays serial).
    //   15D. C5 Empty ModelScene Stage Sync Skip: proves empty stages skip WorkerMgr
    //        run+sync while matching exact WorkerMgr/Worker[0] guest memory state, and
    //        NEVER skips when any worker has queued jobs, num_jqs != 0, or event != 2.
    // ------------------------------------------------------------------------
    {
        uint32_t self = SIM_SCENE_VA;
        uint32_t wrk0 = SIM_SCENE_VA + 0x1200u;
        uint32_t wrk1 = SIM_SCENE_VA + 0x1400u;
        uint32_t wrk2 = SIM_SCENE_VA + 0x1600u;
        uint32_t saved_work_iters = s_work_iters;
        s_work_iters = 25000u;
        s_core_arena_collisions   = 0u;
        s_stateful_races          = 0u;
        s_stale_shader_mode_hits  = 0u;
        s_check_shader_mode_reset = 1;
        assert(g_t22_coarse_3way_min_draws == 400u);

        // --- 15A: 3-active-step bm=3 flattening (bact=3, bw=6 + empty middle step -> 6 chunks) ---
        {
            const uint32_t nsteps  = 14u;
            uint32_t layer   = SIM_LAYERS_VA + 0u * 0x400u;
            uint32_t lvtbl   = 0x041C39D0u;
            uint32_t stepbuf = SIM_STEPBUFS_VA;
            uint32_t dm_base = SIM_DMS_VA;
            memset(m + layer, 0, 0x400u);
            memset(m + stepbuf, 0, nsteps * 0x820u);
            memset(m + dm_base, 0, 0x40000u);
            le_st64(m + layer + 0x00u, lvtbl);
            le_st32(m + layer + 0x08u, 0u);
            le_st8(m + layer + 0x89u, 0x04u);
            le_st8(m + layer + 0xD49u, 0x00u);
            le_st32(m + layer + 0xB0u, nsteps);
            le_st64(m + layer + 0xB8u, stepbuf);
            le_st64(m + lvtbl + 0x20u, PC_GET_NUM_STEPS);
            le_st64(m + lvtbl + 0x28u, PC_GET_STEP_NAME);
            le_st64(m + lvtbl + 0x48u, PC_PRE_DRAW);
            le_st64(m + lvtbl + 0x50u, 0x02AB4090ull);
            le_st64(m + lvtbl + 0x58u, 0x02AB40D0ull);
            le_st64(m + lvtbl + 0x60u, 0x02AB40E0ull);
            le_st64(m + lvtbl + 0x68u, 0x02AB40F0ull);
            le_st64(m + lvtbl + 0x70u, PC_POST_DRAW);
            le_st64(m + lvtbl + 0x78u, PC_IS_SKIP_STEP);
            le_st64(m + lvtbl + 0x80u, PC_IS_SUBDRAW);

            uint32_t dlg_vtbl = dm_base + 0x3F000u;
            le_st64(m + dlg_vtbl, PC_DELEGATE_INV);
            uint32_t dm_cursor = 0u;
            // Steps 0..9: stateful 0x02ab4980 on {0,1,2,4,5,7,9}, isolated 1 DM on {3,6,8}.
            // Steps 10..13 (non-stateful run!):
            //   Step 10: 2 active + 1 inactive DM
            //   Step 11: enabled with 0 active DMs (empty intermediate step inside [step_lo, step_hi)!)
            //   Step 12: 2 active DMs
            //   Step 13: 2 active DMs
            // Total: bact=3, bw=6 -> MUST flatten to bm=3 (6 chunks!), skipping empty Step 11!
            for (uint32_t s = 0u; s < nsteps; s++) {
                uint32_t sb      = stepbuf + s * 0x820u;
                uint32_t ptr_arr = dm_base + 0x20000u + s * 0x400u;
                uint32_t nmeth   = 1u;
                if (s == 10u)      nmeth = 3u;
                else if (s == 11u) nmeth = 1u; // inactive -> 0 active DMs
                else if (s == 12u) nmeth = 2u;
                else if (s == 13u) nmeth = 2u;
                le_st8(m + sb + 0x818u, 1u);
                le_st32(m + sb + 0x08u, nmeth);
                le_st64(m + sb + 0x10u, ptr_arr);
                for (uint32_t k = 0u; k < nmeth; k++) {
                    uint32_t dm = dm_base + (dm_cursor++) * 0x80u;
                    le_st64(m + ptr_arr + k * 8u, dm);
                    uint8_t active = ((s == 10u && k == 1u) || s == 11u) ? 0u : 1u;
                    le_st8(m + dm + 0x38u, active);
                    le_st64(m + dm + 0x3Cu, dlg_vtbl);
                    le_st64(m + dm + 0x44u, dm);
                    le_st64(m + dm + 0x4Cu, (s < 10u) ? 0x02AB4980ull : 0x02123456ull);
                    le_st64(m + dm + 0x54u, 0ull);
                    le_st32(m + dm + 0x20u, 15100u + s * 37u + k * 5u);
                    le_st32(m + dm + 0x24u, k);
                }
            }

            // Serial reference
            uint32_t saved_wi_15a = s_work_iters;
            s_work_iters = 400000u; // Same work iters for ser & smp so Core 0 wakes reliably under jobs=16!
            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            g_t22_render_smp_enable = 0u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer; main_cpu.x[2] = 0x15000ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            uint64_t ser_dt = s_last_post_draw_dirty_tex;
            FrameSnap ser15a;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ser15a, true);

            // Immediate 3-way at draws=500 (proves default 400 threshold unlocks 3-way!)
            uint32_t hw0[3] = {0, 0, 0}, cs0 = 0, q0 = 0, cam0 = 0, to0 = 0, cs3_0 = 0, lj0 = 0;
            game_hot_hle_t22_render_smp_get_helper_cores(hw0, &cs0);
            game_hot_hle_t22_render_smp_get_quarantine_stats(&q0, &cam0, &to0, &cs3_0);
            game_hot_hle_t22_render_smp_get_late_join_stats(&lj0);

            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            g_nvn_last_frame_draws = 500u;
            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            le_st32(m + layer + 0xC0u, 0u);
            g_t22_render_smp_enable = 1u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer; main_cpu.x[2] = 0x15000ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);

            uint32_t bm = 0, bw = 0, bact = 0;
            game_hot_hle_t22_render_smp_get_last_coarse_topo(&bm, &bw, &bact);
            uint32_t hw1[3] = {0, 0, 0}, cs1 = 0, q1 = 0, cam1 = 0, to1 = 0, cs3_1 = 0, lj1 = 0;
            game_hot_hle_t22_render_smp_get_helper_cores(hw1, &cs1);
            game_hot_hle_t22_render_smp_get_quarantine_stats(&q1, &cam1, &to1, &cs3_1);
            game_hot_hle_t22_render_smp_get_late_join_stats(&lj1);
            FrameSnap smp15a;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp15a, true);
            if (bm != 3u || bw != 6u || bact != 3u ||
                cs3_1 != cs3_0 + 1u || hw1[1] <= hw0[1] || hw1[2] <= hw0[2] ||
                s_last_post_draw_dirty_tex != ser_dt ||
                compare_gpu_streams(&ser15a, &smp15a, true, 0x15000u, 0x15101u,
                                    "SMP Test 15A (3-Step bm=3 Immediate 3-Way)", 0u) != 0) {
                fprintf(stderr, "SMP Test 15A (immediate 3-way) FAILED: bm=%u bw=%u bact=%u cs3=%u hw=(c0:%u c2:%u)\n",
                        bm, bw, bact, cs3_1 - cs3_0, hw1[1] - hw0[1], hw1[2] - hw0[2]);
                return 41;
            }

            // Late-join 6-chunk 3-way on the SAME 3-step flattened run (Core 2 & Core 0 busy at t=0!)
            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            le_st32(m + layer + 0xC0u, 0u);
            le_st32(m + wrk1 + 0x108u, 1u); le_st32(m + wrk1 + 0x128u, 1u); le_st32(m + wrk1 + 0x158u + 0x20u, 0u);
            le_st32(m + wrk2 + 0x108u, 1u); le_st32(m + wrk2 + 0x128u, 1u); le_st32(m + wrk2 + 0x158u + 0x20u, 0u);
            sim_mark_worker_dormant(m, wrk0);
            s_lj_hook_layer_va   = layer;
            s_lj_hook_base_key   = 0x15102u;
            s_lj_worker_c2_va    = wrk2;
            s_lj_worker_c0_va    = wrk1;
            s_lj_gx2_clear_at_dm = 0u;
            __atomic_store_n(&s_lj_dm_counter, 0u, __ATOMIC_SEQ_CST);
            s_lj_c2_wake_at_dm   = 10u; // wake Core 2 on 1st DM of step 10 (Chunk 0)
            s_lj_c0_wake_at_dm   = 2u;  // wake Core 0 on 2nd DM (Chunk 1)
            main_cpu.x[0] = self;
            main_cpu.pc   = 0x02B4CED0ull;
            rt_dispatch(&main_cpu);
            s_lj_hook_layer_va = 0u; s_lj_worker_c2_va = 0u; s_lj_worker_c0_va = 0u;
            s_work_iters = saved_wi_15a;

            uint32_t hw2[3] = {0, 0, 0}, cs2 = 0, q2 = 0, cam2 = 0, to2 = 0, cs3_2 = 0, lj2 = 0;
            game_hot_hle_t22_render_smp_get_helper_cores(hw2, &cs2);
            game_hot_hle_t22_render_smp_get_quarantine_stats(&q2, &cam2, &to2, &cs3_2);
            game_hot_hle_t22_render_smp_get_late_join_stats(&lj2);
            FrameSnap smp15a_lj;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp15a_lj, true);
            if ((lj2 - lj1) < 2u || (cs3_2 - cs3_1) < 1u ||
                smp15a_lj.count < 4u || smp15a_lj.count > 7u ||
                hw2[1] <= hw1[1] || hw2[2] <= hw1[2] ||
                s_last_post_draw_dirty_tex != ser_dt ||
                compare_gpu_streams(&ser15a, &smp15a_lj, true, 0x15102u, 0x15203u,
                                    "SMP Test 15A (3-Step 6-Chunk Late-Join 3-Way)", 1u) != 0) {
                fprintf(stderr, "SMP Test 15A (late-join 6-chunk) FAILED: cnt=%u lj=%u cs3=%u hw=(c0:%u c2:%u)\n",
                        smp15a_lj.count, lj2 - lj1, cs3_2 - cs3_1, hw2[1] - hw1[1], hw2[2] - hw1[2]);
                return 42;
            }
        }

        // --- 15B: rem_chunks == 2 simultaneous late-join of Core 0 + Core 2 (3-chunk run) ---
        {
            const uint32_t nsteps  = 13u;
            uint32_t layer   = SIM_LAYERS_VA + 1u * 0x400u;
            uint32_t lvtbl   = 0x041C39D0u;
            uint32_t stepbuf = SIM_STEPBUFS_VA + 1u * (24u * 0x820u);
            uint32_t dm_base = SIM_DMS_VA + 1u * 0x40000u;
            memset(m + layer, 0, 0x400u);
            memset(m + stepbuf, 0, nsteps * 0x820u);
            memset(m + dm_base, 0, 0x40000u);
            le_st64(m + layer + 0x00u, lvtbl);
            le_st32(m + layer + 0x08u, 1u);
            le_st8(m + layer + 0x89u, 0x04u);
            le_st8(m + layer + 0xD49u, 0x00u);
            le_st32(m + layer + 0xB0u, nsteps);
            le_st64(m + layer + 0xB8u, stepbuf);
            uint32_t dlg_vtbl = dm_base + 0x3F000u;
            le_st64(m + dlg_vtbl, PC_DELEGATE_INV);
            uint32_t dm_cursor = 0u;
            // Steps 10, 11, 12: 1 active DM each -> bact=3, bw=3 -> stays bm=1 -> n_chunks == 3!
            for (uint32_t s = 0u; s < nsteps; s++) {
                uint32_t sb      = stepbuf + s * 0x820u;
                uint32_t ptr_arr = dm_base + 0x20000u + s * 0x400u;
                le_st8(m + sb + 0x818u, 1u);
                le_st32(m + sb + 0x08u, 1u);
                le_st64(m + sb + 0x10u, ptr_arr);
                uint32_t dm = dm_base + (dm_cursor++) * 0x80u;
                le_st64(m + ptr_arr, dm);
                le_st8(m + dm + 0x38u, 1u);
                le_st64(m + dm + 0x3Cu, dlg_vtbl);
                le_st64(m + dm + 0x44u, dm);
                le_st64(m + dm + 0x4Cu, (s < 10u) ? 0x02AB4980ull : 0x02123456ull);
                le_st64(m + dm + 0x54u, 0ull);
                le_st32(m + dm + 0x20u, 15200u + s * 19u);
                le_st32(m + dm + 0x24u, 0u);
            }

            // Serial reference
            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            g_t22_render_smp_enable = 0u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer; main_cpu.x[2] = 0x15300ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            uint64_t ser_dt = s_last_post_draw_dirty_tex;
            FrameSnap ser15b;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ser15b, true);

            uint32_t hw0[3] = {0, 0, 0}, cs0 = 0, q0 = 0, cam0 = 0, to0 = 0, cs3_0 = 0, lj0 = 0;
            game_hot_hle_t22_render_smp_get_helper_cores(hw0, &cs0);
            game_hot_hle_t22_render_smp_get_quarantine_stats(&q0, &cam0, &to0, &cs3_0);
            game_hot_hle_t22_render_smp_get_late_join_stats(&lj0);

            // 10 iterations: BOTH Core 2 and Core 0 start BUSY at t=0 (n_chunks=3 -> Chunk 0 on Caller),
            // BOTH turn dormant SIMULTANEOUSLY on n_dm == 1 (during Chunk 0 -> rem_chunks == 2!).
            // Caller MUST claim max_new == 2 (Core 2 + Core 0 simultaneously) and yield Chunks 1 & 2!
            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            g_nvn_last_frame_draws = 500u;
            for (uint32_t it = 0u; it < 10u; it++) {
                uint32_t base_k = 0x15300u + it * 0x102u;
                reset_display(m, 0x0048u);
                s_last_post_draw_dirty_tex = 0ull;
                le_st32(m + layer + 0xC0u, 0u);
                le_st32(m + wrk1 + 0x108u, 1u); le_st32(m + wrk1 + 0x128u, 1u); le_st32(m + wrk1 + 0x158u + 0x20u, 0u);
                le_st32(m + wrk2 + 0x108u, 1u); le_st32(m + wrk2 + 0x128u, 1u); le_st32(m + wrk2 + 0x158u + 0x20u, 0u);
                sim_mark_worker_dormant(m, wrk0);
                s_lj_hook_layer_va   = layer;
                s_lj_hook_base_key   = base_k;
                s_lj_worker_c2_va    = wrk2;
                s_lj_worker_c0_va    = wrk1;
                s_lj_gx2_clear_at_dm = 0u;
                __atomic_store_n(&s_lj_dm_counter, 0u, __ATOMIC_SEQ_CST);
                s_lj_c2_wake_at_dm   = 10u;
                s_lj_c0_wake_at_dm   = 1u; // BOTH Core 2 and Core 0 become dormant on Chunk 0 (rem_chunks==2)!
                g_t22_render_smp_enable = 1u;
                main_cpu.x[0] = self;
                main_cpu.pc   = 0x02B4CED0ull;
                rt_dispatch(&main_cpu);
                s_lj_hook_layer_va = 0u; s_lj_worker_c2_va = 0u; s_lj_worker_c0_va = 0u;

                FrameSnap smp15b;
                capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp15b, true);
                if (s_last_post_draw_dirty_tex != ser_dt ||
                    compare_gpu_streams(&ser15b, &smp15b, true, base_k, base_k + 0x101u,
                                        "SMP Test 15B (rem_chunks==2 Simultaneous 2-Helper Late-Join)", it) != 0) {
                    return 43;
                }
            }
            uint32_t bm = 0, bw = 0, bact = 0;
            game_hot_hle_t22_render_smp_get_last_coarse_topo(&bm, &bw, &bact);
            uint32_t hw1[3] = {0, 0, 0}, cs1 = 0, q1 = 0, cam1 = 0, to1 = 0, cs3_1 = 0, lj1 = 0;
            game_hot_hle_t22_render_smp_get_helper_cores(hw1, &cs1);
            game_hot_hle_t22_render_smp_get_quarantine_stats(&q1, &cam1, &to1, &cs3_1);
            game_hot_hle_t22_render_smp_get_late_join_stats(&lj1);
            if (bm != 1u || bw != 3u || bact != 3u ||
                (lj1 - lj0) != 20u || (cs3_1 - cs3_0) != 10u ||
                hw1[1] <= hw0[1] || hw1[2] <= hw0[2]) {
                fprintf(stderr, "SMP Test 15B FAILED: bm=%u bw=%u bact=%u lj=%u cs3=%u hw=(c0:%u c2:%u)\n",
                        bm, bw, bact, lj1 - lj0, cs3_1 - cs3_0, hw1[1] - hw0[1], hw1[2] - hw0[2]);
                return 44;
            }
        }

        // --- 15C: ModelScene::draw 2 disjoint whitelisted runs + 48-shape 3-way + 16-shape min ---
        {
            uint32_t md_base   = SIM_MD_VA;
            uint32_t md_scene  = md_base + 0x0000u;
            uint32_t md_arg    = md_base + 0x1000u;
            uint32_t md_list   = md_base + 0x1200u;
            uint32_t md_views  = md_base + 0x1400u;
            uint32_t md_fogs   = md_base + 0x2000u;
            uint32_t md_ring   = md_base + 0x3000u;
            uint32_t md_cb_vt  = md_base + 0x3200u;
            uint32_t md_vt_nw  = md_base + 0x3300u;
            uint32_t md_vt_fm  = md_base + 0x3400u;
            uint32_t md_vt_nwl = md_base + 0x3500u;
            uint32_t md_fm_cb  = md_base + 0x3600u;
            uint32_t md_fm_cvt = md_base + 0x3640u;
            uint32_t md_items  = md_base + 0x4000u; // ptr array (128 * 8 B)
            uint32_t md_objs   = md_base + 0x5000u; // item structs (128 * 0x40 B)
            uint32_t md_models = md_base + 0x8000u; // model structs (128 * 0x300 B)
            memset(m + md_base, 0, 0x40000u);

            // Wire ring GOT at 0x0431A7B0 (saved & restored after 15C)
            uint32_t ring_got_va = md_base + 0x3180u;
            uint64_t saved_ring_got = le_ld64(m + 0x0431A7B0u);
            le_st64(m + 0x0431A7B0u, ring_got_va);
            le_st64(m + ring_got_va, md_ring);
            for (uint32_t cid = 0u; cid < 3u; cid++) {
                uint32_t rb = md_ring + cid * 0x30u;
                le_st64(m + rb + 0x18u, md_base + 0x30000u + cid * 0x1000u);
                le_st64(m + rb + 0x20u, md_base + 0x30000u + cid * 0x1000u);
                le_st32(m + rb + 0x28u, 0x1000u);
            }

            // Vtables: scene/draw cb (returns 0), ModelNw (0x02AE7B10), FieldMap (0x02ADBA50->0x01667700), Non-WL
            le_st64(m + md_cb_vt  + 0x10u, PC_MD_CB_FALSE);
            le_st64(m + md_vt_nw  + 0x68u, 0x02AE7B10ull);
            le_st64(m + md_vt_fm  + 0x68u, 0x02ADBA50ull);
            le_st64(m + md_vt_nwl + 0x68u, PC_MD_NON_WL);
            le_st64(m + md_fm_cb  + 0x08u, md_fm_cvt);
            le_st64(m + md_fm_cvt + 0x00u, 0x01667700ull);

            // Scene setup (views, lazy fog table with 2 dirty slots, alpha=1.0, cb)
            le_st8(m  + md_scene + 0x08u, 0u);
            le_st8(m  + md_scene + 0x09u, 0u);
            le_st8(m  + md_scene + 0x0Au, 0u);
            le_st8(m  + md_scene + 0x0Du, 0xFFu);
            le_st32(m + md_scene + 0x10u, 2u);
            le_st64(m + md_scene + 0x18u, md_views);
            le_st64(m + md_scene + 0x310u, 1ull); // enable fog UBO table check
            le_st32(m + md_scene + 0x350u, 0x3F800000u); // alpha = 1.0f
            le_st64(m + md_scene + 0x360u, md_cb_vt);
            le_st32(m + md_scene + 0x388u, 4u);
            le_st64(m + md_scene + 0x390u, md_fogs);

            // Arg & list setup
            le_st64(m + md_arg + 0x10u, md_list);
            le_st32(m + md_arg + 0x18u, 0x01u);     // w3 mask
            le_st32(m + md_arg + 0x2Cu, 0xFFFFu);   // submesh = no filter
            le_st64(m + md_arg + 0x48u, md_cb_vt);
            le_st32(m + md_list + 0x1Cu, 0x01u);
            le_st64(m + md_list + 0x28u, md_items);

            // Single-step stateful Layer3D hosting PC_MD_PASS_DM (n_cands == 0 -> active_coarse live!)
            uint32_t layer   = SIM_LAYERS_VA + 2u * 0x400u;
            uint32_t lvtbl   = 0x041C39D0u;
            uint32_t stepbuf = SIM_STEPBUFS_VA + 2u * (24u * 0x820u);
            uint32_t dm_base = SIM_DMS_VA + 2u * 0x40000u;
            memset(m + layer, 0, 0x400u);
            memset(m + stepbuf, 0, 0x820u);
            memset(m + dm_base, 0, 0x4000u);
            le_st64(m + layer + 0x00u, lvtbl);
            le_st32(m + layer + 0x08u, 2u);
            le_st8(m  + layer + 0x89u, 0x04u);
            le_st32(m + layer + 0xB0u, 1u);
            le_st64(m + layer + 0xB8u, stepbuf);
            uint32_t dlg_vtbl = dm_base + 0x2000u;
            le_st64(m + dlg_vtbl, PC_DELEGATE_INV);
            le_st8(m  + stepbuf + 0x818u, 1u);
            le_st32(m + stepbuf + 0x08u, 1u);
            le_st64(m + stepbuf + 0x10u, dm_base + 0x1000u);
            uint32_t dm0 = dm_base + 0x0000u;
            le_st64(m + dm_base + 0x1000u, dm0);
            le_st8(m  + dm0 + 0x38u, 1u);
            le_st64(m + dm0 + 0x3Cu, dlg_vtbl);
            le_st64(m + dm0 + 0x44u, dm0);
            le_st64(m + dm0 + 0x4Cu, PC_MD_PASS_DM);

            // 15C-1: 88 items = [2 non-WL] + [48 WL Run 0] + [3 gap incl. FieldMap 0x01667700] + [32 WL Run 1] + [3 non-WL]
            // Wave N: FieldMap (0x02ADBA50->0x01667700) is excluded from unweighted MD runs so it stays on
            // caller core (preserving ac->owner_cpu for t22_try_active_list_smp), and 3-way threshold is 32!
            const uint32_t total_items = 88u;
            le_st32(m + md_list + 0x3Cu, total_items);
            for (uint32_t i = 0u; i < total_items; i++) {
                uint32_t item  = md_objs + i * 0x40u;
                uint32_t model = md_models + i * 0x300u;
                le_st64(m + md_items + i * 8u, item);
                le_st64(m + item + 0x00u, model);
                le_st32(m + item + 0x08u, 0x01u);
                le_st8(m  + item + 0x14u, (uint8_t)(i & 3u));
                le_st8(m  + item + 0x15u, (uint8_t)(((i & 7u) << 4) | ((i & 3u) << 2)));
                bool in_r0 = (i >= 2u  && i < 50u); // 48 whitelisted ModelNw shapes (>= 32 -> 3-way!)
                bool in_r1 = (i >= 53u && i < 85u); // 32 whitelisted ModelNw shapes (>= 32 -> 3-way!)
                if (in_r0 || in_r1) {
                    le_st64(m + model + 0x00u, md_vt_nw);
                } else if (i == 51u) {
                    le_st64(m + model + 0x00u, md_vt_fm);
                    le_st64(m + model + 0x278u, md_fm_cb);
                } else {
                    le_st64(m + model + 0x00u, md_vt_nwl);
                }
                le_st32(m + model + 0x40u, 100u + i);
                int8_t fidx = (i == 40u) ? 1 : ((i == 70u) ? 2 : -1);
                le_st8(m + model + 0x259u, (uint8_t)fidx);
            }

            s_md_test_scene_va  = md_scene;
            s_md_test_arg_va    = md_arg;
            s_md_expected_rb_f8 = 0x0000000012345678ull;

            // Serial reference
            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            g_t22_render_smp_enable = 0u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer; main_cpu.x[2] = 0x15600ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            uint64_t ser_dt = s_last_post_draw_dirty_tex;
            FrameSnap ser15c;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ser15c, true);

            // Parallel SMP run (draws=500 >= 400 default, GX2 idle)
            le_st8(m + md_fogs + 1u * 0xB8u + 0xB0u, 1u); // dirty fog slot 1 (in Run 0)
            le_st8(m + md_fogs + 2u * 0xB8u + 0xB0u, 1u); // dirty fog slot 2 (in Run 1)
            s_md_fog_prewarms   = 0u;
            s_md_fog_offcore    = 0u;
            s_md_non_wl_offcore = 0u;
            s_md_bad_rb_f8      = 0u;
            uint32_t mds0 = 0, md3_0 = 0, mdlj0 = 0, mdhi0 = 0;
            game_hot_hle_t22_render_smp_get_md_stats(&mds0, &md3_0, &mdlj0, &mdhi0);

            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            g_nvn_last_frame_draws = 500u;
            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            le_st32(m + layer + 0xC0u, 0u);
            g_t22_render_smp_enable = 1u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer; main_cpu.x[2] = 0x15600ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);

            uint32_t mds1 = 0, md3_1 = 0, mdlj1 = 0, mdhi1 = 0;
            game_hot_hle_t22_render_smp_get_md_stats(&mds1, &md3_1, &mdlj1, &mdhi1);
            FrameSnap smp15c;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp15c, true);
            if ((mds1 - mds0) != 2u || (md3_1 - md3_0) != 2u || (mdhi1 - mdhi0) < 48u ||
                s_md_fog_prewarms != 2u || s_md_fog_offcore != 0u ||
                s_md_non_wl_offcore != 0u || s_md_bad_rb_f8 != 0u ||
                s_last_post_draw_dirty_tex != ser_dt ||
                compare_gpu_streams(&ser15c, &smp15c, true, 0x15600u, 0x15701u,
                                    "SMP Test 15C (2 Disjoint MD Runs + 24/48-Shape 3-Way)", 0u) != 0) {
                fprintf(stderr, "SMP Test 15C-1 FAILED: mds=%u md3=%u items=%u fog=%u/%u nwl=%u rb=%u dt=0x%llx/0x%llx\n",
                        mds1 - mds0, md3_1 - md3_0, mdhi1 - mdhi0,
                        s_md_fog_prewarms, s_md_fog_offcore, s_md_non_wl_offcore, s_md_bad_rb_f8,
                        (unsigned long long)s_last_post_draw_dirty_tex, (unsigned long long)ser_dt);
                return 45;
            }

            // 15C-2: Threshold verification (Wave N: 19 serial, 20..31 2-way, >=32 3-way!)
            static const uint32_t k_md_cnts[4] = { 19u, 20u, 31u, 32u };
            for (uint32_t ti = 0u; ti < 4u; ti++) {
                uint32_t cnt = k_md_cnts[ti];
                le_st32(m + md_list + 0x3Cu, cnt);
                for (uint32_t i = 0u; i < cnt; i++) {
                    uint32_t model = md_models + i * 0x300u;
                    le_st64(m + model + 0x00u, md_vt_nw);
                    le_st8(m  + model + 0x259u, (uint8_t)-1);
                }
                reset_display(m, 0x0048u);
                le_st32(m + layer + 0xC0u, 0u);
                g_t22_render_smp_enable = 0u;
                main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer; main_cpu.x[2] = 0x15800ull + ti * 0x102u;
                main_cpu.pc   = 0x02A282F0ull;
                rt_dispatch(&main_cpu);
                FrameSnap ser_th;
                capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ser_th, true);

                uint32_t ms_a = 0, m3_a = 0, ml_a = 0, mi_a = 0;
                game_hot_hle_t22_render_smp_get_md_stats(&ms_a, &m3_a, &ml_a, &mi_a);
                reset_display(m, 0x0048u);
                le_st32(m + layer + 0xC0u, 0u);
                g_t22_render_smp_enable = 1u;
                main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer; main_cpu.x[2] = 0x15800ull + ti * 0x102u;
                main_cpu.pc   = 0x02A282F0ull;
                rt_dispatch(&main_cpu);
                uint32_t ms_b = 0, m3_b = 0, ml_b = 0, mi_b = 0;
                game_hot_hle_t22_render_smp_get_md_stats(&ms_b, &m3_b, &ml_b, &mi_b);
                FrameSnap smp_th;
                capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp_th, true);
                uint32_t want_delta = (cnt >= 20u) ? 1u : 0u;
                uint32_t want_3way  = (cnt >= 32u) ? 1u : 0u;
                if ((ms_b - ms_a) != want_delta || (m3_b - m3_a) != want_3way ||
                    compare_gpu_streams(&ser_th, &smp_th, true, 0x15800u + ti * 0x102u,
                                        0x15901u + ti * 0x102u, "SMP Test 15C-2 (MD Min=20 / 3Way=32)", cnt) != 0) {
                    fprintf(stderr, "SMP Test 15C-2 (cnt=%u) FAILED: md_splits=%u(want %u) md3=%u(want %u)\n",
                            cnt, ms_b - ms_a, want_delta, m3_b - m3_a, want_3way);
                    return 46;
                }
            }

            s_md_test_scene_va  = 0u;
            s_md_test_arg_va    = 0u;
            s_md_expected_rb_f8 = 0ull;
            le_st64(m + 0x0431A7B0u, saved_ring_got);
        }

        // --- 15D: C5 Empty ModelScene Stage Sync Skip exact state parity + negative checks ---
        {
            uint32_t wmgr     = SIM_SCENE_VA + 0x600u;
            uint32_t warr     = SIM_SCENE_VA + 0xF80u;
            uint32_t w0_vt    = SIM_SCENE_VA + 0x1800u;
            uint32_t renderer = SIM_SCENE_VA + 0x800u;
            uint32_t jq_vt    = SIM_SCENE_VA + 0xF00u;
            le_st64(m + renderer + 0x400u, jq_vt);
            memset(m + w0_vt, 0, 0x100u);
            le_st64(m + w0_vt + 0x98u, 0x029B7460ull); // exact sead::Worker::proc_

            // Point warr[0..2] -> wrk0..wrk2 with all 3 dormant & signaled (manual-clear)
            le_st64(m + warr + 0x00u, wrk0);
            le_st64(m + warr + 0x08u, wrk1);
            le_st64(m + warr + 0x10u, wrk2);
            uint32_t wrks[3] = { wrk0, wrk1, wrk2 };
            for (uint32_t k = 0u; k < 3u; k++) {
                memset(m + wrks[k], 0, 0x1A0u);
                le_st64(m + wrks[k] + 0x00u, w0_vt);
                le_st32(m + wrks[k] + 0x104u, k);
                le_st32(m + wrks[k] + 0x108u, 0u);
                le_st32(m + wrks[k] + 0x128u, 0u);
                le_st32(m + wrks[k] + 0x130u, 0u);
                le_st64(m + wrks[k] + 0x138u, 0ull);
                le_st64(m + wrks[k] + 0x140u, 0x0000CAFE00001234ull);
                le_st32(m + wrks[k] + 0x148u, 50u);
                le_st64(m + wrks[k] + 0x150u, 0x2222ull);
                le_st32(m + wrks[k] + 0x158u + 0x20u, 2u); // signaled
                le_st8(m  + wrks[k] + 0x158u + 0x24u, 0u); // manual-clear
            }
            le_st32(m + wmgr + 0x68u, 3u);
            le_st64(m + wmgr + 0x70u, warr);
            le_st32(m + wmgr + 0x88u, 0u);
            le_st8(m  + wmgr + 0x8Cu, 0u);
            le_st8(m  + wmgr + 0x8Du, 0u);
            le_st32(m + wmgr + 0x90u, 100u);
            le_st64(m + wmgr + 0x98u, 0x1111ull);

            uint32_t saved_f468 = le_ld32(m + self + 0x468u);
            uint32_t saved_jqn  = s_jq_num_jobs;
            // Keep wmgr active (bit 2 + 0x80004 for drawPrep) while pushing 0 jobs in Stages 0..10
            le_st32(m + self + 0x468u, 0x00080004u);
            s_jq_num_jobs   = 0u;
            s_sim_real_wmgr = 1u;

            // 1) Stock reference (g_t22_render_smp_enable == 0 -> all 7 stages call real run+sync)
            s_wmgr_run_calls = 0u; s_wmgr_sync_calls = 0u;
            uint32_t sk0 = 0u, sk1 = 0u;
            game_hot_hle_t22_render_smp_get_empty_stage_skips(&sk0);
            g_t22_render_smp_enable = 0u;
            main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
            game_hot_hle_t22_render_smp_get_empty_stage_skips(&sk1);
            uint32_t ref_run_cnt   = le_ld32(m + wmgr + 0x90u);
            uint32_t ref_w0_cnt    = le_ld32(m + wrk0 + 0x148u);
            uint64_t ref_w0_f140   = le_ld64(m + wrk0 + 0x140u);
            uint32_t ref_wmgr_num  = le_ld32(m + wmgr + 0x88u);
            if (sk1 != sk0 || s_wmgr_run_calls != 7u || s_wmgr_sync_calls != 7u ||
                ref_run_cnt != 107u || ref_w0_cnt != 57u || ref_w0_f140 != 0ull || ref_wmgr_num != 0u) {
                fprintf(stderr, "SMP Test 15D ref FAILED: sk=%u calls=%u/%u wmgr90=%u w0_148=%u\n",
                        sk1 - sk0, s_wmgr_run_calls, s_wmgr_sync_calls, ref_run_cnt, ref_w0_cnt);
                return 47;
            }

            // 2) Fast-skip run (g_t22_render_smp_enable == 1 -> Stages 0,1,2,3,6,7 fast-skip, Stage 11 runs!)
            le_st32(m + wmgr + 0x90u, 100u);
            le_st64(m + wmgr + 0x98u, 0x1111ull);
            le_st32(m + wrk0 + 0x148u, 50u);
            le_st64(m + wrk0 + 0x150u, 0x2222ull);
            le_st64(m + wrk0 + 0x140u, 0x0000CAFE00001234ull);
            s_wmgr_run_calls = 0u; s_wmgr_sync_calls = 0u;
            g_t22_render_smp_enable = 1u;
            main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
            uint32_t sk2 = 0u;
            game_hot_hle_t22_render_smp_get_empty_stage_skips(&sk2);
            if ((sk2 - sk1) != 6u || s_wmgr_run_calls != 1u || s_wmgr_sync_calls != 1u ||
                le_ld32(m + wmgr + 0x90u) != ref_run_cnt ||
                le_ld64(m + wmgr + 0x98u) == 0x1111ull ||
                le_ld32(m + wrk0 + 0x148u) != ref_w0_cnt ||
                le_ld64(m + wrk0 + 0x150u) == 0x2222ull ||
                le_ld64(m + wrk0 + 0x140u) != 0ull ||
                le_ld32(m + wmgr + 0x88u) != 0u) {
                fprintf(stderr, "SMP Test 15D skip FAILED: sk=%u calls=%u/%u wmgr90=%u/%u w0_148=%u/%u\n",
                        sk2 - sk1, s_wmgr_run_calls, s_wmgr_sync_calls,
                        le_ld32(m + wmgr + 0x90u), ref_run_cnt,
                        le_ld32(m + wrk0 + 0x148u), ref_w0_cnt);
                return 48;
            }

            // 3) Negative checks via drawPrep (0x02B4E9A0): NEVER skip if queued job, num_jqs!=0, or unsignaled!
            for (uint32_t neg = 0u; neg < 3u; neg++) {
                le_st32(m + wmgr + 0x88u, (neg == 0u) ? 1u : 0u);
                le_st32(m + wrk2 + 0x128u, (neg == 1u) ? 1u : 0u);
                le_st32(m + wrk1 + 0x158u + 0x20u, (neg == 2u) ? 0u : 2u);
                s_wmgr_run_calls = 0u; s_wmgr_sync_calls = 0u;
                uint32_t ska = 0u, skb = 0u;
                game_hot_hle_t22_render_smp_get_empty_stage_skips(&ska);
                main_cpu.x[0] = self; main_cpu.pc = 0x02B4E9A0ull; rt_dispatch(&main_cpu);
                game_hot_hle_t22_render_smp_get_empty_stage_skips(&skb);
                if (skb != ska || s_wmgr_run_calls != 1u || s_wmgr_sync_calls != 1u) {
                    fprintf(stderr, "SMP Test 15D neg=%u FAILED: sk=%u calls=%u/%u\n",
                            neg, skb - ska, s_wmgr_run_calls, s_wmgr_sync_calls);
                    return 49;
                }
            }
            le_st32(m + wmgr + 0x88u, 0u);
            le_st32(m + wrk2 + 0x128u, 0u);
            le_st32(m + wrk1 + 0x158u + 0x20u, 2u);

            // 4) all_bg == 1 check: skips run+sync, increments wmgr+0x90, does NOT increment wrk0+0x148!
            le_st8(m + wmgr + 0x8Du, 1u);
            uint32_t bg_w90_pre  = le_ld32(m + wmgr + 0x90u);
            uint32_t bg_w0_pre   = le_ld32(m + wrk0 + 0x148u);
            uint32_t ska = 0u, skb = 0u;
            s_wmgr_run_calls = 0u; s_wmgr_sync_calls = 0u;
            game_hot_hle_t22_render_smp_get_empty_stage_skips(&ska);
            main_cpu.x[0] = self; main_cpu.pc = 0x02B4E9A0ull; rt_dispatch(&main_cpu);
            game_hot_hle_t22_render_smp_get_empty_stage_skips(&skb);
            if ((skb - ska) != 1u || s_wmgr_run_calls != 0u || s_wmgr_sync_calls != 0u ||
                le_ld32(m + wmgr + 0x90u) != bg_w90_pre + 1u ||
                le_ld32(m + wrk0 + 0x148u) != bg_w0_pre) {
                fprintf(stderr, "SMP Test 15D all_bg FAILED: sk=%u calls=%u/%u w90=%u/%u w0=%u/%u\n",
                        skb - ska, s_wmgr_run_calls, s_wmgr_sync_calls,
                        le_ld32(m + wmgr + 0x90u), bg_w90_pre + 1u,
                        le_ld32(m + wrk0 + 0x148u), bg_w0_pre);
                return 50;
            }
            le_st8(m + wmgr + 0x8Du, 0u);
            (void)renderer;
            s_sim_real_wmgr = 0u;
            s_jq_num_jobs   = saved_jqn;
            le_st32(m + self + 0x468u, saved_f468);
        }

        s_work_iters = saved_work_iters;
        s_check_shader_mode_reset = 0;
        if (s_core_arena_collisions != 0u || s_stateful_races != 0u || s_stale_shader_mode_hits != 0u) {
            fprintf(stderr, "SMP Test 15 safety FAILED: coll=%u races=%u stale=%u\n",
                    s_core_arena_collisions, s_stateful_races, s_stale_shader_mode_hits);
            return 51;
        }
        printf("  [PASS] SMP Test 15 (Wave C1 3-Step bm=3 Flattening + rem_chunks==2 2-Helper Late-Join + 2-Run MD 3-Way>=48/Min>=16 + C5 Empty Stage Skip): "
               "stale=0 collisions=0 races=0 100%% bit-identical\n");
    }

    // ------------------------------------------------------------------------
    // SMP Test 16 (Wave J Fix P1.1 — Stage 8..11 SMP Rebalance & c2_busy -> 0):
    //   16A. t22_scene_cb(8), (9), (10), (11) all observe masked [0x04319908]:
    //        0x3 when !gx2 && nj8>=2 && draws>=400, 0x5 when gx2, 0x7 when nj8==1 && !gx2,
    //        and [0x04319908] is ALWAYS restored to 0x7 afterward!
    //   16B. Lightweight jq8 tail (jarr[1]+0x18 != 0): routes jq8 to 0x3 (C1+C0) when !gx2
    //        keeping Core 2 100% dormant at t=0 (c2_busy -> 0!), while heavy j1 (+0x18 == 0)
    //        or gx2 == 1 stays 0x5 (C1+C2)!
    //   16C. t22_unlock_c2_tail_steal: after pre_job0 finishes, enrolls dormant Core 2 into
    //        unfinished sync_type==0 Middle + Stage 11 JQs (rem_total >= 2), sets bit 2 + +0x6c,
    //        pushes to w2 ring, clears light event, sets w2+0x108=1, wakes via latch (or MQ
    //        fallback), and skips cleanly when rem_total < 2 or w2 is busy!
    // ------------------------------------------------------------------------
    {
        uint32_t self     = SIM_SCENE_VA;
        uint32_t wmgr     = SIM_SCENE_VA + 0x600u;
        uint32_t renderer = SIM_SCENE_VA + 0x800u;
        uint32_t gots     = SIM_SCENE_VA + 0xE00u;
        uint32_t jq_vt    = SIM_SCENE_VA + 0xF00u;
        uint32_t warr     = SIM_SCENE_VA + 0xF80u;
        uint32_t wrk0     = SIM_SCENE_VA + 0x1200u;
        uint32_t wrk1     = SIM_SCENE_VA + 0x1400u;
        uint32_t wrk2     = SIM_SCENE_VA + 0x1600u;
        uint32_t jq8_va   = renderer + 0x1A8u;
        uint32_t jq9_va   = renderer + 0x270u;
        uint32_t jq11_va  = SIM_SCENE_VA + 0x2400u;
        uint32_t j0_va    = SIM_SCENE_VA + 0x1A00u;
        uint32_t j1_va    = SIM_SCENE_VA + 0x1B00u;
        uint32_t j_vt     = SIM_SCENE_VA + 0x1A40u;
        uint32_t ja8_va   = SIM_SCENE_VA + 0x1A80u;
        uint32_t cb_obj   = SIM_SCENE_VA + 0x1C00u;
        uint32_t cb_vt    = SIM_SCENE_VA + 0x1C40u;
        uint32_t w2_vt    = SIM_SCENE_VA + 0x1D00u;
        uint32_t w2_ring  = SIM_SCENE_VA + 0x1E00u;
        uint32_t wm_jqs   = SIM_SCENE_VA + 0x1F00u;

        // Save fields we touch
        uint32_t saved_f468 = le_ld32(m + self + 0x468u);
        uint8_t  saved_f469 = le_ld8(m + self + 0x469u);
        uint64_t saved_cb   = le_ld64(m + self + 0x4A8u);
        uint64_t saved_mdl  = le_ld64(m + gots + 0x20u);

        // Configure scene_cb -> PC_SCENE_CB
        le_st64(m + cb_vt, PC_SCENE_CB);
        le_st64(m + cb_obj, cb_vt);
        le_st64(m + self + 0x4A8u, cb_obj);
        le_st8(m + self + 0x469u, 1u);
        le_st8(m + self + 0x472u, 0u);
        le_st32(m + self + 0x468u, 0x00418104u); // bit2(wmgr) | bit8(scene_cb!) | bit15(w8) | bit16(w11) | bit22(push 8/9/10)
        le_st8(m + self + 0x46Cu, 4u);
        le_st64(m + gots + 0x20u, SIM_SCENE_VA + 0x1800u); // non-null mdl
        le_st32(m + gots + 0x38u, 7u); // [0x04319908] = 0x7

        // Configure jq8 with 2 jobs (j0 = heavy, j1 = light +0x18 == 3)
        le_st64(m + jq_vt + 0x08u, 0x029B6550ull);
        le_st64(m + jq_vt + 0x10u, PC_JQ_NUM_JOBS);
        le_st64(m + jq8_va, jq_vt);
        le_st32(m + jq8_va + 0x18u, 0u);
        le_st32(m + jq8_va + 0x64u, 1u);
        le_st32(m + jq8_va + 0x70u, 0u);
        le_st32(m + jq8_va + 0xB0u, 4u);
        le_st64(m + jq8_va + 0xB8u, ja8_va);
        le_st32(m + jq8_va + 0xC0u, 2u);
        le_st32(m + jq8_va + 0xC4u, 0u);
        le_st64(m + j_vt + 0x10u, PC_PRE_LARGE0);
        le_st64(m + j0_va, j_vt);
        le_st32(m + j0_va + 0x18u, 0u);
        le_st64(m + j1_va, j_vt);
        le_st32(m + j1_va + 0x18u, 3u); // lightweight non-drawLayer!
        le_st64(m + ja8_va + 0x00u, j0_va);
        le_st64(m + ja8_va + 0x08u, j1_va);

        // Configure WorkerMgr + dormant wrk2 + unfinished Middle (jq9) & Stage 11 (jq11) queues
        le_st64(m + w2_vt + 0x18u, 0x029A3A00ull);
        le_st64(m + w2_vt + 0x88u, 0x029B7330ull);
        le_st64(m + w2_vt + 0x98u, 0x029B7460ull);
        memset(m + wrk2, 0, 0x1A0u);
        le_st64(m + wrk2, w2_vt);
        le_st32(m + wrk2 + 0x104u, 2u);
        le_st32(m + wrk2 + 0x108u, 0u); // dormant
        le_st64(m + wrk2 + 0x118u, w2_ring);
        le_st32(m + wrk2 + 0x120u, 8u);
        le_st32(m + wrk2 + 0x124u, 0u);
        le_st32(m + wrk2 + 0x128u, 0u);
        le_st32(m + wrk2 + 0x130u, 0u);
        le_st32(m + wrk2 + 0x158u + 0x20u, 2u); // signaled -> dormant!

        le_st64(m + warr + 0x00u, wrk0);
        le_st64(m + warr + 0x08u, wrk1);
        le_st64(m + warr + 0x10u, wrk2);
        le_st32(m + wmgr + 0x68u, 3u);
        le_st64(m + wmgr + 0x70u, warr);
        le_st32(m + wmgr + 0x78u, 8u);
        le_st64(m + wmgr + 0x80u, wm_jqs);
        le_st32(m + wmgr + 0x88u, 3u);
        le_st8(m + wmgr + 0x8Cu, 0u);
        le_st8(m + wmgr + 0x8Du, 0u);

        // Unfinished Middle (jq9: 3 unclaimed) & Stage 11 (jq11: 4 unclaimed), both bit2 clear
        memset(m + jq9_va, 0, 0xC8u);
        le_st64(m + jq9_va, jq_vt);
        le_st32(m + jq9_va + 0x18u, 0u);
        le_st32(m + jq9_va + 0x20u, 3u);
        le_st32(m + jq9_va + 0x60u, 1u);
        le_st32(m + jq9_va + 0x6Cu, 0u);
        le_st32(m + jq9_va + 0xC0u, 5u);
        le_st32(m + jq9_va + 0xC4u, 2u); // 3 unclaimed
        le_st64(m + renderer + 0x338u, jq_vt);

        memset(m + jq11_va, 0, 0xD0u);
        le_st64(m + jq11_va, jq_vt);
        le_st32(m + jq11_va + 0x18u, 0u);
        le_st32(m + jq11_va + 0x20u, 3u);
        le_st32(m + jq11_va + 0x60u, 1u);
        le_st32(m + jq11_va + 0x6Cu, 0u);
        le_st32(m + jq11_va + 0xC0u, 4u);
        le_st32(m + jq11_va + 0xC4u, 0u); // 4 unclaimed

        le_st64(m + wm_jqs + 0x00u, jq8_va);
        le_st64(m + wm_jqs + 0x08u, jq9_va);
        le_st64(m + wm_jqs + 0x10u, jq11_va);

        // --- 16A + 16B + 16C (Case 1: !gx2, nj8=2, light j1 -> jq8=0x3, cb(8..11)=0x3, tail-steal via latch!) ---
        g_t22_render_smp_enable = 1u;
        g_nvn_last_frame_draws  = 600u;
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        s_jq_num_jobs           = 2u;
        s_num_pushes            = 0u;
        s_pre_large0_runs       = 0u;
        s_c2_ev_clears = s_c2_mq_pushes = s_c2_latch_marks = s_c2_latch_wakes = 0u;
        s_c2_latch_ret = 1u;
        memset((void *)s_scene_cb_seen_mask, 0, sizeof(s_scene_cb_seen_mask));

        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);

        if (s_scene_cb_seen_mask[8] != 3u || s_scene_cb_seen_mask[9] != 3u ||
            s_scene_cb_seen_mask[10] != 3u || s_scene_cb_seen_mask[11] != 3u ||
            le_ld32(m + gots + 0x38u) != 7u) {
            fprintf(stderr, "SMP Test 16A (!gx2 nj8=2) FAILED: cb=(%u,%u,%u,%u) post=%u\n",
                    s_scene_cb_seen_mask[8], s_scene_cb_seen_mask[9],
                    s_scene_cb_seen_mask[10], s_scene_cb_seen_mask[11], le_ld32(m + gots + 0x38u));
            return 52;
        }
        if (s_num_pushes != 3u || s_pushes[0].core_mask != 3u ||
            s_pushes[1].core_mask != 3u || s_pushes[2].core_mask != 3u) {
            fprintf(stderr, "SMP Test 16B (light j1 -> jq8=0x3) FAILED: pushes=%u masks=(%u,%u,%u)\n",
                    s_num_pushes, s_pushes[0].core_mask, s_pushes[1].core_mask, s_pushes[2].core_mask);
            return 53;
        }
        if (s_pre_large0_runs != 1u ||
            le_ld32(m + jq9_va + 0x20u) != 7u || le_ld32(m + jq9_va + 0x6Cu) != 1u ||
            le_ld32(m + jq11_va + 0x20u) != 7u || le_ld32(m + jq11_va + 0x6Cu) != 1u ||
            le_ld32(m + wrk2 + 0x128u) != 2u ||
            le_ld64(m + w2_ring + 0x00u) != (uint64_t)jq9_va ||
            le_ld64(m + w2_ring + 0x08u) != (uint64_t)jq11_va ||
            le_ld32(m + wrk2 + 0x108u) != 1u || le_ld32(m + wrk2 + 0x158u + 0x20u) != 0u ||
            s_c2_ev_clears != 1u || s_c2_latch_marks != 1u || s_c2_latch_wakes != 1u || s_c2_mq_pushes != 0u) {
            fprintf(stderr, "SMP Test 16C (tail-steal latch) FAILED: w2_cnt=%u ev=%u lm=%u lw=%u mq=%u\n",
                    le_ld32(m + wrk2 + 0x128u), s_c2_ev_clears, s_c2_latch_marks, s_c2_latch_wakes, s_c2_mq_pushes);
            return 54;
        }

        // --- 16B + 16C (Case 2: heavy j1 (+0x18 == 0) -> jq8=0x5; latch=0 -> MQ fallback!) ---
        le_st32(m + j1_va + 0x18u, 0u);
        le_st32(m + jq8_va + 0x70u, 0u); le_st32(m + jq8_va + 0xC4u, 0u);
        le_st32(m + jq9_va + 0x20u, 3u); le_st32(m + jq9_va + 0x6Cu, 0u);
        le_st32(m + jq11_va + 0x20u, 3u); le_st32(m + jq11_va + 0x6Cu, 0u);
        le_st32(m + wrk2 + 0x108u, 0u); le_st32(m + wrk2 + 0x128u, 0u); le_st32(m + wrk2 + 0x158u + 0x20u, 2u);
        s_num_pushes = 0u; s_c2_ev_clears = s_c2_mq_pushes = s_c2_latch_marks = s_c2_latch_wakes = 0u;
        s_c2_latch_ret = 0u; // force MQ fallback!
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        if (s_pushes[0].core_mask != 5u || s_c2_mq_pushes != 1u || s_c2_latch_wakes != 0u ||
            le_ld32(m + wrk2 + 0x128u) != 2u) {
            fprintf(stderr, "SMP Test 16 (heavy j1 + MQ fallback) FAILED: m0=%u mq=%u lw=%u cnt=%u\n",
                    s_pushes[0].core_mask, s_c2_mq_pushes, s_c2_latch_wakes, le_ld32(m + wrk2 + 0x128u));
            return 55;
        }

        // --- 16A + 16B (Case 3: gx2=1 with light j1 -> jq8=0x5, cb(8..11)=0x5!) ---
        le_st32(m + j1_va + 0x18u, 3u);
        le_st32(m + jq8_va + 0x70u, 0u); le_st32(m + jq8_va + 0xC4u, 0u);
        le_st32(m + wrk2 + 0x108u, 1u); // busy -> tail-steal MUST skip!
        le_st32(m + wrk2 + 0x128u, 0u);
        le_st32(m + jq9_va + 0x20u, 3u); le_st32(m + jq9_va + 0x6Cu, 0u);
        le_st32(m + jq11_va + 0x20u, 3u); le_st32(m + jq11_va + 0x6Cu, 0u);
        __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
        s_num_pushes = 0u; s_c2_ev_clears = s_c2_mq_pushes = 0u;
        memset((void *)s_scene_cb_seen_mask, 0, sizeof(s_scene_cb_seen_mask));
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        if (s_scene_cb_seen_mask[8] != 5u || s_scene_cb_seen_mask[9] != 5u ||
            s_scene_cb_seen_mask[10] != 5u || s_scene_cb_seen_mask[11] != 5u ||
            s_pushes[0].core_mask != 5u || le_ld32(m + wrk2 + 0x128u) != 0u ||
            le_ld32(m + jq9_va + 0x20u) != 3u || s_c2_ev_clears != 0u) {
            fprintf(stderr, "SMP Test 16 (gx2=1 + busy w2 skip) FAILED\n");
            return 56;
        }

        // --- 16C (Wave K): rem_total == 1 NOW unlocks tail-steal, while rem_total == 0 skips! ---
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
        le_st32(m + jq8_va + 0x70u, 0u); le_st32(m + jq8_va + 0xC4u, 0u);
        le_st32(m + jq9_va + 0x20u, 3u); le_st32(m + jq9_va + 0x6Cu, 0u);
        le_st32(m + jq11_va + 0x20u, 3u); le_st32(m + jq11_va + 0x6Cu, 0u);
        le_st32(m + jq9_va + 0xC0u, 5u); le_st32(m + jq9_va + 0xC4u, 4u); // 1 unclaimed -> MUST unlock!
        le_st32(m + jq11_va + 0xC0u, 4u); le_st32(m + jq11_va + 0xC4u, 4u); // 0 unclaimed -> total = 1!
        le_st32(m + wrk2 + 0x108u, 0u); le_st32(m + wrk2 + 0x128u, 0u); le_st32(m + wrk2 + 0x158u + 0x20u, 2u);
        s_c2_ev_clears = 0u; s_c2_latch_ret = 1u; s_c2_latch_wakes = 0u;
        memset((void *)s_jq_push_override_seen, 0, sizeof(s_jq_push_override_seen));
        s_jq_push_override_cur = 0u;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        if (le_ld32(m + wrk2 + 0x128u) != 1u || le_ld32(m + jq9_va + 0x20u) != 7u ||
            s_c2_ev_clears != 1u || s_c2_latch_wakes != 1u ||
            s_jq_push_override_seen[8] != 3u || s_jq_push_override_seen[9] != 3u ||
            s_jq_push_override_seen[10] != 3u || s_jq_push_override_seen[11] != 3u ||
            s_jq_push_override_cur != 0u) {
            fprintf(stderr, "SMP Test 16C (Wave K rem_total==1 unlock + push_override=3->0) FAILED: cnt=%u ov=(%u,%u,%u,%u) cur=%u\n",
                    le_ld32(m + wrk2 + 0x128u), s_jq_push_override_seen[8], s_jq_push_override_seen[9],
                    s_jq_push_override_seen[10], s_jq_push_override_seen[11], s_jq_push_override_cur);
            return 57;
        }

        // --- 16C negative check: rem_total == 0 MUST skip tail-steal! ---
        le_st32(m + jq8_va + 0x70u, 0u); le_st32(m + jq8_va + 0xC4u, 0u);
        le_st32(m + jq9_va + 0x20u, 3u); le_st32(m + jq9_va + 0x6Cu, 0u);
        le_st32(m + jq9_va + 0xC0u, 5u); le_st32(m + jq9_va + 0xC4u, 5u); // 0 unclaimed
        le_st32(m + jq11_va + 0xC0u, 4u); le_st32(m + jq11_va + 0xC4u, 4u); // 0 unclaimed -> total = 0!
        le_st32(m + wrk2 + 0x108u, 0u); le_st32(m + wrk2 + 0x128u, 0u); le_st32(m + wrk2 + 0x158u + 0x20u, 2u);
        s_c2_ev_clears = 0u;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        if (le_ld32(m + wrk2 + 0x128u) != 0u || le_ld32(m + jq9_va + 0x20u) != 3u || s_c2_ev_clears != 0u) {
            fprintf(stderr, "SMP Test 16C (rem_total==0 skip) FAILED\n");
            return 58;
        }

        // --- 16D (Wave K + Wave Q17): g_gx2_replaying=1 & fifo_pending=0 -> Stage 8..11 masks Core 0
        //     & sets push_override=0x1, while Stage 2 stays UNMASKED (7u) when w0==0 (bit9 clear)! ---
        __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
        le_st32(m + jq8_va + 0x70u, 0u); le_st32(m + jq8_va + 0xC4u, 0u);
        le_st32(m + wrk2 + 0x108u, 1u); le_st32(m + wrk2 + 0x128u, 0u);
        s_num_pushes = 0u;
        memset((void *)s_scene_cb_seen_mask, 0, sizeof(s_scene_cb_seen_mask));
        memset((void *)s_jq_push_override_seen, 0, sizeof(s_jq_push_override_seen));
        s_jq_push_override_cur = 0u;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        if (s_scene_cb_seen_mask[2] != 7u ||
            s_scene_cb_seen_mask[8] != 5u || s_scene_cb_seen_mask[9] != 5u ||
            s_scene_cb_seen_mask[10] != 5u || s_scene_cb_seen_mask[11] != 5u ||
            s_jq_push_override_seen[8] != 1u || s_jq_push_override_seen[9] != 1u ||
            s_jq_push_override_seen[10] != 1u || s_jq_push_override_seen[11] != 1u ||
            s_jq_push_override_cur != 0u ||
            s_pushes[0].core_mask != 5u || s_pushes[1].core_mask != 5u || s_pushes[2].core_mask != 5u) {
            fprintf(stderr, "SMP Test 16D (Wave K/Q17 g_gx2_replaying + fifo=0 Stage2=7 + push_override=1) FAILED: st2=%u cb=(%u,%u,%u,%u) ov=(%u,%u,%u,%u) p=(%u,%u,%u) cur=%u\n",
                    s_scene_cb_seen_mask[2],
                    s_scene_cb_seen_mask[8], s_scene_cb_seen_mask[9], s_scene_cb_seen_mask[10], s_scene_cb_seen_mask[11],
                    s_jq_push_override_seen[8], s_jq_push_override_seen[9], s_jq_push_override_seen[10], s_jq_push_override_seen[11],
                    s_pushes[0].core_mask, s_pushes[1].core_mask, s_pushes[2].core_mask, s_jq_push_override_cur);
            return 59;
        }

        // --- 16E (R6): t22_gx2_replaying_mask_global_begin uses t22_gx2_busy() (replaying | fifo_pending)
        //     so Core 0 is masked (5u) whenever g_gx2_replaying=1 OR g_gx2_fifo_pending=1, and stays
        //     unmasked (7u) when BOTH are 0; AND Clean DepthShadow OFF blocks shd_c2 dispatch! ---
        le_st32(m + self + 0x468u, 0x00418104u | 0x400u); // enable w3=wmgr for Stage 3 mask test
        __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
        memset((void *)s_scene_cb_seen_mask, 0, sizeof(s_scene_cb_seen_mask));
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        uint32_t st3_no_fifo = s_scene_cb_seen_mask[3];

        __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_gx2_fifo_pending, 1u, __ATOMIC_RELEASE);
        memset((void *)s_scene_cb_seen_mask, 0, sizeof(s_scene_cb_seen_mask));
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        uint32_t st3_with_fifo = s_scene_cb_seen_mask[3];

        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_gx2_fifo_pending, 1u, __ATOMIC_RELEASE);
        memset((void *)s_scene_cb_seen_mask, 0, sizeof(s_scene_cb_seen_mask));
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        uint32_t st3_fifo_only = s_scene_cb_seen_mask[3];

        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
        memset((void *)s_scene_cb_seen_mask, 0, sizeof(s_scene_cb_seen_mask));
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        uint32_t st3_idle = s_scene_cb_seen_mask[3];

        le_st32(m + self + 0x468u, 0x00418104u);
        if (st3_no_fifo != 5u || st3_with_fifo != 5u || st3_fifo_only != 5u || st3_idle != 7u ||
            le_ld32(m + gots + 0x38u) != 7u) {
            fprintf(stderr, "SMP Test 16E (R6 t22_gx2_busy mask) FAILED: no_fifo=%u with_fifo=%u fifo_only=%u idle=%u post=%u\n",
                    st3_no_fifo, st3_with_fifo, st3_fifo_only, st3_idle, le_ld32(m + gots + 0x38u));
            return 60;
        }
        {
            uint32_t prev_shd_en = g_t22_depth_shadow_c2_enable;
            g_t22_depth_shadow_c2_enable = 1u;
            __atomic_store_n(&s_mock_q17_shd_clean_off, 1u, __ATOMIC_RELEASE);
            int d_ret = t22_try_dispatch_depth_shadow_c2(&main_cpu, 0x06401000ull, 0x06402000u, 0x06403000u);
            __atomic_store_n(&s_mock_q17_shd_clean_off, 0u, __ATOMIC_RELEASE);
            g_t22_depth_shadow_c2_enable = prev_shd_en;
            if (d_ret != 0) {
                fprintf(stderr, "SMP Test 16E (Wave Q17 Clean DepthShadow OFF shd_c2 gate) FAILED: ret=%d\n", d_ret);
                return 60;
            }
        }

        // Restore saved state
        le_st32(m + self + 0x468u, saved_f468);
        le_st8(m + self + 0x469u, saved_f469);
        le_st64(m + self + 0x4A8u, saved_cb);
        le_st64(m + gots + 0x20u, saved_mdl);
        le_st32(m + wmgr + 0x88u, 0u);
        le_st32(m + jq8_va + 0xC0u, 0u);
        printf("  [PASS] SMP Test 16 (Wave J/K: Stage 8..11 cb mask + push_override 0x3/0x1 + g_gx2_replaying + rem_total>=1 tail-steal): OK\n");
    }

    // ------------------------------------------------------------------------
    // SMP Test 17 (Wave K): g_gx2_replaying masks Core 0 while Core 2 STILL splits
    // work-stealing waves (even when g_audren_active=1 so Core 2 joins immediately
    // after 0.5 ms audio ticks!), AND non-Layer3D drawLayer (!coarse_done, e.g.
    // DepthShadow) arms active_coarse cleanly!
    // ------------------------------------------------------------------------
    {
        uint32_t non_l3d_layer = build_layer(m, 0u, 1u, 111u, false);
        // Real Layer3D vtable (0x041AE918, vtbl+0x50 == 0x02AB4090) so coarse 2-way split is eligible!
        uint32_t c_layer = build_layer3d_wave_pattern(m, 1u, 222u, false, true, false);
        reset_display(m, 0x0008u); // bit12=0 -> retail All-DL coarse path!
        g_t22_render_smp_enable = 1u;
        g_t22_coarse_min_draws = 400u;
        g_nvn_last_frame_draws = 800u;
        __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);    // masks Core 0 ONLY
        __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);    // Core 2 still joins work-stealing immediately after audio yields!
        uint32_t hw0[3] = {0}, cs0 = 0u, hw1[3] = {0}, cs1 = 0u;
        game_hot_hle_t22_render_smp_get_helper_cores(hw0, &cs0);
        for (int rf = 0; rf < 24; rf++) {
            reset_display(m, 0x0008u);
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = c_layer; main_cpu.x[2] = 0x20000ull;
            main_cpu.pc = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
        }
        game_hot_hle_t22_render_smp_get_helper_cores(hw1, &cs1);
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
        if (cs1 <= cs0 || hw1[2] <= hw0[2] || hw1[1] != hw0[1]) {
            fprintf(stderr, "SMP Test 17 (Core 2 splits while Core 0 stays gx2_replaying-masked) FAILED: cs=%u->%u hw0=(%u,%u,%u) hw1=(%u,%u,%u)\n",
                    cs0, cs1, hw0[0], hw0[1], hw0[2], hw1[0], hw1[1], hw1[2]);
            return 61;
        }
        // Exercise non-Layer3D drawLayer (!coarse_done) cleanly with active_coarse armed & disarmed!
        reset_display(m, 0x0008u);
        main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = non_l3d_layer; main_cpu.x[2] = 0x30000ull;
        main_cpu.pc = 0x02A282F0ull;
        rt_dispatch(&main_cpu);
        printf("  [PASS] SMP Test 17 (Wave K: g_gx2_replaying Core-0 guard + Core-2 work-steal + non-Layer3D active_coarse): OK\n");
    }

    // ------------------------------------------------------------------------
    // SMP Test 18 (Wave L Engineer 2):
    //   18A. main_l3d_active strict ownership: while Core 1 runs pre_job0 (Large #0),
    //        Core 0 (cid==1) executing a Layer3D drawLayer produces 0 fanouts and never
    //        contends on fanout_lock or steals Core 2; after pre_job0 exits, main_l3d_active
    //        is strictly 0 so Core 0 CAN split normally!
    //   18B. t22_try_parallel_model_draw 4-run coverage (runs[4]) + 0x02AE3C20 fast-path
    //        (0 rt_dispatch calls to 0x02AE3C20) + direct hle_game_02adf3e0!
    //   18C. t22_unlock_c2_tail_steal heavy-first priority (Large #1 / scene_cb(8) 0x02c6fea0 /
    //        Middle 0x02a29050 placed BEFORE tiny Stage-11 0x02af3540) + Middle jq9 heavy-first
    //        ordering by descending layer+0xc0 DL size!
    //   18D. t22_prof_begin/end no-op skip ([prof+0x94]==0 || [prof+0x90]==0 -> 0 calls;
    //        both non-zero -> called!).
    //   18E. Stage-0 direct execution (w0!=0, scene_cb(0) pushes 0 jobs -> hle_game_02b4e5c0
    //        runs directly with 0 WorkerMgr::run/sync calls; scene_cb(0) pushing a job falls back!).
    //   18F. Stage-2 EffectMgr::calcAsync (0x02b520d0) front-of-ring promotion!
    // ------------------------------------------------------------------------
    {
        uint32_t self     = SIM_SCENE_VA;
        uint32_t wmgr     = SIM_SCENE_VA + 0x600u;
        uint32_t renderer = SIM_SCENE_VA + 0x800u;
        uint32_t gots     = SIM_SCENE_VA + 0xE00u;
        uint32_t jq_vt    = SIM_SCENE_VA + 0xF00u;
        uint32_t prof     = SIM_SCENE_VA + 0xF40u;
        uint32_t warr     = SIM_SCENE_VA + 0xF80u;
        uint32_t wrk0     = SIM_SCENE_VA + 0x1200u;
        uint32_t wrk1     = SIM_SCENE_VA + 0x1400u;
        uint32_t wrk2     = SIM_SCENE_VA + 0x1600u;
        uint32_t jq8_va   = renderer + 0x1A8u;
        uint32_t jq9_va   = renderer + 0x270u;
        uint32_t jq_cb8   = SIM_SCENE_VA + 0x2300u;
        uint32_t jq11_va  = SIM_SCENE_VA + 0x2400u;
        uint32_t wm_jqs   = SIM_SCENE_VA + 0x1F00u;
        uint32_t w2_vt    = SIM_SCENE_VA + 0x1D00u;
        uint32_t w2_ring  = SIM_SCENE_VA + 0x1E00u;
        uint32_t w0_ring  = SIM_SCENE_VA + 0x1E80u;
        uint32_t j_vt_pre = SIM_SCENE_VA + 0x1A40u;
        uint32_t j_vt_r   = SIM_SCENE_VA + 0x2500u;
        uint32_t j_vt_cb8 = SIM_SCENE_VA + 0x2540u;
        uint32_t j_vt_s11 = SIM_SCENE_VA + 0x2580u;
        uint32_t j_vt_s0  = SIM_SCENE_VA + 0x25C0u;
        uint32_t ja8_va   = SIM_SCENE_VA + 0x1A80u;
        uint32_t ja9_va   = SIM_SCENE_VA + 0x2600u;
        uint32_t ja_cb8   = SIM_SCENE_VA + 0x2680u;
        uint32_t ja11_va  = SIM_SCENE_VA + 0x26C0u;
        uint32_t j_objs   = SIM_SCENE_VA + 0x2700u;
        uint32_t lyr_objs = SIM_SCENE_VA + 0x2900u;
        uint32_t cb_obj   = SIM_SCENE_VA + 0x1C00u;
        uint32_t cb_vt    = SIM_SCENE_VA + 0x1C40u;
        uint32_t s0_job   = SIM_SCENE_VA + 0x2B00u;
        uint32_t s0_jarr  = SIM_SCENE_VA + 0x2B40u;
        uint32_t eff_obj  = SIM_SCENE_VA + 0x3000u;
        uint32_t other_jq = SIM_SCENE_VA + 0x3800u;

        // 18A: Core 0 (cid==1) cpu setup
        Cpu c0_cpu;
        memset(&c0_cpu, 0, sizeof(c0_cpu));
        uint32_t c0_tls = (uint32_t)main_cpu.tpidrro + 0x2000u;
        le_st64(m + c0_tls + 0x1F8u, c0_tls + 0x200u);
        le_st64(m + c0_tls + 0x200u + 0x80u + (SIM_TLS_SLOT_IDX << 3), 2ull); // cid = 1 (Core 0!)
        c0_cpu.mem     = m;
        c0_cpu.sp      = main_cpu.sp - 0x20000u;
        c0_cpu.tpidrro = c0_tls;
        uint32_t c0_l3d = build_layer3d_wave_pattern(m, 1u, 333u, false, true, false);
        reset_display(m, 0x0008u);

        // Wire GOTs & prof
        le_st64(m + 0x0431A6E8u, gots + 0x00u); le_st64(m + gots + 0x00u, prof);
        le_st64(m + 0x042E8158u, gots + 0x08u); le_st64(m + gots + 0x08u, renderer);
        le_st64(m + 0x042E8AA0u, gots + 0x20u); le_st64(m + gots + 0x20u, 0ull);
        le_st64(m + 0x042E7DB8u, gots + 0x28u); le_st64(m + gots + 0x28u, 0ull);
        le_st64(m + 0x0431A7B0u, gots + 0x30u); le_st64(m + gots + 0x30u, 0ull);
        le_st64(m + 0x04319908u, gots + 0x38u); le_st32(m + gots + 0x38u, 7u);
        le_st64(m + 0x042E8290u, gots + 0x40u); le_st64(m + gots + 0x40u, (uint64_t)self);

        // Configure jq_vt, worker vtable, workers
        le_st64(m + jq_vt + 0x08u, 0x029B6550ull);
        le_st64(m + jq_vt + 0x10u, PC_JQ_NUM_JOBS);
        le_st64(m + w2_vt + 0x18u, 0x029A3A00ull);
        le_st64(m + w2_vt + 0x88u, 0x029B7330ull);
        le_st64(m + w2_vt + 0x98u, 0x029B7460ull);
        uint32_t wrks3[3] = { wrk0, wrk1, wrk2 };
        for (uint32_t k = 0u; k < 3u; k++) {
            memset(m + wrks3[k], 0, 0x1A0u);
            le_st64(m + wrks3[k], w2_vt);
            le_st32(m + wrks3[k] + 0x104u, k);
            le_st32(m + wrks3[k] + 0x158u + 0x20u, 2u);
            le_st8(m + wrks3[k] + 0x158u + 0x24u, 0u);
            le_st64(m + warr + k * 8u, wrks3[k]);
        }
        le_st64(m + wrk0 + 0x118u, w0_ring); le_st32(m + wrk0 + 0x120u, 8u);
        le_st64(m + wrk2 + 0x118u, w2_ring); le_st32(m + wrk2 + 0x120u, 8u);
        le_st32(m + wmgr + 0x68u, 3u);
        le_st64(m + wmgr + 0x70u, warr);
        le_st32(m + wmgr + 0x78u, 8u);
        le_st64(m + wmgr + 0x80u, wm_jqs);
        le_st8(m + wmgr + 0x8Cu, 0u);
        le_st8(m + wmgr + 0x8Du, 0u);
        le_st64(m + self + 0x498u, wmgr);

        // Setup scene_cb
        le_st64(m + cb_vt, PC_SCENE_CB);
        le_st64(m + cb_obj, cb_vt);
        le_st64(m + self + 0x4A8u, cb_obj);
        le_st8(m + self + 0x469u, 1u);
        le_st8(m + self + 0x472u, 0u);
        le_st8(m + self + 0x46Cu, 4u);

        // Setup 18A + 18C + 18D inside one ced0 call:
        //   - jq8: 2 jobs (j0 = PC_PRE_LARGE0 which invokes Core 0 drawLayer on c0_l3d!, j1 = light +0x18=3)
        //          with jq8+0x20=3, jq8+0x60=1, jq8+0x6c=0 so jq8's unclaimed j1 is ALSO stealable by Core 2!
        //   - jq9: 5 real 0x02A29050 jobs: [light, dl(100), light, dl(9000), dl(2000)] -> ordered [9000, 2000, 100, light, light]!
        //   - wm_jqs order: [jq11 (0x02AF3540, tiny!), jq_cb8 (0x02C6FEA0, heavy!), jq9 (0x02A29050, heavy!), jq8 (Large #1!)]
        //   - Verify w2_ring receives heavy queues (jq_cb8, jq9, jq8) BEFORE tiny jq11 (0x02AF3540)!
        le_st64(m + j_vt_pre + 0x10u, PC_PRE_LARGE0);
        le_st64(m + j_vt_r   + 0x10u, 0x02A29050ull);
        le_st64(m + j_vt_cb8 + 0x10u, 0x02C6FEA0ull);
        le_st64(m + j_vt_s11 + 0x10u, 0x02AF3540ull);

        uint32_t j8_0 = j_objs + 0x00u, j8_1 = j_objs + 0x30u;
        le_st64(m + j8_0, j_vt_pre); le_st32(m + j8_0 + 0x18u, 0u);
        le_st64(m + j8_1, j_vt_r);   le_st32(m + j8_1 + 0x18u, 3u);
        le_st64(m + ja8_va + 0x00u, j8_0);
        le_st64(m + ja8_va + 0x08u, j8_1);
        memset(m + jq8_va, 0, 0xC8u);
        le_st64(m + jq8_va, jq_vt);
        le_st32(m + jq8_va + 0x18u, 0u);
        le_st32(m + jq8_va + 0x20u, 3u);
        le_st32(m + jq8_va + 0x60u, 1u);
        le_st32(m + jq8_va + 0x64u, 1u);
        le_st32(m + jq8_va + 0x6Cu, 0u);
        le_st32(m + jq8_va + 0xB0u, 4u);
        le_st64(m + jq8_va + 0xB8u, ja8_va);
        le_st32(m + jq8_va + 0xC0u, 2u);
        le_st32(m + jq8_va + 0xC4u, 0u);

        // 5 Middle jobs for jq9: [lightA, dl(100), lightB, dl(9000), dl(2000)]
        uint32_t j9[5];
        uint32_t j9_types[5] = { 2u, 0u, 3u, 0u, 0u };
        uint32_t j9_sizes[5] = { 0u, 100u, 0u, 9000u, 2000u };
        for (uint32_t k = 0u; k < 5u; k++) {
            j9[k] = j_objs + 0x60u + k * 0x30u;
            uint32_t lobj = lyr_objs + k * 0x100u;
            le_st32(m + lobj + 0xC0u, j9_sizes[k]);
            le_st64(m + j9[k], j_vt_r);
            le_st32(m + j9[k] + 0x18u, j9_types[k]);
            le_st64(m + j9[k] + 0x20u, lobj);
            le_st64(m + ja9_va + k * 8u, j9[k]);
        }
        memset(m + jq9_va, 0, 0xC8u);
        le_st64(m + jq9_va, jq_vt);
        le_st32(m + jq9_va + 0x18u, 0u);
        le_st32(m + jq9_va + 0x20u, 3u);
        le_st32(m + jq9_va + 0x60u, 1u);
        le_st32(m + jq9_va + 0x6Cu, 0u);
        le_st32(m + jq9_va + 0xB0u, 8u);
        le_st64(m + jq9_va + 0xB8u, ja9_va);
        le_st32(m + jq9_va + 0xC0u, 5u);
        le_st32(m + jq9_va + 0xC4u, 0u);

        // jq_cb8 (0x02C6FEA0, heavy) & jq11 (0x02AF3540, tiny)
        uint32_t j_cb8_0 = j_objs + 0x180u;
        uint32_t j_s11_0 = j_objs + 0x1B0u;
        le_st64(m + j_cb8_0, j_vt_cb8); le_st64(m + ja_cb8, j_cb8_0);
        le_st64(m + j_s11_0, j_vt_s11); le_st64(m + ja11_va, j_s11_0);
        memset(m + jq_cb8, 0, 0xC8u);
        le_st64(m + jq_cb8, jq_vt); le_st32(m + jq_cb8 + 0x20u, 3u); le_st32(m + jq_cb8 + 0x60u, 1u);
        le_st32(m + jq_cb8 + 0xB0u, 4u); le_st64(m + jq_cb8 + 0xB8u, ja_cb8); le_st32(m + jq_cb8 + 0xC0u, 1u);
        memset(m + jq11_va, 0, 0xC8u);
        le_st64(m + jq11_va, jq_vt); le_st32(m + jq11_va + 0x20u, 3u); le_st32(m + jq11_va + 0x60u, 1u);
        le_st32(m + jq11_va + 0xB0u, 4u); le_st64(m + jq11_va + 0xB8u, ja11_va); le_st32(m + jq11_va + 0xC0u, 1u);

        // Deliberately place tiny jq11 FIRST in wm_jqs to prove priority sort puts it LAST!
        le_st64(m + wm_jqs + 0x00u, jq11_va);
        le_st64(m + wm_jqs + 0x08u, jq_cb8);
        le_st64(m + wm_jqs + 0x10u, jq9_va);
        le_st64(m + wm_jqs + 0x18u, jq8_va);
        le_st32(m + wmgr + 0x88u, 4u);

        // Prof disabled ([prof+0x94]=0, [prof+0x90]=0) -> 0 calls to 0x02B44A80/0x02B44B00!
        le_st8(m + prof + 0x94u, 0u);
        le_st32(m + prof + 0x90u, 0u);
        s_prof_begin_calls = 0u; s_prof_end_calls = 0u;

        // Run ced0 with main_l3d_active tested via PC_PRE_LARGE0 -> c0_cpu
        le_st32(m + self + 0x468u, 0x00418104u);
        g_t22_render_smp_enable = 1u;
        g_nvn_last_frame_draws  = 600u;
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        s_jq_num_jobs           = 2u; // Note: jq9 has nj9=5 in jq9+0xc0, but PC_JQ_NUM_JOBS returns s_jq_num_jobs!
        // Override: temporarily let jq9_va have nj9=5 by setting s_jq_num_jobs=5? No: jq8 needs nj8==2 for pre_job0!
        // We test jq9 heavy-first ordering cleanly in sub-test 18C-2 right below!
        s_test18_c0_cpu       = &c0_cpu;
        s_test18_c0_layer     = c0_l3d;
        s_test18_c0_ran       = 0u;
        s_test18_c0_fan_delta = 999u;
        s_c2_latch_ret        = 1u;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        s_test18_c0_layer     = 0u;
        s_test18_c0_cpu       = NULL;

        // Verify 18A: Core 0 ran drawLayer during main_l3d_active with ZERO fanouts!
        if (s_test18_c0_ran != 1u || s_test18_c0_fan_delta != 0u) {
            fprintf(stderr, "SMP Test 18A (main_l3d_active Core 0 block) FAILED: ran=%u fan_delta=%u\n",
                    s_test18_c0_ran, s_test18_c0_fan_delta);
            return 62;
        }
        // Verify 18A post-exit: now main_l3d_active == 0, so Core 0 CAN split normally!
        {
            uint32_t fa0 = 0u, hs0 = 0u, fa1 = 0u, hs1 = 0u;
            reset_display(m, 0x0008u);
            game_hot_hle_t22_render_smp_get_stats(&fa0, &hs0);
            c0_cpu.x[0] = SIM_DISPLAY_VA; c0_cpu.x[1] = c0_l3d; c0_cpu.x[2] = 0x25000ull;
            c0_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&c0_cpu);
            game_hot_hle_t22_render_smp_get_stats(&fa1, &hs1);
            if (fa1 <= fa0) {
                fprintf(stderr, "SMP Test 18A (main_l3d_active cleared on exit) FAILED: fa=%u->%u\n", fa0, fa1);
                return 63;
            }
        }
        // Verify 18C-1: w2_ring received all 4 queues with heavy (jq_cb8, jq9, jq8) BEFORE tiny jq11!
        if (le_ld32(m + wrk2 + 0x128u) != 4u ||
            le_ld64(m + w2_ring + 0x00u) != (uint64_t)jq_cb8 ||
            le_ld64(m + w2_ring + 0x08u) != (uint64_t)jq9_va ||
            le_ld64(m + w2_ring + 0x10u) != (uint64_t)jq8_va ||
            le_ld64(m + w2_ring + 0x18u) != (uint64_t)jq11_va) {
            fprintf(stderr, "SMP Test 18C-1 (tail-steal heavy-first priority) FAILED: cnt=%u ring=(0x%x,0x%x,0x%x,0x%x)\n",
                    le_ld32(m + wrk2 + 0x128u),
                    (uint32_t)le_ld64(m + w2_ring + 0x00u), (uint32_t)le_ld64(m + w2_ring + 0x08u),
                    (uint32_t)le_ld64(m + w2_ring + 0x10u), (uint32_t)le_ld64(m + w2_ring + 0x18u));
            return 64;
        }
        // Verify 18D: prof disabled skipped ALL 0x02B44A80/0x02B44B00 calls!
        if (s_prof_begin_calls != 0u || s_prof_end_calls != 0u) {
            fprintf(stderr, "SMP Test 18D (prof skip when disabled) FAILED: b=%u e=%u\n",
                    s_prof_begin_calls, s_prof_end_calls);
            return 65;
        }
        // Verify 18D positive: prof enabled ([prof+0x94]=1, [prof+0x90]=1) DOES invoke prof begin/end!
        le_st8(m + prof + 0x94u, 1u);
        le_st32(m + prof + 0x90u, 1u);
        le_st32(m + jq8_va + 0xC4u, 0u); le_st32(m + jq8_va + 0x70u, 0u);
        le_st32(m + wrk2 + 0x108u, 1u);
        s_prof_begin_calls = 0u; s_prof_end_calls = 0u;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        le_st8(m + prof + 0x94u, 0u); le_st32(m + prof + 0x90u, 0u);
        if (s_prof_begin_calls < 7u || s_prof_end_calls < 7u) {
            fprintf(stderr, "SMP Test 18D (prof active calls) FAILED: b=%u e=%u\n",
                    s_prof_begin_calls, s_prof_end_calls);
            return 66;
        }

        // Verify 18C-2: Middle jq9 heavy-first sorting (nj9=5 -> [dl(9000), dl(2000), dl(100), lightA, lightB])
        le_st32(m + jq9_va + 0xC0u, 5u); le_st32(m + jq9_va + 0xC4u, 0u);
        le_st32(m + wmgr + 0x88u, 0u);
        s_jq_num_jobs = 5u;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        if (le_ld64(m + ja9_va + 0x00u) != (uint64_t)j9[3] ||
            le_ld64(m + ja9_va + 0x08u) != (uint64_t)j9[4] ||
            le_ld64(m + ja9_va + 0x10u) != (uint64_t)j9[1] ||
            le_ld64(m + ja9_va + 0x18u) != (uint64_t)j9[0] ||
            le_ld64(m + ja9_va + 0x20u) != (uint64_t)j9[2]) {
            fprintf(stderr, "SMP Test 18C-2 (Middle jq9 heavy-first sort) FAILED\n");
            return 67;
        }

        // Verify 18E: Stage-0 direct execution (w0!=0, scene_cb(0) pushes 0 -> direct 0x02B4E5C0, 0 wmgr run/sync!)
        le_st64(m + j_vt_s0 + 0x10u, 0x02B4F1A0ull);
        le_st64(m + s0_job, j_vt_s0);
        le_st32(m + s0_job + 0x18u, 0u);
        le_st64(m + self + 0x5B0u, s0_job);
        memset(m + self + 0x4E0u, 0, 0xC8u);
        le_st64(m + self + 0x4E0u, jq_vt);
        le_st32(m + self + 0x4E0u + 0xB0u, 2u);
        le_st64(m + self + 0x4E0u + 0xB8u, s0_jarr);
        for (uint32_t k = 0u; k < 3u; k++) {
            le_st32(m + wrks3[k] + 0x108u, 0u);
            le_st32(m + wrks3[k] + 0x128u, 0u);
            le_st64(m + wrks3[k] + 0x138u, 0ull);
            le_st32(m + wrks3[k] + 0x158u + 0x20u, 2u);
        }
        le_st32(m + wmgr + 0x88u, 0u);
        le_st8(m + self + 0x46Cu, 0u); // stop after Stage 3 so only Stages 0..3 run!
        le_st32(m + self + 0x468u, 0x00000304u); // bit2(wmgr) | bit8(scene_cb!) | bit9(w0 = wmgr!)
        s_sim_real_wmgr = 1u; s_jq_num_jobs = 1u;
        s_wmgr_run_calls = 0u; s_wmgr_sync_calls = 0u;
        s_stage0_e5c0_calls = 0u; s_stage0_e5c0_arg0 = 0ull;
        s_scene_cb0_push_wmgr = 0u;
        uint32_t sk18_0 = 0u, sk18_1 = 0u;
        game_hot_hle_t22_render_smp_get_empty_stage_skips(&sk18_0);
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        game_hot_hle_t22_render_smp_get_empty_stage_skips(&sk18_1);
        if (s_stage0_e5c0_calls != 1u || s_stage0_e5c0_arg0 != (uint64_t)self ||
            s_wmgr_run_calls != 0u || s_wmgr_sync_calls != 0u || (sk18_1 - sk18_0) != 4u) {
            fprintf(stderr, "SMP Test 18E (Stage-0 direct exec) FAILED: e5c0=%u arg=0x%llx run=%u sync=%u sk=%u\n",
                    s_stage0_e5c0_calls, (unsigned long long)s_stage0_e5c0_arg0,
                    s_wmgr_run_calls, s_wmgr_sync_calls, sk18_1 - sk18_0);
            return 68;
        }
        // Negative 18E: when scene_cb(0) pushes a job (wmgr+0x88 becomes 1), MUST fall back to WorkerMgr!
        s_wmgr_run_calls = 0u; s_wmgr_sync_calls = 0u; s_stage0_e5c0_calls = 0u;
        s_scene_cb0_push_wmgr = wmgr;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        s_scene_cb0_push_wmgr = 0u;
        if (s_stage0_e5c0_calls != 0u || s_wmgr_run_calls < 1u || s_wmgr_sync_calls < 1u) {
            fprintf(stderr, "SMP Test 18E (Stage-0 fallback when scene_cb pushes) FAILED: e5c0=%u run=%u sync=%u\n",
                    s_stage0_e5c0_calls, s_wmgr_run_calls, s_wmgr_sync_calls);
            return 69;
        }

        // Verify 18F: Stage-2 EffectMgr::calcAsync (eff_obj + 0x2a8) promoted to front of wrk0 ring!
        le_st64(m + gots + 0x28u, (uint64_t)eff_obj);
        le_st32(m + wmgr + 0x88u, 0u);
        s_sim_real_wmgr = 0u;
        s_stage2_test_wrk0     = wrk0;
        s_stage2_test_eff_jq   = eff_obj + 0x2A8u;
        s_stage2_test_other_jq = other_jq;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        s_stage2_test_wrk0 = 0u;
        le_st64(m + gots + 0x28u, 0ull);
        if (le_ld64(m + w0_ring + 0x00u) != (uint64_t)(eff_obj + 0x2A8u) ||
            le_ld64(m + w0_ring + 0x08u) != (uint64_t)other_jq) {
            fprintf(stderr, "SMP Test 18F (Stage-2 0x02B520D0 front promotion) FAILED: ring=(0x%x,0x%x)\n",
                    (uint32_t)le_ld64(m + w0_ring + 0x00u), (uint32_t)le_ld64(m + w0_ring + 0x08u));
            return 70;
        }

        // Verify 18B: t22_try_parallel_model_draw 4-run coverage (runs[4]) + 0x02AE3C20 fast-path!
        {
            uint32_t md_base   = SIM_MD_VA;
            uint32_t md_scene  = md_base + 0x0000u;
            uint32_t md_arg    = md_base + 0x1000u;
            uint32_t md_list   = md_base + 0x1200u;
            uint32_t md_views  = md_base + 0x1400u;
            uint32_t md_fogs   = md_base + 0x2000u;
            uint32_t md_ring   = md_base + 0x3000u;
            uint32_t md_cb_vt  = md_base + 0x3200u;
            uint32_t md_vt_nw  = md_base + 0x3300u;
            uint32_t md_vt_nwl = md_base + 0x3500u;
            uint32_t md_items  = md_base + 0x4000u;
            uint32_t md_objs   = md_base + 0x5000u;
            uint32_t md_models = md_base + 0x8000u;
            memset(m + md_base, 0, 0x40000u);

            uint32_t ring_got_va = md_base + 0x3180u;
            uint64_t saved_ring_got = le_ld64(m + 0x0431A7B0u);
            le_st64(m + 0x0431A7B0u, ring_got_va);
            le_st64(m + ring_got_va, md_ring);
            for (uint32_t cid = 0u; cid < 3u; cid++) {
                uint32_t rb = md_ring + cid * 0x30u;
                le_st64(m + rb + 0x18u, md_base + 0x30000u + cid * 0x1000u);
                le_st64(m + rb + 0x20u, md_base + 0x30000u + cid * 0x1000u);
                le_st32(m + rb + 0x28u, 0x1000u);
            }

            // Use REAL 0x02AE3C20 on sc_cb and 0x02AE3BF0 on draw_cb vtable[+0x10] to prove 0 rt_dispatch hops!
            uint32_t md_cb_vt2 = md_base + 0x3280u;
            le_st64(m + md_cb_vt  + 0x10u, 0x02AE3C20ull);
            le_st64(m + md_cb_vt2 + 0x10u, 0x02AE3BF0ull);
            le_st64(m + md_vt_nw  + 0x68u, 0x02AE7B10ull);
            le_st64(m + md_vt_nwl + 0x68u, PC_MD_NON_WL);

            le_st8(m  + md_scene + 0x0Au, 0u);
            le_st8(m  + md_scene + 0x0Du, 0xFFu);
            le_st32(m + md_scene + 0x10u, 1u);
            le_st64(m + md_scene + 0x18u, md_views);
            le_st64(m + md_scene + 0x310u, 1ull);
            le_st64(m + md_scene + 0x360u, md_cb_vt);
            le_st32(m + md_scene + 0x388u, 4u);
            le_st64(m + md_scene + 0x390u, md_fogs);

            le_st64(m + md_arg + 0x10u, md_list);
            le_st32(m + md_arg + 0x18u, 0x01u);
            le_st32(m + md_arg + 0x2Cu, 0xFFFFu);
            le_st64(m + md_arg + 0x48u, md_cb_vt2);
            le_st32(m + md_list + 0x1Cu, 0x01u);
            le_st64(m + md_list + 0x28u, md_items);

            // 4 disjoint whitelisted runs of 20 items each, separated by 1 non-WL barrier each (83 items total)
            const uint32_t total4 = 83u;
            le_st32(m + md_list + 0x3Cu, total4);
            for (uint32_t i = 0u; i < total4; i++) {
                uint32_t item  = md_objs + i * 0x40u;
                uint32_t model = md_models + i * 0x300u;
                le_st64(m + md_items + i * 8u, item);
                le_st64(m + item + 0x00u, model);
                le_st32(m + item + 0x08u, 0x01u);
                bool is_bar = (i == 20u || i == 41u || i == 62u);
                le_st64(m + model + 0x00u, is_bar ? md_vt_nwl : md_vt_nw);
                le_st32(m + model + 0x40u, 500u + i);
                le_st8(m + model + 0x259u, (uint8_t)((i == 66u) ? 3 : -1));
            }

            uint32_t layer4   = SIM_LAYERS_VA + 2u * 0x400u;
            uint32_t stepbuf4 = SIM_STEPBUFS_VA + 2u * 24u * 0x820u;
            uint32_t dm_base4 = SIM_DMS_VA + 2u * 0x40000u;
            uint32_t dlg_vt4  = dm_base4 + 0x3F000u;
            memset(m + layer4, 0, 0x400u);
            memset(m + stepbuf4, 0, 0x820u);
            le_st64(m + dlg_vt4, PC_DELEGATE_INV);
            le_st64(m + layer4 + 0x00u, 0x041AE918ull);
            le_st8(m  + layer4 + 0x89u, 4u);
            le_st32(m + layer4 + 0xB0u, 1u);
            le_st64(m + layer4 + 0xB8u, stepbuf4);
            le_st8(m  + stepbuf4 + 0x818u, 1u);
            le_st32(m + stepbuf4 + 0x08u, 1u);
            le_st64(m + stepbuf4 + 0x10u, dm_base4 + 0x1000u);
            le_st64(m + dm_base4 + 0x1000u, dm_base4);
            le_st8(m  + dm_base4 + 0x38u, 1u);
            le_st64(m + dm_base4 + 0x3Cu, dlg_vt4);
            le_st64(m + dm_base4 + 0x44u, dm_base4);
            le_st64(m + dm_base4 + 0x4Cu, PC_MD_PASS_DM);

            s_md_test_scene_va  = md_scene;
            s_md_test_arg_va    = md_arg;
            s_md_expected_rb_f8 = 0ull;

            // Serial ref
            reset_display(m, 0x0048u);
            g_t22_render_smp_enable = 0u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer4; main_cpu.x[2] = 0x26000ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            FrameSnap ser18b;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer4, &ser18b, true);

            // Parallel 4-run SMP
            le_st8(m + md_fogs + 3u * 0xB8u + 0xB0u, 1u);
            s_md_fog_prewarms = 0u;
            s_ae3c20_dispatch_calls = 0u;
            uint32_t mds0 = 0, md3_0 = 0, mdlj0 = 0, mdhi0 = 0;
            game_hot_hle_t22_render_smp_get_md_stats(&mds0, &md3_0, &mdlj0, &mdhi0);
            reset_display(m, 0x0048u);
            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE); g_nvn_last_frame_draws = 600u;
            g_t22_render_smp_enable = 1u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer4; main_cpu.x[2] = 0x26000ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            uint32_t mds1 = 0, md3_1 = 0, mdlj1 = 0, mdhi1 = 0;
            game_hot_hle_t22_render_smp_get_md_stats(&mds1, &md3_1, &mdlj1, &mdhi1);
            FrameSnap smp18b;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer4, &smp18b, true);
            s_md_test_scene_va = 0u; s_md_test_arg_va = 0u;
            le_st64(m + 0x0431A7B0u, saved_ring_got);

            if ((mds1 - mds0) != 4u || s_md_fog_prewarms != 1u || s_ae3c20_dispatch_calls != 0u ||
                compare_gpu_streams(&ser18b, &smp18b, true, 0x26000u, 0x26101u,
                                    "SMP Test 18B (4-Run MD Split + 0x02AE3C20 Fast-Path)", 0u) != 0) {
                fprintf(stderr, "SMP Test 18B (4-run MD + 0x02AE3C20) FAILED: mds=%u fog=%u ae3c20=%u\n",
                        mds1 - mds0, s_md_fog_prewarms, s_ae3c20_dispatch_calls);
                return 71;
            }
        }
        printf("  [PASS] SMP Test 18 (Wave L: main_l3d_active + 4-Run MD + 0x02AE3C20 + Heavy-First Tail-Steal/Middle + Prof Skip + Stage-0 Direct + Stage-2 Effect Front): OK\n");
    }

    // ------------------------------------------------------------------------
    // SMP Test 19 (Wave Q5 Engineer 4):
    //   19A. Core 0 (wrk1) unlocked in t22_unlock_c2_tail_steal for Middle (jq9),
    //        cb8 (0x02c6fea0), Small (jq10), Stage 11 (jq11) when !gx2, ordered
    //        Middle -> cb8 -> Small -> Stage 11 (NEVER Large pre_jq8!), and masked
    //        when g_gx2_replaying == 1!
    //   19B. Persistent in_layer_fanout refcount held >= 1 inside Layer3D and cleared
    //        cleanly to 0 on Layer3D exit!
    //   19C. 3-Way Dynamic Chunk Stealing + Persistent Per-Core Worker DLs in
    //        t22_try_active_list_smp (640 tiles > old 512 limit!) -> 100% bit-identical
    //        stream, +0x108 OR-merge, 0 collisions!
    //   19D. hle_game_02b4e9a0 B5 0x02a2b130 inline/fast-skip (0 calls when w_cur!=0;
    //        direct hle_game_02a28b70 calls when w_cur==0 && b539%b53a==0 && b194==1)!
    // ------------------------------------------------------------------------
    {
        // --- 19A: Core 0 Middle + cb8 tail-steal unlock ---
        uint32_t self     = SIM_SCENE_VA + 0x0000u;
        uint32_t wmgr     = SIM_SCENE_VA + 0x0600u;
        uint32_t renderer = SIM_SCENE_VA + 0x0A00u;
        uint32_t gots     = SIM_SCENE_VA + 0x1000u;
        uint32_t jq_vt    = SIM_SCENE_VA + 0x1200u;
        uint32_t warr     = SIM_SCENE_VA + 0x1300u;
        uint32_t wrk0     = SIM_SCENE_VA + 0x1400u;
        uint32_t wrk1     = SIM_SCENE_VA + 0x1600u;
        uint32_t wrk2     = SIM_SCENE_VA + 0x1800u;
        uint32_t w_vt     = SIM_SCENE_VA + 0x1A00u;
        uint32_t w1_ring  = SIM_SCENE_VA + 0x1B00u;
        uint32_t w2_ring  = SIM_SCENE_VA + 0x1B80u;
        uint32_t wm_jqs   = SIM_SCENE_VA + 0x1C00u;
        uint32_t jq8_va   = renderer + 0x1A8u; // Large (pre_jq8)
        uint32_t jq9_va   = renderer + 0x270u; // Middle
        uint32_t jq10_va  = renderer + 0x338u; // Small
        uint32_t jq_cb8   = SIM_SCENE_VA + 0x2000u;
        uint32_t jq11_va  = SIM_SCENE_VA + 0x2100u;
        uint32_t ja8_va   = SIM_SCENE_VA + 0x2200u;
        uint32_t ja_cb8   = SIM_SCENE_VA + 0x2280u;
        uint32_t ja11_va  = SIM_SCENE_VA + 0x2300u;
        uint32_t j_vt_l   = SIM_SCENE_VA + 0x2380u;
        uint32_t j_vt_cb8 = SIM_SCENE_VA + 0x2400u;
        uint32_t j_vt_11  = SIM_SCENE_VA + 0x2480u;
        uint32_t j0_va    = SIM_SCENE_VA + 0x2500u;
        uint32_t j1_va    = SIM_SCENE_VA + 0x2540u;
        uint32_t j_cb8    = SIM_SCENE_VA + 0x2580u;
        uint32_t j_11     = SIM_SCENE_VA + 0x25C0u;
        uint32_t prof     = SIM_SCENE_VA + 0x2600u;

        memset(m + SIM_SCENE_VA, 0, 0x3000u);
        le_st64(m + 0x0431A6E8u, (uint64_t)(gots + 0x00u)); le_st64(m + gots + 0x00u, (uint64_t)prof);
        le_st64(m + 0x042E8158u, (uint64_t)(gots + 0x08u)); le_st64(m + gots + 0x08u, (uint64_t)renderer);
        le_st64(m + 0x042E8AA0u, (uint64_t)(gots + 0x20u)); le_st64(m + gots + 0x20u, 0ull);
        le_st64(m + 0x042E7DB8u, (uint64_t)(gots + 0x28u)); le_st64(m + gots + 0x28u, 0ull);
        le_st64(m + 0x0431A7B0u, (uint64_t)(gots + 0x30u)); le_st64(m + gots + 0x30u, 0ull);
        le_st64(m + 0x04319908u, (uint64_t)(gots + 0x38u)); le_st32(m + gots + 0x38u, 7u);
        le_st64(m + 0x042E8290u, (uint64_t)(gots + 0x40u)); le_st64(m + gots + 0x40u, (uint64_t)self);

        le_st8(m  + self + 0x46Cu, 4u);
        le_st32(m + self + 0x468u, 0x00418104u);
        le_st64(m + self + 0x498u, (uint64_t)wmgr);

        le_st64(m + jq_vt + 0x08u, 0x029B6550ull);
        le_st64(m + jq_vt + 0x10u, PC_JQ_NUM_JOBS);
        le_st64(m + j_vt_l + 0x10u, PC_PRE_LARGE0);
        le_st64(m + j_vt_cb8 + 0x10u, 0x02C6FEA0ull);
        le_st64(m + j_vt_11 + 0x10u, 0x02AF3540ull);

        le_st64(m + j0_va, j_vt_l); le_st32(m + j0_va + 0x18u, 0u);
        le_st64(m + j1_va, j_vt_l); le_st32(m + j1_va + 0x18u, 3u);
        le_st64(m + j_cb8, j_vt_cb8);
        le_st64(m + j_11,  j_vt_11);
        le_st64(m + ja8_va + 0x00u, j0_va); le_st64(m + ja8_va + 0x08u, j1_va);
        le_st64(m + ja_cb8 + 0x00u, j_cb8);
        le_st64(m + ja11_va + 0x00u, j_11);

        // Setup jq8 (Large), jq9 (Middle), jq_cb8 (0x02c6fea0), jq10 (Small), jq11 (0x02af3540)
        // All with bit 1 (0x2) and bit 2 (0x4) clear -> simulating Wave Q5 Stage-8 0x1 isolation!
        uint32_t q_list[5] = { jq11_va, jq10_va, jq_cb8, jq9_va, jq8_va };
        for (uint32_t qi = 0u; qi < 5u; qi++) {
            uint32_t q = q_list[qi];
            le_st64(m + q, jq_vt);
            le_st32(m + q + 0x18u, 0u);
            le_st32(m + q + 0x20u, 1u);
            le_st32(m + q + 0x60u, 1u);
            le_st32(m + q + 0x68u, 0u);
            le_st32(m + q + 0x6Cu, 0u);
            le_st32(m + q + 0xC0u, 2u);
            le_st32(m + q + 0xC4u, 0u);
            le_st64(m + wm_jqs + (qi << 3), (uint64_t)q);
        }
        le_st32(m + jq8_va + 0x64u, 1u); // Core 1 (sw_core 0) enrolled on Large jq8 so pre_job0 activates!
        le_st32(m + jq8_va + 0xB0u, 2u); le_st64(m + jq8_va + 0xB8u, ja8_va);
        le_st32(m + jq_cb8 + 0xB0u, 2u); le_st64(m + jq_cb8 + 0xB8u, ja_cb8);
        le_st32(m + jq11_va + 0xB0u, 2u); le_st64(m + jq11_va + 0xB8u, ja11_va);

        // Setup dormant wrk1 (Core 0) and dormant wrk2 (Core 2)
        le_st64(m + w_vt + 0x18u, 0x029A3A00ull);
        le_st64(m + w_vt + 0x88u, 0x029B7330ull);
        le_st64(m + w_vt + 0x98u, 0x029B7460ull);
        le_st64(m + wrk1, w_vt); le_st32(m + wrk1 + 0x104u, 1u); le_st32(m + wrk1 + 0x108u, 0u);
        le_st64(m + wrk1 + 0x118u, w1_ring); le_st32(m + wrk1 + 0x120u, 8u);
        le_st32(m + wrk1 + 0x158u + 0x20u, 2u);
        le_st64(m + wrk2, w_vt); le_st32(m + wrk2 + 0x104u, 2u); le_st32(m + wrk2 + 0x108u, 0u);
        le_st64(m + wrk2 + 0x118u, w2_ring); le_st32(m + wrk2 + 0x120u, 8u);
        le_st32(m + wrk2 + 0x158u + 0x20u, 2u);

        le_st64(m + warr + 0x00u, wrk0); le_st64(m + warr + 0x08u, wrk1); le_st64(m + warr + 0x10u, wrk2);
        le_st32(m + wmgr + 0x68u, 3u); le_st64(m + wmgr + 0x70u, warr);
        le_st32(m + wmgr + 0x78u, 8u); le_st64(m + wmgr + 0x80u, wm_jqs);
        le_st32(m + wmgr + 0x88u, 5u);

        g_t22_render_smp_enable = 1u;
        g_nvn_last_frame_draws  = 600u;
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        s_jq_num_jobs           = 2u;
        s_c2_latch_ret          = 1u;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);

        // Wave Q6: Core 0 (wrk1) now ALSO unlocks jq8 (Large #1) alongside jq9, cb8, jq10, jq11!
        if (le_ld32(m + wrk1 + 0x128u) != 5u ||
            le_ld64(m + w1_ring + 0x00u) != (uint64_t)jq9_va ||
            le_ld64(m + w1_ring + 0x08u) != (uint64_t)jq_cb8 ||
            le_ld64(m + w1_ring + 0x10u) != (uint64_t)jq8_va ||
            le_ld64(m + w1_ring + 0x18u) != (uint64_t)jq10_va ||
            le_ld64(m + w1_ring + 0x20u) != (uint64_t)jq11_va ||
            (le_ld32(m + jq9_va + 0x20u) & 2u) == 0u || le_ld32(m + jq9_va + 0x68u) != 1u ||
            (le_ld32(m + jq_cb8 + 0x20u) & 2u) == 0u || le_ld32(m + jq_cb8 + 0x68u) != 1u ||
            (le_ld32(m + jq8_va + 0x20u) & 2u) == 0u || le_ld32(m + jq8_va + 0x68u) != 1u) {
            fprintf(stderr, "SMP Test 19A (Core 0 Large#1+Middle+cb8 unlock) FAILED: w1_cnt=%u ring=(0x%x,0x%x,0x%x,0x%x,0x%x)\n",
                    le_ld32(m + wrk1 + 0x128u),
                    (uint32_t)le_ld64(m + w1_ring + 0x00u), (uint32_t)le_ld64(m + w1_ring + 0x08u),
                    (uint32_t)le_ld64(m + w1_ring + 0x10u), (uint32_t)le_ld64(m + w1_ring + 0x18u),
                    (uint32_t)le_ld64(m + w1_ring + 0x20u));
            return 72;
        }
        // Negative check: when g_gx2_replaying == 1, wrk1 MUST NOT be enrolled!
        for (uint32_t qi = 0u; qi < 5u; qi++) {
            uint32_t q = q_list[qi];
            le_st32(m + q + 0x20u, 1u); le_st32(m + q + 0x68u, 0u); le_st32(m + q + 0x6Cu, 0u);
            le_st32(m + q + 0xC4u, 0u); le_st32(m + q + 0x70u, 0u);
        }
        le_st32(m + wrk1 + 0x108u, 0u); le_st32(m + wrk1 + 0x128u, 0u); le_st32(m + wrk1 + 0x158u + 0x20u, 2u);
        le_st32(m + wrk2 + 0x108u, 0u); le_st32(m + wrk2 + 0x128u, 0u); le_st32(m + wrk2 + 0x158u + 0x20u, 2u);
        __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        if (le_ld32(m + wrk1 + 0x128u) != 0u || le_ld32(m + wrk2 + 0x128u) == 0u) {
            fprintf(stderr, "SMP Test 19A (gx2=1 Core 0 guard) FAILED: w1=%u w2=%u\n",
                    le_ld32(m + wrk1 + 0x128u), le_ld32(m + wrk2 + 0x128u));
            return 73;
        }

        // --- 19B + 19C: Persistent in_layer_fanout + 3-Way Persistent-DL ActiveList SMP (240 tiles, 6 chunks) ---
        for (uint32_t i = 0u; i < 240u; i++) s_q5_al_nodes[i] = i;
        uint32_t l_al = build_layer3d_wave_pattern(m, 3u, 900u, false, true, false);
        {
            uint32_t sb = le_ld32(m + l_al + 0xB8u);
            uint32_t dm_arr = le_ld32(m + sb + 0x10u);
            uint32_t dm = le_ld32(m + dm_arr);
            le_st64(m + dm + 0x3Cu + 0x10u, PC_MD_PASS_DM);
        }
        g_nvn_last_frame_draws = 900u;
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        s_q5_al_active = 1u;

        // Serial reference
        reset_display(m, 0x0048u);
        le_st32(m + l_al + 0xC0u, 0u);
        g_t22_render_smp_enable = 0u;
        main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = l_al; main_cpu.x[2] = 0x27000ull;
        main_cpu.pc   = 0x02A282F0ull;
        rt_dispatch(&main_cpu);
        FrameSnap ser19;
        capture_frame_snap(m, SIM_DISPLAY_VA, l_al, &ser19, true);
        uint64_t ser19_dt = s_last_post_draw_dirty_tex;

        // 3-Way SMP persistent-DL run
        reset_display(m, 0x0048u);
        le_st32(m + l_al + 0xC0u, 0u);
        s_q5_in_lf_seen = 0u;
        s_core_arena_collisions = 0u;
        uint32_t qm19 = 0, cam19 = 0, to19 = 0, cs3_a = 0, cs3_b = 0;
        game_hot_hle_t22_render_smp_get_quarantine_stats(&qm19, &cam19, &to19, &cs3_a);
        g_t22_render_smp_enable = 1u;
        main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = l_al; main_cpu.x[2] = 0x27000ull;
        main_cpu.pc   = 0x02A282F0ull;
        rt_dispatch(&main_cpu);
        game_hot_hle_t22_render_smp_get_quarantine_stats(&qm19, &cam19, &to19, &cs3_b);
        FrameSnap smp19;
        capture_frame_snap(m, SIM_DISPLAY_VA, l_al, &smp19, true);
        s_q5_al_active = 0u;

        if (s_q5_in_lf_seen == 0u || game_hot_hle_t22_in_layer_fanout() != 0u ||
            (cs3_b - cs3_a) < 1u || s_core_arena_collisions != 0u ||
            s_last_post_draw_dirty_tex != ser19_dt ||
            compare_gpu_streams(&ser19, &smp19, true, 0x27000u, 0x27101u,
                                "SMP Test 19C (240-Tile 6-Chunk 3-Way Persistent-DL ActiveList)", 0u) != 0) {
            fprintf(stderr, "SMP Test 19B/C FAILED: lf_in=%u lf_out=%u cs3=%u coll=%u dt=0x%llx/0x%llx dls=%u\n",
                    s_q5_in_lf_seen, game_hot_hle_t22_in_layer_fanout(), cs3_b - cs3_a,
                    s_core_arena_collisions, (unsigned long long)s_last_post_draw_dirty_tex,
                    (unsigned long long)ser19_dt, smp19.count);
            return 74;
        }

        // --- 19D: hle_game_02b4e9a0 B5 0x02a2b130 inline & fast-skip ---
        uint32_t disp_arr = SIM_SCENE_VA + 0x2700u;
        le_st64(m + disp_arr + 0x00u, 0x05601000ull);
        le_st64(m + disp_arr + 0x08u, 0x05602000ull);
        le_st8(m  + renderer + 0x539u, 4u);
        le_st8(m  + renderer + 0x53au, 2u); // 4 % 2 == 0
        le_st8(m  + renderer + 0x194u, 1u);
        le_st32(m + renderer + 0x10u, 2u);
        le_st64(m + renderer + 0x18u, (uint64_t)disp_arr);
        le_st64(m + renderer + 0x400u, jq_vt);
        le_st32(m + renderer + 0x400u + 0xC0u, 0u);
        le_st32(m + wmgr + 0x88u, 0u);
        s_jq_num_jobs = 0u;

        // Case 1: w_cur != 0 -> 0x02a2b130 skipped completely (0 calls to 0x02a28b70!)
        le_st32(m + self + 0x468u, 0x00080004u); // w != 0
        s_q5_28b70_calls = 0u; s_q5_28b70_last_x0 = 0ull;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4E9A0ull; rt_dispatch(&main_cpu);
        if (s_q5_28b70_calls != 0u) {
            fprintf(stderr, "SMP Test 19D (w!=0 skip) FAILED: calls=%u\n", s_q5_28b70_calls);
            return 75;
        }
        // Case 2: w_cur == 0 && b539%b53a==0 && b194==1 -> direct calls hle_game_02a28b70 x2!
        le_st32(m + self + 0x468u, 0u); // w == 0
        s_q5_28b70_calls = 0u; s_q5_28b70_last_x0 = 0ull;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4E9A0ull; rt_dispatch(&main_cpu);
        if (s_q5_28b70_calls != 2u || s_q5_28b70_last_x0 != 0x05602000ull) {
            fprintf(stderr, "SMP Test 19D (w==0 direct 28b70) FAILED: calls=%u last=0x%llx\n",
                    s_q5_28b70_calls, (unsigned long long)s_q5_28b70_last_x0);
            return 76;
        }
        printf("  [PASS] SMP Test 19 (Wave Q5: Core 0 Middle/cb8 Unlock + Persistent in_layer_fanout + 240-Tile 6-Chunk 3-Way Persistent-DL ActiveList [dls=%u] + B5 0x02a2b130 Inline): OK\n",
               smp19.count);
    }

    // ------------------------------------------------------------------------
    // SMP Test 20 (Wave Q6 Engineer 2):
    //   20A. True Stage-8 Core-2 Reservation during pre_job0: heavy Large #1 (+0x18==0),
    //        Middle (jq9), Small (jq10) ALL get 0x1u at t=0 (both !gx2 & gx2==1, draws=64>=48),
    //        keeping Core 2 100% free during pre_job0, then t22_unlock_c2_tail_steal unlocks
    //        jq8 (Large #1) + jq9 + cb8 + jq10 + jq11 for BOTH Core 2 AND GX2-idle Core 0!
    //   20B. 24 cmd-buffer sub-slots (Wii U shift=5 k_num={8..31} non-overlap/headroom math +
    //        14 sequential ActiveList splits inside one Layer3D surpassing old 10-slot cap!).
    //   20C. Inner-SMP DrawMethod PCs (0x02b08cd4, 0x016630a8, 0x016632f4, 0x02b08c70,
    //        0x01662e90) stay on Core 1 + g_t22_max_coarse_cands=6 splits all 6 bundles!
    //   20D. Mixed-vtable t22_try_parallel_model_draw (6 safe sub-runs of 12 items with
    //        g_t22_md_min_shapes=10 separated by isolated non-safe items -> all 6 split!).
    //   20E. ActiveList 12-tile threshold (11 serial / 12 splits) + Lock-Free Late-Join
    //        (n_helpers==0 at t=0) in BOTH t22_try_active_list_smp (96 tiles + 0-join fast exit)
    //        AND t22_try_parallel_model_draw (64 shapes) with t22_notify_gx2_idle()!
    // ------------------------------------------------------------------------
    {
        // --- 20A: True Stage-8 Core-2 Reservation (heavy Large #1 -> 0x1u at t=0 + tail-steal unlock) ---
        uint32_t saved_defer = g_t22_defer_c0_middle;
        uint32_t saved_iso   = g_t22_stage8_isolate_min_draws;
        g_t22_defer_c0_middle          = 1u;
        g_t22_stage8_isolate_min_draws = 48u;

        uint32_t self     = SIM_SCENE_VA + 0x0000u;
        uint32_t wmgr     = SIM_SCENE_VA + 0x0600u;
        uint32_t renderer = SIM_SCENE_VA + 0x0800u; // matches s_pushes offset base!
        uint32_t gots     = SIM_SCENE_VA + 0x1000u;
        uint32_t jq_vt    = SIM_SCENE_VA + 0x1200u;
        uint32_t warr     = SIM_SCENE_VA + 0x1300u;
        uint32_t wrk0     = SIM_SCENE_VA + 0x1400u;
        uint32_t wrk1     = SIM_SCENE_VA + 0x1600u;
        uint32_t wrk2     = SIM_SCENE_VA + 0x1800u;
        uint32_t w_vt     = SIM_SCENE_VA + 0x1A00u;
        uint32_t w1_ring  = SIM_SCENE_VA + 0x1B00u;
        uint32_t w2_ring  = SIM_SCENE_VA + 0x1B80u;
        uint32_t wm_jqs   = SIM_SCENE_VA + 0x1C00u;
        uint32_t jq8_va   = renderer + 0x1A8u;
        uint32_t jq9_va   = renderer + 0x270u;
        uint32_t jq10_va  = renderer + 0x338u;
        uint32_t jq_cb8   = SIM_SCENE_VA + 0x2000u;
        uint32_t jq11_va  = SIM_SCENE_VA + 0x2100u;
        uint32_t ja8_va   = SIM_SCENE_VA + 0x2200u;
        uint32_t ja_cb8   = SIM_SCENE_VA + 0x2280u;
        uint32_t ja11_va  = SIM_SCENE_VA + 0x2300u;
        uint32_t j_vt_l   = SIM_SCENE_VA + 0x2380u;
        uint32_t j_vt_cb8 = SIM_SCENE_VA + 0x2400u;
        uint32_t j_vt_11  = SIM_SCENE_VA + 0x2480u;
        uint32_t j0_va    = SIM_SCENE_VA + 0x2500u;
        uint32_t j1_va    = SIM_SCENE_VA + 0x2540u;
        uint32_t j_cb8    = SIM_SCENE_VA + 0x2580u;
        uint32_t j_11     = SIM_SCENE_VA + 0x25C0u;
        uint32_t prof     = SIM_SCENE_VA + 0x2600u;

        memset(m + SIM_SCENE_VA, 0, 0x3000u);
        le_st64(m + 0x0431A6E8u, (uint64_t)(gots + 0x00u)); le_st64(m + gots + 0x00u, (uint64_t)prof);
        le_st64(m + 0x042E8158u, (uint64_t)(gots + 0x08u)); le_st64(m + gots + 0x08u, (uint64_t)renderer);
        le_st64(m + 0x042E8AA0u, (uint64_t)(gots + 0x20u)); le_st64(m + gots + 0x20u, 0ull);
        le_st64(m + 0x042E7DB8u, (uint64_t)(gots + 0x28u)); le_st64(m + gots + 0x28u, 0ull);
        le_st64(m + 0x0431A7B0u, (uint64_t)(gots + 0x30u)); le_st64(m + gots + 0x30u, 0ull);
        le_st64(m + 0x04319908u, (uint64_t)(gots + 0x38u)); le_st32(m + gots + 0x38u, 7u);
        le_st64(m + 0x042E8290u, (uint64_t)(gots + 0x40u)); le_st64(m + gots + 0x40u, (uint64_t)self);

        le_st8(m  + self + 0x46Cu, 4u);
        le_st32(m + self + 0x468u, 0x00418104u);
        le_st64(m + self + 0x498u, (uint64_t)wmgr);
        le_st64(m + jq_vt + 0x08u, 0x029B6550ull);
        le_st64(m + jq_vt + 0x10u, PC_JQ_NUM_JOBS);
        le_st64(m + j_vt_l + 0x10u, PC_PRE_LARGE0);
        le_st64(m + j_vt_cb8 + 0x10u, 0x02C6FEA0ull);
        le_st64(m + j_vt_11 + 0x10u, 0x02AF3540ull);

        // BOTH j0 AND j1 are REAL heavy drawLayer jobs (+0x18 == 0)!
        le_st64(m + j0_va, j_vt_l); le_st32(m + j0_va + 0x18u, 0u);
        le_st64(m + j1_va, j_vt_l); le_st32(m + j1_va + 0x18u, 0u);
        le_st64(m + j_cb8, j_vt_cb8);
        le_st64(m + j_11,  j_vt_11);
        le_st64(m + ja8_va + 0x00u, j0_va); le_st64(m + ja8_va + 0x08u, j1_va);
        le_st64(m + ja_cb8 + 0x00u, j_cb8);
        le_st64(m + ja11_va + 0x00u, j_11);

        uint32_t q_list[5] = { jq8_va, jq9_va, jq_cb8, jq10_va, jq11_va };
        for (uint32_t qi = 0u; qi < 5u; qi++) {
            uint32_t q = q_list[qi];
            le_st64(m + q, jq_vt);
            le_st32(m + q + 0x18u, 0u);
            le_st32(m + q + 0x20u, 1u);
            le_st32(m + q + 0x60u, 1u);
            le_st32(m + q + 0x68u, 0u);
            le_st32(m + q + 0x6Cu, 0u);
            le_st32(m + q + 0xC0u, 2u);
            le_st32(m + q + 0xC4u, 0u);
            le_st64(m + wm_jqs + (qi << 3), (uint64_t)q);
        }
        le_st32(m + jq8_va + 0x64u, 1u);
        le_st32(m + jq8_va + 0xB0u, 2u); le_st64(m + jq8_va + 0xB8u, ja8_va);
        le_st32(m + jq_cb8 + 0xB0u, 2u); le_st64(m + jq_cb8 + 0xB8u, ja_cb8);
        le_st32(m + jq11_va + 0xB0u, 2u); le_st64(m + jq11_va + 0xB8u, ja11_va);

        le_st64(m + w_vt + 0x18u, 0x029A3A00ull);
        le_st64(m + w_vt + 0x88u, 0x029B7330ull);
        le_st64(m + w_vt + 0x98u, 0x029B7460ull);
        le_st64(m + wrk0, w_vt); le_st32(m + wrk0 + 0x104u, 0u); le_st32(m + wrk0 + 0x158u + 0x20u, 2u);
        le_st64(m + wrk1, w_vt); le_st32(m + wrk1 + 0x104u, 1u); le_st32(m + wrk1 + 0x108u, 0u);
        le_st64(m + wrk1 + 0x118u, w1_ring); le_st32(m + wrk1 + 0x120u, 8u);
        le_st32(m + wrk1 + 0x158u + 0x20u, 2u);
        le_st64(m + wrk2, w_vt); le_st32(m + wrk2 + 0x104u, 2u); le_st32(m + wrk2 + 0x108u, 0u);
        le_st64(m + wrk2 + 0x118u, w2_ring); le_st32(m + wrk2 + 0x120u, 8u);
        le_st32(m + wrk2 + 0x158u + 0x20u, 2u);

        le_st64(m + warr + 0x00u, wrk0); le_st64(m + warr + 0x08u, wrk1); le_st64(m + warr + 0x10u, wrk2);
        le_st32(m + wmgr + 0x68u, 3u); le_st64(m + wmgr + 0x70u, warr);
        le_st32(m + wmgr + 0x78u, 8u); le_st64(m + wmgr + 0x80u, wm_jqs);
        le_st32(m + wmgr + 0x88u, 5u);

        // Case 20A-1: !gx2, draws=64 (>=48), heavy Large #1 -> pushes[0..2] MUST ALL be 0x1u!
        // Tail-steal MUST unlock jq8+jq9+cb8+jq10+jq11 on BOTH wrk2 (0x4) AND wrk1 (0x2)!
        g_t22_render_smp_enable = 1u;
        g_nvn_last_frame_draws  = 64u;
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        s_jq_num_jobs = 2u;
        s_num_pushes  = 0u;
        s_c2_latch_ret = 1u;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        if (s_num_pushes != 3u ||
            s_pushes[0].core_mask != 1u || s_pushes[1].core_mask != 1u || s_pushes[2].core_mask != 1u ||
            le_ld32(m + wrk2 + 0x128u) != 5u || le_ld64(m + w2_ring + 0x00u) != (uint64_t)jq8_va ||
            le_ld32(m + wrk1 + 0x128u) != 5u ||
            le_ld64(m + w1_ring + 0x00u) != (uint64_t)jq9_va ||
            le_ld64(m + w1_ring + 0x10u) != (uint64_t)jq8_va ||
            (le_ld32(m + jq8_va + 0x20u) & 7u) != 7u ||
            le_ld32(m + jq8_va + 0x68u) != 1u || le_ld32(m + jq8_va + 0x6Cu) != 1u) {
            fprintf(stderr, "SMP Test 20A-1 (Stage-8 C2 reservation !gx2) FAILED: pushes=%u(%u,%u,%u) w2=%u w1=%u jq8_m=0x%x\n",
                    s_num_pushes, s_pushes[0].core_mask, s_pushes[1].core_mask, s_pushes[2].core_mask,
                    le_ld32(m + wrk2 + 0x128u), le_ld32(m + wrk1 + 0x128u), le_ld32(m + jq8_va + 0x20u));
            return 77;
        }

        // Case 20A-2: gx2=1, draws=64, heavy Large #1 -> pushes[0..2] STILL 0x1u (Core 2 stays free!),
        // and tail-steal unlocks ONLY wrk2 (w1_cnt == 0)!
        for (uint32_t qi = 0u; qi < 5u; qi++) {
            uint32_t q = q_list[qi];
            le_st32(m + q + 0x20u, 1u); le_st32(m + q + 0x68u, 0u); le_st32(m + q + 0x6Cu, 0u);
            le_st32(m + q + 0xC4u, 0u); le_st32(m + q + 0x70u, 0u);
        }
        le_st32(m + wrk1 + 0x108u, 0u); le_st32(m + wrk1 + 0x128u, 0u); le_st32(m + wrk1 + 0x158u + 0x20u, 2u);
        le_st32(m + wrk2 + 0x108u, 0u); le_st32(m + wrk2 + 0x128u, 0u); le_st32(m + wrk2 + 0x158u + 0x20u, 2u);
        __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
        s_num_pushes = 0u;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        if (s_num_pushes != 3u ||
            s_pushes[0].core_mask != 1u || s_pushes[1].core_mask != 1u || s_pushes[2].core_mask != 1u ||
            le_ld32(m + wrk2 + 0x128u) != 5u || le_ld32(m + wrk1 + 0x128u) != 0u ||
            (le_ld32(m + jq8_va + 0x20u) & 7u) != 5u) {
            fprintf(stderr, "SMP Test 20A-2 (Stage-8 C2 reservation gx2=1) FAILED: pushes=%u(%u,%u,%u) w2=%u w1=%u jq8_m=0x%x\n",
                    s_num_pushes, s_pushes[0].core_mask, s_pushes[1].core_mask, s_pushes[2].core_mask,
                    le_ld32(m + wrk2 + 0x128u), le_ld32(m + wrk1 + 0x128u), le_ld32(m + jq8_va + 0x20u));
            return 78;
        }
        g_t22_defer_c0_middle          = saved_defer;
        g_t22_stage8_isolate_min_draws = saved_iso;

        // --- 20B: 24 Command-Buffer Sub-Slots Non-Overlap + >10 Consecutive Splits ---
        {
            static const uint32_t k_wiiu_caps[5] = { 0x10000u, 0x20000u, 0x80000u, 0x200000u, 0x10000000u };
            for (uint32_t ci = 0u; ci < 5u; ci++) {
                uint32_t cap = k_wiiu_caps[ci];
                uint32_t prev_off = 0u;
                for (uint32_t s = 0u; s < 24u; s++) {
                    uint32_t k = 8u + s;
                    uint32_t off = (uint32_t)(((uint64_t)cap * (uint64_t)k) >> 5) & ~0xFFFu;
                    if (s == 0u && off != (cap >> 2)) {
                        fprintf(stderr, "SMP Test 20B (25%% base reserve) FAILED: cap=0x%x off0=0x%x\n", cap, off);
                        return 79;
                    }
                    if (off >= cap || (cap - off) < (cap >> 5) || (off & 0xFFFu) != 0u) {
                        fprintf(stderr, "SMP Test 20B (slot headroom/align) FAILED: cap=0x%x s=%u off=0x%x\n", cap, s, off);
                        return 79;
                    }
                    if (cap >= 0x20000u && s > 0u && off <= prev_off) {
                        fprintf(stderr, "SMP Test 20B (strict monotonicity) FAILED: cap=0x%x s=%u prev=0x%x off=0x%x\n",
                                cap, s, prev_off, off);
                        return 79;
                    }
                    prev_off = off;
                }
            }
            // Exercise 14 consecutive ActiveList splits inside ONE Layer3D (> old 10-slot cap!)
            for (uint32_t i = 0u; i < 20u; i++) s_q5_al_nodes[i] = i;
            uint32_t l_slots = build_layer3d_wave_pattern(m, 3u, 2001u, false, true, false);
            {
                uint32_t sb = le_ld32(m + l_slots + 0xB8u);
                uint32_t dm_arr = le_ld32(m + sb + 0x10u);
                uint32_t dm = le_ld32(m + dm_arr);
                le_st64(m + dm + 0x3Cu + 0x10u, PC_MD_PASS_DM);
            }
            s_q5_al_active = 1u;
            s_q5_al_count  = 20u;
            s_q6_al_repeat = 14u;
            s_q6_al_work_iters = 50u;
            reset_display(m, 0x0048u);
            g_t22_render_smp_enable = 0u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = l_slots; main_cpu.x[2] = 0x28000ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            FrameSnap ser20b;
            capture_frame_snap(m, SIM_DISPLAY_VA, l_slots, &ser20b, true);

            uint32_t hw0[3] = {0}, cs0 = 0u, hw1[3] = {0}, cs1 = 0u;
            game_hot_hle_t22_render_smp_get_helper_cores(hw0, &cs0);
            reset_display(m, 0x0048u);
            le_st32(m + l_slots + 0xC0u, 0u);
            s_core_arena_collisions = 0u;
            g_nvn_last_frame_draws = 600u;
            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            g_t22_render_smp_enable = 1u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = l_slots; main_cpu.x[2] = 0x28000ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            game_hot_hle_t22_render_smp_get_helper_cores(hw1, &cs1);
            FrameSnap smp20b;
            capture_frame_snap(m, SIM_DISPLAY_VA, l_slots, &smp20b, true);
            s_q5_al_active = 0u; s_q5_al_count = 240u; s_q6_al_repeat = 1u; s_q6_al_work_iters = 200u;

            uint32_t pos0 = le_ld32(m + SIM_DL_POOL_OBJ + 0u * 0x28u + 0x98u);
            uint32_t pos2 = le_ld32(m + SIM_DL_POOL_OBJ + 2u * 0x28u + 0x98u);
            if ((cs1 - cs0) < 14u || s_core_arena_collisions != 0u ||
                pos0 >= SIM_CMD_ARENA_CAP || pos2 >= SIM_CMD_ARENA_CAP ||
                compare_gpu_streams(&ser20b, &smp20b, true, 0x28000u, 0x28101u,
                                    "SMP Test 20B (14 Splits Across 24 CmdBuf Slots)", 0u) != 0) {
                fprintf(stderr, "SMP Test 20B (>10 slot splits) FAILED: cs=%u coll=%u pos=(0x%x,0x%x) cap=0x%x\n",
                        cs1 - cs0, s_core_arena_collisions, pos0, pos2, SIM_CMD_ARENA_CAP);
                return 80;
            }
        }

        // --- 20C: Inner-SMP DrawMethod PCs + g_t22_max_coarse_cands = 6 ---
        {
            static const uint64_t k_inner_pcs[5] = {
                0x02B08CD4ull, 0x016630A8ull, 0x016632F4ull, 0x02B08C70ull, 0x01662E90ull
            };
            uint32_t layer6   = SIM_LAYERS_VA + 0u * 0x400u;
            uint32_t stepbuf6 = SIM_STEPBUFS_VA;
            uint32_t dm_base6 = SIM_DMS_VA;
            uint32_t dlg_vt6  = dm_base6 + 0x3F000u;
            memset(m + layer6, 0, 0x400u);
            memset(m + stepbuf6, 0, 0x820u);
            memset(m + dm_base6, 0, 0x40000u);
            le_st64(m + dlg_vt6, PC_DELEGATE_INV);
            le_st64(m + layer6 + 0x00u, 0x041AE918ull);
            le_st8(m  + layer6 + 0x89u, 0x04u);
            le_st32(m + layer6 + 0xB0u, 1u);
            le_st64(m + layer6 + 0xB8u, stepbuf6);
            // Step 0: 6 stateless bundles of 4 DMs each, separated by the 5 inner-SMP PCs (29 DMs total)!
            const uint32_t total_dms = 29u;
            uint32_t ptr_arr = dm_base6 + 0x20000u;
            le_st8(m  + stepbuf6 + 0x818u, 1u);
            le_st32(m + stepbuf6 + 0x08u, total_dms);
            le_st64(m + stepbuf6 + 0x10u, ptr_arr);
            for (uint32_t k = 0u; k < total_dms; k++) {
                uint32_t dm = dm_base6 + k * 0x80u;
                le_st64(m + ptr_arr + k * 8u, dm);
                le_st8(m  + dm + 0x38u, 1u);
                le_st64(m + dm + 0x3Cu + 0x00u, dlg_vt6);
                uint64_t pc_dm = ((k % 5u) == 4u) ? k_inner_pcs[k / 5u] : PC_DRAW_METHOD;
                le_st64(m + dm + 0x3Cu + 0x10u, pc_dm);
                le_st32(m + dm + 0x20u, 20300u + k * 7u);
                le_st32(m + dm + 0x24u, k);
            }

            reset_display(m, 0x0048u);
            g_t22_render_smp_enable = 0u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer6; main_cpu.x[2] = 0x28500ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            FrameSnap ser20c;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer6, &ser20c, true);

            uint32_t saved_mcands = g_t22_max_coarse_cands;
            g_t22_max_coarse_cands = 6u;
            s_q6_inner_offcore = 0u;
            s_core_arena_collisions = 0u;
            uint32_t hw0[3] = {0}, cs0 = 0u, hw1[3] = {0}, cs1 = 0u;
            game_hot_hle_t22_render_smp_get_helper_cores(hw0, &cs0);
            reset_display(m, 0x0048u);
            le_st32(m + layer6 + 0xC0u, 0u);
            g_nvn_last_frame_draws = 600u;
            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            g_t22_render_smp_enable = 1u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer6; main_cpu.x[2] = 0x28500ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            g_t22_max_coarse_cands = saved_mcands;
            game_hot_hle_t22_render_smp_get_helper_cores(hw1, &cs1);
            FrameSnap smp20c;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer6, &smp20c, true);

            if ((cs1 - cs0) != 6u || s_q6_inner_offcore != 0u || s_core_arena_collisions != 0u ||
                compare_gpu_streams(&ser20c, &smp20c, true, 0x28500u, 0x28601u,
                                    "SMP Test 20C (Inner-SMP PCs + 6 Coarse Bundles)", 0u) != 0) {
                fprintf(stderr, "SMP Test 20C FAILED: cs=%u(want 6) inner_off=%u coll=%u\n",
                        cs1 - cs0, s_q6_inner_offcore, s_core_arena_collisions);
                return 81;
            }
        }

        // --- 20D: Mixed-Vtable ModelDraw 6 Safe Sub-Runs (12 items each, md_min=10) ---
        {
            uint32_t md_base   = SIM_MD_VA;
            uint32_t md_scene  = md_base + 0x0000u;
            uint32_t md_arg    = md_base + 0x1000u;
            uint32_t md_list   = md_base + 0x1200u;
            uint32_t md_views  = md_base + 0x1400u;
            uint32_t md_fogs   = md_base + 0x2000u;
            uint32_t md_ring   = md_base + 0x3000u;
            uint32_t md_cb_vt  = md_base + 0x3200u;
            uint32_t md_vt_nw  = md_base + 0x3300u;
            uint32_t md_vt_nwl = md_base + 0x3500u;
            uint32_t md_items  = md_base + 0x4000u;
            uint32_t md_objs   = md_base + 0x5000u;
            uint32_t md_models = md_base + 0x8000u;
            memset(m + md_base, 0, 0x40000u);

            uint32_t ring_got_va = md_base + 0x3180u;
            uint64_t saved_ring_got = le_ld64(m + 0x0431A7B0u);
            le_st64(m + 0x0431A7B0u, ring_got_va);
            le_st64(m + ring_got_va, md_ring);
            for (uint32_t cid = 0u; cid < 3u; cid++) {
                uint32_t rb = md_ring + cid * 0x30u;
                le_st64(m + rb + 0x18u, md_base + 0x30000u + cid * 0x1000u);
                le_st64(m + rb + 0x20u, md_base + 0x30000u + cid * 0x1000u);
                le_st32(m + rb + 0x28u, 0x1000u);
            }
            le_st64(m + md_cb_vt  + 0x10u, 0x02AE3C20ull);
            le_st64(m + md_vt_nw  + 0x68u, 0x02AE7B10ull);
            le_st64(m + md_vt_nwl + 0x68u, PC_MD_NON_WL);
            le_st8(m  + md_scene + 0x0Du, 0xFFu);
            le_st32(m + md_scene + 0x10u, 1u);
            le_st64(m + md_scene + 0x18u, md_views);
            le_st64(m + md_scene + 0x310u, 1ull);
            le_st64(m + md_scene + 0x360u, md_cb_vt);
            le_st32(m + md_scene + 0x388u, 4u);
            le_st64(m + md_scene + 0x390u, md_fogs);
            le_st64(m + md_arg + 0x10u, md_list);
            le_st32(m + md_arg + 0x18u, 0x01u);
            le_st32(m + md_arg + 0x2Cu, 0xFFFFu);
            le_st64(m + md_arg + 0x48u, md_cb_vt);
            le_st32(m + md_list + 0x1Cu, 0x01u);
            le_st64(m + md_list + 0x28u, md_items);

            // 6 maximal contiguous safe runs of 12 items each, separated by 5 single non-safe items (77 total)
            const uint32_t total6 = 77u;
            le_st32(m + md_list + 0x3Cu, total6);
            for (uint32_t i = 0u; i < total6; i++) {
                uint32_t item  = md_objs + i * 0x40u;
                uint32_t model = md_models + i * 0x300u;
                le_st64(m + md_items + i * 8u, item);
                le_st64(m + item + 0x00u, model);
                le_st32(m + item + 0x08u, 0x01u);
                bool is_bar = ((i % 13u) == 12u);
                le_st64(m + model + 0x00u, is_bar ? md_vt_nwl : md_vt_nw);
                le_st32(m + model + 0x40u, 700u + i);
                le_st8(m + model + 0x259u, (uint8_t)((i == 70u) ? 2 : -1));
            }

            uint32_t layer_m  = SIM_LAYERS_VA + 2u * 0x400u;
            uint32_t stepbufm = SIM_STEPBUFS_VA + 2u * 24u * 0x820u;
            uint32_t dm_basem = SIM_DMS_VA + 2u * 0x40000u;
            uint32_t dlg_vtm  = dm_basem + 0x3F000u;
            memset(m + layer_m, 0, 0x400u);
            memset(m + stepbufm, 0, 0x820u);
            le_st64(m + dlg_vtm, PC_DELEGATE_INV);
            le_st64(m + layer_m + 0x00u, 0x041AE918ull);
            le_st8(m  + layer_m + 0x89u, 4u);
            le_st32(m + layer_m + 0xB0u, 1u);
            le_st64(m + layer_m + 0xB8u, stepbufm);
            le_st8(m  + stepbufm + 0x818u, 1u);
            le_st32(m + stepbufm + 0x08u, 1u);
            le_st64(m + stepbufm + 0x10u, dm_basem + 0x1000u);
            le_st64(m + dm_basem + 0x1000u, dm_basem);
            le_st8(m  + dm_basem + 0x38u, 1u);
            le_st64(m + dm_basem + 0x3Cu, dlg_vtm);
            le_st64(m + dm_basem + 0x44u, dm_basem);
            le_st64(m + dm_basem + 0x4Cu, PC_MD_PASS_DM);

            s_md_test_scene_va  = md_scene;
            s_md_test_arg_va    = md_arg;
            s_md_expected_rb_f8 = 0ull;

            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            g_t22_render_smp_enable = 0u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer_m; main_cpu.x[2] = 0x29000ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            uint64_t ser20d_dt = s_last_post_draw_dirty_tex;
            FrameSnap ser20d;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer_m, &ser20d, true);

            uint32_t saved_md_min = g_t22_md_min_shapes;
            g_t22_md_min_shapes = 10u;
            le_st8(m + md_fogs + 2u * 0xB8u + 0xB0u, 1u);
            s_md_fog_prewarms   = 0u;
            s_md_non_wl_offcore = 0u;
            uint32_t mds0 = 0, md3_0 = 0, mdlj0 = 0, mdhi0 = 0;
            game_hot_hle_t22_render_smp_get_md_stats(&mds0, &md3_0, &mdlj0, &mdhi0);
            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            g_nvn_last_frame_draws = 600u;
            g_t22_render_smp_enable = 1u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = layer_m; main_cpu.x[2] = 0x29000ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            g_t22_md_min_shapes = saved_md_min;
            uint32_t mds1 = 0, md3_1 = 0, mdlj1 = 0, mdhi1 = 0;
            game_hot_hle_t22_render_smp_get_md_stats(&mds1, &md3_1, &mdlj1, &mdhi1);
            FrameSnap smp20d;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer_m, &smp20d, true);
            s_md_test_scene_va = 0u; s_md_test_arg_va = 0u;
            le_st64(m + 0x0431A7B0u, saved_ring_got);

            if ((mds1 - mds0) != 6u || s_md_fog_prewarms != 1u || s_md_non_wl_offcore != 0u ||
                s_last_post_draw_dirty_tex != ser20d_dt ||
                compare_gpu_streams(&ser20d, &smp20d, true, 0x29000u, 0x29101u,
                                    "SMP Test 20D (Mixed-Vtable 6 Safe Runs md_min=10)", 0u) != 0) {
                fprintf(stderr, "SMP Test 20D FAILED: mds=%u(want 6) fog=%u nwl=%u dt=0x%llx/0x%llx\n",
                        mds1 - mds0, s_md_fog_prewarms, s_md_non_wl_offcore,
                        (unsigned long long)s_last_post_draw_dirty_tex, (unsigned long long)ser20d_dt);
                return 82;
            }
        }

        // --- 20E: ActiveList 12-tile threshold + Lock-Free Late-Join (n_helpers==0 at t=0) ---
        {
            for (uint32_t i = 0u; i < 96u; i++) s_q5_al_nodes[i] = i;
            uint32_t l_al = build_layer3d_wave_pattern(m, 3u, 2050u, false, true, false);
            {
                // Isolate step 0 with a single PC_MD_PASS_DM so ActiveList / ModelDraw SMP
                // counts and late-join stats are measured cleanly with zero extraneous coarse splits.
                uint32_t sb = le_ld32(m + l_al + 0xB8u);
                uint32_t dm_arr = le_ld32(m + sb + 0x10u);
                uint32_t dm = le_ld32(m + dm_arr);
                le_st32(m + l_al + 0xB0u, 1u);
                le_st32(m + sb + 0x08u, 1u);
                le_st64(m + dm + 0x3Cu + 0x10u, PC_MD_PASS_DM);
            }

            // 20E-1: 11 tiles stays serial, 12 tiles splits!
            s_q5_al_active = 1u; s_q6_al_repeat = 1u; s_q6_al_work_iters = 50u;
            for (uint32_t ti = 0u; ti < 2u; ti++) {
                uint32_t cnt = (ti == 0u) ? 11u : 12u;
                s_q5_al_count = cnt;
                reset_display(m, 0x0048u);
                le_st32(m + l_al + 0xC0u, 0u);
                g_t22_render_smp_enable = 0u;
                main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = l_al; main_cpu.x[2] = 0x2A000ull + ti * 0x102u;
                main_cpu.pc   = 0x02A282F0ull;
                rt_dispatch(&main_cpu);
                FrameSnap ser_t; capture_frame_snap(m, SIM_DISPLAY_VA, l_al, &ser_t, true);

                uint32_t hw0[3] = {0}, cs0 = 0u, hw1[3] = {0}, cs1 = 0u;
                game_hot_hle_t22_render_smp_get_helper_cores(hw0, &cs0);
                reset_display(m, 0x0048u);
                le_st32(m + l_al + 0xC0u, 0u);
                g_nvn_last_frame_draws = 600u;
                __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
                g_t22_render_smp_enable = 1u;
                main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = l_al; main_cpu.x[2] = 0x2A000ull + ti * 0x102u;
                main_cpu.pc   = 0x02A282F0ull;
                rt_dispatch(&main_cpu);
                game_hot_hle_t22_render_smp_get_helper_cores(hw1, &cs1);
                FrameSnap smp_t; capture_frame_snap(m, SIM_DISPLAY_VA, l_al, &smp_t, true);
                uint32_t want_cs = (cnt >= 12u) ? 1u : 0u;
                if ((cs1 - cs0) != want_cs ||
                    compare_gpu_streams(&ser_t, &smp_t, true, 0x2A000u + ti * 0x102u,
                                        0x2A101u + ti * 0x102u, "SMP Test 20E-1 (ActiveList 11/12 Threshold)", cnt) != 0) {
                    fprintf(stderr, "SMP Test 20E-1 (cnt=%u) FAILED: cs=%u(want %u)\n", cnt, cs1 - cs0, want_cs);
                    return 83;
                }
            }

            // 20E-2: ActiveList lock-free late-join with n_helpers==0 at t=0 (Core 2 busy + Core 0 GX2 busy!)
            // Wire wrk2 into Stage-11 draw wave so in_draw_wave==1, wrk2 starts BUSY, g_gx2_replaying==1,
            // and Chunk 0 frees wrk2 + clears GX2 via t22_notify_gx2_idle()!
            s_q5_al_count = 96u; s_q6_al_work_iters = 4000u;
            reset_display(m, 0x0048u);
            le_st32(m + l_al + 0xC0u, 0u);
            s_last_post_draw_dirty_tex = 0ull;
            g_t22_render_smp_enable = 0u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = l_al; main_cpu.x[2] = 0x2A400ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            uint64_t ser20e_dt = s_last_post_draw_dirty_tex;
            FrameSnap ser20e; capture_frame_snap(m, SIM_DISPLAY_VA, l_al, &ser20e, true);

            le_st32(m + wmgr + 0x88u, 0u);
            le_st32(m + jq8_va + 0xC0u, 0u);
            le_st32(m + self + 0x468u, 0x00018004u); // stage 11 active, no pre_job0
            sim_mark_worker_dormant(m, wrk0);
            sim_mark_worker_dormant(m, wrk1);
            le_st32(m + wrk2 + 0x108u, 1u); le_st32(m + wrk2 + 0x128u, 1u); le_st32(m + wrk2 + 0x158u + 0x20u, 0u);
            s_jq_num_jobs = 0u;

            uint32_t lj0 = 0u, lj1 = 0u, hw0[3] = {0}, cs0 = 0u, hw1[3] = {0}, cs1 = 0u;
            game_hot_hle_t22_render_smp_get_late_join_stats(&lj0);
            game_hot_hle_t22_render_smp_get_helper_cores(hw0, &cs0);
            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            le_st32(m + l_al + 0xC0u, 0u);
            s_core_arena_collisions = 0u;
            __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE); // Core 0 GX2 busy at t=0!
            g_nvn_last_frame_draws = 600u;
            g_t22_render_smp_enable = 1u;
            s_lj_hook_layer_va = l_al;
            s_lj_hook_base_key = 0x2A400u;
            s_q6_al_wake_c2_va = wrk2;
            s_q6_al_clear_gx2  = 1u;
            __atomic_store_n(&s_q6_al_wake_armed, 1u, __ATOMIC_RELEASE);
            main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
            s_lj_hook_layer_va = 0u; s_q6_al_wake_c2_va = 0u; s_q6_al_clear_gx2 = 0u;
            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            game_hot_hle_t22_render_smp_get_late_join_stats(&lj1);
            game_hot_hle_t22_render_smp_get_helper_cores(hw1, &cs1);
            FrameSnap smp20e; capture_frame_snap(m, SIM_DISPLAY_VA, l_al, &smp20e, true);

            if ((lj1 - lj0) < 1u || (cs1 - cs0) < 1u || s_core_arena_collisions != 0u ||
                s_last_post_draw_dirty_tex != ser20e_dt ||
                compare_gpu_streams(&ser20e, &smp20e, true, 0x2A400u, 0x2A501u,
                                    "SMP Test 20E-2 (ActiveList n_helpers==0 Lock-Free Late-Join)", 0u) != 0) {
                fprintf(stderr, "SMP Test 20E-2 (AL late-join) FAILED: lj=%u cs=%u coll=%u dt=0x%llx/0x%llx\n",
                        lj1 - lj0, cs1 - cs0, s_core_arena_collisions,
                        (unsigned long long)s_last_post_draw_dirty_tex, (unsigned long long)ser20e_dt);
                return 84;
            }

            // 20E-3: ActiveList 0-helper fast exit (both helpers stay busy throughout -> 0 extra DLs, 1 DL total!)
            le_st32(m + wrk2 + 0x108u, 1u); le_st32(m + wrk2 + 0x128u, 1u); le_st32(m + wrk2 + 0x158u + 0x20u, 0u);
            game_hot_hle_t22_render_smp_get_helper_cores(hw0, &cs0);
            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            le_st32(m + l_al + 0xC0u, 0u);
            s_q6_al_work_iters = 50u;
            __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
            s_lj_hook_layer_va = l_al;
            s_lj_hook_base_key = 0x2A600u;
            __atomic_store_n(&s_q6_al_wake_armed, 0u, __ATOMIC_RELEASE);
            main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
            s_lj_hook_layer_va = 0u;
            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            game_hot_hle_t22_render_smp_get_helper_cores(hw1, &cs1);
            FrameSnap smp20e0; capture_frame_snap(m, SIM_DISPLAY_VA, l_al, &smp20e0, true);
            s_q5_al_active = 0u; s_q5_al_count = 240u; s_q6_al_work_iters = 200u;

            if (smp20e0.count != 1u || (cs1 - cs0) != 0u || s_last_post_draw_dirty_tex != ser20e_dt ||
                compare_gpu_streams(&ser20e, &smp20e0, true, 0x2A600u, 0x2A701u,
                                    "SMP Test 20E-3 (ActiveList 0-Helper Fast Exit)", 0u) != 0) {
                fprintf(stderr, "SMP Test 20E-3 (AL 0-join fast exit) FAILED: cnt=%u cs=%u\n",
                        smp20e0.count, cs1 - cs0);
                return 85;
            }

            // 20E-4: ModelDraw lock-free late-join with n_helpers==0 at t=0 (64 shapes!)
            uint32_t md_base   = SIM_MD_VA;
            uint32_t md_scene  = md_base + 0x0000u;
            uint32_t md_arg    = md_base + 0x1000u;
            uint32_t md_list   = md_base + 0x1200u;
            uint32_t md_views  = md_base + 0x1400u;
            uint32_t md_ring   = md_base + 0x3000u;
            uint32_t md_cb_vt  = md_base + 0x3200u;
            uint32_t md_vt_nw  = md_base + 0x3300u;
            uint32_t md_items  = md_base + 0x4000u;
            uint32_t md_objs   = md_base + 0x5000u;
            uint32_t md_models = md_base + 0x8000u;
            memset(m + md_base, 0, 0x40000u);
            uint32_t ring_got_va = md_base + 0x3180u;
            uint64_t saved_ring_got = le_ld64(m + 0x0431A7B0u);
            le_st64(m + 0x0431A7B0u, ring_got_va);
            le_st64(m + ring_got_va, md_ring);
            for (uint32_t cid = 0u; cid < 3u; cid++) {
                uint32_t rb = md_ring + cid * 0x30u;
                le_st64(m + rb + 0x18u, md_base + 0x30000u + cid * 0x1000u);
                le_st64(m + rb + 0x20u, md_base + 0x30000u + cid * 0x1000u);
                le_st32(m + rb + 0x28u, 0x1000u);
            }
            le_st64(m + md_cb_vt + 0x10u, 0x02AE3C20ull);
            le_st64(m + md_vt_nw + 0x68u, 0x02AE7B10ull);
            le_st8(m  + md_scene + 0x0Du, 0xFFu);
            le_st32(m + md_scene + 0x10u, 1u);
            le_st64(m + md_scene + 0x18u, md_views);
            le_st64(m + md_scene + 0x360u, md_cb_vt);
            le_st64(m + md_arg + 0x10u, md_list);
            le_st32(m + md_arg + 0x18u, 0x01u);
            le_st32(m + md_arg + 0x2Cu, 0xFFFFu);
            le_st64(m + md_arg + 0x48u, md_cb_vt);
            le_st32(m + md_list + 0x1Cu, 0x01u);
            le_st64(m + md_list + 0x28u, md_items);
            le_st32(m + md_list + 0x3Cu, 64u);
            for (uint32_t i = 0u; i < 64u; i++) {
                uint32_t item  = md_objs + i * 0x40u;
                uint32_t model = md_models + i * 0x300u;
                le_st64(m + md_items + i * 8u, item);
                le_st64(m + item + 0x00u, model);
                le_st32(m + item + 0x08u, 0x01u);
                le_st64(m + model + 0x00u, md_vt_nw);
                le_st32(m + model + 0x40u, 900u + i);
                le_st8(m + model + 0x259u, (uint8_t)-1);
            }
            s_md_test_scene_va = md_scene; s_md_test_arg_va = md_arg; s_md_expected_rb_f8 = 0ull;

            reset_display(m, 0x0048u);
            le_st32(m + l_al + 0xC0u, 0u);
            s_last_post_draw_dirty_tex = 0ull;
            g_t22_render_smp_enable = 0u;
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = l_al; main_cpu.x[2] = 0x2B000ull;
            main_cpu.pc   = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
            uint64_t ser20e4_dt = s_last_post_draw_dirty_tex;
            FrameSnap ser20e4; capture_frame_snap(m, SIM_DISPLAY_VA, l_al, &ser20e4, true);

            uint32_t mds0 = 0, md3_0 = 0, mdlj0 = 0, mdhi0 = 0;
            game_hot_hle_t22_render_smp_get_md_stats(&mds0, &md3_0, &mdlj0, &mdhi0);
            le_st32(m + wrk2 + 0x108u, 1u); le_st32(m + wrk2 + 0x128u, 1u); le_st32(m + wrk2 + 0x158u + 0x20u, 0u);
            reset_display(m, 0x0048u);
            s_last_post_draw_dirty_tex = 0ull;
            le_st32(m + l_al + 0xC0u, 0u);
            s_core_arena_collisions = 0u;
            __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
            g_nvn_last_frame_draws = 600u;
            g_t22_render_smp_enable = 1u;
            s_lj_hook_layer_va = l_al;
            s_lj_hook_base_key = 0x2B000u;
            s_q6_md_wake_c2_va = wrk2;
            s_q6_md_clear_gx2  = 1u;
            s_q6_md_work_iters = 6000u;
            __atomic_store_n(&s_q6_md_wake_armed, 1u, __ATOMIC_RELEASE);
            main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
            s_lj_hook_layer_va = 0u; s_q6_md_wake_c2_va = 0u; s_q6_md_clear_gx2 = 0u; s_q6_md_work_iters = 0u;
            s_md_test_scene_va = 0u; s_md_test_arg_va = 0u;
            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            le_st64(m + 0x0431A7B0u, saved_ring_got);
            uint32_t mds1 = 0, md3_1 = 0, mdlj1 = 0, mdhi1 = 0;
            game_hot_hle_t22_render_smp_get_md_stats(&mds1, &md3_1, &mdlj1, &mdhi1);
            FrameSnap smp20e4; capture_frame_snap(m, SIM_DISPLAY_VA, l_al, &smp20e4, true);

            if ((mdlj1 - mdlj0) < 1u || (mds1 - mds0) != 1u || (mdhi1 - mdhi0) == 0u ||
                s_core_arena_collisions != 0u || s_last_post_draw_dirty_tex != ser20e4_dt ||
                compare_gpu_streams(&ser20e4, &smp20e4, true, 0x2B000u, 0x2B101u,
                                    "SMP Test 20E-4 (ModelDraw n_helpers==0 Lock-Free Late-Join)", 0u) != 0) {
                fprintf(stderr, "SMP Test 20E-4 (MD late-join) FAILED: mds=%u mdlj=%u mdhi=%u coll=%u dt=0x%llx/0x%llx\n",
                        mds1 - mds0, mdlj1 - mdlj0, mdhi1 - mdhi0, s_core_arena_collisions,
                        (unsigned long long)s_last_post_draw_dirty_tex, (unsigned long long)ser20e4_dt);
                return 86;
            }
        }

        printf("  [PASS] SMP Test 20 (Wave Q6: Stage-8 C2 Reservation + Large#1 Unlock + 24 CmdBuf Slots + Inner-SMP PCs/6 Bundles + Mixed-Vtable 6-Run MD + AL/MD Lock-Free Late-Join): OK\n");
    }

    // ------------------------------------------------------------------------
    // SMP Test 21 (Wave W7):
    //   21A. Real Wii U (g_gx2_is_real_wiiu=true) Core-2 SMP un-collapse:
    //        - gx2=1 && audren=1: Core 2 STILL splits Layer3D coarse waves while Core 0 stays masked!
    //        - gx2=0 && audren=1: Core 2 yields cleanly so Core 0 takes the wave instead!
    //   21B. DepthShadow (0x02aa1200) 3-tier priority + telemetry:
    //        - audren=0, gx2=1 -> Core 2 runs DepthShadow (g_acnh_c2_tel.shd_cnt++)
    //        - audren=1, gx2=0 -> Core 0 runs DepthShadow (g_acnh_c0_tel.rnd_cnt++)
    //        - audren=1, gx2=1 -> Core 2 STILL runs DepthShadow as last resort (shd_cnt++)
    //        - helper beginDL fail -> Core 1 inline fallback (g_acnh_c1_tel.tb[ACNH_C1_SHD]++)
    //   21C. Always-on [ACNH/C1] telemetry:
    //        - hle_game_02b4ced0 records ACNH_C1_MDL (both normal & early-exit paths)
    //        - hle_game_02a27fe0 & Layer3D drawLayer record ACNH_C1_RDR on Core 1
    //        - Render worker batches record g_acnh_c0_tel.rnd_cnt/tb & g_acnh_c2_tel.rnd_cnt/tb
    // ------------------------------------------------------------------------
    {
        uint32_t c_layer = build_layer3d_wave_pattern(m, 1u, 333u, false, true, false);
        game_hot_hle_t22_render_smp_shutdown();
        g_gx2_is_real_wiiu = true;
        g_t22_render_smp_enable = 1u;
        g_t22_coarse_min_draws = 48u;
        g_nvn_last_frame_draws = 800u;

        // 21A-1: Real Wii U, gx2=1 && audren=1 -> Core 2 MUST split while Core 0 stays masked!
        __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);
        uint32_t hw0[3] = {0}, cs0 = 0u, hw1[3] = {0}, cs1 = 0u;
        uint32_t c2_rnd0 = g_acnh_c2_tel.rnd_cnt;
        uint32_t c1_rdr0 = g_acnh_c1_tel.tb[ACNH_C1_RDR];
        game_hot_hle_t22_render_smp_get_helper_cores(hw0, &cs0);
        for (int rf = 0; rf < 12; rf++) {
            reset_display(m, 0x0008u);
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = c_layer; main_cpu.x[2] = 0x20000ull;
            main_cpu.pc = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
        }
        game_hot_hle_t22_render_smp_get_helper_cores(hw1, &cs1);
        uint32_t c2_rnd1 = g_acnh_c2_tel.rnd_cnt;
        uint32_t c1_rdr1 = g_acnh_c1_tel.tb[ACNH_C1_RDR];
        if (cs1 <= cs0 || hw1[2] <= hw0[2] || hw1[1] != hw0[1] ||
            c2_rnd1 <= c2_rnd0 || c1_rdr1 == c1_rdr0) {
            fprintf(stderr, "SMP Test 21A-1 (Real Wii U gx2=1&&audren=1 C2 split) FAILED: cs=%u->%u hw=(%u,%u,%u)->(%u,%u,%u) c2_rnd=%u->%u rdr=%u->%u\n",
                    cs0, cs1, hw0[0], hw0[1], hw0[2], hw1[0], hw1[1], hw1[2], c2_rnd0, c2_rnd1, c1_rdr0, c1_rdr1);
            return 87;
        }

        // 21A-2: Real Wii U, gx2=0 && audren=1 -> Core 2 yields to Core 0!
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);
        uint32_t hw2[3] = {0}, cs2 = 0u;
        uint32_t c0_rnd0 = g_acnh_c0_tel.rnd_cnt;
        for (int rf = 0; rf < 12; rf++) {
            reset_display(m, 0x0008u);
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = c_layer; main_cpu.x[2] = 0x20000ull;
            main_cpu.pc = 0x02A282F0ull;
            rt_dispatch(&main_cpu);
        }
        game_hot_hle_t22_render_smp_get_helper_cores(hw2, &cs2);
        uint32_t c0_rnd1 = g_acnh_c0_tel.rnd_cnt;
        __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
        if (cs2 <= cs1 || hw2[1] <= hw1[1] || hw2[2] != hw1[2] || c0_rnd1 <= c0_rnd0) {
            fprintf(stderr, "SMP Test 21A-2 (Real Wii U gx2=0&&audren=1 C2 yields to C0) FAILED: cs=%u->%u hw=(%u,%u,%u)->(%u,%u,%u) c0_rnd=%u->%u\n",
                    cs1, cs2, hw1[0], hw1[1], hw1[2], hw2[0], hw2[1], hw2[2], c0_rnd0, c0_rnd1);
            return 88;
        }

        // 21B: DepthShadow 3-tier priority + C1 inline fallback telemetry!
        {
            uint32_t ds_va   = 0x03600000u;
            uint32_t cb_va   = 0x03602000u;
            uint32_t mgr_va  = 0x03603000u;
            uint32_t arr_va  = 0x03604000u;
            uint32_t view_va = 0x03605000u;
            memset(m + ds_va, 0, 0x6000u);
            le_st64(m + ds_va  + 0xFE0u, cb_va);
            le_st64(m + cb_va  + 0x08u,  mgr_va);
            le_st32(m + mgr_va + 0x7A8u, 3u);
            le_st64(m + mgr_va + 0x7B0u, arr_va);
            for (uint32_t cid = 0u; cid < 3u; cid++) {
                le_st64(m + arr_va + cid * 0x28u + 0x10u, view_va);
            }
            uint32_t prev_shd_en = g_t22_depth_shadow_c2_enable;
            g_t22_depth_shadow_c2_enable = 1u;
            s_shd_hook_ds_obj  = ds_va;
            s_shd_hook_view_va = view_va;

            // Case 1: audren=0, gx2=1 -> Core 2 runs DepthShadow
            __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_shd_hook_dispatched, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_shd_exec_core_mask, 0u, __ATOMIC_RELEASE);
            uint32_t shd_c2_0 = g_acnh_c2_tel.shd_cnt;
            reset_display(m, 0x0008u);
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = c_layer; main_cpu.x[2] = 0x20000ull;
            main_cpu.pc = 0x02A282F0ull; rt_dispatch(&main_cpu);
            if (__atomic_load_n(&s_shd_exec_core_mask, __ATOMIC_ACQUIRE) != (1u << 2u) ||
                g_acnh_c2_tel.shd_cnt != shd_c2_0 + 1u) {
                fprintf(stderr, "SMP Test 21B-1 (DepthShadow C2 !audren) FAILED: mask=0x%x shd_cnt=%u->%u\n",
                        s_shd_exec_core_mask, shd_c2_0, g_acnh_c2_tel.shd_cnt);
                return 89;
            }

            // Case 2: audren=1, gx2=0 -> Core 0 runs DepthShadow
            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_shd_hook_dispatched, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_shd_exec_core_mask, 0u, __ATOMIC_RELEASE);
            uint32_t c0_rnd_s0 = g_acnh_c0_tel.rnd_cnt;
            reset_display(m, 0x0008u);
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = c_layer; main_cpu.x[2] = 0x20000ull;
            main_cpu.pc = 0x02A282F0ull; rt_dispatch(&main_cpu);
            if (__atomic_load_n(&s_shd_exec_core_mask, __ATOMIC_ACQUIRE) != (1u << 1u) ||
                g_acnh_c0_tel.rnd_cnt <= c0_rnd_s0) {
                fprintf(stderr, "SMP Test 21B-2 (DepthShadow C0 audren=1,gx2=0) FAILED: mask=0x%x c0_rnd=%u->%u\n",
                        s_shd_exec_core_mask, c0_rnd_s0, g_acnh_c0_tel.rnd_cnt);
                return 90;
            }

            // Case 3: audren=1, gx2=1 (BOTH busy!) -> Core 2 STILL runs DepthShadow as last resort!
            __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_shd_hook_dispatched, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_shd_exec_core_mask, 0u, __ATOMIC_RELEASE);
            uint32_t shd_c2_1 = g_acnh_c2_tel.shd_cnt;
            reset_display(m, 0x0008u);
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = c_layer; main_cpu.x[2] = 0x20000ull;
            main_cpu.pc = 0x02A282F0ull; rt_dispatch(&main_cpu);
            if (__atomic_load_n(&s_shd_exec_core_mask, __ATOMIC_ACQUIRE) != (1u << 2u) ||
                g_acnh_c2_tel.shd_cnt != shd_c2_1 + 1u) {
                fprintf(stderr, "SMP Test 21B-3 (DepthShadow C2 last-resort audren=1,gx2=1) FAILED: mask=0x%x shd_cnt=%u->%u\n",
                        s_shd_exec_core_mask, shd_c2_1, g_acnh_c2_tel.shd_cnt);
                return 91;
            }

            // Case 4: Helper beginDL returns -1 -> Core 1 inline fallback records ACNH_C1_SHD!
            __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_shd_hook_dispatched, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_shd_exec_core_mask, 0u, __ATOMIC_RELEASE);
            s_force_fail_helper_dl = 1u;
            uint32_t c1_shd0 = g_acnh_c1_tel.tb[ACNH_C1_SHD];
            reset_display(m, 0x0008u);
            main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = c_layer; main_cpu.x[2] = 0x20000ull;
            main_cpu.pc = 0x02A282F0ull; rt_dispatch(&main_cpu);
            s_force_fail_helper_dl = 0u;
            if (__atomic_load_n(&s_shd_exec_core_mask, __ATOMIC_ACQUIRE) != (1u << 0u) ||
                g_acnh_c1_tel.tb[ACNH_C1_SHD] == c1_shd0) {
                fprintf(stderr, "SMP Test 21B-4 (DepthShadow C1 inline fallback ACNH_C1_SHD) FAILED: mask=0x%x shd_tb=%u->%u\n",
                        s_shd_exec_core_mask, c1_shd0, g_acnh_c1_tel.tb[ACNH_C1_SHD]);
                return 92;
            }

            s_shd_hook_ds_obj  = 0ull;
            s_shd_hook_view_va = 0u;
            g_t22_depth_shadow_c2_enable = prev_shd_en;
            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
        }

        // 21C: Always-on [ACNH/C1] telemetry for hle_game_02b4ced0 (early + normal) & hle_game_02a27fe0!
        {
            uint32_t self = SIM_SCENE_VA;
            uint8_t saved_46c = m[self + 0x46Cu];
            uint32_t mdl0 = g_acnh_c1_tel.tb[ACNH_C1_MDL];
            // Early return path ((f46c & 4) == 0): repeat briefly to cross >=1 host clock tick
            m[self + 0x46Cu] = 0u;
            for (uint32_t it = 0u; it < 200000u && g_acnh_c1_tel.tb[ACNH_C1_MDL] == mdl0; it++) {
                main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
            }
            uint32_t mdl1 = g_acnh_c1_tel.tb[ACNH_C1_MDL];
            // Restore and run normal path
            m[self + 0x46Cu] = saved_46c;
            for (uint32_t it = 0u; it < 32u && g_acnh_c1_tel.tb[ACNH_C1_MDL] == mdl1; it++) {
                main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
            }
            uint32_t mdl2 = g_acnh_c1_tel.tb[ACNH_C1_MDL];
            // Direct hle_game_02a27fe0 call
            uint32_t rdr0 = g_acnh_c1_tel.tb[ACNH_C1_RDR];
            uint32_t l_dir = build_layer(m, 0u, 8u, 444u, false);
            for (uint32_t it = 0u; it < 32u && g_acnh_c1_tel.tb[ACNH_C1_RDR] == rdr0; it++) {
                reset_display(m, 0x1008u);
                main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = dctx_va; main_cpu.x[2] = l_dir;
                main_cpu.x[3] = 6ull; main_cpu.x[4] = 0ull; main_cpu.x[5] = 1ull; main_cpu.x[6] = 0x10000ull;
                main_cpu.pc = 0x02A27FE0ull; rt_dispatch(&main_cpu);
            }
            uint32_t rdr1 = g_acnh_c1_tel.tb[ACNH_C1_RDR];
            if (mdl1 == mdl0 || mdl2 == mdl1 || rdr1 == rdr0) {
                fprintf(stderr, "SMP Test 21C ([ACNH/C1] MDL/RDR telemetry) FAILED: mdl=%u->%u->%u rdr=%u->%u\n",
                        mdl0, mdl1, mdl2, rdr0, rdr1);
                return 93;
            }
        }

        game_hot_hle_t22_render_smp_shutdown();
        g_gx2_is_real_wiiu = false;
        g_t22_coarse_min_draws = 400u;
        printf("  [PASS] SMP Test 21 (Wave W7: Real Wii U C2 un-collapse + DepthShadow 3-tier/C1 fallback + [ACNH/C1] telemetry): OK\n");
    }

    // ------------------------------------------------------------------------
    // SMP Test 8: Clean shutdown + re-init + shutdown lifecycle
    // ------------------------------------------------------------------------
    game_hot_hle_t22_render_smp_shutdown();
    {
        uint32_t f0 = 0, hs0 = 0, f1 = 0, hs1 = 0;
        game_hot_hle_t22_render_smp_get_stats(&f0, &hs0);
        uint32_t layer = build_layer(m, 0u, 10u, 777u, false);
        reset_display(m, 0x1008u);
        g_t22_render_smp_enable = 1u;
        main_cpu.x[0] = SIM_DISPLAY_VA; main_cpu.x[1] = dctx_va; main_cpu.x[2] = layer;
        main_cpu.x[3] = 6ull; main_cpu.x[4] = 0ull; main_cpu.x[5] = 1ull; main_cpu.x[6] = 0x10000ull;
        main_cpu.pc   = 0x02A27FE0ull;
        rt_dispatch(&main_cpu);
        game_hot_hle_t22_render_smp_get_stats(&f1, &hs1);
        assert(f1 == f0 + 1u);
    }
    game_hot_hle_t22_render_smp_shutdown();
    printf("  [PASS] SMP Test 8 (Clean shutdown + re-init + shutdown lifecycle): OK\n");

    free(m);
    return 0;
}
"""


def run_smp_stress_binary(tmpdir: Path):
    smp_c = tmpdir / "smp_harness.c"
    smp_c.write_text(SMP_HARNESS_C)
    smp_bin = tmpdir / "test_t22_smp"
    cmd = [
        "cc", "-O2", "-pthread",
        "-DACNH_PERF_HOOKS_TEST",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-Wno-unused-function",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t22_render_smp.c"),
        str(smp_c),
        "-lm",
        "-o", str(smp_bin),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("SMP HARNESS COMPILE FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)

    run = subprocess.run([str(smp_bin)], capture_output=True, text=True, timeout=60)
    print(run.stdout, end="")
    if run.stderr:
        print(run.stderr, end="", file=sys.stderr)
    if run.returncode != 0:
        print(f"SMP STRESS SUITE FAILED (exit={run.returncode})")
        sys.exit(run.returncode)


def main():
    nso_path = find_main_nso()
    print(f"Loading ACNH v1.0.0 main NSO from {nso_path}...")
    nso_img = load_relocated_nso(nso_path, MAIN_BASE)

    with tempfile.TemporaryDirectory(prefix="t22_render_smp_test_") as td:
        tmpdir = Path(td)
        print("\n=== Part A: Unicorn ARM64 Differential Tests (real main NSO) ===")
        lib = compile_diff_lib(tmpdir)
        cnt = lib.test_entry_count()
        pcs = [lib.test_entry_pc(i) for i in range(cnt)]
        assert pcs == [0x02A27FE0, 0x02A282F0, 0x02B4CED0, 0x02B4E9A0], f"Unexpected entries: {pcs}"
        print(f"  Registered T22 entries ({cnt}): " + ", ".join(f"0x{p:08x}" for p in pcs))

        dr = DifferentialRunner(nso_img, lib)
        test_diff_02a27fe0(dr)
        test_diff_02a282f0(dr)
        test_diff_02b4ced0(dr)
        test_diff_02b4e9a0(dr)

        print("\n=== Part B: Real 3-Thread Pthread SMP Concurrency & Determinism Suite ===")
        run_smp_stress_binary(tmpdir)

    print("\nALL TIER-22 3-CORE RENDER SMP TESTS PASSED!")


if __name__ == "__main__":
    main()
