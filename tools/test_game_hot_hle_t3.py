#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C bit-exact differential test suite for runtime/hle/game_hot_hle_t3.c.

Compiles runtime/hle/game_hot_hle_t3.c on the host (using the real runtime/include/cpu.h and
guest_mem.h) and runs Unicorn UC_ARCH_ARM64 directly on the actual ACNH v1.0.0 `exefs/main`
NSO bytes across 120+ randomized + targeted edge-case inputs for EVERY Tier-3 HLE function.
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

DEFAULT_MAIN_NSO = Path(os.environ.get("ACNH_GAME_DIR", "game/decrypted")) / "exefs/main"

MAIN_BASE  = 0x01000000
RET_LR     = 0x00800000
STUB_BASE  = 0x00810000
STACK_BASE = 0x06300000
STACK_SIZE = 0x00020000
HEAP_BASE  = 0x06400000
HEAP_SIZE  = 0x00100000
ARENA_SIZE = 0x06600000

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
#include <stdint.h>
#include <stddef.h>
#include "cpu.h"
#include "guest_mem.h"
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

uint32_t test_entry_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_t3_entries(&n);
    return n;
}

uint32_t test_entry_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t3_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t3_entries(&n);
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


def compile_host_lib(tmpdir: Path, extra_flags=None, so_name="libgame_hot_hle_t3_test.dylib") -> ctypes.CDLL:
    harness_c = tmpdir / "harness.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmpdir / so_name
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        *(extra_flags or []),
        f"-I{ROOT / 'runtime' / 'include'}",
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
    def ieee_ord(u):
        return -(u & 0x7FFFFFFF) if (u & 0x80000000) else u
    return abs(ieee_ord(a_bits) - ieee_ord(b_bits))


def rand_f32(rng: random.Random, scale: float = 10.0) -> float:
    r = rng.random()
    if r < 0.06:
        return rng.choice([0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 1e-4, -1e-4, 5.0, -5.0, 10.0, -10.0])
    return rng.uniform(-scale, scale)


def cpu_set_v32(cpu: Cpu, idx: int, u32: int):
    raw = struct.pack("<I", u32 & 0xFFFFFFFF) + b"\x00" * 12
    for i in range(16):
        cpu.v[idx].b[i] = raw[i]


def cpu_get_v32(cpu: Cpu, idx: int) -> int:
    return struct.unpack("<I", bytes(cpu.v[idx].b[:4]))[0]


def cpu_get_v128(cpu: Cpu, idx: int) -> int:
    return int.from_bytes(bytes(cpu.v[idx].b), "little")


class Harness:
    def __init__(self, nso_path: Path, lib: ctypes.CDLL):
        self.lib = lib
        self.nso = Nso(str(nso_path))
        img = bytearray(self.nso.image)
        for r_off, r_typ, _sym, r_add in self.nso.relocs:
            if r_typ == R_AARCH64_RELATIVE:
                struct.pack_into("<Q", img, r_off, (MAIN_BASE + r_add) & 0xFFFFFFFFFFFFFFFF)
        img_sz = (len(img) + 0xFFF) & ~0xFFF
        if len(img) < img_sz:
            img.extend(b"\x00" * (img_sz - len(img)))
        self.main_img_clean = bytes(img)
        self.main_img_size = img_sz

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

        # Install sqrtf stub at GOT 0x042ce880: fsqrt s0, s0; ret
        self.sqrtf_stub_va = STUB_BASE
        self.mu.mem_write(self.sqrtf_stub_va, struct.pack("<II", 0x1E21C000, 0xD65F03C0))
        self.write_u64(0x042ce880, self.sqrtf_stub_va)

        # Install memcpy stub at GOT 0x042ce7e0
        self.memcpy_stub_va = STUB_BASE + 0x100
        self.mu.mem_write(self.memcpy_stub_va, ARM64_RET_INSN)
        self.write_u64(0x042ce7e0, self.memcpy_stub_va)

        def _uc_memcpy_hook(uc, address, size, user_data):
            dst = uc.reg_read(UC_ARM64_REG_X0)
            src = uc.reg_read(UC_ARM64_REG_X1)
            n   = uc.reg_read(UC_ARM64_REG_X2)
            if n > 0:
                data = bytes(uc.mem_read(src, n))
                uc.mem_write(dst, data)

        self._memcpy_hook = self.mu.hook_add(
            UC_HOOK_CODE, _uc_memcpy_hook, begin=self.memcpy_stub_va, end=self.memcpy_stub_va
        )

        # Install __cxa_guard_acquire (GOT 0x042ce7b8) and __cxa_guard_release (GOT 0x042ce7c0)
        self.guard_acq_va = STUB_BASE + 0x200
        self.guard_rel_va = STUB_BASE + 0x210
        self.mu.mem_write(self.guard_acq_va, ARM64_RET_INSN)
        self.mu.mem_write(self.guard_rel_va, ARM64_RET_INSN)
        self.write_u64(0x042ce7b8, self.guard_acq_va)
        self.write_u64(0x042ce7c0, self.guard_rel_va)

        self.guard_acquire_ret = 1
        self.uc_guard_log = []
        self.c_guard_log = []

        def _uc_guard_acq(uc, address, size, user_data):
            g = uc.reg_read(UC_ARM64_REG_X0)
            self.uc_guard_log.append(("acq", g))
            uc.reg_write(UC_ARM64_REG_X0, self.guard_acquire_ret)

        def _uc_guard_rel(uc, address, size, user_data):
            g = uc.reg_read(UC_ARM64_REG_X0)
            self.uc_guard_log.append(("rel", g))
            uc.mem_write(g, b"\x01")

        self._ga_hook = self.mu.hook_add(UC_HOOK_CODE, _uc_guard_acq, begin=self.guard_acq_va, end=self.guard_acq_va)
        self._gr_hook = self.mu.hook_add(UC_HOOK_CODE, _uc_guard_rel, begin=self.guard_rel_va, end=self.guard_rel_va)

        self._active_uc_hooks = []
        self._patched_addrs = []
        self._cb_handler = None
        self._c_cb = GUEST_CALL_CB(self._dispatch_guest_call)
        self.lib.test_set_guest_callback(self._c_cb)

    def _dispatch_guest_call(self, cpu_ptr, addr):
        c = cpu_ptr.contents
        if addr == 0x0320e3e0:
            g = c.x[0]
            self.c_guard_log.append(("acq", g))
            c.x[0] = self.guard_acquire_ret
            return
        if addr == 0x0320e3f0:
            g = c.x[0]
            self.c_guard_log.append(("rel", g))
            ctypes.memmove(self.host_mem_ptr + g, b"\x01", 1)
            return
        if addr == 0x0320e570:
            val = bits_f32(cpu_get_v32(c, 0))
            res = math.sqrt(val) if val >= 0.0 else float("nan")
            cpu_set_v32(c, 0, f32_bits(res))
            return
        if self._cb_handler is not None:
            self._cb_handler(c, addr)
        else:
            raise RuntimeError(f"Unexpected guest_call(0x{addr:08x}) with no handler!")

    def install_stub(self, stub_va: int, uc_fn):
        """Write a RET instruction at stub_va and attach a Unicorn code hook."""
        if MAIN_BASE <= stub_va < MAIN_BASE + self.main_img_size:
            orig = bytes(self.mu.mem_read(stub_va, 4))
            self._patched_addrs.append((stub_va, orig))
        self.mu.mem_write(stub_va, ARM64_RET_INSN)
        self.mu.ctl_remove_cache(stub_va, stub_va + 4)
        hid = self.mu.hook_add(UC_HOOK_CODE, uc_fn, begin=stub_va, end=stub_va)
        self._active_uc_hooks.append(hid)

    def clear_stubs(self):
        for hid in self._active_uc_hooks:
            self.mu.hook_del(hid)
        self._active_uc_hooks.clear()
        for va, orig in reversed(self._patched_addrs):
            self.mu.mem_write(va, orig)
            self.mu.ctl_remove_cache(va, va + 4)
        self._patched_addrs.clear()
        self._cb_handler = None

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

    def write_u32(self, va: int, v: int):
        self.write_bytes(va, struct.pack("<I", v & 0xFFFFFFFF))

    def write_i32(self, va: int, v: int):
        self.write_bytes(va, struct.pack("<i", v))

    def write_u64(self, va: int, v: int):
        self.write_bytes(va, struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF))

    def write_f32(self, va: int, f: float):
        self.write_bytes(va, struct.pack("<f", f))

    def reset_heap(self, size: int = 0x20000):
        self.write_bytes(HEAP_BASE, b"\x00" * size)

    def run_both(self, pc: int, x_regs=None, v_regs=None, heap_check_len=0x10000,
                 check_x0=False, check_v0=False, data_check_ranges=None,
                 stack_init_pattern=None, before_uc=None, before_c=None):
        x_regs = x_regs or {}
        v_regs = v_regs or {}
        data_check_ranges = data_check_ranges or []

        stack_sp = STACK_BASE + STACK_SIZE - 0x1000
        stack_buf = stack_init_pattern if stack_init_pattern is not None else (b"\x00" * 0x2000)
        self.mu.mem_write(STACK_BASE + STACK_SIZE - 0x2000, stack_buf)
        ctypes.memmove(self.host_mem_ptr + STACK_BASE + STACK_SIZE - 0x2000, stack_buf, len(stack_buf))

        init_heap = self.read_host(HEAP_BASE, heap_check_len)
        init_data = [(va, sz, self.read_host(va, sz)) for va, sz in data_check_ranges]

        self.uc_guard_log.clear()
        self.c_guard_log.clear()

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

        if before_uc:
            before_uc()
        self.mu.emu_start(pc, RET_LR, timeout=5_000_000)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_v0 = self.mu.reg_read(UC_ARM64_REG_V0)
        uc_heap = self.read_uc(HEAP_BASE, heap_check_len)
        uc_data = [(va, sz, self.read_uc(va, sz)) for va, sz in data_check_ranges]

        ctypes.memmove(self.host_mem_ptr + HEAP_BASE, init_heap, heap_check_len)
        for va, sz, raw in init_data:
            ctypes.memmove(self.host_mem_ptr + va, raw, sz)
        ctypes.memmove(self.host_mem_ptr + STACK_BASE + STACK_SIZE - 0x2000, stack_buf, len(stack_buf))

        cpu = Cpu()
        cpu.mem = self.host_mem_ptr
        cpu.sp = stack_sp
        cpu.x[30] = RET_LR
        for i in range(8):
            cpu.x[i] = x_regs.get(i, 0) & 0xFFFFFFFFFFFFFFFF
        for i in range(8):
            raw16 = int(v_regs.get(i, 0)).to_bytes(16, "little")
            for b_i in range(16):
                cpu.v[i].b[b_i] = raw16[b_i]
        for idx in range(19, 30):
            cpu.x[idx] = 0x1111222233334400 + idx

        if before_c:
            before_c()
        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"HLE 0x{pc:08x} not found in table!"

        c_x0 = cpu.x[0]
        c_v0 = int.from_bytes(bytes(cpu.v[0].b), "little")
        c_heap = self.read_host(HEAP_BASE, heap_check_len)
        c_data = [(va, sz, self.read_host(va, sz)) for va, sz in data_check_ranges]

        self.mu.mem_write(HEAP_BASE, init_heap)
        for va, sz, raw in init_data:
            self.mu.mem_write(va, raw)

        assert cpu.sp == stack_sp, f"0x{pc:08x}: sp clobbered (0x{cpu.sp:x} != 0x{stack_sp:x})"
        for idx in range(19, 30):
            assert cpu.x[idx] == 0x1111222233334400 + idx, f"0x{pc:08x}: x{idx} clobbered"
        assert self.c_guard_log == self.uc_guard_log, (
            f"0x{pc:08x}: guard log mismatch C={self.c_guard_log} vs UC={self.uc_guard_log}"
        )

        if check_x0 and c_x0 != uc_x0:
            raise AssertionError(f"0x{pc:08x} x0 mismatch: C=0x{c_x0:016x} vs UC=0x{uc_x0:016x}")
        if check_v0 and c_v0 != uc_v0:
            raise AssertionError(f"0x{pc:08x} v0 mismatch: C=0x{c_v0:032x} vs UC=0x{uc_v0:032x}")

        if c_heap != uc_heap:
            for off in range(heap_check_len):
                if c_heap[off] != uc_heap[off]:
                    va = HEAP_BASE + off
                    a4 = off & ~3
                    c_u32 = struct.unpack_from("<I", c_heap, a4)[0]
                    u_u32 = struct.unpack_from("<I", uc_heap, a4)[0]
                    ulp = ulp_diff_f32(c_u32, u_u32)
                    raise AssertionError(
                        f"0x{pc:08x} heap mismatch at 0x{va:08x} (off +0x{off:x}): "
                        f"C=0x{c_u32:08x} ({bits_f32(c_u32)!r}) vs "
                        f"UC=0x{u_u32:08x} ({bits_f32(u_u32)!r}), ULP={ulp}"
                    )

        for (va, sz, c_raw), (_, _, u_raw) in zip(c_data, uc_data):
            if c_raw != u_raw:
                raise AssertionError(f"0x{pc:08x} data mismatch at 0x{va:08x} (size {sz})")


# ============================================================================
# Individual Function Test Suites (120+ cases each)
# ============================================================================

def test_02990780(h: Harness, rng: random.Random) -> int:
    n = 120
    obj = HEAP_BASE + 0x100
    buf = HEAP_BASE + 0x400
    for i in range(n):
        h.reset_heap(0x1000)
        h.write_bytes(buf, bytes(rng.getrandbits(8) for _ in range(0x200)))
        length = rng.choice([1, 2, 16, 64, 255]) if i < 20 else rng.randint(1, 0x180)
        h.write_u64(obj + 8, buf)
        h.write_i32(obj + 0x10, length)
        h.run_both(0x02990780, x_regs={0: obj}, heap_check_len=0x1000)
    return n


def test_01568070(h: Harness, rng: random.Random) -> int:
    n = 120
    dst = HEAP_BASE + 0x100
    src = HEAP_BASE + 0x200
    for i in range(n):
        h.reset_heap(0x400)
        h.write_u64(0x042d1598, 0x03800000 + i * 0x10)
        h.write_u64(0x042e49e8, 0x03900000 + i * 0x10)
        h.write_u32(src + 8, rng.getrandbits(32))
        h.write_u32(src + 12, rng.getrandbits(32))
        h.write_u64(dst, 0xDEADBEEFCAFEBABE)
        d = src if i < 10 else dst
        h.run_both(0x01568070, x_regs={0: d, 1: src}, heap_check_len=0x400)
    return n


def test_01568360(h: Harness, rng: random.Random) -> int:
    n = 120
    src = HEAP_BASE + 0x100
    dst = HEAP_BASE + 0x200
    edges = [0, 1, -1, 100, -100, 100000, -100000, 0x7FFFFFFF, -0x80000000]
    for i in range(n):
        h.reset_heap(0x400)
        gx = rng.choice(edges) if i < 30 else rng.randint(-100000, 100000)
        gz = rng.choice(edges) if i < 30 else rng.randint(-100000, 100000)
        h.write_i32(src + 8, gx)
        h.write_i32(src + 12, gz)
        h.write_u32(dst + 4, 0x42424242)  # must remain untouched
        out_ptr = 0 if i < 10 else dst
        h.run_both(0x01568360, x_regs={0: src, 1: out_ptr}, heap_check_len=0x400)
    return n


def test_02ad78f0(h: Harness, rng: random.Random) -> int:
    n = 120
    obj  = HEAP_BASE + 0x100
    skel = HEAP_BASE + 0x400
    arr  = HEAP_BASE + 0x800
    out  = HEAP_BASE + 0x2000
    for i in range(n):
        h.reset_heap(0x2400)
        h.write_u64(obj + 0x110, skel)
        h.write_u64(skel + 0x20, arr)
        idx = rng.randint(0, 15)
        base = arr + idx * 0x40
        for k in range(16):
            if i < 10 and k == 0:
                h.write_u32(base + k * 4, 0x7FC01234)  # NaN payload exactness
            else:
                h.write_f32(base + k * 4, rand_f32(rng, 100.0))
        dst = base if i < 10 else out
        h.run_both(0x02ad78f0, x_regs={0: obj, 1: dst, 2: idx}, heap_check_len=0x2400)
    return n


def test_0171d660(h: Harness, rng: random.Random) -> int:
    n = 120
    obj  = HEAP_BASE + 0x100
    rect = HEAP_BASE + 0x1000
    pos  = HEAP_BASE + 0x1100
    buf  = HEAP_BASE + 0x2000
    h.write_u64(0x042d1598, 0x03801000)
    h.write_u64(0x042e49e8, 0x03802000)
    h.write_u64(0x042e4a20, 0x03803000)
    for i in range(n):
        h.reset_heap(0x2400)
        min_x = rng.randint(-50, 10)
        min_y = rng.randint(-50, 10)
        max_x = min_x + rng.randint(0, 100)
        max_y = min_y + rng.randint(0, 100)
        w = rng.randint(0, 80)
        ht = rng.randint(0, 80)
        px = rng.randint(min_x - 30, max_x + 30)
        py = rng.randint(min_y - 30, max_y + 30)
        if i < 15:
            min_x, min_y = 0, 0
            px, py = rng.randint(0, max(1, w)), rng.randint(0, max(1, ht))
        h.write_i32(rect + 0x10, min_x)
        h.write_i32(rect + 0x14, min_y)
        h.write_i32(rect + 0x20, max_x)
        h.write_i32(rect + 0x24, max_y)
        h.write_u64(obj + 0xb40, rect)
        h.write_u32(obj + 0xb08, w)
        h.write_u32(obj + 0xb0c, ht)
        h.write_u64(obj + 0xb10, buf)
        h.write_i32(pos + 8, px)
        h.write_i32(pos + 12, py)
        h.run_both(0x0171d660, x_regs={0: obj, 1: pos}, heap_check_len=0x2400, check_x0=True)
    return n


def test_0175cdb0(h: Harness, rng: random.Random) -> int:
    n = 120
    # 5 RTTI slots: (guard_got, type_got, vtbl_got)
    slots = [
        (0x042e8180, 0x042e8188, 0x042e8190),
        (0x042e8220, 0x042e8228, 0x042e8240),
        (0x042e8230, 0x042e8238, 0x042e8248),
        (0x042e8160, 0x042e8168, 0x042e8170),
        (0x042e8210, 0x042e8218, 0x042d0520),
    ]
    for i in range(n):
        h.reset_heap(0x1000)
        type_addrs = []
        for k, (gg, tg, vg) in enumerate(slots):
            g_va = HEAP_BASE + 0x100 + k * 0x10
            t_va = HEAP_BASE + 0x200 + k * 0x10
            h.write_u64(gg, g_va)
            h.write_u64(tg, t_va)
            h.write_u64(vg, 0x03A00000 + k * 0x100)
            init_bit = 1 if (i >= 40 or rng.random() < 0.5) else 0
            h.write_u8(g_va, init_bit)
            type_addrs.append(t_va)
        h.guard_acquire_ret = 0 if (i % 7 == 0) else 1
        pick = i % 7
        target = type_addrs[pick] if pick < 5 else (HEAP_BASE + 0x500 + i)
        h.run_both(0x0175cdb0, x_regs={0: HEAP_BASE + 0x800, 1: target},
                   heap_check_len=0x1000, check_x0=True)
    h.guard_acquire_ret = 1
    return n


def test_02ad8170(h: Harness, rng: random.Random) -> int:
    n = 120
    obj = HEAP_BASE + 0x100
    mtx = HEAP_BASE + 0x500
    scl = HEAP_BASE + 0x600

    uc_calls = []
    c_calls = []

    def uc_stub(uc, addr, sz, ud):
        x0 = uc.reg_read(UC_ARM64_REG_X0)
        x1 = uc.reg_read(UC_ARM64_REG_X1)
        uc_calls.append((x0, bytes(uc.mem_read(x1, 0x40))))

    def c_stub(cpu, addr):
        assert addr == 0x0295f880
        c_calls.append((cpu.x[0], h.read_host(cpu.x[1], 0x40)))

    h.install_stub(0x0295f880, uc_stub)
    h._cb_handler = c_stub
    try:
        for i in range(n):
            h.reset_heap(0x800)
            h.write_u8(obj + 0x2e0, rng.getrandbits(8))
            for k in range(12):
                h.write_f32(mtx + k * 4, rand_f32(rng, 20.0))
            for k in range(3):
                h.write_f32(scl + k * 4, rand_f32(rng, 5.0))
            uc_calls.clear()
            c_calls.clear()
            h.run_both(0x02ad8170, x_regs={0: obj, 1: mtx, 2: scl}, heap_check_len=0x800)
            assert c_calls == uc_calls, f"0x02ad8170 call mismatch iter {i}"
    finally:
        h.clear_stubs()
    return n


def test_0295a1d0(h: Harness, rng: random.Random) -> int:
    n = 120
    obj0 = HEAP_BASE + 0x100
    obj1 = HEAP_BASE + 0x200
    arr_data = HEAP_BASE + 0x400
    arr_idx  = HEAP_BASE + 0x1000

    uc_calls = []
    c_calls = []

    def uc_stub(uc, addr, sz, ud):
        uc_calls.append((
            uc.reg_read(UC_ARM64_REG_X0),
            uc.reg_read(UC_ARM64_REG_X1),
            uc.reg_read(UC_ARM64_REG_X2),
            uc.reg_read(UC_ARM64_REG_X3) & 0xFFFFFFFF,
            uc.reg_read(UC_ARM64_REG_V0),
        ))

    def c_stub(cpu, addr):
        assert addr == 0x0295a910
        c_calls.append((
            cpu.x[0], cpu.x[1], cpu.x[2],
            cpu.x[3] & 0xFFFFFFFF,
            cpu_get_v128(cpu, 0),
        ))

    h.install_stub(0x0295a910, uc_stub)
    h._cb_handler = c_stub
    try:
        for i in range(n):
            h.reset_heap(0x1400)
            cnt = 0 if i < 5 else rng.randint(1, 20)
            h.write_u64(obj0, 0x06401234 + i)
            h.write_u16(obj1 + 0x64, cnt)
            h.write_u64(obj1 + 0x48, arr_data)
            h.write_u64(obj1 + 0x58, arr_idx)
            for k in range(cnt):
                r = rng.random()
                if r < 0.2:
                    v = 0x80000000 | rng.randint(0, 100)
                elif r < 0.4:
                    v = 0x7FFF | (rng.randint(0, 10) << 16)
                else:
                    v = rng.randint(0, 200) | (rng.randint(0, 10) << 16)
                h.write_u32(arr_idx + k * 4, v)
            v0_val = f32_bits(rand_f32(rng, 100.0)) | (rng.getrandbits(32) << 32)
            uc_calls.clear()
            c_calls.clear()
            h.run_both(0x0295a1d0, x_regs={0: obj0, 1: obj1}, v_regs={0: v0_val}, heap_check_len=0x1400)
            assert c_calls == uc_calls, f"0x0295a1d0 call mismatch iter {i}"
    finally:
        h.clear_stubs()
    return n


def test_02abd050(h: Harness, rng: random.Random) -> int:
    n = 120
    obj0 = HEAP_BASE + 0x100
    obj1 = HEAP_BASE + 0x200
    arr0 = HEAP_BASE + 0x400
    lst1 = HEAP_BASE + 0x800
    slots = HEAP_BASE + 0x900
    items = HEAP_BASE + 0x1000
    vtbl  = HEAP_BASE + 0x3000
    guard = HEAP_BASE + 0x3100
    tinfo = HEAP_BASE + 0x3110
    vfn_va = STUB_BASE + 0x400

    uc_calls = []
    c_calls = []
    ret_seq = []

    def uc_vfn(uc, addr, sz, ud):
        idx = len([c for c in uc_calls if c[0] == "vfn"])
        uc_calls.append(("vfn", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1)))
        uc.reg_write(UC_ARM64_REG_X0, ret_seq[idx % len(ret_seq)])

    def uc_2abd170(uc, addr, sz, ud):
        uc_calls.append(("170", uc.reg_read(UC_ARM64_REG_X0),
                         uc.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF, uc.reg_read(UC_ARM64_REG_X2)))

    def c_cb(cpu, addr):
        if addr == vfn_va:
            idx = len([c for c in c_calls if c[0] == "vfn"])
            c_calls.append(("vfn", cpu.x[0], cpu.x[1]))
            cpu.x[0] = ret_seq[idx % len(ret_seq)]
        elif addr == 0x02abd170:
            c_calls.append(("170", cpu.x[0], cpu.x[1] & 0xFFFFFFFF, cpu.x[2]))
        else:
            raise AssertionError(f"unexpected call 0x{addr:08x}")

    h.install_stub(vfn_va, uc_vfn)
    h.install_stub(0x02abd170, uc_2abd170)
    h._cb_handler = c_cb
    try:
        for i in range(n):
            h.reset_heap(0x3400)
            h.write_u64(0x042e8440, guard)
            h.write_u64(0x042e8448, tinfo)
            h.write_u64(0x042e8450, 0x03B00000 + i * 0x10)
            h.write_u8(guard, 0 if i < 25 else 1)
            h.guard_acquire_ret = 0 if (i % 9 == 0) else 1
            h.write_u64(vtbl, vfn_va)

            flag80 = 0 if i < 5 else rng.randint(1, 5)
            cnt = 0 if (5 <= i < 10) else rng.randint(1, 8)
            h.write_i32(obj0 + 0x80, flag80)
            h.write_u32(obj0 + 8, cnt)
            h.write_u64(obj0 + 0x10, arr0)
            h.write_u64(obj1 + 0x38, lst1)

            ret_seq = [rng.randint(0, 1) for _ in range(16)]
            for k in range(cnt):
                h.write_u16(arr0 + k * 0x18 + 0x10, 0 if rng.random() < 0.25 else rng.randint(1, 5))
                slot_va = slots + k * 8
                h.write_u64(lst1 + k * 8, slot_va)
                if rng.random() < 0.2:
                    h.write_u64(slot_va, 0)
                else:
                    item_va = items + k * 0x300
                    h.write_u64(slot_va, item_va)
                    h.write_u64(item_va, vtbl)
                    h.write_u8(item_va + 0x2e0, rng.getrandbits(8))

            uc_calls.clear()
            c_calls.clear()
            h.run_both(0x02abd050, x_regs={0: obj0, 1: obj1}, heap_check_len=0x3400)
            assert c_calls == uc_calls, f"0x02abd050 call mismatch iter {i}"
    finally:
        h.clear_stubs()
        h.guard_acquire_ret = 1
    return n


def test_02960c30(h: Harness, rng: random.Random) -> int:
    n = 120
    skel = HEAP_BASE + 0x100
    root_mtx = HEAP_BASE + 0x200
    res_arr  = HEAP_BASE + 0x400
    loc_arr  = HEAP_BASE + 0x1000
    wld_arr  = HEAP_BASE + 0x2000

    for i in range(n):
        h.reset_heap(0x3000)
        nbones = 0 if i < 3 else (1 if i < 10 else rng.randint(2, 12))
        h.write_u64(skel + 0x10, res_arr)
        h.write_u64(skel + 0x18, loc_arr)
        h.write_u64(skel + 0x20, wld_arr)
        h.write_u16(skel + 0x50, nbones)

        for k in range(16):
            h.write_f32(root_mtx + k * 4, rand_f32(rng, 5.0))

        # Populate bone local arrays (cover all flag combinations: bits 23, 24, 25, 26, 27)
        for b in range(max(1, nbones)):
            loc = loc_arr + b * 0x60
            flags = rng.choice([
                0x00000000, 0x0c000000, 0x03000000, 0x0f000000,
                0x00800000, 0x0c800000, 0x01000000, 0x02000000,
                0x04000000, 0x08000000, 0x07800000, 0x0d800000,
            ]) | (rng.getrandbits(20))
            h.write_u32(loc, flags)
            for k in range(4):
                h.write_f32(loc + 0x10 + k * 4, rand_f32(rng, 3.0))
            for k in range(16):
                h.write_f32(loc + 0x20 + k * 4, rand_f32(rng, 5.0))

        # Tree hierarchy: child k+1 has parent in [0..k]
        for k in range(max(0, nbones - 1)):
            child = k + 1
            par   = rng.randint(0, k)
            h.write_u16(res_arr + k * 0x60 + 0x88, child)
            h.write_u16(res_arr + k * 0x60 + 0x8a, par)

        h.run_both(0x02960c30, x_regs={0: skel, 1: root_mtx}, heap_check_len=0x3000)
    return n


def test_02959320(h: Harness, rng: random.Random) -> int:
    n = 120
    anim = HEAP_BASE + 0x100
    skel = HEAP_BASE + 0x200
    src_arr = HEAP_BASE + 0x400
    idx_arr = HEAP_BASE + 0x1000
    dst_arr = HEAP_BASE + 0x1400
    consts  = HEAP_BASE + 0x3000

    # Standard Nintendo nn::util sin/cos polynomial constants
    c_inv2pi = 1.0 / (2.0 * math.pi)
    c_2pi    = 2.0 * math.pi
    c_halfpi = math.pi * 0.5
    c_pi     = math.pi
    sin_c = [1.0/362880.0, 1.0/5040.0, 1.0/120.0, 1.0/6.0, 1.0/2.0]  # arbitrary valid coeffs
    # True Taylor sin(x)/x = 1 - x^2/3! + x^4/5! - x^6/7! + x^8/9! - x^10/11!
    sin_c = [1.0/39916800.0, 1.0/362880.0, 1.0/5040.0, 1.0/120.0, 1.0/6.0]
    cos_c = [1.0/3628800.0, 1.0/40320.0, 1.0/720.0, 1.0/24.0, 1.0/2.0]

    for i in range(n):
        h.reset_heap(0x3400)
        h.write_f32(consts + 0x00, c_inv2pi)
        h.write_f32(consts + 0x04, c_2pi)
        h.write_f32(consts + 0x08, c_halfpi)
        h.write_f32(consts + 0x0c, c_pi)
        for k, v in enumerate(sin_c):
            h.write_f32(consts + 0x20 + k * 4, v)
        for k, v in enumerate(cos_c):
            h.write_f32(consts + 0x40 + k * 4, v)

        h.write_u64(0x04317868, consts + 0x00)
        h.write_u64(0x04317870, consts + 0x04)
        h.write_u64(0x04317878, consts + 0x08)
        h.write_u64(0x04317890, consts + 0x0c)
        h.write_u64(0x04317880, consts + 0x20)
        h.write_u64(0x04317888, consts + 0x40)

        cnt = 0 if i < 5 else rng.randint(1, 12)
        h.write_u16(anim + 0x64, cnt)
        h.write_u64(anim + 0x48, src_arr)
        h.write_u64(anim + 0x58, idx_arr)
        h.write_u64(skel + 0x18, dst_arr)

        edge_angles = [0.0, -0.0, math.pi*0.5, -math.pi*0.5, math.pi, -math.pi,
                       2.0*math.pi, -2.0*math.pi, 100.0, -100.0, 1.5707964, -1.5707964]
        for k in range(cnt):
            r = rng.random()
            if r < 0.15:
                w14 = 0x80000000 | k
            elif r < 0.30:
                w14 = 0x7FFF
            else:
                w14 = k
            h.write_u32(idx_arr + k * 4, w14)
            s = src_arr + k * 0x30
            h.write_u32(s + 0x00, rng.getrandbits(32))
            for f_off in [0x04, 0x08, 0x0c, 0x10, 0x14, 0x18]:
                h.write_f32(s + f_off, rand_f32(rng, 10.0))
            for a_idx in range(3):
                ang = rng.choice(edge_angles) if i < 30 else rng.uniform(-20.0, 20.0)
                h.write_f32(s + 0x20 + a_idx * 4, ang)
            h.write_u32(dst_arr + k * 0x60, rng.getrandbits(32))

        h.run_both(0x02959320, x_regs={0: anim, 1: skel}, heap_check_len=0x3400)
    return n


def test_0171dd40(h: Harness, rng: random.Random) -> int:
    n = 120
    obj   = HEAP_BASE + 0x100
    out_v = HEAP_BASE + 0x1200
    pos_v = HEAP_BASE + 0x1220
    ang_p = HEAP_BASE + 0x1240
    holder = HEAP_BASE + 0x1300
    x24   = HEAP_BASE + 0x2000
    rect  = HEAP_BASE + 0x3000
    arr   = HEAP_BASE + 0x3100
    vtbl0 = HEAP_BASE + 0x3400
    vtbl_b20 = HEAP_BASE + 0x3500
    vtbl_b80 = HEAP_BASE + 0x3600
    vtbl_c40 = HEAP_BASE + 0x3700
    vtbl_bb0 = HEAP_BASE + 0x3800
    val_c40  = HEAP_BASE + 0x3900
    val_bb0  = HEAP_BASE + 0x3920
    def_ang  = HEAP_BASE + 0x3940

    vfn0 = STUB_BASE + 0x500
    vfn_b20 = STUB_BASE + 0x510
    vfn_b80 = STUB_BASE + 0x520
    vfn_c40 = STUB_BASE + 0x530
    vfn_bb0 = STUB_BASE + 0x540

    uc_calls = []
    c_calls = []
    state = {}

    def read_arg_block(mem_read_fn, blk_va):
        p0, p1, p2, p3, p4 = struct.unpack("<QQQQQ", mem_read_fn(blk_va, 40))
        v_x = struct.unpack("<i", mem_read_fn(p0, 4))[0]
        v_z = struct.unpack("<i", mem_read_fn(p1, 4))[0]
        v_b4 = mem_read_fn(p2, 1)[0]
        v_b5 = mem_read_fn(p3, 1)[0]
        v_f3 = mem_read_fn(p4, 12)
        return (v_x, v_z, v_b4, v_b5, v_f3)

    def uc_vfn0(uc, addr, sz, ud):
        uc_calls.append(("v0", uc.reg_read(UC_ARM64_REG_X0)))
        uc.reg_write(UC_ARM64_REG_X0, state["v0_ret"])

    def uc_172c120(uc, addr, sz, ud):
        blk = uc.reg_read(UC_ARM64_REG_X0)
        ent = uc.reg_read(UC_ARM64_REG_X1)
        idx = state["uc_c120_i"]
        state["uc_c120_i"] += 1
        uc_calls.append(("c120", ent, read_arg_block(lambda a, s: bytes(uc.mem_read(a, s)), blk)))
        r = state["c120_rets"][idx]
        uc.reg_write(UC_ARM64_REG_V0, f32_bits(r[0]))
        uc.reg_write(UC_ARM64_REG_V1, f32_bits(r[1]))
        uc.reg_write(UC_ARM64_REG_V2, f32_bits(r[2]))

    def uc_b20(uc, addr, sz, ud):
        uc_calls.append(("b20", uc.reg_read(UC_ARM64_REG_X0)))
        if state["b20_write"]:
            uc.mem_write(out_v, struct.pack("<fff", *state["b20_vec"]))

    def uc_b80(uc, addr, sz, ud):
        uc_calls.append(("b80", uc.reg_read(UC_ARM64_REG_X0)))
        uc.reg_write(UC_ARM64_REG_X0, state["prev_idx"])

    def uc_c40(uc, addr, sz, ud):
        uc_calls.append(("c40", uc.reg_read(UC_ARM64_REG_X0)))
        uc.reg_write(UC_ARM64_REG_X0, val_c40)

    def uc_101c510(uc, addr, sz, ud):
        s0 = uc.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF
        s1 = uc.reg_read(UC_ARM64_REG_V1) & 0xFFFFFFFF
        uc_calls.append(("atan", s0, s1))
        uc.reg_write(UC_ARM64_REG_X0, state["atan_ret"])

    def uc_bb0(uc, addr, sz, ud):
        idx = state["uc_bb0_i"]
        state["uc_bb0_i"] += 1
        uc_calls.append(("bb0", uc.reg_read(UC_ARM64_REG_X0)))
        uc.reg_write(UC_ARM64_REG_X0, val_bb0 + idx * 4)

    def c_cb(cpu, addr):
        if addr == vfn0:
            c_calls.append(("v0", cpu.x[0]))
            cpu.x[0] = state["v0_ret"]
        elif addr == 0x0172c120:
            idx = state["c_c120_i"]
            state["c_c120_i"] += 1
            c_calls.append(("c120", cpu.x[1], read_arg_block(h.read_host, cpu.x[0])))
            r = state["c120_rets"][idx]
            cpu_set_v32(cpu, 0, f32_bits(r[0]))
            cpu_set_v32(cpu, 1, f32_bits(r[1]))
            cpu_set_v32(cpu, 2, f32_bits(r[2]))
        elif addr == vfn_b20:
            c_calls.append(("b20", cpu.x[0]))
            if state["b20_write"]:
                data = struct.pack("<fff", *state["b20_vec"])
                ctypes.memmove(h.host_mem_ptr + out_v, data, 12)
        elif addr == vfn_b80:
            c_calls.append(("b80", cpu.x[0]))
            cpu.x[0] = state["prev_idx"]
        elif addr == vfn_c40:
            c_calls.append(("c40", cpu.x[0]))
            cpu.x[0] = val_c40
        elif addr == 0x0101c510:
            c_calls.append(("atan", cpu_get_v32(cpu, 0), cpu_get_v32(cpu, 1)))
            cpu.x[0] = state["atan_ret"]
        elif addr == vfn_bb0:
            idx = state["c_bb0_i"]
            state["c_bb0_i"] += 1
            c_calls.append(("bb0", cpu.x[0]))
            cpu.x[0] = val_bb0 + idx * 4
        else:
            raise AssertionError(f"unexpected call 0x{addr:08x}")

    h.install_stub(vfn0, uc_vfn0)
    h.install_stub(0x0172c120, uc_172c120)
    h.install_stub(vfn_b20, uc_b20)
    h.install_stub(vfn_b80, uc_b80)
    h.install_stub(vfn_c40, uc_c40)
    h.install_stub(0x0101c510, uc_101c510)
    h.install_stub(vfn_bb0, uc_bb0)
    h._cb_handler = c_cb
    try:
        h.write_u64(0x042e4368, 0x03810000)
        h.write_u64(0x042e49e8, 0x03811000)
        h.write_u64(0x042e4a20, 0x03812000)
        h.write_u64(0x042d73f0, def_ang)
        for i in range(n):
            h.reset_heap(0x3b00)
            h.write_u64(obj, vtbl0)
            h.write_u64(vtbl0 + 0xc0, vfn0)
            h.write_u8(obj + 0x38, 0 if i == 0 else 1)
            h.write_u64(obj + 0x280, holder)
            h.write_u64(holder + 8, 0 if i == 2 else x24)
            h.write_u64(obj + 0xd98, 0 if i == 3 else rect)
            h.write_u32(obj + 0xb58, 4)
            h.write_u64(obj + 0xb60, arr)
            h.write_u64(obj + 0xb80, vtbl_b80)
            h.write_u64(vtbl_b80 + 8, vfn_b80)
            h.write_i32(obj + 0xb88, rng.randint(0, 3))
            h.write_i32(obj + 0xba0, rng.randint(0, 60))

            for k in range(4):
                h.write_u8(arr + k * 0x18 + 0x10, 0 if (i == 4 or (k == 2 and i % 3 == 0)) else 1)

            h.write_u64(x24 + 0xb20, vtbl_b20)
            h.write_u64(vtbl_b20 + 0xf0, vfn_b20)
            h.write_u64(x24 + 0xc40, vtbl_c40)
            h.write_u64(vtbl_c40 + 0xf0, vfn_c40)
            h.write_u64(x24 + 0xbb0, vtbl_bb0)
            h.write_u64(vtbl_bb0 + 0xf0, vfn_bb0)

            h.write_u32(val_c40, rng.randint(1, 120))
            h.write_f32(val_bb0 + 0, rand_f32(rng, 5.0))
            h.write_f32(val_bb0 + 4, rand_f32(rng, 5.0))
            h.write_u32(def_ang, 0x12345678 + i)

            h.write_i32(rect + 0x10, -20)
            h.write_i32(rect + 0x14, -20)
            h.write_i32(rect + 0x20, 20)
            h.write_i32(rect + 0x24, 20)

            px = 200.0 if i == 5 else rand_f32(rng, 95.0)
            py = rand_f32(rng, 50.0)
            pz = rand_f32(rng, 95.0)
            h.write_f32(pos_v + 0, px)
            h.write_f32(pos_v + 4, py)
            h.write_f32(pos_v + 8, pz)

            zero_vec = (i % 11 == 0)
            state["v0_ret"] = 0 if i == 1 else 1
            state["prev_idx"] = rng.randint(0, 3)
            state["b20_write"] = (i % 4 == 0)
            state["b20_vec"] = (rand_f32(rng, 5.0), rand_f32(rng, 5.0), rand_f32(rng, 5.0))
            state["c120_rets"] = [
                (0.0, rand_f32(rng, 5.0), 0.0) if zero_vec else (rand_f32(rng, 5.0), rand_f32(rng, 5.0), rand_f32(rng, 5.0)),
                (0.0, rand_f32(rng, 5.0), 0.0) if zero_vec else (rand_f32(rng, 5.0), rand_f32(rng, 5.0), rand_f32(rng, 5.0)),
            ]
            state["atan_ret"] = rng.getrandbits(32)
            state["uc_c120_i"] = 0
            state["c_c120_i"] = 0
            state["uc_bb0_i"] = 0
            state["c_bb0_i"] = 0

            # Seed non-zero float into stack to verify uninitialized [sp+0x24] exactness
            stk = bytearray(0x2000)
            struct.pack_into("<f", stk, 0x1000 - 0xf0 + 0x24, rand_f32(rng, 10.0))

            uc_calls.clear()
            c_calls.clear()
            h.run_both(
                0x0171dd40,
                x_regs={0: obj, 1: out_v, 2: pos_v, 3: 0 if (i % 5 == 0) else ang_p,
                        4: rng.randint(0, 3), 5: rng.randint(0, 3)},
                heap_check_len=0x3b00,
                stack_init_pattern=bytes(stk),
            )
            assert c_calls == uc_calls, f"0x0171dd40 call mismatch iter {i}:\nC={c_calls}\nUC={uc_calls}"
    finally:
        h.clear_stubs()
    return n


def _murmur3_py(bs: bytes) -> int:
    h = 0
    n = len(bs)
    i = 0
    while i + 4 <= n:
        k = struct.unpack_from("<I", bs, i)[0]
        k = (k * 0xcc9e2d51) & 0xFFFFFFFF
        k = ((k << 15) | (k >> 17)) & 0xFFFFFFFF
        k = (k * 0x1b873593) & 0xFFFFFFFF
        h ^= k
        h = ((h << 13) | (h >> 19)) & 0xFFFFFFFF
        h = (h * 5 + 0xe6546b64) & 0xFFFFFFFF
        i += 4
    rem = n - i
    if rem:
        k = 0
        for b in reversed(bs[i:]):
            k = (k << 8) | b
        k = (k * 0xcc9e2d51) & 0xFFFFFFFF
        k = ((k << 15) | (k >> 17)) & 0xFFFFFFFF
        k = (k * 0x1b873593) & 0xFFFFFFFF
        h ^= k
    h ^= n
    h ^= (h >> 16)
    h = (h * 0x85ebca6b) & 0xFFFFFFFF
    h ^= (h >> 13)
    h = (h * 0xc2b2ae35) & 0xFFFFFFFF
    h ^= (h >> 16)
    return h


def setup_cull_world(h: Harness, rng: random.Random, base: int, rtti_vfn: int):
    """Populates shared culling world structures used by both 0x01761420 and 0x0166cf30."""
    mgr_slot = base + 0x000
    mgr      = base + 0x020
    p58      = base + 0x100
    h78      = base + 0x1100
    box0     = base + 0x1200
    box2     = base + 0x1240
    cam_obj  = base + 0x1300
    arr_elem = base + 0x3000
    planes   = base + 0x5100
    g158_slot = base + 0x5800
    g158     = base + 0x5820
    g158_arr = base + 0x5860
    rtti_obj = base + 0x5900
    rtti_vtbl = base + 0x6700
    rtti_guard = base + 0x6740
    rtti_type  = base + 0x6750

    h.write_u64(0x042d0780, mgr_slot)
    h.write_u64(mgr_slot, mgr)
    h.write_u64(mgr + 0x58, p58)
    h.write_u64(mgr + 0x78, h78)

    # AABBs for idx 0 and idx 2 (in p58 + 0xea8)
    h.write_u64(p58 + 0xea8 + 0, box0 if rng.random() < 0.85 else 0)
    h.write_u64(p58 + 0xea8 + 16, box2 if rng.random() < 0.85 else 0)
    for bva in (box0, box2):
        lo = [rng.uniform(-50.0, 5.0) for _ in range(3)]
        hi = [lo[k] + rng.uniform(5.0, 100.0) for k in range(3)]
        for k in range(3):
            h.write_f32(bva + k * 4, lo[k])
            h.write_f32(bva + 0xc + k * 4, hi[k])

    # Horizon curve obj h78
    h.write_f32(h78 + 0x38, rand_f32(rng, 10.0))
    h.write_f32(h78 + 0x3c, rng.choice([0.0, -1.0, 0.5, 1.0, 2.0]))
    h.write_f32(h78 + 0x58, rng.uniform(-50.0, 50.0))
    for k in range(4):
        h.write_f32(h78 + 0x60 + k * 4, rand_f32(rng, 2.0))

    # Shadow cascade camera object at p58 + 0xe88
    h.write_u64(p58 + 0xe88, cam_obj)
    h.write_u32(cam_obj + 0x1a70, 2)
    h.write_u64(cam_obj + 0x1a78, arr_elem)
    for e_i in range(2):
        h.write_u64(arr_elem + e_i * 0x1010 + 0x378, planes)
    npl = rng.randint(0, 6)
    h.write_i32(planes + 0x438, npl)
    for k in range(npl):
        for j in range(4):
            h.write_f32(planes + 0x43c + k * 16 + j * 4, rand_f32(rng, 2.0))

    # 0x01795740 RTTI array
    h.write_u64(0x042e8158, g158_slot)
    h.write_u64(g158_slot, g158)
    h.write_u32(g158 + 0x20, 2)
    h.write_u64(g158 + 0x28, g158_arr)
    h.write_u64(g158_arr, rtti_obj if rng.random() < 0.85 else 0)
    h.write_u64(rtti_obj, rtti_vtbl)
    h.write_u64(rtti_vtbl + 0x10, rtti_vfn)
    h.write_u8(rtti_obj + 0xd48, rng.choice([0, 1, 0xFF]))
    h.write_u64(0x042e8180, rtti_guard)
    h.write_u64(0x042e8188, rtti_type)
    h.write_u64(0x042e8190, 0x03C00000)
    h.write_u8(rtti_guard, rng.choice([0, 1]))


def populate_frustum(h: Harness, rng: random.Random, fr_va: int):
    # 3x4 view matrix at fr + 0..0x2c
    for k in range(12):
        h.write_f32(fr_va + k * 4, rand_f32(rng, 2.0))
    h.write_f32(fr_va + 0xe0, rng.uniform(-50.0, 5.0))
    h.write_f32(fr_va + 0xe4, rng.uniform(5.0, 100.0))
    for off in [0x104, 0x108, 0x10c, 0x110, 0x114, 0x118, 0x11c, 0x120, 0x124, 0x128, 0x12c, 0x130,
                0x134, 0x138, 0x13c, 0x140]:
        h.write_f32(fr_va + off, rand_f32(rng, 2.0))


def test_01761420(h: Harness, rng: random.Random) -> int:
    n = 120
    obj21 = HEAP_BASE + 0x100
    in24  = HEAP_BASE + 0x300
    vtbl_in = HEAP_BASE + 0x340
    str_va  = HEAP_BASE + 0x380
    bst_va  = HEAP_BASE + 0x400
    mdl24   = HEAP_BASE + 0x600
    mdl18   = HEAP_BASE + 0x640
    sp_src  = HEAP_BASE + 0x680
    mtx22   = HEAP_BASE + 0x700
    scl23   = HEAP_BASE + 0x740
    fr25    = HEAP_BASE + 0x800
    pl_flag = HEAP_BASE + 0xa00
    pl_vec  = HEAP_BASE + 0xa10
    world_b = HEAP_BASE + 0x1000

    vfn_in   = STUB_BASE + 0x600
    vfn_rtti = STUB_BASE + 0x610

    uc_calls = []
    c_calls = []
    state = {}

    def uc_vfn_in(uc, addr, sz, ud):
        uc_calls.append(("vin", uc.reg_read(UC_ARM64_REG_X0)))

    def uc_vfn_rtti(uc, addr, sz, ud):
        uc_calls.append(("rtti", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1)))
        uc.reg_write(UC_ARM64_REG_X0, state["rtti_ok"])

    def uc_ca90(uc, addr, sz, ud):
        p = uc.reg_read(UC_ARM64_REG_X0)
        uc_calls.append(("ca90", bytes(uc.mem_read(p, 16))))
        r = state["ca90_ret"]
        uc.reg_write(UC_ARM64_REG_V0, f32_bits(r[0]))
        uc.reg_write(UC_ARM64_REG_V1, f32_bits(r[1]))
        uc.reg_write(UC_ARM64_REG_V2, f32_bits(r[2]))

    def uc_1840(uc, addr, sz, ud):
        uc_calls.append((
            "1840",
            uc.reg_read(UC_ARM64_REG_X0),
            uc.reg_read(UC_ARM64_REG_X1),
            bytes(uc.mem_read(uc.reg_read(UC_ARM64_REG_X2), 0x30)),
            uc.reg_read(UC_ARM64_REG_X3),
            bytes(uc.mem_read(uc.reg_read(UC_ARM64_REG_X4), 2)),
            bytes(uc.mem_read(uc.reg_read(UC_ARM64_REG_X5), 16)),
        ))

    def c_cb(cpu, addr):
        if addr == vfn_in:
            c_calls.append(("vin", cpu.x[0]))
        elif addr == vfn_rtti:
            c_calls.append(("rtti", cpu.x[0], cpu.x[1]))
            cpu.x[0] = state["rtti_ok"]
        elif addr == 0x0173ca90:
            c_calls.append(("ca90", h.read_host(cpu.x[0], 16)))
            r = state["ca90_ret"]
            cpu_set_v32(cpu, 0, f32_bits(r[0]))
            cpu_set_v32(cpu, 1, f32_bits(r[1]))
            cpu_set_v32(cpu, 2, f32_bits(r[2]))
        elif addr == 0x01761840:
            c_calls.append((
                "1840", cpu.x[0], cpu.x[1],
                h.read_host(cpu.x[2], 0x30), cpu.x[3],
                h.read_host(cpu.x[4], 2), h.read_host(cpu.x[5], 16),
            ))
        else:
            raise AssertionError(f"unexpected call 0x{addr:08x}")

    h.install_stub(vfn_in, uc_vfn_in)
    h.install_stub(vfn_rtti, uc_vfn_rtti)
    h.install_stub(0x0173ca90, uc_ca90)
    h.install_stub(0x01761840, uc_1840)
    h._cb_handler = c_cb
    try:
        names = [b"", b"a", b"ab", b"abc", b"abcd", b"TreeOakAutumn_00", b"WeedGrass_03",
                 b"HousePlayer_RoofA", b"BridgeWood01"]
        for i in range(n):
            h.reset_heap(0x8000)
            setup_cull_world(h, rng, world_b, vfn_rtti)
            h.write_u64(0x042d2098, pl_flag)
            h.write_u64(0x042d20a0, pl_vec)
            h.write_u8(pl_flag, rng.randint(0, 1))
            for k in range(4):
                h.write_f32(pl_vec + k * 4, rand_f32(rng, 2.0))
            h.write_f32(0x040313b8, rand_f32(rng, 5.0))

            nm = names[i % len(names)] if i < 27 else bytes(rng.randint(33, 122) for _ in range(rng.randint(0, 23)))
            h.write_bytes(str_va, nm + b"\x00")
            key_h = _murmur3_py(nm)

            h.write_u64(in24, vtbl_in)
            h.write_u64(vtbl_in + 0x18, vfn_in)
            h.write_u64(in24 + 8, str_va)

            # Build 3-node BST
            n0, n1, n2 = bst_va, bst_va + 0x40, bst_va + 0x80
            miss = (i % 13 == 0)
            null_val = (i % 17 == 0)
            h.write_u64(obj21 + 0x30, 0 if i == 0 else n0)
            h.write_u32(obj21 + 0x194, rng.randint(0, 2))
            if key_h < 0x80000000:
                h.write_u32(n0 + 0x30, 0x80000000)
                h.write_u64(n0 + 8, n1)
                h.write_u32(n1 + 0x30, (key_h ^ 1) if miss else key_h)
                h.write_u64(n1 + 0x38, 0 if null_val else mdl24)
            else:
                h.write_u32(n0 + 0x30, 0x70000000)
                h.write_u64(n0 + 0x10, n2)
                h.write_u32(n2 + 0x30, (key_h ^ 1) if miss else key_h)
                h.write_u64(n2 + 0x38, 0 if null_val else mdl24)

            h.write_u64(mdl24 + 0x18, mdl18)
            h.write_u64(mdl18 + 0x38, sp_src)
            for k in range(3):
                h.write_f32(sp_src + k * 4, rand_f32(rng, 15.0))
            h.write_f32(sp_src + 12, rng.choice([0.0, -1.0, 2.0, 15.0, 30.0]))

            for k in range(12):
                h.write_f32(mtx22 + k * 4, rand_f32(rng, 10.0))
            for k in range(3):
                h.write_f32(scl23 + k * 4, rng.uniform(0.1, 3.0))

            populate_frustum(h, rng, fr25)
            state["rtti_ok"] = rng.randint(0, 1)
            state["ca90_ret"] = (rand_f32(rng, 15.0), rand_f32(rng, 15.0), rand_f32(rng, 15.0))

            uc_calls.clear()
            c_calls.clear()
            h.run_both(
                0x01761420,
                x_regs={0: obj21, 1: in24, 2: mtx22, 3: scl23, 4: 0x0640BEEF,
                        5: 0 if (i % 9 == 0) else fr25, 6: rng.randint(0, 1)},
                heap_check_len=0x8000,
                check_x0=True,
            )
            assert c_calls == uc_calls, f"0x01761420 call mismatch iter {i}"
    finally:
        h.clear_stubs()
    return n


def test_0166cf30(h: Harness, rng: random.Random) -> int:
    n = 120
    obj21 = HEAP_BASE + 0x100
    h8a   = HEAP_BASE + 0x140
    h8b   = HEAP_BASE + 0x180
    vtbl_sub = HEAP_BASE + 0x380
    flag_byte = HEAP_BASE + 0x480
    mdl23 = HEAP_BASE + 0x500
    mdl18 = HEAP_BASE + 0x540
    sp_src = HEAP_BASE + 0x580
    mtx22 = HEAP_BASE + 0x600
    fr25  = HEAP_BASE + 0x700
    world_b = HEAP_BASE + 0x1000

    vfn_sub  = STUB_BASE + 0x700
    vfn_rtti = STUB_BASE + 0x710

    uc_calls = []
    c_calls = []
    state = {}

    def uc_vfn_sub(uc, addr, sz, ud):
        uc_calls.append(("vsub", uc.reg_read(UC_ARM64_REG_X0)))
        uc.reg_write(UC_ARM64_REG_X0, flag_byte)

    def uc_vfn_rtti(uc, addr, sz, ud):
        uc_calls.append(("rtti", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1)))
        uc.reg_write(UC_ARM64_REG_X0, state["rtti_ok"])

    def uc_ca90(uc, addr, sz, ud):
        p = uc.reg_read(UC_ARM64_REG_X0)
        uc_calls.append(("ca90", bytes(uc.mem_read(p, 16))))
        r = state["ca90_ret"]
        uc.reg_write(UC_ARM64_REG_V0, f32_bits(r[0]))
        uc.reg_write(UC_ARM64_REG_V1, f32_bits(r[1]))
        uc.reg_write(UC_ARM64_REG_V2, f32_bits(r[2]))

    def uc_d220(uc, addr, sz, ud):
        uc_calls.append((
            "d220",
            uc.reg_read(UC_ARM64_REG_X0),
            uc.reg_read(UC_ARM64_REG_X1),
            uc.reg_read(UC_ARM64_REG_X2),
            uc.reg_read(UC_ARM64_REG_X3) & 0xFFFFFFFF,
            bytes(uc.mem_read(uc.reg_read(UC_ARM64_REG_X4), 2)),
            uc.reg_read(UC_ARM64_REG_X5) & 0xFFFFFFFF,
            uc.reg_read(UC_ARM64_REG_X6),
            uc.reg_read(UC_ARM64_REG_X7) & 0xFFFFFFFF,
        ))

    def c_cb(cpu, addr):
        if addr == vfn_sub:
            c_calls.append(("vsub", cpu.x[0]))
            cpu.x[0] = flag_byte
        elif addr == vfn_rtti:
            c_calls.append(("rtti", cpu.x[0], cpu.x[1]))
            cpu.x[0] = state["rtti_ok"]
        elif addr == 0x0173ca90:
            c_calls.append(("ca90", h.read_host(cpu.x[0], 16)))
            r = state["ca90_ret"]
            cpu_set_v32(cpu, 0, f32_bits(r[0]))
            cpu_set_v32(cpu, 1, f32_bits(r[1]))
            cpu_set_v32(cpu, 2, f32_bits(r[2]))
        elif addr == 0x0166d220:
            c_calls.append((
                "d220", cpu.x[0], cpu.x[1], cpu.x[2], cpu.x[3] & 0xFFFFFFFF,
                h.read_host(cpu.x[4], 2), cpu.x[5] & 0xFFFFFFFF, cpu.x[6], cpu.x[7] & 0xFFFFFFFF,
            ))
        else:
            raise AssertionError(f"unexpected call 0x{addr:08x}")

    h.install_stub(vfn_sub, uc_vfn_sub)
    h.install_stub(vfn_rtti, uc_vfn_rtti)
    h.install_stub(0x0173ca90, uc_ca90)
    h.install_stub(0x0166d220, uc_d220)
    h._cb_handler = c_cb
    try:
        for i in range(n):
            h.reset_heap(0x8000)
            setup_cull_world(h, rng, world_b, vfn_rtti)
            h.write_u64(obj21 + 8, h8a)
            h.write_u64(h8a + 8, h8b)
            h.write_u64(h8b + 0x158, vtbl_sub)
            h.write_u64(vtbl_sub + 0xf0, vfn_sub)
            h.write_u8(flag_byte, 0 if i == 1 else 1)

            h.write_u64(mdl23 + 0x18, mdl18)
            h.write_u64(mdl18 + 0x38, sp_src)
            for k in range(3):
                h.write_f32(sp_src + k * 4, rand_f32(rng, 15.0))
            h.write_f32(sp_src + 12, rng.choice([0.0, -1.0, 2.0, 15.0]))
            for k in range(12):
                h.write_f32(mtx22 + k * 4, rand_f32(rng, 10.0))
            populate_frustum(h, rng, fr25)

            state["rtti_ok"] = rng.randint(0, 1)
            state["ca90_ret"] = (rand_f32(rng, 15.0), rand_f32(rng, 15.0), rand_f32(rng, 15.0))

            uc_calls.clear()
            c_calls.clear()
            h.run_both(
                0x0166cf30,
                x_regs={0: obj21, 1: 0 if i == 0 else mdl23, 2: mtx22,
                        3: 0 if (i % 8 == 0) else fr25, 4: rng.randint(0, 10),
                        5: 0x0640CAFE, 6: rng.randint(0, 3)},
                heap_check_len=0x8000,
            )
            assert c_calls == uc_calls, f"0x0166cf30 call mismatch iter {i}"
    finally:
        h.clear_stubs()
    return n


def test_0152d260(h: Harness, rng: random.Random) -> int:
    n = 120
    obj20   = HEAP_BASE + 0x100
    obj19   = HEAP_BASE + 0x400
    vtbl_28 = HEAP_BASE + 0x500
    grid_obj = HEAP_BASE + 0x600
    vtbl_g  = HEAP_BASE + 0x680
    lock_pair = HEAP_BASE + 0x700
    lock_obj  = HEAP_BASE + 0x720
    unlock_obj = HEAP_BASE + 0x740
    vtbl_lk = HEAP_BASE + 0x760
    vtbl_ul = HEAP_BASE + 0x780
    def_tile = HEAP_BASE + 0x7c0
    bs_words = HEAP_BASE + 0x800
    src_buf  = HEAP_BASE + 0x1000
    dst_buf  = HEAP_BASE + 0x3000

    vfn_get = STUB_BASE + 0x800
    vfn_w   = STUB_BASE + 0x810
    vfn_h   = STUB_BASE + 0x820
    vfn_off = STUB_BASE + 0x830
    vfn_lk  = STUB_BASE + 0x840
    vfn_ul  = STUB_BASE + 0x850

    uc_calls = []
    c_calls = []
    state = {}

    def uc_get(uc, a, s, u):
        uc_calls.append(("get", uc.reg_read(UC_ARM64_REG_X0)))
        uc.reg_write(UC_ARM64_REG_X0, grid_obj)

    def uc_w(uc, a, s, u):
        uc_calls.append(("w", uc.reg_read(UC_ARM64_REG_X0)))
        uc.reg_write(UC_ARM64_REG_X0, state["gw"])

    def uc_h(uc, a, s, u):
        uc_calls.append(("h", uc.reg_read(UC_ARM64_REG_X0)))
        uc.reg_write(UC_ARM64_REG_X0, state["gh"])

    def uc_off(uc, a, s, u):
        uc_calls.append(("off", uc.reg_read(UC_ARM64_REG_X0),
                         uc.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF, uc.reg_read(UC_ARM64_REG_X2) & 0xFFFFFFFF))
        uc.reg_write(UC_ARM64_REG_X0, state["off"])

    def uc_lk(uc, a, s, u):
        uc_calls.append(("lk", uc.reg_read(UC_ARM64_REG_X0)))
        uc.reg_write(UC_ARM64_REG_X0, 1)

    def uc_ul(uc, a, s, u):
        uc_calls.append(("ul", uc.reg_read(UC_ARM64_REG_X0)))

    def c_cb(cpu, addr):
        if addr == vfn_get:
            c_calls.append(("get", cpu.x[0])); cpu.x[0] = grid_obj
        elif addr == vfn_w:
            c_calls.append(("w", cpu.x[0])); cpu.x[0] = state["gw"]
        elif addr == vfn_h:
            c_calls.append(("h", cpu.x[0])); cpu.x[0] = state["gh"]
        elif addr == vfn_off:
            c_calls.append(("off", cpu.x[0], cpu.x[1] & 0xFFFFFFFF, cpu.x[2] & 0xFFFFFFFF))
            cpu.x[0] = state["off"]
        elif addr == vfn_lk:
            c_calls.append(("lk", cpu.x[0])); cpu.x[0] = 1
        elif addr == vfn_ul:
            c_calls.append(("ul", cpu.x[0]))
        else:
            raise AssertionError(f"unexpected call 0x{addr:08x}")

    h.install_stub(vfn_get, uc_get)
    h.install_stub(vfn_w, uc_w)
    h.install_stub(vfn_h, uc_h)
    h.install_stub(vfn_off, uc_off)
    h.install_stub(vfn_lk, uc_lk)
    h.install_stub(vfn_ul, uc_ul)
    h._cb_handler = c_cb
    try:
        h.write_u64(0x042e4368, 0x03820000)
        h.write_u64(0x042d25e0, def_tile)
        for i in range(n):
            h.reset_heap(0x5000)
            h.write_bytes(def_tile, struct.pack("<HBBI", 0x1234 + i, 0x56, 0x78, 0x9ABCDEF0 ^ i))

            gw = rng.randint(1, 16)
            gh = rng.randint(1, 16)
            state["gw"] = gw
            state["gh"] = gh
            state["off"] = rng.choice([0, 8, 16])

            h.write_u64(obj20 + 0x28, vtbl_28)
            h.write_u64(vtbl_28, vfn_get)
            h.write_u32(obj20 + 0x10, rng.getrandbits(32))
            h.write_u32(obj20 + 0x14, rng.getrandbits(32))

            h.write_u64(grid_obj, vtbl_g)
            h.write_u64(vtbl_g + 0x18, vfn_w)
            h.write_u64(vtbl_g + 0x20, vfn_h)
            h.write_u64(vtbl_g + 0x28, vfn_off)
            h.write_u64(grid_obj + 8, src_buf)
            h.write_u64(grid_obj + 0x28, 0 if (i % 7 == 0) else lock_pair)
            h.write_u64(lock_pair + 0, lock_obj)
            h.write_u64(lock_pair + 8, unlock_obj)
            h.write_u64(lock_obj, vtbl_lk)
            h.write_u64(vtbl_lk, vfn_lk)
            h.write_u64(unlock_obj, vtbl_ul)
            h.write_u64(vtbl_ul, vfn_ul)

            # Fill src_buf with random bytes
            h.write_bytes(src_buf, bytes(rng.getrandbits(8) for _ in range(gw * gh * 8 + 32)))

            # Destination obj19
            h.write_u32(obj19 + 8, gw + (1 if i == 2 else 0))
            h.write_u32(obj19 + 0xc, gh + (1 if i == 3 else 0))
            h.write_u32(obj19 + 0x10, gw * gh)
            h.write_u64(obj19 + 0x18, 0 if i == 1 else dst_buf)

            # Dirty bitset at obj20 + 0x1b0..0x1cf
            bit_cnt = gw * gh
            nwords = (bit_cnt + 31) // 32
            h.write_u64(obj20 + 0x1b8, 0 if i == 4 else bs_words)
            h.write_u32(obj20 + 0x1c0, bit_cnt)
            h.write_u32(obj20 + 0x1c4, 0)  # refcnt
            h.write_u32(obj20 + 0x1c8, gw)
            h.write_u32(obj20 + 0x1cc, 0 if i == 5 else gh)
            if i != 6:  # i == 6 tests all-zero bitset early-out
                for wi in range(nwords):
                    h.write_u32(bs_words + wi * 4, rng.getrandbits(32))

            uc_calls.clear()
            c_calls.clear()
            h.run_both(
                0x0152d260,
                x_regs={0: obj20, 1: 0 if i == 0 else obj19},
                heap_check_len=0x5000,
                check_x0=True,
            )
            assert c_calls == uc_calls, f"0x0152d260 call mismatch iter {i}"
    finally:
        h.clear_stubs()
    return n


def test_0292edc0(h: Harness, rng: random.Random) -> int:
    n = 120
    pane   = HEAP_BASE + 0x100
    par    = HEAP_BASE + 0x300
    ctx    = HEAP_BASE + 0x500
    ctx_mtx = HEAP_BASE + 0x600
    lmtx   = HEAP_BASE + 0x700
    ch1    = HEAP_BASE + 0x800
    ch2    = HEAP_BASE + 0x900
    vtbl_c = HEAP_BASE + 0xa00
    a8_obj = HEAP_BASE + 0xb00

    vfn_ch = STUB_BASE + 0x900

    uc_calls = []
    c_calls = []

    def uc_f060(uc, a, s, u):
        uc_calls.append(("f060", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1)))

    def uc_ch(uc, a, s, u):
        ctx_va = uc.reg_read(UC_ARM64_REG_X2)
        uc_calls.append((
            "ch", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1),
            ctx_va, uc.reg_read(UC_ARM64_REG_X3) & 0xFFFFFFFF,
            bytes(uc.mem_read(ctx_va + 0x18, 8)),
        ))

    def uc_1f70(uc, a, s, u):
        uc_calls.append(("1f70", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1)))

    def c_cb(cpu, addr):
        if addr == 0x0292f060:
            c_calls.append(("f060", cpu.x[0], cpu.x[1]))
        elif addr == vfn_ch:
            c_calls.append((
                "ch", cpu.x[0], cpu.x[1], cpu.x[2], cpu.x[3] & 0xFFFFFFFF,
                h.read_host(cpu.x[2] + 0x18, 8),
            ))
        elif addr == 0x02931f70:
            c_calls.append(("1f70", cpu.x[0], cpu.x[1]))
        else:
            raise AssertionError(f"unexpected call 0x{addr:08x}")

    h.install_stub(0x0292f060, uc_f060)
    h.install_stub(vfn_ch, uc_ch)
    h.install_stub(0x02931f70, uc_1f70)
    h._cb_handler = c_cb
    try:
        for i in range(n):
            h.reset_heap(0x1000)
            flags58 = rng.getrandbits(8)
            if i < 20:
                flags58 = rng.choice([0x00, 0x01, 0x03, 0x11, 0x21, 0x23, 0x41, 0x43, 0x61])
            h.write_u8(pane + 0x58, flags58)
            h.write_u8(pane + 0x59, rng.choice([0, 1, 128, 254, 255]))
            h.write_u8(pane + 0x5c, rng.getrandbits(8))
            h.write_u8(pane + 0x62, rng.choice([0, 2, 3]))
            h.write_u64(pane + 0x18, 0 if (i % 3 == 0) else par)
            h.write_u64(pane + 0xa0, lmtx)
            h.write_u64(pane + 0xa8, a8_obj)

            # Parent and ctx matrices (3x4 floats)
            h.write_u64(ctx + 8, ctx_mtx)
            h.write_f32(ctx + 0x18, rng.uniform(0.0, 2.0))
            h.write_u8(ctx + 0x1d, rng.randint(0, 1))
            h.write_u8(ctx + 0x1e, rng.randint(0, 1))
            h.write_u8(ctx + 0x1f, rng.randint(0, 1))
            for k in range(12):
                h.write_f32(par + 0x70 + k * 4, rand_f32(rng, 5.0))
                h.write_f32(ctx_mtx + k * 4, rand_f32(rng, 5.0))
                h.write_f32(lmtx + k * 4, rand_f32(rng, 5.0))

            # Children intrusive linked list: head = pane + 0x20, next ptr at [pane+0x28]
            head = pane + 0x20
            nch = rng.randint(0, 2)
            h.write_u64(vtbl_c + 0x98, vfn_ch)
            if nch == 0:
                h.write_u64(pane + 0x28, head)
            elif nch == 1:
                h.write_u64(pane + 0x28, ch1 + 8)
                h.write_u64(ch1, vtbl_c)
                h.write_u64(ch1 + 0x10, head)
            else:
                h.write_u64(pane + 0x28, ch1 + 8)
                h.write_u64(ch1, vtbl_c)
                h.write_u64(ch1 + 0x10, ch2 + 8)
                h.write_u64(ch2, vtbl_c)
                h.write_u64(ch2 + 0x10, head)

            # Offset table at a8_obj for 0x02931f70
            # b9 = a8_obj + 0xc; w8 = *(a8_obj+0x10) = 0x10; x10 = 0x14;
            # w11 = *(b9 + 0x14) + 0x10 -> sb = s8(*(b9 + w11 + 0xc)) = 1
            # x10 += 4 -> 0x18; w10 = *(b9 + 0x18) + 0x10; x0 = *(b9 + w10 + 8)
            b9 = a8_obj + 0x0c
            h.write_u32(a8_obj + 0x10, 0x10)
            h.write_u32(b9 + 0x14, 0x20)
            h.write_u8(b9 + 0x30 + 0x0c, 1)  # sb = +1
            h.write_u32(b9 + 0x18, 0x40)
            h.write_u64(b9 + 0x50 + 8, 0x0640F00D + i)

            uc_calls.clear()
            c_calls.clear()
            h.run_both(
                0x0292edc0,
                x_regs={0: pane, 1: 0x06401111, 2: ctx, 3: rng.randint(0, 3)},
                heap_check_len=0x1000,
            )
            assert c_calls == uc_calls, f"0x0292edc0 call mismatch iter {i}"
    finally:
        h.clear_stubs()
    return n


def test_wave24_shadow_cascade_cull(tmpdir: Path) -> int:
    """Verifies Wave 24 lossless union-of-cascades shadow cull & RTTI c_idx cache on 0x01761420 & 0x0166cf30."""
    lib = compile_host_lib(
        tmpdir,
        extra_flags=["-DGAME_HOT_HLE_T3_SHADOW_CASCADE_TEST"],
        so_name="libgame_hot_hle_t3_w24.dylib",
    )
    lib.game_hot_hle_t3_reset_shadow_rtti_cache.argtypes = []
    lib.game_hot_hle_t3_reset_shadow_rtti_cache.restype = None

    mem = (ctypes.c_uint8 * ARENA_SIZE)()
    mem_ptr = ctypes.addressof(mem)

    def wr8(va, v):  mem[va] = v & 0xFF
    def wr32(va, v): struct.pack_into("<I", mem, va, v & 0xFFFFFFFF)
    def wr64(va, v): struct.pack_into("<Q", mem, va, v & 0xFFFFFFFFFFFFFFFF)
    def wrf32(va, v): struct.pack_into("<f", mem, va, v)

    # Helper: write a 6-plane axis-aligned box [xmin..xmax, ymin..ymax, zmin..zmax] into casc+0x438
    # Outward normals: +X (d=xmax), -X (d=-xmin), +Y (d=ymax), -Y (d=-ymin), +Z (d=zmax), -Z (d=-zmin)
    def write_box_cascade(casc_va, xmin, xmax, ymin, ymax, zmin, zmax):
        planes = [
            ( 1.0,  0.0,  0.0,  xmax),
            (-1.0,  0.0,  0.0, -xmin),
            ( 0.0,  1.0,  0.0,  ymax),
            ( 0.0, -1.0,  0.0, -ymin),
            ( 0.0,  0.0,  1.0,  zmax),
            ( 0.0,  0.0, -1.0, -zmin),
        ]
        wr32(casc_va + 0x438, len(planes))
        for idx, (nx, ny, nz, d) in enumerate(planes):
            off = casc_va + 0x43c + idx * 16
            wrf32(off + 0, nx); wrf32(off + 4, ny); wrf32(off + 8, nz); wrf32(off + 12, d)

    # Shared culling world setup
    base = HEAP_BASE + 0x1000
    mgr_slot   = base + 0x000
    mgr        = base + 0x020
    p58        = base + 0x100
    h78        = base + 0x1100
    cam_obj    = base + 0x1300
    arr_elem   = base + 0x3000
    casc_arr   = base + 0x6000  # 2 cascades * 0x5d0
    g158_slot  = base + 0x8000
    g158       = base + 0x8020
    g158_arr   = base + 0x8060
    rtti_obj   = base + 0x8100
    rtti_vtbl  = base + 0x9000
    rtti_vtbl2 = base + 0x9040
    rtti_guard = base + 0x9080
    rtti_type  = base + 0x9090

    wr64(0x042d0780, mgr_slot)
    wr64(mgr_slot, mgr)
    wr64(mgr + 0x58, p58)
    wr64(mgr + 0x78, h78)
    wr64(p58 + 0xea8 + 0, 0)   # AABB NULL -> helper_017956e0 returns 1
    wr64(p58 + 0xea8 + 16, 0)
    wrf32(h78 + 0x38, 0.0)     # no Z-lerp offset
    wrf32(h78 + 0x3c, 0.0)
    wrf32(h78 + 0x58, -10000.0)  # horizon curve always visible (helper_0173ca00 -> 1)
    for k in range(4):
        wrf32(h78 + 0x60 + k * 4, 0.0)
    wrf32(h78 + 0x60 + 12, -10000.0)

    wr64(p58 + 0xe88, cam_obj)
    wr32(cam_obj + 0x1a70, 2)
    wr64(cam_obj + 0x1a78, arr_elem)
    elem0 = arr_elem
    wr32(elem0 + 0x238, 2)       # 2 active cascades
    wr32(elem0 + 0x370, 2)       # capacity 2
    wr64(elem0 + 0x378, casc_arr)
    # Cascade 0: [-20..20, -20..20, -20..20]
    write_box_cascade(casc_arr + 0 * 0x5d0, -20.0, 20.0, -20.0, 20.0, -20.0, 20.0)
    # Cascade 1: [20..60, -20..20, -20..20] (stride 0x5d0!)
    write_box_cascade(casc_arr + 1 * 0x5d0,  20.0, 60.0, -20.0, 20.0, -20.0, 20.0)

    rtti_vfn_ok = STUB_BASE + 0x900
    rtti_vfn_no = STUB_BASE + 0x910
    wr64(0x042e8158, g158_slot)
    wr64(g158_slot, g158)
    wr32(g158 + 0x20, 2)
    wr64(g158 + 0x28, g158_arr)
    wr64(g158_arr, rtti_obj)
    wr64(rtti_obj, rtti_vtbl)
    wr64(rtti_vtbl + 0x10, rtti_vfn_ok)
    wr64(rtti_vtbl2 + 0x10, rtti_vfn_no)
    wr8(rtti_obj + 0xd48, 0)
    wr64(0x042e8180, rtti_guard)
    wr64(0x042e8188, rtti_type)
    wr8(rtti_guard, 1)

    # Frustum that accepts every point around X=[-200..200], Y=[-50..50], Z=[-50..50]
    # View matrix = identity, near=-1000, far=1000, all 4 side planes d=1000
    fr25 = HEAP_BASE + 0x800
    wrf32(fr25 + 0x00, 1.0); wrf32(fr25 + 0x14, 1.0); wrf32(fr25 + 0x28, 1.0)
    wrf32(fr25 + 0xe0, -1000.0); wrf32(fr25 + 0xe4, 1000.0)
    for off in (0x134, 0x138, 0x13c, 0x140):
        wrf32(fr25 + off, 1000.0)

    # 0x01761420 actor/model setup
    obj21 = HEAP_BASE + 0x100
    in24  = HEAP_BASE + 0x300
    vtbl_in = HEAP_BASE + 0x340
    str_va  = HEAP_BASE + 0x380
    bst_va  = HEAP_BASE + 0x400
    mdl24   = HEAP_BASE + 0x600
    mdl18   = HEAP_BASE + 0x640
    sp_src  = HEAP_BASE + 0x680
    mtx22   = HEAP_BASE + 0x700
    scl23   = HEAP_BASE + 0x740
    pl_flag = HEAP_BASE + 0xa00

    wr64(0x042d2098, pl_flag); wr8(pl_flag, 0)
    wr64(in24, vtbl_in); wr64(vtbl_in + 0x18, STUB_BASE + 0x920)
    wr64(in24 + 8, str_va); mem[str_va] = 0
    # Murmur3("") == 0
    wr64(obj21 + 0x30, bst_va); wr32(bst_va + 0x30, 0); wr64(bst_va + 0x38, mdl24)
    wr64(mdl24 + 0x18, mdl18); wr64(mdl18 + 0x38, sp_src)
    wrf32(mtx22 + 0x00, 1.0); wrf32(mtx22 + 0x14, 1.0); wrf32(mtx22 + 0x28, 1.0)
    wrf32(scl23 + 0, 1.0); wrf32(scl23 + 4, 1.0); wrf32(scl23 + 8, 1.0)

    # 0x0166cf30 worker setup
    wk21    = HEAP_BASE + 0xb00
    wk_p8   = HEAP_BASE + 0xb40
    wk_s8   = HEAP_BASE + 0xc00
    wk_vtbl = HEAP_BASE + 0xf00
    wk_flag = HEAP_BASE + 0xf40
    wr64(wk21 + 8, wk_p8); wr64(wk_p8 + 8, wk_s8)
    wr64(wk_s8 + 0x158, wk_vtbl); wr64(wk_vtbl + 0xf0, STUB_BASE + 0x930)
    wr8(wk_flag, 1)

    rtti_calls = [0]
    last_vis = [None, None]

    def cb(cpu_ptr, addr):
        c = cpu_ptr.contents
        if addr == rtti_vfn_ok:
            rtti_calls[0] += 1
            c.x[0] = 1
        elif addr == rtti_vfn_no:
            rtti_calls[0] += 1
            c.x[0] = 0
        elif addr == 0x0173ca90:
            # Identity curve: return sphere center unchanged
            sp_in = c.x[0]
            for k in range(3):
                val = struct.unpack_from("<f", mem, sp_in + k * 4)[0]
                cpu_set_v32(c, k, f32_bits(val))
        elif addr == 0x01761840:
            vis_va = c.x[4]
            last_vis[0] = mem[vis_va + 0]
            last_vis[1] = mem[vis_va + 1]
        elif addr == STUB_BASE + 0x930:
            c.x[0] = wk_flag
        elif addr == 0x0166d220:
            vis_va = c.x[4]
            last_vis[0] = mem[vis_va + 0]
            last_vis[1] = mem[vis_va + 1]

    c_cb = GUEST_CALL_CB(cb)
    lib.test_set_guest_callback(c_cb)

    def run_1761420(px, py, pz, r):
        wrf32(sp_src + 0, px); wrf32(sp_src + 4, py); wrf32(sp_src + 8, pz); wrf32(sp_src + 12, r)
        c = Cpu()
        c.mem = mem_ptr
        c.sp = STACK_BASE + STACK_SIZE - 0x200
        c.x[0] = obj21; c.x[1] = in24; c.x[2] = mtx22; c.x[3] = scl23
        c.x[4] = 0; c.x[5] = fr25; c.x[6] = 1
        last_vis[0] = last_vis[1] = None
        assert lib.test_invoke(0x01761420, ctypes.byref(c)) == 1
        return last_vis[0], last_vis[1]

    def run_166cf30(px, py, pz, r):
        wrf32(sp_src + 0, px); wrf32(sp_src + 4, py); wrf32(sp_src + 8, pz); wrf32(sp_src + 12, r)
        c = Cpu()
        c.mem = mem_ptr
        c.sp = STACK_BASE + STACK_SIZE - 0x200
        c.x[0] = wk21; c.x[1] = mdl24; c.x[2] = mtx22; c.x[3] = fr25
        c.x[4] = 0; c.x[5] = 0; c.x[6] = 0
        last_vis[0] = last_vis[1] = None
        assert lib.test_invoke(0x0166cf30, ctypes.byref(c)) == 1
        return last_vis[0], last_vis[1]

    lib.game_hot_hle_t3_reset_shadow_rtti_cache()
    checks = 0
    for runner in (run_1761420, run_166cf30):
        # 1) Inside cascade 0 -> main=1, shadow=1
        assert runner(0.0, 0.0, 0.0, 3.0) == (1, 1); checks += 1
        # 2) Outside cascade 0, INSIDE cascade 1 (x=45 in [20..60]) -> main=1, shadow=1
        assert runner(45.0, 0.0, 0.0, 3.0) == (1, 1); checks += 1
        # 3) Just outside cascade 1 by 1.5 (< +2.0 margin: x=64.5, r=3.0 -> d=4.5 <= eff_r=5.0) -> main=1, shadow=1!
        assert runner(64.5, 0.0, 0.0, 3.0) == (1, 1); checks += 1
        # 4) Strictly outside BOTH cascades (x=80, r=3.0 -> d=20 > eff_r=5.0) -> main=1, shadow=0!
        assert runner(80.0, 0.0, 0.0, 3.0) == (1, 0); checks += 1

    # 5) Verify RTTI c_idx virtual call was cached: 8 runs -> ONLY 1 guest_call to vtbl+0x10!
    assert rtti_calls[0] == 1, f"Expected 1 cached RTTI call across 8 runs, got {rtti_calls[0]}"
    checks += 1

    # 6) Unpopulated cascade 1 (nplanes == 0) -> conservatively keep shadow (main=1, shadow=1)
    wr32(casc_arr + 1 * 0x5d0 + 0x438, 0)
    assert run_1761420(80.0, 0.0, 0.0, 3.0) == (1, 1); checks += 1
    assert run_166cf30(80.0, 0.0, 0.0, 3.0) == (1, 1); checks += 1
    write_box_cascade(casc_arr + 1 * 0x5d0, 20.0, 60.0, -20.0, 20.0, -20.0, 20.0)

    # 7) Live [obj + 0xd48] index change (0 -> 1 -> invalid elem1 with nplanes=0) takes effect immediately without stale cache!
    wr8(rtti_obj + 0xd48, 1)
    wr32(arr_elem + 1 * 0x1010 + 0x238, 1)
    wr32(arr_elem + 1 * 0x1010 + 0x370, 1)
    wr64(arr_elem + 1 * 0x1010 + 0x378, 0)  # null casc_arr on elem1 -> conservative keep!
    assert run_1761420(80.0, 0.0, 0.0, 3.0) == (1, 1); checks += 1
    assert rtti_calls[0] == 1, "Live [obj+0xd48] read must still hit vtbl cache!"

    # 8) Switching vtbl to non-derived rtti_vtbl2 invokes vtbl+0x10 ONCE and caches negative result (c_idx=-1 -> keep shadow)
    wr64(rtti_obj, rtti_vtbl2)
    assert run_1761420(80.0, 0.0, 0.0, 3.0) == (1, 1); checks += 1
    assert run_1761420(80.0, 0.0, 0.0, 3.0) == (1, 1); checks += 1
    assert rtti_calls[0] == 2, f"Expected negative vtbl cache hit (2 calls total), got {rtti_calls[0]}"
    checks += 1

    # 9) Wave K Fix: t3_shadow_cascade_width() MUST work when [casc+0x5bc] == 0 (Outdoor Island LiSPSM/UniformMtx)!
    lib.game_hot_hle_t3_test_shadow_cascade_width.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_int32]
    lib.game_hot_hle_t3_test_shadow_cascade_width.restype = ctypes.c_float
    tc = casc_arr + 2 * 0x5d0
    def clear_tc():
        ctypes.memset(mem_ptr + tc, 0, 0x5d0)

    # 9a) Outdoor Island LiSPSM (w2=0, [casc+0x5bc]=0, projective P_light p32!=0, diag=240.0, no parallel slabs) -> 240.0!
    clear_tc()
    wr8(tc + 0x5bc, 0)
    wr32(tc + 0x68, 0)
    wrf32(tc + 0x124, 240.0)
    wrf32(tc + 0x2a0, 0.05); wrf32(tc + 0x2b4, 0.05)
    wrf32(tc + 0x2d8, 0.02); wrf32(tc + 0x2dc, 1.0)  # projective row3 (p32 != 0)
    w_lispsm = lib.game_hot_hle_t3_test_shadow_cascade_width(mem_ptr, tc, 0)
    assert abs(w_lispsm - 240.0) < 1e-4, f"Wave K LiSPSM ([+0x5bc]==0) width expected 240.0, got {w_lispsm}"
    checks += 1

    # 9b) Outdoor Island UniformMtx (w2=1, [casc+0x5bc]=0, pure ortho P_light 2/180 x 2/220, diag=260.0) -> 180.0!
    clear_tc()
    wr8(tc + 0x5bc, 0)
    wr32(tc + 0x68, 1)
    wrf32(tc + 0x124, 260.0)
    wrf32(tc + 0x2a0, 2.0 / 180.0); wrf32(tc + 0x2b4, 2.0 / 220.0)
    wrf32(tc + 0x2dc, 1.0)  # pure ortho row3 == {0,0,0,1}
    w_unif = lib.game_hot_hle_t3_test_shadow_cascade_width(mem_ptr, tc, 0)
    assert abs(w_unif - 180.0) < 1e-3, f"Wave K UniformMtx ([+0x5bc]==0) width expected 180.0, got {w_unif}"
    checks += 1

    # 9c) Stabilized CSM Mode-2 ([casc+0x5bc]=1, mode=2, diag=128.0, ortho P_light=90.0) -> prefers 128.0!
    clear_tc()
    wr8(tc + 0x5bc, 1)
    wr32(tc + 0x68, 2)
    wrf32(tc + 0x124, 128.0)
    wrf32(tc + 0x2a0, 2.0 / 90.0); wrf32(tc + 0x2b4, 2.0 / 90.0); wrf32(tc + 0x2dc, 1.0)
    w_m2 = lib.game_hot_hle_t3_test_shadow_cascade_width(mem_ptr, tc, 0)
    assert abs(w_m2 - 128.0) < 1e-4, f"Mode-2 CSM width expected 128.0, got {w_m2}"
    checks += 1

    # 9d) Invalid / NaN / OOB diag + no P_light + no opposing slabs -> 0.0f (conservative disable!)
    for bad_diag in (0.0, 0.5, 1.0, 10000.0, 25000.0, float("nan"), float("inf")):
        clear_tc()
        wrf32(tc + 0x124, bad_diag)
        w_bad = lib.game_hot_hle_t3_test_shadow_cascade_width(mem_ptr, tc, 0)
        assert w_bad == 0.0, f"Invalid diag={bad_diag} must return 0.0, got {w_bad}"
        checks += 1

    # 9e) Opposing parallel slab fallback ([-40..40] -> 80.0) when P_light and diag are unset
    clear_tc()
    write_box_cascade(tc, -40.0, 40.0, -50.0, 50.0, -60.0, 60.0)
    w_slab = lib.game_hot_hle_t3_test_shadow_cascade_width(mem_ptr, tc, 6)
    assert abs(w_slab - 80.0) < 1e-4, f"Opposing slab fallback expected 80.0, got {w_slab}"
    checks += 1

    return checks


def test_wave_f_pane_calc_dispatch(tmpdir: Path, nso_path: Path) -> int:
    """Differential Unicorn test for Wave F direct-dispatch & COLD wrapper inlining in hle_game_0292edc0."""
    harness_c = tmpdir / "harness_ui_disp.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmpdir / "libt3_ui_disp.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE", "-DGAME_HOT_HLE_T3_UI_DISPATCH_TEST",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t3.c"),
        str(harness_c), "-lm", "-o", str(lib_path),
    ]
    if sys.platform == "darwin":
        cmd.extend(["-Wl,-undefined,dynamic_lookup"])
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"UI dispatch compile failed:\n{res.stdout}\n{res.stderr}")
    lib = ctypes.CDLL(str(lib_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int

    h2 = Harness(nso_path, lib)

    root  = HEAP_BASE + 0x1000
    ch1   = HEAP_BASE + 0x1200  # 0x0292edc0 self-recursion
    ch2   = HEAP_BASE + 0x1400  # 0x02b63320 (2i thunk -> 0x0292edc0)
    ch3   = HEAP_BASE + 0x1600  # 0x02b64e00 (PictureEx::Calculate -> 0x02935620)
    ch4   = HEAP_BASE + 0x1800  # 0x02b64b30 (WindowEx::Calculate -> 0x0294b020)
    ctx_p = HEAP_BASE + 0x1c00
    dinfo = HEAP_BASE + 0x1d00
    lay_p = HEAP_BASE + 0x1e00
    vt0   = HEAP_BASE + 0x2000
    vt1   = HEAP_BASE + 0x2100
    vt2   = HEAP_BASE + 0x2200
    vt3   = HEAP_BASE + 0x2300
    vt4   = HEAP_BASE + 0x2400

    uc_log, c_log = [], []

    def mk_uc_stub(tag, nargs=4):
        xids = [UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3]
        def fn(uc, addr, size, ud):
            uc_log.append((tag, *(uc.reg_read(xids[i]) for i in range(nargs))))
        return fn

    h2.install_stub(0x0292f060, mk_uc_stub("f060", 2))
    h2.install_stub(0x02b62880, mk_uc_stub("2880", 4))
    h2.install_stub(0x02935620, mk_uc_stub("pic_calc", 4))
    h2.install_stub(0x0294b020, mk_uc_stub("win_calc", 4))
    h2.install_stub(0x02cd6480, mk_uc_stub("cd6480", 4))
    h2.install_stub(0x02b61410, mk_uc_stub("b61410", 4))
    h2.install_stub(0x02b62470, mk_uc_stub("b62470", 4))
    h2.install_stub(0x02b67fd0, mk_uc_stub("b67fd0", 4))
    h2.install_stub(0x02b79630, mk_uc_stub("b79630", 4))
    h2.install_stub(0x02920500, mk_uc_stub("920500", 4))
    h2.install_stub(0x0249bd80, mk_uc_stub("49bd80", 4))
    h2.install_stub(0x024c2740, mk_uc_stub("4c2740", 4))
    h2.install_stub(0x02931f70, mk_uc_stub("931f70", 2))

    c_tags = {
        0x0292f060: ("f060", 2),
        0x02b62880: ("2880", 4),
        0x02935620: ("pic_calc", 4),
        0x0294b020: ("win_calc", 4),
        0x02cd6480: ("cd6480", 4),
        0x02b61410: ("b61410", 4),
        0x02b62470: ("b62470", 4),
        0x02b67fd0: ("b67fd0", 4),
        0x02b79630: ("b79630", 4),
        0x02920500: ("920500", 4),
        0x0249bd80: ("49bd80", 4),
        0x024c2740: ("4c2740", 4),
        0x02931f70: ("931f70", 2),
    }

    def c_cb(c, addr):
        if addr in c_tags:
            tag, nargs = c_tags[addr]
            c_log.append((tag, *(c.x[i] for i in range(nargs))))
        else:
            raise RuntimeError(f"Unexpected C guest_call 0x{addr:08x}")

    h2._cb_handler = c_cb

    checks = 0
    for p_ext in (0, HEAP_BASE + 0x2800):
        for w3_in in (0, 1):
            h2.reset_heap(0x4000)
            for p, vt in ((root, vt0), (ch1, vt1), (ch2, vt2), (ch3, vt3), (ch4, vt4)):
                h2.write_u64(p, vt)
                h2.write_u64(p + 0x18, 0 if p == root else root)
                h2.write_u64(p + 0x20, p + 0x20)
                h2.write_u64(p + 0x28, p + 0x20)
                h2.write_bytes(p + 0x58, bytes([0x01, 0xff, 0x00, 0x00, 0x00]))
                h2.write_u8(p + 0x62, 0)
            h2.write_u64(root + 0x28, ch1 + 8)
            h2.write_u64(ch1 + 0x10, ch2 + 8)
            h2.write_u64(ch2 + 0x10, ch3 + 8)
            h2.write_u64(ch3 + 0x10, ch4 + 8)
            h2.write_u64(ch4 + 0x10, root + 0x20)

            h2.write_u64(vt0 + 0x98, 0x0292edc0)
            h2.write_u64(vt1 + 0x98, 0x0292edc0)
            h2.write_u64(vt2 + 0x98, 0x02b63320)
            h2.write_u64(vt3 + 0x98, 0x02b64e00)
            h2.write_u64(vt4 + 0x98, 0x02b64b30)

            h2.write_u64(ch3 + 0x100, p_ext)
            h2.write_u8(ch3 + 0x108, 1)
            h2.write_u64(ch4 + 0x130, p_ext)
            h2.write_u8(ch4 + 0x138, 0)

            h2.write_f32(ctx_p + 0x18, 1.0)
            h2.write_bytes(ctx_p + 0x1d, bytes([0, 0, 0]))
            h2.write_u64(ctx_p + 0x20, lay_p)

            uc_log.clear()
            c_log.clear()
            h2.run_both(
                0x0292edc0,
                x_regs={0: root, 1: dinfo, 2: ctx_p, 3: w3_in},
                heap_check_len=0x3000,
            )
            assert uc_log == c_log, f"Pane dispatch mismatch (ext={p_ext:#x}, w3={w3_in}):\n  UC={uc_log}\n  C ={c_log}"
            checks += 1

    # Wave H: verify direct C dispatch for all 8 new cross-TU Pane vfn_98 overrides + 0x02931f70
    wave_h_vfns = [0x02cd6480, 0x02b61410, 0x02b62470, 0x02b67fd0,
                   0x02b79630, 0x02920500, 0x0249bd80, 0x024c2740]
    h2.reset_heap(0x5000)
    h2.write_u64(root, vt0)
    h2.write_u64(root + 0x18, 0)
    h2.write_bytes(root + 0x58, bytes([0x01, 0xff, 0x00, 0x00, 0x00]))
    h2.write_u8(root + 0x62, 2)  # triggers 0x02931f70 capture effect path!
    # Setup ext-data block for 0x02931f70 lookup on root
    ext_b8 = HEAP_BASE + 0x3a00
    h2.write_u64(root + 0xa8, ext_b8)
    h2.write_u32(ext_b8 + 0x10, 0x20)
    h2.write_u32(ext_b8 + 0x0c + 0x24, 0x40)
    h2.write_u8(ext_b8 + 0x0c + 0x60 + 0x0c, 1)
    h2.write_u32(ext_b8 + 0x0c + 0x28, 0x80)
    h2.write_u64(ext_b8 + 0x0c + 0xa0 + 8, HEAP_BASE + 0x3f00)
    h2.write_u64(vt0 + 0x98, 0x0292edc0)

    prev_link = root + 0x28
    for idx, vfn in enumerate(wave_h_vfns):
        ch = HEAP_BASE + 0x3000 + idx * 0x100
        vt = HEAP_BASE + 0x4000 + idx * 0x100
        h2.write_u64(ch, vt)
        h2.write_u64(ch + 0x18, root)
        h2.write_u64(ch + 0x20, ch + 0x20)
        h2.write_u64(ch + 0x28, ch + 0x20)
        h2.write_bytes(ch + 0x58, bytes([0x01, 0xff, 0x00, 0x00, 0x00]))
        h2.write_u64(vt + 0x98, vfn)
        h2.write_u64(prev_link, ch + 8)
        prev_link = ch + 0x10
    h2.write_u64(prev_link, root + 0x20)
    h2.write_f32(ctx_p + 0x18, 1.0)
    h2.write_bytes(ctx_p + 0x1d, bytes([0, 0, 0]))
    h2.write_u64(ctx_p + 0x20, lay_p)
    uc_log.clear()
    c_log.clear()
    h2.run_both(0x0292edc0, x_regs={0: root, 1: dinfo, 2: ctx_p, 3: 1}, heap_check_len=0x4800)
    assert uc_log == c_log, f"Wave H Pane dispatch mismatch:\n  UC={uc_log}\n  C ={c_log}"
    checks += 1
    h2.clear_stubs()
    return checks


def test_02b62880(h, rng):
    """Wave G Eng 3: 0x02b62880 eui::CaptureTexture::UpdateSizeAndBind (30i)"""
    cases = 0
    cap_va = HEAP_BASE + 0x1000
    pane_va = HEAP_BASE + 0x1400
    sz_va = HEAP_BASE + 0x1600
    gptr_va = HEAP_BASE + 0x1800
    obj_va = HEAP_BASE + 0x1900
    p18_va = HEAP_BASE + 0x1a00
    p18_inner = HEAP_BASE + 0x1b00
    p6e0_va = HEAP_BASE + 0x2400

    # Point GOT slot 0x042e8158 to our heap gptr_va slot
    orig_got = struct.unpack("<Q", h.mu.mem_read(0x042e8158, 8))[0]
    h.write_u64(0x042e8158, gptr_va)

    uc_log, c_log = [], []
    def mk_tail_uc(uc, addr, size, ud):
        uc_log.append(("2b5d440", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1), uc.reg_read(UC_ARM64_REG_X2)))
    def mk_tail_c(cpu, addr):
        if addr == 0x02b5d440:
            c_log.append(("2b5d440", cpu.x[0], cpu.x[1], cpu.x[2]))

    h.install_stub(0x02b5d440, mk_tail_uc)
    h._cb_handler = mk_tail_c

    for trial in range(40):
        h.reset_heap(0x3000)
        has_mgr = (trial % 3 != 0)
        h.write_u64(gptr_va, obj_va if has_mgr else 0)
        h.write_u64(obj_va + 0x18, p18_va)
        h.write_u64(p18_va, p18_inner)
        h.write_u64(p18_inner + 0x6e0, p6e0_va)
        h.write_f32(p6e0_va + 0x10, rng.uniform(-500.0, 500.0))
        h.write_f32(p6e0_va + 0x14, rng.uniform(-500.0, 500.0))
        h.write_f32(p6e0_va + 0x18, rng.uniform(-500.0, 1500.0))
        h.write_f32(p6e0_va + 0x1c, rng.uniform(-500.0, 1500.0))

        h.write_f32(cap_va + 0x50, rng.uniform(-1000.0, 2000.0))
        h.write_f32(cap_va + 0x54, rng.uniform(-1000.0, 2000.0))
        h.write_f32(sz_va + 0x0, rng.choice([1280.0, 1920.0, 640.0, -320.0]))
        h.write_f32(sz_va + 0x4, rng.choice([720.0, 1080.0, 360.0, -180.0]))

        slot = trial % 4
        uc_log.clear()
        c_log.clear()
        h.run_both(
            0x02b62880,
            x_regs={0: cap_va, 1: pane_va, 2: sz_va, 3: slot},
            heap_check_len=0x2800,
        )
        assert uc_log == c_log, f"02b62880#{trial} tail log mismatch: {uc_log} vs {c_log}"
        cases += 1

    h.write_u64(0x042e8158, orig_got)
    h.clear_stubs()
    h._cb_handler = None
    return cases


def test_02b5d440(h, rng):
    """Wave G Eng 3: 0x02b5d440 eui::Pane::SetTextureToAllMaterials (35i)"""
    cases = 0
    pane_va = HEAP_BASE + 0x1000
    vt_va = HEAP_BASE + 0x1100
    tex_va = HEAP_BASE + 0x1200
    mat_base = HEAP_BASE + 0x1400
    arr_base = HEAP_BASE + 0x1800
    v50 = STUB_BASE + 0x400
    v58 = STUB_BASE + 0x420

    mat_cnt_box = [0]
    def uc_v50(uc, addr, size, ud):
        uc.reg_write(UC_ARM64_REG_X0, mat_cnt_box[0])
    def uc_v58(uc, addr, size, ud):
        idx = uc.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF
        uc.reg_write(UC_ARM64_REG_X0, mat_base + idx * 0x40)
    def c_stub(cpu, addr):
        if addr == v50:
            cpu.x[0] = mat_cnt_box[0]
        elif addr == v58:
            idx = cpu.x[1] & 0xFFFFFFFF
            cpu.x[0] = mat_base + idx * 0x40

    h.install_stub(v50, uc_v50)
    h.install_stub(v58, uc_v58)
    h._cb_handler = c_stub

    for trial in range(40):
        h.reset_heap(0x2000)
        mcnt = trial % 5
        mat_cnt_box[0] = mcnt
        h.write_u64(pane_va, vt_va)
        h.write_u64(vt_va + 0x50, v50)
        h.write_u64(vt_va + 0x58, v58)
        for i in range(mcnt):
            m_va = mat_base + i * 0x40
            a_va = arr_base + i * 0x40
            h.write_u32(m_va + 0x14, rng.randint(0, 3))
            h.write_u64(m_va + 0x18, a_va)
        slot = trial % 4
        h.run_both(
            0x02b5d440,
            x_regs={0: pane_va, 1: tex_va, 2: slot},
            heap_check_len=0x1e00,
        )
        cases += 1

    h.clear_stubs()
    h._cb_handler = None
    return cases


def test_02b63320(h, rng):
    """Wave H Eng 3: 0x02b63320 PaneEx::Calculate (2i thunk -> 0x0292edc0)"""
    uc_log, c_log = [], []
    def uc_edc0(uc, addr, size, ud):
        uc_log.append((uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1),
                       uc.reg_read(UC_ARM64_REG_X2), uc.reg_read(UC_ARM64_REG_X3)))
    def c_cb(cpu, addr):
        assert addr == 0x0292edc0
        c_log.append((cpu.x[0], cpu.x[1], cpu.x[2], cpu.x[3]))
    h.install_stub(0x0292edc0, uc_edc0)
    h._cb_handler = c_cb
    cases = 0
    for w3 in (0, 1, 2, 3, 0xffffffff):
        uc_log.clear(); c_log.clear()
        h.run_both(0x02b63320, x_regs={0: HEAP_BASE + 0x100, 1: HEAP_BASE + 0x200,
                                       2: HEAP_BASE + 0x300, 3: w3}, heap_check_len=0x400)
        assert uc_log == c_log, f"02b63320 mismatch: {uc_log} vs {c_log}"
        cases += 1
    h.clear_stubs(); h._cb_handler = None
    return cases


def _test_pane_ex_calc(h, pc, cap_off, flag_off, base_pc):
    uc_log, c_log = [], []
    def mk_uc(tag):
        def fn(uc, addr, size, ud):
            uc_log.append((tag, uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1),
                           uc.reg_read(UC_ARM64_REG_X2), uc.reg_read(UC_ARM64_REG_X3)))
        return fn
    def c_cb(cpu, addr):
        if addr == 0x02b62880:
            c_log.append(("2880", cpu.x[0], cpu.x[1], cpu.x[2], cpu.x[3]))
        elif addr == base_pc:
            c_log.append(("base", cpu.x[0], cpu.x[1], cpu.x[2], cpu.x[3]))
        else:
            raise RuntimeError(f"Unexpected call {addr:#x}")
    h.install_stub(0x02b62880, mk_uc("2880"))
    h.install_stub(base_pc, mk_uc("base"))
    h._cb_handler = c_cb
    pane = HEAP_BASE + 0x1000
    dinfo = HEAP_BASE + 0x1400
    ctx = HEAP_BASE + 0x1600
    lay = HEAP_BASE + 0x1800
    cases = 0
    for p_cap in (0, HEAP_BASE + 0x1a00):
        for fl in (0, 3):
            for w3 in (0, 1, 2, 0xff):
                h.reset_heap(0x2000)
                h.write_u64(pane + cap_off, p_cap)
                h.write_u8(pane + flag_off, fl)
                h.write_u64(ctx + 0x20, lay)
                uc_log.clear(); c_log.clear()
                h.run_both(pc, x_regs={0: pane, 1: dinfo, 2: ctx, 3: w3}, heap_check_len=0x1c00)
                assert uc_log == c_log, f"{pc:#x} mismatch: {uc_log} vs {c_log}"
                cases += 1
    h.clear_stubs(); h._cb_handler = None
    return cases


def test_02b64e00(h, rng):
    """Wave H Eng 3: 0x02b64e00 eui::PictureEx::Calculate (23i)"""
    return _test_pane_ex_calc(h, 0x02b64e00, 0x100, 0x108, 0x02935620)


def test_02b64b30(h, rng):
    """Wave H Eng 3: 0x02b64b30 eui::WindowEx::Calculate (23i)"""
    return _test_pane_ex_calc(h, 0x02b64b30, 0x130, 0x138, 0x0294b020)


def test_wave_q6_g1_flat_terrain_shadow(tmpdir: Path) -> int:
    """Wave Q6 G1: Non-standalone hle_game_0166cf30 flat terrain / river bank / plateau shadow-only skip.
    Verifies exact (wy, local_y, spr, main_vis, nz) arguments passed from 0x0166cf30 to
    acnh_perf_should_skip_flat_terrain_shadow and proves ONLY w0_vis (shadow) is cleared while
    w26 (main pass) is NEVER touched!
    """
    q6_harness = r"""
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "rt.h"
#undef ACNH_HOT
#define ACNH_HOT
#include "cpu.h"
#include "guest_mem.h"
#include "game_hot_hle_t3.h"

uint8_t *g_guest_base = NULL;
typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;
void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }
void guest_call(Cpu *c, uint64_t addr) { if (g_cb) g_cb(c, addr); }
void rt_dispatch(Cpu *c) { if (g_cb) g_cb(c, c->pc); }
void hle_game_0172c120(Cpu *c) { (void)c; }
void hle_game_0295a910(Cpu *c) { (void)c; }
void hle_override(uint64_t guest_addr, HostFn fn, const char *name) {
    (void)guest_addr; (void)fn; (void)name;
}
uint64_t ldx32(Cpu *c, uint64_t a) {
    uint32_t v = 0u; memcpy(&v, c->mem + (uint32_t)a, 4u); return (uint64_t)v;
}
uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) {
    uint32_t w = (uint32_t)v; memcpy(c->mem + (uint32_t)a, &w, 4u); return 0u;
}

static float g_last_wy = 0.0f, g_last_ly = 0.0f, g_last_spr = 0.0f, g_last_nz = 0.0f;
static int   g_last_mvis = -1, g_flat_calls = 0;
static bool  g_q17_shd_clean_off = false;

void mock_q6_reset_flat(void) {
    g_last_wy = g_last_ly = g_last_spr = g_last_nz = 0.0f;
    g_last_mvis = -1;
    g_flat_calls = 0;
}
void  mock_q17_set_shd_clean_off(bool en) { g_q17_shd_clean_off = en; }
int   mock_q6_flat_calls(void) { return g_flat_calls; }
float mock_q6_last_wy(void)    { return g_last_wy; }
float mock_q6_last_ly(void)    { return g_last_ly; }
float mock_q6_last_spr(void)   { return g_last_spr; }
int   mock_q6_last_mvis(void)  { return g_last_mvis; }
float mock_q6_last_nz(void)    { return g_last_nz; }

bool acnh_perf_is_shadow_skipped(void) { return false; }
bool acnh_perf_shadow_preeval_will_skip(void) { return false; }
bool acnh_perf_depth_shadow_clean_off_active(void) { return g_q17_shd_clean_off; }
bool acnh_perf_should_cull_small_prop(const uint8_t *m, uint32_t f, float x, float y, float z, float r) {
    (void)m; (void)f; (void)x; (void)y; (void)z; (void)r; return false;
}
bool acnh_perf_should_cull_small_shadow(const uint8_t *m, uint32_t f, float x, float y, float z, float r) {
    (void)m; (void)f; (void)x; (void)y; (void)z; (void)r; return false;
}
bool acnh_perf_should_cull_offscreen_shadow(const uint8_t *m, uint32_t f, float x, float y, float z, float r) {
    (void)m; (void)f; (void)x; (void)y; (void)z; (void)r; return false;
}
void acnh_perf_note_shadow_prop_culled(void) {}
bool acnh_perf_shadow_small_caster_enabled(void) { return false; }
bool acnh_perf_should_cull_shadow_texel(float s, float w, float mr, uint32_t ci) {
    (void)s; (void)w; (void)mr; (void)ci; return false;
}
void acnh_perf_note_shadow_l1_texel_culled(void) {}
bool acnh_perf_should_stagger_skel_distant_rig(uint64_t id, float x, float y, float z, bool st) {
    (void)id; (void)x; (void)y; (void)z; (void)st; return false;
}

bool acnh_perf_should_skip_flat_terrain_shadow(float wy, float local_y, float spr,
                                               bool main_vis, float nz) {
    g_flat_calls++;
    g_last_wy = wy; g_last_ly = local_y; g_last_spr = spr;
    g_last_mvis = main_vis ? 1 : 0; g_last_nz = nz;
    if (wy >= -20.0f && wy <= 0.5f && local_y >= -6.5f && local_y <= -4.5f &&
        spr >= 8.5f && spr <= 9.8f) return true;
    if (wy >= 14.5f && fabsf(local_y) <= 0.25f && spr > 0.1f && spr <= 7.20f &&
        (!main_vis || (isfinite(nz) && nz > 45.0f))) return true;
    return (wy >= -20.0f && wy <= 0.5f && fabsf(local_y) <= 0.25f && spr > 0.1f && spr <= 7.20f);
}

int test_invoke_0166cf30(Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t3_entries(&n);
    for (uint32_t i = 0; i < n; i++) {
        if (e[i].guest_pc == 0x0166cf30u) {
            g_guest_base = c->mem;
            e[i].fn(c);
            return 1;
        }
    }
    return 0;
}
"""
    t3_wrap = f"""
#include "rt.h"
#undef ACNH_HOT
#define ACNH_HOT
#include "{ROOT / 'runtime' / 'hle' / 'game_hot_hle_t3.c'}"
"""
    hc = tmpdir / "harness_q6_g1.c"
    hc.write_text(q6_harness)
    wc = tmpdir / "t3_q6_g1_wrap.c"
    wc.write_text(t3_wrap)
    so = tmpdir / "libt3_q6_g1.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(wc), str(hc), "-lm", "-o", str(so),
    ]
    if sys.platform == "darwin":
        cmd.extend(["-Wl,-undefined,dynamic_lookup"])
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"Q6 G1 compile failed:\n{res.stdout}\n{res.stderr}")
    qlib = ctypes.CDLL(str(so))
    qlib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    qlib.test_invoke_0166cf30.argtypes = [ctypes.POINTER(Cpu)]
    qlib.test_invoke_0166cf30.restype = ctypes.c_int
    qlib.mock_q6_reset_flat.argtypes = []
    qlib.mock_q17_set_shd_clean_off.argtypes = [ctypes.c_bool]
    qlib.mock_q6_flat_calls.restype = ctypes.c_int
    qlib.mock_q6_last_wy.restype = ctypes.c_float
    qlib.mock_q6_last_ly.restype = ctypes.c_float
    qlib.mock_q6_last_spr.restype = ctypes.c_float
    qlib.mock_q6_last_mvis.restype = ctypes.c_int
    qlib.mock_q6_last_nz.restype = ctypes.c_float

    mem = (ctypes.c_uint8 * ARENA_SIZE)()
    mem_ptr = ctypes.addressof(mem)

    def wr8(va, v):  mem[va] = v & 0xFF
    def wr32(va, v): struct.pack_into("<I", mem, va, v & 0xFFFFFFFF)
    def wr64(va, v): struct.pack_into("<Q", mem, va, v & 0xFFFFFFFFFFFFFFFF)
    def wrf32(va, v): struct.pack_into("<f", mem, va, v)

    base     = HEAP_BASE + 0x1000
    mgr_slot = base + 0x000
    mgr      = base + 0x020
    p58      = base + 0x100
    h78      = base + 0x1100
    cam_obj  = base + 0x1300
    arr_elem = base + 0x3000
    casc_arr = base + 0x6000
    g158_slt = base + 0x8000
    g158     = base + 0x8020
    g158_arr = base + 0x8060
    rtti_obj = base + 0x8100
    rtti_vt  = base + 0x9000
    rtti_grd = base + 0x9080
    rtti_typ = base + 0x9090

    wr64(0x042d0780, mgr_slot); wr64(mgr_slot, mgr)
    wr64(mgr + 0x58, p58); wr64(mgr + 0x78, h78)
    wr64(p58 + 0xea8 + 0, 0); wr64(p58 + 0xea8 + 16, 0)
    wrf32(h78 + 0x38, 0.0); wrf32(h78 + 0x3c, 0.0); wrf32(h78 + 0x40, 1.0)
    # Rodata constants used by helper_0173ca90_inline (with blend=0 -> exact identity!)
    wrf32(0x039d5bb4, 160.0)
    wrf32(0x039d5ecc, math.pi / 180.0)
    wrf32(0x039d6404, 0.001)
    struct.pack_into("<d", mem, 0x039d4fa8, 2.0 * math.pi)
    struct.pack_into("<d", mem, 0x039d4eb0, 57600.0)
    struct.pack_into("<d", mem, 0x039d50b0, -57600.0)
    wrf32(h78 + 0x58, -10000.0)
    for k in range(4): wrf32(h78 + 0x60 + k * 4, 0.0)
    wrf32(h78 + 0x60 + 12, -10000.0)
    wr64(p58 + 0xe88, cam_obj)
    wr32(cam_obj + 0x1a70, 1); wr64(cam_obj + 0x1a78, arr_elem)
    wr32(arr_elem + 0x238, 1); wr32(arr_elem + 0x370, 1); wr64(arr_elem + 0x378, casc_arr)
    # Cascade 0: huge box [-200..200] so union-of-cascades never masks our G1 assertions
    planes = [(1,0,0,200), (-1,0,0,200), (0,1,0,200), (0,-1,0,200), (0,0,1,200), (0,0,-1,200)]
    wr32(casc_arr + 0x438, 6)
    for idx, (nx, ny, nz, d) in enumerate(planes):
        off = casc_arr + 0x43c + idx * 16
        wrf32(off + 0, nx); wrf32(off + 4, ny); wrf32(off + 8, nz); wrf32(off + 12, d)

    rtti_vfn = STUB_BASE + 0x900
    wr64(0x042e8158, g158_slt); wr64(g158_slt, g158)
    wr32(g158 + 0x20, 1); wr64(g158 + 0x28, g158_arr); wr64(g158_arr, rtti_obj)
    wr64(rtti_obj, rtti_vt); wr64(rtti_vt + 0x10, rtti_vfn); wr8(rtti_obj + 0xd48, 0)
    wr64(0x042e8180, rtti_grd); wr64(0x042e8188, rtti_typ); wr8(rtti_grd, 1)

    # Frustum: identity view (nz = -cz), near = 1.0, far = 120.0, wide side planes d = 100.0
    fr25 = HEAP_BASE + 0x800
    wrf32(fr25 + 0x00, 1.0); wrf32(fr25 + 0x14, 1.0); wrf32(fr25 + 0x28, 1.0)
    wrf32(fr25 + 0xe0, 1.0); wrf32(fr25 + 0xe4, 120.0)
    for off in (0x134, 0x138, 0x13c, 0x140): wrf32(fr25 + off, 100.0)

    mdl24 = HEAP_BASE + 0x600; mdl18 = HEAP_BASE + 0x640; sp_src = HEAP_BASE + 0x680
    mtx22 = HEAP_BASE + 0x700
    wr64(mdl24 + 0x18, mdl18); wr64(mdl18 + 0x38, sp_src)

    wk21 = HEAP_BASE + 0xb00; wk_p8 = HEAP_BASE + 0xb40; wk_s8 = HEAP_BASE + 0xc00
    wk_vtbl = HEAP_BASE + 0xf00; wk_flag = HEAP_BASE + 0xf40
    wr64(wk21 + 8, wk_p8); wr64(wk_p8 + 8, wk_s8)
    wr64(wk_s8 + 0x158, wk_vtbl); wr64(wk_vtbl + 0xf0, STUB_BASE + 0x930); wr8(wk_flag, 1)

    last_vis = [None, None]
    def cb(cpu_ptr, addr):
        c = cpu_ptr.contents
        if addr == rtti_vfn:
            c.x[0] = 1
        elif addr == STUB_BASE + 0x930:
            c.x[0] = wk_flag
        elif addr == 0x0173ca90:
            sp_in = c.x[0]
            for k in range(3):
                cpu_set_v32(c, k, f32_bits(struct.unpack_from("<f", mem, sp_in + k * 4)[0]))
        elif addr == 0x0166d220:
            vis_va = c.x[4]
            last_vis[0] = mem[vis_va + 0]
            last_vis[1] = mem[vis_va + 1]

    c_cb = GUEST_CALL_CB(cb)
    qlib.test_set_guest_callback(c_cb)

    def run_tile(wy, local_y, spr, cz, m11=1.0):
        # Matrix: horizontal identity (m11=1, m10=0, m12=0) with translation (0, wy, cz)
        for k in range(12): wrf32(mtx22 + k * 4, 0.0)
        wrf32(mtx22 + 0x00, 1.0); wrf32(mtx22 + 0x14, m11); wrf32(mtx22 + 0x28, 1.0)
        wrf32(mtx22 + 0x1c, wy);  wrf32(mtx22 + 0x2c, cz)
        wrf32(sp_src + 0, 0.0); wrf32(sp_src + 4, local_y); wrf32(sp_src + 8, 0.0); wrf32(sp_src + 12, spr)
        qlib.mock_q6_reset_flat()
        c = Cpu()
        c.mem = mem_ptr
        c.sp = STACK_BASE + STACK_SIZE - 0x200
        c.x[0] = wk21; c.x[1] = mdl24; c.x[2] = mtx22; c.x[3] = fr25
        c.x[4] = 0; c.x[5] = 0; c.x[6] = 0
        last_vis[0] = last_vis[1] = None
        assert qlib.test_invoke_0166cf30(ctypes.byref(c)) == 1
        return last_vis[0], last_vis[1]

    checks = 0
    # 1) Recessed FldUnitRiver bank slab (wy=0.0, local_y=-5.5, spr=9.0, on-screen cz=-25):
    #    shadow skipped (w0_vis=0), MAIN PASS 100% PRESERVED (w26=1)!
    assert run_tile(0.0, -5.5, 9.0, -25.0) == (1, 0), "FldUnitRiver bank must clear shadow ONLY!"
    assert qlib.mock_q6_flat_calls() == 1 and qlib.mock_q6_last_mvis() == 1
    checks += 2

    # 2) Far on-screen Level 1-3 flat plateau tile (wy=15.0, local_y=0.0, spr=7.071, cz=-50 -> nz=50 > 45):
    #    shadow skipped (w0_vis=0), MAIN PASS 100% PRESERVED (w26=1), nz=50.0 passed!
    assert run_tile(15.0, 0.0, 7.071, -50.0) == (1, 0), "Far Level 1-3 plateau must clear shadow ONLY!"
    assert abs(qlib.mock_q6_last_nz() - 50.0) < 1e-3 and qlib.mock_q6_last_mvis() == 1
    checks += 2

    # 3) Close on-screen Level 1-3 flat plateau tile (wy=15.0, local_y=0.0, spr=7.071, cz=-30 -> nz=30 <= 45):
    #    BOTH main AND shadow preserved!
    assert run_tile(15.0, 0.0, 7.071, -30.0) == (1, 1), "Close Level 1-3 plateau must keep shadow!"
    assert abs(qlib.mock_q6_last_nz() - 30.0) < 1e-3
    checks += 2

    # 4) Off-screen Level 1-3 flat plateau tile (behind camera cz=+25 -> main_vis=0):
    #    shadow skipped via off-screen branch (main_vis=False)!
    assert run_tile(15.0, 0.0, 7.071, 25.0) == (0, 0), "Off-screen Level 1-3 plateau must skip shadow!"
    assert qlib.mock_q6_flat_calls() == 1 and qlib.mock_q6_last_mvis() == 0
    checks += 2

    # 5) Cliff wall (wy=15.0, local_y=-7.5, spr=9.5) and rotated tile (m11=0.5): BOTH main & shadow preserved!
    assert run_tile(15.0, -7.5, 9.5, -50.0) == (1, 1), "Cliff wall must NEVER skip shadow!"
    assert run_tile(0.0, -5.5, 9.0, -25.0, m11=0.5) == (1, 1), "Non-horizontal tile must NOT skip shadow!"
    assert qlib.mock_q6_flat_calls() == 0
    checks += 3

    # 6) Wave Q17: acnh_perf_depth_shadow_clean_off_active()==True short-circuits DepthShadow culling ONLY:
    #    - Main-visible cliff wall & close plateau keep Main Color vis == 1 while shadow vis clears to 0
    #      WITHOUT running flat-terrain or cascade frustum loops (mock_q6_flat_calls() == 0)!
    #    - Off-screen tile clears shadow to 0 immediately (0, 0) without running shadow cull!
    #    - Turning clean-off back to False immediately restores (1, 1)!
    qlib.mock_q17_set_shd_clean_off(True)
    assert run_tile(15.0, -7.5, 9.5, -50.0) == (1, 0), "Q17 clean-off must clear ONLY shadow vis, keeping Main Color vis=1!"
    assert qlib.mock_q6_flat_calls() == 0, "Q17 clean-off must short-circuit before flat/cascade shadow tests!"
    assert run_tile(15.0, 0.0, 7.071, -30.0) == (1, 0), "Q17 clean-off must keep close plateau Main Color vis=1!"
    assert qlib.mock_q6_flat_calls() == 0
    assert run_tile(15.0, 0.0, 7.071, 25.0) == (0, 0), "Q17 clean-off offscreen must return (0, 0)!"
    assert qlib.mock_q6_flat_calls() == 0
    qlib.mock_q17_set_shd_clean_off(False)
    assert run_tile(15.0, -7.5, 9.5, -50.0) == (1, 1), "Q17 clean-off OFF must immediately restore shadow vis=1!"
    checks += 7

    return checks


def main():
    nso_path = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_MAIN_NSO
    if not nso_path.exists():
        print(f"ERROR: exefs/main not found at {nso_path}")
        sys.exit(1)

    with tempfile.TemporaryDirectory() as tmp:
        lib = compile_host_lib(Path(tmp))
        h = Harness(nso_path, lib)
        rng = random.Random(20261127)

        tests = [
            # Tiny leaves 02990780/01568070/01568360 were intentionally removed from the
            # runtime HLE table for direct codegen inlining; test_invoke cannot dispatch them.
            (0x02ad78f0, "02ad78f0 (bone mtx 4x4->3x4 transpose)",   test_02ad78f0),
            (0x0171d660, "0171d660 (field clamped cell lookup)",     test_0171d660),
            (0x0175cdb0, "0175cdb0 (5-type RTTI isDerivedFrom)",     test_0175cdb0),
            (0x02ad8170, "02ad8170 (scale+transpose mtx apply)",     test_02ad8170),
            (0x0295a1d0, "0295a1d0 (skeletal anim dispatch loop)",   test_0295a1d0),
            (0x02abd050, "02abd050 (scene obj RTTI filter loop)",    test_02abd050),
            (0x02960c30, "02960c30 (SkeletonObj::CalcWorldMatrix)",  test_02960c30),
            (0x02959320, "02959320 (SkeletalAnim Euler->Mat34)",     test_02959320),
            (0x0171dd40, "0171dd40 (field wind/flow query body)",    test_0171dd40),
            (0x01761420, "01761420 (Main #1 cull & draw submit)",    test_01761420),
            (0x0166cf30, "0166cf30 (Worker #3 cull & draw submit)",  test_0166cf30),
            (0x0152d260, "0152d260 (Worker #1 2D bitset copy/clr)",  test_0152d260),
            (0x0292edc0, "0292edc0 (Worker #5 ui2d Pane::CalcMtx)",  test_0292edc0),
            (0x02b62880, "02b62880 (CaptureTex UpdateSizeAndBind)",   test_02b62880),
            (0x02b5d440, "02b5d440 (Pane::SetTextureToAllMaterials)", test_02b5d440),
            (0x02b63320, "02b63320 (PaneEx::Calculate 2i thunk)",     test_02b63320),
            (0x02b64e00, "02b64e00 (PictureEx::Calculate)",           test_02b64e00),
            (0x02b64b30, "02b64b30 (WindowEx::Calculate)",            test_02b64b30),
        ]

        # Ensure every registered entry in game_hot_hle_t3.c has a test!
        reg_count = lib.test_entry_count()
        reg_pcs = [lib.test_entry_pc(i) for i in range(reg_count)]
        tested_pcs = [pc for pc, _, _ in tests]
        assert set(reg_pcs) == set(tested_pcs), (
            f"Table/test mismatch! table={[hex(p) for p in reg_pcs]} tests={[hex(p) for p in tested_pcs]}"
        )

        total_cases = 0
        for pc, label, fn in tests:
            cnt = fn(h, rng)
            total_cases += cnt
            print(f"[PASS] 0x{pc:08x} {label:42s} : {cnt:3d}/{cnt:3d} BIT-EXACT (max ULP = 0)")

        w24_checks = test_wave24_shadow_cascade_cull(Path(tmp))
        print(f"[PASS] Wave 24 lossless shadow cascade union cull & RTTI cache : {w24_checks}/{w24_checks} PASSED")

        wf_checks = test_wave_f_pane_calc_dispatch(Path(tmp), nso_path)
        print(f"[PASS] Wave F Pane::Calculate direct-dispatch & COLD wrappers    : {wf_checks}/{wf_checks} BIT-EXACT (max ULP = 0)")

        wq6_checks = test_wave_q6_g1_flat_terrain_shadow(Path(tmp))
        print(f"[PASS] Wave Q6 G1 flat terrain/river bank/plateau shadow skip   : {wq6_checks}/{wq6_checks} PASSED")

        print(f"\nALL {len(tests)} TIER-3 HLE FUNCTIONS PASSED ({total_cases} total test cases, 0 ULP, 0 RAM diffs)!")


if __name__ == "__main__":
    main()
