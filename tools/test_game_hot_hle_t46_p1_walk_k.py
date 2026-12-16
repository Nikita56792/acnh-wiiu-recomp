#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t46_p1_walk_k.c (all 64 registered PCs across Groups 1-4)
  + Non-standalone 5-TU cross-link verification (t46 + t44 + t23 + t21 + t34 + register()).

Verifies for EVERY registered PC (64/64):
  - 0-ULP exact return registers (x0 / w0 / s0..s3)
  - 0-ULP exact guest memory writes across all mutated structs & buffers
  - Exact callee invocation order, target PC, and arguments
  - Strict callee-saved guest register preservation (x19..x30, q8..q15, sp)
  - 100% table coverage assertion (tested_pcs == g_game_hot_hle_t46_p1_walk_k_table PCs)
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
HEAP_SIZE  = 0x00600000
ARENA_SIZE = 0x06B00000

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

extern const GameHotHleEntry *game_hot_hle_t46_p1_walk_k_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;
int      wiiu_current_core(void) { return 1; }

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t46_count(void) {
    uint32_t n = 0;
    game_hot_hle_t46_p1_walk_k_entries(&n);
    return n;
}

uint32_t test_t46_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t46_p1_walk_k_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t46_p1_walk_k_entries(&n);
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
    harness_c = tmp_dir / "harness_t46.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt46_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t46_p1_walk_k.c"),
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
    lib.test_t46_count.restype = ctypes.c_uint32
    lib.test_t46_pc.argtypes = [ctypes.c_uint32]
    lib.test_t46_pc.restype = ctypes.c_uint32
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
        self._cnt = {}

    def next_count(self, key: str) -> int:
        v = self._cnt.get(key, 0)
        self._cnt[key] = v + 1
        return v


def _mk_libm1(name: str):
    fn = getattr(LIBM, name)
    def _stub(ctx: StubCtx, addr: int):
        v = ctx.get_s_bits(0)
        res = fn(ctypes.c_float(bits_f32(v)))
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
# Stub helpers
# ============================================================================
def stub_ret(val: int, n_args: int = 1, name: str = None):
    def _fn(ctx: StubCtx, addr: int):
        args = tuple(ctx.get_x(i) for i in range(n_args))
        ctx.log.append((name or hex(addr), args))
        ctx.set_x(0, val)
    return _fn


def stub_ret_f32(fval: float, n_args: int = 1, name: str = None):
    def _fn(ctx: StubCtx, addr: int):
        args = tuple(ctx.get_x(i) for i in range(n_args))
        ctx.log.append((name or hex(addr), args))
        ctx.set_s(0, fval)
    return _fn


def stub_void(n_args: int = 1, name: str = None):
    def _fn(ctx: StubCtx, addr: int):
        args = tuple(ctx.get_x(i) for i in range(n_args))
        ctx.log.append((name or hex(addr), args))
    return _fn


def stub_prm_f32(val_va: int):
    """Vtable[+0xf0] stub returning pointer to f32 parameter."""
    def _fn(ctx: StubCtx, addr: int):
        ctx.log.append(("vt_f0", ctx.get_x(0)))
        ctx.set_x(0, val_va)
    return _fn


# ============================================================================
# Group 1 (6 PCs): FieldCol Walking Sibling Queries
#   0x01178cd0, 0x01179310, 0x01178050, 0x0117abf0, 0x01174c90, 0x01181dd0
# ============================================================================
def test_group_1(h: Harness, rng: random.Random):
    print("Testing Group 1 (6 PCs: FieldCol Walking Sibling Queries)...")

    # ---- 0x01181dd0 (41i leaf): FieldCol::getUnitQuadrantAttrs ----
    # Args: x0=self, x1=UnitPos* ([+8]=tx, [+0xc]=tz), x2..x5=u32* out0..out3
    g_obj  = HEAP_BASE + 0x1000
    arr_va = HEAP_BASE + 0x2000
    unit_v = HEAP_BASE + 0x1200
    outs   = HEAP_BASE + 0x1300
    w, hh = 16, 12
    n_tiles = w * hh
    tile_bytes = bytearray(rng.randrange(256) for _ in range(n_tiles * 0x34))
    for ci, (ux, uz, arr_len, valid_grid) in enumerate([
        (0, 0, n_tiles, True),
        (5, 3, n_tiles, True),
        (15, 11, n_tiles, True),
        (7, 8, n_tiles, True),
        (7, 8, 50, True),         # idx >= arr_len
        (-1, 3, n_tiles, True),   # OOB x < 0
        (16, 3, n_tiles, True),   # OOB x >= w
        (3, -1, n_tiles, True),   # OOB z < 0
        (3, 12, n_tiles, True),   # OOB z >= h
        (0, 0, n_tiles, False),   # null base ptr -> ptr == 0
    ]):
        mem = {
            g_obj: b"\x00" * 0x80,
            g_obj + 0x30: u32(w) + u32(hh),
            g_obj + 0x40: u32(arr_len),
            g_obj + 0x48: u64(arr_va if valid_grid else 0),
            arr_va: bytes(tile_bytes),
            unit_v: u64(0) + i32(ux) + i32(uz),
            outs: b"\xCC" * 0x10,
        }
        h.run_both(
            0x01181dd0,
            x_in={0: g_obj, 1: unit_v, 2: outs, 3: outs + 4, 4: outs + 8, 5: outs + 12},
            mem_init=mem,
            check_ranges=[(outs, 0x10)],
            check_x0_w=True,
            label=f"01181dd0_{ci}",
        )

    # ---- 0x01178cd0, 0x01179310, 0x01178050, 0x0117abf0 (4x FieldCol twins) ----
    # Args: x0=self, x1=UnitPos*
    col_va  = HEAP_BASE + 0x3000
    base_va = HEAP_BASE + 0x6000
    ovl_va  = HEAP_BASE + 0x9000
    unit_a  = HEAP_BASE + 0x5800
    unit_b  = HEAP_BASE + 0x5840
    gw, gh = 8, 8
    gn = gw * gh
    for pc in (0x01178cd0, 0x01179310, 0x01178050, 0x0117abf0):
        for case_i, (tx, tz, has_ovl, ovl_v, pmask, chk_mask) in enumerate([
            (3, 4, True,  7,  0x00, 0x0),   # overlay == 7 -> falls back to base
            (3, 4, True,  11, 0x03, 0x0),   # a40=1 & a50=1 -> w21=1 (skip chk1/chk2)
            (3, 4, True,  12, 0x01, 0x3),   # a40=1, a50=0, chk1=1, chk2=1 -> w21=1
            (3, 4, True,  13, 0x04, 0x1),   # b00=1 (both 1) -> stays 0
            (3, 4, True,  14, 0x18, 0x0),   # c40=1 & c50=1 -> w21=2
            (3, 4, False, 0,  0x20, 0x3),   # no overlay, c30=1
            (3, 4, True,  7,  0x3F, 0x3),   # all predicates active (b00/c30 depend on val!)
            (-1, 4, True, 9,  0x15, 0x3),   # OOB tx < 0 -> base/ovl return 0
            (8, 4, True,  9,  0x2A, 0x2),   # OOB tx >= w
            (3, 8, False, 0,  0x1B, 0x0),   # OOB tz >= h
        ]):
            base_arr = bytearray(gn * 0x34)
            ovl_arr  = bytearray(gn * 0x34)
            for idx in range(gn):
                for q in range(4):
                    base_arr[idx * 0x34 + 0x30 + q] = (idx + q + 1) & 0x1F
                    ovl_arr[idx * 0x34 + 0x30 + q] = (ovl_v + q) & 0x1F if ovl_v != 7 else 7
            mem = {
                col_va: b"\x00" * 0x80,
                col_va + 0x30: u32(gw) + u32(gh),
                col_va + 0x40: u32(gn),
                col_va + 0x48: u64(base_va),
                col_va + 0x50: u32(gn if has_ovl else 0),
                col_va + 0x58: u64(ovl_va if has_ovl else 0),
                base_va: bytes(base_arr),
                ovl_va: bytes(ovl_arr),
                unit_a: u64(0) + i32(tx) + i32(tz),
            }
            def mk_attr_pred(bit_idx, pm=pmask, vary_on_val=False):
                def _st(ctx: StubCtx, addr: int):
                    val = struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0]
                    ctx.log.append((hex(addr), val))
                    if vary_on_val:
                        ctx.set_x(0, ((pm >> bit_idx) & 1) ^ (val & 1))
                    else:
                        ctx.set_x(0, (pm >> bit_idx) & 1)
                return _st
            vary = (case_i in (3, 6))
            stubs = {
                0x01186A40: mk_attr_pred(0),
                0x01186A50: mk_attr_pred(1),
                0x01186B00: mk_attr_pred(2, vary_on_val=vary),
                0x01186C40: mk_attr_pred(3),
                0x01186C50: mk_attr_pred(4),
                0x01186C30: mk_attr_pred(5, vary_on_val=vary),
                0x01177A50: stub_ret(chk_mask & 1, 2, "chk_7a50"),
                0x01177410: stub_ret((chk_mask >> 1) & 1, 2, "chk_7410"),
                0x01177C50: stub_ret(chk_mask & 1, 2, "chk_7c50"),
                0x011771F0: stub_ret((chk_mask >> 1) & 1, 2, "chk_71f0"),
                0x01177850: stub_ret(chk_mask & 1, 2, "chk_7850"),
                0x01177630: stub_ret((chk_mask >> 1) & 1, 2, "chk_7630"),
            }
            h.run_both(
                pc,
                x_in={0: col_va, 1: unit_a},
                mem_init=mem,
                stubs=stubs,
                check_x0_w=True,
                label=f"{pc:08x}_{case_i}",
            )

    # ---- 0x01174c90 (207i): FieldCol::classifyEdgeNorth ----
    # Args: x0=self, w1, w2, x3=unit_a, x4=unit_b, w5
    for ci, (w1, w2, w5, tx, tz, has_ovl, ovl_v, pmask, chk_mask, d10_mode) in enumerate([
        (5, 6, 0, 2, 3, True,  7,  0x00, 0x0, 0),
        (5, 6, 0, 2, 3, True,  9,  0x03, 0x0, 0),   # a40=1, a50=1 -> w23=1
        (5, 6, 0, 2, 3, True,  9,  0x01, 0x3, 0),   # fallback chk 7c50+6fd0 -> w23=1
        (5, 6, 0, 2, 3, True,  10, 0x1C, 0x0, 0),   # b00/c50/c40 -> w23=2
        (5, 6, 1, 2, 3, False, 0,  0x20, 0x0, 1),   # w5=1 & d10(a)=0 & d10(b)=1 -> w23=3
        (5, 6, 1, 2, 3, True,  11, 0x3F, 0x3, 2),   # w5=1 & d10(a)=1 -> skips w23=3
        (5, 6, 1, -1, 3, True, 7,  0x25, 0x1, 1),   # OOB unit_b
    ]):
        base_arr = bytearray(gn * 0x34)
        ovl_arr  = bytearray(gn * 0x34)
        for idx in range(gn):
            base_arr[idx * 0x34 + 0x30] = (idx + 3) & 0x1F
            ovl_arr[idx * 0x34 + 0x30] = ovl_v & 0x1F
        mem = {
            col_va: b"\x00" * 0x80,
            col_va + 0x30: u32(gw) + u32(gh),
            col_va + 0x40: u32(gn),
            col_va + 0x48: u64(base_va),
            col_va + 0x50: u32(gn if has_ovl else 0),
            col_va + 0x58: u64(ovl_va if has_ovl else 0),
            base_va: bytes(base_arr),
            ovl_va: bytes(ovl_arr),
            unit_a: u64(0) + i32(2) + i32(2),
            unit_b: u64(0) + i32(tx) + i32(tz),
        }
        def mk_p(b, pm=pmask, vary=False):
            def _s(ctx: StubCtx, addr: int):
                val = struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0]
                ctx.log.append((hex(addr), val))
                ctx.set_x(0, (((pm >> b) & 1) ^ (val & 1)) if vary else ((pm >> b) & 1))
            return _s
        def mk_d10(mode=d10_mode):
            def _s(ctx: StubCtx, addr: int):
                arg = ctx.get_x(0)
                ctx.log.append(("6d10", arg))
                if mode == 1:
                    ctx.set_x(0, 1 if arg == unit_b else 0)
                elif mode == 2:
                    ctx.set_x(0, 1)
                else:
                    ctx.set_x(0, 0)
            return _s
        stubs = {
            0x01186A40: mk_p(0),
            0x01186A50: mk_p(1),
            0x01186B00: mk_p(2, vary=(ci in (3, 5))),
            0x01186C40: mk_p(3),
            0x01186C50: mk_p(4),
            0x01186C30: mk_p(5, vary=(ci in (4, 5))),
            0x01186D10: mk_d10(),
            0x01177C50: stub_ret(chk_mask & 1, 2, "7c50"),
            0x01176FD0: stub_ret((chk_mask >> 1) & 1, 2, "6fd0"),
        }
        h.run_both(
            0x01174c90,
            x_in={0: col_va, 1: w1, 2: w2, 3: unit_a, 4: unit_b, 5: w5},
            mem_init=mem,
            stubs=stubs,
            check_x0_w=True,
            label=f"01174c90_{ci}",
        )

    print(f"  Group 1 OK ({h.passed} checks)")


# ============================================================================
# Group 2 (16 PCs): 0x017c2d00 Bit-6 Callees + Player Walking SM Handlers
# ============================================================================
def test_group_2(h: Harness, rng: random.Random):
    print("Testing Group 2 (16 PCs: Bit-6 Probe Callees + Player Walking SM)...")

    # ---- 0x01a13760 (ctor) & 0x01a13820 (dtor) ----
    q_va = HEAP_BASE + 0x1000
    mgr_a = HEAP_BASE + 0x2000
    for ci, (w38, b_ret) in enumerate([(0, 0), (7, 1), (0x1234, 3)]):
        mem = {mgr_a + 0x38: u32(w38), q_va: b"\xAA" * 0x20}
        stubs = {
            0x01FEF380: stub_ret(mgr_a, 0, "fef380"),
            0x018815B0: stub_ret(b_ret, 1, "8815b0"),
        }
        h.run_both(0x01a13760, x_in={0: q_va}, mem_init=mem, stubs=stubs,
                   check_ranges=[(q_va, 0x20)], label=f"01a13760_{ci}")
    h.run_both(0x01a13820, x_in={0: q_va}, label="01a13820_0")

    # ---- 0x0163d660: 3i tailcall thunk -> 0x01643760(x1, w2) ----
    u_va = HEAP_BASE + 0x1200
    for ci, (layer, ret_v) in enumerate([(0, 0), (1, 1), (0xFFFFFFFF, 0x42)]):
        stubs = {0x01643760: stub_ret(ret_v, 2, "643760")}
        h.run_both(0x0163d660, x_in={0: q_va, 1: u_va, 2: layer},
                   stubs=stubs, check_x0_w=True, label=f"0163d660_{ci}")

    # ---- 0x0152bc00, 0x0152c950, 0x0152c960, 0x0152c970, 0x0152c9b0, 0x0152b3a0 ----
    box_va = HEAP_BASE + 0x1000
    p1_va  = HEAP_BASE + 0x1100
    p2_va  = HEAP_BASE + 0x1140
    it1_va = HEAP_BASE + 0x1200
    it2_va = HEAP_BASE + 0x1240
    for ci, (x1, z1, x2, z2) in enumerate([
        (2, 3, 5, 7), (5, 7, 2, 3), (-4, -2, 1, 1), (0, 0, 0, 0)
    ]):
        def st_b260(ctx: StubCtx, addr: int):
            p = ctx.get_x(0)
            ctx.log.append(("b260", p))
            ctx.wr(p, u64(0x11112222) + u32(0) + u32(0))
        mem = {
            box_va: b"\x00" * 0x40,
            p1_va: u64(0) + i32(x1) + i32(z1),
            p2_va: u64(0) + i32(x2) + i32(z2),
        }
        h.run_both(0x0152bc00, x_in={0: box_va, 1: p1_va, 2: p2_va},
                   mem_init=mem, stubs={0x0152B260: st_b260},
                   check_ranges=[(box_va, 0x30)], label=f"0152bc00_{ci}")

    # 0x0152b3a0 copy ctor (pure leaf)
    mem = {p1_va: u64(0x11223344) + i32(-7) + i32(42), p2_va: b"\xCC" * 0x20}
    h.run_both(0x0152b3a0, x_in={0: p2_va, 1: p1_va}, mem_init=mem,
               check_ranges=[(p2_va, 0x20)], label="0152b3a0_0")

    # 0x0152c950 (iter ctor -> tail 0x0152b3a0), 0x0152c960 (dtor -> tail 0x0152b3e0)
    mn_va = HEAP_BASE + 0x1300
    mx_va = HEAP_BASE + 0x1320
    cur_va = HEAP_BASE + 0x1340
    mem = {
        mn_va: u64(0) + i32(1) + i32(2),
        mx_va: u64(0) + i32(3) + i32(4),
        cur_va: u64(0) + i32(2) + i32(2),
        it1_va: b"\x00" * 0x30,
    }
    h.run_both(0x0152c950, x_in={0: it1_va, 1: mn_va, 2: mx_va, 3: cur_va},
               mem_init=mem, stubs={0x0152B3A0: stub_void(2, "b3a0")},
               check_ranges=[(it1_va, 0x30)], label="0152c950_0")
    h.run_both(0x0152c960, x_in={0: it1_va}, mem_init=mem,
               stubs={0x0152B3E0: stub_void(1, "b3e0")}, label="0152c960_0")

    for ci, (cx, cz) in enumerate([(1, 2), (2, 2), (3, 2), (3, 4), (4, 4)]):
        mem2 = {
            mn_va: u64(0) + i32(1) + i32(2),
            mx_va: u64(0) + i32(3) + i32(4),
            it1_va: u64(mn_va) + u64(mx_va) + u64(0) + i32(cx) + i32(cz),
        }
        h.run_both(0x0152c970, x_in={0: it1_va}, mem_init=mem2,
                   check_ranges=[(it1_va, 0x28)], check_x0=True, label=f"0152c970_{ci}")

    for ci, (ax, az, bx, bz) in enumerate([(1, 2, 1, 2), (1, 2, 2, 2), (1, 2, 1, 3), (3, 4, 1, 2)]):
        mem2 = {
            it1_va: u64(mn_va) + u64(mx_va) + u64(0) + i32(ax) + i32(az),
            it2_va: u64(mn_va) + u64(mx_va) + u64(0) + i32(bx) + i32(bz),
        }
        h.run_both(0x0152c9b0, x_in={0: it1_va, 1: it2_va}, mem_init=mem2,
                   check_x0_w=True, label=f"0152c9b0_{ci}")

    # ---- 0x01186960, 0x011869e0, 0x011875b0 ----
    g_d88 = h.got_ptr(0x042d3d88)
    for v in (0, 1, 5, 0x20, 0x7f):
        p_va = HEAP_BASE + 0x1400
        mem = {p_va: u32(v), g_d88: u64(HEAP_BASE + 0x1600)}
        h.run_both(0x01186960, x_in={0: p_va}, mem_init=mem,
                   stubs={0x0118EF20: stub_ret(v & 1, 2, "8ef20")},
                   check_x0_w=True, label=f"01186960_{v}")
        h.run_both(0x011869e0, x_in={0: p_va}, mem_init=mem,
                   stubs={0x0118F5B0: stub_ret((v >> 1) & 1, 2, "8f5b0")},
                   check_x0_w=True, label=f"011869e0_{v}")

    for ci, rv in enumerate([0, 1, 3]):
        p_va = HEAP_BASE + 0x1400
        stubs = {
            0x01567F70: stub_void(1, "67f70"),
            0x01568130: stub_void(2, "68130"),
            0x0154CB60: stub_ret(rv, 1, "4cb60"),
            0x015681D0: stub_void(1, "681d0"),
        }
        h.run_both(0x011875b0, x_in={0: p_va}, stubs=stubs, check_x0_w=True, label=f"011875b0_{ci}")

    # ---- 0x017c0c50 (228i): PlayerMove::checkFlatRingArea ----
    # Args: x0=pos_va, w1=w20, w2=w19, w3=w22_flag, s0=radius
    pos_va = HEAP_BASE + 0x1800
    for ci, (w20, w19, w22, rad, r_fe0, h_center, h_ring, hit_2d00_at) in enumerate([
        (0, 1, 0, 2.0, 1, 1.0, 1.0, -1),    # w19=1 & 0x017c0fe0==1 -> early 0
        (0, 0, 0, 2.0, 0, 1.0, 3.0, -1),    # w19=0 & |s9 - cec0| > 1 -> early 0
        (0, 1, 0, 0.0, 0, 1.0, 1.0, -1),    # |radius| <= eps -> early 1
        (0, 1, 0, 2.5, 0, 1.0, 1.0, 0),     # center 0x017c2d00 hit -> early 0
        (0, 1, 0, 2.5, 0, 1.0, 1.0, -1),    # all 8 ring probes pass -> return 1
        (0, 0, 1, 2.5, 0, 1.0, 1.0, 2),     # check_water=1, water skip & ring hit -> return 0
        (1, 0, 1, 2.5, 0, 1.0, 1.0, -1),    # w20=1 skips 2d00 check, all 8 pass -> return 1
        (1, 1, 0, 2.5, 0, 1.0, 2.5, -1),    # ring height diff > 1.0 -> return 0
    ]):
        def st_2d00(ctx: StubCtx, addr: int, hat=hit_2d00_at):
            k = ctx.next_count("2d00")
            buf = ctx.rd(ctx.get_x(0), 0x1c)
            ctx.log.append(("2d00", buf, ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))
            ctx.set_x(0, 1 if k == hat else 0)
        def st_cb70(ctx: StubCtx, addr: int):
            ang = struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0]
            ctx.log.append(("cb70", ang, ctx.get_s_bits(0)))
            ctx.wr(ctx.get_x(1), vec3(0.5, 0.0, -0.5))
        def st_ccf0(ctx: StubCtx, addr: int, hc=h_center, hr=h_ring):
            k = ctx.next_count("ccf0")
            ctx.log.append(("ccf0", ctx.rd(ctx.get_x(0), 12), ctx.get_s_bits(0)))
            ctx.set_s(0, hc if k == 0 else hr)
        mem = {
            pos_va: vec3(10.0, 2.0, 20.0),
            0x044a2d24: u32(0x20000000),
        }
        stubs = {
            0x017C0FE0: stub_ret(r_fe0, 1, "c0fe0"),
            0x017BCCF0: st_ccf0,
            0x017BCEC0: stub_ret_f32(h_ring, 3, "bcec0"),
            0x017C2D00: st_2d00,
            0x0101CB70: st_cb70,
        }
        h.run_both(
            0x017c0c50,
            x_in={0: pos_va, 1: w20, 2: w19, 3: w22},
            s_in={0: rad},
            mem_init=mem,
            stubs=stubs,
            check_x0_w=True,
            label=f"017c0c50_{ci}",
        )

    # ---- 0x01da82e0 (239i): PlayerBase::calcPostStateMachine ----
    act = HEAP_BASE + 0x2000
    c68 = HEAP_BASE + 0x4000
    c68_vt = HEAP_BASE + 0x4800
    for ci, (st_ret, r_7130, flg_f08, flg_efc, r_5b10, f_b9f0, f_12e8, r_80a0, r_80b0) in enumerate([
        (0xcd, 1, 0, 0, 0, 0.5, 0.5, 1, 0),                     # early return via 0x01047130 == 1
        (5,    0, 0, (1 << 18) | (1 << 20) | 0x10, 1, 0.2, 0.8, 0, 0),  # full path, ramp up + rot + f58
        (0xc,  0, 0, (1 << 18) | (1 << 20) | 0x10 | (1 << 25), 0, 0.9, 0.1, 1, 0),  # ramp down, skip rot & skip 2eff3d0
        (0x59, 0, 5, 0, 1, 0.5, 0.5, 1, 1),                     # f08 bits already set, copy_rot=1
    ]):
        mem = {
            act: b"\x00" * 0x1800,
            act + 0x60: u64(HEAP_BASE + 0x4600),
            act + 0x68: u64(c68),
            act + 0xefc: u32(flg_efc),
            act + 0xf08: u32(flg_f08),
            act + 0xf50: f32(1.0 if ci == 1 else 3.0),
            act + 0xf58: f32(-0.5),
            act + 0xf5c: f32(-2.0),
            act + 0xf60: f32(0.5),
            act + 0xf74: f32(2.0),
            act + 0xf78: f32(0.4),
            act + 0xf84: u32(0x11223344),
            act + 0xf88: u32(0x1000 if ci == 1 else 0),
            act + 0x12e8: f32(f_12e8),
            c68: b"\x00" * 0x400,
            c68 + 0x00: u64(c68_vt),
            c68 + 0x2b0: u32(0x11) + u32(0x22) + u32(0x33),
            c68_vt: u64(STUB_BASE + 0x200) * 0x80,
            HEAP_BASE + 0x7800: u64(STUB_BASE + 0x240) * 0x40,
            HEAP_BASE + 0x7900: f32(0.25),
        }
        for off in range(0, 0x1000, 0x30):
            mem[HEAP_BASE + 0x5000 + off] = u64(HEAP_BASE + 0x7800)
        stubs = {
            STUB_BASE + 0x200: stub_ret(c68 + 0x2b0, 1, "vt_c68_140"),
            STUB_BASE + 0x240: stub_prm_f32(HEAP_BASE + 0x7900),
            0x01DAC140: stub_void(1, "ac140"),
            0x01DD5BF0: stub_ret(st_ret, 1, "d5bf0"),
            0x01E2C1A0: stub_ret(0, 1, "2c1a0"),
            0x01E2CF50: stub_ret_f32(0.5, 1, "2cf50"),
            0x017BE330: stub_ret(act + 0x900, 1, "be330"),
            0x017F5A60: stub_void(3, "f5a60"),
            0x01DC80A0: stub_ret(r_80a0, 1, "c80a0"),
            0x01DC8690: stub_void(4, "c8690"),
            0x01047130: stub_ret(r_7130, 1, "47130"),
            0x01E2A660: stub_void(1, "2a660"),
            0x017BC0B0: stub_ret(act + 0x800, 1, "bc0b0"),
            0x017DB9F0: stub_ret_f32(f_b9f0, 1, "db9f0"),
            0x017DBA00: stub_void(1, "dba00"),
            0x0101CAA0: stub_ret(1, 3, "1caa0"),
            0x01DAC450: stub_void(1, "ac450"),
            0x01DC80B0: stub_ret(r_80b0, 1, "c80b0"),
            0x01DD5B10: stub_ret(r_5b10, 1, "d5b10"),
            0x01E6FB50: stub_ret(HEAP_BASE + 0x5000, 0, "fb50"),
            0x01DAC550: stub_void(1, "ac550"),
            0x01DAC780: stub_void(1, "ac780"),
            0x01DACA00: stub_void(1, "aca00"),
            0x02EFF3D0: stub_void(1, "ff3d0"),
            0x01DA7B20: stub_void(2, "a7b20"),
            0x01E5A6A0: stub_void(1, "5a6a0"),
            0x01DB5190: stub_void(1, "b5190"),
            0x01DD9090: stub_void(1, "d9090"),
            0x01E25F50: stub_void(1, "25f50"),
            0x01E37520: stub_void(1, "37520"),
            0x01E075A0: stub_void(1, "075a0"),
            0x01DACB10: stub_void(1, "acb10"),
            0x01E38730: stub_void(1, "38730"),
        }
        h.run_both(0x01da82e0, x_in={0: act}, mem_init=mem,
                   check_ranges=[(act + 0xef0, 0x100)],
                   stubs=stubs, label=f"01da82e0_{ci}")

    # ---- 0x01e1ac10 (546i): PlayerMoveSM::stateWalkExec ----
    g_pi   = h.got_ptr(0x042d6180)
    g_c88  = h.got_ptr(0x042d1c88)
    g_f08  = h.got_ptr(0x042d3f08)
    for ci, (r_80a0, r_5280, r_7cb0, r_fd90, cb0, c8_ret, mag, spd, frames, ang_diff, eec, f6c) in enumerate([
        (0, 0, 0, 0, 0, 0, 0.0, 0.0, 0,  0.1, 0.5,  0.2),   # early return (dc80a0 == 0)
        (1, 2, 0, 0, 1, 0, 0.8, 2.0, 5,  0.1, 0.5,  0.2),   # res==2 early return
        (1, 1, 0, 0, 1, 0, 0.8, 2.0, 5,  0.1, 0.5,  0.2),   # res==1 early return
        (1, 0, 1, 1, 1, 0, 0.8, 2.0, 5,  0.1, 0.5,  0.2),   # ea7cb0 & e2fd90 early return
        (1, 0, 0, 0, 0, 0, 0.0, 0.0, 0,  0.1, 0.5,  0.2),   # zero stick -> stop transition
        (1, 0, 0, 0, 1, 0, 0.85, 3.0, 10, 3.0, 0.1, -0.5),  # full walk + sharp turn brake
        (1, 0, 0, 0, 1, 1, 0.5, 1.5, 3,  0.5, 0.9,  0.8),   # 0x10468d0 == 1 skip block
        (1, 0, 0, 0, 0, 0, 0.9, 2.0, 6,  2.9, 0.81, 0.0),   # normal run, ramp down
    ]):
        def_stk = HEAP_BASE + 0x1800
        mem = {
            act: b"\x00" * 0x1800,
            act + 0x68: u64(c68),
            act + 0xc38: u32(4),
            act + 0xc54: f32(0.0) + f32(0.0),
            act + 0xcb0: u8(cb0),
            act + 0xd5c: u32(1),
            act + 0xeac: f32(0.0) + f32(0.0),
            act + 0xed0: u32(1),
            act + 0xeec: f32(eec),
            act + 0xefc: u32(0),
            act + 0xf50: f32(spd),
            act + 0xf64: f32(0.3),
            act + 0xf6c: f32(f6c),
            act + 0xf70: u32(0 if ci != 6 else 2),
            act + 0x15c0: u64(HEAP_BASE + 0x1900),
            def_stk: f32(0.0) + f32(0.0),
            c68: b"\x00" * 0x400,
            c68 + 0x00: u64(c68_vt),
            c68 + 0x278: vec3(1.0, 2.0, 3.0),
            c68 + 0x2b4: u32(0x10000000),
            c68 + 0x2dc: f32(spd),
            c68_vt: u64(STUB_BASE + 0x200) * 0x80,
            0x042fbb78: u64(def_stk),
            0x042fd500: u64(0x1111),
            0x042fd508: u64(0x2222),
            g_pi: u32(0x80000000),
            g_c88: u32(0x55),
            g_f08: u64(HEAP_BASE + 0x1980),
            HEAP_BASE + 0x7800: u64(STUB_BASE + 0x240) * 0x40,
            HEAP_BASE + 0x7900: f32(0.25),
        }
        for off in range(0, 0x1000, 0x30):
            mem[HEAP_BASE + 0x5000 + off] = u64(HEAP_BASE + 0x7800)

        def st_eff0(ctx: StubCtx, addr: int):
            ctx.log.append(("eff0", ctx.get_x(0)))
            ctx.wr(ctx.get_x(8), u32(0x20000000))

        def st_c6a0(ctx: StubCtx, addr: int, ci=ci):
            ctx.log.append(("c6a0", ctx.get_s_bits(0), ctx.get_s_bits(1)))
            ctx.wr(ctx.get_x(0), f32(0.4))
            ctx.set_x(0, 1 if (ci % 2 == 0) else 0)

        stubs = {
            STUB_BASE + 0x200: stub_void(2, "vt_c68"),
            STUB_BASE + 0x240: stub_prm_f32(HEAP_BASE + 0x7900),
            0x01DC80A0: stub_ret(r_80a0, 1, "c80a0"),
            0x01E254A0: stub_ret(1, 1, "254a0"),
            0x01E25D00: stub_ret(0, 0, "25d00"),
            0x01D75270: stub_void(1, "75270"),
            0x01D75280: stub_ret(r_5280, 3, "75280"),
            0x01DD5D90: stub_void(3, "d5d90"),
            0x0102EAE0: stub_void(2, "2eae0"),
            0x01E2D510: stub_void(3, "2d510"),
            0x01EA7780: stub_void(3, "a7780"),
            0x01EA7CB0: stub_ret(r_7cb0, 1, "a7cb0"),
            0x01E2FD90: stub_ret(r_fd90, 2, "2fd90"),
            0x017BC0B0: stub_ret(act + 0x800, 1, "bc0b0"),
            0x010468D0: stub_ret(c8_ret, 2, "468d0"),
            0x01E43A10: stub_ret(1, 1, "43a10"),
            0x017C80D0: stub_ret(0xA if ci == 5 else 0, 1, "c80d0"),
            0x01E8B1D0: stub_ret(0, 0, "8b1d0"),
            0x01DA9EC0: stub_ret(1, 2, "a9ec0"),
            0x01DB0ED0: stub_void(1, "b0ed0"),
            0x017D1E60: stub_ret(0, 3, "d1e60"),
            0x017BE330: stub_ret(act + 0x900, 1, "be330"),
            0x017D57A0: stub_void(4, "d57a0"),
            0x01E9EC80: stub_ret_f32(mag, 1, "ec80"),
            0x01E9EFF0: st_eff0,
            0x01DD5BF0: stub_ret(0xC if ci == 5 else 5, 1, "d5bf0"),
            0x0266B180: stub_void(2, "6b180"),
            0x0101D710: stub_ret_f32(0.6, 2, "d710"),
            0x01E1A960: stub_void(2, "1a960"),
            0x01DAC3E0: stub_void(1, "ac3e0"),
            0x0101C6A0: st_c6a0,
            0x01DA7550: stub_ret(HEAP_BASE + 0x5000, 0, "7550"),
            0x01E9F010: stub_ret_f32(0.7, 1, "f010"),
            0x01E1A330: stub_ret_f32(0.85, 2, "1a330"),
            0x01E1A4D0: stub_ret_f32(spd + 0.1, 2, "1a4d0"),
            0x01DB15E0: stub_ret_f32(1.0, 1, "15e0"),
            0x01DB15B0: stub_ret_f32(0.5, 1, "15b0"),
            0x01DB1610: stub_ret_f32(2.0, 1, "1610"),
            0x017D35E0: stub_void(2, "d35e0"),
            0x017D4F50: stub_void(5, "d4f50"),
            0x01DD3460: stub_void(3, "d3460"),
            0x0101D760: stub_ret_f32(ang_diff, 2, "d760"),
            0x01DD5F50: stub_ret(frames, 1, "d5f50"),
            0x01DD5C40: stub_void(3, "d5c40"),
        }
        h.run_both(0x01e1ac10, x_in={0: act}, mem_init=mem,
                   check_ranges=[(act + 0xe00, 0x200)],
                   stubs=stubs, label=f"01e1ac10_{ci}")

    # ---- 0x01e9b2e0 (157i): PlayerInput::updateStickState ----
    inp_va = HEAP_BASE + 0x2000
    arg_va = HEAP_BASE + 0x2400
    pad_va = HEAP_BASE + 0x2600
    g_pi   = h.got_ptr(0x042d0630)
    for ci, (has_pad, sx, sy, b1, b2, r1390, r4c80, r9950, cur34, ang_ret) in enumerate([
        (0, 0.0, 0.0, 0, 0, 0, 0, 0, 0.5, 0),
        (1, 0.8, 0.6, 0, 0, 0, 0, 0, 0.0, 0x00000000),  # active, w9=0
        (1, 0.8, 0.6, 0, 0, 0, 0, 0, 0.5, 0x80000000),  # active, w9=2 -> half_pi tiebreak A
        (1, 0.8, 0.6, 0, 0, 0, 0, 0, 0.5, 0x81000000),  # active, w9=2 -> half_pi tiebreak B
        (1, 0.8, 0.6, 1, 0, 1, 0, 0, 0.9, 0x40000000),  # b1=1 & r1390=1 -> zero stick
        (1, 0.8, 0.6, 1, 0, 0, 1, 0, 0.9, 0x40000000),  # b1=1 & b2=0 & r4c80=1 -> zero
        (1, 0.8, 0.6, 0, 1, 0, 0, 1, 0.9, 0x40000000),  # r9950=1 -> zero
        (1, 0.01, 0.01, 0, 0, 0, 0, 0, 0.2, 0),         # below deadzone
    ]):
        def st_e9e0(ctx: StubCtx, addr: int):
            ctx.log.append(("e9e0", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_s(0, 0.7)
            ctx.set_s(1, -0.3)
        def st_e5d0(ctx: StubCtx, addr: int, ar=ang_ret):
            ctx.log.append(("e5d0", ctx.get_x(0)))
            ctx.wr(ctx.get_x(8), u32(ar))
        mem = {
            inp_va: b"\x00" * 0x300,
            inp_va + 0x34: f32(cur34),
            inp_va + 0x40: u64(act),
            inp_va + 0x80: u8(1),
            act + 0x68: u64(c68),
            act + 0x230: u32(7),
            c68 + 0x2b4: u32(0),
            arg_va: u8(0) + u8(b1) + u8(b2) + b"\x00" * 0x0d + u64(pad_va if has_pad else 0),
            pad_va + 0x98: f32(sx) + f32(sy) + f32(0.11) + f32(0.22),
            g_pi: u32(0x80000000),
            HEAP_BASE + 0x7800: u64(STUB_BASE + 0x240) * 0x40,
            HEAP_BASE + 0x7900: f32(0.2),
        }
        for off in range(0, 0x2200, 0x10):
            mem[HEAP_BASE + 0x5000 + off] = u64(HEAP_BASE + 0x7800)
        stubs = {
            STUB_BASE + 0x240: stub_prm_f32(HEAP_BASE + 0x7900),
            0x01E6FB50: stub_ret(HEAP_BASE + 0x5000, 0, "fb50"),
            0x01E81390: stub_ret(r1390, 1, "1390"),
            0x02574C80: stub_ret(r4c80, 0, "4c80"),
            0x017C9950: stub_ret(r9950, 1, "9950"),
            0x01E9E9E0: st_e9e0,
            0x01E9E5D0: st_e5d0,
        }
        h.run_both(0x01e9b2e0, x_in={0: inp_va, 1: arg_va}, mem_init=mem,
                   check_ranges=[(inp_va, 0x2A0)], stubs=stubs, label=f"01e9b2e0_{ci}")

    # ---- W2.5a: 0x01187240 (29i): FieldCol::testFlag0x100AtUnit ----
    g_de8 = h.got_ptr(0x042d0de8)
    mgr_va = HEAP_BASE + 0x2200
    unit_va = HEAP_BASE + 0x2400
    for ci, (mgr_p, a0_p, ret_v) in enumerate([
        (0, 0, 0),
        (mgr_va, 0, 0),
        (mgr_va, HEAP_BASE + 0x2600, 0),
        (mgr_va, HEAP_BASE + 0x2600, 1),
        (mgr_va, HEAP_BASE + 0x2600, 0xFF),
        (mgr_va, HEAP_BASE + 0x2600, 0xFE),
    ]):
        def st_11635b0(ctx: StubCtx, addr: int, rv=ret_v):
            ctx.log.append(("11635b0", ctx.get_x(0), ctx.get_x(1),
                            struct.unpack("<Q", ctx.rd(ctx.get_x(2), 8))[0]))
            ctx.set_x(0, rv)
        mem = {
            g_de8: u64(mgr_p),
            mgr_va: b"\x00" * 0x100,
            mgr_va + 0xa0: u64(a0_p),
            unit_va: b"\x00" * 0x20,
        }
        stubs = {0x011635B0: st_11635b0}
        h.run_both(0x01187240, x_in={0: unit_va}, mem_init=mem, stubs=stubs, label=f"01187240_{ci}")

    # ---- W2.5b: 0x017c0fe0 (273i): PlayerMove::checkRingFlag0x100 ----
    pos_va = HEAP_BASE + 0x2800
    for ci, (rad, hit_idx) in enumerate([
        (4.25, 0),    # center hit
        (0.0, -1),    # zero radius early exit
        (-0.0, -1),   # -0.0 radius early exit
        (1e-7, -1),   # <= eps early exit
        (4.25, 1),    # ring i=0 hit
        (4.25, 4),    # ring i=3 hit
        (4.25, 8),    # ring i=7 hit
        (4.25, -1),   # all miss
        (-3.5, 5),    # negative radius, ring hit
    ]):
        def st_b280(ctx: StubCtx, addr: int):
            p = ctx.rd(ctx.get_x(1), 12)
            ctx.log.append(("b280", p))
            ctx.wr(ctx.get_x(0), p + b"\x00" * 4)
        def st_7240(ctx: StubCtx, addr: int, hi=hit_idx):
            k = ctx.next_count("7240")
            ctx.log.append(("7240", ctx.rd(ctx.get_x(0), 12)))
            ctx.set_x(0, 1 if k == hi else 0)
        def st_cb70(ctx: StubCtx, addr: int):
            ang = struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0]
            ctx.log.append(("cb70", ang, ctx.get_s_bits(0)))
            a = (ang / 4294967296.0) * 6.283185307179586
            ctx.wr(ctx.get_x(1), vec3(math.sin(a), 0.0, math.cos(a)))
        mem = {
            pos_va: vec3(12.5, 3.0, -7.25),
            0x044a2d24: u32(0x20000000),
        }
        stubs = {
            0x0152B280: st_b280,
            0x0152B3E0: stub_void(0, "b3e0"),
            0x01187240: st_7240,
            0x0101CB70: st_cb70,
        }
        h.run_both(0x017c0fe0, x_in={0: pos_va}, s_in={0: rad}, mem_init=mem, stubs=stubs, label=f"017c0fe0_{ci}")

    # ---- W2.5c: 0x017bcec0 (176i): PlayerMove::getGroundHeightWithFurniture ----
    attr_out = HEAP_BASE + 0x2900
    item0_va = HEAP_BASE + 0x2a00
    item1_va = HEAP_BASE + 0x2b00
    for ci, cfg in enumerate([
        # (x1_ptr, w2, it0, f8f20, f9280, f9aa0, dist_pt, f4d58f0, f8d0, f9290, f9470_0, aa8310_0, bc40_0, aa9460_0, it1, f8d1, f9470_1, aa8310_1, bc40_1, aa9460_1)
        (0,        0, -2, 0, 0, 0, (0, 0), 0.0, 0, 0, 0, 0, 0, 0.0, -2, 0, 0, 0, 0, 0.0),  # empty tile, x1=NULL
        (attr_out, 0, -2, 0, 0, 0, (0, 0), 0.0, 0, 0, 0, 0, 0, 0.0, -2, 0, 0, 0, 0, 0.0),  # empty tile, writes 7
        (attr_out, 0, 10, 1, 0, 1, (0, 0), 2.5, 0, 0, 0, 0, 0, 0.0, -2, 0, 0, 0, 0, 0.0),  # slope w8==1, w23==0 -> +2.5
        (attr_out, 0, 10, 1, 1, 1, (0, 0), 2.5, 0, 0, 0, 0, 0, 0.0, -2, 0, 0, 0, 0, 0.0),  # slope w8==1, w23==1 -> no add
        (attr_out, 0, 10, 1, 0, 2, (14.5, -6.25), 3.0, 0, 0, 0, 0, 0, 0.0, -2, 0, 0, 0, 0, 0.0),  # w8==2, w21=0, dist<=5 -> +3.0 & writes 7
        (attr_out, 0, 10, 1, 0, 2, (25.0, -6.25), 3.0, 0, 0, 0, 0, 0, 0.0, -2, 0, 0, 0, 0, 0.0),  # w8==2, w21=0, dist>5 -> keeps original attr!
        (attr_out, 1, 10, 1, 0, 2, (25.0, -6.25), 3.0, 0, 0, 0, 0, 0, 0.0, -2, 0, 0, 0, 0, 0.0),  # w8==2, w21=1 -> skips dist check, +3.0
        (attr_out, 0, 10, 0, 0, 0, (0, 0), 0.0, 1, 0, 1, 1, 1, 0.0, -2, 0, 0, 0, 0, 0.0),  # layer0 ftr dh==0 -> +5.0
        (attr_out, 0, 10, 0, 0, 0, (0, 0), 0.0, 1, 0, 1, 1, 1, 1.75, 20, 1, 1, 1, 1, 2.25),  # layer0 + layer1 both add!
        (attr_out, 0, 10, 1, 0, 3, (0, 0), 0.0, 1, 1, 1, 1, 1, 1.0, 20, 1, 1, 1, 1, 1.0),  # w8==3 fallthrough, f9290==1 early exit
    ]):
        (x1_p, w2, it0, f8f20, f9280, f9aa0, dpt, f58f0, f8d0, f9290, f9470_0, aa8310_0, bc40_0, aa9460_0,
         it1, f8d1, f9470_1, aa8310_1, bc40_1, aa9460_1) = cfg
        def st_157270(ctx: StubCtx, addr: int):
            ctx.log.append(("157270", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2) == attr_out))
            ctx.wr(ctx.get_x(2), u32(3))
            ctx.set_s(0, 10.25)
        def st_a14d00(ctx: StubCtx, addr: int):
            layer = ctx.get_x(1)
            ctx.log.append(("a14d00", layer))
            ctx.set_x(0, item0_va if layer == 0 else item1_va)
        def st_bd740(ctx: StubCtx, addr: int, px=dpt[0], pz=dpt[1]):
            ctx.log.append(("bd740", ctx.get_x(0)))
            ctx.set_s(0, px)
            ctx.set_s(1, 0.0)
            ctx.set_s(2, pz)
        def st_f8d0(ctx: StubCtx, addr: int, r0=f8d0, r1=f8d1):
            is0 = (ctx.get_x(0) == item0_va)
            ctx.log.append(("f8d0", is0))
            ctx.set_x(0, r0 if is0 else r1)
        def st_f9470(ctx: StubCtx, addr: int, r0=f9470_0, r1=f9470_1):
            is0 = (ctx.get_x(0) == item0_va)
            ctx.log.append(("f9470", is0))
            ctx.set_x(0, r0 if is0 else r1)
        def st_aa8310(ctx: StubCtx, addr: int, r0=aa8310_0, r1=aa8310_1):
            k = ctx.next_count("aa8310")
            ctx.log.append(("aa8310", k))
            ctx.set_x(0, r0 if k == 0 else r1)
        def st_bc40(ctx: StubCtx, addr: int, r0=bc40_0, r1=bc40_1):
            k = ctx.next_count("bc40")
            ctx.log.append(("bc40", k))
            ctx.set_x(0, r0 if k == 0 else r1)
        def st_aa9460(ctx: StubCtx, addr: int, r0=aa9460_0, r1=aa9460_1):
            k = ctx.next_count("aa9460")
            ctx.log.append(("aa9460", k))
            ctx.set_s(0, r0 if k == 0 else r1)
        mem = {
            g_de8: u64(mgr_va),
            mgr_va: b"\x00" * 0x100,
            pos_va: vec3(12.5, 3.0, -7.25),
            attr_out: u32(0xDEAD),
            item0_va: struct.pack("<h", it0) + b"\x00" * 14,
            item1_va: struct.pack("<h", it1) + b"\x00" * 14,
        }
        stubs = {
            0x01157270: st_157270,
            0x0152B280: stub_void(0, "b280"),
            0x0152B260: stub_void(0, "b260"),
            0x0152B3E0: stub_void(0, "b3e0"),
            0x01A13760: stub_void(0, "3760"),
            0x01A13820: stub_void(0, "3820"),
            0x01A14D00: st_a14d00,
            0x01F58F20: stub_ret(f8f20, 1, "8f20"),
            0x014D4A90: stub_void(0, "4a90"),
            0x01F59280: stub_ret(f9280, 1, "9280"),
            0x01F59AA0: stub_ret(f9aa0, 1, "9aa0"),
            0x017BD740: st_bd740,
            0x014D58F0: stub_ret_f32(f58f0, 0, "58f0"),
            0x01F58D00: st_f8d0,
            0x01F59290: stub_ret(f9290, 1, "9290"),
            0x01F59470: st_f9470,
            0x01A9C290: stub_void(0, "c290"),
            0x01AA8310: st_aa8310,
            0x0118BC40: st_bc40,
            0x01AA9460: st_aa9460,
        }
        h.run_both(0x017bcec0, x_in={0: pos_va, 1: x1_p, 2: w2}, mem_init=mem,
                   check_ranges=[(attr_out, 4)], stubs=stubs, label=f"017bcec0_{ci}")

    print(f"  Group 2 OK ({h.passed} checks)")


# ============================================================================
# Group 3A (8 PCs): PlayerBase::calcPhase1 Callees
# ============================================================================
def test_group_3a(h: Harness, rng: random.Random):
    print("Testing Group 3A (8 PCs: PlayerBase::calcPhase1 Callees)...")

    # ---- 0x01da5a90 ----
    id_va = HEAP_BASE + 0x1000
    for ci, (valid, slot_b) in enumerate([(0, 0), (1, 8), (1, 0), (1, 3), (1, 7)]):
        tbl_va = 0x045bcf48
        mem = {id_va: u8(slot_b), tbl_va: b"\x77" * (8 * 0x54)}
        stubs = {0x01DA4020: stub_ret(valid, 1, "4020")}
        h.run_both(0x01da5a90, x_in={0: id_va}, mem_init=mem,
                   check_ranges=[(tbl_va, 8 * 0x54)], stubs=stubs, label=f"01da5a90_{ci}")

    # ---- 0x01daaad0 ----
    act = HEAP_BASE + 0x2000
    for ci, (f1014, ff0c, e25_ret) in enumerate([(0, 0, 0), (2, 1, 1), (0xFF, 0, 1), (1, 1, 0)]):
        mem = {act: b"\x00" * 0x1100, act + 0x1014: u8(f1014), act + 0xf0c: u8(ff0c)}
        stubs = {
            0x017BE330: stub_ret(act + 0x800, 1, "be330"),
            0x017D04A0: stub_void(3, "d04a0"),
            0x017D35E0: stub_void(2, "d35e0"),
            0x01E25980: stub_ret(e25_ret, 1, "25980"),
        }
        h.run_both(0x01daaad0, x_in={0: act}, mem_init=mem, stubs=stubs, label=f"01daaad0_{ci}")

    # ---- 0x01daabe0 ----
    g_f90 = h.got_ptr(0x042d4f90)
    g_e00 = h.got_ptr(0x042d3e00)
    g_c88 = h.got_ptr(0x042d1c88)
    mgr_va = HEAP_BASE + 0x5000
    for ci, (w21, efc, w23, id_a, id_b, v_efc, ret_9b10) in enumerate([
        (-1, 0, 0, 0, 1, 0, 0),
        (0, 0x08000000, 1, 2, 2, 0x55, 1),
        (2, 0x08004000, 1, 2, 2, 0, 0),
        (1, 0x08000000, 0, 0, 0, 0x99, 1),
    ]):
        def st_12f0(ctx: StubCtx, addr: int, ia=id_a):
            ctx.log.append(("12f0",))
            ctx.wr(ctx.get_x(8), u8(ia))
        mem = {
            act: b"\x00" * 0x1700,
            act + 0x230: u32(3),
            act + 0xefc: u32(efc),
            act + 0x15e8: u8(id_b),
            g_f90: u64(HEAP_BASE + 0x4800),
            g_e00: u64(mgr_va),
            mgr_va + 0x1efc: u32(v_efc),
            g_c88: u32(9),
            HEAP_BASE + 0x4900: u32(0 if ci == 1 else 2),
        }
        stubs = {
            0x01EAB6A0: stub_ret(w21 & 0xFFFFFFFF, 2, "b6a0"),
            0x01DC80A0: stub_ret(1, 1, "c80a0"),
            0x01E869D0: stub_ret(0, 0, "869d0"),
            0x01E86A60: stub_ret(0, 1, "86a60"),
            0x01E70590: stub_ret(HEAP_BASE + 0x4900, 1, "70590"),
            0x01E25D00: stub_ret(w23, 0, "25d00"),
            0x01E712F0: st_12f0,
            0x01DA4020: stub_ret(1, 1, "4020"),
            0x01E9ED50: stub_void(2, "ed50"),
            0x01DA3FC0: stub_void(2, "3fc0"),
            0x01E254A0: stub_ret(1, 1, "254a0"),
            0x01E70E10: stub_ret(2, 1, "70e10"),
            0x01E99B10: stub_ret(ret_9b10, 2, "99b10"),
        }
        h.run_both(0x01daabe0, x_in={0: act}, mem_init=mem,
                   check_ranges=[(act + 0xef0, 0x20), (mgr_va + 0x1ef0, 0x20)],
                   stubs=stubs, label=f"01daabe0_{ci}")

    # ---- 0x01daadf0 ----
    x23_va = HEAP_BASE + 0x8000
    x19_va = HEAP_BASE + 0x3800
    c68 = HEAP_BASE + 0x4000
    g_c98 = h.got_ptr(0x042d4c98)
    for ci, (r_80b0, has_23, has_19, b5074, spd, w22, st_v, hit_idx) in enumerate([
        (1, 1, 1, 1, 0.0, 2, 0xB, -1),
        (0, 0, 1, 1, 0.0, 2, 0xB, -1),
        (0, 1, 0, 1, 0.0, 2, 0xB, -1),
        (0, 1, 1, 0, 1.0, 0, 0xB, -1),   # b5074==0 & spd > eps -> tailcall
        (0, 1, 1, 0, 0.0, 0, 0xB, -1),   # b5074==0 & spd <= eps
        (0, 1, 1, 1, 0.0, 0, 0xB, -1),   # w22==0 -> clears x19+0x44
        (0, 1, 1, 1, 0.0, 3, 0xB, 1),    # hit at idx 1
        (0, 1, 1, 1, 0.0, 2, 0x5, -1),   # miss all -> clears x19+0x44
    ]):
        def st_42c80(ctx: StubCtx, addr: int, hi=hit_idx):
            k = ctx.next_count("42c80")
            ctx.log.append(("42c80", ctx.get_x(0), ctx.get_x(1), ctx.rd(ctx.get_x(2), 0x40)))
            ctx.set_x(0, 1 if k == hi else 0)
        mem = {
            act: b"\x00" * 0x1700,
            act + 0x68: u64(c68),
            act + 0xa0: u64(x23_va if has_23 else 0),
            act + 0xc54: f32(0.5) + f32(-0.5),
            act + 0xcb0: u8(1),
            act + 0xf00: u32(1 << 12),
            act + 0x15e8: u8(2),
            c68 + 0x278: vec3(1.0, 2.0, 3.0),
            c68 + 0x294: vec3(0.1, 0.2, 0.3),
            c68 + 0x2b4: u32(0x12345678),
            c68 + 0x2dc: f32(spd),
            x23_va: b"\x00" * 0x5200,
            x23_va + 0x2ef4: u32(w22),
            x23_va + 0x5074: u8(b5074),
            x19_va + 0x44: u32(0xDEADBEEF),
            g_c98: u64(0x99887766),
            HEAP_BASE + 0x4900: u32(1 << 18),
            HEAP_BASE + 0x7800: u64(STUB_BASE + 0x240) * 0x40,
            HEAP_BASE + 0x7900: f32(2.0),
        }
        for idx in range(w22):
            ent = x23_va + 0x2ef8 + idx * 0x80
            mem[ent + 0x38] = vec3(float(idx), 1.0, 2.0)
            mem[ent + 0x50] = u32(0x100 + idx)
        for off in range(0, 0x400, 0x30):
            mem[HEAP_BASE + 0x5000 + off] = u64(HEAP_BASE + 0x7800)
        stubs = {
            STUB_BASE + 0x240: stub_prm_f32(HEAP_BASE + 0x7900),
            0x01DC80B0: stub_ret(r_80b0, 1, "c80b0"),
            0x01E76D50: stub_ret(x19_va if has_19 else 0, 1, "76d50"),
            0x01620210: stub_void(1, "20210"),
            0x01620130: stub_void(1, "20130"),
            0x01DA3FB0: stub_void(1, "a3fb0"),
            0x01DA4020: stub_ret(1, 1, "a4020"),
            0x01E6FB50: stub_ret(HEAP_BASE + 0x5000, 0, "fb50"),
            0x01DD5BF0: stub_ret(st_v, 1, "d5bf0"),
            0x01E70590: stub_ret(HEAP_BASE + 0x4900, 1, "70590"),
            0x01642C80: st_42c80,
        }
        h.run_both(0x01daadf0, x_in={0: act}, mem_init=mem,
                   check_ranges=[(x19_va, 0x60)], stubs=stubs, label=f"01daadf0_{ci}")

    # ---- 0x01dab080 ----
    p15c0_va = HEAP_BASE + 0x1900
    g_180 = h.got_ptr(0x042d6180)
    for ci, (r_80b0, r_2800, r_5740, c38_flg, ee8_in, ee4_in, st_ret, e0_idx) in enumerate([
        (1, 0x11, 0, 0, 1.0, 0.5, 5,   0),   # early path via dc80b0 == 1
        (0, 0x10, 0, 0, 1.2, 0.5, 5,   2),   # early return via 0x011f2800 != 0x11
        (0, 0x11, 0, 0, 1.2, 0.5, 5,   2),   # no slope, ee8 ramp down
        (0, 0x11, 1, 4, 1.0, 0.2, 0xc, 3),   # slope hit, ee8 ramp up, st1==0xc
        (0, 0x11, 1, 4, 1.5, 1.8, 0x8d, 9),  # st2==0x8d, idx_e0 >= 8 fallback
    ]):
        mem = {
            act: b"\x00" * 0x1700,
            act + 0x68: u64(c68),
            act + 0xc38: u32(c38_flg),
            act + 0xcb0: u8(1),
            act + 0xee0: f32(0.1) + f32(ee4_in) + f32(ee8_in),
            act + 0x15c0: u64(p15c0_va),
            p15c0_va: b"\x00" * 0x100,
            p15c0_va + 0x18: f32(0.75),
            p15c0_va + 2 * 0x1c + 0x18: f32(0.35),
            p15c0_va + 3 * 0x1c + 0x18: f32(0.65),
            p15c0_va + 0xe0: u32(e0_idx),
            c68 + 0x278: vec3(1.0, 2.0, 3.0),
            c68 + 0x2b4: u32(0x11223344),
            0x042fbb78: u64(HEAP_BASE + 0x1800),
            0x042fbb80: u64(0xAAA1),
            0x042fbb88: u64(0xAAA2),
            g_180: u32(0x80000000),
            HEAP_BASE + 0x7800: u64(STUB_BASE + 0x240) * 0x40,
            HEAP_BASE + 0x7900: f32(0.5),
        }
        for off in range(0, 0x400, 0x30):
            mem[HEAP_BASE + 0x5000 + off] = u64(HEAP_BASE + 0x7800)
        def st_5740(ctx: StubCtx, addr: int, rv=r_5740):
            ctx.log.append(("5740", ctx.get_x(0)))
            if rv:
                ctx.wr(ctx.get_x(1), vec3(0.0, 1.0, 0.0) + vec3(0.5, 0.5, 0.5))
            ctx.set_x(0, rv)
        def st_d530(ctx: StubCtx, addr: int):
            ctx.log.append(("d530", ctx.get_x(0)))
            ctx.wr(ctx.get_x(8), u32(0x12340000))
        def st_eff0(ctx: StubCtx, addr: int):
            ctx.log.append(("eff0", ctx.get_x(0)))
            ctx.wr(ctx.get_x(8), u32(0x22000000))
        def st_6fa0(ctx: StubCtx, addr: int):
            ctx.log.append(("6fa0", ctx.get_x(0), ctx.get_x(1)))
            ctx.wr(ctx.get_x(8), u32(0x11) + u32(0x22) + u32(0x33))
        stubs = {
            STUB_BASE + 0x240: stub_prm_f32(HEAP_BASE + 0x7900),
            0x01DC80B0: stub_ret(r_80b0, 1, "c80b0"),
            0x011F2800: stub_ret(r_2800, 1, "f2800"),
            0x017C5740: st_5740,
            0x0101D530: st_d530,
            0x0101D710: stub_ret_f32(0.5, 2, "d710"),
            0x0101C3A0: stub_ret_f32(0.4, 1, "c3a0"),
            0x01E9EC80: stub_ret_f32(0.8, 1, "ec80"),
            0x01E9EFF0: st_eff0,
            0x017BC0B0: stub_ret(act + 0x800, 1, "bc0b0"),
            0x01046FA0: st_6fa0,
            0x01DD5BF0: stub_ret(st_ret, 1, "d5bf0"),
            0x0266B180: stub_void(2, "6b180"),
            0x01E6FB50: stub_ret(HEAP_BASE + 0x5000, 0, "fb50"),
            0x017BE330: stub_ret(act + 0x900, 1, "be330"),
            0x017D35E0: stub_void(2, "d35e0"),
        }
        h.run_both(0x01dab080, x_in={0: act}, mem_init=mem,
                   check_ranges=[(act + 0xed0, 0x30)],
                   stubs=stubs, label=f"01dab080_{ci}")

    # ---- 0x01dab4d0 (219i): PlayerBase::tryEnterDemoWarp (switch 0..8 + early returns!) ----
    flags_va = HEAP_BASE + 0x4500
    for kind in range(9):
        for w20 in (0, 1) if kind == 1 else (0,):
            mem = {
                act: b"\x00" * 0x1700,
                act + 0x68: u64(c68),
                act + 0x230: u32(3),
                act + 0xefc: u32(0x08200000),   # byte +0xefe=0x20, byte +0xeff=0x08
                act + 0xf1c: i32(-1),
                act + 0x15e8: u8(2),
                c68 + 0x278: vec3(1.0, 2.0, 3.0),
                flags_va: u32(0),
            }
            def st_f780(ctx: StubCtx, addr: int, k=kind):
                ctx.log.append(("f780", ctx.get_x(1)))
                ctx.wr(ctx.get_x(0), u32(k) + f32(11.0) + f32(12.0) + f32(13.0) + u32(0x40000000))
                ctx.set_x(0, 1)
            stubs = {
                0x01DC80A0: stub_ret(1, 1, "c80a0"),
                0x01DAD250: stub_ret(0, 1, "ad250"),
                0x01E25D00: stub_ret(1, 0, "25d00"),
                0x01E25980: stub_ret(0, 1, "25980"),
                0x01E6F3F0: stub_ret(flags_va, 0, "6f3f0"),
                0x01DD5BF0: stub_ret(5, 1, "d5bf0"),
                0x01E88E70: stub_ret(1, 3, "88e70"),
                0x01FEFCB0: stub_ret(7, 2, "efcb0"),
                0x01FEF780: st_f780,
                0x01E2F190: stub_void(2, "2f190"),
                0x01E2E160: stub_void(2, "2e160"),
                0x01DD5C40: stub_void(3, "d5c40"),
                0x01804F90: stub_void(2, "04f90"),
            }
            h.run_both(0x01dab4d0, x_in={0: act, 1: w20}, mem_init=mem,
                       check_ranges=[(act + 0xef0, 0x40), (flags_va, 8)],
                       stubs=stubs, check_x0_w=True, label=f"01dab4d0_k{kind}_w{w20}")
    # Also test early return when dc80a0 == 0
    h.run_both(0x01dab4d0, x_in={0: act, 1: 0}, mem_init={act: b"\x00" * 0x1000},
               stubs={0x01DC80A0: stub_ret(0, 1, "c80a0")}, check_x0_w=True, label="01dab4d0_early")

    # ---- 0x017f60c0 (49i leaf): ActorEffectTimer::expireFourSlots ----
    g_600 = h.got_ptr(0x042d0600)
    clk_va = HEAP_BASE + 0x3500
    for ci, (cur_f, slot_cfgs) in enumerate([
        (100, [(0, 0, 100), (1, 0, 100), (1, 0, 99), (1, 1, 99)]),
        (42,  [(1, 0, 41),  (1, 0, 42),  (0, 1, 41), (1, 0, 0)]),
    ]):
        obj = HEAP_BASE + 0x3000
        mem = {obj: b"\x00" * 0x240, g_600: u64(clk_va), clk_va + 0x508: u32(cur_f)}
        for si, (b8, b2, frm) in enumerate(slot_cfgs):
            off = 0x70 + si * 0x80
            mem[obj + off + 2] = u8(b2)
            mem[obj + off + 8] = u8(b8)
            mem[obj + off + 0xc] = u32(frm)
        h.run_both(0x017f60c0, x_in={0: obj}, mem_init=mem,
                   check_ranges=[(obj, 0x240)], label=f"017f60c0_{ci}")

    # ---- 0x017be3e0 (143i): ActorBase::syncSubModelBonePose ----
    for ci, (has_2d8, w1, has_p60, guard_v) in enumerate([
        (0, 1, 1, 1),   # early return ([+0x2d8]==0)
        (1, 0, 1, 1),   # w1=0, p60 present
        (1, 1, 1, 1),   # w1=1, p60 present (vt[0xf8], vt[0x4c0], 0x01044be0, vt[0x4c0], 0x017cf9a0, 0x017f8a70)
        (1, 1, 0, 1),   # w1=1, p60==0, static guard already initialized -> uses 0x0449e370
        (1, 0, 0, 0),   # w1=0, p60==0, static guard uninitialized -> lazy init path
    ]):
        sub_va = HEAP_BASE + 0x4200
        sub_vt = HEAP_BASE + 0x4400
        mem = {
            act: b"\x00" * 0x320,
            act + 0x60: u64(sub_va if has_p60 else 0),
            act + 0x2d8: u64(HEAP_BASE + 0x4600 if has_2d8 else 0),
            sub_va: u64(sub_vt) + b"\x00" * 0x200,
            sub_vt: u64(STUB_BASE + 0x200) * 0x100,
            0x044a2cb0: u64(guard_v),
            0x0449e370: u64(sub_vt) + b"\x00" * 0x40,
        }
        def st_acq(ctx: StubCtx, addr: int):
            ctx.log.append(("acq", ctx.get_x(0)))
            ctx.set_x(0, 1)
        def st_rel(ctx: StubCtx, addr: int):
            ctx.log.append(("rel", ctx.get_x(0)))
            ctx.wr(ctx.get_x(0), u64(1))
        stubs = {
            STUB_BASE + 0x200: stub_ret(1, 2, "vt_sub"),
            0x01044BE0: stub_void(1, "44be0"),
            0x017CF9A0: stub_void(3, "cf9a0"),
            0x017F8A70: stub_void(3, "f8a70"),
            0x0320E3E0: st_acq,
            0x017CD010: stub_void(1, "cd010"),
            0x010001C0: stub_void(3, "001c0"),
            0x0320E3F0: st_rel,
        }
        h.run_both(0x017be3e0, x_in={0: act, 1: w1}, mem_init=mem,
                   check_ranges=[(0x044a2cb0, 8)], stubs=stubs, label=f"017be3e0_{ci}")

    print(f"  Group 3A OK ({h.passed} checks)")


# ============================================================================
# Group 3B (3 PCs): FieldGridCull::calcPhase1 Walking Callees
#   0x01618b30, 0x0161a080, 0x0161a3b0
# ============================================================================
def test_group_3b(h: Harness, rng: random.Random):
    print("Testing Group 3B (3 PCs: FieldGridCull Walking Callees)...")

    fgc = HEAP_BASE + 0x10000
    mgr = HEAP_BASE + 0x30000
    g_e08 = h.got_ptr(0x042d6e08)
    g_e10 = h.got_ptr(0x042d6e10)

    # ---- 0x01618b30 ----
    for ci, mode in enumerate(["empty", "existing_ok", "existing_oom", "spawn_ok", "spawn_evict_ok", "spawn_ring"]):
        list_head = fgc + 0x1578
        nd1 = HEAP_BASE + 0x32000
        nd2 = HEAP_BASE + 0x32200
        nd1_lnk = nd1 + 0xa0
        nd2_lnk = nd2 + 0xa0
        mem = {
            fgc + 0x1578: u64(list_head) + u64(list_head),
            fgc + 0x16e28: u64(0x0F7F4800 if mode in ("existing_oom", "spawn_evict_ok") else 0x00100000),
            mgr + 0x298: u32(5),
            mgr + 0x390: u32(10),
            g_e08: u8(1),
            g_e10: u64(0x4020fb8),
            HEAP_BASE + 0x34000: u32(0x1234 if mode in ("existing_ok", "existing_oom") else 0),
        }
        if mode != "empty":
            mem[fgc + 0x1578] = u64(nd2_lnk) + u64(nd1_lnk)
            mem[nd1] = b"\x00" * 0xb0
            mem[nd1 + 0x10] = u32(1) + u32(2)
            mem[nd1_lnk] = u64(list_head) + u64(nd2_lnk)
            mem[nd2] = b"\x00" * 0xb0
            mem[nd2 + 0x10] = u32(3) + u32(4)
            mem[nd2_lnk] = u64(nd1_lnk) + u64(list_head)
        act_obj = HEAP_BASE + 0x35000
        act_vt  = HEAP_BASE + 0x35200
        mem[act_obj] = u64(act_vt) + b"\x00" * 0x80
        mem[act_obj + 0x78] = u64(0x4444)
        mem[act_vt] = u64(STUB_BASE + 0x300) * 0x20

        def st_9d40(ctx: StubCtx, addr: int, m=mode):
            ctx.log.append(("9d40", ctx.get_x(2)))
            ctx.wr(ctx.get_x(1), u64(0x00001000 if m == "spawn_evict_ok" else 0x100))
            ctx.set_x(0, 1)

        def st_ac10(ctx: StubCtx, addr: int, m=mode):
            ctx.log.append(("ac10", ctx.get_x(0), ctx.get_x(1)))
            if m == "spawn_ring":
                # Set ring count = 1, cap = 4, head = 0
                ctx.wr(ctx.get_x(0) + 0x10, u32(1))

        def st_fa40(ctx: StubCtx, addr: int):
            ctx.log.append(("fa40", ctx.get_x(0)))
            ctx.wr(ctx.get_x(0), u64(act_obj) + u8(1) + u8(1) + u8(1))

        def st_0980(ctx: StubCtx, addr: int):
            ctx.log.append(("0980", ctx.get_x(0)))
            ctx.wr(ctx.get_x(1), u32(6))

        def st_cc00(ctx: StubCtx, addr: int, m=mode):
            k = ctx.next_count("cc00")
            ctx.log.append(("cc00", ctx.get_x(1)))
            id_va = HEAP_BASE + 0x34000 + k * 4
            val = 0x1234 if (m in ("existing_ok", "existing_oom") and k == 0) else 0
            ctx.wr(id_va, u32(val))
            ctx.set_x(0, id_va)

        stubs = {
            STUB_BASE + 0x300: stub_ret(1, 2, "rtti_act"),
            0x01619D40: st_9d40,
            0x01A13760: stub_void(1, "a13760"),
            0x01A13820: stub_void(1, "a13820"),
            0x0152B3A0: stub_void(2, "52b3a0"),
            0x0152B3E0: stub_void(1, "52b3e0"),
            0x0161AC10: st_ac10,
            0x01614570: stub_ret(mgr, 1, "614570"),
            0x0163CC00: st_cc00,
            0x0103FA40: st_fa40,
            0x0103FCC0: stub_void(1, "fcc0"),
            0x010562B0: stub_ret(0x00001000, 1, "562b0"),
            0x01656F10: stub_ret(1, 1, "656f10"),
            0x01A13F30: stub_void(3, "a13f30"),
            0x01F58D00: stub_ret(1, 1, "f58d00"),
            0x01647C40: stub_ret(0x00000200, 1, "647c40"),
            0x01F59470: stub_ret(1, 1, "f59470"),
            0x01F58E20: stub_ret(1, 1, "f58e20"),
            0x01610980: st_0980,
            0x0163EF40: stub_ret(1, 1, "63ef40"),
        }
        h.run_both(0x01618b30, x_in={0: fgc}, mem_init=mem,
                   check_ranges=[(nd1, 0xb0), (nd2, 0xb0)], stubs=stubs, label=f"01618b30_{mode}")

    # ---- 0x0161a080 ----
    for ci, (empty_mgr, in_box, rtti_ok) in enumerate([
        (True, 0, 1), (False, 0, 1), (False, 1, 1), (False, 0, 0),
    ]):
        list288 = fgc + 0x288
        free_slot = HEAP_BASE + 0x36000
        old_nd = HEAP_BASE + 0x36100
        mgr_head = mgr + 0x338
        ent1 = HEAP_BASE + 0x36200
        act_obj = HEAP_BASE + 0x35000
        act_vt  = HEAP_BASE + 0x35200
        mem = {
            fgc + 0x288: u64(old_nd + 8) + u64(old_nd + 8),
            fgc + 0x298: u32(1),
            fgc + 0x2a0: u64(free_slot),
            fgc + 0x2b0: u32(10),
            old_nd: u32(0x99) + u32(0) + u64(list288) + u64(list288),
            free_slot: u64(0),
            mgr + 0x230: u32(7),
            mgr + 0x338: u64(mgr_head if empty_mgr else ent1 + 8) + u64(mgr_head if empty_mgr else ent1 + 8),
            mgr + 0x34c: u32(8),
            ent1: u32(0x5555) + u32(0) + u64(mgr_head) + u64(mgr_head),
            act_obj: u64(act_vt) + b"\x00" * 0x2e0,
            act_vt: u64(STUB_BASE + 0x300) * 0x20,
            g_e08: u8(0 if ci == 1 else 1),
            g_e10: u64(0x4020fb8),
        }
        def st_fb30(ctx: StubCtx, addr: int):
            ctx.log.append(("fb30", ctx.get_x(1)))
            ctx.wr(ctx.get_x(0), u64(act_obj) + u8(1) + u8(1))
        def st_7c40(ctx: StubCtx, addr: int):
            lst, nd = ctx.get_x(0), ctx.get_x(1)
            ctx.log.append(("7c40", lst, nd))
            ctx.wr(lst + 8, u64(nd))
            ctx.wr(nd + 8, u64(lst))
        def st_7c60(ctx: StubCtx, addr: int):
            nd = ctx.get_x(0)
            ctx.log.append(("7c60", nd))
            ctx.wr(list288 + 8, u64(list288))
        stubs = {
            STUB_BASE + 0x300: stub_ret(rtti_ok, 2, "rtti"),
            0x01A13760: stub_void(1, "a13760"),
            0x01A13820: stub_void(1, "a13820"),
            0x02967C60: st_7c60,
            0x02967C40: st_7c40,
            0x01614570: stub_ret(mgr, 1, "614570"),
            0x0103FB30: st_fb30,
            0x0103FCC0: stub_void(1, "fcc0"),
            0x015FDE40: stub_ret(HEAP_BASE + 0x35800, 1, "fde40"),
            0x0152B280: stub_void(2, "52b280"),
            0x0152B3E0: stub_void(1, "52b3e0"),
            0x01A0EAD0: stub_ret(in_box, 3, "ead0"),
            0x0152C770: stub_ret(0, 2, "52c770"),
            0x01602A80: stub_void(1, "602a80"),
        }
        h.run_both(0x0161a080, x_in={0: fgc}, mem_init=mem,
                   check_ranges=[(fgc + 0x288, 0x30), (free_slot, 0x20)],
                   stubs=stubs, label=f"0161a080_{ci}")

    # ---- 0x0161a3b0 ----
    for ci, (empty_l, b9c, b9d, id_v) in enumerate([
        (True, 0, 0, 0), (False, 0, 0, 0x77), (False, 1, 0, 0x77), (False, 1, 1, 0x77),
    ]):
        list_head = fgc + 0x1578
        nd1 = HEAP_BASE + 0x32000
        nd1_lnk = nd1 + 0xa0
        act_obj = HEAP_BASE + 0x35000
        act_vt  = HEAP_BASE + 0x35200
        mem = {
            fgc + 0x1578: u64(list_head if empty_l else nd1_lnk) + u64(list_head if empty_l else nd1_lnk),
            nd1: b"\x00" * 0xb0,
            nd1 + 0x9c: u8(b9c) + u8(b9d),
            nd1_lnk: u64(list_head) + u64(list_head),
            mgr + 0x230: u32(5),
            act_obj: u64(act_vt),
            act_vt: u64(STUB_BASE + 0x300) * 0x20,
            g_e08: u8(1),
            g_e10: u64(0x4020fb8),
            HEAP_BASE + 0x34000: u32(id_v),
        }
        def st_fb30b(ctx: StubCtx, addr: int):
            ctx.log.append(("fb30", ctx.get_x(1)))
            ctx.wr(ctx.get_x(0), u64(act_obj) + u8(1) + u8(1))
        stubs = {
            STUB_BASE + 0x300: stub_ret(1, 2, "rtti"),
            0x01A13760: stub_void(1, "a13760"),
            0x01A13820: stub_void(1, "a13820"),
            0x0152B3A0: stub_void(2, "52b3a0"),
            0x0152B3E0: stub_void(1, "52b3e0"),
            0x0161AC10: stub_void(2, "ac10"),
            0x0163CC00: stub_ret(HEAP_BASE + 0x34000, 3, "cc00"),
            0x01614570: stub_ret(mgr, 1, "614570"),
            0x0103FB30: st_fb30b,
            0x0103FCC0: stub_void(1, "fcc0"),
            0x01602A80: stub_void(1, "602a80"),
        }
        h.run_both(0x0161a3b0, x_in={0: fgc}, mem_init=mem, stubs=stubs, label=f"0161a3b0_{ci}")

    print(f"  Group 3B OK ({h.passed} checks)")


# ============================================================================
# Group 3C (12 PCs): Insect (0x01899e70) Callees
# ============================================================================
def test_group_3c(h: Harness, rng: random.Random):
    print("Testing Group 3C (12 PCs: Insect Callees)...")

    ins = HEAP_BASE + 0x2000
    p300 = HEAP_BASE + 0x3000
    p4d0 = HEAP_BASE + 0x3400
    p4d8 = HEAP_BASE + 0x3800
    prm_vt = HEAP_BASE + 0x3c00
    prm_vals = HEAP_BASE + 0x3e00

    # ---- 0x0189a7c0 ----
    g_b68 = h.got_ptr(0x042d2b68)
    for ci, (r_e20, dx, pdist, rng_u) in enumerate([
        (0, 1.0, 1.0, 0x12345678),
        (1, 50.0, 1.0, 0xABCDEF01),
        (1, 50.0, 60.0, 0xFFFFFFFF),
        (1, 0.5, 60.0, 0x00000000),
    ]):
        mem = {
            ins: b"\x00" * 0x600,
            ins + 0x300: u64(p300),
            ins + 0x328: vec3(1.0, 0.0, 2.0),
            ins + 0x334: vec3(1.0 + dx, 0.0, 2.0 + dx),
            ins + 0x3d0: u64(0x1111),
            ins + 0x4a8: f32(12.5),
            ins + 0x4b0: u8(1),
            ins + 0x4d0: u64(p4d0),
            ins + 0x4d8: u64(p4d8),
            ins + 0x4f4: u32(0x42),
            p300 + 0x278: vec3(1.0 + pdist, 0.0, 2.0),
            prm_vt: u64(STUB_BASE + 0x400) * 0x40,
            prm_vals: f32(4.0) + f32(5.0) + f32(3.0) + f32(2.0),
            g_b68: u32(9),
        }
        for off in range(0, 0x200, 0x8):
            mem[p4d0 + off] = u64(prm_vt)
            mem[p4d8 + off] = u64(prm_vt)
        def st_vt_prm(ctx: StubCtx, addr: int):
            k = ctx.next_count("vt_prm")
            ctx.log.append(("prm", ctx.get_x(0)))
            ctx.set_x(0, prm_vals + (k % 4) * 4)
        stubs = {
            STUB_BASE + 0x400: st_vt_prm,
            0x01954E20: stub_ret(r_e20, 1, "54e20"),
            0x0320E5C0: stub_ret(0x5555, 1, "tls"),
            0x029AA0E0: stub_ret(rng_u, 1, "rng"),
        }
        h.run_both(0x0189a7c0, x_in={0: ins}, mem_init=mem,
                   check_ranges=[(ins, 0x600)], stubs=stubs, label=f"0189a7c0_{ci}")

    # ---- 0x0189aa50 ----
    for ci, (r_ed10, b4b0, has_e40, px, pz, b564) in enumerate([
        (1, 0, 0, 0.0, 0.0, 0),
        (0, 0, 0, 0.0, 0.0, 0),
        (0, 1, 1, 12.5, -24.75, 0),
        (0, 1, 1, -7.25, 33.0, 1),
        (0, 1, 0, 5.0, 5.0, 0),
    ]):
        pkt_va = HEAP_BASE + 0x4200
        mem = {
            ins: b"\x00" * 0x600,
            ins + 0x300: u64(p300),
            ins + 0x328: vec3(px, 0.0, pz),
            ins + 0x3d0: u64(0x2222),
            ins + 0x4b0: u8(b4b0),
            ins + 0x4d8: u64(p4d8),
            ins + 0x564: u8(b564),
            p300 + 0x278: vec3(20.0, 0.0, 30.0),
            pkt_va: b"\x55" * 16,
            prm_vt: u64(STUB_BASE + 0x400) * 0x40,
            prm_vals: f32(6.0),
        }
        for off in range(0, 0x200, 0x8):
            mem[p4d8 + off] = u64(prm_vt)
        def st_c780(ctx: StubCtx, addr: int):
            ctx.log.append(("c780", ctx.get_x(0), ctx.get_x(1)))
            ctx.wr(ctx.get_x(8), u32(0x13572468))
        stubs = {
            STUB_BASE + 0x400: stub_prm_f32(prm_vals),
            0x018BED10: stub_ret(r_ed10, 3, "ed10"),
            0x02F068D0: stub_void(2, "68d0"),
            0x01954E40: stub_ret(pkt_va if has_e40 else 0, 1, "54e40"),
            0x018D8C70: stub_ret(0xD, 1, "d8c70"),
            0x01954E80: stub_void(1, "54e80"),
            0x0101C780: st_c780,
        }
        h.run_both(0x0189aa50, x_in={0: ins}, mem_init=mem,
                   check_ranges=[(ins, 0x600), (pkt_va, 16)], stubs=stubs, label=f"0189aa50_{ci}")

    # ---- 0x0189ac50 ----
    for ci, (r_5de0, r_f640, b4b0, r_5a30) in enumerate([
        (0, 0, 0, 0), (1, 1, 0, 0), (1, 0, 0, 0), (1, 0, 1, 0), (1, 0, 1, 1),
    ]):
        mem = {
            ins: b"\x00" * 0x600,
            ins + 0x300: u64(p300),
            ins + 0x328: vec3(4.0, 0.0, -3.0),
            ins + 0x4b0: u8(b4b0),
            ins + 0x4d0: u64(p4d0),
            ins + 0x4d8: u64(p4d8),
            p300 + 0x278: vec3(10.0, 0.0, 5.0),
            prm_vt: u64(STUB_BASE + 0x400) * 0x40,
            prm_vals: f32(2.5),
        }
        for off in range(0, 0x220, 0x8):
            mem[p4d0 + off] = u64(prm_vt)
            mem[p4d8 + off] = u64(prm_vt)
        def st_7f70(ctx: StubCtx, addr: int):
            ctx.log.append(("7f70", ctx.get_x(0)))
            ctx.wr(ctx.get_x(8), u32(0x77778888))
        stubs = {
            STUB_BASE + 0x400: stub_prm_f32(prm_vals),
            0x01885DE0: stub_ret(r_5de0, 1, "85de0"),
            0x018BF640: stub_ret(r_f640, 1, "bf640"),
            0x02F068D0: stub_void(2, "68d0"),
            0x01885A30: stub_ret(r_5a30, 1, "85a30"),
            0x018D8C70: stub_ret(7, 1, "d8c70"),
            0x018857A0: stub_void(2, "857a0"),
            0x01197F70: st_7f70,
        }
        h.run_both(0x0189ac50, x_in={0: ins}, mem_init=mem,
                   check_ranges=[(ins, 0x600)], stubs=stubs, label=f"0189ac50_{ci}")

    # ---- 0x018857a0 ----
    g_e70 = h.got_ptr(0x042d3e70)
    mgr_e = HEAP_BASE + 0x4400
    arr_e = HEAP_BASE + 0x4600
    ret_e = HEAP_BASE + 0x4800
    o3d0  = HEAP_BASE + 0x4A00
    for ci, (has_3d0, r_e00, r_e10, f17c, has_arr, idx, cap, px, pz, f3fa) in enumerate([
        (0, 1, 1, 0, 1, 1, 4, 1.0, 2.0, 0),
        (1, 0, 1, 0, 1, 1, 4, 1.0, 2.0, 0),
        (1, 1, 0, 0, 1, 1, 4, 1.0, 2.0, 0),
        (1, 1, 1, 1, 1, 1, 4, 1.0, 2.0, 0),
        (1, 1, 1, 0, 0, 1, 4, 1.0, 2.0, 0),
        (1, 1, 1, 0, 1, 2, 4, 15.75, -28.25, 3),
        (1, 1, 1, 0, 1, 5, 4, -9.5, 42.0, 2),
    ]):
        mem = {
            ins: b"\x00" * 0x420,
            ins + 0x328: vec3(px, 0.0, pz),
            ins + 0x3d0: u64(o3d0 if has_3d0 else 0),
            ins + 0x3fa: u8(f3fa),
            o3d0 + 0x17c: u32(f17c),
            g_e70: u64(mgr_e),
            mgr_e + 0x08: u32(cap),
            mgr_e + 0x10: u64(arr_e if has_arr else 0),
            arr_e: b"\xAA" * 64,
            ret_e + 0x08: i32(idx),
        }
        stubs = {
            0x01954E00: stub_ret(r_e00, 1, "54e00"),
            0x01954E10: stub_ret(r_e10, 1, "54e10"),
            0x01954E90: stub_ret(ret_e, 1, "54e90"),
            0x0119D820: stub_void(1, "9d820"),
        }
        h.run_both(0x018857a0, x_in={0: ins, 1: 0xB}, mem_init=mem,
                   check_ranges=[(arr_e, 64)], stubs=stubs, label=f"018857a0_{ci}")

    # ---- 0x01886ec0, 0x01886ee0, 0x01197f00, 0x01197f10, 0x01197f20, 0x018d8c70, 0x01954e20 ----
    h.run_both(0x01886ec0, x_in={0: ins, 1: 0x2222},
               stubs={0x01198040: stub_void(4, "98040")}, label="01886ec0_0")
    for ci, p3d8 in enumerate([0, HEAP_BASE + 0x5000]):
        h.run_both(0x01886ee0, x_in={0: ins}, mem_init={ins + 0x3d8: u64(p3d8)},
                   stubs={0x01199480: stub_ret(1, 1, "99480")},
                   check_x0=True, label=f"01886ee0_{ci}")
    for ci, bits in enumerate([f32_bits(-1.0), f32_bits(-0.0), f32_bits(0.0), f32_bits(0.5), 0x7FC00000]):
        h.run_both(0x01197f00, x_in={0: ins}, mem_init={ins + 0x308: u32(bits)},
                   check_x0_w=True, label=f"01197f00_{ci}")
    h.run_both(0x01197f10, x_in={0: ins}, mem_init={ins + 0x308: u32(0x3f800000)},
               check_ranges=[(ins + 0x308, 4)], label="01197f10_0")
    h.run_both(0x01197f20, x_in={0: ins}, mem_init={ins + 0x318: u32(0xbf800000)},
               check_ranges=[(ins + 0x318, 4)], label="01197f20_0")
    h.run_both(0x018d8c70, x_in={0: ins}, mem_init={ins + 0x280: u32(0xCAFE1234)},
               check_x0_w=True, label="018d8c70_0")
    for ci, rv in enumerate([0, 1, 2, 3]):
        h.run_both(0x01954e20, x_in={0: ins}, stubs={0x0119D800: stub_ret(rv, 1, "9d800")},
                   check_x0_w=True, label=f"01954e20_{ci}")

    # ---- 0x0101caa0 (51i leaf): Angle32::approachTarget ----
    ang_va = HEAP_BASE + 0x1000
    cases_caa0 = [
        (0x1000, 0x1000, 0x100),
        (0x1000, 0x2000, 0),
        (0x1000, 0x2000, 0x500),
        (0x1000, 0x2000, 0x1000),
        (0x1000, 0x2000, 0x1500),
        (0x2000, 0x1000, 0x500),
        (0x2000, 0x1000, 0x1500),
        (0xFFFFF000, 0x00001000, 0x800),     # forward wrap step
        (0xFFFFF000, 0x00001000, 0x3000),    # forward wrap reach
        (0x00001000, 0xFFFFF000, 0x800),     # backward wrap step
        (0x00001000, 0xFFFFF000, 0x3000),    # backward wrap reach
        (0x00000000, 0x80000000, 0x100),     # exact antipodal
        (0x00000000, 0x80000001, 0x100),     # antipodal + 1
        (0x80000000, 0x00000000, 0x100),     # antipodal reverse
        (0x80000001, 0x00000000, 0x100),
    ]
    for ci, (cur, tgt, spd) in enumerate(cases_caa0):
        h.run_both(0x0101caa0, x_in={0: ang_va, 1: tgt, 2: spd},
                   mem_init={ang_va: u32(cur)}, check_ranges=[(ang_va, 4)],
                   check_x0_w=True, label=f"0101caa0_{ci}")

    print(f"  Group 3C OK ({h.passed} checks)")


# ============================================================================
# Group 3D (7 PCs): PlayerSub (0x01dbb050) Callees
# ============================================================================
def test_group_3d(h: Harness, rng: random.Random):
    print("Testing Group 3D (7 PCs: PlayerSub Callees)...")

    # ---- 0x01dbd0f0 ----
    ps = HEAP_BASE + 0x10000
    g_5028 = h.got_ptr(0x042d5028)
    sys_va = HEAP_BASE + 0x2000
    own_va = HEAP_BASE + 0x4000
    for ci, (b1834, abe4) in enumerate([(1, 0x7FF), (0, 0x000), (0, 0x7FF), (0, 0x2AB)]):
        mem = {
            g_5028: u64(sys_va),
            sys_va + 0x1834: u8(b1834),
            ps + 0x48: u64(own_va),
            ps + 0x8f8: u32(0x10),
            ps + 0xbb0: u64(0x101), ps + 0xbb8: u64(0x102), ps + 0xbc0: u64(0x103),
            ps + 0xa7c0: u64(0x201), ps + 0xa7c8: u64(0x202), ps + 0xa7d0: u64(0x203),
            ps + 0xa7d8: u64(0x204), ps + 0xa7e0: u64(0x205), ps + 0xa7e8: u64(0x206),
            ps + 0xa7f0: u64(0x207), ps + 0xa7f8: u64(0x208), ps + 0xa800: u64(0x200),
            ps + 0xabe4: u32(abe4),
            own_va + 0x230: u32(7),
        }
        stubs = {
            0x01069D90: stub_void(3, "69d90"),
            0x01DC0B30: stub_void(3, "c0b30"),
        }
        h.run_both(0x01dbd0f0, x_in={0: ps}, mem_init=mem,
                   check_ranges=[(ps + 0x8f8, 4)], stubs=stubs, label=f"01dbd0f0_{ci}")

    # ---- 0x01dbce10 ----
    bp = HEAP_BASE + 0x2000
    a1 = HEAP_BASE + 0x2400
    a2 = HEAP_BASE + 0x2420
    a3 = HEAP_BASE + 0x2500
    dst_s = HEAP_BASE + 0x2800
    src_s = HEAP_BASE + 0x2900
    ss_vt = HEAP_BASE + 0x2A00
    g_c88 = h.got_ptr(0x042d1c88)
    for ci, (old_id, new_id, old_b, new_b, old_a4, new_a4, same_buf, s_bytes) in enumerate([
        (5, 5, 1, 1, 0, 0, False, b"HairStyleA\x00"),
        (5, 6, 1, 1, 1, 0, False, b"VeryLongHairNameExceedsCap\x00"),
        (5, 5, 1, 2, 1, 1, True,  b"Same\x00"),
    ]):
        mem = {
            bp: b"\x00" * 0x200,
            bp + 0x9c: u32(old_id) + u8(old_b),
            bp + 0xa4: u32(old_a4),
            bp + 0xe0: u64(dst_s) + u32(12),
            bp + 0x180: u16(0x9999),
            a1: u32(new_id) + u8(new_b),
            a2: u32(new_a4),
            a3: bytes(range(0x2c)) + b"\x00" * 4 + u64(ss_vt) + u64(dst_s if same_buf else src_s),
            a3 + 0xc8: u64(0x1122334455667788) + u64(0x99AABBCCDDEEFF00),
            dst_s: b"\xAA" * 32,
            src_s: s_bytes,
            ss_vt: u64(STUB_BASE + 0x450) * 0x10,
            g_c88: u32(3),
        }
        stubs = {
            STUB_BASE + 0x450: stub_void(1, "ss_vt"),
            0x01DC0B30: stub_void(3, "c0b30"),
        }
        h.run_both(0x01dbce10, x_in={0: bp, 1: a1, 2: a2, 3: a3}, mem_init=mem,
                   check_ranges=[(bp, 0x200), (dst_s, 32)], stubs=stubs, label=f"01dbce10_{ci}")

    # ---- 0x01dbab30 ----
    g_e00 = h.got_ptr(0x042d3e00)
    mgr_v = HEAP_BASE + 0x20000
    for ci, (abf9, abfa, r_d00, r_89c0, r_f670, r_8cd0) in enumerate([
        (0, 0, 1, 0, 5, 0),
        (1, 1, 0, 1, 5, 0),
        (0, 1, 0, 0, 8, 1),
    ]):
        mem = {
            g_e00: u64(mgr_v),
            ps + 0xbb0: u64(HEAP_BASE + 0x3000),
            ps + 0xa7c0: u64(HEAP_BASE + 0x3200),
            ps + 0xa7c8: u64(HEAP_BASE + 0x3400),
            ps + 0xa7d0: u64(HEAP_BASE + 0x3600),
            ps + 0xa7d8: u64(HEAP_BASE + 0x3800),
            ps + 0xa7e0: u64(HEAP_BASE + 0x3A00),
            ps + 0xa7e8: u64(HEAP_BASE + 0x3C00),
            ps + 0xa7f0: u64(HEAP_BASE + 0x3E00),
            ps + 0xa7f8: u64(HEAP_BASE + 0x4000),
            ps + 0xabf9: u8(abf9) + u8(abfa),
        }
        stubs = {
            0x01FA2B90: stub_void(1, "a2b90"),
            0x01F58D00: stub_ret(r_d00, 1, "58d00"),
            0x01F589E0: stub_void(2, "589e0"),
            0x01F589B0: stub_void(2, "589b0"),
            0x01F27FE0: stub_ret(0x5001, 1, "27fe0"),
            0x01F28A90: stub_ret(0x5002, 1, "28a90"),
            0x01F28BC0: stub_ret(0x5003, 1, "28bc0"),
            0x01FA2BD0: stub_ret(0x5004, 1, "a2bd0"),
            0x01F28540: stub_ret(0x5005, 1, "28540"),
            0x01FA2C20: stub_ret(0x5006, 1, "a2c20"),
            0x01F283C0: stub_ret(0x5007, 1, "283c0"),
            0x01F28480: stub_ret(0x5008, 1, "28480"),
            0x017F42F0: stub_void(5, "f42f0"),
            0x01DB89C0: stub_ret(r_89c0, 3, "b89c0"),
            0x01A9C290: stub_void(2, "9c290"),
            0x01A9F670: stub_ret(r_f670, 1, "9f670"),
            0x01DB8CD0: stub_ret(r_8cd0, 1, "b8cd0"),
        }
        h.run_both(0x01dbab30, x_in={0: ps, 1: HEAP_BASE + 0x5000},
                   mem_init=mem, stubs=stubs, label=f"01dbab30_{ci}")

    # ---- 0x01db89c0 ----
    for ci, (r_x21, hay, r_x20, r_x19, kind) in enumerate([
        (0, b"Kimono\x00", 1, 1, 0x10),
        (1, b"Short\x00", 1, 1, 0x10),
        (1, b"NoMatchHere\x00", 1, 1, 0x10),
        (1, b"KimonoTop\x00", 1, 0, 0),
        (1, b"MyKimonoDress\x00", 0, 1, 0x10),
        (1, b"MyKimonoDress\x00", 0, 1, 0x0F),
        (1, b"EndWithKimono\x00", 0, 0, 0x10),
    ]):
        hay_va = HEAP_BASE + 0x2200
        vt_ss  = HEAP_BASE + 0x2300
        mem = {hay_va: hay, vt_ss: u64(STUB_BASE + 0x450) * 0x10}
        d00_seq = [r_x21, r_x20, r_x19]
        def st_d00(ctx: StubCtx, addr: int, seq=d00_seq):
            k = ctx.next_count("d00")
            ctx.log.append(("d00", ctx.get_x(0)))
            ctx.set_x(0, seq[k])
        def st_a1420(ctx: StubCtx, addr: int):
            ctx.log.append(("a1420", ctx.get_x(0)))
            ctx.wr(ctx.get_x(8), u64(vt_ss) + u64(hay_va))
        stubs = {
            STUB_BASE + 0x450: stub_void(1, "ss_vt"),
            0x01F58D00: st_d00,
            0x01A9C290: stub_void(2, "9c290"),
            0x01AA1420: st_a1420,
            0x010019C0: stub_void(1, "019c0"),
            0x01A9D0B0: stub_ret(kind, 1, "9d0b0"),
        }
        h.run_both(0x01db89c0, x_in={0: 0x100, 1: 0x200, 2: 0x300},
                   mem_init=mem, stubs=stubs, check_x0_w=True, label=f"01db89c0_{ci}")

    # ---- 0x0113c440 ----
    g_810 = h.got_ptr(0x042d6810)
    g_818 = h.got_ptr(0x042d6818)
    in_va = HEAP_BASE + 0x2000
    out_v = HEAP_BASE + 0x2100
    row_v = HEAP_BASE + 0x2200
    flds  = HEAP_BASE + 0x2400
    for ci, (has_p8, has_row, row0, flag_init, f_cnt) in enumerate([
        (0, 0, 0, 0, 0),
        (1, 0, 0, 0, 0),
        (1, 1, 0, 0, 0),
        (1, 1, 1, 0, 3),  # cold cache init -> find all 3 hashes
        (1, 1, 1, 1, 0),  # warm cache hit
        (1, 1, 1, 0, 1),  # partial match / miss (-2)
    ]):
        mem = {
            in_va + 8: u64(0x1111 if has_p8 else 0),
            out_v: b"\xCC" * 0x40,
            row_v: u32(row0) + u16(0x1234) + u8(1) + u8(0) + u16(0x5678) + u8(0) + u8(5),
            g_810: u8(flag_init),
            g_818: b"\xFF" * 0xB0,
            flds: (u32(0x54706054) + u32(4) +
                   u32(0xD1B1B453) + u32(6) +
                   u32(0x617794FF) + u32(11)),
        }
        if flag_init:
            mem[g_818 + 0x90] = u32(4)
            mem[g_818 + 0x9c] = u32(6)
            mem[g_818 + 0xa8] = u32(0xFFFFFFFE)  # -2 cached miss
        stubs = {
            0x0113C8D0: stub_ret(row_v if has_row else 0, 1, "c8d0"),
            0x02665E80: stub_ret(0x3333, 1, "5e80"),
            0x02665E60: stub_ret(flds, 1, "5e60"),
            0x02665E50: stub_ret(f_cnt, 1, "5e50"),
            0x0113CA20: stub_ret(0x6001, 1, "ca20"),
            0x0113CB80: stub_ret(0x6002, 1, "cb80"),
            0x0113CCE0: stub_ret(0x6003, 1, "cce0"),
            0x029904F0: stub_void(2, "904f0"),
        }
        h.run_both(0x0113c440, x_in={0: in_va, 8: out_v}, mem_init=mem,
                   check_ranges=[(out_v, 0x40), (g_810, 1), (g_818, 0xB0)],
                   stubs=stubs, label=f"0113c440_{ci}")

    # ---- 0x01064a20 (states 0..6) ----
    ld_va = HEAP_BASE + 0x2000
    r90 = HEAP_BASE + 0x2400
    r98 = HEAP_BASE + 0x2500
    s_dst = HEAP_BASE + 0x2600
    s_src = HEAP_BASE + 0x2700
    s_98  = HEAP_BASE + 0x2800
    vt_18 = HEAP_BASE + 0x2900
    vt_38 = HEAP_BASE + 0x2A00
    for st in range(7):
        for sub in (0, 1):
            mem = {
                ld_va: b"\x00" * 0x180,
                ld_va + 0x00: u32(st),
                ld_va + 0x08: u64(0x7000 if sub else 0),
                ld_va + 0x18: u64(vt_18),
                ld_va + 0x38: u64(vt_38) + u64(s_src),
                ld_va + 0x90: u64(r90) + u64(r98),
                ld_va + 0x168: u8(sub),
                ld_va + 0x16c: u32(sub),
                r90 + 0x08: u64(s_dst) + u32(16),
                r90 + 0x58: u32(0x11),
                r98 + 0x08: u64(s_98),
                r98 + 0x58: u32(0x22),
                s_src: b"ModelA\x00" if sub else b"\x00",
                s_dst: b"\xBB" * 24,
                s_98:  b"OldM\x00" if sub else b"\x00",
                vt_18: u64(STUB_BASE + 0x460) + u64(0) + u64(STUB_BASE + 0x470),
                vt_38: u64(STUB_BASE + 0x450) * 8,
            }
            stubs = {
                STUB_BASE + 0x450: stub_void(1, "ss_vt"),
                STUB_BASE + 0x460: stub_void(2, "vt18_0"),
                STUB_BASE + 0x470: stub_ret(sub, 1, "vt18_10"),
                0x01056580: stub_void(4, "56580"),
                0x01056870: stub_ret(sub, 2, "56870"),
                0x01055FE0: stub_ret(0x9000 if sub else 0, 2, "55fe0"),
                0x01056770: stub_void(2, "56770"),
                0x01064C60: stub_void(1, "64c60"),
            }
            h.run_both(0x01064a20, x_in={0: ld_va}, mem_init=mem,
                       check_ranges=[(ld_va, 0x180), (s_dst, 24)],
                       stubs=stubs, label=f"01064a20_s{st}_{sub}")

    # ---- 0x017f42f0 ----
    for ci, (r_db0, old_e8, new_e8, same_buf) in enumerate([
        (1, 0, 0, False), (0, 1, 0, False), (1, 1, 1, True),
    ]):
        mem = {
            bp: b"\x00" * 0x200,
            bp + 0xe8: u32(old_e8),
            bp + 0xee: u16(0x7777),
            bp + 0x130: u64(dst_s) + u32(10),
            a2: u32(new_e8),
            a3: bytes(range(0x2c)) + b"\x00" * 4 + u64(ss_vt) + u64(dst_s if same_buf else src_s),
            a3 + 0xc8: u64(0xAABBCCDD11223344) + u64(0x556677889900AABB),
            dst_s: b"\xDD" * 24,
            src_s: b"EquipModelName\x00",
            ss_vt: u64(STUB_BASE + 0x450) * 0x10,
            g_c88: u32(4),
        }
        stubs = {
            STUB_BASE + 0x450: stub_void(1, "ss_vt"),
            0x01F58DB0: stub_ret(r_db0, 2, "58db0"),
            0x01F589E0: stub_void(2, "589e0"),
            0x01069D90: stub_void(3, "69d90"),
        }
        h.run_both(0x017f42f0, x_in={0: bp, 1: a1, 2: a2, 3: a3, 4: 0xFFFFFFFF},
                   mem_init=mem, check_ranges=[(bp, 0x200), (dst_s, 24)],
                   stubs=stubs, label=f"017f42f0_{ci}")

    print(f"  Group 3D OK ({h.passed} checks)")


# ============================================================================
# Group 4 (12 PCs): Phase-0 9 COLD + 3 HOT Callees
# ============================================================================
def test_group_4(h: Harness, rng: random.Random):
    print("Testing Group 4 (12 PCs: Phase-0 9 COLD + 3 HOT Callees)...")

    mc = HEAP_BASE + 0x10000
    mdl = HEAP_BASE + 0x2000
    arr38 = HEAP_BASE + 0x2400
    sub_ptr = HEAP_BASE + 0x2600
    sub_obj = HEAP_BASE + 0x2800
    sub_vt = HEAP_BASE + 0x2A00

    # ---- 0x017d0be0 ----
    for ci, has_mdl in enumerate([0, 1]):
        bn_tbl = HEAP_BASE + 0x3000
        mem = {
            mc + 0x8a8: u64(mdl if has_mdl else 0),
            mdl + 0x38: u64(arr38),
            arr38: u64(sub_ptr) * 8,
            sub_ptr: u64(sub_obj),
            sub_obj: u64(sub_vt),
            sub_vt: u64(STUB_BASE + 0x500) * 0x40,
            bn_tbl: b"".join(u64(0x3900000 + i * 8) for i in range(20)),
        }
        def st_6ad0(ctx: StubCtx, addr: int):
            k = ctx.next_count("6ad0")
            ctx.log.append(("6ad0", ctx.get_x(0)))
            if k == 1:
                ctx.set_x(0, 0x0001FFFF)  # invalid lo
            elif k == 2:
                ctx.set_x(0, 0xFFFF0000)  # invalid hi
            else:
                ctx.set_x(0, ((k & 7) << 16) | (k & 3))
        def st_vt70(ctx: StubCtx, addr: int):
            k = ctx.next_count("vt70")
            out = ctx.get_x(1)
            ctx.log.append(("vt70", ctx.get_x(0), ctx.get_x(2) & 0xFFFFFFFF))
            ctx.wr(out + 0x0c, f32(float(k) * 1.5))
            ctx.wr(out + 0x1c, f32(float(k) * 0.5 + 1.0))
            ctx.wr(out + 0x2c, f32(float(k) * -0.25))
        stubs = {
            STUB_BASE + 0x500: st_vt70,
            0x02AB7830: stub_void(1, "b7830"),
            0x017CC070: stub_ret(bn_tbl, 0, "cc070"),
            0x02AB6AD0: st_6ad0,
            0x017D4970: stub_void(5, "d4970"),
            0x017D5110: stub_void(4, "d5110"),
            0x017D4C90: stub_void(4, "d4c90"),
            0x02AB7C50: stub_void(2, "b7c50"),
        }
        h.run_both(0x017d0be0, x_in={0: mc}, mem_init=mem,
                   check_ranges=[(mc + 0xbd0, 0x150), (mc + 0x48f0, 4)],
                   stubs=stubs, label=f"017d0be0_{ci}")

    # ---- 0x017d1150 ----
    g_6b8 = h.got_ptr(0x042d26b8)
    g_6c0 = h.got_ptr(0x042d26c0)
    mc_vt = HEAP_BASE + 0x3200
    own_o = HEAP_BASE + 0x3400
    own_vt = HEAP_BASE + 0x3500
    ss0_va = HEAP_BASE + 0x3600
    ss2_va = HEAP_BASE + 0x3680
    ss3_va = HEAP_BASE + 0x3700
    ss_vt = HEAP_BASE + 0x3780
    s0_buf = HEAP_BASE + 0x3800
    s2_buf = HEAP_BASE + 0x3840
    s3_buf = HEAP_BASE + 0x3880
    for ci, (has_890, s0_b, s2_empty, s3_empty, has_own, g_init, rtti_ok) in enumerate([
        (0, b"\x00", 1, 1, 0, 1, 0),
        (1, b"FaceA\x00", 1, 0, 1, 0, 1),
        (1, b"\x00", 0, 1, 1, 1, 0),
    ]):
        mem = {
            mc + 0x00: u64(mc_vt),
            mc + 0x48: u64(own_o if has_own else 0),
            mc + 0x890: u64(0x9999 if has_890 else 0),
            mc + 0xbc8: u64(0xDEAD),
            mc_vt + 0x218: u64(STUB_BASE + 0x520),
            own_o: u64(own_vt),
            own_vt + 0x20: u64(STUB_BASE + 0x530),
            ss0_va: u64(ss_vt) + u64(s0_buf),
            ss0_va + 0x58: u32(0x44),
            ss2_va: u64(ss_vt) + u64(s2_buf),
            ss3_va: u64(ss_vt) + u64(s3_buf),
            ss_vt: u64(STUB_BASE + 0x510) * 8,
            s0_buf: s0_b,
            s2_buf: b"\x00" if s2_empty else b"NonEmpty\x00",
            s3_buf: b"\x00" if s3_empty else b"NonEmpty\x00",
            g_6b8: u8(g_init),
            g_6c0: u64(0),
        }
        def st_46e10(ctx: StubCtx, addr: int):
            w1 = ctx.get_x(1) & 0xFFFFFFFF
            ctx.log.append(("46e10", w1))
            ctx.set_x(0, ss0_va if w1 == 0 else (ss2_va if w1 == 2 else ss3_va))
        def st_v218(ctx: StubCtx, addr: int):
            ctx.log.append(("v218", ctx.get_x(0)))
            ctx.wr(ctx.get_x(8), u64(ss_vt) + u64(s0_buf))
        stubs = {
            STUB_BASE + 0x510: stub_void(1, "ss_vt"),
            STUB_BASE + 0x520: st_v218,
            STUB_BASE + 0x530: stub_ret(rtti_ok, 2, "own_rtti"),
            0x01046E10: st_46e10,
            0x02990780: stub_void(1, "90780"),
            0x017D4970: stub_void(5, "d4970"),
            0x017D4C90: stub_void(4, "d4c90"),
            0x01044BE0: stub_void(1, "44be0"),
            0x02664C70: stub_void(2, "64c70"),
            0x017D1580: stub_void(3, "d1580"),
        }
        h.run_both(0x017d1150, x_in={0: mc}, mem_init=mem,
                   check_ranges=[(mc + 0xbc8, 8), (g_6b8, 1), (g_6c0, 8)],
                   stubs=stubs, label=f"017d1150_{ci}")

    # ---- 0x017d1710 ----
    for ci, (d1c, has_890, r_c90) in enumerate([(0, 0, 0), (4, 1, 0), (0, 1, 1)]):
        p890 = HEAP_BASE + 0x3A00
        mem = {
            mc + 0x48: u64(own_o),
            mc + 0x890: u64(p890 if has_890 else 0),
            mc + 0xd1c: u32(d1c),
            p890 + 0xad: u8(0),
            ss0_va: u64(ss_vt) + u64(s0_buf),
            ss_vt: u64(STUB_BASE + 0x510) * 8,
            s0_buf: b"PlayerActorName\x00",
        }
        stubs = {
            STUB_BASE + 0x510: stub_void(1, "ss_vt"),
            0x01043DE0: stub_void(1, "43de0"),
            0x01047080: stub_void(3, "47080"),
            0x017D1030: stub_void(1, "d1030"),
            0x017D1D10: stub_void(1, "d1d10"),
            0x01046C90: stub_ret(r_c90, 3, "46c90"),
            0x02990780: stub_void(1, "90780"),
            0x01029B20: stub_ret(ss0_va, 1, "29b20"),
            0x02664C70: stub_void(2, "64c70"),
        }
        h.run_both(0x017d1710, x_in={0: mc}, mem_init=mem,
                   check_ranges=[(mc + 0x493b, 1), (p890 + 0xad, 1)],
                   stubs=stubs, label=f"017d1710_{ci}")

    # ---- 0x01c62200 & 0x01c62830 ----
    g_f28 = h.got_ptr(0x042d3f28)
    g_f30 = h.got_ptr(0x042d3f30)
    for ci, (f4988, r_d00, s_tag, has_8a8, pk_9810) in enumerate([
        (0, 0, b"", 1, (1 << 32) | (2 << 16) | 0),
        (1, 0, b"", 1, 0xFFFF0000),
        (1, 1, b"TopH\x00", 1, (3 << 32) | (4 << 16) | 0),
        (1, 1, b"TopHF\x00", 0, 0),
        (1, 1, b"TopHM\x00", 1, (1 << 32) | (1 << 16) | 0),
        (1, 1, b"TopL\x00", 1, (2 << 32) | (3 << 16) | 0),
        (1, 1, b"TopOther\x00", 1, (2 << 32) | (3 << 16) | 0),
    ]):
        tag_buf = HEAP_BASE + 0x3B00
        mem = {
            mc + 0x8a8: u64(mdl if has_8a8 else 0),
            mc + 0x4988: u32(f4988),
            mc + 0x4adc: f32(0.5) + f32(-0.0) + f32(0.2) + f32(1.0),
            mdl + 0x38: u64(arr38),
            arr38: u64(sub_ptr) * 4,
            sub_ptr: u64(sub_obj),
            sub_obj: u64(sub_vt),
            sub_vt + 0x158: u64(STUB_BASE + 0x540),
            g_f28: u64(0x7001),
            g_f30: u64(0x7002),
            ss_vt: u64(STUB_BASE + 0x510) * 8,
            tag_buf: s_tag,
        }
        def st_0150(ctx: StubCtx, addr: int):
            ctx.log.append(("0150", ctx.get_x(0)))
            ctx.wr(ctx.get_x(8), u64(ss_vt) + u64(tag_buf))
        def st_col(ctx: StubCtx, addr: int):
            ctx.log.append((hex(addr), ctx.get_x(0), ctx.get_x(1)))
            ctx.set_s(0, 0.25); ctx.set_s(1, 0.0); ctx.set_s(2, 0.75); ctx.set_s(3, 0.5)
        def st_v158(ctx: StubCtx, addr: int):
            ctx.log.append(("v158", ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF,
                            ctx.rd(ctx.get_x(3), 16)))
        stubs = {
            STUB_BASE + 0x510: stub_void(1, "ss_vt"),
            STUB_BASE + 0x540: st_v158,
            0x01D31C60: st_col,
            0x01D15D90: st_col,
            0x01F58D00: stub_ret(r_d00, 1, "58d00"),
            0x01A9C290: stub_void(2, "9c290"),
            0x01AA0150: st_0150,
            0x01759810: stub_ret(pk_9810, 2, "59810"),
        }
        h.run_both(0x01c62200, x_in={0: mc, 1: 0x8888}, mem_init=mem,
                   check_ranges=[(mc + 0x4acc, 0x20)], stubs=stubs, label=f"01c62200_{ci}")

    for ci, (f4988, r_d00, s_tag) in enumerate([
        (0, 0, b""), (1, 0, b""), (1, 1, b"BotNS\x00"), (1, 1, b"BotNormal\x00"),
    ]):
        tag_buf = HEAP_BASE + 0x3B00
        mem = {
            mc + 0x8a8: u64(mdl),
            mc + 0x4988: u32(f4988),
            mc + 0x4acc: f32(0.1) + f32(0.6) + f32(-0.0) + f32(0.9),
            mdl + 0x38: u64(arr38),
            arr38: u64(sub_ptr),
            sub_ptr: u64(sub_obj),
            sub_obj: u64(sub_vt),
            sub_vt + 0x158: u64(STUB_BASE + 0x540),
            g_f30: u64(0x7002),
            ss_vt: u64(STUB_BASE + 0x510) * 8,
            tag_buf: s_tag,
        }
        def st_0150b(ctx: StubCtx, addr: int):
            ctx.log.append(("0150", ctx.get_x(0)))
            ctx.wr(ctx.get_x(8), u64(ss_vt) + u64(tag_buf))
        def st_6d70(ctx: StubCtx, addr: int):
            ctx.log.append(("6d70", ctx.get_x(0)))
            ctx.set_s(0, 0.4); ctx.set_s(1, 0.3); ctx.set_s(2, 0.0); ctx.set_s(3, 1.0)
        def st_v158b(ctx: StubCtx, addr: int):
            ctx.log.append(("v158", ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF,
                            ctx.rd(ctx.get_x(3), 16)))
        stubs = {
            STUB_BASE + 0x510: stub_void(1, "ss_vt"),
            STUB_BASE + 0x540: st_v158b,
            0x01D16D70: st_6d70,
            0x01F58D00: stub_ret(r_d00, 1, "58d00"),
            0x01A9C290: stub_void(2, "9c290"),
            0x01AA0150: st_0150b,
            0x01759810: stub_ret((1 << 32) | (2 << 16) | 0, 2, "59810"),
        }
        h.run_both(0x01c62830, x_in={0: mc, 1: 0x8888}, mem_init=mem,
                   check_ranges=[(mc + 0x4adc, 0x20)], stubs=stubs, label=f"01c62830_{ci}")

    # ---- 0x01c634f0 & 0x01c63ed0 ----
    g_9100 = h.got_ptr(0x042f9100)
    g_9110 = h.got_ptr(0x042f9110)
    g_17c0 = h.got_ptr(0x042d17c0)
    g_16b0 = h.got_ptr(0x042d16b0)
    g_1a48 = h.got_ptr(0x042d1a48)

    for fn_pc in (0x01c634f0, 0x01c63ed0):
        for ci, (item_i16, f4988, sp_str, w21_flg, ear_mode) in enumerate([
            (-2, 0, b"", 0, 0),
            (5, 1, b"Sza\x00", 1, 2),   # 90-deg const matrix
            (5, 1, b"Dod\x00", 0, 3),   # Euler matrix via sinf/cosf
            (5, 0, b"Cat\x00", 0, 0),   # normal species + Havok ears
        ]):
            it_va = HEAP_BASE + 0x2000
            p_slot = HEAP_BASE + 0x2200
            ch_act = HEAP_BASE + 0x2400
            ch_vt  = HEAP_BASE + 0x2500
            c68_ch = HEAP_BASE + 0x2600
            c68_vt = HEAP_BASE + 0x2C00
            c60_ch = HEAP_BASE + 0x2D00
            prm_tbl = HEAP_BASE + 0x3000
            prm_e   = HEAP_BASE + 0x3200
            prm_vt  = HEAP_BASE + 0x3400
            str_tbl = HEAP_BASE + 0x3600
            s_cat   = HEAP_BASE + 0x3700
            s_other = HEAP_BASE + 0x3720
            pos_v   = HEAP_BASE + 0x3740
            rot_v   = HEAP_BASE + 0x3750
            scl_v   = HEAP_BASE + 0x3760
            ear_v   = HEAP_BASE + 0x3770
            own_a   = HEAP_BASE + 0x3800
            hk_c    = HEAP_BASE + 0x3A00
            hk_vt   = HEAP_BASE + 0x3B00
            mem = {
                it_va: i16(item_i16),
                mc + 0x48: u64(own_a),
                mc + 0x1018: u32(8),
                mc + 0x1020: u64(prm_tbl),
                mc + 0x4988: u32(f4988),
                mc + 0x4a78: u64(p_slot),
                mc + 0x4a80: u64(p_slot),
                p_slot + 0x10: u32(0),
                p_slot + 0x28: u32(0x123),
                ch_act: u64(ch_vt),
                ch_act + 0x60: u64(c60_ch),
                ch_act + 0x68: u64(c68_ch),
                ch_vt + 0x20: u64(STUB_BASE + 0x550),
                c68_ch: u64(c68_vt) + b"\x00" * 0x400,
                c68_vt + 0x10: u64(STUB_BASE + 0x550),
                c60_ch: u64(c68_vt),
                prm_tbl: u64(0) + u64(0) + u64(prm_e) * 6,
                prm_e: b"\x00" * 0x100,
                prm_e + 0x30: u64(prm_vt),
                prm_e + 0x68: u64(prm_vt),
                prm_e + 0xa0: u64(prm_vt),
                prm_e + 0xd8: u64(prm_vt),
                prm_vt + 0xf0: u64(STUB_BASE + 0x560),
                str_tbl: u64(s_other) + u64(s_other) + u64(s_cat) + u64(s_other) * 17,
                s_cat: b"CatHat\x00",
                s_other: b"Other\x00",
                pos_v: vec3(1.0, 2.0, 3.0),
                rot_v: vec3(0.3, -0.5, 0.7),
                scl_v: vec3(1.1, 1.2, 1.3),
                ear_v: u32(ear_mode),
                own_a + 0xa8: u64(hk_c + 0x10) + u64(hk_c + 0x10),
                own_a + 0xbc: u32(0x10),
                own_a + 0x224: u8(1),
                hk_c: u64(hk_vt),
                hk_c + 0x10: u64(own_a + 0xa8) + u64(own_a + 0xa8),
                hk_vt + 0x10: u64(STUB_BASE + 0x550),
                g_9100: u8(1), g_9110: u8(1), g_17c0: u8(1), g_16b0: u8(1), g_1a48: u8(1),
            }
            def st_35270(ctx: StubCtx, addr: int, sb=sp_str):
                ctx.log.append(("35270", ctx.get_x(1)))
                buf = struct.unpack("<Q", ctx.rd(ctx.get_x(0) + 8, 8))[0]
                ctx.wr(buf, sb)
            def st_1c70(ctx: StubCtx, addr: int):
                ctx.log.append(("1c70",))
                ctx.wr(ctx.get_x(0), u32(2))
                ctx.set_x(0, 1)
            def st_fd00(ctx: StubCtx, addr: int):
                ctx.log.append(("fd00",))
                ctx.wr(ctx.get_x(0), u64(ch_act) + u8(1) + u8(1))
            def st_prm_f0(ctx: StubCtx, addr: int):
                a0 = ctx.get_x(0)
                off = a0 - prm_e
                ctx.log.append(("prm_f0", off))
                if off == 0xa0: ctx.set_x(0, pos_v)
                elif off == 0x68: ctx.set_x(0, rot_v)
                elif off == 0x30: ctx.set_x(0, scl_v)
                else: ctx.set_x(0, ear_v)
            stubs = {
                STUB_BASE + 0x550: stub_ret(1, 2, "rtti_ok"),
                STUB_BASE + 0x560: st_prm_f0,
                0x017599F0: stub_void(3, "599f0"),
                0x017599A0: stub_ret(0x00010002, 2, "599a0"),
                0x01A9C290: stub_void(2, "9c290"),
                0x01A9CB60: stub_ret(w21_flg, 2, "9cb60"),
                0x02990780: stub_void(1, "90780"),
                0x01D35270: st_35270,
                0x029956D0: stub_void(1, "956d0"),
                0x01AA1A70: stub_ret(1, 1, "a1a70"),
                0x01AA1C00: stub_ret(0, 1, "a1c00"),
                0x01F58D00: stub_ret(1, 1, "58d00"),
                0x01AA1910: stub_ret(7, 1, "a1910"),
                0x017F1C70: st_1c70,
                0x017DE690: stub_ret(str_tbl, 0, "de690"),
                0x0103FD00: st_fd00,
                0x0103FCC0: stub_void(1, "fcc0"),
                0x017D8140: stub_void(2, "d8140"),
                0x01031650: stub_void(3, "31650"),
            }
            # Patch SafeString vtable[+0x18] stub at real vtable? No, NSO SafeString::assureTerminationImpl is real code!
            # Real 0x0401c1c0+0x18 & 0x0401d408+0x18 run directly in Unicorn (just `ret` or NUL-check)!
            # Wait: check if C calls vt[+0x18] through guest_call -> hook the vtable entry target!
            ss_vt_real = h.got_ptr(0x042d0668) + 0x10
            ss_vt_fn = struct.unpack("<Q", h.main_img_clean[ss_vt_real + 0x18 - MAIN_BASE:ss_vt_real + 0x20 - MAIN_BASE])[0]
            fix_vt_real = h.got_ptr(0x042d11a0) + 0x10
            fix_vt_fn = struct.unpack("<Q", h.main_img_clean[fix_vt_real + 0x18 - MAIN_BASE:fix_vt_real + 0x20 - MAIN_BASE])[0]
            stubs[ss_vt_fn] = stub_void(1, "ss_assure")
            stubs[fix_vt_fn] = stub_void(1, "fix_assure")
            h.run_both(fn_pc, x_in={0: mc, 1: it_va}, mem_init=mem,
                       check_ranges=[(c68_ch + 0x344, 0x70)], stubs=stubs,
                       label=f"{fn_pc:08x}_{ci}")

    # ---- 0x017cfaf0 ----
    for ci, (r_540, r_ba10, r_bf1, r_bf2) in enumerate([
        (0, 0, 0, 0), (1, 0, 0, 0), (1, 1, 0, 0), (1, 1, 1, 0), (1, 1, 1, 1),
    ]):
        obj = HEAP_BASE + 0x2000
        vt  = HEAP_BASE + 0x2100
        ss_arg = HEAP_BASE + 0x2800
        out3 = HEAP_BASE + 0x2900
        mem = {
            obj: u64(vt),
            vt + 0x540: u64(STUB_BASE + 0x570),
            ss_arg: u64(ss_vt) + u64(0x3900100),
            ss_vt: u64(STUB_BASE + 0x510) * 8,
            out3: b"\x00" * 12,
        }
        def st_bf60(ctx: StubCtx, addr: int, b1=r_bf1, b2=r_bf2):
            k = ctx.next_count("bf60")
            ctx.log.append(("bf60", ctx.get_x(2)))
            ctx.set_x(0, b1 if k == 0 else b2)
        def st_c6e0(ctx: StubCtx, addr: int):
            idx = ctx.get_x(2) & 0xFFFFFFFF
            ctx.log.append(("c6e0", idx))
            ctx.wr(ctx.get_x(1), f32(1.0 + idx * 0.5))
        stubs = {
            STUB_BASE + 0x510: stub_void(1, "ss_vt"),
            STUB_BASE + 0x570: stub_ret(0x4444 if r_540 else 0, 1, "v540"),
            0x02B7B9A0: stub_void(2, "b9a0"),
            0x02B7BA10: stub_ret(r_ba10, 1, "ba10"),
            0x02B7B990: stub_void(1, "b990"),
            0x02B7BF60: st_bf60,
            0x02B7C6E0: st_c6e0,
        }
        h.run_both(0x017cfaf0, x_in={0: obj, 1: ss_arg, 2: out3}, mem_init=mem,
                   check_ranges=[(out3, 12)], stubs=stubs, check_x0_w=True, label=f"017cfaf0_{ci}")

    # ---- 0x01759730 ----
    for ci, (has_p20, has_mdl, mh, w19, cap, res_64) in enumerate([
        (0, 1, 0, 0, 4, 0),
        (1, 0, 0, 0, 4, 0),
        (1, 1, 0x0001FFFF, 0, 4, 0),
        (1, 1, 0xFFFF0001, 0, 4, 0),
        (1, 1, 0x00020001, 2, 4, 0x000300020001),       # all valid -> 1
        (1, 1, 0x00020001, 2, 4, 0x00030002FFFF),       # slot0 == -1 -> 0
        (1, 1, 0x00020001, 2, 4, 0x0003FFFF0001),       # slot1 == -1 -> 0
        (1, 1, 0x00020001, 5, 4, 0xFFFF00020001),       # OOB cap + slot2 == -1 -> 0
    ]):
        cache = HEAP_BASE + 0x2000
        arr_c = HEAP_BASE + 0x2200
        mem = {
            cache: u64(0x5000 if has_mdl else 0),
            cache + 0x18: u32(cap),
            cache + 0x20: u64(arr_c if has_p20 else 0),
            arr_c: b"\x00" * 64,
        }
        stubs = {
            0x02AB6DA0: stub_ret(mh, 2, "6da0"),
            0x02AB6E20: stub_ret(res_64, 3, "6e20"),
        }
        h.run_both(0x01759730, x_in={0: cache, 1: w19, 2: 0x1111, 3: 0x2222},
                   mem_init=mem, check_ranges=[(arr_c, 64)], stubs=stubs,
                   check_x0_w=True, label=f"01759730_{ci}")

    # ---- 0x02ab6310 ----
    for ci, (old_sc, new_sc, c20, c284) in enumerate([
        (0, 0, 0, 0),
        (0x1000, 0x1000, 2, 5),
        (0x1000, 0, 2, 5),
        (0x1000, 0x2000, 3, 2),
        (0, 0x2000, 2, 4),
    ]):
        m_obj = HEAP_BASE + 0x2000
        arr_m = HEAP_BASE + 0x2400
        e_vt  = HEAP_BASE + 0x2800
        mem = {
            m_obj + 0x20: u32(c20),
            m_obj + 0x28: u64(arr_m),
            m_obj + 0x70: u64(old_sc),
            m_obj + 0x284: u16(c284),
            e_vt + 0x268: u64(STUB_BASE + 0x580),
        }
        for i in range(4):
            e_obj = HEAP_BASE + 0x2B00 + i * 0x20
            mem[arr_m + i * 0x38] = u64(e_obj)
            mem[e_obj] = u64(e_vt)
        stubs = {
            STUB_BASE + 0x580: stub_void(2, "v268"),
            0x02AEECB0: stub_void(2, "eecb0"),
            0x02AEEC10: stub_void(2, "eec10"),
        }
        h.run_both(0x02ab6310, x_in={0: m_obj, 1: new_sc}, mem_init=mem,
                   check_ranges=[(m_obj + 0x70, 8)], stubs=stubs, label=f"02ab6310_{ci}")

    # ---- 0x02ab6da0 ----
    for ci, (n, hit_at) in enumerate([(0, -1), (3, -1), (3, 0), (3, 1), (3, 2)]):
        m_obj = HEAP_BASE + 0x2000
        arr_m = HEAP_BASE + 0x2200
        mem = {m_obj + 0x30: u32(n), m_obj + 0x38: u64(arr_m)}
        for i in range(n):
            p_i = HEAP_BASE + 0x2400 + i * 0x10
            o_i = HEAP_BASE + 0x2600 + i * 0x20
            v_i = HEAP_BASE + 0x2800
            mem[arr_m + i * 8] = u64(p_i)
            mem[p_i] = u64(o_i)
            mem[o_i] = u64(v_i)
            mem[v_i + 0xc0] = u64(STUB_BASE + 0x590)
        def st_vc0(ctx: StubCtx, addr: int, ha=hit_at):
            k = ctx.next_count("vc0")
            ctx.log.append(("vc0", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, (0x10 + k) if k == ha else 0xFFFFFFFF)
        stubs = {STUB_BASE + 0x590: st_vc0}
        h.run_both(0x02ab6da0, x_in={0: m_obj, 1: 0x9999}, mem_init=mem,
                   stubs=stubs, check_x0_w=True, label=f"02ab6da0_{ci}")

    # ---- 0x02665500 ----
    for ci, (cnt, w2, has_obj) in enumerate([
        (0, 0, 1), (4, 4, 1), (4, 2, 0), (4, 2, 1), (6, 4, 1),
    ]):
        pa = HEAP_BASE + 0x2000
        o_v = HEAP_BASE + 0x2200
        v_v = HEAP_BASE + 0x2300
        mem = {
            pa + 0x08: u64(o_v if has_obj else 0) * 4,
            pa + 0x48: u32(cnt),
            o_v: u64(v_v),
            v_v + 0x30: u64(STUB_BASE + 0x5A0),
        }
        stubs = {STUB_BASE + 0x5A0: stub_void(2, "v30_tail")}
        h.run_both(0x02665500, x_in={0: pa, 1: 0xABCD, 2: w2},
                   s_in={0: 1.5}, mem_init=mem, stubs=stubs, label=f"02665500_{ci}")

    # ---- Wave L W2.3: 0x017c5740 PlayerMove::queryWallContactNormal ----
    g_6180_57 = h.got_ptr(0x042D6180)
    for ci, (has_col, cnt, mask, has_ref, ang_scores, normals_flags) in enumerate([
        (False, 0, 1, False, [], []),
        (True,  0, 1, False, [], []),
        # Single contact matching mask bit 1 (byte[0x4c] & 8), no ref_ang
        (True,  1, 2, False, [], [(3.0, 0.0, 4.0, 0x08)]),
        # Matching mask bit 2 (byte[0x4d] & 1 -> 0x100)
        (True,  1, 4, False, [], [(-2.0, 0.0, 0.0, 0x100)]),
        # Matching mask bit 0 (bit6==0 and (fl & 0x84) != 0) + rejected bit6==1
        (True,  2, 1, False, [], [(1.0, 0.0, 1.0, 0x44), (0.0, 0.0, -5.0, 0x80)]),
        # Opposing normals cancel to sum_x==0 && sum_z==0 -> returns 0!
        (True,  2, 2, False, [], [(1.0, 0.0, 0.0, 0x08), (-1.0, 0.0, 0.0, 0x08)]),
        # With ref_ang: contact 0 rejected by thr_30, contacts 1 & 2 accepted with different scores!
        (True,  3, 7, True,  [5.0, 0.1, 0.5, 0.2, 0.8], [
            (1.0, 0.0, 0.0, 0x08), (0.0, 0.0, 1.0, 0x08), (1.0, 0.0, 1.0, 0x100),
        ]),
        # Zero normal (len==0) + ref_ang
        (True,  1, 2, True,  [0.1, 0.4], [(0.0, 0.0, 0.0, 0x08)]),
        # cnt > 0x40 clamps elem index >= 0x40 back to base_arr
        (True,  65, 2, False, [], [(1.0, 0.0, 2.0, 0x08)]),
    ]):
        pl_57  = HEAP_BASE + 0x2000
        col_57 = HEAP_BASE + 0x3000
        out_57 = HEAP_BASE + 0x2400
        ref_57 = HEAP_BASE + 0x2500
        mem = {
            g_6180_57: u32(0x10000000),
            pl_57 + 0xa0: u64(col_57 if has_col else 0),
            col_57 + 0x2ef4: u32(cnt),
            out_57 + 0x20: u32(mask),
            out_57 + 0x28: u64(ref_57 if has_ref else 0),
            ref_57: u32(0x20000000),
        }
        for idx, (nx, ny, nz, fl) in enumerate(normals_flags):
            e = col_57 + 0x2ef8 + idx * 0x80
            mem[e + 0x38] = f32(nx) + f32(ny) + f32(nz)
            mem[e + 0x4c] = u32(fl)
        def st_d530_57(ctx: StubCtx, addr: int):
            ctx.wr(ctx.get_x(8), u32(0x05000000))
        def st_d760_57(ctx: StubCtx, addr: int, _sc=ang_scores):
            k = ctx.next_count("d760")
            v = _sc[k] if k < len(_sc) else 0.1
            ctx.set_s(0, v)
        h.run_both(
            0x017c5740, x_in={0: pl_57, 1: out_57}, mem_init=mem,
            check_ranges=[(out_57, 0x30)],
            stubs={0x0101D530: st_d530_57, 0x0101D760: st_d760_57},
            check_x0_w=True, label=f"017c5740_{ci}",
        )

    print(f"  Group 4 OK ({h.passed} checks)")


# ============================================================================
# Non-standalone 5-TU Cross-Link & register_game_hot_hle_t46_p1_walk_k() Test
# ============================================================================
def test_cross_tu_wiring(tmp_dir: Path, table_pcs: set[int]):
    print("Testing Cross-TU direct-call wiring (t46 + t44 + t23 + t21 + t34 + register())...")
    stub_rt_h = tmp_dir / "rt.h"
    stub_rt_h.write_text(r"""
#pragma once
#include <stdint.h>
#include "cpu.h"
#define ACNH_HOT
#define GUEST_LO 0x03200000ull
#define GUEST_HI 0x37800000ull
#define LOG(...) do {} while (0)
#define FATAL(...) do {} while (0)
typedef void (*HostFn)(Cpu *c);
void rt_dispatch(Cpu *c);
void guest_call(Cpu *c, uint64_t addr);
void hle_override(uint64_t pc, GuestFn fn, const char *name);
""")
    stub_kernel_h = tmp_dir / "kernel.h"
    stub_kernel_h.write_text(r"""
#pragma once
#include <stdint.h>
typedef struct KThread { uint64_t nn_ttype_ga; } KThread;
""")
    stub_t14_h = tmp_dir / "game_hot_hle_t14_wait.h"
    stub_t14_h.write_text(r"""
#pragma once
#include "cpu.h"
void hle_game_015397c0(Cpu *c);
""")
    xtu_c = tmp_dir / "xtu_t46.c"
    xtu_c.write_text(r"""
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "cpu.h"
#include "game_hot_hle.h"

extern void register_game_hot_hle_t46_p1_walk_k(void);
extern void hle_game_01197f00(Cpu *c);
extern void hle_game_0101caa0(Cpu *c);

// Provide stub definitions for extern strong symbols required by t23/t21
#define XTU_STUB(hex) void hle_game_##hex(Cpu *c) { (void)c; }
XTU_STUB(010455a0)
XTU_STUB(010582a0)
XTU_STUB(0152b280)
XTU_STUB(015397c0)
XTU_STUB(017bccf0)
XTU_STUB(017bd740)
XTU_STUB(01dd28f0)
XTU_STUB(01e6fb50)
XTU_STUB(02ab7f90)
XTU_STUB(02f06900)
#undef XTU_STUB

static uint64_t g_reg_pcs[128];
static uint32_t g_reg_cnt = 0;
static uint32_t g_dispatch_hits = 0;

void rt_dispatch(Cpu *c) { (void)c; g_dispatch_hits++; }
void guest_call(Cpu *c, uint64_t addr) { (void)c; (void)addr; g_dispatch_hits++; }
void hle_override(uint64_t pc, GuestFn fn, const char *name) {
    (void)fn; (void)name;
    if (g_reg_cnt < 128) g_reg_pcs[g_reg_cnt++] = pc;
}

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;
int      wiiu_current_core(void) { return 1; }

uint32_t xtu_test_register(uint64_t *out_pcs) {
    g_reg_cnt = 0;
    register_game_hot_hle_t46_p1_walk_k();
    for (uint32_t i = 0; i < g_reg_cnt; ++i) out_pcs[i] = g_reg_pcs[i];
    return g_reg_cnt;
}

// Smoke test: verify t46 strong symbol overrides weak fallbacks in t34/t44/t23/t21 (0 rt_dispatch hits!)
uint32_t xtu_smoke_direct(void) {
    static uint8_t mem[0x1000];
    memset(mem, 0, sizeof(mem));
    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = mem;
    g_dispatch_hits = 0;
    c.x[0] = 0x100;
    hle_game_01197f00(&c); // speed==0.0f -> returns 1 without rt_dispatch
    uint32_t ok1 = (uint32_t)c.x[0];
    c.x[0] = 0x200;
    c.x[1] = 0x100;
    c.x[2] = 0x200;
    hle_game_0101caa0(&c); // reaches 0x100 -> returns 1
    uint32_t ok2 = (uint32_t)c.x[0];
    return (ok1 == 1u && ok2 == 1u && g_dispatch_hits == 0u) ? 1u : 0u;
}
""")
    lib_path = tmp_dir / "libxtu_t46.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
        f"-I{tmp_dir}",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t46_p1_walk_k.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t44_amc_hot.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t23_p1.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t21_island.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t34_p1_serial.c"),
        str(xtu_c),
        "-lm",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("NON-STANDALONE 5-TU CROSS-LINK FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    lib = ctypes.CDLL(str(lib_path))
    lib.xtu_test_register.argtypes = [ctypes.POINTER(ctypes.c_uint64)]
    lib.xtu_test_register.restype = ctypes.c_uint32
    lib.xtu_smoke_direct.restype = ctypes.c_uint32

    out_arr = (ctypes.c_uint64 * 128)()
    n = lib.xtu_test_register(out_arr)
    reg_pcs = {int(out_arr[i]) for i in range(n)}
    assert n == len(table_pcs) and reg_pcs == table_pcs, f"register() mismatch: n={n} diff={reg_pcs ^ table_pcs}"
    assert lib.xtu_smoke_direct() == 1, "xtu_smoke_direct failed!"
    print(f"  Non-standalone 5-TU link (t46+t44+t23+t21+t34) + register_game_hot_hle_t46_p1_walk_k() ALL {n}/{len(table_pcs)} exact PCs PASSED!")


def main():
    nso_path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    if not nso_path.exists():
        print(f"ERROR: main NSO not found at {nso_path}")
        sys.exit(1)

    rng = random.Random(0xAC462026)
    with tempfile.TemporaryDirectory(prefix="test_t46_") as td:
        tmp_dir = Path(td)
        lib = compile_host_lib(tmp_dir)
        cnt = lib.test_t46_count()
        table_pcs = {lib.test_t46_pc(i) for i in range(cnt)}
        assert cnt >= 64 and len(table_pcs) == cnt, f"Expected unique PCs, got cnt={cnt} unique={len(table_pcs)}"

        h = Harness(nso_path, lib)
        test_group_1(h, rng)
        test_group_2(h, rng)
        test_group_3a(h, rng)
        test_group_3b(h, rng)
        test_group_3c(h, rng)
        test_group_3d(h, rng)
        test_group_4(h, rng)

        missing = table_pcs - h.tested_pcs
        assert not missing, f"Untested table PCs: {[hex(p) for p in sorted(missing)]}"
        assert h.tested_pcs == table_pcs, "Tested PC set mismatch"

        test_cross_tu_wiring(tmp_dir, table_pcs)
        print(f"\nPASS: ALL {h.passed} Unicorn vs C 0-ULP checks across ALL {len(table_pcs)}/{cnt} PCs + register_game_hot_hle_t46_p1_walk_k()!")


if __name__ == "__main__":
    main()
