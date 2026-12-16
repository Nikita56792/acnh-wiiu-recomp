#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t23_world.c (Tier-23 World / Scene-Manager / Grid / FieldCol HLEs):

  Group 1 — 32-Manager Pre/Post-Tick Loops & Hot Leaf Manager Virtual Methods:
    1. 0x01794d70: SceneManager::preTick (32-slot vtable[+0x30] loop)
    2. 0x01794dc0: SceneManager::postTick (32-slot vtable[+0x38] loop)
    3. 0x0176ad10: Manager slot 5 pre-tick (inlines 0x01794f30)
    4. 0x01739d70: Manager slot 8 pre-tick
    5. 0x01684780: Manager slot 10 pre-tick
    6. 0x0173c520: Manager slot 7 post-tick (inlines 0x01795ae0)
    7. 0x01719a00: Manager slot 19 post-tick
    8. 0x0173fae0: Manager slot 9 post-tick (inlines 0x029904f0)

  Group 2 — Field/Terrain/Object Visibility & Grid Query + Leaf Callees:
    9. 0x02653ec0: Field/Terrain/Object visibility & grid query
   10. 0x026500d0: Grid/visibility helper
   11. 0x026566b0: Visibility stack context ctor
   12. 0x0264ec50: Visibility init-once guard
   13. 0x026475e0: Grid handle getter (inlines 0x02649c80)
   14. 0x0264f4e0: Grid update dispatch guard
   15. 0x02655ce0: State-5 finalize helper A
   16. 0x0264ad00: State-5 finalize helper B
   17. 0x02c57340: State-5 finalize leaf A (inlines 0x02c56a80)
   18. 0x02c57390: State-5 finalize leaf B (inlines 0x02c56a80)

  Group 3 — FieldRenderCache / Player Ground-Collision Update + Pure FP Leaf:
   19. 0x01158680: FieldCollisionCtx::resetAndComputeBounds
   20. 0x011549b0: FieldRenderCache / Player ground-collision update

Unicorn runs the REAL unstubbed ARM64 machine code from ACNH v1.0.0 `main` NSO
(including all 24 NO-OP RET functions, 0x01713330->0x02650550, 0x01794f30, 0x01795ae0,
0x029904f0, 0x02990780, 0x010019c0, 0x02649c80, 0x026566b0, 0x026566e0, 0x02c56a80,
and 0x01158680). Asserts 0 RAM diffs, 0 ULP float diffs, exact return values, exact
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
    UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
    UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
    UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
    UC_ARM64_REG_SP, UC_ARM64_REG_CPACR_EL1,
    UC_ARM64_REG_Q0,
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

# Real guest functions under test (20)
ADDR_01794D70 = 0x01794d70
ADDR_01794DC0 = 0x01794dc0
ADDR_0176AD10 = 0x0176ad10
ADDR_01739D70 = 0x01739d70
ADDR_01684780 = 0x01684780
ADDR_0173C520 = 0x0173c520
ADDR_01719A00 = 0x01719a00
ADDR_0173FAE0 = 0x0173fae0
ADDR_02653EC0 = 0x02653ec0
ADDR_026500D0 = 0x026500d0
ADDR_026566B0 = 0x026566b0
ADDR_0264EC50 = 0x0264ec50
ADDR_026475E0 = 0x026475e0
ADDR_0264F4E0 = 0x0264f4e0
ADDR_02655CE0 = 0x02655ce0
ADDR_0264AD00 = 0x0264ad00
ADDR_02C57340 = 0x02c57340
ADDR_02C57390 = 0x02c57390
ADDR_01158680 = 0x01158680
ADDR_011549B0 = 0x011549b0

# External callees stubbed symmetrically in Unicorn & C standalone harness
ADDR_MEMCPY   = 0x0320e430
ADDR_SQRTF    = 0x0320e570
ADDR_017998D0 = 0x017998d0
ADDR_01684030 = 0x01684030
ADDR_02AB8440 = 0x02ab8440
ADDR_02AB8640 = 0x02ab8640
ADDR_010D1E00 = 0x010d1e00
ADDR_02655410 = 0x02655410
ADDR_0264A440 = 0x0264a440
ADDR_0264EC90 = 0x0264ec90
ADDR_02656700 = 0x02656700
ADDR_0264D8F0 = 0x0264d8f0
ADDR_02C55260 = 0x02c55260
ADDR_01158620 = 0x01158620
ADDR_0115F290 = 0x0115f290
ADDR_011573E0 = 0x011573e0

# Custom virtual / function-pointer stubs
STUB_MGR_ACTIVE_A = STUB_BASE + 0x000
STUB_MGR_ACTIVE_B = STUB_BASE + 0x010
STUB_MGR_MUTATE   = STUB_BASE + 0x020
STUB_SAFESTR_V18  = STUB_BASE + 0x030
STUB_EC50_V28     = STUB_BASE + 0x040
STUB_C56A80_V20   = STUB_BASE + 0x050
STUB_C57390_V28   = STUB_BASE + 0x060
STUB_P68_E8       = STUB_BASE + 0x070
STUB_DELEG1_10    = STUB_BASE + 0x080
STUB_DELEG1_00    = STUB_BASE + 0x090
STUB_DELEG2_10    = STUB_BASE + 0x0A0
STUB_DELEG2_00    = STUB_BASE + 0x0B0
STUB_MOVER_128    = STUB_BASE + 0x0C0
STUB_MOVER_130    = STUB_BASE + 0x0D0
STUB_MOVER_138    = STUB_BASE + 0x0E0

PRETICK_NOOPS = [
    0x01661880, 0x01663650, 0x0167f060, 0x016805c0,
    0x0168e5d0, 0x017199f0, 0x0171bc20, 0x0173b310,
    0x0173b850, 0x01764aa0, 0x0176a640, 0x01793750,
]

POSTTICK_NOOPS = [
    0x01661890, 0x01663660, 0x01672450, 0x0167d190,
    0x0167f070, 0x016805d0, 0x01684860, 0x016909a0,
    0x01713330, 0x0171bc30, 0x017348c0, 0x0173b860,
    0x01764ab0, 0x0176a650, 0x0176ad60,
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
    "hle_game_01794d70",
    "hle_game_01794dc0",
    "hle_game_0176ad10",
    "hle_game_01739d70",
    "hle_game_01684780",
    "hle_game_0173c520",
    "hle_game_01719a00",
    "hle_game_0173fae0",
    "hle_game_02653ec0",
    "hle_game_026500d0",
    "hle_game_026566b0",
    "hle_game_0264ec50",
    "hle_game_026475e0",
    "hle_game_0264f4e0",
    "hle_game_02655ce0",
    "hle_game_0264ad00",
    "hle_game_02c57340",
    "hle_game_02c57390",
    "hle_game_01158680",
    "hle_game_011549b0",
]


def build_c_lib():
    tmp = tempfile.TemporaryDirectory(prefix="t23_world_test_")
    harness_c = Path(tmp.name) / "harness.c"
    harness_c.write_text(HARNESS_C)
    so_path = Path(tmp.name) / "libt23world.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(harness_c),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t23_world.c"),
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
            STUB_MGR_ACTIVE_A, STUB_MGR_ACTIVE_B, STUB_MGR_MUTATE,
            STUB_SAFESTR_V18, STUB_EC50_V28, STUB_C56A80_V20, STUB_C57390_V28,
            STUB_P68_E8, STUB_DELEG1_10, STUB_DELEG1_00, STUB_DELEG2_10, STUB_DELEG2_00,
            STUB_MOVER_128, STUB_MOVER_130, STUB_MOVER_138,
        ]
        for s in custom_stubs:
            self.uc.mem_write(s, ARM64_RET_INSN)

        main_map_sz = max((len(main_img) + 0xFFF) & ~0xFFF, 0x04000000)
        self.uc.mem_map(MAIN_BASE, main_map_sz, UC_PROT_ALL)
        self.uc.mem_write(MAIN_BASE, main_img)

        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        self.ext_stubs = [
            ADDR_MEMCPY, ADDR_SQRTF,
            ADDR_017998D0, ADDR_01684030, ADDR_02AB8440, ADDR_02AB8640, ADDR_010D1E00,
            ADDR_02655410, ADDR_0264A440, ADDR_0264EC90, ADDR_02656700, ADDR_0264D8F0,
            ADDR_02C55260, ADDR_01158620, ADDR_0115F290, ADDR_011573E0,
        ]
        for a in self.ext_stubs:
            self.uc.mem_write(a, ARM64_RET_INSN)

        self.stub_addrs = set(self.ext_stubs) | set(custom_stubs)
        self.uc_log = []
        self.c_log = []
        self.handler = None
        self._saved_insns = {}

        self.uc.hook_add(UC_HOOK_CODE, self._uc_hook)
        self._c_cb = GUEST_CALL_CB(self._c_hook)
        self.lib.test_set_guest_callback(self._c_cb)

    def patch_temp_stub(self, addr: int):
        orig = bytes(self.uc.mem_read(addr, 4))
        self._saved_insns[addr] = orig
        self.uc.mem_write(addr, ARM64_RET_INSN)
        self.uc.ctl_flush_tb()
        self.stub_addrs.add(addr)

    def unpatch_temp_stub(self, addr: int):
        orig = self._saved_insns.pop(addr)
        self.uc.mem_write(addr, orig)
        self.uc.ctl_flush_tb()
        self.stub_addrs.discard(addr)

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
        if self.handler is not None:
            self.handler("c", cpu_ptr.contents, addr, self.c_log)

    def reset_mem(self, extra_writes=None):
        zeros_heap = bytes(HEAP_SIZE)
        zeros_stack = bytes(STACK_SIZE)
        self.uc.mem_write(HEAP_BASE, zeros_heap)
        self.uc.mem_write(STACK_BASE, zeros_stack)
        ctypes.memset(self.c_arena_ptr + HEAP_BASE, 0, HEAP_SIZE)
        ctypes.memset(self.c_arena_ptr + STACK_BASE, 0, STACK_SIZE)
        if extra_writes:
            for addr, data in extra_writes:
                self.w_bytes(addr, data)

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

    def r_u64_both(self, addr: int):
        b_uc = bytes(self.uc.mem_read(addr, 8))
        b_c = ctypes.string_at(self.c_arena_ptr + addr, 8)
        assert b_uc == b_c
        return struct.unpack("<Q", b_uc)[0]

    def read_both(self, kind, ctx, addr, n):
        if kind == "uc":
            return bytes(ctx.mem_read(addr, n))
        return ctypes.string_at(self.c_arena_ptr + addr, n)

    def write_both(self, kind, ctx, addr, data: bytes):
        if kind == "uc":
            ctx.mem_write(addr, data)
        else:
            ctypes.memmove(self.c_arena_ptr + addr, data, len(data))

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

    def get_s0_bits(self, kind, ctx):
        if kind == "uc":
            q = ctx.reg_read(UC_ARM64_REG_Q0)
            return q & 0xFFFFFFFF
        return struct.unpack("<I", bytes(ctx.v[0].b[:4]))[0]

    def set_s0_bits(self, kind, ctx, u32):
        u32 &= 0xFFFFFFFF
        if kind == "uc":
            ctx.reg_write(UC_ARM64_REG_Q0, u32)
        else:
            b = struct.pack("<I", u32) + b"\x00" * 12
            for i in range(16):
                ctx.v[0].b[i] = b[i]

    def run_and_compare(
        self,
        guest_addr: int,
        c_fn_name: str,
        x_regs: dict,
        check_ret_x0: bool = False,
        check_ret_w0: bool = False,
        check_mem_ranges=None,
        handler=None,
        tag: str = "",
    ):
        self.uc_log = []
        self.c_log = []
        self.handler = handler

        init_sp = STACK_BASE + STACK_SIZE - 0x1000
        # Callee-saved sentinels
        sentinels_x = {
            19: 0x1111222233334419,
            20: 0x1111222233334420,
            21: 0x1111222233334421,
            22: 0x1111222233334422,
            23: 0x1111222233334423,
            24: 0x1111222233334424,
            25: 0x1111222233334425,
            26: 0x1111222233334426,
            27: 0x1111222233334427,
            28: 0x1111222233334428,
            29: 0x1111222233334429,
            30: RET_LR,
        }
        sentinels_q = {
            8:  0x0102030405060708090A0B0C0D0E0F08,
            9:  0x0102030405060708090A0B0C0D0E0F09,
            10: 0x0102030405060708090A0B0C0D0E0F0A,
            11: 0x0102030405060708090A0B0C0D0E0F0B,
            12: 0x0102030405060708090A0B0C0D0E0F0C,
            13: 0x0102030405060708090A0B0C0D0E0F0D,
            14: 0x0102030405060708090A0B0C0D0E0F0E,
            15: 0x0102030405060708090A0B0C0D0E0F0F,
        }

        # Setup Unicorn
        self.uc.reg_write(UC_ARM64_REG_SP, init_sp)
        for r in range(8):
            self.uc.reg_write(UC_ARM64_REG_X0 + r, x_regs.get(r, 0))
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
        for r, val in sentinels_x.items():
            self.uc.reg_write(uc_cs_map[r], val)
        for q, val in sentinels_q.items():
            self.uc.reg_write(uc_q_map[q], val)

        # Setup C Cpu
        cpu = Cpu()
        cpu.sp = init_sp
        cpu.mem = self.c_arena_ptr
        for r in range(8):
            cpu.x[r] = x_regs.get(r, 0)
        for r, val in sentinels_x.items():
            cpu.x[r] = val
        for q, val in sentinels_q.items():
            qb = q_to_bytes(val)
            for i in range(16):
                cpu.v[q].b[i] = qb[i]

        # Run Unicorn
        self.uc.emu_start(guest_addr, RET_LR)

        # Run C HLE
        c_fn = getattr(self.lib, c_fn_name)
        c_fn(ctypes.byref(cpu))

        # Check SP & callee-saved registers
        uc_sp = self.uc.reg_read(UC_ARM64_REG_SP)
        assert uc_sp == init_sp and cpu.sp == init_sp, f"[{tag}] SP mismatch: uc={hex(uc_sp)} c={hex(cpu.sp)}"
        for r, exp in sentinels_x.items():
            uc_v = self.uc.reg_read(uc_cs_map[r])
            c_v  = int(cpu.x[r])
            assert uc_v == exp and c_v == exp, f"[{tag}] X{r} clobbered: uc={hex(uc_v)} c={hex(c_v)} exp={hex(exp)}"
        for q, exp in sentinels_q.items():
            # Low 64 bits (d8..d15) are callee-saved in AAPCS64
            exp_lo = exp & 0xFFFFFFFFFFFFFFFF
            uc_lo = self.uc.reg_read(uc_q_map[q]) & 0xFFFFFFFFFFFFFFFF
            c_lo  = bytes_to_q(bytes(cpu.v[q].b)) & 0xFFFFFFFFFFFFFFFF
            assert uc_lo == exp_lo and c_lo == exp_lo, f"[{tag}] D{q} clobbered: uc={hex(uc_lo)} c={hex(c_lo)}"

        if check_ret_x0:
            uc_x0 = self.uc.reg_read(UC_ARM64_REG_X0)
            c_x0  = int(cpu.x[0])
            assert uc_x0 == c_x0, f"[{tag}] X0 mismatch: uc={hex(uc_x0)} c={hex(c_x0)}"
        if check_ret_w0:
            uc_w0 = self.uc.reg_read(UC_ARM64_REG_X0) & 0xFFFFFFFF
            c_w0  = int(cpu.x[0]) & 0xFFFFFFFF
            assert uc_w0 == c_w0, f"[{tag}] W0 mismatch: uc={hex(uc_w0)} c={hex(c_w0)}"

        assert self.uc_log == self.c_log, (
            f"[{tag}] Call log mismatch!\n  UC: {self.uc_log}\n  C : {self.c_log}"
        )

        # Check memory ranges (default: whole heap)
        ranges = check_mem_ranges if check_mem_ranges is not None else [(HEAP_BASE, HEAP_SIZE)]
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
# Test suites for all 20 functions
# ============================================================================

def test_01794d70_and_01794dc0(r: DualRunner) -> int:
    passed = 0
    rng = random.Random(2301)

    # 1. 0x01794d70 (32-manager pre-tick): test all 11 real NO-OPs + active + null + mutating slots
    for case in range(12):
        r.reset_mem()
        mgr = HEAP_BASE + 0x1000
        init_cnt = rng.randint(0, 0xFFFFFFFE) if case > 0 else 0xFFFFFFFF
        r.w_u32(mgr + 0x140, init_cnt)

        vt_base = HEAP_BASE + 0x2000
        obj_base = HEAP_BASE + 0x3000

        for s in range(32):
            if case == 0 and s < len(PRETICK_NOOPS):
                fn = PRETICK_NOOPS[s]
            elif case == 1:
                fn = None  # all null
            elif case == 2 and s == 5:
                fn = STUB_MGR_MUTATE  # mutates slot 20 during loop!
            else:
                choice = rng.choice(["null", "noop", "activeA", "activeB"])
                if choice == "null":
                    fn = None
                elif choice == "noop":
                    fn = rng.choice(PRETICK_NOOPS)
                elif choice == "activeA":
                    fn = STUB_MGR_ACTIVE_A
                else:
                    fn = STUB_MGR_ACTIVE_B
            if fn is not None:
                vt = vt_base + s * 0x80
                obj = obj_base + s * 0x40
                r.w_u64(vt + 0x30, fn)
                r.w_u64(obj, vt)
                r.w_u64(mgr + 0x40 + s * 8, obj)

        def handler_pre(kind, ctx, addr, log):
            x0 = r.get_x(kind, ctx, 0)
            log.append((hex(addr), hex(x0)))
            if addr == STUB_MGR_MUTATE:
                # Overwrite slot 20 with a fresh active object mid-loop
                vt20 = vt_base + 32 * 0x80
                obj20 = obj_base + 32 * 0x40
                r.write_both(kind, ctx, vt20 + 0x30, struct.pack("<Q", STUB_MGR_ACTIVE_B))
                r.write_both(kind, ctx, obj20, struct.pack("<Q", vt20))
                r.write_both(kind, ctx, mgr + 0x40 + 20 * 8, struct.pack("<Q", obj20))

        r.run_and_compare(
            ADDR_01794D70, "hle_game_01794d70", {0: mgr},
            handler=handler_pre, tag=f"01794d70#{case}"
        )
        passed += 1

    # 2. 0x01794dc0 (32-manager post-tick): test all 13 NO-OPs (incl 0x01713330->0x02650550) + active + null
    for case in range(12):
        r.reset_mem()
        mgr = HEAP_BASE + 0x1000
        vt_base = HEAP_BASE + 0x2000
        obj_base = HEAP_BASE + 0x3000

        for s in range(32):
            if case == 0 and s < len(POSTTICK_NOOPS):
                fn = POSTTICK_NOOPS[s]
            elif case == 1:
                fn = None
            elif case == 2 and s == 31:
                fn = 0x01713330  # thunk on very last slot!
            else:
                choice = rng.choice(["null", "noop", "activeA", "activeB"])
                if choice == "null":
                    fn = None
                elif choice == "noop":
                    fn = rng.choice(POSTTICK_NOOPS)
                elif choice == "activeA":
                    fn = STUB_MGR_ACTIVE_A
                else:
                    fn = STUB_MGR_ACTIVE_B
            if fn is not None:
                vt = vt_base + s * 0x80
                obj = obj_base + s * 0x40
                r.w_u64(vt + 0x38, fn)
                r.w_u64(obj, vt)
                r.w_u64(mgr + 0x40 + s * 8, obj)

        def handler_post(kind, ctx, addr, log):
            log.append((hex(addr), hex(r.get_x(kind, ctx, 0))))

        r.run_and_compare(
            ADDR_01794DC0, "hle_game_01794dc0", {0: mgr},
            handler=handler_post, tag=f"01794dc0#{case}"
        )
        passed += 1

    return passed


def test_manager_leaves(r: DualRunner) -> int:
    passed = 0
    mgr_global_slot = r.r_u64_both(0x042d0780)  # 0x0449b7b0

    # 3. 0x0176ad10 (Manager slot 5 pre-tick, inlines 0x01794f30)
    for case, (has_p58, has_res, mode) in enumerate([
        (False, False, 0),
        (True, False, 3),
        (True, True, 0),
        (True, True, 2),
        (True, True, 3),
        (True, True, 4),
    ]):
        r.reset_mem()
        mgr = HEAP_BASE + 0x1000
        p58 = HEAP_BASE + 0x2000
        res = HEAP_BASE + 0x4000
        dst = HEAP_BASE + 0x5000
        r.w_u64(mgr_global_slot, mgr)
        r.w_u32(0x04498fdc, mode)
        if has_p58:
            r.w_u64(mgr + 0x58, p58)
            if has_res:
                r.w_u64(p58 + 0xe88, res)
                r.w_u64(res + 0x118, dst)
                r.w_u32(dst + 0x17c0, 0xDEADBEEF)
                r.w_u32(dst + 0x17e0, 0xCAFEBABE)
        r.run_and_compare(
            ADDR_0176AD10, "hle_game_0176ad10", {0: HEAP_BASE + 0x800},
            tag=f"0176ad10#{case}"
        )
        passed += 1

    # 4. 0x01739d70 (Manager slot 8 pre-tick)
    for case, cnt in enumerate([-5, 0, 1, 2, 3, 100, 0x7FFFFFFF]):
        r.reset_mem()
        mgr = HEAP_BASE + 0x1000
        self_obj = HEAP_BASE + 0x2000
        r.w_u64(mgr_global_slot, mgr)
        r.w_u32(mgr + 0x140, cnt & 0xFFFFFFFF)

        def h_1739d70(kind, ctx, addr, log):
            x0 = r.get_x(kind, ctx, 0)
            x1 = r.get_x(kind, ctx, 1)
            vt = struct.unpack("<Q", r.read_both(kind, ctx, x1, 8))[0]
            log.append((hex(addr), hex(x0), hex(vt)))

        r.run_and_compare(
            ADDR_01739D70, "hle_game_01739d70", {0: self_obj},
            handler=h_1739d70, tag=f"01739d70#{case}"
        )
        passed += 1

    # 5. 0x01684780 (Manager slot 10 pre-tick)
    for case, (n0, n1, shrink) in enumerate([
        (0, 0, False),
        (-1, -5, False),
        (3, 0, False),
        (0, 4, False),
        (3, 2, False),
        (4, 3, True),  # tests dynamic count shrink mid-loop!
    ]):
        r.reset_mem()
        self_obj = HEAP_BASE + 0x1000
        arr0 = HEAP_BASE + 0x2000
        arr1 = HEAP_BASE + 0x2200
        r.w_u32(self_obj + 0x38, n0 & 0xFFFFFFFF)
        r.w_u64(self_obj + 0x40, arr0)
        for i in range(max(n0, 0)):
            r.w_u64(arr0 + i * 8, 0x6410000 + i * 0x10)
        r.w_u32(self_obj + 0x448, n1 & 0xFFFFFFFF)
        r.w_u64(self_obj + 0x450, arr1)
        for i in range(max(n1, 0)):
            r.w_u64(arr1 + i * 8, 0x6420000 + i * 0x10)

        def h_1684780(kind, ctx, addr, log):
            x0 = r.get_x(kind, ctx, 0)
            log.append((hex(addr), hex(x0)))
            if shrink and len(log) == 2:
                r.write_both(kind, ctx, self_obj + 0x38, struct.pack("<I", 1))
            if shrink and len(log) == 5:
                r.write_both(kind, ctx, self_obj + 0x448, struct.pack("<I", 1))

        r.run_and_compare(
            ADDR_01684780, "hle_game_01684780", {0: self_obj},
            handler=h_1684780, tag=f"01684780#{case}"
        )
        passed += 1

    # 6. 0x0173c520 (Manager slot 7 post-tick, inlines 0x01795ae0)
    for case, (has_p50, has_r0, has_r1) in enumerate([
        (False, False, False),
        (True, False, False),
        (True, True, False),
        (True, False, True),
        (True, True, True),
    ]):
        r.reset_mem()
        mgr = HEAP_BASE + 0x1000
        p50 = HEAP_BASE + 0x2000
        r0  = HEAP_BASE + 0x3000
        r1  = HEAP_BASE + 0x4000
        self_obj = HEAP_BASE + 0x5000
        r.w_u64(mgr_global_slot, mgr)
        for off, val in [
            (0x38, 0x11223344), (0x3c, 0x55667788), (0x40, 0x99AABBCC),
            (0x50, 0x12345678), (0x54, 0x87654321), (0x58, 0xFEEDFACE),
        ]:
            r.w_u32(self_obj + off, val)
        if has_p50:
            r.w_u64(mgr + 0x50, p50)
            if has_r0:
                r.w_u64(p50 + 0x38 + 0x50, r0)
            if has_r1:
                r.w_u64(p50 + 0x38 + 0x348 + 0x50, r1)
                r.w_u32(r1 + 0x51c, 0xFFFFFFFF)  # must be zeroed!
        r.run_and_compare(
            ADDR_0173C520, "hle_game_0173c520", {0: self_obj},
            tag=f"0173c520#{case}"
        )
        passed += 1

    # 7. 0x01719a00 (Manager slot 19 post-tick)
    for case, flag in enumerate([0, 1, 0xFF]):
        r.reset_mem()
        self_obj = HEAP_BASE + 0x1000
        r.w_u8(self_obj + 0x770, flag)
        r.w_u64(self_obj + 0x80, HEAP_BASE + 0x3000)

        def h_1719a00(kind, ctx, addr, log):
            log.append((hex(addr), hex(r.get_x(kind, ctx, 0)), hex(r.get_x(kind, ctx, 1))))

        r.run_and_compare(
            ADDR_01719A00, "hle_game_01719a00", {0: self_obj},
            handler=h_1719a00, tag=f"01719a00#{case}"
        )
        passed += 1

    # 8. 0x0173fae0 (Manager slot 9 post-tick)
    job_mgr_slot = r.r_u64_both(0x042d3c90)
    for case in range(2):
        r.reset_mem()
        self_obj = HEAP_BASE + 0x1000 + case * 0x100
        job_mgr  = HEAP_BASE + 0x4000
        r.w_u64(job_mgr_slot, job_mgr)

        def h_173fae0(kind, ctx, addr, log):
            x0 = r.get_x(kind, ctx, 0)
            x1 = r.get_x(kind, ctx, 1)
            desc = r.read_both(kind, ctx, x1, 0x48)
            log.append((hex(addr), hex(x0), desc))

        r.run_and_compare(
            ADDR_0173FAE0, "hle_game_0173fae0", {0: self_obj},
            handler=h_173fae0, tag=f"0173fae0#{case}"
        )
        passed += 1

    return passed


def test_grid_leaves(r: DualRunner) -> int:
    passed = 0

    # 11. 0x026566b0
    r.reset_mem()
    obj = HEAP_BASE + 0x1000
    r.w_bytes(obj, b"\xAA" * 0x30)
    r.run_and_compare(ADDR_026566B0, "hle_game_026566b0", {0: obj}, tag="026566b0#0")
    passed += 1

    # 12. 0x0264ec50
    for case, (f9, has_inner) in enumerate([(1, True), (0, False), (0, True)]):
        r.reset_mem()
        obj   = HEAP_BASE + 0x1000
        inner = HEAP_BASE + 0x2000
        vt    = HEAP_BASE + 0x2100
        r.w_u8(obj + 9, f9)
        if has_inner:
            r.w_u64(obj + 0x10, inner)
            r.w_u64(inner, vt)
            r.w_u64(vt + 0x28, STUB_EC50_V28)

        def h_ec50(kind, ctx, addr, log):
            log.append((hex(addr), hex(r.get_x(kind, ctx, 0))))

        r.run_and_compare(
            ADDR_0264EC50, "hle_game_0264ec50", {0: obj},
            handler=h_ec50, tag=f"0264ec50#{case}"
        )
        passed += 1

    # 13. 0x026475e0 (inlines 0x02649c80)
    for case, (has_p10, b8) in enumerate([(False, 0), (True, 0x00), (True, 0x01), (True, 0x02), (True, 0xFF)]):
        r.reset_mem()
        obj = HEAP_BASE + 0x1000
        p10 = HEAP_BASE + 0x2000
        if has_p10:
            r.w_u64(obj + 0x10, p10)
            r.w_u8(p10 + 8, b8)
        r.run_and_compare(
            ADDR_026475E0, "hle_game_026475e0", {0: obj},
            check_ret_x0=True, tag=f"026475e0#{case}"
        )
        passed += 1

    # 14. 0x0264f4e0
    for case, (st, has_p18, b8) in enumerate([
        (4, True, 0), (5, False, 0), (5, True, 8), (5, True, 0), (5, True, 7),
    ]):
        r.reset_mem()
        obj  = HEAP_BASE + 0x1000
        p18  = HEAP_BASE + 0x2000
        arg3 = HEAP_BASE + 0x3000
        r.w_u32(obj + 0x0c, st)
        r.w_u8(obj + 8, b8)
        if has_p18:
            r.w_u64(obj + 0x18, p18)

        def h_f4e0(kind, ctx, addr, log):
            x0 = r.get_x(kind, ctx, 0)
            x1 = r.get_x(kind, ctx, 1)
            pack = r.read_both(kind, ctx, x1, 0x18)
            log.append((hex(addr), hex(x0), pack))

        r.run_and_compare(
            ADDR_0264F4E0, "hle_game_0264f4e0",
            {0: obj, 1: 0x6409000, 2: 0x6409100, 3: arg3},
            handler=h_f4e0, tag=f"0264f4e0#{case}"
        )
        passed += 1

    # 17. 0x02c57340 & 18. 0x02c57390 (inlines 0x02c56a80)
    for fn_addr, fn_name in [(ADDR_02C57340, "hle_game_02c57340"), (ADDR_02C57390, "hle_game_02c57390")]:
        for case, (d8, ret_res, res_f78) in enumerate([
            (0x02, True, 1),
            (0x07, True, 1),
            (0x04, False, 0),
            (0x04, True, 0),
            (0x05, True, 1),
            (0xFF & ~2, True, 1),
        ]):
            r.reset_mem()
            obj   = HEAP_BASE + 0x1000
            vt_o  = HEAP_BASE + 0x1200
            p30   = HEAP_BASE + 0x1300
            inner = HEAP_BASE + 0x1400
            vt_i  = HEAP_BASE + 0x1500
            res_o = HEAP_BASE + 0x1600

            r.w_u64(obj, vt_o)
            r.w_u64(vt_o + 0x28, STUB_C57390_V28)
            r.w_u8(obj + 0xd8, d8)
            r.w_u64(obj + 0x68, 0x1111111122222222)
            r.w_u64(obj + 0x70, 0x3333333344444444)
            r.w_u64(obj + 0x30, p30)
            r.w_u64(p30 + 0x18, inner)
            r.w_u64(inner, vt_i)
            r.w_u64(vt_i + 0x20, STUB_C56A80_V20)
            r.w_u8(res_o + 0x78, res_f78)

            def h_c5(kind, ctx, addr, log):
                x0 = r.get_x(kind, ctx, 0)
                log.append((hex(addr), hex(x0)))
                if addr == STUB_C56A80_V20:
                    r.set_x(kind, ctx, 0, res_o if ret_res else 0)

            r.run_and_compare(
                fn_addr, fn_name, {0: obj},
                handler=h_c5, tag=f"{fn_name}#{case}"
            )
            passed += 1

    # 15. 0x02655ce0 & 16. 0x0264ad00 (calls real unstubbed 0x02c57340 & 0x02c57390 in Unicorn!)
    for fn_addr, fn_name in [(ADDR_02655CE0, "hle_game_02655ce0"), (ADDR_0264AD00, "hle_game_0264ad00")]:
        for case, (st, has_p20, d8) in enumerate([
            (3, True, 0x04),
            (5, False, 0x04),
            (5, True, 0x02),
            (5, True, 0x05),
        ]):
            r.reset_mem()
            obj   = HEAP_BASE + 0x1000
            p20   = HEAP_BASE + 0x2000
            vt_o  = HEAP_BASE + 0x2200
            p30   = HEAP_BASE + 0x2300
            inner = HEAP_BASE + 0x2400
            vt_i  = HEAP_BASE + 0x2500
            res_o = HEAP_BASE + 0x2600

            r.w_u32(obj + 0x10, st)
            if has_p20:
                r.w_u64(obj + 0x20, p20)
            r.w_u64(p20, vt_o)
            r.w_u64(vt_o + 0x28, STUB_C57390_V28)
            r.w_u8(p20 + 0xd8, d8)
            r.w_u64(p20 + 0x68, 0xAABBCCDD)
            r.w_u64(p20 + 0x70, 0xEEFF0011)
            r.w_u64(p20 + 0x30, p30)
            r.w_u64(p30 + 0x18, inner)
            r.w_u64(inner, vt_i)
            r.w_u64(vt_i + 0x20, STUB_C56A80_V20)
            r.w_u8(res_o + 0x78, 1)

            def h_fin(kind, ctx, addr, log):
                log.append((hex(addr), hex(r.get_x(kind, ctx, 0))))
                if addr == STUB_C56A80_V20:
                    r.set_x(kind, ctx, 0, res_o)

            r.run_and_compare(
                fn_addr, fn_name, {0: obj},
                handler=h_fin, tag=f"{fn_name}#{case}"
            )
            passed += 1

    return passed


def _setup_safestr(r: DualRunner, str_va: int, buf_va: int, text: bytes, vt_kind: str, cap: int = 0x80):
    vt_ss   = r.r_u64_both(0x042d0668) + 0x10  # 0x0401c1c0 -> v18 = 0x010019c0 (RET)
    vt_f128 = r.r_u64_both(0x042d1698) + 0x10  # 0x0401dfd8 -> v18 = 0x02990780
    if vt_kind == "ss":
        r.w_u64(str_va, vt_ss)
    elif vt_kind == "buf":
        r.w_u64(str_va, vt_f128)
        r.w_u32(str_va + 0x10, cap)
    else:
        custom_vt = HEAP_BASE + 0xF000
        r.w_u64(custom_vt + 0x18, STUB_SAFESTR_V18)
        r.w_u64(str_va, custom_vt)
    r.w_u64(str_va + 8, buf_va)
    r.w_bytes(buf_va, text + b"\x00")


def test_02653ec0(r: DualRunner) -> int:
    passed = 0
    g_flag_ptr_slot = r.r_u64_both(0x042d0e18)  # 0x04605c70

    cases = [
        # (early_bit4, has_p1, has_x23, f18_bits, cnt1, cnt2, f19, f14a0, f1550, vt_kind, long_strs)
        (True,  True,  True,  0x02, 1, 0, 0, 0x02, 0x02, "ss",     False),  # early-out!
        (False, False, False, 0x00, 0, 0, 1, 0x00, 0x00, "ss",     False),  # null p1, null x23
        (False, True,  False, 0x02, 1, 0, 0, 0x02, 0x02, "ss",     False),  # p1 non-null, x23 null
        (False, True,  True,  0x02, 0, 1, 0, 0x42, 0x42, "ss",     False),  # full path + ec50 + bit6
        (False, True,  True,  0x0a, 1, 1, 0, 0x42, 0x00, "buf",    False),  # (f18 & 0xa) != 2, BufferedSafeString
        (False, True,  True,  0x02, 0, 0, 0, 0x00, 0x42, "custom", True),   # custom v18 + truncation (>0x20 / >0x80)
        (False, False, True,  0x02, 0, 0, 0, 0x42, 0x42, "buf",    True),   # null p1 + long strings
    ]

    for idx, (early, has_p1, has_x23, f18, cnt1, cnt2, f19, f14a0, f1550, vt_kind, long_strs) in enumerate(cases):
        r.reset_mem()
        g_obj = HEAP_BASE + 0x50000
        r.w_u64(g_flag_ptr_slot, g_obj)
        r.w_u8(g_obj + 0x215e8, 0x10 if early else 0x00)

        x20 = HEAP_BASE + 0x1000
        x19 = HEAP_BASE + 0x4000
        p1  = HEAP_BASE + 0x4100
        x23 = HEAP_BASE + 0x5000

        r.w_u8(x20 + 0x18, f18)
        r.w_u8(x20 + 0x19, f19)
        r.w_u64(x20 + 0x20, 0x0640A000)
        r.w_u64(x20 + 0x28, 0x0640B000)
        # sub1 (+0x1498), sub2 (+0x1548)
        r.w_u8(x20 + 0x14a0, f14a0)
        r.w_u32(x20 + 0x14a8, cnt1)
        r.w_u64(x20 + 0x14b8, 0x0640C100)
        r.w_u8(x20 + 0x1550, f1550)
        r.w_u32(x20 + 0x1558, cnt2)
        r.w_u64(x20 + 0x1568, 0x0640C200)

        # For 0x0264ec50 (x20+0x10)
        ec50_inner = HEAP_BASE + 0x6000
        ec50_vt    = HEAP_BASE + 0x6100
        r.w_u64(x20 + 0x10 + 0x10, ec50_inner)
        r.w_u64(ec50_inner, ec50_vt)
        r.w_u64(ec50_vt + 0x28, STUB_EC50_V28)

        # For 0x026475e0 (x20+0x14d0)
        h75_p10 = HEAP_BASE + 0x6200
        r.w_u64(x20 + 0x14d0 + 0x10, h75_p10)
        r.w_u8(h75_p10 + 8, 2 if (idx % 2 == 0) else 0)

        # For 0x0264f4e0 (x20+0x10)
        r.w_u32(x20 + 0x10 + 0x0c, 5 if (idx % 2 == 1) else 0)
        r.w_u64(x20 + 0x10 + 0x18, HEAP_BASE + 0x6300)

        # For 0x02655ce0 / 0x0264ad00 (sub1 +0x10==5, sub2 +0x10==5)
        r.w_u32(x20 + 0x1498 + 0x10, 5)
        p20_a = HEAP_BASE + 0x6400
        r.w_u64(x20 + 0x1498 + 0x20, p20_a)
        r.w_u8(p20_a + 0xd8, 2)  # fast early-out inside 0x02c57340/390

        if has_p1:
            r.w_u64(x19, p1)
            r.w_u8(p1 + 8, 1)
            r.w_u64(p1 + 0x10, 0x0640D000)
            r.w_u8(p1 + 0x18, 0)

        if has_x23:
            r.w_u8(x23 + 1, 7)
            r.w_u64(x23 + 8, 0x0640E000)
            s_a = (b"A" * 140) if long_strs else b"FieldTerrain"
            s_b = (b"B" * 135) if long_strs else b"WaterGrid"
            s_c = (b"C" * 40)  if long_strs else b"Layer0"
            _setup_safestr(r, x23 + 0x010, HEAP_BASE + 0x7000, s_a, vt_kind, 0xA0)
            _setup_safestr(r, x23 + 0x0a8, HEAP_BASE + 0x7200, s_b, vt_kind, 0xA0)
            _setup_safestr(r, x23 + 0x140, HEAP_BASE + 0x7400, s_c, vt_kind, 0x40)

        def h_ec0(kind, ctx, addr, log):
            x0 = r.get_x(kind, ctx, 0)
            x1 = r.get_x(kind, ctx, 1)
            x2 = r.get_x(kind, ctx, 2)
            if addr in (ADDR_02655410, ADDR_0264A440):
                b1_0 = r.read_both(kind, ctx, x1, 1)
                b1_1 = r.read_both(kind, ctx, x1 + 1, 1) if addr == ADDR_0264A440 else b""
                q1_8 = r.read_both(kind, ctx, x1 + 8, 8)
                a2   = r.read_both(kind, ctx, x2, 0x30) if x2 else b""
                log.append((hex(addr), hex(x0), b1_0, b1_1, q1_8, a2))
            elif addr == ADDR_0264EC90:
                a1 = r.read_both(kind, ctx, x1, 0x10)
                if x2:
                    hdr = r.read_both(kind, ctx, x2, 0x18)
                    sa_buf = struct.unpack("<Q", r.read_both(kind, ctx, x2 + 0x20, 8))[0]
                    sb_buf = struct.unpack("<Q", r.read_both(kind, ctx, x2 + 0xb8, 8))[0]
                    sc_buf = struct.unpack("<Q", r.read_both(kind, ctx, x2 + 0x150, 8))[0]
                    sa = r.read_both(kind, ctx, sa_buf, 0x80).split(b"\x00", 1)[0]
                    sb = r.read_both(kind, ctx, sb_buf, 0x80).split(b"\x00", 1)[0]
                    sc = r.read_both(kind, ctx, sc_buf, 0x20).split(b"\x00", 1)[0]
                    log.append((hex(addr), hex(x0), a1, hdr, sa, sb, sc))
                else:
                    log.append((hex(addr), hex(x0), a1, None))
            elif addr == ADDR_0264D8F0:
                pack = r.read_both(kind, ctx, x1, 0x18)
                log.append((hex(addr), hex(x0), pack))
            elif addr == ADDR_02656700:
                ctx_b = r.read_both(kind, ctx, x0, 0x28)
                log.append((hex(addr), ctx_b, x1 & 0xFFFFFFFF, x2 & 0xFFFFFFFF))
            else:
                log.append((hex(addr), hex(x0)))

        r.run_and_compare(
            ADDR_02653EC0, "hle_game_02653ec0",
            {0: x20, 1: x19, 2: x23 if has_x23 else 0},
            handler=h_ec0, tag=f"02653ec0#{idx}"
        )
        passed += 1

    return passed


def test_026500d0(r: DualRunner) -> int:
    passed = 0
    # Patch 0x02653ec0 as a temporary stub so we inspect exact stack args & copied strings!
    r.patch_temp_stub(ADDR_02653EC0)
    try:
        cases = [
            # (f8, has_p10, has_x25, s10_empty, vt_kind, long_strs)
            # Note: x25+0x10/+0x20/+0x30/+0x40 are 16-byte sead::SafeString slots
            (0, True,  True,  False, "ss",     False),  # early-out: bit 0 clear
            (1, False, True,  False, "ss",     False),  # early-out: p10 == 0
            (1, True,  False, False, "ss",     False),  # x25 == 0
            (3, True,  True,  True,  "ss",     False),  # s10 empty -> copy +0x20 & +0x30
            (1, True,  True,  False, "ss",     False),  # s10 non-empty -> copy +0x10 twice
            (1, True,  True,  True,  "custom", True),   # custom v18 + long truncation
            (1, True,  True,  False, "custom", True),   # non-empty long truncation + custom v18
        ]
        for idx, (f8, has_p10, has_x25, s10_empty, vt_kind, long_strs) in enumerate(cases):
            r.reset_mem()
            x0  = HEAP_BASE + 0x1000
            x1  = HEAP_BASE + 0x2000
            x25 = HEAP_BASE + 0x3000

            r.w_u8(x0 + 8, f8)
            r.w_u64(x0 + 0x10, (HEAP_BASE + 0x1800) if has_p10 else 0)
            r.w_u64(x1 + 8, 0x0640A123)
            if has_x25:
                r.w_u64(x1, x25)
                r.w_u64(x25 + 8, 0x0640B456)
                s10 = b"" if s10_empty else ((b"P" * 140) if long_strs else b"PrimaryStr")
                s20 = (b"Q" * 135) if long_strs else b"FallbackA"
                s30 = (b"R" * 132) if long_strs else b"FallbackB"
                s40 = (b"S" * 40)  if long_strs else b"Tag32"
                _setup_safestr(r, x25 + 0x10, HEAP_BASE + 0x4000, s10, vt_kind, 0xA0)
                _setup_safestr(r, x25 + 0x20, HEAP_BASE + 0x4200, s20, vt_kind, 0xA0)
                _setup_safestr(r, x25 + 0x30, HEAP_BASE + 0x4400, s30, vt_kind, 0xA0)
                _setup_safestr(r, x25 + 0x40, HEAP_BASE + 0x4600, s40, vt_kind, 0x40)

            def h_00d0(kind, ctx, addr, log):
                if addr == ADDR_02653EC0:
                    a0 = r.get_x(kind, ctx, 0)
                    a1 = r.get_x(kind, ctx, 1)
                    a2 = r.get_x(kind, ctx, 2)
                    p1 = r.read_both(kind, ctx, a1, 0x10)
                    if a2:
                        hdr = r.read_both(kind, ctx, a2, 0x10)
                        s1_b = struct.unpack("<Q", r.read_both(kind, ctx, a2 + 0x18, 8))[0]
                        s2_b = struct.unpack("<Q", r.read_both(kind, ctx, a2 + 0xb0, 8))[0]
                        s3_b = struct.unpack("<Q", r.read_both(kind, ctx, a2 + 0x148, 8))[0]
                        s1 = r.read_both(kind, ctx, s1_b, 0x80).split(b"\x00", 1)[0]
                        s2 = r.read_both(kind, ctx, s2_b, 0x80).split(b"\x00", 1)[0]
                        s3 = r.read_both(kind, ctx, s3_b, 0x20).split(b"\x00", 1)[0]
                        log.append((hex(addr), hex(a0), p1, hdr, s1, s2, s3))
                    else:
                        log.append((hex(addr), hex(a0), p1, None))
                else:
                    log.append((hex(addr), hex(r.get_x(kind, ctx, 0))))

            r.run_and_compare(
                ADDR_026500D0, "hle_game_026500d0", {0: x0, 1: x1},
                handler=h_00d0, tag=f"026500d0#{idx}"
            )
            passed += 1
    finally:
        r.unpatch_temp_stub(ADDR_02653EC0)

    return passed


def test_01158680(r: DualRunner) -> int:
    passed = 0
    rng = random.Random(2319)

    edge_inputs = [
        # (s1_in, x1, y1, z1, x2, y2, z2)
        (0.0, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0),           # s0 = 5.0 < 5.1 -> clamped to 5.1
        (0.1, 4.0, 5.0, 6.0, 1.0, 2.0, 3.0),           # s0 == 5.1
        (3.5, -10.0, 0.0, 20.0, 10.0, -0.0, -20.0),    # signed zero equality!
        (-100.0, -0.0, -0.0, -0.0, 0.0, 0.0, 0.0),     # -0.0 vs +0.0
        (float("nan"), 1.0, 2.0, 3.0, 4.0, 5.0, 6.0),  # NaN margin propagation
        (2.0, float("nan"), 2.0, 3.0, 4.0, float("nan"), 6.0),  # NaN coords
        (float("inf"), -1e6, 1e6, -1e6, 1e6, -1e6, 1e6),
    ]
    for _ in range(13):
        edge_inputs.append(tuple(rng.uniform(-500.0, 500.0) for _ in range(7)))

    for idx, vals in enumerate(edge_inputs):
        r.reset_mem()
        obj = HEAP_BASE + 0x1000
        # Poison output fields to verify every write
        for off in (0x20, 0x24, 0x28, 0x3c, 0xc0, 0xc8, 0xd0, 0xe4, 0x24e8, 0x266c, 0x2c74, 0x4cf8):
            r.w_u32(obj + off, 0xDEADBEEF)
        r.w_f32(obj + 0x2c, vals[0])
        r.w_f32(obj + 0x08, vals[1])
        r.w_f32(obj + 0x0c, vals[2])
        r.w_f32(obj + 0x10, vals[3])
        r.w_f32(obj + 0x14, vals[4])
        r.w_f32(obj + 0x18, vals[5])
        r.w_f32(obj + 0x1c, vals[6])

        r.run_and_compare(
            ADDR_01158680, "hle_game_01158680", {0: obj},
            check_mem_ranges=[(obj, 0x4d10)],
            tag=f"01158680#{idx}"
        )
        passed += 1

    return passed


def test_011549b0(r: DualRunner) -> int:
    passed = 0
    g_x22_slot = r.r_u64_both(0x042d0de8)  # 0x043728b0

    cases = [
        # (name, p48, ret_x20, f178, has_x22, d1_ok, d2_ok, active, f149, f5084, f139, f13a, cur_pos, prev_pos, delta, radius, ground_y)
        ("early_p48_null",  False, True,  1, True,  0, 0, 1, 1, 0, 1, 1, (0,0,0), (0,0,0), (1,2,3), 2.0, 0.0),
        ("early_x20_null",  True,  False, 1, True,  0, 0, 1, 1, 0, 1, 1, (0,0,0), (0,0,0), (1,2,3), 2.0, 0.0),
        ("early_f178_0",    True,  True,  0, True,  0, 0, 1, 1, 0, 1, 1, (0,0,0), (0,0,0), (1,2,3), 2.0, 0.0),
        ("early_x22_null",  True,  True,  1, False, 0, 0, 1, 1, 0, 1, 1, (0,0,0), (0,0,0), (1,2,3), 2.0, 0.0),
        ("inactive_5074",   True,  True,  1, True,  1, 1, 0, 1, 0, 1, 1, (10,5,20), (10,5,20), (0.5,-0.25,1.0), 2.0, 0.0),
        ("single_step",     True,  True,  1, True,  0, 0, 1, 1, 0, 1, 1, (10.2, 5.0, 20.1), (10.0, 5.0, 20.0), (0.1, 0.0, 0.0), 2.0, 6.5),
        ("single_no_snap",  True,  True,  1, True,  1, 0, 1, 1, 0, 1, 0, (10.2, 5.0, 20.1), (10.0, 5.0, 20.0), (0.0, 0.0, 0.0), 2.0, 3.0),
        ("multi_substep",   True,  True,  1, True,  1, 1, 1, 1, 0, 1, 1, (14.5, 6.0, 23.2), (10.0, 5.0, 20.0), (0.2, -0.5, 0.3), 2.0, 7.25),
        ("w26_init_zero",   True,  True,  1, True,  0, 1, 1, 0, 0, 1, 1, (10.0, 5.0, 20.0), (10.0, 5.0, 20.0), (0.0, 0.0, 0.0), 2.0, 5.0),
        ("w26_init_move",   True,  True,  1, True,  0, 1, 1, 1, 1, 1, 1, (12.5, 5.5, 21.0), (10.0, 5.0, 20.0), (0.0, 0.0, 0.0), 1.5, 5.5),
        ("no_col_139_0",    True,  True,  1, True,  0, 0, 1, 1, 0, 0, 0, (13.0, 5.0, 20.0), (10.0, 5.0, 20.0), (0.0, 0.0, 0.0), 2.0, 4.0),
        ("nan_pos_sqrtf",   True,  True,  1, True,  0, 0, 1, 1, 0, 0, 0, (float("nan"), 5.0, 20.0), (10.0, 5.0, 20.0), (0.0, 0.0, 0.0), 2.0, 4.0),
    ]

    for idx, (
        name, has_p48, ret_x20, f178, has_x22, d1_ok, d2_ok, active,
        f149, f5084, f139, f13a, cur_pos, prev_pos, delta, radius, ground_y
    ) in enumerate(cases):
        r.reset_mem()
        x19   = HEAP_BASE + 0x1000   # size ~0x5100
        p48   = HEAP_BASE + 0x8000
        p68   = HEAP_BASE + 0x8400
        vt68  = HEAP_BASE + 0x8500
        x20   = HEAP_BASE + 0x9000
        vt20  = HEAP_BASE + 0x9400
        x22   = HEAP_BASE + 0xA000
        vtd1  = HEAP_BASE + 0xA400
        vtd2  = HEAP_BASE + 0xA500
        pos_c = HEAP_BASE + 0xB000
        pos_p = HEAP_BASE + 0xB040

        if has_p48:
            r.w_u64(x19 + 0x48, p48)
            r.w_u64(p48 + 0x68, p68)
            r.w_u32(p48 + 0x230, 0xCAFE1234)
            r.w_u64(p68, vt68)
            r.w_u64(vt68 + 0xe8, STUB_P68_E8)

        r.w_u32(x19 + 0x278, 0x42)
        r.w_u8(x19 + 0x178, f178)
        r.w_f32(x19 + 0x2ac, radius)
        r.w_u32(x19 + 0x5070, 0x13572468)
        r.w_u8(x19 + 0x5074, active)
        r.w_f32(x19 + 0x5078, delta[0])
        r.w_f32(x19 + 0x507c, delta[1])
        r.w_f32(x19 + 0x5080, delta[2])
        r.w_u8(x19 + 0x5084, f5084)
        r.w_u8(x19 + 0x5085, 0x77)
        r.w_u8(x19 + 0x5086, 0x99)

        # x24 = x19 + 0x4f3c
        x24 = x19 + 0x4f3c
        r.w_f32(x24 + 0xf0, 12.25)
        r.w_u8(x24 + 0x139, f139)
        r.w_u8(x24 + 0x13a, f13a)
        r.w_u8(x24 + 0x149, f149)

        # Delegates at x19+0x5030 & x19+0x5050
        r.w_u64(x19 + 0x5030, vtd1)
        r.w_u64(vtd1 + 0x10, STUB_DELEG1_10)
        r.w_u64(vtd1 + 0x00, STUB_DELEG1_00)
        r.w_u64(x19 + 0x5050, vtd2)
        r.w_u64(vtd2 + 0x10, STUB_DELEG2_10)
        r.w_u64(vtd2 + 0x00, STUB_DELEG2_00)

        # Mover x20
        r.w_u64(x20, vt20)
        r.w_u64(vt20 + 0x128, STUB_MOVER_128)
        r.w_u64(vt20 + 0x130, STUB_MOVER_130)
        r.w_u64(vt20 + 0x138, STUB_MOVER_138)
        r.w_u32(x20 + 0x294, 0xAAA1)
        r.w_u32(x20 + 0x298, 0xAAA2)
        r.w_u32(x20 + 0x29c, 0xAAA3)

        r.w_f32(pos_c + 0, cur_pos[0])
        r.w_f32(pos_c + 4, cur_pos[1])
        r.w_f32(pos_c + 8, cur_pos[2])
        r.w_f32(pos_p + 0, prev_pos[0])
        r.w_f32(pos_p + 4, prev_pos[1])
        r.w_f32(pos_p + 8, prev_pos[2])

        r.w_u64(g_x22_slot, x22 if has_x22 else 0)

        def h_49b0(kind, ctx, addr, log):
            x0 = r.get_x(kind, ctx, 0)
            x1 = r.get_x(kind, ctx, 1)
            x2 = r.get_x(kind, ctx, 2)
            if addr == STUB_P68_E8:
                log.append(("p68_e8", hex(x0), x1 & 0xFFFFFFFF))
                r.set_x(kind, ctx, 0, x20 if ret_x20 else 0)
            elif addr == STUB_DELEG1_10:
                log.append(("d1_10", hex(x0)))
                r.set_x(kind, ctx, 0, d1_ok)
            elif addr == STUB_DELEG1_00:
                log.append(("d1_00", hex(x0)))
            elif addr == STUB_DELEG2_10:
                log.append(("d2_10", hex(x0)))
                r.set_x(kind, ctx, 0, d2_ok)
            elif addr == STUB_DELEG2_00:
                log.append(("d2_00", hex(x0)))
            elif addr == STUB_MOVER_130:
                log.append(("getPos", hex(x0)))
                r.set_x(kind, ctx, 0, pos_c)
            elif addr == STUB_MOVER_138:
                log.append(("getPrev", hex(x0)))
                r.set_x(kind, ctx, 0, pos_p)
            elif addr == STUB_MOVER_128:
                v = r.read_both(kind, ctx, x1, 12)
                log.append(("setPos", hex(x0), v))
                r.write_both(kind, ctx, pos_c, v)
            elif addr == ADDR_01158620:
                v = r.read_both(kind, ctx, x1, 12)
                log.append(("01158620", hex(x0), v))
                # Write into ctx+8..16 just like real 0x01158620 does!
                r.write_both(kind, ctx, x0 + 8, v)
            elif addr == ADDR_0115F290:
                log.append(("0115f290", hex(x0), hex(x1)))
                # Nudge resolved position slightly (+0.05 on x) to verify reload into s9/s15/s14!
                cur = struct.unpack("<fff", r.read_both(kind, ctx, x1 + 8, 12))
                nudged = struct.pack("<fff", cur[0] + 0.05, cur[1], cur[2])
                r.write_both(kind, ctx, x1 + 8, nudged)
            elif addr == ADDR_011573E0:
                v = r.read_both(kind, ctx, x1, 12)
                log.append(("011573e0", hex(x0), v, hex(x2)))
                r.set_s0_bits(kind, ctx, f32_bits(ground_y))
            elif addr == ADDR_SQRTF:
                sb = r.get_s0_bits(kind, ctx)
                log.append(("sqrtf", hex(sb)))
                r.set_s0_bits(kind, ctx, f32_bits(float("nan")))
            else:
                log.append((hex(addr), hex(x0)))

        r.run_and_compare(
            ADDR_011549B0, "hle_game_011549b0", {0: x19},
            check_mem_ranges=[(x19, 0x5100), (pos_c, 0x80)],
            handler=h_49b0, tag=f"011549b0#{name}"
        )
        passed += 1

    # Wave 27C: Real ARM64 MoverComponent (+e8/+128/+130/+138) + real sead::Delegate fast-path tests!
    fast_cases = [
        # (name, e8_fn, e8_idx, e8_cnt, dlg_mode, delta, cur_pos, prev_pos, ground_y)
        ("real_mover_010261e0_unbound",  0x010261e0, 0, 0, "unbound",  (0.25, -0.5, 0.75), (10.5, 5.0, 20.25), (10.0, 5.0, 20.0), 6.25),
        ("real_mover_010589e0_inbounds", 0x010589e0, 2, 4, "bound_fn", (0.1, 0.0, -0.2),   (12.2, 5.0, 21.1),  (10.0, 5.0, 20.0), 4.0),
        ("real_mover_010589e0_oob",      0x010589e0, 4, 4, "unbound",  (1.0, 2.0, 3.0),    (0.0, 0.0, 0.0),    (0.0, 0.0, 0.0),   0.0),
        ("real_mover_0105a080_inbounds", 0x0105a080, 1, 3, "bound_vt", (0.0, 0.5, 0.0),    (10.2, 5.0, 20.1),  (10.0, 5.0, 20.0), 7.5),
        ("real_mover_0105a080_oob",      0x0105a080, 5, 3, "unbound",  (1.0, 2.0, 3.0),    (0.0, 0.0, 0.0),    (0.0, 0.0, 0.0),   0.0),
    ]
    for name, e8_fn, e8_idx, e8_cnt, dlg_mode, delta, cur_pos, prev_pos, ground_y in fast_cases:
        r.reset_mem()
        x19   = HEAP_BASE + 0x1000
        p48   = HEAP_BASE + 0x8000
        p68   = HEAP_BASE + 0x8400
        vt68  = HEAP_BASE + 0x8c00
        arr68 = HEAP_BASE + 0x8f00
        x20   = p68 if e8_fn == 0x010261e0 else (HEAP_BASE + 0x9000)
        vt20  = vt68 if e8_fn == 0x010261e0 else (HEAP_BASE + 0x9400)
        x22   = HEAP_BASE + 0xA000
        vtd1  = HEAP_BASE + 0xA400
        vtd2  = HEAP_BASE + 0xA500
        dlg_obj = HEAP_BASE + 0xA600
        dlg_vt  = HEAP_BASE + 0xA700

        r.w_u64(x19 + 0x48, p48)
        r.w_u64(p48 + 0x68, p68)
        r.w_u32(p48 + 0x230, 0xBEEF4321)
        r.w_u64(p68, vt68)
        r.w_u64(vt68 + 0xe8, e8_fn)
        if e8_fn == 0x010589e0:
            r.w_u32(p68 + 0x578, e8_cnt)
            r.w_u64(p68 + 0x580, arr68)
            for k in range(e8_cnt):
                r.w_u64(arr68 + k * 8, x20)
        elif e8_fn == 0x0105a080:
            r.w_u32(p68 + 0x588, e8_cnt)
            r.w_u64(p68 + 0x590, arr68)
            for k in range(e8_cnt):
                r.w_u64(arr68 + k * 8, x20)

        # Real MoverComponent vtable entries!
        r.w_u64(x20, vt20)
        r.w_u64(vt20 + 0x100, 0x0102ea50)
        r.w_u64(vt20 + 0x108, 0x0102eab0)
        r.w_u64(vt20 + 0x110, 0x0102eac0)
        r.w_u64(vt20 + 0x118, 0x0102ead0)
        r.w_u64(vt20 + 0x128, 0x01026220)
        r.w_u64(vt20 + 0x130, 0x01026230)
        r.w_u64(vt20 + 0x138, 0x01026240)
        r.w_f32(x20 + 0x278, cur_pos[0])
        r.w_f32(x20 + 0x27c, cur_pos[1])
        r.w_f32(x20 + 0x280, cur_pos[2])
        r.w_f32(x20 + 0x284, prev_pos[0])
        r.w_f32(x20 + 0x288, prev_pos[1])
        r.w_f32(x20 + 0x28c, prev_pos[2])
        r.w_u32(x20 + 0x294, 0x1111)
        r.w_u32(x20 + 0x298, 0x2222)
        r.w_u32(x20 + 0x29c, 0x3333)

        r.w_u32(x19 + 0x278, e8_idx)
        r.w_u8(x19 + 0x178, 1)
        r.w_f32(x19 + 0x2ac, 2.0)
        r.w_u32(x19 + 0x5070, 0x55556666)
        r.w_u8(x19 + 0x5074, 1)
        r.w_f32(x19 + 0x5078, delta[0])
        r.w_f32(x19 + 0x507c, delta[1])
        r.w_f32(x19 + 0x5080, delta[2])
        r.w_u8(x19 + 0x5084, 0)
        r.w_u8(x19 + 0x5085, 0x77)
        r.w_u8(x19 + 0x5086, 0x99)

        x24 = x19 + 0x4f3c
        r.w_f32(x24 + 0xf0, 5.0)
        r.w_u8(x24 + 0x139, 1)
        r.w_u8(x24 + 0x13a, 1)
        r.w_u8(x24 + 0x149, 1)

        # Real sead::Delegate vtables!
        r.w_u64(x19 + 0x5030, vtd1)
        r.w_u64(x19 + 0x5050, vtd2)
        if dlg_mode == "unbound":
            r.w_u64(vtd1 + 0x10, 0x010219e0)
            r.w_u64(vtd2 + 0x10, 0x010219e0)
        elif dlg_mode == "bound_fn":
            r.w_u64(vtd1 + 0x10, 0x0100a7c0)
            r.w_u64(vtd1 + 0x00, 0x01032490)
            r.w_u64(x19 + 0x5038, dlg_obj)
            r.w_u64(x19 + 0x5040, STUB_DELEG1_00)
            r.w_u64(x19 + 0x5048, 0)
            r.w_u64(vtd2 + 0x10, 0x010219e0)
        else:  # bound_vt
            r.w_u64(vtd1 + 0x10, 0x010219e0)
            r.w_u64(vtd2 + 0x10, 0x0100a7c0)
            r.w_u64(vtd2 + 0x00, 0x01032490)
            r.w_u64(x19 + 0x5058, dlg_obj)
            r.w_u64(x19 + 0x5060, 0x18)          # vtable offset
            r.w_u64(x19 + 0x5068, (0x10 << 1) | 1)  # is_virt=1, this adj=+0x10
            r.w_u64(dlg_obj + 0x10, dlg_vt)
            r.w_u64(dlg_vt + 0x18, STUB_DELEG2_00)

        r.w_u64(g_x22_slot, x22)

        def h_fast(kind, ctx, addr, log):
            x0 = r.get_x(kind, ctx, 0)
            x1 = r.get_x(kind, ctx, 1)
            x2 = r.get_x(kind, ctx, 2)
            if addr == STUB_DELEG1_00:
                log.append(("dlg1_fn", hex(x0)))
            elif addr == STUB_DELEG2_00:
                log.append(("dlg2_vt", hex(x0)))
            elif addr == ADDR_01158620:
                v = r.read_both(kind, ctx, x1, 12)
                log.append(("01158620", hex(x0), v))
                r.write_both(kind, ctx, x0 + 8, v)
            elif addr == ADDR_0115F290:
                log.append(("0115f290", hex(x0), hex(x1)))
                cur = struct.unpack("<fff", r.read_both(kind, ctx, x1 + 8, 12))
                nudged = struct.pack("<fff", cur[0] + 0.05, cur[1], cur[2])
                r.write_both(kind, ctx, x1 + 8, nudged)
            elif addr == ADDR_011573E0:
                v = r.read_both(kind, ctx, x1, 12)
                log.append(("011573e0", hex(x0), v, hex(x2)))
                r.set_s0_bits(kind, ctx, f32_bits(ground_y))
            else:
                log.append((hex(addr), hex(x0)))

        r.run_and_compare(
            ADDR_011549B0, "hle_game_011549b0", {0: x19},
            check_mem_ranges=[(x19, 0x5100), (x20, 0x300)],
            handler=h_fast, tag=f"011549b0#{name}"
        )
        passed += 1

    return passed


def main():
    tmp, lib = build_c_lib()
    try:
        main_img = load_main_image()
        r = DualRunner(main_img, lib)

        counts = {}
        counts["01794d70+01794dc0 (SceneMgr 32-slot pre/post)"] = test_01794d70_and_01794dc0(r)
        counts["0176ad10..0173fae0 (6 Manager leaf methods)"]  = test_manager_leaves(r)
        counts["026566b0..02c57390 (8 Grid/State5 leaves)"]    = test_grid_leaves(r)
        counts["02653ec0 (FieldGrid visibility & query)"]      = test_02653ec0(r)
        counts["026500d0 (FieldGrid visibility helper)"]       = test_026500d0(r)
        counts["01158680 (FieldColCtx resetAndComputeBounds)"] = test_01158680(r)
        counts["011549b0 (FieldCol player ground update)"]     = test_011549b0(r)

        total = sum(counts.values())
        print("=== Tier-23 World/Scene-Manager/Grid Unicorn Differential Results ===")
        for k, v in counts.items():
            print(f"  PASS  {v:3d} cases  {k}")
        print(f"TOTAL: {total}/{total} PASSED (20 functions, 0 RAM diffs, 0 ULP diffs)")
    finally:
        tmp.cleanup()


if __name__ == "__main__":
    main()
