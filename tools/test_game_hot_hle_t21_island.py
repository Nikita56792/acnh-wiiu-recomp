#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t21_island.c (Wave 25 Tier-21 Island & Phase-1 HLEs):
    1.  0x02ad7880: Matrix34->Matrix44 transpose+store (COLD main_p7, pure leaf)
    2.  0x014de220: UnitRect 2D bitset scan (COLD main_p1, inlines 6 iterator helpers)
    3.  0x029dab90: agl::UniformBlock::setUniform 2D row-strided copy
    4.  0x0100a730: sead::Delegate::invoke() (COLD main_p0)
    5.  0x01001bf0: Murmur3_32 on null-terminated C string (pure leaf)
    6.  0x02155650: RTTI + state check + tail dispatch (+ inlined 0x0267e260)
    7.  0x015652a0: FieldManager::calcPhase1 (+ inlined 0x015425f0/550560/529de0/51e0a0)
    8.  0x01619320: FieldGridCull::checkDirty (COLD main_p1, + inlined 0x01a13760/a14540)
    9.  0x01618720: FieldGridCull::updateBounds (COLD main_p1, + inlined UnitPos)
   10.  0x01619280: FieldGridCull::calcPhase1 (#4 [p1prof])
   11.  0x0159a250: Spawner::checkSlotsLeaf (COLD main_p1, pure leaf)
   12.  0x01599e10: Spawner::calcPhase1 (#2 [p1prof])
   13.  0x017f4180: ActorPart::updateItemSlot (+ inlined 0x01f589b0)
   14.  0x0103fe00: ActorHandle::lock (+ inlined 0x01062e50)
   15.  0x01c64a00: PlayerItemEquip::calcPhase1 (#1 [p1prof], + inlined 0x017599a0/a60/9f0)

Unicorn executes the REAL unstubbed ARM64 machine code from ACNH v1.0.0 `main` NSO
(including every inlined callee!). Asserts 0 RAM diffs, 0 ULP float diffs, exact
callee-saved register preservation, and exact external call logs.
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
    UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2, UC_ARM64_REG_Q3,
    UC_ARM64_REG_Q4,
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

# Real guest functions under test (15)
ADDR_02AD7880 = 0x02ad7880
ADDR_014DE220 = 0x014de220
ADDR_029DAB90 = 0x029dab90
ADDR_0100A730 = 0x0100a730
ADDR_01001BF0 = 0x01001bf0
ADDR_02155650 = 0x02155650
ADDR_015652A0 = 0x015652a0
ADDR_01619320 = 0x01619320
ADDR_01618720 = 0x01618720
ADDR_01619280 = 0x01619280
ADDR_0159A250 = 0x0159a250
ADDR_01599E10 = 0x01599e10
ADDR_017F4180 = 0x017f4180
ADDR_0103FE00 = 0x0103fe00
ADDR_01C64A00 = 0x01c64a00

# External boundary callees stubbed symmetrically in Unicorn & C standalone harness
ADDR_CXA_GUARD_ACQ = 0x0320e3e0
ADDR_CXA_GUARD_REL = 0x0320e3f0
ADDR_0320E5C0      = 0x0320e5c0
ADDR_02154C20      = 0x02154c20
ADDR_015397C0      = 0x015397c0
ADDR_01545C00      = 0x01545c00
ADDR_01690E50      = 0x01690e50
ADDR_01690410      = 0x01690410
ADDR_01FFBC90      = 0x01ffbc90
ADDR_01528E60      = 0x01528e60
ADDR_026500D0      = 0x026500d0
ADDR_01FEF380      = 0x01fef380
ADDR_018815B0      = 0x018815b0
ADDR_01A0EB70      = 0x01a0eb70
ADDR_0152C330      = 0x0152c330
ADDR_01618B30      = 0x01618b30
ADDR_0161A080      = 0x0161a080
ADDR_0161A3B0      = 0x0161a3b0
ADDR_01BC8790      = 0x01bc8790
ADDR_0159A500      = 0x0159a500
ADDR_01F58D00      = 0x01f58d00
ADDR_01065040      = 0x01065040
ADDR_01065160      = 0x01065160
ADDR_0106A370      = 0x0106a370
ADDR_017D1E80      = 0x017d1e80
ADDR_01C64F90      = 0x01c64f90
ADDR_01C61C40      = 0x01c61c40

# Custom vtable / delegate / callback stubs
STUB_UBO_V38      = STUB_BASE + 0x000
STUB_DLG_DIRECT   = STUB_BASE + 0x010
STUB_DLG_VIRT     = STUB_BASE + 0x020
STUB_2155_RTTI    = STUB_BASE + 0x030
STUB_SPWN_F8      = STUB_BASE + 0x040
STUB_SPWN_100     = STUB_BASE + 0x050
STUB_SPWN_108     = STUB_BASE + 0x060
STUB_SPWN_110     = STUB_BASE + 0x070
STUB_SPWN_1B8     = STUB_BASE + 0x080
STUB_THR_PRIO     = STUB_BASE + 0x090
STUB_MDL_GET_1D0  = STUB_BASE + 0x0a0
STUB_MDL_SET_1C8  = STUB_BASE + 0x0b0
STUB_COMP_RTTI    = STUB_BASE + 0x0c0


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
    "hle_game_02ad7880",
    "hle_game_014de220",
    "hle_game_029dab90",
    "hle_game_0100a730",
    "hle_game_01001bf0",
    "hle_game_02155650",
    "hle_game_015652a0",
    "hle_game_01619320",
    "hle_game_01618720",
    "hle_game_01619280",
    "hle_game_0159a250",
    "hle_game_01599e10",
    "hle_game_017f4180",
    "hle_game_0103fe00",
    "hle_game_01c64a00",
]


def build_c_lib():
    tmp = tempfile.TemporaryDirectory(prefix="t21_island_test_")
    harness_c = Path(tmp.name) / "harness.c"
    harness_c.write_text(HARNESS_C)
    so_path = Path(tmp.name) / "libt21island.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(harness_c),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t21_island.c"),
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

        self.custom_stubs = [
            STUB_UBO_V38, STUB_DLG_DIRECT, STUB_DLG_VIRT, STUB_2155_RTTI,
            STUB_SPWN_F8, STUB_SPWN_100, STUB_SPWN_108, STUB_SPWN_110, STUB_SPWN_1B8,
            STUB_THR_PRIO, STUB_MDL_GET_1D0, STUB_MDL_SET_1C8, STUB_COMP_RTTI,
        ]
        for s in self.custom_stubs:
            self.uc.mem_write(s, ARM64_RET_INSN)

        main_map_sz = max((len(main_img) + 0xFFF) & ~0xFFF, 0x04000000)
        self.uc.mem_map(MAIN_BASE, main_map_sz, UC_PROT_ALL)
        self.uc.mem_write(MAIN_BASE, main_img)
        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        self.ext_stubs = [
            ADDR_CXA_GUARD_ACQ, ADDR_CXA_GUARD_REL, ADDR_0320E5C0, ADDR_02154C20,
            ADDR_015397C0, ADDR_01545C00, ADDR_01690E50, ADDR_01690410,
            ADDR_01FFBC90, ADDR_01528E60, ADDR_026500D0,
            ADDR_01FEF380, ADDR_018815B0, ADDR_01A0EB70, ADDR_0152C330,
            ADDR_01618B30, ADDR_0161A080, ADDR_0161A3B0,
            ADDR_01BC8790, ADDR_0159A500,
            ADDR_01F58D00, ADDR_01065040, ADDR_01065160, ADDR_0106A370,
            ADDR_017D1E80, ADDR_01C64F90, ADDR_01C61C40,
        ]
        for a in self.ext_stubs:
            self.uc.mem_write(a, ARM64_RET_INSN)

        self.stub_addrs = set(self.ext_stubs) | set(self.custom_stubs)
        self.uc_log = []
        self.c_log = []
        self.behavior = {}

        for a in sorted(self.stub_addrs):
            self.uc.hook_add(UC_HOOK_CODE, self._uc_hook, begin=a, end=a)

        self._c_cb_ref = GUEST_CALL_CB(self._c_hook)
        self.lib.test_set_guest_callback(self._c_cb_ref)

        # Secondary Unicorn for running real ARM64 when C delegates to an unstubbed helper (e.g. 0x0168be90)
        self.uc_sub = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.uc_sub.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.uc_sub.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
        self.uc_sub.mem_write(RET_LR, ARM64_RET_INSN)
        for s in self.custom_stubs:
            self.uc_sub.mem_write(s, ARM64_RET_INSN)
        self.uc_sub.mem_map(MAIN_BASE, main_map_sz, UC_PROT_ALL)
        self.uc_sub.mem_write(MAIN_BASE, main_img)
        self.uc_sub.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc_sub.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)
        for a in self.ext_stubs:
            self.uc_sub.mem_write(a, ARM64_RET_INSN)
        for a in sorted(self.stub_addrs):
            self.uc_sub.hook_add(UC_HOOK_CODE, self._uc_sub_hook, begin=a, end=a)

    def write_both(self, va: int, data: bytes):
        self.uc.mem_write(va, data)
        ctypes.memmove(self.c_arena_ptr + va, data, len(data))

    def w8(self, va: int, val: int):
        self.write_both(va, bytes([val & 0xFF]))

    def w16(self, va: int, val: int):
        self.write_both(va, struct.pack("<H", val & 0xFFFF))

    def w32(self, va: int, val: int):
        self.write_both(va, struct.pack("<I", val & 0xFFFFFFFF))

    def w64(self, va: int, val: int):
        self.write_both(va, struct.pack("<Q", val & 0xFFFFFFFFFFFFFFFF))

    def wf32(self, va: int, val: float):
        self.write_both(va, struct.pack("<f", val))

    def read_uc(self, va: int, n: int) -> bytes:
        return bytes(self.uc.mem_read(va, n))

    def read_c(self, va: int, n: int) -> bytes:
        return ctypes.string_at(self.c_arena_ptr + va, n)

    def clear_heap(self):
        self.write_both(HEAP_BASE, bytes(HEAP_SIZE))

    def _run_real_arm64_for_c(self, c, addr):
        self.uc_sub.mem_write(HEAP_BASE, ctypes.string_at(self.c_arena_ptr + HEAP_BASE, HEAP_SIZE))
        self.uc_sub.mem_write(STACK_BASE, ctypes.string_at(self.c_arena_ptr + STACK_BASE, STACK_SIZE))
        self.uc_sub.mem_write(0x042d0000, ctypes.string_at(self.c_arena_ptr + 0x042d0000, 0x350000))
        self.uc_sub.reg_write(UC_ARM64_REG_SP, int(c.sp))
        self.uc_sub.reg_write(UC_ARM64_REG_X30, RET_LR)
        for i, reg in enumerate((UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3)):
            self.uc_sub.reg_write(reg, int(c.x[i]))
        self.uc_sub.emu_start(addr, RET_LR, timeout=5_000_000)
        c.x[0] = self.uc_sub.reg_read(UC_ARM64_REG_X0)
        ctypes.memmove(self.c_arena_ptr + HEAP_BASE, bytes(self.uc_sub.mem_read(HEAP_BASE, HEAP_SIZE)), HEAP_SIZE)
        ctypes.memmove(self.c_arena_ptr + 0x042d0000, bytes(self.uc_sub.mem_read(0x042d0000, 0x350000)), 0x350000)

    def _handle_stub(self, addr: int, get_x, set_x, get_s, get_sp, read_mem, write_mem, log):
        beh = self.behavior

        if addr == ADDR_CXA_GUARD_ACQ:
            g = get_x(0)
            log.append(("guard_acq", g))
            b = read_mem(g, 1)[0]
            set_x(0, 0 if (b & 1) else beh.get("guard_acq_ret", 1))
            return

        if addr == ADDR_CXA_GUARD_REL:
            g = get_x(0)
            log.append(("guard_rel", g))
            write_mem(g, bytes([read_mem(g, 1)[0] | 1]))
            return

        if addr == STUB_UBO_V38:
            log.append(("ubo_v38", get_x(0), get_x(1)))
            return

        if addr == STUB_DLG_DIRECT:
            log.append(("dlg_direct", get_x(0)))
            set_x(0, beh.get("dlg_ret", 0x1234))
            return

        if addr == STUB_DLG_VIRT:
            log.append(("dlg_virt", get_x(0)))
            set_x(0, beh.get("dlg_ret", 0x5678))
            return

        if addr == STUB_2155_RTTI:
            log.append(("2155_rtti", get_x(0), get_x(1)))
            set_x(0, beh.get("2155_rtti_ret", 1))
            return

        if addr == ADDR_02154C20:
            log.append(("02154c20", get_x(0)))
            set_x(0, 0xABCD)
            return

        if addr == ADDR_015397C0:
            log.append(("015397c0", get_x(0)))
            if "015397c0_mutate" in beh:
                va, b = beh["015397c0_mutate"]
                write_mem(va, bytes([b]))
            return

        if addr == ADDR_01545C00:
            log.append(("01545c00", get_x(0)))
            if "01545c00_mutate" in beh:
                va, b = beh["01545c00_mutate"]
                write_mem(va, bytes([b]))
            return

        if addr == ADDR_01690E50:
            log.append(("01690e50", get_x(0)))
            set_x(0, beh.get("01690e50_ret", 0x06401110))
            return

        if addr == ADDR_01690410:
            log.append(("01690410", get_x(0), get_x(1)))
            return

        if addr == ADDR_01FFBC90:
            log.append(("01ffbc90", get_x(0) & 0xFFFFFFFF))
            set_x(0, beh.get("01ffbc90_ret", 1))
            return

        if addr == ADDR_01528E60:
            log.append(("01528e60", get_x(0)))
            return

        if addr == ADDR_026500D0:
            sp_arg = get_x(1)
            snap = read_mem(sp_arg, 0x29)
            # Bytes 0x19..0x1f are uninitialized C++ struct padding after strb wzr, [sp, #0x18]
            log.append(("026500d0", get_x(0), snap[:0x19], snap[0x20:0x29]))
            return

        if addr == ADDR_01FEF380:
            log.append(("01fef380",))
            set_x(0, beh.get("01fef380_ret", HEAP_BASE + 0x2000))
            return

        if addr == ADDR_018815B0:
            log.append(("018815b0", get_x(0) & 0xFFFFFFFF))
            set_x(0, beh.get("018815b0_ret", 1))
            return

        if addr == ADDR_01A0EB70:
            pos_va = get_x(1)
            pos_bytes = read_mem(pos_va, 12)
            s_args = tuple(get_s(i) for i in range(5))
            log.append(("01a0eb70", get_x(0), pos_bytes, s_args))
            return

        if addr == ADDR_0152C330:
            up_va = get_x(1)
            up_bytes = read_mem(up_va, 16)
            log.append(("0152c330", get_x(0), up_bytes, get_x(2) & 0xFFFFFFFF, get_x(3) & 0xFFFFFFFF))
            return

        if addr in (ADDR_01618B30, ADDR_0161A080, ADDR_0161A3B0):
            log.append((f"{addr:08x}", get_x(0)))
            return

        if addr == ADDR_01BC8790:
            log.append(("01bc8790", get_x(0)))
            set_x(0, beh.get("01bc8790_ret", 1))
            return

        if addr == ADDR_0159A500:
            log.append(("0159a500", get_x(0)))
            return

        if addr in (STUB_SPWN_F8, STUB_SPWN_100, STUB_SPWN_1B8):
            log.append((f"spwn_{addr - STUB_BASE:x}", get_x(0)))
            if addr == STUB_SPWN_F8 and "spwn_f8_set_554" in beh:
                write_mem(get_x(0) + 0x554, struct.pack("<I", beh["spwn_f8_set_554"] & 0xFFFFFFFF))
            return

        if addr in (STUB_SPWN_108, STUB_SPWN_110):
            log.append((f"spwn_{addr - STUB_BASE:x}", get_x(0), get_x(1) & 0xFFFFFFFF))
            return

        if addr == ADDR_01F58D00:
            log.append(("01f58d00", get_x(0)))
            set_x(0, beh.get("01f58d00_ret", 1))
            return

        if addr == ADDR_01065040:
            item_bytes = read_mem(get_x(1), 8)
            log.append(("01065040", item_bytes, get_x(2) & 0xFF, get_x(3) & 0xFFFFFFFF))
            # Write deterministic 16-byte payload into out [x0]
            write_mem(get_x(0), struct.pack("<QQ", 0xCAFEBABE11223344, 0x5566778899AABBCC))
            return

        if addr == ADDR_01065160:
            tmp_bytes = read_mem(get_x(1), 16)
            log.append(("01065160", get_x(0), tmp_bytes))
            return

        if addr == ADDR_0106A370:
            tmp_bytes = read_mem(get_x(1), 16)
            stk0 = struct.unpack("<Q", read_mem(get_sp(), 8))[0]
            args = (
                get_x(0), tmp_bytes, get_x(2),
                get_x(3) & 0xFFFFFFFF, get_x(4) & 0xFFFFFFFF,
                get_x(5) & 0xFFFFFFFF, get_x(6) & 0xFFFFFFFF, get_x(7) & 0xFFFFFFFF,
                stk0,
            )
            log.append(("0106a370", args))
            rets = beh.get("0106a370_rets")
            if rets is not None:
                idx = sum(1 for e in log if e[0] == "0106a370") - 1
                set_x(0, rets[idx % len(rets)])
            else:
                set_x(0, beh.get("0106a370_ret", 1))
            return

        if addr == ADDR_0320E5C0:
            log.append(("0320e5c0", get_x(0) & 0xFFFFFFFF))
            set_x(0, beh.get("0320e5c0_ret", HEAP_BASE + 0x3000))
            return

        if addr == STUB_THR_PRIO:
            log.append(("thr_prio", get_x(0)))
            set_x(0, beh.get("thr_prio_ret", 0x10) & 0xFFFFFFFF)
            return

        if addr in (ADDR_017D1E80, ADDR_01C61C40):
            log.append((f"{addr:08x}", get_x(0)))
            return

        if addr == ADDR_01C64F90:
            log.append(("01c64f90", get_x(0), get_x(1) & 0xFFFFFFFF))
            return

        if addr == STUB_MDL_GET_1D0:
            sub, hi = get_x(0), get_x(1) & 0xFFFFFFFF
            log.append(("mdl_get", sub, hi))
            m = beh.get("mdl_get_map", {})
            set_x(0, m.get((sub, hi), beh.get("mdl_get_default", 0)))
            return

        if addr == STUB_MDL_SET_1C8:
            sub, hi, val = get_x(0), get_x(1) & 0xFFFFFFFF, get_x(2) & 0xFFFFFFFF
            log.append(("mdl_set", sub, hi, val))
            return

        if addr == STUB_COMP_RTTI:
            comp, ti = get_x(0), get_x(1)
            log.append(("comp_rtti", comp, ti))
            m = beh.get("comp_rtti_map", {})
            set_x(0, m.get(comp, 0))
            return

        raise RuntimeError(f"Unhandled stub {addr:#x}")

    def _uc_hook(self, uc, address, size, user_data):
        xregs = [
            UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
            UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
        ]
        qregs = [UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2, UC_ARM64_REG_Q3, UC_ARM64_REG_Q4]
        self._handle_stub(
            address,
            lambda i: uc.reg_read(xregs[i]),
            lambda i, v: uc.reg_write(xregs[i], v & 0xFFFFFFFFFFFFFFFF),
            lambda i: uc.reg_read(qregs[i]) & 0xFFFFFFFF,
            lambda: uc.reg_read(UC_ARM64_REG_SP),
            lambda va, n: bytes(uc.mem_read(va, n)),
            lambda va, d: uc.mem_write(va, d),
            self.uc_log,
        )

    def _uc_sub_hook(self, uc, address, size, user_data):
        xregs = [
            UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
            UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
        ]
        qregs = [UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2, UC_ARM64_REG_Q3, UC_ARM64_REG_Q4]
        self._handle_stub(
            address,
            lambda i: uc.reg_read(xregs[i]),
            lambda i, v: uc.reg_write(xregs[i], v & 0xFFFFFFFFFFFFFFFF),
            lambda i: uc.reg_read(qregs[i]) & 0xFFFFFFFF,
            lambda: uc.reg_read(UC_ARM64_REG_SP),
            lambda va, n: bytes(uc.mem_read(va, n)),
            lambda va, d: uc.mem_write(va, d),
            self.c_log,
        )

    def _c_hook(self, cpu_ptr, addr):
        c = cpu_ptr.contents
        if addr not in self.stub_addrs:
            self._run_real_arm64_for_c(c, addr)
            return

        def get_x(i):
            return int(c.x[i])

        def set_x(i, v):
            c.x[i] = v & 0xFFFFFFFFFFFFFFFF

        def get_s(i):
            return struct.unpack("<I", bytes(c.v[i].b[:4]))[0]

        def get_sp():
            return int(c.sp)

        def read_mem(va, n):
            return ctypes.string_at(self.c_arena_ptr + va, n)

        def write_mem(va, data):
            ctypes.memmove(self.c_arena_ptr + va, data, len(data))

        self._handle_stub(addr, get_x, set_x, get_s, get_sp, read_mem, write_mem, self.c_log)

    def run_and_compare(
        self,
        guest_pc: int,
        c_fn_name: str,
        x_in=None,
        check_ret_x0=None,  # None, "u64", or "u32"
        check_heap=True,
        extra_mem_ranges=(),
        check_logs=True,
        label="",
    ):
        x_in = x_in or {}
        sp_init = STACK_BASE + STACK_SIZE - 0x400

        callee_x = {
            UC_ARM64_REG_X19: 0x1919191919191919,
            UC_ARM64_REG_X20: 0x2020202020202020,
            UC_ARM64_REG_X21: 0x2121212121212121,
            UC_ARM64_REG_X22: 0x2222222222222222,
            UC_ARM64_REG_X23: 0x2323232323232323,
            UC_ARM64_REG_X24: 0x2424242424242424,
            UC_ARM64_REG_X25: 0x2525252525252525,
            UC_ARM64_REG_X26: 0x2626262626262626,
            UC_ARM64_REG_X27: 0x2727272727272727,
            UC_ARM64_REG_X28: 0x2828282828282828,
            UC_ARM64_REG_X29: 0x2929292929292929,
            UC_ARM64_REG_X30: RET_LR,
        }
        callee_q = {
            UC_ARM64_REG_Q8:  0x0808080808080808_1818181818181818,
            UC_ARM64_REG_Q9:  0x0909090909090909_1919191919191919,
            UC_ARM64_REG_Q10: 0x0a0a0a0a0a0a0a0a_1a1a1a1a1a1a1a1a,
            UC_ARM64_REG_Q11: 0x0b0b0b0b0b0b0b0b_1b1b1b1b1b1b1b1b,
            UC_ARM64_REG_Q12: 0x0c0c0c0c0c0c0c0c_1c1c1c1c1c1c1c1c,
            UC_ARM64_REG_Q13: 0x0d0d0d0d0d0d0d0d_1d1d1d1d1d1d1d1d,
            UC_ARM64_REG_Q14: 0x0e0e0e0e0e0e0e0e_1e1e1e1e1e1e1e1e,
            UC_ARM64_REG_Q15: 0x0f0f0f0f0f0f0f0f_1f1f1f1f1f1f1f1f,
        }

        xreg_map = [
            UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
            UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
        ]
        self.uc.reg_write(UC_ARM64_REG_SP, sp_init)
        for i in range(8):
            self.uc.reg_write(xreg_map[i], x_in.get(i, 0) & 0xFFFFFFFFFFFFFFFF)
        for r, v in callee_x.items():
            self.uc.reg_write(r, v)
        for r, v in callee_q.items():
            self.uc.reg_write(r, v)

        cpu = Cpu()
        cpu.sp = sp_init
        cpu.pc = guest_pc
        cpu.mem = self.c_arena_ptr
        for i in range(8):
            cpu.x[i] = x_in.get(i, 0) & 0xFFFFFFFFFFFFFFFF
        for idx, v in enumerate(callee_x.values(), start=19):
            cpu.x[idx] = v
        for idx, v in enumerate(callee_q.values(), start=8):
            qb = q_to_bytes(v)
            for k in range(16):
                cpu.v[idx].b[k] = qb[k]

        self.uc_log.clear()
        self.c_log.clear()

        self.uc.emu_start(guest_pc, RET_LR, timeout=5_000_000)
        getattr(self.lib, c_fn_name)(ctypes.byref(cpu))

        if check_ret_x0 == "u64":
            ux0 = self.uc.reg_read(UC_ARM64_REG_X0)
            cx0 = int(cpu.x[0])
            assert ux0 == cx0, f"[{label}] x0 mismatch: uc={ux0:#x} vs c={cx0:#x}"
        elif check_ret_x0 == "u32":
            uw0 = self.uc.reg_read(UC_ARM64_REG_X0) & 0xFFFFFFFF
            cw0 = int(cpu.x[0]) & 0xFFFFFFFF
            assert uw0 == cw0, f"[{label}] w0 mismatch: uc={uw0:#x} vs c={cw0:#x}"

        # Callee-saved register preservation on C side
        assert int(cpu.sp) == sp_init, f"[{label}] sp clobbered: {int(cpu.sp):#x} != {sp_init:#x}"
        for idx, v in enumerate(callee_x.values(), start=19):
            assert int(cpu.x[idx]) == v, f"[{label}] x{idx} clobbered"
        for idx, v in enumerate(callee_q.values(), start=8):
            got = bytes_to_q(bytes(cpu.v[idx].b))
            assert got == v, f"[{label}] q{idx} clobbered"

        if check_logs:
            assert self.uc_log == self.c_log, (
                f"[{label}] external call log mismatch:\n  uc={self.uc_log}\n  c ={self.c_log}"
            )

        if check_heap:
            uc_h = self.read_uc(HEAP_BASE, HEAP_SIZE)
            c_h = self.read_c(HEAP_BASE, HEAP_SIZE)
            if uc_h != c_h:
                for off in range(HEAP_SIZE):
                    if uc_h[off] != c_h[off]:
                        raise AssertionError(
                            f"[{label}] HEAP diff at {HEAP_BASE + off:#x}: "
                            f"uc={uc_h[off]:#x} vs c={c_h[off]:#x}"
                        )

        for va, sz in extra_mem_ranges:
            um = self.read_uc(va, sz)
            cm = self.read_c(va, sz)
            if um != cm:
                for off in range(sz):
                    if um[off] != cm[off]:
                        raise AssertionError(
                            f"[{label}] MEM diff at {va + off:#x}: "
                            f"uc={um[off]:#x} vs c={cm[off]:#x}"
                        )


# ============================================================================
# Individual test suites (15 functions)
# ============================================================================

def test_02ad7880(r: DualRunner) -> int:
    rng = random.Random(0x2AD7880)
    n = 0
    for i in range(40):
        r.clear_heap()
        obj = HEAP_BASE + 0x1000
        p110 = HEAP_BASE + 0x2000
        mat_base = HEAP_BASE + 0x10000
        src = HEAP_BASE + 0x3000

        idx = rng.choice([-4, -1, 0, 1, 2, 7, 15, rng.randint(-10, 30)])
        init_flags = rng.randint(0, 255)
        r.w8(obj + 0x2e0, init_flags)
        r.w64(obj + 0x110, p110)
        r.w64(p110 + 0x20, mat_base)

        # Fill destination region with non-zero sentinel bytes to verify 4th col zeroing
        dst_va = mat_base + (idx << 6)
        r.write_both(dst_va, bytes([0xAA] * 64))

        # Test overlap on last 4 iterations
        if i >= 36:
            src = dst_va + (i - 36) * 4

        raw = bytes(rng.getrandbits(8) for _ in range(48))
        r.write_both(src, raw)

        r.run_and_compare(
            ADDR_02AD7880, "hle_game_02ad7880",
            x_in={0: obj, 1: src, 2: idx & 0xFFFFFFFF},
            label=f"02ad7880[{i}]",
        )
        n += 1
    return n


def test_014de220(r: DualRunner) -> int:
    rng = random.Random(0x14DE220)
    n = 0
    cases = [
        # (min_x, min_z, max_x, max_z, set_bits)
        (0, 0, 0, 0, []),
        (0, 0, 0, 0, [(0, 0)]),
        (0, 0, 5, 5, [(5, 5)]),
        (10, 20, 15, 25, [(13, 22)]),
        (10, 20, 15, 25, [(9, 20), (16, 20), (10, 26)]),
        (-5, -3, 3, 3, [(0, 0)]),
        (-5, -3, -1, -1, [(0, 0)]),
        (0x11c, 0xfc, 0x125, 0x105, [(0x11f, 0xff)]),
        (0x11c, 0xfc, 0x125, 0x105, [(0x11e, 0xfe)]),
        (0x120, 0, 0x125, 5, [(0x11f, 0)]),
        (0, 0x100, 5, 0x105, [(0, 0xff)]),
        (5, 5, 3, 7, [(5, 5)]),       # min_x > max_x!
        (5, 5, 3, 7, [(5, 7)]),       # min_x > max_x hit on last row!
        (5, 5, 3, 7, [(4, 6)]),       # min_x > max_x miss!
        (10, 10, 12, 9, [(10, 10)]),  # max_z == min_z - 1 -> empty!
    ]
    for _ in range(25):
        x0 = rng.randint(-4, 0x124)
        z0 = rng.randint(-4, 0x104)
        x1 = x0 + rng.randint(-2, 12)
        z1 = z0 + rng.randint(0, 12)
        bits = []
        if rng.random() < 0.6:
            lo_x, hi_x = max(0, x0), min(0x11f, x1)
            lo_z, hi_z = max(0, z0), min(0xff, z1)
            if lo_x <= hi_x and lo_z <= hi_z:
                bits.append((rng.randint(lo_x, hi_x), rng.randint(lo_z, hi_z)))
        cases.append((x0, z0, x1, z1, bits))

    for i, (min_x, min_z, max_x, max_z, set_bits) in enumerate(cases):
        r.clear_heap()
        obj = HEAP_BASE + 0x1000
        rect = HEAP_BASE + 0x20000
        r.w32(rect + 0x10, min_x & 0xFFFFFFFF)
        r.w32(rect + 0x14, min_z & 0xFFFFFFFF)
        r.w32(rect + 0x20, max_x & 0xFFFFFFFF)
        r.w32(rect + 0x24, max_z & 0xFFFFFFFF)
        for bx, bz in set_bits:
            if 0 <= bx <= 0x11f and 0 <= bz <= 0xff:
                bit = bz * 0x120 + bx
                if (bit >> 13) <= 8:
                    wva = obj + 8 + ((bit >> 5) << 2)
                    cur = struct.unpack("<I", r.read_uc(wva, 4))[0]
                    r.w32(wva, cur | (1 << (bit & 31)))

        r.run_and_compare(
            ADDR_014DE220, "hle_game_014de220",
            x_in={0: obj, 1: rect},
            check_ret_x0="u32",
            label=f"014de220[{i}]",
        )
        n += 1
    return n


def test_029dab90(r: DualRunner) -> int:
    rng = random.Random(0x29DAB90)
    n = 0
    for i in range(35):
        r.clear_heap()
        self_va = HEAP_BASE + 0x1000
        vtbl = HEAP_BASE + 0x1400
        p8 = HEAP_BASE + 0x1800
        arr = HEAP_BASE + 0x2000
        base_dst = HEAP_BASE + 0x10000
        src = HEAP_BASE + 0x30000

        r.w64(self_va, vtbl)
        r.w64(vtbl + 0x38, STUB_UBO_V38)
        r.w64(self_va + 8, p8)
        r.w64(p8, arr)

        var_idx = rng.randint(0, 7)
        foff = rng.choice([0, 4, 16, 64, 0x120])
        r.w16(arr + var_idx * 12 + 4, foff)

        elem_off = rng.choice([0, 1, 2, 4])
        if i == 0:
            rows, row_bytes = 0, 16
        elif i == 1:
            rows, row_bytes = -3, 16
        elif i == 2:
            rows, row_bytes = 4, 0
        elif i == 3:
            rows, row_bytes = 4, 3  # < 4 bytes -> nwords == 0
        elif i == 4:
            rows, row_bytes = 1, 4
        elif i == 5:
            rows, row_bytes = 3, 28   # 7 words (< 8)
        elif i == 6:
            rows, row_bytes = 2, 32   # exact 8 words
        elif i == 7:
            rows, row_bytes = 4, 44   # 11 words (8 + 3)
        elif i == 8:
            rows, row_bytes = 5, 64   # 16 words (2*8)
        elif i == 9:
            # Test overlapping forward copy
            rows, row_bytes = 2, 48
            foff = 16
            elem_off = 0
            r.w16(arr + var_idx * 12 + 4, foff)
            src = base_dst + 4
        else:
            rows = rng.randint(1, 8)
            row_bytes = rng.randint(1, 25) * 4 + rng.choice([0, 1, 2, 3])

        r.write_both(src, bytes(rng.getrandbits(8) for _ in range(max(rows, 1) * max(row_bytes, 4) + 64)))
        r.run_and_compare(
            ADDR_029DAB90, "hle_game_029dab90",
            x_in={
                0: self_va,
                1: base_dst,
                2: var_idx & 0xFFFFFFFF,
                3: src,
                4: elem_off & 0xFFFFFFFF,
                5: rows & 0xFFFFFFFF,
                6: row_bytes,
            },
            label=f"029dab90[{i}]",
        )
        n += 1
    return n


def test_0100a730(r: DualRunner) -> int:
    n = 0
    cases = [
        # (obj, fn, adj, desc)
        (0, STUB_DLG_DIRECT, 0, "null_obj"),
        (HEAP_BASE + 0x2000, 0, 0, "null_fn_nonvirt"),
        (HEAP_BASE + 0x2000, STUB_DLG_DIRECT, 0, "direct_adj0"),
        (HEAP_BASE + 0x2000, STUB_DLG_DIRECT, 0x20 << 1, "direct_pos_adj"),
        (HEAP_BASE + 0x2000, STUB_DLG_DIRECT, (-0x10 << 1) & 0xFFFFFFFFFFFFFFFF, "direct_neg_adj"),
        (HEAP_BASE + 0x2000, 0x18, 1, "virt_off18_adj0"),
        (HEAP_BASE + 0x2000, 0x0, 1, "virt_off0_adj0"),
        (HEAP_BASE + 0x2000, 0x28, (0x10 << 1) | 1, "virt_pos_adj"),
    ]
    for i, (obj, fn, adj, desc) in enumerate(cases):
        r.clear_heap()
        del_va = HEAP_BASE + 0x1000
        r.w64(del_va + 8, obj)
        r.w64(del_va + 0x10, fn)
        r.w64(del_va + 0x18, adj)
        if obj != 0 and (adj & 1):
            signed_adj = (adj - (1 << 64)) if (adj & (1 << 63)) else adj
            this_ptr = obj + (signed_adj >> 1)
            vtbl = HEAP_BASE + 0x4000
            r.w64(this_ptr, vtbl)
            r.w64(vtbl + fn, STUB_DLG_VIRT)
        r.behavior = {"dlg_ret": 0x9000 + i}
        r.run_and_compare(
            ADDR_0100A730, "hle_game_0100a730",
            x_in={0: del_va},
            check_ret_x0="u64" if (obj != 0 and ((adj & 1) or fn != 0)) else None,
            label=f"0100a730[{desc}]",
        )
        n += 1
    return n


def test_01001bf0(r: DualRunner) -> int:
    rng = random.Random(0x1001BF0)
    n = 0
    strings = [
        b"", b"a", b"ab", b"abc", b"abcd", b"abcde", b"abcdef", b"abcdefg", b"abcdefgh",
        b"Player", b"FieldGroundManager", b"sead::SafeString",
        bytes(range(1, 33)), bytes(range(1, 65)), bytes([0xFF, 0x80, 0x7F, 0x01, 0xFE]),
    ]
    for _ in range(30):
        L = rng.randint(0, 80)
        strings.append(bytes(rng.randint(1, 255) for _ in range(L)))
    for i, s in enumerate(strings):
        r.clear_heap()
        sva = HEAP_BASE + 0x1000 + (i % 7)  # test unaligned addresses too!
        r.write_both(sva, s + b"\x00")
        seed = rng.getrandbits(32) if i > 0 else 0
        r.run_and_compare(
            ADDR_01001BF0, "hle_game_01001bf0",
            x_in={0: sva, 1: seed},
            check_ret_x0="u32",
            label=f"01001bf0[{i}_len{len(s)}]",
        )
        n += 1
    return n


def test_02155650(r: DualRunner) -> int:
    n = 0
    guard_va = struct.unpack("<Q", r.read_uc(0x042db760, 8))[0]
    ti_va = struct.unpack("<Q", r.read_uc(0x042db768, 8))[0]

    cases = [
        # (guard_init, guard_acq_ret, obj_null, rtti_ret, a8_val, b164_val)
        (1, 0, True,  1, 5, 1),
        (1, 0, False, 0, 5, 1),
        (1, 0, False, 1, 2, 1),  # < 3 -> fail 0x0267e260
        (1, 0, False, 1, 8, 1),  # >= 8 -> fail 0x0267e260
        (1, 0, False, 1, 3, 0),  # 0x164 == 0 -> skip tail
        (1, 0, False, 1, 3, 1),  # full hit (3)
        (1, 0, False, 1, 7, 1),  # full hit (7)
        (0, 1, False, 1, 5, 1),  # uninit guard -> acquire=1 -> init + release
        (0, 0, False, 1, 5, 1),  # uninit guard -> acquire=0 -> no init
        (0, 1, True,  1, 5, 1),  # uninit guard + null obj
    ]
    for i, (g_init, g_acq, obj_null, rtti_ret, a8, b164) in enumerate(cases):
        r.clear_heap()
        r.w8(guard_va, g_init)
        r.w64(ti_va, 0)
        obj = 0 if obj_null else (HEAP_BASE + 0x2000)
        if not obj_null:
            vtbl = HEAP_BASE + 0x2400
            r.w64(obj, vtbl)
            r.w64(vtbl, STUB_2155_RTTI)
            r.w32(obj + 0xa8, a8)
            r.w8(obj + 0x164, b164)
        r.behavior = {"guard_acq_ret": g_acq, "2155_rtti_ret": rtti_ret}
        r.run_and_compare(
            ADDR_02155650, "hle_game_02155650",
            x_in={0: HEAP_BASE + 0x100, 1: obj},
            extra_mem_ranges=[(guard_va, 8), (ti_va, 8)],
            label=f"02155650[{i}]",
        )
        n += 1
    return n


def test_015652a0(r: DualRunner) -> int:
    n = 0
    fmgr_slot = struct.unpack("<Q", r.read_uc(0x042d0780, 8))[0]
    cases = [
        # (u8, u130, obj_null, cnt2, elem2_specs, ffbc_ret, s3_flag, s3_elems)
        (0, 0, False, 0, [], 0, 0, []),
        (1, 3, False, 2, [(0, 0, 0), (1, 0, 0)], 1, 1, [(0x15, 2), (0x15, 2)]),
        (1, 1, False, 3, [(1, 8, 5), (2, 8, 6), (1, 8, 4)], 1, 1, [(0x15, 2), (0x10, 2)]),
        (1, 2, True,  1, [(1, 8, 5)], 1, 1, [(0x15, 0), (0x15, 2)]),
        (0, 2, False, 2, [(-1, 8, 5), (5, 0, 5)], 1, 0, [(0x0, 0)]),
        (1, 1, False, 1, [(1, 8, 6)], 1, 1, []),
    ]
    for i, (u8, u130, obj_null, cnt2, e2s, ffbc_ret, s3_fl, s3_es) in enumerate(cases):
        r.clear_heap()
        self_va = HEAP_BASE + 0x1000
        fmgr = HEAP_BASE + 0x10000
        fobj = 0 if obj_null else (HEAP_BASE + 0x11000)
        f100 = HEAP_BASE + 0x12000
        r.w64(fmgr_slot, fmgr)
        r.w64(fmgr + 0xd0, fobj)
        r.w64(fmgr + 0x100, f100)

        r.w8(self_va + 0x1330 + 8, u8)
        r.w8(self_va + 0x1330 + 0x130, u130)

        # Step 2 array at self + 0x45b8
        r.w32(self_va + 0x45c0, cnt2)
        arr2 = HEAP_BASE + 0x14000
        r.w64(self_va + 0x45c8, arr2)
        for j, (w2c, b10, st) in enumerate(e2s):
            ev = arr2 + j * 0x30
            r.w32(ev + 0x2c, w2c & 0xFFFFFFFF)
            r.w16(ev + 0x10, b10)
            sub = HEAP_BASE + 0x20000 + j * 0x5000
            r.w64(ev + 0x20, sub)
            r.w32(sub + 0x4054, st)

        # Step 3 array at self + 0x45d0
        r.w8(self_va + 0x45d0 + 8, s3_fl)
        r.w32(self_va + 0x45d0 + 0x10, len(s3_es))
        arr3 = HEAP_BASE + 0x40000
        r.w64(self_va + 0x45d0 + 0x18, arr3)
        for j, (fl8, sub_b8) in enumerate(s3_es):
            el = HEAP_BASE + 0x41000 + j * 0x200
            sub = HEAP_BASE + 0x45000 + j * 0x40
            r.w64(arr3 + j * 8, el)
            r.w32(el + 8, fl8)
            r.w64(el + 0xb0, sub)
            r.w8(sub + 8, sub_b8)

        r.behavior = {"01ffbc90_ret": ffbc_ret, "01690e50_ret": HEAP_BASE + 0x50000}
        if i == 1:
            # Test 0x01545c00 mutating bit 1 of u+0x130!
            r.behavior["01545c00_mutate"] = (self_va + 0x1330 + 0x130, 0x0)

        r.run_and_compare(
            ADDR_015652A0, "hle_game_015652a0",
            x_in={0: self_va},
            label=f"015652a0[{i}]",
        )
        n += 1
    return n


def test_01619320(r: DualRunner) -> int:
    n = 0
    pos_va = struct.unpack("<Q", r.read_uc(0x042d2b50, 8))[0]
    mgr_slot = struct.unpack("<Q", r.read_uc(0x042d1ba8, 8))[0]

    cases = [
        # (bit7, b280, b281, ctr, pos, saved_pos, guard_init, entry_null, dirty_val)
        (1, 1, 1, 5,  (1.0, 2.0, 3.0), (1.0, 2.0, 3.0), 1, False, 0),
        (0, 1, 1, 0,  (1.0, 2.0, 3.0), (1.0, 2.0, 3.0), 1, False, 0),
        (0, 1, 0, 1,  (1.0, 2.0, 3.0), (1.0, 2.0, 3.0), 1, False, 1),
        (0, 0, 1, 0,  (1.0, 2.0, 3.0), (1.0, 2.0, 3.0), 1, False, 0),
        (0, 0, 0, -1, (1.0, 2.0, 3.0), (1.0, 2.0, 3.0), 1, False, 1),
        (0, 0, 0, -2147483648, (1.0, 2.0, 3.0), (1.0, 2.0, 3.0), 1, False, 0),
        (0, 0, 0, 0,  (1.5, 2.0, 3.0), (1.0, 2.0, 3.0), 1, False, 0),
        (0, 0, 0, 0,  (1.0, 2.5, 3.0), (1.0, 2.0, 3.0), 1, False, 0),
        (0, 0, 0, 0,  (1.0, 2.0, 3.5), (1.0, 2.0, 3.0), 1, False, 0),
        (0, 0, 0, 0,  (float("nan"), 2.0, 3.0), (float("nan"), 2.0, 3.0), 1, False, 0),
        (0, 0, 0, 0,  (-0.0, 0.0, 0.0), (0.0, -0.0, 0.0), 1, True, 0),
        (0, 0, 0, 0,  (0.0, 0.0, 0.0), (0.0, 0.0, 0.0), 0, True, 0),
        (0, 0, 0, 0,  (0.0, 0.0, 0.0), (0.0, 0.0, 0.0), 0, False, 1),
    ]
    for i, (bit7, b280, b281, ctr, pos, spos, g_init, ent_null, dirty) in enumerate(cases):
        r.clear_heap()
        self_va = HEAP_BASE + 0x10000
        actor = HEAP_BASE + 0x1000
        mgr = HEAP_BASE + 0x2000
        entry = 0 if ent_null else (HEAP_BASE + 0x3000)
        fef_obj = HEAP_BASE + 0x4000

        r.w64(self_va + 0x48, actor)
        r.w32(actor + 0x248, (bit7 << 7))
        r.w8(self_va + 0x280, b280)
        r.w8(self_va + 0x281, b281)
        r.w32(self_va + 0x16e58, ctr & 0xFFFFFFFF)
        r.w32(self_va + 0x16e18, 0x00000005 if bit7 else 0x00000002)

        r.wf32(pos_va + 0, pos[0])
        r.wf32(pos_va + 4, pos[1])
        r.wf32(pos_va + 8, pos[2])
        r.wf32(self_va + 0x16dfc, spos[0])
        r.wf32(self_va + 0x16e00, spos[1])
        r.wf32(self_va + 0x16e04, spos[2])

        r.w8(0x04509608, g_init)
        r.w32(0x045095d4, 1 if (ent_null and g_init == 1 and i == 10) else 0)
        r.w64(mgr_slot, mgr)
        r.w64(mgr + 0x1c0, entry)
        if not ent_null:
            r.w32(entry + 0x184, dirty)
        r.w32(fef_obj + 0x38, 0x42)

        r.behavior = {"01fef380_ret": fef_obj, "018815b0_ret": 1, "guard_acq_ret": 1}
        r.run_and_compare(
            ADDR_01619320, "hle_game_01619320",
            x_in={0: self_va},
            extra_mem_ranges=[(0x045095d4, 4), (0x04509608, 4)],
            label=f"01619320[{i}]",
        )
        n += 1
    return n


def test_01618720(r: DualRunner) -> int:
    rng = random.Random(0x1618720)
    n = 0
    cases = [
        ((10.0, 20.0, 30.0), (10.0, 20.0, 30.0), 3, 0),
        ((10.0, 20.0, 30.0), (10.0, 20.0, 30.0), 3, 1),
        ((12.5, 0.0, -7.25), (10.0, 0.0, -5.0), 4, 0),
        ((12.5, 0.0, -7.25), (10.0, 0.0, -5.0), 4, 1),
        ((-0.01, 5.0, -10.0), (0.0, 5.0, 0.0), -2, 0),
        ((0.0, -0.0, 0.0), (-0.0, 0.0, -0.0), 5, 1),
        ((float("nan"), 1.0, 2.0), (1.0, 1.0, 2.0), 2, 0),
    ]
    for _ in range(15):
        pos = (rng.uniform(-500.0, 500.0), rng.uniform(-50.0, 50.0), rng.uniform(-500.0, 500.0))
        spos = (rng.uniform(-500.0, 500.0), rng.uniform(-50.0, 50.0), rng.uniform(-500.0, 500.0))
        cases.append((pos, spos, rng.randint(-5, 10), rng.randint(0, 1)))

    for i, (pos, spos, scale, mode) in enumerate(cases):
        r.clear_heap()
        self_va = HEAP_BASE + 0x10000
        pos_va = HEAP_BASE + 0x1000
        r.wf32(pos_va + 0, pos[0])
        r.wf32(pos_va + 4, pos[1])
        r.wf32(pos_va + 8, pos[2])
        r.wf32(self_va + 0x16dfc, spos[0])
        r.wf32(self_va + 0x16e00, spos[1])
        r.wf32(self_va + 0x16e04, spos[2])
        r.w32(self_va + 0x16df8, scale & 0xFFFFFFFF)
        r.w8(self_va + 0x16e20, mode)

        r.run_and_compare(
            ADDR_01618720, "hle_game_01618720",
            x_in={0: self_va, 1: pos_va},
            label=f"01618720[{i}]",
        )
        n += 1
    return n


def test_01619280(r: DualRunner) -> int:
    n = 0
    pos_va = struct.unpack("<Q", r.read_uc(0x042d2b50, 8))[0]
    mgr_slot = struct.unpack("<Q", r.read_uc(0x042d1ba8, 8))[0]

    for i, (bit7, pos_changed, mode) in enumerate([
        (1, True,  0),
        (0, False, 0),
        (0, True,  0),
        (0, True,  1),
    ]):
        r.clear_heap()
        self_va = HEAP_BASE + 0x10000
        actor = HEAP_BASE + 0x1000
        mgr = HEAP_BASE + 0x2000
        entry = HEAP_BASE + 0x3000
        fef_obj = HEAP_BASE + 0x4000

        r.w64(self_va + 0x48, actor)
        r.w32(actor + 0x248, bit7 << 7)
        r.w32(self_va + 0x16e18, 0)
        r.w32(self_va + 0x16e58, 0)
        r.w32(self_va + 0x16df8, 3)
        r.w8(self_va + 0x16e20, mode)

        r.wf32(pos_va + 0, 25.0 if pos_changed else 10.0)
        r.wf32(pos_va + 4, 5.0)
        r.wf32(pos_va + 8, -15.0)
        r.wf32(self_va + 0x16dfc, 10.0)
        r.wf32(self_va + 0x16e00, 5.0)
        r.wf32(self_va + 0x16e04, -15.0)

        r.w8(0x04509608, 1)
        r.w64(mgr_slot, mgr)
        r.w64(mgr + 0x1c0, entry)
        r.w32(entry + 0x184, 0)
        r.w32(fef_obj + 0x38, 7)

        r.behavior = {"01fef380_ret": fef_obj, "018815b0_ret": 0}
        r.run_and_compare(
            ADDR_01619280, "hle_game_01619280",
            x_in={0: self_va},
            label=f"01619280[{i}]",
        )
        n += 1
    return n


def test_0159a250(r: DualRunner) -> int:
    rng = random.Random(0x159A250)
    n = 0
    for i in range(30):
        r.clear_heap()
        self_va = HEAP_BASE + 0x1000
        flags = 0 if i == 0 else (rng.randint(0, 255) | (4 if i > 2 else 0))
        a = rng.randint(0, 12)
        b = rng.randint(0, 12)
        r.w8(self_va + 0x559, flags)
        r.w8(self_va + 0x54a, a)
        r.w8(self_va + 0x54b, b)
        r.w32(self_va + 0x554, 0x1234)
        for slot in range(20):
            val = 1 if (i == 1 or rng.random() < 0.7) else 0
            r.w8(self_va + (slot << 5) + 0x291, val)

        r.run_and_compare(
            ADDR_0159A250, "hle_game_0159a250",
            x_in={0: self_va},
            label=f"0159a250[{i}]",
        )
        n += 1
    return n


def test_01599e10(r: DualRunner) -> int:
    n = 0
    g_slot = struct.unpack("<Q", r.read_uc(0x042d0df0, 8))[0]
    cases = [
        # (g_null, g_st, bc8790_ret, flags559, w554, w550, f8_set554)
        (True,  0, 1, 0x00, 5, 10, None),   # bit 1 clear -> early return
        (False, 1, 0, 0x02, 5, 10, None),   # g_st==1 (<2) -> flag=1, w554>0 -> skip 20x
        (False, 2, 1, 0x07, 0, 12, None),   # flag=1, bit0+bit1+bit2 set, w554<=0 -> 20x vcall + reset 554
        (False, 3, 1, 0x0a, 0, 12, None),   # bit3 set -> do NOT reset 554 after 20x vcall
        (False, 2, 0, 0x02, 3, 12, None),   # flag=0 -> calls 0x0159a500 + sets bit0
        (False, 2, 0, 0x06, -1, 8, None),   # flag=0 + 20x vcall + reset 554
        (False, 0, 1, 0x03, 5, 12, 0),      # vtable[+0xf8] sets 554 to 0 -> triggers 20x vcall!
    ]
    for i, (g_null, g_st, ret_fl, fl559, w554, w550, f8_set) in enumerate(cases):
        r.clear_heap()
        self_va = HEAP_BASE + 0x1000
        vtbl = HEAP_BASE + 0x2000
        r.w64(self_va, vtbl)
        r.w64(vtbl + 0xf8, STUB_SPWN_F8)
        r.w64(vtbl + 0x100, STUB_SPWN_100)
        r.w64(vtbl + 0x108, STUB_SPWN_108)
        r.w64(vtbl + 0x110, STUB_SPWN_110)
        r.w64(vtbl + 0x1b8, STUB_SPWN_1B8)

        if g_null:
            r.w64(g_slot, 0)
        else:
            g = HEAP_BASE + 0x3000
            gp = HEAP_BASE + 0x3400
            r.w64(g_slot, g)
            r.w64(g, gp)
            r.w8(gp + 0x476, g_st)

        r.w8(self_va + 0x559, fl559)
        r.w8(self_va + 0x54a, 4)
        r.w8(self_va + 0x54b, 4)
        r.w32(self_va + 0x550, w550)
        r.w32(self_va + 0x554, w554 & 0xFFFFFFFF)
        for s in range(20):
            r.w8(self_va + (s << 5) + 0x291, 1 if s != 3 else 0)

        beh = {"01bc8790_ret": ret_fl}
        if f8_set is not None:
            beh["spwn_f8_set_554"] = f8_set
        r.behavior = beh

        r.run_and_compare(
            ADDR_01599E10, "hle_game_01599e10",
            x_in={0: self_va},
            label=f"01599e10[{i}]",
        )
        n += 1
    return n


def test_017f4180(r: DualRunner) -> int:
    n = 0
    cases = [
        # (b_ec, w1_skip, f58d00_ret, mode_e8, b54, a370_ret)
        (0, 0, 1, 0, 0, 1),
        (1, 1, 1, 0, 0, 1),
        (1, 0, 1, 0, 0, 0),
        (1, 0, 1, 0, 1, 1),
        (1, 0, 0, 0, 0, 2),
        (1, 0, 0, 0, 1, 3),
        (1, 0, 1, 1, 0, 0),
        (1, 0, 1, 1, 1, 1),
        (1, 0, 0, 1, 0, 2),
        (1, 0, 1, 1, 1, 3),
        (1, 0, 0, 1, 1, 4),
    ]
    for i, (ec, skip, f58_ret, mode, b54, a370_ret) in enumerate(cases):
        r.clear_heap()
        obj = HEAP_BASE + 0x1000
        r.w8(obj + 0xec, ec)
        r.w8(obj + 0xed, 0x5a)
        r.w16(obj + 0xee, 0xffff)
        r.w32(obj + 0xe8, mode)
        r.w8(obj + 0x54, b54)
        r.w32(obj + 0x1d0, 0x12345678)
        r.w64(obj + 0xcc, 0x1122334455667788)
        r.w64(obj + 0xd4, 0xAABBCCDDEEFF0011)

        r.behavior = {"01f58d00_ret": f58_ret, "0106a370_ret": a370_ret}
        r.run_and_compare(
            ADDR_017F4180, "hle_game_017f4180",
            x_in={0: obj, 1: skip},
            label=f"017f4180[{i}]",
        )
        n += 1
    return n


def test_0103fe00(r: DualRunner) -> int:
    n = 0
    mgr_slot = struct.unpack("<Q", r.read_uc(0x042d0de0, 8))[0]
    thr_slot = struct.unpack("<Q", r.read_uc(0x042d1f90, 8))[0]

    cases = [
        # (mgr_null, handle, actor_ok, dead_bit, st270, prio, m5d0, a150, a248, fl)
        (True,  0x00100001, True,  0, 1,          0x10, 0, 1, 0x10, 1),
        (False, 0x00000000, False, 0, 1,          0x10, 0, 0, 0x00, 0),
        (False, 0x00500007, True,  0, 1,          0x10, 0, 1, 0x10, 1),
        (False, 0x00500007, True,  1, 1,          0x10, 0, 1, 0x10, 0),  # dead bit set -> actor=0
        (False, 0x00500007, False, 0, 1,          0x10, 0, 1, 0x10, 0),  # handle mismatch -> actor=0
        (False, 0x00500007, True,  0, 0xffffffff, 0x11, 1, 0, 0x00, 0),  # prio>=0x11, m5d0=1 (bit1 in 0x1a) -> ok=1
        (False, 0x00500007, True,  0, 0xffffffff, 0x11, 2, 1, 0x10, 0),  # m5d0=2 (bit2 not in 0x1a) -> ok=0
        (False, 0x00500007, True,  0, 0xffffffff, 0x11, 3, 1, 0x10, 0),  # m5d0=3 (in 0x1a) -> ok=1
        (False, 0x00500007, True,  0, 0xffffffff, 0x11, 4, 1, 0x10, 0),  # m5d0=4 (in 0x1a) -> ok=1
        (False, 0x00500007, True,  0, 0xffffffff, 0x11, 5, 1, 0x10, 0),  # m5d0=5 (>4) -> ok=0
        (False, 0x00500007, True,  0, 2,          0x10, 1, 1, 0x10, 0),  # st270==2 -> ok=0
    ]
    for i, (mgr_null, hdl, a_ok, dead, st270, prio, m5d0, a150, a248, fl) in enumerate(cases):
        r.clear_heap()
        out_ref = HEAP_BASE + 0x1000
        hdl_va = HEAP_BASE + 0x1100
        r.w32(hdl_va, hdl)

        thr_info = HEAP_BASE + 0x2000
        thr_obj = HEAP_BASE + 0x3000
        thr_vtbl = HEAP_BASE + 0x3400
        r.w64(thr_slot, thr_info)
        r.w32(thr_info + 0x68, 0x99)
        r.w64(thr_obj, thr_vtbl)
        r.w64(thr_vtbl + 0x60, STUB_THR_PRIO)

        if mgr_null:
            r.w64(mgr_slot, 0)
        else:
            mgr = HEAP_BASE + 0x4000
            amgr = HEAP_BASE + 0x5000
            tbl = HEAP_BASE + 0x6000
            actor = HEAP_BASE + 0x10000
            r.w64(mgr_slot, mgr)
            r.w64(mgr + 0x1c0, amgr)
            r.w32(mgr + 0x270, st270)
            r.w32(mgr + 0x5d0, m5d0)
            r.w64(amgr + 8, tbl)
            idx = (hdl >> 20) & 0xfff
            r.w64(tbl + idx * 8, actor)
            r.w32(actor + 0x230, hdl if a_ok else (hdl ^ 1))
            r.w32(actor + 0x248, a248 | (dead << 1))
            r.w32(actor + 0x150, a150)

        r.behavior = {"0320e5c0_ret": thr_obj, "thr_prio_ret": prio}
        r.run_and_compare(
            ADDR_0103FE00, "hle_game_0103fe00",
            x_in={0: out_ref, 1: hdl_va, 2: fl},
            label=f"0103fe00[{i}]",
        )
        n += 1
    return n


def test_01c64a00(r: DualRunner) -> int:
    n = 0
    mgr_slot = struct.unpack("<Q", r.read_uc(0x042d0de0, 8))[0]
    thr_slot = struct.unpack("<Q", r.read_uc(0x042d1f90, 8))[0]
    guard_va = struct.unpack("<Q", r.read_uc(0x042d1a48, 8))[0]
    ti_va = struct.unpack("<Q", r.read_uc(0x042d1a50, 8))[0]

    # Run 8 rich scenarios exercising every branch in 0x01c64a00:
    # - owner bit7 & 0x224==1 -> calls 0x01c64f90
    # - 5x 0x017f4180 (some active, some inactive)
    # - Block A (slots 0,1), Block B (slot 2 tbnz quirk + slot 3), Block C (slots 4,5 both true & else branches)
    # - Intrusive component list scan (guard init=0 & 1, multiple components, match & no-match)
    scenarios = [
        dict(bit7=1, b224=1, skip=0, aac=-2, aa4=-2, aec=1, get_def=0, guard=1, comp_hit=(1, 0, 1)),
        dict(bit7=0, b224=0, skip=0, aac=-2, aa4=-2, aec=0, get_def=0, guard=1, comp_hit=(1, 1, 1)),
        dict(bit7=0, b224=1, skip=0, aac=-2, aa4=-2, aec=1, get_def=1, guard=0, comp_hit=(0, 0, 1)),
        dict(bit7=0, b224=0, skip=0, aac=0,  aa4=-2, aec=1, get_def=1, guard=1, comp_hit=(1, 0, 0)),
        dict(bit7=0, b224=0, skip=0, aac=-2, aa4=5,  aec=0, get_def=1, guard=1, comp_hit=(1, 0, 1)),
        dict(bit7=0, b224=0, skip=1, aac=-2, aa4=-2, aec=1, get_def=0, guard=1, comp_hit=(1, 0, 1)),
    ]

    for i, sc in enumerate(scenarios):
        r.clear_heap()
        self_va = HEAP_BASE + 0x10000
        owner = HEAP_BASE + 0x1000
        r.w64(self_va + 0x48, owner)
        r.w32(owner + 0x248, (sc["bit7"] << 7) | (sc["skip"] << 1))
        r.w8(owner + 0x224, sc["b224"])
        r.w16(self_va + 0x4aac, sc["aac"] & 0xFFFF)
        r.w16(self_va + 0x4aa4, sc["aa4"] & 0xFFFF)
        r.w8(self_va + 0x4aec, sc["aec"])

        # Setup 5 part objects at +0x4a68..+0x4a88
        parts = []
        for k, off in enumerate((0x4a68, 0x4a70, 0x4a78, 0x4a80, 0x4a88)):
            p = HEAP_BASE + 0x2000 + k * 0x400
            parts.append(p)
            r.w64(self_va + off, p)
            r.w8(p + 0xec, 1)
            r.w8(p + 0xee, 1)
            r.w32(p + 0xe8, 1)
            r.w32(p + 0x10, k & 1)
            hdl = (0x00100001 + (k << 20))
            r.w32(p + ((k & 1) << 5) + 0x28, hdl)

        # Setup mdl at self + 0x8b8 with 6 slot entries (one invalid on scenario 5)
        mdl = self_va + 0x8b8
        mdl_p0 = HEAP_BASE + 0x5000
        mdl_arr = HEAP_BASE + 0x5200
        mdl_p30 = HEAP_BASE + 0x5400
        mdl_sub_ptr = HEAP_BASE + 0x5600
        mdl_sub = HEAP_BASE + 0x5800
        mdl_vtbl = HEAP_BASE + 0x5a00
        r.w64(mdl + 0, mdl_p0)
        r.w32(mdl + 0x28, 6)
        r.w64(mdl + 0x30, mdl_p30)
        r.w64(mdl_p0 + 0x38, mdl_arr)
        r.w64(mdl_arr + 0, mdl_sub_ptr)
        r.w64(mdl_sub_ptr, mdl_sub)
        r.w64(mdl_sub, mdl_vtbl)
        r.w64(mdl_vtbl + 0x1d0, STUB_MDL_GET_1D0)
        r.w64(mdl_vtbl + 0x1c8, STUB_MDL_SET_1C8)
        for slot in range(6):
            if i == 5 and slot == 1:
                entry = 0xFFFF0000
            elif i == 5 and slot == 4:
                entry = 0x0001FFFF
            else:
                entry = ((slot + 1) << 16) | 0  # lo16=0, hi16=slot+1
            r.w32(mdl_p30 + slot * 4, entry)

        # Setup ActorManager + 2 held actors with intrusive component lists
        mgr = HEAP_BASE + 0x6000
        amgr = HEAP_BASE + 0x6800
        tbl = HEAP_BASE + 0x7000
        thr_info = HEAP_BASE + 0x6400
        thr_obj = HEAP_BASE + 0x6500
        thr_vtbl = HEAP_BASE + 0x6600
        r.w64(mgr_slot, mgr)
        r.w64(mgr + 0x1c0, amgr)
        r.w32(mgr + 0x270, 1)
        r.w64(amgr + 8, tbl)
        r.w64(thr_slot, thr_info)
        r.w32(thr_info + 0x68, 1)
        r.w64(thr_obj, thr_vtbl)
        r.w64(thr_vtbl + 0x60, STUB_THR_PRIO)

        comp_vtbl = HEAP_BASE + 0x9000
        r.w64(comp_vtbl + 0x10, STUB_COMP_RTTI)
        rtti_map = {}

        for k in range(2):
            hdl = 0x00100001 + (k << 20)
            actor = HEAP_BASE + 0x20000 + k * 0x2000
            r.w64(tbl + ((hdl >> 20) & 0xfff) * 8, actor)
            r.w32(actor + 0x230, hdl)
            r.w32(actor + 0x248, 0)
            r.w32(actor + 0x150, 1)

            # Build 2-node intrusive list with link_off = 0x20
            link_off = 0x20
            r.w32(actor + 0xbc, link_off)
            head = actor + 0xa8
            c0 = actor + 0x400
            c1 = actor + 0x800
            r.w64(actor + 0xb0, c0 + link_off)       # head.next -> c0.node
            r.w64(c0 + link_off + 8, c1 + link_off)  # c0.node.next -> c1.node
            r.w64(c1 + link_off + 8, head)           # c1.node.next -> head
            r.w64(c0, comp_vtbl)
            r.w64(c1, comp_vtbl)
            rtti_map[c0] = 0
            rtti_map[c1] = sc["comp_hit"][0] if k == 0 else (1 if i == 2 else 0)
            r.w8(c1 + 0x33a, sc["comp_hit"][1])
            r.w8(c1 + 0x339, sc["comp_hit"][2])

        r.w8(guard_va, sc["guard"])
        r.w64(ti_va, 0)

        r.behavior = {
            "01f58d00_ret": 1,
            "0106a370_ret": 1,
            "0320e5c0_ret": thr_obj,
            "thr_prio_ret": 0x10,
            "mdl_get_default": sc["get_def"],
            "comp_rtti_map": rtti_map,
            "guard_acq_ret": 1,
        }
        r.run_and_compare(
            ADDR_01C64A00, "hle_game_01c64a00",
            x_in={0: self_va},
            extra_mem_ranges=[(guard_va, 8), (ti_va, 8)],
            label=f"01c64a00[{i}]",
        )
        n += 1
    return n


def main():
    tmp, lib = build_c_lib()
    try:
        main_img = load_main_image()
        runner = DualRunner(main_img, lib)

        suites = [
            ("0x02ad7880 mat34->44 transpose leaf",     test_02ad7880),
            ("0x014de220 UnitRect 2D bitset scan",      test_014de220),
            ("0x029dab90 agl::UniformBlock copy rows",  test_029dab90),
            ("0x0100a730 sead::Delegate::invoke",       test_0100a730),
            ("0x01001bf0 Murmur3_32 C string",          test_01001bf0),
            ("0x02155650 RTTI + state tail dispatch",   test_02155650),
            ("0x015652a0 FieldMgr::calcPhase1",         test_015652a0),
            ("0x01619320 FieldGridCull::checkDirty",    test_01619320),
            ("0x01618720 FieldGridCull::updateBounds",  test_01618720),
            ("0x01619280 FieldGridCull::calcPhase1",    test_01619280),
            ("0x0159a250 Spawner::checkSlotsLeaf",      test_0159a250),
            ("0x01599e10 Spawner::calcPhase1",          test_01599e10),
            ("0x017f4180 ActorPart::updateItemSlot",    test_017f4180),
            ("0x0103fe00 ActorHandle::lock",            test_0103fe00),
            ("0x01c64a00 PlayerItemEquip::calcPhase1",  test_01c64a00),
        ]

        total = 0
        for name, fn in suites:
            cnt = fn(runner)
            total += cnt
            print(f"  PASS  {name:42s} ({cnt:3d} cases, 0 ULP, 0 RAM diffs)")

        print(f"\nALL {len(suites)} SUITES PASSED ({total} total differential cases, 0 ULP, 0 RAM diffs)!")
    finally:
        tmp.cleanup()


if __name__ == "__main__":
    main()
