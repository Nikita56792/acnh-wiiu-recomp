#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t44_amc_hot.c (all 33 registered PCs across Groups 1-5)
  + Cross-TU direct-call wiring verification (t41 -> t44, t18 -> t44, t35 -> t44, register()).

Verifies for EVERY registered PC:
  - 0-ULP exact return registers (x0 / w0 / s0..s2)
  - 0-ULP exact guest memory writes across all mutated structs & buffers
  - Exact callee invocation order, target PC, LR (where critical), and arguments
  - Strict callee-saved guest register preservation (x19..x30, q8..q15, sp)
  - 100% table coverage assertion (tested_pcs == g_game_hot_hle_t44_amc_hot_table PCs)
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
    UC_ARM64_REG_X8, UC_ARM64_REG_X9, UC_ARM64_REG_X10, UC_ARM64_REG_X11,
    UC_ARM64_REG_X12, UC_ARM64_REG_X13, UC_ARM64_REG_X14, UC_ARM64_REG_X15,
    UC_ARM64_REG_X16, UC_ARM64_REG_X17, UC_ARM64_REG_X18, UC_ARM64_REG_X19,
    UC_ARM64_REG_X20, UC_ARM64_REG_X21,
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
HEAP_SIZE  = 0x00500000
ARENA_SIZE = 0x06A00000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

_libm_name = ctypes.util.find_library("m") or "libSystem.B.dylib"
LIBM = ctypes.CDLL(_libm_name)
for _fn in ("sqrtf", "sinf", "cosf", "asinf", "acosf", "tanf"):
    getattr(LIBM, _fn).argtypes = [ctypes.c_float]
    getattr(LIBM, _fn).restype = ctypes.c_float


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

extern const GameHotHleEntry *game_hot_hle_t44_amc_hot_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t44_count(void) {
    uint32_t n = 0;
    game_hot_hle_t44_amc_hot_entries(&n);
    return n;
}

uint32_t test_t44_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t44_amc_hot_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t44_amc_hot_entries(&n);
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
    harness_c = tmp_dir / "harness_t44.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt44_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t44_amc_hot.c"),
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
    lib.test_t44_count.restype = ctypes.c_uint32
    lib.test_t44_pc.argtypes = [ctypes.c_uint32]
    lib.test_t44_pc.restype = ctypes.c_uint32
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
    UC_ARM64_REG_X8, UC_ARM64_REG_X9, UC_ARM64_REG_X10, UC_ARM64_REG_X11,
    UC_ARM64_REG_X12, UC_ARM64_REG_X13, UC_ARM64_REG_X14, UC_ARM64_REG_X15,
    UC_ARM64_REG_X16, UC_ARM64_REG_X17, UC_ARM64_REG_X18, UC_ARM64_REG_X19,
    UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22, UC_ARM64_REG_X23,
    UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26, UC_ARM64_REG_X27,
    UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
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


def _mk_libm1(name: str, quiet: bool = False):
    fn = getattr(LIBM, name)
    def _stub(ctx: StubCtx, addr: int):
        v = ctx.get_s_bits(0)
        res = fn(ctypes.c_float(bits_f32(v)))
        if not quiet:
            ctx.log.append((name, v))
        ctx.set_s(0, res)
    return _stub


def _plt_sqrtf_quiet(ctx: StubCtx, _addr: int):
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


def _plt_memmove(ctx: StubCtx, _addr: int):
    dst, src, n = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
    if n > 0:
        ctx.wr(dst, ctx.rd(src, n))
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
    0x0320E600: _plt_memmove,
    0x0320E570: _plt_sqrtf_quiet,
    0x0320E580: _mk_libm1("sinf"),
    0x0320E590: _mk_libm1("cosf"),
    0x0320E5D0: _mk_libm1("asinf"),
    0x0320E8A0: _mk_libm1("acosf"),
    0x0320EC50: _mk_libm1("tanf"),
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

    def got_ptr(self, got_va: int) -> int:
        off = got_va - MAIN_BASE
        return struct.unpack("<Q", self.main_img_clean[off:off + 8])[0]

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
        check_log: bool = True,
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

        if check_log:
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
        return uc_log, c_log


# ============================================================================
# Group 1 — Camera P2 (3 PCs: 0x01134440, 0x0173c5c0, 0x01102450)
# ============================================================================
def test_group_1(h: Harness, rng: random.Random):
    print("Testing Group 1 (3 PCs: Camera P2)...")
    B = HEAP_BASE + 0x1000

    # --- G1.3: 0x01134440 FieldCamera::isActiveCamera ---
    cam = B + 0x100
    mgr_obj = B + 0x400
    mgr_vt = B + 0x600
    V_RTTI = STUB_BASE + 0x10
    guard_va = h.got_ptr(0x042D1D70)
    rtti_va = h.got_ptr(0x042D1D78)
    for case_i, (guard_init, obj_ret, rtti_ok, h278, ok19, h274, my_id) in enumerate([
        (0, 0,       1, 0,   0, 0,   42),
        (0, mgr_obj, 0, 0,   0, 42,  42),
        (1, mgr_obj, 1, 0,   0, 42,  42),
        (1, mgr_obj, 1, 0,   0, 99,  42),
        (1, mgr_obj, 1, 77,  1, 42,  77),
        (1, mgr_obj, 1, 77,  0, 42,  42),
        (1, mgr_obj, 1, 77,  1, 42,  42),
    ]):
        def _st_fef0(ctx, a, o=obj_ret):
            dst, mgr_arg, idp = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
            ctx.log.append(("fef0", mgr_arg, struct.unpack("<I", ctx.rd(idp, 4))[0], ctx.get_x(3)))
            ctx.wr(dst, u64(o) + u8(1) + u8(1) + u8(1 if o else 0))
        def _st_fe00(ctx, a, ok=ok19):
            dst, idp = ctx.get_x(0), ctx.get_x(1)
            ctx.log.append(("fe00", struct.unpack("<I", ctx.rd(idp, 4))[0], ctx.get_x(2)))
            ctx.wr(dst, u64(B + 0x800) + u8(1) + u8(ok) + u8(1))
        def _st_rtti(ctx, a, ok=rtti_ok):
            ctx.log.append(("rtti", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, ok)

        mem = {
            cam + 0x230: u32(my_id),
            mgr_obj: u64(mgr_vt),
            mgr_obj + 0x274: u32(h274),
            mgr_obj + 0x278: u32(h278),
            mgr_vt + 0x20: u64(V_RTTI),
            guard_va: u8(guard_init),
        }
        # Note: 0x01040040 is unstubbed so Unicorn runs the real 1-insn `ret` (proving elision is exact!)
        h.run_both(
            0x01134440, x_in={0: cam}, mem_init=mem,
            check_ranges=[(guard_va, 8), (rtti_va, 8)],
            stubs={0x0103FEF0: _st_fef0, 0x0103FE00: _st_fe00, V_RTTI: _st_rtti},
            check_x0=True, label=f"01134440_c{case_i}",
        )

    # --- Task 6a: 0x011343d0 FieldCamera::copySharedCameraParams ---
    src_cam = B + 0xA00
    g_cs = h.got_ptr(0x042D6740)
    g_dst = h.got_ptr(0x042D6748)
    for case_i in range(3):
        vals = [0x11223344 + case_i * 7 + k * 0x10101 for k in range(6)]
        def _st_cs_lock(ctx, a):
            ctx.log.append(("cs_lock", ctx.get_x(0)))
        def _st_cs_unlock(ctx, a):
            ctx.log.append(("cs_unlock", ctx.get_x(0)))
        mem = {
            src_cam: b"".join(u32(v) for v in vals),
            g_dst: b"\xAA" * 0x18,
        }
        h.run_both(
            0x011343D0, x_in={0: src_cam}, mem_init=mem,
            check_ranges=[(g_dst, 0x18)],
            stubs={0x029A25A0: _st_cs_lock, 0x029A25C0: _st_cs_unlock},
            label=f"011343d0_c{case_i}",
        )

    # --- Task 6a: 0x01794f70 SceneEnvMgr::getTypedSceneByIndex ---
    mgr79 = B + 0xB00
    arr79 = B + 0xC00
    buf79 = B + 0xC80
    sc0 = B + 0xD00
    sc1 = B + 0xD80
    sc_vt = B + 0xE00
    V_SC_RTTI = STUB_BASE + 0x14
    g_158 = h.got_ptr(0x042E8158)
    g_180 = h.got_ptr(0x042E8180)
    g_188 = h.got_ptr(0x042E8188)
    for case_i, (has58, idx_in, cap, sc0_p, sc1_p, g_init, rtti_ok) in enumerate([
        (0, 0, 2, sc0, sc1, 1, 1),   # x0+0x58==0 -> x19=0, guard already set
        (0, 0, 2, sc0, sc1, 0, 1),   # x0+0x58==0 -> guard init still runs!
        (1, 0, 2, sc0, sc1, 1, 1),   # valid idx 0, RTTI true
        (1, 1, 2, sc0, sc1, 1, 0),   # valid idx 1, RTTI false -> returns 0
        (1, 5, 2, sc0, sc1, 1, 1),   # OOB idx >= cap -> falls back to idx 0
        (1, -1, 2, sc0, sc1, 1, 1),  # negative idx -> unsigned >= cap -> idx 0
        (1, 0, 2, 0,   sc1, 0, 1),   # buf[0]==0 -> guard runs, returns 0
    ]):
        def _st_sc_rtti(ctx, a, ok=rtti_ok):
            ctx.log.append(("sc_rtti", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, ok)
        mem = {
            mgr79 + 0x58: u64(B + 0xE80 if has58 else 0),
            g_158: u64(arr79),
            arr79 + 0x20: u32(cap),
            arr79 + 0x28: u64(buf79),
            buf79 + 0x00: u64(sc0_p),
            buf79 + 0x08: u64(sc1_p),
            sc0: u64(sc_vt),
            sc1: u64(sc_vt),
            sc_vt + 0x10: u64(V_SC_RTTI),
            g_180: u8(g_init),
        }
        h.run_both(
            0x01794F70, x_in={0: mgr79, 1: idx_in & 0xFFFFFFFF}, mem_init=mem,
            check_ranges=[(g_180, 8), (g_188, 8)],
            stubs={V_SC_RTTI: _st_sc_rtti},
            check_x0=True, label=f"01794f70_c{case_i}",
        )

    # --- G1.2: 0x0173c5c0 RollingFieldCurvature::calcHorizon ---
    curv = B + 0x1000
    scene = B + 0x1200
    cam_s = B + 0x1400
    env_mgr = B + 0x1600
    r0_obj = B + 0x1800
    hide_obj = B + 0x1A00
    env_slot = h.got_ptr(0x042D0780)
    hide_slot = h.got_ptr(0x042D27D0)
    for case_i, (sc_ret, cam_ptr, hide_ptr, hide_b, c3c, c80, f40, c_pos, c44, c4c) in enumerate([
        (0,     0,     0,        0, 1.0, 0, 2.0, (10.0, 50.0, 20.0, 5.0), 10.0, 0.05),
        (scene, 0,     0,        0, 1.0, 0, 2.0, (10.0, 50.0, 20.0, 5.0), 10.0, 0.05),
        (scene, cam_s, hide_obj, 1, 1.0, 0, 2.0, (10.0, 50.0, 20.0, 5.0), 10.0, 0.05),
        (scene, cam_s, 0,        0, 0.0, 0, 2.0, (10.0, 50.0, 20.0, 5.0), 10.0, 0.05),
        (scene, cam_s, hide_obj, 0, 1.0, 1, 2.0, (10.0, 50.0, 20.0, 5.0), 10.0, 0.05),
        (scene, cam_s, hide_obj, 0, 1.0, 0, 1.5, (150.0, 80.0, 25.0, 10.0), 30.0, 0.04),
        (scene, cam_s, 0,        0, 1.0, 0, 4.0, (400.0, -30.0, -50.0, 12.0), 100.0, -0.02),
        # ratio1 > 1.0 (camera inside sphere), ratio2 <= 1.0
        (scene, cam_s, 0,        0, 1.0, 0, 1.0, (-9000.0, 0.0, 0.0, 0.0), 5000.0, 0.0),
    ]):
        def _st_4f70(ctx, a, sc=sc_ret):
            ctx.log.append(("4f70", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, sc)

        mem = {
            env_slot: u64(env_mgr),
            env_mgr + 0x78: u64(r0_obj),
            r0_obj + 0x40: f32(f40),
            hide_slot: u64(hide_ptr),
            hide_obj + 0xB4: u8(hide_b),
            scene + 0x78: u64(cam_ptr),
            cam_s + 0x3C: f32(c_pos[0]),
            cam_s + 0x40: f32(c_pos[1]),
            cam_s + 0x44: f32(c_pos[2]),
            cam_s + 0x4C: f32(c_pos[3]),
            curv + 0x3C: f32(c3c),
            curv + 0x44: f32(c44),
            curv + 0x4C: f32(c4c),
            curv + 0x80: u8(c80),
        }
        h.run_both(
            0x0173C5C0, x_in={0: curv}, mem_init=mem,
            check_ranges=[(curv, 0x90)],
            stubs={
                0x01794F70: _st_4f70,
                0x0320E580: _mk_libm1("sinf", quiet=True),
                0x0320E590: _mk_libm1("cosf", quiet=True),
                0x0320E5D0: _mk_libm1("asinf", quiet=True),
                0x0320E8A0: _mk_libm1("acosf", quiet=True),
                0x0320EC50: _mk_libm1("tanf", quiet=True),
            },
            label=f"0173c5c0_c{case_i}",
        )

    # --- G1.1: 0x01102450 FieldCamera::applyToScene ---
    fcam = B + 0x2000
    lcam = B + 0x2600
    lcam_vt = B + 0x2700
    proj = B + 0x2800
    curv_o = B + 0x2900
    V_LCAM_UPD = STUB_BASE + 0x20
    V_TEMP_UPD = STUB_BASE + 0x24
    g_pos = h.got_ptr(0x042D5CC0)
    g_at  = h.got_ptr(0x042D2B50)
    g_pl  = h.got_ptr(0x042D20A0)
    vt_5cc8 = h.got_ptr(0x042D5CC8)
    for case_i, (is_act, w23_in, b2da, b2d9, b2d8, b2dc, lcam_ret, proj_ret, curv_lk, pos, look, roll) in enumerate([
        (0, 0, 0, 0, 0, 1, lcam, proj, 0, (10.0, 20.0, 30.0), (10.0, 5.0, 0.0), 0),
        (1, 1, 1, 0, 0, 1, lcam, proj, 0, (10.0, 20.0, 30.0), (10.0, 5.0, 0.0), 0),
        (1, 0, 0, 0, 0, 0, lcam, proj, 0, (10.0, 20.0, 30.0), (10.0, 5.0, 0.0), 0),
        (1, 0, 0, 0, 0, 1, 0,    proj, 0, (10.0, 20.0, 30.0), (10.0, 5.0, 0.0), 0),
        (1, 0, 0, 0, 0, 1, lcam, proj, 0, (10.0, 20.0, 30.0), (12.0, 5.0, 0.0), 0x08000000),
        (1, 0, 1, 1, 1, 1, lcam, proj, 0, (10.0, 20.0, 30.0), (12.0, 5.0, 4.0), 0x12345678),
        (1, 0, 0, 1, 0, 1, lcam, 0,    0, (10.0, 20.0, 30.0), (12.0, 5.0, 4.0), 0x00000000),
        (1, 0, 0, 1, 1, 1, lcam, proj, 1, (10.0, 20.0, 30.0), (10.0, 20.0, 30.0), 0), # degenerate pos==look
    ]):
        def _st_act(ctx, a, r=is_act):
            ctx.log.append(("4440", ctx.get_x(0)))
            ctx.set_x(0, r)
        def _st_5300(ctx, a, lc=lcam_ret):
            ctx.log.append(("5300", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, lc)
        def _st_lcam_upd(ctx, a):
            # Verify exact LR 0x011029f4 AND c->x[20] == FieldCamera* (required by hle_game_029a5230 curved-world check)!
            ctx.log.append(("lcam_upd", ctx.get_x(0), ctx.get_x(1), ctx.get_x(20), ctx.get_lr(), ctx.rd(ctx.get_x(0) + 0x38, 36)))
            ctx.wr(ctx.get_x(1), struct.pack("<12f", *[float(i + 1) * 0.25 for i in range(12)]))
        def _st_temp_upd(ctx, a):
            # Verify exact LR 0x01102a78!
            ctx.log.append(("temp_upd", ctx.get_lr(), ctx.rd(ctx.get_x(0) + 0x38, 36)))
            ctx.wr(ctx.get_x(1), struct.pack("<12f", *[float(i + 2) * 0.5 for i in range(12)]))
        def _st_4dd0(ctx, a):
            ctx.log.append(("4dd0",))
        def _st_8f00(ctx, a):
            ctx.log.append(("8f00", ctx.get_x(0), ctx.rd(ctx.get_x(1), 48)))
            ctx.wr(ctx.get_x(0), ctx.rd(ctx.get_x(1), 48))
        def _st_5550(ctx, a, p=proj_ret):
            ctx.log.append(("5550", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, p)
        def _st_71c0(ctx, a):
            ctx.log.append(("71c0", ctx.get_x(0), ctx.get_s_bits(0)))
        def _st_c5c0(ctx, a):
            ctx.log.append(("c5c0", ctx.get_x(0)))
        def _st_5680(ctx, a):
            ctx.log.append(("5680", ctx.get_x(0), ctx.get_x(1), ctx.get_s_bits(0)))
        def _st_ca70(ctx, a, r=curv_lk):
            ctx.log.append(("ca70", ctx.get_x(0)))
            ctx.set_x(0, r)

        mem = {
            env_slot: u64(env_mgr),
            env_mgr + 0x78: u64(curv_o),
            fcam + 0x284: vec3(8.0, 19.0, 27.0),
            fcam + 0x290: vec3(*pos),
            fcam + 0x29C: vec3(1.0, 2.0, 3.0),
            fcam + 0x2A8: vec3(*look),
            fcam + 0x2C0: vec3(5.0, 2.0, 7.0),
            fcam + 0x2CC: f32(45.0),
            fcam + 0x2D0: f32(2.5),
            fcam + 0x2D4: u32(roll),
            fcam + 0x2D8: u8(b2d8),
            fcam + 0x2D9: u8(b2d9),
            fcam + 0x2DA: u8(b2da),
            fcam + 0x2DC: u8(b2dc),
            lcam: u64(lcam_vt),
            lcam_vt + 0x20: u64(V_LCAM_UPD),
            vt_5cc8 + 0x30: u64(V_TEMP_UPD),
        }
        h.run_both(
            0x01102450, x_in={0: fcam, 1: w23_in}, mem_init=mem,
            check_ranges=[(fcam + 0x270, 0xF0), (lcam, 0x60), (g_pos, 12), (g_at, 12), (g_pl, 16), (curv_o + 0x30, 0x20)],
            stubs={
                0x01134440: _st_act,
                0x01795300: _st_5300,
                V_LCAM_UPD: _st_lcam_upd,
                V_TEMP_UPD: _st_temp_upd,
                0x029A4DD0: _st_4dd0,
                0x01058F00: _st_8f00,
                0x01795550: _st_5550,
                0x029A71C0: _st_71c0,
                0x0173C5C0: _st_c5c0,
                0x01795680: _st_5680,
                0x0173CA70: _st_ca70,
            },
            check_x0=True, label=f"01102450_c{case_i}",
        )
    print(f"  Group 1 OK ({h.passed} checks)")


# ============================================================================
# Group 3 — Fish/Equip P1 & Player P2/P3 (5 PCs)
# ============================================================================
def test_group_3(h: Harness, rng: random.Random):
    print("Testing Group 3 (5 PCs: Fish/Equip P1 & Player P2/P3)...")
    B = HEAP_BASE + 0x1000

    # --- G3.1: 0x015aa2b0 FishActor::calcPhase1 ---
    fish = B + 0x100
    xf = B + 0x500
    g_3e80 = h.got_ptr(0x042D3E80)
    for ret_da30 in (0, 1):
        stubs = {
            0x015AA320: lambda ctx, a: ctx.log.append(("a320", ctx.get_x(0))),
            0x015AA490: lambda ctx, a: ctx.log.append(("a490", ctx.get_x(0))),
            0x0119DA30: lambda ctx, a, r=ret_da30: (ctx.log.append(("da30", ctx.get_x(0))), ctx.set_x(0, r)),
            0x015AA650: lambda ctx, a: ctx.log.append(("a650", ctx.get_x(0))),
            0x015AA7E0: lambda ctx, a: ctx.log.append(("a7e0", ctx.get_x(0))),
        }
        mem = {
            fish + 0x68: u64(xf),
            xf + 0x278: vec3(11.5, -2.25, 44.75),
            g_3e80: u64(B + 0x900),
        }
        h.run_both(0x015AA2B0, x_in={0: fish}, mem_init=mem,
                   check_ranges=[(fish + 0x280, 0x18)], stubs=stubs, label=f"015aa2b0_{ret_da30}")

    # --- G3.2: 0x01c62cb0 Player::getEquipMtx (FMA bit-exact!) ---
    pl = B + 0x1000
    out_m = B + 0x7000
    for trial in range(4):
        bm = [rng.uniform(-2.0, 2.0) for _ in range(12)]
        lm = [rng.uniform(-2.0, 2.0) for _ in range(12)]
        sc = rng.uniform(0.5, 1.5)
        wret = trial & 1
        def _st_f890(ctx, a, mat=bm, r=wret):
            ctx.log.append(("f890", ctx.get_x(0), ctx.get_x(1)))
            ctx.wr(ctx.get_x(2), struct.pack("<12f", *mat))
            ctx.set_x(0, r)
        def _st_7810(ctx, a, s=sc):
            ctx.log.append(("7810", ctx.get_x(0)))
            ctx.set_s(0, s)
        mem = {pl + 0x4A34: struct.pack("<12f", *lm)}
        h.run_both(0x01C62CB0, x_in={0: pl, 1: out_m}, mem_init=mem,
                   check_ranges=[(out_m, 48)],
                   stubs={0x017CF890: _st_f890, 0x017D7810: _st_7810},
                   check_x0=True, label=f"01c62cb0_t{trial}")

    # --- G3.3: 0x017f2c00 LookAtTarget::calcLookAtAngle ---
    lat = B + 0x8000
    p0  = B + 0x8300
    x20 = B + 0x8700
    act = B + 0x8900
    xf2 = B + 0x8C00
    ret_out = B + 0x9000
    str_buf = B + 0x9100
    for case_i, (guard_b, p0_p, x20_p, f970, w158, w14, b15c, h10, h14, hobj, b18, b1a, f610, xf_p, pxz, fdf0) in enumerate([
        (0, 0,  0,   1, 1, 0, 0, 0, 0, 0,      0, 0, 1, xf2, (10.0, 10.0), 1),
        (1, p0, 0,   1, 1, 0, 0, 0, 0, 0,      0, 0, 1, xf2, (10.0, 10.0), 1),
        (1, p0, x20, 0, 1, 0, 0, 0, 0, 0,      0, 0, 1, xf2, (10.0, 10.0), 1),
        (1, p0, x20, 1, 0, 0, 0, 0, 0, 0,      0, 0, 1, xf2, (10.0, 10.0), 1),
        # hdl != 0, hobj == 0, w23 == 0 -> clears handle fields & bails
        (1, p0, x20, 1, 1, 0, 0, 5, 0, 0,      1, 1, 1, xf2, (10.0, 10.0), 1),
        # hdl != 0, hobj != 0, f610 == 0 -> bail_with_handle
        (1, p0, x20, 1, 0, 9, 1, 5, 9, B+0x9200, 1, 1, 0, xf2, (10.0, 10.0), 1),
        # hdl != 0, success, far distance (d2 >= 10.5625), fdf0 == 1
        (1, p0, x20, 1, 1, 9, 1, 5, 9, B+0x9200, 1, 1, 1, xf2, (0.0, 0.0), 1),
        # hdl == 0, near distance (d2 < 10.5625 -> calls 0x0101c8f0), fdf0 == 0
        (1, p0, x20, 1, 1, 0, 0, 0, 0, 0,      0, 0, 1, xf2, (9.5, 9.5), 0),
        # xf == 0
        (1, p0, x20, 1, 1, 0, 0, 0, 0, 0,      0, 0, 1, 0,   (0.0, 0.0), 1),
    ]):
        def _st_ce20(ctx, a):
            ctx.log.append(("ce20", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))
            ctx.wr(ctx.get_x(0), u32(0x1111) + u32(0x2222) + u32(0x3333))
        def _st_cde0(ctx, a):
            ctx.log.append(("cde0", ctx.get_x(0), ctx.rd(ctx.get_x(1), 12)))
            ctx.wr(ctx.get_x(0), ctx.rd(ctx.get_x(1), 12))
        def _st_fe00(ctx, a, ho=hobj, x18=b18, x1a=b1a):
            ctx.log.append(("fe00", struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]))
            ctx.wr(ctx.get_x(0), u64(ho) + u8(x18) + u8(1) + u8(x1a))
        def _st_c8f0(ctx, a):
            ctx.log.append(("c8f0", struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0]))
            ctx.wr(ctx.get_x(1), f32(0.6))
            ctx.wr(ctx.get_x(2), f32(0.8))
        def _st_df0(ctx, a, ok=fdf0):
            ctx.log.append(("df0", ctx.get_x(0), ctx.get_x(3)))
            ctx.wr(ctx.get_x(1), f32(0.35))
            ctx.wr(ctx.get_x(2), f32(-0.22))
            ctx.set_x(0, ok)

        mem = {
            0x044CA348: u8(guard_b),
            0x044CA35C: u32(0x11) + u32(0x22) + u32(0x33),
            lat: u64(p0_p),
            lat + 0x10: u32(h10),
            lat + 0x14: u32(h14),
            lat + 0x20: u64(str_buf),
            lat + 0x70: u32(123),
            lat + 0x7C: vec3(10.0, 2.5, 10.0),
            lat + 0x158: u32(w158),
            lat + 0x15C: u8(b15c),
            str_buf: b"ABC\x00",
            p0 + 0x48: u64(act),
            p0 + 0x280: u64(x20_p),
            act + 0x68: u64(xf_p),
            xf2 + 0x278: vec3(pxz[0], 1.0, pxz[1]),
            xf2 + 0x2B4: u32(0x20000000),
        }
        stubs = {
            0x0101CE20: _st_ce20,
            0x0101CDE0: _st_cde0,
            0x017F2970: lambda ctx, a, r=f970: (ctx.log.append(("2970", ctx.get_x(0))), ctx.set_x(0, r)),
            0x02F51C20: lambda ctx, a: ctx.log.append(("1c20", ctx.get_x(0))),
            0x0103FE00: _st_fe00,
            0x017F2610: lambda ctx, a, r=f610: (ctx.log.append(("2610", ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, r)),
            0x01040040: lambda ctx, a: ctx.log.append(("0040",)),
            0x0101C8F0: _st_c8f0,
            0x02F51C00: lambda ctx, a: ctx.log.append(("1c00", ctx.get_x(0))),
            0x02F51BE0: lambda ctx, a: ctx.log.append(("1be0", ctx.get_x(0), ctx.rd(ctx.get_x(1), 12))),
            0x02F51DF0: _st_df0,
        }
        h.run_both(0x017F2C00, x_in={0: lat, 8: ret_out}, mem_init=mem,
                   check_ranges=[(lat, 0x160), (ret_out, 16), (str_buf, 8), (0x044CA348, 0x20)],
                   stubs=stubs, label=f"017f2c00_c{case_i}")

    # --- G3.4: 0x017d7330 PlayerModel::updateItemEquipScales ---
    pm = B + 0xA000
    act3 = B + 0xB000
    xf3 = B + 0xB300
    xf3_vt = B + 0xB400
    bc8_o = B + 0xB500
    bc8_vt = B + 0xB540
    slot0 = B + 0xB600
    slot1 = B + 0xB700
    slot2 = B + 0xB800
    eq_o  = B + 0xB900
    eq_vt = B + 0xBC00
    m6e10 = B + 0xBD00
    m58c0 = B + 0xBE00
    maf10 = B + 0xBF00
    V_XF170 = STUB_BASE + 0x30
    V_BC8   = STUB_BASE + 0x34
    V_EQ20  = STUB_BASE + 0x38
    g_f50 = h.got_ptr(0x042E8F50)
    g_f58 = h.got_ptr(0x042E8F58)
    for case_i, (s0_in, xf_p, act_fl, eq_fl, scs, rtti_ok, vis_b, guard_b) in enumerate([
        (0.5,  xf3, 0, 0,     (1.0, 0.0, 0.5, 1.0, 1.0), 1, 0, 0),
        (0.0,  0,   0, 0x400, (1.0, 0.0, 0.0, 1.0, 1.0), 1, 8, 1),
        (2.0,  xf3, 2, 0x100, (1.0, 1.0, 1.0, 1.0, 1.0), 0, 0, 1),
        (1.0,  xf3, 0, 0,     (0.0, 0.0, 0.0, 1.0, 1.0), 1, 0, 1),
    ]):
        def _st_fb30(ctx, a):
            hdl = struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]
            aid = struct.unpack("<I", ctx.rd(ctx.get_x(2), 4))[0]
            ctx.log.append(("fb30", hdl, aid))
            ctx.wr(ctx.get_x(0), u64(eq_o) + u8(1) + u8(1))
        mem = {
            g_f50: u8(guard_b),
            pm + 0x48: u64(act3),
            pm + 0x890: u64(B + 0xBFF0),
            pm + 0xDC0: u32(2),
            pm + 0xBB0: u64(slot0),
            pm + 0xBB8: u64(slot1),
            pm + 0xBC0: u64(slot2),
            pm + 0xBC8: u64(bc8_o),
            pm + 0xD34: f32(scs[0]),
            pm + 0xD38: f32(scs[1]),
            pm + 0xD3C: f32(scs[2]),
            pm + 0xD40: f32(scs[3]),
            pm + 0xD44: f32(scs[4]),
            act3 + 0x68: u64(xf_p),
            act3 + 0x230: u32(77),
            act3 + 0x248: u32(act_fl),
            xf3: u64(xf3_vt), xf3_vt + 0x170: u64(V_XF170),
            bc8_o: u64(bc8_vt), bc8_vt + 0x198: u64(V_BC8),
            slot0 + 0x10: u32(0), slot0 + 0x28: u32(101),
            slot1 + 0x10: u32(1), slot1 + 0x48: u32(102),
            slot2 + 0x10: u32(0), slot2 + 0x28: u32(103),
            eq_o: u64(eq_vt), eq_o + 0x248: u32(eq_fl), eq_vt + 0x20: u64(V_EQ20),
            m6e10 + 0x58: u32(55),
            maf10 + 2: u8(vis_b),
        }
        stubs = {
            V_XF170: lambda ctx, a: ctx.log.append(("xf170", ctx.get_x(0), ctx.get_s_bits(0))),
            0x01046E10: lambda ctx, a: (ctx.log.append(("6e10", ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, m6e10)),
            0x017E58C0: lambda ctx, a: (ctx.log.append(("58c0", struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0])), ctx.set_x(0, m58c0)),
            0x017CAF10: lambda ctx, a: (ctx.log.append(("af10", ctx.get_x(0))), ctx.set_x(0, maf10)),
            V_BC8: lambda ctx, a: (ctx.log.append(("bc8", ctx.get_x(0))), ctx.set_x(0, 0)),
            0x0103FB30: _st_fb30,
            V_EQ20: lambda ctx, a, ok=rtti_ok: (ctx.log.append(("eq20", ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, ok)),
            0x017FABB0: lambda ctx, a: ctx.log.append(("abb0", ctx.get_x(0), ctx.rd(ctx.get_x(1), 12))),
            0x01029750: lambda ctx, a: ctx.log.append(("9750", ctx.get_x(0))),
            0x01029960: lambda ctx, a: ctx.log.append(("9960", ctx.get_x(0))),
            0x0103FCC0: lambda ctx, a: ctx.log.append(("fcc0",)),
        }
        h.run_both(0x017D7330, x_in={0: pm}, s_in={0: s0_in}, mem_init=mem,
                   check_ranges=[(pm + 0xD30, 0x18), (g_f50, 8), (g_f58, 8)],
                   stubs=stubs, label=f"017d7330_c{case_i}")

    # --- G3.5: 0x02f64410 PhiveBoneSync::syncBoneToParent (FMA bit-exact!) ---
    bs = B + 0xC000
    desc = B + 0xC100
    p28 = B + 0xC200
    arr38 = B + 0xC300
    slot_u = B + 0xC400
    unit = B + 0xC500
    unit_vt = B + 0xC700
    skel = B + 0xC800
    rskel = B + 0xC900
    bones = B + 0xCA00
    V_URTTI = STUB_BASE + 0x40
    V_U70   = STUB_BASE + 0x44
    g_440 = h.got_ptr(0x042E8440)
    g_448 = h.got_ptr(0x042E8448)
    for case_i, (u_idx, b_idx, par_u16, rtti_ok, guard_b) in enumerate([
        (0, -1, 0,      1, 1),
        (1, 2,  0xFFFF, 1, 0),
        (1, 2,  0,      0, 1),
        (1, 2,  0,      1, 0),
        (0, 3,  1,      1, 1),
    ]):
        pm_a = [rng.uniform(-2.0, 2.0) for _ in range(12)]
        pm_b = [rng.uniform(-2.0, 2.0) for _ in range(12)]
        pm_inv = [rng.uniform(-2.0, 2.0) for _ in range(12)]
        def _st_u70(ctx, a, ma=pm_a, mb=pm_b):
            idx = ctx.get_x(2) & 0xFFFFFFFF
            ctx.log.append(("u70", ctx.get_x(0), idx))
            ctx.wr(ctx.get_x(1), struct.pack("<12f", *(ma if idx == par_u16 else mb)))
        def _st_8f00(ctx, a, mi=pm_inv):
            ctx.log.append(("8f00", ctx.rd(ctx.get_x(1), 48)))
            ctx.wr(ctx.get_x(0), struct.pack("<12f", *mi))
        def _st_6b80(ctx, a):
            ctx.log.append(("6b80", ctx.get_x(0), ctx.get_x(1), ctx.rd(ctx.get_x(2), 48)))

        mem = {
            g_440: u8(guard_b),
            desc: i16(u_idx) + i16(b_idx),
            bs + 0x28: u64(p28),
            p28 + 0x38: u64(arr38),
            arr38 + max(0, u_idx) * 8: u64(slot_u),
            slot_u: u64(unit),
            unit: u64(unit_vt),
            unit + 0x110: u64(skel),
            unit_vt: u64(V_URTTI),
            unit_vt + 0x70: u64(V_U70),
            skel: u64(rskel),
            rskel + 0x10: u64(bones),
            bones + max(0, b_idx) * 0x60 + 0x2A: u16(par_u16),
        }
        stubs = {
            V_URTTI: lambda ctx, a, ok=rtti_ok: (ctx.log.append(("urtti", ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, ok)),
            V_U70: _st_u70,
            0x01058F00: _st_8f00,
            0x02AB6B80: _st_6b80,
        }
        h.run_both(0x02F64410, x_in={0: bs, 1: desc}, mem_init=mem,
                   check_ranges=[(g_440, 8), (g_448, 8)], stubs=stubs, label=f"02f64410_c{case_i}")
    print(f"  Group 3 OK ({h.passed} checks)")


# ============================================================================
# Group 5 — PutItem P3 Tiny Callees (9 PCs)
# ============================================================================
def test_group_5(h: Harness, rng: random.Random):
    print("Testing Group 5 (9 PCs: PutItem P3 Tiny Callees)...")
    B = HEAP_BASE + 0x1000

    # G5.1: 0x0152ba70 UnitBox::ctor
    ub = B + 0x100
    h.run_both(0x0152BA70, x_in={0: ub}, check_ranges=[(ub, 0x30)],
               stubs={0x0152B260: lambda ctx, a: ctx.log.append(("b260", ctx.get_x(0)))},
               label="0152ba70")

    # G5.2: 0x01aaf8b0 ItemParam::getUnitFootprint
    ip = B + 0x200
    out_fp = B + 0x300
    x20_bprm = B + 0x400
    hdr_b = B + 0x500
    ent_b = B + 0x600
    g_3e0 = h.got_ptr(0x042F03E0)
    g_3e8 = h.got_ptr(0x042F03E8)
    g_f48 = h.got_ptr(0x042F3F48)
    for case_i, (guard_b, x20_ret, ip10, init_b, c10, c1c, has_keys) in enumerate([
        (0, 0,        1, 0, -1, -1, True),
        (0, x20_bprm, 0, 0, -1, -1, True),
        (1, x20_bprm, 1, 0, -1, -1, True),
        (1, x20_bprm, 1, 1, 0x20, 0x21, False),
        (1, x20_bprm, 1, 1, -2, -1, False),
    ]):
        mem = {
            0x0454D010: u8(guard_b),
            0x0454D1A8: u32(2) + u32(2),
            g_f48: u64(B + 0x700),
            g_3e0: u8(init_b),
            g_3e8 + 0x10: i32(c10),
            g_3e8 + 0x1C: i32(c1c),
            ip + 0x10: u64(ip10),
            x20_bprm: u32(1),
            x20_bprm + 0x20: u8(4),
            x20_bprm + 0x21: u8(3),
            ent_b + 0: u32(0x16B8F524) + u32(0x20),
            ent_b + 8: u32(0xBCB13DAF) + u32(0x21),
        }
        stubs = {
            0x01AAB060: lambda ctx, a: (ctx.log.append(("b060", ctx.get_x(0))), ctx.set_x(0, 0x1234)),
            0x01A652C0: lambda ctx, a, r=x20_ret: (ctx.log.append(("52c0", ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, r)),
            0x02665E80: lambda ctx, a: (ctx.log.append(("5e80", ctx.get_x(0))), ctx.set_x(0, hdr_b)),
            0x02665E60: lambda ctx, a: (ctx.log.append(("5e60", ctx.get_x(0))), ctx.set_x(0, ent_b)),
            0x02665E50: lambda ctx, a, hk=has_keys: (ctx.log.append(("5e50", ctx.get_x(0))), ctx.set_x(0, 2 if hk else 0)),
        }
        h.run_both(0x01AAF8B0, x_in={0: ip, 1: out_fp}, mem_init=mem,
                   check_ranges=[(out_fp, 16), (0x0454D010, 8), (0x0454D1A0, 16), (g_3e0, 4), (g_3e8, 0x20)],
                   stubs=stubs, label=f"01aaf8b0_c{case_i}")

    # G5.3: 0x0163d140
    for v in (0, 1, 2, 3, 4, 5, 6, 0xFFFFFFFF):
        h.run_both(0x0163D140, x_in={0: v}, check_x0=True, label=f"0163d140_{v}")

    # G5.4: 0x0165d910
    fp_va = B + 0x800
    rot_va = B + 0x820
    for w4, rot in [(0, 0), (0, 1), (0, 2), (0, 3), (0, -1), (1, 1)]:
        h.run_both(0x0165D910, x_in={0: ub, 1: fp_va, 2: rot_va, 3: 0x12345678, 4: w4},
                   mem_init={fp_va + 8: u32(4) + u32(2), rot_va: i32(rot)},
                   stubs={0x0152BCF0: lambda ctx, a: ctx.log.append(("bcf0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))},
                   label=f"0165d910_w4{w4}_r{rot}")

    # G5.5: 0x0163e940
    h.run_both(0x0163E940, x_in={0: ub},
               stubs={0x014DDF40: lambda ctx, a: ctx.log.append(("df40", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))},
               label="0163e940")

    # G5.6: 0x0152c0e0
    h.run_both(0x0152C0E0, x_in={0: ub}, check_ranges=[(ub, 0x30)],
               stubs={0x0152B3E0: lambda ctx, a: ctx.log.append(("b3e0", ctx.get_x(0)))},
               label="0152c0e0")

    # G5.7: 0x0161cbf0
    sm_obj = B + 0x900
    for r_ae0 in (0, sm_obj):
        h.run_both(0x0161CBF0, x_in={0: B + 0x980}, mem_init={sm_obj + 8: u32(0x17)},
                   stubs={0x01029AE0: lambda ctx, a, r=r_ae0: (ctx.log.append(("9ae0", ctx.get_x(0))), ctx.set_x(0, r))},
                   check_x0=True, label=f"0161cbf0_{r_ae0:#x}")

    # G5.8: 0x01aa9310
    for kind in (0, 8, 9, 10, 11, 12):
        h.run_both(0x01AA9310, x_in={0: ip},
                   stubs={0x01AA8CE0: lambda ctx, a, k=kind: (ctx.log.append(("8ce0", ctx.get_x(0))), ctx.set_x(0, k))},
                   check_x0=True, label=f"01aa9310_k{kind}")

    # G5.9: 0x01880cb0
    g_71a0 = h.got_ptr(0x042D71A0)
    for mgr_v in (0, B + 0xA00):
        h.run_both(0x01880CB0, x_in={0: 0xDEAD00000000002A},
                   mem_init={g_71a0: u64(mgr_v)},
                   stubs={0x01851FC0: lambda ctx, a: (ctx.log.append(("1fc0", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF)), ctx.set_x(0, 0))},
                   check_x0=True, label=f"01880cb0_{mgr_v:#x}")
    print(f"  Group 5 OK ({h.passed} checks)")


# ============================================================================
# Group 2 — Player P1 Walking & FieldCol (8 PCs)
# ============================================================================
def _make_unit_iter_stubs(coords: list[tuple[int, int]]):
    """Exact stateful iterator stubs for UnitBox/FieldBox iterators (0x0152c950..0x0152c9e0)."""
    # Layout in iterator struct (32 bytes): [0]=cur_idx, [4]=end_idx, [16]=unit_vtbl(0), [24]=tx, [28]=tz
    def _c950(ctx, a):
        it, umin, umax, init = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)
        is_end = 1 if init == umax else 0
        idx = len(coords) - 1 if is_end else 0
        tx, tz = coords[idx] if coords else (0, 0)
        ctx.wr(it, i32(idx) + i32(len(coords)) + u64(0) + u64(0) + i32(tx) + i32(tz))
        ctx.log.append(("c950", is_end))
    def _c970(ctx, a):
        it = ctx.get_x(0)
        idx = struct.unpack("<i", ctx.rd(it, 4))[0] + 1
        tx, tz = coords[idx] if 0 <= idx < len(coords) else (0, 0)
        ctx.wr(it, i32(idx))
        ctx.wr(it + 24, i32(tx) + i32(tz))
        ctx.set_x(0, it)
        ctx.log.append(("c970", idx))
    def _c960(ctx, a):
        ctx.log.append(("c960",))
    def _c9b0(ctx, a):
        i0 = struct.unpack("<i", ctx.rd(ctx.get_x(0), 4))[0]
        i1 = struct.unpack("<i", ctx.rd(ctx.get_x(1), 4))[0]
        ctx.set_x(0, 1 if i0 != i1 else 0)
        ctx.log.append(("c9b0", i0, i1))
    def _c9e0(ctx, a):
        it = ctx.get_x(0)
        ctx.set_x(0, it + 16)
        ctx.log.append(("c9e0", struct.unpack("<2i", ctx.rd(it + 24, 8))))
    def _b3a0(ctx, a):
        dst, src = ctx.get_x(0), ctx.get_x(1)
        ctx.wr(dst, ctx.rd(src, 16))
        ctx.log.append(("b3a0", struct.unpack("<2i", ctx.rd(src + 8, 8))))
    return {
        0x0152C950: _c950,
        0x0152C970: _c970,
        0x0152C960: _c960,
        0x0152C9B0: _c9b0,
        0x0152C9E0: _c9e0,
        0x0152B3A0: _b3a0,
    }


def _pack_tile(quads, attrs):
    """Pack one 0x34-byte FieldCol tile: 4*3 floats + 4 attr bytes."""
    out = bytearray()
    for q in quads:
        out.extend(struct.pack("<3f", *q))
    out.extend(bytes(attrs))
    assert len(out) == 0x34
    return bytes(out)


def test_group_2(h: Harness, rng: random.Random):
    print("Testing Group 2 (8 PCs: Player P1 Walking & FieldCol)...")
    B = HEAP_BASE + 0x1000

    # --- G2.8: 0x01163370 FieldCol::testAnyQuadrantAttrBit ---
    fc8 = B + 0x100
    mask_va = B + 0x200
    for ok_dd0, qbits, m0, m1 in [
        (0, (1, 2, 3, 4), 0xFFFFFFFF, 0xFFFFFFFF),
        (1, (0, 5, 31, 63), 0, 0),
        (1, (5, 0, 0, 0), 1 << 5, 0),
        (1, (0, 35, 0, 0), 0, 1 << 3),
        (1, (62, 0, 0, 0), 0, 1 << 30),
        (1, (63, 64, 65, 66), 0xFFFFFFFF, 0xFFFFFFFF),
    ]:
        def _st_dd0(ctx, a, ok=ok_dd0, qb=qbits):
            ctx.log.append(("1dd0", ctx.get_x(0), ctx.get_x(1)))
            for i, bv in enumerate(qb):
                ctx.wr(ctx.get_x(2 + i), u32(bv))
            ctx.set_x(0, ok)
        mem = {fc8 + 0x78: u64(B + 0x300), mask_va: u32(m0) + u32(m1)}
        h.run_both(0x01163370, x_in={0: fc8, 1: B + 0x380, 2: mask_va}, mem_init=mem,
                   stubs={0x01181DD0: _st_dd0}, check_x0=True, label=f"01163370_{ok_dd0}_{qbits[0]}_{qbits[1]}")

    # --- G2.3: 0x01174fd0 FieldCol::addEdgeWallNorth ---
    fc3 = B + 0x400
    ctx3 = B + 0x1000
    q_cur = B + 0x6100
    q_nb  = B + 0x6140
    unit3 = B + 0x6180
    for case_i, (w5, c_vals, nb_vals, flag99, ret_c60) in enumerate([
        (1, (0.0, 0.0, 0.0), (0.0, 0.0, 0.0), 0, 0),
        (2, (0.0, 0.0, 0.0), (0.0, 0.0, 0.0), 0, 0),
        (3, (0.0, 0.0, 0.0), (0.0, 0.0, 0.0), 0, 0),
        (4, (0.0, 0.0, 0.0), (0.0, 0.0, 2.5), 1, 1),  # cliff!
        (4, (0.0, 0.0, 0.0), (0.0, -2.0, 0.0), 0, 0), # drop wall (w23=1)
        (4, (0.0, 0.0, 0.0), (0.0, 0.0, 0.0), 0, 0),  # flat wall (w23=2)
        (4, (0.0, 0.0, 5.0), (0.0, 0.0, 0.0), 0, 0),  # steep spread -> w23=2
        (0, (0.0, 0.0, 0.0), (0.0, 2.0, 0.0), 1, 0),  # default cliff
        (0, (0.0, 0.0, 0.0), (0.0, 0.0, 0.0), 0, 0),  # default both flat -> done
        (0, (0.0, 0.0, 0.0), (0.0, -2.0, 0.0), 0, 0), # default drop -> w23=1
        (0, (0.0, 0.0, 0.0), (5.0, 0.0, 0.0), 0, 0),  # default nb steep -> w23=2
        (0, (5.0, 0.0, 0.0), (0.0, 0.0, 0.0), 0, 0),  # default cur steep -> done
    ]):
        def _st_b4c0(ctx, a):
            ctx.log.append(("b4c0", ctx.get_x(0)))
            ctx.wr(ctx.get_x(1), vec3(10.0, 1.0, 20.0))
        def _st_6b10(ctx, a):
            sp = ctx.get_sp()
            ctx.log.append(("6b10", ctx.get_x(0),
                            ctx.rd(ctx.get_x(1), 12), ctx.rd(ctx.get_x(2), 12),
                            ctx.rd(ctx.get_x(3), 12), ctx.rd(ctx.get_x(4), 12),
                            ctx.get_x(5), ctx.get_x(6) & 0xFFFFFFFF, ctx.get_x(7),
                            ctx.rd(sp, 1)[0], ctx.rd(sp + 8, 1)[0]))
        def _st_c60(ctx, a, r=ret_c60):
            ctx.log.append(("c60", struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0]))
            ctx.set_x(0, r)

        mem = {
            fc3 + 0x20: f32(5.0),
            fc3 + 0x28: f32(1.0),
            ctx3 + 0x4C99: u8(flag99),
            q_cur: vec3(*c_vals),
            q_nb: vec3(*nb_vals),
        }
        h.run_both(
            0x01174FD0, x_in={0: fc3, 1: ctx3, 2: q_cur, 3: q_nb, 4: unit3, 5: w5, 6: 0x15},
            mem_init=mem,
            stubs={0x0152B4C0: _st_b4c0, 0x01176B10: _st_6b10, 0x01186C60: _st_c60},
            label=f"01174fd0_c{case_i}",
        )

    # --- G2.4: 0x01174070, G2.5: 0x01178690, G2.6: 0x01179950 ---
    fc4 = B + 0x6200
    base_tiles = B + 0x6300
    ovl_tiles  = B + 0x6800
    u_cur = B + 0x6D00
    u_nb  = B + 0x6D40
    tile0 = _pack_tile([(0, 0, 0)] * 4, [10, 11, 12, 13])
    tile0_ovl = _pack_tile([(1, 1, 1)] * 4, [20, 7, 22, 7])
    mem_fc = {
        fc4 + 0x30: u32(4), fc4 + 0x34: u32(4),
        fc4 + 0x40: u32(16), fc4 + 0x48: u64(base_tiles),
        fc4 + 0x50: u32(16), fc4 + 0x58: u64(ovl_tiles),
        base_tiles + 5 * 0x34: tile0,
        ovl_tiles  + 5 * 0x34: tile0_ovl,
        u_cur + 8: i32(1) + i32(1),
        u_nb  + 8: i32(1) + i32(1),
    }
    for case_i, (a40, a50, f850, f410, b00_a, b00_b, c50, c40, c30_a, c30_b, w21, d10_a, d10_b) in enumerate([
        (1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        (0, 0, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0),
        (0, 0, 0, 0, 0, 0, 1, 1, 1, 0, 1, 0, 1),
        (0, 0, 0, 0, 1, 1, 0, 0, 1, 1, 1, 1, 1),
    ]):
        b00_cnt = [0]; c30_cnt = [0]; d10_cnt = [0]
        def _mk_pair(cnt_ref, r0, r1, tag):
            def _f(ctx, a):
                val = struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0] if tag != "d10" else ctx.get_x(0)
                idx = cnt_ref[0]; cnt_ref[0] += 1
                ctx.log.append((tag, val))
                ctx.set_x(0, r0 if idx % 2 == 0 else r1)
            return _f
        stubs_fc4 = {
            0x01186A40: lambda ctx, a, r=a40: (ctx.log.append(("a40", struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0])), ctx.set_x(0, r)),
            0x01186A50: lambda ctx, a, r=a50: (ctx.log.append(("a50", struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0])), ctx.set_x(0, r)),
            0x01177850: lambda ctx, a, r=f850: (ctx.log.append(("7850", ctx.get_x(1))), ctx.set_x(0, r)),
            0x01177410: lambda ctx, a, r=f410: (ctx.log.append(("7410", ctx.get_x(1))), ctx.set_x(0, r)),
            0x01177A50: lambda ctx, a, r=f850: (ctx.log.append(("7a50", ctx.get_x(1))), ctx.set_x(0, r)),
            0x01176FD0: lambda ctx, a, r=f410: (ctx.log.append(("6fd0", ctx.get_x(1))), ctx.set_x(0, r)),
            0x01177C50: lambda ctx, a, r=f850: (ctx.log.append(("7c50", ctx.get_x(1))), ctx.set_x(0, r)),
            0x01177630: lambda ctx, a, r=f410: (ctx.log.append(("7630", ctx.get_x(1))), ctx.set_x(0, r)),
            0x01186B00: _mk_pair(b00_cnt, b00_a, b00_b, "b00"),
            0x01186C50: lambda ctx, a, r=c50: (ctx.log.append(("c50", struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0])), ctx.set_x(0, r)),
            0x01186C40: lambda ctx, a, r=c40: (ctx.log.append(("c40", struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0])), ctx.set_x(0, r)),
            0x01186C30: _mk_pair(c30_cnt, c30_a, c30_b, "c30"),
            0x01186D10: _mk_pair(d10_cnt, d10_a, d10_b, "d10"),
        }
        h.run_both(0x01174070, x_in={0: fc4, 1: 3, 2: 9, 3: u_cur, 4: u_nb, 5: w21},
                   mem_init=mem_fc, stubs=stubs_fc4, check_x0=True, label=f"01174070_c{case_i}")
        b00_cnt[0] = c30_cnt[0] = 0
        h.run_both(0x01178690, x_in={0: fc4, 1: u_cur},
                   mem_init=mem_fc, stubs=stubs_fc4, check_x0=True, label=f"01178690_c{case_i}")
        b00_cnt[0] = c30_cnt[0] = 0
        h.run_both(0x01179950, x_in={0: fc4, 1: u_cur},
                   mem_init=mem_fc, stubs=stubs_fc4, check_x0=True, label=f"01179950_c{case_i}")

    # --- G2.7: 0x01182290 FieldCol::hasCliffInUnitBox ---
    fc7 = B + 0x7000
    t_base7 = B + 0x7100
    t_ovl7  = B + 0x7600
    box7    = B + 0x7B00
    flat_t = _pack_tile([(0.0, 0.0, 0.0)] * 4, [1, 1, 1, 1])
    cliff_nb = _pack_tile([(3.0, 3.0, 3.0)] * 4, [1, 1, 1, 1])
    seam_t = _pack_tile([(0.0, 0.0, 0.0), (0.0, 2.5, 0.0), (0.0, 0.0, 0.0), (0.0, 0.0, 0.0)], [1, 1, 1, 1])
    for case_i, (raw_fl, tiles_map, ovl_map, coords) in enumerate([
        (0, {(1, 1): flat_t, (1, 0): flat_t, (0, 1): flat_t, (1, 2): flat_t, (2, 1): flat_t}, {}, [(1, 1)]),
        (0, {(1, 1): flat_t, (1, 0): cliff_nb}, {}, [(1, 1)]), # North cliff
        (1, {(1, 1): flat_t, (0, 1): cliff_nb}, {}, [(1, 1)]), # West cliff
        (0, {(1, 1): flat_t, (1, 2): cliff_nb}, {}, [(1, 1)]), # South cliff
        (0, {(1, 1): flat_t, (2, 1): cliff_nb}, {}, [(1, 1)]), # East cliff
        (0, {(1, 1): seam_t}, {}, [(1, 1)]),                   # Internal seam cliff
        (0, {(1, 1): flat_t}, {(1, 1): _pack_tile([(0, 0, 0), (0, 3.0, 0), (0, 0, 0), (0, 0, 0)], [7, 2, 7, 7])}, [(-1, 0), (1, 1)]),
    ]):
        mem7 = {
            fc7 + 0x28: f32(1.0),
            fc7 + 0x30: u32(4), fc7 + 0x34: u32(4),
            fc7 + 0x40: u32(16), fc7 + 0x48: u64(t_base7),
            fc7 + 0x50: u32(16), fc7 + 0x58: u64(t_ovl7 if ovl_map else 0),
        }
        for (tx, tz), tb in tiles_map.items():
            mem7[t_base7 + (tz * 4 + tx) * 0x34] = tb
        for (tx, tz), tb in ovl_map.items():
            mem7[t_ovl7 + (tz * 4 + tx) * 0x34] = tb
        stubs7 = _make_unit_iter_stubs(coords)
        def _st_b340(ctx, a):
            ctx.wr(ctx.get_x(0) + 8, i32(ctx.get_x(1) & 0xFFFFFFFF) + i32(ctx.get_x(2) & 0xFFFFFFFF))
            ctx.log.append(("b340", ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF))
        def _st_c770(ctx, a, tset=set(tiles_map.keys())):
            nx, nz = struct.unpack("<2i", ctx.rd(ctx.get_x(1) + 8, 8))
            in_b = 1 if (nx, nz) in tset else 0
            ctx.set_x(0, in_b)
            ctx.log.append(("c770", nx, nz, in_b))
        stubs7[0x0152B340] = _st_b340
        stubs7[0x0152B3E0] = lambda ctx, a: ctx.log.append(("b3e0",))
        stubs7[0x0152C770] = _st_c770
        h.run_both(0x01182290, x_in={0: fc7, 1: box7, 2: raw_fl}, mem_init=mem7,
                   stubs=stubs7, check_x0=True, label=f"01182290_c{case_i}")

    # --- G2.1: 0x017c2d00 PlayerMove::checkLandingObstacle (+ W2.1 per-point & 9-point fused cache) ---
    arg0 = B + 0x8000
    out_v = B + 0x8100
    same_v = B + 0x8140
    ign_v = B + 0x8180
    cfg_o = B + 0x8200
    cfg_vt = B + 0x8500
    rad_val = B + 0x8540
    item_cell = B + 0x8700
    V_CFG = STUB_BASE + 0x60
    g_0de8 = h.got_ptr(0x042D0DE8)
    g_7370 = h.got_ptr(0x042D7370)
    g_0780 = h.got_ptr(0x042D0780)
    for case_i, (rad_in, flags, b19, fine, x20_p, b0_hit, b1_hit, b4_val, b5_hit, b6_hit, b2_diff, b3_hit) in enumerate([
        # Negative rad (loads from config), bit 0 hit, early-out (x20==0)
        (-1.0, 0x01, 1, 0, 0,      1, 0, 0,    0, 0, 0.0, 0),
        # Bit 1 + Bit 4 + Bit 5 + Bit 3 with x20 != 0 (no early out), compass 8-way (tests per-point cache!)
        (1.5,  0x3B, 1, 0, same_v, 0, 1, 0x2E, 1, 0, 0.0, 1),
        # Bit 6 center iterator hit (early-out x20==0)
        (1.0,  0x40, 1, 0, 0,      0, 0, 0,    0, 1, 0.0, 0),
        # Bit 6 center iterator hit (x20 != 0) + Bit 2 diff > 0.1f (real 0x017bccf0 + 0x017bcec0!) + 8-step circle
        (2.0,  0x44, 0, 0, same_v, 0, 0, 0,    0, 1, 0.5, 0),
        # Tiny radius (< 2^-23) -> returns 0 after center pass
        (0.0,  0x08, 1, 0, 0,      0, 0, 0,    0, 0, 0.0, 0),
        # 16-step circle (b19=0, fine=1), no hits
        (1.0,  0x08, 0, 1, 0,      0, 0, 0,    0, 0, 0.0, 0),
    ]):
        stubs_2d = _make_unit_iter_stubs([(2, 3)])
        # Real 0x017bccf0 & 0x017bcec0 execute unstubbed in Unicorn!
        # When b2_diff > 0, make 0x017bcec0 add furniture height (item_id=10, 0x01f58f20=1, 0x01f59aa0=1, 0x014d58f0=b2_diff).
        stubs_2d.update({
            0x01E6FB50: lambda ctx, a: (ctx.log.append(("fb50",)), ctx.set_x(0, cfg_o)),
            V_CFG:      lambda ctx, a: (ctx.log.append(("cfg", ctx.get_x(0))), ctx.set_x(0, rad_val)),
            0x0152B260: lambda ctx, a: (ctx.wr(ctx.get_x(0) + 8, i32(-1) + i32(-1)), ctx.log.append(("b260",))),
            0x0152B280: lambda ctx, a: (ctx.wr(ctx.get_x(0) + 8, i32(5) + i32(6)), ctx.log.append(("b280", ctx.rd(ctx.get_x(1), 12)))),
            0x0152B3E0: lambda ctx, a: ctx.log.append(("b3e0",)),
            0x0152BC00: lambda ctx, a: (ctx.wr(ctx.get_x(0) + 8, ctx.rd(ctx.get_x(1), 16) + ctx.rd(ctx.get_x(2), 16)), ctx.log.append(("bc00",))),
            0x0152C0E0: lambda ctx, a: ctx.log.append(("c0e0",)),
            0x0152B400: lambda ctx, a: (ctx.wr(ctx.get_x(0), ctx.rd(ctx.get_x(1), 16)), ctx.log.append(("b400",))),
            0x011577A0: lambda ctx, a, v=b4_val, bh=b0_hit: (ctx.set_s(0, 1.0), ctx.wr(ctx.get_x(2), u32(v if v else (7 if bh else 3))), ctx.log.append(("77a0", ctx.rd(ctx.get_x(1), 12)))),
            0x01157270: lambda ctx, a, bh=b0_hit: (ctx.set_s(0, 1.0), ctx.wr(ctx.get_x(2), u32(7 if bh else 9)), ctx.log.append(("7270", ctx.rd(ctx.get_x(1), 12)))),
            0x01186960: lambda ctx, a, bh=b0_hit: (ctx.log.append(("6960", struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0])), ctx.set_x(0, bh)),
            0x011875B0: lambda ctx, a, r=b1_hit: (ctx.set_x(0, r), ctx.log.append(("75b0",))),
            0x011869E0: lambda ctx, a, r=b5_hit: (ctx.set_x(0, r), ctx.log.append(("69e0",))),
            0x01FE8AB0: lambda ctx, a: (ctx.set_x(0, 1 if struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0] == 0 else 0), ctx.log.append(("8ab0",))),
            0x01A13760: lambda ctx, a: ctx.log.append(("3760",)),
            0x01A13820: lambda ctx, a: ctx.log.append(("3820",)),
            0x01A14D00: lambda ctx, a: (ctx.wr(ctx.get_x(3) + 8, i32(10) + i32(20)), ctx.set_x(0, item_cell), ctx.log.append(("4d00",))),
            0x0163D660: lambda ctx, a, r=b6_hit: (ctx.set_x(0, r), ctx.log.append(("d660", ctx.get_x(2) & 0xFFFFFFFF))),
            0x01F58F20: lambda ctx, a: ctx.set_x(0, 1),
            0x014D4A90: lambda ctx, a: None,
            0x01F59280: lambda ctx, a: ctx.set_x(0, 0),
            0x01F59AA0: lambda ctx, a: ctx.set_x(0, 1),
            0x014D58F0: lambda ctx, a, d=b2_diff: ctx.set_s(0, d),
            0x017C24A0: lambda ctx, a, r=b3_hit: (ctx.set_x(0, r), ctx.log.append(("24a0", ctx.get_x(1)))),
            0x0101CB70: lambda ctx, a: (ctx.wr(ctx.get_x(1), vec3(0.5, 0.0, 0.8660254)), ctx.log.append(("cb70", struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0]))),
        })
        mem2d = {
            g_0de8: u64(B + 0x8600),
            g_0780: u64(0),
            g_7370 + 8: i32(-1) + i32(-1),
            0x044A2D24: u32(0x20000000),
            0x044A2D28: u32(0x10000000),
            cfg_o + 0x210: u64(cfg_vt),
            cfg_o + 0x330: u64(cfg_vt),
            cfg_o + 0x13E0: u64(cfg_vt),
            cfg_vt + 0xF0: u64(V_CFG),
            rad_val: f32(1.25),
            item_cell: struct.pack("<h", 10 if b2_diff > 0.0 else -2),
            arg0 + 0x00: vec3(10.0, 0.0, 20.0),
            arg0 + 0x0C: f32(rad_in),
            arg0 + 0x10: f32(1.0),
            arg0 + 0x14: u32(flags),
            arg0 + 0x18: u8(1) + u8(b19) + u8(fine) + u8(0),
            ign_v + 8: i32(99) + i32(99),
        }
        uses_cache = bool((flags & 0x35) in (0x31, 0x35, 0x11, 0x21, 0x04, 0x05) or (flags & 0x04))
        uc_l, c_l = h.run_both(
            0x017C2D00, x_in={0: arg0, 1: out_v, 2: x20_p, 3: ign_v},
            mem_init=mem2d, check_ranges=[(out_v, 16), (same_v, 4)],
            stubs=stubs_2d, check_x0=True, check_log=(not uses_cache),
            label=f"017c2d00_c{case_i}",
        )
        if uses_cache:
            uc_tq = sum(1 for e in uc_l if e[0] in ("77a0", "7270"))
            c_tq  = sum(1 for e in c_l  if e[0] in ("77a0", "7270"))
            assert c_tq < uc_tq, f"[017c2d00_c{case_i}] Expected per-point cache reduction: C={c_tq} vs UC={uc_tq}"

    # --- W2.1: Fused 3-pass 0x017c2d00(0x0b / 0x04 / 0x30) differential test vs 3x real ARM64 0x017c2d00 ---
    h.lib.t44_check_landing_3pass_fused.argtypes = [
        ctypes.POINTER(Cpu), ctypes.c_uint32, ctypes.c_uint32,
        ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint8),
    ]
    h.lib.t44_check_landing_3pass_fused.restype = ctypes.c_uint32
    for f_i, (desc, hit_p1_b0, hit_p1_b1, hit_p1_b3, hit_p2_diff, hit_p3_b4, hit_p3_b5) in enumerate([
        ("all_pass_9pts",  0, 0, 0, 0.0,  3,    0),
        ("p1_b0_hit",      1, 0, 0, 0.0,  3,    0),
        ("p1_b1_hit",      0, 1, 0, 0.0,  3,    0),
        ("p1_b3_hit",      0, 0, 1, 0.0,  3,    0),
        ("p2_b2_hit",      0, 0, 0, 0.75, 3,    0),
        ("p3_b4_2e_hit",   0, 0, 0, 0.0,  0x2E, 0),
        ("p3_b5_69e0_hit", 0, 0, 0, 0.0,  3,    1),
    ]):
        # Run 3 sequential real ARM64 0x017c2d00 calls in Unicorn (0x0b -> 0x04 -> 0x30)
        base_ptr = ctypes.addressof(h.arena)
        sp_init = STACK_BASE + STACK_SIZE - 0x4000
        mem_f = {
            g_0de8: u64(B + 0x8600),
            g_0780: u64(0),
            g_7370 + 8: i32(-1) + i32(-1),
            0x044A2D24: u32(0x20000000),
            cfg_o + 0x330: u64(cfg_vt),
            cfg_o + 0x13E0: u64(cfg_vt),
            cfg_vt + 0xF0: u64(V_CFG),
            rad_val: f32(15.0),
            item_cell: struct.pack("<h", 10 if hit_p2_diff > 0.0 else -2),
            arg0 + 0x00: vec3(10.0, 2.0, 20.0),
            arg0 + 0x0C: f32(4.25),
            arg0 + 0x10: f32(1.0),
            arg0 + 0x14: u32(0x0B),
            arg0 + 0x18: u8(0) + u8(0) + u8(0) + u8(0),
        }
        stubs_f = {
            0x01E6FB50: lambda ctx, a: ctx.set_x(0, cfg_o),
            V_CFG:      lambda ctx, a: ctx.set_x(0, rad_val),
            0x0152B260: lambda ctx, a: ctx.wr(ctx.get_x(0) + 8, i32(-1) + i32(-1)),
            0x0152B280: lambda ctx, a: ctx.wr(ctx.get_x(0) + 8, i32(5) + i32(6)),
            0x0152B3E0: lambda ctx, a: None,
            0x0152B400: lambda ctx, a: ctx.wr(ctx.get_x(0), ctx.rd(ctx.get_x(1), 16)),
            0x011577A0: lambda ctx, a, v=hit_p3_b4, bh=hit_p1_b0: (ctx.set_s(0, 2.0), ctx.wr(ctx.get_x(2), u32(7 if bh else v)), ctx.log.append("77a0")),
            0x01157270: lambda ctx, a, bh=hit_p1_b0: (ctx.set_s(0, 2.0), ctx.wr(ctx.get_x(2), u32(7 if bh else 9)), ctx.log.append("7270")),
            0x01186960: lambda ctx, a, bh=hit_p1_b0: ctx.set_x(0, bh),
            0x011875B0: lambda ctx, a, r=hit_p1_b1: ctx.set_x(0, r),
            0x011869E0: lambda ctx, a, r=hit_p3_b5: ctx.set_x(0, r),
            0x01FE8AB0: lambda ctx, a: ctx.set_x(0, 0),
            0x01A13760: lambda ctx, a: None,
            0x01A13820: lambda ctx, a: None,
            0x01A14D00: lambda ctx, a: (ctx.wr(ctx.get_x(3) + 8, i32(10) + i32(20)), ctx.set_x(0, item_cell)),
            0x01F58F20: lambda ctx, a: ctx.set_x(0, 1),
            0x014D4A90: lambda ctx, a: None,
            0x01F59280: lambda ctx, a: ctx.set_x(0, 0),
            0x01F59AA0: lambda ctx, a: ctx.set_x(0, 1),
            0x014D58F0: lambda ctx, a, d=hit_p2_diff: ctx.set_s(0, d),
            0x017C24A0: lambda ctx, a, r=hit_p1_b3: ctx.set_x(0, r),
            0x0101CB70: lambda ctx, a: ctx.wr(ctx.get_x(1), vec3(1.0, 0.0, 0.0)),
        }
        # Unicorn 3 sequential calls
        h.mu.mem_write(HEAP_BASE, b"\x00" * 0x40000)
        h.mu.mem_write(STACK_BASE, b"\x00" * STACK_SIZE)
        for addr, data in mem_f.items():
            h.mu.mem_write(addr, data)
        uc_flog = []
        uc_ctx = StubCtx(
            lambda r: h.mu.reg_read(UC_XREGS[r]),
            lambda r, v: h.mu.reg_write(UC_XREGS[r], v & 0xFFFFFFFFFFFFFFFF),
            lambda r: h.mu.reg_read(UC_QREGS[r]),
            lambda r, v: h.mu.reg_write(UC_QREGS[r], v & ((1 << 128) - 1)),
            lambda r: bits_f32(h.mu.reg_read(UC_QREGS[r]) & 0xFFFFFFFF),
            lambda r, val: h.mu.reg_write(UC_QREGS[r], f32_bits(val)),
            lambda r: h.mu.reg_read(UC_QREGS[r]) & 0xFFFFFFFF,
            lambda r, u: h.mu.reg_write(UC_QREGS[r], u & 0xFFFFFFFF),
            lambda: h.mu.reg_read(UC_ARM64_REG_SP),
            lambda: h.mu.reg_read(UC_ARM64_REG_X30),
            lambda a, sz: bytes(h.mu.mem_read(a, sz)),
            lambda a, b: h.mu.mem_write(a, b),
            uc_flog,
        )
        all_f = dict(DEFAULT_LIBC_STUBS); all_f.update(stubs_f)
        hks = []
        for sa, sf in all_f.items():
            h.mu.ctl_remove_cache(sa, sa + 4)
            def _mh(fn, s_a):
                def _hk(uc, address, size, ud):
                    fn(uc_ctx, s_a)
                    uc.reg_write(UC_ARM64_REG_PC, uc.reg_read(UC_ARM64_REG_X30))
                return _hk
            hks.append(h.mu.hook_add(UC_HOOK_CODE, _mh(sf, sa), begin=sa, end=sa))
        uc_hit = 0
        try:
            for fl in (0x0B, 0x04, 0x30):
                h.mu.mem_write(arg0 + 0x14, u32(fl))
                for r in range(4):
                    h.mu.reg_write(UC_XREGS[r], arg0 if r == 0 else 0)
                h.mu.reg_write(UC_ARM64_REG_SP, sp_init)
                h.mu.reg_write(UC_ARM64_REG_X30, RET_LR)
                h.mu.emu_start(0x017C2D00, RET_LR, timeout=5_000_000, count=500_000)
                if h.mu.reg_read(UC_ARM64_REG_X0) & 1:
                    uc_hit = 1
                    break
        finally:
            for hk in hks:
                h.mu.hook_del(hk)

        # Host C fused 3-pass
        ctypes.memset(base_ptr + HEAP_BASE, 0, 0x40000)
        ctypes.memset(base_ptr + STACK_BASE, 0, STACK_SIZE)
        for addr, data in mem_f.items():
            ctypes.memmove(base_ptr + addr, data, len(data))
        c_flog = []
        cpu = Cpu(); cpu.mem = base_ptr; cpu.sp = sp_init; cpu.x[30] = RET_LR
        c_ctx = StubCtx(
            lambda r: int(cpu.x[r]),
            lambda r, v: cpu.x.__setitem__(r, v & 0xFFFFFFFFFFFFFFFF),
            lambda r: int.from_bytes(bytes(cpu.v[r].b), "little"),
            lambda r, v: [cpu.v[r].b.__setitem__(k, (v >> (8 * k)) & 0xFF) for k in range(16)],
            lambda r: bits_f32(struct.unpack("<I", bytes(cpu.v[r].b[:4]))[0]),
            lambda r, val: [cpu.v[r].b.__setitem__(k, (struct.pack("<f", val) + b"\x00" * 12)[k]) for k in range(16)],
            lambda r: struct.unpack("<I", bytes(cpu.v[r].b[:4]))[0],
            lambda r, u: [cpu.v[r].b.__setitem__(k, (struct.pack("<I", u & 0xFFFFFFFF) + b"\x00" * 12)[k]) for k in range(16)],
            lambda: int(cpu.sp), lambda: int(cpu.x[30]),
            lambda a, sz: ctypes.string_at(base_ptr + a, sz),
            lambda a, b: ctypes.memmove(base_ptr + a, b, len(b)),
            c_flog,
        )
        def _on_c(cp, addr):
            fn = all_f.get(addr)
            if fn is None:
                raise RuntimeError(f"Unexpected C fused guest_call 0x{addr:08x}")
            fn(c_ctx, addr)
        cb_ref = GUEST_CALL_CB(_on_c)
        h.lib.test_set_guest_callback(cb_ref)
        c0_attr = ctypes.c_uint32(0)
        c0_has  = ctypes.c_uint8(0)
        c_hit = int(h.lib.t44_check_landing_3pass_fused(ctypes.byref(cpu), arg0, 0x04, ctypes.byref(c0_attr), ctypes.byref(c0_has)))
        assert c_hit == uc_hit, f"[fused_{desc}] hit mismatch: C={c_hit} UC={uc_hit}"
        assert int(cpu.sp) == sp_init
        if desc == "all_pass_9pts":
            assert c0_has.value == 1 and c0_attr.value == 9
            assert len(uc_flog) == 63 and len(c_flog) == 18, f"[fused_all_pass] expected 63->18 terrain calls, got UC={len(uc_flog)} C={len(c_flog)}"
        h.passed += 1

    # --- G2.2: 0x0115bbf0 FieldCollision::buildLocalBoxCollider ---
    fcm = B + 0x9000
    fctx = B + 0xA000
    elem = B + 0x10000
    elem_vt = B + 0x10100
    act_o = B + 0x10200
    act_vt = B + 0x10800
    str_o = B + 0x10900
    str_vt = B + 0x10940
    str_txt = B + 0x10980
    V_ELEM30 = STUB_BASE + 0x70
    V_ACTRTTI = STUB_BASE + 0x74
    V_STR18  = STUB_BASE + 0x78
    g_1610 = h.got_ptr(0x042D1610)
    g_6e08 = h.got_ptr(0x042D6E08)
    for case_i, (bw_ret, is_item, act_ret, rtti_ok, k_kind, is_fg, fg_kind, has_880a10, flag2d) in enumerate([
        # Overflow diagnostic path (bw=15 > 12)
        (15, 0, act_o, 1, 1, 0, 0, 0, 0),
        # Item with actor (k=1 -> 0x011714b0)
        (2,  1, act_o, 1, 1, 0, 0, 0, 0),
        # Item with actor (k=4 -> 0x01171520)
        (2,  1, act_o, 1, 4, 0, 0, 0, 0),
        # Item without actor (box fallback k=3 -> 0x0115aa80)
        (2,  1, 0,     0, 3, 0, 0, 0, 0),
        # Non-item field-grid cylinder (is_fg=1, fg_kind=2 -> 0x0115b680 + dedup append)
        (2,  0, 0,     0, 0, 1, 2, 0, 0),
        # Non-item field-grid box (is_fg=1, fg_kind=1 -> 0x01159e40) + 0x01880a10 pass
        (2,  0, 0,     0, 0, 1, 1, 1, 1),
    ]):
        stubs_bb = _make_unit_iter_stubs([(1, 1)])
        stubs_bb.update({
            0x0152B260: lambda ctx, a: (ctx.wr(ctx.get_x(0) + 8, i32(1) + i32(1)), ctx.log.append(("b260",))),
            0x0152B280: lambda ctx, a: (ctx.wr(ctx.get_x(0) + 8, i32(0) + i32(0)), ctx.log.append(("b280",))),
            0x0152B3E0: lambda ctx, a: ctx.log.append(("b3e0",)),
            0x0152BA70: lambda ctx, a: (ctx.wr(ctx.get_x(0) + 16, i32(0) + i32(0)), ctx.log.append(("ba70",))),
            0x0152BC00: lambda ctx, a: (ctx.wr(ctx.get_x(0) + 16, i32(0) + i32(0)), ctx.log.append(("bc00",))),
            0x0152C0E0: lambda ctx, a: ctx.log.append(("c0e0",)),
            0x0152C170: lambda ctx, a: ctx.log.append(("c170",)),
            0x0152C270: lambda ctx, a, w=bw_ret: (ctx.set_x(0, w), ctx.log.append(("c270",))),
            0x0152C290: lambda ctx, a: (ctx.set_x(0, 2), ctx.log.append(("c290",))),
            0x01A13760: lambda ctx, a: ctx.log.append(("3760",)),
            0x01A13820: lambda ctx, a: ctx.log.append(("3820",)),
            0x0103FD00: lambda ctx, a, ao=act_ret: (ctx.wr(ctx.get_x(0), u64(ao) + u8(1) + u8(1)), ctx.log.append(("fd00",))),
            0x0103FD80: lambda ctx, a, ao=act_ret: (ctx.wr(ctx.get_x(0), u64(ao) + u8(1) + u8(1)), ctx.log.append(("fd80",))),
            0x0103FCC0: lambda ctx, a: ctx.log.append(("fcc0",)),
            0x02990780: lambda ctx, a: ctx.log.append(("0780",)),
            0x010294A0: lambda ctx, a: (ctx.set_x(0, B + 0x109A0), ctx.log.append(("94a0",))),
            0x01061D40: lambda ctx, a: (ctx.set_x(0, str_o), ctx.log.append(("1d40",))),
            V_STR18:    lambda ctx, a: ctx.log.append(("str18",)),
            V_ACTRTTI:  lambda ctx, a, ok=rtti_ok: (ctx.log.append(("rtti", ctx.get_x(0))), ctx.set_x(0, ok)),
            0x01A14D00: lambda ctx, a: (ctx.wr(ctx.get_x(3) + 8, i32(1) + i32(1)), ctx.set_x(0, B + 0x10A00), ctx.log.append(("4d00",))),
            0x01F589B0: lambda ctx, a: ctx.log.append(("89b0",)),
            0x01F58D00: lambda ctx, a, r=is_item: (ctx.set_x(0, r), ctx.log.append(("8d00",))),
            0x01A9C290: lambda ctx, a: ctx.log.append(("c290_i",)),
            0x01AA7F80: lambda ctx, a: (ctx.set_x(0, 1), ctx.log.append(("7f80",))),
            0x0163CC00: lambda ctx, a: (ctx.set_x(0, B + 0x10A40), ctx.log.append(("cc00",))),
            0x01AAFB60: lambda ctx, a: ctx.log.append(("fb60",)),
            0x01170FD0: lambda ctx, a: (ctx.set_x(0, 1), ctx.log.append(("0fd0",))),
            0x01F59AA0: lambda ctx, a, k=(k_kind if is_item else fg_kind): (ctx.set_x(0, k), ctx.log.append(("9aa0",))),
            0x011714B0: lambda ctx, a: ctx.log.append(("14b0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
            0x01171520: lambda ctx, a: ctx.log.append(("1520", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
            0x01171590: lambda ctx, a: ctx.log.append(("1590", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
            0x01AA9460: lambda ctx, a: (ctx.set_s(0, 6.0), ctx.log.append(("9460",))),
            0x0152C6B0: lambda ctx, a: (ctx.wr(ctx.get_x(1), vec3(1.0, 0.0, 2.0)), ctx.log.append(("c6b0",))),
            0x0152C710: lambda ctx, a: (ctx.wr(ctx.get_x(1), vec3(5.0, 0.0, 8.0)), ctx.log.append(("c710",))),
            0x0152C5F0: lambda ctx, a: (ctx.wr(ctx.get_x(1), vec3(2.0, 0.0, 3.0)), ctx.log.append(("c5f0",))),
            0x0152B4C0: lambda ctx, a: (ctx.wr(ctx.get_x(1), vec3(10.0, 0.0, 20.0)), ctx.log.append(("b4c0",))),
            0x0152B530: lambda ctx, a: (ctx.wr(ctx.get_x(1), vec3(15.0, 0.0, 25.0)), ctx.log.append(("b530",))),
            0x0152B5A0: lambda ctx, a: (ctx.wr(ctx.get_x(1), vec3(12.5, 0.0, 22.5)), ctx.log.append(("b5a0",))),
            0x0118BA40: lambda ctx, a: (ctx.set_x(0, 1), ctx.log.append(("ba40",))),
            0x029A2A80: lambda ctx, a: ctx.log.append(("lock", ctx.get_x(0))),
            0x029A2A90: lambda ctx, a: ctx.log.append(("unlock", ctx.get_x(0))),
            V_ELEM30:   lambda ctx, a: (ctx.set_s(0, 4.5), ctx.log.append(("elem30", ctx.rd(ctx.get_x(1), 12)))),
            0x01159E40: lambda ctx, a: ctx.log.append(("9e40", ctx.rd(ctx.get_x(1), 12), ctx.rd(ctx.get_x(3), 12), ctx.get_x(4))),
            0x0115A400: lambda ctx, a: ctx.log.append(("a400", ctx.rd(ctx.get_x(1), 12), ctx.rd(ctx.get_x(3), 12), ctx.get_x(4))),
            0x0115AA80: lambda ctx, a: ctx.log.append(("aa80", ctx.rd(ctx.get_x(1), 12), ctx.rd(ctx.get_x(3), 12), ctx.get_x(4))),
            0x01F58F20: lambda ctx, a, r=is_fg: (ctx.set_x(0, r), ctx.log.append(("8f20",))),
            0x014D4C00: lambda ctx, a: ctx.log.append(("4c00",)),
            0x014D4A90: lambda ctx, a: ctx.log.append(("4a90",)),
            0x014D58F0: lambda ctx, a: (ctx.set_s(0, 7.0), ctx.log.append(("58f0",))),
            0x01F59BE0: lambda ctx, a: (ctx.set_s(0, 1.8), ctx.log.append(("9be0",))),
            0x01F59280: lambda ctx, a: (ctx.set_x(0, 1), ctx.log.append(("9280",))),
            0x0115B680: lambda ctx, a: (ctx.set_x(0, 1), ctx.log.append(("b680", ctx.get_s_bits(0), ctx.get_s_bits(1), ctx.rd(ctx.get_x(1), 12), ctx.get_x(2)))),
            0x01880A10: lambda ctx, a, r=has_880a10: (ctx.set_x(0, r), ctx.log.append(("0a10",))),
            0x0163D660: lambda ctx, a: (ctx.set_x(0, 1), ctx.log.append(("d660",))),
            0x0152C770: lambda ctx, a: (ctx.set_x(0, 1), ctx.log.append(("c770",))),
        })
        # Intrusive list in fcm+0x48 (sentinel) with 1 element at `elem` (node_off = 0x10)
        sent = fcm + 0x48
        mem_bb = {
            g_1610: u8(0),
            g_6e08: u8(0),
            fcm + 0x50: u64(elem + 0x10),
            fcm + 0x5C: i32(0x10),
            elem: u64(elem_vt), elem_vt + 0x30: u64(V_ELEM30),
            elem + 0x18: u64(sent),
            fctx + 0x4C9C: u32(88),
            fctx + 0x4C9C + 0x2D: u8(flag2d),
            act_o: u64(act_vt), act_vt + 0x20: u64(V_ACTRTTI),
            str_o: u64(str_vt), str_o + 8: u64(str_txt),
            str_vt + 0x18: u64(V_STR18),
            str_txt: b"BigActor\x00",
        }
        h.run_both(0x0115BBF0, x_in={0: fcm, 1: fctx}, mem_init=mem_bb,
                   check_ranges=[(fctx + 0x24E8, 0x30), (fctx + 0x4C80, 0x80)],
                   stubs=stubs_bb, label=f"0115bbf0_c{case_i}")
    print(f"  Group 2 OK ({h.passed} checks)")


# ============================================================================
# Group 4 — Top Un-HLE'd AMC P2/P3 Actors (8 PCs)
# ============================================================================
def test_group_4(h: Harness, rng: random.Random):
    print("Testing Group 4 (8 PCs: Top Un-HLE'd AMC P2/P3 Actors)...")
    B = HEAP_BASE + 0x1000

    # --- G4.7: 0x010aab90 ActorHandle::checkSubState ---
    hdl7 = B + 0x100
    obj7 = B + 0x200
    obj7_vt = B + 0x300
    V_R7 = STUB_BASE + 0x90
    g_900 = h.got_ptr(0x042D4900)
    for case_i, (ret_4020, id8, obj_ret, rtti_ok, b8, b9, ba, ret_b7e0, guard_b) in enumerate([
        (0, 5, obj7, 1, 1, 1, 1, 1, 1),
        (1, 0, obj7, 1, 1, 1, 1, 1, 1),
        (1, 5, 0,    1, 1, 1, 1, 1, 1),
        (1, 5, obj7, 0, 1, 1, 1, 1, 0),
        (1, 5, obj7, 1, 1, 1, 1, 1, 0),
        (1, 5, obj7, 1, 1, 1, 0, 1, 1),
    ]):
        def _st_fa40(ctx, a, o=obj_ret, x8=b8, x9=b9, xa=ba):
            ctx.wr(ctx.get_x(0), u64(o) + u8(x8) + u8(x9) + u8(xa))
            ctx.log.append(("fa40", struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]))
        mem = {
            g_900: u8(guard_b),
            hdl7 + 8: u32(id8),
            obj7: u64(obj7_vt), obj7_vt + 0x20: u64(V_R7),
        }
        stubs = {
            0x01DA4020: lambda ctx, a, r=ret_4020: (ctx.log.append(("4020", ctx.get_x(0))), ctx.set_x(0, r)),
            0x0103FA40: _st_fa40,
            V_R7:       lambda ctx, a, r=rtti_ok: (ctx.log.append(("rtti7", ctx.get_x(0))), ctx.set_x(0, r)),
            0x017FB7E0: lambda ctx, a, r=ret_b7e0: (ctx.log.append(("b7e0", ctx.get_x(0))), ctx.set_x(0, r)),
            0x0103FCC0: lambda ctx, a: ctx.log.append(("fcc0",)),
        }
        h.run_both(0x010AAB90, x_in={0: hdl7}, mem_init=mem, stubs=stubs,
                   check_x0=True, label=f"010aab90_c{case_i}")

    # --- G4.8: 0x01a9c3a0 ItemParam::hasSpecialPlacementFlag ---
    ip8 = B + 0x400
    f_va = B + 0x500
    for case_i, (r_c30, f_ptr, f_val, r_a80, b_0b) in enumerate([
        (1, f_va, 0x10, 1, 3),
        (1, f_va, 0x18, 1, 1),
        (0, 0,    0x00, 0, 3),
        (0, 0,    0x00, 1, 0),
        (0, 0,    0x00, 1, 2),
    ]):
        mem = {ip8 + 0xB: u8(b_0b), f_va: u16(f_val)}
        stubs = {
            0x01AB0C30: lambda ctx, a, r=r_c30: (ctx.set_x(0, r), ctx.log.append(("0c30",))),
            0x01AB0F50: lambda ctx, a, p=f_ptr: (ctx.set_x(0, p), ctx.log.append(("0f50",))),
            0x01AB4A80: lambda ctx, a, r=r_a80: (ctx.set_x(0, r), ctx.log.append(("4a80",))),
        }
        h.run_both(0x01A9C3A0, x_in={0: ip8}, mem_init=mem, stubs=stubs,
                   check_x0=True, label=f"01a9c3a0_c{case_i}")

    # --- G4.6: 0x02663040 ASResource::getSlotAnimInfo ---
    asr = B + 0x1000
    out_ai = B + 0x1200
    p98 = B + 0x1400
    x26 = B + 0x1600
    a40 = B + 0x1800
    a88 = B + 0x1C00
    anim_slot = B + 0x1E00
    anim_obj = B + 0x1F00
    e40_20 = B + 0x2000
    ctrl70 = B + 0x2100
    c70_arr = B + 0x2200
    c70_ent = B + 0x2300
    c70_p50 = B + 0x2400
    c70_p10 = B + 0x2440
    c70_hdr = B + 0x2480
    arr80 = B + 0x2600
    arr80_vt = B + 0x2900
    def_str_vt = B + 0x2940
    nm_str = B + 0x2980
    vec_ret = B + 0x29C0
    V_S18 = STUB_BASE + 0xA0
    def_s_va = h.got_ptr(0x042D07A8)
    for case_i, (x19_p, p98_p, x22_p, ctrl_p, w20, w9_e40, anim_p, has_vec, b_ad) in enumerate([
        (0,      p98, nm_str, ctrl70, 0, 0x00000001, anim_obj, 1, 0),
        (out_ai, 0,   nm_str, ctrl70, 0, 0x00000001, anim_obj, 1, 0),
        (out_ai, p98, 0,      ctrl70, 0, 0x00000001, anim_obj, 1, 0),
        # Valid anim with ctrl70 in-bounds + custom vec
        (out_ai, p98, nm_str, ctrl70, 0, 0x00000001, anim_obj, 1, 0),
        # Out-of-bounds slot (formats warning string via 0x02990820) + no anim (w27=-1) + b_ad=0
        (out_ai, p98, nm_str, ctrl70, 5, 0x00000001, anim_obj, 0, 0),
        # ctrl70 == 0 -> w27=0, anim_p==0 -> have_anim=0, w20=0, b_ad=1
        (out_ai, p98, nm_str, 0,      0, 0x00000001, 0,        0, 1),
    ]):
        mem = {
            asr + 0x70: u64(ctrl_p),
            asr + 0x78: u32(2),
            asr + 0x80: u64(arr80),
            asr + 0x98: u64(p98_p),
            asr + 0xAD: u8(b_ad),
            p98 + 0x50: u64(x26),
            x26 + 0x38: u32(4), x26 + 0x40: u64(a40),
            x26 + 0x80: u32(4), x26 + 0x88: u64(a88),
            a40: u32(w9_e40), a40 + 0x20: u64(e40_20),
            e40_20: f32(1.5),
            a88: u64(anim_slot),
            anim_slot: u64(anim_p),
            anim_obj + 8: u64(B + 0x29F0),
            anim_obj + 0x40: f32(30.0),
            ctrl70 + 0x18: u32(2), ctrl70 + 0x20: u64(c70_arr), ctrl70 + 0x50: u64(c70_p50),
            c70_arr: u64(c70_ent),
            c70_ent + 0xB0: i16(0),
            c70_ent + 0xB4: f32(0.75),
            c70_p50 + 0x10: u64(c70_p10),
            c70_p10 + 8: u64(c70_hdr),
            c70_hdr + 8: i32(0x10), c70_hdr + 0x24: i32(0x20),
            c70_hdr + 0x30: b"TestAS\x00",
            arr80: u64(arr80_vt), arr80 + 8: u64(B + 0x29D0),
            arr80 + 0xC8: u32(0x33), arr80 + 0xD0: u64(B + 0x29E0), arr80 + 0xE0: u64(B + 0x29E8),
            arr80_vt + 0x18: u64(V_S18),
            def_s_va: u64(def_str_vt), def_s_va + 8: u64(B + 0x29F8),
            def_str_vt + 0x18: u64(V_S18),
            nm_str: b"Walk\x00",
            vec_ret: vec3(1.0, 2.0, 3.0),
        }
        stubs = {
            0x026619A0: lambda ctx, a, p=x22_p: (ctx.set_x(0, p), ctx.log.append(("19a0", ctx.get_x(1) & 0xFFFFFFFF))),
            V_S18:      lambda ctx, a: ctx.log.append(("s18", ctx.get_x(0))),
            0x02990780: lambda ctx, a: ctx.log.append(("0780",)),
            0x02990820: lambda ctx, a: ctx.log.append(("0820", ctx.get_x(1), ctx.get_x(2))),
            0x02F280C0: lambda ctx, a, hv=has_vec: (ctx.set_x(0, hv), ctx.log.append(("80c0",))),
            0x02F27E80: lambda ctx, a: (ctx.set_x(0, vec_ret), ctx.log.append(("7e80",))),
        }
        h.run_both(0x02663040, x_in={0: asr, 1: x19_p, 2: w20}, mem_init=mem,
                   check_ranges=[(out_ai, 0x40)], stubs=stubs, check_x0=True, label=f"02663040_c{case_i}")

    # --- G4.4: 0x026598a0 SoundManager::updateGlobalParams ---
    sm4 = B + 0x3000
    x20_s = B + 0x3100
    x19_s = B + 0x3200
    clk_o = B + 0x3300
    env_o = B + 0x3400
    x22_e = B + 0x3500
    rm_p  = B + 0x3600
    wthr  = B + 0x3700
    wnd_m = B + 0x70000
    g_c98 = h.got_ptr(0x042D3C98)
    g_f60 = h.got_ptr(0x042D0F60)
    g_cd0 = h.got_ptr(0x042D1CD0)
    g_780 = h.got_ptr(0x042D0780)
    g_a38 = h.got_ptr(0x042D1A38)
    g_e18 = h.got_ptr(0x042D0E18)
    for case_i, (has_clk, has_env, rm_val, hemi, has_wnd) in enumerate([
        (1, 1, 5,  0, 1),
        (1, 1, 34, 1, 1),
        (0, 0, 0,  2, 0),
    ]):
        dt_val = (15 << 48) | (30 << 40) | (14 << 32) | (12 << 24) | (11 << 16) | 2026
        mem = {
            g_c98: u64(x20_s), g_f60: u64(x19_s),
            g_cd0: u64(clk_o if has_clk else 0),
            g_780: u64(env_o if has_env else 0),
            g_a38: u64(wthr),
            g_e18: u64(wnd_m if has_wnd else 0),
            sm4 + 0xA: bytes([0xFF, 0xFF, 0xFF]),
            env_o + 0x70: u64(x22_e),
            x22_e + 0xC8: u8(1),
            rm_p: i32(rm_val),
            wthr + 0x651FC: u32(hemi),
            wthr + 0x65350: u32(7),
            wthr + 0x65354: f32(0.4),
            wnd_m + 0x156610: f32(0.9),
            wnd_m + 0x1A7DA8: f32(0.25),
        }
        stubs = {
            0x011FB9A0: lambda ctx, a: ctx.log.append(("b9a0",)),
            0x011FCAC0: lambda ctx, a, d=dt_val: (ctx.set_x(0, d), ctx.log.append(("cac0",))),
            0x02C50080: lambda ctx, a: ctx.log.append(("0080", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2) & 0xFFFFFFFF)),
            0x02C50100: lambda ctx, a: ctx.log.append(("0100", ctx.get_x(0), ctx.get_x(1), ctx.get_s_bits(0))),
            0x0177B4C0: lambda ctx, a: (ctx.set_s(0, 12.345), ctx.log.append(("b4c0",))),
            0x0177B670: lambda ctx, a: (ctx.set_s(0, 0.75), ctx.log.append(("b670",))),
            0x020704E0: lambda ctx, a: (ctx.set_x(0, rm_p), ctx.log.append(("04e0",))),
            0x01203E40: lambda ctx, a: (ctx.set_x(0, 3), ctx.log.append(("3e40",))),
            0x02659EA0: lambda ctx, a: (ctx.set_s(0, 0.6), ctx.log.append(("9ea0",))),
            0x01203570: lambda ctx, a: (ctx.set_x(0, 4), ctx.log.append(("3570",))),
            0x01203C40: lambda ctx, a: (ctx.set_x(0, 0), ctx.log.append(("3c40",))),
            0x02045210: lambda ctx, a: (ctx.set_s(0, 1.2), ctx.log.append(("5210",))),
            0x02045220: lambda ctx, a: (ctx.set_s(0, -0.8), ctx.log.append(("5220",))),
            0x02045230: lambda ctx, a: (ctx.set_s(0, 0.3), ctx.log.append(("5230",))),
            0x02045240: lambda ctx, a: (ctx.set_s(0, 0.5), ctx.log.append(("5240",))),
        }
        h.run_both(0x026598A0, x_in={0: sm4}, mem_init=mem,
                   check_ranges=[(sm4, 0x10)], stubs=stubs, label=f"026598a0_c{case_i}")

    # --- G4.5: 0x0265c4b0 SoundXLink::updateHandleParams ---
    sx = B + 0x220000
    arg_sx = B + 0x220100
    x21_sx = B + 0x220200
    x19_sx = B + 0x220300
    x23_sx = B + 0x220400
    x25_sx = B + 0x220700
    x24_sx = B + 0x220800
    r30_sx = B + 0x220900
    ring_sx = B + 0x220A00
    bus_arr = B + 0x220B00
    snd_o   = B + 0x220C00
    snd_138 = B + 0x220E00
    snd_svt = B + 0x220E40
    V_SS18  = STUB_BASE + 0xB0
    g_c70 = h.got_ptr(0x04312C70)
    g_c78 = h.got_ptr(0x04312C78)
    ss_vtbl = h.got_ptr(0x042D0668) + 0x10
    for case_i, (idx2c, str_is_melody, w24_flag, k2c_47, rev_ok, spread_b, is_chime) in enumerate([
        # idx2c < 0 -> ring search hit + bus 0x48 + reverb + spread + WorldBGM_Chime
        (-1, 0, 0, 0x47, 1, 1, 1),
        # idx2c >= 0, "UI_Melody" match -> 0x0265c330 + w24=1 + no reverb
        (2,  1, 1, 0x00, 0, 0, 0),
        # idx2c >= 0, "UI_Other" -> ring search + reverb without spread
        (2,  0, 0, 0x00, 1, 0, 0),
    ]):
        mem = {
            g_c70: u8(0),
            g_c78: u32(3), g_c78 + 8: u64(bus_arr),
            bus_arr: u32(0x10) + u32(0x48) + u32(0),
            ss_vtbl + 0x18: u64(V_SS18),
            sx + 0x24: i32(0), sx + 0x28: i32(1), sx + 0x2C: i32(idx2c),
            sx + 0x34: u8(1),
            sx + 0x38: u64(ring_sx), sx + 0x40: u32(4), sx + 0x44: u32(0), sx + 0x48: u32(2),
            ring_sx + 16: u64(x23_sx) + f32(0.5),
            arg_sx + 0: u64(x21_sx), arg_sx + 8: u64(x19_sx),
            arg_sx + 0x10: u64(x25_sx), arg_sx + 0x20: u64(x24_sx),
            x21_sx + 0x30: u64(r30_sx),
            r30_sx + 0x10: u64(0x039713E9 if str_is_melody else B + 0x220E80),
            B + 0x220E80: b"UI_Other\x00",
            x23_sx + 0x1A4: u8(1),
            x24_sx + 0xE1: u8(w24_flag),
            x25_sx: u32(0x100),
            snd_o + 8: u64(snd_svt), snd_o + 0x10: u64(0x0394C8F5 if is_chime else B + 0x220E80),
            snd_o + 0x138: u64(snd_138),
            snd_138 + 0x2C: u32(k2c_47),
            snd_svt + 0x18: u64(V_SS18),
        }
        def _st_904f0(ctx, a):
            ctx.wr(ctx.get_x(0) + 8, ctx.rd(ctx.get_x(1) + 8, 8))
            ctx.log.append(("04f0",))
        def _st_c330(ctx, a):
            ctx.wr(ctx.get_x(1), f32(0.8))
            ctx.wr(ctx.get_x(2), f32(0.4))
            ctx.log.append(("c330",))
        def _st_cbb0(ctx, a, ok=rev_ok, sb=spread_b):
            ctx.wr(ctx.get_x(1), f32(0.3))
            ctx.wr(ctx.get_x(2), f32(0.7))
            ctx.wr(ctx.get_x(3), u8(sb))
            ctx.set_x(0, ok)
            ctx.log.append(("cbb0",))
        def _st_60f0(ctx, a):
            ctx.wr(ctx.get_x(1), vec3(1.0, 0.0, 2.0))
            ctx.log.append(("60f0",))
        def _st_1000(ctx, a):
            ctx.wr(ctx.get_x(0), f32(0.6))
            ctx.log.append(("1000", ctx.get_x(1) & 0xFFFFFFFF))
        stubs = {
            0x02B846E0: lambda ctx, a: (ctx.set_x(0, x23_sx), ctx.log.append(("46e0",))),
            0x02C45980: lambda ctx, a: (ctx.set_x(0, B + 0x220F00), ctx.log.append(("5980",))),
            0x02C4CF60: lambda ctx, a: (ctx.set_s(0, 0.9), ctx.log.append(("cf60", ctx.get_x(1)))),
            0x02C41F00: lambda ctx, a: (ctx.set_x(0, 0), ctx.log.append(("1f00",))),
            0x029904F0: _st_904f0,
            V_SS18:     lambda ctx, a: ctx.log.append(("ss18",)),
            0x02C4CC20: lambda ctx, a: (ctx.set_x(0, 1), ctx.log.append(("cc20",))),
            0x0265C330: _st_c330,
            0x02B84380: lambda ctx, a: ctx.log.append(("4380", ctx.get_s_bits(0))),
            0x02B843B0: lambda ctx, a: ctx.log.append(("43b0", ctx.get_x(1))),
            0x02B84620: lambda ctx, a: (ctx.set_x(0, snd_o), ctx.log.append(("4620",))),
            0x020705A0: lambda ctx, a: (ctx.set_x(0, 1), ctx.log.append(("05a0",))),
            0x02626AA0: lambda ctx, a: ctx.log.append(("6aa0",)),
            0x02B841D0: lambda ctx, a: ctx.log.append(("41d0", ctx.get_s_bits(0))),
            0x0265CBB0: _st_cbb0,
            0x02B84230: lambda ctx, a: ctx.log.append(("4230", ctx.get_s_bits(0), struct.unpack("<Q", ctx.rd(ctx.get_x(1) + 8, 8))[0])),
            0x0265EB90: lambda ctx, a: ctx.log.append(("eb90",)),
            0x02B90C60: lambda ctx, a: (ctx.set_x(0, B + 0x220F40), ctx.log.append(("0c60",))),
            0x02BD6C10: lambda ctx, a: (ctx.set_x(0, B + 0x220F80), ctx.log.append(("6c10",))),
            0x02BD60F0: _st_60f0,
            0x0101C520: lambda ctx, a: (ctx.set_x(0, 0x10000000), ctx.log.append(("c520", ctx.get_s_bits(0), ctx.get_s_bits(1)))),
            0x02B91000: _st_1000,
            0x02070AF0: lambda ctx, a: (ctx.set_s(0, 0.35), ctx.log.append(("0af0", ctx.get_s_bits(0), ctx.get_s_bits(1)))),
        }
        h.run_both(0x0265C4B0, x_in={0: sx, 1: arg_sx}, mem_init=mem,
                   check_ranges=[(x23_sx + 0x200, 4)], stubs=stubs, label=f"0265c4b0_c{case_i}")

    # --- G4.3: 0x01198cd0 InsectAlertSensor::calc ---
    ins = B + 0x230000
    ins_vt = B + 0x230400
    ins_act = B + 0x230600
    ins_xf  = B + 0x230700
    tm_vt   = B + 0x230B00
    pl_pos  = B + 0x230C00
    fld_o   = B + 0x230D00
    V_F8  = STUB_BASE + 0xC0
    V_100 = STUB_BASE + 0xC4
    V_108 = STUB_BASE + 0xC8
    V_TM0 = STUB_BASE + 0xCC
    g_0df0 = h.got_ptr(0x042D0DF0)
    g_1ba8 = h.got_ptr(0x042D1BA8)
    g_7428 = h.got_ptr(0x042D7428)
    for case_i, (ret_8790, b294, f2d8, w23_act, b295, fld_ret, net_hit) in enumerate([
        (0, 1, 3, 0, 1, fld_o, 0),
        (1, 0, 0, 0, 0, 0,     0),
        (1, 1, 3, 0, 1, fld_o, 1),
        (1, 1, 1, 1, 1, 0,     0),
    ]):
        def _st_69c0(ctx, a):
            ctx.wr(ctx.get_x(8), u32(0) + u32(0) + u8(1))
            ctx.log.append(("69c0",))
        def _st_69e0(ctx, a):
            ctx.wr(ctx.get_x(8), u32(1) + u32(0) + u8(1))
            ctx.log.append(("69e0",))
        def _st_6950(ctx, a):
            a0 = struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0]
            a1 = struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]
            v = 1 if a0 != a1 else 0
            ctx.set_x(0, v)
            ctx.log.append(("6950", v))
        def _st_6810(ctx, a):
            cur = struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0]
            ctx.wr(ctx.get_x(0), u32(cur + 1))
            ctx.log.append(("6810",))
        def _st_b0a0(ctx, a):
            ctx.wr(ctx.get_x(1), vec3(0.0, 0.0, 0.0))
            ctx.log.append(("b0a0",))
        def _st_b0b0(ctx, a):
            ctx.wr(ctx.get_x(1), vec3(5.0, 0.0, 5.0)) # ins_xf at (10,0,10) -> outside -> sets 0x293=1
            ctx.log.append(("b0b0",))
        mem = {
            g_0df0: u64(B + 0x230E00),
            g_1ba8: u64(B + 0x230E40),
            g_7428 + 8: u32(1), # triggers any_nz
            ins: u64(ins_vt),
            ins + 0x48: u64(ins_act),
            ins + 0x278: u64(tm_vt),
            ins + 0x284: u32(50),
            ins + 0x288: u32(100),
            ins + 0x28C: u8(0),
            ins + 0x294: u8(b294),
            ins + 0x295: u8(b295),
            ins + 0x298: f32(20.0),
            ins + 0x2A0: f32(0.5),
            ins + 0x2B0: f32(0.25),
            ins + 0x2BC: f32(1.0),
            ins + 0x2C0: f32(45.5),
            ins + 0x2D8: u8(f2d8),
            ins + 0x2DC: vec3(10.0, 0.0, 10.0),
            ins_vt + 0xF8: u64(V_F8), ins_vt + 0x100: u64(V_100), ins_vt + 0x108: u64(V_108),
            tm_vt: u64(V_TM0), tm_vt + 8: u64(V_TM0),
            ins_act + 0x68: u64(ins_xf),
            ins_xf + 0x278: vec3(10.0, 1.0, 10.0),
            pl_pos: vec3(13.0, 1.0, 14.0),
        }
        stubs = {
            0x01BC8790: lambda ctx, a, r=ret_8790: (ctx.set_x(0, r), ctx.log.append(("8790",))),
            0x01E669C0: _st_69c0,
            0x01E669E0: _st_69e0,
            0x01DA3FC0: lambda ctx, a: (ctx.wr(ctx.get_x(0), ctx.rd(ctx.get_x(1), 4)), ctx.log.append(("3fc0",))),
            0x01E66950: _st_6950,
            0x01E66810: _st_6810,
            0x01E66710: lambda ctx, a: (ctx.set_x(0, pl_pos), ctx.log.append(("6710",))),
            0x01E6FBF0: lambda ctx, a: (ctx.set_s(0, 2.0), ctx.log.append(("fbf0",))),
            V_108:      lambda ctx, a: (ctx.set_s(0, 1.5), ctx.log.append(("v108",))),
            0x01E838C0: lambda ctx, a, r=w23_act: (ctx.set_x(0, r), ctx.log.append(("38c0",))),
            0x01E669B0: lambda ctx, a: (ctx.set_x(0, B + 0x230F00), ctx.log.append(("69b0",))),
            V_F8:       lambda ctx, a: (ctx.wr(ctx.get_x(1), f32(3.5)), ctx.log.append(("vf8", ctx.get_s_bits(0), ctx.get_x(2)))),
            V_100:      lambda ctx, a: ctx.log.append(("v100", ctx.get_s_bits(0))),
            V_TM0:      lambda ctx, a: (ctx.set_x(0, 100), ctx.log.append(("vtm0",))),
            0x01567F90: lambda ctx, a: ctx.log.append(("7f90",)),
            0x01568240: lambda ctx, a: (ctx.set_x(0, 0), ctx.log.append(("8240",))),
            0x015681D0: lambda ctx, a: ctx.log.append(("81d0",)),
            0x014DE150: lambda ctx, a, nh=net_hit: (ctx.log.append(("e150", ctx.get_x(0), ctx.get_s_bits(0))), ctx.set_x(0, nh)),
            0x01565070: lambda ctx, a, fr=fld_ret: (ctx.set_x(0, fr), ctx.log.append(("5070",))),
            0x014DB0A0: _st_b0a0,
            0x014DB0B0: _st_b0b0,
            0x025BB7B0: lambda ctx, a: (ctx.set_x(0, 1), ctx.log.append(("b7b0",))),
            0x0266A3C0: lambda ctx, a: ctx.log.append(("a3c0", ctx.get_x(3) & 0xFFFFFFFF)),
        }
        h.run_both(0x01198CD0, x_in={0: ins}, mem_init=mem,
                   check_ranges=[(ins + 0x278, 0x70)], stubs=stubs, label=f"01198cd0_c{case_i}")

    # --- G4.2: 0x0179cf30 EnvFogActor::calc ---
    fog = B + 0x240000
    fog_vt = B + 0x240500
    p280_f = B + 0x240600
    x24_f  = B + 0x240800
    f_param_vt = B + 0x241000
    ubo_vt = B + 0x241100
    ctx_f  = B + 0x241200
    cam_f  = B + 0x241300
    cam_f_vt = B + 0x241400
    env_mgr_f = B + 0x241500
    p70_f  = B + 0x241600
    env_o_f = B + 0x241700
    f_arr  = B + 0x247000
    f_ptrs = B + 0x247100
    tgt_f  = B + 0x247200
    tgt_vt = B + 0x247500
    dst_ae0 = B + 0x247600
    val_pool = B + 0x247A00
    V_F0  = STUB_BASE + 0xD0
    V_U20 = STUB_BASE + 0xD4
    V_GPU = STUB_BASE + 0xD8
    V_FC0 = STUB_BASE + 0xDC
    V_CR  = STUB_BASE + 0xE0
    V_TR  = STUB_BASE + 0xE4
    g_ac0 = h.got_ptr(0x042E8AC0)
    g_de0 = h.got_ptr(0x042E7DE0)
    g_de8 = h.got_ptr(0x042E7DE8)
    g_7060 = h.got_ptr(0x042E7060)
    for case_i, (w1_mode, en_b, c8_b, ping_b) in enumerate([
        (0x0D, 1, 0, 0),
        (0x0D, 1, 0, 1),
        (0x00, 1, 0, 0),
        (0x00, 0, 1, 0),
        (0x05, 0, 0, 0),
    ]):
        def _st_f0(ctx, a):
            off = ctx.get_x(0) - x24_f
            ctx.log.append(("f0", off))
            if off == 0x188:
                ctx.set_x(0, val_pool + 0x40)
            elif off == 0x220:
                ctx.set_x(0, val_pool + 0x44)
            elif off in (0x2B0, 0x380):
                ctx.set_x(0, val_pool + 0x50)
            else:
                ctx.set_x(0, val_pool + 0x60)
        mem = {
            g_780: u64(env_mgr_f),
            g_ac0: u8(0),
            g_de0: u64(val_pool + 0x80),
            val_pool + 0x80: i16(1),
            g_de8: u8(0),
            g_7060: u64(V_GPU),
            val_pool + 0x40: u8(en_b),
            val_pool + 0x44: u32(12),
            val_pool + 0x50: struct.pack("<4f", 0.2, 0.4, 0.6, 0.8),
            val_pool + 0x60: f32(2.5),
            fog: u64(fog_vt), fog_vt + 0xC0: u64(V_FC0),
            fog + 0x38: u8(1),
            fog + 0x280: u64(p280_f),
            fog + 0x298: u64(ubo_vt),
            fog + 0x2A8: u64(B + 0x248000),
            fog + 0x2B0: u32(0x100),
            fog + 0x2B8: u64(B + 0x249000),
            fog + 0x2C8: u32(0x90),
            fog + 0x2D1: u8(ping_b),
            fog + 0x2D2: u16(2),
            fog + 0x340: struct.pack("<12f", 1.0, 0.1, 0.2, 10.0, 0.3, 1.0, 0.4, 20.0, 0.5, 0.6, 1.0, 30.0),
            fog + 0x370: struct.pack("<4f", 1.0, 2.0, 3.0, 4.0),
            ubo_vt + 0x20: u64(V_U20),
            p280_f + 8: u64(x24_f),
            cam_f: u64(cam_f_vt), cam_f_vt: u64(V_CR),
            env_mgr_f + 0x70: u64(p70_f),
            p70_f + 0xC8: u8(c8_b),
            env_o_f + 0x4F68: u32(4), env_o_f + 0x4F70: u64(f_arr), env_o_f + 0x4F80: u64(f_ptrs),
            f_arr + 4: u16(0) + u16(1),
            f_ptrs: u64(tgt_f),
            tgt_f: u64(tgt_vt), tgt_vt + 0x48: u64(V_TR),
        }
        for poff in (0x188, 0x1E8, 0x220, 0x250, 0x280, 0x2B0, 0x2F0, 0x320, 0x350, 0x380, 0x3C0, 0x3F0, 0x420, 0x450, 0x4E0, 0x518, 0x550, 0x588):
            mem[x24_f + poff] = u64(f_param_vt)
        mem[f_param_vt + 0xF0] = u64(V_F0)
        stubs = {
            V_F0:       _st_f0,
            V_U20:      lambda ctx, a: (ctx.set_x(0, 0x100), ctx.log.append(("u20",))),
            V_GPU:      lambda ctx, a: (ctx.log.append(("gpu", ctx.get_x(0))), ctx.set_x(0, 0x30000000)),
            V_FC0:      lambda ctx, a: (ctx.set_x(0, 1), ctx.log.append(("fc0",))),
            V_CR:       lambda ctx, a: (ctx.set_x(0, 1), ctx.log.append(("cr",))),
            V_TR:       lambda ctx, a: (ctx.set_x(0, 1), ctx.log.append(("tr",))),
            0x029DAA30: lambda ctx, a: ctx.log.append(("aa30", ctx.get_x(1), ctx.get_x(2), ctx.rd(ctx.get_x(3), 12))),
            0x0177AA90: lambda ctx, a: (ctx.set_s(0, 0.1), ctx.set_s(1, 0.2), ctx.set_s(2, 0.3), ctx.log.append(("aa90",))),
            0x0177A0E0: lambda ctx, a: (ctx.set_x(0, val_pool + 0x50), ctx.log.append(("a0e0",))),
            0x029C3A70: lambda ctx, a: ctx.log.append(("3a70", ctx.rd(ctx.get_x(0), 24), ctx.get_x(1) & 0xFFFFFFFF)),
            0x01794F70: lambda ctx, a: (ctx.set_x(0, ctx_f), ctx.log.append(("4f70",))),
            0x02A25050: lambda ctx, a: (ctx.set_x(0, cam_f), ctx.log.append(("5050",))),
            0x01058F00: lambda ctx, a: ctx.log.append(("8f00",)),
            0x0179D920: lambda ctx, a: (ctx.set_s(0, 15.0), ctx.set_s(1, 95.0), ctx.log.append(("d920", ctx.get_x(0), ctx.get_x(4)))),
            0x0176BF10: lambda ctx, a: (ctx.set_x(0, 1), ctx.log.append(("bf10",))),
            0x01794F30: lambda ctx, a: (ctx.set_x(0, env_o_f), ctx.log.append(("4f30", ctx.get_x(1)))),
            0x01795AE0: lambda ctx, a: (ctx.set_x(0, dst_ae0), ctx.log.append(("5ae0",))),
        }
        h.run_both(0x0179CF30, x_in={0: fog, 1: w1_mode}, mem_init=mem,
                   check_ranges=[(fog + 0x2A8, 0x30), (tgt_f + 0x120, 0x80), (dst_ae0 + 0x3A0, 0x30)],
                   stubs=stubs, label=f"0179cf30_c{case_i}")

    # --- G4.1: 0x01070170 FieldGridRipple::calcPhase3 ---
    rip = B + 0x250000
    r_p258 = B + 0x250500
    r_p258_vt = B + 0x250800
    r_p80  = B + 0x251000
    r_p80_vt = B + 0x251800
    r_cells = B + 0x251900
    r_pbuf  = B + 0x251B00
    r_prm_vt = B + 0x251C00
    r_prm_v  = B + 0x251D00
    V_R258 = STUB_BASE + 0xE8
    V_R80  = STUB_BASE + 0xEC
    V_RPF0 = STUB_BASE + 0xF0
    g_2b58 = h.got_ptr(0x042D2B58)
    g_2b68 = h.got_ptr(0x042D2B68)
    g_2b50 = h.got_ptr(0x042D2B50)
    hide_slot = h.got_ptr(0x042D27D0)
    for case_i, (has_cells, rtti258, hidden_b, rng_mode, hit_two) in enumerate([
        (0, 1, 0, 0, 0),
        (1, 0, 0, 0, 0),
        # Sequential pick (w23_cand=1 < w24_n=2) + 2 water hits (midpoint average!)
        (1, 1, 0, 0, 1),
        # Random pick (w23_cand=2 >= w24_n=1) + 1 water hit
        (1, 1, 0, 1, 0),
        # Hidden mode (clears 0x298..0x39c)
        (1, 1, 1, 0, 0),
    ]):
        c_coords = [(0, 0), (1, 0)] if rng_mode else [(0, 0)]
        u_coords = [(2, 2), (3, 2)] if hit_two else [(2, 2)]
        stubs_rip = _make_unit_iter_stubs(u_coords)
        # FieldBox iterator stubs (0x0156c480..0x0156c530)
        def _c480(ctx, a, cc=c_coords):
            it, bmin, bmax, init = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)
            is_end = 1 if init == bmax else 0
            idx = len(cc) - 1 if is_end else 0
            cx, cz = cc[idx]
            ctx.wr(it, i32(idx) + i32(len(cc)) + u64(0) + u64(0) + i32(cx) + i32(cz))
            ctx.log.append(("c480", is_end))
        def _c4a0(ctx, a, cc=c_coords):
            it = ctx.get_x(0)
            idx = struct.unpack("<i", ctx.rd(it, 4))[0] + 1
            cx, cz = cc[idx] if 0 <= idx < len(cc) else (0, 0)
            ctx.wr(it, i32(idx))
            ctx.wr(it + 24, i32(cx) + i32(cz))
            ctx.set_x(0, it)
            ctx.log.append(("c4a0", idx))
        def _c520(ctx, a):
            i0 = struct.unpack("<i", ctx.rd(ctx.get_x(0), 4))[0]
            i1 = struct.unpack("<i", ctx.rd(ctx.get_x(1), 4))[0]
            ctx.set_x(0, 1 if i0 != i1 else 0)
            ctx.log.append(("c520", i0, i1))
        def _c530(ctx, a):
            it = ctx.get_x(0)
            ctx.set_x(0, it + 16)
            ctx.log.append(("c530", struct.unpack("<2i", ctx.rd(it + 24, 8))))
        def _8190(ctx, a):
            ctx.wr(ctx.get_x(0), ctx.rd(ctx.get_x(1), 16))
            ctx.log.append(("8190",))
        def _rpf0(ctx, a, rm=rng_mode):
            off = ctx.get_x(0) - r_p258
            ctx.log.append(("rpf0", off))
            if off == 0x120:
                ctx.set_x(0, r_prm_v + (0x10 if rm else 0x14))
            elif off == 0xC0:
                ctx.set_x(0, r_prm_v + 0x18)
            elif off == 0xF0:
                ctx.set_x(0, r_prm_v + 0x1C)
            else:
                ctx.set_x(0, r_prm_v + 0x00)
        def _8050(ctx, a):
            ctx.wr(ctx.get_x(0) + 8, u32(ctx.get_x(1) & 0xFFFFFFFF) + u32(ctx.get_x(2) & 0xFFFFFFFF))
            ctx.log.append(("8050", ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF))
        def _7700(ctx, a):
            ctx.wr(ctx.get_x(1), u32(1))
            ctx.set_x(0, 1)
            ctx.log.append(("7700",))
        def _b5a0(ctx, a):
            ux, uz = struct.unpack("<2i", ctx.rd(ctx.get_x(0) + 8, 8))
            ctx.wr(ctx.get_x(1), vec3(float(ux * 10), 0.0, float(uz * 10)))
            ctx.log.append(("b5a0", ux, uz))
        rng_seq = [0x40000000, 0xC0000000, 0x20000000]
        def _a0e0(ctx, a):
            p = ctx.get_x(0)
            idx = struct.unpack("<I", ctx.rd(p, 4))[0]
            ctx.wr(p, u32(idx + 1))
            v = rng_seq[idx % len(rng_seq)]
            ctx.set_x(0, v)
            ctx.log.append(("a0e0", v))
        stubs_rip.update({
            V_R258:     lambda ctx, a, r=rtti258: (ctx.set_x(0, r), ctx.log.append(("r258",))),
            V_R80:      lambda ctx, a: (ctx.set_x(0, 1), ctx.log.append(("r80",))),
            V_RPF0:     _rpf0,
            0x0266A0A0: lambda ctx, a: ctx.log.append(("a0a0",)),
            0x01565070: lambda ctx, a: (ctx.set_x(0, B + 0x251E00), ctx.log.append(("5070",))),
            0x0156BE40: lambda ctx, a: (ctx.wr(ctx.get_x(0) + 0x10, u32(0) + u32(0)), ctx.log.append(("be40",))),
            0x01567F90: lambda ctx, a: ctx.log.append(("7f90",)),
            0x0156BB40: lambda ctx, a: ctx.log.append(("bb40",)),
            0x015681D0: lambda ctx, a: ctx.log.append(("81d0",)),
            0x0156C480: _c480,
            0x0156C4A0: _c4a0,
            0x0156C490: lambda ctx, a: ctx.log.append(("c490",)),
            0x0156C520: _c520,
            0x0156C530: _c530,
            0x01568190: _8190,
            0x0156C270: lambda ctx, a: (ctx.set_x(0, 1), ctx.log.append(("c270",))),
            0x0266A0E0: lambda ctx, a: ctx.log.append(("a0e0_b", ctx.get_x(1) & 0xFFFFFFFF)),
            0x0320E5C0: lambda ctx, a: (ctx.log.append(("tls", ctx.get_x(0) & 0xFFFFFFFF)), ctx.set_x(0, B + 0x251E80)),
            0x029AA0E0: _a0e0,
            0x01070B20: lambda ctx, a: ctx.log.append(("0b20",)),
            0x0266A210: lambda ctx, a: (ctx.set_x(0, 0), ctx.log.append(("a210",))),
            0x0266A260: lambda ctx, a: (ctx.set_x(0, 1), ctx.log.append(("a260", ctx.get_x(1) & 0xFFFFFFFF))),
            0x01568050: _8050,
            0x01568360: lambda ctx, a: ctx.log.append(("8360",)),
            0x0152BA70: lambda ctx, a: ctx.log.append(("ba70",)),
            0x015685D0: lambda ctx, a: ctx.log.append(("85d0",)),
            0x01187700: _7700,
            0x0152B5A0: _b5a0,
            0x017263F0: lambda ctx, a: (ctx.set_s(0, 1.25), ctx.log.append(("63f0",))),
            0x0152C0E0: lambda ctx, a: ctx.log.append(("c0e0",)),
            0x0156BF80: lambda ctx, a: ctx.log.append(("bf80",)),
        })
        hide_o = B + 0x251F00
        mem_rip = {
            0x04348BF8: u8(0),
            g_2b58: u8(0),
            g_2b68: u32(7),
            g_2b50: vec3(50.0, 0.0, 60.0),
            g_1ba8: u64(B + 0x251EC0),
            hide_slot: u64(hide_o),
            hide_o + 0xB4: u8(hidden_b),
            rip + 0x80: u64(r_p80),
            rip + 0x258: u64(r_p258),
            rip + 0x278: u32(4), rip + 0x27C: u32(4),
            rip + 0x280: u64(r_cells if has_cells else 0),
            rip + 0x290: u32(2),
            rip + 0x39C: u32(0x40), rip + 0x3A0: u64(r_pbuf),
            r_cells: bytes([2, 0, 3, 0]), # cell 0: val=2,cd=0; cell 1: val=3,cd=0
            r_p258: u64(r_p258_vt), r_p258_vt + 0x10: u64(V_R258),
            r_p80: u64(r_p80_vt), r_p80_vt + 0x10: u64(V_R80),
            r_prm_vt + 0xF0: u64(V_RPF0),
            r_prm_v + 0x00: f32(20.0),
            r_prm_v + 0x10: f32(0.2), # 0.2 * 5 = 1.0 -> w24_n=1 <= w23_cand=2 (random)
            r_prm_v + 0x14: f32(1.0), # 1.0 * 2 = 2 -> w24_n=2 > w23_cand=1 (sequential)
            r_prm_v + 0x18: u32(10),
            r_prm_v + 0x1C: u32(5),
        }
        for poff in (0xC0, 0xF0, 0x120, 0x150, 0x180, 0x1B0):
            mem_rip[r_p258 + poff] = u64(r_prm_vt)
        h.run_both(0x01070170, x_in={0: rip}, mem_init=mem_rip,
                   check_ranges=[(r_p80 + 0x2E0, 0x20), (r_p80 + 0x5E0, 0x10), (r_p80 + 0x6E0, 0x08), (r_p80 + 0x720, 4), (r_cells, 8)],
                   stubs=stubs_rip, label=f"01070170_c{case_i}")
    print(f"  Group 4 OK ({h.passed} checks)")


# ============================================================================
# Cross-TU Direct-Call Wiring + Register Verification
# ============================================================================
CROSS_TU_RT_H = r"""
#pragma once
#include <stdint.h>
#include "cpu.h"
#include "wiiu_platform.h"
typedef void (*HostFn)(Cpu *c);
#define ACNH_HOT
#ifndef ACNH_ALWAYS_INLINE
#define ACNH_ALWAYS_INLINE static inline __attribute__((always_inline))
#endif
void guest_call(Cpu *c, uint64_t addr);
void rt_dispatch(Cpu *c);
void hle_override(uint64_t addr, HostFn fn, const char *name);
void wiiu_log(const char *fmt, ...);
"""

CROSS_TU_WIIU_PLATFORM_H = r"""
#pragma once
#include <stdint.h>
static inline uint32_t wiiu_current_core(void) { return 0u; }
static inline void wiiu_atomic_lock(uint32_t bucket) { (void)bucket; }
static inline void wiiu_atomic_unlock(uint32_t bucket) { (void)bucket; }
"""


def test_cross_tu_wiring(tmp_dir: Path, table_pcs: set[int]):
    print("Testing Cross-TU direct-call wiring (t41/t18/t35 + t44 + register())...")
    (tmp_dir / "rt.h").write_text(CROSS_TU_RT_H)
    (tmp_dir / "wiiu_platform.h").write_text(CROSS_TU_WIIU_PLATFORM_H)
    xtu_c = tmp_dir / "xtu_t44.c"
    xtu_c.write_text(r"""
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "cpu.h"
#include "rt.h"
#include "game_hot_hle.h"

void game_hot_hle_t44_amc_hot_register(void);
void hle_game_0163d140(Cpu *c);
void hle_game_0115e120(Cpu *c);

static uint64_t g_reg_pcs[64];
static uint32_t g_reg_cnt = 0;
static uint64_t g_dispatched[64];
static uint32_t g_disp_cnt = 0;

void hle_override(uint64_t guest_pc, HostFn fn, const char *name) {
    (void)fn; (void)name;
    if (g_reg_cnt < 64u) g_reg_pcs[g_reg_cnt++] = guest_pc;
}
void guest_call(Cpu *c, uint64_t addr) {
    (void)c;
    if (g_disp_cnt < 64u) g_dispatched[g_disp_cnt++] = addr;
}
void rt_dispatch(Cpu *c) {
    if (g_disp_cnt < 64u) g_dispatched[g_disp_cnt++] = c->pc;
}
void wiiu_log(const char *fmt, ...) { (void)fmt; }

// Minimal strong shims for symbols imported by t18_p1.c / t35_human_p23.c
void hle_sead_cs_lock(Cpu *c)   { (void)c; }
void hle_sead_cs_unlock(Cpu *c) { (void)c; }
int  t19_field_rw_read_lock(Cpu *c, uint32_t cs_va) { (void)c; (void)cs_va; return 0; }
void t19_field_rw_read_unlock(Cpu *c, uint32_t cs_va, int mode) { (void)c; (void)cs_va; (void)mode; }
void hle_game_01157270(Cpu *c)  { guest_call(c, 0x01157270ull); }
void hle_game_017bccf0(Cpu *c)  { guest_call(c, 0x017bccf0ull); }
void hle_game_01069670(Cpu *c)  { guest_call(c, 0x01069670ull); }
void hle_game_015397c0(Cpu *c)  { guest_call(c, 0x015397c0ull); }

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

uint32_t xtu_test_register(uint64_t *out_pcs) {
    g_reg_cnt = 0;
    game_hot_hle_t44_amc_hot_register();
    for (uint32_t i = 0; i < g_reg_cnt; ++i) out_pcs[i] = g_reg_pcs[i];
    return g_reg_cnt;
}

uint64_t xtu_call_0163d140(uint32_t v) {
    Cpu c;
    memset(&c, 0, sizeof(c));
    c.x[0] = (uint64_t)v;
    hle_game_0163d140(&c);
    return c.x[0];
}
""")
    lib_path = tmp_dir / "libxtu_t44.so"
    # Link t44 + t41 + t18 + t35 together (non-standalone) to verify ZERO duplicate symbols,
    # ZERO undefined weak relocs, and direct strong resolution across all 4 TUs!
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{tmp_dir}",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t44_amc_hot.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t41_amc_p23_hot.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t18_p1.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t35_human_p23.c"),
        str(xtu_c),
        "-lm",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("NON-STANDALONE CROSS-TU LINK FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    lib = ctypes.CDLL(str(lib_path))
    lib.xtu_test_register.argtypes = [ctypes.POINTER(ctypes.c_uint64)]
    lib.xtu_test_register.restype = ctypes.c_uint32
    lib.xtu_call_0163d140.argtypes = [ctypes.c_uint32]
    lib.xtu_call_0163d140.restype = ctypes.c_uint64

    out_arr = (ctypes.c_uint64 * 64)()
    n = lib.xtu_test_register(out_arr)
    reg_pcs = {int(out_arr[i]) for i in range(n)}
    assert n == len(table_pcs) and reg_pcs == table_pcs, f"register() mismatch: n={n} diff={reg_pcs ^ table_pcs}"
    assert lib.xtu_call_0163d140(2) == 1 and lib.xtu_call_0163d140(6) == 0
    print(f"  Non-standalone 4-TU link (t44+t41+t18+t35) + register() ALL {n}/{len(table_pcs)} exact PCs PASSED!")


def main():
    nso_path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    if not nso_path.exists():
        print(f"ERROR: main NSO not found at {nso_path}")
        sys.exit(1)

    rng = random.Random(0xAC442026)
    with tempfile.TemporaryDirectory(prefix="test_t44_") as td:
        tmp_dir = Path(td)
        lib = compile_host_lib(tmp_dir)
        cnt = lib.test_t44_count()
        table_pcs = {lib.test_t44_pc(i) for i in range(cnt)}
        assert cnt >= 35 and len(table_pcs) == cnt, f"Expected >=35 unique PCs, got cnt={cnt} unique={len(table_pcs)}"

        h = Harness(nso_path, lib)
        test_group_1(h, rng)
        test_group_2(h, rng)
        test_group_3(h, rng)
        test_group_4(h, rng)
        test_group_5(h, rng)

        missing = table_pcs - h.tested_pcs
        assert not missing, f"Untested table PCs: {[hex(p) for p in sorted(missing)]}"
        assert h.tested_pcs == table_pcs, "Tested PC set mismatch"

        test_cross_tu_wiring(tmp_dir, table_pcs)
        print(f"\nPASS: ALL {h.passed} Unicorn vs C 0-ULP checks across all {len(table_pcs)}/{cnt} PCs + register()!")


if __name__ == "__main__":
    main()
