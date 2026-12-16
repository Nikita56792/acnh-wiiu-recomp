#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t42_main_outside.c (all 92 registered PCs across Sections A..E).

Verifies for EVERY registered PC:
  - 0-ULP exact return registers (x0 / w0 / s0)
  - 0-ULP exact guest memory writes across all mutated structs & buffers
  - Exact callee invocation order, target PC, and arguments (x0..x8, s0..s3, stack slots)
  - Strict callee-saved guest register preservation (x19..x30, q8..q15, sp)
  - Live real-NSO verification of all 52 static 1-insn `ret` no-op skips
  - 100% table coverage assertion (tested_pcs == g_game_hot_hle_t42_main_outside_table PCs)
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
    UC_ARM64_REG_X8, UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21,
    UC_ARM64_REG_X22, UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25,
    UC_ARM64_REG_X26, UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29,
    UC_ARM64_REG_X30, UC_ARM64_REG_SP, UC_ARM64_REG_PC,
    UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2, UC_ARM64_REG_Q3,
    UC_ARM64_REG_Q4, UC_ARM64_REG_Q5, UC_ARM64_REG_Q6, UC_ARM64_REG_Q7,
    UC_ARM64_REG_Q8, UC_ARM64_REG_Q9, UC_ARM64_REG_Q10, UC_ARM64_REG_Q11,
    UC_ARM64_REG_Q12, UC_ARM64_REG_Q13, UC_ARM64_REG_Q14, UC_ARM64_REG_Q15,
    UC_ARM64_REG_CPACR_EL1, UC_ARM64_REG_TPIDRRO_EL0,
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

extern const GameHotHleEntry *game_hot_hle_t42_main_outside_entries(uint32_t *out_count);
extern void hle_game_01573380(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;
static uint32_t g_test_core_id = 0u;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }
void test_set_core_id(uint32_t id) { g_test_core_id = id; }

void hle_nn_os_get_current_core_number(Cpu *c) {
    c->x[0] = (uint64_t)g_test_core_id;
}

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t42_count(void) {
    uint32_t n = 0;
    game_hot_hle_t42_main_outside_entries(&n);
    return n;
}

uint32_t test_t42_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t42_main_outside_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t42_main_outside_entries(&n);
    for (uint32_t i = 0; i < n; i++) {
        if (e[i].guest_pc == pc) {
            g_guest_base = c->mem;
            e[i].fn(c);
            return 1;
        }
    }
    if (pc == 0x01573380u) {
        g_guest_base = c->mem;
        hle_game_01573380(c);
        return 1;
    }
    return 0;
}
"""


def compile_host_lib(tmp_dir: Path) -> ctypes.CDLL:
    harness_c = tmp_dir / "harness_t42.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt42_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t42_main_outside.c"),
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
    lib.test_set_core_id.argtypes = [ctypes.c_uint32]
    lib.test_t42_count.restype = ctypes.c_uint32
    lib.test_t42_pc.argtypes = [ctypes.c_uint32]
    lib.test_t42_pc.restype = ctypes.c_uint32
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


def plt_memcmp_silent(ctx: StubCtx, _addr: int):
    a = ctx.rd(ctx.get_x(0), ctx.get_x(2))
    b = ctx.rd(ctx.get_x(1), ctx.get_x(2))
    if a == b:
        ctx.set_x(0, 0)
    else:
        for ba, bb in zip(a, b):
            if ba != bb:
                ctx.set_x(0, (ba - bb) & 0xFFFFFFFF)
                return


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


def ptr_array_erase_stub(ctx: StubCtx, addr: int):
    """Exact model of sead::PtrArrayImpl::erase(idx, cnt) at 0x02968180."""
    arr_obj = ctx.get_x(0)
    idx = ctx.get_x(1) & 0xFFFFFFFF
    cnt = ctx.get_x(2) & 0xFFFFFFFF
    ctx.log.append((addr, arr_obj, idx, cnt))
    n = struct.unpack("<I", ctx.rd(arr_obj, 4))[0]
    buf = struct.unpack("<Q", ctx.rd(arr_obj + 8, 8))[0]
    if idx < n and cnt > 0:
        rm = min(cnt, n - idx)
        tail = n - (idx + rm)
        if tail > 0:
            data = ctx.rd(buf + (idx + rm) * 8, tail * 8)
            ctx.wr(buf + idx * 8, data)
        ctx.wr(arr_obj, u32(n - rm))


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
        code_init: dict[int, bytes] = None,
        check_ranges: list[tuple[int, int]] = None,
        stubs: dict[int, callable] = None,
        uc_only_stubs: dict[int, callable] = None,
        tpidrro: int = 0,
        core_id: int = 0,
        check_x0: bool = False,
        check_x0_w: bool = False,
        check_s0: bool = False,
        label: str = "",
    ):
        x_in = x_in or {}
        q_in = q_in or {}
        mem_init = mem_init or {}
        code_init = code_init or {}
        check_ranges = check_ranges or []
        stubs = stubs or {}
        uc_only_stubs = uc_only_stubs or {}

        sp_init = STACK_BASE + STACK_SIZE - 0x4000

        main_patches = []
        for addr, data in mem_init.items():
            if MAIN_BASE <= addr < MAIN_BASE + self.main_img_size:
                off = addr - MAIN_BASE
                main_patches.append((addr, bytes(self.main_img_clean[off:off + len(data)])))

        max_heap = HEAP_BASE + 0x60000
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
        for addr, code in code_init.items():
            self.mu.mem_write(addr, code)
            self.mu.ctl_remove_cache(addr, addr + len(code))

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

        default_plt = {
            0x0320E430: plt_memcpy_silent,
            0x0320E440: plt_memset_silent,
            0x0320E5B0: plt_memcmp_silent,
        }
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
        self.mu.reg_write(UC_ARM64_REG_TPIDRRO_EL0, tpidrro & 0xFFFFFFFFFFFFFFFF)

        try:
            self.mu.emu_start(pc, RET_LR, timeout=5_000_000, count=500_000)
        finally:
            for h in hooks:
                self.mu.hook_del(h)
            for s_addr in all_uc_stubs:
                self.mu.ctl_remove_cache(s_addr, s_addr + 4)
            for addr, code in code_init.items():
                self.mu.mem_write(addr, ARM64_RET_INSN * ((len(code) + 3) // 4))
                self.mu.ctl_remove_cache(addr, addr + len(code))

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_s0 = self.mu.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF
        uc_mem = {rng: bytes(self.mu.mem_read(rng[0], rng[1])) for rng in check_ranges}

        for addr, orig in main_patches:
            self.mu.mem_write(addr, orig)

        # ---- 2. Host-compiled C HLE ----
        arena_base = ctypes.addressof(self.arena)
        ctypes.memset(arena_base + HEAP_BASE, 0, zero_len)
        ctypes.memset(arena_base + STACK_BASE, 0, STACK_SIZE)
        for addr, data in mem_init.items():
            ctypes.memmove(arena_base + addr, data, len(data))

        cpu = Cpu()
        cpu.mem = arena_base
        cpu.sp = sp_init
        cpu.tpidrro = tpidrro & 0xFFFFFFFFFFFFFFFF
        for r in range(9):
            cpu.x[r] = x_in.get(r, 0) & 0xFFFFFFFFFFFFFFFF
        for r in range(8):
            val = q_in.get(r, 0) & ((1 << 128) - 1)
            raw = val.to_bytes(16, "little")
            for bi in range(16):
                cpu.v[r].b[bi] = raw[bi]
        for idx, val in enumerate(callee_x_sentinels):
            cpu.x[19 + idx] = val
        for idx, val in enumerate(callee_v_sentinels):
            raw = val.to_bytes(16, "little")
            for bi in range(16):
                cpu.v[8 + idx].b[bi] = raw[bi]

        c_log = []
        all_c_stubs = dict(default_plt)
        all_c_stubs.update(stubs)

        def on_guest_call(c_ptr, target):
            c = c_ptr.contents
            def c_get_x(r): return c.x[r]
            def c_set_x(r, v): c.x[r] = v & 0xFFFFFFFFFFFFFFFF
            def c_get_q(r): return int.from_bytes(bytes(c.v[r].b), "little")
            def c_set_q(r, v):
                raw = (v & ((1 << 128) - 1)).to_bytes(16, "little")
                for bi in range(16):
                    c.v[r].b[bi] = raw[bi]
            def c_get_s_bits(r): return struct.unpack("<I", bytes(c.v[r].b[:4]))[0]
            def c_set_s_bits(r, u):
                raw = struct.pack("<I", u & 0xFFFFFFFF) + b"\x00" * 12
                for bi in range(16):
                    c.v[r].b[bi] = raw[bi]
            def c_get_s(r): return bits_f32(c_get_s_bits(r))
            def c_set_s(r, val): c_set_s_bits(r, f32_bits(val))
            def c_get_sp(): return c.sp
            def c_get_lr(): return c.x[30]
            def c_rd(a, sz): return ctypes.string_at(arena_base + a, sz)
            def c_wr(a, b): ctypes.memmove(arena_base + a, b, len(b))

            c_ctx = StubCtx(c_get_x, c_set_x, c_get_q, c_set_q,
                            c_get_s, c_set_s, c_get_s_bits, c_set_s_bits,
                            c_get_sp, c_get_lr, c_rd, c_wr, c_log)
            if target in all_c_stubs:
                all_c_stubs[target](c_ctx, target)
            else:
                raise AssertionError(f"[{label}] Unexpected C guest_call to {target:#010x}")

        self._cb_ref = GUEST_CALL_CB(on_guest_call)
        self.lib.test_set_guest_callback(self._cb_ref)
        self.lib.test_set_core_id(core_id)

        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"PC {pc:#010x} not registered in t42_main_outside table!"

        c_x0 = cpu.x[0]
        c_s0 = struct.unpack("<I", bytes(cpu.v[0].b[:4]))[0]
        c_mem = {rng: ctypes.string_at(arena_base + rng[0], rng[1]) for rng in check_ranges}

        for addr, orig in main_patches:
            ctypes.memmove(arena_base + addr, orig, len(orig))

        # ---- 3. Strict Verification ----
        tag = f"[{label} pc={pc:#010x}]"
        if check_x0:
            assert c_x0 == uc_x0, f"{tag} x0 mismatch: C={c_x0:#x} vs UC={uc_x0:#x}"
        if check_x0_w:
            assert (c_x0 & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), (
                f"{tag} w0 mismatch: C={c_x0 & 0xFFFFFFFF:#x} vs UC={uc_x0 & 0xFFFFFFFF:#x}"
            )
        if check_s0:
            assert c_s0 == uc_s0, f"{tag} s0 mismatch: C={c_s0:#010x} vs UC={uc_s0:#010x}"

        assert c_log == uc_log, f"{tag} call log mismatch:\n  C ={c_log}\n  UC={uc_log}"

        for rng in check_ranges:
            if c_mem[rng] != uc_mem[rng]:
                for off in range(rng[1]):
                    if c_mem[rng][off] != uc_mem[rng][off]:
                        raise AssertionError(
                            f"{tag} RAM mismatch at {rng[0]+off:#010x} (off +{off:#x}): "
                            f"C={c_mem[rng][off:off+16].hex()} vs UC={uc_mem[rng][off:off+16].hex()}"
                        )

        for idx, val in enumerate(callee_x_sentinels):
            assert cpu.x[19 + idx] == val, (
                f"{tag} Clobbered callee-saved x{19+idx}: {cpu.x[19+idx]:#x} != {val:#x}"
            )
        for idx, val in enumerate(callee_v_sentinels):
            got = int.from_bytes(bytes(cpu.v[8 + idx].b), "little")
            assert got == val, f"{tag} Clobbered callee-saved v{8+idx}: {got:#x} != {val:#x}"
        assert cpu.sp == sp_init, f"{tag} SP not restored: {cpu.sp:#x} != {sp_init:#x}"

        self.tested_pcs.add(pc)
        self.passed += 1


# ============================================================================
# Section A — Priority 1: PLT & Micro-Leaf Sweep (6 PCs)
# ============================================================================

def test_section_a(h: Harness):
    b0 = h.passed
    # 1-2. 0x031fe290 (CS unlock thunk +0x80) & 0x031fe280 (CS lock thunk +0x80)
    for pc, target in [(0x031fe290, 0x029a25c0), (0x031fe280, 0x029a25a0)]:
        for base in [HEAP_BASE + 0x1000, HEAP_BASE + 0x54320]:
            h.run_both(
                pc,
                x_in={0: base},
                stubs={target: log_args(1)},
                label=f"{pc:08x}_{base:x}",
            )

    # 3. 0x029b9890 (3i leaf: [x0+0x17c] & 1)
    obj = HEAP_BASE + 0x1000
    for val in [0x00, 0x01, 0x02, 0xFE, 0xFF, 0x55, 0xAA]:
        h.run_both(
            0x029b9890,
            x_in={0: obj},
            mem_init={obj + 0x17c: u8(val)},
            check_x0_w=True,
            label=f"029b9890_{val:02x}",
        )

    # 4. 0x02c40b30 (9i Handle::isValid)
    hdl = HEAP_BASE + 0x1000
    tgt = HEAP_BASE + 0x2000
    for ptr, ga, gb in [(0, 1, 1), (tgt, 0, 0), (tgt, 42, 42), (tgt, 42, 43), (tgt, 0xFFFFFFFF, 0xFFFFFFFF)]:
        h.run_both(
            0x02c40b30,
            x_in={0: hdl},
            mem_init={hdl + 0xa8: u64(ptr), hdl + 0xb0: u32(ga), tgt + 0x34: u32(gb)},
            check_x0_w=True,
            label=f"02c40b30_{ptr:x}_{ga}_{gb}",
        )

    # 5. 0x0320e5c0 (PLT GetTlsValue): real ARM64 code at GOT target [0x042ce8a8]
    tls_page = HEAP_BASE + 0x3000
    ttype    = HEAP_BASE + 0x4000
    got_fn   = STUB_BASE + 0x400
    tls_code = b"".join(u32(w) for w in [0xd53bd068, 0xf940fd08, 0x91020108, 0xf8607900, 0xd65f03c0])
    for slot in [0, 1, 7, 31]:
        val = 0x123456789ABCDEF0 ^ (slot * 0x0101010101010101)
        h.run_both(
            0x0320e5c0,
            x_in={0: slot},
            tpidrro=tls_page,
            mem_init={
                0x042ce8a8: u64(got_fn),
                tls_page + 0x1f8: u64(ttype),
                ttype + 0x80 + slot * 8: u64(val),
            },
            code_init={got_fn: tls_code},
            check_x0=True,
            label=f"0320e5c0_slot{slot}",
        )

    # 6. 0x0320e5e0 (PLT GetCurrentCoreNumber): real ARM64 `movz w0, #cid; ret` at GOT [0x042ce8b8]
    got_core = STUB_BASE + 0x440
    for cid in [0, 1, 2]:
        core_code = u32(0x52800000 | (cid << 5)) + ARM64_RET_INSN
        h.run_both(
            0x0320e5e0,
            core_id=cid,
            mem_init={0x042ce8b8: u64(got_core)},
            code_init={got_core: core_code},
            check_x0_w=True,
            label=f"0320e5e0_core{cid}",
        )

    print(f"  [PASS] Section A: PLT & Micro-Leaf Sweep (6 PCs, {h.passed - b0} cases, 0 ULP)")


# ============================================================================
# Section B — Priority 2: 0x02c5cdb0 Family (14 dispatchers) + 7 Active vfn_40
#             Listeners + 0x02a9c560 / 0x01667160 / 0x02a9c600 (24 PCs)
# ============================================================================

def test_section_b(h: Harness):
    b0 = h.passed

    # 7-20. All 14 RenderPass circular-list dispatchers + live verification of ALL 52 real 1-insn `ret` noops!
    dispatchers = [
        (0x02c5cb60, 0x10, 3, [0x01660d70]),
        (0x02c5cbc0, 0x18, 3, [0x01660d80]),
        (0x02c5cc20, 0x20, 3, [0x01660d90]),
        (0x02c5cc80, 0x28, 3, [0x01660da0]),
        (0x02c5cce0, 0x30, 3, [0x01663650]),
        (0x02c5cd40, 0x38, 4, [0x01663660]),
        (0x02c5cdb0, 0x40, 5, [0x01712270, 0x01663430, 0x01736df0, 0x01748b90,
                               0x01763200, 0x01791070, 0x01797560, 0x0179ce90]),
        (0x02c5ce30, 0x48, 5, [0x01660db0, 0x0178df20, 0x01791640, 0x01797c30,
                               0x0179cf20, 0x017a20b0]),
        (0x02c5ceb0, 0x50, 5, [0x01660dc0, 0x016633a0, 0x01666040, 0x01711720]),
        (0x02c5cf30, 0x58, 5, [0x01660dd0, 0x01666030, 0x01711970, 0x01737110,
                               0x01748ba0, 0x017636c0, 0x0178df10, 0x01791630,
                               0x01797c20, 0x017a0c60, 0x017a20a0]),
        (0x02c5cfb0, 0x60, 5, [0x01660de0, 0x01797c40]),
        (0x02c5d030, 0x68, 2, [0x01660df0, 0x0178e2f0]),
        (0x02c5d090, 0x70, 3, [0x01660e00, 0x01663450, 0x01666110, 0x01711a10,
                               0x01738210, 0x0173c040, 0x01757c00, 0x01764210,
                               0x01791dc0, 0x01797f50, 0x0179dd10, 0x017a0cf0]),
        (0x02c5d0f0, 0x78, 2, [0x01660e10]),
    ]
    self_va = HEAP_BASE + 0x1000
    head_va = self_va + 0x10
    act_fn1 = STUB_BASE + 0x100
    act_fn2 = STUB_BASE + 0x140

    for pc, voff, nargs, noops in dispatchers:
        # Case 1: Empty list (head->next == head)
        h.run_both(
            pc,
            x_in={0: self_va, 1: 0xAA, 2: 0x100000003, 3: 0xCC, 4: 0xDD},
            mem_init={head_va + 8: u64(head_va)},
            stubs={act_fn1: log_args(nargs)},
            label=f"{pc:08x}_empty",
        )
        # Case 2: Active nodes interleaved with ALL real-NSO 1-insn `ret` no-ops (unstubbed!)
        fns = [act_fn1] + noops + [act_fn2]
        mem = {}
        nodes = [HEAP_BASE + 0x2000 + i * 0x40 for i in range(len(fns))]
        for i, fn_va in enumerate(fns):
            nxt = nodes[i + 1] if i + 1 < len(fns) else head_va
            obj_i = HEAP_BASE + 0x4000 + i * 0x40
            vt_i  = HEAP_BASE + 0x6000 + i * 0x100
            mem[nodes[i] + 8]    = u64(nxt)
            mem[nodes[i] + 0x10] = u64(obj_i)
            mem[obj_i]           = u64(vt_i)
            mem[vt_i + voff]     = u64(fn_va)
        mem[head_va + 8] = u64(nodes[0])
        h.run_both(
            pc,
            x_in={0: self_va, 1: 0x11223344, 2: 0xdead000000000005, 3: 0x5566, 4: 0x7788},
            mem_init=mem,
            stubs={act_fn1: log_args(nargs), act_fn2: log_args(nargs)},
            label=f"{pc:08x}_active_and_{len(noops)}noops",
        )

    # 21. 0x01665440 (listener #1)
    obj = HEAP_BASE + 0x1000
    vt  = HEAP_BASE + 0x2000
    ctx4 = HEAP_BASE + 0x3000
    v_c0 = STUB_BASE + 0x200
    for w2, b38, rc0, cnt in [(1, 1, 1, 2), (0, 0, 1, 2), (0, 1, 0, 2), (0, 1, 1, 0), (0, 1, 1, 3)]:
        h.run_both(
            0x01665440,
            x_in={0: obj, 1: 0x111, 2: w2, 3: 0x333, 4: ctx4},
            mem_init={obj: u64(vt), vt + 0xc0: u64(v_c0), obj + 0x38: u8(b38), obj + 0x790: i32(cnt)},
            check_ranges=[(ctx4 + 0xd8, 8)],
            stubs={
                v_c0: ret_const(rc0, 1),
                0x016654f0: log_args(4),
                0x010568c0: log_args(3),
            },
            label=f"01665440_{w2}_{b38}_{rc0}_{cnt}",
        )

    # 22. 0x01711980 (listener #2)
    for w2, b38, rc0 in [(1, 1, 1), (0, 0, 1), (0, 1, 0), (0, 1, 1)]:
        h.run_both(
            0x01711980,
            x_in={0: obj, 1: 0x111, 2: w2, 3: 0x333, 4: ctx4},
            mem_init={obj: u64(vt), vt + 0xc0: u64(v_c0), obj + 0x38: u8(b38)},
            stubs={v_c0: ret_const(rc0, 1), 0x01711730: log_args(4)},
            label=f"01711980_{w2}_{b38}_{rc0}",
        )

    # 23. 0x01723de0 (listener #3)
    g_c48 = HEAP_BASE + 0x4000
    g_obj = HEAP_BASE + 0x4100
    for b38, rc0, r_c7, w2 in [(0, 1, 1, 0), (1, 0, 1, 0), (1, 1, 0, 0), (1, 1, 1, 1), (1, 1, 1, 0)]:
        h.run_both(
            0x01723de0,
            x_in={0: obj, 1: 0x111, 2: w2},
            mem_init={
                obj: u64(vt), vt + 0xc0: u64(v_c0), obj + 0x38: u8(b38),
                0x042d0c48: u64(g_c48), g_c48: u64(g_obj),
            },
            check_ranges=[(obj + 0xe08, 4)],
            stubs={
                v_c0: ret_const(rc0, 1),
                0x02c75140: ret_const(r_c7, 1),
                0x01723e70: log_args(2),
                0x01724000: log_args(2),
                0x01724550: log_args(2),
            },
            label=f"01723de0_{b38}_{rc0}_{r_c7}_{w2}",
        )

    # 24. 0x0173bc60 (listener #4, pure leaf)
    x3_va = HEAP_BASE + 0x2000
    x4_va = HEAP_BASE + 0x6000
    arr_hdr = HEAP_BASE + 0x6100
    elem_buf = HEAP_BASE + 0x10000
    for w2, idx, lim in [(1, 0, 4), (0, 2, 4), (0, 5, 4)]:
        h.run_both(
            0x0173bc60,
            x_in={0: obj, 2: w2, 3: x3_va, 4: x4_va},
            mem_init={
                obj + 0x7d8: b"\xAA" * 0x30,
                x3_va + 0x3468: u64(arr_hdr),
                x4_va + 8: u8(idx),
                arr_hdr + 8: u32(lim),
                arr_hdr + 0x10: u64(elem_buf),
                elem_buf + 4: u32(0x11),
                elem_buf + 2 * 0x2558 + 4: u32(0x22),
            },
            check_ranges=[(obj + 0x7d8, 0x30), (elem_buf, 8), (elem_buf + 2 * 0x2558, 8)],
            label=f"0173bc60_{w2}_{idx}_{lim}",
        )

    # 25. 0x01765eb0 (listener #5)
    wmgr_slot = HEAP_BASE + 0x5000
    wmgr      = HEAP_BASE + 0x5100
    ret_sub   = HEAP_BASE + 0x8000
    dst_e48   = HEAP_BASE + 0x10000
    for w2, b38, rc0, w140, r_bf10, r_98e0 in [
        (2, 1, 1, 2, 0, 1),
        (0, 0, 1, 2, 0, 0),
        (0, 1, 0, 2, 0, 0),
        (0, 1, 1, 1, 0, 0),
        (0, 1, 1, 2, 1, 0),
        (0, 1, 1, 2, 0, 0),
        (1, 0, 1, 2, 0, 0),
        (1, 1, 0, 2, 0, 1),
        (1, 1, 1, 2, 0, 1),
    ]:
        h.run_both(
            0x01765eb0,
            x_in={0: obj, 1: 0xAAA, 2: w2, 4: ctx4},
            mem_init={
                obj: u64(vt), vt + 0xc0: u64(v_c0), obj + 0x38: u8(b38), obj + 0x2a8: u64(0x9999),
                0x042d0780: u64(wmgr_slot), wmgr_slot: u64(wmgr), wmgr + 0x140: i32(w140),
                ret_sub + 0x4b10: u64(dst_e48),
            },
            check_ranges=[(dst_e48 + 0xe48, 8), (ctx4 + 0xc8, 8)],
            stubs={
                v_c0: ret_const(rc0, 1),
                0x0176bf10: ret_const(r_bf10, 1),
                0x01794f30: ret_const(ret_sub, 2),
                0x017998e0: ret_const(r_98e0, 1),
                0x01765fa0: log_args(4),
                0x029d9c00: log_args(2),
            },
            label=f"01765eb0_w{w2}_b{b38}_c{rc0}_m{w140}_f{r_bf10}_g{r_98e0}",
        )

    # 26. 0x0178dce0 (listener #6)
    for w2 in [0, 1]:
        h.run_both(
            0x0178dce0,
            x_in={0: obj, 2: w2, 4: ctx4},
            check_ranges=[(ctx4 + 0x40, 8)],
            stubs={0x0178dd20: log_args(1)},
            label=f"0178dce0_{w2}",
        )

    # 27. 0x0179fab0 (listener #7)
    p4f30 = HEAP_BASE + 0x9000
    for w2, b38, rc0, sub_ret, p_val, flg in [
        (1, 1, 1, ret_sub, p4f30, 8),
        (0, 0, 1, ret_sub, p4f30, 8),
        (0, 1, 0, ret_sub, p4f30, 8),
        (0, 1, 1, 0, 0, 0),
        (0, 1, 1, ret_sub, 0, 0),
        (0, 1, 1, ret_sub, p4f30, 0x00),
        (0, 1, 1, ret_sub, p4f30, 0x08),
        (0, 1, 1, ret_sub, p4f30, 0xFF),
    ]:
        h.run_both(
            0x0179fab0,
            x_in={0: obj, 1: 0x222, 2: w2, 4: ctx4},
            mem_init={
                obj: u64(vt), vt + 0xc0: u64(v_c0), obj + 0x38: u8(b38), obj + 0x5e0: u8(0xAA),
                0x042d0780: u64(wmgr_slot), wmgr_slot: u64(wmgr),
                ret_sub + 0x4f30: u64(p_val), p4f30 + 0x10: u32(flg),
            },
            check_ranges=[(obj + 0x5e0, 1), (ctx4 + 0xe8, 8)],
            stubs={
                v_c0: ret_const(rc0, 1),
                0x01794f30: ret_const(sub_ret, 2),
                0x0179fb50: log_args(4),
            },
            label=f"0179fab0_{w2}_{b38}_{rc0}_{sub_ret:x}_{p_val:x}_{flg:x}",
        )

    # 28. 0x02a9c560 (DepthShadow::draw)
    ds = HEAP_BASE + 0x1000
    ds_arr = HEAP_BASE + 0x4000
    for b48, idx, cnt in [(0, 0, 2), (1, 1, 2), (1, 3, 2)]:
        h.run_both(
            0x02a9c560,
            x_in={0: ds, 1: 0x111, 2: idx, 3: 0x333, 4: 0x444},
            mem_init={ds + 0x48: u8(b48), ds + 0x180: u32(cnt), ds + 0x188: u64(ds_arr)},
            check_ranges=[(ds_arr + 0xdc8, 1), (ds_arr + 0xdd0 + 0xdc8, 1)],
            stubs={
                0x02a9c600: log_args(5),
                0x02a9c9c0: log_args(5),
                0x02a9ce90: log_args(5),
            },
            label=f"02a9c560_{b48}_{idx}_{cnt}",
        )

    # 29. 0x01667160 (RenderTarget::copyAndSetDirty)
    rt_dst = HEAP_BASE + 0x1000
    rt_src = HEAP_BASE + 0x2000
    rt_vt  = HEAP_BASE + 0x3000
    rt_v10 = STUB_BASE + 0x240
    src_bytes = bytes((i * 7 + 3) & 0xFF for i in range(0xA0))
    for w2, w3, old_d4, old_d6, old_flg in [
        (5, 10, 10, 5, 0x00),
        (5, 11, 10, 5, 0x10),
        (6, 10, 10, 5, 0x04),
        (6, 11, 10, 5, 0x02),
    ]:
        h.run_both(
            0x01667160,
            x_in={0: rt_dst, 1: rt_src, 2: w2, 3: w3},
            mem_init={
                rt_dst: u64(rt_vt), rt_vt + 0x10: u64(rt_v10),
                rt_dst + 0xd0: u32(old_flg), rt_dst + 0xd4: u16(old_d4), rt_dst + 0xd6: u8(old_d6),
                rt_src: src_bytes,
            },
            check_ranges=[(rt_dst, 0xE0)],
            stubs={
                0x029cc190: log_args(1),
                0x029cc200: log_args(2),
                rt_v10: log_args(1),
            },
            label=f"01667160_{w2}_{w3}_{old_d4}_{old_d6}",
        )

    # 30. 0x02a9c600 (DepthShadow::drawPass1 — covers uncontended, compile, contended sleep + smulh64, draw call)
    p0_slot = HEAP_BASE + 0x2000
    p0 = HEAP_BASE + 0x2100
    p1 = HEAP_BASE + 0x2200
    p2 = HEAP_BASE + 0x2800
    p3 = HEAP_BASE + 0x2900
    sh_base = HEAP_BASE + 0x3000
    sh_arr  = HEAP_BASE + 0x3600
    cmd_ctx = HEAP_BASE + 0x3800
    x26_obj = HEAP_BASE + 0x3900
    g_dda0  = HEAP_BASE + 0x3a00
    g_freq  = HEAP_BASE + 0x3a20
    nvn1_slot = HEAP_BASE + 0x3a40
    nvn2_slot = HEAP_BASE + 0x3a50
    nvn1_fn = STUB_BASE + 0x280
    nvn2_fn = STUB_BASE + 0x2c0
    ds_elem = HEAP_BASE + 0x8000

    for case_i, (b48, f380, lk_init, w960, x25_arg, w7c0, w7c4, sh_n) in enumerate([
        (0, 0x00, 0x00000000, 0, 0, 1280, 720, 2),
        (1, 0x04, 0x00000000, 0, 0, 1280, 720, 2),
        (1, 0x00, 0x00000000, 0, 0, 1280, -32, 2),
        (1, 0x20, 0x00000001, 6, 0x0640BEEF, -64, 512, 1),
        (1, 0x00, 0x80000001, 0, 0, 640, 480, 2),
    ]):
        bit5 = (f380 >> 5) & 1
        sh_va = sh_base + bit5 * 0x190

        def sleep_stub(ctx: StubCtx, addr: int, _sh=sh_va):
            ctx.log.append((addr, ctx.get_x(0)))
            ctx.wr(_sh + 0x14, u32(0))

        def compile_stub(ctx: StubCtx, addr: int):
            ctx.log.append((addr, ctx.get_x(0)))

        def stub_d0a20(ctx: StubCtx, addr: int):
            clr_p = ctx.get_x(3)
            ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(4),
                            ctx.get_s_bits(0), ctx.rd(clr_p, 16).hex()))

        def stub_a6380(ctx: StubCtx, addr: int):
            st_p = ctx.get_x(0)
            ctx.log.append((addr, ctx.get_x(1),
                            struct.unpack("<H", ctx.rd(st_p, 2))[0],
                            struct.unpack("<I", ctx.rd(st_p + 4, 4))[0],
                            struct.unpack("<I", ctx.rd(st_p + 0x28, 4))[0],
                            struct.unpack("<H", ctx.rd(st_p + 0x2c, 2))[0]))

        h.run_both(
            0x02a9c600,
            x_in={0: ds, 1: cmd_ctx, 2: 0, 3: x26_obj, 4: x25_arg},
            mem_init={
                ds + 0x48: u8(b48), ds + 0x380: u32(f380),
                ds + 0x180: u32(2), ds + 0x188: u64(ds_elem),
                ds + 0x940: u32(3), ds + 0x944: u32(4), ds + 0x960: u32(w960),
                ds_elem + 0x7c0: i32(w7c0), ds_elem + 0x7c4: i32(w7c4),
                ds_elem + 0x97c: u16(7), ds_elem + 0x97e: u8(2),
                ds_elem + 0xdc0: i32(1),
                cmd_ctx + 0xc0: u64(0xCAFE00),
                x26_obj + 0x20: u64(0x6409000),
                0x042e8c28: u64(p0_slot), p0_slot: u64(p0),
                p0 + 0x10: u64(p1), p1 + 0x458: u64(p2), p2 + 8: u64(p3),
                p3 + 0x20: u32(2), p3 + 0x28: u64(sh_base),
                sh_va + 0x14: u32(lk_init), sh_va + 0x60: u32(sh_n), sh_va + 0x68: u64(sh_arr),
                0x0430dda0: u64(g_dda0), g_dda0: u64(0x640A000),
                0x042d1150: u64(g_freq), g_freq: u64(19200000),
                0x042e7890: u64(nvn1_slot), nvn1_slot: u64(nvn1_fn),
                0x042e7898: u64(nvn2_slot), nvn2_slot: u64(nvn2_fn),
            },
            check_ranges=[(ds_elem + 0x9a8, 0x60), (sh_va + 0x14, 4)],
            stubs={
                0x01667160: log_args(4),
                0x029a6140: log_args(2),
                0x029a9880: log_args(2),
                0x029a9960: log_args(3),
                0x029d1360: log_args(2),
                0x029d0a20: stub_d0a20,
                0x029a62e0: log_args(1),
                0x029a6380: stub_a6380,
                0x029d4d90: log_args(2),
                0x02a9c1f0: log_args(4),
                0x029d9c00: log_args(2),
                0x029d5320: compile_stub,
                0x029a2f90: sleep_stub,
                0x029d9dc0: log_args(5),
                0x029ca970: log_args(2, s_args=1),
                0x029db560: log_args(2),
                nvn1_fn: ret_const(0xFEEDFACE, 1),
                nvn2_fn: log_args(5),
            },
            label=f"02a9c600_c{case_i}",
        )

    print(f"  [PASS] Section B: 0x02c5cdb0 Family + 7 Listeners + DepthShadow (24 PCs, {h.passed - b0} cases, 0 ULP)")


# ============================================================================
# Section C — Priority 3: `outside` Monsters 0x02c75710..6e20,
#             0x02efe540/6c0 Projection Chain, and 0x02b4c7c0's 5 COLD Callees (17 PCs)
# ============================================================================

def test_section_c(h: Harness):
    b0 = h.passed
    rng = random.Random(42001)

    # 31-32. 0x02c75710 (Controller::clear) & 0x02c765c0 (ControllerState::clear)
    ctrl = HEAP_BASE + 0x1000
    g_zero = HEAP_BASE + 0x3000
    h.run_both(
        0x02c765c0,
        x_in={0: ctrl + 8},
        mem_init={
            ctrl + 8: b"\x77" * 0xA0,
            0x042d1748: u64(g_zero),
            g_zero: u64(0x3f800000bf800000),
        },
        check_ranges=[(ctrl + 8, 0xA0)],
        label="02c765c0_basic",
    )
    h.run_both(
        0x02c75710,
        x_in={0: ctrl},
        mem_init={
            ctrl: b"\xCC" * 0xC40,
            0x042d1748: u64(g_zero),
            g_zero: u64(0x1122334455667788),
        },
        check_ranges=[(ctrl, 0x160), (ctrl + 0xbd0, 0x10), (ctrl + 0xc20, 0x18)],
        label="02c75710_live_inlined_65c0",
    )

    # 33. 0x02c75800 (Controller::calcImpl)
    dev = HEAP_BASE + 0x4000
    dev_vt = HEAP_BASE + 0x4400
    dev_v30 = STUB_BASE + 0x300
    for has_dev, conn in [(0, 0), (1, 0), (1, 1)]:
        h.run_both(
            0x02c75800,
            x_in={0: ctrl},
            mem_init={
                ctrl + 0xc20: u64(dev if has_dev else 0),
                ctrl + 0xc28: u32(12), ctrl + 0xc2c: u32(6),
                dev: u64(dev_vt), dev_vt + 0x30: u64(dev_v30),
                dev + 0x114: u32(0x12345678),
                dev + 0x120: f32(0.5) + f32(-0.25) + f32(0.75) + f32(-1.0),
            },
            check_ranges=[(ctrl + 8, 0xA0)],
            stubs={
                dev_v30: ret_const(conn, 1),
                0x02c765c0: log_args(1),
                0x02c76600: log_args(7),
            },
            label=f"02c75800_d{has_dev}_c{conn}",
        )

    # 34. 0x02c76600 (ControllerState::updateHoldAndRepeat — edge cases: w5==0, -1, INT32_MIN, hold/repeat)
    st_dst = HEAP_BASE + 0x1000
    st_in  = HEAP_BASE + 0x1200
    st_l   = HEAP_BASE + 0x1210
    st_r   = HEAP_BASE + 0x1220
    st_prv = HEAP_BASE + 0x1300
    for idx, (hold, prev, w4, w5, init_cnts) in enumerate([
        (0xFFFFFFFF, 0x55555555, 12, 6, [i for i in range(32)]),
        (0xAAAAAAAA, 0x0F0F0F0F, 12, 0, [0, 1, 11, 12, 13, 18, 24] + [5] * 25),
        (0x0000000F, 0x00000000, 1, -1, [0x7FFFFFFF, 0x80000000, 0, 10] + [0] * 28),
        (0x00000000, 0xFFFFFFFF, 10, 3, [20] * 32),
        (0x80000001, 0x80000001, 5, 4, [4, 5, 8, 9] + [15] * 28),
        (0x00000000, 0x00000000, 12, 6, [0] * 32),
        (0x00000000, 0x00000000, 12, 6, [7] * 32),
        (0x00000000, 0x00000000, 0, 6, [0] * 32),
        (0x00000000, 0x00000000, -3 & 0xFFFFFFFF, 3, [0] * 32),
        (0x00000010, 0x00000030, 12, 6, [0, 0, 0, 0, 11, 15] + [0] * 26),
    ]):
        cnt_bytes = b"".join(u32(c) for c in init_cnts)
        h.run_both(
            0x02c76600,
            x_in={0: st_dst, 1: st_in, 2: st_l, 3: st_r, 4: w4, 5: w5 & 0xFFFFFFFF, 6: st_prv},
            mem_init={
                st_dst + 4: cnt_bytes, st_dst + 0x8c: u32(0xDEAD0000),
                st_in: u32(hold),
                st_l: f32(0.25) + f32(-0.5),
                st_r: f32(0.75) + f32(1.0),
                st_prv: u32(prev),
            },
            check_ranges=[(st_dst, 0xA0)],
            label=f"02c76600_c{idx}",
        )

    # 35. 0x02c76e20 (ControllerMgr::init — both cold guards and warm guards)
    mgr = HEAP_BASE + 0x1000
    cm_arg = HEAP_BASE + 0x2000
    g_heap_slot = HEAP_BASE + 0x3000
    g_disp_slot = HEAP_BASE + 0x3010
    disp_obj = HEAP_BASE + 0x3100
    disp_vt  = HEAP_BASE + 0x3200
    disp_v38 = STUB_BASE + 0x340
    disp_sz  = HEAP_BASE + 0x3300
    g_rtti1_guard = HEAP_BASE + 0x3400
    g_rtti1_obj   = HEAP_BASE + 0x3410
    g_rtti2_guard = HEAP_BASE + 0x3420
    g_rtti2_obj   = HEAP_BASE + 0x3430
    g_reg_slot    = HEAP_BASE + 0x3500
    reg_obj       = HEAP_BASE + 0x3600
    reg_arr       = HEAP_BASE + 0x3900
    arr388        = HEAP_BASE + 0x4000
    arr338        = HEAP_BASE + 0x4100
    arr348        = HEAP_BASE + 0x4200
    arr358        = HEAP_BASE + 0x4220
    arr368        = HEAP_BASE + 0x4240
    arr378        = HEAP_BASE + 0x4260
    rtti_vt       = HEAP_BASE + 0x4500
    rtti_fn0      = STUB_BASE + 0x380
    rtti_fn10     = STUB_BASE + 0x3c0

    for cold_guards in [True, False]:
        bump = [HEAP_BASE + 0x10000]
        def alloc_stub(ctx: StubCtx, addr: int):
            sz = ctx.get_x(0)
            p = bump[0]
            bump[0] = (p + sz + 0x100) & ~0xF
            ctx.log.append((addr, sz))
            ctx.set_x(0, p)

        def npad_ctor(ctx: StubCtx, addr: int):
            p = ctx.get_x(0)
            ctx.log.append((addr, p, ctx.get_x(1), ctx.get_x(2)))
            ctx.wr(p, u64(rtti_vt))
            ctx.wr(p + 0x15c, i32(0x10))

        def ctrl_ctor(ctx: StubCtx, addr: int):
            p = ctx.get_x(0)
            dev_p = ctx.get_x(3)
            ctx.log.append((addr, p, ctx.get_x(1), ctx.get_x(2), dev_p))
            ctx.wr(p, u64(rtti_vt))
            ctx.wr(p + 0xc20, u64(dev_p))

        # Need TWO separate bump counters? No, reset bump before C run by using deterministic stub!
        # Wait: run_both invokes UC first then C! We must reset bump on first call (0x02989270)!
        def get_heap_stub(ctx: StubCtx, addr: int):
            bump[0] = HEAP_BASE + 0x10000
            ctx.log.append((addr, ctx.get_x(0)))
            ctx.set_x(0, HEAP_BASE + 0x5000)

        stubs_6e20 = {
            0x02989270: get_heap_stub,
            0x029674b0: alloc_stub,
            0x029b8bd0: log_args(2),
            0x02968840: log_args(3),
            disp_v38: ret_const(disp_sz, 1),
            0x029b8dc0: log_args(5),
            0x02967c40: log_args(2),
            0x029b9830: npad_ctor,
            rtti_fn0: ret_const(1, 2),
            rtti_fn10: ret_const(1, 2),
            0x029ba9c0: log_args(3),
            0x02c75520: ctrl_ctor,
            0x029b92b0: log_args(2),
            0x02c75710: log_args(1),
            0x02c781c0: log_args(1),
            0x032102f0: log_args(1),
            0x0320f050: log_args(0),
        }
        stubs_6e20.update(make_guard_stubs(1))

        h.run_both(
            0x02c76e20,
            x_in={0: mgr, 1: cm_arg},
            mem_init={
                0x042d08a8: u64(g_heap_slot), g_heap_slot: u64(HEAP_BASE + 0x5100),
                0x042d06b8: u64(g_disp_slot), g_disp_slot: u64(disp_obj),
                disp_obj: u64(disp_vt), disp_vt + 0x38: u64(disp_v38),
                disp_sz: i32(1280) + i32(720),
                cm_arg + 0x184: i32(0x20),
                0x042d4f80: u64(g_rtti1_guard), g_rtti1_guard: u8(0 if cold_guards else 1),
                0x042d4f88: u64(g_rtti1_obj),
                0x0431d320: u64(g_rtti2_guard), g_rtti2_guard: u8(0 if cold_guards else 1),
                0x0431d328: u64(g_rtti2_obj),
                0x0431d318: u64(rtti_vt - 0x10),
                rtti_vt: u64(rtti_fn0), rtti_vt + 0x10: u64(rtti_fn10),
                mgr + 0x330: u32(9), mgr + 0x338: u64(arr338),
                mgr + 0x340: u32(1), mgr + 0x348: u64(arr348),
                mgr + 0x350: u32(1), mgr + 0x358: u64(arr358),
                mgr + 0x360: u32(1), mgr + 0x368: u64(arr368),
                mgr + 0x370: u32(1), mgr + 0x378: u64(arr378),
                mgr + 0x388: u64(arr388),
                0x04319810: u64(g_reg_slot), g_reg_slot: u64(reg_obj),
                reg_obj + 0x18c: u32(10), reg_obj + 0x190: u64(reg_arr),
            },
            check_ranges=[
                (cm_arg + 0x180, 4), (arr388, 72), (arr338, 72), (arr348, 8),
                (arr358, 8), (arr368, 8), (arr378, 8), (mgr + 0x380, 8),
                (reg_obj + 0x188, 4), (reg_arr, 80), (g_rtti1_obj, 8), (g_rtti2_obj, 8),
            ],
            stubs=stubs_6e20,
            label=f"02c76e20_cold{int(cold_guards)}",
        )

    # 36. 0x029a4eb0 (Camera::worldPosToCameraPosByMatrix — un-fused 0-ULP FP!)
    mtx = HEAP_BASE + 0x1000
    dst = HEAP_BASE + 0x1100
    src = HEAP_BASE + 0x1200
    for i in range(12):
        if i == 0:
            vals = [1.0, 0.0, 0.0, 10.5,  0.0, 1.0, 0.0, -20.25,  0.0, 0.0, 1.0, 3.125]
            pt = [1.5, -2.5, 4.75]
        elif i == 1:
            vals = [0.0] * 12
            pt = [-0.0, float("inf"), float("-inf")]
        else:
            vals = [rng.uniform(-100.0, 100.0) for _ in range(12)]
            pt = [rng.uniform(-500.0, 500.0) for _ in range(3)]
        h.run_both(
            0x029a4eb0,
            x_in={0: mtx, 1: dst, 2: src},
            mem_init={
                mtx + 8: b"".join(f32(v) for v in vals),
                src: b"".join(f32(v) for v in pt),
            },
            check_ranges=[(dst, 12)],
            label=f"029a4eb0_{i}",
        )

    # 37. 0x029a6d50 (Projection::projectByMatrix — dirty=0/1/2 + un-fused 0-ULP FP!)
    proj = HEAP_BASE + 0x1000
    proj_vt = HEAP_BASE + 0x1400
    fn58 = STUB_BASE + 0x480
    fn60 = STUB_BASE + 0x4c0
    for case_i, (d0, d1, w_scale) in enumerate([(0, 0, 1.0), (0, 1, 2.5), (1, 0, -0.75), (1, 1, 0.0)]):
        mat16 = [rng.uniform(-4.0, 4.0) for _ in range(16)]
        mat16[15] = w_scale
        if w_scale == 0.0:
            mat16[12] = mat16[13] = mat16[14] = 0.0
        pt = [rng.uniform(-10.0, 10.0) for _ in range(3)]
        h.run_both(
            0x029a6d50,
            x_in={0: proj, 1: dst, 2: src},
            mem_init={
                proj: u64(proj_vt), proj_vt + 0x58: u64(fn58), proj_vt + 0x60: u64(fn60),
                proj + 8: u8(d0) + u8(d1),
                proj + 0x0c: b"".join(f32(v) for v in mat16),
                proj + 0x8c: u32(3),
                src: b"".join(f32(v) for v in pt),
            },
            check_ranges=[(proj + 8, 2), (dst, 12)],
            stubs={fn58: log_args(2), fn60: log_args(4)},
            label=f"029a6d50_d{d0}{d1}_c{case_i}",
        )

    # 38. 0x029a9e20 (Viewport::project — un-fused 0-ULP FP!)
    vp = HEAP_BASE + 0x1000
    for i, (x0, y0, x1, y1, sx, sy) in enumerate([
        (0.0, 0.0, 1280.0, 720.0, 0.5, -0.25),
        (-10.5, 20.25, 1910.75, 1099.5, -0.33333334, 0.7777778),
        (0.0, 0.0, 0.0, 0.0, float("nan"), -0.0),
    ]):
        h.run_both(
            0x029a9e20,
            x_in={0: vp, 1: dst, 2: src},
            mem_init={
                vp + 8: f32(x0) + f32(y0) + f32(x1) + f32(y1),
                src: f32(sx) + f32(sy),
            },
            check_ranges=[(dst, 8)],
            label=f"029a9e20_{i}",
        )

    # 39-40. 0x02a25050 (Layer::getCamera) & 0x02a25090 (Layer::getProjection)
    lyr = HEAP_BASE + 0x1000
    ovr = HEAP_BASE + 0x2000
    for pc in [0x02a25050, 0x02a25090]:
        for flg, p1f8, cam, proj_p in [
            (0x00, ovr, 0x6405000, 0x6406000),
            (0x02, ovr, 0x6405000, 0x6406000),
            (0x03, ovr, 0x6405000, 0x6406000),
            (0x22, ovr, 0x6405000, 0x6406000),
            (0x03, 0,   0x6405000, 0x6406000),
            (0x00, 0,   0,         0),
        ]:
            h.run_both(
                pc,
                x_in={0: lyr},
                mem_init={
                    lyr + 0x78: u64(cam), lyr + 0x80: u64(proj_p),
                    lyr + 0x8a: u16(flg), lyr + 0x1f8: u64(p1f8),
                    ovr + 0x100: u64(0x6407777),
                    0x0431a0c0: u64(0x6408888), 0x0431a0c8: u64(0x6409999),
                },
                check_x0=True,
                label=f"{pc:08x}_f{flg:x}_p{int(bool(p1f8))}_c{int(bool(cam))}",
            )

    # 41. 0x02efe540 (worldToScreen — NaN/<=/>/RTTI1/RTTI2/null proj/cold guards!)
    w2s_out = HEAP_BASE + 0x1000
    w2s_in  = HEAP_BASE + 0x1020
    w2s_cam = HEAP_BASE + 0x1040
    w2s_prj = HEAP_BASE + 0x1080
    w2s_vp  = HEAP_BASE + 0x10c0
    w2s_vt  = HEAP_BASE + 0x1100
    w2s_rtti = STUB_BASE + 0x500
    w2s_v20  = STUB_BASE + 0x540
    g1_e540 = HEAP_BASE + 0x2000
    r1_e540 = HEAP_BASE + 0x2010
    g2_e540 = HEAP_BASE + 0x2020
    r2_e540 = HEAP_BASE + 0x2030

    for case_i, (has_prj, r1_ret, r2_ret, z_cam, near_v, cold_g) in enumerate([
        (1, 1, 0, -5.0, 1.0, True),
        (1, 1, 0, -1.0, 1.0, False),
        (1, 1, 0, -0.5, 1.0, False),
        (1, 0, 1, -2.0, 1.5, True),
        (1, 0, 0, -0.0, 0.0, False),
        (1, 0, 0,  0.5, 0.0, False),
        (0, 0, 0, -1.0, 0.0, False),
        (1, 1, 0, float("nan"), 1.0, False),
        (1, 1, 0, -1.0, float("nan"), False),
    ]):
        def stub_cam(ctx: StubCtx, addr: int, _z=z_cam):
            ctx.log.append((addr, ctx.get_x(0), ctx.get_x(2)))
            dst_p = ctx.get_x(1)
            ctx.wr(dst_p, f32(1.0) + f32(2.0) + f32(_z))

        def stub_rtti(ctx: StubCtx, addr: int, _r1=r1_ret, _r2=r2_ret):
            a1 = ctx.get_x(1)
            ctx.log.append((addr, ctx.get_x(0), a1))
            ctx.set_x(0, _r1 if a1 == r1_e540 else _r2)

        def stub_near(ctx: StubCtx, addr: int, _nv=near_v):
            ctx.log.append((addr, ctx.get_x(0)))
            ctx.set_s(0, _nv)

        stubs_e540 = {
            0x029a4eb0: stub_cam,
            0x029a6d50: log_args(1),
            0x029a9e20: log_args(2),
            w2s_rtti: stub_rtti,
            w2s_v20: stub_near,
        }
        stubs_e540.update(make_guard_stubs(1))

        h.run_both(
            0x02efe540,
            x_in={0: w2s_out, 1: w2s_in, 2: w2s_cam, 3: w2s_prj if has_prj else 0, 4: w2s_vp},
            mem_init={
                w2s_prj: u64(w2s_vt), w2s_vt: u64(w2s_rtti), w2s_vt + 0x20: u64(w2s_v20),
                0x042e8ad8: u64(g1_e540), g1_e540: u8(0 if cold_g else 1),
                0x042e8ae0: u64(r1_e540),
                0x043198a0: u64(g2_e540), g2_e540: u8(0 if cold_g else 1),
                0x043198a8: u64(r2_e540),
            },
            check_x0_w=True,
            stubs=stubs_e540,
            label=f"02efe540_c{case_i}",
        )

    # 42. 0x02efe6c0 (worldToScreenByLayer)
    for cam_in in [0, HEAP_BASE + 0x3333]:
        h.run_both(
            0x02efe6c0,
            x_in={0: w2s_out, 1: w2s_in, 2: lyr, 3: cam_in},
            stubs={
                0x02a25050: ret_const(0x6405555, 1),
                0x02a25090: ret_const(0x6406666, 1),
                0x02efe540: ret_const(1, 5),
            },
            check_x0_w=True,
            label=f"02efe6c0_cam{int(bool(cam_in))}",
        )

    # 43. 0x02b447c0 (DebugProfiler::commitTags, pure leaf)
    prof = HEAP_BASE + 0x1000
    a50 = HEAP_BASE + 0x1200
    a60 = HEAP_BASE + 0x1300
    t1 = HEAP_BASE + 0x1400
    t2 = HEAP_BASE + 0x1410
    t3 = HEAP_BASE + 0x1420  # empty string
    for case_i, (w90, b95, n68) in enumerate([(1, 1, 4), (0, 0, 4), (0, 1, 0), (0, 1, 5)]):
        h.run_both(
            0x02b447c0,
            x_in={0: prof},
            mem_init={
                prof + 0x48: u32(5), prof + 0x50: u64(a50),
                prof + 0x58: u32(5), prof + 0x60: u64(a60),
                prof + 0x68: u32(n68), prof + 0x6c: u32(99),
                prof + 0x90: u32(w90), prof + 0x95: u8(b95),
                a50: u64(t1) + u64(t2) + u64(t1) + u64(0) + u64(t3),
                t1: b"A\x00", t2: b"B\x00", t3: b"\x00",
            },
            check_ranges=[(prof + 0x68, 8), (prof + 0x95, 1), (a60, 40)],
            label=f"02b447c0_c{case_i}",
        )

    # 44. 0x02a08200 (DynamicBufferAllocator::commit)
    dba = HEAP_BASE + 0x1000
    dba_arr = HEAP_BASE + 0x2000
    g_dda = HEAP_BASE + 0x2400
    for cnt, cap in [(0, 4), (3, 4), (5, 2), (2, 0)]:
        h.run_both(
            0x02a08200,
            x_in={0: dba},
            mem_init={
                dba + 8: u32(0x11), dba + 0xb10: u32(cap), dba + 0xb18: u64(dba_arr), dba + 0xb20: u16(cnt),
                0x0430dda0: u64(g_dda), g_dda: u64(0x6409900),
            },
            check_ranges=[(dba + 8, 4), (dba + 0xb20, 2)],
            stubs={0x029ca8a0: log_args(1), 0x029c3a00: log_args(1)},
            label=f"02a08200_n{cnt}_c{cap}",
        )

    # 45. 0x02ad0410 (ModelMgr::commitRender)
    mm = HEAP_BASE + 0x1000
    arr10 = HEAP_BASE + 0x2000
    arr218 = HEAP_BASE + 0x2100
    arr228 = HEAP_BASE + 0x2200
    hit0 = HEAP_BASE + 0x2300
    hit1 = HEAP_BASE + 0x2340
    hit2 = HEAP_BASE + 0x2380
    obj1 = HEAP_BASE + 0x2400
    obj1_vt = HEAP_BASE + 0x2440
    obj1_v8 = STUB_BASE + 0x580
    g_9b70 = HEAP_BASE + 0x2500
    g_9b70_obj = HEAP_BASE + 0x2520
    item_a = HEAP_BASE + 0x2600
    item_b = HEAP_BASE + 0x2700
    item_c = HEAP_BASE + 0x2800

    for case_i, (n10, n220, has_l1, has_l2) in enumerate([
        (0, 0, False, False),
        (2, 3, True, True),
    ]):
        head1 = mm + 0x170
        head2 = mm + 0x188
        mem_ad = {
            mm + 0x10: u32(n10), mm + 0x18: u64(arr10),
            arr10: u64(0x640A100) + u64(0x640A200),
            mm + 0x210: u32(0), mm + 0x214: u32(4), mm + 0x218: u64(arr218),
            mm + 0x220: u32(n220), mm + 0x228: u64(arr228),
            arr228: u64(hit0) + u64(hit1) + u64(hit2),
            hit0: u32(0) + u32(5) + u64(0x640B000),
            hit1: u32(1) + u32(100) + u64(obj1),
            hit2: u32(1) + u32(3) + u64(obj1),
            obj1: u64(obj1_vt), obj1_vt + 8: u64(obj1_v8),
            0x04319b70: u64(g_9b70), g_9b70: u64(g_9b70_obj), g_9b70_obj + 0x0c: u32(9),
            mm + 0x180: u32(1 if has_l1 else 0), mm + 0x184: i32(0x10),
            mm + 0x198: u32(2 if has_l2 else 0), mm + 0x19c: i32(0x10),
        }
        if has_l1:
            mem_ad[head1 + 8] = u64(item_a + 0x10)
            mem_ad[item_a + 0x18] = u64(head1)
        else:
            mem_ad[head1 + 8] = u64(head1)
        if has_l2:
            mem_ad[head2 + 8] = u64(item_b + 0x10)
            mem_ad[item_b + 0x18] = u64(item_c + 0x10)
            mem_ad[item_c + 0x18] = u64(head2)
        else:
            mem_ad[head2 + 8] = u64(head2)

        h.run_both(
            0x02ad0410,
            x_in={0: mm, 1: 1},
            mem_init=mem_ad,
            check_ranges=[(mm + 0x170, 0x40), (mm + 0x210, 0x20), (arr218, 32)],
            stubs={
                0x02aeee40: log_args(3),
                0x029a25a0: log_args(1),
                0x029a25c0: log_args(1),
                0x02ab5f40: log_args(1),
                obj1_v8: log_args(1),
                0x02968180: ptr_array_erase_stub,
                0x02967c60: log_args(1),
                0x02967c40: log_args(2),
            },
            label=f"02ad0410_c{case_i}",
        )

    # 46. 0x02aeb550 (ModelResourceMgr::commit)
    mrm = HEAP_BASE + 0x1000
    g_8aa0 = HEAP_BASE + 0x2000
    for flg in [0x00, 0x80, 0x04, 0x02, 0x86, 0xFF]:
        h.run_both(
            0x02aeb550,
            x_in={0: mrm, 1: 0xDEAD00},
            mem_init={mrm + 8: u16(flg), 0x042e8aa0: u64(g_8aa0), g_8aa0: u64(0x6407700)},
            check_ranges=[(mrm + 8, 2)],
            stubs={
                0x02aeb610: log_args(1),
                0x02ad1030: log_args(1),
                0x02aebe20: log_args(3),
                0x02ad0f30: log_args(1),
            },
            label=f"02aeb550_f{flg:02x}",
        )

    # 47. 0x02ac1100 (ModelScene guard no-op)
    g_a798 = HEAP_BASE + 0x2000
    for g_val, acq_ret in [(1, 1), (0, 0), (0, 1)]:
        h.run_both(
            0x02ac1100,
            mem_init={0x0431a798: u64(g_a798), g_a798: u8(g_val)},
            check_ranges=[(g_a798, 4)],
            stubs=make_guard_stubs(acq_ret),
            label=f"02ac1100_g{g_val}_r{acq_ret}",
        )

    print(f"  [PASS] Section C: outside Monsters + Projection + 0x02b4c7c0 Callees (17 PCs, {h.passed - b0} cases, 0 ULP)")


# ============================================================================
# Section D — Priority 4: Step 16e Monster Chain 0x01b262a0..0x02ef2e40 (7 PCs)
# ============================================================================

def test_section_d(h: Harness):
    b0 = h.passed

    # 48. 0x01b262a0 (Step 16e orchestrator)
    s16 = HEAP_BASE + 0x1000
    tbl_fn = STUB_BASE + 0x600
    for w2408, idx in [(-0x2710, 0), (-0x270f, 1), (5, 2)]:
        h.run_both(
            0x01b262a0,
            x_in={0: s16},
            mem_init={
                s16: u64(0x6405000), s16 + 0x20: u64(0x6405020), s16 + 0x38: u64(0x6405038),
                s16 + 0x2408: i32(w2408), s16 + 0x2448: u32(idx), s16 + 0x244c: u16(0x5555),
                0x040ce868 + idx * 16: u64(tbl_fn) + u64(0x20),
            },
            check_ranges=[(s16 + 0x2408, 4), (s16 + 0x244c, 2)],
            stubs={
                0x02f06900: log_args(1),
                0x01b2a650: log_args(1),
                tbl_fn: log_args(1),
                0x01b2bd60: log_args(1),
                0x01b2b400: log_args(1),
            },
            label=f"01b262a0_{w2408}_{idx}",
        )

    # 49. 0x01b25900 (Step 16e state machine calc — all states 0..5 + 64-bit str x8 zeroing +0x2454!)
    ret_e7 = HEAP_BASE + 0x5000
    ret_c3 = HEAP_BASE + 0x5100
    cases_5900 = [
        # (st, t, lim, b2460, e7_flg, r21, r20f, r30f0, b8, r7880, r7af0, c340, cd70, a610, a620, a7ae0, e780, bac, b246d)
        (0, 1, 5, 0, 0x0002, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        (0, 5, 5, 0, 0x0000, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        (0, 5, 5, 1, 0x0000, 1, 0, 60, 0x6406000, 1, 0, 1, 1, 1, 0, 0, 0, 0, 0),
        (1, 2, 0, 0, 0x4000, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        (1, 3, 0, 0, 0x0000, 1, 1, 10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        (2, 99, 0, 0, 0x0000, 1, 0, 59, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        (3, -1, 0, 0, 0x0000, 0, 0, 0, 0x6406000, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0),
        (4, -2, 0, 0, 0x0000, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        (4, 0,  0, 0, 0x0000, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0),
        (5, 0,  0, 0, 0x0000, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0),
        (5, 0,  0, 0, 0x0000, 0, 0, 0, 0, 0, 0, 1, 1, 0, 1, 1, 0, 0, 0),
        (5, 0,  0, 0, 0x0000, 0, 0, 0, 0, 0, 0, 1, 1, 0, 1, 1, 0, 1, 0),
        (5, 0,  0, 0, 0x0000, 0, 0, 0, 0, 0, 0, 1, 1, 0, 1, 1, 1, 0, 0),
    ]
    for ci, tup in enumerate(cases_5900):
        (st, t, lim, b2460, e7_flg, r21, r20f, r30f0, b8, r7880, r7af0,
         c340, cd70, a610, a620, a7ae0, e780, bac, b246d) = tup

        def stub_7b10(ctx: StubCtx, addr: int):
            ctx.log.append((addr, ctx.get_x(0)))
            ctx.set_s(0, 0.75)

        h.run_both(
            0x01b25900,
            x_in={0: s16},
            mem_init={
                s16: u64(0x6405000), s16 + 0x18: u64(0x6405018),
                s16 + 0x20: u64(0x6405020), s16 + 0x28: u64(0x6405028),
                s16 + 0x38: u64(0x6405038), s16 + 0xac: u8(bac), s16 + 0xb8: u64(b8),
                s16 + 0x2450: u32(st), s16 + 0x2454: i32(t), s16 + 0x245c: i32(lim),
                s16 + 0x2460: u8(b2460), s16 + 0x246d: u8(b246d),
                ret_e7 + 8: u16(e7_flg), ret_c3 + 0x48: u64(0x6407777),
            },
            check_ranges=[(s16 + 0x2450, 0x14)],
            stubs={
                0x01e7a130: ret_const(ret_e7 if e7_flg else 0, 0),
                0x01b27b00: log_args(2),
                0x01b27900: ret_const(0x42, 1),
                0x01b2c3e0: ret_const(ret_c3 if (ci % 2 == 0) else 0, 1),
                0x01af2fd0: log_args(3),
                0x01b2b2c0: ret_const(r21, 1),
                0x01af2fc0: ret_const(r20f, 1),
                0x01af30f0: ret_const(r30f0, 1),
                0x01b29090: log_args(1),
                0x01b27880: ret_const(r7880, 1),
                0x01b27b10: stub_7b10,
                0x01b278f0: ret_const(0x888, 1),
                0x01b2c9d0: log_args(2, s_args=1),
                0x01b27af0: ret_const(r7af0, 1),
                0x01b2c340: ret_const(c340, 1),
                0x01b2cd70: ret_const(cd70, 1),
                0x01b2a610: ret_const(a610, 1),
                0x01b2a620: ret_const(a620, 1),
                0x01b27ae0: ret_const(a7ae0, 1),
                0x01b0e780: ret_const(e780, 1),
                0x01b2a630: log_args(1),
                0x02f067b0: log_args(2),
            },
            label=f"01b25900_c{ci}",
        )

    # 50. 0x01b2c9d0 (Step 16e audioSync)
    aud = HEAP_BASE + 0x1000
    a_x8 = HEAP_BASE + 0x1100
    a_sub = HEAP_BASE + 0x1500
    a_sub_vt = HEAP_BASE + 0x1600
    a_v220 = STUB_BASE + 0x640
    a_x20 = HEAP_BASE + 0x1a00
    a_x21 = HEAP_BASE + 0x1b00
    a_x21_vt = HEAP_BASE + 0x1c00
    a_x21_fn18 = STUB_BASE + 0x680
    a_x21_vt2 = HEAP_BASE + 0x2000
    a_x21_fn428 = STUB_BASE + 0x6c0

    for ci, (has_x8, mode, has_sub, has_x20, has_x21) in enumerate([
        (0, 0, 1, 1, 1),
        (1, 3, 1, 1, 1),
        (1, 0, 0, 1, 1),
        (1, 0, 1, 0, 1),
        (1, 1, 1, 1, 0),
        (1, 2, 1, 1, 1),
    ]):
        def fn18_log(ctx: StubCtx, addr: int):
            sp_obj = ctx.get_x(1)
            v0 = struct.unpack("<Q", ctx.rd(sp_obj, 8))[0]
            v1 = struct.unpack("<I", ctx.rd(sp_obj + 8, 4))[0]
            ctx.log.append((addr, ctx.get_x(0), v0, v1))

        h.run_both(
            0x01b2c9d0,
            x_in={0: aud, 1: 0x6409999},
            q_in={0: f32_bits(1.25)},
            mem_init={
                aud + 0x20: u64(a_x8 if has_x8 else 0),
                aud + 0x2c: u32(mode),
                a_x8 + 0x218 + min(mode, 2) * 8: u64(a_sub if has_sub else 0),
                a_sub: u64(a_sub_vt), a_sub_vt + 0x220: u64(a_v220),
                a_x20 + 0x48: u64(a_x21 if has_x21 else 0),
                a_x21: u64(a_x21_vt), a_x21 + 8: u64(0x640BEEF), a_x21 + 0x18: u64(a_x21_vt2),
                a_x21_vt + 0x18: u64(a_x21_fn18), a_x21_vt2 + 0x428: u64(a_x21_fn428),
            },
            stubs={
                a_v220: ret_const(a_x20 if has_x20 else 0, 1),
                a_x21_fn18: fn18_log,
                a_x21_fn428: log_args(2, s_args=1),
                0x010233a0: ret_const(0xA1, 1),
                0x01023350: ret_const(0xA2, 1),
                0x01023520: ret_const(0xA3, 1),
                0x01023530: ret_const(0xA4, 1),
                0x02685ec0: log_args(5),
            },
            label=f"01b2c9d0_c{ci}",
        )

    # 51. 0x02685ec0 (null-guarded tail -> 0x02dcb3d0)
    for ptr in [0, HEAP_BASE + 0x1000]:
        h.run_both(
            0x02685ec0,
            x_in={0: ptr, 1: 11, 2: 22},
            stubs={0x02dcb3d0: log_args(3)},
            label=f"02685ec0_{int(bool(ptr))}",
        )

    # 52. 0x02dcb3d0 (AudioParam::applyAndNotify)
    ap = HEAP_BASE + 0x1000
    ap_x22 = HEAP_BASE + 0x1200
    ap_vt1 = HEAP_BASE + 0x1300
    ap_vt2 = HEAP_BASE + 0x1400
    ap_fn18 = STUB_BASE + 0x700
    ap_fn5c0 = STUB_BASE + 0x740
    for has_h in [0, 1]:
        def ap18_log(ctx: StubCtx, addr: int):
            p = ctx.get_x(1)
            ctx.log.append((addr, ctx.get_x(0), struct.unpack("<Q", ctx.rd(p, 8))[0], struct.unpack("<I", ctx.rd(p + 8, 4))[0]))

        h.run_both(
            0x02dcb3d0,
            x_in={0: ap, 1: 0x1234, 2: 0x5678},
            mem_init={
                ap + 0x48: u64(ap_x22),
                ap_x22: u64(ap_vt1), ap_x22 + 8: u64(0x6409000 if has_h else 0), ap_x22 + 0x18: u64(ap_vt2),
                ap_vt1 + 0x18: u64(ap_fn18), ap_vt2 + 0x5c0: u64(ap_fn5c0),
            },
            check_x0_w=True,
            stubs={ap_fn18: ap18_log, ap_fn5c0: log_args(3), 0x02dcb290: log_args(1)},
            label=f"02dcb3d0_h{has_h}",
        )

    # 53. 0x02dcb290 (AudioParam::commitDirtyBits)
    ap_self_vt = HEAP_BASE + 0x1c00
    ap_v20 = STUB_BASE + 0x780
    ap_580 = STUB_BASE + 0x7c0
    ap_588 = STUB_BASE + 0x800
    ap_590 = STUB_BASE + 0x840
    for has_h, flg, p50 in [(0, 7, 0x6408000), (1, 0, 0), (1, 1, 0x6408000), (1, 2, 0), (1, 4, 0), (1, 7, 0x6408000)]:
        h.run_both(
            0x02dcb290,
            x_in={0: ap},
            mem_init={
                ap: u64(ap_self_vt), ap_self_vt + 0x20: u64(ap_v20),
                ap + 0x48: u64(ap_x22), ap + 0x50: u64(p50), ap + 0x58: u16(flg),
                ap_x22: u64(ap_vt1), ap_x22 + 8: u64(0x6409000 if has_h else 0), ap_x22 + 0x18: u64(ap_vt2),
                ap_vt1 + 0x18: u64(ap_fn18),
                ap_vt2 + 0x580: u64(ap_580), ap_vt2 + 0x588: u64(ap_588), ap_vt2 + 0x590: u64(ap_590),
            },
            stubs={
                ap_v20: log_args(1), ap_fn18: ap18_log,
                ap_580: log_args(1), ap_588: log_args(1), ap_590: log_args(1),
                0x02ef2e40: log_args(1),
            },
            label=f"02dcb290_h{has_h}_f{flg}_p{int(bool(p50))}",
        )

    # 54. 0x02ef2e40 (AudioParam::enqueueIfUnlinked — live-inlines 0x02ef3930!)
    enq = HEAP_BASE + 0x1000
    mgr_e = HEAP_BASE + 0x1200
    for p10, p18 in [(1, 0), (0, 1), (0, 0)]:
        h.run_both(
            0x02ef2e40,
            x_in={0: enq},
            mem_init={
                enq + 0x10: u64(p10), enq + 0x18: u64(p18), enq + 0x38: u64(mgr_e),
                mgr_e + 0x50: u32(7), mgr_e + 0x54: i32(0x10),
            },
            check_ranges=[(mgr_e + 0x50, 4)],
            stubs={0x02967c40: log_args(2)},
            label=f"02ef2e40_{p10}_{p18}",
        )

    print(f"  [PASS] Section D: Step 16e Monster Chain (7 PCs, {h.passed - b0} cases, 0 ULP)")


# ============================================================================
# Section E — Priority 5: Top MainScene::calc COLD Callees + List Leaves (38 PCs)
# ============================================================================

def test_section_e(h: Harness):
    b0 = h.passed

    # 55, 57, 79, 84, 87: All five 1-insn `ret` no-ops
    for pc in [0x0118d860, 0x01157260, 0x010e4d50, 0x010f69a0, 0x0147c1d0]:
        h.run_both(pc, x_in={0: HEAP_BASE + 0x1000, 1: 42}, label=f"{pc:08x}_ret")

    # 56. 0x01157120 (Step 11 cleanup helper)
    obj = HEAP_BASE + 0x1000
    x21 = HEAP_BASE + 0x1200
    p70 = HEAP_BASE + 0x1300
    p68 = HEAP_BASE + 0x1400
    p90 = HEAP_BASE + 0x1500
    vt_d = HEAP_BASE + 0x1600
    fn18 = STUB_BASE + 0x900
    fn20 = STUB_BASE + 0x940
    for ci, (has21, l8, l10, has70, has68, has90) in enumerate([
        (0, 0, 0, 0, 0, 0),
        (1, 0, 0, 1, 0, 0),
        (1, 1, 0, 1, 1, 1),
        (1, 0, 1, 0, 1, 1),
    ]):
        h.run_both(
            0x01157120,
            x_in={0: obj},
            mem_init={
                obj + 0x58: u32(5), obj + 0x5c: i32(8),
                obj + 0x68: u64(p68 if has68 else 0),
                obj + 0x70: u64(p70 if has70 else 0),
                obj + 0x78: u64(x21 if has21 else 0),
                obj + 0x90: u64(p90 if has90 else 0),
                x21 + 8: u64(l8), x21 + 0x10: u64(l10),
                p70: u64(vt_d), p68: u64(vt_d), p90: u64(vt_d),
                vt_d + 0x18: u64(fn18), vt_d + 0x20: u64(fn20),
            },
            check_ranges=[(obj + 0x58, 0x40)],
            stubs={
                0x029a2a80: log_args(1),
                0x02967c60: log_args(1),
                0x029a2a90: log_args(1),
                fn18: log_args(1),
                fn20: log_args(1),
            },
            label=f"01157120_c{ci}",
        )

    # 58. 0x01ee9640 (isNormalGameplayState)
    g_f90 = HEAP_BASE + 0x2000
    g_df0 = HEAP_BASE + 0x2010
    r_27b0 = HEAP_BASE + 0x2100
    for ci, (p0, r_cf0, v_27b0, flg_c, flg_f, r_db40, mgr, r_8b20) in enumerate([
        (0, 0, 0, 0, 0, 0, 0, 0),
        (0x6405000, 1, 1, 0, 0, 0, 0, 0),
        (0x6405000, 1, 2, 1, 0, 1, 0, 0),
        (0x6405000, 1, 2, 1, 1, 1, 0x6406000, 0),
        (0x6405000, 1, 2, 1, 1, 0, 0, 0),
        (0, 0, 0, 1, 1, 1, 0, 0),
        (0, 0, 0, 0, 0, 0, 0x6406000, 1),
    ]):
        def stub_fe8ab0(ctx: StubCtx, addr: int, _fc=flg_c, _ff=flg_f):
            v = struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0]
            ctx.log.append((addr, v))
            ctx.set_x(0, _fc if v == 0x0c else _ff)

        h.run_both(
            0x01ee9640,
            mem_init={
                0x042d1f90: u64(g_f90), g_f90: u64(p0),
                0x042d0df0: u64(g_df0), g_df0: u64(mgr),
                r_27b0 + 8: i32(v_27b0),
            },
            check_x0_w=True,
            stubs={
                0x029a3cf0: ret_const(r_cf0, 1),
                0x02f027b0: ret_const(r_27b0, 0),
                0x01fe8ab0: stub_fe8ab0,
                0x01f1db40: ret_const(r_db40, 0),
                0x01bc8b20: ret_const(r_8b20, 1),
            },
            label=f"01ee9640_c{ci}",
        )

    # 59-60. 0x01565070 & 0x0154f3b0 (FieldMgr::getLayerByIndex / FieldLayerTable::getLayer)
    flt = HEAP_BASE + 0x1000
    mem_flt = {flt + 0x198: u64(0x6409999)}
    for i in range(0x32):
        mem_flt[flt + 8 + i * 8] = u64(0x6410000 + i * 0x10)
    for idx in [0, 1, 25, 49, 50, 0xFFFFFFFF]:
        h.run_both(0x0154f3b0, x_in={0: flt, 1: idx}, mem_init=mem_flt, check_x0=True, label=f"0154f3b0_{idx:x}")
    h.run_both(
        0x01565070,
        x_in={0: flt - 0x28, 1: 0xDEAD000000000005},
        stubs={0x0154f3b0: ret_const(0x6412345, 2)},
        check_x0=True,
        label="01565070_thunk",
    )

    # 61. 0x010d1e00 (JobQueue/Task submit helper)
    jq = HEAP_BASE + 0x1000
    desc = HEAP_BASE + 0x1100
    for ci, (p28, p30, b0_f, r_b60) in enumerate([
        (0x6408888, 0, 0, 0),
        (0, 0x6407777, 1, 1),
        (0, 0, 1, 0),
        (0, 0, 0, 0),
    ]):
        def stub_04f0(ctx: StubCtx, addr: int):
            p = ctx.get_x(0)
            ctx.log.append((addr, ctx.get_x(1), ctx.rd(p, 16).hex()))

        def stub_jq_b70(ctx: StubCtx, addr: int):
            x21_p = ctx.get_x(1)
            ctx.log.append((addr, ctx.get_x(0), ctx.rd(x21_p, 0x50).hex()))

        def stub_jq_sub(ctx: StubCtx, addr: int, _ret=r_b60):
            arg1 = ctx.get_x(1)
            x21_p = struct.unpack("<Q", ctx.rd(arg1 + 8, 8))[0]
            ctx.log.append((addr, ctx.get_x(0),
                            struct.unpack("<Q", ctx.rd(arg1, 8))[0],
                            struct.unpack("<Q", ctx.rd(arg1 + 0x10, 8))[0],
                            ctx.rd(x21_p, 0x50).hex()))
            ctx.set_x(0, _ret)

        h.run_both(
            0x010d1e00,
            x_in={0: jq, 1: desc},
            mem_init={
                jq: u64(0x6405555), jq + 8: u64(0x6406666),
                desc: u8(b0_f) + u8(3),
                desc + 8: u64(0x1111), desc + 0x10: u64(0x2222), desc + 0x18: u64(0x3333),
                desc + 0x20: u64(0x4444), desc + 0x28: u64(p28), desc + 0x30: u64(p30),
            },
            check_x0_w=True,
            stubs={
                0x029904f0: stub_04f0,
                0x03200b70: stub_jq_b70,
                0x03201b60: stub_jq_sub,
                0x03201820: stub_jq_sub,
            },
            label=f"010d1e00_c{ci}",
        )

    # 62. 0x01550560 (FieldSub::calcArray)
    fsub = HEAP_BASE + 0x1000
    fsub_arr = HEAP_BASE + 0x1200
    for cnt in [0, 3]:
        h.run_both(
            0x01550560,
            x_in={0: fsub},
            mem_init={
                fsub + 8: u32(cnt), fsub + 0x10: u64(fsub_arr),
                fsub_arr + 0x2c: i32(0),
                fsub_arr + 0x30 + 0x2c: i32(2),
                fsub_arr + 0x60 + 0x2c: i32(-1),
            },
            stubs={0x0168be90: log_args(1)},
            label=f"01550560_n{cnt}",
        )

    # 63. 0x01529de0 (FieldSave::checkDirtyAndFlush)
    fs = HEAP_BASE + 0x1000
    fs_arr = HEAP_BASE + 0x1200
    for ci, (r_d4e0, flg, cnt, hit_idx) in enumerate([
        (0, 1, 2, 0),
        (1, 0, 2, 0),
        (1, 1, 0, 0),
        (1, 1, 3, 1),
        (1, 1, 2, 99),
    ]):
        def stub_9070(ctx: StubCtx, addr: int, _hi=hit_idx):
            p = ctx.get_x(0)
            ctx.log.append((addr, p))
            ctx.set_x(0, 0 if p == (0x6405000 + _hi * 0x10) else 1)

        h.run_both(
            0x01529de0,
            x_in={0: fs},
            mem_init={
                fs + 8: u8(flg), fs + 0x10: u32(cnt), fs + 0x18: u64(fs_arr),
                fs_arr: u64(0x6405000) + u64(0x6405010) + u64(0x6405020),
            },
            stubs={0x01fed4e0: ret_const(r_d4e0, 1), 0x01529070: stub_9070, 0x01528e60: log_args(1)},
            label=f"01529de0_c{ci}",
        )

    # 64. 0x0151e0a0 (FieldXLink::calcStep)
    def stub_26500d0(ctx: StubCtx, addr: int):
        sp_arg = ctx.get_x(1)
        ctx.log.append((addr, ctx.get_x(0), ctx.rd(sp_arg, 0x29).hex()))

    h.run_both(0x0151e0a0, x_in={0: obj}, stubs={0x026500d0: stub_26500d0}, label="0151e0a0_basic")

    # 65. 0x0154f1b0 (FieldLayerTable::clearFrameFlags, pure leaf)
    lyr0 = HEAP_BASE + 0x2000
    lyr5 = HEAP_BASE + 0x2400
    lyr_sp = HEAP_BASE + 0x2800
    h.run_both(
        0x0154f1b0,
        x_in={0: flt},
        mem_init={
            flt + 8: u64(lyr0), flt + 8 + 5 * 8: u64(lyr5), flt + 0x198: u64(lyr_sp),
            lyr0 + 0x184: u32(11), lyr5 + 0x184: u32(22), lyr_sp + 0x184: u32(33),
        },
        check_ranges=[(lyr0 + 0x184, 4), (lyr5 + 0x184, 4), (lyr_sp + 0x184, 4)],
        label="0154f1b0_basic",
    )

    # 66. 0x015301d0 (null-guarded tail -> 0x03200f30)
    for ptr in [0, 0x6407777]:
        h.run_both(
            0x015301d0,
            x_in={0: obj},
            mem_init={obj + 8: u64(ptr)},
            stubs={0x03200f30: log_args(1)},
            label=f"015301d0_{int(bool(ptr))}",
        )

    # 67. 0x015300a0 (FieldLayerCache::flushPending50)
    flc = HEAP_BASE + 0x1000
    g_ba8 = HEAP_BASE + 0x2000
    job0 = HEAP_BASE + 0x2100
    job1 = HEAP_BASE + 0x2200
    job2 = HEAP_BASE + 0x2300
    lyr_a = HEAP_BASE + 0x2400
    lyr_b = HEAP_BASE + 0x2500
    def stub_get_lyr(ctx: StubCtx, addr: int):
        idx = ctx.get_x(1)
        ctx.log.append((addr, ctx.get_x(0), idx))
        if idx == 0:
            ctx.set_x(0, lyr_a)
        elif idx == 2:
            ctx.set_x(0, lyr_b)
        else:
            ctx.set_x(0, 0)

    for b8_a in [1, 0]:
        h.run_both(
            0x015300a0,
            x_in={0: flc},
            mem_init={
                0x042d1ba8: u64(g_ba8), g_ba8: u64(0x6409900),
                flc + 0x7d8 + 0 * 4: u32(1), flc + 8 + 0 * 8: u64(job0),
                flc + 0x7d8 + 1 * 4: u32(1), flc + 8 + 1 * 8: u64(job1),
                flc + 0x7d8 + 2 * 4: u32(1), flc + 8 + 2 * 8: u64(job2),
                job0 + 0x40: u32(6), job2 + 0x40: u32(3),
                lyr_a + 8: u8(b8_a), lyr_b + 8: u8(1),
            },
            check_ranges=[(flc + 0x7d8, 0x32 * 4)],
            stubs={0x01565070: stub_get_lyr, 0x03200f50: log_args(1), 0x014db9d0: log_args(1)},
            label=f"015300a0_b{b8_a}",
        )

    # 68. 0x01542650 (inlines 0x01545d20, pure leaf)
    sub_p = HEAP_BASE + 0x2000
    for ptr in [0, sub_p]:
        h.run_both(
            0x01542650,
            x_in={0: obj},
            mem_init={obj + 0x138: u64(ptr), sub_p + 0x90: u64(0x123456789ABCDEF0)},
            check_ranges=[(sub_p + 0x90, 8)],
            label=f"01542650_{int(bool(ptr))}",
        )

    # 69. 0x01542660 (inlines 0x01545bb0)
    h.run_both(
        0x01542660,
        x_in={0: obj},
        mem_init={obj + 0x130: u32(77), obj + 0x140: u64(0xCAFEBABE)},
        check_ranges=[(obj + 0x128, 0x28)],
        stubs={0x015397b0: log_args(1), 0x0156c710: log_args(1), 0x0266a070: log_args(1)},
        label="01542660_basic",
    )

    # 70. 0x0154f1f0 (null-guarded tail -> 0x014db940)
    for ptr in [0, 0x6407777]:
        h.run_both(
            0x0154f1f0,
            x_in={0: obj},
            mem_init={obj + 0x198: u64(ptr)},
            stubs={0x014db940: log_args(1)},
            label=f"0154f1f0_{int(bool(ptr))}",
        )

    # 71. 0x0154f200 (FieldLayerTable::cleanupSpecialLayer)
    sp_lyr = HEAP_BASE + 0x2000
    sp_vt  = HEAP_BASE + 0x2100
    sp_v8  = STUB_BASE + 0x980
    r_f380 = HEAP_BASE + 0x2200
    r_f420 = HEAP_BASE + 0x2300
    for ci, (has_p, b8, h1, h2) in enumerate([
        (0, 0, 0, 0),
        (1, 1, 0, 0),
        (1, 0, 0x565b4aba, 0x565b4aba),
        (1, 0, 0x565b4aba, 0x11111111),
        (1, 0, 0x22222222, 0x565b4aba),
    ]):
        h.run_both(
            0x0154f200,
            x_in={0: flt},
            mem_init={
                flt + 0x198: u64(sp_lyr if has_p else 0),
                sp_lyr: u64(sp_vt), sp_lyr + 8: u8(b8), sp_vt + 8: u64(sp_v8),
                r_f380 + 0x38: u32(h1), r_f420 + 0x38: u32(h2),
            },
            check_ranges=[(flt + 0x198, 8)],
            stubs={
                0x01fef380: ret_const(r_f380, 0),
                0x01fef420: ret_const(r_f420, 0),
                0x014db490: log_args(1),
                sp_v8: log_args(1),
            },
            label=f"0154f200_c{ci}",
        )

    # 72. 0x0154f280 (FieldLayerTable::createMissingLayers)
    g_ba8_obj = HEAP_BASE + 0x2080
    g_id_tbl  = HEAP_BASE + 0x2400
    mem_280 = {
        0x042d1ba8: u64(g_ba8), g_ba8: u64(g_ba8_obj), g_ba8_obj + 0x18: u64(0x6409999),
        0x042e40c8: u64(g_id_tbl),
    }
    # Pre-populate almost all 50 slots except i=1, 2, 3
    for i in range(1, 0x32):
        mem_280[g_id_tbl + 8 + i * 4] = u32(100 + i)
        if i not in (1, 2, 3):
            mem_280[flt + 8 + i * 8] = u64(0x6410000 + i)

    def stub_27d0(ctx: StubCtx, addr: int):
        out_p = ctx.get_x(0)
        id_v = struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]
        ctx.log.append((addr, id_v))
        ctx.wr(out_p + 8, u64(0x6420000 + id_v if id_v != 102 else 0))

    def stub_2d20(ctx: StubCtx, addr: int):
        p = struct.unpack("<Q", ctx.rd(ctx.get_x(0) + 8, 8))[0]
        ctx.log.append((addr, p))
        ctx.set_x(0, 2 if (p & 1) else 9)  # tests k<7 AND k>=7 clamp!

    h.run_both(
        0x0154f280,
        x_in={0: flt},
        mem_init=mem_280,
        check_ranges=[(flt + 8, 0x32 * 8)],
        stubs={
            0x014e27d0: stub_27d0,
            0x014e2d20: stub_2d20,
            0x0151e8b0: ret_const(0x6433333, 2),
            0x014e2b30: log_args(0),
        },
        label="0154f280_mixed",
    )

    # 73. 0x015505b0 (FieldSub::notifyWorldMgr)
    wmgr_s = HEAP_BASE + 0x2000
    wmgr_o = HEAP_BASE + 0x2100
    for cnt, tgt in [(0, 0x6408888), (3, 0), (3, 0x6408888)]:
        h.run_both(
            0x015505b0,
            x_in={0: fsub},
            mem_init={
                0x042d0780: u64(wmgr_s), wmgr_s: u64(wmgr_o), wmgr_o + 0x100: u64(tgt),
                fsub + 8: u32(cnt), fsub + 0x10: u64(fsub_arr),
                fsub_arr + 0x10: u8(0),
                fsub_arr + 0x30 + 0x10: u8(2),
                fsub_arr + 0x60 + 0x10: u8(3),
            },
            stubs={0x01690170: log_args(2)},
            label=f"015505b0_n{cnt}_t{int(bool(tgt))}",
        )

    # 74. 0x01529e50 (FieldSave::commitActiveSlot — inlines 0x01529ea0!)
    sv_obj = HEAP_BASE + 0x4000
    slot_e = HEAP_BASE + 0x4100
    hdl1   = HEAP_BASE + 0x4200
    hdl2   = HEAP_BASE + 0x4300
    buf1   = HEAP_BASE + 0x10000
    buf2   = HEAP_BASE + 0x100000
    for ci, (r_d4e0, flg, cap, slot, has_sv) in enumerate([
        (0, 1, 2, 0, 1),
        (1, 0, 2, 0, 1),
        (1, 1, 1, 1, 1),
        (1, 1, 2, 1, 0),
        (1, 1, 2, 1, 1),
    ]):
        def stub_9350(ctx: StubCtx, addr: int):
            dst_s = ctx.get_x(0)
            src_s = ctx.get_x(1)
            ctx.log.append((addr, src_s, ctx.get_x(2)))
            ctx.wr(dst_s + 8, u64(hdl1 if src_s == sv_obj + 0x1575e8 else hdl2))

        h.run_both(
            0x01529e50,
            x_in={0: fs},
            mem_init={
                fs + 8: u8(flg), fs + 0x10: u32(cap), fs + 0x18: u64(fs_arr), fs + 0x20: u32(slot),
                fs_arr + 8: u64(slot_e),
                slot_e + 0x0c: u16(0xBEEF), slot_e + 0x0e: u16(0x44),
                hdl1 + 8: u64(buf1), hdl1 + 0x10: u64(0x100),
                hdl2 + 8: u64(buf2), hdl2 + 0x10: u64(0x200),
            },
            check_ranges=[(buf1 + 0x100 + 0x0cfa2a, 4)],
            stubs={
                0x01fed4e0: ret_const(r_d4e0, 1),
                0x01eecf20: ret_const(sv_obj if has_sv else 0, 0),
                0x01ee9350: stub_9350,
                0x01ee9490: log_args(0),
                0x01ee94f0: log_args(2),
                0x01ee93d0: log_args(0),
                0x01f8f2a0: log_args(3),
            },
            label=f"01529e50_c{ci}",
        )

    # 75. 0x01529fc0 (FieldSave::clearPendingList)
    for ci, (r_d4e0, flg, arr_p, cnt) in enumerate([
        (0, 3, 0, 0),
        (1, 3, fs_arr, 2),
        (1, 2, fs_arr, 0),
    ]):
        h.run_both(
            0x01529fc0,
            x_in={0: fs},
            mem_init={
                fs + 8: u32(flg), fs + 0x10: u32(cnt), fs + 0x18: u64(arr_p),
                fs_arr: u64(0x6405000) + u64(0x6405010),
            },
            check_ranges=[(fs + 8, 0x18)],
            stubs={0x01fed4e0: ret_const(r_d4e0, 1), 0x01528dd0: log_args(1), 0x02967a20: log_args(1)},
            label=f"01529fc0_c{ci}",
        )

    # 76. 0x0152aac0 (FieldSave::resetHeader, pure leaf)
    h.run_both(
        0x0152aac0,
        x_in={0: obj},
        mem_init={obj: b"\xAA" * 0x20},
        check_ranges=[(obj, 0x20)],
        label="0152aac0_basic",
    )

    # 77. 0x02c6fad0 (TaskList16::removeEntry)
    tl = HEAP_BASE + 0x1000
    t_a = HEAP_BASE + 0x2000
    t_b = HEAP_BASE + 0x2100
    for target in [t_b, HEAP_BASE + 0x9999]:
        mem_tl = {}
        for b in range(16):
            hd = tl + 0x108 + b * 0x18
            mem_tl[hd + 8] = u64(hd)
            mem_tl[hd + 0x10] = u32(0)
            mem_tl[hd + 0x14] = i32(0x10)
        hd7 = tl + 0x108 + 7 * 0x18
        mem_tl[hd7 + 8] = u64(t_a + 0x10)
        mem_tl[hd7 + 0x10] = u32(2)
        mem_tl[t_a + 0x18] = u64(t_b + 0x10)
        mem_tl[t_b + 0x18] = u64(hd7)
        h.run_both(
            0x02c6fad0,
            x_in={0: tl, 1: target},
            mem_init=mem_tl,
            check_ranges=[(hd7 + 0x10, 4)],
            stubs={0x02967c60: log_args(1)},
            label=f"02c6fad0_{int(target == t_b)}",
        )

    # 78. 0x01ca3500 (NpcTalkMgr::updateActivePlayers — timers, FP NaN/hi/lo/mid, pool alloc, visitor!)
    ntm = HEAP_BASE + 0x1000
    s20 = ntm + 0x15638
    s20_arr = HEAP_BASE + 0x18000
    e0 = HEAP_BASE + 0x18100
    e1 = HEAP_BASE + 0x18120
    free_n = HEAP_BASE + 0x18140
    vis_arr = HEAP_BASE + 0x18200
    for ci, (speeds, is_act_ret, n_vis) in enumerate([
        ([], 0, 0),
        ([0.0, 10.0, -10.0, float("nan")], 0, 1),
        ([0.0], 1, 3),
    ]):
        it_idx = [0]
        def stub_69c0(ctx: StubCtx, addr: int):
            it_idx[0] = 0
            ctx.log.append((addr,))
        def stub_69e0(ctx: StubCtx, addr: int):
            ctx.log.append((addr,))
        def stub_6950(ctx: StubCtx, addr: int, _n=len(speeds)):
            ctx.log.append((addr, it_idx[0] < _n))
            ctx.set_x(0, 1 if it_idx[0] < _n else 0)
        def stub_6720(ctx: StubCtx, addr: int, _sp=speeds):
            v = _sp[it_idx[0]]
            ctx.log.append((addr, f32_bits(v)))
            ctx.set_s(0, v)
        def stub_66f0(ctx: StubCtx, addr: int):
            pid = 100 if it_idx[0] == 1 else 200 + it_idx[0]
            ctx.log.append((addr, pid))
            ctx.set_x(0, pid)
        def stub_6810(ctx: StubCtx, addr: int):
            it_idx[0] += 1
            ctx.log.append((addr, it_idx[0]))

        def stub_vis(ctx: StubCtx, addr: int):
            vp = ctx.get_x(0)
            ctx.log.append((addr, ctx.rd(vp, 16).hex(), ctx.get_x(1)))

        vis_fn = h.rd_clean64(0x040dc5a0)
        h.run_both(
            0x01ca3500,
            x_in={0: ntm},
            mem_init={
                s20: u32(2) + u32(8) + u64(s20_arr) + u64(free_n),
                s20_arr: u64(e0) + u64(e1),
                e0: u32(100) + i32(1),   # ticks to 0 (stays)
                e1: u32(101) + i32(0),   # ticks to -1 (erased & pushed to free list)
                free_n: u64(0),
                ntm + 0xb70: u32(n_vis), ntm + 0xb78: u64(vis_arr),
                vis_arr: u64(0x640A100) + u64(0x640A200) + u64(0x640A300),
            },
            check_ranges=[(s20, 0x18), (s20_arr, 32), (e0, 8), (e1, 8), (free_n, 8)],
            stubs={
                0x02968180: ptr_array_erase_stub,
                0x01e669c0: stub_69c0,
                0x01e669e0: stub_69e0,
                0x01e66950: stub_6950,
                0x01e66720: stub_6720,
                0x01e788d0: ret_const(is_act_ret, 0),
                0x01e666f0: stub_66f0,
                0x01e66810: stub_6810,
                0x01cb2590: stub_vis,
                vis_fn: stub_vis,
            },
            label=f"01ca3500_c{ci}",
        )

    # 80. 0x01d26b70 (Step 16d villager thought-bubble selector & decay)
    vmgr = HEAP_BASE + 0x1000
    g_3e50 = HEAP_BASE + 0x40000
    g_7b20 = HEAP_BASE + 0x40010
    g_3e18 = HEAP_BASE + 0x40020
    g_2630 = HEAP_BASE + 0x40030
    g_2638 = HEAP_BASE + 0x40040
    sv_f0  = HEAP_BASE + 0x41000
    sv_hdl = HEAP_BASE + 0x41100
    sv_buf = HEAP_BASE + 0x100000
    act_p  = HEAP_BASE + 0x42000
    act_vt = HEAP_BASE + 0x42100
    act_v20 = STUB_BASE + 0x9c0

    # Path A: early exit & active sel (< 10) keep vs reset + post-loop decay
    for ci, (fe8, bc7, sel, keep_r, b4c8, flag_idx) in enumerate([
        (0, 0, 0, 1, 0x20, 0),
        (1, 1, 0, 1, 0x20, 0),
        (1, 0, 2, 1, 0x20, 0),
        (1, 0, 2, 0, 0x20, 5),
        (1, 0, 2, 1, 0x10, -1),
    ]):
        mem_6b70 = {
            0x042d0df0: u64(g_df0), g_df0: u64(0x6405500),
            0x042d3e50: u64(g_3e50), g_3e50: u64(0x6405600),
            0x042d7b20: u64(g_7b20), g_7b20: u16(7),
            vmgr + 0x2c620: i32(sel),
            vmgr + 2 * 0x9f8 + 0x9ed: u8(1), vmgr + 2 * 0x9f8 + 0x4c8: u8(b4c8),
            vmgr + 3 * 0x9f8 + 0x9ed: u8(1), vmgr + 3 * 0x9f8 + 0x4e1: u8(1),
            vmgr + 3 * 0x9f8 + 0x748 + 5: u8(1), vmgr + 3 * 0x9f8 + 0x4cc: u32(99),
        }
        h.run_both(
            0x01d26b70,
            x_in={0: vmgr},
            mem_init=mem_6b70,
            check_ranges=[(vmgr + 0x2c620, 4), (vmgr + 3 * 0x9f8 + 0x4c8, 0x20)],
            stubs={
                0x01fe8ab0: ret_const(fe8, 0),
                0x01bc7ee0: ret_const(bc7, 1),
                0x01cc1ea0: ret_const(0x6409000, 3),
                0x01cc18c0: ret_const(keep_r, 2),
                0x01d1c3e0: ret_const(flag_idx & 0xFFFFFFFF, 0),
            },
            label=f"01d26b70_sel_c{ci}",
        )

    # Path B: sel == -1 (full 10-villager scan, save lookup, cold guard, RTTI, score<=0x27 & >0x27,
    #         check_7070 fallthrough into 0x01f4a810 & 0x01d268b0, reservoir RNG, 1i-ret 0x0103fcc0!)
    for ci, (score, r_86c0, flag_mode, cold_g) in enumerate([
        (0x10, 0, "all3", True),
        (0x30, 1, "all3", False),
        (0x10, 1, "neg1", False),
        (0x30, 1, "only_bed2", False),
    ]):
        def stub_fa40(ctx: StubCtx, addr: int):
            dst_s = ctx.get_x(0)
            ctx.log.append((addr, struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0], ctx.get_x(2)))
            ctx.wr(dst_s, u64(act_p) + u8(1) + u8(1))

        def stub_9350_v(ctx: StubCtx, addr: int):
            dst_s = ctx.get_x(0)
            ctx.log.append((addr, ctx.get_x(1), ctx.get_x(2)))
            ctx.wr(dst_s + 8, u64(sv_hdl))

        def stub_c3e0(ctx: StubCtx, addr: int, _fm=flag_mode):
            ss_vt, s_va = struct.unpack("<QQ", ctx.rd(ctx.get_x(1), 16))
            ctx.log.append((addr, ss_vt, s_va))
            if _fm == "neg1":
                ctx.set_x(0, 0xFFFFFFFF)
            elif _fm == "only_bed2":
                ctx.set_x(0, 3 if s_va == 0x0397bed2 else 4)
            else:
                ctx.set_x(0, 3)

        def stub_d430(ctx: StubCtx, addr: int):
            ctx.log.append((addr, struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0], ctx.get_x(1)))
            ctx.wr(ctx.get_x(0), u32(0xFFFFFFFF))

        def stub_c9d350(ctx: StubCtx, addr: int):
            lam = ctx.get_x(1)
            vt_l, vptr_l, fn_l, z_l = struct.unpack("<QQQQ", ctx.rd(lam, 32))
            v_val = struct.unpack("<I", ctx.rd(vptr_l, 4))[0]
            ctx.log.append((addr, ctx.get_x(0), vt_l, v_val, fn_l, z_l))
            ctx.set_x(0, 77)

        def stub_86c0(ctx: StubCtx, addr: int, _r=r_86c0):
            ss_vt, s_va = struct.unpack("<QQ", ctx.rd(ctx.get_x(1), 16))
            ctx.log.append((addr, ctx.get_x(0), ss_vt, s_va))
            ctx.set_x(0, _r)

        def stub_a810(ctx: StubCtx, addr: int):
            ss_vt, s_va = struct.unpack("<QQ", ctx.rd(ctx.get_x(1), 16))
            ctx.log.append((addr, ss_vt, s_va))
            ctx.set_x(0, 5)  # matches v+1 when v==4, triggering 0x01d268b0!

        mem_b = {
            0x042d0df0: u64(g_df0), g_df0: u64(0x6405500),
            0x042d3e18: u64(g_3e18), g_3e18: u64(0x6405700),
            0x042d2630: u64(g_2630), g_2630: u8(0 if cold_g else 1),
            0x042d2638: u64(g_2638),
            0x0458a8d4: u32(9),
            vmgr + 0x2c620: i32(-1),
            sv_hdl + 8: u64(sv_buf), sv_hdl + 0x10: u64(0),
            sv_buf + 0x1d6d3d: u8(1), sv_buf + 0x1d6d42: u8(2),
            act_p: u64(act_vt), act_p + 0x5f0: u32(0), act_vt + 0x20: u64(act_v20),
        }
        for v in (1, 2, 4):
            base_v = vmgr + v * 0x9f8
            mem_b[base_v + 0x9ed] = u8(1)
            mem_b[base_v + 0x4e1] = u8(1)
            mem_b[base_v + 0x4e8] = u32(0)
            mem_b[base_v + 0x748 + 3] = u8(1)
            mem_b[base_v + 0x748 + 4] = u8(0)
        stubs_b = {
            0x01fe8ab0: ret_const(1, 0),
            0x01bc7ee0: ret_const(0, 1),
            0x01e712f0: log_args(0),
            0x029a9fe0: log_args(0),
            0x01ef0f00: ret_const(sv_f0, 0),
            0x01ee9350: stub_9350_v,
            0x01ee93d0: log_args(0),
            0x01ef2620: ret_const(sv_f0, 1),
            0x01c9d350: stub_c9d350,
            0x0103fa40: stub_fa40,
            act_v20: ret_const(1, 2),
            0x01f486c0: stub_86c0,
            0x01d34c20: ret_const(score, 1),
            0x01d1c3e0: stub_c3e0,
            0x01f4a810: stub_a810,
            0x01d268b0: ret_const(0, 1),
            0x01d3d430: stub_d430,
            0x029aa0e0: ret_const(0, 0),
        }
        stubs_b.update(make_guard_stubs(1))
        h.run_both(
            0x01d26b70,
            x_in={0: vmgr},
            mem_init=mem_b,
            check_ranges=[(vmgr + 0x2c620, 4), (vmgr + 1 * 0x9f8 + 0x4c8, 0x20), (vmgr + 2 * 0x9f8 + 0x4c8, 0x20)],
            stubs=stubs_b,
            label=f"01d26b70_scan_c{ci}",
        )

    # 81. 0x01d23660 (Step 16d villager tick loop)
    for ci, (w1, w2, w3, r_9640, r_6320, mgr_v) in enumerate([
        (0, 0, 0, 0, 0, 0x6405000),
        (0, 0, 0, 1, 1, 0x6405000),
        (1, 1, 0, 1, 0, 0x6405000),
        (1, 1, 1, 0, 1, 0),
    ]):
        mem_3660 = {0x042d0df0: u64(g_df0), g_df0: u64(mgr_v)}
        for v in (0, 3, 9):
            mem_3660[vmgr + 0x9ed + v * 0x9f8] = u8(1)
        h.run_both(
            0x01d23660,
            x_in={0: vmgr, 1: w1, 2: w2, 3: w3},
            mem_init=mem_3660,
            stubs={
                0x01ee9640: ret_const(r_9640, 0),
                0x01d46320: ret_const(r_6320, 0),
                0x01bc7ee0: log_args(1),
                0x01d1fd00: log_args(4),
                0x01d23820: log_args(3),
            },
            label=f"01d23660_c{ci}",
        )

    # 82. 0x01bdb290 (Step 16d event/npc scheduler check)
    ev = HEAP_BASE + 0x1000
    for ci, (r_8740, bad_flg, r_9640, cnt, r_82d0, st20c, r_2ab0) in enumerate([
        (0, -1, 1, 30, 0, 0, 0),
        (1, 0x15, 1, 30, 0, 0, 0),
        (1, -1, 0, 30, 0, 0, 0),
        (1, -1, 1, 5, 0, 0, 0),
        (1, 0x0e, 1, 30, 0, 0, 0),
        (1, -1, 1, 30, 0, 0, 0),
        (1, -1, 1, 30, 1, 1, 1),
        (1, -1, 1, 30, 1, 2, 0),
        (1, -1, 1, 30, 2, 0, 0),
    ]):
        def stub_ev_flg(ctx: StubCtx, addr: int, _bf=bad_flg):
            v = struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0]
            ctx.log.append((addr, v))
            ctx.set_x(0, 1 if v == _bf else 0)

        def stub_2ec0(ctx: StubCtx, addr: int):
            ctx.log.append((addr, ctx.get_x(0), struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]))

        h.run_both(
            0x01bdb290,
            x_in={0: ev},
            mem_init={
                0x042d0df0: u64(g_df0), g_df0: u64(0x6405500),
                ev + 0x368: i32(cnt), ev + 0x20c: u32(st20c),
            },
            check_ranges=[(ev + 0x368, 4)],
            stubs={
                0x01bc8740: ret_const(r_8740, 1),
                0x01fe8ab0: stub_ev_flg,
                0x01ee9640: ret_const(r_9640, 0),
                0x01bc82d0: ret_const(r_82d0, 1),
                0x01be2ab0: ret_const(r_2ab0, 1),
                0x01be2ec0: stub_2ec0,
                0x01be3450: log_args(1),
                0x01be09d0: log_args(2),
                0x01bdb3e0: log_args(1),
            },
            label=f"01bdb290_c{ci}",
        )

    # 83. 0x01cc2ae0 (Step 16d dirty bitset flush — fast 0 check + active bits in words 0, 1, 2!)
    db = HEAP_BASE + 0x1000
    h.run_both(0x01cc2ae0, x_in={0: db}, check_ranges=[(db + 0x138c, 12)], label="01cc2ae0_empty")
    mem_db = {
        db + 0x138c: u32((1 << 0) | (1 << 1) | (1 << 2)),
        db + 0x1390: u32(1 << 5),     # i = 37
        db + 0x1394: u32(1 << 16),    # i = 80
        # i=0: flag7 != 0x20 -> skipped
        db + 0 * 0x14 + 7: u8(0x10),
        # i=1: flag7 == 0x20, b684 != 0 -> skipped
        db + 1 * 0x14 + 7: u8(0x20), db + 1 * 0x28 + 0x684: u8(1),
        # i=2: active, memcmp != 0 -> copies!
        db + 2 * 0x14: b"\x11\x22\x33\x44\x55\x66\x77\x20" + b"\x99" * 12,
        db + 2 * 0x28 + 0x688: u64(0x6409002),
        # i=37: active, memcmp == 0 -> no copy!
        db + 37 * 0x14: b"\xAA\xBB\xCC\xDD\xEE\xFF\x00\x20" + b"\x55" * 12,
        db + 37 * 0x28 + 0x670: b"\xAA\xBB\xCC\xDD\xEE\xFF\x00\x20" + b"\x55" * 12,
        db + 37 * 0x28 + 0x688: u64(0x6409037),
        # i=80: active, memcmp != 0 -> copies!
        db + 80 * 0x14: b"\x01\x02\x03\x04\x05\x06\x07\x20" + b"\x77" * 12,
        db + 80 * 0x28 + 0x688: u64(0x6409080),
    }
    def stub_09a0(ctx: StubCtx, addr: int):
        s2 = struct.unpack("<QQ", ctx.rd(ctx.get_x(2), 16))
        s3 = struct.unpack("<QQ", ctx.rd(ctx.get_x(3), 16))
        ctx.log.append((addr, ctx.get_x(1), s2, s3, ctx.get_x(4)))

    h.run_both(
        0x01cc2ae0,
        x_in={0: db},
        mem_init=mem_db,
        check_ranges=[(db + 0x138c, 12), (db + 2 * 0x28 + 0x670, 0x14), (db + 80 * 0x28 + 0x670, 0x14)],
        stubs={0x032009a0: stub_09a0, 0x032009b0: log_args(0)},
        label="01cc2ae0_active",
    )

    # 85. 0x011f3d40 (Step 14 sort + prune — tests cocktail sort stability w/ duplicates + 64-bit str 0x11!)
    sp14 = HEAP_BASE + 0x1000
    s_arr = HEAP_BASE + 0x2000
    elems = [HEAP_BASE + 0x2200 + i * 0x40 for i in range(6)]
    # Keys with duplicates & out-of-order: [5, 3, 5, 1, 3, 2], states: keep st==8 and (st==2 && key==3)
    keys   = [5, 3, 5, 1, 3, 2]
    states = [8, 2, 4, 8, 9, 2]
    for ci, (st_96f0, b780, g_af4) in enumerate([
        (1, 0x00, 0),
        (3, 0x20, 5),
        (0, 0x20, 20),
    ]):
        mem_14 = {
            sp14 + 0x410: u32(6), sp14 + 0x418: u64(s_arr),
            sp14 + 0x780: u8(b780),
            0x04397af4: u8(g_af4),
        }
        for i in range(6):
            mem_14[s_arr + i * 8] = u64(elems[i])
            mem_14[elems[i] + 0x10] = u32(states[i]) + u32(0xDEADBEEF)
            mem_14[elems[i] + 0x18] = u8(keys[i])
        h.run_both(
            0x011f3d40,
            x_in={0: sp14},
            mem_init=mem_14,
            check_ranges=[(sp14 + 0x410, 4), (sp14 + 0x780, 1), (s_arr, 48), (0x04397af4, 1)]
                         + [(elems[i] + 0x10, 0x10) for i in range(6)],
            stubs={
                0x011f96f0: ret_const(st_96f0, 0),
                0x011f2640: ret_const(1, 1),
                0x011f9730: log_args(0),
                0x011f2df0: ret_const(1, 1),
                0x011f9710: log_args(0),
                0x011f2f30: log_args(1),
                0x011f31b0: log_args(1),
                0x01e712f0: log_args(0),
                0x01e887f0: ret_const(1, 2),
                0x01e88990: ret_const(1, 2),
                0x011f1060: ret_const(1, 4),
                0x011f3870: log_args(1),
                0x011f3b90: log_args(1),
                0x02968180: ptr_array_erase_stub,
                0x011f96c0: log_args(0),
            },
            label=f"011f3d40_c{ci}",
        )

    # 86. 0x015726b0 (Step 15 2D array tick)
    g2d = HEAP_BASE + 0x1000
    rows = HEAP_BASE + 0x1200
    for outer in [0, 3]:
        h.run_both(
            0x015726b0,
            x_in={0: g2d},
            mem_init={
                g2d + 8: u32(outer), g2d + 0x10: u64(rows),
                rows + 0x00: u32(2) + u32(0) + u64(0x6405000),
                rows + 0x10: u32(0) + u32(0) + u64(0x6406000),
                rows + 0x20: u32(1) + u32(0) + u64(0x6407000),
            },
            stubs={0x01573350: log_args(1)},
            label=f"015726b0_n{outer}",
        )

    # 88. 0x02089140 (1i tail -> live 0x020d8590 -> add #0xb0 -> live 16i 0x01544640 -> 0x02f068d0/0x02f06900)
    for w8_val in [0xFFFFFFFF, 0, 3, 0x80000000]:
        h.run_both(
            0x02089140,
            x_in={0: obj, 1: 0x55},
            mem_init={obj + 0xb0 + 0x50: u32(w8_val)},
            check_ranges=[(obj + 0xb0 + 0x50, 4)],
            stubs={0x02f068d0: log_args(2), 0x02f06900: log_args(1)},
            label=f"02089140_inlined_1544640_w8_{w8_val:x}",
        )

    # 89. 0x02082c90 (Step 17 tail-callee)
    for r_fe8 in [0, 1]:
        h.run_both(
            0x02082c90,
            x_in={0: obj},
            stubs={0x01fe8ab0: ret_const(r_fe8, 0), 0x02080ee0: log_args(1)},
            label=f"02082c90_r{r_fe8}",
        )

    # 90. 0x02082cd0 (Step 17 sibling calc)
    for cnt in [0, 3]:
        h.run_both(
            0x02082cd0,
            x_in={0: obj},
            mem_init={obj + 0x3b8: u32(cnt), obj + 0x3c0: u64(HEAP_BASE + 0x3000)},
            stubs={
                0x02082230: log_args(1),
                0x02080e80: log_args(1),
                0x02081c90: log_args(1),
                0x02081e10: log_args(1),
            },
            label=f"02082cd0_n{cnt}",
        )

    # 91-92. 0x02967c40 (sead::ListNode::insertBack) & 0x02967c60 (sead::ListNode::erase)
    n0 = HEAP_BASE + 0x1000
    n1 = HEAP_BASE + 0x1020
    n2 = HEAP_BASE + 0x1040
    for prev_p in [0, n2]:
        h.run_both(
            0x02967c40,
            x_in={0: n0, 1: n1},
            mem_init={n0: u64(prev_p) + u64(0), n1: u64(0xAA) + u64(0xBB), n2: u64(0) + u64(n0)},
            check_ranges=[(n0, 16), (n1, 16), (n2, 16)],
            label=f"02967c40_p{int(bool(prev_p))}",
        )
    for prv, nxt in [(0, 0), (n0, 0), (0, n2), (n0, n2)]:
        h.run_both(
            0x02967c60,
            x_in={0: n1},
            mem_init={n0: u64(0) + u64(n1), n1: u64(prv) + u64(nxt), n2: u64(n1) + u64(0)},
            check_ranges=[(n0, 16), (n1, 16), (n2, 16)],
            label=f"02967c60_{int(bool(prv))}_{int(bool(nxt))}",
        )

    print(f"  [PASS] Section E: MainScene::calc COLD Callees + List Leaves (38 PCs, {h.passed - b0} cases, 0 ULP)")


def test_section_f_wave_j(h: Harness):
    b0 = h.passed

    # 93. 0x01662e90: WaterDepth sampler/target setup (324i, inlines 029d7880/02ae3d80/0175e250)
    self_wd = HEAP_BASE + 0x1000
    cmd_ctx = HEAP_BASE + 0x1500
    x2_obj  = HEAP_BASE + 0x2000  # needs +0x3468
    x20_scn = HEAP_BASE + 0x6000
    tex290  = HEAP_BASE + 0x7000
    tex_tmp = HEAP_BASE + 0x7200
    tex_7e0 = HEAP_BASE + 0x7400
    p318    = HEAP_BASE + 0x7600
    src_dl  = HEAP_BASE + 0x7800
    dst_dl  = HEAP_BASE + 0x7900
    src_arr = HEAP_BASE + 0x7A00
    dst_arr = HEAP_BASE + 0x7B00
    mgr_780 = HEAP_BASE + 0x7C00
    mgr_ret = HEAP_BASE + 0x8000  # needs +0x7e0
    dyn_mgr = HEAP_BASE + 0x8900
    # 3 candidate model items for inner filter loop (0: null p8, 1: bit14 clear, 2: bit14 set!)
    it0, it1, it2 = HEAP_BASE + 0x9000, HEAP_BASE + 0x9020, HEAP_BASE + 0x9040
    h0, h1, h2    = HEAP_BASE + 0x9100, HEAP_BASE + 0x9140, HEAP_BASE + 0x9180
    p8_1, p8_2    = HEAP_BASE + 0x9200, HEAP_BASE + 0x9300
    inf1, inf2    = HEAP_BASE + 0x9400, HEAP_BASE + 0x9440
    fl1, fl2      = HEAP_BASE + 0x9500, HEAP_BASE + 0x9540

    g_dyn_slot = h.rd_clean64(0x042e70c0)
    g_780_slot = h.rd_clean64(0x042d0780)
    g_x27_slot = h.rd_clean64(0x042d1748)

    for ci, (tw, th, t3a, mcnt) in enumerate([
        (640, 360, 3, 3),
        (0,   128, 1, 0),
        (1,   720, 3, 2),
    ]):
        def st_2a08280(ctx: StubCtx, a: int):
            sp_c = ctx.get_sp()
            ctx.log.append((
                a, ctx.get_x(0), ctx.get_x(1),
                struct.unpack("<QQ", ctx.rd(ctx.get_x(2), 16)),
                ctx.get_x(3), ctx.get_x(4), ctx.get_x(5), ctx.get_x(6), ctx.get_x(7),
                struct.unpack("<I", ctx.rd(sp_c, 4))[0],
                ctx.rd(sp_c + 8, 1)[0], ctx.rd(sp_c + 16, 1)[0],
            ))
            ctx.set_x(0, tex_tmp)

        def st_29d11f0(ctx: StubCtx, a: int):
            dst = ctx.get_x(0)
            ctx.wr(dst + 0xD4, u16(0x0123))  # sp+0xf8+0xd4 = sp+0x1cc
            ctx.wr(dst + 0xD6, u8(0x07))     # sp+0xf8+0xd6 = sp+0x1ce
            ctx.log.append((a, ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))

        def st_29a62e0(ctx: StubCtx, a: int):
            p = ctx.get_x(0)
            ctx.wr(p + 0x04, u32(0xFFFFFFFF))
            ctx.wr(p + 0x1C, u32(0xFFFFFFFF))
            ctx.wr(p + 0x6D, u8(0x02))
            ctx.log.append((a,))

        def st_29a6380(ctx: StubCtx, a: int):
            p = ctx.get_x(0)
            ctx.log.append((
                a, ctx.get_x(1),
                struct.unpack("<H", ctx.rd(p, 2))[0],
                struct.unpack("<I", ctx.rd(p + 4, 4))[0],
                struct.unpack("<I", ctx.rd(p + 0x1C, 4))[0],
                struct.unpack("<Q", ctx.rd(p + 0x58, 8))[0],
                struct.unpack("<I", ctx.rd(p + 0x60, 4))[0],
                ctx.rd(p + 0x6D, 1)[0],
            ))

        def st_2adcf00(ctx: StubCtx, a: int):
            sp_c = ctx.get_sp()
            ctx.log.append((
                a,
                struct.unpack("<QQ", ctx.rd(ctx.get_x(1), 16)),
                ctx.get_x(2),
                struct.unpack("<I", ctx.rd(ctx.get_x(3), 4))[0],
                ctx.get_x(4), ctx.get_x(5), ctx.get_x(6), ctx.get_x(7),
                struct.unpack("<I", ctx.rd(sp_c, 4))[0],
            ))

        def st_29d0c00(ctx: StubCtx, a: int):
            ctx.log.append((
                a, ctx.get_x(1), ctx.get_x(2), ctx.get_x(3),
                ctx.rd(ctx.get_x(4), 16).hex(), ctx.get_x(5), ctx.get_x(7),
                ctx.get_s_bits(0),
            ))

        def st_29a9880(ctx: StubCtx, a: int):
            rb = ctx.get_x(1)
            ctx.log.append((a, ctx.rd(rb + 8, 24).hex()))

        h.run_both(
            0x01662e90,
            x_in={0: self_wd, 1: cmd_ctx, 2: x2_obj, 3: x20_scn},
            mem_init={
                g_dyn_slot: u64(dyn_mgr),
                g_780_slot: u64(mgr_780),
                g_x27_slot: u32(0x1111) + u32(0x2222),
                self_wd + 0x290: u64(tex290),
                self_wd + 0x378: u64(dst_dl),
                tex290 + 0x30: u16(tw) + u16(th),
                tex290 + 0x3A: u16(t3a),
                x20_scn + 0x318: u64(p318),
                x20_scn + 0x3E8: u64(src_dl),
                p318 + 8: u32(0x3333) + u32(0x4444),
                x2_obj + 0x3468: u64(0x6409999),
                mgr_ret + 0x7E0: u64(tex_7e0),
                src_dl + 0x28: u64(src_arr),
                src_dl + 0x3C: u32(mcnt),
                src_arr: u64(it0) + u64(it1) + u64(it2),
                it0: u64(h0), it1: u64(h1), it2: u64(h2),
                h0 + 8: u64(0),
                h1 + 8: u64(p8_1), h1 + 0x16: u16(1),
                h2 + 8: u64(p8_2), h2 + 0x16: u16(2),
                p8_1 + 0x70: u64(inf1), p8_2 + 0x70: u64(inf2),
                inf1 + 0x10: u64(fl1),  inf2 + 0x10: u64(fl2),
                fl1 + 4: u32(0x0000),   fl2 + 8: u32(1 << 14),
                dst_dl + 0x1C: u64(0xDEADBEEF),
                dst_dl + 0x30: u64(dst_arr),
                dst_dl + 0x3C: u32(99),
            },
            check_ranges=[(dst_dl + 0x1C, 0x28), (dst_arr, 24)],
            stubs={
                0x02a08280: st_2a08280,
                0x029d01d0: log_args(0),
                0x029d1060: log_args(4),
                0x029d11f0: st_29d11f0,
                0x029a9880: st_29a9880,
                0x029a6140: log_args(2),
                0x029d0c00: st_29d0c00,
                0x029a9960: log_args(3),
                0x029a62e0: st_29a62e0,
                0x029a6380: st_29a6380,
                0x02adcf00: st_2adcf00,
                0x02adea80: log_args(2),
                0x029cc130: log_args(0),
                0x029d0250: log_args(0),
                0x0176bf10: ret_const(0x05, 1),
                0x01795aa0: ret_const(mgr_ret, 2),
                0x02ae3d90: log_args(1),
                0x016636f0: log_args(4),
                0x02b08d40: log_args(7),
                0x029d1360: log_args(2),
                0x02a08b80: log_args(2),
            },
            label=f"01662e90_c{ci}",
        )

    # 94. 0x01af3200: Window A state member-fn tail-dispatcher
    obj_a = HEAP_BASE + 0x1000
    for idx, adj in [(0, 0), (2, 0x20), (3, (-16) & 0xFFFFFFFFFFFFFFFF)]:
        h.run_both(
            0x01af3200, x_in={0: obj_a},
            mem_init={obj_a + 0x38: u32(idx), 0x040cb318 + idx * 16: u64(STUB_BASE + 0x900) + u64(adj)},
            stubs={STUB_BASE + 0x900: log_args(1)}, label=f"01af3200_i{idx}",
        )

    # 95. 0x01b2fa00: Window A async resource holder update (all states + guard acquire)
    g_slot = h.rd_clean64(0x042f5220)
    r_slot = h.rd_clean64(0x042f5228)
    x20_r  = HEAP_BASE + 0x2000
    vt_r   = HEAP_BASE + 0x2100
    for lbl, st_in, r_810, r_3c0, r_300, g_val, v_ret in [
        ("st0_ret",   0, 0, 0, 0,     1, 0),
        ("st1_to_3",  1, 1, 1, x20_r, 1, 1),
        ("st2_wait",  2, 0, 0, 0,     1, 0),
        ("st2_fail1", 2, 1, 0, 0,     1, 0),
        ("st2_null",  2, 1, 1, 0,     0, 0),
        ("st2_v0",    2, 1, 1, x20_r, 0, 0),
        ("st3_inc",   3, 0, 0, 0,     1, 0),
    ]:
        def st_fb10(ctx: StubCtx, a: int):
            ctx.wr(ctx.get_x(0), u32(2))
            ctx.log.append((a, ctx.get_x(0)))

        h.run_both(
            0x01b2fa00, x_in={0: obj_a},
            mem_init={
                obj_a: u32(st_in), obj_a + 0x40: u64(0xAAAA), obj_a + 0x48: u32(10),
                g_slot: u8(g_val),
                x20_r: u64(vt_r), vt_r: u64(STUB_BASE + 0x908),
            },
            check_ranges=[(obj_a, 4), (obj_a + 0x40, 12), (r_slot, 8)],
            stubs={
                0x01b2fb10: st_fb10,
                0x031ed810: ret_const(r_810, 2),
                0x031ed3c0: ret_const(r_3c0, 1),
                0x031ed300: ret_const(r_300, 1),
                0x0320e3e0: ret_const(1, 1),
                0x0320e3f0: log_args(1),
                STUB_BASE + 0x908: ret_const(v_ret, 2),
            },
            label=f"01b2fa00_{lbl}",
        )

    # 96. 0x01af8650: Window A 66-slot async load table tick
    tbl66 = HEAP_BASE + 0x1000
    for lbl, st_in, done0, done65 in [
        ("st0_skip", 0, 1, 1),
        ("all_done", 1, 1, 1),
        ("not_done", 1, 1, 0),
    ]:
        def st_fc10(ctx: StubCtx, a: int, _d0=done0, _d65=done65):
            x0v = ctx.get_x(0)
            ctx.log.append((a, x0v))
            ctx.set_x(0, _d0 if x0v == 0x0640A001 else _d65)

        h.run_both(
            0x01af8650, x_in={0: tbl66},
            mem_init={
                tbl66: u32(st_in),
                tbl66 + 0x128: u64(0x0640A001),
                tbl66 + 0x4C50: u64(0x0640A042),
            },
            check_ranges=[(tbl66, 4)],
            stubs={0x01b2fa00: log_args(1), 0x01b2fc10: st_fc10},
            label=f"01af8650_{lbl}",
        )

    # 97. 0x01b02870: Window A nested offset-list tick
    root_o = HEAP_BASE + 0x1000
    out1, out2 = HEAP_BASE + 0x1400, HEAP_BASE + 0x1500
    in1, in2   = HEAP_BASE + 0x1600, HEAP_BASE + 0x1700
    for cnt_o in (0, 2):
        h.run_both(
            0x01b02870, x_in={0: root_o},
            mem_init={
                root_o + 0x50: u64(out1 + 0x10), root_o + 0x58: u32(cnt_o), root_o + 0x5C: u32(0x10),
                out1 + 0x18: u64(out2 + 0x10),  # out1 + off(0x10) + 8 = next
                out1 + 0x20: u64(in1 + 0x08), out1 + 0x28: u32(2), out1 + 0x2C: u32(0x08),
                in1 + 0x10: u64(in2 + 0x08),  in1 + 0x28: u64(0x0640B001),
                in2 + 0x10: u64(out1 + 0x18), in2 + 0x28: u64(0),  # null skip!
                out2 + 0x18: u64(root_o + 0x48),
                out2 + 0x28: u32(0),  # empty inner
            },
            stubs={0x01b2fa00: log_args(1), 0x01af8650: log_args(1)},
            label=f"01b02870_c{cnt_o}",
        )

    # 98. 0x01b2a650: Window A orchestrator sub-state tail-dispatcher
    for idx in (0, 1, 2):
        h.run_both(
            0x01b2a650, x_in={0: obj_a},
            mem_init={obj_a: u32(idx), 0x040cecd0 + idx * 16: u64(STUB_BASE + 0x910) + u64(0x10)},
            stubs={STUB_BASE + 0x910: log_args(1)}, label=f"01b2a650_i{idx}",
        )

    # 99. 0x01b2bd60: Window A orchestrator slot-0x20 state calc (with live inlined 3i 0x01aeaca0!)
    s20, p8_b, p10_b, vt_p10, p18_b, vt_s20 = (
        HEAP_BASE + 0x1200, HEAP_BASE + 0x1300, HEAP_BASE + 0x1380,
        HEAP_BASE + 0x13C0, HEAP_BASE + 0x1400, HEAP_BASE + 0x1500,
    )
    for st28, vret, s8_v, s18_v in [
        (0, 0, 0, 0),
        (1, 1, 1, 1),
        (1, 0, 1, 3),
        (3, 1, 0, 2),
        (3, 0, 1, 3),
    ]:
        h.run_both(
            0x01b2bd60, x_in={0: obj_a},
            mem_init={
                obj_a + 0x08: u64(p8_b), obj_a + 0x10: u64(p10_b),
                obj_a + 0x18: u64(p18_b), obj_a + 0x20: u64(s20), obj_a + 0x28: u32(st28),
                p10_b: u64(vt_p10), vt_p10 + 0x20: u64(STUB_BASE + 0x940),
                s20: u64(vt_s20),
                vt_s20 + 0xE0: u64(STUB_BASE + 0x918), vt_s20 + 0xE8: u64(STUB_BASE + 0x920),
                p8_b + 8: u32(s8_v), p18_b + 8: u32(s18_v),
                0x040cee28 + 16: u64(STUB_BASE + 0x928) + u64(0x08),
                0x040cee88 + 16: u64(STUB_BASE + 0x930) + u64(0x04),
                0x040cee88 + 48: u64(STUB_BASE + 0x938) + u64(0x0C),
            },
            check_ranges=[(obj_a + 0x28, 4)],
            stubs={
                STUB_BASE + 0x918: ret_const(vret, 1),
                STUB_BASE + 0x920: ret_const(vret, 1),
                STUB_BASE + 0x928: log_args(1),
                STUB_BASE + 0x940: log_args(2),
                STUB_BASE + 0x930: log_args(1),
                STUB_BASE + 0x938: log_args(1),
            },
            label=f"01b2bd60_{st28}_{vret}_{s8_v}_{s18_v}",
        )

    # 100. 0x01b2b400: Window A orchestrator tail calc
    b20_obj = HEAP_BASE + 0x2000
    for idx8, has_b, fl1a0, r8f30, r4c30 in [
        (0, 0, 0, 0, 0),
        (1, 1, 0, 1, 1),
        (2, 1, 1, 0, 1),
    ]:
        def st_26500d0(ctx: StubCtx, a: int):
            p = ctx.get_x(1)
            q0, q1 = struct.unpack("<QQ", ctx.rd(p, 16))
            s10 = struct.unpack("<Q", ctx.rd(q1, 8))[0]
            b18 = ctx.rd(q1 + 8, 1)[0]
            p20 = struct.unpack("<Q", ctx.rd(q1 + 16, 8))[0]
            h28 = struct.unpack("<H", ctx.rd(q1 + 24, 2))[0]
            w2c = struct.unpack("<I", ctx.rd(q1 + 28, 4))[0]
            ctx.log.append((a, ctx.get_x(0), q0, q1 == p + 0x10, s10, b18, p20 != 0, h28, w2c))

        h.run_both(
            0x01b2b400, x_in={0: obj_a},
            mem_init={
                obj_a: u64(0x0640D000), obj_a + 8: u32(idx8), obj_a + 0x1C: u32(0x77),
                0x040ced88 + idx8 * 16: u64(STUB_BASE + 0x940) + u64(0x10),
                b20_obj + 0x1A0: u8(fl1a0),
            },
            check_ranges=[(obj_a + 0x1C, 4)],
            stubs={
                STUB_BASE + 0x940: log_args(1),
                0x01b24b20: ret_const(b20_obj if has_b else 0, 1),
                0x01b28f30: ret_const(r8f30, 1),
                0x01b24c30: ret_const(r4c30, 1),
                0x026500d0: st_26500d0,
            },
            label=f"01b2b400_{idx8}_{has_b}_{fl1a0}_{r8f30}",
        )

    # 101. 0x01575070: Window B Step-15 state-machine tick
    for f48, w4c, r68d0 in [(0x03, -1, 0), (0x02, 0, 1), (0x05, 4, 0)]:
        h.run_both(
            0x01575070, x_in={0: obj_a},
            mem_init={obj_a + 0x48: u32(f48), obj_a + 0x4C: i32(w4c)},
            check_ranges=[(obj_a + 0x48, 8)],
            stubs={0x02f068d0: ret_const(r68d0, 2), 0x02f06900: log_args(1)},
            label=f"01575070_{f48}_{w4c}_{r68d0}",
        )

    # 102. 0x01573350: Window B Step-15 grid cell tick
    h.run_both(
        0x01573350, x_in={0: obj_a},
        stubs={0x01575070: log_args(1), 0x01573380: log_args(1)},
        label="01573350_basic",
    )

    # Exported-only (NOT in table; acnh_perf_hooks.c:6858 wraps): 0x01573380
    x19_sub = HEAP_BASE + 0x2000
    x23_res = HEAP_BASE + 0x2100
    obj_f0  = HEAP_BASE + 0x2200
    g_df0   = h.rd_clean64(0x042d0df0)
    g_3f0   = h.rd_clean64(0x042e43f0)
    for lbl, has19, b8, has23, r2_08f0, b_af0, b_82f0, w0c in [
        ("null19",   0, 0, 0, 0, 0, 0, 0),
        ("b8_zero",  1, 0, 0, 0, 0, 0, 0),
        ("null23",   1, 1, 0, 0, 0, 0, 0),
        ("r2_null",  1, 1, 1, 0, 0, 0, 0),
        ("match_1",  1, 1, 1, 1, 5, 5, 0x2222),
        ("diff_b",   1, 1, 1, 1, 5, 6, 0x2222),
        ("diff_w",   1, 1, 1, 1, 5, 5, 0x9999),
    ]:
        call_n = [0]
        def st_08f0(ctx: StubCtx, a: int, _h23=has23, _r2=r2_08f0):
            call_n[0] += 1
            ctx.log.append((a, ctx.get_x(0)))
            if call_n[0] in (1, 3):  # Unicorn call 1, C call 1 (or count mod 2!)
                ctx.set_x(0, x23_res if _h23 else 0)
            else:
                ctx.set_x(0, x23_res if _r2 else 0)

        def st_af0(ctx: StubCtx, a: int, _b=b_af0):
            ctx.wr(ctx.get_x(0), u8(_b))
            ctx.log.append((a, ctx.get_x(1)))

        def st_82f0(ctx: StubCtx, a: int, _b=b_82f0):
            ctx.wr(ctx.get_x(8), u8(_b))
            ctx.log.append((a, ctx.get_x(0)))

        def st_e240(ctx: StubCtx, a: int):
            p = ctx.get_x(1)
            ctx.log.append((
                a, ctx.get_x(0),
                struct.unpack("<Q", ctx.rd(p, 8))[0],
                struct.unpack("<I", ctx.rd(p + 0x10, 4))[0],
                struct.unpack("<Q", ctx.rd(p + 0x14, 8))[0],
                struct.unpack("<H", ctx.rd(p + 0x20, 2))[0],
                struct.unpack("<Q", ctx.rd(p + 0x28, 8))[0],
                ctx.rd(p + 0x38, 1)[0],
            ))

        # Reset per-run counter cleanly via length of ctx.log
        def st_08f0_clean(ctx: StubCtx, a: int, _h23=has23, _r2=r2_08f0):
            seen = sum(1 for e in ctx.log if e[0] == a)
            ctx.log.append((a, ctx.get_x(0)))
            if seen == 0:
                ctx.set_x(0, x23_res if _h23 else 0)
            else:
                ctx.set_x(0, x23_res if _r2 else 0)

        h.run_both(
            0x01573380, x_in={0: obj_a},
            mem_init={
                obj_a + 0x10: u32(0x1111) + u32(0x2222) + u32(0x3333),
                obj_a + 0x90: u64(x19_sub if has19 else 0),
                x19_sub + 8: u8(b8),
                x23_res + 0x14: u16(0x4321),
                g_df0: u64(0x0640E100),
                g_3f0: u64(0x0640E200),
                obj_f0 + 0x0C: u32(w0c),
            },
            stubs={
                0x015708f0: st_08f0_clean,
                0x0156e040: log_args(0),
                0x01570940: ret_const(0x0640F000, 1),
                0x01bc5af0: st_af0,
                0x01bc82f0: st_82f0,
                0x015701f0: ret_const(obj_f0, 3),
                0x0156e240: st_e240,
                0x0156e060: log_args(0),
            },
            label=f"01573380_{lbl}",
        )
    h.tested_pcs.discard(0x01573380)

    print(f"  [PASS] Section F: Wave J Non-AMC Cold Callees (10 registered + 1 exported, {h.passed - b0} cases, 0 ULP)")


def test_wave_t_waterdepth_decim(tmp_dir: Path) -> int:
    """Wave T Fix 2: Verify WaterDepth::setupAndDraw (0x01662e90) runs at full 30 Hz on moving camera,
    rotating camera, first frame, camera cut cooldown, and first water frame after Dry-Plaza skip,
    while strictly stationary frames (d2 < 0.15^2 && dl2 < 1e-4) retain stationary decimation."""
    t42_wrap = f"""
#include "rt.h"
#undef ACNH_HOT
#define ACNH_HOT
#undef ACNH_COLD
#define ACNH_COLD
#include "{ROOT / 'runtime' / 'hle' / 'game_hot_hle_t42_main_outside.c'}"
"""
    wd_harness = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"

extern void hle_game_01662e90(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

static uint32_t g_gov       = 3u;
static uint32_t g_pgov      = 3u;
static bool     g_dense     = true;
static bool     g_cam_cd    = false;
static uint32_t g_draw_runs = 0u;

void mock_wd_set(uint32_t gov, uint32_t pgov, int dense, int cam_cd) {
    g_gov    = gov;
    g_pgov   = pgov;
    g_dense  = (dense != 0);
    g_cam_cd = (cam_cd != 0);
}
void mock_wd_reset_runs(void) { g_draw_runs = 0u; }
uint32_t mock_wd_get_runs(void) { return g_draw_runs; }

uint64_t wiiu_time_ns(void) { return 0ull; }
uint32_t acnh_perf_cpu_gov_level(void)     { return g_gov; }
uint32_t acnh_perf_prop_gov_level(void)    { return g_pgov; }
bool     acnh_perf_dense_island_active(void) { return g_dense; }
bool     acnh_perf_is_cam_cut_cooldown(void) { return g_cam_cd; }

void hle_override(uint64_t a, void (*fn)(Cpu *), const char *name) { (void)a; (void)fn; (void)name; }
void guest_call(Cpu *c, uint64_t addr) {
    // 0x02a08280 is the first non-skipped call inside hle_game_01662e90 body!
    if (addr == 0x02a08280ull) {
        g_draw_runs++;
        c->x[0] = 0x06450000ull; // dummy non-null tmp target
    }
}
uint64_t ldx32(Cpu *c, uint64_t addr) { return (uint64_t)le_ld32(c->mem + (uint32_t)addr); }
uint32_t stx32(Cpu *c, uint64_t addr, uint64_t val) { le_st32(c->mem + (uint32_t)addr, (uint32_t)val); return 0u; }
void rt_dispatch(Cpu *c) { (void)c; }

void test_call_wd(uint8_t *mem, uint32_t x23, uint32_t x20) {
    g_guest_base = mem;
    Cpu c;
    memset(&c, 0, sizeof c);
    c.mem  = mem;
    c.sp   = 0x06318000ull;
    c.x[0] = (uint64_t)x23;
    c.x[1] = 0x06460000ull;
    c.x[2] = 0ull;
    c.x[3] = (uint64_t)x20;
    hle_game_01662e90(&c);
}
"""
    wc = tmp_dir / "t42_wave_t_wrap.c"
    wc.write_text(t42_wrap)
    hc = tmp_dir / "t42_wave_t_harness.c"
    hc.write_text(wd_harness)
    so = tmp_dir / "libt42_wave_t.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(wc), str(hc), "-lm", "-o", str(so),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"Wave T t42 host compile failed:\n{res.stdout}\n{res.stderr}")
    wlib = ctypes.CDLL(str(so))
    wlib.mock_wd_set.argtypes = [ctypes.c_uint32, ctypes.c_uint32, ctypes.c_int, ctypes.c_int]
    wlib.mock_wd_reset_runs.argtypes = []
    wlib.mock_wd_get_runs.restype = ctypes.c_uint32
    wlib.test_call_wd.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32]

    mem = (ctypes.c_uint8 * ARENA_SIZE)()
    mem_ptr = ctypes.addressof(mem)

    def wr8(va, v):   mem[va] = v & 0xFF
    def wr16(va, v):  struct.pack_into("<H", mem, va, v & 0xFFFF)
    def wr32(va, v):  struct.pack_into("<I", mem, va, v & 0xFFFFFFFF)
    def wr64(va, v):  struct.pack_into("<Q", mem, va, v & 0xFFFFFFFFFFFFFFFF)
    def wrf32(va, v): struct.pack_into("<f", mem, va, v)

    base   = HEAP_BASE + 0x20000
    x23    = base + 0x0000
    x20    = base + 0x1000
    tex0   = base + 0x2000
    cam_va = base + 0x2400
    dl_va  = base + 0x2800
    p1_va  = base + 0x2900
    p318   = base + 0x2A00
    g_c0   = base + 0x2B00

    # Minimal valid WaterDepth structs so full body executes cleanly without crashing
    wr64(x23 + 0x290, tex0)
    wr64(x23 + 0x378, dl_va)
    wr32(dl_va + 0x3c, 0)         # wd_cnt == 0
    wr16(tex0 + 0x30, 320)
    wr16(tex0 + 0x32, 180)
    wr16(tex0 + 0x3a, 3)

    wr8(x20 + 0x08, 0)            # view_idx == 0
    wr64(x20 + 0x18, cam_va)
    wr64(x20 + 0x318, p318)
    wr8(x20 + 0x401, 0x20)        # water visible in frustum!
    wr64(x20 + 0x3e8, p1_va)      # Pass 1 active (wd_has_p1 == 1 -> calls 0x02a08280!)
    wr32(p1_va + 0x40 + 0x3c, 1)
    wr32(p1_va + 0x40 + 0x1c, 0x400)
    wr8(x20 + 0x3c9, 0)           # fx1a inactive

    # Globals read by body
    wr64(0x042d0668, base + 0x3000)
    wr64(0x042d1748, base + 0x3100)
    wr64(0x042e70c0, g_c0)
    wr64(g_c0, base + 0x3400)
    wr64(0x042e70c8, base + 0x3200)
    wr64(0x042e70d0, base + 0x3300)

    def set_cam(cx: float, cy: float, cz: float, lx: float = 0.0, ly: float = 0.0, lz: float = 1.0):
        # Orthonormal basis with row2 = (lx, ly, lz); identity rot when (0,0,1)
        # cx = -(r00*t0 + r10*t1 + r20*t2) -> with R=I, t = (-cx, -cy, -cz)
        wrf32(cam_va + 0x00, 1.0); wrf32(cam_va + 0x04, 0.0); wrf32(cam_va + 0x08, 0.0); wrf32(cam_va + 0x0c, -cx)
        wrf32(cam_va + 0x10, 0.0); wrf32(cam_va + 0x14, 1.0); wrf32(cam_va + 0x18, 0.0); wrf32(cam_va + 0x1c, -cy)
        wrf32(cam_va + 0x20, lx);  wrf32(cam_va + 0x24, ly);  wrf32(cam_va + 0x28, lz);  wrf32(cam_va + 0x2c, -cz)

    def step() -> int:
        wlib.mock_wd_reset_runs()
        wlib.test_call_wd(mem_ptr, x23, x20)
        return int(wlib.mock_wd_get_runs())

    checks = 0
    wlib.mock_wd_set(3, 3, 1, 0)

    # 1) First frame MUST run at 30 Hz
    set_cam(0.0, 10.0, 20.0)
    assert step() == 1, "First frame must run WaterDepth!"
    checks += 1

    # 2) Strictly stationary frames at gov=3 -> cadence-3 (skip, skip, run)
    seq_stat_g3 = [step() for _ in range(6)]
    assert seq_stat_g3 == [0, 0, 1, 0, 0, 1], f"Stationary gov=3 expected [0,0,1,0,0,1], got {seq_stat_g3}"
    checks += 1

    # 3) Strictly stationary frames at gov=2 -> cadence-2 (skip, run)
    wlib.mock_wd_set(2, 2, 1, 0)
    seq_stat_g2 = [step() for _ in range(4)]
    assert seq_stat_g2 == [0, 1, 0, 1], f"Stationary gov=2 expected [0,1,0,1], got {seq_stat_g2}"
    checks += 1

    # 4) Moving camera (e.g. player walking/running toward river at 0.25u/f and 1.5u/f):
    #    MUST run 100% of frames (full 30 Hz) even after 10+ frames (post-warmup)!
    wlib.mock_wd_set(3, 3, 1, 0)
    for fi in range(12):
        set_cam(float(fi + 1) * 0.25, 10.0, 20.0)
        assert step() == 1, f"Moving camera (0.25u/f) skipped on frame {fi}!"
    for fi in range(8):
        set_cam(3.0 + float(fi + 1) * 1.5, 10.0, 20.0)
        assert step() == 1, f"Moving camera (1.5u/f) skipped on frame {fi}!"
    checks += 2

    # 5) Rotating camera (position fixed, look vector rotates >= sqrt(1e-4) = 0.01): MUST run!
    set_cam(15.0, 10.0, 20.0, lx=0.02, ly=0.0, lz=0.9998)
    assert step() == 1, "Rotating camera must NOT skip WaterDepth!"
    checks += 1

    # 6) Camera cut cooldown -> MUST run every frame + first frame after cooldown!
    wlib.mock_wd_set(3, 3, 1, 1)
    assert step() == 1 and step() == 1, "cam_cut cooldown must run full 30 Hz!"
    wlib.mock_wd_set(3, 3, 1, 0)
    assert step() == 1, "First frame after cam_cut cooldown must run full 30 Hz!"
    checks += 1

    # 7) Dry-Plaza fast skip (water flag 0x20 == 0) -> skips, then first water frame runs immediately!
    wr8(x20 + 0x401, 0x00)
    assert step() == 0, "Dry-Plaza no-water frame should skip"
    wr8(x20 + 0x401, 0x20)
    assert step() == 1, "First frame water enters frustum must run immediately!"
    checks += 1

    print(f"  [PASS] Wave T Fix 2 (WaterDepth moving-cam full 30Hz / stationary decimation): {checks}/{checks} PASSED")
    return checks


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert main_nso.exists(), f"Missing main NSO at {main_nso}"

    with tempfile.TemporaryDirectory(prefix="t42_hle_test_") as td:
        lib = compile_host_lib(Path(td))
        n = lib.test_t42_count()
        table_pcs = [lib.test_t42_pc(i) for i in range(n)]
        assert len(table_pcs) == len(set(table_pcs)), "Duplicate PC in t42_main_outside table!"
        print(f"Loaded t42_main_outside table: {n} PCs.")

        h = Harness(main_nso, lib)
        test_section_a(h)
        test_section_b(h)
        test_section_c(h)
        test_section_d(h)
        test_section_e(h)
        test_section_f_wave_j(h)

        missing = set(table_pcs) - h.tested_pcs
        assert not missing, f"Untested PCs in t42_main_outside table: {[hex(p) for p in sorted(missing)]}"
        extra = h.tested_pcs - set(table_pcs)
        assert not extra, f"Tested PCs not in table: {[hex(p) for p in sorted(extra)]}"

        wd_checks = test_wave_t_waterdepth_decim(Path(td))
        print(f"\nALL {n} TIER-42 MAIN_OUTSIDE HLE PCs PASSED ({h.passed} differential cases + {wd_checks} Wave T checks, 0 ULP, 0 RAM diffs)!")


if __name__ == "__main__":
    main()
