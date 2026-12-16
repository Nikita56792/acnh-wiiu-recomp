#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t37_xlink_p3.c (Tier-37 / Wave G Eng 4 — 47 functions):

  Batch 1 — Priority 1: Human XLink Entry & UserInstance::calc Chain (17 PCs):
    1. 0x010827a0  HumanXLinkComponent::calcPhase3
    2. 0x01088870  NpcXLinkComponent::calcImpl
    3. 0x0108b6e0  PlayerXLinkComponent::calcImpl
    4. 0x02655410  ELinkController::calc
    5. 0x0264a440  SLinkController::calc
    6. 0x0264ec90  Emitter/PropController::calc
    7. 0x0264f350  Emitter/PropController::calcState5
    8. 0x0264d900  Virtual thunk vt[+0x1a8]
    9. 0x0264d810  Virtual thunk vt[+0x180]
   10. 0x0264d8f0  Virtual thunk vt[+0x1a0]
   11. 0x0264d8e0  Virtual thunk vt[+0x198]
   12. 0x02656700  XLinkPropSync::syncEntry
   13. 0x02656710  XLinkPropSync::syncLoop
   14. 0x02653e80  UserInstance::postCalc3
   15. 0x02655a90  ELinkController::updateState4
   16. 0x02655c00  ELinkController::updateState5
   17. 0x0264ac00  SLinkController::updateState5

  Batch 2 — Priority 2: Human XLink Bone/Model Sync Core & Property Pushers (23 PCs):
   18. 0x025cd370  HumanXLinkBase::calc
   19. 0x025f6260  HumanXLinkUser::calcImpl
   20. 0x017cfc10  HumanModel::getBoneWorldMtx (0-ULP fmaf!)
   21. 0x025ccdb0  HumanXLinkBase::setBoneMtx4x4
   22. 0x02c58790  xlink2::UserInstance::setPropertyInt
   23. 0x02c58910  xlink2::UserInstance::setPropertyFloat
   24. 0x02656d80  XLinkPropHolder::setFloatBoth
   25. 0x02656de0  XLinkPropHolder::setIntBoth
   26. 0x017d5830  HumanModel::resolveAnimSlot
   27. 0x017d6d40  HumanModel::getScaledParamVec3
   28. 0x017d6eb0  HumanModel::calcHeadOffsetMtx
   29. 0x02663570  AnimInfo::ctor
   30. 0x017e2ab0  HumanModel::getWearSlotTable
   31. 0x0265ea90  XLinkUser::syncRootMtxMode
   32. 0x02ab81e0  Model::getBoundSphere
   33. 0x02c58630  xlink2::UserInstance::setActionSlotStr
   34. 0x02c586e0  xlink2::UserInstance::setActionSlotIdx
   35. 0x02c575b0  xlink2::UserInstance::setActiveFlag
   36. 0x02c57610  xlink2::UserInstance::killAllEvents
   37. 0x017d5970  HumanModel::getAnimLayerName
   38. 0x017d59b0  HumanModel::getAngleDeg
   39. 0x017d59f0  HumanModel::getDeltaAngleDeg
   40. 0x029aa0e0  sead::Random::getU32

  Batch 3 — Priority 3: XLink/World Intrusive Tree-Walk Chain (7 PCs):
   41. 0x02680a90  XLinkWorldMgr::calc
   42. 0x0267f3f0  XLinkWorldGroup::calcActive
   43. 0x0267f2b0  XLinkWorldGroup::updateFlags
   44. 0x0267f340  XLinkWorldGroup::cleanup
   45. 0x0267d840  XLinkWorldNode::calcRecursive
   46. 0x0267db60  XLinkWorldNode::updateFlagsRecursive
   47. 0x0267d630  XLinkWorldNode::cleanupRecursive

Unicorn executes REAL unstubbed ARM64 machine code from ACNH v1.0.0 `main` NSO
for all 47 functions AND all 29 inlined leaf functions (plus real early-out paths of
0x03202100 and 0x0298b8f0). Asserts 0 RAM diffs across heap + BSS + stack above SP,
0 ULP float diffs, exact return values, exact callee-saved register preservation,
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
HEAP_SIZE  = 0x00200000
ARENA_SIZE = 0x06700000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

# Writable BSS ranges touched by our 50 functions (reset + diff-checked every test!)
BSS_WATCH_RANGES = [
    (0x042d0600, 0x00004c00),
    (0x042e8d00, 0x00000600),
    (0x04311500, 0x00002100),
    (0x04344000, 0x00000200),
    (0x04a57300, 0x00000200),
    (0x04a73500, 0x00000100),
]

# All 50 HLE PCs (47 original + 3 Wave L WL-P23-2c)
HLE_PCS = [
    0x010827a0, 0x01088870, 0x0108b6e0, 0x010881e0, 0x01be97b0, 0x01dc0800,
    0x02655410, 0x0264a440, 0x0264ec90,
    0x0264f350, 0x0264d900, 0x0264d810, 0x0264d8f0, 0x0264d8e0, 0x02656700,
    0x02656710, 0x02653e80, 0x02655a90, 0x02655c00, 0x0264ac00,
    0x025cd370, 0x025f6260, 0x017cfc10, 0x025ccdb0, 0x02c58790, 0x02c58910,
    0x02656d80, 0x02656de0, 0x017d5830, 0x017d6d40, 0x017d6eb0, 0x02663570,
    0x017e2ab0, 0x0265ea90, 0x02ab81e0, 0x02c58630, 0x02c586e0, 0x02c575b0,
    0x02c57610, 0x017d5970, 0x017d59b0, 0x017d59f0, 0x029aa0e0,
    0x02680a90, 0x0267f3f0, 0x0267f2b0, 0x0267f340, 0x0267d840, 0x0267db60,
    0x0267d630,
]
HLE_FN_NAMES = [f"hle_game_{pc:08x}" for pc in HLE_PCS]

# Static external functions stubbed symmetrically in Unicorn & C
ADDR_MEMCPY   = 0x0320e430
ADDR_03202100 = 0x03202100
ADDR_0298B8F0 = 0x0298b8f0
ADDR_GUARD_ACQ = 0x0320e3e0
ADDR_GUARD_REL = 0x0320e3f0

EXT_STUBS = [
    0x01046c90, 0x01046e10, 0x010471d0, 0x010881e0, 0x0118b470, 0x0152b280,
    0x0152b3e0, 0x017c95d0, 0x017cc070, 0x017cf9a0, 0x017d6750, 0x017d8270,
    0x017d9720, 0x017d9790, 0x017e2900, 0x017e58c0, 0x017eaf80, 0x017f5f10,
    0x01a13760, 0x01a13820, 0x01a13fe0, 0x01b245b0, 0x01b28ec0, 0x01be97b0,
    0x01dc0800, 0x01f58890, 0x01f589e0, 0x01f58a10, 0x020504a0, 0x020504c0,
    0x020702f0, 0x02070480, 0x02070490, 0x025b7680, 0x025b79d0, 0x025f90c0,
    0x026474e0, 0x02647630, 0x0264efe0, 0x0264f0f0, 0x0264f1d0, 0x026500d0,
    0x02651bc0, 0x02651d70, 0x02652000, 0x026521a0, 0x02652430, 0x02656c10,
    0x0265a8e0, 0x0265aa60, 0x0265f8d0, 0x02662430, 0x02662800, 0x0267dc70,
    0x026811d0, 0x0298b440, 0x0298b4b0, 0x029a25a0, 0x029a25c0, 0x02ab6ad0,
    0x02ab7fe0, 0x02c45900, 0x02c4a790, 0x02c4dd40, 0x02c50060, 0x02c502f0,
    0x02c55d70, 0x02c56060, 0x02c57420, 0x02c574e0,
    ADDR_GUARD_ACQ, ADDR_GUARD_REL,
]

# Custom virtual-function stub addresses (48 slots at STUB_BASE + i*0x10)
CUSTOM_STUBS = [STUB_BASE + i * 0x10 for i in range(48)]
STUB_V0  = CUSTOM_STUBS[0]
STUB_V1  = CUSTOM_STUBS[1]
STUB_V2  = CUSTOM_STUBS[2]
STUB_V3  = CUSTOM_STUBS[3]
STUB_V4  = CUSTOM_STUBS[4]
STUB_V5  = CUSTOM_STUBS[5]
STUB_V6  = CUSTOM_STUBS[6]
STUB_V7  = CUSTOM_STUBS[7]
STUB_V8  = CUSTOM_STUBS[8]
STUB_V9  = CUSTOM_STUBS[9]
STUB_V10 = CUSTOM_STUBS[10]
STUB_V11 = CUSTOM_STUBS[11]
STUB_V12 = CUSTOM_STUBS[12]
STUB_V13 = CUSTOM_STUBS[13]
STUB_V14 = CUSTOM_STUBS[14]
STUB_V15 = CUSTOM_STUBS[15]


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


def build_c_lib():
    tmp = tempfile.TemporaryDirectory(prefix="t37_xlink_p3_test_")
    harness_c = Path(tmp.name) / "harness.c"
    harness_c.write_text(HARNESS_C)
    so_path = Path(tmp.name) / "libt37xlinkp3.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(harness_c),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t37_xlink_p3.c"),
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


def bits_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


class DualRunner:
    """Runs identical initial guest state on real ARM64 Unicorn and our C HLE."""

    def __init__(self, main_img: bytes, lib, ext_stubs=None):
        self.main_img = main_img
        self.lib = lib
        use_stubs = EXT_STUBS if ext_stubs is None else ext_stubs

        self.c_arena = (ctypes.c_uint8 * ARENA_SIZE)()
        self.c_arena_ptr = ctypes.addressof(self.c_arena)
        ctypes.memmove(self.c_arena_ptr + MAIN_BASE, main_img, len(main_img))

        self.uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)

        self.uc.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
        self.uc.mem_write(RET_LR, ARM64_RET_INSN)
        for s in CUSTOM_STUBS:
            self.uc.mem_write(s, ARM64_RET_INSN)

        main_map_sz = max((len(main_img) + 0xFFF) & ~0xFFF, 0x04000000)
        self.uc.mem_map(MAIN_BASE, main_map_sz, UC_PROT_ALL)
        self.uc.mem_write(MAIN_BASE, main_img)

        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        # Patch memcpy + all standard external stubs with RET
        self.uc.mem_write(ADDR_MEMCPY, ARM64_RET_INSN)
        for a in use_stubs:
            self.uc.mem_write(a, ARM64_RET_INSN)

        # Special post-fastpath patches for 0x03202100 and 0x0298b8f0:
        # 0x03202100: leave 0x03202100..0x03202114 real; patch 0x03202118 -> b #0x03202194
        self.uc.mem_write(0x03202118, struct.pack("<I", 0x1400001F))
        # 0x0298b8f0: leave 0x0298b8f0..0x0298b91c real; patch 0x0298b920 -> b #0x0298b90c
        self.uc.mem_write(0x0298b920, struct.pack("<I", 0x17FFFFFB))

        self.stub_addrs = (
            {ADDR_MEMCPY, 0x03202118, 0x0298b920}
            | set(use_stubs)
            | set(CUSTOM_STUBS)
        )
        self.uc_log = []
        self.c_log = []
        self.handler = None
        self._heap_dirty_end = HEAP_SIZE
        self._watched_bss = []

        self.uc.hook_add(UC_HOOK_CODE, self._uc_hook)
        self._c_cb = GUEST_CALL_CB(self._c_hook)
        self.lib.test_set_guest_callback(self._c_cb)

    def _default_guard_handle(self, kind, ctx, addr, log):
        if addr == ADDR_GUARD_ACQ:
            g = self.get_x(kind, ctx, 0)
            v = self.r_u8(kind, ctx, g)
            ret = 1 if (v & 1) == 0 else 0
            self.set_x(kind, ctx, 0, ret)
            log.append(("guard_acq", g, ret))
            return True
        if addr == ADDR_GUARD_REL:
            g = self.get_x(kind, ctx, 0)
            self.w_u8_ctx(kind, ctx, g, 1)
            log.append(("guard_rel", g))
            return True
        return False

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
        if address == 0x03202118:
            address = ADDR_03202100
        elif address == 0x0298b920:
            address = ADDR_0298B8F0
        if self._default_guard_handle("uc", uc, address, self.uc_log):
            return
        if self.handler is not None:
            self.handler("uc", uc, address, self.uc_log)

    def _c_hook(self, cpu_ptr, addr):
        if self._default_guard_handle("c", cpu_ptr.contents, addr, self.c_log):
            return
        if self.handler is not None:
            self.handler("c", cpu_ptr.contents, addr, self.c_log)

    def reset_mem(self, heap_check_sz=0x40000):
        self._heap_dirty_end = heap_check_sz
        zeros_heap = bytes(heap_check_sz)
        zeros_stack = bytes(STACK_SIZE)
        self.uc.mem_write(HEAP_BASE, zeros_heap)
        self.uc.mem_write(STACK_BASE, zeros_stack)
        ctypes.memset(self.c_arena_ptr + HEAP_BASE, 0, heap_check_sz)
        ctypes.memset(self.c_arena_ptr + STACK_BASE, 0, STACK_SIZE)
        # Restore watched BSS slices cleanly from original relocated main_img
        for base, sz in BSS_WATCH_RANGES:
            off = base - MAIN_BASE
            orig = self.main_img[off:off + sz]
            self.uc.mem_write(base, orig)
            ctypes.memmove(self.c_arena_ptr + base, orig, sz)

    def w_bytes(self, addr: int, data: bytes):
        self.uc.mem_write(addr, data)
        ctypes.memmove(self.c_arena_ptr + addr, data, len(data))

    def w_u8(self, addr: int, v: int):
        self.w_bytes(addr, struct.pack("<B", v & 0xFF))

    def w_u16(self, addr: int, v: int):
        self.w_bytes(addr, struct.pack("<H", v & 0xFFFF))

    def w_u32(self, addr: int, v: int):
        self.w_bytes(addr, struct.pack("<I", v & 0xFFFFFFFF))

    def w_u64(self, addr: int, v: int):
        self.w_bytes(addr, struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF))

    def w_f32(self, addr: int, f: float):
        self.w_bytes(addr, struct.pack("<f", f))

    def w_cstr(self, addr: int, s: str):
        self.w_bytes(addr, s.encode("ascii") + b"\x00")

    def r_u64_init(self, addr: int) -> int:
        off = addr - MAIN_BASE
        return struct.unpack_from("<Q", self.main_img, off)[0]

    def read_ctx(self, kind, ctx, addr, n):
        if kind == "uc":
            return bytes(ctx.mem_read(addr, n))
        return ctypes.string_at(self.c_arena_ptr + addr, n)

    def write_ctx(self, kind, ctx, addr, data: bytes):
        if kind == "uc":
            ctx.mem_write(addr, data)
        else:
            ctypes.memmove(self.c_arena_ptr + addr, data, len(data))

    def r_u8(self, kind, ctx, addr) -> int:
        return self.read_ctx(kind, ctx, addr, 1)[0]

    def r_u32(self, kind, ctx, addr) -> int:
        return struct.unpack("<I", self.read_ctx(kind, ctx, addr, 4))[0]

    def r_u64(self, kind, ctx, addr) -> int:
        return struct.unpack("<Q", self.read_ctx(kind, ctx, addr, 8))[0]

    def r_cstr(self, kind, ctx, addr, maxlen=128) -> str:
        raw = self.read_ctx(kind, ctx, addr, maxlen)
        z = raw.find(b"\x00")
        return raw[:z if z >= 0 else maxlen].decode("latin1")

    def w_u8_ctx(self, kind, ctx, addr, v):
        self.write_ctx(kind, ctx, addr, struct.pack("<B", v & 0xFF))

    def w_u32_ctx(self, kind, ctx, addr, v):
        self.write_ctx(kind, ctx, addr, struct.pack("<I", v & 0xFFFFFFFF))

    def w_u64_ctx(self, kind, ctx, addr, v):
        self.write_ctx(kind, ctx, addr, struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF))

    def w_f32_ctx(self, kind, ctx, addr, f):
        self.write_ctx(kind, ctx, addr, struct.pack("<f", f))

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

    def get_s_bits(self, kind, ctx, reg=0):
        if kind == "uc":
            q = ctx.reg_read(UC_ARM64_REG_Q0 + reg)
            return q & 0xFFFFFFFF
        return struct.unpack("<I", bytes(ctx.v[reg].b[:4]))[0]

    def set_s_bits(self, kind, ctx, reg, u32):
        u32 &= 0xFFFFFFFF
        if kind == "uc":
            ctx.reg_write(UC_ARM64_REG_Q0 + reg, u32)
        else:
            b = struct.pack("<I", u32) + b"\x00" * 12
            for i in range(16):
                ctx.v[reg].b[i] = b[i]

    def run_and_compare(
        self,
        guest_addr: int,
        x_regs: dict,
        s_regs: dict = None,
        check_ret_x0: bool = False,
        check_ret_w0: bool = False,
        check_ret_s0: bool = False,
        check_ret_s012: bool = False,
        extra_mem_ranges=None,
        handler=None,
        tag: str = "",
    ):
        c_fn_name = f"hle_game_{guest_addr:08x}"
        self.uc_log = []
        self.c_log = []
        self.handler = handler

        init_sp = STACK_BASE + STACK_SIZE - 0x1000
        sentinels_x = {
            19: 0x1111222233334419, 20: 0x1111222233334420,
            21: 0x1111222233334421, 22: 0x1111222233334422,
            23: 0x1111222233334423, 24: 0x1111222233334424,
            25: 0x1111222233334425, 26: 0x1111222233334426,
            27: 0x1111222233334427, 28: 0x1111222233334428,
            29: 0x1111222233334429, 30: RET_LR,
        }
        sentinels_q = {
            q: (0x0102030405060708090A0B0C0D0E0F00 | q)
            for q in range(8, 16)
        }
        uc_cs_map = {
            19: UC_ARM64_REG_X19, 20: UC_ARM64_REG_X20, 21: UC_ARM64_REG_X21,
            22: UC_ARM64_REG_X22, 23: UC_ARM64_REG_X23, 24: UC_ARM64_REG_X24,
            25: UC_ARM64_REG_X25, 26: UC_ARM64_REG_X26, 27: UC_ARM64_REG_X27,
            28: UC_ARM64_REG_X28, 29: UC_ARM64_REG_X29, 30: UC_ARM64_REG_X30,
        }
        uc_q_map = {
            8: UC_ARM64_REG_Q8, 9: UC_ARM64_REG_Q9, 10: UC_ARM64_REG_Q10,
            11: UC_ARM64_REG_Q11, 12: UC_ARM64_REG_Q12, 13: UC_ARM64_REG_Q13,
            14: UC_ARM64_REG_Q14, 15: UC_ARM64_REG_Q15,
        }

        self.uc.reg_write(UC_ARM64_REG_SP, init_sp)
        for r in range(9):
            self.uc.reg_write(UC_ARM64_REG_X0 + r, x_regs.get(r, 0))
        for r, val in sentinels_x.items():
            self.uc.reg_write(uc_cs_map[r], val)
        for q, val in sentinels_q.items():
            self.uc.reg_write(uc_q_map[q], val)
        for q in range(8):
            bits = 0
            if s_regs and q in s_regs:
                v = s_regs[q]
                bits = f32_bits(v) if isinstance(v, float) else (v & 0xFFFFFFFF)
            self.uc.reg_write(UC_ARM64_REG_Q0 + q, bits)

        cpu = Cpu()
        cpu.sp = init_sp
        cpu.mem = self.c_arena_ptr
        for r in range(9):
            cpu.x[r] = x_regs.get(r, 0)
        for r, val in sentinels_x.items():
            cpu.x[r] = val
        for q, val in sentinels_q.items():
            qb = q_to_bytes(val)
            for i in range(16):
                cpu.v[q].b[i] = qb[i]
        for q in range(8):
            bits = 0
            if s_regs and q in s_regs:
                v = s_regs[q]
                bits = f32_bits(v) if isinstance(v, float) else (v & 0xFFFFFFFF)
            self.set_s_bits("c", cpu, q, bits)

        try:
            self.uc.emu_start(guest_addr, RET_LR)
        except Exception as e:
            from unicorn.arm64_const import UC_ARM64_REG_PC
            pc = self.uc.reg_read(UC_ARM64_REG_PC)
            regs = " ".join(f"x{i}={hex(self.uc.reg_read(UC_ARM64_REG_X0+i))}" for i in range(9))
            raise RuntimeError(f"[{tag}] UC crash at pc={hex(pc)} ({regs}): {e}") from e

        c_fn = getattr(self.lib, c_fn_name)
        c_fn(ctypes.byref(cpu))

        uc_sp = self.uc.reg_read(UC_ARM64_REG_SP)
        assert uc_sp == init_sp and cpu.sp == init_sp, (
            f"[{tag}] SP mismatch: uc={hex(uc_sp)} c={hex(cpu.sp)}"
        )
        for r, exp in sentinels_x.items():
            uc_v = self.uc.reg_read(uc_cs_map[r])
            c_v  = int(cpu.x[r])
            assert uc_v == exp and c_v == exp, (
                f"[{tag}] X{r} clobbered: uc={hex(uc_v)} c={hex(c_v)} exp={hex(exp)}"
            )
        for q, exp in sentinels_q.items():
            exp_lo = exp & 0xFFFFFFFFFFFFFFFF
            uc_lo = self.uc.reg_read(uc_q_map[q]) & 0xFFFFFFFFFFFFFFFF
            c_lo  = bytes_to_q(bytes(cpu.v[q].b)) & 0xFFFFFFFFFFFFFFFF
            assert uc_lo == exp_lo and c_lo == exp_lo, (
                f"[{tag}] D{q} clobbered: uc={hex(uc_lo)} c={hex(c_lo)}"
            )

        if check_ret_x0:
            uc_x0 = self.uc.reg_read(UC_ARM64_REG_X0)
            c_x0  = int(cpu.x[0])
            assert uc_x0 == c_x0, f"[{tag}] X0 mismatch: uc={hex(uc_x0)} c={hex(c_x0)}"
        if check_ret_w0:
            uc_w0 = self.uc.reg_read(UC_ARM64_REG_X0) & 0xFFFFFFFF
            c_w0  = int(cpu.x[0]) & 0xFFFFFFFF
            assert uc_w0 == c_w0, f"[{tag}] W0 mismatch: uc={hex(uc_w0)} c={hex(c_w0)}"
        if check_ret_s0:
            uc_s0 = self.get_s_bits("uc", self.uc, 0)
            c_s0  = self.get_s_bits("c", cpu, 0)
            assert uc_s0 == c_s0, (
                f"[{tag}] S0 0-ULP mismatch: uc=0x{uc_s0:08x} ({bits_f32(uc_s0)}) "
                f"c=0x{c_s0:08x} ({bits_f32(c_s0)})"
            )
        if check_ret_s012:
            for lane in (0, 1, 2):
                uc_s = self.get_s_bits("uc", self.uc, lane)
                c_s  = self.get_s_bits("c", cpu, lane)
                assert uc_s == c_s, (
                    f"[{tag}] S{lane} 0-ULP mismatch: uc=0x{uc_s:08x} ({bits_f32(uc_s)}) "
                    f"c=0x{c_s:08x} ({bits_f32(c_s)})"
                )

        assert self.uc_log == self.c_log, (
            f"[{tag}] Call log mismatch!\n  UC: {self.uc_log}\n  C : {self.c_log}"
        )

        ranges = [(HEAP_BASE, self._heap_dirty_end)] + list(BSS_WATCH_RANGES)
        if extra_mem_ranges:
            ranges.extend(extra_mem_ranges)
        for base, sz in ranges:
            uc_mem = bytes(self.uc.mem_read(base, sz))
            c_mem  = ctypes.string_at(self.c_arena_ptr + base, sz)
            if uc_mem != c_mem:
                for i in range(sz):
                    if uc_mem[i] != c_mem[i]:
                        raise AssertionError(
                            f"[{tag}] RAM mismatch at 0x{base+i:08x} (+0x{i:x}): "
                            f"uc=0x{uc_mem[i]:02x} c=0x{c_mem[i]:02x}"
                        )


# ============================================================================
# Helper fixture builders
# ============================================================================

def setup_xlink_user_inst(
    r: DualRunner, base: int,
    sys_va: int, res_va: int, prop_arr: int, def_arr: int,
    sys78=1, sys79=0, res_b0=1, res_mask=0xFFFFFFFFFFFFFFFF,
    pcnt=32, prop_types=None,
):
    """Build a valid xlink2::UserInstance at `base` for setPropertyInt/Float/Action tests."""
    # sys
    r.w_u8(sys_va + 0x78, sys78)
    r.w_u8(sys_va + 0x79, sys79)
    # user (p30) at base + 0x100
    user_va = base + 0x100
    user_vt = base + 0x200
    p18_va  = base + 0x180
    r.w_u64(base + 0x30, user_va)
    r.w_u64(base + 0x78, prop_arr)
    r.w_u64(user_va + 0x00, user_vt)
    r.w_u64(user_vt + 0x20, STUB_V14)  # 0x02c56a80 -> vt[+0x20] returns sys_va
    r.w_u64(user_va + 0x18, p18_va)
    r.w_u16(user_va + 0x44, pcnt)
    r.w_u64(user_va + 0x48, def_arr)
    # p18
    r.w_u64(p18_va + 0x00, user_vt)
    r.w_u32(p18_va + 0x10, 0)
    r.w_u64(p18_va + 0x18, res_va)
    # res
    if res_va:
        r.w_u8(res_va + 0xb0, res_b0)
        r.w_u64(res_va + 0x98, res_mask)
    # defs
    if def_arr:
        for i in range(pcnt):
            def_i = def_arr + 0x400 + i * 0x80
            r.w_u64(def_arr + i * 8, def_i)
            t = prop_types.get(i, 0) if prop_types else 0
            r.w_u32(def_i + 0x60, t)
    return user_va


# ============================================================================
# Batch 3 (7 PCs): XLinkWorldMgr / Group / Node intrusive tree-walk
# ============================================================================

def _link_intrusive_list(r: DualRunner, head_va: int, nodes: list, link_off: int):
    """Build sead::OffsetList: head+0=mPrev, head+8=mNext, head+0x10=mCount, head+0x14=mOffset."""
    r.w_u32(head_va + 0x10, len(nodes))
    r.w_u32(head_va + 0x14, link_off & 0xFFFFFFFF)
    if not nodes:
        r.w_u64(head_va + 0x00, head_va)
        r.w_u64(head_va + 0x08, head_va)
        return
    links = [n + link_off for n in nodes]
    r.w_u64(head_va + 0x08, links[0])   # head.mNext = first
    r.w_u64(head_va + 0x00, links[-1])  # head.mPrev = last
    for i, lnk in enumerate(links):
        prev_p = head_va if i == 0 else links[i - 1]
        next_p = head_va if i == len(links) - 1 else links[i + 1]
        r.w_u64(lnk + 0x00, prev_p)
        r.w_u64(lnk + 0x08, next_p)


def test_batch3_tree_walk(r: DualRunner) -> int:
    cases = 0

    def make_node(va, vt, a8=4, mask=0, active=1, children=None, child_off=0x20):
        r.w_u64(va + 0x00, vt)
        r.w_u32(va + 0xa8, a8)
        r.w_u32(va + 0x160, mask)
        r.w_u8(va + 0x164, active)
        _link_intrusive_list(r, va + 0x68, children or [], child_off)

    def make_group(va, c0=4, nodes=None, node_off=0x20):
        r.w_u32(va + 0xc0, c0)
        _link_intrusive_list(r, va + 0x58, nodes or [], node_off)

    def h(kind, ctx, addr, log):
        if addr == 0x029a25a0:
            log.append(("cs_lock", r.get_x(kind, ctx, 0)))
        elif addr == 0x029a25c0:
            log.append(("cs_unlock", r.get_x(kind, ctx, 0)))
        elif addr in (STUB_V0, STUB_V1, STUB_V2, STUB_V3, STUB_V4, STUB_V5):
            log.append(("vcall", addr, r.get_x(kind, ctx, 0)))
        elif addr == 0x0267dc70:
            log.append(("0267dc70", r.get_x(kind, ctx, 0)))
        elif addr == 0x026811d0:
            log.append(("026811d0", r.get_x(kind, ctx, 0), r.get_x(kind, ctx, 1)))
        else:
            raise AssertionError(f"Unexpected call {hex(addr)}")

    # 1) 0x0267d840 (calcRecursive): inactive, leaf active, 2-level tree
    for active_root, active_c1 in [(0, 1), (1, 0), (1, 1)]:
        r.reset_mem()
        vt = HEAP_BASE + 0x100
        r.w_u64(vt + 0x90, STUB_V0)
        n_root = HEAP_BASE + 0x1000
        n_c1   = HEAP_BASE + 0x1400
        n_c2   = HEAP_BASE + 0x1800
        n_gc   = HEAP_BASE + 0x1C00
        make_node(n_gc,   vt, active=1)
        make_node(n_c1,   vt, active=active_c1, children=[n_gc], child_off=0x18)
        make_node(n_c2,   vt, active=1)
        make_node(n_root, vt, active=active_root, children=[n_c1, n_c2], child_off=0x18)
        r.run_and_compare(0x0267d840, {0: n_root}, handler=h, tag=f"d840_{active_root}_{active_c1}")
        cases += 1

    # 2) 0x0267db60 (updateFlagsRecursive): w20=0/1, a8=3/4, mask hit/miss, 2-level tree
    for w20 in (0, 1):
        for gmask in (0x0, 0x2, 0xFF):
            r.reset_mem()
            # Setup global 0x042d0c80 -> ptr -> obj (+0x418 -> p418 (+8 = gmask))
            g_ptr = HEAP_BASE + 0x200
            g_obj = HEAP_BASE + 0x300
            p418  = HEAP_BASE + 0x800
            r.w_u64(0x042d0c80, g_ptr)
            r.w_u64(g_ptr, g_obj)
            r.w_u64(g_obj + 0x418, p418)
            r.w_u32(p418 + 8, gmask)
            vt = HEAP_BASE + 0x100
            r.w_u64(vt + 0x20, STUB_V1)
            r.w_u64(vt + 0x70, STUB_V2)
            r.w_u64(vt + 0x78, STUB_V3)
            n_root = HEAP_BASE + 0x1000
            n_c1   = HEAP_BASE + 0x1400
            n_c2   = HEAP_BASE + 0x1800
            make_node(n_c1,   vt, a8=3, mask=0x02, active=0)
            make_node(n_c2,   vt, a8=4, mask=0x04, active=0)
            make_node(n_root, vt, a8=3, mask=0x01, active=0, children=[n_c1, n_c2], child_off=0x28)
            r.run_and_compare(0x0267db60, {0: n_root, 1: w20}, handler=h, tag=f"db60_{w20}_{gmask}")
            cases += 1

    # 3) 0x0267d630 (cleanupRecursive): a8 in {4,5,6,7,8}, 2-level reverse walk
    for a8_vals in [(4, 5, 8), (6, 7, 5)]:
        r.reset_mem()
        vt = HEAP_BASE + 0x100
        n_root = HEAP_BASE + 0x1000
        n_c1   = HEAP_BASE + 0x1400
        n_c2   = HEAP_BASE + 0x1800
        make_node(n_c1,   vt, a8=a8_vals[1])
        make_node(n_c2,   vt, a8=a8_vals[2])
        make_node(n_root, vt, a8=a8_vals[0], children=[n_c1, n_c2], child_off=0x30)
        r.run_and_compare(0x0267d630, {0: n_root}, handler=h, tag=f"d630_{a8_vals}")
        cases += 1

    # 4) 0x0267f3f0, 0x0267f2b0, 0x0267f340 (Group calcActive/updateFlags/cleanup)
    for c0 in (2, 3, 4, 5, 6):
        r.reset_mem()
        g_ptr = HEAP_BASE + 0x200
        g_obj = HEAP_BASE + 0x300
        p418  = HEAP_BASE + 0x800
        r.w_u64(0x042d0c80, g_ptr)
        r.w_u64(g_ptr, g_obj)
        r.w_u64(g_obj + 0x418, p418)
        r.w_u32(p418 + 8, 0)
        mgr_ptr = HEAP_BASE + 0x900
        mgr_obj = HEAP_BASE + 0xA00
        r.w_u64(0x042d3fa0, mgr_ptr)
        r.w_u64(mgr_ptr, mgr_obj)
        vt = HEAP_BASE + 0x100
        r.w_u64(vt + 0x20, STUB_V1)
        r.w_u64(vt + 0x70, STUB_V2)
        r.w_u64(vt + 0x78, STUB_V3)
        r.w_u64(vt + 0x90, STUB_V0)
        grp = HEAP_BASE + 0x2000
        n1  = HEAP_BASE + 0x2400
        n2  = HEAP_BASE + 0x2800
        make_node(n1, vt, a8=5, mask=0, active=1)
        make_node(n2, vt, a8=3, mask=0, active=0)
        make_group(grp, c0=c0, nodes=[n1, n2], node_off=0x20)
        r.run_and_compare(0x0267f3f0, {0: grp}, handler=h, tag=f"f3f0_c0_{c0}")
        r.run_and_compare(0x0267f2b0, {0: grp}, handler=h, tag=f"f2b0_c0_{c0}")
        r.run_and_compare(0x0267f340, {0: grp}, handler=h, tag=f"f340_c0_{c0}")
        cases += 3

    # 5) 0x02680a90 (XLinkWorldMgr::calc): empty & multi-group, p560==0 and !=0
    for with_groups in (False, True):
        for with_p560 in (False, True):
            r.reset_mem()
            g_ptr = HEAP_BASE + 0x200
            g_obj = HEAP_BASE + 0x300
            p418  = HEAP_BASE + 0x800
            r.w_u64(0x042d0c80, g_ptr)
            r.w_u64(g_ptr, g_obj)
            r.w_u64(g_obj + 0x418, p418)
            r.w_u32(p418 + 8, 0x04)
            mgr_ptr = HEAP_BASE + 0x900
            mgr_obj = HEAP_BASE + 0xA00
            r.w_u64(0x042d3fa0, mgr_ptr)
            r.w_u64(mgr_ptr, mgr_obj)
            vt = HEAP_BASE + 0x100
            r.w_u64(vt + 0x20, STUB_V1)
            r.w_u64(vt + 0x70, STUB_V2)
            r.w_u64(vt + 0x78, STUB_V3)
            r.w_u64(vt + 0x90, STUB_V0)
            p560_vt = HEAP_BASE + 0x180
            r.w_u64(p560_vt + 0x28, STUB_V4)
            r.w_u64(p560_vt + 0x30, STUB_V5)
            wmgr = HEAP_BASE + 0x3000
            if with_p560:
                p560 = HEAP_BASE + 0x3800
                r.w_u64(p560, p560_vt)
                r.w_u64(wmgr + 0x560, p560)
            if with_groups:
                grp1 = HEAP_BASE + 0x4000
                grp2 = HEAP_BASE + 0x4400
                n1   = HEAP_BASE + 0x4800
                n2   = HEAP_BASE + 0x4C00
                make_node(n1, vt, a8=6, mask=0x00, active=1)
                make_node(n2, vt, a8=3, mask=0x04, active=0)
                make_group(grp1, c0=5, nodes=[n1], node_off=0x18)
                make_group(grp2, c0=6, nodes=[n2], node_off=0x18)
                _link_intrusive_list(r, wmgr + 0x508, [grp1, grp2], 0x10)
            else:
                _link_intrusive_list(r, wmgr + 0x508, [], 0x10)
            r.run_and_compare(0x02680a90, {0: wmgr}, handler=h, tag=f"80a90_{with_groups}_{with_p560}")
            cases += 1

    return cases


# ============================================================================
# Batch 1A: Virtual Thunks, 0x010827a0, 0x0264f350, 0x0264ec90, 0x02655a90/c00,
#           0x0264ac00, 0x02655410, 0x0264a440, 0x02656700/710, 0x02653e80
# ============================================================================

def test_batch1_thunks_and_entry(r: DualRunner) -> int:
    cases = 0

    def h(kind, ctx, addr, log):
        if addr == STUB_V2:
            log.append((hex(addr), r.get_x(kind, ctx, 0), r.get_x(kind, ctx, 1)))
        else:
            log.append((hex(addr), r.get_x(kind, ctx, 0)))

    # 0x0264d900, 0x0264d810 (skip 0x025cd960 & custom), 0x0264d8f0 (custom), 0x0264d8e0
    for pc, off, targets in [
        (0x0264d900, 0x1a8, [STUB_V0]),
        (0x0264d810, 0x180, [0x025cd960, STUB_V1]),
        (0x0264d8f0, 0x1a0, [STUB_V2]),
        (0x0264d8e0, 0x198, [STUB_V3]),
    ]:
        for t in targets:
            r.reset_mem()
            obj = HEAP_BASE + 0x1000
            vt  = HEAP_BASE + 0x1200
            r.w_u64(obj, vt)
            r.w_u64(vt + off, t)
            r.run_and_compare(pc, {0: obj, 1: 0xABCD}, handler=h, tag=f"thunk_{pc:x}_{t:x}")
            cases += 1

    # 0x010827a0: custom vt[+0x170]
    r.reset_mem()
    obj = HEAP_BASE + 0x1000
    vt  = HEAP_BASE + 0x1200
    r.w_u64(obj, vt)
    r.w_u64(vt + 0x170, STUB_V4)
    r.w_u8(obj + 0x2e0, 0x7F)
    r.run_and_compare(0x010827a0, {0: obj}, handler=h, tag="010827a0_custom")
    cases += 1

    return cases


def test_batch1_prop_ctrl(r: DualRunner) -> int:
    cases = 0

    def make_h(mut_st=None):
        def h(kind, ctx, addr, log):
            x0 = r.get_x(kind, ctx, 0)
            x1 = r.get_x(kind, ctx, 1)
            x2 = r.get_x(kind, ctx, 2)
            s0 = r.get_s_bits(kind, ctx, 0)
            if addr == ADDR_03202100:
                log.append(("03202100", x0))
            elif addr in (0x0264efe0, 0x0264f0f0, 0x0264f1d0):
                log.append((hex(addr), x0, x1, s0))
                if mut_st is not None:
                    r.w_u32_ctx(kind, ctx, x0 + 0x0c, mut_st)
            elif addr == 0x02651bc0:
                log.append(("02651bc0", x0, x1, x2))
                if mut_st is not None:
                    r.w_u32_ctx(kind, ctx, x2 - 0x1428 + 0x0c, mut_st)
            elif addr in (STUB_V0, STUB_V1, STUB_V2):
                log.append(("vcall", addr, x0))
            else:
                raise AssertionError(f"Unexpected {hex(addr)}")
        return h

    # 1) 0x0264f350: flags, s0 threshold (0x4655e400=13689.0f), w20=0/1, st=3/5/6, rs=2/3, 03202100 skip/hit, d810 skip/custom
    for flags, s0, w20, st, rs, p18_fn, has_18 in [
        (0x04, 15000.0, 0, 3, 3, 0x025cd960, 0),
        (0x04, 15000.0, 0, 3, 2, STUB_V1,    1),
        (0x04, 15000.0, 1, 6, 3, STUB_V1,    1),
        (0x04, 15000.0, 1, 6, 2, 0x025cd960, 0),
        (0x04, 15000.0, 1, 5, 0, STUB_V1,    1),
        (0x04, -1.0,    0, 5, 0, STUB_V1,    0),
        (0x00, 20000.0, 1, 5, 0, STUB_V1,    1),
        (0x04, 10000.0, 0, 3, 2, STUB_V1,    0),
    ]:
        r.reset_mem()
        obj = HEAP_BASE + 0x1000
        p18 = HEAP_BASE + 0x3000
        vt  = HEAP_BASE + 0x3200
        r.w_u8(obj + 8, flags)
        r.w_u32(obj + 0x0c, st)
        r.w_u64(obj + 0x18, p18)
        r.w_u64(obj + 0x1428 + 0x18, 0x1234 if has_18 else 0)
        r.w_u32(obj + 0x1430, rs)
        r.w_u64(p18, vt)
        r.w_u64(vt + 0x1a8, STUB_V0)
        r.w_u64(vt + 0x180, p18_fn)
        r.run_and_compare(0x0264f350, {0: obj, 1: w20}, s_regs={0: s0}, handler=make_h(), tag=f"f350_{flags}_{st}_{rs}_{w20}")
        cases += 1

    # 2) 0x0264ec90: early-out combos + states 0..7
    for w8, w21, x20_en in [(1, 0, 0), (4, 0, 0), (4, 1, 0), (4, 0, 1), (0, 0, 0)]:
        r.reset_mem()
        obj = HEAP_BASE + 0x1000
        x1  = HEAP_BASE + 0x0800
        x20 = (HEAP_BASE + 0x0900) if x20_en else 0
        r.w_u8(obj + 8, w8)
        r.w_u32(obj + 0x0c, 7)
        r.w_u8(x1 + 1, w21)
        r.run_and_compare(0x0264ec90, {0: obj, 1: x1, 2: x20}, handler=make_h(), tag=f"ec90_early_{w8}_{w21}_{x20_en}")
        cases += 1

    for st, w22, w21, flags, rs, mut_st, has_18 in [
        (0, 0, 0, 0, 0, 1, 0),
        (0, 1, 0, 0, 0, 0, 0),
        (1, 0, 0, 0, 0, 2, 0),
        (1, 1, 0, 0, 0, 1, 0),
        (2, 0, 0, 0, 2, 3, 1),
        (2, 1, 0, 0, 3, 3, 0),
        (3, 0, 0, 4, 2, None, 1),
        (3, 1, 0, 4, 2, None, 0),
        (3, 0, 0, 0, 3, None, 0),
        (4, 0, 0, 4, 0, 5, 1),
        (4, 0, 1, 4, 0, 6, 0),
        (4, 1, 0, 4, 0, None, 0),
        (4, 1, 1, 0, 0, None, 0),
        (5, 0, 1, 4, 0, None, 1),
        (6, 1, 0, 4, 3, None, 1),
        (6, 0, 0, 4, 2, None, 0),
        (6, 0, 0, 4, 3, None, 0),
    ]:
        r.reset_mem()
        obj = HEAP_BASE + 0x1000
        x1  = HEAP_BASE + 0x0800
        x20 = HEAP_BASE + 0x0900
        p18 = HEAP_BASE + 0x3000
        vt  = HEAP_BASE + 0x3200
        mgr_ptr = HEAP_BASE + 0x0600
        mgr_obj = HEAP_BASE + 0x0700
        r.w_u64(0x043134a8, mgr_ptr)
        r.w_u64(mgr_ptr, mgr_obj)
        r.w_u64(x20 + 8, 0x55667788)
        r.w_u8(x1 + 0, w22)
        r.w_u8(x1 + 1, w21)
        r.w_u8(obj + 8, flags)
        r.w_u32(obj + 0x0c, st)
        r.w_u64(obj + 0x18, p18)
        r.w_u64(obj + 0x1428 + 0x18, 0x99 if has_18 else 0)
        r.w_u32(obj + 0x1430, rs)
        r.w_u64(p18, vt)
        r.w_u64(vt + 0x198, STUB_V2)
        r.w_u64(vt + 0x1a8, STUB_V0)
        r.w_u64(vt + 0x180, STUB_V1)
        r.run_and_compare(0x0264ec90, {0: obj, 1: x1, 2: x20}, handler=make_h(mut_st), tag=f"ec90_st{st}_{w22}_{w21}_{flags}_{rs}")
        cases += 1

    return cases


def test_batch1_elink_slink(r: DualRunner) -> int:
    cases = 0

    def make_h(c45900_ret=0, dist_val=100.0, mut_st_map=None):
        def h(kind, ctx, addr, log):
            x0 = r.get_x(kind, ctx, 0)
            x1 = r.get_x(kind, ctx, 1)
            x2 = r.get_x(kind, ctx, 2)
            if addr == ADDR_03202100:
                log.append(("03202100", x0))
            elif addr == 0x020702f0:
                r.w_f32_ctx(kind, ctx, x0, dist_val)
                log.append(("020702f0", x1, f32_bits(dist_val)))
            elif addr == 0x02c45900:
                log.append(("02c45900", x0))
                r.set_x(kind, ctx, 0, c45900_ret)
            elif addr in (0x02c4a790, 0x02c56060, 0x02c574e0):
                log.append((hex(addr), x0))
            elif addr in (0x02c502f0, 0x02c55d70):
                log.append((hex(addr), x0, x1))
            elif addr in (0x02652000, 0x02652430, 0x02651d70, 0x026521a0):
                if addr in (0x02651d70, 0x026521a0):
                    req = r.read_ctx(kind, ctx, x1, 0x58)
                    log.append((hex(addr), x0, req))
                else:
                    log.append((hex(addr), x0, x1, x2))
            elif addr == 0x026474e0:
                log.append(("026474e0", x0))
            elif addr == 0x02647630:
                s1 = r.r_cstr(kind, ctx, r.r_u64(kind, ctx, x1 + 8))
                log.append(("02647630", x0, s1))
            elif addr == STUB_V14:
                r.set_x(kind, ctx, 0, HEAP_BASE + 0x500)
            elif addr == STUB_V5:
                r.set_x(kind, ctx, 0, HEAP_BASE + 0x480)
                log.append(("sys_getlock", x0))
            elif addr in (STUB_V0, STUB_V1, STUB_V2, STUB_V3, STUB_V4, STUB_V6, STUB_V7):
                log.append(("vcall", addr, x0))
            else:
                raise AssertionError(f"Unexpected {hex(addr)}")
            if mut_st_map and addr in mut_st_map:
                off_st, new_st = mut_st_map[addr]
                r.w_u32_ctx(kind, ctx, off_st, new_st)
        return h

    # 1) 0x02655a90 (ELink updateState4): flags, s0 ranges, "Doubutsugo" match/mismatch, p20 active/unload
    for flags, s0, name, p20_18, c45900_ret, w2, st in [
        (0x04, 35000.0, "Doubutsugo_Test", 0, 0, 0, 4),
        (0x04, 35000.0, "OtherName",       1, 0, 0, 4),
        (0x04, 35000.0, "OtherName",       0, 1, 0, 4),
        (0x04, 35000.0, "OtherName",       0, 0, 0, 4),
        (0x04, 25000.0, "OtherName",       0, 0, 0, 4),
        (0x04, 10000.0, "OtherName",       0, 0, 0, 4),
        (0x04, -5.0,    "OtherName",       0, 0, 0, 4),
        (0x00, 10000.0, "OtherName",       0, 0, 0, 4),
        (0x00, 10000.0, "OtherName",       0, 0, 1, 4),
    ]:
        r.reset_mem()
        obj = HEAP_BASE + 0x1000
        x20 = HEAP_BASE + 0x1800
        p20 = HEAP_BASE + 0x2000
        s_va = HEAP_BASE + 0x2800
        mgr_ptr = HEAP_BASE + 0x0600
        mgr_obj = HEAP_BASE + 0x0700
        r.w_u64(0x04313570, mgr_ptr)
        r.w_u64(mgr_ptr, mgr_obj)
        r.w_cstr(s_va, name)
        r.w_u8(obj + 8, flags)
        r.w_u32(obj + 0x10, st)
        r.w_u64(obj + 0x20, p20)
        r.w_u64(obj + 0x30, s_va)
        r.w_u64(x20 + 0x18, 0xAABBCCDD)
        # Setup p20 as a valid UserInstance for 0x02c57610 (killAllEvents)
        sysv = HEAP_BASE + 0x500
        svt  = HEAP_BASE + 0x400
        lck  = HEAP_BASE + 0x480
        lvt  = HEAP_BASE + 0x4C0
        r.w_u64(sysv, svt); r.w_u64(svt + 0x38, STUB_V5)
        r.w_u64(lck, lvt); r.w_u64(lvt + 0x10, STUB_V6); r.w_u64(lvt + 0x18, STUB_V7)
        setup_xlink_user_inst(r, p20, sysv, 0, 0, 0, 1, 1, 0, 0, 0)
        ev0 = HEAP_BASE + 0x2A00
        _link_intrusive_list(r, p20 + 0x08, [ev0] if p20_18 else [], 0x10)
        r.w_u32(p20 + 0x18, p20_18)
        r.w_u32(p20 + 0x28, 0x33)
        r.run_and_compare(0x02655a90, {0: obj, 1: x20, 2: w2}, s_regs={0: s0},
                          handler=make_h(c45900_ret), tag=f"55a90_{name[:4]}_{s0}_{p20_18}_{c45900_ret}_{w2}")
        cases += 1

    # 2) 0x02655c00 (ELink updateState5) & 0x0264ac00 (SLink updateState5)
    for pc, thr, off_2100, off_rs in [(0x02655c00, 22000.0, 0x88, 0x90), (0x0264ac00, 60000.0, 0x38, 0x40)]:
        for flags, s0, w1, w2, st, rs, has_18 in [
            (0x04, thr,  0, 0, 3, 3, 1),
            (0x04, thr,  0, 1, 3, 2, 0),
            (0x00, 0.0,  1, 1, 6, 3, 1),
            (0x00, 0.0,  1, 0, 6, 2, 0),
            (0x04, thr,  0, 0, 5, 0, 0),
            (0x04, 1.0,  0, 1, 5, 0, 0),
        ]:
            r.reset_mem()
            obj = HEAP_BASE + 0x1000
            p20 = HEAP_BASE + 0x2000
            r.w_u8(obj + 8, flags)
            r.w_u32(obj + 0x10, st)
            r.w_u64(obj + 0x20, p20)
            r.w_u64(obj + off_2100 + 0x18, 0x777 if has_18 else 0)
            r.w_u32(obj + off_rs, rs)
            r.w_u8(p20 + 0xd8, 0x55)
            r.run_and_compare(pc, {0: obj, 1: w1, 2: w2}, s_regs={0: s0},
                              handler=make_h(), tag=f"{pc:x}_{st}_{rs}_{w1}_{w2}")
            cases += 1

    # 3) 0x02655410 (ELink calc) & 0x0264a440 (SLink calc): ALL 7 states + ALL distance buckets + bit 0x20!
    for is_slink in (False, True):
        pc = 0x0264a440 if is_slink else 0x02655410
        mgr_glob = 0x043133a0 if is_slink else 0x04313570
        off_2100 = 0x38 if is_slink else 0x88
        off_rs   = 0x40 if is_slink else 0x90
        d_near   = 100.0 if not is_slink else 180.0
        d_mid    = 175.0 if not is_slink else 350.0
        d_load   = 190.0 if not is_slink else 380.0
        d_far    = 250.0 if not is_slink else 450.0
        for st, w21, w22, flags, dist, rs, res_ready, has_18, p20_18, has_pos in [
            (0, 0, 0, 0x04, d_near, 0, 0, 0, 0, True),   # flags&0x20==0 early out
            (0, 0, 0, 0x21, d_near, 0, 0, 0, 0, True),   # flags&1!=0 early out
            (0, 0, 0, 0x24, d_near, 0, 1, 0, 0, True),   # st=0 near -> 1 -> 2
            (0, 0, 0, 0x24, d_far,  0, 0, 0, 0, True),   # st=0 far (stay 0)
            (0, 0, 0, 0x24, d_near, 0, 0, 0, 0, False),  # st=0 pos==0
            (1, 0, 0, 0x24, d_near, 0, 1, 0, 0, True),   # st=1 ready + near -> 2 -> 3
            (1, 0, 0, 0x24, d_far,  0, 0, 0, 0, True),   # st=1 far -> unload -> 0
            (1, 0, 0, 0x24, d_mid,  0, 1, 0, 0, True),   # st=1 mid -> 2 (no start load)
            (2, 0, 0, 0x24, d_near, 2, 0, 0, 0, True),   # st=2 near -> 3 -> rs=2 -> 4
            (2, 0, 0, 0x24, d_far,  0, 0, 0, 0, True),   # st=2 far -> 0
            (3, 0, 0, 0x24, d_far,  2, 0, 1, 1, True),   # st=3 far + 03202100 + rs=2 -> 4 -> kill
            (3, 0, 0, 0x24, d_near, 2, 0, 0, 0, True),   # st=3 near + rs=2 -> 4 -> 5
            (3, 0, 0, 0x20, d_near, 3, 0, 0, 0, True),   # st=3 rs=3 -> 2
            (4, 0, 1, 0x24, d_near, 0, 0, 0, 0, True),   # st=4 near -> 5 -> updSt5
            (4, 0, 0, 0x24, d_far,  0, 0, 0, 0, True),   # st=4 far -> unload -> 6
            (4, 0, 0, 0x24, d_far,  0, 0, 0, 1, True),   # st=4 far + p20 active -> kill
            (4, 1, 0, 0x24, d_near, 0, 0, 0, 0, True),   # st=4 w21=1 (stay 4)
            (5, 0, 1, 0x24, d_far,  0, 0, 1, 0, True),   # st=5 far -> unpause -> 4
            (5, 1, 0, 0x20, d_near, 0, 0, 0, 0, True),   # st=5 flags&4==0, w21=1 -> unpause
            (6, 0, 0, 0x24, d_near, 3, 0, 1, 0, True),   # st=6 near + 03202100 + rs=3 -> 4 -> 5
            (6, 0, 0, 0x24, d_near, 2, 0, 0, 0, True),   # st=6 near + rs=2 -> 2 -> start_load -> 3
            (6, 0, 0, 0x24, d_far,  2, 0, 0, 0, True),   # st=6 far + rs=2 -> 2 -> unload -> 0
            (6, 0, 0, 0x24, d_load, 3, 0, 0, 0, True),   # st=6 mid/far + rs=3 -> 4 -> unload -> 6
        ]:
            r.reset_mem()
            obj = HEAP_BASE + 0x1000
            x1  = HEAP_BASE + 0x0800
            x20 = HEAP_BASE + 0x0900
            pos = HEAP_BASE + 0x0A00
            p20 = HEAP_BASE + 0x2000
            res_p10 = HEAP_BASE + 0x2400
            mgr_ptr = HEAP_BASE + 0x0600
            mgr_obj = HEAP_BASE + 0x0700
            name_va = HEAP_BASE + 0x2600
            sysv = HEAP_BASE + 0x500
            svt  = HEAP_BASE + 0x400
            lck  = HEAP_BASE + 0x480
            lvt  = HEAP_BASE + 0x4C0
            r.w_u64(sysv, svt); r.w_u64(svt + 0x38, STUB_V5)
            r.w_u64(lck, lvt); r.w_u64(lvt + 0x10, STUB_V6); r.w_u64(lvt + 0x18, STUB_V7)
            setup_xlink_user_inst(r, p20, sysv, 0, 0, 0, 1, 1, 0, 0, 0)
            ev0 = HEAP_BASE + 0x2A00
            _link_intrusive_list(r, p20 + 0x08, [ev0] if p20_18 else [], 0x10)
            r.w_u32(p20 + 0x18, p20_18)
            r.w_u8(p20 + 0xd8, 0x02)  # so setActiveFlag(1) toggles cleanly

            r.w_cstr(name_va, "OtherActor")
            r.w_u64(mgr_glob, mgr_ptr)
            r.w_u64(mgr_ptr, mgr_obj)
            r.w_u8(x1 + 0, w21)
            r.w_u8(x1 + 1, w22)
            r.w_u64(x1 + 8, pos if has_pos else 0)
            r.w_u8(x20 + 1, 1)
            r.w_u64(x20 + 0x08, 0x0640BEEF)
            r.w_u64(x20 + 0x10, 0x0640CAFE)
            r.w_u64(x20 + 0x18, 0x11223344)
            r.w_u64(x20 + 0x28, name_va)
            r.w_u8(obj + 8, flags)
            r.w_u32(obj + 0x0c, st)
            r.w_u32(obj + 0x10, st)
            r.w_u64(obj + 0x20, p20)
            r.w_u64(obj + 0x30, name_va)
            r.w_u64(obj + off_2100 + 0x18, 0x888 if has_18 else 0)
            r.w_u32(obj + off_rs, rs)
            # Resource ready flags at x19 + 0x38 (ELink)
            if not is_slink:
                r.w_u64(obj + 0x38 + 0x10, res_p10)
                r.w_u8(res_p10 + 8, 0x02 if res_ready else 0x00)
            r.run_and_compare(pc, {0: obj, 1: x1, 2: x20}, handler=make_h(0, dist),
                              tag=f"{'slink' if is_slink else 'elink'}_st{st}_f{flags:x}_d{int(dist)}_rs{rs}_r{res_ready}_p{p20_18}")
            cases += 1

    return cases


def test_batch1_propsync_and_postcalc(r: DualRunner) -> int:
    cases = 0

    # 1) 0x02656700 & 0x02656710 (XLinkPropSync)
    for w27_ret, w1, w2, guard_init, rtti_match in [
        (1, 0, 0, 0, 1),
        (1, 1, 1, 1, 0),
        (0, 0, 0, 1, 1),
        (0, 1, 0, 1, 1),
        (0, 0, 1, 1, 0),
        (0, 1, 1, 1, 1),
    ]:
        r.reset_mem()
        sys_va = HEAP_BASE + 0x400
        r.w_u8(sys_va + 0x78, 1)
        r.w_u8(sys_va + 0x79, 1)  # bypass action slot resource check -> hits 02c56060/02c55d70
        x21 = HEAP_BASE + 0x1000
        p20 = HEAP_BASE + 0x1200
        p08 = HEAP_BASE + 0x1400
        p10 = HEAP_BASE + 0x1800
        setup_xlink_user_inst(r, p08, sys_va, 0, 0, 0, sys78=1, sys79=1, pcnt=0)
        setup_xlink_user_inst(r, p10, sys_va, 0, 0, 0, sys78=1, sys79=1, pcnt=0)
        r.w_u64(x21 + 0x08, p08)
        r.w_u64(x21 + 0x10, p10)
        r.w_u8(x21 + 0x18, 1)
        r.w_u8(x21 + 0x19, 1)
        r.w_u64(x21 + 0x20, p20)

        # 2 items in p20
        ptr_arr = HEAP_BASE + 0x2000
        str_arr = HEAP_BASE + 0x2200  # stride 0x58
        x24_0   = HEAP_BASE + 0x2600
        x24_1   = HEAP_BASE + 0x2700
        vt24    = HEAP_BASE + 0x2800
        vt_elem = HEAP_BASE + 0x2900
        r.w_u32(p20 + 0x18, 2)
        r.w_u64(p20 + 0x20, ptr_arr)
        r.w_u32(p20 + 0x38, 2)
        r.w_u64(p20 + 0x40, str_arr)
        r.w_u64(ptr_arr + 0, x24_0)
        r.w_u64(ptr_arr + 8, x24_1)
        r.w_u64(vt24 + 0x00, STUB_V3)
        r.w_u64(vt24 + 0x28, STUB_V0)
        r.w_u64(vt24 + 0x38, STUB_V1)
        for idx, x24 in enumerate((x24_0, x24_1)):
            r.w_u64(x24 + 0x00, vt24)
            r.w_u32(x24 + 0x0c, idx + 3)
            r.w_u32(x24 + 0x18, 10 + idx)
            elem = str_arr + idx * 0x58
            r.w_u64(elem + 0x00, vt_elem)
            r.w_u64(elem + 0x08, elem + 0x18)
            r.w_u32(elem + 0x10, 0x40)
            r.w_cstr(elem + 0x18, f"Act_{idx}")
        r.w_u64(vt_elem + 0x10, STUB_V2)
        r.w_u64(vt_elem + 0x18, 0x010019c0)  # no-op assureTermination

        guard_va = r.r_u64_init(0x043115c0)
        r.w_u8(guard_va, guard_init)

        def h_sync(kind, ctx, addr, log):
            x0 = r.get_x(kind, ctx, 0)
            if addr == STUB_V0:
                sbuf = r.r_u64(kind, ctx, r.get_x(kind, ctx, 1) + 8)
                r.write_ctx(kind, ctx, sbuf, b"NewAct\x00")
                r.set_x(kind, ctx, 0, w27_ret)
                log.append(("v28", x0, w27_ret))
            elif addr == STUB_V1:
                r.set_x(kind, ctx, 0, 7)
                log.append(("v38", x0))
            elif addr == STUB_V2:
                sptr = r.r_u64(kind, ctx, r.get_x(kind, ctx, 1) + 8)
                log.append(("elem_v10", x0, r.r_cstr(kind, ctx, sptr)))
            elif addr == STUB_V3:
                r.set_x(kind, ctx, 0, rtti_match)
                log.append(("rtti", x0, r.get_x(kind, ctx, 1)))
            elif addr == STUB_V14:
                r.set_x(kind, ctx, 0, sys_va)
            elif addr == 0x02c56060:
                s1 = r.r_cstr(kind, ctx, r.get_x(kind, ctx, 1))
                log.append(("setActStr", x0, s1, r.get_x(kind, ctx, 2), r.get_x(kind, ctx, 3)))
            elif addr == 0x02c55d70:
                log.append(("setActIdx", x0, r.get_x(kind, ctx, 1), r.get_x(kind, ctx, 2)))
            else:
                raise AssertionError(f"Unexpected {hex(addr)}")

        r.run_and_compare(0x02656700, {0: x21, 1: w1 | 0x10, 2: w2 | 0x20}, handler=h_sync,
                          tag=f"656700_{w27_ret}_{w1}_{w2}_{guard_init}_{rtti_match}")
        cases += 1

    # 2) 0x02653e80 (UserInstance::postCalc3): flags=2 vs 0, fn190=0x025cd340 skip vs custom
    for flags_a, flags_b, flags_c, fn190 in [
        (2, 2, 2, 0x025cd340),
        (2, 2, 2, STUB_V1),
        (0, 2, 0, STUB_V1),
        (3, 1, 2, 0x025cd340),
    ]:
        r.reset_mem()
        x19 = HEAP_BASE + 0x1000
        p18 = HEAP_BASE + 0x3000
        vt18 = HEAP_BASE + 0x3100
        arr = HEAP_BASE + 0x3200
        el0 = HEAP_BASE + 0x3300
        el1 = HEAP_BASE + 0x3400
        vtel = HEAP_BASE + 0x3500
        pb  = HEAP_BASE + 0x3600
        pc_ = HEAP_BASE + 0x3700
        vtp = HEAP_BASE + 0x3800
        r.w_u8(x19 + 0x18, flags_a)
        r.w_u64(x19 + 0x28, p18)
        r.w_u64(p18, vt18)
        r.w_u32(p18 + 0x18, 2)
        r.w_u64(p18 + 0x20, arr)
        r.w_u64(arr + 0, el0)
        r.w_u64(arr + 8, el1)
        r.w_u64(el0, vtel)
        r.w_u64(el1, vtel)
        r.w_u64(vtel + 0x20, STUB_V0)
        r.w_u64(vt18 + 0x190, fn190)

        r.w_u8(x19 + 0x14a0, flags_b)
        r.w_u64(x19 + 0x14b8, pb)
        r.w_u64(pb, vtp)
        r.w_u8(x19 + 0x1550, flags_c)
        r.w_u64(x19 + 0x1568, pc_)
        r.w_u64(pc_, vtp)
        r.w_u64(vtp + 0x30, STUB_V2)

        def h_post(kind, ctx, addr, log):
            log.append((hex(addr), r.get_x(kind, ctx, 0)))

        r.run_and_compare(0x02653e80, {0: x19}, handler=h_post,
                          tag=f"653e80_{flags_a}_{flags_b}_{flags_c}_{fn190:x}")
        cases += 1

    return cases


def test_batch1_human_xlink_impls(r: DualRunner) -> int:
    cases = 0

    # 1) 0x01088870 (NpcXLinkComponent::calcImpl) — also tested via 0x010827a0!
    for via_entry, name_str, vel, rtti_init, null_opts, p2f0_spec, ab42_mask, sub48 in [
        (True,  "tkkA",  (0.0, 0.0, 0.0),   0, False, False, 0, 5),
        (False, "cat00", (3.0, -4.0, 0.0),  1, False, False, 0, 5),
        (False, "dog01", (-0.0, 0.0, 0.0),  1, False, True,  2, 8),
        (False, "tkkA",  (1.5, 2.5, -3.5),  1, True,  False, 0, 5),
    ]:
        r.reset_mem()
        x19   = HEAP_BASE + 0x1000
        vt19  = HEAP_BASE + 0x1500
        x22   = HEAP_BASE + 0x2000
        vt22  = HEAP_BASE + 0x2500
        x20   = HEAP_BASE + 0x3000
        vt20  = HEAP_BASE + 0x3500
        x27   = HEAP_BASE + 0x4000
        p68   = HEAP_BASE + 0x4800
        p2f0  = HEAP_BASE + 0x5000
        p2f8  = HEAP_BASE + 0x10000  # needs +0xab42
        sub_b = HEAP_BASE + 0x6000
        str_arr = HEAP_BASE + 0x6800
        vt_ss = r.r_u64_init(0x042d0668) + 0x10

        r.w_u64(x19, vt19)
        r.w_u64(vt19 + 0x170, 0x01088870)
        r.w_u64(x19 + 0x48, x22)
        r.w_u8(x19 + 0x2e0, 0x0A)
        r.w_f32(x19 + 0x2e8, -2.5)
        r.w_f32(x19 + 0x2f4, -0.0)
        # BufferedSafeString at x19 + 0x300
        r.w_u64(x19 + 0x300, vt_ss)
        r.w_u64(x19 + 0x308, x19 + 0x314)
        r.w_u32(x19 + 0x310, 0x20)
        r.w_cstr(x19 + 0x314, "PrevState")
        r.w_f32(x19 + 0x338, 1.0); r.w_f32(x19 + 0x33c, 2.0); r.w_f32(x19 + 0x340, 3.0)
        r.w_u8(x19 + 0x344, 0)
        r.w_u8(x19 + 0x345, 1)
        r.w_u8(x19 + 0x346, 1)
        r.w_u8(x19 + 0x347, 1)

        r.w_u64(x22, vt22)
        r.w_u64(vt22 + 0x20, STUB_V2)
        r.w_u64(x22 + 0x60, 0 if null_opts else x20)
        r.w_u64(x22 + 0x68, 0 if null_opts else p68)
        r.w_u64(x22 + 0x70, 0 if null_opts else x27)
        r.w_u64(x22 + 0x2f0, p2f0)
        r.w_u64(x22 + 0x2f8, 0 if null_opts else p2f8)
        r.w_f32(x22 + 0x2bc, vel[0]); r.w_f32(x22 + 0x2c0, vel[1]); r.w_f32(x22 + 0x2c4, vel[2])
        # x22 + 0x320 SafeString
        r.w_u64(x22 + 0x320, vt_ss)
        r.w_u64(x22 + 0x328, x22 + 0x340)
        r.w_cstr(x22 + 0x340, name_str)
        r.w_u32(x22 + 0x440, 1)
        r.w_u32(x22 + 0x444, 42)

        r.w_u64(x20, vt20)
        r.w_u64(vt20 + 0x10, STUB_V0)
        r.w_u64(vt20 + 0xf8, STUB_V1)
        r.w_u32(x20 + 0x8f8, 1 << 9)

        r.w_u32(p68 + 0x2dc, 99)
        r.w_u32(x27 + 0x280, 1)
        r.w_u32(x27 + 0x2b0, 4)
        r.w_u64(x27 + 0x2b8, str_arr)
        r.w_u64(str_arr + 0x10, vt_ss)
        r.w_u64(str_arr + 0x18, str_arr + 0x80)
        r.w_cstr(str_arr + 0x80, "WalkState")

        p368 = HEAP_BASE + 0x5400
        r.w_u32(p2f0 + 0x358, 0x0c if p2f0_spec else 0)
        r.w_u64(p2f0 + 0x368, p368)
        r.w_u32(p368 + 8, 1 if p2f0_spec else 0)
        r.w_u32(p2f8 + 0x7ec0, 1)
        r.w_u64(p2f8 + 0xab40, (1 << 0x24) | (ab42_mask << 16))
        r.w_u32(sub_b + 0x48, sub48)

        r.w_u8(r.r_u64_init(0x042d26d8), rtti_init)
        r.w_u8(r.r_u64_init(0x042d26b8), rtti_init)

        def h_npc(kind, ctx, addr, log):
            x0 = r.get_x(kind, ctx, 0)
            if addr == STUB_V0:
                r.set_x(kind, ctx, 0, 1)
                log.append(("mdl_rtti", x0))
            elif addr == STUB_V1:
                r.set_x(kind, ctx, 0, 0)
                log.append(("mdl_f8", x0))
            elif addr == STUB_V2:
                r.set_x(kind, ctx, 0, 1)
                log.append(("actor_rtti", x0))
            elif addr == 0x01be97b0:
                r.set_x(kind, ctx, 0, 1)
                log.append(("01be97b0", x0))
            elif addr == 0x010881e0:
                s1 = r.r_u64(kind, ctx, r.get_x(kind, ctx, 1) + 8)
                s2 = r.r_u64(kind, ctx, r.get_x(kind, ctx, 2) + 8)
                s3 = r.r_u64(kind, ctx, r.get_x(kind, ctx, 3) + 8)
                r.write_ctx(kind, ctx, s1, b"CatA\x00")
                r.write_ctx(kind, ctx, s2, b"CatB\x00")
                log.append(("010881e0", r.r_cstr(kind, ctx, s3), r.get_x(kind, ctx, 4)))
            elif addr == 0x01b28ec0:
                r.set_x(kind, ctx, 0, sub_b)
                log.append(("01b28ec0", x0))
            elif addr == 0x01b245b0:
                r.set_x(kind, ctx, 0, 0)
                log.append(("01b245b0", x0))
            elif addr == 0x0298b4b0:
                v = bits_f32(r.get_s_bits(kind, ctx, 0))
                r.set_s_bits(kind, ctx, 0, f32_bits(math.log(v)))
                log.append(("logf", f32_bits(v)))
            elif addr == 0x0298b440:
                v = bits_f32(r.get_s_bits(kind, ctx, 0))
                r.set_s_bits(kind, ctx, 0, f32_bits(math.exp(v)))
                log.append(("expf", f32_bits(v)))
            elif addr == 0x026500d0:
                pair = r.get_x(kind, ctx, 1)
                p_a = r.r_u64(kind, ctx, pair + 0)
                p_b = r.r_u64(kind, ctx, pair + 8)
                # Inspect full payload structs passed on stack!
                log.append(("026500d0", x0, r.read_ctx(kind, ctx, p_a, 0x58), r.read_ctx(kind, ctx, p_b, 0x6c)))
            else:
                raise AssertionError(f"Unexpected {hex(addr)}")

        pc = 0x010827a0 if via_entry else 0x01088870
        r.run_and_compare(pc, {0: x19}, handler=h_npc, tag=f"npc_{via_entry}_{name_str}")
        cases += 1

    # 2) 0x0108b6e0 (PlayerXLinkComponent::calcImpl) — also via 0x010827a0!
    for via_entry, tool_id, b344, b345, anim_str, bypass_a60, rtti_init, zero_vel in [
        (True,  0x9c, 0, 0, "ToolNet_Swing",   0, 0, False),
        (False, 0x9d, 1, 1, "OtherAnim",       0, 1, True),
        (False, 0x10, 1, 0, "ToolNetHoldLoop", 0, 1, False),
        (False, 0x9c, 0, 0, "OtherAnim",       1, 1, True),
    ]:
        r.reset_mem()
        x19   = HEAP_BASE + 0x1000
        vt19  = HEAP_BASE + 0x1500
        actor = HEAP_BASE + 0x2000
        vt_ac = HEAP_BASE + 0x2500
        mdl   = HEAP_BASE + 0x3000
        vt_md = HEAP_BASE + 0x3500
        p68   = HEAP_BASE + 0x4000
        p70   = HEAP_BASE + 0x4800
        str_arr = HEAP_BASE + 0x5000
        ga60_ptr = HEAP_BASE + 0x5800
        ga60_obj = HEAP_BASE + 0x5900
        anim_va  = HEAP_BASE + 0x5C00
        layer0_s = HEAP_BASE + 0x5D00
        vt_ss = r.r_u64_init(0x042d0668) + 0x10

        r.w_u64(0x042d2a60, ga60_ptr)
        r.w_u64(ga60_ptr, ga60_obj)
        r.w_u32(ga60_obj + 0x15c, bypass_a60)

        r.w_u64(x19, vt19)
        r.w_u64(vt19 + 0x170, 0x0108b6e0)
        r.w_u64(x19 + 0x48, actor)
        r.w_u8(x19 + 0x2e0, 0x05)
        r.w_f32(x19 + 0x2e8, -1.25)
        r.w_f32(x19 + 0x2f4, 3.5)
        r.w_u64(x19 + 0x300, vt_ss)
        r.w_u64(x19 + 0x308, x19 + 0x314)
        r.w_u32(x19 + 0x310, 0x20)
        r.w_cstr(x19 + 0x314, "OldPlState")
        r.w_f32(x19 + 0x338, 4.0); r.w_f32(x19 + 0x33c, 5.0); r.w_f32(x19 + 0x340, 6.0)
        r.w_u8(x19 + 0x344, b344)
        r.w_u8(x19 + 0x345, b345)
        r.w_u32(x19 + 0x348, 0x123)
        r.w_u32(x19 + 0x34c, 0x456)

        r.w_u64(actor, vt_ac)
        r.w_u64(vt_ac + 0x20, STUB_V3)
        r.w_u64(actor + 0x60, mdl)
        r.w_u64(actor + 0x68, p68)
        r.w_u64(actor + 0x70, p70)
        if zero_vel:
            r.w_f32(actor + 0x2bc, 0.0); r.w_f32(actor + 0x2c0, 0.0); r.w_f32(actor + 0x2c4, 0.0)
        else:
            r.w_f32(actor + 0x2bc, 1.0); r.w_f32(actor + 0x2c0, 2.0); r.w_f32(actor + 0x2c4, 2.0)

        r.w_u32(p68 + 0x2dc, 77)
        r.w_u32(p70 + 0x278 + 8, tool_id)
        r.w_u32(p70 + 0x280, 0)
        r.w_u32(p70 + 0x2b0, 2)
        r.w_u64(p70 + 0x2b8, str_arr)
        r.w_u64(str_arr + 0, vt_ss)
        r.w_u64(str_arr + 8, str_arr + 0x40)
        r.w_cstr(str_arr + 0x40, "RunPl")

        r.w_u64(mdl, vt_md)
        r.w_u64(vt_md + 0x10, STUB_V0)
        r.w_u64(vt_md + 0xf8, STUB_V1)
        r.w_u64(vt_md + 0x118, STUB_V2)
        r.w_u32(mdl + 0x8f8, 1 << 9)
        r.w_cstr(anim_va, anim_str)
        # Setup 0x017e2900 layer name table (layer 0 = 0x0395f45d, layer 1 = 0x039c82e2)
        ltbl = HEAP_BASE + 0x5D00
        r.w_u64(ltbl + 0, 0x0395f45d)
        r.w_u64(ltbl + 8, 0x039c82e2)

        r.w_u8(r.r_u64_init(0x042d25f0), rtti_init)
        r.w_u8(r.r_u64_init(0x042d26d8), rtti_init)
        r.w_u8(r.r_u64_init(0x042d2600), rtti_init)
        r.w_u8(r.r_u64_init(0x042d26b8), rtti_init)

        def h_pl(kind, ctx, addr, log):
            x0 = r.get_x(kind, ctx, 0)
            if addr in (STUB_V0, STUB_V3):
                r.set_x(kind, ctx, 0, 1)
                log.append(("rtti", addr, x0))
            elif addr == STUB_V1:
                r.set_x(kind, ctx, 0, 0)
                log.append(("mdl_f8", x0))
            elif addr == STUB_V2:
                # Write anim_va into AnimInfo+0x08 (sp+0x18)
                ai = r.get_x(kind, ctx, 1)
                r.w_u64_ctx(kind, ctx, ai + 0x08, anim_va)
                log.append(("mdl_118", x0, r.get_x(kind, ctx, 2)))
            elif addr == 0x017e2900:
                r.set_x(kind, ctx, 0, ltbl)
                log.append(("e2900",))
            elif addr == 0x01046c90:
                r.set_x(kind, ctx, 0, 0)
                log.append(("01046c90", x0, r.get_x(kind, ctx, 2)))
            elif addr == 0x01046e10:
                # return SafeString with non-empty buf
                ss_ret = HEAP_BASE + 0x5E00
                r.w_u64_ctx(kind, ctx, ss_ret + 8, anim_va)
                r.set_x(kind, ctx, 0, ss_ret)
                log.append(("01046e10", x0, r.get_x(kind, ctx, 1)))
            elif addr == 0x01dc0800:
                r.set_x(kind, ctx, 0, 1)
                log.append(("01dc0800", x0))
            elif addr == 0x02070480:
                s = r.r_cstr(kind, ctx, r.r_u64(kind, ctx, x0 + 8))
                log.append(("02070480", s, r.get_s_bits(kind, ctx, 0)))
            elif addr == 0x02070490:
                s = r.r_cstr(kind, ctx, r.r_u64(kind, ctx, x0 + 8))
                log.append(("02070490", s))
            elif addr == 0x0298b4b0:
                v = bits_f32(r.get_s_bits(kind, ctx, 0))
                r.set_s_bits(kind, ctx, 0, f32_bits(math.log(v)))
                log.append(("logf", f32_bits(v)))
            elif addr == 0x0298b440:
                v = bits_f32(r.get_s_bits(kind, ctx, 0))
                r.set_s_bits(kind, ctx, 0, f32_bits(math.exp(v)))
                log.append(("expf", f32_bits(v)))
            elif addr == 0x026500d0:
                pair = r.get_x(kind, ctx, 1)
                p_b = r.r_u64(kind, ctx, pair + 8)
                log.append(("026500d0", x0, r.r_u64(kind, ctx, pair + 0), r.read_ctx(kind, ctx, p_b, 0x70)))
            else:
                raise AssertionError(f"Unexpected {hex(addr)}")

        pc = 0x010827a0 if via_entry else 0x0108b6e0
        r.run_and_compare(pc, {0: x19}, handler=h_pl,
                          tag=f"pl_{via_entry}_{tool_id:x}_{b344}_{b345}_{bypass_a60}")
        cases += 1

    return cases


# ============================================================================
# Batch 2A (21 leaf/helper functions): 0x025ccdb0 .. 0x029aa0e0
# ============================================================================

def test_batch2_leaves(r: DualRunner) -> int:
    cases = 0
    rng = random.Random(37001)

    # 1) 0x025ccdb0: in-bounds, cap<=idx, negative idx (csel fallback to base!)
    for cap, idx in [(4, 0), (4, 2), (4, 4), (4, 5), (4, -1), (0, -1)]:
        r.reset_mem()
        obj  = HEAP_BASE + 0x1000
        base = HEAP_BASE + 0x1200
        src  = HEAP_BASE + 0x1800
        r.w_u32(obj + 0x1e0, cap)
        r.w_u64(obj + 0x1e8, base)
        for i in range(12):
            r.w_u32(src + i * 4, 0x3F800000 + i * 0x11111)
        r.run_and_compare(0x025ccdb0, {0: obj, 1: idx & 0xFFFFFFFF, 2: src}, tag=f"ccdb0_{cap}_{idx}")
        cases += 1

    # 2) 0x017cfc10 (getBoneWorldMtx): 0-ULP FMA stress + null/cached/lookup paths!
    cfc_modes = [
        "null_x22", "lookup_fail", "cached_ok", "lookup_ok", "fma_neg0", "fma_cancel",
    ] + [f"fma_rand{i}" for i in range(24)]
    for mode in cfc_modes:
        r.reset_mem()
        mdl  = HEAP_BASE + 0x1000
        x19  = HEAP_BASE + 0x2000
        x22  = HEAP_BASE + 0x2400
        p38  = HEAP_BASE + 0x2600
        ent  = HEAP_BASE + 0x2700
        skel = HEAP_BASE + 0x2800
        vt_s = HEAP_BASE + 0x2900
        arr  = HEAP_BASE + 0x2A00
        obj0 = HEAP_BASE + 0x2B00
        vt_o = HEAP_BASE + 0x2C00
        vec  = HEAP_BASE + 0x2D00
        info = HEAP_BASE + 0x2E00

        if mode == "null_x22":
            r.w_u32(mdl + 0xbfc, 0xFFFFFFFF)
            r.w_u64(mdl + 0x8a8, 0)
        elif mode == "lookup_fail":
            r.w_u32(mdl + 0xbfc, 0x0001FFFF)
            r.w_u64(mdl + 0x8a8, x22)
        else:
            r.w_u32(mdl + 0xbfc, 0xFFFFFFFF if mode == "lookup_ok" else 0x00030001)
            r.w_u64(mdl + 0x8a8, x22)
            r.w_u64(x22 + 0x38, p38)
            r.w_u64(p38 + 8, ent)
            r.w_u64(ent, skel)
            r.w_u64(skel, vt_s)
            r.w_u64(vt_s + 0x70, STUB_V0)
            r.w_u32(mdl + 0xe70, 4)
            r.w_u64(mdl + 0xe78, arr)
            r.w_u64(arr + 16, obj0)
            r.w_u64(obj0 + 0x30, vt_o)
            r.w_u64(vt_o + 0xf0, STUB_V1)

        if mode == "fma_neg0":
            mtx_vals = [-0.0, 0.0, -0.0, -0.0,
                        1.0000001, -0.33333334, 0.7777778, -1e-7,
                        -123.45678, 987.6543, -0.00012345, 0.0]
            t_vals = (-0.0, 0.33333334, -99.125)
        elif mode == "fma_cancel":
            # Adversarial FMA vs unfused cancellation inputs (differ by 1+ ULP if not fused!)
            mtx_vals = [1.0000001, -1.0000001, 1.0000002, 1e-7,
                        16777215.0, -16777215.0, 0.12345679, -0.5,
                        3.1415927, -2.7182817, 1.4142135, 1e-6]
            t_vals = (1.0000002, 1.0000001, 1.0000003)
        elif mode.startswith("fma_rand"):
            mtx_vals = [rng.uniform(-500.0, 500.0) for _ in range(12)]
            t_vals = (rng.uniform(-50.0, 50.0), rng.uniform(-50.0, 50.0), rng.uniform(-50.0, 50.0))
        else:
            mtx_vals = [0.70710677, -0.70710677, 0.0, 10.5,
                        0.70710677,  0.70710677, 0.0, -2.25,
                        0.0,         0.0,        1.0, 3.125]
            t_vals = (1.3333334, -2.7182817, 3.1415927)
        for i, v in enumerate(t_vals):
            r.w_f32(vec + i * 4, v)
        r.w_u64(info + 0x58, HEAP_BASE + 0x2F00)
        r.w_cstr(HEAP_BASE + 0x2F00, "RootBone")

        def h_cfc(kind, ctx, addr, log):
            if addr == 0x017cc070:
                r.set_x(kind, ctx, 0, info)
                log.append(("017cc070", r.get_x(kind, ctx, 0)))
            elif addr == 0x02ab6ad0:
                r.set_x(kind, ctx, 0, 0xFFFF0001 if mode == "lookup_fail" else 0x00030001)
                log.append(("02ab6ad0", r.get_x(kind, ctx, 0)))
            elif addr == STUB_V0:
                dst = r.get_x(kind, ctx, 1)
                for idx_m, fv in enumerate(mtx_vals):
                    r.w_f32_ctx(kind, ctx, dst + idx_m * 4, fv)
                log.append(("skel_v70", r.get_x(kind, ctx, 0), r.get_x(kind, ctx, 2)))
            elif addr == STUB_V1:
                r.set_x(kind, ctx, 0, vec)
                log.append(("sub_vf0", r.get_x(kind, ctx, 0)))
            else:
                raise AssertionError(f"Unexpected {hex(addr)}")

        r.run_and_compare(0x017cfc10, {0: mdl, 1: 2, 2: x19}, check_ret_w0=True, handler=h_cfc, tag=f"cfc10_{mode}")
        cases += 1

    # 3) 0x02c58790 (setPropertyInt) & 0x02c58910 (setPropertyFloat) & 0x02656d80/de0
    for is_f in (False, True):
        pc = 0x02c58910 if is_f else 0x02c58790
        for case_name, s78, s79, b0, mask, has_arr, pcnt, idx, ptype, old_u, new_u in [
            ("sys78_0",   0, 0, 1, 0xFF, True,  10, 2, 2 if is_f else 0, 0, 0x3F800000),
            ("res_b0_0",  1, 0, 0, 0xFF, True,  10, 2, 2 if is_f else 0, 0, 0x3F800000),
            ("mask_miss", 1, 0, 1, 0x01, True,  10, 2, 2 if is_f else 0, 0, 0x3F800000),
            ("no_arr",    1, 1, 1, 0xFF, False, 10, 2, 2 if is_f else 0, 0, 0x3F800000),
            ("oob",       1, 1, 1, 0xFF, True,  10, 10, 2 if is_f else 0, 0, 0x3F800000),
            ("bad_type",  1, 1, 1, 0xFF, True,  10, 2, 0 if is_f else 2, 0, 0x3F800000),
            ("same",      1, 0, 1, 0xFF, True,  10, 2, 2 if is_f else 0, 0x40400000, 0x40400000),
            ("changed_lo",1, 0, 1, 0xFF, True,  10, 2, 2 if is_f else 0, 0x40400000, 0x40800000),
            ("changed_hi",1, 1, 1, 0xFF, True,  70, 65, 2 if is_f else 0, 0x00000000, 0x3F800000),
            ("nan_or_neg",1, 1, 1, 0xFF, True,  10, 2, 2 if is_f else 0, 0x7FC00000, 0x7FC00000),
        ]:
            r.reset_mem()
            ui   = HEAP_BASE + 0x1000
            sysv = HEAP_BASE + 0x0500
            resv = HEAP_BASE + 0x0600
            parr = (HEAP_BASE + 0x2000) if has_arr else 0
            darr = HEAP_BASE + 0x3000
            setup_xlink_user_inst(r, ui, sysv, resv, parr, darr, s78, s79, b0, mask, pcnt, {idx: ptype})
            if has_arr and idx < pcnt:
                r.w_u32(parr + idx * 4, old_u)

            def h_prop(kind, ctx, addr, log):
                if addr == STUB_V14:
                    r.set_x(kind, ctx, 0, sysv)
                elif addr == 0x02c50060:
                    log.append(("err", r.get_x(kind, ctx, 0), r.get_x(kind, ctx, 1), r.get_x(kind, ctx, 3), r.get_x(kind, ctx, 4)))
                else:
                    raise AssertionError(f"Unexpected {hex(addr)}")

            if is_f:
                r.run_and_compare(pc, {0: ui, 1: idx}, s_regs={0: new_u}, handler=h_prop, tag=f"propF_{case_name}")
            else:
                r.run_and_compare(pc, {0: ui, 1: idx, 2: new_u}, handler=h_prop, tag=f"propI_{case_name}")
            cases += 1

    # 0x02656d80 & 0x02656de0 (both pointers non-null)
    r.reset_mem()
    holder = HEAP_BASE + 0x0200
    sysv   = HEAP_BASE + 0x0500
    ui1    = HEAP_BASE + 0x1000
    ui2    = HEAP_BASE + 0x1800
    setup_xlink_user_inst(r, ui1, sysv, 0, HEAP_BASE + 0x2000, HEAP_BASE + 0x3000, 1, 1, 1, 0, 8, {1: 2, 2: 0})
    setup_xlink_user_inst(r, ui2, sysv, 0, HEAP_BASE + 0x2400, HEAP_BASE + 0x4000, 1, 1, 1, 0, 8, {1: 2, 2: 0})
    r.w_u64(holder + 0x08, ui1)
    r.w_u64(holder + 0x10, ui2)
    h_sys = lambda k, c, a, l: r.set_x(k, c, 0, sysv) if a == STUB_V14 else l.append(hex(a))
    r.run_and_compare(0x02656d80, {0: holder, 1: 1}, s_regs={0: 2.5}, handler=h_sys, tag="656d80_both")
    r.run_and_compare(0x02656de0, {0: holder, 1: 2, 2: 99}, handler=h_sys, tag="656de0_both")
    cases += 2

    # 4) 0x017d5830 (resolveAnimSlot): w1 in {0,1,2,3,4} x clapping x empty/non-empty
    for w1, clap, s6_ne, s1_ne, scur_ne in [
        (0, 0, 0, 0, 0),
        (1, 1, 0, 1, 0),
        (1, 1, 0, 0, 0),
        (1, 0, 1, 0, 0),
        (1, 0, 0, 1, 0),
        (1, 0, 0, 0, 0),
        (2, 0, 0, 1, 0),
        (2, 0, 0, 0, 0),
        (3, 0, 0, 0, 1),
        (4, 0, 0, 0, 0),
    ]:
        r.reset_mem()
        mdl = HEAP_BASE + 0x1000
        ss_ne = HEAP_BASE + 0x1400
        ss_em = HEAP_BASE + 0x1440
        r.w_u64(ss_ne + 8, HEAP_BASE + 0x1500); r.w_cstr(HEAP_BASE + 0x1500, "Anim")
        r.w_u64(ss_em + 8, HEAP_BASE + 0x1540); r.w_cstr(HEAP_BASE + 0x1540, "")

        def h_5830(kind, ctx, addr, log):
            if addr == 0x01046c90:
                s = r.r_cstr(kind, ctx, r.r_u64(kind, ctx, r.get_x(kind, ctx, 1) + 8))
                r.set_x(kind, ctx, 0, clap)
                log.append(("c90", s, r.get_x(kind, ctx, 2)))
            elif addr == 0x01046e10:
                slot = r.get_x(kind, ctx, 1)
                ne = s6_ne if slot == 6 else (s1_ne if slot == 1 else scur_ne)
                r.set_x(kind, ctx, 0, ss_ne if ne else ss_em)
                log.append(("e10", slot))
            else:
                raise AssertionError(hex(addr))

        r.run_and_compare(0x017d5830, {0: mdl, 1: w1}, check_ret_w0=True, handler=h_5830,
                          tag=f"5830_{w1}_{clap}_{s6_ne}_{s1_ne}_{scur_ne}")
        cases += 1

    # 5) 0x017d6d40 (getScaledParamVec3): w1>=20, w2=0, p48==0, p68==0, scaled
    for w1, w2, has_p68 in [(20, 1, True), (5, 0, True), (5, 1, False), (5, 1, True)]:
        r.reset_mem()
        mdl = HEAP_BASE + 0x1000
        p48 = HEAP_BASE + 0x2000
        p68 = HEAP_BASE + 0x2400
        if has_p68:
            r.w_u64(mdl + 0x48, p48)
            r.w_u64(p48 + 0x68, p68)
            r.w_f32(p68 + 0x2a0, 1.5); r.w_f32(p68 + 0x2a4, -2.25); r.w_f32(p68 + 0x2a8, 0.75)
        r.w_f32(mdl + 0xc20 + 5 * 12 + 0, 3.3333333)
        r.w_f32(mdl + 0xc20 + 5 * 12 + 4, -4.5)
        r.w_f32(mdl + 0xc20 + 5 * 12 + 8, 9.125)
        r.run_and_compare(0x017d6d40, {0: mdl, 1: w1, 2: w2}, check_ret_s012=True,
                          tag=f"6d40_{w1}_{w2}_{has_p68}")
        cases += 1

    # 6) 0x017d6eb0 (calcHeadOffsetMtx): valid/invalid bone x mode 1 vs 0
    for bone_ok, mode1 in [(False, 0), (False, 1), (True, 0), (True, 1)]:
        r.reset_mem()
        mdl  = HEAP_BASE + 0x1000
        out  = HEAP_BASE + 0x7000
        p8a8 = HEAP_BASE + 0x7400
        p38  = HEAP_BASE + 0x7500
        ent  = HEAP_BASE + 0x7600
        skel = HEAP_BASE + 0x7700
        vt_s = HEAP_BASE + 0x7800
        r.w_u32(mdl + 0xbd0, 0x00020001 if bone_ok else 0xFFFFFFFF)
        r.w_u64(mdl + 0x8a8, p8a8)
        r.w_u64(p8a8 + 0x38, p38)
        r.w_u64(p38 + 8, ent)
        r.w_u64(ent, skel)
        r.w_u64(skel, vt_s)
        r.w_u64(vt_s + 0x70, STUB_V0)
        r.w_u32(mdl + 0x4920, mode1)
        r.w_f32(mdl + 0xd14, 1.25); r.w_f32(mdl + 0xd18, -0.75)
        r.w_f32(mdl + 0xc20 + 4, 0.5); r.w_f32(mdl + 0xc20 + 8, -0.25)
        r.w_f32(mdl + 0xc20 + 0xb * 0xc + 4, 2.75); r.w_f32(mdl + 0xc20 + 0xb * 0xc + 8, 1.125)

        def h_eb0(kind, ctx, addr, log):
            dst = r.get_x(kind, ctx, 1)
            vals = [-0.5, 0.8660254, 0.0, 1.5,
                    -0.8660254, -0.5, 0.0, -2.5,
                    0.0, 0.0, 1.0, 3.25]
            for i, fv in enumerate(vals):
                r.w_f32_ctx(kind, ctx, dst + i * 4, fv)
            log.append(("skel_v70", r.get_x(kind, ctx, 2)))

        r.run_and_compare(0x017d6eb0, {0: mdl, 1: out}, handler=h_eb0, tag=f"6eb0_{bone_ok}_{mode1}")
        cases += 1

    # 7) 0x02663570 (AnimInfo::ctor)
    r.reset_mem()
    r.run_and_compare(0x02663570, {0: HEAP_BASE + 0x1000}, tag="663570")
    cases += 1

    # 8) 0x017e2ab0 (getWearSlotTable): cs_guard 0/1 x tbl_guard 0/1
    for cs_g, tbl_g in [(0, 0), (1, 0), (1, 1)]:
        r.reset_mem()
        out = HEAP_BASE + 0x1000
        r.w_u8(0x04a73538, cs_g)
        r.w_u8(r.r_u64_init(0x042e9200), tbl_g)

        def h_ab0(kind, ctx, addr, log):
            if addr == ADDR_0298B8F0:
                r.set_x(kind, ctx, 0, 0x04a73580)
                log.append(("0298b8f0",))
            elif addr in (0x029a25a0, 0x029a25c0):
                log.append((hex(addr), r.get_x(kind, ctx, 0)))
            else:
                raise AssertionError(hex(addr))

        r.run_and_compare(0x017e2ab0, {0: out}, handler=h_ab0, tag=f"e2ab0_{cs_g}_{tbl_g}")
        cases += 1

    # 9) 0x0265ea90 (syncRootMtxMode): early-out + modes -1, 0, 1, 2, 3
    for mode in ("early", -1, 0, 1, 2, 3):
        r.reset_mem()
        x20 = HEAP_BASE + 0x1000
        p20 = HEAP_BASE + 0x1200
        arr = HEAP_BASE + 0x1300
        p30 = HEAP_BASE + 0x1400
        p18 = HEAP_BASE + 0x1500
        v18 = HEAP_BASE + 0x1600
        res = HEAP_BASE + 0x1700
        r0  = HEAP_BASE + 0x1800
        r.w_u8(x20 + 0xd8, 0)
        r.w_u64(x20 + 0x40, 0x0640AAA0)
        r.w_u8(x20 + 0x48, 1)
        if mode != "early":
            r.w_u64(x20 + 0x20, p20)
            r.w_u8(p20 + 0x20, 1)
            r.w_u32(p20 + 0x00, 2)
            r.w_u64(p20 + 0x08, arr)
            r.w_u64(arr + 0x08, 0x0640AAA0); r.w_u8(arr + 0x10, 1)
            r.w_u64(arr + 0x20, 0x0640BBB0); r.w_u8(arr + 0x28, 1)
            r.w_u64(x20 + 0x30, p30)
            r.w_u64(p30 + 0x18, p18)
            r.w_u64(p18, v18); r.w_u64(v18 + 0x10, STUB_V0)
            r.w_u32(p18 + 0x10, 0)
            r.w_u64(p18 + 0x18, res)
            r.w_u64(res + 0x18, 0x1111)
            r.w_u64(res + 0x00, r0)
            r.w_u64(r0 + 0x48, 0x2222)

        def h_ea90(kind, ctx, addr, log):
            if addr == STUB_V0:
                r.set_x(kind, ctx, 0, HEAP_BASE + 0x1900)
                log.append(("p18_v10", r.get_x(kind, ctx, 0)))
            elif addr == 0x02c4dd40:
                r.set_x(kind, ctx, 0, mode & 0xFFFFFFFF)
                log.append(("c4dd40", r.r_cstr(kind, ctx, r.get_x(kind, ctx, 1))))
            else:
                raise AssertionError(hex(addr))

        r.run_and_compare(0x0265ea90, {0: x20, 1: 0x06401110, 2: 0x06402220, 3: 0x06403330},
                          handler=h_ea90, tag=f"ea90_{mode}")
        cases += 1

    # 10) 0x02ab81e0 (Model::getBoundSphere): p88 != 0 and p88 == 0
    for has_p88 in (True, False):
        r.reset_mem()
        mdl = HEAP_BASE + 0x1000
        out = HEAP_BASE + 0x1500
        p88 = HEAP_BASE + 0x1600
        if has_p88:
            r.w_u64(mdl + 0x88, p88)
            for i in range(4):
                r.w_f32(p88 + i * 4, float(i + 1) * 1.25)

        def h_81e0(kind, ctx, addr, log):
            m = r.get_x(kind, ctx, 0)
            for i in range(4):
                r.w_f32_ctx(kind, ctx, m + 0x290 + i * 4, float(i + 5) * -0.5)
            log.append(("02ab7fe0", m))

        r.run_and_compare(0x02ab81e0, {0: mdl, 1: out}, handler=h_81e0, tag=f"81e0_{has_p88}")
        cases += 1

    # 11) 0x02c58630, 0x02c586e0, 0x02c575b0, 0x02c57610
    for pc, extra_x in [
        (0x02c58630, {1: HEAP_BASE + 0x500, 2: 3, 3: 1}),
        (0x02c586e0, {1: 3, 2: 1}),
    ]:
        for s78, s79, slot_ok in [(0, 0, False), (1, 0, False), (1, 0, True), (1, 1, False)]:
            r.reset_mem()
            ui   = HEAP_BASE + 0x1000
            sysv = HEAP_BASE + 0x0400
            p9   = HEAP_BASE + 0x1600
            arr  = HEAP_BASE + 0x1700
            setup_xlink_user_inst(r, ui, sysv, 0, 0, 0, s78, s79, 0, 0, 0)
            r.w_u32(ui + 0x80, 0)
            r.w_u64(ui + 0x88, p9)
            r.w_u32(p9 + 0x30, 4)
            r.w_u64(p9 + 0x38, arr)
            r.w_u64(arr + 8, 0x1234 if slot_ok else 0)
            h_act = lambda k, c, a, l: (
                r.set_x(k, c, 0, sysv) if a == STUB_V14 else
                l.append((hex(a), r.get_x(k, c, 0), r.get_x(k, c, 1), r.get_x(k, c, 2), r.get_x(k, c, 3)))
            )
            regs = {0: ui}
            regs.update(extra_x)
            r.run_and_compare(pc, regs, handler=h_act, tag=f"{pc:x}_{s78}_{s79}_{slot_ok}")
            cases += 1

    for w1 in (0, 1):
        r.reset_mem()
        ui = HEAP_BASE + 0x1000
        r.w_u8(ui + 0xd8, 0xAA)
        r.w_u32(ui + 0x18, 1)
        r.w_u32(ui + 0x28, 7)
        h_ev = lambda k, c, a, l: l.append((hex(a), r.get_x(k, c, 0), r.get_x(k, c, 1)))
        r.run_and_compare(0x02c575b0, {0: ui, 1: w1}, handler=h_ev, tag=f"75b0_{w1}")
        cases += 1

    for cnt in (0, 2):
        r.reset_mem()
        ui   = HEAP_BASE + 0x1000
        sysv = HEAP_BASE + 0x0500
        svt  = HEAP_BASE + 0x0400
        lck  = HEAP_BASE + 0x0480
        lvt  = HEAP_BASE + 0x04C0
        r.w_u64(sysv, svt); r.w_u64(svt + 0x38, STUB_V5)
        r.w_u64(lck, lvt); r.w_u64(lvt + 0x10, STUB_V6); r.w_u64(lvt + 0x18, STUB_V7)
        setup_xlink_user_inst(r, ui, sysv, 0, 0, 0, 1, 1, 0, 0, 0)
        evs = [HEAP_BASE + 0x2000, HEAP_BASE + 0x2100] if cnt else []
        _link_intrusive_list(r, ui + 0x08, evs, 0x10)
        def h_7610(kind, ctx, addr, log):
            if addr == STUB_V14:
                r.set_x(kind, ctx, 0, sysv)
            elif addr == STUB_V5:
                r.set_x(kind, ctx, 0, lck)
                log.append(("getlock", r.get_x(kind, ctx, 0)))
            elif addr == 0x02c502f0:
                log.append((hex(addr), r.get_x(kind, ctx, 0), r.get_x(kind, ctx, 1)))
            else:
                log.append((hex(addr), r.get_x(kind, ctx, 0)))
        r.run_and_compare(0x02c57610, {0: ui}, handler=h_7610, tag=f"7610_{cnt}")
        cases += 1

    # 12) 0x017d5970, 0x017d59b0, 0x017d59f0, 0x029aa0e0
    for w1 in (0, 1, 7, 8):
        r.reset_mem()
        ltbl = HEAP_BASE + 0x1200
        for i in range(8):
            r.w_u64(ltbl + i * 8, 0x03900000 + i * 0x10)
        def h_5970(kind, ctx, addr, log):
            if addr == 0x017e2900:
                r.set_x(kind, ctx, 0, ltbl)
                log.append(("e2900",))
            elif addr == 0x010471d0:
                r.set_x(kind, ctx, 0, 0x03999999)
                log.append(("471d0", r.get_x(kind, ctx, 0), r.get_x(kind, ctx, 1)))
            else:
                raise AssertionError(hex(addr))
        r.run_and_compare(0x017d5970, {0: HEAP_BASE + 0x1000, 1: w1}, check_ret_x0=True, handler=h_5970, tag=f"5970_{w1}")
        cases += 1

    for raw in (0, 0x40000000, 0x80000000, 0xC0000000, 0x12345678):
        r.reset_mem()
        mdl = HEAP_BASE + 0x1000
        p48 = HEAP_BASE + 0x1200
        p68 = HEAP_BASE + 0x1400
        r.w_u64(mdl + 0x48, p48)
        r.w_u64(p48 + 0x68, p68)
        r.w_u32(p68 + 0x2b4, raw)
        r.run_and_compare(0x017d59b0, {0: mdl}, check_ret_s0=True, tag=f"59b0_{raw:x}")
        cases += 1

    for cur_a, prev_a in [(0x40000000, 0x10000000), (0x10000000, 0x40000000), (0x80000000, 0x0)]:
        r.reset_mem()
        mdl = HEAP_BASE + 0x1000
        p48 = HEAP_BASE + 0x1200
        p68 = HEAP_BASE + 0x1400
        r.w_u64(mdl + 0x48, p48)
        r.w_u64(p48 + 0x68, p68)
        r.w_u32(p48 + 0x230, 0x55)
        r.w_u32(p68 + 0x2b4, cur_a)
        def h_59f0(kind, ctx, addr, log):
            sret = r.get_x(kind, ctx, 8)
            r.w_u32_ctx(kind, ctx, sret + 0, prev_a)
            log.append(("017c95d0", r.r_u32(kind, ctx, r.get_x(kind, ctx, 0)), r.get_x(kind, ctx, 1)))
        r.run_and_compare(0x017d59f0, {0: mdl}, check_ret_s0=True, handler=h_59f0, tag=f"59f0_{cur_a:x}_{prev_a:x}")
        cases += 1

    for seed in [(1, 2, 3, 4), (0x12345678, 0x9ABCDEF0, 0xCAFEBABE, 0xDEADBEEF)]:
        r.reset_mem()
        st = HEAP_BASE + 0x1000
        for i, v in enumerate(seed):
            r.w_u32(st + i * 4, v)
        r.run_and_compare(0x029aa0e0, {0: st}, check_ret_w0=True, tag=f"aa0e0_{seed[0]:x}")
        cases += 1

    return cases


# ============================================================================
# Batch 2B: 0x025cd370 & 0x025f6260 (Full Human XLink Core Orchestrator!)
# ============================================================================

def test_batch2_core_025cd370_and_025f6260(r: DualRunner) -> int:
    cases = 0

    # 1) 0x025cd370 (standalone with custom vt[+0x2b8] so we test all 0x025cd370 branches cleanly)
    for x22_en, x21_en, has_pos, has_x23, fn2e0 in [
        (True,  True,  True,  True,  0x025cda50),
        (True,  False, False, True,  STUB_V0),
        (True,  True,  False, False, 0x025cda50),
        (False, True,  True,  False, 0x025cda50),
    ]:
        r.reset_mem()
        x20  = HEAP_BASE + 0x1000
        vt20 = HEAP_BASE + 0x1400
        x19  = HEAP_BASE + 0x1800
        p8   = HEAP_BASE + 0x1900
        x25  = HEAP_BASE + 0x1A00
        x21  = HEAP_BASE + 0x2000
        x22  = HEAP_BASE + 0x2400
        sysv = HEAP_BASE + 0x0400
        pos  = HEAP_BASE + 0x2800
        x23  = HEAP_BASE + 0x2900
        p190 = HEAP_BASE + 0x3000
        mdl  = HEAP_BASE + 0x4000
        p88  = HEAP_BASE + 0x4400

        setup_xlink_user_inst(r, x21, sysv, 0, HEAP_BASE + 0x2A00, HEAP_BASE + 0x2C00, 1, 1, 1, 0, 4, {0: 2})
        setup_xlink_user_inst(r, x22, sysv, 0, HEAP_BASE + 0x2B00, HEAP_BASE + 0x2D00, 1, 1, 1, 0, 4, {0: 2})

        r.w_u64(x20, vt20)
        r.w_u64(vt20 + 0x2e0, fn2e0)
        r.w_u64(vt20 + 0x2b8, STUB_V1)
        r.w_u64(x20 + 0x190, p190)
        r.w_u64(p190 + 0x8a8, mdl)
        r.w_u64(mdl + 0x88, p88)
        r.w_f32(p88 + 0, 1.0); r.w_f32(p88 + 4, 2.5); r.w_f32(p88 + 8, 3.0); r.w_f32(p88 + 12, 4.0)
        if has_x23:
            r.w_u64(x20 + 0x198, x23)
            r.w_f32(x23 + 0x0c, 11.5); r.w_f32(x23 + 0x2c, 22.5)
        r.w_u64(x19 + 0x08, p8)
        r.w_u64(x19 + 0x10, x25)
        r.w_u64(p8 + 0x08, x21 if x21_en else 0)
        r.w_u64(p8 + 0x10, x22 if x22_en else 0)
        if has_pos:
            r.w_u64(x25 + 0x10, pos)
            r.w_f32(pos + 0, 7.25); r.w_f32(pos + 8, -8.5)
        r.w_f32(x25 + 0x1c, 0.875)

        def h_d370(kind, ctx, addr, log):
            if addr == STUB_V14:
                r.set_x(kind, ctx, 0, sysv)
            elif addr == STUB_V0:
                r.set_x(kind, ctx, 0, 0x06409990)
                log.append(("v2e0", r.get_x(kind, ctx, 0)))
            elif addr == STUB_V1:
                log.append(("v2b8", r.get_x(kind, ctx, 0), r.get_x(kind, ctx, 1)))
            else:
                raise AssertionError(hex(addr))

        r.run_and_compare(0x025cd370, {0: x20, 1: x19}, handler=h_d370,
                          tag=f"d370_{x22_en}_{x21_en}_{has_pos}_{has_x23}_{fn2e0:x}")
        cases += 1

    # 2) 0x025f6260 (THE 2966i MONSTER!) — 14 exhaustive scenarios hitting EVERY phase & branch!
    scenarios = [
        dict(name="full_walk_bparam_water", entry_d8f0=True, wear_idx=0, mdl_48d2=0,
             anim_main="MoveTurn_Walk", anim_sub="MaRe_Happy", anim_cur="WalkCycle",
             sp54_diff=True, bparam_mode="miss_then_hit", surf_c=2, surf_d=0,
             h_L=(2.0, 1.0), h_R=(1.0, 2.0), st1f4=0, b320=0x04, b378=0x00,
             fn338=0x025fbba0, moved=True, foot_sp34=1, foot_sp64=1, w60=5,
             t218=2, f90c0=0, mv_ok=1, b1f0=0, ov_ret=1, f58a10=1, real_bone=True),
        dict(name="dash_bldg_stair_up_in_wear3", entry_d8f0=False, wear_idx=3, mdl_48d2=1,
             anim_main="Building_Stair_Up_In", anim_sub="OtherSub", anim_cur="DashCur",
             sp54_diff=False, bparam_mode="cached_hit", surf_c=0, surf_d=1,
             h_L=(1.5, 1.5), h_R=(3.0, 1.0), st1f4=1, b320=0x09, b378=0x01,
             fn338=STUB_V10, moved=True, foot_sp34=1, foot_sp64=0, w60=0,
             t218=-1, f90c0=1, mv_ok=1, b1f0=0, ov_ret=1, f58a10=0, real_bone=False),
        dict(name="wear7_run_bldg_tent_out", entry_d8f0=False, wear_idx=7, mdl_48d2=0,
             anim_main="Building_Tent_Out", anim_sub="MaRe_Dance", anim_cur="RunCur",
             sp54_diff=True, bparam_mode="not_found", surf_c=3, surf_d=0,
             h_L=(1.0, 5.0), h_R=(0.5, 0.5), st1f4=2, b320=0x01, b378=0x09,
             fn338=0x025fbba0, moved=True, foot_sp34=0, foot_sp64=1, w60=9,
             t218=-1, f90c0=0, mv_ok=1, b1f0=0, ov_ret=0, f58a10=1, real_bone=False),
        dict(name="wear3_ov_fallback_global_eq", entry_d8f0=False, wear_idx=3, mdl_48d2=0,
             anim_main="GlobalMatchAnim", anim_sub="Normal", anim_cur="Walk",
             sp54_diff=False, bparam_mode="empty_str", surf_c=1, surf_d=0,
             h_L=(1.0, 1.0), h_R=(1.0, 1.0), st1f4=0, b320=0x00, b378=0x04,
             fn338=0x025fbba0, moved=False, foot_sp34=1, foot_sp64=0, w60=5,
             t218=0, f90c0=0, mv_ok=0, b1f0=1, ov_ret=0, f58a10=0, real_bone=False),
        dict(name="bldg_stair_up_out_bog_footstep", entry_d8f0=False, wear_idx=0, mdl_48d2=1,
             anim_main="Building_Stair_Up_Out", anim_sub="MaRe_Sing", anim_cur="Idle",
             sp54_diff=True, bparam_mode="empty_str", surf_c=4, surf_d=0,
             h_L=(0.95, 1.05), h_R=(1.0, 1.0), st1f4=0, b320=0x04, b378=0x00,
             fn338=0x025fbba0, moved=False, foot_sp34=1, foot_sp64=0, w60=5,
             t218=5, f90c0=0, mv_ok=1, b1f0=0, ov_ret=0, f58a10=0, real_bone=False),
        dict(name="bldg_stair_dn_in_dash", entry_d8f0=False, wear_idx=7, mdl_48d2=0,
             anim_main="_Dash_Step", anim_sub="MaRe_Clap", anim_cur="Dash",
             sp54_diff=True, bparam_mode="miss_then_hit", surf_c=2, surf_d=0,
             h_L=(1.0, 1.0), h_R=(1.0, 1.0), st1f4=0, b320=0x00, b378=0x04,
             fn338=0x025fbba0, moved=True, foot_sp34=1, foot_sp64=1, w60=5,
             t218=1, f90c0=0, mv_ok=1, b1f0=0, ov_ret=0, f58a10=0, real_bone=False),
        dict(name="bldg_stair_dn_out_run", entry_d8f0=False, wear_idx=0, mdl_48d2=0,
             anim_main="_Run_Fast", anim_sub="Normal", anim_cur="Run",
             sp54_diff=False, bparam_mode="empty_str", surf_c=0, surf_d=0,
             h_L=(1.0, 1.0), h_R=(1.0, 1.0), st1f4=0, b320=0x00, b378=0x00,
             fn338=0x025fbba0, moved=False, foot_sp34=0, foot_sp64=0, w60=5,
             t218=0, f90c0=0, mv_ok=1, b1f0=0, ov_ret=0, f58a10=0, real_bone=False),
        dict(name="bldg_stair_down_in", entry_d8f0=False, wear_idx=0, mdl_48d2=0,
             anim_main="Building_Stair_Down_In", anim_sub="Normal", anim_cur="Walk",
             sp54_diff=False, bparam_mode="empty_str", surf_c=1, surf_d=0,
             h_L=(1.0, 1.0), h_R=(1.0, 1.0), st1f4=0, b320=0x00, b378=0x00,
             fn338=0x025fbba0, moved=False, foot_sp34=1, foot_sp64=1, w60=5,
             t218=0, f90c0=0, mv_ok=1, b1f0=0, ov_ret=0, f58a10=0, real_bone=False),
        dict(name="bldg_stair_down_out", entry_d8f0=False, wear_idx=0, mdl_48d2=0,
             anim_main="Building_Stair_Down_Out", anim_sub="Normal", anim_cur="Other",
             sp54_diff=False, bparam_mode="empty_str", surf_c=2, surf_d=0,
             h_L=(1.0, 1.0), h_R=(1.0, 1.0), st1f4=0, b320=0x00, b378=0x00,
             fn338=0x025fbba0, moved=False, foot_sp34=0, foot_sp64=1, w60=5,
             t218=0, f90c0=0, mv_ok=1, b1f0=0, ov_ret=0, f58a10=0, real_bone=False),
        dict(name="bldg_tent_in", entry_d8f0=False, wear_idx=0, mdl_48d2=0,
             anim_main="Building_Tent_In", anim_sub="Normal", anim_cur="Other",
             sp54_diff=False, bparam_mode="empty_str", surf_c=3, surf_d=0,
             h_L=(1.0, 1.0), h_R=(1.0, 1.0), st1f4=0, b320=0x00, b378=0x00,
             fn338=0x025fbba0, moved=False, foot_sp34=1, foot_sp64=0, w60=5,
             t218=0, f90c0=0, mv_ok=1, b1f0=0, ov_ret=0, f58a10=0, real_bone=False),
        dict(name="bldg_nodoor_in", entry_d8f0=False, wear_idx=0, mdl_48d2=0,
             anim_main="Building_NoDoor_In", anim_sub="Normal", anim_cur="Other",
             sp54_diff=False, bparam_mode="empty_str", surf_c=4, surf_d=0,
             h_L=(1.0, 1.0), h_R=(1.0, 1.0), st1f4=0, b320=0x00, b378=0x00,
             fn338=0x025fbba0, moved=False, foot_sp34=1, foot_sp64=0, w60=5,
             t218=0, f90c0=0, mv_ok=1, b1f0=0, ov_ret=0, f58a10=0, real_bone=False),
        dict(name="bldg_nodoor_out", entry_d8f0=False, wear_idx=0, mdl_48d2=0,
             anim_main="Building_NoDoor_Out", anim_sub="Normal", anim_cur="Other",
             sp54_diff=False, bparam_mode="empty_str", surf_c=0, surf_d=1,
             h_L=(1.0, 1.0), h_R=(1.0, 1.0), st1f4=0, b320=0x00, b378=0x00,
             fn338=0x025fbba0, moved=False, foot_sp34=0, foot_sp64=1, w60=5,
             t218=0, f90c0=0, mv_ok=1, b1f0=0, ov_ret=0, f58a10=0, real_bone=False),
    ]

    for sc in scenarios:
        # Need > 0x1a8000 heap for g_e18 + 0x1a7da4!
        r.reset_mem(heap_check_sz=0x1C0000)
        vt_ss = r.r_u64_init(0x042d0668) + 0x10

        # Global 0x042d0e18 -> ptr -> g_e18 (+0x1a7da4 = float)
        ge18_ptr = HEAP_BASE + 0x0100
        ge18_obj = HEAP_BASE + 0x0200
        r.w_u64(0x042d0e18, ge18_ptr)
        r.w_u64(ge18_ptr, ge18_obj)
        r.w_f32(ge18_obj + 0x1a7d90 + 0x14, 0.45)

        # Static SafeStrings at 0x04a573d8..0x04a57408
        s_d8 = HEAP_BASE + 0x0300; r.w_cstr(s_d8, "FootL_Init")
        s_e0 = HEAP_BASE + 0x0320; r.w_cstr(s_e0, "FootL_Idle")
        s_e8 = HEAP_BASE + 0x0340; r.w_cstr(s_e8, "FootR_Init")
        s_f0 = HEAP_BASE + 0x0360; r.w_cstr(s_f0, "FootR_Idle")
        s_f8 = HEAP_BASE + 0x0380; r.w_cstr(s_f8, "GlobalMatchAnim")
        r.w_u64(0x04a573d8, vt_ss); r.w_u64(0x04a573e0, s_d8)
        r.w_u64(0x04a573e8, vt_ss); r.w_u64(0x04a573f0, s_e8)
        r.w_u64(0x04a573f8, vt_ss); r.w_u64(0x04a57400, s_f8)
        r.w_u8(0x04a73538, 1)  # fast-path CS singleton

        sysv = HEAP_BASE + 0x0400
        x20  = HEAP_BASE + 0x1000
        vt20 = HEAP_BASE + 0x1800
        x1   = HEAP_BASE + 0x2000
        x25  = HEAP_BASE + 0x2100
        x28  = HEAP_BASE + 0x2200
        ui_a = HEAP_BASE + 0x2400  # sp_58 (x25+8)
        ui_b = HEAP_BASE + 0x2800  # sp_38 (x25+10)
        mdl  = HEAP_BASE + 0x10000  # large HumanModel (>0x4930 bytes)
        vt_m = HEAP_BASE + 0x16000
        p890 = HEAP_BASE + 0x16400
        p48  = HEAP_BASE + 0x16600
        p68  = HEAP_BASE + 0x16800
        vt_4460 = HEAP_BASE + 0x16A00
        f13_va  = HEAP_BASE + 0x16B00
        pos_va  = HEAP_BASE + 0x16C00
        bones   = HEAP_BASE + 0x17000
        bflags  = HEAP_BASE + 0x17400
        ring    = HEAP_BASE + 0x17500
        s_cMove = HEAP_BASE + 0x17600
        s_prev  = HEAP_BASE + 0x17640
        s_main  = HEAP_BASE + 0x17700
        s_sub   = HEAP_BASE + 0x17780
        s_cur   = HEAP_BASE + 0x17800
        s_bstr  = HEAP_BASE + 0x17900
        bp_hdr  = HEAP_BASE + 0x18000
        bp_obj  = bp_hdr + 0x80

        # Setup UserInstances with 32 properties (mixed int=0 & float=2!)
        ftypes = {0: 2, 2: 2, 3: 2, 4: 2, 5: 2, 6: 2, 0x10: 2, 0x12: 2, 0x13: 2, 0x14: 2, 0x15: 2}
        setup_xlink_user_inst(r, ui_a, sysv, 0, HEAP_BASE + 0x3000, HEAP_BASE + 0x3400, 1, 1, 1, 0, 32, ftypes)
        setup_xlink_user_inst(r, ui_b, sysv, 0, HEAP_BASE + 0x3100, HEAP_BASE + 0x4800, 1, 1, 1, 0, 32, ftypes)

        r.w_u64(x20, vt20)
        r.w_u64(vt20 + 0x1a0, 0x025cd370)
        r.w_u64(vt20 + 0x2e0, 0x025cda50)
        r.w_u64(vt20 + 0x2b8, 0x025f6260)
        r.w_u64(vt20 + 0x338, sc["fn338"])
        r.w_u64(x20 + 0x1f8, mdl)
        r.w_u32(x20 + 0x1e0, 8)
        r.w_u64(x20 + 0x1e8, bones)
        # Setup 8 bone slots (slot 0 active, slot 1 flag=0, slot 2 bidx=-1)
        for i in range(8):
            ent = bones + i * 0x50
            r.w_u64(ent + 0x40, bflags + i)
            r.w_u8(bflags + i, 1 if i == 0 else 0)
            r.w_u32(ent + 0x48, 0 if i == 0 else 0xFFFFFFFF)

        r.w_u32(x20 + 0x1f4, sc["st1f4"])
        r.w_u8(x20 + 0x1f0, sc["b1f0"])
        r.w_u32(x20 + 0x200, 0x00000001); r.w_u32(x20 + 0x204, 0x00000002)
        r.w_u32(x20 + 0x208, 0x00000003); r.w_u32(x20 + 0x20c, 0x00000004)
        r.w_u32(x20 + 0x210, 5)
        r.w_u32(x20 + 0x214, 3)
        r.w_u32(x20 + 0x218, sc["t218"] & 0xFFFFFFFF)
        r.w_u32(x20 + 0x21c, 10 if sc["t218"] == 5 else 1)
        # Ring buffer (cap=4, head=2, cnt=3 -> wraps!)
        r.w_u64(x20 + 0x220, ring)
        r.w_u32(x20 + 0x228, 4)
        r.w_u32(x20 + 0x22c, 2)
        r.w_u32(x20 + 0x230, 3)
        for k in range(4):
            r.w_u32(ring + k * 16 + 8, 10 + k)
        r.w_u32(x20 + 0x2f8, 2)
        if sc["moved"]:
            r.w_f32(x20 + 0x2fc, 0.0); r.w_f32(x20 + 0x300, 0.0); r.w_f32(x20 + 0x304, 0.0)
        else:
            r.w_f32(x20 + 0x2fc, 10.0); r.w_f32(x20 + 0x300, 0.0); r.w_f32(x20 + 0x304, 20.0)
        r.w_u8(x20 + 0x320, sc["b320"])
        r.w_u8(x20 + 0x378, sc["b378"])
        r.w_f32(x20 + 0x5c0, 0.25)

        r.w_u64(x1 + 0x08, x25)
        r.w_u64(x1 + 0x10, x28)
        r.w_u64(x25 + 0x08, ui_a)
        r.w_u64(x25 + 0x10, ui_b)

        r.w_u64(x28 + 0x10, pos_va)
        r.w_f32(pos_va + 0, 10.0); r.w_f32(pos_va + 4, 1.0); r.w_f32(pos_va + 8, 20.0)
        r.w_f32(x28 + 0x1c, 1.75)
        # Note w24_flip=1 swaps (b0<->b2, b1<->b3); set foot_sp34/sp64 cleanly!
        r.w_u8(x28 + 0x20, sc["foot_sp64"]); r.w_u8(x28 + 0x21, sc["foot_sp64"])
        r.w_u8(x28 + 0x22, sc["foot_sp34"]); r.w_u8(x28 + 0x23, sc["foot_sp34"])
        r.w_f32(x28 + 0x24, 0.85)
        r.w_f32(x28 + 0x28, 0.65)
        r.w_f32(x28 + 0x2c, 0.20)
        r.w_cstr(s_cMove, "cMove" if sc["moved"] else "cIdle")
        r.w_cstr(s_prev, "cIdle")
        r.w_u64(x28 + 0x38, s_cMove)
        r.w_u64(x28 + 0x48, s_prev)
        r.w_f32(x28 + 0x54, 1.5); r.w_f32(x28 + 0x58, 2.5); r.w_f32(x28 + 0x5c, 3.5)
        r.w_u32(x28 + 0x60, sc["w60"])

        # Model setup
        r.w_u64(mdl, vt_m)
        r.w_u64(vt_m + 0x118, STUB_V3)
        r.w_u64(vt_m + 0x4c8, STUB_V0)
        r.w_u64(vt_m + 0x518, STUB_V1)
        r.w_u64(mdl + 0x48, p48)
        r.w_u64(p48 + 0x68, p68)
        r.w_u32(p48 + 0x230, 0x11)
        r.w_u32(p68 + 0x2b4, 0x20000000)
        ltbl62 = HEAP_BASE + 0x17C00
        r.w_u64(ltbl62 + 0, 0x0395f45d)
        r.w_u64(ltbl62 + 8, 0x039c82e2)
        r.w_u64(mdl + 0x890, p890)
        if sc["real_bone"]:
            # Exercise real bone matrix multiply in 0x017cfc10 & 0x017d6eb0 inside 0x025f6260!
            p8a8 = HEAP_BASE + 0x19000
            p38  = HEAP_BASE + 0x19100
            ent0 = HEAP_BASE + 0x19200
            sk0  = HEAP_BASE + 0x19300
            vtsk = HEAP_BASE + 0x19400
            arr0 = HEAP_BASE + 0x19500
            ob0  = HEAP_BASE + 0x19600
            vtob = HEAP_BASE + 0x19700
            vec0 = HEAP_BASE + 0x19800
            r.w_u64(mdl + 0x8a8, p8a8)
            r.w_u64(p8a8 + 0x38, p38); r.w_u64(p38 + 0, ent0); r.w_u64(ent0, sk0)
            r.w_u64(sk0, vtsk); r.w_u64(vtsk + 0x70, STUB_V11)
            r.w_u32(mdl + 0xbfc, 0x00010000)
            r.w_u32(mdl + 0xbd0, 0x00020000)
            r.w_u32(mdl + 0xe70, 2); r.w_u64(mdl + 0xe78, arr0); r.w_u64(arr0, ob0)
            r.w_u64(ob0 + 0x30, vtob); r.w_u64(vtob + 0xf0, STUB_V12)
            r.w_f32(vec0 + 0, 1.25); r.w_f32(vec0 + 4, -0.5); r.w_f32(vec0 + 8, 2.75)
        else:
            r.w_u32(mdl + 0xbfc, 0xFFFFFFFF)
            r.w_u32(mdl + 0xbd0, 0xFFFFFFFF)
        r.w_u32(mdl + 0xdf0, sc["wear_idx"])
        r.w_u64(mdl + 0x4460, vt_4460)
        r.w_u64(vt_4460 + 0xf0, STUB_V2)
        r.w_f32(f13_va, 0.95)
        r.w_u32(mdl + 0x48c4, 3)
        r.w_u8(mdl + 0x48d1, 1)  # triggers Flap
        r.w_u8(mdl + 0x48d2, sc["mdl_48d2"])

        r.w_cstr(s_main, sc["anim_main"])
        r.w_cstr(s_sub,  sc["anim_sub"])
        r.w_cstr(s_cur,  sc["anim_cur"])

        # BPARAM string & table
        r.w_u64(s_bstr + 0x00, vt_ss)
        r.w_u64(s_bstr + 0x08, s_bstr + 0x20)
        r.w_cstr(s_bstr + 0x20, "" if sc["bparam_mode"] == "empty_str" else "ShoesNormal")
        r.w_u32(s_bstr + 0x58, 0x555)
        r.w_u32(bp_obj + 0x00, 0x80)  # delta = 0x80 -> hdr = bp_hdr
        r.w_u16(bp_hdr + 0x08, 2)
        r.w_u8(bp_hdr + 0x0a, 0)
        if sc["bparam_mode"] in ("miss_then_hit", "cached_hit"):
            r.w_u32(bp_hdr + 0x0c + 0, 0x84761fb6); r.w_u32(bp_hdr + 0x0c + 4, 0x10)
            r.w_u32(bp_hdr + 0x0c + 8, 0xfc3116b5); r.w_u32(bp_hdr + 0x0c + 12, 0x11)
            r.w_u8(bp_obj + 0x10, 0)  # sp_50 = 1
            r.w_u8(bp_obj + 0x11, 1)  # w12 = 0
        fva = r.r_u64_init(0x042e8d60)
        cva = r.r_u64_init(0x042e8d68)
        if sc["bparam_mode"] == "cached_hit":
            r.w_u8(fva, 1)
            r.w_u32(cva + 0x20, 0x10)
            r.w_u32(cva + 0x24, 0x11)
        else:
            r.w_u8(fva, 0)

        h_call_idx = {"uc": 0, "c": 0}
        heights = [sc["h_L"][0], sc["h_L"][1], sc["h_R"][0], sc["h_R"][1]]

        def h_6260(kind, ctx, addr, log):
            x0 = r.get_x(kind, ctx, 0)
            if addr == STUB_V14:
                r.set_x(kind, ctx, 0, sysv)
            elif addr == STUB_V0:
                dst = r.get_x(kind, ctx, 1)
                for i in range(12):
                    r.w_f32_ctx(kind, ctx, dst + i * 4, float(i) * 0.25)
                log.append(("v4c8", x0))
            elif addr == STUB_V1:
                r.w_u32_ctx(kind, ctx, r.get_x(kind, ctx, 1), 2)
                log.append(("v518", x0))
            elif addr == STUB_V2:
                r.set_x(kind, ctx, 0, f13_va)
                log.append(("v4460_f0", x0))
            elif addr == STUB_V3:
                ai = r.get_x(kind, ctx, 1)
                slot = r.get_x(kind, ctx, 2)
                r.w_u64_ctx(kind, ctx, ai + 0x00, s_prev if sc["sp54_diff"] else s_cur)
                r.w_u64_ctx(kind, ctx, ai + 0x08, s_cur)
                r.w_u32_ctx(kind, ctx, ai + 0x10, 5)
                r.w_u64_ctx(kind, ctx, ai + 0x20, s_main if slot == 0 else s_sub)
                log.append(("v118", slot))
            elif addr == STUB_V10:
                log.append(("v338", x0, r.get_x(kind, ctx, 1)))
            elif addr == STUB_V11:
                dst = r.get_x(kind, ctx, 1)
                vals = [0.8, -0.6, 0.0, 1.5, 0.6, 0.8, 0.0, -2.5, 0.0, 0.0, 1.0, 3.0]
                for i_m, fv in enumerate(vals):
                    r.w_f32_ctx(kind, ctx, dst + i_m * 4, fv)
                log.append(("skel_v70", r.get_x(kind, ctx, 2)))
            elif addr == STUB_V12:
                r.set_x(kind, ctx, 0, HEAP_BASE + 0x19800)
                log.append(("ob0_vf0", x0))
            elif addr == 0x017d8270:
                dst = r.get_x(kind, ctx, 2)
                for i in range(12):
                    r.w_f32_ctx(kind, ctx, dst + i * 4, float(i + 1))
                log.append(("d8270", r.get_x(kind, ctx, 1)))
            elif addr == 0x0265f8d0:
                r.w_u32_ctx(kind, ctx, x0, 11)
                r.w_u32_ctx(kind, ctx, r.get_x(kind, ctx, 1), 22)
                log.append(("65f8d0", r.r_u32(kind, ctx, r.get_x(kind, ctx, 2))))
            elif addr == 0x017c95d0:
                sret = r.get_x(kind, ctx, 8)
                r.w_u32_ctx(kind, ctx, sret + 0, 0x10000000)
                log.append(("c95d0", r.r_u32(kind, ctx, x0)))
            elif addr == 0x017e2900:
                r.set_x(kind, ctx, 0, ltbl62)
                log.append(("e2900",))
            elif addr in (0x017d9790, 0x017d9720):
                r.set_x(kind, ctx, 0, 1 if addr == 0x017d9790 else 2)
                log.append((hex(addr), x0))
            elif addr == 0x025b7680:
                r.w_u32_ctx(kind, ctx, x0 + 0, 10)
                r.w_u32_ctx(kind, ctx, x0 + 4, 20)
                r.w_u32_ctx(kind, ctx, x0 + 8, sc["surf_c"])
                r.w_u32_ctx(kind, ctx, x0 + 12, sc["surf_d"])
                log.append(("5b7680", r.r_u32(kind, ctx, r.get_x(kind, ctx, 1) + 0x18)))
            elif addr == 0x025b79d0:
                r.w_u32_ctx(kind, ctx, x0 + 0, 31)
                r.w_u32_ctx(kind, ctx, x0 + 4, 32)
                log.append(("5b79d0", r.r_u8(kind, ctx, r.get_x(kind, ctx, 1) + 0x1c)))
            elif addr == 0x017e2900:
                r.set_x(kind, ctx, 0, ltbl)
                log.append(("e2900",))
            elif addr == 0x01046c90:
                r.set_x(kind, ctx, 0, 0)
                log.append(("c90", r.get_x(kind, ctx, 2)))
            elif addr == 0x01046e10:
                ss_r = HEAP_BASE + 0x17B00
                r.w_u64_ctx(kind, ctx, ss_r + 8, s_cur)
                r.set_x(kind, ctx, 0, ss_r)
                log.append(("e10", r.get_x(kind, ctx, 1)))
            elif addr == 0x02662800:
                r.set_x(kind, ctx, 0, 1)
                log.append(("662800", r.get_x(kind, ctx, 3)))
            elif addr == 0x02662430:
                r.set_x(kind, ctx, 0, s_bstr)
                log.append(("662430", r.get_x(kind, ctx, 1)))
            elif addr == 0x017d6750:
                r.set_x(kind, ctx, 0, sc["mv_ok"])
                log.append(("d6750", r.r_cstr(kind, ctx, r.r_u64(kind, ctx, x0 + 8))))
            elif addr in (0x020504a0, 0x020504c0):
                r.set_x(kind, ctx, 0, sc["ov_ret"])
                log.append((hex(addr), r.get_s_bits(kind, ctx, 0)))
            elif addr in (0x0152b280, 0x0152b3e0, 0x01f58890, 0x01a13760, 0x01a13fe0, 0x01f589e0, 0x01a13820):
                log.append((hex(addr),))
            elif addr == 0x01f58a10:
                r.set_x(kind, ctx, 0, sc["f58a10"])
                log.append(("f58a10", r.r_u32(kind, ctx, r.get_x(kind, ctx, 1))))
            elif addr == 0x017e58c0:
                r.set_x(kind, ctx, 0, bp_obj)
                log.append(("e58c0", r.r_u32(kind, ctx, x0)))
            elif addr == 0x017cf9a0:
                dst = r.get_x(kind, ctx, 2)
                b = r.get_x(kind, ctx, 1)
                r.w_f32_ctx(kind, ctx, dst + 0, float(b))
                r.w_f32_ctx(kind, ctx, dst + 4, 1.0)
                r.w_f32_ctx(kind, ctx, dst + 8, 2.0)
                r.set_x(kind, ctx, 0, 1)
                log.append(("cf9a0", b))
            elif addr == 0x0118b470:
                ci = h_call_idx[kind]
                h_call_idx[kind] = ci + 1
                hv = heights[ci % len(heights)]
                r.set_s_bits(kind, ctx, 0, f32_bits(hv))
                log.append(("b470", ci, f32_bits(hv)))
            elif addr == 0x025f90c0:
                r.set_x(kind, ctx, 0, sc["f90c0"])
                log.append(("f90c0", x0))
            elif addr == 0x02656c10:
                log.append(("656c10", r.r_cstr(kind, ctx, r.get_x(kind, ctx, 1)), r.get_x(kind, ctx, 2)))
            elif addr in (0x0265a8e0, 0x0265aa60):
                # Log payload bytes
                p1 = r.get_x(kind, ctx, 1)
                log.append((hex(addr), x0, r.read_ctx(kind, ctx, p1, 0x38)))
            elif addr in (0x017eaf80, 0x017f5f10, 0x029a25a0, 0x029a25c0):
                log.append((hex(addr), x0))
            else:
                raise AssertionError(f"Unexpected call {hex(addr)}")

        entry_pc = 0x0264d8f0 if sc["entry_d8f0"] else 0x025f6260
        r.run_and_compare(entry_pc, {0: x20, 1: x1}, handler=h_6260, tag=f"6260_{sc['name']}")
        cases += 1

    return cases


def test_wave_l_new_hles(main_img: bytes, lib) -> int:
    """Wave L WL-P23-2c: Unicorn 0-ULP differential tests for 0x010881e0, 0x01be97b0, 0x01dc0800."""
    wl_stubs = [
        # 0x010881e0 callees
        0x01001bf0, 0x01089a50, 0x01089ce0,
        0x02665e80, 0x02665e60, 0x02665e50, 0x02990820,
        # 0x01be97b0 callees
        0x01cc1b00, 0x01bc82f0, 0x01bc5b00,
        # 0x01dc0800 callees
        0x01db6da0, 0x01da3fc0, 0x01e70590,
        ADDR_GUARD_ACQ, ADDR_GUARD_REL,
    ]
    r = DualRunner(main_img, lib, ext_stubs=wl_stubs)
    cases = 0

    # --- 1. 0x010881e0 (NpcXLink::resolveCategoryStrings) ---
    def run_81e0(mode, row_mode, cache_mode, f1_val, f2_val, tag):
        r.reset_mem()
        out1  = HEAP_BASE + 0x1000
        out2  = HEAP_BASE + 0x1100
        in_ss = HEAP_BASE + 0x1200
        vt_o  = HEAP_BASE + 0x1300
        vt_i  = HEAP_BASE + 0x1380
        in_str = HEAP_BASE + 0x1400
        mgr_ptr = HEAP_BASE + 0x1500
        mgr_obj = HEAP_BASE + 0x1600
        flag_va = HEAP_BASE + 0x1700
        cache_va = HEAP_BASE + 0x1800
        row_va  = HEAP_BASE + 0x2000
        hdr_va  = HEAP_BASE + 0x2200
        col_tbl = HEAP_BASE + 0x2400

        r.w_u64(vt_o + 0x10, STUB_V0)
        r.w_u64(vt_i + 0x18, STUB_V1)
        r.w_u64(out1, vt_o)
        r.w_u64(out2, vt_o)
        r.w_u64(in_ss, vt_i)
        r.w_u64(in_ss + 8, in_str)
        r.w_cstr(in_str, "cat00")

        r.w_u64(0x042d3770 if mode == 1 else 0x042d3788, mgr_ptr)
        r.w_u64(mgr_ptr, mgr_obj)
        r.w_u64(0x042d3778 if mode == 1 else 0x042d3790, flag_va)
        r.w_u64(0x042d3780 if mode == 1 else 0x042d3798, cache_va)

        col1_off = 0x38 if mode == 1 else 0x78
        col2_off = 0x3c if mode == 1 else 0x7c

        # Row contents
        r.w_u32(row_va + 0, 0 if row_mode == "zero_hdr" else 1)
        r.w_u8(row_va + 0x10, f1_val)
        r.w_u8(row_va + 0x11, f2_val)

        # Column table: hash 0xbe782346 -> off 0x10, hash 0x04ac1bea -> off 0x11
        if cache_mode == "miss_hash":
            r.w_u32(col_tbl + 0, 0x11111111); r.w_u32(col_tbl + 4, 0x10)
            r.w_u32(col_tbl + 8, 0x22222222); r.w_u32(col_tbl + 12, 0x11)
        else:
            r.w_u32(col_tbl + 0, 0xbe782346); r.w_u32(col_tbl + 4, 0x10)
            r.w_u32(col_tbl + 8, 0x04ac1bea); r.w_u32(col_tbl + 12, 0x11)

        if cache_mode == "warm":
            r.w_u8(flag_va, 1)
            r.w_u32(cache_va + col1_off, 0x10)
            r.w_u32(cache_va + col2_off, 0x11)
        elif cache_mode == "warm_neg2":
            r.w_u8(flag_va, 1)
            r.w_u32(cache_va + col1_off, 0xFFFFFFFE)
            r.w_u32(cache_va + col2_off, 0xFFFFFFFE)
        elif cache_mode == "warm_neg1":
            r.w_u8(flag_va, 1)
            r.w_u32(cache_va + col1_off, 0xFFFFFFFF)
            r.w_u32(cache_va + col2_off, 0xFFFFFFFF)
        else:
            r.w_u8(flag_va, 0)

        def h_81e0(kind, ctx, addr, log):
            x0 = r.get_x(kind, ctx, 0)
            if addr == STUB_V0:
                sptr = r.r_u64(kind, ctx, r.get_x(kind, ctx, 1) + 8)
                log.append(("out_assign", x0, hex(sptr)))
            elif addr == STUB_V1:
                log.append(("in_assure", x0))
            elif addr == 0x01001bf0:
                log.append(("hash", r.r_cstr(kind, ctx, x0), r.get_x(kind, ctx, 1)))
                r.set_x(kind, ctx, 0, 0x12345678)
            elif addr in (0x01089a50, 0x01089ce0):
                hv = r.r_u32(kind, ctx, r.get_x(kind, ctx, 1))
                log.append((hex(addr), x0, hex(hv)))
                r.set_x(kind, ctx, 0, 0 if row_mode == "null" else row_va)
            elif addr == 0x02665e80:
                log.append(("get_hdr", x0))
                if cache_mode == "null_hdr":
                    r.set_x(kind, ctx, 0, 0)
                else:
                    r.set_x(kind, ctx, 0, hdr_va)
            elif addr == 0x02665e60:
                log.append(("get_cols", x0))
                if cache_mode == "null_cols":
                    r.set_x(kind, ctx, 0, 0)
                else:
                    r.set_x(kind, ctx, 0, col_tbl)
            elif addr == 0x02665e50:
                log.append(("get_cnt", x0))
                if cache_mode == "zero_cnt":
                    r.set_x(kind, ctx, 0, 0)
                elif cache_mode == "zero_row_after_col1":
                    r.w_u32_ctx(kind, ctx, row_va, 0)
                    r.set_x(kind, ctx, 0, 2)
                else:
                    r.set_x(kind, ctx, 0, 2)
            elif addr == 0x02990820:
                log.append(("fmt", x0, hex(r.get_x(kind, ctx, 1)), r.r_cstr(kind, ctx, r.get_x(kind, ctx, 2))))
            else:
                raise AssertionError(f"Unexpected {hex(addr)}")

        r.run_and_compare(0x010881e0, {0: 0, 1: out1, 2: out2, 3: in_ss, 4: mode},
                          handler=h_81e0, tag=tag)

    run_81e0(2, "ok", "warm", 1, 1, "81e0_mode2")
    run_81e0(3, "ok", "warm", 1, 1, "81e0_mode3")
    cases += 2
    for mode in (1, 0):
        for f1, f2 in [(0, 0), (1, 0), (0, 1), (1, 1)]:
            run_81e0(mode, "ok", "warm", f1, f2, f"81e0_m{mode}_warm_{f1}_{f2}")
            cases += 1
        for cm in ("cold", "warm_neg1", "warm_neg2", "miss_hash", "null_hdr", "null_cols", "zero_cnt", "zero_row_after_col1"):
            run_81e0(mode, "ok", cm, 1, 1, f"81e0_m{mode}_{cm}")
            cases += 1
        for rm in ("null", "zero_hdr"):
            run_81e0(mode, rm, "warm", 1, 1, f"81e0_m{mode}_row_{rm}")
            cases += 1

    # --- 2. 0x01be97b0 (NpcActor::isSpecialSpeechTarget) ---
    for has_5a0, cc_ret, b6, b7, v8, v9, v10 in [
        (False, 0, 0x00, 0x00, 0, 0, 0),
        (True,  1, 0x10, 0x02, 1, 2, 3),
        (True,  0, 0x0c, 0x00, 5, 5, 7),
        (True,  0, 0xfc, 0x3a, 5, 7, 5),
        (True,  0, 0xab, 0xcd, 5, 7, 9),
        (True,  0, 0xff, 0xff, 9, 9, 9),
    ]:
        r.reset_mem()
        actor = HEAP_BASE + 0x1000
        p5a0  = HEAP_BASE + 0x1800
        mgr_ptr = HEAP_BASE + 0x1900
        mgr_obj = HEAP_BASE + 0x1A00
        g_v9    = HEAP_BASE + 0x1B00
        r.w_u64(actor + 0x5a0, p5a0 if has_5a0 else 0)
        r.w_u8(p5a0 + 6, b6)
        r.w_u8(p5a0 + 7, b7)
        r.w_u64(0x042d0df0, mgr_ptr)
        r.w_u64(mgr_ptr, mgr_obj)
        r.w_u64(0x042d5038, g_v9)
        r.w_u8(g_v9, v9)

        def h_97b0(kind, ctx, addr, log):
            if addr == 0x01cc1b00:
                log.append(("cc1b00", r.get_x(kind, ctx, 0)))
                r.set_x(kind, ctx, 0, cc_ret)
            elif addr == 0x01bc82f0:
                x8 = r.get_x(kind, ctx, 8)
                log.append(("bc82f0", r.get_x(kind, ctx, 0)))
                r.w_u8_ctx(kind, ctx, x8, v10)
            elif addr == 0x01bc5b00:
                x0 = r.get_x(kind, ctx, 0)
                w1 = r.get_x(kind, ctx, 1) & 0xFFFFFFFF
                log.append(("bc5b00", hex(w1)))
                r.w_u8_ctx(kind, ctx, x0, v8)
            else:
                raise AssertionError(f"Unexpected {hex(addr)}")

        r.run_and_compare(0x01be97b0, {0: actor}, check_ret_w0=True, handler=h_97b0,
                          tag=f"be97b0_{has_5a0}_{cc_ret}_{v8}_{v9}_{v10}")
        cases += 1

    # --- 3. 0x01dc0800 (PlayerModel::isWearBit0xE) ---
    for bits in (0x00000000, 0x00004000, 0xFFFFBFFF, 0xFFFFFFFF, 0x00002000, 0x00008000):
        r.reset_mem()
        pl_mdl = HEAP_BASE + 0x1000
        bit_va = HEAP_BASE + 0x1400
        r.w_u32(bit_va, bits)

        def h_0800(kind, ctx, addr, log):
            if addr == 0x01db6da0:
                log.append(("db6da0", r.get_x(kind, ctx, 0)))
                r.set_x(kind, ctx, 0, 0xCAFE)
            elif addr == 0x01da3fc0:
                log.append(("da3fc0", r.get_x(kind, ctx, 1)))
                r.w_u64_ctx(kind, ctx, r.get_x(kind, ctx, 0), 0xBEEF)
            elif addr == 0x01e70590:
                v = r.r_u64(kind, ctx, r.get_x(kind, ctx, 0))
                log.append(("e70590", hex(v)))
                r.set_x(kind, ctx, 0, bit_va)
            else:
                raise AssertionError(f"Unexpected {hex(addr)}")

        r.run_and_compare(0x01dc0800, {0: pl_mdl}, check_ret_w0=True, handler=h_0800,
                          tag=f"dc0800_{bits:08x}")
        cases += 1

    return cases


def test_wave_l_sqrtf() -> int:
    """Wave L WL-P23-2c: Verify NpcXLink (0x01088870) and PlayerXLink (0x0108b6e0) use sqrtf(sq) directly."""
    harness_c = r"""
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"

extern void hle_game_01088870(Cpu *c);
extern void hle_game_0108b6e0(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

static float g_captured_speed = -1.0f;
static uint32_t g_log_exp_calls = 0u;

void guest_call(Cpu *c, uint64_t addr) {
    uint8_t *m = c->mem;
    if (addr == 0x0298b4b0ull || addr == 0x0298b440ull) {
        g_log_exp_calls++;
    } else if (addr == 0x00810010ull) {
        // actor RTTI -> 1
        c->x[0] = 1ull;
    } else if (addr == 0x00810020ull) {
        // mdl RTTI -> 0
        c->x[0] = 0ull;
    } else if (addr == 0x00810030ull) {
        // mdl +0xf8 -> 0
        c->x[0] = 0ull;
    } else if (addr == 0x026500d0ull) {
        uint32_t pair = (uint32_t)c->x[1];
        uint32_t p_a  = (uint32_t)le_ld64(m + pair + 0u);
        uint32_t p_b  = (uint32_t)le_ld64(m + pair + 8u);
        // NpcXLink passes non-null p_a; speed is at p_b + 0x2c (sp_va + 0x5c = p_b + 0x2c)
        // PlayerXLink passes p_a == 0; speed is at p_b + 0x2c (sp_va + 0x3c = p_b + 0x2c)
        (void)p_a;
        g_captured_speed = le_ldf32(m + p_b + 0x2cu);
    } else {
        c->x[0] = 0ull;
    }
}

int main(void) {
    uint8_t *mem = (uint8_t *)calloc(1, 0x06800000u);
    assert(mem != NULL);
    g_guest_base = mem;

    // Setup static GOTs & RTTI guards
    le_st64(mem + 0x042d0660u, 0x06410000ull);
    le_st64(mem + 0x042d0668u, 0x06410010ull);
    le_st64(mem + 0x042d0670u, 0x06410020ull);
    le_st64(mem + 0x042d0680u, 0x06410030ull);
    le_st64(mem + 0x042d06b0u, 0x06410040ull);
    le_st64(mem + 0x042d26d8u, 0x06410060ull); le_st8(mem + 0x06410060u, 1u);
    le_st64(mem + 0x042d26b8u, 0x06410068ull); le_st8(mem + 0x06410068u, 1u);
    le_st64(mem + 0x042d25f0u, 0x06410070ull); le_st8(mem + 0x06410070u, 1u);
    le_st64(mem + 0x042d2600u, 0x06410078ull); le_st8(mem + 0x06410078u, 1u);
    le_st64(mem + 0x042d2a60u, 0x06410080ull);
    le_st64(mem + 0x06410080u, 0x06410090ull);
    le_st32(mem + 0x06410090u + 0x15cu, 1u); // bypass PlayerXLink tool block

    uint32_t x19   = 0x06401000u;
    uint32_t actor = 0x06402000u;
    uint32_t vt_ac = 0x06402800u;
    le_st64(mem + x19 + 0x48u, actor);
    le_st64(mem + x19 + 0x300u, 0x06410020ull);
    le_st64(mem + x19 + 0x308u, x19 + 0x314u);
    le_st32(mem + x19 + 0x310u, 0x20u);
    le_st64(mem + actor + 0x00u, vt_ac);
    le_st64(mem + vt_ac + 0x20u, 0x00810010ull);

    // Case 1: NpcXLink (3, -4, 0) -> sqrtf(25) == 5.0f, 0 log/exp calls
    le_stf32(mem + actor + 0x2bcu, 3.0f);
    le_stf32(mem + actor + 0x2c0u, -4.0f);
    le_stf32(mem + actor + 0x2c4u, 0.0f);
    Cpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = x19;
    g_captured_speed = -1.0f; g_log_exp_calls = 0u;
    hle_game_01088870(&cpu);
    assert(g_log_exp_calls == 0u);
    assert(g_captured_speed == 5.0f);

    // Case 2: PlayerXLink (1, 2, 2) -> sqrtf(9) == 3.0f, 0 log/exp calls
    le_stf32(mem + actor + 0x2bcu, 1.0f);
    le_stf32(mem + actor + 0x2c0u, 2.0f);
    le_stf32(mem + actor + 0x2c4u, 2.0f);
    memset(&cpu, 0, sizeof(cpu));
    cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = x19;
    g_captured_speed = -1.0f; g_log_exp_calls = 0u;
    hle_game_0108b6e0(&cpu);
    assert(g_log_exp_calls == 0u);
    assert(g_captured_speed == 3.0f);

    // Case 3: Zero velocity -> 0.0f, 0 log/exp calls
    le_stf32(mem + actor + 0x2bcu, 0.0f);
    le_stf32(mem + actor + 0x2c0u, 0.0f);
    le_stf32(mem + actor + 0x2c4u, 0.0f);
    memset(&cpu, 0, sizeof(cpu));
    cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = x19;
    g_captured_speed = -1.0f; g_log_exp_calls = 0u;
    hle_game_01088870(&cpu);
    assert(g_log_exp_calls == 0u);
    assert(g_captured_speed == 0.0f);

    free(mem);
    return 0;
}
"""
    with tempfile.TemporaryDirectory(prefix="t37_wavel_sqrt_") as td:
        hpath = Path(td) / "wavel_sqrt.c"
        binpath = Path(td) / "wavel_sqrt"
        hpath.write_text(harness_c)
        cmd = [
            "cc", "-O2", "-ffp-contract=off",
            "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-unused-function",
            "-DGAME_HOT_HLE_STANDALONE", "-DGAME_HOT_HLE_TEST_WAVE_L_SQRT=1",
            f"-I{ROOT / 'runtime' / 'include'}",
            str(ROOT / "runtime" / "hle" / "game_hot_hle_t37_xlink_p3.c"),
            str(hpath), "-lm", "-o", str(binpath),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(binpath)], check=True)
    return 3


def test_wave_j_e2a_npc_xlink_throttle() -> int:
    """Wave J J2-E.2a + Wave L WL-P23-2c: Off-screen 3 Hz & distant on-screen non-talking NPC XLink 10 Hz tests."""
    harness_c = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"

extern void hle_game_01088870(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

static uint32_t g_gov = 0u;
static bool     g_dense = false;
static bool     g_offscreen_throttle = false;
static bool     g_distant_villager = false;
static float    g_distant_min_dist = 0.0f;
static bool     g_sec_throttle = false;
static uint32_t g_sec_calls = 0u;
static uint32_t g_sec_cadence = 0u;
static uint32_t g_body_calls = 0u;

uint32_t acnh_perf_cpu_gov_level(void) { return g_gov; }
bool     acnh_perf_dense_island_active(void) { return g_dense; }
bool     acnh_perf_should_throttle_offscreen_npc_xlink(
    const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags) {
    (void)mem; (void)actor_va; (void)mc_flags;
    return g_offscreen_throttle;
}
bool     acnh_perf_is_distant_onscreen_villager(
    const uint8_t *mem, uint64_t actor_va, float min_dist) {
    (void)mem; (void)actor_va;
    g_distant_min_dist = min_dist;
    return g_distant_villager;
}
bool     acnh_perf_should_throttle_onscreen_npc_secondary(uint64_t actor_va, uint32_t cadence) {
    (void)actor_va;
    g_sec_calls++;
    g_sec_cadence = cadence;
    return g_sec_throttle;
}

void guest_call(Cpu *c, uint64_t addr) {
    g_body_calls++;
    // Return minimal safe values so full path terminates cleanly
    if (addr == 0x00810020ull) { c->x[0] = 0ull; }
    else if (addr == 0x026500d0ull) { c->x[0] = 0ull; }
    else { c->x[0] = 0ull; }
}

static void setup_base(uint8_t *mem, uint32_t x19, uint32_t actor, uint32_t mc, uint32_t xf, uint32_t react) {
    memset(mem + 0x06400000u, 0, 0x20000u);
    le_st64(mem + 0x042d0668u, 0x06418000ull);
    le_st64(mem + 0x042d26d8u, 0x06418020ull); le_st8(mem + 0x06418020u, 1u);
    le_st64(mem + 0x042d26e0u, 0x06418028ull);
    le_st64(mem + 0x042d25f0u, 0x06418030ull); le_st8(mem + 0x06418030u, 1u);
    le_st64(mem + 0x042d25f8u, 0x06418038ull);
    le_st64(mem + 0x042d2600u, 0x06418040ull); le_st8(mem + 0x06418040u, 1u);
    le_st64(mem + 0x042d2608u, 0x06418048ull);
    le_st64(mem + 0x042d26b8u, 0x06418050ull); le_st8(mem + 0x06418050u, 1u);
    le_st64(mem + 0x042d26c0u, 0x06418058ull);

    le_st64(mem + x19 + 0x48u, actor);
    le_st64(mem + x19 + 0x300u, 0x06418010ull);
    le_st64(mem + x19 + 0x308u, x19 + 0x314u);
    le_st32(mem + x19 + 0x310u, 0x20u);

    le_st64(mem + actor + 0x00u, 0x040d58a0ull); // NpcActor vtable
    le_st32(mem + actor + 0x15cu, 0u);           // non-player pid
    le_st64(mem + actor + 0x60u, mc);
    le_st64(mem + actor + 0x68u, xf);
    le_st64(mem + actor + 0x310u, react);

    le_st64(mem + mc + 0x00u, 0x06418100ull);
    le_st64(mem + 0x06418100u + 0x10u, 0x00810020ull); // RTTI returns 0 -> fast exit of full path
    le_st32(mem + mc + 0x8f8u, 0x200u); // on-screen
    le_stf32(mem + xf + 0x290u, 0.0f);
    le_st8(mem + xf + 0x2c8u, 0u);
    le_st32(mem + react + 8u, 0u);
}

static void run_one(uint8_t *mem, uint32_t x19, bool exp_throttled, uint32_t exp_sec_calls) {
    g_sec_calls = 0u;
    g_sec_cadence = 0u;
    g_body_calls = 0u;
    g_distant_min_dist = 0.0f;
    Cpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.mem = mem;
    cpu.sp  = 0x06318000ull;
    cpu.x[0] = (uint64_t)x19;
    hle_game_01088870(&cpu);
    assert(g_sec_calls == exp_sec_calls);
    if (exp_sec_calls > 0u) {
        assert(g_sec_cadence == 3u);
        assert(g_distant_min_dist == 55.0f);
    }
    if (exp_throttled) {
        assert(g_body_calls == 0u);
        assert(le_ld8(mem + x19 + 0x2e0u) == 0u);
    } else {
        assert(g_body_calls > 0u);
    }
}

int main(void) {
    uint8_t *mem = (uint8_t *)calloc(1, 0x06800000u);
    assert(mem != NULL);
    g_guest_base = mem;
    const uint32_t x19   = 0x06401000u;
    const uint32_t actor = 0x06402000u;
    const uint32_t mc    = 0x06403000u;
    const uint32_t xf    = 0x06409000u;
    const uint32_t react = 0x0640A000u;

    g_gov = 2u; g_dense = true; g_distant_villager = true;
    g_sec_throttle = true; g_offscreen_throttle = false;

    // 1. Distant on-screen non-player NPC (0x040d58a0, > 55u) -> THROTTLED (cadence 3, 0 body calls)
    setup_base(mem, x19, actor, mc, xf, react);
    run_one(mem, x19, true, 1u);

    // 2. Distant walking NPC (> 55u, no footstep/trigger/reaction) -> ALSO THROTTLED at 10 Hz in Wave L!
    setup_base(mem, x19, actor, mc, xf, react);
    le_stf32(mem + xf + 0x290u, 0.5f);
    run_one(mem, x19, true, 1u);

    // 3. Foreground on-screen Villager (<= 55u, is_distant == false) -> NEVER throttled (100% 30 Hz)!
    setup_base(mem, x19, actor, mc, xf, react);
    g_distant_villager = false;
    run_one(mem, x19, false, 0u);
    g_distant_villager = true;

    // 4. PlayerActor vtable (0x040e3578) -> NEVER throttled!
    setup_base(mem, x19, actor, mc, xf, react);
    le_st64(mem + actor + 0x00u, 0x040e3578ull);
    run_one(mem, x19, false, 0u);

    // 5. PlayerActor pid==1 shield -> NEVER throttled!
    setup_base(mem, x19, actor, mc, xf, react);
    le_st32(mem + actor + 0x15cu, 1u);
    run_one(mem, x19, false, 0u);

    // 6. Footstep event pending (mc+0x46ba != 0) -> NEVER throttled!
    setup_base(mem, x19, actor, mc, xf, react);
    le_st8(mem + mc + 0x46bau, 1u);
    run_one(mem, x19, false, 0u);

    // 7. Non-empty reaction queue (react+8 != 0) -> NEVER throttled!
    setup_base(mem, x19, actor, mc, xf, react);
    le_st32(mem + react + 8u, 1u);
    run_one(mem, x19, false, 0u);

    // 8. Pending XLink trigger (x19+0x2e0 != 0) -> NEVER throttled!
    setup_base(mem, x19, actor, mc, xf, react);
    le_st8(mem + x19 + 0x2e0u, 1u);
    run_one(mem, x19, false, 0u);

    // 9. gov < 2 or dense == false -> NEVER throttled!
    setup_base(mem, x19, actor, mc, xf, react);
    g_gov = 1u;
    run_one(mem, x19, false, 0u);
    g_gov = 2u; g_dense = false;
    run_one(mem, x19, false, 0u);

    // 10. Active 1-in-3 frame (hook returns false) -> runs full body!
    setup_base(mem, x19, actor, mc, xf, react);
    g_dense = true; g_sec_throttle = false;
    run_one(mem, x19, false, 1u);

    // 11. Strictly off-screen Villager (mc_flags==0) -> throttled by off-screen hook!
    setup_base(mem, x19, actor, mc, xf, react);
    le_st32(mem + mc + 0x8f8u, 0u);
    g_offscreen_throttle = true;
    run_one(mem, x19, true, 0u);

    free(mem);
    return 0;
}
"""
    with tempfile.TemporaryDirectory(prefix="t37_wavej_test_") as td:
        hpath = Path(td) / "wavej_xlink.c"
        binpath = Path(td) / "wavej_xlink"
        hpath.write_text(harness_c)
        cmd = [
            "cc", "-O2", "-ffp-contract=off",
            "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-unused-function",
            "-DGAME_HOT_HLE_STANDALONE", "-DGAME_HOT_HLE_TEST_WAVE_J_HOOKS=1",
            f"-I{ROOT / 'runtime' / 'include'}",
            str(ROOT / "runtime" / "hle" / "game_hot_hle_t37_xlink_p3.c"),
            str(hpath), "-lm", "-o", str(binpath),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(binpath)], check=True)
    return 12


def test_wave_u6_emotion_xlink_shields() -> int:
    """Wave U U6: Verify NPC & Player emotion XLink shields (46c0, ELink, Slot-1, 55u foreground radius)."""
    harness_c = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"

extern void hle_game_01088870(Cpu *c);
extern void hle_game_0108b6e0(Cpu *c);
extern void hle_game_025f6260(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

static uint32_t g_gov = 3u;
static bool     g_dense = true;
static bool     g_cam_cut = false;
static uint32_t g_frame = 100u;
static bool     g_distant_villager = true;
static bool     g_bg_15hz_skip = false;
static bool     g_sec_throttle = true;
static float    g_last_min_dist = 0.0f;
static uint32_t g_body_calls = 0u;
static uint32_t g_bone_mtx_calls = 0u;

uint32_t acnh_perf_cpu_gov_level(void) { return g_gov; }
bool     acnh_perf_dense_island_active(void) { return g_dense; }
bool     acnh_perf_is_cam_cut_cooldown(void) { return g_cam_cut; }
uint32_t acnh_perf_get_frame_count32(void) { return g_frame; }
bool     acnh_perf_should_throttle_offscreen_npc_xlink(
    const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags) {
    (void)mem; (void)actor_va; (void)mc_flags;
    return false;
}
bool     acnh_perf_is_distant_onscreen_villager(
    const uint8_t *mem, uint64_t actor_va, float min_dist) {
    (void)mem; (void)actor_va;
    g_last_min_dist = min_dist;
    return g_distant_villager;
}
bool     acnh_perf_villager_bg_15hz_skip(
    const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags, bool allow_moving) {
    (void)mem; (void)actor_va; (void)mc_flags; (void)allow_moving;
    return g_bg_15hz_skip;
}
bool     acnh_perf_should_throttle_onscreen_npc_secondary(uint64_t actor_va, uint32_t cadence) {
    (void)actor_va; (void)cadence;
    return g_sec_throttle;
}

static uint32_t g_ltbl_va = 0u;
static uint32_t g_empty_ss_va = 0u;
static uint32_t g_empty_cstr_va = 0u;
static uint32_t g_sys_va = 0u;

void guest_call(Cpu *c, uint64_t addr) {
    g_body_calls++;
    if (addr == 0x00810010ull) {
        g_bone_mtx_calls++;
        c->x[0] = 0ull;
    } else if (addr == 0x00810020ull) {
        c->x[0] = 0ull;
    } else if (addr == 0x00810030ull) {
        c->x[0] = (uint64_t)g_sys_va;
    } else if (addr == 0x00810040ull) {
        c->x[0] = (uint64_t)g_empty_cstr_va; // pointer to 0.0f
    } else if (addr == 0x017e2900ull) {
        c->x[0] = (uint64_t)g_ltbl_va;
    } else if (addr == 0x01046e10ull) {
        c->x[0] = (uint64_t)g_empty_ss_va;
    } else if (addr == 0x0265f8d0ull) {
        c->x[0] = (uint64_t)g_empty_cstr_va;
    } else {
        c->x[0] = 0ull;
    }
}

static void init_common_gots(uint8_t *mem) {
    const uint32_t gbase = 0x06480000u;
    memset(mem + gbase, 0, 0x1000u);
    g_empty_cstr_va = gbase + 0x000u; // '\0'
    g_empty_ss_va   = gbase + 0x040u;
    g_ltbl_va       = gbase + 0x080u;
    g_sys_va        = gbase + 0x0c0u; // sys+0x78 == 0 -> property sets exit cleanly
    le_st64(mem + 0x042d0660u, g_empty_cstr_va);
    le_st64(mem + 0x042d0668u, gbase + 0x100u);
    le_st64(mem + 0x042d0670u, gbase + 0x120u);
    le_st64(mem + 0x042d0680u, gbase + 0x140u);
    le_st64(mem + 0x042d06b0u, gbase + 0x160u);
    le_st64(mem + 0x042d07a0u, gbase + 0x180u);
    le_st64(mem + 0x042d1298u, gbase + 0x1a0u);
    le_st64(mem + 0x042d17a0u, gbase + 0x1c0u);
    le_st64(mem + 0x042d0e18u, gbase + 0x200u);
    le_st64(mem + gbase + 0x200u, gbase + 0x220u);
    le_st64(mem + 0x042e8f40u, gbase + 0x240u); le_st8(mem + gbase + 0x240u, 1u);
    le_st64(mem + 0x042e8f48u, gbase + 0x260u); // wcnt == 0
    le_st64(mem + 0x042e8d60u, gbase + 0x280u); le_st8(mem + gbase + 0x280u, 1u);
    le_st64(mem + 0x042e8d68u, gbase + 0x290u);
    le_st64(mem + 0x042d26d8u, gbase + 0x300u); le_st8(mem + gbase + 0x300u, 1u);
    le_st64(mem + 0x042d26e0u, gbase + 0x308u);
    le_st64(mem + 0x042d25f0u, gbase + 0x310u); le_st8(mem + gbase + 0x310u, 1u);
    le_st64(mem + 0x042d25f8u, gbase + 0x318u);
    le_st64(mem + 0x042d2600u, gbase + 0x320u); le_st8(mem + gbase + 0x320u, 1u);
    le_st64(mem + 0x042d2608u, gbase + 0x328u);
    le_st64(mem + 0x042d26b8u, gbase + 0x330u); le_st8(mem + gbase + 0x330u, 1u);
    le_st64(mem + 0x042d26c0u, gbase + 0x338u);
    le_st64(mem + 0x042d2a60u, gbase + 0x340u);
    le_st64(mem + gbase + 0x340u, gbase + 0x400u); // g_a60 object

    le_st64(mem + g_empty_ss_va + 8u, g_empty_cstr_va);
    le_st64(mem + g_ltbl_va + 0u, g_empty_cstr_va);
    le_st64(mem + g_ltbl_va + 8u, g_empty_cstr_va);
}

static void run_npc(uint8_t *mem, uint32_t x19, bool exp_throttled) {
    g_body_calls = 0u;
    g_last_min_dist = 0.0f;
    Cpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = (uint64_t)x19;
    hle_game_01088870(&cpu);
    if (exp_throttled) {
        assert(g_body_calls == 0u);
    } else {
        assert(g_body_calls > 0u);
    }
}

static void run_pl_xl(uint8_t *mem, uint32_t x19, uint32_t frame, bool exp_skipped) {
    g_frame = frame;
    g_body_calls = 0u;
    Cpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = (uint64_t)x19;
    hle_game_0108b6e0(&cpu);
    if (exp_skipped) {
        assert(g_body_calls == 0u);
    } else {
        assert(g_body_calls > 0u);
    }
}

static void run_pl_user(uint8_t *mem, uint32_t x20, uint32_t x1, uint32_t frame, bool exp_skipped) {
    g_frame = frame;
    g_body_calls = 0u;
    g_bone_mtx_calls = 0u;
    Cpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = (uint64_t)x20; cpu.x[1] = (uint64_t)x1;
    hle_game_025f6260(&cpu);
    if (exp_skipped) {
        assert(g_bone_mtx_calls == 0u);
    } else {
        assert(g_bone_mtx_calls > 0u);
    }
}

int main(void) {
    uint8_t *mem = (uint8_t *)calloc(1, 0x06800000u);
    assert(mem != NULL);
    g_guest_base = mem;
    init_common_gots(mem);

    // =========================================================================
    // Part 1: Fix 1A — hle_game_01088870 (NpcXLinkComponent::calcImpl) shields
    // =========================================================================
    const uint32_t npc_x19 = 0x06401000u;
    const uint32_t npc_act = 0x06402000u;
    const uint32_t npc_mc  = 0x06403000u;
    const uint32_t npc_xf  = 0x06409000u;
    const uint32_t npc_rct = 0x0640a000u;
    const uint32_t npc_xu  = 0x0640c000u;
    const uint32_t npc_ui  = 0x0640f000u;
    const uint32_t vt_mc   = 0x0640f800u;

    le_st64(mem + npc_x19 + 0x48u, npc_act);
    le_st64(mem + npc_x19 + 0x300u, 0x06480100ull);
    le_st64(mem + npc_x19 + 0x308u, npc_x19 + 0x314u);
    le_st32(mem + npc_x19 + 0x310u, 0x20u);
    le_st8 (mem + npc_x19 + 0x2b0u, 1u); // XLinkHandle active
    le_st64(mem + npc_x19 + 0x2b8u, npc_xu);

    le_st64(mem + npc_act + 0x00u, 0x040d58a0ull); // NpcActor vtable
    le_st32(mem + npc_act + 0x15cu, 5u);
    le_st64(mem + npc_act + 0x60u, npc_mc);
    le_st64(mem + npc_act + 0x68u, npc_xf);
    le_st64(mem + npc_act + 0x310u, npc_rct);

    le_st64(mem + npc_mc + 0x00u, vt_mc);
    le_st64(mem + vt_mc + 0x10u, 0x00810020ull); // RTTI -> 0
    le_st32(mem + npc_mc + 0x8f8u, 0x200u);      // on-screen

    // 1. Distant > 55u, idle 46c0, el_st == 0 -> throttled (min_dist == 55.0f)!
    g_distant_villager = true; g_bg_15hz_skip = false; g_sec_throttle = true;
    run_npc(mem, npc_x19, true);
    assert(g_last_min_dist == 55.0f);

    // 2. Pending 46c0 emit (all 4 slots) -> NEVER throttled (blocks 10 Hz >55u & bg_15hz)!
    const uint32_t emit_offs[4] = { 0x078u, 0x0f8u, 0x178u, 0x1f8u };
    for (int k = 0; k < 4; k++) {
        g_distant_villager = true; g_bg_15hz_skip = true;
        le_st8(mem + npc_mc + 0x46c0u + emit_offs[k], 1u);
        run_npc(mem, npc_x19, false);
        le_st8(mem + npc_mc + 0x46c0u + emit_offs[k], 0u);
    }

    // 3. Active ELink (el_st == 5 at xu+0x14a8) -> NEVER throttled (blocks >55u AND bg_15hz)!
    le_st32(mem + npc_xu + 0x14a8u, 5u);
    g_distant_villager = true; g_bg_15hz_skip = true;
    run_npc(mem, npc_x19, false);
    g_distant_villager = false; g_bg_15hz_skip = true;
    run_npc(mem, npc_x19, false);
    le_st32(mem + npc_xu + 0x14a8u, 0u);

    // 4. Non-streamed active ELink UserInstance (el_st==0, flags&2, ui+0xd8==0) -> NEVER throttled!
    le_st8 (mem + npc_xu + 0x14a0u, 2u);
    le_st64(mem + npc_xu + 0x14b8u, npc_ui);
    le_st8 (mem + npc_ui + 0xd8u, 0u); // active!
    le_st64(mem + npc_ui + 0x10u, npc_ui + 8u);
    g_distant_villager = true; g_bg_15hz_skip = false;
    run_npc(mem, npc_x19, false);

    // 5. Same ELink UserInstance now idle (ui+0xd8==2, empty event list) -> throttled cleanly!
    le_st8(mem + npc_ui + 0xd8u, 2u);
    run_npc(mem, npc_x19, true);
    le_st8 (mem + npc_xu + 0x14a0u, 0u);
    le_st64(mem + npc_xu + 0x14b8u, 0ull);

    // 6. Active AS Slot-1 emotion layer ([mc+0xdc0] & 2) -> NEVER throttled!
    le_st32(mem + npc_mc + 0xdc0u, 2u);
    run_npc(mem, npc_x19, false);
    le_st32(mem + npc_mc + 0xdc0u, 0u);

    // 7. Foreground <= 55u (is_distant(55.0f)==false, bg_15hz==false) -> NEVER throttled!
    g_distant_villager = false; g_bg_15hz_skip = false;
    run_npc(mem, npc_x19, false);
    assert(g_last_min_dist == 55.0f);

    // =========================================================================
    // Part 2: Fix 1B — hle_game_0108b6e0 (PlayerXLinkComponent::calcImpl)
    // =========================================================================
    const uint32_t pl_x19  = 0x06411000u;
    const uint32_t pl_act  = 0x06412000u;
    const uint32_t pl_mc   = 0x06413000u;
    const uint32_t pl_xf   = 0x06419000u;
    const uint32_t pl_p70  = 0x0641a000u;
    const uint32_t pl_xu   = 0x0641c000u;
    const uint32_t pl_ui   = 0x0641f000u;
    const uint32_t pl_vtac = 0x0641f800u;
    const uint32_t g_a60   = 0x06480400u;

    le_st64(mem + pl_x19 + 0x48u, pl_act);
    le_st64(mem + pl_x19 + 0x300u, 0x06480100ull);
    le_st64(mem + pl_x19 + 0x308u, pl_x19 + 0x314u);
    le_st32(mem + pl_x19 + 0x310u, 0x20u);
    le_st8 (mem + pl_x19 + 0x2b0u, 1u); // XLinkHandle active
    le_st64(mem + pl_x19 + 0x2b8u, pl_xu);

    le_st64(mem + pl_act + 0x00u, 0x040e3578ull); // Player vtable
    le_st32(mem + pl_act + 0x15cu, 1u);           // Player pid == 1
    le_st64(mem + pl_act + 0x60u, pl_mc);
    le_st64(mem + pl_act + 0x68u, pl_xf);
    le_st64(mem + pl_act + 0x70u, pl_p70);
    le_st64(mem + pl_mc + 0x00u, vt_mc);          // RTTI -> 0
    le_st32(mem + pl_mc + 0x8f8u, 0x200u);
    (void)pl_vtac;

    // 8. Baseline idle Player (g_a60_mode == 1, dc0 == 0, el_st == 0): frame 100 runs, frame 101 skips!
    le_st32(mem + g_a60 + 0x15cu, 1u);
    run_pl_xl(mem, pl_x19, 100u, false);
    run_pl_xl(mem, pl_x19, 101u, true);

    // 9. Active AS Slot-1 emotion ([mc+0xdc0] & 2) with g_a60_mode == 1 -> MUST NOT SKIP (30 Hz)!
    le_st32(mem + pl_mc + 0xdc0u, 2u);
    run_pl_xl(mem, pl_x19, 102u, false);
    run_pl_xl(mem, pl_x19, 103u, false);
    // Also with g_a60_mode == 0 -> MUST NOT SKIP (30 Hz)!
    le_st32(mem + g_a60 + 0x15cu, 0u);
    run_pl_xl(mem, pl_x19, 104u, false);
    run_pl_xl(mem, pl_x19, 105u, false);
    le_st32(mem + pl_mc + 0xdc0u, 0u);
    le_st32(mem + g_a60 + 0x15cu, 1u);

    // 10. Active ELink (el_st == 5 at pl_xu+0x14a8) -> MUST NOT SKIP (30 Hz)!
    le_st32(mem + pl_xu + 0x14a8u, 5u);
    run_pl_xl(mem, pl_x19, 106u, false);
    run_pl_xl(mem, pl_x19, 107u, false);
    le_st32(mem + pl_xu + 0x14a8u, 0u);

    // 11. Non-streamed active ELink UserInstance -> MUST NOT SKIP; once idle -> skips!
    le_st8 (mem + pl_xu + 0x14a0u, 2u);
    le_st64(mem + pl_xu + 0x14b8u, pl_ui);
    le_st8 (mem + pl_ui + 0xd8u, 0u);
    le_st64(mem + pl_ui + 0x10u, pl_ui + 8u);
    run_pl_xl(mem, pl_x19, 108u, false);
    run_pl_xl(mem, pl_x19, 109u, false);
    le_st8(mem + pl_ui + 0xd8u, 2u);
    run_pl_xl(mem, pl_x19, 110u, false);
    run_pl_xl(mem, pl_x19, 111u, true);

    // =========================================================================
    // Part 3: Fix 1B — hle_game_025f6260 (HumanXLinkUser::calcImpl)
    // =========================================================================
    const uint32_t u_x20    = 0x06420000u;
    const uint32_t u_vt20   = 0x06421000u;
    const uint32_t u_x1     = 0x06421400u;
    const uint32_t u_x25    = 0x06421500u;
    const uint32_t u_x28    = 0x06421600u;
    const uint32_t u_pos    = 0x06421800u;
    const uint32_t u_slink  = 0x06422000u; // sp_58 (active so Q8 fast-path doesn't short-circuit)
    const uint32_t u_elink  = 0x06422400u; // sp_38 (ELink UserInstance)
    const uint32_t u_user   = 0x06422800u;
    const uint32_t u_inner  = 0x06422900u;
    const uint32_t u_vtin   = 0x06422a00u;
    const uint32_t u_mdl    = 0x06423000u;
    const uint32_t u_vtmdl  = 0x06428000u;
    const uint32_t u_vt4460 = 0x06428800u;

    le_st64(mem + u_x20, u_vt20);
    le_st64(mem + u_vt20 + 0x338u, 0x025fbba0ull); // no-op post hook
    le_st64(mem + u_x20 + 0x1f8u, u_mdl);
    le_st32(mem + u_x20 + 0x218u, 0xffffffffu);    // timer < 0 (idle)
    le_st8 (mem + u_x20 + 0x320u, 1u);
    le_st8 (mem + u_x20 + 0x378u, 1u);

    le_st64(mem + u_x1 + 0x08u, u_x25);
    le_st64(mem + u_x1 + 0x10u, u_x28);
    le_st64(mem + u_x25 + 0x08u, u_slink);
    le_st64(mem + u_x25 + 0x10u, u_elink);
    le_st64(mem + u_x28 + 0x10u, u_pos);
    le_st64(mem + u_x28 + 0x38u, g_empty_cstr_va);
    le_st64(mem + u_x28 + 0x48u, g_empty_cstr_va);

    // Wire User->inner->vt[+0x20] -> g_sys_va (sys+0x78 == 0 -> safe fast return in property sets)
    le_st64(mem + u_user + 0x18u, u_inner);
    le_st64(mem + u_inner, u_vtin);
    le_st64(mem + u_vtin + 0x20u, 0x00810030ull);
    le_st64(mem + u_slink + 0x30u, u_user);
    le_st8 (mem + u_slink + 0xd8u, 0u); // SLink active so Q8 idle fast-path does NOT trigger!
    le_st64(mem + u_slink + 0x10u, u_slink + 8u);
    le_st64(mem + u_elink + 0x30u, u_user);
    le_st8 (mem + u_elink + 0xd8u, 2u); // ELink idle
    le_st64(mem + u_elink + 0x10u, u_elink + 8u);

    le_st64(mem + u_mdl, u_vtmdl);
    le_st64(mem + u_vtmdl + 0x118u, 0x00810020ull);
    le_st64(mem + u_vtmdl + 0x4c8u, 0x00810010ull); // bone-mtx sync sentinel!
    le_st64(mem + u_vtmdl + 0x518u, 0x00810020ull);
    le_st64(mem + u_mdl + 0x48u, pl_act);
    le_st32(mem + u_mdl + 0xbfcu, 0xffffffffu);
    le_st32(mem + u_mdl + 0xbd0u, 0xffffffffu);
    le_st64(mem + u_mdl + 0x4460u, u_vt4460);
    le_st64(mem + u_vt4460 + 0xf0u, 0x00810040ull);

    // 12. Idle ELink + Slot-1 == 0 -> frame 200 runs full body, frame 201 skips odd frame!
    run_pl_user(mem, u_x20, u_x1, 200u, false);
    run_pl_user(mem, u_x20, u_x1, 201u, true);

    // 13. Active AS Slot-1 emotion ([mdl+0xdc0] & 2) -> MUST NOT SKIP (bone matrices 30 Hz)!
    le_st32(mem + u_mdl + 0xdc0u, 2u);
    run_pl_user(mem, u_x20, u_x1, 202u, false);
    run_pl_user(mem, u_x20, u_x1, 203u, false);
    le_st32(mem + u_mdl + 0xdc0u, 0u);

    // 14. Active ELink sp_38 ((sp_38+0xd8 & 2) == 0) -> MUST NOT SKIP (bone matrices 30 Hz)!
    le_st8(mem + u_elink + 0xd8u, 0u);
    run_pl_user(mem, u_x20, u_x1, 204u, false);
    run_pl_user(mem, u_x20, u_x1, 205u, false);
    le_st8(mem + u_elink + 0xd8u, 2u);

    // 15. Playing ELink event in sp_38 (sp_38+0x10 != sp_38+8) -> MUST NOT SKIP (30 Hz)!
    le_st64(mem + u_elink + 0x10u, u_elink + 0x40u);
    run_pl_user(mem, u_x20, u_x1, 206u, false);
    run_pl_user(mem, u_x20, u_x1, 207u, false);
    le_st64(mem + u_elink + 0x10u, u_elink + 8u);

    // 16. Once ELink & Slot-1 return idle -> odd-frame skip resumes cleanly!
    run_pl_user(mem, u_x20, u_x1, 208u, false);
    run_pl_user(mem, u_x20, u_x1, 209u, true);

    free(mem);
    return 0;
}
"""
    with tempfile.TemporaryDirectory(prefix="t37_waveu6_test_") as td:
        hpath = Path(td) / "waveu6_emotion_xlink.c"
        binpath = Path(td) / "waveu6_emotion_xlink"
        hpath.write_text(harness_c)
        cmd = [
            "cc", "-O2", "-ffp-contract=off",
            "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-unused-function",
            "-DGAME_HOT_HLE_STANDALONE", "-DGAME_HOT_HLE_TEST_WAVE_U_HOOKS=1",
            f"-I{ROOT / 'runtime' / 'include'}",
            str(ROOT / "runtime" / "hle" / "game_hot_hle_t37_xlink_p3.c"),
            str(hpath), "-lm", "-o", str(binpath),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(binpath)], check=True)
    return 16


def main():
    tmp, lib = build_c_lib()
    try:
        main_img = load_main_image()
        r = DualRunner(main_img, lib)

        suites = [
            ("Batch 3 (7 PCs: 02680a90..0267d630 tree-walk)",         test_batch3_tree_walk),
            ("Batch 1A (5 PCs: 010827a0 + 4 virtual thunks)",        test_batch1_thunks_and_entry),
            ("Batch 1B (2 PCs: 0264f350 + 0264ec90 PropCtrl)",       test_batch1_prop_ctrl),
            ("Batch 1C (5 PCs: 02655410/a90/c00 + 0264a440/ac00)",   test_batch1_elink_slink),
            ("Batch 1D (3 PCs: 02656700/710 + 02653e80)",            test_batch1_propsync_and_postcalc),
            ("Batch 1E (2 PCs: 01088870 Npc + 0108b6e0 Player)",     test_batch1_human_xlink_impls),
            ("Batch 2A (21 PCs: 025ccdb0..029aa0e0 leaves/FMA)",     test_batch2_leaves),
            ("Batch 2B (2 PCs: 025cd370 + 025f6260 HumanXLinkUser)", test_batch2_core_025cd370_and_025f6260),
        ]

        print("=== Tier-37 Human XLink P3 & World Tree-Walk Unicorn Differential Results ===")
        total = 0
        for label, fn in suites:
            n = fn(r)
            total += n
            print(f"  PASS  {n:3d} cases  {label}")
        n_wl = test_wave_l_new_hles(main_img, lib)
        total += n_wl
        print(f"  PASS  {n_wl:3d} cases  Wave L WL-P23-2c (3 PCs: 010881e0 + 01be97b0 + 01dc0800)")
        n_sq = test_wave_l_sqrtf()
        total += n_sq
        print(f"  PASS  {n_sq:3d} cases  Wave L WL-P23-2c sqrtf(sq) direct replacement")
        n_j = test_wave_j_e2a_npc_xlink_throttle()
        total += n_j
        print(f"  PASS  {n_j:3d} cases  Wave J/L On-Screen & Off-Screen NPC XLink Throttle Tiers")
        n_u6 = test_wave_u6_emotion_xlink_shields()
        total += n_u6
        print(f"  PASS  {n_u6:3d} cases  Wave U U6 NPC & Player Emotion XLink Shields (ELink/46c0/Slot-1/55u)")
        print(f"TOTAL: {total}/{total} PASSED (50 functions + Wave J/L/U6, 0 RAM diffs, 0 ULP diffs)")
    finally:
        tmp.cleanup()


if __name__ == "__main__":
    main()
