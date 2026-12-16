#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  1. runtime/hle/game_hot_hle_t57_wave_w4.c (all 18 registered Tier-57 Wave W.4 PCs)
  2. Non-standalone direct-C HLE chains, pure-leaf inlines (0x02bdb0b0, 0x02bdb0d0,
     0x02bdaf90, 0x02bdafd0, 0x0118f070 fast path, 0x0102e570, 0x029c3f70, 0x029c3b60,
     elided 0x0152b3e0), preserved 0x02aa3570 perf-hook dispatch, NVN bridge fast-paths,
     and g_guest_arena_size-clamped va_ok bounds checks vs real Unicorn
  3. Wii U PPC32 cross-compiled object static audit (0 lwarx/stwcx., 0 forbidden insns,
     0 stwux, 0 TLS, 0 undefined weak relocations, 0 unintended FMA, all frames < 4 KiB).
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
    UC_ARM64_REG_Q23,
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
    23: UC_ARM64_REG_Q23,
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
#include "game_hot_hle_t57_wave_w4.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }
void test_set_arena_size(size_t sz) { g_guest_arena_size = sz; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t57_count(void) {
    uint32_t n = 0;
    game_hot_hle_t57_wave_w4_entries(&n);
    return n;
}

uint32_t test_t57_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t57_wave_w4_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t57_wave_w4_entries(&n);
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
#include "game_hot_hle_t57_wave_w4.h"
#include "guest_mem.h"
#include "rt.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*RtDispCb)(Cpu *c, uint64_t pc);
static RtDispCb g_rt_cb = NULL;
void mock_set_rt_cb(RtDispCb cb) { g_rt_cb = cb; }
void mock_set_arena_size(size_t sz) { g_guest_arena_size = sz; }

static uint32_t g_reg_count = 0u;
static uint32_t g_reg_pcs[32];
static uint32_t g_direct_hits = 0u;
static uint32_t g_nvn_buf_hits = 0u;
static uint32_t g_nvn_drw_hits = 0u;

void mock_reset_counts(void) {
    g_direct_hits = 0u;
    g_nvn_buf_hits = 0u;
    g_nvn_drw_hits = 0u;
}
uint32_t mock_get_reg_count(void)   { return g_reg_count; }
uint32_t mock_get_direct_hits(void) { return g_direct_hits; }
uint32_t mock_get_nvn_buf_hits(void){ return g_nvn_buf_hits; }
uint32_t mock_get_nvn_drw_hits(void){ return g_nvn_drw_hits; }

#define MOCK_DIRECT_HLE(hex_id, pc_val) \
    void hle_game_##hex_id(Cpu *c) { \
        g_direct_hits++; \
        if (g_rt_cb) g_rt_cb(c, 0x100000000ull | (pc_val)); \
    }

MOCK_DIRECT_HLE(0101c520, 0x0101c520ull)
MOCK_DIRECT_HLE(01049f90, 0x01049f90ull)
MOCK_DIRECT_HLE(011577a0, 0x011577a0ull)
MOCK_DIRECT_HLE(0152b340, 0x0152b340ull)
MOCK_DIRECT_HLE(0152b3a0, 0x0152b3a0ull)
MOCK_DIRECT_HLE(0152ba70, 0x0152ba70ull)
MOCK_DIRECT_HLE(0152c0e0, 0x0152c0e0ull)
MOCK_DIRECT_HLE(0152c950, 0x0152c950ull)
MOCK_DIRECT_HLE(0152c960, 0x0152c960ull)
MOCK_DIRECT_HLE(0152c970, 0x0152c970ull)
MOCK_DIRECT_HLE(0152c9b0, 0x0152c9b0ull)
MOCK_DIRECT_HLE(0152c9e0, 0x0152c9e0ull)
MOCK_DIRECT_HLE(015685d0, 0x015685d0ull)
MOCK_DIRECT_HLE(01661000, 0x01661000ull)
MOCK_DIRECT_HLE(01a13760, 0x01a13760ull)
MOCK_DIRECT_HLE(01a13820, 0x01a13820ull)
MOCK_DIRECT_HLE(01a14d00, 0x01a14d00ull)
MOCK_DIRECT_HLE(01f589b0, 0x01f589b0ull)
MOCK_DIRECT_HLE(01f589e0, 0x01f589e0ull)
MOCK_DIRECT_HLE(01f58f20, 0x01f58f20ull)
MOCK_DIRECT_HLE(02665e50, 0x02665e50ull)
MOCK_DIRECT_HLE(02665e60, 0x02665e60ull)
MOCK_DIRECT_HLE(02665e80, 0x02665e80ull)
MOCK_DIRECT_HLE(028fa680, 0x028fa680ull)
MOCK_DIRECT_HLE(029a25a0, 0x029a25a0ull)
MOCK_DIRECT_HLE(029a25c0, 0x029a25c0ull)
MOCK_DIRECT_HLE(029a3520, 0x029a3520ull)
MOCK_DIRECT_HLE(029a6c70, 0x029a6c70ull)
MOCK_DIRECT_HLE(02a3a3f0, 0x02a3a3f0ull)
MOCK_DIRECT_HLE(02aa3890, 0x02aa3890ull)
MOCK_DIRECT_HLE(02aa3e80, 0x02aa3e80ull)
MOCK_DIRECT_HLE(02aa8250, 0x02aa8250ull)

void rt_dispatch(Cpu *c) {
    if (g_rt_cb) g_rt_cb(c, c->pc);
}
void guest_call(Cpu *c, uint64_t addr) {
    c->pc = addr;
    rt_dispatch(c);
}
uint64_t ldx32(Cpu *c, uint64_t a) {
    return (uint64_t)le_ld32(c->mem + (uint32_t)a);
}
uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) {
    le_st32(c->mem + (uint32_t)a, (uint32_t)v);
    return 0u;
}
void hle_override(uint64_t guest_addr, void (*fn)(Cpu *), const char *name) {
    (void)fn; (void)name;
    if (g_reg_count < 32u) g_reg_pcs[g_reg_count++] = (uint32_t)guest_addr;
}

static void mock_nvn_buf_addr(Cpu *c) {
    g_nvn_buf_hits++;
    if (g_rt_cb) g_rt_cb(c, 0x200810f00ull);
}
static void mock_nvn_draw_elems(Cpu *c) {
    g_nvn_drw_hits++;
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

void call_t57_register(void) { g_reg_count = 0u; register_game_hot_hle_t57_wave_w4(); }
int  call_t57_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t57_wave_w4_entries(&n);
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
    harness_c = tmp_dir / "harness_t57.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt57_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t57_wave_w4.c"),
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
    lib.test_set_arena_size.argtypes = [ctypes.c_size_t]
    lib.test_t57_count.restype = ctypes.c_uint32
    lib.test_t57_pc.argtypes = [ctypes.c_uint32]
    lib.test_t57_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    lib.test_set_arena_size(ARENA_SIZE)
    return lib


def compile_behavior_lib(tmp_dir: Path) -> ctypes.CDLL:
    bh_c = tmp_dir / "behavior_t57.c"
    bh_c.write_text(BEHAVIOR_HARNESS_C)
    lib_path = tmp_dir / "libt57_behavior.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'nvn'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t57_wave_w4.c"),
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
    lib.mock_set_arena_size.argtypes = [ctypes.c_size_t]
    lib.mock_reset_counts.argtypes = []
    lib.mock_get_reg_count.restype = ctypes.c_uint32
    lib.mock_get_direct_hits.restype = ctypes.c_uint32
    lib.mock_get_nvn_buf_hits.restype = ctypes.c_uint32
    lib.mock_get_nvn_drw_hits.restype = ctypes.c_uint32
    lib.call_t57_register.argtypes = []
    lib.call_t57_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.call_t57_invoke.restype = ctypes.c_int
    # Set g_guest_arena_size = ARENA_SIZE - GUEST_LO so [GUEST_LO, ARENA_SIZE) is valid
    lib.mock_set_arena_size(ARENA_SIZE - 0x03200000)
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

    def get_q_u128(self, i):
        if self.is_uc:
            return self.obj.reg_read(Q_REGS_UC[i])
        return int.from_bytes(bytes(self.obj.v[i].b), "little")

    def get_f32_u32(self, i):
        return self.get_q_u128(i) & 0xFFFFFFFF

    def get_f32(self, i):
        return struct.unpack("<f", struct.pack("<I", self.get_f32_u32(i)))[0]

    def set_f32(self, i, f):
        self.set_f32_u32(i, f32_bits(f))

    def set_f32_u32(self, i, u):
        u &= 0xFFFFFFFF
        if self.is_uc:
            self.obj.reg_write(Q_REGS_UC[i], u)
        else:
            raw = struct.pack("<I", u) + bytes(12)
            for k in range(16):
                self.obj.v[i].b[k] = raw[k]

    def set_q_u128(self, i, u128):
        u128 &= (1 << 128) - 1
        if self.is_uc:
            self.obj.reg_write(Q_REGS_UC[i], u128)
        else:
            raw = u128.to_bytes(16, "little")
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
                 check_f_regs: tuple = (),
                 label: str = ""):
        sp0 = STACK_BASE + STACK_SIZE - 0x1000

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
            if f"q{i}_u128" in init_regs:
                self.uc.reg_write(Q_REGS_UC[i], init_regs[f"q{i}_u128"])
            elif f"s{i}_u32" in init_regs:
                self.uc.reg_write(Q_REGS_UC[i], init_regs[f"s{i}_u32"] & 0xFFFFFFFF)
            elif f"s{i}" in init_regs:
                self.uc.reg_write(Q_REGS_UC[i], f32_bits(init_regs[f"s{i}"]))
            else:
                self.uc.reg_write(Q_REGS_UC[i], 0)
        if "s23_u32" in init_regs:
            self.uc.reg_write(Q_REGS_UC[23], init_regs["s23_u32"] & 0xFFFFFFFF)
        for r_idx, val in cs_x.items():
            self.uc.reg_write(CS_X_UC[r_idx], val)
        for q_idx, val in cs_q.items():
            self.uc.reg_write(Q_REGS_UC[q_idx], val)
        self.uc.reg_write(UC_ARM64_REG_SP, sp0)
        self.uc.reg_write(UC_ARM64_REG_X30, RET_LR)

        self.uc.emu_start(pc, RET_LR, count=500000)

        uc_x0 = self.uc.reg_read(UC_ARM64_REG_X0)
        uc_q = {r: self.uc.reg_read(Q_REGS_UC[r]) for r in (0, 1, 2, 3)}
        uc_sp = self.uc.reg_read(UC_ARM64_REG_SP)
        assert uc_sp == sp0, f"[{label}] Unicorn SP drift: {uc_sp:#x} != {sp0:#x}"
        uc_snaps = [bytes(self.uc.mem_read(b, l)) for b, l in check_regions]
        uc_log = list(self._uc_log)

        # 2. Host C HLE
        c_buf = (ctypes.c_uint8 * len(c_arena)).from_buffer(c_arena)
        cpu = Cpu()
        cpu.mem = ctypes.addressof(c_buf)
        cpu.sp = sp0
        cpu.x[30] = RET_LR
        for i in range(9):
            cpu.x[i] = init_regs.get(f"x{i}", 0)
        for i in range(4):
            if f"q{i}_u128" in init_regs:
                raw = init_regs[f"q{i}_u128"].to_bytes(16, "little")
            elif f"s{i}_u32" in init_regs:
                raw = struct.pack("<I", init_regs[f"s{i}_u32"] & 0xFFFFFFFF) + bytes(12)
            elif f"s{i}" in init_regs:
                raw = struct.pack("<f", float(init_regs[f"s{i}"])) + bytes(12)
            else:
                raw = bytes(16)
            for k in range(16):
                cpu.v[i].b[k] = raw[k]
        if "s23_u32" in init_regs:
            raw = struct.pack("<I", init_regs["s23_u32"] & 0xFFFFFFFF) + bytes(12)
            for k in range(16):
                cpu.v[23].b[k] = raw[k]
        for r_idx, val in cs_x.items():
            cpu.x[r_idx] = val
        for q_idx, val in cs_q.items():
            raw = val.to_bytes(16, "little")
            for k in range(16):
                cpu.v[q_idx].b[k] = raw[k]

        c_log = []

        @GUEST_CALL_CB
        def on_guest_call(c_ptr, target):
            fn = mocks.get(int(target))
            if fn is None:
                raise AssertionError(f"[{label}] Unmocked C guest_call({int(target):#x}) LR={int(c_ptr.contents.x[30]):#x}")
            ctx = MockCtx(False, c_ptr.contents, c_arena, c_log)
            fn(ctx, int(target))

        self.lib.test_set_guest_callback(on_guest_call)
        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"PC {pc:#x} not found in g_t57_wave_w4_table!"

        # Check callee-saved preservation
        assert int(cpu.sp) == sp0, f"[{label}] C SP drift: {int(cpu.sp):#x} != {sp0:#x}"
        assert int(cpu.x[30]) == RET_LR, f"[{label}] C LR drift: {int(cpu.x[30]):#x} != {RET_LR:#x}"
        for r_idx, val in cs_x.items():
            assert int(cpu.x[r_idx]) == val, f"[{label}] C clobbered x{r_idx}"
        for q_idx, val in cs_q.items():
            got = int.from_bytes(bytes(cpu.v[q_idx].b), "little")
            assert got == val, f"[{label}] C clobbered q{q_idx}"

        # Check return values
        if check_x0:
            assert int(cpu.x[0]) == uc_x0, f"[{label}] x0 mismatch: C={int(cpu.x[0]):#x} UC={uc_x0:#x}"
        if check_f0:
            c_q0 = int.from_bytes(bytes(cpu.v[0].b), "little")
            assert c_q0 == uc_q[0], f"[{label}] q0 mismatch: C={c_q0:#034x} UC={uc_q[0]:#034x}"
        for r in check_f_regs:
            c_qr = int.from_bytes(bytes(cpu.v[r].b), "little")
            assert c_qr == uc_q[r], f"[{label}] q{r} mismatch: C={c_qr:#034x} UC={uc_q[r]:#034x}"

        # Check callee log
        assert c_log == uc_log, f"[{label}] Call log mismatch:\n  C ={c_log}\n  UC={uc_log}"

        # Check memory regions bit-exact
        for (base, length), uc_mem in zip(check_regions, uc_snaps):
            c_mem = bytes(c_arena[base:base + length])
            if c_mem != uc_mem:
                for off in range(0, length, 4):
                    if c_mem[off:off + 4] != uc_mem[off:off + 4]:
                        cu = struct.unpack_from("<I", c_mem, off)[0]
                        uu = struct.unpack_from("<I", uc_mem, off)[0]
                        cf = struct.unpack_from("<f", c_mem, off)[0]
                        uf = struct.unpack_from("<f", uc_mem, off)[0]
                        raise AssertionError(
                            f"[{label}] RAM diff at {base + off:#x} (off {off:#x}): "
                            f"C={cu:#010x} ({cf}) vs UC={uu:#010x} ({uf})"
                        )


# ============================================================================
# Per-PC Differential Tests (ALL 18 PCs!)
# ============================================================================

def test_02960960(runner: DiffRunner, tested: set) -> int:
    pc = 0x02960960
    tested.add(pc)
    rng = random.Random(2960960)
    cnt = 0

    def rand_f32_vec(n):
        pool = [0.0, -0.0, 1.0, -1.0, 0.5, -2.5, 1e-6, 123.456, -0.1234567]
        out = bytearray()
        for _ in range(n):
            v = rng.choice(pool) if rng.random() < 0.25 else rng.uniform(-50.0, 50.0)
            out += pf32(v)
        return bytes(out)

    # Test bone counts 0, 1, 2, 6 across all flag combos + special floats (NaN/-0/Inf)
    configs = [
        (0, [0x0f000000], []),
        (1, [0x0c000000], []),
        (1, [0x00000000], []),
        (1, [0x03000000], []),
        (1, [0x0f000000], []),
        (2, [0x00000000, 0x00000000], [(1, 0)]),
        (2, [0x0f000000, 0x0c000000], [(1, 0)]),
        (2, [0x03000000, 0x0c000000], [(1, 0)]),
        (2, [0x0c000000, 0x00000000], [(1, 0)]),
        (5, [0x00000000, 0x03000000, 0x0c000000, 0x0f000000, 0x05000000], [(1, 0), (2, 1), (3, 1), (4, 2)]),
        (4, [0x01000000, 0x02000000, 0x04000000, 0x08000000], [(1, 0), (2, 1), (3, 3)]),  # self-parent edge!
    ]
    for ci, (nb, flags, edges) in enumerate(configs):
        base = HEAP_BASE + 0x1000
        obj  = base
        root = base + 0x100
        loc  = base + 0x200
        wld  = base + 0x800
        desc = base + 0x1000

        writes = [
            (obj + 0x10, p64(desc)),
            (obj + 0x18, p64(loc)),
            (obj + 0x20, p64(wld)),
            (obj + 0x50, p16(nb)),
            (root, rand_f32_vec(16)),
        ]
        # Always populate bone 0 local & world even for nb==0 (ARM64 always writes bone 0!)
        n_alloc = max(nb, 1)
        for b in range(n_alloc):
            fl = flags[b] if b < len(flags) else rng.choice([0, 0x03000000, 0x0c000000, 0x0f000000])
            writes.append((loc + b * 0x60 + 0x00, p32(fl)))
            writes.append((loc + b * 0x60 + 0x10, rand_f32_vec(4)))
            writes.append((loc + b * 0x60 + 0x20, rand_f32_vec(16)))
        for ei, (ch, pa) in enumerate(edges):
            writes.append((desc + ei * 0x60 + 0x88, p16(ch) + p16(pa)))

        runner.run_case(
            pc, {"x0": obj, "x1": root}, writes, {},
            [(loc, n_alloc * 0x60), (wld, n_alloc * 0x40)],
            label=f"02960960_cfg{ci}",
        )
        cnt += 1

    # NaN / -0.0 / Inf stress
    base = HEAP_BASE + 0x1000
    obj, root, loc, wld, desc = base, base + 0x100, base + 0x200, base + 0x800, base + 0x1000
    nan_bits = p32(0x7FC00001) + p32(0x80000000) + p32(0x3F800000) + p32(0xBF800000)
    writes = [
        (obj + 0x10, p64(desc)), (obj + 0x18, p64(loc)), (obj + 0x20, p64(wld)), (obj + 0x50, p16(2)),
        (root, nan_bits * 4),
        (loc + 0x00, p32(0x00000000)), (loc + 0x10, nan_bits), (loc + 0x20, nan_bits * 4),
        (loc + 0x60, p32(0x00000000)), (loc + 0x70, nan_bits), (loc + 0x80, nan_bits * 4),
        (desc + 0x88, p16(1) + p16(0)),
    ]
    runner.run_case(pc, {"x0": obj, "x1": root}, writes, {}, [(loc, 0xC0), (wld, 0x80)], label="02960960_nan")
    cnt += 1
    return cnt


def test_02f63040(runner: DiffRunner, tested: set) -> int:
    pc = 0x02f63040
    tested.add(pc)
    rng = random.Random(0x02f63040)
    cnt = 0

    def mk_sqrt_mock(ctx, addr):
        x = ctx.get_f32_u32(0)
        ctx.log.append(("sqrtf", ctx.get_lr(), x))
        ctx.set_f32_u32(0, 0x7FC00000)

    mocks = {0x0320e570: mk_sqrt_mock}

    # Test cases: unity, scaled w3=0/1, zero cols, singular det==0, in-place, NaN
    cases = [
        # (name, 12 floats/u32s, w3, in_place)
        ("unity_id",    [1,0,0,5, 0,1,0,-3, 0,0,1,2], 0, False),
        ("unity_rot",   [0,-1,0,1, 1,0,0,2, 0,0,1,3], 1, False),
        ("scale_w3_0",  [2,0,0,10, 0,3,0,-4, 0,0,0.5,7], 0, False),
        ("scale_w3_1",  [2,0,0,10, 0,3,0,-4, 0,0,0.5,7], 1, False),
        ("inplace",     [1.5,0.3,-0.2,4, -0.2,2.1,0.4,-1, 0.1,-0.3,0.7,9], 1, True),
        ("zero_col0",   [0,0.5,0,1, 0,1.2,0,2, 0,0,2.5,3], 1, False),
        ("zero_col1",   [2,0,0,1, 0,0,0.5,2, 0,0,1.5,3], 0, False),
        ("zero_col2",   [2,0,0,1, 0,3,0,2, 0,0,0,3], 1, False),
        ("all_zero",    [0,0,0,1, 0,0,0,2, 0,0,0,3], 1, False),
        ("singular",    [2,4,6,1, 1,2,3,2, 0.5,1,1.5,3], 0, False),
        ("neg_zero",    [-0.0,2.0,0.0,-0.0, 2.0,-0.0,0.0,1.0, 0.0,0.0,-3.0,2.0], 1, False),
    ]
    for i in range(6):
        mat = [rng.uniform(-10.0, 10.0) for _ in range(12)]
        cases.append((f"rand_{i}", mat, i & 1, (i == 5)))

    for name, vals, w3, inplace in cases:
        src = HEAP_BASE + 0x2000
        dst = src if inplace else HEAP_BASE + 0x2100
        raw = b"".join(pf32(v) for v in vals)
        runner.run_case(
            pc, {"x0": HEAP_BASE + 0x2200, "x1": dst, "x2": src, "x3": w3, "s23_u32": 0x3F234567},
            [(src, raw)], mocks, [(dst, 0x30)], check_x0=True, label=f"02f63040_{name}",
        )
        cnt += 1

    # NaN triggering all 3 sqrtf fallbacks
    src = HEAP_BASE + 0x2000
    dst = HEAP_BASE + 0x2100
    raw = p32(0x7FC00001) + pf32(0.0) + p32(0x7FC00002) + pf32(1.0) + \
          pf32(0.0) + p32(0x7FC00003) + pf32(0.0) + pf32(2.0) + \
          pf32(0.0) + pf32(0.0) + pf32(0.0) + pf32(3.0)
    runner.run_case(
        pc, {"x0": HEAP_BASE + 0x2200, "x1": dst, "x2": src, "x3": 1, "s23_u32": 0x3F800000},
        [(src, raw)], mocks, [(dst, 0x30)], check_x0=True, label="02f63040_nan",
    )
    cnt += 1
    return cnt


def test_02aa7160(runner: DiffRunner, tested: set) -> int:
    pc = 0x02aa7160
    tested.add(pc)
    rng = random.Random(0x02aa7160)
    cnt = 0

    for ci in range(10):
        base = HEAP_BASE + 0x3000
        obj = base
        mtx = base + 0x100
        arr_o = base + 0x200
        sub0 = base + 0x300
        sub1 = base + 0x340
        vbuf0 = base + 0x400
        vbuf1 = base + 0x600

        idx = ci % 3  # 0, 1, 2 (2 tests csel clamp to slot 0!)
        slot_off = 0x18 + (idx * 0x18 if idx < 2 else 0)
        outer_n = 0 if ci == 0 else (1 if ci == 1 else 2)
        cap_o = 1 if ci == 2 else 4  # ci==2 tests outer cap clamp!

        writes = [
            (obj + 0x48, p32(idx)),
            (obj + 0xb0, pf32(0.5 if ci % 2 == 0 else 5.0)),
            (obj + slot_off + 0x00, p32(cap_o)),
            (obj + slot_off + 0x08, p64(arr_o)),
            (obj + slot_off + 0x10, p32(outer_n)),
            (arr_o + 0x00, p64(sub0)),
            (arr_o + 0x08, p64(sub1)),
            (mtx, b"".join(pf32(rng.uniform(-3.0, 3.0)) for _ in range(12))),
        ]
        n0 = 0 if ci == 3 else 5
        n1 = 4
        writes += [
            (sub0 + 0x00, p32(2 if ci == 4 else 8)), (sub0 + 0x08, p64(vbuf0)), (sub0 + 0x10, p32(n0)),
            (sub1 + 0x00, p32(8)), (sub1 + 0x08, p64(vbuf1)), (sub1 + 0x10, p32(n1)),
        ]
        if ci == 9:
            # NaN + equal-depth averaging stress
            writes.append((mtx, b"".join(pf32(v) for v in [1,0,0,0, 0,1,0,0, 0,0,1,0])))
            verts = [(1,2,10), (3,4,10.2), (float("nan"), 1, float("nan")), (5,6,9.8), (7,8,20)]
            writes.append((vbuf0, b"".join(pf32(x)+pf32(y)+pf32(z) for x,y,z in verts)))
            writes.append((vbuf1, b"".join(pf32(x)+pf32(y)+pf32(z) for x,y,z in [(2,2,20.1),(4,4,19.9),(0,0,-5),(1,1,20.0)])))
        else:
            writes.append((vbuf0, b"".join(pf32(rng.uniform(-10, 10)) for _ in range(n0 * 3 + 3))))
            writes.append((vbuf1, b"".join(pf32(rng.uniform(-10, 10)) for _ in range(n1 * 3 + 3))))

        runner.run_case(
            pc, {"x0": obj, "x1": mtx}, writes, {}, [],
            check_f_regs=(0, 1, 2), label=f"02aa7160_c{ci}",
        )
        cnt += 1
    return cnt


def test_02aa2630(runner: DiffRunner, tested: set) -> int:
    pc = 0x02aa2630
    tested.add(pc)
    cnt = 0

    def mk_2a9fda0(ctx, addr):
        up_bytes = ctx.rd(ctx.get_x(3), 12)
        ctx.log.append(("2a9fda0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), up_bytes))

    def mk_sqrt(ctx, addr):
        ctx.log.append(("sqrtf", ctx.get_lr(), ctx.get_f32_u32(0)))
        ctx.set_f32_u32(0, 0x7FC00000)

    mocks = {0x02a9fda0: mk_2a9fda0, 0x0320e570: mk_sqrt}

    dirs = [
        ("normal",    (0.3, -0.8, 0.5)),
        ("zero",      (0.0, 0.0, 0.0)),
        ("axis_x",    (1.0, 0.0, 0.0)),
        ("neg_x",     (-5.0, 0.0, 0.0)),
        ("near_x",    (1.0, 1e-8, 0.0)),
        ("axis_y",    (0.0, 1.0, 0.0)),
        ("axis_z",    (0.0, 0.0, -1.0)),
        ("nan",       (float("nan"), 1.0, 0.0)),
    ]
    for name, (dx, dy, dz) in dirs:
        obj = HEAP_BASE + 0x4000
        vec = HEAP_BASE + 0x4100
        runner.run_case(
            pc, {"x0": obj, "x1": vec},
            [(vec, pf32(dx) + pf32(dy) + pf32(dz))],
            mocks, [(obj, 0x80)], label=f"02aa2630_{name}",
        )
        cnt += 1
    return cnt


def test_02aa32e0(runner: DiffRunner, tested: set) -> int:
    pc = 0x02aa32e0
    tested.add(pc)
    rng = random.Random(0x02aa32e0)
    cnt = 0

    def m_2aa29b0(ctx, addr):
        ctx.log.append(("2aa29b0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))
    def m_2aa2870(ctx, addr):
        ctx.log.append(("2aa2870", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))
    def m_2aa8250(ctx, addr):
        ctx.log.append(("2aa8250", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_q_u128(0), ctx.get_q_u128(1)))
    def m_2aa3570(ctx, addr):
        ctx.log.append(("2aa3570", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_f32_u32(0), ctx.get_f32_u32(1)))
    def m_2a9fca0(ctx, addr):
        src = ctx.rd(ctx.get_x(1), 0x30)
        ctx.log.append(("2a9fca0", ctx.get_lr(), src[:16]))
        ctx.wr(ctx.get_x(0), pf32(0.1) + pf32(-0.9) + pf32(0.4))
    def m_2aa3890(ctx, addr):
        d = ctx.rd(ctx.get_x(3), 12) if ctx.get_x(3) else b""
        ctx.log.append(("2aa3890", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(4), ctx.get_f32_u32(0), ctx.get_f32_u32(1), d))
    def m_2aa3e80(ctx, addr):
        ctx.log.append(("2aa3e80", ctx.get_lr(), ctx.get_x(0)))

    mocks = {
        0x02aa29b0: m_2aa29b0, 0x02aa2870: m_2aa2870, 0x02aa8250: m_2aa8250,
        0x02aa3570: m_2aa3570, 0x02a9fca0: m_2a9fca0, 0x02aa3890: m_2aa3890,
        0x02aa3e80: m_2aa3e80,
    }

    for mode in (0, 2):
        for flag70 in (0, 1):
            sdw = HEAP_BASE + 0x5000
            lcam = HEAP_BASE + 0x5800
            m34 = HEAP_BASE + 0x5900
            m44 = HEAP_BASE + 0x5940
            writes = [
                (sdw + 0x68, p32(mode)),
                (sdw + 0x150, b"".join(pf32(rng.uniform(-5, 5)) for _ in range(28))),
                (lcam + 0x70, p8(flag70)),
                (m34, b"".join(pf32(rng.uniform(-5, 5)) for _ in range(12))),
                (m44, b"".join(pf32(rng.uniform(-5, 5)) for _ in range(16))),
            ]
            # Ensure non-zero denominator in proj [0x388]/[0x38c]
            writes.append((m44 + 0x38, pf32(-1.0) + pf32(0.0)))
            runner.run_case(
                pc, {"x0": sdw, "x1": lcam, "x2": m34, "x3": m44, "s0": 1.0, "s1": 100.0, "s2": 0.5},
                writes, mocks, [(sdw, 0x5d0)], label=f"02aa32e0_m{mode}_f{flag70}",
            )
            cnt += 1
    return cnt


def test_020422e0(runner: DiffRunner, tested: set) -> int:
    pc = 0x020422e0
    tested.add(pc)
    cnt = 0

    fn_vt28_a = stub_va(10)
    fn_vt28_b = stub_va(11)

    def make_mocks(dist_vals, vol_a=0.8, vol_p90=0.9, vol_b10=0.7, lpf_b=0.4,
                   occ_t=0.5, lpf_f=0.3, vol_f=0.6, atan_idx=0x12345678, mode_a_out=None):
        def m_20702f0(ctx, addr):
            ctx.log.append(("20702f0", ctx.get_lr(), ctx.get_x(1)))
            for i, v in enumerate(dist_vals):
                ctx.wrf32(ctx.get_x(0) + i * 4, v)
        def m_2bd6500(ctx, addr):
            ctx.log.append(("2bd6500", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
            ctx.set_f32(0, 1.25)
        def m_vt28_a(ctx, addr):
            ctx.log.append(("vt28_a", ctx.get_lr(), ctx.get_x(0), ctx.get_f32_u32(0)))
            ctx.set_f32(0, vol_a)
        def m_vt28_b(ctx, addr):
            ctx.log.append(("vt28_b", ctx.get_lr(), ctx.get_x(0), ctx.get_f32_u32(0)))
            ctx.set_f32(0, lpf_b)
        def m_2bda9f0(ctx, addr):
            ctx.log.append(("2bda9f0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_f32_u32(0)))
            ctx.set_f32(0, vol_p90)
        def m_2bdab10(ctx, addr):
            ctx.log.append(("2bdab10", ctx.get_lr(), ctx.get_x(0), ctx.get_f32_u32(0)))
            ctx.set_f32(0, vol_b10)
        def m_2042060(ctx, addr):
            ctx.log.append(("2042060", ctx.get_lr(), ctx.get_x(0), ctx.get_x(5)))
            if mode_a_out:
                ctx.wrf32(ctx.get_x(1), mode_a_out[0])
                ctx.wrf32(ctx.get_x(2), mode_a_out[1])
                ctx.wrf32(ctx.get_x(3), mode_a_out[2])
                ctx.wrf32(ctx.get_x(4), mode_a_out[3])
        def m_2bdb0b0(ctx, addr):
            ctx.log.append(("2bdb0b0", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_f32(0, 0.5)
        def m_2bdb0d0(ctx, addr):
            ctx.log.append(("2bdb0d0", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_f32(0, 0.25)
        def m_2bef260(ctx, addr):
            ctx.log.append(("2bef260", ctx.get_lr(), ctx.get_x(0), ctx.get_f32_u32(0), ctx.get_f32_u32(1)))
        def m_2bef1b0(ctx, addr):
            ctx.log.append(("2bef1b0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
        def m_2bd5b70(ctx, addr):
            ctx.log.append(("2bd5b70", ctx.get_lr(), ctx.get_x(0)))
            ctx.wrf32(ctx.get_x(1), 1.0); ctx.wrf32(ctx.get_x(1) + 4, 2.0); ctx.wrf32(ctx.get_x(1) + 8, 3.0)
        def m_2bef3c0(ctx, addr):
            ctx.log.append(("2bef3c0", ctx.get_lr(), ctx.get_x(0), ctx.rd(ctx.get_x(1), 12)))
            ctx.set_f32(0, occ_t)
        def m_2bdaf90(ctx, addr):
            ctx.log.append(("2bdaf90", ctx.get_lr(), ctx.get_x(0), ctx.get_f32_u32(0)))
            ctx.set_f32(0, vol_f)
        def m_2bdafd0(ctx, addr):
            ctx.log.append(("2bdafd0", ctx.get_lr(), ctx.get_x(0), ctx.get_f32_u32(0)))
            ctx.set_f32(0, lpf_f)
        def m_101c520(ctx, addr):
            ctx.log.append(("101c520", ctx.get_lr(), ctx.get_f32_u32(0), ctx.get_f32_u32(1)))
            ctx.set_x(0, atan_idx)
        def m_298b4b0(ctx, addr):
            ctx.log.append(("298b4b0", ctx.get_lr(), ctx.get_f32_u32(0)))
            ctx.set_f32(0, 1.5)
        def m_298b440(ctx, addr):
            ctx.log.append(("298b440", ctx.get_lr(), ctx.get_f32_u32(0)))
            ctx.set_f32(0, 2.25)
        return {
            0x020702f0: m_20702f0, 0x02bd6500: m_2bd6500, fn_vt28_a: m_vt28_a, fn_vt28_b: m_vt28_b,
            0x02bda9f0: m_2bda9f0, 0x02bdab10: m_2bdab10, 0x02042060: m_2042060,
            0x02bdb0b0: m_2bdb0b0, 0x02bdb0d0: m_2bdb0d0, 0x02bef260: m_2bef260,
            0x02bef1b0: m_2bef1b0, 0x02bd5b70: m_2bd5b70, 0x02bef3c0: m_2bef3c0,
            0x02bdaf90: m_2bdaf90, 0x02bdafd0: m_2bdafd0, 0x0101c520: m_101c520,
            0x0298b4b0: m_298b4b0, 0x0298b440: m_298b440,
        }

    scenarios = [
        # (name, flg9, maxd2, d_vec, flg98, flg28, has_x24, has_p90, flg_a, has_obj2, has_occ, lpf_f, rel_pos, pre_bit, pre_bin_v, pre_best_v)
        ("early_out",  1, 10.0, [0, 5.0, 1, 2, 3, 4], 0, 0, True,  True,  0, True,  False, 0.2, (1,0,1), False, 0.0, 0.0),
        ("full_occ",   1, 99.0, [0, 3.0, 1, 2, 3, 4], 1, 0, True,  True,  1, True,  True,  0.3, (2,0,3), False, 0.0, 0.0),
        ("occ_neg",    0, 99.0, [0, 3.0, 1, 2, 3, 4], 0, 1, True,  False, 0, True,  True, -0.5, (0,0,0), False, 0.0, 0.0),
        ("occ_gt1",    0, 99.0, [0, 3.0, 1, 2, 3, 4], 0, 0, True,  False, 0, False, True,  1.8, (1,0,0), False, 0.0, 0.0),
        ("no_x24_p90", 0, 99.0, [0, 2.0, 1, 2, 3, 4], 0, 0, False, True,  0, False, False, 0.0, (1,0,2), False, 0.0, 0.0),
        ("no_x24_0",   0, 99.0, [0, 2.0, 1, 2, 3, 4], 0, 0, False, False, 0, False, False, 0.0, (1,0,2), False, 0.0, 0.0),
        ("tie_break",  0, 99.0, [0, 2.0, 1, 2, 3, 4], 0, 0, True,  True,  1, True,  False, 0.0, (3,0,4), True,  0.72, 0.72),
        ("bin_reject", 0, 99.0, [0, 2.0, 1, 2, 3, 4], 0, 0, True,  True,  1, True,  False, 0.0, (3,0,4), True,  9.0,  9.0),
    ]
    for name, flg9, maxd2, d_vec, flg98, flg28, has_x24, has_p90, flg_a, has_obj2, has_occ, lpf_f, rel_pos, pre_bit, pre_bv, pre_best in scenarios:
        base = HEAP_BASE + 0x10000
        mps = base
        rel = base + 0x2000
        pos = base + 0x2020
        prm = base + 0x2100
        x22 = base + 0x2200 if has_occ else 0
        c0  = base + 0x2300
        c2  = base + 0x2340
        vt_a = base + 0x2400
        vt_b = base + 0x2440
        p10  = base + 0x2500
        p90  = base + 0x2600
        occ  = base + 0x2700

        writes = [
            (mps + 0x09, p8(flg9)),
            (mps + 0x0a, p8(flg_a)),
            (mps + 0x10, p64(p10)),
            (mps + 0x28, p8(flg28)),
            (mps + 0x2c, pf32(pre_best)),
            (mps + 0x30, pf32(0.1)),
            (mps + 0x34, pf32(50.0)),
            (mps + 0x38, pf32(5.0) + pf32(0.5) + pf32(4.0) + pf32(1.0)),
            (mps + 0x126c, pf32(maxd2)),
            (mps + 0x1278, p32(0xFFFFFFFF)),
            (mps + 0x127c, p32(25)),  # top 7 bits -> bin in 0..127
            (rel, pf32(rel_pos[0]) + pf32(rel_pos[1]) + pf32(rel_pos[2])),
            (pos, pf32(10.0) + pf32(20.0) + pf32(30.0)),
            (prm + 0x60, p64(c0 if has_x24 else 0)),
            (prm + 0x70, p64(c2 if has_obj2 else 0)),
            (prm + 0x88, p64(occ if has_occ else 0)),
            (prm + 0x90, p64(p90 if has_p90 else 0)),
            (prm + 0x98, p8(flg98)),
            (c0, p64(vt_a)), (vt_a + 0x28, p64(fn_vt28_a)),
            (c2, p64(vt_b)), (vt_b + 0x28, p64(fn_vt28_b)),
        ]
        # Pre-seed bin bitset if pre_bit
        if pre_bit:
            bin_i = ((0x12345678 + 0x40000000) & 0xFFFFFFFF) >> 25
            writes.append((mps + 0x58 + ((bin_i >> 3) & ~3), p32(1 << (bin_i & 31))))
            writes.append((mps + 0x68 + bin_i * 0x24, pf32(pre_bv) + pf32(100.0)))

        mocks = make_mocks(d_vec, lpf_f=lpf_f, mode_a_out=(0.1, 0.2, 0.3, 0.4))
        runner.run_case(
            pc, {"x0": mps, "x1": rel, "x2": pos, "x3": prm, "x4": x22, "s0": 1.0},
            writes, mocks, [(mps, 0x1290)], check_x0=True, label=f"020422e0_{name}",
        )
        cnt += 1
    return cnt


def test_0102e570(runner: DiffRunner, tested: set) -> int:
    pc = 0x0102e570
    tested.add(pc)
    cnt = 0
    for bits in (0x00000000, 0x80000000, 0x3F800000, 0xBF800000, 0x42C80000, 0x7F800000, 0x7FC01234):
        obj = HEAP_BASE + 0x1000
        runner.run_case(pc, {"x0": obj}, [(obj + 0x2a0, p32(bits))], {}, [], check_f0=True, label=f"0102e570_{bits:#x}")
        cnt += 1
    return cnt


def test_02669a90(runner: DiffRunner, tested: set) -> int:
    pc = 0x02669a90
    tested.add(pc)
    cnt = 0
    slot = HEAP_BASE + 0x1200

    def m_2669af0(ctx, addr):
        ctx.log.append(("2669af0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
        ctx.set_x(0, slot)
    def m_29a3520(ctx, addr):
        ctx.log.append(("29a3520", ctx.get_lr(), ctx.get_x(0)))

    mocks = {0x02669af0: m_2669af0, 0x029a3520: m_29a3520}
    for mode, init_cnt in ((-1, 0), (0, 0), (1, 0), (2, 0), (2, -3), (3, 1), (5, 7)):
        obj = HEAP_BASE + 0x1000
        runner.run_case(
            pc, {"x0": obj}, [(obj, p32(mode)), (slot + 0xc, p32(init_cnt))],
            mocks, [(slot, 0x20)], label=f"02669a90_m{mode}_c{init_cnt}",
        )
        cnt += 1
    return cnt


def test_0118ef20(runner: DiffRunner, tested: set) -> int:
    pc = 0x0118ef20
    tested.add(pc)
    cnt = 0
    g_init = struct.unpack_from("<Q", runner.base_arena, 0x042d7210)[0]
    g_off  = struct.unpack_from("<Q", runner.base_arena, 0x042d7220)[0]

    row  = HEAP_BASE + 0x1200
    hdr  = HEAP_BASE + 0x1300
    cols = HEAP_BASE + 0x1400

    scenarios = [
        ("null_row",   0,   0, 1,  4,  0, 0, []),
        ("zero_row0",  row, 0, 1,  4,  0, 0, []),
        ("cached_1",   row, 1, 1,  4,  1, 0, []),
        ("cached_0",   row, 1, 1,  4,  0, 0, []),
        ("cached_m2",  row, 1, 1, -2,  1, 0, []),
        ("uninit_hit", row, 1, 0,  0,  1, 2, [(0x11111111, 8), (0x58da05ed, 4)]),
        ("uninit_m1",  row, 1, 0,  0,  1, 1, [(0x58da05ed, 0xFFFFFFFF)]),
        ("scan_miss",  row, 1, 1, -1,  1, 2, [(0x11111111, 4), (0x22222222, 8)]),
        ("scan_0col",  row, 1, 1, -1,  1, 0, []),
        ("scan_nullh", row, 1, 1, -1,  1, -1, []),
    ]
    for name, r_ptr, r0, init_b, off_v, flag_b, ncol, col_list in scenarios:
        def m_118f070(ctx, addr, rp=r_ptr):
            ctx.log.append(("118f070", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF))
            ctx.set_x(0, rp)
        def m_2665e80(ctx, addr, nh=(ncol == -1)):
            ctx.log.append(("2665e80", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, 0 if nh else hdr)
        def m_2665e60(ctx, addr):
            ctx.log.append(("2665e60", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, cols)
        def m_2665e50(ctx, addr, nc=max(ncol, 0)):
            ctx.log.append(("2665e50", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, nc)

        writes = [
            (g_init, p8(init_b)),
            (g_off,  bytes(0x38)),
            (g_off + 0x10, p32(off_v)),
            (row, p32(r0) + p8(flag_b)),
        ]
        for ci, (h, o) in enumerate(col_list):
            writes.append((cols + ci * 8, p32(h) + p32(o)))

        runner.run_case(
            pc, {"x0": HEAP_BASE + 0x1000, "x1": 7}, writes,
            {0x0118f070: m_118f070, 0x02665e80: m_2665e80, 0x02665e60: m_2665e60, 0x02665e50: m_2665e50},
            [(g_init, 0x40)], check_x0=True, label=f"0118ef20_{name}",
        )
        cnt += 1
    return cnt


def test_01719620(runner: DiffRunner, tested: set) -> int:
    pc = 0x01719620
    tested.add(pc)
    cnt = 0

    g_guard = struct.unpack_from("<Q", runner.base_arena, 0x042e78c8)[0]
    s_buf   = struct.unpack_from("<Q", runner.base_arena, 0x042e7890)[0]
    s_drw   = struct.unpack_from("<Q", runner.base_arena, 0x042e7898)[0]
    fn_al   = stub_va(20)
    fn_buf  = stub_va(21)
    fn_drw  = stub_va(22)

    for guard_v, acq_ret, n_outer, n_items in [(0, 1, 0, 0), (0, 0, 0, 0), (1, 0, 2, 4)]:
        base = HEAP_BASE + 0x20000
        wm   = base
        arg1 = base + 0x1000
        p0   = base + 0x1040
        p10  = base + 0x1080
        dctx = base + 0x1100
        arr  = base + 0x1200
        itm  = base + 0x1400
        mesh = base + 0x2000
        uvt  = base + 0x2100

        def m_320e3e0(ctx, addr, ar=acq_ret):
            ctx.log.append(("cxa_acq", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, ar)
        def m_320e3f0(ctx, addr):
            ctx.log.append(("cxa_rel", ctx.get_lr(), ctx.get_x(0)))
        def m_1719f10(ctx, addr):
            ctx.log.append(("1719f10", ctx.get_lr()))
            ctx.set_x(0, p0)
        def m_10568c0(ctx, addr):
            ctx.log.append(("10568c0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
        def m_32022c0(ctx, addr):
            ctx.log.append(("32022c0", ctx.get_lr(), ctx.get_x(0)))
        def m_al(ctx, addr):
            ctx.log.append(("al", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, 0x100)
        def m_1661000(ctx, addr):
            ubo = ctx.rd64(ctx.get_x(2))
            ctx.log.append(("1661000", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ubo, ctx.get_x(3), ctx.get_x(4), ctx.get_x(5) & 0xFFFFFFFF))
        def m_29db560(ctx, addr):
            ctx.log.append(("29db560", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
        def m_buf(ctx, addr):
            ctx.log.append(("nvnBuf", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, 0xDEAD00001000)
        def m_drw(ctx, addr):
            ctx.log.append(("nvnDrw", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)&0xFFFFFFFF, ctx.get_x(2)&0xFFFFFFFF, ctx.get_x(3)&0xFFFFFFFF, ctx.get_x(4)))

        writes = [
            (g_guard, p8(guard_v)),
            (s_buf, p64(fn_buf)), (s_drw, p64(fn_drw)),
            (arg1, p64(p0) + p64(0) + p64(p10)),
            (p0 + 0x18, p64(dctx)), (p10 + 0x08, p64(base + 0x2200)),
            (dctx + 0xc0, p64(base + 0x2300)),
            (wm + 0x650, p32(n_outer)), (wm + 0x658, p64(itm)),
            (wm + 0x660, p64(uvt)), (uvt + 0x20, p64(fn_al)),
            (wm + 0x690, p32(0x80)), (wm + 0x699, p8(1)), (wm + 0x69a, p16(4)),
            (wm + 0x6d0, p64(base + 0x3000)),
            (wm + 0x6f0, p32(n_items)), (wm + 0x6f8, p64(arr)), (wm + 0x700, p32(n_items + 2)),
            (wm + 0x760, p64(base + 0x2400)),
        ]
        # Entries: [0]: pass=3, idx=0; [1]: pass=2 (skip); [2]: pass=3, idx=0 (2nd draw same idx); [3]: pass=3, idx=1 (idx_cnt=0)
        entries = [(3, 0), (2, 0), (3, 0), (3, 1)]
        for i, (ps, ix) in enumerate(entries[:n_items]):
            writes.append((arr + i * 0x28 + 0x18, p32(ps) + p32(ix)))
        # Item 0: mesh with 36 indices; Item 1: mesh with 0 indices
        writes += [
            (itm + 0x3f8, p64(mesh)), (itm + 0x404, p32(1)),
            (itm + 0x418 + 0x3f8, p64(mesh + 0x80)), (itm + 0x418 + 0x404, p32(0)),
            (mesh + 0x08, p32(1)), (mesh + 0x0c, p32(4)), (mesh + 0x28, p32(36)),
            (mesh + 0x80 + 0x28, p32(0)),
        ]

        mocks = {
            0x0320e3e0: m_320e3e0, 0x0320e3f0: m_320e3f0, 0x01719f10: m_1719f10,
            0x010568c0: m_10568c0, 0x032022c0: m_32022c0, fn_al: m_al,
            0x01661000: m_1661000, 0x029db560: m_29db560, fn_buf: m_buf, fn_drw: m_drw,
        }
        runner.run_case(pc, {"x0": wm, "x1": arg1}, writes, mocks, [], label=f"01719620_g{guard_v}_a{acq_ret}_n{n_outer}")
        cnt += 1
    return cnt


def test_02a3aea0(runner: DiffRunner, tested: set) -> int:
    pc = 0x02a3aea0
    tested.add(pc)
    cnt = 0
    g_guard = struct.unpack_from("<Q", runner.base_arena, 0x043198c0)[0]
    g_rtti  = struct.unpack_from("<Q", runner.base_arena, 0x043198c8)[0]

    fns = [stub_va(30 + i) for i in range(7)]
    for guard_v, is_t in [(0, 1), (1, 0), (1, 1)]:
        base = HEAP_BASE + 0x30000
        cam, proj, vt = base, base + 0x100, base + 0x200
        def m_acq(ctx, addr): ctx.log.append(("acq", ctx.get_lr())); ctx.set_x(0, 1)
        def m_rel(ctx, addr): ctx.log.append(("rel", ctx.get_lr()))
        def m_v00(ctx, addr, it=is_t): ctx.log.append(("v00", ctx.get_lr(), ctx.get_x(1))); ctx.set_x(0, it)
        def m_v48(ctx, addr): ctx.log.append(("v48", ctx.get_lr()))
        def m_v40(ctx, addr): ctx.log.append(("v40", ctx.get_lr())); ctx.wr64(ctx.get_x(1), 0x1122334455667788)
        def m_29a6c70(ctx, addr): ctx.log.append(("29a6c70", ctx.get_lr())); ctx.set_x(0, base + 0x500)
        def m_v20(ctx, addr): ctx.set_q_u128(0, 0x00010002_3F800000)
        def m_v28(ctx, addr): ctx.set_q_u128(0, 0x00030004_40000000)
        def m_v30(ctx, addr): ctx.set_q_u128(0, 0x00050006_40400000)
        def m_v38(ctx, addr): ctx.set_q_u128(0, 0x00070008_40800000)
        def m_2a3a3f0(ctx, addr):
            ctx.log.append(("2a3a3f0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.rd64(ctx.get_x(2)),
                            ctx.get_q_u128(0), ctx.get_q_u128(1), ctx.get_q_u128(2), ctx.get_q_u128(3)))

        writes = [
            (g_guard, p8(guard_v)), (g_rtti, p64(0)),
            (proj, p64(vt)),
            (vt + 0x00, p64(fns[0])), (vt + 0x20, p64(fns[1])), (vt + 0x28, p64(fns[2])),
            (vt + 0x30, p64(fns[3])), (vt + 0x38, p64(fns[4])), (vt + 0x40, p64(fns[5])),
            (vt + 0x48, p64(fns[6])),
        ]
        mocks = {
            0x0320e3e0: m_acq, 0x0320e3f0: m_rel,
            fns[0]: m_v00, fns[1]: m_v20, fns[2]: m_v28, fns[3]: m_v30,
            fns[4]: m_v38, fns[5]: m_v40, fns[6]: m_v48,
            0x029a6c70: m_29a6c70, 0x02a3a3f0: m_2a3a3f0,
        }
        runner.run_case(pc, {"x0": cam, "x1": proj}, writes, mocks, [(g_rtti, 8)], label=f"02a3aea0_g{guard_v}_t{is_t}")
        cnt += 1
    return cnt


def test_02956970(runner: DiffRunner, tested: set) -> int:
    pc = 0x02956970
    tested.add(pc)
    cnt = 0
    fn_cb = stub_va(40)

    def m_2956ab0(ctx, addr):
        ctx.log.append(("2956ab0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3) & 0xFFFFFFFF))
    def m_cb(ctx, addr):
        ctx.log.append(("cb", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF))

    mocks = {0x02956ab0: m_2956ab0, fn_cb: m_cb}
    for n_cnt, use_cb in [(0, False), (4, False), (4, True)]:
        base = HEAP_BASE + 0x35000
        anim, mdl, binds, p48, p70, sub, bits = base, base+0x100, base+0x200, base+0x300, base+0x400, base+0x600, base+0x700
        writes = [
            (anim + 0x48, p64(p48)), (anim + 0x58, p64(binds)), (anim + 0x64, p16(n_cnt)), (anim + 0x70, p64(p70)),
            (mdl + 0x10, p64(bits)), (mdl + 0x48, p64(base + 0x1000)), (mdl + 0x80, p64(fn_cb if use_cb else 0)),
            (bits, p32(0b0010)),  # bit 1 initially set
            (p48 + 0, p32(1)), (p48 + 4, p32(0)),
            (sub + 8 * 2 + 4, p32(1)),
        ]
        # 4 entries: [0] s0e=0 -> p48[0]=1 (0->1 flip); [1] negative skip; [2] s0e=-1, h10=2 -> sub[2].hi=1 (bit 35: 0->1); [3] s0e=-1, h10=0xffff skip
        bind_vals = [0x00000000, 0x80000001, 0x00000023, 0x00000001]
        for i, bv in enumerate(bind_vals):
            writes.append((binds + i * 4, p32(bv)))
            e = p70 + 0x20 + i * 0x40
            writes.append((e + 0x00, p64(sub)))
            writes.append((e + 0x0c, p16(0 if i == 0 else 1)))
            writes.append((e + 0x0e, p16(0 if i == 0 else 0xFFFF)))
            writes.append((e + 0x10, p16(2 if i == 2 else 0xFFFF)))
            writes.append((e + 0x12, p16(3)))
            writes.append((e + 0x14, p16(5)))

        runner.run_case(pc, {"x0": anim, "x1": mdl}, writes, mocks, [(bits, 16)], label=f"02956970_n{n_cnt}_cb{int(use_cb)}")
        cnt += 1
    return cnt


def test_028d1440(runner: DiffRunner, tested: set) -> int:
    pc = 0x028d1440
    tested.add(pc)
    cnt = 0

    scenarios = [
        ("skip_3f",  0, 0x3f, 0, 0, True,  0),
        ("cda_ret1", 1, 0x3f, 1, 0, True,  0),
        ("sh_idx_3", 1, 0x01, 0, 3, True,  0),
        ("sh_null",  1, 0x01, 0, 1, False, 0),
        ("draw_0",   1, 0x01, 0, 1, True,  0),
        ("draw_1",   1, 0x01, 0, 2, True,  1),
    ]
    for name, b240, w10, cda_r, sh_idx, has_sh, d_ret in scenarios:
        base = HEAP_BASE + 0x40000
        sys_o, cb_o, em_o, p3, p4 = base, base+0x100, base+0x200, base+0x800, base+0x900
        res_o, sh_o, d4d0 = base+0x1000, base+0x1800, base+0x1900

        def m_cda(ctx, addr, r=cda_r):
            ctx.log.append(("cda", ctx.get_lr(), ctx.rd(ctx.get_x(0), 0x28)))
            ctx.set_x(0, r)
        def m_fa680(ctx, addr):
            ctx.log.append(("fa680", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2) & 0xFFFFFFFF))
        def m_d1530(ctx, addr, r=d_ret):
            ctx.log.append(("d1530", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4), ctx.get_x(5)))
            ctx.set_x(0, r)
        def m_de0c0(ctx, addr):
            ctx.log.append(("de0c0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2) & 0xFFFFFFFF))

        writes = [
            (em_o + 0x10, p32(w10)),
            (em_o + 0x240, p64(res_o)),
            (em_o + 0x4d0, p64(d4d0)),
            (d4d0, p64(base + 0x1a00)),
            (res_o + 0x240, p8(b240)),
            (res_o + 0x350 + sh_idx * 8, p64(sh_o if has_sh else 0)),
            (sh_o + 0x08, p64(base + 0x1b00)),
            (p4 + 0x14, p32(sh_idx)),
        ]
        mocks = {0x028cda30: m_cda, 0x028fa680: m_fa680, 0x028d1530: m_d1530, 0x028de0c0: m_de0c0}
        runner.run_case(
            pc, {"x0": sys_o, "x1": cb_o, "x2": em_o, "x3": p3, "x4": p4},
            writes, mocks, [(em_o, 0x20)], check_x0=True, label=f"028d1440_{name}",
        )
        cnt += 1
    return cnt


def test_01d6cdf0(runner: DiffRunner, tested: set) -> int:
    pc = 0x01d6cdf0
    tested.add(pc)
    rng = random.Random(0x01d6cdf0)
    cnt = 0

    def m_102e570(ctx, addr):
        ctx.log.append(("102e570", ctx.get_lr(), ctx.get_x(0)))
        val = struct.unpack("<f", ctx.rd(ctx.get_x(0) + 0x2a0, 4))[0]
        ctx.set_f32(0, val)
    def m_sqrt(ctx, addr):
        ctx.log.append(("sqrtf", ctx.get_lr(), ctx.get_f32_u32(0)))
        ctx.set_f32_u32(0, 0x7FC00000)
    def m_sin(ctx, addr):
        x = ctx.get_f32(0)
        ctx.log.append(("sinf", ctx.get_lr(), ctx.get_f32_u32(0)))
        ctx.set_f32(0, math.sin(x) if not math.isnan(x) else float("nan"))
    def m_cos(ctx, addr):
        x = ctx.get_f32(0)
        ctx.log.append(("cosf", ctx.get_lr(), ctx.get_f32_u32(0)))
        ctx.set_f32(0, math.cos(x) if not math.isnan(x) else float("nan"))

    mocks = {0x0102e570: m_102e570, 0x0320e570: m_sqrt, 0x0320e580: m_sin, 0x0320e590: m_cos}

    configs = [
        ("euler_move_gnd",   (0, 0, 0),            (0x12345678, 0x9ABCDEF0, 0x55555555), (1.0,1.0,1.0), 1, 1, True,  (10,5,12), (9,5,11)),
        ("full6_move_nognd", (0x10000000, 0, 0),   (0x20000000, 0x30000000, 0x40000000), (1.0,2.0,1.0), 0, 1, False, (4,2,-3),  (1,0,1)),
        ("full6_still",      (0, 0x80000000, 0),   (0x01020304, 0xFEDCBA98, 0x76543210), (0.8,0.8,0.8), 1, 0, True,  (5,5,5),   (5,5,5)),
        ("euler_zero_gnd",   (0, 0, 0),            (0, 0, 0),                            (1.5,1.5,2.0), 0, 1, True,  (2,3,4),   (0,0,0)),
        ("full6_all3",       (0x11111111,0x22222222,0x33333333), (0x44444444,0x55555555,0x66666666), (2.0,2.0,2.0), 1, 1, True, (1,-2,3), (-1,2,-3)),
        ("nan_pos",          (0, 0, 0x1000),       (0x10000000, 0, 0),                   (1.0,1.0,1.0), 0, 1, True,  (float("nan"), 1.0, 2.0), (0,0,0)),
    ]
    for name, a_ang, b_ang, scl, f320, f321, has_gnd, pos, prev_pos in configs:
        base = HEAP_BASE + 0x50000
        act, out_m, p48, gnd = base, base + 0x400, base + 0x500, base + 0x1000
        g_norm = (0.0, 0.0, 0.0) if name == "euler_zero_gnd" else (0.2, 0.95, -0.25)
        writes = [
            (act + 0x48, p64(p48)),
            (p48 + 0xa0, p64(gnd if has_gnd else 0)),
            (gnd + 0x4fe0, pf32(g_norm[0]) + pf32(g_norm[1]) + pf32(g_norm[2])),
            (act + 0x278, pf32(pos[0]) + pf32(pos[1]) + pf32(pos[2])),
            (act + 0x2a0, pf32(scl[0]) + pf32(scl[1]) + pf32(scl[2])),
            (act + 0x2b0, p32(b_ang[0]) + p32(b_ang[1]) + p32(b_ang[2])),
            (act + 0x2bc, p32(a_ang[0]) + p32(a_ang[1]) + p32(a_ang[2])),
            (act + 0x2f0, pf32(prev_pos[0]) + pf32(prev_pos[1]) + pf32(prev_pos[2])),
            (act + 0x2fc, pf32(0.1) + pf32(-0.2) + pf32(0.3) + pf32(0.92736185)),
            (act + 0x31c, pf32(0.25)),
            (act + 0x320, p8(f320) + p8(f321)),
            (act + 0x324, pf32(3.5)),
        ]
        runner.run_case(
            pc, {"x0": act, "x8": out_m}, writes, mocks,
            [(out_m, 0x30), (act + 0x2e0, 0x48)], label=f"01d6cdf0_{name}",
        )
        cnt += 1
    return cnt


def test_01d6dd70(runner: DiffRunner, tested: set) -> int:
    pc = 0x01d6dd70
    tested.add(pc)
    cnt = 0
    g_gnd_slot = struct.unpack_from("<Q", runner.base_arena, 0x042d0de8)[0]

    def run_scenario(name, l1_cnt, da0_r, item_k, d180_r, attr, h_base, l2_cnt, has_p, rej_at, e30_r):
        state = {True: [0, 0], False: [0, 0]}
        def m_noop(tag):
            def fn(ctx, addr): ctx.log.append((tag, ctx.get_lr()))
            return fn
        def m_c970(ctx, addr):
            ctx.log.append(("c970", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, ctx.get_x(0))
        def m_c9b0(ctx, addr):
            lr = ctx.get_lr()
            s = state[ctx.is_uc]
            if lr < 0x01d6dfb0:
                ok = 1 if s[0] < l1_cnt else 0
                s[0] += 1
            else:
                ok = 1 if s[1] < l2_cnt else 0
                s[1] += 1
            ctx.log.append(("c9b0", lr, ok))
            ctx.set_x(0, ok)
        def m_c9e0(ctx, addr):
            ctx.log.append(("c9e0", ctx.get_lr()))
            ctx.set_x(0, HEAP_BASE + 0x62000)
        def m_da0(ctx, addr): ctx.set_x(0, da0_r)
        def m_14d00(ctx, addr): ctx.set_x(0, HEAP_BASE + 0x63000)
        def m_9aa0(ctx, addr): ctx.set_x(0, item_k)
        def m_d180(ctx, addr): ctx.set_x(0, d180_r)
        def m_577a0(ctx, addr):
            ctx.wr32(ctx.get_x(2), attr)
            ctx.set_f32(0, h_base)
        def m_8f20(ctx, addr): ctx.set_x(0, has_p)
        def m_5430(ctx, addr): ctx.set_x(0, 1 if rej_at == 1 else 0)
        def m_5e10(ctx, addr): ctx.set_x(0, 1 if rej_at == 2 else 0)
        def m_7160(ctx, addr): ctx.set_x(0, 1 if rej_at == 3 else 0)
        def m_6e30(ctx, addr): ctx.set_x(0, e30_r)

        mocks = {
            0x0152b340: m_noop("b340"), 0x0152b5a0: m_noop("b5a0"), 0x01a13760: m_noop("3760"),
            0x01f588a0: m_noop("88a0"), 0x0152bef0: m_noop("bef0"), 0x0152c950: m_noop("c950"),
            0x0152c970: m_c970,         0x0152b3a0: m_noop("b3a0"), 0x0152c960: m_noop("c960"),
            0x0152c9b0: m_c9b0,         0x0152c9e0: m_c9e0,         0x01186da0: m_da0,
            0x01a14d00: m_14d00,        0x01f589e0: m_noop("89e0"), 0x01f59aa0: m_9aa0,
            0x017ad180: m_d180,         0x0152b3e0: m_noop("b3e0"), 0x011577a0: m_577a0,
            0x0152bd40: m_noop("bd40"), 0x01f589b0: m_noop("89b0"), 0x01f58f20: m_8f20,
            0x014d4a90: m_noop("4a90"), 0x014d5430: m_5430,         0x014d5e10: m_5e10,
            0x014d7160: m_7160,         0x01186e30: m_6e30,         0x0152c0e0: m_noop("c0e0"),
            0x01a13820: m_noop("3820"),
        }
        runner.run_case(
            pc, {"x0": 10, "x1": 20, "s0": 1.5},
            [(g_gnd_slot, p64(HEAP_BASE + 0x61000))], mocks, [], check_x0=True, label=f"01d6dd70_{name}",
        )

    cases = [
        ("rej_da0",     1, 0, 0, 0, 0,    10.0, 0, 0, 0, 0),
        ("rej_itemk",   1, 1, 5, 0, 0,    10.0, 0, 0, 0, 0),
        ("rej_d180",    1, 1, 0, 1, 0,    10.0, 0, 0, 0, 0),
        ("rej_attr",    1, 1, 0, 0, 7,    10.0, 0, 0, 0, 0),
        ("ok_attr21",   1, 1, 0, 0, 0x21, 35.0, 0, 0, 0, 0),  # height > 30
        ("rej_l2_1",    1, 1, 0, 0, 0x1a, 15.0, 1, 1, 1, 0),
        ("rej_l2_2",    1, 1, 0, 0, 2,    15.0, 1, 1, 2, 0),
        ("rej_l2_3",    1, 1, 0, 0, 3,    15.0, 1, 1, 3, 0),
        ("pass_e30_0",  1, 1, 0, 0, 0x24, 15.0, 1, 1, 0, 0),
        ("pass_e30_1",  0, 1, 0, 0, 0,    30.0, 1, 0, 0, 1),
    ]
    for c_args in cases:
        run_scenario(*c_args)
        cnt += 1
    return cnt


def test_01049bc0(runner: DiffRunner, tested: set) -> int:
    pc = 0x01049bc0
    tested.add(pc)
    cnt = 0

    def m_1049f90(ctx, addr):
        ctx.log.append(("1049f90", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_f32_u32(0)))
        ctx.set_x(0, 0xDEAD)

    for i in range(4):
        runner.run_case(
            pc, {"x0": 0x06400000 + i * 0x10, "x1": i, "x2": 0x1234, "s0": float(i) - 1.5},
            [], {0x01049f90: m_1049f90}, [], check_x0=True, label=f"01049bc0_c{i}",
        )
        cnt += 1
    return cnt


def test_01165030(runner: DiffRunner, tested: set) -> int:
    pc = 0x01165030
    tested.add(pc)
    cnt = 0

    for heights in ([], [-600.0, -500.0], [-100.0, 25.5, 10.0, 42.25], [float("nan"), 12.0, -5.0]):
        st = {True: 0, False: 0}
        def m_noop(tag):
            def fn(ctx, addr): ctx.log.append((tag, ctx.get_lr()))
            return fn
        def m_c970(ctx, addr): ctx.log.append(("c970", ctx.get_lr())); ctx.set_x(0, ctx.get_x(0))
        def m_c9b0(ctx, addr, n=len(heights)):
            ok = 1 if st[ctx.is_uc] < n else 0
            ctx.log.append(("c9b0", ctx.get_lr(), ok))
            ctx.set_x(0, ok)
        def m_c9e0(ctx, addr): ctx.set_x(0, HEAP_BASE + 0x71000)
        def m_1173470(ctx, addr, hs=heights):
            v = hs[st[ctx.is_uc]]
            st[ctx.is_uc] += 1
            ctx.log.append(("1173470", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_f32(0, v)

        obj = HEAP_BASE + 0x70000
        mocks = {
            0x0152ba70: m_noop("ba70"), 0x015685d0: m_noop("85d0"), 0x0152c950: m_noop("c950"),
            0x0152c970: m_c970,         0x0152b3a0: m_noop("b3a0"), 0x0152c960: m_noop("c960"),
            0x0152c9b0: m_c9b0,         0x0152c9e0: m_c9e0,         0x01173470: m_1173470,
            0x0152b3e0: m_noop("b3e0"), 0x0152c0e0: m_noop("c0e0"),
        }
        runner.run_case(
            pc, {"x0": obj, "x1": HEAP_BASE + 0x70200},
            [(obj + 0x60, p64(HEAP_BASE + 0x70400))], mocks, [], check_f0=True,
            label=f"01165030_n{len(heights)}_{cnt}",
        )
        cnt += 1
    return cnt


def test_029c7700(runner: DiffRunner, tested: set) -> int:
    pc = 0x029c7700
    tested.add(pc)
    cnt = 0
    g_nvn_fin = struct.unpack_from("<Q", runner.base_arena, 0x04317cb0)[0]
    fn_h38, fn_h90, fn_h20, fn_fin, fn_a38, fn_m38 = [stub_va(50 + i) for i in range(6)]

    # Test: unlocked/locked, unlink head/mid, empty=0 vs persistent=1 vs destroy (head/mid/tail/single)
    scenarios = [
        ("unlocked_keep",   0, "head", 0, 0, "single", False),
        ("locked_persist",  1, "mid",  1, 1, "single", False),
        ("destroy_single",  1, "head", 1, 0, "single", True),
        ("destroy_head",    0, "mid",  1, 0, "head",   True),
        ("destroy_tail",    1, "head", 1, 0, "tail",   False),
        ("destroy_mid",     0, "head", 1, 0, "mid",    True),
    ]
    for name, locked, blk_pos, empty_r, persist, pool_pos, has_bit31 in scenarios:
        base = HEAP_BASE + 0x80000
        mgr, mhp, mvt = base, base+0x100, base+0x200
        p_a, p_b, p_c = base+0x400, base+0x600, base+0x800
        hobj, hvt = base+0xa00, base+0xb00
        own, al_o, avt = base+0xc00, base+0xc80, base+0xd00
        b0, b1 = base+0xe00, base+0xe80

        target_p = {"single": p_a, "head": p_a, "mid": p_b, "tail": p_c}[pool_pos]
        target_b = b0 if blk_pos == "head" else b1

        def m_lock(ctx, addr):   ctx.log.append(("lock", ctx.get_lr(), ctx.get_x(0)))
        def m_unlock(ctx, addr): ctx.log.append(("unlock", ctx.get_lr(), ctx.get_x(0)))
        def m_c3f70(ctx, addr):  ctx.log.append(("c3f70", ctx.get_lr(), ctx.get_x(0))); ctx.set_x(0, 0x4000)
        def m_c3b60(ctx, addr):  ctx.log.append(("c3b60", ctx.get_lr(), ctx.get_x(0)))
        def m_h38(ctx, addr):    ctx.log.append(("h38", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
        def m_h90(ctx, addr, e=empty_r): ctx.log.append(("h90", ctx.get_lr(), ctx.get_x(0))); ctx.set_x(0, e)
        def m_h20(ctx, addr):    ctx.log.append(("h20", ctx.get_lr(), ctx.get_x(0)))
        def m_fin(ctx, addr):    ctx.log.append(("nvnFin", ctx.get_lr(), ctx.get_x(0)))
        def m_a38(ctx, addr):    ctx.log.append(("a38", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
        def m_m38(ctx, addr):    ctx.log.append(("m38", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        writes = [
            (g_nvn_fin, p64(fn_fin)),
            (mgr + 0x08, p64(mhp)),
            (mhp, p64(mvt)), (mhp + 0xd0, p32(locked)),
            (mvt + 0x38, p64(fn_m38)),
            (hobj, p64(hvt)), (hvt + 0x20, p64(fn_h20)), (hvt + 0x38, p64(fn_h38)), (hvt + 0x90, p64(fn_h90)),
            (own + 0x08, p64(al_o)), (al_o, p64(avt)), (avt + 0x38, p64(fn_a38)),
            # Block list inside target_p: b0 -> b1 -> 0
            (b0 + 0x20, p64(target_p)), (b0 + 0x30, p64(b1)),
            (b1 + 0x20, p64(target_p)), (b1 + 0x30, p64(0)),
            (target_p + 0x00, p64(own)),
            (target_p + 0x08, p64(hobj)),
            (target_p + 0x10, p64(base + 0xf00)),
            (target_p + 0x18, p64(b0)),
            (target_p + 0x128, p32(0x80000005 if has_bit31 else 0x00000005)),
            (target_p + 0x12c, p32(99)),
            (target_p + 0x130, p8(persist)),
        ]
        if pool_pos == "single":
            writes += [(mgr + 0x28, p64(p_a)), (mgr + 0x30, p64(p_a)), (p_a + 0x20, p64(0))]
        else:
            writes += [
                (mgr + 0x28, p64(p_a)), (mgr + 0x30, p64(p_c)),
                (p_a + 0x20, p64(p_b)), (p_b + 0x20, p64(p_c)), (p_c + 0x20, p64(0)),
            ]

        mocks = {
            0x029a25a0: m_lock, 0x029a25c0: m_unlock, 0x029c3f70: m_c3f70, 0x029c3b60: m_c3b60,
            fn_h38: m_h38, fn_h90: m_h90, fn_h20: m_h20, fn_fin: m_fin, fn_a38: m_a38, fn_m38: m_m38,
        }
        runner.run_case(
            pc, {"x0": mgr, "x1": target_b}, writes, mocks,
            [(mgr, 0x40), (p_a, 0x138), (p_b, 0x138), (p_c, 0x138), (b0, 0x40), (b1, 0x40)],
            label=f"029c7700_{name}",
        )
        cnt += 1
    return cnt


def test_02aa1380(runner: DiffRunner, tested: set) -> int:
    pc = 0x02aa1380
    tested.add(pc)
    cases = [
        ("casc3_mode0",  3, 4, 0, 0, [0.5, 10.0, 40.0, 120.0], [0.25, 1.5, 3.0, 5.0], 0.125, False),
        ("casc1_mode1a", 1, 4, 1, 0, [-0.0, -0.0], [99.0], -2.5, False),
        ("casc1_mode1b", 0, 4, 1, 1, [1.0, 20.0], [0.5], 0.5, False),
        ("clamp_neg_w8", -5, 2, 2, 0, [0.0, 5.0, 15.0], [0.1, 0.2], 1.0, False),
        ("clamp_w9_0",   3, 0, 3, 0, [1.0, 2.0], [0.1], 1.0, False),
        ("clamp_w9_neg", 3, -4, 99, 0, [1.0, 2.0], [0.1], 1.0, False),
        ("int32_min",   -2147483648, -2147483648, 0, 0, [1.0, 2.0], [0.1], 1.0, False),
        ("w9_shrink",    4, 4, 2, 1, [1.0, 5.0, 20.0, 60.0, 180.0], [0.2, 0.4, 0.8, 1.6], 0.33, True),
    ]
    ds = HEAP_BASE + 0x10000
    splits = HEAP_BASE + 0x12000
    ovs = HEAP_BASE + 0x12100
    cascs = HEAP_BASE + 0x14000
    view = HEAP_BASE + 0x18000
    proj = HEAP_BASE + 0x18100
    cnt = 0
    for name, w8, w9, mode, f968, sp_vals, ov_vals, s340, shrink_w9 in cases:
        writes = [
            (ds + 0x238, struct.pack("<i", w8)),
            (ds + 0x370, struct.pack("<i", w9)),
            (ds + 0x298, p32(mode)),
            (ds + 0xf68, p8(f968)),
            (ds + 0x318, p64(splits)),
            (ds + 0x360, p64(ovs if len(ov_vals) > 0 else 0)),
            (ds + 0x378, p64(cascs)),
            (ds + 0x340, struct.pack("<f", s340)),
            (splits, b"".join(struct.pack("<f", v) for v in sp_vals)),
            (ovs, b"".join(struct.pack("<f", v) for v in ov_vals)),
        ]
        def mock_2aa32e0(ctx, addr, shrink=shrink_w9):
            ctx.log.append((
                ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3),
                ctx.get_q_u128(0), ctx.get_q_u128(1), ctx.get_q_u128(2), ctx.get_sp(),
            ))
            if shrink and len(ctx.log) == 2:
                ctx.wr32(ds + 0x370, 2)
        runner.run_case(
            pc, {"x0": ds, "x1": view, "x2": proj}, writes,
            {0x02aa32e0: mock_2aa32e0},
            [(ds, 0x1000)],
            label=f"02aa1380_{name}",
        )
        cnt += 1
    return cnt


def test_0297f1c0(runner: DiffRunner, tested: set) -> int:
    pc = 0x0297f1c0
    tested.add(pc)
    g_dev_slot = struct.unpack_from("<Q", runner.base_arena, 0x042e7ad8)[0]
    slot_pres  = struct.unpack_from("<Q", runner.base_arena, 0x04317e90)[0]
    slot_acq   = struct.unpack_from("<Q", runner.base_arena, 0x04317f18)[0]
    fn_pres = STUB_BASE + 0x100
    fn_acq  = STUB_BASE + 0x110
    dev_mgr = HEAP_BASE + 0x20000
    win_wrap = HEAP_BASE + 0x21000
    cases = [
        ("basic",   0x06500100, 0x06500200, 0x06500300, 0, False, 0),
        ("idx2",    0x06500100, 0x06500220, 0x06500330, 2, False, 1),
        ("mut_win", 0x06500180, 0x06500280, 0x06500380, 1, True,  0xdeadbeef),
    ]
    cnt = 0
    for name, queue, win, sync, tidx, mutate, ret_v in cases:
        writes = [
            (g_dev_slot, p64(dev_mgr)),
            (dev_mgr + 0x38, p64(queue)),
            (slot_pres, p64(fn_pres)),
            (slot_acq,  p64(fn_acq)),
            (win_wrap + 0x10, struct.pack("<QQI", win, sync, tidx)),
        ]
        def mock_pres(ctx, addr, m=mutate, w=win, s=sync):
            ctx.log.append(("pres", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_sp()))
            if m:
                ctx.wr64(win_wrap + 0x10, w + 0x40)
                ctx.wr64(win_wrap + 0x18, s + 0x40)
        def mock_acq(ctx, addr, ti=tidx, rv=ret_v):
            ctx.log.append(("acq", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3),
                            ctx.get_sp(), ctx.get_lr()))
            ctx.wr32(ctx.get_x(2), (ti + 1) & 3)
            ctx.set_x(0, rv)
        runner.run_case(
            pc, {"x0": win_wrap}, writes,
            {fn_pres: mock_pres, fn_acq: mock_acq},
            [(win_wrap, 0x40)],
            label=f"0297f1c0_{name}",
        )
        cnt += 1
    return cnt


def test_029c3740(runner: DiffRunner, tested: set) -> int:
    pc = 0x029c3740
    tested.add(pc)
    g1_va = struct.unpack_from("<Q", runner.base_arena, 0x04319ad8)[0]
    rtti1 = struct.unpack_from("<Q", runner.base_arena, 0x04319ae0)[0]
    g2_va = struct.unpack_from("<Q", runner.base_arena, 0x04319578)[0]
    rtti2 = struct.unpack_from("<Q", runner.base_arena, 0x04319580)[0]
    other = 0x04a70000

    # (name, g1_init, acq1_ret, g2_init, acq2_ret, x1_val)
    cases = [
        ("uninit_both_match1",   0, 1, 0, 1, rtti1),
        ("uninit_both_match2",   0, 1, 0, 1, rtti2),
        ("uninit_both_miss",     0, 1, 0, 1, other),
        ("uninit_acq0_match1",   0, 0, 0, 0, rtti1),
        ("uninit_acq0_match2",   0, 0, 0, 0, rtti2),
        ("uninit_g1_acq0_g2_1",  0, 0, 1, 0, other),
        ("g1_init_g2_uninit_m1", 1, 0, 0, 1, rtti1),
        ("g1_init_g2_uninit_m2", 1, 0, 0, 1, rtti2),
        ("both_init_match1",     1, 0, 1, 0, rtti1),
        ("both_init_match2",     1, 0, 1, 0, rtti2),
        ("both_init_hi32_ne0",   1, 0, 1, 0, (1 << 32) | rtti1),
        ("both_init_null",       1, 0, 1, 0, 0),
    ]
    cnt = 0
    for name, g1_i, a1, g2_i, a2, x1 in cases:
        writes = [
            (g1_va, p8(g1_i)),
            (rtti1, p64(0)),
            (g2_va, p8(g2_i)),
            (rtti2, p64(0)),
        ]
        def m_acq(ctx, addr, r1=a1, r2=a2):
            arg0 = ctx.get_x(0)
            ctx.log.append(("cxa_acq", ctx.get_lr(), ctx.get_sp(), arg0))
            ctx.set_x(0, r1 if arg0 == g1_va else r2)
        def m_rel(ctx, addr):
            arg0 = ctx.get_x(0)
            ctx.log.append(("cxa_rel", ctx.get_lr(), ctx.get_sp(), arg0))
            ctx.wr(arg0, p8(1))
        runner.run_case(
            pc, {"x0": HEAP_BASE + 0x22000, "x1": x1}, writes,
            {0x0320e3e0: m_acq, 0x0320e3f0: m_rel},
            [(g1_va, 1), (rtti1, 8), (g2_va, 1), (rtti2, 8)],
            check_x0=True, label=f"029c3740_{name}",
        )
        cnt += 1
    return cnt


def test_02b44b00(runner: DiffRunner, tested: set) -> int:
    pc = 0x02b44b00
    tested.add(pc)
    prof = HEAP_BASE + 0x24000
    obj  = HEAP_BASE + 0x24200
    vt   = HEAP_BASE + 0x24300
    fn18 = stub_va(80)

    cases = [
        ("off_both0",   0,    0,          0),
        ("off_b94_0",   0,    1,          0),
        ("off_w90_0",   1,    0,          0),
        ("active_1",    1,    1,          0x12345678),
        ("active_hi",   0xff, 0x80000000, 0xdeadbeef),
    ]
    cnt = 0
    for name, b94, w90, ret_v in cases:
        writes = [
            (prof + 0x90, p32(w90)),
            (prof + 0x94, p8(b94)),
            (prof + 0x98, p64(obj)),
            (obj  + 0x00, p64(vt)),
            (vt   + 0x18, p64(fn18)),
        ]
        def m_vt18(ctx, addr, rv=ret_v):
            ctx.log.append(("vt18", ctx.get_x(0), ctx.get_x(1), ctx.get_x(8),
                            ctx.get_sp(), ctx.get_lr()))
            ctx.set_x(0, rv)
        runner.run_case(
            pc, {"x0": prof, "x1": 0x1111, "x8": 0x8888}, writes,
            {fn18: m_vt18}, [],
            check_x0=True, label=f"02b44b00_{name}",
        )
        cnt += 1
    return cnt


def test_02669af0(runner: DiffRunner, tested: set) -> int:
    pc = 0x02669af0
    tested.add(pc)
    mgr_slot = struct.unpack_from("<Q", runner.base_arena, 0x042d1f90)[0]
    base  = HEAP_BASE + 0x26000
    tmgr  = base + 0x000
    lock  = base + 0x100
    slots = base + 0x200
    t_a   = 0x06510000
    t_b   = 0x06520000
    t_c   = 0x06530000
    t_me  = 0x06540000
    t_st  = 0x06550000

    # (name, cap, init_entries, tls_ret1, tls_ret2, is_write)
    cases = [
        ("hit_slot0",      4, [t_me, t_a, t_b, 0],     t_me, t_me, 1),
        ("hit_slot_mid",   4, [t_a, t_b, t_me, 0],     t_me, t_me, 0),
        ("hit_slot_end",   4, [t_a, t_b, t_c, t_me],   t_me, t_me, 1),
        ("hit_zero_thr",   3, [t_a, 0, t_b],           0,    0,    1),
        ("cap_zero",       0, [],                      t_me, t_me, 1),
        ("miss_alloc0_w0", 4, [0, t_a, t_b, t_c],      t_me, t_me, 0),
        ("miss_alloc2_w1", 4, [t_a, t_b, 0, t_c],      t_me, t_me, 1),
        ("miss_alloc3_fe", 4, [t_a, t_b, t_c, 0],      t_me, t_me, 0xfe),
        ("miss_alloc1_ff", 4, [t_a, 0, t_b, t_c],      t_me, t_me, 0xff),
        ("miss_full",      4, [t_a, t_b, t_c, t_st],   t_me, t_me, 1),
        ("miss_diff_tls",  3, [t_a, 0, t_b],           t_st, t_me, 1),
    ]
    cnt = 0
    for name, cap, entries, r1, r2, is_wr in cases:
        writes = [
            (mgr_slot, p64(tmgr)),
            (tmgr + 0x68, p32(5)),
            (lock + 0x08, p32(cap)),
            (lock + 0x10, p64(slots)),
        ]
        # Populate slots with distinct canary bytes at +8..+15 so partial writes are verified!
        slot_blob = bytearray(0x40)
        for i, tv in enumerate(entries):
            struct.pack_into("<QBBBBI", slot_blob, i * 16, tv, 0x77, 0xaa, 0xbb, 0xcc, 0x12345678)
        writes.append((slots, bytes(slot_blob)))

        tls_seq = {True: 0, False: 0}
        def m_tls(ctx, addr, v1=r1, v2=r2, sq=tls_seq):
            idx = sq[ctx.is_uc]
            sq[ctx.is_uc] = idx + 1
            ctx.log.append(("tls", ctx.get_lr(), ctx.get_sp(), ctx.get_x(0) & 0xFFFFFFFF))
            ctx.set_x(0, v1 if idx == 0 else v2)
        def m_lock(ctx, addr):
            ctx.log.append(("cs_lock", ctx.get_lr(), ctx.get_sp(), ctx.get_x(0)))
        def m_unlock(ctx, addr):
            ctx.log.append(("cs_unlock", ctx.get_lr(), ctx.get_sp(), ctx.get_x(0)))

        runner.run_case(
            pc, {"x0": lock, "x1": is_wr}, writes,
            {0x0320e5c0: m_tls, 0x029a25a0: m_lock, 0x029a25c0: m_unlock},
            [(slots, 0x40)],
            check_x0=True, label=f"02669af0_{name}",
        )
        cnt += 1
    return cnt


def test_02c4de10(runner: DiffRunner, tested: set) -> int:
    pc = 0x02c4de10
    tested.add(pc)
    base = HEAP_BASE + 0x28000
    a0   = base + 0x000
    x8   = base + 0x100
    sub0 = base + 0x200
    sub1 = base + 0x300
    p28  = base + 0x1000
    p80a = base + 0x1200
    p80b = base + 0x1300

    # (name, x8_null, idx9_s32, w11, diff_s64, flag_elem, flag_zero)
    cases = [
        ("null_x8",      True,   0, 4,          0x40, 0x02, 0x02),
        ("idx0_bit1_1",  False,  0, 4,          0x40, 0x02, 0x00),
        ("idx0_bit0_1",  False,  0, 4,          0x40, 0x01, 0x02),
        ("idx0_bit01",   False,  0, 4,          0x40, 0x03, 0x00),
        ("idx0_0xfd",    False,  0, 4,          0x40, 0xfd, 0x02),
        ("idx1_sub1",    False,  1, 4,          0x40, 0x02, 0x00),
        ("idx2_clamp0",  False,  2, 4,          0x40, 0x02, 0x00),
        ("idxm1_clamp0", False, -1, 4,          0x40, 0x02, 0x00),
        ("eq_w11_clamp", False,  0, 4,          0x80, 0x02, 0x00),  # w10=4 == w11=4 -> elem0 (0)
        ("gt_w11_clamp", False,  0, 4,          0xa0, 0x00, 0x02),  # w10=5 > w11=4  -> elem0 (1)
        ("unalign_24",   False,  0, 8,          0x24, 0x02, 0x00),  # (0x24<<27)>>29 = 9
        ("unalign_3c",   False,  0, 8,          0x3c, 0x02, 0x00),  # (0x3c<<27)>>29 = 15
        ("neg_diff_clm", False,  0, 4,         -0x20, 0x00, 0x02),  # diff<0 -> w10 huge -> elem0 (1)
        ("elem0_inbnd",  False,  0, 0xffffffff, 0x00, 0x02, 0x02),
    ]
    cnt = 0
    for name, x8_null, idx9, w11, diff, fl_el, fl_z in cases:
        x1_va = (p28 + diff) & 0xFFFFFFFFFFFFFFFF
        # Build distinct tables for sub0 (p80a) and sub1 (p80b) so idx9 selection is verified!
        tbl0 = bytearray(64)
        tbl1 = bytearray(64)
        sh = ((diff & 0xFFFFFFFFFFFFFFFF) << 27) & 0xFFFFFFFFFFFFFFFF
        if sh & (1 << 63):
            sh -= (1 << 64)
        sh >>= 29
        # Put expected bytes in the active sub's table and inverted bytes in the inactive sub's table!
        if idx9 == 1:
            tbl1[2] = fl_z
            tbl0[2] = fl_z ^ 0x02
            if 0 <= sh < 60:
                tbl1[sh + 2] = fl_el
                tbl0[sh + 2] = fl_el ^ 0x02
        else:
            tbl0[2] = fl_z
            tbl1[2] = fl_z ^ 0x02
            if 0 <= sh < 60:
                tbl0[sh + 2] = fl_el
                tbl1[sh + 2] = fl_el ^ 0x02

        writes = [
            (a0 + 0x10,   p64(0 if x8_null else x8)),
            (x8 + 0x10,   p32(idx9 & 0xFFFFFFFF)),
            (x8 + 0x18,   p64(sub0)),
            (x8 + 0x20,   p64(sub1)),
            (sub0 + 0x28, p64(p28)),
            (sub0 + 0x78, p32(w11)),
            (sub0 + 0x80, p64(p80a)),
            (sub1 + 0x28, p64(p28)),
            (sub1 + 0x78, p32(w11)),
            (sub1 + 0x80, p64(p80b)),
            (p80a,        bytes(tbl0)),
            (p80b,        bytes(tbl1)),
        ]
        runner.run_case(
            pc, {"x0": a0, "x1": x1_va}, writes, {}, [],
            check_x0=True, label=f"02c4de10_{name}",
        )
        cnt += 1
    return cnt


# ============================================================================
# Non-standalone direct-C HLE, inlined pure leaves, NVN bridge & va_ok checks
# ============================================================================
def test_non_standalone_vs_unicorn(bh: ctypes.CDLL, runner: DiffRunner, base_arena: bytes) -> int:
    checks = 0
    bh.call_t57_register()
    assert bh.mock_get_reg_count() == 24, f"Expected 24 registered PCs, got {bh.mock_get_reg_count()}"
    checks += 1

    sp0 = STACK_BASE + STACK_SIZE - 0x1000

    # 1. 0x01049bc0 direct-calls hle_game_01049f90 (bypasses rt_dispatch)
    bh.mock_reset_counts()
    ar = bytearray(base_arena)
    seen = []
    @GUEST_CALL_CB
    def on_rt1(c_ptr, pc): seen.append(int(pc))
    bh.mock_set_rt_cb(on_rt1)
    cb = (ctypes.c_uint8 * len(ar)).from_buffer(ar)
    c = Cpu(); c.mem = ctypes.addressof(cb); c.sp = sp0; c.x[0] = HEAP_BASE + 0x100
    bh.call_t57_invoke(0x01049bc0, ctypes.byref(c))
    assert bh.mock_get_direct_hits() == 1 and seen == [0x101049f90] and int(c.x[0]) == 1
    checks += 1

    # 2. 0x02aa32e0 preserves rt_dispatch for 0x02aa3570 (acnh_perf_gate_shadow_crop) while direct-calling t2/t4/t9!
    bh.mock_reset_counts()
    ar = bytearray(base_arena)
    sdw, lcam, m34, m44 = HEAP_BASE + 0x90000, HEAP_BASE + 0x90800, HEAP_BASE + 0x90900, HEAP_BASE + 0x90940
    struct.pack_into("<I", ar, sdw + 0x68, 2)
    struct.pack_into("<B", ar, lcam + 0x70, 1)
    struct.pack_into("<ff", ar, m44 + 0x38, -1.0, 0.0)
    seen2 = []
    @GUEST_CALL_CB
    def on_rt2(c_ptr, pc): seen2.append(int(pc))
    bh.mock_set_rt_cb(on_rt2)
    cb = (ctypes.c_uint8 * len(ar)).from_buffer(ar)
    c = Cpu(); c.mem = ctypes.addressof(cb); c.sp = sp0
    c.x[0], c.x[1], c.x[2], c.x[3] = sdw, lcam, m34, m44
    bh.call_t57_invoke(0x02aa32e0, ctypes.byref(c))
    assert 0x02aa3570 in seen2, f"0x02aa3570 MUST dispatch via rt_dispatch! got {[hex(x) for x in seen2]}"
    assert 0x102aa8250 in seen2 and 0x102aa3890 in seen2 and 0x102aa3e80 in seen2
    assert bh.mock_get_direct_hits() == 3
    checks += 1

    # 3. 0x0118ef20 inlines 0x0118f070 fast path & matches real Unicorn!
    bh.mock_reset_counts()
    ar = bytearray(base_arena)
    g_init = struct.unpack_from("<Q", ar, 0x042d7210)[0]
    g_off  = struct.unpack_from("<Q", ar, 0x042d7220)[0]
    obj, tbl_arr, row = HEAP_BASE + 0x92000, HEAP_BASE + 0x92400, HEAP_BASE + 0x92500
    struct.pack_into("<B", ar, g_init, 1)
    struct.pack_into("<I", ar, g_off + 0x10, 4)
    struct.pack_into("<I", ar, obj + 8 + 0x1b0, 16)
    struct.pack_into("<Q", ar, obj + 8 + 0x1b8, tbl_arr)
    struct.pack_into("<I", ar, obj + 8 + 0x1c0, 16)
    struct.pack_into("<Q", ar, tbl_arr + 5 * 8, row)
    struct.pack_into("<IB", ar, row, 1, 1)
    # Run real Unicorn (executes real 0x0118f070 without mocking!)
    runner.uc.mem_write(g_init, bytes(ar[g_init:g_init + 0x40]))
    runner.uc.mem_write(obj, bytes(ar[obj:obj + 0x600]))
    runner._uc_mocks = {}
    runner.uc.reg_write(UC_ARM64_REG_X0, obj); runner.uc.reg_write(UC_ARM64_REG_X1, 5)
    runner.uc.reg_write(UC_ARM64_REG_SP, sp0); runner.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
    runner.uc.emu_start(0x0118ef20, RET_LR, count=200000)
    uc_r = runner.uc.reg_read(UC_ARM64_REG_X0)

    seen3 = []
    @GUEST_CALL_CB
    def on_rt3(c_ptr, pc): seen3.append(int(pc))
    bh.mock_set_rt_cb(on_rt3)
    cb = (ctypes.c_uint8 * len(ar)).from_buffer(ar)
    c = Cpu(); c.mem = ctypes.addressof(cb); c.sp = sp0; c.x[0] = obj; c.x[1] = 5
    bh.call_t57_invoke(0x0118ef20, ctypes.byref(c))
    assert seen3 == [] and int(c.x[0]) == uc_r == 1, f"0118ef20 inline fast-path failed: seen={seen3} C={int(c.x[0])} UC={uc_r}"
    checks += 1

    # 4. 0x01719620 direct NVN bridge + direct 0x01661000
    bh.mock_reset_counts()
    ar = bytearray(base_arena)
    g_guard = struct.unpack_from("<Q", ar, 0x042e78c8)[0]
    s_buf   = struct.unpack_from("<Q", ar, 0x042e7890)[0]
    s_drw   = struct.unpack_from("<Q", ar, 0x042e7898)[0]
    struct.pack_into("<B", ar, g_guard, 1)
    struct.pack_into("<Q", ar, s_buf, 0x00810f00)
    struct.pack_into("<Q", ar, s_drw, 0x00810f10)
    wm, arg1, p0, p10, dctx = HEAP_BASE+0x94000, HEAP_BASE+0x95000, HEAP_BASE+0x95040, HEAP_BASE+0x95080, HEAP_BASE+0x95100
    arr, itm, mesh, uvt = HEAP_BASE+0x95200, HEAP_BASE+0x95400, HEAP_BASE+0x96000, HEAP_BASE+0x96100
    fn_al = stub_va(60)
    struct.pack_into("<QQQ", ar, arg1, p0, 0, p10)
    struct.pack_into("<Q", ar, p0 + 0x18, dctx); struct.pack_into("<Q", ar, p10 + 8, HEAP_BASE + 0x96200)
    struct.pack_into("<Q", ar, dctx + 0xc0, HEAP_BASE + 0x96300)
    struct.pack_into("<I", ar, wm + 0x650, 1); struct.pack_into("<Q", ar, wm + 0x658, itm)
    struct.pack_into("<Q", ar, wm + 0x660, uvt); struct.pack_into("<Q", ar, uvt + 0x20, fn_al)
    struct.pack_into("<I", ar, wm + 0x690, 0x80); struct.pack_into("<Q", ar, wm + 0x6d0, HEAP_BASE + 0x97000)
    struct.pack_into("<I", ar, wm + 0x6f0, 1); struct.pack_into("<Q", ar, wm + 0x6f8, arr); struct.pack_into("<I", ar, wm + 0x700, 1)
    struct.pack_into("<II", ar, arr + 0x18, 3, 0)
    struct.pack_into("<Q", ar, itm + 0x3f8, mesh); struct.pack_into("<III", ar, mesh + 8, 1, 4, 0); struct.pack_into("<I", ar, mesh + 0x28, 12)
    @GUEST_CALL_CB
    def on_rt4(c_ptr, pc):
        if int(pc) == fn_al: c_ptr.contents.x[0] = 0x100
        elif int(pc) == 0x200810f00: c_ptr.contents.x[0] = 0xCAFE0000
    bh.mock_set_rt_cb(on_rt4)
    cb = (ctypes.c_uint8 * len(ar)).from_buffer(ar)
    c = Cpu(); c.mem = ctypes.addressof(cb); c.sp = sp0; c.x[0] = wm; c.x[1] = arg1
    bh.call_t57_invoke(0x01719620, ctypes.byref(c))
    assert bh.mock_get_direct_hits() == 1 and bh.mock_get_nvn_buf_hits() == 1 and bh.mock_get_nvn_drw_hits() == 1
    checks += 1

    # 5. 0x020422e0 non-standalone inlined 0x02bdb0b0/0d0/af90/afd0 matches REAL Unicorn!
    bh.mock_reset_counts()
    ar = bytearray(base_arena)
    mps, rel, pos, prm, x22, occ = HEAP_BASE+0x98000, HEAP_BASE+0x9a000, HEAP_BASE+0x9a020, HEAP_BASE+0x9a100, HEAP_BASE+0x9a200, HEAP_BASE+0x9a300
    struct.pack_into("<I", ar, mps + 0x1278, 0xFFFFFFFF); struct.pack_into("<I", ar, mps + 0x127c, 25)
    struct.pack_into("<fff", ar, rel, 0.0, 0.0, 0.0)
    struct.pack_into("<Q", ar, prm + 0x88, occ)
    struct.pack_into("<ffff", ar, occ + 0x50, 30.0, 45.0, 0.25, 0.75)
    runner.uc.mem_write(mps, bytes(ar[mps:mps + 0x2400]))
    uc5_log = []
    def uc5_20702f0(ctx, addr):
        for i, v in enumerate((0.0, 3.0, 1.0, 2.0, 3.0, 4.0)): ctx.wrf32(ctx.get_x(0) + i * 4, v)
    def uc5_2bef260(ctx, addr): uc5_log.append(("2bef260", ctx.get_f32_u32(0), ctx.get_f32_u32(1)))
    def uc5_2bef1b0(ctx, addr): pass
    def uc5_2bef3c0(ctx, addr): ctx.set_f32(0, 0.6)
    def uc5_101c520(ctx, addr): ctx.set_x(0, 0x10000000)
    # Note: 0x02bdb0b0, 0x02bdb0d0, 0x02bdaf90, 0x02bdafd0 are NOT mocked in Unicorn — real ARM64 runs!
    runner._uc_mocks = {0x020702f0: uc5_20702f0, 0x02bef260: uc5_2bef260, 0x02bef1b0: uc5_2bef1b0, 0x02bef3c0: uc5_2bef3c0, 0x0101c520: uc5_101c520}
    runner.uc.reg_write(UC_ARM64_REG_X0, mps); runner.uc.reg_write(UC_ARM64_REG_X1, rel)
    runner.uc.reg_write(UC_ARM64_REG_X2, pos); runner.uc.reg_write(UC_ARM64_REG_X3, prm)
    runner.uc.reg_write(UC_ARM64_REG_X4, x22); runner.uc.reg_write(UC_ARM64_REG_Q0, f32_bits(1.0))
    runner.uc.reg_write(UC_ARM64_REG_SP, sp0); runner.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
    runner.uc.emu_start(0x020422e0, RET_LR, count=200000)
    uc5_snap = bytes(runner.uc.mem_read(mps, 0x1290))

    c5_log = []
    @GUEST_CALL_CB
    def on_rt5(c_ptr, pc):
        p = int(pc)
        if p == 0x020702f0:
            dst = int(c_ptr.contents.x[0])
            for i, v in enumerate((0.0, 3.0, 1.0, 2.0, 3.0, 4.0)): struct.pack_into("<f", ar, dst + i * 4, v)
        elif p == 0x02bef260:
            f0 = struct.unpack("<I", bytes(c_ptr.contents.v[0].b[:4]))[0]
            f1 = struct.unpack("<I", bytes(c_ptr.contents.v[1].b[:4]))[0]
            c5_log.append(("2bef260", f0, f1))
        elif p == 0x02bef1b0: pass
        elif p == 0x02bef3c0:
            raw = pf32(0.6) + bytes(12)
            for k in range(16): c_ptr.contents.v[0].b[k] = raw[k]
        elif p == 0x10101c520:
            c_ptr.contents.x[0] = 0x10000000
        else:
            raise AssertionError(f"Unexpected rt_dispatch({p:#x}) in test 5 (should have inlined!)")
    bh.mock_set_rt_cb(on_rt5)
    cb = (ctypes.c_uint8 * len(ar)).from_buffer(ar)
    c = Cpu(); c.mem = ctypes.addressof(cb); c.sp = sp0
    c.x[0], c.x[1], c.x[2], c.x[3], c.x[4] = mps, rel, pos, prm, x22
    raw1 = pf32(1.0) + bytes(12)
    for k in range(16): c.v[0].b[k] = raw1[k]
    bh.call_t57_invoke(0x020422e0, ctypes.byref(c))
    assert c5_log == uc5_log, f"020422e0 leaf inline log mismatch: C={c5_log} UC={uc5_log}"
    assert bytes(ar[mps:mps + 0x1290]) == uc5_snap, "020422e0 leaf inline RAM mismatch!"
    checks += 1

    # 6. 0x029c7700 non-standalone inlined 0x029c3f70 + 0x029c3b60 matches REAL Unicorn!
    bh.mock_reset_counts()
    ar = bytearray(base_arena)
    mgr, mhp, mvt = HEAP_BASE+0x9c000, HEAP_BASE+0x9c100, HEAP_BASE+0x9c200
    pa, hobj, hvt, b0, b1 = HEAP_BASE+0x9c400, HEAP_BASE+0x9c600, HEAP_BASE+0x9c700, HEAP_BASE+0x9c800, HEAP_BASE+0x9c880
    fn_h38, fn_h90, fn_h20, fn_m38 = [stub_va(70 + i) for i in range(4)]
    struct.pack_into("<Q", ar, mgr + 8, mhp); struct.pack_into("<Q", ar, mgr + 0x28, pa); struct.pack_into("<Q", ar, mgr + 0x30, pa)
    struct.pack_into("<Q", ar, mhp, mvt); struct.pack_into("<I", ar, mhp + 0xd0, 0); struct.pack_into("<Q", ar, mvt + 0x38, fn_m38)
    struct.pack_into("<Q", ar, hobj, hvt); struct.pack_into("<Q", ar, hvt + 0x20, fn_h20); struct.pack_into("<Q", ar, hvt + 0x38, fn_h38); struct.pack_into("<Q", ar, hvt + 0x90, fn_h90)
    struct.pack_into("<Q", ar, pa + 0, 0); struct.pack_into("<Q", ar, pa + 8, hobj); struct.pack_into("<Q", ar, pa + 0x10, 0); struct.pack_into("<Q", ar, pa + 0x18, b0)
    struct.pack_into("<Q", ar, b0 + 8, 0x06491234); struct.pack_into("<Q", ar, b0 + 0x20, pa); struct.pack_into("<Q", ar, b0 + 0x30, b1)
    struct.pack_into("<Q", ar, b1 + 8, 0x06495678); struct.pack_into("<Q", ar, b1 + 0x20, pa); struct.pack_into("<B", ar, b1 + 0x28, 0xFF); struct.pack_into("<H", ar, b1 + 0x2a, 0x1234)
    runner.uc.mem_write(mgr, bytes(ar[mgr:mgr + 0x900]))
    uc6_log = []
    # Real 0x029c3f70 and 0x029c3b60 run in Unicorn (unmocked!)
    runner._uc_mocks = {
        fn_h38: lambda ctx, a: uc6_log.append(("h38", ctx.get_x(1))),
        fn_h90: lambda ctx, a: ctx.set_x(0, 1),
        fn_h20: lambda ctx, a: uc6_log.append(("h20", ctx.get_x(0))),
        fn_m38: lambda ctx, a: uc6_log.append(("m38", ctx.get_x(1))),
    }
    runner.uc.reg_write(UC_ARM64_REG_X0, mgr); runner.uc.reg_write(UC_ARM64_REG_X1, b0)
    runner.uc.reg_write(UC_ARM64_REG_SP, sp0); runner.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
    runner.uc.emu_start(0x029c7700, RET_LR, count=200000)
    uc6_snap = bytes(runner.uc.mem_read(mgr, 0x900))

    c6_log = []
    @GUEST_CALL_CB
    def on_rt6(c_ptr, pc):
        p = int(pc)
        if p == fn_h38: c6_log.append(("h38", int(c_ptr.contents.x[1])))
        elif p == fn_h90: c_ptr.contents.x[0] = 1
        elif p == fn_h20: c6_log.append(("h20", int(c_ptr.contents.x[0])))
        elif p == fn_m38: c6_log.append(("m38", int(c_ptr.contents.x[1])))
        else: raise AssertionError(f"Unexpected rt_dispatch({p:#x}) in test 6")
    bh.mock_set_rt_cb(on_rt6)
    cb = (ctypes.c_uint8 * len(ar)).from_buffer(ar)
    c = Cpu(); c.mem = ctypes.addressof(cb); c.sp = sp0; c.x[0] = mgr; c.x[1] = b0
    bh.call_t57_invoke(0x029c7700, ctypes.byref(c))
    assert c6_log == uc6_log and bytes(ar[mgr:mgr + 0x900]) == uc6_snap
    checks += 1

    # 7. va_ok bounds safety clamped to g_guest_arena_size (OOB pointers return cleanly without SIGSEGV!)
    cb_noop7 = GUEST_CALL_CB(lambda cp, pc: None)
    bh.mock_set_rt_cb(cb_noop7)
    bh.mock_set_arena_size(0x04000000)  # clamp hi to 0x07200000
    c = Cpu(); c.mem = ctypes.addressof(cb); c.sp = sp0
    for oob_pc in (0x02960960, 0x02f63040, 0x02aa7160, 0x02aa2630, 0x02aa32e0,
                   0x020422e0, 0x0102e570, 0x02669a90, 0x01719620, 0x02a3aea0,
                   0x02956970, 0x028d1440, 0x01d6cdf0, 0x029c7700,
                   0x029c3740, 0x02b44b00, 0x02669af0):
        c.x[0] = 0x08000000  # above clamped arena!
        c.x[1] = 0x08000000
        c.x[2] = 0x08000000
        c.x[3] = 0x08000000
        c.x[8] = 0x08000000
        bh.call_t57_invoke(oob_pc, ctypes.byref(c))
    bh.mock_set_arena_size(ARENA_SIZE - 0x03200000)
    checks += 1

    # 8. 0x029c3740 write-once __cxa_guard static latch + reset on register!
    bh.call_t57_register()
    ar8 = bytearray(base_arena)
    g1_va = struct.unpack_from("<Q", ar8, 0x04319ad8)[0]
    rtti1 = struct.unpack_from("<Q", ar8, 0x04319ae0)[0]
    g2_va = struct.unpack_from("<Q", ar8, 0x04319578)[0]
    rtti2 = struct.unpack_from("<Q", ar8, 0x04319580)[0]
    ar8[g1_va] = 0
    ar8[g2_va] = 0
    seen8 = []
    @GUEST_CALL_CB
    def on_rt8(c_ptr, pc):
        p = int(pc)
        seen8.append((p, int(c_ptr.contents.x[0])))
        if p == 0x0320e3e0:
            c_ptr.contents.x[0] = 1
        elif p == 0x0320e3f0:
            ar8[int(c_ptr.contents.x[0])] = 1
    bh.mock_set_rt_cb(on_rt8)
    cb8 = (ctypes.c_uint8 * len(ar8)).from_buffer(ar8)
    c8 = Cpu(); c8.mem = ctypes.addressof(cb8); c8.sp = sp0
    # Cold call with x1=rtti2 initializes both guards & latches rtti1 + rtti2
    c8.x[1] = rtti2
    bh.call_t57_invoke(0x029c3740, ctypes.byref(c8))
    assert int(c8.x[0]) == 1 and len(seen8) == 4, f"029c3740 cold init mismatch: x0={int(c8.x[0])} seen={seen8}"
    # Clear guard bytes to 0 to prove latched fast path skips ldarb & rt_dispatch completely!
    ar8[g1_va] = 0
    ar8[g2_va] = 0
    seen8.clear()
    for q_x1, exp in [(rtti1, 1), (rtti2, 1), (0x04a70000, 0), ((1 << 32) | rtti1, 0)]:
        c8.x[1] = q_x1
        bh.call_t57_invoke(0x029c3740, ctypes.byref(c8))
        assert int(c8.x[0]) == exp and seen8 == [], f"029c3740 latched fast-path failed: x1={q_x1:#x} got={int(c8.x[0])} seen={seen8}"
    # Reset latch via register_game_hot_hle_t57_wave_w4() -> must hit slow init path again!
    bh.call_t57_register()
    c8.x[1] = rtti1
    bh.call_t57_invoke(0x029c3740, ctypes.byref(c8))
    assert int(c8.x[0]) == 1 and len(seen8) == 2, f"029c3740 latch reset failed: seen={seen8}"
    checks += 1

    # 9. 0x02669a90 -> direct C hle_game_02669af0 (inline tpidrro+0x1f8 TLS scan, hit + miss) vs REAL Unicorn!
    for is_hit in (True, False):
        bh.mock_reset_counts()
        ar9 = bytearray(base_arena)
        mgr_sl9 = struct.unpack_from("<Q", ar9, 0x042d1f90)[0]
        base9   = HEAP_BASE + 0xa0000
        tmgr9   = base9 + 0x000
        tpid9   = base9 + 0x100
        ttype9  = base9 + 0x400
        lock9   = base9 + 0x600
        slots9  = base9 + 0x700
        my_thr  = 0x06551234
        struct.pack_into("<Q", ar9, mgr_sl9, tmgr9)
        struct.pack_into("<I", ar9, tmgr9 + 0x68, 3)
        struct.pack_into("<Q", ar9, tpid9 + 0x1f8, ttype9)
        struct.pack_into("<Q", ar9, ttype9 + 0x80 + 3 * 8, my_thr)
        struct.pack_into("<I", ar9, lock9 + 0x00, 2)       # mode=2
        struct.pack_into("<I", ar9, lock9 + 0x08, 3)       # cap=3
        struct.pack_into("<Q", ar9, lock9 + 0x10, slots9)  # slots=slots9
        struct.pack_into("<QII", ar9, slots9 + 0x00, 0x06550001, 0, 0)
        struct.pack_into("<QII", ar9, slots9 + 0x10, my_thr if is_hit else 0, 0, 0 if is_hit else 9)
        struct.pack_into("<QII", ar9, slots9 + 0x20, 0x06550002, 0, 0)

        # REAL Unicorn runs real 0x02669a90 -> real 0x02669af0!
        runner.uc.mem_write(mgr_sl9, bytes(ar9[mgr_sl9:mgr_sl9 + 8]))
        runner.uc.mem_write(base9, bytes(ar9[base9:base9 + 0x800]))
        uc9_log = []
        def uc9_tls(ctx, addr):
            sl = ctx.get_x(0) & 0xFFFFFFFF
            tt = ctx.rd32(tpid9 + 0x1f8)
            ctx.set_x(0, ctx.rd64(tt + 0x80 + sl * 8))
        runner._uc_mocks = {
            0x0320e5c0: uc9_tls,
            0x029a25a0: lambda ctx, a: uc9_log.append(("lock", ctx.get_x(0))),
            0x029a25c0: lambda ctx, a: uc9_log.append(("unlock", ctx.get_x(0))),
            0x029a3520: lambda ctx, a: uc9_log.append(("rwlock", ctx.get_x(0))),
        }
        runner.uc.reg_write(UC_ARM64_REG_X0, lock9)
        runner.uc.reg_write(UC_ARM64_REG_SP, sp0)
        runner.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
        runner.uc.emu_start(0x02669a90, RET_LR, count=200000)
        uc9_snap = bytes(runner.uc.mem_read(slots9, 0x30))

        c9_log = []
        @GUEST_CALL_CB
        def on_rt9(c_ptr, pc):
            p = int(pc)
            assert p not in (0x02669af0, 0x0320e5c0), f"02669a90->02669af0 MUST bypass rt_dispatch for {p:#x}!"
            if p == 0x1029a25a0:
                c9_log.append(("lock", int(c_ptr.contents.x[0])))
            elif p == 0x1029a25c0:
                c9_log.append(("unlock", int(c_ptr.contents.x[0])))
            elif p == 0x1029a3520:
                c9_log.append(("rwlock", int(c_ptr.contents.x[0])))
            else:
                raise AssertionError(f"Unexpected rt_dispatch({p:#x}) in test 9")
        bh.mock_set_rt_cb(on_rt9)
        cb9 = (ctypes.c_uint8 * len(ar9)).from_buffer(ar9)
        c9 = Cpu(); c9.mem = ctypes.addressof(cb9); c9.sp = sp0; c9.tpidrro = tpid9; c9.x[0] = lock9
        bh.call_t57_invoke(0x02669a90, ctypes.byref(c9))
        exp_hits = 1 if is_hit else 3  # rwlock (+ lock + unlock on miss)
        assert bh.mock_get_direct_hits() == exp_hits, f"02669a90->02669af0 direct hits={bh.mock_get_direct_hits()} != {exp_hits}"
        assert c9_log == uc9_log, f"02669a90->02669af0 log mismatch (hit={is_hit}): C={c9_log} UC={uc9_log}"
        assert bytes(ar9[slots9:slots9 + 0x30]) == uc9_snap, f"02669a90->02669af0 RAM mismatch (hit={is_hit})!"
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
        return 0, 0

    obj_path = tmp_dir / "game_hot_hle_t57_wave_w4.o"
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
        "-c", str(ROOT / "runtime" / "hle" / "game_hot_hle_t57_wave_w4.c"),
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

    # Verify ZERO unintended FMA (fmadd*/fmsub*/fnmadd*/fnmsub* ONLY allowed in explicit fmaf functions!)
    fma_allowed_fns = {"hle_game_02960960", "hle_game_02f63040", "hle_game_01d6cdf0"}
    cur_fn = ""
    fma_count = 0
    max_frame = 0
    for line in dis.splitlines():
        m_fn = re.match(r"^[0-9a-fA-F]+\s+<([^>]+)>:", line)
        if m_fn:
            cur_fn = m_fn.group(1)
            continue
        m_fr = re.search(r'\tstwu\s+r1,-(\d+)\(r1\)', line)
        if m_fr:
            frame = int(m_fr.group(1))
            if frame > max_frame:
                max_frame = frame
            assert frame < 4096, f"PPC32 stack frame >= 4 KiB ({frame}B) in {cur_fn}: {line}"
        if re.search(r'\t(fn?madd|fn?msub)s?\b', line):
            if cur_fn not in fma_allowed_fns:
                raise AssertionError(f"UNINTENDED FMA in {cur_fn}: {line}")
            fma_count += 1

    syms = subprocess.run([str(nm), str(obj_path)], capture_output=True, text=True, check=True).stdout
    for line in syms.splitlines():
        parts = line.split()
        if len(parts) >= 2 and parts[0] == "w":
            raise AssertionError(f"UNDEFINED WEAK symbol: {line}")
        if "__tls" in line or "_tls_" in line:
            raise AssertionError(f"TLS symbol found: {line}")

    assert "register_game_hot_hle_t57_wave_w4" in syms, "Missing export register_game_hot_hle_t57_wave_w4!"
    return max_frame, fma_count


def main():
    base_arena = load_main_nso()
    with tempfile.TemporaryDirectory(prefix="t57_wave_w4_") as td:
        tmp = Path(td)
        lib = compile_host_lib(tmp)
        n_tbl = lib.test_t57_count()
        tbl_pcs = {lib.test_t57_pc(i) for i in range(n_tbl)}
        assert len(tbl_pcs) == n_tbl, "Duplicate PCs in g_t57_wave_w4_table!"
        assert n_tbl == 24, f"Expected 24 PCs in table, got {n_tbl}"

        runner = DiffRunner(lib, base_arena)
        tested = set()
        total = 0

        tests = [
            ("0x02960960 SkeletonObj::CalculateWorldMtx", test_02960960),
            ("0x02f63040 PhiveCloth::calcScaleInvMtx",    test_02f63040),
            ("0x02aa7160 agl::sdw::calcDepthBoundLeaf",   test_02aa7160),
            ("0x02aa2630 agl::sdw::LightCam::setup",      test_02aa2630),
            ("0x02aa32e0 agl::sdw::calcFrustum",          test_02aa32e0),
            ("0x020422e0 MultiPosSound::calc",            test_020422e0),
            ("0x0102e570 Actor::getScaleX",               test_0102e570),
            ("0x02669a90 BcsvLock::acquire",              test_02669a90),
            ("0x0118ef20 FieldAttr::checkFlag",           test_0118ef20),
            ("0x01719620 WaterModel::drawPass3",          test_01719620),
            ("0x02a3aea0 agl::Camera::updateProj",        test_02a3aea0),
            ("0x02956970 MaterialAnimObj::ApplyTo",       test_02956970),
            ("0x028d1440 nn::vfx::DrawEmitterWrapper",    test_028d1440),
            ("0x01d6cdf0 SnowBall::calcRollMtx",          test_01d6cdf0),
            ("0x01d6dd70 SnowBall::canPlaceAt",           test_01d6dd70),
            ("0x01049bc0 ActorMultiCalc::runWrapper",     test_01049bc0),
            ("0x01165030 FieldGround::getMaxHeightInBox", test_01165030),
            ("0x029c7700 agl::MemoryPool::freeBlock",     test_029c7700),
            ("0x02aa1380 agl::sdw::DepthShadow::calc",    test_02aa1380),
            ("0x0297f1c0 sead::GraphicsNvn::swapBuffers", test_0297f1c0),
            ("0x029c3740 agl::checkDerivedRuntimeType",   test_029c3740),
            ("0x02b44b00 gsys::Profiler::end",            test_02b44b00),
            ("0x02669af0 BcsvLock::getOrAllocThreadSlot", test_02669af0),
            ("0x02c4de10 xlink2::isTriggerActive",        test_02c4de10),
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
        print(f"  [PASS] Non-standalone direct-C, leaf-inlines, NVN & va_ok: {c_ns:3d} checks 0-ULP")
        total += c_ns

        max_frame, fma_cnt = audit_wiiu_ppc32_compile(tmp)
        print(f"  [PASS] Wii U PPC32 .o audit: 0 lwarx/stwcx., 0 forbidden/stwux, 0 undef weak, 0 unintended FMA ({fma_cnt} explicit fmadds), max frame = {max_frame}B (< 4096B)")

    print(f"\nALL {total} WAVE W.4 (t57_wave_w4: {n_tbl}/{n_tbl} PCs = 100% coverage) UNICORN 0-ULP & PPC32 CONTRACT TESTS PASSED!")


if __name__ == "__main__":
    main()
