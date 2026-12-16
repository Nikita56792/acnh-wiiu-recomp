#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t40_render_jq.c (all 52 registered PCs across Sections A, B, C, D).

Verifies for EVERY registered PC:
  - 0-ULP exact return registers (x0 / s0)
  - 0-ULP exact guest memory writes across all mutated structs, matrices, and stack frames
  - Exact callee invocation order, target PC, and arguments (x0..x7, s0..s5, stack args)
  - Strict callee-saved guest register preservation (x19..x30, q8..q15, sp)
  - Unstubbed Unicorn execution of inlined pure-leaf helpers (0x02adcf00, 0x029d7880,
    0x02ade800, 0x02ade820, 0x02a25090) proving 0-ULP inline equivalence
  - 100% table coverage assertion (tested_pcs == g_game_hot_hle_t40_render_jq_table PCs)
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

extern const GameHotHleEntry *game_hot_hle_t40_render_jq_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t40_count(void) {
    uint32_t n = 0;
    game_hot_hle_t40_render_jq_entries(&n);
    return n;
}

uint32_t test_t40_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t40_render_jq_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t40_render_jq_entries(&n);
    for (uint32_t i = 0; i < n; i++) {
        if (e[i].guest_pc == pc) {
            e[i].fn(c);
            return 1;
        }
    }
    return 0;
}
"""


def compile_host_lib(tmp_dir: Path) -> ctypes.CDLL:
    harness_c = tmp_dir / "harness_t40.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt40_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t40_render_jq.c"),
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
    lib.test_t40_count.restype = ctypes.c_uint32
    lib.test_t40_pc.argtypes = [ctypes.c_uint32]
    lib.test_t40_pc.restype = ctypes.c_uint32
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


def f32_bits(v: float) -> int: return struct.unpack("<I", struct.pack("<f", v))[0]
def bits_f32(u: int) -> float: return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]
def u8(v: int) -> bytes: return struct.pack("<B", v & 0xFF)
def u16(v: int) -> bytes: return struct.pack("<H", v & 0xFFFF)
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
    dst, src, n = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
    if n > 0:
        ctx.wr(dst, ctx.rd(src, n))
    ctx.set_x(0, dst)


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
        stack_init: dict[int, bytes] = None,
        check_ranges: list[tuple[int, int]] = None,
        stubs: dict[int, callable] = None,
        check_x0: bool = False,
        check_x0_w: bool = False,
        check_s0: bool = False,
        label: str = "",
    ):
        x_in = x_in or {}
        q_in = q_in or {}
        mem_init = dict(mem_init or {})
        stack_init = stack_init or {}
        check_ranges = check_ranges or []
        stubs = stubs or {}

        sp_init = STACK_BASE + STACK_SIZE - 0x4000
        for soff, sdata in stack_init.items():
            mem_init[sp_init + soff] = sdata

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

        default_plt = {0x0320E430: plt_memcpy_silent}
        all_uc_stubs = dict(default_plt)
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
            qb = (q_in.get(r, 0) & ((1 << 128) - 1)).to_bytes(16, "little")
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
            for k in range(16):
                c_cpu.v[r].b[k] = qb[k]
        def c_get_s_bits(r): return struct.unpack_from("<I", bytes(c_cpu.v[r].b), 0)[0]
        def c_set_s_bits(r, u):
            b = struct.pack("<I", u & 0xFFFFFFFF) + b"\x00" * 12
            for k in range(16):
                c_cpu.v[r].b[k] = b[k]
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

        @GUEST_CALL_CB
        def _c_cb(cpu_p, target):
            fn = all_c_stubs.get(target)
            if fn is None:
                raise RuntimeError(f"Unstubbed C guest_call target 0x{target:08x} in 0x{pc:08x} ({label})")
            fn(c_ctx, target)

        self._cb_ref = _c_cb
        self.lib.test_set_guest_callback(_c_cb)
        ok = self.lib.test_invoke(pc, ctypes.byref(c_cpu))
        assert ok == 1, f"PC 0x{pc:08x} not found in t40 table!"

        c_x0 = c_cpu.x[0]
        c_s0 = struct.unpack_from("<I", bytes(c_cpu.v[0].b), 0)[0]
        c_sp = c_cpu.sp
        c_mem = {a: ctypes.string_at(base_ptr + a, sz) for a, sz in check_ranges}

        for addr, orig in main_patches:
            ctypes.memmove(base_ptr + addr, orig, len(orig))

        tag = f"0x{pc:08x}[{label}]"
        if c_sp != sp_init or uc_sp != sp_init:
            raise AssertionError(f"{tag}: SP mismatch uc=0x{uc_sp:x} c=0x{c_sp:x} init=0x{sp_init:x}")
        for idx, val in enumerate(callee_x_sentinels):
            reg_num = (19 + idx) if idx < 11 else 30
            if c_cpu.x[reg_num] != val:
                raise AssertionError(f"{tag}: C clobbered x{reg_num}!")
        for idx, val in enumerate(callee_v_sentinels):
            got_v = int.from_bytes(bytes(c_cpu.v[8 + idx].b), "little")
            if got_v != val:
                raise AssertionError(f"{tag}: C clobbered q{8 + idx}!")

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
                            f"{tag}: mem mismatch at 0x{a+off:08x} (off +0x{off:x}):\n"
                            f"  UC: {uc_mem[a][off:off+16].hex()}\n"
                            f"  C : {c_mem[a][off:off+16].hex()}"
                        )

        self.tested_pcs.add(pc)
        self.passed += 1


# ============================================================================
# SECTION A: Priority 1 — Bone Matrix NEON Transpose + nvnBufferMap Strike (8 PCs)
# ============================================================================

def test_section_a(h: Harness):
    # 1. 0x02ad7820: 4x3 NEON bone transpose + vec3 copy (including negative, -0.0, NaN bit patterns!)
    obj = HEAP_BASE + 0x100
    skel = HEAP_BASE + 0x400
    bones = HEAP_BASE + 0x1000
    dst_m = HEAP_BASE + 0x3000
    dst_v = HEAP_BASE + 0x3100
    for idx in (0, 2, -1):
        base = bones + 0x200
        b_addr = base + idx * 0x60
        mat_words = [
            f32_bits(1.25), f32_bits(-0.0), 0x7FC01234, f32_bits(99.0),
            f32_bits(-3.5), f32_bits(0.001), f32_bits(42.0), f32_bits(-7.0),
            0x00000001, f32_bits(1e-38), f32_bits(-1e30), f32_bits(0.5),
            f32_bits(10.0), f32_bits(20.0), f32_bits(30.0), f32_bits(1.0),
        ]
        mem = {
            obj + 0x110: u64(skel),
            skel + 0x18: u64(base),
            b_addr + 0x10: u32(f32_bits(-1.5)) + u32(f32_bits(2.75)) + u32(0x80000000),
            b_addr + 0x20: b"".join(u32(w) for w in mat_words),
        }
        h.run_both(0x02ad7820, x_in={0: obj, 1: dst_m, 2: dst_v, 3: idx & 0xFFFFFFFF},
                   mem_init=mem, check_ranges=[(dst_m, 0x30), (dst_v, 0x10)], label=f"idx{idx}")

    # 2. 0x028fa070: nn::gfx::BufferImpl::Map
    slot_map = h.rd_clean64(0x04317b10)
    fn_map = STUB_BASE + 0x10
    buf_wrap = HEAP_BASE + 0x100
    h.run_both(0x028fa070, x_in={0: buf_wrap},
               mem_init={slot_map: u64(fn_map), buf_wrap + 8: u64(HEAP_BASE + 0x800)},
               stubs={fn_map: ret_const(0x06451234, n_args=1)},
               check_x0=True, label="map")

    # 3. 0x02965b80: ShapeObj::CalculateShape
    shp = HEAP_BASE + 0x100
    res = HEAP_BASE + 0x200
    src_m = HEAP_BASE + 0x300
    src_u = HEAP_BASE + 0x400
    buf_arr = HEAP_BASE + 0x1000
    mapped = HEAP_BASE + 0x2000
    mat_b = b"".join(f32(i * 1.125 - 4.5) for i in range(16))
    extra_b = bytes((i * 7 + 3) & 0xFF for i in range(0x40))
    for b0e, b08, b0d, x20p, w1, w3, raw58 in (
        (0, 1, 0, buf_arr, 0, 0, 0x10),
        (1, 0, 0, buf_arr, 1, 2, 0x20),
        (1, 1, 0, 0,       1, 2, 0x10),
        (1, 1, 0, buf_arr, 1, 2, 0x3C),
        (1, 1, 1, 0,       2, 1, 0x10),
        (1, 1, 1, buf_arr, 2, 1, 0x28),
    ):
        mem = {
            shp: u64(res),
            shp + 8: u8(b08), shp + 0xd: u8(b0d), shp + 0xe: u8(b0e), shp + 0xf: u8(3),
            shp + 0x20: u64(x20p),
            shp + 0x50: u64(src_u), shp + 0x58: u64(raw58),
            res + 0x5a: u8(0x5B),
            src_m: mat_b,
            src_u: extra_b,
        }
        stubs = {
            0x028fa070: ret_const(mapped, n_args=1),
            0x028fa0a0: log_args(3),
            0x028fa090: log_args(1),
        }
        h.run_both(0x02965b80, x_in={0: shp, 1: w1, 2: src_m, 3: w3},
                   mem_init=mem, check_ranges=[(mapped, 0x100)], stubs=stubs,
                   label=f"e{b0e}_8{b08}_d{b0d}_p{int(x20p!=0)}")

    # 4. 0x0295f8a0: ModelObj::CalculateView (fast path, w25==0xffff, w25!=0xffff NEON fmul/fmla!)
    mdl = HEAP_BASE + 0x100
    skel = HEAP_BASE + 0x300
    bones = HEAP_BASE + 0x1000
    wm_arr = HEAP_BASE + 0x2000
    shps = HEAP_BASE + 0x3000
    res0, res1, res2, res3 = HEAP_BASE + 0x4000, HEAP_BASE + 0x4100, HEAP_BASE + 0x4200, HEAP_BASE + 0x4300
    cam_m = HEAP_BASE + 0x5000
    def _st_2bf0(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4)))
        out = ctx.get_x(1)
        # Irrational non-power-of-two floats where fmaf differs from unfused mul+add!
        vals = [0.1, -0.3, 0.7, -0.0,  -1.13, 2.7182817, -0.17, 3.1415927,
                0.57721566, 1.4142135, -2.236068, 0.61803399,  4.1, -5.3, 6.7, 1.0]
        ctx.wr(out, b"".join(f32(v) for v in vals))
    def _st_5b80(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.rd(ctx.get_x(2), 0x40), ctx.get_x(3)))
    for flag19, n_shps in ((0, 4), (1, 0), (1, 4)):
        mem = {
            mdl + 0x19: u8(flag19), mdl + 0x30: u16(n_shps),
            mdl + 0x38: u64(skel), mdl + 0x40: u64(shps), mdl + 0x88: u8(0),
            skel + 0x10: u64(bones), skel + 0x20: u64(wm_arr),
            # shape 0: skipped by b5a=1 & b88=0
            shps + 0x00: u64(res0), shps + 0x0d: u8(1), res0 + 0x5a: u8(1),
            # shape 1: bone 0, flag36 & 7 == 0 (direct wm_arr)
            shps + 0x70: u64(res1), shps + 0x70 + 0xd: u8(1), res1 + 0x5a: u8(0), res1 + 0x54: u16(0),
            bones + 0 * 0x60 + 0x36: u8(0),
            wm_arr + 0 * 0x40: b"".join(f32(k * 0.3 + 0.1) for k in range(16)),
            # shape 2: bone 1, flag36 & 7 != 0, w25 == 0xffff
            shps + 0xe0: u64(res2), shps + 0xe0 + 0xd: u8(1), res2 + 0x5a: u8(0), res2 + 0x54: u16(1),
            bones + 1 * 0x60 + 0x36: u8(2), bones + 1 * 0x60 + 0x30: u16(0xFFFF),
            # shape 3: bone 2, flag36 & 7 != 0, w25 == 3 (NEON fmul+fmla+fadd with irrational floats!)
            shps + 0x150: u64(res3), shps + 0x150 + 0xd: u8(1), res3 + 0x5a: u8(0), res3 + 0x54: u16(2),
            bones + 2 * 0x60 + 0x36: u8(1), bones + 2 * 0x60 + 0x30: u16(3),
            wm_arr + 2 * 0x40: b"".join(f32((-1 if k & 1 else 1) * (k * 0.31415927 + 0.1234567)) for k in range(16)),
        }
        h.run_both(0x0295f8a0, x_in={0: mdl, 1: 2, 2: cam_m, 3: 1},
                   mem_init=mem, stubs={0x02962bf0: _st_2bf0, 0x02965b80: _st_5b80},
                   label=f"f{flag19}_n{n_shps}")

    # 5. 0x0295fa40: ModelObj::CalculateShape
    for n_shps in (0, 3):
        mem = {
            mdl + 0x30: u16(n_shps), mdl + 0x38: u64(skel), mdl + 0x40: u64(shps), mdl + 0x88: u8(0),
            skel + 0x20: u64(wm_arr),
            # shape 0: calls 02965b80 + 02964d90 (flags 0xc)
            shps + 0x00: u64(res0), shps + 0x08: u32(0x0C), shps + 0x0d: u8(0),
            res0 + 0x5a: u8(0), res0 + 0x54: u16(1),
            # shape 1: b0d=1 -> skips 5b80, flags=0x4 -> skips 4d90
            shps + 0x70: u64(res1), shps + 0x78: u32(0x04), shps + 0x7d: u8(1),
            res1 + 0x5a: u8(0), res1 + 0x54: u16(2),
            # shape 2: b5a=1 & b88=0 -> skips 5b80, flags=0x1f -> calls 4d90
            shps + 0xe0: u64(res2), shps + 0xe8: u32(0x1F), shps + 0xed: u8(0),
            res2 + 0x5a: u8(1), res2 + 0x54: u16(0),
        }
        h.run_both(0x0295fa40, x_in={0: mdl, 1: 3}, mem_init=mem,
                   stubs={0x02965b80: log_args(4), 0x02964d90: log_args(2)},
                   label=f"n{n_shps}")

    # 6. 0x02ad9020: ModelUnit::calcView (NEON 3x4->4x4 transpose + vtables + dirty bits!)
    unit = HEAP_BASE + 0x100
    vt_u = HEAP_BASE + 0x500
    views = HEAP_BASE + 0x1000
    mat_v = HEAP_BASE + 0x2000
    arr_168 = HEAP_BASE + 0x2400
    arr_170 = HEAP_BASE + 0x2500
    mat_objs = HEAP_BASE + 0x2600
    fn_2c8, fn_1e0, fn_b8 = STUB_BASE + 0x20, STUB_BASE + 0x24, STUB_BASE + 0x28
    def _st_95f8a0(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.rd(ctx.get_x(2), 0x40), ctx.get_x(3)))
    for a8_v, p10_v, b2e1 in ((0, 0, 0), (0x3, 0, 0x15), (0x1, 0x06490000, 0x22)):
        mem = {
            unit: u64(vt_u),
            vt_u + 0x2c8: u64(fn_2c8), vt_u + 0x1e0: u64(fn_1e0), vt_u + 0xb8: u64(fn_b8),
            unit + 0x10: u64(p10_v), unit + 0x38: u64(0x06480000),
            unit + 0xa8: u32(a8_v), unit + 0xaf: u8(1), unit + 0xba: u16(0x0C),
            unit + 0xf1: u8(1), unit + 0x118: u64(0x06470000), unit + 0x120: u64(0x06460000),
            unit + 0x168: u64(arr_168), unit + 0x170: u64(arr_170), unit + 0x180: u64(0x06450000),
            unit + 0x2e1: u8(b2e1), unit + 0x2e2: u8(7), unit + 0x2e5: u8(1),
            # 2 views (stride 0x3d8)
            views + 0x00: u16(10) + u16(0x2), views + 0x18 + 8: u64(mat_v),
            views + 0x3d8 + 0x00: u16(11) + u16(0x4), views + 0x3d8 + 0x18 + 8: u64(mat_v),
            mat_v: b"".join(u32(0x3F800000 + i * 0x10000) for i in range(12)),
            arr_168: u64(mat_objs) + u64(mat_objs + 0x400),
            arr_170: u8(0x03) + u8(0x01),
        }
        stubs = {
            0x0295f8a0: _st_95f8a0,
            fn_2c8: log_args(1),
            0x02aca9a0: log_args(7),
            fn_1e0: ret_const(2, n_args=1),
            0x02ae75c0: log_args(2),
            0x02b29e20: log_args(4),
            fn_b8: ret_const(2, n_args=1),
            0x029604d0: log_args(2),
        }
        h.run_both(0x02ad9020, x_in={0: unit, 1: 0x064A0000, 2: views, 3: 2},
                   mem_init=mem, check_ranges=[(unit + 0x2e0, 8), (arr_170, 4)],
                   stubs=stubs, label=f"a8_{a8_v}_p10_{int(p10_v!=0)}")

    # 7. 0x02adaa40: 2-insn ldrb w0, [x0, #0xf0]
    h.run_both(0x02adaa40, x_in={0: unit}, mem_init={unit + 0xf0: u8(0xA7)},
               check_x0=True, label="f0")

    # 8. 0x02957cd0: SkeletalAnimObj::Calculate (both branches + exact scalar quaternion rotation!)
    anim = HEAP_BASE + 0x100
    frm = HEAP_BASE + 0x200
    res_arr = HEAP_BASE + 0x1000
    bind_arr = HEAP_BASE + 0x1400
    ba_arr = HEAP_BASE + 0x1800
    base_data = HEAP_BASE + 0x2000
    quat_arr = HEAP_BASE + 0x2400
    def _st_anim(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.get_s_bits(0)))
        dst = ctx.get_x(1)
        # Irrational floats testing strict unfused fmul/fadd/fsub (-ffp-contract=off) 0-ULP!
        ctx.wr(dst + 0x10, f32(1.3141593) + f32(-2.7182817) + f32(0.57721566))
    for w3c, w38, cnt in ((1, 5, 3), (0, 5, 3), (6, 5, 3), (1, 5, 0)):
        mem = {
            anim + 0x08: u64(frm), frm: f32(12.5),
            anim + 0x30: u64(HEAP_BASE + 0x3000),
            anim + 0x38: u32(w38), anim + 0x3c: u32(w3c),
            anim + 0x48: u64(res_arr), anim + 0x58: u64(bind_arr),
            anim + 0x64: u16(cnt), anim + 0x70: u64(ba_arr), anim + 0x80: u64(quat_arr),
            # bone 0: bound, fl29=0x20 (quaternion rotate with irrational components!)
            bind_arr + 0: u32(0),
            ba_arr + 0 * 0x38 + 0x10: u64(base_data),
            ba_arr + 0 * 0x38 + 0x29: u8(0x20), ba_arr + 0 * 0x38 + 0x2e: u8(3), ba_arr + 0 * 0x38 + 0x2f: u8(1),
            base_data + 4: f32(0.5) + f32(-0.5) + f32(1.5),
            quat_arr + 0x00: f32(0.31415927) + f32(-0.41421356) + f32(0.51763809) + f32(0.68017274),
            # bone 1: skipped (bit 30 set)
            bind_arr + 4: u32(0x40000000),
            ba_arr + 1 * 0x38 + 0x2e: u8(2),
            # bone 2: bound, fl29=0x00 (no quat rot)
            bind_arr + 8: u32(0),
            ba_arr + 2 * 0x38 + 0x29: u8(0x1F), ba_arr + 2 * 0x38 + 0x2e: u8(4),
            quat_arr + 0x20: f32(0.0) + f32(0.0) + f32(0.0) + f32(1.0),
        }
        h.run_both(0x02957cd0, x_in={0: anim}, mem_init=mem,
                   check_ranges=[(res_arr, 0x90)],
                   stubs={0x02953910: _st_anim, 0x02953880: _st_anim},
                   label=f"c{w3c}_n{cnt}")
    print("  [PASS] Section A: Bone NEON Transpose + nvnBufferMap Strike (8 PCs)")


# ============================================================================
# SECTION B: Priority 2 — Layer3D Draw Monsters + PostFX + WorldField (14 PCs)
# ============================================================================

def test_section_b(h: Harness):
    # 9. 0x02af2580: ModelScene::drawReducedBufferXlu
    sc = HEAP_BASE + 0x100
    views = HEAP_BASE + 0x1000
    rb = HEAP_BASE + 0x2000
    rb_arr = HEAP_BASE + 0x3000
    def _st_8c70(ctx: StubCtx, addr: int):
        sp = ctx.get_sp()
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.rd(ctx.get_x(2), 16),
                        ctx.get_x(3), ctx.rd(ctx.get_x(4), 4), ctx.get_x(5), ctx.get_x(6),
                        ctx.get_x(7), ctx.rd(sp, 12)))
    for fl4, ok_beg in ((0, 1), (0x200000, 0), (0x600000, 1)):
        mem = {
            sc + 0x108: u32(2), sc + 0x110: u64(views), sc + 0x3468: u64(rb),
            views + 0x430 + 8: u8(1),
            rb + 8: u32(2), rb + 0x10: u64(rb_arr),
            rb_arr + 0x2558 + 4: u32(fl4),
        }
        h.run_both(0x02af2580, x_in={0: sc, 1: 0x06490000, 2: 1}, mem_init=mem,
                   stubs={0x02b004d0: ret_const(ok_beg, 4), 0x02b08c70: _st_8c70, 0x02b00500: log_args(3)},
                   label=f"fl{fl4:x}_b{ok_beg}")

    # 10. 0x02b004d0 & 12. 0x02b00500
    obj = HEAP_BASE + 0x100
    view = HEAP_BASE + 0x400
    h.run_both(0x02b004d0, x_in={0: obj, 1: 0x06410000, 2: view, 3: 3},
               mem_init={obj + 0x248: u64(0x06420000), view + 8: u8(5)},
               stubs={0x02b47990: ret_const(1, 4)}, check_x0_w=True, label="thunk_beg")
    h.run_both(0x02b00500, x_in={0: obj, 1: 0x06410000, 2: view},
               mem_init={obj + 0x248: u64(0x06420000), view + 8: u8(5)},
               stubs={0x02b481f0: log_args(3)}, label="thunk_end")

    # 11. 0x02b08c70 (leaves 0x02adcf00 UNSTUBBED -> proves 0-ULP inline!)
    str_o = HEAP_BASE + 0x500
    msk_p = HEAP_BASE + 0x520
    def _st_ea80(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.rd(ctx.get_x(2), 0x50)))
    h.run_both(0x02b08c70,
               x_in={0: view, 1: 0x06410000, 2: str_o, 3: 1, 4: msk_p, 5: 2, 6: 3, 7: 4},
               mem_init={view + 0x3e8: u64(0x06450000), str_o + 8: u64(0x0397deab), msk_p: u32(0x1234)},
               stack_init={0: u32(0x40), 8: u32(0xFFFF)},
               stubs={0x02adea80: _st_ea80}, label="inline_02adcf00")

    # 13. 0x02b52f80: EffectMgr::hasGroupMaskA
    fx_mgr = HEAP_BASE + 0x100
    fx_sys = HEAP_BASE + 0x200
    g_arr = HEAP_BASE + 0x300
    em_arr = HEAP_BASE + 0x1000
    for mode in ("empty", "hit_g", "hit_tail", "miss"):
        mem = {fx_mgr + 0x18: u64(fx_sys), fx_sys + 0x1b0: u32(0 if mode == "empty" else 2),
               fx_sys + 0x1b8: u64(em_arr), g_arr: u32(2) + u32(5)}
        if mode == "hit_g":
            mem[em_arr + 0x300 + 5 * 4] = u32(0x100)
        elif mode == "hit_tail":
            mem[em_arr + 0x300 + 0xfc] = u32(0x100)
        h.run_both(0x02b52f80, x_in={0: fx_mgr, 1: g_arr, 2: 2, 3: 0x100},
                   mem_init=mem, check_x0_w=True, label=mode)

    # 14. 0x02b47990: ModelRenderBuffer::beginReducedBuffer
    slot_alloc = h.rd_clean64(0x042e70c0)
    rb = HEAP_BASE + 0x100
    rb_arr = HEAP_BASE + 0x1000
    def _st_8280(ctx: StubCtx, addr: int):
        sp = ctx.get_sp()
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.rd(ctx.get_x(2), 16),
                        ctx.get_x(3), ctx.get_x(4), ctx.get_x(5), ctx.get_x(6), ctx.get_x(7),
                        ctx.rd(sp, 0x11)))
        ctx.set_x(0, 0x06488888)
    for fl18, b1d, w3 in ((0x10, 0, 1), (0x1000, 0, 1), (0, 8, 0)):
        ent = rb_arr + 0x2558
        mem = {
            slot_alloc: u64(0x06470000),
            rb + 8: u32(2), rb + 0x10: u64(rb_arr), rb + 0x18: u32(fl18), rb + 0x1d: u8(b1d), rb + 0x2c: u32(0x2B),
            ent + 0xb50: f32(10.0) + f32(20.0) + f32(650.0) + f32(380.0),
            ent + 0x1cbc: u16(3), ent + 0x1cbe: u8(2),
        }
        stubs = {0x02a08280: _st_8280, 0x01667160: log_args(4), 0x029d9c00: log_args(2),
                 0x029a6140: log_args(2), 0x029a9960: log_args(3), 0x029d0c00: log_args(8, 1)}
        h.run_both(0x02b47990, x_in={0: rb, 1: 0x06490000, 2: 1, 3: w3},
                   mem_init=mem, check_ranges=[(ent + 0x1ba0, 0x150)],
                   stubs=stubs, check_x0_w=True, label=f"f{fl18:x}_d{b1d}")

    # 15. 0x02b481f0: ModelRenderBuffer::endReducedBuffer
    slot_shm = h.rd_clean64(0x0431a8b0)
    slot_freq = h.rd_clean64(0x042d1150)
    slot_8360 = h.rd_clean64(0x042e8360)
    slot_8368 = h.rd_clean64(0x042e8368)
    slot_bga = h.rd_clean64(0x042e7890)
    slot_de = h.rd_clean64(0x042e7898)
    fn_bga, fn_de = STUB_BASE + 0x30, STUB_BASE + 0x34
    shm = HEAP_BASE + 0x200
    sh_arr = HEAP_BASE + 0x300
    sh_obj = HEAP_BASE + 0x1200
    prog = HEAP_BASE + 0x1400
    s_locs = HEAP_BASE + 0x1600
    ctx_g = HEAP_BASE + 0x1700
    quad = HEAP_BASE + 0x1800
    def _st_sleep(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0)))
        ctx.wr(prog + 0x14, u32(0))
    for fl18, w27, lock_init, freq_val in (
        (0x10, 0, 0, 19200000),
        (0, 0, 0, 19200000),
        (0x800, 0x2000, 5, 19200000),
        (0x10000800, 0, 0x80000001, 19200000),
        (0x10000800, 0, 0x80000001, (-5000000000) & 0xFFFFFFFFFFFFFFFF),
    ):
        rb_arr = HEAP_BASE + 0x3000
        ent = rb_arr
        mem = {
            slot_shm: u64(shm), slot_freq: u64(freq_val), slot_alloc: u64(0x06470000),
            slot_8360: u64(HEAP_BASE + 0x2000), slot_8368: u64(quad),
            slot_bga: u64(fn_bga), slot_de: u64(fn_de),
            shm + 0x38: u32(8), shm + 0x40: u64(sh_arr),
            sh_arr + 0x640 + 8: u64(sh_obj),
            sh_obj + 0x18: u64(prog), sh_obj + 0x20: u32(5), sh_obj + 0x28: u64(prog - 4 * 0x190),
            prog + 0x14: u32(lock_init), prog + 0x60: u32(4), prog + 0x68: u64(s_locs),
            rb + 8: u32(1), rb + 0x10: u64(rb_arr), rb + 0x18: u32(fl18), rb + 0x1d: u8(0),
            ent + 8: u32(w27), ent + 0x1ba0: u64(0x06460000), ent + 0x1be0: u64(0x1111), ent + 0x1ce0: u64(0x2222),
            ctx_g + 0xc0: u64(0x06465000),
            quad + 0x460: u32(2), quad + 0x464: u32(4), quad + 0x480: u32(6),
        }
        def _st_6380(ctx: StubCtx, addr: int):
            ctx.log.append((addr, ctx.rd(ctx.get_x(0), 0x30), ctx.get_x(1)))
        stubs = {
            0x029d1360: log_args(1), 0x029a6140: log_args(2), 0x029a9960: log_args(3),
            0x029a62e0: log_args(0), 0x029a6380: _st_6380, 0x029d4d90: log_args(2),
            0x01660eb0: log_args(5), 0x029d5320: log_args(2), 0x029a2f90: _st_sleep,
            0x029d9dc0: log_args(5), 0x029db560: log_args(2),
            fn_bga: ret_const(0x06477777, 1), fn_de: log_args(5), 0x02a08b80: log_args(2),
        }
        h.run_both(0x02b481f0, x_in={0: rb, 1: ctx_g, 2: 0}, mem_init=mem,
                   check_ranges=[(prog + 0x14, 4), (ent + 0x1be0, 8)],
                   stubs=stubs, label=f"f{fl18:x}_l{lock_init:x}")

    # 16. 0x02b00000: ModelScene::drawOutlinePass (0x02ade800/0x02ade820 UNSTUBBED!)
    o_mgr = HEAP_BASE + 0x100
    cfg = HEAP_BASE + 0x200
    ol = HEAP_BASE + 0x300
    view = HEAP_BASE + 0x400
    rb = HEAP_BASE + 0x800
    rb_arr = HEAP_BASE + 0x1000
    for has_m, ol_st in ((0, 1), (1, 0), (1, 1)):
        mem = {
            o_mgr + 8: u64(cfg), o_mgr + 0x248: u64(rb), o_mgr + 0x14b8: u64(ol),
            cfg + 0x730: u8(1), ol + 0x18: u32(ol_st),
            view + 8: u8(0), view + 0x20 + 0x12 * 8: u64(0x06499999),
            rb + 8: u32(1), rb + 0x10: u64(rb_arr),
            rb_arr + 0x330: f32(1.0) + f32(2.0) + f32(1281.0) + f32(722.0),
        }
        stubs = {
            0x02b08c20: ret_const(has_m, 3), 0x02b3ec50: log_args(4), 0x02b3ecc0: log_args(3),
            0x02b08c70: _st_8c70, 0x02adf330: log_args(2), 0x02b3ede0: log_args(3),
            0x02b3ee30: ret_const(0x06488888, 2), 0x02b3ee10: log_args(2),
        }
        h.run_both(0x02b00000, x_in={0: o_mgr, 1: 0x06450000, 2: view}, mem_init=mem,
                   check_ranges=[(view + 0x20 + 0x12 * 8, 8), (view + 0x178 + 0x12 * 8, 8)],
                   stubs=stubs, label=f"m{has_m}_s{ol_st}")

    # 17. 0x02b08c20: ModelSceneView::hasDrawListMask
    dl = HEAP_BASE + 0x1000
    mp = HEAP_BASE + 0x200
    for lst, cnt, bits in ((0, 1, 4), (dl, 0, 4), (dl, 2, 0), (dl, 2, 4)):
        mem = {view + 0x3e8: u64(lst), mp: u32(4), dl + 0x40 + 0x1c: u32(bits), dl + 0x40 + 0x3c: u32(cnt)}
        h.run_both(0x02b08c20, x_in={0: view, 1: 1, 2: mp}, mem_init=mem, check_x0_w=True, label=f"c{cnt}_b{bits}")

    # 18. 0x029f9720: agl::pfx::Bloom::draw (0x029d7880 UNSTUBBED!)
    blm = HEAP_BASE + 0x100
    r_buf = HEAP_BASE + 0x2000
    cb_o = HEAP_BASE + 0x2100
    c5c0 = HEAP_BASE + 0x3000
    c5d0 = HEAP_BASE + 0x3800
    def _st_98b0(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.rd(ctx.get_x(2), 0x34)))
    for mode, td_fmt in ((0, 3), (0, 1), (1, 3), (2, 3)):
        mem = {
            blm + 8: u32(0xFF), blm + 0x18: u32(3), blm + 0x5b8: u32(2), blm + 0x5c0: u64(c5c0),
            blm + 0x5c8: u32(2), blm + 0x5d0: u64(c5d0), blm + 0x7d0: u32(mode), blm + 0x12d0: u8(1),
            c5d0 + 8: u64(0x06480000),
            r_buf + 0x20: u64(cb_o),
            cb_o + 0x38: u16(4), cb_o + 0x3a: u16(2), cb_o + 8 + 0x32: u16(6), cb_o + 8 + 0x3a: u16(td_fmt),
        }
        stubs = {0x029d1360: log_args(1), 0x029d9c00: log_args(2),
                 0x029f98b0: _st_98b0, 0x029fdb70: log_args(4, 2)}
        h.run_both(0x029f9720, x_in={0: blm, 1: 0x06410000, 2: 1, 3: r_buf, 4: 0x06420000, 5: 3, 6: 2},
                   q_in={0: f32_bits(0.75), 1: f32_bits(1.25)}, mem_init=mem, stubs=stubs, label=f"m{mode}_f{td_fmt}")

    # 19. 0x029f98b0: agl::pfx::Bloom::drawImpl_ (0x029d7880 UNSTUBBED, floor edge cases + mode 2/3!)
    arg_b = HEAP_BASE + 0x1800
    ctx25 = HEAP_BASE + 0x2800
    for mode8c0, s238_bits, b18, b78, b98 in (
        (2, f32_bits(1.5), 1, 1, 0),
        (3, f32_bits(-0.5), 1, 1, 1),
        (3, f32_bits(0.0), 1, 1, 1),
        (3, 0x7FC00000, 1, 1, 1),
        (3, f32_bits(0.5), 0, 1, 1),
    ):
        mem = {
            slot_alloc: u64(0x06470000),
            blm + 0x18: u32(1), blm + 0x5b8: u32(2), blm + 0x5c0: u64(c5c0),
            blm + 0x5c8: u32(2), blm + 0x5d0: u64(c5d0), blm + 0x8c0: u32(mode8c0),
            c5d0: u64(ctx25),
            c5c0 + 0x320: u64(0x06451000), c5c0 + 0x408: u64(0), c5c0 + 0x4f0: u64(0x06452000),
            ctx25 + 0x18: u8(b18), ctx25 + 0x38: u8(1), ctx25 + 0x58: u8(1),
            ctx25 + 0x78: u8(b78), ctx25 + 0x98: u8(b98), ctx25 + 0xb8: u8(0),
            ctx25 + 0x118: u8(1), ctx25 + 0x198: u8(0), ctx25 + 0x238: u32(s238_bits),
            ctx25 + 0x380: u32(0), ctx25 + 0x548: u64(0x1234),
            arg_b + 0x00: u32(0), arg_b + 0x08: u64(c5c0), arg_b + 0x10: u64(ctx25), arg_b + 0x18: u64(r_buf),
            r_buf + 0x20: u64(cb_o),
            cb_o + 0x38: u16(3), cb_o + 0x3a: u16(2), cb_o + 0xa0: u16(5), cb_o + 8 + 0x3a: u16(3), cb_o + 8 + 0x32: u16(4),
        }
        def _st_9f00(ctx: StubCtx, addr: int):
            ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.rd(ctx.get_x(3), 8), ctx.get_x(4), ctx.get_s_bits(0)))
        stubs = {
            0x029f9370: log_args(6), 0x029f9d50: log_args(3), 0x029fa3d0: log_args(3),
            0x029a9880: log_args(2), 0x029a6140: log_args(2), 0x029a9960: log_args(3),
            0x029a62e0: log_args(0), 0x029a6380: log_args(2), 0x02a09f00: _st_9f00,
            0x029fb010: log_args(3), 0x02a08b80: log_args(2), 0x029fb410: log_args(3),
        }
        h.run_both(0x029f98b0, x_in={0: blm, 1: 0x06410000, 2: arg_b}, mem_init=mem,
                   check_ranges=[(arg_b, 8), (c5c0 + 0x320, 8), (c5c0 + 0x4f0, 8)],
                   stubs=stubs, label=f"m{mode8c0}_s{s238_bits:x}")

    # 20. 0x02a09740: agl::utl::DevTools::drawTextureTexCoord (0x029d7880 UNSTUBBED, NEON matmul!)
    td = HEAP_BASE + 0x100
    vp = HEAP_BASE + 0x200
    sc_p = HEAP_BASE + 0x240
    pos_p = HEAP_BASE + 0x250
    u_locs = HEAP_BASE + 0x300
    pm_buf = HEAP_BASE + 0x400
    def _st_1e10(ctx: StubCtx, addr: int):
        n = ctx.get_x(2)
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), n, ctx.rd(ctx.get_x(3), n * 4)))
    for lock_v, u_inv in ((0, 0), (3, 1)):
        mem = {
            slot_freq: u64(19200000), slot_8360: u64(HEAP_BASE + 0x2000), slot_8368: u64(quad),
            slot_bga: u64(fn_bga), slot_de: u64(fn_de),
            td + 0x30: u16(128), td + 0x32: u16(64), td + 0x3a: u16(3),
            vp + 8: f32(0.0) + f32(10.0) + f32(640.0) + f32(370.0),
            sc_p: f32(1.5) + f32(0.75), pos_p: f32(25.0) + f32(-12.5),
            prog + 0x14: u32(lock_v), prog + 0x30: u32(2), prog + 0x38: u64(u_locs), prog + 0x68: u64(s_locs),
            u_locs: u32(0xFFFFFFFF if u_inv else 1), u_locs + 0x18: u32(0xFFFFFFFF if u_inv else 2),
            pm_buf: b"".join(f32((i - 7) * 0.25) for i in range(16)),
            ctx_g + 0xc0: u64(0x06465000),
            quad + 0x1d8: u32(1), quad + 0x1dc: u32(5), quad + 0x1f8: u32(4),
        }
        stubs = {
            0x029d5320: log_args(2), 0x029a2f90: _st_sleep, 0x029d1e10: _st_1e10,
            0x029a7620: log_args(2, 2), 0x029a6c70: ret_const(pm_buf, 1),
            0x029d9dc0: log_args(5), 0x029db560: log_args(2),
            fn_bga: ret_const(0x06478888, 1), fn_de: log_args(5), 0x029a6c50: log_args(1),
        }
        h.run_both(0x02a09740, x_in={0: ctx_g, 1: prog, 2: td, 3: vp, 4: sc_p, 5: pos_p},
                   mem_init=mem, check_ranges=[(prog + 0x14, 4)], stubs=stubs, label=f"l{lock_v}_u{u_inv}")

    # 21. 0x016654f0: WorldField shadow/water draw pass
    slot_0780 = h.rd_clean64(0x042d0780)
    wf = HEAP_BASE + 0x100
    x280 = HEAP_BASE + 0x1000
    x25_o = HEAP_BASE + 0x1200
    vt_25 = HEAP_BASE + 0x1600
    view_o = HEAP_BASE + 0x2000
    v18_o = HEAP_BASE + 0x3000
    dl_in = HEAP_BASE + 0xA000
    dl_in_arr = HEAP_BASE + 0xA100
    dl_out = HEAP_BASE + 0xA200
    dl_out_arr = HEAP_BASE + 0xA300
    e0, e0_m, e0_r, e0_fl = HEAP_BASE + 0xA400, HEAP_BASE + 0xA480, HEAP_BASE + 0xA500, HEAP_BASE + 0xA580
    pos_b = HEAP_BASE + 0xA600
    pm_b = HEAP_BASE + 0xA700
    env_r = HEAP_BASE + 0xA800
    fn_f0 = STUB_BASE + 0x40
    fn_cam = h.rd_clean64(h.rd_clean64(0x042d5cc8) + 0x30)
    def _st_cam(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.rd(ctx.get_x(0) + 0x38, 0x24)))
        ctx.wr(ctx.get_x(1), b"".join(f32(0.1 * (k + 1) * (-1 if k & 1 else 1)) for k in range(12)))
    mem = {
        slot_0780: u64(0x06460000),
        wf + 0x280: u64(x280), wf + 0x6f8: u64(dl_out),
        x280 + 8: u64(x25_o),
        x25_o + 0x1c8: u64(vt_25), x25_o + 0x190: u64(vt_25),
        vt_25 + 0xf0: u64(fn_f0),
        view_o + 0x18: u64(v18_o), view_o + 0x3e8: u64(dl_in),
        dl_in + 0x28: u64(dl_in_arr), dl_in + 0x3c: u32(1),
        dl_in_arr: u64(e0),
        e0: u64(e0_m), e0 + 0xa: u8(0x80), e0_m + 8: u64(0x06455555), e0_m + 0x16: u16(2),
        e0_r + 0x10: u64(e0_fl), e0_fl + 8: u32(0),
        dl_out + 0x30: u64(dl_out_arr), dl_out + 0x3c: u32(0),
        pos_b: f32(32.0) + f32(16.0) + f32(24.0),
        pm_b: b"".join(f32(0.25 * (k - 5)) for k in range(16)),
    }
    stubs = {
        0x02ae3d80: log_args(1), 0x0175e250: ret_const(e0_r, 1), 0x02ae3d90: log_args(1),
        fn_f0: ret_const(pos_b, 1), fn_cam: _st_cam,
        0x029a75a0: log_args(1, 6), 0x029a6c70: ret_const(pm_b, 1),
        0x01795ae0: ret_const(env_r, 2), 0x029a6c50: log_args(1), 0x029a4dd0: log_args(1),
        0x01665ae0: log_args(2), 0x01665d60: log_args(2),
    }
    h.run_both(0x016654f0, x_in={0: wf, 1: 0x06490000, 3: view_o}, mem_init=mem,
               check_ranges=[(dl_out + 0x3c, 4), (dl_out_arr, 8), (wf + 0x700, 0x80),
                             (env_r + 0x59c, 0x40), (v18_o + 0x6590, 0x30), (v18_o + 0x69a0, 0x30)],
               stubs=stubs, label="full")

    # 22. 0x0166c2a0: WorldField reflection/minimap matrix update
    slot_ba8 = h.rd_clean64(0x042d1ba8)
    wf2 = HEAP_BASE + 0x100
    env2 = HEAP_BASE + 0x1000
    mat_f20 = HEAP_BASE + 0x2000
    p8_o = HEAP_BASE + 0x2200
    p8_c = HEAP_BASE + 0x2400
    vt_p8 = HEAP_BASE + 0x2800
    fl_b = HEAP_BASE + 0x2900
    fn_p8 = STUB_BASE + 0x44
    def _st_b0a0(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0)))
        ctx.wr(ctx.get_x(1), f32(-10.0) + f32(0.0) + f32(-20.0))
    def _st_b0b0(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0)))
        ctx.wr(ctx.get_x(1), f32(190.0) + f32(0.0) + f32(180.0))
    def _st_retf(val):
        def fn(ctx: StubCtx, addr: int):
            ctx.log.append((addr,))
            ctx.set_s(0, val)
        return fn
    for has_env in (0, 1):
        mem = {
            slot_0780: u64(0x06460000), slot_ba8: u64(0x06461000),
            wf2 + 8: u64(p8_o), wf2 + 0x480: u64(0x06477000),
            wf2 + 0x930: b"".join(f32(0.125 * (k + 1)) for k in range(16)),
            p8_o + 8: u64(p8_c), p8_c + 0x158: u64(vt_p8), vt_p8 + 0xf0: u64(fn_p8), fl_b: u8(1),
            mat_f20: b"".join(f32(0.3 * (k - 4)) for k in range(16)),
            pm_b: b"".join(f32(0.2 * (k - 6)) for k in range(16)),
        }
        stubs = {
            0x01795ae0: ret_const(env2 if has_env else 0, 2),
            0x01795f20: ret_const(mat_f20, 0),
            0x01565070: ret_const(0x06462000, 2),
            0x014db0a0: _st_b0a0, 0x014db0b0: _st_b0b0,
            0x0152b420: _st_retf(1.25), 0x0152b430: _st_retf(1.5), 0x01567f30: _st_retf(0.5),
            fn_cam: _st_cam, 0x029a75a0: log_args(1, 6), 0x029a6c70: ret_const(pm_b, 1),
            0x029a6c50: log_args(1), 0x029a4dd0: log_args(1),
            fn_p8: ret_const(fl_b, 1), 0x02ab8640: log_args(1),
        }
        h.run_both(0x0166c2a0, x_in={0: wf2}, mem_init=mem,
                   check_ranges=[(env2 + 0x4c0, 0x30), (env2 + 0x720, 0x30)],
                   stubs=stubs, label=f"env{has_env}")
    print("  [PASS] Section B: Layer3D Draw Monsters + PostFX + WorldField (14 PCs)")


# ============================================================================
# SECTION C: Priority 3 — Stage-0 Callees (7 PCs)
# ============================================================================

def test_section_c(h: Harness):
    slot_alloc = h.rd_clean64(0x042e70c0)

    # 23. 0x02a272f0: RenderDisplay::allocFrameBuffer_
    disp = HEAP_BASE + 0x100
    src_d = HEAP_BASE + 0x1000
    src_t78 = HEAP_BASE + 0x2000
    src_t80 = HEAP_BASE + 0x2100
    src_t518 = HEAP_BASE + 0x2200
    def _st_7540(ctx: StubCtx, addr: int):
        sp = ctx.get_sp()
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3),
                        ctx.get_x(4), ctx.get_x(5), ctx.get_x(6), ctx.get_x(7), ctx.rd(sp, 9)))
    def _st_8b00(ctx: StubCtx, addr: int):
        sp = ctx.get_sp()
        out7 = ctx.get_x(7)
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(2), ctx.rd(ctx.get_x(2), 16),
                        ctx.get_x(3), ctx.get_x(4), ctx.get_x(5), ctx.get_x(6), out7 != 0, ctx.rd(sp, 0x11)))
        if out7:
            ctx.wr(out7, u32(0x11) + u32(0x22) + u64(0x06480000) + u64(0x1000))
        ctx.set_x(0, 0x06477000)
    def _st_8180(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.rd(ctx.get_x(1), 16)))
    def _st_8af0(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.rd(ctx.get_x(1), 0x18), ctx.get_x(2)))
    for w1, has_src, w4, w6, w7 in (
        (0, 0, 1, 2, 1),
        (2, 0, 1, 2, 0),
        (-1, 0, 0xFFFFFFFF, 2, 1),
        (0, 1, 1, 2, 1),
        (2, 1, 1, 0xFFFFFFFF, 0),
    ):
        mem = {
            slot_alloc: u64(0x06460000),
            disp + 0xc0: u8(1), disp + 0x160: u8(2),
            disp + 0x29c: u16(1), disp + 0x29e: u8(3),
            disp + 0x390: u32(1), disp + 0x394: u16(2), disp + 0x396: u8(4),
            disp + 0x694: u16(3), disp + 0x696: u8(5),
            disp + 0x6b8: f32(1280.0) + f32(720.0),
            disp + 0x710: u32(0x10),
            src_d + 0x78: u64(src_t78), src_d + 0x80: u64(src_t80),
            src_d + 0x518: u64(src_t518 if w1 == 2 else 0),
            src_d + 0x2a8: u32(5) + u32(6) + u64(0x700) + u64(0x800),
            src_d + 0x3a0: u32(7) + u32(8) + u64(0x900) + u64(0xA00),
            src_t78: u32(1) + u32(2) + u64(3) + u64(4),
            src_t80: u32(5) + u32(6) + u64(7) + u64(8),
            src_t518: u32(9) + u32(10) + u64(11) + u64(12),
        }
        stubs = {
            0x029d7540: _st_7540, 0x02a08b00: _st_8b00, 0x029d8180: _st_8180,
            0x029d8af0: _st_8af0, 0x01667160: log_args(4), 0x016636f0: log_args(4),
        }
        h.run_both(0x02a272f0,
                   x_in={0: disp, 1: w1 & 0xFFFFFFFF, 2: src_d if has_src else 0,
                         3: 0x10, 4: w4, 5: 0x20, 6: w6, 7: w7},
                   mem_init=mem, stack_init={0: u8(1)},
                   check_ranges=[(disp + 0x30, 8), (disp + 0x70, 0x18), (disp + 0x2a8, 0x18),
                                 (disp + 0x390, 0x28), (disp + 0x710, 4)],
                   stubs=stubs, label=f"w1_{w1}_s{has_src}")

    # 24. 0x02a27210: RenderDisplay::prepare_
    for fl, w1 in ((0, 0), (0x200, 1), (0x240, 0)):
        mem = {disp + 0x710: u32(fl), disp + 0x718: u32(77), disp + 0xc28: u32(99)}
        h.run_both(0x02a27210, x_in={0: disp, 1: w1}, mem_init=mem,
                   check_ranges=[(disp + 0x710, 0xc), (disp + 0xc28, 4)],
                   stubs={0x02a270b0: log_args(3)}, label=f"f{fl:x}_w{w1}")

    # 25. 0x02a26ce0: RenderDisplay::freeFrameBuffer_
    for fl in (0, 4):
        mem = {
            slot_alloc: u64(0x06460000),
            disp + 0x710: u32(fl | 0x10),
            disp + 0x78: u64(0x06410000), disp + 0x80: u64(0), disp + 0x518: u64(0x06420000),
        }
        h.run_both(0x02a26ce0, x_in={0: disp}, mem_init=mem,
                   check_ranges=[(disp + 0x78, 0x10), (disp + 0x518, 8), (disp + 0x710, 4)],
                   stubs={0x02a08b80: log_args(2)}, label=f"fl{fl}")

    # 26. 0x02a43d50: DynamicResolution::calc_ (disabled, cnt<=2, cnt=3, cnt=5 ring wrap + float!)
    drs = HEAP_BASE + 0x100
    q0, q1, q2 = HEAP_BASE + 0x400, HEAP_BASE + 0x500, HEAP_BASE + 0x600
    ring = HEAP_BASE + 0x1000
    def _st_40e0(ctx: StubCtx, addr: int):
        v = ctx.get_x(0)
        ctx.log.append((addr, v))
        ctx.set_x(0, 0x1_5000_0000 if v == 0x2222 else 0x1_0000_1234)
    for en, fb8, cnt, cap, hd in (
        (0, 3, 0, 8, 0),
        (1, 3, 0, 8, 0),
        (1, 1, 2, 2, 1),
        (1, 3, 3, 8, 0),
        (1, 3, 5, 6, 4),
        (1, 3, 6, 6, 0),
    ):
        mem = {
            drs + 0x48: u32(en), drs + 0x4c: u32(2), drs + 0x50: u32(1),
            drs + 0x58: u64(q0), drs + 0x60: u64(q1), drs + 0x68: u64(q2),
            drs + 0x08 + 0x04: f32(35.0),
            drs + 0x08 + 0x08: u64(ring), drs + 0x08 + 0x10: u32(cap),
            drs + 0x08 + 0x14: u32(hd), drs + 0x08 + 0x18: u32(cnt),
            q0 + 0x28: u64(0x1111), q0 + 0x40: u64(0x2222), q0 + 0xb8: u32(fb8),
        }
        for k in range(8):
            mem[ring + k * 0x18] = b"".join(f32(10.0 + k * 2.5 + j * 0.5) for j in range(6))
        h.run_both(0x02a43d50, x_in={0: drs}, mem_init=mem,
                   check_ranges=[(drs, 0x70), (q0 + 0xb8, 4), (ring, 8 * 0x18)],
                   stubs={0x02a440e0: _st_40e0}, label=f"e{en}_c{cnt}_h{hd}")

    # 27. 0x02b52450: SystemTask::calcEffect_ (mode==2 early out, active+zero+group 0x3f + flags!)
    st = HEAP_BASE + 0x100
    fx = HEAP_BASE + 0x4000
    em = HEAP_BASE + 0x8000
    for mode, tls_v, b2be8 in ((2, 1, 0), (0, 2, 0), (1, 0, 1)):
        mem = {
            st + 0x18: u64(fx), st + 0x398: u32(mode),
            st + 0x3dc: u32(0x00000005), st + 0x3e0: u32(0x80000000),
            st + 0x3e4: u32(0x00000007), st + 0x3e8: u32(0x80000000),
            st + 0x3ec: u32(0x00000004), st + 0x3f0: u32(0),
            st + 0x3f4 + 0 * 4: f32(1.0), st + 0x3f4 + 2 * 4: f32(2.5), st + 0x3f4 + 0x3f * 4: f32(0.5),
            st + 0x18f8: u64(100), st + 0x1900: u64(200), st + 0x1908: u64(300),
            fx + 0x1b0: u32(2), fx + 0x1b8: u64(em), fx + 0x1b30: u64(0x06499000), fx + 0x2be8: u8(b2be8),
            em + 0x100 + 0 * 4: u32(0x00000401), # hits both bit 2 (0x400) and bit 1 (0x01)
            em + 0x100 + 0x300 + 2 * 4: u32(0x00000800), # hits bit 2 only
        }
        def _st_tick(ctx: StubCtx, addr: int):
            val = 1000 + 55 * (len(ctx.log) + 1)
            ctx.log.append((addr,))
            ctx.set_x(0, val)
        stubs = {
            0x0320e5c0: ret_const(tls_v, 1),
            0x0320e5e0: ret_const(1, 0),
            0x0320e420: _st_tick,
            0x028f0430: log_args(4, 1),
        }
        h.run_both(0x02b52450, x_in={0: st}, mem_init=mem,
                   check_ranges=[(st + 0x53c, 0x100), (st + 0x18f8, 0x58)],
                   stubs=stubs, label=f"m{mode}_t{tls_v}_b{b2be8}")

    # 28. 0x02b51fe0: SystemTask::setEffectMode
    for w1, w2 in ((0, 0), (1, 1), (2, 1), (2, 0)):
        h.run_both(0x02b51fe0, x_in={0: st, 1: w1, 2: w2},
                   mem_init={st + 0x18: u64(fx)}, check_ranges=[(st + 0x398, 4)],
                   stubs={0x028efe90: log_args(1), 0x028f0c20: log_args(1)}, label=f"m{w1}_f{w2}")

    # 29. 0x029ca8a0: TextureData::flushGPU
    slot_ad8 = h.rd_clean64(0x042e7ad8)
    slot_end = h.rd_clean64(0x04318730)
    slot_sub = h.rd_clean64(0x04317e78)
    slot_fls = h.rd_clean64(0x04317e88)
    slot_beg = h.rd_clean64(0x04318728)
    fn_end, fn_sub, fn_fls, fn_beg = STUB_BASE + 0x50, STUB_BASE + 0x54, STUB_BASE + 0x58, STUB_BASE + 0x5C
    g_obj = HEAP_BASE + 0x200
    def _st_36e0(ctx: StubCtx, addr: int):
        ctx.log.append((addr,))
        ctx.wr(ctx.get_x(0) + 0xc0, u64(0x06455000)) # sp+8+0xc0 == sp+0xc8!
    def _st_sub(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.rd(ctx.get_x(2), 8)))
    mem = {
        slot_ad8: u64(g_obj), g_obj + 0x38: u64(0x06466000),
        slot_end: u64(fn_end), slot_sub: u64(fn_sub), slot_fls: u64(fn_fls), slot_beg: u64(fn_beg),
    }
    stubs = {
        0x029c3350: log_args(0), 0x029c36e0: _st_36e0,
        0x029a25a0: log_args(1), 0x029a25c0: log_args(1),
        fn_end: ret_const(0x1122334455667788, 1), fn_sub: _st_sub,
        fn_fls: log_args(1), 0x02980120: log_args(1), fn_beg: log_args(1), 0x029c33f0: log_args(0),
    }
    h.run_both(0x029ca8a0, x_in={0: HEAP_BASE + 0x100}, mem_init=mem, stubs=stubs, label="flush")
    print("  [PASS] Section C: Stage-0 Callees (7 PCs)")


# ============================================================================
# SECTION D: Priority 3 — Job #2 Top COLD Callees (24 PCs)
# ============================================================================

def test_section_d(h: Harness):
    # 30. 0x029e81c0: LightPrePass::updateView
    lp = HEAP_BASE + 0x100
    v_arr = HEAP_BASE + 0x1000
    m_v = HEAP_BASE + 0x2000
    m_p = HEAP_BASE + 0x2100
    o_arr = HEAP_BASE + 0x2200
    o0, o0_vt = HEAP_BASE + 0x2300, HEAP_BASE + 0x2400
    fn_68 = STUB_BASE + 0x60
    def _st_8f00(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1)))
        ctx.wr(ctx.get_x(0), b"".join(f32(k * 0.5) for k in range(12)))
    def _st_fn68(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.rd(ctx.get_x(1), 0xa0), ctx.get_x(2)))
    mem = {
        lp + 0x268: u32(1), lp + 0x270: u64(o_arr), lp + 0x278: u32(2), lp + 0x280: u64(v_arr),
        o_arr: u64(o0), o0: u64(o0_vt), o0_vt + 0x68: u64(fn_68),
        m_v: b"".join(f32(1.0 + k * 0.25) for k in range(12)),
        m_p: b"".join(f32(0.5 + k * 0.125) for k in range(16)),
    }
    h.run_both(0x029e81c0, x_in={0: lp, 1: m_v, 2: m_p, 3: 1}, mem_init=mem,
               check_ranges=[(v_arr + 0xc0, 0xb0)],
               stubs={0x01058f00: _st_8f00, fn_68: _st_fn68}, label="full")

    # 31. 0x02b24990: ModelSceneShadow::calcView
    sh = HEAP_BASE + 0x100
    cfg = HEAP_BASE + 0x2000
    vw = HEAP_BASE + 0x3000
    v18 = HEAP_BASE + 0x3400
    l_arr = HEAP_BASE + 0x4000
    p440 = HEAP_BASE + 0x5000
    p430 = HEAP_BASE + 0x5800
    for f5f0 in (0, 1):
        mem = {
            sh + 8: u64(cfg), sh + 0x430: u64(p430), sh + 0x43c: u8(1), sh + 0x440: u64(p440),
            sh + 0x1618: u32(2), sh + 0x1620: u64(l_arr),
            cfg + 0x510: u8(1), cfg + 0x5f0: u8(f5f0),
            p440 + 0x6b8: u64(0x111), p430 + 0x468: u8(1),
            l_arr + 0x468: u64(0), l_arr + 0x7e8 + 0x468: u64(0x999),
            vw + 8: u8(2), vw + 0x18: u64(v18), vw + 0x3c8: u8(4), vw + 0x3d0: u64(0x06480000),
            v18 + 0x140: f32(0.1) + f32(100.0) + f32(0.5) + f32(1.5), v18 + 0x154: f32(0.75),
        }
        stubs = {0x02b24a80: log_args(2), 0x02b24c40: log_args(2),
                 0x02a25050: ret_const(0x06481000, 1), 0x02aaa670: log_args(5, 4)}
        h.run_both(0x02b24990, x_in={0: sh, 1: vw}, mem_init=mem,
                   check_ranges=[(vw + 0x50, 8)], stubs=stubs, label=f"f{f5f0}")

    # 32. 0x02afa4a0: collectViewBucketMask
    sc = HEAP_BASE + 0x100
    arr = HEAP_BASE + 0x1000
    for flags in (0, 0x7F):
        ent = arr + 0x3d8
        mem = {sc + 0x120: u32(2), sc + 0x128: u64(arr)}
        pairs = [(0x214, 0x1f8), (0x254, 0x238), (0x294, 0x278),
                 (0x2d4, 0x2b8), (0x314, 0x2f8), (0x35c, 0x340), (0x39c, 0x380)]
        for i, (co, mo) in enumerate(pairs):
            mem[ent + co] = u32(1 if (flags & (1 << i)) else 0)
            mem[ent + mo] = u32(1 << (i + 2))
        h.run_both(0x02afa4a0, x_in={0: sc, 1: 1}, mem_init=mem, check_x0_w=True, label=f"fl{flags:x}")

    # 33. 0x029e7ed0: LightPrePass::calcGlobal
    a30 = HEAP_BASE + 0x1000
    a270 = HEAP_BASE + 0x1200
    l0, l1 = HEAP_BASE + 0x1400, HEAP_BASE + 0x1500
    for dirty in (0, 1):
        mem = {
            lp + 0x28: u32(2), lp + 0x30: u64(a30), lp + 0x260: u32(dirty),
            lp + 0x268: u32(1), lp + 0x26c: u32(4), lp + 0x270: u64(a270),
            a30: u64(l0) + u64(l1), a270: u64(l0),
            l0 + 0x58: u8(1), l1 + 0x58: u8(0),
        }
        h.run_both(0x029e7ed0, x_in={0: lp}, mem_init=mem,
                   check_ranges=[(lp + 0x260, 0xc), (a270, 0x10)],
                   stubs={0x029e70d0: log_args(1), 0x02a0d700: log_args(1)}, label=f"d{dirty}")

    # 34. 0x02b21b10
    o = HEAP_BASE + 0x100
    for en in (0, 1):
        mem = {o + 8: u64(cfg), o + 0x2a0: u64(0x06410000), o + 0x2b0: u64(0x06420000 if en else 0),
               o + 0x2b8: u64(0x06430000), cfg + 0x930: u8(en), cfg + 0x8f0: u8(en)}
        h.run_both(0x02b21b10, x_in={0: o}, mem_init=mem,
                   stubs={0x02a9c1e0: log_args(1), 0x02a98930: log_args(1), 0x02a95570: log_args(1)}, label=f"e{en}")

    # 35. 0x02b1d4e0
    for en in (0, 1):
        mem = {o + 8: u64(cfg), o + 0x440: u64(0x06410000 if en else 0), cfg + 0x5d0: u8(1),
               vw + 8: u8(3), vw + 0x18: u64(v18),
               v18 + 0x140: f32(1.0) + f32(2.0) + f32(3.0) + f32(4.0)}
        h.run_both(0x02b1d4e0, x_in={0: o, 1: vw}, mem_init=mem,
                   stubs={0x02a2ecd0: log_args(5, 4)}, label=f"e{en}")

    # 36. 0x02b190d0
    p290 = HEAP_BASE + 0x600
    for en in (0, 1):
        mem = {o + 8: u64(cfg), o + 0x290: u64(p290), o + 0x298: u64(0x06410000),
               o + 0x2a0: u64(0x06420000), o + 0x2a8: u64(0x06430000), o + 0x2b8: u64(0x06440000),
               p290 + 0x468: u8(en), cfg + 0x610: u8(en), cfg + 0x630: u8(en),
               cfg + 0x14a0: u8(en), cfg + 0x1580: u8(en)}
        h.run_both(0x02b190d0, x_in={0: o}, mem_init=mem,
                   stubs={0x02a7b100: log_args(1), 0x02a7a0b0: log_args(1),
                          0x02a85ee0: log_args(1), 0x02a84e10: log_args(1)}, label=f"e{en}")

    # 37. 0x02b1e980 (leaves 0x02a25090 UNSTUBBED -> proves 0-ULP inline!)
    cam = HEAP_BASE + 0x1200
    pm_b = HEAP_BASE + 0x1500
    c_ret = HEAP_BASE + 0x1600
    def _st_d1b0(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.rd(ctx.get_x(2), 0x40), ctx.rd(ctx.get_x(3), 0x30)))
    for en in (0, 1):
        mem = {
            o + 8: u64(cfg), o + 0x430: u64(p430), cfg + 0x490: u8(en), p430 + 0x218: u8(1),
            vw + 8: u8(1), vw + 0x3d0: u64(cam),
            cam + 0x80: u64(0x06488000), cam + 0x8a: u16(0),
            pm_b: b"".join(f32(k * 0.5) for k in range(16)),
            c_ret + 8: b"".join(f32(k * 0.25) for k in range(12)),
        }
        stubs = {0x029a6c70: ret_const(pm_b, 1), 0x02a25050: ret_const(c_ret, 1), 0x02acd1b0: _st_d1b0}
        h.run_both(0x02b1e980, x_in={0: o, 1: vw}, mem_init=mem, stubs=stubs, label=f"e{en}")

    # 38. 0x02b1cd80
    src658, dst668 = HEAP_BASE + 0x1000, HEAP_BASE + 0x1100
    for n in (0, 3):
        mem = {
            o + 8: u64(cfg), o + 0x418: u64(0x06410000), o + 0x430: u64(p430),
            o + 0x650: u32(n), o + 0x658: u64(src658), o + 0x660: u32(1), o + 0x668: u64(dst668),
            src658: u64(0x111) + u64(0x222) + u64(0x333),
            cfg + 0x490: u8(1), cfg + 0x530: u8(1), p430 + 0x218: u8(1),
        }
        h.run_both(0x02b1cd80, x_in={0: o}, mem_init=mem,
                   check_ranges=[(o + 0x660, 4), (dst668, 0x28)],
                   stubs={0x02acd1a0: log_args(1), 0x02b20570: log_args(1)}, label=f"n{n}")

    # 39. 0x02b53020: EffectMgr::hasGroupMaskB
    g_arr = HEAP_BASE + 0x300
    for mode in ("hit_g", "hit_tail", "miss"):
        mem = {g_arr: u32(0) + u32(2)}
        if mode == "hit_g":
            mem[o + 2 * 0x50 + 0x53e] = u16(0x10)
        elif mode == "hit_tail":
            mem[o + 0x18f0] = u16(0x10)
        h.run_both(0x02b53020, x_in={0: o, 1: g_arr, 2: 2, 3: 0x10}, mem_init=mem, check_x0_w=True, label=mode)

    # 40. 0x02b21c40 & 45. 0x02b21bd0
    p288 = HEAP_BASE + 0x800
    for en in (0, 1):
        mem = {o + 8: u64(cfg), o + 0x280: u8(0 if en else 1), o + 0x288: u64(p288), o + 0x2c0: u64(0x06430000),
               cfg + 0x8b0: u8(en), cfg + 0x950: u8(en), p288 + 8: u32(0xFF), p288 + 0x7d8: u8(1),
               vw + 8: u8(2)}
        h.run_both(0x02b21c40, x_in={0: o, 1: vw}, mem_init=mem,
                   stubs={0x02a69790: log_args(2), 0x02a93a30: log_args(2)}, label=f"e{en}")
        h.run_both(0x02b21bd0, x_in={0: o}, mem_init=mem,
                   stubs={0x02a69780: log_args(1), 0x02a93a20: log_args(1)}, label=f"e{en}")

    # 41. 0x02b191c0
    for en in (0, 1):
        mem = {o + 8: u64(cfg), o + 0x288: u64(0x06410000), cfg + 0x850: u8(en),
               vw + 8: u8(4), vw + 0x18: u64(v18)}
        h.run_both(0x02b191c0, x_in={0: o, 1: vw}, mem_init=mem,
                   stubs={0x02a7cd60: log_args(4)}, label=f"e{en}")

    # 42. 0x02b19ce0
    for en in (0, 1):
        mem = {o + 8: u64(cfg), o + 0x280: u64(0x06410000), o + 0x288: u64(0x06420000), o + 0x2a8: u64(0x06430000),
               cfg + 0x610: u8(en), cfg + 0x850: u8(en), cfg + 0x910: u8(en), cfg + 0x14a0: u8(en)}
        h.run_both(0x02b19ce0, x_in={0: o}, mem_init=mem,
                   stubs={0x02a62b40: log_args(1), 0x02a7d250: log_args(1), 0x02a7a260: log_args(1)}, label=f"e{en}")

    # 43. 0x02b1ef60
    for en in (0, 1):
        mem = {o + 8: u64(cfg), o + 0x428: u64(0x06410000), o + 0x430: u64(p430), o + 0x450: u64(0x06420000),
               cfg + 0x490: u8(en), cfg + 0x670: u8(en), cfg + 0x690: u8(en), p430 + 0x218: u8(1)}
        h.run_both(0x02b1ef60, x_in={0: o}, mem_init=mem,
                   stubs={0x02a8f6c0: log_args(1), 0x02a88870: log_args(1), 0x02acd1c0: log_args(1)}, label=f"e{en}")

    # 44. 0x02b1d520
    for en in (0, 1):
        mem = {o + 8: u64(cfg), o + 0x448: u64(0x06410000), o + 0x450: u64(0x06420000),
               cfg + 0x470: u8(en), cfg + 0x690: u8(en),
               vw + 8: u8(1), vw + 0x18: u64(v18), vw + 0x3c8: u8(4 if en else 0)}
        h.run_both(0x02b1d520, x_in={0: o, 1: vw}, mem_init=mem,
                   stubs={0x02a52940: log_args(1), 0x02a8f680: log_args(3)}, label=f"e{en}")

    # 46. 0x02b18c90
    for en in (0, 1):
        mem = {o + 8: u64(cfg), o + 0x280: u64(0x06410000), o + 0x2e0: u64(0x06420000 if en else 0),
               o + 0x2e8: u64(0x06430000), cfg + 0x910: u8(en)}
        h.run_both(0x02b18c90, x_in={0: o}, mem_init=mem,
                   stubs={0x02a62320: log_args(1), 0x02b18cf0: log_args(1), 0x02b18ee0: log_args(1)}, label=f"e{en}")

    # 47. 0x02b1e920
    for en in (0, 1):
        mem = {o + 8: u64(cfg), o + 0x428: u64(0x06410000), cfg + 0x670: u8(en),
               vw + 8: u8(5), vw + 0x18: u64(v18)}
        h.run_both(0x02b1e920, x_in={0: o, 1: vw}, mem_init=mem,
                   stubs={0x02a887b0: log_args(3)}, label=f"e{en}")

    # 48. 0x02b1d590
    for en in (0, 1):
        mem = {o + 8: u64(cfg), o + 0x440: u64(0x06410000), o + 0x448: u64(0x06420000),
               cfg + 0x470: u8(en), cfg + 0x5d0: u8(en)}
        h.run_both(0x02b1d590, x_in={0: o}, mem_init=mem,
                   stubs={0x02a53680: log_args(1), 0x02a2ed20: log_args(1)}, label=f"e{en}")

    # 49. 0x02b191f0
    for en in (0, 1):
        mem = {o + 8: u64(cfg), o + 0x280: u64(0x06410000), cfg + 0x910: u8(en),
               vw + 8: u8(2), vw + 0x18: u64(v18), vw + 0x3cb: u8(1),
               v18 + 0x410 + 0x140: f32(0.25) + f32(50.0) + f32(0.5) + f32(1.0)}
        h.run_both(0x02b191f0, x_in={0: o, 1: vw}, mem_init=mem,
                   stubs={0x02a62a80: log_args(5, 4)}, label=f"e{en}")

    # 50. 0x02b18c40
    for en in (0, 1):
        mem = {o + 8: u64(cfg), o + 0x288: u64(0x06410000), cfg + 0x850: u8(en),
               vw + 0x350: u64(0x06450000)}
        h.run_both(0x02b18c40, x_in={0: o, 1: vw}, mem_init=mem,
                   stubs={0x02b3fa80: log_args(3), 0x02a7cd50: log_args(1)}, label=f"e{en}")

    # 51. 0x02b49c30
    for en in (0, 1):
        h.run_both(0x02b49c30, x_in={0: o}, mem_init={o + 0x7b0: u8(en)},
                   stubs={0x02a53680: log_args(1), 0x02a536c0: log_args(4)}, label=f"e{en}")

    # 52. 0x02af9410: ModelJobQueue::dispatch (0x02a25050 is owned by t42_main_outside.c)
    jq = HEAP_BASE + 0x100
    jobs = HEAP_BASE + 0x1000
    for wm, w2, w4, w5, lim in (
        (0, 7, 10, 2, 16),
        (0x06490000, 5, 0, 2, 16),
        (0x06490000, 7, 14, 2, 16),
        (0x06490000, 3, 50, 2, 4),
    ):
        mem = {jq + 0xd0: u32(0), jq + 0xd8: u32(32), jq + 0xe0: u64(jobs), jq + 0xec: u16(lim)}
        h.run_both(0x02af9410, x_in={0: jq, 1: wm, 2: w2, 3: 9, 4: w4, 5: w5}, mem_init=mem,
                   check_ranges=[(jq + 0xd0, 4), (jobs, 0x30 * 16)],
                   stubs={0x029b6340: log_args(2), 0x029b6b90: log_args(6), 0x02af9640: log_args(5)},
                   label=f"wm{int(wm!=0)}_n{w4}_l{lim}")
    print("  [PASS] Section D: Job #2 Top COLD Callees (23 PCs)")


def test_section_e(h: Harness):
    """Section E: Wave I Eng 3 — Render/JQ Hot Leaf HLE & PlanarRefl Strike (22 PCs)."""
    # 53. 0x02ae0880: ViewEnv screen-size UBO update
    ve = HEAP_BASE + 0x100
    ve_arr = HEAP_BASE + 0x1000
    sz_a = HEAP_BASE + 0x3000
    sz_b = HEAP_BASE + 0x3020
    vt_ubo = HEAP_BASE + 0x3100
    fn_u20 = STUB_BASE + 0x700
    def _st_daa30(ctx, t):
        ctx.log.append((t, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
                        ctx.rd(ctx.get_x(3), 16), ctx.get_x(4), ctx.get_x(5)))
    for lbl, vidx, a, b in (
        ("normal_v0", 0, (1280.0, 720.0), (640.0, 360.0)),
        ("oob_v9", 9, (1920.0, 1080.0), (0.0, -5.0)),
        ("zero_neg_nan", 1, (0.0, -1.0), (float("nan"), 1.0)),
    ):
        mem = {
            ve + 0x10: u32(3), ve + 0x18: u64(ve_arr),
            sz_a: f32(a[0]) + f32(a[1]),
            sz_b: f32(b[0]) + f32(b[1]),
            vt_ubo + 0x20: u64(fn_u20),
        }
        for i in range(3):
            e = ve_arr + i * 0x410
            mem[e + 0x390] = u64(vt_ubo)
            mem[e + 0x3a0] = u64(0x06480000 + i * 0x100)
        h.run_both(0x02ae0880, x_in={0: ve, 1: vidx, 2: sz_a, 3: sz_b}, mem_init=mem,
                   stubs={fn_u20: ret_const(0x10, 1), 0x029daa30: _st_daa30}, label=lbl)

    # 54. 0x028f0120: nn::vfx::System::CalculateEmitterSet
    sys_fx = HEAP_BASE + 0x100
    bit_arr = HEAP_BASE + 0x3000
    st_arr = HEAP_BASE + 0x3200
    fl_arr = HEAP_BASE + 0x4000
    del_arr = HEAP_BASE + 0x5000
    eset = HEAP_BASE + 0x6000
    for lbl, s0, b1a, c18c, b1c, prev_del in (
        ("active_pos", 1.0, 1, 5, 1, []),
        ("active_zero_s0", 0.0, 0, 2, 1, []),
        ("dead_append", 0.5, 1, 0, 1, [HEAP_BASE + 0x6400]),
        ("dead_dup", 0.5, 1, 0, 1, [eset]),
        ("invalid_b1c0", 1.0, 1, 3, 0, []),
        ("dead_b1c0", 0.0, 1, 0, 0, []),
    ):
        mem = {
            sys_fx + 0x1b8: u64(fl_arr),
            sys_fx + 0x230: u64(bit_arr),
            sys_fx + 0xc38: u64(del_arr),
            sys_fx + 0xc40: u64(len(prev_del)),
            sys_fx + 0x15d0: u64(0x06491234),
            sys_fx + 0x16c8: u64(st_arr),
            bit_arr + 8: u64(0x10),
            eset + 0x1a: u8(b1a),
            eset + 0x1c: u8(b1c),
            eset + 0x24: u32(5),
            eset + 0x34: u32(7),
            eset + 0x44: u32(0x1100),
            eset + 0x48: u32(0x2200),
            eset + 0x18c: u32(c18c),
            eset + 0x190: u32(2), eset + 0x194: u32(3), eset + 0x198: u32(4),
            eset + 0x19c: u32(5), eset + 0x1a0: u32(6), eset + 0x1a4: u32(7),
            eset + 0x1a8: u32(8), eset + 0x1ac: u32(9), eset + 0x1b0: u32(10),
            eset + 0x1b4: u32(11), eset + 0x1b8: u32(12),
            eset + 0x1c0: u64(0x100000001), eset + 0x1c8: u64(0x200000002),
            eset + 0x240: u32(0x4400),
        }
        for i, ptr in enumerate(prev_del):
            mem[del_arr + i * 8] = u64(ptr)
        h.run_both(0x028f0120, x_in={0: sys_fx, 1: 1, 2: eset, 3: 1},
                   q_in={0: f32_bits(s0)}, mem_init=mem,
                   check_ranges=[(bit_arr, 0x20), (st_arr, 0x100), (fl_arr + 0x300, 0x300),
                                 (sys_fx + 0xc40, 8), (del_arr, 0x20), (eset + 0x34, 4)],
                   stubs={0x028d34a0: log_args(5, 1), 0x0320e990: log_args(1),
                          0x0320e9d0: log_args(1), 0x028dde80: log_args(1)},
                   check_x0_w=True, label=lbl)

    # 55. 0x028f0430: nn::vfx::System::CalculateGroup
    n1, n2 = HEAP_BASE + 0x2000, HEAP_BASE + 0x2400
    for lbl, en, head in (("off", 0, n1), ("empty", 1, 0), ("chain2", 1, n1)):
        mem = {
            sys_fx + 0x1d9: u8(en),
            sys_fx + 0x438 + 3 * 8: u64(head),
            n1 + 0x1e0: u64(n2), n2 + 0x1e0: u64(0),
        }
        h.run_both(0x028f0430, x_in={0: sys_fx, 1: 2, 2: 3, 3: 1},
                   q_in={0: f32_bits(0.75) | (0x12345678 << 32)}, mem_init=mem,
                   stubs={0x028f0120: log_args(4, 1)}, label=lbl)

    # 56. 0x02a24400: DrawMethod::comparePriority
    dm0, dm1 = HEAP_BASE + 0x100, HEAP_BASE + 0x200
    for a, b in ((10, 3), (3, 10), (7, 7)):
        h.run_both(0x02a24400, x_in={0: dm0, 1: dm1},
                   mem_init={dm0 + 0x34: u32(a), dm1 + 0x34: u32(b)},
                   check_x0_w=True, label=f"{a}_{b}")

    # 57. 0x02a27a90: RenderDisplay::pushLayer
    rd = HEAP_BASE + 0x100
    larr = HEAP_BASE + 0x1000
    for cnt, cap in ((0, 4), (3, 4), (4, 4)):
        h.run_both(0x02a27a90, x_in={0: rd, 1: 0x06477770},
                   mem_init={rd + 0x718: u32(cnt), rd + 0x71c: u32(cap), rd + 0x720: u64(larr)},
                   check_ranges=[(rd + 0x718, 8), (larr, 0x28)], label=f"c{cnt}_k{cap}")

    # 58. 0x02a2b8c0: RenderStep::sortDrawMethods (cocktail shaker sort)
    step = HEAP_BASE + 0x100
    marr = HEAP_BASE + 0x400
    for lbl, prios in (
        ("empty", []), ("one", [5]), ("sorted", [1, 2, 3, 4]),
        ("rev", [9, 7, 5, 3, 1]), ("mixed_dups", [5, 1, 5, 2, 9, 0, 2]),
    ):
        mem = {step + 8: u32(len(prios)), step + 0x10: u64(marr)}
        for i, p in enumerate(prios):
            obj = HEAP_BASE + 0x800 + i * 0x40
            mem[marr + i * 8] = u64(obj)
            mem[obj + 0x34] = u32(p)
        h.run_both(0x02a2b8c0, x_in={0: step}, mem_init=mem,
                   check_ranges=[(marr, max(8, len(prios) * 8))], label=lbl)

    # 59. 0x02a27b50: RenderDisplay::calc (flags + random heapsort)
    tls_slot_va = h.rd_clean64(0x042d2b68)
    rng_va = HEAP_BASE + 0x3000
    def _mk_rng():
        state = [0x12345678]
        def _fn(ctx, t):
            state[0] = (state[0] * 1103515245 + 12345) & 0xFFFFFFFF
            ctx.log.append((t, ctx.get_x(0), state[0]))
            ctx.set_x(0, state[0])
        return _fn
    for lbl, fl0, w1, w2, n_el in (
        ("no_sort", 0x189, 1, 1, 5),
        ("n1_sort", 0x002, 0, 1, 1),
        ("n2_sort", 0x002, 1, 0, 2),
        ("n7_sort", 0x002, 1, 1, 7),
    ):
        mem = {
            rd + 0x710: u32(fl0), rd + 0x718: u32(n_el), rd + 0x720: u64(larr),
            tls_slot_va: u32(11),
        }
        for i in range(n_el):
            mem[larr + i * 8] = u64(0x06460000 + i * 0x100)
        # Note: separate RNG generators per UC and C? No — run_both shares one stubs dict so
        # use deterministic memory-backed xorshift at rng_va so UC and C see identical sequences!
        def _st_rng(ctx, t):
            p = ctx.get_x(0)
            x, y, z, w = struct.unpack("<4I", ctx.rd(p, 16))
            v = (x ^ ((x << 11) & 0xFFFFFFFF)) & 0xFFFFFFFF
            v = (v ^ (v >> 8) ^ w ^ (w >> 19)) & 0xFFFFFFFF
            ctx.wr(p, struct.pack("<4I", y, z, w, v))
            ctx.set_x(0, v)
        mem[rng_va] = struct.pack("<4I", 123456789, 362436069, 521288629, 88675123)
        h.run_both(0x02a27b50, x_in={0: rd, 1: w1, 2: w2}, mem_init=mem,
                   check_ranges=[(rd + 0x710, 4), (larr, max(8, n_el * 8)), (rng_va, 16)],
                   stubs={0x0320e5c0: ret_const(rng_va, 1), 0x029aa0e0: _st_rng}, label=lbl)

    # 60. 0x02a25480: agl::lyr::Layer::calc (retail fast path + debug camera / projection paths)
    lyr = HEAP_BASE + 0x100
    vt_l = HEAP_BASE + 0x800
    disp = HEAP_BASE + 0x900
    steps = HEAP_BASE + 0x1200
    dbg = HEAP_BASE + 0x2400
    cam = HEAP_BASE + 0x3200
    prj = HEAP_BASE + 0x3400
    vt_c = HEAP_BASE + 0x3600
    vt_p = HEAP_BASE + 0x3700
    vt_d = HEAP_BASE + 0x3800
    fn_l38 = STUB_BASE + 0x710
    fn_l88 = STUB_BASE + 0x714
    fn_c0  = STUB_BASE + 0x718
    fn_c20 = STUB_BASE + 0x71c
    fn_p0  = STUB_BASE + 0x720
    fn_d18 = STUB_BASE + 0x724
    fn_d20 = STUB_BASE + 0x728
    g_cam_grd = h.rd_clean64(0x042e8ac0)
    g_p1_grd = h.rd_clean64(0x043198a0)
    g_p2_grd = h.rd_clean64(0x042e8ad8)
    g_nul = h.rd_clean64(0x042d0660)
    g_zero_v = h.rd_clean64(0x042d06b0)
    # 60a: Retail fast path (dbg==0), disabled / enabled / scaled / skip88 / null disp
    for lbl, h88, sc8e, r88, has_d in (
        ("retail_off", 0x00, 0, 0, True),
        ("retail_push", 0x03, 0, 0, True),
        ("retail_scaled", 0x03, 1, 0, True),
        ("retail_skip88", 0x03, 0, 1, True),
        ("retail_nodisp", 0x03, 0, 0, False),
    ):
        mem = {
            lyr: u64(vt_l),
            lyr + 0x30: f32(10.0) + f32(20.0) + f32(110.0) + f32(220.0),
            lyr + 0x40: u64(0x1122334455667788), lyr + 0x48: u32(0x99aabbcc),
            lyr + 0x88: u16(h88), lyr + 0x8e: u8(sc8e),
            lyr + 0xb0: u32(2), lyr + 0xb8: u64(steps),
            lyr + 0x1f8: u64(0),
            vt_l + 0x38: u64(fn_l38), vt_l + 0x88: u64(fn_l88),
            disp + 8: u8(2), disp + 0x718: u32(0), disp + 0x71c: u32(4),
            disp + 0x720: u64(HEAP_BASE + 0x1100),
        }
        h.run_both(0x02a25480, x_in={0: lyr, 1: disp if has_d else 0, 2: 0, 3: 1, 4: 0},
                   mem_init=mem,
                   check_ranges=[(lyr + 0x58, 0x20), (lyr + 0x92, 1), (disp + 0x718, 4)],
                   stubs={0x02a27810: log_args(2), 0x02a2b8c0: log_args(1), 0x02a27a90: log_args(2),
                          fn_l38: log_args(2), fn_l88: ret_const(r88, 1)},
                   label=lbl)

    # 60b: Debug camera + projection paths (dbg != 0)
    def _st_rng2(ctx, t):
        p = ctx.get_x(0)
        x, y, z, w = struct.unpack("<4I", ctx.rd(p, 16))
        v = (x ^ ((x << 11) & 0xFFFFFFFF)) & 0xFFFFFFFF
        v = (v ^ (v >> 8) ^ w ^ (w >> 19)) & 0xFFFFFFFF
        ctx.wr(p, struct.pack("<4I", y, z, w, v))
        ctx.set_x(0, v)
    for lbl, prj_branch, h8a, h8c in (
        ("dbg_cam_prj1", 1, 0x137, 0x07),
        ("dbg_cam_prj2", 2, 0x021, 0x07),
        ("dbg_cam_prj3", 3, 0x001, 0x03),
    ):
        mem = {
            lyr: u64(vt_l), lyr + 0x30: f32(0.0) + f32(0.0) + f32(100.0) + f32(80.0),
            lyr + 0x78: u64(cam), lyr + 0x80: u64(prj),
            lyr + 0x88: u16(0x024b), lyr + 0x8a: u16(h8a), lyr + 0x8c: u16(h8c),
            lyr + 0x94: u32(0x12), lyr + 0x1f8: u64(dbg),
            vt_l + 0x38: u64(fn_l38), vt_l + 0x88: u64(fn_l88),
            dbg + 0x00: u32(15), dbg + 0x08: u64(vt_d), dbg + 0x68: u64(vt_d),
            dbg + 0xa0: f32(1.0) + f32(2.0) + f32(3.0) + f32(0.5) + f32(1.0) + f32(1.5),
            dbg + 0xb8: f32(0.0) + f32(3.0) + f32(4.0),
            dbg + 0xd0: f32(10.0) + f32(20.0) + f32(30.0),
            dbg + 0xe8: f32(0.1) + f32(100.0) + f32(60.0) + f32(0.0) + f32(0.0) + f32(1.77),
            dbg + 0x370: f32(1.0) + f32(2.0) + f32(50.0) + f32(60.0),
            dbg + 0x388: f32(1.0) + f32(2.0) + f32(3.0) + f32(5.0) + f32(30.0) + f32(45.0),
            dbg + 0x3b0: u32(2), dbg + 0x3c0: f32(2.0),
            dbg + 0x3c8: u64(vt_d), dbg + 0x3d0: u64(HEAP_BASE + 0x3a00),
            HEAP_BASE + 0x3a00: b"A\x00",
            cam: u64(vt_c), vt_c: u64(fn_c0), vt_c + 0x20: u64(fn_c20),
            prj: u64(vt_p), vt_p: u64(fn_p0),
            vt_d + 0x18: u64(fn_d18), vt_d + 0x20: u64(fn_d20),
            g_cam_grd: u8(1), g_p1_grd: u8(1), g_p2_grd: u8(1),
            g_nul: u8(0), g_zero_v: f32(0.0) + f32(0.0) + f32(0.0),
            tls_slot_va: u32(7),
            rng_va: struct.pack("<4I", 111, 222, 333, 444),
        }
        p_call = [0]
        def _st_p0(ctx, t, br=prj_branch):
            p_call[0] += 1
            # First call checks prj1, second checks prj2
            ret = 1 if (p_call[0] % 2 == (1 if br == 1 else (0 if br == 2 else -1))) else 0
            ctx.log.append((t, ctx.get_x(0), ret))
            ctx.set_x(0, ret)
        def _st_p0_det(ctx, t, br=prj_branch):
            # Distinguish by x1 == [0x043198a8] vs [0x042e8ae0]
            x1 = ctx.get_x(1)
            r = 0
            if br == 1 and x1 == h.rd_clean64(0x043198a8): r = 1
            if br == 2 and x1 == h.rd_clean64(0x042e8ae0): r = 1
            ctx.log.append((t, ctx.get_x(0), x1, r))
            ctx.set_x(0, r)
        h.run_both(0x02a25480, x_in={0: lyr, 1: disp, 2: HEAP_BASE + 0x3b00, 3: 2, 4: 1},
                   mem_init=mem,
                   check_ranges=[(lyr + 0x30, 0x64), (dbg, 0x3b4), (cam, 0x60), (prj, 0xc0)],
                   stubs={
                       0x02a27810: log_args(2), 0x01012860: log_args(5), 0x02a3d980: log_args(2),
                       0x02a25200: log_args(4), 0x02a05b10: log_args(3),
                       0x0320e5c0: ret_const(rng_va, 1), 0x029aa0e0: _st_rng2,
                       0x0320e580: lambda ctx, t: ctx.set_s(0, math.sin(ctx.get_s(0))),
                       0x0320e590: lambda ctx, t: ctx.set_s(0, math.cos(ctx.get_s(0))),
                       0x029a71c0: log_args(1, 1),
                       0x029a7370: lambda ctx, t: (ctx.log.append((t, ctx.get_x(0))), ctx.set_s(0, 0.25)),
                       0x029a7380: lambda ctx, t: (ctx.log.append((t, ctx.get_x(0))), ctx.set_s(0, 50.0)),
                       0x029a7390: lambda ctx, t: (ctx.log.append((t, ctx.get_x(0))), ctx.set_s(0, 1.05)),
                       0x029a6c70: ret_const(HEAP_BASE + 0x3c00, 1),
                       0x029a7de0: log_args(3), 0x02a24880: log_args(2),
                       fn_l38: log_args(2), fn_l88: ret_const(0, 1),
                       fn_c0: ret_const(1, 2), fn_c20: log_args(2),
                       fn_p0: _st_p0_det, fn_d18: log_args(1), fn_d20: log_args(2),
                       0x02a27a90: log_args(2),
                   }, label=lbl)

    # 61. 0x02a62a80: agl::fx::LightShaft::calcView (test ccmp modes 0,1,2,3,4 + v0..v3)
    ls = HEAP_BASE + 0x100
    ls_arr = HEAP_BASE + 0x2400
    for en, mode, n in ((0, 2, 2), (1, 0, 2), (1, 1, 2), (1, 2, 2), (1, 3, 2), (1, 4, 2), (1, 2, 0)):
        mem = {
            ls + 0x20f0: u32(en), ls + 0x20f4: u32(mode),
            ls + 0xb98: u32(n), ls + 0xba0: u64(ls_arr),
            ls_arr: u64(0x06480000), ls_arr + 8: u64(0x06480100),
        }
        h.run_both(0x02a62a80, x_in={0: ls, 1: 1, 2: 0x06410000, 3: 0x06420000, 4: 0x06430000},
                   q_in={0: f32_bits(0.1), 1: f32_bits(100.0), 2: f32_bits(1.5), 3: f32_bits(0.5)},
                   mem_init=mem, stubs={0x02a5a210: log_args(5, 4)}, label=f"e{en}_m{mode}_n{n}")

    # 62 & 63. 0x02a7cd90 & 0x02a7cd60: agl::fx::LensFlare::calcViewImpl / calcView (0-ULP FMA!)
    lf_out = HEAP_BASE + 0x100
    lf_in = HEAP_BASE + 0x500
    lf_m34 = HEAP_BASE + 0x800
    lf_m44 = HEAP_BASE + 0x900
    lf_pts = HEAP_BASE + 0xa00
    lf_res = HEAP_BASE + 0x1000
    lf_idx = HEAP_BASE + 0x1200
    f_one_p = bits_f32(0x3F800001)  # 1-ULP FMA stress value!
    m34_vals = [
        -1.0, 0.25, f_one_p, 3.0,
        f_one_p, -0.5, 0.75, -1.25,
        f_one_p, 0.125, -0.875, 2.5,
    ]
    m44_vals = [
        1.0, f_one_p, f_one_p, 0.5,
        -0.5, 1.25, 0.25, -0.25,
        0.75, -0.75, 1.0, 0.125,
        0.1, 0.2, 0.3, 10.0,
    ]
    for lbl, n_fl, has_sun, sun_vis in (("n0", 0, 0, 0), ("n3_sun1", 3, 1, 1), ("n3_sun0", 3, 1, 0)):
        mem = {
            lf_m34: b"".join(f32(v) for v in m34_vals),
            lf_m44: b"".join(f32(v) for v in m44_vals),
            lf_out + 0x00: u32(4), lf_out + 0x08: u64(lf_res),
            lf_out + 0x20: u32(4), lf_out + 0x28: u64(lf_idx),
            lf_in + 0x10: u32(4), lf_in + 0x18: u64(lf_pts),
            lf_in + 0x20: u32(has_sun),
            lf_in + 0x24: f32(1.0) + f32(2.0) + f32(3.0) + u32(0x3f400000),
            lf_in + 0x78: u8(sun_vis), lf_in + 0x7c: f32(5.0),
            lf_in + 0x98: u32(n_fl),
        }
        for i in range(n_fl):
            p = lf_pts + i * 0x74
            mem[p + 0x00] = f32(1.0 + i * 2.0) + f32(-1.5 + i) + f32(4.0 - i * 3.0) + f32(0.5 + i * 0.25)
            mem[p + 0x54] = u8(0 if i == 1 else 1)
            mem[p + 0x58] = f32(2.0 + i)
        h.run_both(0x02a7cd90, x_in={0: lf_out, 1: lf_in, 2: lf_m34, 3: lf_m44}, mem_init=mem,
                   check_ranges=[(lf_out + 0x10, 0x10), (lf_res, 0x40), (lf_idx, 0x10)], label=lbl)
    lf_mgr = HEAP_BASE + 0x2000
    lf_arr = HEAP_BASE + 0x2600
    for vid in (0, 1, 5):
        h.run_both(0x02a7cd60, x_in={0: lf_mgr, 1: vid, 2: lf_m34, 3: lf_m44},
                   mem_init={lf_mgr + 0x520: u32(2), lf_mgr + 0x528: u64(lf_arr)},
                   stubs={0x02a7cd90: log_args(4)}, label=f"v{vid}")

    # 64. 0x02a69790: noop ret
    h.run_both(0x02a69790, x_in={0: HEAP_BASE}, label="noop")

    # 65. 0x02aaa670: gsys::Shadow::calcViewParam
    sh = HEAP_BASE + 0x100
    sh_arr = HEAP_BASE + 0x1000
    sh_m = HEAP_BASE + 0x3000
    sh_p = HEAP_BASE + 0x3100
    for en, b5c8, f7c8, b588, b5a8 in (
        (0, 0, 0.0, 0, 0),
        (1, 1, 25.0, 1, 0),
        (1, 0, 0.0, 0, 1),
    ):
        mem = {
            sh + 0x1d0: u32(2), sh + 0x1d8: u64(sh_arr),
            sh + 0x468: u8(en), sh + 0x508: u32(0x12345678),
            sh + 0x588: u8(b588), sh + 0x5a8: u8(b5a8), sh + 0x5c8: u8(b5c8),
            sh + 0x5e8: f32(2.0), sh + 0x608: f32(10.0),
            sh + 0x628: f32(5.0), sh + 0x648: f32(25.0),
            sh + 0x6a8: u32(0xaa), sh + 0x6c8: u32(0xbb), sh + 0x6e8: u32(0xcc),
            sh + 0x7c8: f32(f7c8),
            sh + 0x814: f32(0.3) + f32(-0.7) + f32(0.5) + u32(0xdeadbeef),
            sh_arr + 0x1090: u32(0x1111), sh_arr + 0x1094: u32(0x2222),
            sh_m: b"".join(f32(float(i + 1) * 0.25) for i in range(12)),
            sh_p + 0xfc: f32(0.6) + f32(0.8),
        }
        h.run_both(0x02aaa670, x_in={0: sh, 1: 0, 2: sh_m, 3: 0, 4: sh_p},
                   q_in={0: f32_bits(0.5), 1: f32_bits(100.0), 2: f32_bits(0.7), 3: f32_bits(1.77)},
                   mem_init=mem,
                   check_ranges=[(sh_arr + 0x10a8, 0x30), (sh_arr + 0x1108, 8), (sh_arr + 0x1334, 0xac)],
                   stubs={0x01058f00: log_args(2)}, label=f"e{en}_c{b5c8}_f{int(f7c8!=0)}")

    # 66. 0x02a2ecd0: agl::lght::LightPrePass::calcView
    lpp = HEAP_BASE + 0x100
    lpp_arr = HEAP_BASE + 0x400
    for vid in (0, 1, 5):
        h.run_both(0x02a2ecd0, x_in={0: lpp, 1: vid, 2: 0x06410000, 3: 0x06420000, 4: 0x06430000},
                   q_in={0: f32_bits(0.1), 1: f32_bits(50.0), 2: f32_bits(1.0), 3: f32_bits(1.5)},
                   mem_init={lpp + 0x18: u32(2), lpp + 0x20: u64(lpp_arr)},
                   stubs={0x02a3a360: log_args(4, 4), 0x02a2ea40: log_args(2)}, label=f"v{vid}")

    # 67. 0x02a2ed20: agl::lght::LightPrePass::calcPost
    vt_s = HEAP_BASE + 0x500
    fn_s30 = STUB_BASE + 0x730
    ea = HEAP_BASE + 0x600
    s0o, s1o, s2o, s3o = HEAP_BASE + 0x700, HEAP_BASE + 0x720, HEAP_BASE + 0x740, HEAP_BASE + 0x760
    for n in (0, 2):
        mem = {
            vt_s + 0x30: u64(fn_s30),
            s0o: u64(vt_s), s1o: u64(vt_s), s2o: u64(vt_s), s3o: u64(vt_s),
            lpp + 0x28: u64(s0o), lpp + 0x30: u64(s1o), lpp + 0x38: u64(s2o),
            lpp + 0x40: u32(n), lpp + 0x48: u64(ea),
            ea: u64(s3o), ea + 8: u64(0),
        }
        h.run_both(0x02a2ed20, x_in={0: lpp}, mem_init=mem, stubs={fn_s30: log_args(1)}, label=f"n{n}")

    # 68. 0x02a52940: agl::lght::LightMapMgr::calc
    lm = HEAP_BASE + 0x100
    lm_arr = HEAP_BASE + 0x3000
    lm_q = HEAP_BASE + 0x5000
    g_lm_dev = h.rd_clean64(0x042d4d60)
    dev_obj = HEAP_BASE + 0x5200
    for lbl, h2a70, b0, b1, pid1 in (
        ("clean_n2", 0x0040, 0x20, 0x00, 0),
        ("bit4_dev", 0x0038, 0x04, 0x20, 0xff),
        ("bit8_q", 0x0000, 0x08, 0x20, 0),
        ("empty", 0x0048, 0x00, 0x00, 0xff),
    ):
        n_lm = 0 if lbl == "empty" else 2
        mem = {
            lm + 0x1d0: u32(n_lm), lm + 0x1d8: u64(lm_arr),
            lm + 0x1e0: u32(99), lm + 0x1e4: u32(4), lm + 0x1e8: u64(lm_q),
            lm + 0x2a70: u16(h2a70), lm + 0x2a72: u8(0),
            g_lm_dev: u64(dev_obj), dev_obj + 8: u64(0x06499990),
            lm_arr + 0x308: u8(b0), lm_arr + 0x30d: u8(0xff),
            lm_arr + 0x910 + 0x308: u8(b1), lm_arr + 0x910 + 0x30d: u8(pid1),
        }
        h.run_both(0x02a52940, x_in={0: lm}, mem_init=mem,
                   check_ranges=[(lm + 0x1e0, 4), (lm + 0x2a70, 4), (lm_q, 0x20),
                                 (lm_arr + 0x308, 1), (lm_arr + 0x910 + 0x308, 1)],
                   stubs={0x02a52d40: log_args(2), 0x02a53050: log_args(1),
                          0x02a53570: log_args(1), 0x02a56140: log_args(1),
                          0x02a56ab0: log_args(2)}, label=lbl)

    # 69. 0x02a53680: agl::lght::LightMapMgr::calcPost
    for n in (0, 2):
        h.run_both(0x02a53680, x_in={0: lm},
                   mem_init={lm + 0x1e0: u32(n), lm + 0x1e8: u64(lm_q),
                             lm_q: u64(0x06481000), lm_q + 8: u64(0x06482000)},
                   stubs={0x02a56c90: log_args(1)}, label=f"n{n}")

    # 70 & 71. 0x02acd1a0 & 0x02acd1b0
    h.run_both(0x02acd1a0, x_in={0: HEAP_BASE}, mem_init={HEAP_BASE + 0x240: u8(0x7f)},
               check_ranges=[(HEAP_BASE + 0x240, 1)], label="clr")
    h.run_both(0x02acd1b0, x_in={0: HEAP_BASE}, label="noop")

    # 72. 0x02b20570: gsys::CubeMapMgr::calc
    h.run_both(0x02b20570, x_in={0: HEAP_BASE + 0x100},
               stubs={0x02ae3d90: log_args(1)}, label="both")

    # 73. 0x010322f0: ActorComp vfn+0xd0 tailcall
    ac = HEAP_BASE + 0x100
    vt_ac = HEAP_BASE + 0x200
    fn_d0 = STUB_BASE + 0x740
    h.run_both(0x010322f0, x_in={0: ac}, mem_init={ac: u64(vt_ac), vt_ac + 0xd0: u64(fn_d0)},
               stubs={fn_d0: log_args(2)}, label="vfn_d0")

    # 74. 0x02b1e830: ModelScenePostFx::calcViewPlanarReflection
    pfx = HEAP_BASE + 0x100
    cfg = HEAP_BASE + 0x600
    vw = HEAP_BASE + 0x1000
    pr = HEAP_BASE + 0x1600
    pr_arr = HEAP_BASE + 0x2000
    for lbl, has_p420, en550, vid in (
        ("null_p420", False, 1, 0), ("off_550", True, 0, 0),
        ("on_v0", True, 1, 0), ("on_v1", True, 1, 1), ("on_oob", True, 1, 5),
    ):
        mem = {
            pfx + 8: u64(cfg), pfx + 0x420: u64(pr if has_p420 else 0),
            cfg + 0x550: u8(en550),
            vw + 8: u8(vid), vw + 0x3d0: u64(0x06488880),
            pr + 0x1d0: u32(2), pr + 0x1d8: u64(pr_arr),
        }
        h.run_both(0x02b1e830, x_in={0: pfx, 1: vw}, mem_init=mem,
                   stubs={0x02a25050: ret_const(0x06489000, 1),
                          0x02a86f90: log_args(3),
                          0x02a25090: ret_const(0x0648a000, 1),
                          0x02ade860: log_args(5)}, label=lbl)
    print("  [PASS] Section E: Wave I Render/JQ Hot Leaf HLE & PlanarRefl Strike (22 PCs)")


def test_section_f(h: Harness):
    """Section F (Wave J Eng 3): 8 Stage 0-3 zzz_slow / T2 / Cold RPL HLEs."""
    # 75. 0x02ade860: gsys::ModelSceneView::setCameraAndProj_ (was zzz_slow_003.c!)
    vw_obj = HEAP_BASE + 0x100
    vw_arr = HEAP_BASE + 0x1000
    cam_in = HEAP_BASE + 0x4000
    for lbl, w1, cnt, b408 in (
        ("6planes_idx0", 0, 3, 0x00),
        ("5planes_idx2", 2, 3, 0x01),
        ("6planes_b408_fe", 1, 3, 0xFE),
        ("oob_clamp", 5, 2, 0x00),
    ):
        x21 = vw_arr + (w1 * 0x410 if w1 < cnt else 0)
        mem = {
            vw_obj + 0x10: u32(cnt),
            vw_obj + 0x18: u64(vw_arr),
            x21 + 0x408: u8(b408),
            x21 + 0x380: u64(0xDEADBEEF12345678),
            cam_in: b"".join(u32(0x3F800000 + i * 0x101) for i in range(12)),
        }
        def _st_afe0(ctx: StubCtx, addr: int, _x21=x21):
            ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            # Populate 6 planes at +0x204..+0x263 (16B each) and 2 vectors at +0x27c..+0x293
            for p in range(6):
                off = 0x204 + p * 0x10
                ctx.wr(_x21 + off, struct.pack("<IIII", 0x1000 + p * 4, 0x1001 + p * 4, 0x1002 + p * 4, 0x1003 + p * 4))
            for k in range(6):
                ctx.wr(_x21 + 0x27c + k * 4, u32(0x2000 + k))
        h.run_both(
            0x02ade860,
            x_in={0: vw_obj, 1: w1, 2: cam_in, 3: 0x06490000, 4: 0x06491000},
            mem_init=mem,
            check_ranges=[(x21, 0x410)],
            stubs={0x01058f00: log_args(2), 0x02a3afe0: _st_afe0},
            label=lbl,
        )

    # 76. 0x02ae4680: cold main_p7_004.c tail-call thunk -> 0x02ae3d90
    h.run_both(0x02ae4680, x_in={0: HEAP_BASE + 0x200}, stubs={0x02ae3d90: log_args(1)}, label="thunk")

    # 77. 0x02b42080: gsys::SystemTask::resetEffectSub_ -> tail-call 0x02b41b30
    st77 = HEAP_BASE + 0x100
    p0, p1, p2, p3 = HEAP_BASE + 0x600, HEAP_BASE + 0x700, HEAP_BASE + 0x800, HEAP_BASE + 0x1000
    mem77 = {
        st77 + 0x340: u64(p0), st77 + 0x348: u64(p1), st77 + 0x350: u64(p2), st77 + 0x358: u64(p3),
        p0 + 0x18: u64(0x1122334455667788), p0 + 0x20: u32(0xAAAAAAAA),
        p1 + 0x18: u64(0x2233445566778899), p1 + 0x20: u32(0xBBBBBBBB),
        p2 + 0x18: u64(0x33445566778899AA), p2 + 0x20: u32(0xCCCCCCCC),
        p3 + 0x3200: u64(0x06455550),
    }
    h.run_both(
        0x02b42080, x_in={0: st77}, mem_init=mem77,
        check_ranges=[(p0 + 0x18, 12), (p1 + 0x18, 12), (p2 + 0x18, 12)],
        stubs={0x02b41b30: log_args(1)}, label="reset3",
    )

    # 78. 0x028efe90: nn::vfx::System::BeginFrame
    sys78 = HEAP_BASE + 0x100
    a230  = HEAP_BASE + 0x3000
    a16c8 = HEAP_BASE + 0x3200
    a1b8  = HEAP_BASE + 0x3600
    nd0, nd1, nd2, nd3, nd_ex = [HEAP_BASE + 0x5000 + i * 0x200 for i in range(5)]
    def _st_memset(ctx: StubCtx, addr: int):
        dst, val, n = ctx.get_x(0), ctx.get_x(1) & 0xFF, ctx.get_x(2)
        ctx.log.append((addr, dst, val, n))
        if n > 0:
            ctx.wr(dst, bytes([val]) * n)
        ctx.set_x(0, dst)
    for lbl, b1d9, n_buf, has_pend in (
        ("inactive", 0, 2, False),
        ("active_n0_nopend", 1, 0, False),
        ("active_n2_pend", 1, 2, True),
    ):
        mem = {
            sys78 + 0x1d9: u8(b1d9),
            sys78 + 0x22c: u32(41),
            sys78 + 0x16f8: u64(0xCAFEBABE), sys78 + 0x1700: u64(0xDEADBEEF),
            sys78 + 0x1b0: u32(n_buf),
            sys78 + 0x230: u64(a230),
            sys78 + 0x16c8: u64(a16c8),
            sys78 + 0x1b8: u64(a1b8),
        }
        for i in range(2):
            mem[a230 + i * 8] = u64(0x11111111 + i)
            mem[a16c8 + i * 0x48] = bytes([0xAA]) * 0x34 + u32(0x12345678 + i) + bytes([0xBB]) * 0x10
            mem[a1b8 + i * 0x300] = bytes([0x55]) * 0x300
        if has_pend:
            # Group 0: empty list -> splice nd0 -> nd1
            mem[sys78 + 0x838 + 0 * 8] = u64(nd0)
            mem[nd0 + 0x1e0] = u64(nd1); mem[nd0 + 0x1f] = u8(1)
            mem[nd1 + 0x1e0] = u64(0);   mem[nd1 + 0x1f] = u8(1)
            # Group 5: non-empty list (head=tail=nd_ex) -> append nd2 -> nd3
            mem[sys78 + 0x438 + 5 * 8] = u64(nd_ex)
            mem[sys78 + 0x638 + 5 * 8] = u64(nd_ex)
            mem[sys78 + 0x838 + 5 * 8] = u64(nd2)
            mem[nd2 + 0x1e0] = u64(nd3); mem[nd2 + 0x1f] = u8(1)
            mem[nd3 + 0x1e0] = u64(0);   mem[nd3 + 0x1f] = u8(1)
        h.run_both(
            0x028efe90, x_in={0: sys78}, mem_init=mem,
            check_ranges=[
                (sys78 + 0x22c, 4), (sys78 + 0x16f8, 0x10),
                (sys78 + 0x438, 0x800),
                (a230, 0x10), (a16c8, 0x90), (a1b8, 0x600),
                (nd0, 0x200), (nd1, 0x200), (nd2, 0x200), (nd3, 0x200), (nd_ex, 0x200),
            ],
            stubs={
                0x0320e990: log_args(1), 0x0320e9d0: log_args(1),
                0x028ddfc0: log_args(0), 0x028d0540: log_args(1),
                0x028ef720: log_args(1), 0x0320e440: _st_memset,
            },
            label=lbl,
        )

    # 79. 0x02b520d0: gsys::SystemTask::calcEffectStage2
    job79 = HEAP_BASE + 0x100
    st79  = HEAP_BASE + 0x400
    fx79  = HEAP_BASE + 0x4000
    em79  = HEAP_BASE + 0x8000
    for lbl, mode, tls_v, b194c, has_1b30, b2be8 in (
        ("mode0_tls1", 0, 2, 0, True,  0),
        ("mode1_tls0", 1, 0, 0, True,  1),
        ("prof_off_no3f", 0, 1, 1, False, 0),
    ):
        # Complement mask +0x3e4/+0x3e8: set all bits EXCEPT groups 0, 2, and 63 (0x3f)!
        mem = {
            job79 + 0x18: u64(st79),
            st79 + 0x18: u64(fx79),
            st79 + 0x398: u32(mode),
            st79 + 0x3dc: u32(0x00000005), st79 + 0x3e0: u32(0x80000000),
            st79 + 0x3e4: u32(0xFFFFFFFA), st79 + 0x3e8: u32(0x7FFFFFFF),
            st79 + 0x3ec: u32(0x00000004), st79 + 0x3f0: u32(0),
            st79 + 0x3f4 + 0 * 4: f32(1.25), st79 + 0x3f4 + 2 * 4: f32(2.5), st79 + 0x3f4 + 0x3f * 4: f32(0.75),
            # Sub-list on group 0 (2 items) and group 1 (1 item)
            st79 + 0 * 0x50 + 0x538: u32(2),
            st79 + 0 * 0x50 + 0x4f8: u64(0x06481000), st79 + 0 * 0x50 + 0x500: u64(0x06481100),
            st79 + 1 * 0x50 + 0x538: u32(1),
            st79 + 1 * 0x50 + 0x4f8: u64(0x06481200),
            st79 + 0x18f8: u64(100), st79 + 0x1900: u64(200), st79 + 0x1908: u64(300),
            st79 + 0x194c + 0: u8(b194c), st79 + 0x194c + 1: u8(b194c), st79 + 0x194c + 2: u8(b194c),
            fx79 + 0x1b0: u32(2), fx79 + 0x1b8: u64(em79),
            fx79 + 0x1b30: u64(0x06499000 if has_1b30 else 0),
            fx79 + 0x2be8: u8(b2be8),
            em79 + 0x100 + 0 * 4: u32(0x00000401),          # hits bit2 & bit1
            em79 + 0x100 + 0x300 + 2 * 4: u32(0x00000800),  # hits bit2 only
            em79 + 0x100 + 0x3f * 4: u32(0x00000004),       # hits bit1 only
        }
        def _st_tick79(ctx: StubCtx, addr: int):
            val = 2000 + 77 * (len(ctx.log) + 1)
            ctx.log.append((addr,))
            ctx.set_x(0, val)
        h.run_both(
            0x02b520d0, x_in={0: job79}, mem_init=mem,
            check_ranges=[(st79 + 0x53c, 0x100), (st79 + 0x18f8, 0x58)],
            stubs={
                0x0320e5c0: ret_const(tls_v, 1),
                0x0320e5e0: ret_const(2, 0),
                0x0320e420: _st_tick79,
                0x02b42080: log_args(1),
                0x028f0430: log_args(4, 1),
            },
            label=lbl,
        )

    # 80. 0x02af9a90: gsys::ModelScene::registerViewContext_
    ctx80  = HEAP_BASE + 0x100
    sc80   = HEAP_BASE + 0x1000
    vw80   = HEAP_BASE + 0x4000
    arr80  = HEAP_BASE + 0x5000
    sub16  = HEAP_BASE + 0x7000
    v18_80 = HEAP_BASE + 0x8000
    for lbl, w19, cap, vid, r_ef00, r_2f00, b1a34, b510, b1db8, b26d8, r_6e90, m1b48, m1b4c in (
        ("all_on_idx0",  0, 4, 1, 1, 1, 1, 1, 1, 0, 1, 0xFF, 0xFF),
        ("all_off_idx2", 2, 4, 2, 0, 0, 0, 1, 1, 0, 0, 0x00, 0x00),
        ("half_b26d8",   1, 4, 3, 1, 0, 1, 1, 0, 1, 1, 0x08, 0x00),
        ("oob_clamp",    5, 2, 0, 0, 1, 1, 0, 1, 1, 1, 0x01, 0x01),
    ):
        x23 = arr80 + (w19 * 0x3d8 if w19 < cap else 0)
        mem = {
            ctx80 + 0x144: u16(w19), ctx80 + 0x120: u32(cap), ctx80 + 0x128: u64(arr80),
            vw80 + 0x08: u8(vid), vw80 + 0x18: u64(v18_80),
            vw80 + 0x3f0: f32(12.5), vw80 + 0x3f4: f32(-3.25), vw80 + 0x3f8: f32(4.0), vw80 + 0x3fc: u32(0x12345678),
            v18_80 + 0x144: f32(7.75),
            sc80 + 0x1600: u64(sub16), sub16 + 0x510: u8(b510),
            sc80 + 0x1a34: u8(b1a34), sc80 + 0x1db8: u8(b1db8), sc80 + 0x26d8: u8(b26d8),
            sc80 + 0x1b48: u32(m1b48), sc80 + 0x1b4c: u32(m1b4c),
        }
        h.run_both(
            0x02af9a90, x_in={0: ctx80, 1: sc80, 2: vw80}, mem_init=mem,
            check_ranges=[(ctx80 + 0x144, 2), (x23, 0x3d8)],
            check_x0_w=True,
            stubs={
                0x02aeef00: ret_const(r_ef00, 1),
                0x02af2f00: ret_const(r_2f00, 2),
                0x02b26e90: ret_const(r_6e90, 1),
                0x02ae3d80: log_args(1),
                0x02b55bc0: log_args(1),
            },
            label=lbl,
        )

    # 81. 0x02b09700: gsys::ModelScene::calcOcclusionQueryView_
    self81 = HEAP_BASE + 0x100
    view81 = HEAP_BASE + 0x400
    arr81  = HEAP_BASE + 0x1000
    x21_b  = HEAP_BASE + 0x2000
    a250   = HEAP_BASE + 0x4000
    ubo_vt = HEAP_BASE + 0x6000
    cb_vt  = HEAP_BASE + 0x6100
    hdr81  = HEAP_BASE + 0x6200
    ep81   = HEAP_BASE + 0x6400
    fn_ubo20 = STUB_BASE + 0x760
    fn_cb0   = STUB_BASE + 0x764
    for lbl, mode, fl10, cur_r, nbuf, w2, w8_cnt, n_inner, w19_v, hdr_c in (
        ("mode0_w2_0",   0, 0x00, 0, 2, 0, 2, 2, 10, 100),
        ("mode2_cnt0",   2, 0x70, 1, 2, 3, 0, 2, 10, 100),
        ("mode3_in0",    3, 0x50, 0, 2, 2, 2, 0, 10, 100),
        ("full_w19_pos", 2, 0x20, 0, 2, 2, 3, 2, 25, 32768),
        ("full_w19_0",   0, 0x10, 1, 2, 1, 2, 18, 0, 0),
    ):
        nxt_idx = 0 if nbuf <= ((cur_r + 1) & 0xFF) else (cur_r + 1)
        x21_va = x21_b + nxt_idx * 0x350
        mem = {
            self81 + 0x10: u32(fl10),
            self81 + 0x20: u32(mode),
            self81 + 0x28: bytes([0xFF, 0x80, 0x40, 0x01]),
            self81 + 0x64: u32(n_inner),
            self81 + 0x68: u32(2), self81 + 0x70: u64(arr81),
            self81 + 0x78: u64(cb_vt), cb_vt: u64(fn_cb0),
            self81 + 0xb8: u64(0x06488800),
            view81 + 0x08: u8(0),
            arr81 + 0x00: u8(cur_r), arr81 + 0x08: u32(nbuf), arr81 + 0x10: u64(x21_b),
            x21_va + 0xe0: f32(2.0), x21_va + 0xe4: f32(18.0),
            x21_va + 0x238: u32(0x111), x21_va + 0x23c: u32(0x222), x21_va + 0x240: u32(0x333),
            x21_va + 0x244: u32(w2), x21_va + 0x248: u32(w8_cnt), x21_va + 0x250: u64(a250),
            x21_va + 0x2d0: u64(ubo_vt), ubo_vt + 0x20: u64(fn_ubo20),
            x21_va + 0x2e0: u64(0x06490000),
            x21_va + 0x2e8: u32(0x100), x21_va + 0x2ec: u32(0x200),
            x21_va + 0x2f0: u64(0xAABBCCDD11223344), x21_va + 0x2f8: u64(0x5566778899AABBCC),
            x21_va + 0x300: u32(0x30), x21_va + 0x309: u8(2), x21_va + 0x30a: u16(3),
            hdr81 + 0x00: u32(w19_v), hdr81 + 0x04: u32(12345), hdr81 + 0x08: u32(54321), hdr81 + 0x0c: u32(hdr_c),
            ep81 + 0x00: u32(0x40001234), ep81 + 0x04: u32(0x80005678), ep81 + 0x08: u32(128),
        }
        def _st_48a0(ctx: StubCtx, addr: int, _hdr=hdr81, _ep=ep81):
            ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))
            ctx.set_x(0, _hdr if ctx.get_x(3) == 0 else _ep)
        def _st_3ad0(ctx: StubCtx, addr: int):
            p = ctx.get_x(0)
            ctx.log.append((addr, ctx.get_x(1), bytes(ctx.rd(p, 0x18))))
        def _st_cb0(ctx: StubCtx, addr: int):
            p = ctx.get_x(1)
            # Capture the full 0x7c-byte payload struct [sp+0x78..sp+0xf4) to verify 0-ULP floats & fields!
            ctx.log.append((addr, ctx.get_x(0), bytes(ctx.rd(p, 0x7c))))
        h.run_both(
            0x02b09700, x_in={0: self81, 1: view81}, mem_init=mem,
            check_ranges=[(view81, 0x360), (arr81, 0x18)],
            stubs={
                0x02ade850: log_args(2, 2),
                fn_ubo20:   ret_const(0x40, 1),
                0x029c3ad0: _st_3ad0,
                0x029c48a0: _st_48a0,
                0x029904f0: log_args(2),
                fn_cb0:     _st_cb0,
                0x02b09290: log_args(3),
                0x02a77f30: log_args(1),
            },
            label=lbl,
        )

    # 82. 0x02ad1a50: gsys::ModelMgr::calcAdaptiveQuality_ (623 insns FSM!)
    g_drs_slot = h.rd_clean64(0x0431a230)
    x20_82 = HEAP_BASE + 0x100
    x19_82 = HEAP_BASE + 0x200
    sc_arr = HEAP_BASE + 0x240
    g_drs  = HEAP_BASE + 0x300
    ring0  = HEAP_BASE + 0x400
    elems  = HEAP_BASE + 0x1000
    obj_ptrs = HEAP_BASE + 0x3000
    obj0, obj1 = HEAP_BASE + 0x3100, HEAP_BASE + 0x3140
    ovt = HEAP_BASE + 0x3200
    fn_o08, fn_o10, fn_o18, fn_o20 = [STUB_BASE + 0x770 + i * 4 for i in range(4)]

    def _run_1a50(lbl, n8, drs4c, drs50, f1c, f1d, f20, st_in, sub_in, b7c, s0_v, tgt, f48, b60,
                  f28=0.8, f2c=0.5, ring_cnt=0, ring_pos=0, ridx_580=0):
        mem = {
            g_drs_slot: u64(g_drs),
            g_drs + 0x4c: u32(drs4c), g_drs + 0x50: u32(drs50),
            # de[0] at g_drs+0x08, de[1] at g_drs+0x28
            g_drs + 0x08 + 0x04: f32(s0_v),
            g_drs + 0x08 + 0x08: u64(ring0), g_drs + 0x08 + 0x10: u32(4),
            g_drs + 0x08 + 0x14: u32(ring_pos), g_drs + 0x08 + 0x18: u32(ring_cnt),
            g_drs + 0x28 + 0x04: f32(s0_v + 2.0),
            ring0 + 0 * 0x18 + 0x14: f32(14.5), ring0 + 1 * 0x18 + 0x14: f32(22.25),
            ring0 + 2 * 0x18 + 0x14: f32(9.75), ring0 + 3 * 0x18 + 0x14: f32(19.0),
            x20_82 + 0x08: u32(n8), x20_82 + 0x10: u64(elems),
            x20_82 + 0x1c: u8(f1c), x20_82 + 0x1d: u8(f1d),
            x20_82 + 0x20: u32(f20),
            x20_82 + 0x24: f32(tgt), x20_82 + 0x28: f32(1.5), x20_82 + 0x2c: f32(0.25),
            x19_82 + 0x00: u32(2), x19_82 + 0x08: u64(sc_arr),
            sc_arr + 0: u64(0x06477000), sc_arr + 8: u64(0x06478000),
            ovt + 0x08: u64(fn_o08), ovt + 0x10: u64(fn_o10), ovt + 0x18: u64(fn_o18), ovt + 0x20: u64(fn_o20),
            obj0: u64(ovt), obj1: u64(ovt),
            obj_ptrs + 0: u64(obj0), obj_ptrs + 8: u64(obj1),
        }
        for ei in range(max(1, n8)):
            el = elems + ei * 0x588
            mem[el + 0x00] = f32(s0_v)
            mem[el + 0x04] = f32(10.0)
            mem[el + 0x08] = f32(s0_v - 1.0)
            mem[el + 0x10] = u32(2 if ei == 0 else 0)
            mem[el + 0x18] = u64(obj_ptrs)
            mem[el + 0x28] = f32(f28)
            mem[el + 0x2c] = f32(f2c)
            mem[el + 0x30] = f32(2.0); mem[el + 0x34] = f32(0.5)
            mem[el + 0x38] = f32(3.0); mem[el + 0x3c] = f32(0.75)
            mem[el + 0x48] = f32(f48)
            mem[el + 0x4c] = f32(0.1); mem[el + 0x50] = f32(1.0)
            mem[el + 0x60] = u8(b60)
            mem[el + 0x64] = f32(0.1); mem[el + 0x68] = f32(1.0)
            mem[el + 0x70] = u32(st_in)
            mem[el + 0x74] = u32(st_in)
            mem[el + 0x78] = u32(sub_in)
            mem[el + 0x7c] = u8(b7c)
            mem[el + 0x580] = u32(ridx_580)
        h.run_both(
            0x02ad1a50, x_in={0: x20_82, 1: x19_82}, mem_init=mem,
            check_ranges=[(x20_82, 0x30), (g_drs, 0x58), (elems, max(1, n8) * 0x588)],
            stubs={fn_o08: log_args(1), fn_o10: log_args(4), fn_o18: log_args(3), fn_o20: log_args(3)},
            label=lbl,
        )

    _run_1a50("n8_0",        0, 2, 0, 1, 0, 0x07, 0, 0, 2, 16.0, 16.0, 0.0, 0)
    _run_1a50("drs4c_0",     2, 0, 0, 1, 0, 0x07, 0, 0, 2, 16.0, 16.0, 0.0, 0, ridx_580=0xFF)
    _run_1a50("early_bit0",  2, 2, 0, 0, 0, 0x07, 0, 0, 2, 16.0, 16.0, 0.0, 0)
    _run_1a50("st0_to_st1",  2, 2, 0, 1, 0, 0x05, 0, 0, 2, 12.0, 16.0, 0.0, 0)
    _run_1a50("st0_rst_f48", 1, 2, 0, 1, 0, 0x02, 0, 0, 2, 20.0, 16.0, 0.5, 0)
    _run_1a50("st0_rst_b60", 1, 2, 0, 1, 0, 0x04, 0, 0, 2, 20.0, 16.0, 0.0, 0)
    _run_1a50("st0_to_st4",  1, 2, 0, 1, 4, 0x00, 0, 0, 2, 20.0, 16.0, 0.0, 1, f28=0.6, f2c=1.05, ring_cnt=3, ring_pos=5)
    _run_1a50("st1_to_st0",  1, 2, 0, 1, 0, 0x07, 1, 0, 2, 20.0, 16.0, 0.0, 1)
    _run_1a50("st1_to_st2",  1, 2, 0, 1, 0, 0x04, 1, 0, 2, 10.0, 16.0, 0.0, 1)
    _run_1a50("st1_to_st3",  1, 2, 0, 1, 0, 0x02, 1, 0, 2, 10.0, 16.0, 0.0, 0)
    for sub in (0, 1, 2, 3, 4, 5):
        _run_1a50(f"st2_sub{sub}", 1, 2, 0, 1, 0, 0x07, 2, sub, 2, 14.0, 16.0, 0.0, 1)
        _run_1a50(f"st3_sub{sub}", 1, 2, 0, 1, 0, 0x07, 3, sub, 2, 14.0, 16.0, 0.0, 0)
    _run_1a50("st4_clamp1",  1, 2, 0, 1, 0, 0x07, 4, 0, 2, 0.0, 200.0, 0.0, 0, f28=0.95, f2c=0.5)
    _run_1a50("st4_clampLo", 1, 2, 0, 1, 0, 0x07, 4, 0, 2, 200.0, 0.0, 0.0, 0, f28=0.6, f2c=0.55)
    _run_1a50("st4_deadbnd", 1, 2, 0, 1, 8, 0x07, 4, 0, 2, 15.5, 16.0, 0.0, 0, f28=0.7, f2c=0.5)
    _run_1a50("st0_nob2",    1, 2, 0, 1, 0, 0x07, 0, 0, 0, 20.0, 16.0, 0.0, 0, ridx_580=260)
    print("  [PASS] Section F: Wave J Stage 0-3 zzz_slow / T2 / Cold RPL HLEs (8 PCs)")


def test_native_fastpaths(tmp_dir: Path, main_nso: Path):
    """Compile game_hot_hle_t40_render_jq.c WITHOUT GAME_HOT_HLE_STANDALONE against mock runtime
    services to verify the real Wii U native fast paths (inlined nvnBufferMap in 0x028fa070 and
    0x02965b80, direct memcpy/nvnBufferFlushMappedRange, and inlined TLS/core + rt_ticks in 0x02b52450)."""
    native_c = tmp_dir / "native_t40_harness.c"
    native_c.write_text(r"""
#include <math.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "cpu.h"
#include "nvn.h"
#include "game_hot_hle.h"

extern void game_hot_hle_t40_render_jq_register(void);
extern void hle_game_028fa070(Cpu *c);
extern void hle_game_02965b80(Cpu *c);
extern void hle_game_02b52450(Cpu *c);
extern void hle_game_02af9410(Cpu *c);
extern void hle_game_02b1e830(Cpu *c);
extern void hle_game_02b1e980(Cpu *c);
extern void hle_game_028f0120(Cpu *c);
extern void hle_game_028d3860(Cpu *c);
extern void hle_game_028dfc50(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

int      g_dispatch_calls = 0;
uint64_t g_last_dispatch_pc = 0;
int      g_flush_calls = 0;
uint64_t g_flush_x0 = 0, g_flush_x1 = 0, g_flush_x2 = 0;
uint32_t g_mock_core = 2u;
uint64_t g_mock_ticks = 5000ull;
static bool     g_mock_refl_cut   = false;
static uint32_t g_mock_gov_level  = 0u;
static bool     g_mock_dense      = false;
static bool     g_mock_cam_cut    = false;
static uint32_t g_mock_frame32    = 0u;
static int      g_vfx_d7d70_calls = 0;
static float    g_vfx_last_spd    = -1.0f;
bool     acnh_perf_is_refl_cut(void)         { return g_mock_refl_cut; }
uint32_t acnh_perf_cpu_gov_level(void)       { return g_mock_gov_level; }
bool     acnh_perf_dense_island_active(void) { return g_mock_dense; }
bool     acnh_perf_is_cam_cut_cooldown(void) { return g_mock_cam_cut; }
uint32_t acnh_perf_get_frame_count32(void)   { return g_mock_frame32; }
void hle_game_028d7d70(Cpu *c) {
    g_vfx_d7d70_calls++;
    uint32_t bits = le_ld32(c->v[0].b);
    memcpy(&g_vfx_last_spd, &bits, sizeof(float));
    c->x[0] = 1ull; // alive
}
static int g_jq_push_count = 0;
static uint32_t g_jq_jobs[64][4]; // [w21, sub, st, en]
static int g_proj_rebuilt = 0;
static int g_planar_calls = 0;

static void mock_nvnBufferMap(Cpu *c) {
    c->x[0] = le_ld64(c->mem + (uint32_t)c->x[0]);
}
static void mock_nvnBufferFlushMappedRange(Cpu *c) {
    g_flush_calls++;
    g_flush_x0 = c->x[0];
    g_flush_x1 = c->x[1];
    g_flush_x2 = c->x[2];
}
static void mock_nvn_noop(Cpu *c) { (void)c; }

HostFn nvn_lookup_proc(const char *name) {
    if (strcmp(name, "nvnBufferMap") == 0) return mock_nvnBufferMap;
    if (strcmp(name, "nvnBufferFlushMappedRange") == 0) return mock_nvnBufferFlushMappedRange;
    return mock_nvn_noop;
}

uint64_t hle_register(const char *name, HostFn fn) {
    (void)fn;
    if (strcmp(name, "nvnBufferMap") == 0) return 0x00900010ull;
    if (strcmp(name, "nvnBufferFlushMappedRange") == 0) return 0x00900020ull;
    return 0x00900030ull;
}

void hle_override(uint64_t addr, HostFn fn, const char *name) {
    (void)addr; (void)fn; (void)name;
}

void rt_dispatch(Cpu *c) {
    g_dispatch_calls++;
    g_last_dispatch_pc = c->pc;
    if (c->pc == 0x029b6340ull && g_jq_push_count < 64) {
        uint32_t job = (uint32_t)c->x[1];
        g_jq_jobs[g_jq_push_count][0] = le_ld32(c->mem + job + 0x20u);
        g_jq_jobs[g_jq_push_count][1] = le_ld32(c->mem + job + 0x24u);
        g_jq_jobs[g_jq_push_count][2] = le_ld32(c->mem + job + 0x28u);
        g_jq_jobs[g_jq_push_count][3] = le_ld32(c->mem + job + 0x2cu);
        g_jq_push_count++;
    } else if (c->pc == 0x029a6c70ull) {
        g_proj_rebuilt++;
    } else if (c->pc == 0x02a25050ull) {
        g_planar_calls++;
        c->x[0] = 0x06480000ull;
    } else if (c->pc == 0x02a25090ull) {
        c->x[0] = 0x06481000ull;
    } else if (c->pc == 0x02a86f90ull || c->pc == 0x02ade860ull) {
        g_planar_calls++;
    }
}

uint32_t rt_current_core(const Cpu *c) { (void)c; return g_mock_core; }
uint64_t rt_ticks(void) { g_mock_ticks += 100ull; return g_mock_ticks; }
uint64_t ldx32(Cpu *c, uint64_t a) { return (uint64_t)le_ld32(c->mem + (uint32_t)a); }
uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) { le_st32(c->mem + (uint32_t)a, (uint32_t)v); return 0u; }

int run_native_checks(uint8_t *arena, uint32_t slot_map, uint32_t slot_flush, uint32_t slot_tls_idx) {
    g_guest_base = arena;
    game_hot_hle_t40_render_jq_register();

    // Populate NVN proc pointer slots with registered HLE VAs
    le_st64(arena + slot_map, 0x00900010ull);
    le_st64(arena + slot_flush, 0x00900020ull);

    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = arena;
    c.sp  = 0x06310000ull;

    // 1. Verify hle_game_028fa070 inlined nvnBufferMap: 0 rt_dispatch calls!
    uint32_t bw = 0x06410000u, nvnb = 0x06410100u, mapped = 0x06420000u;
    le_st64(arena + bw + 8u, (uint64_t)nvnb);
    le_st64(arena + nvnb + 0u, (uint64_t)mapped);
    g_dispatch_calls = 0;
    c.x[0] = (uint64_t)bw;
    hle_game_028fa070(&c);
    if (c.x[0] != (uint64_t)mapped || g_dispatch_calls != 0) return 1;

    // 2. Verify hle_game_02965b80 inlined nvnBufferMap + transpose + memcpy + direct FlushMappedRange: 0 rt_dispatch!
    uint32_t shp = 0x06411000u, res = 0x06411200u, mat = 0x06411300u, extra = 0x06411400u;
    le_st64(arena + shp + 0x00u, (uint64_t)res);
    arena[shp + 0x08u] = 1u;
    arena[shp + 0x0du] = 0u;
    arena[shp + 0x0eu] = 1u;
    le_st64(arena + shp + 0x20u, (uint64_t)bw);
    le_st64(arena + shp + 0x50u, (uint64_t)extra);
    le_st64(arena + shp + 0x58u, 0x10ull); // 16 bytes
    arena[res + 0x5au] = 0x42u;
    arena[bw + 1u] = 2u; // enable flush bit
    for (uint32_t i = 0; i < 16u; i++) le_st32(arena + mat + i * 4u, 0x3f800000u + i);
    for (uint32_t i = 0; i < 16u; i++) arena[extra + i] = (uint8_t)(0xA0u + i);

    g_dispatch_calls = 0;
    g_flush_calls = 0;
    c.x[0] = (uint64_t)shp;
    c.x[1] = 0ull;
    c.x[2] = (uint64_t)mat;
    c.x[3] = 0ull;
    hle_game_02965b80(&c);
    if (g_dispatch_calls != 0 || g_flush_calls != 1) return 2;
    if (g_flush_x0 != (uint64_t)nvnb || g_flush_x1 != 0ull || g_flush_x2 != 0x100ull) return 3;
    if (le_ld32(arena + mapped + 0x04u) != 0x3f800004u) return 4; // transposed [0,1] == src[1,0]
    if (le_ld32(arena + mapped + 0x30u) != 0x42u) return 5;
    if (arena[mapped + 0x40u] != 0xA0u || arena[mapped + 0x4fu] != 0xAFu) return 6;

    // 3. Verify hle_game_02b52450 native inline TLS + rt_current_core + rt_ticks: 0 rt_dispatch!
    uint32_t tpidrro = 0x06430000u, ttype = 0x06430400u, st = 0x06440000u;
    le_st32(arena + slot_tls_idx, 3u);
    le_st64(arena + tpidrro + 0x1f8u, (uint64_t)ttype);
    le_st64(arena + ttype + 0x80u + 3u * 8u, 2ull); // core = 2 - 1 = 1
    le_st32(arena + st + 0x398u, 0u);
    le_st32(arena + st + 0x3e4u, 0u);
    le_st32(arena + st + 0x3e8u, 0u);
    c.tpidrro = (uint64_t)tpidrro;
    c.x[0] = (uint64_t)st;
    g_dispatch_calls = 0;
    hle_game_02b52450(&c);
    if (g_dispatch_calls != 0) return 7;
    if (le_ld64(arena + st + 0x18f8u) != 100ull) return 8; // tick1 - tick0 == 100!

    // Fallback when TLS slot == 0 -> uses rt_current_core(c) == 2
    le_st64(arena + ttype + 0x80u + 3u * 8u, 0ull);
    c.x[0] = (uint64_t)st;
    g_dispatch_calls = 0;
    hle_game_02b52450(&c);
    if (g_dispatch_calls != 0) return 9;
    if (le_ld64(arena + st + 0x1928u + 2u * 8u) == 0ull) return 10;

    // 4. Wave L balanced 12-way coalescing proof: hle_game_02af9410 coalesces to <= 12 jobs
    //    (4 chunks/core across 3 cores when w19 > 9) AND EVERY index in [0..w19) is visited
    //    STRICTLY ONCE by 0x02af9640's idx % 3 == sub rule!
    static const int32_t k_counts[] = { 0, 1, 5, 9, 10, 11, 12, 13, 37, 100, 300, 999, 1000 };
    uint32_t jq_va = 0x06450000u, jobs_va = 0x06451000u;
    for (size_t ci = 0; ci < sizeof(k_counts) / sizeof(k_counts[0]); ci++) {
        int32_t n = k_counts[ci];
        for (int lim_idx = 0; lim_idx < 3; lim_idx++) {
            uint16_t lim = (lim_idx == 0) ? 32u : ((lim_idx == 1) ? 2u : 1u);
            le_st32(arena + jq_va + 0xd0u, 0u);
            le_st32(arena + jq_va + 0xd8u, 64u);
            le_st64(arena + jq_va + 0xe0u, (uint64_t)jobs_va);
            le_st16(arena + jq_va + 0xecu, lim);
            g_jq_push_count = 0;
            c.x[0] = (uint64_t)jq_va;
            c.x[1] = 0x06460000ull; // non-null WorkerMgr
            c.x[2] = 7ull;
            c.x[3] = 0ull;
            c.x[4] = (uint64_t)(uint32_t)n;
            c.x[5] = 2ull; // stock w5=2 -> w25=6 -> without coalescing, n=300 would push 150 micro-jobs!
            hle_game_02af9410(&c);
            if (n > 9 && g_jq_push_count > 12) return 11;
            if (lim >= 4u && n >= 24 && g_jq_push_count != 12) return 19;
            if (g_jq_push_count > (int)lim * 3) return 12;
            uint8_t seen[1024];
            memset(seen, 0, sizeof(seen));
            for (int j = 0; j < g_jq_push_count; j++) {
                uint32_t sub = g_jq_jobs[j][1];
                uint32_t jst = g_jq_jobs[j][2];
                uint32_t jen = g_jq_jobs[j][3];
                if (sub > 2u || jst > jen || jen > (uint32_t)n) return 13;
                for (uint32_t idx = jst; idx < jen; idx++) {
                    if ((idx % 3u) == sub) seen[idx]++;
                }
            }
            for (int32_t idx = 0; idx < n; idx++) {
                if (seen[idx] != 1u) return 14;
            }
        }
    }

    // 5. W3 PlanarRefl skip (0x02b1e830) respects acnh_perf_is_refl_cut()
    uint32_t pfx = 0x06460000u, cfg = 0x06461000u, vw = 0x06462000u, pr = 0x06463000u;
    le_st64(arena + pfx + 8u, (uint64_t)cfg);
    le_st64(arena + pfx + 0x420u, (uint64_t)pr);
    arena[cfg + 0x550u] = 1u;
    arena[vw + 8u] = 0u;
    le_st32(arena + vw + 0x10u, 8u);
    le_st64(arena + vw + 0x18u, 0x06470000ull);
    le_st64(arena + vw + 0x3d0u, 0x06464000ull);
    le_st32(arena + pr + 0x1d0u, 1u);
    le_st64(arena + pr + 0x1d8u, 0x06465000ull);
    g_mock_refl_cut = true;
    g_planar_calls = 0;
    c.x[0] = (uint64_t)pfx; c.x[1] = (uint64_t)vw;
    hle_game_02b1e830(&c);
    if (g_planar_calls != 0) return 15;
    g_mock_refl_cut = false;
    hle_game_02b1e830(&c);
    if (g_planar_calls == 0) return 16;

    // 6. LightProbe 0x02b1e980 production fastpath: 0 calls when proj clean, calls 0x029a6c70 if dirty
    uint32_t lyr_va = 0x06464000u, proj_va = 0x06466000u, p430 = 0x06467000u;
    le_st64(arena + pfx + 0x430u, (uint64_t)p430);
    arena[cfg + 0x490u] = 1u;
    arena[p430 + 0x218u] = 1u;
    le_st64(arena + lyr_va + 0x80u, (uint64_t)proj_va);
    arena[lyr_va + 0x8cu] = 0u;
    arena[proj_va + 8u] = 0u; arena[proj_va + 9u] = 0u;
    g_proj_rebuilt = 0; g_dispatch_calls = 0;
    c.x[0] = (uint64_t)pfx; c.x[1] = (uint64_t)vw;
    hle_game_02b1e980(&c);
    if (g_dispatch_calls != 0 || g_proj_rebuilt != 0) return 17;
    arena[proj_va + 8u] = 1u;
    hle_game_02b1e980(&c);
    if (g_proj_rebuilt != 1) return 18;

    // 7. Wave Q16 B#8: Inlined 0x028d43d0 stats in hle_game_028d3860 (0 rt_dispatch!) +
    //    0x028dfc50 integer dt powf fast-path + 0x028f0120 steady-state skip & distant 3D tier!
    {
        // 7a. Verify hle_game_028d3860 inlines 0x028d43d0 with 0 rt_dispatch calls
        uint32_t es = 0x06490000u, em = 0x06491000u, cfg_a0 = 0x06492000u;
        uint32_t res240 = 0x06493000u, ext4a8 = 0x06493800u, node1 = 0x06493900u;
        uint32_t sys280 = 0x06493a00u;
        memset(arena + es, 0, 0x300u);
        memset(arena + em, 0, 0xa00u);
        memset(arena + cfg_a0, 0, 0x900u);
        memset(arena + res240, 0, 0x400u);
        memset(arena + ext4a8, 0, 0x80u);
        memset(arena + node1, 0, 0x80u);
        memset(arena + sys280, 0, 0x40u);

        le_stf32(arena + es + 0x54u, 0.0f); // zero-speed path with w22=0 -> swapped=0 -> stats only
        le_st64(arena + es + 0x280u, (uint64_t)sys280);
        le_st64(arena + em + 0xa0u, (uint64_t)cfg_a0);
        le_st64(arena + em + 0x240u, (uint64_t)res240);
        le_st64(arena + em + 0x4a8u, (uint64_t)ext4a8);
        arena[cfg_a0 + 0x792u] = 0u; // CPU particle mode
        le_st32(arena + em + 0x2cu, 17u);
        le_st32(arena + em + 0x0cu, 3u);
        le_st32(arena + em + 0x490u, 5u);
        le_st32(arena + res240 + 0x340u, 2u); // stripe kind 2
        le_st64(arena + ext4a8 + 0x40u, (uint64_t)node1);
        le_st64(arena + node1 + 0x68u, 0ull);
        le_st64(arena + ext4a8 + 0x18u, 100ull);
        le_st64(arena + em + 0x9b8u, 200ull);
        le_st64(arena + em + 0x788u, 50ull);
        le_st64(arena + em + 0x838u, 1ull);
        le_st64(arena + em + 0x840u, 1ull);
        le_st64(arena + em + 0x848u, 11ull);
        arena[em + 0x880u + 0x3cu] = 1u;
        le_st64(arena + em + 0x880u, 1ull);
        le_st64(arena + em + 0x888u, 1ull);
        le_st64(arena + em + 0x890u, 22ull);
        le_st64(arena + em + 0x7b0u, 5ull);
        le_st64(arena + em + 0x830u, 7ull);

        g_dispatch_calls = 0;
        c.x[0] = (uint64_t)es;
        c.x[1] = (uint64_t)em;
        c.x[2] = 0ull; // w22=0
        c.x[3] = 0ull;
        c.x[4] = 0ull;
        c.x[5] = 0ull;
        hle_game_028d3860(&c);
        if (g_dispatch_calls != 0) return 20;
        if (le_ld32(arena + es + 0x188u + 0x04u) != 1u) return 21;
        if (le_ld32(arena + es + 0x188u + 0x10u) != 17u) return 22;
        if (le_ld32(arena + es + 0x188u + 0x28u) != 18u) return 23; // 17 + 1 linked node
        if (le_ld64(arena + es + 0x188u + 0x38u) != 200ull) return 24;
        if (le_ld64(arena + es + 0x188u + 0x40u) != (50ull + 100ull + 11ull + 22ull + 5ull + 7ull)) return 25;
        if (le_ld32(arena + es + 0x240u) != (1u << 5)) return 26;

        // 7b. Verify hle_game_028dfc50 integer dt {2, 3, 4} powf fast-path matches powf()
        uint32_t p_out = 0x06494000u, v_out = 0x06494020u, p_in = 0x06494040u;
        uint32_t v_in = 0x06494060u, p1e8 = 0x06494080u, r18 = 0x06494100u;
        le_st64(arena + res240 + 0x18u, (uint64_t)r18);
        arena[res240 + 3u] = 0u; // no extra fields
        le_stf32(arena + r18 + 0x70u, 0.5f); // exact binary drag = 0.5f
        le_st64(arena + em + 0x1e8u, (uint64_t)p1e8);
        le_stf32(arena + p1e8 + 0x0cu, 1.0f);
        le_stf32(arena + em + 0x72cu, 0.0f); // no gravity
        le_stf32(arena + v_in + 0u, 8.0f);
        le_stf32(arena + v_in + 4u, -4.0f);
        le_stf32(arena + v_in + 8u, 2.0f);
        le_stf32(arena + v_in + 12u, 0.0f);
        le_st64(arena + (uint32_t)c.sp, (uint64_t)v_in);
        static const float k_dts[3] = { 2.0f, 3.0f, 4.0f };
        static const float k_exp[3] = { 2.0f, 1.0f, 0.5f }; // 8.0 * 0.5^{2,3,4}
        for (int ti = 0; ti < 3; ti++) {
            le_stf32(arena + em + 0x48u, k_dts[ti]);
            c.x[1] = p_out; c.x[2] = v_out; c.x[3] = 0ull; c.x[4] = 0ull;
            c.x[5] = em; c.x[6] = 0ull; c.x[7] = p_in;
            hle_game_028dfc50(&c);
            if (le_ldf32(arena + v_out + 0u) != k_exp[ti]) return 27 + ti;
        }

        // 7c. Verify hle_game_028f0120 Q16 B#8 + Wave U U5 emotion VFX shields & distant ambient decimation
        // Setup live camera target at (0, 0, 0) via GOT 0x042e8158, EffectMgr+0x3ec = 0x7 via GOT 0x042e7db8,
        // and EventFlowMgr cutscene=0 via GOT 0x042d3d98.
        uint32_t r_slot = 0x06495000u, renderer = 0x06495100u, larr = 0x06495200u;
        uint32_t lyr0 = 0x06495300u, cam = 0x06495400u;
        uint32_t e_slot = 0x06495500u, eff_mgr = 0x06495600u;
        uint32_t efm_slot = 0x06495b00u, efm = 0x06496000u;
        le_st64(arena + 0x042e8158u, (uint64_t)r_slot);
        le_st64(arena + r_slot, (uint64_t)renderer);
        le_st32(arena + renderer + 0x20u, 1u);
        le_st64(arena + renderer + 0x28u, (uint64_t)larr);
        le_st64(arena + larr, (uint64_t)lyr0);
        le_st64(arena + lyr0 + 0x78u, (uint64_t)cam);
        le_stf32(arena + cam + 0x44u, 0.0f);
        le_stf32(arena + cam + 0x48u, 0.0f);
        le_stf32(arena + cam + 0x4cu, 0.0f);

        le_st64(arena + 0x042e7db8u, (uint64_t)e_slot);
        le_st64(arena + e_slot, (uint64_t)eff_mgr);
        le_st32(arena + eff_mgr + 0x3ecu, 0x7u); // groups 0, 1, 2 = 3D world; group 5 = UI!
        le_st32(arena + eff_mgr + 0x3f0u, 0u);

        le_st64(arena + 0x042d3d98u, (uint64_t)efm_slot);
        le_st64(arena + efm_slot, (uint64_t)efm);
        le_st64(arena + efm + 0x1da0u, 0ull); // cutscene OFF

        uint32_t vfx_sys = 0x06498000u, arr230 = 0x0649a000u, st16c8 = 0x0649a100u, fl1b8 = 0x0649a200u;
        memset(arena + vfx_sys, 0, 0x1800u);
        memset(arena + arr230, 0, 0x100u);
        memset(arena + st16c8, 0, 0x100u);
        memset(arena + fl1b8, 0, 0x400u);
        le_st64(arena + vfx_sys + 0x230u, (uint64_t)arr230);
        le_st64(arena + vfx_sys + 0x16c8u, (uint64_t)st16c8);
        le_st64(arena + vfx_sys + 0x1b8u, (uint64_t)fl1b8);

        // Configure steady-state mature looping world-space ambient EmitterSet `es` with 1 emitter `em`:
        //   mode792 = 0 (CPU), follow793 = 1 (ParticleFollowType_None = detached world-space),
        //   fin838 = 0 (looping), start_frame = 0, em->mFrame = 10.0f
        arena[cfg_a0 + 0x792u] = 0u;
        arena[cfg_a0 + 0x793u] = 1u;
        arena[cfg_a0 + 0x838u] = 0u;
        le_st32(arena + cfg_a0 + 0x83cu, 0u);
        le_stf32(arena + em + 0x44u, 10.0f);
        arena[em + 0x68cu] = 0u;

        le_st8(arena + es + 0x1au, 1u);   // active
        le_st8(arena + es + 0x1cu, 1u);   // live
        le_st8(arena + es + 0x19u, 0u);   // not fading
        le_st8(arena + es + 0x1eu, 0u);   // not manual-emit
        le_st64(arena + es + 0x170u, 0ull); // no delay kill
        le_stf32(arena + es + 0x58u, 10.0f); // mature age >= 4.0f
        le_st64(arena + es + 0x160u, (uint64_t)em);
        le_st64(arena + em + 0x80u, 0ull);
        le_st32(arena + es + 0x18cu, 1u);
        le_st32(arena + es + 0x240u, 1u << 5);
        le_st32(arena + es + 0x24u, 0u);  // group 0 (3D world)
        le_stf32(arena + es + 0xa0u, 50.0f); // dist_at = 50u (mid-distant -> 10 Hz / 1 in 3!)
        le_stf32(arena + es + 0xa4u, 0.0f);
        le_stf32(arena + es + 0xa8u, 0.0f);

        g_mock_dense = true;
        g_mock_gov_level = 3u;
        g_mock_cam_cut = false;

        // 7c-1. Mid-distant (50u) mature looping world-space ambient -> 10 Hz (2/6 runs, spd=3.0f), ZERO flicker!
        int runs_mid = 0;
        for (uint32_t f = 0u; f < 6u; f++) {
            g_mock_frame32 = f;
            g_vfx_d7d70_calls = 0;
            g_vfx_last_spd = -1.0f;
            le_st32(arena + fl1b8 + 0u, 0u);
            c.x[0] = vfx_sys; c.x[1] = 0ull; c.x[2] = es; c.x[3] = 1ull;
            uint32_t one = 0x3f800000u;
            le_st32(c.v[0].b, one);
            hle_game_028f0120(&c);
            if (c.x[0] != 1ull) return 30;
            if (le_ld32(arena + fl1b8 + 0u) != (1u << 5)) return 31; // ZERO flicker!
            if (g_vfx_d7d70_calls != 0) {
                runs_mid++;
                if (g_vfx_last_spd != 3.0f) return 32; // exact 3x time conservation!
            }
        }
        if (runs_mid != 2) return 33;

        // 7c-2. Far (90u) ambient at gov=3 -> 5 Hz (2/12 runs, spd=6.0f, Wave W Rank #7)!
        le_stf32(arena + es + 0xa0u, 90.0f);
        int runs_far = 0;
        for (uint32_t f = 0u; f < 12u; f++) {
            g_mock_frame32 = f;
            g_vfx_d7d70_calls = 0;
            c.x[0] = vfx_sys; c.x[1] = 0ull; c.x[2] = es; c.x[3] = 1ull;
            le_st32(c.v[0].b, 0x3f800000u);
            hle_game_028f0120(&c);
            if (g_vfx_d7d70_calls != 0) {
                runs_far++;
                if (g_vfx_last_spd != 6.0f) return 34;
            }
        }
        if (runs_far != 2) return 35;

        // 7c-3. Distant (50u) ambient at gov=1 -> 15 Hz (4/8 runs, spd=2.0f)!
        g_mock_gov_level = 1u;
        le_stf32(arena + es + 0xa0u, 50.0f);
        int runs_g1 = 0;
        for (uint32_t f = 0u; f < 8u; f++) {
            g_mock_frame32 = f;
            g_vfx_d7d70_calls = 0;
            c.x[0] = vfx_sys; c.x[1] = 0ull; c.x[2] = es; c.x[3] = 1ull;
            le_st32(c.v[0].b, 0x3f800000u);
            hle_game_028f0120(&c);
            if (g_vfx_d7d70_calls != 0) {
                runs_g1++;
                if (g_vfx_last_spd != 2.0f) return 36;
            }
        }
        if (runs_g1 != 4) return 37;
        g_mock_gov_level = 3u;
        le_stf32(arena + es + 0xa0u, 90.0f);

        // 7c-4. UI group (group 5, NOT in EffectMgr+0x3ec=0x7) at 90u -> STRICT 30 Hz (8/8 runs, spd=1.0f)!
        le_st32(arena + es + 0x24u, 5u);
        int runs_ui = 0;
        for (uint32_t f = 0u; f < 8u; f++) {
            g_mock_frame32 = f;
            g_vfx_d7d70_calls = 0;
            c.x[0] = vfx_sys; c.x[1] = 0ull; c.x[2] = es; c.x[3] = 1ull;
            le_st32(c.v[0].b, 0x3f800000u);
            hle_game_028f0120(&c);
            if (g_vfx_d7d70_calls != 0) {
                runs_ui++;
                if (g_vfx_last_spd != 1.0f) return 38;
            }
        }
        if (runs_ui != 8) return 39;

        // 7c-5. Foreground (15u and exact boundary 35.0u <= 35u) at gov=3 && dense -> STRICT 30 Hz (8/8 runs, spd=1.0f)!
        le_st32(arena + es + 0x24u, 0u);
        static const float k_fg_dists[2] = { 15.0f, 35.0f };
        for (int di = 0; di < 2; di++) {
            le_stf32(arena + es + 0xa0u, k_fg_dists[di]);
            int runs_near = 0;
            for (uint32_t f = 0u; f < 8u; f++) {
                g_mock_frame32 = f;
                g_vfx_d7d70_calls = 0;
                c.x[0] = vfx_sys; c.x[1] = 0ull; c.x[2] = es; c.x[3] = 1ull;
                le_st32(c.v[0].b, 0x3f800000u);
                hle_game_028f0120(&c);
                if (g_vfx_d7d70_calls != 0) {
                    runs_near++;
                    if (g_vfx_last_spd != 1.0f) return 40;
                }
            }
            if (runs_near != 8) return 41;
        }

        // 7c-6. Cutscene / dialogue active (ev == 1: efm+0x1da0 != 0) at 90u -> STRICT 30 Hz (8/8 runs, spd=1.0f)!
        le_stf32(arena + es + 0xa0u, 90.0f);
        le_st64(arena + efm + 0x1da0u, 1ull);
        int runs_cut = 0;
        for (uint32_t f = 0u; f < 8u; f++) {
            g_mock_frame32 = f;
            g_vfx_d7d70_calls = 0;
            c.x[0] = vfx_sys; c.x[1] = 0ull; c.x[2] = es; c.x[3] = 1ull;
            le_st32(c.v[0].b, 0x3f800000u);
            hle_game_028f0120(&c);
            if (g_vfx_d7d70_calls != 0) {
                runs_cut++;
                if (g_vfx_last_spd != 1.0f) return 42;
            }
        }
        if (runs_cut != 8) return 43;
        le_st64(arena + efm + 0x1da0u, 0ull);

        // 7c-7. !steady_state (delay-kill active [es+0x170] != 0, kill timer [es+0x178]=10) at 90u -> STRICT 30 Hz!
        le_st64(arena + es + 0x170u, 1ull);
        le_st32(arena + es + 0x178u, 10u);
        int runs_kill = 0;
        for (uint32_t f = 0u; f < 4u; f++) {
            g_mock_frame32 = f;
            g_vfx_d7d70_calls = 0;
            c.x[0] = vfx_sys; c.x[1] = 0ull; c.x[2] = es; c.x[3] = 1ull;
            le_st32(c.v[0].b, 0x3f800000u);
            hle_game_028f0120(&c);
            if (g_vfx_d7d70_calls != 0) {
                runs_kill++;
                if (g_vfx_last_spd != 1.0f) return 44;
            }
        }
        if (runs_kill != 4 || le_ld32(arena + es + 0x178u) != 6u) return 45;
        le_st64(arena + es + 0x170u, 0ull);
        le_st32(arena + es + 0x178u, 0u);

        // 7c-8. Finite-burst (`fin838 == 1`) at 90u -> STRICT 30 Hz (4/4 runs, spd=1.0f)!
        arena[cfg_a0 + 0x838u] = 1u;
        int runs_fin = 0;
        for (uint32_t f = 0u; f < 4u; f++) {
            g_mock_frame32 = f;
            g_vfx_d7d70_calls = 0;
            c.x[0] = vfx_sys; c.x[1] = 0ull; c.x[2] = es; c.x[3] = 1ull;
            le_st32(c.v[0].b, 0x3f800000u);
            hle_game_028f0120(&c);
            if (g_vfx_d7d70_calls != 0) {
                runs_fin++;
                if (g_vfx_last_spd != 1.0f) return 46;
            }
        }
        if (runs_fin != 4) return 47;
        arena[cfg_a0 + 0x838u] = 0u;

        // 7c-9. Bone/emitter-following (`follow793 == 0` full-follow & `follow793 == 2` pos-follow) at 90u -> STRICT 30 Hz!
        static const uint8_t k_follow_modes[2] = { 0u, 2u };
        for (int fi = 0; fi < 2; fi++) {
            arena[cfg_a0 + 0x793u] = k_follow_modes[fi];
            int runs_fol = 0;
            for (uint32_t f = 0u; f < 4u; f++) {
                g_mock_frame32 = f;
                g_vfx_d7d70_calls = 0;
                c.x[0] = vfx_sys; c.x[1] = 0ull; c.x[2] = es; c.x[3] = 1ull;
                le_st32(c.v[0].b, 0x3f800000u);
                hle_game_028f0120(&c);
                if (g_vfx_d7d70_calls != 0) {
                    runs_fol++;
                    if (g_vfx_last_spd != 1.0f) return 48;
                }
            }
            if (runs_fol != 4) return 49;
        }
        arena[cfg_a0 + 0x793u] = 1u;

        // 7c-10. GPU-SO (`mode792 == 2`) at 90u -> STRICT 30 Hz (4/4 runs, spd=1.0f)!
        arena[cfg_a0 + 0x792u] = 2u;
        int runs_so = 0;
        for (uint32_t f = 0u; f < 4u; f++) {
            g_mock_frame32 = f;
            g_vfx_d7d70_calls = 0;
            c.x[0] = vfx_sys; c.x[1] = 0ull; c.x[2] = es; c.x[3] = 1ull;
            le_st32(c.v[0].b, 0x3f800000u);
            hle_game_028f0120(&c);
            if (g_vfx_d7d70_calls != 0) {
                runs_so++;
                if (g_vfx_last_spd != 1.0f) return 50;
            }
        }
        if (runs_so != 4) return 51;
        arena[cfg_a0 + 0x792u] = 0u;

        // 7c-11. Delayed-start sub-emitter on 2nd node in linked list (`em->next == em2`, `start_frame = 11`) at 90u:
        //        mFrame == 10.0f (< 11) and mFrame == 11.0f (exact firing frame) -> STRICT 30 Hz (4/4 runs, spd=1.0f)!
        //        mFrame == 12.0f (> 11) -> resumes distant ambient 7.5 Hz (2/8 runs, spd=4.0f)!
        uint32_t em2 = 0x0649b000u, cfg2 = 0x0649c000u;
        memset(arena + em2, 0, 0xa00u);
        memset(arena + cfg2, 0, 0x900u);
        le_st64(arena + em + 0x80u, (uint64_t)em2);
        le_st64(arena + em2 + 0x80u, 0ull);
        le_st64(arena + em2 + 0xa0u, (uint64_t)cfg2);
        le_st64(arena + em2 + 0x240u, (uint64_t)res240);
        le_st64(arena + em2 + 0x4a8u, (uint64_t)ext4a8);
        arena[cfg2 + 0x792u] = 1u; // GPU-stateless
        arena[cfg2 + 0x793u] = 1u; // world-space non-following
        arena[cfg2 + 0x838u] = 0u; // looping
        le_st32(arena + cfg2 + 0x83cu, 11u); // delayed start_frame = 11!
        static const float k_pre_frames[2] = { 10.0f, 11.0f };
        for (int pi = 0; pi < 2; pi++) {
            le_stf32(arena + em2 + 0x44u, k_pre_frames[pi]);
            int runs_del = 0;
            for (uint32_t f = 0u; f < 4u; f++) {
                g_mock_frame32 = f;
                g_vfx_d7d70_calls = 0;
                c.x[0] = vfx_sys; c.x[1] = 0ull; c.x[2] = es; c.x[3] = 1ull;
                le_st32(c.v[0].b, 0x3f800000u);
                hle_game_028f0120(&c);
                if (g_vfx_d7d70_calls != 0) {
                    runs_del++;
                    if (g_vfx_last_spd != 1.0f) return 52;
                }
            }
            if (runs_del != 4) return 53;
        }
        le_stf32(arena + em2 + 0x44u, 12.0f); // past start_frame -> distant ambient decimates cleanly (5 Hz, spd=6.0f)!
        int runs_post = 0;
        for (uint32_t f = 0u; f < 12u; f++) {
            g_mock_frame32 = f;
            g_vfx_d7d70_calls = 0;
            c.x[0] = vfx_sys; c.x[1] = 0ull; c.x[2] = es; c.x[3] = 1ull;
            le_st32(c.v[0].b, 0x3f800000u);
            hle_game_028f0120(&c);
            if (g_vfx_d7d70_calls != 0) {
                runs_post++;
                if (g_vfx_last_spd != 6.0f) return 54;
            }
        }
        if (runs_post != 2) return 55;
        le_st64(arena + em + 0x80u, 0ull);

        // 7c-12. Non-island (CharaMake/Airport/Interior: dense=false) -> 100% 30 Hz (4/4 runs, spd=1.0f)!
        g_mock_dense = false;
        int runs_int = 0;
        for (uint32_t f = 0u; f < 4u; f++) {
            g_mock_frame32 = f;
            g_vfx_d7d70_calls = 0;
            c.x[0] = vfx_sys; c.x[1] = 0ull; c.x[2] = es; c.x[3] = 1ull;
            le_st32(c.v[0].b, 0x3f800000u);
            hle_game_028f0120(&c);
            if (g_vfx_d7d70_calls != 0) {
                runs_int++;
                if (g_vfx_last_spd != 1.0f) return 56;
            }
        }
        if (runs_int != 4) return 57;
    }

    return 0;
}
""")
    wrap_c = tmp_dir / "t40_native_wrap.c"
    t40_src = (ROOT / "runtime" / "hle" / "game_hot_hle_t40_render_jq.c").as_posix()
    wrap_c.write_text(f'#include "rt.h"\n#undef ACNH_HOT\n#define ACNH_HOT\n#include "{t40_src}"\n')
    lib_path = tmp_dir / "libt40_native.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'nvn'}",
        str(wrap_c),
        str(native_c),
        "-lm",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    assert res.returncode == 0, f"Native fastpath compile failed:\n{res.stdout}\n{res.stderr}"
    lib = ctypes.CDLL(str(lib_path))
    lib.run_native_checks.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32]
    lib.run_native_checks.restype = ctypes.c_int

    img, sz = load_relocated_nso(main_nso, MAIN_BASE)
    arena = (ctypes.c_uint8 * ARENA_SIZE)()
    ctypes.memmove(ctypes.addressof(arena) + MAIN_BASE, img, sz)
    slot_map = struct.unpack_from("<Q", img, 0x04317b10 - MAIN_BASE)[0]
    slot_flush = struct.unpack_from("<Q", img, 0x04317b18 - MAIN_BASE)[0]
    slot_tls = struct.unpack_from("<Q", img, 0x042d2198 - MAIN_BASE)[0]
    rc = lib.run_native_checks(ctypes.addressof(arena), slot_map, slot_flush, slot_tls)
    assert rc == 0, f"Native Wii U fastpath check failed with code {rc}!"
    print("  [PASS] Native non-standalone fast paths (0x028fa070/0x02965b80 NVN + 0x02b52450 TLS/tick: 0 rt_dispatch!)")


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert main_nso.exists(), f"Missing NSO: {main_nso}"

    with tempfile.TemporaryDirectory(prefix="t40_test_") as td:
        lib = compile_host_lib(Path(td))
        n_tbl = lib.test_t40_count()
        expected_pcs = {lib.test_t40_pc(i) for i in range(n_tbl)}
        print(f"Compiled game_hot_hle_t40_render_jq.c ({n_tbl} registered HLE entries). Loading NSO...")

        h = Harness(main_nso, lib)
        test_section_a(h)
        test_section_b(h)
        test_section_c(h)
        test_section_d(h)
        test_section_e(h)
        test_section_f(h)
        test_native_fastpaths(Path(td), main_nso)

        missing = expected_pcs - h.tested_pcs
        assert not missing, f"Untested PCs in t40 table: {[hex(x) for x in sorted(missing)]}"
        print(f"\nALL {len(expected_pcs)}/{n_tbl} T40 RENDER+JQ HLE FUNCTIONS PASSED 100% 0-ULP "
              f"UNICORN DIFFERENTIAL VERIFICATION ({h.passed} cases + native fast-path audit)!")


if __name__ == "__main__":
    main()
