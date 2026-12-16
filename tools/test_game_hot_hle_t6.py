#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for runtime/hle/game_hot_hle_t6.c.

Compiles runtime/hle/game_hot_hle_t6.c on the host (using the real runtime/include/cpu.h and
guest_mem.h) and runs Unicorn UC_ARCH_ARM64 directly on the actual ACNH v1.0.0 `main` NSO bytes
across 120 randomized + targeted edge-case inputs for EVERY Tier-6 HLE function.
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
    UC_ARM64_REG_X30, UC_ARM64_REG_SP,
    UC_ARM64_REG_V0, UC_ARM64_REG_V1, UC_ARM64_REG_V2, UC_ARM64_REG_V3,
    UC_ARM64_REG_V4, UC_ARM64_REG_V5, UC_ARM64_REG_V6, UC_ARM64_REG_V7,
    UC_ARM64_REG_CPACR_EL1,
)

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "recomp"))
from nso import Nso, R_AARCH64_RELATIVE

DEFAULT_MAIN_NSO = Path(os.environ.get("ACNH_GAME_DIR", "game/decrypted")) / "exefs/main"

MAIN_BASE  = 0x01000000
RET_LR     = 0x00800000
STUB_BASE  = 0x00810000
STACK_BASE = 0x06300000
STACK_SIZE = 0x00020000
HEAP_BASE  = 0x06400000
HEAP_SIZE  = 0x00900000
ARENA_SIZE = 0x06E00000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)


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
#include <math.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"
#include "game_hot_hle_t6.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) {
    g_cb = cb;
}

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_host_sqrtf_bits(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    f = sqrtf(f);
    memcpy(&u, &f, sizeof u);
    return u;
}

uint32_t test_entry_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_t6_entries(&n);
    return n;
}

uint32_t test_entry_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t6_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t6_entries(&n);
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


def compile_host_lib(tmpdir: Path) -> ctypes.CDLL:
    harness_c = tmpdir / "harness.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmpdir / "libgame_hot_hle_t6_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t6.c"),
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
    lib.test_host_sqrtf_bits.argtypes = [ctypes.c_uint32]
    lib.test_host_sqrtf_bits.restype = ctypes.c_uint32
    lib.test_entry_count.restype = ctypes.c_uint32
    lib.test_entry_pc.argtypes = [ctypes.c_uint32]
    lib.test_entry_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    return lib


def f32_bits(f: float) -> int:
    return struct.unpack("<I", struct.pack("<f", f))[0]


def bits_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


def rand_f32(rng: random.Random, scale: float = 5.0) -> float:
    if rng.random() < 0.08:
        return rng.choice([0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 1e-4, -1e-4, 2.0, -2.0])
    return rng.uniform(-scale, scale)


def cpu_set_v32(cpu: Cpu, idx: int, u32: int):
    raw = struct.pack("<I", u32 & 0xFFFFFFFF) + b"\x00" * 12
    for i in range(16):
        cpu.v[idx].b[i] = raw[i]


def cpu_get_v32(cpu: Cpu, idx: int) -> int:
    return struct.unpack("<I", bytes(cpu.v[idx].b[:4]))[0]


def load_relocated_nso(path: Path, base: int) -> tuple[bytes, int]:
    nso = Nso(str(path))
    img = bytearray(nso.image)
    for r_off, r_typ, _sym, r_add in nso.relocs:
        if r_typ == R_AARCH64_RELATIVE:
            struct.pack_into("<Q", img, r_off, (base + r_add) & 0xFFFFFFFFFFFFFFFF)
    sz = (len(img) + 0xFFF) & ~0xFFF
    if len(img) < sz:
        img.extend(b"\x00" * (sz - len(img)))
    return bytes(img), sz


class Harness:
    def __init__(self, main_nso: Path, lib: ctypes.CDLL):
        self.lib = lib
        self.main_img_clean, self.main_img_size = load_relocated_nso(main_nso, MAIN_BASE)

        self.host_mem = (ctypes.c_uint8 * ARENA_SIZE)()
        self.host_mem_ptr = ctypes.addressof(self.host_mem)
        ctypes.memmove(self.host_mem_ptr + MAIN_BASE, self.main_img_clean, self.main_img_size)

        self.mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.mu.mem_map(RET_LR, 0x1000, UC_PROT_ALL)
        self.mu.mem_map(STUB_BASE, 0x10000, UC_PROT_ALL)
        self.mu.mem_map(MAIN_BASE, self.main_img_size, UC_PROT_ALL)
        self.mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.mu.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)
        self.mu.mem_write(MAIN_BASE, self.main_img_clean)

        self.uc_stubs: dict[int, callable] = {}
        self.c_stubs: dict[int, callable] = {}
        self.uc_log: list = []
        self.c_log: list = []
        self._uc_orig_insns: dict[int, bytes] = {}
        self._saved_data_writes: dict[int, bytes] = {}

        # Install GOT target for PLT sqrtf
        self.plt_targets = {
            0x0320e570: (0x042ce880, STUB_BASE + 0x100),  # sqrtf
        }
        for _plt, (got, stub_pc) in self.plt_targets.items():
            self.mu.mem_write(stub_pc, ARM64_RET_INSN)
            self.write_u64_both(got, stub_pc)

        def uc_hook(uc, addr, size, user_data):
            fn = self.uc_stubs.get(addr)
            if fn is not None:
                fn(uc)

        self._hook_handle = self.mu.hook_add(UC_HOOK_CODE, uc_hook)

        def c_cb(cpu_ptr, addr):
            fn = self.c_stubs.get(int(addr))
            if fn is None:
                raise RuntimeError(f"Unhandled C guest_call to 0x{addr:08x}")
            fn(cpu_ptr.contents)

        self._c_cb_ref = GUEST_CALL_CB(c_cb)
        self.lib.test_set_guest_callback(self._c_cb_ref)

    def clear_stubs(self):
        for addr, orig in self._uc_orig_insns.items():
            self.mu.mem_write(addr, orig)
        self._uc_orig_insns.clear()
        for addr, orig in self._saved_data_writes.items():
            self.mu.mem_write(addr, orig)
            ctypes.memmove(self.host_mem_ptr + addr, orig, len(orig))
        self._saved_data_writes.clear()
        self.uc_stubs.clear()
        self.c_stubs.clear()
        self.uc_log.clear()
        self.c_log.clear()
        self._install_default_plt_stubs()

    def _install_default_plt_stubs(self):
        _, sqrt_stub = self.plt_targets[0x0320e570]
        def uc_sqrt(uc):
            u = uc.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF
            uc.reg_write(UC_ARM64_REG_V0, self.lib.test_host_sqrtf_bits(u))
        def c_sqrt(c):
            u = cpu_get_v32(c, 0)
            cpu_set_v32(c, 0, self.lib.test_host_sqrtf_bits(u))
        self.uc_stubs[sqrt_stub] = uc_sqrt
        self.c_stubs[0x0320e570] = c_sqrt

    def register_stub(self, addr: int, uc_fn, c_fn, is_main_fn: bool = True):
        if is_main_fn and addr >= MAIN_BASE:
            if addr not in self._uc_orig_insns:
                self._uc_orig_insns[addr] = bytes(self.mu.mem_read(addr, 4))
            self.mu.mem_write(addr, ARM64_RET_INSN)
        else:
            self.mu.mem_write(addr, ARM64_RET_INSN)
        self.uc_stubs[addr] = uc_fn
        self.c_stubs[addr] = c_fn

    def write_both(self, addr: int, data: bytes, save_if_main: bool = False):
        if save_if_main and MAIN_BASE <= addr < MAIN_BASE + self.main_img_size:
            if addr not in self._saved_data_writes:
                off = addr - MAIN_BASE
                self._saved_data_writes[addr] = self.main_img_clean[off:off + len(data)]
        self.mu.mem_write(addr, data)
        ctypes.memmove(self.host_mem_ptr + addr, data, len(data))

    def write_u32_both(self, addr: int, val: int, save_if_main: bool = False):
        self.write_both(addr, struct.pack("<I", val & 0xFFFFFFFF), save_if_main=save_if_main)

    def write_u64_both(self, addr: int, val: int, save_if_main: bool = False):
        self.write_both(addr, struct.pack("<Q", val & 0xFFFFFFFFFFFFFFFF), save_if_main=save_if_main)

    def write_f32_both(self, addr: int, val: float, save_if_main: bool = False):
        self.write_both(addr, struct.pack("<f", val), save_if_main=save_if_main)

    def zero_both(self, addr: int, size: int):
        self.write_both(addr, b"\x00" * size)

    def read_uc(self, addr: int, size: int) -> bytes:
        return bytes(self.mu.mem_read(addr, size))

    def read_c(self, addr: int, size: int) -> bytes:
        return ctypes.string_at(self.host_mem_ptr + addr, size)

    def run_both(self, pc: int, regs: dict[int, int] = None, fregs: dict[int, int] = None,
                 check_x0: bool = False, check_v0: bool = False,
                 mem_regions: list[tuple[int, int]] = None, check_logs: bool = False):
        regs = regs or {}
        fregs = fregs or {}
        sp0 = STACK_BASE + STACK_SIZE - 0x1000
        self.zero_both(STACK_BASE + STACK_SIZE - 0x4000, 0x4000)
        self.uc_log.clear()
        self.c_log.clear()

        x_regs = [
            UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
            UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
        ]
        v_regs = [
            UC_ARM64_REG_V0, UC_ARM64_REG_V1, UC_ARM64_REG_V2, UC_ARM64_REG_V3,
            UC_ARM64_REG_V4, UC_ARM64_REG_V5, UC_ARM64_REG_V6, UC_ARM64_REG_V7,
        ]
        for i, r in enumerate(x_regs):
            self.mu.reg_write(r, regs.get(i, 0))
        for i, r in enumerate(v_regs):
            self.mu.reg_write(r, fregs.get(i, 0))
        self.mu.reg_write(UC_ARM64_REG_SP, sp0)
        self.mu.reg_write(UC_ARM64_REG_X30, RET_LR)
        self.mu.emu_start(pc, RET_LR, count=400000)
        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_v0 = self.mu.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF

        cpu = Cpu()
        cpu.mem = self.host_mem_ptr
        cpu.sp = sp0
        for i in range(8):
            cpu.x[i] = regs.get(i, 0)
        for i in range(8):
            cpu_set_v32(cpu, i, fregs.get(i, 0))
        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"HLE 0x{pc:08x} not found in table!"
        c_x0 = int(cpu.x[0])
        c_v0 = cpu_get_v32(cpu, 0)

        assert int(cpu.sp) == sp0, f"SP not restored: 0x{cpu.sp:x} vs 0x{sp0:x}"

        if check_x0:
            assert uc_x0 == c_x0, f"x0 mismatch @ 0x{pc:08x}: UC=0x{uc_x0:016x} vs C=0x{c_x0:016x}"

        if check_v0:
            assert uc_v0 == c_v0, (
                f"v0 mismatch @ 0x{pc:08x}: UC=0x{uc_v0:08x} ({bits_f32(uc_v0)!r}) "
                f"vs C=0x{c_v0:08x} ({bits_f32(c_v0)!r})"
            )

        if check_logs:
            assert self.uc_log == self.c_log, (
                f"Call log mismatch @ 0x{pc:08x}:\n  UC={self.uc_log}\n  C ={self.c_log}"
            )

        for base, sz in (mem_regions or []):
            bu = self.read_uc(base, sz)
            bc = self.read_c(base, sz)
            if bu != bc:
                for off in range(0, sz, 4):
                    if bu[off:off+4] != bc[off:off+4]:
                        u_u = struct.unpack_from("<I", bu, off)[0]
                        c_u = struct.unpack_from("<I", bc, off)[0]
                        raise AssertionError(
                            f"Memory mismatch @ 0x{pc:08x} region 0x{base:08x}+0x{off:x}: "
                            f"UC=0x{u_u:08x} ({bits_f32(u_u)!r}) vs C=0x{c_u:08x} ({bits_f32(c_u)!r})"
                        )


# ============================================================================
# Shared setup for Field / PBC tests (0x0118b570, 0x0118b5e0, 0x01162ab0)
# ============================================================================

def setup_field_globals(h: Harness, state: dict):
    """Configures real global pointers and stubs only 0x01fef6b0, 0x01157ab0, 0x011578a0."""
    g_188_slot = struct.unpack("<Q", h.read_c(0x042d71a0, 8))[0]
    g_mgr_slot = struct.unpack("<Q", h.read_c(0x042d0de8, 8))[0]
    g_lay_slot = struct.unpack("<Q", h.read_c(0x042d1ba8, 8))[0]

    def mk_1fef6b0(is_uc):
        def fn(obj):
            val = state["fef_ret"]
            if is_uc:
                h.uc_log.append(("fef6b0",))
                obj.reg_write(UC_ARM64_REG_X0, val)
            else:
                h.c_log.append(("fef6b0",))
                obj.x[0] = val
        return fn

    def mk_1157ab0(is_uc):
        def fn(obj):
            if is_uc:
                x0 = obj.reg_read(UC_ARM64_REG_X0)
                x1 = obj.reg_read(UC_ARM64_REG_X1)
                pos = bytes(obj.mem_read(x1, 12))
                h.uc_log.append(("1157ab0", x0, pos))
                obj.reg_write(UC_ARM64_REG_X0, state["ab0_ret"](pos))
            else:
                x0, x1 = int(obj.x[0]), int(obj.x[1])
                pos = h.read_c(x1, 12)
                h.c_log.append(("1157ab0", x0, pos))
                obj.x[0] = state["ab0_ret"](pos)
        return fn

    def mk_11578a0(is_uc):
        def fn(obj):
            if is_uc:
                x0 = obj.reg_read(UC_ARM64_REG_X0)
                x1 = obj.reg_read(UC_ARM64_REG_X1)
                pos = bytes(obj.mem_read(x1, 12))
                h.uc_log.append(("11578a0", x0, pos))
                obj.reg_write(UC_ARM64_REG_X0, state["8a0_ret"](pos))
            else:
                x0, x1 = int(obj.x[0]), int(obj.x[1])
                pos = h.read_c(x1, 12)
                h.c_log.append(("11578a0", x0, pos))
                obj.x[0] = state["8a0_ret"](pos)
        return fn

    h.register_stub(0x01fef6b0, mk_1fef6b0(True), mk_1fef6b0(False))
    h.register_stub(0x01157ab0, mk_1157ab0(True), mk_1157ab0(False))
    h.register_stub(0x011578a0, mk_11578a0(True), mk_11578a0(False))
    return g_188_slot, g_mgr_slot, g_lay_slot


# ============================================================================
# 1. Test 0x0118b570 (Ground-attribute overlay lookup)
# ============================================================================

def test_0118b570(h: Harness, n_cases: int = 120):
    rng = random.Random(0x118b570)
    h.clear_stubs()
    state = {"fef_ret": 1, "ab0_ret": lambda p: 7, "8a0_ret": lambda p: 7}
    g_188_slot, g_mgr_slot, _ = setup_field_globals(h, state)

    mgr_va = HEAP_BASE + 0x1000
    pos_va = HEAP_BASE + 0x3000

    for tc in range(n_cases):
        h.zero_both(mgr_va, 0x1000)
        g_flag = 0 if tc % 7 == 0 else (HEAP_BASE + 0x200)
        h.write_u64_both(g_188_slot, g_flag, save_if_main=True)
        state["fef_ret"] = 0 if tc % 5 == 0 else rng.randint(1, 0xFFFF)

        if tc % 9 == 0:
            h.write_u64_both(g_mgr_slot, 0, save_if_main=True)
        else:
            h.write_u64_both(g_mgr_slot, mgr_va, save_if_main=True)
            h.write_u64_both(mgr_va + 0xa0, 0 if tc % 11 == 0 else (HEAP_BASE + 0x500))
            h.write_both(mgr_va + 0xf60, bytes([1 if tc % 6 == 0 else 0]))

        ret_v = rng.choice([0, 1, 7, 12, 0x34, 0xFF])
        state["ab0_ret"] = lambda _p, v=ret_v: v
        h.write_both(pos_va, struct.pack("<3f", rand_f32(rng, 200.0), rand_f32(rng, 20.0), rand_f32(rng, 200.0)))

        h.run_both(0x0118b570, regs={0: pos_va}, check_x0=True, check_logs=True)
    print(f"  [PASS] 0x0118b570 (ground-attr overlay lookup): {n_cases}/{n_cases} 0-ULP exact")


# ============================================================================
# 2. Test 0x0118b5e0 (Ground-attribute lookup, real 0x0152b280 + 0x0156d800 tree!)
# ============================================================================

def test_0118b5e0(h: Harness, n_cases: int = 120):
    rng = random.Random(0x118b5e0)
    h.clear_stubs()
    state = {"fef_ret": 1, "ab0_ret": lambda p: 7, "8a0_ret": lambda p: 7}
    g_188_slot, g_mgr_slot, g_lay_slot = setup_field_globals(h, state)

    mgr_va  = HEAP_BASE + 0x1000
    lay_mgr = HEAP_BASE + 0x2000
    lay_obj = HEAP_BASE + 0x2400
    tbl_obj = HEAP_BASE + 0x2800
    cells   = HEAP_BASE + 0x3000
    pos_va  = HEAP_BASE + 0x8000

    for tc in range(n_cases):
        h.zero_both(HEAP_BASE + 0x1000, 0x7100)
        h.write_u64_both(g_lay_slot, lay_mgr, save_if_main=True)

        if tc % 13 != 0:
            h.write_u64_both(lay_mgr + 0x1c0, lay_obj)
            if tc % 15 != 0:
                h.write_u64_both(lay_obj + 0xb0, tbl_obj)
                w, hh = 8, 8
                ox, oz = rng.randint(-4, 4), rng.randint(-4, 4)
                cap = w * hh if tc % 17 != 0 else 4
                h.write_u32_both(tbl_obj + 0x18, w)
                h.write_u32_both(tbl_obj + 0x1c, hh)
                h.write_u32_both(tbl_obj + 0x28, ox & 0xFFFFFFFF)
                h.write_u32_both(tbl_obj + 0x2c, oz & 0xFFFFFFFF)
                h.write_u32_both(tbl_obj + 0x30, cap)
                h.write_u64_both(tbl_obj + 0x38, cells)
                for ci in range(w * hh):
                    b = 0xFF if rng.random() < 0.5 else rng.randint(0, 10)
                    h.write_both(cells + ci * 0x68 + 0x1e, bytes([b]))

        # Default fallback cell byte @ 0x04460d30 + 0x1e
        h.write_both(0x04460d30 + 0x1e, bytes([0xFF if tc % 2 == 0 else 1]), save_if_main=True)

        g_flag = 0 if tc % 7 == 0 else (HEAP_BASE + 0x200)
        h.write_u64_both(g_188_slot, g_flag, save_if_main=True)
        state["fef_ret"] = 0 if tc % 5 == 0 else 1

        if tc % 9 == 0:
            h.write_u64_both(g_mgr_slot, 0, save_if_main=True)
        else:
            h.write_u64_both(g_mgr_slot, mgr_va, save_if_main=True)
            h.write_u64_both(mgr_va + 0xa0, 0 if tc % 11 == 0 else (HEAP_BASE + 0x500))
            h.write_both(mgr_va + 0xf60, bytes([1 if tc % 6 == 0 else 0]))

        ret_v = rng.choice([0, 3, 7, 15, 0x34])
        state["8a0_ret"] = lambda _p, v=ret_v: v

        if tc == 0:
            px, py, pz = 0.0, 0.0, 0.0
        elif tc == 1:
            px, py, pz = -0.0, 0.0, -0.0
        elif tc == 2:
            px, py, pz = float("nan"), 1.0, float("nan")
        elif tc == 3:
            px, py, pz = -5.0, 0.0, -10.0
        elif tc == 4:
            px, py, pz = 1e20, 0.0, -1e20
        else:
            px, py, pz = rand_f32(rng, 100.0), rand_f32(rng, 10.0), rand_f32(rng, 100.0)
        h.write_both(pos_va, struct.pack("<3f", px, py, pz))

        h.run_both(0x0118b5e0, regs={0: pos_va}, check_x0=True, check_logs=True)
    print(f"  [PASS] 0x0118b5e0 (ground-attr lookup + full 0x0156d800 tree): {n_cases}/{n_cases} 0-ULP exact")


# ============================================================================
# 3. Test 0x01162ab0 (Field .pbc 4-corner ground-attribute sampler)
# ============================================================================

def test_01162ab0(h: Harness, n_cases: int = 120):
    rng = random.Random(0x1162ab0)
    h.clear_stubs()
    state = {"fef_ret": 1, "ab0_ret": lambda p: 7, "8a0_ret": lambda p: 7}
    g_188_slot, g_mgr_slot, g_lay_slot = setup_field_globals(h, state)

    self_va  = HEAP_BASE + 0x1000
    pbc_va   = HEAP_BASE + 0x1200
    base_arr = HEAP_BASE + 0x2000
    ov_arr   = HEAP_BASE + 0x4000
    tile_va  = HEAP_BASE + 0x6000
    out_va   = HEAP_BASE + 0x6100
    mgr_va   = HEAP_BASE + 0x7000
    lay_mgr  = HEAP_BASE + 0x8000
    lay_obj  = HEAP_BASE + 0x8400
    tbl_obj  = HEAP_BASE + 0x8800
    cells    = HEAP_BASE + 0x9000

    for tc in range(n_cases):
        h.zero_both(HEAP_BASE + 0x1000, 0xC000)
        h.write_u64_both(self_va + 0x78, pbc_va)
        gw, gh = 8, 8
        h.write_u32_both(pbc_va + 0x30, gw)
        h.write_u32_both(pbc_va + 0x34, gh)
        h.write_u32_both(pbc_va + 0x40, gw * gh)
        h.write_u64_both(pbc_va + 0x48, base_arr)
        use_ov = (tc % 3 != 0)
        h.write_u32_both(pbc_va + 0x50, gw * gh if use_ov else 0)
        h.write_u64_both(pbc_va + 0x58, ov_arr if use_ov else 0)

        for i in range(gw * gh):
            b4 = bytes([rng.randint(0, 20) for _ in range(4)])
            o4 = bytes([7 if rng.random() < 0.5 else rng.randint(0, 20) for _ in range(4)])
            h.write_both(base_arr + i * 0x34 + 0x30, b4)
            h.write_both(ov_arr + i * 0x34 + 0x30, o4)

        # Layer table
        h.write_u64_both(g_lay_slot, lay_mgr, save_if_main=True)
        h.write_u64_both(lay_mgr + 0x1c0, lay_obj)
        h.write_u64_both(lay_obj + 0xb0, tbl_obj)
        h.write_u32_both(tbl_obj + 0x18, 8)
        h.write_u32_both(tbl_obj + 0x1c, 8)
        h.write_u32_both(tbl_obj + 0x28, 0)
        h.write_u32_both(tbl_obj + 0x2c, 0)
        h.write_u32_both(tbl_obj + 0x30, 64)
        h.write_u64_both(tbl_obj + 0x38, cells)
        for ci in range(64):
            h.write_both(cells + ci * 0x68 + 0x1e, bytes([0xFF if rng.random() < 0.5 else 2]))
        h.write_both(0x04460d30 + 0x1e, bytes([0xFF]), save_if_main=True)

        # Globals
        h.write_u64_both(g_188_slot, 0 if tc % 5 == 0 else (HEAP_BASE + 0x200), save_if_main=True)
        state["fef_ret"] = 0 if tc % 4 == 0 else 1
        h.write_u64_both(g_mgr_slot, mgr_va, save_if_main=True)
        h.write_u64_both(mgr_va + 0xa0, HEAP_BASE + 0x300)
        h.write_both(mgr_va + 0xf60, bytes([1 if tc % 7 == 0 else 0]))

        # Position-dependent return values so corner ordering is rigorously verified!
        def ab0_fn(pos_bytes, seed=tc):
            x, _y, z = struct.unpack("<3f", pos_bytes)
            v = (int(x * 4) + int(z * 4) + seed) & 0xF
            return 7 if (v & 3) == 0 else v

        def _8a0_fn(pos_bytes, seed=tc):
            x, _y, z = struct.unpack("<3f", pos_bytes)
            v = (int(x * 2) - int(z * 2) + seed * 3) & 0xF
            return 7 if (v & 3) == 1 else v

        state["ab0_ret"] = ab0_fn
        state["8a0_ret"] = _8a0_fn

        if tc == 0:
            tx, ty = -1, 0
        elif tc == 1:
            tx, ty = 0, -2
        elif tc == 2:
            tx, ty = 8, 3
        elif tc == 3:
            tx, ty = 3, 8
        elif tc == 4:
            tx, ty = 1000000, -1000000
        else:
            tx, ty = rng.randint(-1, 9), rng.randint(-1, 9)

        h.write_both(tile_va + 8, struct.pack("<ii", tx, ty))
        h.write_both(out_va, struct.pack("<4I", 0xAA, 0xBB, 0xCC, 0xDD))

        h.run_both(
            0x01162ab0,
            regs={0: self_va, 1: tile_va, 2: out_va, 3: out_va + 4, 4: out_va + 8, 5: out_va + 12},
            check_x0=True,
            mem_regions=[(out_va, 16)],
            check_logs=True,
        )
    print(f"  [PASS] 0x01162ab0 (field .pbc 4-corner sampler): {n_cases}/{n_cases} 0-ULP exact")


# ============================================================================
# 4. Test 0x02f5fe70 (Phive rigid-body / bone transform & AABB updater)
# ============================================================================

def test_02f5fe70(h: Harness, n_cases: int = 120):
    rng = random.Random(0x2f5fe70)
    h.clear_stubs()

    vfn_70 = STUB_BASE + 0x300
    state = {"mats": {}}

    def mk_vfn70(is_uc):
        def fn(obj):
            if is_uc:
                x0 = obj.reg_read(UC_ARM64_REG_X0)
                x1 = obj.reg_read(UC_ARM64_REG_X1)
                w2 = obj.reg_read(UC_ARM64_REG_X2) & 0xFFFFFFFF
                h.uc_log.append(("v70", x0, w2))
                mat = state["mats"].get((x0, w2), state["default_mat"])
                obj.mem_write(x1, mat)
            else:
                x0, x1, w2 = int(obj.x[0]), int(obj.x[1]), int(obj.x[2]) & 0xFFFFFFFF
                h.c_log.append(("v70", x0, w2))
                mat = state["mats"].get((x0, w2), state["default_mat"])
                ctypes.memmove(h.host_mem_ptr + x1, mat, len(mat))
        return fn

    def mk_30853a0(is_uc):
        def fn(obj):
            if is_uc:
                h.uc_log.append(("30853a0", obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF))
            else:
                h.c_log.append(("30853a0", int(obj.x[0]), int(obj.x[1]) & 0xFFFFFFFF))
        return fn

    def mk_30844a0(is_uc):
        def fn(obj):
            if is_uc:
                x0, x1 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1)
                raw = bytes(obj.mem_read(x1, 0x18))
                # Only initialized fields of 0x03082980 struct (+0..4, +8..13, +16..23; skip padding +5..7, +14..15)
                h.uc_log.append(("30844a0", x0, raw[0:5], raw[8:14], raw[16:24]))
            else:
                x0, x1 = int(obj.x[0]), int(obj.x[1])
                raw = h.read_c(x1, 0x18)
                h.c_log.append(("30844a0", x0, raw[0:5], raw[8:14], raw[16:24]))
        return fn

    def mk_2b2c160(is_uc):
        def fn(obj):
            if is_uc:
                x0, x1, w2 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1), obj.reg_read(UC_ARM64_REG_X2) & 0xFFFFFFFF
                h.uc_log.append(("2b2c160", x0, w2, bytes(obj.mem_read(x1, 0x30))))
            else:
                x0, x1, w2 = int(obj.x[0]), int(obj.x[1]), int(obj.x[2]) & 0xFFFFFFFF
                h.c_log.append(("2b2c160", x0, w2, h.read_c(x1, 0x30)))
        return fn

    def mk_311cc80(is_uc):
        def fn(obj):
            if is_uc:
                h.uc_log.append(("311cc80", obj.reg_read(UC_ARM64_REG_X0)))
            else:
                h.c_log.append(("311cc80", int(obj.x[0])))
        return fn

    h.register_stub(vfn_70, mk_vfn70(True), mk_vfn70(False), is_main_fn=False)
    h.register_stub(0x030853a0, mk_30853a0(True), mk_30853a0(False))
    h.register_stub(0x030844a0, mk_30844a0(True), mk_30844a0(False))
    h.register_stub(0x02b2c160, mk_2b2c160(True), mk_2b2c160(False))
    h.register_stub(0x0311cc80, mk_311cc80(True), mk_311cc80(False))

    self_va   = HEAP_BASE + 0x1000
    other_va  = HEAP_BASE + 0x1400
    x21_mat   = HEAP_BASE + 0x1800
    x27_va    = HEAP_BASE + 0x2000
    x8a_va    = HEAP_BASE + 0x2200
    b_arr     = HEAP_BASE + 0x2300
    b_ent     = HEAP_BASE + 0x2400
    obj_v     = HEAP_BASE + 0x2500
    vtbl_v    = HEAP_BASE + 0x2600
    arr1_va   = HEAP_BASE + 0x3000
    arr2_va   = HEAP_BASE + 0x3400
    e9_arr    = HEAP_BASE + 0x3800
    e10_arr   = HEAP_BASE + 0x4000
    arr18_va  = HEAP_BASE + 0x6000
    x25_va    = HEAP_BASE + 0x6400
    bodies_pt = HEAP_BASE + 0x6800
    body_objs = HEAP_BASE + 0x6A00
    body_cfgs = HEAP_BASE + 0x6E00
    e8_obj    = HEAP_BASE + 0x7000
    e8_boxes  = HEAP_BASE + 0x7200
    grp_ptrs  = HEAP_BASE + 0x8000
    grp_objs  = HEAP_BASE + 0x8200
    out_mats  = HEAP_BASE + 0x9000

    for tc in range(n_cases):
        h.zero_both(HEAP_BASE + 0x1000, 0xB000)
        state["mats"].clear()

        def rand_mat34(allow_nan=False, zero_col=False):
            vals = [rand_f32(rng, 2.0) for _ in range(12)]
            if zero_col:
                vals[0] = vals[4] = vals[8] = 0.0
            if allow_nan:
                vals[rng.randint(0, 11)] = float("nan")
            return struct.pack("<12f", *vals)

        state["default_mat"] = rand_mat34()
        h.write_u64_both(vtbl_v + 0x70, vfn_70)
        h.write_u64_both(obj_v + 0x00, vtbl_v)
        h.write_u64_both(b_ent + 0x00, obj_v)
        h.write_u64_both(b_arr + 0x00, b_ent)
        h.write_u64_both(b_arr + 0x08, b_ent)
        h.write_u64_both(x8a_va + 0x38, b_arr)

        if tc == 0:
            # Null x27 early exit
            h.write_u64_both(self_va + 0x50, 0)
            h.run_both(0x02f5fe70, regs={0: self_va, 1: 0, 2: x21_mat, 3: 0}, check_logs=True)
            continue

        h.write_u64_both(self_va + 0x50, x27_va)
        h.write_u64_both(x27_va + 0x28, 0 if tc == 1 else x8a_va)
        if tc == 1:
            h.run_both(0x02f5fe70, regs={0: self_va, 1: 0, 2: x21_mat, 3: 0}, check_logs=True)
            continue

        slot_idx = rng.randint(0, 2)
        n_groups = 0 if tc == 2 else rng.randint(1, 3)
        n_bones  = rng.randint(1, 3)
        n_bodies = rng.randint(0, 3)
        n_boxes  = rng.randint(1, 4)

        # x27 tables
        h.write_u32_both(x27_va + 0x08, 4)
        h.write_u64_both(x27_va + 0x10, arr2_va)
        h.write_u32_both(x27_va + 0x18, 4)
        h.write_u64_both(x27_va + 0x20, arr1_va)

        h.write_both(arr1_va + slot_idx * 0x38 + 0x30, struct.pack("<ii", 0, 0))
        h.write_u32_both(arr2_va + slot_idx * 0x10 + 0, max(n_groups, 1))
        h.write_u64_both(arr2_va + slot_idx * 0x10 + 8, e9_arr)

        for g in range(max(n_groups, 1)):
            g_e10 = e10_arr + g * 0x400
            h.write_u32_both(e9_arr + g * 0x10 + 0, n_bones)
            h.write_u64_both(e9_arr + g * 0x10 + 8, g_e10)
            for b in range(n_bones):
                ba = -1 if (tc % 11 == 0 and b == 0) else 0
                bb = -1 if (tc % 13 == 0 and b == 0) else (g * 4 + b)
                h.write_both(g_e10 + b * 0xa8 + 0x70, struct.pack("<hh", ba, bb))
                state["mats"][(obj_v, bb & 0xFFFFFFFF)] = rand_mat34(
                    allow_nan=(tc % 19 == 0 and b == n_bones - 1),
                    zero_col=(tc % 17 == 0 and b == 0),
                )

        # self + 0x10 / 0x18 -> x25
        h.write_u32_both(self_va + 0x10, 4)
        h.write_u64_both(self_va + 0x18, arr18_va)
        ent18 = arr18_va + slot_idx * 0x48
        h.write_u64_both(ent18 + 0x00, 0 if tc == 3 else x25_va)
        h.write_both(ent18 + 0x18, bytes([0x10 if tc % 3 == 0 else 0]))
        h.write_both(ent18 + 0x1b, bytes([0x10 if tc % 2 == 0 else 0]))

        # Flags & vectors
        use_other = (tc % 2 == 0)
        h.write_u32_both(self_va + 0x48, 0x10000 if (tc % 3 != 0) else 0)
        h.write_both(self_va + 0x4a, bytes([2 if tc % 2 == 0 else 0]))
        vec_vals = [0.0, 0.0, 0.0] if tc == 4 else [rand_f32(rng, 2.0) for _ in range(3)]
        pos_vals = [rand_f32(rng, 5.0) for _ in range(3)]
        h.write_both(self_va + 0xcc, struct.pack("<6f", *(vec_vals + pos_vals)))
        if use_other:
            h.write_both(other_va + 0x4a, bytes([1 if tc % 4 != 0 else 0]))
            h.write_both(other_va + 0x4b, bytes([4 if tc % 6 == 0 else 0]))
            h.write_u64_both(other_va + 0x50, x27_va if tc % 5 != 0 else 0)
            h.write_both(other_va + 0xcc, struct.pack("<6f", *(vec_vals + pos_vals)))

        # e8_obj + boxes
        h.write_u64_both(self_va + 0xe8, e8_obj)
        h.write_u64_both(e8_obj + 0x18, e8_boxes)
        h.write_u32_both(e8_obj + 0x20, n_boxes)
        for bi in range(n_boxes):
            bmin = [rand_f32(rng, 10.0) for _ in range(4)]
            bmax = [bmin[k] + abs(rand_f32(rng, 5.0)) for k in range(4)]
            h.write_both(e8_boxes + bi * 0x70 + 0x50, struct.pack("<4f", *bmin))
            h.write_both(e8_boxes + bi * 0x70 + 0x60, struct.pack("<4f", *bmax))

        # bodies
        h.write_u64_both(x25_va + 0x40, bodies_pt)
        h.write_u32_both(x25_va + 0x48, n_bodies)
        for bi in range(n_bodies):
            bo = body_objs + bi * 0x40
            bc = body_cfgs + bi * 0x200
            h.write_u64_both(bodies_pt + bi * 8, bo)
            h.write_u64_both(bo + 0x18, bc)
            h.write_both(bc + 0x13d, bytes([1 if (bi + tc) % 2 == 0 else 0]))

        # groups
        h.write_u64_both(x25_va + 0x30, grp_ptrs)
        h.write_u32_both(x25_va + 0x38, n_groups)
        for g in range(n_groups):
            go = grp_objs + g * 0x40
            h.write_u64_both(grp_ptrs + g * 8, go)
            h.write_u64_both(go + 0x18, out_mats + g * 0x400)
            h.write_u32_both(go + 0x20, n_bones)

        # x21 matrix (3x4)
        h.write_both(x21_mat, rand_mat34())

        h.run_both(
            0x02f5fe70,
            regs={0: self_va, 1: slot_idx, 2: x21_mat, 3: other_va if use_other else 0},
            mem_regions=[
                (self_va, 0x100),
                (e8_obj, 0x60),
                (e8_boxes, n_boxes * 0x70),
                (e10_arr, max(n_groups, 1) * 0x400),
                (out_mats, max(n_groups, 1) * 0x400),
            ],
            check_logs=True,
        )
    print(f"  [PASS] 0x02f5fe70 (Phive rigid-body/bone transform + AABB): {n_cases}/{n_cases} 0-ULP exact")


# ============================================================================
# 5. Test 0x019f0c80 (Insect/actor 2x2 walkability check + real 0x01162ab0!)
# ============================================================================

def test_019f0c80(h: Harness, n_cases: int = 120):
    rng = random.Random(0x19f0c80)
    h.clear_stubs()

    state = {
        "r0730": 1, "r3250": 0, "r9aa0": 0, "h7860": 10.0,
        "flag4b00": 0x20, "ref20": [0, 0, 1, 0], "ef20_idx": 0,
        "fef_ret": 0, "ab0_ret": lambda p: 7, "8a0_ret": lambda p: 7,
    }
    g_188_slot, g_mgr_slot, g_lay_slot = setup_field_globals(h, state)
    g_attr_slot = struct.unpack("<Q", h.read_c(0x042d3d88, 8))[0]
    g_item_def  = struct.unpack("<Q", h.read_c(0x042d25e0, 8))[0]

    item_ret_va = HEAP_BASE + 0x0500
    mgr_va      = HEAP_BASE + 0x1000
    pbc_va      = HEAP_BASE + 0x2200
    base_arr    = HEAP_BASE + 0x3000
    lay_mgr     = HEAP_BASE + 0x6000
    lay_obj     = HEAP_BASE + 0x6400
    tbl_obj     = HEAP_BASE + 0x6800
    cells       = HEAP_BASE + 0x7000

    def mk_019f0730(is_uc):
        def fn(obj):
            if is_uc:
                x0 = obj.reg_read(UC_ARM64_REG_X0)
                c = bytes(obj.mem_read(x0 + 8, 8))
                h.uc_log.append(("0730", c))
                obj.reg_write(UC_ARM64_REG_X0, state["r0730"])
            else:
                x0 = int(obj.x[0])
                c = h.read_c(x0 + 8, 8)
                h.c_log.append(("0730", c))
                obj.x[0] = state["r0730"]
        return fn

    def mk_01163250(is_uc):
        def fn(obj):
            if is_uc:
                x0, x1, x2 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1), obj.reg_read(UC_ARM64_REG_X2)
                c = bytes(obj.mem_read(x1 + 8, 8))
                m64 = struct.unpack("<Q", obj.mem_read(x2, 8))[0]
                h.uc_log.append(("3250", x0, c, m64))
                obj.reg_write(UC_ARM64_REG_X0, state["r3250"](c))
            else:
                x0, x1, x2 = int(obj.x[0]), int(obj.x[1]), int(obj.x[2])
                c = h.read_c(x1 + 8, 8)
                m64 = struct.unpack("<Q", h.read_c(x2, 8))[0]
                h.c_log.append(("3250", x0, c, m64))
                obj.x[0] = state["r3250"](c)
        return fn

    def mk_01a13760(is_uc):
        def fn(obj):
            if is_uc: h.uc_log.append(("3760",))
            else:     h.c_log.append(("3760",))
        return fn

    def mk_01a14d00(is_uc):
        def fn(obj):
            if is_uc:
                x2 = obj.reg_read(UC_ARM64_REG_X2)
                h.uc_log.append(("4d00", bytes(obj.mem_read(x2 + 8, 8))))
                obj.reg_write(UC_ARM64_REG_X0, item_ret_va)
            else:
                x2 = int(obj.x[2])
                h.c_log.append(("4d00", h.read_c(x2 + 8, 8)))
                obj.x[0] = item_ret_va
        return fn

    def mk_01f59aa0(is_uc):
        def fn(obj):
            if is_uc:
                x0 = obj.reg_read(UC_ARM64_REG_X0)
                h.uc_log.append(("9aa0", bytes(obj.mem_read(x0, 8))))
                obj.reg_write(UC_ARM64_REG_X0, state["r9aa0"])
            else:
                x0 = int(obj.x[0])
                h.c_log.append(("9aa0", h.read_c(x0, 8)))
                obj.x[0] = state["r9aa0"]
        return fn

    def mk_01157860(is_uc):
        def fn(obj):
            if is_uc:
                x0, x1 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1)
                h.uc_log.append(("7860", x0, bytes(obj.mem_read(x1 + 8, 8))))
                obj.reg_write(UC_ARM64_REG_V0, f32_bits(state["h7860"]))
            else:
                x0, x1 = int(obj.x[0]), int(obj.x[1])
                h.c_log.append(("7860", x0, h.read_c(x1 + 8, 8)))
                cpu_set_v32(obj, 0, f32_bits(state["h7860"]))
        return fn

    def mk_01164b00(is_uc):
        def fn(obj):
            if is_uc:
                x0, x1, x2 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1), obj.reg_read(UC_ARM64_REG_X2)
                h.uc_log.append(("4b00", x0, bytes(obj.mem_read(x1 + 8, 8))))
                obj.mem_write(x2 + 8, bytes([state["flag4b00"]]))
            else:
                x0, x1, x2 = int(obj.x[0]), int(obj.x[1]), int(obj.x[2])
                h.c_log.append(("4b00", x0, h.read_c(x1 + 8, 8)))
                ctypes.memmove(h.host_mem_ptr + x2 + 8, bytes([state["flag4b00"]]), 1)
        return fn

    def mk_0118ef20(is_uc):
        def fn(obj):
            if is_uc:
                x0, w1 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF
                h.uc_log.append(("ef20", x0, w1))
                obj.reg_write(UC_ARM64_REG_X0, 1 if (w1 in state["ok_attrs"]) else 0)
            else:
                x0, w1 = int(obj.x[0]), int(obj.x[1]) & 0xFFFFFFFF
                h.c_log.append(("ef20", x0, w1))
                obj.x[0] = 1 if (w1 in state["ok_attrs"]) else 0
        return fn

    for addr, mk in [
        (0x019f0730, mk_019f0730),
        (0x01163250, mk_01163250),
        (0x01a13760, mk_01a13760),
        (0x01a14d00, mk_01a14d00),
        (0x01f59aa0, mk_01f59aa0),
        (0x01157860, mk_01157860),
        (0x01164b00, mk_01164b00),
        (0x0118ef20, mk_0118ef20),
    ]:
        h.register_stub(addr, mk(True), mk(False))

    for tc in range(n_cases):
        h.zero_both(HEAP_BASE + 0x500, 0x8000)
        h.write_both(g_item_def, struct.pack("<HBBI", 0x1234, 1, 2, 0x55667788), save_if_main=True)
        h.write_both(item_ret_va, struct.pack("<HBBI", 0xABCD, 3, 4, 0x11223344))
        h.write_u64_both(g_attr_slot, HEAP_BASE + 0x9990, save_if_main=True)
        h.write_u64_both(g_188_slot, 0, save_if_main=True)

        # Field mgr + pbc
        h.write_u64_both(g_mgr_slot, mgr_va, save_if_main=True)
        h.write_u64_both(mgr_va + 0xa0, pbc_va)  # (mgr + 0x28) + 0x78 == mgr + 0xa0!
        h.write_u32_both(pbc_va + 0x30, 16)
        h.write_u32_both(pbc_va + 0x34, 16)
        h.write_u32_both(pbc_va + 0x40, 256)
        h.write_u64_both(pbc_va + 0x48, base_arr)
        for i in range(256):
            h.write_both(base_arr + i * 0x34 + 0x30, bytes([rng.randint(0, 15) for _ in range(4)]))

        h.write_u64_both(g_lay_slot, lay_mgr, save_if_main=True)
        h.write_u64_both(lay_mgr + 0x1c0, lay_obj)
        h.write_u64_both(lay_obj + 0xb0, tbl_obj)
        h.write_u32_both(tbl_obj + 0x18, 8)
        h.write_u32_both(tbl_obj + 0x1c, 8)
        h.write_u32_both(tbl_obj + 0x30, 64)
        h.write_u64_both(tbl_obj + 0x38, cells)
        h.write_both(0x04460d30 + 0x1e, bytes([0xFF]), save_if_main=True)

        state["r0730"] = 0 if tc % 11 == 0 else 1
        fail_tile = rng.randint(0, 5)
        state["r3250"] = lambda c, ft=fail_tile, t=tc: (1 if (t % 7 == 0 and (struct.unpack("<ii", c)[0] & 1) == (ft & 1)) else 0)
        state["r9aa0"] = 1 if tc % 9 == 0 else 0
        state["h7860"] = rand_f32(rng, 25.0)
        state["flag4b00"] = rng.choice([0, 0x20, 0x40, 0x60, 0x1F])
        state["ok_attrs"] = set(rng.sample(range(16), rng.randint(0, 6)))

        tx = rng.randint(-3, 14)
        ty = rng.randint(-3, 14)
        s8 = rand_f32(rng, 25.0) if tc != 5 else float("nan")

        h.run_both(
            0x019f0c80,
            regs={0: tx & 0xFFFFFFFF, 1: ty & 0xFFFFFFFF},
            fregs={0: f32_bits(s8)},
            check_x0=True,
            check_logs=True,
        )
    print(f"  [PASS] 0x019f0c80 (insect/actor 2x2 walkability + real 0x01162ab0): {n_cases}/{n_cases} 0-ULP exact")


# ============================================================================
# 6. Test 0x01173690 (Field .pbc grid-area tile & neighbor updater)
# ============================================================================

def test_01173690(h: Harness, n_cases: int = 120):
    rng = random.Random(0x1173690)
    h.clear_stubs()

    state = {"ba0_ret": 1, "ba40_ret": 0}

    def mk_nbr_query(tag):
        def mk(is_uc):
            def fn(obj):
                if is_uc:
                    x0, w1, w2 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF, obj.reg_read(UC_ARM64_REG_X2) & 0xFFFFFFFF
                    x3, x4, w5 = obj.reg_read(UC_ARM64_REG_X3), obj.reg_read(UC_ARM64_REG_X4), obj.reg_read(UC_ARM64_REG_X5) & 0xFF
                    c3 = bytes(obj.mem_read(x3 + 8, 8))
                    c4 = bytes(obj.mem_read(x4 + 8, 8))
                    h.uc_log.append((tag, x0, w1, w2, c3, c4, w5))
                    obj.reg_write(UC_ARM64_REG_X0, (w1 * 3 + w2 + w5) & 0xFF)
                else:
                    x0, w1, w2 = int(obj.x[0]), int(obj.x[1]) & 0xFFFFFFFF, int(obj.x[2]) & 0xFFFFFFFF
                    x3, x4, w5 = int(obj.x[3]), int(obj.x[4]), int(obj.x[5]) & 0xFF
                    c3 = h.read_c(x3 + 8, 8)
                    c4 = h.read_c(x4 + 8, 8)
                    h.c_log.append((tag, x0, w1, w2, c3, c4, w5))
                    obj.x[0] = (w1 * 3 + w2 + w5) & 0xFF
            return fn
        return mk

    def mk_nbr_apply(tag):
        def mk(is_uc):
            def fn(obj):
                if is_uc:
                    a = [obj.reg_read(r) for r in (UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3, UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6)]
                    p2 = bytes(obj.mem_read(a[2], 12))
                    p3 = bytes(obj.mem_read(a[3], 12))
                    c4 = bytes(obj.mem_read(a[4] + 8, 8))
                    h.uc_log.append((tag, a[0], a[1], p2, p3, c4, a[5] & 0xFFFFFFFF, a[6] & 0xFFFFFFFF))
                else:
                    a = [int(obj.x[i]) for i in range(7)]
                    p2 = h.read_c(a[2], 12)
                    p3 = h.read_c(a[3], 12)
                    c4 = h.read_c(a[4] + 8, 8)
                    h.c_log.append((tag, a[0], a[1], p2, p3, c4, a[5] & 0xFFFFFFFF, a[6] & 0xFFFFFFFF))
            return fn
        return mk

    def mk_quad_apply(tag):
        def mk(is_uc):
            def fn(obj):
                if is_uc:
                    a = [obj.reg_read(r) for r in (UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3, UC_ARM64_REG_X4, UC_ARM64_REG_X5)]
                    cell = bytes(obj.mem_read(a[2], 0x34))
                    c3 = bytes(obj.mem_read(a[3] + 8, 8))
                    h.uc_log.append((tag, a[0], a[1], cell, c3, a[4] & 0xFFFFFFFF, a[5] & 0xFFFFFFFF))
                else:
                    a = [int(obj.x[i]) for i in range(6)]
                    cell = h.read_c(a[2], 0x34)
                    c3 = h.read_c(a[3] + 8, 8)
                    h.c_log.append((tag, a[0], a[1], cell, c3, a[4] & 0xFFFFFFFF, a[5] & 0xFFFFFFFF))
            return fn
        return mk

    def mk_1186ba0(is_uc):
        def fn(obj):
            if is_uc:
                v = struct.unpack("<I", obj.mem_read(obj.reg_read(UC_ARM64_REG_X0), 4))[0]
                h.uc_log.append(("6ba0", v))
                obj.reg_write(UC_ARM64_REG_X0, state["ba0_ret"](v))
            else:
                v = struct.unpack("<I", h.read_c(int(obj.x[0]), 4))[0]
                h.c_log.append(("6ba0", v))
                obj.x[0] = state["ba0_ret"](v)
        return fn

    def mk_118ba40(is_uc):
        def fn(obj):
            if is_uc:
                h.uc_log.append(("ba40",))
                obj.reg_write(UC_ARM64_REG_X0, state["ba40_ret"])
            else:
                h.c_log.append(("ba40",))
                obj.x[0] = state["ba40_ret"]
        return fn

    for addr, tag in [(0x01174070, "4070"), (0x01174680, "4680"), (0x01174c90, "4c90"), (0x011752c0, "52c0")]:
        mk = mk_nbr_query(tag)
        h.register_stub(addr, mk(True), mk(False))
    for addr, tag in [(0x011743b0, "43b0"), (0x011749c0, "49c0"), (0x01174fd0, "4fd0"), (0x01175600, "5600")]:
        mk = mk_nbr_apply(tag)
        h.register_stub(addr, mk(True), mk(False))
    for addr, tag in [(0x011758e0, "58e0"), (0x01175d70, "5d70"), (0x01176200, "6200"), (0x01176680, "6680")]:
        mk = mk_quad_apply(tag)
        h.register_stub(addr, mk(True), mk(False))
    h.register_stub(0x01186ba0, mk_1186ba0(True), mk_1186ba0(False))
    h.register_stub(0x0118ba40, mk_118ba40(True), mk_118ba40(False))

    pbc_va   = HEAP_BASE + 0x1000
    base_arr = HEAP_BASE + 0x2000
    ov_arr   = HEAP_BASE + 0x4000
    ctx_va   = HEAP_BASE + 0x10000

    for tc in range(n_cases):
        h.zero_both(HEAP_BASE + 0x1000, 0x5000)
        h.zero_both(ctx_va + 0x4ca0, 0x40)

        gw, gh = 6, 6
        h.write_u32_both(pbc_va + 0x30, gw)
        h.write_u32_both(pbc_va + 0x34, gh)
        h.write_u32_both(pbc_va + 0x40, gw * gh)
        h.write_u64_both(pbc_va + 0x48, base_arr)
        use_ov = (tc % 3 != 0)
        h.write_u32_both(pbc_va + 0x50, gw * gh if use_ov else 0)
        h.write_u64_both(pbc_va + 0x58, ov_arr if use_ov else 0)

        for i in range(gw * gh):
            bdata = struct.pack("<12f", *[rand_f32(rng, 10.0) for _ in range(12)]) + bytes([rng.randint(0, 10) for _ in range(4)])
            odata = struct.pack("<12f", *[rand_f32(rng, 10.0) for _ in range(12)]) + bytes([7 if rng.random() < 0.5 else rng.randint(0, 10) for _ in range(4)])
            h.write_both(base_arr + i * 0x34, bdata)
            h.write_both(ov_arr + i * 0x34, odata)

        # Two corners in world coords (~ -5..35)
        p0x, p0z = rng.uniform(-5.0, 32.0), rng.uniform(-5.0, 32.0)
        p1x, p1z = p0x + rng.uniform(-12.0, 12.0), p0z + rng.uniform(-12.0, 12.0)
        h.write_both(ctx_va + 0x4ca4, struct.pack("<3f", p0x, 0.0, p0z))
        h.write_both(ctx_va + 0x4cb0, struct.pack("<3f", p1x, 0.0, p1z))
        h.write_both(ctx_va + 0x4cc0, bytes([tc & 1]))

        state["ba0_ret"] = lambda v, t=tc: 1 if ((v + t) & 1) == 0 else 0
        state["ba40_ret"] = 1 if (tc % 4 == 0) else 0

        h.run_both(0x01173690, regs={0: pbc_va, 1: ctx_va}, check_logs=True)
    print(f"  [PASS] 0x01173690 (field .pbc grid-area updater): {n_cases}/{n_cases} 0-ULP exact")


# ============================================================================
# 7. Test 0x0294fa50 (g3d::AnimCurveObj::Eval)
# ============================================================================

def test_0294fa50(h: Harness, n_cases: int = 120):
    rng = random.Random(0x294fa50)
    h.clear_stubs()

    eval_stub  = STUB_BASE + 0x400
    veval_stub = STUB_BASE + 0x410

    def mk_eval(tag):
        def mk(is_uc):
            def fn(obj):
                if is_uc:
                    x0 = obj.reg_read(UC_ARM64_REG_X0)
                    s0_u = obj.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF
                    h.uc_log.append((tag, x0, s0_u))
                    res = bits_f32(s0_u) * 0.75 + 1.25
                    obj.reg_write(UC_ARM64_REG_V0, f32_bits(res))
                else:
                    x0 = int(obj.x[0])
                    s0_u = cpu_get_v32(obj, 0)
                    h.c_log.append((tag, x0, s0_u))
                    res = bits_f32(s0_u) * 0.75 + 1.25
                    cpu_set_v32(obj, 0, f32_bits(res))
            return fn
        return mk

    h.register_stub(eval_stub, mk_eval("direct")(True), mk_eval("direct")(False), is_main_fn=False)
    h.register_stub(veval_stub, mk_eval("virt")(True), mk_eval("virt")(False), is_main_fn=False)

    tbl_va  = HEAP_BASE + 0x1000
    obj_va  = HEAP_BASE + 0x2000
    vtbl_va = HEAP_BASE + 0x2400
    h.write_u64_both(0x04318f48, tbl_va, save_if_main=True)
    h.write_u64_both(vtbl_va + 0x20, veval_stub)

    # Populate 8x3 member-fn ptr table (mix direct & virtual with non-overlapping this-adjustments)
    this_offs = [0x00, 0x30, 0x38]
    for row in range(8):
        for col in range(3):
            ent = tbl_va + row * 0x30 + col * 0x10
            toff = this_offs[col]
            if (row + col) % 2 == 0:
                # Direct: fn ptr, adj = (this_off << 1) | 0
                h.write_u64_both(ent + 0, eval_stub)
                h.write_u64_both(ent + 8, toff << 1)
            else:
                # Virtual: vtbl offset 0x20, adj = (this_off << 1) | 1
                h.write_u64_both(ent + 0, 0x20)
                h.write_u64_both(ent + 8, (toff << 1) | 1)

    for tc in range(n_cases):
        h.zero_both(obj_va, 0x80)
        for toff in this_offs:
            h.write_u64_both(obj_va + toff, vtbl_va)

        pre_mode  = rng.randint(0, 3)
        post_mode = rng.randint(0, 3)
        row       = rng.randint(0, 7)
        col       = rng.randint(0, 2)
        flags     = (post_mode << 12) | (pre_mode << 8) | (row << 4) | (col << 2)
        h.write_both(obj_va + 0x10, struct.pack("<H", flags))

        start = rand_f32(rng, 20.0)
        end   = start + rng.uniform(0.5, 60.0)
        scale = rand_f32(rng, 4.0)
        off   = rand_f32(rng, 10.0)
        delta = rand_f32(rng, 10.0)
        h.write_both(obj_va + 0x18, struct.pack("<5f", start, end, scale, off, delta))

        if tc == 0:
            frame = start
        elif tc == 1:
            frame = end
        elif tc == 2:
            frame = float("nan")
        elif tc == 3:
            frame = -0.0
        elif tc == 4:
            frame = start - 100.0
        elif tc == 5:
            frame = end + 100.0
        else:
            kind = tc % 4
            if kind == 0:
                frame = rng.uniform(start, end)
            elif kind == 1:
                frame = start - rng.uniform(0.01, 200.0)
            elif kind == 2:
                frame = end + rng.uniform(0.01, 200.0)
            else:
                frame = rand_f32(rng, 100.0)

        h.run_both(
            0x0294fa50,
            regs={0: obj_va},
            fregs={0: f32_bits(frame)},
            check_v0=True,
            check_logs=True,
        )
    print(f"  [PASS] 0x0294fa50 (g3d::AnimCurveObj::Eval): {n_cases}/{n_cases} 0-ULP exact")


# ============================================================================
# 8. Test 0x0204c9e0 (3D audio/camera distance & projection, ZERO STUBS!)
# ============================================================================

def test_0204c9e0(h: Harness, n_cases: int = 120):
    rng = random.Random(0x204c9e0)
    h.clear_stubs()  # ZERO STUBS! Runs real ARM64 0x0204c9e0 + 0x0204c730 + 0x0298b4b0 + 0x0298b440!

    self_va  = HEAP_BASE + 0x1000
    out_va   = HEAP_BASE + 0x2000
    in_va    = HEAP_BASE + 0x2100
    p70_va   = HEAP_BASE + 0x2200
    arr_va   = HEAP_BASE + 0x2400
    nodes_va = HEAP_BASE + 0x2600

    for tc in range(n_cases):
        h.zero_both(HEAP_BASE + 0x1000, 0x2000)

        if tc == 0:
            # Null x0+0x50 early exit
            h.write_u64_both(self_va + 0x50, 0)
            h.write_both(out_va, struct.pack("<6f", 1, 2, 3, 4, 5, 6))
            h.run_both(0x0204c9e0, regs={0: self_va, 1: out_va, 2: in_va}, mem_regions=[(out_va, 24)])
            continue

        h.write_u64_both(self_va + 0x50, HEAP_BASE + 0x500)
        h.write_both(self_va + 0x81, bytes([0 if tc % 7 == 0 else 1]))
        h.write_both(self_va + 0x98, bytes([1 if tc % 2 == 0 else 0]))
        h.write_both(self_va + 0xa0, bytes([0 if tc % 5 == 0 else 1]))

        t_lo = rand_f32(rng, 2.0)
        t_hi = rand_f32(rng, 2.0)
        h.write_f32_both(self_va + 0x68, t_lo)
        h.write_f32_both(self_va + 0x78, t_hi)

        # a (self+0xf8) and b (either self+0x70 ptr or self+0x104)
        ax, ay, az = rand_f32(rng, 30.0), rand_f32(rng, 30.0), rand_f32(rng, 30.0)
        if tc in (1, 2):
            # Degenerate zero-length segment (a == b)
            bx, by, bz = ax, ay, az
        elif tc == 3:
            # Tiny segment below eps
            bx, by, bz = ax + 1e-8, ay, az
        elif tc == 4:
            # NaN input
            bx, by, bz = float("nan"), 1.0, 2.0
        else:
            bx, by, bz = rand_f32(rng, 30.0), rand_f32(rng, 30.0), rand_f32(rng, 30.0)

        h.write_both(self_va + 0xf8, struct.pack("<3f", ax, ay, az))
        if tc % 3 == 0:
            h.write_u64_both(self_va + 0x70, p70_va)
            h.write_both(p70_va, struct.pack("<3f", bx, by, bz))
            h.write_both(self_va + 0x104, struct.pack("<3f", rand_f32(rng, 20.0), rand_f32(rng, 20.0), rand_f32(rng, 20.0)))
        else:
            h.write_u64_both(self_va + 0x70, 0)
            h.write_both(self_va + 0x104, struct.pack("<3f", bx, by, bz))

        h.write_both(self_va + 0x8c, struct.pack("<3f", rand_f32(rng, 30.0), rand_f32(rng, 30.0), rand_f32(rng, 30.0)))
        h.write_f32_both(self_va + 0xa4, rng.uniform(-1.5, 2.5))

        # Curve angle lookup table at self+0x120 / 0x128
        n_nodes = 0 if tc % 11 == 0 else rng.randint(1, 5)
        h.write_u32_both(self_va + 0x120, n_nodes)
        h.write_u64_both(self_va + 0x128, arr_va)
        cur_t = -20.0
        for i in range(n_nodes):
            cur_t += rng.uniform(5.0, 40.0)
            nd = nodes_va + i * 16
            h.write_u64_both(arr_va + i * 8, nd)
            h.write_both(nd, struct.pack("<If", rng.randint(0, 4), cur_t))

        if tc == 5:
            qx, qy, qz = 0.0, float("nan"), 1.0
        elif tc == 6:
            qx, qy, qz = -0.0, -0.0, -0.0
        else:
            qx, qy, qz = rand_f32(rng, 40.0), rand_f32(rng, 40.0), rand_f32(rng, 40.0)
        h.write_both(in_va, struct.pack("<3f", qx, qy, qz))

        h.run_both(
            0x0204c9e0,
            regs={0: self_va, 1: out_va, 2: in_va},
            mem_regions=[(out_va, 24)],
        )
    print(f"  [PASS] 0x0204c9e0 (3D audio/camera distance + projection, 0 stubs): {n_cases}/{n_cases} 0-ULP exact")


def main():
    main_nso = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_MAIN_NSO
    if not main_nso.exists():
        print(f"ERROR: main NSO not found at {main_nso}")
        sys.exit(1)

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        n_entries = lib.test_entry_count()
        pcs = [lib.test_entry_pc(i) for i in range(n_entries)]
        print(f"Compiled runtime/hle/game_hot_hle_t6.c ({n_entries} HLE entries): {[hex(p) for p in pcs]}")
        h = Harness(main_nso, lib)

        test_0118b570(h, 120)
        test_0118b5e0(h, 120)
        test_01162ab0(h, 120)
        test_02f5fe70(h, 120)
        test_019f0c80(h, 120)
        test_01173690(h, 120)
        test_0294fa50(h, 120)
        test_0204c9e0(h, 120)

    print("\nALL 8 TIER-6 NATIVE C HLEs PASSED 960/960 0-ULP BIT-EXACT UNICORN TESTS!")


if __name__ == "__main__":
    main()
