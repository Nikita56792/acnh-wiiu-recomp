#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t18_p1.c (Tier-18 Phase-1 & Dense Island HLEs, 10 functions):
    1. 0x0101cbd0: Angle32::rotateVec3Y
    2. 0x0101c9d0: Angle32::chase
    3. 0x010582a0: ActorBase::checkDerivedRuntimeTypeInfo
    4. 0x0118b470: FieldMap::getHeightWrapper
    5. 0x01158620: FieldCollisionCtx::initAndSampleHeight
    6. 0x0115e120: FieldCollisionMgr::checkCollision
    7. 0x017bd740: FieldUtl::snapPosToGround
    8. 0x017c1d20: FieldUtl::checkCircleWaterOrCliff
    9. 0x015425f0: FieldUnit::updateRenderCache
   10. 0x01bf66a0: NpcActionComp::calcPhase1 (+ inlined 0x01be9760 & 0x0101c9d0)

Unicorn runs the REAL unstubbed ARM64 machine code from ACNH v1.0.0 `main` NSO
(including inlined callees: 0x01170fd0, 0x01170fa0, 0x0101c9d0, 0x0101cb70,
0x0152b280, 0x0152b3e0, 0x0118b740->0x01164b00->0x01185e70, 0x01be9760, 0x01bc7ee0).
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
    UC_ARM64_REG_X8,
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

# Real guest functions under test (10)
ADDR_0101CBD0 = 0x0101cbd0
ADDR_0101C9D0 = 0x0101c9d0
ADDR_010582A0 = 0x010582a0
ADDR_0118B470 = 0x0118b470
ADDR_01158620 = 0x01158620
ADDR_0115E120 = 0x0115e120
ADDR_017BD740 = 0x017bd740
ADDR_017C1D20 = 0x017c1d20
ADDR_015425F0 = 0x015425f0
ADDR_01BF66A0 = 0x01bf66a0

# External callees stubbed symmetrically in Unicorn & C standalone harness
ADDR_CXA_GUARD_ACQ = 0x0320e3e0
ADDR_CXA_GUARD_REL = 0x0320e3f0
ADDR_CS_LOCK       = 0x029a2a80
ADDR_CS_UNLOCK     = 0x029a2a90
ADDR_01157270      = 0x01157270
ADDR_017BCCF0      = 0x017bccf0
ADDR_015397C0      = 0x015397c0
ADDR_01069670      = 0x01069670
ADDR_0115BBF0      = 0x0115bbf0
ADDR_0115CDE0      = 0x0115cde0
ADDR_0115CF80      = 0x0115cf80
ADDR_01545BF0      = 0x01545bf0
ADDR_01BF6840      = 0x01bf6840
ADDR_01BE93E0      = 0x01be93e0
ADDR_01BF59C0      = 0x01bf59c0
ADDR_01BE6A30      = 0x01be6a30
ADDR_017D4FF0      = 0x017d4ff0
ADDR_017D6900      = 0x017d6900
ADDR_01046FA0      = 0x01046fa0
ADDR_01BF6370      = 0x01bf6370
ADDR_01CC1B00      = 0x01cc1b00

STUB_COL_V48   = STUB_BASE + 0x000
STUB_NPC_V170  = STUB_BASE + 0x010

HLE_FN_NAMES = [
    "hle_game_0101cbd0",
    "hle_game_0101c9d0",
    "hle_game_010582a0",
    "hle_game_0118b470",
    "hle_game_01158620",
    "hle_game_0115e120",
    "hle_game_017bd740",
    "hle_game_017c1d20",
    "hle_game_015425f0",
    "hle_game_01bf66a0",
]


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
        ("_pad_v128", ctypes.c_uint64),
        ("v", V128 * 32),
    ]


GUEST_CALL_CB = ctypes.CFUNCTYPE(None, ctypes.POINTER(Cpu), ctypes.c_uint64)

HARNESS_C = r"""
#include <stdint.h>
#include "cpu.h"

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = 0;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }
void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) {
        g_cb(c, addr);
    }
}
"""


def build_c_lib():
    tmp = tempfile.TemporaryDirectory(prefix="t18_p1_test_")
    td = Path(tmp.name)
    harness = td / "harness.c"
    harness.write_text(HARNESS_C)
    so_path = td / "libt18_p1.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t18_p1.c"),
        str(harness),
        "-lm", "-o", str(so_path),
    ]
    subprocess.run(cmd, check=True)
    lib = ctypes.CDLL(str(so_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    lib.test_set_guest_callback.restype = None
    for name in HLE_FN_NAMES:
        fn = getattr(lib, name)
        fn.argtypes = [ctypes.POINTER(Cpu)]
        fn.restype = None
    return tmp, lib


def load_main_image() -> bytes:
    path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    nso = Nso(str(path))
    img = bytearray(nso.image)
    for off, rtype, _sym, addend in nso.relocs:
        if rtype == R_AARCH64_RELATIVE and off + 8 <= len(img):
            struct.pack_into("<Q", img, off, MAIN_BASE + addend)
    return bytes(img)


def f32_bits(v: float) -> int:
    return struct.unpack("<I", struct.pack("<f", v))[0]


def bits_f32(b: int) -> float:
    return struct.unpack("<f", struct.pack("<I", b & 0xFFFFFFFF))[0]


class DualRunner:
    def __init__(self, main_img: bytes, lib):
        self.lib = lib
        self.main_img = main_img
        self.main_size = (len(main_img) + 0xFFF) & ~0xFFF

        self.uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.uc.mem_map(MAIN_BASE, self.main_size, UC_PROT_ALL)
        self.uc.mem_write(MAIN_BASE, main_img)
        self.uc.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
        self.uc.mem_write(RET_LR, ARM64_RET_INSN)
        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        self.stub_addrs = {
            ADDR_CXA_GUARD_ACQ, ADDR_CXA_GUARD_REL,
            ADDR_CS_LOCK, ADDR_CS_UNLOCK,
            ADDR_01157270, ADDR_017BCCF0, ADDR_015397C0, ADDR_01069670,
            ADDR_0115BBF0, ADDR_0115CDE0, ADDR_0115CF80, ADDR_01545BF0,
            ADDR_01BF6840, ADDR_01BE93E0, ADDR_01BF59C0, ADDR_01BE6A30,
            ADDR_017D4FF0, ADDR_017D6900, ADDR_01046FA0, ADDR_01BF6370,
            ADDR_01CC1B00,
            STUB_COL_V48, STUB_NPC_V170,
        }
        for a in self.stub_addrs:
            self.uc.mem_write(a, ARM64_RET_INSN)

        self.arena = (ctypes.c_uint8 * ARENA_SIZE)()
        self.arena_ptr = ctypes.addressof(self.arena)
        ctypes.memmove(self.arena_ptr + MAIN_BASE, main_img, len(main_img))

        self.cur_handler = None
        self.uc_log = []
        self.c_log = []

        self.uc.hook_add(UC_HOOK_CODE, self._uc_hook)
        self._cb_ref = GUEST_CALL_CB(self._c_hook)
        self.lib.test_set_guest_callback(self._cb_ref)

    def _uc_hook(self, uc, address, size, user_data):
        if address in self.stub_addrs and self.cur_handler is not None:
            self.cur_handler("uc", uc, address, self.uc_log)

    def _c_hook(self, cpu_ptr, address):
        if self.cur_handler is not None:
            self.cur_handler("c", cpu_ptr.contents, int(address), self.c_log)

    def reset_mem(self):
        zero_s = bytes(STACK_SIZE)
        zero_h = bytes(HEAP_SIZE)
        self.uc.mem_write(STACK_BASE, zero_s)
        self.uc.mem_write(HEAP_BASE, zero_h)
        ctypes.memset(self.arena_ptr + STACK_BASE, 0, STACK_SIZE)
        ctypes.memset(self.arena_ptr + HEAP_BASE, 0, HEAP_SIZE)
        # Restore writable data/got/bss slice from main_img
        data_start = 0x04000000 - MAIN_BASE
        if data_start < len(self.main_img):
            tail = self.main_img[data_start:]
            self.uc.mem_write(0x04000000, tail)
            ctypes.memmove(self.arena_ptr + 0x04000000, tail, len(tail))

    def w_bytes(self, addr: int, data: bytes):
        self.uc.mem_write(addr, data)
        ctypes.memmove(self.arena_ptr + addr, data, len(data))

    def w_u8(self, addr: int, v: int):
        self.w_bytes(addr, struct.pack("<B", v & 0xFF))

    def w_u32(self, addr: int, v: int):
        self.w_bytes(addr, struct.pack("<I", v & 0xFFFFFFFF))

    def w_u64(self, addr: int, v: int):
        self.w_bytes(addr, struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF))

    def w_f32(self, addr: int, v: float):
        self.w_bytes(addr, struct.pack("<f", v))

    def r_u64_both(self, addr: int) -> int:
        return struct.unpack("<Q", bytes(self.uc.mem_read(addr, 8)))[0]

    def r_u32_both(self, addr: int) -> int:
        return struct.unpack("<I", bytes(self.uc.mem_read(addr, 4)))[0]

    def get_x(self, kind, ctx, reg):
        if kind == "uc":
            return ctx.reg_read(UC_ARM64_REG_X0 + reg)
        return int(ctx.x[reg])

    def set_x(self, kind, ctx, reg, val):
        val &= 0xFFFFFFFFFFFFFFFF
        if kind == "uc":
            ctx.reg_write(UC_ARM64_REG_X0 + reg, val)
        else:
            ctx.x[reg] = val

    def get_s_bits(self, kind, ctx, reg):
        if kind == "uc":
            q = ctx.reg_read(UC_ARM64_REG_Q0 + reg)
            return q & 0xFFFFFFFF
        return struct.unpack("<I", bytes(ctx.v[reg].b[:4]))[0]

    def set_s0_bits(self, kind, ctx, bits):
        bits &= 0xFFFFFFFF
        if kind == "uc":
            ctx.reg_write(UC_ARM64_REG_Q0, bits)
        else:
            b = struct.pack("<I", bits)
            for i in range(4):
                ctx.v[0].b[i] = b[i]
            for i in range(4, 16):
                ctx.v[0].b[i] = 0

    def write_both(self, kind, ctx, addr: int, data: bytes):
        if kind == "uc":
            ctx.mem_write(addr, data)
        else:
            ctypes.memmove(self.arena_ptr + addr, data, len(data))

    def run_and_compare(self, guest_pc: int, hle_name: str, x_in=None, s_in=None,
                        check_x0=False, check_s_regs=(), check_mem_ranges=(),
                        handler=None, tag=""):
        x_in = x_in or {}
        s_in = s_in or {}
        sp0 = STACK_BASE + STACK_SIZE - 0x400
        sent_x = {r: 0xDEAD000000000000 | (r << 8) | 0x5A for r in range(19, 30)}
        sent_q = {r: (0xCAFE0000 + r) | ((0xBEEF0000 + r) << 64) for r in range(8, 16)}

        # Snapshot memory before Unicorn
        snap_ranges = [(a, bytes(self.uc.mem_read(a, sz))) for a, sz in check_mem_ranges]

        # Run Unicorn
        self.uc_log = []
        self.c_log = []
        self.cur_handler = handler

        for r in range(31):
            self.uc.reg_write(UC_ARM64_REG_X0 + r, 0)
        for r, v in sent_x.items():
            self.uc.reg_write(UC_ARM64_REG_X0 + r, v)
        for r, v in sent_q.items():
            self.uc.reg_write(UC_ARM64_REG_Q0 + r, v)
        for r, v in x_in.items():
            self.uc.reg_write(UC_ARM64_REG_X0 + r, v & 0xFFFFFFFFFFFFFFFF)
        for r, bits in s_in.items():
            self.uc.reg_write(UC_ARM64_REG_Q0 + r, bits & 0xFFFFFFFF)
        self.uc.reg_write(UC_ARM64_REG_SP, sp0)
        self.uc.reg_write(UC_ARM64_REG_X30, RET_LR)

        self.uc.emu_start(guest_pc, RET_LR, count=200000)

        uc_x0 = self.uc.reg_read(UC_ARM64_REG_X0)
        uc_s = {r: self.uc.reg_read(UC_ARM64_REG_Q0 + r) & 0xFFFFFFFF for r in check_s_regs}
        uc_mem = [(a, bytes(self.uc.mem_read(a, sz))) for a, sz in check_mem_ranges]

        # Run C HLE
        cpu = Cpu()
        cpu.mem = self.arena_ptr
        cpu.sp = sp0
        cpu.x[30] = RET_LR
        for r, v in sent_x.items():
            cpu.x[r] = v
        for r, v in sent_q.items():
            raw = v.to_bytes(16, "little")
            for i in range(16):
                cpu.v[r].b[i] = raw[i]
        for r, v in x_in.items():
            cpu.x[r] = v & 0xFFFFFFFFFFFFFFFF
        for r, bits in s_in.items():
            raw = struct.pack("<I", bits & 0xFFFFFFFF)
            for i in range(4):
                cpu.v[r].b[i] = raw[i]

        getattr(self.lib, hle_name)(ctypes.byref(cpu))
        self.cur_handler = None

        # Verify callee-saved registers & SP & LR
        assert cpu.sp == sp0, f"[{tag}] SP mismatch: {hex(cpu.sp)} != {hex(sp0)}"
        assert cpu.x[30] == RET_LR, f"[{tag}] LR mismatch: {hex(cpu.x[30])} != {hex(RET_LR)}"
        for r, v in sent_x.items():
            assert cpu.x[r] == v, f"[{tag}] x[{r}] clobbered: {hex(cpu.x[r])} != {hex(v)}"
        for r, v in sent_q.items():
            got = int.from_bytes(bytes(cpu.v[r].b), "little")
            assert got == v, f"[{tag}] v[{r}] clobbered"

        if check_x0:
            assert int(cpu.x[0]) == uc_x0, f"[{tag}] x0 mismatch: C={hex(cpu.x[0])} UC={hex(uc_x0)}"
        for r in check_s_regs:
            c_bits = struct.unpack("<I", bytes(cpu.v[r].b[:4]))[0]
            assert c_bits == uc_s[r], (
                f"[{tag}] s{r} 0-ULP mismatch: C=0x{c_bits:08x} ({bits_f32(c_bits)}) "
                f"UC=0x{uc_s[r]:08x} ({bits_f32(uc_s[r])})"
            )
        assert self.c_log == self.uc_log, f"[{tag}] call log mismatch:\n  C ={self.c_log}\n  UC={self.uc_log}"

        for (a, ubytes), (_, _) in zip(uc_mem, snap_ranges):
            cbytes = ctypes.string_at(self.arena_ptr + a, len(ubytes))
            if cbytes != ubytes:
                for off in range(len(ubytes)):
                    if cbytes[off] != ubytes[off]:
                        raise AssertionError(
                            f"[{tag}] RAM diff at 0x{a+off:08x} (+0x{off:x}): "
                            f"C=0x{cbytes[off]:02x} UC=0x{ubytes[off]:02x}"
                        )


# ============================================================================
# Test suites for all 10 functions
# ============================================================================

def test_0101cbd0(r: DualRunner) -> int:
    passed = 0
    rng = random.Random(2701)
    cases = [
        (0, (1.0, 2.0, 3.0)),
        (0x40000000, (1.0, -2.5, 0.0)),
        (0x80000000, (-0.0, 0.0, -5.0)),
        (0xC0000000, (3.25, -1.75, 4.5)),
        (0x12345678, (10.5, -3.25, -7.125)),
        (0xFFFFFFFF, (0.125, 0.25, 0.5)),
    ]
    for _ in range(10):
        cases.append((rng.getrandbits(32), (rng.uniform(-50, 50), rng.uniform(-50, 50), rng.uniform(-50, 50))))
    # Null vec pointer
    r.reset_mem()
    r.run_and_compare(ADDR_0101CBD0, "hle_game_0101cbd0", {0: HEAP_BASE + 0x100, 1: 0}, tag="0101cbd0#null")
    passed += 1
    for i, (ang, vec) in enumerate(cases):
        r.reset_mem()
        ap = HEAP_BASE + 0x100
        vp = HEAP_BASE + 0x200
        r.w_u32(ap, ang)
        r.w_f32(vp, vec[0]); r.w_f32(vp + 4, vec[1]); r.w_f32(vp + 8, vec[2])
        r.run_and_compare(ADDR_0101CBD0, "hle_game_0101cbd0", {0: ap, 1: vp},
                          check_mem_ranges=[(vp, 16)], tag=f"0101cbd0#{i}")
        passed += 1
    return passed


def test_0101c9d0(r: DualRunner) -> int:
    passed = 0
    cases = [
        (0x00000000, 0x00000000, 0x18000000, 0x03000000, 0.125),
        (0x10000000, 0x11000000, 0x18000000, 0x03000000, 0.125),
        (0x10000000, 0x40000000, 0x18000000, 0x03000000, 0.125),
        (0x40000000, 0x10000000, 0x18000000, 0x03000000, 0.125),
        (0xF0000000, 0x10000000, 0x18000000, 0x03000000, 0.5),
        (0x10000000, 0xF0000000, 0x18000000, 0x03000000, 0.5),
        (0x00000000, 0x7FFFFFFF, 0x05000000, 0x01000000, 1.0),
        (0x00000000, 0x80000001, 0x05000000, 0x01000000, 1.0),
        (0x12345678, 0x98765432, 0x08000000, 0x00100000, float("nan")),
    ]
    for i, (cur, tgt, mx, mn, rate) in enumerate(cases):
        r.reset_mem()
        ap = HEAP_BASE + 0x100
        r.w_u32(ap, cur)
        r.run_and_compare(
            ADDR_0101C9D0, "hle_game_0101c9d0",
            {0: ap, 1: tgt, 2: mx, 3: mn}, {0: f32_bits(rate)},
            check_x0=True, check_mem_ranges=[(ap, 8)], tag=f"0101c9d0#{i}",
        )
        passed += 1
    return passed


def test_010582a0(r: DualRunner) -> int:
    passed = 0
    g_got = [(0x042d2438, 0x042d2440), (0x042d1868, 0x042d1870), (0x042d1878, 0x042d1880)]
    objs = [r.r_u64_both(o) for _, o in g_got]
    for i, (init_mask, query) in enumerate([
        (0b111, objs[0]), (0b111, objs[1]), (0b111, objs[2]),
        (0b111, 0x04555550), (0b000, objs[2]), (0b101, objs[1]),
    ]):
        r.reset_mem()
        for bit, (gg, _) in enumerate(g_got):
            gaddr = r.r_u64_both(gg)
            r.w_u8(gaddr, 1 if (init_mask & (1 << bit)) else 0)

        def h_rtti(kind, ctx, addr, log):
            x0 = r.get_x(kind, ctx, 0)
            log.append((hex(addr), hex(x0)))
            if addr == ADDR_CXA_GUARD_ACQ:
                r.set_x(kind, ctx, 0, 1)
            elif addr == ADDR_CXA_GUARD_REL:
                r.write_both(kind, ctx, x0, b"\x01")

        r.run_and_compare(
            ADDR_010582A0, "hle_game_010582a0", {0: query},
            check_x0=True, handler=h_rtti, tag=f"010582a0#{i}",
        )
        passed += 1
    return passed


def test_0118b470_and_01158620(r: DualRunner) -> int:
    passed = 0
    fm_slot = r.r_u64_both(0x042d0de8)
    for i, (fm_ok, a0_ok, f60, ret_h) in enumerate([
        (False, False, 0, 0.0), (True, False, 0, 0.0), (True, True, 1, 0.0),
        (True, True, 0, 12.75), (True, True, 0, -3.5),
    ]):
        r.reset_mem()
        fm = HEAP_BASE + 0x1000
        pos = HEAP_BASE + 0x2000
        out_attr = HEAP_BASE + 0x2100
        r.w_u64(fm_slot, fm if fm_ok else 0)
        if fm_ok:
            r.w_u64(fm + 0xa0, (HEAP_BASE + 0x3000) if a0_ok else 0)
            r.w_u8(fm + 0xf60, f60)
        r.w_f32(pos, 1.0); r.w_f32(pos + 4, 2.0); r.w_f32(pos + 8, 3.0)

        def h_7270(kind, ctx, addr, log):
            log.append((hex(addr), hex(r.get_x(kind, ctx, 0)), hex(r.get_x(kind, ctx, 1)), hex(r.get_x(kind, ctx, 2))))
            r.set_s0_bits(kind, ctx, f32_bits(ret_h))

        r.run_and_compare(
            ADDR_0118B470, "hle_game_0118b470", {0: pos, 1: out_attr},
            check_s_regs=(0,), handler=h_7270, tag=f"0118b470#{i}",
        )
        passed += 1

    # 0x01158620: initAndSampleHeight (clamp s1 < h, equal, greater, NaN)
    for i, (s1_val, h_val) in enumerate([(5.0, 8.25), (8.25, 5.0), (5.0, 5.0), (float("nan"), 5.0), (5.0, float("nan"))]):
        r.reset_mem()
        fm = HEAP_BASE + 0x1000
        ctx_va = HEAP_BASE + 0x3000
        pos_va = HEAP_BASE + 0x2000
        r.w_u64(fm_slot, fm)
        r.w_u64(fm + 0xa0, HEAP_BASE + 0x2500)
        r.w_u8(fm + 0xf60, 0)
        r.w_f32(pos_va, 10.5); r.w_f32(pos_va + 4, 2.5); r.w_f32(pos_va + 8, 30.25)
        r.w_f32(ctx_va + 0x4cbc, s1_val)

        def h_sample(kind, ctx, addr, log):
            log.append((hex(addr), hex(r.get_x(kind, ctx, 0)), hex(r.get_x(kind, ctx, 1))))
            r.set_s0_bits(kind, ctx, f32_bits(h_val))

        r.run_and_compare(
            ADDR_01158620, "hle_game_01158620", {0: ctx_va, 1: pos_va},
            check_mem_ranges=[(ctx_va, 0x20)], handler=h_sample, tag=f"01158620#{i}",
        )
        passed += 1
    return passed


def test_0115e120(r: DualRunner) -> int:
    passed = 0
    for mode in ("empty", "filtered_and_active"):
        r.reset_mem()
        mgr = HEAP_BASE + 0x1000
        ctx = HEAP_BASE + 0x3000
        sentinel = mgr + 0x48
        list_off = 0x08
        r.w_u32(mgr + 0x5c, list_off)
        r.w_u32(ctx + 0x4c9c, 99)        # skip_id
        r.w_u32(ctx + 0x4ca0, 0x00000004)  # req_mask

        if mode == "empty":
            r.w_u64(mgr + 0x50, sentinel)
        else:
            # 4 nodes: (1) mask mismatch, (2) skip_id match, (3) 0x01170fa0 no-op, (4) active STUB_COL_V48
            objs = [HEAP_BASE + 0x2000 + k * 0x80 for k in range(4)]
            vt_noop = HEAP_BASE + 0x2800
            vt_act  = HEAP_BASE + 0x2900
            r.w_u64(vt_noop + 0x48, 0x01170fa0)
            r.w_u64(vt_act  + 0x48, STUB_COL_V48)
            specs = [
                (vt_act,  10, 0x02),  # mask mismatch
                (vt_act,  99, 0x04),  # skip_id match
                (vt_noop, 11, 0x00),  # mask==0 passes, v48 is no-op 0x01170fa0
                (vt_act,  12, 0x04),  # active!
            ]
            r.w_u64(mgr + 0x50, objs[0] + list_off)
            for k, (vt, oid, omask) in enumerate(specs):
                o = objs[k]
                r.w_u64(o, vt)
                r.w_u32(o + 0x18, oid)
                r.w_u32(o + 0x1c, omask)
                nxt = (objs[k + 1] + list_off) if k + 1 < len(objs) else sentinel
                r.w_u64(o + list_off + 8, nxt)

        def h_col(kind, c, addr, log):
            log.append((hex(addr), hex(r.get_x(kind, c, 0)), hex(r.get_x(kind, c, 1))))
            if addr == ADDR_0115BBF0:
                r.set_x(kind, c, 0, mgr + 0x1230)  # verify x0 handoff to 0115cde0!
            elif addr == ADDR_0115CDE0:
                r.set_x(kind, c, 0, mgr + 0x4560)  # verify x0 handoff to 0115cf80!

        r.run_and_compare(
            ADDR_0115E120, "hle_game_0115e120", {0: mgr, 1: ctx},
            handler=h_col, tag=f"0115e120#{mode}",
        )
        passed += 1
    return passed


def test_017bd740_and_017c1d20_and_015425f0(r: DualRunner) -> int:
    passed = 0
    # 7. 0x017bd740: FieldUtl::snapPosToGround
    for i, (px, pz, hy) in enumerate([(12.3, 17.8, 4.5), (-7.2, -3.1, -1.25), (0.0, 5.0, 0.0), (25.0, -15.5, 9.75)]):
        r.reset_mem()
        pos = HEAP_BASE + 0x100
        r.w_f32(pos, px); r.w_f32(pos + 4, 0.0); r.w_f32(pos + 8, pz)

        def h_snap(kind, c, addr, log):
            log.append((hex(addr), hex(r.get_x(kind, c, 0)), r.get_x(kind, c, 1), r.get_x(kind, c, 2), r.get_s_bits(kind, c, 0)))
            r.set_s0_bits(kind, c, f32_bits(hy))

        r.run_and_compare(
            ADDR_017BD740, "hle_game_017bd740", {0: pos},
            check_s_regs=(0, 1, 2), handler=h_snap, tag=f"017bd740#{i}",
        )
        passed += 1

    # 8. 0x017c1d20: FieldUtl::checkCircleWaterOrCliff
    fm_slot = r.r_u64_both(0x042d0de8)
    for i, (flag, rad, px, pz, hit_cell) in enumerate([
        (1, 0.0, 10.0, 10.0, None),        # abs(r) < eps -> 1
        (1, 6.0, 10.0, 10.0, (2, 2)),      # center hit bit 13
        (0, 6.0, 10.0, 10.0, (2, 3)),      # ring hit bit 14
        (1, 6.0, 10.0, 10.0, None),        # miss all
        (0, 6.0, -2.0, 10.0, None),        # negative gx
    ]):
        r.reset_mem()
        fm = HEAP_BASE + 0x1000
        grid = HEAP_BASE + 0x2000
        cells = HEAP_BASE + 0x3000
        pos = HEAP_BASE + 0x100
        r.w_u64(fm_slot, fm)
        r.w_u64(fm + 0xa0, grid)
        w, h = 16, 16
        r.w_u32(grid + 0x30, w)
        r.w_u32(grid + 0x34, h)
        r.w_u32(grid + 0x60, w * h)
        r.w_u64(grid + 0x68, cells)
        if hit_cell is not None:
            gx, gz = hit_cell
            bit = (1 << 13) if (flag & 1) else (1 << 14)
            r.w_u32(cells + (w * gz + gx) * 4, bit)
        r.w_f32(pos, px); r.w_f32(pos + 4, 0.0); r.w_f32(pos + 8, pz)
        r.run_and_compare(
            ADDR_017C1D20, "hle_game_017c1d20", {0: pos, 1: flag}, {0: f32_bits(rad)},
            check_x0=True, tag=f"017c1d20#{i}",
        )
        passed += 1

    # 9. 0x015425f0: FieldUnit::updateRenderCache
    fmgr_slot = r.r_u64_both(0x042d0780)
    for i, (b8, has_obj, b130) in enumerate([(0, True, 0), (1, True, 2), (1, False, 2), (0, True, 2)]):
        r.reset_mem()
        self_va = HEAP_BASE + 0x1000
        fmgr = HEAP_BASE + 0x2000
        obj = HEAP_BASE + 0x3000
        r.w_u8(self_va + 8, b8)
        r.w_u8(self_va + 0x130, b130)
        r.w_u64(fmgr_slot, fmgr)
        r.w_u64(fmgr + 0xd0, obj if has_obj else 0)

        def h_rc(kind, c, addr, log):
            log.append((hex(addr), hex(r.get_x(kind, c, 0))))

        r.run_and_compare(
            ADDR_015425F0, "hle_game_015425f0", {0: self_va},
            check_mem_ranges=[(obj, 0x600)], handler=h_rc, tag=f"015425f0#{i}",
        )
        passed += 1
    return passed


def test_01bf66a0(r: DualRunner) -> int:
    passed = 0
    g_df0_slot = r.r_u64_both(0x042d0df0)
    cases = [
        # (name, v170_fn, g50, has_5a0, cc1b00_ret, pre5f0, post5f0, ab46, f328, f32a, d6900_ret)
        ("real_be9760_g50_0",      0x01be9760, 0, True,  0, 0, 1, 1, 0, 0, 1),
        ("real_be9760_sub_null",   0x01be9760, 1, False, 0, 1, 0, 1, 0, 1, 1),
        ("real_be9760_cc1b00_0",   0x01be9760, 1, True,  0, 0, 0, 0, 0, 1, 0),
        ("real_be9760_cc1b00_1",   0x01be9760, 1, True,  1, 1, 1, 1, 1, 0, 0),
        ("custom_v170_ret0",       STUB_NPC_V170, 1, True, 0, 0, 1, 1, 0, 1, 0),
        ("custom_v170_ret1",       STUB_NPC_V170, 1, True, 1, 1, 0, 0, 0, 0, 1),
    ]
    for name, v170_fn, g50, has_5a0, cc_ret, pre5f0, post5f0, ab46, f328, f32a, d69_ret in cases:
        r.reset_mem()
        self_va = HEAP_BASE + 0x1000
        npc = HEAP_BASE + 0x2000
        vt_npc = HEAP_BASE + 0x2800
        sub5a0 = HEAP_BASE + 0x2900
        sub2f8 = HEAP_BASE + 0x3000  # needs +0xab46 -> size 0xac00
        p338 = HEAP_BASE + 0x10000
        p340 = HEAP_BASE + 0x10100
        p348 = HEAP_BASE + 0x10110
        g_df0 = HEAP_BASE + 0x10200

        r.w_u64(g_df0_slot, g_df0)
        r.w_u32(g_df0 + 0x50, g50)

        r.w_u64(self_va + 0x350, npc)
        r.w_u64(npc, vt_npc)
        r.w_u64(vt_npc + 0x170, v170_fn)
        r.w_u64(npc + 0x5a0, sub5a0 if has_5a0 else 0)
        r.w_u32(npc + 0x5f0, pre5f0)
        r.w_u64(npc + 0x2f8, sub2f8)
        r.w_u64(sub2f8 + 0xab40, 0x00005000 if pre5f0 else 0x00000005)
        r.w_u8(sub2f8 + 0xab46, ab46)

        r.w_u32(self_va + 0x320, 0x40000000)
        r.w_u8(self_va + 0x328, f328)
        r.w_u8(self_va + 0x32a, f32a)
        r.w_u64(self_va + 0x338, p338)
        r.w_u64(self_va + 0x340, p340)
        r.w_u64(self_va + 0x348, p348)
        r.w_u32(p340, 0x10000000)
        r.w_u8(self_va + 0x597, 0x02)

        def h_npc(kind, c, addr, log):
            x0 = r.get_x(kind, c, 0)
            x1 = r.get_x(kind, c, 1)
            if addr == ADDR_01BE6A30:
                log.append((hex(addr), hex(x0), r.get_s_bits(kind, c, 0), r.get_s_bits(kind, c, 1), r.get_s_bits(kind, c, 2)))
            elif addr == ADDR_01046FA0:
                x8 = r.get_x(kind, c, 8)
                log.append((hex(addr), hex(x0), x1))
                r.write_both(kind, c, x8 + 4, struct.pack("<I", 0x01234567))
            else:
                log.append((hex(addr), hex(x0), x1 if addr in (ADDR_01BF6840, ADDR_01BE93E0, ADDR_017D6900, ADDR_01BF6370) else 0))
            if addr == ADDR_01CC1B00 or addr == STUB_NPC_V170:
                r.set_x(kind, c, 0, cc_ret)
            elif addr == ADDR_01069670:
                r.write_both(kind, c, npc + 0x5f0, struct.pack("<I", post5f0))
            elif addr == ADDR_017D4FF0:
                r.set_x(kind, c, 0, 77)
            elif addr == ADDR_017D6900:
                r.set_x(kind, c, 0, d69_ret)

        r.run_and_compare(
            ADDR_01BF66A0, "hle_game_01bf66a0", {0: self_va},
            check_mem_ranges=[(self_va, 0x600), (sub2f8 + 0xab40, 0x10), (p340, 0x20)],
            handler=h_npc, tag=f"01bf66a0#{name}",
        )
        passed += 1
    return passed


def main():
    tmp, lib = build_c_lib()
    try:
        main_img = load_main_image()
        r = DualRunner(main_img, lib)
        counts = {
            "0101cbd0 (Angle32::rotateVec3Y)":          test_0101cbd0(r),
            "0101c9d0 (Angle32::chase)":                test_0101c9d0(r),
            "010582a0 (ActorBase::checkDerivedRTTI)":   test_010582a0(r),
            "0118b470+01158620 (HeightWrap+SampleH)":   test_0118b470_and_01158620(r),
            "0115e120 (FieldColMgr::checkCollision)":   test_0115e120(r),
            "017bd740+017c1d20+015425f0 (FieldUtl/RC)": test_017bd740_and_017c1d20_and_015425f0(r),
            "01bf66a0 (NpcActionComp::calcPhase1)":     test_01bf66a0(r),
        }
        total = sum(counts.values())
        print("=== Tier-18 P1 Unicorn Differential Results ===")
        for k, v in counts.items():
            print(f"  PASS  {v:3d} cases  {k}")
        print(f"TOTAL: {total}/{total} PASSED (10 functions, 0 RAM diffs, 0 ULP diffs)")
    finally:
        tmp.cleanup()


if __name__ == "__main__":
    main()
