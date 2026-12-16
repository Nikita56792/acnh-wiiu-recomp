#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  - runtime/hle/game_hot_hle_t12_mdl.c:
      1. 0x02ad78f0: gsys::ModelUnit 4x4->3x4 bone matrix transpose (pure leaf, 0 stubs)
      2. 0x02ab7f90: gsys::Model::calc (native loop + 0x010019c0 no-op skip)
      3. 0x02b30310: gsys::ModelUnit tbl2[0]
      4. 0x02b30720: gsys::ModelUnit tbl2[1] (+ bit-5 hook 0x02b34f80)
      5. 0x02b30b60: gsys::ModelUnit tbl2[2] (+ shape vtable[+0x60] cull)
      6. 0x02b30fc0: gsys::ModelUnit tbl2[3] (+ bit-5 hook + vtable[+0x60] cull)
      7. 0x02b31460: gsys::ModelUnit::calc (runs REAL unstubbed tbl2[0..3], 0x02b1b130, 0x02b35ab0!)
  - runtime/hle/game_hot_hle_t6.c (Wave 17 full-inline ResAnimCurve upgrade):
      8. 0x0294fa50: ResAnimCurve::EvalFloat (0 stubs! ALL 3 FindFrame x ALL 9 float evaluators!)
      9. 0x0294fb80: ResAnimCurve::EvalInt   (0 stubs! ALL 3 FindFrame x ALL 8 int/bool evaluators!)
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
#include "game_hot_hle_t12_mdl.h"
#include "game_hot_hle_t6.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;
static uint32_t    g_c_guest_call_count = 0;

void test_set_guest_callback(GuestCallCb cb) {
    g_cb = cb;
}

void test_reset_guest_call_count(void) {
    g_c_guest_call_count = 0;
}

uint32_t test_get_guest_call_count(void) {
    return g_c_guest_call_count;
}

void guest_call(Cpu *c, uint64_t addr) {
    g_c_guest_call_count++;
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t12_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_t12_mdl_entries(&n);
    return n;
}

uint32_t test_t12_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t12_mdl_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t12_mdl_entries(&n);
    for (uint32_t i = 0; i < n; i++) {
        if (e[i].guest_pc == pc) {
            g_guest_base = c->mem;
            e[i].fn(c);
            return 1;
        }
    }
    const GameHotHleEntry *e6 = game_hot_hle_t6_entries(&n);
    for (uint32_t i = 0; i < n; i++) {
        if (e6[i].guest_pc == pc) {
            g_guest_base = c->mem;
            e6[i].fn(c);
            return 1;
        }
    }
    return 0;
}
"""


def compile_host_lib(tmpdir: Path) -> ctypes.CDLL:
    harness_c = tmpdir / "harness.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmpdir / "libgame_hot_hle_t12_mdl_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t12_mdl.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t6.c"),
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
    lib.test_reset_guest_call_count.argtypes = []
    lib.test_get_guest_call_count.restype = ctypes.c_uint32
    lib.test_t12_count.restype = ctypes.c_uint32
    lib.test_t12_pc.argtypes = [ctypes.c_uint32]
    lib.test_t12_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    return lib


def f32_bits(f: float) -> int:
    return struct.unpack("<I", struct.pack("<f", f))[0]


def bits_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


def rand_f32(rng: random.Random, scale: float = 10.0) -> float:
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


UC_XREGS = [
    UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
    UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
    UC_ARM64_REG_X8,
]
UC_VREGS = [UC_ARM64_REG_V0, UC_ARM64_REG_V1, UC_ARM64_REG_V2, UC_ARM64_REG_V3]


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

    def register_stub(self, addr: int, uc_fn, c_fn, is_main_fn: bool = True):
        if is_main_fn:
            if addr not in self._uc_orig_insns:
                self._uc_orig_insns[addr] = bytes(self.mu.mem_read(addr, 4))
            self.mu.mem_write(addr, ARM64_RET_INSN)
        else:
            self.mu.mem_write(addr, ARM64_RET_INSN)
        self.uc_stubs[addr] = uc_fn
        self.c_stubs[addr] = c_fn

    def write_both(self, addr: int, data: bytes, save_if_main: bool = False):
        if save_if_main and addr not in self._saved_data_writes:
            self._saved_data_writes[addr] = bytes(self.mu.mem_read(addr, len(data)))
        self.mu.mem_write(addr, data)
        ctypes.memmove(self.host_mem_ptr + addr, data, len(data))

    def zero_both(self, addr: int, size: int):
        self.write_both(addr, b"\x00" * size)

    def write_u8_both(self, addr: int, val: int, save_if_main: bool = False):
        self.write_both(addr, struct.pack("<B", val & 0xFF), save_if_main)

    def write_u16_both(self, addr: int, val: int, save_if_main: bool = False):
        self.write_both(addr, struct.pack("<H", val & 0xFFFF), save_if_main)

    def write_u32_both(self, addr: int, val: int, save_if_main: bool = False):
        self.write_both(addr, struct.pack("<I", val & 0xFFFFFFFF), save_if_main)

    def write_u64_both(self, addr: int, val: int, save_if_main: bool = False):
        self.write_both(addr, struct.pack("<Q", val & 0xFFFFFFFFFFFFFFFF), save_if_main)

    def write_f32_both(self, addr: int, val: float, save_if_main: bool = False):
        self.write_both(addr, struct.pack("<f", val), save_if_main)

    def read_c(self, addr: int, size: int) -> bytes:
        return bytes((ctypes.c_uint8 * size).from_address(self.host_mem_ptr + addr))

    def read_uc(self, addr: int, size: int) -> bytes:
        return bytes(self.mu.mem_read(addr, size))

    def run_both(
        self,
        fn_addr: int,
        regs: dict[int, int] | None = None,
        fregs: dict[int, int] | None = None,
        mem_regions: list[tuple[int, int]] | None = None,
        check_x0: bool = False,
        check_x0_32: bool = False,
        check_v0: bool = False,
        check_logs: bool = False,
        expect_zero_c_calls: bool = False,
        label: str = "",
    ):
        regs = regs or {}
        fregs = fregs or {}
        mem_regions = mem_regions or []

        self.uc_log.clear()
        self.c_log.clear()

        sp_init = STACK_BASE + STACK_SIZE - 0x1000
        self.zero_both(STACK_BASE + STACK_SIZE - 0x2000, 0x2000)

        # ---- Run Unicorn AArch64 reference ----
        for r in UC_XREGS:
            self.mu.reg_write(r, 0)
        for v in UC_VREGS:
            self.mu.reg_write(v, 0)
        for idx, val in regs.items():
            self.mu.reg_write(UC_XREGS[idx], val & 0xFFFFFFFFFFFFFFFF)
        for idx, val in fregs.items():
            self.mu.reg_write(UC_VREGS[idx], val & 0xFFFFFFFF)
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)
        self.mu.reg_write(UC_ARM64_REG_X30, RET_LR)

        self.mu.emu_start(fn_addr, RET_LR)
        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_v0 = self.mu.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF
        uc_sp = self.mu.reg_read(UC_ARM64_REG_SP)

        # ---- Run Host C HLE ----
        cpu = Cpu()
        cpu.mem = self.host_mem_ptr
        cpu.sp = sp_init
        cpu.x[30] = RET_LR
        for idx, val in regs.items():
            cpu.x[idx] = val & 0xFFFFFFFFFFFFFFFF
        for idx, val in fregs.items():
            cpu_set_v32(cpu, idx, val)

        self.lib.test_reset_guest_call_count()
        ok = self.lib.test_invoke(fn_addr, ctypes.byref(cpu))
        assert ok == 1, f"test_invoke failed for 0x{fn_addr:08x}"
        c_calls = self.lib.test_get_guest_call_count()
        c_x0 = int(cpu.x[0])
        c_v0 = cpu_get_v32(cpu, 0)
        c_sp = int(cpu.sp)

        if expect_zero_c_calls and c_calls != 0:
            raise AssertionError(f"{label} 0x{fn_addr:08x}: expected 0 guest_calls in C, got {c_calls}!")

        if c_sp != sp_init or uc_sp != sp_init:
            raise AssertionError(f"{label} 0x{fn_addr:08x}: SP mismatch uc=0x{uc_sp:x} c=0x{c_sp:x} init=0x{sp_init:x}")

        if check_x0 and uc_x0 != c_x0:
            raise AssertionError(f"{label} 0x{fn_addr:08x}: X0 mismatch uc=0x{uc_x0:016x} c=0x{c_x0:016x}")
        if check_x0_32 and (uc_x0 & 0xFFFFFFFF) != (c_x0 & 0xFFFFFFFF):
            raise AssertionError(f"{label} 0x{fn_addr:08x}: W0 mismatch uc=0x{uc_x0&0xffffffff:08x} c=0x{c_x0&0xffffffff:08x}")
        if check_v0 and uc_v0 != c_v0:
            raise AssertionError(
                f"{label} 0x{fn_addr:08x}: V0 mismatch uc=0x{uc_v0:08x} ({bits_f32(uc_v0)!r}) "
                f"c=0x{c_v0:08x} ({bits_f32(c_v0)!r})"
            )

        if check_logs and self.uc_log != self.c_log:
            raise AssertionError(
                f"{label} 0x{fn_addr:08x}: call log mismatch!\n"
                f"  UC ({len(self.uc_log)}): {self.uc_log[:6]}\n"
                f"  C  ({len(self.c_log)}): {self.c_log[:6]}"
            )

        for base, sz in mem_regions:
            um = self.read_uc(base, sz)
            cm = self.read_c(base, sz)
            if um != cm:
                for off in range(sz):
                    if um[off] != cm[off]:
                        raise AssertionError(
                            f"{label} 0x{fn_addr:08x}: MEM mismatch at 0x{base+off:08x} (+0x{off:x}): "
                            f"uc={um[off:off+16].hex()} c={cm[off:off+16].hex()}"
                        )


# ============================================================================
# 1. Test 0x02ad78f0 (gsys::ModelUnit 4x4->3x4 bone matrix transpose, 0 stubs)
# ============================================================================

def test_02ad78f0(h: Harness, n_cases: int = 120):
    rng = random.Random(0x02ad78f0)
    h.clear_stubs()

    obj_va  = HEAP_BASE + 0x1000
    sub_va  = HEAP_BASE + 0x1200
    mats_va = HEAP_BASE + 0x2000  # room for negative & positive bone indices
    dst_va  = HEAP_BASE + 0x5000

    for tc in range(n_cases):
        h.zero_both(HEAP_BASE + 0x1000, 0x5000)
        base_mat_va = mats_va + 0x1000  # allow negative w2 down to -64
        h.write_u64_both(obj_va + 0x110, sub_va)
        h.write_u64_both(sub_va + 0x20, base_mat_va)

        if tc == 0:
            w2 = -3
        elif tc == 1:
            w2 = 0
        else:
            w2 = rng.randint(-8, 15)

        src_va = base_mat_va + w2 * 64
        # Fill 16 arbitrary 32-bit bit patterns (including NaNs, -0.0, sentinel bit patterns)
        words = [rng.getrandbits(32) for _ in range(16)]
        if tc == 2:
            words = [0x7FC12345, 0x80000000, 0xFF800000, 0xDEADBEEF] * 4
        h.write_both(src_va, struct.pack("<16I", *words))

        # Test overlapping dst == src on every 5th case!
        cur_dst = src_va if (tc % 5 == 0) else (src_va + 0x10 if tc % 7 == 0 else dst_va)
        h.write_both(cur_dst, b"\xAA" * 48) if cur_dst == dst_va else None

        h.run_both(
            0x02ad78f0,
            regs={0: obj_va, 1: cur_dst, 2: w2 & 0xFFFFFFFF},
            mem_regions=[(cur_dst, 64), (src_va, 64)],
            expect_zero_c_calls=True,
            label=f"02ad78f0 tc={tc}",
        )
    print(f"  [PASS] 0x02ad78f0 (4x4->3x4 bone matrix transpose, 0 stubs): {n_cases}/{n_cases} 0-ULP exact")


# ============================================================================
# 2. Test 0x02ab7f90 (gsys::Model::calc)
# ============================================================================

def test_02ab7f90(h: Harness, n_cases: int = 100):
    rng = random.Random(0x02ab7f90)
    h.clear_stubs()

    fn_a = STUB_BASE + 0x200
    fn_b = STUB_BASE + 0x210

    def mk_cb(tag):
        def mk(is_uc):
            def fn(obj):
                x0 = obj.reg_read(UC_ARM64_REG_X0) if is_uc else int(obj.x[0])
                (h.uc_log if is_uc else h.c_log).append((tag, x0))
            return fn
        return mk

    h.register_stub(fn_a, mk_cb("A")(True), mk_cb("A")(False), is_main_fn=False)
    h.register_stub(fn_b, mk_cb("B")(True), mk_cb("B")(False), is_main_fn=False)

    mdl_va   = HEAP_BASE + 0x1000
    arr_va   = HEAP_BASE + 0x1200
    slots_va = HEAP_BASE + 0x1400
    objs_va  = HEAP_BASE + 0x1800
    vt_a     = HEAP_BASE + 0x2000
    vt_b     = HEAP_BASE + 0x2400
    vt_noop  = HEAP_BASE + 0x2800
    vt_noop2 = HEAP_BASE + 0x2C00
    vt_noop3 = HEAP_BASE + 0x3000

    h.zero_both(HEAP_BASE + 0x1000, 0x2800)
    h.write_u64_both(vt_a + 0x260, fn_a)
    h.write_u64_both(vt_b + 0x260, fn_b)
    h.write_u64_both(vt_noop  + 0x260, 0x010019c0)  # real ARM64 `ret` in main!
    h.write_u64_both(vt_noop2 + 0x260, 0x01792660)  # real ARM64 `ret` in main!
    h.write_u64_both(vt_noop3 + 0x260, 0x02b4e5b0)  # real ARM64 `ret` in main!

    for tc in range(n_cases):
        cnt = 0 if tc == 0 else rng.randint(1, 10)
        h.write_u32_both(mdl_va + 0x40, cnt)
        h.write_u64_both(mdl_va + 0x48, arr_va)
        for i in range(cnt):
            slot = slots_va + i * 8
            obj  = objs_va + i * 16
            vt   = rng.choice([vt_a, vt_b, vt_noop, vt_noop2, vt_noop3])
            h.write_u64_both(arr_va + i * 8, slot)
            h.write_u64_both(slot, obj)
            h.write_u64_both(obj, vt)

        h.run_both(
            0x02ab7f90,
            regs={0: mdl_va},
            check_logs=True,
            label=f"02ab7f90 tc={tc}",
        )
    print(f"  [PASS] 0x02ab7f90 (gsys::Model::calc + static ret-stub skip): {n_cases}/{n_cases} exact")


# ============================================================================
# 3-6. Test tbl2[0..3] (0x02b30310, 0x02b30720, 0x02b30b60, 0x02b30fc0)
# ============================================================================

def setup_tbl2_fixtures(h: Harness, rng: random.Random, tc: int, base: int,
                        this_vt_fn: int, shape_vt18_fn: int, shape_vt60_fn: int):
    """Build valid ModelUnit, ViewEntry array, View, ModelScene, Shapes, Flags, and Queues."""
    this_va     = base + 0x0000  # ModelUnit (0x100)
    this_vt     = base + 0x0100  # vtable (+0x218)
    shapes_arr  = base + 0x0400  # ptrs to shapes
    shapes_buf  = base + 0x0500  # up to 8 shapes x 0x40
    shape_vt    = base + 0x0800  # shape vtable (+0x18, +0x60)
    flags_arr   = base + 0x0900  # flag entries (stride 0xc)
    vslot_tbl   = base + 0x1000  # per-view slot table (stride 0x58)
    m50_arr     = base + 0x1400  # material flags (stride 0xc)
    draw_items  = base + 0x1800  # draw item slots (stride 0x48, up to 32)
    entries_va  = base + 0x2400  # ViewEntry array (stride 0x30, terminated by view=0)
    views_buf   = base + 0x2800  # up to 3 views x 0x400
    q_arrays    = base + 0x3800  # queue pointer arrays (8 queues x 0x100)
    scene_va    = base + 0x4000  # ModelScene (needs +0x15f8 and +0x5618 -> 0x5800)

    h.zero_both(base, 0x9800)

    h.write_u64_both(this_vt + 0x218, this_vt_fn)
    h.write_u64_both(shape_vt + 0x18, shape_vt18_fn)
    h.write_u64_both(shape_vt + 0x60, shape_vt60_fn)

    n_views  = 0 if tc == 0 else rng.randint(1, 3)
    n_shapes = 0 if tc == 1 else rng.randint(1, 5)
    af_shift = rng.randint(0, 6)

    h.write_u64_both(this_va + 0x00, this_vt)
    h.write_u64_both(this_va + 0x08, shapes_arr)
    h.write_u64_both(this_va + 0x40, flags_arr)
    h.write_u64_both(this_va + 0x48, vslot_tbl)
    h.write_u64_both(this_va + 0x50, m50_arr)
    h.write_u8_both(this_va + 0xaf, af_shift)
    h.write_u16_both(this_va + 0xb6, n_shapes)

    h.write_u64_both(scene_va + 0x5618, 0xCAFEBABE00000000 | (tc & 0xFFFF))

    for si in range(n_shapes):
        sh = shapes_buf + si * 0x40
        h.write_u64_both(shapes_arr + si * 8, sh)
        h.write_u64_both(sh + 0x00, shape_vt)
        h.write_u32_both(sh + 0x10, rng.getrandbits(32) & 0x00FFFFFF)
        h.write_u16_both(sh + 0x14, si)  # unique draw_item slot
        h.write_u16_both(sh + 0x16, si)  # shape_16 index
        h.write_u8_both(sh + 0x18, rng.randint(0, 255))
        h.write_u32_both(m50_arr + si * 0xc, rng.choice([0, 0x400000, 0x00400123, 0x00000001]))

    # Populate flags_arr for flag_idx in [0 .. 40)
    for fi in range(40):
        fe = flags_arr + fi * 0xc
        f0 = rng.choice([0, 1, 2, 3, 4, 5, 7, 8, 9, 10, 12, 13, 15])
        b4 = rng.choice([0, 0x01, 0x20, 0x21, 0x3F, 0xFF])
        m8 = rng.getrandbits(32)
        h.write_u16_both(fe + 0, f0)
        h.write_u8_both(fe + 4, b4)
        h.write_u32_both(fe + 8, m8)

    for vi in range(n_views):
        vw = views_buf + vi * 0x400
        ent = entries_va + vi * 0x30
        h.write_u16_both(vw + 0, vi)

        # View sub-tables for vtable[+0x60] (af_shift << 3 + 0x18 / 0xf8)
        for sh_i in range(8):
            h.write_u64_both(vw + sh_i * 8 + 0x18, 0x100000 + vi * 0x100 + sh_i)
            h.write_u64_both(vw + sh_i * 8 + 0xf8, 0x200000 + vi * 0x100 + sh_i)

        # Queue arrays inside view:
        #   q294: arr @ +0x288, cnt @ +0x294
        #   q_b1[0]: arr @ +0x208, cnt @ +0x214
        #   q_b1[1]: arr @ +0x248, cnt @ +0x254
        #   q_b3[0] (off 0xc0): arr @ +0x2c8, cnt @ +0x2d4
        #   q_b3[1] (off 0x100): arr @ +0x308, cnt @ +0x314
        #   q_b2[0]: arr @ +0x350, cnt @ +0x35c
        #   q_b2[1]: arr @ +0x390, cnt @ +0x39c
        q_base = q_arrays + vi * 0x200
        q_offs = [0x288, 0x208, 0x248, 0x2c8, 0x308, 0x350, 0x390]
        for qi, qoff in enumerate(q_offs):
            h.write_u64_both(vw + qoff, q_base + qi * 0x40)
            h.write_u32_both(vw + qoff + 0x0c, rng.randint(0, 1))

        # Per-view draw_item array pointer at vslot_tbl + vi * 0x58
        h.write_u64_both(vslot_tbl + vi * 0x58, draw_items + vi * 0x200)

        # Populate ViewEntry
        dist = float("nan") if (tc == 2 and vi == 0) else rand_f32(rng, 100.0)
        h.write_f32_both(ent + 0x00, dist)
        h.write_u8_both(ent + 0x08, rng.choice([0, 0x01, 0x20, 0x25, 0xFF]))
        h.write_u32_both(ent + 0x0c, rng.choice([0, 8, (1 << af_shift), (1 << af_shift) | 8, 0xFFFFFFFF]))
        h.write_u32_both(ent + 0x14, rng.getrandbits(32) & 0xFF000000)
        h.write_u32_both(ent + 0x18, rng.randint(0, 15))
        h.write_u32_both(ent + 0x1c, rng.getrandbits(32))
        h.write_u64_both(ent + 0x20, vw)
        h.write_u8_both(ent + 0x28, rng.choice([0, 1]))

    # Sentinel entry with view == 0
    h.write_u64_both(entries_va + n_views * 0x30 + 0x20, 0)

    mem_regions = [
        (draw_items, 0x800),
        (views_buf, 0xC00),
        (q_arrays, 0x800),
    ]
    return this_va, entries_va, scene_va, mem_regions


def test_tbl2_one(h: Harness, fn_addr: int, idx: int, n_cases: int = 100):
    rng = random.Random(fn_addr)
    h.clear_stubs()

    vt218_stub = STUB_BASE + 0x300
    vt18_stub  = STUB_BASE + 0x310
    vt60_stub  = STUB_BASE + 0x320

    state = {"cnt_218": 0, "tc": 0}

    def mk_218(is_uc):
        def fn(obj):
            x0 = obj.reg_read(UC_ARM64_REG_X0) if is_uc else int(obj.x[0])
            (h.uc_log if is_uc else h.c_log).append(("vt218", x0))
            ret = 4  # stride between shape_16 rows
            if is_uc: obj.reg_write(UC_ARM64_REG_X0, ret)
            else:     obj.x[0] = ret
        return fn

    def mk_18(is_uc):
        def fn(obj):
            x0 = obj.reg_read(UC_ARM64_REG_X0) if is_uc else int(obj.x[0])
            (h.uc_log if is_uc else h.c_log).append(("vt18", x0))
            ret = ((x0 >> 6) + state["tc"]) & 3
            if is_uc: obj.reg_write(UC_ARM64_REG_X0, ret)
            else:     obj.x[0] = ret
        return fn

    def mk_60(is_uc):
        def fn(obj):
            if is_uc:
                args = [obj.reg_read(UC_XREGS[i]) for i in range(8)]
                sk_va = args[6]
                sk = struct.unpack("<I", bytes(obj.mem_read(sk_va, 4)))[0]
                h.uc_log.append(("vt60", args[0], args[1] & 0xFFFFFFFF, args[2] & 0xFF, args[3] & 0xFFFFFFFF, args[4], args[5], sk, args[7]))
                # Modify sort_key in place!
                new_sk = f32_bits(bits_f32(sk) + 0.5) if not math.isnan(bits_f32(sk)) else sk
                obj.mem_write(sk_va, struct.pack("<I", new_sk))
                ret = ((args[0] >> 6) + args[1] + state["tc"]) & 1
                obj.reg_write(UC_ARM64_REG_X0, ret)
            else:
                args = [int(obj.x[i]) for i in range(8)]
                sk_va = args[6]
                sk = struct.unpack("<I", h.read_c(sk_va, 4))[0]
                h.c_log.append(("vt60", args[0], args[1] & 0xFFFFFFFF, args[2] & 0xFF, args[3] & 0xFFFFFFFF, args[4], args[5], sk, args[7]))
                new_sk = f32_bits(bits_f32(sk) + 0.5) if not math.isnan(bits_f32(sk)) else sk
                ctypes.memmove(h.host_mem_ptr + sk_va, struct.pack("<I", new_sk), 4)
                ret = ((args[0] >> 6) + args[1] + state["tc"]) & 1
                obj.x[0] = ret
        return fn

    def mk_2b34f80(is_uc):
        def fn(obj):
            if is_uc:
                a0 = obj.reg_read(UC_ARM64_REG_X0) & 0xFFFFFFFF
                a1 = obj.reg_read(UC_ARM64_REG_X1)
                a2 = obj.reg_read(UC_ARM64_REG_X2)
                a3 = obj.reg_read(UC_ARM64_REG_X3)
                a4 = obj.reg_read(UC_ARM64_REG_X4) & 0xFFFFFFFF
                mv = struct.unpack("<I", bytes(obj.mem_read(a3, 4)))[0]
                h.uc_log.append(("2b34f80", a0, a1, a2, mv, a4))
                ret = 0 if ((state["tc"] + a0) % 3 == 0) else (mv & 0x1F) | 0x40
                obj.reg_write(UC_ARM64_REG_X0, ret)
            else:
                a0 = int(obj.x[0]) & 0xFFFFFFFF
                a1 = int(obj.x[1])
                a2 = int(obj.x[2])
                a3 = int(obj.x[3])
                a4 = int(obj.x[4]) & 0xFFFFFFFF
                mv = struct.unpack("<I", h.read_c(a3, 4))[0]
                h.c_log.append(("2b34f80", a0, a1, a2, mv, a4))
                ret = 0 if ((state["tc"] + a0) % 3 == 0) else (mv & 0x1F) | 0x40
                obj.x[0] = ret
        return fn

    h.register_stub(vt218_stub, mk_218(True), mk_218(False), is_main_fn=False)
    h.register_stub(vt18_stub,  mk_18(True),  mk_18(False),  is_main_fn=False)
    h.register_stub(vt60_stub,  mk_60(True),  mk_60(False),  is_main_fn=False)
    h.register_stub(0x02b34f80, mk_2b34f80(True), mk_2b34f80(False), is_main_fn=True)

    for tc in range(n_cases):
        state["tc"] = tc
        this_va, entries_va, scene_va, regions = setup_tbl2_fixtures(
            h, rng, tc, HEAP_BASE + 0x10000, vt218_stub, vt18_stub, vt60_stub
        )
        core_id = rng.randint(0, 3)
        h.run_both(
            fn_addr,
            regs={0: this_va, 1: entries_va, 2: scene_va, 3: core_id},
            mem_regions=regions,
            check_logs=True,
            label=f"tbl2[{idx}] tc={tc}",
        )
    print(f"  [PASS] 0x{fn_addr:08x} (tbl2[{idx}] unified draw-submission): {n_cases}/{n_cases} 0-ULP exact")


# ============================================================================
# 7. Test 0x02b31460 (gsys::ModelUnit::calc — REAL unstubbed tbl2[0..3]!)
# ============================================================================

def test_02b31460(h: Harness, n_cases: int = 128):
    rng = random.Random(0x02b31460)
    h.clear_stubs()

    # Read real tbl1[0..15] addresses from main NSO
    tbl1_ptr = struct.unpack("<Q", h.read_c(0x0431ade0, 8))[0]
    tbl1_fns = []
    for i in range(16):
        fn, _adj = struct.unpack("<Qq", h.read_c(tbl1_ptr + i * 16, 16))
        tbl1_fns.append(fn)

    cb80_v10   = STUB_BASE + 0x400
    cb80_v00   = STUB_BASE + 0x410
    upd_v00    = STUB_BASE + 0x420
    vt290_fn   = STUB_BASE + 0x430
    vt298_fn   = STUB_BASE + 0x440
    cb78_v00   = STUB_BASE + 0x450
    vt218_stub = STUB_BASE + 0x460
    vt18_stub  = STUB_BASE + 0x470
    vt60_stub  = STUB_BASE + 0x480

    state = {
        "tc": 0, "cb80_ret": 0, "tbl1_ret": 1, "b20340_ret": 0, "cb78_ret": 0,
        "tbl2_b10": 0, "tbl2_b11": 0, "tbl2_b12": 0,
        "view_va": 0, "p18_va": 0, "set_p18_nz": 0,
    }

    def mk_simple(tag, ret_key=None):
        def mk(is_uc):
            def fn(obj):
                if is_uc:
                    x0 = obj.reg_read(UC_ARM64_REG_X0)
                    h.uc_log.append((tag, x0))
                    if ret_key is not None:
                        obj.reg_write(UC_ARM64_REG_X0, state[ret_key])
                else:
                    x0 = int(obj.x[0])
                    h.c_log.append((tag, x0))
                    if ret_key is not None:
                        obj.x[0] = state[ret_key]
            return fn
        return mk

    def mk_cb80_v00(is_uc):
        def fn(obj):
            if is_uc:
                x0, x1 = obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1)
                h.uc_log.append(("cb80_v00", x0, bytes(obj.mem_read(x1, 0x24))))
            else:
                x0, x1 = int(obj.x[0]), int(obj.x[1])
                h.c_log.append(("cb80_v00", x0, h.read_c(x1, 0x24)))
        return fn

    def mk_upd(is_uc):
        def fn(obj):
            if is_uc:
                a = (obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1),
                     obj.reg_read(UC_ARM64_REG_X2) & 0xFFFFFFFF, obj.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF)
                h.uc_log.append(("upd",) + a)
            else:
                a = (int(obj.x[0]), int(obj.x[1]), int(obj.x[2]) & 0xFFFFFFFF, cpu_get_v32(obj, 0))
                h.c_log.append(("upd",) + a)
        return fn

    def mk_vt290(is_uc):
        def fn(obj):
            if is_uc:
                a = tuple(obj.reg_read(UC_XREGS[i]) for i in range(6))
                h.uc_log.append(("vt290", a[0], a[1], a[2] & 0xFFFFFFFF, a[3] & 0xFFFFFFFF, a[4], a[5] & 0xFFFFFFFF))
            else:
                a = tuple(int(obj.x[i]) for i in range(6))
                h.c_log.append(("vt290", a[0], a[1], a[2] & 0xFFFFFFFF, a[3] & 0xFFFFFFFF, a[4], a[5] & 0xFFFFFFFF))
        return fn

    def mk_vt298(is_uc):
        def fn(obj):
            if is_uc:
                a = tuple(obj.reg_read(UC_XREGS[i]) for i in range(4))
                h.uc_log.append(("vt298", a[0], a[1], a[2], a[3] & 0xFFFFFFFF))
            else:
                a = tuple(int(obj.x[i]) for i in range(4))
                h.c_log.append(("vt298", a[0], a[1], a[2], a[3] & 0xFFFFFFFF))
        return fn

    def mk_2b20340(is_uc):
        def fn(obj):
            if is_uc:
                a = (obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1), obj.reg_read(UC_ARM64_REG_X2) & 0xFFFFFFFF)
                h.uc_log.append(("2b20340",) + a)
                obj.reg_write(UC_ARM64_REG_X0, state["b20340_ret"])
            else:
                a = (int(obj.x[0]), int(obj.x[1]), int(obj.x[2]) & 0xFFFFFFFF)
                h.c_log.append(("2b20340",) + a)
                obj.x[0] = state["b20340_ret"]
        return fn

    def mk_cb78(is_uc):
        def fn(obj):
            if is_uc:
                h.uc_log.append(("cb78", obj.reg_read(UC_ARM64_REG_X0), obj.reg_read(UC_ARM64_REG_X1)))
                obj.reg_write(UC_ARM64_REG_X0, state["cb78_ret"])
            else:
                h.c_log.append(("cb78", int(obj.x[0]), int(obj.x[1])))
                obj.x[0] = state["cb78_ret"]
        return fn

    def mk_tbl1(idx):
        def mk(is_uc):
            def fn(obj):
                if is_uc:
                    args = [obj.reg_read(UC_XREGS[i]) for i in range(8)]
                    sp = obj.reg_read(UC_ARM64_REG_SP)
                    p8 = struct.unpack("<Q", bytes(obj.mem_read(sp, 8)))[0]
                    flg4 = bytes(obj.mem_read(p8, 4))
                    arr_va = args[3]
                    # Verify all 33 initialized ViewEntry fields!
                    init_ok = True
                    for ei in range(33):
                        eb = arr_va + ei * 0x30
                        if bytes(obj.mem_read(eb + 8, 1)) != b"\x00": init_ok = False
                        if bytes(obj.mem_read(eb + 12, 8)) != b"\x00" * 8: init_ok = False
                        if bytes(obj.mem_read(eb + 28, 4)) != b"\x00" * 4: init_ok = False
                    h.uc_log.append(("tbl1", idx, args[0], args[1], args[2] & 0xFFFFFFFF, args[4],
                                     args[5] & 0xFFFFFFFF, args[6] & 0xFFFFFFFF, args[7] & 0xFFFFFFFF, flg4, init_ok))
                    # Populate 1 valid ViewEntry + terminator so REAL tbl2[0..3] runs!
                    obj.mem_write(arr_va + 0x00, struct.pack("<f", 12.5))
                    obj.mem_write(arr_va + 0x08, b"\x3F")
                    obj.mem_write(arr_va + 0x0c, struct.pack("<I", 0xFFFFFFFF))
                    obj.mem_write(arr_va + 0x14, struct.pack("<III", 0x01000000, 3, 0x0F0F0F0F))
                    obj.mem_write(arr_va + 0x20, struct.pack("<Q", state["view_va"]))
                    obj.mem_write(arr_va + 0x28, b"\x01")
                    obj.mem_write(arr_va + 0x30 + 0x20, struct.pack("<Q", 0))
                    # Optionally update sp+0x10..0x12 to exercise all 4 tbl2[0..3]!
                    obj.mem_write(p8, bytes([state["tbl2_b10"], state["tbl2_b11"], state["tbl2_b12"]]))
                    if state["set_p18_nz"] and state["p18_va"]:
                        obj.mem_write(state["p18_va"] + 0xa, struct.pack("<H", 1))
                    obj.reg_write(UC_ARM64_REG_X0, state["tbl1_ret"])
                else:
                    args = [int(obj.x[i]) for i in range(8)]
                    sp = int(obj.sp)
                    p8 = struct.unpack("<Q", h.read_c(sp, 8))[0]
                    flg4 = h.read_c(p8, 4)
                    arr_va = args[3]
                    init_ok = True
                    for ei in range(33):
                        eb = arr_va + ei * 0x30
                        if h.read_c(eb + 8, 1) != b"\x00": init_ok = False
                        if h.read_c(eb + 12, 8) != b"\x00" * 8: init_ok = False
                        if h.read_c(eb + 28, 4) != b"\x00" * 4: init_ok = False
                    h.c_log.append(("tbl1", idx, args[0], args[1], args[2] & 0xFFFFFFFF, args[4],
                                    args[5] & 0xFFFFFFFF, args[6] & 0xFFFFFFFF, args[7] & 0xFFFFFFFF, flg4, init_ok))
                    ctypes.memmove(h.host_mem_ptr + arr_va + 0x00, struct.pack("<f", 12.5), 4)
                    ctypes.memmove(h.host_mem_ptr + arr_va + 0x08, b"\x3F", 1)
                    ctypes.memmove(h.host_mem_ptr + arr_va + 0x0c, struct.pack("<I", 0xFFFFFFFF), 4)
                    ctypes.memmove(h.host_mem_ptr + arr_va + 0x14, struct.pack("<III", 0x01000000, 3, 0x0F0F0F0F), 12)
                    ctypes.memmove(h.host_mem_ptr + arr_va + 0x20, struct.pack("<Q", state["view_va"]), 8)
                    ctypes.memmove(h.host_mem_ptr + arr_va + 0x28, b"\x01", 1)
                    ctypes.memmove(h.host_mem_ptr + arr_va + 0x30 + 0x20, struct.pack("<Q", 0), 8)
                    ctypes.memmove(h.host_mem_ptr + p8, bytes([state["tbl2_b10"], state["tbl2_b11"], state["tbl2_b12"]]), 3)
                    if state["set_p18_nz"] and state["p18_va"]:
                        ctypes.memmove(h.host_mem_ptr + state["p18_va"] + 0xa, struct.pack("<H", 1), 2)
                    obj.x[0] = state["tbl1_ret"]
            return fn
        return mk

    def mk_218(is_uc):
        def fn(obj):
            if is_uc: obj.reg_write(UC_ARM64_REG_X0, 2)
            else:     obj.x[0] = 2
        return fn

    def mk_18(is_uc):
        def fn(obj):
            if is_uc: obj.reg_write(UC_ARM64_REG_X0, 1)
            else:     obj.x[0] = 1
        return fn

    def mk_60(is_uc):
        def fn(obj):
            if is_uc:
                sk_va = obj.reg_read(UC_ARM64_REG_X6)
                sk = struct.unpack("<f", bytes(obj.mem_read(sk_va, 4)))[0]
                obj.mem_write(sk_va, struct.pack("<f", sk + 1.25))
                obj.reg_write(UC_ARM64_REG_X0, 1)
            else:
                sk_va = int(obj.x[6])
                sk = struct.unpack("<f", h.read_c(sk_va, 4))[0]
                ctypes.memmove(h.host_mem_ptr + sk_va, struct.pack("<f", sk + 1.25), 4)
                obj.x[0] = 1
        return fn

    def mk_2b34f80(is_uc):
        def fn(obj):
            if is_uc:
                mv = struct.unpack("<I", bytes(obj.mem_read(obj.reg_read(UC_ARM64_REG_X3), 4)))[0]
                h.uc_log.append(("2b34f80", mv))
                obj.reg_write(UC_ARM64_REG_X0, mv | 0x80)
            else:
                mv = struct.unpack("<I", h.read_c(int(obj.x[3]), 4))[0]
                h.c_log.append(("2b34f80", mv))
                obj.x[0] = mv | 0x80
        return fn

    # Register stubs (NOTE: tbl2[0..3], 0x02b1b130, 0x02b35ab0 are NOT stubbed — REAL ARM64 runs in Unicorn!)
    h.register_stub(cb80_v10,   mk_simple("cb80_v10", "cb80_ret")(True), mk_simple("cb80_v10", "cb80_ret")(False), is_main_fn=False)
    h.register_stub(cb80_v00,   mk_cb80_v00(True), mk_cb80_v00(False), is_main_fn=False)
    h.register_stub(upd_v00,    mk_upd(True),      mk_upd(False),      is_main_fn=False)
    h.register_stub(vt290_fn,   mk_vt290(True),    mk_vt290(False),    is_main_fn=False)
    h.register_stub(vt298_fn,   mk_vt298(True),    mk_vt298(False),    is_main_fn=False)
    h.register_stub(cb78_v00,   mk_cb78(True),     mk_cb78(False),     is_main_fn=False)
    h.register_stub(vt218_stub, mk_218(True),      mk_218(False),      is_main_fn=False)
    h.register_stub(vt18_stub,  mk_18(True),       mk_18(False),       is_main_fn=False)
    h.register_stub(vt60_stub,  mk_60(True),       mk_60(False),       is_main_fn=False)
    h.register_stub(0x02b2bd00, mk_simple("2b2bd00")(True), mk_simple("2b2bd00")(False), is_main_fn=True)
    h.register_stub(0x02b20340, mk_2b20340(True), mk_2b20340(False), is_main_fn=True)
    h.register_stub(0x02b34f80, mk_2b34f80(True), mk_2b34f80(False), is_main_fn=True)
    for idx, fn in enumerate(tbl1_fns):
        h.register_stub(fn, mk_tbl1(idx)(True), mk_tbl1(idx)(False), is_main_fn=True)

    base        = HEAP_BASE + 0x20000
    this_va     = base + 0x0000
    this_vt     = base + 0x0200
    cb80_vt     = base + 0x0600
    cb78_obj    = base + 0x0680
    cb78_vt     = base + 0x0700
    p18_va      = base + 0x0780
    p10_va      = base + 0x0800
    p10_arr     = base + 0x0880
    p10_subs    = base + 0x0900
    shapes_arr  = base + 0x0B00
    shapes_buf  = base + 0x0C00
    shape_vt    = base + 0x0E00
    flags_arr   = base + 0x0F00
    vslot_tbl   = base + 0x1200
    m50_arr     = base + 0x1400
    draw_items  = base + 0x1600
    view_va     = base + 0x1C00
    q_arrays    = base + 0x2200
    viewmgr_va  = base + 0x2800
    upd_list    = base + 0x3000
    upd_objs    = base + 0x3100
    upd_vt      = base + 0x3300
    q5610_va    = base + 0x3400
    q5610_arr   = base + 0x3500
    sub_p8_va   = base + 0x3800
    scene_va    = base + 0x4000  # size 0x6000

    for tc in range(n_cases):
        h.zero_both(base, 0xA000)
        state["tc"] = tc
        state["view_va"] = view_va

        # Set up ModelUnit + vtables (exercise all verified static 1-insn ret stubs too)
        h.write_u64_both(this_vt + 0x218, vt218_stub)
        ret_290_stubs = (0x010019c0, 0x017926c0, 0x02b4e5b0)
        ret_298_stubs = (0x010019c0, 0x017926d0, 0x02b4e5b0)
        h.write_u64_both(this_vt + 0x290, ret_290_stubs[(tc // 5) % 3] if (tc % 5 == 0) else vt290_fn)
        h.write_u64_both(this_vt + 0x298, ret_298_stubs[(tc // 6) % 3] if (tc % 6 == 0) else vt298_fn)
        h.write_u64_both(cb80_vt + 0x00, cb80_v00)
        h.write_u64_both(cb80_vt + 0x10, cb80_v10)
        h.write_u64_both(cb78_vt + 0x00, cb78_v00)
        h.write_u64_both(cb78_obj, cb78_vt)
        h.write_u64_both(shape_vt + 0x18, vt18_stub)
        h.write_u64_both(shape_vt + 0x60, vt60_stub)
        h.write_u64_both(upd_vt, upd_v00)

        a4 = 0 if tc == 0 else rng.randint(1, 0xFF)
        h.write_u64_both(this_va + 0x00, this_vt)
        h.write_u64_both(this_va + 0x08, shapes_arr)
        use_p10 = (tc % 3 == 0)
        h.write_u64_both(this_va + 0x10, p10_va if use_p10 else 0)
        use_p18 = (tc % 4 != 0)
        h.write_u64_both(this_va + 0x18, p18_va if use_p18 else 0)
        state["p18_va"] = p18_va if use_p18 else 0
        state["set_p18_nz"] = 1 if (tc % 2 == 0) else 0
        h.write_u16_both(p18_va + 0xa, 0x1234)  # verify cleared before tbl1!

        h.write_u64_both(this_va + 0x40, flags_arr)
        h.write_u64_both(this_va + 0x48, vslot_tbl)
        h.write_u64_both(this_va + 0x50, m50_arr)
        h.write_u64_both(this_va + 0x78, cb78_obj if (tc % 2 == 0) else 0)
        h.write_u64_both(this_va + 0x80, cb80_vt)
        h.write_u32_both(this_va + 0xa4, a4)
        h.write_u16_both(this_va + 0xac, rng.choice([0xFFFF, 0x00FF, 0x000F, 0x002B]))
        h.write_u8_both(this_va + 0xae, rng.randint(0, 7))
        h.write_u8_both(this_va + 0xaf, rng.randint(0, 4))
        h.write_u16_both(this_va + 0xb6, 2)
        h.write_u16_both(this_va + 0xb8, rng.choice([0, 1]))
        h.write_u8_both(this_va + 0xba, rng.choice([0, 0x10]))

        # p10 sub-array (for real unstubbed 0x02b35ab0!)
        n_sub = rng.randint(0, 4)
        h.write_u64_both(p10_va + 0x10, p10_arr)
        h.write_u32_both(p10_va + 0x1c, n_sub)
        for si in range(n_sub):
            sobj = p10_subs + si * 0x40
            h.write_u64_both(p10_arr + si * 8, sobj)
            h.write_u16_both(sobj + 0x2a, rng.choice([0, 1]))

        # Shapes + View for real tbl2[0..3]
        for si in range(2):
            sh = shapes_buf + si * 0x40
            h.write_u64_both(shapes_arr + si * 8, sh)
            h.write_u64_both(sh + 0x00, shape_vt)
            h.write_u32_both(sh + 0x10, 0x100 + si)
            h.write_u16_both(sh + 0x14, si)
            h.write_u16_both(sh + 0x16, si)
            h.write_u8_both(sh + 0x18, 0x55 + si)
            h.write_u32_both(m50_arr + si * 0xc, 0x400000 if si == 0 else 0)
        for fi in range(10):
            h.write_u16_both(flags_arr + fi * 0xc + 0, rng.choice([1, 2, 5, 13]))
            h.write_u8_both(flags_arr + fi * 0xc + 4, 0x21)
            h.write_u32_both(flags_arr + fi * 0xc + 8, 0x00F000F0)
        h.write_u64_both(vslot_tbl, draw_items)
        h.write_u16_both(view_va, 0)
        for qi, qoff in enumerate([0x288, 0x208, 0x248, 0x2c8, 0x308, 0x350, 0x390]):
            h.write_u64_both(view_va + qoff, q_arrays + qi * 0x40)

        # Scene fields: +0x46f8 (for real unstubbed 0x02b1b130!), +0x4b10, +0x51d8, +0x55f4, +0x5610, +0x5618, +0x57b0
        h.write_u64_both(scene_va + 0x46f8 + 0x008, sub_p8_va)
        h.write_u64_both(scene_va + 0x46f8 + 0x418, 0x1234 if (tc % 2 == 0) else 0)
        h.write_u8_both(sub_p8_va + 0x530, rng.choice([0, 1]))
        h.write_u64_both(scene_va + 0x4b10, HEAP_BASE + 0x7770)
        h.write_f32_both(scene_va + 0x51d8, rand_f32(rng, 2.0))
        h.write_u32_both(scene_va + 0x55f4, rng.randint(1, 0xFF))
        h.write_u64_both(scene_va + 0x5610, q5610_va)
        h.write_u64_both(scene_va + 0x5618, 0xBEEF0000 + tc)
        h.write_u32_both(scene_va + 0x57b0, 0x1000 + tc)
        h.write_u32_both(q5610_va + 0x08, rng.randint(0, 2))
        h.write_u64_both(q5610_va + 0x10, q5610_arr)

        # ViewMgr +0x3d0
        h.write_u8_both(viewmgr_va + 0x3d0, rng.choice([0, 1]))

        # Optional intrusive updater list x5
        x5 = 0
        if tc % 3 != 0:
            x5 = upd_list
            n_upd = rng.randint(0, 3)
            node_off = 0x10
            h.write_u32_both(upd_list + 0x10, n_upd)
            h.write_u32_both(upd_list + 0x14, node_off)
            if n_upd == 0:
                h.write_u64_both(upd_list + 8, upd_list)
            else:
                prev_node = upd_list
                for ui in range(n_upd):
                    uobj = upd_objs + ui * 0x40
                    unode = uobj + node_off
                    h.write_u64_both(uobj, upd_vt)
                    h.write_u64_both(prev_node + 8, unode)
                    prev_node = unode
                h.write_u64_both(prev_node + 8, upd_list)

        # Control stub returns & force all 4 tbl2[0..3] indices!
        state["cb80_ret"]   = rng.choice([0, 1])
        state["tbl1_ret"]   = 0 if (tc % 5 == 0) else rng.randint(1, 7)
        state["b20340_ret"] = rng.choice([0, 1])
        state["cb78_ret"]   = rng.choice([0, 1])

        # Explicitly sweep tbl2 index 0, 1, 2, 3 across cases:
        t2_mode = tc & 3
        if t2_mode == 0:
            w1 = rng.choice([0x01, 0x03, 0x0B, 0x0F]) & ~0x20
            state["tbl2_b10"], state["tbl2_b11"], state["tbl2_b12"] = 0, 0, 0
        elif t2_mode == 1:
            w1 = rng.choice([0x03, 0x0B, 0x0F]) | 0x20  # exercises (w24>>4)&2 == 2 -> tbl2[2] or if b10&b11 -> tbl2[3]
            state["tbl2_b10"], state["tbl2_b11"], state["tbl2_b12"] = 1, 1, 1
        elif t2_mode == 2:
            w1 = rng.choice([0x21, 0x23, 0x2F])
            state["tbl2_b10"], state["tbl2_b11"], state["tbl2_b12"] = 0, 1, 0
        else:
            w1 = rng.choice([0x01, 0x03, 0x07, 0x0F])
            state["tbl2_b10"], state["tbl2_b11"], state["tbl2_b12"] = 1, 1, 0

        w3 = rng.randint(1, 4)
        w6 = rng.randint(0, 3)

        h.run_both(
            0x02b31460,
            regs={0: this_va, 1: w1, 2: viewmgr_va, 3: w3, 4: scene_va, 5: x5, 6: w6},
            mem_regions=[
                (this_va, 0x100),
                (p18_va, 0x20),
                (draw_items, 0x200),
                (view_va, 0x400),
                (q_arrays, 0x200),
                (q5610_va, 0x20),
                (q5610_arr, 0x80),
            ],
            check_logs=True,
            label=f"02b31460 tc={tc}",
        )
    print(f"  [PASS] 0x02b31460 (gsys::ModelUnit::calc + real unstubbed tbl2[0..3]): {n_cases}/{n_cases} 0-ULP exact")


# ============================================================================
# 8. Test 0x0294fa50 (ResAnimCurve::EvalFloat FULL INLINE — ZERO STUBS!)
#    Tests ALL 3 FindFrame (F32, F16, U8) x ALL 9 float evaluators!
# ============================================================================

def build_anim_frames(h: Harness, rng: random.Random, frames_va: int, ftype: int, n_frames: int):
    if ftype == 0:  # F32
        fvals = sorted(set(round(rng.uniform(-10.0, 50.0), 3) for _ in range(n_frames * 2)))[:n_frames]
        while len(fvals) < n_frames:
            fvals.append((fvals[-1] if fvals else 0.0) + 1.5)
        h.write_both(frames_va, struct.pack(f"<{n_frames}f", *fvals))
        return float(fvals[0]), float(fvals[-1])
    elif ftype == 1:  # s10.5 F16 (int16 * 1/32)
        raw = sorted(rng.sample(range(-200, 1600), n_frames))
        h.write_both(frames_va, struct.pack(f"<{n_frames}h", *raw))
        return float(raw[0]) * 0.03125, float(raw[-1]) * 0.03125
    else:  # U8
        raw = sorted(rng.sample(range(0, 250), n_frames))
        h.write_both(frames_va, bytes(raw))
        return float(raw[0]), float(raw[-1])


def test_0294fa50_full_inline(h: Harness, n_cases: int = 360):
    rng = random.Random(0x0294fa50)
    h.clear_stubs()  # ZERO STUBS! Real s_EvalFloatFunc + s_FindFrameFunc run in Unicorn!

    curve_va  = HEAP_BASE + 0x1000
    cache_va  = HEAP_BASE + 0x1100
    frames_va = HEAP_BASE + 0x1200
    keys_va   = HEAP_BASE + 0x2000

    for tc in range(n_cases):
        h.zero_both(HEAP_BASE + 0x1000, 0x2000)

        # Sweep all 3 curve rows (0=Cubic, 1=Linear, 2=BakedFloat) x 3 key cols (0=F32, 1=S16, 2=S8) x 3 ftypes (0=F32, 1=F16, 2=U8)
        row   = tc % 3
        col   = (tc // 3) % 3
        ftype = (tc // 9) % 3
        pre   = (tc // 27) % 4
        post  = (tc // 108) % 4

        n_frames = rng.randint(2, 16)
        if row == 2:
            # BakedFloat indexes keys directly by (int)frame - (int)start
            start_i = rng.randint(-5, 10)
            dur_i   = rng.randint(4, 30)
            start_f = float(start_i)
            end_f   = float(start_i + dur_i)
            n_keys  = dur_i + 4
        else:
            start_f, end_f = build_anim_frames(h, rng, frames_va, ftype, n_frames)
            n_keys = n_frames

        # Populate keys_va
        if row == 0:  # Cubic (4 coeffs per key)
            if col == 0:
                h.write_both(keys_va, struct.pack(f"<{n_keys*4}f", *[rand_f32(rng, 5.0) for _ in range(n_keys * 4)]))
            elif col == 1:
                h.write_both(keys_va, struct.pack(f"<{n_keys*4}h", *[rng.randint(-30000, 30000) for _ in range(n_keys * 4)]))
            else:
                h.write_both(keys_va, struct.pack(f"<{n_keys*4}b", *[rng.randint(-128, 127) for _ in range(n_keys * 4)]))
        elif row == 1:  # Linear (2 coeffs per key)
            if col == 0:
                h.write_both(keys_va, struct.pack(f"<{n_keys*2}f", *[rand_f32(rng, 5.0) for _ in range(n_keys * 2)]))
            elif col == 1:
                h.write_both(keys_va, struct.pack(f"<{n_keys*2}h", *[rng.randint(-30000, 30000) for _ in range(n_keys * 2)]))
            else:
                h.write_both(keys_va, struct.pack(f"<{n_keys*2}b", *[rng.randint(-128, 127) for _ in range(n_keys * 2)]))
        else:  # BakedFloat (1 val per integer frame + 1 extra)
            if col == 0:
                h.write_both(keys_va, struct.pack(f"<{n_keys}f", *[rand_f32(rng, 5.0) for _ in range(n_keys)]))
            elif col == 1:
                h.write_both(keys_va, struct.pack(f"<{n_keys}h", *[rng.randint(-30000, 30000) for _ in range(n_keys)]))
            else:
                h.write_both(keys_va, struct.pack(f"<{n_keys}b", *[rng.randint(-128, 127) for _ in range(n_keys)]))

        flags = (post << 12) | (pre << 8) | (row << 4) | (col << 2) | ftype
        h.write_u64_both(curve_va + 0x00, frames_va)
        h.write_u64_both(curve_va + 0x08, keys_va)
        h.write_u16_both(curve_va + 0x10, flags)
        h.write_u16_both(curve_va + 0x12, n_frames)
        scale = rand_f32(rng, 3.0)
        off   = rand_f32(rng, 5.0)
        delta = rand_f32(rng, 5.0)
        h.write_both(curve_va + 0x18, struct.pack("<5f", start_f, end_f, scale, off, delta))

        # Seed cache to test both cache HIT and cache MISS (forward, backward, clamp-to-end)
        if tc % 4 == 0:
            # Deliberate cache HIT
            h.write_both(cache_va, struct.pack("<ffi", start_f - 1000.0, end_f + 1000.0, rng.randint(0, n_frames - 1)))
        else:
            # Deliberate cache MISS (stale window)
            h.write_both(cache_va, struct.pack("<ffi", 1e9, 1e9 + 1.0, rng.randint(0, n_frames - 1)))

        # Choose test frame: in-range, before start, after end, exact start, exact end
        mode = tc % 6
        if mode == 0:
            frame = start_f
        elif mode == 1:
            frame = end_f
        elif mode == 2:
            frame = rng.uniform(start_f, end_f)
        elif mode == 3:
            frame = start_f - rng.uniform(0.1, 40.0)
        elif mode == 4:
            frame = end_f + rng.uniform(0.1, 40.0)
        else:
            frame = start_f + (end_f - start_f) * rng.choice([0.001, 0.25, 0.5, 0.75, 0.999])

        h.run_both(
            0x0294fa50,
            regs={0: curve_va, 1: cache_va},
            fregs={0: f32_bits(frame)},
            mem_regions=[(cache_va, 12)],
            check_v0=True,
            expect_zero_c_calls=True,
            label=f"EvalFloat row={row} col={col} ft={ftype} tc={tc}",
        )
    print(f"  [PASS] 0x0294fa50 (ResAnimCurve::EvalFloat FULL INLINE, 0 stubs, 0 guest_calls): {n_cases}/{n_cases} 0-ULP exact")


# ============================================================================
# 9. Test 0x0294fb80 (ResAnimCurve::EvalInt FULL INLINE — ZERO STUBS!)
#    Tests ALL 3 FindFrame (F32, F16, U8) x ALL 8 int/bool evaluators!
# ============================================================================

def test_0294fb80_full_inline(h: Harness, n_cases: int = 360):
    rng = random.Random(0x0294fb80)
    h.clear_stubs()  # ZERO STUBS! Real s_EvalIntFunc + s_FindFrameFunc run in Unicorn!

    curve_va  = HEAP_BASE + 0x1000
    cache_va  = HEAP_BASE + 0x1100
    frames_va = HEAP_BASE + 0x1200
    keys_va   = HEAP_BASE + 0x2000

    for tc in range(n_cases):
        h.zero_both(HEAP_BASE + 0x1000, 0x2000)

        # curve_type in {4=StepInt, 5=BakedInt, 6=StepBool, 7=BakedBool}
        ctype = 4 + (tc % 4)
        col   = (tc // 4) % 3
        ftype = (tc // 12) % 3
        pre   = (tc // 36) % 4
        post  = (tc // 144) % 4

        # Use up to 48 frames so bool bit indices cross the 32-bit word boundary!
        n_frames = rng.randint(2, 48)
        if ctype in (5, 7):  # BakedInt / BakedBool
            start_i = rng.randint(-5, 10)
            dur_i   = rng.randint(4, 48)
            start_f = float(start_i)
            end_f   = float(start_i + dur_i)
            n_keys  = dur_i + 4
        else:
            start_f, end_f = build_anim_frames(h, rng, frames_va, ftype, n_frames)
            n_keys = n_frames

        if ctype in (4, 5):  # StepInt / BakedInt
            if col == 0:
                h.write_both(keys_va, struct.pack(f"<{n_keys}i", *[rng.randint(-1000000, 1000000) for _ in range(n_keys)]))
            elif col == 1:
                h.write_both(keys_va, struct.pack(f"<{n_keys}h", *[rng.randint(-32768, 32767) for _ in range(n_keys)]))
            else:
                h.write_both(keys_va, struct.pack(f"<{n_keys}b", *[rng.randint(-128, 127) for _ in range(n_keys)]))
        else:  # StepBool / BakedBool (bit-packed u32 words)
            n_words = (n_keys + 31) // 32 + 1
            h.write_both(keys_va, struct.pack(f"<{n_words}I", *[rng.getrandbits(32) for _ in range(n_words)]))

        flags = (post << 12) | (pre << 8) | (ctype << 4) | (col << 2) | ftype
        h.write_u64_both(curve_va + 0x00, frames_va)
        h.write_u64_both(curve_va + 0x08, keys_va)
        h.write_u16_both(curve_va + 0x10, flags)
        h.write_u16_both(curve_va + 0x12, n_frames)
        h.write_f32_both(curve_va + 0x18, start_f)
        h.write_f32_both(curve_va + 0x1c, end_f)
        h.write_u32_both(curve_va + 0x24, rng.randint(-500, 500) & 0xFFFFFFFF)
        h.write_u32_both(curve_va + 0x28, rng.randint(-100, 100) & 0xFFFFFFFF)

        if tc % 4 == 0:
            h.write_both(cache_va, struct.pack("<ffi", start_f - 1000.0, end_f + 1000.0, rng.randint(0, n_frames - 1)))
        else:
            h.write_both(cache_va, struct.pack("<ffi", 1e9, 1e9 + 1.0, rng.randint(0, n_frames - 1)))

        mode = tc % 6
        if mode == 0:
            frame = start_f
        elif mode == 1:
            frame = end_f
        elif mode == 2:
            frame = rng.uniform(start_f, end_f)
        elif mode == 3:
            frame = start_f - rng.uniform(0.1, 40.0)
        elif mode == 4:
            frame = end_f + rng.uniform(0.1, 40.0)
        else:
            frame = start_f + (end_f - start_f) * rng.choice([0.001, 0.25, 0.5, 0.75, 0.999])

        h.run_both(
            0x0294fb80,
            regs={0: curve_va, 1: cache_va},
            fregs={0: f32_bits(frame)},
            mem_regions=[(cache_va, 12)],
            check_x0=True,
            expect_zero_c_calls=True,
            label=f"EvalInt ctype={ctype} col={col} ft={ftype} tc={tc}",
        )
    print(f"  [PASS] 0x0294fb80 (ResAnimCurve::EvalInt FULL INLINE, 0 stubs, 0 guest_calls): {n_cases}/{n_cases} bit-exact")


def test_tbl2_batch_flush_gt32(h: Harness):
    """Wave L: Verify per-ModelUnit 32-item stack batching mid-loop flush + tail flush
    matches Unicorn 0-ULP bit-for-bit across n_shapes = 31, 32, 33, 40, 65."""
    for fn_addr, idx in [(0x02b30310, 0), (0x02b30fc0, 3)]:
        rng = random.Random(fn_addr ^ 0x5741564C)
        h.clear_stubs()

        vt218_stub = STUB_BASE + 0x340
        vt18_stub  = STUB_BASE + 0x350
        vt60_stub  = STUB_BASE + 0x360

        def mk_218(is_uc):
            def fn(obj):
                x0 = obj.reg_read(UC_ARM64_REG_X0) if is_uc else int(obj.x[0])
                (h.uc_log if is_uc else h.c_log).append(("vt218", x0))
                if is_uc: obj.reg_write(UC_ARM64_REG_X0, 2)
                else:     obj.x[0] = 2
            return fn

        def mk_18(is_uc):
            def fn(obj):
                x0 = obj.reg_read(UC_ARM64_REG_X0) if is_uc else int(obj.x[0])
                (h.uc_log if is_uc else h.c_log).append(("vt18", x0))
                ret = (x0 >> 6) & 3
                if is_uc: obj.reg_write(UC_ARM64_REG_X0, ret)
                else:     obj.x[0] = ret
            return fn

        def mk_60(is_uc):
            def fn(obj):
                if is_uc:
                    obj.reg_write(UC_ARM64_REG_X0, 1)
                else:
                    obj.x[0] = 1
            return fn

        def mk_2b34f80(is_uc):
            def fn(obj):
                if is_uc:
                    a3 = obj.reg_read(UC_ARM64_REG_X3)
                    mv = struct.unpack("<I", bytes(obj.mem_read(a3, 4)))[0]
                    obj.reg_write(UC_ARM64_REG_X0, mv)
                else:
                    a3 = int(obj.x[3])
                    mv = struct.unpack("<I", h.read_c(a3, 4))[0]
                    obj.x[0] = mv
            return fn

        h.register_stub(vt218_stub, mk_218(True), mk_218(False), is_main_fn=False)
        h.register_stub(vt18_stub,  mk_18(True),  mk_18(False),  is_main_fn=False)
        h.register_stub(vt60_stub,  mk_60(True),  mk_60(False),  is_main_fn=False)
        h.register_stub(0x02b34f80, mk_2b34f80(True), mk_2b34f80(False), is_main_fn=True)

        base       = HEAP_BASE + 0x20000
        this_va    = base + 0x0000
        this_vt    = base + 0x0100
        shapes_arr = base + 0x0400  # up to 70 x 8 = 0x230
        shapes_buf = base + 0x0700  # up to 70 x 0x40 = 0x1180
        shape_vt   = base + 0x1900
        flags_arr  = base + 0x1A00  # 150 x 0xc = 0x708
        vslot_tbl  = base + 0x2200
        m50_arr    = base + 0x2400  # 70 x 0xc = 0x348
        draw_items = base + 0x2800  # 70 x 0x48 = 0x13b0
        entries_va = base + 0x4000
        views_buf  = base + 0x4200  # 2 views x 0x400
        q_arrays   = base + 0x5000  # 2 views x 7 queues x 0x280 = 0x2300
        scene_va   = base + 0x8000  # needs +0x5618

        for n_shapes in [31, 32, 33, 40, 65]:
            h.zero_both(base, 0xE000)
            h.write_u64_both(this_vt + 0x218, vt218_stub)
            h.write_u64_both(shape_vt + 0x18, vt18_stub)
            h.write_u64_both(shape_vt + 0x60, vt60_stub)
            h.write_u64_both(this_va + 0x00, this_vt)
            h.write_u64_both(this_va + 0x08, shapes_arr)
            h.write_u64_both(this_va + 0x40, flags_arr)
            h.write_u64_both(this_va + 0x48, vslot_tbl)
            h.write_u64_both(this_va + 0x50, m50_arr)
            h.write_u8_both(this_va + 0xaf, 1)
            h.write_u16_both(this_va + 0xb6, n_shapes)
            h.write_u64_both(scene_va + 0x5618, 0xCAFE0000 | n_shapes)

            for si in range(n_shapes):
                sh = shapes_buf + si * 0x40
                h.write_u64_both(shapes_arr + si * 8, sh)
                h.write_u64_both(sh + 0x00, shape_vt)
                h.write_u32_both(sh + 0x10, 0x1000 + si)
                h.write_u16_both(sh + 0x14, si)
                h.write_u16_both(sh + 0x16, si)
                h.write_u8_both(sh + 0x18, si & 0xFF)
                h.write_u32_both(m50_arr + si * 0xc, 0x400000 if (si & 1) else 0)

            for fi in range(n_shapes * 2 + 2):
                fe = flags_arr + fi * 0xc
                # Hit ALL queues heavily (Pass A, B1[0], B1[1], B2[0], B2[1], B3[0], B3[1])
                f0 = 0x0D if (fi % 5 != 4) else (0x0A if (fi & 1) else 0x02)
                h.write_u16_both(fe + 0, f0)
                h.write_u8_both(fe + 4, 0x21)
                h.write_u32_both(fe + 8, 0x0F0F0000 | fi)

            vw  = views_buf
            ent = entries_va
            h.write_u16_both(vw + 0, 0)
            q_offs = [0x288, 0x208, 0x248, 0x2c8, 0x308, 0x350, 0x390]
            for qi, qoff in enumerate(q_offs):
                h.write_u64_both(vw + qoff, q_arrays + qi * 0x280)
                h.write_u32_both(vw + qoff + 0x0c, 2)  # non-zero initial slot offset
            h.write_u64_both(vslot_tbl, draw_items)
            h.write_f32_both(ent + 0x00, 12.5)
            h.write_u8_both(ent + 0x08, 0xFF)
            h.write_u32_both(ent + 0x0c, 0x0A)  # bit_af(2) | 8
            h.write_u32_both(ent + 0x14, 0x11000000)
            h.write_u32_both(ent + 0x18, 3)
            h.write_u32_both(ent + 0x1c, 0xFFFFFFFF)
            h.write_u64_both(ent + 0x20, vw)
            h.write_u8_both(ent + 0x28, 1)
            h.write_u64_both(entries_va + 0x30 + 0x20, 0)

            h.run_both(
                fn_addr,
                regs={0: this_va, 1: entries_va, 2: scene_va, 3: 1},
                mem_regions=[(draw_items, 0x1400), (views_buf, 0x400), (q_arrays, 0x1200)],
                check_logs=True,
                label=f"tbl2[{idx}] batch_gt32 n_shapes={n_shapes}",
            )
    print("  [PASS] Wave L tbl2 batch-flush (>32 shapes: 31,32,33,40,65 across tbl2[0]/tbl2[3]): 10/10 0-ULP exact")


def test_wave_q6_g3_subshape_cull(tmpdir: Path) -> int:
    """Wave Q6 G3: Non-standalone hle_tbl2_unified distant multi-subshape fruit/blossom/twig culling.
    Verifies static ModelUnitNW:
      - Shadow pass (Pass A): sr < 3.5f at nz >= 35.0f clears DepthShadow bits 0x2F (preserving ZPrePass bit 4 = 0x10!),
        while sr >= 3.5f, nz < 35.0f, sr >= 5.5f trunks/canopies, and skinned actors (this+0x10 != 0) are untouched.
      - Main pass (Pass B1/B2): sr < 2.5f at nz >= 52.0f culls sub-3px sub-shapes,
        while sr >= 2.5f, nz < 52.0f, sr >= 5.5f trunks/canopies, and skinned actors are untouched.
    """
    t12_wrap = f"""
#include "rt.h"
#undef ACNH_HOT
#define ACNH_HOT
#include "{ROOT / 'runtime' / 'hle' / 'game_hot_hle_t12_mdl.c'}"
"""
    q6_harness = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"
#include "game_hot_hle_t12_mdl.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;
volatile uint32_t g_audren_active = 0u;

static int      g_mock_shd_en     = 1;
static uint32_t g_mock_pgov       = 3u;
static int      g_mock_cam_cut    = 0;
static int      g_mock_dense      = 0;
static uint32_t g_mock_epoch      = 1u;
static int      g_mock_shd_off    = 0;
static float    g_mock_cam_dist   = -1.0f;

void mock_q6_set_flags(int shd_en, uint32_t pgov, int cam_cut) {
    g_mock_shd_en  = shd_en;
    g_mock_pgov    = pgov;
    g_mock_cam_cut = cam_cut;
}

void mock_q17_set_flags(int dense, uint32_t epoch, int shd_off) {
    g_mock_dense   = dense;
    g_mock_epoch   = epoch;
    g_mock_shd_off = shd_off;
}

void mock_set_cam_dist(float d) {
    g_mock_cam_dist = d;
}

bool acnh_perf_shadow_preeval_will_skip(void) { return false; }
bool acnh_perf_is_shadow_skipped(void) { return false; }
bool acnh_perf_shadow_small_caster_enabled(void) { return g_mock_shd_en != 0; }
bool acnh_perf_should_cull_shadow_texel(float spr, float casc_width, float map_res, uint32_t cascade_idx) {
    (void)spr; (void)casc_width; (void)map_res; (void)cascade_idx;
    return false;
}
void acnh_perf_note_shadow_l1_texel_culled(void) {}
uint32_t acnh_perf_cpu_gov_level(void) { return g_mock_pgov; }
uint32_t acnh_perf_prop_gov_level(void) { return g_mock_pgov; }
bool acnh_perf_dense_island_active(void) { return g_mock_dense != 0; }
bool acnh_perf_is_cam_cut_cooldown(void) { return g_mock_cam_cut != 0; }
uint32_t acnh_perf_get_scene_epoch(void) { return g_mock_epoch; }
bool acnh_perf_depth_shadow_clean_off_active(void) { return g_mock_shd_off != 0; }
float acnh_perf_get_cam_dist(void) { return g_mock_cam_dist; }

void rt_dispatch(Cpu *c) {
    // Only shape vtbl+0x18 (mdl_shape_get_18) is reached when using fn218=0x02adaa40 fast path.
    c->x[0] = 1ull;
}

void hle_override(uint64_t guest_addr, void (*fn)(Cpu *), const char *name) {
    (void)guest_addr; (void)fn; (void)name;
}
uint64_t ldx32(Cpu *c, uint64_t addr) {
    uint32_t v = 0u;
    memcpy(&v, c->mem + (uint32_t)addr, 4u);
    return (uint64_t)v;
}
uint32_t stx32(Cpu *c, uint64_t addr, uint64_t val) {
    uint32_t v = (uint32_t)val;
    memcpy(c->mem + (uint32_t)addr, &v, 4u);
    return 0u;
}

int test_invoke_tbl2_0(Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t12_mdl_entries(&n);
    for (uint32_t i = 0; i < n; i++) {
        if (e[i].guest_pc == 0x02b30310u) {
            g_guest_base = c->mem;
            e[i].fn(c);
            return 1;
        }
    }
    return 0;
}
"""
    wc = tmpdir / "t12_q6_g3_wrap.c"
    wc.write_text(t12_wrap)
    hc = tmpdir / "harness_q6_g3.c"
    hc.write_text(q6_harness)
    so = tmpdir / "libt12_mdl_q6_g3.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(wc), str(hc),
        "-lm", "-o", str(so),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"Q6 G3 host compile failed:\n{res.stdout}\n{res.stderr}")
    qlib = ctypes.CDLL(str(so))
    qlib.mock_q6_set_flags.argtypes = [ctypes.c_int, ctypes.c_uint32, ctypes.c_int]
    qlib.mock_q17_set_flags.argtypes = [ctypes.c_int, ctypes.c_uint32, ctypes.c_int]
    qlib.mock_set_cam_dist.argtypes = [ctypes.c_float]
    qlib.test_invoke_tbl2_0.argtypes = [ctypes.POINTER(Cpu)]
    qlib.test_invoke_tbl2_0.restype = ctypes.c_int

    mem = (ctypes.c_uint8 * ARENA_SIZE)()
    mem_ptr = ctypes.addressof(mem)

    def wr8(va, v):  mem[va] = v & 0xFF
    def wr16(va, v): struct.pack_into("<H", mem, va, v & 0xFFFF)
    def wr32(va, v): struct.pack_into("<I", mem, va, v & 0xFFFFFFFF)
    def wr64(va, v): struct.pack_into("<Q", mem, va, v & 0xFFFFFFFFFFFFFFFF)
    def wrf32(va, v): struct.pack_into("<f", mem, va, v)
    def rd32(va): return struct.unpack_from("<I", mem, va)[0]

    base       = HEAP_BASE + 0x20000
    this_va    = base + 0x0000
    this_vt    = base + 0x4400
    shapes_arr = base + 0x0400
    shapes_buf = base + 0x0600
    shape_vt   = base + 0x0800
    flags_arr  = base + 0x0900
    vslot_tbl  = base + 0x0B00
    m50_arr    = base + 0x0C00
    draw_items = base + 0x0E00
    entries_va = base + 0x1400
    view_va    = base + 0x1600
    frust_va   = base + 0x1C00
    q_arrays   = base + 0x2000
    sph_va     = base + 0x3000
    nw_arr     = base + 0x3100  # 4 x 0x70
    sub_sphs   = base + 0x3400  # 4 x 0x20
    scene_va   = base + 0x4000

    def run_case(nz: float, sub_radii: list[float], model_r: float = 8.5,
                 skinned: bool = False, shd_en: int = 1, pgov: int = 3, cam_cut: int = 0,
                 dense: int = 0, epoch: int = 1, shd_off: int = 0,
                 res_name: str | None = None, e08_val: int = 0x3F,
                 return_b1_masks: bool = False):
        ctypes.memset(mem_ptr + base, 0, 0x6000)
        qlib.mock_q6_set_flags(shd_en, pgov, cam_cut)
        qlib.mock_q17_set_flags(dense, epoch, shd_off)

        n_sh = len(sub_radii)
        wr64(this_vt + 0x218, 0x02adaa40)  # fn218_fast = 1 (ModelUnitNW!)
        wr64(shape_vt + 0x18, STUB_BASE + 0x100)
        wr64(this_va + 0x00, this_vt)
        wr64(this_va + 0x08, shapes_arr)
        wr64(this_va + 0x10, (base + 0x5000) if skinned else 0)
        wr64(this_va + 0x38, sph_va)
        wr64(this_va + 0x40, flags_arr)
        wr64(this_va + 0x48, vslot_tbl)
        wr64(this_va + 0x50, m50_arr)
        wr8(this_va + 0xaf, 0)
        wr16(this_va + 0xb6, n_sh)
        wr8(this_va + 0xf0, 1)  # w0_218_fast = 1 -> flag_idx = shape_16 * 1 + 0
        wr64(this_va + 0x118, nw_arr)
        if res_name is not None:
            res_mdl_va = base + 0x5200
            p_name_va  = base + 0x5300
            wr64(this_va + 0xd8, res_mdl_va)
            wr64(res_mdl_va + 0x08, p_name_va)
            nb = res_name.encode("ascii")
            wr16(p_name_va, len(nb))
            for bi, ch in enumerate(nb):
                wr8(p_name_va + 2 + bi, ch)

        # Whole-model sphere (e.g. tree canopy+trunk r=8.5 >= 5.5 -> whole model NEVER culled!)
        wrf32(sph_va + 0, 0.0); wrf32(sph_va + 4, 0.0); wrf32(sph_va + 8, -nz); wrf32(sph_va + 12, model_r)

        # Frustum at view+0x18 (identity view, z=-nz -> dist_at_sq = (nz - 25)^2)
        wr64(view_va + 0x18, frust_va)
        wrf32(frust_va + 0x00, 1.0); wrf32(frust_va + 0x14, 1.0); wrf32(frust_va + 0x28, 1.0)

        # View slot 0: draw_items ptr at +0, camera-space sphere z = -nz at +0x50
        wr64(vslot_tbl + 0x00, draw_items)
        wrf32(vslot_tbl + 0x50, -nz)

        # View queues
        wr16(view_va + 0, 0)  # view_idx == 0
        q_offs = [0x288, 0x208, 0x248, 0x2c8, 0x308, 0x350, 0x390]
        for qi, qoff in enumerate(q_offs):
            wr64(view_va + qoff, q_arrays + qi * 0x100)
            wr32(view_va + qoff + 0x0c, 0)

        for si, sr in enumerate(sub_radii):
            sh = shapes_buf + si * 0x40
            wr64(shapes_arr + si * 8, sh)
            wr64(sh + 0x00, shape_vt)
            wr32(sh + 0x10, 0x100 + si)
            wr16(sh + 0x14, si)
            wr16(sh + 0x16, si)
            wr8(sh + 0x18, 0x20 + si)
            # Flag entry: f0 = 0x0D (B1 + B2, q_idx=0), b4 = 0x3F (C0..C3 + ZPrePass bit4 + Shadow bit5)
            fe = flags_arr + si * 0x0c
            wr16(fe + 0, 0x0D)
            wr8(fe + 4, 0x3F)
            wr32(fe + 8, 0x0F0F0000 | si)
            # Sub-shape NW bounding sphere at nw_arr + si*0x70 -> +0x38 -> ssph+0x10
            sobj = nw_arr + si * 0x70
            ssph = sub_sphs + si * 0x20
            wr64(sobj + 0x38, ssph)
            wrf32(ssph + 0x00, 0.0); wrf32(ssph + 0x04, 0.0); wrf32(ssph + 0x08, -nz)
            wrf32(ssph + 0x10, sr)

        # ViewEntry[0] + terminator
        wrf32(entries_va + 0x00, nz)
        wr8(entries_va + 0x08, e08_val)  # cascades 0..3 + ZPrePass bit4 + Shadow bit5
        wr32(entries_va + 0x0c, 0x09)  # bit_af(1) | 8
        wr32(entries_va + 0x14, 0x01000000)
        wr32(entries_va + 0x18, 1)
        wr32(entries_va + 0x1c, 0xFFFFFFFF)
        wr64(entries_va + 0x20, view_va)
        wr8(entries_va + 0x28, 1)
        wr64(entries_va + 0x30 + 0x20, 0)

        c = Cpu()
        c.mem = mem_ptr
        c.sp = STACK_BASE + STACK_SIZE - 0x200
        c.x[0] = this_va; c.x[1] = entries_va; c.x[2] = scene_va; c.x[3] = 0
        assert qlib.test_invoke_tbl2_0(ctypes.byref(c)) == 1

        # Read Pass A (queue 0 = view+0x288) item masks & Pass B1 (queue 1 = view+0x208) item count
        pa_cnt = rd32(view_va + 0x288 + 0x0c)
        pa_masks = []
        for idx in range(pa_cnt):
            item_va = rd32(q_arrays + 0 * 0x100 + idx * 8)
            pa_masks.append(rd32(item_va + 0x08))
        b1_cnt = rd32(view_va + 0x208 + 0x0c)
        b2_cnt = rd32(view_va + 0x350 + 0x0c)
        if return_b1_masks:
            b1_masks = []
            for idx in range(b1_cnt):
                item_va = rd32(q_arrays + 1 * 0x100 + idx * 8)
                b1_masks.append(rd32(item_va + 0x08))
            return pa_masks, b1_cnt, b2_cnt, b1_masks
        return pa_masks, b1_cnt, b2_cnt

    checks = 0
    # 1) Wave Q9 Cut R1-D3: Foreground tree at nz=36u (dist_at=11u <= 18u shield) keeps Main B1+B2 intact (3/3),
    #    while shadow pass (>=28u, <5.4f) trims canopy(3.6) & fruit(2.2) -> [0x3F, 0x10, 0x10]!
    pa, b1, b2 = run_case(nz=36.0, sub_radii=[6.0, 3.6, 2.2])
    assert pa == [0x3F, 0x10, 0x10], f"nz=36 Pass A expected [0x3F, 0x10, 0x10], got {[hex(x) for x in pa]}"
    assert b1 == 3 and b2 == 3, f"nz=36 (dist_at=11u <= 18u foreground shield) Main Pass expected 3/3, got {b1}/{b2}"
    # Beyond 18u foreground shield (nz=44u -> dist_at=19u > 18u): Main B1 (<3.8f @ >=32u) & B2 (<5.5f @ >=28u) trim!
    # Wave Q9: when ZPrePass is also cut, pass_a drops trimmed sub-shapes entirely -> pa44=[0x3F], b1=1, b2=1!
    pa44, b1_44, b2_44 = run_case(nz=44.0, sub_radii=[6.0, 3.6, 2.2])
    assert pa44 in ([0x3F], [0x3F, 0x10, 0x10]) and b1_44 == 1 and b2_44 == 1, f"nz=44 Main Pass mismatch: {pa44}, {b1_44}/{b2_44}"
    checks += 2

    # 2) Close tree at nz=11u (< 12u): fruit sr=2.2 keeps FULL shadow 0x3F & Main B1+B2!
    pa, b1, b2 = run_case(nz=11.0, sub_radii=[6.0, 2.2])
    assert pa == [0x3F, 0x3F] and b1 == 2 and b2 == 2, f"nz=11 close tree must keep all sub-shapes: {pa}, {b1}/{b2}"
    checks += 2

    # 3) Distant tree at nz=53u (dist_at=28u > 18u): trunk sr=6.0, large branch sr=5.5, medium sr=2.6, blossom sr=2.0
    #    Shadow pass (>=28u, <5.4f) & ZPrePass/Main pass trim medium(2.6) & blossom(2.0) -> [0x3F, 0x3F], b1=2, b2=2!
    pa, b1, b2 = run_case(nz=53.0, sub_radii=[6.0, 5.5, 2.6, 2.0])
    assert pa in ([0x3F, 0x3F], [0x3F, 0x3F, 0x10, 0x10]), f"nz=53 Pass A mismatch: {[hex(x) for x in pa]}"
    assert b1 == 2 and b2 == 2, f"nz=53 Main Pass expected 2/2, got {b1}/{b2}"
    checks += 2

    # 4) Main pass boundary: nz=25u (dist_at=0u <= 5u Player look_at shield) keeps full shadow [0x3F, 0x3F] & Main B1=2;
    #    nz=31u (dist_at=6u > 5u shadow shield, <= 18u Main shield) trims shadow sr=2.0 -> [0x3F, 0x10] while Main B1 keeps 2!
    pa, b1, b2 = run_case(nz=25.0, sub_radii=[6.0, 2.0])
    assert pa == [0x3F, 0x3F] and b1 == 2, f"nz=25 Player look_at shield mismatch: pa={[hex(x) for x in pa]} b1={b1}"
    pa31, b1_31, b2_31 = run_case(nz=31.0, sub_radii=[6.0, 2.0])
    assert pa31 == [0x3F, 0x10] and b1_31 == 2, f"nz=31 boundary mismatch: pa={[hex(x) for x in pa31]} b1={b1_31}"
    checks += 2

    # 5) Skinned actor shield (this+0x10 != 0) at nz=60u with tiny sub-shape sr=1.5: NEVER culled in Shadow or Main!
    pa, b1, b2 = run_case(nz=60.0, sub_radii=[6.0, 1.5], skinned=True)
    assert pa == [0x3F, 0x3F] and b1 == 2 and b2 == 2, f"Skinned actor must NEVER cull: pa={pa}, b1={b1}"
    checks += 2

    # 6) Cam-cut cooldown or interior (shd_en=0, pgov=0) disables G3 completely!
    pa, b1, b2 = run_case(nz=60.0, sub_radii=[6.0, 1.5], shd_en=0, pgov=0)
    assert pa == [0x3F, 0x3F] and b1 == 2 and b2 == 2, f"Interior/disabled must NOT cull: pa={pa}, b1={b1}"
    pa2, b1_2, b2_2 = run_case(nz=60.0, sub_radii=[6.0, 1.5], shd_en=1, pgov=3, cam_cut=1)
    assert b1_2 == 2 and b2_2 == 2, f"cam_cut must disable main-pass G3 cull, got {b1_2}/{b2_2}"
    checks += 2

    # 7) Wave Q17: Clean DepthShadow OFF (Pass A strips ONLY 0x2F, preserves ZPrePass 0x10 & Main Color!)
    pa_off, b1_off, b2_off = run_case(nz=11.0, sub_radii=[6.0, 2.2], dense=1, shd_off=1, e08_val=0x2F)
    assert pa_off == [] and b1_off == 2 and b2_off == 2, f"Clean DepthShadow OFF (0x2F) failed: pa={pa_off} b1={b1_off}"
    pa_zp, b1_zp, b2_zp = run_case(nz=11.0, sub_radii=[6.0, 2.2], dense=1, shd_off=1, e08_val=0x3F)
    assert pa_zp == [0x10, 0x10] and b1_zp == 2 and b2_zp == 2, f"Clean DepthShadow OFF (0x3F) must keep ZPrePass 0x10: pa={pa_zp}"
    checks += 2

    # 8) Wave Q17: Parallel Sky-Only PlanarRefl bit-27 strip + 256-entry res_mdl cache & invalidation!
    #    - Static & instanced non-sky mr < 100 -> bit 0x08000000 stripped!
    #    - Sky/ParkVR OR mr >= 100 -> bit 0x08000000 preserved!
    #    - Same res_mdl/p_name overwritten to SkyDome (and bumped epoch) -> cache invalidates cleanly!
    _, _, _, b1m_prop = run_case(nz=11.0, sub_radii=[6.0], model_r=8.5, dense=1, epoch=1,
                                 res_name="FtrChair_00", return_b1_masks=True)
    assert (b1m_prop[0] & 0x08000000) == 0, f"Static non-sky must strip bit 27: {hex(b1m_prop[0])}"
    _, _, _, b1m_inst = run_case(nz=11.0, sub_radii=[6.0], model_r=8.5, skinned=True, dense=1, epoch=1,
                                 res_name="TreeBroad_01", return_b1_masks=True)
    assert (b1m_inst[0] & 0x08000000) == 0, f"Instanced non-sky must strip bit 27: {hex(b1m_inst[0])}"
    _, _, _, b1m_sky = run_case(nz=11.0, sub_radii=[6.0], model_r=8.5, dense=1, epoch=1,
                                res_name="ParkVR_m", return_b1_masks=True)
    assert (b1m_sky[0] & 0x08000000) != 0, f"ParkVR sky dome must keep bit 27: {hex(b1m_sky[0])}"
    _, _, _, b1m_big = run_case(nz=11.0, sub_radii=[6.0], model_r=120.0, dense=1, epoch=2,
                                res_name="HorizonDome", return_b1_masks=True)
    assert (b1m_big[0] & 0x08000000) != 0, f"mr >= 100 sky dome must keep bit 27: {hex(b1m_big[0])}"
    checks += 4

    # 9) Wave T Fix 3: Shield ground drops (UnitIcon*) & hand-held tools (Tool*) from distance culling!
    #    At nz=75u (live_cd=25u -> dist_at=50u > 45u, sp_d2=2500 > 2025) with small model_r=2.0:
    #      - Generic static small prop ("FtrChair_00") IS culled (pa=[], b1=0, b2=0).
    #      - Any ResModel name containing "UnitIcon" or "Tool" is classified as is_actor=1
    #        and NEVER culled in Pass A (shadow) or Pass B (main color/decal/xlu), on both
    #        cache miss and cache hit!
    qlib.mock_set_cam_dist(25.0)
    pa_ftr, b1_ftr, b2_ftr = run_case(nz=75.0, sub_radii=[2.0], model_r=2.0, dense=1, pgov=3,
                                      epoch=10, res_name="FtrChair_00")
    assert pa_ftr == [] and b1_ftr == 0 and b2_ftr == 0, (
        f"Distant small static prop FtrChair_00 should cull: pa={pa_ftr} b1={b1_ftr} b2={b2_ftr}"
    )
    checks += 1
    shielded_names = [
        "UnitIconBranch",
        "UnitIconFruitApple",
        "UnitIconShell",
        "UnitIconMessageBottle",
        "ToolNet",
        "ToolShovel",
        "ToolWateringCan",
        "ToolMap",
        "ItemUnitIconDIY",
        "PlToolFishingrod",
    ]
    for si_n, sname in enumerate(shielded_names):
        ep = 20 + si_n
        # Cache miss
        pa_s, b1_s, b2_s = run_case(nz=75.0, sub_radii=[2.0], model_r=2.0, dense=1, pgov=3,
                                    epoch=ep, res_name=sname)
        assert pa_s == [0x3F] and b1_s == 1 and b2_s == 1, (
            f"Wave T Fix 3 FAILED (miss) for {sname}: pa={[hex(x) for x in pa_s]} b1={b1_s} b2={b2_s}"
        )
        # Cache hit (same res_mdl, p_name, epoch, name_head)
        pa_h, b1_h, b2_h = run_case(nz=75.0, sub_radii=[2.0], model_r=2.0, dense=1, pgov=3,
                                    epoch=ep, res_name=sname)
        assert pa_h == [0x3F] and b1_h == 1 and b2_h == 1, (
            f"Wave T Fix 3 FAILED (cache hit) for {sname}: pa={[hex(x) for x in pa_h]} b1={b1_h} b2={b2_h}"
        )
        checks += 2
    qlib.mock_set_cam_dist(-1.0)

    print(f"  [PASS] Wave Q6 G3 + Wave Q17 + Wave T Fix 3 (UnitIcon*/Tool* shield): {checks}/{checks} PASSED")
    return checks


def main():
    if len(sys.argv) > 1:
        main_nso = Path(sys.argv[1])
    elif DEFAULT_MAIN_NSO.exists():
        main_nso = DEFAULT_MAIN_NSO
    else:
        main_nso = FALLBACK_MAIN_NSO
    if not main_nso.exists():
        print(f"ERROR: main NSO not found at {main_nso}")
        sys.exit(1)

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        n_t12 = lib.test_t12_count()
        pcs = [lib.test_t12_pc(i) for i in range(n_t12)]
        print(f"Compiled game_hot_hle_t12_mdl.c ({n_t12} HLE entries): {[hex(p) for p in pcs]}")
        h = Harness(main_nso, lib)

        test_02ad78f0(h, 120)
        test_02ab7f90(h, 100)
        test_tbl2_one(h, 0x02b30310, 0, 100)
        test_tbl2_one(h, 0x02b30720, 1, 100)
        test_tbl2_one(h, 0x02b30b60, 2, 100)
        test_tbl2_one(h, 0x02b30fc0, 3, 100)
        test_tbl2_batch_flush_gt32(h)
        test_02b31460(h, 128)
        test_0294fa50_full_inline(h, 360)
        test_0294fb80_full_inline(h, 360)
        q6_checks = test_wave_q6_g3_subshape_cull(Path(td))

    total = 120 + 100 + 400 + 10 + 128 + 360 + 360 + q6_checks
    print(f"\nALL 10 WAVE-17 + WAVE-L + WAVE-Q6 TARGETS PASSED {total}/{total} TESTS!")


if __name__ == "__main__":
    main()
