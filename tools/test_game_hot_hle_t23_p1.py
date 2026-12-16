#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t23_p1.c (Tier-23 DAY1_FREE_ROAM Actor-Component & Phase-1 HLEs):
    1. 0x010317f0: ClothComponent::calcCloth
    2. 0x01030fe0: ClothComponent::calcPhase2
    3. 0x017cbe60: AttachModelComponent::syncTransform
    4. 0x01044020: ModelComponent::calcPhase2
    5. 0x017bde90: ActorBase::calcPhase1Common
    6. 0x01ca4290: ActorArray::findById
    7. 0x01da9420: PlayerBase::calcPhase1Sub
    8. 0x01e8be40: PlayerBase::setSlotVec3
    9. 0x018e0fd0: FieldComponent::calcPhase1

Unicorn runs the REAL unstubbed ARM64 machine code from ACNH v1.0.0 `main` NSO
(including ALL inlined callees: 0x01040040, 0x0103fcc0, 0x0152b3e0, 0x01032300,
0x01204b00, 0x01204b30, 0x01fe8ab0, 0x02968060, 0x01205ac0, 0x010345a0,
0x02ab78e0, 0x01044c70, 0x010595e0, 0x01059310, 0x017be210, 0x017d4ff0,
0x017d3fd0, 0x01047040, 0x017f15e0, 0x017f1470, 0x01f589b0, 0x01f589e0,
0x01804fd0, 0x01805050, 0x01804f80, 0x01da4020, 0x01ca4370, 0x0119da30).
Asserts 0 RAM diffs, 0 ULP float diffs, exact callee-saved register preservation,
and exact external call logs.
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
HEAP_SIZE  = 0x00180000
ARENA_SIZE = 0x06600000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

# Real guest functions under test (NEVER patched in Unicorn!)
ADDR_010317F0 = 0x010317f0
ADDR_01030FE0 = 0x01030fe0
ADDR_017CBE60 = 0x017cbe60
ADDR_01044020 = 0x01044020
ADDR_017BDE90 = 0x017bde90
ADDR_01CA4290 = 0x01ca4290
ADDR_01DA9420 = 0x01da9420
ADDR_01E8BE40 = 0x01e8be40
ADDR_018E0FD0 = 0x018e0fd0

# Non-inlined external callees stubbed symmetrically in Unicorn & C
ADDR_0103FEF0 = 0x0103fef0
ADDR_CXA_ACQ  = 0x0320e3e0
ADDR_CXA_REL  = 0x0320e3f0
ADDR_02F5FB80 = 0x02f5fb80
ADDR_010B2730 = 0x010b2730
ADDR_02F5FB90 = 0x02f5fb90
ADDR_026681B0 = 0x026681b0
ADDR_017CBCC0 = 0x017cbcc0
ADDR_02AB7990 = 0x02ab7990
ADDR_02AB77A0 = 0x02ab77a0
ADDR_02AB7F90 = 0x02ab7f90
ADDR_010455A0 = 0x010455a0
ADDR_017612D0 = 0x017612d0
ADDR_017C80D0 = 0x017c80d0
ADDR_017CD010 = 0x017cd010
ADDR_010001C0 = 0x010001c0
ADDR_01E6FB50 = 0x01e6fb50
ADDR_017BDAA0 = 0x017bdaa0
ADDR_02662620 = 0x02662620
ADDR_02F29B60 = 0x02f29b60
ADDR_0152B280 = 0x0152b280
ADDR_014C1290 = 0x014c1290
ADDR_014DE080 = 0x014de080
ADDR_017BCCF0 = 0x017bccf0
ADDR_017BD740 = 0x017bd740
ADDR_017F60C0 = 0x017f60c0
ADDR_017BE3E0 = 0x017be3e0
ADDR_01DA5A90 = 0x01da5a90
ADDR_01DAAAD0 = 0x01daaad0
ADDR_01DA7B20 = 0x01da7b20
ADDR_01DA72E0 = 0x01da72e0
ADDR_01DB1070 = 0x01db1070
ADDR_01DAABE0 = 0x01daabe0
ADDR_01DAADF0 = 0x01daadf0
ADDR_01DAB080 = 0x01dab080
ADDR_01DAB4D0 = 0x01dab4d0
ADDR_02F06900 = 0x02f06900
ADDR_018E0400 = 0x018e0400
ADDR_018E1150 = 0x018e1150
ADDR_018E1E20 = 0x018e1e20
ADDR_0103FA40 = 0x0103fa40
ADDR_0152C7D0 = 0x0152c7d0
ADDR_010295B0 = 0x010295b0
ADDR_01BC8790 = 0x01bc8790
ADDR_018DD380 = 0x018dd380
ADDR_018DD960 = 0x018dd960

# Custom virtual / callback stubs
STUB_RTTI_20     = STUB_BASE + 0x000
STUB_RTTI_10     = STUB_BASE + 0x010
STUB_COMP60_160  = STUB_BASE + 0x020
STUB_V100        = STUB_BASE + 0x030
STUB_V148        = STUB_BASE + 0x040
STUB_UNIT_V60    = STUB_BASE + 0x050
STUB_UNIT_V48    = STUB_BASE + 0x060
STUB_MDL_CB8     = STUB_BASE + 0x070
STUB_MDL_CB10    = STUB_BASE + 0x080
STUB_MC_1B8      = STUB_BASE + 0x090
STUB_MC_1C0      = STUB_BASE + 0x0A0
STUB_MC_1D0      = STUB_BASE + 0x0B0
STUB_C68_E0      = STUB_BASE + 0x0C0
STUB_C68_E8      = STUB_BASE + 0x0D0
STUB_MC_F8       = STUB_BASE + 0x0E0
STUB_ACTOR_V248  = STUB_BASE + 0x0F0
STUB_PH_VF0      = STUB_BASE + 0x100
STUB_TIMER_V0    = STUB_BASE + 0x110
STUB_TIMER_V8    = STUB_BASE + 0x120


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

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) {
        g_cb(c, addr);
    }
}
"""

HLE_FN_NAMES = [
    "hle_game_010317f0",
    "hle_game_01030fe0",
    "hle_game_017cbcc0",
    "hle_game_017cbe60",
    "hle_game_01044020",
    "hle_game_017bde90",
    "hle_game_01ca4290",
    "hle_game_01da9420",
    "hle_game_01e8be40",
    "hle_game_018e0fd0",
]


def build_c_lib():
    tmp = tempfile.TemporaryDirectory(prefix="t23_p1_test_")
    harness_c = Path(tmp.name) / "harness.c"
    harness_c.write_text(HARNESS_C)
    so_path = Path(tmp.name) / "libt23p1.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(harness_c),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t23_p1.c"),
        "-lm",
        "-o", str(so_path),
    ]
    subprocess.run(cmd, check=True)
    lib = ctypes.CDLL(str(so_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    for fn_name in HLE_FN_NAMES:
        fn = getattr(lib, fn_name)
        fn.argtypes = [ctypes.POINTER(Cpu)]
        fn.restype = None
    return tmp, lib


def load_main_image():
    path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    nso = Nso(str(path))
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


def bits_to_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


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
            STUB_RTTI_20, STUB_RTTI_10, STUB_COMP60_160,
            STUB_V100, STUB_V148, STUB_UNIT_V60, STUB_UNIT_V48,
            STUB_MDL_CB8, STUB_MDL_CB10,
            STUB_MC_1B8, STUB_MC_1C0, STUB_MC_1D0,
            STUB_C68_E0, STUB_C68_E8, STUB_MC_F8,
            STUB_ACTOR_V248, STUB_PH_VF0,
            STUB_TIMER_V0, STUB_TIMER_V8,
        ]
        for s in custom_stubs:
            self.uc.mem_write(s, ARM64_RET_INSN)

        main_map_sz = max((len(main_img) + 0xFFF) & ~0xFFF, 0x04000000)
        self.uc.mem_map(MAIN_BASE, main_map_sz, UC_PROT_ALL)
        self.uc.mem_write(MAIN_BASE, main_img)

        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        self.ext_stubs = [
            ADDR_0103FEF0, ADDR_CXA_ACQ, ADDR_CXA_REL, ADDR_02F5FB80,
            ADDR_010B2730, ADDR_02F5FB90, ADDR_026681B0, ADDR_017CBCC0,
            ADDR_02AB7990, ADDR_02AB77A0, ADDR_02AB7F90, ADDR_010455A0,
            ADDR_017612D0, ADDR_017C80D0, ADDR_017CD010, ADDR_010001C0,
            ADDR_01E6FB50, ADDR_017BDAA0, ADDR_02662620, ADDR_02F29B60,
            ADDR_0152B280, ADDR_014C1290, ADDR_014DE080, ADDR_017BCCF0,
            ADDR_017BD740, ADDR_017F60C0, ADDR_017BE3E0,
            ADDR_01DA5A90, ADDR_01DAAAD0, ADDR_01DA7B20, ADDR_01DA72E0,
            ADDR_01DB1070, ADDR_01DAABE0, ADDR_01DAADF0, ADDR_01DAB080,
            ADDR_01DAB4D0, ADDR_02F06900, ADDR_018E0400, ADDR_018E1150,
            ADDR_018E1E20, ADDR_0103FA40, ADDR_0152C7D0, ADDR_010295B0,
            ADDR_01BC8790, ADDR_018DD380, ADDR_018DD960,
        ]
        for a in self.ext_stubs:
            self.uc.mem_write(a, ARM64_RET_INSN)

        self.stub_addrs = set(self.ext_stubs) | set(custom_stubs)
        self.uc_log = []
        self.c_log = []
        self.handler = None
        self.passed = 0

        self.uc.hook_add(UC_HOOK_CODE, self._uc_hook)
        self._c_cb = GUEST_CALL_CB(self._c_hook)
        self.lib.test_set_guest_callback(self._c_cb)

    def _uc_hook(self, uc, address, size, user_data):
        if address not in self.stub_addrs:
            return
        if self.handler is not None:
            self.handler("uc", uc, address, self.uc_log)

    def _c_hook(self, cpu_ptr, addr):
        # Nested calls between our own Tier-23 HLEs execute directly!
        if addr == ADDR_010317F0:
            self.lib.hle_game_010317f0(cpu_ptr)
            return
        if addr == ADDR_017CBE60:
            self.lib.hle_game_017cbe60(cpu_ptr)
            return
        if self.handler is not None:
            self.handler("c", cpu_ptr.contents, addr, self.c_log)

    # Side-specific memory/register helpers for symmetric stub handlers
    def get_x(self, side, ctx, idx: int) -> int:
        if side == "uc":
            m = [
                UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
                UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
            ]
            return ctx.reg_read(m[idx])
        return ctx.x[idx]

    def set_x(self, side, ctx, idx: int, val: int):
        v = val & 0xFFFFFFFFFFFFFFFF
        if side == "uc":
            m = [
                UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
                UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
            ]
            ctx.reg_write(m[idx], v)
        else:
            ctx.x[idx] = v

    def get_s_bits(self, side, ctx, idx: int) -> int:
        if side == "uc":
            m = [UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2]
            return ctx.reg_read(m[idx]) & 0xFFFFFFFF
        return struct.unpack("<I", bytes(ctx.v[idx].b[:4]))[0]

    def set_s_bits(self, side, ctx, idx: int, bits: int):
        b = struct.pack("<I", bits & 0xFFFFFFFF) + b"\x00" * 12
        if side == "uc":
            m = [UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2]
            ctx.reg_write(m[idx], bytes_to_q(b))
        else:
            ctypes.memmove(ctypes.addressof(ctx.v[idx].b), b, 16)

    def rd_side(self, side, ctx, addr: int, size: int) -> bytes:
        if side == "uc":
            return bytes(ctx.mem_read(addr, size))
        return ctypes.string_at(self.c_arena_ptr + addr, size)

    def wr_side(self, side, ctx, addr: int, data: bytes):
        if side == "uc":
            ctx.mem_write(addr, data)
        else:
            ctypes.memmove(self.c_arena_ptr + addr, data, len(data))

    def rd32_side(self, side, ctx, addr: int) -> int:
        return struct.unpack("<I", self.rd_side(side, ctx, addr, 4))[0]

    def rd64_side(self, side, ctx, addr: int) -> int:
        return struct.unpack("<Q", self.rd_side(side, ctx, addr, 8))[0]

    def wr8_side(self, side, ctx, addr: int, val: int):
        self.wr_side(side, ctx, addr, bytes([val & 0xFF]))

    def wr32_side(self, side, ctx, addr: int, val: int):
        self.wr_side(side, ctx, addr, struct.pack("<I", val & 0xFFFFFFFF))

    def wr64_side(self, side, ctx, addr: int, val: int):
        self.wr_side(side, ctx, addr, struct.pack("<Q", val & 0xFFFFFFFFFFFFFFFF))

    def zero_heap(self, offset=0, size=0x80000):
        z = b"\x00" * size
        self.uc.mem_write(HEAP_BASE + offset, z)
        ctypes.memset(self.c_arena_ptr + HEAP_BASE + offset, 0, size)

    def wr_both(self, addr: int, data: bytes):
        self.uc.mem_write(addr, data)
        ctypes.memmove(self.c_arena_ptr + addr, data, len(data))

    def wr8(self, addr: int, val: int):
        self.wr_both(addr, bytes([val & 0xFF]))

    def wr16(self, addr: int, val: int):
        self.wr_both(addr, struct.pack("<H", val & 0xFFFF))

    def wr32(self, addr: int, val: int):
        self.wr_both(addr, struct.pack("<I", val & 0xFFFFFFFF))

    def wr64(self, addr: int, val: int):
        self.wr_both(addr, struct.pack("<Q", val & 0xFFFFFFFFFFFFFFFF))

    def wrf32(self, addr: int, val: float):
        self.wr_both(addr, struct.pack("<f", val))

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
        self.wr_both(sp_init - 0x800, b"\x00" * 0xC00)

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
        getattr(self.lib, c_fn_name)(ctypes.byref(cpu))

        # Check SP & callee-saved GPRs + FPRs
        uc_sp = self.uc.reg_read(UC_ARM64_REG_SP)
        assert uc_sp == sp_init and cpu.sp == sp_init, (
            f"[{label}] SP mismatch: uc=0x{uc_sp:x} c=0x{cpu.sp:x} init=0x{sp_init:x}"
        )
        for r, expected in callee_x.items():
            u_v = self.uc.reg_read(uc_callee_map[r])
            c_v = cpu.x[r]
            assert u_v == expected and c_v == expected, (
                f"[{label}] x{r} clobbered: uc=0x{u_v:x} c=0x{c_v:x} exp=0x{expected:x}"
            )
        for r, expected in callee_q.items():
            u_v = self.uc.reg_read(uc_q_callee_map[r]) & 0xFFFFFFFFFFFFFFFF
            c_v = int.from_bytes(bytes(cpu.v[r].b[:8]), "little")
            assert u_v == (expected & 0xFFFFFFFFFFFFFFFF) and c_v == (expected & 0xFFFFFFFFFFFFFFFF), (
                f"[{label}] d{r} clobbered: uc=0x{u_v:x} c=0x{c_v:x}"
            )

        if check_x0:
            u_x0 = self.uc.reg_read(UC_ARM64_REG_X0)
            assert u_x0 == cpu.x[0], (
                f"[{label}] x0 mismatch: uc=0x{u_x0:x} c=0x{cpu.x[0]:x}"
            )
        if check_x0_w:
            u_w0 = self.uc.reg_read(UC_ARM64_REG_X0) & 0xFFFFFFFF
            c_w0 = cpu.x[0] & 0xFFFFFFFF
            assert u_w0 == c_w0, (
                f"[{label}] w0 mismatch: uc=0x{u_w0:x} c=0x{c_w0:x}"
            )

        assert self.uc_log == self.c_log, (
            f"[{label}] call log mismatch:\n  UC ({len(self.uc_log)}): {self.uc_log}\n  C  ({len(self.c_log)}): {self.c_log}"
        )

        for addr, sz in check_ranges:
            u_b, c_b = self.rd_both(addr, sz)
            if u_b != c_b:
                for off in range(sz):
                    if u_b[off] != c_b[off]:
                        raise AssertionError(
                            f"[{label}] RAM diff at 0x{addr + off:x} (off +0x{off:x}): "
                            f"uc=0x{u_b[off]:02x} c=0x{c_b[off]:02x}"
                        )
        self.passed += 1


# ============================================================================
# 1. Tests for 0x010317f0 (ClothComponent::calcCloth)
# ============================================================================
def test_010317f0(r: DualRunner):
    print("Testing 0x010317f0 (ClothComponent::calcCloth)...")
    comp     = HEAP_BASE + 0x0000
    cloth    = HEAP_BASE + 0x1000
    actor    = HEAP_BASE + 0x2000
    comp60   = HEAP_BASE + 0x3000
    t_actor  = HEAP_BASE + 0x4000
    t_vt     = HEAP_BASE + 0x4800
    t_comp60 = HEAP_BASE + 0x5000
    t_c60_vt = HEAP_BASE + 0x5800
    node1    = HEAP_BASE + 0x6000
    node2    = HEAP_BASE + 0x6400
    node_vt  = HEAP_BASE + 0x6800
    g_area   = HEAP_BASE + 0x7000

    # Set up GOT targets for guards and typeinfo
    guard1   = g_area + 0x000
    ti1_slot = g_area + 0x010
    guard2   = g_area + 0x020
    ti2_slot = g_area + 0x030

    cases = [
        # (name, has_cloth, has_actor, has_c60, f33b, f33c, id2f8, lookup_mode, guard1_init, guard2_init, rtti1, rtti2_idx)
        ("null_cloth",        False, True,  True,  1, 0, 0,   "none",  1, 1, 1, -1),
        ("null_actor",        True,  False, True,  1, 0, 0,   "none",  1, 1, 1, -1),
        ("null_comp60",       True,  True,  False, 1, 0, 0,   "none",  1, 1, 1, -1),
        ("no_id_1x_dt0",      True,  True,  True,  0, 0, 0,   "none",  1, 1, 1, -1),
        ("no_id_10x_dt1",     True,  True,  True,  1, 1, 0,   "none",  1, 1, 1, -1),
        ("lookup_null",       True,  True,  True,  0, 0, 42,  "null",  1, 1, 1, -1),
        ("lookup_rtti1_fail", True,  True,  True,  0, 0, 42,  "ok",    1, 1, 0, -1),
        ("lookup_flag18_0",   True,  True,  True,  0, 0, 42,  "f18_0", 1, 1, 1, -1),
        ("lookup_empty_list", True,  True,  True,  1, 0, 77,  "empty", 1, 1, 1, -1),
        ("lookup_match_0",    True,  True,  True,  0, 0, 88,  "list",  1, 1, 1,  0),
        ("lookup_match_1",    True,  True,  True,  1, 1, 99,  "list",  1, 1, 1,  1),
        ("lookup_no_match",   True,  True,  True,  0, 0, 100, "list",  1, 1, 1, -1),
        ("guards_uninit_acq1",True,  True,  True,  0, 0, 101, "list",  0, 0, 1,  1),
        ("guards_uninit_acq0",True,  True,  True,  1, 0, 102, "list",  2, 2, 1,  0),
    ]

    for (name, has_cloth, has_actor, has_c60, f33b, f33c, id2f8,
         lmode, g1_mode, g2_mode, rtti1, rtti2_idx) in cases:
        r.zero_heap(0, 0x10000)
        r.wr64(0x042d1610, guard1)
        r.wr64(0x042d1618, ti1_slot)
        r.wr64(0x042d1a48, guard2)
        r.wr64(0x042d1a50, ti2_slot)
        r.wr64(0x042d0520, 0x03800000)
        r.wr64(0x042d15f0, 0x03900000)

        r.wr8(guard1, 1 if g1_mode == 1 else 0)
        r.wr8(guard2, 1 if g2_mode == 1 else 0)
        r.wr64(ti1_slot, 0x11110000)
        r.wr64(ti2_slot, 0x22220000)

        r.wr64(comp + 0x288, cloth if has_cloth else 0)
        r.wr64(comp + 0x48,  actor if has_actor else 0)
        r.wr8(comp + 0x33b,  f33b)
        r.wr8(comp + 0x33c,  f33c)
        r.wr32(comp + 0x2f8, id2f8)

        r.wr64(actor + 0x60,  comp60 if has_c60 else 0)
        r.wr32(actor + 0x230, 0x55AA1234)
        r.wr64(comp60 + 0x8a8, 0x0640BEEF)

        # Target actor + intrusive component list (offset 0x20 inside node)
        r.wr64(t_actor, t_vt)
        r.wr64(t_vt + 0x20, STUB_RTTI_20)
        r.wr64(t_actor + 0x60, t_comp60)
        r.wr64(t_comp60, t_c60_vt)
        r.wr64(t_c60_vt + 0x160, STUB_COMP60_160)

        r.wr64(node1, node_vt)
        r.wr64(node2, node_vt)
        r.wr64(node_vt + 0x10, STUB_RTTI_10)
        r.wr64(node1 + 0x288, 0x06401111)
        r.wr64(node2 + 0x288, 0x06402222)

        head = t_actor + 0xa8
        off_bc = 0x20
        r.wr32(t_actor + 0xbc, off_bc)
        if lmode == "empty":
            r.wr64(t_actor + 0xb0, head)
        else:
            r.wr64(t_actor + 0xb0, node1 + off_bc)
            r.wr64(node1 + off_bc + 8, node2 + off_bc)
            r.wr64(node2 + off_bc + 8, head)

        def handler(side, ctx, addr, log):
            if addr == ADDR_0103FEF0:
                out_p = r.get_x(side, ctx, 0)
                id_p  = r.get_x(side, ctx, 1)
                a2_p  = r.get_x(side, ctx, 2)
                w3    = r.get_x(side, ctx, 3) & 0xFFFFFFFF
                log.append(("0103fef0", r.rd32_side(side, ctx, id_p), r.rd32_side(side, ctx, a2_p), w3))
                if lmode == "null":
                    r.wr64_side(side, ctx, out_p, 0)
                    r.wr8_side(side, ctx, out_p + 8, 0)
                    r.wr8_side(side, ctx, out_p + 10, 0)
                else:
                    r.wr64_side(side, ctx, out_p, t_actor)
                    r.wr8_side(side, ctx, out_p + 8, 0 if lmode == "f18_0" else 1)
                    r.wr8_side(side, ctx, out_p + 10, 1)
            elif addr == ADDR_CXA_ACQ:
                gp = r.get_x(side, ctx, 0)
                acq = 0 if (g1_mode == 2 or g2_mode == 2) else 1
                log.append(("cxa_acq", gp, acq))
                r.set_x(side, ctx, 0, acq)
            elif addr == ADDR_CXA_REL:
                gp = r.get_x(side, ctx, 0)
                r.wr8_side(side, ctx, gp, 1)
                log.append(("cxa_rel", gp))
            elif addr == STUB_RTTI_20:
                log.append(("rtti20", r.get_x(side, ctx, 0), r.get_x(side, ctx, 1)))
                r.set_x(side, ctx, 0, rtti1)
            elif addr == STUB_RTTI_10:
                obj = r.get_x(side, ctx, 0)
                ti  = r.get_x(side, ctx, 1)
                match = (rtti2_idx == 0 and obj == node1) or (rtti2_idx == 1 and obj == node2)
                log.append(("rtti10", obj, ti, 1 if match else 0))
                r.set_x(side, ctx, 0, 1 if match else 0)
            elif addr == STUB_COMP60_160:
                log.append(("c60_160", r.get_x(side, ctx, 0), r.get_x(side, ctx, 1)))
            elif addr == ADDR_02F5FB80:
                log.append((
                    "02f5fb80",
                    r.get_x(side, ctx, 0),
                    r.get_x(side, ctx, 1),
                    r.get_x(side, ctx, 2),
                    r.get_x(side, ctx, 3),
                    r.get_s_bits(side, ctx, 0),
                ))

        r.run_and_check(
            ADDR_010317F0, "hle_game_010317f0",
            x_regs={0: comp},
            check_ranges=[(comp, 0x350), (g_area, 0x40)],
            handler=handler,
            label=f"010317f0:{name}",
        )
    print(f"  [OK] {len(cases)} cases passed")


# ============================================================================
# 2. Tests for 0x01030fe0 (ClothComponent::calcPhase2)
# ============================================================================
def test_01030fe0(r: DualRunner):
    print("Testing 0x01030fe0 (ClothComponent::calcPhase2)...")
    comp    = HEAP_BASE + 0x0000
    cloth   = HEAP_BASE + 0x1000
    actor   = HEAP_BASE + 0x2000
    comp60  = HEAP_BASE + 0x3000
    comp68  = HEAP_BASE + 0x4000
    weather = HEAP_BASE + 0x10000  # needs +0x65400!
    g_area  = HEAP_BASE + 0x80000

    w_slot    = g_area + 0x000
    zv_addr   = g_area + 0x010
    sc_addr   = g_area + 0x020
    tbl_addr  = g_area + 0x100
    zmgr_slot = g_area + 0x400

    cases = [
        # (name, x1, bit4, has_cloth, scale, has_298, w_on, scene, sc_bits, has_c60, q_hit, q_val, f338)
        ("x1_null",           0, 1, True,  (1.0, 1.0, 1.0), True,  1, 5,  0x2, True,  1, 2.5,  1),
        ("bit4_zero",         1, 0, True,  (1.0, 1.0, 1.0), True,  1, 5,  0x2, True,  1, 2.5,  1),
        ("null_cloth",        1, 1, False, (1.0, 1.0, 1.0), True,  1, 5,  0x2, True,  1, 2.5,  1),
        ("unity_no_298",      1, 1, True,  (1.0, 1.0, 1.0), False, 1, 5,  0x2, True,  0, 0.0,  1),
        ("nonunity_x",        1, 1, True,  (1.001, 1.0, 1.0), False, 1, 5, 0x2, True, 0, 0.0,  1),
        ("nonunity_y",        1, 1, True,  (1.0, 0.999, 1.0), False, 1, 5, 0x2, True, 0, 0.0,  1),
        ("nonunity_z",        1, 1, True,  (1.0, 1.0, 1.0002), False, 1, 5, 0x2, True, 0, 0.0, 1),
        ("nonunity_nan",      1, 1, True,  (float("nan"), 1.0, 1.0), False, 1, 5, 0x2, True, 0, 0.0, 1),
        ("wind_scene_off",    1, 1, True,  (1.0, 1.0, 1.0), True,  1, -1, 0x0, True,  0, 0.0,  1),
        ("wind_scene_on_hit", 1, 1, True,  (1.0, 1.0, 1.0), True,  1, 5,  0x2, True,  1, 3.25, 1),
        ("wind_hit_clamp_hi", 1, 1, True,  (1.0, 1.0, 1.0), True,  1, 5,  0x2, True,  1, 12.5, 1),
        ("wind_hit_clamp_lo", 1, 1, True,  (1.0, 1.0, 1.0), True,  0, 5,  0x2, True,  1, -2.5, 1),
        ("wind_f338_zero",    1, 1, True,  (1.0, 1.0, 1.0), True,  1, 5,  0x2, True,  1, 4.75, 0),
        ("wind_no_comp60",    1, 1, True,  (1.0, 1.0, 1.0), True,  1, 5,  0x2, False, 0, 0.0,  1),
        ("wind_q_miss",       1, 1, True,  (1.0, 1.0, 1.0), True,  1, 5,  0x2, True,  0, 0.0,  1),
        ("wind_q_nan",        1, 1, True,  (1.0, 1.0, 1.0), True,  1, 5,  0x2, True,  1, float("nan"), 1),
        ("wind_q_inf",        1, 1, True,  (1.0, 1.0, 1.0), True,  1, 5,  0x2, True,  1, float("inf"), 1),
    ]

    for (name, x1, bit4, has_cloth, sc, has_298, w_on, scene, sc_bits,
         has_c60, q_hit, q_val, f338) in cases:
        r.zero_heap(0, 0x82000)
        r.wr64(0x042d1a38, w_slot)
        r.wr64(w_slot, weather)
        r.wr64(0x042d06b0, zv_addr)
        r.wrf32(zv_addr + 0, 0.125)
        r.wrf32(zv_addr + 4, -0.25)
        r.wrf32(zv_addr + 8, 0.5)
        r.wr64(0x042d7b20, sc_addr)
        r.wr16(sc_addr, scene & 0xFFFF)
        r.wr64(0x042ffd10, tbl_addr)
        if 0 <= scene < 0xb4:
            r.wr32(tbl_addr + scene * 4, sc_bits)
        r.wr64(0x042d1a40, zmgr_slot)
        r.wr64(zmgr_slot, 0x06409999)

        r.wr64(comp + 0x48,  actor)
        r.wr64(comp + 0x288, cloth if has_cloth else 0)
        r.wr64(comp + 0x298, 0x06407777 if has_298 else 0)
        r.wrf32(comp + 0x32c, 1.5)
        r.wrf32(comp + 0x330, -2.25)
        r.wrf32(comp + 0x334, 3.75)
        r.wr8(comp + 0x338, f338)
        r.wr8(comp + 0x33b, 0)
        r.wr8(comp + 0x33c, 0)
        r.wr32(comp + 0x2f8, 0)  # keep nested 0x010317f0 fast path clean

        r.wr32(actor + 0x248, (1 << 4) if bit4 else 0)
        r.wr64(actor + 0x68, comp68)
        r.wr64(actor + 0x60, comp60 if has_c60 else 0)
        r.wr32(cloth + 0x48, 0x00020005 if (sc[0] == 1.0) else 0x00000005)

        r.wrf32(comp68 + 0x2a0, sc[0])
        r.wrf32(comp68 + 0x2a4, sc[1])
        r.wrf32(comp68 + 0x2a8, sc[2])
        r.wrf32(comp68 + 0x278, 10.0)
        r.wrf32(comp68 + 0x27c, 20.0)
        r.wrf32(comp68 + 0x280, 30.0)

        r.wrf32(comp60 + 0x91c, -1.0)
        r.wrf32(comp60 + 0x920, -2.5)
        r.wrf32(comp60 + 0x924, -0.5)
        r.wrf32(comp60 + 0x928,  3.0)
        r.wrf32(comp60 + 0x92c,  7.5)
        r.wrf32(comp60 + 0x930,  1.5)
        r.wr64(comp60 + 0x8a8, 0x0640AAAA)

        r.wrf32(weather + 0x653c0, 0.6)
        r.wrf32(weather + 0x653c4, 0.2)
        r.wrf32(weather + 0x653c8, -0.8)
        r.wr8(weather + 0x653ec, w_on)
        r.wrf32(weather + 0x653e0, 4.5)

        def handler(side, ctx, addr, log):
            if addr == ADDR_010B2730:
                mgr = r.get_x(side, ctx, 0)
                pos_p = r.get_x(side, ctx, 1)
                st_p  = r.get_x(side, ctx, 2)
                rad_b = r.get_s_bits(side, ctx, 0)
                pos_bytes = r.rd_side(side, ctx, pos_p, 12)
                hdr_bytes = r.rd_side(side, ctx, st_p, 0x30)
                tail_bytes = r.rd_side(side, ctx, st_p + 0x320, 0x18)
                log.append(("010b2730", mgr, rad_b, pos_bytes, hdr_bytes, tail_bytes))
                if q_hit:
                    # write wind vector + strength into st_p + 0x320..0x334 (== sp+0x328..0x33c)
                    r.wr_side(side, ctx, st_p + 0x320, struct.pack("<fff", 1.25, -0.5, 2.0))
                    r.wr_side(side, ctx, st_p + 0x330, struct.pack("<f", q_val))
                r.set_x(side, ctx, 0, q_hit)
            elif addr == ADDR_02F5FB90:
                vec_p = r.get_x(side, ctx, 1)
                vec_b = r.rd_side(side, ctx, vec_p, 12)
                log.append(("02f5fb90", r.get_x(side, ctx, 0), vec_b, r.get_x(side, ctx, 2)))
            elif addr == ADDR_02F5FB80:
                log.append((
                    "02f5fb80",
                    r.get_x(side, ctx, 0),
                    r.get_x(side, ctx, 1),
                    r.get_x(side, ctx, 2),
                    r.get_x(side, ctx, 3),
                    r.get_s_bits(side, ctx, 0),
                ))

        r.run_and_check(
            ADDR_01030FE0, "hle_game_01030fe0",
            x_regs={0: comp, 1: x1},
            check_ranges=[(comp, 0x350), (cloth, 0x80)],
            handler=handler,
            label=f"01030fe0:{name}",
        )
    print(f"  [OK] {len(cases)} cases passed")


# ============================================================================
# 3. Tests for 0x017cbe60 (AttachModelComponent::syncTransform)
# ============================================================================
def test_017cbe60(r: DualRunner):
    print("Testing 0x017cbe60 (AttachModelComponent::syncTransform)...")
    comp     = HEAP_BASE + 0x0000
    s_actor  = HEAP_BASE + 0x1000
    s_c60    = HEAP_BASE + 0x1400
    s_c68    = HEAP_BASE + 0x1800
    s_c68_vt = HEAP_BASE + 0x1c00
    t_actor  = HEAP_BASE + 0x2000
    t_c60    = HEAP_BASE + 0x2400
    t_c68    = HEAP_BASE + 0x2800
    mdl_src  = HEAP_BASE + 0x3000
    mdl_dst  = HEAP_BASE + 0x3400
    arr_src  = HEAP_BASE + 0x3800
    arr_dst  = HEAP_BASE + 0x3900
    slot1    = HEAP_BASE + 0x3a00
    slot2    = HEAP_BASE + 0x3a20
    slot3    = HEAP_BASE + 0x3a40
    unit1    = HEAP_BASE + 0x3b00
    unit2    = HEAP_BASE + 0x3c00
    unit3    = HEAP_BASE + 0x3d00
    u_vt     = HEAP_BASE + 0x3e00
    mdl_cb   = HEAP_BASE + 0x3f00
    mdl_cbvt = HEAP_BASE + 0x3f80
    u_arr48  = HEAP_BASE + 0x4000

    rng = random.Random(23017)

    cases = [
        ("dd1_0_no_mdl_no_t", False, False, False, 0, False),
        ("dd1_0_mdl_no_cb",   False, True,  False, 2, False),
        ("dd1_0_mdl_with_cb", False, True,  True,  3, False),
        ("dd1_1_full_pos",    True,  True,  True,  2, True),
        ("dd1_1_neg_zero",    True,  True,  False, 1, True),
        ("dd1_1_rand_1",      True,  True,  True,  0, True),
        ("dd1_1_rand_2",      True,  True,  False, 4, True),
    ]

    for (name, dd1, has_dst_mdl, has_cb, cnt40, has_target) in cases:
        r.zero_heap(0, 0x5000)
        r.wr64(comp + 0x48, s_actor)
        r.wr32(comp + 0x948, 0 if has_target else 123)
        r.wr8(comp + 0xdb0, 1)
        r.wr8(comp + 0xdd1, 1 if dd1 else 0)
        r.wr16(comp + 0xdb4, 0)
        r.wr16(comp + 0xdb6, 7)
        r.wr16(comp + 0xdb8, 1)
        r.wr16(comp + 0xdba, 12)
        r.wr16(comp + 0xdbc, 0)
        r.wr16(comp + 0xdbe, 3)
        r.wr64(comp + 0xdc0, mdl_src)
        r.wr64(comp + 0xdc8, mdl_dst if has_dst_mdl else 0)

        r.wr32(s_actor + 0x230, 0x777)
        r.wr32(s_actor + 0x234, 0x888)
        r.wr64(s_actor + 0x60, s_c60)
        r.wr64(s_actor + 0x68, s_c68)
        r.wr64(s_c60 + 0x8a8, 0x06401111)
        r.wr64(s_c68, s_c68_vt)
        r.wr64(s_c68_vt + 0x100, STUB_V100)
        r.wr64(s_c68_vt + 0x148, STUB_V148)

        r.wr64(t_actor + 0x60, t_c60)
        r.wr64(t_actor + 0x68, t_c68)
        r.wr64(t_c60 + 0x8a8, 0x06402222)
        r.wrf32(t_c68 + 0x2a0, 1.25)
        r.wrf32(t_c68 + 0x2a4, 2.5)
        r.wrf32(t_c68 + 0x2a8, 0.75)

        r.wr64(mdl_src + 0x38, arr_src)
        r.wr64(arr_src + 0, slot1)
        r.wr64(arr_src + 8, slot2)
        r.wr64(slot1, unit1)
        r.wr64(slot2, unit2)
        r.wr64(unit1, u_vt)
        r.wr64(unit2, u_vt)
        r.wr64(unit3, u_vt)
        r.wr64(u_vt + 0x60, STUB_UNIT_V60)
        r.wr64(u_vt + 0x48, STUB_UNIT_V48)

        r.wr64(mdl_dst + 0x38, arr_dst)
        r.wr64(arr_dst + 0, slot3)
        r.wr64(slot3, unit3)
        r.wr64(mdl_dst + 0x58, mdl_cb if has_cb else 0)
        r.wr64(mdl_cb, mdl_cbvt)
        r.wr64(mdl_cbvt + 8, STUB_MDL_CB8)
        r.wr64(mdl_cbvt + 0x10, STUB_MDL_CB10)
        r.wr32(mdl_dst + 0x40, cnt40)
        r.wr64(mdl_dst + 0x48, u_arr48)
        for i in range(cnt40):
            r.wr64(u_arr48 + i * 8, 0x0640C000 + i * 0x10)
        r.wr8(mdl_dst + 0x280, 0xFF)

        if name == "dd1_1_neg_zero":
            mat1 = [-0.0, 0.0, -0.0, 0.0,  0.0, -0.0, 0.0, -0.0,  -0.0, 0.0, -0.0, 0.0]
            mat2 = [0.0, -0.0, 0.0, -0.0,  -0.0, 0.0, -0.0, 0.0,  0.0, -0.0, 0.0, -0.0]
        else:
            mat1 = [rng.uniform(-5.0, 5.0) for _ in range(12)]
            mat2 = [rng.uniform(-5.0, 5.0) for _ in range(12)]

        def handler(side, ctx, addr, log):
            if addr == ADDR_0103FEF0:
                out_p = r.get_x(side, ctx, 0)
                id_p  = r.get_x(side, ctx, 1)
                a2_p  = r.get_x(side, ctx, 2)
                log.append(("0103fef0", r.rd32_side(side, ctx, id_p), r.rd32_side(side, ctx, a2_p)))
                if has_target:
                    r.wr64_side(side, ctx, out_p, t_actor)
                    r.wr8_side(side, ctx, out_p + 8, 1)
                    r.wr8_side(side, ctx, out_p + 10, 1)
                else:
                    r.wr64_side(side, ctx, out_p, 0)
            elif addr == STUB_V100:
                log.append(("v100", r.get_x(side, ctx, 0), r.get_x(side, ctx, 1)))
            elif addr == STUB_V148:
                log.append(("v148", r.get_x(side, ctx, 0), r.get_x(side, ctx, 1)))
            elif addr == ADDR_026681B0:
                log.append(("026681b0", r.get_x(side, ctx, 0), r.get_x(side, ctx, 1),
                            r.get_x(side, ctx, 2), r.get_x(side, ctx, 3)))
            elif addr == ADDR_017CBCC0:
                log.append(("017cbcc0", r.get_x(side, ctx, 0)))
            elif addr == STUB_UNIT_V60:
                u   = r.get_x(side, ctx, 0)
                mp  = r.get_x(side, ctx, 1)
                vp  = r.get_x(side, ctx, 2)
                bn  = r.get_x(side, ctx, 3) & 0xFFFFFFFF
                log.append(("unit_v60", u, bn))
                mvals = mat1 if u == unit1 else mat2
                r.wr_side(side, ctx, mp, struct.pack("<12f", *mvals))
                r.wr_side(side, ctx, vp, struct.pack("<3f", 1.0, 2.0, 3.0))
            elif addr == STUB_UNIT_V48:
                u   = r.get_x(side, ctx, 0)
                mp  = r.get_x(side, ctx, 1)
                vp  = r.get_x(side, ctx, 2)
                bn  = r.get_x(side, ctx, 3) & 0xFFFFFFFF
                mat_bytes = r.rd_side(side, ctx, mp, 48)
                vec_bytes = r.rd_side(side, ctx, vp, 12)
                log.append(("unit_v48", u, bn, mat_bytes, vec_bytes))
            elif addr == STUB_MDL_CB8:
                log.append(("mdl_cb8", r.get_x(side, ctx, 0), r.get_x(side, ctx, 1)))
            elif addr == STUB_MDL_CB10:
                log.append(("mdl_cb10", r.get_x(side, ctx, 0), r.get_x(side, ctx, 1)))
            elif addr == ADDR_02AB7990:
                log.append(("02ab7990", r.get_x(side, ctx, 0), r.get_x(side, ctx, 1)))

        r.run_and_check(
            ADDR_017CBE60, "hle_game_017cbe60",
            x_regs={0: comp},
            check_ranges=[(comp, 0xde0), (s_c68, 0x300), (mdl_dst, 0x290)],
            handler=handler,
            label=f"017cbe60:{name}",
        )

    # Extra 0-ULP test exercising REAL ARM64 0x02ad7820 (vfn_60) & 0x02ad76c0 (vfn_48) vs our inlined fast-paths!
    skel1 = HEAP_BASE + 0x4100; barr1 = HEAP_BASE + 0x4200
    skel2 = HEAP_BASE + 0x4500; barr2 = HEAP_BASE + 0x4600
    skel3 = HEAP_BASE + 0x4900; barr3 = HEAP_BASE + 0x4A00
    r.zero_heap(0, 0x5000)
    r.wr64(comp + 0x48, s_actor)
    r.wr32(comp + 0x948, 123)
    r.wr8(comp + 0xdb0, 1); r.wr8(comp + 0xdd0, 1); r.wr8(comp + 0xdd1, 1)
    r.wr16(comp + 0xdb4, 0); r.wr16(comp + 0xdb6, 1)
    r.wr16(comp + 0xdb8, 1); r.wr16(comp + 0xdba, 2)
    r.wr16(comp + 0xdbc, 0); r.wr16(comp + 0xdbe, 1)
    r.wr64(comp + 0xdc0, mdl_src); r.wr64(comp + 0xdc8, mdl_dst)
    r.wr64(s_actor + 0x60, s_c60); r.wr64(s_actor + 0x68, s_c68)
    r.wr64(s_c68, s_c68_vt); r.wr64(s_c68_vt + 0x100, STUB_V100); r.wr64(s_c68_vt + 0x148, STUB_V148)
    r.wr64(mdl_src + 0x38, arr_src); r.wr64(arr_src, slot1); r.wr64(arr_src + 8, slot2)
    r.wr64(slot1, unit1); r.wr64(slot2, unit2)
    r.wr64(mdl_dst + 0x38, arr_dst); r.wr64(arr_dst, slot3); r.wr64(slot3, unit3)
    r.wr64(unit1, u_vt); r.wr64(unit2, u_vt); r.wr64(unit3, u_vt)
    r.wr64(u_vt + 0x60, 0x02ad7820)  # REAL gsys::ModelNW::vfn_60!
    r.wr64(u_vt + 0x48, 0x02ad76c0)  # REAL gsys::ModelNW::vfn_48!
    r.wr64(unit1 + 0x110, skel1); r.wr64(skel1 + 0x18, barr1)
    r.wr64(unit2 + 0x110, skel2); r.wr64(skel2 + 0x18, barr2)
    r.wr64(unit3 + 0x110, skel3); r.wr64(skel3 + 0x18, barr3)
    r.wr32(barr3 + 0x60 + 0x00, 0xFF123456)
    for col in range(4):
        for row in range(3):
            r.wrf32(barr1 + 1 * 0x60 + 0x20 + col * 16 + row * 4, rng.uniform(-3.0, 3.0))
            r.wrf32(barr2 + 2 * 0x60 + 0x20 + col * 16 + row * 4, rng.uniform(-3.0, 3.0))
    for k in range(3):
        r.wrf32(barr1 + 1 * 0x60 + 0x10 + k * 4, 1.0 + k * 0.25)
        r.wrf32(barr2 + 2 * 0x60 + 0x10 + k * 4, 0.5 + k * 0.5)
    def fast_handler(side, ctx, addr, log):
        if addr == ADDR_0103FEF0:
            r.wr64_side(side, ctx, r.get_x(side, ctx, 0), 0)
            log.append(("0103fef0",))
        elif addr == ADDR_017CBCC0:
            log.append(("017cbcc0", r.get_x(side, ctx, 0)))
    r.run_and_check(
        ADDR_017CBE60, "hle_game_017cbe60",
        x_regs={0: comp},
        check_ranges=[(unit3, 0x2f0), (barr3, 0xc0), (mdl_dst, 0x290)],
        handler=fast_handler,
        label="017cbe60:real_02ad7820_02ad76c0_fastpath",
    )
    print(f"  [OK] {len(cases) + 1} cases passed (incl. real ARM64 02ad7820/02ad76c0 0-ULP parity!)")


# ============================================================================
# 3b. Tests for 0x017cbcc0 (AttachModelComponent::ensureBoneBinding)
# ============================================================================
def test_017cbcc0(main_img: bytes, lib):
    print("Testing 0x017cbcc0 (AttachModelComponent::ensureBoneBinding)...")
    # Dedicated Unicorn instance where 0x017cbcc0 is REAL unpatched ARM64 and its callees
    # (0x0103fef0, 0x017cc070, 0x02ab6ad0) are stubbed symmetrically!
    uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
    uc.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
    uc.mem_write(RET_LR, ARM64_RET_INSN)
    main_sz = max((len(main_img) + 0xFFF) & ~0xFFF, 0x04000000)
    uc.mem_map(MAIN_BASE, main_sz, UC_PROT_ALL)
    uc.mem_write(MAIN_BASE, main_img)
    uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
    uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)
    for a in (ADDR_0103FEF0, 0x017CC070, 0x02AB6AD0):
        uc.mem_write(a, ARM64_RET_INSN)

    arena = (ctypes.c_uint8 * ARENA_SIZE)()
    base_ptr = ctypes.addressof(arena)
    ctypes.memmove(base_ptr + MAIN_BASE, main_img, len(main_img))

    comp   = HEAP_BASE + 0x0000
    s_act  = HEAP_BASE + 0x1000
    s_c60  = HEAP_BASE + 0x1400
    t_act  = HEAP_BASE + 0x2000
    t_c60  = HEAP_BASE + 0x2400
    info_o = HEAP_BASE + 0x3000

    cases = [
        ("already_bound_fast", 1, 0, 0, False, False, (0x00010000, 0x00020000, 0x00030000)),
        ("dc0_null_lookup_fail", 0, 0, 0, False, True, (0, 0, 0)),
        ("dc8_null_fail", 0, 0x06405000, 0, False, False, (0, 0, 0)),
        ("full_valid_bones", 0, 0, 0, True, True, (0x00070000, 0x000C0001, 0x00030000)),
        ("invalid_w0_lo_ffff", 0, 0x06405000, 0x06406000, False, False, (0x00070000, 0x000C0001, 0x0003FFFF)),
        ("invalid_w0_hi_ffff", 0, 0x06405000, 0x06406000, False, False, (0x00070000, 0x000C0001, 0xFFFF0000)),
        ("invalid_db8_neg1", 0, 0x06405000, 0x06406000, False, False, (0x0007FFFF, 0x000C0001, 0x00030000)),
    ]
    passed = 0
    for (name, dd0, dc0, dc8, has_tgt, has_sc60, bone_rets) in cases:
        zero_b = b"\x00" * 0x4000
        uc.mem_write(HEAP_BASE, zero_b)
        ctypes.memset(base_ptr + HEAP_BASE, 0, 0x4000)

        def wr64(va, v):
            b = struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF)
            uc.mem_write(va, b); ctypes.memmove(base_ptr + va, b, 8)
        def wr32(va, v):
            b = struct.pack("<I", v & 0xFFFFFFFF)
            uc.mem_write(va, b); ctypes.memmove(base_ptr + va, b, 4)
        def wr8(va, v):
            b = struct.pack("<B", v & 0xFF)
            uc.mem_write(va, b); ctypes.memmove(base_ptr + va, b, 1)

        wr64(comp + 0x48, s_act); wr32(comp + 0x948, 0x55)
        wr64(comp + 0xdc0, dc0); wr64(comp + 0xdc8, dc8); wr8(comp + 0xdd0, dd0)
        wr32(s_act + 0x230, 0x77); wr64(s_act + 0x60, s_c60 if has_sc60 else 0)
        wr64(s_c60 + 0x8a8, 0x06406000)
        wr64(t_act + 0x60, t_c60); wr64(t_c60 + 0x8a8, 0x06405000)
        wr64(info_o + 0x08, 0x03900100); wr64(info_o + 0x10, 0x03900200)

        uc_log, c_log = [], []
        uc_bi, c_bi = [0], [0]
        def _do(addr, log, bi, gx, sx, rd, wr):
            if addr == ADDR_0103FEF0:
                log.append(("fef0", struct.unpack("<I", rd(gx(1), 4))[0], struct.unpack("<I", rd(gx(2), 4))[0]))
                if has_tgt:
                    wr(gx(0), struct.pack("<QBBB", t_act, 1, 1, 1))
                else:
                    wr(gx(0), struct.pack("<QBBB", 0, 0, 0, 0))
            elif addr == 0x017CC070:
                log.append(("c070",))
                sx(0, info_o)
            elif addr == 0x02AB6AD0:
                sp_ss = gx(1)
                idx = bi[0]; bi[0] += 1
                log.append(("6ad0", gx(0), struct.unpack("<Q", rd(sp_ss + 8, 8))[0]))
                sx(0, bone_rets[idx])

        def _uc_hk(u, address, size, ud):
            if address in (ADDR_0103FEF0, 0x017CC070, 0x02AB6AD0):
                _do(address, uc_log, uc_bi,
                    lambda r: u.reg_read([UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2][r]),
                    lambda r, v: u.reg_write([UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2][r], v),
                    lambda a, n: bytes(u.mem_read(a, n)),
                    lambda a, b: u.mem_write(a, b))

        hk = uc.hook_add(UC_HOOK_CODE, _uc_hk)
        sp_init = STACK_BASE + STACK_SIZE - 0x400
        uc.reg_write(UC_ARM64_REG_SP, sp_init)
        uc.reg_write(UC_ARM64_REG_X30, RET_LR)
        uc.reg_write(UC_ARM64_REG_X0, comp)
        uc.emu_start(ADDR_017CBCC0, RET_LR, timeout=5_000_000)
        uc.hook_del(hk)

        cpu = Cpu()
        cpu.mem = base_ptr; cpu.sp = sp_init; cpu.x[30] = RET_LR; cpu.x[0] = comp
        def _c_cb(cp, addr):
            c = cp.contents
            _do(addr, c_log, c_bi,
                lambda r: int(c.x[r]),
                lambda r, v: setattr(c.x, str(r), v) if False else c.x.__setitem__(r, v & 0xFFFFFFFFFFFFFFFF),
                lambda a, n: ctypes.string_at(base_ptr + a, n),
                lambda a, b: ctypes.memmove(base_ptr + a, b, len(b)))
        cb_ref = GUEST_CALL_CB(_c_cb)
        lib.test_set_guest_callback(cb_ref)
        lib.hle_game_017cbcc0(ctypes.byref(cpu))

        assert cpu.sp == sp_init and cpu.x[30] == RET_LR
        assert c_log == uc_log, f"[017cbcc0:{name}] log mismatch: C={c_log} UC={uc_log}"
        ub = bytes(uc.mem_read(comp + 0xdb0, 0x28))
        cb = ctypes.string_at(base_ptr + comp + 0xdb0, 0x28)
        assert ub == cb, f"[017cbcc0:{name}] RAM mismatch: C={cb.hex()} UC={ub.hex()}"
        passed += 1
    print(f"  [OK] {passed} cases passed")
    return passed


def test_wave_j_e3_attach_static():
    """Wave J J2-E.3: Bit-exact stationary AttachModelComp skips 0x02ab78e0 + 0x02ab7f90."""
    harness_c = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"

extern void hle_game_017cbe60(Cpu *c);
extern void hle_game_01044020(Cpu *c);
extern void hle_game_01030fe0(Cpu *c);
extern void hle_game_010317f0(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

static uint32_t g_static_mc = 0u;
static bool     g_throttle_attach = false;
static bool     g_will_skip_cloth = false;
static uint32_t g_mc_hint_seen = 0u;
static uint32_t g_mc_hint_last = 0u;
static uint32_t g_calls_7990 = 0u;
static uint32_t g_calls_7f90 = 0u;
static uint32_t g_calls_55a0 = 0u;
static uint32_t g_calls_wind = 0u;
static uint32_t g_calls_fb90 = 0u;
static uint32_t g_calls_fb80 = 0u;

void acnh_perf_mark_attach_model_static(uint32_t mc_va) { g_static_mc = mc_va; }
bool acnh_perf_last_msync_was_t1_static(uint32_t mc_va) {
    if (g_static_mc != 0u && g_static_mc == mc_va) { g_static_mc = 0u; return true; }
    return false;
}
bool acnh_perf_should_throttle_attach_model(const uint8_t *mem, uint32_t mc_va, uint32_t parent_mc_va) {
    (void)mem; (void)mc_va; (void)parent_mc_va;
    return g_throttle_attach;
}
bool acnh_perf_will_skip_phive_cloth(const uint8_t *mem, uint64_t cloth_obj, uint64_t mc_obj) {
    (void)mem; (void)cloth_obj; (void)mc_obj;
    return g_will_skip_cloth;
}
void acnh_perf_set_phive_cloth_mc_hint(uint32_t mc_va) {
    if (mc_va != 0u) g_mc_hint_seen = mc_va;
    g_mc_hint_last = mc_va;
}

void guest_call(Cpu *c, uint64_t addr) {
    if (addr == 0x0103fef0ull) {
        le_st64(c->mem + (uint32_t)c->x[0], 0ull);
    } else if (addr == 0x017cbcc0ull) {
        // already bound (dd0 == 1)
    } else if (addr == 0x02ab7990ull) {
        g_calls_7990++;
    } else if (addr == 0x02ab7f90ull) {
        g_calls_7f90++;
    } else if (addr == 0x010455a0ull) {
        g_calls_55a0++;
    } else if (addr == 0x017cbe60ull) {
        hle_game_017cbe60(c);
    } else if (addr == 0x010317f0ull) {
        hle_game_010317f0(c);
    } else if (addr == 0x010b2730ull) {
        g_calls_wind++;
        c->x[0] = 0ull;
    } else if (addr == 0x02f5fb90ull) {
        g_calls_fb90++;
    } else if (addr == 0x02f5fb80ull) {
        g_calls_fb80++;
    }
}

int main(void) {
    uint8_t *mem = (uint8_t *)calloc(1, 0x06500000u);
    assert(mem != NULL);
    g_guest_base = mem;

    uint32_t mc      = 0x06401000u;
    uint32_t mc_vt   = 0x06402000u;
    uint32_t actor   = 0x06402400u;
    uint32_t c68     = 0x06402800u;
    uint32_t mdl_src = 0x06403000u;
    uint32_t mdl_dst = 0x06403400u;
    uint32_t arr_s   = 0x06403800u;
    uint32_t arr_d   = 0x06403900u;
    uint32_t sl1 = 0x06403a00u, sl2 = 0x06403a20u, sl3 = 0x06403a40u;
    uint32_t u1 = 0x06404000u, u2 = 0x06404400u, u3 = 0x06404800u;
    uint32_t u_vt = 0x06404c00u;
    uint32_t sk1 = 0x06405000u, b1 = 0x06405100u;
    uint32_t sk2 = 0x06405400u, b2 = 0x06405500u;
    uint32_t sk3 = 0x06405800u, b3 = 0x06405900u;

    le_st64(mem + mc, mc_vt);
    le_st64(mem + mc_vt + 0x1b8u, 0x01044c70ull);
    le_st64(mem + mc_vt + 0x1c0u, 0x017cbe60ull);
    le_st64(mem + mc_vt + 0x1d0u, 0x010455a0ull);
    le_st64(mem + mc + 0x48u, actor);
    le_st32(mem + mc + 0x170u, 0xffffffffu);
    le_st64(mem + mc + 0x8a8u, mdl_dst);
    le_st32(mem + mc + 0x948u, 1u);
    le_st8(mem + mc + 0xdb0u, 1u);
    le_st8(mem + mc + 0xdd0u, 1u);
    le_st8(mem + mc + 0xdd1u, 1u);
    le_st16(mem + mc + 0xdb4u, 0u); le_st16(mem + mc + 0xdb6u, 0u);
    le_st16(mem + mc + 0xdb8u, 1u); le_st16(mem + mc + 0xdbau, 0u);
    le_st16(mem + mc + 0xdbcu, 0u); le_st16(mem + mc + 0xdbeu, 0u);
    le_st64(mem + mc + 0xdc0u, mdl_src);
    le_st64(mem + mc + 0xdc8u, mdl_dst);
    le_st32(mem + mc + 0xd50u, 0u);
    le_st64(mem + actor + 0x68u, c68);

    le_st64(mem + mdl_src + 0x38u, arr_s); le_st64(mem + arr_s, sl1); le_st64(mem + arr_s + 8u, sl2);
    le_st64(mem + sl1, u1); le_st64(mem + sl2, u2);
    le_st64(mem + mdl_dst + 0x38u, arr_d); le_st64(mem + arr_d, sl3); le_st64(mem + sl3, u3);
    le_st32(mem + mdl_dst + 0x40u, 1u); le_st64(mem + mdl_dst + 0x48u, arr_d);
    le_st8(mem + mdl_dst + 0x280u, 0u);

    le_st64(mem + u1, u_vt); le_st64(mem + u2, u_vt); le_st64(mem + u3, u_vt);
    le_st64(mem + u_vt + 0x60u, 0x02ad7820ull);
    le_st64(mem + u_vt + 0x48u, 0x02ad76c0ull);
    le_st64(mem + u1 + 0x110u, sk1); le_st64(mem + sk1 + 0x18u, b1);
    le_st64(mem + u2 + 0x110u, sk2); le_st64(mem + sk2 + 0x18u, b2);
    le_st64(mem + u3 + 0x110u, sk3); le_st64(mem + sk3 + 0x18u, b3);

    // Put identity rotation + translation on u1 & u2
    le_stf32(mem + b1 + 0x20u, 1.0f); le_stf32(mem + b1 + 0x34u, 1.0f); le_stf32(mem + b1 + 0x48u, 1.0f);
    le_stf32(mem + b1 + 0x50u, 2.0f);
    le_stf32(mem + b2 + 0x20u, 1.0f); le_stf32(mem + b2 + 0x34u, 1.0f); le_stf32(mem + b2 + 0x48u, 1.0f);
    le_stf32(mem + b2 + 0x50u, 3.0f);
    le_stf32(mem + b2 + 0x10u, 1.0f); le_stf32(mem + b2 + 0x14u, 1.0f); le_stf32(mem + b2 + 0x18u, 1.0f);

    // Frame 1: u3 is not yet synced (flags_2e0 == 0) -> MUST run full 0x02ab78e0 (7990) + 0x02ab7f90!
    Cpu cpu;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = mc;
    g_calls_7990 = 0u; g_calls_7f90 = 0u; g_calls_55a0 = 0u;
    hle_game_01044020(&cpu);
    assert(g_calls_7990 == 1u && g_calls_7f90 == 1u && g_calls_55a0 == 1u);
    assert(le_ldf32(mem + b3 + 0x50u) == 5.0f);

    // Simulate gsys having completed world matrix update on Frame 1: u3+0x2e0 = 0x02 (synced, !dirty_20)
    le_st8(mem + u3 + 0x2e0u, 0x02u);

    // Frame 2: Bit-exact stationary! MUST skip BOTH 0x02ab78e0 (7990) AND 0x02ab7f90, still run 0x010455a0!
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = mc;
    g_calls_7990 = 0u; g_calls_7f90 = 0u; g_calls_55a0 = 0u;
    hle_game_01044020(&cpu);
    assert(g_calls_7990 == 0u && g_calls_7f90 == 0u && g_calls_55a0 == 1u);

    // Frame 3: Perturb parent bone translation so output matrix (5.0f) changes by exactly 1 ULP -> MUST run full 7990 + 7f90!
    le_st32(mem + b2 + 0x50u, le_ld32(mem + b2 + 0x50u) + 2u);
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = mc;
    g_calls_7990 = 0u; g_calls_7f90 = 0u; g_calls_55a0 = 0u;
    hle_game_01044020(&cpu);
    assert(g_calls_7990 == 1u && g_calls_7f90 == 1u && g_calls_55a0 == 1u);
    assert(le_ld32(mem + b3 + 0x50u) == 0x40a00001u);

    // Wave L WL-P23-2a: When acnh_perf_should_throttle_attach_model() skips 0x017cbe60,
    // it MUST mark static via acnh_perf_mark_attach_model_static(x19) so 0x01044020 ALSO skips 0x02ab7f90!
    g_throttle_attach = true;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = mc;
    g_calls_7990 = 0u; g_calls_7f90 = 0u; g_calls_55a0 = 0u;
    hle_game_01044020(&cpu);
    assert(g_calls_7990 == 0u && g_calls_7f90 == 0u && g_calls_55a0 == 1u);
    g_throttle_attach = false;

    // Wave L WL-P23-2b: ClothComponent::calcPhase2 (0x01030fe0) skips wind FreeList + 0x010b2730 + 0x02f5fb90
    // when acnh_perf_will_skip_phive_cloth() is true (and wind config bound & not settle loop),
    // STILL calling 0x010317f0 -> 0x02f5fb80 with mc_hint set and cleared cleanly!
    uint32_t cl_comp = 0x06410000u;
    uint32_t cl_act  = 0x06410800u;
    uint32_t cl_c60  = 0x06411000u;
    uint32_t cl_c68  = 0x06411c00u;
    uint32_t cl_obj  = 0x06412000u;
    uint32_t cl_wcfg = 0x06412400u;
    uint32_t wthr_sl = 0x06412800u;
    uint32_t wthr_ob = 0x06413000u;
    uint32_t zero_v  = 0x06412900u;
    uint32_t scene_s = 0x06412940u;
    le_st64(mem + 0x042d1a38u, wthr_sl); le_st64(mem + wthr_sl, wthr_ob);
    le_st64(mem + 0x042d06b0u, zero_v);
    le_st64(mem + 0x042d7b20u, scene_s); le_st16(mem + scene_s, 0xffffu);
    le_st64(mem + 0x042d1a40u, wthr_sl);
    le_stf32(mem + 0x039d5b54u, 1e-4f); le_stf32(mem + 0x039d6270u, -1e-4f);
    le_stf32(mem + 0x039d4f84u, 1.0f / 30.0f);

    le_st64(mem + cl_comp + 0x48u, cl_act);
    le_st64(mem + cl_comp + 0x288u, cl_obj);
    le_st64(mem + cl_comp + 0x298u, cl_wcfg);
    le_st8(mem + cl_comp + 0x338u, 1u);
    le_st8(mem + cl_comp + 0x33bu, 0u);
    le_st8(mem + cl_comp + 0x33cu, 0u);
    le_st32(mem + cl_act + 0x248u, 0x10u);
    le_st64(mem + cl_act + 0x60u, cl_c60);
    le_st64(mem + cl_act + 0x68u, cl_c68);
    le_stf32(mem + cl_c68 + 0x2a0u, 1.0f);
    le_stf32(mem + cl_c68 + 0x2a4u, 1.0f);
    le_stf32(mem + cl_c68 + 0x2a8u, 1.0f);
    le_st64(mem + cl_c60 + 0x8a8u, mdl_dst);
    le_st64(mem + cl_obj + 0xc0u, cl_wcfg);

    // Case A: will_skip == true, wind cfg bound, not settle -> skips 0x010b2730 + 0x02f5fb90, still calls 0x02f5fb80!
    g_will_skip_cloth = true;
    g_calls_wind = g_calls_fb90 = g_calls_fb80 = 0u; g_mc_hint_seen = g_mc_hint_last = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = cl_comp; cpu.x[1] = 1ull;
    hle_game_01030fe0(&cpu);
    assert(g_calls_wind == 0u && g_calls_fb90 == 0u && g_calls_fb80 == 1u);
    assert(g_mc_hint_seen == cl_c60 && g_mc_hint_last == 0u);

    // Case B: will_skip == false -> runs full 0x010b2730 + 0x02f5fb90 + 0x02f5fb80!
    g_will_skip_cloth = false;
    g_calls_wind = g_calls_fb90 = g_calls_fb80 = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = cl_comp; cpu.x[1] = 1ull;
    hle_game_01030fe0(&cpu);
    assert(g_calls_wind == 1u && g_calls_fb90 == 1u && g_calls_fb80 == 1u);

    // Case C: will_skip == true BUT wind cfg changed ([cloth+0xc0] != [x19+0x298]) -> MUST run 0x02f5fb90!
    g_will_skip_cloth = true;
    le_st64(mem + cl_obj + 0xc0u, 0ull);
    g_calls_wind = g_calls_fb90 = g_calls_fb80 = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = cl_comp; cpu.x[1] = 1ull;
    hle_game_01030fe0(&cpu);
    assert(g_calls_wind == 1u && g_calls_fb90 == 1u && g_calls_fb80 == 1u);

    printf("  [PASS] Wave J J2-E.3 + Wave L WL-P23-2a/2b (static/throttled AttachModelComp + ClothComp wind-skip)\n");
    free(mem);
    return 0;
}
"""
    with tempfile.TemporaryDirectory(prefix="t23_wavej_test_") as td:
        hpath = Path(td) / "wavej_t23.c"
        binpath = Path(td) / "wavej_t23"
        hpath.write_text(harness_c)
        cmd = [
            "cc", "-O2", "-ffp-contract=off",
            "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-unused-function",
            "-DGAME_HOT_HLE_STANDALONE", "-DGAME_HOT_HLE_TEST_WAVE_I_HOOKS=1", "-DGAME_HOT_HLE_TEST_WAVE_J_HOOKS=1",
            f"-I{ROOT / 'runtime' / 'include'}",
            str(ROOT / "runtime" / "hle" / "game_hot_hle_t23_p1.c"),
            str(hpath), "-lm", "-o", str(binpath),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(binpath)], check=True)
    return 7


# ============================================================================
# 4. Tests for 0x01044020 (ModelComponent::calcPhase2)
# ============================================================================
def test_01044020(r: DualRunner):
    print("Testing 0x01044020 (ModelComponent::calcPhase2)...")
    mc      = HEAP_BASE + 0x0000
    mc_vt   = HEAP_BASE + 0x1000
    actor   = HEAP_BASE + 0x1400
    c68     = HEAP_BASE + 0x1800
    c68_vt  = HEAP_BASE + 0x1c00
    c68_alt = HEAP_BASE + 0x2000

    cases = [
        # (name, fn1b8, fn1c0, fn1d0, slot170, e0_ret, has_mdl, f8_ret)
        ("custom_1b8_1d0",       STUB_MC_1B8, STUB_MC_1C0, STUB_MC_1D0, 0xFFFFFFFF, 1, True,  1),
        ("4c70_stub1c0_455a0",   0x01044c70,  STUB_MC_1C0, ADDR_010455A0, 0xFFFFFFFF, 1, True, 1),
        ("4c70_slot_e0_eq1",     0x01044c70,  STUB_MC_1C0, ADDR_010455A0, 2,          1, True, 1),
        ("4c70_slot_e0_ne1",     0x01044c70,  STUB_MC_1C0, ADDR_010455A0, 3,          0, True, 1),
        ("4c70_null_mdl",        0x01044c70,  STUB_MC_1C0, ADDR_010455A0, 0xFFFFFFFF, 1, False, 1),
        ("4c70_595e0_59310_on",  0x01044c70,  0x010595e0,  0x01059310,    0xFFFFFFFF, 1, True, 1),
        ("4c70_595e0_59310_off", 0x01044c70,  0x010595e0,  0x01059310,    0xFFFFFFFF, 1, True, 0),
        ("4c70_595e0_59310_nom", 0x01044c70,  0x010595e0,  0x01059310,    0xFFFFFFFF, 1, False, 1),
        ("4c70_17cbe60_nested",  0x01044c70,  ADDR_017CBE60, ADDR_010455A0, 0xFFFFFFFF, 1, True, 1),
    ]

    for (name, fn1b8, fn1c0, fn1d0, slot170, e0_ret, has_mdl, f8_ret) in cases:
        r.zero_heap(0, 0x3000)
        r.wr64(mc, mc_vt)
        r.wr64(mc_vt + 0x1b8, fn1b8)
        r.wr64(mc_vt + 0x1c0, fn1c0)
        r.wr64(mc_vt + 0x1d0, fn1d0)
        r.wr64(mc_vt + 0x0f8, STUB_MC_F8)

        r.wr64(mc + 0x48, actor)
        r.wr32(mc + 0x170, slot170)
        r.wr64(mc + 0x8a8, 0x06405555 if has_mdl else 0)
        r.wr32(mc + 0x8f8, 0x000000FF)

        r.wr64(actor + 0x68, c68)
        r.wr64(c68, c68_vt)
        r.wr64(c68_vt + 0xe0, STUB_C68_E0)
        r.wr64(c68_vt + 0xe8, STUB_C68_E8)

        def handler(side, ctx, addr, log):
            if addr == STUB_MC_1B8:
                log.append(("mc_1b8", r.get_x(side, ctx, 0)))
            elif addr == STUB_MC_1C0:
                log.append(("mc_1c0", r.get_x(side, ctx, 0), r.get_x(side, ctx, 1)))
            elif addr == STUB_MC_1D0:
                log.append(("mc_1d0", r.get_x(side, ctx, 0)))
            elif addr == STUB_C68_E0:
                log.append(("c68_e0", r.get_x(side, ctx, 0)))
                r.set_x(side, ctx, 0, e0_ret)
            elif addr == STUB_C68_E8:
                log.append(("c68_e8", r.get_x(side, ctx, 0), r.get_x(side, ctx, 1) & 0xFFFFFFFF))
                r.set_x(side, ctx, 0, c68_alt)
            elif addr == ADDR_02AB77A0:
                log.append(("02ab77a0", r.get_x(side, ctx, 0), r.get_x(side, ctx, 1), r.get_x(side, ctx, 2) & 0xFFFFFFFF))
            elif addr == ADDR_02AB7F90:
                log.append(("02ab7f90", r.get_x(side, ctx, 0)))
            elif addr == ADDR_010455A0:
                log.append(("010455a0", r.get_x(side, ctx, 0)))
            elif addr == STUB_MC_F8:
                log.append(("mc_f8", r.get_x(side, ctx, 0)))
                r.set_x(side, ctx, 0, f8_ret)
            elif addr == ADDR_017612D0:
                log.append(("017612d0", r.get_x(side, ctx, 0)))
            elif addr == ADDR_0103FEF0:
                out_p = r.get_x(side, ctx, 0)
                log.append(("0103fef0",))
                r.wr64_side(side, ctx, out_p, 0)
            elif addr == ADDR_017CBCC0:
                log.append(("017cbcc0", r.get_x(side, ctx, 0)))

        r.run_and_check(
            ADDR_01044020, "hle_game_01044020",
            x_regs={0: mc},
            check_ranges=[(mc, 0xa00)],
            handler=handler,
            label=f"01044020:{name}",
        )
    print(f"  [OK] {len(cases)} cases passed")


# ============================================================================
# 5. Tests for 0x017bde90 (ActorBase::calcPhase1Common)
# ============================================================================
def test_017bde90(r: DualRunner):
    print("Testing 0x017bde90 (ActorBase::calcPhase1Common)...")
    actor   = HEAP_BASE + 0x0000
    a_vt    = HEAP_BASE + 0x1000
    p60     = HEAP_BASE + 0x2000
    c68     = HEAP_BASE + 0x4000
    ph      = HEAP_BASE + 0x5000
    ph_vt   = HEAP_BASE + 0x5400
    g_area  = HEAP_BASE + 0x6000

    sc_addr  = g_area + 0x000
    tbl_addr = g_area + 0x100

    cases = [
        # (name, scene_ok, v248, c80d0, bit7, has_p60, guard_init, d1c, has_890, dc0, q1, q2, x28_nz, b2, b3, dy_val, b0, b1)
        ("fast_no_hit",      False, 0, 5,   0, True,  1, 0, 0, 0, 0, 0, False, 0, 0, 10.0, 0, 0),
        ("be210_bit7_set",   True,  1, 5,   1, True,  1, 0, 0, 0, 0, 0, False, 0, 0, 10.0, 0, 0),
        ("be210_0xb_bit3_1", True,  1, 0xb, 1, True,  1, 8, 1, 0, 0, 0, False, 0, 0, 10.0, 0, 0),
        ("be210_0xb_bit3_0", True,  1, 0xb, 1, True,  1, 0, 1, 0, 0, 0, False, 0, 0, 10.0, 0, 0),
        ("p60_null_init1",   True,  1, 0xb, 0, False, 1, 8, 1, 2, 1, 0, False, 0, 0, 10.0, 0, 0),
        ("p60_null_uninit",  True,  1, 0xb, 0, False, 0, 8, 1, 0, 0, 0, False, 0, 0, 10.0, 0, 0),
        ("hit_q1_all_on",    True,  1, 5,   0, True,  1, 0, 1, 2, 1, 0, True,  1, 1,  3.5, 1, 1),
        ("hit_q1_fail_q2",   True,  1, 5,   0, True,  1, 0, 1, 2, 0, 1, True,  1, 0, -6.9, 0, 1),
        ("hit_dy_ge_7",      True,  1, 5,   0, True,  1, 0, 1, 0, 0, 1, True,  0, 1,  7.0, 1, 1),
        ("hit_dy_neg_ge_7",  True,  1, 5,   0, True,  1, 0, 1, 0, 0, 1, True,  1, 1, -7.0, 1, 1),
        ("hit_dy_nan",       True,  1, 5,   0, True,  1, 0, 1, 0, 0, 1, True,  0, 0, float("nan"), 1, 1),
        ("hit_dy_neg_zero",  True,  1, 5,   0, True,  1, 0, 1, 0, 0, 1, True,  0, 0, -0.0, 1, 0),
    ]

    for (name, scene_ok, v248, c80d0, bit7, has_p60, guard_init, d1c,
         has_890, dc0, q1, q2, x28_nz, b2, b3, dy_val, b0, b1) in cases:
        r.zero_heap(0, 0x8000)
        # Clear default static object + guard in main BSS
        r.wr8(0x044a2cb0, guard_init)
        r.wr64(0x0449e370 + 0x890, 0x06408900 if has_890 else 0)
        r.wr32(0x0449e370 + 0xd1c, d1c)
        r.wr32(0x0449e370 + 0xdc0, dc0)
        r.wr64(0x042e8d28, 0x01234567)
        r.wr64(0x042d7420, 0x06407420)

        r.wr64(0x042d7b20, sc_addr)
        r.wr16(sc_addr, 3 if scene_ok else 0xFFFF)
        r.wr64(0x042ffd10, tbl_addr)
        r.wr32(tbl_addr + 3 * 4, 2 if scene_ok else 0)

        r.wr64(actor, a_vt)
        r.wr64(a_vt + 0x248, STUB_ACTOR_V248)
        r.wr32(actor + 0x248, (1 << 7) if bit7 else 0)
        r.wr64(actor + 0x60, p60 if has_p60 else 0)
        r.wr64(actor + 0x68, c68)
        r.wrf32(actor + 0x2b0, 11.0)
        r.wrf32(actor + 0x2b4, 22.0)
        r.wrf32(actor + 0x2b8, 33.0)

        r.wr64(p60 + 0x890, 0x06408900 if has_890 else 0)
        r.wr32(p60 + 0xd1c, d1c)
        r.wr32(p60 + 0xdc0, dc0)

        r.wrf32(c68 + 0x278, 1.0)
        r.wrf32(c68 + 0x27c, 10.0)
        r.wrf32(c68 + 0x280, 3.0)

        r.wr64(ph + 0x2a0, ph_vt)
        r.wr64(ph_vt + 0xf0, STUB_PH_VF0)

        # gh chosen so 10.0 - gh == dy_val
        gh_val = float("nan") if math.isnan(dy_val) else (10.0 - dy_val)

        def handler(side, ctx, addr, log):
            if addr == STUB_ACTOR_V248:
                log.append(("v248", r.get_x(side, ctx, 0)))
                r.set_x(side, ctx, 0, v248)
            elif addr == ADDR_017C80D0:
                log.append(("017c80d0", r.get_x(side, ctx, 0)))
                r.set_x(side, ctx, 0, c80d0)
            elif addr == ADDR_CXA_ACQ:
                gp = r.get_x(side, ctx, 0)
                log.append(("cxa_acq", gp))
                r.set_x(side, ctx, 0, 1)
            elif addr == ADDR_CXA_REL:
                gp = r.get_x(side, ctx, 0)
                r.wr8_side(side, ctx, gp, 1)
                log.append(("cxa_rel", gp))
            elif addr == ADDR_017CD010:
                log.append(("017cd010", r.get_x(side, ctx, 0)))
            elif addr == ADDR_010001C0:
                log.append(("010001c0", r.get_x(side, ctx, 0), r.get_x(side, ctx, 1), r.get_x(side, ctx, 2)))
            elif addr == ADDR_01E6FB50:
                log.append(("01e6fb50",))
                r.set_x(side, ctx, 0, ph)
            elif addr == STUB_PH_VF0:
                log.append(("ph_vf0", r.get_x(side, ctx, 0)))
            elif addr == ADDR_017BDAA0:
                log.append(("017bdaa0", r.get_x(side, ctx, 0), r.get_x(side, ctx, 1) & 0xFFFFFFFF))
            elif addr == ADDR_02662620:
                p890 = r.get_x(side, ctx, 0)
                w1   = r.get_x(side, ctx, 1) & 0xFFFFFFFF
                outp = r.get_x(side, ctx, 2)
                flag = r.get_x(side, ctx, 3) & 0xFFFFFFFF
                ret = q1 if flag != 0 else q2
                log.append(("02662620", p890, w1, flag, ret))
                if ret and x28_nz:
                    r.wr64_side(side, ctx, outp + 0x10, 0x0640ABCD)
                    r.wr64_side(side, ctx, outp + 0x18, 0x0640DCBA)
                r.set_x(side, ctx, 0, ret)
            elif addr == ADDR_02F29B60:
                a0 = r.get_x(side, ctx, 0)
                a1 = r.get_x(side, ctx, 1)
                k  = r.get_x(side, ctx, 2) & 0xFFFFFFFF
                mp = {0: b0, 1: b1, 2: b2, 3: b3}
                ret = mp[k]
                log.append(("02f29b60", a0, a1, k, ret))
                r.set_x(side, ctx, 0, ret)
            elif addr == ADDR_0152B280:
                dst = r.get_x(side, ctx, 0)
                src = r.get_x(side, ctx, 1)
                vbytes = r.rd_side(side, ctx, src, 12)
                log.append(("0152b280", dst, vbytes))
                r.wr_side(side, ctx, dst, vbytes)
            elif addr == ADDR_014C1290:
                p = r.get_x(side, ctx, 0)
                log.append(("014c1290", p, r.rd_side(side, ctx, p, 12)))
            elif addr == ADDR_014DE080:
                a0 = r.get_x(side, ctx, 0)
                vp = r.get_x(side, ctx, 1)
                w2 = r.get_x(side, ctx, 2) & 0xFFFFFFFF
                sb = r.get_s_bits(side, ctx, 0)
                log.append(("014de080", a0, r.rd_side(side, ctx, vp, 12), w2, sb))
            elif addr == ADDR_017BCCF0:
                vp = r.get_x(side, ctx, 0)
                log.append(("017bccf0", r.rd_side(side, ctx, vp, 12), r.get_x(side, ctx, 1),
                            r.get_x(side, ctx, 2), r.get_s_bits(side, ctx, 0)))
                r.set_s_bits(side, ctx, 0, f32_bits(gh_val))
            elif addr == ADDR_017BD740:
                vp = r.get_x(side, ctx, 0)
                log.append(("017bd740", r.rd_side(side, ctx, vp, 12)))
                r.set_s_bits(side, ctx, 0, f32_bits(101.5))
                r.set_s_bits(side, ctx, 1, f32_bits(202.25))
                r.set_s_bits(side, ctx, 2, f32_bits(-303.75))
            elif addr == ADDR_017F60C0:
                log.append(("017f60c0", r.get_x(side, ctx, 0)))
            elif addr == ADDR_017BE3E0:
                log.append(("017be3e0", r.get_x(side, ctx, 0), r.get_x(side, ctx, 1)))

        r.run_and_check(
            ADDR_017BDE90, "hle_game_017bde90",
            x_regs={0: actor},
            check_ranges=[(actor, 0x300), (0x044a2cb0, 8)],
            handler=handler,
            label=f"017bde90:{name}",
        )
    print(f"  [OK] {len(cases)} cases passed")


# ============================================================================
# 6. Tests for 0x01ca4290 (ActorArray::findById)
# ============================================================================
def test_01ca4290(r: DualRunner):
    print("Testing 0x01ca4290 (ActorArray::findById)...")
    obj   = HEAP_BASE + 0x0000
    arr   = HEAP_BASE + 0x1000
    elems = HEAP_BASE + 0x2000
    key_p = HEAP_BASE + 0x3000

    cases = [
        ("key_zero",    0,    [10, 20, 30]),
        ("empty_arr",   10,   []),
        ("found_first", 10,   [10, 20, 30]),
        ("found_mid",   20,   [10, 20, 30, 40]),
        ("found_last",  40,   [10, 20, 30, 40]),
        ("not_found",   99,   [10, 20, 30, 40]),
        ("dup_first",   0xDEADBEEF, [1, 0xDEADBEEF, 0xDEADBEEF, 2]),
    ]
    for name, key, vals in cases:
        r.zero_heap(0, 0x4000)
        r.wr32(key_p, key)
        r.wr32(obj + 0xb70, len(vals))
        r.wr64(obj + 0xb78, arr)
        for i, v in enumerate(vals):
            ep = elems + i * 0x10
            r.wr64(arr + i * 8, ep)
            r.wr32(ep, v)
        r.run_and_check(
            ADDR_01CA4290, "hle_game_01ca4290",
            x_regs={0: obj, 1: key_p},
            check_x0=True,
            label=f"01ca4290:{name}",
        )
    print(f"  [OK] {len(cases)} cases passed")


# ============================================================================
# 7. Tests for 0x01da9420 (PlayerBase::calcPhase1Sub)
# ============================================================================
def test_01da9420(r: DualRunner):
    print("Testing 0x01da9420 (PlayerBase::calcPhase1Sub)...")
    pl     = HEAP_BASE + 0x0000
    t_vt   = HEAP_BASE + 0x2000
    g_area = HEAP_BASE + 0x3000
    zv     = g_area + 0x00
    s5e0   = g_area + 0x20

    cases = [
        # (name, f00, cnt1890, t1_on, t1_m14, t2_on, b16bd, t3_on, t3_ret, t3_lim)
        ("all_off",        0x00001001, 0,  0, 0, 0, 0, 0, 0,  10),
        ("bit23_set",      0x00801005, 5,  1, 0, 1, 0, 0, 5,  10),
        ("t3_not_expired", 0x00000000, 1,  1, 1, 0, 1, 1, 9,  10),
        ("t3_expired_eq",  0x00801001, 0,  0, 0, 1, 1, 1, 10, 10),
        ("t3_expired_gt",  0x00001000, 42, 1, 1, 1, 1, 1, 25, 10),
        ("t3_neg_cmp",     0x00000000, 3,  0, 0, 0, 1, 1, -1, 0),
        ("t3_inactive",    0x00000000, 2,  0, 0, 0, 1, 0, 99, 10),
    ]

    for (name, f00, cnt1890, t1_on, t1_m14, t2_on, b16bd, t3_on, t3_ret, t3_lim) in cases:
        r.zero_heap(0, 0x4000)
        r.wr64(0x042d06b0, zv)
        r.wr64(0x042d25e0, s5e0)
        r.wr32(zv + 0, 0x11223344)
        r.wr32(zv + 4, 0x55667788)
        r.wr32(zv + 8, 0x99AABBCC)
        r.wr64(s5e0, 0x0123456789ABCDEF)

        r.wr32(pl + 0xf00, f00)
        r.wr32(pl + 0xf08, 0xDEADBEEF)
        r.wr32(pl + 0x159c, 0xFFFFFFFF)
        r.wr8(pl + 0x15b4, 0xFF)
        r.wr32(pl + 0x1890, cnt1890)
        r.wr8(pl + 0x16bd, b16bd)

        r.wr64(t_vt + 0, STUB_TIMER_V0)
        r.wr64(t_vt + 8, STUB_TIMER_V8)

        # Timer 1 at +0x1108, Timer 2 at +0x488, Timer 3 at +0x16a8
        for off, on, m14, lim in [
            (0x1108, t1_on, t1_m14, 10),
            (0x488,  t2_on, 0,      10),
            (0x16a8, t3_on, 0,      t3_lim),
        ]:
            r.wr64(pl + off, t_vt)
            r.wr32(pl + off + 0x08, 0x1234)
            r.wr32(pl + off + 0x0c, 0x7777)
            r.wr32(pl + off + 0x10, lim & 0xFFFFFFFF)
            r.wr8(pl + off + 0x14, m14)
            r.wr8(pl + off + 0x15, on)

        def handler(side, ctx, addr, log):
            if addr == ADDR_01DA5A90:
                log.append(("01da5a90", r.get_x(side, ctx, 0)))
            elif addr == ADDR_01DAAAD0:
                log.append(("01daaad0", r.get_x(side, ctx, 0)))
            elif addr == ADDR_01DA7B20:
                log.append(("01da7b20", r.get_x(side, ctx, 0), r.get_x(side, ctx, 1)))
            elif addr == ADDR_01DA72E0:
                p = r.get_x(side, ctx, 0)
                r.wr32_side(side, ctx, p, 0xCAFEBABE)
                log.append(("01da72e0", p))
            elif addr == ADDR_01DB1070:
                p0 = r.get_x(side, ctx, 0)
                p1 = r.get_x(side, ctx, 1)
                log.append(("01db1070", p0, p1, r.rd32_side(side, ctx, p1),
                            r.rd_side(side, ctx, p1 + 0xc8, 8)))
            elif addr == ADDR_01DAABE0:
                log.append(("01daabe0", r.get_x(side, ctx, 0)))
            elif addr == ADDR_01DAADF0:
                log.append(("01daadf0", r.get_x(side, ctx, 0)))
            elif addr == ADDR_01DAB080:
                log.append(("01dab080", r.get_x(side, ctx, 0)))
            elif addr == ADDR_01DAB4D0:
                log.append(("01dab4d0", r.get_x(side, ctx, 0), r.get_x(side, ctx, 1)))
            elif addr in (STUB_TIMER_V0, STUB_TIMER_V8):
                tp = r.get_x(side, ctx, 0)
                log.append(("timer_v" + ("0" if addr == STUB_TIMER_V0 else "8"), tp))
                ret = t3_ret if tp == pl + 0x16a8 else 7
                r.set_x(side, ctx, 0, ret & 0xFFFFFFFF)

        r.run_and_check(
            ADDR_01DA9420, "hle_game_01da9420",
            x_regs={0: pl},
            check_ranges=[(pl, 0x1900)],
            handler=handler,
            label=f"01da9420:{name}",
        )
    print(f"  [OK] {len(cases)} cases passed")


# ============================================================================
# 8. Tests for 0x01e8be40 (PlayerBase::setSlotVec3)
# ============================================================================
def test_01e8be40(r: DualRunner):
    print("Testing 0x01e8be40 (PlayerBase::setSlotVec3)...")
    obj   = HEAP_BASE + 0x0000
    idx_p = HEAP_BASE + 0x1000
    vec_p = HEAP_BASE + 0x1010

    test_bytes = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 127, 128, 254, 255]
    for b in test_bytes:
        r.zero_heap(0, 0x2000)
        r.wr8(idx_p, b)
        r.wr32(vec_p + 0, 0x11110000 + b)
        r.wr32(vec_p + 4, 0x22220000 + b)
        r.wr32(vec_p + 8, 0x33330000 + b)
        r.run_and_check(
            ADDR_01E8BE40, "hle_game_01e8be40",
            x_regs={0: obj, 1: idx_p, 2: vec_p},
            check_ranges=[(obj + 0xc00, 0x80)],
            label=f"01e8be40:b={b}",
        )
    print(f"  [OK] {len(test_bytes)} cases passed")


# ============================================================================
# 9. Tests for 0x018e0fd0 (FieldComponent::calcPhase1)
# ============================================================================
def test_018e0fd0(r: DualRunner):
    print("Testing 0x018e0fd0 (FieldComponent::calcPhase1)...")
    comp    = HEAP_BASE + 0x0000
    g_eb8   = HEAP_BASE + 0x1000
    arr_obj = HEAP_BASE + 0x2000
    arr_ptr = HEAP_BASE + 0x3000
    buf748  = HEAP_BASE + 0x3400
    p290    = HEAP_BASE + 0x4000
    id_arr  = HEAP_BASE + 0x4100
    h_actor = HEAP_BASE + 0x4400
    h_c68   = HEAP_BASE + 0x4800
    g_area  = HEAP_BASE + 0x5000

    eb8_slot = g_area + 0x00
    e18_slot = g_area + 0x10
    df0_slot = g_area + 0x20

    cases = [
        # (name, b674, f678, has_arr, arr_n, del_inc, cap740, b760, n290, fa_ok, c7d0, has_758, bc_ret)
        ("minimal",        0, 1.0,          False, 0, 0, 0, 0, 0, 0, 0, False, 0),
        ("nan_flag_1",     1, float("nan"), False, 0, 0, 0, 0, 0, 0, 0, True,  1),
        ("nan_flag_0_inf", 1, float("inf"), False, 0, 0, 0, 0, 0, 0, 0, True,  0),
        ("arr_partial",    0, 0.0,          True,  2, 2, 5, 0, 0, 0, 0, False, 0),
        ("arr_full",       0, 0.0,          True,  3, 5, 5, 0, 0, 0, 0, False, 0),
        ("arr_zero",       0, 0.0,          True,  0, 0, 3, 0, 0, 0, 0, False, 0),
        ("b760_empty",     0, 0.0,          False, 0, 0, 0, 1, 0, 0, 0, False, 0),
        ("b760_hits",      1, float("nan"), True,  2, 1, 4, 1, 3, 1, 1, True,  0),
        ("b760_miss_c7d0", 0, 0.0,          False, 0, 0, 0, 1, 2, 1, 0, True,  1),
        ("b760_null_act",  0, 0.0,          False, 0, 0, 0, 1, 2, 0, 1, False, 0),
    ]

    for (name, b674, f678, has_arr, arr_n, del_inc, cap740,
         b760, n290, fa_ok, c7d0, has_758, bc_ret) in cases:
        r.zero_heap(0, 0x6000)
        r.wr64(0x042d3eb8, eb8_slot)
        r.wr64(eb8_slot, g_eb8)
        r.wr64(0x042d3e18, e18_slot)
        r.wr64(e18_slot, arr_obj if has_arr else 0)
        r.wr64(0x042d0df0, df0_slot)
        r.wr64(df0_slot, 0x0640DF00)

        r.wr8(g_eb8 + 0x674, b674)
        r.wrf32(g_eb8 + 0x678, f678)

        r.wr32(comp + 0x298, 10)
        r.wr32(comp + 0x27c, 0xABCD1234)
        r.wr32(comp + 0x708, 0x11111111)
        r.wr32(comp + 0x740, cap740)
        r.wr64(comp + 0x748, buf748)
        for i in range(cap740):
            r.wr8(buf748 + i * 0x38 + 0x34, 0xAA)
        r.wr8(comp + 0x760, b760)
        r.wr64(comp + 0x290, p290)
        r.wr64(comp + 0x758, 0x06407580 if has_758 else 0)

        r.wr32(arr_obj + 0xb70, arr_n)
        r.wr64(arr_obj + 0xb78, arr_ptr)
        for i in range(arr_n):
            r.wr64(arr_ptr + i * 8, 0x0640A000 + i * 0x10)

        r.wr32(p290 + 0x10, n290)
        r.wr64(p290 + 0x18, id_arr)
        for i in range(n290):
            r.wr32(id_arr + i * 4, 500 + i)

        r.wr64(h_actor + 0x68, h_c68)

        def handler(side, ctx, addr, log):
            if addr == ADDR_02F06900:
                log.append(("02f06900", r.get_x(side, ctx, 0)))
            elif addr == ADDR_018E0400:
                log.append(("018e0400", r.get_x(side, ctx, 0), r.get_x(side, ctx, 1) & 0xFFFFFFFF))
            elif addr == ADDR_018E1150:
                log.append(("018e1150", r.get_x(side, ctx, 0)))
            elif addr == ADDR_018E1E20:
                dlg = r.get_x(side, ctx, 0)
                el  = r.get_x(side, ctx, 1)
                cnt_p = r.rd64_side(side, ctx, dlg + 0x10)
                cur_c = r.rd32_side(side, ctx, cnt_p)
                log.append(("018e1e20", r.rd64_side(side, ctx, dlg + 8), el, cur_c))
                if cur_c < del_inc:
                    r.wr32_side(side, ctx, cnt_p, cur_c + 1)
            elif addr == ADDR_0103FA40:
                out_p = r.get_x(side, ctx, 0)
                id_p  = r.get_x(side, ctx, 1)
                w2    = r.get_x(side, ctx, 2) & 0xFFFFFFFF
                val   = r.rd32_side(side, ctx, id_p)
                log.append(("0103fa40", val, w2))
                if fa_ok:
                    r.wr64_side(side, ctx, out_p, h_actor)
                    r.wr8_side(side, ctx, out_p + 8, 1)
                    r.wr8_side(side, ctx, out_p + 9, 1)
                else:
                    r.wr64_side(side, ctx, out_p, 0)
            elif addr == ADDR_0152C7D0:
                log.append(("0152c7d0", r.get_x(side, ctx, 0), r.get_x(side, ctx, 1)))
                r.set_x(side, ctx, 0, c7d0)
            elif addr == ADDR_010295B0:
                log.append(("010295b0", r.get_x(side, ctx, 0)))
            elif addr == ADDR_01BC8790:
                log.append(("01bc8790", r.get_x(side, ctx, 0)))
                r.set_x(side, ctx, 0, bc_ret)
            elif addr == ADDR_018DD380:
                log.append(("018dd380", r.get_x(side, ctx, 0)))
            elif addr == ADDR_018DD960:
                log.append(("018dd960", r.get_x(side, ctx, 0)))

        r.run_and_check(
            ADDR_018E0FD0, "hle_game_018e0fd0",
            x_regs={0: comp},
            check_ranges=[(comp, 0x800), (buf748, max(cap740 * 0x38, 0x40))],
            handler=handler,
            label=f"018e0fd0:{name}",
        )
    print(f"  [OK] {len(cases)} cases passed")


# ============================================================================
# Wave L WL-P23-2b Unicorn Differential Tests:
#   - 0x010b2730 (LocalWindMgr::querySphere)
#   - 0x02f5ec70 (PhiveCloth::calcInner)
#   - 0x026681b0 (BoneCopyHelper::copyAndSync)
# ============================================================================
def test_wave_l_t23_hles(main_img: bytes, lib) -> int:
    print("Testing Wave L WL-P23-2b HLEs (0x010b2730, 0x02f5ec70, 0x026681b0)...")
    uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
    uc.mem_map(0x00800000, 0x00100000, UC_PROT_ALL)
    uc.mem_write(RET_LR, ARM64_RET_INSN)
    img_len = (len(main_img) + 0xFFF) & ~0xFFF
    uc.mem_map(MAIN_BASE, img_len, UC_PROT_ALL)
    uc.mem_write(MAIN_BASE, main_img)
    uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
    uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

    stubs = [
        0x010b2780,
        0x02f5edb0, 0x02f5f360, 0x02f5f500, 0x02f5fa00,
        ADDR_02AB7990,
        STUB_BASE + 0x100, STUB_BASE + 0x110,
        STUB_BASE + 0x120, STUB_BASE + 0x130,
    ]
    for sa in stubs:
        uc.mem_write(sa, ARM64_RET_INSN)

    arena = (ctypes.c_uint8 * ARENA_SIZE)()
    base_ptr = ctypes.addressof(arena)
    ctypes.memmove(base_ptr + MAIN_BASE, main_img, len(main_img))

    def wr64(va, v):
        b = struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF)
        uc.mem_write(va, b); ctypes.memmove(base_ptr + va, b, 8)
    def wr32(va, v):
        b = struct.pack("<I", v & 0xFFFFFFFF)
        uc.mem_write(va, b); ctypes.memmove(base_ptr + va, b, 4)
    def wr16(va, v):
        b = struct.pack("<H", v & 0xFFFF)
        uc.mem_write(va, b); ctypes.memmove(base_ptr + va, b, 2)
    def wr8(va, v):
        b = struct.pack("<B", v & 0xFF)
        uc.mem_write(va, b); ctypes.memmove(base_ptr + va, b, 1)
    def wrf32(va, f):
        b = struct.pack("<f", f)
        uc.mem_write(va, b); ctypes.memmove(base_ptr + va, b, 4)

    def run_cmp(fn_va, fn_name, x_in, s0_bits, stub_set, do_fn, check_ranges, tag):
        uc_log, c_log = [], []
        def _uc_hk(u, address, size, ud):
            if address in stub_set:
                def gx(r):
                    regs = [UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3]
                    return u.reg_read(regs[r])
                def sx(r, v):
                    regs = [UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3]
                    u.reg_write(regs[r], v & 0xFFFFFFFFFFFFFFFF)
                def gs0():
                    return u.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF
                do_fn(address, uc_log, gx, sx, gs0,
                      lambda a, n: bytes(u.mem_read(a, n)),
                      lambda a, b: u.mem_write(a, b))
        hk = uc.hook_add(UC_HOOK_CODE, _uc_hk)
        sp_init = STACK_BASE + STACK_SIZE - 0x800
        uc.reg_write(UC_ARM64_REG_SP, sp_init)
        uc.reg_write(UC_ARM64_REG_X30, RET_LR)
        for idx, reg in enumerate((UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3)):
            uc.reg_write(reg, x_in.get(idx, 0))
        uc.reg_write(UC_ARM64_REG_Q0, s0_bits)
        uc.emu_start(fn_va, RET_LR, timeout=5_000_000)
        uc.hook_del(hk)
        uc_x0 = uc.reg_read(UC_ARM64_REG_X0)

        cpu = Cpu()
        cpu.mem = base_ptr; cpu.sp = sp_init; cpu.x[30] = RET_LR
        for k, v in x_in.items():
            cpu.x[k] = v
        struct.pack_into("<I", cpu.v[0].b, 0, s0_bits)
        def _c_cb(cp, addr):
            c = cp.contents
            def gx(r): return int(c.x[r])
            def sx(r, v): c.x[r] = v & 0xFFFFFFFFFFFFFFFF
            def gs0(): return struct.unpack_from("<I", c.v[0].b, 0)[0]
            do_fn(addr, c_log, gx, sx, gs0,
                  lambda a, n: ctypes.string_at(base_ptr + a, n),
                  lambda a, b: ctypes.memmove(base_ptr + a, b, len(b)))
        cb_ref = GUEST_CALL_CB(_c_cb)
        lib.test_set_guest_callback(cb_ref)
        getattr(lib, fn_name)(ctypes.byref(cpu))

        assert cpu.sp == sp_init and cpu.x[30] == RET_LR, f"[{tag}] sp/lr mismatch"
        assert c_log == uc_log, f"[{tag}] log mismatch:\n  C ={c_log}\n  UC={uc_log}"
        if fn_va == 0x010b2730:
            assert (cpu.x[0] & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), f"[{tag}] w0 mismatch: C={cpu.x[0]:#x} UC={uc_x0:#x}"
        for (va, ln) in check_ranges:
            ub = bytes(uc.mem_read(va, ln))
            cb = ctypes.string_at(base_ptr + va, ln)
            assert ub == cb, f"[{tag}] RAM mismatch at {va:#x} ({ln}B)"

    passed = 0

    # 1. 0x010b2730 (LocalWindMgr::querySphere)
    pos_va = HEAP_BASE + 0x100
    out_va = HEAP_BASE + 0x200
    for name, px, py, pz, r_bits, ret_v in [
        ("hit1",  1.5, -2.25, 3.75, struct.unpack("<I", struct.pack("<f", 4.5))[0], 1),
        ("miss0", 0.0,  0.0,  0.0,  0x00000000, 0),
        ("mask1", -9.0, 4.0, 12.5,  0x7fc00001, 0x12340003),
        ("mask0", 10.0, 20.0, 30.0, 0x80000000, 0xdead0002),
    ]:
        wrf32(pos_va + 0, px); wrf32(pos_va + 4, py); wrf32(pos_va + 8, pz)
        def do_2730(addr, log, gx, sx, gs0, rd, wr, rv=ret_v):
            assert addr == 0x010b2780
            sph = gx(1)
            log.append(("2780", gx(0), gx(2), rd(sph, 0x18)))
            sx(0, rv)
        run_cmp(0x010b2730, "hle_game_010b2730",
                {0: HEAP_BASE + 0x50, 1: pos_va, 2: out_va}, r_bits,
                {0x010b2780}, do_2730, [], f"010b2730:{name}")
        passed += 1

    # 2. 0x02f5ec70 (PhiveCloth::calcInner — unstubbed 0x02990780!)
    for name, parent, dt_f in [
        ("no_parent",  0,                1.0 / 30.0),
        ("with_parent", HEAP_BASE + 0x900, 1.0 / 15.0),
        ("zero_dt",    HEAP_BASE + 0x940, 0.0),
        ("subnorm_dt", 0,                1e-40),
    ]:
        dt_bits = struct.unpack("<I", struct.pack("<f", dt_f))[0]
        def do_ec70(addr, log, gx, sx, gs0, rd, wr):
            if addr == 0x02f5edb0:
                log.append(("edb0", gx(0), gx(1) & 0xFFFFFFFF, gs0()))
            elif addr == 0x02f5f360:
                log.append(("f360", gx(0), gx(1)))
            elif addr == 0x02f5f500:
                log.append(("f500", gx(0), gx(1) & 0xFFFFFFFF, gx(2), gs0()))
            elif addr == 0x02f5fa00:
                ss = gx(1)
                vt_s = struct.unpack("<Q", rd(ss, 8))[0]
                bp   = struct.unpack("<Q", rd(ss + 8, 8))[0]
                cap  = struct.unpack("<I", rd(ss + 16, 4))[0]
                b0   = rd(bp, 1)[0]
                b_end = rd(bp + cap - 1, 1)[0]
                log.append(("fa00", gx(0), vt_s, cap, b0, b_end, gx(2) & 0xFFFFFFFF, gx(3), gs0()))
        run_cmp(0x02f5ec70, "hle_game_02f5ec70",
                {0: HEAP_BASE + 0x800, 1: 0, 2: parent}, dt_bits,
                {0x02f5edb0, 0x02f5f360, 0x02f5f500, 0x02f5fa00},
                do_ec70, [], f"02f5ec70:{name}")
        passed += 1

    # 3. 0x026681b0 (BoneCopyHelper::copyAndSync — unstubbed 026682f0, 02ad7820, 02ad76c0, 02ab78e0!)
    bc  = HEAP_BASE + 0x2000
    src = HEAP_BASE + 0x3000
    dst = HEAP_BASE + 0x3400
    sa  = HEAP_BASE + 0x3800; da = HEAP_BASE + 0x3840
    ss0 = HEAP_BASE + 0x3880; ds0 = HEAP_BASE + 0x38a0
    su0 = HEAP_BASE + 0x4000; du0 = HEAP_BASE + 0x4400
    uvt = HEAP_BASE + 0x4800
    ssk = HEAP_BASE + 0x5000; sba = HEAP_BASE + 0x5200
    dsk = HEAP_BASE + 0x6000; dba = HEAP_BASE + 0x6200
    cb_o = HEAP_BASE + 0x7000; cb_vt = HEAP_BASE + 0x7100

    for name, st404, n_bones, upd_w, use_fast_vt, has_cb in [
        ("st1_fast_exit",       1, 2, 1, True,  False),
        ("st2_zero_bones_no_w", 2, 0, 0, True,  False),
        ("st2_3bones_fast_w",   2, 3, 1, True,  False),
        ("st2_2bones_cb_w",     2, 2, 1, True,  True),
        ("st2_2bones_customvt", 2, 2, 1, False, False),
    ]:
        zero_h = b"\x00" * 0x6000
        uc.mem_write(HEAP_BASE + 0x2000, zero_h)
        ctypes.memset(base_ptr + HEAP_BASE + 0x2000, 0, 0x6000)

        wr32(bc + 0x404, st404)
        wr32(bc + 0x400, n_bones)
        for bi in range(n_bones):
            wr16(bc + bi * 8 + 0, 0)
            wr16(bc + bi * 8 + 2, bi)
            wr16(bc + bi * 8 + 4, 0)
            wr16(bc + bi * 8 + 6, bi + 1)

        for k in range(15):
            wrf32(src + 0x238 + k * 4, float(k + 1) * 0.25)
        wr8(dst + 0x280, 0x10)
        wr64(src + 0x38, sa); wr64(sa, ss0); wr64(ss0, su0)
        wr64(dst + 0x38, da); wr64(da, ds0); wr64(ds0, du0)
        wr32(dst + 0x40, 1); wr64(dst + 0x48, da)
        if has_cb:
            wr64(dst + 0x58, cb_o); wr64(cb_o, cb_vt)
            wr64(cb_vt + 0x08, STUB_BASE + 0x120)
            wr64(cb_vt + 0x10, STUB_BASE + 0x130)

        wr64(su0, uvt); wr64(du0, uvt)
        wr64(uvt + 0x60, 0x02ad7820 if use_fast_vt else (STUB_BASE + 0x100))
        wr64(uvt + 0x48, 0x02ad76c0 if use_fast_vt else (STUB_BASE + 0x110))
        wr64(su0 + 0x110, ssk); wr64(ssk + 0x18, sba)
        wr64(du0 + 0x110, dsk); wr64(dsk + 0x18, dba)
        for bi in range(4):
            bp = sba + bi * 0x60
            for j in range(0x18):
                wr32(bp + j * 4, 0x3f800000 + bi * 0x100 + j)
            wr32(dba + (bi + 1) * 0x60, 0xdeadbeef)

        def do_81b0(addr, log, gx, sx, gs0, rd, wr):
            if addr == ADDR_02AB7990:
                log.append(("7990", gx(0), gx(1)))
            elif addr == STUB_BASE + 0x100:
                log.append(("v60", gx(0), gx(3) & 0xFFFFFFFF))
                wr(gx(1), bytes(range(48)))
                wr(gx(2), bytes(range(12)))
            elif addr == STUB_BASE + 0x110:
                log.append(("v48", gx(0), gx(3) & 0xFFFFFFFF, rd(gx(1), 48), rd(gx(2), 12)))
            elif addr == STUB_BASE + 0x120:
                log.append(("cb_pre", gx(0), gx(1)))
            elif addr == STUB_BASE + 0x130:
                log.append(("cb_post", gx(0), gx(1)))

        run_cmp(0x026681b0, "hle_game_026681b0",
                {0: bc, 1: src, 2: dst, 3: upd_w}, 0,
                {ADDR_02AB7990, STUB_BASE + 0x100, STUB_BASE + 0x110, STUB_BASE + 0x120, STUB_BASE + 0x130},
                do_81b0, [(dst, 0x284), (du0, 0x2e4), (dba, 0x300)], f"026681b0:{name}")
        passed += 1

    print(f"  [OK] {passed} cases passed")
    return passed


def main():
    tmp, lib = build_c_lib()
    try:
        main_img = load_main_image()
        runner = DualRunner(main_img, lib)
        test_010317f0(runner)
        test_01030fe0(runner)
        test_017cbe60(runner)
        test_01044020(runner)
        test_017bde90(runner)
        test_01ca4290(runner)
        test_01da9420(runner)
        test_01e8be40(runner)
        test_018e0fd0(runner)
        n_cbcc0 = test_017cbcc0(main_img, lib)
        n_wl    = test_wave_l_t23_hles(main_img, lib)
        lib.test_set_guest_callback(runner._c_cb)
        n_e3 = test_wave_j_e3_attach_static()
        print(f"\nALL {runner.passed + n_cbcc0 + n_wl + n_e3} UNICORN DIFFERENTIAL + WAVE J/L TESTS PASSED (100% BIT-EXACT)!")
    finally:
        tmp.cleanup()


if __name__ == "__main__":
    main()
