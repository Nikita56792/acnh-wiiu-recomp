#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for Tier-8 HLEs
(runtime/hle/game_hot_hle_t8.c), inlined 0x0295a910 inside game_hot_hle_t3.c, and upgraded
staggered Havok Cloth / ClothInstance gating in runtime/hle/acnh_perf_hooks.c.

Compiles runtime/hle/game_hot_hle_t8.c on the host (using real runtime/include/cpu.h and
guest_mem.h) and runs Unicorn UC_ARCH_ARM64 directly on the actual ACNH v1.0.0 `main` NSO bytes
across 100+ randomized + targeted edge-case inputs for EVERY Tier-8 HLE function.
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
    UC_ARM64_REG_X8, UC_ARM64_REG_X30, UC_ARM64_REG_SP,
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
#include "game_hot_hle.h"
#include "game_hot_hle_t3.h"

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

uint32_t test_host_powf_bits(uint32_t ua, uint32_t ub) {
    float a, b, r;
    memcpy(&a, &ua, 4);
    memcpy(&b, &ub, 4);
    r = powf(a, b);
    uint32_t ur;
    memcpy(&ur, &r, 4);
    return ur;
}

uint32_t test_entry_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_t8_entries(&n);
    return n;
}

uint32_t test_entry_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t8_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t8_entries(&n);
    for (uint32_t i = 0; i < n; i++) {
        if (e[i].guest_pc == pc) {
            g_guest_base = c->mem;
            e[i].fn(c);
            return 1;
        }
    }
    return 0;
}
int test_invoke_t3_0295a1d0(Cpu *c) {
    g_guest_base = c->mem;
    hle_game_0295a1d0(c);
    return 1;
}
"""


def compile_host_lib(tmpdir: Path) -> ctypes.CDLL:
    harness_c = tmpdir / "harness.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmpdir / "libgame_hot_hle_t8_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        "-DGAME_HOT_HLE_T3_INLINE_TEST",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t8.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t3.c"),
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
    lib.test_host_powf_bits.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
    lib.test_host_powf_bits.restype = ctypes.c_uint32
    lib.test_entry_count.restype = ctypes.c_uint32
    lib.test_entry_pc.argtypes = [ctypes.c_uint32]
    lib.test_entry_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    lib.test_invoke_t3_0295a1d0.argtypes = [ctypes.POINTER(Cpu)]
    lib.test_invoke_t3_0295a1d0.restype = ctypes.c_int
    return lib


def f32_bits(f: float) -> int:
    return struct.unpack("<I", struct.pack("<f", f))[0]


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

        # GOT entries for PLT imports used by Tier-8 functions
        self.plt_targets = {
            0x0320e3e0: (0x042ce7b8, STUB_BASE + 0x100),  # __cxa_guard_acquire
            0x0320e3f0: (0x042ce7c0, STUB_BASE + 0x110),  # __cxa_guard_release
            0x0320ec70: (0x042cec00, STUB_BASE + 0x120),  # powf
            0x0320e570: (0x042ce880, STUB_BASE + 0x130),  # sqrtf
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
        self._install_default_stubs()

    def _install_default_stubs(self):
        # powf stub at STUB_BASE + 0x120 (used via GOT 0x042cec00)
        _, pow_stub = self.plt_targets[0x0320ec70]

        def uc_pow(uc):
            ua = uc.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF
            ub = uc.reg_read(UC_ARM64_REG_V1) & 0xFFFFFFFF
            uc.reg_write(UC_ARM64_REG_V0, self.lib.test_host_powf_bits(ua, ub))

        def c_pow(cpu):
            ua = cpu_get_v32(cpu, 0)
            ub = cpu_get_v32(cpu, 1)
            cpu_set_v32(cpu, 0, self.lib.test_host_powf_bits(ua, ub))

        self.uc_stubs[pow_stub] = uc_pow
        self.c_stubs[pow_stub] = c_pow
        self.c_stubs[0x0320ec70] = c_pow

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
        self._install_default_stubs()

    def register_plt_stub(self, plt_va: int, uc_fn, c_fn):
        _, stub_pc = self.plt_targets[plt_va]
        self.uc_stubs[stub_pc] = uc_fn
        self.c_stubs[plt_va] = c_fn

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

    def write_u8_both(self, addr: int, val: int, save_if_main: bool = False):
        self.write_both(addr, bytes([val & 0xFF]), save_if_main=save_if_main)

    def write_u16_both(self, addr: int, val: int, save_if_main: bool = False):
        self.write_both(addr, struct.pack("<H", val & 0xFFFF), save_if_main=save_if_main)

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
                 check_x0: bool = False, check_v0: bool = False, check_v0_v2: bool = False,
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

        self.mu.emu_start(pc, RET_LR)

        cpu = Cpu()
        cpu.mem = self.host_mem_ptr
        cpu.sp = sp0
        cpu.x[30] = RET_LR
        for i, val in regs.items():
            cpu.x[i] = val & 0xFFFFFFFFFFFFFFFF
        for i, val in fregs.items():
            cpu_set_v32(cpu, i, val)

        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"PC 0x{pc:08x} not found in Tier-8 table!"
        assert cpu.sp == sp0, f"SP clobbered: 0x{cpu.sp:x} != 0x{sp0:x}"

        if check_x0:
            uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
            c_x0 = cpu.x[0]
            assert uc_x0 == c_x0, f"0x{pc:08x} x0 mismatch: uc=0x{uc_x0:x} c=0x{c_x0:x}"
        if check_v0:
            uc_v0 = self.mu.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF
            c_v0 = cpu_get_v32(cpu, 0)
            assert uc_v0 == c_v0, f"0x{pc:08x} v0 mismatch: uc=0x{uc_v0:08x} c=0x{c_v0:08x}"
        if check_v0_v2:
            for vi, vr in enumerate((UC_ARM64_REG_V0, UC_ARM64_REG_V1, UC_ARM64_REG_V2)):
                uc_v = self.mu.reg_read(vr) & 0xFFFFFFFF
                c_v = cpu_get_v32(cpu, vi)
                assert uc_v == c_v, f"0x{pc:08x} v{vi} mismatch: uc=0x{uc_v:08x} c=0x{c_v:08x}"
        if mem_regions:
            for base, sz in mem_regions:
                uc_b = self.read_uc(base, sz)
                c_b = self.read_c(base, sz)
                if uc_b != c_b:
                    for off in range(sz):
                        if uc_b[off] != c_b[off]:
                            raise AssertionError(
                                f"0x{pc:08x} mem mismatch at 0x{base+off:08x} (+0x{off:x}): "
                                f"uc={uc_b[off:off+16].hex()} c={c_b[off:off+16].hex()}"
                            )
        if check_logs:
            assert self.uc_log == self.c_log, f"0x{pc:08x} call log mismatch:\n  uc={self.uc_log}\n  c ={self.c_log}"


# ============================================================================
# Individual Function Differential Tests (12 Tier-8 HLEs)
# ============================================================================

def test_0172c120(h: Harness, rng: random.Random) -> int:
    n = 150
    arg_blk = HEAP_BASE + 0x100
    grid    = HEAP_BASE + 0x200
    cells   = HEAP_BASE + 0x1000
    p_gx, p_gz, p_b1, p_b2, p_off = (
        HEAP_BASE + 0x300, HEAP_BASE + 0x310, HEAP_BASE + 0x320,
        HEAP_BASE + 0x330, HEAP_BASE + 0x340,
    )
    h.write_u64_both(arg_blk + 0x00, p_gx)
    h.write_u64_both(arg_blk + 0x08, p_gz)
    h.write_u64_both(arg_blk + 0x10, p_b1)
    h.write_u64_both(arg_blk + 0x18, p_b2)
    h.write_u64_both(arg_blk + 0x20, p_off)

    gw, gh = 6, 6
    h.write_u32_both(grid + 0x00, gw)
    h.write_u32_both(grid + 0x04, gh)
    h.write_u64_both(grid + 0x08, cells)

    for i in range(n):
        h.zero_both(cells, gw * gh * 0x3c)
        for cidx in range(gw * gh):
            cva = cells + cidx * 0x3c
            active = 0 if (i % 13 == 0 and cidx == 0) else (1 if rng.random() < 0.78 else 0)
            h.write_u8_both(cva + 0x20, active)
            for off in (0x24, 0x28, 0x2c, 0x30, 0x34, 0x38):
                h.write_f32_both(cva + off, rand_f32(rng, 2.0))

        if i % 13 == 0:
            # Inactive cell / OOB early-exit path (x20 + 0x20 == 0)
            h.write_u8_both(cells + 0x20, 0)
            gx, gz = gw + 1, gh + 1
        else:
            gx = rng.randint(0, gw - 1)
            gz = rng.randint(0, gh - 1)
        h.write_u32_both(p_gx, gx)
        h.write_u32_both(p_gz, gz)
        h.write_u8_both(p_b1, rng.choice([0, 1, 2]))
        h.write_u8_both(p_b2, rng.choice([0, 1, 3]))
        ox = rng.choice([0.0, -0.0, -0.5, 0.5, -0.25, 0.25, rng.uniform(-0.5, 0.5)])
        oz = rng.choice([0.0, -0.0, -0.5, 0.5, -0.25, 0.25, rng.uniform(-0.5, 0.5)])
        h.write_f32_both(p_off + 0x0, ox)
        h.write_f32_both(p_off + 0x4, 0.0)
        h.write_f32_both(p_off + 0x8, oz)

        h.run_both(0x0172c120, regs={0: arg_blk, 1: grid}, check_v0_v2=True)
    return n


def test_0295a910(h: Harness, rng: random.Random) -> int:
    n = 150
    obj   = HEAP_BASE + 0x100
    dst   = HEAP_BASE + 0x1000
    src   = HEAP_BASE + 0x300
    # Provide SinCosSampleTable (256 entries * 16 bytes), FloatPi, AngleIndexHalfRound
    tbl   = HEAP_BASE + 0x4000
    p_hr  = HEAP_BASE + 0x3000
    p_pi  = HEAP_BASE + 0x3010
    h.write_u32_both(p_hr, 0x80000000)
    h.write_f32_both(p_pi, math.pi)
    for k in range(256):
        a0 = (k / 256.0) * 2.0 * math.pi
        a1 = ((k + 1) / 256.0) * 2.0 * math.pi
        s0, c0 = math.sin(a0), math.cos(a0)
        h.write_f32_both(tbl + k * 16 + 0, s0)
        h.write_f32_both(tbl + k * 16 + 4, c0)
        h.write_f32_both(tbl + k * 16 + 8, math.sin(a1) - s0)
        h.write_f32_both(tbl + k * 16 + 12, math.cos(a1) - c0)

    h.write_u64_both(0x043179e0, p_hr, save_if_main=True)
    h.write_u64_both(0x04317890, p_pi, save_if_main=True)
    h.write_u64_both(0x043179e8, tbl, save_if_main=True)

    try:
        for i in range(n):
            pow_mode = 1 if (i % 4 == 0) else 0
            bidx = rng.randint(0, 7)
            h.zero_both(dst, 8 * 0x50)
            h.write_u8_both(obj + 0x0c, pow_mode | (rng.randint(0, 3) << 1))
            h.write_u32_both(src + 0x00, rng.getrandbits(32))
            for off in (0x04, 0x08, 0x0c):
                v = rng.uniform(0.2, 3.0) if pow_mode else rand_f32(rng, 4.0)
                h.write_f32_both(src + off, v)
            for off in (0x10, 0x14, 0x18):
                h.write_f32_both(src + off, rand_f32(rng, 20.0))
            for off in (0x20, 0x24, 0x28):
                h.write_f32_both(src + off, rand_f32(rng, 6.28))

            dva = dst + bidx * 0x50
            for off in range(0, 0x40, 4):
                h.write_f32_both(dva + off, rand_f32(rng, 2.0))
            h.write_u32_both(dva + 0x40, rng.getrandbits(32))
            prev_w = rng.choice([0.0, 0.0005, 0.5, 1.0]) if pow_mode else rand_f32(rng, 2.0)
            h.write_f32_both(dva + 0x44, prev_w)

            w = rng.uniform(0.05, 1.0) if pow_mode else rand_f32(rng, 2.0)
            h.run_both(
                0x0295a910,
                regs={0: obj, 1: dst, 2: src, 3: bidx},
                fregs={0: f32_bits(w)},
                mem_regions=[(dst, 8 * 0x50)],
            )
    finally:
        h.clear_stubs()
    return n


def test_0295bf10(h: Harness, rng: random.Random) -> int:
    n = 120
    obj  = HEAP_BASE + 0x100
    skel = HEAP_BASE + 0x200
    src  = HEAP_BASE + 0x1000
    dst  = HEAP_BASE + 0x3000

    h.write_u64_both(obj + 0x00, src)
    h.write_u64_both(skel + 0x18, dst)

    for i in range(n):
        cnt = 0 if i == 0 else rng.randint(1, 10)
        h.write_u16_both(obj + 0x0a, cnt)
        h.zero_both(src, max(1, cnt) * 0x50)
        h.zero_both(dst, max(1, cnt) * 0x60)
        for b in range(cnt):
            s = src + b * 0x50
            d = dst + b * 0x60
            h.write_u32_both(d + 0x00, rng.getrandbits(32))
            h.write_u32_both(s + 0x40, rng.getrandbits(32))
            w = rng.choice([0.0, 0.0005, -0.0005, 1.0, 0.5, rng.uniform(-2.0, 2.0)])
            h.write_f32_both(s + 0x44, w)
            for off in range(0, 0x40, 4):
                v = 0.0 if (b == 1 and off >= 0x30 and i % 5 == 0) else rand_f32(rng, 3.0)
                h.write_f32_both(s + off, v)
            # Also occasionally make v2 collinear with v1 so sq7 == 0 path is tested
            if b == 2 and i % 7 == 0:
                for k in range(4):
                    raw = h.read_uc(s + 0x30 + k * 4, 4)
                    h.write_both(s + 0x20 + k * 4, raw)

        h.run_both(0x0295bf10, regs={0: obj, 1: skel}, mem_regions=[(dst, max(1, cnt) * 0x60)])
    return n


def test_0294ef60(h: Harness, rng: random.Random) -> int:
    n = 150
    curve = HEAP_BASE + 0x100
    cache = HEAP_BASE + 0x200
    arr   = HEAP_BASE + 0x400
    h.write_u64_both(curve + 0x00, arr)

    for i in range(n):
        cnt = rng.randint(2, 32)
        frames = sorted(rng.sample(range(0, 250), cnt))
        h.write_u16_both(curve + 0x12, cnt)
        h.write_both(arr, bytes(frames))
        start_idx = rng.randint(0, cnt - 2)
        h.write_u32_both(cache + 0x08, start_idx)
        h.write_u32_both(cache + 0x00, 0)
        h.write_u32_both(cache + 0x04, 0)

        if i % 5 == 0:
            t = float(frames[-1] + rng.uniform(0.0, 10.0))  # clamp-at-end path
        elif i % 5 == 1:
            t = float(frames[0])  # exact start
        else:
            t = rng.uniform(float(frames[0]), float(frames[-1]) + 2.0)

        h.run_both(
            0x0294ef60,
            regs={0: curve, 1: cache},
            fregs={0: f32_bits(t)},
            mem_regions=[(cache, 16)],
        )
    return n


def test_02ad9910(h: Harness, rng: random.Random) -> int:
    n = 100
    g1 = HEAP_BASE + 0x100
    t1 = HEAP_BASE + 0x110
    g2 = HEAP_BASE + 0x120
    t2 = HEAP_BASE + 0x130
    h.write_u64_both(0x042e8440, g1, save_if_main=True)
    h.write_u64_both(0x042e8448, t1, save_if_main=True)
    h.write_u64_both(0x042e7030, g2, save_if_main=True)
    h.write_u64_both(0x042e7038, t2, save_if_main=True)

    def uc_acq(uc):
        ga = uc.reg_read(UC_ARM64_REG_X0)
        h.uc_log.append(("acq", ga))
        uc.reg_write(UC_ARM64_REG_X0, 1)

    def c_acq(cpu):
        h.c_log.append(("acq", cpu.x[0]))
        cpu.x[0] = 1

    def uc_rel(uc):
        ga = uc.reg_read(UC_ARM64_REG_X0)
        h.uc_log.append(("rel", ga))
        h.mu.mem_write(ga, b"\x01")

    def c_rel(cpu):
        ga = cpu.x[0]
        h.c_log.append(("rel", ga))
        ctypes.memmove(h.host_mem_ptr + ga, b"\x01", 1)

    h.register_plt_stub(0x0320e3e0, uc_acq, c_acq)
    h.register_plt_stub(0x0320e3f0, uc_rel, c_rel)

    try:
        for i in range(n):
            h.write_u8_both(g1, 0 if i % 4 == 0 else 1)
            h.write_u8_both(g2, 0 if i % 5 == 0 else 1)
            h.write_u64_both(t1, 0)
            h.write_u64_both(t2, 0)
            target = rng.choice([t1, t2, HEAP_BASE + 0x999, 0])
            h.run_both(
                0x02ad9910,
                regs={0: HEAP_BASE + 0x200, 1: target},
                check_x0=True,
                mem_regions=[(HEAP_BASE + 0x100, 0x40)],
                check_logs=True,
            )
    finally:
        h.clear_stubs()
    return n


def test_0295d330(h: Harness, rng: random.Random) -> int:
    n = 100
    obj = HEAP_BASE + 0x1000
    tbl = HEAP_BASE + 0x2000
    h.write_u64_both(0x04318fb8, tbl, save_if_main=True)

    stubs = [STUB_BASE + 0x400 + k * 0x20 for k in range(4)]
    for k, spc in enumerate(stubs):
        def make_uc(idx):
            def fn(uc):
                h.uc_log.append((idx, uc.reg_read(UC_ARM64_REG_X0)))
            return fn
        def make_c(idx):
            def fn(cpu):
                h.c_log.append((idx, cpu.x[0]))
            return fn
        h.register_stub(spc, make_uc(k), make_c(k), is_main_fn=False)
        h.write_u64_both(tbl + k * 16 + 0, spc)
        h.write_u64_both(tbl + k * 16 + 8, (k * 0x10) << 1)

    try:
        for i in range(n):
            flg = rng.getrandbits(32)
            h.write_u32_both(obj + 0x0c, flg)
            h.run_both(0x0295d330, regs={0: obj}, mem_regions=[(obj, 0x20)], check_logs=True)
    finally:
        h.clear_stubs()
    return n


def test_010d3d80(h: Harness, rng: random.Random) -> int:
    n = 100
    latch = HEAP_BASE + 0x1000
    cb_obj = HEAP_BASE + 0x2000
    cb_vt  = HEAP_BASE + 0x2100
    cb_fn  = STUB_BASE + 0x500

    h.register_stub(0x029a27d0, lambda uc: h.uc_log.append(("wait", uc.reg_read(UC_ARM64_REG_X0))),
                    lambda cpu: h.c_log.append(("wait", cpu.x[0])))
    h.register_stub(0x029a2810, lambda uc: h.uc_log.append(("wake", uc.reg_read(UC_ARM64_REG_X0))),
                    lambda cpu: h.c_log.append(("wake", cpu.x[0])))
    h.register_stub(cb_fn, lambda uc: h.uc_log.append(("cb", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1))),
                    lambda cpu: h.c_log.append(("cb", cpu.x[0], cpu.x[1])), is_main_fn=False)
    h.write_u64_both(cb_obj, cb_vt)
    h.write_u64_both(cb_vt, cb_fn)

    try:
        for i in range(n):
            cur = rng.randint(0, 5)
            lim = rng.randint(1, 6)
            h.write_u32_both(latch + 0x00, cur)
            h.write_u32_both(latch + 0x38, lim)
            h.write_u64_both(latch + 0x40, cb_obj if (i % 3 != 0) else 0)
            h.run_both(0x010d3d80, regs={0: latch}, check_x0=True, mem_regions=[(latch, 0x48)], check_logs=True)
    finally:
        h.clear_stubs()
    return n


def test_0176c7a0(h: Harness, rng: random.Random) -> int:
    n = 100
    mgr   = HEAP_BASE + 0x1000
    nodes = HEAP_BASE + 0x1200
    elems = HEAP_BASE + 0x2000
    vtbl  = HEAP_BASE + 0x3000
    gva   = HEAP_BASE + 0x3200
    tva   = HEAP_BASE + 0x3210
    fn0   = STUB_BASE + 0x600
    fne0  = STUB_BASE + 0x620

    h.write_u64_both(0x042e6ff8, gva, save_if_main=True)
    h.write_u64_both(0x042e7000, tva, save_if_main=True)
    h.write_u64_both(vtbl + 0x00, fn0)
    h.write_u64_both(vtbl + 0xe0, fne0)

    def uc_fn0(uc):
        e = uc.reg_read(UC_ARM64_REG_X0)
        h.uc_log.append(("rtti", e, uc.reg_read(UC_ARM64_REG_X1)))
        uc.reg_write(UC_ARM64_REG_X0, 1 if ((e >> 5) & 1) == 0 else 0)

    def c_fn0(cpu):
        e = cpu.x[0]
        h.c_log.append(("rtti", e, cpu.x[1]))
        cpu.x[0] = 1 if ((e >> 5) & 1) == 0 else 0

    h.register_stub(fn0, uc_fn0, c_fn0, is_main_fn=False)
    h.register_stub(
        fne0,
        lambda uc: h.uc_log.append(("cb", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF, uc.reg_read(UC_ARM64_REG_X2))),
        lambda cpu: h.c_log.append(("cb", cpu.x[0], cpu.x[1] & 0xFFFFFFFF, cpu.x[2])),
        is_main_fn=False,
    )
    h.register_plt_stub(0x0320e3e0, lambda uc: uc.reg_write(UC_ARM64_REG_X0, 1), lambda cpu: setattr(cpu, "x", cpu.x) or cpu.x.__setitem__(0, 1))
    h.register_plt_stub(0x0320e3f0, lambda uc: h.mu.mem_write(uc.reg_read(UC_ARM64_REG_X0), b"\x01"),
                        lambda cpu: ctypes.memmove(h.host_mem_ptr + cpu.x[0], b"\x01", 1))

    try:
        for i in range(n):
            h.write_u8_both(gva, 0 if i % 7 == 0 else 1)
            cnt = 0 if i == 0 else rng.randint(1, 6)
            head = mgr + 0x10
            if cnt == 0:
                h.write_u64_both(mgr + 0x18, head)
            else:
                h.write_u64_both(mgr + 0x18, nodes)
                for k in range(cnt):
                    nd = nodes + k * 0x20
                    nxt = (nodes + (k + 1) * 0x20) if k + 1 < cnt else head
                    h.write_u64_both(nd + 0x08, nxt)
                    if rng.random() < 0.2:
                        h.write_u64_both(nd + 0x10, 0)
                    else:
                        el = elems + k * 0x20
                        h.write_u64_both(el, vtbl)
                        h.write_u64_both(nd + 0x10, el)
            h.run_both(0x0176c7a0, regs={0: mgr, 1: i, 2: HEAP_BASE + 0x5555}, check_logs=True)
    finally:
        h.clear_stubs()
    return n


def test_02f57270(h: Harness, rng: random.Random) -> int:
    n = 120
    obj   = HEAP_BASE + 0x1000
    out   = HEAP_BASE + 0x1200
    p28   = HEAP_BASE + 0x1400
    lst   = HEAP_BASE + 0x1500
    slot  = HEAP_BASE + 0x1600
    mdl   = HEAP_BASE + 0x1800
    vtbl  = HEAP_BASE + 0x1a00
    skel  = HEAP_BASE + 0x1c00
    bones = HEAP_BASE + 0x2000
    iarr  = HEAP_BASE + 0x3000
    gva   = HEAP_BASE + 0x3200
    tva   = HEAP_BASE + 0x3210
    vfn   = STUB_BASE + 0x700

    h.write_u64_both(0x042e8440, gva, save_if_main=True)
    h.write_u64_both(0x042e8448, tva, save_if_main=True)
    h.write_u8_both(gva, 1)
    h.write_u64_both(obj + 0x28, p28)
    h.write_u16_both(obj + 0x30, 2)
    h.write_u32_both(obj + 0x08, 8)
    h.write_u64_both(obj + 0x10, iarr)
    h.write_u64_both(p28 + 0x38, lst)
    h.write_u64_both(lst + 2 * 8, slot)
    h.write_u64_both(slot, mdl)
    h.write_u64_both(mdl, vtbl)
    h.write_u64_both(vtbl, vfn)
    h.write_u64_both(mdl + 0x110, skel)
    h.write_u64_both(skel + 0x18, bones)

    h.register_stub(vfn, lambda uc: uc.reg_write(UC_ARM64_REG_X0, 1),
                    lambda cpu: cpu.x.__setitem__(0, 1), is_main_fn=False)

    try:
        for i in range(n):
            for k in range(8):
                h.write_u16_both(iarr + k * 2, k)
            # Generate valid orthonormal rotation matrices hitting all 4 quaternion branches
            ax = rng.uniform(-math.pi, math.pi)
            ay = rng.uniform(-math.pi, math.pi)
            az = rng.uniform(-math.pi, math.pi)
            if i < 4:
                # Force each branch: identity, 180 deg around X, Y, Z
                ax, ay, az = [(0.0, 0.0, 0.0), (math.pi, 0.0, 0.0), (0.0, math.pi, 0.0), (0.0, 0.0, math.pi)][i]
            cx, sx = math.cos(ax), math.sin(ax)
            cy, sy = math.cos(ay), math.sin(ay)
            cz, sz = math.cos(az), math.sin(az)
            r00 = cy * cz; r01 = cz * sx * sy - cx * sz; r02 = cx * cz * sy + sx * sz
            r10 = cy * sz; r11 = cx * cz + sx * sy * sz; r12 = cx * sy * sz - cz * sx
            r20 = -sy;     r21 = cy * sx;                r22 = cx * cy
            tx, ty, tz = rand_f32(rng, 50.0), rand_f32(rng, 50.0), rand_f32(rng, 50.0)

            sel = rng.randint(0, 9)
            bidx = sel if sel < 8 else 0
            bmtx = bones + bidx * 0x60 + 0x20
            # Column-major 4x4
            cols = [
                (r00, r10, r20, 0.0),
                (r01, r11, r21, 0.0),
                (r02, r12, r22, 0.0),
                (tx,  ty,  tz,  1.0),
            ]
            for ci, col in enumerate(cols):
                for ri, val in enumerate(col):
                    h.write_f32_both(bmtx + ci * 16 + ri * 4, val)
            h.zero_both(out, 0x20)
            h.run_both(0x02f57270, regs={0: obj, 1: out, 2: sel}, mem_regions=[(out, 0x20)])
    finally:
        h.clear_stubs()
    return n


def test_02f57750(h: Harness, rng: random.Random) -> int:
    n = 100
    obj = HEAP_BASE + 0x1000
    dst = HEAP_BASE + 0x1200

    def uc_77f0(uc):
        idx = uc.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF
        h.uc_log.append(("77f0", uc.reg_read(UC_ARM64_REG_X0), idx))
        uc.reg_write(UC_ARM64_REG_X0, HEAP_BASE + 0x5000 + idx * 0x20)

    def c_77f0(cpu):
        idx = cpu.x[1] & 0xFFFFFFFF
        h.c_log.append(("77f0", cpu.x[0], idx))
        cpu.x[0] = HEAP_BASE + 0x5000 + idx * 0x20

    def uc_6d70(uc):
        h.uc_log.append(("6d70", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1),
                         uc.reg_read(UC_ARM64_REG_X2) & 0xFFFFFFFF,
                         uc.reg_read(UC_ARM64_REG_X3) & 0xFFFFFFFF,
                         uc.reg_read(UC_ARM64_REG_X4) & 0xFFFFFFFF))

    def c_6d70(cpu):
        h.c_log.append(("6d70", cpu.x[0], cpu.x[1], cpu.x[2] & 0xFFFFFFFF, cpu.x[3] & 0xFFFFFFFF, cpu.x[4] & 0xFFFFFFFF))

    h.register_stub(0x02f577f0, uc_77f0, c_77f0)
    h.register_stub(0x02f56d70, uc_6d70, c_6d70)

    try:
        for i in range(n):
            cnt = rng.choice([0, -1, 1, 2, 5, 12])
            h.write_u64_both(obj + 8, dst)
            h.write_u32_both(dst + 8, cnt & 0xFFFFFFFF)
            h.run_both(0x02f57750, regs={0: obj}, check_logs=True)
    finally:
        h.clear_stubs()
    return n


def test_01172b00(h: Harness, rng: random.Random) -> int:
    n = 120
    tri = HEAP_BASE + 0x1000
    v0  = HEAP_BASE + 0x1200
    v1  = HEAP_BASE + 0x1220
    v2  = HEAP_BASE + 0x1240

    for i in range(n):
        h.zero_both(tri, 0x50)
        for p in (v0, v1, v2):
            for k in range(3):
                h.write_f32_both(p + k * 4, rand_f32(rng, 25.0))
        if i % 10 == 0:
            # Degenerate zero-area triangle (len == 0)
            for k in range(3):
                raw = h.read_uc(v0 + k * 4, 4)
                h.write_both(v1 + k * 4, raw)
        h.run_both(0x01172b00, regs={0: tri, 1: v0, 2: v1, 3: v2}, mem_regions=[(tri, 0x48)])
    return n


def test_01172740(h: Harness, rng: random.Random) -> int:
    n = 150
    fld  = HEAP_BASE + 0x1000
    pos  = HEAP_BASE + 0x1200
    mout = HEAP_BASE + 0x1220
    base = HEAP_BASE + 0x2000
    over = HEAP_BASE + 0x4000

    gw, gh = 8, 8
    h.write_f32_both(fld + 0x20, 5.0)
    h.write_f32_both(fld + 0x24, 2.5)
    h.write_u32_both(fld + 0x30, gw)
    h.write_u32_both(fld + 0x34, gh)
    h.write_u64_both(fld + 0x48, base)
    h.write_u32_both(fld + 0x50, gw * gh)

    oob_ret = [0]
    h.register_stub(0x0118ba40, lambda uc: uc.reg_write(UC_ARM64_REG_X0, oob_ret[0]),
                    lambda cpu: cpu.x.__setitem__(0, oob_ret[0]))
    def _sqrtf_uc(uc):
        q0 = uc.reg_read(UC_ARM64_REG_V0)
        x = struct.unpack("<f", struct.pack("<I", q0 & 0xFFFFFFFF))[0]
        r = math.sqrt(x) if (not math.isnan(x) and x >= 0.0) else float("nan")
        uc.reg_write(UC_ARM64_REG_V0, struct.unpack("<I", struct.pack("<f", r))[0])
    def _sqrtf_c(cpu):
        raw = bytes(cpu.v[0].b[:4])
        x = struct.unpack("<f", raw)[0]
        r = math.sqrt(x) if (not math.isnan(x) and x >= 0.0) else float("nan")
        b = struct.pack("<f", r)
        for k in range(4):
            cpu.v[0].b[k] = b[k]
        for k in range(4, 16):
            cpu.v[0].b[k] = 0
    h.register_stub(0x0320e570, _sqrtf_uc, _sqrtf_c)

    try:
        for i in range(n):
            use_ov_arr = (i % 3 != 0)
            h.write_u64_both(fld + 0x58, over if use_ov_arr else 0)
            for idx in range(gw * gh):
                for arr in (base, over):
                    cva = arr + idx * 0x34
                    for q in range(4):
                        for v in range(3):
                            h.write_f32_both(cva + q * 0x0c + v * 4, rand_f32(rng, 10.0))
                        mat = 7 if (arr == over and rng.random() < 0.35) else rng.randint(0, 6)
                        h.write_u8_both(cva + 0x30 + q, mat)

            if i % 8 == 0:
                px, pz = rng.choice([-1.0, -6.0, 42.0]), rng.choice([-2.0, 45.0, 10.0])
                oob_ret[0] = i & 1
            else:
                px = rng.uniform(0.0, gw * 5.0 - 0.01)
                pz = rng.uniform(0.0, gh * 5.0 - 0.01)
            h.write_f32_both(pos + 0x0, px)
            h.write_f32_both(pos + 0x4, 0.0)
            h.write_f32_both(pos + 0x8, pz)
            h.write_u32_both(mout, 0xCAFEBABE)

            h.run_both(
                0x01172740,
                regs={0: fld, 1: pos, 2: mout, 3: i & 1},
                check_v0=True,
                mem_regions=[(mout, 4)],
            )

        # W2.2 flat-tile early-out edge cases: flat finite, +0.0/-0.0, mixed ±0.0,
        # subnormal, +/-inf, NaN, and non-5.0 cell_sz across all 4 quadrants.
        h.write_u64_both(fld + 0x58, 0)
        flat_cases = [
            (0.0, 0.0, 0.0),
            (-0.0, -0.0, -0.0),
            (-0.0, 0.0, -0.0),
            (0.0, -0.0, 0.0),
            (12.5, 12.5, 12.5),
            (-42.75, -42.75, -42.75),
            (struct.unpack("<f", struct.pack("<I", 0x00000001))[0],) * 3,
            (struct.unpack("<f", struct.pack("<I", 0x80000001))[0],) * 3,
            (float("inf"), float("inf"), float("inf")),
            (float("-inf"), float("-inf"), float("-inf")),
            (float("nan"), float("nan"), float("nan")),
        ]
        quad_pts = [(12.5, 10.5), (10.5, 12.5), (14.5, 12.5), (12.5, 14.5)]
        for csz, ch in [(5.0, 2.5), (7.0, 3.5)]:
            h.write_f32_both(fld + 0x20, csz)
            h.write_f32_both(fld + 0x24, ch)
            for y0, y1, y2 in flat_cases:
                cva = base + (2 * gw + 2) * 0x34
                for q in range(4):
                    h.write_f32_both(cva + q * 0x0c + 0, y0)
                    h.write_f32_both(cva + q * 0x0c + 4, y1)
                    h.write_f32_both(cva + q * 0x0c + 8, y2)
                    h.write_u8_both(cva + 0x30 + q, q + 1)
                for px, pz in quad_pts:
                    h.write_f32_both(pos + 0x0, px)
                    h.write_f32_both(pos + 0x4, 0.0)
                    h.write_f32_both(pos + 0x8, pz)
                    h.write_u32_both(mout, 0xCAFEBABE)
                    h.run_both(
                        0x01172740,
                        regs={0: fld, 1: pos, 2: mout, 3: 0},
                        check_v0=True,
                        mem_regions=[(mout, 4)],
                    )
                    n += 1
        h.write_f32_both(fld + 0x20, 5.0)
        h.write_f32_both(fld + 0x24, 2.5)
    finally:
        h.clear_stubs()
    return n


# ============================================================================
# Bonus: Verify upgraded staggered Havok Cloth & 0x0311d710 ClothInstance gate
# ============================================================================

PERF_HARNESS_C = r"""
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "cpu.h"
#include "acnh_perf_hooks.h"

void acnh_perf_gate_cloth_instance(Cpu *c);

bool g_gx2_is_real_wiiu = true;

static uint32_t g_sim_calls = 0;
static uint32_t g_eval_calls = 0;
uint32_t mock_get_sim_calls(void) { return g_sim_calls; }
uint32_t mock_get_eval_calls(void) { return g_eval_calls; }
void mock_reset_counts(void) { g_sim_calls = 0; g_eval_calls = 0; }

static void orig_sim(Cpu *c) { c->x[0] = 0ull; g_sim_calls++; }
static void orig_eval(Cpu *c) {
    uint64_t err_va = *(uint64_t *)(c->mem + (uint32_t)c->x[0] + 0x20u);
    *(uint32_t *)(c->mem + (uint32_t)err_va) = 0u;
    g_eval_calls++;
}

GuestFn dispatch_lookup(uint64_t addr) {
    if (addr == ACNH_PERF_VA_HAVOK_CLOTH_SIM) return orig_sim;
    if (addr == 0x0311d710ull) return orig_eval;
    return NULL;
}
void guest_call(Cpu *c, uint64_t addr) { (void)c; (void)addr; }
void hle_override(uint64_t a, void (*fn)(Cpu *c), const char *n) { (void)a; (void)fn; (void)n; }
uint64_t wiiu_time_ns(void) { return 1000000000ull; }
"""


def test_perf_cloth_stagger_and_instance_gate(tmpdir: Path):
    hc = tmpdir / "perf_harness.c"
    hc.write_text(PERF_HARNESS_C)
    so = tmpdir / "libperf_t8_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC", "-Wall", "-Wextra", "-Werror",
        "-DACNH_PERF_HOOKS_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "acnh_perf_hooks.c"),
        str(hc),
        "-lm", "-o", str(so),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    assert res.returncode == 0, f"Perf compile failed:\n{res.stderr}"
    lib = ctypes.CDLL(str(so))
    lib.acnh_perf_on_frame_end.argtypes = [ctypes.c_uint64, ctypes.c_uint32, ctypes.c_uint64]
    lib.acnh_perf_gate_havok_cloth.argtypes = [ctypes.POINTER(Cpu)]
    lib.acnh_perf_gate_cloth_instance.argtypes = [ctypes.POINTER(Cpu)]

    mem = (ctypes.c_uint8 * 0x20000)()
    mp = ctypes.addressof(mem)

    # 1. Airport (draws=80, cpu=34ms): Havok leaf operators do not own the simulation dt, so
    #    acnh_perf_gate_havok_cloth MUST execute every call at full rate (never dropping unscaled
    #    steps; only the Phive manager gate may decimate) while preserving x[0] == 0.
    lib.acnh_perf_init()
    lib.mock_reset_counts()
    for f in range(1, 25):
        lib.acnh_perf_on_frame_end(f, 80, 34_000_000)
    lib.mock_reset_counts()
    per_frame_runs = []
    for f in range(25, 37):  # 12 frames x 3 instances
        lib.acnh_perf_on_frame_end(f, 80, 34_000_000)
        before = lib.mock_get_sim_calls()
        for inst_i in range(3):
            c = Cpu(); c.mem = mp
            c.x[0] = 0xDEADBEEF
            c.x[1] = 0x10000 + inst_i * 0x40
            lib.acnh_perf_gate_havok_cloth(ctypes.byref(c))
            assert c.x[0] == 0
        per_frame_runs.append(lib.mock_get_sim_calls() - before)
    assert all(r == 3 for r in per_frame_runs), f"Airport cloth leaf lost calls: {per_frame_runs}"

    # 2. Dense Island (draws=900, cpu=36ms): leaf operator MUST still run every call at full rate!
    lib.mock_reset_counts()
    per_frame_runs.clear()
    for f in range(37, 53):  # 16 frames x 4 instances
        lib.acnh_perf_on_frame_end(f, 900, 36_000_000)
        before = lib.mock_get_sim_calls()
        for inst_i in range(4):
            c = Cpu(); c.mem = mp
            c.x[0] = 0xCAFEBABE
            c.x[1] = 0x10000 + inst_i * 0x40
            lib.acnh_perf_gate_havok_cloth(ctypes.byref(c))
            assert c.x[0] == 0
        per_frame_runs.append(lib.mock_get_sim_calls() - before)
    assert all(r == 4 for r in per_frame_runs), f"Island cloth leaf lost calls: {per_frame_runs}"

    # 3. 0x0311d710 ClothInstance operator gate:
    #    - Must NEVER discard unscaled leaf eval calls (first frame AND all subsequent frames)
    #      and must always zero *err_ptr!
    lib.mock_reset_counts()
    setup_va = 0x8000
    inst_ptr = 0x8080
    err_va   = 0x8090
    struct.pack_into("<Q", mem, setup_va + 0x18, inst_ptr)
    struct.pack_into("<Q", mem, setup_va + 0x20, err_va)

    # First appearance of 4 brand-new instances on frame 53 -> ALL 4 MUST run!
    lib.acnh_perf_on_frame_end(53, 900, 36_000_000)
    for inst_i in range(4):
        struct.pack_into("<Q", mem, inst_ptr, 0x14000 + inst_i * 0x40)
        struct.pack_into("<I", mem, err_va, 0x12345678)
        c = Cpu(); c.mem = mp; c.x[0] = setup_va
        lib.acnh_perf_gate_cloth_instance(ctypes.byref(c))
        assert struct.unpack_from("<I", mem, err_va)[0] == 0
    assert lib.mock_get_eval_calls() == 4, f"First-frame guarantee violated: {lib.mock_get_eval_calls()}"

    # Next 12 frames: all 4 instances run every frame and *err_ptr is always zeroed!
    lib.mock_reset_counts()
    for f in range(54, 66):
        lib.acnh_perf_on_frame_end(f, 900, 36_000_000)
        before = lib.mock_get_eval_calls()
        for inst_i in range(4):
            struct.pack_into("<Q", mem, inst_ptr, 0x14000 + inst_i * 0x40)
            struct.pack_into("<I", mem, err_va, 0xBAD0F00D)
            c = Cpu(); c.mem = mp; c.x[0] = setup_va
            lib.acnh_perf_gate_cloth_instance(ctypes.byref(c))
            assert struct.unpack_from("<I", mem, err_va)[0] == 0, "0x0311d710 failed to zero err_code!"
        assert lib.mock_get_eval_calls() - before == 4, f"ClothInstance leaf lost calls on f={f}"

    print("[PASS] Perf hooks: full-rate Havok cloth leaf conservation (0x0311eda0 + 0x0311d710)")


def test_t3_inlined_0295a1d0(h: Harness, rng: random.Random) -> int:
    """End-to-end 0-ULP test of game_hot_hle_t3.c::hle_game_0295a1d0 with inlined 0x0295a910."""
    n = 100
    obj0 = HEAP_BASE + 0x100
    obj1 = HEAP_BASE + 0x200
    dst  = HEAP_BASE + 0x1000
    srcs = HEAP_BASE + 0x2000
    iarr = HEAP_BASE + 0x2c00
    tbl  = HEAP_BASE + 0x4000
    p_hr = HEAP_BASE + 0x3000
    p_pi = HEAP_BASE + 0x3010

    h.write_u32_both(p_hr, 0x80000000)
    h.write_f32_both(p_pi, math.pi)
    for k in range(256):
        a0 = (k / 256.0) * 2.0 * math.pi
        a1 = ((k + 1) / 256.0) * 2.0 * math.pi
        s0, c0 = math.sin(a0), math.cos(a0)
        h.write_f32_both(tbl + k * 16 + 0, s0)
        h.write_f32_both(tbl + k * 16 + 4, c0)
        h.write_f32_both(tbl + k * 16 + 8, math.sin(a1) - s0)
        h.write_f32_both(tbl + k * 16 + 12, math.cos(a1) - c0)

    h.write_u64_both(0x043179e0, p_hr, save_if_main=True)
    h.write_u64_both(0x04317890, p_pi, save_if_main=True)
    h.write_u64_both(0x043179e8, tbl, save_if_main=True)

    try:
        for i in range(n):
            cnt = 0 if i == 0 else rng.randint(1, 10)
            pow_mode = 1 if (i % 5 == 0) else 0
            h.zero_both(dst, 12 * 0x50)
            h.zero_both(srcs, max(1, cnt) * 0x30)
            h.write_u64_both(obj0 + 0x00, dst)
            h.write_u8_both(obj0 + 0x0c, pow_mode)
            h.write_u16_both(obj1 + 0x64, cnt)
            h.write_u64_both(obj1 + 0x48, srcs)
            h.write_u64_both(obj1 + 0x58, iarr)
            for k in range(cnt):
                r = rng.random()
                if r < 0.15:
                    v = 0x80000000 | rng.randint(0, 11)
                elif r < 0.25:
                    v = 0x7FFF
                else:
                    v = rng.randint(0, 11)
                h.write_u32_both(iarr + k * 4, v)
                sva = srcs + k * 0x30
                h.write_u32_both(sva + 0x00, rng.getrandbits(32))
                for off in (0x04, 0x08, 0x0c):
                    h.write_f32_both(sva + off, rng.uniform(0.2, 2.5) if pow_mode else rand_f32(rng, 3.0))
                for off in (0x10, 0x14, 0x18):
                    h.write_f32_both(sva + off, rand_f32(rng, 15.0))
                for off in (0x20, 0x24, 0x28):
                    h.write_f32_both(sva + off, rand_f32(rng, 6.28))

            w = rng.uniform(0.05, 1.0) if pow_mode else rand_f32(rng, 1.5)
            sp0 = STACK_BASE + STACK_SIZE - 0x1000
            h.zero_both(STACK_BASE + STACK_SIZE - 0x4000, 0x4000)
            h.mu.reg_write(UC_ARM64_REG_X0, obj0)
            h.mu.reg_write(UC_ARM64_REG_X1, obj1)
            h.mu.reg_write(UC_ARM64_REG_V0, f32_bits(w))
            h.mu.reg_write(UC_ARM64_REG_SP, sp0)
            h.mu.reg_write(UC_ARM64_REG_X30, RET_LR)
            h.mu.emu_start(0x0295a1d0, RET_LR)

            cpu = Cpu()
            cpu.mem = h.host_mem_ptr
            cpu.sp = sp0
            cpu.x[30] = RET_LR
            cpu.x[0] = obj0
            cpu.x[1] = obj1
            cpu_set_v32(cpu, 0, f32_bits(w))
            h.lib.test_invoke_t3_0295a1d0(ctypes.byref(cpu))

            uc_b = h.read_uc(dst, 12 * 0x50)
            c_b  = h.read_c(dst, 12 * 0x50)
            assert uc_b == c_b, f"Inlined 0x0295a1d0 mismatch iter {i}!"
    finally:
        h.clear_stubs()
    return n


def main():
    rng = random.Random(20261128)
    with tempfile.TemporaryDirectory() as td:
        tmpdir = Path(td)
        lib = compile_host_lib(tmpdir)
        h = Harness(DEFAULT_MAIN_NSO, lib)

        tests = [
            ("0x0172c120 (wind-field 2D bilinear sampler)",       test_0172c120),
            ("0x0295a910 (SkeletalAnimObj Euler->basis blend)",   test_0295a910),
            ("0x0295bf10 (SkeletalAnimObj basis orthonormalize)", test_0295bf10),
            ("0x0294ef60 (AnimCurve keyframe U8 search)",         test_0294ef60),
            ("0x02ad9910 (2-slot RTTI isDerivedFrom)",            test_02ad9910),
            ("0x0295d330 (ModelObj member-fn-ptr dispatch)",      test_0295d330),
            ("0x010d3d80 (atomic fetch-add barrier/latch)",       test_010d3d80),
            ("0x0176c7a0 (intrusive list RTTI + vtable[+0xe0])",  test_0176c7a0),
            ("0x02f57270 (Phive Mat44->Quat+Pos + 0x02a3bbb0)",   test_02f57270),
            ("0x02f57750 (Phive skeleton pose sync loop)",        test_02f57750),
            ("0x01172b00 (terrain triangle plane builder)",       test_01172b00),
            ("0x01172740 (terrain height & material query)",      test_01172740),
        ]

        cnt = lib.test_entry_count()
        assert cnt == len(tests), f"Expected {len(tests)} Tier-8 entries, got {cnt}"
        total = 0
        for label, fn in tests:
            n = fn(h, rng)
            total += n
            print(f"[PASS] {label}: {n}/{n} 0-ULP bit-exact")

        n_inl = test_t3_inlined_0295a1d0(h, rng)
        total += n_inl
        print(f"[PASS] 0x0295a1d0 (t3.c w/ inlined 0x0295a910): {n_inl}/{n_inl} 0-ULP bit-exact")

        test_perf_cloth_stagger_and_instance_gate(tmpdir)
        print(f"\nALL 12 TIER-8 HLEs + INLINED t3:0x0295a1d0 ({total} randomized+edge cases) + PERF HOOKS PASSED 100% 0-ULP BIT-EXACT!")


if __name__ == "__main__":
    main()
