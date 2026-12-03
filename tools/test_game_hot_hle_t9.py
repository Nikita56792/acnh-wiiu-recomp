#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for Tier-9A HLEs
(runtime/hle/game_hot_hle_t9.c).

Compiles runtime/hle/game_hot_hle_t9.c on the host (using real runtime/include/cpu.h and
guest_mem.h) and runs Unicorn UC_ARCH_ARM64 directly on the actual ACNH v1.0.0 `main` NSO bytes
across 100+ randomized + targeted edge-case inputs for EVERY Tier-9A HLE function.
"""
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

DEFAULT_MAIN_NSO = ROOT / "build" / "title" / "content" / "exefs" / "main"
if not DEFAULT_MAIN_NSO.exists():
    DEFAULT_MAIN_NSO = Path(
        "../game/decrypted/"
        "bd68bf29c8500e9c88ca844e1a6f77e8/0/main"
    )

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
#include "game_hot_hle_t9.h"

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

uint32_t test_host_expf_bits(uint32_t ua) {
    float a, r;
    memcpy(&a, &ua, 4);
    r = expf(a);
    uint32_t ur;
    memcpy(&ur, &r, 4);
    return ur;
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

uint32_t test_host_sqrtf_bits(uint32_t ua) {
    float a, r;
    memcpy(&a, &ua, 4);
    r = sqrtf(a);
    uint32_t ur;
    memcpy(&ur, &r, 4);
    return ur;
}

uint32_t test_entry_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_t9_entries(&n);
    return n;
}

uint32_t test_entry_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t9_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t9_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t9_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t9.c"),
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
    lib.test_host_expf_bits.argtypes = [ctypes.c_uint32]
    lib.test_host_expf_bits.restype = ctypes.c_uint32
    lib.test_host_powf_bits.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
    lib.test_host_powf_bits.restype = ctypes.c_uint32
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

        # GOT entries for PLT imports used by Tier-9A functions
        self.plt_targets = {
            0x0320e570: (0x042ce880, STUB_BASE + 0x100),  # sqrtf
            0x0320ec70: (0x042cec00, STUB_BASE + 0x110),  # powf
            0x0320ec80: (0x042cec08, STUB_BASE + 0x120),  # expf
            0x0320ff00: (0x042cf548, STUB_BASE + 0x130),  # UnexpectedDefaultImpl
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
        # sqrtf
        _, sq_stub = self.plt_targets[0x0320e570]
        self.uc_stubs[sq_stub] = lambda uc: uc.reg_write(
            UC_ARM64_REG_V0, self.lib.test_host_sqrtf_bits(uc.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF)
        )
        self.c_stubs[0x0320e570] = lambda cpu: cpu_set_v32(
            cpu, 0, self.lib.test_host_sqrtf_bits(cpu_get_v32(cpu, 0))
        )
        # powf
        _, pow_stub = self.plt_targets[0x0320ec70]
        self.uc_stubs[pow_stub] = lambda uc: uc.reg_write(
            UC_ARM64_REG_V0,
            self.lib.test_host_powf_bits(
                uc.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF,
                uc.reg_read(UC_ARM64_REG_V1) & 0xFFFFFFFF,
            ),
        )
        self.c_stubs[0x0320ec70] = lambda cpu: cpu_set_v32(
            cpu, 0, self.lib.test_host_powf_bits(cpu_get_v32(cpu, 0), cpu_get_v32(cpu, 1))
        )
        # expf
        _, exp_stub = self.plt_targets[0x0320ec80]
        self.uc_stubs[exp_stub] = lambda uc: uc.reg_write(
            UC_ARM64_REG_V0, self.lib.test_host_expf_bits(uc.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF)
        )
        self.c_stubs[0x0320ec80] = lambda cpu: cpu_set_v32(
            cpu, 0, self.lib.test_host_expf_bits(cpu_get_v32(cpu, 0))
        )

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
                 stack_args: bytes = b"",
                 check_x0: bool = False, check_v_count: int = 0,
                 mem_regions: list[tuple[int, int]] = None, check_logs: bool = False):
        regs = regs or {}
        fregs = fregs or {}
        sp0 = STACK_BASE + STACK_SIZE - 0x1000
        self.zero_both(STACK_BASE + STACK_SIZE - 0x4000, 0x4000)
        if stack_args:
            self.write_both(sp0, stack_args)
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
        assert ok == 1, f"PC 0x{pc:08x} not found in Tier-9A table!"
        assert cpu.sp == sp0, f"SP clobbered: 0x{cpu.sp:x} != 0x{sp0:x}"

        if check_x0:
            uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
            c_x0 = cpu.x[0]
            assert uc_x0 == c_x0, f"0x{pc:08x} x0 mismatch: uc=0x{uc_x0:x} c=0x{c_x0:x}"
        if check_v_count > 0:
            for vi in range(check_v_count):
                uc_v = self.mu.reg_read(v_regs[vi]) & 0xFFFFFFFF
                c_v = cpu_get_v32(cpu, vi)
                assert uc_v == c_v, (
                    f"0x{pc:08x} v{vi} mismatch: uc=0x{uc_v:08x} ({struct.unpack('<f', struct.pack('<I', uc_v))[0]!r}) "
                    f"c=0x{c_v:08x} ({struct.unpack('<f', struct.pack('<I', c_v))[0]!r})"
                )
        if mem_regions:
            for base, sz in mem_regions:
                uc_b = self.read_uc(base, sz)
                c_b = self.read_c(base, sz)
                if uc_b != c_b:
                    for off in range(0, sz, 4):
                        if uc_b[off:off+4] != c_b[off:off+4]:
                            u_val = struct.unpack_from("<I", uc_b, off)[0]
                            c_val = struct.unpack_from("<I", c_b, off)[0]
                            uf = struct.unpack_from("<f", uc_b, off)[0]
                            cf = struct.unpack_from("<f", c_b, off)[0]
                            raise AssertionError(
                                f"0x{pc:08x} mem mismatch at 0x{base+off:08x} (+0x{off:x}): "
                                f"uc=0x{u_val:08x} ({uf!r}) c=0x{c_val:08x} ({cf!r})"
                            )
        if check_logs:
            assert self.uc_log == self.c_log, f"0x{pc:08x} call log mismatch:\n  uc={self.uc_log}\n  c ={self.c_log}"


# ============================================================================
# Individual Function Differential Tests (11 Tier-9A HLEs)
# ============================================================================

def test_02b54cb0(h: Harness, rng: random.Random) -> int:
    n = 150
    out  = HEAP_BASE + 0x1000
    view = HEAP_BASE + 0x1400
    proj = HEAP_BASE + 0x1500
    cpos = HEAP_BASE + 0x1600

    for i in range(n):
        h.zero_both(out, 0x200)
        # Generate invertible + occasional singular view & proj matrices
        if i % 15 == 0:
            # Singular view or proj (det == 0 path!)
            h.zero_both(view, 0x40)
            h.zero_both(proj, 0x40)
        elif i % 15 == 1:
            # Identity view + perspective proj
            for r in range(4):
                for col in range(4):
                    h.write_f32_both(view + (r * 4 + col) * 4, 1.0 if r == col else 0.0)
                    h.write_f32_both(proj + (r * 4 + col) * 4, 1.0 if r == col else 0.0)
        else:
            for k in range(16):
                h.write_f32_both(view + k * 4, rand_f32(rng, 4.0))
                h.write_f32_both(proj + k * 4, rand_f32(rng, 4.0))
        for k in range(4):
            h.write_f32_both(cpos + k * 4, rand_f32(rng, 50.0))

        fregs = {k: f32_bits(rand_f32(rng, 100.0)) for k in range(5)}
        h.run_both(
            0x02b54cb0,
            regs={0: out, 1: view, 2: proj, 3: cpos},
            fregs=fregs,
            mem_regions=[(out, 0x200)],
        )
    return n


def test_02aa8250(h: Harness, rng: random.Random) -> int:
    n = 120
    obj  = HEAP_BASE + 0x1000
    view = HEAP_BASE + 0x1200
    proj = HEAP_BASE + 0x1300

    # Let Unicorn run real 0x029a8a10 and 0x01058f00? Even better: stub them identically
    # so we test 0x02aa8250's own 751-insn math + calling convention to 0-ULP!
    inv_proj_vals = [0.0] * 16
    inv_view_vals = [0.0] * 12

    def uc_invp(uc):
        dst = uc.reg_read(UC_ARM64_REG_X0)
        src = uc.reg_read(UC_ARM64_REG_X1)
        h.uc_log.append(("invp", src))
        uc.mem_write(dst, struct.pack("<16f", *inv_proj_vals))

    def c_invp(cpu):
        dst = cpu.x[0]
        src = cpu.x[1]
        h.c_log.append(("invp", src))
        data = struct.pack("<16f", *inv_proj_vals)
        ctypes.memmove(h.host_mem_ptr + dst, data, 64)

    def uc_invv(uc):
        dst = uc.reg_read(UC_ARM64_REG_X0)
        src = uc.reg_read(UC_ARM64_REG_X1)
        h.uc_log.append(("invv", src))
        uc.mem_write(dst, struct.pack("<12f", *inv_view_vals))

    def c_invv(cpu):
        dst = cpu.x[0]
        src = cpu.x[1]
        h.c_log.append(("invv", src))
        data = struct.pack("<12f", *inv_view_vals)
        ctypes.memmove(h.host_mem_ptr + dst, data, 48)

    def uc_7a30(uc):
        h.uc_log.append(("7a30", uc.reg_read(UC_ARM64_REG_X0)))

    def c_7a30(cpu):
        h.c_log.append(("7a30", cpu.x[0]))

    h.register_stub(0x029a8a10, uc_invp, c_invp)
    h.register_stub(0x01058f00, uc_invv, c_invv)
    h.register_stub(0x02aa7a30, uc_7a30, c_7a30)

    try:
        for i in range(n):
            h.zero_both(obj, 0x100)
            for k in range(16):
                h.write_f32_both(proj + k * 4, rand_f32(rng, 2.0))
            # Avoid divide-by-zero in z0/z1 and w
            h.write_f32_both(proj + 0x28, rng.uniform(-2.0, -0.5))
            h.write_f32_both(proj + 0x2c, rng.uniform(-2.0, -0.1))
            h.write_f32_both(proj + 0x38, -1.0)
            h.write_f32_both(proj + 0x3c, 0.0)

            for k in range(16):
                inv_proj_vals[k] = rand_f32(rng, 2.0)
            inv_proj_vals[15] = rng.uniform(0.5, 3.0)
            if i == 0:
                # Zero-distance edge case (all corners identical)
                for k in range(12):
                    inv_proj_vals[k] = 0.0
                inv_proj_vals[12] = inv_proj_vals[13] = inv_proj_vals[14] = 0.0
                inv_proj_vals[15] = 1.0
            for k in range(12):
                inv_view_vals[k] = rand_f32(rng, 3.0)

            s0 = rng.uniform(0.1, 10.0)
            s1 = rng.uniform(10.5, 200.0)
            h.run_both(
                0x02aa8250,
                regs={0: obj, 1: view, 2: proj},
                fregs={0: f32_bits(s0), 1: f32_bits(s1)},
                mem_regions=[(obj + 0x4c, 0x64)],
                check_logs=True,
            )
    finally:
        h.clear_stubs()
    return n


def test_0178e580(h: Harness, rng: random.Random) -> int:
    n = 120
    arg0  = HEAP_BASE + 0x1000
    sub0  = HEAP_BASE + 0x1400
    x23   = HEAP_BASE + 0x1800
    g780p = HEAP_BASE + 0x2000
    g780o = HEAP_BASE + 0x2100
    sun_v = HEAP_BASE + 0x2200
    vtbl  = HEAP_BASE + 0x2400
    vals  = HEAP_BASE + 0x2800
    vfn   = STUB_BASE + 0x300

    h.write_u64_both(arg0 + 0x280, sub0)
    h.write_u64_both(sub0 + 0x008, x23)
    h.write_u64_both(0x042d0780, g780p, save_if_main=True)
    h.write_u64_both(g780p, g780o)
    h.write_u64_both(g780o + 0x70, HEAP_BASE + 0x2300)

    # Set vtable pointers at x23 + {0x1c0, 0x1f0, 0x220, 0x250, 0x280, 0x2c0}
    offs = [0x1c0, 0x1f0, 0x220, 0x250, 0x280, 0x2c0]
    for idx, off in enumerate(offs):
        h.write_u64_both(x23 + off, vtbl)
        h.write_u64_both(x23 + off + 8, vals + idx * 0x10)
    h.write_u64_both(vtbl + 0xf0, vfn)

    def uc_vfn(uc):
        o = uc.reg_read(UC_ARM64_REG_X0)
        ptr = struct.unpack("<Q", uc.mem_read(o + 8, 8))[0]
        uc.reg_write(UC_ARM64_REG_X0, ptr)

    def c_vfn(cpu):
        o = cpu.x[0]
        ptr = struct.unpack("<Q", h.read_c(o + 8, 8))[0]
        cpu.x[0] = ptr

    h.register_stub(vfn, uc_vfn, c_vfn, is_main_fn=False)
    h.register_stub(
        0x0177a0e0,
        lambda uc: uc.reg_write(UC_ARM64_REG_X0, sun_v),
        lambda cpu: cpu.x.__setitem__(0, sun_v),
    )

    try:
        for i in range(n):
            # cam_h, kr, km, g_mul, sun_color(3), sun_intensity
            h.write_f32_both(vals + 0 * 0x10, rng.uniform(0.05, 10.0))  # cam_h
            h.write_f32_both(vals + 1 * 0x10, rng.uniform(0.1, 2.0))    # kr
            h.write_f32_both(vals + 2 * 0x10, rng.uniform(0.1, 2.0))    # km
            h.write_f32_both(vals + 3 * 0x10, rng.uniform(0.2, 1.5))    # ground mul
            h.write_f32_both(vals + 4 * 0x10 + 0, rng.uniform(0.2, 1.5))
            h.write_f32_both(vals + 4 * 0x10 + 4, rng.uniform(0.2, 1.5))
            h.write_f32_both(vals + 4 * 0x10 + 8, rng.uniform(0.2, 1.5))
            h.write_f32_both(vals + 5 * 0x10, rng.uniform(1.0, 25.0))   # sun intensity

            # Sun dir (normalized)
            sx, sy, sz = rng.uniform(-1, 1), rng.uniform(-0.8, 1.0), rng.uniform(-1, 1)
            sl = math.sqrt(sx*sx + sy*sy + sz*sz) or 1.0
            h.write_f32_both(sun_v + 0, sx / sl)
            h.write_f32_both(sun_v + 4, sy / sl)
            h.write_f32_both(sun_v + 8, sz / sl)

            # Ray dir: test upward sky rays, horizontal rays, and downward ground-hitting rays!
            dx = rng.uniform(-1.0, 1.0)
            dy = rng.uniform(-0.9, -0.05) if (i % 3 == 0) else rng.uniform(0.01, 1.0)
            dz = rng.uniform(-1.0, 1.0)
            if i == 1:
                dx = dy = dz = 0.0
            h.run_both(
                0x0178e580,
                regs={0: arg0},
                fregs={0: f32_bits(dx), 1: f32_bits(dy), 2: f32_bits(dz)},
                check_v_count=4,
            )
    finally:
        h.clear_stubs()
    return n


def test_029a6f70(h: Harness, rng: random.Random) -> int:
    n = 120
    proj = HEAP_BASE + 0x1000
    dst  = HEAP_BASE + 0x1200
    src  = HEAP_BASE + 0x1300

    for i in range(n):
        h.zero_both(dst, 0x40)
        for k in range(16):
            h.write_f32_both(src + k * 4, rand_f32(rng, 10.0))
        h.write_f32_both(proj + 0x90, rand_f32(rng, 2.0))
        h.write_f32_both(proj + 0x94, rand_f32(rng, 2.0))
        ori = i % 8  # hits 0, 1, 2, 3, 4, 5, 6, 7 (all 5 switch cases + default!)
        h.run_both(
            0x029a6f70,
            regs={0: proj, 1: dst, 2: src, 3: ori},
            mem_regions=[(dst, 0x40)],
        )
    return n


def test_029a6c70(h: Harness, rng: random.Random) -> int:
    n = 100
    proj = HEAP_BASE + 0x1000
    vtbl = HEAP_BASE + 0x1200
    fn58 = STUB_BASE + 0x400
    fn60 = STUB_BASE + 0x420

    h.write_u64_both(proj, vtbl)
    h.write_u64_both(vtbl + 0x58, fn58)
    h.write_u64_both(vtbl + 0x60, fn60)

    h.register_stub(
        fn58,
        lambda uc: h.uc_log.append(("58", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1))),
        lambda cpu: h.c_log.append(("58", cpu.x[0], cpu.x[1])),
        is_main_fn=False,
    )
    h.register_stub(
        fn60,
        lambda uc: h.uc_log.append(("60", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1),
                                    uc.reg_read(UC_ARM64_REG_X2), uc.reg_read(UC_ARM64_REG_X3) & 0xFFFFFFFF)),
        lambda cpu: h.c_log.append(("60", cpu.x[0], cpu.x[1], cpu.x[2], cpu.x[3] & 0xFFFFFFFF)),
        is_main_fn=False,
    )

    try:
        for i in range(n):
            d0 = i & 1
            d1 = (i >> 1) & 1
            h.write_u8_both(proj + 8, d0)
            h.write_u8_both(proj + 9, d1)
            h.write_u32_both(proj + 0x8c, rng.randint(0, 6))
            h.run_both(
                0x029a6c70,
                regs={0: proj},
                check_x0=True,
                mem_regions=[(proj + 8, 2)],
                check_logs=True,
            )
    finally:
        h.clear_stubs()
    return n


def test_0179d920(h: Harness, rng: random.Random) -> int:
    n = 150
    out  = HEAP_BASE + 0x1000
    ext  = HEAP_BASE + 0x1100
    ctr  = HEAP_BASE + 0x1120
    spot = HEAP_BASE + 0x1200

    for i in range(n):
        h.zero_both(out, 0x20)
        for k in range(3):
            h.write_f32_both(ext + k * 4, rng.uniform(0.1, 20.0))
            h.write_f32_both(ctr + k * 4, rand_f32(rng, 20.0))
            h.write_f32_both(spot + 0x44 + k * 4, rand_f32(rng, 10.0))
        if i % 3 == 0:
            # Force eye inside AABB (tests 0.01f near-distance branch!)
            c0 = struct.unpack("<3f", h.read_uc(ctr, 12))
            s0 = struct.unpack("<3f", h.read_uc(spot + 0x44, 12))
            w4 = i & 1
            for k in range(3):
                h.write_f32_both(spot + 0x38 + k * 4, c0[k] + (0.0 if w4 else s0[k]))
        else:
            w4 = i & 1
            for k in range(3):
                h.write_f32_both(spot + 0x38 + k * 4, rand_f32(rng, 50.0))

        h.run_both(
            0x0179d920,
            regs={0: out, 1: ext, 2: ctr, 3: spot, 4: w4},
            check_v_count=2,
            mem_regions=[(out, 0x18)],
        )
    return n


def test_01163250(h: Harness, rng: random.Random) -> int:
    n = 120
    pbc  = HEAP_BASE + 0x1000
    pos  = HEAP_BASE + 0x1100
    mask = HEAP_BASE + 0x1200
    cur_ret = [1, 0, 0, 0, 0]

    def uc_ab0(uc):
        for idx, r in enumerate((UC_ARM64_REG_X2, UC_ARM64_REG_X3, UC_ARM64_REG_X4, UC_ARM64_REG_X5)):
            uc.mem_write(uc.reg_read(r), struct.pack("<I", cur_ret[idx + 1]))
        uc.reg_write(UC_ARM64_REG_X0, cur_ret[0])

    def c_ab0(cpu):
        for idx in range(4):
            ctypes.memmove(h.host_mem_ptr + cpu.x[idx + 2], struct.pack("<I", cur_ret[idx + 1]), 4)
        cpu.x[0] = cur_ret[0]

    h.register_stub(0x01162ab0, uc_ab0, c_ab0)
    try:
        for i in range(n):
            h.write_u32_both(mask + 0, rng.getrandbits(32))
            h.write_u32_both(mask + 4, rng.getrandbits(32))
            cur_ret[0] = 0 if (i % 7 == 0) else 1
            for k in range(1, 5):
                cur_ret[k] = rng.choice([0, 1, 31, 32, 62, 63, 64, 0xFFFFFFFF, rng.randint(0, 70)])
            h.run_both(0x01163250, regs={0: pbc, 1: pos, 2: mask}, check_x0=True)
    finally:
        h.clear_stubs()
    return n


def test_01da4020(h: Harness, rng: random.Random) -> int:
    # Exhaustive test over ALL 256 possible byte values!
    buf = HEAP_BASE + 0x1000
    for b in range(256):
        h.write_u8_both(buf, b)
        h.run_both(0x01da4020, regs={0: buf}, check_x0=True)
    return 256


def test_01ef8150(h: Harness, rng: random.Random) -> int:
    n = 120
    g_slot = HEAP_BASE + 0x1000
    mgr    = HEAP_BASE + 0x2000
    sub    = HEAP_BASE + 0x30000
    vtbl   = HEAP_BASE + 0x30200
    vfn    = STUB_BASE + 0x500

    h.write_u64_both(0x042d3d78, g_slot, save_if_main=True)
    h.write_u64_both(mgr + 0x60, sub)
    h.write_u64_both(sub, vtbl)
    h.write_u64_both(vtbl + 0x38, vfn)

    vret = [HEAP_BASE + 0x40000]
    h.register_stub(
        vfn,
        lambda uc: uc.reg_write(UC_ARM64_REG_X0, vret[0]),
        lambda cpu: cpu.x.__setitem__(0, vret[0]),
        is_main_fn=False,
    )

    try:
        for i in range(n):
            mode = i % 4
            if mode == 0:
                h.write_u64_both(g_slot, 0)  # null manager
            elif mode == 1:
                h.write_u64_both(g_slot, mgr)
                h.write_u8_both(mgr + 0x26b2b, 0)
                h.write_u64_both(mgr + 0xc0, 0)  # null inner ptr
            elif mode == 2:
                h.write_u64_both(g_slot, mgr)
                h.write_u8_both(mgr + 0x26b2b, 0)
                h.write_u64_both(mgr + 0xc0, HEAP_BASE + 0x50000)
            else:
                h.write_u64_both(g_slot, mgr)
                h.write_u8_both(mgr + 0x26b2b, 1)
                vret[0] = 0 if (i % 8 == 3) else (HEAP_BASE + 0x60000)
            idx = rng.choice([0, 1, 2, 7, 8, 9, 0xFFFFFFFF])
            h.run_both(0x01ef8150, regs={0: idx}, check_x0=True)
    finally:
        h.clear_stubs()
    return n


def test_03201100(h: Harness, rng: random.Random) -> int:
    n = 100
    job  = HEAP_BASE + 0x1000
    obj  = HEAP_BASE + 0x1200
    vtbl = HEAP_BASE + 0x1400
    vfn  = STUB_BASE + 0x600

    h.write_u64_both(obj, vtbl)
    h.write_u64_both(vtbl, vfn)

    def uc_vfn(uc):
        p1 = uc.reg_read(UC_ARM64_REG_X1)
        val = struct.unpack("<Q", uc.mem_read(p1, 8))[0]
        h.uc_log.append(("invoke", uc.reg_read(UC_ARM64_REG_X0), val))

    def c_vfn(cpu):
        p1 = cpu.x[1]
        val = struct.unpack("<Q", h.read_c(p1, 8))[0]
        h.c_log.append(("invoke", cpu.x[0], val))

    h.register_stub(vfn, uc_vfn, c_vfn, is_main_fn=False)
    try:
        for i in range(n):
            if i % 5 == 0:
                h.write_u64_both(job + 0x10, 0)
            else:
                h.write_u64_both(job + 0x10, obj)
                h.write_u64_both(job + 0x18, rng.getrandbits(64))
            h.run_both(0x03201100, regs={0: job}, check_logs=True)
    finally:
        h.clear_stubs()
    return n


def test_028d9d00(h: Harness, rng: random.Random) -> int:
    n = 150
    em    = HEAP_BASE + 0x10000
    a0    = HEAP_BASE + 0x12000
    res78 = HEAP_BASE + 0x14000
    r240  = HEAP_BASE + 0x15000
    x24   = HEAP_BASE + 0x16000
    x21   = HEAP_BASE + 0x17000
    x20   = HEAP_BASE + 0x18000
    x28   = HEAP_BASE + 0x19000
    # Buffers pointed to by x20
    buf_pos = HEAP_BASE + 0x20000
    buf_vel = HEAP_BASE + 0x21000
    buf_scl = HEAP_BASE + 0x22000
    buf_rnd = HEAP_BASE + 0x23000
    buf_rot = HEAP_BASE + 0x24000
    buf_c0  = HEAP_BASE + 0x25000
    buf_c1  = HEAP_BASE + 0x26000
    buf_m0  = HEAP_BASE + 0x27000
    buf_m1  = HEAP_BASE + 0x28000
    buf_m2  = HEAP_BASE + 0x29000
    # Emitter matrix buffers +0x210..+0x220
    em_m0   = HEAP_BASE + 0x2a000
    em_m1   = HEAP_BASE + 0x2b000
    em_m2   = HEAP_BASE + 0x2c000
    # Random tables (512 * 16 bytes each)
    tbl_jit_ptr = HEAP_BASE + 0x2e000
    tbl_jit     = HEAP_BASE + 0x30000
    tbl_noi_ptr = HEAP_BASE + 0x2e010
    tbl_noi     = HEAP_BASE + 0x34000
    # GOT constants for nn::util sin/cos & MatrixRowMajor4x3f::ConstantIdentity
    consts      = HEAP_BASE + 0x38000
    shape_tbl   = HEAP_BASE + 0x39000
    shape_fn    = STUB_BASE + 0x700
    child_res0  = HEAP_BASE + 0x3a000
    child_res0_p10 = HEAP_BASE + 0x3a100
    child_out0  = HEAP_BASE + 0x3c000

    # Fill nn::util constants
    h.write_f32_both(consts + 0x00, 1.0 / (2.0 * math.pi))  # Float1Divided2Pi
    h.write_f32_both(consts + 0x04, 2.0 * math.pi)          # Float2Pi
    h.write_f32_both(consts + 0x08, math.pi * 0.5)          # FloatPiDivided2
    h.write_f32_both(consts + 0x0c, math.pi)                # FloatPi
    h.write_f32_both(consts + 0x10, 1.1920929e-7)           # FloatUlp
    # SinCoefficients (5 floats) & CosCoefficients (5 floats)
    sin_c = [2.5052108e-8, 2.7557319e-6, 1.984127e-4, 8.333333e-3, 1.6666667e-1]
    cos_c = [2.0876757e-9, 2.7557314e-7, 2.4801587e-5, 1.3888889e-3, 4.1666668e-2]
    for k, v in enumerate(sin_c):
        h.write_f32_both(consts + 0x20 + k * 4, v)
    for k, v in enumerate(cos_c):
        h.write_f32_both(consts + 0x40 + k * 4, v)
    # Identity 4x3 at consts + 0x80
    id43 = [1,0,0,0, 0,1,0,0, 0,0,1,0]
    for k, v in enumerate(id43):
        h.write_f32_both(consts + 0x80 + k * 4, float(v))

    h.write_u64_both(0x04317868, consts + 0x00, save_if_main=True)
    h.write_u64_both(0x04317870, consts + 0x04, save_if_main=True)
    h.write_u64_both(0x04317878, consts + 0x08, save_if_main=True)
    h.write_u64_both(0x04317880, consts + 0x20, save_if_main=True)
    h.write_u64_both(0x04317888, consts + 0x40, save_if_main=True)
    h.write_u64_both(0x04317890, consts + 0x0c, save_if_main=True)
    h.write_u64_both(0x043178f8, consts + 0x80, save_if_main=True)
    h.write_u64_both(0x04317900, consts + 0x0c, save_if_main=True)
    h.write_u64_both(0x04317908, consts + 0x10, save_if_main=True)
    h.write_u64_both(0x043178e8, shape_tbl,     save_if_main=True)
    h.write_u64_both(0x043178f0, tbl_jit_ptr,   save_if_main=True)
    h.write_u64_both(0x04317910, tbl_noi_ptr,   save_if_main=True)
    h.write_u64_both(tbl_jit_ptr, tbl_jit)
    h.write_u64_both(tbl_noi_ptr, tbl_noi)
    h.write_u64_both(shape_tbl + 0, shape_fn)

    for k in range(512 * 4):
        h.write_f32_both(tbl_jit + k * 4, rand_f32(rng, 1.0))
        h.write_f32_both(tbl_noi + k * 4, rand_f32(rng, 1.0))

    shape_ret = [1]
    shape_pos = [0.0, 0.0, 0.0, 0.0]
    shape_vel = [0.0, 0.0, 0.0, 0.0]

    def uc_shape(uc):
        p_va = uc.reg_read(UC_ARM64_REG_X0)
        v_va = uc.reg_read(UC_ARM64_REG_X1)
        uc.mem_write(p_va, struct.pack("<4f", *shape_pos))
        uc.mem_write(v_va, struct.pack("<4f", *shape_vel))
        uc.reg_write(UC_ARM64_REG_X0, shape_ret[0])

    def c_shape(cpu):
        ctypes.memmove(h.host_mem_ptr + cpu.x[0], struct.pack("<4f", *shape_pos), 16)
        ctypes.memmove(h.host_mem_ptr + cpu.x[1], struct.pack("<4f", *shape_vel), 16)
        cpu.x[0] = shape_ret[0]

    child_spawn_ret = [child_out0]

    def uc_2f80(uc):
        h.uc_log.append(("2f80", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1),
                         uc.reg_read(UC_ARM64_REG_X3), uc.reg_read(UC_ARM64_REG_X4) & 0xFFFFFFFF))
        uc.reg_write(UC_ARM64_REG_X0, child_spawn_ret[0])

    def c_2f80(cpu):
        h.c_log.append(("2f80", cpu.x[0], cpu.x[1], cpu.x[3], cpu.x[4] & 0xFFFFFFFF))
        cpu.x[0] = child_spawn_ret[0]

    h.register_stub(shape_fn, uc_shape, c_shape, is_main_fn=False)
    h.register_stub(0x028d2f80, uc_2f80, c_2f80)

    try:
        for i in range(n):
            h.zero_both(em, 0x800)
            h.zero_both(a0, 0xb00)
            h.zero_both(res78, 0x300)
            h.zero_both(r240, 0x400)
            h.zero_both(x24, 0x40)
            h.zero_both(x21, 0x160)
            h.zero_both(x20, 0x60)
            h.zero_both(x28, 0x60)
            h.zero_both(child_out0, 0x700)

            pidx = rng.randint(0, 3)
            h.write_u64_both(em + 0x78, res78)
            h.write_u64_both(em + 0xa0, a0)
            h.write_u64_both(em + 0x240, r240)
            h.write_u64_both(em + 0x210, em_m0)
            h.write_u64_both(em + 0x218, em_m1)
            h.write_u64_both(em + 0x220, em_m2)

            h.write_u32_both(em + 0x14, rng.getrandbits(32))
            h.write_u32_both(em + 0x1c, rng.randint(0, 1000))
            h.write_f32_both(em + 0x44, rng.uniform(0.0, 100.0))
            h.write_f32_both(em + 0x48, rng.choice([0.0, 0.5, 1.0, 2.0]))
            h.write_f32_both(em + 0x68, rng.uniform(0.5, 2.0))
            h.write_u16_both(em + 0xa8, rng.randint(0, 511))
            h.write_u16_both(em + 0xaa, rng.randint(0, 511))
            h.write_u32_both(em + 0xac, rng.getrandbits(32))
            h.write_f32_both(em + 0x6d8, rng.uniform(5.0, 60.0))
            h.write_f32_both(em + 0x708, rand_f32(rng, 2.0))
            h.write_f32_both(em + 0x714, rng.uniform(0.2, 3.0))
            h.write_f32_both(em + 0x718, rng.uniform(0.2, 3.0))
            h.write_f32_both(em + 0x71c, rng.uniform(0.2, 3.0))

            # Matrices at em+0x350..0x46f, em_m0..m2, x28
            for base in (em + 0x350, em + 0x3d0, em + 0x410, x28):
                for k in range(16):
                    h.write_f32_both(base + k * 4, rand_f32(rng, 2.0))
            for k in range(4):
                h.write_f32_both(em + 0x460 + k * 4, rand_f32(rng, 2.0))
            for buf_m in (em_m0, em_m1, em_m2):
                for k in range(4):
                    h.write_f32_both(buf_m + pidx * 16 + k * 4, rand_f32(rng, 2.0))

            h.write_u8_both(x28 + 0x5c, i & 1)
            for k in range(3):
                h.write_f32_both(x28 + 0x40 + k * 4, rng.uniform(0.5, 2.0))

            # a0 fields covering ALL branches!
            h.write_u8_both(a0 + 0x880, 0)
            mode793 = i % 3
            h.write_u8_both(a0 + 0x793, mode793)
            h.write_u8_both(a0 + 0x83b, (i >> 1) & 1)
            h.write_u8_both(a0 + 0x8f0, 1 if (i % 9 == 0) else 0)
            h.write_u32_both(a0 + 0x904, rng.randint(0, 50))
            h.write_f32_both(a0 + 0x908, rng.uniform(0.0, 1.0))
            h.write_f32_both(a0 + 0x858, 0.0 if (i % 4 == 0) else rand_f32(rng, 1.0))
            for off in (0x9ac, 0x9b0, 0x9b4):
                h.write_f32_both(a0 + off, rand_f32(rng, 2.0))
            h.write_f32_both(a0 + 0x9b8, 0.0 if (i % 3 == 0) else rng.uniform(5.0, 90.0))
            h.write_f32_both(a0 + 0x9bc, 0.0 if (i % 3 == 1) else rand_f32(rng, 2.0))
            for off in (0x9c0, 0x9c4, 0x9c8, 0x9cc, 0x9d0):
                h.write_f32_both(a0 + off, rand_f32(rng, 2.0))
            h.write_f32_both(a0 + 0x9d4, rng.uniform(0.1, 3.0))
            sx_v = rng.uniform(0.0, 30.0)
            h.write_f32_both(a0 + 0xa1c, sx_v)
            h.write_f32_both(a0 + 0xa20, sx_v if (i % 2 == 0) else rng.uniform(0.0, 30.0))
            h.write_f32_both(a0 + 0xa24, rng.uniform(0.0, 30.0))

            # res78 & r240
            h.write_f32_both(res78 + 0x64, rng.uniform(0.5, 2.0))
            for off in (0x120, 0x124, 0x128, 0x140, 0x144, 0x148, 0x1fc, 0x200, 0x204, 0x208, 0x220):
                h.write_f32_both(res78 + off, rand_f32(rng, 2.0))
            for off in (0x330, 0x334, 0x338):
                h.write_f32_both(r240 + off, rand_f32(rng, 3.0))

            # x20 pointers
            h.write_u64_both(x20 + 0x00, buf_pos)
            h.write_u64_both(x20 + 0x08, buf_vel)
            h.write_u64_both(x20 + 0x18, buf_scl)
            h.write_u64_both(x20 + 0x20, buf_rnd)
            h.write_u64_both(x20 + 0x28, buf_rot)
            h.write_u64_both(x20 + 0x30, buf_c0 if (i % 2 == 0) else 0)
            h.write_u64_both(x20 + 0x38, buf_c1)
            # Only set per-particle matrix buffers when x28 == 0 or mode != 0 (matching real emitter)
            use_pmtx = (i % 2 == 0) and (mode793 != 0 or i % 5 == 0)
            h.write_u64_both(x20 + 0x40, buf_m0 if use_pmtx else 0)
            h.write_u64_both(x20 + 0x48, buf_m1)
            h.write_u64_both(x20 + 0x50, buf_m2)

            # Child emitter loop
            n_ch = 0 if (i % 3 != 0) else rng.randint(1, 2)
            h.write_u32_both(r240 + 0x88, n_ch)
            h.write_u64_both(em + 0x248, child_res0 if (i % 6 == 0) else 0)
            h.write_u64_both(em + 0x250, child_res0)
            h.write_u64_both(em + 0x4d8, HEAP_BASE + 0x3f000)
            h.write_u64_both(em + 0x4e0, HEAP_BASE + 0x3f008)
            h.write_u64_both(child_res0 + 0x10, child_res0_p10)
            h.write_u8_both(child_res0_p10 + 0x82c, 1 if (i % 12 == 0) else 0)
            child_spawn_ret[0] = child_out0 if (i % 24 == 0) else 0

            # Shape outputs
            shape_ret[0] = 0 if (i == 0) else 1
            if i % 10 == 2:
                # Zero XZ position -> forces LCG fallback inside radial offset!
                shape_pos[:] = [0.0, rand_f32(rng, 1.0), 0.0, 0.0]
            else:
                shape_pos[:] = [rand_f32(rng, 2.0) for _ in range(4)]
            shape_vel[:] = [rand_f32(rng, 2.0) for _ in range(4)]

            use_x28 = 0 if (i % 5 == 0) else x28
            use_x21 = 0 if (n_ch == 0 and i % 4 == 0) else x21
            stack_args = struct.pack("<QQ", i & 0xFF, use_x28)

            h.zero_both(buf_pos, 0x40)
            h.zero_both(buf_vel, 0x40)
            h.zero_both(buf_scl, 0x40)
            h.zero_both(buf_rnd, 0x40)
            h.zero_both(buf_rot, 0x40)
            h.zero_both(buf_c0, 0x40)
            h.zero_both(buf_c1, 0x40)
            h.zero_both(buf_m0, 0x40)
            h.zero_both(buf_m1, 0x40)
            h.zero_both(buf_m2, 0x40)

            h.run_both(
                0x028d9d00,
                regs={0: 0, 1: em, 2: i, 3: x24, 4: use_x21, 5: x20, 6: pidx, 7: i & 7},
                stack_args=stack_args,
                check_x0=True,
                mem_regions=[
                    (em + 0x1c, 4), (em + 0xa8, 8),
                    (x24, 0x10), (x21, 0x158),
                    (buf_pos, 0x40), (buf_vel, 0x40), (buf_scl, 0x40),
                    (buf_rnd, 0x40), (buf_rot, 0x40), (buf_c0, 0x40), (buf_c1, 0x40),
                    (buf_m0, 0x40), (buf_m1, 0x40), (buf_m2, 0x40),
                    (child_out0 + 0x3d0, 0x80), (child_out0 + 0x5e8, 0x68),
                ],
                check_logs=True,
            )
    finally:
        h.clear_stubs()
    return n


def main():
    rng = random.Random(20261129)
    with tempfile.TemporaryDirectory() as td:
        tmpdir = Path(td)
        lib = compile_host_lib(tmpdir)
        h = Harness(DEFAULT_MAIN_NSO, lib)

        tests = [
            ("0x02b54cb0 (nn::vfx::ViewParam::Set pure leaf)",         test_02b54cb0),
            ("0x02aa8250 (DepthShadow LiSPSM frustum/cascade math)",   test_02aa8250),
            ("0x0178e580 (Atmospheric Rayleigh/Mie sky scattering)",   test_0178e580),
            ("0x029a6f70 (sead::Projection::doUpdateDeviceMatrix)",    test_029a6f70),
            ("0x029a6c70 (sead::Projection::updateMatrixImpl_)",       test_029a6c70),
            ("0x0179d920 (VolumetricEffect AABB/SpotLight math)",      test_0179d920),
            ("0x01163250 (.pbc 4-corner ground-attribute bitmask)",    test_01163250),
            ("0x01da4020 (state validity leaf, all 256 byte values)",  test_01da4020),
            ("0x01ef8150 (village/field struct table lookup)",         test_01ef8150),
            ("0x03201100 (mc::JobDelegate::invoke)",                   test_03201100),
            ("0x028d9d00 (nn::vfx::Emitter SIMD particle spawn/init)", test_028d9d00),
        ]

        cnt = lib.test_entry_count()
        assert cnt == len(tests), f"Expected {len(tests)} Tier-9A entries, got {cnt}"
        total = 0
        for label, fn in tests:
            n = fn(h, rng)
            total += n
            print(f"[PASS] {label}: {n}/{n} 0-ULP bit-exact")

        print(f"\nALL {cnt} TIER-9A HLEs ({total} randomized+edge cases) PASSED 100% 0-ULP BIT-EXACT!")


if __name__ == "__main__":
    main()
