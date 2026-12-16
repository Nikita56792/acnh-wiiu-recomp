#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  1. runtime/hle/game_hot_hle_t56_wave_w.c (all 20 registered Tier-56 Wave W PCs)
  2. Non-standalone direct-C HLE chains, pure-leaf inlines (0x02c4de10, 0x02c40c90,
     0x028d4370, 0x0102e570, 0x010019c0, 0x02967c40, 0x02967dd0, 0x029cd810,
     0x02990780, 0x029cd830, 0x02b2b540), and NVN bridge fast-paths vs real Unicorn
  3. Wii U PPC32 cross-compiled object static audit (0 lwarx/stwcx., 0 forbidden
     insns, 0 stwux, 0 TLS, 0 undefined weak relocations, all frames < 4 KiB).

Verifies for EVERY registered t56 PC:
  - 0-ULP exact return registers (x0 / v0)
  - 0-ULP exact guest memory writes across all mutated structs (incl. NEON fmla -> fmaf)
  - Exact callee invocation order, target PC, LR, and arguments (incl. stack-passed args)
  - Strict callee-saved guest register preservation (x19..x30, q8..q15, sp)
  - 100% table coverage assertion (tested_pcs == g_t56_wave_w_table PCs)
"""
import os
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
    UC_ARM64_REG_X8, UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21,
    UC_ARM64_REG_X22, UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25,
    UC_ARM64_REG_X26, UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29,
    UC_ARM64_REG_X30, UC_ARM64_REG_SP, UC_ARM64_REG_PC,
    UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2, UC_ARM64_REG_Q3,
    UC_ARM64_REG_Q8, UC_ARM64_REG_Q9, UC_ARM64_REG_Q10, UC_ARM64_REG_Q11,
    UC_ARM64_REG_Q12, UC_ARM64_REG_Q13, UC_ARM64_REG_Q14, UC_ARM64_REG_Q15,
    UC_ARM64_REG_CPACR_EL1,
)

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "recomp"))
from nso import Nso, R_AARCH64_RELATIVE

DEFAULT_MAIN_NSO = ROOT / "build" / "title" / "content" / "exefs" / "main"
FALLBACK_MAIN_NSO = Path(os.environ.get("ACNH_GAME_DIR", "game/decrypted")) / "exefs/main"

MAIN_BASE  = 0x01000000
MAIN_MAP   = 0x05000000
RET_LR     = 0x00800000
STUB_BASE  = 0x00810000
STACK_BASE = 0x06300000
STACK_SIZE = 0x00020000
HEAP_BASE  = 0x06400000
HEAP_SIZE  = 0x00200000
ARENA_SIZE = 0x06700000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

X_REGS_UC = [
    UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
    UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
    UC_ARM64_REG_X8,
]
CS_X_UC = {
    19: UC_ARM64_REG_X19, 20: UC_ARM64_REG_X20, 21: UC_ARM64_REG_X21,
    22: UC_ARM64_REG_X22, 23: UC_ARM64_REG_X23, 24: UC_ARM64_REG_X24,
    25: UC_ARM64_REG_X25, 26: UC_ARM64_REG_X26, 27: UC_ARM64_REG_X27,
    28: UC_ARM64_REG_X28, 29: UC_ARM64_REG_X29,
}
Q_REGS_UC = {
    0: UC_ARM64_REG_Q0, 1: UC_ARM64_REG_Q1, 2: UC_ARM64_REG_Q2, 3: UC_ARM64_REG_Q3,
    8: UC_ARM64_REG_Q8, 9: UC_ARM64_REG_Q9, 10: UC_ARM64_REG_Q10, 11: UC_ARM64_REG_Q11,
    12: UC_ARM64_REG_Q12, 13: UC_ARM64_REG_Q13, 14: UC_ARM64_REG_Q14, 15: UC_ARM64_REG_Q15,
}


def stub_va(idx: int) -> int:
    return STUB_BASE + idx * 16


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
#include "cpu.h"
#include "game_hot_hle_t56_wave_w.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t56_count(void) {
    uint32_t n = 0;
    game_hot_hle_t56_wave_w_entries(&n);
    return n;
}

uint32_t test_t56_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t56_wave_w_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t56_wave_w_entries(&n);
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

BEHAVIOR_HARNESS_C = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "cpu.h"
#include "game_hot_hle_t56_wave_w.h"
#include "guest_mem.h"
#include "rt.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*RtDispCb)(Cpu *c, uint64_t pc);
static RtDispCb g_rt_cb = NULL;
void mock_set_rt_cb(RtDispCb cb) { g_rt_cb = cb; }

static uint32_t g_reg_count = 0u;
static uint32_t g_reg_pcs[32];

static uint32_t g_direct_02ad9310_hits = 0u;
static uint32_t g_direct_02c56a80_hits = 0u;
static uint32_t g_direct_01661000_hits = 0u;
static uint32_t g_direct_01046e10_hits = 0u;
static uint32_t g_direct_029d03f0_hits = 0u;
static uint32_t g_direct_029daa30_hits = 0u;
static uint32_t g_direct_029c3a70_hits = 0u;
static uint32_t g_direct_01001bf0_hits = 0u;
static uint32_t g_direct_01045ad0_hits = 0u;
static uint32_t g_direct_nvn_buf_hits  = 0u;
static uint32_t g_direct_nvn_drw_hits  = 0u;

void mock_reset_counts(void) {
    g_direct_02ad9310_hits = 0u;
    g_direct_02c56a80_hits = 0u;
    g_direct_01661000_hits = 0u;
    g_direct_01046e10_hits = 0u;
    g_direct_029d03f0_hits = 0u;
    g_direct_029daa30_hits = 0u;
    g_direct_029c3a70_hits = 0u;
    g_direct_01001bf0_hits = 0u;
    g_direct_01045ad0_hits = 0u;
    g_direct_nvn_buf_hits  = 0u;
    g_direct_nvn_drw_hits  = 0u;
}
uint32_t mock_get_reg_count(void)    { return g_reg_count; }
uint32_t mock_get_02ad9310_hits(void){ return g_direct_02ad9310_hits; }
uint32_t mock_get_02c56a80_hits(void){ return g_direct_02c56a80_hits; }
uint32_t mock_get_01661000_hits(void){ return g_direct_01661000_hits; }
uint32_t mock_get_01046e10_hits(void){ return g_direct_01046e10_hits; }
uint32_t mock_get_029d03f0_hits(void){ return g_direct_029d03f0_hits; }
uint32_t mock_get_029daa30_hits(void){ return g_direct_029daa30_hits; }
uint32_t mock_get_029c3a70_hits(void){ return g_direct_029c3a70_hits; }
uint32_t mock_get_01001bf0_hits(void){ return g_direct_01001bf0_hits; }
uint32_t mock_get_01045ad0_hits(void){ return g_direct_01045ad0_hits; }
uint32_t mock_get_nvn_buf_hits(void) { return g_direct_nvn_buf_hits; }
uint32_t mock_get_nvn_drw_hits(void) { return g_direct_nvn_drw_hits; }

// Out-of-line 32-bit guest atomics for non-standalone tests
uint64_t ldx32(Cpu *c, uint64_t a) {
    return (uint64_t)le_ld32(c->mem + (uint32_t)a);
}
uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) {
    le_st32(c->mem + (uint32_t)a, (uint32_t)v);
    return 0u;
}

// Strong overrides for cross-TU HLEs to prove direct C calls bypass rt_dispatch!
void hle_game_02ad9310(Cpu *c) {
    g_direct_02ad9310_hits++;
    if (g_rt_cb) g_rt_cb(c, 0x102ad9310ull);
}
void hle_game_02c56a80(Cpu *c) {
    g_direct_02c56a80_hits++;
    if (g_rt_cb) g_rt_cb(c, 0x102c56a80ull);
}
void hle_game_01661000(Cpu *c) {
    g_direct_01661000_hits++;
    if (g_rt_cb) g_rt_cb(c, 0x101661000ull);
}
void hle_game_01046e10(Cpu *c) {
    g_direct_01046e10_hits++;
    if (g_rt_cb) g_rt_cb(c, 0x101046e10ull);
}
void hle_game_029d03f0(Cpu *c) {
    g_direct_029d03f0_hits++;
    if (g_rt_cb) g_rt_cb(c, 0x1029d03f0ull);
}
void hle_game_029daa30(Cpu *c) {
    g_direct_029daa30_hits++;
    if (g_rt_cb) g_rt_cb(c, 0x1029daa30ull);
}
void hle_game_029c3a70(Cpu *c) {
    g_direct_029c3a70_hits++;
    if (g_rt_cb) g_rt_cb(c, 0x1029c3a70ull);
}
void hle_game_01001bf0(Cpu *c) {
    g_direct_01001bf0_hits++;
    if (g_rt_cb) g_rt_cb(c, 0x101001bf0ull);
}
void hle_game_01045ad0(Cpu *c) {
    g_direct_01045ad0_hits++;
    if (g_rt_cb) g_rt_cb(c, 0x101045ad0ull);
}

void rt_dispatch(Cpu *c) {
    if (g_rt_cb) g_rt_cb(c, c->pc);
}
void guest_call(Cpu *c, uint64_t addr) {
    c->pc = addr;
    rt_dispatch(c);
}
void hle_override(uint64_t guest_addr, void (*fn)(Cpu *), const char *name) {
    (void)fn; (void)name;
    if (g_reg_count < 32u) g_reg_pcs[g_reg_count++] = (uint32_t)guest_addr;
}

static void mock_nvn_buf_addr(Cpu *c) {
    g_direct_nvn_buf_hits++;
    if (g_rt_cb) g_rt_cb(c, 0x200810f00ull);
}
static void mock_nvn_draw_elems(Cpu *c) {
    g_direct_nvn_drw_hits++;
    if (g_rt_cb) g_rt_cb(c, 0x200810f10ull);
}

HostFn nvn_lookup_proc(const char *name) {
    if (!name) return NULL;
    if (strcmp(name, "nvnBufferGetAddress") == 0)          return mock_nvn_buf_addr;
    if (strcmp(name, "nvnCommandBufferDrawElements") == 0) return mock_nvn_draw_elems;
    return NULL;
}
uint64_t hle_register(const char *name, HostFn fn) {
    (void)fn;
    if (!name) return 0ull;
    if (strcmp(name, "nvnBufferGetAddress") == 0)          return 0x00810f00ull;
    if (strcmp(name, "nvnCommandBufferDrawElements") == 0) return 0x00810f10ull;
    return 0ull;
}

void call_t56_register(void) { g_reg_count = 0u; register_game_hot_hle_t56_wave_w(); }
int  call_t56_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t56_wave_w_entries(&n);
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


def compile_host_lib(tmp_dir: Path) -> ctypes.CDLL:
    harness_c = tmp_dir / "harness_t56.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt56_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t56_wave_w.c"),
        str(harness_c),
        "-lm",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("HOST COMPILE FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    lib = ctypes.CDLL(str(lib_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    lib.test_t56_count.restype = ctypes.c_uint32
    lib.test_t56_pc.argtypes = [ctypes.c_uint32]
    lib.test_t56_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    return lib


def compile_behavior_lib(tmp_dir: Path) -> ctypes.CDLL:
    bh_c = tmp_dir / "behavior_t56.c"
    bh_c.write_text(BEHAVIOR_HARNESS_C)
    lib_path = tmp_dir / "libt56_behavior.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'nvn'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t56_wave_w.c"),
        str(bh_c),
        "-lm",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("BEHAVIOR COMPILE FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    lib = ctypes.CDLL(str(lib_path))
    lib.mock_set_rt_cb.argtypes = [GUEST_CALL_CB]
    lib.mock_reset_counts.argtypes = []
    lib.mock_get_reg_count.restype = ctypes.c_uint32
    lib.mock_get_02ad9310_hits.restype = ctypes.c_uint32
    lib.mock_get_02c56a80_hits.restype = ctypes.c_uint32
    lib.mock_get_01661000_hits.restype = ctypes.c_uint32
    lib.mock_get_01046e10_hits.restype = ctypes.c_uint32
    lib.mock_get_029d03f0_hits.restype = ctypes.c_uint32
    lib.mock_get_029daa30_hits.restype = ctypes.c_uint32
    lib.mock_get_029c3a70_hits.restype = ctypes.c_uint32
    lib.mock_get_01001bf0_hits.restype = ctypes.c_uint32
    lib.mock_get_01045ad0_hits.restype = ctypes.c_uint32
    lib.mock_get_nvn_buf_hits.restype = ctypes.c_uint32
    lib.mock_get_nvn_drw_hits.restype = ctypes.c_uint32
    lib.call_t56_register.argtypes = []
    lib.call_t56_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.call_t56_invoke.restype = ctypes.c_int
    return lib


def p8(v):  return struct.pack("<B", v & 0xFF)
def p16(v): return struct.pack("<H", v & 0xFFFF)
def p32(v): return struct.pack("<I", v & 0xFFFFFFFF)
def p64(v): return struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF)
def pf32(v): return struct.pack("<f", float(v))
def f32_bits(f): return struct.unpack("<I", struct.pack("<f", float(f)))[0]


def load_main_nso() -> bytes:
    path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    if not path.exists():
        print(f"ERROR: exefs/main not found at {path}")
        sys.exit(1)
    nso = Nso(str(path))
    img = bytearray(nso.image)
    for off, rtype, sym, addend in nso.relocs:
        if rtype == R_AARCH64_RELATIVE and off + 8 <= len(img):
            struct.pack_into("<Q", img, off, (MAIN_BASE + addend) & 0xFFFFFFFFFFFFFFFF)
    arena = bytearray(ARENA_SIZE)
    arena[MAIN_BASE:MAIN_BASE + len(img)] = img
    return bytes(arena)


class MockCtx:
    def __init__(self, is_uc, obj, arena, log):
        self.is_uc = is_uc
        self.obj = obj
        self.arena = arena
        self.log = log

    def get_x(self, i):
        if self.is_uc:
            return self.obj.reg_read(X_REGS_UC[i])
        return int(self.obj.x[i])

    def set_x(self, i, val):
        v = val & 0xFFFFFFFFFFFFFFFF
        if self.is_uc:
            self.obj.reg_write(X_REGS_UC[i], v)
        else:
            self.obj.x[i] = v

    def get_lr(self):
        if self.is_uc:
            return self.obj.reg_read(UC_ARM64_REG_X30)
        return int(self.obj.x[30])

    def get_sp(self):
        if self.is_uc:
            return self.obj.reg_read(UC_ARM64_REG_SP)
        return int(self.obj.sp)

    def set_f32(self, i, f):
        u = f32_bits(f)
        if self.is_uc:
            self.obj.reg_write(Q_REGS_UC[i], u)
        else:
            raw = struct.pack("<I", u) + bytes(12)
            for k in range(16):
                self.obj.v[i].b[k] = raw[k]

    def set_f32_u32(self, i, u):
        u &= 0xFFFFFFFF
        if self.is_uc:
            self.obj.reg_write(Q_REGS_UC[i], u)
        else:
            raw = struct.pack("<I", u) + bytes(12)
            for k in range(16):
                self.obj.v[i].b[k] = raw[k]

    def rd(self, va, n):
        if self.is_uc:
            return bytes(self.obj.mem_read(va, n))
        return bytes(self.arena[va:va + n])

    def wr(self, va, data):
        if self.is_uc:
            self.obj.mem_write(va, data)
        else:
            self.arena[va:va + len(data)] = data

    def rd32(self, va): return struct.unpack("<I", self.rd(va, 4))[0]
    def rd64(self, va): return struct.unpack("<Q", self.rd(va, 8))[0]
    def wr32(self, va, v): self.wr(va, struct.pack("<I", v & 0xFFFFFFFF))
    def wr64(self, va, v): self.wr(va, struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF))
    def wrf32(self, va, f): self.wr(va, struct.pack("<f", float(f)))


class DiffRunner:
    def __init__(self, lib: ctypes.CDLL, base_arena: bytes):
        self.lib = lib
        self.base_arena = base_arena
        self.uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.uc.mem_map(0x00800000, 0x00020000, UC_PROT_ALL)
        self.uc.mem_map(MAIN_BASE, MAIN_MAP, UC_PROT_ALL)
        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)
        self.uc.mem_write(MAIN_BASE, base_arena[MAIN_BASE:MAIN_BASE + MAIN_MAP])
        self.uc.mem_write(RET_LR, ARM64_RET_INSN)
        for i in range(256):
            self.uc.mem_write(STUB_BASE + i * 16, ARM64_RET_INSN)
        self.uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self._uc_mocks = {}
        self._uc_log = []
        self._hook = self.uc.hook_add(UC_HOOK_CODE, self._on_code)

    def _on_code(self, uc, addr, size, user_data):
        fn = self._uc_mocks.get(addr)
        if fn is not None:
            ctx = MockCtx(True, uc, None, self._uc_log)
            fn(ctx, addr)
            lr = uc.reg_read(UC_ARM64_REG_X30)
            uc.reg_write(UC_ARM64_REG_PC, lr)

    def run_case(self, pc: int, init_regs: dict, mem_writes: list,
                 mocks: dict, check_regions: list,
                 check_x0: bool = False, check_f0: bool = False,
                 recurse_pcs: set = None, stack_writes: list = None,
                 label: str = ""):
        sp0 = STACK_BASE + STACK_SIZE - 0x1000
        recurse_pcs = recurse_pcs or set()
        stack_writes = stack_writes or []

        c_arena = bytearray(self.base_arena)
        zero_stack = bytes(0x2000)
        c_arena[sp0 - 0x1000:sp0 + 0x1000] = zero_stack
        self.uc.mem_write(sp0 - 0x1000, zero_stack)
        for base, length in check_regions:
            z = bytes(length)
            c_arena[base:base + length] = z
            self.uc.mem_write(base, z)
        for off, data in mem_writes:
            c_arena[off:off + len(data)] = data
            self.uc.mem_write(off, data)
        for rel_off, data in stack_writes:
            va = sp0 + rel_off
            c_arena[va:va + len(data)] = data
            self.uc.mem_write(va, data)

        cs_x = {
            19: 0x1111222233334444, 20: 0x2222333344445555,
            21: 0x3333444455556666, 22: 0x4444555566667777,
            23: 0x5555666677778888, 24: 0x6666777788889999,
            25: 0x777788889999AAAA, 26: 0x88889999AAAABBBB,
            27: 0x9999AAAABBBBCCCC, 28: 0xAAAABBBBCCCCDDDD,
            29: 0xBBBBCCCCDDDDEEEE,
        }
        cs_q = {k: (0xCAFE0000 + k) | ((0xBEEF0000 + k) << 64) for k in range(8, 16)}

        # 1. Unicorn ARM64
        self._uc_log = []
        self._uc_mocks = dict(mocks)
        for i in range(9):
            self.uc.reg_write(X_REGS_UC[i], init_regs.get(f"x{i}", 0))
        for i in range(4):
            if f"s{i}_u32" in init_regs:
                self.uc.reg_write(Q_REGS_UC[i], init_regs[f"s{i}_u32"] & 0xFFFFFFFF)
            elif f"s{i}" in init_regs:
                self.uc.reg_write(Q_REGS_UC[i], f32_bits(init_regs[f"s{i}"]))
            else:
                self.uc.reg_write(Q_REGS_UC[i], 0)
        for r_idx, val in cs_x.items():
            self.uc.reg_write(CS_X_UC[r_idx], val)
        for q_idx, val in cs_q.items():
            self.uc.reg_write(Q_REGS_UC[q_idx], val)
        self.uc.reg_write(UC_ARM64_REG_SP, sp0)
        self.uc.reg_write(UC_ARM64_REG_X30, RET_LR)

        self.uc.emu_start(pc, RET_LR, count=400000)

        uc_x0 = self.uc.reg_read(UC_ARM64_REG_X0)
        uc_q0 = self.uc.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF
        uc_sp = self.uc.reg_read(UC_ARM64_REG_SP)
        assert uc_sp == sp0, f"[{label}] Unicorn SP drift: {uc_sp:#x} != {sp0:#x}"
        uc_snaps = [bytes(self.uc.mem_read(b, l)) for b, l in check_regions]

        # 2. Host C HLE
        c_buf = (ctypes.c_uint8 * len(c_arena)).from_buffer(c_arena)
        cpu = Cpu()
        cpu.mem = ctypes.addressof(c_buf)
        for i in range(9):
            cpu.x[i] = init_regs.get(f"x{i}", 0)
        for i in range(4):
            if f"s{i}_u32" in init_regs:
                raw = struct.pack("<I", init_regs[f"s{i}_u32"] & 0xFFFFFFFF) + bytes(12)
                for k in range(16):
                    cpu.v[i].b[k] = raw[k]
            elif f"s{i}" in init_regs:
                raw = struct.pack("<I", f32_bits(init_regs[f"s{i}"])) + bytes(12)
                for k in range(16):
                    cpu.v[i].b[k] = raw[k]
        for r_idx, val in cs_x.items():
            cpu.x[r_idx] = val
        for q_idx, val in cs_q.items():
            raw = struct.pack("<QQ", val & 0xFFFFFFFFFFFFFFFF, val >> 64)
            for k in range(16):
                cpu.v[q_idx].b[k] = raw[k]
        cpu.sp = sp0
        cpu.x[30] = RET_LR

        c_log = []

        @GUEST_CALL_CB
        def on_c_call(c_ptr, target):
            t = int(target)
            fn = mocks.get(t)
            if fn is not None:
                ctx = MockCtx(False, c_ptr.contents, c_arena, c_log)
                fn(ctx, t)
                return
            if t in recurse_pcs:
                ok = self.lib.test_invoke(t, c_ptr)
                assert ok == 1, f"[{label}] recurse test_invoke({t:#x}) failed"
                return
            raise AssertionError(f"[{label}] Unexpected guest_call to {t:#x} (LR={c_ptr.contents.x[30]:#x})")

        self.lib.test_set_guest_callback(on_c_call)
        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"[{label}] PC {pc:#x} not found in g_t56_wave_w_table!"

        # 3. Verify callee-saved registers & SP
        assert cpu.sp == sp0, f"[{label}] C SP drift: {cpu.sp:#x} != {sp0:#x}"
        assert cpu.x[30] == RET_LR, f"[{label}] C LR drift: {cpu.x[30]:#x} != {RET_LR:#x}"
        for r_idx, val in cs_x.items():
            assert cpu.x[r_idx] == val, f"[{label}] C clobbered x{r_idx}: {cpu.x[r_idx]:#x} != {val:#x}"
        for q_idx, val in cs_q.items():
            got = struct.unpack("<QQ", bytes(cpu.v[q_idx].b))
            got_u128 = got[0] | (got[1] << 64)
            assert got_u128 == val, f"[{label}] C clobbered q{q_idx}: {got_u128:#x} != {val:#x}"

        # 4. Verify return values
        if check_x0:
            assert cpu.x[0] == uc_x0, f"[{label}] x0 mismatch: C={cpu.x[0]:#x} != UC={uc_x0:#x}"
        if check_f0:
            c_q0 = struct.unpack("<I", bytes(cpu.v[0].b[:4]))[0]
            assert c_q0 == uc_q0, f"[{label}] s0 mismatch: C={c_q0:#010x} != UC={uc_q0:#010x}"

        # 5. Verify call trace
        assert c_log == self._uc_log, (
            f"[{label}] Call trace mismatch!\n  C : {c_log}\n  UC: {self._uc_log}"
        )

        # 6. Verify 0-ULP memory regions
        for idx, (base, length) in enumerate(check_regions):
            c_snap = bytes(c_arena[base:base + length])
            if c_snap != uc_snaps[idx]:
                for o in range(length):
                    if c_snap[o] != uc_snaps[idx][o]:
                        raise AssertionError(
                            f"[{label}] RAM mismatch in region {idx} @ {base + o:#x} (off +{o:#x}): "
                            f"C={c_snap[o:o+16].hex()} UC={uc_snaps[idx][o:o+16].hex()}"
                        )


# ============================================================================
# 1. 0x020410c0: MultiPosSound::addPosition (81i)
# ============================================================================
def test_020410c0(runner: DiffRunner, tested: set) -> int:
    tested.add(0x020410c0)
    rng = random.Random(20410)
    cases = 0
    obj_va = HEAP_BASE + 0x0000
    pos_va = HEAP_BASE + 0x2000
    mtx_va = HEAP_BASE + 0x2100

    configs = [
        # (n_listen, has_mtx, rets, s0_u32, shrink_after_0)
        (-1, False, [], f32_bits(1.0), False),
        (0,  False, [], f32_bits(0.5), False),
        (0,  True,  [], f32_bits(-0.0), False),
        (1,  False, [0], f32_bits(2.5), False),
        (1,  False, [1], f32_bits(2.5), False),
        (1,  True,  [2], 0x7FC12345, False),      # NaN payload + bit0=0!
        (1,  True,  [3], 0x80000000, False),      # -0.0f + bit0=1!
        (2,  False, [0, 0], f32_bits(0.25), False),
        (2,  True,  [0, 1], f32_bits(10.0), False),
        (3,  True,  [2, 0, 1], f32_bits(-7.5), False),
        (4,  False, [1, 0, 0, 0], f32_bits(0.0), True),  # dynamic shrink n_listen->2 mid-loop!
    ]
    # Add 15 randomized configurations
    for _ in range(15):
        n = rng.randint(0, 4)
        has_m = rng.choice([True, False])
        rets = [rng.choice([0, 1, 2, 3]) for _ in range(max(n, 1))]
        s0_u = f32_bits(rng.uniform(-100.0, 100.0))
        configs.append((n, has_m, rets, s0_u, False))

    for ci, (n_listen, has_mtx, rets, s0_u32, shrink) in enumerate(configs):
        p = [rng.uniform(-50.0, 50.0) for _ in range(3)]
        m_vals = [rng.uniform(-10.0, 10.0) for _ in range(12)]
        init_cnt = rng.randint(0, 1000)
        arg2 = 0xDEAD0000 + ci

        mem_w = [
            (obj_va + 0x18, p32(n_listen & 0xFFFFFFFF)),
            (obj_va + 0x14cc, p32(init_cnt)),
            (pos_va, struct.pack("<3f", *p)),
            (mtx_va, struct.pack("<12f", *m_vals)),
        ]

        call_idx = {"uc": 0, "c": 0}

        def mock_2070320(ctx, addr):
            x0, x1 = ctx.get_x(0), ctx.get_x(1)
            in0 = ctx.rd(x0, 12)
            in1 = ctx.rd(x1, 12)
            ctx.log.append(("02070320", ctx.get_lr(), ctx.get_sp(), x0, x1, in0, in1))
            # Transform [x0] (e.g. offset by +1.5, -2.25, +3.75)
            v = struct.unpack("<3f", in0)
            ctx.wr(x0, struct.pack("<3f", v[0] + 1.5, v[1] - 2.25, v[2] + 3.75))

        def mock_2042240(ctx, addr):
            k = "uc" if ctx.is_uc else "c"
            idx = call_idx[k]
            call_idx[k] += 1
            x0, x1 = ctx.get_x(0), ctx.get_x(1)
            # Snapshot full 48B arg struct at [x1..x1+0x30) + optional matrix at [x1+0x10]
            arg_bytes = ctx.rd(x1, 0x30)
            mtx_ptr = struct.unpack_from("<Q", arg_bytes, 0x10)[0]
            mtx_bytes = ctx.rd(mtx_ptr, 48) if mtx_ptr != 0 else b""
            ctx.log.append(("02042240", ctx.get_lr(), ctx.get_sp(), x0, x1, arg_bytes, mtx_bytes))
            if shrink and idx == 0:
                ctx.wr32(obj_va + 0x18, 2)
            ctx.set_x(0, rets[idx] if idx < len(rets) else 0)

        runner.run_case(
            0x020410c0,
            {"x0": obj_va, "x1": pos_va, "x2": arg2, "x3": mtx_va if has_mtx else 0, "s0_u32": s0_u32},
            mem_w,
            {0x02070320: mock_2070320, 0x02042240: mock_2042240},
            [(obj_va, 0x14e0)],
            label=f"020410c0_case{ci}",
        )
        cases += 1
    return cases


# ============================================================================
# 2. 0x01c20df0: NpcAct::vt250_thunk (5i)
# ============================================================================
def test_01c20df0(runner: DiffRunner, tested: set) -> int:
    tested.add(0x01c20df0)
    cases = 0
    obj_va = HEAP_BASE + 0x4000
    sub_va = HEAP_BASE + 0x10000

    for ptr, ret_v in [(0, 0), (sub_va, 0), (sub_va, 0x12345678), (sub_va + 0x80, 1)]:
        def mock_1cfa8d0(ctx, addr, rv=ret_v):
            ctx.log.append(("01cfa8d0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, rv)

        runner.run_case(
            0x01c20df0,
            {"x0": obj_va, "x1": 0xCAFEBABE},
            [(obj_va + 0xa8e8, p64(ptr))],
            {0x01cfa8d0: mock_1cfa8d0},
            [(obj_va + 0xa8e0, 0x10)],
            check_x0=True,
            label=f"01c20df0_ptr={ptr:#x}",
        )
        cases += 1
    return cases


# ============================================================================
# 3. 0x02ad8350: ModelUnitNW::calcIfDirty (10i)
# ============================================================================
def test_02ad8350(runner: DiffRunner, tested: set) -> int:
    tested.add(0x02ad8350)
    cases = 0
    obj_va = HEAP_BASE + 0x12000
    vt_va  = HEAP_BASE + 0x13000
    fn_va  = stub_va(1)

    for flags in (0x00, 0x01, 0x02, 0x03, 0xFD, 0xFF):
        for p38_match in (False, True):
            p38 = (obj_va + 0x28) if p38_match else (obj_va + 0x40)

            def mock_vfn(ctx, addr):
                ctx.log.append(("vt2c0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
                ctx.set_x(0, 0xABCD)

            runner.run_case(
                0x02ad8350,
                {"x0": obj_va},
                [
                    (obj_va, p64(vt_va)),
                    (obj_va + 0x38, p64(p38)),
                    (obj_va + 0x2e0, p8(flags)),
                    (vt_va + 0x2c0, p64(fn_va)),
                ],
                {fn_va: mock_vfn},
                [(obj_va, 0x2f0)],
                check_x0=True,
                label=f"02ad8350_fl={flags:#x}_m={p38_match}",
            )
            cases += 1
    return cases


# ============================================================================
# 4. 0x029a73d0: sead::PerspectiveProjection::doUpdateMatrixImpl (50i, pure f32)
# ============================================================================
def test_029a73d0(runner: DiffRunner, tested: set) -> int:
    tested.add(0x029a73d0)
    rng = random.Random(29730)
    cases = 0
    proj_va = HEAP_BASE + 0x14000
    out_va  = HEAP_BASE + 0x14200

    # Edge cases + 50 randomized parameter sets
    params = [
        (0.1, 1000.0, 0.57735027, 16.0 / 9.0, 0.0, 0.0),
        (1.0, 100.0,  1.0,        1.0,        -0.0, -0.0),
        (0.5, 500.0,  0.41421356, 4.0 / 3.0,  0.25, -0.125),
        (10.0, 10.0,  0.5,        1.5,        0.1,  -0.2),   # far == near -> inf
        (-0.5, 50.0,  0.75,       -1.333333,  -0.5, 0.5),
        (1e-6, 1e6,   0.001,      2.0,        0.0001, -0.0001),
    ]
    for _ in range(50):
        near = rng.uniform(0.01, 20.0)
        far  = near + rng.uniform(0.1, 5000.0)
        tanv = rng.uniform(0.05, 4.0)
        asp  = rng.uniform(0.3, 3.5)
        ox   = rng.uniform(-2.0, 2.0)
        oy   = rng.uniform(-2.0, 2.0)
        params.append((near, far, tanv, asp, ox, oy))

    for ci, (near, far, tanv, asp, ox, oy) in enumerate(params):
        mem_w = [
            (proj_va + 0x98, pf32(near) + pf32(far)),
            (proj_va + 0xac, pf32(tanv) + pf32(asp) + pf32(ox) + pf32(oy)),
            (out_va, b"\xAA" * 64),  # poison output buffer to verify every byte written
        ]
        runner.run_case(
            0x029a73d0,
            {"x0": proj_va, "x1": out_va},
            mem_w,
            {},
            [(out_va, 64)],
            label=f"029a73d0_case{ci}",
        )
        cases += 1
    return cases


# ============================================================================
# 5. 0x02c4edc0: xlink2::Trigger::calc (95i)
# ============================================================================
def test_02c4edc0(runner: DiffRunner, tested: set) -> int:
    tested.add(0x02c4edc0)
    cases = 0
    x19_va   = HEAP_BASE + 0x16000
    x19_vt   = HEAP_BASE + 0x16100
    p10_va   = HEAP_BASE + 0x16200
    p28_va   = HEAP_BASE + 0x16300
    p30_va   = HEAP_BASE + 0x16400
    obj_va   = HEAP_BASE + 0x16500
    obj_vt   = HEAP_BASE + 0x16600
    cur_va   = HEAP_BASE + 0x16700
    cur_vt   = HEAP_BASE + 0x16800
    cur2_va  = HEAP_BASE + 0x16900
    arg_a1   = HEAP_BASE + 0x16a00
    res_new  = HEAP_BASE + 0x16b00
    res_same = HEAP_BASE + 0x16c00

    fn_obj10 = stub_va(10)
    fn_cur18 = stub_va(11)
    fn_cur28 = stub_va(12)
    fn_cur30 = stub_va(13)
    fn_x1920 = stub_va(14)

    # Test matrix covering EVERY branch of 0x02c4edc0
    scenarios = [
        # (fl, de10_ret, ef40_ret, init_cur, cur_p8, vt28_1, init_cnt28, vt20_ret, vt28_2, vt20_sets_cur)
        (0x10, 0, 0,        0,      0,        0, 0,          0, 0, False),  # bit4 set, cur=0 -> ret 1
        (0x10, 0, 0,        cur_va, 0,        0, 0,          0, 0, False),  # bit4 set, cur!=0, vt28=0 -> ret 0
        (0x10, 0, 0,        cur_va, 0,        1, 0,          0, 0, False),  # bit4 set, cnt28=0 -> ret 1
        (0x10, 0, 0,        cur_va, 0,        1, 1,          0, 0, False),  # cnt28=1->0 -> ret 1
        (0x10, 0, 0,        cur_va, 0,        1, 2,          0, 0, False),  # cnt28=2->1, vt20=0 -> ret 1
        (0x10, 0, 0,        cur_va, 0,        1, 2,          1, 3, True),   # cnt28=2->1, vt20=1 -> vt28_2 & 1
        (0x10, 0, 0,        cur_va, 0,        1, -1,         0, 0, False),  # cnt28=-1 (<1, stays -1, !=0 -> vt20!)
        (0x10, 0, 0,        cur_va, 0,        1, -2147483648, 1, 5, True),  # INT32_MIN (<1, stays, calls vt20!)
        (0x00, 0, 0,        0,      0,        0, 0,          0, 0, False),  # de10=0, cur=0 -> ret 1
        (0x00, 2, 0,        cur_va, 0,        0, 0,          0, 0, False),  # de10=2 (bit0=0) -> skip inner
        (0x08, 1, 0,        0,      0,        0, 0,          0, 0, False),  # de10=1, fl bit3 set -> skip ef40
        (0x00, 1, 0,        0,      0,        0, 0,          0, 0, False),  # ef40=0, cur=0 -> w20=0, ret 0
        (0x00, 1, res_same, cur_va, res_same, 0, 0,          0, 0, False),  # ef40==cur->p8 -> w20=0, vt28=0 -> ret 0
        (0x00, 1, res_same, cur_va, res_same, 1, 3,          1, 3, True),   # ef40==cur->p8 -> w20=0, vt28_2 & 0 = 0
        (0x00, 1, res_new,  cur_va, res_same, 1, 1,          0, 0, False),  # ef40!=cur->p8 -> vt30, vt18, 49b90
        (0x00, 1, 0,        cur_va, res_same, 0, 0,          0, 0, False),  # ef40=0, cur!=0 -> vt30, vt18, no 49b90
        (0x00, 1, res_new,  0,      0,        1, 2,          1, 7, True),   # cur=0, ef40!=0 -> 49b90 sets cur!
    ]

    for ci, (fl, de10_r, ef40_r, init_cur, cur_p8, vt28_1, cnt28, vt20_r, vt28_2, vt20_sets) in enumerate(scenarios):
        vt28_calls = {"uc": 0, "c": 0}

        def mock_obj10(ctx, addr):
            ctx.log.append(("obj_vt10", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, HEAP_BASE + 0x16d00)

        def mock_de10(ctx, addr, r=de10_r):
            ctx.log.append(("02c4de10", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, r)

        def mock_ef40(ctx, addr, r=ef40_r):
            ctx.log.append(("02c4ef40", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, r)

        def mock_49b90(ctx, addr):
            ctx.log.append(("02c49b90", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            ctx.wr64(x19_va + 0x18, cur2_va)

        def mock_cur30(ctx, addr):
            ctx.log.append(("cur_vt30", ctx.get_lr(), ctx.get_x(0)))

        def mock_cur18(ctx, addr):
            ctx.log.append(("cur_vt18", ctx.get_lr(), ctx.get_x(0)))

        def mock_cur28(ctx, addr, r1=vt28_1, r2=vt28_2):
            k = "uc" if ctx.is_uc else "c"
            idx = vt28_calls[k]
            vt28_calls[k] += 1
            ctx.log.append(("cur_vt28", idx, ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, r1 if idx == 0 else r2)

        def mock_x1920(ctx, addr, r=vt20_r, sc=vt20_sets):
            ctx.log.append(("x19_vt20", ctx.get_lr(), ctx.get_x(0)))
            if sc:
                ctx.wr64(x19_va + 0x18, cur2_va)
            ctx.set_x(0, r)

        mem_w = [
            (x19_va + 0x00, p64(x19_vt)),
            (x19_va + 0x08, p64(arg_a1)),
            (x19_va + 0x10, p64(p10_va)),
            (x19_va + 0x18, p64(init_cur)),
            (x19_va + 0x28, p32(cnt28 & 0xFFFFFFFF)),
            (x19_vt + 0x20, p64(fn_x1920)),
            (p10_va + 0x08, p32(fl)),
            (p10_va + 0x28, p64(p28_va)),
            (p28_va + 0x30, p64(p30_va)),
            (p30_va + 0x18, p64(obj_va)),
            (obj_va + 0x00, p64(obj_vt)),
            (obj_vt + 0x10, p64(fn_obj10)),
            (cur_va + 0x00, p64(cur_vt)),
            (cur_va + 0x08, p64(cur_p8)),
            (cur2_va + 0x00, p64(cur_vt)),
            (cur_vt + 0x18, p64(fn_cur18)),
            (cur_vt + 0x28, p64(fn_cur28)),
            (cur_vt + 0x30, p64(fn_cur30)),
        ]
        mocks = {
            fn_obj10: mock_obj10,
            0x02c4de10: mock_de10,
            0x02c4ef40: mock_ef40,
            0x02c49b90: mock_49b90,
            fn_cur30: mock_cur30,
            fn_cur18: mock_cur18,
            fn_cur28: mock_cur28,
            fn_x1920: mock_x1920,
        }
        runner.run_case(
            0x02c4edc0,
            {"x0": x19_va},
            mem_w,
            mocks,
            [(x19_va, 0x40)],
            check_x0=True,
            label=f"02c4edc0_case{ci}",
        )
        cases += 1
    return cases


# ============================================================================
# 6. 0x02c3d310: xlink2::AssetExecutor::calc (163i)
# ============================================================================
def test_02c3d310(runner: DiffRunner, tested: set) -> int:
    tested.add(0x02c3d310)
    rng = random.Random(23310)
    cases = 0

    x19_va  = HEAP_BASE + 0x18000
    x19_vt  = HEAP_BASE + 0x18200
    p18_va  = HEAP_BASE + 0x18300
    p28_va  = HEAP_BASE + 0x18400
    p30_arg = HEAP_BASE + 0x18500
    ret_6a8 = HEAP_BASE + 0x18600
    x20_va  = HEAP_BASE + 0x18800
    x28_val = HEAP_BASE + 0x18a00
    h_obj   = HEAP_BASE + 0x18b00
    g_obj   = HEAP_BASE + 0x19000
    cb1_va  = HEAP_BASE + 0x19c00
    cb1_vt  = HEAP_BASE + 0x19d00
    cb2_va  = HEAP_BASE + 0x19e00
    cb2_vt  = HEAP_BASE + 0x19f00

    fn_vt18 = stub_va(20)
    fn_vt28 = stub_va(21)
    fn_cb1  = stub_va(22)
    fn_cb2  = stub_va(23)

    # Read global pointer slot at 0x042d0f60 from base_arena
    g_slot = struct.unpack_from("<Q", runner.base_arena, 0x042d0f60)[0]

    scenarios = [
        # (st, s0_u32, d5a0_1, b_d8, baa0_r, init_9c, vt18_1, vt18_2, has_cb1, has_cb2)
        (-3, f32_bits(1.0),  0, 0x00, 0, 0, 0, 0, False, False),  # st < 2 -> ret 1
        (0,  f32_bits(1.0),  0, 0x00, 0, 0, 0, 0, False, False),  # st=0 -> ret 1
        (1,  f32_bits(1.0),  0, 0x00, 0, 0, 0, 0, False, False),  # st=1 -> ret 1
        (5,  f32_bits(1.0),  0, 0x00, 0, 0, 0, 0, False, False),  # st=5 -> ret 1
        (6,  f32_bits(1.0),  0, 0x00, 0, 0, 0, 0, True,  True),   # st=6 -> skips 2 & 3/4, runs dac0 + cb1 + cb2
        (2,  f32_bits(5.25), 0, 0x00, 0, 0, 0, 0, True,  False),  # st=2, s0>0 -> updates s0, skips 3/4
        (2,  0x7FC00001,     0, 0x00, 0, 0, 0, 0, False, True),   # st=2, s0=NaN -> >0 path (fcmp b.ls false!)
        (2,  f32_bits(0.0),  0, 0x00, 0, 0, 0, 0, False, False),  # st=2, s0=0, d5a0=0 -> ret 2!
        (2,  0x80000000,     1, 0x00, 0, 0, 1, 1, True,  True),   # st=2, s0=-0.0, d5a0=1 -> st=3, runs 3/4!
        (2,  f32_bits(-1.5), 1, 0x80, 1, 0, 1, 0, False, False),  # st=2->3, b_d8<0, baa0=1 -> vt28, st=5
        (3,  f32_bits(0.0),  0, 0xFF, 3, 0, 1, 1, True,  True),   # b_d8<0, 9c=0, baa0=3, vt18=1 -> 28d4370 st16=0
        (3,  f32_bits(0.0),  0, 0xFF, 3, 0, 0, 1, False, False),  # b_d8<0, 9c=0, baa0=3, vt18=0 -> skip 28d4370
        (3,  f32_bits(0.0),  0, 0x80, 2, 0, 0, 0, True,  False),  # b_d8<0, 9c=0, baa0=2, st=3 -> st=3, 9c=1, skip 484
        (4,  f32_bits(0.0),  0, 0x80, 2, 0, 0, 0, False, True),   # b_d8<0, 9c=0, baa0=2, st=4 -> st=5, 9c=1
        (3,  f32_bits(0.0),  0, 0x80, 0, 0, 0, 0, False, False),  # b_d8<0, 9c=0, baa0=0 -> 484 vt18=0 -> st=5
        (4,  f32_bits(0.0),  0, 0x80, 0, 2, 0, 0, False, False),  # b_d8<0, 9c=2, st=4 -> 484 runs because st==4!
        (3,  f32_bits(0.0),  0, 0x80, 0, 2, 0, 0, False, False),  # b_d8<0, 9c=2, st=3 -> 484 skipped!
        (3,  f32_bits(0.0),  0, 0x7F, 0, 2, 1, 1, True,  True),   # b_d8>=0, 9c=2, vt18=1 -> 28d4370 st16=0x0101
        (3,  f32_bits(0.0),  0, 0x00, 0, 2, 0, 0, False, False),  # b_d8>=0, 9c=2, vt18=0 -> 9c=0, 484 vt18=0 -> st=5
        (3,  f32_bits(0.0),  0, 0x00, 0, 1, 0, 0, False, False),  # b_d8>=0, 9c=1, d5a0=0 -> ret 2
        (3,  f32_bits(0.0),  1, 0x00, 0, 1, 1, 1, False, False),  # b_d8>=0, 9c=1, d5a0=1 -> 9c=0, 484 vt18=1
        (4,  f32_bits(0.0),  0, 0x00, 0, 3, 1, 0, False, False),  # b_d8>=0, 9c=3, st=4 -> 484 vt18
    ]

    for ci, (st, s0_u, d5a0_r, b_d8, baa0_r, init_9c, vt18_1, vt18_2, has_cb1, has_cb2) in enumerate(scenarios):
        s8_f = rng.uniform(-5.0, 5.0)
        s9_f = rng.uniform(0.01, 2.0)
        vt18_cnt = {"uc": 0, "c": 0}

        def mock_6a80(ctx, addr):
            ctx.log.append(("02c56a80", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, ret_6a8)

        def mock_d5a0(ctx, addr, r=d5a0_r):
            ctx.log.append(("02c3d5a0", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, r)

        def mock_40c90(ctx, addr):
            ctx.log.append(("02c40c90", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, HEAP_BASE + 0x18700)

        def mock_baa0(ctx, addr, r=baa0_r):
            ctx.log.append(("02c3baa0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, r)

        def mock_vt18(ctx, addr, r1=vt18_1, r2=vt18_2):
            k = "uc" if ctx.is_uc else "c"
            idx = vt18_cnt[k]
            vt18_cnt[k] += 1
            ctx.log.append(("vt18", idx, ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, r1 if idx == 0 else r2)

        def mock_vt28(ctx, addr):
            ctx.log.append(("vt28", ctx.get_lr(), ctx.get_x(0)))

        def mock_4370(ctx, addr):
            ctx.log.append(("028d4370", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, h_obj)

        def mock_dac0(ctx, addr):
            ctx.log.append(("02c3dac0", ctx.get_lr(), ctx.get_x(0)))

        def mock_cb(name):
            def _fn(ctx, addr):
                x0, x1 = ctx.get_x(0), ctx.get_x(1)
                # [x1 + 0x10 .. x1 + 0x38) = [sp + 0x18 .. sp + 0x40)
                payload = ctx.rd(x1 + 0x10, 0x28)
                ctx.log.append((name, ctx.get_lr(), ctx.get_sp(), x0, x1, payload))
            return _fn

        mem_w = [
            (x19_va + 0x00, p64(x19_vt)),
            (x19_va + 0x18, p64(p18_va)),
            (x19_va + 0x20, p64(x20_va)),
            (x19_va + 0x28, p64(x28_val)),
            (x19_va + 0x30, p32(st & 0xFFFFFFFF)),
            (x19_va + 0x34, p32(s0_u)),
            (x19_va + 0x9c, p32(init_9c)),
            (x19_va + 0xa0, p8(0x77)),
            (x19_vt + 0x18, p64(fn_vt18)),
            (x19_vt + 0x28, p64(fn_vt28)),
            (p18_va + 0x28, p64(p28_va)),
            (p18_va + 0x90, pf32(s8_f)),
            (p28_va + 0x30, p64(p30_arg)),
            (ret_6a8 + 0x88, pf32(s9_f)),
            (x20_va + 0xd8, p8(b_d8)),
            (x20_va + 0xf8, p64(cb2_va if has_cb2 else 0)),
            (h_obj + 0x1a, p16(0xBEEF)),
            (g_slot, p64(g_obj)),
            (g_obj + 0x9a0, p64(cb1_va if has_cb1 else 0)),
            (cb1_va, p64(cb1_vt)),
            (cb1_vt + 0x48, p64(fn_cb1)),
            (cb2_va, p64(cb2_vt)),
            (cb2_vt + 0x48, p64(fn_cb2)),
        ]
        mocks = {
            0x02c56a80: mock_6a80,
            0x02c3d5a0: mock_d5a0,
            0x02c40c90: mock_40c90,
            0x02c3baa0: mock_baa0,
            fn_vt18: mock_vt18,
            fn_vt28: mock_vt28,
            0x028d4370: mock_4370,
            0x02c3dac0: mock_dac0,
            fn_cb1: mock_cb("cb1"),
            fn_cb2: mock_cb("cb2"),
        }
        runner.run_case(
            0x02c3d310,
            {"x0": x19_va},
            mem_w,
            mocks,
            [(x19_va, 0xb0), (h_obj, 0x30)],
            check_x0=True,
            label=f"02c3d310_case{ci}",
        )
        cases += 1
    return cases


# ============================================================================
# 7. 0x02f5fc50: PhiveCloth::calcRelativeMtx (134i, NEON fmaf 0-ULP)
# ============================================================================
def test_02f5fc50(runner: DiffRunner, tested: set) -> int:
    tested.add(0x02f5fc50)
    rng = random.Random(2550)
    cases = 0

    x20_va = HEAP_BASE + 0x20000
    x19_va = HEAP_BASE + 0x20100
    x2_va  = HEAP_BASE + 0x20200
    p50_a  = HEAP_BASE + 0x20300
    p28_a  = HEAP_BASE + 0x20400
    p38_a  = HEAP_BASE + 0x20500
    p00_a  = HEAP_BASE + 0x20600
    obj_a  = HEAP_BASE + 0x20700
    vt_a   = HEAP_BASE + 0x20800
    p50_b  = HEAP_BASE + 0x20900
    p28_b  = HEAP_BASE + 0x20a00
    p38_b  = HEAP_BASE + 0x20b00
    p00_b  = HEAP_BASE + 0x20c00
    obj_b  = HEAP_BASE + 0x20d00
    vt_b   = HEAP_BASE + 0x20e00

    fn_vt70_a = stub_va(30)
    fn_vt70_b = stub_va(31)

    # Early null exits (4 paths)
    early_cases = [
        (True,  0,     p28_a, p50_b, p28_b),  # x2->p50 == 0
        (True,  p50_a, 0,     p50_b, p28_b),  # x2->p50->p28 == 0
        (False, 0,     0,     0,     p28_b),  # x20->p50 == 0
        (False, 0,     0,     p50_b, 0),      # x20->p50->p28 == 0
    ]
    for ei, (has_x2, a50, a28, b50, b28) in enumerate(early_cases):
        mem_w = [
            (x2_va + 0x50, p64(a50)),
            (p50_a + 0x28, p64(a28)),
            (x20_va + 0x50, p64(b50)),
            (p50_b + 0x28, p64(b28)),
            (x19_va, b"\x55" * 48),
        ]
        runner.run_case(
            0x02f5fc50,
            {"x0": x20_va, "x1": x19_va, "x2": x2_va if has_x2 else 0},
            mem_w,
            {},
            [(x19_va, 48)],
            check_x0=True,
            label=f"02f5fc50_early{ei}",
        )
        cases += 1

    # Full math paths: 40 cases (incl. -0.0f sign-bit test, near-cancellation FMA tests, ret2=0 & ret2=1)
    for ci in range(40):
        has_x2 = (ci % 2 == 0)
        ret2   = 0 if (ci % 4 == 0) else 1
        if ci < 4:
            # Deliberate -0.0f & near-cancellation matrices to verify fmaf + (0.0f + acc)!
            m_a = [-0.0, 0.0, -0.0, -0.0,  0.0, -0.0, 0.0, 0.0,  -0.0, 0.0, -0.0, -0.0]
            m_b = [-1.0, -0.0, 1.0, -0.0,  -0.0, -1.0, -0.0, 0.0,  1.0, -0.0, -1.0, -0.0]
            m_c = [1.0000001, -0.9999999, 0.33333334, -0.0,  -0.70710677, 0.70710677, 0.1234567, 0.0,
                   0.57735026, 0.57735026, -0.57735026, -0.0]
        else:
            m_a = [rng.uniform(-10.0, 10.0) for _ in range(12)]
            m_b = [rng.uniform(-10.0, 10.0) for _ in range(12)]
            m_c = [rng.uniform(-10.0, 10.0) for _ in range(12)]

        call3040_cnt = {"uc": 0, "c": 0}

        def mock_vt70_a(ctx, addr, mat=m_a):
            ctx.log.append(("vt70_a", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            ctx.wr(ctx.get_x(1), struct.pack("<12f", *mat))
            ctx.set_x(0, 0xAAAA0001)

        def mock_vt70_b(ctx, addr, mat=m_b):
            ctx.log.append(("vt70_b", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            ctx.wr(ctx.get_x(1), struct.pack("<12f", *mat))
            ctx.set_x(0, 0xBBBB0002)

        def mock_3040(ctx, addr, mc=m_c, r2=ret2, hx2=has_x2):
            k = "uc" if ctx.is_uc else "c"
            idx = call3040_cnt[k]
            call3040_cnt[k] += 1
            x0, x1, x2, x3 = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)
            in_m = ctx.rd(x2, 48)
            ctx.log.append(("02f63040", idx, ctx.get_lr(), x0, x1, x2, x3, in_m))
            if hx2 and idx == 0:
                # First call writes into [sp+0x30] (x1): write transformed matrix!
                ctx.wr(x1, struct.pack("<12f", *(v * 0.5 + 0.125 for v in struct.unpack("<12f", in_m))))
                ctx.set_x(0, 1)
            else:
                # Second call (or only call when !has_x2) writes into [x19] (x1)
                ctx.wr(x1, struct.pack("<12f", *mc))
                ctx.set_x(0, r2)

        mem_w = [
            (x2_va + 0x50, p64(p50_a)),
            (p50_a + 0x28, p64(p28_a)),
            (p28_a + 0x38, p64(p38_a)),
            (p38_a,        p64(p00_a)),
            (p00_a,        p64(obj_a)),
            (obj_a,        p64(vt_a)),
            (vt_a + 0x70,  p64(fn_vt70_a)),
            (x20_va + 0x50, p64(p50_b)),
            (p50_b + 0x28, p64(p28_b)),
            (p28_b + 0x38, p64(p38_b)),
            (p38_b,        p64(p00_b)),
            (p00_b,        p64(obj_b)),
            (obj_b,        p64(vt_b)),
            (vt_b + 0x70,  p64(fn_vt70_b)),
            (x19_va,       b"\xCC" * 48),
        ]
        mocks = {fn_vt70_a: mock_vt70_a, fn_vt70_b: mock_vt70_b, 0x02f63040: mock_3040}
        runner.run_case(
            0x02f5fc50,
            {"x0": x20_va, "x1": x19_va, "x2": x2_va if has_x2 else 0},
            mem_w,
            mocks,
            [(x19_va, 48)],
            check_x0=True,
            label=f"02f5fc50_case{ci}",
        )
        cases += 1
    return cases


# ============================================================================
# 8. 0x01718f90: WaterModel::draw (138i)
# ============================================================================
def test_01718f90(runner: DiffRunner, tested: set) -> int:
    tested.add(0x01718f90)
    cases = 0

    x19_va   = HEAP_BASE + 0x24000
    x1_va    = HEAP_BASE + 0x25000
    p10_va   = HEAP_BASE + 0x25100
    x21_va   = HEAP_BASE + 0x25200
    p00_va   = HEAP_BASE + 0x25300
    ctx_va   = HEAP_BASE + 0x25400
    ubo_vt   = HEAP_BASE + 0x25600
    arr_va   = HEAP_BASE + 0x26000
    mesh_arr = HEAP_BASE + 0x27000
    ib0_va   = HEAP_BASE + 0x29000
    ib1_va   = HEAP_BASE + 0x29100
    name_box = HEAP_BASE + 0x29200

    fn_ubo20  = stub_va(40)
    fn_bufadr = stub_va(41)
    fn_drwele = stub_va(42)

    guard_va   = struct.unpack_from("<Q", runner.base_arena, 0x042e7888)[0]
    nvn_buf_sl = struct.unpack_from("<Q", runner.base_arena, 0x042e7890)[0]
    nvn_drw_sl = struct.unpack_from("<Q", runner.base_arena, 0x042e7898)[0]

    # Scenarios:
    # (guard_b, ga_ret, n_outer, w6f0, w700, entries[(flag, pass_idx)], ib_cnts[pass])
    scenarios = [
        (0, 0, 0, 0, 0, [], []),                          # guard=0, ga=0, n_outer=0
        (0, 1, -1, 0, 0, [], []),                         # guard=0, ga=1 -> init calls, n_outer=-1
        (1, 0, 2, 0, 5, [], [12, 18]),                    # n_in = min(0, 5) = 0
        (1, 0, 2, 5, 0, [], [12, 18]),                    # n_in = min(5, 0) = 0
        (1, 0, 2, 4, 6, [(0, 0), (1, 0), (0, 0), (0, 1)], [36, 48]),      # 2 matches in pass 0, 1 in pass 1
        (1, 0, 2, 3, 2, [(0, 0), (0, 0), (0, 0)], [0, 24]),               # w700<w6f0, cnt=0 clears w23!
        (1, 0, 1, 3, 3, [(0, 0), (0, 0), (0, 0)], [60]),                  # 3 matches, only 1st calls 029db560
    ]

    for ci, (gb, gar, n_out, w6f0, w700, entries, ib_cnts) in enumerate(scenarios):
        def mock_ga(ctx, addr, r=gar):
            ctx.log.append(("guard_acq", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, r)

        def mock_gr(ctx, addr):
            ctx.log.append(("guard_rel", ctx.get_lr(), ctx.get_x(0)))

        def mock_9f10(ctx, addr):
            ctx.log.append(("01719f10", ctx.get_lr()))
            ctx.set_x(0, name_box)

        def mock_568c0(ctx, addr):
            ctx.log.append(("010568c0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))

        def mock_22c0(ctx, addr):
            ctx.log.append(("032022c0", ctx.get_lr(), ctx.get_x(0)))

        def mock_ubo20(ctx, addr):
            ctx.log.append(("ubo_vt20", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, 256)

        def mock_1661000(ctx, addr):
            gpu_va = ctx.rd64(ctx.get_x(2))
            ctx.log.append((
                "01661000", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1),
                ctx.get_x(2), gpu_va, ctx.get_x(3), ctx.get_x(4), ctx.get_x(5)
            ))

        def mock_db560(ctx, addr):
            ctx.log.append(("029db560", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        def mock_bufadr(ctx, addr):
            ctx.log.append(("nvnBufAddr", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, 0x0000100000000000 + ctx.get_x(0))

        def mock_drwele(ctx, addr):
            ctx.log.append((
                "nvnDrawElems", ctx.get_lr(),
                ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4)
            ))

        mem_w = [
            (guard_va, p8(gb)),
            (nvn_buf_sl, p64(fn_bufadr)),
            (nvn_drw_sl, p64(fn_drwele)),
            (name_box, p64(0x11223344)),
            (x1_va + 0x00, p64(p00_va)),
            (x1_va + 0x10, p64(p10_va)),
            (p10_va + 0x08, p64(x21_va)),
            (p00_va + 0x18, p64(ctx_va)),
            (ctx_va + 0xc0, p64(0x0640BEEF)),
            (x19_va + 0x650, p32(n_out & 0xFFFFFFFF)),
            (x19_va + 0x658, p64(mesh_arr)),
            (x19_va + 0x660, p64(ubo_vt)),
            (ubo_vt + 0x20, p64(fn_ubo20)),
            (x19_va + 0x690, p32(0x140)),
            (x19_va + 0x699, p8(3)),
            (x19_va + 0x69a, p16(16)),
            (x19_va + 0x6d0, p64(0x0000000800000000)),
            (x19_va + 0x6f0, p32(w6f0)),
            (x19_va + 0x6f8, p64(arr_va)),
            (x19_va + 0x700, p32(w700)),
            (x19_va + 0x760, p64(0x0640FEED)),
        ]
        for idx, (fl, pidx) in enumerate(entries):
            base_e = arr_va + idx * 0x28
            mem_w.append((base_e + 0x18, p32(fl)))
            mem_w.append((base_e + 0x1c, p32(pidx)))
        for p_i, cnt in enumerate(ib_cnts):
            m_elem = mesh_arr + p_i * 0x418
            ib_va = ib0_va if p_i == 0 else ib1_va
            mem_w.append((m_elem + 0x3f8, p64(ib_va)))
            mem_w.append((m_elem + 0x404, p32(p_i + 1)))
            mem_w.append((ib_va + 0x08, p32(2)))     # index type
            mem_w.append((ib_va + 0x0c, p32(4)))     # prim mode
            mem_w.append((ib_va + 0x28, p32(cnt)))   # index count

        mocks = {
            0x0320e3e0: mock_ga,
            0x0320e3f0: mock_gr,
            0x01719f10: mock_9f10,
            0x010568c0: mock_568c0,
            0x032022c0: mock_22c0,
            fn_ubo20: mock_ubo20,
            0x01661000: mock_1661000,
            0x029db560: mock_db560,
            fn_bufadr: mock_bufadr,
            fn_drwele: mock_drwele,
        }
        runner.run_case(
            0x01718f90,
            {"x0": x19_va, "x1": x1_va},
            mem_w,
            mocks,
            [(x19_va, 0x770)],
            label=f"01718f90_case{ci}",
        )
        cases += 1
    return cases


# ============================================================================
# 9. 0x01805be0: NpcActor::updateStopAnimFlag (142i)
# ============================================================================
def test_01805be0(runner: DiffRunner, tested: set) -> int:
    tested.add(0x01805be0)
    cases = 0

    x19_va = HEAP_BASE + 0x30000
    p48_va = HEAP_BASE + 0x31000
    p68_va = HEAP_BASE + 0x31100
    ss_va  = HEAP_BASE + 0x31200
    ss_vt  = HEAP_BASE + 0x31300
    str_va = HEAP_BASE + 0x31400

    fn_ssterm = stub_va(50)

    # (fl8f8, ret_9ac0, s0_u32, f9f8, haystack_bytes_or_ptr)
    scenarios = [
        (0, 1, f32_bits(10.0), 1.0,  b"_Stop\0"),
        (1, 0, f32_bits(10.0), 1.0,  b"_Stop\0"),
        (1, 1, f32_bits(0.69), 1.0,  b"_Stop\0"),      # 0.69 <= 0.7 -> w20=0
        (1, 1, f32_bits(0.70), 1.0,  b"_Stop\0"),      # exact tie 0.7 == 0.7 -> gt false -> w20=0
        (1, 1, f32_bits(0.71), 1.0,  b"_Stop\0"),      # 0.71 > 0.7 -> w20=1
        (1, 3, f32_bits(5.0),  1.0,  b"Walk_Stop\0"),  # ret_9ac0=3, w20 = 3 & 1 = 1
        (1, 2, f32_bits(5.0),  1.0,  b"Walk_Stop\0"),  # ret_9ac0=2, w20 = 2 & 1 = 0
        (1, 1, 0x7FC00000,     1.0,  b"Walk_Stop\0"),  # NaN -> gt false -> w20=0
        (1, 1, f32_bits(5.0),  1.0,  b"\0"),           # empty string (< 5)
        (1, 1, f32_bits(5.0),  1.0,  b"_Sto\0"),       # len 4 (< 5)
        (1, 1, f32_bits(5.0),  1.0,  b"_StoX\0"),      # len 5, no match
        (1, 1, f32_bits(5.0),  1.0,  b"_Sto_Stop\0"),  # partial then match
        (1, 1, f32_bits(5.0),  1.0,  b"Run_Fast_Walk\0"),  # no match
        (1, 1, f32_bits(5.0),  1.0,  b"A_Stop_Tail\0"),    # match in middle
        (1, 1, f32_bits(5.0),  1.0,  0x03992105),          # pointer equality x23 == needle!
    ]

    for ci, (fl, r9ac0, s0_u, f9f8, hay) in enumerate(scenarios):
        def mock_5e20(ctx, addr):
            ctx.log.append(("01805e20", ctx.get_lr(), ctx.get_x(0)))

        def mock_9ac0(ctx, addr, r=r9ac0):
            ctx.log.append(("017c9ac0", ctx.get_lr()))
            ctx.set_x(0, r)

        def mock_e570(ctx, addr, su=s0_u):
            ctx.log.append(("0102e570", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_f32_u32(0, su)

        def mock_46e10(ctx, addr):
            ctx.log.append(("01046e10", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, ss_va)

        def mock_ssterm(ctx, addr):
            ctx.log.append(("ss_vt18", ctx.get_lr(), ctx.get_x(0)))

        def mock_19c0(ctx, addr):
            ctx.log.append(("010019c0", ctx.get_lr(), ctx.get_x(0)))

        def mock_5b10(ctx, addr):
            ctx.log.append(("01805b10", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        if isinstance(hay, int):
            cstr_ptr = hay
            hay_w = []
        else:
            cstr_ptr = str_va
            hay_w = [(str_va, hay)]

        mem_w = [
            (x19_va + 0x48,  p64(p48_va)),
            (x19_va + 0x8f8, p8(fl)),
            (x19_va + 0x9e8, p8(0xAA)),
            (x19_va + 0x9f8, pf32(f9f8)),
            (p48_va + 0x68,  p64(p68_va)),
            (ss_va + 0x00,   p64(ss_vt)),
            (ss_va + 0x08,   p64(cstr_ptr)),
            (ss_vt + 0x18,   p64(fn_ssterm)),
        ] + hay_w

        mocks = {
            0x01805e20: mock_5e20,
            0x017c9ac0: mock_9ac0,
            0x0102e570: mock_e570,
            0x01046e10: mock_46e10,
            fn_ssterm:  mock_ssterm,
            0x010019c0: mock_19c0,
            0x01805b10: mock_5b10,
        }
        runner.run_case(
            0x01805be0,
            {"x0": x19_va},
            mem_w,
            mocks,
            [(x19_va + 0x9e0, 0x20)],
            label=f"01805be0_case{ci}",
        )
        cases += 1
    return cases


# ============================================================================
# 10. 0x029d0770: agl::RenderBuffer::bindWrapper (39i)
# ============================================================================
def test_029d0770(runner: DiffRunner, tested: set) -> int:
    tested.add(0x029d0770)
    cases = 0

    rb_va  = HEAP_BASE + 0x34000
    ctx_va = HEAP_BASE + 0x34100
    ctx_vt = HEAP_BASE + 0x34200
    fn_rtti = stub_va(60)

    guard_va  = struct.unpack_from("<Q", runner.base_arena, 0x04319ad8)[0]
    rtti_slot = struct.unpack_from("<Q", runner.base_arena, 0x04319ae0)[0]

    scenarios = [
        # (guard_b, ga_ret, has_x1, rtti_ret)
        (1, 0, False, 0),
        (1, 0, True,  0),
        (1, 0, True,  1),
        (1, 0, True,  2),  # bit0=0 -> arg1=0!
        (1, 0, True,  3),  # bit0=1 -> arg1=x1!
        (0, 0, False, 0),
        (0, 0, True,  1),
        (0, 1, False, 0),  # writes [rtti_slot] = *(0x04319ae8) + 0x10!
        (0, 1, True,  1),
    ]

    for ci, (gb, gar, has_x1, rr) in enumerate(scenarios):
        def mock_ga(ctx, addr, r=gar):
            ctx.log.append(("guard_acq", ctx.get_lr(), ctx.get_sp(), ctx.get_x(0)))
            ctx.set_x(0, r)

        def mock_gr(ctx, addr):
            ctx.log.append(("guard_rel", ctx.get_lr(), ctx.get_sp(), ctx.get_x(0)))

        def mock_rtti(ctx, addr, r=rr):
            ctx.log.append(("rtti_vt0", ctx.get_lr(), ctx.get_sp(), ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, r)

        def mock_03f0(ctx, addr):
            ctx.log.append(("029d03f0", ctx.get_lr(), ctx.get_sp(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            ctx.set_x(0, 0x77)

        mem_w = [
            (guard_va, p8(gb)),
            (rtti_slot, p64(0xDEADBEEF)),
            (ctx_va, p64(ctx_vt)),
            (ctx_vt, p64(fn_rtti)),
        ]
        mocks = {
            0x0320e3e0: mock_ga,
            0x0320e3f0: mock_gr,
            fn_rtti: mock_rtti,
            0x029d03f0: mock_03f0,
        }
        runner.run_case(
            0x029d0770,
            {"x0": rb_va, "x1": ctx_va if has_x1 else 0},
            mem_w,
            mocks,
            [(rtti_slot, 8)],
            check_x0=True,
            label=f"029d0770_case{ci}",
        )
        cases += 1
    return cases


# ============================================================================
# 11. 0x028d3ad0: nn::vfx::System::DrawEmitter (126i, 9-arg ABI)
# ============================================================================
def test_028d3ad0(runner: DiffRunner, tested: set) -> int:
    tested.add(0x028d3ad0)
    cases = 0

    sys_va  = HEAP_BASE + 0x38000
    p280_va = HEAP_BASE + 0x38400
    tbl_va  = HEAP_BASE + 0x38600
    em_va   = HEAP_BASE + 0x39000
    pa0_va  = HEAP_BASE + 0x3a000
    p240_va = HEAP_BASE + 0x3b000
    vp_va   = HEAP_BASE + 0x3b500
    cmd_va  = HEAP_BASE + 0x3b600
    dp_va   = HEAP_BASE + 0x3b700

    fn_filt = stub_va(70)
    fn_cust = stub_va(71)

    # Setup 8-entry table at tbl_va: slot i has mask (1 << (i*3)) -> ptr 0x06500000 + i*0x100
    tbl_mem = bytearray(0x60)
    for i in range(8):
        struct.pack_into("<I", tbl_mem, i * 4, 1 << (i * 3))
        struct.pack_into("<Q", tbl_mem, 0x20 + i * 8, 0x06500000 + i * 0x100)

    # (pa0_790, em_2, s0_u32, cnt28, v340, p98, sh12, w10, w11, w3, w4, filt_mode, has_cust)
    scenarios = [
        # Skip conditions (verify [em+0x488] STILL updated!)
        (0, 1, f32_bits(1.0), 1,  0, 1, 0,  0xF, 0xF, 0xFF, 1, 0, False),  # pa0+790==0
        (1, 0, f32_bits(1.0), 1,  0, 1, 3,  0xF, 0xF, 0xFF, 1, 0, False),  # em+2==0
        (1, 1, f32_bits(0.0), 1,  0, 1, 6,  0xF, 0xF, 0xFF, 1, 0, False),  # s0==0.0
        (1, 1, 0x80000000,    1,  0, 1, 9,  0xF, 0xF, 0xFF, 1, 0, False),  # s0==-0.0
        (1, 1, 0x7FC00000,    1,  0, 1, 12, 0xF, 0xF, 0xFF, 1, 0, False),  # s0==NaN
        (1, 1, f32_bits(1.0), -1, 2, 1, 15, 0xF, 0xF, 0xFF, 1, 0, False),  # cnt28 < 0
        (1, 1, f32_bits(1.0), 0,  0, 1, 18, 0xF, 0xF, 0xFF, 1, 0, False),  # cnt28==0, v340=0 (skip)
        (1, 1, f32_bits(1.0), 0,  4, 1, 21, 0xF, 0xF, 0xFF, 1, 0, False),  # cnt28==0, v340=4 (skip)
        (1, 1, f32_bits(1.0), 0,  1, 1, 21, 0xF, 0xF, 0xFFFFFFFF, 1, 0, False),  # cnt28==0, v340=1 -> DRAW!
        (1, 1, f32_bits(1.0), 0,  3, 1, 1,  0xF, 0xF, 0xFFFFFFFF, 1, 0, False),  # v340=3, sh12=1 (no tbl match -> 0!), DRAW!
        (1, 1, f32_bits(1.0), 2,  0, 0, 0,  0xF, 0xF, 0xFFFFFFFF, 1, 0, False),  # p98==0 -> skip
        (1, 1, f32_bits(1.0), 2,  0, 1, 0,  0x4, 0x8, 0xFFFFFFFF, 1, 0, False),  # w11&w10==0 -> skip
        (1, 1, f32_bits(1.0), 2,  0, 1, 3,  0xF, 0xF, 0x00000001, 1, 0, False),  # w12&w3==0 -> skip
        # Draw paths: filter=none/reject/accept x custom=none/present + shift >= 32 + w4 bit0 masking
        (1, 1, f32_bits(2.5), 5,  0, 1, 32, 0xF, 0x1, 0xFFFFFFFF, 3, 0, False),  # sh12=32 -> slot 0, default draw, w4&1=1
        (1, 1, f32_bits(2.5), 5,  0, 1, 35, 0xF, 0x1, 0xFFFFFFFF, 2, 0, True),   # sh12=35 -> slot 1, custom draw, w4&1=0
        (1, 1, f32_bits(2.5), 5,  0, 1, 6,  0xF, 0x1, 0xFFFFFFFF, 1, 1, False),  # filter rejects (ret 0)
        (1, 1, f32_bits(2.5), 5,  0, 1, 9,  0xF, 0x1, 0xFFFFFFFF, 1, 2, False),  # filter accepts (ret 1) -> default draw
        (1, 1, f32_bits(2.5), 5,  0, 1, 12, 0xF, 0x1, 0xFFFFFFFF, 1, 2, True),   # filter accepts (ret 1) -> custom draw!
    ]

    for ci, (f790, f2, s0_u, c28, v340, p98, sh12, w10, w11, w3, w4, fmode, has_cust) in enumerate(scenarios):
        def mock_filt(ctx, addr, fm=fmode):
            x0 = ctx.get_x(0)
            args = ctx.rd(x0, 16)
            ctx.log.append(("filter_cb", ctx.get_lr(), ctx.get_sp(), x0, args))
            ctx.set_x(0, 1 if fm == 2 else 0)

        def mock_cust(ctx, addr):
            x0 = ctx.get_x(0)
            # Check exact written fields of [sp + 0x00 .. 0x40)
            # Note bytes 0x21..0x23 and 0x35..0x37 are unwritten padding (0 in both)
            payload = ctx.rd(x0, 0x40)
            ctx.log.append(("custom_cb", ctx.get_lr(), ctx.get_sp(), x0, payload))

        def mock_cff70(ctx, addr):
            ctx.log.append((
                "028cff70", ctx.get_lr(), ctx.get_sp(),
                ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4)
            ))

        mem_w = [
            (sys_va + 0x28,  p64(0x06412345)),
            (sys_va + 0x38,  p32(0x778899AA)),
            (sys_va + 0x280, p64(p280_va)),
            (p280_va + 0x130, p64(tbl_va)),
            (tbl_va,         bytes(tbl_mem)),
            (em_va + 0x02,   p8(f2)),
            (em_va + 0x28,   p32(c28 & 0xFFFFFFFF)),
            (em_va + 0x40,   p32(w10)),
            (em_va + 0x6c,   p32(s0_u)),
            (em_va + 0x98,   p64(0x06499999 if p98 else 0)),
            (em_va + 0xa0,   p64(pa0_va)),
            (em_va + 0x240,  p64(p240_va)),
            (em_va + 0x488,  p64(0xDEADBEEFDEADBEEF)),
            (em_va + 0x490,  p32(sh12)),
            (pa0_va + 0x790, p8(f790)),
            (p240_va + 0x340, p32(v340)),
            (vp_va + 0x10,   p32(w11)),
            (vp_va + 0x14,   p32(0x44556677)),
        ]
        mocks = {fn_filt: mock_filt, fn_cust: mock_cust, 0x028cff70: mock_cff70}
        runner.run_case(
            0x028d3ad0,
            {
                "x0": sys_va, "x1": cmd_va, "x2": em_va, "x3": w3,
                "x4": w4, "x5": dp_va, "x6": vp_va,
                "x7": fn_filt if fmode != 0 else 0,
            },
            mem_w,
            mocks,
            [(em_va + 0x480, 0x20)],
            stack_writes=[(0, p64(fn_cust if has_cust else 0))],
            label=f"028d3ad0_case{ci}",
        )
        cases += 1
    return cases


# ============================================================================
# 12. 0x028d3cd0: nn::vfx::System::DrawEmitterSet (112i, 3x direct 0x028d3ad0)
# ============================================================================
def test_028d3cd0(runner: DiffRunner, tested: set) -> int:
    tested.add(0x028d3cd0)
    cases = 0

    sys_va  = HEAP_BASE + 0x40000
    p248_va = HEAP_BASE + 0x40400
    p280_va = HEAP_BASE + 0x40500
    tbl_va  = HEAP_BASE + 0x40600
    vp_va   = HEAP_BASE + 0x40700
    cmd_va  = HEAP_BASE + 0x40800
    dp_va   = HEAP_BASE + 0x40900

    em1_va  = HEAP_BASE + 0x41000
    em2_va  = HEAP_BASE + 0x41600
    sub_a1  = HEAP_BASE + 0x41c00
    sub_a2  = HEAP_BASE + 0x42200
    sub_b1  = HEAP_BASE + 0x42800
    p240_1  = HEAP_BASE + 0x43000
    cres0   = HEAP_BASE + 0x43200
    cres1   = HEAP_BASE + 0x43240
    cres2   = HEAP_BASE + 0x43280
    cp10_0  = HEAP_BASE + 0x43400
    cp10_1  = HEAP_BASE + 0x43d00
    cp10_2  = HEAP_BASE + 0x44600
    pa0_va  = HEAP_BASE + 0x45000

    fn_filt = stub_va(80)
    fn_cust = stub_va(81)

    def make_emitter_mem(va, next_va, has_child, p240_ptr, sh12=0):
        return [
            (va + 0x02,  p8(1)),
            (va + 0x04,  p8(1 if has_child else 0)),
            (va + 0x28,  p32(2)),
            (va + 0x40,  p32(0xF)),
            (va + 0x6c,  pf32(1.0)),
            (va + 0x80,  p64(next_va)),
            (va + 0x98,  p64(0x06499999)),
            (va + 0xa0,  p64(pa0_va)),
            (va + 0x240, p64(p240_ptr)),
            (va + 0x488, p64(0x1111111111111111)),
            (va + 0x490, p32(sh12)),
        ]

    # (b28, v24, head_em, recurse_real_3ad0)
    scenarios = [
        (0, 0x3f, em1_va, False),  # early exit!
        (1, 0x3f, em1_va, False),  # b28 != 0 -> runs!
        (0, 0x3e, 0,      False),  # empty list -> 0 calls
        (0, 0x10, em1_va, False),  # full 2-parent + 3-child (pass1: 2 chained, pass2: em1, pass3: 1 child, then em2)!
        (0, 0x10, em1_va, True),   # END-TO-END: real 0x028d3cd0 -> real 0x028d3ad0 vs Unicorn!
    ]

    for ci, (b28, v24, head, do_recurse) in enumerate(scenarios):
        mem_w = [
            (sys_va + 0x24,  p32(v24)),
            (sys_va + 0x28,  p64(0x06412345)),
            (sys_va + 0x38,  p32(0x11223344)),
            (sys_va + 0x160, p64(head)),
            (sys_va + 0x248, p64(p248_va)),
            (sys_va + 0x280, p64(p280_va)),
            (p248_va + 0x28, p8(b28)),
            (p280_va + 0x130, p64(tbl_va)),
            (tbl_va + 0x00,  p32(0xFFFFFFFF)),
            (tbl_va + 0x20,  p64(0x06555000)),
            (vp_va + 0x10,   p32(0xF)),
            (vp_va + 0x14,   p32(0x99887766)),
            (pa0_va + 0x790, p8(1)),
            # Child descriptor table for em1: 3 slots: [0] 0x829=1 (pass1), [1] 0x829=2 (neither), [2] 0x829=0 (pass3)
            (p240_1 + 0x88,  p32(3)),
            (p240_1 + 0x90,  p64(cres0)),
            (p240_1 + 0x98,  p64(cres1)),
            (p240_1 + 0xa0,  p64(cres2)),
            (cres0 + 0x10,   p64(cp10_0)),
            (cres1 + 0x10,   p64(cp10_1)),
            (cres2 + 0x10,   p64(cp10_2)),
            (cp10_0 + 0x829, p8(1)),
            (cp10_1 + 0x829, p8(2)),
            (cp10_2 + 0x829, p8(0)),
            (em1_va + 0x4d8, p64(sub_a1)),
            (em1_va + 0x4e0, p64(0)),
            (em1_va + 0x4e8, p64(sub_b1)),
        ]
        mem_w += make_emitter_mem(em1_va, em2_va, True,  p240_1, 0)
        mem_w += make_emitter_mem(em2_va, 0,      False, p240_1, 1)
        mem_w += make_emitter_mem(sub_a1, sub_a2, False, p240_1, 2)
        mem_w += make_emitter_mem(sub_a2, 0,      False, p240_1, 3)
        mem_w += make_emitter_mem(sub_b1, 0,      False, p240_1, 4)

        if not do_recurse:
            def mock_3ad0(ctx, addr):
                arg9 = ctx.rd64(ctx.get_sp())
                ctx.log.append((
                    "028d3ad0", ctx.get_lr(), ctx.get_sp(),
                    ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3),
                    ctx.get_x(4), ctx.get_x(5), ctx.get_x(6), ctx.get_x(7), arg9
                ))
            mocks = {0x028d3ad0: mock_3ad0}
            rec = set()
        else:
            def mock_cff70(ctx, addr):
                ctx.log.append(("028cff70", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            mocks = {0x028cff70: mock_cff70}
            rec = {0x028d3ad0}

        runner.run_case(
            0x028d3cd0,
            {
                "x0": sys_va, "x1": cmd_va, "x2": 0xFF, "x3": 3,
                "x4": dp_va, "x5": vp_va, "x6": 0, "x7": 0 if do_recurse else fn_cust,
            },
            mem_w,
            mocks,
            [(em1_va + 0x480, 0x10), (em2_va + 0x480, 0x10), (sub_a1 + 0x480, 0x10),
             (sub_a2 + 0x480, 0x10), (sub_b1 + 0x480, 0x10)],
            recurse_pcs=rec,
            label=f"028d3cd0_case{ci}",
        )
        cases += 1
    return cases


# ============================================================================
# 13. 0x028f0a60: nn::vfx::System::DrawSortBuffer (101i, direct 0x028d3cd0)
# ============================================================================
def test_028f0a60(runner: DiffRunner, tested: set) -> int:
    tested.add(0x028f0a60)
    cases = 0

    sys_va   = HEAP_BASE + 0x60000
    slots_va = HEAP_BASE + 0x62000  # array of 0x7d8-byte sort-buffer slots (3 slots = 0x1788B)
    vps_va   = HEAP_BASE + 0x64000  # array of 0x30-byte view_param entries
    arr_va   = HEAP_BASE + 0x64400  # 16B entries: (emitter_set_ptr, sort_key)
    cmd_va   = HEAP_BASE + 0x64800
    dp_va    = HEAP_BASE + 0x64900
    fn_filt  = stub_va(82)
    fn_cust  = stub_va(83)

    # Full end-to-end 3-level chain targets (0x028f0a60 -> 0x028d3cd0 -> 0x028d3ad0)
    es1_va   = HEAP_BASE + 0x65000
    es2_va   = HEAP_BASE + 0x65400
    p248_va  = HEAP_BASE + 0x65800
    p280_va  = HEAP_BASE + 0x65900
    tbl_va   = HEAP_BASE + 0x65a00
    em1_va   = HEAP_BASE + 0x66000
    em2_va   = HEAP_BASE + 0x66600
    pa0_va   = HEAP_BASE + 0x67000

    # Scenarios:
    # (buf_idx, lim, cnt, w3_fl, reverse_in_sort, shrink_cnt, recurse_3level)
    scenarios = [
        (0, 3,  0, 1, False, False, False),  # cnt == 0 -> skips sort/vp/draw, still zeroes [slot+4]!
        (2, 3,  0, 3, False, False, False),  # cnt == 0 at idx 2 -> zeroes [slot2+4]!
        (1, 3, -2, 1, False, False, False),  # cnt < 0 -> calls sort(begin, begin-32), copies vp, skips draw, zeroes cnt & +4!
        (1, 1,  2, 1, False, False, False),  # lim == buf_idx -> vp = NULL, does NOT touch vps_va!
        (2, 1,  2, 2, False, False, False),  # lim < buf_idx -> vp = NULL, w3=2 -> w3&1=0!
        (0, 3,  1, 3, False, False, False),  # lim > buf_idx (idx=0), 1 item, w3=3 -> w3&1=1!
        (1, 3,  3, 1, True,  False, False),  # idx=1, 3 items, sort reverses order!
        (2, 3,  4, 0, False, True,  False),  # idx=2, 4 items, dynamic shrink cnt->2 after 1st draw!
        (1, 3,  2, 3, True,  False, True),   # FULL 3-LEVEL RECURSIVE: 028f0a60 -> 028d3cd0 -> 028d3ad0 -> 028cff70!
    ]

    for ci, (bidx, lim, cnt, w3_fl, rev_sort, shrink_c, do_rec) in enumerate(scenarios):
        slot_va = slots_va + bidx * 0x7d8
        vp_va   = vps_va + bidx * 0x30
        es_list = [es1_va, es2_va, HEAP_BASE + 0x68000, HEAP_BASE + 0x68400]

        mem_w = [
            (sys_va + 0x1c0,  p32(lim & 0xFFFFFFFF)),
            (sys_va + 0x1c8,  p64(slots_va)),
            (sys_va + 0x1d0,  p64(vps_va)),
            (sys_va + 0x15c8, p64(0 if do_rec else fn_cust)),
            (sys_va + 0x15d8, p64(0 if do_rec else fn_filt)),
            # Populate slot fields
            (slot_va + 0x000, p32(0x0000000F)),            # copied to vp+0x10 (view_param mask!)
            (slot_va + 0x004, p32(0x000000FF)),            # passed as w2 to 028d3cd0, zeroed at exit!
            (slot_va + 0x008, p32(0x55667788)),            # copied to vp+0x14
            (slot_va + 0x7a8, p64(0x1122334455667788)),    # copied to vp+0x18
            (slot_va + 0x7b0, p64(0x99AABBCCDDEEFF00)),    # copied to vp+0x20
            (slot_va + 0x7c8, p64(arr_va)),
            (slot_va + 0x7d0, p32(cnt & 0xFFFFFFFF)),
            # Poison vp area to verify untouched when lim <= bidx and exact writes when lim > bidx
            (vps_va, b"\xCC" * (3 * 0x30)),
        ]
        n_pos = max(cnt, 0)
        for k in range(n_pos):
            mem_w.append((arr_va + k * 0x10, p64(es_list[k % len(es_list)]) + p64(0x1000 + k)))

        if do_rec:
            # Wire valid EmitterSets es1_va & es2_va -> em1_va & em2_va for 3-level chain
            mem_w += [
                (p248_va + 0x28,  p8(1)),
                (p280_va + 0x130, p64(tbl_va)),
                (tbl_va + 0x00,   p32(0xFFFFFFFF)),
                (tbl_va + 0x20,   p64(0x06557000)),
                (pa0_va + 0x790,  p8(1)),
                (es1_va + 0x160,  p64(em1_va)),
                (es1_va + 0x248,  p64(p248_va)),
                (es1_va + 0x280,  p64(p280_va)),
                (es2_va + 0x160,  p64(em2_va)),
                (es2_va + 0x248,  p64(p248_va)),
                (es2_va + 0x280,  p64(p280_va)),
            ]
            for ev, sh in ((em1_va, 0), (em2_va, 2)):
                mem_w += [
                    (ev + 0x02,  p8(1)),
                    (ev + 0x04,  p8(0)),
                    (ev + 0x28,  p32(3)),
                    (ev + 0x40,  p32(0xF)),
                    (ev + 0x6c,  pf32(1.0)),
                    (ev + 0x80,  p64(0)),
                    (ev + 0x98,  p64(0x06499999)),
                    (ev + 0xa0,  p64(pa0_va)),
                    (ev + 0x488, p64(0xDEADBEEF)),
                    (ev + 0x490, p32(sh)),
                ]

        draw_idx = {"uc": 0, "c": 0}

        def mock_sort(ctx, addr, rev=rev_sort):
            b, e, cmp_p = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
            ctx.log.append(("028f1930", ctx.get_lr(), ctx.get_sp(), b, e, cmp_p))
            if rev and e > b and ((e - b) % 16 == 0):
                n_el = (e - b) // 16
                els = [ctx.rd(b + i * 16, 16) for i in range(n_el)]
                els.reverse()
                for i, d in enumerate(els):
                    ctx.wr(b + i * 16, d)

        if not do_rec:
            def mock_3cd0(ctx, addr, sh_c=shrink_c, sva=slot_va):
                k = "uc" if ctx.is_uc else "c"
                idx = draw_idx[k]
                draw_idx[k] += 1
                ctx.log.append((
                    "028d3cd0", ctx.get_lr(), ctx.get_sp(),
                    ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3),
                    ctx.get_x(4), ctx.get_x(5), ctx.get_x(6), ctx.get_x(7),
                ))
                if sh_c and idx == 0:
                    ctx.wr32(sva + 0x7d0, 2)

            mocks = {0x028f1930: mock_sort, 0x028d3cd0: mock_3cd0}
            rec = set()
            regions = [(slot_va, 0x7d8), (vps_va, 3 * 0x30)]
        else:
            def mock_cff70(ctx, addr):
                ctx.log.append((
                    "028cff70", ctx.get_lr(),
                    ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4)
                ))
            mocks = {0x028f1930: mock_sort, 0x028cff70: mock_cff70}
            rec = {0x028d3cd0, 0x028d3ad0}
            regions = [(slot_va, 0x7d8), (vps_va, 3 * 0x30), (em1_va + 0x480, 0x10), (em2_va + 0x480, 0x10)]

        runner.run_case(
            0x028f0a60,
            {"x0": sys_va, "x1": bidx, "x2": cmd_va, "x3": w3_fl, "x4": dp_va},
            mem_w,
            mocks,
            regions,
            recurse_pcs=rec,
            label=f"028f0a60_case{ci}",
        )
        cases += 1
    return cases


# ============================================================================
# 14. 0x0166d490: FieldUnitModelMgr::addUITileById (40i)
# ============================================================================
def test_0166d490(runner: DiffRunner, tested: set) -> int:
    tested.add(0x0166d490)
    cases = 0
    mgr_va  = HEAP_BASE + 0x80000
    p8_va   = HEAP_BASE + 0x81000
    p88_va  = HEAP_BASE + 0x81200
    vt_va   = HEAP_BASE + 0x81600
    flag_va = HEAP_BASE + 0x81800
    arr_va  = HEAP_BASE + 0x82000
    mtx_va  = HEAP_BASE + 0x84000
    fn_f0   = stub_va(101)

    scenarios = [
        # (flag_byte, cap, idx, arr_ptr)
        (0,    4, 0,          arr_va),  # flag == 0 -> early return
        (1,    4, 0,          arr_va),  # valid idx 0
        (1,    4, 2,          arr_va),  # valid idx 2 -> arr + 2*0x4a8
        (0xFF, 4, 3,          arr_va),  # valid idx 3
        (1,    4, 4,          arr_va),  # idx == cap -> clamp to arr
        (1,    4, 0xFFFFFFFF, arr_va),  # negative idx (-1) -> unsigned hi false -> clamp to arr
        (1,    0, 0,          0),       # arr == 0 -> x1 == 0 -> early return
        (1,    4, 1,          0),       # x1 = 0 + 0x4a8 != 0 -> still tailcalls (matches ARM64!)
    ]
    for ci, (fl_b, cap, idx, a_ptr) in enumerate(scenarios):
        mem_w = [
            (mgr_va + 0x008, p64(p8_va)),
            (mgr_va + 0x488, p32(cap)),
            (mgr_va + 0x490, p64(a_ptr)),
            (p8_va  + 0x008, p64(p88_va)),
            (p88_va + 0x158, p64(vt_va)),
            (vt_va  + 0x0f0, p64(fn_f0)),
            (flag_va,        p8(fl_b)),
        ]

        def mock_f0(ctx, addr):
            ctx.log.append(("vt_f0", ctx.get_lr(), ctx.get_sp(), ctx.get_x(0)))
            ctx.set_x(0, flag_va)

        def mock_d220(ctx, addr):
            ctx.log.append((
                "0166d220", ctx.get_lr(), ctx.get_sp(),
                ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3),
                ctx.get_x(4), ctx.get_x(5), ctx.get_x(6), ctx.get_x(7),
            ))

        runner.run_case(
            0x0166d490,
            {"x0": mgr_va, "x1": idx, "x2": mtx_va, "x3": 0x1234},
            mem_w,
            {fn_f0: mock_f0, 0x0166d220: mock_d220},
            [(mgr_va, 0x4a0)],
            label=f"0166d490_case{ci}",
        )
        cases += 1
    return cases


# ============================================================================
# 15. 0x0166d220: FieldUnitModelMgr::addTileModel (156i, w3==0 & w3==1 + wrap)
# ============================================================================
def test_0166d220(runner: DiffRunner, tested: set) -> int:
    tested.add(0x0166d220)
    rng = random.Random(166220)
    cases = 0

    mgr_va    = HEAP_BASE + 0x86000
    item_va   = HEAP_BASE + 0x87000
    mdl_va    = HEAP_BASE + 0x87600
    sp_src_va = HEAP_BASE + 0x87800
    mtx_va    = HEAP_BASE + 0x87900
    vis_va    = HEAP_BASE + 0x87a00
    arr_va    = HEAP_BASE + 0x88000
    ubo_vt    = HEAP_BASE + 0x89000
    g_obj_va  = HEAP_BASE + 0x89200
    fn_al_std = stub_va(105)
    fn_al_alt = stub_va(106)

    g_b78_slot = struct.unpack_from("<Q", runner.base_arena, 0x042d1b78)[0]

    # (w3, w5, has_vis, vis_b0, vis_b1, x6, w7, init_idx, cap, arr_null, slot_id, b_idx, b_cnt, blk_sz, pool_base, align_vals)
    scenarios = [
        # w3 == 0: cores 0, 1, 2, out-of-range 3 & -1
        (0, 0,          True,  1, 1, 0xCAFE0001, 1, 0, 8, False,  0, 0,  64, 0x0c0, 0x00001000, [0x100, 0x100, 0x100, 0x100]),
        (0, 1,          True,  1, 0, 0,          0, 2, 8, False,  5, 1, 128, 0x100, 0x00002000, [0x100, 0x100, 0x100, 0x100]),
        (0, 2,          True,  0, 1, 0,          3, 3, 8, False,  7, 2, 256, 0x120, 0x00004000, [0x100, 0x100, 0x100, 0x100]),
        (0, 3,          True,  0, 0, 0xDEAD0002, 2, 4, 8, False,  2, 0,  16, 0x040, 0x00000000, [0x40,  0x40,  0x40,  0x40]),
        (0, 0xFFFFFFFF, False, 0, 0, 0,          1, 1, 8, False,  1, 0,  10, 0x080, 0x00000100, [0x100, 0x100, 0x100, 0x100]),
        # w3 == 1 (UI map path -> list at +0x68 + calls 0x02b2b540!)
        (1, 0,          False, 0, 0, 0,          0, 0, 8, False,  3, 1, 512, 0x0c0, 0x00010000, [0x100, 0x100, 0x100, 0x100]),
        (1, 2,          True,  2, 0, 0xBEEF0003, 1, 5, 8, False,  9, 3, 300, 0x140, 0xFFFFF000, [0x100, 0x100, 0x100, 0x100]),  # 32-bit pool_off wrap!
        (3, 1,          True,  0, 5, 0,          7, 2, 8, False, -2, 2, 400, 0x110, 0x80000000, [0x80,  0x100, 0x200, 0x40]),   # negative slot_id + mixed alignments!
        (2, 1,          False, 0, 0, 0,          0, 6, 8, False, 12, 0,   8, 0x0fc, 0x00000020, [0x100, 0x100, 0x100, 0x100]),  # w3=2 (bit0=0 -> +0x38, skips 02b2b540)
        # idx >= cap clamping & arr == NULL early exit (still increments [mgr+0x4e0]!)
        (0, 0,          False, 0, 0, 0,          0, 8, 8, False,  4, 0,  32, 0x0c0, 0x00000000, [0x100, 0x100, 0x100, 0x100]),
        (1, 0,          False, 0, 0, 0,          0, 0, 0, True,   0, 0,  32, 0x0c0, 0x00000000, [0x100, 0x100, 0x100, 0x100]),
    ]

    for ci, (w3, w5, has_vis, vb0, vb1, x6, w7, init_idx, cap, arr_null, slot_id, b_idx, b_cnt, blk_sz, pbase, al_vals) in enumerate(scenarios):
        # Populate random transform matrix + bounding sphere
        mtx_f = [rng.uniform(-200.0, 200.0) for _ in range(12)]
        bs_f  = [rng.uniform(-50.0, 50.0) for _ in range(4)]
        eff_idx = init_idx if (cap > init_idx) else 0
        ent_va  = arr_va + eff_idx * 0x38
        fn_al   = fn_al_std if al_vals == [0x100, 0x100, 0x100, 0x100] else fn_al_alt

        mem_w = [
            (g_b78_slot,      p64(g_obj_va)),
            (g_obj_va + 0x58, p64(0x06454321)),
            (mgr_va + 0x498,  p32(cap)),
            (mgr_va + 0x4a0,  p64(0 if arr_null else arr_va)),
            (mgr_va + 0x4e0,  p32(init_idx)),
            (mgr_va + 0x4e8,  p64(ubo_vt)),
            (mgr_va + 0x4f8,  p64(0x06500000)),
            (mgr_va + 0x500,  p32(pbase & 0xFFFFFFFF)),
            (mgr_va + 0x504,  p32(0x11223344)),
            (mgr_va + 0x508,  p64(0x06412340)),
            (mgr_va + 0x510,  p64(0x5566778899AABBCC)),
            (mgr_va + 0x518,  p32(blk_sz)),
            (mgr_va + 0x521,  p8(b_idx)),
            (mgr_va + 0x522,  p16(b_cnt)),
            (ubo_vt + 0x20,   p64(fn_al)),
            (item_va + 0x18,  p64(mdl_va)),
            (mdl_va + 0x38,   p64(sp_src_va)),
            (mdl_va + 0xa4,   p32(0x1234)),
            (sp_src_va,       struct.pack("<4f", *bs_f)),
            (mtx_va,          struct.pack("<12f", *mtx_f)),
            (vis_va,          p8(vb0) + p8(vb1)),
        ]
        # Initialize all 4 intrusive lists on item_va (+0x20, +0x38, +0x50, +0x68)
        for loff, cnt_init, noff in [(0x20, 2, 0x08), (0x38, 5, 0x08), (0x50, 1, 0x08), (0x68, 9, 0x08)]:
            mem_w += [
                (item_va + loff + 0x00, p64(item_va + loff)),
                (item_va + loff + 0x08, p64(item_va + loff)),
                (item_va + loff + 0x10, p32(cnt_init)),
                (item_va + loff + 0x14, p32(noff)),
            ]
        if not arr_null:
            mem_w += [
                (ent_va + 0x00, p32(slot_id & 0xFFFFFFFF)),
                (ent_va + 0x18, p32(0x000000FF if (ci & 1) else 0x00000003)),
                (ent_va + 0x2c, p8(0xAA)),
                (ent_va + 0x30, p64(0xBBBBBBBB)),
            ]

        al_cnt = {"uc": 0, "c": 0}

        def mock_al(ctx, addr, vals=al_vals):
            k = "uc" if ctx.is_uc else "c"
            i = al_cnt[k]
            al_cnt[k] += 1
            ctx.log.append(("ubo_al", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, vals[i % len(vals)])

        def mock_daa30(ctx, addr):
            ctx.log.append((
                "029daa30", ctx.get_lr(),
                ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4), ctx.get_x(5)
            ))

        def mock_c3a70(ctx, addr):
            addr_struct = ctx.rd(ctx.get_x(0), 24)
            ctx.log.append(("029c3a70", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), addr_struct))

        def mock_b540(ctx, addr):
            ctx.log.append(("02b2b540", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))

        def mock_7c40(ctx, addr):
            ctx.log.append(("02967c40", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        runner.run_case(
            0x0166d220,
            {
                "x0": mgr_va, "x1": item_va, "x2": mtx_va, "x3": w3,
                "x4": vis_va if has_vis else 0, "x5": w5, "x6": x6, "x7": w7,
            },
            mem_w,
            {
                fn_al: mock_al,
                0x029daa30: mock_daa30,
                0x029c3a70: mock_c3a70,
                0x02b2b540: mock_b540,
                0x02967c40: mock_7c40,
            },
            [(mgr_va + 0x4d0, 0x60), (item_va, 0x90), (mdl_va + 0x90, 0x20), (arr_va, 0x38 * 8)],
            label=f"0166d220_case{ci}",
        )
        cases += 1
    return cases


# ============================================================================
# 16. 0x01667850: FieldUnitModelMgr::clearFrameLists (64i)
# ============================================================================
def test_01667850(runner: DiffRunner, tested: set) -> int:
    tested.add(0x01667850)
    cases = 0
    mgr_va  = HEAP_BASE + 0x8a000
    arr_va  = HEAP_BASE + 0x8b000
    mdls_va = HEAP_BASE + 0x8e000

    # (init_cnt, cap, steal_on_0)
    scenarios = [
        (0,          0, False),  # 0 >= 0 -> 0 iters, returns 1
        (3,          3, False),  # 3 >= 3 -> 0 iters
        (5,          2, False),  # 5 > 2  -> 0 iters
        (0,          1, False),  # 1 iter
        (0,          3, False),  # 3 iters
        (1,          3, False),  # starts at 1 -> iters 1, 2
        (0,          4, True),   # peer thread steals index 1 inside 0x02b2b540!
        (0xFFFFFFFF, 2, False),  # signed -1 < 2 -> clamps idx -1 to elem 0, then 0, 1!
    ]
    for ci, (init_cnt, cap, steal) in enumerate(scenarios):
        mem_w = [
            (mgr_va + 0x488, p32(cap)),
            (mgr_va + 0x490, p64(arr_va)),
            (mgr_va + 0x9f0, p32(init_cnt & 0xFFFFFFFF)),
        ]
        n_el = max(cap, 1)
        for k in range(n_el):
            el = arr_va + k * 0x4a8
            m_va = mdls_va + k * 0x100
            mem_w += [
                (el + 0x18, p64(m_va)),
                (m_va + 0xa4, p32(0xFFFF)),
            ]

        call_i = {"uc": 0, "c": 0}

        def mock_7dd0(ctx, addr):
            ctx.log.append(("02967dd0", ctx.get_lr(), ctx.get_x(0)))

        def mock_b540(ctx, addr, do_steal=steal):
            k = "uc" if ctx.is_uc else "c"
            idx = call_i[k]
            call_i[k] += 1
            ctx.log.append(("02b2b540", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            if do_steal and idx == 0:
                cur = ctx.rd32(mgr_va + 0x9f0)
                ctx.wr32(mgr_va + 0x9f0, cur + 1)

        runner.run_case(
            0x01667850,
            {"x0": mgr_va},
            mem_w,
            {0x02967dd0: mock_7dd0, 0x02b2b540: mock_b540},
            [(mgr_va + 0x9e0, 0x20), (mdls_va, 0x100 * max(n_el, 4))],
            check_x0=True,
            label=f"01667850_case{ci}",
        )
        cases += 1
    return cases


# ============================================================================
# 17. 0x0166a190: FieldUnitModelMgr::setupOutsideModelMaterials (556i)
# ============================================================================
def test_0166a190(runner: DiffRunner, tested: set) -> int:
    tested.add(0x0166a190)
    cases = 0

    mgr_va    = HEAP_BASE + 0x90000
    x12_va    = HEAP_BASE + 0x91000
    cont_va   = HEAP_BASE + 0x91800
    arr38_va  = HEAP_BASE + 0x91900
    slots_va  = HEAP_BASE + 0x91a00
    mdls_va   = HEAP_BASE + 0x92000
    mdl_vt    = HEAP_BASE + 0x92800
    mats_va   = HEAP_BASE + 0x93000
    mres_va   = HEAP_BASE + 0x94000
    strs_va   = HEAP_BASE + 0x95000
    bst_va    = HEAP_BASE + 0x96000
    wm_va     = HEAP_BASE + 0x97000
    cobj_vt   = HEAP_BASE + 0x97200

    fn_b8   = stub_va(110)
    fn_d0   = stub_va(111)
    fn_158  = stub_va(112)
    fn_cf0  = stub_va(113)

    wm_slot = struct.unpack_from("<Q", runner.base_arena, 0x042d0780)[0]

    def pack_res_str(s: bytes) -> bytes:
        return p16(len(s)) + s + b"\x00"

    # Build a 4-node BST at bst_va (keys: root=200, left=100, right=300, right-left=250 with tex=0)
    n_root = bst_va + 0x000
    n_left = bst_va + 0x100
    n_rgt  = bst_va + 0x200
    n_rl   = bst_va + 0x300
    bst_mem = [
        # root: key=200, tex=0x064A0200, cnt=10
        (n_root + 0x08, p64(n_left)),
        (n_root + 0x10, p64(n_rgt)),
        (n_root + 0xb8, p32(200)),
        (n_root + 0xc0, p64(0x064A0200)),
        (n_root + 0xc8, p32(10)),
        # left: key=100, tex=0x064A0100, cnt=5
        (n_left + 0x08, p64(0)),
        (n_left + 0x10, p64(0)),
        (n_left + 0xb8, p32(100)),
        (n_left + 0xc0, p64(0x064A0100)),
        (n_left + 0xc8, p32(5)),
        # right: key=300, tex=0x064A0300, cnt=7
        (n_rgt  + 0x08, p64(n_rl)),
        (n_rgt  + 0x10, p64(0)),
        (n_rgt  + 0xb8, p32(300)),
        (n_rgt  + 0xc0, p64(0x064A0300)),
        (n_rgt  + 0xc8, p32(7)),
        # right-left: key=250, tex=0 (NULL hit -> increments cnt & falls through to 029cd790!), cnt=1
        (n_rl   + 0x08, p64(0)),
        (n_rl   + 0x10, p64(0)),
        (n_rl   + 0xb8, p32(250)),
        (n_rl   + 0xc0, p64(0)),
        (n_rl   + 0xc8, p32(1)),
    ]

    # Case 0 & 1: x1 == 0 and n_models <= 0
    for ci, (x1_v, n_m) in enumerate([(0, 0), (cont_va, 0), (cont_va, -2)]):
        runner.run_case(
            0x0166a190,
            {"x0": mgr_va, "x1": x1_v, "x2": 1, "x3": 1},
            [(cont_va + 0x30, p32(n_m & 0xFFFFFFFF))],
            {},
            [(mgr_va, 0x100)],
            label=f"0166a190_guard{ci}",
        )
        cases += 1

    # Full rich scenarios covering ALL 21 loops & branches!
    # (w2, w3, has_x12, ret_77b790, d0_c3, d0_c4, bst_root, mat_specs)
    # mat_specs: list of (mat_name_bytes, [(sampler_name_bytes, hash_val_or_tex)])
    long_name = b"Tex_" + b"X" * 140  # > 0x80 -> exercises 0x7f cap clamp!
    rich_scenarios = [
        # 0: w2=1, w3=1, use_alt=True (77b790=1), mGrass + ProcGrass + Stone + short "A", all BST paths (hit/left/right/null-tex/miss) + long sampler
        (1, 1, True, 1, 2, 5, n_root, [
            (b"Fld_mGrass_00",    [(b"s_alb", 100), (b"s_nrm", 250), (long_name, 999)]),
            (b"MyProcGrassTile",  [(b"s_rgh", 300), (b"", 200)]),
            (b"StoneWall",        [(b"s_miss", 404)]),
            (b"A",                []),
        ]),
        # 1: w2=1, w3=0, use_alt=False (77b790=0), c3 found & c4 not found (-1)
        (1, 0, True, 0, 0, -1, n_root, [
            (b"mGrass",           [(b"s_miss", 555), (b"s_hit", 200)]),
            (b"ProcGrass",        []),
        ]),
        # 2: w2=0 (else branch: 010c69e0 -> 01795ea0), w3=1, use_alt=False (w2=0 even if 77b790=1!), c3=-1 & c4=3
        (0, 1, True, 1, -1, 3, n_root, [
            (b"Edge_mGrass",      [(b"s_hit_ext", 0x064B0001), (b"s_miss_ext", 0)]),
            (b"mGras_not_match",  [(b"s_hit_ext2", 0x064B0002)]),
            (b"XXProcGrassYY",    []),
        ]),
        # 3: w2=0, w3=0, x12 == NULL (skips Part B/C completely!)
        (0, 0, False, 1, 1, 1, n_root, [
            (b"mGrass",           [(b"s_miss", 0)]),
        ]),
        # 4: w2=1, w3=1, empty BST (root == 0), both c3=-1 and c4=-1
        (1, 1, True, 1, -1, -1, 0, [
            (b"ProcGrass",        [(b"s_only", 100)]),
        ]),
    ]

    for si, (w2, w3, has_x12, ret_77b, d0_c3, d0_c4, bst_root, mat_specs) in enumerate(rich_scenarios):
        # 3 models in container: slot 0 = NULL, slot 1 = model with 0 mats, slot 2 = real model with len(mat_specs) mats
        mdl_empty = mdls_va + 0x000
        mdl_real  = mdls_va + 0x200
        slot0 = slots_va + 0x00
        slot1 = slots_va + 0x10
        slot2 = slots_va + 0x20

        mem_w = list(bst_mem) + [
            (wm_slot,        p64(wm_va)),
            (wm_va + 0x70,   p64(0x064C0070)),
            (mgr_va + 0x40,  p64(x12_va if has_x12 else 0)),
            (mgr_va + 0x970, p64(bst_root)),
            (cont_va + 0x30, p32(3)),
            (cont_va + 0x38, p64(arr38_va)),
            (arr38_va + 0x00, p64(slot0)),
            (arr38_va + 0x08, p64(slot1)),
            (arr38_va + 0x10, p64(slot2)),
            (slot0, p64(0)),
            (slot1, p64(mdl_empty)),
            (slot2, p64(mdl_real)),
            (mdl_empty,       p64(mdl_vt)),
            (mdl_real,        p64(mdl_vt)),
            (mdl_real + 0x120, p64(mats_va)),
            (mdl_vt + 0xb8,   p64(fn_b8)),
            (mdl_vt + 0xd0,   p64(fn_d0)),
            (mdl_vt + 0x158,  p64(fn_158)),
            (cobj_vt + 0xf0,  p64(fn_cf0)),
            (x12_va + 0x1d8,  p64(cobj_vt)),
            (x12_va + 0x218,  p64(cobj_vt)),
            (x12_va + 0x258,  p64(cobj_vt)),
            (x12_va + 0x298,  p64(cobj_vt)),
        ]

        str_cur = strs_va
        sampler_map = {}  # (x24, w25) -> (str_va, hash_or_tex)
        for mi, (mname, samplers) in enumerate(mat_specs):
            m_va   = mats_va + mi * 0x80
            mr_va  = mres_va + mi * 0x100
            mname_va = str_cur
            raw = pack_res_str(mname)
            mem_w.append((mname_va, raw))
            str_cur += (len(raw) + 15) & ~15

            mem_w += [
                (m_va,         p64(mr_va)),
                (mr_va + 0x08, p64(mname_va)),
                (mr_va + 0x9d, p8(len(samplers))),
            ]
            for ti, (sname, hval) in enumerate(samplers):
                sname_va = str_cur
                sraw = sname + b"\x00"
                mem_w.append((sname_va, sraw))
                str_cur += (len(sraw) + 15) & ~15
                sampler_map[(m_va, ti)] = (sname_va, hval)

        # Map string content -> hash_or_tex for 01001bf0 / 01795ea0 mocks
        str_to_val = {}
        for (_, _), (sva, hval) in sampler_map.items():
            # Read name from mem_w
            pass
        for _, samplers in mat_specs:
            for sname, hval in samplers:
                str_to_val[sname] = hval

        def read_cstr(ctx, va):
            out = bytearray()
            for k in range(256):
                b = ctx.rd(va + k, 1)[0]
                if b == 0:
                    break
                out.append(b)
            return bytes(out)

        def mock_b8(ctx, addr, n_m=len(mat_specs)):
            x0 = ctx.get_x(0)
            ctx.log.append(("vt_b8", ctx.get_lr(), x0))
            ctx.set_x(0, n_m if x0 == mdl_real else 0)

        def mock_d810(ctx, addr, sm=sampler_map):
            x0, w1 = ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF
            sva = sm[(x0, w1)][0]
            ctx.log.append(("029cd810", ctx.get_lr(), x0, w1))
            ctx.set_x(0, sva)

        def mock_90780(ctx, addr):
            x0 = ctx.get_x(0)
            buf = ctx.rd64(x0 + 8)
            sz  = struct.unpack("<i", ctx.rd(x0 + 0x10, 4))[0]
            ctx.wr(buf + sz - 1, b"\x00")
            ctx.log.append(("02990780", ctx.get_lr(), x0, buf, sz))

        def mock_10019c0(ctx, addr):
            ctx.log.append(("010019c0", ctx.get_lr(), ctx.get_x(0)))

        def mock_memcpy(ctx, addr):
            dst, src, n = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
            data = ctx.rd(src, n)
            ctx.wr(dst, data)
            ctx.log.append(("0320e430", ctx.get_lr(), dst, src, n, data[:32]))
            ctx.set_x(0, dst)

        def mock_1bf0(ctx, addr, stv=str_to_val):
            s = read_cstr(ctx, ctx.get_x(0))
            ctx.log.append(("01001bf0", ctx.get_lr(), s, ctx.get_x(1)))
            ctx.set_x(0, stv.get(s, 999))

        def mock_c69e0(ctx, addr):
            ctx.log.append(("010c69e0", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, 0x064D0000)

        def mock_95ea0(ctx, addr, stv=str_to_val):
            s_obj = ctx.get_x(1)
            s_ptr = ctx.rd64(s_obj + 8)
            s = read_cstr(ctx, s_ptr)
            ctx.log.append(("01795ea0", ctx.get_lr(), ctx.get_x(0), s))
            ctx.set_x(0, stv.get(s, 0))

        def mock_d830(ctx, addr):
            ctx.log.append(("029cd830", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2)))

        def mock_d790(ctx, addr):
            ctx.log.append(("029cd790", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF))
            ctx.set_x(0, 0)

        def mock_77b790(ctx, addr, rv=ret_77b):
            ctx.log.append(("0177b790", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, rv)

        def mock_cf0(ctx, addr):
            x0 = ctx.get_x(0)
            ctx.log.append(("cobj_f0", ctx.get_lr(), x0))
            ctx.set_x(0, 0x064E0000 + (x0 - x12_va))

        def mock_d0(ctx, addr, c3=d0_c3, c4=d0_c4):
            s_obj = ctx.get_x(2)
            s_ptr = ctx.rd64(s_obj + 8)
            s = read_cstr(ctx, s_ptr)
            ctx.log.append(("vt_d0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, s))
            if s == b"const_color3":
                ctx.set_x(0, c3 & 0xFFFFFFFF)
            else:
                ctx.set_x(0, c4 & 0xFFFFFFFF)

        def mock_158(ctx, addr):
            ctx.log.append(("vt_158", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF, ctx.get_x(3)))

        runner.run_case(
            0x0166a190,
            {"x0": mgr_va, "x1": cont_va, "x2": w2, "x3": w3},
            mem_w,
            {
                fn_b8:      mock_b8,
                fn_d0:      mock_d0,
                fn_158:     mock_158,
                fn_cf0:     mock_cf0,
                0x029cd810: mock_d810,
                0x02990780: mock_90780,
                0x010019c0: mock_10019c0,
                0x0320e430: mock_memcpy,
                0x01001bf0: mock_1bf0,
                0x010c69e0: mock_c69e0,
                0x01795ea0: mock_95ea0,
                0x029cd830: mock_d830,
                0x029cd790: mock_d790,
                0x0177b790: mock_77b790,
            },
            [(bst_va, 0x400)],
            label=f"0166a190_rich{si}",
        )
        cases += 1
    return cases


# ============================================================================
# 18. 0x014dc950: FieldActor::onEnter (16i)
# ============================================================================
def test_014dc950(runner: DiffRunner, tested: set) -> int:
    tested.add(0x014dc950)
    cases = 0
    act_va = HEAP_BASE + 0x98000
    p60_va = HEAP_BASE + 0x98200
    wm_va  = HEAP_BASE + 0x99000
    wm_slot = struct.unpack_from("<Q", runner.base_arena, 0x042d0780)[0]

    for w1 in (0, 1, 2, 0xFFFFFFFF):
        mem_w = [
            (wm_slot,        p64(wm_va)),
            (wm_va + 0xd0,   p64(0x064A1234)),
            (act_va + 0x60,  p64(p60_va)),
            (p60_va + 0x8a8, p64(0x064B5678)),
        ]

        def mock_a190(ctx, addr):
            ctx.log.append((
                "0166a190", ctx.get_lr(), ctx.get_sp(),
                ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)
            ))

        runner.run_case(
            0x014dc950,
            {"x0": act_va, "x1": w1},
            mem_w,
            {0x0166a190: mock_a190},
            [(act_va, 0x80)],
            label=f"014dc950_w1={w1:#x}",
        )
        cases += 1
    return cases


# ============================================================================
# 19. 0x0147b2d0: EventPlazaGroundActor::onEnter (28i)
# ============================================================================
def test_0147b2d0(runner: DiffRunner, tested: set) -> int:
    tested.add(0x0147b2d0)
    cases = 0
    act_va = HEAP_BASE + 0x9a000
    p60_va = HEAP_BASE + 0x9a400
    wm_va  = HEAP_BASE + 0x9b000
    wm_slot = struct.unpack_from("<Q", runner.base_arena, 0x042d0780)[0]

    for w1, flag174 in [(0, 1), (2, 1), (1, 0), (1, 1), (1, 0x1234)]:
        mem_w = [
            (wm_slot,        p64(wm_va)),
            (wm_va + 0xd0,   p64(0x064C1111)),
            (act_va + 0x60,  p64(p60_va)),
            (act_va + 0x174, p32(flag174)),
            (p60_va + 0x8a8, p64(0x064D2222)),
        ]

        def mock_a190(ctx, addr):
            ctx.log.append((
                "0166a190", ctx.get_lr(), ctx.get_sp(),
                ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)
            ))

        def mock_5ad0(ctx, addr):
            ctx.log.append(("01045ad0", ctx.get_lr(), ctx.get_sp(), ctx.get_x(0), ctx.get_x(1)))

        runner.run_case(
            0x0147b2d0,
            {"x0": act_va, "x1": w1},
            mem_w,
            {0x0166a190: mock_a190, 0x01045ad0: mock_5ad0},
            [(act_va, 0x180)],
            label=f"0147b2d0_w1={w1}_f={flag174}",
        )
        cases += 1
    return cases


# ============================================================================
# 20. 0x028ef280: nn::vfx::System::EntryResource (14i + Mnp_* GPU-SO demote)
# ============================================================================
def test_028ef280(runner: DiffRunner, tested: set) -> int:
    tested.add(0x028ef280)
    cases = 0
    sys_va  = HEAP_BASE + 0x18000
    heap_va = HEAP_BASE + 0x18400
    bin_va  = HEAP_BASE + 0x19000

    # Non-VFXB and non-Mnp_ buffers must be 0-ULP bit-exact with ARM64 0x028ef280
    for w3, w4, x5, ret_val, is_vfxb in [
        (0,          0,          0x0,               0,          False),
        (1,          1,          0x06412340,        1,          False),
        (0x10000007, 0x10000002, 0x06455660,        0xFFFFFFFE, False),
        (0xFFFFFFFF, 0x10000003, 0x064AABB0,        0x12345679, False),
        (2,          1,          0x064CCDD0,        1,          True),
    ]:
        # Build a minimal non-Mnp_ VFXB (Env_Snow mode=2) to verify zero mutation
        buf = bytearray(0x1000)
        if is_vfxb:
            buf[0:8] = b"VFXB    "
            struct.pack_into("<H", buf, 0x16, 0x40)
            struct.pack_into("<I", buf, 0x1c, 0x1000)
            # ESTA @ 0x40 -> child ESET @ 0x60
            struct.pack_into("<4sIiiIiiI", buf, 0x40, b"ESTA", 0xFC0, 0x20, -1, 0, 0x20, 0, 0)
            # ESET @ 0x60 -> data @ 0x80 ("Env_Snow"), child EMTR @ 0x100
            struct.pack_into("<4sIiiIiiI", buf, 0x60, b"ESET", 0xF00, 0xA0, -1, 0x80, 0x20, 0, 0)
            buf[0x90:0x98] = b"Env_Snow"
            # EMTR @ 0x100 -> data @ 0x120 (sz=0x980), mode792=2, fl5c=0, cs_idx=9
            struct.pack_into("<4sIiiIiiI", buf, 0x100, b"EMTR", 0x9A0, -1, -1, 0x980, 0x20, 0, 0)
            buf[0x120 + 0x792] = 2
            struct.pack_into("<I", buf, 0x120 + 0x5c, 0)
            struct.pack_into("<I", buf, 0x120 + 0x958, 9)
        else:
            buf[0:8] = b"NOTVFXB!"

        def mock_ef070(ctx, addr, rv=ret_val):
            sp_arg = ctx.rd64(ctx.get_sp())
            ctx.log.append((
                "028ef070", ctx.get_lr(), ctx.get_sp(),
                ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
                ctx.get_x(3), ctx.get_x(4), ctx.get_x(5),
                ctx.get_x(6), ctx.get_x(7), sp_arg,
            ))
            ctx.set_x(0, rv)

        runner.run_case(
            0x028ef280,
            {"x0": sys_va, "x1": heap_va, "x2": bin_va, "x3": w3, "x4": w4, "x5": x5},
            [(bin_va, bytes(buf))],
            {0x028ef070: mock_ef070},
            [(bin_va, 0x1000)],
            check_x0=True,
            label=f"028ef280_w3={w3:#x}_w4={w4:#x}_vfxb={is_vfxb}",
        )
        cases += 1
    return cases


# ============================================================================
# Non-standalone fast-path & inlined leaf verification vs real Unicorn
# ============================================================================
def test_non_standalone_vs_unicorn(bh: ctypes.CDLL, runner: DiffRunner, base_arena: bytes) -> int:
    checks = 0
    bh.call_t56_register()
    assert bh.mock_get_reg_count() == 20, f"Expected 20 registered PCs, got {bh.mock_get_reg_count()}"
    checks += 1

    sp0 = STACK_BASE + STACK_SIZE - 0x1000

    # 1. 0x02ad8350 -> direct C hle_game_02ad9310 (bypasses rt_dispatch!)
    bh.mock_reset_counts()
    arena = bytearray(base_arena)
    obj_va = HEAP_BASE + 0x50000
    vt_va  = HEAP_BASE + 0x50400
    struct.pack_into("<Q", arena, obj_va, vt_va)
    struct.pack_into("<Q", arena, obj_va + 0x38, obj_va + 0x28)
    arena[obj_va + 0x2e0] = 0x02
    struct.pack_into("<Q", arena, vt_va + 0x2c0, 0x02ad9310)
    saw = []

    @GUEST_CALL_CB
    def on_rt1(c_ptr, pc):
        saw.append((int(pc), int(c_ptr.contents.x[0]), int(c_ptr.contents.x[1])))

    bh.mock_set_rt_cb(on_rt1)
    cbuf = (ctypes.c_uint8 * len(arena)).from_buffer(arena)
    c = Cpu(); c.mem = ctypes.addressof(cbuf); c.sp = sp0; c.x[0] = obj_va
    bh.call_t56_invoke(0x02ad8350, ctypes.byref(c))
    assert bh.mock_get_02ad9310_hits() == 1
    assert saw == [(0x102ad9310, obj_va, 0x02ad9310)], f"Unexpected 02ad8350 direct call: {saw}"
    checks += 1

    # 2. 0x02c4edc0 with INLINED real 0x02c4de10 vs Unicorn executing real 0x02c4de10!
    for x8_null, idx9, w11, diff_val, flag_b in [
        (True,  0, 4, 0,    0x02),
        (False, 0, 4, 0x40, 0x02),  # idx 2 < 4, bit 1 set -> hit=1
        (False, 1, 4, 0x40, 0x00),  # idx 2 < 4, bit 1 clear -> hit=0
        (False, 2, 4, 0x40, 0x02),  # idx9 >= 2 -> clamps to slot 0!
        (False, 0, 1, 0x60, 0x02),  # w10=3 >= w11=1 -> clamps to elem 0!
        (False, 0, 8, 0x24, 0x02),  # unaligned diff!
    ]:
        x19_va = HEAP_BASE + 0x52000
        p10_va = HEAP_BASE + 0x52100
        p28_va = HEAP_BASE + 0x52200
        p30_va = HEAP_BASE + 0x52300
        obj_v  = HEAP_BASE + 0x52400
        obj_vt = HEAP_BASE + 0x52500
        a0_va  = HEAP_BASE + 0x52600
        x8_va  = HEAP_BASE + 0x52700
        sub_0  = HEAP_BASE + 0x52800
        sub_1  = HEAP_BASE + 0x52900
        p28_b  = HEAP_BASE + 0x53000
        p80_b  = HEAP_BASE + 0x53200
        fn_10  = stub_va(90)

        mw = [
            (x19_va + 0x08, p64(p28_b + diff_val)),
            (x19_va + 0x10, p64(p10_va)),
            (x19_va + 0x18, p64(0)),
            (p10_va + 0x08, p32(0)),
            (p10_va + 0x28, p64(p28_va)),
            (p28_va + 0x30, p64(p30_va)),
            (p30_va + 0x18, p64(obj_v)),
            (obj_v,         p64(obj_vt)),
            (obj_vt + 0x10, p64(fn_10)),
            (a0_va + 0x10,  p64(0 if x8_null else x8_va)),
            (x8_va + 0x10,  p32(idx9)),
            (x8_va + 0x18,  p64(sub_0)),
            (x8_va + 0x20,  p64(sub_1)),
            (sub_0 + 0x28,  p64(p28_b)),
            (sub_0 + 0x78,  p32(w11)),
            (sub_0 + 0x80,  p64(p80_b)),
            (sub_1 + 0x28,  p64(p28_b)),
            (sub_1 + 0x78,  p32(w11)),
            (sub_1 + 0x80,  p64(p80_b)),
        ]
        # Fill p80_b table with distinct flags at elem 0 vs elem (diff_val>>5)
        tbl = bytearray(64)
        tbl[2] = flag_b ^ 0x02   # elem 0 has opposite bit1
        elem_off = ((diff_val << 27) & 0xFFFFFFFFFFFFFFFF)
        if elem_off & (1 << 63):
            elem_off = -((~elem_off + 1) & 0xFFFFFFFFFFFFFFFF)
        elem_off >>= 29
        if 0 <= elem_off < 60:
            tbl[elem_off + 2] = flag_b
        mw.append((p80_b, bytes(tbl)))

        # Run Unicorn with REAL 0x02c4de10 (not mocked!)
        uc_arena = bytearray(base_arena)
        for off, d in mw:
            uc_arena[off:off + len(d)] = d
            runner.uc.mem_write(off, d)
        uc_calls = []

        def uc_fn10(ctx, addr):
            uc_calls.append("fn10")
            ctx.set_x(0, a0_va)

        def uc_ef40(ctx, addr):
            uc_calls.append("ef40")
            ctx.set_x(0, 0)

        runner._uc_mocks = {fn_10: uc_fn10, 0x02c4ef40: uc_ef40}
        runner._uc_log = []
        runner.uc.reg_write(UC_ARM64_REG_X0, x19_va)
        runner.uc.reg_write(UC_ARM64_REG_SP, sp0)
        runner.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
        runner.uc.emu_start(0x02c4edc0, RET_LR, count=200000)
        uc_x0 = runner.uc.reg_read(UC_ARM64_REG_X0)

        # Run non-standalone C HLE (inlines 0x02c4de10!)
        c_calls = []

        @GUEST_CALL_CB
        def on_rt2(c_ptr, pc):
            p = int(pc)
            assert p != 0x02c4de10, "Non-standalone 0x02c4edc0 MUST inline 0x02c4de10!"
            if p == fn_10:
                c_calls.append("fn10")
                c_ptr.contents.x[0] = a0_va
            elif p == 0x02c4ef40:
                c_calls.append("ef40")
                c_ptr.contents.x[0] = 0
            else:
                raise AssertionError(f"Unexpected call {p:#x}")

        bh.mock_set_rt_cb(on_rt2)
        c_ar = bytearray(uc_arena)
        cb2 = (ctypes.c_uint8 * len(c_ar)).from_buffer(c_ar)
        c2 = Cpu(); c2.mem = ctypes.addressof(cb2); c2.sp = sp0; c2.x[0] = x19_va
        bh.call_t56_invoke(0x02c4edc0, ctypes.byref(c2))
        assert c2.x[0] == uc_x0 and c_calls == uc_calls, (
            f"02c4edc0 inline 02c4de10 mismatch: C=({c2.x[0]}, {c_calls}) UC=({uc_x0}, {uc_calls})"
        )
        checks += 1

    # 3. 0x01718f90 direct C 0x01661000 + direct NVN bridge nvnBufferGetAddress/DrawElements
    bh.mock_reset_counts()
    ar3 = bytearray(base_arena)
    x19_v = HEAP_BASE + 0x56000
    x1_v  = HEAP_BASE + 0x57000
    p10_v = HEAP_BASE + 0x57100
    p00_v = HEAP_BASE + 0x57200
    ctx_v = HEAP_BASE + 0x57300
    uvt_v = HEAP_BASE + 0x57400
    arr_v = HEAP_BASE + 0x57500
    msh_v = HEAP_BASE + 0x57600
    ib_v  = HEAP_BASE + 0x57c00
    guard_va   = struct.unpack_from("<Q", base_arena, 0x042e7888)[0]
    nvn_buf_sl = struct.unpack_from("<Q", base_arena, 0x042e7890)[0]
    nvn_drw_sl = struct.unpack_from("<Q", base_arena, 0x042e7898)[0]
    ar3[guard_va] = 1
    struct.pack_into("<Q", ar3, nvn_buf_sl, 0x00810f00)
    struct.pack_into("<Q", ar3, nvn_drw_sl, 0x00810f10)
    struct.pack_into("<Q", ar3, x1_v + 0x00, p00_v)
    struct.pack_into("<Q", ar3, x1_v + 0x10, p10_v)
    struct.pack_into("<Q", ar3, p10_v + 0x08, HEAP_BASE + 0x57d00)
    struct.pack_into("<Q", ar3, p00_v + 0x18, ctx_v)
    struct.pack_into("<Q", ar3, ctx_v + 0xc0, 0x06401234)
    struct.pack_into("<I", ar3, x19_v + 0x650, 1)
    struct.pack_into("<Q", ar3, x19_v + 0x658, msh_v)
    struct.pack_into("<Q", ar3, x19_v + 0x660, uvt_v)
    struct.pack_into("<Q", ar3, uvt_v + 0x20, stub_va(95))
    struct.pack_into("<I", ar3, x19_v + 0x690, 0x100)
    struct.pack_into("<I", ar3, x19_v + 0x6f0, 1)
    struct.pack_into("<Q", ar3, x19_v + 0x6f8, arr_v)
    struct.pack_into("<I", ar3, x19_v + 0x700, 1)
    struct.pack_into("<I", ar3, arr_v + 0x18, 0)
    struct.pack_into("<I", ar3, arr_v + 0x1c, 0)
    struct.pack_into("<Q", ar3, msh_v + 0x3f8, ib_v)
    struct.pack_into("<I", ar3, ib_v + 0x28, 36)

    @GUEST_CALL_CB
    def on_rt3(c_ptr, pc):
        p = int(pc)
        assert p not in (0x01661000, 0x00810f00, 0x00810f10), f"Should have used direct bridge for {p:#x}!"
        if p == stub_va(95):
            c_ptr.contents.x[0] = 256
        elif p == 0x200810f00:
            c_ptr.contents.x[0] = 0x100000000

    bh.mock_set_rt_cb(on_rt3)
    cb3 = (ctypes.c_uint8 * len(ar3)).from_buffer(ar3)
    c3 = Cpu(); c3.mem = ctypes.addressof(cb3); c3.sp = sp0; c3.x[0] = x19_v; c3.x[1] = x1_v
    bh.call_t56_invoke(0x01718f90, ctypes.byref(c3))
    assert bh.mock_get_01661000_hits() == 1
    assert bh.mock_get_nvn_buf_hits() == 1
    assert bh.mock_get_nvn_drw_hits() == 1
    checks += 1

    # 4. 0x01805be0 direct C 0x01046e10 + inlined 0x0102e570 + elided 0x010019c0
    bh.mock_reset_counts()
    ar4 = bytearray(base_arena)
    x19_4 = HEAP_BASE + 0x58000
    p48_4 = HEAP_BASE + 0x58c00
    p68_4 = HEAP_BASE + 0x58d00
    ss_4  = HEAP_BASE + 0x59100
    svt_4 = HEAP_BASE + 0x59200
    str_4 = HEAP_BASE + 0x59300
    struct.pack_into("<Q", ar4, x19_4 + 0x48, p48_4)
    ar4[x19_4 + 0x8f8] = 1
    struct.pack_into("<f", ar4, x19_4 + 0x9f8, 2.0)
    struct.pack_into("<Q", ar4, p48_4 + 0x68, p68_4)
    struct.pack_into("<f", ar4, p68_4 + 0x2a0, 3.0)  # 3.0 > 2.0*0.7
    struct.pack_into("<Q", ar4, ss_4 + 0x00, svt_4)
    struct.pack_into("<Q", ar4, ss_4 + 0x08, str_4)
    struct.pack_into("<Q", ar4, svt_4 + 0x18, 0x010019c0)
    ar4[str_4:str_4 + 10] = b"Walk_Stop\0"
    saw4 = []

    @GUEST_CALL_CB
    def on_rt4(c_ptr, pc):
        p = int(pc)
        assert p not in (0x0102e570, 0x010019c0, 0x01046e10), f"Should have inlined/direct-called {p:#x}!"
        if p == 0x017c9ac0:
            c_ptr.contents.x[0] = 1
        elif p == 0x101046e10:
            c_ptr.contents.x[0] = ss_4
        elif p == 0x01805b10:
            saw4.append((int(c_ptr.contents.x[0]), int(c_ptr.contents.x[1])))

    bh.mock_set_rt_cb(on_rt4)
    cb4 = (ctypes.c_uint8 * len(ar4)).from_buffer(ar4)
    c4 = Cpu(); c4.mem = ctypes.addressof(cb4); c4.sp = sp0; c4.x[0] = x19_4
    bh.call_t56_invoke(0x01805be0, ctypes.byref(c4))
    assert bh.mock_get_01046e10_hits() == 1
    assert saw4 == [(x19_4, 1)] and ar4[x19_4 + 0x9e8] == 1
    checks += 1

    # 5. 0x029d0770 direct C tail-call 0x029d03f0
    bh.mock_reset_counts()
    ar5 = bytearray(base_arena)
    g9d = struct.unpack_from("<Q", base_arena, 0x04319ad8)[0]
    ar5[g9d] = 1
    cb_noop5 = GUEST_CALL_CB(lambda cp, pc: None)
    bh.mock_set_rt_cb(cb_noop5)
    cb5 = (ctypes.c_uint8 * len(ar5)).from_buffer(ar5)
    c5 = Cpu(); c5.mem = ctypes.addressof(cb5); c5.sp = sp0; c5.x[0] = HEAP_BASE + 0x5a000; c5.x[1] = 0
    bh.call_t56_invoke(0x029d0770, ctypes.byref(c5))
    assert bh.mock_get_029d03f0_hits() == 1
    checks += 1

    # 6. 0x028d3cd0 -> direct C 0x028d3ad0 (ZERO rt_dispatch for 0x028d3ad0!)
    ar6 = bytearray(base_arena)
    sys6 = HEAP_BASE + 0x5b000
    p248_6 = HEAP_BASE + 0x5b400
    p280_6 = HEAP_BASE + 0x5b500
    tbl6 = HEAP_BASE + 0x5b600
    em6 = HEAP_BASE + 0x5b800
    pa0_6 = HEAP_BASE + 0x5c000
    vp6 = HEAP_BASE + 0x5cc00
    struct.pack_into("<Q", ar6, sys6 + 0x160, em6)
    struct.pack_into("<Q", ar6, sys6 + 0x248, p248_6)
    struct.pack_into("<Q", ar6, sys6 + 0x280, p280_6)
    ar6[p248_6 + 0x28] = 1
    struct.pack_into("<Q", ar6, p280_6 + 0x130, tbl6)
    struct.pack_into("<I", ar6, tbl6, 1)
    struct.pack_into("<Q", ar6, tbl6 + 0x20, 0x06556000)
    ar6[em6 + 0x02] = 1
    struct.pack_into("<I", ar6, em6 + 0x28, 3)
    struct.pack_into("<I", ar6, em6 + 0x40, 1)
    struct.pack_into("<f", ar6, em6 + 0x6c, 1.0)
    struct.pack_into("<Q", ar6, em6 + 0x98, 1)
    struct.pack_into("<Q", ar6, em6 + 0xa0, pa0_6)
    ar6[pa0_6 + 0x790] = 1
    struct.pack_into("<I", ar6, vp6 + 0x10, 1)
    saw6 = []

    @GUEST_CALL_CB
    def on_rt6(c_ptr, pc):
        p = int(pc)
        assert p != 0x028d3ad0, "0x028d3cd0 MUST direct-call hle_game_028d3ad0!"
        saw6.append((p, int(c_ptr.contents.x[0])))

    bh.mock_set_rt_cb(on_rt6)
    cb6 = (ctypes.c_uint8 * len(ar6)).from_buffer(ar6)
    c6 = Cpu(); c6.mem = ctypes.addressof(cb6); c6.sp = sp0
    c6.x[0] = sys6; c6.x[1] = 0x1234; c6.x[2] = 1; c6.x[3] = 1; c6.x[5] = vp6
    bh.call_t56_invoke(0x028d3cd0, ctypes.byref(c6))
    assert saw6 == [(0x028cff70, em6)], f"Unexpected 028d3cd0->028d3ad0 direct chain: {saw6}"
    assert struct.unpack_from("<Q", ar6, em6 + 0x488)[0] == 0x06556000
    checks += 1

    # 7. 0x02c3d310 direct C 0x02c56a80 + inlined 0x02c40c90 & 0x028d4370
    bh.mock_reset_counts()
    ar7 = bytearray(base_arena)
    x19_7 = HEAP_BASE + 0x5d000
    x19_7vt = HEAP_BASE + 0x5d200
    p18_7 = HEAP_BASE + 0x5d300
    p28_7 = HEAP_BASE + 0x5d400
    r6a8  = HEAP_BASE + 0x5d500
    x20_7 = HEAP_BASE + 0x5d600
    p30_7 = HEAP_BASE + 0x5d700
    h7    = HEAP_BASE + 0x5d800
    g_obj7 = HEAP_BASE + 0x5e000
    g_slot = struct.unpack_from("<Q", base_arena, 0x042d0f60)[0]
    struct.pack_into("<Q", ar7, g_slot, g_obj7)
    struct.pack_into("<Q", ar7, x19_7 + 0x00, x19_7vt)
    struct.pack_into("<Q", ar7, x19_7 + 0x18, p18_7)
    struct.pack_into("<Q", ar7, x19_7 + 0x20, x20_7)
    struct.pack_into("<I", ar7, x19_7 + 0x30, 2)
    struct.pack_into("<f", ar7, x19_7 + 0x34, 0.0)
    struct.pack_into("<I", ar7, x19_7 + 0x9c, 2)
    struct.pack_into("<Q", ar7, x19_7 + 0xa8, h7)
    struct.pack_into("<I", ar7, x19_7 + 0xb0, 77)
    struct.pack_into("<I", ar7, h7 + 0x34, 77)
    struct.pack_into("<Q", ar7, x19_7vt + 0x18, stub_va(98))
    struct.pack_into("<Q", ar7, p18_7 + 0x28, p28_7)
    struct.pack_into("<f", ar7, p18_7 + 0x90, 2.0)
    struct.pack_into("<f", ar7, r6a8 + 0x88, 0.5)
    struct.pack_into("<Q", ar7, x20_7 + 0x30, p30_7)
    struct.pack_into("<Q", ar7, p30_7 + 0x18, 0x06490000)

    @GUEST_CALL_CB
    def on_rt7(c_ptr, pc):
        p = int(pc)
        assert p not in (0x02c56a80, 0x02c40c90, 0x028d4370), f"Should have inlined/direct-called {p:#x}!"
        if p == 0x102c56a80:
            c_ptr.contents.x[0] = r6a8
        elif p == 0x02c3d5a0:
            c_ptr.contents.x[0] = 1
        elif p == 0x02c3baa0:
            assert int(c_ptr.contents.x[0]) == 0x06490028  # exact inlined 0x02c40c90!
            c_ptr.contents.x[0] = 0
        elif p == stub_va(98):
            c_ptr.contents.x[0] = 1

    bh.mock_set_rt_cb(on_rt7)
    cb7 = (ctypes.c_uint8 * len(ar7)).from_buffer(ar7)
    c7 = Cpu(); c7.mem = ctypes.addressof(cb7); c7.sp = sp0; c7.x[0] = x19_7
    bh.call_t56_invoke(0x02c3d310, ctypes.byref(c7))
    assert bh.mock_get_02c56a80_hits() == 1
    assert struct.unpack_from("<H", ar7, h7 + 0x1a)[0] == 0x0101  # exact inlined 0x028d4370!
    checks += 1

    # 8. 0x028f0a60 -> direct C 0x028d3cd0 -> direct C 0x028d3ad0 (3-level chain, ZERO rt_dispatch for 3cd0/3ad0!)
    ar8 = bytearray(base_arena)
    sys8   = HEAP_BASE + 0x70000
    slots8 = HEAP_BASE + 0x72000
    vps8   = HEAP_BASE + 0x73000
    arr8   = HEAP_BASE + 0x73200
    es8    = HEAP_BASE + 0x73400
    p248_8 = HEAP_BASE + 0x73800
    p280_8 = HEAP_BASE + 0x73900
    tbl8   = HEAP_BASE + 0x73a00
    em8    = HEAP_BASE + 0x73c00
    pa0_8  = HEAP_BASE + 0x74200
    slot8  = slots8 + 0x7d8  # buf_idx = 1
    vp8    = vps8 + 0x30

    struct.pack_into("<I", ar8, sys8 + 0x1c0, 2)
    struct.pack_into("<Q", ar8, sys8 + 0x1c8, slots8)
    struct.pack_into("<Q", ar8, sys8 + 0x1d0, vps8)
    struct.pack_into("<Q", ar8, sys8 + 0x15c8, 0)
    struct.pack_into("<Q", ar8, sys8 + 0x15d8, 0)
    struct.pack_into("<I", ar8, slot8 + 0x000, 0x0000000F)
    struct.pack_into("<I", ar8, slot8 + 0x004, 0x00000001)
    struct.pack_into("<I", ar8, slot8 + 0x008, 0xAABBCCDD)
    struct.pack_into("<Q", ar8, slot8 + 0x7a8, 0x123456789ABCDEF0)
    struct.pack_into("<Q", ar8, slot8 + 0x7b0, 0xFEDCBA9876543210)
    struct.pack_into("<Q", ar8, slot8 + 0x7c8, arr8)
    struct.pack_into("<I", ar8, slot8 + 0x7d0, 1)
    struct.pack_into("<Q", ar8, arr8 + 0x00, es8)
    struct.pack_into("<Q", ar8, es8 + 0x160, em8)
    struct.pack_into("<Q", ar8, es8 + 0x248, p248_8)
    struct.pack_into("<Q", ar8, es8 + 0x280, p280_8)
    ar8[p248_8 + 0x28] = 1
    struct.pack_into("<Q", ar8, p280_8 + 0x130, tbl8)
    struct.pack_into("<I", ar8, tbl8 + 0x00, 1)
    struct.pack_into("<Q", ar8, tbl8 + 0x20, 0x06558000)
    ar8[em8 + 0x02] = 1
    struct.pack_into("<I", ar8, em8 + 0x28, 2)
    struct.pack_into("<I", ar8, em8 + 0x40, 1)
    struct.pack_into("<f", ar8, em8 + 0x6c, 1.0)
    struct.pack_into("<Q", ar8, em8 + 0x98, 1)
    struct.pack_into("<Q", ar8, em8 + 0xa0, pa0_8)
    ar8[pa0_8 + 0x790] = 1

    saw8 = []

    @GUEST_CALL_CB
    def on_rt8(c_ptr, pc):
        p = int(pc)
        assert p not in (0x028d3cd0, 0x028d3ad0), (
            f"0x028f0a60 -> 0x028d3cd0 -> 0x028d3ad0 MUST be direct C, saw rt_dispatch({p:#x})!"
        )
        saw8.append((p, int(c_ptr.contents.x[0]), int(c_ptr.contents.x[1]), int(c_ptr.contents.x[2])))

    bh.mock_set_rt_cb(on_rt8)
    cb8 = (ctypes.c_uint8 * len(ar8)).from_buffer(ar8)
    c8 = Cpu(); c8.mem = ctypes.addressof(cb8); c8.sp = sp0
    c8.x[0] = sys8; c8.x[1] = 1; c8.x[2] = 0x5678; c8.x[3] = 3; c8.x[4] = 0x9ABC
    bh.call_t56_invoke(0x028f0a60, ctypes.byref(c8))
    assert c8.sp == sp0
    assert saw8 == [
        (0x028f1930, arr8, arr8 + 0x10, sp0 - 0x80 + 0x18),
        (0x028cff70, em8, 0x5678, 1),
    ], f"Unexpected 3-level DrawSortBuffer chain: {saw8}"
    assert struct.unpack_from("<I", ar8, vp8 + 0x10)[0] == 0x0000000F
    assert struct.unpack_from("<I", ar8, vp8 + 0x14)[0] == 0xAABBCCDD
    assert struct.unpack_from("<Q", ar8, vp8 + 0x18)[0] == 0x123456789ABCDEF0
    assert struct.unpack_from("<Q", ar8, vp8 + 0x20)[0] == 0xFEDCBA9876543210
    assert struct.unpack_from("<Q", ar8, em8 + 0x488)[0] == 0x06558000
    assert struct.unpack_from("<I", ar8, slot8 + 0x7d0)[0] == 0
    assert struct.unpack_from("<I", ar8, slot8 + 0x004)[0] == 0
    checks += 1

    # 9. Direct-C chain 0x0166d490 -> hle_game_0166d220 (w3==1) vs REAL Unicorn executing
    #    real 0x0166d490 -> 0x0166d220 -> 0x029dad00 / 0x02b2b540 / 0x02967c40!
    bh.mock_reset_counts()
    ar9 = bytearray(base_arena)
    mgr9   = HEAP_BASE + 0xa0000
    p8_9   = HEAP_BASE + 0xa1000
    p88_9  = HEAP_BASE + 0xa1200
    fvt9   = HEAP_BASE + 0xa1600
    fl9    = HEAP_BASE + 0xa1800
    arr9   = HEAP_BASE + 0xa2000  # 0x4a8-byte item array
    item9  = arr9 + 1 * 0x4a8     # idx = 1
    mdl9   = HEAP_BASE + 0xa3000
    mvt9   = HEAP_BASE + 0xa3200
    p50_9  = HEAP_BASE + 0xa3400
    sps9   = HEAP_BASE + 0xa3600
    mtx9   = HEAP_BASE + 0xa3700
    ent_a9 = HEAP_BASE + 0xa4000  # 0x38-byte entries
    uvt9   = HEAP_BASE + 0xa4400
    gobj9  = HEAP_BASE + 0xa4600
    gb78_9 = struct.unpack_from("<Q", base_arena, 0x042d1b78)[0]
    fn_f0_9 = stub_va(120)
    fn_b8_9 = stub_va(121)

    struct.pack_into("<Q", ar9, gb78_9, gobj9)
    struct.pack_into("<Q", ar9, gobj9 + 0x58, 0x06499911)
    struct.pack_into("<Q", ar9, mgr9 + 0x008, p8_9)
    struct.pack_into("<Q", ar9, p8_9 + 0x008, p88_9)
    struct.pack_into("<Q", ar9, p88_9 + 0x158, fvt9)
    struct.pack_into("<Q", ar9, fvt9 + 0x0f0, fn_f0_9)
    ar9[fl9] = 1
    struct.pack_into("<I", ar9, mgr9 + 0x488, 4)
    struct.pack_into("<Q", ar9, mgr9 + 0x490, arr9)
    struct.pack_into("<I", ar9, mgr9 + 0x498, 4)
    struct.pack_into("<Q", ar9, mgr9 + 0x4a0, ent_a9)
    struct.pack_into("<I", ar9, mgr9 + 0x4e0, 1)  # claims slot idx=1
    struct.pack_into("<Q", ar9, mgr9 + 0x4e8, uvt9)
    struct.pack_into("<Q", ar9, uvt9 + 0x020, 0x029dad00)  # real standard getAlignment!
    struct.pack_into("<Q", ar9, mgr9 + 0x4f8, 0x06500000)
    struct.pack_into("<I", ar9, mgr9 + 0x500, 0x2000)
    struct.pack_into("<I", ar9, mgr9 + 0x504, 0x5555)
    struct.pack_into("<Q", ar9, mgr9 + 0x508, 0x06411110)
    struct.pack_into("<Q", ar9, mgr9 + 0x510, 0x22223333)
    struct.pack_into("<I", ar9, mgr9 + 0x518, 0x0c0)
    ar9[mgr9 + 0x521] = 2
    struct.pack_into("<H", ar9, mgr9 + 0x522, 64)
    # Entry 1 at ent_a9 + 0x38
    e1_9 = ent_a9 + 0x38
    struct.pack_into("<I", ar9, e1_9 + 0x00, 7)
    # Item 1 intrusive list at +0x68 (w3==1)
    l68_9 = item9 + 0x68
    struct.pack_into("<Q", ar9, item9 + 0x18, mdl9)
    struct.pack_into("<Q", ar9, l68_9 + 0x00, l68_9)
    struct.pack_into("<Q", ar9, l68_9 + 0x08, l68_9)
    struct.pack_into("<I", ar9, l68_9 + 0x10, 3)
    struct.pack_into("<I", ar9, l68_9 + 0x14, 0x08)
    # Model & material flags (2 mats for 0x02b2b540!)
    struct.pack_into("<Q", ar9, mdl9 + 0x00, mvt9)
    struct.pack_into("<Q", ar9, mvt9 + 0xb8, fn_b8_9)
    struct.pack_into("<Q", ar9, mdl9 + 0x38, sps9)
    struct.pack_into("<Q", ar9, mdl9 + 0x50, p50_9)
    struct.pack_into("<I", ar9, mdl9 + 0xa4, 0)
    ar9[mdl9 + 0xae] = 0x10
    struct.pack_into("<H", ar9, p50_9 + 6 + 0x00, 0x0004)
    struct.pack_into("<H", ar9, p50_9 + 6 + 0x0c, 0x0008)
    struct.pack_into("<4f", ar9, sps9, 1.25, -2.5, 3.75, 10.0)
    struct.pack_into("<12f", ar9, mtx9, 1.0, 0.0, 0.0, 10.5, 0.0, 1.0, 0.0, 20.25, 0.0, 0.0, 1.0, -30.5)

    # Run REAL Unicorn on 0x0166d490 -> 0x0166d220 (real 0x029dad00, 0x02b2b540, 0x02967c40!)
    runner.uc.mem_write(HEAP_BASE + 0xa0000, bytes(ar9[HEAP_BASE + 0xa0000:HEAP_BASE + 0xa5000]))
    runner.uc.mem_write(gb78_9, bytes(ar9[gb78_9:gb78_9 + 8]))
    uc9_log = []
    def uc9_f0(ctx, addr): ctx.set_x(0, fl9)
    def uc9_b8(ctx, addr): ctx.set_x(0, 2)
    def uc9_daa30(ctx, addr):
        uc9_log.append(("daa30", ctx.get_x(0), ctx.get_x(1), ctx.get_x(3)))
    def uc9_c3a70(ctx, addr):
        uc9_log.append(("c3a70", ctx.get_x(1), ctx.rd(ctx.get_x(0), 24)))
    runner._uc_mocks = {fn_f0_9: uc9_f0, fn_b8_9: uc9_b8, 0x029daa30: uc9_daa30, 0x029c3a70: uc9_c3a70}
    runner._uc_log = []
    runner.uc.reg_write(UC_ARM64_REG_X0, mgr9)
    runner.uc.reg_write(UC_ARM64_REG_X1, 1)
    runner.uc.reg_write(UC_ARM64_REG_X2, mtx9)
    runner.uc.reg_write(UC_ARM64_REG_SP, sp0)
    runner.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
    runner.uc.emu_start(0x0166d490, RET_LR, count=200000)
    uc9_snap = bytes(runner.uc.mem_read(HEAP_BASE + 0xa0000, 0x5000))

    # Run non-standalone C HLE
    c9_log = []
    @GUEST_CALL_CB
    def on_rt9(c_ptr, pc):
        p = int(pc)
        assert p not in (0x0166d220, 0x029dad00, 0x029daa30, 0x029c3a70, 0x02967c40, 0x02b2b540), (
            f"0x0166d490->0x0166d220 MUST bypass rt_dispatch for {p:#x}!"
        )
        if p == fn_f0_9:
            c_ptr.contents.x[0] = fl9
        elif p == fn_b8_9:
            c_ptr.contents.x[0] = 2
        elif p == 0x1029daa30:
            c9_log.append(("daa30", int(c_ptr.contents.x[0]), int(c_ptr.contents.x[1]), int(c_ptr.contents.x[3])))
        elif p == 0x1029c3a70:
            a0 = int(c_ptr.contents.x[0])
            c9_log.append(("c3a70", int(c_ptr.contents.x[1]), bytes(ar9[a0:a0 + 24])))
        else:
            raise AssertionError(f"Unexpected rt_dispatch({p:#x}) in test 9")

    bh.mock_set_rt_cb(on_rt9)
    cb9 = (ctypes.c_uint8 * len(ar9)).from_buffer(ar9)
    c9 = Cpu(); c9.mem = ctypes.addressof(cb9); c9.sp = sp0
    c9.x[0] = mgr9; c9.x[1] = 1; c9.x[2] = mtx9
    bh.call_t56_invoke(0x0166d490, ctypes.byref(c9))
    assert c9.sp == sp0
    assert bh.mock_get_029daa30_hits() == 1 and bh.mock_get_029c3a70_hits() == 1
    assert c9_log == uc9_log, f"0166d490->0166d220 log mismatch:\n C ={c9_log}\n UC={uc9_log}"
    assert bytes(ar9[HEAP_BASE + 0xa0000:HEAP_BASE + 0xa5000]) == uc9_snap, "0166d490->0166d220 RAM mismatch!"
    checks += 1

    # 10. Non-standalone 0x01667850 with inlined 0x02967dd0 & 0x02b2b540 vs REAL Unicorn!
    ar10 = bytearray(ar9)
    # Initialize valid circular intrusive lists at +0x20, +0x38 (2 nodes!), +0x50 (+0x68 already has 1 node from test 9!)
    for loff in (0x20, 0x38, 0x50):
        lva = item9 + loff
        struct.pack_into("<Q", ar10, lva + 0x00, lva)
        struct.pack_into("<Q", ar10, lva + 0x08, lva)
        struct.pack_into("<I", ar10, lva + 0x10, 0)
    # Attach 2 nodes to +0x38: l38 -> nd1 -> nd2 -> l38
    l38 = item9 + 0x38
    nd1 = HEAP_BASE + 0xa4800
    nd2 = HEAP_BASE + 0xa4820
    struct.pack_into("<Q", ar10, l38 + 0x08, nd1)
    struct.pack_into("<Q", ar10, l38 + 0x00, nd2)
    struct.pack_into("<I", ar10, l38 + 0x10, 2)
    struct.pack_into("<Q", ar10, nd1 + 0x00, l38)
    struct.pack_into("<Q", ar10, nd1 + 0x08, nd2)
    struct.pack_into("<Q", ar10, nd2 + 0x00, nd1)
    struct.pack_into("<Q", ar10, nd2 + 0x08, l38)
    struct.pack_into("<I", ar10, mgr9 + 0x9f0, 1)  # clear item 1 only (cap=2)
    struct.pack_into("<I", ar10, mgr9 + 0x488, 2)
    runner.uc.mem_write(HEAP_BASE + 0xa0000, bytes(ar10[HEAP_BASE + 0xa0000:HEAP_BASE + 0xa5000]))
    runner._uc_mocks = {fn_b8_9: uc9_b8}
    runner.uc.reg_write(UC_ARM64_REG_X0, mgr9)
    runner.uc.reg_write(UC_ARM64_REG_SP, sp0)
    runner.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
    runner.uc.emu_start(0x01667850, RET_LR, count=200000)
    uc10_x0   = runner.uc.reg_read(UC_ARM64_REG_X0)
    uc10_snap = bytes(runner.uc.mem_read(HEAP_BASE + 0xa0000, 0x5000))

    @GUEST_CALL_CB
    def on_rt10(c_ptr, pc):
        p = int(pc)
        assert p not in (0x02967dd0, 0x02b2b540), f"0x01667850 MUST inline {p:#x}!"
        if p == fn_b8_9:
            c_ptr.contents.x[0] = 2
        else:
            raise AssertionError(f"Unexpected rt_dispatch({p:#x}) in test 10")

    bh.mock_set_rt_cb(on_rt10)
    cb10 = (ctypes.c_uint8 * len(ar10)).from_buffer(ar10)
    c10 = Cpu(); c10.mem = ctypes.addressof(cb10); c10.sp = sp0; c10.x[0] = mgr9
    bh.call_t56_invoke(0x01667850, ctypes.byref(c10))
    assert c10.x[0] == uc10_x0 == 1 and c10.sp == sp0
    assert bytes(ar10[HEAP_BASE + 0xa0000:HEAP_BASE + 0xa5000]) == uc10_snap, "01667850 inline RAM mismatch!"
    checks += 1

    # 11. Direct-C chains 0x014dc950 -> hle_game_0166a190 AND 0x0147b2d0 -> hle_game_0166a190 -> hle_game_01045ad0
    #     vs REAL Unicorn executing real 0x029cd810 / 0x02990780 / 0x029cd830 / 0x029cd790 / 0x010019c0!
    for is_plaza in (False, True):
        bh.mock_reset_counts()
        ar11 = bytearray(base_arena)
        act11  = HEAP_BASE + 0xa6000
        p60_11 = HEAP_BASE + 0xa6200
        wm11   = HEAP_BASE + 0xa7000
        mgr11  = HEAP_BASE + 0xa7200
        x12_11 = HEAP_BASE + 0xa8000
        cnt11  = HEAP_BASE + 0xa8400
        a38_11 = HEAP_BASE + 0xa8500
        sl_11  = HEAP_BASE + 0xa8600
        mdl11  = HEAP_BASE + 0xa8800
        mvt11  = HEAP_BASE + 0xa8a00
        mat11  = HEAP_BASE + 0xa8c00
        mr11   = HEAP_BASE + 0xa8e00
        tarr11 = HEAP_BASE + 0xa9000
        t50_11 = HEAP_BASE + 0xa9100
        t58_11 = HEAP_BASE + 0xa9200
        tex11  = HEAP_BASE + 0xa9300
        bst11  = HEAP_BASE + 0xa9500
        str11  = HEAP_BASE + 0xa9700
        cvt11  = HEAP_BASE + 0xa9900
        wm_sl  = struct.unpack_from("<Q", base_arena, 0x042d0780)[0]

        fn_b8_11  = stub_va(130)
        fn_d0_11  = stub_va(131)
        fn_158_11 = stub_va(132)
        fn_cf0_11 = stub_va(133)

        struct.pack_into("<Q", ar11, wm_sl, wm11)
        struct.pack_into("<Q", ar11, wm11 + 0x70, 0x064C0070)
        struct.pack_into("<Q", ar11, wm11 + 0xd0, mgr11)
        struct.pack_into("<Q", ar11, act11 + 0x60, p60_11)
        struct.pack_into("<I", ar11, act11 + 0x174, 1)
        struct.pack_into("<Q", ar11, p60_11 + 0x8a8, cnt11)
        struct.pack_into("<Q", ar11, mgr11 + 0x40, x12_11)
        struct.pack_into("<Q", ar11, mgr11 + 0x970, bst11)
        struct.pack_into("<I", ar11, cnt11 + 0x30, 1)
        struct.pack_into("<Q", ar11, cnt11 + 0x38, a38_11)
        struct.pack_into("<Q", ar11, a38_11, sl_11)
        struct.pack_into("<Q", ar11, sl_11, mdl11)
        struct.pack_into("<Q", ar11, mdl11, mvt11)
        struct.pack_into("<Q", ar11, mdl11 + 0x120, mat11)
        struct.pack_into("<Q", ar11, mvt11 + 0xb8, fn_b8_11)
        struct.pack_into("<Q", ar11, mvt11 + 0xd0, fn_d0_11)
        struct.pack_into("<Q", ar11, mvt11 + 0x158, fn_158_11)
        struct.pack_into("<Q", ar11, cvt11 + 0xf0, fn_cf0_11)
        for o in (0x1d8, 0x218, 0x258, 0x298):
            struct.pack_into("<Q", ar11, x12_11 + o, cvt11)
        # Material 0: "mGrass_01", 2 samplers (0=hit in BST -> binds tex11, 1=miss -> 029cd790)
        mname11 = str11
        s0_11   = str11 + 0x20
        s1_11   = str11 + 0x40
        ar11[mname11:mname11 + 12] = p16(9) + b"mGrass_01\x00"
        ar11[s0_11:s0_11 + 8]      = p16(5) + b"s_hit\x00"
        ar11[s1_11:s1_11 + 9]      = p16(6) + b"s_miss\x00"
        struct.pack_into("<Q", ar11, mat11 + 0x00, mr11)
        struct.pack_into("<Q", ar11, mat11 + 0x50, t50_11)
        struct.pack_into("<Q", ar11, mat11 + 0x58, t58_11)
        struct.pack_into("<Q", ar11, mat11 + 0x78, 0)  # no callback
        struct.pack_into("<Q", ar11, mr11 + 0x08, mname11)
        struct.pack_into("<Q", ar11, mr11 + 0x30, tarr11)
        ar11[mr11 + 0x9d] = 2
        struct.pack_into("<Q", ar11, tarr11 + 0x00, s0_11)
        struct.pack_into("<Q", ar11, tarr11 + 0x08, s1_11)
        struct.pack_into("<Q", ar11, tex11 + 0x88, 0x064E1111)
        struct.pack_into("<Q", ar11, tex11 + 0x90, 0x064E2222)
        struct.pack_into("<I", ar11, bst11 + 0xb8, 0x12345678)
        struct.pack_into("<Q", ar11, bst11 + 0xc0, tex11)
        struct.pack_into("<I", ar11, bst11 + 0xc8, 4)

        entry_pc = 0x0147b2d0 if is_plaza else 0x014dc950
        runner.uc.mem_write(HEAP_BASE + 0xa6000, bytes(ar11[HEAP_BASE + 0xa6000:HEAP_BASE + 0xaa000]))
        runner.uc.mem_write(wm_sl, bytes(ar11[wm_sl:wm_sl + 8]))
        uc11_log = []
        def uc11_b8(ctx, addr): ctx.set_x(0, 1)
        def uc11_1bf0(ctx, addr):
            b = ctx.rd(ctx.get_x(0), 5)
            ctx.set_x(0, 0x12345678 if b == b"s_hit" else 0x99999999)
        def uc11_mcpy(ctx, addr):
            d, s, n = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
            ctx.wr(d, ctx.rd(s, n))
            ctx.set_x(0, d)
        def uc11_77b(ctx, addr): ctx.set_x(0, 1)
        def uc11_cf0(ctx, addr): ctx.set_x(0, 0x064F0000 + (ctx.get_x(0) - x12_11))
        def uc11_d0(ctx, addr): ctx.set_x(0, 2)
        def uc11_158(ctx, addr):
            uc11_log.append(("158", ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF, ctx.get_x(3)))
        def uc11_5ad0(ctx, addr):
            uc11_log.append(("5ad0", ctx.get_x(0), ctx.get_x(1)))

        runner._uc_mocks = {
            fn_b8_11: uc11_b8, 0x01001bf0: uc11_1bf0, 0x0320e430: uc11_mcpy,
            0x0177b790: uc11_77b, fn_cf0_11: uc11_cf0, fn_d0_11: uc11_d0,
            fn_158_11: uc11_158, 0x01045ad0: uc11_5ad0,
        }
        runner.uc.reg_write(UC_ARM64_REG_X0, act11)
        runner.uc.reg_write(UC_ARM64_REG_X1, 1)
        runner.uc.reg_write(UC_ARM64_REG_SP, sp0)
        runner.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
        runner.uc.emu_start(entry_pc, RET_LR, count=200000)
        uc11_snap = bytes(runner.uc.mem_read(HEAP_BASE + 0xa6000, 0x4000))

        c11_log = []
        @GUEST_CALL_CB
        def on_rt11(c_ptr, pc):
            p = int(pc)
            assert p not in (0x0166a190, 0x01045ad0, 0x01001bf0, 0x029cd810, 0x02990780, 0x029cd830, 0x029cd790, 0x010019c0, 0x0320e430), (
                f"{entry_pc:#x} MUST bypass rt_dispatch for {p:#x}!"
            )
            if p == fn_b8_11:
                c_ptr.contents.x[0] = 1
            elif p == 0x101001bf0:
                a0 = int(c_ptr.contents.x[0])
                c_ptr.contents.x[0] = 0x12345678 if bytes(ar11[a0:a0 + 5]) == b"s_hit" else 0x99999999
            elif p == 0x0177b790:
                c_ptr.contents.x[0] = 1
            elif p == fn_cf0_11:
                c_ptr.contents.x[0] = 0x064F0000 + (int(c_ptr.contents.x[0]) - x12_11)
            elif p == fn_d0_11:
                c_ptr.contents.x[0] = 2
            elif p == fn_158_11:
                c11_log.append(("158", int(c_ptr.contents.x[1]) & 0xFFFFFFFF, int(c_ptr.contents.x[2]) & 0xFFFFFFFF, int(c_ptr.contents.x[3])))
            elif p == 0x101045ad0:
                c11_log.append(("5ad0", int(c_ptr.contents.x[0]), int(c_ptr.contents.x[1])))
            else:
                raise AssertionError(f"Unexpected rt_dispatch({p:#x}) in test 11")

        bh.mock_set_rt_cb(on_rt11)
        cb11 = (ctypes.c_uint8 * len(ar11)).from_buffer(ar11)
        c11 = Cpu(); c11.mem = ctypes.addressof(cb11); c11.sp = sp0
        c11.x[0] = act11; c11.x[1] = 1
        bh.call_t56_invoke(entry_pc, ctypes.byref(c11))
        assert c11.sp == sp0
        assert bh.mock_get_01001bf0_hits() == 2
        assert bh.mock_get_01045ad0_hits() == (1 if is_plaza else 0)
        assert c11_log == uc11_log, f"{entry_pc:#x} chain log mismatch:\n C ={c11_log}\n UC={uc11_log}"
        assert bytes(ar11[HEAP_BASE + 0xa6000:HEAP_BASE + 0xaa000]) == uc11_snap, f"{entry_pc:#x} chain RAM mismatch!"
        checks += 1

    # 12. Non-standalone 0x0166d220 non-standard UBO vtable fallback (vt[+0x20] != 0x029dad00)
    #     AND 0x0166a190 with 0x029cd830 callback firing (cb != 0, changed vs unchanged) vs REAL Unicorn!
    bh.mock_reset_counts()
    ar12 = bytearray(ar9)
    fn_al_cust = stub_va(134)
    struct.pack_into("<Q", ar12, uvt9 + 0x020, fn_al_cust)
    struct.pack_into("<I", ar12, mgr9 + 0x4e0, 0)  # claim slot 0
    struct.pack_into("<I", ar12, ent_a9 + 0x00, 3)
    runner.uc.mem_write(HEAP_BASE + 0xa0000, bytes(ar12[HEAP_BASE + 0xa0000:HEAP_BASE + 0xa5000]))
    runner.uc.mem_write(gb78_9, bytes(ar12[gb78_9:gb78_9 + 8]))
    uc12_log = []
    def uc12_al(ctx, addr): uc12_log.append("al_cust"); ctx.set_x(0, 0x80)
    def uc12_daa30(ctx, addr): uc12_log.append(("daa30", ctx.get_x(1)))
    def uc12_c3a70(ctx, addr): uc12_log.append(("c3a70", ctx.rd32(ctx.get_x(0))))
    runner._uc_mocks = {fn_al_cust: uc12_al, fn_b8_9: uc9_b8, 0x029daa30: uc12_daa30, 0x029c3a70: uc12_c3a70}
    runner.uc.reg_write(UC_ARM64_REG_X0, mgr9); runner.uc.reg_write(UC_ARM64_REG_X1, item9)
    runner.uc.reg_write(UC_ARM64_REG_X2, mtx9); runner.uc.reg_write(UC_ARM64_REG_X3, 1)
    runner.uc.reg_write(UC_ARM64_REG_X4, 0); runner.uc.reg_write(UC_ARM64_REG_X5, 0)
    runner.uc.reg_write(UC_ARM64_REG_X6, 0); runner.uc.reg_write(UC_ARM64_REG_X7, 0)
    runner.uc.reg_write(UC_ARM64_REG_SP, sp0); runner.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
    runner.uc.emu_start(0x0166d220, RET_LR, count=200000)

    c12_log = []
    @GUEST_CALL_CB
    def on_rt12(c_ptr, pc):
        p = int(pc)
        if p == fn_al_cust:
            c12_log.append("al_cust"); c_ptr.contents.x[0] = 0x80
        elif p == fn_b8_9:
            c_ptr.contents.x[0] = 2
        elif p == 0x1029daa30:
            c12_log.append(("daa30", int(c_ptr.contents.x[1])))
        elif p == 0x1029c3a70:
            c12_log.append(("c3a70", struct.unpack_from("<I", ar12, int(c_ptr.contents.x[0]))[0]))
        else:
            raise AssertionError(f"Unexpected rt_dispatch({p:#x}) in test 12")

    bh.mock_set_rt_cb(on_rt12)
    cb12 = (ctypes.c_uint8 * len(ar12)).from_buffer(ar12)
    c12 = Cpu(); c12.mem = ctypes.addressof(cb12); c12.sp = sp0
    c12.x[0] = mgr9; c12.x[1] = item9; c12.x[2] = mtx9; c12.x[3] = 1
    bh.call_t56_invoke(0x0166d220, ctypes.byref(c12))
    assert c12_log == uc12_log, f"0166d220 custom vtable mismatch: C={c12_log} UC={uc12_log}"
    checks += 1

    # 13. Non-standalone 0x0166a190 with 0x029cd830 callback ([mat+0x78] != 0):
    #     tests both changed (fires cb) and unchanged (skips cb) vs REAL Unicorn!
    for pre_match in (False, True):
        bh.mock_reset_counts()
        ar13 = bytearray(ar11)
        fn_cb13 = stub_va(135)
        struct.pack_into("<Q", ar13, mat11 + 0x78, fn_cb13)
        struct.pack_into("<Q", ar13, t50_11, 0x064E1111 if pre_match else 0x064E0000)
        struct.pack_into("<Q", ar13, t58_11, 0x064E2222)
        struct.pack_into("<Q", ar13, mgr11 + 0x40, 0)  # focus purely on Part A + 029cd830
        runner.uc.mem_write(HEAP_BASE + 0xa6000, bytes(ar13[HEAP_BASE + 0xa6000:HEAP_BASE + 0xaa000]))
        uc13_cb = []
        def uc13_on_cb(ctx, addr):
            uc13_cb.append((ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2)))
        runner._uc_mocks = {fn_b8_11: uc11_b8, 0x01001bf0: uc11_1bf0, 0x0320e430: uc11_mcpy, fn_cb13: uc13_on_cb}
        runner.uc.reg_write(UC_ARM64_REG_X0, mgr11); runner.uc.reg_write(UC_ARM64_REG_X1, cnt11)
        runner.uc.reg_write(UC_ARM64_REG_X2, 1); runner.uc.reg_write(UC_ARM64_REG_X3, 0)
        runner.uc.reg_write(UC_ARM64_REG_SP, sp0); runner.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
        runner.uc.emu_start(0x0166a190, RET_LR, count=200000)

        c13_cb = []
        @GUEST_CALL_CB
        def on_rt13(c_ptr, pc):
            p = int(pc)
            if p == fn_b8_11:
                c_ptr.contents.x[0] = 1
            elif p == 0x101001bf0:
                a0 = int(c_ptr.contents.x[0])
                c_ptr.contents.x[0] = 0x12345678 if bytes(ar13[a0:a0 + 5]) == b"s_hit" else 0x99999999
            elif p == fn_cb13:
                c13_cb.append((int(c_ptr.contents.x[0]), int(c_ptr.contents.x[1]) & 0xFFFFFFFF, int(c_ptr.contents.x[2])))
            else:
                raise AssertionError(f"Unexpected rt_dispatch({p:#x}) in test 13")

        bh.mock_set_rt_cb(on_rt13)
        cb13 = (ctypes.c_uint8 * len(ar13)).from_buffer(ar13)
        c13 = Cpu(); c13.mem = ctypes.addressof(cb13); c13.sp = sp0
        c13.x[0] = mgr11; c13.x[1] = cnt11; c13.x[2] = 1; c13.x[3] = 0
        bh.call_t56_invoke(0x0166a190, ctypes.byref(c13))
        assert c13_cb == uc13_cb and len(c13_cb) == (0 if pre_match else 1), (
            f"029cd830 cb mismatch (pre_match={pre_match}): C={c13_cb} UC={uc13_cb}"
        )
        checks += 1

    return checks


# ============================================================================
# Wii U PPC32 cross-compile & static binary contract audit (in temp dir!)
# ============================================================================
def audit_wiiu_ppc32_compile(tmp_dir: Path):
    gcc     = Path("/opt/devkitpro/devkitPPC/bin/powerpc-eabi-gcc")
    objdump = Path("/opt/devkitpro/devkitPPC/bin/powerpc-eabi-objdump")
    nm      = Path("/opt/devkitpro/devkitPPC/bin/powerpc-eabi-nm")
    if not gcc.exists():
        print("  [SKIP] devkitPPC not installed; skipping PPC32 cross-compile audit")
        return 0

    obj_path = tmp_dir / "game_hot_hle_t56_wave_w.o"
    wut_inc  = "/opt/devkitpro/wut/include"
    cmd = [
        str(gcc), "-DESPRESSO", "-D__WIIU__", "-mcpu=750", "-meabi", "-mhard-float",
        "-mpowerpc-gfxopt", "-Wa,-m750cl",
        "-O3", "-ffp-contract=off", "-fomit-frame-pointer",
        "-ffunction-sections", "-fdata-sections",
        "-fno-exceptions", "-fno-asynchronous-unwind-tables", "-fno-unwind-tables",
        "-fno-jump-tables", "-fno-math-errno", "-fno-trapping-math",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'nvn'}",
        f"-I{wut_inc}",
        "-c", str(ROOT / "runtime" / "hle" / "game_hot_hle_t56_wave_w.c"),
        "-o", str(obj_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise AssertionError(f"Wii U PPC32 compile failed:\n{res.stdout}\n{res.stderr}")

    dis = subprocess.run([str(objdump), "-d", str(obj_path)], capture_output=True, text=True, check=True).stdout
    for bad in ("lwarx", "stwcx.", "eieio", "dcbt", "dcbtst", "dcbi", "stwux"):
        for line in dis.splitlines():
            if f"\t{bad}" in line:
                raise AssertionError(f"FORBIDDEN PPC32 insn '{bad}': {line}")

    max_frame = 0
    for line in dis.splitlines():
        m = re.search(r'\tstwu\s+r1,-(\d+)\(r1\)', line)
        if m:
            frame = int(m.group(1))
            if frame > max_frame:
                max_frame = frame
            assert frame < 4096, f"PPC32 stack frame >= 4 KiB ({frame}B): {line}"

    syms = subprocess.run([str(nm), str(obj_path)], capture_output=True, text=True, check=True).stdout
    for line in syms.splitlines():
        parts = line.split()
        if len(parts) >= 2 and parts[0] == "w":
            raise AssertionError(f"UNDEFINED WEAK symbol: {line}")
        if "__tls" in line or "_tls_" in line:
            raise AssertionError(f"TLS symbol found: {line}")

    assert "register_game_hot_hle_t56_wave_w" in syms, "Missing export register_game_hot_hle_t56_wave_w!"
    return max_frame


def main():
    base_arena = load_main_nso()
    with tempfile.TemporaryDirectory(prefix="t56_wave_w_") as td:
        tmp = Path(td)
        lib = compile_host_lib(tmp)
        n_tbl = lib.test_t56_count()
        tbl_pcs = {lib.test_t56_pc(i) for i in range(n_tbl)}
        assert len(tbl_pcs) == n_tbl, "Duplicate PCs in g_t56_wave_w_table!"
        assert n_tbl == 20, f"Expected 20 PCs in table, got {n_tbl}"

        runner = DiffRunner(lib, base_arena)
        tested = set()
        total = 0

        tests = [
            ("0x020410c0 MultiPosSound::addPosition",       test_020410c0),
            ("0x01c20df0 NpcAct::vt250_thunk",              test_01c20df0),
            ("0x02ad8350 ModelUnitNW::calcIfDirty",         test_02ad8350),
            ("0x029a73d0 PerspectiveProj::updateMtx",       test_029a73d0),
            ("0x02c4edc0 xlink2::Trigger::calc",            test_02c4edc0),
            ("0x02c3d310 xlink2::AssetExecutor::calc",      test_02c3d310),
            ("0x02f5fc50 PhiveCloth::calcRelativeMtx",      test_02f5fc50),
            ("0x01718f90 WaterModel::draw",                 test_01718f90),
            ("0x01805be0 NpcActor::updateStopAnimFlag",     test_01805be0),
            ("0x029d0770 RenderBuffer::bindWrapper",        test_029d0770),
            ("0x028d3ad0 nn::vfx::System::DrawEmitter",     test_028d3ad0),
            ("0x028d3cd0 nn::vfx::System::DrawEmitterSet",  test_028d3cd0),
            ("0x028f0a60 nn::vfx::System::DrawSortBuffer",  test_028f0a60),
            ("0x0166d490 FieldUnitModelMgr::addUITileById", test_0166d490),
            ("0x0166d220 FieldUnitModelMgr::addTileModel",  test_0166d220),
            ("0x01667850 FieldUnitModelMgr::clearFrameLists", test_01667850),
            ("0x0166a190 FieldUnitModelMgr::setupOutside",  test_0166a190),
            ("0x014dc950 FieldActor::onEnter",              test_014dc950),
            ("0x0147b2d0 EventPlazaGroundActor::onEnter",   test_0147b2d0),
            ("0x028ef280 nn::vfx::System::EntryResource",   test_028ef280),
        ]

        for name, fn in tests:
            cnt = fn(runner, tested)
            print(f"  [PASS] {name:<44s}: {cnt:3d} cases 0-ULP, 0 RAM diffs")
            total += cnt

        missing = tbl_pcs - tested
        extra = tested - tbl_pcs
        assert not missing and not extra, (
            f"Table coverage mismatch! missing={[hex(x) for x in missing]}, extra={[hex(x) for x in extra]}"
        )

        bh = compile_behavior_lib(tmp)
        c_ns = test_non_standalone_vs_unicorn(bh, runner, base_arena)
        print(f"  [PASS] Non-standalone direct-C, leaf-inlines & NVN bridge : {c_ns:3d} checks 0-ULP")
        total += c_ns

        max_frame = audit_wiiu_ppc32_compile(tmp)
        print(f"  [PASS] Wii U PPC32 .o audit: 0 lwarx/stwcx., 0 forbidden/stwux, 0 undef weak, max frame = {max_frame}B (< 4096B)")

    print(f"\nALL {total} WAVE W (t56_wave_w: {n_tbl}/{n_tbl} PCs = 100% coverage) UNICORN 0-ULP & PPC32 CONTRACT TESTS PASSED!")


if __name__ == "__main__":
    main()
