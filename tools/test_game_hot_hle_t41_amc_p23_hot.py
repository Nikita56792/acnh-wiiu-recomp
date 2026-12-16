#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t41_amc_p23_hot.c (all 39 registered PCs across Priorities 1-4)
  + Cross-TU direct-call wiring verification (t38 -> t41, t32 -> t41, register()).

Verifies for EVERY registered PC:
  - 0-ULP exact return registers (x0 / s0..s2)
  - 0-ULP exact guest memory writes across all mutated structs & buffers
  - Exact callee invocation order, target PC, and arguments
  - Strict callee-saved guest register preservation (x19..x30, q8..q15, sp)
  - 100% table coverage assertion (tested_pcs == g_game_hot_hle_t41_amc_p23_hot_table PCs)
"""
import os
import ctypes
import ctypes.util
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
    UC_ARM64_REG_Q4, UC_ARM64_REG_Q5, UC_ARM64_REG_Q6, UC_ARM64_REG_Q7,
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
HEAP_SIZE  = 0x00400000
ARENA_SIZE = 0x06900000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

_libm_name = ctypes.util.find_library("m") or "libSystem.B.dylib"
LIBM = ctypes.CDLL(_libm_name)
LIBM.sqrtf.argtypes = [ctypes.c_float]
LIBM.sqrtf.restype = ctypes.c_float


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

extern const GameHotHleEntry *game_hot_hle_t41_amc_p23_hot_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t41_count(void) {
    uint32_t n = 0;
    game_hot_hle_t41_amc_p23_hot_entries(&n);
    return n;
}

uint32_t test_t41_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t41_amc_p23_hot_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t41_amc_p23_hot_entries(&n);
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
    harness_c = tmp_dir / "harness_t41.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt41_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t41_amc_p23_hot.c"),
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
    lib.test_t41_count.restype = ctypes.c_uint32
    lib.test_t41_pc.argtypes = [ctypes.c_uint32]
    lib.test_t41_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    return lib


def load_relocated_nso(path: Path, base: int) -> tuple[bytes, int]:
    nso = Nso(str(path))
    img = bytearray(nso.image)
    for r_off, r_typ, _sym, r_add in nso.relocs:
        if r_typ == R_AARCH64_RELATIVE and r_off + 8 <= len(img):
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
UC_QREGS = [
    UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2, UC_ARM64_REG_Q3,
    UC_ARM64_REG_Q4, UC_ARM64_REG_Q5, UC_ARM64_REG_Q6, UC_ARM64_REG_Q7,
]
UC_CALLEE_SAVED = [
    UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
    UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
    UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
]
UC_V_CALLEE = [
    UC_ARM64_REG_Q8, UC_ARM64_REG_Q9, UC_ARM64_REG_Q10, UC_ARM64_REG_Q11,
    UC_ARM64_REG_Q12, UC_ARM64_REG_Q13, UC_ARM64_REG_Q14, UC_ARM64_REG_Q15,
]


def f32_bits(v: float) -> int:
    return struct.unpack("<I", struct.pack("<f", v))[0]


def bits_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


def u8(v: int) -> bytes:  return struct.pack("<B", v & 0xFF)
def u16(v: int) -> bytes: return struct.pack("<H", v & 0xFFFF)
def i16(v: int) -> bytes: return struct.pack("<h", v)
def u32(v: int) -> bytes: return struct.pack("<I", v & 0xFFFFFFFF)
def i32(v: int) -> bytes: return struct.pack("<i", v)
def u64(v: int) -> bytes: return struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF)
def f32(v: float) -> bytes: return struct.pack("<f", v)
def vec3(x, y, z) -> bytes: return struct.pack("<3f", x, y, z)


def quat_to_mat34(q, p):
    x, y, z, w = q
    r00 = 1.0 - 2.0 * (y * y + z * z)
    r01 = 2.0 * (x * y - z * w)
    r02 = 2.0 * (x * z + y * w)
    r10 = 2.0 * (x * y + z * w)
    r11 = 1.0 - 2.0 * (x * x + z * z)
    r12 = 2.0 * (y * z - x * w)
    r20 = 2.0 * (x * z - y * w)
    r21 = 2.0 * (y * z + x * w)
    r22 = 1.0 - 2.0 * (x * x + y * y)
    return struct.pack("<12f", r00, r01, r02, p[0], r10, r11, r12, p[1], r20, r21, r22, p[2])


class StubCtx:
    def __init__(self, get_x, set_x, get_q, set_q, get_s, set_s, get_s_bits, set_s_bits,
                 get_sp, get_lr, rd, wr, log):
        self.get_x = get_x
        self.set_x = set_x
        self.get_q = get_q
        self.set_q = set_q
        self.get_s = get_s
        self.set_s = set_s
        self.get_s_bits = get_s_bits
        self.set_s_bits = set_s_bits
        self.get_sp = get_sp
        self.get_lr = get_lr
        self.rd = rd
        self.wr = wr
        self.log = log


def _plt_sqrtf(ctx: StubCtx, _addr: int):
    res = LIBM.sqrtf(ctypes.c_float(ctx.get_s(0)))
    ctx.set_s(0, res)


def _plt_memcpy(ctx: StubCtx, _addr: int):
    dst, src, n = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
    if n > 0:
        ctx.wr(dst, ctx.rd(src, n))
    ctx.set_x(0, dst)


def _plt_memset(ctx: StubCtx, _addr: int):
    dst, val, n = ctx.get_x(0), ctx.get_x(1) & 0xFF, ctx.get_x(2)
    if n > 0:
        ctx.wr(dst, bytes([val]) * n)
    ctx.set_x(0, dst)


def _plt_guard_acq(ctx: StubCtx, addr: int):
    va = ctx.get_x(0)
    b = ctx.rd(va, 1)[0]
    ctx.log.append((addr, va, b))
    ctx.set_x(0, 0 if (b & 1) else 1)


def _plt_guard_rel(ctx: StubCtx, addr: int):
    va = ctx.get_x(0)
    ctx.log.append((addr, va))
    ctx.wr(va, u8(1))


DEFAULT_LIBC_STUBS = {
    0x0320E430: _plt_memcpy,
    0x0320E440: _plt_memset,
    0x0320E570: _plt_sqrtf,
    0x0320E3E0: _plt_guard_acq,
    0x0320E3F0: _plt_guard_rel,
}


class Harness:
    def __init__(self, main_nso: Path, lib: ctypes.CDLL):
        self.lib = lib
        self.main_img_clean, self.main_img_size = load_relocated_nso(main_nso, MAIN_BASE)

        self.mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.mu.mem_map(RET_LR, 0x1000, UC_PROT_ALL)
        self.mu.mem_write(RET_LR, ARM64_RET_INSN)
        self.mu.mem_map(STUB_BASE, 0x10000, UC_PROT_ALL)
        self.mu.mem_write(STUB_BASE, ARM64_RET_INSN * (0x10000 // 4))
        self.mu.mem_map(MAIN_BASE, self.main_img_size, UC_PROT_ALL)
        self.mu.mem_write(MAIN_BASE, self.main_img_clean)
        self.mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.mu.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        self.arena = (ctypes.c_uint8 * ARENA_SIZE)()
        ctypes.memmove(ctypes.addressof(self.arena) + MAIN_BASE, self.main_img_clean, self.main_img_size)
        self._cb_ref = None
        self.passed = 0
        self.tested_pcs: set[int] = set()

    def run_both(
        self,
        pc: int,
        x_in: dict[int, int] = None,
        s_in: dict[int, float] = None,
        q_in: dict[int, int] = None,
        mem_init: dict[int, bytes] = None,
        check_ranges: list[tuple[int, int]] = None,
        stubs: dict[int, callable] = None,
        check_x0: bool = False,
        check_x0_w: bool = False,
        check_s0: bool = False,
        check_s012: bool = False,
        label: str = "",
    ):
        x_in = x_in or {}
        s_in = s_in or {}
        q_in = dict(q_in or {})
        for r, fval in s_in.items():
            q_in[r] = f32_bits(fval)
        mem_init = mem_init or {}
        check_ranges = check_ranges or []
        stubs = stubs or {}

        sp_init = STACK_BASE + STACK_SIZE - 0x4000

        main_patches = []
        for addr, data in mem_init.items():
            if MAIN_BASE <= addr < MAIN_BASE + self.main_img_size:
                off = addr - MAIN_BASE
                main_patches.append((addr, bytes(self.main_img_clean[off:off + len(data)])))
        for addr, sz in check_ranges:
            if MAIN_BASE <= addr < MAIN_BASE + self.main_img_size:
                off = addr - MAIN_BASE
                main_patches.append((addr, bytes(self.main_img_clean[off:off + sz])))

        max_heap = HEAP_BASE + 0x40000
        for a, d in mem_init.items():
            if a >= HEAP_BASE:
                max_heap = max(max_heap, a + len(d))
        for a, sz in check_ranges:
            if a >= HEAP_BASE:
                max_heap = max(max_heap, a + sz)
        zero_len = min(HEAP_SIZE, ((max_heap - HEAP_BASE) + 0xFFF) & ~0xFFF)
        zero_buf = b"\x00" * zero_len

        callee_x_sentinels = [0x1111000000000000 + i * 0x101 for i in range(11)] + [RET_LR]
        callee_v_sentinels = [
            int.from_bytes(struct.pack("<QQ", 0xAAAA0000 + i, 0xBBBB0000 + i), "little")
            for i in range(8)
        ]

        # ---- 1. Unicorn ARM64 ----
        self.mu.mem_write(HEAP_BASE, zero_buf)
        self.mu.mem_write(STACK_BASE, b"\x00" * STACK_SIZE)
        for addr, data in mem_init.items():
            self.mu.mem_write(addr, data)

        uc_log = []

        def uc_get_x(r): return self.mu.reg_read(UC_XREGS[r])
        def uc_set_x(r, v): self.mu.reg_write(UC_XREGS[r], v & 0xFFFFFFFFFFFFFFFF)
        def uc_get_q(r): return self.mu.reg_read(UC_QREGS[r])
        def uc_set_q(r, v): self.mu.reg_write(UC_QREGS[r], v & ((1 << 128) - 1))
        def uc_get_s_bits(r): return self.mu.reg_read(UC_QREGS[r]) & 0xFFFFFFFF
        def uc_set_s_bits(r, u): self.mu.reg_write(UC_QREGS[r], u & 0xFFFFFFFF)
        def uc_get_s(r): return bits_f32(uc_get_s_bits(r))
        def uc_set_s(r, val): uc_set_s_bits(r, f32_bits(val))
        def uc_get_sp(): return self.mu.reg_read(UC_ARM64_REG_SP)
        def uc_get_lr(): return self.mu.reg_read(UC_ARM64_REG_X30)
        def uc_rd(a, sz): return bytes(self.mu.mem_read(a, sz))
        def uc_wr(a, b): self.mu.mem_write(a, b)

        uc_ctx = StubCtx(uc_get_x, uc_set_x, uc_get_q, uc_set_q,
                         uc_get_s, uc_set_s, uc_get_s_bits, uc_set_s_bits,
                         uc_get_sp, uc_get_lr, uc_rd, uc_wr, uc_log)

        all_uc_stubs = dict(DEFAULT_LIBC_STUBS)
        all_uc_stubs.update(stubs)
        hooks = []
        self.mu.ctl_remove_cache(pc, pc + 4)
        for s_addr, s_fn in all_uc_stubs.items():
            self.mu.ctl_remove_cache(s_addr, s_addr + 4)
            def _make_hook(fn, sa):
                def _hook(uc, address, size, user_data):
                    fn(uc_ctx, sa)
                    lr = uc.reg_read(UC_ARM64_REG_X30)
                    uc.reg_write(UC_ARM64_REG_PC, lr)
                return _hook
            hooks.append(self.mu.hook_add(UC_HOOK_CODE, _make_hook(s_fn, s_addr), begin=s_addr, end=s_addr))

        for r in range(9):
            self.mu.reg_write(UC_XREGS[r], x_in.get(r, 0) & 0xFFFFFFFFFFFFFFFF)
        for r in range(8):
            self.mu.reg_write(UC_QREGS[r], q_in.get(r, 0) & ((1 << 128) - 1))
        for reg, val in zip(UC_CALLEE_SAVED, callee_x_sentinels):
            self.mu.reg_write(reg, val)
        for reg, val in zip(UC_V_CALLEE, callee_v_sentinels):
            self.mu.reg_write(reg, val)
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)

        try:
            self.mu.emu_start(pc, RET_LR, timeout=5_000_000, count=500_000)
        except Exception as e:
            cur_pc = self.mu.reg_read(UC_ARM64_REG_PC)
            cur_lr = self.mu.reg_read(UC_ARM64_REG_X30)
            raise AssertionError(
                f"[{label}] PC=0x{pc:08x}: Unicorn crashed at 0x{cur_pc:08x} (LR=0x{cur_lr:08x}): {e}"
            ) from e
        finally:
            for hk in hooks:
                self.mu.hook_del(hk)
            for s_addr in all_uc_stubs:
                self.mu.ctl_remove_cache(s_addr, s_addr + 4)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_s = [self.mu.reg_read(UC_QREGS[i]) & 0xFFFFFFFF for i in range(3)]
        uc_sp = self.mu.reg_read(UC_ARM64_REG_SP)
        uc_mem = {a: bytes(self.mu.mem_read(a, sz)) for a, sz in check_ranges}

        for addr, orig in reversed(main_patches):
            self.mu.mem_write(addr, orig)

        # ---- 2. Host C HLE ----
        base_ptr = ctypes.addressof(self.arena)
        ctypes.memset(base_ptr + HEAP_BASE, 0, zero_len)
        ctypes.memset(base_ptr + STACK_BASE, 0, STACK_SIZE)
        for addr, data in mem_init.items():
            ctypes.memmove(base_ptr + addr, data, len(data))

        c_log = []
        cpu = Cpu()
        cpu.mem = base_ptr
        cpu.sp = sp_init
        for r in range(9):
            cpu.x[r] = x_in.get(r, 0) & 0xFFFFFFFFFFFFFFFF
        for r in range(8):
            val = q_in.get(r, 0) & ((1 << 128) - 1)
            bs = val.to_bytes(16, "little")
            for k in range(16):
                cpu.v[r].b[k] = bs[k]
        for i, val in enumerate(callee_x_sentinels):
            cpu.x[19 + i] = val
        for i, val in enumerate(callee_v_sentinels):
            bs = val.to_bytes(16, "little")
            for k in range(16):
                cpu.v[8 + i].b[k] = bs[k]

        def c_get_x(r): return cpu.x[r]
        def c_set_x(r, v): cpu.x[r] = v & 0xFFFFFFFFFFFFFFFF
        def c_get_q(r): return int.from_bytes(bytes(cpu.v[r].b), "little")
        def c_set_q(r, v):
            bs = (v & ((1 << 128) - 1)).to_bytes(16, "little")
            for k in range(16):
                cpu.v[r].b[k] = bs[k]
        def c_get_s_bits(r): return struct.unpack("<I", bytes(cpu.v[r].b[:4]))[0]
        def c_set_s_bits(r, u):
            bs = struct.pack("<I", u & 0xFFFFFFFF) + b"\x00" * 12
            for k in range(16):
                cpu.v[r].b[k] = bs[k]
        def c_get_s(r): return bits_f32(c_get_s_bits(r))
        def c_set_s(r, val): c_set_s_bits(r, f32_bits(val))
        def c_get_sp(): return cpu.sp
        def c_get_lr(): return cpu.x[30]
        def c_rd(a, sz): return ctypes.string_at(base_ptr + a, sz)
        def c_wr(a, b): ctypes.memmove(base_ptr + a, b, len(b))

        c_ctx = StubCtx(c_get_x, c_set_x, c_get_q, c_set_q,
                        c_get_s, c_set_s, c_get_s_bits, c_set_s_bits,
                        c_get_sp, c_get_lr, c_rd, c_wr, c_log)

        def on_guest_call(cpu_ptr, addr):
            fn = all_uc_stubs.get(addr)
            if fn is None:
                raise RuntimeError(f"[{label}] Unexpected C guest_call to 0x{addr:08x}")
            fn(c_ctx, addr)

        self._cb_ref = GUEST_CALL_CB(on_guest_call)
        self.lib.test_set_guest_callback(self._cb_ref)

        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"PC 0x{pc:08x} not found in table!"

        c_mem = {a: ctypes.string_at(base_ptr + a, sz) for a, sz in check_ranges}
        for addr, orig in reversed(main_patches):
            ctypes.memmove(base_ptr + addr, orig, len(orig))

        # ---- 3. Assertions ----
        assert cpu.sp == uc_sp == sp_init, f"[{label}] SP mismatch: c={cpu.sp:#x} uc={uc_sp:#x} init={sp_init:#x}"
        for i, val in enumerate(callee_x_sentinels):
            assert cpu.x[19 + i] == val, f"[{label}] Callee-saved x[{19+i}] clobbered: {cpu.x[19+i]:#x} != {val:#x}"
        for i, val in enumerate(callee_v_sentinels):
            got = int.from_bytes(bytes(cpu.v[8 + i].b), "little")
            assert got == val, f"[{label}] Callee-saved v[{8+i}] clobbered"

        if check_x0:
            assert cpu.x[0] == uc_x0, f"[{label}] PC=0x{pc:08x} x0 mismatch: C=0x{cpu.x[0]:016x} UC=0x{uc_x0:016x}"
        if check_x0_w:
            assert (cpu.x[0] & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), (
                f"[{label}] PC=0x{pc:08x} w0 mismatch: C=0x{cpu.x[0]&0xFFFFFFFF:08x} UC=0x{uc_x0&0xFFFFFFFF:08x}"
            )
        if check_s0:
            c_s0 = c_get_s_bits(0)
            assert c_s0 == uc_s[0], (
                f"[{label}] PC=0x{pc:08x} s0 mismatch: C=0x{c_s0:08x} ({bits_f32(c_s0)!r}) "
                f"UC=0x{uc_s[0]:08x} ({bits_f32(uc_s[0])!r})"
            )
        if check_s012:
            for k in range(3):
                ck = c_get_s_bits(k)
                assert ck == uc_s[k], (
                    f"[{label}] PC=0x{pc:08x} s{k} mismatch: C=0x{ck:08x} ({bits_f32(ck)!r}) "
                    f"UC=0x{uc_s[k]:08x} ({bits_f32(uc_s[k])!r})"
                )

        assert c_log == uc_log, f"[{label}] PC=0x{pc:08x} callee log mismatch:\n  C ={c_log}\n  UC={uc_log}"

        for a, sz in check_ranges:
            if c_mem[a] != uc_mem[a]:
                for off in range(sz):
                    if c_mem[a][off] != uc_mem[a][off]:
                        raise AssertionError(
                            f"[{label}] PC=0x{pc:08x} mem mismatch at 0x{a+off:08x} (+0x{off:x}): "
                            f"C={c_mem[a][off:off+16].hex()} UC={uc_mem[a][off:off+16].hex()}"
                        )

        self.passed += 1
        self.tested_pcs.add(pc)


# ============================================================================
# Priority 4 Tests (7 PCs)
# ============================================================================
def test_priority_4(h: Harness, rng: random.Random):
    print("Testing Priority 4 (7 PCs: FieldCol & NonGrp leaves)...")
    B = HEAP_BASE + 0x1000

    # 1. 0x01044c50
    for p890, p8a0 in [(0, B + 0x200), (B + 0x300, B + 0x200)]:
        h.run_both(0x01044C50, x_in={0: B},
                   mem_init={B + 0x890: u64(p890), B + 0x8A0: u64(p8a0)},
                   check_x0=True, label=f"01044c50_{p890:#x}")

    # 2. 0x01a1e8c0
    mgr_slot = 0x04509B48
    tbl_va = B + 0x1000
    arr_va = B + 0x1400
    self_va = B + 0x2000
    for mgr_v, item_id, min_id, cap, ent_v in [
        (0, 50, 10, 100, B + 0x500),
        (1, 5, 10, 100, B + 0x500),
        (1, 110, 10, 100, B + 0x500),
        (1, 50, 10, 100, 0),
        (1, 50, 10, 100, B + 0x500),
        (1, 0x10000 + 50, 10, 100, B + 0x500),
    ]:
        mem = {
            mgr_slot: u64(mgr_v),
            self_va + 0x57E58: u64(tbl_va),
            tbl_va + 0x1F8: u16(min_id),
            tbl_va + 0x1D8: u32(cap),
            tbl_va + 0x1E0: u64(arr_va),
            arr_va + 40 * 8: u64(ent_v),
        }
        h.run_both(0x01A1E8C0, x_in={0: self_va, 1: item_id}, mem_init=mem,
                   check_x0_w=True, label=f"01a1e8c0_{mgr_v}_{item_id}_{ent_v:#x}")

    # 3. 0x01176df0
    col = B + 0x100
    v0, v1, v2 = B + 0x6000, B + 0x6010, B + 0x6020
    cases_76df0 = [
        (0, 1.0, 0.5, (0, 0.0, 0), (5, 2.0, 0), (0, 1.0, 5)),
        (1, 1.0, 0.5, (0, 0.0, 0), (5, 2.0, 0), (0, 1.0, 5)),
        (0, 5.0, 0.5, (0, 0.0, 0), (5, 2.0, 0), (0, 1.0, 5)),  # ymax < hlim
        (0, -5.0, 0.5, (0, 0.0, 0), (5, 2.0, 0), (0, 1.0, 5)), # ymin > hlim
        (0, 1.0, 0.0, (0, 1.0, 0), (0, 1.0, 0), (5, 1.0, 5)),  # degen edge 1
        (0, 1.0, 0.0, (0, 1.0, 0), (5, 1.0, 0), (5, 1.0, 0)),  # degen edge 2
        (0, 1.0, 0.0, (0, 1.0, 0), (5, 1.0, 0), (0, 1.0, 0)),  # degen edge 3
    ]
    for ci, (fl, f4, f5, p0, p1, p2) in enumerate(cases_76df0):
        mem = {
            col + 0x4CC2: u8(fl), col + 0x0C: f32(f4), col + 0x38: f32(f5),
            v0: vec3(*p0), v1: vec3(*p1), v2: vec3(*p2),
        }
        h.run_both(0x01176DF0, x_in={0: col, 1: v0, 2: v1, 3: v2}, mem_init=mem,
                   check_x0_w=True, label=f"01176df0_{ci}")

    # 4. 0x0101aee0
    dst = B + 0x100
    for ci, (p0, p1, p2) in enumerate([
        ((1.25, -2.5, 3.0), (4.5, 1.0, -1.5), (-0.75, 5.25, 2.0)),
        ((1.0, 2.0, 3.0), (1.0, 2.0, 3.0), (1.0, 2.0, 3.0)),  # zero-area
        ((-3.3, 7.1, -0.4), (2.2, -1.9, 5.8), (6.4, 0.3, -4.1)),
    ]):
        mem = {v0: vec3(*p0), v1: vec3(*p1), v2: vec3(*p2)}
        h.run_both(0x0101AEE0, x_in={0: dst, 1: v0, 2: v1, 3: v2}, mem_init=mem,
                   check_ranges=[(dst, 0x48)], label=f"0101aee0_{ci}")

    # 5. 0x011749c0
    def st_1176b10(ctx: StubCtx, addr: int):
        sp = ctx.get_sp()
        ctx.log.append((
            addr, ctx.get_x(0),
            ctx.rd(ctx.get_x(1), 12), ctx.rd(ctx.get_x(2), 12),
            ctx.rd(ctx.get_x(3), 12), ctx.rd(ctx.get_x(4), 12),
            ctx.get_x(5) & 0xFFFFFFFF, ctx.get_x(6) & 0xFFFFFFFF, ctx.get_x(7),
            ctx.rd(sp, 1)[0], ctx.rd(sp + 8, 1)[0],
        ))
    self_49c0 = B + 0x100
    grid_va   = B + 0x400
    h0_va, h1_va, up_va = B + 0x6000, B + 0x6020, B + 0x6040
    cases_49c0 = [
        (1, 0, 0, (0.0, 1.0, 2.0), (0.0, 1.0, 2.0), 0.5),
        (2, 0, 0, (0.0, 1.0, 2.0), (0.0, 1.0, 2.0), 0.5),
        (3, 0, 0, (0.0, 1.0, 2.0), (0.0, 1.0, 2.0), 0.5),
        (4, 8, 1, (0.0, 1.0, 2.0), (0.0, 4.0, 4.0), 0.5),      # path_b attr=8
        (4, 0x1c, 1, (0.0, 1.0, 2.0), (0.0, 4.0, 4.0), 0.5),   # path_b attr=0x1c
        (4, 5, 1, (0.0, 1.0, 2.0), (0.0, 4.0, 4.0), 0.5),      # path_b attr=5
        (4, 8, 0, (0.0, 1.0, 2.0), (0.0, 4.0, 4.0), 0.5),      # path_b flag=0
        (4, 0, 0, (1.0, 1.1, 1.2), (1.0, 1.1, 1.2), 5.0),      # span < thr, >= -1.25
        (4, 0, 0, (1.0, 1.1, 1.2), (1.0, -2.0, 1.2), 5.0),     # span < thr, < -1.25
        (4, 0, 0, (0.0, 5.0, 2.0), (0.0, 5.0, 2.0), 1.0),      # span >= thr
        (0, 0, 0, (0.0, 1.0, 2.0), (0.0, 4.0, 4.0), 0.5),      # default path_b
        (5, 0, 0, (0.0, 5.0, 2.0), (0.0, 1.0, 2.0), 1.0),      # default early ret (span>=thr)
        (0, 0, 0, (1.0, 1.1, 1.2), (1.0, -2.0, -2.0), 5.0),    # default w23=1
        (0, 0, 0, (1.0, 1.1, 1.2), (1.0, 1.1, 1.2), 5.0),      # default h1 span<thr early ret
        (0, 0, 0, (1.0, 1.1, 1.2), (0.0, 1.1, 1.2), 0.5),      # default h1 span>=thr w23=2
    ]
    for ci, (w5, w6, fl4c99, h0, h1, thr) in enumerate(cases_49c0):
        mem = {
            self_49c0 + 0x20: f32(5.0),
            self_49c0 + 0x28: f32(thr),
            grid_va + 0x4C99: u8(fl4c99),
            h0_va: vec3(*h0), h1_va: vec3(*h1),
            up_va + 8: i32(7) + i32(-3),
        }
        h.run_both(0x011749C0,
                   x_in={0: self_49c0, 1: grid_va, 2: h0_va, 3: h1_va, 4: up_va, 5: w5, 6: w6},
                   mem_init=mem, stubs={0x01176B10: st_1176b10},
                   label=f"011749c0_{ci}")

    # 6. 0x0115e690
    tri_va = B + 0x100
    o2, o3, o4, o5 = B + 0x200, B + 0x210, B + 0x220, B + 0x230
    cases_5e690 = [
        (1.0, (0, 2.0, 0), (4, 3.0, 2), (2, 5.0, 6)),   # all >= 0
        (5.0, (0, 2.0, 0), (4, 3.0, 2), (2, 1.0, 6)),   # all <= 0
        (2.5, (1, 4.0, 2), (5, 1.0, 3), (2, 2.0, 7)),   # d0>0, d1<=0, d2<=0 (w8=0)
        (2.5, (1, 1.0, 2), (5, 4.0, 3), (2, 3.0, 7)),   # d0<0, d1>=0, d2>=0 (w8=0)
        (2.5, (1, 1.0, 2), (5, 4.0, 3), (2, 2.0, 7)),   # d0<=0, d1>0, d2<=0 (w8=1)
        (2.5, (1, 4.0, 2), (5, 1.0, 3), (2, 3.0, 7)),   # d0>=0, d1<0, d2>=0 (w8=1)
        (2.5, (1, 1.0, 2), (5, 2.0, 3), (2, 5.0, 7)),   # w8=2
        (2.5, (1, 4.0, 2), (5, 3.0, 3), (2, 1.0, 7)),   # w8=2 neg
        (2.5, (1, 2.5, 2), (5, 2.5 + 1e-8, 3), (2, 2.5 - 1e-8, 7)), # eps degen
    ]
    for ci, (y, p0, p1, p2) in enumerate(cases_5e690):
        mem = {tri_va + 0x08: vec3(*p0), tri_va + 0x14: vec3(*p1), tri_va + 0x20: vec3(*p2)}
        h.run_both(0x0115E690, x_in={1: tri_va, 2: o2, 3: o3, 4: o4, 5: o5},
                   s_in={0: y}, mem_init=mem,
                   check_ranges=[(o2, 4), (o3, 4), (o4, 4), (o5, 4)],
                   check_x0_w=True, label=f"0115e690_{ci}")

    # 7. 0x0118d8f0
    VFN_COL_30 = STUB_BASE + 0x100
    VFN_COL_50 = STUB_BASE + 0x104
    VFN_CB_10  = STUB_BASE + 0x108
    VFN_CB_00  = STUB_BASE + 0x10C
    VFN_FLT_10 = STUB_BASE + 0x110
    VFN_FLT_00 = STUB_BASE + 0x114
    pos_ret = B + 0x900
    def make_d8f0_stubs(hit_30, flt_en, flt_res, cb_en):
        def st30(ctx, addr):
            ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1)))
            ctx.wr(ctx.get_x(2), vec3(1.5, 2.5, 3.5))
            ctx.wr(ctx.get_x(3), vec3(-0.8, 0.0, 1.2))
            ctx.set_x(0, hit_30)
        def st50(ctx, addr):
            ctx.log.append((addr, ctx.get_x(0)))
            ctx.set_x(0, pos_ret)
        def st_cb10(ctx, addr):
            ctx.log.append((addr, ctx.get_x(0)))
            ctx.set_x(0, cb_en)
        def st_cb00(ctx, addr):
            ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1)))
        def st_f10(ctx, addr):
            ctx.log.append((addr, ctx.get_x(0)))
            ctx.set_x(0, flt_en)
        def st_f00(ctx, addr):
            ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            ctx.set_x(0, flt_res)
        return {
            VFN_COL_30: st30, VFN_COL_50: st50,
            VFN_CB_10: st_cb10, VFN_CB_00: st_cb00,
            VFN_FLT_10: st_f10, VFN_FLT_00: st_f00,
        }
    mgr_va = B + 0x100
    a_va   = B + 0x200
    b_va   = B + 0x400
    vt_col = B + 0x600
    vt_cb  = B + 0x700
    vt_flt = B + 0x800
    for ci, (w40_a, w40_b, hit30, flt_en, flt_res, cb_en) in enumerate([
        (10, 20, 1, 0, 1, 1),
        (10, 0x201, 1, 1, 1, 0),
        (0, 20, 1, 1, 0, 1),
        (0x201, 20, 0, 0, 1, 1),
    ]):
        off_node = 0x10
        mem = {
            pos_ret: vec3(9.0, 8.0, 7.0),
            vt_col + 0x30: u64(VFN_COL_30), vt_col + 0x50: u64(VFN_COL_50),
            vt_cb + 0x00: u64(VFN_CB_00), vt_cb + 0x10: u64(VFN_CB_10),
            vt_flt + 0x00: u64(VFN_FLT_00), vt_flt + 0x10: u64(VFN_FLT_10),
            mgr_va + 0x10: u64(b_va + off_node),
            mgr_va + 0x1C: i32(off_node),
            a_va + 0x00: u64(vt_col), a_va + 0x18: u8(0), a_va + 0x28: f32(-0.1),
            a_va + 0x30: f32(-0.2), a_va + 0x34: f32(0.1), a_va + 0x3C: f32(0.2),
            a_va + 0x40: u32(w40_a), a_va + 0x70: u64(vt_cb), a_va + 0x90: u64(vt_flt),
            b_va + 0x00: u64(vt_col), b_va + 0x18: u8(0), b_va + 0x40: u32(w40_b),
            b_va + 0x58: u32(0x42), b_va + 0x64: u32(0xAA),
            b_va + 0x70: u64(vt_cb), b_va + 0x90: u64(vt_flt),
            b_va + off_node + 8: u64(mgr_va + 8),
        }
        h.run_both(0x0118D8F0, x_in={0: mgr_va, 1: a_va}, mem_init=mem,
                   check_ranges=[(a_va, 0xD8)],
                   stubs=make_d8f0_stubs(hit30, flt_en, flt_res, cb_en),
                   label=f"0118d8f0_{ci}")
    # Null self & inactive self
    h.run_both(0x0118D8F0, x_in={0: mgr_va, 1: 0}, label="0118d8f0_null")


# ============================================================================
# Priority 1 Tests (9 PCs: AS Engine)
# ============================================================================
def test_priority_1(h: Harness, rng: random.Random):
    print("Testing Priority 1 (9 PCs: AS Engine)...")
    B = HEAP_BASE + 0x1000

    # 1. 0x02f43e20
    V_A0 = STUB_BASE + 0x200
    V_A8 = STUB_BASE + 0x204
    V_48 = STUB_BASE + 0x208
    V_50 = STUB_BASE + 0x20C
    dbg_va = B + 0x100
    ctrl_va = B + 0x300
    bld_va = B + 0x400
    bld_vt = B + 0x500
    ui_arr = B + 0x700
    o_va   = B + 0x900
    o_vt   = B + 0xA00
    name0  = B + 0xC00
    def st_a0(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF))
        ctx.set_x(0, 2)
    def st_a8(ctx, addr):
        i = ctx.get_x(2) & 0xFFFFFFFF
        ctx.log.append((addr, ctx.get_x(0), i))
        dst = ctx.get_x(3)
        ctx.wr(dst, u64(name0) + f32(0.25 + i) + f32(0.75 + i))
    def st_48(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF,
                        ctx.rd(ctx.get_x(2), 16), ctx.rd(ctx.get_x(3), 4)))
    def st_50(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_s_bits(0)))
    mem = {
        name0: b"Wait\x00",
        dbg_va + 0x110: u64(1), dbg_va + 0xB8: u64(ctrl_va),
        dbg_va + 0x118: u32(2), dbg_va + 0x120: u64(ui_arr),
        ctrl_va + 0x28: u64(bld_va),
        bld_va: u64(bld_vt), bld_vt + 0xA0: u64(V_A0), bld_vt + 0xA8: u64(V_A8),
        o_va: u64(o_vt), o_vt + 0x48: u64(V_48), o_vt + 0x50: u64(V_50),
        ui_arr + 0x08: u64(o_va), ui_arr + 0x10: u64(o_va), ui_arr + 0x18: u64(o_va),
        ui_arr + 0x28: u64(o_va), ui_arr + 0x30: u64(o_va), ui_arr + 0x38: u64(o_va),
    }
    h.run_both(0x02F43E20, x_in={0: dbg_va}, mem_init=mem,
               stubs={V_A0: st_a0, V_A8: st_a8, V_48: st_48, V_50: st_50},
               label="02f43e20_active")
    h.run_both(0x02F43E20, x_in={0: dbg_va}, mem_init={dbg_va + 0x110: u64(0)},
               label="02f43e20_null")

    # 2. 0x02f44020
    V_98 = STUB_BASE + 0x210
    V_38 = STUB_BASE + 0x214
    def st_243b0(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0)))
        ctx.set_x(0, 1)
    def st_98(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF))
        ctx.set_x(0, name0)
    def st_38(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF))
        ctx.set_x(0, name0)
    def st_276c0(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.rd(ctx.get_x(1), 16),
                        ctx.get_x(2) & 0xFFFFFFFF, ctx.get_x(3) & 0xFFFFFFFF, ctx.get_x(4) & 0xFFFFFFFF))
    larr = B + 0x1000
    lay0 = B + 0x1100
    lay1 = B + 0x1200
    earr = B + 0x1300
    sub0 = B + 0x1500
    sub_vt = B + 0x1600
    pend_off = B + 0x1700
    res_h = B + 0x1740
    res_p = B + 0x1780
    mem = {
        name0: b"Run\x00",
        dbg_va + 0xE0: u32(2), dbg_va + 0xE8: u64(earr), dbg_va + 0xB8: u64(ctrl_va),
        ctrl_va + 0x18: u32(2), ctrl_va + 0x20: u64(larr), ctrl_va + 0x28: u64(bld_va),
        bld_va: u64(bld_vt), bld_vt + 0x98: u64(V_98),
        larr + 0x00: u64(lay0), larr + 0x10: u64(lay1),
        lay0 + 0x68: u8(1), lay0 + 0x18: u64(sub0),
        lay1 + 0x68: u8(1), lay1 + 0x18: u64(sub0),
        sub0: u64(sub_vt), sub_vt + 0x38: u64(V_38),
        earr + 0x00: u32(100005), earr + 0x18: u8(1), earr + 0x08: u64(pend_off), earr + 0x10: u64(res_h),
        earr + 0x78: u32(42), earr + 0x78 + 0x18: u8(1), earr + 0x78 + 0x08: u64(0),
        pend_off: i32(0x10),
        res_h + 8: u64(res_p), res_p + 0x24: i32(0x20),
    }
    h.run_both(0x02F44020, x_in={0: dbg_va}, mem_init=mem,
               check_ranges=[(earr, 0xF0)],
               stubs={0x02F243B0: st_243b0, V_98: st_98, V_38: st_38, 0x02F276C0: st_276c0},
               label="02f44020_both_paths")
    # Cold error path: i >= n_lay calls 0x02990820
    mem_cold = dict(mem)
    mem_cold[ctrl_va + 0x18] = u32(1)
    mem_cold[ctrl_va + 0x50] = u64(res_h)
    mem_cold[res_p + 0x08] = i32(0x10)
    mem_cold[res_h + 0x10] = u64(res_h)
    def st_990820(ctx, a):
        ctx.log.append((a, ctx.rd(ctx.get_x(0), 24), ctx.get_x(1), ctx.get_x(2)))
    h.run_both(0x02F44020, x_in={0: dbg_va}, mem_init=mem_cold,
               check_ranges=[(earr, 0xF0)],
               stubs={0x02F243B0: st_243b0, V_98: st_98, V_38: st_38,
                      0x02F276C0: st_276c0, 0x02990820: st_990820},
               label="02f44020_cold_err")

    # 3. 0x02f2ac70 (tests all 4 quat branches via inlined 0x02a3bbb0!)
    V_58 = STUB_BASE + 0x220
    V_60 = STUB_BASE + 0x224
    V_78 = STUB_BASE + 0x228
    quats = [
        (0.0, 0.0, 0.0, 1.0),
        (0.95, 0.1, 0.2, 0.2),
        (0.1, 0.95, 0.2, 0.2),
        (0.1, 0.2, 0.95, 0.2),
    ]
    quats = [tuple(c / math.sqrt(sum(v * v for v in q)) for c in q) for q in quats]
    def st_58(ctx, addr): ctx.log.append((addr, ctx.get_x(0))); ctx.set_x(0, 1)
    def st_60(ctx, addr): ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF)); ctx.set_x(0, 4)
    def st_78(ctx, addr):
        j = ctx.get_x(4) & 0xFFFFFFFF
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(3) & 0xFFFFFFFF, j))
        ctx.wr(ctx.get_x(1), quat_to_mat34(quats[j], (1.0 + j, -2.0 + j, 3.5 - j)))
        ctx.wr(ctx.get_x(2), vec3(1.0, 1.0, 1.0))
    sb_va = B + 0x100
    marr  = B + 0x200
    barr  = B + 0x300
    mem = {
        sb_va + 8: u32(1), sb_va + 0x10: u64(marr),
        marr + 0: u32(4), marr + 8: u64(barr),
        bld_va: u64(bld_vt),
        bld_vt + 0x58: u64(V_58), bld_vt + 0x60: u64(V_60), bld_vt + 0x78: u64(V_78),
    }
    h.run_both(0x02F2AC70, x_in={0: sb_va, 1: bld_va}, mem_init=mem,
               check_ranges=[(sb_va, 0x20), (barr, 4 * 0x28)],
               stubs={V_58: st_58, V_60: st_60, V_78: st_78},
               label="02f2ac70_all4_quat_cases")
    h.run_both(0x02F2AC70, x_in={0: sb_va, 1: 0}, label="02f2ac70_null")

    # 4. 0x02f23f80
    def make_log_stub(tag):
        def fn(ctx, addr):
            ctx.log.append((tag, addr, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))
        return fn
    lay_va = B + 0x100
    ctx_va = B + 0x300
    lst_va = B + 0x500
    p18_va = B + 0x600
    x8_va  = B + 0x640
    hdr_va = B + 0x680
    narr   = B + 0x700
    def st_as_ctx(tag):
        def fn(ctx, addr):
            p = ctx.get_x(1)
            # Check all 4 fields of ASCalcCtx: +0x00(p18), +0x08(layer), +0x10(dt/0), +0x18(clip_ctx=x1)!
            ctx.log.append((tag, addr, ctx.get_x(0), p, ctx.get_x(2),
                            ctx.rd(p, 0x14), ctx.rd(p + 0x18, 8)))
        return fn
    for w3_v, p28_v, p38_fl in [(1, B + 0x800, 0), (0, B + 0x800, 0), (1, B + 0x800, 1)]:
        mem = {
            lay_va + 0x18: u64(p18_va), lay_va + 0x28: u64(p28_v), lay_va + 0x30: u64(B + 0x820),
            lay_va + 0x38: u64(B + 0x840), lay_va + 0x40: u64(B + 0x860),
            lay_va + 0x70: u64(B + 0x880), lay_va + 0x90: u64(B + 0x8A0), lay_va + 0xAC: u8(3),
            B + 0x840 + 0xF0: u8(p38_fl),
            p18_va + 0x10: u64(x8_va), x8_va + 8: u64(hdr_va), x8_va + 0x38: u32(4), x8_va + 0x40: u64(narr),
            hdr_va + 0x10: i32(2), narr + 16: u64(B + 0x900),
        }
        stubs = {
            0x02F3E6B0: st_as_ctx("e6b0"), 0x02F246A0: make_log_stub("46a0"),
            0x02F25630: make_log_stub("5630"), 0x02F32F50: make_log_stub("2f50"),
        }
        h.run_both(0x02F23F80, x_in={0: lay_va, 1: ctx_va, 2: lst_va, 3: w3_v}, mem_init=mem,
                   check_ranges=[(lay_va, 0xC0), (ctx_va, 0xC0)],
                   stubs=stubs, label=f"02f23f80_{w3_v}_{p38_fl}")

    # 5. 0x02f23cd0
    act_arr = B + 0x1000
    p98_va  = B + 0x1400
    dbg2    = B + 0x1600
    def st_log3(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
    def st_36a0(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.get_s_bits(0)))
    def st_42c0(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1) & 0xFF, ctx.rd(ctx.get_x(2), 16)))
    for gen0, f0_init, f4_init, dbg_fl in [(5, 0, 1, 1), (0xFFFFFFFF, 1, 2, 0)]:
        mem = {
            name0: b"Idle\x00",
            lay_va + 0x10: u64(name0), lay_va + 0x18: u64(p18_va),
            lay_va + 0x28: u64(B + 0x800), lay_va + 0x30: u64(B + 0x820),
            lay_va + 0x38: u64(dbg2), lay_va + 0x40: u64(B + 0x860),
            lay_va + 0x48: u32(3), lay_va + 0x50: u64(act_arr),
            lay_va + 0x68: u32(1), lay_va + 0x70: u64(B + 0x880), lay_va + 0x78: u32(gen0),
            lay_va + 0x90: u64(B + 0x8A0), lay_va + 0x98: u64(p98_va), lay_va + 0xAC: u8(2),
            lay_va + 0xF0: u32(f0_init), lay_va + 0xF4: u32(f4_init), lay_va + 0x138: u32(2),
            dbg2 + 0xDC: u8(dbg_fl), dbg2 + 0xF0: u8(0),
            p18_va + 0x10: u64(x8_va), x8_va + 8: u64(hdr_va), x8_va + 0x38: u32(4), x8_va + 0x40: u64(narr),
            hdr_va + 0x10: i32(1), narr + 8: u64(B + 0x900),
            # act_arr[0]: matches gen0, bit 3 clear -> 02f37c50
            act_arr + 0x70: u64(B + 0x1800), act_arr + 0x7C: u32(gen0), act_arr + 0x7A: u8(0),
            # act_arr[1]: stale gen -> 02f34b80 + 02f38790
            act_arr + 0x98 + 0x70: u64(B + 0x1840), act_arr + 0x98 + 0x7C: u32(gen0 ^ 1),
        }
        stubs = {
            0x02F3E380: st_as_ctx("e380"), 0x02F246A0: st_log3, 0x02F25630: make_log_stub("5630"),
            0x02F32F50: st_log3, 0x02F236A0: st_36a0, 0x02F37C50: st_log3,
            0x02F34B80: st_as_ctx("4b80"), 0x02F38790: st_log3, 0x02F2A0C0: st_log3,
            0x02F442C0: st_42c0, 0x02F43F40: make_log_stub("3f40"),
        }
        h.run_both(0x02F23CD0, x_in={0: lay_va, 1: ctx_va, 2: lst_va}, s_in={0: 0.0166667},
                   mem_init=mem, check_ranges=[(lay_va, 0x140), (ctx_va, 0xC0), (p98_va, 0xC0)],
                   stubs=stubs, label=f"02f23cd0_{gen0:#x}_{dbg_fl}")

    # 6. 0x02f24910 (both fast path <= max AND heapsort overflow > max with ties & flags!)
    V_E0 = STUB_BASE + 0x230
    V_A0_2 = STUB_BASE + 0x234
    V_30 = STUB_BASE + 0x238
    V_38_2 = STUB_BASE + 0x23C
    V_40 = STUB_BASE + 0x240
    def make_4910_stubs(max_skel, max_vis, max_mat):
        def s_e0(ctx, addr): ctx.log.append(("e0", ctx.get_x(1) & 0xFFFFFFFF))
        def s_a0(ctx, addr):
            ch = ctx.get_x(1) & 0xFFFFFFFF
            ctx.log.append(("a0", ch))
            ctx.set_x(0, max_skel if ch == 0 else (max_mat if ch == 3 else max_vis))
        def s_30(ctx, addr):
            ctx.log.append(("30", ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF,
                            ctx.get_x(3), ctx.get_x(4) & 0xFFFFFFFF, ctx.get_x(5) & 0xFFFFFFFF,
                            ctx.get_s_bits(0), ctx.get_s_bits(1)))
        def s_38(ctx, addr):
            ctx.log.append(("38", ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF,
                            ctx.get_x(3) & 0xFFFFFFFF, ctx.get_s_bits(0)))
        def s_40(ctx, addr):
            ctx.log.append(("40", ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF,
                            ctx.get_s_bits(0), ctx.get_s_bits(1)))
        return {V_E0: s_e0, V_A0_2: s_a0, V_30: s_30, V_38_2: s_38, V_40: s_40}

    clip_va = B + 0x2000
    sk_arr  = B + 0x4000
    vi_arr  = B + 0x4100
    mt_arr  = B + 0x4200
    sk_ents = B + 0x4400
    vi_ents = B + 0x4800
    mt_ents = B + 0x4A00
    evt_va  = B + 0x5000
    outs_va = B + 0x5200
    # 5 skel clips (with equal weights & priority flag 0x1a=1), 2 vis clips, 5 mat clips
    dbg_flg_slot = struct.unpack("<Q", h.main_img_clean[0x042D4110 - MAIN_BASE:0x042D4118 - MAIN_BASE])[0]
    for mode, (ms, mv, mm, fl_cc, fl_d0) in [
        ("overflow_sort", (3, 4, 3, 0, 0)),
        ("overflow_cold_log", (3, 1, 3, 1, 1)),
        ("fast_path", (8, 4, 8, 0, 0)),
    ]:
        mem = {
            dbg_flg_slot: u64(B + 0x5800),
            B + 0x5800 + 0xCC: u32(fl_cc), B + 0x5800 + 0xD0: u32(fl_d0),
            res_h + 0x10: u64(res_h), res_h + 0x08: u64(res_p),
            res_p + 0x08: i32(0x10), res_p + 0x24: i32(0x20),
            bld_va: u64(bld_vt),
            bld_vt + 0xE0: u64(V_E0), bld_vt + 0xA0: u64(V_A0_2),
            bld_vt + 0x30: u64(V_30), bld_vt + 0x38: u64(V_38_2), bld_vt + 0x40: u64(V_40),
            ctrl_va + 0x18: u32(2), ctrl_va + 0x20: u64(larr),
            larr + 0x00: u64(lay0), larr + 0x10: u64(lay1),
            lay0 + 0x90: u64(B + 0x5400), lay0 + 0xB4: f32(0.0),
            lay1 + 0x90: u64(B + 0x5440), lay1 + 0xB4: f32(0.0),
            B + 0x5400 + 0x18: u64(0x1111), B + 0x5440 + 0x18: u64(0x2222),
            clip_va + 0x00: u32(5), clip_va + 0x08: u64(sk_arr),
            clip_va + 0x1420: u32(2), clip_va + 0x1428: u64(vi_arr),
            clip_va + 0x1840: u32(5), clip_va + 0x1848: u64(mt_arr),
        }
        sk_weights = [(0, 0.25, 0, -1), (0, 0.75, 0, 3), (1, 0.5, 1, -1), (0, 0.25, 0, 7), (1, 0.9, 0, -1)]
        for i, (lid, w, prio, ev) in enumerate(sk_weights):
            ea = sk_ents + i * 0x20
            mem[sk_arr + i * 8] = u64(ea)
            mem[ea + 0x00] = u8(lid) + u8(0) + u16(10 + i) + i16(ev) + u16(i)
            mem[ea + 0x08] = u64(sk_ents if i == 1 else 0)
            mem[ea + 0x10] = f32(0.5 + i) + f32(w)
            mem[ea + 0x18] = u8(i & 1) + u8(2) + u8(prio) + u8(0)
        for i in range(2):
            ea = vi_ents + i * 0x10
            mem[vi_arr + i * 8] = u64(ea)
            mem[ea] = u8(0) + u8(1) + u16(20 + i) + f32(0.3 + i)
        mt_weights = [(0, 0.1), (1, 0.8), (0, 0.4), (0, 0.4), (1, 0.6)]
        for i, (lid, w) in enumerate(mt_weights):
            ea = mt_ents + i * 0x18
            mem[mt_arr + i * 8] = u64(ea)
            mem[ea] = u8(lid) + u8(0) + u16(30 + i) + u16(i) + u16(0) + f32(1.0 + i) + f32(w)
        st4910 = make_4910_stubs(ms, mv, mm)
        st4910[0x02990820] = st_990820
        h.run_both(
            0x02F24910,
            x_in={0: clip_va, 1: bld_va, 2: ctrl_va, 3: outs_va, 4: outs_va + 4, 5: outs_va + 8,
                  6: evt_va, 7: res_h},
            mem_init=mem,
            check_ranges=[(outs_va, 12), (evt_va, 0x98), (lay0 + 0xB0, 8), (lay1 + 0xB0, 8),
                          (sk_arr, 40), (mt_arr, 40), (sk_ents, 5 * 0x20), (mt_ents, 5 * 0x18)],
            stubs=st4910,
            label=f"02f24910_{mode}",
        )

    # 7. 0x02f27850 (tests w1=0, w1=1, free list return, vfn_48 shrink, callback!)
    V_CB0 = STUB_BASE + 0x250
    V_B48 = STUB_BASE + 0x254
    def st_cb0(ctx, addr):
        ctx.log.append(("cb0", ctx.rd(ctx.get_x(1), 4), ctx.rd(ctx.get_x(2), 4)))
    def st_b48(ctx, addr):
        ctx.log.append(("b48", ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF, ctx.get_x(3) & 0xFFFFFFFF))
    ctrl2 = B + 0x6000
    cb_o  = B + 0x8000
    cb_vt = B + 0x8040
    n0, n1 = B + 0x8100, B + 0x8140
    pool_arr = B + 0x8200
    for w1_v in (0, 1):
        mem = {
            bld_va: u64(bld_vt),
            bld_vt + 0xE0: u64(V_E0), bld_vt + 0xA0: u64(V_A0_2), bld_vt + 0x48: u64(V_B48),
            bld_vt + 0x30: u64(V_30),
            cb_o: u64(cb_vt), cb_vt: u64(V_CB0),
            larr + 0x00: u64(lay0), lay0 + 0x90: u64(B + 0x5400), lay0 + 0xB4: f32(0.0),
            B + 0x5400 + 0x18: u64(0x1111),
            ctrl2 + 0x18: u32(0), ctrl2 + 0x20: u64(larr), ctrl2 + 0x28: u64(bld_va), ctrl2 + 0x30: u64(0),
            ctrl2 + 0x58: u32(5), ctrl2 + 0x5C: u32(1), ctrl2 + 0x60: u32(3),
            ctrl2 + 0x88: u32(2), ctrl2 + 0x90: u64(pool_arr), ctrl2 + 0x98: u64(0),
            ctrl2 + 0x14A8: u32(0), ctrl2 + 0x18C8: u32(0), ctrl2 + 0x1CE8: u16(5),
            ctrl2 + 0x1CF0: u64(cb_o),
            pool_arr: u64(n0) + u64(n1),
            n0 + 0x00: u8(0) + u8(0) + u16(1) + i16(-1) + u16(0), n0 + 0x10: f32(0.5) + f32(0.4),
            n1 + 0x00: u8(0) + u8(0) + u16(2) + i16(-1) + u16(1), n1 + 0x10: f32(0.5) + f32(0.6),
        }
        stubs = make_4910_stubs(4, 4, 4)
        stubs[V_CB0] = st_cb0
        stubs[V_B48] = st_b48
        h.run_both(0x02F27850, x_in={0: ctrl2, 1: w1_v, 2: 0xFFFFFFFF}, s_in={0: 0.016},
                   mem_init=mem,
                   check_ranges=[(ctrl2 + 0x58, 0x10), (ctrl2 + 0x88, 0x18), (n0, 8), (n1, 8),
                                 (ctrl2 + 0x1CE8, 4)],
                   stubs=stubs, label=f"02f27850_w1_{w1_v}")

    # 7b. 0x02f27850 with n_lay=1 driving real intra-TU 02f23cd0 + 02f2ac70 (w1=0) AND 02f23f80 (w1=1)!
    for w1_v, w2_v in [(0, 0xFFFFFFFF), (1, 0), (1, 1)]:
        def _st_36a0_setb0(ctx, a):
            ctx.log.append((a, ctx.get_x(0), ctx.get_x(1), ctx.get_s_bits(0)))
            ctx.wr(ctx.get_x(1) + 0xB0, u8(1)) # triggers w21=1 -> real 02f2ac70!
        mem_lay = {
            bld_va: u64(bld_vt),
            bld_vt + 0xE0: u64(V_E0), bld_vt + 0xA0: u64(V_A0_2), bld_vt + 0x48: u64(V_B48),
            bld_vt + 0x58: u64(V_58), bld_vt + 0x60: u64(V_60), bld_vt + 0x78: u64(V_78),
            sb_va + 8: u32(1), sb_va + 0x10: u64(marr), marr + 0: u32(4), marr + 8: u64(barr),
            larr + 0x00: u64(lay_va),
            lay_va + 0x18: u64(p18_va), lay_va + 0x28: u64(0), lay_va + 0x38: u64(0),
            lay_va + 0x40: u64(B + 0x860), lay_va + 0x70: u64(B + 0x880),
            lay_va + 0x90: u64(B + 0x5400), lay_va + 0x98: u64(p98_va), lay_va + 0xAC: u8(0),
            lay_va + 0xF0: u32(0), lay_va + 0xF4: u32(1), lay_va + 0x138: u32(0),
            p18_va + 0x10: u64(x8_va), x8_va + 8: u64(hdr_va), x8_va + 0x38: u32(4), x8_va + 0x40: u64(narr),
            hdr_va + 0x10: i32(1), narr + 8: u64(B + 0x900),
            ctrl2 + 0x18: u32(1), ctrl2 + 0x20: u64(larr), ctrl2 + 0x28: u64(bld_va),
            ctrl2 + 0x30: u64(sb_va), ctrl2 + 0x38: u64(ctx_va),
            ctrl2 + 0x58: u32(0), ctrl2 + 0x5C: u32(0), ctrl2 + 0x60: u32(0),
            ctrl2 + 0x88: u32(0), ctrl2 + 0x14A8: u32(0), ctrl2 + 0x18C8: u32(0),
        }
        st_lay = make_4910_stubs(4, 4, 4)
        st_lay.update({
            V_B48: st_b48, V_58: st_58, V_60: st_60, V_78: st_78,
            0x02F3E380: st_log3, 0x02F3E6B0: make_log_stub("e6b0"),
            0x02F246A0: st_log3, 0x02F32F50: st_log3, 0x02F236A0: _st_36a0_setb0,
        })
        h.run_both(0x02F27850, x_in={0: ctrl2, 1: w1_v, 2: w2_v}, s_in={0: 0.016},
                   mem_init=mem_lay,
                   check_ranges=[(sb_va, 0x20), (barr, 4 * 0x28), (lay_va, 0x140)],
                   stubs=st_lay, label=f"02f27850_nlay1_w1_{w1_v}_w2_{w2_v:#x}")

    # 8. 0x02f27c00 (end-to-end calling real intra-TU 02f44020 -> 02f27850 -> 02f43e20!)
    dbg3 = B + 0x9000
    for dbg_p, dt_ovr, sync_fl in [(0, 0.0, 0), (dbg3, 0.033, 1), (dbg3, -1.0, 0)]:
        mem = {
            bld_va: u64(bld_vt),
            bld_vt + 0xE0: u64(V_E0), bld_vt + 0xA0: u64(V_A0_2), bld_vt + 0x48: u64(V_B48),
            ctrl2 + 0x18: u32(0), ctrl2 + 0x28: u64(bld_va), ctrl2 + 0x40: u64(dbg_p),
            ctrl2 + 0x58: u32(0), ctrl2 + 0x5C: u32(0), ctrl2 + 0x60: u32(0),
            ctrl2 + 0x88: u32(0), ctrl2 + 0x14A8: u32(0), ctrl2 + 0x18C8: u32(0),
            dbg3 + 0xB8: u64(ctrl2), dbg3 + 0xC8: f32(dt_ovr), dbg3 + 0xDC: u8(sync_fl),
            dbg3 + 0xE0: u32(0), dbg3 + 0x110: u64(0),
        }
        stubs = make_4910_stubs(4, 4, 4)
        stubs[V_B48] = st_b48
        h.run_both(0x02F27C00, x_in={0: ctrl2}, s_in={0: 0.016667}, mem_init=mem,
                   check_ranges=[(ctrl2 + 0x58, 0x10), (ctrl2 + 0x1CE8, 4)],
                   stubs=stubs, label=f"02f27c00_{dbg_p!=0}_{dt_ovr}_{sync_fl}")

    # 9. 0x02f34220 (w3=0 and w3=1, 4 slots, bone-group override match/skip, flags)
    V_NA8 = STUB_BASE + 0x260
    def make_a8_stub(flags_by_node):
        def st(ctx, addr):
            nd, ctx_p = ctx.get_x(0), ctx.get_x(2)
            ctx.log.append(("a8", nd, ctx.get_x(1), ctx_p,
                            ctx.rd(ctx_p + 0x48, 4), ctx.rd(ctx_p + 0x68, 8),
                            ctx.rd(ctx_p + 0x7A, 2), ctx.rd(ctx_p + 0x7C, 4)))
            ctx.wr(ctx_p + 0x7A, u16(flags_by_node[nd]))
        return st
    st_node = B + 0xA000
    x11_va  = B + 0xA100
    hdr11   = B + 0xA200
    ntbl11  = B + 0xA300
    iarr11  = B + 0xA500
    parr11  = B + 0xA600
    x20_a   = B + 0xA700
    lay_a   = B + 0xA740
    x23_a   = B + 0xA800
    out_fl  = B + 0xA900
    n_vt    = B + 0xA940
    nodes   = [B + 0xAA00 + i * 0x40 for i in range(4)]
    ctxs    = [B + 0xAC00 + i * 0x90 for i in range(4)]
    for w3_v in (0, 1):
        mem = {
            st_node + 0x10: u64(x11_va),
            x11_va + 0x08: u64(hdr11), x11_va + 0x18: u64(ntbl11),
            x11_va + 0x38: u32(10), x11_va + 0x48: u64(iarr11), x11_va + 0x50: u64(parr11),
            hdr11 + 0x10: i32(1), # w10+1 == 2 skipped!
            # node idx 0 -> 1 param (type=1, off=0x120)
            ntbl11 + 0 * 0x24 + 2: u8(1), ntbl11 + 0 * 0x24 + 0x10: u32(0),
            # node idx 3 -> 2 params (type=2 then type=1, off=0x180)
            ntbl11 + 3 * 0x24 + 2: u8(2), ntbl11 + 3 * 0x24 + 0x10: u32(1),
            iarr11: i32(0) + i32(1) + i32(2),
            parr11 + 0 * 0x18: u16(1) + u16(0) + i32(0x120),
            parr11 + 1 * 0x18: u16(2) + u16(0) + i32(0x140),
            parr11 + 2 * 0x18: u16(1) + u16(0) + i32(0x180),
            x20_a + 8: u64(lay_a), lay_a + 0x78: u32(0x77),
            x23_a + 0x00: u64(nodes[0]), x23_a + 0x08: u64(0),
            x23_a + 0x10: u64(nodes[2]), x23_a + 0x18: u64(nodes[3]),
            x23_a + 0x28: u64(ctxs[0]) + u64(ctxs[1]) + u64(ctxs[2]) + u64(ctxs[3]),
            x23_a + 0x48: u32(0xDEAD), x23_a + 0x68: u64(0xCAFE), x23_a + 0x7A: u16(8),
            n_vt + 0xA8: u64(V_NA8),
            out_fl: u8(1),
        }
        for i, nd in enumerate(nodes):
            mem[nd] = u64(n_vt)
            mem[nd + 0x0A] = u16(i) # idx 0=override, 2=skip(w10+1), 3=2nd param override
        fl_map = {nodes[0]: 0x20, nodes[2]: 0x00, nodes[3]: 0x01}
        h.run_both(0x02F34220, x_in={0: st_node, 1: x20_a, 2: x23_a, 3: w3_v, 4: out_fl},
                   mem_init=mem, check_ranges=[(out_fl, 4)] + [(c, 0x80) for c in ctxs],
                   stubs={V_NA8: make_a8_stub(fl_map)},
                   check_x0=True, label=f"02f34220_w3_{w3_v}")


# ============================================================================
# Priority 2 Tests (13 PCs: NpcAI / Move / Behave)
# ============================================================================
def test_priority_2(h: Harness, rng: random.Random):
    print("Testing Priority 2 (13 PCs: NpcAI / Move / Behave)...")
    B = HEAP_BASE + 0x1000

    # 1. 0x0152b340 (GridPos::ctor)
    gp_va = B + 0x100
    for gx, gz in [(0, 0), (15, -23), (-100, 420)]:
        h.run_both(0x0152B340, x_in={0: gp_va, 1: gx & 0xFFFFFFFF, 2: gz & 0xFFFFFFFF},
                   check_ranges=[(gp_va, 0x10)], label=f"0152b340_{gx}_{gz}")

    # 2. 0x0152b4c0 (GridPos::toWorldXZ)
    dst_v = B + 0x200
    for gx, gz, d in [(3, -7, dst_v), (0, 0, dst_v), (-12, 25, dst_v), (5, 5, 0)]:
        mem = {gp_va + 8: i32(gx) + i32(gz), dst_v: vec3(1.0, 9.5, 2.0)}
        h.run_both(0x0152B4C0, x_in={0: gp_va, 1: d}, mem_init=mem,
                   check_ranges=[(dst_v, 12)], label=f"0152b4c0_{gx}_{gz}_{d!=0}")

    # 3. 0x02f067b0 (StateMachine::changeState)
    V_ENT0 = STUB_BASE + 0x300
    V_EXT0 = STUB_BASE + 0x304
    V_ENT1 = STUB_BASE + 0x308
    V_EXT1 = STUB_BASE + 0x30C
    def st_sm_enter(ctx, addr): ctx.log.append(("enter", addr, ctx.get_x(0)))
    def st_sm_exit(ctx, addr): ctx.log.append(("exit", addr, ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF))
    sm_va = B + 0x300
    sarr  = B + 0x400
    vt0   = B + 0x600
    vt1   = B + 0x640
    for cur_st, init_st, nxt_st in [(-1, 0, 1), (0, 0, 1), (1, 0, -1), (-1, -1, 0), (0, 0, 5)]:
        mem = {
            vt0 + 0x00: u64(V_ENT0), vt0 + 0x10: u64(V_EXT0),
            vt1 + 0x00: u64(V_ENT1), vt1 + 0x10: u64(V_EXT1),
            sarr + 0 * 0x40: u64(vt0),
            sarr + 1 * 0x40: u64(vt1),
            sm_va + 0x08: i32(cur_st), sm_va + 0x0C: u32(17),
            sm_va + 0x10: i32(-1), sm_va + 0x14: u32(0),
            sm_va + 0x18: i32(init_st), sm_va + 0x21: u8(0),
            sm_va + 0x28: u32(2), sm_va + 0x30: u64(sarr),
        }
        h.run_both(0x02F067B0, x_in={0: sm_va, 1: nxt_st & 0xFFFFFFFF}, mem_init=mem,
                   check_ranges=[(sm_va, 0x38)],
                   stubs={V_ENT0: st_sm_enter, V_EXT0: st_sm_exit, V_ENT1: st_sm_enter, V_EXT1: st_sm_exit},
                   label=f"02f067b0_{cur_st}_{init_st}_{nxt_st}")

    # 4. 0x01c86650 (NpcMove::getTargetPos)
    mv_va   = B + 0x1000
    out_id  = B + 0x1400
    pos_buf = B + 0x1420
    rot_buf = B + 0x1440
    act_obj = B + 0x1500
    act_vt  = B + 0x1580
    act_p68 = B + 0x1600
    V_RTTI  = STUB_BASE + 0x310
    rtti_guard = struct.unpack("<Q", h.main_img_clean[0x042D1610 - MAIN_BASE:0x042D1618 - MAIN_BASE])[0]
    rtti_dst   = struct.unpack("<Q", h.main_img_clean[0x042D1618 - MAIN_BASE:0x042D1620 - MAIN_BASE])[0]
    def_id_va  = struct.unpack("<Q", h.main_img_clean[0x042D1C88 - MAIN_BASE:0x042D1C90 - MAIN_BASE])[0]
    inv_pl_va  = struct.unpack("<Q", h.main_img_clean[0x042D1D60 - MAIN_BASE:0x042D1D68 - MAIN_BASE])[0]

    def st_1da4020_ok(ctx, addr):
        va = ctx.get_x(0)
        v = ctx.rd(va, 1)[0]
        ctx.log.append((addr, va, v))
        ctx.set_x(0, 0 if v == 0xFF else 1)

    def st_101cbd0(ctx, addr):
        a0, a1 = ctx.get_x(0), ctx.get_x(1)
        x, y, z = struct.unpack("<3f", ctx.rd(a1, 12))
        ctx.log.append((addr, a0, (x, y, z)))
        ctx.wr(a1, vec3(x + 1.5, y - 0.5, z + 2.25))

    # Case 4a: 0x121 != 0 direct pos
    mem = {
        mv_va + 0x121: u8(1), mv_va + 0xEC: vec3(11.5, 2.0, -4.25),
        def_id_va: u32(0x12345678),
    }
    h.run_both(0x01C86650, x_in={0: mv_va, 1: out_id}, mem_init=mem,
               check_ranges=[(out_id, 4)], check_s012=True, label="01c86650_direct121")

    # Case 4b: player target with rot offset, without rot offset, and null pos
    for pos_ret, rot_ret in [(pos_buf, rot_buf), (pos_buf, 0), (0, 0)]:
        def _st_f860(ctx, addr, pr=pos_ret):
            ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1))); ctx.set_x(0, pr)
        def _st_f120(ctx, addr):
            ctx.log.append((addr, ctx.get_x(0))); ctx.set_x(0, 0xCAFEBABE)
        def _st_fb60(ctx, addr, rr=rot_ret):
            ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1))); ctx.set_x(0, rr)
        mem = {
            mv_va + 0xA0: u8(2), mv_va + 0x40: vec3(0.5, 1.0, -1.5),
            inv_pl_va: u8(0xFF), def_id_va: u32(0x7777),
            pos_buf: vec3(10.0, 3.0, 20.0),
        }
        h.run_both(0x01C86650, x_in={0: mv_va, 1: out_id}, mem_init=mem,
                   check_ranges=[(out_id, 4)], check_s012=True,
                   stubs={0x01DA4020: st_1da4020_ok, 0x01E6F860: _st_f860,
                          0x01E6F120: _st_f120, 0x01E6FB60: _st_fb60, 0x0101CBD0: st_101cbd0},
                   label=f"01c86650_player_{pos_ret!=0}_{rot_ret!=0}")

    # Case 4c: actor handle a4 != def_id (RTTI pass vs fail, guard warm & cold!)
    for rtti_ok, has_p68, guard_v in [(1, 1, 1), (0, 1, 1), (1, 0, 1), (1, 1, 0)]:
        def _st_fa40(ctx, addr):
            dst = ctx.get_x(0)
            ctx.log.append((addr, ctx.get_x(1), ctx.get_x(2)))
            ctx.wr(dst, u64(act_obj) + u8(1) + u8(1))
        def _st_rtti(ctx, addr, ok=rtti_ok):
            ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1))); ctx.set_x(0, ok)
        def _st_fcc0(ctx, addr):
            ctx.log.append((addr, ctx.rd(ctx.get_x(0), 10)))
        mem = {
            mv_va + 0xA0: u8(0xFF), inv_pl_va: u8(0xFF),
            mv_va + 0xA4: u32(0x42), def_id_va: u32(0xFFFFFFFF),
            mv_va + 0x40: vec3(1.0, -2.0, 3.0),
            rtti_guard: u8(guard_v), rtti_dst: u64(0x99887766),
            act_obj: u64(act_vt), act_obj + 0x68: u64(act_p68 if has_p68 else 0),
            act_vt + 0x20: u64(V_RTTI),
            act_p68 + 0x278: vec3(4.0, 5.0, 6.0),
        }
        h.run_both(0x01C86650, x_in={0: mv_va, 1: out_id}, mem_init=mem,
                   check_ranges=[(out_id, 4), (rtti_guard, 1), (rtti_dst, 8)], check_s012=True,
                   stubs={0x01DA4020: st_1da4020_ok, 0x0103FA40: _st_fa40,
                          V_RTTI: _st_rtti, 0x0101CBD0: st_101cbd0, 0x0103FCC0: _st_fcc0},
                   label=f"01c86650_actor_{rtti_ok}_{has_p68}_g{guard_v}")

    # Case 4d: linked list at d0 (2 nodes + fallback 0xec; and 12 nodes exceeding 10 limit)
    for n_nodes, ec_vec in [(2, (0.0, 0.0, 0.0)), (2, (7.0, 1.0, -8.0)), (12, (7.0, 1.0, -8.0))]:
        head_va = B + 0x2000
        nodes_base = B + 0x2100
        mem = {
            mv_va + 0xA0: u8(0xFF), inv_pl_va: u8(0xFF),
            mv_va + 0xA4: u32(0xFFFFFFFF), def_id_va: u32(0xFFFFFFFF),
            mv_va + 0xD0: u64(head_va), mv_va + 0xEC: vec3(*ec_vec),
        }
        # Circular intrusive list: node+0x10 holds next (pointer to next node+0x10, or head_va)
        for i in range(n_nodes):
            na = nodes_base + i * 0x20
            nxt = (nodes_base + (i + 1) * 0x20 + 0x10) if (i + 1 < n_nodes) else head_va
            mem[na + 0x08] = i32(i + 1) + i32(-(i + 2))
            mem[na + 0x10] = u64(nxt)
        mem[head_va] = u64(nodes_base + 0x10)
        def _st_52b3e0(ctx, addr):
            ctx.log.append((addr, ctx.rd(ctx.get_x(0), 16)))
        h.run_both(0x01C86650, x_in={0: mv_va, 1: out_id}, mem_init=mem,
                   check_ranges=[(out_id, 4)], check_s012=True,
                   stubs={0x01DA4020: st_1da4020_ok, 0x0152B3E0: _st_52b3e0},
                   label=f"01c86650_list_{n_nodes}_{ec_vec[0]!=0}")

    # 5. 0x01c87ce0 (NpcMove::calcFollowMode1)
    npc_va = B + 0x3000
    p68_va = B + 0x3400
    for ci, (tpos, cpos, lim0, lim1, w58, epos, ok8790) in enumerate([
        ((0, 0, 0), (1, 0, 1), 10.0, 5.0, 0, (0, 0, 0), 1),        # zero tgt -> 1
        ((20, 0, 0), (0, 0, 0), 10.0, 5.0, 0, (0, 0, 0), 1),       # dist > lim0 -> 2
        ((3, 0, 0), (0, 0, 0), 10.0, 5.0, 5, (10, 0, 0), 1),       # w58=5 & ed>4.5 -> 5
        ((7, 0, 0), (0, 0, 0), 10.0, 5.0, 0, (1, 0, 0), 1),        # dist > lim1 -> 5
        ((3, 0, 0), (0, 0, 0), 10.0, 5.0, 0, (1, 0, 0), 0),        # 01c88790=0 -> 5
        ((3, 0, 0), (0, 0, 0), 10.0, 5.0, 0, (10, 0, 0), 1),       # 01c88790=1, ed2>4.5 -> 5
        ((3, 0, 0), (0, 0, 0), 10.0, 5.0, 0, (1, 0, 0), 1),        # 01c88790=1, ed2<=4.5 -> 2
    ]):
        def _st_8790(ctx, addr, ok=ok8790):
            ctx.log.append((addr, ctx.get_x(0), ctx.rd(ctx.get_x(1), 12), ctx.rd(ctx.get_x(2), 12)))
            ctx.set_x(0, ok)
        mem = {
            mv_va + 0x00: u64(npc_va), mv_va + 0x18: f32(lim0), mv_va + 0x1C: f32(lim1),
            mv_va + 0x58: u32(w58), mv_va + 0xE0: vec3(*epos),
            mv_va + 0xEC: vec3(*tpos), mv_va + 0x121: u8(1),
            npc_va + 0x68: u64(p68_va), p68_va + 0x278: vec3(*cpos),
        }
        h.run_both(0x01C87CE0, x_in={0: mv_va}, mem_init=mem,
                   check_ranges=[(mv_va + 0x9C, 4), (mv_va + 0x110, 4)],
                   stubs={0x01C88790: _st_8790}, check_x0_w=True, label=f"01c87ce0_{ci}")

    # 6. 0x01c87ea0 (NpcMove::calcFollowMode0)
    x20_va = B + 0x3800
    def make_ea0_stubs(ang_diff, rng_v, c21310_v, c88660_v):
        def s_c780(ctx, addr):
            ctx.log.append((addr, ctx.rd(ctx.get_x(0), 12), ctx.rd(ctx.get_x(1), 12)))
            ctx.wr(ctx.get_x(8), u32(0x10000000))
        def s_c640(ctx, addr):
            ctx.log.append((addr, ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF))
            ctx.wr(ctx.get_x(0), u32(ang_diff))
        def s_a0e0(ctx, addr):
            ctx.log.append((addr, ctx.get_x(0))); ctx.set_x(0, rng_v)
        def s_21310(ctx, addr):
            ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1))); ctx.set_x(0, c21310_v)
        def s_88660(ctx, addr):
            ctx.log.append((addr, ctx.get_x(0), ctx.rd(ctx.get_x(1), 12),
                            ctx.rd(ctx.get_x(2), 12), ctx.rd(ctx.get_x(3), 4), ctx.get_x(4)))
            ctx.set_x(0, c88660_v)
        return {0x0101C780: s_c780, 0x0101C640: s_c640, 0x029AA0E0: s_a0e0,
                0x01C21310: s_21310, 0x01C88660: s_88660, 0x01DA4020: st_1da4020_ok}

    cases_ea0 = [
        # (f121, f122, tpos, cpos, lim0, lim1, w58, cnt, clim, c21310, epos, c88660, ang, st358, w4b0, w370)
        (1, 0, (0, 0, 0), (0, 0, 0), 5.0, 10.0, 0, 0, 10, 0, (0, 0, 0), 1, 10, 0, 0, 0),       # zero tgt -> 1
        (1, 0, (2, 0, 0), (0, 0, 0), 5.0, 10.0, 0, 0, 10, 0, (0, 0, 0), 1, 10, 0, 0, 0),       # 121 close -> 1
        (0, 0, (2, 0, 0), (0, 0, 0), 5.0, 10.0, 0, 0, 10, 0, (0, 0, 0), 1, 50, 0, 0, 0),       # dist<lim0 ang>=lim -> 2
        (0, 1, (2, 0, 0), (0, 0, 0), 5.0, 10.0, 0, 0, 10, 0, (0, 0, 0), 1, 10, 4, 1, 0x1F),    # dist<lim0 st=4 match -> 1
        (0, 0, (2, 0, 0), (0, 0, 0), 5.0, 10.0, 0, 0, 10, 0, (0, 0, 0), 1, 10, 4, 0, 0x1F),    # dist<lim0 st=4 nomatch -> 2
        (1, 1, (20, 0, 0), (0, 0, 0), 5.0, 10.0, 4, 9, 10, 0, (1, 0, 0), 1, 10, 0, 0, 0),      # w58=4 cnt>=clim -> 3
        (1, 1, (20, 0, 0), (0, 0, 0), 5.0, 10.0, 4, 1, 10, 1, (1, 0, 0), 1, 10, 0, 0, 0),      # w58=4 21310=1 -> 3
        (1, 1, (20, 0, 0), (0, 0, 0), 5.0, 10.0, 0, 0, 10, 0, (1, 0, 0), 1, 10, 0, 0, 0),      # 121&122 -> 4
        (1, 0, (20, 0, 0), (0, 0, 0), 5.0, 10.0, 4, 1, 10, 0, (10, 0, 0), 1, 10, 0, 0, 0),     # w58=4 ed>4.5 -> 4
        (1, 0, (20, 0, 0), (0, 0, 0), 5.0, 10.0, 0, 0, 10, 0, (0, 0, 0), 0, 10, 0, 0, 0),      # 88660=0 -> 3
        (1, 0, (20, 0, 0), (0, 0, 0), 5.0, 10.0, 0, 0, 10, 0, (10, 0, 0), 1, 10, 0, 0, 0),     # 88660=1 ed2<=4.5 -> 1
        (1, 0, (20, 0, 0), (0, 0, 0), 5.0, 10.0, 4, 1, 10, 0, (0, 0, 0), 1, 50, 0, 0, 0),      # fallthrough ang>=lim -> 2
    ]
    for ci, (f121, f122, tpos, cpos, l0, l1, w58, cnt, clim, c21, epos, c86, ang, st358, w4b0, w370) in enumerate(cases_ea0):
        # For f121==0 cases, provide tpos via player stub 01e6f860
        mem = {
            mv_va + 0x00: u64(npc_va), mv_va + 0x18: f32(l0), mv_va + 0x1C: f32(l1),
            mv_va + 0x58: u32(w58), mv_va + 0xA0: u8(0xFF if f121 else 1),
            inv_pl_va: u8(0xFF), def_id_va: u32(0xFFFFFFFF),
            mv_va + 0xE0: vec3(*epos), mv_va + 0xEC: vec3(*tpos),
            mv_va + 0x104: u32(cnt), mv_va + 0x108: u32(clim), mv_va + 0x118: u32(30),
            mv_va + 0x121: u8(f121), mv_va + 0x122: u8(f122), mv_va + 0x127: u8(0),
            npc_va + 0x68: u64(p68_va), npc_va + 0x2F0: u64(x20_va), npc_va + 0x2F8: u64(B + 0x3E00),
            p68_va + 0x278: vec3(*cpos), p68_va + 0x2B4: u32(0x20000000),
            x20_va + 0x358: u32(st358), x20_va + 0x370: u32(w370), x20_va + 0x4B0: u32(w4b0),
            pos_buf: vec3(*tpos),
        }
        stubs = make_ea0_stubs(ang, 0x99999999, c21, c86)
        if not f121:
            stubs[0x01E6F860] = lambda ctx, a: (ctx.log.append((a,)), ctx.set_x(0, pos_buf))
            stubs[0x01E6F120] = lambda ctx, a: (ctx.log.append((a,)), ctx.set_x(0, 0x55))
            stubs[0x01E6FB60] = lambda ctx, a: (ctx.log.append((a,)), ctx.set_x(0, 0))
        h.run_both(0x01C87EA0, x_in={0: mv_va}, mem_init=mem,
                   check_ranges=[(mv_va + 0x9C, 4), (mv_va + 0xE0, 0x48)],
                   stubs=stubs, check_x0_w=True, label=f"01c87ea0_{ci}")

    # 7. 0x01c87090 (NpcMove::calcMove — init paths, state change, all 3 dist modes & all speed ramps!)
    dst8_va = B + 0x4000
    g10_va  = B + 0x4600
    nd0_va  = B + 0x4700
    nd1_va  = B + 0x4740
    def st_bf98f0(ctx, addr): ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1)))
    def st_52b3e0_2(ctx, addr): ctx.log.append((addr, ctx.rd(ctx.get_x(0), 16)))

    # 7a: next_st != 4 (init defaults 0x11e=0, 0x120=0, d0!=0 -> 01c87710 -> 2 -> 02f067b0)
    mem = {
        mv_va + 0x00: u64(npc_va), mv_va + 0x08: u64(dst8_va),
        mv_va + 0x58: i32(-1), mv_va + 0x68: i32(-1), mv_va + 0x78: u32(0), mv_va + 0x80: u64(sarr),
        mv_va + 0xD0: u64(B + 0x4800), mv_va + 0x11E: u8(0), mv_va + 0x120: u8(0),
    }
    h.run_both(0x01C87090, x_in={0: mv_va}, mem_init=mem,
               check_ranges=[(mv_va, 0x128)],
               stubs={0x01C87710: lambda ctx, a: (ctx.log.append((a,)), ctx.set_x(0, 2))},
               label="01c87090_init_def_st2")

    # 7b: next_st == 4 via d0!=0 across all speed ramp regions: <lo, (lo,mid], (mid,hi], >hi, hi<0
    for ci, (t_x, lo, mid, hi) in enumerate([
        (2.0, 5.0, 10.0, 20.0),    # s8 <= lo -> 0.0
        (7.5, 5.0, 10.0, 20.0),    # lo < s8 <= mid -> interp(0..0.5)
        (15.0, 5.0, 10.0, 20.0),   # mid < s8 <= hi -> interp(0.5..1.0)
        (25.0, 5.0, 10.0, 20.0),   # s8 > hi -> 1.0
        (15.0, 5.0, 10.0, -1.0),   # hi < 0 -> 0.5
        (15.0, -1.0, 10.0, 20.0),  # lo < 0 -> 0.0
    ]):
        mem = {
            mv_va + 0x00: u64(npc_va), mv_va + 0x08: u64(dst8_va),
            mv_va + 0x2C: f32(5.0), mv_va + 0x30: f32(10.0),
            mv_va + 0x34: f32(lo), mv_va + 0x38: f32(mid), mv_va + 0x3C: f32(hi),
            mv_va + 0xD0: u64(B + 0x4800), mv_va + 0xEC: vec3(t_x, 0.0, 0.0),
            mv_va + 0x11E: u8(0), mv_va + 0x120: u8(1),
            npc_va + 0x68: u64(p68_va), p68_va + 0x278: vec3(0.0, 0.0, 0.0),
        }
        h.run_both(0x01C87090, x_in={0: mv_va}, mem_init=mem,
                   check_ranges=[(mv_va + 0x18, 0x18), (dst8_va + 0x4B8, 0x14)],
                   stubs={0x01C87710: lambda ctx, a: (ctx.log.append((a,)), ctx.set_x(0, 4)),
                          0x01BF98F0: st_bf98f0},
                   label=f"01c87090_ramp_{ci}")

    # 7c: next_st == 4 via 0x11f==0 (calls intra-TU 01c87ea0 -> 4) with A* path node list (0x11c!=0)
    mem = {
        mv_va + 0x00: u64(npc_va), mv_va + 0x08: u64(dst8_va), mv_va + 0x10: u64(g10_va),
        mv_va + 0x18: f32(5.0), mv_va + 0x1C: f32(10.0),
        mv_va + 0x20: f32(5.0), mv_va + 0x24: f32(15.0), mv_va + 0x28: f32(30.0),
        mv_va + 0xD0: u64(0), mv_va + 0xE0: vec3(1.0, 0.0, 2.0), mv_va + 0xEC: vec3(20.0, 0.0, 0.0),
        mv_va + 0x11C: u8(1), mv_va + 0x11E: u8(1), mv_va + 0x11F: u8(0),
        mv_va + 0x121: u8(1), mv_va + 0x122: u8(1),
        g10_va + 0x38: u64(nd0_va),
        nd0_va + 0x00: u16(2) + u16(1), nd0_va + 0x18: u64(nd1_va),
        nd1_va + 0x00: u16(4) + u16(2), nd1_va + 0x18: u64(0),
        npc_va + 0x68: u64(p68_va), npc_va + 0x2F0: u64(x20_va),
        p68_va + 0x278: vec3(0.0, 0.0, 0.0),
    }
    h.run_both(0x01C87090, x_in={0: mv_va}, mem_init=mem,
               check_ranges=[(dst8_va + 0x4B8, 0x14)],
               stubs={0x0152B3E0: st_52b3e0_2, 0x01BF98F0: st_bf98f0},
               label="01c87090_path_nodes")

    # 7d: next_st == 4 via 0x11d/0x122 two-segment distance (calls intra-TU 01c86650)
    mem[mv_va + 0x11C] = u8(0)
    mem[mv_va + 0x11D] = u8(1)
    h.run_both(0x01C87090, x_in={0: mv_va}, mem_init=mem,
               check_ranges=[(dst8_va + 0x4B8, 0x14)],
               stubs={0x01BF98F0: st_bf98f0},
               label="01c87090_two_seg")

    # 8. 0x01c1e2c0 (NpcBehave::startActionThunk)
    def st_c1ef60(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
                        ctx.get_x(3), ctx.get_x(4), ctx.get_x(5)))
    for w1_v in (0, 1, 3):
        h.run_both(0x01C1E2C0, x_in={0: B + 0x100, 1: w1_v, 2: B + 0x500},
                   stubs={0x01C1EF60: st_c1ef60}, label=f"01c1e2c0_w1_{w1_v}")

    # 9. 0x01cb5370 (NpcMoveCtrl::update — stub 0x02f06900, NOT inlined 0x01c86cb0!)
    mc_va = B + 0x5000
    mv2   = B + 0x8000
    for ci, (w8, fl, ok_init, mv_121, mv_58, mv_9c) in enumerate([
        (0, 0, 1, 0, 0, 0),          # tailcall 0x01cb5470
        (2, 2, 1, 0, 0, 0),          # early return
        (2, 0, 0, 0, 0, 0),          # init 01c86110 fail -> fl|=2
        (2, 0, 1, 0, 0, 3),          # init ok + 02f06900 + 9c==3 -> fl|=2
        (2, 1, 1, 0, 0, 1),          # already started, 9c!=3
        (1, 0x10, 1, 0, 0, 0),       # early return
        (1, 0, 0, 0, 0, 0),          # init 01c86440 fail -> fl|=2
        (1, 0, 1, 0, 0, 0),          # done1 (121==0) -> fl|=0x10
        (1, 1, 1, 1, 1, 4),          # done1 (58==1 & 9c==4) -> fl|=0x10
        (1, 1, 1, 1, 2, 3),          # not done1, 9c==3 -> fl|=2
    ]):
        stubs = {
            0x01CB5470: lambda ctx, a: ctx.log.append((a, ctx.get_x(0))),
            0x01C86110: lambda ctx, a, ok=ok_init: (ctx.log.append((a, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))), ctx.set_x(0, ok)),
            0x01C86440: lambda ctx, a, ok=ok_init: (ctx.log.append((a, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))), ctx.set_x(0, ok)),
            0x02F06900: lambda ctx, a: ctx.log.append((a, ctx.get_x(0))),
        }
        mem = {
            mc_va + 0x20: u64(mv2), mc_va + 0x2068: u32(w8), mc_va + 0x20AC: u8(fl),
            mv2 + 0x58: u32(mv_58), mv2 + 0x9C: u32(mv_9c), mv2 + 0x121: u8(mv_121),
        }
        h.run_both(0x01CB5370, x_in={0: mc_va}, mem_init=mem,
                   check_ranges=[(mc_va + 0x20AC, 4)], stubs=stubs, label=f"01cb5370_{ci}")

    # 10. 0x01c2d1e0 (NpcAI::updateMoveAndBehave — calls intra-TU 01cb5370 & 01c1e2c0!)
    ai_va = B + 0x10000
    ai_vt = B + 0x20000
    V_158 = STUB_BASE + 0x320
    for ci, (fl, bits64, cnt7834, timer) in enumerate([
        (0x10, 0, 2, 5),              # set bit42 + call 01c1e2c0 -> 01c1ef60
        (0x10, 1 << 42, 2, 5),        # bit42 already set -> ret
        (0x10, 0, 0, 5),              # cnt7834 < 1 -> no action call
        (0x02, 0, 0, 3),              # timer dec to 2 -> ret
        (0x02, 0, 0, 1),              # timer dec to 0 -> vfn_158 + reset 0x1e
        (0x02, 0, 0, 0),              # timer dec to -1 -> vfn_158 + reset 0x1e
        (0x00, 0, 0, 5),              # neither flag -> ret
    ]):
        mem = {
            ai_va + 0x00: u64(ai_vt), ai_vt + 0x158: u64(V_158),
            ai_va + 0x7830: u8(0), ai_va + 0x7834: i32(cnt7834),
            ai_va + 0x8838 + 0x2068: u32(99),  # 01cb5370 no-op branch
            ai_va + 0xA8E4: u8(fl),
            ai_va + 0xAB40: u64(bits64), ai_va + 0xAC3C: i32(timer),
        }
        h.run_both(0x01C2D1E0, x_in={0: ai_va}, mem_init=mem,
                   check_ranges=[(ai_va + 0x7830, 8), (ai_va + 0xAB40, 8), (ai_va + 0xAC3C, 4)],
                   stubs={0x01C1EF60: st_c1ef60, V_158: lambda ctx, a: ctx.log.append((a, ctx.get_x(0)))},
                   label=f"01c2d1e0_{ci}")

    # 11. 0x01c88310 (NpcMove::setupAStarPath)
    ast_g  = B + 0x10000
    x25_v  = B + 0x18000
    x24_v  = B + 0x18020
    x20_id = B + 0x18040
    fld_slot = struct.unpack("<Q", h.main_img_clean[0x042D1BA8 - MAIN_BASE:0x042D1BB0 - MAIN_BASE])[0]
    for ci, (f125, s_pack, g_pack, ox, oy, gw, gh, x20_v, f124) in enumerate([
        (1, (15 << 16) | 12, (16 << 16) | 14, 10, 10, 25, 21, 5, 0),  # f125=1, x20!=0, f124=0
        (0, (15 << 16) | 12, (16 << 16) | 14, 0, 0, 25, 21, 0, 1),    # f125=0 normal mid, x20=0, f124=1
        (0, (10 << 16) | 10, (31 << 16) | 35, 10, 10, 25, 21, 1, 0),  # f125=0 adx==gw & ady==gh!
        (1, (5 << 16) | 12, (16 << 16) | 14, 10, 10, 25, 21, 0, 0),   # start OOB -> 0
        (1, (15 << 16) | 12, (50 << 16) | 14, 10, 10, 25, 21, 0, 0),  # goal OOB -> 0
    ]):
        def make_8310_stubs(sp, gp, ox_v, oy_v):
            def s_a60(ctx, a):
                p = ctx.get_x(0)
                ctx.log.append((a, ctx.rd(p, 12)))
                if p == x25_v: ctx.set_x(0, sp)
                elif p == x24_v: ctx.set_x(0, gp)
                else: ctx.set_x(0, ((15 << 16) | 13))
            def s_8b80(ctx, a):
                ctx.log.append((a, ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF))
                # Write origin into g+0, g+2
                ctx.wr(ast_g, u16(ox_v) + u16(oy_v))
            def s_log_n(tag, nargs):
                def fn(ctx, a):
                    ctx.log.append((tag, a) + tuple(ctx.get_x(i) for i in range(nargs)))
                return fn
            def s_c1690(ctx, a):
                sp_cur = ctx.get_sp()
                ctx.log.append(("c1690", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3),
                                ctx.get_x(6), ctx.get_x(7), ctx.rd(sp_cur, 4), ctx.rd(sp_cur + 8, 4)))
            def s_565070(ctx, a):
                ctx.log.append((a, ctx.get_x(0), ctx.get_x(1))); ctx.set_x(0, B + 0x19000)
            return {
                0x025C0A60: s_a60, 0x01C88B80: s_8b80,
                0x0266AAD0: s_log_n("aad0", 1), 0x025BC0C0: s_log_n("c0c0", 1),
                0x01565070: s_565070, 0x0152BA70: s_log_n("ba70", 1),
                0x01CF0A50: s_log_n("0a50", 2), 0x0152B3E0: lambda ctx, a: ctx.log.append((a, ctx.rd(ctx.get_x(0), 16))),
                0x025BC200: s_log_n("c200", 2), 0x025BCFC0: s_log_n("cfc0", 2),
                0x025C1690: s_c1690, 0x01CF1760: s_log_n("1760", 4),
                0x025BF840: s_log_n("f840", 4), 0x0152C0E0: s_log_n("c0e0", 1),
            }
        mem = {
            fld_slot: u64(B + 0x19500),
            mv_va + 0x00: u64(npc_va), mv_va + 0x10: u64(ast_g), mv_va + 0xD8: u64(0xABCD),
            mv_va + 0x11C: u16(0x0101), mv_va + 0x124: u8(f124), mv_va + 0x125: u8(f125),
            npc_va + 0x230: u32(0x7788),
            ast_g + 0x00: u16(ox) + u16(oy), ast_g + 0x0C: i32(gw) + i32(gh),
            x25_v: vec3(10.0, 0.0, 20.0), x24_v: vec3(30.0, 0.0, 40.0),
            x20_id: u32(x20_v),
        }
        h.run_both(0x01C88310, x_in={0: mv_va, 1: x25_v, 2: x24_v, 3: x20_id}, mem_init=mem,
                   check_ranges=[(mv_va + 0x11C, 2), (ast_g + 0x52E8, 0x210)],
                   stubs=make_8310_stubs(s_pack, g_pack, ox, oy),
                   check_x0_w=True, label=f"01c88310_{ci}")

    # 12. 0x0102a940 (ActorTransform::calcBoneAttachMtx — stress fused fmaf/fmla at 0-ULP!)
    V_B70 = STUB_BASE + 0x330
    tr_x20 = B + 0x1000
    tr_x21 = B + 0x2000
    tr_out = B + 0x3000
    arr38  = B + 0x3200
    ent0   = B + 0x3240
    bobj   = B + 0x3280
    bvt    = B + 0x32C0
    for ci in range(10):
        fl42d = 1 if ci >= 5 else 0
        fl3b1 = ci & 1
        s8_vals = [1.0, 1.0, 1.0, 1.0, 1.0, 0.37, 1.0, -0.25, 1.75, 0.625]
        s8_ret = s8_vals[ci]
        bone_m = [rng.uniform(-4.0, 4.0) for _ in range(12)]
        loc_m  = [rng.uniform(-4.0, 4.0) for _ in range(12)]
        prev_m = [rng.uniform(-4.0, 4.0) for _ in range(12)]
        def _st_8050a0(ctx, a, sv=s8_ret):
            ctx.log.append((a, ctx.get_x(0))); ctx.set_s(0, sv)
        def _st_b70(ctx, a, bm=bone_m):
            ctx.log.append((a, ctx.get_x(0), ctx.get_x(2) & 0xFFFFFFFF))
            ctx.wr(ctx.get_x(1), struct.pack("<12f", *bm))
        def _st_effbc0(ctx, a):
            ctx.log.append((a, ctx.get_s_bits(0), ctx.rd(ctx.get_x(1), 48), ctx.rd(ctx.get_x(2), 48)))
            ctx.wr(ctx.get_x(0), struct.pack("<12f", *[float(k) * 0.25 for k in range(12)]))
        mem = {
            tr_x20 + 0x340: i16(0) + i16(7),
            tr_x20 + 0x344: struct.pack("<12f", *loc_m),
            tr_x20 + 0x3A4: vec3(1.3, 0.7, 2.1),
            tr_x20 + 0x3B1: u8(fl3b1),
            tr_x20 + 0x3E4: struct.pack("<12f", *prev_m),
            tr_x20 + 0x42D: u8(fl42d),
            tr_x21 + 0x38: u64(arr38),
            tr_x21 + 0x268: vec3(1.25, 0.8, 1.6),
            arr38: u64(ent0), ent0: u64(bobj), bobj: u64(bvt), bvt + 0x70: u64(V_B70),
        }
        h.run_both(0x0102A940, x_in={0: tr_x20, 1: tr_x21, 8: tr_out}, mem_init=mem,
                   check_ranges=[(tr_out, 48), (tr_x20 + 0x278, 12), (tr_x20 + 0x2A0, 12)],
                   stubs={0x018050A0: _st_8050a0, V_B70: _st_b70, 0x02EFFBC0: _st_effbc0},
                   label=f"0102a940_rand_{ci}")

    # 13. 0x025bda30 (AStarGrid::expandNeighbors — 4-dir & 8-dir, open unlink+reinsert, closed reopen, goal!)
    V_COST = STUB_BASE + 0x340
    V_HEUR = STUB_BASE + 0x344
    grid_va = B + 0x1000
    nodes_va = B + 0x1200
    eval_va  = B + 0x2000
    eval_vt  = B + 0x2040
    gw, gh = 5, 5
    def nd_addr(rx, ry): return nodes_va + (ry * gw + rx) * 0x28
    def st_cost(ctx, a):
        n0, n1 = ctx.get_x(1), ctx.get_x(2)
        x0, y0 = struct.unpack("<HH", ctx.rd(n0, 4))
        x1, y1 = struct.unpack("<HH", ctx.rd(n1, 4))
        ctx.log.append(("cost", x0, y0, x1, y1))
        ctx.set_s(0, 1.0 if (x0 == x1 or y0 == y1) else 1.4142135)
    def st_heur(ctx, a):
        n0, g = ctx.get_x(1), ctx.get_x(2)
        x0, y0 = struct.unpack("<HH", ctx.rd(n0, 4))
        xg, yg = struct.unpack("<HH", ctx.rd(g, 4))
        ctx.log.append(("heur", x0, y0))
        ctx.set_s(0, float(abs(xg - x0) + abs(yg - y0)))

    for only4 in (0, 1):
        ox, oy = 10, 20
        cur_nd  = nd_addr(2, 2)
        goal_nd = nd_addr(3, 3) # diagonal SE
        n_open_better = nd_addr(1, 2) # W: open (st=1) with high g -> unlink & re-insert!
        n_open_worse  = nd_addr(3, 2) # E: open (st=1) with low g -> skip!
        n_closed_reop = nd_addr(2, 1) # N: closed (st=2) with high g -> reopen!
        n_blocked     = nd_addr(2, 3) # S: blocked flag 0x04 -> skip!
        n_st3         = nd_addr(1, 1) # NW: st=3 -> skip!
        n_extra_head  = nd_addr(0, 0) # extra node in open list for sorted insertion
        mem = {
            eval_va: u64(eval_vt), eval_vt + 0x00: u64(V_COST), eval_vt + 0x08: u64(V_HEUR),
            grid_va + 0x00: u16(ox) + u16(oy), grid_va + 0x0C: i32(gw) + i32(gh),
            grid_va + 0x20: u64(nodes_va), grid_va + 0x28: u64(n_open_worse),
        }
        for ry in range(gh):
            for rx in range(gw):
                na = nd_addr(rx, ry)
                mem[na] = u16(ox + rx) + u16(oy + ry) + u8(0xFF) + u8(0) + u8(0) + u8(0)
        mem[cur_nd + 0x08] = f32(2.0)
        # Pre-built open list: n_open_worse (f=1.5) -> n_extra_head (f=4.5) -> n_open_better (f=99.0)
        mem[n_open_worse + 0x06]  = u8(1); mem[n_open_worse + 0x08]  = f32(0.5); mem[n_open_worse + 0x0C]  = f32(1.5); mem[n_open_worse + 0x18]  = u64(n_extra_head)
        mem[n_extra_head + 0x06]  = u8(1); mem[n_extra_head + 0x08]  = f32(2.0); mem[n_extra_head + 0x0C]  = f32(4.5); mem[n_extra_head + 0x18]  = u64(n_open_better)
        mem[n_open_better + 0x06] = u8(1); mem[n_open_better + 0x08] = f32(50.0); mem[n_open_better + 0x0C] = f32(99.0); mem[n_open_better + 0x18] = u64(0)
        mem[n_closed_reop + 0x06] = u8(2); mem[n_closed_reop + 0x08] = f32(20.0)
        mem[n_blocked + 0x05]     = u8(0x04)
        mem[n_st3 + 0x06]         = u8(3)
        mem[goal_nd + 0x05]       = u8(0x04) # goal bypasses blocked bit!
        h.run_both(0x025BDA30, x_in={0: grid_va, 1: cur_nd, 2: eval_va, 3: only4, 4: goal_nd},
                   mem_init=mem,
                   check_ranges=[(grid_va + 0x28, 8), (nodes_va, gw * gh * 0x28)],
                   stubs={V_COST: st_cost, V_HEUR: st_heur},
                   label=f"025bda30_only4_{only4}")


# ============================================================================
# Priority 3 Tests (10 PCs: Player P2/P3 & Camera Focus)
# ============================================================================
def test_priority_3(h: Harness, rng: random.Random):
    print("Testing Priority 3 (10 PCs: Player P2/P3 & Camera Focus)...")
    B = HEAP_BASE + 0x1000
    mgr3e00_slot = struct.unpack("<Q", h.main_img_clean[0x042D3E00 - MAIN_BASE:0x042D3E08 - MAIN_BASE])[0]
    inv_pl_va    = struct.unpack("<Q", h.main_img_clean[0x042D1D60 - MAIN_BASE:0x042D1D68 - MAIN_BASE])[0]
    def_id_va    = struct.unpack("<Q", h.main_img_clean[0x042D1C88 - MAIN_BASE:0x042D1C90 - MAIN_BASE])[0]

    # 1. 0x01dd7d50 (Player::getActionParamRowById)
    mgr_va = B + 0x1000
    tbl_va = mgr_va + 0x20
    rarr   = B + 0x1400
    bcsv_w = B + 0x1500
    bcsv_h = B + 0x1600
    fl_arr = B + 0x1700
    # 1a: guard cold + null mgr -> init static 0x045cc9f8 & return 0x045cc9f8
    h.run_both(0x01DD7D50, x_in={0: 3},
               mem_init={0x045CCA70: u8(0), 0x045CC9F8: u32(0xDEADBEEF), mgr3e00_slot: u64(0)},
               check_ranges=[(0x045CCA70, 8), (0x045CC9F8, 4)], check_x0=True,
               label="01dd7d50_cold_null_mgr")
    # 1b: guard warm + fast array (0x1c0 > 0) hit & fallback idx 0
    for idx in (1, 9):
        mem = {
            0x045CCA70: u8(1), mgr3e00_slot: u64(mgr_va),
            tbl_va + 0x1B0: u32(4), tbl_va + 0x1B8: u64(rarr), tbl_va + 0x1C0: u32(3),
            rarr + 0: u64(B + 0x2000), rarr + 8: u64(B + 0x2040), rarr + 16: u64(B + 0x2080),
        }
        h.run_both(0x01DD7D50, x_in={0: idx}, mem_init=mem, check_x0=True,
                   label=f"01dd7d50_fast_{idx}")
    # 1c: BCSV slow path (0x1c0 == 0) hit, masked-out flag fallback to 0, and empty fallback to 0x045cc9f8
    for idx, fl_b in [(2, b"\x01\x01\x01"), (2, b"\x01\x01\x00"), (2, b"\x00\x00\x00")]:
        mem = {
            0x045CCA70: u8(1), mgr3e00_slot: u64(mgr_va),
            tbl_va + 0xB0: u64(bcsv_w), tbl_va + 0xC8: u32(3), tbl_va + 0xD0: u64(fl_arr),
            tbl_va + 0x1C0: u32(0),
            bcsv_w + 8: u64(bcsv_h),
            bcsv_h + 0: u32(3), bcsv_h + 4: u32(0x20), bcsv_h + 8: u16(2), bcsv_h + 0xA: u8(1),
            fl_arr: fl_b,
        }
        h.run_both(0x01DD7D50, x_in={0: idx}, mem_init=mem, check_x0=True,
                   label=f"01dd7d50_bcsv_{idx}_{fl_b.hex()}")

    # 2. 0x01dd7040 (Player::getCurrentActionParamRow)
    pl_va  = B + 0x3000
    p70_va = B + 0x3200
    for has_p70, act_v in [(0, 5), (1, 2), (1, 0xEA), (1, 0xEB)]:
        mem = {
            0x045CCA70: u8(1), mgr3e00_slot: u64(mgr_va),
            tbl_va + 0x1B0: u32(0xF0), tbl_va + 0x1B8: u64(rarr), tbl_va + 0x1C0: u32(0xF0),
            rarr + 0: u64(B + 0x4000), rarr + 2 * 8: u64(B + 0x4040), rarr + 0xEA * 8: u64(B + 0x4080),
            pl_va + 0x70: u64(p70_va if has_p70 else 0), p70_va + 0x280: u32(act_v),
        }
        h.run_both(0x01DD7040, x_in={0: pl_va}, mem_init=mem, check_x0=True,
                   label=f"01dd7040_{has_p70}_{act_v:#x}")

    # 3. 0x0101c6a0 (Angle::diffDeg — edge cases + randomized)
    out_d = B + 0x100
    ang_cases = [
        (0.0, 0.0), (45.0, 45.0), (10.0, 50.0), (50.0, 10.0),
        (10.0, 350.0), (350.0, 10.0), (0.0, 180.0), (180.0, 0.0),
        (-30.0, 400.0), (750.0, -750.0), (-0.5, 360.5), (179.99, 0.0), (180.01, 0.0),
    ] + [(rng.uniform(-900.0, 900.0), rng.uniform(-900.0, 900.0)) for _ in range(15)]
    for ci, (a, b) in enumerate(ang_cases):
        h.run_both(0x0101C6A0, x_in={0: out_d}, s_in={0: a, 1: b},
                   check_ranges=[(out_d, 4)], check_x0_w=True, label=f"0101c6a0_{ci}")

    # 4. 0x01e70300 (Camera::getPlayerFocusPos)
    pid_va = B + 0x100
    for ci, (r1, r2, pid) in enumerate([(0, 0, 2), (1, 1, 8), (1, 0, 3), (1, 1, 0), (1, 1, 7)]):
        def _st_id(ctx, a, seq=(r1, r2)):
            idx = len(ctx.log)
            v = seq[idx] if idx < len(seq) else 0
            ctx.log.append((a, ctx.get_x(0), v)); ctx.set_x(0, v)
        mem = {pid_va: u8(pid), mgr3e00_slot: u64(mgr_va)}
        h.run_both(0x01E70300, x_in={0: pid_va}, mem_init=mem,
                   stubs={0x01DA4020: _st_id}, check_x0=True, label=f"01e70300_{ci}")

    # 5. 0x0265f8d0 (SoundParam::findByKind — cold & warm BCSV col cache, kind<=13 & >13, x0/x1)
    snd_mgr_slot = struct.unpack("<Q", h.main_img_clean[0x042D0E18 - MAIN_BASE:0x042D0E20 - MAIN_BASE])[0]
    bcsv_init_va = struct.unpack("<Q", h.main_img_clean[0x04300C50 - MAIN_BASE:0x04300C58 - MAIN_BASE])[0]
    bcsv_tbl_va  = struct.unpack("<Q", h.main_img_clean[0x04300C58 - MAIN_BASE:0x04300C60 - MAIN_BASE])[0]
    tbl_e90_va   = struct.unpack("<Q", h.main_img_clean[0x04300E90 - MAIN_BASE:0x04300E98 - MAIN_BASE])[0]
    tbl_e98_va   = struct.unpack("<Q", h.main_img_clean[0x04300E98 - MAIN_BASE:0x04300EA0 - MAIN_BASE])[0]
    smgr_va = B + 0x10000
    stbl_va = B + 0x200000 # keep well inside HEAP_SIZE (4 MB)
    # Wait: smgr + 0x1a9608 -> offset 0x1a9608 is ~1.74 MB, fits inside 4 MB HEAP!
    sbcsv_h = B + 0x201000
    sbcsv_w = B + 0x201400
    k_tbl   = B + 0x202000
    k_s0    = B + 0x202100
    k_s1    = B + 0x202120
    kind_va = B + 0x202200
    o0_va   = B + 0x202210
    o1_va   = B + 0x202220
    lut0_va = B + 0x202300
    lut1_va = B + 0x202340
    # Build real BCSV header at sbcsv_h with 2 columns (one matching hash 0x85cf1615 at off=8) and 2 rows
    row_sz = 0x20
    hdr_sz = 0x1C
    row0_off = hdr_sz + 2 * 8 # 0x2C
    row1_off = row0_off + row_sz # 0x4C
    row0_va = sbcsv_h + row0_off
    row1_va = sbcsv_h + row1_off

    for ci, (init_fl, use_fast, kind_v, rid_ret, o0, o1) in enumerate([
        (0, 0, 1, 2, o0_va, o1_va),   # cold col cache, BCSV header path, kind=1 matches row1
        (1, 1, 1, 2, o0_va, o1_va),   # warm col cache, fast array path
        (1, 0, 99, 1, o0_va, 0),      # kind > 13 fallback string (no match)
        (1, 0, 0, 5, o0_va, o1_va),   # match row0, rid out-of-range -> 0
    ]):
        def _st_00d0(ctx, a): ctx.log.append((a,)); ctx.set_x(0, k_tbl)
        def _st_5ea0(ctx, a, rr=rid_ret): ctx.log.append((a, ctx.get_x(0))); ctx.set_x(0, rr)
        mem = {
            snd_mgr_slot: u64(smgr_va),
            smgr_va + 0x1A9608: u64(stbl_va),
            bcsv_init_va: u8(init_fl),
            bcsv_tbl_va: (u32(0xFFFFFFFF) * 3 + u32(8)) if init_fl else (b"\x00" * 16),
            tbl_e90_va: u32(4) + u32(0) + u64(lut0_va),
            tbl_e98_va: u32(4) + u32(0) + u64(lut1_va),
            lut0_va: u16(1) + u16(5) + u16(7) + u16(12),
            lut1_va: u16(2) + u16(4) + u16(9) + u16(3),  # 9 > 8 clamped to 0!
            stbl_va + 0xB0: u64(sbcsv_w), stbl_va + 0xC8: u32(0),
            stbl_va + 0x1B0: u32(2), stbl_va + 0x1B8: u64(B + 0x202400),
            stbl_va + 0x1C0: u32(2 if use_fast else 0),
            B + 0x202400: u64(row0_va) + u64(row1_va),
            sbcsv_w + 8: u64(sbcsv_h),
            sbcsv_h + 0: u32(2), sbcsv_h + 4: u32(row_sz), sbcsv_h + 8: u16(2), sbcsv_h + 0xA: u8(1),
            sbcsv_h + hdr_sz + 0: u32(0x11111111) + u32(4),
            sbcsv_h + hdr_sz + 8: u32(0x85CF1615) + u32(8),
            row0_va + 0: u32(row0_off), row0_va + 8: b"Wood\x00",
            row1_va + 0: u32(row1_off), row1_va + 8: b"Stone\x00",
            k_s0: b"Wood\x00", k_s1: b"Stone\x00",
            k_tbl: u64(k_s0) + u64(k_s1),
            kind_va: i32(kind_v),
            o0_va: u32(0x99), o1_va: u32(0x88),
        }
        h.run_both(0x0265F8D0, x_in={0: o0, 1: o1, 2: kind_va}, mem_init=mem,
                   check_ranges=[(o0_va, 4), (o1_va, 4), (bcsv_init_va, 1), (bcsv_tbl_va, 16)],
                   stubs={0x026600D0: _st_00d0, 0x02665EA0: _st_5ea0},
                   label=f"0265f8d0_{ci}")

    # 6. 0x01dfd2f0 (Player::calcDemoReadyTargetPos)
    V_R1 = STUB_BASE + 0x350
    V_108 = STUB_BASE + 0x354
    V_F0  = STUB_BASE + 0x358
    rtti_dc0_g = struct.unpack("<Q", h.main_img_clean[0x042D1DC0 - MAIN_BASE:0x042D1DC8 - MAIN_BASE])[0]
    rtti_dc0_d = struct.unpack("<Q", h.main_img_clean[0x042D1DC8 - MAIN_BASE:0x042D1DD0 - MAIN_BASE])[0]
    p_obj = B + 0x5000
    p_p68 = B + 0x5400
    t_obj = B + 0x5800
    t_vt  = B + 0x5900
    t_pos = B + 0x5C00
    cfg_va = B + 0x6000
    cfg_vt = B + 0x6800
    cfg_val = B + 0x6900
    o22, o21, o19 = B + 0x6A00, B + 0x6A20, B + 0x6A30

    for ci, (rtti_ok, tgt_ret, p_pos, t_p, s12_v) in enumerate([
        (1, t_pos, (10.0, 1.0, 20.0), (7.0, 1.0, 16.0), 8.0),   # s12 - s8 = 3.0 > 0.25 -> flag=1
        (1, t_pos, (10.0, 1.0, 20.0), (7.0, 1.0, 16.0), 4.0),   # s12 - s8 = -1.0 <= 0.25 -> flag=0
        (1, t_pos, (7.0, 1.0, 16.0), (7.0, 1.0, 16.0), 3.0),    # len == 0!
        (0, t_pos, (10.0, 1.0, 20.0), (7.0, 1.0, 16.0), 3.0),   # RTTI fail -> fallback to actor pos
        (1, 0, (10.0, 1.0, 20.0), (7.0, 1.0, 16.0), 3.0),       # null tgt_pos -> fallback
    ]):
        def make_d2f0_stubs(ok, tp):
            def s_5cb0(ctx, a): ctx.log.append((a, ctx.get_x(0))); ctx.set_x(0, 0x77)
            def s_fef0(ctx, a):
                ctx.log.append((a, ctx.rd(ctx.get_x(1), 4), ctx.rd(ctx.get_x(2), 4), ctx.get_x(3)))
                ctx.wr(ctx.get_x(0), u64(t_obj) + u8(1) + u8(0) + u8(1))
            def s_r1(ctx, a): ctx.log.append((a, ctx.get_x(0), ctx.get_x(1))); ctx.set_x(0, ok)
            def s_108(ctx, a): ctx.log.append((a, ctx.get_x(0))); ctx.set_x(0, tp)
            def s_fb50(ctx, a): ctx.log.append((a,)); ctx.set_x(0, cfg_va)
            def s_f0(ctx, a): ctx.log.append((a, ctx.get_x(0))); ctx.set_x(0, cfg_val)
            def s_d150(ctx, a):
                ctx.log.append((a, ctx.get_x(0), ctx.rd(ctx.get_x(1), 12), ctx.get_x(2)))
                ctx.set_s(0, 0.75)
            return {0x011F5CB0: s_5cb0, 0x0103FEF0: s_fef0, V_R1: s_r1, V_108: s_108,
                    0x01E6FB50: s_fb50, V_F0: s_f0, 0x01DAD150: s_d150}
        mem = {
            rtti_dc0_g: u8(1), rtti_dc0_d: u64(0x5555),
            p_obj + 0x68: u64(p_p68), p_obj + 0x230: u32(0x11),
            p_p68 + 0x278: vec3(*p_pos),
            t_obj: u64(t_vt), t_vt + 0x20: u64(V_R1), t_vt + 0x108: u64(V_108),
            t_pos: vec3(*t_p),
            cfg_va + 0x360: u64(cfg_vt), cfg_vt + 0xF0: u64(V_F0), cfg_val: f32(s12_v),
        }
        h.run_both(0x01DFD2F0, x_in={0: p_obj, 1: o22, 2: o21, 3: o19}, mem_init=mem,
                   check_ranges=[(o22, 12), (o21, 4), (o19, 4)], check_s012=True,
                   stubs=make_d2f0_stubs(rtti_ok, tgt_ret), label=f"01dfd2f0_{ci}")

    # 7. 0x01dfdf20 (Player::calcDemoReadyMove)
    rtti_630_g = struct.unpack("<Q", h.main_img_clean[0x042D2630 - MAIN_BASE:0x042D2638 - MAIN_BASE])[0]
    rtti_630_d = struct.unpack("<Q", h.main_img_clean[0x042D2638 - MAIN_BASE:0x042D2640 - MAIN_BASE])[0]
    for ci, (w178, rtti_ok, dd5bf0_v, d1e60_v, d6970_v, aa320_v, b286) in enumerate([
        (0, 0, 0x0E, 0, 0, 0.5, 0),      # w20=1 early exit
        (0, 1, 0x0E, 1, 1, 0.5, 0),      # w20=1 active, 017d1e60=1 & 017d6970=1 + pack/unpack + 01db1030
        (0, 1, 0x0E, 0, 0, 0.5, 0),      # w20=1 active, 017d1e60=0, w24=1 -> 017d4f50!
        (0, 1, 0x05, 0, 0, 0.5, 0),      # w20=1 active, dd5bf0 != 0xe -> 01daa970
        (1, 1, 0x0E, 0, 0, 1.5, 0),      # w20=0, aa320 > 1.0 -> 017d4f50 + 01daa3f0
        (1, 1, 0x0E, 0, 0, 0.5, 0),      # w20=0, aa320 <= 1.0 -> 01daa970 + 01daa3f0
    ]):
        def make_df20_stubs(rok, dd5, d1e, d69, aa3):
            def s_5cb0(ctx, a): ctx.log.append((a, ctx.get_x(0))); ctx.set_x(0, 0x77)
            def s_fef0(ctx, a):
                ctx.log.append((a, ctx.rd(ctx.get_x(1), 4), ctx.rd(ctx.get_x(2), 4)))
                ctx.wr(ctx.get_x(0), u64(t_obj) + u8(1) + u8(0) + u8(1))
            def s_r1(ctx, a): ctx.log.append((a, ctx.get_x(0), ctx.get_x(1))); ctx.set_x(0, rok)
            def s_108(ctx, a): ctx.log.append((a, ctx.get_x(0))); ctx.set_x(0, t_pos)
            def s_fb50(ctx, a): ctx.log.append((a,)); ctx.set_x(0, cfg_va)
            def s_f0(ctx, a): ctx.log.append((a, ctx.get_x(0))); ctx.set_x(0, cfg_val)
            def s_d150(ctx, a): ctx.log.append((a,)); ctx.set_s(0, 0.5)
            def s_ret(val): return lambda ctx, a: (ctx.log.append((a, ctx.get_x(0))), ctx.set_x(0, val))
            def s_log2(ctx, a): ctx.log.append((a, ctx.get_x(0), ctx.get_x(1)))
            def s_d4f50(ctx, a): ctx.log.append((a, ctx.get_x(0), ctx.rd(ctx.get_x(1), 16), ctx.get_x(2)))
            def s_db1030(ctx, a): ctx.log.append((a, ctx.get_x(0), ctx.rd(ctx.get_x(1), 12), ctx.get_s_bits(0)))
            def s_aa320(ctx, a): ctx.log.append((a, ctx.get_x(0), ctx.get_s_bits(0))); ctx.set_s(0, aa3)
            return {
                0x011F5CB0: s_5cb0, 0x0103FEF0: s_fef0, V_R1: s_r1, V_108: s_108,
                0x01E6FB50: s_fb50, V_F0: s_f0, 0x01DAD150: s_d150,
                0x01E2A3D0: s_log2, 0x01DD5BF0: s_ret(dd5),
                0x017BC0B0: s_ret(B + 0x7000), 0x017BE330: s_ret(B + 0x7100),
                0x017D1E60: lambda ctx, a: (ctx.log.append((a, ctx.get_x(0), ctx.rd(ctx.get_x(1), 16))), ctx.set_x(0, d1e)),
                0x01DFD590: s_log2, 0x017D6970: s_ret(d69),
                0x01DAA970: s_log2, 0x017D4F50: s_d4f50, 0x01DB1030: s_db1030,
                0x01DAA320: s_aa320, 0x01DAA3F0: s_log2,
            }
        mem = {
            rtti_dc0_g: u8(1), rtti_dc0_d: u64(0x5555),
            rtti_630_g: u8(1), rtti_630_d: u64(0x6666),
            p_obj + 0x68: u64(p_p68), p_obj + 0x178: u32(w178), p_obj + 0x230: u32(0x11),
            p_obj + 0xF00: u32(0), p_obj + 0x1018: b"\x00" * 16, p_obj + 0x12EC: u32(99),
            p_p68 + 0x278: vec3(10.0, 1.0, 20.0),
            t_obj: u64(t_vt), t_obj + 0x286: u8(b286),
            t_vt + 0x20: u64(V_R1), t_vt + 0x108: u64(V_108),
            t_pos: vec3(7.0, 1.0, 16.0),
            cfg_va + 0x360: u64(cfg_vt), cfg_vt + 0xF0: u64(V_F0), cfg_val: f32(8.0),
        }
        h.run_both(0x01DFDF20, x_in={0: p_obj}, mem_init=mem,
                   check_ranges=[(p_obj + 0xF00, 4), (p_obj + 0x1018, 0x14), (p_obj + 0x12EC, 4)],
                   stubs=make_df20_stubs(rtti_ok, dd5bf0_v, d1e60_v, d6970_v, aa320_v),
                   label=f"01dfdf20_{ci}")

    # 8 & 9. 0x017c6ab0 & 0x017c6a90 (PlayerJump::checkJumpTarget & wrapper)
    j_obj = B + 0x8000
    def make_jump_stubs(c2d00_seq, c1bb0_seq, c1d20_seq, c0c50_seq, cbd0_vec=(0.5, 0.0, 0.5)):
        def _next(ctx, tag, seq, default):
            idx = sum(1 for e in ctx.log if e[0] == tag)
            return seq[idx] if idx < len(seq) else default
        def s_02d0(ctx, a):
            p = ctx.get_x(0)
            x, y, z = struct.unpack("<3f", ctx.rd(p, 12))
            ctx.log.append(("02d0", x, y, z))
            # Snap to grid 5.0
            ctx.set_s(0, round(x / 5.0) * 5.0)
            ctx.set_s(1, y)
            ctx.set_s(2, round(z / 5.0) * 5.0)
        def s_fb50(ctx, a): ctx.log.append(("fb50",)); ctx.set_x(0, cfg_va)
        def s_f0(ctx, a): ctx.log.append(("f0", ctx.get_x(0))); ctx.set_x(0, cfg_val)
        def s_2d00(ctx, a):
            v = _next(ctx, "2d00", c2d00_seq, 0)
            ctx.log.append(("2d00", ctx.rd(ctx.get_x(0), 28), v)); ctx.set_x(0, v)
        def s_1bb0(ctx, a):
            v = _next(ctx, "1bb0", c1bb0_seq, 0)
            ctx.log.append(("1bb0", ctx.rd(ctx.get_x(0), 12), ctx.get_s_bits(0), ctx.get_x(2), ctx.get_x(3), v))
            ctx.set_x(0, v)
        def s_1d20(ctx, a):
            v = _next(ctx, "1d20", c1d20_seq, 0)
            ctx.log.append(("1d20", ctx.rd(ctx.get_x(0), 12), ctx.get_s_bits(0), ctx.get_x(1), v))
            ctx.set_x(0, v)
        def s_0c50(ctx, a):
            v = _next(ctx, "0c50", c0c50_seq, 1)
            ctx.log.append(("0c50", ctx.rd(ctx.get_x(0), 12), ctx.get_s_bits(0),
                            ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), v))
            ctx.set_x(0, v)
        def s_cbd0(ctx, a):
            ctx.log.append(("cbd0", ctx.rd(ctx.get_x(0), 4), ctx.rd(ctx.get_x(1), 12)))
            ctx.wr(ctx.get_x(1), vec3(*cbd0_vec))
        def s_aba0(ctx, a): ctx.log.append(("aba0",))
        return {
            0x017C02D0: s_02d0, 0x01E6FB50: s_fb50, V_F0: s_f0,
            0x017C2D00: s_2d00, 0x017C1BB0: s_1bb0, 0x017C1D20: s_1d20,
            0x017C0C50: s_0c50, 0x0101CBD0: s_cbd0, 0x01E5ABA0: s_aba0,
        }

    jump_cases = [
        # Quad 0 (+5,+5) step 1 -> returns 2
        ("q0_s1", 0x10000000, [1, 0, 0, 1, 0, 0], [0, 0], [0, 0, 0, 0], [], (0.5, 0, 0.5)),
        # Quad 1 (+5,-5) step 2 -> returns 3 (step 1 fails on 1bb0)
        ("q1_s2", 0x50000000, [1, 0, 1, 0, 0, 0, 0], [1, 0, 0], [0, 0, 0, 0], [], (0.5, 0, 0.5)),
        # Quad 2 (-5,+5) step 3 -> returns 3 (steps 1 & 2 fail on 2d00)
        ("q2_s3", 0xE0000000, [0, 1, 0, 1, 1, 1, 0, 0], [0, 0], [0, 0, 0, 0], [], (0.5, 0, 0.5)),
        # Quad 3 (-5,-5) step 1 -> returns 2
        ("q3_s1", 0xA0000000, [0, 1, 1, 0, 0, 0], [0, 0], [0, 0, 0, 0], [], (0.5, 0, 0.5)),
        # Diagonal reflection fallback (oct|4 == 5 -> w25=0x20000000), d_x < 0 flip -> returns 1!
        ("diag_oct5_ret1", 0x10000000, [0, 0, 0, 0, 0, 1, 0], [], [1, 1], [1, 1, 1], (-0.7, 0.0, -0.3)),
        # Diagonal reflection fallback (oct|4 != 5 -> w25=0x60000000), d_x >= 0 -> returns 1!
        ("diag_oct3_ret1", 0x50000000, [0, 0, 0, 0, 0, 1, 0], [], [1, 1], [1, 1, 1], (0.7, 0.0, 0.3)),
        # Diagonal reflection fail -> returns 0
        ("diag_ret0", 0x90000000, [0, 0, 0, 0, 1], [], [1], [], (0.5, 0, 0.5)),
    ]
    for tag, yaw, q2d, q1b, q1d, q0c, dv in jump_cases:
        mem = {
            j_obj + 0x00: vec3(11.2, 2.0, 19.3), j_obj + 0x0C: u32(yaw),
            cfg_va + 0x2A0: u64(cfg_vt), cfg_vt + 0xF0: u64(V_F0), cfg_val: f32(2.5),
        }
        h.run_both(0x017C6AB0, x_in={0: j_obj}, mem_init=mem,
                   check_ranges=[(j_obj + 0x10, 12)],
                   stubs=make_jump_stubs(q2d, q1b, q1d, q0c, dv),
                   check_x0_w=True, label=f"017c6ab0_{tag}")
    # Wrapper 0x017c6a90
    mem = {
        j_obj + 0x00: vec3(11.2, 2.0, 19.3), j_obj + 0x0C: u32(0x10000000),
        cfg_va + 0x2A0: u64(cfg_vt), cfg_vt + 0xF0: u64(V_F0), cfg_val: f32(2.5),
    }
    h.run_both(0x017C6A90, x_in={0: j_obj}, mem_init=mem,
               check_ranges=[(j_obj + 0x10, 12)],
               stubs=make_jump_stubs([1, 0, 0, 1, 0, 0], [0, 0], [0, 0, 0, 0], []),
               check_x0=True, label="017c6a90_wrap")

    # 10. 0x01e99b10 (PlayerInput::calc)
    pad_mgr_slot = struct.unpack("<Q", h.main_img_clean[0x042D2910 - MAIN_BASE:0x042D2918 - MAIN_BASE])[0]
    pi_va   = B + 0x10000
    arg_va  = B + 0x11000
    flag_va = B + 0x11200
    pmgr_va = B + 0x12000 # +0x4f0dc inside HEAP
    pad_va  = B + 0x70000
    cfg_pi  = B + 0x71000
    cfg_vt2 = B + 0x72000
    cfg_f_a = B + 0x72100
    V_F0_2  = STUB_BASE + 0x360

    def make_pi_stubs(pad_ret, b_hold0, b_hold1, stick_xy, dead_v, lim_v, trig_ac=1):
        def s_dd10(ctx, a): ctx.log.append(("dd10", ctx.get_x(0))); ctx.set_x(0, 1)
        def s_0590(ctx, a): ctx.log.append(("0590", ctx.get_x(0))); ctx.set_x(0, flag_va)
        def s_fb50(ctx, a): ctx.log.append(("fb50",)); ctx.set_x(0, cfg_pi)
        def s_f0(ctx, a):
            off = ctx.get_x(0) - cfg_pi
            ctx.log.append(("f0", off))
            if off == 0x120: ctx.set_x(0, cfg_f_a + 0)
            elif off == 0x150: ctx.set_x(0, cfg_f_a + 4)
            elif off == 0x180: ctx.set_x(0, cfg_f_a + 8)
            elif off == 0x1B0: ctx.set_x(0, cfg_f_a + 12)
            else: ctx.set_x(0, cfg_f_a + 16)
        def s_f3d0(ctx, a):
            ctx.log.append(("f3d0", ctx.get_x(0), ctx.get_s_bits(0), ctx.get_s_bits(1), ctx.get_s_bits(2)))
        def s_1890(ctx, a): ctx.log.append(("1890", ctx.get_x(1) & 0xFFFFFFFF)); ctx.set_x(0, 1)
        def s_1680(ctx, a): ctx.log.append(("1680", ctx.get_x(1) & 0xFFFFFFFF)); ctx.set_x(0, pad_ret)
        def s_3fc0(ctx, a):
            ctx.log.append(("3fc0", ctx.get_x(1)))
            ctx.wr(ctx.get_x(0), u8(0xFF))
        def s_4020(ctx, a):
            v = ctx.rd(ctx.get_x(0), 1)[0]
            ctx.log.append(("4020", v)); ctx.set_x(0, 0 if v == 0xFF else 1)
        def s_97b0(ctx, a): ctx.log.append(("97b0", ctx.get_x(0))); ctx.set_x(0, 1)
        def s_a400(ctx, a):
            ctx.log.append(("a400", ctx.rd(ctx.get_x(1), 0x2C)))
            ctx.wr(ctx.get_x(0) + 0x24, struct.pack("<2f", *stick_xy))
        def s_b2e0(ctx, a): ctx.log.append(("b2e0", ctx.get_x(0)))
        def s_b560(ctx, a):
            ctx.log.append(("b560", ctx.get_x(0)))
            ctx.wr(ctx.get_x(0) + 0x08, u32(b_hold0) + u32(b_hold1))
        def s_acd0(ctx, a): ctx.log.append(("acd0", ctx.rd(ctx.get_x(0), 0x10))); ctx.set_x(0, trig_ac)
        def s_e5d0(ctx, a):
            ctx.log.append(("e5d0", ctx.rd(ctx.get_x(0), 8)))
            ctx.wr(ctx.get_x(8), u32(0x40000000)) # 90 deg
        def s_3510(ctx, a): ctx.log.append(("3510", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF))
        return {
            0x01FEDD10: s_dd10, 0x01E70590: s_0590, 0x01E6FB50: s_fb50, V_F0_2: s_f0,
            0x02EFF3D0: s_f3d0, 0x011B1890: s_1890, 0x011B1680: s_1680,
            0x01DA3FC0: s_3fc0, 0x01DA4020: s_4020, 0x017C97B0: s_97b0,
            0x01E9A400: s_a400, 0x01E9B2E0: s_b2e0, 0x01E9B560: s_b560,
            0x01E7ACD0: s_acd0, 0x01E9E5D0: s_e5d0, 0x011B3510: s_3510,
        }

    pi_cases = [
        # (name, w294, w298, w23, pad_ret, arg0, arg_a, pmgr_fl, stick, dead, lim, b20)
        ("neg_w23",    1, 1, -1, pad_va, 1, 0, 0, (0.5, 0.5), 0.1, 45.0, 0),
        ("null_pad",   0, 0, 0,  0,      1, 0, 0, (0.5, 0.5), 0.1, 45.0, 0),
        ("arg0_off",   0, 0, 0,  pad_va, 0, 0, 0, (0.5, 0.5), 0.1, 45.0, 0),
        ("pmgr_block", 0, 0, 0,  pad_va, 1, 0, 2, (0.5, 0.5), 0.1, 45.0, 0),
        ("still_rst",  2, 0, 0,  pad_va, 1, 0, 0, (0.5, 0.5), 0.1, 45.0, 0),
        ("active_a0",  0, 0, 0,  pad_va, 1, 0, 0, (0.6, 0.8), 0.15, 60.0, 1),  # full active, abs_d < lim -> inc 2a0!
        ("active_a1",  0, 0, 0,  pad_va, 1, 1, 0, (0.6, 0.8), 0.15, 10.0, 0),  # arg+0xa=1, abs_d >= lim -> 2a0=0!
        ("deadzone",   0, 0, 0,  pad_va, 1, 0, 0, (0.05, 0.05), 0.2, 45.0, 0), # mag < dead -> 2a0=0
    ]
    for tag, w294, w298, w23, pret, a0, aa, pfl, sxy, dead, lim, b20 in pi_cases:
        mem = {
            pad_mgr_slot: u64(pmgr_va), def_id_va: u32(0x1234),
            pmgr_va + 0x4F0DC: u32(pfl),
            flag_va: u32(1 << 27),
            pad_va + 0x08: u8(0x02), pad_va + 0x8C: u8(0x02),
            pad_va + 0x98: f32(0.3) + f32(-0.4),
            cfg_pi + 0x120: u64(cfg_vt2), cfg_pi + 0x150: u64(cfg_vt2),
            cfg_pi + 0x180: u64(cfg_vt2), cfg_pi + 0x1B0: u64(cfg_vt2),
            cfg_pi + 0x660: u64(cfg_vt2), cfg_vt2 + 0xF0: u64(V_F0_2),
            cfg_f_a: struct.pack("<5f", dead, 0.5, 0.8, 0.9, lim),
            pi_va + 0x08: u32(0x12345678) + u32(0x9A),
            pi_va + 0x18: u64(0x1122334455667788),
            pi_va + 0x20: u8(b20), pi_va + 0x24: f32(0.2) + f32(0.3),
            pi_va + 0x40: u64(p_obj), pi_va + 0x288: u32(2),
            pi_va + 0x290: u8(1), pi_va + 0x294: u32(w294), pi_va + 0x298: u32(w298),
            pi_va + 0x2A0: u32(5),
            p_obj + 0x68: u64(p_p68), p_p68 + 0x2B4: u32(0x30000000), # 67.5 deg -> diff=22.5 deg
            arg_va + 0x00: u8(a0), arg_va + 0x04: i32(w23),
            arg_va + 0x08: u8(1) + u8(0) + u8(aa), arg_va + 0x0C: u32(7),
            arg_va + 0x10: u8(2), arg_va + 0x14: u32(0x99),
        }
        h.run_both(0x01E99B10, x_in={0: pi_va, 1: arg_va}, mem_init=mem,
                   check_ranges=[(pi_va, 0x2B0), (flag_va, 4)],
                   stubs=make_pi_stubs(pret, 0x80000005, 0x00000201, sxy, dead, lim),
                   check_x0_w=True, label=f"01e99b10_{tag}")


# ============================================================================
# Cross-TU Direct Weak->Strong Wiring & Register() Verification
# ============================================================================
CROSS_TU_RT_H = r"""
#pragma once
#include <stdint.h>
#include "cpu.h"
typedef void (*HostFn)(Cpu *c);
#define ACNH_HOT
#ifndef GUEST_LO
#define GUEST_LO 0x01000000ull
#endif
#ifndef GUEST_HI
#define GUEST_HI 0x3b000000ull
#endif
void guest_call(Cpu *c, uint64_t addr);
void rt_dispatch(Cpu *c);
void hle_override(uint64_t addr, HostFn fn, const char *name);
void wiiu_log(const char *fmt, ...);
"""

CROSS_TU_SHIM_C = r"""
#include <stdint.h>
#include <stddef.h>
#include "cpu.h"
#include "rt.h"
#include "game_hot_hle.h"

extern void game_hot_hle_t41_amc_p23_hot_register(void);
extern void hle_game_02660ff0(Cpu *c);
extern void hle_game_01da97a0(Cpu *c);
extern void hle_game_017d2ac0(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;
void xtu_set_guest_callback(GuestCallCb cb) { g_cb = cb; }
void guest_call(Cpu *c, uint64_t addr) { if (g_cb) g_cb(c, addr); }
void rt_dispatch(Cpu *c) { if (g_cb) g_cb(c, c->pc); }
void wiiu_log(const char *fmt, ...) { (void)fmt; }
uint32_t wiiu_current_core(void) { return 0u; }

/* Shims for strong Tier-1 HLEs referenced by t38 */
void hle_game_02f577f0(Cpu *c) { guest_call(c, 0x02f577f0ull); }
void hle_game_02f57ed0(Cpu *c) { guest_call(c, 0x02f57ed0ull); }
void hle_game_02f57fe0(Cpu *c) { guest_call(c, 0x02f57fe0ull); }

static uint64_t g_reg_pcs[128];
static uint32_t g_reg_cnt = 0;

void hle_override(uint64_t pc, HostFn fn, const char *name) {
    (void)fn; (void)name;
    if (g_reg_cnt < 128) g_reg_pcs[g_reg_cnt++] = pc;
}

uint32_t xtu_run_register(void) {
    g_reg_cnt = 0;
    game_hot_hle_t41_amc_p23_hot_register();
    return g_reg_cnt;
}

uint64_t xtu_reg_pc(uint32_t i) {
    return (i < g_reg_cnt) ? g_reg_pcs[i] : 0ull;
}

void xtu_call_02660ff0(Cpu *c) { g_guest_base = c->mem; hle_game_02660ff0(c); }
void xtu_call_01da97a0(Cpu *c) { g_guest_base = c->mem; hle_game_01da97a0(c); }
void xtu_call_017d2ac0(Cpu *c) { g_guest_base = c->mem; hle_game_017d2ac0(c); }
"""


def test_cross_tu_wiring(main_nso: Path, tmp_dir: Path, expected_pcs: set[int]):
    print("Testing Cross-TU Direct Wiring (t38->t41, t32->t41) + register()...")
    (tmp_dir / "rt.h").write_text(CROSS_TU_RT_H)
    shim_c = tmp_dir / "xtu_shim.c"
    shim_c.write_text(CROSS_TU_SHIM_C)
    so_path = tmp_dir / "libxtu_t41_t38_t32.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{tmp_dir}",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t41_amc_p23_hot.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t38_phive_as.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t32_player_p23.c"),
        str(shim_c),
        "-lm",
        "-o", str(so_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("CROSS-TU LINK FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)

    lib = ctypes.CDLL(str(so_path))
    lib.xtu_set_guest_callback.argtypes = [GUEST_CALL_CB]
    lib.xtu_run_register.restype = ctypes.c_uint32
    lib.xtu_reg_pc.argtypes = [ctypes.c_uint32]
    lib.xtu_reg_pc.restype = ctypes.c_uint64
    for fn_name in ("xtu_call_02660ff0", "xtu_call_01da97a0", "xtu_call_017d2ac0"):
        getattr(lib, fn_name).argtypes = [ctypes.POINTER(Cpu)]

    # 1. Verify register() registers all 39 unique PCs
    cnt = lib.xtu_run_register()
    reg_pcs = [lib.xtu_reg_pc(i) for i in range(cnt)]
    assert cnt == 39, f"register() registered {cnt} PCs, expected 39"
    assert len(set(reg_pcs)) == 39, "Duplicate PCs in register()"
    assert set(reg_pcs) == expected_pcs, "register() PC set mismatch"

    # Build a small helper running Unicorn vs linked cross-TU C
    main_img, main_sz = load_relocated_nso(main_nso, MAIN_BASE)
    mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
    mu.mem_map(RET_LR, 0x1000, UC_PROT_ALL)
    mu.mem_write(RET_LR, ARM64_RET_INSN)
    mu.mem_map(STUB_BASE, 0x10000, UC_PROT_ALL)
    mu.mem_write(STUB_BASE, ARM64_RET_INSN * (0x10000 // 4))
    mu.mem_map(MAIN_BASE, main_sz, UC_PROT_ALL)
    mu.mem_write(MAIN_BASE, main_img)
    mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
    mu.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)
    arena = (ctypes.c_uint8 * ARENA_SIZE)()
    ctypes.memmove(ctypes.addressof(arena) + MAIN_BASE, main_img, main_sz)

    def run_xtu(pc, c_fn, x_in, mem_init, stubs, check_ranges, forbidden_guest_calls, label):
        sp_init = STACK_BASE + STACK_SIZE - 0x4000
        patches = []
        for a, d in mem_init.items():
            if MAIN_BASE <= a < MAIN_BASE + main_sz:
                patches.append((a, bytes(main_img[a - MAIN_BASE:a - MAIN_BASE + len(d)])))
        zero_buf = b"\x00" * 0x40000
        # Unicorn
        mu.mem_write(HEAP_BASE, zero_buf)
        mu.mem_write(STACK_BASE, b"\x00" * STACK_SIZE)
        for a, d in mem_init.items():
            mu.mem_write(a, d)
        uc_log = []
        uc_ctx = StubCtx(
            lambda r: mu.reg_read(UC_XREGS[r]),
            lambda r, v: mu.reg_write(UC_XREGS[r], v & 0xFFFFFFFFFFFFFFFF),
            lambda r: mu.reg_read(UC_QREGS[r]),
            lambda r, v: mu.reg_write(UC_QREGS[r], v & ((1 << 128) - 1)),
            lambda r: bits_f32(mu.reg_read(UC_QREGS[r]) & 0xFFFFFFFF),
            lambda r, v: mu.reg_write(UC_QREGS[r], f32_bits(v)),
            lambda r: mu.reg_read(UC_QREGS[r]) & 0xFFFFFFFF,
            lambda r, u: mu.reg_write(UC_QREGS[r], u & 0xFFFFFFFF),
            lambda: mu.reg_read(UC_ARM64_REG_SP),
            lambda: mu.reg_read(UC_ARM64_REG_X30),
            lambda a, sz: bytes(mu.mem_read(a, sz)),
            lambda a, b: mu.mem_write(a, b),
            uc_log,
        )
        all_stubs = dict(DEFAULT_LIBC_STUBS)
        all_stubs.update(stubs)
        hooks = []
        for sa, sfn in all_stubs.items():
            mu.ctl_remove_cache(sa, sa + 4)
            def _mk(fn, addr):
                def _hk(u, _a, _s, _ud):
                    fn(uc_ctx, addr)
                    u.reg_write(UC_ARM64_REG_PC, u.reg_read(UC_ARM64_REG_X30))
                return _hk
            hooks.append(mu.hook_add(UC_HOOK_CODE, _mk(sfn, sa), begin=sa, end=sa))
        for r in range(9):
            mu.reg_write(UC_XREGS[r], x_in.get(r, 0))
        mu.reg_write(UC_ARM64_REG_X30, RET_LR)
        mu.reg_write(UC_ARM64_REG_SP, sp_init)
        mu.emu_start(pc, RET_LR, timeout=5_000_000, count=500_000)
        for hk in hooks:
            mu.hook_del(hk)
        uc_mem = {a: bytes(mu.mem_read(a, sz)) for a, sz in check_ranges}
        for a, orig in reversed(patches):
            mu.mem_write(a, orig)

        # Linked C
        bp = ctypes.addressof(arena)
        ctypes.memset(bp + HEAP_BASE, 0, len(zero_buf))
        ctypes.memset(bp + STACK_BASE, 0, STACK_SIZE)
        for a, d in mem_init.items():
            ctypes.memmove(bp + a, d, len(d))
        c_log = []
        cpu = Cpu()
        cpu.mem = bp
        cpu.sp = sp_init
        cpu.x[30] = RET_LR
        for r in range(9):
            cpu.x[r] = x_in.get(r, 0)
        c_ctx = StubCtx(
            lambda r: cpu.x[r],
            lambda r, v: setattr(cpu.x, str(r), v),  # unused
            None, None, None, None, None, None,
            lambda: cpu.sp, lambda: cpu.x[30],
            lambda a, sz: ctypes.string_at(bp + a, sz),
            lambda a, b: ctypes.memmove(bp + a, b, len(b)),
            c_log,
        )
        def _c_set_x(r, v): cpu.x[r] = v & 0xFFFFFFFFFFFFFFFF
        def _c_get_s_bits(r): return struct.unpack("<I", bytes(cpu.v[r].b[:4]))[0]
        def _c_set_s_bits(r, u):
            bs = struct.pack("<I", u & 0xFFFFFFFF) + b"\x00" * 12
            for k in range(16): cpu.v[r].b[k] = bs[k]
        c_ctx.set_x = _c_set_x
        c_ctx.get_s_bits = _c_get_s_bits
        c_ctx.set_s_bits = _c_set_s_bits
        c_ctx.get_s = lambda r: bits_f32(_c_get_s_bits(r))
        c_ctx.set_s = lambda r, v: _c_set_s_bits(r, f32_bits(v))

        def on_gc(_cp, addr):
            assert addr not in forbidden_guest_calls, (
                f"[{label}] Cross-TU direct call BROKEN: hit guest_call(0x{addr:08x})!"
            )
            fn = all_stubs.get(addr)
            assert fn is not None, f"[{label}] Unexpected guest_call(0x{addr:08x})"
            fn(c_ctx, addr)
        cb_ref = GUEST_CALL_CB(on_gc)
        lib.xtu_set_guest_callback(cb_ref)
        c_fn(ctypes.byref(cpu))
        c_mem = {a: ctypes.string_at(bp + a, sz) for a, sz in check_ranges}
        for a, orig in reversed(patches):
            ctypes.memmove(bp + a, orig, len(orig))

        assert c_log == uc_log, f"[{label}] log mismatch:\n  C ={c_log}\n  UC={uc_log}"
        for a, sz in check_ranges:
            assert c_mem[a] == uc_mem[a], f"[{label}] mem mismatch at 0x{a:08x}"

    B = HEAP_BASE + 0x1000
    # 2. Cross-TU t38 (0x02660ff0) -> direct strong t41 (0x02f27c00 -> 0x02f27850 -> 0x02f24910)
    V_E0 = STUB_BASE + 0x400
    V_A0 = STUB_BASE + 0x404
    V_B48 = STUB_BASE + 0x408
    self_as = B + 0x100
    arg_as  = B + 0x200
    ctrl_as = B + 0x1000
    bld_as  = B + 0x3000
    bld_vt  = B + 0x3040
    mem_t38 = {
        self_as + 0x70: u64(ctrl_as),
        arg_as + 0x98: u8(1),
        ctrl_as + 0x18: u32(0), ctrl_as + 0x28: u64(bld_as), ctrl_as + 0x40: u64(0),
        ctrl_as + 0x58: u32(2), ctrl_as + 0x5C: u32(0), ctrl_as + 0x60: u32(0),
        ctrl_as + 0x1CE8: u16(7),
        bld_as: u64(bld_vt), bld_vt + 0xE0: u64(V_E0), bld_vt + 0xA0: u64(V_A0), bld_vt + 0x48: u64(V_B48),
    }
    stubs_t38 = {
        V_E0: lambda ctx, a: ctx.log.append(("e0", ctx.get_x(1) & 0xFFFFFFFF)),
        V_A0: lambda ctx, a: (ctx.log.append(("a0", ctx.get_x(1) & 0xFFFFFFFF)), ctx.set_x(0, 4)),
        V_B48: lambda ctx, a: ctx.log.append(("b48", ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF, ctx.get_x(3) & 0xFFFFFFFF)),
    }
    run_xtu(0x02660FF0, lib.xtu_call_02660ff0, {0: self_as, 1: arg_as}, mem_t38, stubs_t38,
            [(ctrl_as + 0x58, 12), (ctrl_as + 0x1CE8, 4)], {0x02F27C00, 0x02F27850, 0x02F24910},
            "xtu_t38_02660ff0_to_t41_02f27c00")

    # 3. Cross-TU t32 (0x01da97a0) -> direct strong t41 (0x01dd7040)
    pl_va = B + 0x4000
    p70_va = B + 0x4200
    mgr3e00_slot = struct.unpack("<Q", main_img[0x042D3E00 - MAIN_BASE:0x042D3E08 - MAIN_BASE])[0]
    mem_t32a = {
        0x045CCA70: u8(0), 0x045CC9F8: u32(0x11223344), mgr3e00_slot: u64(0),
        pl_va + 0x70: u64(p70_va), pl_va + 0x90: u64(0), p70_va + 0x280: u32(3),
    }
    run_xtu(0x01DA97A0, lib.xtu_call_01da97a0, {0: pl_va}, mem_t32a, {},
            [(0x045CCA70, 8), (0x045CC9F8, 4)], {0x01DD7040},
            "xtu_t32_01da97a0_to_t41_01dd7040")

    # 4. Cross-TU t32 (0x017d2ac0) -> direct strong t41 (0x0101c6a0)
    V_R_T32 = STUB_BASE + 0x420
    r1_g = struct.unpack("<Q", main_img[0x042D1D70 - MAIN_BASE:0x042D1D78 - MAIN_BASE])[0]
    r1_d = struct.unpack("<Q", main_img[0x042D1D78 - MAIN_BASE:0x042D1D80 - MAIN_BASE])[0]
    r2_g = struct.unpack("<Q", main_img[0x042D1DD8 - MAIN_BASE:0x042D1DE0 - MAIN_BASE])[0]
    r2_d = struct.unpack("<Q", main_img[0x042D1DE0 - MAIN_BASE:0x042D1DE8 - MAIN_BASE])[0]
    hmc_va = B + 0x5000
    act48  = B + 0x5100
    p68_48 = B + 0x5200
    obj1   = B + 0x5600
    obj2   = B + 0x5A00
    ovt    = B + 0x5E00
    for cam_yaw, body_yaw in [(0x10000000, 0x12000000), (0x10000000, 0x90000000)]:
        def _fef0(ctx, a):
            ci = sum(1 for e in ctx.log if e[0] == "fef0")
            o = obj1 if ci == 0 else obj2
            ctx.log.append(("fef0", o))
            ctx.wr(ctx.get_x(0), u64(o) + u8(1) + u8(0) + u8(1))
        def _c780(ctx, a, cy=cam_yaw):
            ctx.log.append(("c780",))
            ctx.wr(ctx.get_x(8), u32(cy))
        def _7080(ctx, a):
            ctx.log.append(("7080", ctx.get_x(0), ctx.rd(ctx.get_x(1), 16), ctx.get_x(2) & 0xFFFFFFFF))
        mem_t32b = {
            r1_g: u8(1), r1_d: u64(0x1111), r2_g: u8(1), r2_d: u64(0x2222),
            hmc_va + 0x48: u64(act48), act48 + 0x68: u64(p68_48), act48 + 0x230: u32(9),
            p68_48 + 0x2B4: u32(body_yaw),
            obj1: u64(ovt), obj1 + 0x274: u32(5), obj2: u64(ovt), ovt + 0x20: u64(V_R_T32),
        }
        stubs_t32b = {
            0x0103FEF0: _fef0,
            V_R_T32: lambda ctx, a: (ctx.log.append(("rtti", ctx.get_x(0))), ctx.set_x(0, 1)),
            0x0101C780: _c780,
            0x01047080: _7080,
        }
        run_xtu(0x017D2AC0, lib.xtu_call_017d2ac0, {0: hmc_va}, mem_t32b, stubs_t32b,
                [], {0x0101C6A0}, f"xtu_t32_017d2ac0_to_t41_0101c6a0_{body_yaw:#x}")

    print("  Cross-TU direct wiring + register(): ALL 5 checks PASSED (0 guest_call fallbacks)!")


def main():
    nso_path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    if not nso_path.exists():
        print(f"ERROR: main NSO not found at {nso_path}")
        sys.exit(1)

    rng = random.Random(0xAC412026)
    with tempfile.TemporaryDirectory(prefix="test_t41_") as td:
        tmp_dir = Path(td)
        lib = compile_host_lib(tmp_dir)
        cnt = lib.test_t41_count()
        table_pcs = {lib.test_t41_pc(i) for i in range(cnt)}
        assert cnt == 39 and len(table_pcs) == 39, f"Expected 39 unique PCs, got cnt={cnt} unique={len(table_pcs)}"

        h = Harness(nso_path, lib)
        test_priority_4(h, rng)
        test_priority_1(h, rng)
        test_priority_2(h, rng)
        test_priority_3(h, rng)

        missing = table_pcs - h.tested_pcs
        assert not missing, f"Untested table PCs: {[hex(p) for p in sorted(missing)]}"
        assert h.tested_pcs == table_pcs, "Tested PC set mismatch"

        test_cross_tu_wiring(nso_path, tmp_dir, table_pcs)

        print(f"\nPASS: ALL {h.passed} Unicorn vs C 0-ULP checks across all {len(table_pcs)}/39 PCs + Cross-TU direct wiring!")


if __name__ == "__main__":
    main()
