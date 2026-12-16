#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t16_misc.c:
    1. 0x02b59f70: nn::ui2d::TextBox::GetTextDrawRect (Core 1 UI hotspot)
    2. 0x01043e50: ModelComponent::calcPhase2 (COLD 124L in main_p0)

Unicorn runs the REAL unstubbed ARM64 code from ACNH v1.0.0 `main` NSO for:
  - 0x02b59f70, 0x0293cb70, 0x0290ac80, 0x029021d0, 0x0293cdf0, 0x02902210,
    0x029047a0, 0x029047b0, 0x0290dd90, 0x0290dda0, 0x0290acd0, 0x02902200
  - 0x01043e50, 0x02990780, 0x01029b20, 0x01034f10, 0x01061a90, 0x01061d40,
    0x01062870, 0x010019c0, 0x01032310, 0x02664c70, AND real unstubbed
    0x02660ff0 early-exit paths!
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
HEAP_SIZE  = 0x00200000  # 2 MiB (supports >0x80000 byte string scan boundary test)
ARENA_SIZE = 0x06700000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

# Real main NSO addresses
ADDR_TEXTBOX_GET_RECT = 0x02b59f70
ADDR_MODEL_CALC_P2    = 0x01043e50

ADDR_CALC_STRING_RECT = 0x0290ad70
ADDR_MEMCPY_PLT       = 0x0320e430
ADDR_MEMSET_PLT       = 0x0320e440
ADDR_MODEL_RESET_2B8  = 0x02668d20
ADDR_MODEL_CALC_CORE  = 0x02660ff0

# Real vtables / methods in main NSO
VTBL_TEXTBOX_STD      = 0x041b6798  # +0x128 == 0x0293cdf0
VTBL_SCALABLE_FONT    = 0x04172f80  # +0x20 == 0x029047a0, +0x28 == 0x029047b0
VTBL_RES_FONT         = 0x04173530  # +0x20 == 0x0290dd90, +0x28 == 0x0290dda0
VTBL_SAFE_STRING      = 0x0401c1c0  # +0x18 == 0x010019c0 (pure ret)
VTBL_BUF_SAFE_STRING  = 0x0401c250  # +0x18 == 0x02990780 (buf[cap-1] = 0)

# Custom virtual override stubs for fallback path testing
STUB_CUSTOM_SETUP     = STUB_BASE + 0x000
STUB_CUSTOM_FONT_W    = STUB_BASE + 0x010
STUB_CUSTOM_FONT_H    = STUB_BASE + 0x020
STUB_CUSTOM_ASSURE    = STUB_BASE + 0x030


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
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"
#include "game_hot_hle_t16_misc.h"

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
    tmp = tempfile.TemporaryDirectory(prefix="t16_misc_test_")
    harness_c = Path(tmp.name) / "harness.c"
    harness_c.write_text(HARNESS_C)
    so_path = Path(tmp.name) / "libt16misc.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-Wall", "-Wextra",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(harness_c),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t16_misc.c"),
        "-o", str(so_path),
    ]
    subprocess.run(cmd, check=True)
    lib = ctypes.CDLL(str(so_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    for fn_name in ("hle_game_02b59f70", "hle_game_01043e50"):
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


class DualRunner:
    """Runs identical initial guest state on real ARM64 Unicorn and our C HLE."""

    def __init__(self, main_img: bytes, lib, stub_calc_core: bool = True):
        self.main_img = main_img
        self.lib = lib
        self.stub_calc_core = stub_calc_core

        # Host arena for C HLE
        self.c_arena = (ctypes.c_uint8 * ARENA_SIZE)()
        self.c_arena_ptr = ctypes.addressof(self.c_arena)
        ctypes.memmove(self.c_arena_ptr + MAIN_BASE, main_img, len(main_img))

        # Unicorn VM
        self.uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)

        # Map RET_LR + STUB_BASE
        self.uc.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
        self.uc.mem_write(RET_LR, ARM64_RET_INSN)
        for s in (STUB_CUSTOM_SETUP, STUB_CUSTOM_FONT_W, STUB_CUSTOM_FONT_H, STUB_CUSTOM_ASSURE):
            self.uc.mem_write(s, ARM64_RET_INSN)

        # Map main NSO (including BSS space up to 0x05000000)
        main_map_sz = max((len(main_img) + 0xFFF) & ~0xFFF, 0x04000000)
        self.uc.mem_map(MAIN_BASE, main_map_sz, UC_PROT_ALL)
        self.uc.mem_write(MAIN_BASE, main_img)

        # Map stack + heap
        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        # Patch external stubbed entry points in Unicorn to RET
        patched = [
            ADDR_CALC_STRING_RECT,
            ADDR_MEMCPY_PLT,
            ADDR_MEMSET_PLT,
            ADDR_MODEL_RESET_2B8,
        ]
        if stub_calc_core:
            patched.append(ADDR_MODEL_CALC_CORE)
        for a in patched:
            self.uc.mem_write(a, ARM64_RET_INSN)

        self.stub_addrs = set(patched) | {
            STUB_CUSTOM_SETUP,
            STUB_CUSTOM_FONT_W,
            STUB_CUSTOM_FONT_H,
            STUB_CUSTOM_ASSURE,
        }

        self.uc_log = []
        self.c_log = []
        self.behavior = {}

        for a in sorted(self.stub_addrs):
            self.uc.hook_add(UC_HOOK_CODE, self._uc_hook, begin=a, end=a)

        self._c_cb_ref = GUEST_CALL_CB(self._c_hook)
        self.lib.test_set_guest_callback(self._c_cb_ref)

    def write_both(self, va: int, data: bytes):
        self.uc.mem_write(va, data)
        ctypes.memmove(self.c_arena_ptr + va, data, len(data))

    def read_uc(self, va: int, n: int) -> bytes:
        return bytes(self.uc.mem_read(va, n))

    def read_c(self, va: int, n: int) -> bytes:
        return ctypes.string_at(self.c_arena_ptr + va, n)

    def _handle_stub(self, addr: int, get_x, set_x, read_mem, write_mem, log):
        beh = self.behavior

        if addr == ADDR_MEMCPY_PLT:
            dst, src, n = get_x(0), get_x(1), get_x(2)
            if n:
                write_mem(dst, read_mem(src, n))
            set_x(0, dst)
            return

        if addr == ADDR_MEMSET_PLT:
            dst, val, n = get_x(0), get_x(1) & 0xFF, get_x(2)
            if n:
                write_mem(dst, bytes([val]) * n)
            set_x(0, dst)
            return

        if addr == ADDR_CALC_STRING_RECT:
            writer_va = get_x(0)
            rect_va   = get_x(1)
            str_va    = get_x(2)
            str_len   = get_x(3) & 0xFFFFFFFF
            writer_bytes = read_mem(writer_va, 0x68)
            rect_before  = read_mem(rect_va, 0x10)
            log.append(("CalcStringRect", writer_va, rect_va, str_va, str_len, writer_bytes, rect_before))
            rect_out = beh.get("rect_out", struct.pack("<4f", 0.0, 0.0, 0.0, 0.0))
            write_mem(rect_va, rect_out)
            return

        if addr == STUB_CUSTOM_SETUP:
            self_va   = get_x(0)
            writer_va = get_x(1)
            writer_before = read_mem(writer_va, 0x68)
            log.append(("CustomSetupTextWriter", self_va, writer_va, writer_before))
            # Mutate writer fields deterministically to verify changes propagate to CalcStringRect
            write_mem(writer_va + 0x0c, struct.pack("<2f", 1.25, 2.5))
            write_mem(writer_va + 0x50, struct.pack("<I", 0x123))
            return

        if addr == STUB_CUSTOM_FONT_W:
            font_va = get_x(0)
            w = beh.get("custom_font_w", 37)
            log.append(("CustomFontGetWidth", font_va, w))
            # Optional mutation of writer+0x28 if configured
            if "mutate_writer_font" in beh:
                w_va, new_font = beh["mutate_writer_font"]
                write_mem(w_va + 0x28, struct.pack("<Q", new_font))
            set_x(0, w & 0xFFFFFFFF)
            return

        if addr == STUB_CUSTOM_FONT_H:
            font_va = get_x(0)
            h = beh.get("custom_font_h", 41)
            log.append(("CustomFontGetHeight", font_va, h))
            set_x(0, h & 0xFFFFFFFF)
            return

        if addr == STUB_CUSTOM_ASSURE:
            obj_va = get_x(0)
            cnt = sum(1 for e in log if e[0] == "CustomAssure")
            log.append(("CustomAssure", obj_va, cnt))
            if cnt == 1 and "assure_second_str" in beh:
                # Test pointer reload at 0x01043f48 (x9 reloaded after 2nd blr while x21 kept from before!)
                write_mem(obj_va + 0x08, struct.pack("<Q", beh["assure_second_str"]))
            return

        if addr == ADDR_MODEL_RESET_2B8:
            arg0 = get_x(0)
            arg1 = get_x(1) & 0xFFFFFFFF
            log.append(("ModelReset2B8", arg0, arg1))
            if "reset_mutates_model" in beh:
                m_va, off, val = beh["reset_mutates_model"]
                write_mem(m_va + off, bytes([val]))
            return

        if addr == ADDR_MODEL_CALC_CORE:
            model_va = get_x(0)
            param_va = get_x(1)
            vtbl     = struct.unpack_from("<Q", read_mem(param_va + 0x00, 8), 0)[0]
            buf_ptr  = struct.unpack_from("<Q", read_mem(param_va + 0x08, 8), 0)[0]
            buf_cap  = struct.unpack_from("<I", read_mem(param_va + 0x10, 4), 0)[0]
            buf_data = read_mem(param_va + 0x14, 0x80)
            nul_pos  = buf_data.find(0)
            cstr     = buf_data[:nul_pos] if nul_pos >= 0 else buf_data
            end_byte = buf_data[0x7f]
            flag98   = read_mem(param_va + 0x98, 1)[0]
            log.append(("ModelCalcCore", model_va, param_va, vtbl, buf_ptr, buf_cap, cstr, end_byte, flag98))
            return

        raise RuntimeError(f"Unexpected stub address 0x{addr:08x}")

    def _uc_hook(self, uc, address, size, user_data):
        def get_x(i):
            return uc.reg_read(UC_ARM64_REG_X0 + i)

        def set_x(i, v):
            uc.reg_write(UC_ARM64_REG_X0 + i, v & 0xFFFFFFFFFFFFFFFF)

        def read_mem(va, n):
            return bytes(uc.mem_read(va, n))

        def write_mem(va, data):
            uc.mem_write(va, data)

        self._handle_stub(address, get_x, set_x, read_mem, write_mem, self.uc_log)

    def _c_hook(self, cpu_ptr, addr):
        c = cpu_ptr.contents

        def get_x(i):
            return int(c.x[i])

        def set_x(i, v):
            c.x[i] = v & 0xFFFFFFFFFFFFFFFF

        def read_mem(va, n):
            return ctypes.string_at(self.c_arena_ptr + va, n)

        def write_mem(va, data):
            ctypes.memmove(self.c_arena_ptr + va, data, len(data))

        self._handle_stub(addr, get_x, set_x, read_mem, write_mem, self.c_log)

    def run_and_compare(self, guest_pc: int, c_fn_name: str, x0: int,
                        behavior=None, check_mem_ranges=(), check_v01=False):
        self.uc_log = []
        self.c_log = []
        self.behavior = behavior or {}
        # Ensure callback points to this runner instance
        self.lib.test_set_guest_callback(self._c_cb_ref)

        # Deterministic stack pattern (0xA5) so even untouched struct padding matches 100%!
        init_sp = STACK_BASE + STACK_SIZE - 0x400
        stack_pat = bytes([0xA5]) * 0x400
        self.write_both(init_sp - 0x300, stack_pat)

        # Callee-saved sentinels
        callee_x = {i: 0xCAFE000000000000 | (i * 0x1111) for i in range(19, 30)}
        callee_q = {
            i: bytes([0x50 + i, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                      0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF])
            for i in range(8, 16)
        }
        v0_init = bytes([0xDE] * 16)
        v1_init = bytes([0xAD] * 16)

        # Setup Unicorn registers
        self.uc.reg_write(UC_ARM64_REG_SP, init_sp)
        self.uc.reg_write(UC_ARM64_REG_X0, x0)
        self.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
        for i, v in callee_x.items():
            self.uc.reg_write(UC_ARM64_REG_X19 + (i - 19), v)
        self.uc.reg_write(UC_ARM64_REG_Q0, bytes_to_q(v0_init))
        self.uc.reg_write(UC_ARM64_REG_Q1, bytes_to_q(v1_init))
        q_regs = [UC_ARM64_REG_Q8, UC_ARM64_REG_Q9, UC_ARM64_REG_Q10, UC_ARM64_REG_Q11,
                  UC_ARM64_REG_Q12, UC_ARM64_REG_Q13, UC_ARM64_REG_Q14, UC_ARM64_REG_Q15]
        for idx, qr in enumerate(q_regs):
            self.uc.reg_write(qr, bytes_to_q(callee_q[8 + idx]))

        # Run Unicorn
        self.uc.emu_start(guest_pc, RET_LR, timeout=5_000_000)

        # Setup C Cpu struct
        cpu = Cpu()
        cpu.sp = init_sp
        cpu.x[0] = x0
        cpu.x[30] = RET_LR
        cpu.mem = self.c_arena_ptr
        for i, v in callee_x.items():
            cpu.x[i] = v
        for b_i in range(16):
            cpu.v[0].b[b_i] = v0_init[b_i]
            cpu.v[1].b[b_i] = v1_init[b_i]
        for r_i, qb in callee_q.items():
            for b_i in range(16):
                cpu.v[r_i].b[b_i] = qb[b_i]

        # Run C HLE
        getattr(self.lib, c_fn_name)(ctypes.byref(cpu))

        # 1. Compare SP & callee-saved registers
        uc_sp = self.uc.reg_read(UC_ARM64_REG_SP)
        assert uc_sp == init_sp and cpu.sp == init_sp, f"SP mismatch: uc=0x{uc_sp:x} c=0x{cpu.sp:x} init=0x{init_sp:x}"
        assert cpu.x[30] == RET_LR, f"X30 clobbered: 0x{cpu.x[30]:x}"
        for i, v in callee_x.items():
            assert cpu.x[i] == v, f"Callee-saved X{i} clobbered: 0x{cpu.x[i]:x} != 0x{v:x}"
        for idx, qr in enumerate(q_regs):
            r_i = 8 + idx
            c_qb = bytes(cpu.v[r_i].b)
            # Note: AAPCS64 preserves d8..d15 (lower 8 bytes); our C preserves all 16 bytes
            assert c_qb == callee_q[r_i], f"Callee-saved V{r_i} clobbered: {c_qb.hex()}"

        # 2. Compare V0 / V1 (all 16 bytes, 0-ULP bit-exact!)
        if check_v01:
            uc_v0 = q_to_bytes(self.uc.reg_read(UC_ARM64_REG_Q0))
            uc_v1 = q_to_bytes(self.uc.reg_read(UC_ARM64_REG_Q1))
            c_v0 = bytes(cpu.v[0].b)
            c_v1 = bytes(cpu.v[1].b)
            assert uc_v0 == c_v0, f"V0 mismatch:\n  UC: {uc_v0.hex()}\n  C : {c_v0.hex()}"
            assert uc_v1 == c_v1, f"V1 mismatch:\n  UC: {uc_v1.hex()}\n  C : {c_v1.hex()}"

        # 3. Compare stub call logs
        assert self.uc_log == self.c_log, (
            f"Call log mismatch!\n  UC ({len(self.uc_log)}): {self.uc_log}\n"
            f"  C  ({len(self.c_log)}): {self.c_log}"
        )

        # 4. Compare watched heap/object memory ranges byte-for-byte
        for va, sz in check_mem_ranges:
            u_b = self.read_uc(va, sz)
            c_b = self.read_c(va, sz)
            if u_b != c_b:
                for off in range(sz):
                    if u_b[off] != c_b[off]:
                        raise AssertionError(
                            f"Memory mismatch at 0x{va+off:08x} (base 0x{va:08x}+0x{off:x}): "
                            f"UC=0x{u_b[off]:02x} C=0x{c_b[off]:02x}"
                        )


def test_02b59f70(runner: DualRunner) -> int:
    """Differential test suite for 0x02b59f70 (nn::ui2d::TextBox::GetTextDrawRect)."""
    passed = 0
    tb_va     = HEAP_BASE + 0x0000
    font_va   = HEAP_BASE + 0x1000
    font2_va  = HEAP_BASE + 0x1100
    res_info  = HEAP_BASE + 0x1200
    str_va    = HEAP_BASE + 0x2000
    tp_va     = HEAP_BASE + 0x3000
    vtbl_cust = HEAP_BASE + 0x4000
    fvtbl_cst = HEAP_BASE + 0x4400

    # Prepare custom TextBox vtable (+0x128 = STUB_CUSTOM_SETUP)
    vt = bytearray(0x200)
    struct.pack_into("<Q", vt, 0x128, STUB_CUSTOM_SETUP)
    runner.write_both(vtbl_cust, bytes(vt))

    # Prepare custom Font vtable (+0x20 = STUB_CUSTOM_FONT_W, +0x28 = STUB_CUSTOM_FONT_H)
    fvt = bytearray(0x60)
    struct.pack_into("<Q", fvt, 0x20, STUB_CUSTOM_FONT_W)
    struct.pack_into("<Q", fvt, 0x28, STUB_CUSTOM_FONT_H)
    runner.write_both(fvtbl_cst, bytes(fvt))

    # Dummy UTF-16 string
    runner.write_both(str_va, "Hello ACNH!\0".encode("utf-16le"))

    def make_textbox(
        vtbl=VTBL_TEXTBOX_STD,
        length=11,
        font=font_va,
        sz_x=24.0,
        sz_y=28.0,
        char_sp=1.5,
        line_sp=4.0,
        width_lim=320.0,
        tp=0,
        f114=0,
        f116=0,
        extra_138=0,
        col0=0xFFFFFFFF,
        col1=0xFF112233,
        f118=0x40A00000,
    ):
        tb = bytearray(0x160)
        struct.pack_into("<Q", tb, 0x00, vtbl)
        struct.pack_into("<f", tb, 0x50, width_lim)
        struct.pack_into("<Q", tb, 0xd8, str_va)
        struct.pack_into("<I", tb, 0xe8, col0)
        struct.pack_into("<I", tb, 0xec, col1)
        struct.pack_into("<Q", tb, 0xf0, font)
        struct.pack_into("<f", tb, 0xf8, sz_x)
        struct.pack_into("<f", tb, 0xfc, sz_y)
        struct.pack_into("<f", tb, 0x100, char_sp)
        struct.pack_into("<f", tb, 0x104, line_sp)
        struct.pack_into("<Q", tb, 0x108, tp)
        struct.pack_into("<H", tb, 0x112, length)
        struct.pack_into("<H", tb, 0x114, f114)
        struct.pack_into("<B", tb, 0x116, f116)
        struct.pack_into("<I", tb, 0x118, f118)
        struct.pack_into("<Q", tb, 0x138, extra_138)
        runner.write_both(tb_va, bytes(tb))

    def make_scalable_font(va=font_va, w=32, h=36):
        f = bytearray(0x40)
        struct.pack_into("<Q", f, 0x00, VTBL_SCALABLE_FONT)
        struct.pack_into("<i", f, 0x18, w)
        struct.pack_into("<i", f, 0x1c, h)
        runner.write_both(va, bytes(f))

    def make_res_font(va=font_va, w=20, h=24):
        info = bytearray(0x20)
        info[1] = h & 0xFF
        info[2] = w & 0xFF
        runner.write_both(res_info, bytes(info))
        f = bytearray(0x40)
        struct.pack_into("<Q", f, 0x00, VTBL_RES_FONT)
        struct.pack_into("<Q", f, 0x20, res_info)
        runner.write_both(va, bytes(f))

    # 1. Early exits: len == 0 (font non-null & null), font == NULL (len > 0)
    make_scalable_font()
    for length, fptr in [(0, font_va), (0, 0), (5, 0)]:
        make_textbox(length=length, font=fptr)
        runner.run_and_compare(ADDR_TEXTBOX_GET_RECT, "hle_game_02b59f70", tb_va, check_v01=True)
        passed += 1

    # 2. Exhaustive drawFlag combinations: f114 low 2 bits (0..3) x bit 6 x bit 12 x bit 14 x f116 (0..15)
    # Test all 4*2*2*2*16 = 512 combinations? Let's test all 4*2*2*16 = 256 + extra_138!
    make_scalable_font(w=29, h=31)
    for align_lo in range(4):
        for bit6 in (0, 0x40):
            for bit12 in (0, 0x1000):
                for f116 in range(16):
                    f114 = align_lo | bit6 | bit12 | (0x4000 if (f116 & 1) else 0)
                    make_textbox(f114=f114, f116=f116, tp=(tp_va if (f116 & 2) else 0))
                    rect_out = struct.pack("<4f", -12.5, -3.25, 145.75, 29.5)
                    runner.run_and_compare(
                        ADDR_TEXTBOX_GET_RECT, "hle_game_02b59f70", tb_va,
                        behavior={"rect_out": rect_out}, check_v01=True,
                    )
                    passed += 1

    # 3. extra_138 != 0 forces drawFlag = 0
    make_textbox(f114=0x5043, f116=0x0A, extra_138=HEAP_BASE + 0x5000)
    runner.run_and_compare(
        ADDR_TEXTBOX_GET_RECT, "hle_game_02b59f70", tb_va,
        behavior={"rect_out": struct.pack("<4f", 1.0, 2.0, 101.0, 52.0)}, check_v01=True,
    )
    passed += 1

    # 4. ResFont (0x04173530 -> 0x0290dd90 / 0x0290dda0)
    for rw, rh in [(16, 16), (23, 31), (255, 1)]:
        make_res_font(w=rw, h=rh)
        make_textbox(sz_x=33.3, sz_y=19.7, f114=0x4042, f116=0x08)
        runner.run_and_compare(
            ADDR_TEXTBOX_GET_RECT, "hle_game_02b59f70", tb_va,
            behavior={"rect_out": struct.pack("<4f", -0.5, 0.25, 88.125, 44.875)}, check_v01=True,
        )
        passed += 1

    # 5. Custom Font fallback (and mutation of writer+0x28 during GetWidth!)
    cf = bytearray(0x40)
    struct.pack_into("<Q", cf, 0x00, fvtbl_cst)
    runner.write_both(font_va, bytes(cf))
    make_scalable_font(va=font2_va, w=17, h=23)
    make_textbox(font=font_va, sz_x=40.0, sz_y=45.0)
    runner.run_and_compare(
        ADDR_TEXTBOX_GET_RECT, "hle_game_02b59f70", tb_va,
        behavior={"custom_font_w": 19, "custom_font_h": 27,
                  "rect_out": struct.pack("<4f", 0.0, -10.0, 50.0, 20.0)},
        check_v01=True,
    )
    passed += 1

    # Custom font GetWidth mutates writer+0x28 to font2_va (verifies reload before GetHeight!)
    init_sp = STACK_BASE + STACK_SIZE - 0x400
    expected_writer_va = init_sp - 0xb0 + 0x18
    runner.run_and_compare(
        ADDR_TEXTBOX_GET_RECT, "hle_game_02b59f70", tb_va,
        behavior={"custom_font_w": 19, "mutate_writer_font": (expected_writer_va, font2_va),
                  "rect_out": struct.pack("<4f", 3.5, -2.5, 99.5, 30.5)},
        check_v01=True,
    )
    passed += 1

    # 6. Custom TextBox vtable override fallback (vtable[+0x128] != 0x0293cdf0)
    make_scalable_font()
    make_textbox(vtbl=vtbl_cust, length=7)
    runner.run_and_compare(
        ADDR_TEXTBOX_GET_RECT, "hle_game_02b59f70", tb_va,
        behavior={"rect_out": struct.pack("<4f", -5.0, -6.0, 10.0, 20.0)}, check_v01=True,
    )
    passed += 1

    # 7. FP edge cases for right-left / bottom-top (signed zeros, subnormals, huge, inf)
    fp_cases = [
        (0.0, 0.0, 0.0, 0.0),
        (-0.0, 0.0, -0.0, -0.0),
        (0.0, -0.0, -0.0, 0.0),
        (1e-40, -1e-40, 2e-40, 3e-40),
        (-3.4e38, -1.0, 3.4e38, 1.0),
        (float("-inf"), 0.0, 10.0, float("inf")),
    ]
    make_scalable_font(w=32, h=32)
    make_textbox(f114=0x0041, f116=0x05)
    for l, t, r, b in fp_cases:
        runner.run_and_compare(
            ADDR_TEXTBOX_GET_RECT, "hle_game_02b59f70", tb_va,
            behavior={"rect_out": struct.pack("<4f", l, t, r, b)}, check_v01=True,
        )
        passed += 1

    # 8. Randomized fuzz (150 cases)
    rng = random.Random(20261129)
    for _ in range(150):
        fw = rng.choice([1, 7, 13, 16, 24, 31, 32, 48, 63, 100])
        fh = rng.choice([1, 9, 15, 16, 24, 29, 32, 48, 67, 128])
        if rng.random() < 0.7:
            make_scalable_font(w=fw, h=fh)
        else:
            make_res_font(w=fw, h=fh)
        make_textbox(
            length=rng.randint(1, 512),
            sz_x=rng.uniform(0.1, 200.0),
            sz_y=rng.uniform(0.1, 200.0),
            char_sp=rng.uniform(-10.0, 20.0),
            line_sp=rng.uniform(-10.0, 40.0),
            width_lim=rng.uniform(0.0, 2000.0),
            tp=tp_va if rng.random() < 0.5 else 0,
            f114=rng.randint(0, 0xFFFF),
            f116=rng.randint(0, 0xFF),
            extra_138=(HEAP_BASE + 0x5000) if rng.random() < 0.1 else 0,
            col0=rng.getrandbits(32),
            col1=rng.getrandbits(32),
            f118=rng.getrandbits(32),
        )
        rect_out = struct.pack(
            "<4f",
            rng.uniform(-500.0, 500.0),
            rng.uniform(-500.0, 500.0),
            rng.uniform(-500.0, 500.0),
            rng.uniform(-500.0, 500.0),
        )
        runner.run_and_compare(
            ADDR_TEXTBOX_GET_RECT, "hle_game_02b59f70", tb_va,
            behavior={"rect_out": rect_out}, check_v01=True,
        )
        passed += 1

    return passed


def test_01043e50(runner_active: DualRunner, runner_real_core: DualRunner) -> int:
    """Differential test suite for 0x01043e50 (ModelComponent::calcPhase2)."""
    passed = 0

    mc_va       = HEAP_BASE + 0x00000  # size 0x950
    actor_va    = HEAP_BASE + 0x01000  # size 0x300
    model_va    = HEAP_BASE + 0x02000  # size 0x300
    entry_va    = HEAP_BASE + 0x03000  # 0x04346948[id] entry
    str_tbl_va  = HEAP_BASE + 0x04000  # table of 16-byte SafeStrings (offset +0x1000 for negative idx!)
    str_tbl_mid = str_tbl_va + 0x1000
    cstr_va     = HEAP_BASE + 0x08000  # primary string data
    cstr2_va    = HEAP_BASE + 0x09000  # secondary string data
    buf_obj_va  = HEAP_BASE + 0x0a000  # BufferedSafeString object (24 bytes)
    buf_data_va = HEAP_BASE + 0x0a100  # BufferedSafeString backing buffer
    cust_vtbl   = HEAP_BASE + 0x0b000  # custom SafeString vtable (+0x18 = STUB_CUSTOM_ASSURE)
    huge_str_va = HEAP_BASE + 0x20000  # 1 MiB buffer for 0x80000 / 0x80001 boundary test!

    # Prepare custom SafeString vtable
    cvt = bytearray(0x40)
    struct.pack_into("<Q", cvt, 0x18, STUB_CUSTOM_ASSURE)

    for r in (runner_active, runner_real_core):
        r.write_both(cust_vtbl, bytes(cvt))
        # Point GOT[0x042d2700] to str_tbl_mid so both positive and negative name_idx work!
        r.write_both(0x042d2700, struct.pack("<Q", str_tbl_mid))

    def setup_case(
        r: DualRunner,
        has_model=True,
        actor_id=5,
        entry_ptr=entry_va,
        name_idx=3,
        str_vtbl=VTBL_SAFE_STRING,
        cstr_bytes=b"IdleAnim\x00",
        cstr_addr=cstr_va,
        buf_cap=32,
        flag936=0,
        actor_flag248=0,
        flag898=0,
        m_a6=1,
        m_ac=0,
        m_2b8=0,
        override_default_obj=None,
    ):
        mc = bytearray(0x950)
        struct.pack_into("<Q", mc, 0x48, actor_va)
        struct.pack_into("<Q", mc, 0x890, model_va if has_model else 0)
        struct.pack_into("<B", mc, 0x898, flag898 & 0xFF)
        struct.pack_into("<B", mc, 0x936, flag936 & 0xFF)
        r.write_both(mc_va, bytes(mc))

        actor = bytearray(0x300)
        struct.pack_into("<I", actor, 0x15c, actor_id & 0xFFFFFFFF)
        struct.pack_into("<I", actor, 0x248, actor_flag248 & 0xFFFFFFFF)
        r.write_both(actor_va, bytes(actor))

        model = bytearray(0x300)
        struct.pack_into("<B", model, 0xa6, m_a6 & 0xFF)
        struct.pack_into("<B", model, 0xac, m_ac & 0xFF)
        struct.pack_into("<B", model, 0x2b8, m_2b8 & 0xFF)
        r.write_both(model_va, bytes(model))

        if actor_id <= 0x9d:
            r.write_both(0x04346948 + actor_id * 8, struct.pack("<Q", entry_ptr))
        if entry_ptr:
            r.write_both(entry_ptr, struct.pack("<i", name_idx))

        if cstr_bytes is not None:
            r.write_both(cstr_addr, cstr_bytes)

        if override_default_obj is not None:
            r.write_both(0x042d07a8, struct.pack("<Q", override_default_obj))
        else:
            # Restore original GOT[0x042d07a8] (0x041a6150)
            r.write_both(0x042d07a8, struct.pack("<Q", 0x041a6150))

        obj_va = str_tbl_mid + name_idx * 16
        obj = bytearray(0x18)
        struct.pack_into("<Q", obj, 0x00, str_vtbl)
        struct.pack_into("<Q", obj, 0x08, cstr_addr)
        struct.pack_into("<i", obj, 0x10, buf_cap)
        r.write_both(obj_va, bytes(obj))

    watch = [(mc_va, 0x950), (model_va, 0x300)]

    # 1. m_model == NULL early exit (must NOT clear [self+0x898]!)
    setup_case(runner_active, has_model=False, flag898=1)
    runner_active.run_and_compare(ADDR_MODEL_CALC_P2, "hle_game_01043e50", mc_va, check_mem_ranges=watch)
    passed += 1

    # 2. All 8 combinations of (m_a6, m_ac, m_2b8)
    #    - For active cases (m_a6=1, m_ac=0): test on runner_active (captures full param struct!)
    #    - For inactive/paused cases (m_a6=0 or m_ac=1): test on runner_real_core (REAL unpatched 0x02660ff0!)
    for m_a6 in (0, 1):
        for m_ac in (0, 1):
            for m_2b8 in (0, 1):
                if m_a6 == 1 and m_ac == 0:
                    setup_case(runner_active, m_a6=m_a6, m_ac=m_ac, m_2b8=m_2b8, flag898=1)
                    runner_active.run_and_compare(
                        ADDR_MODEL_CALC_P2, "hle_game_01043e50", mc_va, check_mem_ranges=watch
                    )
                else:
                    setup_case(runner_real_core, m_a6=m_a6, m_ac=m_ac, m_2b8=m_2b8, flag898=1)
                    runner_real_core.run_and_compare(
                        ADDR_MODEL_CALC_P2, "hle_game_01043e50", mc_va, check_mem_ranges=watch
                    )
                passed += 1

    # 3. Real unpatched 0x02660ff0 early exit with BufferedSafeString (0x02990780 MUST still null-terminate heap!)
    r_buf = bytes([0x58]) * 32
    runner_real_core.write_both(buf_data_va, r_buf)
    setup_case(
        runner_real_core, actor_id=2, name_idx=0, str_vtbl=VTBL_BUF_SAFE_STRING,
        cstr_bytes=None, cstr_addr=buf_data_va, buf_cap=32, m_a6=0, m_ac=0, flag898=1,
    )
    runner_real_core.run_and_compare(
        ADDR_MODEL_CALC_P2, "hle_game_01043e50", mc_va,
        check_mem_ranges=watch + [(buf_data_va, 32)],
    )
    passed += 1

    # 4. Actor ID table lookup edge cases:
    #    id = 0, 0x9d (max valid), 0x9e (out of bounds), 0xffffffff (unsigned > 0x9d),
    #    id valid but entry_ptr == 0, negative name_idx (-5 -> tests sxtw #4!)
    for aid, eptr, nidx, sbytes in [
        (0, entry_va, 0, b"StateZero\x00"),
        (0x9d, entry_va, 7, b"StateMax\x00"),
        (0x9d, entry_va, -5, b"NegIndexName\x00"),
        (0x10, 0, 0, b"Unused\x00"),
        (0x9e, entry_va, 1, b"Unused\x00"),
        (0xFFFFFFFF, entry_va, 1, b"Unused\x00"),
        (0x80000000, entry_va, 1, b"Unused\x00"),
    ]:
        setup_case(runner_active, actor_id=aid, entry_ptr=eptr, name_idx=nidx, cstr_bytes=sbytes)
        runner_active.run_and_compare(ADDR_MODEL_CALC_P2, "hle_game_01043e50", mc_va, check_mem_ranges=watch)
        passed += 1

    # 5. String length edge cases (including unroll-by-3 remainders 0/1/2, 126/127/128/129, and 0x80000 / 0x80001!)
    for slen in (0, 1, 2, 3, 4, 5, 6, 15, 63, 125, 126, 127, 128, 129, 256):
        s = bytes([0x41 + (i % 26) for i in range(slen)]) + b"\x00"
        setup_case(runner_active, cstr_bytes=s)
        runner_active.run_and_compare(ADDR_MODEL_CALC_P2, "hle_game_01043e50", mc_va, check_mem_ranges=watch)
        passed += 1

    # Exact 0x80000 (524288) null position -> found in loop -> clamped to 0x7f!
    big_found = bytearray(b"A" * 0x80004)
    big_found[0x80000] = 0
    setup_case(runner_active, cstr_bytes=bytes(big_found), cstr_addr=huge_str_va)
    runner_active.run_and_compare(ADDR_MODEL_CALC_P2, "hle_game_01043e50", mc_va, check_mem_ranges=watch)
    passed += 1

    # Exact 0x80001 (524289) null position -> NOT found in 0..0x80000 -> copy_len = 0!
    big_miss = bytearray(b"B" * 0x80004)
    big_miss[0x80001] = 0
    setup_case(runner_active, cstr_bytes=bytes(big_miss), cstr_addr=huge_str_va)
    runner_active.run_and_compare(ADDR_MODEL_CALC_P2, "hle_game_01043e50", mc_va, check_mem_ranges=watch)
    passed += 1

    # 6. Flag logic: flag936 x actor_flag248 bit 7 x flag898 in {0, 1, 2, 0xfe, 0xff}
    for f936 in (0, 1, 0x80):
        for f248 in (0, 0x7F, 0x80, 0xFF, 0xFFFFFF7F):
            for f898 in (0, 1, 2, 0xFF):
                setup_case(runner_active, flag936=f936, actor_flag248=f248, flag898=f898)
                runner_active.run_and_compare(
                    ADDR_MODEL_CALC_P2, "hle_game_01043e50", mc_va, check_mem_ranges=watch
                )
                passed += 1

    # 7. BufferedSafeString (0x02990780) active path (verifies heap null-termination at buf[cap-1])
    runner_active.write_both(buf_data_va, b"BufferedAction\x00" + bytes([0xEE]) * 20)
    setup_case(
        runner_active, str_vtbl=VTBL_BUF_SAFE_STRING, cstr_bytes=None,
        cstr_addr=buf_data_va, buf_cap=32,
    )
    runner_active.run_and_compare(
        ADDR_MODEL_CALC_P2, "hle_game_01043e50", mc_va,
        check_mem_ranges=watch + [(buf_data_va, 35)],
    )
    passed += 1

    # 8. Custom assureTerminationImpl_ virtual fallback (including mutating mStringTop between call 1 & call 2!)
    runner_active.write_both(cstr2_va, b"Short\x00")
    setup_case(
        runner_active, str_vtbl=cust_vtbl, cstr_bytes=b"LongerOriginalString\x00",
        cstr_addr=cstr_va,
    )
    runner_active.run_and_compare(
        ADDR_MODEL_CALC_P2, "hle_game_01043e50", mc_va,
        behavior={"assure_second_str": cstr2_va}, check_mem_ranges=watch,
    )
    passed += 1

    # 9. Self-alias edge case: src->mStringTop == sp_va + 0x14 (skips copy!)
    init_sp = STACK_BASE + STACK_SIZE - 0x400
    dst_buf_va = init_sp - 0xe0 + 0x14
    setup_case(runner_active, cstr_bytes=None, cstr_addr=dst_buf_va)
    runner_active.run_and_compare(
        ADDR_MODEL_CALC_P2, "hle_game_01043e50", mc_va, check_mem_ranges=watch
    )
    passed += 1

    # 10. 0x02668d20 mutating model fields before 0x02660ff0
    setup_case(runner_active, m_a6=1, m_ac=0, m_2b8=1)
    runner_active.run_and_compare(
        ADDR_MODEL_CALC_P2, "hle_game_01043e50", mc_va,
        behavior={"reset_mutates_model": (model_va, 0xac, 1)}, check_mem_ranges=watch,
    )
    passed += 1

    # 11. Randomized fuzz (150 cases across active & inactive models)
    rng = random.Random(20261130)
    for _ in range(150):
        m_a6 = rng.choice([0, 1, 1, 1])
        m_ac = rng.choice([0, 0, 0, 1])
        m_2b8 = rng.choice([0, 1])
        active = (m_a6 != 0 and m_ac == 0)
        r = runner_active if active else runner_real_core
        aid = rng.choice([0, 1, 5, 42, 0x9d, 0x9e, 0x100, 0xFFFFFFFF])
        eptr = entry_va if rng.random() < 0.85 else 0
        nidx = rng.randint(-10, 20)
        slen = rng.choice([0, 1, 2, 3, 7, 16, 64, 127, 128, 150])
        s = bytes([rng.randint(1, 126) for _ in range(slen)]) + b"\x00"
        vt = rng.choice([VTBL_SAFE_STRING, VTBL_SAFE_STRING, VTBL_BUF_SAFE_STRING, cust_vtbl])
        caddr = buf_data_va if vt == VTBL_BUF_SAFE_STRING else cstr_va
        cap = max(slen + 2, 16)
        if vt == VTBL_BUF_SAFE_STRING:
            r.write_both(buf_data_va, s + bytes([0x77]) * 8)
            s_arg = None
        else:
            s_arg = s
        setup_case(
            r,
            has_model=(rng.random() < 0.92),
            actor_id=aid,
            entry_ptr=eptr,
            name_idx=nidx,
            str_vtbl=vt,
            cstr_bytes=s_arg,
            cstr_addr=caddr,
            buf_cap=cap,
            flag936=rng.choice([0, 1]),
            actor_flag248=rng.getrandbits(32),
            flag898=rng.choice([0, 1, 2, 0xFF]),
            m_a6=m_a6,
            m_ac=m_ac,
            m_2b8=m_2b8,
        )
        r.run_and_compare(
            ADDR_MODEL_CALC_P2, "hle_game_01043e50", mc_va,
            check_mem_ranges=watch + ([(buf_data_va, cap)] if vt == VTBL_BUF_SAFE_STRING else []),
        )
        passed += 1

    return passed


def main():
    main_img = load_main_image()
    tmp, lib = build_c_lib()
    try:
        runner_active = DualRunner(main_img, lib, stub_calc_core=True)
        runner_real_core = DualRunner(main_img, lib, stub_calc_core=False)

        n1 = test_02b59f70(runner_active)
        print(f"[PASS] 0x02b59f70 (nn::ui2d::TextBox::GetTextDrawRect): {n1}/{n1} bit-exact (0-ULP)")

        n2 = test_01043e50(runner_active, runner_real_core)
        print(f"[PASS] 0x01043e50 (ModelComponent::calcPhase2):         {n2}/{n2} bit-exact (0-ULP)")

        total = n1 + n2
        print(f"=== ALL {total}/{total} Tier-16 misc Unicorn differential tests PASSED (100% 0-ULP bit-exact)! ===")
    finally:
        tmp.cleanup()


if __name__ == "__main__":
    main()
