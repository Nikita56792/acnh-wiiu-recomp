#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for runtime/hle/game_hot_hle_t7.c.

Compiles runtime/hle/game_hot_hle_t7.c on the host (using the real runtime/include/cpu.h and
guest_mem.h) and runs Unicorn UC_ARCH_ARM64 directly on the actual ACNH v1.0.0 `main` NSO bytes
across 120+ randomized + targeted edge-case inputs for EVERY Tier-7 HLE function.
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
#include "game_hot_hle_t7.h"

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

uint32_t test_host_sinf_bits(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    f = sinf(f);
    memcpy(&u, &f, sizeof u);
    return u;
}

uint32_t test_host_cosf_bits(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    f = cosf(f);
    memcpy(&u, &f, sizeof u);
    return u;
}

uint32_t test_entry_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_t7_entries(&n);
    return n;
}

uint32_t test_entry_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t7_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t7_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t7_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t7.c"),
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
    lib.test_host_sinf_bits.argtypes = [ctypes.c_uint32]
    lib.test_host_sinf_bits.restype = ctypes.c_uint32
    lib.test_host_cosf_bits.argtypes = [ctypes.c_uint32]
    lib.test_host_cosf_bits.restype = ctypes.c_uint32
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

        # GOT entries for PLT imports used by Tier-7 functions
        self.plt_targets = {
            0x0320e580: (0x042ce888, STUB_BASE + 0x100),  # sinf
            0x0320e590: (0x042ce890, STUB_BASE + 0x110),  # cosf
            0x0320e5c0: (0x042ce8a8, STUB_BASE + 0x120),  # nn::os::GetTlsValue
            0x0320e5e0: (0x042ce8b8, STUB_BASE + 0x130),  # nn::os::GetCurrentCoreNumber
            0x0320e420: (0x042ce7d8, STUB_BASE + 0x140),  # nn::os::GetSystemTick
            0x0320e3e0: (0x042ce7b8, STUB_BASE + 0x150),  # __cxa_guard_acquire
            0x0320e3f0: (0x042ce7c0, STUB_BASE + 0x160),  # __cxa_guard_release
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
        _, sin_stub = self.plt_targets[0x0320e580]
        _, cos_stub = self.plt_targets[0x0320e590]

        def uc_sin(uc):
            u = uc.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF
            uc.reg_write(UC_ARM64_REG_V0, self.lib.test_host_sinf_bits(u))

        def uc_cos(uc):
            u = uc.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF
            uc.reg_write(UC_ARM64_REG_V0, self.lib.test_host_cosf_bits(u))

        self.uc_stubs[sin_stub] = uc_sin
        self.uc_stubs[cos_stub] = uc_cos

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
        self.mu.emu_start(pc, RET_LR, count=800000)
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

        assert int(cpu.sp) == sp0, f"SP not restored @ 0x{pc:08x}: 0x{cpu.sp:x} vs 0x{sp0:x}"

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


def install_tls_stubs(h: Harness, state: dict):
    def mk_tls(is_uc):
        def fn(obj):
            slot = (obj.reg_read(UC_ARM64_REG_X0) if is_uc else int(obj.x[0])) & 0xFFFFFFFF
            ret = state["tls_ret"]
            if is_uc:
                h.uc_log.append(("tls", slot))
                obj.reg_write(UC_ARM64_REG_X0, ret)
            else:
                h.c_log.append(("tls", slot))
                obj.x[0] = ret
        return fn

    def mk_core(is_uc):
        def fn(obj):
            ret = state["core_ret"]
            if is_uc:
                h.uc_log.append(("core",))
                obj.reg_write(UC_ARM64_REG_X0, ret)
            else:
                h.c_log.append(("core",))
                obj.x[0] = ret
        return fn

    h.register_plt_stub(0x0320e5c0, mk_tls(True), mk_tls(False))
    h.register_plt_stub(0x0320e5e0, mk_core(True), mk_core(False))


# ============================================================================
# 1. Test 0x015685d0 (Field grid AABB/region converter - pure leaf)
# ============================================================================

def test_015685d0(h: Harness, n_cases: int = 128):
    rng = random.Random(0x15685d0)
    h.clear_stubs()
    src_va = HEAP_BASE + 0x1000
    dst_va = HEAP_BASE + 0x1100

    edges = [
        (0, 0), (-1, -1), (-1, 0), (0, -1), (1, 1), (-2, 2),
        (100, -100), (-100000, 100000), (0x7FFFFFFF, -0x80000000),
        (0x1000000, -0x1000000), (214748364, -214748364),
    ]
    for tc in range(n_cases):
        h.zero_both(src_va, 0x200)
        if tc == 0:
            # Null dst pointer early exit
            h.run_both(0x015685d0, regs={0: src_va, 1: 0}, mem_regions=[(dst_va, 0x30)])
            continue
        if tc - 1 < len(edges):
            ix, iz = edges[tc - 1]
        else:
            ix = rng.randint(-5000, 5000)
            iz = rng.randint(-5000, 5000)
        h.write_both(src_va + 8, struct.pack("<ii", ix, iz))
        h.write_both(dst_va, b"\x55" * 0x30)
        h.run_both(0x015685d0, regs={0: src_va, 1: dst_va}, mem_regions=[(dst_va, 0x30)])
    print(f"  [PASS] 0x015685d0 (field grid AABB converter, pure leaf): {n_cases}/{n_cases} 0-ULP exact")


# ============================================================================
# 2. Test 0x020bf820 (World tile rotated grid projection - pure leaf)
# ============================================================================

def test_020bf820(h: Harness, n_cases: int = 128):
    rng = random.Random(0x20bf820)
    h.clear_stubs()
    self_va = HEAP_BASE + 0x1000
    sub_va  = HEAP_BASE + 0x2000
    ent_va  = HEAP_BASE + 0x2200
    tile_va = HEAP_BASE + 0x2400
    outx_va = HEAP_BASE + 0x2500
    outz_va = HEAP_BASE + 0x2504

    for tc in range(n_cases):
        h.zero_both(self_va, 0x1600)
        slot = rng.choice([0, 1, 8, 9, 10, 0xFFFFFFFF]) if tc % 7 == 0 else rng.randint(0, 8)
        eff_slot = slot if slot < 9 else 0

        if tc == 0:
            h.run_both(0x020bf820, regs={0: self_va, 1: 0, 2: outz_va, 3: tile_va, 4: slot}, check_x0=True)
            continue
        if tc == 1:
            h.run_both(0x020bf820, regs={0: self_va, 1: outx_va, 2: 0, 3: tile_va, 4: slot}, check_x0=True)
            continue
        if tc == 2:
            h.write_u64_both(self_va + 8, 0)
            h.run_both(0x020bf820, regs={0: self_va, 1: outx_va, 2: outz_va, 3: tile_va, 4: slot}, check_x0=True)
            continue

        h.write_u64_both(self_va + 8, sub_va)
        if tc % 11 != 0:
            h.write_u64_both(sub_va + 0x70 + eff_slot * 8, ent_va)
            h.write_u8_both(ent_va + 0x48, 0 if tc % 13 == 0 else 1)

        area = self_va + 0x40 + eff_slot * 0x70
        minx, maxx = rng.randint(-50, 0), rng.randint(0, 50)
        minz, maxz = rng.randint(-50, 0), rng.randint(0, 50)
        h.write_both(area + 0x10, struct.pack("<ii", minx, minz))
        h.write_both(area + 0x20, struct.pack("<ii", maxx, maxz))
        ox, oz = rng.randint(-60, 60), rng.randint(-60, 60)
        h.write_both(area + 0x58, struct.pack("<ii", ox, oz))

        if tc % 17 == 0:
            tx, tz = minx - 1, minz
        elif tc % 19 == 0:
            tx, tz = maxx + 1, maxz
        elif tc % 23 == 0:
            tx, tz = minx, maxz + 1
        elif tc % 29 == 0:
            tx, tz = minx, minz - 1
        else:
            tx = rng.randint(minx, maxx)
            tz = rng.randint(minz, maxz)
        h.write_both(tile_va + 8, struct.pack("<ii", tx, tz))

        ang_u = rng.choice([0, 0x40000000, 0x80000000, 0xC0000000, 0xFFFFFFFF]) if tc < 15 else rng.getrandbits(32)
        h.write_u32_both(self_va + 0x10, ang_u)
        h.write_both(outx_va, struct.pack("<II", 0xDEADBEEF, 0xCAFEBABE))

        h.run_both(
            0x020bf820,
            regs={0: self_va, 1: outx_va, 2: outz_va, 3: tile_va, 4: slot},
            check_x0=True,
            mem_regions=[(outx_va, 8)],
        )
    print(f"  [PASS] 0x020bf820 (world tile rotated grid projection, pure leaf): {n_cases}/{n_cases} 0-ULP exact")


# ============================================================================
# 3. Test 0x017610f0 (Audio/resource pool free-list sweep & CS sync)
# ============================================================================

def test_017610f0(h: Harness, n_cases: int = 128):
    rng = random.Random(0x17610f0)
    h.clear_stubs()

    def mk_cs(name, is_uc):
        def fn(obj):
            x0 = obj.reg_read(UC_ARM64_REG_X0) if is_uc else int(obj.x[0])
            (h.uc_log if is_uc else h.c_log).append((name, x0))
        return fn

    h.register_stub(0x029a25a0, mk_cs("lock", True), mk_cs("lock", False))
    h.register_stub(0x029a25c0, mk_cs("unlock", True), mk_cs("unlock", False))

    self_va  = HEAP_BASE + 0x1000
    arr1_va  = HEAP_BASE + 0x1400
    objs_va  = HEAP_BASE + 0x2000
    nodes_va = HEAP_BASE + 0x3000
    arr2_va  = HEAP_BASE + 0x4000

    for tc in range(n_cases):
        h.zero_both(self_va, 0x4000)
        n1 = 0 if tc == 0 else (-2 if tc == 1 else rng.randint(0, 5))
        n2 = 0 if tc == 2 else (-1 if tc == 3 else rng.randint(0, 8))

        h.write_u32_both(self_va + 0x10, n1 & 0xFFFFFFFF)
        h.write_u64_both(self_va + 0x18, arr1_va)
        h.write_u32_both(self_va + 0x20, n2 & 0xFFFFFFFF)
        h.write_u64_both(self_va + 0x28, arr2_va)
        h.write_u32_both(self_va + 0x60, rng.randint(0, 10))
        h.write_u32_both(self_va + 0x64, rng.choice([0, 8, 16]))

        # Init list2 head @ self+0x50
        init_prev = 0 if tc % 3 == 0 else (nodes_va + 0x200)
        h.write_u64_both(self_va + 0x50, init_prev)
        h.write_u64_both(self_va + 0x58, self_va + 0x50)

        for i in range(max(n1, 0)):
            ent = arr1_va + i * 0x78
            obj = objs_va + i * 0x100
            h.write_u64_both(ent + 0x18, obj)
            h.write_u32_both(obj + 0xa4, 0x12345678)
            lst = ent + 0x20
            k_len = rng.randint(0, 4)
            if k_len == 0:
                h.write_u64_both(lst, lst)
                h.write_u64_both(lst + 8, lst)
            else:
                chain = [nodes_va + (i * 8 + k) * 0x18 for k in range(k_len)]
                h.write_u64_both(lst + 8, chain[0])
                h.write_u64_both(lst, chain[-1])
                for k, nd in enumerate(chain):
                    prv = lst if k == 0 else chain[k - 1]
                    nxt = lst if k == k_len - 1 else chain[k + 1]
                    h.write_u64_both(nd, prv)
                    h.write_u64_both(nd + 8, nxt)
            h.write_u32_both(lst + 0x10, k_len)

        for j in range(max(n2, 0)):
            ent = arr2_va + j * 0x30
            if rng.random() < 0.45:
                h.write_u64_both(ent + 8, 0)
                h.write_u64_both(ent + 0x10, 0)
            else:
                h.write_u64_both(ent + 8, rng.choice([0, HEAP_BASE + 0x900]))
                h.write_u64_both(ent + 0x10, rng.choice([0, HEAP_BASE + 0x910]))

        h.run_both(
            0x017610f0,
            regs={0: self_va},
            mem_regions=[(self_va, 0x4000)],
            check_logs=True,
        )
    print(f"  [PASS] 0x017610f0 (audio/resource pool free-list sweep): {n_cases}/{n_cases} 0-ULP exact")


# ============================================================================
# 4. Test 0x02af9640 (Model/draw-list culling & atomic draw-queue builder)
# ============================================================================

def test_02af9640(h: Harness, n_cases: int = 128):
    rng = random.Random(0x2af9640)
    h.clear_stubs()
    state = {"tls_ret": 0, "core_ret": 0}
    install_tls_stubs(h, state)

    def mk_2ab84e0(is_uc):
        def fn(obj):
            x0 = obj.reg_read(UC_ARM64_REG_X0) if is_uc else int(obj.x[0])
            (h.uc_log if is_uc else h.c_log).append(("2ab84e0", x0))
            # Optionally mutate byte +0x281 to verify reload
            if is_uc:
                b = obj.mem_read(x0 + 0x281, 1)[0]
                obj.mem_write(x0 + 0x281, bytes([b | 0x40]))
            else:
                b = h.read_c(x0 + 0x281, 1)[0]
                ctypes.memmove(h.host_mem_ptr + x0 + 0x281, bytes([b | 0x40]), 1)
        return fn

    def mk_2b31460(is_uc):
        def fn(obj):
            if is_uc:
                args = (
                    obj.reg_read(UC_ARM64_REG_X0),
                    obj.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF,
                    obj.reg_read(UC_ARM64_REG_X2),
                    obj.reg_read(UC_ARM64_REG_X3) & 0xFFFF,
                    obj.reg_read(UC_ARM64_REG_X4),
                    obj.reg_read(UC_ARM64_REG_X5),
                    obj.reg_read(UC_ARM64_REG_X6) & 0xFFFFFFFF,
                )
                h.uc_log.append(("2b31460",) + args)
            else:
                args = (
                    int(obj.x[0]),
                    int(obj.x[1]) & 0xFFFFFFFF,
                    int(obj.x[2]),
                    int(obj.x[3]) & 0xFFFF,
                    int(obj.x[4]),
                    int(obj.x[5]),
                    int(obj.x[6]) & 0xFFFFFFFF,
                )
                h.c_log.append(("2b31460",) + args)
        return fn

    h.register_stub(0x02ab84e0, mk_2ab84e0(True), mk_2ab84e0(False))
    h.register_stub(0x02b31460, mk_2b31460(True), mk_2b31460(False))

    tls_slot_ptr = struct.unpack("<Q", h.read_c(0x042d2198, 8))[0]
    self_va   = HEAP_BASE + 0x1000
    in_arr    = HEAP_BASE + 0x1400
    q_arr     = HEAP_BASE + 0x1800
    objs_va   = HEAP_BASE + 0x2000
    sh_arrs   = HEAP_BASE + 0x4000
    nodes_va  = HEAP_BASE + 0x5000

    for tc in range(n_cases):
        h.zero_both(self_va, 0x8000)
        h.write_u32_both(tls_slot_ptr, rng.randint(0, 7), save_if_main=True)
        state["tls_ret"]  = 0 if tc % 3 == 0 else rng.randint(1, 3)
        state["core_ret"] = rng.randint(0, 2)

        mode = rng.choice([0, 1, 2, 0xFF]) if tc < 6 else (0 if tc % 2 == 0 else 1)
        w20  = -1 if tc % 3 == 0 else rng.choice([0, 1, 2, -2])

        h.write_u64_both(self_va + 0x110, in_arr)
        h.write_u64_both(self_va + 0x118, 0x11112222)
        h.write_u64_both(self_va + 0x128, 0x33334444)
        h.write_u64_both(self_va + 0x138, q_arr)
        h.write_u32_both(self_va + 0x140, rng.getrandbits(32))
        h.write_u16_both(self_va + 0x144, rng.getrandbits(16))

        if mode == 0:
            n_objs = rng.randint(0, 6)
            h.write_u32_both(self_va + 0x108, n_objs)
            h.write_u32_both(self_va + 0x130, 0)
            nd_cursor = nodes_va
            for i in range(n_objs):
                obj = objs_va + i * 0x300
                h.write_u64_both(in_arr + i * 8, obj)
                h.write_u8_both(obj + 0x280, rng.choice([0, 0x10, 0x05]))
                h.write_u8_both(obj + 0x281, rng.choice([0, 1, 4, 6, 0x02]))
                n_sh = rng.randint(0, 3)
                h.write_u32_both(obj + 0x30, n_sh)
                sh_a = sh_arrs + i * 0x40
                h.write_u64_both(obj + 0x38, sh_a)
                for s in range(n_sh):
                    ch_len = rng.randint(1, 4)
                    ch = [nd_cursor + k * 0x30 for k in range(ch_len)]
                    nd_cursor += ch_len * 0x30
                    h.write_u64_both(sh_a + s * 8, ch[0])
                    for k, nd in enumerate(ch):
                        h.write_u64_both(nd + 0, 0xAAA000 + i * 16 + s * 4 + k)
                        h.write_u64_both(nd + 8, ch[k + 1] if k + 1 < ch_len else 0)
                        h.write_u8_both(nd + 0x1e, rng.choice([0, 0x08, 0x20, 0x24, 0x28, 0x04]))
            st = rng.randint(0, max(n_objs + 1, 1))
            en = rng.randint(st, max(n_objs + 2, st))
        else:
            n_q = rng.randint(0, 6)
            h.write_u32_both(self_va + 0x130, n_q)
            nd_cursor = nodes_va
            for i in range(n_q):
                ch_len = rng.randint(1, 3)
                ch = [nd_cursor + k * 0x30 for k in range(ch_len)]
                nd_cursor += ch_len * 0x30
                h.write_u64_both(q_arr + i * 8, ch[0])
                for k, nd in enumerate(ch):
                    h.write_u64_both(nd + 0, 0xBBB000 + i * 8 + k)
                    h.write_u64_both(nd + 0x10, ch[k + 1] if k + 1 < ch_len else 0)
                    h.write_u8_both(nd + 0x1e, rng.choice([0x04, 0x24, 0xFF]))
            st = rng.randint(0, max(n_q + 1, 1))
            en = rng.randint(st, max(n_q + 2, st))

        h.run_both(
            0x02af9640,
            regs={0: self_va, 1: mode, 2: w20 & 0xFFFFFFFF, 3: st, 4: en},
            mem_regions=[(self_va, 0x8000)],
            check_logs=True,
        )
    print(f"  [PASS] 0x02af9640 (model/draw-list culling & atomic queue): {n_cases}/{n_cases} 0-ULP exact")


# ============================================================================
# 5. Test 0x02b52cd0 (VFX/Ptcl camera/view matrix & draw-state setup)
# ============================================================================

def test_02b52cd0(h: Harness, n_cases: int = 128):
    rng = random.Random(0x2b52cd0)
    h.clear_stubs()
    state = {"tls_ret": 0, "core_ret": 0}
    install_tls_stubs(h, state)

    cb_stub = STUB_BASE + 0x400

    def mk_cb(is_uc):
        def fn(obj):
            if is_uc:
                x0, x1 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1)
                h.uc_log.append(("cb", x0, bytes(obj.mem_read(x1, 0xd0))))
                obj.mem_write(x1 + 0x7c, struct.pack("<ff", 1.25, 2.5))
                obj.mem_write(x1 + 0x88, struct.pack("<f", 3.75))
            else:
                x0, x1 = int(obj.x[0]), int(obj.x[1])
                h.c_log.append(("cb", x0, h.read_c(x1, 0xd0)))
                ctypes.memmove(h.host_mem_ptr + x1 + 0x7c, struct.pack("<ff", 1.25, 2.5), 8)
                ctypes.memmove(h.host_mem_ptr + x1 + 0x88, struct.pack("<f", 3.75), 4)
        return fn

    def mk_2b54cb0(is_uc):
        def fn(obj):
            if is_uc:
                x0 = obj.reg_read(UC_ARM64_REG_X0)
                x1 = obj.reg_read(UC_ARM64_REG_X1)
                x2 = obj.reg_read(UC_ARM64_REG_X2)
                x3 = obj.reg_read(UC_ARM64_REG_X3)
                fs = tuple(obj.reg_read(r) & 0xFFFFFFFF for r in (
                    UC_ARM64_REG_V0, UC_ARM64_REG_V1, UC_ARM64_REG_V2, UC_ARM64_REG_V3, UC_ARM64_REG_V4
                ))
                h.uc_log.append(("2b54cb0", x0, bytes(obj.mem_read(x1, 0x40)), bytes(obj.mem_read(x2, 0x40)), bytes(obj.mem_read(x3, 0x10)), fs))
                obj.mem_write(x0, b"\xA5" * 0x40)
            else:
                x0, x1, x2, x3 = int(obj.x[0]), int(obj.x[1]), int(obj.x[2]), int(obj.x[3])
                fs = tuple(cpu_get_v32(obj, i) for i in range(5))
                h.c_log.append(("2b54cb0", x0, h.read_c(x1, 0x40), h.read_c(x2, 0x40), h.read_c(x3, 0x10), fs))
                ctypes.memmove(h.host_mem_ptr + x0, b"\xA5" * 0x40, 0x40)
        return fn

    def mk_28f04a0(is_uc):
        def fn(obj):
            if is_uc:
                x0, w1, x2, x3 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF, obj.reg_read(UC_ARM64_REG_X2), obj.reg_read(UC_ARM64_REG_X3)
                h.uc_log.append(("28f04a0", x0, w1, x2, x3, bytes(obj.mem_read(x3, 0x40))))
            else:
                x0, w1, x2, x3 = int(obj.x[0]), int(obj.x[1]) & 0xFFFFFFFF, int(obj.x[2]), int(obj.x[3])
                h.c_log.append(("28f04a0", x0, w1, x2, x3, h.read_c(x3, 0x40)))
        return fn

    def mk_29c36d0(is_uc):
        def fn(obj):
            if is_uc:
                h.uc_log.append(("29c36d0", obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF, obj.reg_read(UC_ARM64_REG_X2) & 0xFFFFFFFF))
            else:
                h.c_log.append(("29c36d0", int(obj.x[0]), int(obj.x[1]) & 0xFFFFFFFF, int(obj.x[2]) & 0xFFFFFFFF))
        return fn

    def mk_28f0cf0(is_uc):
        def fn(obj):
            if is_uc:
                x0, w1, x2, x3, w4 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF, obj.reg_read(UC_ARM64_REG_X2), obj.reg_read(UC_ARM64_REG_X3), obj.reg_read(UC_ARM64_REG_X4) & 0xFFFFFFFF
                h.uc_log.append(("28f0cf0", x0, w1, x2, x3, w4, bytes(obj.mem_read(x3, 0xd0))))
            else:
                x0, w1, x2, x3, w4 = int(obj.x[0]), int(obj.x[1]) & 0xFFFFFFFF, int(obj.x[2]), int(obj.x[3]), int(obj.x[4]) & 0xFFFFFFFF
                h.c_log.append(("28f0cf0", x0, w1, x2, x3, w4, h.read_c(x3, 0xd0)))
        return fn

    h.register_stub(cb_stub, mk_cb(True), mk_cb(False), is_main_fn=False)
    h.register_stub(0x02b54cb0, mk_2b54cb0(True), mk_2b54cb0(False))
    h.register_stub(0x028f04a0, mk_28f04a0(True), mk_28f04a0(False))
    h.register_stub(0x029c36d0, mk_29c36d0(True), mk_29c36d0(False))
    h.register_stub(0x028f0cf0, mk_28f0cf0(True), mk_28f0cf0(False))

    tls_slot_ptr = struct.unpack("<Q", h.read_c(0x042d2198, 8))[0]
    g_s4_ptr     = struct.unpack("<Q", h.read_c(0x0431b090, 8))[0]

    x20_va = HEAP_BASE + 0x1000
    x21_va = HEAP_BASE + 0x1500
    x2_va  = HEAP_BASE + 0x1800
    x3_va  = HEAP_BASE + 0x2000
    x8e_va = HEAP_BASE + 0x2200
    cam_va = HEAP_BASE + 0x2400
    arr_va = HEAP_BASE + 0x3000

    for tc in range(n_cases):
        h.zero_both(x20_va, 0x2500)
        h.write_u32_both(tls_slot_ptr, 3, save_if_main=True)
        h.write_f32_both(g_s4_ptr, rand_f32(rng, 10.0), save_if_main=True)
        state["tls_ret"]  = 0 if tc % 2 == 0 else rng.randint(1, 3)
        state["core_ret"] = rng.randint(0, 2)

        h.write_u64_both(x20_va + 0x18, HEAP_BASE + 0x900)
        h.write_u64_both(x20_va + 0x3a0, cb_stub if tc % 2 == 0 else 0)
        h.write_u8_both(x2_va + 8, rng.randint(0, 4))
        h.write_u64_both(x2_va + 0x18, cam_va)
        h.write_u64_both(x2_va + 0x3e0, x8e_va)
        h.write_u32_both(x3_va + 8, rng.randint(0, 4))
        h.write_u64_both(x3_va + 0x10, arr_va)

        if tc == 0:
            mat = [0.0, -0.0, 1.0, -0.0, -0.0, 0.0, -1.0, 0.0, 1.0, 0.0, -0.0, -1.0]
        elif tc == 1:
            mat = [float("nan"), 1.0, 2.0, 3.0, 0.0, float("inf"), 1.0, -1.0, 2.0, 3.0, 4.0, 5.0]
        else:
            mat = [rand_f32(rng, 5.0) for _ in range(12)]
        h.write_both(cam_va, struct.pack("<12f", *mat))
        h.write_both(cam_va + 0xc0, struct.pack("<16I", *[rng.getrandbits(32) for _ in range(16)]))
        for off in (0x140, 0x144, 0x148, 0x14c, 0x154, 0x15c, 0x160):
            h.write_f32_both(cam_va + off, rand_f32(rng, 100.0))

        h.run_both(
            0x02b52cd0,
            regs={0: x20_va, 1: x21_va, 2: x2_va, 3: x3_va, 4: rng.randint(0, 15)},
            mem_regions=[(x8e_va, 0x20)],
            check_logs=True,
        )
    print(f"  [PASS] 0x02b52cd0 (VFX/Ptcl camera/view matrix & draw-state): {n_cases}/{n_cases} 0-ULP exact")


# ============================================================================
# 6. Test 0x02b52790 (VFX/Ptcl pass draw submission & 4x4 matrix transpose)
# ============================================================================

def test_02b52790(h: Harness, n_cases: int = 128):
    rng = random.Random(0x2b52790)
    h.clear_stubs()
    state = {"tls_ret": 0, "core_ret": 0, "tick": 1000}
    install_tls_stubs(h, state)

    def mk_tick(is_uc):
        def fn(obj):
            if is_uc:
                t = state["tick_uc"]
                state["tick_uc"] += 777
                h.uc_log.append(("tick",))
                obj.reg_write(UC_ARM64_REG_X0, t)
            else:
                t = state["tick_c"]
                state["tick_c"] += 777
                h.c_log.append(("tick",))
                obj.x[0] = t
        return fn

    h.register_plt_stub(0x0320e420, mk_tick(True), mk_tick(False))

    cb_stub = STUB_BASE + 0x500

    def mk_cb(is_uc):
        def fn(obj):
            if is_uc:
                h.uc_log.append(("cb", obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1)))
            else:
                h.c_log.append(("cb", int(obj.x[0]), int(obj.x[1])))
        return fn

    def mk_29c36d0(is_uc):
        def fn(obj):
            if is_uc:
                h.uc_log.append(("29c36d0", obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF, obj.reg_read(UC_ARM64_REG_X2) & 0xFFFFFFFF))
            else:
                h.c_log.append(("29c36d0", int(obj.x[0]), int(obj.x[1]) & 0xFFFFFFFF, int(obj.x[2]) & 0xFFFFFFFF))
        return fn

    def mk_2b54cb0(is_uc):
        def fn(obj):
            if is_uc:
                x0, x1, x2, x3 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1), obj.reg_read(UC_ARM64_REG_X2), obj.reg_read(UC_ARM64_REG_X3)
                fs = tuple(obj.reg_read(r) & 0xFFFFFFFF for r in (
                    UC_ARM64_REG_V0, UC_ARM64_REG_V1, UC_ARM64_REG_V2, UC_ARM64_REG_V3, UC_ARM64_REG_V4
                ))
                h.uc_log.append(("2b54cb0", x0, bytes(obj.mem_read(x1, 0x40)), bytes(obj.mem_read(x2, 0x40)), bytes(obj.mem_read(x3, 0x10)), fs))
                obj.mem_write(x0, b"\x5A" * 0x40)
            else:
                x0, x1, x2, x3 = int(obj.x[0]), int(obj.x[1]), int(obj.x[2]), int(obj.x[3])
                fs = tuple(cpu_get_v32(obj, i) for i in range(5))
                h.c_log.append(("2b54cb0", x0, h.read_c(x1, 0x40), h.read_c(x2, 0x40), h.read_c(x3, 0x10), fs))
                ctypes.memmove(h.host_mem_ptr + x0, b"\x5A" * 0x40, 0x40)
        return fn

    def mk_28f04a0(is_uc):
        def fn(obj):
            if is_uc:
                x0, w1, x2, x3 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF, obj.reg_read(UC_ARM64_REG_X2), obj.reg_read(UC_ARM64_REG_X3)
                h.uc_log.append(("28f04a0", x0, w1, x2, x3, bytes(obj.mem_read(x3, 0x40))))
            else:
                x0, w1, x2, x3 = int(obj.x[0]), int(obj.x[1]) & 0xFFFFFFFF, int(obj.x[2]), int(obj.x[3])
                h.c_log.append(("28f04a0", x0, w1, x2, x3, h.read_c(x3, 0x40)))
        return fn

    def mk_28f0890(is_uc):
        def fn(obj):
            if is_uc:
                h.uc_log.append(("28f0890", obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF, obj.reg_read(UC_ARM64_REG_X2) & 0xFFFFFFFF, obj.reg_read(UC_ARM64_REG_X3) & 0xFFFFFFFF))
            else:
                h.c_log.append(("28f0890", int(obj.x[0]), int(obj.x[1]) & 0xFFFFFFFF, int(obj.x[2]) & 0xFFFFFFFF, int(obj.x[3]) & 0xFFFFFFFF))
        return fn

    def mk_28f0a60(is_uc):
        def fn(obj):
            if is_uc:
                h.uc_log.append(("28f0a60", obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF, obj.reg_read(UC_ARM64_REG_X2), obj.reg_read(UC_ARM64_REG_X3) & 0xFFFFFFFF, obj.reg_read(UC_ARM64_REG_X4)))
            else:
                h.c_log.append(("28f0a60", int(obj.x[0]), int(obj.x[1]) & 0xFFFFFFFF, int(obj.x[2]), int(obj.x[3]) & 0xFFFFFFFF, int(obj.x[4])))
        return fn

    h.register_stub(cb_stub, mk_cb(True), mk_cb(False), is_main_fn=False)
    h.register_stub(0x029c36d0, mk_29c36d0(True), mk_29c36d0(False))
    h.register_stub(0x02b54cb0, mk_2b54cb0(True), mk_2b54cb0(False))
    h.register_stub(0x028f04a0, mk_28f04a0(True), mk_28f04a0(False))
    h.register_stub(0x028f0890, mk_28f0890(True), mk_28f0890(False))
    h.register_stub(0x028f0a60, mk_28f0a60(True), mk_28f0a60(False))

    tls_slot_ptr = struct.unpack("<Q", h.read_c(0x042d2198, 8))[0]
    g_s4_ptr     = struct.unpack("<Q", h.read_c(0x0431b090, 8))[0]

    x19_va = HEAP_BASE + 0x1000
    gfx_va = HEAP_BASE + 0x4000
    garr_va = HEAP_BASE + 0x6000
    x25_va = HEAP_BASE + 0x9000
    x23_va = HEAP_BASE + 0x9400
    x20_va = HEAP_BASE + 0x9800

    for tc in range(n_cases):
        h.zero_both(x19_va, 0x9000)
        h.write_u32_both(tls_slot_ptr, 2, save_if_main=True)
        h.write_f32_both(g_s4_ptr, rand_f32(rng, 5.0), save_if_main=True)
        state["tls_ret"]  = 0 if tc % 2 == 0 else rng.randint(1, 3)
        state["core_ret"] = rng.randint(0, 2)
        state["tick_uc"]  = 100000 + tc * 13
        state["tick_c"]   = 100000 + tc * 13

        if tc == 0:
            h.write_u8_both(x19_va + 0x39c, 2)
            h.run_both(0x02b52790, regs={0: x19_va, 1: x25_va, 2: x23_va, 3: 2, 4: 0, 5: x20_va, 6: 1}, check_logs=True)
            continue

        h.write_u64_both(x19_va + 0x18, gfx_va)
        h.write_u8_both(x19_va + 0x39c, 0)
        h.write_u64_both(x19_va + 0x3a0, cb_stub if tc % 3 == 0 else 0)
        h.write_u32_both(x19_va + 0x3d8, rng.choice([0xFFFFFFFF, 0, 1, 2, 3]))
        for ci in range(4):
            h.write_u8_both(x19_va + 0x194c + ci, 0 if (tc + ci) % 2 == 0 else 1)
            h.write_u64_both(x19_va + 0x18f8 + ci * 8, rng.randint(0, 10000))

        h.write_u32_both(gfx_va + 0x1c0, rng.choice([0, 2, 4]))
        h.write_u64_both(gfx_va + 0x1c8, garr_va)

        h.write_u8_both(x25_va + 0x101, rng.choice([0, 1, 2]))
        h.write_u8_both(x25_va + 0x102, rng.choice([0, 1, 2]))

        h.write_both(x20_va, struct.pack("<28I", *[rng.getrandbits(32) for _ in range(28)]))
        h.write_u32_both(x20_va + 0x70, rng.getrandbits(32))
        h.write_u32_both(x20_va + 0x74, rng.getrandbits(32))
        h.write_u32_both(x20_va + 0x78, rng.getrandbits(32))
        h.write_f32_both(x20_va + 0x7c, rand_f32(rng, 10.0))
        h.write_f32_both(x20_va + 0x80, rand_f32(rng, 10.0))
        h.write_f32_both(x20_va + 0x88, rand_f32(rng, 10.0))
        h.write_u32_both(x20_va + 0xb0, rng.randint(0, 31))
        h.write_u32_both(x20_va + 0xb8, rng.choice([0, 1, 2, 3]))
        h.write_u32_both(x20_va + 0xc0, rng.choice([0, 1, 2]))

        w24 = rng.choice([-1, 0, 1, 2, 4])
        for gi in range(max(w24, 0)):
            h.write_u32_both(x23_va + gi * 4, rng.randint(0, 62))
        w21 = rng.randint(0, 7)
        w22 = rng.choice([0, 1, 2, 3])

        h.run_both(
            0x02b52790,
            regs={0: x19_va, 1: x25_va, 2: x23_va, 3: w24 & 0xFFFFFFFF, 4: w21, 5: x20_va, 6: w22},
            mem_regions=[(x19_va + 0x18f0, 0x70), (gfx_va + 0x15c0, 0x10), (garr_va, 0x2000)],
            check_logs=True,
        )
    print(f"  [PASS] 0x02b52790 (VFX/Ptcl pass draw submission): {n_cases}/{n_cases} 0-ULP exact")


# ============================================================================
# 7. Test 0x01493dc0 (Field item/tile visibility & dirty-bitset manager)
# ============================================================================

def test_01493dc0(h: Harness, n_cases: int = 128):
    rng = random.Random(0x1493dc0)
    h.clear_stubs()

    rtti_stub = STUB_BASE + 0x600
    state = {"guard_acq": 1, "rtti_ret": 1, "abe0_ret": 1.0, "a8880_fn": lambda x, y: 0, "aab0_fn": lambda x: 0, "a4340_ret": 1}

    def mk_acq(is_uc):
        def fn(obj):
            x0 = obj.reg_read(UC_ARM64_REG_X0) if is_uc else int(obj.x[0])
            (h.uc_log if is_uc else h.c_log).append(("guard_acq", x0))
            if is_uc: obj.reg_write(UC_ARM64_REG_X0, state["guard_acq"])
            else:     obj.x[0] = state["guard_acq"]
        return fn

    def mk_rel(is_uc):
        def fn(obj):
            x0 = obj.reg_read(UC_ARM64_REG_X0) if is_uc else int(obj.x[0])
            (h.uc_log if is_uc else h.c_log).append(("guard_rel", x0))
            if is_uc: obj.mem_write(x0, b"\x01")
            else:     ctypes.memmove(h.host_mem_ptr + x0, b"\x01", 1)
        return fn

    h.register_plt_stub(0x0320e3e0, mk_acq(True), mk_acq(False))
    h.register_plt_stub(0x0320e3f0, mk_rel(True), mk_rel(False))

    def mk_rtti(is_uc):
        def fn(obj):
            if is_uc:
                h.uc_log.append(("rtti", obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1)))
                obj.reg_write(UC_ARM64_REG_X0, state["rtti_ret"])
            else:
                h.c_log.append(("rtti", int(obj.x[0]), int(obj.x[1])))
                obj.x[0] = state["rtti_ret"]
        return fn

    def mk_14ac7b0(is_uc):
        def fn(obj):
            if is_uc:
                x0, x8 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X8)
                idx = state["pop_uc"]; state["pop_uc"] += 1
                h.uc_log.append(("14ac7b0", x0, x8))
                obj.mem_write(x8, struct.pack("<Qii", 0x11223344, idx, idx * 2))
            else:
                x0, x8 = int(obj.x[0]), int(obj.x[8])
                idx = state["pop_c"]; state["pop_c"] += 1
                h.c_log.append(("14ac7b0", x0, x8))
                ctypes.memmove(h.host_mem_ptr + x8, struct.pack("<Qii", 0x11223344, idx, idx * 2), 16)
        return fn

    def mk_14a8880(is_uc):
        def fn(obj):
            if is_uc:
                x0, w1 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF
                raw = bytes(obj.mem_read(x0, 16))
                h.uc_log.append(("14a8880", raw, w1))
                obj.reg_write(UC_ARM64_REG_X0, state["a8880_fn"](raw, w1))
            else:
                x0, w1 = int(obj.x[0]), int(obj.x[1]) & 0xFFFFFFFF
                raw = h.read_c(x0, 16)
                h.c_log.append(("14a8880", raw, w1))
                obj.x[0] = state["a8880_fn"](raw, w1)
        return fn

    def mk_14ac570(is_uc):
        def fn(obj):
            if is_uc:
                x0, x1, w2 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1), obj.reg_read(UC_ARM64_REG_X2) & 0xFFFFFFFF
                h.uc_log.append(("14ac570", x0, bytes(obj.mem_read(x1, 16)), w2))
            else:
                x0, x1, w2 = int(obj.x[0]), int(obj.x[1]), int(obj.x[2]) & 0xFFFFFFFF
                h.c_log.append(("14ac570", x0, h.read_c(x1, 16), w2))
        return fn

    def mk_177abe0(is_uc):
        def fn(obj):
            u = f32_bits(state["abe0_ret"])
            if is_uc:
                h.uc_log.append(("177abe0", obj.reg_read(UC_ARM64_REG_X0)))
                obj.reg_write(UC_ARM64_REG_V0, u)
            else:
                h.c_log.append(("177abe0", int(obj.x[0])))
                cpu_set_v32(obj, 0, u)
        return fn

    def mk_149aab0(is_uc):
        def fn(obj):
            if is_uc:
                x0, x1, w2, x3 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1), obj.reg_read(UC_ARM64_REG_X2) & 0xFFFFFFFF, obj.reg_read(UC_ARM64_REG_X3)
                v0 = obj.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF
                a3 = struct.unpack("<I", bytes(obj.mem_read(x3, 4)))[0]
                h.uc_log.append(("149aab0", x0, x1, w2, a3, v0))
                obj.reg_write(UC_ARM64_REG_X0, state["aab0_fn"](x0))
            else:
                x0, x1, w2, x3 = int(obj.x[0]), int(obj.x[1]), int(obj.x[2]) & 0xFFFFFFFF, int(obj.x[3])
                v0 = cpu_get_v32(obj, 0)
                a3 = struct.unpack("<I", h.read_c(x3, 4))[0]
                h.c_log.append(("149aab0", x0, x1, w2, a3, v0))
                obj.x[0] = state["aab0_fn"](x0)
        return fn

    def mk_1494390(is_uc):
        def fn(obj):
            if is_uc: h.uc_log.append(("1494390", obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1)))
            else:     h.c_log.append(("1494390", int(obj.x[0]), int(obj.x[1])))
        return fn

    def mk_14a4340(is_uc):
        def fn(obj):
            if is_uc:
                h.uc_log.append(("14a4340", obj.reg_read(UC_ARM64_REG_X0)))
                obj.reg_write(UC_ARM64_REG_X0, state["a4340_ret"])
            else:
                h.c_log.append(("14a4340", int(obj.x[0])))
                obj.x[0] = state["a4340_ret"]
        return fn

    def mk_14944a0(is_uc):
        def fn(obj):
            if is_uc:
                x0, x1, x2, w3 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1), obj.reg_read(UC_ARM64_REG_X2), obj.reg_read(UC_ARM64_REG_X3) & 0xFFFFFFFF
                h.uc_log.append(("14944a0", x0, bytes(obj.mem_read(x1, 16)), x2, w3))
            else:
                x0, x1, x2, w3 = int(obj.x[0]), int(obj.x[1]), int(obj.x[2]), int(obj.x[3]) & 0xFFFFFFFF
                h.c_log.append(("14944a0", x0, h.read_c(x1, 16), x2, w3))
        return fn

    h.register_stub(rtti_stub, mk_rtti(True), mk_rtti(False), is_main_fn=False)
    h.register_stub(0x014ac7b0, mk_14ac7b0(True), mk_14ac7b0(False))
    h.register_stub(0x014a8880, mk_14a8880(True), mk_14a8880(False))
    h.register_stub(0x014ac570, mk_14ac570(True), mk_14ac570(False))
    h.register_stub(0x0177abe0, mk_177abe0(True), mk_177abe0(False))
    h.register_stub(0x0149aab0, mk_149aab0(True), mk_149aab0(False))
    h.register_stub(0x01494390, mk_1494390(True), mk_1494390(False))
    h.register_stub(0x014a4340, mk_14a4340(True), mk_14a4340(False))
    h.register_stub(0x014944a0, mk_14944a0(True), mk_14944a0(False))

    bs_a_va  = struct.unpack("<Q", h.read_c(0x042e22e8, 8))[0]
    guard_va = struct.unpack("<Q", h.read_c(0x042d24a8, 8))[0]
    rtti_dst = struct.unpack("<Q", h.read_c(0x042d24b0, 8))[0]
    g780_slot = struct.unpack("<Q", h.read_c(0x042d0780, 8))[0]

    self_va = HEAP_BASE + 0x10000
    x20_va  = HEAP_BASE + 0x01000
    vtbl_va = HEAP_BASE + 0x01200
    g780_va = HEAP_BASE + 0x01400
    qbuf_va = HEAP_BASE + 0x02000

    for tc in range(n_cases):
        h.zero_both(HEAP_BASE + 0x1000, 0x3000)
        h.zero_both(self_va, 0x1400)
        h.zero_both(self_va + 0x38cb0, 0x30)
        # Clear bitset_a (0x900 * 4 = 0x2400 bytes)
        h.write_both(bs_a_va, b"\x00" * 0x2400, save_if_main=True)

        state["pop_uc"] = 0
        state["pop_c"]  = 0
        state["guard_acq"] = 0 if tc % 7 == 0 else 1
        state["rtti_ret"]  = 0 if tc == 2 else 1
        state["a4340_ret"] = 0 if tc % 4 == 0 else 1

        if tc == 0:
            state["abe0_ret"] = float("nan")
        elif tc == 1:
            state["abe0_ret"] = 2.0
        elif tc == 3:
            state["abe0_ret"] = -0.0
        elif tc == 4:
            state["abe0_ret"] = 6.0
        else:
            state["abe0_ret"] = rand_f32(rng, 8.0)

        h.write_u8_both(guard_va, 0 if tc % 5 == 0 else 1, save_if_main=True)
        h.write_u64_both(rtti_dst, 0x12345678, save_if_main=True)
        h.write_u64_both(g780_slot, g780_va, save_if_main=True)
        h.write_u64_both(g780_va + 0x70, HEAP_BASE + 0x550)
        h.write_u64_both(vtbl_va + 0x10, rtti_stub)
        h.write_u64_both(x20_va, vtbl_va)

        h.write_u32_both(self_va + 0x174, 0 if tc % 2 == 0 else 1)
        if tc % 2 == 0:
            # Sprinkle a few bits in bitset_a across 0..0x8ff
            for _ in range(rng.randint(0, 4)):
                wi = rng.randint(0, 0x8ff)
                h.write_u32_both(bs_a_va + wi * 4, 1 << rng.randint(0, 31))

        h.write_u64_both(self_va + 0x60, 0 if tc == 5 else x20_va)
        h.write_u32_both(self_va + 0x230, rng.randint(0, 50))

        n_ent = rng.randint(0, 8)
        x24 = self_va + 0x38cb8
        h.write_u64_both(x24 + 0x00, qbuf_va)
        h.write_u32_both(x24 + 0x08, 4)
        h.write_u32_both(x24 + 0x0c, rng.randint(0, 3))
        h.write_u32_both(x24 + 0x10, rng.randint(0, 3))
        h.write_u32_both(x24 + 0x18, n_ent)

        coords = [(rng.randint(0, 2), rng.randint(0, 2)) for _ in range(n_ent)]
        for i in range(n_ent):
            ent = self_va + i * 0xe8
            h.write_u32_both(ent + 0x33c, 4 if rng.random() < 0.2 else rng.randint(0, 3))
            h.write_both(ent + 0x2f0, struct.pack("<ii", coords[i][0], coords[i][1]))
            flg = rng.choice([0, 0x80, 0x10000, 0x10080, 0x80000000, 0x00200000, 0x4, 0x100, 0x40000000])
            h.write_u64_both(ent + 0x348, flg)
            h.write_u8_both(ent + 0x357, 0x80 if rng.random() < 0.2 else 0x00)

        seed = tc
        state["aab0_fn"]  = lambda addr, s=seed: ((addr >> 3) + s) & 1
        state["a8880_fn"] = lambda raw, w1, s=seed: (raw[8] + raw[12] + w1 + s) % 3

        h.run_both(
            0x01493dc0,
            regs={0: self_va},
            mem_regions=[(self_va, 0x1200), (x24, 0x20), (qbuf_va, 0x60), (rtti_dst, 8)],
            check_logs=True,
        )
    print(f"  [PASS] 0x01493dc0 (field visibility & dirty-bitset manager): {n_cases}/{n_cases} 0-ULP exact")


# ============================================================================
# 8. Test 0x028d7d70 (Ptcl Emitter CalcEmitter - 633 insns, 208 FP/SIMD)
# ============================================================================

def test_028d7d70(h: Harness, n_cases: int = 128):
    rng = random.Random(0x28d7d70)
    h.clear_stubs()

    def mk_log(name, reg_spec, is_uc, ret_val=None):
        def fn(obj):
            vals = []
            for r in reg_spec:
                if r == "x0": vals.append(obj.reg_read(UC_ARM64_REG_X0) if is_uc else int(obj.x[0]))
                elif r == "x1": vals.append(obj.reg_read(UC_ARM64_REG_X1) if is_uc else int(obj.x[1]))
                elif r == "x2": vals.append(obj.reg_read(UC_ARM64_REG_X2) if is_uc else int(obj.x[2]))
                elif r == "x3": vals.append(obj.reg_read(UC_ARM64_REG_X3) if is_uc else int(obj.x[3]))
                elif r == "x4": vals.append(obj.reg_read(UC_ARM64_REG_X4) if is_uc else int(obj.x[4]))
                elif r == "x5": vals.append(obj.reg_read(UC_ARM64_REG_X5) if is_uc else int(obj.x[5]))
                elif r == "w1": vals.append((obj.reg_read(UC_ARM64_REG_X1) if is_uc else int(obj.x[1])) & 0xFFFFFFFF)
                elif r == "w3": vals.append((obj.reg_read(UC_ARM64_REG_X3) if is_uc else int(obj.x[3])) & 0xFFFFFFFF)
                elif r == "s0": vals.append((obj.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF) if is_uc else cpu_get_v32(obj, 0))
                elif r == "s1": vals.append((obj.reg_read(UC_ARM64_REG_V1) & 0xFFFFFFFF) if is_uc else cpu_get_v32(obj, 1))
                elif r == "sp0_9":
                    p = obj.reg_read(UC_ARM64_REG_X0) if is_uc else int(obj.x[0])
                    vals.append(bytes(obj.mem_read(p, 9)) if is_uc else h.read_c(p, 9))
            (h.uc_log if is_uc else h.c_log).append((name,) + tuple(vals))
            if ret_val is not None:
                v = ret_val()
                if is_uc: obj.reg_write(UC_ARM64_REG_X0, v)
                else:     obj.x[0] = v
        return fn

    state = {"ret_e9750": 5, "ret_eccf0": 7}
    h.register_stub(0x028cd840, mk_log("cd840", ["sp0_9"], True), mk_log("cd840", ["sp0_9"], False))
    h.register_stub(0x028ddd90, mk_log("ddd90", ["x0", "x1", "x2", "s0"], True), mk_log("ddd90", ["x0", "x1", "x2", "s0"], False))
    h.register_stub(0x028d7a50, mk_log("d7a50", ["x1"], True), mk_log("d7a50", ["x1"], False))
    h.register_stub(0x028db460, mk_log("db460", ["x0", "x1", "x2", "w3", "x4"], True), mk_log("db460", ["x0", "x1", "x2", "w3", "x4"], False))
    h.register_stub(0x028d75e0, mk_log("d75e0", ["x0", "x1", "x2", "x3", "x4", "x5", "s0"], True), mk_log("d75e0", ["x0", "x1", "x2", "x3", "x4", "x5", "s0"], False))
    h.register_stub(0x028d8760, mk_log("d8760", ["x0", "x1"], True), mk_log("d8760", ["x0", "x1"], False))
    h.register_stub(0x028cd990, mk_log("cd990", ["x0"], True), mk_log("cd990", ["x0"], False))
    h.register_stub(0x028d92f0, mk_log("d92f0", ["x1", "s0", "s1"], True), mk_log("d92f0", ["x1", "s0", "s1"], False))
    h.register_stub(0x028d0930, mk_log("d0930", ["x0", "w1"], True), mk_log("d0930", ["x0", "w1"], False))
    h.register_stub(0x028e9750, mk_log("e9750", ["x0"], True, lambda: state["ret_e9750"]), mk_log("e9750", ["x0"], False, lambda: state["ret_e9750"]))
    h.register_stub(0x028eccf0, mk_log("eccf0", ["x0"], True, lambda: state["ret_eccf0"]), mk_log("eccf0", ["x0"], False, lambda: state["ret_eccf0"]))

    sys_va  = HEAP_BASE + 0x1000
    em_va   = HEAP_BASE + 0x2000   # size ~0xa00
    x26_va  = HEAP_BASE + 0x3000   # size ~0xa00
    x25_va  = HEAP_BASE + 0x4000   # size ~0x400
    res_va  = HEAP_BASE + 0x5000   # size ~0x500
    p10_va  = HEAP_BASE + 0x6000   # size ~0xa00
    d4d0_va = HEAP_BASE + 0x7000
    d4d0_p  = HEAP_BASE + 0x7010
    b0_va   = HEAP_BASE + 0x7200
    b8_va   = HEAP_BASE + 0x7800
    sub_va  = HEAP_BASE + 0x9000
    anim_va = HEAP_BASE + 0x9800

    for tc in range(n_cases):
        h.zero_both(sys_va, 0x9000)

        h.write_u64_both(d4d0_va, d4d0_p)
        h.write_u32_both(d4d0_p, rng.choice([1, 2, 3, 4]))

        h.write_u64_both(em_va + 0x78, x25_va)
        h.write_u64_both(em_va + 0x98, HEAP_BASE + 0x500)
        h.write_u64_both(em_va + 0xa0, x26_va)
        h.write_u64_both(em_va + 0xb0, b0_va)
        h.write_u64_both(em_va + 0xb8, b8_va)
        h.write_u64_both(em_va + 0x240, res_va)
        h.write_u64_both(em_va + 0x4d0, d4d0_va)
        h.write_u64_both(res_va + 0x10, p10_va)

        h.write_u8_both(em_va + 0, rng.choice([0, 1]))
        h.write_u8_both(em_va + 1, rng.choice([0, 1]))
        h.write_u8_both(em_va + 3, rng.choice([0, 1]))
        h.write_u8_both(em_va + 5, rng.choice([0, 1]))
        h.write_u8_both(em_va + 7, 1 if tc == 0 else 0)
        h.write_u8_both(em_va + 9, rng.choice([0, 1]))
        h.write_u8_both(em_va + 10, rng.choice([0, 1]))
        h.write_u8_both(em_va + 0x68c, rng.choice([0, 1]))

        n_ptcl = rng.randint(0, 4)
        h.write_u32_both(em_va + 0x28, n_ptcl)
        h.write_u32_both(em_va + 0x2c, rng.randint(0, 3))
        h.write_u32_both(em_va + 0x30, rng.randint(0, 5))
        h.write_u32_both(em_va + 0x9a0, rng.randint(0, 5))

        # Frame / dt / fade edge cases
        if tc == 1:
            cur_f, dt = 0.0, 1.0
        elif tc == 2:
            cur_f, dt = -0.0, -0.0
        elif tc == 3:
            cur_f, dt = float("nan"), 1.0
        elif tc == 4:
            cur_f, dt = 5.0, float("nan")
        else:
            cur_f = rng.choice([0.0, 1.0, 5.5, 25.0, 100.0]) if tc % 4 == 0 else rand_f32(rng, 50.0)
            dt    = rand_f32(rng, 2.0)

        h.write_f32_both(em_va + 0x44, cur_f)
        h.write_f32_both(em_va + 0x4c, rand_f32(rng, 5.0))
        h.write_f32_both(em_va + 0x5c, rand_f32(rng, 2.0))
        h.write_f32_both(em_va + 0x64, rand_f32(rng, 10.0))
        h.write_f32_both(em_va + 0x6c, rng.choice([0.0, 0.5, 1.0, float("nan")]) if tc % 7 == 0 else rng.uniform(0.0, 1.0))
        h.write_f32_both(em_va + 0x70, rng.choice([0.0, 0.5, 1.0, float("nan")]) if tc % 7 == 0 else rng.uniform(0.0, 1.2))
        h.write_u32_both(em_va + 0xac, rng.getrandbits(32))
        h.write_f32_both(em_va + 0x5f4, rand_f32(rng, 20.0))
        h.write_f32_both(em_va + 0x6cc, rand_f32(rng, 5.0))
        h.write_f32_both(em_va + 0x6fc, rand_f32(rng, 5.0))
        for off in (0x720, 0x724, 0x728):
            h.write_f32_both(em_va + off, rand_f32(rng, 5.0))

        # 3x4 matrix + pos + prev_pos (test singular det==0, NaN, normal!)
        if tc == 5:
            # Singular matrix (det == 0.0)
            mvals = [1.0, 2.0, 3.0, 0.0,  2.0, 4.0, 6.0, 0.0,  0.0, 0.0, 0.0, 0.0]
        elif tc == 6:
            # NaN in matrix
            mvals = [float("nan"), 1.0, 0.0, 0.0,  0.0, 1.0, 0.0, 0.0,  0.0, 0.0, 1.0, 0.0]
        elif tc == 7:
            # Tiny near-subnormal determinant (tests frecpe subnormal path!)
            mvals = [1e-12, 0.0, 0.0, 0.0,  0.0, 1e-12, 0.0, 0.0,  0.0, 0.0, 1e-12, 0.0]
        elif tc == 8:
            # Huge determinant (tests frecpe near-inf/underflow path!)
            mvals = [1e12, 0.0, 0.0, 0.0,  0.0, 1e12, 0.0, 0.0,  0.0, 0.0, 1e12, 0.0]
        else:
            mvals = [rand_f32(rng, 3.0) for _ in range(12)]
        h.write_both(em_va + 0x3d0, struct.pack("<12f", *mvals))
        h.write_both(em_va + 0x400, struct.pack("<4f", *[rand_f32(rng, 10.0) for _ in range(4)]))
        h.write_both(em_va + 0x450, struct.pack("<4f", *[rand_f32(rng, 10.0) for _ in range(4)]))

        # Ring buffer
        cap = rng.randint(2, 6)
        h.write_u32_both(em_va + 0x230, cap)
        w9 = rng.randint(0, cap - 1)
        w8 = rng.randint(0, cap - 1)
        h.write_u32_both(em_va + 0x234, w9)
        h.write_u32_both(em_va + 0x238, w8)
        for bi in range(cap):
            h.write_u32_both(b0_va + bi * 0x20 + 0, rng.choice([0, 1]))
            h.write_f32_both(b0_va + bi * 0x20 + 8, rand_f32(rng, 10.0))
            h.write_f32_both(b0_va + bi * 0x20 + 12, rand_f32(rng, 5.0))
        for pi in range(n_ptcl):
            h.write_f32_both(b8_va + pi * 0x158 + 0x80, rand_f32(rng, 5.0))

        # 4 buffer slots
        for s_off in (0x880, 0x8c8, 0x910, 0x958):
            h.write_u8_both(em_va + s_off + 0x3c, rng.choice([0, 1]))

        # x26 config
        h.write_u8_both(x26_va + 0x792, rng.choice([0, 1, 2]))
        h.write_u8_both(x26_va + 0x798, rng.choice([0, 1]))
        h.write_u32_both(x26_va + 0x7a8, rng.choice([0, 1, 5, 20]))
        h.write_u32_both(x26_va + 0x7ac, rng.choice([0, 1, 5, 20]))
        h.write_u8_both(x26_va + 0x82c, rng.choice([0, 1]))
        h.write_u8_both(x26_va + 0x838, rng.choice([0, 1]))
        h.write_u32_both(x26_va + 0x83c, rng.randint(0, 10))
        h.write_u32_both(x26_va + 0x840, rng.randint(0, 100))
        h.write_u32_both(x26_va + 0x844, rng.randint(0, 10))
        h.write_f32_both(x26_va + 0x848, rand_f32(rng, 5.0))
        h.write_u32_both(x26_va + 0x84c, rng.randint(0, 100))
        h.write_u8_both(x26_va + 0x880, rng.choice([0, 2, 5, 6, 13, 14]))
        h.write_u32_both(x26_va + 0x8bc, rng.choice([0, 1]))
        h.write_u8_both(x26_va + 0x8f0, rng.choice([0, 1]))

        # x25 config
        h.write_u8_both(x25_va + 0x1e, rng.choice([0, 1]))
        for off in (0xf0, 0xf4, 0xf8, 0x1f8):
            h.write_f32_both(x25_va + off, rand_f32(rng, 3.0))
        n_sub = rng.randint(0, 3)
        h.write_u64_both(x25_va + 0x260, sub_va)
        h.write_u32_both(x25_va + 0x26c, n_sub)
        h.write_u32_both(x25_va + 0x270, rng.choice([-1, 0, 5, 20]) & 0xFFFFFFFF)
        h.write_u32_both(x25_va + 0x278, rng.randint(0, 10))
        for si in range(n_sub):
            h.write_f32_both(sub_va + si * 0x60 + 0x58, rand_f32(rng, 4.0))

        # res240 & p10
        h.write_u8_both(res_va + 1, rng.choice([0, 1]))
        h.write_u32_both(res_va + 0x88, rng.choice([0, 1]))
        h.write_u32_both(res_va + 0x340, rng.choice([0, 1, 2, 3, 4]))
        h.write_u64_both(res_va + 0x348, rng.choice([0, HEAP_BASE + 0x444]))
        h.write_u32_both(res_va + 0x420, rng.randint(0, 15))
        for k in range(14):
            if rng.random() < 0.3:
                ap = anim_va + k * 8
                h.write_u64_both(res_va + 0x298 + k * 8, ap)
                h.write_u8_both(ap, rng.choice([0, 1]))
                h.write_u8_both(ap + 1, rng.choice([0, 1]))
            h.write_u8_both(em_va + 0x738 + k, rng.choice([0, 1]))

        h.write_u8_both(p10_va + 0x799, rng.choice([0, 1]))
        h.write_u8_both(p10_va + 0x79a, rng.choice([0, 1]))
        h.write_u8_both(p10_va + 0x79b, rng.choice([0, 1]))
        h.write_u8_both(p10_va + 0x79c, rng.choice([0, 1]))
        for off in (0x8b0, 0x8b4, 0x8b8, 0x9a4):
            h.write_f32_both(p10_va + off, rand_f32(rng, 3.0))

        w2 = rng.choice([0, 1, 2, 3])
        w3 = rng.choice([0, 1])
        w4 = rng.choice([0, 1])
        w5 = rng.choice([0, 1])

        h.run_both(
            0x028d7d70,
            regs={0: sys_va, 1: em_va, 2: w2, 3: w3, 4: w4, 5: w5},
            fregs={0: f32_bits(dt)},
            check_x0=True,
            mem_regions=[(em_va, 0x9b0), (b8_va, max(n_ptcl * 0x158, 0x10))],
            check_logs=True,
        )
    print(f"  [PASS] 0x028d7d70 (Ptcl CalcEmitter + NEON 3x3 inverse): {n_cases}/{n_cases} 0-ULP exact")


def main():
    main_nso = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_MAIN_NSO
    if not main_nso.exists():
        print(f"ERROR: main NSO not found at {main_nso}")
        sys.exit(1)

    with tempfile.TemporaryDirectory(prefix="hle_t7_test_") as td:
        lib = compile_host_lib(Path(td))
        n_entries = lib.test_entry_count()
        pcs = [lib.test_entry_pc(i) for i in range(n_entries)]
        print(f"Loaded Tier-7 HLE table: {n_entries} entries: {[hex(p) for p in pcs]}")
        assert n_entries == 8, f"Expected 8 Tier-7 entries, got {n_entries}"

        h = Harness(main_nso, lib)
        test_015685d0(h, 128)
        test_020bf820(h, 128)
        test_017610f0(h, 128)
        test_02af9640(h, 128)
        test_02b52cd0(h, 128)
        test_02b52790(h, 128)
        test_01493dc0(h, 128)
        test_028d7d70(h, 128)
        print(f"\nALL 8 TIER-7 HLE FUNCTIONS PASSED ({8 * 128} / {8 * 128} tests, 0-ULP BIT-EXACT)!")


if __name__ == "__main__":
    main()
