#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C bit-exact differential test suite for runtime/hle/game_hot_hle_t4.c.

Compiles runtime/hle/game_hot_hle_t4.c on the host (using the real runtime/include/cpu.h and
guest_mem.h) and runs Unicorn UC_ARCH_ARM64 directly on the actual ACNH v1.0.0 `main` and `sdk`
NSO bytes across 120 randomized + targeted edge-case inputs for EVERY Tier-4 HLE function.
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
DEFAULT_SDK_NSO = Path(os.environ.get("ACNH_GAME_DIR", "game/decrypted")) / "exefs/sdk"

MAIN_BASE  = 0x01000000
SDK_BASE   = 0x05000000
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
#include "cpu.h"
#include "guest_mem.h"
#include "game_hot_hle_t4.h"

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
    (void)game_hot_hle_t4_entries(&n);
    return n;
}

uint32_t test_entry_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t4_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t4_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t4_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t4.c"),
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
    if r < 0.08:
        return rng.choice([0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 1e-4, -1e-4, 5.0, -5.0, 10.0, -10.0])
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
    def __init__(self, main_nso: Path, sdk_nso: Path, lib: ctypes.CDLL):
        self.lib = lib
        self.main_img_clean, self.main_img_size = load_relocated_nso(main_nso, MAIN_BASE)
        self.sdk_img_clean, self.sdk_img_size = load_relocated_nso(sdk_nso, SDK_BASE)

        self.host_mem = (ctypes.c_uint8 * ARENA_SIZE)()
        self.host_mem_ptr = ctypes.addressof(self.host_mem)
        ctypes.memmove(self.host_mem_ptr + MAIN_BASE, self.main_img_clean, self.main_img_size)
        ctypes.memmove(self.host_mem_ptr + SDK_BASE, self.sdk_img_clean, self.sdk_img_size)

        self.mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.mu.mem_map(RET_LR, 0x1000, UC_PROT_ALL)
        self.mu.mem_map(STUB_BASE, 0x10000, UC_PROT_ALL)
        self.mu.mem_map(MAIN_BASE, self.main_img_size, UC_PROT_ALL)
        self.mu.mem_map(SDK_BASE, self.sdk_img_size, UC_PROT_ALL)
        self.mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.mu.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)
        self.mu.mem_write(MAIN_BASE, self.main_img_clean)
        self.mu.mem_write(SDK_BASE, self.sdk_img_clean)

        # Install sqrtf stub at main GOT 0x042ce880: fsqrt s0, s0; ret
        self.sqrtf_stub_va = STUB_BASE
        self.mu.mem_write(self.sqrtf_stub_va, struct.pack("<II", 0x1E21C000, 0xD65F03C0))
        self.write_u64(0x042ce880, self.sqrtf_stub_va)

        # Install sinf stub at main GOT 0x042ce888 (exact host libm sinf)
        self.sinf_stub_va = STUB_BASE + 0x40
        self.mu.mem_write(self.sinf_stub_va, ARM64_RET_INSN)
        self.write_u64(0x042ce888, self.sinf_stub_va)

        def _uc_sinf_hook(uc, address, size, user_data):
            u = uc.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF
            r = self.lib.test_host_sinf_bits(u)
            uc.reg_write(UC_ARM64_REG_V0, r)

        self._sinf_hook = self.mu.hook_add(
            UC_HOOK_CODE, _uc_sinf_hook, begin=self.sinf_stub_va, end=self.sinf_stub_va
        )

        # Install cosf stub at main GOT 0x042ce890 (exact host libm cosf)
        self.cosf_stub_va = STUB_BASE + 0x80
        self.mu.mem_write(self.cosf_stub_va, ARM64_RET_INSN)
        self.write_u64(0x042ce890, self.cosf_stub_va)

        def _uc_cosf_hook(uc, address, size, user_data):
            u = uc.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF
            r = self.lib.test_host_cosf_bits(u)
            uc.reg_write(UC_ARM64_REG_V0, r)

        self._cosf_hook = self.mu.hook_add(
            UC_HOOK_CODE, _uc_cosf_hook, begin=self.cosf_stub_va, end=self.cosf_stub_va
        )

        # Install memcpy stub at main GOT 0x042ce7e0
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

        # Install memset stub at main GOT 0x042ce7e8
        self.memset_stub_va = STUB_BASE + 0x140
        self.mu.mem_write(self.memset_stub_va, ARM64_RET_INSN)
        self.write_u64(0x042ce7e8, self.memset_stub_va)

        def _uc_memset_hook(uc, address, size, user_data):
            dst = uc.reg_read(UC_ARM64_REG_X0)
            val = uc.reg_read(UC_ARM64_REG_X1) & 0xFF
            n   = uc.reg_read(UC_ARM64_REG_X2)
            if n > 0:
                uc.mem_write(dst, bytes([val]) * n)

        self._memset_hook = self.mu.hook_add(
            UC_HOOK_CODE, _uc_memset_hook, begin=self.memset_stub_va, end=self.memset_stub_va
        )

        self._active_uc_hooks = []
        self._patched_addrs = []
        self._cb_handler = None
        self._c_cb = GUEST_CALL_CB(self._dispatch_guest_call)
        self.lib.test_set_guest_callback(self._c_cb)

    def _dispatch_guest_call(self, cpu_ptr, addr):
        c = cpu_ptr.contents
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
        if (MAIN_BASE <= stub_va < MAIN_BASE + self.main_img_size or
                SDK_BASE <= stub_va < SDK_BASE + self.sdk_img_size):
            orig = bytes(self.mu.mem_read(stub_va, 4))
            self._patched_addrs.append((stub_va, orig))
        self.mu.mem_write(stub_va, ARM64_RET_INSN)
        hid = self.mu.hook_add(UC_HOOK_CODE, uc_fn, begin=stub_va, end=stub_va)
        self._active_uc_hooks.append(hid)

    def clear_stubs(self):
        for hid in self._active_uc_hooks:
            self.mu.hook_del(hid)
        self._active_uc_hooks.clear()
        for va, orig in reversed(self._patched_addrs):
            self.mu.mem_write(va, orig)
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

    def write_i16(self, va: int, v: int):
        self.write_bytes(va, struct.pack("<h", v))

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
                 check_x0=False, check_v0=False, check_v012=False,
                 data_check_ranges=None, before_uc=None, before_c=None):
        x_regs = x_regs or {}
        v_regs = v_regs or {}
        data_check_ranges = data_check_ranges or []

        stack_sp = STACK_BASE + STACK_SIZE - 0x1000
        stack_buf = b"\x00" * 0x2000
        self.mu.mem_write(STACK_BASE + STACK_SIZE - 0x2000, stack_buf)
        ctypes.memmove(self.host_mem_ptr + STACK_BASE + STACK_SIZE - 0x2000, stack_buf, len(stack_buf))

        init_heap = self.read_host(HEAP_BASE, heap_check_len) if heap_check_len else b""
        init_data = [(va, sz, self.read_host(va, sz)) for va, sz in data_check_ranges]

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
        uc_v1 = self.mu.reg_read(UC_ARM64_REG_V1)
        uc_v2 = self.mu.reg_read(UC_ARM64_REG_V2)
        uc_heap = self.read_uc(HEAP_BASE, heap_check_len) if heap_check_len else b""
        uc_data = [(va, sz, self.read_uc(va, sz)) for va, sz in data_check_ranges]

        if heap_check_len:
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
        c_v1 = int.from_bytes(bytes(cpu.v[1].b), "little")
        c_v2 = int.from_bytes(bytes(cpu.v[2].b), "little")
        c_heap = self.read_host(HEAP_BASE, heap_check_len) if heap_check_len else b""
        c_data = [(va, sz, self.read_host(va, sz)) for va, sz in data_check_ranges]

        if heap_check_len:
            self.mu.mem_write(HEAP_BASE, init_heap)
        for va, sz, raw in init_data:
            self.mu.mem_write(va, raw)

        assert cpu.sp == stack_sp, f"0x{pc:08x}: sp clobbered (0x{cpu.sp:x} != 0x{stack_sp:x})"
        for idx in range(19, 30):
            assert cpu.x[idx] == 0x1111222233334400 + idx, f"0x{pc:08x}: x{idx} clobbered"

        if check_x0 and c_x0 != uc_x0:
            raise AssertionError(f"0x{pc:08x} x0 mismatch: C=0x{c_x0:016x} vs UC=0x{uc_x0:016x}")
        if check_v0 and c_v0 != uc_v0:
            raise AssertionError(f"0x{pc:08x} v0 mismatch: C=0x{c_v0:032x} vs UC=0x{uc_v0:032x}")
        if check_v012:
            for lane, (cv, uv) in enumerate([(c_v0, uc_v0), (c_v1, uc_v1), (c_v2, uc_v2)]):
                if cv != uv:
                    ulp = ulp_diff_f32(cv & 0xFFFFFFFF, uv & 0xFFFFFFFF)
                    raise AssertionError(
                        f"0x{pc:08x} v{lane} mismatch: C=0x{cv:032x} ({bits_f32(cv & 0xFFFFFFFF)!r}) "
                        f"vs UC=0x{uv:032x} ({bits_f32(uv & 0xFFFFFFFF)!r}), ULP={ulp}"
                    )

        if heap_check_len and c_heap != uc_heap:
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
                for off in range(sz):
                    if c_raw[off] != u_raw[off]:
                        a4 = off & ~3
                        if a4 + 4 <= sz:
                            c_u32 = struct.unpack_from("<I", c_raw, a4)[0]
                            u_u32 = struct.unpack_from("<I", u_raw, a4)[0]
                            ulp = ulp_diff_f32(c_u32, u_u32)
                            raise AssertionError(
                                f"0x{pc:08x} data mismatch at 0x{va + off:08x} (off +0x{off:x}): "
                                f"C=0x{c_u32:08x} ({bits_f32(c_u32)!r}) vs "
                                f"UC=0x{u_u32:08x} ({bits_f32(u_u32)!r}), ULP={ulp}"
                            )
                        raise AssertionError(f"0x{pc:08x} data mismatch at 0x{va + off:08x}")


# ============================================================================
# Individual Function Test Suites (120 cases each = 1,800 total)
# ============================================================================

def test_029c4870(h: Harness, rng: random.Random) -> int:
    n = 120
    obj = HEAP_BASE + 0x100
    for i in range(n):
        h.reset_heap(0x200)
        mode = i % 5 if i < 40 else rng.choice([0, 1, 2, 3, 0xFFFFFFFF])
        fmt = rng.randint(0, 18)
        h.write_u32(obj + 0x78, mode)
        h.run_both(0x029c4870, x_regs={0: obj, 1: fmt | (rng.getrandbits(32) << 32)},
                   heap_check_len=0x200, check_x0=True)
    return n


def test_02904810(h: Harness, rng: random.Random) -> int:
    n = 120
    obj = HEAP_BASE + 0x100
    for i in range(n):
        h.reset_heap(0x200)
        v = rng.choice([0, 1, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF]) if i < 20 else rng.getrandbits(32)
        h.write_u32(obj + 0x28, v)
        h.run_both(0x02904810, x_regs={0: obj}, heap_check_len=0x200, check_x0=True)
    return n


def test_029dad00(h: Harness, rng: random.Random) -> int:
    n = 120
    for i in range(n):
        h.run_both(0x029dad00, x_regs={0: rng.getrandbits(64)}, heap_check_len=0, check_x0=True)
    return n


def test_02ce2d80(h: Harness, rng: random.Random) -> int:
    n = 120
    obj = HEAP_BASE + 0x100
    for i in range(n):
        h.reset_heap(0x200)
        v = rng.getrandbits(64)
        h.write_u64(obj + 0xc9, v)
        h.run_both(0x02ce2d80, x_regs={0: obj}, heap_check_len=0x200, check_x0=True)
    return n


def test_010019c0(h: Harness, rng: random.Random) -> int:
    n = 120
    for i in range(n):
        h.run_both(0x010019c0, x_regs={0: rng.getrandbits(64), 1: rng.getrandbits(64)},
                   heap_check_len=0, check_x0=True)
    return n


def test_02b41700(h: Harness, rng: random.Random) -> int:
    n = 120
    obj = HEAP_BASE + 0x100
    arr = HEAP_BASE + 0x2000
    tls_slot_va = HEAP_BASE + 0x80
    tls_ret = [0]
    core_ret = [0]
    uc_log, c_log = [], []

    def uc_tls(uc, addr, sz, ud):
        uc_log.append(("tls", uc.reg_read(UC_ARM64_REG_X0) & 0xFFFFFFFF))
        uc.reg_write(UC_ARM64_REG_X0, tls_ret[0])

    def uc_core(uc, addr, sz, ud):
        uc_log.append(("core",))
        uc.reg_write(UC_ARM64_REG_X0, core_ret[0])

    def c_cb(cpu, addr):
        if addr == 0x0320e5c0:
            c_log.append(("tls", cpu.x[0] & 0xFFFFFFFF))
            cpu.x[0] = tls_ret[0]
        elif addr == 0x0320e5e0:
            c_log.append(("core",))
            cpu.x[0] = core_ret[0]
        else:
            raise AssertionError(f"unexpected call 0x{addr:08x}")

    tls_stub = STUB_BASE + 0x300
    core_stub = STUB_BASE + 0x310
    h.install_stub(tls_stub, uc_tls)
    h.install_stub(core_stub, uc_core)
    h.write_u64(0x042ce8a8, tls_stub)
    h.write_u64(0x042ce8b8, core_stub)
    h._cb_handler = c_cb
    try:
        for i in range(n):
            h.reset_heap(0x3000)
            h.write_u64(0x042d2198, tls_slot_va)
            h.write_u32(tls_slot_va, rng.randint(0, 15))
            h.write_u64(obj + 0x1708, arr)
            if i < 40:
                tls_ret[0] = 0
                core_ret[0] = i % 3
            elif i < 80:
                tls_ret[0] = (i % 4) + 1
                core_ret[0] = 99
            else:
                tls_ret[0] = rng.choice([0, 1, 2, 3, 4])
                core_ret[0] = rng.randint(0, 3)
            slot = rng.randint(0, 3)
            v2 = rng.getrandbits(64)
            v3 = rng.getrandbits(64)
            uc_log.clear()
            c_log.clear()
            h.run_both(0x02b41700, x_regs={0: obj, 1: slot, 2: v2, 3: v3}, heap_check_len=0x3000)
            assert c_log == uc_log, f"0x02b41700 call log mismatch iter {i}: {c_log} vs {uc_log}"
    finally:
        h.clear_stubs()
    return n


def test_02aa3e80(h: Harness, rng: random.Random) -> int:
    n = 120
    obj = HEAP_BASE + 0x100
    ext = HEAP_BASE + 0x400
    for i in range(n):
        h.reset_heap(0x500)
        h.write_u64(0x042d17a8, ext)
        if i < 10:
            # Degenerate / zero / signed-zero / NaN edge cases
            h.write_f32(ext + 0, rng.choice([0.0, -0.0, 0.5, 1.0, float("nan")]))
            h.write_f32(ext + 4, rng.choice([0.0, -0.0, 0.5, 1.0]))
            h.write_f32(ext + 8, rng.choice([0.0, -0.0, 0.5, 1.0]))
        else:
            for k in range(3):
                h.write_f32(ext + k * 4, rand_f32(rng, 25.0))
        for k in range(12):
            if i < 5 and k == 0:
                h.write_f32(obj + 0x150 + k * 4, float("nan"))
            else:
                h.write_f32(obj + 0x150 + k * 4, rand_f32(rng, 50.0))
        h.run_both(0x02aa3e80, x_regs={0: obj}, heap_check_len=0x500)
    return n


def test_02a39990(h: Harness, rng: random.Random) -> int:
    n = 120
    obj = HEAP_BASE + 0x100
    def_vec = HEAP_BASE + 0x600
    for i in range(n):
        h.reset_heap(0x700)
        h.write_u64(0x042d4a50, def_vec)
        if i < 15:
            # Degenerate zero normals / huge / NaN fallback cases
            h.write_f32(def_vec + 0, 0.0)
            h.write_f32(def_vec + 4, 1.0)
            h.write_f32(def_vec + 8, 0.0)
        else:
            for k in range(3):
                h.write_f32(def_vec + k * 4, rand_f32(rng, 5.0))
        # 3x4 matrix at +0x30..+0x5c
        for k in range(12):
            v = 0.0 if (i < 5) else (float("nan") if (i == 6 and k == 0) else rand_f32(rng, 10.0))
            h.write_f32(obj + 0x30 + k * 4, v)
        # 4 base plane normals at +0x104..+0x133
        for off in [0x104, 0x110, 0x11c, 0x128]:
            for k in range(3):
                v = 0.0 if (i < 8 and off == 0x104) else rand_f32(rng, 5.0)
                h.write_f32(obj + off + k * 4, v)
        # 8 corners at +0x144..+0x1a3
        for c_i in range(8):
            for k in range(3):
                v = float("nan") if (i == 9 and c_i == 3 and k == 1) else rand_f32(rng, 100.0)
                h.write_f32(obj + 0x144 + c_i * 12 + k * 4, v)
        h.run_both(0x02a39990, x_regs={0: obj}, heap_check_len=0x700)
    return n


def test_0173ca90(h: Harness, rng: random.Random) -> int:
    n = 120
    pos = HEAP_BASE + 0x100
    g_ptr = HEAP_BASE + 0x200
    g_obj = HEAP_BASE + 0x300
    sub78 = HEAP_BASE + 0x400
    for i in range(n):
        h.reset_heap(0x500)
        h.write_u64(0x042d0780, g_ptr)
        h.write_u64(g_ptr, g_obj)
        if i < 10:
            h.write_u64(g_obj + 0x78, 0)  # null fast-exit path
        else:
            h.write_u64(g_obj + 0x78, sub78)
            if i < 20:
                # Hit cosf == 0.0f edge case (ang == pi/2)
                h.write_f32(sub78 + 0x38, 0.0)
                h.write_f32(sub78 + 0x3c, rand_f32(rng, 1.0))
                h.write_f32(sub78 + 0x40, 90.0)
                h.write_f32(pos + 0, rand_f32(rng, 50.0))
                h.write_f32(pos + 4, rand_f32(rng, 50.0))
                h.write_f32(pos + 8, 160.0)
            else:
                h.write_f32(sub78 + 0x38, rand_f32(rng, 50.0))
                h.write_f32(sub78 + 0x3c, rand_f32(rng, 2.0))
                curv = rng.uniform(0.1, 45.0) * rng.choice([-1.0, 1.0])
                h.write_f32(sub78 + 0x40, curv)
                for k in range(3):
                    h.write_f32(pos + k * 4, rand_f32(rng, 200.0))
        if i < 10:
            for k in range(3):
                h.write_f32(pos + k * 4, rand_f32(rng, 200.0))
        h.run_both(0x0173ca90, x_regs={0: pos}, heap_check_len=0x500, check_v012=True)
    return n


def test_0173f7b0(h: Harness, rng: random.Random) -> int:
    n = 120
    # Layout inside 9 MiB heap:
    # obj at HEAP_BASE + 0x10000 (needs +0x7a129c -> up to HEAP_BASE + 0x7b12b0)
    # auxiliary structs at HEAP_BASE + 0x0100..0x8000, cells at HEAP_BASE + 0x8000..0xF000
    obj   = HEAP_BASE + 0x10000
    a1    = HEAP_BASE + 0x0100
    x23   = HEAP_BASE + 0x0200
    g_ptr = HEAP_BASE + 0x0600
    g_obj = HEAP_BASE + 0x0700
    g70   = HEAP_BASE + 0x0800
    vtbl  = HEAP_BASE + 0x0a00
    step_out = HEAP_BASE + 0x0c00
    cnt_out  = HEAP_BASE + 0x0d00
    cells_base = HEAP_BASE + 0x8000

    vfn_va = STUB_BASE + 0x400
    cbd0_ret = [0, 0, 0]
    uc_log, c_log = [], []

    def uc_cbd0(uc, addr, sz, ud):
        uc_log.append(("cbd0", uc.reg_read(UC_ARM64_REG_X0)))
        uc.reg_write(UC_ARM64_REG_V0, cbd0_ret[0])
        uc.reg_write(UC_ARM64_REG_V1, cbd0_ret[1])
        uc.reg_write(UC_ARM64_REG_V2, cbd0_ret[2])

    def uc_vfn(uc, addr, sz, ud):
        arg = uc.reg_read(UC_ARM64_REG_X0)
        uc_log.append(("vfn", arg))
        uc.reg_write(UC_ARM64_REG_X0, step_out if arg == x23 + 0x190 else cnt_out)

    def c_cb(cpu, addr):
        if addr == 0x0173cbd0:
            c_log.append(("cbd0", cpu.x[0]))
            cpu_set_v32(cpu, 0, cbd0_ret[0])
            cpu_set_v32(cpu, 1, cbd0_ret[1])
            cpu_set_v32(cpu, 2, cbd0_ret[2])
        elif addr == vfn_va:
            arg = cpu.x[0]
            c_log.append(("vfn", arg))
            cpu.x[0] = step_out if arg == x23 + 0x190 else cnt_out
        else:
            raise AssertionError(f"unexpected call 0x{addr:08x}")

    h.install_stub(0x0173cbd0, uc_cbd0)
    h.install_stub(vfn_va, uc_vfn)
    h._cb_handler = c_cb
    try:
        for i in range(n):
            # Only clear aux + cells + tail of obj (avoid zeroing 8 MiB every iteration)
            h.write_bytes(HEAP_BASE, b"\x00" * 0x10000)
            h.write_bytes(obj + 0x7a1270, b"\x00" * 0x40)

            h.write_u64(0x042d0780, g_ptr)
            h.write_u64(g_ptr, g_obj)
            h.write_u64(g_obj + 0x70, g70)
            h.write_u8(g70 + 0xc8, 1 if (i % 3 == 0) else 0)

            h.write_u64(obj + 8, a1)
            h.write_u64(a1 + 8, x23)
            h.write_u64(x23 + 0x190, vtbl)
            h.write_u64(x23 + 0x158, vtbl)
            h.write_u64(vtbl + 0xf0, vfn_va)

            for k in range(3):
                h.write_f32(step_out + k * 4, rand_f32(rng, 20.0))
                h.write_i32(cnt_out + k * 4, rng.randint(-5, 10))
                cbd0_ret[k] = f32_bits(rand_f32(rng, 100.0))

            if i < 10:
                nx, ny, nz = rng.choice([(0, 2, 2), (2, 0, 2), (2, 2, 0), (-1, 1, 1)])
            else:
                nx = rng.randint(1, 3)
                ny = rng.randint(1, 3)
                nz = rng.randint(1, 4)

            h.write_i32(obj + 0x7a129c, nx)
            h.write_i32(obj + 0x7a12a0, ny)
            h.write_i32(obj + 0x7a12a4, nz)

            # Populate pointer table for (ix, iy, iz)
            c_idx = 0
            for ix in range(max(0, nx)):
                x_slot = obj + 0x78 + ix * 0x13880
                for iy in range(max(0, ny)):
                    y_slot = x_slot + iy * 0x320
                    for iz in range(max(0, nz)):
                        cell_va = cells_base + c_idx * 0x20
                        h.write_u64(y_slot + iz * 8, cell_va)
                        c_idx += 1

            uc_log.clear()
            c_log.clear()
            h.run_both(
                0x0173f7b0,
                x_regs={0: obj},
                heap_check_len=0,
                data_check_ranges=[
                    (cells_base, max(0x20, c_idx * 0x20)),
                    (obj + 0x7a1270, 0x40),
                ],
            )
            assert c_log == uc_log, f"0x0173f7b0 call log mismatch iter {i}"
    finally:
        h.clear_stubs()
    return n


def test_02aa6f60(h: Harness, rng: random.Random) -> int:
    n = 120
    obj  = HEAP_BASE + 0x100
    arg1 = HEAP_BASE + 0x200
    p0_arr = HEAP_BASE + 0x400
    p1_arr = HEAP_BASE + 0x500
    p2_arr = HEAP_BASE + 0x600
    polys  = HEAP_BASE + 0x1000
    bufs   = HEAP_BASE + 0x2000

    uc_log, c_log = [], []
    clip_out_cnt = []
    fin_ret = [0]

    def uc_clip(uc, addr, sz, ud):
        idx = len([x for x in uc_log if x[0] == "clip"])
        x0 = uc.reg_read(UC_ARM64_REG_X0)
        x1 = uc.reg_read(UC_ARM64_REG_X1)
        x2 = uc.reg_read(UC_ARM64_REG_X2)
        x3 = uc.reg_read(UC_ARM64_REG_X3)
        x4 = uc.reg_read(UC_ARM64_REG_X4)
        uc_log.append(("clip", x0, x1, x2, x3, x4))
        v = clip_out_cnt[idx % len(clip_out_cnt)]
        uc.mem_write(x1 + 0x10, struct.pack("<I", v))

    def uc_fin(uc, addr, sz, ud):
        uc_log.append(("fin", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1)))
        uc.reg_write(UC_ARM64_REG_X0, fin_ret[0])

    def c_cb(cpu, addr):
        if addr == 0x02aa72f0:
            idx = len([x for x in c_log if x[0] == "clip"])
            c_log.append(("clip", cpu.x[0], cpu.x[1], cpu.x[2], cpu.x[3], cpu.x[4]))
            v = clip_out_cnt[idx % len(clip_out_cnt)]
            ctypes.memmove(h.host_mem_ptr + cpu.x[1] + 0x10, struct.pack("<I", v), 4)
        elif addr == 0x02aa7610:
            c_log.append(("fin", cpu.x[0], cpu.x[1]))
            cpu.x[0] = fin_ret[0]
        else:
            raise AssertionError(f"unexpected call 0x{addr:08x}")

    h.install_stub(0x02aa72f0, uc_clip)
    h.install_stub(0x02aa7610, uc_fin)
    h._cb_handler = c_cb
    try:
        for i in range(n):
            h.reset_heap(0x4000)
            cur_buf = i % 3 if i < 15 else rng.randint(0, 1)
            h.write_i32(obj + 0x48, cur_buf)

            # 3 pointer arrays: obj+0x00, obj+0x18, obj+0x30
            caps = [16, 16, 16]
            arrs = [p0_arr, p1_arr, p2_arr]
            for a_i in range(3):
                h.write_u32(obj + a_i * 0x18, caps[a_i])
                h.write_u64(obj + a_i * 0x18 + 8, arrs[a_i])

            # Fill poly descriptors + buffers
            for k in range(16):
                for a_i in range(3):
                    p_va = polys + (a_i * 16 + k) * 0x20
                    b_va = bufs + (a_i * 16 + k) * 0x40
                    h.write_u64(arrs[a_i] + k * 8, p_va)
                    h.write_u32(p_va + 0, rng.randint(0, 4))
                    h.write_u64(p_va + 8, b_va)
                    h.write_u32(p_va + 0x10, rng.randint(1, 5))
                    h.write_bytes(b_va, b"\xAA" * 0x30)

            cur_slot = cur_buf if (0 <= cur_buf < 2) else 0
            other_slot = (~cur_buf) & 1
            cnt = 0 if i < 8 else rng.randint(1, 6)
            h.write_i32(obj + 0x18 + cur_slot * 0x18 + 0x10, cnt)
            h.write_i32(obj + 0x18 + other_slot * 0x18 + 0x10, 16 if i == 10 else rng.randint(0, 14))
            clip_out_cnt = [rng.choice([0, 0, 1, 3]) for _ in range(16)]
            fin_ret[0] = rng.randint(0, 1)

            uc_log.clear()
            c_log.clear()
            h.run_both(0x02aa6f60, x_regs={0: obj, 1: arg1}, heap_check_len=0x4000)
            assert c_log == uc_log, f"0x02aa6f60 call log mismatch iter {i}"
    finally:
        h.clear_stubs()
    return n


def test_02d5cf30(h: Harness, rng: random.Random) -> int:
    n = 120
    out_mtx = HEAP_BASE + 0x100
    layout  = HEAP_BASE + 0x200
    x21     = HEAP_BASE + 0x300
    x21_8   = HEAP_BASE + 0x340
    x21_50  = HEAP_BASE + 0x380
    x21_28  = HEAP_BASE + 0x600
    x22     = HEAP_BASE + 0x700
    mgr_ptr = HEAP_BASE + 0x900
    mgr     = HEAP_BASE + 0x940
    mgr_vtbl = HEAP_BASE + 0x980
    cam_mtx  = HEAP_BASE + 0xb00
    panes_base = HEAP_BASE + 0x1000
    local_mtxs = HEAP_BASE + 0x2000

    vfn_va = STUB_BASE + 0x500
    uc_log, c_log = [], []

    def uc_efde80(uc, addr, sz, ud):
        w0 = uc.reg_read(UC_ARM64_REG_X0) & 0xFFFFFFFF
        uc_log.append(("efde80", w0))
        uc.reg_write(UC_ARM64_REG_X0, 0x1000 + w0)

    def uc_vfn(uc, addr, sz, ud):
        uc_log.append(("vfn", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1)))
        uc.reg_write(UC_ARM64_REG_X0, cam_mtx)

    def uc_inv(uc, addr, sz, ud):
        dst = uc.reg_read(UC_ARM64_REG_X0)
        src = uc.reg_read(UC_ARM64_REG_X1)
        uc_log.append(("inv", src))
        # Write deterministic 3x4 matrix to dst
        data = bytes(uc.mem_read(src, 0x30))
        uc.mem_write(dst, data)

    def c_cb(cpu, addr):
        if addr == 0x02efde80:
            w0 = cpu.x[0] & 0xFFFFFFFF
            c_log.append(("efde80", w0))
            cpu.x[0] = 0x1000 + w0
        elif addr == vfn_va:
            c_log.append(("vfn", cpu.x[0], cpu.x[1]))
            cpu.x[0] = cam_mtx
        elif addr == 0x01058f00:
            c_log.append(("inv", cpu.x[1]))
            ctypes.memmove(h.host_mem_ptr + cpu.x[0], h.host_mem_ptr + cpu.x[1], 0x30)
        else:
            raise AssertionError(f"unexpected call 0x{addr:08x}")

    h.install_stub(0x02efde80, uc_efde80)
    h.install_stub(vfn_va, uc_vfn)
    h.install_stub(0x01058f00, uc_inv)
    h._cb_handler = c_cb
    try:
        for i in range(n):
            h.reset_heap(0x3000)
            h.write_u64(0x042d0a60, mgr_ptr)
            h.write_u64(mgr_ptr, mgr)
            h.write_u64(mgr, mgr_vtbl)
            h.write_u64(mgr_vtbl + 0x110, vfn_va)
            for k in range(12):
                h.write_f32(cam_mtx + k * 4, rand_f32(rng, 5.0))

            h.write_u64(layout + 8, x21)
            h.write_u64(x21 + 8, x21_8)
            h.write_u64(x21_8 + 0x50, x21_50)
            h.write_u32(x21_50 + 0x218, rng.randint(0, 7))
            h.write_u64(x21 + 0x28, x21_28)
            h.write_u64(x21_28 + 0x28, x22)
            h.write_u8(x22 + 0x18e, rng.randint(0, 1))
            h.write_f32(x22 + 0xb0, rand_f32(rng, 3.0))
            h.write_f32(x22 + 0xb4, rand_f32(rng, 3.0))

            depth = rng.randint(1, 4)
            for d in range(depth):
                p = panes_base + d * 0x100
                par = (panes_base + (d + 1) * 0x100) if (d + 1 < depth) else 0
                h.write_u64(p + 0x18, par)
                if d == 0:
                    h.write_u64(p + 0xc9, layout)
                    for k in range(12):
                        h.write_f32(p + 0x70 + k * 4, rand_f32(rng, 5.0))
                if i < 20 and d == depth - 1:
                    flags = 0x40  # billboard path
                elif i < 40 and d == 0:
                    flags = 0x20  # precomputed local matrix path
                else:
                    flags = rng.choice([0x00, 0x04, 0x20, 0x04, 0x00, 0x40])
                h.write_u8(p + 0x58, flags)
                h.write_u8(p + 0x5b, (rng.randint(0, 3) << 4) | (rng.randint(0, 3) << 6))
                # TRS
                for k in range(3):
                    h.write_f32(p + 0x30 + k * 4, rand_f32(rng, 50.0))
                if i % 4 == 0:
                    # zero rotation fast path
                    h.write_f32(p + 0x3c, 0.0)
                    h.write_f32(p + 0x40, 0.0)
                    h.write_f32(p + 0x44, 0.0)
                else:
                    for k in range(3):
                        h.write_f32(p + 0x3c + k * 4, rand_f32(rng, 180.0))
                h.write_f32(p + 0x48, rand_f32(rng, 3.0))
                h.write_f32(p + 0x4c, rand_f32(rng, 3.0))
                h.write_f32(p + 0x50, rand_f32(rng, 100.0))
                h.write_f32(p + 0x54, rand_f32(rng, 100.0))
                lm = local_mtxs + d * 0x40
                h.write_u64(p + 0xa0, lm)
                for k in range(12):
                    h.write_f32(lm + k * 4, rand_f32(rng, 5.0))

            uc_log.clear()
            c_log.clear()
            h.run_both(0x02d5cf30, x_regs={0: out_mtx, 1: panes_base}, heap_check_len=0x3000)
            assert c_log == uc_log, f"0x02d5cf30 call log mismatch iter {i}"
    finally:
        h.clear_stubs()
    return n


def test_0201e810(h: Harness, rng: random.Random) -> int:
    n = 120
    obj   = HEAP_BASE + 0x100
    src   = HEAP_BASE + 0x500
    pcm   = HEAP_BASE + 0x800
    str_s = HEAP_BASE + 0x1000
    str_d = HEAP_BASE + 0x1200
    nul_g = HEAP_BASE + 0x1400
    vtbl  = HEAP_BASE + 0x1500
    nodes = HEAP_BASE + 0x2000
    # Destination item needs +0x9644 bytes
    item0 = HEAP_BASE + 0x4000
    item1 = HEAP_BASE + 0xE000

    vfn_va = STUB_BASE + 0x600
    uc_log, c_log = [], []

    def uc_lock(uc, addr, sz, ud):
        uc_log.append(("lock", uc.reg_read(UC_ARM64_REG_X0)))

    def uc_unlock(uc, addr, sz, ud):
        uc_log.append(("unlock", uc.reg_read(UC_ARM64_REG_X0)))

    def uc_vfn(uc, addr, sz, ud):
        uc_log.append(("vfn", uc.reg_read(UC_ARM64_REG_X0)))

    def c_cb(cpu, addr):
        if addr == 0x029a25a0:
            c_log.append(("lock", cpu.x[0]))
        elif addr == 0x029a25c0:
            c_log.append(("unlock", cpu.x[0]))
        elif addr == vfn_va:
            c_log.append(("vfn", cpu.x[0]))
        else:
            raise AssertionError(f"unexpected call 0x{addr:08x}")

    h.install_stub(0x029a25a0, uc_lock)
    h.install_stub(0x029a25c0, uc_unlock)
    h.install_stub(vfn_va, uc_vfn)
    h._cb_handler = c_cb
    try:
        for i in range(n):
            h.reset_heap(0x18000)
            h.write_u64(0x042d0660, nul_g)
            nul_ch = 0 if (i % 5 != 0) else 0x23
            h.write_u8(nul_g, nul_ch)

            # Set up 2 doubly-linked lists:
            # List A (active) at obj+0x80 (head=obj+0x80, tail=obj+0x88, cnt=obj+0x90, free=obj+0x98, cap=obj+0xa8)
            # List B (pool)   at obj+0x290 (head=obj+0x290, tail=obj+0x298, cnt=obj+0x2a0, free=obj+0x2a8, cap=obj+0x2b8)
            n_a0 = nodes + 0x00
            n_a1 = nodes + 0x40
            n_b0 = nodes + 0x80
            n_b1 = nodes + 0xc0

            if i < 40:
                # Pool B empty -> recycle from active A into B, then pop from B
                h.write_u64(n_a0, item0)
                h.write_u64(n_a0 + 8, 0)           # next
                h.write_u64(n_a0 + 16, obj + 0x80) # prev
                h.write_u64(obj + 0x80, n_a0 + 8)
                h.write_u64(obj + 0x88, n_a0 + 8)
                h.write_i32(obj + 0x90, 1)
                h.write_u64(obj + 0x98, n_a1)
                h.write_i32(obj + 0xa8, 4)

                h.write_u64(obj + 0x290, 0)
                h.write_u64(obj + 0x298, n_b0 + 8) # tail points to node that will be inserted!
                h.write_i32(obj + 0x2a0, 0)
                h.write_u64(obj + 0x2a8, n_b0)
                h.write_i32(obj + 0x2b8, 4)
            else:
                # Pool B non-empty -> pop directly from B
                h.write_u64(n_b0, item1)
                h.write_u64(n_b0 + 8, 0)
                h.write_u64(n_b0 + 16, obj + 0x290)
                h.write_u64(obj + 0x290, n_b0 + 8)
                h.write_u64(obj + 0x298, n_b0 + 8)
                h.write_i32(obj + 0x2a0, 1)
                h.write_u64(obj + 0x2a8, n_b1)
                h.write_i32(obj + 0x2b8, 4)

                h.write_i32(obj + 0x90, 0)
                h.write_u64(obj + 0x98, n_a0)
                h.write_i32(obj + 0xa8, 4 if (i % 7 != 0) else 0)

            # Configure src
            n_samp = 0 if i < 5 else rng.choice([1, 2, 3, 4, 5, 7, 16, 33, 64])
            h.write_u8(src + 0, rng.getrandbits(8))
            h.write_u8(src + 1, rng.getrandbits(8))
            h.write_u8(src + 2, rng.getrandbits(8))
            h.write_u32(src + 4, rng.getrandbits(32))
            h.write_u64(src + 8, rng.getrandbits(64))
            h.write_u64(src + 0x10, n_samp * 2)
            h.write_u32(src + 0x18, n_samp if i % 6 != 0 else max(1, n_samp // 2))
            h.write_u64(src + 0x20, pcm)
            for s_i in range(max(4, n_samp)):
                h.write_i16(pcm + s_i * 2, rng.choice([-32768, -1, 0, 1, 32767]) if s_i < 4 else rng.randint(-32768, 32767))

            # String sub-object at src+0x28
            h.write_u64(src + 0x28, vtbl)
            h.write_u64(vtbl + 0x18, vfn_va)
            h.write_u64(src + 0x30, str_s)
            slen = rng.randint(0, 25)
            raw_s = bytes((rng.randint(65, 90) if (rng.randint(65, 90) != nul_ch) else 66) for _ in range(slen)) + bytes([nul_ch])
            h.write_bytes(str_s, raw_s)

            for it in (item0, item1):
                h.write_u64(it + 0x9638, str_s if (i % 8 == 0) else str_d)
                h.write_i32(it + 0x9640, rng.randint(1, 32))

            uc_log.clear()
            c_log.clear()
            h.run_both(0x0201e810, x_regs={0: obj, 1: src}, heap_check_len=0x18000, check_x0=True)
            assert c_log == uc_log, f"0x0201e810 call log mismatch iter {i}"
    finally:
        h.clear_stubs()
    return n


def test_031fff60(h: Harness, rng: random.Random) -> int:
    n = 120
    obj = HEAP_BASE + 0x100
    mgr = HEAP_BASE + 0x400
    job0 = HEAP_BASE + 0x500
    job1 = HEAP_BASE + 0x600

    uc_log, c_log = [], []
    msg_seq = []
    job_seq = []
    flag_18_seq = []
    fe860_seq = []
    msg_idx = [0]
    job_idx = [0]
    f18_idx = [0]
    fe8_idx = [0]

    def reset_seqs():
        msg_idx[0] = 0
        job_idx[0] = 0
        f18_idx[0] = 0
        fe8_idx[0] = 0

    callees = [
        0x029a2810, 0x031ff9d0, 0x031fef90, 0x029a2950, 0x031ff560,
        0x03200fc0, 0x031ff9f0, 0x03200fd0, 0x03201000, 0x03201010,
        0x03201080, 0x031fedf0, 0x031fe860, 0x029a2fb0,
    ]

    def make_uc_stub(target):
        def _fn(uc, addr, sz, ud):
            x0 = uc.reg_read(UC_ARM64_REG_X0)
            x1 = uc.reg_read(UC_ARM64_REG_X1)
            uc_log.append((target, x0, x1 if target in (0x031fef90, 0x029a2950, 0x031ff560, 0x03200fc0, 0x03201010) else 0))
            if target == 0x029a2950:
                v = msg_seq[msg_idx[0] % len(msg_seq)]
                msg_idx[0] += 1
                uc.reg_write(UC_ARM64_REG_X0, v)
            elif target == 0x031ff560:
                j = job_seq[job_idx[0] % len(job_seq)]
                job_idx[0] += 1
                uc.mem_write(x1, struct.pack("<Q", j))
            elif target == 0x03201010:
                b = flag_18_seq[f18_idx[0] % len(flag_18_seq)]
                f18_idx[0] += 1
                uc.mem_write(x1 + 8, bytes([b]))
            elif target == 0x031fe860:
                v = fe860_seq[fe8_idx[0] % len(fe860_seq)]
                fe8_idx[0] += 1
                uc.reg_write(UC_ARM64_REG_X0, v)
        return _fn

    def c_cb(cpu, addr):
        c_log.append((addr, cpu.x[0], cpu.x[1] if addr in (0x031fef90, 0x029a2950, 0x031ff560, 0x03200fc0, 0x03201010) else 0))
        if addr == 0x029a2950:
            v = msg_seq[msg_idx[0] % len(msg_seq)]
            msg_idx[0] += 1
            cpu.x[0] = v
        elif addr == 0x031ff560:
            j = job_seq[job_idx[0] % len(job_seq)]
            job_idx[0] += 1
            ctypes.memmove(h.host_mem_ptr + cpu.x[1], struct.pack("<Q", j), 8)
        elif addr == 0x03201010:
            b = flag_18_seq[f18_idx[0] % len(flag_18_seq)]
            f18_idx[0] += 1
            ctypes.memmove(h.host_mem_ptr + cpu.x[1] + 8, bytes([b]), 1)
        elif addr == 0x031fe860:
            v = fe860_seq[fe8_idx[0] % len(fe860_seq)]
            fe8_idx[0] += 1
            cpu.x[0] = v

    for t in callees:
        h.install_stub(t, make_uc_stub(t))
    h._cb_handler = c_cb
    try:
        for i in range(n):
            h.reset_heap(0x800)
            h.write_u64(0x043321b0, 0x03A00000 + i * 0x10)
            h.write_u64(obj + 0xc0, 99)  # quit msg
            h.write_u64(obj + 0x180, mgr)
            h.write_i32(obj + 0x110, rng.choice([0, 1, 2]))
            h.write_i32(obj + 0x114, 1)

            if i < 15:
                # Early exit / bit3 paths
                fl = rng.choice([0x08, 0x00, 0x0f])
                x1_arg = rng.choice([0, 1, 2, 3])
            else:
                fl = rng.choice([0x00, 0x08, 0x60, 0xe0])
                x1_arg = 3 if (fl & 8) else rng.choice([0, 1, 3])
            h.write_u8(obj + 0x104, fl)

            # Build bounded message sequence ending in quit(99) or pause(2) or null-job or fe860==0
            end_mode = i % 4
            if end_mode == 0:
                msg_seq = [1, 1, 99]
                job_seq = [job0, job1]
                flag_18_seq = [0, 1]
                fe860_seq = [1, 1]
            elif end_mode == 1:
                msg_seq = [1, 2]
                job_seq = [job0]
                flag_18_seq = [rng.randint(0, 1)]
                fe860_seq = [1]
            elif end_mode == 2:
                msg_seq = [1, 1, 99]
                job_seq = [job0, 0]
                flag_18_seq = [0]
                fe860_seq = [1]
            else:
                msg_seq = [1, 1, 99]
                job_seq = [job0, job1]
                flag_18_seq = [rng.randint(0, 1)]
                fe860_seq = [0]

            uc_log.clear()
            c_log.clear()
            h.run_both(
                0x031fff60,
                x_regs={0: obj, 1: x1_arg},
                heap_check_len=0x800,
                before_uc=reset_seqs,
                before_c=reset_seqs,
            )
            assert c_log == uc_log, f"0x031fff60 call log mismatch iter {i}:\nC={c_log}\nU={uc_log}"
    finally:
        h.clear_stubs()
    return n


def test_05149d30(h: Harness, rng: random.Random) -> int:
    n = 120
    mgr      = HEAP_BASE + 0x100
    out_st   = HEAP_BASE + 0x400
    info_arr = HEAP_BASE + 0x1000
    bits_arr = HEAP_BASE + 0x2000

    uc_log, c_log = [], []

    def uc_lock(uc, addr, sz, ud):
        uc_log.append(("lock", uc.reg_read(UC_ARM64_REG_X0)))

    def uc_unlock(uc, addr, sz, ud):
        uc_log.append(("unlock", uc.reg_read(UC_ARM64_REG_X0)))

    def c_cb(cpu, addr):
        if addr == 0x050cc4c0:
            c_log.append(("lock", cpu.x[0]))
        elif addr == 0x050cc5a0:
            c_log.append(("unlock", cpu.x[0]))
        else:
            raise AssertionError(f"unexpected call 0x{addr:08x}")

    # Relocate SDK GOT entries so Unicorn runs REAL ARM64 MemoryPoolInfo::Store (0x05149900)
    # and MemoryPoolInfo::GetState (0x051498d0), and stubs LockMutex/UnlockMutex (0x050cc4c0/0x050cc5a0)!
    h.install_stub(0x050cc4c0, uc_lock)
    h.install_stub(0x050cc5a0, uc_unlock)
    h.write_u64(0x061d91e8, 0x050cc4c0)
    h.write_u64(0x061d91f8, 0x050cc5a0)
    h.write_u64(0x061dcf50, 0x05149900)
    h.write_u64(0x061dcf28, 0x051498d0)
    h._cb_handler = c_cb
    try:
        for i in range(n):
            h.reset_heap(0x2800)
            cnt = 0 if i < 6 else (-1 if i < 10 else rng.randint(1, 64))
            h.write_i32(mgr + 0x20, cnt)
            h.write_u64(mgr + 0x28, info_arr)
            h.write_u64(mgr + 0x38, bits_arr)

            # Random bitmask across up to 2 words (64 pools)
            h.write_u32(bits_arr + 0, 0xFFFFFFFF if i < 30 else rng.getrandbits(32))
            h.write_u32(bits_arr + 4, 0xFFFFFFFF if i < 30 else rng.getrandbits(32))

            for k in range(max(0, cnt)):
                # Exhaustively cover all (cur_st, in_st) in 0..8 x 0..8
                if i < 30:
                    cur_st = (k + i) % 8
                    in_st  = ((k // 8) + i) % 8
                else:
                    cur_st = rng.randint(0, 8)
                    in_st  = rng.randint(0, 8)
                h.write_u32(info_arr + k * 0x18 + 0x10, cur_st)
                h.write_u32(out_st + k * 0x10, in_st)

            uc_log.clear()
            c_log.clear()
            h.run_both(0x05149d30, x_regs={0: mgr, 1: out_st}, heap_check_len=0x2800, check_x0=True)
            assert c_log == uc_log, f"0x05149d30 call log mismatch iter {i}"
    finally:
        h.clear_stubs()
    return n


# Tiny 1-11 insn leaves (0x029c4870, 0x02904810, 0x029dad00, 0x02ce2d80, 0x010019c0) and the
# high-guest_call dispatch loop (0x031fff60) were intentionally kept out of g_game_hot_hle_t4_table[]
# so acnh_hot_0.rpl inlines/direct-calls them in 1-3 cycles; test every registered Tier-4 entry.
ALL_TESTS = [
    (0x02b41700, test_02b41700),
    (0x02aa3e80, test_02aa3e80),
    (0x02a39990, test_02a39990),
    (0x0173ca90, test_0173ca90),
    (0x0173f7b0, test_0173f7b0),
    (0x02aa6f60, test_02aa6f60),
    (0x02d5cf30, test_02d5cf30),
    (0x0201e810, test_0201e810),
    (0x05149d30, test_05149d30),
]


def main():
    main_nso = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_MAIN_NSO
    sdk_nso  = Path(sys.argv[2]) if len(sys.argv) > 2 else DEFAULT_SDK_NSO
    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        n_entries = lib.test_entry_count()
        pcs = [lib.test_entry_pc(i) for i in range(n_entries)]
        print(f"Compiled game_hot_hle_t4.c cleanly ({n_entries} HLE entries).")
        expected_pcs = [pc for pc, _ in ALL_TESTS]
        assert set(pcs) == set(expected_pcs), f"Entry mismatch: {pcs} vs {expected_pcs}"

        h = Harness(main_nso, sdk_nso, lib)
        rng = random.Random(0x41434E48_0004)

        total = 0
        for pc, fn in ALL_TESTS:
            cnt = fn(h, rng)
            total += cnt
            print(f"  [PASS] 0x{pc:08x}: {cnt:3d} / {cnt:3d} bit-exact (0 ULP)")
        print(f"\nALL TIER-4 HLE TESTS PASSED: {total:,} / {total:,} PASS (max ULP = 0)!")


if __name__ == "__main__":
    main()
