#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C bit-exact differential test suite for runtime/hle/game_hot_hle.c.

Compiles runtime/hle/game_hot_hle.c on the host (using the real runtime/include/cpu.h and
guest_mem.h) and runs Unicorn UC_ARCH_ARM64 directly on the actual ACNH v1.0.0 `exefs/main`
NSO bytes across 120+ randomized + targeted edge-case inputs for EVERY Tier-1 HLE function.
"""
import ctypes
import math
import os
import random
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_PROT_ALL
from unicorn.arm64_const import (
    UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
    UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
    UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
    UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
    UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
    UC_ARM64_REG_SP, UC_ARM64_REG_V0, UC_ARM64_REG_V1, UC_ARM64_REG_V2,
    UC_ARM64_REG_V3, UC_ARM64_REG_V4, UC_ARM64_REG_V5, UC_ARM64_REG_V6,
    UC_ARM64_REG_V7, UC_ARM64_REG_CPACR_EL1,
)

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "recomp"))
from nso import Nso, R_AARCH64_RELATIVE

DEFAULT_MAIN_NSO = Path(
    "../game/decrypted/"
    "bd68bf29c8500e9c88ca844e1a6f77e8/0/main"
)

MAIN_BASE   = 0x01000000
RET_LR      = 0x00800000
STUB_BASE   = 0x00810000
STACK_BASE  = 0x06300000
STACK_SIZE  = 0x00020000
HEAP_BASE   = 0x06400000
HEAP_SIZE   = 0x00100000  # 1 MiB scratch heap for test fixtures
ARENA_SIZE  = 0x06600000  # Covers 0x00000000 .. 0x06600000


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
        ("_pad_v", ctypes.c_uint64),  # V128 is 16-byte aligned in cpu.h (344 -> 352)
        ("v", V128 * 32),
    ]


GUEST_CALL_CB = ctypes.CFUNCTYPE(None, ctypes.POINTER(Cpu), ctypes.c_uint64)

HARNESS_C = r"""
#include <stdint.h>
#include <stddef.h>
#include "cpu.h"
#include "guest_mem.h"
#include "game_hot_hle.h"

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

uint32_t test_entry_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_entries(&n);
    return n;
}

uint32_t test_entry_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle.c"),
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


def ulp_diff_f32(a_bits: int, b_bits: int) -> int:
    a_f = bits_f32(a_bits)
    b_f = bits_f32(b_bits)
    if math.isnan(a_f) and math.isnan(b_f):
        return 0
    if a_bits == b_bits:
        return 0
    # Signed magnitude -> lexicographical order
    def to_ord(u):
        return (u - 0x80000000) if (u & 0x80000000) == 0 else (0x80000000 - u)
    # Wait: canonical IEEE-754 ordered integer:
    def ieee_ord(u):
        if u & 0x80000000:
            return -(u & 0x7FFFFFFF)
        return u
    return abs(ieee_ord(a_bits) - ieee_ord(b_bits))


class Harness:
    def __init__(self, nso_path: Path, lib: ctypes.CDLL):
        self.lib = lib
        self.nso = Nso(str(nso_path))
        img = bytearray(self.nso.image)
        # Apply all R_AARCH64_RELATIVE relocations (matching loader.c)
        for r_off, r_typ, _sym, r_add in self.nso.relocs:
            if r_typ == R_AARCH64_RELATIVE:
                struct.pack_into("<Q", img, r_off, (MAIN_BASE + r_add) & 0xFFFFFFFFFFFFFFFF)
        # Align image size up to 4 KiB
        img_sz = (len(img) + 0xFFF) & ~0xFFF
        if len(img) < img_sz:
            img.extend(b"\x00" * (img_sz - len(img)))
        self.main_img_clean = bytes(img)
        self.main_img_size = img_sz

        # Allocate host flat memory buffer (0 .. ARENA_SIZE)
        self.host_mem = (ctypes.c_uint8 * ARENA_SIZE)()
        self.host_mem_ptr = ctypes.addressof(self.host_mem)
        ctypes.memmove(self.host_mem_ptr + MAIN_BASE, self.main_img_clean, self.main_img_size)

        # Initialize Unicorn ARM64
        self.mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        # Enable FP/AdvSIMD (CPACR_EL1.FPEN = 0b11)
        self.mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.mu.mem_map(RET_LR, 0x1000, UC_PROT_ALL)
        self.mu.mem_map(STUB_BASE, 0x10000, UC_PROT_ALL)
        self.mu.mem_map(MAIN_BASE, self.main_img_size, UC_PROT_ALL)
        self.mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.mu.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        self.mu.mem_write(MAIN_BASE, self.main_img_clean)

        # Install sqrtf stub for PLT slot 0x042ce880: fsqrt s0, s0; ret
        self.sqrtf_stub_va = STUB_BASE
        sqrtf_code = struct.pack("<II", 0x1E21C000, 0xD65F03C0)
        self.mu.mem_write(self.sqrtf_stub_va, sqrtf_code)
        self.write_u64(0x042ce880, self.sqrtf_stub_va)

        # Keep callback alive
        self._cb_handler = None
        self._c_cb = GUEST_CALL_CB(self._dispatch_guest_call)
        self.lib.test_set_guest_callback(self._c_cb)

    def _dispatch_guest_call(self, cpu_ptr, addr):
        if self._cb_handler is not None:
            self._cb_handler(cpu_ptr.contents, addr)
        else:
            raise RuntimeError(f"Unexpected guest_call(0x{addr:08x}) with no handler!")

    def write_bytes(self, va: int, data: bytes):
        ctypes.memmove(self.host_mem_ptr + va, data, len(data))
        self.mu.mem_write(va, data)

    def read_host(self, va: int, size: int) -> bytes:
        return ctypes.string_at(self.host_mem_ptr + va, size)

    def read_uc(self, va: int, size: int) -> bytes:
        return bytes(self.mu.mem_read(va, size))

    def write_u8(self, va: int, v: int):
        self.write_bytes(va, struct.pack("<B", v & 0xFF))

    def write_u16(self, va: int, v: int):
        self.write_bytes(va, struct.pack("<H", v & 0xFFFF))

    def write_i16(self, va: int, v: int):
        self.write_bytes(va, struct.pack("<h", v))

    def write_u32(self, va: int, v: int):
        self.write_bytes(va, struct.pack("<I", v & 0xFFFFFFFF))

    def write_i32(self, va: int, v: int):
        self.write_bytes(va, struct.pack("<i", v))

    def write_u64(self, va: int, v: int):
        self.write_bytes(va, struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF))

    def write_f32(self, va: int, f: float):
        self.write_bytes(va, struct.pack("<f", f))

    def reset_heap(self, size: int = 0x20000):
        zeros = b"\x00" * size
        self.write_bytes(HEAP_BASE, zeros)

    def run_both(self, pc: int, x_regs=None, v_regs=None, heap_check_len=0x10000,
                 check_x0=False, check_v0=False, data_check_ranges=None,
                 ignore_heap_ranges=None):
        """Run both Unicorn ARM64 and host C HLE from identical state; assert bit-exactness."""
        x_regs = x_regs or {}
        v_regs = v_regs or {}
        data_check_ranges = data_check_ranges or []
        ignore_heap_ranges = ignore_heap_ranges or []

        # Zero stack in both so uninitialized stack temps are deterministic
        stack_sp = STACK_BASE + STACK_SIZE - 0x1000
        self.mu.mem_write(STACK_BASE + STACK_SIZE - 0x2000, b"\x00" * 0x2000)

        # Snapshot initial heap + extra data ranges to restore before host C run
        init_heap = self.read_host(HEAP_BASE, heap_check_len)
        init_data = [(va, sz, self.read_host(va, sz)) for va, sz in data_check_ranges]

        # Set up Unicorn registers
        uc_x_ids = [
            UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
            UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
        ]
        uc_v_ids = [
            UC_ARM64_REG_V0, UC_ARM64_REG_V1, UC_ARM64_REG_V2, UC_ARM64_REG_V3,
            UC_ARM64_REG_V4, UC_ARM64_REG_V5, UC_ARM64_REG_V6, UC_ARM64_REG_V7,
        ]
        for i, rid in enumerate(uc_x_ids):
            self.mu.reg_write(rid, x_regs.get(i, 0) & 0xFFFFFFFFFFFFFFFF)
        for i, rid in enumerate(uc_v_ids):
            self.mu.reg_write(rid, v_regs.get(i, 0))
        # Callee-saved sentinels
        sentinels = {
            UC_ARM64_REG_X19: 0x1111222233334419,
            UC_ARM64_REG_X20: 0x1111222233334420,
            UC_ARM64_REG_X21: 0x1111222233334421,
            UC_ARM64_REG_X22: 0x1111222233334422,
            UC_ARM64_REG_X23: 0x1111222233334423,
            UC_ARM64_REG_X24: 0x1111222233334424,
            UC_ARM64_REG_X25: 0x1111222233334425,
            UC_ARM64_REG_X26: 0x1111222233334426,
            UC_ARM64_REG_X27: 0x1111222233334427,
            UC_ARM64_REG_X28: 0x1111222233334428,
            UC_ARM64_REG_X29: 0x1111222233334429,
            UC_ARM64_REG_X30: RET_LR,
            UC_ARM64_REG_SP: stack_sp,
        }
        for rid, val in sentinels.items():
            self.mu.reg_write(rid, val)

        # Execute Unicorn ARM64
        self.mu.emu_start(pc, RET_LR, timeout=5_000_000)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_v0 = self.mu.reg_read(UC_ARM64_REG_V0)
        uc_heap = self.read_uc(HEAP_BASE, heap_check_len)
        uc_data = [(va, sz, self.read_uc(va, sz)) for va, sz in data_check_ranges]

        # Prepare host C Cpu struct with identical initial memory
        ctypes.memmove(self.host_mem_ptr + HEAP_BASE, init_heap, heap_check_len)
        for va, sz, raw in init_data:
            ctypes.memmove(self.host_mem_ptr + va, raw, sz)

        cpu = Cpu()
        cpu.mem = self.host_mem_ptr
        cpu.sp = stack_sp
        cpu.x[30] = RET_LR
        for i in range(8):
            cpu.x[i] = x_regs.get(i, 0) & 0xFFFFFFFFFFFFFFFF
        for i in range(8):
            val128 = v_regs.get(i, 0)
            raw16 = int(val128).to_bytes(16, "little")
            for b_i in range(16):
                cpu.v[i].b[b_i] = raw16[b_i]
        for idx in range(19, 30):
            cpu.x[idx] = 0x1111222233334400 + idx

        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"HLE 0x{pc:08x} not found in table!"

        c_x0 = cpu.x[0]
        c_v0 = int.from_bytes(bytes(cpu.v[0].b), "little")
        c_heap = self.read_host(HEAP_BASE, heap_check_len)
        c_data = [(va, sz, self.read_host(va, sz)) for va, sz in data_check_ranges]

        # Restore Unicorn memory for next test
        self.mu.mem_write(HEAP_BASE, init_heap)
        for va, sz, raw in init_data:
            self.mu.mem_write(va, raw)

        # Verify callee-saved preserved
        assert cpu.sp == stack_sp, f"0x{pc:08x}: sp clobbered"
        for idx in range(19, 30):
            assert cpu.x[idx] == 0x1111222233334400 + idx, f"0x{pc:08x}: x{idx} clobbered"

        if check_x0:
            if c_x0 != uc_x0:
                raise AssertionError(f"0x{pc:08x} x0 mismatch: C=0x{c_x0:016x} vs UC=0x{uc_x0:016x}")
        if check_v0:
            if c_v0 != uc_v0:
                raise AssertionError(f"0x{pc:08x} v0 mismatch: C=0x{c_v0:032x} vs UC=0x{uc_v0:032x}")

        if ignore_heap_ranges:
            uc_ba = bytearray(uc_heap)
            c_ba = bytearray(c_heap)
            for s_va, e_va in ignore_heap_ranges:
                s_off = max(0, s_va - HEAP_BASE)
                e_off = min(heap_check_len, e_va - HEAP_BASE)
                uc_ba[s_off:e_off] = b"\x00" * (e_off - s_off)
                c_ba[s_off:e_off] = b"\x00" * (e_off - s_off)
            uc_cmp, c_cmp = bytes(uc_ba), bytes(c_ba)
        else:
            uc_cmp, c_cmp = uc_heap, c_heap

        if c_cmp != uc_cmp:
            # Find first differing offset
            for off in range(heap_check_len):
                if c_cmp[off] != uc_cmp[off]:
                    va = HEAP_BASE + off
                    a4 = off & ~3
                    c_u32 = struct.unpack_from("<I", c_cmp, a4)[0]
                    u_u32 = struct.unpack_from("<I", uc_cmp, a4)[0]
                    ulp = ulp_diff_f32(c_u32, u_u32)
                    raise AssertionError(
                        f"0x{pc:08x} heap mismatch at 0x{va:08x} (off +0x{off:x}): "
                        f"C=0x{c_u32:08x} ({bits_f32(c_u32)!r}) vs "
                        f"UC=0x{u_u32:08x} ({bits_f32(u_u32)!r}), ULP={ulp}"
                    )

        for (va, sz, c_raw), (_, _, u_raw) in zip(c_data, uc_data):
            if c_raw != u_raw:
                raise AssertionError(f"0x{pc:08x} data mismatch at 0x{va:08x} (size {sz})")


def rand_f32(rng: random.Random, scale: float = 10.0) -> float:
    r = rng.random()
    if r < 0.05:
        return rng.choice([0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 1e-6, -1e-6, 1e-12, 1e4, -1e4])
    return rng.uniform(-scale, scale)


def rand_quat(rng: random.Random):
    r = rng.random()
    if r < 0.08:
        return (0.0, 0.0, 0.0, 0.0)  # degenerate zero quaternion (tests eps branch!)
    if r < 0.14:
        return (1e-5, -1e-5, 1e-5, 1e-5)  # tiny near-eps quaternion
    if r < 0.20:
        return (0.0, 0.0, 0.0, 1.0)
    q = [rng.uniform(-2.0, 2.0) for _ in range(4)]
    if rng.random() < 0.7:
        n = math.sqrt(sum(x * x for x in q)) or 1.0
        q = [x / n for x in q]
    return tuple(q)


def run_all_tests(main_nso: Path):
    rng = random.Random(0xAC40_2026)
    results = []

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        h = Harness(main_nso, lib)
        print(f"Compiled game_hot_hle.c cleanly ({lib.test_entry_count()} entries in table).")

        def record(pc, name, count):
            results.append((pc, name, count, 0))
            print(f"  [PASS] 0x{pc:08x} ({name:24s}): {count:4d} cases, 100% bit-exact (max ULP = 0)")

        # =====================================================================
        # 1. 0x02ad53c0 (Cluster 1)
        # =====================================================================
        n = 150
        for i in range(n):
            h.reset_heap(0x4000)
            base = HEAP_BASE + 0x1000
            if i == 0:
                w1, w2, x3, w4 = 0, 0, 0xDEADBEEFCAFEBABE, 0x1
            elif i == 1:
                w1, w2, x3, w4 = -1, -2, 0, 0xFFFFFFFF
            elif i == 2:
                w1, w2, x3, w4 = 2, 15, 0x0123456789ABCDEF, 0
            else:
                w1 = rng.randint(-1, 3)
                w2 = rng.randint(-8, 16)
                x3 = rng.getrandbits(64)
                w4 = rng.getrandbits(32)
            h.write_u32(base + 0x14e4, rng.getrandbits(32))
            h.write_u32(base + 0x14ec, rng.getrandbits(32))
            h.run_both(0x02ad53c0, x_regs={0: base, 1: w1 & 0xFFFFFFFF, 2: w2 & 0xFFFFFFFF, 3: x3, 4: w4},
                       heap_check_len=0x4000)
        record(0x02ad53c0, "slot_set_dirty_mask", n)

        # =====================================================================
        # 2A. 0x0171d710 (Cluster 2)
        # =====================================================================
        singleton_slot = struct.unpack_from("<Q", h.read_host(0x042d0780, 8))[0]
        n = 120
        for i in range(n):
            h.reset_heap(0x2000)
            if i % 5 == 0:
                h.write_u64(singleton_slot, 0)
            elif i % 5 == 1:
                p0 = HEAP_BASE + 0x100
                h.write_u64(singleton_slot, p0)
                h.write_u64(p0 + 0x50, 0)
            elif i % 5 == 2:
                p0, p1 = HEAP_BASE + 0x100, HEAP_BASE + 0x200
                h.write_u64(singleton_slot, p0)
                h.write_u64(p0 + 0x50, p1)
                h.write_u64(p1 + 0x118, 0)
            else:
                p0, p1, p2 = HEAP_BASE + 0x100, HEAP_BASE + 0x200, HEAP_BASE + 0x800
                h.write_u64(singleton_slot, p0)
                h.write_u64(p0 + 0x50, p1)
                h.write_u64(p1 + 0x118, p2)
                flag = 0 if (i % 2 == 0) else rng.randint(1, 255)
                h.write_u8(p2 + 0xe0b, flag)
            h.run_both(0x0171d710, check_x0=True, heap_check_len=0x2000)
        record(0x0171d710, "field_singleton_flag", n)

        # =====================================================================
        # 2B. 0x015680b0 (Cluster 2)
        # =====================================================================
        edge_ints = [
            0, 1, -1, 2, -2, 3, -3, 4, -4, 7, -7, 100, -100, 101, -101,
            (1 << 24) - 1, -(1 << 24) + 1, (1 << 24) + 1, -(1 << 24) - 1,
            0x7FFFFFFF, -0x7FFFFFFF, -0x80000000, 0x7FFFFF80, -0x7FFFFF80,
        ]
        n = 150
        for i in range(n):
            h.reset_heap(0x200)
            out_p = HEAP_BASE + 0x40
            in_p = HEAP_BASE + 0x80 if (i % 10 != 0) else out_p  # test aliasing!
            if i < len(edge_ints):
                a = edge_ints[i]
                b = edge_ints[(i * 7 + 3) % len(edge_ints)]
            else:
                a = rng.randint(-0x80000000, 0x7FFFFFFF)
                b = rng.randint(-0x80000000, 0x7FFFFFFF)
            h.write_i32(in_p + 8, a)
            h.write_i32(in_p + 12, b)
            h.run_both(0x015680b0, x_regs={0: out_p, 1: in_p}, heap_check_len=0x200)
        record(0x015680b0, "field_half_floor_ctor", n)

        # =====================================================================
        # 2C. 0x01713e20 (Cluster 2)
        # =====================================================================
        n = 160
        for i in range(n):
            h.reset_heap(0x4000)
            x0_holder = HEAP_BASE + 0x100
            out_xy = HEAP_BASE + 0x140
            in_coord = HEAP_BASE + 0x180
            obj = HEAP_BASE + 0x1000
            lod_arr = HEAP_BASE + 0x2000
            grid = HEAP_BASE + 0x2400

            # Pre-fill output with non-zero junk to verify zeroing on early exits
            h.write_u64(out_xy, 0xAAAAAAAAAAAAAAAA)

            # Set up singleton chain for 0x0171d710
            p0, p1, p2 = HEAP_BASE + 0x2800, HEAP_BASE + 0x2900, HEAP_BASE + 0x2c00
            h.write_u64(singleton_slot, p0)
            h.write_u64(p0 + 0x50, p1)
            h.write_u64(p1 + 0x118, p2)
            # 0x0171d710 returns 1 when [p2+0xe0b]==0, which triggers early exit!
            h.write_u8(p2 + 0xe0b, 0 if (i % 12 == 1) else 1)

            if i % 12 == 0:
                h.write_u64(x0_holder, 0)  # NULL obj
            else:
                h.write_u64(x0_holder, obj)

            lod_idx = rng.randint(0, 7)
            lod_cnt = rng.randint(0, 8)
            h.write_i32(obj + 0xb30, lod_idx)
            h.write_u64(obj + 0xb20, lod_arr)
            h.write_u32(lod_arr + (lod_idx << 4), lod_cnt)
            h.write_u64(obj + 0xb40, grid)

            if i % 15 == 2:
                # Inverted bounds min > max edge case
                min_x, max_x = 50, -50
                min_y, max_y = 20, -20
            else:
                min_x = rng.randint(-500, 100)
                max_x = min_x + rng.randint(0, 800)
                min_y = rng.randint(-500, 100)
                max_y = min_y + rng.randint(0, 800)
            h.write_i32(grid + 0x10, min_x)
            h.write_i32(grid + 0x14, min_y)
            h.write_i32(grid + 0x20, max_x)
            h.write_i32(grid + 0x24, max_y)

            gx = rng.randint(-2000, 2000) if i > 10 else edge_ints[i % len(edge_ints)]
            gy = rng.randint(-2000, 2000) if i > 10 else edge_ints[(i + 5) % len(edge_ints)]
            h.write_i32(in_coord + 8, gx)
            h.write_i32(in_coord + 12, gy)

            w3 = rng.choice([-2, -1, 0, 1, 2, 3, 5, 31, 32, 33])
            h.run_both(0x01713e20, x_regs={0: x0_holder, 1: out_xy, 2: in_coord, 3: w3 & 0xFFFFFFFF},
                       heap_check_len=0x4000)
        record(0x01713e20, "field_grid_clamp_lod", n)

        # =====================================================================
        # 3A. 0x02f56a10 (Cluster 3 - parent bone index)
        # =====================================================================
        n = 120
        for i in range(n):
            h.reset_heap(0x1000)
            sdef = HEAP_BASE + 0x100
            par_arr = HEAP_BASE + 0x200
            cap = rng.randint(1, 32)
            h.write_u32(sdef + 0x18, cap)
            h.write_u64(sdef + 0x20, par_arr)
            for b in range(cap):
                val = -1 if b == 0 else rng.randint(-1, b - 1)
                if i % 10 == 0:
                    val = rng.choice([-32768, -1, 0, 1, 32767])
                h.write_i16(par_arr + b * 2, val)
            idx = rng.choice([-5, -1, 0, cap - 1, cap, cap + 10, rng.randint(0, cap - 1)])
            h.run_both(0x02f56a10, x_regs={0: sdef, 1: idx & 0xFFFFFFFF},
                       check_x0=True, heap_check_len=0x1000)
        record(0x02f56a10, "phive_parent_idx", n)

        # =====================================================================
        # 3B. 0x02a01070 (Cluster 3 - global scale multiply)
        # =====================================================================
        n = 120
        orig_scale = h.read_host(0x041a9980, 4)
        for i in range(n):
            scale = 1.0 if i < 20 else rand_f32(rng, 100.0)
            s0 = rand_f32(rng, 100.0)
            if i == 0:
                s0 = float("nan")
            elif i == 1:
                s0 = -0.0
            elif i == 2:
                s0 = float("inf")
            h.write_f32(0x041a9980, scale)
            v0_in = f32_bits(s0) | (0xDEADBEEF123456789ABCDEF0 << 32)
            h.run_both(0x02a01070, v_regs={0: v0_in}, check_v0=True, heap_check_len=0x100)
        h.write_bytes(0x041a9980, orig_scale)
        record(0x02a01070, "phive_global_scale", n)

        # =====================================================================
        # 3C. 0x02f469c0 & 3D. 0x02f46d20 (Cluster 3 - transform compose / inv-compose)
        # =====================================================================
        for pc, name in [(0x02f469c0, "phive_xform_mul"), (0x02f46d20, "phive_xform_inv_mul")]:
            n = 150
            for i in range(n):
                h.reset_heap(0x400)
                out_p = HEAP_BASE + 0x100
                p_p = HEAP_BASE + 0x180
                c_p = HEAP_BASE + 0x200
                if i % 15 == 1:
                    out_p = p_p  # alias out == parent
                elif i % 15 == 2:
                    out_p = c_p  # alias out == child
                pq = rand_quat(rng)
                cq = rand_quat(rng)
                pt = (rand_f32(rng, 50), rand_f32(rng, 50), rand_f32(rng, 50))
                ct = (rand_f32(rng, 50), rand_f32(rng, 50), rand_f32(rng, 50))
                for k, v in enumerate(pq + pt):
                    h.write_f32(p_p + k * 4, v)
                for k, v in enumerate(cq + ct):
                    h.write_f32(c_p + k * 4, v)
                h.run_both(pc, x_regs={0: out_p, 1: p_p, 2: c_p}, heap_check_len=0x400)
            record(pc, name, n)

        # =====================================================================
        # 3E..3H. Phive skeleton cluster: 0x02f57b20, 0x02f577f0, 0x02f57ed0, 0x02f57fe0
        # =====================================================================
        def build_skel(nbones: int, flag_mode: str = "rand"):
            h.reset_heap(0x4000)
            skel = HEAP_BASE + 0x100
            sdef = HEAP_BASE + 0x200
            par_arr = HEAP_BASE + 0x300
            loc_arr = HEAP_BASE + 0x400
            mod_arr = HEAP_BASE + 0x1000
            flg_arr = HEAP_BASE + 0x2000
            pose_in = HEAP_BASE + 0x2400

            h.write_u64(skel + 0x08, sdef)
            h.write_u32(skel + 0x10, nbones)
            h.write_u64(skel + 0x18, loc_arr)
            h.write_u32(skel + 0x20, nbones)
            h.write_u64(skel + 0x28, mod_arr)
            h.write_u32(skel + 0x30, nbones)
            h.write_u64(skel + 0x38, flg_arr)
            h.write_u8(skel + 0x40, 1)  # allClean = 1

            h.write_u32(sdef + 0x08, nbones)
            h.write_u32(sdef + 0x18, nbones)
            h.write_u64(sdef + 0x20, par_arr)

            # Build valid DAG (parent < child, root has parent -1)
            for b in range(nbones):
                par = -1 if (b == 0 or rng.random() < 0.15) else rng.randint(0, b - 1)
                h.write_i16(par_arr + b * 2, par)
                lq = rand_quat(rng)
                lt = (rand_f32(rng, 20), rand_f32(rng, 20), rand_f32(rng, 20))
                mq = rand_quat(rng)
                # Occasionally make model pos very close to local pos to trigger L1 < 0.001f threshold!
                if rng.random() < 0.35:
                    mt = tuple(x + rng.uniform(-0.0004, 0.0004) for x in lt)
                else:
                    mt = (rand_f32(rng, 20), rand_f32(rng, 20), rand_f32(rng, 20))
                for k, v in enumerate(lq + lt):
                    h.write_f32(loc_arr + b * 0x1c + k * 4, v)
                for k, v in enumerate(mq + mt):
                    h.write_f32(mod_arr + b * 0x1c + k * 4, v)
                if flag_mode == "rand":
                    fl = rng.choice([0, 1, 2, 3, 5, 6, 7])
                elif flag_mode == "dirty_model":
                    fl = 2 | rng.choice([0, 1])
                else:
                    fl = rng.choice([0, 1, 2, 3])
                h.write_u8(flg_arr + b, fl)

            pq = rand_quat(rng)
            pt = (rand_f32(rng, 20), rand_f32(rng, 20), rand_f32(rng, 20))
            for k, v in enumerate(pq + pt):
                h.write_f32(pose_in + k * 4, v)
            return skel, pose_in

        for pc, name, has_pose, check_x0 in [
            (0x02f57b20, "phive_ensure_model", False, True),
            (0x02f577f0, "phive_ensure_local", False, True),
            (0x02f57ed0, "phive_dirty_prop",   False, False),
            (0x02f57fe0, "phive_set_local",    True,  False),
        ]:
            n = 140
            for i in range(n):
                nbones = rng.randint(1, 20)
                skel, pose_in = build_skel(nbones, "dirty_model" if i % 4 == 0 else "rand")
                if i % 15 == 0:
                    bidx = 0
                elif i % 15 == 1:
                    bidx = nbones - 1
                elif i % 15 == 2 and pc in (0x02f57b20, 0x02f577f0):
                    bidx = nbones + 3  # OOB index clamp test (unsigned > cap -> clamps to 0)
                else:
                    bidx = rng.randint(0, nbones - 1)
                regs = {0: skel, 1: bidx & 0xFFFFFFFF}
                if has_pose:
                    regs[2] = pose_in
                h.run_both(pc, x_regs=regs, check_x0=check_x0, heap_check_len=0x4000)
            record(pc, name, n)

        # =====================================================================
        # 4A. 0x0172a300 (Cluster 4 - Wind cell 2D normalize)
        # =====================================================================
        n = 160
        for i in range(n):
            h.reset_heap(0x200)
            cell = HEAP_BASE + 0x40
            active = 0 if (i % 8 == 0) else rng.randint(1, 255)
            h.write_u8(cell + 0x20, active)
            if i == 1:
                vals = [0.0] * 8  # degenerate zero vectors
            elif i == 2:
                vals = [-0.0] * 8
            elif i == 3:
                vals = [1.0, 2.0, 2.0, 1.0, -3.0, 4.0, 4.0, -3.0]  # cancelling vectors
            elif i == 4:
                vals = [1e-20, 1e-20, 0.0, 0.0, -1e-20, 0.0, 0.0, 0.0]  # subnormal sq
            elif i == 5:
                vals = [float("nan"), 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0]
            else:
                vals = [rand_f32(rng, 25.0) for _ in range(8)]
            for k, v in enumerate(vals):
                h.write_f32(cell + k * 4, v)
            # Pre-fill output slots with junk to ensure overwrite
            for off in range(0x24, 0x3c, 4):
                h.write_u32(cell + off, 0xDEADBEEF)
            h.run_both(0x0172a300, x_regs={0: cell}, heap_check_len=0x200)
        record(0x0172a300, "wind_cell_normalize", n)

        # =====================================================================
        # 4B. 0x01728800 (Cluster 4 - Wind 2D grid solver, full end-to-end!)
        # =====================================================================
        # Install mock ARM64 stubs for Loop 1 emitters (in table 0x0407d158) and 4 virtual getters!
        # Emitter mock: writes deterministic cell values into [x3+8] cell (x1, x2) and records call count!
        # Wait: let's write tiny real ARM64 stubs at STUB_BASE + 0x1000..0x1200 AND matching Python callback!
        #
        # Stub 0 (emitter_noop_or_seed at STUB_BASE+0x1000):
        #   Given x0=mgr, w1=mx, w2=my, x3=src_hdr(&mgr+0xb68), x4=prev_hdr:
        #   Loads w8=[x3] (w), x9=[x3+8] (cells), computes cell = x9 + (w2*w8 + w1)*0x3c,
        #   copies 0x20 bytes from prev_hdr cell (x1, x2) into cell, and sets [cell+0x20] = (w1^w2)&1 if kind==1 else 1!
        # Actually even simpler:
        #   emitter_stub_A (for even kind): leaves cell zeroed (already initialized by Loop 1) or copies 8 floats from [x4+8] cell!
        #   emitter_stub_B (for odd kind): sets [cell+0x20] = 0 (tests active==0 fallthrough in Loop 2!)
        # Let's assemble exact ARM64 machine code for 3 tiny stubs:
        #   stub_get_param (x0 -> returns x0 + 0x8):
        #     add x0, x0, #8  (0x91002000)
        #     ret             (0xD65F03C0)
        #   stub_get_dst_idx (x0 -> loads w0 = [x0 + 8]):
        #     ldr w0, [x0, #8] (0xB9400800)
        #     ret              (0xD65F03C0)
        #   stub_emit_copy (x0=mgr, w1=mx, w2=my, x3=src_hdr, x4=prev_hdr):
        #     ldr w8, [x3]            ; 0xB9400068
        #     madd w8, w2, w8, w1     ; 0x1B080448
        #     mov w9, #0x3c           ; 0x52800789
        #     ldr x10, [x3, #8]       ; 0xF940046A
        #     smaddl x10, w8, w9, x10 ; 0x9B29290A
        #     ldr x11, [x4, #8]       ; 0xF940048B
        #     smaddl x11, w8, w9, x11 ; 0x9B29290B
        #     ldp x12, x13, [x11]     ; 0xA940356C
        #     stp x12, x13, [x10]     ; 0xA900354C
        #     ldp x12, x13, [x11, #16]; 0xA941356C
        #     stp x12, x13, [x10, #16]; 0xA901354C
        #     ldrb w12, [x11, #0x20]  ; 0x3940816C
        #     strb w12, [x10, #0x20]  ; 0x3900814C
        #     ret                     ; 0xD65F03C0
        stub_get_param = STUB_BASE + 0x1000
        stub_get_idx   = STUB_BASE + 0x1020
        stub_emit_copy = STUB_BASE + 0x1040
        h.write_bytes(stub_get_param, struct.pack("<II", 0x91002000, 0xD65F03C0))
        h.write_bytes(stub_get_idx,   struct.pack("<II", 0xB9400800, 0xD65F03C0))
        h.write_bytes(stub_emit_copy, struct.pack(
            "<14I",
            0xB9400068, 0x1B080448, 0x52800789, 0xF940046A,
            0x9B29290A, 0xF940048B, 0x9B292D0B, 0xA940356C,
            0xA900354C, 0xA941356C, 0xA901354C, 0x3940816C,
            0x3900814C, 0xD65F03C0,
        ))

        orig_tbl = h.read_host(0x0407d158, 16 * 8)
        for k in range(8):
            h.write_u64(0x0407d158 + k * 16, stub_emit_copy)
            h.write_u64(0x0407d158 + k * 16 + 8, 0)

        def wind_guest_cb(cpu: Cpu, addr: int):
            if addr == stub_get_param:
                cpu.x[0] = cpu.x[0] + 8
            elif addr == stub_get_idx:
                cpu.x[0] = struct.unpack_from("<I", h.read_host(cpu.x[0] + 8, 4))[0]
            elif addr == stub_emit_copy:
                mx = cpu.x[1] & 0xFFFFFFFF
                my = cpu.x[2] & 0xFFFFFFFF
                src_hdr = cpu.x[3]
                prv_hdr = cpu.x[4]
                w = struct.unpack_from("<I", h.read_host(src_hdr, 4))[0]
                src_p = struct.unpack_from("<Q", h.read_host(src_hdr + 8, 8))[0]
                prv_p = struct.unpack_from("<Q", h.read_host(prv_hdr + 8, 8))[0]
                idx = (my * w + mx) & 0xFFFFFFFF
                if idx >= 0x80000000:
                    idx -= 0x100000000
                raw = h.read_host(prv_p + idx * 0x3c, 0x21)
                ctypes.memmove(h.host_mem_ptr + src_p + idx * 0x3c, raw, 0x21)
            else:
                raise RuntimeError(f"Unexpected wind callback 0x{addr:08x}")

        h._cb_handler = wind_guest_cb
        n = 120
        for i in range(n):
            h.reset_heap(0x10000)
            mgr      = HEAP_BASE + 0x0100  # size ~0xE00
            d98_obj  = HEAP_BASE + 0x1000  # read by dead 0x0156be40 in Unicorn
            p280_h   = HEAP_BASE + 0x1100
            x20_obj  = HEAP_BASE + 0x1200  # size ~0xC00 (vtable pointers at +0xaf0, +0xb20, +0xb50)
            vtbl_par = HEAP_BASE + 0x2000  # vtable with +0xf0 -> stub_get_param
            vtbl_idx = HEAP_BASE + 0x2200  # vtable with +0x00 -> stub_get_idx
            buf_hdrs = HEAP_BASE + 0x2400  # 2 x 0x18 double-buffered grid headers
            src_arr  = HEAP_BASE + 0x3000  # temp grid cells (0xb70)
            prv_arr  = HEAP_BASE + 0x6000  # prev buffer cells
            dst_arr  = HEAP_BASE + 0x9000  # dst buffer cells
            map_arr  = HEAP_BASE + 0xc000  # 2-byte map tiles

            gw = rng.randint(1, 7) if i > 3 else [1, 2, 4, 6][i]
            gh = rng.randint(0, 7) if i > 3 else [0, 2, 4, 5][i]
            if i == 4:
                gw, gh = 5, 5  # guaranteed rich interior + edges + corners

            h.write_u64(mgr + 0xd98, d98_obj)
            h.write_i32(d98_obj + 0x10, 10); h.write_i32(d98_obj + 0x14, 20)
            h.write_i32(d98_obj + 0x20, 30); h.write_i32(d98_obj + 0x24, 40)

            h.write_u64(mgr + 0x280, p280_h)
            h.write_u64(p280_h + 8, x20_obj)
            h.write_u64(vtbl_par + 0xf0, stub_get_param)
            h.write_u64(vtbl_idx + 0x00, stub_get_idx)

            h.write_u64(x20_obj + 0xaf0, vtbl_par)
            h.write_f32(x20_obj + 0xaf8, rng.uniform(0.0, 0.8))  # diffusion s10
            h.write_u64(x20_obj + 0xb50, vtbl_par)
            h.write_f32(x20_obj + 0xb58, rng.uniform(0.5, 1.0))  # damp s8
            h.write_u64(x20_obj + 0xb20, vtbl_par)
            h.write_f32(x20_obj + 0xb28, rng.choice([0.0, 0.01, 0.1, 1.0]))  # thresh s9

            h.write_u64(mgr + 0xb80, vtbl_idx)
            h.write_u32(mgr + 0xb88, 0)  # prev buffer = 0, dst buffer = 1
            # Wait: [mgr+0xb88] is ALSO read by stub_get_idx (x0 = mgr+0xb80 -> [x0+8] = [mgr+0xb88])!
            # Wait: let's put dst_idx in [mgr+0xb88] = 1 so prev != dst!
            # Actually in 0x01728800, Loop 1 uses [mgr+0xb88] (prev), and virtual call 4 returns dst_idx.
            # With stub_get_idx reading [x0+8] = [mgr+0xb88], prev == dst == 0, which STILL works cleanly,
            # OR let's make stub_get_idx read [x0+12] = [mgr+0xb8c] = 1 so prev(0) != dst(1)!
            h.write_bytes(stub_get_idx, struct.pack("<II", 0xB9400C00, 0xD65F03C0))  # ldr w0, [x0, #12]
            h.write_u32(mgr + 0xb88, 0)
            h.write_u32(mgr + 0xb8c, 1)

            # Update python callback to match offset +12
            def wind_guest_cb_12(cpu: Cpu, addr: int):
                if addr == stub_get_param:
                    cpu.x[0] = cpu.x[0] + 8
                elif addr == stub_get_idx:
                    cpu.x[0] = struct.unpack_from("<I", h.read_host(cpu.x[0] + 12, 4))[0]
                elif addr == stub_emit_copy:
                    mx = cpu.x[1] & 0xFFFFFFFF
                    my = cpu.x[2] & 0xFFFFFFFF
                    src_hdr = cpu.x[3]
                    prv_hdr = cpu.x[4]
                    w = struct.unpack_from("<I", h.read_host(src_hdr, 4))[0]
                    src_p = struct.unpack_from("<Q", h.read_host(src_hdr + 8, 8))[0]
                    prv_p = struct.unpack_from("<Q", h.read_host(prv_hdr + 8, 8))[0]
                    idx = (my * w + mx) & 0xFFFFFFFF
                    if idx >= 0x80000000:
                        idx -= 0x100000000
                    raw = h.read_host(prv_p + idx * 0x3c, 0x21)
                    ctypes.memmove(h.host_mem_ptr + src_p + idx * 0x3c, raw, 0x21)
                else:
                    raise RuntimeError(f"Unexpected wind callback 0x{addr:08x}")
            h._cb_handler = wind_guest_cb_12

            # Double-buffer header array at mgr+0xb58 (cap=2, ptr=buf_hdrs)
            h.write_u32(mgr + 0xb58, 2)
            h.write_u64(mgr + 0xb60, buf_hdrs)
            # Buffer 0 (prev)
            h.write_u32(buf_hdrs + 0x00, gw); h.write_u32(buf_hdrs + 0x04, gh); h.write_u64(buf_hdrs + 0x08, prv_arr)
            # Buffer 1 (dst)
            h.write_u32(buf_hdrs + 0x18, gw); h.write_u32(buf_hdrs + 0x1c, gh); h.write_u64(buf_hdrs + 0x20, dst_arr)

            # Working grid header at mgr+0xb68
            h.write_u32(mgr + 0xb68, gw)
            h.write_u32(mgr + 0xb6c, gh)
            h.write_u64(mgr + 0xb70, src_arr)

            # Map grid at mgr+0xc00
            h.write_u32(mgr + 0xc00, gw)
            h.write_u32(mgr + 0xc04, gh)
            h.write_u64(mgr + 0xc08, map_arr)

            for y in range(gh):
                for x in range(gw):
                    idx = y * gw + x
                    # Populate prev cell floats + active flag (some 0 to test active==0 fallthrough!)
                    pcell = prv_arr + idx * 0x3c
                    for k in range(8):
                        h.write_f32(pcell + k * 4, rand_f32(rng, 5.0))
                    h.write_u8(pcell + 0x20, 0 if rng.random() < 0.15 else 1)
                    # Map flags: mix bit7 (0x80 diffuse), bit3 (0x08 raw copy), bit1 (0x02 neighbor wall), damping
                    mflag = rng.choice([0x00, 0x02, 0x08, 0x80, 0x82, 0x88])
                    mkind = rng.choice([0, 1, 2, 3, 4, 5, 6, 7])
                    h.write_u8(map_arr + idx * 2, mflag)
                    h.write_u8(map_arr + idx * 2 + 1, mkind)

            h.run_both(0x01728800, x_regs={0: mgr}, check_x0=True, heap_check_len=0x10000)

        h._cb_handler = None
        h.write_bytes(0x0407d158, orig_tbl)
        record(0x01728800, "wind_grid_solver_2d", n)

        # =====================================================================
        # 5A. 0x02665ea0 (Cluster 5 - BCSV row index)
        # =====================================================================
        n = 150
        for i in range(n):
            h.reset_heap(0x4000)
            hdr = HEAP_BASE + 0x100
            row_count = rng.randint(1, 50)
            row_size = rng.choice([4, 8, 12, 16, 24, 32, 48, 64])
            num_fields = rng.randint(1, 20)
            has_ext = rng.choice([0, 1, 2])
            hdr_sz = 0xc if has_ext == 0 else 0x1c
            rows_start = hdr + num_fields * 8 + hdr_sz

            if i == 0:
                row_ptr = rows_start
                h.write_u32(row_ptr, 0)  # rel == 0 -> -1
            elif i == 1:
                row_ptr = rows_start
                h.write_u32(hdr, 0)  # row_count == 0 -> -1
                h.write_u32(row_ptr, row_ptr - hdr)
            elif i == 2:
                row_ptr = rows_start
                h.write_u32(hdr, row_count)
                h.write_u32(hdr + 4, 0)  # row_size == 0 -> -1
                h.write_u32(row_ptr, row_ptr - hdr)
            elif i == 3:
                row_ptr = rows_start
                h.write_u32(hdr, row_count)
                h.write_u32(hdr + 4, row_size)
                h.write_u16(hdr + 8, 0)  # num_fields == 0 -> -1
                h.write_u32(row_ptr, row_ptr - hdr)
            else:
                h.write_u32(hdr, row_count)
                h.write_u32(hdr + 4, row_size)
                h.write_u16(hdr + 8, num_fields)
                h.write_u8(hdr + 10, has_ext)
                ridx = rng.randint(0, row_count + 5)  # includes OOB (>= row_count -> -1)
                row_ptr = rows_start + ridx * row_size
                if i % 20 == 5:
                    row_ptr = hdr + 0x10  # malformed row_ptr < rows_start
                h.write_u32(row_ptr, row_ptr - hdr)
            h.run_both(0x02665ea0, x_regs={0: row_ptr}, check_x0=True, heap_check_len=0x4000)
        record(0x02665ea0, "bcsv_row_index", n)

        # =====================================================================
        # 5B. 0x01ab8d30 (Cluster 5 - GrowUp flag test-and-clear)
        # =====================================================================
        bcsv_tbl = struct.unpack_from("<Q", h.read_host(0x042f0a60, 8))[0]
        orig_tbl_hdr = h.read_host(bcsv_tbl, 16)
        n = 150
        for i in range(n):
            h.reset_heap(0x4000)
            obj = HEAP_BASE + 0x100
            hdr = HEAP_BASE + 0x200
            kind_arr = HEAP_BASE + 0x2000
            cap = 40
            h.write_u32(bcsv_tbl, cap)
            h.write_u64(bcsv_tbl + 8, kind_arr)
            for k in range(cap):
                val = 0x2c if (k % 3 == 0) else rng.choice([0, 0x10, 0x2c, 0x77, 0x78, 0xFFFF])
                h.write_u16(kind_arr + k * 2, val)

            flags = rng.getrandbits(32)
            if i % 2 == 0:
                flags |= (1 << 23)
            else:
                flags &= ~(1 << 23)
            h.write_u32(obj + 0xc, flags)

            if i % 10 == 0:
                h.write_u64(obj + 0x10, 0)  # NULL row_ptr
            else:
                row_count = 45
                row_size = 16
                num_fields = 4
                rows_start = hdr + num_fields * 8 + 0xc
                h.write_u32(hdr, row_count)
                h.write_u32(hdr + 4, row_size)
                h.write_u16(hdr + 8, num_fields)
                h.write_u8(hdr + 10, 0)
                ridx = rng.randint(0, 44)  # includes >= cap and < cap
                row_ptr = rows_start + ridx * row_size
                h.write_u32(row_ptr, row_ptr - hdr)
                h.write_u64(obj + 0x10, row_ptr)

            h.run_both(0x01ab8d30, x_regs={0: obj}, check_x0=True, heap_check_len=0x4000)
        h.write_bytes(bcsv_tbl, orig_tbl_hdr)
        record(0x01ab8d30, "growup_flag_test_clear", n)

        # =====================================================================
        # 6A. 0x0171dcd0 (Cluster 6 Bonus - Field query wrapper)
        # =====================================================================
        # Patch 0x0171dd40 in Unicorn with a tiny recorder stub (stores x0..x5 at [x1+0x20..0x4f], returns)
        orig_dd40 = h.read_uc(0x0171dd40, 16)
        dd40_stub = struct.pack(
            "<4I",
            0xA9020420,  # stp x0, x1, [x1, #0x20]
            0xA9030C22,  # stp x2, x3, [x1, #0x30]
            0xA9041424,  # stp x4, x5, [x1, #0x40]
            0xD65F03C0,  # ret
        )
        h.mu.mem_write(0x0171dd40, dd40_stub)

        def dd40_cb(cpu: Cpu, addr: int):
            assert addr == 0x0171dd40
            dst = cpu.x[1]
            for k in range(6):
                ctypes.memmove(h.host_mem_ptr + dst + 0x20 + k * 8, struct.pack("<Q", cpu.x[k]), 8)

        h._cb_handler = dd40_cb
        n = 120
        for i in range(n):
            h.reset_heap(0x1000)
            out_p = HEAP_BASE + 0x100
            h.write_u64(out_p, 0x1122334455667788)
            h.write_u32(out_p + 8, 0xAABBCCDD)
            if i % 4 == 0:
                h.write_u64(singleton_slot, 0)
            elif i % 4 == 1:
                p0 = HEAP_BASE + 0x300
                h.write_u64(singleton_slot, p0)
                h.write_u64(p0 + 0x50, 0)
            elif i % 4 == 2:
                p0, p1 = HEAP_BASE + 0x300, HEAP_BASE + 0x400
                h.write_u64(singleton_slot, p0)
                h.write_u64(p0 + 0x50, p1)
                h.write_u64(p1 + 0x118, 0)
            else:
                p0, p1, p2 = HEAP_BASE + 0x300, HEAP_BASE + 0x400, HEAP_BASE + 0x600
                h.write_u64(singleton_slot, p0)
                h.write_u64(p0 + 0x50, p1)
                h.write_u64(p1 + 0x118, p2)
            h.run_both(0x0171dcd0, x_regs={0: out_p, 1: 0x1000 + i, 2: 0x2000 + i * 3},
                       heap_check_len=0x1000)
        h._cb_handler = None
        h.mu.mem_write(0x0171dd40, orig_dd40)
        record(0x0171dcd0, "field_query_wrapper", n)

        # =====================================================================
        # 6B. 0x02963b30 (Cluster 6 Bonus - Bounding sphere merge)
        # =====================================================================
        n = 150
        for i in range(n):
            h.reset_heap(0x400)
            out_p = HEAP_BASE + 0x100
            s1_p  = HEAP_BASE + 0x140
            s2_p  = HEAP_BASE + 0x180
            if i % 10 == 0:
                out_p = s1_p  # in-place merge (exact pattern used by 0x02ad9310!)
            if i == 1:
                # Identical centers -> containment branch
                c1 = (1.0, 2.0, 3.0, 0.0); r1 = 5.0
                c2 = (1.0, 2.0, 3.0, 0.0); r2 = 2.0
            elif i == 2:
                # s2 contains s1
                c1 = (1.0, 2.0, 3.0, 0.0); r1 = 1.0
                c2 = (1.5, 2.0, 3.0, 0.0); r2 = 10.0
            elif i == 3:
                # Equal radii, very close centers (< eps)
                c1 = (0.0, 0.0, 0.0, 0.0); r1 = 3.0
                c2 = (1e-4, 0.0, 0.0, 0.0); r2 = 3.0
            else:
                c1 = tuple(rand_f32(rng, 30.0) for _ in range(4))
                c2 = tuple(rand_f32(rng, 30.0) for _ in range(4))
                r1 = abs(rand_f32(rng, 15.0))
                r2 = abs(rand_f32(rng, 15.0))
            for k, v in enumerate(c1): h.write_f32(s1_p + k * 4, v)
            h.write_f32(s1_p + 16, r1)
            h.write_u32(s1_p + 20, rng.getrandbits(32))
            h.write_u64(s1_p + 24, rng.getrandbits(64))
            for k, v in enumerate(c2): h.write_f32(s2_p + k * 4, v)
            h.write_f32(s2_p + 16, r2)
            h.write_u32(s2_p + 20, rng.getrandbits(32))
            h.write_u64(s2_p + 24, rng.getrandbits(64))
            h.run_both(0x02963b30, x_regs={0: out_p, 1: s1_p, 2: s2_p}, heap_check_len=0x400)
        record(0x02963b30, "sphere_merge", n)

        # =====================================================================
        # 6C. 0x02965680 (Cluster 6 Bonus - Shape bounding sphere transform)
        # =====================================================================
        def write_mtx(va: int):
            for k in range(16):
                val = 0.0 if (k % 4 == 3 and rng.random() < 0.8) else rand_f32(rng, 5.0)
                h.write_f32(va + k * 4, val)

        n = 150
        for i in range(n):
            h.reset_heap(0x4000)
            shape = HEAP_BASE + 0x100
            skel  = HEAP_BASE + 0x200
            res   = HEAP_BASE + 0x300
            sph   = HEAP_BASE + 0x400
            mtxs  = HEAP_BASE + 0x1000
            blist = HEAP_BASE + 0x2000

            h.write_u64(shape, res)
            h.write_u64(shape + 0x38, 0 if i == 0 else sph)
            h.write_u64(skel + 0x20, mtxs)

            skinned = 0 if (i % 3 == 0) else 1
            h.write_u8(res + 0x5a, skinned)
            nbones = rng.randint(1, 8)
            h.write_u16(res + 0x54, rng.randint(0, nbones - 1))
            h.write_u16(res + 0x58, rng.randint(1, nbones))
            h.write_u64(res + 0x20, blist)
            for b in range(nbones):
                write_mtx(mtxs + b * 64)
                h.write_u16(blist + b * 2, rng.randint(0, nbones - 1))

            sub_idx = rng.randint(0, 3)
            in_s = sph + (2 * sub_idx + 1) * 0x20
            for k in range(4):
                h.write_f32(in_s + k * 4, rand_f32(rng, 10.0))
            h.write_f32(in_s + 16, abs(rand_f32(rng, 10.0)))
            h.run_both(0x02965680, x_regs={0: shape, 1: skel, 2: sub_idx}, heap_check_len=0x4000)
        record(0x02965680, "shape_sphere_xform", n)

        # =====================================================================
        # 6D. 0x029659b0 (Cluster 6 Bonus - Shape AABB transform)
        # =====================================================================
        n = 140
        for i in range(n):
            h.reset_heap(0x4000)
            shape = HEAP_BASE + 0x100
            skel  = HEAP_BASE + 0x200
            res   = HEAP_BASE + 0x300
            subms = HEAP_BASE + 0x400
            in_bb = HEAP_BASE + 0x1000
            out_b = HEAP_BASE + 0x2000
            mtxs  = HEAP_BASE + 0x3000

            h.write_u64(shape, res)
            h.write_u64(shape + 0x40, 0 if i == 0 else out_b)
            h.write_u64(skel + 0x20, mtxs)
            h.write_u8(res + 0x5a, 1 if i == 1 else 0)
            h.write_u64(res + 0x18, subms)
            h.write_u64(res + 0x38, in_bb)
            bone = rng.randint(0, 3)
            h.write_u16(res + 0x54, bone)
            for b in range(4):
                write_mtx(mtxs + b * 64)

            nsub = rng.randint(1, 6)
            total_bb = 0
            for s in range(nsub):
                cnt = 0 if (i == 2 and s == 0) else rng.randint(0, 5)
                h.write_u16(subms + s * 0x38 + 0x34, cnt)
                total_bb += cnt + 1
            for k in range(total_bb + 4):
                for f_i in range(6):
                    h.write_f32(in_bb + k * 0x18 + f_i * 4, rand_f32(rng, 15.0))

            sub_idx = rng.randint(0, nsub - 1)
            h.run_both(0x029659b0, x_regs={0: shape, 1: skel, 2: sub_idx}, heap_check_len=0x4000)
        record(0x029659b0, "shape_aabb_xform", n)

        # =====================================================================
        # 6E. 0x02ad9310 (Cluster 6 Bonus - Model bounding sphere & AABB updater)
        # =====================================================================
        n = 120
        for i in range(n):
            h.reset_heap(0x8000)
            model   = HEAP_BASE + 0x0100
            entries = HEAP_BASE + 0x0500
            skel    = HEAP_BASE + 0x0600
            merged  = HEAP_BASE + 0x0700
            out_box = HEAP_BASE + 0x0740
            shapes  = HEAP_BASE + 0x0800
            mtxs    = HEAP_BASE + 0x1000
            res_cur = HEAP_BASE + 0x2000

            h.write_u8(model + 0x2e0, rng.getrandbits(8))
            nshapes = 0 if i == 0 else rng.randint(1, 5)
            h.write_u16(model + 0xb6, nshapes)
            h.write_u8(model + 0xac, 0x08 if (i % 2 == 0) else 0x00)
            h.write_u64(model + 0x08, entries)
            h.write_u64(model + 0x38, out_box)
            h.write_u64(model + 0x110, skel)
            h.write_u64(model + 0x118, shapes)
            h.write_u64(model + 0x128, merged)
            h.write_u64(skel + 0x20, mtxs)

            for b in range(6):
                write_mtx(mtxs + b * 64)

            for s in range(nshapes):
                ent = HEAP_BASE + 0x0540 + s * 0x20
                h.write_u64(entries + s * 8, ent)
                h.write_u16(ent + 0x14, s)
                sh = shapes + s * 0x70
                res = res_cur; res_cur += 0x80
                sph = res_cur; res_cur += 0x80
                blist = res_cur; res_cur += 0x20
                subms = res_cur; res_cur += 0x100
                in_bb = res_cur; res_cur += 0x200
                out_b = res_cur; res_cur += 0x200

                h.write_u64(sh, res)
                h.write_u64(sh + 0x38, sph)
                h.write_u64(sh + 0x40, out_b)
                skinned = rng.choice([0, 1])
                h.write_u8(res + 0x5a, skinned)
                h.write_u8(res + 0x5b, rng.randint(0, 3))
                h.write_u16(res + 0x54, rng.randint(0, 5))
                h.write_u16(res + 0x58, rng.randint(1, 4))
                h.write_u64(res + 0x20, blist)
                h.write_u64(res + 0x18, subms)
                h.write_u64(res + 0x38, in_bb)
                for b in range(4):
                    h.write_u16(blist + b * 2, rng.randint(0, 5))
                for sm in range(3):
                    h.write_u16(subms + sm * 0x38 + 0x34, rng.randint(0, 3))
                for k in range(12):
                    for f_i in range(6):
                        h.write_f32(in_bb + k * 0x18 + f_i * 4, rand_f32(rng, 10.0))
                # Input local sphere at sph + 0x20
                for k in range(4):
                    h.write_f32(sph + 0x20 + k * 4, rand_f32(rng, 10.0))
                h.write_f32(sph + 0x30, abs(rand_f32(rng, 10.0)))

            h.run_both(0x02ad9310, x_regs={0: model}, heap_check_len=0x8000)
        record(0x02ad9310, "model_bounds_update", n)

    total_cases = sum(r[2] for r in results)
    print(f"\nALL {len(results)} FUNCTIONS PASSED: {total_cases} total Unicorn ARM64 vs C differential cases, 0 failures, max ULP = 0!")


if __name__ == "__main__":
    nso_arg = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_MAIN_NSO
    run_all_tests(nso_arg)
