#!/usr/bin/env python3
"""Unicorn AArch64 vs host-compiled C exact differential verification suite for Wave 16 Worker Monsters A & B:

  Monster A — Parallel Field Calc (runtime/hle/game_hot_hle_t11_wk.c):
    1. 0x01539a10  per-tile instanced model submitter (4-angle LUT + 0x0166c710 fast-path + direct 0x0166cf30)
    2. 0x015395f0  3-core 5,800-tile parallel job runner (16-tile batched atomics + inline rect filter + 0x01539a10)
    3. 0x01539320  sibling 3-core parallel job runner (16-tile batched atomics + inline 0x0156b100 + 0x0166cf30)

  Monster B — PutItemMgr::updatePriorityInfoListParralel_ (runtime/hle/game_hot_hle_t11_wk.c):
    4. 0x01530690  2D grid item lookup
    5. 0x01a13eb0  collapsed 5-into-1 FieldMgr::getLayer + bounds + 2D grid item lookup
    6. 0x01619570  PutItemMgr::updatePriorityInfoListParralel_ (inline iterators, trapezoid/rect cull, fast-reject)

  Inlined t3 Worker Draw Submit (runtime/hle/game_hot_hle_t3.c with -DGAME_HOT_HLE_T3_INLINE_TEST):
    7. 0x0166cf30  with inlined single-cosf 0x0173ca90 + inlined 0x0166d220 (direct 0x100 align + memcpy + fallback)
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
    UC_ARM64_REG_SP, UC_ARM64_REG_PC, UC_ARM64_REG_V0, UC_ARM64_REG_V1,
    UC_ARM64_REG_V2, UC_ARM64_REG_CPACR_EL1,
)

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "recomp"))
from nso import Nso, R_AARCH64_RELATIVE

MAIN_NSO_CANDIDATES = [
    ROOT / "build" / "title" / "content" / "exefs" / "main",
    Path(os.environ.get("ACNH_GAME_DIR", "game/decrypted")) / "exefs/main",
]

MAIN_BASE  = 0x01000000
RET_LR     = 0x00800000
STUB_BASE  = 0x00810000
STACK_BASE = 0x06300000
STACK_SIZE = 0x00040000
HEAP_BASE  = 0x06400000
HEAP_SIZE  = 0x00200000
ARENA_SIZE = 0x06600000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

CALLEE_SAVED_REGS = [
    ("x19", 19, UC_ARM64_REG_X19),
    ("x20", 20, UC_ARM64_REG_X20),
    ("x21", 21, UC_ARM64_REG_X21),
    ("x22", 22, UC_ARM64_REG_X22),
    ("x23", 23, UC_ARM64_REG_X23),
    ("x24", 24, UC_ARM64_REG_X24),
    ("x25", 25, UC_ARM64_REG_X25),
    ("x26", 26, UC_ARM64_REG_X26),
    ("x27", 27, UC_ARM64_REG_X27),
    ("x28", 28, UC_ARM64_REG_X28),
    ("x29", 29, UC_ARM64_REG_X29),
    ("x30", 30, UC_ARM64_REG_X30),
]

HOST_LIBM = ctypes.CDLL(None)
HOST_LIBM.sinf.argtypes = [ctypes.c_float]
HOST_LIBM.sinf.restype = ctypes.c_float
HOST_LIBM.cosf.argtypes = [ctypes.c_float]
HOST_LIBM.cosf.restype = ctypes.c_float
HOST_LIBM.sqrtf.argtypes = [ctypes.c_float]
HOST_LIBM.sqrtf.restype = ctypes.c_float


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
#include "game_hot_hle_t11_wk.h"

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

void hle_game_0295a910(Cpu *c) {
    guest_call(c, 0x0295a910ull);
}

uint32_t test_t11_entry_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_t11_wk_entries(&n);
    return n;
}

uint32_t test_t11_entry_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t11_wk_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    if (pc == 0x0166cf30u) {
        g_guest_base = c->mem;
        hle_game_0166cf30(c);
        return 1;
    }
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t11_wk_entries(&n);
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


def f32_bits(f: float) -> int:
    return struct.unpack("<I", struct.pack("<f", f))[0]


def bits_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


def cpu_set_v32(cpu: Cpu, idx: int, u32: int):
    raw = struct.pack("<I", u32 & 0xFFFFFFFF) + b"\x00" * 12
    for i in range(16):
        cpu.v[idx].b[i] = raw[i]


def find_main_nso() -> Path:
    for p in MAIN_NSO_CANDIDATES:
        if p.exists():
            return p
    raise FileNotFoundError("ACNH v1.0.0 main NSO not found")


def load_relocated_nso(path: Path, base: int) -> bytes:
    nso = Nso(str(path))
    img = bytearray(nso.image)
    for off, rtype, _sym, addend in nso.relocs:
        if rtype == R_AARCH64_RELATIVE and 0 <= off <= len(img) - 8:
            struct.pack_into("<Q", img, off, (base + addend) & 0xFFFFFFFFFFFFFFFF)
    return bytes(img)


def compile_host_lib(tmpdir: Path) -> ctypes.CDLL:
    harness_c = tmpdir / "harness.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmpdir / "libgame_hot_hle_t11_wk_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE",
        "-DGAME_HOT_HLE_T3_INLINE_TEST",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t3.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t11_wk.c"),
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
    lib.test_t11_entry_count.restype = ctypes.c_uint32
    lib.test_t11_entry_pc.argtypes = [ctypes.c_uint32]
    lib.test_t11_entry_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    return lib


class DiffRunner:
    def __init__(self, nso_img: bytes, lib: ctypes.CDLL):
        self.nso_img = nso_img
        self.nso_len = (len(nso_img) + 0xFFF) & ~0xFFF
        self.lib = lib

        self.c_arena = (ctypes.c_uint8 * ARENA_SIZE)()
        self.c_arena_ptr = ctypes.addressof(self.c_arena)
        ctypes.memmove(self.c_arena_ptr + MAIN_BASE, nso_img, len(nso_img))

        self.mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.mu.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
        self.mu.mem_map(MAIN_BASE, self.nso_len, UC_PROT_ALL)
        self.mu.mem_write(MAIN_BASE, nso_img)
        self.mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.mu.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        for off in range(0, 0x10000, 4):
            self.mu.mem_write(STUB_BASE + off, ARM64_RET_INSN)

        self.uc_stubs = {}
        self.c_stubs = {}
        self._uc_hook = self.mu.hook_add(UC_HOOK_CODE, self._on_uc_code)
        self._c_cb_ref = GUEST_CALL_CB(self._on_c_call)
        self.lib.test_set_guest_callback(self._c_cb_ref)

        # Standard math PLT stubs for Unicorn (0x0320e570 sqrtf, 0x0320e580 sinf, 0x0320e590 cosf)
        self.math_uc_stubs = {
            0x0320e580: self._uc_sinf,
            0x0320e590: self._uc_cosf,
            0x0320e570: self._uc_sqrtf,
        }

    def _uc_sinf(self, uc, addr):
        f = bits_f32(uc.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF)
        uc.reg_write(UC_ARM64_REG_V0, f32_bits(HOST_LIBM.sinf(f)))

    def _uc_cosf(self, uc, addr):
        f = bits_f32(uc.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF)
        uc.reg_write(UC_ARM64_REG_V0, f32_bits(HOST_LIBM.cosf(f)))

    def _uc_sqrtf(self, uc, addr):
        f = bits_f32(uc.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF)
        uc.reg_write(UC_ARM64_REG_V0, f32_bits(HOST_LIBM.sqrtf(f)))

    def _on_uc_code(self, uc: Uc, address: int, size: int, user_data):
        fn = self.uc_stubs.get(address)
        if fn is None:
            fn = self.math_uc_stubs.get(address)
        if fn is not None:
            fn(uc, address)
            uc.reg_write(UC_ARM64_REG_PC, uc.reg_read(UC_ARM64_REG_X30))

    def _on_c_call(self, cpu_ptr, addr: int):
        fn = self.c_stubs.get(addr)
        if fn is None:
            raise RuntimeError(f"Unmocked C guest_call to 0x{addr:08x}")
        fn(cpu_ptr.contents, addr)

    def write_both(self, addr: int, data: bytes):
        self.mu.mem_write(addr, data)
        ctypes.memmove(self.c_arena_ptr + addr, data, len(data))

    def zero_both(self, addr: int, size: int):
        self.write_both(addr, bytes(size))

    def w8(self, addr: int, v: int):
        self.write_both(addr, struct.pack("<B", v & 0xFF))

    def w16(self, addr: int, v: int):
        self.write_both(addr, struct.pack("<H", v & 0xFFFF))

    def w32(self, addr: int, v: int):
        self.write_both(addr, struct.pack("<I", v & 0xFFFFFFFF))

    def w64(self, addr: int, v: int):
        self.write_both(addr, struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF))

    def wf32(self, addr: int, f: float):
        self.write_both(addr, struct.pack("<f", f))

    def read_uc(self, addr: int, size: int) -> bytes:
        return bytes(self.mu.mem_read(addr, size))

    def read_c(self, addr: int, size: int) -> bytes:
        return bytes(ctypes.string_at(self.c_arena_ptr + addr, size))

    def r64_nso(self, va: int) -> int:
        return struct.unpack_from("<Q", self.nso_img, va - MAIN_BASE)[0]

    def run_both(
        self,
        pc: int,
        x_regs: dict[int, int],
        uc_stubs: dict | None = None,
        c_stubs: dict | None = None,
        check_mem: list[tuple[int, int]] | None = None,
        check_x0: bool = False,
        label: str = "",
    ):
        self.uc_stubs = uc_stubs or {}
        self.c_stubs = c_stubs or {}

        sp_init = STACK_BASE + STACK_SIZE - 0x400
        sentinels = {idx: (0xCAFE000000000000 | (idx << 16) | 0xBEEF) for _, idx, _ in CALLEE_SAVED_REGS}
        sentinels[30] = RET_LR

        # Save initial memory snapshots if we need clean second run on same heap?
        # Wait: Unicorn and C have SEPARATE memory spaces (self.mu vs self.c_arena), so both start identical!
        # Run Unicorn
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)
        arg_uc_regs = [
            UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
            UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
        ]
        for i, r in enumerate(arg_uc_regs):
            self.mu.reg_write(r, x_regs.get(i, 0))
        for _, idx, ucreg in CALLEE_SAVED_REGS:
            self.mu.reg_write(ucreg, sentinels[idx])

        self.mu.emu_start(pc, RET_LR, timeout=5_000_000)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_sp = self.mu.reg_read(UC_ARM64_REG_SP)
        assert uc_sp == sp_init, f"[{label}] UC SP mismatch: {hex(uc_sp)} != {hex(sp_init)}"
        for name, idx, ucreg in CALLEE_SAVED_REGS:
            got = self.mu.reg_read(ucreg)
            assert got == sentinels[idx], f"[{label}] UC clobbered {name}"

        # Run Host C
        cpu = Cpu()
        cpu.mem = self.c_arena_ptr
        cpu.sp = sp_init
        for i, v in x_regs.items():
            cpu.x[i] = v
        for _, idx, _ in CALLEE_SAVED_REGS:
            cpu.x[idx] = sentinels[idx]

        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"[{label}] test_invoke failed for 0x{pc:08x}"

        assert cpu.sp == sp_init, f"[{label}] C SP mismatch: {hex(cpu.sp)} != {hex(sp_init)}"
        for name, idx, _ in CALLEE_SAVED_REGS:
            assert cpu.x[idx] == sentinels[idx], f"[{label}] C clobbered {name}: {hex(cpu.x[idx])}"

        if check_x0:
            assert cpu.x[0] == uc_x0, f"[{label}] x0 mismatch: C=0x{cpu.x[0]:x} vs UC=0x{uc_x0:x}"

        for base, sz in (check_mem or []):
            uc_b = self.read_uc(base, sz)
            c_b = self.read_c(base, sz)
            if uc_b != c_b:
                for off in range(sz):
                    if uc_b[off] != c_b[off]:
                        raise AssertionError(
                            f"[{label}] mem diff at 0x{base + off:08x} (+0x{off:x}): "
                            f"C={c_b[off:off+16].hex()} vs UC={uc_b[off:off+16].hex()}"
                        )
        return uc_x0, cpu.x[0]


# ============================================================================
# 1. Monster B-1: 0x01530690 (2D grid item lookup)
# ============================================================================
def test_01530690(r: DiffRunner, rng: random.Random) -> int:
    n = 120
    grid = HEAP_BASE + 0x100
    coord = HEAP_BASE + 0x200
    buf = HEAP_BASE + 0x1000
    for i in range(n):
        r.zero_both(HEAP_BASE, 0x400)
        stride = rng.choice([0, 1, 8, 16, 64, 128])
        cap = rng.choice([0, 1, 16, 64, 512, 4096])
        ox = rng.randint(-20, 20)
        oy = rng.randint(-20, 20)
        if i % 4 == 0:
            px, py = ox - 1, oy
        elif i % 4 == 1:
            px, py = ox + rng.randint(0, 10), oy + rng.randint(0, 10)
        else:
            px, py = rng.randint(-30, 50), rng.randint(-30, 50)
        r.w32(grid + 0x0c, stride)
        r.w32(grid + 0x10, cap)
        r.w64(grid + 0x18, buf)
        r.w32(grid + 0x28, ox)
        r.w32(grid + 0x2c, oy)
        r.w32(coord + 0x08, px)
        r.w32(coord + 0x0c, py)
        r.run_both(0x01530690, {0: grid, 1: coord}, check_x0=True, label=f"01530690[{i}]")
    return n


# ============================================================================
# 2. Monster B-2: 0x01a13eb0 (collapsed 5-into-1 FieldMgr::getLayer item lookup)
# ============================================================================
def test_01a13eb0(r: DiffRunner, rng: random.Random) -> int:
    n = 150
    fmgr_slot = r.r64_nso(0x042d1ba8)
    fmgr = HEAP_BASE + 0x1000
    field = HEAP_BASE + 0x2000
    lobj = HEAP_BASE + 0x3000
    acc = HEAP_BASE + 0x100
    coord = HEAP_BASE + 0x200
    item_buf = HEAP_BASE + 0x8000

    for i in range(n):
        r.zero_both(HEAP_BASE, 0x4000)
        r.w64(fmgr_slot, fmgr)

        field_id = rng.choice([0, 0, 1, 2, 0x31, 0x32, 0x99, -1 & 0xFFFFFFFF])
        layer_idx = rng.choice([0, 1, 2, 7, 8, 99, -1 & 0xFFFFFFFF])
        r.w32(acc + 8, field_id)

        null_field = (i % 13 == 0)
        f_ptr = 0 if null_field else field
        if field_id == 0:
            r.w64(fmgr + 0x1c0, f_ptr)
        else:
            slot_i = field_id if field_id < 0x32 else 0
            r.w64(fmgr + 0x30 + slot_i * 8, f_ptr)

        # Field bounds at field + 0x38 (min at +0x48/+0x4c, max at +0x58/+0x5c)
        min_x, max_x = -10, 40
        min_y, max_y = -10, 40
        r.w32(field + 0x48, min_x)
        r.w32(field + 0x4c, min_y)
        r.w32(field + 0x58, max_x)
        r.w32(field + 0x5c, max_y)

        # Layer pointer at field + 0x60 + layer*8
        l_slot_i = layer_idx if layer_idx < 8 else 0
        r.w64(field + 0x60 + l_slot_i * 8, 0 if (i % 11 == 0) else (HEAP_BASE + 0x3800))

        # Holder at field + 0xc8 + layer*0x10 -> +8 = l_obj
        r.w64(field + 0xc8 + l_slot_i * 0x10 + 8, 0 if (i % 9 == 0) else lobj)

        buf_idx = rng.choice([0, 1, 2, -1 & 0xFFFFFFFF])
        r.w32(lobj + 0x198, buf_idx)
        for bi in range(2):
            g = lobj + 0x130 + bi * 0x30
            r.w32(g + 0x0c, 64)
            r.w32(g + 0x10, 4096 if (i % 7 != 0) else 10)
            r.w64(g + 0x18, item_buf + bi * 0x10000)
            r.w32(g + 0x28, -10)
            r.w32(g + 0x2c, -10)

        px = rng.randint(-15, 45)
        py = rng.randint(-15, 45)
        r.w32(coord + 8, px)
        r.w32(coord + 12, py)

        r.run_both(0x01a13eb0, {0: acc, 1: layer_idx, 2: coord}, check_x0=True, label=f"01a13eb0[{i}]")
    return n


# ============================================================================
# 3. Monster A-1: 0x01539a10 (per-tile instanced model submitter)
# ============================================================================
def test_01539a10(r: DiffRunner, rng: random.Random) -> int:
    n = 160
    gmgr_slot = r.r64_nso(0x042d0780)
    fmgr_slot = r.r64_nso(0x042d1ba8)

    gmgr = HEAP_BASE + 0x1000
    p58 = HEAP_BASE + 0x1400
    p70 = HEAP_BASE + 0x1600
    d0_mgr = HEAP_BASE + 0x2000
    fmgr = HEAP_BASE + 0x3000
    mat_arr = HEAP_BASE + 0x9000
    mat_p18 = HEAP_BASE + 0xA000
    calc_obj = HEAP_BASE + 0xB000
    grid = HEAP_BASE + 0xB400
    tile_arr = HEAP_BASE + 0xC000
    coord = HEAP_BASE + 0x200
    model_arr = HEAP_BASE + 0x20000

    uc_calls = []
    c_calls = []
    state = {}

    def rec_cf30_uc(uc, addr):
        mtx_va = uc.reg_read(UC_ARM64_REG_X2)
        uc_calls.append((
            "cf30",
            uc.reg_read(UC_ARM64_REG_X0),
            uc.reg_read(UC_ARM64_REG_X1),
            bytes(uc.mem_read(mtx_va, 48)),
            uc.reg_read(UC_ARM64_REG_X3),
            uc.reg_read(UC_ARM64_REG_X4) & 0xFFFFFFFF,
            uc.reg_read(UC_ARM64_REG_X5),
            uc.reg_read(UC_ARM64_REG_X6) & 0xFFFFFFFF,
        ))

    def rec_cf30_c(cpu, addr):
        c_calls.append((
            "cf30",
            cpu.x[0],
            cpu.x[1],
            r.read_c(cpu.x[2], 48),
            cpu.x[3],
            cpu.x[4] & 0xFFFFFFFF,
            cpu.x[5],
            cpu.x[6] & 0xFFFFFFFF,
        ))

    def make_stubs():
        def uc_c710(uc, addr):
            uc_calls.append(("c710", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1)))
        def c_c710(cpu, addr):
            c_calls.append(("c710", cpu.x[0], cpu.x[1]))

        def uc_b4f0(uc, addr):
            pos = bytes(uc.mem_read(uc.reg_read(UC_ARM64_REG_X0), 12))
            uc_calls.append(("b4f0", pos, uc.reg_read(UC_ARM64_REG_X1)))
            uc.reg_write(UC_ARM64_REG_V0, f32_bits(state["h_b4f0"]))
        def c_b4f0(cpu, addr):
            pos = r.read_c(cpu.x[0], 12)
            c_calls.append(("b4f0", pos, cpu.x[1]))
            cpu_set_v32(cpu, 0, f32_bits(state["h_b4f0"]))

        def uc_d400(uc, addr):
            pos = bytes(uc.mem_read(uc.reg_read(UC_ARM64_REG_X0), 12))
            uc_calls.append(("d400", pos, uc.reg_read(UC_ARM64_REG_X1)))
            uc.reg_write(UC_ARM64_REG_V0, f32_bits(state["h_d400"]))
        def c_d400(cpu, addr):
            pos = r.read_c(cpu.x[0], 12)
            c_calls.append(("d400", pos, cpu.x[1]))
            cpu_set_v32(cpu, 0, f32_bits(state["h_d400"]))

        def uc_83a0(uc, addr):
            dst = uc.reg_read(UC_ARM64_REG_X1)
            uc_calls.append(("83a0", uc.reg_read(UC_ARM64_REG_X0)))
            uc.mem_write(dst + 8, struct.pack("<ii", 11, 22))
        def c_83a0(cpu, addr):
            dst = cpu.x[1]
            c_calls.append(("83a0", cpu.x[0]))
            ctypes.memmove(r.c_arena_ptr + dst + 8, struct.pack("<ii", 11, 22), 8)

        def uc_fef0(uc, addr):
            p = uc.reg_read(UC_ARM64_REG_X0)
            uc_calls.append(("fef0", bytes(uc.mem_read(p + 8, 8))))
            uc.reg_write(UC_ARM64_REG_X0, state["fef0_ret"])
        def c_fef0(cpu, addr):
            p = cpu.x[0]
            c_calls.append(("fef0", r.read_c(p + 8, 8)))
            cpu.x[0] = state["fef0_ret"]

        def uc_6270(uc, addr):
            uc_calls.append(("6270", uc.reg_read(UC_ARM64_REG_X0)))
            uc.reg_write(UC_ARM64_REG_X0, state["ret_6270"])
        def c_6270(cpu, addr):
            c_calls.append(("6270", cpu.x[0]))
            cpu.x[0] = state["ret_6270"]

        uc_s = {
            0x0166cf30: rec_cf30_uc,
            0x0118b4f0: uc_b4f0,
            0x0118d400: uc_d400,
            0x015683a0: uc_83a0,
            0x014bfef0: uc_fef0,
            0x010b6270: uc_6270,
            0x0166c710: uc_c710,
        }
        c_s = {
            0x0166cf30: rec_cf30_c,
            0x0118b4f0: c_b4f0,
            0x0118d400: c_d400,
            0x015683a0: c_83a0,
            0x014bfef0: c_fef0,
            0x010b6270: c_6270,
            0x0166c710: c_c710,
        }
        return uc_s, c_s

    uc_s, c_s = make_stubs()

    for i in range(n):
        r.zero_both(HEAP_BASE, 0x10000)
        r.w64(gmgr_slot, gmgr)
        r.w64(fmgr_slot, fmgr)

        # Frame counter for 0x0166c710 fast-path test!
        # When frame % 10 != 0 or p70[0xcf] != 0, let Unicorn run REAL 0x0166c710 so it returns immediately!
        frame = rng.choice([0, 1, 2, 9, 10, 11, 20, -10 & 0xFFFFFFFF, -3 & 0xFFFFFFFF])
        p70_cf = rng.choice([0, 1])
        r.w32(gmgr + 0x140, frame)
        r.w64(gmgr + 0x58, 0 if (i % 17 == 0) else p58)
        r.w64(gmgr + 0x70, p70)
        r.w8(p70 + 0xcf, p70_cf)
        r.w64(gmgr + 0xd0, 0 if (i % 19 == 0) else d0_mgr)
        r.w32(d0_mgr + 0x488, 64)
        r.w64(d0_mgr + 0x490, model_arr)

        # Unstub 0x0166c710 in Unicorn whenever fast-path should skip it (proves 0x0166c710 returns immediately!)
        frame_s = frame if frame < 0x80000000 else frame - 0x100000000
        fast_skip = ((frame_s % 10) != 0) or (p70_cf != 0)
        uc_s_iter = dict(uc_s)
        if fast_skip:
            uc_s_iter.pop(0x0166c710, None)

        # Material array at fmgr + 0x45b8
        r.w32(fmgr + 0x45b8 + 8, 16)
        r.w64(fmgr + 0x45b8 + 0x10, mat_arr)
        for mi in range(16):
            me = mat_arr + mi * 0x30
            r.w32(me + 0x2c, 1 if (mi % 3 != 0) else 0)
            r.w64(me + 0x08, 0 if (mi % 5 == 0) else (HEAP_BASE + 0x9F00))
            fl16 = rng.choice([0x00, 0x04, 0x40, 0x44])
            r.w16(me + 0x10, fl16)
            p18_v = 0 if (mi % 4 == 0) else (mat_p18 + mi * 0x500)
            r.w64(me + 0x18, p18_v)
            if p18_v:
                r.w8(p18_v + 0x4b0, rng.choice([0x00, 0x20, 0xFF]))
        # Default fallback material entry at 0x0445d880
        r.w16(0x0445d880 + 0x10, 0x40)  # bit 6 set -> inactive

        # Calc obj & grid
        r.w64(calc_obj + 0x108, 0 if (i == 0) else grid)
        r.w32(calc_obj + 0x110, rng.choice([-1 & 0xFFFFFFFF, 0, 5, 12]))
        r.w32(grid + 0x18, 8)
        r.w32(grid + 0x1c, 8)
        r.w32(grid + 0x28, 0)
        r.w32(grid + 0x2c, 0)
        r.w32(grid + 0x30, 64)
        r.w64(grid + 0x38, tile_arr)

        tx = rng.randint(0, 7)
        ty = rng.randint(0, 7)
        r.w32(coord + 8, tx)
        r.w32(coord + 12, ty)

        # Populate tile at (tx, ty)
        tile = tile_arr + (8 * ty + tx) * 0x68
        w8_c = 0
        if rng.random() < 0.5: w8_c |= (1 << 4)
        if rng.random() < 0.5: w8_c |= (1 << 6)
        if rng.random() < 0.5: w8_c |= (1 << 8)   # byte 0xd bit 0 = has_flag!
        if rng.random() < 0.4: w8_c |= (1 << 14)
        if rng.random() < 0.5: w8_c |= (1 << 17)
        r.w32(tile + 0x0c, w8_c)
        r.w8(tile + 0x10, rng.choice([0, 1, 2, 3, 4, 255]))  # signed height level
        r.w32(tile + 0x14, rng.choice([-1 & 0xFFFFFFFF, 0, 3, 15]))
        r.w32(tile + 0x18, rng.choice([-1 & 0xFFFFFFFF, 1, 7, 20]))
        # Test all 4 rotation angles AND negative/wrapped signed bytes!
        r.w8(tile + 0x1c, rng.choice([0, 1, 2, 3, 4, 7, 0xFF, 0xFE, 0xFD, 0xFC]))
        r.w8(tile + 0x1d, rng.choice([0, 1, 2, 3, 5, 0xFF, 0xFE, 0xFD]))
        r.w8(tile + 0x1e, rng.choice([0xFF, 0, 1, 2, 4, 5, 10, 20]))
        r.w16(tile + 0x24, rng.choice([0xFFFF, 0, 2, 9, 0xFFFE]))

        state["h_b4f0"] = rng.uniform(-5.0, 25.0)
        state["h_d400"] = rng.uniform(-5.0, 25.0)
        state["fef0_ret"] = rng.randint(0, 1)
        state["ret_6270"] = rng.randint(0, 1)

        uc_calls.clear()
        c_calls.clear()
        core_idx = rng.randint(0, 2)
        r.run_both(0x01539a10, {0: calc_obj, 1: coord, 2: core_idx},
                   uc_stubs=uc_s_iter, c_stubs=c_s, label=f"01539a10[{i}]")
        assert c_calls == uc_calls, f"01539a10[{i}] call mismatch:\n  C ={c_calls}\n  UC={uc_calls}"
    return n


# ============================================================================
# 4. Monster A-2: 0x015395f0 (3-core parallel job runner, 16-tile batching)
# ============================================================================
def test_015395f0(r: DiffRunner, rng: random.Random) -> int:
    n = 40
    gmgr_slot = r.r64_nso(0x042d0780)
    fmgr_slot = r.r64_nso(0x042d1ba8)
    tls_slot_va = r.r64_nso(0x042d2198)

    gmgr = HEAP_BASE + 0x1000
    p58 = HEAP_BASE + 0x1400
    p70 = HEAP_BASE + 0x1600
    d0_mgr = HEAP_BASE + 0x2000
    fmgr = HEAP_BASE + 0x3000
    calc_obj = HEAP_BASE + 0xB000
    cull_rect = HEAP_BASE + 0xB200
    grid = HEAP_BASE + 0xB400
    tile_arr = HEAP_BASE + 0xC000
    model_arr = HEAP_BASE + 0x30000

    uc_calls = []
    c_calls = []
    state = {}

    def uc_tls(uc, addr): uc.reg_write(UC_ARM64_REG_X0, state["tls_val"])
    def c_tls(cpu, addr): cpu.x[0] = state["tls_val"]
    def uc_core(uc, addr): uc.reg_write(UC_ARM64_REG_X0, state["core_num"])
    def c_core(cpu, addr): cpu.x[0] = state["core_num"]

    def uc_cf30(uc, addr):
        mtx_va = uc.reg_read(UC_ARM64_REG_X2)
        uc_calls.append(("cf30", uc.reg_read(UC_ARM64_REG_X1), bytes(uc.mem_read(mtx_va, 48)),
                         uc.reg_read(UC_ARM64_REG_X4) & 0xFFFFFFFF, uc.reg_read(UC_ARM64_REG_X6) & 0xFFFFFFFF))
    def c_cf30(cpu, addr):
        c_calls.append(("cf30", cpu.x[1], r.read_c(cpu.x[2], 48),
                        cpu.x[4] & 0xFFFFFFFF, cpu.x[6] & 0xFFFFFFFF))

    def uc_b4f0(uc, addr): uc.reg_write(UC_ARM64_REG_V0, f32_bits(12.5))
    def c_b4f0(cpu, addr): cpu_set_v32(cpu, 0, f32_bits(12.5))

    uc_s = {0x0320e5c0: uc_tls, 0x0320e5e0: uc_core, 0x0166cf30: uc_cf30, 0x0118b4f0: uc_b4f0}
    c_s  = {0x0320e5c0: c_tls,  0x0320e5e0: c_core,  0x0166cf30: c_cf30,  0x0118b4f0: c_b4f0}

    grid_shapes = [(1, 1), (4, 4), (5, 3), (4, 5), (7, 7), (10, 6), (8, 9)]
    for i in range(n):
        r.zero_both(HEAP_BASE, 0x18000)
        r.w64(gmgr_slot, gmgr)
        r.w64(fmgr_slot, fmgr)
        r.w32(tls_slot_va, 3)

        r.w32(gmgr + 0x140, 3)  # frame % 10 != 0 -> skips 0x0166c710
        r.w64(gmgr + 0x58, p58)
        r.w64(gmgr + 0x70, p70)
        r.w64(gmgr + 0xd0, d0_mgr)
        r.w32(d0_mgr + 0x488, 64)
        r.w64(d0_mgr + 0x490, model_arr)
        r.w16(0x0445d880 + 0x10, 0x40)

        gw, gh = grid_shapes[i % len(grid_shapes)]
        ox, oy = rng.randint(-5, 5), rng.randint(-5, 5)
        r.w64(calc_obj + 0x100, 0 if i == 0 else cull_rect)
        r.w64(calc_obj + 0x108, grid)
        r.w32(calc_obj + 0x110, 2)
        # Grid rect at calc_obj + 0xd0
        r.w32(calc_obj + 0xe0, ox)
        r.w32(calc_obj + 0xe4, oy)
        r.w32(calc_obj + 0xf0, ox + gw - 1)
        r.w32(calc_obj + 0xf4, oy + gh - 1)
        init_ctr = 0 if (i % 5 != 0) else rng.randint(0, gw * gh + 2)
        r.w32(calc_obj + 0xf8, init_ctr)

        # Frustum cull rect at cull_rect + 8 (+0x18..+0x2c)
        r.w32(cull_rect + 0x18, ox + rng.randint(0, 1))
        r.w32(cull_rect + 0x1c, oy + rng.randint(0, 1))
        r.w32(cull_rect + 0x28, ox + gw - 1 - rng.randint(0, 1))
        r.w32(cull_rect + 0x2c, oy + gh - 1 - rng.randint(0, 1))

        # Tile grid
        r.w32(grid + 0x18, gw)
        r.w32(grid + 0x1c, gh)
        r.w32(grid + 0x28, ox)
        r.w32(grid + 0x2c, oy)
        r.w32(grid + 0x30, gw * gh)
        r.w64(grid + 0x38, tile_arr)
        for ty in range(gh):
            for tx in range(gw):
                t = tile_arr + (ty * gw + tx) * 0x68
                if rng.random() < 0.6:
                    r.w32(t + 0x0c, (1 << 8) | (rng.randint(0, 1) << 17))
                    r.w8(t + 0x10, rng.randint(0, 4))
                    r.w32(t + 0x14, rng.choice([-1 & 0xFFFFFFFF, 1, 4, 8]))
                    r.w8(t + 0x1c, rng.randint(0, 3))
                    r.w8(t + 0x1e, 0xFF)
                    r.w16(t + 0x24, rng.choice([0xFFFF, 3]))
                else:
                    r.w8(t + 0x1e, 0xFF)

        state["tls_val"] = rng.choice([0, 1, 2, 3, 5])
        state["core_num"] = rng.choice([0, 1, 2, 4, -1 & 0xFFFFFFFF])

        uc_calls.clear()
        c_calls.clear()
        r.run_both(0x015395f0, {0: calc_obj}, uc_stubs=uc_s, c_stubs=c_s,
                   check_mem=[(calc_obj + 0xf8, 4)], check_x0=True, label=f"015395f0[{i}]")
        assert c_calls == uc_calls, f"015395f0[{i}] call mismatch"
    return n


# ============================================================================
# 5. Monster A-3: 0x01539320 (sibling 3-core runner, 16-tile batching)
# ============================================================================
def test_01539320(r: DiffRunner, rng: random.Random) -> int:
    n = 40
    gmgr_slot = r.r64_nso(0x042d0780)
    tls_slot_va = r.r64_nso(0x042d2198)

    gmgr = HEAP_BASE + 0x1000
    p58 = HEAP_BASE + 0x1400
    d0_mgr = HEAP_BASE + 0x2000
    calc_obj = HEAP_BASE + 0xB000
    grid = HEAP_BASE + 0xB400
    tile_arr = HEAP_BASE + 0xC000
    model_arr = HEAP_BASE + 0x30000

    uc_calls = []
    c_calls = []
    state = {}

    def uc_tls(uc, addr): uc.reg_write(UC_ARM64_REG_X0, state["tls_val"])
    def c_tls(cpu, addr): cpu.x[0] = state["tls_val"]
    def uc_core(uc, addr): uc.reg_write(UC_ARM64_REG_X0, state["core_num"])
    def c_core(cpu, addr): cpu.x[0] = state["core_num"]

    def uc_b4f0(uc, addr):
        p = bytes(uc.mem_read(uc.reg_read(UC_ARM64_REG_X0), 12))
        uc_calls.append(("b4f0", p))
        uc.reg_write(UC_ARM64_REG_V0, f32_bits(state["h_val"]))
    def c_b4f0(cpu, addr):
        p = r.read_c(cpu.x[0], 12)
        c_calls.append(("b4f0", p))
        cpu_set_v32(cpu, 0, f32_bits(state["h_val"]))

    def uc_cf30(uc, addr):
        mtx_va = uc.reg_read(UC_ARM64_REG_X2)
        uc_calls.append(("cf30", uc.reg_read(UC_ARM64_REG_X1), bytes(uc.mem_read(mtx_va, 48)),
                         uc.reg_read(UC_ARM64_REG_X4) & 0xFFFFFFFF, uc.reg_read(UC_ARM64_REG_X6) & 0xFFFFFFFF))
    def c_cf30(cpu, addr):
        c_calls.append(("cf30", cpu.x[1], r.read_c(cpu.x[2], 48),
                        cpu.x[4] & 0xFFFFFFFF, cpu.x[6] & 0xFFFFFFFF))

    uc_s = {0x0320e5c0: uc_tls, 0x0320e5e0: uc_core, 0x0118b4f0: uc_b4f0, 0x0166cf30: uc_cf30}
    c_s  = {0x0320e5c0: c_tls,  0x0320e5e0: c_core,  0x0118b4f0: c_b4f0,  0x0166cf30: c_cf30}

    grid_shapes = [(1, 1), (4, 4), (5, 4), (7, 6), (8, 8)]
    for i in range(n):
        r.zero_both(HEAP_BASE, 0x18000)
        r.w64(gmgr_slot, gmgr)
        r.w32(tls_slot_va, 2)

        r.w64(gmgr + 0x58, p58)
        r.w64(gmgr + 0xd0, 0 if i == 1 else d0_mgr)
        r.w32(d0_mgr + 0x488, 64)
        r.w64(d0_mgr + 0x490, model_arr)

        gw, gh = grid_shapes[i % len(grid_shapes)]
        ox, oy = rng.randint(-3, 3), rng.randint(-3, 3)
        r.w32(d0_mgr + 0x19b0, ox)
        r.w32(d0_mgr + 0x19b4, oy)
        r.w32(d0_mgr + 0x19c0, ox + gw - 1)
        r.w32(d0_mgr + 0x19c4, oy + gh - 1)

        r.w64(calc_obj + 0x108, 0 if i == 0 else grid)
        r.w32(calc_obj + 0xf8, 0 if (i % 4 != 0) else rng.randint(0, gw * gh + 2))

        r.w32(grid + 0x18, gw)
        r.w32(grid + 0x1c, gh)
        r.w32(grid + 0x28, ox)
        r.w32(grid + 0x2c, oy)
        r.w32(grid + 0x30, gw * gh)
        r.w64(grid + 0x38, tile_arr)
        for k in range(gw * gh):
            t = tile_arr + k * 0x68
            r.w16(t + 0x20, rng.choice([0xFFFF, 0xFFFF, 0xFFFE, 0, 5, 11]))
            r.w16(t + 0x22, rng.choice([0xFFFF, 0xFFFF, 0xFFFE, 2, 9]))
        # Default OOB tile at 0x04460d30
        r.w16(0x04460d30 + 0x20, 0xFFFF)
        r.w16(0x04460d30 + 0x22, 0xFFFF)

        state["tls_val"] = rng.choice([0, 1, 2, 3])
        state["core_num"] = rng.choice([0, 1, 2, 5])
        state["h_val"] = rng.uniform(-2.0, 20.0)

        uc_calls.clear()
        c_calls.clear()
        r.run_both(0x01539320, {0: calc_obj}, uc_stubs=uc_s, c_stubs=c_s,
                   check_mem=[(calc_obj + 0xf8, 4)], check_x0=True, label=f"01539320[{i}]")
        assert c_calls == uc_calls, f"01539320[{i}] call mismatch"
    return n


# ============================================================================
# 6. Monster B-3: 0x01619570 (PutItemMgr::updatePriorityInfoListParralel_)
# ============================================================================
def test_01619570(r: DiffRunner, rng: random.Random) -> int:
    n = 45
    fmgr_slot = r.r64_nso(0x042d1ba8)
    imgr_slot = r.r64_nso(0x042d3b88)

    put_mgr = HEAP_BASE + 0x10000  # size > 0x17000
    fmgr    = HEAP_BASE + 0x30000
    field   = HEAP_BASE + 0x32000
    lobj0   = HEAP_BASE + 0x33000
    lobj1   = HEAP_BASE + 0x34000
    imgr    = HEAP_BASE + 0x40000  # needs offset +0x57e58 -> 0x06497e58!
    itbl    = HEAP_BASE + 0xA0000
    itbl_arr = HEAP_BASE + 0xA1000
    grid0_buf = HEAP_BASE + 0xB0000
    grid1_buf = HEAP_BASE + 0xB8000
    pool_nodes = HEAP_BASE + 0xC0000
    dummy_ret_1fef = HEAP_BASE + 0xD0000

    uc_calls = []
    c_calls = []
    state = {}

    def uc_1fef(uc, addr): uc.reg_write(UC_ARM64_REG_X0, dummy_ret_1fef)
    def c_1fef(cpu, addr): cpu.x[0] = dummy_ret_1fef
    def uc_1881(uc, addr): uc.reg_write(UC_ARM64_REG_X0, 1)
    def c_1881(cpu, addr): cpu.x[0] = 1

    # Mock item descriptor helpers (0x01a9c290, 0x01aa7f80, 0x01aafb60, 0x01aa9400, 0x014c6110, 0x01ee8f70, 0x01ee8f90)
    def uc_c290(uc, addr):
        dst = uc.reg_read(UC_ARM64_REG_X0)
        src = uc.reg_read(UC_ARM64_REG_X1)
        uc.mem_write(dst, bytes(uc.mem_read(src, 8)))
    def c_c290(cpu, addr):
        ctypes.memmove(r.c_arena_ptr + cpu.x[0], r.c_arena_ptr + cpu.x[1], 8)

    def uc_7f80(uc, addr):
        item_id = struct.unpack("<H", bytes(uc.mem_read(uc.reg_read(UC_ARM64_REG_X0), 2)))[0]
        uc.reg_write(UC_ARM64_REG_X0, 1 if (item_id % 2 == 0) else 0)
    def c_7f80(cpu, addr):
        item_id = struct.unpack("<H", r.read_c(cpu.x[0], 2))[0]
        cpu.x[0] = 1 if (item_id % 2 == 0) else 0

    def uc_6110(uc, addr): uc.reg_write(UC_ARM64_REG_X0, 0)
    def c_6110(cpu, addr): cpu.x[0] = 0

    def uc_fb60(uc, addr):
        rect = uc.reg_read(UC_ARM64_REG_X1)
        fw, fh = state["foot_sz"]
        uc.mem_write(rect + 0x10, struct.pack("<ii", 0, 0))
        uc.mem_write(rect + 0x20, struct.pack("<ii", fw, fh))
    def c_fb60(cpu, addr):
        rect = cpu.x[1]
        fw, fh = state["foot_sz"]
        ctypes.memmove(r.c_arena_ptr + rect + 0x10, struct.pack("<ii", 0, 0), 8)
        ctypes.memmove(r.c_arena_ptr + rect + 0x20, struct.pack("<ii", fw, fh), 8)

    def uc_9400(uc, addr):
        item_id = struct.unpack("<H", bytes(uc.mem_read(uc.reg_read(UC_ARM64_REG_X0), 2)))[0]
        uc.reg_write(UC_ARM64_REG_X0, item_id + 100)
    def c_9400(cpu, addr):
        item_id = struct.unpack("<H", r.read_c(cpu.x[0], 2))[0]
        cpu.x[0] = item_id + 100

    def uc_9a20(uc, addr):
        pinfo = uc.reg_read(UC_ARM64_REG_X1)
        item0 = uc.reg_read(UC_ARM64_REG_X2)
        crd = uc.reg_read(UC_ARM64_REG_X3)
        px, py = struct.unpack("<ii", bytes(uc.mem_read(crd + 8, 8)))
        uc_calls.append(("9a20", item0, px, py))
        uc.mem_write(pinfo + 0x10, struct.pack("<ii", px, py))
        uc.mem_write(pinfo + 0x18, struct.pack("<I", 0x1122))
        uc.mem_write(pinfo + 0x98, struct.pack("<iBH", px * 10 + py, 1, 0x34))
    def c_9a20(cpu, addr):
        pinfo = cpu.x[1]
        item0 = cpu.x[2]
        crd = cpu.x[3]
        px, py = struct.unpack("<ii", r.read_c(crd + 8, 8))
        c_calls.append(("9a20", item0, px, py))
        ctypes.memmove(r.c_arena_ptr + pinfo + 0x10, struct.pack("<ii", px, py), 8)
        ctypes.memmove(r.c_arena_ptr + pinfo + 0x18, struct.pack("<I", 0x1122), 4)
        ctypes.memmove(r.c_arena_ptr + pinfo + 0x98, struct.pack("<iBH", px * 10 + py, 1, 0x34), 7)

    def uc_9b90(uc, addr):
        pinfo = uc.reg_read(UC_ARM64_REG_X1)
        crd = uc.reg_read(UC_ARM64_REG_X2)
        w3 = uc.reg_read(UC_ARM64_REG_X3) & 0xFFFFFFFF
        px, py = struct.unpack("<ii", bytes(uc.mem_read(crd + 8, 8)))
        uc_calls.append(("9b90", px, py, w3))
        cnt = struct.unpack("<I", bytes(uc.mem_read(pinfo + 0x30, 4)))[0]
        if cnt < 4:
            dst = pinfo + 0x34 + cnt * 0x18
            uc.mem_write(dst + 8, struct.pack("<iiI", px, py, w3))
            uc.mem_write(pinfo + 0x30, struct.pack("<I", cnt + 1))
    def c_9b90(cpu, addr):
        pinfo = cpu.x[1]
        crd = cpu.x[2]
        w3 = cpu.x[3] & 0xFFFFFFFF
        px, py = struct.unpack("<ii", r.read_c(crd + 8, 8))
        c_calls.append(("9b90", px, py, w3))
        cnt = struct.unpack("<I", r.read_c(pinfo + 0x30, 4))[0]
        if cnt < 4:
            dst = pinfo + 0x34 + cnt * 0x18
            ctypes.memmove(r.c_arena_ptr + dst + 8, struct.pack("<iiI", px, py, w3), 12)
            ctypes.memmove(r.c_arena_ptr + pinfo + 0x30, struct.pack("<I", cnt + 1), 4)

    def uc_e8f70(uc, addr): pass
    def c_e8f70(cpu, addr): pass
    def uc_e8f90(uc, addr): uc.reg_write(UC_ARM64_REG_X0, 0)
    def c_e8f90(cpu, addr): cpu.x[0] = 0

    uc_s = {
        0x01fef380: uc_1fef, 0x018815b0: uc_1881,
        0x01a9c290: uc_c290, 0x01aa7f80: uc_7f80, 0x014c6110: uc_6110,
        0x01aafb60: uc_fb60, 0x01aa9400: uc_9400,
        0x01619a20: uc_9a20, 0x01619b90: uc_9b90,
        0x01ee8f70: uc_e8f70, 0x01ee8f90: uc_e8f90,
    }
    # For C: 0x01f59470 / 0x01f58e20 / 0x01a13760 / 0x0161ac10 are also called via guest_call;
    # run their REAL Unicorn semantics inside C stubs or implement exact equivalent!
    # Wait: let's have C run REAL Unicorn sub-invocations? Even simpler: let's mirror exact 0x01a13760,
    # 0x01f59470, 0x01f58e20, 0x0161ac10 (or let C call Unicorn for those 4? No, mirroring exact logic is 20 lines!).
    def c_1a13760(cpu, addr):
        acc = cpu.x[0]
        vt = r.r64_nso(0x042f02e8) + 0x10
        ctypes.memmove(r.c_arena_ptr + acc, struct.pack("<QII", vt, 0, 7), 16)
        ctypes.memmove(r.c_arena_ptr + acc + 0x10, b"\x01", 1)

    def c_1f59470(cpu, addr):
        item_va = cpu.x[0]
        item_id, _b2, b3 = struct.unpack("<HBB", r.read_c(item_va, 4))
        # We only place items with (b3 & 3) == 0 or (b3 & 3) == 2/3 in tests
        mgr = struct.unpack("<Q", r.read_c(imgr_slot, 8))[0]
        if mgr == 0:
            cpu.x[0] = 0
            return
        q_id = item_id
        if (b3 & 3) != 0:
            if item_id == 0x16a1: q_id = 0x16a1
            elif (b3 & 3) == 3: q_id = 0x1225
            elif (b3 & 3) == 2: q_id = 0x1180
        tbl = struct.unpack("<Q", r.read_c(mgr + 0x57e58, 8))[0]
        base_id = struct.unpack("<H", r.read_c(tbl + 0x1f8, 2))[0]
        cap = struct.unpack("<I", r.read_c(tbl + 0x1d8, 4))[0]
        idx = (q_id - base_id) & 0xFFFFFFFF
        if idx >= cap:
            cpu.x[0] = 0
            return
        arr = struct.unpack("<Q", r.read_c(tbl + 0x1e0, 8))[0]
        ent = struct.unpack("<Q", r.read_c(arr + idx * 8, 8))[0]
        if ent == 0:
            cpu.x[0] = 0
            return
        cpu.x[0] = 1 if (item_id % 2 == 0) else 0

    def c_1f58e20(cpu, addr):
        item_va = cpu.x[0]
        item_id, _b2, b3 = struct.unpack("<HBB", r.read_c(item_va, 4))
        if ((item_id + 3) & 0xFFFF) < 2:
            cpu.x[0] = 0
            return
        mgr = struct.unpack("<Q", r.read_c(imgr_slot, 8))[0]
        if mgr == 0:
            cpu.x[0] = 0
            return
        q_id = item_id
        if (b3 & 3) != 0:
            if item_id == 0x16a1: q_id = 0x16a1
            elif (b3 & 3) == 3: q_id = 0x1225
            elif (b3 & 3) == 2: q_id = 0x1180
        tbl = struct.unpack("<Q", r.read_c(mgr + 0x57e58, 8))[0]
        base_id = struct.unpack("<H", r.read_c(tbl + 0x1f8, 2))[0]
        cap = struct.unpack("<I", r.read_c(tbl + 0x1d8, 4))[0]
        idx = (q_id - base_id) & 0xFFFFFFFF
        if idx >= cap:
            cpu.x[0] = 0
            return
        arr = struct.unpack("<Q", r.read_c(tbl + 0x1e0, 8))[0]
        ent = struct.unpack("<Q", r.read_c(arr + idx * 8, 8))[0]
        cpu.x[0] = 1 if ent != 0 else 0

    def c_161ac10(cpu, addr):
        # Exact mirror of ring buffer copy (dst has cap=4, head=0, count=0; src has head=0, count<=4)
        dst_r, src_r = cpu.x[0], cpu.x[1]
        if dst_r == src_r:
            return
        s_arr, s_cap, s_head, s_cnt = struct.unpack("<QIII", r.read_c(src_r, 20))
        d_arr, d_cap = struct.unpack("<QI", r.read_c(dst_r, 12))
        cnt = min(s_cnt, d_cap)
        vt_g5 = r.r64_nso(0x042e4368) + 0x10
        ctypes.memmove(r.c_arena_ptr + dst_r + 12, struct.pack("<II", 0, cnt), 8)
        for k in range(cnt):
            si = (s_head + k) % s_cap
            sx, sy, sw = struct.unpack("<iiI", r.read_c(s_arr + si * 0x18 + 8, 12))
            ctypes.memmove(r.c_arena_ptr + d_arr + k * 0x18, struct.pack("<QiiI", vt_g5, sx, sy, sw), 20)

    c_s = {
        0x01a13760: c_1a13760,
        0x01f59470: c_1f59470,
        0x01f58e20: c_1f58e20,
        0x01a9c290: c_c290,
        0x01aafb60: c_fb60,
        0x01aa9400: c_9400,
        0x01619a20: c_9a20,
        0x01619b90: c_9b90,
        0x0161ac10: c_161ac10,
    }

    for i in range(n):
        r.zero_both(put_mgr, 0x17000)
        r.zero_both(fmgr, 0x5000)
        r.zero_both(itbl, 0x2000)
        r.zero_both(grid0_buf, 0x2000)
        r.zero_both(grid1_buf, 0x2000)
        r.zero_both(pool_nodes, 0x4000)
        r.w32(dummy_ret_1fef + 0x38, 7)

        r.w64(fmgr_slot, fmgr)
        r.w64(imgr_slot, imgr)
        r.w64(imgr + 0x57e58, itbl)
        r.w16(itbl + 0x1f8, 10)     # base_id = 10
        r.w32(itbl + 0x1d8, 200)    # cap = 200 (valid ids 10..209; 0xfffe is OOB!)
        r.w64(itbl + 0x1e0, itbl_arr)
        for id_off in range(200):
            r.w64(itbl_arr + id_off * 8, 0 if (id_off % 5 == 0) else (HEAP_BASE + 0xE0000 + id_off * 8))

        # Field setup
        r.w64(fmgr + 0x1c0, 0 if i == 0 else field)
        r.w32(field + 0x48, 0)
        r.w32(field + 0x4c, 0)
        r.w32(field + 0x58, 7)
        r.w32(field + 0x5c, 7)
        r.w64(field + 0x60 + 0, lobj0)
        r.w64(field + 0x60 + 8, lobj1)
        r.w64(field + 0xc8 + 0 * 0x10 + 8, lobj0)
        r.w64(field + 0xc8 + 1 * 0x10 + 8, lobj1)
        for lo, buf in [(lobj0, grid0_buf), (lobj1, grid1_buf)]:
            r.w32(lo + 0x198, 0)
            g = lo + 0x130
            r.w32(g + 0x0c, 8)
            r.w32(g + 0x10, 64)
            r.w64(g + 0x18, buf)
            r.w32(g + 0x28, 0)
            r.w32(g + 0x2c, 0)
            for k in range(64):
                # ~70% empty (0xfffe), ~30% items (valid/invalid/odd/even/tagged)
                if rng.random() < 0.70:
                    r.w16(buf + k * 8, 0xFFFE)
                    r.w8(buf + k * 8 + 3, 0)
                else:
                    iid = rng.choice([12, 14, 15, 16, 20, 30, 0xFFFD, 0xFFFE, 0x1180])
                    b3 = 0
                    r.w16(buf + k * 8, iid)
                    r.w8(buf + k * 8 + 3, b3)

        # PutItemMgr free-list pool of 32 nodes (each 0xb8 bytes)
        cap_nodes = 0 if i == 1 else (3 if i == 2 else 32)
        r.w32(put_mgr + 0x1588, 0)
        r.w32(put_mgr + 0x15a0, cap_nodes)
        r.w64(put_mgr + 0x1578, 0)
        r.w64(put_mgr + 0x1590, pool_nodes)
        for k in range(32):
            nd = pool_nodes + k * 0xc0
            nxt = (pool_nodes + (k + 1) * 0xc0) if (k + 1 < 32) else 0
            r.w64(nd, nxt)

        # Scan range [min..max] at put_mgr + 0x16d70 / +0x16d80
        min_x = rng.randint(0, 2)
        min_y = rng.randint(0, 2)
        max_x = min_x + rng.randint(2, 5)
        max_y = min_y + rng.randint(2, 5)
        if i == 3:
            # Empty range (cur_y == min_y - 1)
            max_y = min_y - 1
        r.w32(put_mgr + 0x16d78, min_x)
        r.w32(put_mgr + 0x16d7c, min_y)
        r.w32(put_mgr + 0x16d88, max_x)
        r.w32(put_mgr + 0x16d8c, max_y)

        # Trapezoid at put_mgr + 0x16d98
        r.w32(put_mgr + 0x16d98 + 0x10, min_x)
        r.w32(put_mgr + 0x16d98 + 0x14, min_y)
        r.w32(put_mgr + 0x16d98 + 0x20, max_x)
        r.w32(put_mgr + 0x16d98 + 0x24, max_y)
        r.wf32(put_mgr + 0x16d98 + 0x28, rng.choice([0.0, 0.25, 0.5, 1.0]))

        # Fallback rect2 at put_mgr + 0x16e30 and flag at +0x16e20
        r.w8(put_mgr + 0x16e20, rng.randint(0, 1))
        r.w32(put_mgr + 0x16e30 + 0x10, min_x)
        r.w32(put_mgr + 0x16e30 + 0x14, min_y)
        r.w32(put_mgr + 0x16e30 + 0x20, max_x)
        r.w32(put_mgr + 0x16e30 + 0x24, max_y)

        state["foot_sz"] = rng.choice([(0, 0), (1, 0), (1, 1)])

        uc_calls.clear()
        c_calls.clear()
        r.run_both(
            0x01619570, {0: put_mgr},
            uc_stubs=uc_s, c_stubs=c_s,
            check_mem=[
                (put_mgr + 0x1578, 0x30),
                (pool_nodes, 32 * 0xc0),
            ],
            check_x0=True,
            label=f"01619570[{i}]",
        )
        assert c_calls == uc_calls, f"01619570[{i}] call mismatch:\n  C ={c_calls}\n  UC={uc_calls}"
    return n


# ============================================================================
# 7. Inlined t3: 0x0166cf30 (single-cosf 0x0173ca90 + direct 0x0166d220)
# ============================================================================
def test_0166cf30_inlined(r: DiffRunner, rng: random.Random) -> int:
    n = 100
    gmgr_slot = r.r64_nso(0x042d0780)
    ud_global_slot = r.r64_nso(0x042d1b78)
    nvn_getflags_slot = r.r64_nso(0x04317b00)
    nvn_flush_slot = r.r64_nso(0x04317fc8)
    rtti_guard = r.r64_nso(0x042e8180)
    rtti_g158 = r.r64_nso(0x042e8158)

    obj21 = HEAP_BASE + 0x1000
    h8a = HEAP_BASE + 0x1800
    h8b = HEAP_BASE + 0x1900
    vtbl_sub = HEAP_BASE + 0x1B00
    flag_byte = HEAP_BASE + 0x1D00
    mdl23 = HEAP_BASE + 0x2000
    mdl18 = HEAP_BASE + 0x2400
    sp_src = HEAP_BASE + 0x2600
    mtx22 = HEAP_BASE + 0x2800
    fr25 = HEAP_BASE + 0x2A00
    gmgr = HEAP_BASE + 0x3000
    curv_obj = HEAP_BASE + 0x3400
    p58 = HEAP_BASE + 0x3600
    aabb_box = HEAP_BASE + 0x4800
    shadow_x25 = HEAP_BASE + 0x5000
    shadow_elem = HEAP_BASE + 0x7000
    planes_obj = HEAP_BASE + 0x9000
    g158_obj = HEAP_BASE + 0xA000
    g158_arr = HEAP_BASE + 0xA100
    rtti_obj = HEAP_BASE + 0xA200
    rtti_vtbl = HEAP_BASE + 0xB000
    ud_obj = HEAP_BASE + 0xB200
    slot_arr = HEAP_BASE + 0xC000
    ubo_mem = HEAP_BASE + 0x10000
    ubo_meta_ptr = HEAP_BASE + 0xD000
    ubo_meta_arr = HEAP_BASE + 0xD100
    ubo_vtbl_std = HEAP_BASE + 0xD200
    ubo_vtbl_alt = HEAP_BASE + 0xD300
    mem_pool_obj = HEAP_BASE + 0xD400

    vfn_sub = STUB_BASE + 0x100
    vfn_rtti = STUB_BASE + 0x110
    vfn_getflags = STUB_BASE + 0x120
    vfn_flush = STUB_BASE + 0x130
    vfn_alt_align = STUB_BASE + 0x140

    uc_calls = []
    c_calls = []
    state = {}

    def uc_vsub(uc, addr):
        uc_calls.append(("vsub", uc.reg_read(UC_ARM64_REG_X0)))
        uc.reg_write(UC_ARM64_REG_X0, flag_byte)
    def c_vsub(cpu, addr):
        c_calls.append(("vsub", cpu.x[0]))
        cpu.x[0] = flag_byte

    def uc_vrtti(uc, addr):
        uc_calls.append(("rtti", uc.reg_read(UC_ARM64_REG_X0)))
        uc.reg_write(UC_ARM64_REG_X0, state["rtti_ok"])
    def c_vrtti(cpu, addr):
        c_calls.append(("rtti", cpu.x[0]))
        cpu.x[0] = state["rtti_ok"]

    def uc_gf(uc, addr):
        uc_calls.append(("getflags", uc.reg_read(UC_ARM64_REG_X0)))
        uc.reg_write(UC_ARM64_REG_X0, state["pool_flags"])
    def c_gf(cpu, addr):
        c_calls.append(("getflags", cpu.x[0]))
        cpu.x[0] = state["pool_flags"]

    def uc_fl(uc, addr):
        uc_calls.append(("flush", uc.reg_read(UC_ARM64_REG_X0),
                         uc.reg_read(UC_ARM64_REG_X1), uc.reg_read(UC_ARM64_REG_X2)))
    def c_fl(cpu, addr):
        c_calls.append(("flush", cpu.x[0], cpu.x[1], cpu.x[2]))

    def uc_alt_align(uc, addr):
        uc_calls.append(("alt_align", uc.reg_read(UC_ARM64_REG_X0)))
        uc.reg_write(UC_ARM64_REG_X0, 0x80)
    def uc_d220_fallback(uc, addr):
        uc_calls.append(("d220_fb", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1),
                         bytes(uc.mem_read(uc.reg_read(UC_ARM64_REG_X4), 2))))
    def c_d220_fallback(cpu, addr):
        c_calls.append(("d220_fb", cpu.x[0], cpu.x[1], r.read_c(cpu.x[4], 2)))

    for i in range(n):
        r.zero_both(HEAP_BASE, 0x14000)
        r.w64(gmgr_slot, gmgr)
        r.w64(ud_global_slot, ud_obj)
        r.w64(ud_obj + 0x58, 0x0640BEEF)
        r.w64(nvn_getflags_slot, vfn_getflags)
        r.w64(nvn_flush_slot, vfn_flush)
        r.w8(rtti_guard, 1)
        r.w64(rtti_g158, g158_obj)
        r.w32(g158_obj + 0x20, 4)
        r.w64(g158_obj + 0x28, g158_arr)
        r.w64(g158_arr, rtti_obj)
        r.w64(rtti_obj, rtti_vtbl)
        r.w64(rtti_vtbl + 0x10, vfn_rtti)
        r.w8(rtti_obj + 0xd48, 0)

        # World curvature + AABB + shadow planes
        # Note: 0x0173ca00 dereferences [gmgr+0x78]; test null [gmgr+0x78] only when AABB culls (so 0x0173ca90 runs & skips bend!)
        null_curv = (i % 11 == 5)
        r.w64(gmgr + 0x78, 0 if null_curv else curv_obj)
        r.w64(gmgr + 0x58, p58)
        r.wf32(curv_obj + 0x38, rng.uniform(-20.0, 20.0))
        r.wf32(curv_obj + 0x3c, rng.choice([0.0, 0.5, 1.0]))
        r.wf32(curv_obj + 0x40, rng.choice([10.0, 18.5, 30.0]))
        r.wf32(curv_obj + 0x58, rng.uniform(-50.0, 50.0))
        r.wf32(curv_obj + 0x60, 0.0)
        r.wf32(curv_obj + 0x64, 1.0)
        r.wf32(curv_obj + 0x68, 0.2)
        r.wf32(curv_obj + 0x6c, rng.uniform(-5.0, 5.0))

        r.w64(p58 + 0xea8, aabb_box)
        if null_curv:
            r.wf32(aabb_box + 0x00, 1000.0)
            r.wf32(aabb_box + 0x04, 1000.0)
            r.wf32(aabb_box + 0x08, 1000.0)
            r.wf32(aabb_box + 0x0c, 1001.0)
            r.wf32(aabb_box + 0x10, 1001.0)
            r.wf32(aabb_box + 0x14, 1001.0)
        else:
            r.wf32(aabb_box + 0x00, -100.0)
            r.wf32(aabb_box + 0x04, -100.0)
            r.wf32(aabb_box + 0x08, -100.0)
            r.wf32(aabb_box + 0x0c, 100.0)
            r.wf32(aabb_box + 0x10, 100.0)
            r.wf32(aabb_box + 0x14, 100.0)
        r.w64(p58 + 0xe88, shadow_x25)
        r.w32(shadow_x25 + 0x1a70, 2)
        r.w64(shadow_x25 + 0x1a78, shadow_elem)
        r.w64(shadow_elem + 0x378, planes_obj)
        r.w32(planes_obj + 0x438, 2)
        for pk in range(2):
            pl = planes_obj + 0x43c + pk * 16
            r.wf32(pl + 0, rng.uniform(-1.0, 1.0))
            r.wf32(pl + 4, rng.uniform(-1.0, 1.0))
            r.wf32(pl + 8, rng.uniform(-1.0, 1.0))
            r.wf32(pl + 12, rng.uniform(-10.0, 10.0))

        # Renderer obj21 + UBO + slots
        r.w64(obj21 + 8, h8a)
        r.w64(h8a + 8, h8b)
        r.w64(h8b + 0x158, vtbl_sub)
        r.w64(vtbl_sub + 0xf0, vfn_sub)
        r.w8(flag_byte, 0 if i == 1 else 1)

        r.w32(obj21 + 0x498, 16)
        r.w64(obj21 + 0x4a0, slot_arr)
        init_idx = rng.randint(0, 5)
        r.w32(obj21 + 0x4e0, init_idx)
        for sk in range(16):
            r.w32(slot_arr + sk * 0x38 + 0x00, sk)
            r.w32(slot_arr + sk * 0x38 + 0x18, rng.randint(0, 0xFFFF))

        use_fallback = (i % 15 == 14)
        r.w64(ubo_vtbl_std + 0x18, 0x029da180)
        r.w64(ubo_vtbl_std + 0x20, 0x029dad00)
        r.w64(ubo_vtbl_alt + 0x18, 0x029da180)
        r.w64(ubo_vtbl_alt + 0x20, vfn_alt_align)
        r.w64(obj21 + 0x4e8, ubo_vtbl_alt if use_fallback else ubo_vtbl_std)
        r.w64(obj21 + 0x4f0, ubo_meta_ptr)
        r.w64(ubo_meta_ptr, ubo_meta_arr)
        # u_type: 6 -> words=4, stride_w=4 (elem==stride, 48B); 5 -> words=3, stride_w=4 (elem!=stride!)
        u_type = 5 if (i % 3 == 0) else 6
        r.w16(ubo_meta_arr + 4, rng.choice([0, 0x10]))
        r.w8(ubo_meta_arr + 8, u_type)

        r.w64(obj21 + 0x4f8, ubo_mem)
        r.w32(obj21 + 0x500, 0x200)
        r.w32(obj21 + 0x504, 0)
        r.w64(obj21 + 0x508, 0 if (i % 4 == 0) else mem_pool_obj)
        r.w64(obj21 + 0x510, 0x1000)
        r.w32(obj21 + 0x518, rng.choice([0x40, 0x100, 0x120]))
        r.w8(obj21 + 0x521, rng.randint(0, 2))
        r.w16(obj21 + 0x522, 16)

        # Model + per-core lists
        r.w64(mdl23 + 0x18, mdl18)
        r.w64(mdl18 + 0x38, sp_src)
        for ci in range(3):
            lst = mdl23 + 0x20 + ci * 0x18
            r.w64(lst + 0x00, 0)
            r.w32(lst + 0x10, ci)
            r.w32(lst + 0x14, 8)  # node offset +8 inside 0x38 slot!

        for k in range(3):
            r.wf32(sp_src + k * 4, rng.uniform(-10.0, 10.0))
        r.wf32(sp_src + 12, rng.choice([0.0, 2.0, 8.0, 20.0]))
        for k in range(12):
            r.wf32(mtx22 + k * 4, rng.uniform(-15.0, 15.0))

        # Frustum
        r.wf32(fr25 + 0x00, 1.0); r.wf32(fr25 + 0x14, 1.0); r.wf32(fr25 + 0x28, 1.0)
        r.wf32(fr25 + 0xe0, -50.0); r.wf32(fr25 + 0xe4, 100.0)
        for pk, off in enumerate([0x104, 0x110, 0x11c, 0x128]):
            r.wf32(fr25 + off + 0, rng.uniform(-0.5, 0.5))
            r.wf32(fr25 + off + 4, rng.uniform(-0.5, 0.5))
            r.wf32(fr25 + off + 8, rng.uniform(-0.5, 0.5))
            r.wf32(fr25 + 0x134 + pk * 4, rng.uniform(-20.0, 20.0))

        state["rtti_ok"] = rng.randint(0, 1)
        state["pool_flags"] = rng.choice([0, 4, 5])

        uc_s = {vfn_sub: uc_vsub, vfn_rtti: uc_vrtti, vfn_getflags: uc_gf, vfn_flush: uc_fl}
        c_s  = {vfn_sub: c_vsub,  vfn_rtti: c_vrtti,  vfn_getflags: c_gf,  vfn_flush: c_fl}
        if use_fallback:
            uc_s[0x0166d220] = uc_d220_fallback
            c_s[0x0166d220] = c_d220_fallback

        uc_calls.clear()
        c_calls.clear()
        r.run_both(
            0x0166cf30,
            {
                0: obj21,
                1: 0 if i == 0 else mdl23,
                2: mtx22,
                3: 0 if (i % 7 == 0) else fr25,
                4: rng.randint(0, 3),
                5: 0 if (i % 2 == 0) else 0x0640FACE,
                6: rng.randint(0, 3),
            },
            uc_stubs=uc_s,
            c_stubs=c_s,
            check_mem=[
                (obj21 + 0x4e0, 4),
                (slot_arr, 16 * 0x38),
                (ubo_mem, 0x2000),
                (mdl23 + 0x20, 3 * 0x18),
                (mdl18 + 0xa4, 4),
            ],
            label=f"0166cf30_inlined[{i}]",
        )
        assert c_calls == uc_calls, f"0166cf30_inlined[{i}] call mismatch:\n  C ={c_calls}\n  UC={uc_calls}"
    return n


def main():
    nso_path = find_main_nso()
    print(f"Loading ACNH v1.0.0 main NSO: {nso_path}")
    nso_img = load_relocated_nso(nso_path, MAIN_BASE)

    with tempfile.TemporaryDirectory(prefix="t11_wk_test_") as td:
        lib = compile_host_lib(Path(td))
        n_entries = lib.test_t11_entry_count()
        pcs = [lib.test_t11_entry_pc(i) for i in range(n_entries)]
        print(f"Registered t11_wk HLE entries ({n_entries}): {[hex(p) for p in pcs]}")
        assert n_entries == 6, f"Expected 6 t11_wk entries, got {n_entries}"

        runner = DiffRunner(nso_img, lib)
        rng = random.Random(0xAC4416)

        tests = [
            ("0x01530690 (Monster B-1: 2D grid item lookup)",              test_01530690),
            ("0x01a13eb0 (Monster B-2: collapsed 5->1 FieldMgr lookup)",   test_01a13eb0),
            ("0x01539a10 (Monster A-1: per-tile model submitter + LUT)",   test_01539a10),
            ("0x015395f0 (Monster A-2: 3-core 5800-tile runner, batch16)", test_015395f0),
            ("0x01539320 (Monster A-3: sibling 3-core runner, batch16)",   test_01539320),
            ("0x01619570 (Monster B-3: PutItemMgr priority list parallel)",test_01619570),
            ("0x0166cf30 (t3 inlined: single-cosf ca90 + direct d220)",    test_0166cf30_inlined),
        ]

        total = 0
        for name, fn in tests:
            cnt = fn(runner, rng)
            total += cnt
            print(f"  PASS  {name}: {cnt}/{cnt} bit-exact")

        print(f"\nALL {len(tests)} SUITES PASSED ({total}/{total} Unicorn AArch64 differential cases, 0 mismatches)!")


if __name__ == "__main__":
    main()
