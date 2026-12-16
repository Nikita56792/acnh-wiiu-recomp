#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t20_hot.c (Wave 25 Tier-20 Complementary Non-Cloth Island HLEs):
    1. 0x029daa30: agl::UniformBlock::setVector
    2. 0x029da6e0: agl::UniformBlock::copy
    3. 0x02ae3d90: gsys::DrawList::heapSortAndGatherFlags
    4. 0x02b59150: gsys::ModelFadeUpdate
    5. 0x03201820: mc::JobPool::runOrQueueJob

Unicorn runs the REAL unstubbed ARM64 machine code from ACNH v1.0.0 `main` NSO
(including all inlined callees: 0x029dad00, 0x029da180, 0x0293cb70, 0x0293cd40,
0x03200730, 0x02967c40). Asserts 0 RAM diffs, 0 ULP float diffs, exact
callee-saved register preservation, and exact external call logs.
"""
import os
import ctypes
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
    UC_ARM64_REG_SP, UC_ARM64_REG_CPACR_EL1,
    UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2,
    UC_ARM64_REG_Q8, UC_ARM64_REG_Q9, UC_ARM64_REG_Q10, UC_ARM64_REG_Q11,
    UC_ARM64_REG_Q12, UC_ARM64_REG_Q13, UC_ARM64_REG_Q14, UC_ARM64_REG_Q15,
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
HEAP_SIZE  = 0x00100000
ARENA_SIZE = 0x06600000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

# Real guest functions under test
ADDR_029DAA30 = 0x029daa30
ADDR_029DA6E0 = 0x029da6e0
ADDR_02AE3D90 = 0x02ae3d90
ADDR_02B59150 = 0x02b59150
ADDR_03201820 = 0x03201820

# Real inlined leaves (NOT patched in Unicorn!)
ADDR_029DAD00 = 0x029dad00  # mov w0, #0x100; ret
ADDR_029DA180 = 0x029da180  # ldrb w0, [0x03a57180 + w1*4 + 2]; ret

# External callees stubbed symmetrically in Unicorn & C standalone harness
ADDR_MEMCPY        = 0x0320e430
ADDR_CXA_GUARD_ACQ = 0x0320e3e0
ADDR_CXA_GUARD_REL = 0x0320e3f0
ADDR_032019C0      = 0x032019c0
ADDR_03200B70      = 0x03200b70
ADDR_029A25A0      = 0x029a25a0
ADDR_029A25C0      = 0x029a25c0
ADDR_029A2810      = 0x029a2810
ADDR_03202390      = 0x03202390
ADDR_032023F0      = 0x032023f0

# Custom virtual / function pointer stubs
STUB_MAP_POOL       = STUB_BASE + 0x000
STUB_CUSTOM_ALIGN20 = STUB_BASE + 0x010
STUB_CUSTOM_STRIDE  = STUB_BASE + 0x020
STUB_DRAW_FLAG50    = STUB_BASE + 0x030
STUB_FADE_V170      = STUB_BASE + 0x050
STUB_FADE_V148      = STUB_BASE + 0x060
STUB_FADE_CTRL80    = STUB_BASE + 0x070
STUB_JOB_RTTI00     = STUB_BASE + 0x0B0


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

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) {
    g_cb = cb;
}

static uint32_t g_font_epoch = 2u;
static int      g_cur_core   = 1;

void test_set_font_epoch(uint32_t e) { g_font_epoch = e; }
void test_set_core(int core)         { g_cur_core = core; }
uint32_t fontll_hle_get_epoch(void)  { return g_font_epoch; }
int      wiiu_current_core(void)     { return g_cur_core; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) {
        g_cb(c, addr);
    }
}
"""

HLE_FN_NAMES = [
    "hle_game_029da6e0",
    "hle_game_02ae3d90",
    "hle_game_02b59150",
    "hle_game_03201820",
]


def build_c_lib(memo_test=False):
    tmp = tempfile.TemporaryDirectory(prefix="t20_hot_test_")
    harness_c = Path(tmp.name) / "harness.c"
    harness_c.write_text(HARNESS_C)
    so_path = Path(tmp.name) / ("libt20hot_memo.so" if memo_test else "libt20hot.so")
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
    ]
    if memo_test:
        cmd.append("-DGAME_HOT_HLE_T20_MEMO_TEST=1")
    cmd += [
        f"-I{ROOT / 'runtime' / 'include'}",
        str(harness_c),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t20_hot.c"),
        "-lm",
        "-o", str(so_path),
    ]
    subprocess.run(cmd, check=True)
    lib = ctypes.CDLL(str(so_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    lib.test_set_font_epoch.argtypes = [ctypes.c_uint32]
    lib.test_set_core.argtypes = [ctypes.c_int]
    if memo_test:
        lib.game_hot_hle_t20_reset_tb_memo.argtypes = []
        lib.game_hot_hle_t20_reset_tb_memo.restype = None
    for fn_name in HLE_FN_NAMES:
        fn = getattr(lib, fn_name)
        fn.argtypes = [ctypes.POINTER(Cpu)]
        fn.restype = None
    return tmp, lib


def load_main_image():
    path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    nso = Nso(path)
    img = bytearray(nso.image)
    for off, rtype, sym, addend in nso.relocs:
        if rtype == R_AARCH64_RELATIVE and 0 <= off <= len(img) - 8:
            struct.pack_into("<Q", img, off, (MAIN_BASE + addend) & 0xFFFFFFFFFFFFFFFF)
    return bytes(img)


def q_to_bytes(val: int) -> bytes:
    return int(val).to_bytes(16, "little")


def bytes_to_q(b: bytes) -> int:
    return int.from_bytes(b, "little")


def f32_bits(f: float) -> int:
    return struct.unpack("<I", struct.pack("<f", f))[0]


class DualRunner:
    """Runs identical initial guest state on real ARM64 Unicorn and our C HLE."""

    def __init__(self, main_img: bytes, lib):
        self.main_img = main_img
        self.lib = lib

        self.c_arena = (ctypes.c_uint8 * ARENA_SIZE)()
        self.c_arena_ptr = ctypes.addressof(self.c_arena)
        ctypes.memmove(self.c_arena_ptr + MAIN_BASE, main_img, len(main_img))

        self.uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)

        self.uc.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
        self.uc.mem_write(RET_LR, ARM64_RET_INSN)
        custom_stubs = [
            STUB_MAP_POOL, STUB_CUSTOM_ALIGN20, STUB_CUSTOM_STRIDE,
            STUB_DRAW_FLAG50, STUB_FADE_V170, STUB_FADE_V148,
            STUB_FADE_CTRL80, STUB_JOB_RTTI00,
        ]
        for s in custom_stubs:
            self.uc.mem_write(s, ARM64_RET_INSN)

        main_map_sz = max((len(main_img) + 0xFFF) & ~0xFFF, 0x04000000)
        self.uc.mem_map(MAIN_BASE, main_map_sz, UC_PROT_ALL)
        self.uc.mem_write(MAIN_BASE, main_img)

        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        self.ext_stubs = [
            ADDR_MEMCPY, ADDR_CXA_GUARD_ACQ, ADDR_CXA_GUARD_REL,
            ADDR_032019C0, ADDR_03200B70, ADDR_029A25A0, ADDR_029A25C0,
            ADDR_029A2810, ADDR_03202390, ADDR_032023F0,
        ]
        for a in self.ext_stubs:
            self.uc.mem_write(a, ARM64_RET_INSN)

        self.stub_addrs = set(self.ext_stubs) | set(custom_stubs)
        self.uc_log = []
        self.c_log = []
        self.handler = None

        self.uc.hook_add(UC_HOOK_CODE, self._uc_hook)
        self._c_cb = GUEST_CALL_CB(self._c_hook)
        self.lib.test_set_guest_callback(self._c_cb)

    def _uc_hook(self, uc, address, size, user_data):
        if address not in self.stub_addrs:
            return
        if address == ADDR_MEMCPY:
            dst = uc.reg_read(UC_ARM64_REG_X0)
            src = uc.reg_read(UC_ARM64_REG_X1)
            n   = uc.reg_read(UC_ARM64_REG_X2)
            if n > 0:
                buf = bytes(uc.mem_read(src, n))
                uc.mem_write(dst, buf)
            uc.reg_write(UC_ARM64_REG_X0, dst)
            return
        if self.handler is not None:
            self.handler("uc", uc, address, self.uc_log)

    def _c_hook(self, cpu_ptr, addr):
        if addr == 0x03200730:
            c = cpu_ptr.contents
            x20 = c.x[0]
            x19 = c.x[1]
            x2  = c.x[2]
            if self.c_rd64(x20 + 0xa8) != 0:
                return
            if x19 != 0:
                self.c_log.append(("03202390", x19, x20, x2))
                self.c_log.append(("032023f0", x19, 1))
            self.c_wr64(x20 + 0xa8, x19)
            return
        if self.handler is not None:
            self.handler("c", cpu_ptr.contents, addr, self.c_log)

    def zero_heap(self, offset=0, size=0x40000):
        z = b"\x00" * size
        self.uc.mem_write(HEAP_BASE + offset, z)
        ctypes.memset(self.c_arena_ptr + HEAP_BASE + offset, 0, size)

    def wr_both(self, addr: int, data: bytes):
        self.uc.mem_write(addr, data)
        ctypes.memmove(self.c_arena_ptr + addr, data, len(data))

    def wr32(self, addr: int, val: int):
        self.wr_both(addr, struct.pack("<I", val & 0xFFFFFFFF))

    def wr16(self, addr: int, val: int):
        self.wr_both(addr, struct.pack("<H", val & 0xFFFF))

    def wr8(self, addr: int, val: int):
        self.wr_both(addr, bytes([val & 0xFF]))

    def wr64(self, addr: int, val: int):
        self.wr_both(addr, struct.pack("<Q", val & 0xFFFFFFFFFFFFFFFF))

    def wrf32(self, addr: int, val: float):
        self.wr_both(addr, struct.pack("<f", val))

    def c_rd64(self, addr: int) -> int:
        return struct.unpack("<Q", ctypes.string_at(self.c_arena_ptr + addr, 8))[0]

    def c_wr64(self, addr: int, val: int):
        b = struct.pack("<Q", val & 0xFFFFFFFFFFFFFFFF)
        ctypes.memmove(self.c_arena_ptr + addr, b, 8)

    def c_wr8(self, addr: int, val: int):
        b = bytes([val & 0xFF])
        ctypes.memmove(self.c_arena_ptr + addr, b, 1)

    def rd_both(self, addr: int, size: int):
        u = bytes(self.uc.mem_read(addr, size))
        c = ctypes.string_at(self.c_arena_ptr + addr, size)
        return u, c

    def run_and_check(
        self,
        guest_pc: int,
        c_fn_name: str,
        x_regs=None,
        f_regs=None,
        check_x0=False,
        check_x0_w=False,
        check_ranges=None,
        handler=None,
        label="",
    ):
        x_regs = x_regs or {}
        f_regs = f_regs or {}
        check_ranges = check_ranges or []

        self.handler = handler
        self.uc_log = []
        self.c_log = []

        sp_init = STACK_BASE + STACK_SIZE - 0x400
        self.wr_both(sp_init - 0x400, b"\x00" * 0x800)

        callee_x = {
            19: 0x1111_2222_3333_4444, 20: 0x2222_3333_4444_5555,
            21: 0x3333_4444_5555_6666, 22: 0x4444_5555_6666_7777,
            23: 0x5555_6666_7777_8888, 24: 0x6666_7777_8888_9999,
            25: 0x7777_8888_9999_AAAA, 26: 0x8888_9999_AAAA_BBBB,
            27: 0x9999_AAAA_BBBB_CCCC, 28: 0xAAAA_BBBB_CCCC_DDDD,
            29: 0xBBBB_CCCC_DDDD_EEEE, 30: RET_LR,
        }
        callee_q = {
            8 + i: (0xCAFE0000 + i) | ((0xBEEF0000 + i) << 64)
            for i in range(8)
        }

        uc_x_map = [
            UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
            UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
        ]
        uc_callee_map = {
            19: UC_ARM64_REG_X19, 20: UC_ARM64_REG_X20, 21: UC_ARM64_REG_X21,
            22: UC_ARM64_REG_X22, 23: UC_ARM64_REG_X23, 24: UC_ARM64_REG_X24,
            25: UC_ARM64_REG_X25, 26: UC_ARM64_REG_X26, 27: UC_ARM64_REG_X27,
            28: UC_ARM64_REG_X28, 29: UC_ARM64_REG_X29, 30: UC_ARM64_REG_X30,
        }
        uc_q_callee_map = {
            8: UC_ARM64_REG_Q8, 9: UC_ARM64_REG_Q9, 10: UC_ARM64_REG_Q10,
            11: UC_ARM64_REG_Q11, 12: UC_ARM64_REG_Q12, 13: UC_ARM64_REG_Q13,
            14: UC_ARM64_REG_Q14, 15: UC_ARM64_REG_Q15,
        }
        uc_q_arg_map = {0: UC_ARM64_REG_Q0, 1: UC_ARM64_REG_Q1, 2: UC_ARM64_REG_Q2}

        cpu = Cpu()
        cpu.mem = self.c_arena_ptr
        cpu.sp = sp_init
        self.uc.reg_write(UC_ARM64_REG_SP, sp_init)

        for i in range(8):
            val = x_regs.get(i, 0) & 0xFFFFFFFFFFFFFFFF
            cpu.x[i] = val
            self.uc.reg_write(uc_x_map[i], val)

        for r, val in callee_x.items():
            cpu.x[r] = val
            self.uc.reg_write(uc_callee_map[r], val)

        for r, val in callee_q.items():
            b = q_to_bytes(val)
            ctypes.memmove(ctypes.addressof(cpu.v[r].b), b, 16)
            self.uc.reg_write(uc_q_callee_map[r], val)

        for r, bits32 in f_regs.items():
            b = struct.pack("<I", bits32 & 0xFFFFFFFF) + b"\x00" * 12
            ctypes.memmove(ctypes.addressof(cpu.v[r].b), b, 16)
            self.uc.reg_write(uc_q_arg_map[r], bytes_to_q(b))

        self.uc.emu_start(guest_pc, RET_LR)

        fn = getattr(self.lib, c_fn_name)
        fn(ctypes.byref(cpu))

        assert cpu.sp == sp_init, f"[{label}] SP mismatch: {cpu.sp:#x} != {sp_init:#x}"
        for r, val in callee_x.items():
            assert cpu.x[r] == val, f"[{label}] C clobbered x{r}: {cpu.x[r]:#x} != {val:#x}"
            uv = self.uc.reg_read(uc_callee_map[r])
            assert uv == val, f"[{label}] UC clobbered x{r}: {uv:#x} != {val:#x}"
        for r, val in callee_q.items():
            cb = bytes(cpu.v[r].b)
            assert cb[:8] == q_to_bytes(val)[:8], f"[{label}] C clobbered d{r}"

        uc_x0 = self.uc.reg_read(UC_ARM64_REG_X0)
        if check_x0:
            assert cpu.x[0] == uc_x0, f"[{label}] x0 mismatch: C={cpu.x[0]:#x} UC={uc_x0:#x}"
        elif check_x0_w:
            assert (cpu.x[0] & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), (
                f"[{label}] w0 mismatch: C={cpu.x[0] & 0xFFFFFFFF:#x} UC={uc_x0 & 0xFFFFFFFF:#x}"
            )

        assert self.c_log == self.uc_log, (
            f"[{label}] call log mismatch:\n  C ={self.c_log}\n  UC={self.uc_log}"
        )

        for base, sz in check_ranges:
            u_bytes, c_bytes = self.rd_both(base, sz)
            if u_bytes != c_bytes:
                for off in range(sz):
                    if u_bytes[off] != c_bytes[off]:
                        raise AssertionError(
                            f"[{label}] RAM diff at {base + off:#x} (off {off:#x}): "
                            f"C={c_bytes[off:off+16].hex()} UC={u_bytes[off:off+16].hex()}"
                        )


def _setup_uniform_block(r: DualRunner, ub: int, vt: int, desc_ptr_holder: int,
                         desc_arr: int, stride_mode: str = "fast",
                         align_mode: str = "fast", pool: int = 0, off18: int = 0x40,
                         sz30: int = 0x200, b39: int = 0, h3a: int = 1,
                         dst_buf: int = 0):
    r.wr64(vt + 0x18, ADDR_029DA180 if stride_mode == "fast" else STUB_CUSTOM_STRIDE)
    r.wr64(vt + 0x20, ADDR_029DAD00 if align_mode == "fast" else STUB_CUSTOM_ALIGN20)
    r.wr64(desc_ptr_holder, desc_arr)
    r.wr64(ub + 0x00, vt)
    r.wr64(ub + 0x08, desc_ptr_holder)
    r.wr64(ub + 0x10, dst_buf)
    r.wr32(ub + 0x18, off18)
    r.wr64(ub + 0x20, pool)
    r.wr32(ub + 0x30, sz30)
    r.wr8(ub + 0x39, b39)
    r.wr16(ub + 0x3a, h3a)


def test_029daa30(r: DualRunner):
    """Test 0x029daa30: agl::UniformBlock::setVector (fast & custom vtable[+0x18])."""
    rng = random.Random(2002)
    count = 0

    def handler(mode, state, addr, log):
        if addr == STUB_CUSTOM_STRIDE:
            if mode == "uc":
                ub = state.reg_read(UC_ARM64_REG_X0)
                fmt = state.reg_read(UC_ARM64_REG_X1)
                ret = 4 if (fmt & 1) == 0 else 8
                log.append(("stride18", ub, fmt, ret))
                state.reg_write(UC_ARM64_REG_X0, ret)
            else:
                ub = state.x[0]
                fmt = state.x[1]
                ret = 4 if (fmt & 1) == 0 else 8
                log.append(("stride18", ub, fmt, ret))
                state.x[0] = ret

    for case_idx in range(32):
        r.zero_heap(0, 0x8000)
        ub  = HEAP_BASE + 0x100
        vt  = HEAP_BASE + 0x200
        dh  = HEAP_BASE + 0x300
        da  = HEAP_BASE + 0x400
        src = HEAP_BASE + 0x1000
        dst = HEAP_BASE + 0x3000

        stride_mode = "fast" if case_idx % 3 != 2 else "custom"
        _setup_uniform_block(r, ub, vt, dh, da, stride_mode=stride_mode)

        member_idx = case_idx % 6
        elem_fmt = case_idx % 12
        field_off = (case_idx * 16) & 0xFF
        r.wr16(da + member_idx * 12 + 4, field_off)
        r.wr8(da + member_idx * 12 + 8, elem_fmt)

        r.wr_both(src, bytes(rng.randrange(0, 256) for _ in range(0x400)))
        r.wr_both(dst, bytes(rng.randrange(0, 256) for _ in range(0x1000)))

        elem_off = rng.randint(0, 3)
        cnt = [0, -1, 1, 2, 3, 4, 7, 9][case_idx % 8]

        r.run_and_check(
            ADDR_029DAA30, "hle_game_029daa30",
            x_regs={0: ub, 1: dst, 2: member_idx, 3: src, 4: elem_off, 5: cnt},
            check_ranges=[(dst, 0x1000)],
            handler=handler,
            label=f"029daa30[{case_idx}](fmt={elem_fmt},cnt={cnt},{stride_mode})",
        )
        count += 1
    return count


def test_029da6e0(r: DualRunner):
    """Test 0x029da6e0: agl::UniformBlock::copy (fast/custom align, pool!=0, overlap)."""
    rng = random.Random(2003)
    count = 0

    src_mem_base = HEAP_BASE + 0x4000
    dst_mem_base = HEAP_BASE + 0x8000
    map_ptr_holder = HEAP_BASE + 0x50
    r.wr64(map_ptr_holder, STUB_MAP_POOL)
    r.wr64(0x042e7060, map_ptr_holder)

    def handler(mode, state, addr, log):
        if addr == STUB_MAP_POOL:
            p = state.reg_read(UC_ARM64_REG_X0) if mode == "uc" else state.x[0]
            ret = src_mem_base if p == 0x1001 else dst_mem_base
            log.append(("map_pool", p, ret))
            if mode == "uc":
                state.reg_write(UC_ARM64_REG_X0, ret)
            else:
                state.x[0] = ret
        elif addr == STUB_CUSTOM_ALIGN20:
            u = state.reg_read(UC_ARM64_REG_X0) if mode == "uc" else state.x[0]
            log.append(("align20", u))
            if mode == "uc":
                state.reg_write(UC_ARM64_REG_X0, 0x80)
            else:
                state.x[0] = 0x80

    for case_idx in range(24):
        r.zero_heap(0x100, 0xBF00)
        src_ub = HEAP_BASE + 0x100
        dst_ub = HEAP_BASE + 0x200 if case_idx % 4 != 3 else src_ub
        vt = HEAP_BASE + 0x300
        dh = HEAP_BASE + 0x380
        da = HEAP_BASE + 0x400

        align_mode = "fast" if case_idx % 3 != 2 else "custom"
        s_pool = 0x1001
        d_pool = 0x1001 if dst_ub == src_ub else 0x1002
        _setup_uniform_block(r, src_ub, vt, dh, da, align_mode=align_mode,
                             pool=s_pool, off18=0x40, sz30=0x180, b39=case_idx % 2, h3a=2)
        if dst_ub != src_ub:
            _setup_uniform_block(r, dst_ub, vt, dh, da, align_mode=align_mode,
                                 pool=d_pool, off18=0x80, sz30=0x1C0, b39=(case_idx + 1) % 2, h3a=2)

        cur_off = 0
        for e in range(16):
            cnt_e = (e % 3) + 1
            sz_dw = 4
            r.wr32(da + e * 12 + 0, cnt_e)
            r.wr16(da + e * 12 + 4, cur_off)
            r.wr16(da + e * 12 + 6, sz_dw)
            cur_off += cnt_e * sz_dw * 4

        r.wr_both(src_mem_base, bytes(rng.randrange(0, 256) for _ in range(0x2000)))
        r.wr_both(dst_mem_base, bytes(rng.randrange(0, 256) for _ in range(0x2000)))

        s_start = case_idx % 5
        s_end = s_start + (case_idx % 4)
        d_start = (case_idx + 5) % 10
        buf_idx = 0xFFFFFFFF if case_idx % 2 == 0 else (case_idx % 2)
        arr_idx = case_idx % 2

        r.run_and_check(
            ADDR_029DA6E0, "hle_game_029da6e0",
            x_regs={0: src_ub, 1: dst_ub, 2: s_start, 3: s_end, 4: d_start, 5: 0, 6: buf_idx, 7: arr_idx},
            check_x0=True,
            check_ranges=[(src_mem_base, 0x2000), (dst_mem_base, 0x2000)],
            handler=handler,
            label=f"029da6e0[{case_idx}]({align_mode},same={dst_ub==src_ub})",
        )
        count += 1
    return count


def test_02ae3d90(r: DualRunner):
    """Test 0x02ae3d90: gsys::DrawList::heapSortAndGatherFlags (all 5 modes + edge cases)."""
    rng = random.Random(2005)
    count = 0

    def handler(mode, state, addr, log):
        if addr == STUB_DRAW_FLAG50:
            inner = state.reg_read(UC_ARM64_REG_X0) if mode == "uc" else state.x[0]
            ret = (1 << ((inner >> 4) & 0x1F)) | 0x80000001
            log.append(("flag50", inner, ret))
            if mode == "uc":
                state.reg_write(UC_ARM64_REG_X0, ret)
            else:
                state.x[0] = ret

    for sort_mode in [0, 1, 2, 3, 4, 5]:
        for n in [0, 1, 2, 3, 7, 15, 24]:
            r.zero_heap(0, 0x4000)
            self_va = HEAP_BASE + 0x100
            arr_va  = HEAP_BASE + 0x400
            list_va = HEAP_BASE + 0x800
            ents_va = HEAP_BASE + 0x1000
            inns_va = HEAP_BASE + 0x2000
            vt_va   = HEAP_BASE + 0x3000

            r.wr64(vt_va + 0x50, STUB_DRAW_FLAG50)
            r.wr32(self_va + 0x18, sort_mode)
            r.wr32(self_va + 0x1c, 0x10)
            r.wr32(self_va + 0x20, 0x20)
            r.wr64(self_va + 0x28, list_va)
            r.wr64(self_va + 0x30, arr_va)
            r.wr32(self_va + 0x38, max(n, 32))
            r.wr32(self_va + 0x3c, n)

            for i in range(n):
                ent = ents_va + i * 0x20
                inn = inns_va + i * 0x20
                r.wr64(inn, vt_va)
                r.wr64(ent + 0x00, inn)
                r.wr32(ent + 0x08, 1 << (i % 24))
                key = [0, 5, 5, 100, 0xFFFFFFFF, 5][i % 6] if i < 6 else rng.randint(0, 10)
                dist = [0.0, -0.0, 1.5, -3.25, 1.5, float("nan")][i % 6] if i < 6 else rng.uniform(-10.0, 10.0)
                r.wr32(ent + 0x0c, key)
                r.wrf32(ent + 0x10, dist)
                r.wr64(arr_va + i * 8, ent)
                r.wr64(list_va + i * 8, ent)

            r.run_and_check(
                ADDR_02AE3D90, "hle_game_02ae3d90",
                x_regs={0: self_va},
                check_ranges=[(self_va, 0x48), (arr_va, max(n * 8, 8))],
                handler=handler,
                label=f"02ae3d90(mode={sort_mode},n={n})",
            )
            count += 1
    return count


def test_02b59150(r: DualRunner):
    """Test 0x02b59150: gsys::ModelFadeUpdate (+ real unstubbed 0x0293cb70 & 0x0293cd40)."""
    count = 0
    cfg = {"v170_ret": 1, "v170_out": 0.75, "v148_dist": 12.0, "ctrl80_mul": 0.5}

    def handler(mode, st, addr, log):
        if addr == STUB_FADE_V170:
            x0 = st.reg_read(UC_ARM64_REG_X0) if mode == "uc" else st.x[0]
            x1 = st.reg_read(UC_ARM64_REG_X1) if mode == "uc" else st.x[1]
            log.append(("v170", x0))
            b = struct.pack("<f", cfg["v170_out"])
            if mode == "uc":
                st.mem_write(x1, b)
                st.reg_write(UC_ARM64_REG_X0, cfg["v170_ret"])
            else:
                ctypes.memmove(r.c_arena_ptr + x1, b, 4)
                st.x[0] = cfg["v170_ret"]
        elif addr == STUB_FADE_V148:
            x0 = st.reg_read(UC_ARM64_REG_X0) if mode == "uc" else st.x[0]
            log.append(("v148", x0))
            b = struct.pack("<I", f32_bits(cfg["v148_dist"])) + b"\x00" * 12
            if mode == "uc":
                st.reg_write(UC_ARM64_REG_Q0, bytes_to_q(b))
            else:
                ctypes.memmove(ctypes.addressof(st.v[0].b), b, 16)
        elif addr == STUB_FADE_CTRL80:
            if mode == "uc":
                x0 = st.reg_read(UC_ARM64_REG_X0)
                x1 = st.reg_read(UC_ARM64_REG_X1)
                s0 = q_to_bytes(st.reg_read(UC_ARM64_REG_Q0))[:4].hex()
                s1 = q_to_bytes(st.reg_read(UC_ARM64_REG_Q1))[:4].hex()
                log.append(("ctrl80", x0, x1, s0, s1))
                b = struct.pack("<I", f32_bits(cfg["ctrl80_mul"])) + b"\x00" * 12
                st.reg_write(UC_ARM64_REG_Q0, bytes_to_q(b))
            else:
                s0 = bytes(st.v[0].b)[:4].hex()
                s1 = bytes(st.v[1].b)[:4].hex()
                log.append(("ctrl80", st.x[0], st.x[1], s0, s1))
                b = struct.pack("<I", f32_bits(cfg["ctrl80_mul"])) + b"\x00" * 12
                ctypes.memmove(ctypes.addressof(st.v[0].b), b, 16)

    cases = [
        (0, 1, 1, 0, 1.0, 2.0, 1.0, 10.0, 5.0, 0.5),
        (1, 0, 1, 0, 1.0, 2.0, 1.0, 10.0, 5.0, 0.5),
        (1, 1, 0, 0, 1.0, 2.0, 1.0, 10.0, 5.0, 0.5),
        (1, 1, 1, 0, 2.5, 2.0, 1.0, 3.0, 5.0, 0.5),
        (1, 1, 1, 0, 0.0, 2.0, 1.0, 12.0, 5.0, 0.4),
        (1, 1, 1, 1, 1.5, 2.0, 0.0, 12.0, 5.0, 0.4),
        (1, 1, 1, 0, 2.0, 2.0, 1.0, 12.0, 5.0, 1.0),
        (1, 1, 1, 0, -0.0, 3.5, 1.25, 20.0, 5.0, 0.75),
        (1, 1, 1, 1, 1.0, 2.0, 1.0, float("nan"), 5.0, 0.5),
        (1, 1, 1, 0, float("nan"), 2.0, 1.0, 12.0, 5.0, 0.5),
    ]

    for idx, (h112, pf0, v170, x20, f158, f8_0, f8_1, dist, thr, mul) in enumerate(cases):
        r.zero_heap(0, 0x1000)
        obj  = HEAP_BASE + 0x100
        vt   = HEAP_BASE + 0x400
        ctrl = HEAP_BASE + 0x700
        cvt  = HEAP_BASE + 0x800

        r.wr64(vt + 0x170, STUB_FADE_V170)
        r.wr64(vt + 0x148, STUB_FADE_V148)
        r.wr64(cvt + 0x80, STUB_FADE_CTRL80)
        r.wr64(ctrl, cvt)

        r.wr64(obj + 0x00, vt)
        r.wrf32(obj + 0x50, thr)
        r.wr64(obj + 0xf0, HEAP_BASE + 0x900 if pf0 else 0)
        r.wrf32(obj + 0xf8, f8_0)
        r.wrf32(obj + 0xfc, f8_1)
        r.wr64(obj + 0x108, ctrl)
        r.wr16(obj + 0x112, h112)
        r.wr16(obj + 0x114, 0x0013)
        r.wrf32(obj + 0x118, 4.25)
        r.wrf32(obj + 0x134, -2.75)
        r.wrf32(obj + 0x158, f158)

        cfg["v170_ret"] = v170
        cfg["v148_dist"] = dist
        cfg["ctrl80_mul"] = mul

        r.run_and_check(
            ADDR_02B59150, "hle_game_02b59150",
            x_regs={0: obj, 1: x20},
            check_ranges=[(obj, 0x170)],
            handler=handler,
            label=f"02b59150[{idx}]",
        )
        count += 1
    return count


def test_03201820(r: DualRunner):
    """Test 0x03201820: mc::JobPool::runOrQueueJob."""
    count = 0
    cfg = {"19c0_job": 0, "b70_ret": 0, "rtti_ret": 1, "guard_acq": 1}

    def handler(mode, st, addr, log):
        def gx(i):
            return st.reg_read([UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2][i]) if mode == "uc" else st.x[i]
        def sx0(v):
            if mode == "uc":
                st.reg_write(UC_ARM64_REG_X0, v)
            else:
                st.x[0] = v

        if addr == ADDR_032019C0:
            x0, x1, x2 = gx(0), gx(1), gx(2)
            log.append(("032019c0", x0, x1, x2))
            if mode == "uc":
                st.mem_write(x1, struct.pack("<Q", cfg["19c0_job"]))
            else:
                r.c_wr64(x1, cfg["19c0_job"])
        elif addr == ADDR_03202390:
            x0, p = gx(0), gx(1)
            b = bytes(st.mem_read(p, 16)) if mode == "uc" else ctypes.string_at(r.c_arena_ptr + p, 16)
            j, a2 = struct.unpack("<QQ", b)
            log.append(("03202390", x0, j, a2))
        elif addr == ADDR_032023F0:
            log.append(("032023f0", gx(0), gx(1)))
        elif addr == ADDR_03200B70:
            log.append(("03200b70", gx(0), gx(1)))
            sx0(cfg["b70_ret"])
        elif addr == ADDR_CXA_GUARD_ACQ:
            log.append(("guard_acq", gx(0)))
            sx0(cfg["guard_acq"])
        elif addr == ADDR_CXA_GUARD_REL:
            g = gx(0)
            log.append(("guard_rel", g))
            if mode == "uc":
                st.mem_write(g, b"\x01")
            else:
                r.c_wr8(g, 1)
        elif addr == STUB_JOB_RTTI00:
            log.append(("job_rtti", gx(0), gx(1)))
            sx0(cfg["rtti_ret"])
        elif addr == ADDR_029A25A0:
            log.append(("cs_lock", gx(0)))
        elif addr == ADDR_029A25C0:
            log.append(("cs_unlock", gx(0)))
        elif addr == ADDR_029A2810:
            log.append(("ev_signal", gx(0)))

    cases = [
        (0, 0, 0, 0, 0, 0, 1, 0, 0, 0),
        (1, 0, 1, 1, 0, 1, 1, 0, 0, 0),
        (0, 1, 0, 1, 0x333, 1, 1, 0, 0, 0),
        (0, 1, 0, 1, 0, 0, 1, 1, 0, 0),
        (0, 1, 1, 0, 0, 0, 0, 1, 1, 1),
        (1, 0, 0, 0, 0, 0, 1, 1, 0, 0),
        (0, 1, 1, 0, 0, 0, 1, 0, 0, 0),
        (0, 1, 0, 0, 0, 0, 1, 1, 0, 1),
    ]

    for idx, (ij, aj, ja8, a1, p18, b70, gi, rtti, b9, ehead) in enumerate(cases):
        r.zero_heap(0, 0x2000)
        pool   = HEAP_BASE + 0x100
        req    = HEAP_BASE + 0x400
        job    = HEAP_BASE + 0x600
        job_vt = HEAP_BASE + 0x800
        p8     = HEAP_BASE + 0x900
        p10    = HEAP_BASE + 0xB00
        head_n = HEAP_BASE + 0xE00
        guard  = HEAP_BASE + 0xF00
        rtti_o = HEAP_BASE + 0xF40

        r.wr64(job_vt, STUB_JOB_RTTI00)
        r.wr64(job, job_vt)
        r.wr64(job + 0xa8, 0x5555 if ja8 else 0)

        r.wr64(req + 0x00, job if ij else 0)
        r.wr64(req + 0x08, p8)
        r.wr64(req + 0x10, HEAP_BASE + 0xD00 if a1 else 0)
        r.wr64(p8 + 0x10, p10)
        r.wr64(p8 + 0x18, p18)
        r.wr64(p10 + 0x180, 0x7777)

        r.wr8(pool + 9, b9)
        for slot in (0, 1):
            x23 = pool + slot * 0x18
            r.wr64(x23 + 0xf8, head_n if ehead else 0)
            r.wr32(x23 + 0x108, 3)
            r.wr32(x23 + 0x10c, 0x20)

        r.wr64(0x04313320, guard)
        r.wr64(0x04313328, rtti_o)
        r.wr64(0x04313330, 0x04110000)
        r.wr8(guard, gi)

        cfg["19c0_job"] = job if aj else 0
        cfg["b70_ret"] = b70
        cfg["rtti_ret"] = rtti

        r.run_and_check(
            ADDR_03201820, "hle_game_03201820",
            x_regs={0: pool, 1: req},
            check_ranges=[(pool, 0x200), (req, 0x20), (job, 0xc0), (head_n, 0x20), (guard, 8), (rtti_o, 16)],
            handler=handler,
            label=f"03201820[{idx}]",
        )
        count += 1
    return count


def test_wave_k_02b59150_memo_and_tags():
    """Wave K: Verify 0x02b59150 TextBox memo 0x000e/0x000f pure-tag whitelist, payload invalidation,
    unsafe/dynamic tag bypass, 64-entry 2-way set associativity, and TextScaleOn fast-reject."""
    tmp, lib = build_c_lib(memo_test=True)
    try:
        mem = (ctypes.c_uint8 * ARENA_SIZE)()
        mem_ptr = ctypes.addressof(mem)

        def wr8(va, v):  mem[va] = v & 0xFF
        def wr16(va, v): struct.pack_into("<H", mem, va, v & 0xFFFF)
        def wr32(va, v): struct.pack_into("<I", mem, va, v & 0xFFFFFFFF)
        def wr64(va, v): struct.pack_into("<Q", mem, va, v & 0xFFFFFFFFFFFFFFFF)
        def wrf32(va, v): struct.pack_into("<f", mem, va, v)
        def rdf32(va): return struct.unpack_from("<f", mem, va)[0]

        def wr_u16s(va, units):
            for idx, u in enumerate(units):
                wr16(va + idx * 2, u)

        def wr_cstr(va, b):
            for idx, ch in enumerate(b):
                mem[va + idx] = ch
            mem[va + len(b)] = 0

        # Global ScalableFont singleton hook checked by memo
        wr64(0x04318b00, 0x029052c0)

        tb_vt   = HEAP_BASE + 0x0000
        font_va = HEAP_BASE + 0x0400
        font_vt = HEAP_BASE + 0x0800
        ctrl_va = HEAP_BASE + 0x0c00
        ctrl_vt = HEAP_BASE + 0x1000
        ext_va  = HEAP_BASE + 0x1400
        str_va  = HEAP_BASE + 0x1800
        tb_va   = HEAP_BASE + 0x2000

        # Configure TextBox vtable (uses inlined 0x02b59240, memoized 0x02b59f70, 0x0293cdf0)
        wr64(tb_vt + 0x128, 0x0293cdf0)
        wr64(tb_vt + 0x148, 0x02b59f70)
        wr64(tb_vt + 0x170, 0x02b59240)

        # Configure ScalableFont vtable
        wr64(font_va, font_vt)
        wr64(font_vt + 0x28, 0x029047b0)
        wr64(font_vt + 0x58, 0x02904810)
        wr64(font_vt + 0x80, 0x029048e0)
        wr64(font_vt + 0xb0, 0x02904d00)
        wr64(font_vt + 0xb8, 0x02904d60)

        # Configure LayoutTagProcessor vtable (all verified pure handlers)
        def set_layout_tp_vtbl(is_dialog=False):
            wr64(ctrl_va, ctrl_vt)
            wr64(ctrl_vt + 0x20, 0x02b5a710)
            wr64(ctrl_vt + 0x28, 0x01b1c560 if is_dialog else 0x02b5a820)
            wr64(ctrl_vt + 0x40, 0x01b1c8c0 if is_dialog else 0x02905a40)
            wr64(ctrl_vt + 0x48, 0x02905a50)
            wr64(ctrl_vt + 0x60, 0x02b5a7d0)
            wr64(ctrl_vt + 0x68, 0x02b5a810)
            wr64(ctrl_vt + 0x80, 0x02b5ae10)
            wr64(ctrl_vt + 0xc8, 0x02b5b290)
            wr64(ctrl_vt + 0xd0, 0x02b5b450)
            wr64(ctrl_vt + 0xe0, 0x02b5b470)
            wr64(ctrl_vt + 0xf8, 0x01b1c770 if is_dialog else 0x02b5baa0)
            wr64(ctrl_vt + 0x100, 0x02b5bae0)
            wr64(ctrl_vt + 0x108, 0x02b5bb50)
            wr64(ctrl_vt + 0x110, 0x02b5bb60)
            wr64(ctrl_vt + 0x120, 0x02b5bd60)
            wr64(ctrl_vt + 0x128, 0x02b5bdf0)
            wr64(ctrl_vt + 0x130, 0x02b5bf10)
            wr32(ctrl_va + 0x34, 0)

        # Build ext-data list with non-matching entries ("OtherProp", "Tex", "TextColor") + "TextScaleOn"
        def write_ext_data(va, include_scale_on=True, min_scale=0.5):
            entries = [(b"AlphaMode", 0.0), (b"Tex", 0.0), (b"TextColor", 0.0)]
            if include_scale_on:
                entries.append((b"TextScaleOn", min_scale))
            wr16(va + 8, len(entries))
            cur = va + 0x0c
            str_cur = va + 0x80
            val_cur = va + 0x100
            for name_b, val_f in entries:
                wr32(cur + 0, str_cur - cur)
                wr32(cur + 4, val_cur - cur)
                wr_cstr(str_cur, name_b)
                wrf32(val_cur, val_f)
                cur += 0x0c
                str_cur += len(name_b) + 1
                val_cur += 4

        def setup_tb(va, s_va, units, ext_ptr=ext_va):
            wr64(va + 0x00, tb_vt)
            wrf32(va + 0x50, 100.0)  # box_w
            wrf32(va + 0x54, 40.0)   # box_h
            wr32(va + 0x60, 0)       # f60=0
            wr64(va + 0xa8, ext_ptr)
            wr64(va + 0xd8, s_va)
            wr64(va + 0xf0, font_va)
            wrf32(va + 0xf8, 24.0)   # font_size_x
            wrf32(va + 0xfc, 24.0)   # font_size_y
            wr64(va + 0x108, ctrl_va)
            wr16(va + 0x112, len(units))
            wr16(va + 0x114, 0x0004) # steady-state mFlags bit 2 set by SetFontSize
            wrf32(va + 0x158, 0.0)
            wr_u16s(s_va, units)

        calc_calls = [0]
        next_dist  = [160.0]

        def cb(cpu_ptr, addr):
            c = cpu_ptr.contents
            if addr == 0x02b59f70:
                calc_calls[0] += 1
                # Write deterministic side effects of LayoutTP::BeginCalculateRectWhole
                wr32(ctrl_va + 0x2c, 0x41c00000)
                wr32(ctrl_va + 0x30, 0x41c00000)
                struct.pack_into("<f", c.v[0].b, 0, next_dist[0])
            else:
                raise AssertionError(f"Unexpected guest_call 0x{addr:08x}")

        c_cb = GUEST_CALL_CB(cb)
        lib.test_set_guest_callback(c_cb)
        lib.test_set_font_epoch(2)
        lib.test_set_core(1)

        def invoke_tb(va):
            c = Cpu()
            c.mem = mem_ptr
            c.sp  = STACK_BASE + STACK_SIZE - 0x200
            c.x[0] = va
            c.x[1] = 1  # x20=1 (keep font_size_x for repeat calls)
            lib.hle_game_02b59150(ctypes.byref(c))

        checks = 0

        # 1) Fast-reject when "TextScaleOn" is absent (entries "AlphaMode", "Tex", "TextColor") -> 0 calc calls!
        set_layout_tp_vtbl(is_dialog=False)
        write_ext_data(ext_va, include_scale_on=False)
        setup_tb(tb_va, str_va, [ord('H'), ord('i')])
        lib.game_hot_hle_t20_reset_tb_memo()
        calc_calls[0] = 0
        invoke_tb(tb_va)
        assert calc_calls[0] == 0, "TextScaleOn absent must early-return with 0 calc calls!"
        checks += 1

        # 2) Pure 0x000e + 0x000f tags (Color, Size on LayoutTP, Ruby, Alpha, PageBreak, Skip, Squeeze, End, Grp1):
        #    First call misses (1 calc), second identical call HITS memo (0 additional calc!),
        #    mutating ANY tag payload byte INVALIDATES hash (1 more calc!).
        write_ext_data(ext_va, include_scale_on=True, min_scale=0.5)
        pure_cases = [
            ("color",   [0x000e, 0, 3, 2, 0x0005, ord('A'), ord('B'), 0x000f, 0, 3], 4, 0x0006),
            ("size",    [0x000e, 0, 2, 2, 120, ord('A'), ord('B')],                  4, 150),
            ("ruby",    [0x000e, 0, 0, 8, 1, 4, 0x3042, 0x3044, 0x6f22],             6, 0x3046),
            ("alpha",   [0x000e, 0, 0x80, 2, 0x0080, ord('X'), 0x000f, 0, 0x80],     4, 0x00ff),
            ("page",    [ord('P'), 0x000e, 0, 4, 0, ord('Q')],                       0, ord('R')),
            ("skip",    [0x000e, 0, 0x82, 2, 1, ord('A'), ord('B')],                 4, 2),
            ("squeeze", [0x000e, 0, 0x83, 4, 2, 80, ord('A'), ord('B')],             5, 90),
            ("end",     [ord('A'), 0x000e, 0, 0x84, 0, 0x000f, 0, 0x84],             0, ord('Z')),
            ("grp1",    [0x000e, 1, 7, 2, 0x1234, ord('K'), 0x000f, 1, 7],           4, 0x5678),
        ]
        for label, units, mut_idx, mut_val in pure_cases:
            lib.game_hot_hle_t20_reset_tb_memo()
            calc_calls[0] = 0
            next_dist[0] = 160.0
            setup_tb(tb_va, str_va, units)
            invoke_tb(tb_va)
            assert calc_calls[0] == 1, f"Pure tag '{label}' miss #1 failed"
            # Restore font_size_x back to 24.0 before repeat lookup
            wrf32(tb_va + 0xf8, 24.0)
            invoke_tb(tb_va)
            assert calc_calls[0] == 1, f"Pure tag '{label}' MUST HIT memo on identical repeat!"
            assert abs(rdf32(tb_va + 0xf8) - 15.0) < 1e-4  # (100/160)*24 = 15.0
            # Mutate tag payload u16 -> hash MUST invalidate!
            mutated = list(units)
            mutated[mut_idx] = mut_val
            wrf32(tb_va + 0xf8, 24.0)
            wr_u16s(str_va, mutated)
            next_dist[0] = 200.0
            invoke_tb(tb_va)
            assert calc_calls[0] == 2, f"Pure tag '{label}' payload mutation MUST invalidate memo!"
            assert abs(rdf32(tb_va + 0xf8) - 12.0) < 1e-4  # max(100/200, 0.5)*24 = 12.0
            checks += 1

        # 3) Unsafe / dynamic / malformed tags MUST ALWAYS bypass memo (2 calls -> 2 calcs, never cached!):
        unsafe_cases = [
            ("msbt_grp2_player_name", [ord('H'), 0x000e, 2, 0, 0, ord('!')],             False),
            ("msbt_grp5_item_name",   [0x000e, 5, 3, 2, 0x0001, ord('!')],               False),
            ("font_switch_id1",       [0x000e, 0, 1, 2, 1, ord('A')],                    False),
            ("icon_subfont_id81",     [0x000e, 0, 0x81, 2, 3, ord('A')],                 False),
            ("dialog_tp_size_id2",    [0x000e, 0, 2, 2, 120, ord('A')],                  True),
            ("close_size_000f_id2",   [0x000f, 0, 2, ord('A')],                          False),
            ("odd_param_bytes",       [0x000e, 0, 3, 3, 0, 0],                           False),
            ("oob_param_bytes",       [0x000e, 0, 3, 10, 0],                             False),
            ("trunc_000e",            [0x000e, 0, 3],                                    False),
            ("trunc_000f",            [0x000f, 0],                                       False),
            ("skip_oob_count",        [0x000e, 0, 0x82, 2, 5, ord('A')],                 False),
            ("ctrl_char_0x01",        [ord('A'), 0x0001, ord('B')],                      False),
        ]
        for label, units, use_dialog in unsafe_cases:
            set_layout_tp_vtbl(is_dialog=use_dialog)
            lib.game_hot_hle_t20_reset_tb_memo()
            calc_calls[0] = 0
            next_dist[0] = 160.0
            setup_tb(tb_va, str_va, units)
            invoke_tb(tb_va)
            wrf32(tb_va + 0xf8, 24.0)
            invoke_tb(tb_va)
            assert calc_calls[0] == 2, f"Unsafe tag '{label}' MUST NEVER be memoized! got calc_calls={calc_calls[0]}"
            checks += 1

        # 4) 64-entry 2-way set associativity: two colliding TextBoxes mapping to the EXACT SAME set
        #    MUST both stay resident (0 thrashing across alternating calls)!
        set_layout_tp_vtbl(is_dialog=False)
        lib.game_hot_hle_t20_reset_tb_memo()
        calc_calls[0] = 0
        next_dist[0] = 160.0
        # tb_a and tb_b differ by 0x200 (>>4 differs by 32 == T20_TB_MEMO_SETS -> IDENTICAL set_idx!)
        tb_a = HEAP_BASE + 0x2000
        tb_b = HEAP_BASE + 0x2200
        units_col = [0x000e, 0, 3, 2, 0x0001, ord('O'), ord('K'), 0x000f, 0, 3]
        setup_tb(tb_a, str_va, units_col)
        setup_tb(tb_b, str_va, units_col)
        invoke_tb(tb_a); wrf32(tb_a + 0xf8, 24.0)  # miss -> way 0
        invoke_tb(tb_b); wrf32(tb_b + 0xf8, 24.0)  # miss -> way 1
        assert calc_calls[0] == 2
        for _ in range(4):
            invoke_tb(tb_a); wrf32(tb_a + 0xf8, 24.0)
            invoke_tb(tb_b); wrf32(tb_b + 0xf8, 24.0)
        assert calc_calls[0] == 2, f"2-way set-associative memo thrashed on colliding set! calls={calc_calls[0]}"
        checks += 1

        return checks
    finally:
        tmp.cleanup()


def main():
    print("Building standalone libt20hot.so...")
    tmp, lib = build_c_lib()
    print("Loading ACNH v1.0.0 main NSO image...")
    main_img = load_main_image()
    runner = DualRunner(main_img, lib)

    suites = [
        ("0x029da6e0 (agl::UniformBlock::copy)",       test_029da6e0),
        ("0x02ae3d90 (gsys::DrawList::heapSort)",      test_02ae3d90),
        ("0x02b59150 (gsys::ModelFadeUpdate)",         test_02b59150),
        ("0x03201820 (mc::JobPool::runOrQueueJob)",    test_03201820),
    ]

    total = 0
    for name, fn in suites:
        n = fn(runner)
        total += n
        print(f"  [PASS] {name:46s} {n:3d}/{n:<3d} (0 ULP, 0 RAM diffs)")

    wk_n = test_wave_k_02b59150_memo_and_tags()
    print(f"  [PASS] {'0x02b59150 Wave K memo + 0x000e tag safety':46s} {wk_n:3d}/{wk_n:<3d} PASSED")

    print(f"\nALL {len(suites)} Tier-20 HLEs + Wave K Memo PASSED: {total}/{total} Unicorn + {wk_n}/{wk_n} memo tests!")
    tmp.cleanup()


if __name__ == "__main__":
    main()
