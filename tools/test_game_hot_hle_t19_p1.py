#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t19_p1.c (Wave 24 Tier-19 Phase-1 & Terrain/Param/Leaf HLEs):
    1.  0x0152b3e0: UnitPos::~UnitPos() (1-insn ret no-op)
    2.  0x0152b280: UnitPos::UnitPos(const Vec3f&)
    3.  0x01bc82d0: 5-insn state getter leaf
    4.  0x01da3fc0: 5-insn clamped enum copy leaf
    5.  0x0101cb70: Angle32::calcDirXZ
    6.  0x01dd28f0: ParamHolder::checkDerivedRuntimeTypeInfo (+ inlined 0x010582a0)
    7.  0x01e70ea0: GetGlobalParamHolder(id)
    8.  0x01e6fb50: GetDefaultGlobalParamHolder()
    9.  0x029a2a80: sead::CriticalSection::lock alias
   10.  0x029a2a90: sead::CriticalSection::unlock alias
   11.  0x011577a0: FieldGroundManager::getBaseHeightAndAttr
   12.  0x01157270: FieldGroundManager::getHeightAndAttr
   13.  0x017bccf0: calcGroundAndWaterHeight
   14.  0x01069670: StateMachineComponent::calcPhase1
   15.  0x01586800: Fish/ActorPhase1::calcPhase1 (+ inlined 0x01586910 & 0x01069670)
   16.  0x01bec1f0: Npc/PlayerBase::calcPhase1
   17.  0x01da93c0: PlayerBase::calcPhase1

Unicorn runs the REAL unstubbed ARM64 machine code from ACNH v1.0.0 `main` NSO
(including all inlined callees: 0x010582a0, 0x0105df70, 0x01037a50, 0x0118ba40,
0x01880740, 0x0156d800/0x01565070/0x0154f3b0/0x015680b0/0x0156b100/0x015681d0,
0x0118b570, 0x0118b5e0, 0x0171cfa0, 0x0171d560, 0x0171da80, 0x01186960/0x0118ef20/0x0118f070,
0x01186cb0/0x011636f0/0x01182cc0, 0x01fe8ab0, 0x010219e0, 0x0100a7c0, 0x01032490,
0x01586910, 0x02f068d0, 0x01bc7ee0, 0x01033dd0, 0x01be9760, 0x01c79240, 0x01e5a550,
0x01047130). Asserts 0 RAM diffs, 0 ULP float diffs, exact callee-saved register preservation,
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
    UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
    UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
    UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
    UC_ARM64_REG_SP, UC_ARM64_REG_CPACR_EL1,
    UC_ARM64_REG_Q0, UC_ARM64_REG_Q1,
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
ADDR_0152B3E0 = 0x0152b3e0
ADDR_0152B280 = 0x0152b280
ADDR_01BC82D0 = 0x01bc82d0
ADDR_01DA3FC0 = 0x01da3fc0
ADDR_0101CB70 = 0x0101cb70
ADDR_01DD28F0 = 0x01dd28f0
ADDR_01E70EA0 = 0x01e70ea0
ADDR_01E6FB50 = 0x01e6fb50
ADDR_029A2A80 = 0x029a2a80
ADDR_029A2A90 = 0x029a2a90
ADDR_011577A0 = 0x011577a0
ADDR_01157270 = 0x01157270
ADDR_017BCCF0 = 0x017bccf0
ADDR_01069670 = 0x01069670
ADDR_01586800 = 0x01586800
ADDR_01BEC1F0 = 0x01bec1f0
ADDR_01DA93C0 = 0x01da93c0
ADDR_01FEF6B0 = 0x01fef6b0
ADDR_01880740 = 0x01880740
ADDR_01157AB0 = 0x01157ab0
ADDR_011578A0 = 0x011578a0

# External callees stubbed symmetrically in Unicorn & C standalone harness
ADDR_CXA_GUARD_ACQ = 0x0320e3e0
ADDR_CXA_GUARD_REL = 0x0320e3f0
ADDR_CXA_ATEXIT    = 0x010001c0
ADDR_DEF_PH_CTOR   = 0x01dc98f0
ADDR_01172740      = 0x01172740
# W2.2 inner callees of 0x01157ab0 & 0x011578a0
ADDR_01880FF0      = 0x01880ff0
ADDR_01A9C290      = 0x01a9c290
ADDR_01AB2FC0      = 0x01ab2fc0
ADDR_01881760      = 0x01881760
ADDR_01881E50      = 0x01881e50
ADDR_01856270      = 0x01856270
ADDR_0116E6D0      = 0x0116e6d0
ADDR_01855FA0      = 0x01855fa0
ADDR_01880680      = 0x01880680
ADDR_0118ADF0      = 0x0118adf0
ADDR_01F58890      = 0x01f58890
ADDR_01A13760      = 0x01a13760
ADDR_01A14D00      = 0x01a14d00
ADDR_01F589E0      = 0x01f589e0
ADDR_01F58D00      = 0x01f58d00
ADDR_01A9CB60      = 0x01a9cb60
ADDR_01AAB360      = 0x01aab360
ADDR_01F58A90      = 0x01f58a90
ADDR_0116E610      = 0x0116e610
ADDR_01AA99F0      = 0x01aa99f0
ADDR_01AAFB60      = 0x01aafb60
ADDR_0152C5F0      = 0x0152c5f0
ADDR_01AB3080      = 0x01ab3080
ADDR_01A13820      = 0x01a13820
ADDR_02F06900      = 0x02f06900
ADDR_02F067B0      = 0x02f067b0
ADDR_015866E0      = 0x015866e0
ADDR_01726150      = 0x01726150
ADDR_017BDE90      = 0x017bde90
ADDR_01BE66D0      = 0x01be66d0
ADDR_01BE65D0      = 0x01be65d0
ADDR_01CA4290      = 0x01ca4290
ADDR_01BE9480      = 0x01be9480
ADDR_01CC18C0      = 0x01cc18c0
ADDR_010295B0      = 0x010295b0
ADDR_01C1E2E0      = 0x01c1e2e0
ADDR_017EE340      = 0x017ee340
ADDR_01BE9590      = 0x01be9590
ADDR_01CC1B00      = 0x01cc1b00
ADDR_01E8BE40      = 0x01e8be40
ADDR_01DA9420      = 0x01da9420
ADDR_01E66A20      = 0x01e66a20
ADDR_01E66A40      = 0x01e66a40
ADDR_01E66950      = 0x01e66950
ADDR_02665E80      = 0x02665e80
ADDR_02666670      = 0x02666670

# Custom virtual override stubs
STUB_CUSTOM_RTTI      = STUB_BASE + 0x000
STUB_CUSTOM_PARAM_F0  = STUB_BASE + 0x010
STUB_CUSTOM_GROUND_30 = STUB_BASE + 0x020
STUB_CUSTOM_DLG_BOUND = STUB_BASE + 0x030
STUB_CUSTOM_DLG_INV   = STUB_BASE + 0x040
STUB_PMF_DIRECT       = STUB_BASE + 0x050
STUB_PMF_VIRT         = STUB_BASE + 0x060
STUB_CUSTOM_V170      = STUB_BASE + 0x070
STUB_CUSTOM_P60_RTTI  = STUB_BASE + 0x080
STUB_CUSTOM_P90_RTTI  = STUB_BASE + 0x090
STUB_CUSTOM_SCENE_V18 = STUB_BASE + 0x0A0

# Real vtables in main NSO
VTBL_PARAM_HOLDER = 0x040e46e8  # [+0x10] == 0x01dd28f0
VTBL_PARAM_FLOAT  = 0x04020ad8  # [+0xf0] == 0x01037a50
VTBL_DLG_UNBOUND  = 0x0401dfb0  # [+0x00] == 0x010219d0, [+0x10] == 0x010219e0
VTBL_DLG_BOUND    = 0x0401fd20  # [+0x00] == 0x01032490, [+0x10] == 0x0100a7c0
VTBL_NPC_BASE     = 0x040d58a0  # [+0x170] == 0x01be9760
VTBL_TERRAIN_COL  = 0x040376a8  # [+0x30] == 0x01172740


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
    "hle_game_0152b3e0",
    "hle_game_0152b280",
    "hle_game_01bc82d0",
    "hle_game_01da3fc0",
    "hle_game_0101cb70",
    "hle_game_01dd28f0",
    "hle_game_01e70ea0",
    "hle_game_01e6fb50",
    "hle_game_029a2a80",
    "hle_game_029a2a90",
    "hle_game_011577a0",
    "hle_game_01157270",
    "hle_game_017bccf0",
    "hle_game_01069670",
    "hle_game_01586800",
    "hle_game_01bec1f0",
    "hle_game_01da93c0",
    "hle_game_01fef6b0",
    "hle_game_01880740",
    "hle_game_01157ab0",
    "hle_game_011578a0",
]


def build_c_lib():
    tmp = tempfile.TemporaryDirectory(prefix="t19_p1_test_")
    harness_c = Path(tmp.name) / "harness.c"
    harness_c.write_text(HARNESS_C)
    so_path = Path(tmp.name) / "libt19p1.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(harness_c),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t19_p1.c"),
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
        custom_stubs = [
            STUB_CUSTOM_RTTI, STUB_CUSTOM_PARAM_F0, STUB_CUSTOM_GROUND_30,
            STUB_CUSTOM_DLG_BOUND, STUB_CUSTOM_DLG_INV, STUB_PMF_DIRECT,
            STUB_PMF_VIRT, STUB_CUSTOM_V170, STUB_CUSTOM_P60_RTTI, STUB_CUSTOM_P90_RTTI,
            STUB_CUSTOM_SCENE_V18,
        ]
        for s in custom_stubs:
            self.uc.mem_write(s, ARM64_RET_INSN)

        main_map_sz = max((len(main_img) + 0xFFF) & ~0xFFF, 0x04000000)
        self.uc.mem_map(MAIN_BASE, main_map_sz, UC_PROT_ALL)
        self.uc.mem_write(MAIN_BASE, main_img)

        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        # Patch external stubbed callees in Unicorn to RET (note: 0x029a2a80/90 are patched
        # ONLY for tests of callers; direct tests of 0x029a2a80/90 test PLT 0x0320e990/d0!)
        self.ext_stubs = [
            ADDR_CXA_GUARD_ACQ, ADDR_CXA_GUARD_REL, ADDR_CXA_ATEXIT, ADDR_DEF_PH_CTOR,
            ADDR_01172740,
            ADDR_01880FF0, ADDR_01A9C290, ADDR_01AB2FC0, ADDR_01881760, ADDR_01881E50,
            ADDR_01856270, ADDR_0116E6D0, ADDR_01855FA0, ADDR_01880680, ADDR_0118ADF0,
            ADDR_01F58890, ADDR_01A13760, ADDR_01A14D00, ADDR_01F589E0, ADDR_01F58D00,
            ADDR_01A9CB60, ADDR_01AAB360, ADDR_01F58A90, ADDR_0116E610, ADDR_01AA99F0,
            ADDR_01AAFB60, ADDR_0152C5F0, ADDR_01AB3080, ADDR_01A13820,
            ADDR_02F06900, ADDR_02F067B0, ADDR_015866E0, ADDR_01726150,
            ADDR_017BDE90, ADDR_01BE66D0, ADDR_01BE65D0, ADDR_01CA4290,
            ADDR_01BE9480, ADDR_01CC18C0, ADDR_010295B0, ADDR_01C1E2E0,
            ADDR_017EE340, ADDR_01BE9590, ADDR_01CC1B00, ADDR_01E8BE40,
            ADDR_01DA9420, ADDR_01E66A20, ADDR_01E66A40, ADDR_01E66950,
            ADDR_02665E80, ADDR_02666670,
            ADDR_029A2A80, ADDR_029A2A90,
        ]
        for a in self.ext_stubs:
            self.uc.mem_write(a, ARM64_RET_INSN)

        self.stub_addrs = set(self.ext_stubs) | set(custom_stubs)
        self.uc_log = []
        self.c_log = []
        self.behavior = {}

        for a in sorted(self.stub_addrs):
            self.uc.hook_add(UC_HOOK_CODE, self._uc_hook, begin=a, end=a)

        self._c_cb_ref = GUEST_CALL_CB(self._c_hook)
        self.lib.test_set_guest_callback(self._c_cb_ref)

        # Secondary Unicorn instance used when C HLE takes a cold fallback into real unstubbed ARM64
        # (e.g., 0x0118ef20 cold BCSV init, 0x01c79240 non-empty loop).
        self.uc_sub = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.uc_sub.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.uc_sub.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
        self.uc_sub.mem_write(RET_LR, ARM64_RET_INSN)
        for s in custom_stubs:
            self.uc_sub.mem_write(s, ARM64_RET_INSN)
        self.uc_sub.mem_map(MAIN_BASE, main_map_sz, UC_PROT_ALL)
        self.uc_sub.mem_write(MAIN_BASE, main_img)
        self.uc_sub.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc_sub.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)
        for a in self.ext_stubs:
            self.uc_sub.mem_write(a, ARM64_RET_INSN)
        for a in sorted(self.stub_addrs):
            self.uc_sub.hook_add(UC_HOOK_CODE, self._uc_sub_hook, begin=a, end=a)

    def _uc_sub_hook(self, uc, address, size, user_data):
        regs = [UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3]

        def get_x(i):
            return uc.reg_read(regs[i])

        def set_x(i, v):
            uc.reg_write(regs[i], v & 0xFFFFFFFFFFFFFFFF)

        def set_s0_bits(u32):
            uc.reg_write(UC_ARM64_REG_Q0, u32 & 0xFFFFFFFF)

        def read_mem(va, n):
            return bytes(uc.mem_read(va, n))

        def write_mem(va, data):
            uc.mem_write(va, data)

        self._handle_stub(address, get_x, set_x, set_s0_bits, read_mem, write_mem, self.c_log)

    def _run_real_arm64_for_c(self, c, addr):
        # Sync heap + stack + mutable main data from c_arena -> uc_sub, execute real ARM64, sync back
        self.uc_sub.mem_write(HEAP_BASE, ctypes.string_at(self.c_arena_ptr + HEAP_BASE, HEAP_SIZE))
        self.uc_sub.mem_write(STACK_BASE, ctypes.string_at(self.c_arena_ptr + STACK_BASE, STACK_SIZE))
        self.uc_sub.mem_write(0x042d0000, ctypes.string_at(self.c_arena_ptr + 0x042d0000, 0x350000))
        self.uc_sub.reg_write(UC_ARM64_REG_SP, int(c.sp))
        self.uc_sub.reg_write(UC_ARM64_REG_X30, RET_LR)
        for i, reg in enumerate((UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3)):
            self.uc_sub.reg_write(reg, int(c.x[i]))
        self.uc_sub.emu_start(addr, RET_LR, timeout=5_000_000)
        c.x[0] = self.uc_sub.reg_read(UC_ARM64_REG_X0)
        q0 = q_to_bytes(self.uc_sub.reg_read(UC_ARM64_REG_Q0))
        for k in range(16):
            c.v[0].b[k] = q0[k]
        ctypes.memmove(self.c_arena_ptr + HEAP_BASE, bytes(self.uc_sub.mem_read(HEAP_BASE, HEAP_SIZE)), HEAP_SIZE)
        ctypes.memmove(self.c_arena_ptr + 0x042d0000, bytes(self.uc_sub.mem_read(0x042d0000, 0x350000)), 0x350000)

    def write_both(self, va: int, data: bytes):
        self.uc.mem_write(va, data)
        ctypes.memmove(self.c_arena_ptr + va, data, len(data))

    def w32(self, va: int, val: int):
        self.write_both(va, struct.pack("<I", val & 0xFFFFFFFF))

    def w64(self, va: int, val: int):
        self.write_both(va, struct.pack("<Q", val & 0xFFFFFFFFFFFFFFFF))

    def w16(self, va: int, val: int):
        self.write_both(va, struct.pack("<H", val & 0xFFFF))

    def w8(self, va: int, val: int):
        self.write_both(va, bytes([val & 0xFF]))

    def wf32(self, va: int, val: float):
        self.write_both(va, struct.pack("<f", val))

    def r32(self, va: int) -> int:
        return struct.unpack("<I", self.read_uc(va, 4))[0]

    def r64(self, va: int) -> int:
        return struct.unpack("<Q", self.read_uc(va, 8))[0]

    def read_uc(self, va: int, n: int) -> bytes:
        return bytes(self.uc.mem_read(va, n))

    def read_c(self, va: int, n: int) -> bytes:
        return ctypes.string_at(self.c_arena_ptr + va, n)

    def clear_heap(self):
        z = bytes(HEAP_SIZE)
        self.write_both(HEAP_BASE, z)

    def _handle_stub(self, addr: int, get_x, set_x, set_s0_bits, read_mem, write_mem, log):
        beh = self.behavior

        if addr == ADDR_CXA_GUARD_ACQ:
            g = get_x(0)
            log.append(("guard_acq", g))
            b = read_mem(g, 1)[0]
            if b & 1:
                set_x(0, 0)
            else:
                set_x(0, beh.get("guard_acq_ret", 1))
            return

        if addr == ADDR_CXA_GUARD_REL:
            g = get_x(0)
            log.append(("guard_rel", g))
            write_mem(g, bytes([1]))
            return

        if addr == ADDR_CXA_ATEXIT:
            log.append(("atexit", get_x(0), get_x(1), get_x(2)))
            set_x(0, 0)
            return

        if addr == ADDR_DEF_PH_CTOR:
            obj = get_x(0)
            sptr = get_x(1)
            log.append(("def_ph_ctor", obj, read_mem(sptr, 16)))
            write_mem(obj, struct.pack("<Q", VTBL_PARAM_HOLDER))
            return

        if addr == ADDR_029A2A80:
            log.append(("cs_lock", get_x(0)))
            return

        if addr == ADDR_029A2A90:
            log.append(("cs_unlock", get_x(0)))
            return

        if addr == ADDR_01172740:
            obj, pos, attr_ptr, flg = get_x(0), get_x(1), get_x(2), get_x(3) & 0xFFFFFFFF
            log.append(("01172740", obj, pos, flg, read_mem(attr_ptr, 4)))
            res_map = beh.get("01172740_map", {})
            h_bits, out_attr = res_map.get((obj, flg), beh.get("01172740_default", (f32_bits(12.5), 3)))
            if out_attr is not None:
                write_mem(attr_ptr, struct.pack("<I", out_attr))
            set_s0_bits(h_bits)
            return

        if addr == STUB_CUSTOM_GROUND_30:
            obj, pos, attr_ptr, flg = get_x(0), get_x(1), get_x(2), get_x(3) & 0xFFFFFFFF
            log.append(("custom_ground_30", obj, pos, flg))
            h_bits, out_attr = beh.get("custom_ground_map", {}).get(obj, (f32_bits(20.0), 9))
            if out_attr is not None:
                write_mem(attr_ptr, struct.pack("<I", out_attr))
            set_s0_bits(h_bits)
            return

        if addr == STUB_CUSTOM_SCENE_V18:
            log.append(("custom_scene_v18", get_x(0), get_x(1) & 0xFFFFFFFF))
            if beh.get("scene_v18_clear_scene_ptr"):
                g_c88 = struct.unpack("<Q", read_mem(struct.unpack("<Q", read_mem(0x042d0c88, 8))[0], 8))[0]
                write_mem(g_c88 + 0x330, struct.pack("<Q", 0))
            set_x(0, beh.get("scene_v18_ret", HEAP_BASE + 0x3000))
            return

        if addr == ADDR_01880FF0:
            log.append(("01880ff0",))
            set_x(0, beh.get("01880ff0_ret", HEAP_BASE + 0x3100))
            return

        if addr == ADDR_01A9C290:
            log.append(("01a9c290", read_mem(get_x(1), 2)))
            write_mem(get_x(0), read_mem(get_x(1), 2))
            return

        if addr == ADDR_01AB2FC0:
            log.append(("01ab2fc0",))
            set_x(0, beh.get("01ab2fc0_ret", 0x42))
            return

        if addr == ADDR_01881760:
            log.append(("01881760",))
            set_x(0, beh.get("01881760_ret", 2))
            return

        if addr == ADDR_01881E50:
            log.append(("01881e50",))
            set_x(0, beh.get("01881e50_ret", 0))
            return

        if addr == ADDR_01856270:
            log.append(("01856270", get_x(0), get_x(1) & 0xFFFFFFFF))
            set_x(0, beh.get("01856270_ret", 1))
            return

        if addr == ADDR_0116E6D0:
            log.append(("0116e6d0", get_x(0), get_x(1) & 0xFFFFFFFF, get_x(2) & 0xFFFFFFFF))
            set_x(0, beh.get("0116e6d0_ret", HEAP_BASE + 0x3200))
            return

        if addr == ADDR_01855FA0:
            log.append(("01855fa0", get_x(0), get_x(1) & 0xFFFFFFFF))
            set_x(0, beh.get("01855fa0_ret", 0x13))
            return

        if addr == ADDR_01880680:
            outp = get_x(0)
            ox, oy, oz = beh.get("01880680_vec", (1.25, 2.5, -3.75))
            log.append(("01880680",))
            write_mem(outp, struct.pack("<fff", ox, oy, oz))
            return

        if addr == ADDR_0118ADF0:
            v = read_mem(get_x(1), 12)
            log.append(("0118adf0", get_x(0), v))
            set_x(0, beh.get("0118adf0_ret", 0x19))
            return

        if addr == ADDR_01F58890:
            log.append(("01f58890",))
            write_mem(get_x(0), struct.pack("<h", -2))
            return

        if addr == ADDR_01A13760:
            log.append(("01a13760",))
            write_mem(get_x(0), b"\x00" * 0x18)
            return

        if addr == ADDR_01A14D00:
            up1 = read_mem(get_x(2) + 8, 8)
            log.append(("01a14d00", get_x(1) & 0xFFFFFFFF, up1))
            ox, oz = beh.get("01a14d00_out_up", (3, -2))
            write_mem(get_x(3) + 8, struct.pack("<ii", ox, oz))
            set_x(0, beh.get("01a14d00_ret", HEAP_BASE + 0x3300))
            return

        if addr == ADDR_01F589E0:
            log.append(("01f589e0", get_x(1)))
            write_mem(get_x(0), struct.pack("<h", beh.get("01f589e0_id", 5)))
            return

        if addr == ADDR_01F58D00:
            log.append(("01f58d00",))
            set_x(0, beh.get("01f58d00_ret", 1))
            return

        if addr == ADDR_01A9CB60:
            arg = get_x(1) & 0xFFFFFFFF
            log.append(("01a9cb60", arg))
            ret_map = beh.get("01a9cb60_map", {3: 1, 4: 0})
            set_x(0, ret_map.get(arg, 0))
            return

        if addr == ADDR_01AAB360:
            log.append(("01aab360",))
            set_x(0, beh.get("01aab360_ret", 1))
            return

        if addr == ADDR_01F58A90:
            log.append(("01f58a90",))
            set_x(0, beh.get("01f58a90_ret", 0x77))
            return

        if addr == ADDR_0116E610:
            log.append(("0116e610", get_x(0), get_x(1) & 0xFFFFFFFF))
            set_x(0, beh.get("0116e610_ret", HEAP_BASE + 0x3400))
            return

        if addr == ADDR_01AA99F0:
            log.append(("01aa99f0",))
            set_x(0, beh.get("01aa99f0_ret", 0))
            return

        if addr == ADDR_01AAFB60:
            rect = get_x(1)
            log.append(("01aafb60",))
            r0, r1, r2, r3 = beh.get("01aafb60_rect", (4, -1, -2, 5))
            write_mem(rect + 0x10, struct.pack("<ii", r0, r1))
            write_mem(rect + 0x20, struct.pack("<ii", r2, r3))
            return

        if addr == ADDR_0152C5F0:
            rect = get_x(0)
            bounds = read_mem(rect + 0x10, 8) + read_mem(rect + 0x20, 8)
            log.append(("0152c5f0", bounds))
            ox, oy, oz = beh.get("0152c5f0_vec", (2.0, -1.5, 4.25))
            write_mem(get_x(1), struct.pack("<fff", ox, oy, oz))
            return

        if addr == ADDR_01AB3080:
            log.append(("01ab3080",))
            set_x(0, beh.get("01ab3080_ret", 0x2A))
            return

        if addr == ADDR_01A13820:
            log.append(("01a13820",))
            return

        if addr == STUB_CUSTOM_RTTI:
            log.append(("custom_rtti", get_x(0), get_x(1)))
            set_x(0, beh.get("custom_rtti_ret", 0))
            return

        if addr == STUB_CUSTOM_PARAM_F0:
            p = get_x(0)
            log.append(("custom_param_f0", p))
            set_x(0, beh.get("custom_param_ptr", p + 0x24))
            return

        if addr == ADDR_02665E80:
            log.append(("02665e80", get_x(0)))
            set_x(0, 0)
            return

        if addr == ADDR_02666670:
            log.append(("02666670", get_x(0)))
            set_x(0, 0)
            return

        if addr == ADDR_02F06900:
            log.append(("02f06900", get_x(0)))
            return

        if addr == ADDR_02F067B0:
            log.append(("02f067b0", get_x(0), get_x(1) & 0xFFFFFFFF))
            return

        if addr == STUB_CUSTOM_DLG_BOUND:
            d = get_x(0)
            log.append(("custom_dlg_bound", d))
            set_x(0, beh.get("custom_dlg_bound_ret", 1))
            return

        if addr == STUB_CUSTOM_DLG_INV:
            d = get_x(0)
            log.append(("custom_dlg_inv", d))
            return

        if addr == STUB_PMF_DIRECT:
            log.append(("pmf_direct", get_x(0)))
            return

        if addr == STUB_PMF_VIRT:
            log.append(("pmf_virt", get_x(0)))
            return

        if addr == ADDR_015866E0:
            log.append(("015866e0", get_x(0)))
            set_x(0, beh.get("015866e0_ret", HEAP_BASE + 0x3000))
            return

        if addr == ADDR_01726150:
            log.append(("01726150", get_x(0), get_x(1)))
            set_s0_bits(f32_bits(beh.get("01726150_ret", 18.25)))
            return

        if addr == ADDR_017BDE90:
            log.append(("017bde90", get_x(0)))
            return

        if addr == ADDR_01BE66D0:
            log.append(("01be66d0", get_x(0)))
            set_x(0, beh.get("01be66d0_ret", 0))
            return

        if addr == ADDR_01BE65D0:
            log.append(("01be65d0", get_x(0)))
            return

        if addr == ADDR_01CA4290:
            p = get_x(1)
            log.append(("01ca4290", get_x(0), struct.unpack("<I", read_mem(p, 4))[0]))
            return

        if addr == ADDR_01BE9480:
            log.append(("01be9480", get_x(0)))
            return

        if addr == ADDR_01CC18C0:
            log.append(("01cc18c0", get_x(0), get_x(1) & 0xFFFF))
            set_x(0, beh.get("01cc18c0_ret", 1))
            return

        if addr == ADDR_010295B0:
            log.append(("010295b0", get_x(0)))
            return

        if addr == ADDR_01C1E2E0:
            log.append(("01c1e2e0", get_x(0)))
            return

        if addr == ADDR_017EE340:
            log.append(("017ee340", get_x(0)))
            return

        if addr == ADDR_01BE9590:
            log.append(("01be9590", get_x(0), get_x(1) & 0xFFFFFFFF))
            return

        if addr == ADDR_01CC1B00:
            log.append(("01cc1b00", get_x(0)))
            set_x(0, beh.get("01cc1b00_ret", 1))
            return

        if addr == STUB_CUSTOM_V170:
            log.append(("custom_v170", get_x(0)))
            seq = beh.get("custom_v170_seq")
            if seq is not None:
                idx = sum(1 for item in log if item[0] == "custom_v170") - 1
                set_x(0, seq[idx] if idx < len(seq) else seq[-1])
            else:
                set_x(0, beh.get("custom_v170_ret", 1))
            return

        if addr == STUB_CUSTOM_P60_RTTI:
            log.append(("p60_rtti", get_x(0), get_x(1)))
            set_x(0, beh.get("p60_rtti_ret", 1))
            return

        if addr == STUB_CUSTOM_P90_RTTI:
            log.append(("p90_rtti", get_x(0), get_x(1)))
            set_x(0, beh.get("p90_rtti_ret", 1))
            return

        if addr == ADDR_01E8BE40:
            log.append(("01e8be40", get_x(0), get_x(1), get_x(2)))
            return

        if addr == ADDR_01DA9420:
            log.append(("01da9420", get_x(0)))
            return

        if addr in (ADDR_01E66A20, ADDR_01E66A40):
            # Minimal iterator stub so slow-path 0x01c79240 exits loop cleanly
            log.append((f"0x{addr:08x}",))
            return

        if addr == ADDR_01E66950:
            log.append(("01e66950",))
            set_x(0, 0)
            return

        raise RuntimeError(f"Unhandled stub 0x{addr:08x}")

    def _uc_hook(self, uc, address, size, user_data):
        regs = [UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3]

        def get_x(i):
            return uc.reg_read(regs[i])

        def set_x(i, v):
            uc.reg_write(regs[i], v & 0xFFFFFFFFFFFFFFFF)

        def set_s0_bits(u32):
            uc.reg_write(UC_ARM64_REG_Q0, u32 & 0xFFFFFFFF)

        def read_mem(va, n):
            return bytes(uc.mem_read(va, n))

        def write_mem(va, data):
            uc.mem_write(va, data)

        self._handle_stub(address, get_x, set_x, set_s0_bits, read_mem, write_mem, self.uc_log)

    def _c_hook(self, cpu_ptr, addr):
        c = cpu_ptr.contents
        if addr not in self.stub_addrs:
            self._run_real_arm64_for_c(c, addr)
            return

        def get_x(i):
            return int(c.x[i])

        def set_x(i, v):
            c.x[i] = v & 0xFFFFFFFFFFFFFFFF

        def set_s0_bits(u32):
            raw = struct.pack("<I", u32 & 0xFFFFFFFF) + b"\x00" * 12
            for k in range(16):
                c.v[0].b[k] = raw[k]

        def read_mem(va, n):
            return ctypes.string_at(self.c_arena_ptr + va, n)

        def write_mem(va, data):
            ctypes.memmove(self.c_arena_ptr + va, data, len(data))

        self._handle_stub(addr, get_x, set_x, set_s0_bits, read_mem, write_mem, self.c_log)

    def run_and_compare(
        self,
        guest_pc: int,
        c_fn_name: str,
        x_in=(),
        s0_bits: int = 0,
        check_x0: bool = False,
        check_x0_32: bool = False,
        check_s0: bool = False,
        mem_ranges=(),
        check_log: bool = True,
        label: str = "",
    ):
        self.uc_log.clear()
        self.c_log.clear()

        sp_init = STACK_BASE + STACK_SIZE - 0x400
        callee_x = [0x11110000 + i * 0x101 for i in range(19, 30)]
        callee_q = [bytes([0xA0 + i + k for k in range(16)]) for i in range(8, 16)]

        # Setup Unicorn
        self.uc.reg_write(UC_ARM64_REG_SP, sp_init)
        self.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
        for i in range(4):
            self.uc.reg_write(
                [UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3][i],
                x_in[i] if i < len(x_in) else 0,
            )
        self.uc.reg_write(UC_ARM64_REG_Q0, s0_bits & 0xFFFFFFFF)
        for idx, reg in enumerate(
            [UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
             UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
             UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29]
        ):
            self.uc.reg_write(reg, callee_x[idx])
        for idx, reg in enumerate(
            [UC_ARM64_REG_Q8, UC_ARM64_REG_Q9, UC_ARM64_REG_Q10, UC_ARM64_REG_Q11,
             UC_ARM64_REG_Q12, UC_ARM64_REG_Q13, UC_ARM64_REG_Q14, UC_ARM64_REG_Q15]
        ):
            self.uc.reg_write(reg, bytes_to_q(callee_q[idx]))

        self.uc.emu_start(guest_pc, RET_LR, timeout=5_000_000)

        # Setup C Cpu
        cpu = Cpu()
        cpu.mem = self.c_arena_ptr
        cpu.sp = sp_init
        cpu.x[30] = RET_LR
        for i in range(4):
            cpu.x[i] = x_in[i] if i < len(x_in) else 0
        raw_s0 = struct.pack("<I", s0_bits & 0xFFFFFFFF) + b"\x00" * 12
        for k in range(16):
            cpu.v[0].b[k] = raw_s0[k]
        for idx, rnum in enumerate(range(19, 30)):
            cpu.x[rnum] = callee_x[idx]
        for idx, rnum in enumerate(range(8, 16)):
            for k in range(16):
                cpu.v[rnum].b[k] = callee_q[idx][k]

        getattr(self.lib, c_fn_name)(ctypes.byref(cpu))

        # Check callee-saved registers & SP & LR
        assert cpu.sp == sp_init, f"[{label}] SP clobbered: 0x{cpu.sp:x} != 0x{sp_init:x}"
        assert cpu.x[30] == RET_LR, f"[{label}] LR clobbered: 0x{cpu.x[30]:x} != 0x{RET_LR:x}"
        for idx, rnum in enumerate(range(19, 30)):
            assert cpu.x[rnum] == callee_x[idx], f"[{label}] X{rnum} clobbered"
        for idx, rnum in enumerate(range(8, 16)):
            got_q = bytes(cpu.v[rnum].b)
            assert got_q == callee_q[idx], f"[{label}] Q{rnum} clobbered"

        if check_x0:
            uc_x0 = self.uc.reg_read(UC_ARM64_REG_X0)
            c_x0 = int(cpu.x[0])
            assert uc_x0 == c_x0, f"[{label}] X0 mismatch: uc=0x{uc_x0:x} c=0x{c_x0:x}"
        if check_x0_32:
            uc_w0 = self.uc.reg_read(UC_ARM64_REG_X0) & 0xFFFFFFFF
            c_w0 = int(cpu.x[0]) & 0xFFFFFFFF
            assert uc_w0 == c_w0, f"[{label}] W0 mismatch: uc=0x{uc_w0:x} c=0x{c_w0:x}"
        if check_s0:
            uc_q0 = q_to_bytes(self.uc.reg_read(UC_ARM64_REG_Q0))
            c_q0 = bytes(cpu.v[0].b)
            assert uc_q0[:4] == c_q0[:4], (
                f"[{label}] S0 mismatch (0 ULP required): "
                f"uc=0x{struct.unpack('<I', uc_q0[:4])[0]:08x} "
                f"c=0x{struct.unpack('<I', c_q0[:4])[0]:08x}"
            )
            assert uc_q0 == c_q0, f"[{label}] Q0 full 128b mismatch: uc={uc_q0.hex()} c={c_q0.hex()}"

        if check_log:
            assert self.uc_log == self.c_log, (
                f"[{label}] External call log mismatch:\n  UC={self.uc_log}\n  C ={self.c_log}"
            )

        for va, sz in mem_ranges:
            ub = self.read_uc(va, sz)
            cb = self.read_c(va, sz)
            if ub != cb:
                for off in range(sz):
                    if ub[off] != cb[off]:
                        raise AssertionError(
                            f"[{label}] RAM diff at 0x{va + off:08x} (+0x{off:x}): "
                            f"uc=0x{ub[off]:02x} c=0x{cb[off]:02x}"
                        )


# ============================================================================
# Individual test suites for all 17 HLEs
# ============================================================================

def test_cluster_c_leaves(r: DualRunner):
    rng = random.Random(2401)
    r.clear_heap()
    r.behavior = {}

    # 1. 0x0152b3e0: UnitPos::~UnitPos() no-op
    r.run_and_compare(ADDR_0152B3E0, "hle_game_0152b3e0", x_in=(HEAP_BASE,), label="0152b3e0")

    # 2. 0x0152b280: UnitPos::UnitPos(const Vec3f&)
    pos_va = HEAP_BASE + 0x100
    dst_va = HEAP_BASE + 0x200
    edge_floats = [
        0.0, -0.0, 0.001, -0.001, 4.999, -4.999, 5.0, -5.0, 5.001, -5.001,
        123.45, -123.45, 1e6, -1e6, 2147483648.0, -2147483648.0,
        float("inf"), float("-inf"), float("nan"),
    ]
    pairs = [(a, b) for a in edge_floats for b in edge_floats[:6]]
    for _ in range(50):
        pairs.append((rng.uniform(-5000.0, 5000.0), rng.uniform(-5000.0, 5000.0)))
    for i, (fx, fz) in enumerate(pairs):
        r.wf32(pos_va + 0, fx)
        r.wf32(pos_va + 4, 99.0)
        r.wf32(pos_va + 8, fz)
        r.write_both(dst_va, b"\xCC" * 16)
        r.run_and_compare(
            ADDR_0152B280, "hle_game_0152b280",
            x_in=(dst_va, pos_va),
            mem_ranges=[(dst_va, 16)],
            label=f"0152b280[{i}]({fx},{fz})",
        )

    # 3. 0x01bc82d0: 5-insn state getter leaf
    obj_va = HEAP_BASE + 0x400
    sub_va = HEAP_BASE + 0x800
    r.w64(obj_va, sub_va)
    for b in (0, 1, 2, 7, 127, 255):
        r.w8(sub_va + 0x476, b)
        r.run_and_compare(
            ADDR_01BC82D0, "hle_game_01bc82d0",
            x_in=(obj_va,), check_x0_32=True,
            label=f"01bc82d0(b={b})",
        )

    # 4. 0x01da3fc0: 5-insn clamped enum copy leaf
    src_va = HEAP_BASE + 0x1000
    out_va = HEAP_BASE + 0x1010
    for b in range(0, 256, 7):
        r.w8(src_va, b)
        r.w8(out_va, 0x55)
        r.run_and_compare(
            ADDR_01DA3FC0, "hle_game_01da3fc0",
            x_in=(out_va, src_va), mem_ranges=[(out_va, 4)],
            label=f"01da3fc0(b={b})",
        )
    for b in range(0, 16):
        r.w8(src_va, b)
        r.run_and_compare(
            ADDR_01DA3FC0, "hle_game_01da3fc0",
            x_in=(out_va, src_va), mem_ranges=[(out_va, 4)],
            label=f"01da3fc0_edge(b={b})",
        )

    # 5. 0x0101cb70: Angle32::calcDirXZ
    ang_va = HEAP_BASE + 0x1100
    vec_va = HEAP_BASE + 0x1110
    r.w32(ang_va, 0x12345678)
    r.run_and_compare(ADDR_0101CB70, "hle_game_0101cb70", x_in=(ang_va, 0), s0_bits=f32_bits(1.0), label="0101cb70_null")
    test_angles = [0, 1, 0x00ffffff, 0x01000000, 0x40000000, 0x80000000, 0xc0000000, 0xffffffff]
    for _ in range(80):
        test_angles.append(rng.getrandbits(32))
    scales = [0.0, -0.0, 1.0, -1.0, 3.75, 100.5, -0.125]
    for i, ang in enumerate(test_angles):
        sc = scales[i % len(scales)]
        r.w32(ang_va, ang)
        r.write_both(vec_va, b"\xAA" * 16)
        r.run_and_compare(
            ADDR_0101CB70, "hle_game_0101cb70",
            x_in=(ang_va, vec_va), s0_bits=f32_bits(sc),
            mem_ranges=[(vec_va, 16)],
            label=f"0101cb70[{i}](ang=0x{ang:08x},sc={sc})",
        )
    print("  [PASS] Cluster C leaves (0x0152b3e0, 0x0152b280, 0x01bc82d0, 0x01da3fc0, 0x0101cb70)")


def test_cluster_b_rtti_and_params(r: DualRunner):
    r.clear_heap()
    r.behavior = {}

    # GOT entries for 0x01dd28f0 + 0x010582a0
    g1, t1 = r.r64(0x042fbec0), r.r64(0x042fbec8)
    g2, t2 = r.r64(0x042d2418), r.r64(0x042d2420)
    g3, t3 = r.r64(0x042d2438), r.r64(0x042d2440)
    g4, t4 = r.r64(0x042d1868), r.r64(0x042d1870)
    g5, t5 = r.r64(0x042d1878), r.r64(0x042d1880)

    # First test cold uninitialized guards (all 5 guards == 0) on a miss -> initializes all 5!
    for g in (g1, g2, g3, g4, g5):
        r.w8(g, 0)
    for t in (t1, t2, t3, t4, t5):
        r.w64(t, 0)
    r.run_and_compare(
        ADDR_01DD28F0, "hle_game_01dd28f0",
        x_in=(HEAP_BASE, 0xdeadbeef),
        check_x0_32=True,
        mem_ranges=[(g, 8) for g in (g1, g2, g3, g4, g5)] + [(t, 8) for t in (t1, t2, t3, t4, t5)],
        label="01dd28f0_cold_init_all5_miss",
    )

    # Now all 5 guards are initialized (bit 0 == 1); test hitting each of the 5 + miss!
    for idx, ti in enumerate((t1, t2, t3, t4, t5, 0x12345678)):
        r.run_and_compare(
            ADDR_01DD28F0, "hle_game_01dd28f0",
            x_in=(HEAP_BASE, ti),
            check_x0_32=True,
            label=f"01dd28f0_hot_case{idx}",
        )

    # Test 0x01e70ea0 & 0x01e6fb50
    tbl_va = HEAP_BASE + 0x2000
    tbl_ptr_va = r.r64(0x042d16a8)
    r.w64(tbl_ptr_va, tbl_va)
    def_g = r.r64(0x042fd7e8)
    def_obj = r.r64(0x042fd7f0)
    r.w8(def_g, 1)

    ph_ok = HEAP_BASE + 0x3000
    r.w64(ph_ok, VTBL_PARAM_HOLDER)  # [+0x10] == 0x01dd28f0
    r.w64(tbl_va + (5 << 4), ph_ok)

    # 1. Fast path: id=5, valid ParamHolder with 0x01dd28f0
    r.run_and_compare(
        ADDR_01E70EA0, "hle_game_01e70ea0",
        x_in=(5,), check_x0=True, label="01e70ea0_fast_hit",
    )
    # 2. Default ID wrapper 0x01e6fb50
    id_glob = r.r64(0x042d8b28)
    r.w32(id_glob, 5)
    r.run_and_compare(
        ADDR_01E6FB50, "hle_game_01e6fb50",
        check_x0=True, label="01e6fb50_fast_hit",
    )
    # 3. Custom vtable[+0x10] returning 1 and returning 0
    custom_vtbl = HEAP_BASE + 0x3100
    r.w64(custom_vtbl + 0x10, STUB_CUSTOM_RTTI)
    ph_custom = HEAP_BASE + 0x3200
    r.w64(ph_custom, custom_vtbl)
    r.w64(tbl_va + (7 << 4), ph_custom)
    for retv in (1, 0):
        r.behavior = {"custom_rtti_ret": retv}
        r.run_and_compare(
            ADDR_01E70EA0, "hle_game_01e70ea0",
            x_in=(7,), check_x0=True, label=f"01e70ea0_custom_rtti_{retv}",
        )
    # 4. Out-of-range id (0x9e, 0xffffffff) & NULL slot
    r.behavior = {}
    r.w64(tbl_va + (9 << 4), 0)
    for bad_id in (9, 0x9e, 0xffffffff):
        r.run_and_compare(
            ADDR_01E70EA0, "hle_game_01e70ea0",
            x_in=(bad_id,), check_x0=True, label=f"01e70ea0_fallback_{bad_id}",
        )
    # 5. Cold uninitialized default singleton
    r.w8(def_g, 0)
    r.w64(def_obj, 0)
    r.run_and_compare(
        ADDR_01E70EA0, "hle_game_01e70ea0",
        x_in=(0x9e,), check_x0=True,
        mem_ranges=[(def_g, 8), (def_obj, 8)],
        label="01e70ea0_cold_default_init",
    )
    print("  [PASS] Cluster B RTTI & ParamHolder (0x01dd28f0, 0x01e70ea0, 0x01e6fb50)")


def test_cluster_a_terrain_height(r: DualRunner):
    r.clear_heap()
    r.behavior = {}

    # Setup global FieldGroundManager at *(0x042d0de8)
    gmgr_va = HEAP_BASE + 0x4000  # mgr + 0x28 is passed to 0x011577a0/0x01157270
    r.w64(r.r64(0x042d0de8), gmgr_va)
    sub_mgr = gmgr_va + 0x28
    base_col = HEAP_BASE + 0x5000
    r.w64(base_col, VTBL_TERRAIN_COL)  # [+0x30] == 0x01172740
    r.w64(gmgr_va + 0xa0, base_col)    # sub_mgr + 0x78 == gmgr_va + 0xa0!
    r.w8(gmgr_va + 0xf10, 0)
    r.w8(gmgr_va + 0xf60, 1)

    # Setup 0x01880740 global *(0x042d71a0)
    g71a0 = HEAP_BASE + 0x5100
    r.w64(r.r64(0x042d71a0), g71a0)

    # Setup 0x0156d800 global *(0x042d1ba8) -> lay (+0x1c0) -> tbl (+0xb0)
    lay_mgr = HEAP_BASE + 0x5200
    lay_obj = HEAP_BASE + 0x5500
    tbl_obj = HEAP_BASE + 0x5700
    cell_arr = HEAP_BASE + 0x6000
    r.w64(r.r64(0x042d1ba8), lay_mgr)
    r.w64(lay_mgr + 0x1c0, lay_obj)
    r.w64(lay_obj + 0xb0, tbl_obj)
    r.w32(tbl_obj + 0x18, 4)   # w
    r.w32(tbl_obj + 0x1c, 4)   # h
    r.w32(tbl_obj + 0x28, 0)   # ox
    r.w32(tbl_obj + 0x2c, 0)   # oz
    r.w32(tbl_obj + 0x30, 16)  # cap
    r.w64(tbl_obj + 0x38, cell_arr)
    for k in range(16):
        r.w8(cell_arr + k * 0x68 + 0x1e, 0xFF)
    # Mark cell (1,1) as special tile (!= 0xFF)
    r.w8(cell_arr + (1 * 4 + 1) * 0x68 + 0x1e, 0x05)

    pos_va = HEAP_BASE + 0x7000
    attr_va = HEAP_BASE + 0x7020
    r.wf32(pos_va + 0, 11.0)  # gx=2 -> hx=1
    r.wf32(pos_va + 4, 0.0)
    r.wf32(pos_va + 8, 12.0)  # gz=2 -> hz=1

    # --- Test 0x011577a0 ---
    # Case 1: base_col == NULL, out_attr != NULL and == NULL, f10 = 0 and 1
    r.w64(sub_mgr + 0x78, 0)
    for f10 in (0, 1):
        r.w8(gmgr_va + 0xf10, f10)
        for outp in (0, attr_va):
            r.w32(attr_va, 0x9999)
            r.run_and_compare(
                ADDR_011577A0, "hle_game_011577a0",
                x_in=(sub_mgr, pos_va, outp),
                check_s0=True, mem_ranges=[(attr_va, 4)],
                label=f"011577a0_null_f10={f10}_out={bool(outp)}",
            )

    # Setup real scene manager *(0x042d0c88) and SceneFactory *(0x042d08d8) for real 0x01fef6b0!
    g_c88 = HEAP_BASE + 0x5000
    scene_obj = HEAP_BASE + 0x5400
    scene_fac = HEAP_BASE + 0x5800
    r.w64(r.r64(0x042d0c88), g_c88)
    r.w64(g_c88 + 0x330, scene_obj)
    r.w32(g_c88 + 0x338, 1)  # idx=1 -> "Stage" (0x03929550) via real vtable 0x0401c990[+0x18]=0x0100a8a0
    r.w32(scene_obj + 0x244, 0)  # outdoors by default
    r.w64(r.r64(0x042d08d8), scene_fac)
    r.w64(scene_fac, 0x0401c990)  # real ACNH SceneFactory vtable!
    r.w64(r.r64(0x042d3d90), HEAP_BASE + 0x5900)
    r.w64(r.r64(0x042d07b8), HEAP_BASE + 0x5980)
    r.w16(HEAP_BASE + 0x3100, 10)  # floor item id != -2

    # Case 2: base_col != NULL, overlay returns 7 vs 0x19 (real 0x01fef6b0 + 0x01157ab0!)
    r.w64(sub_mgr + 0x78, base_col)
    r.w8(gmgr_va + 0xf60, 0)
    for ov_ret in (7, 0x19):
        for f6b0 in (0, 1):
            r.w32(scene_obj + 0x244, f6b0)
            r.behavior = {
                "01172740_default": (f32_bits(14.75), 4),
                "0118adf0_ret": ov_ret,
            }
            r.w32(attr_va, 0xAAAA)
            r.run_and_compare(
                ADDR_011577A0, "hle_game_011577a0",
                x_in=(sub_mgr, pos_va, attr_va),
                check_s0=True, mem_ranges=[(attr_va, 4)],
                label=f"011577a0_hit_ov={ov_ret}_f6b0={f6b0}",
            )

    # --- Test 0x01157270 ---
    # Setup OffsetList at sub_mgr + 0x48 (sentinel = sub_mgr + 0x48, head = *(sub_mgr + 0x50), off = *(s32*)(sub_mgr + 0x5c))
    sentinel = sub_mgr + 0x48
    node_off = 0x10
    r.w32(sub_mgr + 0x5c, node_off)

    # Empty list (outdoors)
    r.w32(scene_obj + 0x244, 0)
    r.w64(sub_mgr + 0x50, sentinel)
    r.behavior = {}
    r.w32(attr_va, 0xBEEF)
    r.run_and_compare(
        ADDR_01157270, "hle_game_01157270",
        x_in=(sub_mgr, pos_va, attr_va),
        check_s0=True, mem_ranges=[(attr_va, 4)],
        label="01157270_empty_special_tile",
    )

    # 3-node list: node0 (0x01172740), node1 (custom), node2 (custom)
    n0 = HEAP_BASE + 0x8000
    n1 = HEAP_BASE + 0x8100
    n2 = HEAP_BASE + 0x8200
    custom_gvtbl = HEAP_BASE + 0x8300
    r.w64(custom_gvtbl + 0x30, STUB_CUSTOM_GROUND_30)
    r.w64(n0, VTBL_TERRAIN_COL)
    r.w64(n1, custom_gvtbl)
    r.w64(n2, custom_gvtbl)
    # Link: sub_mgr+0x50 -> n0+node_off -> n1+node_off -> n2+node_off -> sentinel (next ptr is at +8 of link node)
    r.w64(sub_mgr + 0x50, n0 + node_off)
    r.w64(n0 + node_off + 8, n1 + node_off)
    r.w64(n1 + node_off + 8, n2 + node_off)
    r.w64(n2 + node_off + 8, sentinel)

    height_cases = [
        (f32_bits(10.0), f32_bits(25.5), f32_bits(15.0)),
        (f32_bits(30.0), f32_bits(float("nan")), f32_bits(29.0)),
        (f32_bits(-600.0), f32_bits(-550.0), f32_bits(-500.0)),
    ]
    for ci, (h0, h1, h2) in enumerate(height_cases):
        for outp in (0, attr_va):
            for ov2_hit in (False, True):
                r.w32(scene_obj + 0x244, 1)
                r.behavior = {
                    "01172740_map": {(n0, 0): (h0, 2)},
                    "custom_ground_map": {n1: (h1, 5), n2: (h2, 6)},
                    "0118adf0_ret": 0x1e if ov2_hit else 7,
                    "01ab3080_ret": 0x2A,
                }
                r.w32(attr_va, 0x1111)
                r.run_and_compare(
                    ADDR_01157270, "hle_game_01157270",
                    x_in=(sub_mgr, pos_va, outp),
                    check_s0=True, mem_ranges=[(attr_va, 4)],
                    label=f"01157270_3node_c{ci}_out={bool(outp)}_ov2={ov2_hit}",
                )
    r.w32(scene_obj + 0x244, 0)

    # --- Test 0x017bccf0 ---
    # Setup ParamHolder (id=5) with ParamFloat at +0x330 and +0x13e0
    g1 = r.r64(0x042fbec0)
    r.w8(g1, 1)
    tbl_va = HEAP_BASE + 0x9000
    r.w64(r.r64(0x042d16a8), tbl_va)
    ph_va = HEAP_BASE + 0xA000
    r.w64(ph_va, VTBL_PARAM_HOLDER)
    r.w64(ph_va + 0x330, VTBL_PARAM_FLOAT)
    r.wf32(ph_va + 0x330 + 0x24, 15.0)
    r.w64(ph_va + 0x13e0, VTBL_PARAM_FLOAT)
    r.wf32(ph_va + 0x13e0 + 0x24, -2.5)
    r.w64(tbl_va + (5 << 4), ph_va)
    r.w32(r.r64(0x042d8b28), 5)

    # Setup 0x01186960 -> 0x0118ef20 -> 0x0118f070 table at *(0x042d3d88)
    attr_mgr = HEAP_BASE + 0xC000
    r.w64(r.r64(0x042d3d88), attr_mgr)
    attr_tbl = attr_mgr + 8
    row_arr = HEAP_BASE + 0xC400
    r.w32(attr_tbl + 0x1c0, 64)
    r.w32(attr_tbl + 0x1b0, 64)
    r.w64(attr_tbl + 0x1b8, row_arr)
    for k in range(64):
        row_va = HEAP_BASE + 0xD000 + k * 0x20
        r.w64(row_arr + k * 8, row_va)
        r.w32(row_va, 1)  # valid
        # Mark attr 1 and 5 as water-like (byte at +0x0c == 1)
        r.w8(row_va + 0x0c, 1 if k in (1, 5) else 0)
    r.w8(r.r64(0x042d7210), 1)
    r.w32(r.r64(0x042d7220) + 0x10, 0x0c)

    # Setup PBC flags for 0x01186cb0 -> 0x01182cc0 on base_col
    pbc_flags = HEAP_BASE + 0xE000
    r.w32(base_col + 0x30, 8)
    r.w32(base_col + 0x34, 8)
    r.w32(base_col + 0x60, 64)
    r.w64(base_col + 0x68, pbc_flags)

    # Setup Water controller for 0x0171cfa0 + 0x0171d560
    fld_mgr = HEAP_BASE + 0xE400
    fld_sub = HEAP_BASE + 0xE500
    wctrl   = HEAP_BASE + 0xE700
    w_p280  = HEAP_BASE + 0xEA00
    w_q     = HEAP_BASE + 0xEB00
    r.w64(r.r64(0x042d0780), fld_mgr)
    r.w64(fld_mgr + 0x50, fld_sub)
    r.w64(fld_sub + 0x118, wctrl)
    r.w64(wctrl + 0x280, w_p280)
    r.w64(w_p280 + 8, w_q)
    r.w64(w_q + 0x428, VTBL_PARAM_FLOAT)
    r.wf32(w_q + 0x428 + 0x24, 10.0)

    # Setup 0x01fe8ab0 scene flags table *(0x042ffd10), scene at *(0x042d7b20)
    scene_tbl = HEAP_BASE + 0xF000
    r.w64(0x042ffd10, scene_tbl)  # Wait: 0x042ffd10 is a GOT entry holding pointer!
    scene_tbl_real = r.r64(0x042ffd10)
    # Put scene=2, bit 1 set (0x2)
    r.w16(r.r64(0x042d7b20), 2)
    r.w32(scene_tbl_real + 2 * 4, 0x2)

    # Point single node n0 == base_col in list for clean control of base vs full
    r.w64(sub_mgr + 0x50, n0 + node_off)
    r.w64(n0 + node_off + 8, sentinel)
    # Use pos (2.0, 0, 2.0) -> gx=0, gz=0 (NOT special tile, so 0x0118b5e0 returns 7!)
    r.wf32(pos_va + 0, 2.0)
    r.wf32(pos_va + 8, 2.0)

    bccf0_cases = [
        # (desc, base_h, base_a, full_h, full_a, flag, pbc_flag_word, scene_bits, wctrl_ptr, off_y)
        ("attr8_clamp_gt",   12.0, 1, 18.0, 8, 0, 0, 0x2, wctrl, 0.5),
        ("attr8_clamp_le",   12.0, 1, 11.0, 8, 0, 0, 0x2, wctrl, 0.5),
        ("attr8_no_water",   12.0, 2, 18.0, 8, 0, 0, 0x2, wctrl, 0.5),
        ("flag1_same_water", 12.0, 1, 14.0, 1, 1, 0, 0x2, wctrl, 0.5),
        ("normal_pbc0_clmp", 12.0, 1, 20.0, 2, 0, 0, 0x2, wctrl, 1.25),
        ("normal_pbc8_nocl", 12.0, 1, 20.0, 2, 0, 8, 0x2, wctrl, 1.25),
        ("scene_flag_off",   12.0, 2,  5.0, 2, 0, 0, 0x0, wctrl, 1.25),
        ("wctrl_null_min20", 12.0, 2, -25.0, 2, 0, 0, 0x2, 0,    3.0),
        ("wctrl_floor_clmp", 12.0, 2,  3.0, 2, 0, 0, 0x2, wctrl, 2.0),
    ]
    for desc, bh, ba, fh, fa, flg, pf, sb, wc, oy in bccf0_cases:
        r.w32(pbc_flags + 0, pf)
        r.w32(scene_tbl_real + 2 * 4, sb)
        r.w64(fld_sub + 0x118, wc)
        r.behavior = {
            "01172740_map": {
                (base_col, 1): (f32_bits(bh), ba),
                (n0, 0):       (f32_bits(fh), fa),
            },
            "01fef6b0_ret": 0,
        }
        for outp in (0, attr_va):
            r.w32(attr_va, 0x7777)
            r.run_and_compare(
                ADDR_017BCCF0, "hle_game_017bccf0",
                x_in=(pos_va, outp, flg), s0_bits=f32_bits(oy),
                check_s0=True, mem_ranges=[(attr_va, 4)],
                label=f"017bccf0_{desc}_out={bool(outp)}",
            )

    # Also test cold fallback of 0x0118ef20 (cnt=0) and custom ParamFloat vtable[+0xf0]!
    custom_pf_vtbl = HEAP_BASE + 0xF400
    r.w64(custom_pf_vtbl + 0xf0, STUB_CUSTOM_PARAM_F0)
    r.w64(ph_va + 0x330, custom_pf_vtbl)
    r.w32(attr_tbl + 0x1c0, 0)
    r.w64(fld_sub + 0x118, wctrl)
    r.w32(scene_tbl_real + 2 * 4, 0x2)
    r.behavior = {
        "01172740_map": {
            (base_col, 1): (f32_bits(12.0), 1),
            (n0, 0):       (f32_bits(18.0), 8),
        },
        "01fef6b0_ret": 0,
        "custom_param_ptr": ph_va + 0x330 + 0x24,
    }
    r.run_and_compare(
        ADDR_017BCCF0, "hle_game_017bccf0",
        x_in=(pos_va, attr_va, 0), s0_bits=f32_bits(0.25),
        check_s0=True, mem_ranges=[(attr_va, 4)],
        label="017bccf0_cold_ef20_and_custom_param",
    )
    print("  [PASS] Cluster A terrain/height chain (0x011577a0, 0x01157270, 0x017bccf0)")


def test_w2_2_indoor_terrain_fastpaths(r: DualRunner):
    r.clear_heap()
    r.behavior = {}

    g_c88     = HEAP_BASE + 0x1000
    scene_obj = HEAP_BASE + 0x1500
    scene_fac = HEAP_BASE + 0x1900
    cust_vtbl = HEAP_BASE + 0x1A00
    str_slot  = HEAP_BASE + 0x3000
    str_buf   = HEAP_BASE + 0x3040
    g71a0     = HEAP_BASE + 0x2000
    pos_va    = HEAP_BASE + 0x2100
    item_ptr  = HEAP_BASE + 0x3100

    r.w64(r.r64(0x042d08d8), scene_fac)
    r.w64(r.r64(0x042d3d90), HEAP_BASE + 0x2200)
    r.w64(r.r64(0x042d07b8), HEAP_BASE + 0x2280)
    r.w64(cust_vtbl + 0x18, STUB_CUSTOM_SCENE_V18)

    # 1. 0x01fef6b0 & 0x01880740 across all paths:
    #    - null g_c88, null scene
    #    - real 0x0100a8a0: idx=0 (Boot != Stage), idx=1 (Stage, +0x244 = 0 and 5)
    #    - custom vtable: "Stage" (hash match), "Stage" with cleared scene, "Other" (hash miss), "" (empty)
    r.w64(r.r64(0x042d0c88), 0)
    r.w64(r.r64(0x042d71a0), g71a0)
    r.run_and_compare(ADDR_01FEF6B0, "hle_game_01fef6b0", check_x0_32=True, label="01fef6b0_null_gc88")
    r.run_and_compare(ADDR_01880740, "hle_game_01880740", check_x0_32=True, label="01880740_null_gc88")

    r.w64(r.r64(0x042d0c88), g_c88)
    r.w64(g_c88 + 0x330, 0)
    r.run_and_compare(ADDR_01FEF6B0, "hle_game_01fef6b0", check_x0_32=True, label="01fef6b0_null_scene")

    r.w64(g_c88 + 0x330, scene_obj)
    r.w64(scene_fac, 0x0401c990)
    for idx, val244 in [(0, 9), (1, 0), (1, 5)]:
        r.w32(g_c88 + 0x338, idx)
        r.w32(scene_obj + 0x244, val244)
        r.run_and_compare(ADDR_01FEF6B0, "hle_game_01fef6b0", check_x0_32=True, label=f"01fef6b0_real_idx={idx}_v={val244}")
        for g7 in (0, g71a0):
            r.w64(r.r64(0x042d71a0), g7)
            r.run_and_compare(ADDR_01880740, "hle_game_01880740", check_x0_32=True, label=f"01880740_idx={idx}_v={val244}_g7={bool(g7)}")

    r.w64(scene_fac, cust_vtbl)
    r.w32(scene_obj + 0x244, 7)
    r.w64(str_slot, str_buf)
    for s_bytes, clr in [(b"Stage\x00", False), (b"Stage\x00", True), (b"Other\x00", False), (b"A\x00", False), (b"AB\x00", False), (b"ABC\x00", False), (b"\x00", False)]:
        r.w64(g_c88 + 0x330, scene_obj)
        r.write_both(str_buf, s_bytes)
        r.behavior = {"scene_v18_ret": str_slot, "scene_v18_clear_scene_ptr": clr}
        r.run_and_compare(ADDR_01FEF6B0, "hle_game_01fef6b0", check_x0_32=True, label=f"01fef6b0_cust_{s_bytes!r}_clr={clr}")

    # Restore real SceneFactory indoor active (Stage, +0x244 = 1)
    r.w64(scene_fac, 0x0401c990)
    r.w64(g_c88 + 0x330, scene_obj)
    r.w32(g_c88 + 0x338, 1)
    r.w64(r.r64(0x042d71a0), g71a0)
    r.wf32(pos_va + 0, 12.5)
    r.wf32(pos_va + 4, 3.25)
    r.wf32(pos_va + 8, -7.75)

    # 2. 0x01157ab0: all branches
    ab0_cases = [
        ("outdoors",     0, 10, 2, 0, 1, HEAP_BASE + 0x3200, 0x19),
        ("item_neg2",    1, -2, 2, 0, 1, HEAP_BASE + 0x3200, 0x19),
        ("room_2_rot0",  1, 10, 2, 0, 1, HEAP_BASE + 0x3200, 0x11),
        ("room_2_rot1",  1, 10, 2, 1, 1, HEAP_BASE + 0x3200, 0x12),
        ("room_3_rot1",  1, 10, 3, 1, 1, HEAP_BASE + 0x3200, 0x13),
        ("room_4_e0",    1, 10, 4, 0, 1, HEAP_BASE + 0x3200, 0x14),
        ("room_4_e1",    1, 10, 4, 1, 1, HEAP_BASE + 0x3200, 0x15),
        ("room_other",   1, 10, 9, 0, 1, HEAP_BASE + 0x3200, 0x16),
        ("chk_fail",     1, 10, 2, 0, 0, HEAP_BASE + 0x3200, 0x17),
        ("null_x21",     1, 10, 2, 0, 1, 0,                  0x18),
    ]
    for desc, ind, item_id, r1760, r1e50, r6270, r6d0, adf0 in ab0_cases:
        r.w32(scene_obj + 0x244, ind)
        r.w16(item_ptr, item_id & 0xFFFF)
        r.behavior = {
            "01880ff0_ret": item_ptr,
            "01881760_ret": r1760,
            "01881e50_ret": r1e50,
            "01856270_ret": r6270,
            "0116e6d0_ret": r6d0,
            "01855fa0_ret": 0x23,
            "0118adf0_ret": adf0,
        }
        r.run_and_compare(
            ADDR_01157AB0, "hle_game_01157ab0",
            x_in=(HEAP_BASE + 0x2400, pos_va),
            check_x0=True,
            label=f"01157ab0_{desc}",
        )

    # 3. 0x011578a0: all branches & rotations (0, 1, 2, 3)
    a80_cases = [
        ("outdoors",     0,  5, 1, {3: 1, 4: 0}, 1, HEAP_BASE + 0x3400, 0, 0x1e),
        ("id_neg2",      1, -2, 1, {3: 1, 4: 0}, 1, HEAP_BASE + 0x3400, 0, 0x1e),
        ("d00_false",    1,  5, 0, {3: 1, 4: 0}, 1, HEAP_BASE + 0x3400, 0, 0x1e),
        ("not_rug",      1,  5, 1, {3: 0, 4: 0}, 1, HEAP_BASE + 0x3400, 0, 0x1e),
        ("rug4_no_col",  1,  5, 1, {3: 0, 4: 1}, 0, HEAP_BASE + 0x3400, 0, 0x1e),
        ("null_x20",     1,  5, 1, {3: 1, 4: 0}, 1, 0,                  0, 0x1e),
        ("rot0_hit",     1,  5, 1, {3: 1, 4: 0}, 1, HEAP_BASE + 0x3400, 0, 0x1e),
        ("rot1_hit",     1,  5, 1, {3: 1, 4: 0}, 1, HEAP_BASE + 0x3400, 1, 0x1e),
        ("rot2_hit",     1,  5, 1, {3: 1, 4: 0}, 1, HEAP_BASE + 0x3400, 2, 0x1e),
        ("rot3_hit",     1,  5, 1, {3: 1, 4: 0}, 1, HEAP_BASE + 0x3400, 3, 0x1e),
        ("rot2_miss",    1,  5, 1, {3: 1, 4: 0}, 1, HEAP_BASE + 0x3400, 2, 0x07),
    ]
    for desc, ind, fid, d00, cb_map, b360, e610, rot, adf0 in a80_cases:
        r.w32(scene_obj + 0x244, ind)
        r.behavior = {
            "01f589e0_id": fid,
            "01f58d00_ret": d00,
            "01a9cb60_map": cb_map,
            "01aab360_ret": b360,
            "0116e610_ret": e610,
            "01aa99f0_ret": rot,
            "0118adf0_ret": adf0,
            "01ab3080_ret": 0x2E,
        }
        r.run_and_compare(
            ADDR_011578A0, "hle_game_011578a0",
            x_in=(HEAP_BASE + 0x2400, pos_va),
            check_x0=True,
            label=f"011578a0_{desc}",
        )
    print("  [PASS] W2.2 indoor terrain fast-paths (0x01fef6b0, 0x01880740, 0x01157ab0, 0x011578a0)")


def test_cluster_d_phase1_components(r: DualRunner):
    r.clear_heap()
    r.behavior = {}

    # --- Test 0x01069670: StateMachineComponent::calcPhase1 ---
    comp = HEAP_BASE + 0x10000
    target_obj = HEAP_BASE + 0x11000
    target_vtbl = HEAP_BASE + 0x11200
    r.w64(target_obj, target_vtbl)
    r.w64(target_vtbl + 0x20, STUB_PMF_VIRT)

    custom_dlg_vtbl = HEAP_BASE + 0x11300
    r.w64(custom_dlg_vtbl + 0x00, STUB_CUSTOM_DLG_INV)
    r.w64(custom_dlg_vtbl + 0x10, STUB_CUSTOM_DLG_BOUND)

    # Case 1: both delegates unbound
    r.w64(comp + 0x2c0, VTBL_DLG_UNBOUND)
    r.w64(comp + 0x2e0, VTBL_DLG_UNBOUND)
    r.run_and_compare(
        ADDR_01069670, "hle_game_01069670",
        x_in=(comp,), label="01069670_both_unbound",
    )

    # Case 2: delegate1 = bound direct PMF, delegate2 = bound virtual PMF
    r.w64(comp + 0x2c0, VTBL_DLG_BOUND)
    r.w64(comp + 0x2c8, target_obj)
    r.w64(comp + 0x2d0, STUB_PMF_DIRECT)
    r.w64(comp + 0x2d8, 0)  # direct, adj=0
    r.w64(comp + 0x2e0, VTBL_DLG_BOUND)
    r.w64(comp + 0x2e8, target_obj)
    r.w64(comp + 0x2f0, 0x20)  # virtual slot +0x20
    r.w64(comp + 0x2f8, 1)     # is_virt=1, adj=0
    r.run_and_compare(
        ADDR_01069670, "hle_game_01069670",
        x_in=(comp,), label="01069670_bound_direct_and_virt",
    )

    # Case 3: custom delegate vtable (bound=0 and bound=1)
    r.w64(comp + 0x2c0, custom_dlg_vtbl)
    r.w64(comp + 0x2e0, custom_dlg_vtbl)
    for b in (0, 1):
        r.behavior = {"custom_dlg_bound_ret": b}
        r.run_and_compare(
            ADDR_01069670, "hle_game_01069670",
            x_in=(comp,), label=f"01069670_custom_dlg_bound={b}",
        )

    # --- Test 0x01586800: Fish/ActorPhase1::calcPhase1 ---
    fish = HEAP_BASE + 0x12000
    p48  = HEAP_BASE + 0x13000
    p68  = HEAP_BASE + 0x13200
    fparam = HEAP_BASE + 0x14000
    fp_arr = HEAP_BASE + 0x14800
    fp_ent = HEAP_BASE + 0x14900
    r.w64(fish + 0x48, p48)
    r.w64(p48 + 0x68, p68)
    r.w32(p68 + 0x2b0, 0x11112222)
    r.w32(p68 + 0x2b4, 0x33334444)
    r.w32(p68 + 0x2b8, 0x55556666)
    r.w64(fish + 0x2c0, VTBL_DLG_UNBOUND)
    r.w64(fish + 0x2e0, VTBL_DLG_UNBOUND)
    r.w64(fparam + 0x6e0, fp_arr)
    r.w64(fp_arr + 2 * 8, fp_ent)
    r.w64(fp_ent, VTBL_PARAM_FLOAT)
    r.wf32(fp_ent + 0x24, 3.25)
    r.w32(fish + 0x304, 2)

    # Water + Ground setup for 0x01586910 / 0x0171da80
    gmgr_va = HEAP_BASE + 0x15000
    base_col = HEAP_BASE + 0x15400
    r.w64(r.r64(0x042d0de8), gmgr_va)
    r.w64(gmgr_va + 0xa0, base_col)
    r.w64(r.r64(0x042d71a0), 0)  # 0x01880740 -> 0
    fld_mgr = HEAP_BASE + 0x15800
    fld_sub = HEAP_BASE + 0x15900
    wctrl   = HEAP_BASE + 0x15c00
    w_p280  = HEAP_BASE + 0x15f00
    w_q     = HEAP_BASE + 0x16000
    r.w64(r.r64(0x042d0780), fld_mgr)
    r.w64(fld_mgr + 0x50, fld_sub)
    r.w64(fld_sub + 0x118, wctrl)
    r.w64(wctrl + 0x280, w_p280)
    r.w64(w_p280 + 8, w_q)
    r.w64(w_q + 0x428, VTBL_PARAM_FLOAT)
    r.wf32(w_q + 0x428 + 0x24, 14.0)
    r.w64(w_q + 0x3f8, VTBL_PARAM_FLOAT)
    r.wf32(w_q + 0x3f8 + 0x24, 2.5)

    fish_cases = [
        ("bit7_0_st5_skip",       0x01, 5, 3, 0, 1, wctrl),
        ("bit7_1_same_st_mode1",  0x81, 3, 3, 1, 1, wctrl),
        ("bit7_1_diff_st_mode0_a1", 0x83, 2, 4, 0, 1, wctrl),
        ("mode0_a5",              0x00, 2, 2, 0, 5, wctrl),
        ("mode0_a0c",             0x00, 2, 2, 0, 0xc, wctrl),
        ("mode0_a9",              0x00, 2, 2, 0, 9, wctrl),
        ("mode2_noop_y",          0x00, 2, 2, 2, 1, wctrl),
        ("wctrl_null",            0x00, 2, 2, 0, 1, 0),
    ]
    for desc, b300, cur_st, nxt_st, mode, attr, wc in fish_cases:
        r.w8(fish + 0x300, b300)
        r.w32(fish + 0x280, cur_st)
        r.w32(fish + 0x458, nxt_st)
        r.w32(fish + 0x460, mode)
        r.wf32(fish + 0x3c8, -99.0)
        r.wf32(fish + 0x390, -88.0)
        r.w64(fld_sub + 0x118, wc)
        r.behavior = {
            "015866e0_ret": fparam,
            "01172740_default": (f32_bits(10.5), attr),
            "01726150_ret": 19.75,
        }
        r.run_and_compare(
            ADDR_01586800, "hle_game_01586800",
            x_in=(fish,),
            mem_ranges=[(fish + 0x270, 0x200)],
            label=f"01586800_{desc}",
        )

    # --- Test 0x01bec1f0: Npc/PlayerBase::calcPhase1 ---
    npc   = HEAP_BASE + 0x20000
    p60   = HEAP_BASE + 0x21000
    p90   = HEAP_BASE + 0x27000
    p90_s = HEAP_BASE + 0x27400
    p2f8  = HEAP_BASE + 0x28000
    p5a0  = HEAP_BASE + 0x34000
    g_df0 = HEAP_BASE + 0x34200
    g_e18 = HEAP_BASE + 0x34300
    p60_vtbl = HEAP_BASE + 0x34400
    p90_vtbl = HEAP_BASE + 0x34500
    cust_npc_vtbl = HEAP_BASE + 0x34600

    r.w64(r.r64(0x042d0df0), g_df0)
    r.w64(r.r64(0x042d3e18), g_e18)
    r.w16(r.r64(0x042d7b20), 0x12)
    r.w64(p60_vtbl + 0x10, STUB_CUSTOM_P60_RTTI)
    r.w64(p90_vtbl + 0x10, STUB_CUSTOM_P90_RTTI)
    r.w64(cust_npc_vtbl + 0x170, STUB_CUSTOM_V170)
    r.w64(p60, p60_vtbl)
    r.w64(p90, p90_vtbl)
    r.w64(p90 + 0x278, p90_s)
    r.w32(npc + 0x230, 0x42)
    r.w64(npc + 0x310, HEAP_BASE + 0x34800)

    # Ensure guards initialized first, then test cold guards too
    g620, g6d90 = r.r64(0x042d2620), r.r64(0x042d6d90)

    bec_cases = [
        # (desc, vtbl, f5ac, df0_50, has_p60, b4a90, b8f9, has_p2f8, ab41, ab42, c79_50, has_p90, cold_g, beh)
        ("std_fast_all",   VTBL_NPC_BASE, 0x0, 0, True,  1, 2, True,  0x10, 0x00, 0, True,  False, {"01be66d0_ret": 1, "p60_rtti_ret": 1, "p90_rtti_ret": 1}),
        ("cold_guards",    VTBL_NPC_BASE, 0x8, 0, True,  0, 0, True,  0x00, 0x02, 0, True,  True,  {"p60_rtti_ret": 1, "p90_rtti_ret": 1}),
        ("null_p2f8_slow", VTBL_NPC_BASE, 0x8, 1, False, 0, 0, False, 0x00, 0x00, 1, True,  False, {"01cc1b00_ret": 0, "01cc18c0_ret": 1, "p90_rtti_ret": 1}),
        ("early_exit_295", VTBL_NPC_BASE, 0x8, 1, False, 0, 0, True,  0x00, 0x00, 0, False, False, {"01cc1b00_ret": 0, "01cc18c0_ret": 0}),
        ("custom_v170",    cust_npc_vtbl, 0x0, 1, True,  1, 0, True,  0x00, 0x00, 0, True,  False, {"custom_v170_seq": [1, 0, 0, 1], "01be66d0_ret": 0, "01cc18c0_ret": 1, "p60_rtti_ret": 1, "p90_rtti_ret": 1}),
    ]
    for desc, vt, f5ac, df50, hp60, b4a, b8f, hp2f8, ab41, ab42, c50, hp90, cg, beh in bec_cases:
        r.w64(npc, vt)
        r.w32(npc + 0x5ac, f5ac)
        r.w32(g_df0 + 0x50, df50)
        r.w64(npc + 0x60, p60 if hp60 else 0)
        r.w8(p60 + 0x4a90, b4a)
        r.w8(p60 + 0x8f9, b8f)
        r.w64(npc + 0x2f8, p2f8 if hp2f8 else 0)
        r.w8(p2f8 + 0xab41, ab41)
        r.w8(p2f8 + 0xab42, ab42)
        r.w32(npc + 0x450 + 0x50, c50)
        r.w16(npc + 0x450 + 0x14e, 0x1234)
        r.w64(npc + 0x5a0, p5a0)
        r.w64(npc + 0x90, p90 if hp90 else 0)
        r.w32(p90_s + 0x40, 0x999)
        r.w8(g620, 0 if cg else 1)
        r.w8(g6d90, 0 if cg else 1)
        r.behavior = beh
        r.run_and_compare(
            ADDR_01BEC1F0, "hle_game_01bec1f0",
            x_in=(npc,),
            mem_ranges=[
                (npc + 0x450, 0x170),
                (p90_s + 0x40, 4),
                (g620, 4),
                (g6d90, 4),
            ],
            label=f"01bec1f0_{desc}",
        )

    # --- Test 0x01da93c0: PlayerBase::calcPhase1 ---
    pl   = HEAP_BASE + 0x36000
    pl60 = HEAP_BASE + 0x38000
    pl890 = HEAP_BASE + 0x38900
    pl68 = HEAP_BASE + 0x39000
    r.w64(pl + 0x60, pl60)
    r.w64(pl + 0x68, pl68)
    r.w64(r.r64(0x042d3e00), HEAP_BASE + 0x39500)
    r.behavior = {}

    da_cases = [
        ("p890_null",      0,     0, 0),
        ("a6_0_skip",      pl890, 0, 0),
        ("a6_1_ac_1_skip", pl890, 1, 1),
        ("a6_1_ac_0_run",  pl890, 1, 0),
    ]
    for desc, p8, a6, ac in da_cases:
        r.w64(pl60 + 0x890, p8)
        if p8:
            r.w8(p8 + 0xa6, a6)
            r.w8(p8 + 0xac, ac)
        r.run_and_compare(
            ADDR_01DA93C0, "hle_game_01da93c0",
            x_in=(pl,), label=f"01da93c0_{desc}",
        )

    print("  [PASS] Cluster D Phase-1 components (0x01069670, 0x01586800, 0x01bec1f0, 0x01da93c0)")


def test_cs_alias_forwarders(lib):
    """Verify 0x029a2a80 and 0x029a2a90 forward x0 intact to CS lock/unlock."""
    seen = []

    def cb(cpu_ptr, addr):
        seen.append((addr, int(cpu_ptr.contents.x[0])))

    cb_ref = GUEST_CALL_CB(cb)
    lib.test_set_guest_callback(cb_ref)
    cpu = Cpu()
    cpu.x[0] = 0x06401238
    lib.hle_game_029a2a80(ctypes.byref(cpu))
    cpu.x[0] = 0x06401238
    lib.hle_game_029a2a90(ctypes.byref(cpu))
    assert seen == [(0x029a2a80, 0x06401238), (0x029a2a90, 0x06401238)], f"Bad CS forward: {seen}"
    print("  [PASS] CS lock/unlock aliases (0x029a2a80, 0x029a2a90)")


def test_field_rw_lock_multithreaded():
    """Compile game_hot_hle_t19_p1.c with -DT19_FIELD_RW_TEST and run unit + 4-thread stress tests."""
    harness_c = r"""
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cpu.h"

extern void t19_field_rw_reset_for_test(void);
extern int  t19_field_rw_read_lock(Cpu *c, uint32_t cs_va);
extern void t19_field_rw_read_unlock(Cpu *c, uint32_t cs_va, int mode);
extern void hle_game_029a2a80(Cpu *c);
extern void hle_game_029a2a90(Cpu *c);

void guest_call(Cpu *c, uint64_t addr) { (void)c; (void)addr; }

static pthread_mutex_t g_cs_mtx;
static volatile uint32_t g_cs_lock_calls = 0;
static volatile uint32_t g_cs_unlock_calls = 0;

void hle_sead_cs_lock(Cpu *c) {
    (void)c;
    pthread_mutex_lock(&g_cs_mtx);
    __atomic_fetch_add(&g_cs_lock_calls, 1u, __ATOMIC_RELAXED);
}

void hle_sead_cs_unlock(Cpu *c) {
    (void)c;
    __atomic_fetch_add(&g_cs_unlock_calls, 1u, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&g_cs_mtx);
}

void wiiu_thread_yield(void) {
    sched_yield();
}

static uint8_t *g_mem = NULL;
static const uint32_t FIELD_MAP_VA = 0x04500000u;
static const uint32_t FIELD_CS_VA  = 0x04500030u; // fm + 0x28 + 0x08
static const uint32_t OTHER_CS_VA  = 0x04502000u;

static volatile uint32_t g_seq_a = 0;
static volatile uint32_t g_seq_b = 0;
static volatile uint32_t g_torn  = 0;
static volatile uint32_t g_fast_reads = 0;
static volatile int      g_stop = 0;

static void init_guest_mem(void) {
    // 0x042d0de8 -> 0x043728b0 -> FIELD_MAP_VA
    uint32_t slot_va = 0x043728b0u;
    memcpy(g_mem + 0x042d0de8u, &slot_va, 4);
    memcpy(g_mem + slot_va, &FIELD_MAP_VA, 4);
}

static void *reader_thread(void *arg) {
    int tid = (int)(intptr_t)arg;
    Cpu cpu;
    memset(&cpu, 0, sizeof cpu);
    cpu.mem = g_mem;

    for (uint32_t i = 0; i < 150000u; i++) {
        if ((i & 3u) == 0u) {
            // Non-HLE reader via 0x029a2a80/0x029a2a90 (0x011573e0 LRs)
            cpu.x[0] = FIELD_CS_VA;
            cpu.x[30] = 0x01157450ull;
            hle_game_029a2a80(&cpu);
            uint32_t a = __atomic_load_n(&g_seq_a, __ATOMIC_ACQUIRE);
            uint32_t b = __atomic_load_n(&g_seq_b, __ATOMIC_ACQUIRE);
            if (a != b) __atomic_fetch_add(&g_torn, 1u, __ATOMIC_RELAXED);
            cpu.x[0] = FIELD_CS_VA;
            cpu.x[30] = 0x01157614ull;
            hle_game_029a2a90(&cpu);
        } else {
            // HLE fast reader (with occasional nested reader-in-reader!)
            int m1 = t19_field_rw_read_lock(&cpu, FIELD_CS_VA);
            if (m1 > 0) __atomic_fetch_add(&g_fast_reads, 1u, __ATOMIC_RELAXED);
            if ((i & 7u) == (uint32_t)(tid & 7)) {
                int m2 = t19_field_rw_read_lock(&cpu, FIELD_CS_VA);
                uint32_t a2 = __atomic_load_n(&g_seq_a, __ATOMIC_ACQUIRE);
                uint32_t b2 = __atomic_load_n(&g_seq_b, __ATOMIC_ACQUIRE);
                if (a2 != b2) __atomic_fetch_add(&g_torn, 1u, __ATOMIC_RELAXED);
                t19_field_rw_read_unlock(&cpu, FIELD_CS_VA, m2);
            }
            uint32_t a = __atomic_load_n(&g_seq_a, __ATOMIC_ACQUIRE);
            uint32_t b = __atomic_load_n(&g_seq_b, __ATOMIC_ACQUIRE);
            if (a != b) __atomic_fetch_add(&g_torn, 1u, __ATOMIC_RELAXED);
            t19_field_rw_read_unlock(&cpu, FIELD_CS_VA, m1);
        }
    }
    return NULL;
}

static void *writer_thread(void *arg) {
    (void)arg;
    Cpu cpu;
    memset(&cpu, 0, sizeof cpu);
    cpu.mem = g_mem;

    for (uint32_t i = 0; i < 15000u && !__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE); i++) {
        // Real writer lock LR (0x011570a8) + tail-call unlock LR (0x0118690c)
        cpu.x[0] = FIELD_CS_VA;
        cpu.x[30] = 0x011570a8ull;
        hle_game_029a2a80(&cpu);

        uint32_t next = g_seq_a + 1u;
        __atomic_store_n(&g_seq_a, next, __ATOMIC_RELEASE);
        // Deliberate window where seq_a != seq_b: any concurrent reader MUST NOT observe this!
        for (volatile int k = 0; k < 16; k++) {}
        // Also exercise nested reader inside writer on same thread!
        if ((i & 63u) == 0u) {
            int rm = t19_field_rw_read_lock(&cpu, FIELD_CS_VA);
            assert(rm == 0);
            t19_field_rw_read_unlock(&cpu, FIELD_CS_VA, rm);
        }
        __atomic_store_n(&g_seq_b, next, __ATOMIC_RELEASE);

        cpu.x[0] = FIELD_CS_VA;
        cpu.x[30] = 0x0118690cull;
        hle_game_029a2a90(&cpu);
    }
    return NULL;
}

int main(void) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_cs_mtx, &attr);

    g_mem = (uint8_t *)calloc(1, 0x04600000u);
    assert(g_mem != NULL);
    init_guest_mem();
    t19_field_rw_reset_for_test();

    // Unit test 1: Uncontended fast reader -> 0 CS mutex calls!
    Cpu c0;
    memset(&c0, 0, sizeof c0);
    c0.mem = g_mem;
    int m1 = t19_field_rw_read_lock(&c0, FIELD_CS_VA);
    int m2 = t19_field_rw_read_lock(&c0, FIELD_CS_VA);
    assert(m1 > 0 && m2 == m1);
    t19_field_rw_read_unlock(&c0, FIELD_CS_VA, m2);
    t19_field_rw_read_unlock(&c0, FIELD_CS_VA, m1);
    // Non-HLE reader via 0x029a2a80/90 -> also 0 CS mutex calls!
    c0.x[0] = FIELD_CS_VA; c0.x[30] = 0x01157450ull; hle_game_029a2a80(&c0);
    c0.x[0] = FIELD_CS_VA; c0.x[30] = 0x01157614ull; hle_game_029a2a90(&c0);
    assert(g_cs_lock_calls == 0u && g_cs_unlock_calls == 0u);

    // Unit test 2: Unrelated CS passes straight to hle_sead_cs_lock/unlock
    c0.x[0] = OTHER_CS_VA; c0.x[30] = 0x024f108cull; hle_game_029a2a80(&c0);
    c0.x[0] = OTHER_CS_VA; c0.x[30] = 0x024f10a0ull; hle_game_029a2a90(&c0);
    assert(g_cs_lock_calls == 1u && g_cs_unlock_calls == 1u);

    // Unit test 3: Recursive writer + nested reader inside writer
    c0.x[0] = FIELD_CS_VA; c0.x[30] = 0x01156e88ull; hle_game_029a2a80(&c0);
    c0.x[0] = FIELD_CS_VA; c0.x[30] = 0x011570a8ull; hle_game_029a2a80(&c0);
    int rm = t19_field_rw_read_lock(&c0, FIELD_CS_VA);
    assert(rm == 0);
    t19_field_rw_read_unlock(&c0, FIELD_CS_VA, rm);
    c0.x[0] = FIELD_CS_VA; c0.x[30] = 0x0118690cull; hle_game_029a2a90(&c0);
    c0.x[0] = FIELD_CS_VA; c0.x[30] = 0x01156eacull; hle_game_029a2a90(&c0);
    assert(g_cs_lock_calls == 3u && g_cs_unlock_calls == 3u);

    // Stress test: 3 concurrent readers (450k reads) + 1 concurrent writer (15k writes)
    t19_field_rw_reset_for_test();
    pthread_t rt[3], wt;
    pthread_create(&wt, NULL, writer_thread, NULL);
    for (int i = 0; i < 3; i++) {
        pthread_create(&rt[i], NULL, reader_thread, (void *)(intptr_t)i);
    }
    for (int i = 0; i < 3; i++) {
        pthread_join(rt[i], NULL);
    }
    __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
    pthread_join(wt, NULL);

    assert(g_torn == 0u);
    assert(g_fast_reads > 100000u);
    printf("  [PASS] FieldRwLock unit + 4-thread stress (450k reads, %u fast, %u writes, 0 torn)\n",
           g_fast_reads, g_seq_b);
    free(g_mem);
    return 0;
}
"""
    with tempfile.TemporaryDirectory(prefix="t19_rw_test_") as td:
        hpath = Path(td) / "rw_test.c"
        binpath = Path(td) / "rw_test"
        hpath.write_text(harness_c)
        cmd = [
            "cc", "-O2", "-ffp-contract=off", "-pthread",
            "-DGAME_HOT_HLE_STANDALONE", "-DT19_FIELD_RW_TEST",
            f"-I{ROOT / 'runtime' / 'include'}",
            str(ROOT / "runtime" / "hle" / "game_hot_hle_t19_p1.c"),
            str(hpath), "-lm", "-o", str(binpath),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(binpath)], check=True)


def test_wave_j_b4a_distant_fish_throttle():
    """Wave J J2-B.4a: Distant/off-screen Fish water-elevation 10 Hz cadence unit tests."""
    harness_c = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"

extern void hle_game_01586800(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

static uint32_t g_gov_level = 0u;
static bool     g_dense = false;
static bool     g_should_throttle = false;
static uint32_t g_throttle_calls = 0u;
static uint32_t g_water_calls = 0u;
static uint32_t g_delegate_calls = 0u;
static float    g_last_px = 0.0f, g_last_pz = 0.0f;

uint32_t acnh_perf_cpu_gov_level(void) { return g_gov_level; }
bool     acnh_perf_dense_island_active(void) { return g_dense; }
bool     acnh_perf_should_throttle_distant_fish(
    const uint8_t *mem, uint32_t actor_va, float px, float pz) {
    (void)mem; (void)actor_va;
    g_throttle_calls++;
    g_last_px = px;
    g_last_pz = pz;
    return g_should_throttle;
}

void guest_call(Cpu *c, uint64_t addr) {
    if (addr == 0x015866e0ull) {
        g_water_calls++;
        c->x[0] = 0x06414000ull;
    } else if (addr == 0x00810000ull) {
        g_delegate_calls++;
    } else if (addr == 0x01172740ull) {
        le_stf32(c->v[0].b, 10.0f);
    }
}

static void run_case(uint8_t *mem, uint32_t fish, uint32_t st280,
                     uint32_t gov, bool dense, bool throttle_ret,
                     uint32_t exp_water, uint32_t exp_throttle_q) {
    g_gov_level = gov;
    g_dense = dense;
    g_should_throttle = throttle_ret;
    g_throttle_calls = 0u;
    g_water_calls = 0u;
    g_delegate_calls = 0u;

    le_st32(mem + fish + 0x280u, st280);
    le_st32(mem + fish + 0x398u, 0u);
    le_st32(mem + fish + 0x39cu, 0u);
    le_st32(mem + fish + 0x3a0u, 0u);

    Cpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.mem = mem;
    cpu.sp  = 0x06318000ull;
    cpu.x[0] = (uint64_t)fish;
    hle_game_01586800(&cpu);

    assert(g_water_calls == exp_water);
    assert(g_throttle_calls == exp_throttle_q);
    // Rotation sync & StateMachine delegate MUST ALWAYS execute even when water raycast is throttled!
    assert(le_ld32(mem + fish + 0x398u) == 0x11112222u);
    assert(le_ld32(mem + fish + 0x39cu) == 0x33334444u);
    assert(le_ld32(mem + fish + 0x3a0u) == 0x55556666u);
    assert(g_delegate_calls == 1u);
}

int main(void) {
    uint8_t *mem = (uint8_t *)calloc(1, 0x06500000u);
    assert(mem != NULL);
    g_guest_base = mem;

    uint32_t fish   = 0x06412000u;
    uint32_t p48    = 0x06413000u;
    uint32_t p68    = 0x06413200u;
    uint32_t fparam = 0x06414000u;
    uint32_t fp_arr = 0x06414800u;
    uint32_t fp_ent = 0x06414900u;
    uint32_t gmgr   = 0x06415000u;
    uint32_t fld_m  = 0x06415800u;
    uint32_t fld_s  = 0x06415900u;
    uint32_t wctrl  = 0x06415c00u;
    uint32_t wp280  = 0x06415f00u;
    uint32_t wq     = 0x06416000u;

    le_st64(mem + 0x042d0de8u, 0x06417000u);
    le_st64(mem + 0x06417000u, gmgr);
    le_st64(mem + 0x042d0780u, 0x06417008u);
    le_st64(mem + 0x06417008u, fld_m);
    le_st64(mem + fld_m + 0x50u, fld_s);
    le_st64(mem + fld_s + 0x118u, wctrl);
    le_st64(mem + wctrl + 0x280u, wp280);
    le_st64(mem + wp280 + 8u, wq);
    le_st64(mem + wq + 0x428u, 0x04127a10ull);
    le_stf32(mem + wq + 0x428u + 0x24u, 14.0f);

    le_st64(mem + fish + 0x48u, p48);
    le_st64(mem + p48 + 0x68u, p68);
    le_st32(mem + p68 + 0x2b0u, 0x11112222u);
    le_st32(mem + p68 + 0x2b4u, 0x33334444u);
    le_st32(mem + p68 + 0x2b8u, 0x55556666u);
    le_stf32(mem + fish + 0x38cu, 123.5f);
    le_stf32(mem + fish + 0x394u, -45.25f);
    le_st32(mem + fish + 0x460u, 1u);
    le_st32(mem + fish + 0x304u, 0u);
    // Bound delegate1 -> 0x00810000, unbound delegate2 (populate vtables in calloc arena)
    le_st64(mem + 0x0401fd20u + 0x00u, 0x01032490ull);
    le_st64(mem + 0x0401fd20u + 0x10u, 0x0100a7c0ull);
    le_st64(mem + 0x0401dfb0u + 0x10u, 0x010219e0ull);
    le_st64(mem + fish + 0x2c0u, 0x0401fd20ull);
    le_st64(mem + fish + 0x2c8u, fish);
    le_st64(mem + fish + 0x2d0u, 0x00810000ull);
    le_st64(mem + fish + 0x2d8u, 0ull);
    le_st64(mem + fish + 0x2e0u, 0x0401dfb0ull);

    le_st64(mem + fparam + 0x6e0u, fp_arr);
    le_st64(mem + fp_arr, fp_ent);
    le_st64(mem + fp_ent, 0x04127a10ull);
    le_stf32(mem + fp_ent + 0x24u, 2.5f);

    // 1. gov < 2 -> NEVER throttled
    run_case(mem, fish, 0u, 1u, true,  true,  1u, 0u);
    // 2. dense == false -> NEVER throttled
    run_case(mem, fish, 1u, 2u, false, true,  1u, 0u);
    // 3. active fishing state (st280 == 2,3,4: biting/hooked/scared) -> NEVER throttled
    run_case(mem, fish, 2u, 3u, true,  true,  1u, 0u);
    run_case(mem, fish, 3u, 3u, true,  true,  1u, 0u);
    run_case(mem, fish, 4u, 3u, true,  true,  1u, 0u);
    // 4. nearby on-screen fish (hook returns false) -> runs full 30 Hz water raycast
    run_case(mem, fish, 1u, 2u, true,  false, 1u, 1u);
    assert(g_last_px == 123.5f && g_last_pz == -45.25f);
    // 5. distant/off-screen idle fish (st280 <= 1, gov >= 2, dense, hook returns true) -> skips water raycast!
    run_case(mem, fish, 0u, 2u, true,  true,  0u, 1u);
    run_case(mem, fish, 1u, 3u, true,  true,  0u, 1u);

    printf("  [PASS] Wave J J2-B.4a distant fish 10 Hz cadence (8/8 guard & throttle cases)\n");
    free(mem);
    return 0;
}
"""
    with tempfile.TemporaryDirectory(prefix="t19_wavej_test_") as td:
        hpath = Path(td) / "wavej_fish.c"
        binpath = Path(td) / "wavej_fish"
        hpath.write_text(harness_c)
        cmd = [
            "cc", "-O2", "-ffp-contract=off",
            "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-unused-function",
            "-DGAME_HOT_HLE_STANDALONE", "-DGAME_HOT_HLE_TEST_WAVE_J_HOOKS=1",
            f"-I{ROOT / 'runtime' / 'include'}",
            str(ROOT / "runtime" / "hle" / "game_hot_hle_t19_p1.c"),
            str(hpath), "-lm", "-o", str(binpath),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(binpath)], check=True)


def main():
    print("Building standalone host shared library for runtime/hle/game_hot_hle_t19_p1.c ...")
    tmp, lib = build_c_lib()
    try:
        print("Loading ACNH v1.0.0 main NSO ...")
        main_img = load_main_image()
        runner = DualRunner(main_img, lib)

        test_cluster_c_leaves(runner)
        test_cluster_b_rtti_and_params(runner)
        test_cluster_a_terrain_height(runner)
        test_w2_2_indoor_terrain_fastpaths(runner)
        test_cluster_d_phase1_components(runner)
        test_cs_alias_forwarders(lib)
        test_field_rw_lock_multithreaded()
        test_wave_j_b4a_distant_fish_throttle()

        print("\nALL 17 TIER-19 PHASE-1 HLE DIFFERENTIAL TESTS + FIELD RW-LOCK + WAVE J J2-B.4a PASSED!")
    finally:
        tmp.cleanup()


if __name__ == "__main__":
    main()
