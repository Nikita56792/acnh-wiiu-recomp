#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C bit-exact differential test suite for runtime/hle/game_hot_hle_t2.c.

Compiles runtime/hle/game_hot_hle_t2.c on the host (using the real runtime/include/cpu.h and
guest_mem.h) and runs Unicorn UC_ARCH_ARM64 directly on the actual ACNH v1.0.0 `exefs/main`
NSO bytes across 120+ randomized + targeted edge-case inputs for EVERY Tier-2 HLE function.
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
#include <math.h>
#include "cpu.h"
#include "guest_mem.h"
#include "game_hot_hle_t2.h"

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

float test_tanf(float x) {
    return tanf(x);
}

uint32_t test_entry_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_t2_entries(&n);
    return n;
}

uint32_t test_entry_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t2_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t2_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t2_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t2.c"),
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
    lib.test_tanf.argtypes = [ctypes.c_float]
    lib.test_tanf.restype = ctypes.c_float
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

        # Install sqrtf stub for PLT slot 0x042ce880: fsqrt s0, s0; ret
        self.sqrtf_stub_va = STUB_BASE
        self.mu.mem_write(self.sqrtf_stub_va, struct.pack("<II", 0x1E21C000, 0xD65F03C0))
        self.write_u64(0x042ce880, self.sqrtf_stub_va)

        # Install tanf stub for PLT slot 0x042cebf0: hooked in Unicorn -> host libm tanf; ret
        self.tanf_stub_va = STUB_BASE + 0x100
        self.mu.mem_write(self.tanf_stub_va, struct.pack("<I", 0xD65F03C0))  # ret
        self.write_u64(0x042cebf0, self.tanf_stub_va)

        def _uc_tanf_hook(uc, address, size, user_data):
            v0 = uc.reg_read(UC_ARM64_REG_V0)
            s0 = bits_f32(v0 & 0xFFFFFFFF)
            res = self.lib.test_tanf(ctypes.c_float(s0))
            uc.reg_write(UC_ARM64_REG_V0, f32_bits(res))

        self._tanf_hook = self.mu.hook_add(
            UC_HOOK_CODE, _uc_tanf_hook, begin=self.tanf_stub_va, end=self.tanf_stub_va
        )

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
                 ignore_heap_ranges=None):
        x_regs = x_regs or {}
        v_regs = v_regs or {}
        data_check_ranges = data_check_ranges or []
        ignore_heap_ranges = ignore_heap_ranges or []

        stack_sp = STACK_BASE + STACK_SIZE - 0x1000
        self.mu.mem_write(STACK_BASE + STACK_SIZE - 0x2000, b"\x00" * 0x2000)

        init_heap = self.read_host(HEAP_BASE, heap_check_len)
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

        self.mu.emu_start(pc, RET_LR, timeout=5_000_000)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_v0 = self.mu.reg_read(UC_ARM64_REG_V0)
        uc_heap = self.read_uc(HEAP_BASE, heap_check_len)
        uc_data = [(va, sz, self.read_uc(va, sz)) for va, sz in data_check_ranges]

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
            raw16 = int(v_regs.get(i, 0)).to_bytes(16, "little")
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
        return rng.choice([0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 1e-4, -1e-4])
    return rng.uniform(-scale, scale)


def make_persp_mtx(rng: random.Random):
    fov = rng.uniform(0.3, 1.8)
    aspect = rng.uniform(0.5, 2.5)
    near = rng.uniform(0.1, 5.0)
    far = near + rng.uniform(10.0, 500.0)
    f = 1.0 / math.tan(fov * 0.5)
    return [
        f / aspect, 0.0, 0.0, 0.0,
        0.0, f, 0.0, 0.0,
        0.0, 0.0, -(far + near) / (far - near), -(2.0 * far * near) / (far - near),
        0.0, 0.0, -1.0, 0.0,
    ]


def make_ortho_mtx(rng: random.Random):
    l = rng.uniform(-50.0, -1.0)
    r = rng.uniform(1.0, 50.0)
    b = rng.uniform(-50.0, -1.0)
    t = rng.uniform(1.0, 50.0)
    n = rng.uniform(-50.0, 5.0)
    f = n + rng.uniform(5.0, 200.0)
    return [
        2.0 / (r - l), 0.0, 0.0, -(r + l) / (r - l),
        0.0, 2.0 / (t - b), 0.0, -(t + b) / (t - b),
        0.0, 0.0, -2.0 / (f - n), -(f + n) / (f - n),
        0.0, 0.0, 0.0, 1.0,
    ]


def make_view_mtx34(rng: random.Random):
    # Random orthonormal rotation + translation (optionally with slight scale)
    ax = rng.uniform(-math.pi, math.pi)
    ay = rng.uniform(-math.pi, math.pi)
    az = rng.uniform(-math.pi, math.pi)
    cx, sx = math.cos(ax), math.sin(ax)
    cy, sy = math.cos(ay), math.sin(ay)
    cz, sz = math.cos(az), math.sin(az)
    sc = rng.uniform(0.5, 2.0)
    return [
        sc * (cy * cz), sc * (sx * sy * cz - cx * sz), sc * (cx * sy * cz + sx * sz), rng.uniform(-100, 100),
        sc * (cy * sz), sc * (sx * sy * sz + cx * cz), sc * (cx * sy * sz - sx * cz), rng.uniform(-100, 100),
        sc * (-sy),     sc * (sx * cy),                sc * (cx * cy),                rng.uniform(-100, 100),
    ]


def run_all_tests(main_nso: Path):
    rng = random.Random(0xAC40_2027)
    results = []

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        h = Harness(main_nso, lib)
        print(f"Compiled game_hot_hle_t2.c cleanly ({lib.test_entry_count()} entries in table).")

        def record(pc, name, count):
            results.append((pc, name, count, 0))
            print(f"  [PASS] 0x{pc:08x} ({name:24s}): {count:4d} cases, 100% bit-exact (max ULP = 0)")

        # =====================================================================
        # 1. 0x0102cfd0 (add x0, x0, #0x24): intentionally kept out of
        #    g_game_hot_hle_t2_table[] so acnh_hot_0 inlines this 2-insn leaf in 1 cycle.
        # =====================================================================

        # =====================================================================
        # 2. 0x0266a2c0 (bitset is-empty scan)
        # =====================================================================
        n = 140
        for i in range(n):
            h.reset_heap(0x1000)
            obj = HEAP_BASE + 0x100
            words = HEAP_BASE + 0x200
            if i % 10 == 0:
                h.write_u64(obj, 0)
                h.write_u32(obj + 8, rng.randint(1, 256))
            else:
                h.write_u64(obj, words)
                bit_cnt = rng.choice([1, 2, 31, 32, 33, 64, 65, 128, 256, rng.randint(1, 300)])
                h.write_u32(obj + 8, bit_cnt)
                nwords = ((bit_cnt - 1) >> 5) + 1
                mode = i % 5
                if mode == 1:
                    # All zero, plus non-zero sentinel AFTER last word
                    h.write_u32(words + nwords * 4, 0xDEADBEEF)
                elif mode == 2:
                    # First word non-zero
                    h.write_u32(words, 1 << rng.randint(0, 31))
                elif mode == 3:
                    # Last word non-zero
                    h.write_u32(words + (nwords - 1) * 4, 1 << rng.randint(0, 31))
                elif mode == 4:
                    # Random middle word non-zero
                    idx = rng.randint(0, nwords - 1)
                    h.write_u32(words + idx * 4, rng.randint(1, 0xFFFFFFFF))
            h.run_both(0x0266a2c0, x_regs={0: obj}, check_x0=True, heap_check_len=0x1000)
        record(0x0266a2c0, "bitset_is_empty", n)

        # =====================================================================
        # 3. 0x017b0230 (field bounds + bitset query, full 6-callee inline)
        # =====================================================================
        slot_va = struct.unpack_from("<Q", h.read_host(0x042d1ba8, 8))[0]
        fallback_rect_va = struct.unpack_from("<Q", h.read_host(0x042e6d40, 8))[0]
        orig_slot_val = h.read_host(slot_va, 8)
        orig_fb_rect = h.read_host(fallback_rect_va, 0x30)

        n = 150
        for i in range(n):
            h.reset_heap(0x4000)
            bitset_obj = HEAP_BASE + 0x100
            pt_obj     = HEAP_BASE + 0x2000
            mgr_obj    = HEAP_BASE + 0x2200
            entry_obj  = HEAP_BASE + 0x2400

            h.write_u64(slot_va, mgr_obj)
            use_fallback = (i % 6 == 0)
            if use_fallback:
                h.write_u64(mgr_obj + 0x38, 0)
                rect_va = fallback_rect_va
            else:
                h.write_u64(mgr_obj + 0x38, entry_obj)
                rect_va = entry_obj + 0x38

            min_x = rng.randint(-50, 50)
            max_x = min_x + rng.randint(0, 300)
            min_y = rng.randint(-50, 50)
            max_y = min_y + rng.randint(0, 300)
            h.write_i32(rect_va + 0x10, min_x)
            h.write_i32(rect_va + 0x14, min_y)
            h.write_i32(rect_va + 0x20, max_x)
            h.write_i32(rect_va + 0x24, max_y)

            # Fill bitset with random bits (1024 words = 32768 bits)
            bits_bytes = bytes(rng.getrandbits(8) for _ in range(0x1000))
            h.write_bytes(bitset_obj + 8, bits_bytes)

            case = i % 7
            if case == 0:
                px, py = min_x, min_y
            elif case == 1:
                px, py = max_x, max_y
            elif case == 2:
                px, py = min_x - 1, min_y  # outside
            elif case == 3:
                px, py = min_x, max_y + 1  # outside
            elif case == 4:
                px, py = rng.randint(0, 255), rng.randint(0, 255)
            elif case == 5:
                # Inside rect, but triggers w8 >> 15 != 0 (negative or >= 32768)
                h.write_i32(rect_va + 0x10, -500)
                h.write_i32(rect_va + 0x20, 1000)
                h.write_i32(rect_va + 0x14, -500)
                h.write_i32(rect_va + 0x24, 1000)
                px = rng.choice([-10, 500, 100])
                py = rng.choice([-20, 400, 300])
            else:
                px = rng.randint(min_x - 20, max_x + 20)
                py = rng.randint(min_y - 20, max_y + 20)

            h.write_i32(pt_obj + 8, px)
            h.write_i32(pt_obj + 12, py)
            w2 = rng.choice([0, 1, 2, 3, 0xFFFFFFFE, 0xFFFFFFFF])

            h.run_both(0x017b0230, x_regs={0: bitset_obj, 1: pt_obj, 2: w2},
                       check_x0=True, heap_check_len=0x4000)

        h.write_bytes(slot_va, orig_slot_val)
        h.write_bytes(fallback_rect_va, orig_fb_rect)
        record(0x017b0230, "field_bounds_bitset", n)

        # =====================================================================
        # 4. 0x01058f00 (3x4 affine matrix inverse)
        # =====================================================================
        n = 160
        for i in range(n):
            h.reset_heap(0x400)
            out_p = HEAP_BASE + 0x100
            in_p  = HEAP_BASE + 0x200 if (i % 8 != 0) else out_p  # alias test
            # Pre-fill output with sentinel
            for k in range(12):
                h.write_u32(out_p + k * 4, 0xDEADBEEF)
            if i == 0:
                m = [1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0]
            elif i in (1, 2, 3):
                # Singular matrices (det == 0)
                m = [0.0] * 12 if i == 1 else [1, 2, 3, 4,  2, 4, 6, 5,  3, 6, 9, 6]
            elif i < 60:
                m = make_view_mtx34(rng)
            else:
                m = [rand_f32(rng, 20.0) for _ in range(12)]
            for k, v in enumerate(m):
                h.write_f32(in_p + k * 4, float(v))
            h.run_both(0x01058f00, x_regs={0: out_p, 1: in_p}, check_x0=True, heap_check_len=0x400)
        record(0x01058f00, "mtx34_inverse", n)

        # =====================================================================
        # 5. 0x029a8a10 (4x4 matrix inverse)
        # =====================================================================
        n = 160
        for i in range(n):
            h.reset_heap(0x400)
            out_p = HEAP_BASE + 0x100
            in_p  = HEAP_BASE + 0x200 if (i % 8 != 0) else out_p  # alias test
            for k in range(16):
                h.write_u32(out_p + k * 4, 0xCAFEBABE)
            if i == 0:
                m = [1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1]
            elif i in (1, 2, 3):
                m = [0.0] * 16 if i == 1 else [1,2,3,4, 2,4,6,8, 1,0,1,0, 0,1,0,1]
            elif i < 50:
                m = make_persp_mtx(rng)
            elif i < 90:
                m = make_ortho_mtx(rng)
            else:
                m = [rand_f32(rng, 10.0) for _ in range(16)]
            for k, v in enumerate(m):
                h.write_f32(in_p + k * 4, float(v))
            h.run_both(0x029a8a10, x_regs={0: out_p, 1: in_p}, check_x0=True, heap_check_len=0x400)
        record(0x029a8a10, "mtx44_inverse", n)

        # =====================================================================
        # 6. 0x02aa5890 (shadow silhouette plane builder)
        # =====================================================================
        n = 150
        for i in range(n):
            h.reset_heap(0x1000)
            obj     = HEAP_BASE + 0x100
            ldir_p  = HEAP_BASE + 0x800
            corn_p  = HEAP_BASE + 0x840
            p4_p    = HEAP_BASE + 0x900

            init_cnt = rng.choice([0, 1, 2, 5, 10, 23, 24])
            h.write_i32(obj + 0x438, init_cnt)
            for k in range(min(init_cnt, 24)):
                nx, ny, nz = rand_f32(rng, 2.0), rand_f32(rng, 2.0), rand_f32(rng, 2.0)
                nl = math.sqrt(nx*nx + ny*ny + nz*nz) or 1.0
                h.write_f32(obj + 0x43c + k * 16 + 0, nx / nl)
                h.write_f32(obj + 0x43c + k * 16 + 4, ny / nl)
                h.write_f32(obj + 0x43c + k * 16 + 8, nz / nl)
                h.write_f32(obj + 0x43c + k * 16 + 12, rand_f32(rng, 50.0))

            if i % 15 == 0:
                ldir = (0.0, 0.0, 0.0)
            else:
                ldir = (rand_f32(rng, 2.0), rand_f32(rng, 2.0), rand_f32(rng, 2.0))
            for k, v in enumerate(ldir):
                h.write_f32(ldir_p + k * 4, v)

            if i % 15 == 1:
                p4 = ldir  # parallel -> zero cross product
            else:
                p4 = (rand_f32(rng, 2.0), rand_f32(rng, 2.0), rand_f32(rng, 2.0))
            for k, v in enumerate(p4):
                h.write_f32(p4_p + k * 4, v)

            # Build 8 frustum-like corners (axis-aligned box + perturbation so silhouette planes often pass!)
            cx, cy, cz = rng.uniform(-20, 20), rng.uniform(-20, 20), rng.uniform(-20, 20)
            sx, sy, sz = rng.uniform(1, 10), rng.uniform(1, 10), rng.uniform(1, 10)
            box = [
                (cx-sx, cy-sy, cz-sz), (cx+sx, cy-sy, cz-sz),
                (cx+sx, cy-sy, cz+sz), (cx-sx, cy-sy, cz+sz),
                (cx-sx, cy+sy, cz-sz), (cx+sx, cy+sy, cz-sz),
                (cx+sx, cy+sy, cz+sz), (cx-sx, cy+sy, cz+sz),
            ]
            for k, (x, y, z) in enumerate(box):
                if i % 4 == 0:
                    x += rng.uniform(-2, 2); y += rng.uniform(-2, 2); z += rng.uniform(-2, 2)
                h.write_f32(corn_p + k * 12 + 0, x)
                h.write_f32(corn_p + k * 12 + 4, y)
                h.write_f32(corn_p + k * 12 + 8, z)

            face_idx = i % 6
            h.run_both(0x02aa5890, x_regs={0: obj, 1: ldir_p, 2: corn_p, 3: face_idx, 4: p4_p},
                       heap_check_len=0x1000)
        record(0x02aa5890, "shadow_silhouette_plane", n)

        # =====================================================================
        # 7. 0x02aa3890 (shadow frustum plane extractor)
        # =====================================================================
        n = 150
        for i in range(n):
            h.reset_heap(0x1000)
            obj    = HEAP_BASE + 0x100
            view_p = HEAP_BASE + 0x800
            proj_p = HEAP_BASE + 0x840
            ldir_p = HEAP_BASE + 0x8c0

            init_cnt = rng.choice([0, 0, 1, 3, 6, 20, 23])
            h.write_i32(obj + 0x438, init_cnt)
            for k in range(min(init_cnt, 24)):
                nx, ny, nz = rand_f32(rng, 2.0), rand_f32(rng, 2.0), rand_f32(rng, 2.0)
                nl = math.sqrt(nx*nx + ny*ny + nz*nz) or 1.0
                h.write_f32(obj + 0x43c + k * 16 + 0, nx / nl)
                h.write_f32(obj + 0x43c + k * 16 + 4, ny / nl)
                h.write_f32(obj + 0x43c + k * 16 + 8, nz / nl)
                h.write_f32(obj + 0x43c + k * 16 + 12, rand_f32(rng, 50.0))

            vm = make_view_mtx34(rng)
            pm = make_persp_mtx(rng) if (i % 3 != 0) else make_ortho_mtx(rng)
            for k, v in enumerate(vm):
                h.write_f32(view_p + k * 4, v)
            for k, v in enumerate(pm):
                h.write_f32(proj_p + k * 4, v)

            use_ldir = (i % 5 != 0)
            lx, ly, lz = rand_f32(rng, 1.0), rand_f32(rng, 1.0), rand_f32(rng, 1.0)
            ll = math.sqrt(lx*lx + ly*ly + lz*lz) or 1.0
            h.write_f32(ldir_p + 0, lx / ll)
            h.write_f32(ldir_p + 4, ly / ll)
            h.write_f32(ldir_p + 8, lz / ll)

            s0_val = rng.choice([1.0, 0.5, 0.0, -0.5, rng.uniform(-1.0, 1.0)])
            s1_val = rng.choice([-1.0, 0.0, -0.5, 1.0, rng.uniform(-1.0, 1.0)])
            w4 = i & 1
            h.run_both(
                0x02aa3890,
                x_regs={0: obj, 1: view_p, 2: proj_p, 3: (ldir_p if use_ldir else 0), 4: w4},
                v_regs={0: f32_bits(s0_val), 1: f32_bits(s1_val)},
                heap_check_len=0x1000,
            )
        record(0x02aa3890, "shadow_frustum_planes", n)

        # =====================================================================
        # 8. 0x02aa8e10 (polyhedron vertex projection into 3D AABB)
        # =====================================================================
        n = 150
        for i in range(n):
            h.reset_heap(0x4000)
            poly_set = HEAP_BASE + 0x100
            aabb_p   = HEAP_BASE + 0x200
            mtx2_p   = HEAP_BASE + 0x240
            mtx3_p   = HEAP_BASE + 0x280

            sel = rng.choice([0, 1, 2, -1])
            h.write_i32(poly_set + 0x48, sel)
            active_list = poly_set + 0x18 + (sel * 0x18 if (0 <= sel < 2) else 0)

            poly_cnt = rng.choice([0, 1, 2, 3, 4])
            poly_cap = max(1, poly_cnt - (1 if i % 12 == 0 else 0))  # test cap < count clamp
            poly_ptrs_va = HEAP_BASE + 0x400
            h.write_u32(active_list + 0x00, poly_cap)
            h.write_u64(active_list + 0x08, poly_ptrs_va)
            h.write_i32(active_list + 0x10, poly_cnt)

            cur_va = HEAP_BASE + 0x600
            for p in range(max(poly_cnt, 1)):
                poly_va = cur_va
                cur_va += 0x20
                verts_va = cur_va
                vcnt = rng.choice([0, 1, 3, 4, 6])
                vcap = max(1, vcnt - (1 if i % 15 == 0 else 0))
                h.write_u64(poly_ptrs_va + p * 8, poly_va)
                h.write_u32(poly_va + 0x00, vcap)
                h.write_u64(poly_va + 0x08, verts_va)
                h.write_i32(poly_va + 0x10, vcnt)
                for v in range(max(vcnt, 1)):
                    h.write_f32(verts_va + v * 12 + 0, rand_f32(rng, 30.0))
                    h.write_f32(verts_va + v * 12 + 4, rand_f32(rng, 30.0))
                    h.write_f32(verts_va + v * 12 + 8, rand_f32(rng, 30.0))
                cur_va += max(vcnt, 1) * 12 + 0x10

            # Initialize AABB
            if i % 3 == 0:
                init_aabb = [3.4028234663852886e+38] * 3 + [-3.4028234663852886e+38] * 3
            else:
                init_aabb = [rand_f32(rng, 5.0) for _ in range(6)]
            for k, v in enumerate(init_aabb):
                h.write_f32(aabb_p + k * 4, v)

            m2 = make_persp_mtx(rng) if (i % 2 == 0) else make_ortho_mtx(rng)
            m3 = make_view_mtx34(rng)
            for k, v in enumerate(m2):
                h.write_f32(mtx2_p + k * 4, v)
            for k, v in enumerate(m3):
                h.write_f32(mtx3_p + k * 4, v)

            h.run_both(0x02aa8e10, x_regs={0: poly_set, 1: aabb_p, 2: mtx2_p, 3: mtx3_p},
                       heap_check_len=0x4000)
        record(0x02aa8e10, "poly_project_aabb", n)

        # =====================================================================
        # 9. 0x02aa3570 (cascade shadow ortho projection + texel snap)
        # =====================================================================
        # Patch a tiny deterministic mock stub at 0x02aa4a40 (restored after test!)
        # Stub: copies 64 bytes from [x4] -> [x1], returns w0 = [x4 + 0x40]
        #   ldp q0, q1, [x4]          ; 0xAC400480
        #   stp q0, q1, [x1]          ; 0xAC000420
        #   ldp q0, q1, [x4, #0x20]   ; 0xAC410480
        #   stp q0, q1, [x1, #0x20]   ; 0xAC010420
        #   ldr w0, [x4, #0x40]       ; 0xB9404080
        #   ret                       ; 0xD65F03C0
        orig_02aa4a40 = h.read_host(0x02aa4a40, 24)
        stub_02aa4a40 = struct.pack(
            "<6I", 0xAC400480, 0xAC000420, 0xAC410480, 0xAC010420, 0xB9404080, 0xD65F03C0
        )
        h.write_bytes(0x02aa4a40, stub_02aa4a40)

        def cb_02aa3570(cpu: Cpu, addr: int):
            assert addr == 0x02aa4a40, f"Unexpected call 0x{addr:08x}"
            src = cpu.x[4]
            dst = cpu.x[1]
            raw = ctypes.string_at(h.host_mem_ptr + src, 64)
            ctypes.memmove(h.host_mem_ptr + dst, raw, 64)
            cpu.x[0] = struct.unpack_from("<I", ctypes.string_at(h.host_mem_ptr + src + 0x40, 4))[0]

        h._cb_handler = cb_02aa3570
        n = 150
        for i in range(n):
            h.reset_heap(0x4000)
            obj    = HEAP_BASE + 0x100
            arg1_p = HEAP_BASE + 0x1000
            size_p = HEAP_BASE + 0x1100

            # Populate view [obj+0x150..+0x17f] and proj [obj+0x180..+0x1bf]
            vm = make_view_mtx34(rng)
            pm = make_ortho_mtx(rng) if (i % 3 != 0) else make_persp_mtx(rng)
            for k, v in enumerate(vm):
                h.write_f32(obj + 0x150 + k * 4, v)
            for k, v in enumerate(pm):
                h.write_f32(obj + 0x180 + k * 4, v)

            # Populate arg1 (used by mock 0x02aa4a40 when w2 == 0)
            warp_m = make_ortho_mtx(rng) if (i % 2 == 0) else [rand_f32(rng, 2.0) for _ in range(16)]
            for k, v in enumerate(warp_m):
                h.write_f32(arg1_p + k * 4, v)
            h.write_u32(arg1_p + 0x40, 1 if (i % 4 != 0) else 0)

            # Shadow map texel size [size_p] = (w, h)
            h.write_i32(size_p + 0, rng.choice([256, 512, 1024, 2048]))
            h.write_i32(size_p + 4, rng.choice([256, 512, 1024, 2048]))
            h.write_f32(obj + 0x124, rng.uniform(5.0, 200.0))
            h.write_u8(obj + 0x5bc, 1 if (i % 2 == 0) else 0)

            # Polyhedron set at obj + 0x78
            poly_set = obj + 0x78
            h.write_i32(poly_set + 0x48, 0)
            active_list = poly_set + 0x18
            poly_cnt = 0 if (i % 15 == 0) else rng.randint(1, 3)  # i%15==0 tests empty AABB early exit!
            poly_ptrs_va = HEAP_BASE + 0x1400
            h.write_u32(active_list + 0x00, max(1, poly_cnt))
            h.write_u64(active_list + 0x08, poly_ptrs_va)
            h.write_i32(active_list + 0x10, poly_cnt)
            cur_va = HEAP_BASE + 0x1600
            for p in range(poly_cnt):
                poly_va = cur_va
                cur_va += 0x20
                verts_va = cur_va
                vcnt = rng.randint(2, 6)
                h.write_u64(poly_ptrs_va + p * 8, poly_va)
                h.write_u32(poly_va + 0x00, vcnt)
                h.write_u64(poly_va + 0x08, verts_va)
                h.write_i32(poly_va + 0x10, vcnt)
                for v in range(vcnt):
                    h.write_f32(verts_va + v * 12 + 0, rand_f32(rng, 25.0))
                    h.write_f32(verts_va + v * 12 + 4, rand_f32(rng, 25.0))
                    h.write_f32(verts_va + v * 12 + 8, rand_f32(rng, 25.0))
                cur_va += vcnt * 12 + 0x10

            w2 = [0, 1, 2, 2][i % 4]
            h.run_both(0x02aa3570, x_regs={0: obj, 1: arg1_p, 2: w2, 3: size_p},
                       heap_check_len=0x4000)

        h._cb_handler = None
        h.write_bytes(0x02aa4a40, orig_02aa4a40)
        record(0x02aa3570, "shadow_cascade_ortho", n)

        # =====================================================================
        # 10. 0x02a3a3f0 (view frustum plane & AABB builder)
        # =====================================================================
        # Patch tail-call target 0x02a39990 with a tiny stub that logs x0 to HEAP_BASE + 0x3f00
        #   movz x9, #0x3f00         ; 0xD287E009
        #   movk x9, #0x0640, lsl#16 ; 0xF2A0C809
        #   str  x0, [x9]            ; 0xF9000120
        #   ret                      ; 0xD65F03C0
        orig_02a39990 = h.read_host(0x02a39990, 16)
        h.write_bytes(0x02a39990, struct.pack("<4I", 0xD287E009, 0xF2A0C809, 0xF9000120, 0xD65F03C0))

        def cb_02a3a3f0(cpu: Cpu, addr: int):
            if addr == 0x0320ec50:
                s0 = bits_f32(int.from_bytes(bytes(cpu.v[0].b[:4]), "little"))
                res = lib.test_tanf(ctypes.c_float(s0))
                raw = struct.pack("<I", f32_bits(res)) + b"\x00" * 12
                for bi in range(16):
                    cpu.v[0].b[bi] = raw[bi]
            elif addr == 0x02a39990:
                ctypes.memmove(h.host_mem_ptr + HEAP_BASE + 0x3f00,
                               struct.pack("<Q", cpu.x[0]), 8)
            else:
                raise RuntimeError(f"Unexpected call 0x{addr:08x}")

        h._cb_handler = cb_02a3a3f0
        n = 150
        for i in range(n):
            h.reset_heap(0x4000)
            frustum = HEAP_BASE + 0x100
            proj_p  = HEAP_BASE + 0x600
            off2_p  = HEAP_BASE + 0x680

            # Pre-seed [frustum+0xa0..0xdf] to test singular-matrix preservation
            for k in range(16):
                h.write_f32(frustum + 0xa0 + k * 4, 1.0 if (k % 5 == 0) else 0.0)

            if i % 15 == 0:
                pm = [0.0] * 16  # singular
            elif i % 2 == 0:
                pm = make_persp_mtx(rng)
            else:
                pm = make_ortho_mtx(rng)
            for k, v in enumerate(pm):
                h.write_f32(proj_p + k * 4, v)

            h.write_f32(off2_p + 0, rand_f32(rng, 2.0))
            h.write_f32(off2_p + 4, rand_f32(rng, 2.0))

            s0 = rng.uniform(0.1, 10.0)
            s1 = rng.uniform(20.0, 500.0)
            s2 = rng.uniform(0.2, 2.0) if (i % 2 == 0) else rng.choice([0.0, -0.0, -1.0])
            s3 = rng.uniform(0.5, 2.5)
            h.run_both(
                0x02a3a3f0,
                x_regs={0: frustum, 1: proj_p, 2: off2_p},
                v_regs={0: f32_bits(s0), 1: f32_bits(s1), 2: f32_bits(s2), 3: f32_bits(s3)},
                heap_check_len=0x4000,
            )

        h._cb_handler = None
        h.write_bytes(0x02a39990, orig_02a39990)
        record(0x02a3a3f0, "view_frustum_planes", n)

        # =====================================================================
        # 11. 0x029a9a80 (viewport orientation transform)
        # =====================================================================
        n = 150
        for i in range(n):
            h.reset_heap(0x400)
            vp_p  = HEAP_BASE + 0x100
            fb_p  = HEAP_BASE + 0x200
            if i % 12 == 1:
                out_p = vp_p + 8   # alias out == vp+8
            elif i % 12 == 2:
                out_p = fb_p + 8   # alias out == fb+8
            else:
                out_p = HEAP_BASE + 0x180

            h.write_f32(vp_p + 0x08, rand_f32(rng, 1280.0))
            h.write_f32(vp_p + 0x0c, rand_f32(rng, 720.0))
            h.write_f32(vp_p + 0x10, rand_f32(rng, 1280.0))
            h.write_f32(vp_p + 0x14, rand_f32(rng, 720.0))
            rot = [0, 1, 2, 3, 4, 5, 6, 99, 0xFFFFFFFF][i % 9]
            h.write_u32(vp_p + 0x18, rot)

            h.write_f32(fb_p + 0x08, rng.uniform(100.0, 1920.0))
            h.write_f32(fb_p + 0x0c, rng.uniform(100.0, 1080.0))
            h.write_f32(fb_p + 0x10, rand_f32(rng, 100.0))
            h.write_f32(fb_p + 0x14, rand_f32(rng, 100.0))
            h.write_f32(fb_p + 0x18, rng.uniform(200.0, 1920.0))
            h.write_f32(fb_p + 0x1c, rng.uniform(200.0, 1080.0))

            h.run_both(0x029a9a80, x_regs={0: vp_p, 1: out_p, 2: fb_p}, heap_check_len=0x400)
        record(0x029a9a80, "viewport_orient_xform", n)

        # =====================================================================
        # 12. 0x029a9960 (sead::Viewport::apply -> 3 NVN calls)
        # =====================================================================
        # Three tiny ARM64 stubs at STUB_BASE+0x2000..0x2060 that log args into HEAP_BASE+0x3000:
        #   stub_vp  (tag 1): stores [cmdbuf(x0), w1, w2, w3, w4] at HEAP_BASE+0x3000
        #   stub_sc  (tag 2): stores [cmdbuf(x0), w1, w2, w3, w4] at HEAP_BASE+0x3020
        #   stub_dr  (tag 3): stores [cmdbuf(x0), s0, s1]         at HEAP_BASE+0x3040
        stub_vp = STUB_BASE + 0x2000
        stub_sc = STUB_BASE + 0x2040
        stub_dr = STUB_BASE + 0x2080

        def mk_log_4w_stub(heap_off: int) -> bytes:
            return struct.pack(
                "<6I",
                0xD2800009 | ((heap_off & 0xFFFF) << 5),  # movz x9, #heap_off
                0xF2A0C809,                               # movk x9, #0x0640, lsl #16
                0xF9000120,                               # str x0, [x9]
                0x29010921,                               # stp w1, w2, [x9, #8]
                0x29021123,                               # stp w3, w4, [x9, #16]
                0xD65F03C0,                               # ret
            )

        def mk_log_2f_stub(heap_off: int) -> bytes:
            return struct.pack(
                "<5I",
                0xD2800009 | ((heap_off & 0xFFFF) << 5),  # movz x9, #heap_off
                0xF2A0C809,                               # movk x9, #0x0640, lsl #16
                0xF9000120,                               # str x0, [x9]
                0x2D010520,                               # stp s0, s1, [x9, #8]
                0xD65F03C0,                               # ret
            )

        h.write_bytes(stub_vp, mk_log_4w_stub(0x3000))
        h.write_bytes(stub_sc, mk_log_4w_stub(0x3020))
        h.write_bytes(stub_dr, mk_log_2f_stub(0x3040))

        p_vp = struct.unpack_from("<Q", h.read_host(0x04317c60, 8))[0]
        p_sc = struct.unpack_from("<Q", h.read_host(0x04318808, 8))[0]
        p_dr = struct.unpack_from("<Q", h.read_host(0x04317be8, 8))[0]
        orig_nvn_ptrs = (h.read_host(p_vp, 8), h.read_host(p_sc, 8), h.read_host(p_dr, 8))
        h.write_u64(p_vp, stub_vp)
        h.write_u64(p_sc, stub_sc)
        h.write_u64(p_dr, stub_dr)

        def cb_029a9960(cpu: Cpu, addr: int):
            if addr == stub_vp:
                base = h.host_mem_ptr + HEAP_BASE + 0x3000
                data = struct.pack("<Q4I", cpu.x[0], cpu.x[1] & 0xFFFFFFFF, cpu.x[2] & 0xFFFFFFFF,
                                   cpu.x[3] & 0xFFFFFFFF, cpu.x[4] & 0xFFFFFFFF)
                ctypes.memmove(base, data, len(data))
            elif addr == stub_sc:
                base = h.host_mem_ptr + HEAP_BASE + 0x3020
                data = struct.pack("<Q4I", cpu.x[0], cpu.x[1] & 0xFFFFFFFF, cpu.x[2] & 0xFFFFFFFF,
                                   cpu.x[3] & 0xFFFFFFFF, cpu.x[4] & 0xFFFFFFFF)
                ctypes.memmove(base, data, len(data))
            elif addr == stub_dr:
                base = h.host_mem_ptr + HEAP_BASE + 0x3040
                s0 = bytes(cpu.v[0].b[:4])
                s1 = bytes(cpu.v[1].b[:4])
                data = struct.pack("<Q", cpu.x[0]) + s0 + s1
                ctypes.memmove(base, data, len(data))
            else:
                raise RuntimeError(f"Unexpected call 0x{addr:08x}")

        h._cb_handler = cb_029a9960
        n = 150
        for i in range(n):
            h.reset_heap(0x4000)
            vp_p  = HEAP_BASE + 0x100
            ctx_p = HEAP_BASE + 0x200
            fb_p  = HEAP_BASE + 0x400

            h.write_u64(ctx_p + 0xc0, 0x06401234 + i * 8)
            x0 = rand_f32(rng, 1280.0)
            y0 = rand_f32(rng, 720.0)
            x1 = x0 + rng.uniform(-200.0, 1280.0)
            y1 = y0 + rng.uniform(-200.0, 720.0)
            h.write_f32(vp_p + 0x08, x0)
            h.write_f32(vp_p + 0x0c, y0)
            h.write_f32(vp_p + 0x10, x1)
            h.write_f32(vp_p + 0x14, y1)
            h.write_u32(vp_p + 0x18, [0, 1, 2, 3, 4, 5, 6][i % 7])
            h.write_f32(vp_p + 0x1c, rng.uniform(0.0, 1.0))
            h.write_f32(vp_p + 0x20, rng.uniform(0.0, 1.0))

            h.write_f32(fb_p + 0x08, rng.uniform(100.0, 1920.0))
            h.write_f32(fb_p + 0x0c, rng.uniform(100.0, 1080.0))
            h.write_f32(fb_p + 0x10, rng.uniform(0.0, 100.0))
            h.write_f32(fb_p + 0x14, rng.uniform(0.0, 100.0))
            h.write_f32(fb_p + 0x18, rng.uniform(200.0, 1920.0))
            h.write_f32(fb_p + 0x1c, rng.uniform(200.0, 1080.0))

            h.run_both(0x029a9960, x_regs={0: vp_p, 1: ctx_p, 2: fb_p}, heap_check_len=0x4000)

        h._cb_handler = None
        h.write_bytes(p_vp, orig_nvn_ptrs[0])
        h.write_bytes(p_sc, orig_nvn_ptrs[1])
        h.write_bytes(p_dr, orig_nvn_ptrs[2])
        record(0x029a9960, "viewport_apply_nvn", n)

        # =====================================================================
        # 13 & 14. 0x029ca240 (RenderTargetColor) & 0x029ca4a0 (RenderTargetDepth)
        # =====================================================================
        # Log each NVN call sequentially at HEAP_BASE+0x3000 with a u32 call counter at +0x2ff0:
        # Each record is 48 bytes: [tag(u64), x0(u64), x1(u64), x2(u64), x3(u64), s0_u32(u64)]
        rt_gots = [
            (1, 0x043188c0),  # SetRenderEnableConditional
            (2, 0x04318880),  # ClearBuffer
            (3, 0x043188b0),  # ReportValue
            (4, 0x043188a0),  # ReportCounter
            (5, 0x043187e8),  # ClearColor
            (6, 0x043188b8),  # SetRenderEnable
            (7, 0x04317c68),  # ClearDepthStencil
        ]
        rt_stubs = {}
        rt_orig = {}

        def mk_rt_log_stub(tag: int) -> bytes:
            # x9 = HEAP_BASE+0x2ff0 (counter), x10 = count, x11 = HEAP_BASE+0x3000 + count*48
            # stores tag, x0, x1, x2, x3, s0 (zero-ext u32)
            return struct.pack(
                "<18I",
                0xD285FE09,                    # movz x9, #0x2ff0
                0xF2A0C809,                    # movk x9, #0x0640, lsl #16
                0xB940012A,                    # ldr  w10, [x9]
                0x1100054B,                    # add  w11, w10, #1
                0xB900012B,                    # str  w11, [x9]
                0xD280060C,                    # movz x12, #48
                0x9B0C7D4B,                    # mul  x11, x10, x12
                0x91004129,                    # add  x9, x9, #0x10 (HEAP_BASE+0x3000)
                0x8B0B0129,                    # add  x9, x9, x11
                0xD280000C | ((tag & 0xFF) << 5),  # movz x12, #tag
                0xF900012C,                    # str  x12, [x9, #0]
                0xF9000520,                    # str  x0,  [x9, #8]
                0xF9000921,                    # str  x1,  [x9, #16]
                0xF9000D22,                    # str  x2,  [x9, #24]
                0xF9001123,                    # str  x3,  [x9, #32]
                0x1E26000C,                    # fmov w12, s0
                0xF900152C,                    # str  x12, [x9, #40]
                0xD65F03C0,                    # ret
            )

        for tag, got_va in rt_gots:
            sva = STUB_BASE + 0x2200 + tag * 0x80
            rt_stubs[sva] = tag
            h.write_bytes(sva, mk_rt_log_stub(tag))
            slot = struct.unpack_from("<Q", h.read_host(got_va, 8))[0]
            rt_orig[slot] = h.read_host(slot, 8)
            h.write_u64(slot, sva)

        def cb_rt_nvn(cpu: Cpu, addr: int):
            tag = rt_stubs.get(addr)
            if tag is None:
                raise RuntimeError(f"Unexpected RT NVN call 0x{addr:08x}")
            cnt_va = h.host_mem_ptr + HEAP_BASE + 0x2ff0
            cnt = struct.unpack("<I", ctypes.string_at(cnt_va, 4))[0]
            ctypes.memmove(cnt_va, struct.pack("<I", cnt + 1), 4)
            s0_u32 = struct.unpack("<I", bytes(cpu.v[0].b[:4]))[0]
            rec = struct.pack("<6Q", tag, cpu.x[0], cpu.x[1], cpu.x[2], cpu.x[3], s0_u32)
            ctypes.memmove(h.host_mem_ptr + HEAP_BASE + 0x3000 + cnt * 48, rec, 48)

        h._cb_handler = cb_rt_nvn

        def run_rt_cases(pc: int, is_depth: bool) -> int:
            cases = []
            for bit_en in (0, 1):
                for elem_fl in (0, 1, 2, 3):
                    for fl20 in (0, 1):
                        if bit_en == 0 and elem_fl != 1:
                            continue
                        if fl20 == 0:
                            cases.append((bit_en, elem_fl, 0, 0, 0, 0, 0, 0x5b))
                        else:
                            for fl21 in (0, 1):
                                for fl23 in (0, 1):
                                    for b5ca in (0, 0x80):
                                        for mode in (0, 1, 2, 3, 4, 5):
                                            fmt = [0x5a, 0x5b, 0x5c, 0x5d][(fl21 * 2 + fl23 + mode) & 3]
                                            cases.append((bit_en, elem_fl, 1, fl21, fl23, b5ca, mode, fmt))
            for ci, (bit_en, elem_fl, fl20, fl21, fl23, b5ca, mode, fmt) in enumerate(cases):
                h.reset_heap(0x4000)
                drv_va  = HEAP_BASE + 0x0100
                ctx_va  = HEAP_BASE + 0x0900
                tex_va  = HEAP_BASE + 0x0B00
                arr_va  = HEAP_BASE + 0x1000
                p10_va  = HEAP_BASE + 0x1800
                p10_obj = HEAP_BASE + 0x1900

                base_slot = 10
                slot_idx  = 2 if (ci % 5 != 0) else 99  # test clamp too
                elem_i    = slot_idx if slot_idx < 4 else 0
                elem_va   = arr_va + elem_i * 0x20

                h.write_bytes(drv_va + 0x3da, struct.pack("<H", base_slot))
                h.write_u32(drv_va + 0x368, 4)
                h.write_u64(drv_va + 0x370, arr_va)
                h.write_u64(drv_va + 0x638, 0x06800000)
                drv_fl = ((1 << 7) if is_depth else (1 << 6)) if bit_en else 0
                if fl20: drv_fl |= (1 << 20)
                if fl21: drv_fl |= (1 << 21)
                if fl23: drv_fl |= (1 << 23)
                h.write_u32(drv_va + 0x5c8, drv_fl)
                h.write_bytes(drv_va + 0x5ca, struct.pack("<B", b5ca))
                h.write_bytes(drv_va + 0x5cc, struct.pack("<B", mode))

                h.write_u32(elem_va + 0x04, elem_fl)
                h.write_u64(elem_va + 0x10, p10_va)
                h.write_u64(p10_va, p10_obj)
                h.write_bytes(p10_obj + 0xc4, struct.pack("<H", 3 + (ci & 7)))

                h.write_u64(ctx_va + 0xc0, 0x06410000 + ci * 8)
                h.write_u32(tex_va + 0x58, base_slot + slot_idx)
                h.write_bytes(tex_va + 0xa0, struct.pack("<H", fmt))

                if is_depth:
                    x_regs = {0: drv_va, 1: ctx_va, 2: tex_va}
                else:
                    x_regs = {0: drv_va, 1: ctx_va, 2: ci & 7, 3: tex_va}
                h.run_both(pc, x_regs=x_regs, check_x0=True, heap_check_len=0x4000)
            return len(cases)

        n_c = run_rt_cases(0x029ca240, is_depth=False)
        record(0x029ca240, "rt_color_clear_bind", n_c)
        n_d = run_rt_cases(0x029ca4a0, is_depth=True)
        record(0x029ca4a0, "rt_depth_clear_bind", n_d)

        h._cb_handler = None
        for slot, orig_bytes in rt_orig.items():
            h.write_bytes(slot, orig_bytes)

        reg_pcs = [lib.test_entry_pc(i) for i in range(lib.test_entry_count())]
        tested_pcs = [r[0] for r in results]
        assert set(reg_pcs) == set(tested_pcs), (
            f"Table/test mismatch! table={[hex(p) for p in reg_pcs]} tests={[hex(p) for p in tested_pcs]}"
        )

        total_cases = sum(c for _, _, c, _ in results)
        print(f"\nALL {len(results)} TIER-2 HLE FUNCTIONS PASSED ({total_cases} total Unicorn ARM64 bit-exact cases, max ULP = 0)!")


if __name__ == "__main__":
    nso_arg = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_MAIN_NSO
    run_all_tests(nso_arg)
