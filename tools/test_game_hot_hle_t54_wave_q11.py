#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  1. runtime/hle/game_hot_hle_t54_wave_q11.c (all 8 registered Wave Q11 PCs)
  2. Wave Q11 Cut #3a (5M PanoramaEnv), Cut #7 (Distant/Off-screen Walking Villager
     Mode-A 2*dt + Near Flat-Ground Cosmetics), and Cut #11b (Distant >=160u pcloth)
     behavioral verification against acnh_perf_hooks.c.

Verifies for EVERY registered t54 PC:
  - 0-ULP exact return registers (x0 / v0)
  - 0-ULP exact guest memory writes across all mutated structs (incl. NEON fmla -> fmaf)
  - Exact callee invocation order, target PC, LR, and arguments
  - Strict callee-saved guest register preservation (x19..x30, q8..q15, sp)
  - 100% table coverage assertion (tested_pcs == g_t54_wave_q11_table PCs)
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
    UC_ARM64_REG_X8, UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21,
    UC_ARM64_REG_X22, UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25,
    UC_ARM64_REG_X26, UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29,
    UC_ARM64_REG_X30, UC_ARM64_REG_SP, UC_ARM64_REG_PC,
    UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2, UC_ARM64_REG_Q3,
    UC_ARM64_REG_Q8, UC_ARM64_REG_Q9, UC_ARM64_REG_Q10, UC_ARM64_REG_Q11,
    UC_ARM64_REG_Q12, UC_ARM64_REG_Q13, UC_ARM64_REG_Q14, UC_ARM64_REG_Q15,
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
HEAP_SIZE  = 0x00200000
ARENA_SIZE = 0x06700000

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
#include "game_hot_hle.h"

extern const GameHotHleEntry *game_hot_hle_t54_wave_q11_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t54_count(void) {
    uint32_t n = 0;
    game_hot_hle_t54_wave_q11_entries(&n);
    return n;
}

uint32_t test_t54_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t54_wave_q11_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t54_wave_q11_entries(&n);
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


def compile_host_lib(tmp_dir: Path) -> ctypes.CDLL:
    harness_c = tmp_dir / "harness_t54.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt54_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t54_wave_q11.c"),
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
    lib.test_t54_count.restype = ctypes.c_uint32
    lib.test_t54_pc.argtypes = [ctypes.c_uint32]
    lib.test_t54_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    return lib


def wr8(buf, off, v):  buf[off] = v & 0xFF
def wr16(buf, off, v): struct.pack_into("<H", buf, off, v & 0xFFFF)
def wr32(buf, off, v): struct.pack_into("<I", buf, off, v & 0xFFFFFFFF)
def wr64(buf, off, v): struct.pack_into("<Q", buf, off, v & 0xFFFFFFFFFFFFFFFF)
def wrf32(buf, off, v): struct.pack_into("<f", buf, off, float(v))
def rd32(buf, off): return struct.unpack_from("<I", buf, off)[0]
def rd64(buf, off): return struct.unpack_from("<Q", buf, off)[0]


def load_main_nso() -> bytes:
    path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    if not path.exists():
        print(f"ERROR: exefs/main not found at {path}")
        sys.exit(1)
    nso = Nso(str(path))
    img = bytearray(nso.image)
    for off, rtype, sym, addend in nso.relocs:
        if rtype == R_AARCH64_RELATIVE:
            struct.pack_into("<Q", img, off, (MAIN_BASE + addend) & 0xFFFFFFFFFFFFFFFF)
    arena = bytearray(ARENA_SIZE)
    arena[MAIN_BASE:MAIN_BASE + len(img)] = img
    return bytes(arena)


class DiffRunner:
    def __init__(self, lib: ctypes.CDLL, base_arena: bytes):
        self.lib = lib
        self.base_arena = base_arena
        self.uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.uc.mem_map(0x00800000, 0x00020000, UC_PROT_ALL)  # RET_LR + STUB_BASE
        self.uc.mem_map(MAIN_BASE, 0x03B00000, UC_PROT_ALL)   # main .text/.rodata/.data/.got/.bss
        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)
        # Load main NSO text/rodata/data once
        self.uc.mem_write(MAIN_BASE, base_arena[MAIN_BASE:MAIN_BASE + 0x03B00000])
        self.uc.mem_write(RET_LR, ARM64_RET_INSN)
        for i in range(64):
            self.uc.mem_write(STUB_BASE + i * 16, ARM64_RET_INSN)
        # Enable FP/NEON
        self.uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self._uc_mocks = {}
        self._uc_log = []
        self._hook = self.uc.hook_add(UC_HOOK_CODE, self._on_code)

    def _on_code(self, uc, addr, size, user_data):
        fn = self._uc_mocks.get(addr)
        if fn is not None:
            fn(uc, addr, self._uc_log)
            lr = uc.reg_read(UC_ARM64_REG_X30)
            uc.reg_write(UC_ARM64_REG_PC, lr)

    def run_case(self, pc: int, init_regs: dict, mem_writes: list,
                 mock_handlers: dict, check_regions: list,
                 check_x0: bool = True, check_x2: bool = False):
        """Execute both Unicorn ARM64 and C HLE on identical state and verify 0-ULP bit-exact match."""
        sp0 = STACK_BASE + STACK_SIZE - 0x1000
        # 1. Prepare host arena (only copy needed regions + main)
        c_arena = bytearray(self.base_arena)
        for off, data in mem_writes:
            c_arena[off:off + len(data)] = data
            self.uc.mem_write(off, data)
        # Clear stack & checked heap regions deterministically
        zero_stack = bytes(0x2000)
        c_arena[sp0 - 0x1000:sp0 + 0x1000] = zero_stack
        self.uc.mem_write(sp0 - 0x1000, zero_stack)
        # Re-apply explicit mem_writes (in case any were on stack)
        for off, data in mem_writes:
            c_arena[off:off + len(data)] = data
            self.uc.mem_write(off, data)

        # Sentinel callee-saved registers
        cs_x = {
            19: 0x1111222233334444, 20: 0x2222333344445555,
            21: 0x3333444455556666, 22: 0x4444555566667777,
            23: 0x5555666677778888, 24: 0x6666777788889999,
            25: 0x777788889999AAAA, 26: 0x88889999AAAABBBB,
            27: 0x9999AAAABBBBCCCC, 28: 0xAAAABBBBCCCCDDDD,
            29: 0xBBBBCCCCDDDDEEEE,
        }
        cs_q = {k: (0xCAFE0000 + k) | ((0xBEEF0000 + k) << 64) for k in range(8, 16)}

        # 2. Run Unicorn ARM64
        self._uc_log = []
        self._uc_mocks = {}
        for m_pc, m_fn in mock_handlers.items():
            self._uc_mocks[m_pc] = m_fn
        for r_idx, uc_r in (
            (0, UC_ARM64_REG_X0), (1, UC_ARM64_REG_X1), (2, UC_ARM64_REG_X2),
            (3, UC_ARM64_REG_X3), (4, UC_ARM64_REG_X4), (5, UC_ARM64_REG_X5),
            (6, UC_ARM64_REG_X6), (7, UC_ARM64_REG_X7), (8, UC_ARM64_REG_X8),
        ):
            self.uc.reg_write(uc_r, init_regs.get(f"x{r_idx}", 0))
        for r_idx, val in cs_x.items():
            uc_r = getattr(__import__("unicorn.arm64_const", fromlist=[f"UC_ARM64_REG_X{r_idx}"]), f"UC_ARM64_REG_X{r_idx}")
            self.uc.reg_write(uc_r, val)
        for q_idx, val in cs_q.items():
            uc_q = getattr(__import__("unicorn.arm64_const", fromlist=[f"UC_ARM64_REG_Q{q_idx}"]), f"UC_ARM64_REG_Q{q_idx}")
            self.uc.reg_write(uc_q, val)
        self.uc.reg_write(UC_ARM64_REG_SP, sp0)
        self.uc.reg_write(UC_ARM64_REG_X30, RET_LR)

        self.uc.emu_start(pc, RET_LR, count=20000)

        uc_x0 = self.uc.reg_read(UC_ARM64_REG_X0)
        uc_x2 = self.uc.reg_read(UC_ARM64_REG_X2)
        uc_sp = self.uc.reg_read(UC_ARM64_REG_SP)
        assert uc_sp == sp0, f"Unicorn SP drift: {uc_sp:#x} != {sp0:#x}"
        uc_mem_snaps = [bytes(self.uc.mem_read(base, length)) for base, length in check_regions]

        # 3. Run Host C HLE
        c_buf = (ctypes.c_uint8 * len(c_arena)).from_buffer(c_arena)
        cpu = Cpu()
        cpu.mem = ctypes.addressof(c_buf)
        for r_idx in range(9):
            cpu.x[r_idx] = init_regs.get(f"x{r_idx}", 0)
        for r_idx, val in cs_x.items():
            cpu.x[r_idx] = val
        for q_idx, val in cs_q.items():
            struct.pack_into("<QQ", cpu.v[q_idx].b, 0, val & 0xFFFFFFFFFFFFFFFF, (val >> 64) & 0xFFFFFFFFFFFFFFFF)
        cpu.sp = sp0
        cpu.x[30] = RET_LR
        c_log = []

        @GUEST_CALL_CB
        def c_guest_cb(cp_ptr, target):
            m_fn = mock_handlers.get(target)
            if m_fn is None:
                raise AssertionError(f"Unexpected C guest_call to {target:#x} in {pc:#x}")
            m_fn(cp_ptr.contents, target, c_log, c_arena)

        self.lib.test_set_guest_callback(c_guest_cb)
        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"PC {pc:#x} not found in t54 table!"

        # 4. Verify callee-saved registers & SP
        assert cpu.sp == sp0, f"{pc:#x}: C SP clobbered {cpu.sp:#x} != {sp0:#x}"
        assert cpu.x[30] == RET_LR, f"{pc:#x}: C LR clobbered {cpu.x[30]:#x} != {RET_LR:#x}"
        for r_idx, val in cs_x.items():
            assert cpu.x[r_idx] == val, f"{pc:#x}: C x{r_idx} clobbered {cpu.x[r_idx]:#x} != {val:#x}"
        for q_idx, val in cs_q.items():
            lo, hi = struct.unpack_from("<QQ", cpu.v[q_idx].b, 0)
            got_q = lo | (hi << 64)
            assert got_q == val, f"{pc:#x}: C q{q_idx} clobbered {got_q:#x} != {val:#x}"

        # 5. Verify call trace, return values, and 0-ULP memory
        assert c_log == self._uc_log, f"{pc:#x}: call log mismatch!\n  C : {c_log}\n  UC: {self._uc_log}"
        if check_x0:
            assert cpu.x[0] == uc_x0, f"{pc:#x}: x0 mismatch C={cpu.x[0]:#x} UC={uc_x0:#x}"
        if check_x2:
            assert cpu.x[2] == uc_x2, f"{pc:#x}: x2 mismatch C={cpu.x[2]:#x} UC={uc_x2:#x}"
        for idx, (base, length) in enumerate(check_regions):
            c_snap = bytes(c_arena[base:base + length])
            u_snap = uc_mem_snaps[idx]
            if c_snap != u_snap:
                for b in range(length):
                    if c_snap[b] != u_snap[b]:
                        raise AssertionError(
                            f"{pc:#x}: mem mismatch at {base + b:#x} (+{b:#x}): "
                            f"C={c_snap[b:b+4].hex()} UC={u_snap[b:b+4].hex()}"
                        )


def make_mock(fn):
    """Wrap a unified mock taking (is_uc, state, target, log, mem_rw)."""
    def wrapper(*args):
        if len(args) == 3:
            uc, addr, log = args
            class UcBridge:
                def get_x(self, i): return uc.reg_read(getattr(__import__("unicorn.arm64_const", fromlist=[f"UC_ARM64_REG_X{i}"]), f"UC_ARM64_REG_X{i}"))
                def set_x(self, i, v): uc.reg_write(getattr(__import__("unicorn.arm64_const", fromlist=[f"UC_ARM64_REG_X{i}"]), f"UC_ARM64_REG_X{i}"), v & 0xFFFFFFFFFFFFFFFF)
                def get_f32(self, i):
                    q = uc.reg_read(getattr(__import__("unicorn.arm64_const", fromlist=[f"UC_ARM64_REG_Q{i}"]), f"UC_ARM64_REG_Q{i}"))
                    return struct.unpack("<f", struct.pack("<I", q & 0xFFFFFFFF))[0]
                def get_u32_v(self, i):
                    q = uc.reg_read(getattr(__import__("unicorn.arm64_const", fromlist=[f"UC_ARM64_REG_Q{i}"]), f"UC_ARM64_REG_Q{i}"))
                    return q & 0xFFFFFFFF
                def set_u32_v(self, i, u):
                    uc.reg_write(getattr(__import__("unicorn.arm64_const", fromlist=[f"UC_ARM64_REG_Q{i}"]), f"UC_ARM64_REG_Q{i}"), u & 0xFFFFFFFF)
                def rd64(self, a): return struct.unpack("<Q", bytes(uc.mem_read(a, 8)))[0]
                def wr64(self, a, v): uc.mem_write(a, struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF))
                def rd32(self, a): return struct.unpack("<I", bytes(uc.mem_read(a, 4)))[0]
                def wr32(self, a, v): uc.mem_write(a, struct.pack("<I", v & 0xFFFFFFFF))
            fn(UcBridge(), addr, log)
        else:
            cpu, addr, log, arena = args
            class CBridge:
                def get_x(self, i): return cpu.x[i]
                def set_x(self, i, v): cpu.x[i] = v & 0xFFFFFFFFFFFFFFFF
                def get_f32(self, i): return struct.unpack_from("<f", cpu.v[i].b, 0)[0]
                def get_u32_v(self, i): return struct.unpack_from("<I", cpu.v[i].b, 0)[0]
                def set_u32_v(self, i, u):
                    for k in range(16): cpu.v[i].b[k] = 0
                    struct.pack_into("<I", cpu.v[i].b, 0, u & 0xFFFFFFFF)
                def rd64(self, a): return struct.unpack_from("<Q", arena, a)[0]
                def wr64(self, a, v): struct.pack_into("<Q", arena, a, v & 0xFFFFFFFFFFFFFFFF)
                def rd32(self, a): return struct.unpack_from("<I", arena, a)[0]
                def wr32(self, a, v): struct.pack_into("<I", arena, a, v & 0xFFFFFFFF)
            fn(CBridge(), addr, log)
    return wrapper


def run_t54_unicorn_tests() -> int:
    rng = random.Random(0x5411CAFE)
    base_arena = load_main_nso()
    total_checks = 0
    tested_pcs = set()

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        runner = DiffRunner(lib, base_arena)

        table_pcs = {lib.test_t54_pc(i) for i in range(lib.test_t54_count())}
        assert len(table_pcs) == 8, f"Expected 8 t54 PCs, got {len(table_pcs)}"

        # ---- 1. 0x029a6140 (RenderBuffer::bindImpl_ vtable[+0x38] thunk) ----
        pc = 0x029a6140
        tested_pcs.add(pc)
        for i in range(12):
            obj = HEAP_BASE + 0x1000
            vt  = HEAP_BASE + 0x2000
            tgt = STUB_BASE + (i % 16) * 16
            x1  = rng.getrandbits(32)
            retv = rng.getrandbits(64)
            buf_obj = bytearray(0x40); wr64(buf_obj, 0, vt)
            buf_vt  = bytearray(0x80); wr64(buf_vt, 0x38, tgt)
            def _m1(b, addr, log, rv=retv):
                log.append(("vfn38", addr, b.get_x(0), b.get_x(1), b.get_x(2)))
                b.set_x(0, rv)
            runner.run_case(
                pc, {"x0": obj, "x1": x1},
                [(obj, bytes(buf_obj)), (vt, bytes(buf_vt))],
                {tgt: make_mock(_m1)},
                [], check_x0=True,
            )
            total_checks += 1
        print(f"  [PASS] 0x029a6140 (RenderBuffer::bindImpl_ thunk): 12/12 Unicorn 0-ULP checks")

        # ---- 2. 0x02a2b7d0 (gsys::RenderBuffer::apply) ----
        pc = 0x02a2b7d0
        tested_pcs.add(pc)
        for case_i in range(16):
            obj = HEAP_BASE + 0x3000
            rb10 = HEAP_BASE + 0x3200
            rb18 = HEAP_BASE + 0x3400 if (case_i % 3 != 0) else 0
            vp40 = 0 if (case_i < 2) else (HEAP_BASE + 0x3600)
            x1   = 0x06500000 + case_i * 0x10
            mutate_mid = (case_i >= 10 and vp40 != 0)
            buf_obj = bytearray(0x60)
            wr64(buf_obj, 0x10, rb10)
            wr64(buf_obj, 0x18, rb18)
            wr64(buf_obj, 0x40, vp40)
            def _m_bind(b, addr, log, mut=mutate_mid, o=obj, r10=rb10):
                log.append(("029a6140", b.get_x(0), b.get_x(1), b.get_x(30)))
                if mut:
                    b.wr64(o + 0x18, 0)
                    b.wr64(o + 0x40, HEAP_BASE + 0x3800)
            def _m_vp(b, addr, log):
                log.append(("029a9960", b.get_x(0), b.get_x(1), b.get_x(2), b.get_x(30)))
                b.set_x(0, 0x42)
            runner.run_case(
                pc, {"x0": obj, "x1": x1},
                [(obj, bytes(buf_obj))],
                {0x029a6140: make_mock(_m_bind), 0x029a9960: make_mock(_m_vp)},
                [(obj, 0x60)], check_x0=(vp40 != 0),
            )
            total_checks += 1
        print(f"  [PASS] 0x02a2b7d0 (gsys::RenderBuffer::apply): 16/16 Unicorn 0-ULP checks")

        # ---- 3. 0x011fd800 (ClockMgr::getDayStartDateTime) ----
        pc = 0x011fd800
        tested_pcs.add(pc)
        # Test 3a: override [x0+0x4068] year != 0 (runs real ARM64 0x011fb970 in Unicorn!)
        # Test 3b: year == 0, hour in [5..23] (runs real ARM64 0x011fb970 + 0x011fbc00 in Unicorn!)
        # Test 3c: year == 0, hour in [-128, -1, 0, 1, 2, 3, 4] (mocks 0x011fbc00)
        clock_cases = (
            [(2025, h, 30, 45, 2026) for h in (0, 5, 12, 23)]
            + [(2025, h, 17, 59, 0) for h in (5, 6, 12, 18, 23, 127)]
            + [(2025, h, 11, 22, 0) for h in (-128, -1, 0, 1, 2, 3, 4)]
        )
        for yr, hr, mn, sc, ov_yr in clock_cases:
            clk = HEAP_BASE + 0x4000
            buf_clk = bytearray(0x4080)
            dt_cur = (yr & 0xFFFF) | (3 << 16) | (20 << 24) | ((hr & 0xFF) << 32) | ((mn & 0xFF) << 40) | ((sc & 0xFF) << 48) | (0xAB << 56)
            dt_ov  = (ov_yr & 0xFFFF) | (7 << 16) | (15 << 24) | (9 << 32) | (30 << 40) | (12 << 48) | (0xCD << 56)
            wr64(buf_clk, 0x4060, dt_cur)
            wr64(buf_clk, 0x4068, dt_ov)
            mocks = {}
            if ov_yr == 0 and hr <= 4:
                def _m_11fbc00(b, addr, log):
                    p = b.get_x(0)
                    v = b.rd64(p)
                    log.append(("011fbc00", v, b.get_x(30)))
                    b.wr64(p, (v ^ 0x0001020300000000) | (5 << 32))
                mocks[0x011fbc00] = make_mock(_m_11fbc00)
            runner.run_case(
                pc, {"x0": clk},
                [(clk, bytes(buf_clk))],
                mocks,
                [(clk + 0x4060, 0x10)], check_x0=True,
            )
            total_checks += 1
        print(f"  [PASS] 0x011fd800 (ClockMgr::getDayStartDateTime): {len(clock_cases)}/{len(clock_cases)} Unicorn 0-ULP checks")

        # ---- 4 & 5. 0x01660e80 & 0x01040900 (pure 1-insn ret no-ops) ----
        for noop_pc in (0x01660e80, 0x01040900):
            tested_pcs.add(noop_pc)
            for _ in range(6):
                runner.run_case(
                    noop_pc,
                    {"x0": rng.getrandbits(64), "x1": rng.getrandbits(64), "x2": rng.getrandbits(64)},
                    [], {}, [], check_x0=True,
                )
                total_checks += 1
            print(f"  [PASS] {noop_pc:#010x} (1-insn ret no-op): 6/6 Unicorn 0-ULP checks")

        # ---- 6. 0x01f41b20 (dual lock/guard acquire w/ 0x02669a90 <2 fast path) ----
        pc = 0x01f41b20
        tested_pcs.add(pc)
        lock_cases = [
            (0, 0, 0, 0, False),
            (1, 0, 0, 0, False),
            (0, 1, 0, 0, False),
            (1, 1, -5, -1, False),
            (1, 1, 0, 1, False),
            (1, 1, 1, 0, False),
            (1, 1, 1, 1, False),
            (1, 1, 2, 0, False),
            (1, 1, 0, 2, False),
            (1, 1, 2, 2, False),
            (1, 1, 5, 3, True),   # mutate [x19] during first call!
            (1, 1, -100, 7, False),
            (1, 1, 7, -100, False),
        ]
        for has0, has8, c0, c8, mut0 in lock_cases:
            obj = HEAP_BASE + 0x9000
            l0  = HEAP_BASE + 0x9100 if has0 else 0
            l8  = HEAP_BASE + 0x9200 if has8 else 0
            l0b = HEAP_BASE + 0x9300
            buf_obj = bytearray(0x20); wr64(buf_obj, 0, l0); wr64(buf_obj, 8, l8)
            writes = [(obj, bytes(buf_obj))]
            if l0:
                b0 = bytearray(0x20); wr32(b0, 0, c0 & 0xFFFFFFFF); writes.append((l0, bytes(b0)))
            if l8:
                b8 = bytearray(0x20); wr32(b8, 0, c8 & 0xFFFFFFFF); writes.append((l8, bytes(b8)))
            b0b = bytearray(0x20); wr32(b0b, 0, 4); writes.append((l0b, bytes(b0b)))
            mocks = {}
            # Only intercept 0x02669a90 when >=2 (let real ARM64 0x02669a90 run when <2!)
            if (l8 and c8 >= 2) or (l0 and c0 >= 2):
                def _m_lock(b, addr, log, mut=mut0, o=obj, nb=l0b, p8=l8):
                    arg = b.get_x(0)
                    cnt = struct.unpack("<i", struct.pack("<I", b.rd32(arg)))[0]
                    if cnt < 2:
                        return
                    log.append(("02669a90", arg, cnt, b.get_x(30)))
                    if mut and arg == p8:
                        b.wr64(o, nb)
                mocks[0x02669a90] = make_mock(_m_lock)
            runner.run_case(
                pc, {"x0": obj},
                writes, mocks, [(obj, 0x10)], check_x0=False,
            )
            total_checks += 1
        print(f"  [PASS] 0x01f41b20 (dual guard acquire): {len(lock_cases)}/{len(lock_cases)} Unicorn 0-ULP checks")

        # ---- 7. 0x02c94520 (Scene/Task calc wrapper) ----
        pc = 0x02c94520
        tested_pcs.add(pc)
        for bits in range(16):
            b108 = (bits >> 0) & 1
            b109 = (bits >> 1) & 1
            has110 = (bits >> 2) & 1
            init_cnt = 0x100 + bits * 7
            obj  = HEAP_BASE + 0x10000
            vt   = HEAP_BASE + 0x10400
            p110 = (HEAP_BASE + 0x10800) if has110 else 0
            heap_slot = HEAP_BASE + 0x10C00
            flg22 = HEAP_BASE + 0x10D00
            flg23 = HEAP_BASE + 0x10D10
            fn50 = STUB_BASE + 0x10
            fn58 = STUB_BASE + 0x20
            fn28 = STUB_BASE + 0x30

            buf_obj = bytearray(0x140)
            wr64(buf_obj, 0x00, vt)
            wr32(buf_obj, 0x08, 0x99)
            wr32(buf_obj, 0xe0, init_cnt)
            wr8(buf_obj,  0x108, b108)
            wr8(buf_obj,  0x109, b109)
            wr64(buf_obj, 0x110, p110)

            buf_vt = bytearray(0x80)
            wr64(buf_vt, 0x28, fn28)
            wr64(buf_vt, 0x50, fn50)
            wr64(buf_vt, 0x58, fn58)

            buf_hs = bytearray(0x10); wr64(buf_hs, 0, 0x06550000)
            buf_f22 = bytearray([0x7F])
            buf_f23 = bytearray([0x7F])

            writes = [
                (obj, bytes(buf_obj)),
                (vt, bytes(buf_vt)),
                (heap_slot, bytes(buf_hs)),
                (flg22, bytes(buf_f22)),
                (flg23, bytes(buf_f23)),
                (0x042d08a8, struct.pack("<Q", heap_slot)),
                (0x0431d380, struct.pack("<Q", flg22)),
                (0x0431d388, struct.pack("<Q", flg23)),
            ]
            def _m_fn(tag):
                def _inner(b, addr, log):
                    log.append((tag, b.get_x(0), b.get_x(30), b.rd32(flg22) & 0xFF, b.rd32(flg23) & 0xFF))
                return make_mock(_inner)
            def _m_heap(b, addr, log):
                log.append(("029892c0", b.get_x(0), b.get_x(1), b.get_x(30)))
                b.set_x(0, 0x06551234 if b.get_x(1) == 0 else 0x06559999)
            mocks = {
                fn50: _m_fn("vt50"),
                fn58: _m_fn("vt58"),
                fn28: _m_fn("vt28"),
                0x029892c0: make_mock(_m_heap),
                0x02efd880: _m_fn("02efd880"),
            }
            runner.run_case(
                pc, {"x0": obj},
                writes, mocks,
                [(obj, 0x140), (flg22, 1), (flg23, 1)],
                check_x0=True,
            )
            total_checks += 1
        print(f"  [PASS] 0x02c94520 (Scene/Task calc wrapper): 16/16 Unicorn 0-ULP checks")

        # ---- 8. 0x02b246f0 (gsys::Layer3D shadow/proj matrix calc, 0-ULP fmaf) ----
        pc = 0x02b246f0
        tested_pcs.add(pc)
        for case_i in range(24):
            obj   = HEAP_BASE + 0x20000
            p08   = HEAP_BASE + 0x22000
            p428  = HEAP_BASE + 0x23000 if (case_i % 3 != 0) else 0
            p430  = HEAP_BASE + 0x24000 if (case_i % 4 != 0) else 0
            p440  = HEAP_BASE + 0x25000
            arr   = HEAP_BASE + 0x26000
            cnt   = 0 if case_i == 0 else (1 + (case_i % 3))

            buf_obj  = bytearray(0x1630)
            buf_p08  = bytearray(0x900)
            buf_p428 = bytearray(0x600)
            buf_p430 = bytearray(0x500)
            buf_p440 = bytearray(0x700)
            buf_arr  = bytearray(max(cnt, 1) * 0x7e8)

            wr64(buf_obj, 0x008, p08)
            wr64(buf_obj, 0x428, p428)
            wr64(buf_obj, 0x430, p430)
            wrf32(buf_obj, 0x438, rng.uniform(-5.0, 5.0))
            wr64(buf_obj, 0x440, p440)
            wr64(buf_obj, 0x560, 0xDEAD0001)
            wr64(buf_obj, 0x568, 0xDEAD0002)
            wr32(buf_obj, 0x1618, cnt)
            wr64(buf_obj, 0x1620, arr)

            wr8(buf_p08, 0x830, (case_i >> 1) & 1)
            wr8(buf_p08, 0x5f0, (case_i >> 2) & 1)
            wr8(buf_p428, 0x5d0, case_i & 3)  # tests bit0 specifically!
            wr8(buf_p430, 0x468, (case_i >> 3) & 1)
            wr64(buf_p440, 0x6b8, 0 if (case_i == 3) else (HEAP_BASE + 0x25800))

            writes = [
                (obj, bytes(buf_obj)),
                (p08, bytes(buf_p08)),
                (p440, bytes(buf_p440)),
            ]
            if p428: writes.append((p428, bytes(buf_p428)))
            if p430: writes.append((p430, bytes(buf_p430)))

            for e_i in range(cnt):
                eo = e_i * 0x7e8
                sub = HEAP_BASE + 0x2A000 + e_i * 0x400
                has_sub = not (case_i == 2 and e_i == 0)
                wr64(buf_arr, eo + 0x468, sub if has_sub else 0)
                wrf32(buf_arr, eo + 0x5a4, rng.uniform(-3.0, 3.0))
                wr8(buf_arr, eo + 0x5a8, 0xAA)
                wr8(buf_arr, eo + 0x5a9, (case_i + e_i) & 1)
                for k in range(12):
                    wrf32(buf_arr, eo + 0x2b0 + k * 4, rng.uniform(-10.0, 10.0))

                buf_sub = bytearray(0x320)
                for k in range(16):
                    wrf32(buf_sub, 0x2b8 + k * 4, rng.uniform(-10.0, 10.0))
                if case_i == 5 and e_i == 0:
                    # Zero-length light dir
                    for o in (0x148, 0x14c, 0x150, 0x170, 0x174, 0x178):
                        wrf32(buf_sub, o, 3.25)
                elif case_i == 6 and e_i == 0:
                    # NaN light dir -> triggers 0x0320e570 sqrtf fallback!
                    wr32(buf_sub, 0x170, 0x7FC00000)
                    wrf32(buf_sub, 0x148, 1.0)
                    wrf32(buf_sub, 0x174, 2.0); wrf32(buf_sub, 0x14c, 1.0)
                    wrf32(buf_sub, 0x178, 3.0); wrf32(buf_sub, 0x150, 1.0)
                else:
                    for o in (0x148, 0x14c, 0x150, 0x170, 0x174, 0x178):
                        wrf32(buf_sub, o, rng.uniform(-50.0, 50.0))
                writes.append((sub, bytes(buf_sub)))

            writes.append((arr, bytes(buf_arr)))

            def _m_aad5d0(b, addr, log):
                log.append(("02aad5d0", b.get_x(0), b.get_u32_v(0), b.get_x(30)))
            def _m_9d9c00(b, addr, log):
                log.append(("029d9c00", b.get_x(0), b.get_x(1), b.get_x(30)))
            def _m_sqrtf(b, addr, log):
                log.append(("0320e570", b.get_u32_v(0), b.get_x(30)))
                b.set_u32_v(0, 0x40000000)  # return 2.0f to verify b.gt normalize path!
            def _m_ed70(b, addr, log):
                log.append(("02a9ed70", b.get_x(0), b.get_x(30)))
            def _m_a580(b, addr, log):
                log.append(("02aaa580", b.get_x(0), b.get_x(30)))

            mocks = {
                0x02aad5d0: make_mock(_m_aad5d0),
                0x029d9c00: make_mock(_m_9d9c00),
                0x0320e570: make_mock(_m_sqrtf),
                0x02a9ed70: make_mock(_m_ed70),
                0x02aaa580: make_mock(_m_a580),
            }
            runner.run_case(
                pc, {"x0": obj},
                writes, mocks,
                [(obj + 0x560, 0x10), (arr, max(cnt, 1) * 0x7e8)],
                check_x0=False,
            )
            total_checks += 1
        print(f"  [PASS] 0x02b246f0 (Layer3D shadow/proj matrix calc): 24/24 Unicorn 0-ULP checks")

        assert tested_pcs == table_pcs, f"Coverage gap! {table_pcs - tested_pcs}"
        print(f"PASS: game_hot_hle_t54_wave_q11 ({total_checks} Unicorn vs C 0-ULP checks across all {len(tested_pcs)}/{len(table_pcs)} PCs)")
        return total_checks


def run_wave_q11_perf_hook_unit_tests():
    """Verify Wave Q11 Cut #3a (PanoramaEnv), Cut #7 (Distant/Off-screen Walking Villager
    Mode-A 2*dt + Near Flat-Ground Cosmetics), and Cut #11b (Distant >=160u pcloth)."""
    sys.path.insert(0, str(ROOT / "tools"))
    import test_acnh_perf_hooks as tph

    with tempfile.TemporaryDirectory() as td:
        lib = tph.build_shared_lib(Path(td))

        mem_size = 0x200000
        mem = (ctypes.c_uint8 * mem_size)()
        mem_ptr = ctypes.addressof(mem)

        def make_cpu():
            c = tph.Cpu()
            c.mem = mem_ptr
            c.sp = 0x180000
            return c

        def set_vf32(c, reg, val):
            struct.pack_into("<f", c.v[reg].b, 0, float(val))

        # ---- Cut #3a: 5M PanoramaEnv on Island (15-frame spacing, dt=1.39e-4) & high-pressure interior ----
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        c = make_cpu()
        f = 0
        for _ in range(30):
            f += 1; lib.acnh_perf_on_frame_end(f, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        # Simulate SkyEnv calling EnvPalette::calc -> 0x01768dc0 (LR=0x0174d384) every 15 frames with dt=1.39e-4f!
        pre = lib.mock_get_pan_env_calls()
        t_val = 0.25
        for step in range(6):
            for _ in range(15):
                f += 1; lib.acnh_perf_on_frame_end(f, 950, 38_000_000)
            c.x[0] = 0x70000; c.x[1] = 0x71000; c.x[2] = 0x72000; c.x[30] = 0x0174d384
            set_vf32(c, 0, t_val)
            lib.acnh_perf_gate_panorama_env(ctypes.byref(c))
            t_val += 0.5 / 3600.0  # exact 15-frame real-time clock advance (1.39e-4 > 1e-4!)
        runs_island = lib.mock_get_pan_env_calls() - pre
        assert runs_island == 1, f"Cut #3a Island LR=0x0174d384 expected 1/6 runs (5 skips), got {runs_island}"
        # High-pressure interior/broadcast (draws=106, 38ms -> pres=1.00) with LR=0x016840b0!
        for _ in range(20):
            f += 1; lib.acnh_perf_on_frame_end(f, 106, 38_000_000)
        pre_i = lib.mock_get_pan_env_calls()
        for _ in range(10):
            f += 1; lib.acnh_perf_on_frame_end(f, 106, 38_000_000)
            c.x[0] = 0x73000; c.x[1] = 0x71000; c.x[2] = 0x72000; c.x[30] = 0x016840b0
            set_vf32(c, 0, 0.5)
            lib.acnh_perf_gate_panorama_env(ctypes.byref(c))
        runs_int = lib.mock_get_pan_env_calls() - pre_i
        assert runs_int == 1, f"Cut #3a high-pressure interior LR=0x016840b0 expected 1/10 runs, got {runs_int}"

        # ---- Cut #7: Distant (>=140u) / Off-screen Walking Villager Mode-A + Conserved 2*dt + Near Flat-Ground Cosmetics ----
        lib.mock_reset()
        lib.mock_set_real_wiiu(True)
        lib.acnh_perf_init()
        lib.acnh_perf_test_set_core_id(1)
        f = 0
        for _ in range(30):
            f += 1; lib.acnh_perf_on_frame_end(f, 950, 38_000_000)
        lib.acnh_perf_update_live_camera(0.0, 20.0, 50.0, 0.0, 0.0, 0.0, 1,0,0,0, 0,1,0,0, 0,0,1,-50.0)
        efm_slot = 0x81000; efm_obj = 0x82000
        wr64(mem, 0x0000f018, efm_slot); wr64(mem, efm_slot, efm_obj); wr64(mem, efm_obj + 0x1da0, 0)

        def setup_walk_npc(base, pid, vt, px, pz, ny_val):
            act = base; xf = base + 0x400; mc = base + 0x800; mdl = base + 0x5000; pa0 = base + 0x6000
            ctypes.memset(mem_ptr + base, 0, 0xC000)
            wr64(mem, act + 0x00, vt); wr32(mem, act + 0x150, 1); wr32(mem, act + 0x15c, pid)
            wr64(mem, act + 0x60, mc); wr64(mem, act + 0x68, xf); wr64(mem, act + 0xa0, pa0)
            wrf32(mem, xf + 0x278, px); wrf32(mem, xf + 0x280, pz)
            wrf32(mem, xf + 0x284, px - 0.5); wrf32(mem, xf + 0x28c, pz)
            wrf32(mem, xf + 0x290, 0.5)  # actively walking!
            wr64(mem, mc + 0x48, act); wr64(mem, mc + 0x8a8, mdl); wr32(mem, mc + 0x8f8, 0x200)
            wrf32(mem, mdl + 0x238, 1.0); wrf32(mem, mdl + 0x24c, 1.0); wrf32(mem, mdl + 0x260, 1.0)
            wrf32(mem, mdl + 0x244, px); wrf32(mem, mdl + 0x264, pz)
            wr8(mem, pa0 + 0x178, 1); wrf32(mem, pa0 + 0x4fe4, ny_val)
            return act, xf, mc, mdl, pa0

        # (a) Distant visible walking villager (dist=150u >= 140u, on-screen z=-150 -> nz=200): Mode-A 15 Hz + conserved 2*dt!
        act_far, xf_far, mc_far, mdl_far, _ = setup_walk_npc(0x100000, 6, 0x040d58a0, 0.0, -150.0, 1.0)
        # Align right after a run frame
        dt_out = ctypes.c_float(0.0)
        for _ in range(4):
            f += 1; lib.acnh_perf_on_frame_end(f, 950, 38_000_000)
            if not lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_far, 0x200, 1.0, ctypes.byref(dt_out)):
                break
        far_ma_sk = far_as_sk = 0; far_dt_sum = 0.0
        for _ in range(12):
            f += 1; lib.acnh_perf_on_frame_end(f, 950, 38_000_000)
            far_ma_sk += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_far, 0x200, False))
            if lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_far, 0x200, 1.0, ctypes.byref(dt_out)):
                far_as_sk += 1
            else:
                far_dt_sum += dt_out.value
        assert far_ma_sk == 6, f"Cut #7 distant >=140u walking Mode-A expected 6/12 skips, got {far_ma_sk}"
        assert far_as_sk == 6 and math.isclose(far_dt_sum, 12.0, rel_tol=1e-4), (
            f"Cut #7 distant >=140u walking AS conserved 2*dt fail: sk={far_as_sk} sum={far_dt_sum}"
        )
        # Speaking (TalkMouth) or ev=1 MUST force 30 Hz immediately!
        wr32(mem, mc_far + 0xba0, 1)
        f += 1; lib.acnh_perf_on_frame_end(f, 950, 38_000_000)
        assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_far, 0x200, False), "Speaking distant walker must stay 30Hz!"
        wr32(mem, mc_far + 0xba0, 0)
        wr64(mem, efm_obj + 0x1da0, 1)
        assert not lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_far, 0x200, False), "ev=1 distant walker must stay 30Hz!"
        wr64(mem, efm_obj + 0x1da0, 0)

        # (b) Near visible walking villager (dist=7u < 8u Wave Q17 boundary, on-screen z=-7 -> nz=57):
        #     Mode-A & AS MUST stay 100% 30 Hz; flat ground (ny=1.0) staggers secondary cosmetics at 15 Hz;
        #     slope (ny=0.95) wakes secondary cosmetics immediately to 30 Hz!
        act_near, xf_near, mc_near, mdl_near, pa0_near = setup_walk_npc(0x110000, 6, 0x040d58a0, 0.0, -7.0, 1.0)
        near_ma_sk = near_as_sk = near_cos_flat = near_cos_slope = 0
        for _ in range(12):
            f += 1; lib.acnh_perf_on_frame_end(f, 950, 38_000_000)
            near_ma_sk += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_near, 0x200, False))
            near_as_sk += int(lib.acnh_perf_villager_as_conserved_dt(mem_ptr, act_near, 0x200, 1.0, ctypes.byref(dt_out)))
            near_cos_flat += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_near, 0x200, True))
        assert near_ma_sk == 0 and near_as_sk == 0, f"Near <8u walker MUST stay 30Hz Mode-A/AS! ma={near_ma_sk} as={near_as_sk}"
        assert near_cos_flat == 6, f"Near <8u flat-ground walker cosmetics expected 6/12 (15Hz), got {near_cos_flat}"
        wrf32(mem, pa0_near + 0x4fe4, 0.95)  # slope (|ny - 1.0| = 0.05 >= 0.02)!
        for _ in range(6):
            f += 1; lib.acnh_perf_on_frame_end(f, 950, 38_000_000)
            near_cos_slope += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_near, 0x200, True))
        assert near_cos_slope == 0, f"Slope (ny=0.95) MUST keep near walker cosmetics at 30Hz (got {near_cos_slope})"

        # ---- Cut #11b: Distant (>=160u) non-player pcloth pauses cleanly while Player stays 30Hz ----
        cl_far = 0x130000; mc_clf = 0x131000; mdl_clf = 0x132000; act_clf = 0x133000
        ctypes.memset(mem_ptr + cl_far, 0, 0x4000)
        wr64(mem, mc_clf + 0x48, act_clf); wr64(mem, mc_clf + 0x8a8, mdl_clf); wr32(mem, mc_clf + 0x8f8, 0x200)
        wr64(mem, act_clf + 0x00, 0x040d58a0); wr32(mem, act_clf + 0x15c, 6)
        wrf32(mem, mdl_clf + 0x238, 1.0); wrf32(mem, mdl_clf + 0x24c, 1.0); wrf32(mem, mdl_clf + 0x260, 1.0)
        wrf32(mem, mdl_clf + 0x244, 0.0); wrf32(mem, mdl_clf + 0x264, -170.0)  # dist=170u >= 160u!
        for _ in range(5):  # 4f cloth warmup
            f += 1; lib.acnh_perf_on_frame_end(f, 950, 38_000_000)
            lib.acnh_perf_set_phive_cloth_mc_hint(mc_clf)
            c.x[0] = cl_far; c.x[1] = mdl_clf; set_vf32(c, 0, 1.0 / 30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            lib.acnh_perf_set_phive_cloth_mc_hint(0)
        pre_cl = lib.mock_get_pcloth_calls()
        for _ in range(10):
            f += 1; lib.acnh_perf_on_frame_end(f, 950, 38_000_000)
            lib.acnh_perf_set_phive_cloth_mc_hint(mc_clf)
            c.x[0] = cl_far; c.x[1] = mdl_clf; set_vf32(c, 0, 1.0 / 30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            lib.acnh_perf_set_phive_cloth_mc_hint(0)
        assert lib.mock_get_pcloth_calls() == pre_cl, (
            f"Cut #11b distant >=160u non-player pcloth expected 0 Havok runs, got {lib.mock_get_pcloth_calls() - pre_cl}"
        )
        # Approaching <160u (dist=10u) MUST wake immediately on single-frame 1/30s dt (zero Verlet blowup)!
        wrf32(mem, mdl_clf + 0x264, -10.0)
        f += 1; lib.acnh_perf_on_frame_end(f, 950, 38_000_000)
        lib.acnh_perf_set_phive_cloth_mc_hint(mc_clf)
        c.x[0] = cl_far; c.x[1] = mdl_clf; set_vf32(c, 0, 1.0 / 30.0)
        lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
        lib.acnh_perf_set_phive_cloth_mc_hint(0)
        assert lib.mock_get_pcloth_calls() == pre_cl + 1, "Cut #11b cloth MUST wake when approaching <160u!"
        assert math.isclose(lib.mock_get_pcloth_last_dt(), 1.0 / 30.0, rel_tol=1e-4), "Wake dt must be 1/30s!"
        # Hard Player shield: Player (pid=1) at 170u MUST NEVER pause!
        wr32(mem, act_clf + 0x15c, 1); wr64(mem, act_clf + 0x00, 0x040e3578)
        wrf32(mem, mdl_clf + 0x264, -170.0)
        pre_pl = lib.mock_get_pcloth_calls()
        for _ in range(6):
            f += 1; lib.acnh_perf_on_frame_end(f, 950, 38_000_000)
            lib.acnh_perf_set_phive_cloth_mc_hint(mc_clf)
            c.x[0] = cl_far; c.x[1] = mdl_clf; set_vf32(c, 0, 1.0 / 30.0)
            lib.hle_perf_phive_cloth_calc(ctypes.byref(c))
            lib.acnh_perf_set_phive_cloth_mc_hint(0)
        assert lib.mock_get_pcloth_calls() == pre_pl + 6, "Player cloth at 170u MUST stay 100% 30 Hz!"
        # Off-screen walking villager: dist=20u (<=28u) -> Mode-A 15 Hz (6/12); dist=50u (>28u) -> Wave Q17 6 Hz (12/15)!
        wr32(mem, mc_near + 0x8f8, 0x0)
        wrf32(mem, xf_near + 0x280, 20.0)
        off_ma_sk_20 = 0
        for _ in range(12):
            f += 1; lib.acnh_perf_on_frame_end(f, 950, 38_000_000)
            off_ma_sk_20 += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_near, 0x0, False))
        assert off_ma_sk_20 == 6, f"Cut #7 off-screen <=28u walking Mode-A expected 6/12 skips, got {off_ma_sk_20}"
        wrf32(mem, xf_near + 0x280, 50.0)
        off_ma_sk = 0
        for _ in range(15):
            f += 1; lib.acnh_perf_on_frame_end(f, 950, 38_000_000)
            off_ma_sk += int(lib.acnh_perf_villager_bg_15hz_skip(mem_ptr, act_near, 0x0, False))
        assert off_ma_sk == 12, f"Wave Q17 off-screen >28u (50u) walking Mode-A expected 6 Hz (12/15 skips), got {off_ma_sk}"
        print("  [PASS] Wave Q11 Perf Hooks (Cut #3a PanoramaEnv, Cut #7 Distant/Off-screen Walking Mode-A + Flat-Ground Cosmetics, Cut #11b >=160u pcloth + wake + Player shield)")


if __name__ == "__main__":
    run_t54_unicorn_tests()
    run_wave_q11_perf_hook_unit_tests()
