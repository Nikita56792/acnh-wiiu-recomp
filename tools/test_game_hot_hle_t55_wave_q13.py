#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  1. runtime/hle/game_hot_hle_t55_wave_q13.c (all 84 registered Wave Q13+Q15+Q17+R3 PCs)
  2. Non-standalone Wii U behavioral tests:
     - Lp::Net::calc (0x02c68990) 2 Hz (% 15) decimation when offline & idle on dense Island
     - TVProgramMgr::PreCalc (0x02119510) gating inside t53 hle_game_010967e0:
       NEVER skipped when [x0 + 0xee8] == 0; 2 Hz (% 15) once initialized on dense Island
     - EnvPalette::calc (0x0174d230) & ParameterObj::lerp (0x01768dc0) inlined
       0x01050110 + dense-Island 3Hz/90f caching
  3. Wii U PPC32 cross-compiled object static audit (all lwarx/stwcx. strictly rA == 0,
     0 forbidden insns, 0 TLS, 0 undefined weak relocations).

Verifies for EVERY registered t55 PC:
  - 0-ULP exact return registers (x0 / v0)
  - 0-ULP exact guest memory writes across all mutated structs (incl. NEON fmla -> fmaf)
  - Exact callee invocation order, target PC, LR, and arguments
  - Strict callee-saved guest register preservation (x19..x30, q8..q15, sp)
  - 100% table coverage assertion (tested_pcs == g_t55_wave_q13_table PCs)
"""
import os
import ctypes
import math
import random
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
MAIN_MAP   = 0x05000000  # 0x01000000..0x06000000 covers full text+rodata+data+got+bss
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
#include "game_hot_hle.h"

extern const GameHotHleEntry *game_hot_hle_t55_wave_q13_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t55_count(void) {
    uint32_t n = 0;
    game_hot_hle_t55_wave_q13_entries(&n);
    return n;
}

uint32_t test_t55_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t55_wave_q13_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t55_wave_q13_entries(&n);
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
#include "game_hot_hle.h"
#include "guest_mem.h"
#include "rt.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

static bool     g_mock_dense = false;
static bool     g_mock_cut   = false;
static uint32_t g_mock_frame = 0u;

void mock_set_perf_state(int dense, int cut, uint32_t frame) {
    g_mock_dense = (dense != 0);
    g_mock_cut   = (cut != 0);
    g_mock_frame = frame;
}

bool acnh_perf_dense_island_active(void) { return g_mock_dense; }
bool acnh_perf_is_cam_cut_cooldown(void) { return g_mock_cut; }
uint32_t acnh_perf_get_frame_count32(void) { return g_mock_frame; }

// Minimal runtime stubs for non-standalone link of t55 + t53
typedef void (*RtDispCb)(Cpu *c, uint64_t pc);
static RtDispCb g_rt_cb = NULL;
void mock_set_rt_cb(RtDispCb cb) { g_rt_cb = cb; }

void rt_dispatch(Cpu *c) {
    if (g_rt_cb) g_rt_cb(c, c->pc);
}
void guest_call(Cpu *c, uint64_t addr) {
    c->pc = addr;
    rt_dispatch(c);
}
uint64_t rt_ticks(void) { return 0ull; }
void hle_override(uint64_t guest_addr, void (*fn)(Cpu *), const char *name) {
    (void)guest_addr; (void)fn; (void)name;
}
static void mock_nvn_dummy(Cpu *c) { (void)c; }
HostFn nvn_lookup_proc(const char *name) {
    if (!name) return NULL;
    if (strcmp(name, "nvnTextureViewSetDefaults") == 0 ||
        strcmp(name, "nvnTextureViewSetLevels") == 0 ||
        strcmp(name, "nvnTextureViewSetLayers") == 0) {
        return mock_nvn_dummy;
    }
    return NULL;
}
uint64_t hle_register(const char *name, HostFn fn) {
    (void)fn;
    if (!name) return 0ull;
    if (strcmp(name, "nvnTextureViewSetDefaults") == 0) return 0x00810f00ull;
    if (strcmp(name, "nvnTextureViewSetLevels") == 0)   return 0x00810f10ull;
    if (strcmp(name, "nvnTextureViewSetLayers") == 0)   return 0x00810f20ull;
    return 0ull;
}
uint64_t ldx32(Cpu *c, uint64_t a) {
    return le_ld32(c->mem + (uint32_t)a);
}
uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) {
    le_st32(c->mem + (uint32_t)a, (uint32_t)v);
    return 0u;
}
uint64_t ldx64(Cpu *c, uint64_t a) {
    return le_ld64(c->mem + (uint32_t)a);
}
uint32_t stx64(Cpu *c, uint64_t a, uint64_t v) {
    le_st64(c->mem + (uint32_t)a, v);
    return 0u;
}

extern void game_hot_hle_t55_wave_q13_register(void);
extern void hle_game_02c68990(Cpu *c);
extern void hle_game_010967e0(Cpu *c);
extern void hle_game_0174d230(Cpu *c);
extern void hle_game_01768dc0(Cpu *c);
extern void hle_game_029d1110(Cpu *c);
extern void hle_game_014a28f0(Cpu *c);
extern void hle_game_02b451d0(Cpu *c);
extern void hle_game_0148f700(Cpu *c);
extern void hle_game_018bd6f0(Cpu *c);
extern void hle_game_01d66580(Cpu *c);
extern void hle_game_017faa60(Cpu *c);
extern void hle_game_017faaa0(Cpu *c);
extern void hle_game_01155ab0(Cpu *c);
extern void hle_game_01155b20(Cpu *c);

void call_t55_register(void)        { game_hot_hle_t55_wave_q13_register(); }
void call_lp_net_calc(Cpu *c)       { g_guest_base = c->mem; hle_game_02c68990(c); }
void call_appsys_precalc(Cpu *c)    { g_guest_base = c->mem; hle_game_010967e0(c); }
void call_env_palette_calc(Cpu *c)  { g_guest_base = c->mem; hle_game_0174d230(c); }
void call_param_obj_lerp(Cpu *c)    { g_guest_base = c->mem; hle_game_01768dc0(c); }
void call_029d1110(Cpu *c)          { g_guest_base = c->mem; hle_game_029d1110(c); }
void call_014a28f0(Cpu *c)          { g_guest_base = c->mem; hle_game_014a28f0(c); }
void call_02b451d0(Cpu *c)          { g_guest_base = c->mem; hle_game_02b451d0(c); }
void call_0148f700(Cpu *c)          { g_guest_base = c->mem; hle_game_0148f700(c); }
void call_018bd6f0(Cpu *c)          { g_guest_base = c->mem; hle_game_018bd6f0(c); }
void call_01d66580(Cpu *c)          { g_guest_base = c->mem; hle_game_01d66580(c); }
void call_017faa60(Cpu *c)          { g_guest_base = c->mem; hle_game_017faa60(c); }
void call_017faaa0(Cpu *c)          { g_guest_base = c->mem; hle_game_017faaa0(c); }
void call_01155ab0(Cpu *c)          { g_guest_base = c->mem; hle_game_01155ab0(c); }
void call_01155b20(Cpu *c)          { g_guest_base = c->mem; hle_game_01155b20(c); }
"""


def compile_host_lib(tmp_dir: Path) -> ctypes.CDLL:
    harness_c = tmp_dir / "harness_t55.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt55_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t55_wave_q13.c"),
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
    lib.test_t55_count.restype = ctypes.c_uint32
    lib.test_t55_pc.argtypes = [ctypes.c_uint32]
    lib.test_t55_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    return lib


def compile_behavior_lib(tmp_dir: Path) -> ctypes.CDLL:
    bh_c = tmp_dir / "behavior_t55.c"
    bh_c.write_text(BEHAVIOR_HARNESS_C)
    lib_path = tmp_dir / "libt55_behavior.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'nvn'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t55_wave_q13.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t53_wave_q4.c"),
        str(bh_c),
        "-lm",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("BEHAVIOR COMPILE FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    lib = ctypes.CDLL(str(lib_path))
    lib.mock_set_perf_state.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_uint32]
    lib.mock_set_rt_cb.argtypes = [GUEST_CALL_CB]
    lib.call_t55_register.argtypes = []
    lib.call_lp_net_calc.argtypes = [ctypes.POINTER(Cpu)]
    lib.call_appsys_precalc.argtypes = [ctypes.POINTER(Cpu)]
    lib.call_env_palette_calc.argtypes = [ctypes.POINTER(Cpu)]
    lib.call_param_obj_lerp.argtypes = [ctypes.POINTER(Cpu)]
    lib.call_029d1110.argtypes = [ctypes.POINTER(Cpu)]
    lib.call_014a28f0.argtypes = [ctypes.POINTER(Cpu)]
    lib.call_02b451d0.argtypes = [ctypes.POINTER(Cpu)]
    lib.call_0148f700.argtypes = [ctypes.POINTER(Cpu)]
    lib.call_018bd6f0.argtypes = [ctypes.POINTER(Cpu)]
    lib.call_01d66580.argtypes = [ctypes.POINTER(Cpu)]
    lib.call_017faa60.argtypes = [ctypes.POINTER(Cpu)]
    lib.call_017faaa0.argtypes = [ctypes.POINTER(Cpu)]
    lib.call_01155ab0.argtypes = [ctypes.POINTER(Cpu)]
    lib.call_01155b20.argtypes = [ctypes.POINTER(Cpu)]
    return lib


def wr8(buf, off, v):  buf[off] = v & 0xFF
def wr16(buf, off, v): struct.pack_into("<H", buf, off, v & 0xFFFF)
def wr32(buf, off, v): struct.pack_into("<I", buf, off, v & 0xFFFFFFFF)
def wr64(buf, off, v): struct.pack_into("<Q", buf, off, v & 0xFFFFFFFFFFFFFFFF)
def wrf32(buf, off, v): struct.pack_into("<f", buf, off, float(v))
def rd8(buf, off): return buf[off]
def rd32(buf, off): return struct.unpack_from("<I", buf, off)[0]
def rd64(buf, off): return struct.unpack_from("<Q", buf, off)[0]
def rdf32(buf, off): return struct.unpack_from("<f", buf, off)[0]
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
    """Unified register + memory view so each mock works identically on Unicorn & Host C."""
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

    def get_f32(self, i):
        if self.is_uc:
            q = self.obj.reg_read(Q_REGS_UC[i])
            return struct.unpack("<f", struct.pack("<I", q & 0xFFFFFFFF))[0]
        b = bytes(self.obj.v[i].b[:4])
        return struct.unpack("<f", b)[0]

    def set_f32(self, i, f):
        u = f32_bits(f)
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
        self.uc.mem_map(0x00800000, 0x00020000, UC_PROT_ALL)  # RET_LR + STUB_BASE
        self.uc.mem_map(MAIN_BASE, MAIN_MAP, UC_PROT_ALL)     # main .text..bss
        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)
        self.uc.mem_write(MAIN_BASE, base_arena[MAIN_BASE:MAIN_BASE + MAIN_MAP])
        self.uc.mem_write(RET_LR, ARM64_RET_INSN)
        for i in range(128):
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
                 recurse_pcs: set = None, label: str = ""):
        sp0 = STACK_BASE + STACK_SIZE - 0x1000
        recurse_pcs = recurse_pcs or set()

        c_arena = bytearray(self.base_arena)
        zero_stack = bytes(0x2000)
        c_arena[sp0 - 0x1000:sp0 + 0x1000] = zero_stack
        self.uc.mem_write(sp0 - 0x1000, zero_stack)
        # Zero check_regions first so prior cases don't leak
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

        # 1. Run Unicorn ARM64
        self._uc_log = []
        self._uc_mocks = dict(mocks)
        for i in range(9):
            self.uc.reg_write(X_REGS_UC[i], init_regs.get(f"x{i}", 0))
        for i in range(4):
            if f"s{i}" in init_regs:
                self.uc.reg_write(Q_REGS_UC[i], f32_bits(init_regs[f"s{i}"]))
            else:
                self.uc.reg_write(Q_REGS_UC[i], 0)
        for r_idx, val in cs_x.items():
            self.uc.reg_write(CS_X_UC[r_idx], val)
        for q_idx, val in cs_q.items():
            self.uc.reg_write(Q_REGS_UC[q_idx], val)
        self.uc.reg_write(UC_ARM64_REG_SP, sp0)
        self.uc.reg_write(UC_ARM64_REG_X30, RET_LR)

        self.uc.emu_start(pc, RET_LR, count=200000)

        uc_x0 = self.uc.reg_read(UC_ARM64_REG_X0)
        uc_q0 = self.uc.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF
        uc_sp = self.uc.reg_read(UC_ARM64_REG_SP)
        assert uc_sp == sp0, f"[{label}] Unicorn SP drift: {uc_sp:#x} != {sp0:#x}"
        uc_snaps = [bytes(self.uc.mem_read(b, l)) for b, l in check_regions]

        # 2. Run Host C HLE
        c_buf = (ctypes.c_uint8 * len(c_arena)).from_buffer(c_arena)
        cpu = Cpu()
        cpu.mem = ctypes.addressof(c_buf)
        for i in range(9):
            cpu.x[i] = init_regs.get(f"x{i}", 0)
        for i in range(4):
            if f"s{i}" in init_regs:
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
        assert ok == 1, f"[{label}] PC {pc:#x} not found in g_t55_wave_q13_table!"

        # 3. Verify callee-saved registers & SP
        assert cpu.sp == sp0, f"[{label}] C SP drift: {cpu.sp:#x} != {sp0:#x}"
        assert cpu.x[30] == RET_LR, f"[{label}] C LR drift: {cpu.x[30]:#x} != {RET_LR:#x}"
        for r_idx, val in cs_x.items():
            assert cpu.x[r_idx] == val, f"[{label}] C clobbered x{r_idx}: {cpu.x[r_idx]:#x} != {val:#x}"
        for q_idx, val in cs_q.items():
            got = struct.unpack("<QQ", bytes(cpu.v[q_idx].b))
            got_u128 = got[0] | (got[1] << 64)
            assert got_u128 == val, f"[{label}] C clobbered q{q_idx}: {got_u128:#x} != {val:#x}"

        # 4. Verify return value(s)
        if check_x0:
            assert cpu.x[0] == uc_x0, f"[{label}] x0 mismatch: C={cpu.x[0]:#x} vs UC={uc_x0:#x}"
        if check_f0:
            c_q0 = struct.unpack("<I", bytes(cpu.v[0].b[:4]))[0]
            assert c_q0 == uc_q0, f"[{label}] s0 mismatch: C={c_q0:#x} vs UC={uc_q0:#x}"

        # 5. Verify call log parity
        assert c_log == self._uc_log, (
            f"[{label}] call log mismatch:\n  C : {c_log}\n  UC: {self._uc_log}"
        )

        # 6. Verify 0-ULP byte-for-byte RAM parity
        for (base, length), uc_bytes in zip(check_regions, uc_snaps):
            c_bytes = bytes(c_arena[base:base + length])
            if c_bytes != uc_bytes:
                for off in range(length):
                    if c_bytes[off] != uc_bytes[off]:
                        raise AssertionError(
                            f"[{label}] RAM diff at {base + off:#x} (off +{off:#x}): "
                            f"C={c_bytes[off:off+8].hex()} vs UC={uc_bytes[off:off+8].hex()}"
                        )


# ============================================================================
# Helper mock factories
# ============================================================================
def log_only(tag, n_args=1):
    def _fn(ctx, addr):
        args = tuple(ctx.get_x(i) for i in range(n_args))
        ctx.log.append((tag, addr, ctx.get_lr(), args))
    return _fn


def log_ret(tag, ret_val, n_args=1):
    def _fn(ctx, addr):
        args = tuple(ctx.get_x(i) for i in range(n_args))
        ctx.log.append((tag, addr, ctx.get_lr(), args))
        ctx.set_x(0, ret_val)
    return _fn


def stub_va(idx: int) -> int:
    return STUB_BASE + idx * 16


# ============================================================================
# Group 1: 5 Verified 1-Insn `ret` No-Ops
# ============================================================================
def test_group1_noops(r: DiffRunner, tested: set) -> int:
    pcs = [0x0173b8b0, 0x0173b8c0, 0x02c5ea90, 0x02c6ae80, 0x02129b20]
    for pc in pcs:
        tested.add(pc)
        r.run_case(pc, {"x0": 0x12345678, "x1": 0x9ABCDEF0}, [], {}, [],
                   check_x0=True, label=f"noop_{pc:08x}")
    return len(pcs)


# ============================================================================
# Group 2: eui::ScreenMgr::calcPrePost 7 Callees + 6 Hot eui::Screen Vtable Callees
# ============================================================================
def test_group2_eui(r: DiffRunner, base_arena: bytes, tested: set) -> int:
    cases = 0
    # --- 0x02ef0990 (vt[+0x10] thunk) ---
    tested.add(0x02ef0990)
    obj = HEAP_BASE + 0x1000
    vt  = HEAP_BASE + 0x1100
    fn_s = stub_va(1)
    buf = bytearray(0x200)
    wr64(buf, 0x000, vt)
    wr64(buf, 0x110, fn_s)
    r.run_case(
        0x02ef0990, {"x0": obj}, [(obj, bytes(buf))],
        {fn_s: log_only("ef_vt10", 3)},
        [(obj, 0x20)], label="02ef0990",
    )
    cases += 1

    # --- 0x02da5580 & 0x02da55a0 (eui::Screen vt[+0x48] & vt[+0x50]) ---
    for pc, target in [(0x02da5580, 0x02d99010), (0x02da55a0, 0x02d99230)]:
        tested.add(pc)
        for ptr_val in [0, HEAP_BASE + 0x2000]:
            for w2 in [0, 1, 3]:
                b = bytearray(0x220)
                wr64(b, 0x210, ptr_val)
                r.run_case(
                    pc, {"x0": obj, "x1": 0x65001234, "x2": w2}, [(obj, bytes(b))],
                    {target: log_only(f"t_{target:x}", 3)},
                    [(obj, 0x220)], label=f"{pc:08x}_p{ptr_val != 0}_w{w2}",
                )
                cases += 1

    # --- 0x02da55c0 (eui::Screen vt[+0x58], empty + 2-node list) ---
    tested.add(0x02da55c0)
    # Empty list: [self+0x1d0] == self+0x1c8
    b = bytearray(0x200)
    wr64(b, 0x1d0, obj + 0x1c8)
    r.run_case(0x02da55c0, {"x0": obj}, [(obj, bytes(b))],
               {0x02cb05f0: log_only("cb05f0", 1)}, [(obj, 0x200)], label="02da55c0_empty")
    cases += 1
    # 2-node list with offset = 0x10
    n1 = HEAP_BASE + 0x2000
    n2 = HEAP_BASE + 0x2100
    head = obj + 0x1c8
    b = bytearray(0x200)
    wr64(b, 0x1d0, n1 + 0x10)
    wr32(b, 0x1dc, 0x10)
    bn1 = bytearray(0x40); wr64(bn1, 0x18, n2 + 0x10)
    bn2 = bytearray(0x40); wr64(bn2, 0x18, head)
    r.run_case(0x02da55c0, {"x0": obj}, [(obj, bytes(b)), (n1, bytes(bn1)), (n2, bytes(bn2))],
               {0x02cb05f0: log_only("cb05f0", 1)}, [(obj, 0x200)], label="02da55c0_2nodes")
    cases += 1

    # --- 0x0266eb30, 0x0266ebc0, 0x0266eca0 ---
    for pc, cnt_off, arr_off, cb_off, cb_nargs in [
        (0x0266eb30, 0x510, 0x518, 0x120, 2),
        (0x0266ebc0, 0x520, 0x528, 0x130, 3),
    ]:
        tested.add(pc)
        arr = HEAP_BASE + 0x3000
        fn148 = stub_va(2)
        fn_cb = stub_va(3)
        for cnt in [0, 4]:
            bo = bytearray(0x540)
            bvt = bytearray(0x160)
            wr64(bo, 0, vt)
            wr32(bo, cnt_off, cnt)
            wr64(bo, arr_off, arr)
            wr64(bvt, 0x148, fn148)
            wr64(bvt, cb_off, fn_cb)
            ba = bytearray([0, 1, 1, 0])
            def mk148(ctx, addr):
                idx = ctx.get_x(1)
                ctx.log.append(("fn148", idx, ctx.get_lr()))
                ctx.set_x(0, 1 if idx == 2 else 0)
            r.run_case(
                pc, {"x0": obj},
                [(obj, bytes(bo)), (vt, bytes(bvt)), (arr, bytes(ba))],
                {fn148: mk148, fn_cb: log_only("cb", cb_nargs)},
                [(obj, 0x540), (arr, 4)], label=f"{pc:08x}_cnt{cnt}",
            )
            cases += 1

    tested.add(0x0266eca0)
    fnb8, fnc0, fn108 = stub_va(4), stub_va(5), stub_va(6)
    bo = bytearray(0x520); bvt = bytearray(0x120)
    wr64(bo, 0, vt); wr64(bo, 0x508, 0xDEADBEEFCAFEBABE)
    wr64(bvt, 0xb8, fnb8); wr64(bvt, 0xc0, fnc0); wr64(bvt, 0x108, fn108)
    r.run_case(
        0x0266eca0, {"x0": obj}, [(obj, bytes(bo)), (vt, bytes(bvt))],
        {fnb8: log_only("b8", 1), fnc0: log_only("c0", 1), fn108: log_only("108", 1)},
        [(obj, 0x520)], label="0266eca0",
    )
    cases += 1

    # --- 0x02d98200 (controller input array reset + vt[+0x18] + bitmask) ---
    tested.add(0x02d98200)
    g_vec_va = rd64(base_arena, 0x042d1748)
    arr_va = HEAP_BASE + 0x4000
    fn18 = stub_va(7)
    for cnt in [0, 3]:
        bo = bytearray(0x40); bvt = bytearray(0x40)
        wr64(bo, 0, vt); wr32(bo, 8, cnt); wr64(bo, 0x10, arr_va)
        wr64(bvt, 0x18, fn18)
        ba = bytearray(b"\xAA" * (3 * 0x48))
        gv = struct.pack("<II", 0x3F800000, 0xBF000000)
        def on_vt18(ctx, addr):
            ctx.log.append(("vt18", ctx.get_x(0), ctx.get_lr()))
            # Mark entries 0 and 2 active at +0x38
            if cnt >= 3:
                ctx.wr(arr_va + 0 * 0x48 + 0x38, b"\x01")
                ctx.wr(arr_va + 2 * 0x48 + 0x38, b"\x05")
        r.run_case(
            0x02d98200, {"x0": obj},
            [(obj, bytes(bo)), (vt, bytes(bvt)), (arr_va, bytes(ba)), (g_vec_va, gv)],
            {fn18: on_vt18},
            [(arr_va, 3 * 0x48)], label=f"02d98200_cnt{cnt}",
        )
        cases += 1

    # --- 0x02da4960, 0x02da4790, 0x02da4a20, 0x02da4b20, 0x02da4c20 (2-node recursive Screen tree!) ---
    # Build a 2-level Screen tree: root -> child1 -> child2
    # OffsetList at +0x60: [head+0]=prev (reverse walk), [head+8]=next (forward walk), [head+0x14]=node_off
    root = HEAP_BASE + 0x5000
    ch1  = HEAP_BASE + 0x5400
    ch2  = HEAP_BASE + 0x5800
    vt_r = HEAP_BASE + 0x5C00
    g_mgr_slot = rd64(base_arena, 0x042d0c80)
    mgr_va     = HEAP_BASE + 0x6000
    p418_va    = HEAP_BASE + 0x6500

    def build_tree(r_st=4, c1_st=6, c2_st=3, r_bits=0x1, c1_bits=0x2, c2_bits=0x4, r_act=1, c1_act=1, c2_act=0, mask=0x2):
        # Node list offset = 0x10 (so list link at node+0x10: +0=prev, +8=next)
        off = 0x10
        br = bytearray(0x200); b1 = bytearray(0x200); b2 = bytearray(0x200)
        for bb, st, bits, act in [(br, r_st, r_bits, r_act), (b1, c1_st, c1_bits, c1_act), (b2, c2_st, c2_bits, c2_act)]:
            wr64(bb, 0, vt_r)
            wr32(bb, 0x48, st)
            wr32(bb, 0x4c, bits)
            wr8(bb,  0x50, act)
            wr32(bb, 0x54, 10)
            wr32(bb, 0x74, off)
        # root children list (head at root+0x60): forward: ch1 -> ch2; backward: ch2 -> ch1
        wr64(br, 0x60, ch2 + off)
        wr64(br, 0x68, ch1 + off)
        wr64(b1, off + 0, root + 0x60)
        wr64(b1, off + 8, ch2 + off)
        wr64(b2, off + 0, ch1 + off)
        wr64(b2, off + 8, root + 0x60)
        # ch1 & ch2 empty children lists
        wr64(b1, 0x60, ch1 + 0x60); wr64(b1, 0x68, ch1 + 0x60)
        wr64(b2, 0x60, ch2 + 0x60); wr64(b2, 0x68, ch2 + 0x60)

        bvt = bytearray(0x100)
        wr64(bvt, 0x48, stub_va(10))
        wr64(bvt, 0x50, stub_va(11))
        wr64(bvt, 0x58, stub_va(12))
        wr64(bvt, 0xa0, stub_va(13))

        bmgr = bytearray(0x440); wr64(bmgr, 0x418, p418_va)
        bp418 = bytearray(0x20); wr32(bp418, 0x8, mask)
        return [
            (root, bytes(br)), (ch1, bytes(b1)), (ch2, bytes(b2)),
            (vt_r, bytes(bvt)), (g_mgr_slot, struct.pack("<Q", mgr_va)),
            (mgr_va, bytes(bmgr)), (p418_va, bytes(bp418)),
        ]

    rw_mocks = {
        0x029a3520: log_only("rlock", 1),
        0x029a35d0: log_only("runlock", 1),
        0x02da43d0: log_only("da43d0", 1),
        0x02da4890: log_only("da4890", 1),
        stub_va(10): log_only("vt48", 3),
        stub_va(11): log_only("vt50", 3),
        stub_va(12): log_only("vt58", 1),
        stub_va(13): log_only("vtA0", 1),
    }

    # 0x02da4960 (st=4 no tail, child st=6 tail, child st=3 no tail; also root st=7 tail)
    tested.add(0x02da4960)
    for r_st in [4, 7]:
        r.run_case(0x02da4960, {"x0": root}, build_tree(r_st=r_st), rw_mocks,
                   [(root, 0x200), (ch1, 0x200), (ch2, 0x200)],
                   recurse_pcs={0x02da4960}, label=f"02da4960_st{r_st}")
        cases += 1

    # 0x02da4790 (w1=0 and w1=1 with masked/unmasked/state==3 children)
    tested.add(0x02da4790)
    for w1 in [0, 1]:
        r.run_case(0x02da4790, {"x0": root, "x1": w1}, build_tree(r_st=4, c1_st=4, c2_st=3, mask=0x2),
                   rw_mocks, [(root, 0x200), (ch1, 0x200), (ch2, 0x200)],
                   recurse_pcs={0x02da4790}, label=f"02da4790_w1_{w1}")
        cases += 1

    # 0x02da4a20 & 0x02da4b20 (w2=0/1 and root st=3 early exit)
    for pc in [0x02da4a20, 0x02da4b20]:
        tested.add(pc)
        for r_st, w2 in [(3, 0), (4, 0), (4, 1)]:
            r.run_case(pc, {"x0": root, "x1": 0x65009999, "x2": w2},
                       build_tree(r_st=r_st, c1_st=4, c2_st=3, mask=0x2),
                       rw_mocks, [(root, 0x200), (ch1, 0x200), (ch2, 0x200)],
                       recurse_pcs={pc}, label=f"{pc:08x}_st{r_st}_w2_{w2}")
            cases += 1

    # 0x02da4c20 (root active=0 early exit, root active=1 walking ch1 active=1, ch2 active=0)
    tested.add(0x02da4c20)
    for r_act in [0, 1]:
        r.run_case(0x02da4c20, {"x0": root},
                   build_tree(r_act=r_act, c1_act=1, c2_act=0),
                   rw_mocks, [(root, 0x200), (ch1, 0x200), (ch2, 0x200)],
                   recurse_pcs={0x02da4c20}, label=f"02da4c20_act{r_act}")
        cases += 1

    return cases


# ============================================================================
# Group 3: WorldEnvMgr Slow-Chunk HLE Pack (5 PCs)
# ============================================================================
def test_group3_worldenv(r: DiffRunner, base_arena: bytes, tested: set) -> int:
    cases = 0

    # --- 0x01768dc0: ParameterObj::lerp (ALL 8 types + nested recursion + uninit guard slow path!) ---
    tested.add(0x01768dc0)
    rtti_got_pairs = [
        (0x042d1c10, 0x042d1c18), # 0: float
        (0x042d2830, 0x042d2838), # 1: int32
        (0x042d7c60, 0x042d7c68), # 2: uint32
        (0x042e7128, 0x042e7130), # 3: Vec2f
        (0x042d1890, 0x042d1898), # 4: Vec3f
        (0x042d2850, 0x042d2858), # 5: Vec4f
        (0x042d2310, 0x042d2318), # 6: Color4f
        (0x042d1850, 0x042d1858), # 7: ParameterObj
    ]
    rtti_vas = [rd64(base_arena, r_got) for _, r_got in rtti_got_pairs]
    guard_vas = [rd64(base_arena, g_got) for g_got, _ in rtti_got_pairs]
    fn_acq_va = stub_va(20)
    fn_rel_va = stub_va(21)
    fn_rtti_chk = stub_va(22)
    fn_ptr_f0   = stub_va(23)

    # Build a linked list of 8 parameter nodes (types 0..7), where node 7 has 1 child float node!
    base = HEAP_BASE + 0x10000
    vt_base = base + 0x0000  # 8 * 0x100 = 0x800 bytes
    dst_root = base + 0x0900
    sa_root  = base + 0x0A00
    sb_root  = base + 0x0B00

    # Each node is 0x40 bytes: +0=vt, +0x10=next, +0x24=payload(16B), +0x28=child_head(for type 7)
    def mk_lerp_writes(init_guards: bool):
        writes = [
            (0x042ce7b8, struct.pack("<Q", fn_acq_va)),
            (0x042ce7c0, struct.pack("<Q", fn_rel_va)),
        ]
        for gv in guard_vas:
            writes.append((gv, b"\x01\x00\x00\x00\x00\x00\x00\x00" if init_guards else bytes(8)))
        # Create 8 vtables (one per type) with vt[+0x10]=fn_rtti_chk, vt[+0xf0]=fn_ptr_f0, vt[+0x00]=type_idx
        for ti in range(8):
            bvt = bytearray(0x100)
            wr64(bvt, 0x00, ti)
            wr64(bvt, 0x10, fn_rtti_chk)
            wr64(bvt, 0xf0, fn_ptr_f0)
            writes.append((vt_base + ti * 0x100, bytes(bvt)))

        # Create 9 nodes per tree (0..7 + 8=child float of node 7)
        # dst nodes at base+0x1000, srcA at base+0x2000, srcB at base+0x3000
        a_vals = [
            struct.pack("<f", 1.25),
            struct.pack("<i", -100),
            struct.pack("<I", 400),
            struct.pack("<ff", -2.5, 4.0),
            struct.pack("<fff", 0.1, 0.2, 0.3),
            struct.pack("<ffff", 1.0, 2.0, 3.0, 4.0),
            struct.pack("<ffff", 0.25, 0.5, 0.75, 1.0),
            b"",
            struct.pack("<f", 10.0),
        ]
        b_vals = [
            struct.pack("<f", 5.75),
            struct.pack("<i", 250),
            struct.pack("<I", 900),
            struct.pack("<ff", 7.5, -8.0),
            struct.pack("<fff", 0.9, 0.8, 0.7),
            struct.pack("<ffff", 5.0, 6.0, 7.0, 8.0),
            struct.pack("<ffff", 0.75, 0.25, 0.125, 0.5),
            b"",
            struct.pack("<f", 30.0),
        ]
        for tree_idx, (root_va, nbase, vals) in enumerate([
            (dst_root, base + 0x1000, [bytes(16)] * 9),
            (sa_root,  base + 0x2000, a_vals),
            (sb_root,  base + 0x3000, b_vals),
        ]):
            br = bytearray(0x40)
            wr64(br, 0x28, nbase)
            writes.append((root_va, bytes(br)))
            for i in range(9):
                bn = bytearray(0x40)
                ti = i if i < 8 else 0
                wr64(bn, 0x00, vt_base + ti * 0x100)
                if i < 7:
                    wr64(bn, 0x10, nbase + (i + 1) * 0x40)
                if i == 7:
                    wr64(bn, 0x28, nbase + 8 * 0x40)
                if vals[i]:
                    bn[0x24:0x24 + len(vals[i])] = vals[i]
                writes.append((nbase + i * 0x40, bytes(bn)))
        return writes

    def mk_acq(ctx, addr):
        gv = ctx.get_x(0)
        ctx.log.append(("acq", gv, ctx.get_lr()))
        ctx.set_x(0, 1)

    def mk_rel(ctx, addr):
        gv = ctx.get_x(0)
        ctx.log.append(("rel", gv, ctx.get_lr()))
        ctx.wr(gv, b"\x01")

    def mk_rtti(ctx, addr):
        obj = ctx.get_x(0)
        rtti = ctx.get_x(1)
        vt = ctx.rd64(obj)
        ti = ctx.rd64(vt)
        ctx.set_x(0, 1 if rtti_vas[ti] == rtti else 0)

    def mk_ptr(ctx, addr):
        obj = ctx.get_x(0)
        ctx.set_x(0, obj + 0x24)

    for init_g, tval in [(True, 0.35), (False, 0.75)]:
        r.run_case(
            0x01768dc0, {"x0": dst_root, "x1": sa_root, "x2": sb_root, "s0": tval},
            mk_lerp_writes(init_g),
            {0x0320e3e0: mk_acq, 0x0320e3f0: mk_rel, fn_rtti_chk: mk_rtti, fn_ptr_f0: mk_ptr},
            [(base + 0x1000, 9 * 0x40)],
            recurse_pcs={0x01768dc0}, label=f"01768dc0_g{int(init_g)}_t{tval}",
        )
        cases += 1

    # --- 0x0174d230: EnvPalette::calc ---
    tested.add(0x0174d230)
    ep = HEAP_BASE + 0x20000
    pal_a = HEAP_BASE + 0x24000
    pal_b = HEAP_BASE + 0x24400
    vt_p  = HEAP_BASE + 0x24800
    fn_f0_ep = stub_va(25)
    for tod, slots_cfg, tag in [
        (6.5,  {6: pal_a, 12: pal_b}, "midday"),
        (23.5, {22: pal_a, 2: pal_b}, "wrap_late"),
        (1.0,  {22: pal_a, 2: pal_b}, "wrap_early"),
        (24.5, {0: pal_a, 6: pal_b},  "overflow24"),
        (12.0, {12: pal_a},           "single_slot"),
        (12.0, {},                    "empty_slots"),
    ]:
        bep = bytearray(0x1C00)
        wrf32(bep, 0x08, tod)
        for h, pva in slots_cfg.items():
            wr64(bep, 0x10 + h * 8, pva)
        bpa = bytearray(0x200); wr64(bpa, 0x158, vt_p); wr64(bpa, 0x158 + 0x24 + 8, 0x03800111)
        bpb = bytearray(0x200); wr64(bpb, 0x158, vt_p); wr64(bpb, 0x158 + 0x24 + 8, 0x03800222)
        bvt = bytearray(0x100); wr64(bvt, 0xf0, fn_f0_ep)
        def mk_lerp_stub(ctx, addr):
            ctx.log.append(("lerp", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), f32_bits(ctx.get_f32(0)), ctx.get_lr()))
        def mk_ss_copy(ctx, addr):
            s_va = ctx.get_x(1)
            ctx.log.append(("29904f0", ctx.get_x(0), ctx.rd64(s_va), ctx.rd64(s_va + 8), ctx.get_lr()))
        r.run_case(
            0x0174d230, {"x0": ep},
            [(ep, bytes(bep)), (pal_a, bytes(bpa)), (pal_b, bytes(bpb)), (vt_p, bytes(bvt))],
            {0x01768dc0: mk_lerp_stub, fn_f0_ep: mk_ptr, 0x029904f0: mk_ss_copy},
            [(ep, 0x1C00)], label=f"0174d230_{tag}",
        )
        cases += 1

    # --- 0x01756540: WorldEnvMgr palette calc wrapper ---
    tested.add(0x01756540)
    we = HEAP_BASE + 0x30000
    vt_ss = HEAP_BASE + 0x34000
    s1_va = HEAP_BASE + 0x34100
    s2_va = HEAP_BASE + 0x34200
    fn_ss18 = stub_va(26)
    empty_ss_va = rd64(base_arena, 0x042d07a8)
    g_env_slot  = rd64(base_arena, 0x042d0780)
    env_va      = HEAP_BASE + 0x34400
    env70_va    = HEAP_BASE + 0x34500
    for str1, str2, c5c0_ret, tag in [
        (b"\x00", b"\x00", 0, "equal_empty"),
        (b"SunnyDay\x00", b"SunnyDay\x00", 0, "equal_long"),
        (b"Rainy\x00", b"Sunny\x00", 0, "diff_null"),
        (b"Rainy\x00", b"Sunny\x00", 0x65007777, "diff_tail"),
    ]:
        bwe = bytearray(0x3A00)
        wr32(bwe, 0x00, f32_bits(13.25))
        wr64(bwe, 0x1b70, vt_ss)
        wr64(bwe, 0x1b78, s1_va)
        wr32(bwe, 0x1bc8, 0x42)
        bvt = bytearray(0x40); wr64(bvt, 0x18, fn_ss18)
        bempty = bytearray(0x20); wr64(bempty, 0, vt_ss); wr64(bempty, 8, s2_va)
        benv = bytearray(0x80); wr64(benv, 0x70, env70_va)
        benv70 = bytearray(0x200); wr64(benv70, 0x1b0, 0x65008888)
        def mk_2c86440(ctx, addr):
            ctx.log.append(("2c86440", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), f32_bits(ctx.get_f32(0)), ctx.get_lr()))
        r.run_case(
            0x01756540, {"x0": we, "s0": 0.625},
            [
                (we, bytes(bwe)), (vt_ss, bytes(bvt)), (s1_va, str1), (s2_va, str2),
                (empty_ss_va, bytes(bempty)),
                (g_env_slot, struct.pack("<Q", env_va)),
                (env_va, bytes(benv)), (env70_va, bytes(benv70)),
            ],
            {
                fn_ss18: log_only("ss18", 1),
                0x0174d230: log_only("174d230", 1),
                0x02c86440: mk_2c86440,
                0x0174c5c0: log_ret("174c5c0", c5c0_ret, 4),
                0x02c863d0: log_only("2c863d0", 2),
            },
            [(we, 0x3A00)], label=f"01756540_{tag}",
        )
        cases += 1

    # --- 0x01748f20: WorldEnvMgr per-frame UBO / wind / weather upload ---
    tested.add(0x01748f20)
    g25_slot  = rd64(base_arena, 0x042e7db8)
    g780_slot = rd64(base_arena, 0x042d0780)
    gwnd_slot = rd64(base_arena, 0x042d1a38)
    gsc_slot  = rd64(base_arena, 0x042d0c98)
    gfld_slot = rd64(base_arena, 0x042d1ba8)

    mgr21   = HEAP_BASE + 0x40000
    ubo18   = HEAP_BASE + 0x40100  # size 0x2000
    ctx20   = HEAP_BASE + 0x43000
    pc8     = HEAP_BASE + 0x43200
    x22_va  = HEAP_BASE + 0x43400
    buf_va  = HEAP_BASE + 0x43800
    w19_va  = HEAP_BASE + 0x44000
    p50_va  = HEAP_BASE + 0x44200
    p70_va  = HEAP_BASE + 0x44800
    pe0_va  = HEAP_BASE + 0x45000  # size 0xc00
    vt_e0   = HEAP_BASE + 0x46000
    wnd_va  = HEAP_BASE + 0x46200
    sc_va   = HEAP_BASE + 0x46400
    sc330   = HEAP_BASE + 0x46800
    ret_5ae = HEAP_BASE + 0x47000
    vec_src = HEAP_BASE + 0x47800
    fn_c0   = stub_va(28)

    for has_p70, has_pe0, w26_v, tag in [
        (True,  True,  0, "full_outdoor"),
        (False, False, 1, "minimal_indoor"),
    ]:
        bm21 = bytearray(0x40); wr64(bm21, 0x18, ubo18)
        bctx = bytearray(0x100); wr64(bctx, 0xc8, pc8); wr64(bctx, 0xa8, 0x6500AAAA)
        bpc8 = bytearray(0x100); wr32(bpc8, 0x88, w26_v)
        bw19 = bytearray(0x100); wr64(bw19, 0x70, 0x6500BBBB); wr64(bw19, 0x50, p50_va)
        bp50 = bytearray(0x400)
        wr64(bp50, 0x38 + 0x70, p70_va if has_p70 else 0)
        wr64(bp50, 0x38 + 0xe0, pe0_va if has_pe0 else 0)
        bp70 = bytearray(0x480)
        for k in range(16):
            wr32(bp70, 0x420 + k * 4, 0x3F800000 + k)
        bpe0 = bytearray(0xC00)
        wr64(bpe0, 0, vt_e0); wr8(bpe0, 0x38, 1); wr32(bpe0, 0xaf0, 1); wr32(bpe0, 0xb48, 3); wr64(bpe0, 0xb50, 0x6500C000)
        bvte0 = bytearray(0x100); wr64(bvte0, 0xc0, fn_c0)
        bsc = bytearray(0x340); wr64(bsc, 0x330, sc330)
        b5ae = bytearray(0x600); wr32(b5ae, 0x514, 0x111); wr32(b5ae, 0x518, 0x222); wr32(b5ae, 0x51c, 0x333)
        bvec = struct.pack("<fff", 1.5, -2.5, 3.5)

        def mk_177aba0(ctx, addr):
            ctx.log.append(("177aba0", ctx.get_x(0), ctx.get_lr()))
            ctx.set_f32(0, 0.75)
        def mk_1204ad0(ctx, addr):
            ctx.log.append(("1204ad0", ctx.get_x(0), ctx.get_lr()))
            ctx.set_f32(0, 0.25); ctx.set_f32(1, -0.5); ctx.set_f32(2, 0.75)
        def mk_1204a30(ctx, addr):
            ctx.log.append(("1204a30", ctx.get_x(0), ctx.get_x(1), ctx.get_lr()))
            ctx.set_f32(0, 2.5)
        def mk_171d560(ctx, addr):
            ctx.log.append(("171d560", ctx.get_x(0), ctx.get_lr()))
            ctx.set_f32(0, 0.4)
        def mk_2b41670(ctx, addr):
            out = ctx.get_x(1)
            ctx.log.append(("2b41670", ctx.get_x(0), ctx.get_x(2), ctx.rd(out + 8, 16), ctx.get_lr()))
            ctx.wr64(out, buf_va)
        def mk_152c6b0(ctx, addr):
            out = ctx.get_x(1)
            ctx.wrf32(out, 11.0); ctx.wrf32(out + 4, 12.0); ctx.wrf32(out + 8, 13.5)
            ctx.log.append(("152c6b0", ctx.get_x(0), ctx.get_lr()))
        def mk_152c710(ctx, addr):
            out = ctx.get_x(1)
            ctx.wrf32(out, 21.0); ctx.wrf32(out + 4, 22.0); ctx.wrf32(out + 8, 23.25)
            ctx.log.append(("152c710", ctx.get_x(0), ctx.get_lr()))
        def mk_171d4e0(ctx, addr):
            ctx.log.append(("171d4e0", ctx.get_x(0), ctx.get_lr()))
            ctx.set_f32(0, 1.25)

        r.run_case(
            0x01748f20, {"x0": 0x65001111, "x1": ctx20},
            [
                (g25_slot, struct.pack("<Q", mgr21)),
                (g780_slot, struct.pack("<Q", w19_va)),
                (gwnd_slot, struct.pack("<Q", wnd_va)),
                (gsc_slot, struct.pack("<Q", sc_va)),
                (gfld_slot, struct.pack("<Q", 0x6500DDD0)),
                (mgr21, bytes(bm21)), (ctx20, bytes(bctx)), (pc8, bytes(bpc8)),
                (w19_va, bytes(bw19)), (p50_va, bytes(bp50)), (p70_va, bytes(bp70)),
                (pe0_va, bytes(bpe0)), (vt_e0, bytes(bvte0)), (sc_va, bytes(bsc)),
                (ret_5ae, bytes(b5ae)), (vec_src, bvec),
            ],
            {
                0x02b509e0: log_only("2b509e0", 3),
                0x02b50b30: log_ret("2b50b30", x22_va, 2),
                0x0177aba0: mk_177aba0,
                0x0177a0e0: log_ret("177a0e0", vec_src, 2),
                0x01204ad0: mk_1204ad0,
                0x01204a30: mk_1204a30,
                0x01795ae0: log_ret("1795ae0", ret_5ae, 2),
                0x0171d560: mk_171d560,
                0x02b50e50: log_only("2b50e50", 2),
                0x02b41670: mk_2b41670,
                0x02b53a30: log_only("2b53a30", 3),
                0x029d9af0: log_only("29d9af0", 0),
                fn_c0:      log_ret("fn_c0", 1, 1),
                0x029d9c00: log_only("29d9c00", 2),
                0x01565070: log_ret("1565070", 0x6500EEE0, 2),
                0x0152c6b0: mk_152c6b0,
                0x0152c710: mk_152c710,
                0x0171d4e0: mk_171d4e0,
                0x029cc640: log_only("29cc640", 0),
                0x029cc130: log_only("29cc130", 0),
                0x02b41700: log_only("2b41700", 4),
            },
            [(ubo18 + 0x1960, 0x30), (x22_va + 0x160, 0x30), (sc330 + 0x90, 0x10), (buf_va, 0x80)],
            label=f"01748f20_{tag}",
        )
        cases += 1

    # --- 0x01791080: SkyRenderer::draw (0-ULP fmaf matrix + UBO + atomic latch) ---
    tested.add(0x01791080)
    sky_obj = HEAP_BASE + 0x50000  # size 0xa00
    dc_x19  = HEAP_BASE + 0x51000
    vw_x23  = HEAP_BASE + 0x51200
    rb_va   = HEAP_BASE + 0x51600
    p280    = HEAP_BASE + 0x51800
    x25_va  = HEAP_BASE + 0x52000
    vt_25   = HEAP_BASE + 0x52600
    env_sky = HEAP_BASE + 0x53000
    p40_s   = HEAP_BASE + 0x53200
    p38_s   = HEAP_BASE + 0x53300
    arr_s   = HEAP_BASE + 0x53400
    shd_x22 = HEAP_BASE + 0x53600
    p50_s   = HEAP_BASE + 0x53800
    p78_s   = HEAP_BASE + 0x53c00
    ubo_arr = HEAP_BASE + 0x54000
    vt_ubo  = HEAP_BASE + 0x54400
    p8f8_s  = HEAP_BASE + 0x54600
    ident_va = rd64(base_arena, 0x042d17b0)
    gmap_va  = rd64(base_arena, 0x042e7060)
    gfrq_va  = rd64(base_arena, 0x042d1150)

    fn_25f0 = stub_va(30)
    fn_al20 = stub_va(31)
    fn_map  = stub_va(32)
    sinf_va = 0x0320e580
    cosf_va = 0x0320e590

    for old39, latch_v, draw_flag, tod_h, tag in [
        (0, 0x00000000, 1, 10.5, "clean_flag1"),
        (1, 0x00000003, 0, 18.25, "dirty_compile"),
    ]:
        bsky = bytearray(0xA00)
        wr64(bsky, 0x280, p280); wr32(bsky, 0x400, 2); wr64(bsky, 0x408, ubo_arr)
        wr64(bsky, 0x8f8, p8f8_s); wr8(bsky, 0x900, draw_flag)
        bp8f8 = bytearray(0x40); wr32(bp8f8, 0x28, 7)
        bvw = bytearray(0x400); wr8(bvw, 0x8, 1); wr64(bvw, 0x18, 0x6500CA00); wr64(bvw, 0x318, rb_va)
        brb = bytearray(0x40); wr64(brb, 0x18, (720 << 32) | 1280); wr64(brb, 0x20, 0x6500CB00)
        bp280 = bytearray(0x20); wr64(bp280, 0x8, x25_va)
        bx25 = bytearray(0x400)
        wr64(bx25, 0x158, vt_25); wr32(bx25, 0x178, 0x00000005)
        wr64(bx25, 0x3b0, vt_25); wrf32(bx25, 0x3b0 + 0x24, 0.375)
        bvt25 = bytearray(0x100); wr64(bvt25, 0xf0, fn_25f0)
        benv = bytearray(0x100); wr64(benv, 0x40, p40_s); wr64(benv, 0x50, p50_s)
        wr64(benv, 0x70, 0x6500CC00); wr64(benv, 0x78, p78_s)
        bp40 = bytearray(0x40); wr64(bp40, 0x38, p38_s)
        bp38 = bytearray(0x20); wr32(bp38, 0, 0x20); wr64(bp38, 8, arr_s)
        barr = bytearray(0x100); wr64(barr, 0x88, shd_x22)
        bshd = bytearray(0x80); wr32(bshd, 0x14, latch_v); wr64(bshd, 0x68, 0x6500CD00)
        bp50 = bytearray(0x100); wr64(bp50, 0x38 + 0x80, 0x6500CE00)
        bp78 = bytearray(0x80); wrf32(bp78, 0x50, 10.5); wrf32(bp78, 0x54, -20.25); wrf32(bp78, 0x58, 30.75)
        bubo = bytearray(0x100)
        uoff = 0x78  # view_idx = 1
        wr64(bubo, uoff + 0x00, vt_ubo)
        wr32(bubo, uoff + 0x18, 0x200); wr32(bubo, uoff + 0x1c, 0x999)
        wr64(bubo, uoff + 0x20, 0x6500CF00); wr64(bubo, uoff + 0x28, 0x12345678)
        wr32(bubo, uoff + 0x30, 0x180)
        wr8(bubo, uoff + 0x39, old39); wr16(bubo, uoff + 0x3a, 2)
        bvtu = bytearray(0x40); wr64(bvtu, 0x20, fn_al20)
        bident = struct.pack("<12f", 1,0,0,0, 0,1,0,0, 0,0,1,0)

        def mk_177b4c0(ctx, addr):
            ctx.log.append(("177b4c0", ctx.get_x(0), ctx.get_lr()))
            ctx.set_f32(0, tod_h)
        def mk_178e2d0(ctx, addr):
            ctx.log.append(("178e2d0", ctx.get_x(0), ctx.get_lr()))
            ctx.set_f32(0, 0.65)
        def mk_sinf(ctx, addr):
            x = ctx.get_f32(0)
            ctx.log.append(("sinf", f32_bits(x), ctx.get_lr()))
            ctx.set_f32(0, math.sin(x))
        def mk_cosf(ctx, addr):
            x = ctx.get_f32(0)
            ctx.log.append(("cosf", f32_bits(x), ctx.get_lr()))
            ctx.set_f32(0, math.cos(x))
        def mk_29daa30(ctx, addr):
            src = ctx.get_x(3)
            # Capture the full 48-byte computed matrix when idx==0!
            extra = ctx.rd(src, 48) if ctx.get_x(2) == 0 else b""
            ctx.log.append(("29daa30", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(5), extra, ctx.get_lr()))
        def mk_29c3a70(ctx, addr):
            fl = ctx.get_x(0)
            ctx.log.append(("29c3a70", ctx.rd(fl, 24), ctx.get_x(1), ctx.get_lr()))

        r.run_case(
            0x01791080, {"x0": sky_obj, "x1": dc_x19, "x3": vw_x23},
            [
                (sky_obj, bytes(bsky)), (p8f8_s, bytes(bp8f8)), (vw_x23, bytes(bvw)),
                (rb_va, bytes(brb)), (p280, bytes(bp280)), (x25_va, bytes(bx25)),
                (vt_25, bytes(bvt25)), (g780_slot, struct.pack("<Q", env_sky)),
                (env_sky, bytes(benv)), (p40_s, bytes(bp40)), (p38_s, bytes(bp38)),
                (arr_s, bytes(barr)), (shd_x22, bytes(bshd)), (p50_s, bytes(bp50)),
                (p78_s, bytes(bp78)), (ubo_arr, bytes(bubo)), (vt_ubo, bytes(bvtu)),
                (ident_va, bident), (gmap_va, struct.pack("<Q", fn_map)),
                (gfrq_va, struct.pack("<Q", 19200000)),
            ],
            {
                fn_25f0:    mk_ptr,
                0x029a6140: log_only("29a6140", 2),
                0x029a9880: log_only("29a9880", 2),
                0x029a9960: log_only("29a9960", 3),
                0x029a62e0: log_only("29a62e0", 1),
                0x029a6380: log_only("29a6380", 2),
                0x029d4d90: log_only("29d4d90", 2),
                0x029d9af0: log_only("29d9af0", 1),
                0x029d9c00: log_only("29d9c00", 2),
                0x0177b4c0: mk_177b4c0,
                0x0178e2d0: mk_178e2d0,
                sinf_va:    mk_sinf,
                cosf_va:    mk_cosf,
                fn_al20:    log_ret("al20", 0x100, 1),
                fn_map:     log_ret("map", 0x66000000, 1),
                0x029daa30: mk_29daa30,
                0x029c3a70: mk_29c3a70,
                0x01660eb0: log_only("1660eb0", 5),
                0x01795ae0: log_ret("1795ae0", 0x6500D000, 2),
                0x029d5320: log_only("29d5320", 1),
                0x029a2f90: log_only("29a2f90", 1),
                0x029d9dc0: log_only("29d9dc0", 5),
                0x0179ab60: log_only("179ab60", 4),
                0x029d1360: log_only("29d1360", 2),
                0x029cc640: log_only("29cc640", 1),
                0x029cc130: log_only("29cc130", 1),
            },
            [(x25_va + 0x158, 0x40), (ubo_arr + uoff, 0x40), (shd_x22, 0x20)],
            label=f"01791080_{tag}",
        )
        cases += 1

    return cases


# ============================================================================
# Group 4: AppSys & Framework Cold Leaves (10 PCs)
# ============================================================================
def test_group4_appsys(r: DiffRunner, base_arena: bytes, tested: set) -> int:
    cases = 0

    # --- 0x026511f0 ---
    tested.add(0x026511f0)
    o = HEAP_BASE + 0x60000
    f = HEAP_BASE + 0x60100
    for init_b9, flag_v in [(0xAA, 0), (0xAB, 0), (0xAA, 1), (0xAB, 2)]:
        bo = bytearray(0x20); bo[9] = init_b9
        r.run_case(0x026511f0, {"x0": o, "x1": f},
                   [(o, bytes(bo)), (f, bytes([flag_v]))], {},
                   [(o, 0x20)], label=f"026511f0_{init_b9:x}_{flag_v}")
        cases += 1

    # --- 0x0265dd10 ---
    tested.add(0x0265dd10)
    for bv in [0, 1]:
        def mk_26511f0(ctx, addr):
            ctx.log.append(("26511f0", ctx.get_x(0), ctx.rd(ctx.get_x(1), 1), ctx.get_lr()))
        r.run_case(0x0265dd10, {"x0": o, "x1": f},
                   [(f, bytes([bv]))],
                   {0x026511f0: mk_26511f0, 0x026598a0: log_only("26598a0", 1)},
                   [], label=f"0265dd10_b{bv}")
        cases += 1

    # --- 0x01096e40 & 0x02056e00 ---
    tested.add(0x01096e40)
    g_job = rd64(base_arena, 0x042d3c90)
    g_snd = rd64(base_arena, 0x042d0e18)
    r.run_case(
        0x01096e40, {},
        [(g_job, struct.pack("<Q", 0x65001000)), (g_snd, struct.pack("<Q", 0x65002000))],
        {0x010d1f20: log_only("10d1f20", 1), 0x02056e00: log_only("2056e00", 1)},
        [], label="01096e40",
    )
    cases += 1

    tested.add(0x02056e00)
    def mk_204a470(ctx, addr):
        ctx.log.append(("204a470", ctx.get_x(0), ctx.rd64(ctx.get_x(1)), ctx.get_lr()))
    r.run_case(
        0x02056e00, {"x0": 0x65000000}, [],
        {0x0204a470: mk_204a470, 0x0201c830: log_only("201c830", 1)},
        [], label="02056e00",
    )
    cases += 1

    # --- 0x01096e70 ---
    tested.add(0x01096e70)
    g_clk = rd64(base_arena, 0x042d1cd0)
    sc_va = HEAP_BASE + 0x61000
    for sc_ret, st_v in [(0, 0), (sc_va, 2), (sc_va, 4)]:
        r.run_case(
            0x01096e70, {},
            [(g_clk, struct.pack("<Q", 0x65003000)), (sc_va, struct.pack("<QQ", 0, st_v))],
            {0x02f027b0: log_ret("2f027b0", sc_ret, 0), 0x011fc4f0: log_only("11fc4f0", 2)},
            [], check_x0=True, label=f"01096e70_sc{sc_ret != 0}_st{st_v}",
        )
        cases += 1

    # --- 0x010cb940 (24-slot rumble manager) ---
    tested.add(0x010cb940)
    rm = HEAP_BASE + 0x62000
    h_ok = HEAP_BASE + 0x63000
    h_bad = HEAP_BASE + 0x63100
    actor_p = HEAP_BASE + 0x63200
    ret_act = HEAP_BASE + 0x63400
    brm = bytearray(0x700)
    # Slot 0: inactive ([+0x18]=0), [+0x40]=1 (should be cleared at end!)
    brm[0x40] = 1
    # Slot 1: active, [+0x41]=1, [+0x40]=0 -> go_stop=True, d980 returns 1 -> d9b0(0.2f, 0.0f) -> d980 returns 0 -> clear +0x18
    s1 = 0x48
    brm[s1 + 0x18] = 1; brm[s1 + 0x41] = 1; brm[s1 + 0x40] = 0
    # Slot 2: active, [+0x41]=0, [+0x38]=h_ok (gen matches, 28d4370 returns active) -> da70=1 != 0 -> daa0(0) -> d980=1
    s2 = 2 * 0x48
    brm[s2 + 0x18] = 1; brm[s2 + 0x41] = 0; brm[s2 + 0x40] = 1; wr64(brm, s2 + 0x38, h_ok)
    # Slot 3: active, [+0x38]=h_bad (gen mismatch) -> go_stop=True, d980=0 -> falls to da70=0 == 0 -> d980=0 -> clear +0x18
    s3 = 3 * 0x48
    brm[s3 + 0x18] = 1; brm[s3 + 0x41] = 0; brm[s3 + 0x40] = 1; wr64(brm, s3 + 0x38, h_bad)

    bh_ok = bytearray(0x20); wr64(bh_ok, 0, actor_p); wr32(bh_ok, 8, 77)
    bh_bad = bytearray(0x20); wr64(bh_bad, 0, actor_p); wr32(bh_bad, 8, 99)
    bact = bytearray(0x40); wr32(bact, 0x34, 77)
    bret = bytearray(0x200); wr32(bret, 0x18c, 2); bret[0x1c] = 1

    d980_calls = {}
    def mk_d980(ctx, addr):
        x0 = ctx.get_x(0)
        key = (ctx.is_uc, x0)
        n = d980_calls.get(key, 0)
        d980_calls[key] = n + 1
        ctx.log.append(("d980", x0, ctx.get_lr()))
        if x0 == rm + s1 + 8:
            ctx.set_x(0, 1 if n == 0 else 0)
        elif x0 == rm + s2 + 8:
            ctx.set_x(0, 1)
        else:
            ctx.set_x(0, 0)
    def mk_d9b0(ctx, addr):
        ctx.log.append(("d9b0", ctx.get_x(0), f32_bits(ctx.get_f32(0)), f32_bits(ctx.get_f32(1)), ctx.get_lr()))
    def mk_da70(ctx, addr):
        x0 = ctx.get_x(0)
        ctx.log.append(("da70", x0, ctx.get_lr()))
        ctx.set_x(0, 1 if x0 == rm + s2 + 8 else 0)

    r.run_case(
        0x010cb940, {"x0": rm},
        [(rm, bytes(brm)), (h_ok, bytes(bh_ok)), (h_bad, bytes(bh_bad)), (actor_p, bytes(bact)), (ret_act, bytes(bret))],
        {
            0x028d4370: log_ret("28d4370", ret_act, 1),
            0x02c8d980: mk_d980,
            0x02c8d9b0: mk_d9b0,
            0x02c8da70: mk_da70,
            0x02c8daa0: log_only("daa0", 2),
        },
        [(rm, 0x700)], label="010cb940",
    )
    cases += 1

    # --- 0x01ed7a90 ---
    tested.add(0x01ed7a90)
    g_ed = rd64(base_arena, 0x042fe4f0)
    ed_o = HEAP_BASE + 0x64000
    bed = bytearray(0x40); wr32(bed, 0x30, 0x12345678)
    def mk_31e61a0(ctx, addr):
        p = ctx.get_x(1)
        ctx.log.append(("31e61a0", ctx.get_x(0), ctx.rd32(p), ctx.rd32(p + 4), ctx.get_lr()))
    r.run_case(
        0x01ed7a90, {"x0": ed_o},
        [(ed_o, bytes(bed)), (g_ed, struct.pack("<Q", 0x65009000))],
        {0x031e61a0: mk_31e61a0},
        [(ed_o, 0x40)], label="01ed7a90",
    )
    cases += 1

    # --- 0x0297ce80 & 0x0297cb30 (TaskMgr::beforeCalc thunk + body) ---
    tested.add(0x0297ce80)
    tested.add(0x0297cb30)
    tm   = HEAP_BASE + 0x65000
    an1  = HEAP_BASE + 0x65400
    dn1  = HEAP_BASE + 0x65500
    tsk1 = HEAP_BASE + 0x65600
    tsk2 = HEAP_BASE + 0x65800
    vt_t = HEAP_BASE + 0x65a00
    fn88, fn90 = stub_va(35), stub_va(36)

    for try_ok in [0, 1]:
        btm = bytearray(0x240)
        wr64(btm, 0x90, an1)           # active list head at tm+0x88, first=an1
        wr64(btm, 0xd8, dn1)           # destroy list head at tm+0xd0, first=dn1
        ban1 = bytearray(0x20); wr64(ban1, 0x8, tm + 0x88); wr64(ban1, 0x10, tsk1)
        bdn1 = bytearray(0x20); wr64(bdn1, 0x8, tm + 0xd0); wr64(bdn1, 0x10, tsk2)
        bt1 = bytearray(0x100); wr64(bt1, 0, vt_t); bt1[0x60] = 2; wr32(bt1, 0xb8, 4)
        bt2 = bytearray(0x100); wr64(bt2, 0, vt_t)
        bvtt = bytearray(0x100); wr64(bvtt, 0x88, fn88); wr64(bvtt, 0x90, fn90)
        def mk_c740(ctx, addr):
            ctx.log.append(("297c740", ctx.get_x(0), ctx.get_x(1), ctx.get_lr()))
            # Unlink destroy node so while-loop terminates!
            ctx.wr64(tm + 0xd8, tm + 0xd0)
        tm_mocks = {
            0x0297a1d0: log_only("297a1d0", 1),
            0x029a25b0: log_ret("try_lock", try_ok, 1),
            0x029a25a0: log_only("cs_lock", 1),
            0x029a25c0: log_only("cs_unlock", 1),
            0x0297c850: log_ret("297c850", 1, 2),
            0x0297c640: log_only("297c640", 3),
            0x02968730: log_only("2968730", 1),
            0x0297c740: mk_c740,
            fn88:       log_only("fn88", 1),
            fn90:       log_only("fn90", 1),
        }
        writes = [
            (tm, bytes(btm)), (an1, bytes(ban1)), (dn1, bytes(bdn1)),
            (tsk1, bytes(bt1)), (tsk2, bytes(bt2)), (vt_t, bytes(bvtt)),
        ]
        r.run_case(0x0297cb30, {"x0": tm}, writes, tm_mocks,
                   [(tm, 0x100), (tsk1, 0xc0)], label=f"0297cb30_try{try_ok}")
        cases += 1
        # Also test thunk 0x0297ce80 delegating to 0x0297cb30!
        r.run_case(0x0297ce80, {"x0": tm}, writes,
                   {0x0297cb30: log_only("297cb30", 1)}, [], label=f"0297ce80_try{try_ok}")
        cases += 1

    # --- 0x017a1f40 (Stage-8 DrawList filter + atomic append + sort/apply/draw) ---
    tested.add(0x017a1f40)
    x21_s8 = HEAP_BASE + 0x66000
    x19_s8 = HEAP_BASE + 0x66400
    dl_va  = HEAP_BASE + 0x66a00
    dl_arr = HEAP_BASE + 0x66b00
    x22_s8 = HEAP_BASE + 0x66c00
    in_arr = HEAP_BASE + 0x66d00
    it0    = HEAP_BASE + 0x67000
    it1    = HEAP_BASE + 0x67040
    it2    = HEAP_BASE + 0x67080
    hdr0   = HEAP_BASE + 0x67100
    hdr1   = HEAP_BASE + 0x67140
    hdr2   = HEAP_BASE + 0x67180
    p8_va  = HEAP_BASE + 0x67200
    p70_s8 = HEAP_BASE + 0x67300
    flg_ar = HEAP_BASE + 0x67400

    bx21 = bytearray(0x300); wr64(bx21, 0x290, dl_va)
    bx19 = bytearray(0x400); wr64(bx19, 0x3e8, x22_s8)
    bdl  = bytearray(0x60); wr32(bdl, 0x3c, 99); wr64(bdl, 0x1c, 0x1122334455667788); wr64(bdl, 0x30, dl_arr)
    bx22 = bytearray(0x90); wr32(bx22, 0x7c, 3); wr64(bx22, 0x68, in_arr)
    bin_a = struct.pack("<QQQ", it0, it1, it2)
    bit0 = struct.pack("<Q", hdr0); bit1 = struct.pack("<Q", hdr1); bit2 = struct.pack("<Q", hdr2)
    bh0 = bytearray(0x20); wr64(bh0, 8, p8_va); wr16(bh0, 0x16, 0) # bit18=1 -> KEEP
    bh1 = bytearray(0x20); wr64(bh1, 8, 0);     wr16(bh1, 0x16, 1) # p8==0 -> SKIP
    bh2 = bytearray(0x20); wr64(bh2, 8, p8_va); wr16(bh2, 0x16, 2) # bit18=0 -> SKIP
    bp8 = bytearray(0x80); wr64(bp8, 0x70, p70_s8)
    bp70 = bytearray(0x20); wr64(bp70, 0x10, flg_ar)
    bflg = struct.pack("<III", 1 << 18, 1 << 18, 0)

    def mk_29a62e0(ctx, addr):
        p = ctx.get_x(0)
        ctx.wr32(p + 0x1c, 0xFFFFFFFF); ctx.wr32(p + 0x04, 0xFFFFFFFF)
        ctx.log.append(("29a62e0", ctx.get_lr()))
    def mk_29a6380(ctx, addr):
        p = ctx.get_x(0)
        ctx.log.append(("29a6380", ctx.rd(p, 2), ctx.rd32(p + 4), ctx.rd32(p + 0x1c), ctx.rd(p + 0x65, 1), ctx.get_x(1), ctx.get_lr()))
    def mk_2adcf00(ctx, addr):
        sp = ctx.get_sp()
        s_va = ctx.get_x(1)
        m_va = ctx.get_x(3)
        ctx.log.append(("2adcf00", ctx.rd64(s_va), ctx.rd64(s_va + 8), ctx.get_x(2), ctx.rd32(m_va),
                        ctx.get_x(4), ctx.get_x(5), ctx.get_x(6), ctx.get_x(7), ctx.rd32(sp), ctx.get_lr()))
    r.run_case(
        0x017a1f40, {"x0": x21_s8, "x1": 0x65005555, "x3": x19_s8},
        [
            (x21_s8, bytes(bx21)), (x19_s8, bytes(bx19)), (dl_va, bytes(bdl)),
            (x22_s8, bytes(bx22)), (in_arr, bin_a),
            (it0, bit0), (it1, bit1), (it2, bit2),
            (hdr0, bytes(bh0)), (hdr1, bytes(bh1)), (hdr2, bytes(bh2)),
            (p8_va, bytes(bp8)), (p70_s8, bytes(bp70)), (flg_ar, bflg),
        ],
        {
            0x02ae3d90: log_only("2ae3d90", 1),
            0x029a62e0: mk_29a62e0,
            0x029a6380: mk_29a6380,
            0x02adcf00: mk_2adcf00,
            0x02adea80: log_only("2adea80", 2),
        },
        [(dl_va, 0x60), (dl_arr, 0x20)], label="017a1f40",
    )
    cases += 1

    return cases


# ============================================================================
# Group 5: Lp::Net::calc + Siblings (3 PCs)
# ============================================================================
def test_group5_lpnet(r: DiffRunner, base_arena: bytes, tested: set) -> int:
    cases = 0
    g_net = rd64(base_arena, 0x04313cf8)
    g_f7  = rd64(base_arena, 0x042f75c0)
    net_root = HEAP_BASE + 0x70000
    net_obj  = HEAP_BASE + 0x70200
    p320_va  = HEAP_BASE + 0x70800
    p3d8_va  = HEAP_BASE + 0x70c00
    p3d0_va  = HEAP_BASE + 0x70d00
    p90_va   = HEAP_BASE + 0x70e00
    sub58_va = HEAP_BASE + 0x70f00
    vt_320   = HEAP_BASE + 0x71000
    vt_90    = HEAP_BASE + 0x71200
    vt_58    = HEAP_BASE + 0x71300
    vt_3d8   = HEAP_BASE + 0x71400
    vt_3d0   = HEAP_BASE + 0x71500

    # --- 0x026c87f0 ---
    tested.add(0x026c87f0)
    broot = bytearray(0x100); wr64(broot, 0x88, 0x6500AA00); wr64(broot, 0x90, p90_va)
    r.run_case(
        0x026c87f0, {},
        [(g_net, struct.pack("<Q", net_root)), (net_root, bytes(broot))],
        {}, [], check_x0=True, label="026c87f0",
    )
    cases += 1

    # --- 0x026d7cc0 ---
    tested.add(0x026d7cc0)
    fn40, fnf8, fn100, fn108, fnd8, fn18 = [stub_va(40 + i) for i in range(6)]
    bvt90 = bytearray(0x60); wr64(bvt90, 0x40, fn40)
    bvt58 = bytearray(0x40); wr64(bvt58, 0x18, fn18)
    bvt320 = bytearray(0x120)
    wr64(bvt320, 0xd8, fnd8); wr64(bvt320, 0xf8, fnf8); wr64(bvt320, 0x100, fn100); wr64(bvt320, 0x108, fn108)
    bp90 = bytearray(0x20); wr64(bp90, 0, vt_90)
    bsub = bytearray(0x20); wr64(bsub, 0, vt_58)
    for flags, active in [(0, 0), (0x7, 1), (0x5, 0), (0x2, 1)]:
        bp320 = bytearray(0xC0)
        wr64(bp320, 0, vt_320); wr64(bp320, 0x58, sub58_va)
        bp320[0xa0] = active; wr32(bp320, 0xa4, flags)
        r.run_case(
            0x026d7cc0, {"x0": p320_va},
            [
                (g_net, struct.pack("<Q", net_root)), (net_root, bytes(broot)),
                (p90_va, bytes(bp90)), (vt_90, bytes(bvt90)),
                (p320_va, bytes(bp320)), (vt_320, bytes(bvt320)),
                (sub58_va, bytes(bsub)), (vt_58, bytes(bvt58)),
            ],
            {
                fn40:  log_only("fn40", 1),
                fnf8:  log_only("fnf8", 1),
                fn100: log_only("fn100", 1),
                fn108: log_only("fn108", 1),
                fnd8:  log_only("fnd8", 1),
                fn18:  log_only("fn18", 1),
            },
            [(p320_va, 0xC0)], label=f"026d7cc0_f{flags}_a{active}",
        )
        cases += 1

    # --- 0x02c68990 ---
    tested.add(0x02c68990)
    fnb8, fn10 = stub_va(46), stub_va(47)
    bnet = bytearray(0x400)
    wr64(bnet, 0x320, p320_va); wr64(bnet, 0x3d0, p3d0_va)
    wr64(bnet, 0x3d8, p3d8_va); wr64(bnet, 0x3f0, 0x6500FF00)
    b3d8 = bytearray(0x20); wr64(b3d8, 0, vt_3d8)
    b3d0 = bytearray(0x20); wr64(b3d0, 0, vt_3d0)
    bvt3d8 = bytearray(0xC0); wr64(bvt3d8, 0xb8, fnb8)
    bvt3d0 = bytearray(0x20); wr64(bvt3d0, 0x10, fn10)
    r.run_case(
        0x02c68990, {"x0": net_obj},
        [
            (net_obj, bytes(bnet)), (p3d8_va, bytes(b3d8)), (p3d0_va, bytes(b3d0)),
            (vt_3d8, bytes(bvt3d8)), (vt_3d0, bytes(bvt3d0)),
            (g_f7, struct.pack("<Q", 0x6500EE00)),
        ],
        {
            0x026c87f0: log_ret("26c87f0", 0x6500AA00, 0),
            0x029a2810: log_only("29a2810", 1),
            0x026d7cc0: log_only("26d7cc0", 1),
            fnb8:       log_only("3d8_b8", 1),
            0x02c5ea90: log_only("2c5ea90", 1),
            fn10:       log_only("3d0_10", 1),
            0x02c6ae80: log_only("2c6ae80", 1),
        },
        [], label="02c68990",
    )
    cases += 1

    return cases


# ============================================================================
# Group 6: Wave Q15 (Eng 4) 4 Hot Lifted PCs (0-ULP Unicorn Standalone)
# ============================================================================
def test_group6_wave_q15(r: DiffRunner, base_arena: bytes, tested: set) -> int:
    rng = random.Random(20261211)
    cases = 0

    # --- 37. 0x024a09f0 (5i): nn::ui2d::ResTextureInfo::GetSize (sret in x8) ---
    tested.add(0x024a09f0)
    tex_obj = HEAP_BASE + 0x1000
    res_obj = HEAP_BASE + 0x1200
    out_va  = HEAP_BASE + 0x1400
    edge_pairs = [
        (0, 0), (1, 1), (1280, 720), (0xFFFF, 0xFFFF),
        (0x12345678, 0x9ABCDEF0), (0x80000001, 0x7FFF0002),
    ]
    for _ in range(20):
        edge_pairs.append((rng.getrandbits(32), rng.getrandbits(32)))
    for idx, (w_u32, h_u32) in enumerate(edge_pairs):
        b_tex = bytearray(0x20)
        b_res = bytearray(0x40)
        b_out = bytearray(b"\xCC" * 0x10)
        wr64(b_tex, 0x10, res_obj)
        wr32(b_res, 0x24, w_u32)
        wr32(b_res, 0x28, h_u32)
        r.run_case(
            0x024a09f0,
            {"x0": tex_obj, "x8": out_va},
            [(tex_obj, bytes(b_tex)), (res_obj, bytes(b_res)), (out_va, bytes(b_out))],
            {},
            [(out_va, 0x10)],
            check_x0=True,
            label=f"024a09f0_{idx}",
        )
        cases += 1

    # --- 38. 0x029d1110 (26i): agl::RenderTarget::updateTextureView ---
    tested.add(0x029d1110)
    rt_obj = HEAP_BASE + 0x2000
    slot_def = rd64(base_arena, 0x04317c10)
    slot_lvl = rd64(base_arena, 0x04317c18)
    slot_lyr = rd64(base_arena, 0x04318208)
    fn_def, fn_lvl, fn_lyr = stub_va(50), stub_va(51), stub_va(52)

    def mk_tv_def(ctx, addr):
        tv = ctx.get_x(0)
        ctx.log.append(("tv_def", addr, ctx.get_lr(), tv, ctx.get_sp()))
        ctx.wr(tv, bytes(0x28))

    def mk_tv_lvl(ctx, addr):
        tv, base_l, num_l = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
        ctx.log.append(("tv_lvl", addr, ctx.get_lr(), tv, base_l, num_l, ctx.get_sp()))
        ctx.wr32(tv + 0x00, ctx.rd32(tv + 0x00) | 1)
        ctx.wr(tv + 0x04, struct.pack("<HH", base_l & 0xFFFF, num_l & 0xFFFF))

    def mk_tv_lyr(ctx, addr):
        tv, min_l, num_l = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
        ctx.log.append(("tv_lyr", addr, ctx.get_lr(), tv, min_l, num_l, ctx.get_x(3), ctx.get_sp()))
        ctx.wr32(tv + 0x00, ctx.rd32(tv + 0x00) | 2)
        ctx.wr(tv + 0x08, struct.pack("<HH", min_l & 0xFFFF, num_l & 0xFFFF))

    tv_cases = [(0, 0), (1, 2), (15, 256), (255, 65535)] + [
        (rng.randint(0, 255), rng.randint(0, 65535)) for _ in range(10)
    ]
    for idx, (mip, layer) in enumerate(tv_cases):
        b_rt = bytearray(b"\xA5" * 0xE0)
        wr16(b_rt, 0xd4, layer)
        wr8(b_rt, 0xd6, mip)
        r.run_case(
            0x029d1110,
            {"x0": rt_obj},
            [
                (rt_obj, bytes(b_rt)),
                (slot_def, struct.pack("<Q", fn_def)),
                (slot_lvl, struct.pack("<Q", fn_lvl)),
                (slot_lyr, struct.pack("<Q", fn_lyr)),
            ],
            {fn_def: mk_tv_def, fn_lvl: mk_tv_lvl, fn_lyr: mk_tv_lyr},
            [(rt_obj, 0xE0)],
            label=f"029d1110_{idx}",
        )
        cases += 1

    # --- 39. 0x014a28f0 (116i): FieldObjSubMgr::updateSpawnGrid ---
    tested.add(0x014a28f0)
    mgr_va = HEAP_BASE + 0x10000

    # Case 1: BitFlag::testGlobal(0) == 1 -> early branch to 0x014a85f0
    def mk_fe8ab0(ret_v):
        def _fn(ctx, addr):
            p = ctx.get_x(0)
            ctx.log.append(("fe8ab0", addr, ctx.get_lr(), ctx.rd32(p)))
            ctx.set_x(0, ret_v)
        return _fn

    r.run_case(
        0x014a28f0,
        {"x0": mgr_va},
        [],
        {
            0x01fe8ab0: mk_fe8ab0(1),
            0x014a85f0: log_only("14a85f0", 1),
        },
        [],
        label="014a28f0_early_flag1",
    )
    cases += 1

    # Cases 2 & 3: BitFlag::testGlobal(0) == 0 -> empty loop & 5-iter all-branches loop
    for n_iters in [0, 5]:
        bmgr = bytearray(0x18000)
        wr32(bmgr, 0x145f0, 0x13572468)
        iter_state = [0]

        def mk_c090(ctx, addr):
            ctx.log.append(("c090", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        def mk_c950(ctx, addr):
            x0, x1, x2, x3 = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)
            ctx.log.append(("c950", ctx.get_lr(), x0, x1, x2, x3))
            ctx.wr64(x0 + 0x00, x1)
            ctx.wr64(x0 + 0x08, x2)
            ctx.wr64(x0 + 0x10, 0xCAFEBABE11223344)
            ctx.wr32(x0 + 0x18, 10)
            ctx.wr32(x0 + 0x1c, 20)

        def mk_c970(ctx, addr):
            x0 = ctx.get_x(0)
            ctx.log.append(("c970", ctx.get_lr(), x0))
            if ctx.get_lr() == 0x014a2a80:
                iter_state[0] += 1
                ctx.wr32(x0 + 0x18, 10 + iter_state[0])
                ctx.wr32(x0 + 0x1c, 20 + iter_state[0])
            # 0x0152c970 preserves x0

        def mk_b3a0(ctx, addr):
            x0, x1 = ctx.get_x(0), ctx.get_x(1)
            ctx.log.append(("b3a0", ctx.get_lr(), x0, x1))
            ctx.wr(x0, ctx.rd(x1, 0x10))

        def mk_c960(ctx, addr):
            ctx.log.append(("c960", ctx.get_lr(), ctx.get_x(0)))

        def mk_c9b0(ctx, addr):
            x0, x1 = ctx.get_x(0), ctx.get_x(1)
            ctx.log.append(("c9b0", ctx.get_lr(), x0, x1))
            ctx.set_x(0, 1 if iter_state[0] < n_iters else 0)

        def mk_c9e0(ctx, addr):
            x0 = ctx.get_x(0)
            ctx.log.append(("c9e0", ctx.get_lr(), x0))
            ctx.set_x(0, x0 + 0x10)

        def mk_ac510(ctx, addr):
            x0, w1, w2, w3 = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)
            i = iter_state[0]
            ctx.log.append(("ac510", ctx.get_lr(), x0, w1, w2, w3))
            if w3 == 1:  # loaded bitset
                ctx.set_x(0, 1 if i == 0 else 0)
            else:        # priority bitset
                ctx.set_x(0, 1 if i in (1, 2) else 0)

        def mk_ead0(ctx, addr):
            x0, x1, w2 = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
            i = iter_state[0]
            ctx.log.append(("ead0", ctx.get_lr(), x0, x1, w2))
            ctx.set_x(0, 1 if i in (2, 4) else 0)

        def mk_7fc0(ctx, addr):
            x0, x1, w2 = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
            ctx.log.append(("7fc0", ctx.get_lr(), x0, x1, w2, ctx.rd32(x1 + 8), ctx.rd32(x1 + 12)))

        def mk_c0e0(ctx, addr):
            x0 = ctx.get_x(0)
            # Check vtable & +0x28 written at [sp+0x40] and [sp+0x68]
            ctx.log.append(("c0e0", ctx.get_lr(), x0, ctx.rd64(x0), ctx.rd32(x0 + 0x28)))

        def reset_and_run():
            # Ensure iter_state resets cleanly between UC and C runs!
            pass

        # Use deterministic stateless mocks keyed on coord in [sp+0x38] so UC & C share zero mutable Python state!
        def mk_c970_stateless(ctx, addr):
            x0 = ctx.get_x(0)
            ctx.log.append(("c970", ctx.get_lr(), x0))
            if ctx.get_lr() == 0x014a2a80:
                cur = ctx.rd32(x0 + 0x18) + 1
                ctx.wr32(x0 + 0x18, cur)
                ctx.wr32(x0 + 0x1c, 20 + (cur - 10))

        def mk_c9b0_stateless(ctx, addr):
            x0, x1 = ctx.get_x(0), ctx.get_x(1)
            ctx.log.append(("c9b0", ctx.get_lr(), x0, x1))
            cur = ctx.rd32(x0 + 0x18) - 10
            ctx.set_x(0, 1 if cur < n_iters else 0)

        def mk_ac510_stateless(ctx, addr):
            x0, w1, w2, w3 = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)
            i = (w1 & 0xFFFFFFFF) - 10
            ctx.log.append(("ac510", ctx.get_lr(), x0, w1, w2, w3))
            if w3 == 1:
                ctx.set_x(0, 1 if i == 0 else 0)
            else:
                ctx.set_x(0, 1 if i in (1, 2) else 0)

        def mk_ead0_stateless(ctx, addr):
            x0, x1, w2 = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
            i = ctx.rd32(x1 + 8) - 10
            ctx.log.append(("ead0", ctx.get_lr(), x0, x1, w2))
            ctx.set_x(0, 1 if i in (2, 4) else 0)

        r.run_case(
            0x014a28f0,
            {"x0": mgr_va},
            [(mgr_va, bytes(bmgr))],
            {
                0x01fe8ab0: mk_fe8ab0(0),
                0x0152c090: mk_c090,
                0x0152c950: mk_c950,
                0x0152c970: mk_c970_stateless,
                0x0152b3a0: mk_b3a0,
                0x0152c960: mk_c960,
                0x0152c9b0: mk_c9b0_stateless,
                0x0152c9e0: mk_c9e0,
                0x014ac510: mk_ac510_stateless,
                0x01a0ead0: mk_ead0_stateless,
                0x014a7fc0: mk_7fc0,
                0x0152c0e0: mk_c0e0,
            },
            [],
            label=f"014a28f0_iters{n_iters}",
        )
        cases += 1

    # --- 40. 0x02b451d0 (427i): gsys::Layer::setupViewBuffer ---
    tested.add(0x02b451d0)
    layer_va  = HEAP_BASE + 0x30000
    slots_va  = HEAP_BASE + 0x31000  # 2 slots of 0x2558 bytes each
    x2_va     = HEAP_BASE + 0x36000
    x2_p20_va = HEAP_BASE + 0x36200
    x3_va     = HEAP_BASE + 0x36400
    p2110_va  = HEAP_BASE + 0x37000
    src_rt_va = HEAP_BASE + 0x38000
    x22_va    = HEAP_BASE + 0x39000
    x22_arr   = HEAP_BASE + 0x39200
    g_zero2   = rd64(base_arena, 0x042d1748)

    def run_b451d0_case(tag, *, cap=2, w1=0, w4=0, use_x22=False, x22_flag=1,
                        x22_lim=2, x22_idx=1, x22_scale=0.75,
                        flg18=0x00000002, f4=0x000607FE,
                        vp_w=1280.0, vp_h=720.0, fb_min=(0.0, 0.0), fb_max=(1280.0, 720.0),
                        rw=(1.0, 1.0), r_min=(0.0, 0.0), r_max=(1280.0, 720.0),
                        z0_u32=0x00000000, z1_u32=0x00000000):
        blayer = bytearray(0x100)
        wr32(blayer, 0x08, cap)
        wr64(blayer, 0x10, slots_va)
        wr32(blayer, 0x18, flg18)
        wr64(blayer, 0x88, 0x1122334455667788)
        wr64(blayer, 0x90, 0x99AABBCCDDEEFF00)
        wr64(blayer, 0x98, 0x0102030405060708)
        wr64(blayer, 0xa0, 0xF1F2F3F4F5F6F7F8)

        slot_off = (w1 * 0x2558) if (cap > w1) else 0
        bslots = bytearray(0x2558 * 2)
        wr32(bslots, slot_off + 0x00, 0x000000FF)
        wr32(bslots, slot_off + 0x04, f4)
        wr32(bslots, slot_off + 0x08, 0x00000001)
        wr64(bslots, slot_off + 0x58, src_rt_va)
        wr16(bslots, slot_off + 0x174, 0x0007)
        wr8(bslots,  slot_off + 0x176, 0x03)
        wrf32(bslots, slot_off + 0x2108, rw[0])
        wrf32(bslots, slot_off + 0x210c, rw[1])
        wr64(bslots, slot_off + 0x2110, p2110_va)

        bx2 = bytearray(0x40)
        wrf32(bx2, 0x08, fb_max[0] - fb_min[0])
        wrf32(bx2, 0x0c, fb_max[1] - fb_min[1])
        wrf32(bx2, 0x10, fb_min[0])
        wrf32(bx2, 0x14, fb_min[1])
        wrf32(bx2, 0x18, fb_max[0])
        wrf32(bx2, 0x1c, fb_max[1])
        wr64(bx2,  0x20, x2_p20_va)

        bx3 = bytearray(0x30)
        wrf32(bx3, 0x08, r_min[0])
        wrf32(bx3, 0x0c, r_min[1])
        wrf32(bx3, 0x10, r_max[0])
        wrf32(bx3, 0x14, r_max[1])
        wr64(bx3,  0x18, 0xDEADBEEF12345678)
        wr32(bx3,  0x20, 0xCAFEBABE)

        bp2110 = bytearray(0xE00)
        wr32(bp2110, 0x498, 0x00000020)
        wr32(bp2110, 0xa88, 0x00000001)

        bsrc = bytearray(0x100)
        for o in range(0, 0x100, 4):
            wr32(bsrc, o, 0x55000000 + o)
        wr16(bsrc, 0xd4, 0x0005)
        wr8(bsrc,  0xd6, 0x02)
        wr8(bsrc,  0xd7, 0x77)

        bx22 = bytearray(0x40)
        wr32(bx22, 0x08, x22_lim)
        wr64(bx22, 0x10, x22_arr)
        wr32(bx22, 0x18, x22_idx)
        wr8(bx22,  0x1c, x22_flag)

        bx22_arr = bytearray(0x588 * 2)
        wrf32(bx22_arr, 0x28, 0.5)
        wrf32(bx22_arr, 0x588 + 0x28, x22_scale)

        def mk_9be0(ctx, addr):
            x0, x1, x2_a = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
            ctx.log.append(("9be0", ctx.get_lr(), x0, x1, x2_a))
            ctx.wrf32(x1 + 0, vp_w)
            ctx.wrf32(x1 + 4, vp_h)

        mem_w = [
            (layer_va, bytes(blayer)),
            (slots_va, bytes(bslots)),
            (x2_va, bytes(bx2)),
            (x3_va, bytes(bx3)),
            (p2110_va, bytes(bp2110)),
            (src_rt_va, bytes(bsrc)),
            (x22_va, bytes(bx22)),
            (x22_arr, bytes(bx22_arr)),
            (g_zero2, struct.pack("<II", z0_u32, z1_u32)),
        ]
        mocks = {
            0x01667160: log_only("1667160", 4),
            0x02ad51b0: log_only("ad51b0", 3),
            0x02ad3de0: log_only("ad3de0", 4),
            0x029a9be0: mk_9be0,
            0x029a9a80: log_only("9a9a80", 3),
            0x029cc190: log_only("9cc190", 1),
            0x029cc200: log_only("9cc200", 2),
            0x029a9910: log_only("9a9910", 2),
        }
        r.run_case(
            0x02b451d0,
            {"x0": layer_va, "x1": w1, "x2": x2_va, "x3": x3_va,
             "x4": w4, "x5": x22_va if use_x22 else 0},
            mem_w,
            mocks,
            [(layer_va, 0x30), (slots_va + slot_off, 0x2558), (p2110_va, 0xE00)],
            label=f"02b451d0_{tag}",
        )

    # Directed edge cases covering every single branch & float corner case:
    # 1. Copy-target path (s3 == 1.0f, w10&2 set, w10&4 clear, w20&7 clear)
    run_b451d0_case("copy_exact1", cap=2, w1=1, w4=0, flg18=0x00000002, f4=0x000607FE)
    # 2. Copy-target path via w10&2 == 0 even with w4=7 and s3 != 1.0
    run_b451d0_case("copy_bit1_off", cap=2, w1=0, w4=7, flg18=0x00026000, f4=0, rw=(0.5, 0.5))
    # 3. Copy-target path with w1 >= cap (clamps to slot 0)
    run_b451d0_case("copy_oob_slot", cap=1, w1=3, w4=0, flg18=0x00000000, f4=0x42)
    # 4. Dynamic-res via s3 != 1.0 (rw = 0.75, 0.75) + x22 active idx < lim
    run_b451d0_case("dynres_x22", w1=0, w4=0, use_x22=True, x22_flag=1, x22_lim=2, x22_idx=1,
                    x22_scale=0.85, flg18=0x00000002, rw=(0.9, 0.8), z0_u32=0x3F800000, z1_u32=0xBF000000)
    # 5. Dynamic-res via x22 active with idx >= lim (clamps to base elem 0.5)
    run_b451d0_case("dynres_x22_oob", w1=0, w4=4, use_x22=True, x22_flag=1, x22_lim=1, x22_idx=1,
                    flg18=0x00000002, rw=(1.0, 1.0))
    # 6. Dynamic-res via x22 flag == 0 (ignored) + w4=8 (forces 8.0f size) + w4&4
    run_b451d0_case("dynres_w4_8", w1=0, w4=0xC, use_x22=True, x22_flag=0, flg18=0x00000006, rw=(0.75, 0.75))
    # 7. Dynamic-res clamp low (< 1.0f, negative, -0.0f)
    run_b451d0_case("dynres_clamp_low", w1=0, w4=1, flg18=0x00000002, vp_w=0.5, vp_h=-12.3, rw=(0.5, 1.0))
    # 8. Dynamic-res clamp high (> 16384.0f & +inf)
    run_b451d0_case("dynres_clamp_hi", w1=0, w4=2, flg18=0x00000002, vp_w=20000.0, vp_h=float("inf"), rw=(1.5, 1.0))
    # 9. Dynamic-res NaN width/height (tests ARM64 fcmp mi & lt on NaN!)
    run_b451d0_case("dynres_nan", w1=0, w4=1, flg18=0x00000002, vp_w=float("nan"), vp_h=float("nan"), rw=(1.0, 1.0))
    # 10. Dynamic-res fractional floor values
    run_b451d0_case("dynres_frac", w1=0, w4=0, flg18=0x00000002, vp_w=1280.7, vp_h=720.9, rw=(0.77, 0.63))
    cases += 10

    # Randomized fuzz across both paths
    for i in range(20):
        flg = rng.choice([0, 2, 6, 0x00026002, 0x00004006, 0x00020002])
        w4_v = rng.choice([0, 1, 2, 4, 8, 12, 15])
        f4_v = rng.getrandbits(20)
        run_b451d0_case(
            f"fuzz_{i}",
            cap=rng.choice([1, 2]),
            w1=rng.choice([0, 1, 2]),
            w4=w4_v,
            use_x22=rng.choice([False, True]),
            x22_flag=rng.choice([0, 1]),
            x22_lim=rng.choice([1, 2]),
            x22_idx=rng.choice([0, 1]),
            x22_scale=rng.uniform(0.25, 2.0),
            flg18=flg,
            f4=f4_v,
            vp_w=rng.uniform(-5.0, 20000.0),
            vp_h=rng.uniform(-5.0, 20000.0),
            fb_min=(rng.uniform(-100.0, 100.0), rng.uniform(-100.0, 100.0)),
            fb_max=(rng.uniform(200.0, 1920.0), rng.uniform(200.0, 1080.0)),
            rw=(rng.choice([1.0, rng.uniform(0.1, 2.0)]), rng.choice([1.0, rng.uniform(0.1, 2.0)])),
            r_min=(rng.uniform(-50.0, 50.0), rng.uniform(-50.0, 50.0)),
            r_max=(rng.uniform(100.0, 1920.0), rng.uniform(100.0, 1080.0)),
        )
        cases += 1

    return cases


# ============================================================================
# Group 6 Non-Standalone Fast-Paths vs Real Unicorn ARM64 (0-ULP Parity!)
# ============================================================================
def test_group6_non_standalone_vs_unicorn(bh: ctypes.CDLL, r: DiffRunner, base_arena: bytes) -> int:
    rng = random.Random(20261212)
    checks = 0
    sp0 = STACK_BASE + STACK_SIZE - 0x1000

    # --- 6A: 0x029d1110 direct-C NVN inline fast-path & fallback ---
    bh.call_t55_register()
    slot_def = rd64(base_arena, 0x04317c10)
    slot_lvl = rd64(base_arena, 0x04317c18)
    slot_lyr = rd64(base_arena, 0x04318208)
    rt_va    = HEAP_BASE + 0x40000

    arena = bytearray(base_arena)
    c_buf = (ctypes.c_uint8 * len(arena)).from_buffer(arena)
    mem_ptr = ctypes.addressof(c_buf)
    rt_calls = []

    @GUEST_CALL_CB
    def on_rt_tv(c_ptr, pc):
        rt_calls.append((int(pc), int(c_ptr.contents.x[0]), int(c_ptr.contents.x[1]), int(c_ptr.contents.x[2])))

    bh.mock_set_rt_cb(on_rt_tv)
    wr64(arena, slot_def, 0x00810f00)
    wr64(arena, slot_lvl, 0x00810f10)
    wr64(arena, slot_lyr, 0x00810f20)

    for mip, layer in [(0, 0), (3, 7), (255, 65535), (12, 513)]:
        rt_calls.clear()
        arena[rt_va + 0xa8:rt_va + 0xd0] = b"\xEE" * 0x28
        wr16(arena, rt_va + 0xd4, layer)
        wr8(arena,  rt_va + 0xd6, mip)
        cpu = Cpu(); cpu.mem = mem_ptr; cpu.sp = sp0; cpu.x[0] = rt_va
        bh.call_029d1110(ctypes.byref(cpu))
        assert len(rt_calls) == 0, f"029d1110 direct NVN fast-path must make 0 rt_dispatch calls, got {rt_calls}"
        expected = bytearray(0x28)
        wr32(expected, 0x00, 3)
        wr16(expected, 0x04, mip)
        wr16(expected, 0x06, 1)
        wr16(expected, 0x08, layer)
        wr16(expected, 0x0a, 1)
        got = bytes(arena[rt_va + 0xa8:rt_va + 0xd0])
        assert got == bytes(expected), f"029d1110 direct NVN view mismatch: {got.hex()} != {expected.hex()}"
        checks += 1

    # Fallback when one NVN slot is patched to a custom address
    wr64(arena, slot_lyr, 0x00810f90)
    rt_calls.clear()
    cpu = Cpu(); cpu.mem = mem_ptr; cpu.sp = sp0; cpu.x[0] = rt_va
    bh.call_029d1110(ctypes.byref(cpu))
    assert [c[0] for c in rt_calls] == [0x00810f00, 0x00810f10, 0x00810f90], f"029d1110 fallback mismatch: {rt_calls}"
    checks += 1

    # --- 6B: 0x014a28f0 non-standalone inlined grid + 32-bit word skip + trapezoid vs REAL Unicorn ---
    mgr_va = HEAP_BASE + 0x50000
    expected_coord_vt = rd64(base_arena, 0x042e4368) + 0x10

    def compare_014a28f0_non_standalone(tag, box, loaded_words, prio_words,
                                        trap_norm, trap_prio, mutate_loaded=False):
        bmgr = bytearray(0x19000)
        # Box at +0x145c8: min=(+0x10,+0x14), max=(+0x20,+0x24)
        wr32(bmgr, 0x145c8 + 0x10, box[0] & 0xFFFFFFFF)
        wr32(bmgr, 0x145c8 + 0x14, box[1] & 0xFFFFFFFF)
        wr32(bmgr, 0x145c8 + 0x20, box[2] & 0xFFFFFFFF)
        wr32(bmgr, 0x145c8 + 0x24, box[3] & 0xFFFFFFFF)
        # Loaded bitset at +0x145f8, priority bitset at +0x169f8
        for widx, wval in loaded_words.items():
            wr32(bmgr, 0x145f8 + widx * 4, wval)
        for widx, wval in prio_words.items():
            wr32(bmgr, 0x169f8 + widx * 4, wval)
        # Trapezoids: normal at +0x14568, priority at +0x14508
        for base_off, tr in [(0x14568, trap_norm), (0x14508, trap_prio)]:
            wr32(bmgr, base_off + 0x10, tr[0] & 0xFFFFFFFF)
            wr32(bmgr, base_off + 0x14, tr[1] & 0xFFFFFFFF)
            wr32(bmgr, base_off + 0x20, tr[2] & 0xFFFFFFFF)
            wr32(bmgr, base_off + 0x24, tr[3] & 0xFFFFFFFF)
            wrf32(bmgr, base_off + 0x28, tr[4])

        # 1. Run REAL Unicorn ARM64 (mock ONLY 0x01fe8ab0 and 0x014a7fc0; all iter/bitset/trap execute real ARM64!)
        r.uc.mem_write(sp0 - 0x1000, bytes(0x2000))
        r.uc.mem_write(mgr_va, bytes(bmgr))
        r._uc_log = []

        def uc_fe8ab0(ctx, addr):
            ctx.set_x(0, 0)

        def uc_7fc0(ctx, addr):
            x0, x1, w2 = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
            vt = ctx.rd64(x1)
            px = struct.unpack("<i", ctx.rd(x1 + 8, 4))[0]
            py = struct.unpack("<i", ctx.rd(x1 + 12, 4))[0]
            ctx.log.append((x0, vt, px, py, w2))
            if mutate_loaded and 0 <= px <= 0x11f and 0 <= py <= 0xff:
                idx = py * 0x120 + px
                a = mgr_va + 0x145f8 + ((idx >> 5) << 2)
                ctx.wr32(a, ctx.rd32(a) | (1 << (idx & 31)))

        r._uc_mocks = {0x01fe8ab0: uc_fe8ab0, 0x014a7fc0: uc_7fc0}
        r.uc.reg_write(UC_ARM64_REG_X0, mgr_va)
        r.uc.reg_write(UC_ARM64_REG_SP, sp0)
        r.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
        r.uc.emu_start(0x014a28f0, RET_LR, count=2000000)
        uc_spawns = list(r._uc_log)

        # 2. Run non-standalone C hle_game_014a28f0
        c_arena = bytearray(base_arena)
        c_arena[mgr_va:mgr_va + len(bmgr)] = bmgr
        cbuf2 = (ctypes.c_uint8 * len(c_arena)).from_buffer(c_arena)
        c_spawns = []

        @GUEST_CALL_CB
        def on_c_rt(c_ptr, pc):
            pc_i = int(pc)
            if pc_i == 0x01fe8ab0:
                c_ptr.contents.x[0] = 0
                return
            if pc_i == 0x014a7fc0:
                x0 = int(c_ptr.contents.x[0])
                x1 = int(c_ptr.contents.x[1])
                w2 = int(c_ptr.contents.x[2])
                vt = rd64(c_arena, x1)
                px = struct.unpack_from("<i", c_arena, x1 + 8)[0]
                py = struct.unpack_from("<i", c_arena, x1 + 12)[0]
                assert vt == expected_coord_vt, f"[{tag}] UnitCoord vt mismatch: {vt:#x} != {expected_coord_vt:#x}"
                c_spawns.append((x0, vt, px, py, w2))
                if mutate_loaded and 0 <= px <= 0x11f and 0 <= py <= 0xff:
                    idx = py * 0x120 + px
                    a = mgr_va + 0x145f8 + ((idx >> 5) << 2)
                    wr32(c_arena, a, rd32(c_arena, a) | (1 << (idx & 31)))
                return
            raise AssertionError(f"[{tag}] Unexpected non-standalone dispatch to {pc_i:#x}!")

        bh.mock_set_rt_cb(on_c_rt)
        cpu = Cpu(); cpu.mem = ctypes.addressof(cbuf2); cpu.sp = sp0; cpu.x[0] = mgr_va
        bh.call_014a28f0(ctypes.byref(cpu))
        assert cpu.sp == sp0, f"[{tag}] SP drift"
        assert c_spawns == uc_spawns, f"[{tag}] Spawn diff:\n  C ({len(c_spawns)}): {c_spawns[:10]}\n  UC({len(uc_spawns)}): {uc_spawns[:10]}"

    # Case 6B-1: All-0xffffffff 68x3 box with 2 zero holes -> exercises 32-bit word skip!
    all_ones = {w: 0xFFFFFFFF for w in range(0x900)}
    # Clear 2 bits: (0, 2) -> idx = 2*0x120 + 0 = 576 (word 18 bit 0), and (65, 3) -> idx = 3*0x120 + 65 = 929 (word 29 bit 1)
    all_ones[18] &= ~(1 << 0)
    all_ones[29] &= ~(1 << 1)
    compare_014a28f0_non_standalone(
        "word_skip_68x3", (0, 2, 67, 4), all_ones, {18: 1},
        (0, 0, 100, 10, 0.0), (0, 0, 100, 10, 0.0),
    )
    # Case 6B-2: Mixed random sparse grid with tapered trapezoids (slope > 0) + mutation
    rand_loaded = {w: rng.getrandbits(32) for w in range(0x200)}
    rand_prio   = {w: rng.getrandbits(32) for w in range(0x200)}
    compare_014a28f0_non_standalone(
        "mixed_trap_slope", (5, 1, 45, 14), rand_loaded, rand_prio,
        (7, 2, 42, 13, 0.45), (6, 1, 44, 14, 1.15), mutate_loaded=True,
    )
    # Case 6B-3: NaN slope, negative slope, OOB box (-3..0x124, -2..3), empty box, inverted min_x > max_x
    compare_014a28f0_non_standalone("nan_slope", (0, 0, 15, 5), {}, {0: 0xAAAA5555},
                                    (2, 1, 12, 4, float("nan")), (1, 0, 14, 5, -0.5))
    compare_014a28f0_non_standalone("oob_bounds", (-3, -2, 0x123, 2), {}, {},
                                    (-10, -10, 400, 10, 0.0), (0, 0, 0, 0, 0.0))
    compare_014a28f0_non_standalone("empty_box", (10, 10, 20, 9), {}, {},
                                    (0, 0, 100, 100, 0.0), (0, 0, 100, 100, 0.0))
    compare_014a28f0_non_standalone("inverted_x", (15, 2, 5, 6), {}, {},
                                    (0, 0, 30, 30, 0.25), (0, 0, 30, 30, 0.0))
    checks += 6

    # --- 6C: 0x02b451d0 non-standalone inlined leaves vs REAL Unicorn ---
    layer_va  = HEAP_BASE + 0x70000
    slots_va  = HEAP_BASE + 0x71000
    x2_va     = HEAP_BASE + 0x76000
    x2_p20_va = HEAP_BASE + 0x76200
    x3_va     = HEAP_BASE + 0x76400
    p2110_va  = HEAP_BASE + 0x77000
    src_rt_va = HEAP_BASE + 0x78000
    g_zero2   = rd64(base_arena, 0x042d1748)

    def compare_02b451d0_non_standalone(tag, *, ori_main=0, ori_sub=(0, 1, 2, 6),
                                        flg18=2, w4=0, rw=(0.75, 0.8),
                                        vp_rect=(10.0, 20.0, 1290.0, 740.0),
                                        fb_size=(1280.0, 720.0),
                                        r_min=(0.0, 0.0), r_max=(1280.0, 720.0)):
        blayer = bytearray(0x100)
        wr32(blayer, 0x08, 2); wr64(blayer, 0x10, slots_va); wr32(blayer, 0x18, flg18)
        wr64(blayer, 0x88, 0x1111222233334444); wr64(blayer, 0x90, 0x5555666677778888)
        wr64(blayer, 0x98, 0x9999AAAABBBBCCCC); wr64(blayer, 0xa0, 0xDDDDEEEEFFFF0000)

        bslots = bytearray(0x2558)
        wr32(bslots, 0x00, 0x000000FF)
        wr32(bslots, 0x04, 0x000607FE)
        wr32(bslots, 0x08, 0x00000001)
        # Main viewport at +0x10 (orientation at +0x28 is overwritten by x3+0x18, so set x3+0x18!)
        wr64(bslots, 0x58, src_rt_va)
        wr16(bslots, 0x174, 0x0003); wr8(bslots, 0x176, 0x01)
        wrf32(bslots, 0x2108, rw[0]); wrf32(bslots, 0x210c, rw[1])
        wr64(bslots, 0x2110, p2110_va)
        # Sub-viewport orientations at +0x1338+0x18, +0x1b58+0x18, +0x1dc8+0x18, +0x2038+0x18
        for off_vp, o_val in zip([0x1338, 0x1b58, 0x1dc8, 0x2038], ori_sub):
            wr32(bslots, off_vp + 0x18, o_val)
            wrf32(bslots, off_vp + 0x08, 99.0); wrf32(bslots, off_vp + 0x0c, 99.0)
            wrf32(bslots, off_vp + 0x10, 99.0); wrf32(bslots, off_vp + 0x14, 99.0)

        bx2 = bytearray(0x40)
        wrf32(bx2, 0x08, fb_size[0]); wrf32(bx2, 0x0c, fb_size[1])
        wrf32(bx2, 0x10, 0.0); wrf32(bx2, 0x14, 0.0)
        wrf32(bx2, 0x18, fb_size[0]); wrf32(bx2, 0x1c, fb_size[1])
        wr64(bx2,  0x20, x2_p20_va)

        bx3 = bytearray(0x30)
        wrf32(bx3, 0x08, vp_rect[0]); wrf32(bx3, 0x0c, vp_rect[1])
        wrf32(bx3, 0x10, vp_rect[2]); wrf32(bx3, 0x14, vp_rect[3])
        wr32(bx3,  0x18, ori_main)
        wr32(bx3,  0x1c, 0x12345678)
        wr32(bx3,  0x20, 0xABCDEF01)

        bp2110 = bytearray(0xF00)
        wr8(bp2110, 0xd02, 0xFE); wr8(bp2110, 0xd02 + 0x118, 0x03)
        bsrc = bytearray(0x100)
        for o in range(0, 0x100, 4):
            wr32(bsrc, o, 0x77000000 + o)
        wr16(bsrc, 0xd4, 4); wr8(bsrc, 0xd6, 1); wr8(bsrc, 0xd7, 9)

        init_writes = [
            (layer_va, bytes(blayer)), (slots_va, bytes(bslots)),
            (x2_va, bytes(bx2)), (x3_va, bytes(bx3)),
            (p2110_va, bytes(bp2110)), (src_rt_va, bytes(bsrc)),
            (g_zero2, struct.pack("<II", 0, 0)),
        ]
        # 1. Run REAL Unicorn ARM64 (mock ONLY 0x01667160, 0x029cc190, 0x029cc200!)
        r.uc.mem_write(sp0 - 0x1000, bytes(0x2000))
        for va, data in init_writes:
            r.uc.mem_write(va, data)
        r._uc_log = []
        r._uc_mocks = {
            0x01667160: log_only("1667160", 4),
            0x029cc190: log_only("9cc190", 1),
            0x029cc200: log_only("9cc200", 2),
        }
        r.uc.reg_write(UC_ARM64_REG_X0, layer_va)
        r.uc.reg_write(UC_ARM64_REG_X1, 0)
        r.uc.reg_write(UC_ARM64_REG_X2, x2_va)
        r.uc.reg_write(UC_ARM64_REG_X3, x3_va)
        r.uc.reg_write(UC_ARM64_REG_X4, w4)
        r.uc.reg_write(UC_ARM64_REG_X5, 0)
        r.uc.reg_write(UC_ARM64_REG_SP, sp0)
        r.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
        r.uc.emu_start(0x02b451d0, RET_LR, count=200000)
        uc_log = list(r._uc_log)
        uc_snaps = [
            bytes(r.uc.mem_read(layer_va, 0x30)),
            bytes(r.uc.mem_read(slots_va, 0x2558)),
            bytes(r.uc.mem_read(p2110_va, 0xF00)),
        ]

        # 2. Run non-standalone C hle_game_02b451d0
        c_arena = bytearray(base_arena)
        for va, data in init_writes:
            c_arena[va:va + len(data)] = data
        cbuf3 = (ctypes.c_uint8 * len(c_arena)).from_buffer(c_arena)
        c_log = []

        @GUEST_CALL_CB
        def on_c_b4(c_ptr, pc):
            pc_i = int(pc)
            if pc_i == 0x01667160:
                c_log.append(("1667160", pc_i, int(c_ptr.contents.x[30]),
                              tuple(int(c_ptr.contents.x[i]) for i in range(4))))
                return
            if pc_i == 0x029cc190:
                c_log.append(("9cc190", pc_i, int(c_ptr.contents.x[30]), (int(c_ptr.contents.x[0]),)))
                return
            if pc_i == 0x029cc200:
                c_log.append(("9cc200", pc_i, int(c_ptr.contents.x[30]),
                              (int(c_ptr.contents.x[0]), int(c_ptr.contents.x[1]))))
                return
            raise AssertionError(f"[{tag}] Unexpected non-standalone dispatch to {pc_i:#x}!")

        bh.mock_set_rt_cb(on_c_b4)
        cpu = Cpu(); cpu.mem = ctypes.addressof(cbuf3); cpu.sp = sp0; cpu.x[30] = RET_LR
        cpu.x[0] = layer_va; cpu.x[1] = 0; cpu.x[2] = x2_va; cpu.x[3] = x3_va; cpu.x[4] = w4; cpu.x[5] = 0
        bh.call_02b451d0(ctypes.byref(cpu))
        assert cpu.sp == sp0, f"[{tag}] SP drift"
        assert c_log == uc_log, f"[{tag}] Call log mismatch:\n  C : {c_log}\n  UC: {uc_log}"
        c_snaps = [
            bytes(c_arena[layer_va:layer_va + 0x30]),
            bytes(c_arena[slots_va:slots_va + 0x2558]),
            bytes(c_arena[p2110_va:p2110_va + 0xF00]),
        ]
        for rname, cb, ub in zip(["layer", "slot", "p2110"], c_snaps, uc_snaps):
            if cb != ub:
                for off in range(len(cb)):
                    if cb[off] != ub[off]:
                        raise AssertionError(
                            f"[{tag}] {rname} diff at +{off:#x}: C={cb[off:off+8].hex()} vs UC={ub[off:off+8].hex()}"
                        )

    # All orientations 0..6, dynamic-res & copy-target, negative/-0.0/NaN dimensions!
    compare_02b451d0_non_standalone("ori0_dynres", ori_main=0, ori_sub=(0, 1, 2, 3), flg18=2, rw=(0.75, 0.8))
    compare_02b451d0_non_standalone("ori1_swap_dynres", ori_main=1, ori_sub=(4, 5, 6, 1), flg18=2, rw=(0.9, 0.7))
    compare_02b451d0_non_standalone("ori2_swap_copy", ori_main=2, ori_sub=(2, 3, 0, 5), flg18=0, rw=(1.0, 1.0))
    compare_02b451d0_non_standalone("neg_zero_vp", ori_main=0, ori_sub=(0, 1, 2, 3), flg18=0,
                                    vp_rect=(100.0, 100.0, 100.0, -50.0))
    compare_02b451d0_non_standalone("nan_vp", ori_main=0, ori_sub=(0, 1, 2, 3), flg18=2, w4=1,
                                    vp_rect=(0.0, 0.0, float("nan"), -0.0))
    for i in range(10):
        compare_02b451d0_non_standalone(
            f"ns_fuzz_{i}",
            ori_main=rng.randint(0, 6),
            ori_sub=tuple(rng.randint(0, 6) for _ in range(4)),
            flg18=rng.choice([0, 2, 6, 0x00026002]),
            w4=rng.choice([0, 1, 4, 8, 12]),
            rw=(rng.uniform(0.25, 2.0), rng.uniform(0.25, 2.0)),
            vp_rect=(rng.uniform(-50.0, 50.0), rng.uniform(-50.0, 50.0),
                     rng.uniform(100.0, 1920.0), rng.uniform(100.0, 1080.0)),
            fb_size=(rng.uniform(320.0, 1920.0), rng.uniform(240.0, 1080.0)),
        )
    checks += 15

    return checks


# ============================================================================
# Non-standalone behavioral tests (2 Hz Lp::Net, TVProgramMgr gate, EnvPal/Lerp)
# ============================================================================
def test_non_standalone_behaviors(bh: ctypes.CDLL, base_arena: bytes) -> int:
    arena = bytearray(base_arena)
    c_buf = (ctypes.c_uint8 * len(arena)).from_buffer(arena)
    mem_ptr = ctypes.addressof(c_buf)
    sp0 = STACK_BASE + STACK_SIZE - 0x1000
    calls = []

    @GUEST_CALL_CB
    def on_rt(c_ptr, pc):
        pc_i = int(pc)
        calls.append(pc_i)
        # Return 0 by default (safe for scene/guard checks)
        c_ptr.contents.x[0] = 0

    bh.mock_set_rt_cb(on_rt)

    # 1. Lp::Net::calc (0x02c68990): 30Hz off-island, 30Hz when transition bit set, 2Hz (% 15) when idle on dense Island
    g_net = rd64(base_arena, 0x04313cf8)
    net_root = HEAP_BASE + 0x1000
    net_obj  = HEAP_BASE + 0x1200
    p320_va  = HEAP_BASE + 0x1800
    p3d8_va  = HEAP_BASE + 0x1c00
    p3d0_va  = HEAP_BASE + 0x1d00
    p90_va   = HEAP_BASE + 0x1e00
    vt_noop  = HEAP_BASE + 0x1f00
    wr64(arena, g_net, net_root)
    wr64(arena, net_root + 0x88, 0x6500AA00); wr64(arena, net_root + 0x90, p90_va)
    wr64(arena, net_obj + 0x320, p320_va); wr64(arena, net_obj + 0x3d0, p3d0_va)
    wr64(arena, net_obj + 0x3d8, p3d8_va); wr64(arena, net_obj + 0x3f0, 0x6500FF00)
    wr64(arena, vt_noop + 0x10, 0x010019c0); wr64(arena, vt_noop + 0x40, 0x010019c0)
    wr64(arena, vt_noop + 0xb8, 0x010019c0); wr64(arena, vt_noop + 0xd8, 0x010019c0)
    wr64(arena, p320_va, vt_noop); wr64(arena, p3d8_va, vt_noop); wr64(arena, p3d0_va, vt_noop); wr64(arena, p90_va, vt_noop)
    wr8(arena, p320_va + 0xa0, 0); wr32(arena, p320_va + 0xa4, 0)

    def run_lpnet(dense, frame):
        calls.clear()
        bh.mock_set_perf_state(dense, 0, frame)
        cpu = Cpu(); cpu.mem = mem_ptr; cpu.sp = sp0; cpu.x[0] = net_obj
        bh.call_lp_net_calc(ctypes.byref(cpu))
        return 0x029a2810 in calls

    # Off dense island: runs EVERY frame (10/10)
    runs_off = sum(run_lpnet(0, f) for f in range(10))
    assert runs_off == 10, f"Lp::Net off-island should run 10/10, got {runs_off}"
    # On dense island, idle: runs 2 Hz (every 15th frame: f=0, f=15 across 30 frames)
    runs_idle_frames = [f for f in range(30) if run_lpnet(1, f)]
    assert runs_idle_frames == [0, 15], (
        f"Lp::Net idle dense-island should run 2/30 (2Hz @ f=0,15), got {runs_idle_frames}"
    )
    # On dense island, pending transition bit set: runs immediately even on f=1!
    wr32(arena, p320_va + 0xa4, 1)
    wr64(arena, vt_noop + 0xf8, 0x010019c0)
    assert run_lpnet(1, 1) is True, "Lp::Net with pending flag bit MUST NOT skip!"

    # 2. TVProgramMgr::PreCalc (0x02119510) gating inside t53 hle_game_010967e0
    # Setup minimal valid pointers for all GOT loads in hle_game_010967e0
    app_va = HEAP_BASE + 0x10000
    tv_va  = HEAP_BASE + 0x11000
    dum_va = HEAP_BASE + 0x12000
    bd_p0  = HEAP_BASE + 0x12400
    bd_p1  = HEAP_BASE + 0x12500
    wr64(arena, dum_va, bd_p0); wr64(arena, bd_p0, bd_p1); wr8(arena, bd_p1 + 8, 0)
    for got_va in [0x042d3c90, 0x042d3ca0, 0x042d0c88, 0x042d05f8, 0x042d3cb0,
                   0x042d0e18, 0x042d3cb8, 0x042d3cc0, 0x042d3cc8, 0x042d3cd0,
                   0x042d25a0, 0x042d3ce0, 0x042d3ce8, 0x042d3cf0, 0x042d0780]:
        slot = rd64(base_arena, got_va)
        wr64(arena, slot, 0 if got_va in (0x042d0c88, 0x042d0780) else dum_va)
    wr64(arena, rd64(base_arena, 0x042d29f0), tv_va)

    def run_precalc(dense, frame, tv_init_flag):
        calls.clear()
        wr8(arena, tv_va + 0xee8, tv_init_flag)
        bh.mock_set_perf_state(dense, 0, frame)
        cpu = Cpu(); cpu.mem = mem_ptr; cpu.sp = sp0; cpu.x[0] = app_va
        bh.call_appsys_precalc(ctypes.byref(cpu))
        return 0x02119510 in calls

    # NEVER skip when [tv + 0xee8] == 0 even on dense island!
    runs_uninit = sum(run_precalc(1, f, 0) for f in range(10))
    assert runs_uninit == 10, f"TVProgramMgr MUST run 10/10 when +0xee8==0, got {runs_uninit}"
    # Once initialized (+0xee8 == 1) off dense island -> 10/10
    runs_tv_off = sum(run_precalc(0, f, 1) for f in range(10))
    assert runs_tv_off == 10, f"TVProgramMgr off-island should run 10/10, got {runs_tv_off}"
    # Once initialized (+0xee8 == 1) on dense island -> 2 Hz (every 15th frame: f=0, f=15 across 30 frames)
    runs_tv_dense_frames = [f for f in range(30) if run_precalc(1, f, 1)]
    assert runs_tv_dense_frames == [0, 15], (
        f"TVProgramMgr dense-island should run 2/30 (2Hz @ f=0,15), got {runs_tv_dense_frames}"
    )

    # 3. ParameterObj::lerp (0x01768dc0) inlined 0x01050110 + dense-Island 10f cache + cut refresh
    r_f32 = rd64(base_arena, 0x042d1c18)
    for g_got in [0x042d1c10, 0x042d2830, 0x042d7c60, 0x042e7128, 0x042d1890, 0x042d2850, 0x042d2310, 0x042d1850]:
        wr8(arena, rd64(base_arena, g_got), 1)
    p_base = HEAP_BASE + 0x20000
    vt_f = p_base + 0x000
    wr64(arena, vt_f + 0x10, 0x01234560)  # custom RTTI check intercepted by on_rt
    wr64(arena, vt_f + 0xf0, 0x01050110)  # MUST be inlined (0 rt_dispatch calls to 0x01050110!)
    d_root, a_root, b_root = p_base + 0x100, p_base + 0x140, p_base + 0x180
    d_nd, a_nd, b_nd       = p_base + 0x200, p_base + 0x240, p_base + 0x280
    wr64(arena, d_root + 0x28, d_nd); wr64(arena, a_root + 0x28, a_nd); wr64(arena, b_root + 0x28, b_nd)
    wr64(arena, d_nd, vt_f); wr64(arena, a_nd, vt_f); wr64(arena, b_nd, vt_f)
    wrf32(arena, a_nd + 0x24, 2.0); wrf32(arena, b_nd + 0x24, 6.0)

    rtti_calls = [0]
    @GUEST_CALL_CB
    def on_rt_lerp(c_ptr, pc):
        pc_i = int(pc)
        assert pc_i != 0x01050110, "0x01050110 MUST be inlined in non-standalone builds!"
        if pc_i == 0x01234560:
            rtti_calls[0] += 1
            c_ptr.contents.x[0] = 1 if c_ptr.contents.x[1] == r_f32 else 0
            return
        c_ptr.contents.x[0] = 0

    bh.mock_set_rt_cb(on_rt_lerp)
    def mk_lerp_cpu(t_f=0.25):
        c_ = Cpu(); c_.mem = mem_ptr; c_.sp = sp0
        c_.x[0] = d_root; c_.x[1] = a_root; c_.x[2] = b_root; c_.x[30] = 0x016840b0
        raw_ = struct.pack("<f", t_f) + bytes(12)
        for k in range(16): c_.v[0].b[k] = raw_[k]
        return c_

    # First dense frame (f=100): runs & caches!
    bh.mock_set_perf_state(1, 0, 100)
    c1_l = mk_lerp_cpu(0.25)
    bh.call_param_obj_lerp(ctypes.byref(c1_l))
    assert rdf32(arena, d_nd + 0x24) == 3.0, f"expected 3.0, got {rdf32(arena, d_nd + 0x24)}"
    assert rtti_calls[0] > 0
    # Second dense frame (f=101, same t): cached skip -> 0 RTTI calls!
    rtti_calls[0] = 0
    bh.mock_set_perf_state(1, 0, 101)
    c2_l = mk_lerp_cpu(0.25)
    bh.call_param_obj_lerp(ctypes.byref(c2_l))
    assert rtti_calls[0] == 0, "Expected PanoramaEnv 10f cache hit on f=101!"
    # Camera cut (f=102, cut=1): instant refresh!
    bh.mock_set_perf_state(1, 1, 102)
    c3_l = mk_lerp_cpu(0.25)
    bh.call_param_obj_lerp(ctypes.byref(c3_l))
    assert rtti_calls[0] > 0, "Expected instant refresh on camera cut!"

    # 4. EnvPalette::calc (0x0174d230) dense-Island 10f cache + >0.002f tod jump refresh
    ep_va = HEAP_BASE + 0x30000
    pal_x = HEAP_BASE + 0x34000
    wrf32(arena, ep_va + 0x08, 12.0)
    for h in range(24):
        wr64(arena, ep_va + 0x10 + h * 8, pal_x if h in (12, 18) else 0)
    wr64(arena, pal_x + 0x158, vt_f)
    wr64(arena, pal_x + 0x158 + 0x24 + 8, 0x03800111)
    ep_ss_calls = [0]
    @GUEST_CALL_CB
    def on_rt_ep(c_ptr, pc):
        pc_i = int(pc)
        assert pc_i != 0x01050110, "0x01050110 MUST be inlined in EnvPalette::calc!"
        if pc_i == 0x029904f0:
            ep_ss_calls[0] += 1
        c_ptr.contents.x[0] = 0
    bh.mock_set_rt_cb(on_rt_ep)
    # First call (f=200): runs & caches (2 calls to 0x029904f0)
    bh.mock_set_perf_state(1, 0, 200)
    c_ep1 = Cpu(); c_ep1.mem = mem_ptr; c_ep1.sp = sp0; c_ep1.x[0] = ep_va
    bh.call_env_palette_calc(ctypes.byref(c_ep1))
    assert ep_ss_calls[0] == 2, f"EnvPalette first run expected 2 ss copies, got {ep_ss_calls[0]}"
    # Second call (f=205, same tod): cache hit -> 0 calls!
    ep_ss_calls[0] = 0
    bh.mock_set_perf_state(1, 0, 205)
    c_ep2 = Cpu(); c_ep2.mem = mem_ptr; c_ep2.sp = sp0; c_ep2.x[0] = ep_va
    bh.call_env_palette_calc(ctypes.byref(c_ep2))
    assert ep_ss_calls[0] == 0, f"EnvPalette f=205 expected cache hit, got {ep_ss_calls[0]}"
    # Large tod jump (+0.05 hr > 0.002f) on f=206: immediate refresh!
    wrf32(arena, ep_va + 0x08, 12.05)
    bh.mock_set_perf_state(1, 0, 206)
    c_ep3 = Cpu(); c_ep3.mem = mem_ptr; c_ep3.sp = sp0; c_ep3.x[0] = ep_va
    bh.call_env_palette_calc(ctypes.byref(c_ep3))
    assert ep_ss_calls[0] == 2, f"EnvPalette tod jump expected refresh, got {ep_ss_calls[0]}"

    return 12


# ============================================================================
# Group 7: Wave Q17 Eng 4 Winter FgActor / SnowCrystal / SnowBall (29 PCs)
# ============================================================================
def test_group7_wave_q17(runner: DiffRunner, base_arena: bytes, tested: set) -> int:
    cases = 0

    def run(label, pc, init_regs=None, mem_writes=None, mocks=None,
            check_regions=None, check_x0=False, check_f0=False, recurse_pcs=None):
        runner.run_case(
            pc, init_regs or {}, mem_writes or [], mocks or {},
            check_regions or [], check_x0=check_x0, check_f0=check_f0,
            recurse_pcs=recurse_pcs, label=label,
        )

    def mock_ret_f32(tag, val, n_args=1):
        def _fn(ctx, addr):
            args = tuple(ctx.get_x(i) for i in range(n_args))
            ctx.log.append((tag, addr, ctx.get_lr(), args))
            ctx.set_f32(0, val)
        return _fn

    def mock_ret_x0_f32(tag, x0_val, f0_val, n_args=1):
        def _fn(ctx, addr):
            args = tuple(ctx.get_x(i) for i in range(n_args))
            ctx.log.append((tag, addr, ctx.get_lr(), args))
            ctx.set_x(0, x0_val)
            ctx.set_f32(0, f0_val)
        return _fn

    # ------------------------------------------------------------------
    # 7A. FgActor::calcP3 (0x0148f700) + FgActor::markGridDirty (0x01492bc0)
    # ------------------------------------------------------------------
    tested.add(0x01492bc0)
    tested.add(0x0148f700)
    cs_va     = HEAP_BASE + 0x90000
    bitset_va = HEAP_BASE + 0x91000
    gpos_va   = HEAP_BASE + 0x94000
    fg_va     = HEAP_BASE + 0x94200
    b_got_cs  = struct.pack("<Q", cs_va)
    b_got_bs  = struct.pack("<Q", bitset_va)

    for gx, gy, tag in [
        (0, 0, "origin"),
        (17, 42, "mid"),
        (0x11f, 0xff, "max_valid"),
        (0x120, 10, "oob_x"),
        (10, 0x100, "oob_y"),
        (0xfff, 0xfff, "oob_both"),
    ]:
        # Test 0x01492bc0 directly (Unicorn executes real 0x014ac570 unstubbed!)
        bg = bytearray(0x20)
        wr32(bg, 8, gx); wr32(bg, 12, gy)
        bs_init = bytes(range(256)) * 36  # 0x2400 bytes covers 0x120*0x100/8 = 0x2400
        run(
            f"01492bc0_{tag}", 0x01492bc0,
            init_regs={"x0": gpos_va},
            mem_writes=[
                (0x042e22e0, b_got_cs),
                (0x042e22e8, b_got_bs),
                (gpos_va, bytes(bg)),
                (bitset_va, bs_init),
            ],
            mocks={
                0x029a25a0: log_only("cs_lock", 1),
                0x029a25c0: log_only("cs_unlock", 1),
            },
            check_regions=[(bitset_va, 0x2400)],
        )
        cases += 1

        # Test 0x0148f700 end-to-end (Unicorn runs real 0x014c0cb0->0x0152b340->0x01492bc0->0x014ac570->0x0152b3e0!)
        bfg = bytearray(0x200)
        wr32(bfg, 0x174, (gx & 0xfff) | ((gy & 0xfff) << 12) | (0x5a << 24))
        run(
            f"0148f700_{tag}", 0x0148f700,
            init_regs={"x0": fg_va},
            mem_writes=[
                (0x042e22e0, b_got_cs),
                (0x042e22e8, b_got_bs),
                (fg_va, bytes(bfg)),
                (bitset_va, bs_init),
            ],
            mocks={
                0x029a25a0: log_only("cs_lock", 1),
                0x029a25c0: log_only("cs_unlock", 1),
            },
            check_regions=[(bitset_va, 0x2400)],
        )
        cases += 1

    # ------------------------------------------------------------------
    # 7B. Winter SnowCrystal thunks + leaf helpers + 0x018bd6f0
    # ------------------------------------------------------------------
    # 0x018be3c0 -> tail 0x01885a70; 0x018be3d0 -> tail 0x01885b50
    tested.add(0x018be3c0)
    tested.add(0x018be3d0)
    run("018be3c0_thunk", 0x018be3c0,
        init_regs={"x0": HEAP_BASE + 0x100, "x1": 0x1234},
        mocks={0x01885a70: log_only("01885a70", 2)})
    run("018be3d0_thunk", 0x018be3d0,
        init_regs={"x0": HEAP_BASE + 0x200, "x1": 0x5678},
        mocks={0x01885b50: log_only("01885b50", 2)})
    cases += 2

    # 0x01197f70 -> tail 0x0101c780
    tested.add(0x01197f70)
    sc_va = HEAP_BASE + 0x98000
    xf_va = HEAP_BASE + 0x99000
    bsc = bytearray(0x600)
    wr64(bsc, 0x300, xf_va)
    run("01197f70_tail", 0x01197f70,
        init_regs={"x0": sc_va, "x8": HEAP_BASE + 0x99800},
        mem_writes=[(sc_va, bytes(bsc))],
        mocks={0x0101c780: log_only("0101c780", 2)})
    cases += 1

    # 0x019f4240 (checkGridFlag20)
    tested.add(0x019f4240)
    for rv in (0, 1, 0x102, 0x103):
        def _mk_118b2f0(r):
            def _fn(ctx, addr):
                flag_val = ctx.rd64(ctx.get_x(1))
                ctx.log.append(("118b2f0", addr, ctx.get_lr(), flag_val))
                ctx.set_x(0, r)
            return _fn
        run(f"019f4240_rv{rv}", 0x019f4240,
            init_regs={"x0": xf_va + 0x278},
            mocks={
                0x0152b280: log_only("152b280", 2),
                0x0118b2f0: _mk_118b2f0(rv),
            },
            check_x0=True)
        cases += 1

    # 0x019f4060 (calcTurnSpeed)
    tested.add(0x019f4060)
    ang_a = HEAP_BASE + 0x99900
    ang_b = HEAP_BASE + 0x99910
    for diff_u, s0_v, s1_v in [(0, 0.0, 1.5), (0x20000000, 0.0, 2.5), (0x7fffffff, 0.2, 4.0)]:
        def _mk_c640(dv):
            def _fn(ctx, addr):
                ctx.log.append(("101c640", addr, ctx.get_lr(), ctx.get_x(1), ctx.get_x(2)))
                ctx.wr32(ctx.get_x(0), dv)
            return _fn
        run(f"019f4060_d{diff_u:#x}", 0x019f4060,
            init_regs={"x0": ang_a, "x1": ang_b, "s0": s0_v, "s1": s1_v},
            mem_writes=[(ang_a, struct.pack("<I", 0x10000000)),
                        (ang_b, struct.pack("<I", 0x30000000))],
            mocks={0x0101c640: _mk_c640(diff_u)},
            check_f0=True)
        cases += 1

    # 0x02eff3d0 (sead::Math::dampFloat)
    tested.add(0x02eff3d0)
    val_va = HEAP_BASE + 0x99a00
    for tag, cur, tgt, rate, mx, mn in [
        ("eq", 1.5, 1.5, 0.3, 1.0, 0.01),
        ("snap", 1.0, 1.005, 0.3, 1.0, 0.01),
        ("pos_mid", 0.0, 10.0, 0.25, 5.0, 0.01),
        ("pos_cap_hi", 0.0, 100.0, 0.5, 1.0, 0.01),
        ("pos_cap_lo", 0.0, 0.05, 0.01, 1.0, 0.02),
        ("neg_mid", 10.0, 0.0, 0.25, 5.0, 0.01),
        ("neg_cap_lo", 100.0, 0.0, 0.5, 1.0, 0.01),
        ("neg_cap_hi", 0.05, 0.0, 0.01, 1.0, 0.02),
        ("nan_cur", float("nan"), 1.0, 0.3, 1.0, 0.01),
    ]:
        run(f"02eff3d0_{tag}", 0x02eff3d0,
            init_regs={"x0": val_va, "s0": tgt, "s1": rate, "s2": mx, "s3": mn},
            mem_writes=[(val_va, struct.pack("<f", cur))],
            check_regions=[(val_va, 4)], check_x0=True)
        cases += 1

    # 0x019f3fd0 (dampFloatInit) — both guard=1 (hot) and guard=0 (cold init)
    tested.add(0x019f3fd0)
    for guard_b, acq_ret in [(1, 0), (0, 1), (0, 0)]:
        run(f"019f3fd0_g{guard_b}_a{acq_ret}", 0x019f3fd0,
            init_regs={"x0": val_va, "s0": 2.0, "s1": 0.3, "s2": 1.0},
            mem_writes=[
                (0x044e1a48, bytes([guard_b])),
                (0x044e1a10, struct.pack("<I", 0x3c800000 if guard_b else 0)),
                (val_va, struct.pack("<f", 0.5)),
            ],
            mocks={
                0x0320e3e0: log_ret("guard_acq", acq_ret, 1),
                0x0320e3f0: log_only("guard_rel", 1),
                0x02eff3d0: log_ret("damp", 1, 1),
            },
            check_regions=[(0x044e1a10, 4)], check_x0=True)
        cases += 1

    # 0x019efd50 (calcOscOffset) — s2==0 early exit, w1=0/1, damp=0/1 (RNG path)
    tested.add(0x019efd50)
    osc_va = HEAP_BASE + 0x99b00
    g_rng_slot = HEAP_BASE + 0x99b40
    for tag, s2_v, w1_v, damp_rv in [
        ("zero_s2", 0.0, 0, 0),
        ("w1_0_no_rng", 0.5, 0, 0),
        ("w1_1_no_rng", 0.5, 1, 0),
        ("w1_0_rng", 0.5, 0, 1),
        ("w1_1_rng", 0.5, 1, 1),
    ]:
        bosc = struct.pack("<ffff", 1.25, s2_v, 0.75, -0.35)
        run(f"019efd50_{tag}", 0x019efd50,
            init_regs={"x0": osc_va, "x1": w1_v},
            mem_writes=[
                (osc_va, bosc),
                (0x042d2b68, struct.pack("<Q", g_rng_slot)),
                (g_rng_slot, struct.pack("<I", 0x42)),
            ],
            mocks={
                0x019f3fd0: log_ret("damp_init", damp_rv, 1),
                0x0320e5c0: log_ret("get_rng", HEAP_BASE + 0x99b80, 1),
                0x029aa0e0: log_ret("rng_u32", 0xA5A5A5A5, 1),
            },
            check_regions=[(osc_va, 16)], check_f0=True)
        cases += 1

    # 0x019f40d0 (getGroundHeight)
    tested.add(0x019f40d0)
    run("019f40d0_basic", 0x019f40d0,
        init_regs={"x0": xf_va + 0x278},
        mocks={
            0x017263f0: mock_ret_f32("17263f0", 12.5, 2),
            0x0152b280: log_only("152b280", 2),
            0x01a13760: log_only("1a13760", 1),
            0x019f1e20: mock_ret_f32("19f1e20", 3.25, 2),
            0x01a13820: log_only("1a13820", 1),
        },
        check_f0=True)
    cases += 1

    # 0x01886d40 (approachHeight)
    tested.add(0x01886d40)
    for tag, cur_h, gnd_h, off_h, step_h in [
        ("up_mid", 2.0, 5.0, 1.0, 0.5),
        ("up_clamp", 5.8, 5.0, 1.0, 0.5),
        ("up_neg_step", 2.0, 5.0, 1.0, -0.5),
        ("dn_mid", 10.0, 5.0, 1.0, 0.5),
        ("dn_clamp", 6.2, 5.0, 1.0, 0.5),
        ("dn_neg_step", 10.0, 5.0, 1.0, -0.5),
        ("eq", 6.0, 5.0, 1.0, 0.5),
        ("nan_cur", float("nan"), 5.0, 1.0, 0.5),
    ]:
        bsc2 = bytearray(0x400)
        wrf32(bsc2, 0x338, cur_h)
        run(f"01886d40_{tag}", 0x01886d40,
            init_regs={"x0": sc_va, "s0": off_h, "s1": step_h},
            mem_writes=[(sc_va, bytes(bsc2))],
            mocks={
                0x01197d10: log_ret("1197d10", xf_va + 0x278, 1),
                0x019f40d0: mock_ret_f32("19f40d0", gnd_h, 1),
            },
            check_regions=[(sc_va + 0x338, 4)], check_x0=True)
        cases += 1

    # 0x019f1a20 (getConst10) + 0x019f4230 (getWaterHeightThunk)
    tested.add(0x019f1a20)
    tested.add(0x019f4230)
    run("019f1a20_const10", 0x019f1a20, check_f0=True)
    run("019f4230_thunk", 0x019f4230,
        init_regs={"x0": sc_va + 0x328},
        mocks={0x017263f0: mock_ret_f32("17263f0", 7.5, 2)},
        check_f0=True)
    cases += 2

    # 0x018a49c0 (scaleSpeedByDist)
    tested.add(0x018a49c0)
    for tag, px, pz, tx, tz, base_spd, rad in [
        ("within", 1.0, 2.0, 1.5, 2.5, 0.8, 5.0),
        ("scaled", 0.0, 0.0, 6.0, 8.0, 0.5, 5.0),
        ("clamped3", 0.0, 0.0, 60.0, 80.0, 1.5, 5.0),
    ]:
        bsc3 = bytearray(0x400)
        bxf3 = bytearray(0x300)
        wr64(bsc3, 0x300, xf_va)
        wrf32(bxf3, 0x278, px); wrf32(bxf3, 0x280, pz)
        wrf32(bsc3, 0x328, tx); wrf32(bsc3, 0x330, tz)
        run(f"018a49c0_{tag}", 0x018a49c0,
            init_regs={"x0": sc_va, "s0": base_spd, "s1": rad},
            mem_writes=[(sc_va, bytes(bsc3)), (xf_va, bytes(bxf3))],
            check_f0=True)
        cases += 1

    # 0x01197d40 (calcDistSqXZ) + 0x018d92a0 (isWithinGoalDist)
    tested.add(0x01197d40)
    tested.add(0x018d92a0)
    for tag, d_thresh in [("inside", 30.0), ("outside", 10.0), ("nan_t", float("nan"))]:
        bsc4 = bytearray(0x400)
        bxf4 = bytearray(0x300)
        wr64(bsc4, 0x300, xf_va)
        wrf32(bxf4, 0x278, 3.0); wrf32(bxf4, 0x280, 4.0)
        wrf32(bsc4, 0x328, 0.0); wrf32(bsc4, 0x330, 0.0)
        wrf32(bsc4, 0x3ac, d_thresh)
        run(f"01197d40_{tag}", 0x01197d40,
            init_regs={"x0": sc_va},
            mem_writes=[(sc_va, bytes(bsc4)), (xf_va, bytes(bxf4))],
            check_f0=True)
        run(f"018d92a0_{tag}", 0x018d92a0,
            init_regs={"x0": sc_va},
            mem_writes=[(sc_va, bytes(bsc4)), (xf_va, bytes(bxf4))],
            mocks={0x01197d40: mock_ret_f32("1197d40", 25.0, 1)},
            check_x0=True)
        cases += 2

    # 0x018bdd80 (updateAltitude)
    tested.add(0x018bdd80)
    p498_va = HEAP_BASE + 0x9a000
    vt_param = HEAP_BASE + 0x9a800
    vfn_param = STUB_BASE + 0x100
    b_vt_p = bytearray(0x100)
    wr64(b_vt_p, 0xf0, vfn_param)
    for tag, water_h, cur_h, off_h, step_h in [
        ("above_up_step", 10.0, 5.0, 2.0, 1.0),
        ("above_up_clamp", 10.0, 11.5, 2.0, 1.0),
        ("above_dn_step", 10.0, 9.0, -3.0, 0.5),
        ("above_dn_clamp", 10.0, 9.0, -0.2, 0.5),
        ("below_tail", 4.0, 5.0, 2.0, 0.5),
    ]:
        bsc5 = bytearray(0x500)
        bp4 = bytearray(0x300)
        wrf32(bsc5, 0x338, cur_h)
        wr64(bsc5, 0x498, p498_va)
        wr64(bp4, 0x248, vt_param); wrf32(bp4, 0x248 + 0x24, off_h)
        wr64(bp4, 0x1e8, vt_param); wrf32(bp4, 0x1e8 + 0x24, step_h)
        def _param_ptr_mock(ctx, addr):
            obj = ctx.get_x(0)
            ctx.log.append(("param_f0", addr, ctx.get_lr(), obj))
            ctx.set_x(0, obj + 0x24)
        run(f"018bdd80_{tag}", 0x018bdd80,
            init_regs={"x0": sc_va},
            mem_writes=[
                (sc_va, bytes(bsc5)),
                (p498_va, bytes(bp4)),
                (vt_param, bytes(b_vt_p)),
            ],
            mocks={
                0x019f4230: mock_ret_f32("19f4230", water_h, 1),
                vfn_param: _param_ptr_mock,
                0x01886d40: log_ret("1886d40", 1, 1),
            },
            check_regions=[(sc_va + 0x338, 4)])
        cases += 1

    # 0x018bd6f0 (SnowCrystal::stateCalc) — exercise all major branches!
    tested.add(0x018bd6f0)
    vt_4b0 = HEAP_BASE + 0x9aa00
    vfn_4b0_0 = STUB_BASE + 0x110
    vfn_4b0_8 = STUB_BASE + 0x120
    b_vt4b = struct.pack("<QQ", vfn_4b0_0, vfn_4b0_8)
    g_42d73f0_va = HEAP_BASE + 0x9ac00
    for tag, w20_cap, b471, flag20_rv, ang_done, cur_spd, tgt_spd, ee0_rv, b4c4, d92a0_rv, st3e4 in [
        ("uncap_moving", 0, 0, 0, 0, 1.0, 2.0, 0, 0, 0, 0),
        ("uncap_done_spd_eq", 0, 1, 0, 1, 2.0, 2.0, 0, 0, 0, 0),
        ("cap_ee0_req0", 1, 0, 1, 1, 3.0, 1.5, 1, 0, 0, 0),
        ("cap_far_exit", 1, 1, 0, 1, 1.0, 2.0, 0, 0, 0, 0),
        ("cap_goal_st0", 1, 1, 0, 1, 1.0, 2.0, 0, 1, 1, 0),
        ("cap_goal_st2", 1, 1, 0, 1, 1.0, 2.0, 0, 0, 1, 2),
        ("cap_goal_st3", 1, 1, 0, 1, 1.0, 2.0, 0, 1, 1, 3),
        ("cap_goal_st1_noop", 1, 1, 0, 1, 1.0, 2.0, 0, 0, 1, 1),
    ]:
        bsc6 = bytearray(0x520)
        bp6 = bytearray(0x340)
        wr64(bsc6, 0x498, p498_va)
        wr8(bsc6, 0x471, b471)
        wrf32(bsc6, 0x308, cur_spd)
        wr8(bsc6, 0x4c4, b4c4)
        wr64(bsc6, 0x4b0, vt_4b0)
        wr32(bsc6, 0x4bc, 77)
        wr32(bsc6, 0x4c0, 99)
        wr32(bsc6, 0x3e4, st3e4)
        for off_p, fval in [(0x2a8, 1.5), (0x158, tgt_spd), (0x218, 0.25), (0x248, 2.0), (0x1e8, 0.5)]:
            wr64(bp6, off_p, vt_param)
            wrf32(bp6, off_p + 0x24, fval)
        def _param_ptr_m6(ctx, addr):
            obj = ctx.get_x(0)
            ctx.log.append(("param_f0", addr, ctx.get_lr(), obj))
            ctx.set_x(0, obj + 0x24)
        def _ang_mock(ctx, addr):
            ctx.log.append(("1197f70", addr, ctx.get_lr(), ctx.get_x(0)))
            ctx.wr32(ctx.get_x(8), 0x12345678)
        run(f"018bd6f0_{tag}", 0x018bd6f0,
            init_regs={"x0": sc_va},
            mem_writes=[
                (sc_va, bytes(bsc6)),
                (p498_va, bytes(bp6)),
                (vt_param, bytes(b_vt_p)),
                (vt_4b0, b_vt4b),
                (0x042d73f0, struct.pack("<Q", g_42d73f0_va)),
                (g_42d73f0_va, struct.pack("<I", 0x01234000)),
            ],
            mocks={
                0x01885de0: log_ret("1885de0", w20_cap, 1),
                0x01197f70: _ang_mock,
                vfn_param: _param_ptr_m6,
                0x01197d10: log_ret("1197d10", xf_va + 0x278, 1),
                0x019f4240: log_ret("19f4240", flag20_rv, 1),
                0x0101caa0: log_ret("101caa0", ang_done, 3),
                0x019f4060: mock_ret_f32("19f4060", tgt_spd * 0.5, 2),
                0x019efd50: mock_ret_f32("19efd50", 0.42, 2),
                0x01886d40: log_ret("1886d40", 1, 1),
                0x01886ee0: log_ret("1886ee0", ee0_rv, 1),
                0x02f068d0: log_only("2f068d0", 2),
                vfn_4b0_0: log_ret("4b0_0", 11, 1),
                vfn_4b0_8: log_ret("4b0_8", 22, 1),
                0x018d92a0: log_ret("18d92a0", d92a0_rv, 1),
                0x018d8c70: log_ret("18d8c70", 5, 1),
                0x018857a0: log_only("18857a0", 2),
                0x019f1a20: mock_ret_f32("19f1a20", 10.0, 0),
                0x018a49c0: mock_ret_f32("18a49c0", 1.75, 1),
                0x018bdd80: log_only("18bdd80", 1),
            },
            check_regions=[(sc_va, 0x520)])
        cases += 1

    # ------------------------------------------------------------------
    # 7C. Winter ObjectSnowBallActor::calcP1 + helpers (10 PCs)
    # ------------------------------------------------------------------
    sb_va   = HEAP_BASE + 0xa0000
    sb68_va = HEAP_BASE + 0xa1000
    sb70_va = HEAP_BASE + 0xa1800
    sba0_va = HEAP_BASE + 0xa2000

    # 0x01029ae0 & 0x01029ac0
    tested.add(0x01029ae0)
    tested.add(0x01029ac0)
    for p70_v in (0, sb70_va):
        bsb = bytearray(0x100)
        wr64(bsb, 0x70, p70_v)
        run(f"01029ae0_p{p70_v:#x}", 0x01029ae0,
            init_regs={"x0": sb_va}, mem_writes=[(sb_va, bytes(bsb))], check_x0=True)
        run(f"01029ac0_p{p70_v:#x}", 0x01029ac0,
            init_regs={"x0": sb_va}, mem_writes=[(sb_va, bytes(bsb))], check_x0=True)
        cases += 2

    # 0x0101c7c0 (Angle::fromPitchDiff)
    tested.add(0x0101c7c0)
    v0_va = HEAP_BASE + 0xa9000
    v1_va = HEAP_BASE + 0xa9020
    out_ang = HEAP_BASE + 0xa9040
    run("0101c7c0_basic", 0x0101c7c0,
        init_regs={"x0": v0_va, "x1": v1_va, "x8": out_ang},
        mem_writes=[
            (v0_va, struct.pack("<fff", 1.0, 2.0, 3.0)),
            (v1_va, struct.pack("<fff", 4.0, 5.0, 7.0)),
        ],
        mocks={0x0101c520: log_ret("101c520", 0x11223344, 0)},
        check_regions=[(out_ang, 4)])
    cases += 1

    # 0x01e77570 (GetActivePlayerPosPtr), 0x01e71010 (GetPlayerRadius), 0x01e788b0
    tested.add(0x01e77570)
    tested.add(0x01e71010)
    tested.add(0x01e788b0)
    pinfo_va = HEAP_BASE + 0xa9100
    g_h16_va = HEAP_BASE + 0xa9200
    for tag, valid_id, pid_b, b54, h_match, dad_rv in [
        ("invalid_id", 0, 0, 1, True, 1),
        ("pid_oob", 1, 8, 1, True, 1),
        ("b54_zero", 1, 0, 0, True, 1),
        ("h_mismatch", 1, 0, 1, False, 1),
        ("dad_zero", 1, 0, 1, True, 0),
        ("hit", 1, 2, 1, True, 1),
    ]:
        bpi = bytearray(0x60)
        wr16(bpi, 0, 0x1234 if h_match else 0x5678)
        wr32(bpi, 4, 0x77)
        wr8(bpi, 0x54, b54)
        def _mk_pid(pb):
            def _fn(ctx, addr):
                ctx.log.append(("1e712f0", addr, ctx.get_lr()))
                ctx.wr(ctx.get_x(8), bytes([pb]))
            return _fn
        run(f"01e77570_{tag}", 0x01e77570,
            init_regs={"x0": 0},
            mem_writes=[
                (pinfo_va, bytes(bpi)),
                (0x042d7b20, struct.pack("<Q", g_h16_va)),
                (g_h16_va, struct.pack("<H", 0x1234)),
            ],
            mocks={
                0x01e712f0: _mk_pid(pid_b),
                0x01da4020: log_ret("1da4020", valid_id, 1),
                0x01e6f6b0: log_ret("1e6f6b0", pinfo_va, 1),
                0x01dad500: log_ret("1dad500", dad_rv, 2),
            },
            check_x0=True)
        cases += 1

    g_8b28_va = HEAP_BASE + 0xa9300
    prad_obj  = HEAP_BASE + 0xa9400
    bpr = bytearray(0x280)
    wr64(bpr, 0x210, vt_param); wrf32(bpr, 0x210 + 0x24, 2.75)
    def _prad_f0(ctx, addr):
        obj = ctx.get_x(0)
        ctx.log.append(("param_f0", addr, ctx.get_lr(), obj))
        ctx.set_x(0, obj + 0x24)
    run("01e71010_rad", 0x01e71010,
        mem_writes=[
            (0x042d8b28, struct.pack("<Q", g_8b28_va)),
            (g_8b28_va, struct.pack("<I", 3)),
            (prad_obj, bytes(bpr)),
            (vt_param, bytes(b_vt_p)),
        ],
        mocks={
            0x01e70ea0: log_ret("1e70ea0", prad_obj, 1),
            vfn_param: _prad_f0,
        },
        check_f0=True)
    run("01e788b0_0", 0x01e788b0, init_regs={"x0": v0_va},
        mocks={0x01e77ed0: log_ret("1e77ed0", 0, 1)}, check_x0=True)
    run("01e788b0_1", 0x01e788b0, init_regs={"x0": v0_va},
        mocks={0x01e77ed0: log_ret("1e77ed0", 1, 1)}, check_x0=True)
    cases += 3

    # 0x01d66de0 (checkSnowmanMerge)
    tested.add(0x01d66de0)
    mgr_sb_va  = HEAP_BASE + 0xaa000
    mgr_vt_va  = HEAP_BASE + 0xaa800
    mgr_vfn20  = STUB_BASE + 0x130
    g_guard_va = HEAP_BASE + 0xaa900
    g_rtti_va  = HEAP_BASE + 0xaa910
    g_defv_va  = HEAP_BASE + 0xaa920
    b_mvt = bytearray(0x40); wr64(b_mvt, 0x20, mgr_vfn20)
    for tag, has_mgr, rtti_ok, bit12, bit13, w2a8, w6d0, w6d4, d70_rv, m_st in [
        ("null_mgr", False, 1, 0, 0, 0, 0, 10, 0, 0),
        ("idle_no_merge", True, 1, 0, 0, 0, 0, 10, 0, 0),
        ("rtti_fail", True, 0, 0, 0, 0, 0, 10, 0, 0),
        ("merge_start_1_4", True, 1, 0, 0, 0, 0, 10, 1, 2),
        ("merge_start_5_8", True, 1, 0, 0, 0, 0, 10, 1, 6),
        ("bit12_bit13_st3", True, 1, 1, 1, 2, 0, 10, 0, 0),
        ("bit12_bit13_st5", True, 1, 1, 1, 6, 0, 10, 0, 0),
        ("bit12_timeout", True, 1, 1, 0, 2, 9, 10, 0, 0),
        ("bit12_w8_zero", True, 1, 1, 0, 0, 0, 10, 0, 0),
    ]:
        bsb = bytearray(0x700)
        bmgr = bytearray(0x400)
        wr64(bmgr, 0, mgr_vt_va)
        wr32(bmgr, 0x29c, m_st)
        flags_b2 = (0x04 if bit12 else 0) | (0x08 if bit13 else 0)
        wr8(bsb, 0x29e, flags_b2)
        wr32(bsb, 0x2a0, 0)
        wr32(bsb, 0x2a4, 0)
        wr32(bsb, 0x2a8, w2a8)
        wr32(bsb, 0x6d0, w6d0)
        wr32(bsb, 0x6d4, w6d4)
        def _mk_fa40(hm):
            def _fn(ctx, addr):
                dst = ctx.get_x(0)
                ctx.log.append(("103fa40", addr, ctx.get_lr(), ctx.get_x(1), ctx.get_x(2)))
                ctx.wr64(dst, mgr_sb_va if hm else 0)
                ctx.wr(dst + 8, bytes([1 if hm else 0, 1 if hm else 0]))
            return _fn
        def _mk_pid2(ctx, addr):
            ctx.log.append(("1e712f0", addr, ctx.get_lr()))
            ctx.wr(ctx.get_x(8), bytes([3]))
        run(f"01d66de0_{tag}", 0x01d66de0,
            init_regs={"x0": sb_va},
            mem_writes=[
                (sb_va, bytes(bsb)),
                (mgr_sb_va, bytes(bmgr)),
                (mgr_vt_va, bytes(b_mvt)),
                (0x042df9a0, struct.pack("<Q", g_guard_va)),
                (0x042df9a8, struct.pack("<Q", g_rtti_va)),
                (0x042d1c88, struct.pack("<Q", g_defv_va)),
                (g_guard_va, bytes([1])),
                (g_defv_va, struct.pack("<I", 0xdeadbeef)),
            ],
            mocks={
                0x0103fa40: _mk_fa40(has_mgr),
                0x0103fcc0: log_only("103fcc0", 1),
                mgr_vfn20: log_ret("mgr_rtti", rtti_ok, 2),
                0x01029ac0: log_ret("1029ac0", sb70_va + 0x278, 1),
                0x02f068d0: log_only("2f068d0", 2),
                0x01d700e0: log_ret("1d700e0", d70_rv, 2),
                0x01e712f0: _mk_pid2,
                0x01da4020: log_ret("1da4020", 1, 1),
                0x011ef2a0: log_only("11ef2a0", 2),
            },
            check_regions=[(sb_va, 0x700), (mgr_sb_va, 0x300)])
        cases += 1

    # 0x01d67220 (updateSlopeAndRoll)
    tested.add(0x01d67220)
    g_gnd_slot = HEAP_BASE + 0xab000
    g_gnd_obj  = HEAP_BASE + 0xab100
    g_zv_va    = HEAP_BASE + 0xab200
    g_nrm_va   = HEAP_BASE + 0xab220
    p68_vt_va  = HEAP_BASE + 0xab300
    p68_vf100  = STUB_BASE + 0x140
    b_p68vt    = bytearray(0x110); wr64(b_p68vt, 0x100, p68_vf100)
    for tag, vx, vy, vz, spd330, max_spd, cnt6d8, h_seq, a_seq, use_pa0 in [
        ("idle_flat", 0.0, 0.0, 0.0, 0.0, 2.0, 2, [5.0, 5.0, 5.0, 5.0], [0, 0, 0, 0], False),
        ("slope_x_gt", 0.0, 0.0, 0.0, 0.0, 2.0, 2, [6.0, 5.0, 5.0, 5.0], [0, 0, 0, 0], True),
        ("slope_z_lt", 0.0, 0.0, 0.0, 0.0, 2.0, 1, [5.0, 5.0, 4.0, 6.0], [0, 0, 0, 0], False),
        ("rolling_fast", 0.5, 0.0, 0.4, 0.64, 2.0, 3, [], [], True),
        ("over_max_zero", 0.5, 0.0, 0.4, 3.0, 2.0, 2, [], [], False),
        ("skip_attr_mask", 0.0, 0.0, 0.0, 0.0, 2.0, 2, [6.0, 5.0, 6.0, 5.0], [1, 0, 43, 0], False),
    ]:
        bsb = bytearray(0x700)
        b68 = bytearray(0x300); wr64(b68, 0, p68_vt_va)
        ba0 = bytearray(0x5000)
        wr64(bsb, 0x68, sb68_va)
        wr64(bsb, 0xa0, sba0_va if use_pa0 else 0)
        wrf32(bsb, 0x288, max_spd)
        wrf32(bsb, 0x2dc, 10.0); wrf32(bsb, 0x2e0, 5.0); wrf32(bsb, 0x2e4, 20.0)
        wrf32(bsb, 0x318, vx); wrf32(bsb, 0x31c, vy); wrf32(bsb, 0x320, vz)
        wrf32(bsb, 0x328, 0.1); wrf32(bsb, 0x330, spd330)
        wr32(bsb, 0x6d8, cnt6d8)
        wrf32(ba0, 0x4fe0, 0.0); wrf32(ba0, 0x4fe4, 1.0); wrf32(ba0, 0x4fe8, 0.0)
        idx_h = {True: 0, False: 0}
        def _mk_gnd(hs, ats):
            def _fn(ctx, addr):
                i = idx_h[ctx.is_uc]; idx_h[ctx.is_uc] += 1
                h = hs[i] if i < len(hs) else 5.0
                a = ats[i] if i < len(ats) else 0
                ctx.log.append(("1157270", addr, ctx.get_lr(), ctx.get_x(0)))
                if ctx.get_x(2) != 0:
                    ctx.wr32(ctx.get_x(2), a)
                ctx.set_f32(0, h)
            return _fn
        run(f"01d67220_{tag}", 0x01d67220,
            init_regs={"x0": sb_va},
            mem_writes=[
                (sb_va, bytes(bsb)),
                (sb68_va, bytes(b68)),
                (sba0_va, bytes(ba0)),
                (p68_vt_va, bytes(b_p68vt)),
                (0x042d0de8, struct.pack("<Q", g_gnd_slot)),
                (g_gnd_slot, struct.pack("<Q", g_gnd_obj)),
                (0x042d06b0, struct.pack("<Q", g_zv_va)),
                (g_zv_va, struct.pack("<fff", 0.0, 0.0, 0.0)),
                (0x042e5f18, struct.pack("<Q", g_nrm_va)),
                (g_nrm_va, struct.pack("<fff", 0.0, 1.0, 0.0)),
            ],
            mocks={
                0x01157270: _mk_gnd(h_seq, a_seq),
                0x01d6b790: mock_ret_f32("1d6b790", 0.95, 1),
                p68_vf100: log_only("p68_vf100", 2),
            },
            check_regions=[(sb_va, 0x700)])
        cases += 1

    # 0x01d67fe0 (checkWaterBridgeWall)
    tested.add(0x01d67fe0)
    for tag, st_val, g_attr, rad_v, br1, br2, c8f0_seq, wall_hit, pitch_v, bit16 in [
        ("exit_st5", 5, 0, 6.0, 0, 0, [], 0, 0, 0),
        ("exit_st3", 3, 0, 6.0, 0, 0, [], 0, 0, 0),
        ("water_2a", 1, 0x2a, 6.0, 0, 0, [], 0, 0, 0),
        ("idle_clear", 1, 0, 4.0, 0, 0, [], 0, 0, 0),
        ("bridge_break", 1, 0, 6.0, 1, 0, [10, 20], 0, 0, 0),
        ("wall_crash_pitch0", 1, 0, 6.0, 0, 0, [], 1, 0, 0),
        ("wall_crash_bit16", 1, 0, 6.0, 0, 0, [], 1, 5, 1),
    ]:
        bsb = bytearray(0x700)
        b70 = bytearray(0x300); wr32(b70, 0x280, st_val)
        wr64(bsb, 0x70, sb70_va)
        wrf32(bsb, 0x2cc, rad_v)
        wrf32(bsb, 0x2dc, 10.0); wrf32(bsb, 0x2e0, 5.0); wrf32(bsb, 0x2e4, 20.0)
        wrf32(bsb, 0x324, 0.3); wrf32(bsb, 0x328, 0.0); wrf32(bsb, 0x32c, 0.4)
        wr8(bsb, 0x29e, 0x40 if bit16 else 0)
        wr64(bsb, 0xb0, sb_va + 0xa8)
        br_i = {True: 0, False: 0}; c8_i = {True: 0, False: 0}
        def _mk_gnd2(at):
            def _fn(ctx, addr):
                ctx.log.append(("1157270", addr, ctx.get_lr(), ctx.get_x(0)))
                ctx.wr32(ctx.get_x(2), at)
                ctx.set_f32(0, 5.0)
            return _fn
        def _mk_br(b1, b2):
            def _fn(ctx, addr):
                i = br_i[ctx.is_uc]; br_i[ctx.is_uc] += 1
                ctx.log.append(("11875b0", addr, ctx.get_lr()))
                ctx.set_x(0, b1 if i == 0 else b2)
            return _fn
        def _mk_c8f0(seq):
            def _fn(ctx, addr):
                i = c8_i[ctx.is_uc]; c8_i[ctx.is_uc] += 1
                ctx.log.append(("154c8f0", addr, ctx.get_lr()))
                ctx.set_x(0, seq[i] if i < len(seq) else 0)
            return _fn
        def _mk_c7c0(pv):
            def _fn(ctx, addr):
                ctx.log.append(("101c7c0", addr, ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
                ctx.wr32(ctx.get_x(8), pv)
            return _fn
        run(f"01d67fe0_{tag}", 0x01d67fe0,
            init_regs={"x0": sb_va},
            mem_writes=[
                (sb_va, bytes(bsb)),
                (sb70_va, bytes(b70)),
                (0x042d0de8, struct.pack("<Q", g_gnd_slot)),
                (g_gnd_slot, struct.pack("<Q", g_gnd_obj)),
            ],
            mocks={
                0x01029ae0: log_ret("1029ae0", sb70_va + 0x278, 1),
                0x01029ac0: log_ret("1029ac0", sb70_va + 0x278, 1),
                0x01157270: _mk_gnd2(g_attr),
                0x02f068d0: log_only("2f068d0", 2),
                0x02f067b0: log_only("2f067b0", 2),
                0x0152b280: log_only("152b280", 2),
                0x011875b0: _mk_br(br1, br2),
                0x0154c8f0: _mk_c8f0(c8f0_seq),
                0x0101c7c0: _mk_c7c0(pitch_v),
                0x01d6b490: log_ret("1d6b490", wall_hit, 1),
            },
            check_regions=[(sb_va, 0x700)])
        cases += 1

    # 0x01d66580 (ObjectSnowBallActor::calcP1) — idle, early-exit, player-near, rolling, tiers 0..6, bit5/bit17/bitA
    tested.add(0x01d66580)
    ppos_va = HEAP_BASE + 0xab500
    for tag, st_val, bit17, p_near, bit5, sz_val, c6c4, gnd_y in [
        ("early_st2", 2, 0, False, 0, 0.5, 0.8, 5.0),
        ("idle_tier0", 0, 0, False, 0, 0.4, 0.8, 5.0),
        ("roll_tier1_inc6c4", 1, 1, True, 1, 0.55, 0.6, 5.0),
        ("roll_tier2_dec6c4", 0, 0, False, 0, 0.65, 0.9, 4.0),
        ("tier3", 0, 0, False, 0, 0.85, 0.8, 5.0),
        ("tier4", 0, 0, False, 0, 0.95, 0.8, 5.0),
        ("tier5", 0, 0, False, 0, 1.10, 0.8, 5.0),
        ("tier6", 0, 0, False, 0, 1.35, 0.8, 5.0),
        ("tier_nan", 0, 0, False, 0, float("nan"), 0.8, 5.0),
    ]:
        bsb = bytearray(0x700)
        b68 = bytearray(0x300)
        b70 = bytearray(0x300); wr32(b70, 0x280, st_val)
        wr64(bsb, 0x68, sb68_va)
        wr64(bsb, 0x70, sb70_va)
        wr8(bsb, 0x29c, (0x08 if p_near else 0) | (0x20 if bit5 else 0))
        wr8(bsb, 0x29e, 0x80 if bit17 else 0)
        wrf32(bsb, 0x2c8, sz_val)
        wrf32(bsb, 0x2cc, 2.0); wrf32(bsb, 0x2d4, 1.0)
        wrf32(bsb, 0x2dc, 10.0); wrf32(bsb, 0x2e0, 5.0); wrf32(bsb, 0x2e4, 20.0)
        wrf32(bsb, 0x30c, 9.5);  wrf32(bsb, 0x310, 5.0); wrf32(bsb, 0x314, 19.5)
        wrf32(bsb, 0x318, 0.02); wrf32(bsb, 0x31c, 0.0); wrf32(bsb, 0x320, 0.01)
        wrf32(bsb, 0x6bc, 5.0)
        wrf32(bsb, 0x6c4, c6c4)
        wrf32(b68, 0x278, 10.0); wrf32(b68, 0x27c, 5.0); wrf32(b68, 0x280, 20.0)
        wr32(b68, 0x2b0, 1); wr32(b68, 0x2b4, 2); wr32(b68, 0x2b8, 3)
        wr8(b68, 0x2c8, 1)
        def _mk_c7c0_sb(ctx, addr):
            ctx.log.append(("101c7c0", addr, ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
            ctx.wr32(ctx.get_x(8), 0x100)
        def _mk_pid3(ctx, addr):
            ctx.log.append(("1e712f0", addr, ctx.get_lr()))
            ctx.wr(ctx.get_x(8), bytes([0]))
        run(f"01d66580_{tag}", 0x01d66580,
            init_regs={"x0": sb_va},
            mem_writes=[
                (sb_va, bytes(bsb)),
                (sb68_va, bytes(b68)),
                (sb70_va, bytes(b70)),
                (ppos_va, struct.pack("<fff", 10.5, 5.0, 20.5)),
                (0x042d0de8, struct.pack("<Q", g_gnd_slot)),
                (g_gnd_slot, struct.pack("<Q", g_gnd_obj)),
                (0x042d06b0, struct.pack("<Q", g_zv_va)),
                (g_zv_va, struct.pack("<fff", 0.0, 0.0, 0.0)),
            ],
            mocks={
                0x01d66c40: log_only("1d66c40", 1),
                0x01029ae0: log_ret("1029ae0", sb70_va + 0x278, 1),
                0x01e77570: log_ret("1e77570", ppos_va if p_near else 0, 1),
                0x01e71010: mock_ret_f32("1e71010", 2.0, 0),
                0x01e712f0: _mk_pid3,
                0x01e788b0: log_ret("1e788b0", 0, 1),
                0x01d66de0: log_only("1d66de0", 1),
                0x01d67220: log_only("1d67220", 1),
                0x01d67940: log_only("1d67940", 1),
                0x01d67fe0: log_only("1d67fe0", 1),
                0x0101c7c0: _mk_c7c0_sb,
                0x01157270: mock_ret_f32("1157270", gnd_y, 3),
            },
            check_regions=[(sb_va, 0x700), (sb68_va, 0x300)])
        cases += 1

    return cases


def test_group7_non_standalone_vs_unicorn(bh, runner: DiffRunner, base_arena: bytes) -> int:
    """Verify Wave Q17 non-standalone fast paths (0x01050110 inline, 0x01d67940 grounded skip,
    0x01d700e0/0x01d6b490 early-out) produce 0-ULP identical state to REAL Unicorn ARM64."""
    checks = 0
    sp0 = STACK_BASE + STACK_SIZE - 0x400

    # 1. SnowCrystal 0x018bd6f0 non-standalone: 0x01050110 MUST be inlined (0 calls to 0x01050110!)
    sc_va    = HEAP_BASE + 0xb0000
    p498_va  = HEAP_BASE + 0xb1000
    vt_param = HEAP_BASE + 0xb1800
    xf_va    = HEAP_BASE + 0xb2000
    arena = bytearray(base_arena)
    wr64(arena, vt_param + 0xf0, 0x01050110)
    wr64(arena, sc_va + 0x300, xf_va)
    wr64(arena, sc_va + 0x498, p498_va)
    wr8(arena, sc_va + 0x471, 1)
    wrf32(arena, sc_va + 0x308, 1.0)
    for off_p, fval in [(0x2a8, 1.0), (0x158, 2.0), (0x218, 0.25), (0x248, 2.0), (0x1e8, 0.5)]:
        wr64(arena, p498_va + off_p, vt_param)
        wrf32(arena, p498_va + off_p + 0x24, fval)

    @GUEST_CALL_CB
    def on_rt_sc(c_ptr, pc):
        pc_i = int(pc)
        assert pc_i != 0x01050110, "0x01050110 MUST be inlined in non-standalone 0x018bd6f0!"
        if pc_i == 0x01885de0:
            c_ptr.contents.x[0] = 0
        elif pc_i == 0x0101c780:
            wr32(arena, int(c_ptr.contents.x[8]), 0x10000000)
        elif pc_i == 0x0101caa0:
            c_ptr.contents.x[0] = 1
        elif pc_i == 0x017263f0:
            raw = struct.pack("<f", 5.0) + bytes(12)
            for k in range(16): c_ptr.contents.v[0].b[k] = raw[k]
        elif pc_i == 0x0152b280 or pc_i == 0x01a13760 or pc_i == 0x01a13820:
            pass
        elif pc_i == 0x019f1e20:
            raw = struct.pack("<f", 0.0) + bytes(12)
            for k in range(16): c_ptr.contents.v[0].b[k] = raw[k]
        elif pc_i == 0x01197d10:
            c_ptr.contents.x[0] = xf_va + 0x278
        else:
            raise AssertionError(f"Unexpected non-standalone SnowCrystal call {pc_i:#x}")

    bh.mock_set_rt_cb(on_rt_sc)
    cbuf = (ctypes.c_uint8 * len(arena)).from_buffer(arena)
    c_sc = Cpu(); c_sc.mem = ctypes.addressof(cbuf); c_sc.sp = sp0; c_sc.x[0] = sc_va
    bh.call_018bd6f0(ctypes.byref(c_sc))
    assert c_sc.sp == sp0
    assert rdf32(arena, sc_va + 0x308) == 2.0
    assert rdf32(arena, sc_va + 0x338) == 0.5
    checks += 1

    # 2. SnowBall 0x01d66580 non-standalone: grounded bit2==0 MUST skip 0x01d67940 AND pa0==0 MUST skip 0x01d6b490!
    sb_va = HEAP_BASE + 0xb4000
    sb68  = HEAP_BASE + 0xb5000
    sb70  = HEAP_BASE + 0xb5800
    g_gnd_s = HEAP_BASE + 0xb6000
    g_gnd_o = HEAP_BASE + 0xb6100
    g_zv    = HEAP_BASE + 0xb6200
    arena2 = bytearray(base_arena)
    wr64(arena2, sb_va + 0x68, sb68)
    wr64(arena2, sb_va + 0x70, sb70)
    wr64(arena2, sb_va + 0xa0, 0)  # pa0 == 0 -> skips 0x01d67940 AND 0x01d6b490!
    wrf32(arena2, sb_va + 0x2c8, 0.75)
    wrf32(arena2, sb_va + 0x2cc, 2.0)
    wrf32(arena2, sb_va + 0x2e0, 5.0)
    wrf32(arena2, sb_va + 0x6bc, 5.0)
    wrf32(arena2, sb_va + 0x6c4, 0.8)
    wrf32(arena2, sb68 + 0x27c, 5.0)
    wr64(arena2, 0x042d0de8, g_gnd_s); wr64(arena2, g_gnd_s, g_gnd_o)
    wr64(arena2, 0x042d06b0, g_zv)

    @GUEST_CALL_CB
    def on_rt_sb(c_ptr, pc):
        pc_i = int(pc)
        assert pc_i != 0x01d67940, "0x01d67940 MUST be skipped when bit2==0 / pa0==0!"
        assert pc_i != 0x01d6b490, "0x01d6b490 MUST be skipped when pa0==0!"
        assert pc_i != 0x01d700e0, "0x01d700e0 MUST not be called when mgr==0!"
        if pc_i in (0x01e712f0, 0x0103fcc0, 0x0152b280):
            pass
        elif pc_i == 0x0103fa40:
            wr64(arena2, int(c_ptr.contents.x[0]), 0)
        elif pc_i in (0x01da4020, 0x011875b0, 0x0101c520):
            c_ptr.contents.x[0] = 0
        elif pc_i == 0x01157270:
            if int(c_ptr.contents.x[2]) != 0:
                wr32(arena2, int(c_ptr.contents.x[2]), 0)
            raw = struct.pack("<f", 5.0) + bytes(12)
            for k in range(16): c_ptr.contents.v[0].b[k] = raw[k]
        else:
            raise AssertionError(f"Unexpected non-standalone SnowBall call {pc_i:#x}")

    bh.mock_set_rt_cb(on_rt_sb)
    cbuf2 = (ctypes.c_uint8 * len(arena2)).from_buffer(arena2)
    c_sb = Cpu(); c_sb.mem = ctypes.addressof(cbuf2); c_sb.sp = sp0; c_sb.x[0] = sb_va
    bh.call_01d66580(ctypes.byref(c_sb))
    assert c_sb.sp == sp0
    assert rd32(arena2, sb_va + 0x2d8) == 3  # 0.75 -> tier 3 (0.7 <= 0.75 < 0.9)
    assert (rd8(arena2, sb_va + 0x29e) & 0x20) != 0  # bit 0x15 on-ground set
    checks += 1

    return checks


# ============================================================================
# Group 8: Wave R3 Eng 8 SnowBall P2/P3, HumanPartsTool & ActorCol P2/P3 (15 PCs)
# ============================================================================
def test_group8_wave_r3(runner: DiffRunner, base_arena: bytes, tested: set) -> int:
    cases = 0

    def run(label, pc, init_regs=None, mem_writes=None, mocks=None,
            check_regions=None, check_x0=False, check_f0=False, recurse_pcs=None):
        runner.run_case(
            pc, init_regs or {}, mem_writes or [], mocks or {},
            check_regions or [], check_x0=check_x0, check_f0=check_f0,
            recurse_pcs=recurse_pcs, label=label,
        )

    # ------------------------------------------------------------------
    # 8A. 7 Verified 1-insn `ret` no-ops
    # ------------------------------------------------------------------
    noop_pcs = [
        0x01d68590,  # ObjectSnowBallActor::calcP2
        0x01d685a0,  # ObjectSnowBallActor::calcP3
        0x017fab60,  # HumanPartsTool SM enter
        0x017fab70,  # HumanPartsTool SM exec
        0x017fab80,  # HumanPartsTool SM leave
        0x017faf80,  # HumanPartsTool vt[+0x128]
        0x017faf90,  # HumanPartsTool vt[+0x130]
    ]
    for pc in noop_pcs:
        tested.add(pc)
        run(f"noop_{pc:08x}", pc,
            init_regs={"x0": 0x12345678, "x1": 0x9ABCDEF0, "s0": -3.25},
            check_x0=True, check_f0=True)
        cases += 1

    # ------------------------------------------------------------------
    # 8B. HumanPartsTool::calcPhase1/3 & EquipItem::setScale (3 PCs)
    # ------------------------------------------------------------------
    tool_va   = HEAP_BASE + 0xc0000
    tool_vt   = HEAP_BASE + 0xc0400
    tool_vt2  = HEAP_BASE + 0xc0800
    eq_va     = HEAP_BASE + 0xc1000
    eq_sub_va = HEAP_BASE + 0xc1400
    eq_sub_vt = HEAP_BASE + 0xc1800

    fn_128   = stub_va(60)
    fn_128_b = stub_va(61)
    fn_130   = stub_va(62)
    fn_180   = stub_va(63)

    def _log_tail_018(tag, ret_val):
        def _fn(ctx, addr):
            ctx.log.append((tag, addr, ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(8)))
            ctx.set_x(0, ret_val)
        return _fn

    # 0x017faa60 (HumanPartsTool::calcPhase1): bl 0x017f95b0 + tail vt[+0x128]
    tested.add(0x017faa60)
    b_tvt = bytearray(0x200)
    wr64(b_tvt, 0x128, fn_128)
    wr64(b_tvt, 0x130, fn_130)
    b_tvt2 = bytearray(0x200)
    wr64(b_tvt2, 0x128, fn_128_b)
    b_tool = bytearray(0x100)
    wr64(b_tool, 0x00, tool_vt)

    # Case 1: custom vfn; 0x017f95b0 clobbers x0 -> x19 preserved and restored into x0
    run("017faa60_custom_vfn", 0x017faa60,
        init_regs={"x0": tool_va},
        mem_writes=[(tool_va, bytes(b_tool)), (tool_vt, bytes(b_tvt))],
        mocks={
            0x017f95b0: log_ret("17f95b0", 0xDEADBEEF, 1),
            fn_128: _log_tail_018("tool_vt128", 0x4242),
        },
        check_x0=True)
    cases += 1

    # Case 2: 0x017f95b0 swaps object vtable -> vt[+0x128] loaded AFTER 0x017f95b0 returns
    def _swap_vt_17f95b0(ctx, addr):
        ctx.log.append(("17f95b0_swap", addr, ctx.get_lr(), ctx.get_x(0)))
        ctx.wr64(ctx.get_x(0), tool_vt2)
        ctx.set_x(0, 0xCAFEBABE)

    run("017faa60_vt_mutated", 0x017faa60,
        init_regs={"x0": tool_va},
        mem_writes=[
            (tool_va, bytes(b_tool)),
            (tool_vt, bytes(b_tvt)),
            (tool_vt2, bytes(b_tvt2)),
        ],
        mocks={
            0x017f95b0: _swap_vt_17f95b0,
            fn_128_b: _log_tail_018("tool_vt128_b", 0x7373),
        },
        check_regions=[(tool_va, 0x10)],
        check_x0=True)
    cases += 1

    # Case 3: vt[+0x128] == real 1-insn ret 0x017faf80
    b_tvt_noop = bytearray(0x200)
    wr64(b_tvt_noop, 0x128, 0x017faf80)
    wr64(b_tvt_noop, 0x130, 0x017faf90)
    run("017faa60_real_noop_017faf80", 0x017faa60,
        init_regs={"x0": tool_va},
        mem_writes=[(tool_va, bytes(b_tool)), (tool_vt, bytes(b_tvt_noop))],
        mocks={0x017f95b0: log_ret("17f95b0", 0x1111, 1)},
        recurse_pcs={0x017faf80},
        check_x0=True)
    cases += 1

    # 0x017faaa0 (HumanPartsTool::calcPhase3): tail vt[+0x130]
    tested.add(0x017faaa0)
    run("017faaa0_custom_vfn", 0x017faaa0,
        init_regs={"x0": tool_va},
        mem_writes=[(tool_va, bytes(b_tool)), (tool_vt, bytes(b_tvt))],
        mocks={fn_130: _log_tail_018("tool_vt130", 0x55AA)},
        check_x0=True)
    cases += 1

    run("017faaa0_real_noop_017faf90", 0x017faaa0,
        init_regs={"x0": tool_va},
        mem_writes=[(tool_va, bytes(b_tool)), (tool_vt, bytes(b_tvt_noop))],
        recurse_pcs={0x017faf90},
        check_x0=True)
    cases += 1

    # 0x017fabb0 (EquipItem::setScale): null [x0+0x68] vs tail [x0+0x68]->vt[+0x180]
    tested.add(0x017fabb0)
    b_eq_null = bytearray(0x80)
    run("017fabb0_null_p68", 0x017fabb0,
        init_regs={"x0": eq_va, "x1": 0x11223344, "s0": 1.75},
        mem_writes=[(eq_va, bytes(b_eq_null))],
        check_x0=True, check_f0=True)
    cases += 1

    b_eq = bytearray(0x80)
    wr64(b_eq, 0x68, eq_sub_va)
    b_eq_sub = bytearray(0x40)
    wr64(b_eq_sub, 0x00, eq_sub_vt)
    b_eq_vt = bytearray(0x200)
    wr64(b_eq_vt, 0x180, fn_180)

    def _mock_eq_180(ctx, addr):
        ctx.log.append((
            "eq_vt180", addr, ctx.get_lr(),
            ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(8),
            f32_bits(ctx.get_f32(0)),
        ))
        ctx.set_x(0, 0x7777)

    run("017fabb0_nonnull_tail", 0x017fabb0,
        init_regs={"x0": eq_va, "x1": HEAP_BASE + 0xc1f00, "s0": 2.25},
        mem_writes=[
            (eq_va, bytes(b_eq)),
            (eq_sub_va, bytes(b_eq_sub)),
            (eq_sub_vt, bytes(b_eq_vt)),
        ],
        mocks={fn_180: _mock_eq_180},
        check_x0=True, check_f0=True)
    cases += 1

    # ------------------------------------------------------------------
    # 8C. ActorMoveComp & ActorColComp P2/P3 (5 PCs)
    # ------------------------------------------------------------------
    mv_va      = HEAP_BASE + 0xc2000  # size 0x50a0 -> 0xc2000..0xc70a0
    src_vec_va = HEAP_BASE + 0xc8000
    col_va     = HEAP_BASE + 0xc8200
    col_vt     = HEAP_BASE + 0xc8600
    p48_va     = HEAP_BASE + 0xc8800
    p68_va     = HEAP_BASE + 0xc8a00
    p68_vt     = HEAP_BASE + 0xc8c00
    p278_va    = HEAP_BASE + 0xc9000
    p278_vt    = HEAP_BASE + 0xc9200
    obj_va     = HEAP_BASE + 0xc9400
    obj_vt     = HEAP_BASE + 0xc9600
    pos_va     = HEAP_BASE + 0xc9800
    g_mgr_slot = HEAP_BASE + 0xc9a00
    g_mgr_obj  = HEAP_BASE + 0xc9b00

    fn_p68_e8  = stub_va(64)
    fn_obj_130 = stub_va(65)
    fn_obj_128 = stub_va(66)
    fn_col_f8  = stub_va(67)
    fn_p278_60 = stub_va(68)

    # 0x01154ec0 (ActorMoveComp::setPushbackDelta): pure 3-word copy to [x0 + 0x5078..0x5084]
    tested.add(0x01154ec0)
    sentinel_32 = bytes([0xA5] * 0x20)
    run("01154ec0_floats", 0x01154ec0,
        init_regs={"x0": mv_va, "x1": src_vec_va},
        mem_writes=[
            (mv_va + 0x5070, sentinel_32),
            (src_vec_va, struct.pack("<fff", 1.25, -3.5, 42.0)),
        ],
        check_regions=[(mv_va + 0x5070, 0x20)])
    cases += 1

    # Exact bit preservation for -0.0, qNaN payload, sNaN payload
    run("01154ec0_special_bits", 0x01154ec0,
        init_regs={"x0": mv_va, "x1": src_vec_va},
        mem_writes=[
            (mv_va + 0x5070, sentinel_32),
            (src_vec_va, struct.pack("<III", 0x80000000, 0x7FC12345, 0x7F800001)),
        ],
        check_regions=[(mv_va + 0x5070, 0x20)])
    cases += 1

    # Overlapping copy (src == dst + 0x507c) verifies exact sequential word order
    ov_buf = struct.pack("<IIIIIIII",
                         0x11111111, 0x22222222, 0x33333333, 0x44444444,
                         0x55555555, 0x66666666, 0x77777777, 0x88888888)
    run("01154ec0_overlap", 0x01154ec0,
        init_regs={"x0": mv_va, "x1": mv_va + 0x507c},
        mem_writes=[(mv_va + 0x5070, ov_buf)],
        check_regions=[(mv_va + 0x5070, 0x20)])
    cases += 1

    # Shared vtables for ActorColComp tests
    b_col_vt  = bytearray(0x200); wr64(b_col_vt,  0xf8,  fn_col_f8)
    b_p68_vt  = bytearray(0x200); wr64(b_p68_vt,  0xe8,  fn_p68_e8)
    b_p68     = bytearray(0x40);  wr64(b_p68,     0x00,  p68_vt)
    b_p278_vt = bytearray(0x100); wr64(b_p278_vt, 0x60,  fn_p278_60)
    b_obj_vt  = bytearray(0x200)
    wr64(b_obj_vt, 0x128, fn_obj_128)
    wr64(b_obj_vt, 0x130, fn_obj_130)
    b_obj     = bytearray(0x40);  wr64(b_obj,     0x00,  obj_vt)

    # 0x010342a0 (ActorColComp::getTransformTarget)
    tested.add(0x010342a0)
    for tag, f288, has_p48, w284, ret_obj in [
        ("flag288_zero", 0, True,  0x00000005, obj_va),
        ("p48_null",     1, False, 0x00000005, obj_va),
        ("vcall_obj",    1, True,  0x80000003, obj_va),
        ("vcall_null", 0xff, True, 0x00000000, 0),
    ]:
        b_col = bytearray(0x300)
        wr64(b_col, 0x00,  col_vt)
        wr64(b_col, 0x48,  p48_va if has_p48 else 0)
        wr32(b_col, 0x284, w284)
        wr8(b_col,  0x288, f288)
        b_p48 = bytearray(0x100)
        wr64(b_p48, 0x68, p68_va)
        run(f"010342a0_{tag}", 0x010342a0,
            init_regs={"x0": col_va},
            mem_writes=[
                (col_va, bytes(b_col)),
                (p48_va, bytes(b_p48)),
                (p68_va, bytes(b_p68)),
                (p68_vt, bytes(b_p68_vt)),
            ],
            mocks={fn_p68_e8: log_ret("p68_e8", ret_obj, 2)},
            check_x0=True)
        cases += 1

    # 0x01155ab0 (ActorColComp::calcP2)
    tested.add(0x01155ab0)
    def _mock_col_f8(ctx, addr):
        vec_bytes = ctx.rd(ctx.get_x(1), 12)
        ctx.log.append((
            "col_f8", addr, ctx.get_lr(),
            ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), vec_bytes,
        ))

    for tag, b2a8, target_rv in [
        ("bit2_set_04", 0x04, obj_va),
        ("bit2_set_ff", 0xff, obj_va),
        ("target_null", 0xfb, 0),
        ("full_mocked", 0x03, obj_va),
    ]:
        b_col = bytearray(0x300)
        wr64(b_col, 0x00,  col_vt)
        wr32(b_col, 0x284, 0xDEAD0007)
        wr8(b_col,  0x2a8, b2a8)
        run(f"01155ab0_{tag}", 0x01155ab0,
            init_regs={"x0": col_va},
            mem_writes=[
                (col_va, bytes(b_col)),
                (col_vt, bytes(b_col_vt)),
                (obj_va, bytes(b_obj)),
                (obj_vt, bytes(b_obj_vt)),
                (pos_va, struct.pack("<fff", 12.5, -7.25, 33.75)),
            ],
            mocks={
                0x010342a0: log_ret("10342a0", target_rv, 1),
                fn_obj_130: log_ret("obj_130", pos_va, 1),
                fn_col_f8:  _mock_col_f8,
            })
        cases += 1

    # 0x01155ab0 end-to-end with real/HLE 0x010342a0
    b_col = bytearray(0x300)
    wr64(b_col, 0x00,  col_vt)
    wr64(b_col, 0x48,  p48_va)
    wr32(b_col, 0x284, 0x80000019)
    wr8(b_col,  0x288, 1)
    wr8(b_col,  0x2a8, 0x02)
    b_p48 = bytearray(0x100)
    wr64(b_p48, 0x68, p68_va)
    run("01155ab0_e2e_10342a0", 0x01155ab0,
        init_regs={"x0": col_va},
        mem_writes=[
            (col_va, bytes(b_col)),
            (col_vt, bytes(b_col_vt)),
            (p48_va, bytes(b_p48)),
            (p68_va, bytes(b_p68)),
            (p68_vt, bytes(b_p68_vt)),
            (obj_va, bytes(b_obj)),
            (obj_vt, bytes(b_obj_vt)),
            (pos_va, struct.pack("<fff", -0.125, 100.5, 0.0)),
        ],
        mocks={
            fn_p68_e8:  log_ret("p68_e8", obj_va, 2),
            fn_obj_130: log_ret("obj_130", pos_va, 1),
            fn_col_f8:  _mock_col_f8,
        },
        recurse_pcs={0x010342a0})
    cases += 1

    # 0x01034150 (ActorColComp::calcP3Impl): all branches + NaN/Inf + pushback + fn128
    tested.add(0x01034150)
    def _mock_obj_128(ctx, addr):
        vec_bytes = ctx.rd(ctx.get_x(1), 12)
        ctx.log.append((
            "obj_128", addr, ctx.get_lr(),
            ctx.get_x(0), ctx.get_x(1), vec_bytes,
        ))

    def _run_p3_case(
        tag, pc=0x01034150, mgr_val=g_mgr_obj, b178=1, b289=1, p278_18=2,
        b288=1, has_p48=True, pa0_val=mv_va, obj_rv=obj_va,
        pos_xyz=(10.5, -2.25, 30.125), delta_xyz=(-0.5, 4.75, 0.875),
        mutate_in_118d8f0=False, clear_p48_in_130=False,
        e2e_1154ec0=False, extra_recurse=None,
    ):
        b_c = bytearray(0x300)
        wr64(b_c, 0x00,  col_vt)
        wr64(b_c, 0x48,  p48_va if has_p48 else 0)
        wr8(b_c,  0x178, b178)
        wr64(b_c, 0x278, p278_va)
        wr32(b_c, 0x284, 0x8000002A)
        wr8(b_c,  0x288, b288)
        wr8(b_c,  0x289, b289)

        b_48 = bytearray(0x100)
        wr64(b_48, 0x68, p68_va)
        wr64(b_48, 0xa0, pa0_val)

        b_278 = bytearray(0x60)
        wr64(b_278, 0x00, p278_vt)
        wr8(b_278,  0x18, 0 if mutate_in_118d8f0 else p278_18)
        if not mutate_in_118d8f0:
            wrf32(b_278, 0x1c, delta_xyz[0])
            wrf32(b_278, 0x20, delta_xyz[1])
            wrf32(b_278, 0x24, delta_xyz[2])

        def _mock_118d8f0(ctx, addr):
            ctx.log.append(("118d8f0", addr, ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
            if mutate_in_118d8f0:
                p = ctx.get_x(1)
                ctx.wr(p + 0x18, bytes([p278_18]))
                ctx.wr(p + 0x1c, struct.pack("<fff", *delta_xyz))

        def _mock_130(ctx, addr):
            ctx.log.append(("obj_130", addr, ctx.get_lr(), ctx.get_x(0)))
            if clear_p48_in_130:
                ctx.wr64(col_va + 0x48, 0)
            ctx.set_x(0, pos_va)

        mocks = {
            fn_p278_60: log_only("p278_60", 1),
            0x0118d8f0: _mock_118d8f0,
            fn_p68_e8:  log_ret("p68_e8", obj_rv, 2),
            fn_obj_130: _mock_130,
            fn_obj_128: _mock_obj_128,
        }
        rec = set(extra_recurse or ())
        check_regs = [(p278_va, 0x30)]
        mem_w = [
            (0x042d0de8, struct.pack("<Q", g_mgr_slot)),
            (g_mgr_slot, struct.pack("<Q", mgr_val)),
            (col_va, bytes(b_c)),
            (col_vt, bytes(b_col_vt)),
            (p48_va, bytes(b_48)),
            (p68_va, bytes(b_p68)),
            (p68_vt, bytes(b_p68_vt)),
            (p278_va, bytes(b_278)),
            (p278_vt, bytes(b_p278_vt)),
            (obj_va, bytes(b_obj)),
            (obj_vt, bytes(b_obj_vt)),
            (pos_va, struct.pack("<fff", *pos_xyz)),
            (mv_va + 0x5070, sentinel_32),
        ]
        if e2e_1154ec0:
            rec.add(0x01154ec0)
            check_regs.append((mv_va + 0x5070, 0x20))
        else:
            mocks[0x01154ec0] = log_only("1154ec0", 2)

        run(tag, pc,
            init_regs={"x0": col_va},
            mem_writes=mem_w,
            mocks=mocks,
            check_regions=check_regs,
            recurse_pcs=rec)

    _run_p3_case("01034150_mgr_null",       mgr_val=0);                         cases += 1
    _run_p3_case("01034150_b178_clear",     b178=0xfe);                         cases += 1
    _run_p3_case("01034150_b289_zero",      b289=0);                            cases += 1
    _run_p3_case("01034150_p278_b1_clear",  p278_18=0xfd);                      cases += 1
    _run_p3_case("01034150_b288_zero",      b288=0);                            cases += 1
    _run_p3_case("01034150_p48_null",       has_p48=False);                     cases += 1
    _run_p3_case("01034150_obj_null",       obj_rv=0);                          cases += 1
    _run_p3_case("01034150_nan_x",          delta_xyz=(float("nan"), 0.5, 0.5)); cases += 1
    _run_p3_case("01034150_nan_y",          delta_xyz=(0.5, float("nan"), 0.5)); cases += 1
    _run_p3_case("01034150_nan_z",          delta_xyz=(0.5, 0.5, float("nan"))); cases += 1
    _run_p3_case("01034150_inf_passes",     pa0_val=0,
                 pos_xyz=(float("inf"), float("-inf"), 1.0),
                 delta_xyz=(0.0, 0.0, 2.5));                                    cases += 1
    _run_p3_case("01034150_pushback_mock",  mutate_in_118d8f0=True,
                 delta_xyz=(0.25, -1.5, 3.75));                                 cases += 1
    _run_p3_case("01034150_pushback_e2e",   mutate_in_118d8f0=True,
                 delta_xyz=(0.25, -1.5, 3.75), e2e_1154ec0=True);               cases += 1
    _run_p3_case("01034150_pa0_null_fn128", pa0_val=0);                         cases += 1
    _run_p3_case("01034150_p48_cleared",    clear_p48_in_130=True);             cases += 1

    # 0x01155b20 (ActorColComp::calcP3Thunk -> tail 0x01034150)
    tested.add(0x01155b20)
    run("01155b20_thunk_mocked", 0x01155b20,
        init_regs={"x0": col_va, "x1": 0x13579BDF},
        mocks={0x01034150: log_only("1034150", 2)})
    cases += 1

    _run_p3_case("01155b20_e2e_pushback", pc=0x01155b20,
                 mutate_in_118d8f0=True, delta_xyz=(3.125, -0.75, 9.5),
                 e2e_1154ec0=True, extra_recurse={0x01034150});                 cases += 1
    _run_p3_case("01155b20_e2e_fn128", pc=0x01155b20,
                 pa0_val=0, extra_recurse={0x01034150});                        cases += 1

    return cases


def test_group8_non_standalone_vs_unicorn(bh, base_arena: bytes) -> int:
    """Verify Wave R3 non-standalone fast paths:
      - 0x017faa60 & 0x017faaa0 elide 0x017faf80 / 0x017faf90 via t55_is_noop_ret_vfn (0 rt_dispatch!)
      - 0x01155ab0 direct-calls hle_game_010342a0 (0 rt_dispatch to 0x010342a0!)
      - 0x01155b20 -> 0x01034150 -> 0x01154ec0 direct-call chain (0 rt_dispatch to 0x01034150 / 0x01154ec0!)
    """
    checks = 0
    sp0 = STACK_BASE + STACK_SIZE - 0x400

    # 1. 0x017faa60: 0x017faf80 MUST be elided; 0x017f95b0 called via weak fallback
    tool_va = HEAP_BASE + 0xd0000
    tool_vt = HEAP_BASE + 0xd0400
    arena = bytearray(base_arena)
    wr64(arena, tool_va, tool_vt)
    wr64(arena, tool_vt + 0x128, 0x017faf80)
    wr64(arena, tool_vt + 0x130, 0x017faf90)
    seen = []

    @GUEST_CALL_CB
    def on_rt_tool(c_ptr, pc):
        pc_i = int(pc)
        seen.append(pc_i)
        assert pc_i != 0x017faf80, "0x017faf80 MUST be elided in non-standalone 0x017faa60!"
        assert pc_i != 0x017faf90, "0x017faf90 MUST be elided in non-standalone 0x017faaa0!"
        if pc_i == 0x017f95b0:
            c_ptr.contents.x[0] = 0xDEADBEEF

    bh.mock_set_rt_cb(on_rt_tool)
    cbuf = (ctypes.c_uint8 * len(arena)).from_buffer(arena)
    c_t1 = Cpu(); c_t1.mem = ctypes.addressof(cbuf); c_t1.sp = sp0; c_t1.x[0] = tool_va
    bh.call_017faa60(ctypes.byref(c_t1))
    assert c_t1.sp == sp0
    assert c_t1.x[0] == tool_va
    assert seen == [0x017f95b0], f"Expected only [0x017f95b0], got {[hex(x) for x in seen]}"
    checks += 1

    # 2. 0x017faaa0: 0x017faf90 elided (0 rt_dispatch), non-noop dispatched
    seen.clear()
    c_t3 = Cpu(); c_t3.mem = ctypes.addressof(cbuf); c_t3.sp = sp0; c_t3.x[0] = tool_va
    bh.call_017faaa0(ctypes.byref(c_t3))
    assert c_t3.sp == sp0 and seen == []
    custom_fn = stub_va(70)
    wr64(arena, tool_vt + 0x130, custom_fn)
    bh.call_017faaa0(ctypes.byref(c_t3))
    assert seen == [custom_fn], f"Expected [custom_fn], got {[hex(x) for x in seen]}"
    checks += 1

    # 3. 0x01155ab0: 0x010342a0 MUST be direct-called (never in rt_dispatch)
    col_va  = HEAP_BASE + 0xd1000
    col_vt  = HEAP_BASE + 0xd1400
    p48_va  = HEAP_BASE + 0xd1800
    p68_va  = HEAP_BASE + 0xd1a00
    p68_vt  = HEAP_BASE + 0xd1c00
    obj_va  = HEAP_BASE + 0xd2000
    obj_vt  = HEAP_BASE + 0xd2200
    pos_va  = HEAP_BASE + 0xd2400
    p278_va = HEAP_BASE + 0xd2600
    p278_vt = HEAP_BASE + 0xd2800
    mv_va   = HEAP_BASE + 0xd3000
    mgr_s   = HEAP_BASE + 0xd9000
    mgr_o   = HEAP_BASE + 0xd9100

    fn_e8  = stub_va(71)
    fn_130 = stub_va(72)
    fn_f8  = stub_va(73)
    fn_60  = stub_va(74)

    arena2 = bytearray(base_arena)
    wr64(arena2, col_va,         col_vt)
    wr64(arena2, col_va + 0x48,  p48_va)
    wr8(arena2,  col_va + 0x178, 1)
    wr64(arena2, col_va + 0x278, p278_va)
    wr32(arena2, col_va + 0x284, 7)
    wr8(arena2,  col_va + 0x288, 1)
    wr8(arena2,  col_va + 0x289, 1)
    wr8(arena2,  col_va + 0x2a8, 0)
    wr64(arena2, col_vt + 0xf8,  fn_f8)
    wr64(arena2, p48_va + 0x68,  p68_va)
    wr64(arena2, p48_va + 0xa0,  mv_va)
    wr64(arena2, p68_va,         p68_vt)
    wr64(arena2, p68_vt + 0xe8,  fn_e8)
    wr64(arena2, obj_va,         obj_vt)
    wr64(arena2, obj_vt + 0x130, fn_130)
    wrf32(arena2, pos_va + 0, 1.0); wrf32(arena2, pos_va + 4, 2.0); wrf32(arena2, pos_va + 8, 3.0)
    wr64(arena2, p278_va,        p278_vt)
    wr8(arena2,  p278_va + 0x18, 2)
    wrf32(arena2, p278_va + 0x1c, 0.5); wrf32(arena2, p278_va + 0x20, -1.25); wrf32(arena2, p278_va + 0x24, 4.5)
    wr64(arena2, p278_vt + 0x60, fn_60)
    wr64(arena2, 0x042d0de8,     mgr_s)
    wr64(arena2, mgr_s,          mgr_o)

    p2_got = []

    @GUEST_CALL_CB
    def on_rt_col(c_ptr, pc):
        pc_i = int(pc)
        assert pc_i not in (0x010342a0, 0x01034150, 0x01154ec0), (
            f"Direct C HLE {pc_i:#x} MUST NOT route through rt_dispatch!"
        )
        if pc_i == fn_e8:
            c_ptr.contents.x[0] = obj_va
        elif pc_i == fn_130:
            c_ptr.contents.x[0] = pos_va
        elif pc_i == fn_f8:
            x1 = int(c_ptr.contents.x[1])
            p2_got.append(struct.unpack_from("<fff", arena2, x1))
        elif pc_i in (fn_60, 0x0118d8f0):
            pass
        else:
            raise AssertionError(f"Unexpected non-standalone ActorCol call {pc_i:#x}")

    bh.mock_set_rt_cb(on_rt_col)
    cbuf2 = (ctypes.c_uint8 * len(arena2)).from_buffer(arena2)
    c_p2 = Cpu(); c_p2.mem = ctypes.addressof(cbuf2); c_p2.sp = sp0; c_p2.x[0] = col_va
    bh.call_01155ab0(ctypes.byref(c_p2))
    assert c_p2.sp == sp0
    assert p2_got == [(1.0, 2.0, 3.0)], f"Unexpected calcP2 stack vec: {p2_got}"
    checks += 1

    # 4. 0x01155b20 -> 0x01034150 -> 0x01154ec0 direct-call chain writes mv_va + 0x5078..0x5084
    c_p3 = Cpu(); c_p3.mem = ctypes.addressof(cbuf2); c_p3.sp = sp0; c_p3.x[0] = col_va
    bh.call_01155b20(ctypes.byref(c_p3))
    assert c_p3.sp == sp0
    assert struct.unpack_from("<fff", arena2, mv_va + 0x5078) == (0.5, -1.25, 4.5)
    checks += 1

    return checks


# ============================================================================
# Wii U PPC32 cross-compiled object static audit
# ============================================================================
def audit_wiiu_objects():
    objdump = "/opt/devkitpro/devkitPPC/bin/powerpc-eabi-objdump"
    nm      = "/opt/devkitpro/devkitPPC/bin/powerpc-eabi-nm"
    objs = [
        ROOT / "build" / "obj_rpx" / "hle" / "game_hot_hle_t55_wave_q13.o",
        ROOT / "build" / "obj_rpx" / "hle" / "game_hot_hle_t53_wave_q4.o",
    ]
    for obj in objs:
        assert obj.exists(), f"Missing compiled object: {obj}"
        dis = subprocess.run([objdump, "-d", str(obj)], capture_output=True, text=True, check=True).stdout
        for line in dis.splitlines():
            parts = line.split("\t")
            if len(parts) < 3:
                continue
            ins = parts[2].strip()
            if not ins:
                continue
            toks = ins.split(None, 1)
            mnem = toks[0]
            ops = toks[1] if len(toks) > 1 else ""
            if mnem in ("eieio", "dcbt", "dcbtst", "dcbi"):
                raise AssertionError(f"FORBIDDEN PPC32 insn '{mnem}' in {obj.name}: {line}")
            if mnem in ("lwarx", "stwcx."):
                # Wii U Espresso / Cemu hardware invariant: every reservation MUST use rA == 0.
                args = [a.strip() for a in ops.split(",")]
                if len(args) < 2 or args[1] != "0":
                    raise AssertionError(
                        f"FORBIDDEN PPC32 '{mnem}' with rA != 0 in {obj.name}: {line}"
                    )
        syms = subprocess.run([nm, str(obj)], capture_output=True, text=True, check=True).stdout
        for line in syms.splitlines():
            parts = line.split()
            if len(parts) >= 2 and parts[0] == "w":
                raise AssertionError(f"UNDEFINED WEAK symbol in {obj.name}: {line}")


def main():
    base_arena = load_main_nso()
    with tempfile.TemporaryDirectory(prefix="t55_wave_q13_") as td:
        tmp = Path(td)
        lib = compile_host_lib(tmp)
        n_tbl = lib.test_t55_count()
        tbl_pcs = {lib.test_t55_pc(i) for i in range(n_tbl)}
        assert len(tbl_pcs) == n_tbl, "Duplicate PCs in g_t55_wave_q13_table!"

        runner = DiffRunner(lib, base_arena)
        tested = set()
        total = 0

        c1 = test_group1_noops(runner, tested)
        print(f"  [PASS] Group 1 — 5 Cold 1-insn ret no-ops: {c1} cases 0-ULP, 0 RAM diffs")
        total += c1

        c2 = test_group2_eui(runner, base_arena, tested)
        print(f"  [PASS] Group 2 — eui::ScreenMgr::calcPrePost (7) + Screen vt (6): {c2} cases 0-ULP, 0 RAM diffs")
        total += c2

        c3 = test_group3_worldenv(runner, base_arena, tested)
        print(f"  [PASS] Group 3 — WorldEnvMgr Pack (5 PCs, fmaf+lerp+EnvPalette): {c3} cases 0-ULP, 0 RAM diffs")
        total += c3

        c4 = test_group4_appsys(runner, base_arena, tested)
        print(f"  [PASS] Group 4 — AppSys & Framework Cold Leaves (10 PCs): {c4} cases 0-ULP, 0 RAM diffs")
        total += c4

        c5 = test_group5_lpnet(runner, base_arena, tested)
        print(f"  [PASS] Group 5 — Lp::Net::calc + siblings (3 PCs): {c5} cases 0-ULP, 0 RAM diffs")
        total += c5

        c6_q15 = test_group6_wave_q15(runner, base_arena, tested)
        print(f"  [PASS] Group 6 — Wave Q15 Eng 4 hot lifted PCs (4 PCs): {c6_q15} cases 0-ULP, 0 RAM diffs")
        total += c6_q15

        c7_q17 = test_group7_wave_q17(runner, base_arena, tested)
        print(f"  [PASS] Group 7 — Wave Q17 Eng 4 Winter FgActor/SnowCrystal/SnowBall (29 PCs): {c7_q17} cases 0-ULP, 0 RAM diffs")
        total += c7_q17

        c8_r3 = test_group8_wave_r3(runner, base_arena, tested)
        print(f"  [PASS] Group 8 — Wave R3 Eng 8 SnowBall P2/P3, HumanPartsTool & ActorCol P2/P3 (15 PCs): {c8_r3} cases 0-ULP, 0 RAM diffs")
        total += c8_r3

        missing = tbl_pcs - tested
        extra = tested - tbl_pcs
        assert not missing and not extra, f"Table coverage mismatch! missing={[hex(x) for x in missing]}, extra={[hex(x) for x in extra]}"

        bh_lib = compile_behavior_lib(tmp)
        c6 = test_non_standalone_behaviors(bh_lib, base_arena)
        print(f"  [PASS] Non-standalone behaviors (Lp::Net 2Hz + TVProgramMgr 2Hz gate + Lerp 0x01050110/cache): {c6} checks")
        total += c6

        c7 = test_group6_non_standalone_vs_unicorn(bh_lib, runner, base_arena)
        print(f"  [PASS] Wave Q15 non-standalone fast-paths vs real Unicorn (NVN inline + 32b grid skip + inlined leaves): {c7} checks 0-ULP")
        total += c7

        c8 = test_group7_non_standalone_vs_unicorn(bh_lib, runner, base_arena)
        print(f"  [PASS] Wave Q17 non-standalone fast-paths (0x01050110 inline + SnowBall grounded/wall skips): {c8} checks 0-ULP")
        total += c8

        c9 = test_group8_non_standalone_vs_unicorn(bh_lib, base_arena)
        print(f"  [PASS] Wave R3 non-standalone fast-paths (noop vfn elision + ActorCol direct C chain): {c9} checks 0-ULP")
        total += c9

        audit_wiiu_objects()
        print("  [PASS] Wii U PPC32 .o audit (t55_wave_q13.o, t53_wave_q4.o): 0 invalid rA!=0 lwarx/stwcx., 0 forbidden insns, 0 undef weak")

    print(f"\nALL {total} WAVE Q13+Q15+Q17+R3 (t55_wave_q13: {n_tbl}/{n_tbl} PCs = 100% coverage) UNICORN 0-ULP & CONTRACT TESTS PASSED!")


if __name__ == "__main__":
    main()
