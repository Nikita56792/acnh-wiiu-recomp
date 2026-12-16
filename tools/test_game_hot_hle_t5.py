#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for runtime/hle/game_hot_hle_t5.c.

Compiles runtime/hle/game_hot_hle_t5.c on the host (using the real runtime/include/cpu.h and
guest_mem.h) and runs Unicorn UC_ARCH_ARM64 directly on the actual ACNH v1.0.0 `main` NSO bytes
across 120 randomized + targeted edge-case inputs for EVERY Tier-5 HLE function.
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
    UC_ARM64_REG_V7, UC_ARM64_REG_CPACR_EL1, UC_ARM64_REG_PC,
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
#include "game_hot_hle_t5.h"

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

uint32_t test_host_acosf_bits(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    f = acosf(f);
    memcpy(&u, &f, sizeof u);
    return u;
}

uint32_t test_host_atanf_bits(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    f = atanf(f);
    memcpy(&u, &f, sizeof u);
    return u;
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
    (void)game_hot_hle_t5_entries(&n);
    return n;
}

uint32_t test_entry_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t5_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t5_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t5_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t5.c"),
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
    for fn in ("test_host_acosf_bits", "test_host_atanf_bits", "test_host_sqrtf_bits"):
        getattr(lib, fn).argtypes = [ctypes.c_uint32]
        getattr(lib, fn).restype = ctypes.c_uint32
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

        # Install GOT targets for PLT math + memcpy
        self.plt_targets = {
            0x0320e570: (0x042ce880, STUB_BASE + 0x100),  # sqrtf
            0x0320e8a0: (0x042cea18, STUB_BASE + 0x110),  # acosf
            0x0320e5f0: (0x042ce8c0, STUB_BASE + 0x120),  # atanf
            0x0320e430: (0x042ce7e0, STUB_BASE + 0x130),  # memcpy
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
        # Restore any patched ARM64 instructions in MAIN
        for addr, orig in self._uc_orig_insns.items():
            self.mu.mem_write(addr, orig)
        self._uc_orig_insns.clear()
        self.uc_stubs.clear()
        self.c_stubs.clear()
        self.uc_log.clear()
        self.c_log.clear()
        # Re-install default math/memcpy stubs
        self._install_default_plt_stubs()

    def _install_default_plt_stubs(self):
        # sqrtf
        _, sqrt_stub = self.plt_targets[0x0320e570]
        def uc_sqrt(uc):
            u = uc.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF
            uc.reg_write(UC_ARM64_REG_V0, self.lib.test_host_sqrtf_bits(u))
        def c_sqrt(c):
            u = cpu_get_v32(c, 0)
            cpu_set_v32(c, 0, self.lib.test_host_sqrtf_bits(u))
        self.uc_stubs[sqrt_stub] = uc_sqrt
        self.c_stubs[0x0320e570] = c_sqrt

        # acosf
        _, acos_stub = self.plt_targets[0x0320e8a0]
        def uc_acos(uc):
            u = uc.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF
            uc.reg_write(UC_ARM64_REG_V0, self.lib.test_host_acosf_bits(u))
        def c_acos(c):
            u = cpu_get_v32(c, 0)
            cpu_set_v32(c, 0, self.lib.test_host_acosf_bits(u))
        self.uc_stubs[acos_stub] = uc_acos
        self.c_stubs[0x0320e8a0] = c_acos

        # atanf
        _, atan_stub = self.plt_targets[0x0320e5f0]
        def uc_atan(uc):
            u = uc.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF
            uc.reg_write(UC_ARM64_REG_V0, self.lib.test_host_atanf_bits(u))
        def c_atan(c):
            u = cpu_get_v32(c, 0)
            cpu_set_v32(c, 0, self.lib.test_host_atanf_bits(u))
        self.uc_stubs[atan_stub] = uc_atan
        self.c_stubs[0x0320e5f0] = c_atan

        # memcpy
        _, memcpy_stub = self.plt_targets[0x0320e430]
        def uc_memcpy(uc):
            dst = uc.reg_read(UC_ARM64_REG_X0)
            src = uc.reg_read(UC_ARM64_REG_X1)
            n   = uc.reg_read(UC_ARM64_REG_X2)
            if n > 0:
                uc.mem_write(dst, bytes(uc.mem_read(src, n)))
        def c_memcpy(c):
            dst, src, n = int(c.x[0]), int(c.x[1]), int(c.x[2])
            if n > 0:
                ctypes.memmove(self.host_mem_ptr + dst, self.host_mem_ptr + src, n)
        self.uc_stubs[memcpy_stub] = uc_memcpy
        self.c_stubs[0x0320e430] = c_memcpy

    def register_stub(self, addr: int, uc_fn, c_fn, is_main_fn: bool = True):
        """Registers a stub at `addr`. If in MAIN, patches `ret` in Unicorn so hook fires and returns."""
        if is_main_fn and addr >= MAIN_BASE:
            if addr not in self._uc_orig_insns:
                self._uc_orig_insns[addr] = bytes(self.mu.mem_read(addr, 4))
            self.mu.mem_write(addr, ARM64_RET_INSN)
        else:
            self.mu.mem_write(addr, ARM64_RET_INSN)
        self.uc_stubs[addr] = uc_fn
        self.c_stubs[addr] = c_fn

    def write_both(self, addr: int, data: bytes):
        self.mu.mem_write(addr, data)
        ctypes.memmove(self.host_mem_ptr + addr, data, len(data))

    def write_u32_both(self, addr: int, val: int):
        self.write_both(addr, struct.pack("<I", val & 0xFFFFFFFF))

    def write_u64_both(self, addr: int, val: int):
        self.write_both(addr, struct.pack("<Q", val & 0xFFFFFFFFFFFFFFFF))

    def write_f32_both(self, addr: int, val: float):
        self.write_both(addr, struct.pack("<f", val))

    def zero_both(self, addr: int, size: int):
        z = b"\x00" * size
        self.write_both(addr, z)

    def read_uc(self, addr: int, size: int) -> bytes:
        return bytes(self.mu.mem_read(addr, size))

    def read_c(self, addr: int, size: int) -> bytes:
        return ctypes.string_at(self.host_mem_ptr + addr, size)

    def run_both(self, pc: int, regs: dict[int, int] = None, fregs: dict[int, int] = None,
                 check_x0: bool = False, mem_regions: list[tuple[int, int]] = None,
                 check_logs: bool = False):
        regs = regs or {}
        fregs = fregs or {}
        sp0 = STACK_BASE + STACK_SIZE - 0x1000
        self.zero_both(STACK_BASE + STACK_SIZE - 0x4000, 0x4000)
        self.uc_log.clear()
        self.c_log.clear()

        # Run Unicorn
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
        self.mu.emu_start(pc, RET_LR, count=200000)
        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)

        # Run Host C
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

        assert int(cpu.sp) == sp0, f"SP not restored: 0x{cpu.sp:x} vs 0x{sp0:x}"

        if check_x0:
            assert uc_x0 == c_x0, f"x0 mismatch @ 0x{pc:08x}: UC=0x{uc_x0:016x} vs C=0x{c_x0:016x}"

        if check_logs:
            assert self.uc_log == self.c_log, (
                f"Call log mismatch @ 0x{pc:08x}:\n  UC={self.uc_log}\n  C ={self.c_log}"
            )

        for base, sz in (mem_regions or []):
            bu = self.read_uc(base, sz)
            bc = self.read_c(base, sz)
            if bu != bc:
                # Find first differing offset
                for off in range(0, sz, 4):
                    if bu[off:off+4] != bc[off:off+4]:
                        u_u = struct.unpack_from("<I", bu, off)[0]
                        c_u = struct.unpack_from("<I", bc, off)[0]
                        raise AssertionError(
                            f"Memory mismatch @ 0x{pc:08x} region 0x{base:08x}+0x{off:x}: "
                            f"UC=0x{u_u:08x} ({bits_f32(u_u)!r}) vs C=0x{c_u:08x} ({bits_f32(c_u)!r})"
                        )


# ============================================================================
# Per-function 0-ULP differential tests (120 cases each)
# ============================================================================

def test_02963080(h: Harness, n_cases: int = 120):
    rng = random.Random(0x2963080)
    h.clear_stubs()

    map_stub   = STUB_BASE + 0x200
    flush_stub = STUB_BASE + 0x210
    got_map_ptr   = HEAP_BASE + 0x100
    got_flush_ptr = HEAP_BASE + 0x108
    h.write_u64_both(0x04317b10, got_map_ptr)
    h.write_u64_both(0x04317b18, got_flush_ptr)
    h.write_u64_both(got_map_ptr, map_stub)
    h.write_u64_both(got_flush_ptr, flush_stub)

    dst_buf = HEAP_BASE + 0x8000

    def uc_map(uc):
        h.uc_log.append(("map", uc.reg_read(UC_ARM64_REG_X0)))
        uc.reg_write(UC_ARM64_REG_X0, dst_buf)
    def c_map(c):
        h.c_log.append(("map", int(c.x[0])))
        c.x[0] = dst_buf
    def uc_flush(uc):
        h.uc_log.append(("flush", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1), uc.reg_read(UC_ARM64_REG_X2)))
    def c_flush(c):
        h.c_log.append(("flush", int(c.x[0]), int(c.x[1]), int(c.x[2])))

    h.register_stub(map_stub, uc_map, c_map, is_main_fn=False)
    h.register_stub(flush_stub, uc_flush, c_flush, is_main_fn=False)

    obj      = HEAP_BASE + 0x1000
    res      = HEAP_BASE + 0x1200
    idx_tbl  = HEAP_BASE + 0x1400
    inv_arr  = HEAP_BASE + 0x2000
    wm_arr   = HEAP_BASE + 0x4000
    buf_arr  = HEAP_BASE + 0x6000

    for tc in range(n_cases):
        h.zero_both(HEAP_BASE + 0x1000, 0x9000)
        smooth_cnt = 0 if tc == 0 else (rng.randint(0, 12))
        rigid_cnt  = 0 if tc == 1 else (rng.randint(0, 10))
        if tc == 2:
            smooth_cnt, rigid_cnt = 0, 0
        total_bones = smooth_cnt + rigid_cnt
        flush_sz = 0 if tc == 3 else (total_bones * 0x30 + 0x100)
        buf_idx  = rng.randint(0, 3)

        h.write_u64_both(obj + 0x00, res)
        h.write_u64_both(obj + 0x20, wm_arr)
        h.write_u64_both(obj + 0x40, buf_arr)
        h.write_u64_both(obj + 0x48, flush_sz)

        h.write_u64_both(res + 0x18, idx_tbl)
        h.write_u64_both(res + 0x20, inv_arr)
        h.write_both(res + 0x3a, struct.pack("<HH", smooth_cnt, rigid_cnt))

        buf_obj = buf_arr + buf_idx * 0x48
        flag_byte = 2 if (tc % 2 == 0) else 0
        h.write_both(buf_obj + 1, bytes([flag_byte]))
        h.write_u64_both(buf_obj + 8, 0xdead0000 + tc)

        n_wm = max(total_bones + 2, 8)
        for i in range(total_bones):
            bidx = rng.randint(0, n_wm - 1)
            h.write_both(idx_tbl + i * 2, struct.pack("<h", bidx))
        for i in range(smooth_cnt):
            vals = [rand_f32(rng, 4.0) for _ in range(12)]
            h.write_both(inv_arr + i * 0x30, struct.pack("<12f", *vals))
        for i in range(n_wm):
            vals = [rand_f32(rng, 4.0) for _ in range(16)]
            h.write_both(wm_arr + i * 0x40, struct.pack("<16f", *vals))

        h.run_both(
            0x02963080,
            regs={0: obj, 1: buf_idx},
            mem_regions=[(dst_buf, max(0x30, total_bones * 0x30 + 0x30))],
            check_logs=True,
        )
    print(f"  [PASS] 0x02963080 (g3d SkeletonObj matrix palette): {n_cases}/{n_cases} 0-ULP exact")


def test_02aa72f0(h: Harness, n_cases: int = 120):
    rng = random.Random(0x2aa72f0)
    h.clear_stubs()  # ZERO STUBS! Runs real ARM64 0x02aa72f0 + real ARM64 0x029aa3b0!

    out_poly  = HEAP_BASE + 0x1000
    out_isect = HEAP_BASE + 0x1100
    in_poly   = HEAP_BASE + 0x1200
    plane     = HEAP_BASE + 0x1300
    in_buf    = HEAP_BASE + 0x2000
    out_buf   = HEAP_BASE + 0x3000
    isect_buf = HEAP_BASE + 0x4000

    for tc in range(n_cases):
        h.zero_both(HEAP_BASE + 0x1000, 0x4000)
        n_verts = 0 if tc == 0 else (1 if tc == 1 else rng.randint(3, 12))
        cap_in  = n_verts if tc % 7 != 0 else max(1, n_verts - 1)  # test cap clamp too!
        cap_out = 32 if tc % 9 != 0 else 2

        h.write_u32_both(in_poly + 0x00, cap_in)
        h.write_u64_both(in_poly + 0x08, in_buf)
        h.write_u32_both(in_poly + 0x10, n_verts)

        h.write_u32_both(out_poly + 0x00, cap_out)
        h.write_u64_both(out_poly + 0x08, out_buf)
        h.write_u32_both(out_poly + 0x10, 0)

        h.write_u32_both(out_isect + 0x00, cap_out)
        h.write_u64_both(out_isect + 0x08, isect_buf)
        h.write_u32_both(out_isect + 0x10, 0)

        if tc == 2:
            # Coplanar / zero-den edge case
            pl = (0.0, 1.0, 0.0, 0.0)
        else:
            pl = (rand_f32(rng, 2.0), rand_f32(rng, 2.0), rand_f32(rng, 2.0), rand_f32(rng, 3.0))
        h.write_both(plane, struct.pack("<4f", *pl))

        for i in range(max(n_verts, 1)):
            v = (rand_f32(rng, 5.0), rand_f32(rng, 5.0), rand_f32(rng, 5.0))
            if tc == 2 and i % 2 == 0:
                v = (v[0], 0.0, v[2])
            h.write_both(in_buf + i * 12, struct.pack("<3f", *v))

        h.run_both(
            0x02aa72f0,
            regs={0: 0, 1: out_poly, 2: out_isect, 3: in_poly, 4: plane},
            mem_regions=[(out_poly, 0x200), (out_buf, 0x400), (isect_buf, 0x400)],
        )
    print(f"  [PASS] 0x02aa72f0 (occlusion polygon clipper, 0 stubs): {n_cases}/{n_cases} 0-ULP exact")


def test_01202000(h: Harness, n_cases: int = 120):
    rng = random.Random(0x1202000)
    h.clear_stubs()  # ZERO STUBS! Runs real ARM64 0x01202000 + 0x01202330 + all 0x02665e*!

    g_inited = HEAP_BASE + 0x100
    g_offs   = HEAP_BASE + 0x200
    h.write_u64_both(0x042d7c08, g_inited)
    h.write_u64_both(0x042d7c10, g_offs)

    self_va  = HEAP_BASE + 0x10000
    tbl_obj  = self_va + 0x64ff0
    holder   = HEAP_BASE + 0x2000
    bcsv_va  = HEAP_BASE + 0x3000
    ptr_arr  = HEAP_BASE + 0x5000
    mask_arr = HEAP_BASE + 0x6000

    HASH_HI = 0x287db05d
    HASH_LO = 0xd5692bff

    for tc in range(n_cases):
        h.zero_both(HEAP_BASE + 0x100, 0x6000)
        h.zero_both(tbl_obj, 0x200)

        mode = tc % 4  # 0: cached ptr_arr, 1: raw bcsv v0 (hdr=0xc), 2: raw bcsv v1 (hdr=0x1c), 3: empty/edge
        if tc % 3 == 0:
            # Uninitialized global cache
            h.write_both(g_inited, b"\x00")
        else:
            h.write_both(g_inited, b"\x01")
            h.write_both(g_offs, b"\xff" * 0x50)
            if tc % 5 == 0:
                # Pre-populated valid offsets
                h.write_u32_both(g_offs + 0, 4)
                h.write_u32_both(g_offs + 4, 5)

        n_rows = 0 if mode == 3 and tc % 8 == 3 else rng.randint(1, 20)
        hdr_flag = 1 if (mode == 2 or tc % 5 == 1) else 0
        hdr_sz   = 0x1c if hdr_flag else 0x0c
        col_cnt  = 3
        row_sz   = 8

        # Build BCSV file at bcsv_va
        h.write_u32_both(bcsv_va + 0, n_rows)
        h.write_u32_both(bcsv_va + 4, row_sz)
        h.write_both(bcsv_va + 8, struct.pack("<HB", col_cnt, hdr_flag))
        col_base = bcsv_va + hdr_sz
        # Columns: dummy, HASH_HI (offset 4), HASH_LO (offset 5) — sometimes omit one!
        h.write_both(col_base + 0, struct.pack("<II", 0x11111111, 6))
        if tc % 11 != 0:
            h.write_both(col_base + 8, struct.pack("<II", HASH_HI, 4))
        else:
            h.write_both(col_base + 8, struct.pack("<II", 0x22222222, 4))
        if tc % 13 != 0:
            h.write_both(col_base + 16, struct.pack("<II", HASH_LO, 5))
        else:
            h.write_both(col_base + 16, struct.pack("<II", 0x33333333, 5))

        rows_base = col_base + col_cnt * 8
        for i in range(n_rows):
            rva = rows_base + i * row_sz
            rel = 0 if (tc % 17 == 0 and i == 0) else (rva - bcsv_va)
            hi_b = rng.randint(0, 12)
            lo_b = rng.randint(0, 31)
            h.write_both(rva, struct.pack("<IBBBB", rel, hi_b, lo_b, 0, 0))
            h.write_u64_both(ptr_arr + i * 8, rva)

        h.write_u64_both(holder + 8, bcsv_va if not (mode == 3 and tc % 8 == 7) else 0)
        h.write_u64_both(tbl_obj + 0xb0, holder)

        if mode == 0:
            h.write_u32_both(tbl_obj + 0x1b0, n_rows)
            h.write_u64_both(tbl_obj + 0x1b8, ptr_arr)
            h.write_u32_both(tbl_obj + 0x1c0, n_rows)
        else:
            h.write_u32_both(tbl_obj + 0x1c0, 0)
            if tc % 2 == 0:
                h.write_u32_both(tbl_obj + 0xc8, n_rows)
                h.write_u64_both(tbl_obj + 0xd0, mask_arr)
                for i in range(n_rows):
                    h.write_both(mask_arr + i, bytes([0 if (i % 4 == 1) else 1]))

        w1 = rng.randint(0, 13)
        w2 = rng.randint(0, 32)
        h.run_both(
            0x01202000,
            regs={0: self_va, 1: w1, 2: w2},
            check_x0=True,
            mem_regions=[(g_inited, 0x10), (g_offs, 0x50)],
        )
    print(f"  [PASS] 0x01202000 (BCSV hot table search, 0 stubs): {n_cases}/{n_cases} 0-ULP exact")


def test_0171abb0(h: Harness, n_cases: int = 120):
    rng = random.Random(0x171abb0)
    h.clear_stubs()

    # Global pointers
    g_root_slot = HEAP_BASE + 0x100
    g_root      = HEAP_BASE + 0x120
    g_dflt_slot = HEAP_BASE + 0x180
    g_zero_vec  = HEAP_BASE + 0x190
    h.write_u64_both(0x042d0780, g_root_slot)
    h.write_u64_both(0x042e71b8, g_dflt_slot)
    h.write_u64_both(0x042d06b0, g_zero_vec)
    h.write_both(g_zero_vec, struct.pack("<3f", 0.0, 0.0, 0.0))
    h.write_u64_both(g_dflt_slot, 0x1122334455667788)

    # Dynamic mock state per test case
    state = {"flow": (1.0, 0.0, 0.0), "kind": 0, "b030": [0, 0, 0], "uv_ptr": 0, "height": 12.5}

    def make_stub_171dcd0(is_uc):
        def fn(obj):
            if is_uc:
                dst = obj.reg_read(UC_ARM64_REG_X0)
                src = obj.reg_read(UC_ARM64_REG_X1)
                wpos = bytes(obj.mem_read(src, 12))
                h.uc_log.append(("dcd0", dst, src, wpos))
                obj.mem_write(dst, struct.pack("<3f", *state["flow"]))
            else:
                dst, src = int(obj.x[0]), int(obj.x[1])
                wpos = h.read_c(src, 12)
                h.c_log.append(("dcd0", dst, src, wpos))
                raw = struct.pack("<3f", *state["flow"])
                ctypes.memmove(h.host_mem_ptr + dst, raw, 12)
        return fn

    def make_stub_1713bc0(is_uc):
        def fn(obj):
            p = obj.reg_read(UC_ARM64_REG_X0) if is_uc else int(obj.x[0])
            (h.uc_log if is_uc else h.c_log).append(("3bc0", p))
            raw = struct.pack("<Q", 0xCAFEBABE00000001)
            if is_uc: obj.mem_write(p, raw)
            else: ctypes.memmove(h.host_mem_ptr + p, raw, 8)
        return fn

    def make_stub_152b280(is_uc):
        def fn(obj):
            if is_uc:
                dst, src = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1)
                h.uc_log.append(("b280", dst, src))
                obj.mem_write(dst + 8, struct.pack("<ii", 7, -3))
            else:
                dst, src = int(obj.x[0]), int(obj.x[1])
                h.c_log.append(("b280", dst, src))
                ctypes.memmove(h.host_mem_ptr + dst + 8, struct.pack("<ii", 7, -3), 8)
        return fn

    def make_stub_1713e20(is_uc):
        def fn(obj):
            a = [obj.reg_read(r) for r in (UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3)] if is_uc else [int(obj.x[i]) for i in range(4)]
            (h.uc_log if is_uc else h.c_log).append(("3e20", *a))
        return fn

    def make_stub_1714060(is_uc):
        def fn(obj):
            if is_uc:
                h.uc_log.append(("4060", obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1), obj.reg_read(UC_ARM64_REG_X2)))
                obj.reg_write(UC_ARM64_REG_X0, state["kind"])
            else:
                h.c_log.append(("4060", int(obj.x[0]), int(obj.x[1]), int(obj.x[2])))
                obj.x[0] = state["kind"]
        return fn

    def make_stub_118b030(is_uc):
        def fn(obj):
            if is_uc:
                p1 = obj.reg_read(UC_ARM64_REG_X1)
                v = struct.unpack("<Q", obj.mem_read(p1, 8))[0]
                h.uc_log.append(("b030", obj.reg_read(UC_ARM64_REG_X0), v))
                idx = {2: 0, 0x20: 1, 0x1000: 2}[v]
                obj.reg_write(UC_ARM64_REG_X0, state["b030"][idx])
            else:
                p1 = int(obj.x[1])
                v = struct.unpack("<Q", h.read_c(p1, 8))[0]
                h.c_log.append(("b030", int(obj.x[0]), v))
                idx = {2: 0, 0x20: 1, 0x1000: 2}[v]
                obj.x[0] = state["b030"][idx]
        return fn

    def make_stub_28cdfb0(is_uc):
        def fn(obj):
            if is_uc:
                h.uc_log.append(("dfb0", obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1), obj.reg_read(UC_ARM64_REG_X2)))
                obj.reg_write(UC_ARM64_REG_X0, state["uv_ptr"])
            else:
                h.c_log.append(("dfb0", int(obj.x[0]), int(obj.x[1]), int(obj.x[2])))
                obj.x[0] = state["uv_ptr"]
        return fn

    def make_stub_17263f0(is_uc):
        def fn(obj):
            if is_uc:
                p0 = obj.reg_read(UC_ARM64_REG_X0)
                v = bytes(obj.mem_read(p0, 12))
                h.uc_log.append(("63f0", p0, v))
                obj.reg_write(UC_ARM64_REG_V0, f32_bits(state["height"]))
            else:
                p0 = int(obj.x[0])
                v = h.read_c(p0, 12)
                h.c_log.append(("63f0", p0, v))
                cpu_set_v32(obj, 0, f32_bits(state["height"]))
        return fn

    def make_stub_171bdd0(is_uc):
        def fn(obj):
            if is_uc:
                p0, p1, p2, w3 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1), obj.reg_read(UC_ARM64_REG_X2), obj.reg_read(UC_ARM64_REG_X3)
                in_q = bytes(obj.mem_read(p2, 16))
                h.uc_log.append(("bdd0", p0, p1, p2, w3, in_q))
                obj.mem_write(p1, struct.pack("<4f", 1.25, 2.5, -3.75, 0.0))
            else:
                p0, p1, p2, w3 = int(obj.x[0]), int(obj.x[1]), int(obj.x[2]), int(obj.x[3])
                in_q = h.read_c(p2, 16)
                h.c_log.append(("bdd0", p0, p1, p2, w3, in_q))
                ctypes.memmove(h.host_mem_ptr + p1, struct.pack("<4f", 1.25, 2.5, -3.75, 0.0), 16)
        return fn

    for addr, mk in [
        (0x0171dcd0, make_stub_171dcd0),
        (0x01713bc0, make_stub_1713bc0),
        (0x0152b280, make_stub_152b280),
        (0x01713e20, make_stub_1713e20),
        (0x01714060, make_stub_1714060),
        (0x0118b030, make_stub_118b030),
        (0x028cdfb0, make_stub_28cdfb0),
        (0x017263f0, make_stub_17263f0),
        (0x0171bdd0, make_stub_171bdd0),
    ]:
        h.register_stub(addr, mk(True), mk(False))

    arg_va   = HEAP_BASE + 0x1000
    em_va    = HEAP_BASE + 0x2000
    cfg_va   = HEAP_BASE + 0x3000
    res_va   = HEAP_BASE + 0x4000
    param_va = HEAP_BASE + 0x4500
    pos_arr  = HEAP_BASE + 0x5000
    vel_arr  = HEAP_BASE + 0x5400
    rot_arr  = HEAP_BASE + 0x5800
    m0_arr   = HEAP_BASE + 0x6000
    m1_arr   = HEAP_BASE + 0x6400
    m2_arr   = HEAP_BASE + 0x6800
    uv_va    = HEAP_BASE + 0x7000

    for tc in range(n_cases):
        h.zero_both(HEAP_BASE + 0x1000, 0x7000)
        h.write_u64_both(g_root_slot, g_root)
        h.write_u64_both(g_root + 0xc8, 0 if tc == 0 else 1)

        idx = rng.randint(0, 8)
        h.write_u64_both(arg_va + 0x10, 0 if tc == 1 else em_va)
        h.write_u32_both(arg_va + 0x20, idx)

        h.write_u64_both(em_va + 0xa0, cfg_va)
        h.write_u64_both(em_va + 0x1d0, pos_arr)
        h.write_u64_both(em_va + 0x1d8, vel_arr)
        h.write_u64_both(em_va + 0x1f8, rot_arr)
        h.write_u64_both(em_va + 0x210, m0_arr)
        h.write_u64_both(em_va + 0x218, m1_arr)
        h.write_u64_both(em_va + 0x220, m2_arr)
        h.write_u64_both(em_va + 0x240, res_va)
        h.write_u64_both(res_va + 0x318, param_va)

        mode = tc % 3  # 0, 1, 2
        h.write_both(cfg_va + 0x793, bytes([mode]))

        # Random invertible-ish matrices + occasional singular matrix (det=0)
        if tc == 2:
            mat = [0.0] * 16
        else:
            mat = [rand_f32(rng, 2.0) for _ in range(16)]
            # ensure non-zero diagonal usually
            mat[0] += 1.5; mat[5] += 1.5; mat[10] += 1.5
        h.write_both(em_va + 0x3d0, struct.pack("<16f", *mat))
        off = idx * 16
        h.write_both(m0_arr + off, struct.pack("<4f", *[rand_f32(rng, 2.0) + (1.5 if i == 0 else 0.0) for i in range(4)]))
        h.write_both(m1_arr + off, struct.pack("<4f", *[rand_f32(rng, 2.0) + (1.5 if i == 1 else 0.0) for i in range(4)]))
        h.write_both(m2_arr + off, struct.pack("<4f", *[rand_f32(rng, 2.0) + (1.5 if i == 2 else 0.0) for i in range(4)]))
        h.write_both(pos_arr + off, struct.pack("<4f", rand_f32(rng, 20.0), rand_f32(rng, 20.0), rand_f32(rng, 20.0), 0.0))
        h.write_both(rot_arr + off, struct.pack("<4f", 0.0, rand_f32(rng, 10.0), 0.0, 0.0))

        flags = rng.randint(0, 3)
        h.write_both(param_va + 0x00, struct.pack("<ff", rand_f32(rng, 3.0), rng.uniform(0.0, 360.0)))
        h.write_u32_both(param_va + 0x08, flags)
        h.write_both(param_va + 0x0c, struct.pack("<3f", rand_f32(rng, 5.0), rand_f32(rng, 5.0), rand_f32(rng, 5.0)))
        h.write_both(uv_va, struct.pack("<3f", rand_f32(rng, 1.5), rand_f32(rng, 1.5), rand_f32(rng, 1.5)))

        if tc == 3:
            state["flow"] = (0.0, 0.0, 0.0)
        elif tc == 4:
            state["flow"] = (0.0, 0.5, 2.0)  # vx == 0 branch!
        else:
            state["flow"] = (rand_f32(rng, 3.0), rand_f32(rng, 3.0), rand_f32(rng, 3.0))
        state["kind"] = rng.choice([0, 1, 4])
        state["b030"] = [rng.randint(0, 1), rng.randint(0, 1), rng.randint(0, 1)]
        state["uv_ptr"] = 0 if tc % 7 == 0 else uv_va
        state["height"] = rand_f32(rng, 15.0)

        h.run_both(
            0x0171abb0,
            regs={0: arg_va},
            mem_regions=[(pos_arr, 0x100), (vel_arr, 0x100), (rot_arr, 0x100), (uv_va, 0x20)],
            check_logs=True,
        )
    print(f"  [PASS] 0x0171abb0 (#1 hottest field wind/foliage + 2x 3x3 inv): {n_cases}/{n_cases} 0-ULP exact")


def test_02aa4a40(h: Harness, n_cases: int = 120):
    rng = random.Random(0x2aa4a40)
    h.clear_stubs()

    g_zero_vec = HEAP_BASE + 0x100
    g_up_vec   = HEAP_BASE + 0x120
    h.write_u64_both(0x042d06b0, g_zero_vec)
    h.write_u64_both(0x042e5f18, g_up_vec)
    h.write_both(g_zero_vec, struct.pack("<3f", 0.0, 0.0, 0.0))
    h.write_both(g_up_vec, struct.pack("<3f", 0.0, 1.0, 0.0))

    state = {}
    frust_mat_va = HEAP_BASE + 0x7000

    def mk_2a9fca0(is_uc):
        def fn(obj):
            if is_uc:
                dst, src = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1)
                h.uc_log.append(("fca0", dst, src, bytes(obj.mem_read(src, 0x30))))
                obj.mem_write(dst, struct.pack("<3f", *state["fca0"]))
            else:
                dst, src = int(obj.x[0]), int(obj.x[1])
                h.c_log.append(("fca0", dst, src, h.read_c(src, 0x30)))
                ctypes.memmove(h.host_mem_ptr + dst, struct.pack("<3f", *state["fca0"]), 12)
        return fn

    def mk_2aa7160(is_uc):
        def fn(obj):
            if is_uc:
                x0, x1 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1)
                h.uc_log.append(("7160", x0, x1, bytes(obj.mem_read(x1, 0x30))))
                obj.reg_write(UC_ARM64_REG_V0, f32_bits(state["7160"][0]))
                obj.reg_write(UC_ARM64_REG_V1, f32_bits(state["7160"][1]))
                obj.reg_write(UC_ARM64_REG_V2, f32_bits(state["7160"][2]))
            else:
                x0, x1 = int(obj.x[0]), int(obj.x[1])
                h.c_log.append(("7160", x0, x1, h.read_c(x1, 0x30)))
                cpu_set_v32(obj, 0, f32_bits(state["7160"][0]))
                cpu_set_v32(obj, 1, f32_bits(state["7160"][1]))
                cpu_set_v32(obj, 2, f32_bits(state["7160"][2]))
        return fn

    def mk_1058f00(is_uc):
        def fn(obj):
            if is_uc:
                dst, src = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1)
                h.uc_log.append(("8f00", dst, src))
                obj.mem_write(dst, state["inv34"])
            else:
                dst, src = int(obj.x[0]), int(obj.x[1])
                h.c_log.append(("8f00", dst, src))
                ctypes.memmove(h.host_mem_ptr + dst, state["inv34"], 0x30)
        return fn

    def mk_2a9fda0(is_uc):
        def fn(obj):
            if is_uc:
                x0, x1, x2, x3 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1), obj.reg_read(UC_ARM64_REG_X2), obj.reg_read(UC_ARM64_REG_X3)
                h.uc_log.append(("fda0", x0, x1, x2, x3, bytes(obj.mem_read(x2, 12))))
                obj.mem_write(x0, state["L34"])
            else:
                x0, x1, x2, x3 = int(obj.x[0]), int(obj.x[1]), int(obj.x[2]), int(obj.x[3])
                h.c_log.append(("fda0", x0, x1, x2, x3, h.read_c(x2, 12)))
                ctypes.memmove(h.host_mem_ptr + x0, state["L34"], 0x30)
        return fn

    def mk_2aa8e10(is_uc):
        def fn(obj):
            if is_uc:
                x0, x1, x2, x3 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1), obj.reg_read(UC_ARM64_REG_X2), obj.reg_read(UC_ARM64_REG_X3)
                h.uc_log.append(("8e10", x0, x1, x2, x3, bytes(obj.mem_read(x1, 24)), bytes(obj.mem_read(x2, 0x40))))
                obj.mem_write(x1, state["aabb"])
            else:
                x0, x1, x2, x3 = int(obj.x[0]), int(obj.x[1]), int(obj.x[2]), int(obj.x[3])
                h.c_log.append(("8e10", x0, x1, x2, x3, h.read_c(x1, 24), h.read_c(x2, 0x40)))
                ctypes.memmove(h.host_mem_ptr + x1, state["aabb"], 24)
        return fn

    def mk_29a8a10(is_uc):
        def fn(obj):
            if is_uc:
                dst, src = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1)
                h.uc_log.append(("8a10", dst, src, bytes(obj.mem_read(src, 0x40))))
                obj.mem_write(dst, state["inv44"])
            else:
                dst, src = int(obj.x[0]), int(obj.x[1])
                h.c_log.append(("8a10", dst, src, h.read_c(src, 0x40)))
                ctypes.memmove(h.host_mem_ptr + dst, state["inv44"], 0x40)
        return fn

    def mk_29a7900(is_uc):
        def fn(obj):
            if is_uc:
                x0 = obj.reg_read(UC_ARM64_REG_X0)
                fs = [obj.reg_read(r) & 0xFFFFFFFF for r in (UC_ARM64_REG_V0, UC_ARM64_REG_V1, UC_ARM64_REG_V2, UC_ARM64_REG_V3, UC_ARM64_REG_V4, UC_ARM64_REG_V5)]
                h.uc_log.append(("7900", x0, *fs))
            else:
                x0 = int(obj.x[0])
                fs = [cpu_get_v32(obj, i) for i in range(6)]
                h.c_log.append(("7900", x0, *fs))
        return fn

    def mk_29a6c70(is_uc):
        def fn(obj):
            if is_uc:
                h.uc_log.append(("6c70", obj.reg_read(UC_ARM64_REG_X0)))
                obj.reg_write(UC_ARM64_REG_X0, frust_mat_va)
            else:
                h.c_log.append(("6c70", int(obj.x[0])))
                obj.x[0] = frust_mat_va
        return fn

    for addr, mk in [
        (0x02a9fca0, mk_2a9fca0),
        (0x02aa7160, mk_2aa7160),
        (0x01058f00, mk_1058f00),
        (0x02a9fda0, mk_2a9fda0),
        (0x02aa8e10, mk_2aa8e10),
        (0x029a8a10, mk_29a8a10),
        (0x029a7900, mk_29a7900),
        (0x029a6c70, mk_29a6c70),
    ]:
        h.register_stub(addr, mk(True), mk(False))

    self_va = HEAP_BASE + 0x1000
    out_va  = HEAP_BASE + 0x2000
    proj_va = HEAP_BASE + 0x3000
    view_va = HEAP_BASE + 0x3100
    cam_va  = HEAP_BASE + 0x3200

    success_count = 0
    for tc in range(n_cases):
        h.zero_both(HEAP_BASE + 0x1000, 0x6800)

        h.write_f32_both(self_va + 0x13c, rng.uniform(0.1, 5.0))
        h.write_f32_both(self_va + 0x14c, rng.uniform(10.0, 100.0))

        # Build well-conditioned matrices so most cases reach return 1, plus edge cases returning 0
        proj = [rand_f32(rng, 2.0) for _ in range(16)]
        proj[0] = rng.uniform(0.5, 2.0); proj[5] = rng.uniform(0.5, 2.0)
        proj[10] = -1.0; proj[15] = rng.uniform(1.0, 4.0)
        view = [rand_f32(rng, 1.5) for _ in range(12)]
        view[0] += 1.0; view[5] += 1.0; view[10] += 1.0
        cam  = [rand_f32(rng, 1.5) for _ in range(12)]
        cam[8] = rng.uniform(-0.3, 0.3); cam[9] = rng.uniform(-0.3, 0.3)
        cam[10] = rng.uniform(-1.5, -0.5); cam[11] = rng.uniform(-20.0, -5.0)

        h.write_both(proj_va, struct.pack("<16f", *proj))
        h.write_both(view_va, struct.pack("<12f", *view))
        h.write_both(cam_va, struct.pack("<12f", *cam))

        state["fca0"] = (0.0, 0.0, 0.0) if tc == 0 else (rand_f32(rng, 2.0) + 0.5, rand_f32(rng, 2.0), rand_f32(rng, 2.0) + 0.5)
        state["7160"] = (rand_f32(rng, 3.0), rand_f32(rng, 3.0), rand_f32(rng, 3.0))
        state["inv34"] = struct.pack("<12f", *[rand_f32(rng, 2.0) for _ in range(12)])
        state["L34"]   = struct.pack("<12f", *[rand_f32(rng, 2.0) for _ in range(12)])
        min_z = rng.uniform(-2.0, -0.2)
        max_z = rng.uniform(0.2, 2.0)
        state["aabb"]  = struct.pack("<6f", -1.0, -1.0, min_z, 1.0, 1.0, max_z)

        inv44 = [rand_f32(rng, 1.5) for _ in range(16)]
        if tc % 5 == 1:
            # Force abs(s11) <= eps branch!
            inv44[1] = inv44[5] = inv44[9] = 0.0
        inv44[15] = rng.uniform(2.0, 5.0)
        state["inv44"] = struct.pack("<16f", *inv44)

        frust = [rand_f32(rng, 2.0) for _ in range(16)]
        h.write_both(frust_mat_va, struct.pack("<16f", *frust))

        s0_in = f32_bits(rng.uniform(-2.0, 2.0))
        s1_in = f32_bits(rng.uniform(-2.0, 2.0))

        h.run_both(
            0x02aa4a40,
            regs={0: self_va, 1: out_va, 2: proj_va, 3: view_va, 4: cam_va},
            fregs={0: s0_in, 1: s1_in},
            check_x0=True,
            mem_regions=[(self_va + 0x200, 0x80), (out_va, 0x40)],
            check_logs=True,
        )
        if h.mu.reg_read(UC_ARM64_REG_X0) == 1:
            success_count += 1
    assert success_count > 10, f"Expected full-path successes in 0x02aa4a40, got only {success_count}"
    print(f"  [PASS] 0x02aa4a40 (LiSPSM / occlusion 4x4 builder, {success_count} full-path): {n_cases}/{n_cases} 0-ULP exact")


def test_028d8760(h: Harness, n_cases: int = 120):
    rng = random.Random(0x28d8760)
    h.clear_stubs()

    cb_addrs = [STUB_BASE + 0x300 + i * 0x10 for i in range(8)]

    def mk_cb(tag, is_uc):
        def fn(obj):
            if is_uc:
                p = obj.reg_read(UC_ARM64_REG_X0)
                h.uc_log.append((tag, p, bytes(obj.mem_read(p, 0x24))))
                # Mutate user ptr at [p+0]
                u = struct.unpack("<Q", obj.mem_read(p, 8))[0]
                obj.mem_write(p, struct.pack("<Q", (u ^ 0x55) & 0xFFFFFFFFFFFFFFFF))
            else:
                p = int(obj.x[0])
                h.c_log.append((tag, p, h.read_c(p, 0x24)))
                u = struct.unpack("<Q", h.read_c(p, 8))[0]
                ctypes.memmove(h.host_mem_ptr + p, struct.pack("<Q", (u ^ 0x55) & 0xFFFFFFFFFFFFFFFF), 8)
        return fn

    for i, a in enumerate(cb_addrs):
        h.register_stub(a, mk_cb(f"cb{i}", True), mk_cb(f"cb{i}", False), is_main_fn=False)

    def mk_28dfc50(is_uc):
        def fn(obj):
            if is_uc:
                args = [obj.reg_read(r) for r in (UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3, UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7)]
                age_u = obj.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF
                sp = obj.reg_read(UC_ARM64_REG_SP)
                st0 = struct.unpack("<Q", obj.mem_read(sp, 8))[0]
                h.uc_log.append(("fc50", *args, age_u, st0))
                # Update pos += vel*0.1, vel *= 0.99, birth += 0.01
                px, py, pz = struct.unpack("<3f", obj.mem_read(args[1], 12))
                vx, vy, vz = struct.unpack("<3f", obj.mem_read(args[2], 12))
                obj.mem_write(args[1], struct.pack("<3f", px + vx * 0.1, py + vy * 0.1, pz + vz * 0.1))
                obj.mem_write(args[2], struct.pack("<3f", vx * 0.5, vy * 0.5, vz * 0.5))
            else:
                args = [int(obj.x[i]) for i in range(8)]
                age_u = cpu_get_v32(obj, 0)
                st0 = struct.unpack("<Q", h.read_c(int(obj.sp), 8))[0]
                h.c_log.append(("fc50", *args, age_u, st0))
                px, py, pz = struct.unpack("<3f", h.read_c(args[1], 12))
                vx, vy, vz = struct.unpack("<3f", h.read_c(args[2], 12))
                ctypes.memmove(h.host_mem_ptr + args[1], struct.pack("<3f", px + vx * 0.1, py + vy * 0.1, pz + vz * 0.1), 12)
                ctypes.memmove(h.host_mem_ptr + args[2], struct.pack("<3f", vx * 0.5, vy * 0.5, vz * 0.5), 12)
        return fn

    def mk_28d7340(is_uc):
        def fn(obj):
            if is_uc:
                x1, x2, x3 = obj.reg_read(UC_ARM64_REG_X1), obj.reg_read(UC_ARM64_REG_X2), obj.reg_read(UC_ARM64_REG_X3)
                h.uc_log.append(("7340", x1, x2, x3))
                m1 = struct.pack("<16f", *[float(i + 1) * 0.25 for i in range(16)])
                m2 = struct.pack("<16f", *[float(i + 2) * 0.25 for i in range(16)])
                obj.mem_write(x1, m1); obj.mem_write(x2, m2)
            else:
                x1, x2, x3 = int(obj.x[1]), int(obj.x[2]), int(obj.x[3])
                h.c_log.append(("7340", x1, x2, x3))
                m1 = struct.pack("<16f", *[float(i + 1) * 0.25 for i in range(16)])
                m2 = struct.pack("<16f", *[float(i + 2) * 0.25 for i in range(16)])
                ctypes.memmove(h.host_mem_ptr + x1, m1, 64)
                ctypes.memmove(h.host_mem_ptr + x2, m2, 64)
        return fn

    def mk_28d75e0(is_uc):
        def fn(obj):
            if is_uc:
                args = [obj.reg_read(r) for r in (UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3, UC_ARM64_REG_X4, UC_ARM64_REG_X5)]
                s0_u = obj.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF
                em = args[5]
                p_pos = struct.unpack("<Q", obj.mem_read(em + 0x678, 8))[0]
                p_vel = struct.unpack("<Q", obj.mem_read(em + 0x680, 8))[0]
                cpos = bytes(obj.mem_read(p_pos, 16))
                cvel = bytes(obj.mem_read(p_vel, 16))
                h.uc_log.append(("75e0", *args, s0_u, cpos, cvel))
            else:
                args = [int(obj.x[i]) for i in range(6)]
                s0_u = cpu_get_v32(obj, 0)
                em = args[5]
                p_pos = struct.unpack("<Q", h.read_c(em + 0x678, 8))[0]
                p_vel = struct.unpack("<Q", h.read_c(em + 0x680, 8))[0]
                cpos = h.read_c(p_pos, 16)
                cvel = h.read_c(p_vel, 16)
                h.c_log.append(("75e0", *args, s0_u, cpos, cvel))
        return fn

    h.register_stub(0x028dfc50, mk_28dfc50(True), mk_28dfc50(False))
    h.register_stub(0x028d7340, mk_28d7340(True), mk_28d7340(False))
    h.register_stub(0x028d75e0, mk_28d75e0(True), mk_28d75e0(False))

    em      = HEAP_BASE + 0x1000
    res     = HEAP_BASE + 0x2000
    cfg     = HEAP_BASE + 0x2800
    ptcl_in = HEAP_BASE + 0x3800
    ch_arr  = HEAP_BASE + 0x4000
    gpu_buf = HEAP_BASE + 0x5000
    cb_tbls = HEAP_BASE + 0x5200
    ch_em0  = HEAP_BASE + 0x6000
    ch_em1  = HEAP_BASE + 0x7000
    ch_cfg0 = HEAP_BASE + 0x8000
    ch_cfg1 = HEAP_BASE + 0x9000
    ch_res0 = HEAP_BASE + 0xa000
    ch_desc = HEAP_BASE + 0xa400
    src_arrs = [HEAP_BASE + 0x10000 + i * 0x400 for i in range(11)]
    dst_arrs = [HEAP_BASE + 0x14000 + i * 0x400 for i in range(11)]

    for tc in range(n_cases):
        h.zero_both(HEAP_BASE + 0x1000, 0x17000)

        n_ptcl = 0 if tc == 0 else rng.randint(1, 6)
        h.write_u32_both(em + 0x14, 42)
        h.write_u32_both(em + 0x28, n_ptcl)
        h.write_f32_both(em + 0x44, rng.uniform(5.0, 20.0))
        h.write_f32_both(em + 0x48, 1.0)
        h.write_u64_both(em + 0xa0, cfg)
        h.write_u64_both(em + 0xb0, ptcl_in)
        h.write_u64_both(em + 0xb8, ch_arr)
        h.write_u64_both(em + 0xc0, gpu_buf)
        h.write_u64_both(em + 0x240, res)

        # Arrays 0x1d0..0x220
        for i in range(11):
            h.write_u64_both(em + 0x1d0 + i * 8, src_arrs[i])
            for p in range(n_ptcl):
                h.write_both(src_arrs[i] + p * 16, struct.pack("<4f", *[rand_f32(rng, 2.0) for _ in range(4)]))

        # GPU buffer dst pointers (optionally NULL for +0x30 and +0x40)
        for i in range(6):
            h.write_u64_both(gpu_buf + i * 8, dst_arrs[i])
        if tc % 3 != 0:
            h.write_u64_both(gpu_buf + 0x30, dst_arrs[6])
            h.write_u64_both(gpu_buf + 0x38, dst_arrs[7])
        if tc % 4 != 0:
            h.write_u64_both(gpu_buf + 0x40, dst_arrs[8])
            h.write_u64_both(gpu_buf + 0x48, dst_arrs[9])
            h.write_u64_both(gpu_buf + 0x50, dst_arrs[10])

        # Emitter matrices (+0x3d0..+0x44f)
        h.write_both(em + 0x3d0, struct.pack("<32f", *[rand_f32(rng, 2.0) for _ in range(32)]))
        h.write_both(cfg + 0x792, bytes([1 if tc % 7 == 0 else 0, rng.randint(0, 2)]))

        # Callbacks (optional)
        if tc % 2 == 0:
            h.write_u64_both(res + 0x290, 1)
            p_4d0 = cb_tbls
            p_4d0_0 = cb_tbls + 0x10
            p_4d0_cb = cb_tbls + 0x40
            h.write_u64_both(em + 0x4d0, p_4d0)
            h.write_u64_both(p_4d0, p_4d0_0)
            h.write_u64_both(p_4d0_0 + 0x28, p_4d0_cb)
            h.write_u64_both(p_4d0_cb + 0x40, cb_addrs[0] if rng.random() < 0.7 else 0)
            h.write_u64_both(p_4d0_cb + 0x48, cb_addrs[1] if rng.random() < 0.7 else 0)
        if tc % 3 == 0:
            h.write_u64_both(em + 0x480, cb_tbls + 0x100)
            h.write_u64_both(cb_tbls + 0x140, cb_addrs[2])
            h.write_u64_both(cb_tbls + 0x148, cb_addrs[3])
        if tc % 5 == 0:
            h.write_u64_both(em + 0x470, cb_tbls + 0x200)
            h.write_u64_both(cb_tbls + 0x240, cb_addrs[4])
            h.write_u64_both(cb_tbls + 0x248, cb_addrs[5])
            h.write_u64_both(em + 0x478, cb_tbls + 0x300)
            h.write_u64_both(cb_tbls + 0x340, cb_addrs[6])
            h.write_u64_both(cb_tbls + 0x348, cb_addrs[7])

        # Child emitters (spawner + follower)
        n_ch = 2 if tc % 2 == 0 else 0
        h.write_u32_both(res + 0x88, n_ch)
        if n_ch > 0:
            h.write_u64_both(em + 0x248, ch_desc)
            h.write_u64_both(em + 0x250, ch_desc + 0x20)
            h.write_u64_both(ch_desc + 0x10, ch_cfg0)
            h.write_u64_both(ch_desc + 0x30, ch_cfg1)

            # Child 0: spawner (cfg+0x82c == 0)
            h.write_u64_both(ch_em0 + 0x98, 0x11110000)
            h.write_u64_both(ch_em0 + 0xa0, ch_cfg0)
            h.write_u64_both(ch_em0 + 0x240, ch_res0)
            h.write_f32_both(ch_em0 + 0x44, 0.0 if tc % 4 == 0 else 1.0)
            h.write_both(ch_res0 + 2, bytes([1 if tc % 8 == 0 else 0]))
            h.write_both(ch_em0 + 0x2d0, struct.pack("<32f", *[rand_f32(rng, 2.0) for _ in range(32)]))
            h.write_both(ch_cfg0 + 0x793, bytes([1 if tc % 3 == 0 else 0]))
            h.write_both(ch_cfg0 + 0x82c, b"\x00")
            h.write_both(ch_cfg0 + 0x838, bytes([tc % 2]))
            h.write_both(ch_cfg0 + 0x83a, bytes([1]))
            h.write_u32_both(ch_cfg0 + 0x840, rng.randint(0, 50))
            h.write_u32_both(ch_cfg0 + 0x844, rng.randint(1, 20))

            # Child 1: follower (cfg+0x82c == 1)
            h.write_u64_both(ch_em1 + 0x98, 0x22220000)
            h.write_u64_both(ch_em1 + 0xa0, ch_cfg1)
            h.write_u32_both(ch_em1 + 0x5e8, 42)
            h.write_both(ch_cfg1 + 0x82c, b"\x01")

        # Particles
        for p in range(n_ptcl):
            pi = ptcl_in + p * 0x20
            active = 0 if (p == 0 and tc % 6 == 0) else 1
            birth  = rng.uniform(0.0, 10.0)
            life   = rng.uniform(0.5, 25.0) if (p % 3 != 0) else 0.1  # mix alive & dead!
            h.write_u32_both(pi + 0x00, active)
            h.write_f32_both(pi + 0x08, birth)
            h.write_f32_both(pi + 0x0c, life)
            h.write_u64_both(pi + 0x10, 0xaaaa0000 + p)
            h.write_u64_both(pi + 0x18, 0xbbbb0000 + p)
            if n_ch > 0:
                cr = ch_arr + p * 0x158
                h.write_u64_both(cr + 0x00, ch_em0)
                h.write_u64_both(cr + 0x08, ch_em1)
                h.write_f32_both(cr + 0x80, rng.uniform(0.0, 15.0))
                h.write_both(cr + 0x148, bytes([p % 2]))

        h.run_both(
            0x028d8760,
            regs={0: 0x06600000, 1: em},
            mem_regions=[
                (em, 0x500),
                (ptcl_in, 0x200),
                (ch_em0, 0x700),
                (ch_em1, 0x700),
                (HEAP_BASE + 0x10000, 0x7000),
            ],
            check_logs=True,
        )
    print(f"  [PASS] 0x028d8760 (#3 hottest nn::vfx particle loop + 11 memcpys): {n_cases}/{n_cases} 0-ULP exact")


def main():
    with tempfile.TemporaryDirectory() as tmp:
        lib = compile_host_lib(Path(tmp))
        cnt = lib.test_entry_count()
        pcs = [lib.test_entry_pc(i) for i in range(cnt)]
        expected = [0x02963080, 0x02aa72f0, 0x01202000, 0x0171abb0, 0x02aa4a40, 0x028d8760]
        print(f"Compiled game_hot_hle_t5.c cleanly ({cnt} HLE entries: {[hex(x) for x in pcs]}).")
        assert set(pcs) == set(expected), f"Entry mismatch: {pcs} vs {expected}"

        h = Harness(DEFAULT_MAIN_NSO, lib)
        test_02963080(h, 120)
        test_02aa72f0(h, 120)
        test_01202000(h, 120)
        test_0171abb0(h, 120)
        test_02aa4a40(h, 120)
        test_028d8760(h, 120)
        print(f"\nALL 6 TIER-5 HLEs PASSED: 720/720 Unicorn ARM64 0-ULP bit-exact tests!")


if __name__ == "__main__":
    main()
