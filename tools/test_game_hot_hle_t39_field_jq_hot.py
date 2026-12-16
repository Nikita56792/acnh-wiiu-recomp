#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t39_field_jq_hot.c (all 50 registered PCs across Sections A, B, C).

Verifies for EVERY registered PC:
  - 0-ULP exact return registers (x0 / s0..s2)
  - 0-ULP exact guest memory writes across all mutated structs & buffers
  - Exact callee invocation order, target PC, and arguments (x0..x8, s0..s3, stack slots)
  - Strict callee-saved guest register preservation (x19..x30, q8..q15, sp)
  - 100% table coverage assertion (tested_pcs == g_game_hot_hle_t39_field_jq_hot_table PCs)
"""
import os
import ctypes
import math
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
HEAP_SIZE  = 0x00800000
ARENA_SIZE = 0x06D00000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)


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

extern const GameHotHleEntry *game_hot_hle_t39_field_jq_hot_entries(uint32_t *out_count);
extern void hle_game_02a08280(Cpu *c);
extern void hle_game_02a08370(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t39_count(void) {
    uint32_t n = 0;
    game_hot_hle_t39_field_jq_hot_entries(&n);
    return n;
}

uint32_t test_t39_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t39_field_jq_hot_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t39_field_jq_hot_entries(&n);
    for (uint32_t i = 0; i < n; i++) {
        if (e[i].guest_pc == pc) {
            e[i].fn(c);
            return 1;
        }
    }
    if (pc == 0x02a08280u) { hle_game_02a08280(c); return 1; }
    if (pc == 0x02a08370u) { hle_game_02a08370(c); return 1; }
    return 0;
}
"""


def compile_host_lib(tmp_dir: Path) -> ctypes.CDLL:
    harness_c = tmp_dir / "harness_t39.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt39_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t39_field_jq_hot.c"),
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
    lib.test_t39_count.restype = ctypes.c_uint32
    lib.test_t39_pc.argtypes = [ctypes.c_uint32]
    lib.test_t39_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    return lib


def load_relocated_nso(path: Path, base: int) -> tuple[bytes, int]:
    nso = Nso(str(path))
    img = bytearray(nso.image)
    for r_off, r_typ, _sym, r_add in nso.relocs:
        if r_typ == R_AARCH64_RELATIVE:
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


def plt_memcpy_silent(ctx: StubCtx, _addr: int):
    dst = ctx.get_x(0)
    src = ctx.get_x(1)
    n   = ctx.get_x(2)
    if n > 0:
        ctx.wr(dst, ctx.rd(src, n))
    ctx.set_x(0, dst)


def plt_memset_silent(ctx: StubCtx, _addr: int):
    dst = ctx.get_x(0)
    val = ctx.get_x(1) & 0xFF
    n   = ctx.get_x(2)
    if n > 0:
        ctx.wr(dst, bytes([val]) * n)
    ctx.set_x(0, dst)


def make_guard_stubs(ret_acq: int = 1):
    def acq(ctx: StubCtx, addr: int):
        g = ctx.get_x(0)
        ctx.log.append((addr, g))
        ctx.set_x(0, ret_acq)

    def rel(ctx: StubCtx, addr: int):
        g = ctx.get_x(0)
        ctx.log.append((addr, g))
        ctx.wr(g, u8(1))

    return {0x0320E3E0: acq, 0x0320E3F0: rel}


def ret_const(val: int, n_args: int = 1, s_args: int = 0):
    def fn(ctx: StubCtx, addr: int):
        entry = [addr] + [ctx.get_x(i) for i in range(n_args)] + [ctx.get_s_bits(i) for i in range(s_args)]
        ctx.log.append(tuple(entry))
        ctx.set_x(0, val)
    return fn


def log_args(n_args: int = 1, s_args: int = 0):
    def fn(ctx: StubCtx, addr: int):
        entry = [addr] + [ctx.get_x(i) for i in range(n_args)] + [ctx.get_s_bits(i) for i in range(s_args)]
        ctx.log.append(tuple(entry))
    return fn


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

    def rd_clean64(self, va: int) -> int:
        return struct.unpack_from("<Q", self.main_img_clean, va - MAIN_BASE)[0]

    def run_both(
        self,
        pc: int,
        x_in: dict[int, int] = None,
        q_in: dict[int, int] = None,
        mem_init: dict[int, bytes] = None,
        check_ranges: list[tuple[int, int]] = None,
        stubs: dict[int, callable] = None,
        uc_only_stubs: dict[int, callable] = None,
        check_x0: bool = False,
        check_x0_w: bool = False,
        check_s0: bool = False,
        label: str = "",
    ):
        x_in = x_in or {}
        q_in = q_in or {}
        mem_init = mem_init or {}
        check_ranges = check_ranges or []
        stubs = stubs or {}
        uc_only_stubs = uc_only_stubs or {}

        sp_init = STACK_BASE + STACK_SIZE - 0x4000

        main_patches = []
        for addr, data in mem_init.items():
            if MAIN_BASE <= addr < MAIN_BASE + self.main_img_size:
                off = addr - MAIN_BASE
                main_patches.append((addr, bytes(self.main_img_clean[off:off + len(data)])))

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

        default_plt = {0x0320E430: plt_memcpy_silent, 0x0320E440: plt_memset_silent}
        all_uc_stubs = dict(default_plt)
        all_uc_stubs.update(stubs)
        all_uc_stubs.update(uc_only_stubs)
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
        finally:
            for h in hooks:
                self.mu.hook_del(h)
            for s_addr in all_uc_stubs:
                self.mu.ctl_remove_cache(s_addr, s_addr + 4)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_s0 = self.mu.reg_read(UC_QREGS[0]) & 0xFFFFFFFF
        uc_sp = self.mu.reg_read(UC_ARM64_REG_SP)
        uc_mem = {a: bytes(self.mu.mem_read(a, sz)) for a, sz in check_ranges}

        for addr, orig in main_patches:
            self.mu.mem_write(addr, orig)

        # ---- 2. Host C HLE ----
        base_ptr = ctypes.addressof(self.arena)
        ctypes.memset(base_ptr + HEAP_BASE, 0, zero_len)
        ctypes.memset(base_ptr + STACK_BASE, 0, STACK_SIZE)
        for addr, data in mem_init.items():
            ctypes.memmove(base_ptr + addr, data, len(data))

        c_cpu = Cpu()
        c_cpu.mem = base_ptr
        c_cpu.sp = sp_init
        for r in range(9):
            c_cpu.x[r] = x_in.get(r, 0) & 0xFFFFFFFFFFFFFFFF
        for r in range(8):
            val_q = q_in.get(r, 0) & ((1 << 128) - 1)
            qb = val_q.to_bytes(16, "little")
            for k in range(16):
                c_cpu.v[r].b[k] = qb[k]
        for idx, val in enumerate(callee_x_sentinels):
            reg_num = (19 + idx) if idx < 11 else 30
            c_cpu.x[reg_num] = val
        for idx, val in enumerate(callee_v_sentinels):
            qb = val.to_bytes(16, "little")
            for k in range(16):
                c_cpu.v[8 + idx].b[k] = qb[k]

        c_log = []

        def c_get_x(r): return c_cpu.x[r]
        def c_set_x(r, v): c_cpu.x[r] = v & 0xFFFFFFFFFFFFFFFF
        def c_get_q(r): return int.from_bytes(bytes(c_cpu.v[r].b), "little")
        def c_set_q(r, v):
            qb = (v & ((1 << 128) - 1)).to_bytes(16, "little")
            for k in range(16): c_cpu.v[r].b[k] = qb[k]
        def c_get_s_bits(r): return struct.unpack("<I", bytes(c_cpu.v[r].b[:4]))[0]
        def c_set_s_bits(r, u): c_set_q(r, u & 0xFFFFFFFF)
        def c_get_s(r): return bits_f32(c_get_s_bits(r))
        def c_set_s(r, val): c_set_s_bits(r, f32_bits(val))
        def c_get_sp(): return c_cpu.sp
        def c_get_lr(): return c_cpu.x[30]
        def c_rd(a, sz): return ctypes.string_at(base_ptr + a, sz)
        def c_wr(a, b): ctypes.memmove(base_ptr + a, b, len(b))

        c_ctx = StubCtx(c_get_x, c_set_x, c_get_q, c_set_q,
                        c_get_s, c_set_s, c_get_s_bits, c_set_s_bits,
                        c_get_sp, c_get_lr, c_rd, c_wr, c_log)

        all_c_stubs = dict(default_plt)
        all_c_stubs.update(stubs)

        def guest_cb(_cpu_p, addr):
            fn = all_c_stubs.get(addr)
            if fn is None:
                raise RuntimeError(f"Unexpected C guest_call to 0x{addr:08x} in 0x{pc:08x} ({label})")
            fn(c_ctx, addr)

        self._cb_ref = GUEST_CALL_CB(guest_cb)
        self.lib.test_set_guest_callback(self._cb_ref)

        ok = self.lib.test_invoke(pc, ctypes.byref(c_cpu))
        assert ok == 1, f"PC 0x{pc:08x} not found in t39 table"

        c_x0 = c_cpu.x[0]
        c_s0 = c_get_s_bits(0)
        c_sp = c_cpu.sp
        c_mem = {a: ctypes.string_at(base_ptr + a, sz) for a, sz in check_ranges}

        for addr, orig in main_patches:
            ctypes.memmove(base_ptr + addr, orig, len(orig))

        # ---- 3. Strict 0-ULP Comparisons ----
        tag = f"0x{pc:08x} [{label}]"
        if uc_sp != sp_init or c_sp != sp_init:
            raise AssertionError(f"{tag}: SP mismatch uc=0x{uc_sp:x} c=0x{c_sp:x} init=0x{sp_init:x}")

        for idx, expected in enumerate(callee_x_sentinels):
            reg_num = (19 + idx) if idx < 11 else 30
            if c_cpu.x[reg_num] != expected:
                raise AssertionError(
                    f"{tag}: C clobbered callee-saved x{reg_num}: got 0x{c_cpu.x[reg_num]:x}, exp 0x{expected:x}"
                )
        for idx, expected in enumerate(callee_v_sentinels):
            got = int.from_bytes(bytes(c_cpu.v[8 + idx].b), "little")
            if got != expected:
                raise AssertionError(
                    f"{tag}: C clobbered callee-saved q{8+idx}: got 0x{got:x}, exp 0x{expected:x}"
                )

        if check_x0 and uc_x0 != c_x0:
            raise AssertionError(f"{tag}: x0 mismatch uc=0x{uc_x0:016x} c=0x{c_x0:016x}")
        if check_x0_w and (uc_x0 & 0xFFFFFFFF) != (c_x0 & 0xFFFFFFFF):
            raise AssertionError(f"{tag}: w0 mismatch uc=0x{uc_x0 & 0xFFFFFFFF:08x} c=0x{c_x0 & 0xFFFFFFFF:08x}")
        if check_s0 and uc_s0 != c_s0:
            raise AssertionError(f"{tag}: s0 mismatch uc=0x{uc_s0:08x} c=0x{c_s0:08x}")

        if uc_log != c_log:
            raise AssertionError(f"{tag}: call log mismatch!\n  UC: {uc_log}\n  C : {c_log}")

        for a, sz in check_ranges:
            if uc_mem[a] != c_mem[a]:
                for off in range(sz):
                    if uc_mem[a][off] != c_mem[a][off]:
                        raise AssertionError(
                            f"{tag}: mem mismatch at 0x{a+off:08x} (base 0x{a:08x}+0x{off:x}): "
                            f"uc={uc_mem[a][max(0,off-4):off+12].hex()} c={c_mem[a][max(0,off-4):off+12].hex()}"
                        )

        self.passed += 1
        self.tested_pcs.add(pc)


def stub_ang_diff(ctx: StubCtx, addr: int):
    out_p, a, b = ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF
    diff = min((a - b) & 0xFFFFFFFF, (b - a) & 0xFFFFFFFF)
    ctx.log.append((addr, a, b))
    ctx.wr(out_p, u32(diff))


# ============================================================================
# SECTION A TESTS (26 PCs)
# ============================================================================

def test_section_a(h: Harness):
    # 1-6. FieldCol 4-insn attr comparison leaves
    leaf_specs = [
        (0x01186A40, 0x1D),
        (0x01186A50, 0x2E),
        (0x01186B00, 0x25),
        (0x01186C30, 0x08),
        (0x01186C40, 0x2B),
        (0x01186C50, 0x29),
    ]
    for pc, target in leaf_specs:
        for val in (0, target - 1, target, target + 1, 0xFFFFFFFF):
            h.run_both(pc, x_in={0: HEAP_BASE}, mem_init={HEAP_BASE: u32(val)},
                       check_x0=True, label=f"val=0x{val:x}")

    # 7. 0x01186d10: FieldMgr grid query wrapper
    mgr_slot = h.rd_clean64(0x042D0DE8)
    mgr_va = HEAP_BASE + 0x100
    arg_va = HEAP_BASE + 0x1000
    h.run_both(0x01186D10, x_in={0: arg_va}, mem_init={mgr_slot: u64(0)}, check_x0=True, label="mgr_null")
    h.run_both(0x01186D10, x_in={0: arg_va},
               mem_init={mgr_slot: u64(mgr_va), mgr_va + 0xA0: u64(0)}, check_x0=True, label="a0_null")
    h.run_both(0x01186D10, x_in={0: arg_va},
               mem_init={mgr_slot: u64(mgr_va), mgr_va + 0xA0: u64(HEAP_BASE + 0x2000)},
               stubs={0x01163710: ret_const(1, n_args=2)}, check_x0=True, label="forward")

    # 8 & 9. 0x01177e50 & 0x011771f0: FieldCol cliff checks
    fc_va = HEAP_BASE + 0x100
    pos_va = HEAP_BASE + 0x400
    arr48 = HEAP_BASE + 0x1000
    arr58 = HEAP_BASE + 0x3000
    arr68 = HEAP_BASE + 0x5000

    def mk_fc_mem(gx, gz, b58_30=7, b58_31=7, b58_32=7, b58_33=7,
                  b48_30=5, b48_31=5, b48_32=5, b48_33=5, flag68=0,
                  f00=(1.0, 1.0, 1.0), f0c=(1.0, 1.0, 1.0),
                  f18=(1.0, 1.0, 1.0), f24=(1.0, 1.0, 1.0), null58=False, oob=False):
        idx = 4 * gz + gx if (gx >= 0 and gz >= 0) else 0
        cap = 0 if oob else 16
        mem = {
            fc_va + 0x30: u32(4), fc_va + 0x34: u32(4),
            fc_va + 0x40: u32(cap), fc_va + 0x48: u64(arr48),
            fc_va + 0x50: u32(cap), fc_va + 0x58: u64(0 if null58 else arr58),
            fc_va + 0x60: u32(cap), fc_va + 0x68: u64(arr68),
            pos_va + 8: i32(gx), pos_va + 0xC: i32(gz),
        }
        if 0 <= idx < 16:
            e48 = arr48 + idx * 0x34
            e58 = arr58 + idx * 0x34
            mem[e48 + 0x00] = f32(f00[0]) + f32(f00[1]) + f32(f00[2])
            mem[e48 + 0x0C] = f32(f0c[0]) + f32(f0c[1]) + f32(f0c[2])
            mem[e48 + 0x18] = f32(f18[0]) + f32(f18[1]) + f32(f18[2])
            mem[e48 + 0x24] = f32(f24[0]) + f32(f24[1]) + f32(f24[2])
            mem[e48 + 0x30] = u8(b48_30)
            mem[e48 + 0x31] = u8(b48_31)
            mem[e48 + 0x32] = u8(b48_32)
            mem[e48 + 0x33] = u8(b48_33)
            mem[e58 + 0x30] = u8(b58_30)
            mem[e58 + 0x31] = u8(b58_31)
            mem[e58 + 0x32] = u8(b58_32)
            mem[e58 + 0x33] = u8(b58_33)
            mem[arr68 + idx * 4] = u32(flag68)
        return mem

    # W2.5: All 4 FieldCol flat-cliff quadrant leaves (q=0..3)
    for pc_flat, b58k, b48k, fk in [
        (0x01177850, "b58_30", "b48_30", "f00"),
        (0x01177A50, "b58_31", "b48_31", "f0c"),
        (0x01177C50, "b58_32", "b48_32", "f18"),
        (0x01177E50, "b58_33", "b48_33", "f24"),
    ]:
        for lbl, kw in [
            ("flat_hit", { "gx": 1, "gz": 2, b58k: 7, b48k: 5, fk: (2.0, 2.0, 2.0) }),
            ("flat_slope_fail", { "gx": 1, "gz": 2, b58k: 7, b48k: 5, fk: (2.0, 5.0, 2.0) }),
            ("flat_slope_fail2", { "gx": 1, "gz": 2, b58k: 7, b48k: 5, fk: (2.0, 2.0, 9.0) }),
            ("flat_b58_not7", { "gx": 1, "gz": 2, b58k: 3, b48k: 5 }),
            ("flat_b48_not5", { "gx": 1, "gz": 2, b58k: 7, b48k: 4 }),
            ("flat_neg", { "gx": -1, "gz": 0 }),
            ("flat_null58", { "gx": 1, "gz": 1, "null58": True, b48k: 5 }),
            ("flat_oob", { "gx": 1, "gz": 1, "oob": True }),
        ]:
            h.run_both(pc_flat, x_in={0: fc_va, 1: pos_va}, mem_init=mk_fc_mem(**kw),
                       check_x0=True, label=f"{pc_flat:x}_{lbl}")

    # W2.5: All 4 FieldCol slope-cliff quadrant leaves (q=0..3)
    for pc_slope, b58k, b48k, fk in [
        (0x01176FD0, "b58_30", "b48_30", "f00"),
        (0x011771F0, "b58_31", "b48_31", "f0c"),
        (0x01177410, "b58_32", "b48_32", "f18"),
        (0x01177630, "b58_33", "b48_33", "f24"),
    ]:
        for lbl, kw in [
            ("slope_hit", { "gx": 2, "gz": 1, b58k: 7, b48k: 5, fk: (1.0, 4.0, 1.0) }),
            ("slope_hit_d2", { "gx": 2, "gz": 1, b58k: 7, b48k: 5, fk: (1.0, 1.0, 5.0) }),
            ("slope_flat_miss", { "gx": 2, "gz": 1, b58k: 7, b48k: 5, fk: (1.0, 1.0, 1.0) }),
            ("slope_flag68_blk", { "gx": 2, "gz": 1, b58k: 7, b48k: 5, "flag68": 1, fk: (1.0, 4.0, 1.0) }),
            ("slope_b58_not7", { "gx": 2, "gz": 1, b58k: 2, b48k: 5 }),
            ("slope_b48_not5", { "gx": 2, "gz": 1, b58k: 7, b48k: 6 }),
            ("slope_neg", { "gx": -1, "gz": 1 }),
        ]:
            h.run_both(pc_slope, x_in={0: fc_va, 1: pos_va}, mem_init=mk_fc_mem(**kw),
                       check_x0=True, label=f"{pc_slope:x}_{lbl}")

    # 10. 0x011752c0 & W2.5 0x01174680: FieldCol boundary classifiers (quad 1 & quad 3)
    pos_a = HEAP_BASE + 0x400
    pos_b = HEAP_BASE + 0x440
    for lbl, w1, w2, w5, mem_extra, ret_6d10 in [
        ("case1_1d_2e", 0x1D, 0, 0, dict(gx=1, gz=1, b48_31=0x2E, b58_31=7), [0, 0]),
        ("case1_cliff", 0x01, 0, 0, dict(gx=1, gz=1, b58_31=7, b58_33=7, b48_31=5, b48_33=5, f24=(1.0, 1.0, 1.0), f0c=(1.0, 4.0, 1.0)), [0, 0]),
        ("case2_25", 0x01, 0, 0, dict(gx=1, gz=1, b58_31=0x25, b48_31=0), [0, 0]),
        ("case3_29_2b", 0x29, 0x2B, 0, dict(gx=1, gz=1, b58_31=1, b48_31=1), [0, 0]),
        ("case4_08", 0x01, 0, 0, dict(gx=1, gz=1, b58_31=7, b48_31=0x08), [0, 0]),
        ("case5_grid", 0x01, 0, 1, dict(gx=1, gz=1, b58_31=1, b48_31=1), [0, 1]),
        ("case5_grid_no", 0x01, 0, 1, dict(gx=1, gz=1, b58_31=1, b48_31=1), [1, 1]),
        ("none", 0x01, 0x02, 0, dict(gx=1, gz=1, b58_31=1, b48_31=1), [0, 0]),
    ]:
        mem = mk_fc_mem(**mem_extra)
        mem[pos_b + 8] = i32(mem_extra["gx"])
        mem[pos_b + 0xC] = i32(mem_extra["gz"])
        seq = list(ret_6d10)
        def _mk_6d10(vals):
            def fn(ctx, addr):
                i = len(ctx.log)
                ctx.log.append((addr, ctx.get_x(0)))
                ctx.set_x(0, vals[min(i, len(vals) - 1)])
            return fn
        h.run_both(0x011752C0, x_in={0: fc_va, 1: w1, 2: w2, 3: pos_a, 4: pos_b, 5: w5},
                   mem_init=mem, stubs={0x01186D10: _mk_6d10(seq)}, check_x0=True, label=lbl)

    for lbl, w1, w2, w5, mem_extra, ret_6d10 in [
        ("4680_case1_1d_2e", 0x1D, 0, 0, dict(gx=1, gz=1, b48_33=0x2E, b58_33=7), [0, 0]),
        ("4680_case1_cliff", 0x01, 0, 0, dict(gx=1, gz=1, b58_31=7, b58_33=7, b48_31=5, b48_33=5, f0c=(1.0, 1.0, 1.0), f24=(1.0, 4.0, 1.0)), [0, 0]),
        ("4680_case2_25", 0x01, 0, 0, dict(gx=1, gz=1, b58_33=0x25, b48_33=0), [0, 0]),
        ("4680_case3_29_2b", 0x29, 0x2B, 0, dict(gx=1, gz=1, b58_33=1, b48_33=1), [0, 0]),
        ("4680_case4_08", 0x01, 0, 0, dict(gx=1, gz=1, b58_33=7, b48_33=0x08), [0, 0]),
        ("4680_case5_grid", 0x01, 0, 1, dict(gx=1, gz=1, b58_33=1, b48_33=1), [0, 1]),
        ("4680_case5_grid_no", 0x01, 0, 1, dict(gx=1, gz=1, b58_33=1, b48_33=1), [1, 1]),
        ("4680_none", 0x01, 0x02, 0, dict(gx=1, gz=1, b58_33=1, b48_33=1), [0, 0]),
    ]:
        mem = mk_fc_mem(**mem_extra)
        mem[pos_b + 8] = i32(mem_extra["gx"])
        mem[pos_b + 0xC] = i32(mem_extra["gz"])
        seq = list(ret_6d10)
        def _mk_6d10_b(vals):
            def fn(ctx, addr):
                i = len(ctx.log)
                ctx.log.append((addr, ctx.get_x(0)))
                ctx.set_x(0, vals[min(i, len(vals) - 1)])
            return fn
        h.run_both(0x01174680, x_in={0: fc_va, 1: w1, 2: w2, 3: pos_a, 4: pos_b, 5: w5},
                   mem_init=mem, stubs={0x01186D10: _mk_6d10_b(seq)}, check_x0=True, label=lbl)

    # 11 & 12. 0x0101c510 & 0x0101c520: atan2Idx
    def stub_atan(ctx, addr):
        b0 = ctx.get_s_bits(0)
        ctx.log.append((addr, b0))
        ctx.set_x(0, (b0 ^ 0x12345678) & 0x3FFFFFFF)

    for s0, s1 in [
        (0.0, 0.0), (-0.0, -0.0), (1.0, 2.0), (2.0, 1.0), (-1.0, 2.0), (-2.0, 1.0),
        (1.0, -2.0), (2.0, -1.0), (-1.0, -2.0), (-2.0, -1.0), (-1.0, -1.0), (1.0, 1.0),
        (0.0, -1.0), (-1.0, 0.0), (float("nan"), 1.0), (1.0, float("nan")),
    ]:
        h.run_both(0x0101C520, q_in={0: f32_bits(s0), 1: f32_bits(s1)},
                   stubs={0x0298B400: stub_atan}, check_x0=True, label=f"y={s0},x={s1}")

    h.run_both(0x0101C510, q_in={0: f32_bits(1.5), 1: f32_bits(-2.5)},
               stubs={0x0101C520: ret_const(0xCAFEBABE, n_args=0, s_args=2)},
               check_x0=True, label="swap_tail")

    # 13. 0x011587d0: FieldCol vertex/cluster builder
    fc2 = HEAP_BASE + 0x1000
    p0 = HEAP_BASE + 0x100
    p1 = HEAP_BASE + 0x120
    p2 = HEAP_BASE + 0x140

    # Case A: brand-new cluster from empty
    mem_87d0_new = {
        p0: f32(1.0) + f32(5.0) + f32(2.0),
        p1: f32(4.0) + f32(6.0) + f32(2.0),
        p2: f32(1.0) + f32(3.0) + f32(2.0),  # same (x,z) as p0 with lower y!
        fc2 + 0x266C: u32(0),
        fc2 + 0x2670: u32(0),
    }
    h.run_both(0x011587D0, x_in={0: fc2, 1: 0x10000000, 2: p0, 3: p1, 4: p2},
               mem_init=mem_87d0_new, check_ranges=[(fc2 + 0x266C, 0x100)],
               stubs={0x0101C640: stub_ang_diff}, label="new_cluster_dedup_miny")

    # Case B: merge 2 existing clusters
    mem_87d0_m = {
        p0: f32(1.0) + f32(2.0) + f32(2.0),
        p1: f32(5.0) + f32(3.0) + f32(6.0),
        p2: f32(9.0) + f32(4.0) + f32(10.0),
        fc2 + 0x266C: u32(3),
        fc2 + 0x2670: u32(2),
        fc2 + 0x2674: f32(1.0) + f32(8.0) + f32(2.0) + u32(3) + u32(0x10000000) + u32(0),
        fc2 + 0x2674 + 0x18: f32(5.0) + f32(1.0) + f32(6.0) + u32(1) + u32(0x50000000) + u32(0),
    }
    h.run_both(0x011587D0, x_in={0: fc2, 1: 0x10000000, 2: p0, 3: p1, 4: p2},
               mem_init=mem_87d0_m, check_ranges=[(fc2 + 0x266C, 0x100)],
               stubs={0x0101C640: stub_ang_diff}, label="merge_clusters")
    # Case C: capacity full (cnt == 0x40)
    mem_87d0_full = dict(mem_87d0_new)
    mem_87d0_full[fc2 + 0x2670] = u32(0x40)
    h.run_both(0x011587D0, x_in={0: fc2, 1: 0x10000000, 2: p0, 3: p1, 4: p2},
               mem_init=mem_87d0_full, check_ranges=[(fc2 + 0x266C, 0x20)],
               stubs={0x0101C640: stub_ang_diff}, label="cap_full_0x40")

    # 14. 0x0115cf80: FieldCol wall/edge builder
    fc3 = HEAP_BASE + 0x10000
    def stub_emit_quad(ctx, addr):
        # Log the 4 emitted quad vertices (4 x 12 bytes) + args
        v0 = ctx.rd(ctx.get_x(1), 12)
        v1 = ctx.rd(ctx.get_x(2), 12)
        v2 = ctx.rd(ctx.get_x(3), 12)
        v3 = ctx.rd(ctx.get_x(4), 12)
        ctx.log.append((addr, ctx.get_x(0), v0.hex(), v1.hex(), v2.hex(), v3.hex(),
                        ctx.get_x(5), ctx.get_x(6), ctx.get_x(7)))

    def stub_atan2_swap(ctx, addr):
        x, z = ctx.get_s(0), ctx.get_s(1)
        ctx.log.append((addr, ctx.get_s_bits(0), ctx.get_s_bits(1)))
        ang = int((math.atan2(x, z) / (2 * math.pi)) * (1 << 32)) & 0xFFFFFFFF
        ctx.set_x(0, ang)

    # Early-exit cases
    h.run_both(0x0115CF80, x_in={0: HEAP_BASE, 1: fc3}, mem_init={fc3 + 0xE4: u32(0)}, label="empty")
    h.run_both(0x0115CF80, x_in={0: HEAP_BASE, 1: fc3},
               mem_init={fc3 + 0xE4: u32(1), fc3 + 0x2C: f32(0.0), fc3 + 0x4CC8: u8(1)}, label="small_r")
    h.run_both(0x0115CF80, x_in={0: HEAP_BASE, 1: fc3},
               mem_init={fc3 + 0xE4: u32(1), fc3 + 0x2C: f32(10.0), fc3 + 0x4CC8: u8(0)}, label="flag_off")

    # Full run with 1 tri + 2 vertices producing single quad and L-quads
    for lbl, vA_xz, vB_xz, clA, clB, f14 in [
        ("single_axis_quad", (0.0, 0.0), (5.0, 0.0), 1, 2, 0),
        ("L_quad_pos", (0.0, 0.0), (4.0, 3.0), 1, 2, 0),
        ("L_quad_neg", (4.0, 3.0), (0.0, 0.0), 1, 2, 0),
        ("same_cluster_opp", (0.0, 0.0), (5.0, 0.0), 1, 1, 0),
        ("both_b14", (0.0, 0.0), (5.0, 4.0), 1, 2, 1),
    ]:
        mem_cf = {
            fc3 + 0x08: f32(2.0) + f32(0.0) + f32(-5.0),
            fc3 + 0x2C: f32(10.0),
            fc3 + 0xE4: u32(1),
            fc3 + 0xE8 + 0x10: f32(10.0) + f32(0.0) + f32(10.0),
            fc3 + 0xE8 + 0x1C: f32(11.0) + f32(0.0) + f32(10.0),
            fc3 + 0xE8 + 0x28: f32(10.0) + f32(0.0) + f32(11.0),
            fc3 + 0xE8 + 0x40: f32(0.6) + f32(0.0) + f32(0.8),
            fc3 + 0xE8 + 0x68: u8(0),
            fc3 + 0x24E8: u32(1),
            fc3 + 0x24EC: f32(1.0) + f32(2.0) + f32(3.0),
            fc3 + 0x2670: u32(2),
            fc3 + 0x2674: f32(vA_xz[0]) + f32(1.0) + f32(vA_xz[1]) + u32(clA) + u32(0x40000000) + u8(f14) + u8(0),
            fc3 + 0x2674 + 0x18: f32(vB_xz[0]) + f32(2.0) + f32(vB_xz[1]) + u32(clB) + u32(0xC0000000) + u8(f14) + u8(0),
            fc3 + 0x4CC8: u8(1),
        }
        h.run_both(0x0115CF80, x_in={0: HEAP_BASE, 1: fc3}, mem_init=mem_cf,
                   stubs={
                       0x0101C510: stub_atan2_swap,
                       0x0101C640: stub_ang_diff,
                       0x011587D0: log_args(n_args=5),
                       0x01159740: log_args(n_args=2),
                       0x01176B10: stub_emit_quad,
                   }, label=lbl)
    # 3-vertex occlusion & flag-mismatch test
    mem_cf3 = {
        fc3 + 0x08: f32(2.0) + f32(0.0) + f32(-5.0),
        fc3 + 0x2C: f32(10.0),
        fc3 + 0xE4: u32(1),
        fc3 + 0xE8 + 0x10: f32(0.0) + f32(0.0) + f32(0.0),
        fc3 + 0xE8 + 0x1C: f32(2.0) + f32(0.0) + f32(0.0),
        fc3 + 0xE8 + 0x28: f32(0.0) + f32(0.0) + f32(1.0),
        fc3 + 0xE8 + 0x40: f32(0.0) + f32(0.0) + f32(0.0),
        fc3 + 0x2670: u32(3),
        fc3 + 0x2674: f32(0.0) + f32(1.0) + f32(0.0) + u32(1) + u32(0x40000000) + u8(0) + u8(0),
        fc3 + 0x2674 + 0x18: f32(5.0) + f32(1.0) + f32(0.0) + u32(2) + u32(0xC0000000) + u8(0) + u8(0),
        fc3 + 0x2674 + 0x30: f32(2.0) + f32(1.0) + f32(0.0) + u32(1) + u32(0x40000000) + u8(0) + u8(0),
        fc3 + 0x4CC8: u8(1),
    }
    h.run_both(0x0115CF80, x_in={0: HEAP_BASE, 1: fc3}, mem_init=mem_cf3,
               stubs={
                   0x0101C510: stub_atan2_swap,
                   0x0101C640: stub_ang_diff,
                   0x011587D0: log_args(n_args=5),
                   0x01159740: log_args(n_args=2),
                   0x01176B10: stub_emit_quad,
               }, label="3vtx_occlusion")

    # 15. 0x010192e0: Cylinder-cylinder intersection
    c0, c1, out_v = HEAP_BASE + 0x100, HEAP_BASE + 0x200, HEAP_BASE + 0x300
    for lbl, a, b, want_out in [
        ("hit_normal", (1.0, 0.0, 2.0, 3.0, 5.0), (3.0, 1.0, 4.0, 2.5, 4.0), True),
        ("hit_coincident", (2.0, 1.0, 3.0, 1.0, 4.0), (2.0, 2.0, 3.0, 1.0, 4.0), True),
        ("miss_y_lo", (0.0, 0.0, 0.0, 5.0, 1.0), (0.0, 5.0, 0.0, 5.0, 1.0), True),
        ("miss_y_hi", (0.0, 10.0, 0.0, 5.0, 1.0), (0.0, 0.0, 0.0, 5.0, 1.0), True),
        ("miss_rad", (0.0, 0.0, 0.0, 1.0, 5.0), (10.0, 0.0, 0.0, 1.0, 5.0), True),
        ("hit_null_out", (1.0, 0.0, 2.0, 3.0, 5.0), (3.0, 1.0, 4.0, 2.5, 4.0), False),
    ]:
        mem = {
            c0 + 8: f32(a[0]) + f32(a[1]) + f32(a[2]) + f32(a[3]) + f32(a[4]),
            c1 + 8: f32(b[0]) + f32(b[1]) + f32(b[2]) + f32(b[3]) + f32(b[4]),
        }
        h.run_both(0x010192E0, x_in={0: c0, 1: c1, 2: out_v if want_out else 0},
                   mem_init=mem, check_ranges=[(out_v, 16)], check_x0=True, label=lbl)

    # 16. 0x01197130: FieldCol actor push-out solver
    a0, a1, p_hit, p_push = HEAP_BASE + 0x100, HEAP_BASE + 0x300, HEAP_BASE + 0x500, HEAP_BASE + 0x600
    def stub_sinf(ctx, addr):
        x = ctx.get_s(0)
        ctx.log.append((addr, ctx.get_s_bits(0)))
        ctx.set_s(0, math.sin(x))
    def stub_cosf(ctx, addr):
        x = ctx.get_s(0)
        ctx.log.append((addr, ctx.get_s_bits(0)))
        ctx.set_s(0, math.cos(x))

    h.run_both(0x01197130, x_in={0: a0, 1: 0, 2: p_hit, 3: p_push}, check_x0=True, label="null_a1")
    h.run_both(0x01197130, x_in={0: a0, 1: a1, 2: p_hit, 3: p_push},
               mem_init={a0 + 0x64: u32(1), a1 + 0x68: u32(2)}, check_x0=True, label="mask_miss")
    h.run_both(0x01197130, x_in={0: a0, 1: a1, 2: p_hit, 3: p_push},
               mem_init={a0 + 0x64: u32(3), a1 + 0x68: u32(1)},
               stubs={0x010192E0: ret_const(0, n_args=3)}, check_x0=True, label="cyl_miss")
    # Normal push-out
    h.run_both(0x01197130, x_in={0: a0, 1: a1, 2: p_hit, 3: p_push},
               mem_init={
                   a0 + 0x64: u32(3), a1 + 0x68: u32(1),
                   a0 + 0xE0: f32(1.0) + f32(0.0) + f32(2.0) + f32(3.0),
                   a1 + 0xE0: f32(3.0) + f32(0.0) + f32(5.0) + f32(2.5),
                   p_push: f32(0.25) + f32(0.5) + f32(-0.75),
               },
               check_ranges=[(p_push, 16)],
               stubs={0x010192E0: ret_const(1, n_args=3)}, check_x0=True, label="push_normal")
    # Degenerate coincident push-out (calls sinf/cosf)
    h.run_both(0x01197130, x_in={0: a0, 1: a1, 2: p_hit, 3: p_push},
               mem_init={
                   a0 + 0x64: u32(3), a1 + 0x68: u32(1),
                   a1 + 0x54: u32(0x12345678),
                   a0 + 0xE0: f32(2.0) + f32(0.0) + f32(3.0) + f32(1.5),
                   a1 + 0xE0: f32(2.0) + f32(0.0) + f32(3.0) + f32(2.5),
                   p_push: f32(1.0) + f32(2.0) + f32(3.0),
               },
               check_ranges=[(p_push, 16)],
               stubs={0x010192E0: ret_const(1, n_args=3), 0x0320E580: stub_sinf, 0x0320E590: stub_cosf},
               check_x0=True, label="push_coincident")

    # 17. 0x0115eb10: pure ret
    h.run_both(0x0115EB10, x_in={0: HEAP_BASE}, label="ret")

    # 18. 0x0115e200: recursive quicksort of triangles (Wave L W2.4: real unstubbed ARM64 parity!)
    qobj = HEAP_BASE + 0x1000
    dir_v = HEAP_BASE + 0x100
    import random
    rng_q = random.Random(0x115E200)
    qsort_cases = [
        ("qsort_5",       0,  4, (1.0, 0.0), [(0.1, 0.99), (0.99, 0.1), (0.5, 0.86), (-0.8, 0.6), (0.8, 0.6)]),
        ("qsort_ties_16", 0, 15, (0.6, 0.8), [
            (1.0, 0.0), (0.0, 1.0), (1.0, 0.0), (-1.0, 0.0), (0.5, 0.5), (0.5, 0.5),
            (0.0, -1.0), (1.0, 0.0), (-0.5, 0.5), (0.5, 0.5), (0.0, 1.0), (-1.0, 0.0),
            (0.2, 0.9), (0.2, 0.9), (0.9, -0.2), (0.5, 0.5),
        ]),
        ("qsort_rev_12",  0, 11, (1.0, 0.0), [(-1.0 + i * 0.18, 0.5) for i in range(12)]),
        ("qsort_sub",     3, 12, (-0.7, 0.7), [(rng_q.uniform(-2.0, 2.0) or 0.1, rng_q.uniform(-2.0, 2.0) or 0.1) for _ in range(16)]),
        ("qsort_full_64", 0, 63, (0.3, -0.95), [(rng_q.uniform(-3.0, 3.0) or 0.25, rng_q.uniform(-3.0, 3.0) or 0.25) for _ in range(64)]),
    ]
    for qlabel, qlo, qhi, (dvx, dvz), norms in qsort_cases:
        mem_q = {dir_v: f32(dvx) + f32(dvz)}
        for i, (nx, nz) in enumerate(norms):
            e = qobj + 0xE8 + i * 0x90
            # Fill unique sentinel vtables/padding AND distinct payloads across the whole 0x90 struct!
            raw = bytearray(0x90)
            struct.pack_into("<Q", raw, 0x00, 0xDEAD000000000000 | i)  # outer vtable (untouched)
            struct.pack_into("<Q", raw, 0x08, 0xCAFE000000000000 | i)  # tri vtable (untouched)
            for k in range(9):
                struct.pack_into("<f", raw, 0x10 + k * 4, float(i * 10 + k))
            struct.pack_into("<I", raw, 0x34, 0x55AA0000 | i)          # pad (untouched)
            struct.pack_into("<Q", raw, 0x38, 0xBEEF000000000000 | i)  # plane vtable (untouched)
            struct.pack_into("<ffff", raw, 0x40, nx, float(i) * 0.25, nz, float(-i))
            struct.pack_into("<QQQB", raw, 0x50, 0x1000 + i, 0x2000 + i, 0x3000 + i, (i + 1) & 0xFF)
            for p in range(0x69, 0x70):
                raw[p] = (0xA0 + i) & 0xFF                             # pad (untouched)
            struct.pack_into("<Q", raw, 0x70, 0xFEED000000000000 | i)  # UnitPos vtable (untouched)
            struct.pack_into("<ii", raw, 0x78, i * 3 - 10, i * 7 + 5)
            struct.pack_into("<IIQ", raw, 0x80, 0xAA00 + i, 0x7700 + i, 0xBB00 + i)
            mem_q[e] = bytes(raw)
        # No stubs at all: Unicorn executes REAL ARM64 0x0101ad50/ae40/adc0/a440/a3a0/a400 + 0x0152b3a0/b400/b3e0!
        h.run_both(0x0115E200, x_in={0: HEAP_BASE, 1: qobj, 2: dir_v, 3: qlo, 4: qhi},
                   mem_init=mem_q, check_ranges=[(qobj + 0xE8, len(norms) * 0x90)],
                   stubs={}, label=qlabel)

    # 19. 0x0118ba40: FieldMgr active flag query
    h.run_both(0x0118BA40, mem_init={mgr_slot: u64(0)}, check_x0=True, label="null_mgr")
    h.run_both(0x0118BA40, mem_init={mgr_slot: u64(mgr_va), mgr_va + 0xA0: u64(0)}, check_x0=True, label="null_a0")
    h.run_both(0x0118BA40, mem_init={mgr_slot: u64(mgr_va), mgr_va + 0xA0: u64(1), mgr_va + 0xF10: u8(0)}, check_x0=True, label="zero")
    h.run_both(0x0118BA40, mem_init={mgr_slot: u64(mgr_va), mgr_va + 0xA0: u64(1), mgr_va + 0xF10: u8(5)}, check_x0=True, label="active")

    # 20. 0x01747fc0: Field light/cluster cell inserter (0-call leaf!)
    g_slot = h.rd_clean64(0x042D0780)
    g_p1 = HEAP_BASE + 0x100
    g_p2 = HEAP_BASE + 0x200
    obj_l = HEAP_BASE + 0x1000
    coord_l = HEAP_BASE + 0x1400
    arr290 = HEAP_BASE + 0x2000
    arr298 = HEAP_BASE + 0x3000
    arr2b0 = HEAP_BASE + 0x4000
    # Note: g_p2 + 0x7a129c must be inside HEAP_SIZE (0x800000 -> up to 0x6c00000)
    def mk_light_mem(cnt, slots, vals, new_id, new_val):
        mem = {
            g_slot: u64(g_p1),
            g_p1 + 0x88: u64(g_p2),
            g_p2 + 0x7A129C: u32(2),
            g_p2 + 0x7A12A4: u32(3),
            coord_l: u32(1) + u32(1) + u32(1), # idx = (3*1 + 1)*2 + 1 = 9
            obj_l + 0x290: u64(arr290),
            obj_l + 0x298: u64(arr298),
            obj_l + 0x2B0: u64(arr2b0),
        }
        cell = arr290 + 9 * 0x20
        mem[cell] = u32(cnt)
        for i, sid in enumerate(slots):
            mem[cell + 4 + i * 4] = u32(sid)
        for sid, v in vals.items():
            mem[arr2b0 + sid * 16 + 0xC] = f32(v)
            mem[arr298 + sid * 16] = u64(0xDEAD0000 + sid) + u32(0xBEEF) + u32(0x100 + sid)
        mem[arr2b0 + new_id * 16 + 0xC] = f32(new_val)
        mem[arr298 + new_id * 16] = u64(0xCAFE0000) + u32(0xFACE) + u32(0x7777)
        return mem

    h.run_both(0x01747FC0, x_in={0: obj_l, 1: coord_l, 2: 8},
               mem_init=mk_light_mem(3, [1, 2, 3], {1: 1.0, 2: 2.0, 3: 3.0}, 8, 4.0),
               check_ranges=[(arr290 + 9 * 0x20, 0x20)], label="insert_nonfull")
    h.run_both(0x01747FC0, x_in={0: obj_l, 1: coord_l, 2: 8},
               mem_init=mk_light_mem(7, [1, 2, 3, 4, 5, 6, 7],
                                     {1: 5.0, 2: 4.0, 3: 1.5, 4: 6.0, 5: 2.0, 6: 7.0, 7: 8.0}, 8, 3.0),
               check_ranges=[(arr290 + 9 * 0x20, 0x20), (arr298, 0x100)], label="evict_slot2")
    h.run_both(0x01747FC0, x_in={0: obj_l, 1: coord_l, 2: 8},
               mem_init=mk_light_mem(7, [1, 2, 3, 4, 5, 6, 7],
                                     {1: 0.5, 2: 4.0, 3: 5.0, 4: 6.0, 5: 7.0, 6: 8.0, 7: 9.0}, 8, 3.0),
               check_ranges=[(arr290 + 9 * 0x20, 0x20), (arr298, 0x100)], label="slot0_protected_evict_self")
    h.run_both(0x01747FC0, x_in={0: obj_l, 1: coord_l, 2: 8},
               mem_init=mk_light_mem(7, [1, 2, 3, 4, 5, 6, 7],
                                     {1: 5.0, 2: 6.0, 3: 7.0, 4: 8.0, 5: 9.0, 6: 10.0, 7: 11.0}, 8, 1.0),
               check_ranges=[(arr290 + 9 * 0x20, 0x20), (arr298, 0x100)], label="new_is_smallest_evict_self")

    # 21-24. 0x0152e910, 0x0152e960, 0x014db950, 0x014db9d0
    tr = HEAP_BASE + 0x1000
    vt = HEAP_BASE + 0x2000
    for idx_ret in (0, 1, 2):
        h.run_both(0x0152E910, x_in={0: tr},
                   mem_init={tr + 0x190: u64(vt), vt + 8: u64(STUB_BASE + 0x10)},
                   stubs={
                       STUB_BASE + 0x10: ret_const(idx_ret, n_args=1),
                       0x0152D260: ret_const(0x42, n_args=2),
                   }, check_x0=True, label=f"idx={idx_ret}")

    for flg in (0, 1):
        h.run_both(0x0152E960, x_in={0: tr},
                   mem_init={tr + 0x190: u64(vt), tr + 0x1A4: u8(flg),
                             vt: u64(STUB_BASE + 0x20), vt + 8: u64(STUB_BASE + 0x30)},
                   check_ranges=[(tr + 0x198, 4)],
                   stubs={
                       STUB_BASE + 0x20: ret_const(0x1111, n_args=1),
                       STUB_BASE + 0x30: ret_const(0x2222, n_args=1),
                   }, label=f"flg={flg}")

    slot_mem = {tr + 0x60 + i * 8: u64(HEAP_BASE + 0x3000 + i * 0x100 if (i % 2 == 0 or i == 7) else 0)
                for i in range(8)}
    h.run_both(0x014DB950, x_in={0: tr}, mem_init=slot_mem,
               stubs={0x0152E910: log_args(n_args=1)}, check_x0=True, label="8slots")
    h.run_both(0x014DB9D0, x_in={0: tr}, mem_init=slot_mem,
               stubs={0x0152E960: log_args(n_args=1)}, label="8slots_tail")
    slot_mem_null7 = dict(slot_mem)
    slot_mem_null7[tr + 0x98] = u64(0)
    h.run_both(0x014DB9D0, x_in={0: tr}, mem_init=slot_mem_null7,
               stubs={0x0152E960: log_args(n_args=1)}, label="8slots_null7")

    # 25 & 26. 0x01b12d20 & 0x01b26270
    h.run_both(0x01B12D20, x_in={0: HEAP_BASE + 0x100},
               stubs={0x01B26270: log_args(n_args=1)}, label="thunk8")
    b_obj = HEAP_BASE + 0x200
    h.run_both(0x01B26270, x_in={0: b_obj},
               mem_init={b_obj: u64(HEAP_BASE + 0x500), b_obj + 0x48: u64(0x1122334455667788) * 2},
               check_ranges=[(b_obj + 0x48, 16)],
               stubs={0x02F06750: log_args(n_args=1), 0x01B2B070: log_args(n_args=1)}, label="reset")


# ============================================================================
# SECTION B TESTS (11 PCs)
# ============================================================================

def test_section_b(h: Harness):
    # 27. 0x017c83d0: 11-slot fade equip propagation
    npc = HEAP_BASE + 0x1000
    sub60 = HEAP_BASE + 0x2000
    vt60 = HEAP_BASE + 0x2100
    eq_obj = HEAP_BASE + 0x2600
    act_obj = HEAP_BASE + 0x3000
    act_vt = HEAP_BASE + 0x3400
    gd_rtti = h.rd_clean64(0x042E8D38)

    mem_83d0 = {
        npc + 0x60: u64(sub60),
        npc + 0x230: u32(0x42),
        npc + 0x2E1: u8(0),
        npc + 0x2E4: f32(0.5),
        sub60: u64(vt60),
        eq_obj + 0x10: u32(1),
        eq_obj + 0x20 + 0x28: u32(0x99),
        act_obj: u64(act_vt),
        act_vt + 0x20: u64(STUB_BASE + 0x200),
        gd_rtti: u8(1),
    }
    vt_offs = [0x368, 0x370, 0x378, 0x380, 0x388, 0x390, 0x398, 0x3A0, 0x228, 0x230, 0x238]
    stubs_83d0 = {}
    for idx, off in enumerate(vt_offs):
        sa = STUB_BASE + 0x100 + idx * 8
        mem_83d0[vt60 + off] = u64(sa)
        stubs_83d0[sa] = ret_const(eq_obj if idx in (0, 5, 10) else 0, n_args=1)

    def stub_fb30(ctx, addr):
        out_p = ctx.get_x(0)
        id_v = struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]
        ctx.log.append((addr, id_v, struct.unpack("<I", ctx.rd(ctx.get_x(2), 4))[0], ctx.get_x(3)))
        ctx.wr(out_p, u64(act_obj) + u8(1) + u8(1))

    stubs_83d0[0x0103FB30] = stub_fb30
    stubs_83d0[0x0103FCC0] = lambda ctx, a: ctx.log.append((a, struct.unpack("<Q", ctx.rd(ctx.get_x(0), 8))[0]))
    stubs_83d0[STUB_BASE + 0x200] = ret_const(1, n_args=2)

    h.run_both(0x017C83D0, x_in={0: npc}, mem_init=mem_83d0,
               check_ranges=[(npc + 0x2E4, 4), (act_obj + 0x284, 4)],
               stubs=stubs_83d0, label="11slots_hit")

    # Also test guard-init path when [npc+0x60] == 0 and RTTI guard == 0
    mem_83d0_g = dict(mem_83d0)
    mem_83d0_g[npc + 0x60] = u64(0)
    mem_83d0_g[npc + 0x2E1] = u8(1)
    mem_83d0_g[npc + 0x2E4] = f32(-0.5)
    mem_83d0_g[0x044A2CB0] = u8(0)
    mem_83d0_g[0x0449E370] = u64(vt60)
    mem_83d0_g[gd_rtti] = u8(0)
    stubs_83d0_g = dict(stubs_83d0)
    stubs_83d0_g.update(make_guard_stubs(1))
    stubs_83d0_g[0x017CD010] = log_args(n_args=1)
    stubs_83d0_g[0x010001C0] = log_args(n_args=3)
    h.run_both(0x017C83D0, x_in={0: npc}, mem_init=mem_83d0_g,
               check_ranges=[(npc + 0x2E4, 4), (act_obj + 0x284, 4)],
               stubs=stubs_83d0_g, label="guard_init_clamp0")

    # 28. 0x01dad780: Player vt[+0x250]
    p298 = HEAP_BASE + 0x4000
    pa8 = HEAP_BASE + 0x10000
    mem_d780 = {
        npc + 0x298: u64(p298),
        npc + 0x2E4: f32(0.75),
        p298 + 0xA800: u64(pa8),
        pa8 + 0x10: u32(1),
        pa8 + 0x14 + 0x1C: u32(0x77),
        act_obj: u64(act_vt),
        act_vt + 0x20: u64(STUB_BASE + 0x200),
        gd_rtti: u8(1),
    }
    def stub_fa40(ctx, addr):
        out_p = ctx.get_x(0)
        ctx.log.append((addr, struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0], ctx.get_x(2)))
        ctx.wr(out_p, u64(act_obj) + u8(1) + u8(1))

    h.run_both(0x01DAD780, x_in={0: npc}, mem_init=mem_d780,
               check_ranges=[(act_obj + 0x284, 4)],
               stubs={
                   0x017C83D0: log_args(n_args=1),
                   0x0103FA40: stub_fa40,
                   0x0103FCC0: lambda ctx, a: ctx.log.append((a,)),
                   STUB_BASE + 0x200: ret_const(1, n_args=2),
               }, label="tool_hit")
    h.run_both(0x01DAD780, x_in={0: npc}, mem_init={npc + 0x298: u64(0)},
               stubs={0x017C83D0: log_args(n_args=1)}, label="tool_null")

    # 29. 0x01e2ce20: Player vt[+0x258]
    pl = HEAP_BASE + 0x1000
    sub_b0 = HEAP_BASE + 0x3000
    for r1, r2, bit4, init_b in [(1, 0, 0, 0xFF), (1, 1, 0x10, 0x00), (0, 1, 0x00, 0xFF)]:
        h.run_both(0x01E2CE20, x_in={0: pl},
                   mem_init={pl + 0x1010: u8(init_b), sub_b0 + 0xD1C: u32(bit4)},
                   check_ranges=[(pl + 0x1010, 4)],
                   stubs={
                       0x017C9340: ret_const(r1, n_args=1),
                       0x01DC80A0: ret_const(r2, n_args=1),
                       0x017BC0B0: ret_const(sub_b0, n_args=1),
                   }, check_x0=True, label=f"r1={r1}_r2={r2}_b4={bit4}")

    # 30. 0x01c87710: Npc pathfinding step state machine
    np_obj = HEAP_BASE + 0x1000
    np_owner = HEAP_BASE + 0x1400
    np_2f0 = HEAP_BASE + 0x1800
    np_68 = HEAP_BASE + 0x1E00
    np_d0 = HEAP_BASE + 0x2200
    np_node = HEAP_BASE + 0x2300
    np_10 = HEAP_BASE + 0x2400
    np_40 = HEAP_BASE + 0x2500

    def mk_np_mem(w58=0, b121=0, b122=0, cnt104=0, lim108=5, pos=(0.0, 0.0, 0.0), e0=(0.0, 0.0, 0.0)):
        return {
            np_obj + 0x00: u64(np_owner),
            np_obj + 0x10: u64(np_10),
            np_obj + 0x18: f32(2.0),
            np_obj + 0x1C: f32(2.0),
            np_obj + 0x58: u32(w58),
            np_obj + 0xD0: u64(np_d0),
            np_obj + 0xE0: f32(e0[0]) + f32(e0[1]) + f32(e0[2]),
            np_obj + 0xEC: f32(1.0) + f32(0.0) + f32(1.0),
            np_obj + 0x104: u32(cnt104),
            np_obj + 0x108: u32(lim108),
            np_obj + 0x118: u32(0x10000000),
            np_obj + 0x121: u8(b121),
            np_obj + 0x122: u8(b122),
            np_owner + 0x68: u64(np_68),
            np_owner + 0x2F0: u64(np_2f0),
            np_owner + 0x2F8: u64(HEAP_BASE + 0x2600),
            np_2f0 + 0x358: u32(4),
            np_2f0 + 0x4B0: u32(1),
            np_2f0 + 0x370: u32(0x1F),
            np_68 + 0x278: f32(pos[0]) + f32(pos[1]) + f32(pos[2]),
            np_68 + 0x2B4: u32(0x20000000),
            np_d0: u64(np_node + 0x10),
            np_d0 + 0x10: u32(2),
            np_node + 8: u32(5) + u32(6),
            np_node + 0x10: u64(np_d0),  # terminates list at x21 = np_d0 - 0x10
            np_10: u16(0) + u16(0),
            np_10 + 0xC: u16(10),
            np_10 + 0x10: u16(10),
            np_10 + 0x38: u64(1),
            np_10 + 0x40: u64(np_40),
            np_40 + 0x1C: u32(10),
        }

    def mk_6970(vx, vy, vz):
        def fn(ctx, addr):
            ctx.log.append((addr, ctx.get_x(0), ctx.get_x(2), ctx.get_x(3)))
            ctx.set_s(0, vx); ctx.set_s(1, vy); ctx.set_s(2, vz)
        return fn

    def stub_c780(ctx, addr):
        ctx.log.append((addr,))
        ctx.wr(ctx.get_x(8), u32(0x20000100))

    base_stubs_7710 = {
        0x01C21310: ret_const(0, n_args=2),
        0x029AA0E0: ret_const(0x80000000, n_args=1),
        0x01C88310: ret_const(1, n_args=1),
        0x01C88660: ret_const(1, n_args=1),
        0x0266AB50: ret_const(1, n_args=2),
        0x0152B340: lambda ctx, a: ctx.log.append((a, ctx.get_x(1), ctx.get_x(2))),
        0x0152B4C0: lambda ctx, a: ctx.log.append((a,)),
        0x0152B3E0: lambda ctx, a: ctx.log.append((a,)),
        0x0101C780: stub_c780,
        0x0101C640: stub_ang_diff,
        0x02967D30: ret_const(np_node + 0x10, n_args=2),
    }

    h.run_both(0x01C87710, x_in={0: np_obj}, mem_init=mk_np_mem(), check_ranges=[(np_obj, 0x130)],
               stubs={**base_stubs_7710, 0x01C86970: mk_6970(0.0, 0.0, 0.0)}, check_x0=True, label="zero_vec")
    h.run_both(0x01C87710, x_in={0: np_obj}, mem_init=mk_np_mem(b121=1, pos=(0.5, 0.0, 0.5)),
               check_ranges=[(np_obj, 0x130)],
               stubs={**base_stubs_7710, 0x01C86970: mk_6970(5.0, 0.0, 5.0)}, check_x0=True, label="near_121")
    h.run_both(0x01C87710, x_in={0: np_obj}, mem_init=mk_np_mem(w58=4, cnt104=4, lim108=5, b122=1),
               check_ranges=[(np_obj, 0x130)],
               stubs={**base_stubs_7710, 0x01C86970: mk_6970(5.0, 0.0, 5.0)}, check_x0=True, label="state4_timeout")
    h.run_both(0x01C87710, x_in={0: np_obj}, mem_init=mk_np_mem(w58=0, pos=(1.0, 0.0, 1.0), e0=(2.0, 0.0, 2.0)),
               check_ranges=[(np_obj, 0x130)],
               stubs={**base_stubs_7710, 0x01C86970: mk_6970(10.0, 0.0, 10.0)}, check_x0=True, label="full_angle_ok")
    h.run_both(0x01C87710, x_in={0: np_obj}, mem_init=mk_np_mem(w58=0, pos=(1.0, 0.0, 1.0), e0=(20.0, 0.0, 20.0)),
               check_ranges=[(np_obj, 0x130)],
               stubs={**base_stubs_7710, 0x01C86970: mk_6970(10.0, 0.0, 10.0), 0x01C88660: ret_const(0, n_args=1)},
               check_x0=True, label="fail_state3")
    mem_d0_one = mk_np_mem(w58=0, pos=(1.0, 0.0, 1.0))
    mem_d0_one[np_d0 + 0x10] = u32(1)
    mem_d0_one[np_10 + 0x38] = u64(0)
    h.run_both(0x01C87710, x_in={0: np_obj}, mem_init=mem_d0_one,
               check_ranges=[(np_obj, 0x130)],
               stubs={**base_stubs_7710, 0x01C86970: mk_6970(10.0, 0.0, 10.0)}, check_x0=True, label="single_node")

    # 31. 0x01c8d770: Npc look-at list refresh
    lk = HEAP_BASE + 0x1000
    lk_owner = HEAP_BASE + 0x2000
    lk_act = HEAP_BASE + 0x2200
    lk_arr = HEAP_BASE + 0x2600
    lk_e0 = HEAP_BASE + 0x2800
    lk_e1 = HEAP_BASE + 0x2840
    lk_free = HEAP_BASE + 0x2900
    lk_free2 = HEAP_BASE + 0x2940
    lk_list_nd = HEAP_BASE + 0x2A00
    gmgr_slot = h.rd_clean64(0x042D3E18)
    gmgr = HEAP_BASE + 0x4000
    vt_f0 = HEAP_BASE + 0x6000
    val_1b20 = HEAP_BASE + 0x6200
    val_1b50 = HEAP_BASE + 0x6210
    val_1b80 = HEAP_BASE + 0x6220
    gd_9858 = h.rd_clean64(0x042F9858)
    tbl_9860 = h.rd_clean64(0x042F9860)
    tarr_9860 = HEAP_BASE + 0x6300
    tls_slot = h.rd_clean64(0x042D2B68)

    def mk_d770_mem(cnt=1, e0_kind=1, e0_id=0x55, e0_ttl=2, list_id=0x66, list_dist=1.0, b781=0):
        return {
            gmgr_slot: u64(gmgr),
            gmgr + 0x1B20: u64(vt_f0),
            gmgr + 0x1B50: u64(vt_f0 + 0x100),
            gmgr + 0x1B80: u64(vt_f0 + 0x200),
            vt_f0 + 0xF0: u64(STUB_BASE + 0x300),
            vt_f0 + 0x100 + 0xF0: u64(STUB_BASE + 0x308),
            vt_f0 + 0x200 + 0xF0: u64(STUB_BASE + 0x310),
            val_1b20: f32(5.0),
            val_1b50: u32(100),
            val_1b80: u32(3),
            gd_9858: u8(1),
            tbl_9860: u32(4) + u32(0) + u64(tarr_9860),
            tarr_9860: u32(0) + u32(1) + u32(2) + u32(0),
            tls_slot: u32(7),
            lk + 8: u64(lk_owner),
            lk_owner + 0x48: u64(lk_act),
            lk_act + 0x230: u32(0x999),
            lk + 0x2D0: u64(lk_list_nd + 0x10),
            lk_list_nd + 0x00: u32(list_id) + f32(list_dist) + u8(1),
            lk_list_nd + 0x18: u64(lk + 0x2C8),  # sentinel
            lk + 0x4DC: u32(10),
            lk + 0x4E0: u32(cnt) + u32(8) + u64(lk_arr) + u64(lk_free),
            lk_free: u64(lk_free2),
            lk_free2: u64(0),
            lk_arr: u64(lk_e0),
            lk_e0: u32(e0_id) + u32(e0_kind) + u32(e0_ttl) + u32(10) + u32(10) + u8(1),
            lk + 0x781: u8(b781),
        }

    stubs_d770 = {
        STUB_BASE + 0x300: ret_const(val_1b20, n_args=1),
        STUB_BASE + 0x308: ret_const(val_1b50, n_args=1),
        STUB_BASE + 0x310: ret_const(val_1b80, n_args=1),
        0x01C8E7E0: log_args(n_args=1),
        0x01E76F50: ret_const(0x777, n_args=0),
        0x01CA6670: ret_const(1, n_args=1),
        0x0320E5C0: ret_const(HEAP_BASE + 0x7000, n_args=1),
        0x029AA0E0: ret_const(0x40000000, n_args=1),
        0x01C8ED40: ret_const(1, n_args=1),
        0x01C8E460: lambda ctx, a: (ctx.wr(ctx.get_x(2), f32(2.0)), ctx.set_x(0, 1)),
        0x02968180: lambda ctx, a: (ctx.log.append((a, ctx.get_x(1), ctx.get_x(2))),
                                    ctx.wr(ctx.get_x(0), u32(struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0] - 1))),
    }
    h.run_both(0x01C8D770, x_in={0: lk}, mem_init=mk_d770_mem(cnt=1, e0_kind=1, e0_id=0x66, b781=1),
               check_ranges=[(lk + 0x4E0, 0x20), (lk_e0, 0x20), (lk_free, 0x20)],
               stubs=stubs_d770, label="active_add_sp_and_list")
    h.run_both(0x01C8D770, x_in={0: lk}, mem_init=mk_d770_mem(cnt=1, e0_kind=1, e0_id=0x55, e0_ttl=1),
               check_ranges=[(lk + 0x4E0, 0x20), (lk_e0, 0x20), (lk_free, 0x20)],
               stubs={**stubs_d770, 0x01E76F50: ret_const(0, n_args=0)}, label="expire_erase")
    # Also test flag==0 (e0_kind=0 -> calls 01c8e460), 01ca6670==0, and guard==0 init!
    mem_d770_g = mk_d770_mem(cnt=1, e0_kind=0, e0_id=0x777)
    mem_d770_g[gd_9858] = u8(0)
    h.run_both(0x01C8D770, x_in={0: lk}, mem_init=mem_d770_g,
               check_ranges=[(lk + 0x4E0, 0x20), (lk_e0, 0x20)],
               stubs={**stubs_d770, **make_guard_stubs(1), 0x01C8F8D0: log_args(n_args=1),
                      0x01CA6670: ret_const(0, n_args=1)}, label="kind0_guard_ca0")

    # 32. 0x01c8cd10: Npc look-at target selector + SafeString updater
    str_buf = HEAP_BASE + 0x7200
    glob_ss = h.rd_clean64(0x042D9328)
    empty_ss = h.rd_clean64(0x042D07A8)
    glob_buf = HEAP_BASE + 0x7400
    ss_vt = HEAP_BASE + 0x7600
    lk_p68 = HEAP_BASE + 0x7800
    mem_cd10 = mk_d770_mem(cnt=1, e0_kind=1, e0_id=0x55)
    mem_cd10.update({
        glob_ss: u64(ss_vt) + u64(glob_buf),
        empty_ss: u64(ss_vt) + u64(glob_buf + 0x20),
        glob_buf: b"NpcTarget\x00",
        glob_buf + 0x20: b"\x00",
        ss_vt + 0x18: u64(STUB_BASE + 0x320),
        lk_act + 0x68: u64(lk_p68),
        lk_p68 + 0x278: f32(0.0) + f32(0.0) + f32(0.0),
        lk + 0x294: u32(0),
        lk + 0x10 + 0x08: u32(0),
        lk + 0x10 + 0x0C: f32(10.0) + f32(0.0) + f32(0.0),
        lk + 0x10 + 0x20: u64(str_buf) + u32(0x40),
        lk + 0x10 + 0x78: u32(0),
        lk_e0: u32(0x55) + u32(1) + u32(10) + u32(5) + u32(5) + u8(1) + u8(0) + u16(0) + f32(3.0),
    })
    vt298 = h.rd_clean64(0x042D1298) + 0x10
    mem_cd10[vt298 + 0x18] = u64(STUB_BASE + 0x320)
    stubs_cd10 = {
        STUB_BASE + 0x300: ret_const(val_1b20, n_args=1),
        STUB_BASE + 0x308: ret_const(val_1b50, n_args=1),
        STUB_BASE + 0x310: ret_const(val_1b80, n_args=1),
        STUB_BASE + 0x320: lambda ctx, a: None,
        0x01C8D770: log_args(n_args=1),
        0x02990780: lambda ctx, a: None,
        0x0103FE00: lambda ctx, a: ctx.wr(ctx.get_x(0), u64(0)),
        0x01040040: lambda ctx, a: None,
    }
    h.run_both(0x01C8CD10, x_in={0: lk, 1: 1}, mem_init=mem_cd10,
               check_ranges=[(lk + 0x10, 0x80), (str_buf, 0x20)],
               stubs=stubs_cd10, label="select_new_id")
    # Clear path (n == 0, fallback == 0)
    mem_cd10_clr = dict(mem_cd10)
    mem_cd10_clr[lk + 0x4E0] = u32(0)
    mem_cd10_clr[lk + 0x10 + 0x08] = u32(0x55)
    mem_cd10_clr[lk + 0x10 + 0x78] = u32(1)
    h.run_both(0x01C8CD10, x_in={0: lk, 1: 0}, mem_init=mem_cd10_clr,
               check_ranges=[(lk + 0x10, 0x80), (str_buf, 0x20)],
               stubs=stubs_cd10, label="clear_to_empty")
    # Component RTTI walk (w21 != 0, w20_cnt < lim) + old_id != final_id timer switch
    comp_nd = HEAP_BASE + 0x8000
    comp_vt = HEAP_BASE + 0x8100
    gd_d90 = h.rd_clean64(0x042D6D90)
    mem_cd10_comp = dict(mem_cd10)
    mem_cd10_comp.update({
        lk_e0: u32(0x88) + u32(1) + u32(10) + u32(0) + u32(5) + u8(2) + u8(0) + u16(0) + f32(2.0),
        lk_act + 0xB0: u64(comp_nd + 0x20),
        lk_act + 0xBC: u32(0x20),
        comp_nd: u64(comp_vt),
        comp_nd + 0x28: u64(lk_act + 0xA8),
        comp_vt + 0x10: u64(STUB_BASE + 0x330),
        gd_d90: u8(0),
        lk + 0x4D8: u32(0x99),
        lk + 0x10 + 0x08: u32(0x11),
        lk + 0x10 + 0x78: u32(1),
    })
    h.run_both(0x01C8CD10, x_in={0: lk, 1: 1}, mem_init=mem_cd10_comp,
               check_ranges=[(lk + 0x10, 0x80), (lk + 0x4DC, 4), (str_buf, 0x20)],
               stubs={**stubs_cd10, **make_guard_stubs(1),
                      STUB_BASE + 0x330: ret_const(1, n_args=2),
                      0x01033E30: ret_const(0, n_args=1),
                      0x01033E40: ret_const(1, n_args=1)}, label="comp_rtti_and_switch_id")
    # w21 != 0 with w20_cnt >= lim (direct jump to 0x1c8d160)
    mem_cd10_lim = dict(mem_cd10_comp)
    mem_cd10_lim[lk + 0x4DC] = u32(100)
    mem_cd10_lim[lk + 0x10 + 0x78] = u32(5)  # timer decrements to 4 and early returns!
    h.run_both(0x01C8CD10, x_in={0: lk, 1: 0}, mem_init=mem_cd10_lim,
               check_ranges=[(lk + 0x10, 0x80), (lk + 0x4DC, 4)],
               stubs=stubs_cd10, label="w21_over_lim_timer_dec")

    # 33. 0x01c8e3b0: clear prio bit
    for mask, bit in [(0x1E, 4), (0x1E, 3), (0x06, 2), (0x02, 1), (0x00, 0)]:
        h.run_both(0x01C8E3B0, x_in={0: lk, 1: bit},
                   mem_init={lk + 0x290: u8(mask)},
                   check_ranges=[(lk + 0x290, 8)], label=f"m={mask:x}_b={bit}")

    # 34-37. Npc look-at state handlers 0, 1, 2, 4
    h.run_both(0x01C8A750, x_in={0: lk}, mem_init={lk + 8: u64(lk_owner)},
               stubs={0x017D6C90: log_args(n_args=1)}, label="st0")
    for pc, lbl_p in [(0x01C8A760, "st1"), (0x01C8A880, "st2")]:
        for lbl, idv, b7c, b7d, px in [
            ("id_7d1_7c1", 0x33, 1, 1, 0.0),
            ("id_7d0_7c0", 0x33, 0, 0, 0.0),
            ("noid_zero", 0, 0, 0, 0.0),
            ("noid_pos", 0, 0, 0, 3.0),
        ]:
            h.run_both(pc, x_in={0: lk},
                       mem_init={
                           lk + 8: u64(lk_owner), lk + 0x294: u32(1),
                           lk + 0x90 + 0x08: u32(idv),
                           lk + 0x90 + 0x0C: f32(px) + f32(0.0) + f32(0.0),
                           lk + 0x90 + 0x7C: u8(b7c) + u8(b7d),
                       },
                       stubs={
                           0x01C8CD10: log_args(n_args=2),
                           0x017D6C20: lambda ctx, a: ctx.log.append((a, ctx.get_x(0), struct.unpack("<QQ", ctx.rd(ctx.get_x(1), 16)))),
                           0x017D6C30: log_args(n_args=1),
                           0x017D6C40: log_args(n_args=3),
                           0x017D6C50: log_args(n_args=2),
                           0x017D6C60: log_args(n_args=2),
                           0x017D6C90: log_args(n_args=1),
                       }, label=f"{lbl_p}_{lbl}")

    for lbl, idv, b7c in [("noid", 0, 0), ("id_7c1", 0x44, 1), ("id_7c0", 0x44, 0)]:
        h.run_both(0x01C8B1F0, x_in={0: lk},
                   mem_init={lk + 8: u64(lk_owner), lk + 0x294: u32(0),
                             lk + 0x10 + 8: u32(idv), lk + 0x10 + 0x7C: u8(b7c)},
                   stubs={
                       0x017D6C90: log_args(n_args=1),
                       0x017D6C50: log_args(n_args=2),
                       0x017D6C40: log_args(n_args=3),
                   }, label=lbl)


# ============================================================================
# SECTION C TESTS (13 PCs)
# ============================================================================

def test_section_c(h: Harness):
    # 38. 0x02ab4980: ModelScene::applyRenderBuffer (all switch cases + bit3 + guards)
    sc = HEAP_BASE + 0x1000
    arg = HEAP_BASE + 0x2000
    env = HEAP_BASE + 0x3000
    stubs_4980 = {
        0x02AF13A0: log_args(n_args=4),
        0x02AF1420: log_args(n_args=2),
        0x02AF14D0: log_args(n_args=3),
        0x02AF1670: log_args(n_args=3),
        0x02AF2190: log_args(n_args=3),
        0x02AF2670: log_args(n_args=3),
        0x02AF2BB0: log_args(n_args=3),
        0x02A2B7D0: log_args(n_args=2),
    }
    for case in (0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10):
        mem = {
            sc + 0xCE0: u64(env), sc + 0xD48: u8(0xFE), sc + 0xD49: u8(0),
            sc + 0x202: u8(1 if case == 0 else 0),
            arg: u32(case) + u32(0), arg + 0x10: u64(0x1111), arg + 0x18: u64(0),
            arg + 0x50: u64(HEAP_BASE + 0x4000),
        }
        h.run_both(0x02AB4980, x_in={0: sc, 1: arg}, mem_init=mem, stubs=stubs_4980, label=f"case{case}")
    # Case 0 with b202 == 0 and arg+0x18 != 0 vs == 0
    for p18 in (0, 0x2222):
        mem = {
            sc + 0xCE0: u64(env), sc + 0xD48: u8(2), sc + 0xD49: u8(0), sc + 0x202: u8(0),
            arg: u32(0) + u32(0), arg + 0x10: u64(0x1111), arg + 0x18: u64(p18), arg + 0x50: u64(0x5555),
        }
        h.run_both(0x02AB4980, x_in={0: sc, 1: arg}, mem_init=mem, stubs=stubs_4980, label=f"case0_p18={p18:x}")
    # Bit 3 set: case 2 runs + tailcalls 02a2b7d0; case 5 returns
    for case in (2, 5):
        mem = {sc + 0xCE0: u64(env), sc + 0xD48: u8(1), sc + 0xD49: u8(8), arg: u32(case) + u32(0), arg + 0x50: u64(0x6666)}
        h.run_both(0x02AB4980, x_in={0: sc, 1: arg}, mem_init=mem, stubs=stubs_4980, label=f"bit3_c{case}")
    # Early-out guards
    h.run_both(0x02AB4980, x_in={0: sc, 1: arg},
               mem_init={sc + 0xAA4: u8(0x10), sc + 0x230: u64(1), sc + 0xCE0: u64(env)},
               stubs=stubs_4980, label="skip_aa4")

    # 39. 0x02af1420: ModelSceneEnv pass 1
    env2 = HEAP_BASE + 0x1000
    views = HEAP_BASE + 0x8000
    items = HEAP_BASE + 0x9000
    it0, it1 = HEAP_BASE + 0x9100, HEAP_BASE + 0x9200
    vt_it = HEAP_BASE + 0x9300
    cb_obj = HEAP_BASE + 0x9400
    vt_cb = HEAP_BASE + 0x9500
    mem_1420 = {
        env2 + 0x108: u32(2), env2 + 0x110: u64(views),
        env2 + 0x120: u32(2), env2 + 0x128: u64(items),
        env2 + 0x55D8: u64(cb_obj), env2 + 0x55E0: u32(4),
        views + 0x430 + 0x3C8: u8(1),
        items: u64(it0) + u64(it1),
        it0: u64(vt_it), it1: u64(vt_it), vt_it + 0x28: u64(STUB_BASE + 0x400),
        cb_obj: u64(vt_cb), vt_cb + 0x70: u64(STUB_BASE + 0x408),
    }
    h.run_both(0x02AF1420, x_in={0: env2, 1: 1}, mem_init=mem_1420,
               stubs={
                   STUB_BASE + 0x400: log_args(n_args=2),
                   0x02ADED70: log_args(n_args=2),
                   STUB_BASE + 0x408: log_args(n_args=3),
               }, label="active_2items")
    h.run_both(0x02AF1420, x_in={0: env2, 1: 0}, mem_init=mem_1420, label="inactive")

    # 40. 0x02af13a0: ModelSceneEnv pass 0
    mem_13a0 = {
        env2 + 0x108: u32(2), env2 + 0x110: u64(views),
        env2 + 0x4F30: u64(HEAP_BASE + 0x9600),
        views + 0x3C8: u8(2),
    }
    h.run_both(0x02AF13A0, x_in={0: env2, 1: 0xAAA, 2: 0, 3: 0xBBB}, mem_init=mem_13a0,
               stubs={0x02AFEB80: log_args(n_args=4), 0x02B09C50: log_args(n_args=3)}, label="active")
    h.run_both(0x02AF13A0, x_in={0: env2, 1: 0xAAA, 2: 1, 3: 0xBBB}, mem_init=mem_13a0, label="inactive")

    # 41. 0x02af2190: ModelSceneEnv pass 5
    p118 = HEAP_BASE + 0xA000
    p3468 = HEAP_BASE + 0xB400
    arr2558 = HEAP_BASE + 0xC000
    mem_2190 = {
        env2 + 0x108: u32(2), env2 + 0x110: u64(views),
        env2 + 0x118: u64(p118), env2 + 0x3468: u64(p3468),
        env2 + 0x55D8: u64(cb_obj),
        cb_obj: u64(vt_cb), vt_cb + 0x48: u64(STUB_BASE + 0x410),
        views + 0x08: u8(0), views + 0x3C8: u8(1),
        p3468 + 0x08: u32(2), p3468 + 0x10: u64(arr2558),
        arr2558 + 6: u8(0x18),
        p118 + 0x630: u8(1), p118 + 0x7B0: u8(1), p118 + 0x7D0: u8(1),
        p118 + 0x7F0: u8(1), p118 + 0x11E0: u32(0),
    }
    def stub_2b08c70(ctx, addr):
        s_str = struct.unpack("<QQ", ctx.rd(ctx.get_x(2), 16))
        m_val = struct.unpack("<I", ctx.rd(ctx.get_x(4), 4))[0]
        sp = ctx.get_sp()
        st0, st8 = struct.unpack("<II", ctx.rd(sp, 4) + ctx.rd(sp + 8, 4))
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), s_str, ctx.get_x(3), m_val, st0, st8))

    h.run_both(0x02AF2190, x_in={0: env2, 1: 0xCCC, 2: 0}, mem_init=mem_2190,
               stubs={
                   0x02ADF330: log_args(n_args=2),
                   0x02B00460: lambda ctx, a: ctx.log.append((a, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
                                                              struct.unpack("<QQ", ctx.rd(ctx.get_x(3), 16)))),
                   STUB_BASE + 0x410: log_args(n_args=5),
                   0x02B198D0: log_args(n_args=4),
                   0x02B08C70: stub_2b08c70,
                   0x02B08D40: log_args(n_args=7),
                   0x02B199F0: log_args(n_args=2),
                   0x02AF2580: log_args(n_args=3),
                   0x02B26530: log_args(n_args=4),
               }, label="all_branches")

    # 42. 0x02af2bb0: ModelSceneEnv pass 9
    p3d8 = HEAP_BASE + 0x10000
    mem_2bb0 = {
        env2 + 0x108: u32(2), env2 + 0x110: u64(views),
        env2 + 0x3468: u64(p3468), env2 + 0x4F30: u64(HEAP_BASE + 0x9600),
        env2 + 0x55D8: u64(cb_obj), env2 + 0x55E4: u32(8),
        cb_obj: u64(vt_cb), vt_cb + 0x58: u64(STUB_BASE + 0x420),
        views + 0x08: u8(0), views + 0x3C8: u8(9), views + 0x3D8: u64(p3d8),
        p3d8 + 0x80: bytes(range(1, 49)),
        p3d8 + 0x120: u32(0x11) + u32(0x22) + u32(0x33),
    }
    h.run_both(0x02AF2BB0, x_in={0: env2, 1: 0xDDD, 2: 0}, mem_init=mem_2bb0,
               check_ranges=[(views + 0x3C8, 1), (p3d8 + 0xB0, 48), (p3d8 + 0x12C, 12)],
               stubs={
                   STUB_BASE + 0x420: log_args(n_args=5),
                   0x02B0A570: log_args(n_args=4),
                   0x02B0A5C0: log_args(n_args=4),
                   0x02B26D20: log_args(n_args=4),
                   0x02B1DBA0: log_args(n_args=2),
                   0x02B1DC80: log_args(n_args=2),
                   0x02B1EB80: log_args(n_args=2),
                   0x02B19C30: log_args(n_args=2),
                   0x02B00510: log_args(n_args=5),
                   0x02B47050: log_args(n_args=3),
               }, label="all_branches")

    # 42b. 0x029cca10: DisplayList::releaseCmdBuf (NVN Finalize GOT call + atomic sub 1)
    mgr = HEAP_BASE + 0x1800
    cmdbuf0 = HEAP_BASE + 0x1600
    s_fin = h.rd_clean64(0x043186C0)
    for lbl, init_cnt in [("cnt_5", 5), ("cnt_1", 1), ("cnt_wrap", 0)]:
        h.run_both(0x029CCA10, x_in={0: mgr, 1: cmdbuf0},
                   mem_init={
                       mgr + 0x644: u32(init_cnt),
                       s_fin: u64(STUB_BASE + 0x4F8),
                   },
                   check_ranges=[(mgr + 0x644, 4)],
                   stubs={STUB_BASE + 0x4F8: log_args(n_args=1)},
                   label=lbl)

    # 43. 0x029cdee0: DisplayList::endDisplayList (3x NVN GOT calls)
    dl = HEAP_BASE + 0x1000
    dl_sub = HEAP_BASE + 0x1400
    cmdbuf = HEAP_BASE + 0x1600
    g_nvn_dev = h.rd_clean64(0x0430DDA0)
    s_end = h.rd_clean64(0x04318730)
    s_ctl = h.rd_clean64(0x04318718)
    s_cmd = h.rd_clean64(0x04318700)
    for lbl, ctl_u, cmd_u in [("nonzero", 0x100, 0x200), ("zero_both", 0, 0), ("ctl_only", 0x80, 0)]:
        h.run_both(0x029CDEE0, x_in={0: dl},
                   mem_init={
                       dl + 0x30: u64(dl_sub), dl + 0x258: u8(0x05),
                       dl_sub + 0xC0: u64(cmdbuf),
                       g_nvn_dev: u64(HEAP_BASE + 0x1800),
                       s_end: u64(STUB_BASE + 0x500),
                       s_ctl: u64(STUB_BASE + 0x508),
                       s_cmd: u64(STUB_BASE + 0x510),
                   },
                   check_ranges=[(dl + 0x24, 4), (dl + 0x24C, 0x10)],
                   stubs={
                       STUB_BASE + 0x500: ret_const(0x1122334455667788, n_args=1),
                       STUB_BASE + 0x508: ret_const(ctl_u, n_args=1),
                       STUB_BASE + 0x510: ret_const(cmd_u, n_args=1),
                       0x029CCA10: log_args(n_args=2),
                   }, check_x0=True, label=lbl)

    # 44 & 45. 0x029c4910 & 0x029a30d0
    h.run_both(0x029C4910, x_in={0: HEAP_BASE}, mem_init={HEAP_BASE + 0x7C: u32(0xCAFE1234)}, check_x0=True, label="get7c")
    h.run_both(0x029A30D0, x_in={0: HEAP_BASE}, mem_init={HEAP_BASE + 0x100: u32(0xBEEF5678)}, check_x0=True, label="get100")

    # 46. 0x02adedf0: ViewEnv UBO updater — 0-ULP FMA stress test!
    ve = HEAP_BASE + 0x1000
    ve_arr = HEAP_BASE + 0x2000
    m_view = HEAP_BASE + 0x6000
    m_proj = HEAP_BASE + 0x6100
    cam = HEAP_BASE + 0x6200
    vt_ubo = HEAP_BASE + 0x6400
    # 1-ULP FMA-sensitive inputs where fmaf(a, b, c) != (a * b) + c in float32!
    # 0x3f800001 (1 + 2^-23): (1+2^-23)*(1+2^-23) - 1 = 2^-22 + 2^-46;
    # fused fmaf(1+2^-23, 1+2^-23, -1) rounds to 2^-22 + 2^-46 = 0x34800001 (1 ULP above unfused 0x34800000!)
    f_one_p = bits_f32(0x3F800001)
    b_vals = [
        -1.0,        -0.33333334, f_one_p,    12.345679,
        f_one_p,      0.6666667, -f_one_p,    -4.567890,
        f_one_p,      0.14285715, 0.8765432,   0.0001234,
    ]
    a_vals = [
        1.0,          f_one_p,    f_one_p,     0.0,
        0.5773503,    0.5773503, -0.5773503,   1.25,
        -0.7071067,   0.7071067,  0.3333333,  -0.5,
        0.1111111,   -0.2222222,  0.3333333,   1.0,
    ]
    mem_edf0 = {
        ve + 0x10: u32(5), ve + 0x18: u64(ve_arr),
        ve + 0x3B0: u32(1) + u32(2) + u32(3) + u32(4),
        ve + 0x3C0: u32(0x1234),
        m_view: b"".join(f32(v) for v in b_vals),
        m_proj: b"".join(f32(v) for v in a_vals),
        cam + 0xE0: f32(0.1) + f32(1000.0) + u32(0x4242) + f32(1.7777778) + f32(0.0) + f32(0.5773503),
        vt_ubo + 0x20: u64(STUB_BASE + 0x520),
    }
    for v_idx in (0, 4):
        e = ve_arr + v_idx * 0x410
        mem_edf0[e + 0x390] = u64(vt_ubo)
        mem_edf0[e + 0x3A0] = u64(HEAP_BASE + 0x7000 + v_idx * 0x100)
        mem_edf0[e + 0x3A8] = u32(0x40) + u32(0x80) + u64(0x6408000) + u64(0x6409000)
        mem_edf0[e + 0x3C0] = u32(0x120)
        mem_edf0[e + 0x3C9] = u8(2) + u16(3)
        mem_edf0[e + 0x409] = u8(1)

    def stub_29daa30(ctx, addr):
        cnt = ctx.get_x(5)
        data = ctx.rd(ctx.get_x(3), min(cnt * 16, 64))
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(4), cnt, data.hex()))
    def stub_01058f00(ctx, addr):
        ctx.wr(ctx.get_x(0), b"\x5A" * 48)
        ctx.log.append((addr, ctx.get_x(1)))
    def stub_flush(ctx, addr):
        blk = ctx.rd(ctx.get_x(0), 24)
        ctx.log.append((addr, blk.hex(), ctx.get_x(1)))

    for w1_v, w5_v, w6_v in [(0, 0, 0), (4, 1, 1)]:
        h.run_both(0x02ADEDF0, x_in={0: ve, 1: w1_v, 2: m_view, 3: m_proj, 4: cam, 5: w5_v, 6: w6_v},
                   mem_init=mem_edf0,
                   stubs={
                       0x029DA6E0: log_args(n_args=8),
                       0x01058F00: stub_01058f00,
                       STUB_BASE + 0x520: ret_const(0x100, n_args=1),
                       0x029DAA30: stub_29daa30,
                       0x029C3A70: stub_flush,
                   }, label=f"v{w1_v}_w6={w6_v}")
    # Early skip
    mem_edf0_skip = dict(mem_edf0)
    mem_edf0_skip[ve_arr + 0x409] = u8(0)
    h.run_both(0x02ADEDF0, x_in={0: ve, 1: 0, 2: m_view, 3: m_proj, 4: cam, 5: 0, 6: 0},
               mem_init=mem_edf0_skip, label="skip")

    # 47. 0x029d9eb0: TextureSampler::updateTexture (2x NVN GOT calls)
    ts = HEAP_BASE + 0x1000
    s_def = h.rd_clean64(0x04317C10)
    s_swz = h.rd_clean64(0x04318218)
    for lbl, w1, b_d8 in [("both_swz", 0x03, 0x02), ("clear_64", 0x01, 0x40), ("no_swz", 0x02, 0x00)]:
        h.run_both(0x029D9EB0, x_in={0: ts, 1: w1},
                   mem_init={
                       g_nvn_dev: u64(HEAP_BASE + 0x1800),
                       s_def: u64(STUB_BASE + 0x540),
                       s_swz: u64(STUB_BASE + 0x548),
                       ts + 0xA0: u64(0x7777),
                       ts + 0xD0: u8(2) + u8(3) + u8(4) + u8(5),
                       ts + 0xD8: u8(b_d8),
                   },
                   check_ranges=[(ts + 0xD8, 4)],
                   stubs={
                       0x029CAE80: ret_const(0x321, n_args=3),
                       0x029CC690: log_args(n_args=1),
                       STUB_BASE + 0x540: lambda ctx, a: (ctx.wr(ctx.get_x(0), u64(0xAAAA)), ctx.log.append((a,))),
                       STUB_BASE + 0x548: lambda ctx, a: ctx.log.append((a, ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4))),
                       0x029D7980: lambda ctx, a: ctx.log.append((a, ctx.get_x(0), ctx.get_x(1) != 0, ctx.get_x(2))),
                   }, label=lbl)

    # 47b. 0x029d9eb0 fast -1 skip inlined before 0x029CC690
    h.run_both(0x029D9EB0, x_in={0: ts, 1: 0x03},
               mem_init={
                   g_nvn_dev: u64(HEAP_BASE + 0x1800),
                   s_def: u64(STUB_BASE + 0x540),
                   s_swz: u64(STUB_BASE + 0x548),
                   ts + 0xA0: u64(0x7777),
                   ts + 0xD0: u8(2) + u8(3) + u8(4) + u8(5),
                   ts + 0xD8: u8(0x02),
                   ts + 0xDA: u16(0xFFFF),
               },
               check_ranges=[(ts + 0xD8, 4)],
               stubs={
                   0x029CAE80: ret_const(0x321, n_args=3),
                   STUB_BASE + 0x540: lambda ctx, a: (ctx.wr(ctx.get_x(0), u64(0xAAAA)), ctx.log.append((a,))),
                   STUB_BASE + 0x548: lambda ctx, a: ctx.log.append((a, ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4))),
                   0x029D7980: lambda ctx, a: ctx.log.append((a, ctx.get_x(0), ctx.get_x(1) != 0, ctx.get_x(2))),
               }, label="neg1_fast_skip")

    # 48. 0x02ae39e0: ModelRenderList draw loop
    rl = HEAP_BASE + 0x1000
    it_a, it_b = HEAP_BASE + 0x1200, HEAP_BASE + 0x1240
    m_obj = HEAP_BASE + 0x1400
    m_vt = HEAP_BASE + 0x1500
    m_sub8 = HEAP_BASE + 0x1600
    ctx_x2 = HEAP_BASE + 0x1800
    mask_x3 = HEAP_BASE + 0x1900
    cb_x6 = HEAP_BASE + 0x1A00
    vt_x6 = HEAP_BASE + 0x1B00
    mem_39e0 = {
        rl: u64(it_a) + u64(it_b),
        it_a: u64(m_obj) + u32(0xFF) + u32(0) + u32(0) + u8(3) + u8(0x24) + u16(5),
        it_b: u64(m_obj) + u32(0xFF) + u32(0) + u32(0) + u8(3) + u8(0xB4) + u16(5),
        m_obj: u64(m_vt) + u64(m_sub8),
        m_vt + 0x68: u64(STUB_BASE + 0x560),
        m_sub8 + 0x20: u64(0x9999),
        ctx_x2 + 0x32: u8(0), ctx_x2 + 0x33: u8(0), ctx_x2 + 0x36: u8(1),
        mask_x3: u32(0x01),
        cb_x6: u64(vt_x6), vt_x6: u64(STUB_BASE + 0x568),
    }
    def stub_cb_x6(ctx, addr):
        blk = struct.unpack("<QQIIII", ctx.rd(ctx.get_x(1), 32))
        ctx.log.append((addr, ctx.get_x(0), blk))
    h.run_both(0x02AE39E0, x_in={0: rl, 1: 2, 2: ctx_x2, 3: mask_x3, 4: 5, 5: 0x10, 6: cb_x6},
               mem_init=mem_39e0, check_ranges=[(it_a + 0x14, 2), (it_b + 0x14, 2), (ctx_x2 + 0x32, 2)],
               stubs={
                   STUB_BASE + 0x568: stub_cb_x6,
                   0x02ADC100: log_args(n_args=1),
                   0x02ADC220: log_args(n_args=2),
                   0x02ADBFB0: log_args(n_args=2),
                   STUB_BASE + 0x560: log_args(n_args=4),
               }, label="2_items_draw")

    # 49. 0x02b34f80: ModelUnit frustum culler
    mu_obj = HEAP_BASE + 0x1000
    mu_vt = HEAP_BASE + 0x1100
    sc_x2 = HEAP_BASE + 0x2000
    sc_arr = HEAP_BASE + 0x3000
    fl_x3 = HEAP_BASE + 0x1200
    mem_4f80 = {
        mu_obj: u64(mu_vt),
        mu_vt + 0x38: u64(STUB_BASE + 0x580),
        mu_vt + 0x40: u64(STUB_BASE + 0x588),
        sc_x2 + 0x478: u32(2), sc_x2 + 0x480: u64(sc_arr),
        sc_arr + 0x1010 + 0x298: u32(1),
        fl_x3: u32(0xAB),
    }
    h.run_both(0x02B34F80, x_in={0: 1, 1: mu_obj, 2: sc_x2, 3: fl_x3, 4: 7},
               mem_init=mem_4f80,
               stubs={
                   STUB_BASE + 0x580: ret_const(1, n_args=2),
                   0x02AE68C0: lambda ctx, a: ctx.log.append((a, ctx.get_x(0), ctx.rd(ctx.get_x(1), 16).hex())),
                   0x02B25110: ret_const(0x05, n_args=5, s_args=1),
               }, check_x0=True, label="sphere_path")
    h.run_both(0x02B34F80, x_in={0: 1, 1: mu_obj, 2: sc_x2, 3: fl_x3, 4: 7},
               mem_init=mem_4f80,
               stubs={
                   STUB_BASE + 0x580: ret_const(3, n_args=2),
                   STUB_BASE + 0x588: lambda ctx, a: ctx.log.append((a, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
                                                                     ctx.rd(ctx.get_x(3), 24).hex())),
                   0x02B251D0: ret_const(0x03, n_args=5, s_args=1),
               }, check_x0=True, label="aabb_loop3")

    # 50. 0x029c3a70: GPUMemAddr::flushCache (2x NVN GOT calls)
    ga = HEAP_BASE + 0x1000
    s_flg = h.rd_clean64(0x04317B00)
    s_fls = h.rd_clean64(0x04317FC8)
    h.run_both(0x029C3A70, x_in={0: ga, 1: 0x200}, mem_init={ga + 8: u64(0)}, label="null_pool")
    for flgs in (0x03, 0x04, 0x0F):
        h.run_both(0x029C3A70, x_in={0: ga, 1: 0x200},
                   mem_init={
                       ga: u32(0x180), ga + 8: u64(HEAP_BASE + 0x2000),
                       s_flg: u64(STUB_BASE + 0x5A0),
                       s_fls: u64(STUB_BASE + 0x5A8),
                   },
                   stubs={
                       STUB_BASE + 0x5A0: ret_const(flgs, n_args=1),
                       STUB_BASE + 0x5A8: log_args(n_args=3),
                   }, label=f"flags=0x{flgs:x}")


def test_section_d_wave_j(h: Harness):
    # 52. 0x029cb4e0: agl::driver::NVNtexture_::releaseSlot
    drv  = HEAP_BASE + 0x1000
    arr  = HEAP_BASE + 0x2000
    slot = HEAP_BASE + 0x1800
    for lbl, s_val, base_off, rc_init in [("rc2_to_1", 12, 10, 2), ("rc1_to_0", 12, 10, 1), ("clamp", 99, 10, 1)]:
        elem_i = (s_val - base_off) if (0 <= s_val - base_off < 4) else 0
        elem = arr + elem_i * 0xA0
        h.run_both(0x029CB4E0, x_in={0: drv, 1: slot},
                   mem_init={
                       slot: u16(s_val),
                       drv + 0x5A0: u32(4), drv + 0x5A8: u64(arr),
                       drv + 0x5C0: u16(base_off), drv + 0x5C4: u16(7),
                       elem + 0x96: u16(rc_init),
                   },
                   check_ranges=[(drv + 0x5C4, 2), (elem + 0x96, 2)],
                   stubs={
                       0x029A25A0: log_args(n_args=1),
                       0x029A25C0: log_args(n_args=1),
                   }, check_x0=True, label=lbl)

    # 53. 0x029cc690: agl::driver::NVNtexture_::releaseHandle (fast -1 + valid)
    g_nvn_drv = h.rd_clean64(0x0430DDA0)
    h.run_both(0x029CC690, x_in={0: slot}, mem_init={slot: u16(0xFFFF)},
               check_ranges=[(slot, 2)], label="neg1_fast")
    h.run_both(0x029CC690, x_in={0: slot},
               mem_init={slot: u16(5), g_nvn_drv: u64(drv)},
               check_ranges=[(slot, 2)],
               stubs={0x029CB4E0: log_args(n_args=2)}, label="valid_release")

    # 54. 0x029a4530: sead::Controller::calcStick (4-way & 8-way + hysteresis)
    ctrl = HEAP_BASE + 0x1000
    vec2 = HEAP_BASE + 0x1400
    stick_cases = [
        ("deadzone",     0.1,  0.0,  0.5, 0.3, 0,    0, 16, 0),
        ("hyst_off",     0.4,  0.0,  0.5, 0.3, 0,    0, 16, 0),
        ("hyst_on",      0.4,  0.0,  0.5, 0.3, 1<<16, 0, 16, 0),
    ]
    # Sweep all 16 octant sectors in both 8-way (b16=0) and 4-way (b16=1) modes
    for m4 in (0, 1):
        for k in range(16):
            th = (k + 0.5) * (2.0 * math.pi / 16.0)
            stick_cases.append((f"m{m4}_sec{k}", math.cos(th), math.sin(th), 0.5, 0.3, 0, m4, 8, k))
    for lbl, vx, vy, hi, lo, prev, b16, base_b, _ in stick_cases:
        h.run_both(0x029A4530,
                   x_in={0: ctrl, 1: prev, 2: vec2, 3: base_b},
                   q_in={0: f32_bits(hi), 1: f32_bits(lo)},
                   mem_init={ctrl + 0x16: u8(b16), vec2: f32(vx) + f32(vy)},
                   stubs={0x0101C520: lambda ctx, a: (
                       ctx.set_x(0, int(round((math.atan2(ctx.get_s(0), ctx.get_s(1)) / (2.0 * math.pi)) * (1 << 32))) & 0xFFFFFFFF),
                       ctx.log.append((a, ctx.get_s_bits(0), ctx.get_s_bits(1))),
                   )}, check_x0=True, label=lbl)

    # 55. 0x029a4300: sead::Controller::calcImpl (native fmodf + stick vfn + repeat)
    dt_slot = h.rd_clean64(0x04319808)
    vt_c = HEAP_BASE + 0x1800

    def stub_fmodf(ctx, a):
        s0 = ctx.get_s(0)
        s1 = ctx.get_s(1)
        r = math.fmod(s0, s1)
        ctx.set_s(0, r)
        # Do NOT append to ctx.log because C HLE computes fmodf natively (0-ULP exact)!

    for ci, (b104, b108, prev_h, cur_h, prev_t, cur_t, n_btn) in enumerate([
        (16, 20, 0x0001, 0x0003, 0, 1, 6),
        (-1, 20, 0x0003, 0x0001, 1, 0, 4),
        (16, -1, 0x0005, 0x0005, 1, 1, 4),
        (-1, -1, 0x0000, 0x0000, 0, 0, 0),
    ]):
        mem_c = {
            dt_slot: f32(1.0),
            ctrl: u64(vt_c),
            vt_c + 0x20: u64(STUB_BASE + 0x5C0),
            ctrl + 0x14: u16(cur_t),
            ctrl + 0xF0: f32(0.5) + f32(0.5) + f32(0.3) + f32(0.3),
            ctrl + 0x100: u32(n_btn),
            ctrl + 0x104: u32(b104 & 0xFFFFFFFF),
            ctrl + 0x108: u32(b108 & 0xFFFFFFFF),
            ctrl + 0x114: u32(cur_h),
            ctrl + 0x118: f32(123.75 - ci * 50.25) + f32(-42.5 + ci * 10.0),
        }
        for bi in range(6):
            mem_c[ctrl + 0x30 + bi * 4] = f32(float(bi * 3 + 5))
            mem_c[ctrl + 0xB0 + bi] = u8(4)
            mem_c[ctrl + 0xD0 + bi] = u8(0 if bi == 1 else 3)
        h.run_both(0x029A4300,
                   x_in={0: ctrl, 1: prev_h, 2: prev_t},
                   mem_init=mem_c,
                   check_ranges=[(ctrl + 8, 0x110)],
                   stubs={
                       STUB_BASE + 0x5C0: ret_const(0x0004, n_args=4, s_args=2),
                       0x0320FF10: stub_fmodf,
                   }, label=f"case{ci}")

    # 56. 0x029a3da0: sead::Controller::calc
    n1 = HEAP_BASE + 0x2000
    n2 = HEAP_BASE + 0x2100
    vt_n1 = HEAP_BASE + 0x2200
    vt_n2 = HEAP_BASE + 0x2300
    h.run_both(0x029A3DA0, x_in={0: ctrl}, mem_init={ctrl + 0x13C: u8(1)}, label="disabled")
    for idle_ret, v40_ret in [(0, 1), (0, 0), (1, 1)]:
        h.run_both(0x029A3DA0, x_in={0: ctrl},
                   mem_init={
                       ctrl: u64(vt_c),
                       vt_c + 0x38: u64(STUB_BASE + 0x5D0),
                       vt_c + 0x40: u64(STUB_BASE + 0x5D8),
                       ctrl + 0x14: u16(1),
                       ctrl + 0x110: u32(10),
                       ctrl + 0x114: u32(0x12),
                       ctrl + 0x13C: u8(0),
                       # List 1 (off = 0x10): ctrl+0x148 -> n1+0x10 -> ctrl+0x148
                       ctrl + 0x150: u64(n1 + 0x10),
                       ctrl + 0x15C: u32(0x10),
                       n1: u64(vt_n1),
                       vt_n1 + 0x20: u64(STUB_BASE + 0x5E0),
                       n1 + 0x18: u64(ctrl + 0x148),
                       # List 2 (off = 0x10): ctrl+0x160 -> n2+0x10 -> ctrl+0x160
                       ctrl + 0x168: u64(n2 + 0x10),
                       ctrl + 0x174: u32(0x10),
                       n2: u64(vt_n2),
                       vt_n2 + 0x28: u64(STUB_BASE + 0x5E8),
                       n2 + 0x18: u64(ctrl + 0x160),
                   },
                   check_ranges=[(ctrl + 0x110, 4)],
                   stubs={
                       STUB_BASE + 0x5D0: log_args(n_args=1),
                       0x029A4300: log_args(n_args=3),
                       STUB_BASE + 0x5E0: ret_const(idle_ret, n_args=1),
                       STUB_BASE + 0x5D8: ret_const(v40_ret, n_args=1),
                       STUB_BASE + 0x5E8: log_args(n_args=3),
                   }, label=f"idle={idle_ret}_v40={v40_ret}")

    # 57. 0x029d10f0: agl::RenderTarget::setDirty
    rt_obj = HEAP_BASE + 0x1000
    for h42, b_in in [(5, 0x00), (5, 0xFE), (4, 0x01), (0, 0xFF)]:
        h.run_both(0x029D10F0, x_in={0: rt_obj},
                   mem_init={rt_obj + 0x42: u16(h42), rt_obj + 0xD7: u8(b_in)},
                   check_ranges=[(rt_obj + 0xD7, 1)], label=f"h={h42}_b={b_in:x}")

    # 58 & 59. 0x0292e900 (ui2d::Pane::GetVertexPos) & 0x02d5ded0 (eui::Pane::getBoundingRect)
    pane = HEAP_BASE + 0x1000
    out_r = HEAP_BASE + 0x1200
    for hx in range(4):
        for hy in range(4):
            b5b = hx | (hy << 2)
            for w, hh in [(120.0, 64.0), (-30.5, 45.25), (0.0, -0.0)]:
                h.run_both(0x0292E900, x_in={0: pane, 8: out_r},
                           mem_init={pane + 0x50: f32(w) + f32(hh), pane + 0x5B: u8(b5b)},
                           check_ranges=[(out_r, 16)], label=f"hx{hx}_hy{hy}")
                h.run_both(0x02D5DED0, x_in={0: out_r, 1: pane},
                           mem_init={pane + 0x50: f32(w) + f32(hh), pane + 0x5B: u8(b5b)},
                           check_ranges=[(out_r, 16)], label=f"rect_hx{hx}_hy{hy}")

    # Exported-only (NOT in table; loader.c wraps): 0x02a08280 & 0x02a08370
    # Run via h.run_both and then remove from h.tested_pcs so table check stays strict!
    alloc_obj = HEAP_BASE + 0x1000
    tls_slot = h.rd_clean64(0x042D2198)
    sp_init = STACK_BASE + STACK_SIZE - 0x4000
    for tls_val in (0, 2):
        def stub_8370(ctx, a):
            sp_c = ctx.get_sp()
            ctx.log.append((a, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3),
                            ctx.get_x(4), ctx.get_x(5), ctx.get_x(6), ctx.get_x(7),
                            ctx.rd(sp_c, 0x40).hex()))
        h.run_both(0x02A08280,
                   x_in={0: alloc_obj, 1: HEAP_BASE + 0x2000, 2: HEAP_BASE + 0x2100,
                         3: 0x30, 4: 1280, 5: 720, 6: 1, 7: 0x1234},
                   mem_init={
                       tls_slot: u32(5),
                       sp_init + 0x00: u32(2),
                       sp_init + 0x10: u8(1),
                   },
                   stubs={
                       0x0320E5C0: ret_const(tls_val, n_args=1),
                       0x0320E5E0: ret_const(1, n_args=0),
                       0x02A08370: stub_8370,
                   }, label=f"tls={tls_val}")
    h.tested_pcs.discard(0x02A08280)

    # Exported-only 0x02a08370: test cache-hit, LRU-miss, linear-scan, and OOM+barrier paths
    tex_arr = HEAP_BASE + 0x4000
    pool_m  = HEAP_BASE + 0x6000
    pool_e  = HEAP_BASE + 0x6100
    blk_va  = HEAP_BASE + 0x7000
    cmd_va  = HEAP_BASE + 0x7200
    s_bar   = h.rd_clean64(0x04317C78)
    sp_base = sp_init
    for lbl, fl8, t_type, hit_ok, alloc_ok, check_ok in [
        ("cache_hit",    0x0040 | (1 << 13) | (1 << 11), 1, True,  True,  True),
        ("lru_miss",     0x0040 | (1 << 14) | (1 << 15), 8, False, True,  True),
        ("linear_scan",  0x0000,                         9, False, True,  True),
        ("oom_fallback", 0x0000,                         1, False, False, False),
        ("check_fail",   0x0000,                         1, False, True,  False),
    ]:
        t0 = tex_arr
        t1 = tex_arr + 0x150
        mem_8370 = {
            alloc_obj + 0x08: u32(fl8),
            alloc_obj + 0xA50: u32(2),
            alloc_obj + 0xA58: u64(tex_arr),
            alloc_obj + 0xB08: u32(0),
            # Slot 0: in-use unless cache_hit
            t0 + 0x111: u8(0x02 if hit_ok else 0x01),
            t0 + 0x98: u16(0x30), t0 + 0x3A: u16(t_type),
            t0 + 0x30: u16(640),  t0 + 0x32: u16(360), t0 + 0x34: u16(1),
            t0 + 0x38: u8(0),     t0 + 0x10B: u8(1),   t0 + 0x10C: u8(0),
            t0 + 0x110: u8((((1) | (fl8 >> 4)) & 1) | 2 | ((fl8 >> 7) & 0xC)),
            # Slot 1: free
            t1 + 0x111: u8(0x00), t1 + 0x10E: u16(5),
            pool_m: u32(2), pool_m + 8: u64(pool_e),
            blk_va + 0x85: u8(1),
            cmd_va + 0xC0: u64(0x06480000),
            s_bar: u64(STUB_BASE + 0x5F0),
            sp_base + 0x00: u32(1),     # s_44
            sp_base + 0x08: u32(0),     # s_48
            sp_base + 0x10: u32(1),     # w26
            sp_base + 0x18: u64(0x99),  # x13
            sp_base + 0x20: u8(1),      # s_24
            sp_base + 0x28: u32(1),     # w10_in
            sp_base + 0x38: u8(1),      # w8_in
        }
        h.run_both(0x02A08370,
                   x_in={0: alloc_obj, 1: cmd_va, 2: pool_m, 3: HEAP_BASE + 0x7400,
                         4: 0x30, 5: t_type, 6: 640, 7: 360},
                   mem_init=mem_8370,
                   check_ranges=[(t0, 0x2A0), (blk_va + 0x84, 2)],
                   stubs={
                       0x029A25A0: log_args(n_args=1),
                       0x029A25C0: log_args(n_args=1),
                       0x02A08CB0: log_args(n_args=8),
                       0x029D8AF0: log_args(n_args=3),
                       0x02A22BB0: ret_const(blk_va if alloc_ok else 0, n_args=4),
                       0x02A08F60: ret_const(1 if check_ok else 0, n_args=2),
                       0x02A23130: log_args(n_args=3),
                       0x02A09210: log_args(n_args=2),
                       0x02A09130: log_args(n_args=3),
                       STUB_BASE + 0x5F0: log_args(n_args=2),
                   }, check_x0=True, label=lbl)
    h.tested_pcs.discard(0x02A08370)


WAVE_J_HOOK_HARNESS_C = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "cpu.h"
#include "game_hot_hle.h"

extern void hle_game_01c8d770(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

static uint32_t s_gov = 0u;
static bool     s_dense = false;
static bool     s_throttle = false;
static uint64_t s_last_actor = 0ull;
static uint32_t s_last_cadence = 0u;
static uint32_t s_look_calls = 0u;

void wj_set_hooks(uint32_t gov, uint32_t dense, uint32_t throttle) {
    s_gov = gov;
    s_dense = (dense != 0u);
    s_throttle = (throttle != 0u);
    s_last_actor = 0ull;
    s_last_cadence = 0u;
    s_look_calls = 0u;
}
uint64_t wj_last_actor(void)   { return s_last_actor; }
uint32_t wj_last_cadence(void) { return s_last_cadence; }
uint32_t wj_look_calls(void)   { return s_look_calls; }

uint32_t acnh_perf_cpu_gov_level(void) { return s_gov; }
bool     acnh_perf_dense_island_active(void) { return s_dense; }
bool     acnh_perf_should_throttle_onscreen_npc_secondary(uint64_t actor_va, uint32_t cadence) {
    s_last_actor = actor_va;
    s_last_cadence = cadence;
    return s_throttle;
}

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;
void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }
void guest_call(Cpu *c, uint64_t addr) {
    if (addr == 0x01c8e460ull) s_look_calls++;
    if (g_cb) g_cb(c, addr);
}
void wj_run_01c8d770(Cpu *c) { hle_game_01c8d770(c); }
"""


def test_wave_j_npc_look_throttle(tmp_dir: Path):
    hc = tmp_dir / "wj_t39.c"
    hc.write_text(WAVE_J_HOOK_HARNESS_C)
    so = tmp_dir / "libt39_wj.so"
    subprocess.run([
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
        "-DGAME_HOT_HLE_STANDALONE", "-DGAME_HOT_HLE_TEST_WAVE_J_HOOKS",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t39_field_jq_hot.c"),
        str(hc), "-lm", "-o", str(so),
    ], check=True)
    lib = ctypes.CDLL(str(so))
    lib.wj_set_hooks.argtypes = [ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32]
    lib.wj_last_actor.restype = ctypes.c_uint64
    lib.wj_last_cadence.restype = ctypes.c_uint32
    lib.wj_look_calls.restype = ctypes.c_uint32
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    lib.wj_run_01c8d770.argtypes = [ctypes.POINTER(Cpu)]

    mem = (ctypes.c_uint8 * 0x06500000)()
    base = ctypes.addressof(mem)

    def wr(addr: int, data: bytes):
        ctypes.memmove(base + addr, data, len(data))

    def rd32(addr: int) -> int:
        return struct.unpack("<I", ctypes.string_at(base + addr, 4))[0]

    def rd8(addr: int) -> int:
        return ctypes.string_at(base + addr, 1)[0]

    # Setup minimal NpcLookAtCtrl (x19) with 1 active candidate (flag=0, flag2=0)
    x19   = 0x06410000
    p8    = 0x06411000
    actor = 0x06412000
    arr   = 0x06413000
    elem  = 0x06414000
    tbl   = 0x06415000
    tarr  = 0x06415100
    gmgr  = 0x06416000
    vt_f0 = 0x06416800
    pf0_v = 0x06416900
    gd    = 0x06416A00

    @GUEST_CALL_CB
    def cb(cpu_ptr, addr):
        c = cpu_ptr.contents
        if addr == 0x01E76F50:
            c.x[0] = 0x42  # matches elem id so not pruned
        elif addr == 0x01C8E460:
            # Fresh call returns w25=0 and dist=99.0 (differs from cached!)
            wr(int(c.x[2]), f32(99.0))
            c.x[0] = 0
        elif addr == 0x00810600:
            c.x[0] = pf0_v
        elif addr == 0x01CA6670:
            c.x[0] = 0
        else:
            c.x[0] = 0

    lib.test_set_guest_callback(cb)

    def run_case(gov: int, dense: int, throt: int, st_val: int):
        ctypes.memset(base + 0x06400000, 0, 0x00040000)
        wr(0x042D3E18, u64(0x0640F000))
        wr(0x0640F000, u64(gmgr))
        wr(gmgr + 0x1B20, u64(vt_f0))
        wr(vt_f0 + 0xF0, u64(0x00810600))
        wr(pf0_v, f32(5.0))  # threshold 5.0
        wr(0x042F9858, u64(gd))
        wr(gd, u8(1))
        wr(0x042F9860, u64(tbl))
        wr(tbl, u32(2))
        wr(tbl + 8, u64(tarr))
        wr(tarr, u32(0))  # flag=0, flag2=0 -> calls 0x01c8e460 path!
        wr(0x039D63F0, f32(30.0))

        wr(x19 + 0x08, u64(p8))
        wr(p8 + 0x48, u64(actor))
        wr(x19 + 0x294, u32(st_val))
        wr(x19 + 0x2D0, u64(x19 + 0x2C8))  # empty phase-3 list
        wr(x19 + 0x4E0, u32(1))
        wr(x19 + 0x4E8, u64(arr))
        wr(arr, u64(elem))
        # Seed cached values in elem: id=0x42, timer=50, f14=1 (seen!), dist=2.5 (< 5.0)
        wr(elem + 0x00, u32(0x42))
        wr(elem + 0x04, u32(0))
        wr(elem + 0x08, u32(50))
        wr(elem + 0x14, u8(0x01))
        wr(elem + 0x18, f32(2.5))

        lib.wj_set_hooks(gov, dense, throt)
        cpu = Cpu()
        cpu.mem = base
        cpu.sp = 0x0643F000
        cpu.x[0] = x19
        lib.wj_run_01c8d770(ctypes.byref(cpu))
        return lib.wj_look_calls(), lib.wj_last_actor(), lib.wj_last_cadence(), rd8(elem + 0x14), rd32(elem + 0x18), rd32(elem + 0x08)

    # 1. Throttled on gov=2, dense=1, st=1 (walking): skips 0x01c8e460, reuses cached (1, 2.5), timer=0x5a!
    calls, act, cad, f14, d18, tmr = run_case(2, 1, 1, 1)
    assert calls == 0 and act == actor and cad == 3, (calls, hex(act), cad)
    assert (f14 & 1) == 1 and d18 == struct.unpack("<I", f32(2.5))[0] and tmr == 0x5A, (f14, d18, tmr)

    # 2. Active dialogue st=3 & st=4: NEVER throttled!
    for dlg_st in (3, 4):
        calls, _, _, f14, d18, _ = run_case(2, 1, 1, dlg_st)
        assert calls == 1 and (f14 & 1) == 0 and d18 == struct.unpack("<I", f32(99.0))[0], (dlg_st, calls, f14, d18)

    # 3. gov < 2 or !dense or throttle==0: calls 0x01c8e460 normally!
    for args in [(1, 1, 1, 1), (2, 0, 1, 1), (2, 1, 0, 1)]:
        calls, _, _, _, d18, _ = run_case(*args)
        assert calls == 1 and d18 == struct.unpack("<I", f32(99.0))[0], (args, calls, d18)
    print("[t39] Wave J J2-B.4b Npc_checkLookTarget 10 Hz cadence + dialogue guard PASSED!")


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    if not main_nso.exists():
        print(f"ERROR: main NSO not found at {main_nso}")
        sys.exit(1)

    with tempfile.TemporaryDirectory(prefix="test_t39_") as td:
        lib = compile_host_lib(Path(td))
        n_tbl = lib.test_t39_count()
        tbl_pcs = {lib.test_t39_pc(i) for i in range(n_tbl)}
        print(f"[t39] Compiled host standalone harness: {n_tbl} registered PCs")

        h = Harness(main_nso, lib)
        test_section_a(h)
        test_section_b(h)
        test_section_c(h)
        test_section_d_wave_j(h)
        test_wave_j_npc_look_throttle(Path(td))

        missing = tbl_pcs - h.tested_pcs
        extra = h.tested_pcs - tbl_pcs
        assert not missing, f"Untested PCs in t39 table: {[hex(x) for x in sorted(missing)]}"
        assert not extra, f"Tested PCs not in t39 table: {[hex(x) for x in sorted(extra)]}"
        print(f"[t39] ALL {len(tbl_pcs)}/{n_tbl} REGISTERED PCs + 2 EXPORTED PCs PASSED ({h.passed} 0-ULP BIT-EXACT CASES)!")


if __name__ == "__main__":
    main()
