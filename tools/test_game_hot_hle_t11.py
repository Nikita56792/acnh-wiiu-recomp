#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for runtime/hle/game_hot_hle_t11.c.

Compiles runtime/hle/game_hot_hle_t11.c on the host (using the real runtime/include/cpu.h and
guest_mem.h) and runs Unicorn UC_ARCH_ARM64 directly on the actual ACNH v1.0.0 `main` NSO bytes
across randomized + targeted edge-case inputs for EVERY Tier-11 HLE function:
  1. 0x029a5230: sead::LookAtCamera::doUpdateMatrix (139 insns / 70 FP, IEEE-754 sqrtf)
  2. 0x02ad76c0: gsys::ModelUnit 3x4->4x4 transpose + scale store (36 insns pure leaf)
  3. 0x029a7800: sead::OrthoProjection::doUpdateMatrixImpl_ (39 insns pure leaf)
  4. 0x028d92f0: nn::vfx Ptcl emitter color/param updater (+ inlined 0x028cfe00 / 0x028cfd80)
  5. 0x014de3a0: Double-buffered 9 KiB (0x2400) field-grid flip (all-zero, sparse, full, externally-modified prev)
  6. 0x019f0730: 2x2 tile-area clearance & item-layer check
  7. 0x019f2ad0: 4-corner ground-attribute water/special check
  8. 0x031ff0e0: JobPool barrier spin-wait drainer (0-spin, 1-spin, multi-spin >= 2 logging, all skip modes)
  9. 0x0152fef0: ItemLayerCacheUpdate (early-out + active/null/bit0-filtered layer sweeps)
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
    UC_ARM64_REG_CPACR_EL1,
)

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "recomp"))
from nso import Nso, R_AARCH64_RELATIVE

DEFAULT_MAIN_NSO = ROOT / "build" / "title" / "content" / "exefs" / "main"
FALLBACK_MAIN_NSO = Path(os.environ.get("ACNH_GAME_DIR", "game/decrypted")) / "exefs/main"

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
#include "game_hot_hle_t11.h"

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
    (void)game_hot_hle_t11_entries(&n);
    return n;
}

uint32_t test_entry_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t11_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t11_entries(&n);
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


def compile_host_lib(tmpdir: Path, extra_cflags: list[str] = None, lib_name: str = "libgame_hot_hle_t11_test.dylib") -> ctypes.CDLL:
    harness_c = tmpdir / "harness.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmpdir / lib_name
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        *(extra_cflags or []),
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t11.c"),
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


def rand_f32(rng: random.Random, scale: float = 10.0) -> float:
    if rng.random() < 0.10:
        return rng.choice([0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 1e-4, -1e-4, 2.0, -2.0])
    return rng.uniform(-scale, scale)


def cpu_set_v32(cpu: Cpu, idx: int, u32: int):
    raw = struct.pack("<I", u32 & 0xFFFFFFFF) + b"\x00" * 12
    for i in range(16):
        cpu.v[idx].b[i] = raw[i]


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
        self._uc_orig_insns: dict[int, bytes] = {}
        self._saved_data_writes: dict[int, bytes] = {}

        # GOT entries for PLT imports used by Tier-11 functions
        self.plt_targets = {
            0x0320e570: (0x042ce880, STUB_BASE + 0x100),  # sqrtf
            0x0320e430: (0x042ce7e0, STUB_BASE + 0x110),  # memcpy
            0x0320e440: (0x042ce7e8, STUB_BASE + 0x120),  # memset
            0x0320e5c0: (0x042ce8a8, STUB_BASE + 0x130),  # nn::os::GetTlsValue
            0x0320f7d0: (0x042cf1b0, STUB_BASE + 0x140),  # nn::os::YieldThread
            0x032105c0: (0x042cf8a8, STUB_BASE + 0x150),  # nn::os::TryPeekMessageQueue
            0x032105d0: (0x042cf8b0, STUB_BASE + 0x160),  # nn::os::PeekMessageQueue
        }
        for _plt, (got, stub_pc) in self.plt_targets.items():
            self.mu.mem_write(stub_pc, ARM64_RET_INSN)
            raw = struct.pack("<Q", stub_pc)
            self.mu.mem_write(got, raw)
            ctypes.memmove(self.host_mem_ptr + got, raw, 8)

        def uc_hook(uc, addr, size, user_data):
            fn = self.uc_stubs.get(addr)
            if fn is not None:
                fn(uc)

        self.mu.hook_add(UC_HOOK_CODE, uc_hook)

        def c_guest_cb(cpu_ptr, addr):
            fn = self.c_stubs.get(addr)
            if fn is None:
                raise RuntimeError(f"Unstubbed C guest_call to 0x{addr:08x}")
            fn(cpu_ptr.contents)

        self._c_cb_ref = GUEST_CALL_CB(c_guest_cb)
        self.lib.test_set_guest_callback(self._c_cb_ref)

    def clear_stubs(self):
        for addr, orig in self._uc_orig_insns.items():
            self.mu.mem_write(addr, orig)
        self._uc_orig_insns.clear()
        self.uc_stubs.clear()
        self.c_stubs.clear()
        # Restore saved data writes in main image
        for addr, orig in self._saved_data_writes.items():
            self.mu.mem_write(addr, orig)
            ctypes.memmove(self.host_mem_ptr + addr, orig, len(orig))
        self._saved_data_writes.clear()

        # Default PLT stubs for sqrtf, memcpy, memset
        self._install_default_plt_stubs()

    def _install_default_plt_stubs(self):
        # sqrtf PLT stub
        sqrt_pc = self.plt_targets[0x0320e570][1]
        def uc_sqrtf(uc):
            u = uc.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF
            uc.reg_write(UC_ARM64_REG_V0, self.lib.test_host_sqrtf_bits(u))
        self.uc_stubs[sqrt_pc] = uc_sqrtf

        # memcpy PLT stub
        memcpy_pc = self.plt_targets[0x0320e430][1]
        def uc_memcpy(uc):
            dst = uc.reg_read(UC_ARM64_REG_X0)
            src = uc.reg_read(UC_ARM64_REG_X1)
            n   = uc.reg_read(UC_ARM64_REG_X2)
            if n > 0:
                data = bytes(uc.mem_read(src, n))
                uc.mem_write(dst, data)
            uc.reg_write(UC_ARM64_REG_X0, dst)
        self.uc_stubs[memcpy_pc] = uc_memcpy

        # memset PLT stub
        memset_pc = self.plt_targets[0x0320e440][1]
        def uc_memset(uc):
            dst = uc.reg_read(UC_ARM64_REG_X0)
            val = uc.reg_read(UC_ARM64_REG_X1) & 0xFF
            n   = uc.reg_read(UC_ARM64_REG_X2)
            if n > 0:
                uc.mem_write(dst, bytes([val]) * n)
            uc.reg_write(UC_ARM64_REG_X0, dst)
        self.uc_stubs[memset_pc] = uc_memset

    def stub_guest_fn(self, addr: int, uc_fn, c_fn):
        if addr not in self._uc_orig_insns:
            self._uc_orig_insns[addr] = bytes(self.mu.mem_read(addr, 4))
        self.mu.mem_write(addr, ARM64_RET_INSN)
        self.uc_stubs[addr] = uc_fn
        self.c_stubs[addr] = c_fn

    def stub_vfn(self, addr: int, uc_fn, c_fn):
        self.mu.mem_write(addr, ARM64_RET_INSN)
        self.uc_stubs[addr] = uc_fn
        self.c_stubs[addr] = c_fn

    def stub_plt(self, plt_addr: int, uc_fn, c_fn):
        stub_pc = self.plt_targets[plt_addr][1]
        self.uc_stubs[stub_pc] = uc_fn
        self.c_stubs[plt_addr] = c_fn

    def write_bytes_both(self, addr: int, data: bytes):
        if MAIN_BASE <= addr < MAIN_BASE + self.main_img_size and addr not in self._saved_data_writes:
            self._saved_data_writes[addr] = bytes(self.mu.mem_read(addr, len(data)))
        self.mu.mem_write(addr, data)
        ctypes.memmove(self.host_mem_ptr + addr, data, len(data))

    def write_u8_both(self, addr: int, val: int):
        self.write_bytes_both(addr, struct.pack("<B", val & 0xFF))

    def write_u32_both(self, addr: int, val: int):
        self.write_bytes_both(addr, struct.pack("<I", val & 0xFFFFFFFF))

    def write_u64_both(self, addr: int, val: int):
        self.write_bytes_both(addr, struct.pack("<Q", val & 0xFFFFFFFFFFFFFFFF))

    def write_f32_both(self, addr: int, val: float):
        self.write_bytes_both(addr, struct.pack("<f", val))

    def read_uc(self, addr: int, size: int) -> bytes:
        return bytes(self.mu.mem_read(addr, size))

    def read_host(self, addr: int, size: int) -> bytes:
        return ctypes.string_at(self.host_mem_ptr + addr, size)

    def read_u32_both(self, addr: int) -> tuple[int, int]:
        return (
            struct.unpack("<I", self.read_uc(addr, 4))[0],
            struct.unpack("<I", self.read_host(addr, 4))[0],
        )

    def read_u64_both(self, addr: int) -> tuple[int, int]:
        return (
            struct.unpack("<Q", self.read_uc(addr, 8))[0],
            struct.unpack("<Q", self.read_host(addr, 8))[0],
        )

    def run_both(self, fn_pc: int, x_regs: dict[int, int], v_regs: dict[int, int] | None = None,
                 sp: int = STACK_BASE + STACK_SIZE - 0x1000) -> tuple[int, int]:
        v_regs = v_regs or {}

        # 1. Run Unicorn AArch64 on actual `main` binary
        self.mu.reg_write(UC_ARM64_REG_SP, sp)
        self.mu.reg_write(UC_ARM64_REG_X30, RET_LR)
        uc_x_map = [
            UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
            UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
            UC_ARM64_REG_X8,
        ]
        uc_v_map = [UC_ARM64_REG_V0, UC_ARM64_REG_V1, UC_ARM64_REG_V2, UC_ARM64_REG_V3]
        for i, r in enumerate(uc_x_map):
            self.mu.reg_write(r, x_regs.get(i, 0))
        for i, r in enumerate(uc_v_map):
            self.mu.reg_write(r, v_regs.get(i, 0))
        self.mu.emu_start(fn_pc, RET_LR)
        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)

        # 2. Run compiled C HLE
        cpu = Cpu()
        cpu.sp = sp
        cpu.x[30] = RET_LR
        cpu.mem = self.host_mem_ptr
        for i, val in x_regs.items():
            cpu.x[i] = val
        for i, val in v_regs.items():
            cpu_set_v32(cpu, i, val)
        ok = self.lib.test_invoke(fn_pc, ctypes.byref(cpu))
        assert ok == 1, f"HLE 0x{fn_pc:08x} not found in T11 table!"
        assert cpu.sp == sp, f"SP clobbered by 0x{fn_pc:08x}: 0x{cpu.sp:x} != 0x{sp:x}"
        assert cpu.x[30] == RET_LR, f"LR clobbered by 0x{fn_pc:08x}: 0x{cpu.x[30]:x} != 0x{RET_LR:x}"
        return uc_x0, cpu.x[0]


# ============================================================================
# 1. Test 0x029a5230: sead::LookAtCamera::doUpdateMatrix
# ============================================================================

def test_029a5230(h: Harness, rng: random.Random) -> int:
    h.clear_stubs()
    cam = HEAP_BASE + 0x1000
    dst = HEAP_BASE + 0x1200
    n_cases = 150

    for t in range(n_cases):
        # Fill dst with sentinel pattern so early-out is verified bit-exact
        sentinel = bytes(rng.getrandbits(8) for _ in range(0x30))
        h.write_bytes_both(dst, sentinel)

        if t == 0:
            # pos == at exact early-out
            pos = (1.5, -2.25, 3.75)
            at  = (1.5, -2.25, 3.75)
            up  = (0.0, 1.0, 0.0)
        elif t == 1:
            # pos == at with -0.0 vs +0.0
            pos = (0.0, -0.0, 1.0)
            at  = (-0.0, 0.0, 1.0)
            up  = (0.0, 1.0, 0.0)
        elif t == 2:
            # pos.x == at.x, pos.y == at.y, pos.z != at.z
            pos = (2.0, 3.0, 5.0)
            at  = (2.0, 3.0, 1.0)
            up  = (0.0, 1.0, 0.0)
        elif t == 3:
            # Collinear up == forward (rlen == 0 -> branch rlen <= 0)
            pos = (0.0, 5.0, 0.0)
            at  = (0.0, 0.0, 0.0)
            up  = (0.0, 1.0, 0.0)
        elif t == 4:
            # Tiny subnormal difference
            pos = (1e-20, 0.0, 0.0)
            at  = (0.0, 0.0, 0.0)
            up  = (0.0, 1.0, 0.0)
        elif t == 5:
            # NaN in pos.x (tests ordered comparison & NaN sqrt path)
            pos = (float("nan"), 1.0, 2.0)
            at  = (0.0, 1.0, 2.0)
            up  = (0.0, 1.0, 0.0)
        else:
            pos = (rand_f32(rng, 200.0), rand_f32(rng, 200.0), rand_f32(rng, 200.0))
            at  = (rand_f32(rng, 200.0), rand_f32(rng, 200.0), rand_f32(rng, 200.0))
            up  = (rand_f32(rng, 2.0),   rand_f32(rng, 2.0),   rand_f32(rng, 2.0))

        for i, v in enumerate(pos):
            h.write_f32_both(cam + 0x38 + i * 4, v)
        for i, v in enumerate(at):
            h.write_f32_both(cam + 0x44 + i * 4, v)
        for i, v in enumerate(up):
            h.write_f32_both(cam + 0x50 + i * 4, v)

        h.run_both(0x029a5230, {0: cam, 1: dst})
        ub = h.read_uc(dst, 0x30)
        hb = h.read_host(dst, 0x30)
        if t == 5:
            # For NaN case, verify NaN positions match (canonical NaN payload may differ across archs)
            for k in range(12):
                uf = struct.unpack_from("<f", ub, k * 4)[0]
                hf = struct.unpack_from("<f", hb, k * 4)[0]
                if math.isnan(uf):
                    assert math.isnan(hf), f"0x029a5230 t={t} lane {k}: expected NaN"
                else:
                    assert ub[k*4:(k+1)*4] == hb[k*4:(k+1)*4], f"0x029a5230 t={t} lane {k} mismatch"
        else:
            if ub != hb:
                for k in range(12):
                    u32 = struct.unpack_from("<I", ub, k * 4)[0]
                    h32 = struct.unpack_from("<I", hb, k * 4)[0]
                    if u32 != h32:
                        raise AssertionError(
                            f"0x029a5230 t={t} lane {k}: uc=0x{u32:08x} ({bits_f32(u32)}) != "
                            f"c=0x{h32:08x} ({bits_f32(h32)})"
                        )
    return n_cases


# ============================================================================
# 2. Test 0x02ad76c0: gsys::ModelUnit 3x4->4x4 transpose + scale store
# ============================================================================

def test_02ad76c0(h: Harness, rng: random.Random) -> int:
    h.clear_stubs()
    obj   = HEAP_BASE + 0x2000
    sub   = HEAP_BASE + 0x2400
    arr   = HEAP_BASE + 0x3000
    mtx   = HEAP_BASE + 0x5000
    scale = HEAP_BASE + 0x5100
    n_cases = 120

    h.write_u64_both(obj + 0x110, sub)
    h.write_u64_both(sub + 0x18, arr + 0x600)  # base with room for negative indices too!

    for t in range(n_cases):
        idx = rng.choice([-4, -1, 0, 1, 2, 7, 15]) if t < 20 else rng.randint(-3, 20)
        dst = (arr + 0x600) + idx * 0x60

        h.write_u8_both(obj + 0x2e0, rng.getrandbits(8))
        h.write_bytes_both(mtx, bytes(rng.getrandbits(8) for _ in range(0x30)))
        h.write_bytes_both(scale, bytes(rng.getrandbits(8) for _ in range(0x0c)))
        h.write_bytes_both(dst, bytes(rng.getrandbits(8) for _ in range(0x60)))

        h.run_both(0x02ad76c0, {0: obj, 1: mtx, 2: scale, 3: idx & 0xFFFFFFFF})
        assert h.read_uc(obj + 0x2e0, 1) == h.read_host(obj + 0x2e0, 1), f"0x02ad76c0 flag mismatch t={t}"
        assert h.read_uc(dst, 0x60) == h.read_host(dst, 0x60), f"0x02ad76c0 dst mismatch t={t}"
    return n_cases


# ============================================================================
# 3. Test 0x029a7800: sead::OrthoProjection::doUpdateMatrixImpl_
# ============================================================================

def test_029a7800(h: Harness, rng: random.Random) -> int:
    h.clear_stubs()
    proj = HEAP_BASE + 0x6000
    dst  = HEAP_BASE + 0x6200
    n_cases = 120

    for t in range(n_cases):
        h.write_bytes_both(dst, bytes(rng.getrandbits(8) for _ in range(0x40)))
        if t == 0:
            near_z, far_z, top, bot, left, right = 0.1, 1000.0, 360.0, -360.0, -640.0, 640.0
        elif t == 1:
            near_z, far_z, top, bot, left, right = -1.0, 1.0, 1.0, -1.0, -1.0, 1.0
        elif t == 2:
            near_z, far_z, top, bot, left, right = 0.0, 100.0, 0.0, 720.0, 0.0, 1280.0
        else:
            near_z = rand_f32(rng, 50.0)
            far_z  = near_z + rng.uniform(0.01, 500.0) * rng.choice([-1.0, 1.0])
            bot    = rand_f32(rng, 500.0)
            top    = bot + rng.uniform(0.01, 500.0) * rng.choice([-1.0, 1.0])
            left   = rand_f32(rng, 500.0)
            right  = left + rng.uniform(0.01, 500.0) * rng.choice([-1.0, 1.0])

        h.write_f32_both(proj + 0x98, near_z)
        h.write_f32_both(proj + 0x9c, far_z)
        h.write_f32_both(proj + 0xa0, top)
        h.write_f32_both(proj + 0xa4, bot)
        h.write_f32_both(proj + 0xa8, left)
        h.write_f32_both(proj + 0xac, right)

        h.run_both(0x029a7800, {0: proj, 1: dst})
        ub = h.read_uc(dst, 0x40)
        hb = h.read_host(dst, 0x40)
        if ub != hb:
            for k in range(16):
                u32 = struct.unpack_from("<I", ub, k * 4)[0]
                h32 = struct.unpack_from("<I", hb, k * 4)[0]
                if u32 != h32:
                    raise AssertionError(f"0x029a7800 t={t} lane {k}: uc=0x{u32:08x} != c=0x{h32:08x}")
    return n_cases


# ============================================================================
# 4. Test 0x028d92f0: nn::vfx Ptcl emitter color/param updater
# ============================================================================

def test_028d92f0(h: Harness, rng: random.Random) -> int:
    h.clear_stubs()
    em      = HEAP_BASE + 0x10000
    parent  = HEAP_BASE + 0x11000
    x21     = HEAP_BASE + 0x12000
    r240    = HEAP_BASE + 0x13000
    r10     = HEAP_BASE + 0x14000
    a0_em   = HEAP_BASE + 0x15000
    pr240   = HEAP_BASE + 0x16000
    pr10    = HEAP_BASE + 0x17000
    pa0     = HEAP_BASE + 0x18000
    out_buf = HEAP_BASE + 0x19000
    n_cases = 140

    def fill_emitter(base, r240_p, r10_p, a0_p):
        h.write_u64_both(base + 0x240, r240_p)
        h.write_u64_both(r240_p + 0x10, r10_p)
        h.write_u64_both(base + 0xa0, a0_p)
        # Fade params in [0x6c, 0x70] covering <0, [0,1), >=1
        for off in (0x6c, 0x70):
            v = rng.choice([-0.5, 0.0, 0.25, 0.75, 1.0, 1.5]) if rng.random() < 0.5 else rng.uniform(-0.2, 1.2)
            h.write_f32_both(base + off, v)
        for off in (0x799, 0x79a, 0x79b, 0x79c):
            h.write_u8_both(r10_p + off, rng.choice([0, 1]))
            h.write_u8_both(a0_p + off, rng.choice([0, 1, 2, 3, 4]))
        for off in (0x818, 0x81c):
            h.write_f32_both(a0_p + off, rand_f32(rng, 2.0))
        h.write_f32_both(base + 0x6e4, rand_f32(rng, 2.0))
        h.write_f32_both(base + 0x6f0, rand_f32(rng, 2.0))

    for t in range(n_cases):
        fill_emitter(em, r240, r10, a0_em)
        fill_emitter(parent, pr240, pr10, pa0)
        h.write_u64_both(em + 0x78, x21)
        h.write_u64_both(em + 0x5e0, parent)

        bidx = rng.randint(0, 3)
        dst = out_buf + bidx * 0x100
        h.write_u32_both(em + 0x30, bidx)
        h.write_u64_both(em + 0x750 + bidx * 8, dst)
        h.write_bytes_both(dst, bytes(rng.getrandbits(8) for _ in range(0xe0)))

        h.write_u8_both(em + 0x00, rng.choice([0, 1]))
        for off in (0x826, 0x827, 0x82a, 0x82b):
            h.write_u8_both(r10 + off, rng.choice([0, 1]))

        h.write_u32_both(em + 0x28, rng.randint(-50, 500) & 0xFFFFFFFF)
        f44 = rng.choice([-1.0, 0.0, 0.5, 10.0]) if t < 20 else rand_f32(rng, 50.0)
        h.write_f32_both(em + 0x44, f44)
        h.write_f32_both(em + 0x48, rand_f32(rng, 5.0))

        for off in (0x4b0, 0x4b4, 0x4b8, 0x4bc, 0x4c0, 0x4c4, 0x4c8, 0x4cc,
                    0x6b4, 0x6b8, 0x6bc, 0x6c0, 0x6c4, 0x6c8):
            h.write_f32_both(em + off, rand_f32(rng, 3.0))

        # Two 4x3 matrices at 0x3d0..0x44f (random raw bytes to verify exact lane copy)
        h.write_bytes_both(em + 0x3d0, bytes(rng.getrandbits(8) for _ in range(0x80)))

        # x21 fields
        h.write_bytes_both(x21 + 0x00, bytes(rng.getrandbits(8) for _ in range(0x10)))
        for off in (0x110, 0x114, 0x118, 0x11c, 0x150, 0x154, 0x158):
            h.write_f32_both(x21 + off, rand_f32(rng, 3.0))
        h.write_u8_both(x21 + 0x276, rng.choice([0, 1, 2]))

        s0 = 0.0 if (t % 3 == 0) else rand_f32(rng, 4.0)
        s1 = rand_f32(rng, 4.0)

        h.run_both(0x028d92f0, {0: 0, 1: em}, {0: f32_bits(s0), 1: f32_bits(s1)})
        ub = h.read_uc(dst, 0xd4)
        hb = h.read_host(dst, 0xd4)
        if ub != hb:
            for k in range(0xd4 // 4):
                u32 = struct.unpack_from("<I", ub, k * 4)[0]
                h32 = struct.unpack_from("<I", hb, k * 4)[0]
                if u32 != h32:
                    raise AssertionError(
                        f"0x028d92f0 t={t} off 0x{k*4:02x}: uc=0x{u32:08x} ({bits_f32(u32)}) != "
                        f"c=0x{h32:08x} ({bits_f32(h32)})"
                    )
    return n_cases


# ============================================================================
# 5. Test 0x014de3a0: Double-buffered 9 KiB (0x2400) field-grid flip
# ============================================================================

def test_014de3a0(h: Harness, rng: random.Random) -> int:
    h.clear_stubs()
    obj  = HEAP_BASE + 0x20000
    sz   = 0x4820
    n_cases = 50

    for t in range(n_cases):
        buf = bytearray(sz)
        # Put non-zero guard bytes outside [0x08..0x2408) and [0x2410..0x4810)
        for g in (0, 4, 0x2408, 0x240c, 0x4810, 0x4814):
            struct.pack_into("<I", buf, g, 0xDEADBEEF ^ (t + g))

        if t == 0:
            # Both curr and prev all-zero (fast zero-skip path)
            pass
        elif t == 1:
            # curr all-zero, prev has a single byte at the very end (externally modified!)
            buf[0x2410 + 0x23ff] = 0x7F
        elif t == 2:
            # curr all-zero, prev has a single byte at the very start
            buf[0x2410] = 0x01
        elif t == 3:
            # curr has 1 byte near end, prev has non-zero at start and middle
            buf[0x0008 + 0x23fe] = 0xAB
            buf[0x2410 + 0x0005] = 0xCD
            buf[0x2410 + 0x1234] = 0xEF
        elif t == 4:
            # Repeated call pattern: dirty -> flip -> flip (now all-zero) -> externally dirty prev -> flip!
            buf[0x0008 + 0x100] = 0x42
            h.write_bytes_both(obj, bytes(buf))
            ux0, hx0 = h.run_both(0x014de3a0, {0: obj})
            assert ux0 == hx0 == (obj + 8)
            assert h.read_uc(obj, sz) == h.read_host(obj, sz)
            # Second flip (curr is now all-zero, prev has 0x42 at +0x100)
            ux0, hx0 = h.run_both(0x014de3a0, {0: obj})
            assert ux0 == hx0 == (obj + 8)
            assert h.read_uc(obj, sz) == h.read_host(obj, sz)
            # Third flip (both all-zero)
            ux0, hx0 = h.run_both(0x014de3a0, {0: obj})
            assert ux0 == hx0 == (obj + 8)
            assert h.read_uc(obj, sz) == h.read_host(obj, sz)
            # Externally mutate prev and flip again!
            h.write_u8_both(obj + 0x2410 + 0x1777, 0x99)
            ux0, hx0 = h.run_both(0x014de3a0, {0: obj})
            assert ux0 == hx0 == (obj + 8)
            assert h.read_uc(obj, sz) == h.read_host(obj, sz)
            continue
        elif t < 15:
            # Dense random curr + prev
            for i in range(0x2400):
                buf[0x0008 + i] = rng.getrandbits(8)
                buf[0x2410 + i] = rng.getrandbits(8)
        else:
            # Sparse random curr & prev
            for _ in range(rng.randint(0, 8)):
                buf[0x0008 + rng.randint(0, 0x23ff)] = rng.randint(1, 255)
            for _ in range(rng.randint(0, 8)):
                buf[0x2410 + rng.randint(0, 0x23ff)] = rng.randint(1, 255)

        h.write_bytes_both(obj, bytes(buf))
        ux0, hx0 = h.run_both(0x014de3a0, {0: obj})
        assert ux0 == hx0 == (obj + 8), f"0x014de3a0 t={t} ret mismatch: {ux0:#x} vs {hx0:#x}"
        assert h.read_uc(obj, sz) == h.read_host(obj, sz), f"0x014de3a0 t={t} memory mismatch"
    return n_cases


# ============================================================================
# 6. Test 0x019f0730: 2x2 tile-area clearance & item-layer check
# ============================================================================

def test_019f0730(h: Harness, rng: random.Random) -> int:
    h.clear_stubs()
    coord_in = HEAP_BASE + 0x30000
    fmgr_pp  = HEAP_BASE + 0x30100
    fmgr     = HEAP_BASE + 0x30200
    imgr_pp  = HEAP_BASE + 0x30400
    imgr     = HEAP_BASE + 0x30500
    layer0   = HEAP_BASE + 0x30800
    tbl      = HEAP_BASE + 0x30a00
    cells    = HEAP_BASE + 0x31000
    n_cases  = 120

    # Wire GOT pointers in main data
    h.write_u64_both(0x042d0de8, fmgr_pp)
    h.write_u64_both(0x042d1ba8, imgr_pp)

    for t in range(n_cases):
        fmgr_val = 0 if (t % 17 == 0) else fmgr
        h.write_u64_both(fmgr_pp, fmgr_val)
        h.write_u64_both(fmgr + 0xa0, 0 if (t % 19 == 0) else (HEAP_BASE + 0x30300))

        h.write_u64_both(imgr_pp, imgr)
        lay_val = 0 if (t % 13 == 0) else layer0
        h.write_u64_both(imgr + 0x1c0, lay_val)
        tbl_val = 0 if (t % 11 == 0) else tbl
        h.write_u64_both(layer0 + 0xb0, tbl_val)

        # Table dimensions: 16x16 starting at (-4, -4)
        tw, th = 16, 16
        ox, oz = -4, -4
        cap = tw * th
        h.write_u32_both(tbl + 0x18, tw)
        h.write_u32_both(tbl + 0x1c, th)
        h.write_u32_both(tbl + 0x28, ox & 0xFFFFFFFF)
        h.write_u32_both(tbl + 0x2c, oz & 0xFFFFFFFF)
        h.write_u32_both(tbl + 0x30, cap)
        h.write_u64_both(tbl + 0x38, cells)

        # Randomize cell+0x0e flags & fallback cell at 0x04460d30+0x0e
        for idx in range(cap):
            h.write_u8_both(cells + idx * 0x68 + 0x0e, 1 if rng.random() < 0.15 else 0)
        h.write_u8_both(0x04460d30 + 0x0e, rng.choice([0, 1]))

        # Deterministic 0x01163250 stub keyed by (cx, cy, mask)
        hit_salt = rng.getrandbits(32)
        uc_calls, c_calls = [], []

        def mk_1163250(is_uc):
            def fn(ctx):
                if is_uc:
                    x0 = ctx.reg_read(UC_ARM64_REG_X0)
                    x1 = ctx.reg_read(UC_ARM64_REG_X1)
                    x2 = ctx.reg_read(UC_ARM64_REG_X2)
                    cx, cy = struct.unpack("<ii", bytes(ctx.mem_read(x1 + 8, 8)))
                    mask = struct.unpack("<Q", bytes(ctx.mem_read(x2, 8)))[0]
                    ret = 1 if (((cx * 31 + cy * 17) ^ hit_salt) & 7) == 0 else 0
                    uc_calls.append((x0, cx, cy, mask, ret))
                    ctx.reg_write(UC_ARM64_REG_X0, ret)
                else:
                    x0 = ctx.x[0]
                    x1 = ctx.x[1]
                    x2 = ctx.x[2]
                    cx, cy = struct.unpack("<ii", ctypes.string_at(h.host_mem_ptr + x1 + 8, 8))
                    mask = struct.unpack("<Q", ctypes.string_at(h.host_mem_ptr + x2, 8))[0]
                    ret = 1 if (((cx * 31 + cy * 17) ^ hit_salt) & 7) == 0 else 0
                    c_calls.append((x0, cx, cy, mask, ret))
                    ctx.x[0] = ret
            return fn

        h.stub_guest_fn(0x01163250, mk_1163250(True), mk_1163250(False))

        tx = rng.choice([-10, -5, -3, -2, -1, 0, 1, 2, 3, 15, 40]) if t < 30 else rng.randint(-12, 35)
        ty = rng.choice([-10, -5, -3, -2, -1, 0, 1, 2, 3, 15, 40]) if t < 30 else rng.randint(-12, 35)
        h.write_u32_both(coord_in + 8, tx & 0xFFFFFFFF)
        h.write_u32_both(coord_in + 12, ty & 0xFFFFFFFF)

        ux0, hx0 = h.run_both(0x019f0730, {0: coord_in})
        assert (ux0 & 0xFFFFFFFF) == (hx0 & 0xFFFFFFFF), (
            f"0x019f0730 t={t} ({tx},{ty}): uc={ux0} != c={hx0}"
        )
        assert uc_calls == c_calls, f"0x019f0730 t={t} 0x01163250 call log mismatch:\n  uc={uc_calls}\n  c ={c_calls}"
    return n_cases


# ============================================================================
# 7. Test 0x019f2ad0: 4-corner ground-attribute water/special check
# ============================================================================

def test_019f2ad0(h: Harness, rng: random.Random) -> int:
    h.clear_stubs()
    pos_in  = HEAP_BASE + 0x40000
    fmgr_pp = HEAP_BASE + 0x40100
    fmgr    = HEAP_BASE + 0x40200
    amgr_pp = HEAP_BASE + 0x40400
    amgr    = HEAP_BASE + 0x40500
    n_cases = 120

    h.write_u64_both(0x042d0de8, fmgr_pp)
    h.write_u64_both(fmgr_pp, fmgr)
    h.write_u64_both(0x042d3d88, amgr_pp)
    h.write_u64_both(amgr_pp, amgr)

    for t in range(n_cases):
        if t < 8:
            # Targeted 0x1d in each slot + none
            corners = [1, 2, 3, 4]
            if t < 4:
                corners[t] = 0x1d
            match_set = set()
        else:
            corners = [rng.choice([0, 1, 7, 0x1c, 0x1d, 0x1e, 0x34, rng.randint(0, 60)]) for _ in range(4)]
            match_set = {v for v in corners if rng.random() < 0.2}

        uc_log, c_log = [], []

        def mk_1162ab0(is_uc):
            def fn(ctx):
                if is_uc:
                    x0 = ctx.reg_read(UC_ARM64_REG_X0)
                    x1 = ctx.reg_read(UC_ARM64_REG_X1)
                    outs = [ctx.reg_read(r) for r in (UC_ARM64_REG_X2, UC_ARM64_REG_X3, UC_ARM64_REG_X4, UC_ARM64_REG_X5)]
                    for oa, v in zip(outs, corners):
                        ctx.mem_write(oa, struct.pack("<I", v))
                    uc_log.append(("1162ab0", x0, x1))
                    ctx.reg_write(UC_ARM64_REG_X0, 1)
                else:
                    outs = [ctx.x[2], ctx.x[3], ctx.x[4], ctx.x[5]]
                    for oa, v in zip(outs, corners):
                        ctypes.memmove(h.host_mem_ptr + oa, struct.pack("<I", v), 4)
                    c_log.append(("1162ab0", ctx.x[0], ctx.x[1]))
                    ctx.x[0] = 1
            return fn

        def mk_118ef20(is_uc):
            def fn(ctx):
                if is_uc:
                    x0 = ctx.reg_read(UC_ARM64_REG_X0)
                    w1 = ctx.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF
                    r = 1 if w1 in match_set else 0
                    uc_log.append(("118ef20", x0, w1, r))
                    ctx.reg_write(UC_ARM64_REG_X0, r)
                else:
                    x0 = ctx.x[0]
                    w1 = ctx.x[1] & 0xFFFFFFFF
                    r = 1 if w1 in match_set else 0
                    c_log.append(("118ef20", x0, w1, r))
                    ctx.x[0] = r
            return fn

        h.stub_guest_fn(0x01162ab0, mk_1162ab0(True), mk_1162ab0(False))
        h.stub_guest_fn(0x0118ef20, mk_118ef20(True), mk_118ef20(False))

        ux0, hx0 = h.run_both(0x019f2ad0, {0: pos_in})
        assert (ux0 & 0xFFFFFFFF) == (hx0 & 0xFFFFFFFF), (
            f"0x019f2ad0 t={t} corners={corners} match={match_set}: uc={ux0} != c={hx0}"
        )
        assert uc_log == c_log, f"0x019f2ad0 t={t} log mismatch:\n  uc={uc_log}\n  c ={c_log}"
    return n_cases


# ============================================================================
# 8. Test 0x031ff0e0: JobPool barrier spin-wait drainer
# ============================================================================

def test_031ff0e0(h: Harness, rng: random.Random) -> int:
    h.clear_stubs()
    pool      = HEAP_BASE + 0x50000
    pool_vt   = HEAP_BASE + 0x50100
    w_arr     = HEAP_BASE + 0x50200
    w_base    = HEAP_BASE + 0x51000
    w_vt      = HEAP_BASE + 0x50300
    tls_pp    = HEAP_BASE + 0x50400
    tls_obj   = HEAP_BASE + 0x50500
    lock_fn   = STUB_BASE + 0x2000
    unlock_fn = STUB_BASE + 0x2010
    drain_fn  = STUB_BASE + 0x2020
    n_cases   = 60

    h.write_u64_both(0x042d1f90, tls_pp)
    h.write_u64_both(tls_pp, tls_obj)
    h.write_u32_both(tls_obj + 0x68, 7)  # TLS slot 7

    h.write_u64_both(pool, pool_vt)
    h.write_u64_both(pool_vt + 0x20, lock_fn)
    h.write_u64_both(pool_vt + 0x28, unlock_fn)
    h.write_u64_both(w_vt + 0x18, drain_fn)
    h.write_u64_both(pool + 0x70, w_arr)

    for t in range(n_cases):
        n_workers = 0 if (t == 0) else rng.randint(1, 6)
        use_lock = rng.choice([0, 1])
        h.write_u8_both(pool + 8, use_lock)
        h.write_u32_both(pool + 0x68, n_workers)

        workers = [w_base + i * 0x200 for i in range(n_workers)]
        cur_worker = workers[0] if (n_workers > 0 and rng.random() < 0.5) else (w_base + 0x2000)

        # Configure per-worker flags, initial peek value, c0 tag, and spins-until-done
        peek_vals = {}
        spins_needed = {}
        for i, w in enumerate(workers):
            h.write_u64_both(w_arr + i * 8, w)
            h.write_u64_both(w, w_vt)
            # bit 6 of w+0x104 -> skip via 0x031fff50
            h.write_u8_both(w + 0x104, 0x40 if rng.random() < 0.2 else 0x00)
            tag_c0 = 0x12345600 + i
            h.write_u64_both(w + 0xc0, tag_c0)
            peek_vals[w + 0x30] = rng.choice([0, 1, 2, 3, tag_c0, 0x9999, 0x9999, 0x9999])
            if t == 1 and i == 0:
                spins_needed[w] = 3  # force spin_cnt >= 2 to hit 0x010568c0 log call!
            else:
                spins_needed[w] = rng.randint(0, 3)

        uc_events, c_events = [], []
        uc_rem = dict(spins_needed)
        c_rem  = dict(spins_needed)

        # GetTlsValue PLT stub
        h.stub_plt(
            0x0320e5c0,
            lambda uc: uc.reg_write(UC_ARM64_REG_X0, cur_worker),
            lambda cpu: setattr(cpu, "x", (ctypes.c_uint64 * 32)(cur_worker, *list(cpu.x)[1:])),
        )
        # Better: mutate cpu.x[0] cleanly
        def c_get_tls(cpu):
            assert (cpu.x[0] & 0xFFFFFFFF) == 7
            cpu.x[0] = cur_worker
        h.stub_plt(0x0320e5c0, lambda uc: uc.reg_write(UC_ARM64_REG_X0, cur_worker), c_get_tls)

        # TryPeekMessageQueue PLT (for Unicorn running real 0x029a2950) AND 0x029a2950 stub (for C standalone)
        def uc_try_peek(uc):
            out_p = uc.reg_read(UC_ARM64_REG_X0)
            mq_p  = uc.reg_read(UC_ARM64_REG_X1)
            val = peek_vals.get(mq_p, 0)
            if val == 0:
                uc.mem_write(out_p, struct.pack("<Q", 0))
                uc.reg_write(UC_ARM64_REG_X0, 0)
            else:
                uc.mem_write(out_p, struct.pack("<Q", val))
                uc.reg_write(UC_ARM64_REG_X0, 1)
        h.stub_plt(0x032105c0, uc_try_peek, lambda cpu: None)

        def c_mq_peek(cpu):
            mq_p = cpu.x[0]
            assert (cpu.x[1] & 0xFFFFFFFF) == 1
            cpu.x[0] = peek_vals.get(mq_p, 0)
        h.c_stubs[0x029a2950] = c_mq_peek

        # Yield (0x029a2fb0 -> PLT 0x0320f7d0)
        def uc_yield(uc):
            uc_events.append(("yield",))
        def c_yield(cpu):
            c_events.append(("yield",))
        h.stub_plt(0x0320f7d0, uc_yield, lambda cpu: None)
        h.c_stubs[0x029a2fb0] = c_yield

        # Lock / Unlock vcalls
        h.stub_vfn(
            lock_fn,
            lambda uc: uc_events.append(("lock", uc.reg_read(UC_ARM64_REG_X0))),
            lambda cpu: c_events.append(("lock", cpu.x[0])),
        )
        h.stub_vfn(
            unlock_fn,
            lambda uc: uc_events.append(("unlock", uc.reg_read(UC_ARM64_REG_X0))),
            lambda cpu: c_events.append(("unlock", cpu.x[0])),
        )

        # Drain vtable[+0x18]
        def uc_drain(uc):
            w = uc.reg_read(UC_ARM64_REG_X0)
            a1 = uc.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF
            a2 = uc.reg_read(UC_ARM64_REG_X2) & 0xFFFFFFFF
            r = 1 if uc_rem[w] == 0 else 0
            if uc_rem[w] > 0:
                uc_rem[w] -= 1
            uc_events.append(("drain", w, a1, a2, r))
            uc.reg_write(UC_ARM64_REG_X0, r)

        def c_drain(cpu):
            w = cpu.x[0]
            a1 = cpu.x[1] & 0xFFFFFFFF
            a2 = cpu.x[2] & 0xFFFFFFFF
            r = 1 if c_rem[w] == 0 else 0
            if c_rem[w] > 0:
                c_rem[w] -= 1
            c_events.append(("drain", w, a1, a2, r))
            cpu.x[0] = r

        h.stub_vfn(drain_fn, uc_drain, c_drain)

        # Slow-path log formatter 0x010568c0
        def uc_log_fn(uc):
            uc_events.append(("log", uc.reg_read(UC_ARM64_REG_X1), uc.reg_read(UC_ARM64_REG_X2) & 0xFFFFFFFF))
        def c_log_fn(cpu):
            c_events.append(("log", cpu.x[1], cpu.x[2] & 0xFFFFFFFF))
        h.stub_guest_fn(0x010568c0, uc_log_fn, c_log_fn)

        h.run_both(0x031ff0e0, {0: pool})
        assert uc_events == c_events, f"0x031ff0e0 t={t} event log mismatch:\n  uc={uc_events}\n  c ={c_events}"
    return n_cases


# ============================================================================
# 9. Test 0x0152fef0: ItemLayerCacheUpdate
# ============================================================================

def test_0152fef0(h: Harness, rng: random.Random) -> int:
    h.clear_stubs()
    self_obj   = HEAP_BASE + 0x60000
    mgr_pp     = HEAP_BASE + 0x61000
    mgr        = HEAP_BASE + 0x61100
    job_mgr_pp = HEAP_BASE + 0x61500
    job_mgr    = HEAP_BASE + 0x61600
    layers     = HEAP_BASE + 0x62000
    n_cases    = 50

    h.write_u64_both(0x042d1ba8, mgr_pp)
    h.write_u64_both(mgr_pp, mgr)
    h.write_u64_both(0x042d3c90, job_mgr_pp)
    h.write_u64_both(job_mgr_pp, job_mgr)

    for t in range(n_cases):
        allow_update = 0 if (t < 3) else 1
        # Fill self_obj (0x900 bytes) with random junk to verify exact zeroing + flags
        h.write_bytes_both(self_obj, bytes(rng.getrandbits(8) for _ in range(0x900)))
        for i in range(0x32):
            h.write_u64_both(self_obj + 8 + i * 8, 0x06500000 + i * 0x10)
            h.write_u32_both(self_obj + 0x7d8 + i * 4, 0)

        # Populate 50 layer pointers in mgr
        for i in range(0x32):
            lay_ptr = (layers + i * 0x40) if rng.random() < 0.35 else 0
            if i == 0:
                h.write_u64_both(mgr + 0x1c0, lay_ptr)
            else:
                h.write_u64_both(mgr + 0x30 + i * 8, lay_ptr)
            if lay_ptr != 0:
                h.write_u8_both(lay_ptr + 8, rng.choice([0, 1]) if i == 0 else rng.getrandbits(8))

        uc_jobs, c_jobs = [], []

        def mk_1ee9640(is_uc):
            def fn(ctx):
                if is_uc:
                    ctx.reg_write(UC_ARM64_REG_X0, allow_update)
                else:
                    ctx.x[0] = allow_update
            return fn

        def mk_10d1e00(is_uc):
            def fn(ctx):
                if is_uc:
                    jm = ctx.reg_read(UC_ARM64_REG_X0)
                    jd = ctx.reg_read(UC_ARM64_REG_X1)
                    raw = bytes(ctx.mem_read(jd, 0x48))
                else:
                    jm = ctx.x[0]
                    jd = ctx.x[1]
                    raw = ctypes.string_at(h.host_mem_ptr + jd, 0x48)
                # Compare every defined field of JobDesc (skip uninitialized padding +0x02..+0x07)
                u16_0 = struct.unpack_from("<H", raw, 0x00)[0]
                qwords = struct.unpack_from("<8Q", raw, 0x08)
                (uc_jobs if is_uc else c_jobs).append((jm, u16_0, qwords))
                if is_uc:
                    ctx.reg_write(UC_ARM64_REG_X0, 1)
                else:
                    ctx.x[0] = 1
            return fn

        h.stub_guest_fn(0x01ee9640, mk_1ee9640(True), mk_1ee9640(False))
        h.stub_guest_fn(0x010d1e00, mk_10d1e00(True), mk_10d1e00(False))

        h.run_both(0x0152fef0, {0: self_obj})
        assert uc_jobs == c_jobs, f"0x0152fef0 t={t} JobDesc mismatch:\n  uc={uc_jobs[:3]}\n  c ={c_jobs[:3]}"
        assert h.read_uc(self_obj, 0x900) == h.read_host(self_obj, 0x900), (
            f"0x0152fef0 t={t} self_obj memory mismatch"
        )
    return n_cases


def test_031ff0e0_lockfree_wakeup(h_lf: Harness, rng: random.Random) -> int:
    """Verify Wave I lock-free pending-wakeup check in 0x031ff0e0 skips hle_sead_mq_peek (0x029a2950)
    whenever w->mq (+0x50/+0x58/+0x5c/+0x60) already holds head msg in {1, 2, 3, *(w+0xc0)},
    while falling through to peek cleanly for empty/non-wakeup/invalid queues and matching Unicorn 100%."""
    h_lf.clear_stubs()
    pool      = HEAP_BASE + 0x50000
    pool_vt   = HEAP_BASE + 0x50100
    w_arr     = HEAP_BASE + 0x50200
    w_base    = HEAP_BASE + 0x51000
    mq_bufs   = HEAP_BASE + 0x54000
    w_vt      = HEAP_BASE + 0x50300
    tls_pp    = HEAP_BASE + 0x50400
    tls_obj   = HEAP_BASE + 0x50500
    lock_fn   = STUB_BASE + 0x2000
    unlock_fn = STUB_BASE + 0x2010
    drain_fn  = STUB_BASE + 0x2020

    h_lf.write_u64_both(0x042d1f90, tls_pp)
    h_lf.write_u64_both(tls_pp, tls_obj)
    h_lf.write_u32_both(tls_obj + 0x68, 7)
    h_lf.write_u64_both(pool, pool_vt)
    h_lf.write_u64_both(pool_vt + 0x20, lock_fn)
    h_lf.write_u64_both(pool_vt + 0x28, unlock_fn)
    h_lf.write_u64_both(w_vt + 0x18, drain_fn)
    h_lf.write_u64_both(pool + 0x70, w_arr)

    n_cases = 32
    lf_skipped_total = 0
    for t in range(n_cases):
        n_workers = rng.randint(1, 5)
        h_lf.write_u8_both(pool + 8, 1)
        h_lf.write_u32_both(pool + 0x68, n_workers)

        workers = [w_base + i * 0x200 for i in range(n_workers)]
        cur_worker = w_base + 0x2000

        peek_vals = {}
        expect_lf_skip = set()
        for i, w in enumerate(workers):
            h_lf.write_u64_both(w_arr + i * 8, w)
            h_lf.write_u64_both(w, w_vt)
            h_lf.write_u8_both(w + 0x104, 0x00)
            tag_c0 = 0x7FFFFFF0 + i
            h_lf.write_u64_both(w + 0xc0, tag_c0)

            cap = rng.choice([1, 4, 8])
            off = rng.randint(0, cap - 1)
            cnt = rng.choice([0, 1, 2])
            if cnt > cap:
                cnt = cap
            head_msg = rng.choice([1, 2, 3, tag_c0, 0x4242]) if cnt > 0 else 0
            buf_va = mq_bufs + i * 0x80
            h_lf.write_u64_both(w + 0x50, buf_va)
            h_lf.write_u32_both(w + 0x58, cap)
            h_lf.write_u32_both(w + 0x5C, cnt)
            h_lf.write_u32_both(w + 0x60, off)
            if cnt > 0:
                h_lf.write_u64_both(buf_va + off * 8, head_msg)
            peek_vals[w + 0x30] = head_msg
            if cnt > 0 and head_msg in (1, 2, 3, tag_c0):
                expect_lf_skip.add(w + 0x30)

        uc_events, c_events = [], []
        c_peeked = []

        def c_get_tls(cpu):
            cpu.x[0] = cur_worker
        h_lf.stub_plt(0x0320e5c0, lambda uc: uc.reg_write(UC_ARM64_REG_X0, cur_worker), c_get_tls)

        def uc_try_peek(uc):
            out_p = uc.reg_read(UC_ARM64_REG_X0)
            mq_p  = uc.reg_read(UC_ARM64_REG_X1)
            val = peek_vals.get(mq_p, 0)
            uc.mem_write(out_p, struct.pack("<Q", val))
            uc.reg_write(UC_ARM64_REG_X0, 1 if val != 0 else 0)
        h_lf.stub_plt(0x032105c0, uc_try_peek, lambda cpu: None)

        def c_mq_peek(cpu):
            mq_p = cpu.x[0]
            c_peeked.append(mq_p)
            assert mq_p not in expect_lf_skip, (
                f"Lock-free pending-wakeup check FAILED to skip peek on mq=0x{mq_p:x} (val={peek_vals.get(mq_p)})!"
            )
            cpu.x[0] = peek_vals.get(mq_p, 0)
        h_lf.c_stubs[0x029a2950] = c_mq_peek

        h_lf.stub_plt(0x0320f7d0, lambda uc: uc_events.append(("yield",)), lambda cpu: None)
        h_lf.c_stubs[0x029a2fb0] = lambda cpu: c_events.append(("yield",))
        h_lf.stub_vfn(
            lock_fn,
            lambda uc: uc_events.append(("lock", uc.reg_read(UC_ARM64_REG_X0))),
            lambda cpu: c_events.append(("lock", cpu.x[0])),
        )
        h_lf.stub_vfn(
            unlock_fn,
            lambda uc: uc_events.append(("unlock", uc.reg_read(UC_ARM64_REG_X0))),
            lambda cpu: c_events.append(("unlock", cpu.x[0])),
        )
        def uc_drain(uc):
            w = uc.reg_read(UC_ARM64_REG_X0)
            uc_events.append(("drain", w))
            uc.reg_write(UC_ARM64_REG_X0, 1)
        def c_drain(cpu):
            w = cpu.x[0]
            c_events.append(("drain", w))
            cpu.x[0] = 1
        h_lf.stub_vfn(drain_fn, uc_drain, c_drain)

        h_lf.run_both(0x031ff0e0, {0: pool})
        assert uc_events == c_events, f"lockfree t={t} mismatch: uc={uc_events} c={c_events}"
        lf_skipped_total += len(expect_lf_skip)

    assert lf_skipped_total > 0, "Expected at least one lock-free wakeup skip!"
    return n_cases


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    if not main_nso.exists():
        print(f"ERROR: ACNH main NSO not found at {main_nso}")
        sys.exit(1)

    with tempfile.TemporaryDirectory(prefix="t11_hle_test_") as td:
        lib = compile_host_lib(Path(td))
        n_entries = lib.test_entry_count()
        pcs = [lib.test_entry_pc(i) for i in range(n_entries)]
        print(f"Compiled runtime/hle/game_hot_hle_t11.c ({n_entries} HLE entries): "
              + ", ".join(f"0x{p:08x}" for p in pcs))

        h = Harness(main_nso, lib)
        rng = random.Random(0xAC44711)

        tests = [
            ("0x029a5230 sead::LookAtCamera::doUpdateMatrix",        test_029a5230),
            ("0x02ad76c0 gsys::ModelUnit 3x4->4x4 transpose",        test_02ad76c0),
            ("0x029a7800 sead::OrthoProjection::doUpdateMatrixImpl_", test_029a7800),
            ("0x028d92f0 nn::vfx Emitter color/param updater",       test_028d92f0),
            ("0x014de3a0 Double-buffered 9 KiB field-grid flip",     test_014de3a0),
            ("0x019f0730 2x2 tile-area clearance check",             test_019f0730),
            ("0x019f2ad0 4-corner ground-attribute check",           test_019f2ad0),
            ("0x031ff0e0 JobPool barrier spin-wait drainer",         test_031ff0e0),
            ("0x0152fef0 ItemLayerCacheUpdate",                      test_0152fef0),
        ]

        total = 0
        for label, fn in tests:
            cnt = fn(h, rng)
            total += cnt
            print(f"  [PASS] {label:<56s} ({cnt:3d}/{cnt:3d} 0-ULP bit-exact)")

        lib_lf = compile_host_lib(
            Path(td),
            extra_cflags=["-DT11_ENABLE_LOCKFREE_WAKEUP_TEST"],
            lib_name="libgame_hot_hle_t11_lf_test.dylib",
        )
        h_lf = Harness(main_nso, lib_lf)
        cnt_lf = test_031ff0e0_lockfree_wakeup(h_lf, rng)
        total += cnt_lf
        print(f"  [PASS] {'0x031ff0e0 Wave-I lock-free pending-wakeup skip':<56s} ({cnt_lf:3d}/{cnt_lf:3d} 0-ULP bit-exact)")

        print(f"\nALL TIER-11 UNICORN TESTS PASSED: {total}/{total} cases across {len(tests)}/{n_entries} functions + lock-free wakeup (0-ULP bit-exact)!")


if __name__ == "__main__":
    main()
