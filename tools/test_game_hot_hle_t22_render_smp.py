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
    Path("../game/decrypted/"
         "bd68bf29c8500e9c88ca844e1a6f77e8/0/main"),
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
#define PC_DELEGATE_INV   0x01032490u

static volatile uint32_t s_core_arena_in_use[3] = {0, 0, 0};
static volatile uint32_t s_core_arena_collisions = 0;
static volatile uint32_t s_core_arena_cmd_pos[3] = {0, 0, 0};
static volatile uint32_t s_dl_alloc_counter = 0;
static volatile uint32_t s_stateful_active[16] = {0};
static volatile uint32_t s_any_dm_active[16] = {0};
static volatile uint32_t s_stateful_races = 0;
static volatile uint32_t s_stale_shader_mode_hits = 0;
static volatile uint32_t s_check_shader_mode_reset = 0;
static volatile uint32_t s_work_iters = 500;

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
    bool is_stateful = sim_is_stateful_pc(fn_pc);
    if (is_stateful) {
        // Real Layer3D vtable (0x041ae918) jump-table no-op on steps 3, 6, 8, >=10
        // (and on all steps != 2 when layer+0xd49 bit 3 is set!)
        uint32_t lvt = le_ld32(c->mem + layer);
        if (fn_pc == PC_STATEFUL_METH && lvt == 0x041AE918u) {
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
        // draw_ctx+0x101 (mShaderMode) was cleanly reset to 0!
        if (s_check_shader_mode_reset != 0u && dl != 0u && le_ld32(c->mem + dl + 0x18u) == 0u) {
            if (le_ld8(c->mem + dctx + 0x101u) != 0u) {
                __atomic_fetch_add(&s_stale_shader_mode_hits, 1u, __ATOMIC_SEQ_CST);
            }
        }
        if (dl != 0u) {
            le_st32(c->mem + dl + 0x18u, 1u);
        }
        // Mutate draw_ctx+0x80 (G-Buffer/RenderBuffer state) AND set draw_ctx+0x101 = 1
        // (mShaderMode) to verify post-stateful propagation & cache invalidation!
        le_st32(c->mem + dctx + 0x80u, 0x5A000000u | (step << 8) | (dm_j & 0xFFu));
        le_st8(c->mem + dctx + 0x101u, 1u);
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
        // Verify first DrawMethod in any fresh DisplayList sees mShaderMode (+0x101) == 0!
        if (s_check_shader_mode_reset != 0u && dl != 0u && le_ld32(c->mem + dl + 0x18u) == 0u) {
            if (le_ld8(c->mem + dctx + 0x101u) != 0u) {
                __atomic_fetch_add(&s_stale_shader_mode_hits, 1u, __ATOMIC_SEQ_CST);
            }
        }
        if (dl != 0u) {
            le_st32(c->mem + dl + 0x18u, 1u);
        }
        // Simulate gsys::ModelUnit::draw setting draw_ctx+0x101 = 1 on its thread-local DrawContext
        le_st8(c->mem + dctx + 0x101u, 1u);
    }

    // Mix draw_ctx+0x80 into command word to PROVE post-stateful draw_ctx propagation!
    uint32_t ctx_tag = le_ld32(c->mem + dctx + 0x80u);
    volatile uint32_t acc = 0x811c9dc5u ^ (lidx * 131u) ^ (step * 17u) ^ param ^ ctx_tag;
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

void hle_game_029b6c90(Cpu *c) { (void)c; }
void hle_game_029b6e40(Cpu *c) { (void)c; }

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
            c->x[0] = 3ull;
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
        case PC_SS_FMT:
        case PC_SCENE_CB:
        case 0x02B44A80u:
        case 0x02B44B00u:
        case 0x029B6380u:
        case 0x02B4E5C0u:
        case 0x02AD0C80u:
        case 0x02B52030u:
        case 0x02AC4220u:
        case 0x02AD0CD0u:
        case 0x02AD0D50u:
        case 0x02AD0DB0u:
        case 0x02AD0E10u:
        case 0x02A2AC80u:
        case 0x02AD0E70u:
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

        const uint32_t expected_fixed_off = (SIM_CMD_ARENA_CAP >> 1) & ~0xFFFu;
        uint32_t c1_seen_frames = 0u;
        uint32_t c1_dl0_origin  = 0u;
        uint32_t c1_dl1_origin  = 0u;
        uint32_t c1_dl2_origin  = 0u;
        uint32_t max_dls_seen   = 0u;

        g_gx2_replaying = 0u;
        for (uint32_t f = 0; f < 30u; f++) {
            uint32_t caller_cid = f % 3u;
            uint32_t dflags     = (f & 1u) ? 0x0008u : 0x0048u; // bit 12 == 0!
            uint32_t layer      = build_layer3d_wave_pattern(m, 0u, 8000u + f, false, true, false);
            uint32_t base_key   = 0x0ffffu + (f & 7u) * 0x102u;
            Cpu *cc             = &retail_cpus[caller_cid];

            // Serial reference: stock single-"All" DisplayList (bit 12 == 0)
            reset_display(m, dflags);
            g_t22_render_smp_enable = 0u;
            cc->x[0] = SIM_DISPLAY_VA; cc->x[1] = layer; cc->x[2] = base_key;
            cc->pc   = 0x02A282F0ull;
            rt_dispatch(cc);
            FrameSnap ser;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &ser, true);
            if (ser.count != 1u) {
                fprintf(stderr, "SMP Test 7 frame=%u expected stock ser.count==1 (All DL), got %u\n",
                        f, ser.count);
                return 13;
            }

            // SMP enabled: Zero-Bloat 2-Way Coarse Split (<= 3 DLs, constant fixed origins!)
            reset_display(m, dflags);
            // Simulate jittering variable-size prior tiny layers on Core 2 every frame!
            le_st32(m + SIM_DL_POOL_OBJ + 2u * 0x28u + 0x98u, ((f + 1u) * 137u) & 0x3FFCu);
            le_st32(m + layer + 0xC0u, 0u);
            g_t22_render_smp_enable = 1u;
            cc->x[0] = SIM_DISPLAY_VA; cc->x[1] = layer; cc->x[2] = base_key;
            cc->pc   = 0x02A282F0ull;
            rt_dispatch(cc);
            FrameSnap smp;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &smp, true);
            if (smp.count < 2u || smp.count > 3u) {
                fprintf(stderr, "SMP Test 7 frame=%u expected 2..3 coarse-split DLs (zero bloat!), got %u\n",
                        f, smp.count);
                return 14;
            }
            if (smp.count > max_dls_seen) max_dls_seen = smp.count;

            // Verify CONSTANT FIXED guest origin addresses across all Core-1-caller frames!
            if (caller_cid == 0u) {
                uint32_t arr = le_ld32(m + SIM_DISPLAY_VA + 0xC30u);
                uint32_t o0 = le_ld32(m + le_ld32(m + arr + 0u) + 0x08u);
                uint32_t o1 = le_ld32(m + le_ld32(m + arr + 8u) + 0x08u);
                uint32_t o2 = (smp.count >= 3u) ? le_ld32(m + le_ld32(m + arr + 16u) + 0x08u) : 0u;
                if (o0 != SIM_CMD_ARENA_0 ||
                    o1 != (SIM_CMD_ARENA_2 + expected_fixed_off) ||
                    (smp.count >= 3u && o2 != (SIM_CMD_ARENA_0 + expected_fixed_off))) {
                    fprintf(stderr, "SMP Test 7 frame=%u NON-FIXED ORIGIN! o0=0x%x o1=0x%x o2=0x%x\n",
                            f, o0, o1, o2);
                    return 14;
                }
                if (c1_seen_frames == 0u) {
                    c1_dl0_origin = o0;
                    c1_dl1_origin = o1;
                    c1_dl2_origin = o2;
                } else if (o0 != c1_dl0_origin || o1 != c1_dl1_origin ||
                           (smp.count >= 3u && o2 != c1_dl2_origin)) {
                    fprintf(stderr, "SMP Test 7 frame=%u ORIGIN DRIFT DETECTED! "
                            "(0x%x,0x%x,0x%x) vs (0x%x,0x%x,0x%x)\n",
                            f, o0, o1, o2, c1_dl0_origin, c1_dl1_origin, c1_dl2_origin);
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
                if (smp_s.count < 2u || smp_s.count > 3u) {
                    fprintf(stderr, "SMP Test 7 COARSE_STEPS frame=%u expected 2..3 DLs, got %u\n",
                            f, smp_s.count);
                    return 15;
                }
                uint32_t arr = le_ld32(m + SIM_DISPLAY_VA + 0xC30u);
                uint32_t o0 = le_ld32(m + le_ld32(m + arr + 0u) + 0x08u);
                uint32_t o1 = le_ld32(m + le_ld32(m + arr + 8u) + 0x08u);
                uint32_t o2 = (smp_s.count >= 3u) ? le_ld32(m + le_ld32(m + arr + 16u) + 0x08u) : 0u;
                if (o0 != SIM_CMD_ARENA_0 ||
                    o1 != (SIM_CMD_ARENA_2 + expected_fixed_off) ||
                    (smp_s.count >= 3u && o2 != (SIM_CMD_ARENA_0 + expected_fixed_off))) {
                    fprintf(stderr, "SMP Test 7 COARSE_STEPS frame=%u NON-FIXED ORIGIN! o0=0x%x o1=0x%x o2=0x%x\n",
                            f, o0, o1, o2);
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
        //   - Core 2 caller (sw2) does NOT steal Core 0 (sw1) or Core 1 (sw0) -> 1 stock All DL!
        {
            uint32_t hw_gx0[3] = {0, 0, 0}, cs_gx0 = 0;
            uint32_t hw_gx1[3] = {0, 0, 0}, cs_gx1 = 0;
            uint32_t hw_gx2[3] = {0, 0, 0}, cs_gx2 = 0;
            game_hot_hle_t22_render_smp_get_helper_cores(hw_gx0, &cs_gx0);

            g_gx2_replaying = 1u;
            uint32_t layer = build_layer3d_wave_pattern(m, 0u, 8888u, false, true, false);
            reset_display(m, 0x0048u);
            g_t22_render_smp_enable = 1u;
            retail_cpus[0].x[0] = SIM_DISPLAY_VA; retail_cpus[0].x[1] = layer; retail_cpus[0].x[2] = 0x10000ull;
            retail_cpus[0].pc   = 0x02A282F0ull;
            rt_dispatch(&retail_cpus[0]);
            FrameSnap gx_c1;
            capture_frame_snap(m, SIM_DISPLAY_VA, layer, &gx_c1, true);
            game_hot_hle_t22_render_smp_get_helper_cores(hw_gx1, &cs_gx1);
            if (gx_c1.count < 2u || gx_c1.count > 3u ||
                hw_gx1[2] != hw_gx0[2] + 1u || hw_gx1[1] != hw_gx0[1] || hw_gx1[0] != hw_gx0[0]) {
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
            g_gx2_replaying = 0u;
            if (gx_c2.count != 1u ||
                hw_gx2[0] != hw_gx1[0] || hw_gx2[1] != hw_gx1[1] || hw_gx2[2] != hw_gx1[2]) {
                fprintf(stderr, "SMP Test 7 GX2+Core2 FAILED: expected 1 DL no-steal, got count=%u\n",
                        gx_c2.count);
                return 15;
            }
        }
        s_check_shader_mode_reset = 0;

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
            d_cs < 30u || d_c2 == 0u || d_c1 != 0u || max_dls_seen > 3u || c1_seen_frames != 10u) {
            fprintf(stderr, "SMP Test 7 FAILED: collisions=%u races=%u stale=%u coarse=%u hw=(c1:%u c0:%u c2:%u) max_dls=%u\n",
                    s_core_arena_collisions, s_stateful_races, s_stale_shader_mode_hits,
                    d_cs, d_c1, d_c0, d_c2, max_dls_seen);
            return 17;
        }
        printf("  [PASS] SMP Test 7 (30 frames retail bit12=0 Layer3D Zero-Bloat 2-Way Coarse Split): "
               "max_dls=%u<=3 coarse=%u hw=(c0:%u c1:%u c2:%u) origins=(0x%x,0x%x,0x%x FIXED/0-drift) "
               "stale=0 collisions=0 races=0 100%% bit-identical\n",
               max_dls_seen, d_cs, d_c0, d_c1, d_c2, c1_dl0_origin, c1_dl1_origin, c1_dl2_origin);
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

        // GX2 idle -> {7,7,7} for ced0, 7 for e9a0
        g_gx2_replaying = 0u;
        g_t22_render_smp_enable = 1u;
        s_num_pushes = 0;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        assert(s_num_pushes == 3u);
        assert(s_pushes[0].core_mask == 7u && s_pushes[1].core_mask == 7u && s_pushes[2].core_mask == 7u);
        s_num_pushes = 0;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4E9A0ull; rt_dispatch(&main_cpu);
        assert(s_num_pushes == 1u && s_pushes[0].jq_off == 0x400u && s_pushes[0].core_mask == 7u);

        // GX2 replaying on Wii U Core 0 (Switch core 1 = bit 1) -> {5,5,5} for ced0, 5 for e9a0!
        g_gx2_replaying = 1u;
        s_num_pushes = 0;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4CED0ull; rt_dispatch(&main_cpu);
        assert(s_num_pushes == 3u);
        assert(s_pushes[0].core_mask == 5u && s_pushes[1].core_mask == 5u && s_pushes[2].core_mask == 5u);
        s_num_pushes = 0;
        main_cpu.x[0] = self; main_cpu.pc = 0x02B4E9A0ull; rt_dispatch(&main_cpu);
        assert(s_num_pushes == 1u && s_pushes[0].jq_off == 0x400u && s_pushes[0].core_mask == 5u);
        g_gx2_replaying = 0u;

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
        assert((c1 - c0) == 2u && (w1 - w0) == 6u && (gm1 - gm0) == 3u && (e1 - e0) == 2u);
        assert((dl1[0] - dl0[0]) > 0u && (dl1[2] - dl0[2]) > 0u);
        assert(s_core_arena_collisions == 0u && s_stateful_races == 0u);
        printf("  [PASS] SMP Test 9 (W28 GX2-aware 0x7->0x5 ced0/e9a0 + 20f x 8 retail bit12=0 whole All-DL Core1+2 drain): "
               "ced0=%u widen=%u gx2m=%u e9a0=%u dl=(c1:%u c2:%u) collisions=0 100%% bit-identical\n",
               c1 - c0, w1 - w0, gm1 - gm0, e1 - e0, dl1[0] - dl0[0], dl1[2] - dl0[2]);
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
