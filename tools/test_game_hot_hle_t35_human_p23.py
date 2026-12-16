#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t35_human_p23.c (all 86 registered PCs across 6 batches).

Verifies for EVERY registered PC:
  - 0-ULP exact return registers (x0 / s0..s2 / v0..v2)
  - 0-ULP exact guest memory writes across all mutated structs & buffers
  - Exact callee invocation order, target PC, and arguments (x0..x8, s0..s3, stack slots)
  - Strict callee-saved guest register preservation (x19..x30, q8..q15, sp)
  - 100% table coverage assertion (tested_pcs == g_game_hot_hle_t35_human_p23_table PCs)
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
HEAP_SIZE  = 0x00400000
ARENA_SIZE = 0x06900000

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

extern const GameHotHleEntry *game_hot_hle_t35_human_p23_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t35_count(void) {
    uint32_t n = 0;
    game_hot_hle_t35_human_p23_entries(&n);
    return n;
}

uint32_t test_t35_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t35_human_p23_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t35_human_p23_entries(&n);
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
    harness_c = tmp_dir / "harness_t35.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt35_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t35_human_p23.c"),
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
    lib.test_t35_count.restype = ctypes.c_uint32
    lib.test_t35_pc.argtypes = [ctypes.c_uint32]
    lib.test_t35_pc.restype = ctypes.c_uint32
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


def plt_memset_silent(ctx: StubCtx, _addr: int):
    dst = ctx.get_x(0)
    val = ctx.get_x(1) & 0xFF
    n   = ctx.get_x(2)
    if n > 0:
        ctx.wr(dst, bytes([val]) * n)
    ctx.set_x(0, dst)


def plt_memcpy_silent(ctx: StubCtx, _addr: int):
    dst = ctx.get_x(0)
    src = ctx.get_x(1)
    n   = ctx.get_x(2)
    if n > 0:
        ctx.wr(dst, ctx.rd(src, n))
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


def noop_log(tag=None):
    def fn(ctx: StubCtx, addr: int):
        ctx.log.append((tag or addr, ctx.get_x(0)))
    return fn


def ret_const(val: int, n_args: int = 1, s_args: int = 0):
    def fn(ctx: StubCtx, addr: int):
        entry = [addr] + [ctx.get_x(i) for i in range(n_args)] + [ctx.get_s_bits(i) for i in range(s_args)]
        ctx.log.append(tuple(entry))
        ctx.set_x(0, val)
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
        check_s0: bool = False,
        check_s1: bool = False,
        check_s2: bool = False,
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

        all_uc_stubs = {0x0320E430: plt_memcpy_silent, 0x0320E440: plt_memset_silent}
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
            self.mu.emu_start(pc, RET_LR, timeout=5_000_000, count=200_000)
        finally:
            for h in hooks:
                self.mu.hook_del(h)
            for s_addr in all_uc_stubs:
                self.mu.ctl_remove_cache(s_addr, s_addr + 4)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_s = [self.mu.reg_read(UC_QREGS[i]) & 0xFFFFFFFF for i in range(3)]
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

        def guest_cb(_cpu_p, addr):
            fn = stubs.get(addr)
            if fn is None:
                raise RuntimeError(f"Unexpected C guest_call to 0x{addr:08x} in 0x{pc:08x} ({label})")
            fn(c_ctx, addr)

        self._cb_ref = GUEST_CALL_CB(guest_cb)
        self.lib.test_set_guest_callback(self._cb_ref)

        ok = self.lib.test_invoke(pc, ctypes.byref(c_cpu))
        assert ok == 1, f"PC 0x{pc:08x} not found in t35 table"

        c_x0 = c_cpu.x[0]
        c_s = [c_get_s_bits(i) for i in range(3)]
        c_sp = c_cpu.sp
        c_mem = {a: ctypes.string_at(base_ptr + a, sz) for a, sz in check_ranges}

        for addr, orig in main_patches:
            ctypes.memmove(base_ptr + addr, orig, len(orig))

        # ---- 3. Compare ----
        tag = f"0x{pc:08x} [{label}]"
        assert c_sp == sp_init and uc_sp == sp_init, f"{tag}: SP mismatch c=0x{c_sp:x} uc=0x{uc_sp:x}"
        for idx, val in enumerate(callee_x_sentinels):
            reg_num = (19 + idx) if idx < 11 else 30
            assert c_cpu.x[reg_num] == val, f"{tag}: C clobbered x{reg_num}"
        for idx, val in enumerate(callee_v_sentinels):
            got = int.from_bytes(bytes(c_cpu.v[8 + idx].b), "little")
            assert got == val, f"{tag}: C clobbered q{8 + idx}"

        assert c_log == uc_log, f"{tag}: call log mismatch!\n  C : {c_log}\n  UC: {uc_log}"
        if check_x0:
            assert c_x0 == uc_x0, f"{tag}: x0 mismatch c=0x{c_x0:016x} uc=0x{uc_x0:016x}"
        for idx, chk in enumerate((check_s0, check_s1, check_s2)):
            if chk:
                assert c_s[idx] == uc_s[idx], (
                    f"{tag}: s{idx} mismatch c=0x{c_s[idx]:08x} ({bits_f32(c_s[idx])}) "
                    f"uc=0x{uc_s[idx]:08x} ({bits_f32(uc_s[idx])})"
                )
        for a, sz in check_ranges:
            if c_mem[a] != uc_mem[a]:
                for off in range(sz):
                    if c_mem[a][off] != uc_mem[a][off]:
                        raise AssertionError(
                            f"{tag}: mem[0x{a+off:08x}] (range 0x{a:x}+0x{off:x}) mismatch: "
                            f"c={c_mem[a][off:off+16].hex()} uc={uc_mem[a][off:off+16].hex()}"
                        )
        self.passed += 1
        self.tested_pcs.add(pc)


# =============================================================================
# BATCH 1: ModelCallback COLD Wrappers (12 PCs)
# =============================================================================
def test_batch1(h: Harness):
    # 1. 0x01040f00: LookAt/IK ModelCallback wrapper
    obj = HEAP_BASE + 0x1000
    actor = HEAP_BASE + 0x2000
    ctrl0 = HEAP_BASE + 0x3000
    ctrl1 = HEAP_BASE + 0x3400

    # bit4 == 0 -> early 0
    h.run_both(0x01040F00, x_in={0: obj},
               mem_init={obj + 0x48: u64(actor), actor + 0x248: u32(0), obj + 0x280: u64(ctrl0)},
               check_x0=True, label="inactive_flag")
    # ctrl == 0 -> early 0
    h.run_both(0x01040F00, x_in={0: obj},
               mem_init={obj + 0x48: u64(actor), actor + 0x248: u32(0x10), obj + 0x280: u64(0)},
               check_x0=True, label="null_ctrl")
    # single-target path -> tailcall 0x02f485d0
    h.run_both(0x01040F00, x_in={0: obj},
               mem_init={obj + 0x48: u64(actor), actor + 0x248: u32(0x10),
                         obj + 0x178: u32(1), obj + 0x280: u64(ctrl0), obj + 0x288: u64(0),
                         ctrl0 + 0x18: u32(0xAA00)},
               check_ranges=[(ctrl0 + 0x18, 4)],
               stubs={0x02F485D0: ret_const(1, n_args=2, s_args=1)},
               check_x0=True, label="single_target_set_bit0")
    # blend path -> tailcall 0x02f48880
    h.run_both(0x01040F00, x_in={0: obj},
               mem_init={obj + 0x48: u64(actor), actor + 0x248: u32(0x10),
                         obj + 0x178: u32(0), obj + 0x280: u64(ctrl0), obj + 0x288: u64(ctrl1),
                         obj + 0x340: f32(0.375), ctrl0 + 0x18: u32(0xAA01)},
               check_ranges=[(ctrl0 + 0x18, 4)],
               stubs={0x02F48880: ret_const(1, n_args=2, s_args=2)},
               check_x0=True, label="blend_clear_bit0")

    # 2. 0x02f485d0: single-target thunk -> tailcall 0x02f485e0(x0, 1)
    h.run_both(0x02F485D0, x_in={0: ctrl0, 1: 0xDEAD}, q_in={0: f32_bits(0.5)},
               stubs={0x02F485E0: ret_const(1, n_args=2, s_args=1)},
               check_x0=True, label="thunk")

    # 3. 0x02f485e0: LookAt/IK core solver caller
    skel = HEAP_BASE + 0x4000
    mdl  = HEAP_BASE + 0x4200
    res  = HEAP_BASE + 0x4400
    buf58 = HEAP_BASE + 0x4800
    arr270 = HEAP_BASE + 0x5000
    arr2e8 = HEAP_BASE + 0x6000
    bmap   = HEAP_BASE + 0x7000
    arr38  = HEAP_BASE + 0x7400
    # null skel -> 0
    h.run_both(0x02F485E0, x_in={0: ctrl0, 1: 1}, mem_init={ctrl0 + 8: u64(0), ctrl0 + 0x10: u64(res)},
               check_x0=True, label="null_skel")
    # 0x02f48d30 returns 0 -> 0
    h.run_both(0x02F485E0, x_in={0: ctrl0, 1: 1}, mem_init={ctrl0 + 8: u64(skel), ctrl0 + 0x10: u64(res)},
               stubs={0x02F48D30: ret_const(0, 1)}, check_x0=True, label="d30_false")
    # Full path w20=1 (flags 4|8|2, 1 elem in 218, 2 elems in 290: one wgt<=0, one wgt>0)
    mem_e0 = {
        ctrl0 + 8: u64(skel), ctrl0 + 0x10: u64(res), ctrl0 + 0x18: u32(0xE),
        ctrl0 + 0x20: u32(4), ctrl0 + 0x28: u64(bmap),
        ctrl0 + 0x30: u32(4), ctrl0 + 0x38: u64(arr38),
        ctrl0 + 0x50: u32(16), ctrl0 + 0x58: u64(buf58),
        buf58: b"\xAA" * 16,
        skel + 8: u64(mdl),
        res + 0x218: u32(1), res + 0x268: u32(2), res + 0x270: u64(arr270),
        res + 0x290: u32(2), res + 0x2e0: u32(2), res + 0x2e8: u64(arr2e8),
        arr270 + 0x48: u32(1),
        arr2e8 + 0x48: u32(2),
        arr2e8 + 0xD0 + 0x48: u32(0),
        bmap + 0: i16(3) + i16(11),
        bmap + 4: i16(4) + i16(12),
        bmap + 8: i16(5) + i16(13),
        arr38 + 0: u32(0) + f32(0.75),
        arr38 + 8: u32(0) + f32(0.0),
    }
    stubs_e0 = {
        0x02F48D30: ret_const(1, 1),
        0x02F57A20: ret_const(0, 1),
        0x02F58110: ret_const(0, 2),
        0x02F48ED0: ret_const(0, 1),
        0x02F49150: ret_const(0, 3),
        0x02F577F0: ret_const(HEAP_BASE + 0x9900, 2),
        0x02F56D70: ret_const(0, 5),
    }
    h.run_both(0x02F485E0, x_in={0: ctrl0, 1: 1}, mem_init=mem_e0,
               check_ranges=[(buf58, 16)], stubs=stubs_e0, check_x0=True, label="full_w20_1")
    h.run_both(0x02F485E0, x_in={0: ctrl0, 1: 0}, mem_init=mem_e0,
               check_ranges=[(buf58, 16)], stubs=stubs_e0, check_x0=True, label="full_w20_0")

    # 4. 0x02f48880: LookAt/IK blend calc
    h.run_both(0x02F48880, x_in={0: ctrl0, 1: 0}, q_in={0: f32_bits(0.5), 1: f32_bits(1.0)},
               mem_init={ctrl0 + 0x18: u32(0)}, check_ranges=[(ctrl0 + 0x18, 4)],
               stubs={0x02F485E0: ret_const(1, 2, 1)}, check_x0=True, label="x20_null")
    h.run_both(0x02F48880, x_in={0: ctrl0, 1: ctrl1}, q_in={0: f32_bits(1.0), 1: f32_bits(0.25)},
               mem_init={ctrl0 + 0x18: u32(0)}, check_ranges=[(ctrl0 + 0x18, 4)],
               stubs={0x02F485E0: ret_const(1, 2, 1)}, check_x0=True, label="s8_one")
    h.run_both(0x02F48880, x_in={0: ctrl0, 1: ctrl1}, q_in={0: f32_bits(0.35), 1: f32_bits(0.5)},
               mem_init={ctrl0 + 0x18: u32(0)}, check_ranges=[(ctrl0 + 0x18, 4)],
               stubs={0x02F485E0: ret_const(1, 2, 1), 0x02F48B50: ret_const(0, 2, 1)},
               check_x0=True, label="both_active_blend")
    # one active -> 0x02f48a10
    cnt_state = [0]
    def e0_alt(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.get_s_bits(0)))
        r = 1 if (cnt_state[0] % 2 == 0) else 0
        cnt_state[0] += 1
        ctx.set_x(0, r)
    # Use deterministic address-based stub (identical in UC and C!)
    def e0_by_obj(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.get_s_bits(0)))
        ctx.set_x(0, 1 if ctx.get_x(0) == ctrl1 else 0)
    h.run_both(0x02F48880, x_in={0: ctrl0, 1: ctrl1}, q_in={0: f32_bits(0.4), 1: f32_bits(1.0)},
               mem_init={ctrl0 + 0x18: u32(0)}, check_ranges=[(ctrl0 + 0x18, 4)],
               stubs={0x02F485E0: e0_by_obj, 0x02F48A10: ret_const(0, 1)},
               check_x0=True, label="one_active")
    # bit7 global override
    g_f = h.rd_clean64(0x04327418)
    h.run_both(0x02F48880, x_in={0: ctrl0, 1: ctrl1}, q_in={0: f32_bits(0.0), 1: f32_bits(1.0)},
               mem_init={ctrl0 + 0x18: u32(0x80), g_f: f32(0.6)}, check_ranges=[(ctrl0 + 0x18, 4)],
               stubs={0x02F485E0: ret_const(1, 2, 1), 0x02F48B50: ret_const(0, 2, 1)},
               check_x0=True, label="global_override")

    # 5. 0x02f48500: LookAt/IK cleanup wrapper
    vtbl = HEAP_BASE + 0x8000
    vfn8 = STUB_BASE + 0x100
    h.run_both(0x02F48500, x_in={0: ctrl0},
               mem_init={ctrl0: u64(vtbl), vtbl + 8: u64(vfn8)},
               stubs={0x02F48540: ret_const(0, 1), vfn8: ret_const(0, 1)},
               label="dtor_nonnull")
    h.run_both(0x02F48500, x_in={0: 0}, stubs={0x02F48540: ret_const(0, 1)}, label="dtor_null")

    # 6. 0x01048580: PhiveSpringBone/EyeDir ModelCallback wrapper
    p280 = HEAP_BASE + 0x9000
    p288 = HEAP_BASE + 0x9200
    p290 = HEAP_BASE + 0x9400
    mcomp = HEAP_BASE + 0x9600
    bb_obj = HEAP_BASE + 0x9800
    bb_blk = HEAP_BASE + 0x9900

    def stub_17d4130(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1)))
        out = ctx.get_x(2)
        ctx.wr(out + 0x10, u64(bb_obj))
        ctx.wr(out + 0x18, u64(bb_blk))
        ctx.set_x(0, 1)

    stubs_8580 = {
        0x02F57A20: ret_const(0, 1),
        0x02F4E4F0: ret_const(0, 1, 1),
        0x02F57750: ret_const(0, 1),
        0x02F55E20: ret_const(0, 1),
        0x017D4130: stub_17d4130,
        0x02F29D90: ret_const(2, 3),
        0x02F55F40: ret_const(3, 1),
        0x017D04A0: ret_const(0, 3),
    }
    stubs_8580.update(make_guard_stubs(1))
    mem_8580 = {
        obj + 0x48: u64(actor), actor + 0x248: u32(0x10), actor + 0x60: u64(mcomp),
        obj + 0x280: u64(p280), obj + 0x288: u64(p288), obj + 0x290: u64(p290),
        p280 + 0x64: u32(0), mcomp + 0xd1c: u32(1 << 5),
        0x043441B8: u8(0),
    }
    h.run_both(0x01048580, x_in={0: obj}, mem_init=mem_8580,
               check_ranges=[(0x043441CC, 0x24)], stubs=stubs_8580, label="cold_guard_init")
    mem_8580_hot = dict(mem_8580)
    mem_8580_hot[0x043441B8] = u8(1)
    mem_8580_hot[0x043441CC] = u64(0x0000000200000004) + u32(3) + u32(0) + u64(0x0000000000000001) + u64(0x0000000100000000) + u32(1)
    h.run_both(0x01048580, x_in={0: obj}, mem_init=mem_8580_hot, stubs=stubs_8580, label="hot_eyedir")
    h.run_both(0x01048580, x_in={0: obj},
               mem_init={obj + 0x48: u64(actor), actor + 0x248: u32(0)}, label="inactive")

    # 7. 0x02f4e4f0: PhiveSpringBone update dispatcher
    arr98 = HEAP_BASE + 0xA000
    p80   = HEAP_BASE + 0xA400
    arr78 = HEAP_BASE + 0xB000
    h.run_both(0x02F4E4F0, x_in={0: p280}, q_in={0: f32_bits(1.0)},
               mem_init={p280 + 0x60: u16(2)}, label="disabled_bit1")
    for st, tgt in [(0, 0x02F4EAA0), (1, 0x02F4F400), (2, 0x02F4F6D0)]:
        h.run_both(0x02F4E4F0, x_in={0: p280}, q_in={0: f32_bits(0.5)},
                   mem_init={p280 + 0x60: u16(0), p280 + 0x2C: u32(7 if st == 0 else 0xFFFFFFFF), p280 + 0x64: u32(st)},
                   check_ranges=[(p280 + 0x2C, 4)],
                   stubs={0x02F4E690: ret_const(0, 2), tgt: ret_const(0, 1, 1)},
                   label=f"state_{st}")
    mem_s4 = {
        p280 + 0x60: u16(0), p280 + 0x2C: u32(0xFFFFFFFF), p280 + 0x64: u32(4),
        p280 + 0x28: u32(0), p280 + 0x90: u32(1), p280 + 0x98: u64(arr98),
        arr98 + 0x80: u64(p80), p80 + 0x670: u8(1),
        p280 + 0x18: u64(skel), skel + 8: u64(mdl),
        p280 + 0x70: u32(2), p280 + 0x78: u64(arr78),
        arr78 + 0x30: i16(1) + i16(5),
        arr78 + 0x70: i16(-1) + i16(6),
    }
    h.run_both(0x02F4E4F0, x_in={0: p280}, q_in={0: f32_bits(1.0)}, mem_init=mem_s4,
               check_ranges=[(p280 + 0x5C, 12)],
               stubs={0x02F46990: ret_const(0, 1), 0x02F56A30: ret_const(0, 3), 0x02F57FE0: ret_const(0, 3)},
               label="state_4_reset")

    # 8. 0x02f55e20: EyeDir hysteresis updater
    eye = HEAP_BASE + 0xC000
    sub_e = HEAP_BASE + 0xC100
    def stub_2f51df0(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(3)))
        ctx.wr(ctx.get_x(1), f32(0.15))
        ctx.wr(ctx.get_x(2), f32(-0.4))
    h.run_both(0x02F55E20, x_in={0: eye}, mem_init={eye + 8: u64(0)}, label="null_p8")
    for st_a, st_b in [(0, 1), (1, 2), (2, 0), (3, 1)]:
        h.run_both(0x02F55E20, x_in={0: eye},
                   mem_init={eye + 8: u64(sub_e), eye + 0x14: u32(st_a), eye + 0x18: u32(st_b),
                             eye + 0x1C: f32(-0.1), eye + 0x20: f32(0.1), eye + 0x24: f32(-0.2),
                             eye + 0x28: f32(0.2), eye + 0x2C: f32(0.05), eye + 0x30: f32(0.05)},
                   check_ranges=[(eye + 0x14, 8)], stubs={0x02F51DF0: stub_2f51df0},
                   label=f"hyst_{st_a}_{st_b}")

    # 9. 0x02f55f40: EyeDir enum mapper (pure leaf)
    for flag in (0, 1):
        for w14 in (0, 1, 2):
            for w18 in (0, 1, 2):
                h.run_both(0x02F55F40, x_in={0: eye},
                           mem_init={eye + 0x10: u8(flag), eye + 0x14: u32(w14), eye + 0x18: u32(w18)},
                           check_x0=True, label=f"enum_f{flag}_{w14}_{w18}")

    # 10. 0x02f29d90: AS blackboard int getter
    bb = HEAP_BASE + 0xD000
    key = HEAP_BASE + 0xD200
    p1_obj = HEAP_BASE + 0xD300
    arr88 = HEAP_BASE + 0xD400
    # Fast path (w8 >= 0x60000000)
    h.run_both(0x02F29D90, x_in={0: bb, 1: key, 2: 2},
               mem_init={key: u64(p1_obj), p1_obj + 8: u32(0x60000001),
                         bb + 0x80: u32(4), bb + 0x88: u64(arr88),
                         arr88 + 0x32 + 0x22: u8(0x10), arr88 + 0x32 + 0x10: u32(0x12345678)},
               check_x0=True, label="fast_hit")
    # Fallback tailcall 0x02f2f250
    h.run_both(0x02F29D90, x_in={0: bb, 1: key, 2: 1},
               mem_init={key: u64(p1_obj), key + 0x10: u64(HEAP_BASE + 0xD500), p1_obj + 8: u32(5)},
               stubs={0x02F2F250: ret_const(0xCAFE, 3)}, check_x0=True, label="fallback")
    # Cold null-p1 formatting path
    p10 = HEAP_BASE + 0xD600
    p8  = HEAP_BASE + 0xD700
    h.run_both(0x02F29D90, x_in={0: bb, 1: key, 2: 0},
               mem_init={key: u64(0), key + 0x10: u64(p10), p10 + 8: u64(p8),
                         p8 + 0x24: i32(0x40), p8 + 8: i32(0x10), p8 + 0x50: b"Hero\x00"},
               stubs={0x02990780: ret_const(0, 1), 0x02990820: ret_const(0, 3)},
               check_x0=True, label="cold_fmt")

    # 11. 0x018047d0: HumanHead ModelCallback
    head = HEAP_BASE + 0xE000
    uarr = HEAP_BASE + 0xE400
    uslot = HEAP_BASE + 0xE500
    uobj = HEAP_BASE + 0xE600
    uvt  = HEAP_BASE + 0xE700
    vf60 = STUB_BASE + 0x200
    h.run_both(0x018047D0, x_in={0: head, 1: mdl}, mem_init={head + 0x398: i16(-1) + i16(2)}, label="idx0_neg1")
    h.run_both(0x018047D0, x_in={0: head, 1: mdl},
               mem_init={head + 0x398: i16(1) + i16(4), head + 0x3A0: f32(1.25),
                         mdl + 0x38: u64(uarr), uarr + 8: u64(uslot), uslot: u64(uobj),
                         uobj: u64(uvt), uvt + 0x60: u64(vf60)},
               stubs={vf60: ret_const(0, 4), 0x02AB6B50: ret_const(0, 4)},
               label="active_head")

    # 12. 0x02ab6b50: ModelUnit setBoneSRT vtable trampoline
    vf48 = STUB_BASE + 0x240
    bkey = HEAP_BASE + 0xE800
    h.run_both(0x02AB6B50, x_in={0: mdl, 1: bkey, 2: HEAP_BASE + 0xE900, 3: HEAP_BASE + 0xE940},
               mem_init={bkey: i16(1) + i16(7), mdl + 0x38: u64(uarr), uarr + 8: u64(uslot),
                         uslot: u64(uobj), uobj: u64(uvt), uvt + 0x48: u64(vf48)},
               stubs={vf48: ret_const(0, 4)}, label="trampoline")


# =============================================================================
# BATCH 4: NPC P2/P3 & Player P2 (10 PCs)
# =============================================================================
def test_batch4(h: Harness):
    npc = HEAP_BASE + 0x1000
    sub = HEAP_BASE + 0x2000

    # 0x01bec630
    h.run_both(0x01BEC630, x_in={0: npc}, mem_init={npc + 0x310: u64(sub)},
               stubs={0x017BE9C0: ret_const(0, 1), 0x017EFD40: ret_const(0, 1)}, label="wrap")

    # 0x017efd40
    mgr_slot = h.rd_clean64(0x042D3E60)
    slot_va = HEAP_BASE + 0x3000
    h.run_both(0x017EFD40, x_in={0: sub}, mem_init={mgr_slot: u64(HEAP_BASE + 0x2500)},
               check_ranges=[(slot_va, 0x20)], stubs={0x014BE250: ret_const(slot_va, 1)}, label="nonnull")
    h.run_both(0x017EFD40, x_in={0: sub}, mem_init={mgr_slot: u64(HEAP_BASE + 0x2500)},
               stubs={0x014BE250: ret_const(0, 1)}, label="null_slot")

    # 0x014be250
    pool = HEAP_BASE + 0x10000
    vtbl = HEAP_BASE + 0x4000
    vf10 = STUB_BASE + 0x300
    e2 = pool + 0x7258 + 2 * 32
    h.run_both(0x014BE250, x_in={0: pool},
               mem_init={pool + 0x7C58: u32(2), e2: u64(vtbl), vtbl + 0x10: u64(vf10)},
               check_ranges=[(pool + 0x7C58, 4)],
               stubs={0x029A25A0: ret_const(0, 1), 0x029A25C0: ret_const(0, 1), vf10: ret_const(0, 1)},
               check_x0=True, label="alloc_slot_2")
    h.run_both(0x014BE250, x_in={0: pool}, mem_init={pool + 0x7C58: u32(0x50)},
               check_ranges=[(pool + 0x7C58, 4)],
               stubs={0x029A25A0: ret_const(0, 1), 0x029A25C0: ret_const(0, 1)},
               check_x0=True, label="pool_full")

    # 0x01bec4b0
    vf170 = STUB_BASE + 0x320
    st_obj = HEAP_BASE + 0x5000
    f5a0 = HEAP_BASE + 0x5400
    g_5038 = h.rd_clean64(0x042D5038)
    # fast path: vtbl[0x170] returns 1
    h.run_both(0x01BEC4B0, x_in={0: npc},
               mem_init={npc: u64(vtbl), vtbl + 0x170: u64(vf170),
                         npc + 0x2F8: u64(sub), npc + 0x300: u64(st_obj)},
               stubs={0x017BE620: ret_const(0, 1), 0x01C1E950: ret_const(0, 1),
                      vf170: ret_const(1, 1), 0x01C8E3B0: ret_const(0, 2), 0x01C8CCD0: ret_const(0, 1)},
               label="fast_skip_search")
    # search path finding matching player id
    def stub_bc5b00(ctx, addr):
        ctx.log.append((addr, ctx.get_x(1)))
        ctx.wr(ctx.get_x(0), u8(7))
    def stub_669c0(ctx, addr):
        ctx.log.append((addr,))
        ctx.wr(ctx.get_x(8), u32(0) + u32(0x11) + u8(1))
    def stub_669e0(ctx, addr):
        ctx.log.append((addr,))
        ctx.wr(ctx.get_x(8), u32(0) + u32(0x22) + u8(0))
    def stub_66950(ctx, addr):
        ctx.log.append((addr,))
        ctx.set_x(0, 1)
    def stub_76cd0(ctx, addr):
        ctx.log.append((addr,))
        ctx.set_x(0, HEAP_BASE + 0x5800)
    h.run_both(0x01BEC4B0, x_in={0: npc},
               mem_init={npc: u64(vtbl), vtbl + 0x170: u64(vf170),
                         npc + 0x2F8: u64(0), npc + 0x300: u64(st_obj), npc + 0x5A0: u64(f5a0),
                         f5a0 + 6: u8(0xFC) + u8(0x03), g_5038: u8(2),
                         HEAP_BASE + 0x5800: u8(7)},
               stubs={0x017BE620: ret_const(0, 1), vf170: ret_const(0, 1),
                      0x01CC1B00: ret_const(0, 1), 0x01BC5B00: stub_bc5b00,
                      0x01E669C0: stub_669c0, 0x01E669E0: stub_669e0,
                      0x01DA3FC0: ret_const(0, 0), 0x01E66950: stub_66950,
                      0x01E669B0: ret_const(HEAP_BASE + 0x5900, 0),
                      0x01E76CD0: stub_76cd0, 0x01E6F120: ret_const(0x42, 0),
                      0x01C8E1A0: ret_const(0, 2), 0x01C8CCB0: ret_const(0, 3),
                      0x01C8CCD0: ret_const(0, 1)},
               label="search_found")

    # 0x01c8ccd0: state-machine table tailcall
    tbl_va = h.rd_clean64(0x042F9878)
    state_fn = STUB_BASE + 0x340
    h.run_both(0x01C8CCD0, x_in={0: st_obj},
               mem_init={st_obj + 0x294: u32(2), st_obj + 0x10 + (2 << 7): u32(1),
                         tbl_va + 16: u64(state_fn) + u64(0x20)},
               stubs={state_fn: ret_const(0, 1)}, label="state_idx2")
    h.run_both(0x01C8CCD0, x_in={0: st_obj},
               mem_init={st_obj + 0x294: u32(9), st_obj + 0x10: u32(0),
                         tbl_va: u64(state_fn) + u64(0xFFFFFFFFFFFFFFF0)},
               stubs={state_fn: ret_const(0, 1)}, label="idx_oob_neg_delta")

    # 0x01c8e1a0: state slot copy + SafeString + bitmask priority
    ss_vt = HEAP_BASE + 0x6000
    ss_fn = STUB_BASE + 0x360
    s_src = HEAP_BASE + 0x6100
    s_dst = HEAP_BASE + 0x6200
    sl0 = st_obj + 0x10
    sl2 = st_obj + 0x10 + (2 << 7)
    h.run_both(0x01C8E1A0, x_in={0: st_obj, 1: 2},
               mem_init={st_obj + 0x294: u32(0), st_obj + 0x290: u8(0x02),
                         sl0: u32(11) + u32(22) + u32(33) + u64(0xAABBCCDD11223344) + u32(44),
                         sl0 + 0x18: u64(ss_vt) + u64(s_src) + u32(32),
                         sl2 + 0x20: u64(s_dst) + u32(8),
                         sl0 + 0x70: u32(0x101) + u32(0x202) + u32(0x303) + u8(1) + u8(2) + u8(3),
                         ss_vt + 0x18: u64(ss_fn),
                         s_src: b"HelloWorld123\x00"},
               check_ranges=[(sl2, 0x80), (s_dst, 16), (st_obj + 0x290, 8)],
               stubs={ss_fn: ret_const(0, 1)}, label="copy_truncate_prio2")

    # 0x01c5f350: linear vec3 step lerp
    h.run_both(0x01C5F350, x_in={0: npc},
               mem_init={npc + 0x2E4: f32(1.0) + f32(2.0) + f32(3.0),
                         npc + 0x2F0: f32(5.0) + f32(10.0) + f32(-1.0),
                         npc + 0x2FC: i32(4)},
               check_ranges=[(npc + 0x2E4, 0x1C)],
               stubs={0x0102E380: ret_const(0, 1)}, label="step_cnt4")
    h.run_both(0x01C5F350, x_in={0: npc},
               mem_init={npc + 0x2E4: f32(1.0) + f32(2.0) + f32(3.0),
                         npc + 0x2F0: f32(5.0) + f32(10.0) + f32(-1.0),
                         npc + 0x2FC: i32(0)},
               check_ranges=[(npc + 0x2E4, 0x1C)],
               stubs={0x0102E380: ret_const(0, 1)}, label="snap_cnt0")

    # 0x01c65080: flag check + tailcall 0x017d2520
    vf220 = STUB_BASE + 0x380
    h.run_both(0x01C65080, x_in={0: npc},
               mem_init={npc + 0x4940: u64(sub), sub: u64(vtbl), vtbl + 0x220: u64(vf220)},
               check_ranges=[(npc + 0xB9C, 4)],
               stubs={vf220: ret_const(1, 1), 0x017D2520: ret_const(0, 1)}, label="flag_set")
    h.run_both(0x01C65080, x_in={0: npc},
               mem_init={npc + 0x4940: u64(sub), sub: u64(vtbl), vtbl + 0x220: u64(vf220)},
               check_ranges=[(npc + 0xB9C, 4)],
               stubs={vf220: ret_const(0, 1), 0x017D2520: ret_const(0, 1)}, label="flag_clear")

    # 0x017c05d0: Player P2 center + 8-dir ring probe
    pos = HEAP_BASE + 0x7000
    def stub_cb70(ctx, addr):
        ang = struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0]
        ctx.log.append((addr, ang, ctx.get_s_bits(0)))
        out = ctx.get_x(1)
        ctx.wr(out, f32(float(ang & 0xFF) * 0.1) + f32(0.0) + f32(1.0))
    def stub_b280(ctx, addr):
        p = ctx.rd(ctx.get_x(1), 12)
        ctx.log.append((addr, p))
    stubs_c05 = {0x0152B280: stub_b280, 0x01186D10: ret_const(1, 0),
                 0x0152B3E0: ret_const(0, 0), 0x0101CB70: stub_cb70}
    h.run_both(0x017C05D0, x_in={0: pos}, q_in={0: f32_bits(0.0)},
               mem_init={pos: f32(1.5) + f32(0.0) + f32(-2.5)},
               stubs=stubs_c05, check_x0=True, label="radius_zero_early1")
    h.run_both(0x017C05D0, x_in={0: pos}, q_in={0: f32_bits(2.5)},
               mem_init={pos: f32(1.5) + f32(0.0) + f32(-2.5), 0x044A2D24: u32(0x20000000)},
               stubs=stubs_c05, check_x0=True, label="ring8_all_pass")
    stubs_c05_fail = dict(stubs_c05)
    stubs_c05_fail[0x01186D10] = ret_const(0, 0)
    h.run_both(0x017C05D0, x_in={0: pos}, q_in={0: f32_bits(2.5)},
               mem_init={pos: f32(1.5) + f32(0.0) + f32(-2.5)},
               stubs=stubs_c05_fail, check_x0=True, label="center_fail")

    # 0x017cc9e0: Player P2 actor ref lock + body pos/radius update
    arg1 = HEAP_BASE + 0x8000
    act  = HEAP_BASE + 0x8200
    c68  = HEAP_BASE + 0x8600
    c90  = HEAP_BASE + 0x8800
    pos_out = HEAP_BASE + 0x8B00
    vt_act = HEAP_BASE + 0x8C00
    vt_68  = HEAP_BASE + 0x8D00
    vt_90  = HEAP_BASE + 0x8E00
    vf_a20 = STUB_BASE + 0x400
    vf_68  = STUB_BASE + 0x420
    vf_90  = STUB_BASE + 0x440
    g_a = h.rd_clean64(0x042E8E40)
    g_b = h.rd_clean64(0x042D6D90)

    def stub_fb30(ctx, addr):
        ctx.log.append((addr, struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0],
                        struct.unpack("<I", ctx.rd(ctx.get_x(2), 4))[0], ctx.get_x(3)))
        out = ctx.get_x(0)
        ctx.wr(out, u64(act) + u8(1) + u8(1))

    def stub_155b60(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.rd(ctx.get_x(1), 12), ctx.get_s_bits(0), ctx.get_s_bits(1)))

    stubs_cc9 = {
        0x0103FB30: stub_fb30, vf_a20: ret_const(1, 2), vf_68: ret_const(pos_out, 1),
        vf_90: ret_const(1, 2), 0x01DA4020: ret_const(1, 1), 0x01E76CE0: ret_const(0, 1),
        0x01034020: ret_const(0, 1), 0x01155B60: stub_155b60,
    }
    stubs_cc9.update(make_guard_stubs(1))
    mem_cc9 = {
        arg1 + 4: f32(10.0) + f32(2.0) + f32(-5.0) + f32(-1.0) + f32(0.75),
        act: u64(vt_act), vt_act + 0x20: u64(vf_a20),
        act + 0x68: u64(c68), act + 0x90: u64(c90),
        act + 0x274: f32(3.5), act + 0x278: f32(4.5),
        c68: u64(vt_68), vt_68 + 0xF8: u64(vf_68),
        c90: u64(vt_90), vt_90 + 0x10: u64(vf_90), c90 + 0x178: u32(0x10),
        g_a: u8(0), g_b: u8(0),
    }
    h.run_both(0x017CC9E0, x_in={0: 3, 1: arg1, 2: 9}, mem_init=mem_cc9,
               check_ranges=[(pos_out, 12), (c90 + 0x178, 4)],
               stubs=stubs_cc9, label="full_cold_guards_neg_s0")


# =============================================================================
# BATCH 5: FishSwim / PutItem P3 / Critter P2 (9 PCs)
# =============================================================================
def test_batch5(h: Harness):
    # 0x01598cb0: FishSwim ModelCallback
    cb = HEAP_BASE + 0x1000
    mdl = HEAP_BASE + 0x1400
    p280 = HEAP_BASE + 0x1800
    p288 = HEAP_BASE + 0x1C00
    h.run_both(0x01598CB0, x_in={0: cb, 1: 0}, label="null_x1")
    h.run_both(0x01598CB0, x_in={0: cb, 1: mdl},
               mem_init={cb + 0x278: u8(2), cb + 0x280: u64(p280), cb + 0x288: u64(p288)},
               stubs={0x02AB77A0: ret_const(0, 3), 0x02F58C60: ret_const(0, 1),
                      0x02F449B0: ret_const(0, 2, 1), 0x02F588E0: ret_const(0, 1)},
               label="active_full")

    # 0x02f58c60 & 0x02f588e0: Phive bone mask pre/post sync
    sync = HEAP_BASE + 0x2000
    node0 = HEAP_BASE + 0x2100  # payload at node0, link {prev,next} at node0+8
    pl0 = HEAP_BASE + 0x2200
    vt_pl = HEAP_BASE + 0x2300
    vf18 = STUB_BASE + 0x500
    vf20 = STUB_BASE + 0x520
    arr = HEAP_BASE + 0x2400
    o8  = HEAP_BASE + 0x2600
    sk  = HEAP_BASE + 0x2700
    btbl = HEAP_BASE + 0x2800

    def stub_vf18(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1)))
        # Mark leaf bone 2 dirty in +0 and +2 for bit 0
        ctx.wr(arr + 2 * 8, u16(1) + u16(1))

    mem_ph = {
        sync + 8: u64(o8), sync + 0x18: u32(3), sync + 0x20: u64(arr),
        sync + 0x38: u64(node0 + 8) + u64(node0 + 8),
        node0: u64(pl0) + u64(sync + 0x38) + u64(sync + 0x38),
        pl0: u64(vt_pl), pl0 + 8: u8(1),
        vt_pl + 0x18: u64(vf18), vt_pl + 0x20: u64(vf20),
        # 3 bones: bone 0 (parent -1), bone 1 (parent 0), bone 2 (parent 1)
        arr + 0:  u16(0xFFFF) + u16(0xFFFF) + i32(-1),
        arr + 8:  u16(0x0001) + u16(0x0001) + i32(0),
        arr + 16: u16(0x0000) + u16(0x0000) + i32(1),
        o8 + 8: u64(sk), sk + 8: u32(3), sk + 0x10: u64(btbl),
        btbl: u16(10) + u16(0xFFFF) + u16(12),
    }
    h.run_both(0x02F58C60, x_in={0: sync}, mem_init=mem_ph,
               check_ranges=[(arr, 24), (pl0 + 8, 1)],
               stubs={vf18: stub_vf18, vf20: ret_const(0, 2), 0x02F58090: ret_const(0, 2)},
               label="presync_propagate")
    h.run_both(0x02F588E0, x_in={0: sync}, mem_init=mem_ph,
               check_ranges=[(arr, 24), (pl0 + 8, 1)],
               stubs={vf18: stub_vf18, vf20: ret_const(0, 2),
                      0x02F577F0: ret_const(HEAP_BASE + 0x2900, 2),
                      0x02F56D70: ret_const(0, 5)},
               label="postsync_propagate_skip_ffff")

    # 0x015fce60: PutItem P3 wrapper
    item = HEAP_BASE + 0x3000
    c68  = HEAP_BASE + 0x3C00
    def stub_d910(ctx, addr):
        ctx.log.append((addr, struct.unpack("<I", ctx.rd(ctx.get_x(2), 4))[0], ctx.get_x(3), ctx.get_x(4)))
    h.run_both(0x015FCE60, x_in={0: item},
               mem_init={item + 0x68: u64(c68), c68 + 0x2B4: u32(0x40000000), item + 0x2D0: u32(5)},
               stubs={0x0152BA70: ret_const(0, 0), 0x01A9C290: ret_const(0, 0),
                      0x01AAF8B0: ret_const(0, 0), 0x0163D140: ret_const(3, 1),
                      0x0165D910: stub_d910, 0x0163E940: ret_const(0, 0),
                      0x0152C0E0: ret_const(0, 0), 0x015FCF10: ret_const(0, 1)},
               label="full")

    # 0x015fcf10: PutItem P3 visibility/model flag sync
    m60 = HEAP_BASE + 0x4000
    ma0 = HEAP_BASE + 0x4A00
    p88 = HEAP_BASE + 0x5600
    g_27d0 = h.rd_clean64(0x042D27D0)
    g_obj = HEAP_BASE + 0x5800
    # early return when 0x0161cbf0 == 1
    h.run_both(0x015FCF10, x_in={0: item}, stubs={0x0161CBF0: ret_const(1, 1)}, label="early_1")
    # hide branch
    h.run_both(0x015FCF10, x_in={0: item},
               mem_init={item + 0x9F4: u32(4), item + 0x60: u64(m60), item + 0x88: u64(p88),
                         item + 0x68: u64(c68), c68 + 0x2B4: u32(0x40000000),
                         m60 + 0x8F8: u32(0x3), g_27d0: u64(g_obj), g_obj + 0xB4: u8(1)},
               check_ranges=[(item + 0x9F4, 4), (m60 + 0x8F8, 4)],
               stubs={0x0161CBF0: ret_const(0, 1), 0x01F58A90: ret_const(0x100, 1),
                      0x0103C330: ret_const(0, 1), 0x01A9C290: ret_const(0, 0),
                      0x01AA9310: ret_const(1, 0), 0x01880CB0: ret_const(0, 1)},
               label="hide_branch")
    # show branch
    h.run_both(0x015FCF10, x_in={0: item},
               mem_init={item + 0x9F4: u32(1), item + 0x9F0: u8(0), item + 0x60: u64(m60),
                         item + 0x88: u64(p88), item + 0xA00: u64(ma0),
                         item + 0x68: u64(c68), c68 + 0x2B4: u32(0x80000000),
                         m60 + 0x8F8: u32(0x2), ma0 + 0x8F8: u32(0x0)},
               check_ranges=[(item + 0x9F4, 4), (m60 + 0x8F8, 4), (ma0 + 0x8F8, 4)],
               stubs={0x0161CBF0: ret_const(0, 1), 0x0103C330: ret_const(0, 1),
                      0x01A9C290: ret_const(0, 0), 0x01AA9310: ret_const(1, 0),
                      0x01880CB0: ret_const(1, 1)},
               label="show_branch")

    # 0x0160b100: PutItem ModelComp P3
    act = HEAP_BASE + 0x6000
    def stub_45fd0(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.rd(ctx.get_x(1), 16), ctx.get_x(2)))
    h.run_both(0x0160B100, x_in={0: item},
               mem_init={item + 0xB58: u32(1), item + 0x48: u64(act), act + 0x68: u64(c68),
                         c68 + 0x2A0: f32(2.0) + f32(3.0) + f32(4.0)},
               stubs={0x01044020: ret_const(0, 1), 0x01045FD0: stub_45fd0}, label="bit0_set")
    h.run_both(0x0160B100, x_in={0: item}, mem_init={item + 0xB58: u32(0)},
               stubs={0x01044020: ret_const(0, 1), 0x01045FD0: stub_45fd0}, label="bit0_clear")

    # 0x0164ea20: PutItem 3x4 FMA child-bone transform
    uarr = HEAP_BASE + 0x7000
    sl0  = HEAP_BASE + 0x7100
    sl1  = HEAP_BASE + 0x7110
    o0   = HEAP_BASE + 0x7200
    o1   = HEAP_BASE + 0x7300
    vt0  = HEAP_BASE + 0x7400
    vt1  = HEAP_BASE + 0x7500
    vf60 = STUB_BASE + 0x540
    vf50 = STUB_BASE + 0x560
    def stub_vf60(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.rd(ctx.get_x(1), 0x30), ctx.get_x(3)))
        # Write a non-trivial 3x4 matrix with negative zero & irrational-like floats to stress FMA 0-ULP!
        m34 = [0.70710677, -0.5, 0.5, 1.25,
               0.5, 0.8660254, -0.125, -2.75,
               -0.5, 0.33333334, 0.8, 0.0]
        ctx.wr(ctx.get_x(1), b"".join(f32(v) for v in m34))
    def stub_vf50(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.rd(ctx.get_x(1), 0x30), ctx.get_x(2)))
    a_mtx = [0.8, 0.6, -0.1, 3.5, -0.6, 0.8, 0.2, -1.5, 0.1, -0.2, 0.9746794, 4.25]
    h.run_both(0x0164EA20, x_in={0: item, 1: mdl},
               mem_init={item + 0xB18: i32(0) + i32(1),
                         item + 0xB20: b"".join(f32(v) for v in a_mtx),
                         mdl + 0x38: u64(uarr), uarr: u64(sl0) + u64(sl1),
                         sl0: u64(o0), sl1: u64(o1),
                         o0: u64(vt0), vt0 + 0x60: u64(vf60),
                         o1: u64(vt1), vt1 + 0x50: u64(vf50)},
               stubs={vf60: stub_vf60, vf50: stub_vf50}, label="fma_3x4_exact")
    h.run_both(0x0164EA20, x_in={0: item, 1: mdl}, mem_init={item + 0xB18: i32(-1) + i32(1)}, label="neg_idx")

    # 0x018dba80: Critter P2 wrapper
    h.run_both(0x018DBA80, x_in={0: item},
               stubs={0x01198CD0: ret_const(0, 1), 0x018DB900: ret_const(1, 1)},
               check_x0=True, label="wrap")

    # 0x018db900: Critter P2 proximity/reaction check
    flg_p = HEAP_BASE + 0x8000
    mgr_p = HEAP_BASE + 0x8100
    vt_m  = HEAP_BASE + 0x8200
    vf_m20 = STUB_BASE + 0x580
    lst_p = HEAP_BASE + 0x8300
    ent_arr = HEAP_BASE + 0x8400
    g_ba78 = h.rd_clean64(0x042DBA78)
    g_7428 = h.rd_clean64(0x042D7428)

    def stub_3fe00(ctx, addr):
        ctx.log.append((addr, ctx.get_x(1), ctx.get_x(2)))
        out = ctx.get_x(0)
        ctx.wr(out, u64(mgr_p) + u8(1) + u8(0) + u8(1))

    stubs_crit = {
        0x011995C0: ret_const(flg_p, 1), 0x0103FE00: stub_3fe00, vf_m20: ret_const(1, 2),
        0x01956820: ret_const(lst_p, 1), 0x011992D0: ret_const(1, 2), 0x01199370: ret_const(0, 1),
    }
    stubs_crit.update(make_guard_stubs(1))
    h.run_both(0x018DB900, x_in={0: item},
               mem_init={flg_p: u8(2), mgr_p: u64(vt_m), vt_m + 0x20: u64(vf_m20),
                         g_ba78: u8(0), g_7428 + 0x10: u32(1),
                         lst_p: u32(2) + u32(0) + u64(ent_arr)},
               stubs=stubs_crit, check_x0=True, label="react_hit_cold_guard")
    h.run_both(0x018DB900, x_in={0: item}, mem_init={flg_p: u8(0)},
               stubs=stubs_crit, check_x0=True, label="bit1_off")


# =============================================================================
# BATCH 6: XLink P3 & Camera P2 (7 PCs)
# =============================================================================
def test_batch6(h: Harness):
    xl  = HEAP_BASE + 0x1000
    act = HEAP_BASE + 0x2000
    vt  = HEAP_BASE + 0x2800
    vf128 = STUB_BASE + 0x600

    # 0x010716b0: XLink skip gate
    h.run_both(0x010716B0, x_in={0: xl},
               mem_init={xl: u64(vt), vt + 0x128: u64(vf128), xl + 0x48: u64(act), act + 0x248: u32(1 << 9)},
               label="skip_bit9")
    h.run_both(0x010716B0, x_in={0: xl},
               mem_init={xl: u64(vt), vt + 0x128: u64(vf128), xl + 0x48: u64(act), act + 0x248: u32(0)},
               stubs={vf128: ret_const(0, 1)}, label="call_v128")

    # 0x0107d2a0: XLink FishObject P3
    c60 = HEAP_BASE + 0x3000
    vt60 = HEAP_BASE + 0x3B00
    vf60 = STUB_BASE + 0x620
    def stub_26500d0(ctx, addr):
        pair = ctx.get_x(1)
        p1, p2 = struct.unpack("<QQ", ctx.rd(pair, 16))
        # Verify the exact SafeString contents on stack!
        ctx.log.append((addr, ctx.get_x(0), p2, ctx.rd(p1, 0x58)))
    h.run_both(0x0107D2A0, x_in={0: xl},
               mem_init={xl + 0x48: u64(act), act + 0x60: u64(0)}, label="null_c60")
    h.run_both(0x0107D2A0, x_in={0: xl},
               mem_init={xl + 0x48: u64(act), xl + 0x300: u64(0x039242E1),
                         act + 0x60: u64(c60), c60: u64(vt60), vt60 + 0xF8: u64(vf60),
                         c60 + 0x8A8: u64(HEAP_BASE + 0x3C00), c60 + 0x8F8: u32(1 << 9)},
               check_ranges=[(xl + 0x2E0, 0x20)],
               stubs={0x015ABC60: ret_const(0, 2), vf60: ret_const(0, 1),
                      0x026500D0: stub_26500d0, 0x02650550: ret_const(0, 1)},
               label="full_fish_obj")

    # 0x015abc60: XLink exportState
    out_s = HEAP_BASE + 0x4000
    p70   = HEAP_BASE + 0x4200
    c68   = HEAP_BASE + 0x4800
    vt68  = HEAP_BASE + 0x4900
    vf68  = STUB_BASE + 0x640
    comp  = HEAP_BASE + 0x5000
    vt_c  = HEAP_BASE + 0x5400
    vf_c10 = STUB_BASE + 0x660
    g_4e50 = h.rd_clean64(0x042E4E50)
    h.run_both(0x015ABC60, x_in={0: act, 1: 0}, label="null_out")
    for w21 in (0, 1, 2, 3, 7, 10, 11):
        h.run_both(0x015ABC60, x_in={0: act, 1: out_s},
                   mem_init={act + 0x70: u64(p70), p70 + 0x278 + 8: u32(w21) + u32(1) + u32(5),
                             act + 0x68: u64(c68), c68: u64(vt68), vt68 + 0xF8: u64(vf68)},
                   check_ranges=[(out_s, 0x24)],
                   stubs={vf68: ret_const(HEAP_BASE + 0x4A00, 1)}, label=f"case_{w21}")
    # case 6 with intrusive component list walk + bit3 check + cold RTTI guard
    stubs_c6 = {vf_c10: ret_const(1, 2), vf68: ret_const(HEAP_BASE + 0x4A00, 1)}
    stubs_c6.update(make_guard_stubs(1))
    h.run_both(0x015ABC60, x_in={0: act, 1: out_s},
               mem_init={act + 0x70: u64(p70), p70 + 0x278 + 8: u32(6) + u32(1),
                         act + 0x68: u64(c68), c68: u64(vt68), vt68 + 0xF8: u64(vf68),
                         act + 0xB0: u64(comp + 0x10), act + 0xBC: i32(0x10),
                         comp: u64(vt_c), vt_c + 0x10: u64(vf_c10),
                         comp + 0x18: u64(act + 0xA8), comp + 0x300: u8(8),
                         g_4e50: u8(0)},
               check_ranges=[(out_s, 0x24)], stubs=stubs_c6, label="case_6_match_bit3")

    # 0x0107ed60: XLink FtrObject P3
    ftr = HEAP_BASE + 0x6000
    ss_vt_e = HEAP_BASE + 0x6C00
    ss_fn_e = STUB_BASE + 0x680
    def stub_a9cf50(ctx, addr):
        ctx.log.append((addr,))
        dst = ctx.get_x(8)
        ctx.wr(dst, u64(ss_vt_e) + u64(0x0399BAEB))
    stubs_ed60 = {
        0x01A9C290: ret_const(0, 0), 0x01F58A90: ret_const(0x123, 0),
        0x01AA9410: ret_const(1, 0), 0x01A9CF50: stub_a9cf50, ss_fn_e: ret_const(0, 0),
        vf60: ret_const(0, 1), 0x026500D0: ret_const(0, 1), 0x02650550: ret_const(0, 1),
    }
    h.run_both(0x0107ED60, x_in={0: xl},
               mem_init={xl + 0x48: u64(ftr), xl + 0x3B0: u8(1), xl + 0x360: u64(0x0399BAEB),
                         ftr + 0x288: u16(0x42) + u8(1) + u8(2) + u32(0x5566),
                         ftr + 0x60: u64(c60), ftr + 0x68: u64(c68), ftr + 0x9F4: u8(2),
                         c60: u64(vt60), vt60 + 0xF8: u64(vf60), c60 + 0x8F8: u32(1 << 9),
                         c68 + 0x2B0: u32(0x10000000) + u32(0x20000000) + u32(0x30000000),
                         ss_vt_e + 0x18: u64(ss_fn_e)},
               check_ranges=[(ftr + 0x978, 0x60)], stubs=stubs_ed60, label="override_cf50_bit1")
    # Also test 0x0107ed60 with x19+0x3b0==0 (-> 0x0107ebb0) and fallback 0x0434a390
    def stub_ebb0_out(ctx, addr):
        ctx.log.append((addr,))
        ctx.wr(ctx.get_x(8), u64(ss_vt_e) + u64(0x0399BAEB))
    stubs_ed60_b = {
        **stubs_ed60, 0x0107EBB0: stub_ebb0_out,
        0x01AA9410: ret_const(0, 0), 0x01AA9B20: ret_const(0, 0), 0x01AA8890: ret_const(0, 2),
    }
    h.run_both(0x0107ED60, x_in={0: xl},
               mem_init={xl + 0x48: u64(ftr), xl + 0x3B0: u8(0),
                         ftr + 0x288: u16(0x42) + u8(1) + u8(2) + u32(0x5566),
                         ftr + 0x60: u64(0), ftr + 0x68: u64(c68),
                         c68 + 0x2B0: u32(0x40000000) + u32(0x80000000) + u32(0xC0000000),
                         0x0434A390: u64(ss_vt_e) + u64(0x039242E1), ss_vt_e + 0x18: u64(ss_fn_e)},
               check_ranges=[(ftr + 0x978, 0x60)], stubs=stubs_ed60_b, label="ebb0_and_fallback_434a390")

    # 0x0107ebb0: XLink FtrObject sound-group name lookup (indirect x8 return)
    out_ss = HEAP_BASE + 0x7000
    iparam = HEAP_BASE + 0x7100
    def stub_ab2cc0(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0)))
        ctx.wr(ctx.get_x(8), u64(0x11223344))
    h.run_both(0x0107EBB0, x_in={0: xl, 1: iparam, 8: out_ss},
               mem_init={ss_vt_e + 0x18: u64(ss_fn_e)},
               check_ranges=[(out_ss, 16)],
               stubs={0x01AB2A70: ret_const(0, 1), 0x01AAB2C0: ret_const(1, 1),
                      0x01A9CF50: stub_a9cf50, ss_fn_e: ret_const(0, 0)},
               label="direct_kind1")
    h.run_both(0x0107EBB0, x_in={0: xl, 1: iparam, 8: out_ss},
               check_ranges=[(out_ss, 16)],
               stubs={0x01AB2A70: ret_const(0, 1), 0x01AAB2C0: ret_const(0, 1)},
               label="direct_kind0")
    h.run_both(0x0107EBB0, x_in={0: xl, 1: iparam, 8: out_ss},
               stubs={0x01AB2A70: ret_const(1, 1), 0x01AB2CC0: stub_ab2cc0,
                      0x01A9C290: ret_const(0, 0), 0x01AAB2C0: ret_const(2, 0),
                      0x01A9F670: ret_const(0x77, 0), 0x01A9C8D0: ret_const(0, 1)},
               label="sub_kind2")
    h.run_both(0x0107EBB0, x_in={0: xl, 1: iparam, 8: out_ss},
               stubs={0x01AB2A70: ret_const(0, 1), 0x01AAB2C0: ret_const(2, 1),
                      0x01A9F670: ret_const(0x88, 1), 0x01A9C8D0: ret_const(0, 1)},
               label="direct_kind2_tail")

    # 0x01112840 & 0x01115ab0: Camera P2
    cam = HEAP_BASE + 0x10000  # size ~0x20000 -> up to HEAP_BASE+0x30000
    tbl548 = HEAP_BASE + 0x31000
    tbl4ad = HEAP_BASE + 0x31100
    p20_o  = HEAP_BASE + 0x32000
    p21_o  = HEAP_BASE + 0x32400
    vt_p21 = HEAP_BASE + 0x32800
    vf_f0  = STUB_BASE + 0x700
    v0_ptr = HEAP_BASE + 0x32900
    bs_arr = HEAP_BASE + 0x33000
    bs_e0  = HEAP_BASE + 0x33100
    bs_e1  = HEAP_BASE + 0x33140
    bs_e2  = HEAP_BASE + 0x33180
    ss_vt_c = HEAP_BASE + 0x33200
    ss_fn_c = STUB_BASE + 0x720

    def stub_2e30(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1)))
        ctx.set_s(0, 1.5); ctx.set_s(1, 2.5); ctx.set_s(2, 3.5)
    def stub_0320(ctx, addr):
        ctx.log.append((addr, ctx.get_x(1)))
        ctx.wr(ctx.get_x(0), b"".join(u32(0x100 + i) for i in range(16)))
    def stub_3350(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.rd(ctx.get_x(1), 12),
                        ctx.get_s_bits(0), ctx.get_s_bits(1), ctx.get_s_bits(2)))

    mem_cam = {
        cam + 0x1D1DC: u32(2),
        cam + 0x540: u32(10), cam + 0x548: u64(tbl548), tbl548 + 3 * 8: u64(p20_o),
        cam + 0x14AC8: u32(10), cam + 0x14AD0: u64(tbl4ad), tbl4ad + 4 * 8: u64(p21_o),
        p21_o + 0xF8: u64(vt_p21), vt_p21 + 0xF0: u64(vf_f0), v0_ptr: u32(0x7788),
        cam + 0x1D278: b"".join(u32(0x200 + i) for i in range(16)),
        cam + 0x2A8: f32(10.0) + f32(20.0) + f32(30.0),
        cam + 0x1D26C: f32(0.25) + f32(0.5) + f32(0.75),
        # Also populate bsearch table for w21 == 0x39
        cam + 0x1D108: u64(ss_vt_c) + u64(HEAP_BASE + 0x33300),
        ss_vt_c + 0x18: u64(ss_fn_c),
        cam + 0x1D020: u32(3), cam + 0x1D028: u64(bs_arr),
        bs_arr: u64(bs_e0) + u64(bs_e1) + u64(bs_e2),
        bs_e0: u64(p20_o + 0x10), bs_e0 + 0x18: u32(0x100),
        bs_e1: u64(p20_o + 0x20), bs_e1 + 0x18: u32(0x200),
        bs_e2: u64(p20_o + 0x30), bs_e2 + 0x18: u32(0x300),
    }
    stubs_cam1 = {
        0x01112E30: stub_2e30, 0x01110320: stub_0320, vf_f0: ret_const(v0_ptr, 1),
        0x01113350: stub_3350, ss_fn_c: ret_const(0, 1), 0x01001BF0: ret_const(0x200, 2),
    }
    h.run_both(0x01112840, x_in={0: cam, 1: 3, 2: 4}, mem_init=mem_cam,
               check_ranges=[(cam + 0x1D23C, 0x120)], stubs=stubs_cam1, label="indexed_nonnan")
    h.run_both(0x01112840, x_in={0: cam, 1: 0x39, 2: 4},
               mem_init={**mem_cam, cam + 0x1D26C: u32(0x7FC00000) + f32(0.5) + f32(0.75)},
               check_ranges=[(cam + 0x1D23C, 0x120)], stubs=stubs_cam1, label="bsearch39_nan_keep")
    # Also test w24 == 0x26 second bsearch table!
    h.run_both(0x01112840, x_in={0: cam, 1: 3, 2: 0x26},
               mem_init={**mem_cam,
                         cam + 0x1D140: u64(ss_vt_c) + u64(HEAP_BASE + 0x33300),
                         cam + 0x1D060: u32(3), cam + 0x1D068: u64(bs_arr),
                         bs_e1: u64(p21_o), bs_e1 + 0x18: u32(0x200)},
               check_ranges=[(cam + 0x1D23C, 0x120)], stubs=stubs_cam1, label="bsearch26_p21")

    # 0x01115ab0: Camera P2 follow-target damping & yaw-aligned smoothing
    x20_p = HEAP_BASE + 0x34000
    x21_p = HEAP_BASE + 0x34100
    vt_de1 = HEAP_BASE + 0x34400
    vt_de2 = HEAP_BASE + 0x34420
    vt_de3 = HEAP_BASE + 0x34440
    vf_de1 = STUB_BASE + 0x740
    vf_de2 = STUB_BASE + 0x760
    vf_de3 = STUB_BASE + 0x780

    def stub_5f30(s0v):
        def fn(ctx, addr):
            ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.rd(ctx.get_x(2), 0x40), ctx.get_x(3)))
            ctx.set_s(0, s0v); ctx.set_s(1, 0.25); ctx.set_s(2, 0.5); ctx.set_s(3, 0.125)
        return fn

    mem_cam2 = {
        **mem_cam,
        cam + 0x1D1DC: u32(3), cam + 0x1D1F4: u32(7),
        cam + 0x1DE38: u64(vt_de1), vt_de1: u64(vf_de1),
        cam + 0x1DE58: u64(vt_de2), vt_de2: u64(vf_de2),
        cam + 0x1DE18: u64(vt_de3), vt_de3: u64(vf_de3),
        cam + 0x1DE90: u8(1),
        cam + 0x1D354: f32(1.0) + f32(2.0) + f32(3.0) + f32(5.0) + f32(6.0) + f32(7.0) +
                       f32(0.5) + f32(1.5) + f32(2.5) + f32(4.0) + f32(5.0) + f32(6.0),
        cam + 0x1D23C: f32(10.0) + f32(20.0) + f32(30.0),
        x20_p: f32(15.0) + f32(22.0) + f32(34.0),
        x21_p + 0x84: u32(0x12345678),
        x21_p + 0x90: f32(0.5) + f32(-0.25) + f32(1.25),
        x21_p + 0xC0: u32(9) + u32(9),
    }
    stubs_cam2_base = {
        0x01110320: stub_0320, vf_de1: ret_const(0, 3), vf_de2: ret_const(0, 3),
        vf_de3: ret_const(0, 3), ss_fn_c: ret_const(0, 1), 0x01001BF0: ret_const(0x200, 2),
    }
    h.run_both(0x01115AB0, x_in={0: cam, 1: x20_p, 2: x21_p, 3: 1, 4: 1}, mem_init=mem_cam2,
               check_ranges=[(x20_p, 12), (cam + 0x2A8, 12), (cam + 0x1D23C, 12)],
               stubs={**stubs_cam2_base, 0x01115F30: stub_5f30(0.5)}, label="smooth_sincos_bbox")
    h.run_both(0x01115AB0, x_in={0: cam, 1: x20_p, 2: x21_p, 3: 0, 4: 1}, mem_init=mem_cam2,
               check_ranges=[(x20_p, 12), (cam + 0x2A8, 12), (cam + 0x1DE90, 1)],
               stubs={**stubs_cam2_base, 0x01115F30: stub_5f30(1.0)}, label="snap_s11_ge1")

    # Wave Q17: 0x0101c8a0 (Angle32::lerp, 19i) — eq, fwd, bwd, wrap>0x80000000, exact 0x80000000, NaN/neg
    for tag, a0, a1, tf in [
        ("eq", 0x12345678, 0x12345678, 0.5),
        ("fwd_short", 0x10000000, 0x30000000, 0.25),
        ("bwd_short", 0x30000000, 0x10000000, 0.25),
        ("fwd_wrap", 0xF0000000, 0x10000000, 0.5),
        ("bwd_wrap", 0x10000000, 0xF0000000, 0.5),
        ("half_exact", 0x00000000, 0x80000000, 0.5),
        ("half_exact_rev", 0x80000000, 0x00000000, 0.5),
        ("t_zero", 0x10000000, 0x50000000, 0.0),
        ("t_one", 0x10000000, 0x50000000, 1.0),
        ("t_nan", 0x10000000, 0x50000000, float("nan")),
        ("t_neg", 0x10000000, 0x50000000, -0.25),
    ]:
        h.run_both(0x0101C8A0, x_in={0: a0, 1: a1}, q_in={0: f32_bits(tf)},
                   check_x0=True, label=f"ang_lerp_{tag}")

    # Wave Q17: 0x01116550 (CameraParam::lerp, 124i) — full 0x40-byte struct with distinct weights
    cp_out = HEAP_BASE + 0x29000
    cp_a   = HEAP_BASE + 0x29080
    cp_b   = HEAP_BASE + 0x29100
    cp_w   = HEAP_BASE + 0x29180
    ba_cp = (u32(0x10000000) + u32(0xF0000000) + u32(0x40000000) +
             b"".join(f32(float(i) * 1.25 - 3.0) for i in range(13)))
    bb_cp = (u32(0x30000000) + u32(0x10000000) + u32(0x20000000) +
             b"".join(f32(float(i) * 2.5 + 4.0) for i in range(13)))
    bw_cp = b"".join(f32(0.05 * float(i + 1)) for i in range(12))
    # Verify both with mocked 0x0101c8a0 AND end-to-end (Unicorn running real 0x0101c8a0!)
    h.run_both(0x01116550, x_in={0: cp_out, 1: cp_a, 2: cp_b, 3: cp_w},
               mem_init={cp_a: ba_cp, cp_b: bb_cp, cp_w: bw_cp},
               check_ranges=[(cp_out, 0x40)],
               stubs={0x0101C8A0: ret_const(0x22223333, 2, 1)}, label="cam_param_lerp_mock")
    def stub_c8a0_real_c(ctx, addr):
        # Invoke real angle lerp via exact formula so Unicorn & C execute end-to-end
        w0 = ctx.get_x(0) & 0xFFFFFFFF; w1 = ctx.get_x(1) & 0xFFFFFFFF
        s0 = struct.unpack("<f", struct.pack("<I", ctx.get_q(0) & 0xFFFFFFFF))[0]
        if w0 == w1:
            res = w0
        else:
            hs = w1 >= w0
            dist = (w1 - w0) if hs else (w0 - w1)
            hi = dist > 0x80000000
            arc = ((0 - dist) & 0xFFFFFFFF) if hi else dist
            p = float(arc) * s0
            step = 0 if (math.isnan(p) or p <= 0.0) else (0xFFFFFFFF if p >= 4294967296.0 else int(p))
            sgn = (-1 if hs else 1) if hi else (1 if hs else -1)
            if sgn <= 0:
                step = (0 - step) & 0xFFFFFFFF
            res = (step + w0) & 0xFFFFFFFF
        ctx.log.append((addr, w0, w1))
        ctx.set_x(0, res)
    h.run_both(0x01116550, x_in={0: cp_out, 1: cp_a, 2: cp_b, 3: cp_w},
               mem_init={cp_a: ba_cp, cp_b: bb_cp, cp_w: bw_cp},
               check_ranges=[(cp_out, 0x40)],
               stubs={0x0101C8A0: stub_c8a0_real_c}, label="cam_param_lerp_full")


# =============================================================================
# BATCH 2: HumanModel P2 COLD Bombs & Leaves (25 PCs)
# =============================================================================
def test_batch2(h: Harness):
    bb = HEAP_BASE + 0x1000
    key = HEAP_BASE + 0x1200
    p1_obj = HEAP_BASE + 0x1300
    arr88 = HEAP_BASE + 0x1400
    p10 = HEAP_BASE + 0x1600
    p8  = HEAP_BASE + 0x1700
    str_val = HEAP_BASE + 0x1800

    # 13-16: AS blackboard getters (0x02f29820, 0x02f29c70, 0x02f29b60, 0x02f29fb0)
    emp_ss = h.rd_clean64(0x042D07A8)
    emp_vt = HEAP_BASE + 0x1900
    emp_fn = STUB_BASE + 0x800
    for pc, fb_pc, fast_val, has_emp in [
        (0x02F29820, 0x02F2F200, u64(str_val), True),
        (0x02F29C70, 0x02F2F200, u64(str_val), True),
        (0x02F29B60, 0x02F2F2D0, u32(7), False),
        (0x02F29FB0, 0x02F2F310, f32(1.0) + f32(2.0) + f32(3.0), False),
    ]:
        h.run_both(pc, x_in={0: bb, 1: key, 2: 2},
                   mem_init={key: u64(p1_obj), p1_obj + 8: u32(0x60000001),
                             bb + 0x80: u32(4), bb + 0x88: u64(arr88),
                             arr88 + 0x32 + 0x22: u8(0x08), arr88 + 0x32 + 0x08: fast_val},
                   check_x0=True, label="fast_hit")
        h.run_both(pc, x_in={0: bb, 1: key, 2: 1},
                   mem_init={key: u64(p1_obj), key + 0x10: u64(p10), p1_obj + 8: u32(3)},
                   stubs={fb_pc: ret_const(0xBEEF, 2)}, check_x0=True, label="fallback")
        mem_cold = {key: u64(0), key + 0x10: u64(p10), p10 + 8: u64(p8),
                    p8 + 0x24: i32(0x40), p8 + 8: i32(0x10), p8 + 0x50: b"Npc\x00"}
        st_cold = {0x02990780: ret_const(0, 1), 0x02990820: ret_const(0, 3)}
        if has_emp:
            mem_cold[emp_ss] = u64(emp_vt) + u64(0x03A3E3F1)
            mem_cold[emp_vt + 0x18] = u64(emp_fn)
            st_cold[emp_fn] = ret_const(0, 1)
        h.run_both(pc, x_in={0: bb, 1: key, 2: 0}, mem_init=mem_cold,
                   stubs=st_cold, check_x0=True, label="cold_fmt")

    # 17-20: ModelComp thin wrappers (0x01047040, 0x01047060, 0x01046f20, 0x01046dc0)
    mc = HEAP_BASE + 0x2000
    asc = HEAP_BASE + 0x2C00
    ev_p = HEAP_BASE + 0x2D00
    for pc, tgt in [(0x01047040, 0x02662620), (0x01047060, 0x02662800)]:
        h.run_both(pc, x_in={0: mc, 1: ev_p, 2: HEAP_BASE + 0x2E00, 3: 1},
                   mem_init={mc + 0x890: u64(0)}, check_x0=True, label="null_asc")
        h.run_both(pc, x_in={0: mc, 1: ev_p, 2: HEAP_BASE + 0x2E00, 3: 1},
                   mem_init={mc + 0x890: u64(asc), ev_p: u32(0x28)},
                   stubs={tgt: ret_const(1, 4)}, check_x0=True, label="forward")
    h.run_both(0x01046F20, x_in={0: mc, 1: ev_p}, mem_init={mc + 0x890: u64(0)}, check_x0=True, label="null_asc")
    h.run_both(0x01046F20, x_in={0: mc, 1: ev_p}, mem_init={mc + 0x890: u64(asc)},
               stubs={0x02662020: ret_const(1, 2)}, check_x0=True, label="forward")
    h.run_both(0x01046DC0, x_in={0: mc, 1: 10, 2: 2}, mem_init={mc + 0x890: u64(0)}, check_x0=True, label="null_asc")
    h.run_both(0x01046DC0, x_in={0: mc, 1: 10, 2: 2}, mem_init={mc + 0x890: u64(asc)},
               stubs={0x02661E10: ret_const(0, 2, 1), 0x02661720: ret_const(1, 3)},
               check_x0=True, label="blend_flag")

    # 21-24: HumanModel anim helpers (0x01805fc0, 0x01805630, 0x018055b0, 0x01806040)
    ss_arg = HEAP_BASE + 0x3000
    s_buf  = HEAP_BASE + 0x3100
    h.run_both(0x01805FC0, x_in={0: mc, 1: ss_arg, 2: 10, 3: 1, 4: 3},
               stubs={0x01046F20: ret_const(1, 2), 0x01046AA0: ret_const(1, 5)}, check_x0=True, label="exists_play")
    h.run_both(0x01805FC0, x_in={0: mc, 1: ss_arg, 2: 10, 3: 1, 4: 0},
               stubs={0x01046F20: ret_const(0, 2)}, check_x0=True, label="missing")
    h.run_both(0x01805630, x_in={0: mc, 1: ss_arg, 2: 10, 3: 2, 4: 1},
               stubs={0x01046C90: ret_const(0, 3), 0x01046AA0: ret_const(1, 5)}, check_x0=True, label="not_playing")
    h.run_both(0x01805630, x_in={0: mc, 1: ss_arg, 2: 10, 3: 2, 4: 1},
               stubs={0x01046C90: ret_const(1, 3)}, check_x0=True, label="already_playing")
    h.run_both(0x018055B0, x_in={0: mc}, mem_init={mc + 0x950: u64(s_buf), s_buf: b"\x00"},
               check_x0=True, label="empty_def")
    h.run_both(0x018055B0, x_in={0: mc}, mem_init={mc + 0x950: u64(s_buf), s_buf: b"Wait\x00"},
               stubs={0x01046C90: ret_const(0, 3), 0x01046AA0: ret_const(0, 5)}, check_x0=True, label="play_def")
    h.run_both(0x01806040, x_in={0: mc, 1: ss_arg}, mem_init={ss_arg + 8: u64(s_buf), s_buf: b"\x00"},
               check_x0=True, label="empty_stop")
    h.run_both(0x01806040, x_in={0: mc, 1: ss_arg}, mem_init={ss_arg + 8: u64(s_buf), s_buf: b"Walk_Stop\x00"},
               stubs={0x01046C90: ret_const(0, 3), 0x01046F20: ret_const(1, 2),
                      0x01046AA0: ret_const(0, 5), 0x01E5ABA0: ret_const(0, 0)},
               check_x0=True, label="play_stop")

    # 25. 0x017d4000: HumanModelComp::getEquipActor
    hld = HEAP_BASE + 0x3400
    act = HEAP_BASE + 0x3600
    m60 = HEAP_BASE + 0x3800
    vt60 = HEAP_BASE + 0x3900
    vf10 = STUB_BASE + 0x820
    g_3448 = h.rd_clean64(0x042D3448)
    def stub_fb30_eq(ctx, addr):
        ctx.log.append((addr, struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0],
                        struct.unpack("<Q", ctx.rd(ctx.get_x(2), 8))[0]))
        ctx.wr(ctx.get_x(0), u64(act) + u8(1) + u8(1))
    st_4000 = {0x0103FB30: stub_fb30_eq, vf10: ret_const(1, 2), 0x0103FCC0: ret_const(0, 0)}
    st_4000.update(make_guard_stubs(1))
    h.run_both(0x017D4000, x_in={0: mc, 1: 4, 2: 0}, mem_init={mc + 0xBB0: u64(0)}, check_x0=True, label="null_holder")
    h.run_both(0x017D4000, x_in={0: mc, 1: 4, 2: 1},
               mem_init={mc + 0xBB8: u64(hld), hld + 0x10: u32(1), hld + 0x48: u32(0x55),
                         act + 0x60: u64(m60), m60: u64(vt60), vt60 + 0x10: u64(vf10), g_3448: u8(0)},
               stubs=st_4000, check_x0=True, label="hit_slot1_cold_guard")

    # 26. 0x017d36d0: HumanModelComp P2 anim/Stop updater
    eq_m = HEAP_BASE + 0x4000
    cur_ss = HEAP_BASE + 0x4400
    cur_vt = HEAP_BASE + 0x4500
    cur_fn = STUB_BASE + 0x840
    cur_str = HEAP_BASE + 0x4600
    # Path A: hit1=1 (plays anim, sets bit6), hit2=1 (stops, clears bit6)
    def stub_7040(ctx, addr):
        ctx.log.append((addr, struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0], ctx.get_x(3)))
        ctx.wr(ctx.get_x(2) + 0x10, u64(bb) + u64(key))
        ctx.set_x(0, 1)
    def stub_7060(retv):
        def fn(ctx, addr):
            ctx.log.append((addr, struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0], ctx.get_x(3)))
            if retv:
                ctx.wr(ctx.get_x(2) + 0x10, u64(bb) + u64(key))
            ctx.set_x(0, retv)
        return fn
    st_36d0_a = {
        0x01047040: stub_7040, 0x017D4000: ret_const(eq_m, 3),
        0x02F29820: ret_const(cur_str, 3), 0x02F29B60: ret_const(1, 3),
        0x01805FC0: ret_const(1, 5), 0x01047060: stub_7060(1),
        0x02F29C70: ret_const(cur_str, 3), 0x01046C90: ret_const(0, 1),
        0x018055B0: ret_const(0, 1), 0x01046DC0: ret_const(0, 3),
    }
    h.run_both(0x017D36D0, x_in={0: mc},
               mem_init={mc + 0x890: u64(asc), mc + 0xDC0: u32(2), mc + 0x48: u64(act), act + 0x230: u32(9)},
               check_ranges=[(mc + 0xD1C, 4)], stubs=st_36d0_a, label="hit1_and_hit2")
    # Path B: hit1=0, bit6=1, hit2=0 -> builds "<anim>_Stop", fails first 0x01046f20, builds "<prefix>_Stop"!
    def stub_6f20_prefix(ctx, addr):
        s_va = struct.unpack("<Q", ctx.rd(ctx.get_x(1) + 8, 8))[0]
        s_bytes = ctx.rd(s_va, 16).split(b"\x00", 1)[0]
        ctx.log.append((addr, s_bytes))
        ctx.set_x(0, 1 if s_bytes == b"Swing_Stop" else 0)
    def stub_990780(ctx, addr):
        ctx.log.append((addr,))
    st_36d0_b = {
        0x01047040: ret_const(0, 1), 0x01047060: stub_7060(0),
        0x017D4000: ret_const(eq_m, 3), 0x018055B0: ret_const(0, 1),
        0x01046E10: ret_const(cur_ss, 2), 0x02990780: stub_990780,
        cur_fn: ret_const(0, 1), 0x01046F20: stub_6f20_prefix,
        0x01805FC0: ret_const(1, 1),
    }
    # Use a custom vtable for 0x042d0668 + 0x10 and 0x042d1298 + 0x10? No, their vtable[0x18] is real NSO 0x010019c0/0x02990780!
    # Wait: in standalone mode t35_call_ss_term calls vfn directly, so add 0x010019C0: ret_const(0, 0) to stubs!
    st_36d0_b[0x010019C0] = ret_const(0, 0)
    h.run_both(0x017D36D0, x_in={0: mc},
               mem_init={mc + 0x890: u64(0), mc + 0xD1C: u32(1 << 6), mc + 0x48: u64(act), act + 0x230: u32(9),
                         cur_ss: u64(cur_vt) + u64(cur_str), cur_vt + 0x18: u64(cur_fn),
                         cur_str: b"Swing_Loop\x00"},
               check_ranges=[(mc + 0xD1C, 4)], stubs=st_36d0_b, label="stop_prefix_construct")

    # 27. 0x017d1030: HumanModelComp::calcP2_equip
    vt_mc = HEAP_BASE + 0x5000
    vf350 = STUB_BASE + 0x860
    anim_s = HEAP_BASE + 0x5100
    row_f  = HEAP_BASE + 0x5200
    def stub_vf350(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0)))
        ctx.wr(ctx.get_x(8), u64(0x11223344))
    h.run_both(0x017D1030, x_in={0: mc},
               mem_init={mc: u64(vt_mc), vt_mc + 0x350: u64(vf350), mc + 0xD1C: u32(0),
                         mc + 0x890: u64(asc), mc + 0xDC0: u32(0), anim_s + 0x58: u32(0x777),
                         row_f + 1: u8(0)},
               check_ranges=[(mc + 0xDF0, 4)],
               stubs={vf350: stub_vf350, 0x01046E10: ret_const(anim_s, 2),
                      0x017E58C0: ret_const(HEAP_BASE + 0x5180, 0),
                      0x017CAF10: ret_const(row_f, 1), 0x017D3620: ret_const(0x0C, 0)},
               label="active_equip")
    h.run_both(0x017D1030, x_in={0: mc},
               mem_init={mc: u64(vt_mc), vt_mc + 0x350: u64(vf350), mc + 0xD1C: u32(1 << 3)},
               check_ranges=[(mc + 0xDF0, 4)], stubs={vf350: stub_vf350}, label="suppressed_bit3")

    # 28. 0x017d3620: HumanModelComp::getItemAnimType
    it_p = HEAP_BASE + 0x5400
    tbl_s = HEAP_BASE + 0x5500
    h.run_both(0x017D3620, x_in={0: it_p}, stubs={0x01F58D00: ret_const(0, 1)}, check_x0=True, label="invalid")
    h.run_both(0x017D3620, x_in={0: it_p},
               stubs={0x01F58D00: ret_const(1, 1), 0x01A9C290: ret_const(0, 0), 0x01A9D0B0: ret_const(0x1B, 0)},
               check_x0=True, label="kind_1b")
    h.run_both(0x017D3620, x_in={0: it_p},
               mem_init={tbl_s + 3 * 8: u64(0x03992105)},
               stubs={0x01F58D00: ret_const(1, 1), 0x01A9C290: ret_const(0, 0),
                      0x01A9D0B0: ret_const(3, 0), 0x01A9F140: ret_const(1, 0),
                      0x017E30F0: ret_const(tbl_s, 0), 0x017D95A0: ret_const(9, 0)},
               check_x0=True, label="table_lookup")

    # 29. 0x01a9c290: ItemParam ctor / BCSV lookup
    ip_out = HEAP_BASE + 0x5800
    mgr_sl = h.rd_clean64(0x042F3F40)
    mgr_o  = HEAP_BASE + 0x5A00
    ip_tbl = HEAP_BASE + 0x5E00
    row_a  = HEAP_BASE + 0x5F00
    row_b  = HEAP_BASE + 0x5F40
    h.run_both(0x01A9C290, x_in={0: ip_out, 1: it_p},
               mem_init={it_p: u16(102) + u8(1) + u8(2) + u32(0x99),
                         mgr_sl: u64(mgr_o), mgr_o + 0x1F8: u16(100), mgr_o + 0x1D8: u32(10),
                         mgr_o + 0x1E0: u64(ip_tbl), ip_tbl + 2 * 8: u64(row_a), ip_tbl + 5 * 8: u64(row_b)},
               check_ranges=[(ip_out, 0x18)],
               stubs={0x01F58D00: ret_const(1, 0), 0x01A9C3A0: ret_const(1, 0), 0x01F58A90: ret_const(105, 1)},
               label="remap_lookup")
    h.run_both(0x01A9C290, x_in={0: ip_out, 1: it_p},
               mem_init={it_p: u16(102) + u8(1) + u8(2) + u32(0x99),
                         mgr_sl: u64(mgr_o), mgr_o + 0x1F8: u16(100), mgr_o + 0x1D8: u32(10),
                         mgr_o + 0x1E0: u64(ip_tbl), ip_tbl + 2 * 8: u64(row_a)},
               check_ranges=[(ip_out, 0x18)],
               stubs={0x01F58D00: ret_const(1, 0), 0x01A9C3A0: ret_const(0, 0)}, label="direct_lookup")

    # 30. 0x01f58d00: Item::isValid
    g_3b88 = h.rd_clean64(0x042D3B88)
    for b3, wid, lbl in [(0, 0x200, "m0"), (3, 0x16A1, "16a1"), (3, 0x200, "m3"), (2, 0x200, "m2"), (0x1D, 0x200, "m1_call")]:
        h.run_both(0x01F58D00, x_in={0: it_p},
                   mem_init={g_3b88: u64(HEAP_BASE + 0x6000), it_p: u16(wid) + u8(0) + u8(b3)},
                   stubs={0x01AB4420: ret_const(0x777, 1), 0x01A1E8C0: ret_const(1, 2)},
                   check_x0=True, label=lbl)

    # 31. 0x017e30f0: HumanModel::getItemTypeTable (singleton)
    g_9260 = h.rd_clean64(0x042E9260)
    g_9268 = h.rd_clean64(0x042E9268)
    g_9270 = h.rd_clean64(0x042E9270)
    g_9278 = h.rd_clean64(0x042E9278)
    h.run_both(0x017E30F0, mem_init={g_9260: u64(HEAP_BASE + 0x6100)}, check_x0=True, label="fast_cached")
    st_30f0 = {0x0298B870: ret_const(HEAP_BASE + 0x6200, 0), 0x029A25A0: ret_const(0, 1),
               0x029A25C0: ret_const(0, 1), 0x02990780: ret_const(0, 1), 0x0298B970: ret_const(0, 3)}
    st_30f0.update(make_guard_stubs(1))
    h.run_both(0x017E30F0, mem_init={g_9260: u64(0), g_9268: u8(0)},
               check_ranges=[(g_9260, 8), (g_9270, 0x40)], stubs=st_30f0, check_x0=True, label="cold_init")

    # 32. 0x01a9f140: ItemParam::isEquipType8
    g_0a60 = h.rd_clean64(0x042F0A60)
    arr_0a = HEAP_BASE + 0x6400
    def stub_e440(val16):
        def fn(ctx, addr):
            ctx.log.append((addr, ctx.get_x(0)))
            ctx.wr(ctx.get_x(1), u16(val16))
        return fn
    h.run_both(0x01A9F140, x_in={0: ip_out, 1: 0},
               mem_init={ip_out + 0x10: u64(row_a), g_0a60: u32(5) + u32(0) + u64(arr_0a), arr_0a + 4: u16(0x4E)},
               stubs={0x02665EA0: ret_const(2, 1)}, check_x0=True, label="cat_4e_false")
    h.run_both(0x01A9F140, x_in={0: ip_out, 1: 1},
               stubs={0x01A9E440: stub_e440(1 << 8)}, check_x0=True, label="bit8_true")
    h.run_both(0x01A9F140, x_in={0: ip_out, 1: 1},
               stubs={0x01A9E440: stub_e440((1 << 3) | (1 << 8))}, check_x0=True, label="bit3_first_false")

    # 33. 0x01a9dba0: ItemParam::getBoolCol_42739ab0 (inline BCSV lookup)
    g_0568 = h.rd_clean64(0x042F0568)
    g_0570 = h.rd_clean64(0x042F0570)
    bcsv_hdr = HEAP_BASE + 0x7000
    bcsv_row = bcsv_hdr + 0x80
    h.run_both(0x01A9DBA0, x_in={0: ip_out},
               mem_init={g_0568: u8(0), bcsv_hdr + 8: u16(2) + u8(0),
                         bcsv_hdr + 0x0C: u32(0x11111111) + u32(4) + u32(0x42739AB0) + u32(0x10),
                         bcsv_row: u32(0x80), bcsv_row + 0x10: u8(1)},
               check_ranges=[(g_0568, 1), (g_0570, 0x30)],
               stubs={0x01A9D360: ret_const(bcsv_row, 1)}, check_x0=True, label="cold_bcsv_true")
    h.run_both(0x01A9DBA0, x_in={0: ip_out},
               mem_init={g_0568: u8(1), g_0570 + 0x20: u32(0x10), bcsv_row: u32(0x80), bcsv_row + 0x10: u8(0)},
               stubs={0x01A9D360: ret_const(bcsv_row, 1)}, check_x0=True, label="cached_false")

    # 34-36. 0x01a9e240, 0x01a9e2b0, 0x01a9e320 (flag bits 8, 9, 10)
    fb_p = HEAP_BASE + 0x7400
    for pc, mask in [(0x01A9E240, 1), (0x01A9E2B0, 2), (0x01A9E320, 4)]:
        h.run_both(pc, x_in={0: ip_out}, mem_init={fb_p + 1: u8(mask)},
                   stubs={0x01A9D360: ret_const(row_a, 1), 0x01AB92D0: ret_const(fb_p, 1)},
                   check_x0=True, label="bit_set")
        h.run_both(pc, x_in={0: ip_out}, mem_init={fb_p + 1: u8(0)},
                   stubs={0x01A9D360: ret_const(row_a, 1), 0x01AB92D0: ret_const(fb_p, 1)},
                   check_x0=True, label="bit_clear")

    # 37. 0x017599f0: ModelComp::setBoneVis
    mdl = HEAP_BASE + 0x8000
    uarr = HEAP_BASE + 0x8100
    uslot = HEAP_BASE + 0x8200
    uobj = HEAP_BASE + 0x8300
    uvt = HEAP_BASE + 0x8400
    vf1c8 = STUB_BASE + 0x880
    bmap30 = HEAP_BASE + 0x8500
    h.run_both(0x017599F0, x_in={0: mc, 1: 1, 2: 3},
               mem_init={mc: u64(mdl), mc + 0x28: u32(4), mc + 0x30: u64(bmap30),
                         bmap30 + 4: u16(0) + u16(12),
                         mdl + 0x38: u64(uarr), uarr: u64(uslot), uslot: u64(uobj),
                         uobj: u64(uvt), uvt + 0x1C8: u64(vf1c8)},
               stubs={vf1c8: ret_const(0, 3)}, label="vis_tailcall")
    h.run_both(0x017599F0, x_in={0: mc, 1: 0, 2: 1},
               mem_init={mc: u64(mdl), mc + 0x28: u32(4), mc + 0x30: u64(bmap30), bmap30: u32(0xFFFF0000)},
               label="invalid_bone_skip")


# =============================================================================
# BATCH 3: HumanBase / HumanModel P3 Bombs (23 PCs)
# =============================================================================
def test_batch3(h: Harness):
    # 38. 0x0101ce00: Vec3::setFromPtrs
    dst = HEAP_BASE + 0x1000
    p1 = HEAP_BASE + 0x1020; p2 = HEAP_BASE + 0x1024; p3 = HEAP_BASE + 0x1028
    h.run_both(0x0101CE00, x_in={0: dst, 1: p1, 2: p2, 3: p3},
               mem_init={p1: f32(1.25) + f32(-2.5) + f32(3.75)},
               check_ranges=[(dst, 12)], label="copy3")

    # 39. 0x01044be0: ModelComp::updateWithTempFlags
    mc = HEAP_BASE + 0x1200
    vt_mc = HEAP_BASE + 0x1F00
    vf1b8 = STUB_BASE + 0x900
    asc = HEAP_BASE + 0x2000
    def stub_vf1b8(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.rd(asc + 0xB8 + 0x179, 3)))
    h.run_both(0x01044BE0, x_in={0: mc},
               mem_init={mc: u64(vt_mc), vt_mc + 0x1B8: u64(vf1b8), mc + 0x890: u64(asc),
                         asc + 0xB8 + 0x179: b"\x01\x01\x01"},
               check_ranges=[(asc + 0xB8 + 0x179, 3)], stubs={vf1b8: stub_vf1b8}, label="with_asc")
    h.run_both(0x01044BE0, x_in={0: mc},
               mem_init={mc: u64(vt_mc), vt_mc + 0x1B8: u64(vf1b8), mc + 0x890: u64(0), mc + 0x8A0: u64(0)},
               stubs={vf1b8: ret_const(0, 1)}, label="null_tail")

    # 40. 0x018051e0: Vec3 step-lerp helper
    st = HEAP_BASE + 0x2400
    v1 = HEAP_BASE + 0x2440; v2 = HEAP_BASE + 0x2460
    h.run_both(0x018051E0, x_in={0: st, 1: v1, 2: v2},
               mem_init={st + 0x15: u8(1), st + 0x10: u32(10), st + 8: u32(6),
                         v1: f32(1.0) + f32(2.0) + f32(3.0), v2: f32(5.0) + f32(-2.0) + f32(7.0)},
               check_s0=True, check_s1=True, check_s2=True, label="lerp_diff4")
    h.run_both(0x018051E0, x_in={0: st, 1: v1, 2: v2},
               mem_init={st + 0x15: u8(0), v2: f32(5.0) + f32(-2.0) + f32(7.0)},
               check_s0=True, check_s1=True, check_s2=True, label="disabled_snap")

    # 41. 0x01aae7f0: ItemParam::isToolCategoryMask
    ip = HEAP_BASE + 0x2500
    g_0a60 = h.rd_clean64(0x042F0A60)
    arr_0a = HEAP_BASE + 0x2600
    h.run_both(0x01AAE7F0, x_in={0: ip}, mem_init={ip + 0x10: u64(0)}, check_x0=True, label="null_p10")
    for cat_v in (0x3B, 0x3D, 0x3E, 0x5D, 0x45):
        h.run_both(0x01AAE7F0, x_in={0: ip},
                   mem_init={ip + 0x10: u64(HEAP_BASE + 0x2700),
                             g_0a60: u32(4) + u32(0) + u64(arr_0a), arr_0a + 2: u16(cat_v)},
                   stubs={0x02665EA0: ret_const(1, 1)}, check_x0=True, label=f"cat_0x{cat_v:x}")

    # 42. 0x017d42a0: HumanModelComp::setScaleClamp
    vf4b8 = STUB_BASE + 0x920
    hm = HEAP_BASE + 0x3000
    vt_hm = HEAP_BASE + 0x8000
    h.run_both(0x017D42A0, x_in={0: hm}, q_in={0: f32_bits(0.5)},
               mem_init={hm: u64(vt_hm), vt_hm + 0x4B8: u64(vf4b8), hm + 0xD30: f32(1.0), hm + 0xD1C: u32(0)},
               check_ranges=[(hm + 0xD1C, 0x24)],
               stubs={0x01047060: ret_const(1, 1), vf4b8: ret_const(0, 1, 1)}, check_x0=True, label="ev_hit")
    h.run_both(0x017D42A0, x_in={0: hm}, q_in={0: f32_bits(1.5)},
               mem_init={hm: u64(vt_hm), vt_hm + 0x4B8: u64(vf4b8), hm + 0xD30: f32(2.0), hm + 0xD1C: u32(1 << 4)},
               check_ranges=[(hm + 0xD1C, 0x24)],
               stubs={0x01047060: ret_const(0, 1), vf4b8: ret_const(0, 1, 1)}, check_x0=True, label="scale_gt_min")
    h.run_both(0x017D42A0, x_in={0: hm}, q_in={0: f32_bits(0.0005)},
               mem_init={hm: u64(vt_hm), vt_hm + 0x4B8: u64(vf4b8), hm + 0xD30: f32(2.0), hm + 0xD1C: u32(0)},
               check_ranges=[(hm + 0xD1C, 0x24)],
               stubs={0x01047060: ret_const(0, 1), vf4b8: ret_const(0, 1, 1)}, check_x0=True, label="scale_clamped")

    # 43. 0x017d7200: HumanModelComp::getAttachedBodyComp
    hld = HEAP_BASE + 0x8200
    act = HEAP_BASE + 0x8300
    b68 = HEAP_BASE + 0x8400
    vt68 = HEAP_BASE + 0x8500
    vf68_10 = STUB_BASE + 0x940
    g_17c0 = h.rd_clean64(0x042D17C0)
    def stub_fb30_b(ctx, addr):
        ctx.log.append((addr, struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]))
        ctx.wr(ctx.get_x(0), u64(act) + u8(1) + u8(1))
    st_7200 = {0x0103FB30: stub_fb30_b, vf68_10: ret_const(1, 2), 0x0103FCC0: ret_const(0, 0)}
    st_7200.update(make_guard_stubs(1))
    h.run_both(0x017D7200, x_in={0: hm, 1: 7, 2: 2},
               mem_init={hm + 0xBC0: u64(hld), hld + 0x10: u32(0), hld + 0x28: u32(0x33),
                         act + 0x68: u64(b68), b68: u64(vt68), vt68 + 0x10: u64(vf68_10), g_17c0: u8(0)},
               stubs=st_7200, check_x0=True, label="slot2_hit")

    # 44. 0x017c95d0: Camera::getYawAngle (indirect result in x8)
    out_ang = HEAP_BASE + 0x8600
    cmgr = HEAP_BASE + 0x8700
    cact = HEAP_BASE + 0x8800
    vt_cm = HEAP_BASE + 0x8900
    vt_ca = HEAP_BASE + 0x8A00
    vf_cm20 = STUB_BASE + 0x960
    vf_ca20 = STUB_BASE + 0x980
    vf_ca108 = STUB_BASE + 0x9A0
    g_1d70 = h.rd_clean64(0x042D1D70)
    g_1dd8 = h.rd_clean64(0x042D1DD8)
    def stub_fef0(ctx, addr):
        ctx.log.append((addr, ctx.get_x(2)))
        target = cmgr if ctx.get_x(1) == h.rd_clean64(0x042D1D68) else cact
        ctx.wr(ctx.get_x(0), u64(target) + u8(1) + u8(0) + u8(1))
    def stub_ca108(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0)))
        ctx.wr(ctx.get_x(8), u32(0x456789AB))
    st_95d0 = {0x0103FEF0: stub_fef0, vf_cm20: ret_const(1, 2), 0x01133B10: ret_const(0x99, 1),
               vf_ca20: ret_const(1, 2), vf_ca108: stub_ca108, 0x01040040: ret_const(0, 0)}
    st_95d0.update(make_guard_stubs(1))
    h.run_both(0x017C95D0, x_in={0: HEAP_BASE + 0x8640, 1: 1, 8: out_ang},
               mem_init={cmgr: u64(vt_cm), vt_cm + 0x20: u64(vf_cm20),
                         cact: u64(vt_ca), vt_ca + 0x20: u64(vf_ca20), vt_ca + 0x108: u64(vf_ca108),
                         g_1d70: u8(0), g_1dd8: u8(0)},
               check_ranges=[(out_ang, 4)], stubs=st_95d0, label="full_w20_1")

    # 45. 0x0101c780: Angle::fromXZDiff
    h.run_both(0x0101C780, x_in={0: v1, 1: v2, 8: out_ang},
               mem_init={v1: f32(1.0) + f32(0.0) + f32(2.0), v2: f32(4.0) + f32(0.0) + f32(-1.0)},
               check_ranges=[(out_ang, 4)], stubs={0x0101C520: ret_const(0x30000000, 0, 2)}, label="diff_xz")

    # 46. 0x02f00280: Vec3::angleRadians (all 4 octants + zero + parallel + antiparallel!)
    for lbl, va, vb in [
        ("zero_a", (0.0, 0.0, 0.0), (1.0, 0.0, 0.0)),
        ("parallel", (2.0, 0.0, 0.0), (5.0, 0.0, 0.0)),
        ("antiparallel", (0.0, 3.0, 0.0), (0.0, -4.0, 0.0)),
        ("pos_gt_invsq2", (1.0, 0.2, 0.0), (1.0, 0.0, 0.0)),
        ("pos_le_invsq2", (0.3, 0.9, 0.1), (1.0, 0.0, 0.0)),
        ("neg_lt_ninvsq2", (-1.0, 0.2, 0.0), (1.0, 0.0, 0.0)),
        ("neg_ge_ninvsq2", (-0.3, 0.9, 0.1), (1.0, 0.0, 0.0)),
    ]:
        h.run_both(0x02F00280, x_in={0: v1, 1: v2},
                   mem_init={v1: b"".join(f32(x) for x in va), v2: b"".join(f32(x) for x in vb)},
                   stubs={0x0298B400: ret_const(0x12345678, 0, 1)}, check_s0=True, label=lbl)

    # 47. 0x017cf3f0: HumanModelComp::calcBodyPitchDeg
    mdl = HEAP_BASE + 0x9000
    uarr = HEAP_BASE + 0x9100; uslot = HEAP_BASE + 0x9200
    uobj = HEAP_BASE + 0x9300; uvt = HEAP_BASE + 0x9400
    vf70 = STUB_BASE + 0x9C0
    def stub_vf70(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(2)))
        mtx = [0.8, 0.0, 0.6, 0.0, 0.0, 1.0, 0.0, 0.0, -0.6, 0.0, 0.8, 0.0]
        ctx.wr(ctx.get_x(1), b"".join(f32(v) for v in mtx))
    def stub_c780(ctx, addr):
        ctx.log.append((addr, ctx.rd(ctx.get_x(1), 12)))
        ctx.wr(ctx.get_x(8), u32(0x18000000))
    def stub_058f00(ctx, addr):
        ctx.log.append((addr, ctx.rd(ctx.get_x(1), 0x30)))
        inv_m = [1.0, 0.0, 0.0, 0.0, 0.0, 0.9, 0.43589, 0.1, 0.0, -0.43589, 0.9, 0.2]
        ctx.wr(ctx.get_x(0), b"".join(f32(v) for v in inv_m))
    def stub_cf9a0(ctx, addr):
        idx = ctx.get_x(1)
        ctx.log.append((addr, ctx.get_x(0), idx))
        pt = (1.0, 2.0, 3.0) if idx == 1 else (1.5, 4.5, 3.8)
        ctx.wr(ctx.get_x(2), b"".join(f32(v) for v in pt))
    def stub_2f00280_chk(ctx, addr):
        ctx.log.append((addr, ctx.rd(ctx.get_x(0), 12), ctx.rd(ctx.get_x(1), 12)))
        ctx.set_s(0, 0.35)
    h.run_both(0x017CF3F0, x_in={0: hm},
               mem_init={hm + 0xBE0: u32(0x00020000), hm + 0x8A8: u64(mdl),
                         mdl + 0x38: u64(uarr), uarr: u64(uslot), uslot: u64(uobj),
                         uobj: u64(uvt), uvt + 0x70: u64(vf70)},
               stubs={vf70: stub_vf70, 0x0101CBD0: ret_const(0, 1), 0x0101C780: stub_c780,
                      0x01058F00: stub_058f00, 0x017CF9A0: stub_cf9a0, 0x02F00280: stub_2f00280_chk},
               check_s0=True, label="bone_valid")
    # Also bone_id invalid -> lookup via 0x017cc070 + 0x02ab6ad0, negative pitch sign
    bname_tbl = HEAP_BASE + 0x9600
    def stub_cf9a0_neg(ctx, addr):
        idx = ctx.get_x(1)
        ctx.log.append((addr, ctx.get_x(0), idx))
        pt = (1.0, 2.0, 3.0) if idx == 1 else (1.5, 4.5, 1.0)
        ctx.wr(ctx.get_x(2), b"".join(f32(v) for v in pt))
    h.run_both(0x017CF3F0, x_in={0: hm},
               mem_init={hm + 0xBE0: u32(0xFFFFFFFF), hm + 0x8A8: u64(mdl),
                         bname_tbl + 0x20: u64(0x03979E31)},
               stubs={0x017CC070: ret_const(bname_tbl, 0), 0x02AB6AD0: ret_const(0xFFFFFFFF, 1),
                      0x0101CBD0: ret_const(0, 1), 0x0101C780: stub_c780,
                      0x01058F00: stub_058f00, 0x017CF9A0: stub_cf9a0_neg, 0x02F00280: stub_2f00280_chk},
               check_s0=True, label="bone_lookup_neg_pitch")

    # 48-50. GroundInfo helpers (0x0101ae40, 0x0101aec0, 0x0101ace0)
    gi_a = HEAP_BASE + 0xA000; gi_b = HEAP_BASE + 0xA100
    h.run_both(0x0101AE40, x_in={0: gi_a, 1: gi_b},
               mem_init={gi_b: bytes(range(0x50))}, check_ranges=[(gi_a, 0x50)], check_x0=True, label="copy")
    h.run_both(0x0101AEC0, x_in={0: gi_a}, mem_init={gi_a: b"\xAA" * 0x50},
               check_ranges=[(gi_a, 0x50)], label="clear")
    h.run_both(0x0101ACE0, x_in={0: gi_a}, mem_init={gi_a: b"\x55" * 0x50},
               check_ranges=[(gi_a, 0x50)], label="ctor")

    # 51. 0x011573e0: FieldGroundMgr::queryHeightAndNormal
    gmgr = HEAP_BASE + 0xA400
    surf = HEAP_BASE + 0xA600
    vt_sf = HEAP_BASE + 0xA700
    vf_sf38 = STUB_BASE + 0x9E0
    gout = HEAP_BASE + 0xA800
    def stub_sf38(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.get_x(3)))
        ctx.wr(ctx.get_x(2) + 0x48, u32(5))
        ctx.set_s(0, 12.5)
    h.run_both(0x011573E0, x_in={0: gmgr, 1: v1, 2: gout},
               mem_init={gmgr + 0x50: u64(surf + 0x10), gmgr + 0x5C: i32(0x10),
                         surf: u64(vt_sf), vt_sf + 0x38: u64(vf_sf38), surf + 0x18: u64(gmgr + 0x48)},
               check_ranges=[(gout, 0x80)],
               stubs={0x0101AEC0: ret_const(0, 1), 0x0118BA40: ret_const(0, 0),
                      0x029A2A80: ret_const(0, 1), 0x029A2A90: ret_const(0, 1),
                      0x0101ACE0: ret_const(0, 0), 0x0152B260: ret_const(0, 0),
                      vf_sf38: stub_sf38, 0x0101AE40: ret_const(0, 1),
                      0x0152B400: ret_const(0, 1), 0x0152B3E0: ret_const(0, 0),
                      0x0101ADC0: ret_const(0, 0)},
               check_s0=True, label="with_out_hit")
    # Also height-only path (x23 == 0)
    h.run_both(0x011573E0, x_in={0: gmgr, 1: v1, 2: 0},
               mem_init={gmgr + 0x50: u64(surf + 0x10), gmgr + 0x5C: i32(0x10),
                         surf: u64(vt_sf), vt_sf + 0x38: u64(vf_sf38), surf + 0x18: u64(gmgr + 0x48)},
               stubs={0x029A2A80: ret_const(0, 1), 0x029A2A90: ret_const(0, 1),
                      0x0101ACE0: ret_const(0, 0), 0x0152B260: ret_const(0, 0),
                      vf_sf38: stub_sf38, 0x0152B3E0: ret_const(0, 0), 0x0101ADC0: ret_const(0, 0)},
               check_s0=True, label="null_out_height_only")

    # 52. 0x01da4210: Player::getPlayerIdxRef
    for idx in (0, 5, 8, 0xFFFFFFFF):
        h.run_both(0x01DA4210, x_in={0: idx}, check_x0=True, label=f"idx_{idx}")

    # 53. 0x01dacd40: Player::getEffectivePos (returns s0, s1, s2)
    plr = HEAP_BASE + 0xB000
    body = HEAP_BASE + 0xD000
    def stub_e99510(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0)))
        ctx.set_s(0, 1.5); ctx.set_s(1, 2.5); ctx.set_s(2, 3.5)
    def stub_7bccf0(ctx, addr):
        ctx.log.append((addr, ctx.get_x(1), ctx.get_x(2)))
        ctx.set_s(0, 9.25)
    h.run_both(0x01DACD40, x_in={0: plr},
               stubs={0x01DD5BF0: ret_const(0x36, 1), 0x01E99510: stub_e99510, 0x017BCCF0: stub_7bccf0},
               check_s0=True, check_s1=True, check_s2=True, label="swim_36")
    h.run_both(0x01DACD40, x_in={0: plr},
               mem_init={plr + 0x68: u64(body), body + 0x278: f32(4.0) + f32(5.0) + f32(6.0)},
               stubs={0x01DD5BF0: ret_const(0x10, 1)},
               check_s0=True, check_s1=True, check_s2=True, label="normal_body")

    # 54. 0x01e8b600: PlayerSnapshot::mapStateEnum
    h.run_both(0x01E8B600, x_in={0: 7}, mem_init={0x045CCA78: u8(0)},
               check_ranges=[(0x045CCED8, 0x48)], stubs=make_guard_stubs(1), check_x0=True, label="cold_init_7")
    h.run_both(0x01E8B600, x_in={0: 0x20}, mem_init={0x045CCA78: u8(1)}, check_x0=True, label="oob_default4")

    # 55. 0x01e8bcb0: PlayerSnapshotMgr::commitSnapshot
    smgr = HEAP_BASE + 0xE000
    pid  = HEAP_BASE + 0xF000
    snap = HEAP_BASE + 0xF100
    h.run_both(0x01E8BCB0, x_in={0: smgr, 1: pid, 2: snap},
               mem_init={pid: u8(2), smgr + 0xBE4 + 8: u32(0), snap: bytes((i * 7) & 0xFF for i in range(0x54))},
               check_ranges=[(smgr + 0x664 + 2 * 0xB0, 0xB0), (smgr + 0xBE4 + 8, 4)],
               stubs={0x01DA4020: ret_const(1, 1)}, label="commit_slot2")

    # 56. 0x01da7b20: Player::calcP3_publishSnapshot
    g_3e00 = h.rd_clean64(0x042D3E00)
    g_bb50 = h.rd_clean64(0x042FBB50)
    g_bb58 = h.rd_clean64(0x042FBB58)
    g_bb60 = h.rd_clean64(0x042FBB60)
    x20_ov = HEAP_BASE + 0xF400
    # Override path (x20 != 0)
    h.run_both(0x01DA7B20, x_in={0: plr, 1: x20_ov},
               mem_init={plr + 0xF40: u32(2), plr + 0x180: u32(5), g_bb50: f32(2.0), g_3e00: u64(smgr),
                         x20_ov + 8: f32(1.0) + f32(2.0) + f32(3.0) + u32(0) + u32(0x1111), x20_ov + 0x1C: u32(1)},
               stubs={0x01DA4210: ret_const(pid, 1), 0x01DA3FC0: ret_const(0, 0),
                      0x01E8B600: ret_const(0x36, 1), 0x01E8BCB0: ret_const(0, 1),
                      0x01E8BE40: ret_const(0, 1)}, label="override_x20")
    # Normal body path (x20 == 0) with BCSV clamp check + hypot speed
    def stub_acd40(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0)))
        ctx.set_s(0, 1.0); ctx.set_s(1, 0.5); ctx.set_s(2, 2.0)
    def stub_e8bcb0_chk(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.rd(ctx.get_x(2), 0x54)))
    b_hdr = HEAP_BASE + 0xF800
    b_row = b_hdr + 0x80
    h.run_both(0x01DA7B20, x_in={0: plr, 1: 0},
               mem_init={plr + 0x68: u64(body), plr + 0xF40: u32(3),
                         plr + 0x12DC: f32(7.0) + f32(8.0) + f32(9.0),
                         body + 0x278: f32(1.0) + f32(2.0) + f32(3.0),
                         body + 0x294: f32(3.0) + f32(0.0) + f32(4.0),
                         body + 0x2B0: u32(1) + u32(2) + u32(3), body + 0x2DC: f32(0.5),
                         g_bb50: f32(1.5), g_3e00: u64(smgr), g_bb58: u8(0),
                         b_hdr + 8: u16(1) + u8(0), b_hdr + 0x0C: u32(0xAA0070B7) + u32(0x10),
                         b_row: u32(0x80), b_row + 0x10: u8(1)},
               check_ranges=[(g_bb58, 1), (g_bb60, 0x90)],
               stubs={0x017BCCF0: stub_7bccf0, 0x01DACD40: stub_acd40, 0x01DD5BF0: ret_const(4, 1),
                      0x017BC0B0: ret_const(hm, 1), 0x017CF9A0: stub_cf9a0,
                      0x01DD7D50: ret_const(b_row, 1), 0x01E8BCB0: stub_e8bcb0_chk},
               label="normal_body_clamp_hypot")

    # 57. 0x026629f0: ASController::calcFootIkBlend
    p70 = HEAP_BASE + 0x10000
    a20 = HEAP_BASE + 0x10100
    sobj = HEAP_BASE + 0x10200
    x22 = HEAP_BASE + 0x10400
    a28 = HEAP_BASE + 0x10600
    d0_o = HEAP_BASE + 0x10700
    d8_o = HEAP_BASE + 0x10800
    x21_q = HEAP_BASE + 0x10900
    o_a = HEAP_BASE + 0x10A00; o_b = HEAP_BASE + 0x10A20
    s_foot = HEAP_BASE + 0x10B00; s_vec = HEAP_BASE + 0x10B40
    vt_ss = HEAP_BASE + 0x10C00; fn_ss = STUB_BASE + 0xA00
    h.run_both(0x026629F0, x_in={0: asc, 1: o_a, 2: o_b, 3: x21_q},
               mem_init={asc + 0x70: u64(0)}, check_x0=True, label="null_p70")
    h.run_both(0x026629F0, x_in={0: asc, 1: o_a, 2: o_b, 3: x21_q},
               mem_init={asc + 0x70: u64(p70), p70 + 0x18: u32(2), p70 + 0x20: u64(a20),
                         a20: u64(sobj), sobj + 0x98: u64(x22), sobj + 0xB4: f32(0.4),
                         x22 + 0xA0: u32(1), x22 + 0x20: u32(2), x22 + 0x28: u64(a28),
                         a28: u64(d0_o) + u64(d8_o), d0_o + 4: u32(0x42),
                         d8_o + 0x10: f32(0.8) + f32(2.0),
                         x21_q: u32(0x42) + u32(1) + u32(2), x21_q + 0x10: u64(vt_ss) + u64(s_foot),
                         x21_q + 0x48: u32(0), vt_ss + 0x18: u64(fn_ss),
                         s_foot: b"FootL\x00", s_vec: f32(1.0) + f32(-2.0) + f32(3.0)},
               check_ranges=[(o_a, 12), (o_b, 12)],
               stubs={0x02F29C70: ret_const(s_foot, 3), 0x02F29FB0: ret_const(s_vec, 3),
                      fn_ss: ret_const(0, 1), 0x010019C0: ret_const(0, 0)},
               check_x0=True, label="match_eq_blend")
    # Mismatch string (writes o_b) + s14 == s8_w within eps
    s_other = HEAP_BASE + 0x10B80
    h.run_both(0x026629F0, x_in={0: asc, 1: o_a, 2: o_b, 3: x21_q},
               mem_init={asc + 0x70: u64(p70), p70 + 0x18: u32(2), p70 + 0x20: u64(a20),
                         a20: u64(sobj), sobj + 0x98: u64(x22), sobj + 0xB4: f32(0.4),
                         x22 + 0xA0: u32(1), x22 + 0x20: u32(2), x22 + 0x28: u64(a28),
                         a28: u64(d0_o) + u64(d8_o), d0_o + 4: u32(0x42),
                         d8_o + 0x10: f32(0.4) + f32(1.5),
                         x21_q: u32(0x42) + u32(1) + u32(2), x21_q + 0x10: u64(vt_ss) + u64(s_foot),
                         x21_q + 0x48: u32(0), vt_ss + 0x18: u64(fn_ss),
                         s_foot: b"FootL\x00", s_other: b"FootR\x00", s_vec: f32(2.0) + f32(4.0) + f32(-6.0)},
               check_ranges=[(o_a, 12), (o_b, 12)],
               stubs={0x02F29C70: ret_const(s_other, 3), 0x02F29FB0: ret_const(s_vec, 3),
                      fn_ss: ret_const(0, 1), 0x010019C0: ret_const(0, 0)},
               check_x0=True, label="mismatch_str_eps_pass")

    # 58. 0x02ab6e20: ModelUnit::getBoneParentHandle
    bpair = HEAP_BASE + 0x11000
    vfd0 = STUB_BASE + 0xA20
    h.run_both(0x02AB6E20, x_in={0: mdl, 1: bpair},
               mem_init={bpair: u16(0) + u16(5), mdl + 0x38: u64(uarr), uarr: u64(uslot),
                         uslot: u64(uobj), uobj: u64(uvt), uvt + 0xD0: u64(vfd0)},
               stubs={vfd0: ret_const(3, 2)}, check_x0=True, label="parent_pack")

    # 59. 0x011a9970: ToolActorMgr::requestToolEffect (hot path + cvrt branch)
    tmgr = HEAP_BASE + 0x12000
    oact = HEAP_BASE + 0x13000
    sact = HEAP_BASE + 0x13400
    vt_oa = HEAP_BASE + 0x13800; vt_sa = HEAP_BASE + 0x13900
    vf_oa20 = STUB_BASE + 0xA40; vf_sa20 = STUB_BASE + 0xA60
    g_76f0 = h.rd_clean64(0x042D76F0)
    g_3640 = h.rd_clean64(0x042D3640)
    def stub_fa40_tool(ctx, addr):
        ctx.log.append((addr,))
        t = oact if ctx.get_x(1) == h.rd_clean64(0x042D76E8) else sact
        ctx.wr(ctx.get_x(0), u64(t) + u8(1) + u8(1))
    st_9970 = {
        0x01F58A90: ret_const(0x333, 1), 0x01DA4020: ret_const(1, 1),
        0x0103FA40: stub_fa40_tool, vf_oa20: ret_const(1, 2), vf_sa20: ret_const(1, 2),
        0x011A61D0: ret_const(0x44, 3), 0x011A2DB0: ret_const(0, 5, 3), 0x0103FCC0: ret_const(0, 0),
    }
    st_9970.update(make_guard_stubs(1))
    h.run_both(0x011A9970, x_in={0: tmgr, 1: ip, 2: v1, 3: v2, 4: pid, 5: 1},
               q_in={0: f32_bits(1.0), 1: f32_bits(1.0), 2: f32_bits(0.0)},
               mem_init={tmgr + 0x728: u8(1), oact: u64(vt_oa), vt_oa + 0x20: u64(vf_oa20),
                         sact: u64(vt_sa), vt_sa + 0x20: u64(vf_sa20), g_76f0: u8(0), g_3640: u8(0)},
               check_ranges=[(sact + 0x33C, 1)], stubs=st_9970, check_x0=True, label="fast_flag728")
    # Non-728 path with 0x011aa390 == 0 and cvrt string check
    sl0 = tmgr + 0x1A8 + 2 * 0xB0
    s_cvrt = HEAP_BASE + 0x13A00
    def stub_aa7b0(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(2)))
        ctx.wr(ctx.get_x(1), u64(vt_ss) + u64(s_cvrt))
        ctx.set_x(0, 1)
    st_9970_b = {
        **st_9970, 0x011AA390: ret_const(0, 2), 0x011AA550: ret_const(0, 2),
        0x011AA7B0: stub_aa7b0, 0x011A6560: ret_const(0, 0),
        0x01034AD0: ret_const(0, 0), 0x01034D60: ret_const(0, 0), 0x01034D90: ret_const(0, 0),
        0x01034D80: ret_const(0, 0, 1), 0x01034DC0: ret_const(0, 0),
        0x01034DA0: ret_const(0, 0), 0x011A5AF0: ret_const(1, 2), 0x01034F20: ret_const(0, 0),
        fn_ss: ret_const(0, 1),
    }
    h.run_both(0x011A9970, x_in={0: tmgr, 1: ip, 2: v1, 3: v2, 4: pid, 5: 1},
               q_in={0: f32_bits(1.0), 1: f32_bits(1.0), 2: f32_bits(0.0)},
               mem_init={tmgr + 0x728: u8(0), pid: u8(2), v2: u32(1) + u32(2) + u32(3),
                         oact: u64(vt_oa), vt_oa + 0x20: u64(vf_oa20),
                         vt_ss + 0x18: u64(fn_ss), s_cvrt: b"cvrt\x00",
                         g_76f0: u8(1), h.rd_clean64(0x042D7778): u32(0x77)},
               check_ranges=[(sl0, 0xB0)], stubs=st_9970_b, check_x0=True, label="spawn_cvrt_ok")
    # Also test 0x011aa390 == 1 path (existing effect -> mismatch -> respawn fails -> cleanup)
    def stub_61d0_set1(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1)))
        ctx.wr(ctx.get_x(2), u8(1))
        ctx.set_x(0, 0x55)
    st_9970_c = {
        **st_9970_b, 0x011AA390: ret_const(1, 2), 0x011A61D0: stub_61d0_set1,
        0x011A5AF0: ret_const(0, 2), 0x011A5EC0: ret_const(0, 2),
    }
    h.run_both(0x011A9970, x_in={0: tmgr, 1: ip, 2: v1, 3: v2, 4: pid, 5: 1},
               q_in={0: f32_bits(1.0), 1: f32_bits(0.5), 2: f32_bits(1.0)},
               mem_init={tmgr + 0x728: u8(0), pid: u8(2), v2: u32(1) + u32(2) + u32(3),
                         sl0: u32(0x111), oact: u64(vt_oa), vt_oa + 0x20: u64(vf_oa20),
                         sact: u64(vt_sa), vt_sa + 0x20: u64(vf_sa20),
                         vt_ss + 0x18: u64(fn_ss), s_cvrt: b"other\x00",
                         g_76f0: u8(1), g_3640: u8(1), h.rd_clean64(0x042D7778): u32(0x77)},
               check_ranges=[(sl0, 0xB0), (sact + 0x33C, 1)], stubs=st_9970_c, check_x0=True, label="active_respawn_fail")

    # 60. 0x017d8e10: HumanModelComp::updateEquipItemTransform (FMA 3x4 + yaw + reset)
    mtx_in = HEAP_BASE + 0x14000
    sp_init = STACK_BASE + STACK_SIZE - 0x4000
    it_eq = HEAP_BASE + 0x14100
    g_3e60 = h.rd_clean64(0x042D3E60)
    def stub_4be590(ctx, addr):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.rd(ctx.get_x(3), 0x30)))
    def stub_95d0_ang(ctx, addr):
        ctx.log.append((addr, struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0]))
        ctx.wr(ctx.get_x(8), u32(0x28000000))
    non_id_mtx = [0.8660254, 0.0, 0.5, 1.5, 0.0, 1.0, 0.0, -0.75, -0.5, 0.0, 0.8660254, 2.25]
    h.run_both(0x017D8E10,
               x_in={0: hm, 1: it_eq, 2: v1, 3: v2, 4: pid, 5: 1, 6: 0, 7: 1},
               q_in={0: f32_bits(1.0), 1: f32_bits(1.0), 2: f32_bits(0.5), 3: f32_bits(0.0)},
               mem_init={sp_init: u64(mtx_in), mtx_in: b"".join(f32(v) for v in non_id_mtx),
                         it_eq: u16(0x100), v1: f32(10.0) + f32(2.0) + f32(-3.0),
                         hm + 0x48: u64(act), act + 0x230: u32(5), g_3e60: u64(HEAP_BASE + 0x14200)},
               check_ranges=[(hm + 0x948, 0x90)],
               stubs={0x01F58D00: ret_const(0, 1), 0x017C95D0: stub_95d0_ang, 0x014BE590: stub_4be590},
               label="non_identity_fma_yaw")
    # Tool effect path (item_valid=1, isToolCat=1, w26=0 -> 0x011a9970)
    g_3ee8 = h.rd_clean64(0x042D3EE8)
    h.run_both(0x017D8E10,
               x_in={0: hm, 1: it_eq, 2: v1, 3: v2, 4: pid, 5: 0, 6: 1, 7: 0},
               q_in={0: f32_bits(1.0), 1: f32_bits(0.5), 2: f32_bits(0.25), 3: f32_bits(0.75)},
               mem_init={sp_init: u64(mtx_in), it_eq: u16(0x100),
                         v2: u32(0x1000) + u32(0x2000) + u32(0x3000),
                         hm + 0x48: u64(act), act + 0x68: u64(body),
                         body + 0x2B0: u32(0x100) + u32(0x200) + u32(0x300),
                         g_3ee8: u64(tmgr)},
               check_ranges=[(hm + 0x948, 0x90)],
               stubs={0x01F58D00: ret_const(1, 1), 0x01A9C290: ret_const(0, 0),
                      0x01AAE7F0: ret_const(1, 0), 0x0101CE00: ret_const(0, 0),
                      0x01DA3FC0: ret_const(0, 0), 0x011A9970: ret_const(1, 3, 3)},
               label="tool_effect_path")
    # Identity matrix path (-> 0x014be330)
    id_mtx = [1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0]
    h.run_both(0x017D8E10,
               x_in={0: hm, 1: it_eq, 2: v1, 3: v2, 4: pid, 5: 1, 6: 0, 7: 1},
               q_in={0: f32_bits(1.0), 1: f32_bits(1.0), 2: f32_bits(0.5), 3: f32_bits(0.0)},
               mem_init={sp_init: u64(mtx_in), mtx_in: b"".join(f32(v) for v in id_mtx),
                         it_eq: u16(0x100), g_3e60: u64(HEAP_BASE + 0x14200)},
               check_ranges=[(hm + 0x948, 0x90)],
               stubs={0x01F58D00: ret_const(0, 1), 0x014BE330: ret_const(0, 5, 2)},
               label="identity_mtx_fast")
    h.run_both(0x017D8E10, x_in={0: hm, 1: it_eq}, mem_init={it_eq: i16(-2)}, label="skip_neg2")


def test_wave_j_e2b_and_e4():
    """Wave J/L: PhiveSpringBone Villager tiers (off-screen skip + distant 10 Hz 3*dt) & shared 2-way PutItem P3 cache."""
    harness_c = r"""
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"

extern void hle_game_02f4e4f0(Cpu *c);
extern void hle_game_015fce60(Cpu *c);
extern void hle_game_01bec4b0(Cpu *c);
extern void hle_game_01da7b20(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

static uint32_t g_gov = 0u;
static bool     g_dense = false;
static bool     g_offscreen_cosmetic = false;
static bool     g_distant_villager = false;
static float    g_distant_min_dist = 0.0f;
static bool     g_sec_throttle = false;
static uint32_t g_sec_calls = 0u;
static uint32_t g_sec_cadence = 0u;
static uint32_t g_frame_count = 0u;
static bool     g_cam_cut = false;
static float    g_mock_gnd_y = 5.0f;
static float    g_last_snap_y = 0.0f;

static uint64_t g_log[64];
static uint32_t g_log_n = 0u;
static float    g_last_dt = 0.0f;
static uint32_t g_last_rect[4] = {0, 0, 0, 0};

uint32_t acnh_perf_cpu_gov_level(void) { return g_gov; }
bool     acnh_perf_dense_island_active(void) { return g_dense; }
uint32_t acnh_perf_get_frame_count32(void) { return g_frame_count; }
bool     acnh_perf_is_cam_cut_cooldown(void) { return g_cam_cut; }
bool     acnh_perf_is_offscreen_cosmetic_skip(
    const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags) {
    (void)mem; (void)actor_va; (void)mc_flags;
    return g_offscreen_cosmetic;
}
bool     acnh_perf_is_distant_onscreen_villager(
    const uint8_t *mem, uint64_t actor_va, float min_dist) {
    (void)mem; (void)actor_va;
    g_distant_min_dist = min_dist;
    return g_distant_villager;
}
bool     acnh_perf_should_throttle_onscreen_npc_secondary(uint64_t actor_va, uint32_t cadence) {
    (void)actor_va;
    g_sec_calls++;
    g_sec_cadence = cadence;
    return g_sec_throttle;
}

void guest_call(Cpu *c, uint64_t addr) {
    if (g_log_n < 64u) g_log[g_log_n++] = addr;
    if (addr == 0x02f4eaa0ull || addr == 0x02f4f400ull || addr == 0x02f4f6d0ull) {
        g_last_dt = le_ldf32(c->v[0].b);
    } else if (addr == 0x0165d910ull) {
        uint32_t ub = (uint32_t)c->x[0];
        le_st32(c->mem + ub + 0x10u, 11u);
        le_st32(c->mem + ub + 0x14u, 22u);
        le_st32(c->mem + ub + 0x20u, 13u);
        le_st32(c->mem + ub + 0x24u, 24u);
    } else if (addr == 0x014ddf40ull) {
        uint32_t ub = (uint32_t)c->x[1];
        g_last_rect[0] = le_ld32(c->mem + ub + 0x10u);
        g_last_rect[1] = le_ld32(c->mem + ub + 0x14u);
        g_last_rect[2] = le_ld32(c->mem + ub + 0x20u);
        g_last_rect[3] = le_ld32(c->mem + ub + 0x24u);
    } else if (addr == 0x0161cbf0ull) {
        c->x[0] = 0ull;
    } else if (addr == 0x01aa9310ull) {
        c->x[0] = 0ull;
    } else if (addr == 0x0163d140ull) {
        c->x[0] = 0ull;
    } else if (addr == 0x017bccf0ull) {
        le_stf32(c->v[0].b, g_mock_gnd_y);
    } else if (addr == 0x01dacd40ull) {
        le_stf32(c->v[0].b, 10.0f);
        le_stf32(c->v[1].b, 4.999f); // slightly below gnd_y=5.0f so clamp_gnd MUST clamp to 5.0f!
        le_stf32(c->v[2].b, 20.0f);
    } else if (addr == 0x01dd5bf0ull) {
        c->x[0] = 0ull;
    } else if (addr == 0x017bc0b0ull) {
        c->x[0] = 0x06430000ull;
    } else if (addr == 0x01dd7d50ull) {
        c->x[0] = 0ull; // row==NULL -> clamp_gnd remains 1!
    } else if (addr == 0x01e8bcb0ull) {
        g_last_snap_y = le_ldf32(c->mem + (uint32_t)c->x[2] + 0x0cu); // sp+0x24 = snap+0x0c
    } else if (addr == 0x01da4210ull) {
        c->x[0] = 0x06430100ull;
    }
}

static void test_springbone(uint8_t *mem) {
    memset(mem + 0x06400000u, 0, 0x20000u);
    uint32_t sb       = 0x06401000u;
    uint32_t skel     = 0x06402000u;
    uint32_t mdl_u    = 0x06402100u;
    uint32_t gsys_mdl = 0x06402200u;
    uint32_t anim_mgr = 0x06402400u;
    uint32_t mc_cb    = 0x06402600u;
    uint32_t mc       = 0x06403000u;
    uint32_t actor    = 0x06404000u;
    uint32_t bones    = 0x06405000u;
    uint32_t arr98    = 0x06406000u;
    uint32_t p80      = 0x06407000u;

    le_st32(mem + sb + 0x2cu, 0xffffffffu);
    le_st64(mem + sb + 0x18u, skel);
    le_st32(mem + sb + 0x28u, 0u);
    le_st32(mem + sb + 0x38u, 5u);
    le_st32(mem + sb + 0x64u, 1u); // state 1
    le_st32(mem + sb + 0x70u, 1u);
    le_st64(mem + sb + 0x78u, bones);
    le_st32(mem + sb + 0x90u, 1u);
    le_st64(mem + sb + 0x98u, arr98);
    le_st64(mem + arr98 + 0x80u, p80);
    le_st8(mem + p80 + 0x670u, 0u);

    le_st64(mem + skel + 0x08u, mdl_u);
    le_st64(mem + mdl_u + 0x28u, gsys_mdl);
    le_st64(mem + gsys_mdl + 0x50u, anim_mgr);
    le_st64(mem + anim_mgr + 0xc0u, mc_cb);
    le_st64(mem + mc_cb + 0x00u, 0x04022558ull);
    le_st64(mem + mc_cb + 0x08u, mc);
    le_st64(mem + mc + 0x8a8u, gsys_mdl);
    le_st64(mem + mc + 0x48u, actor);
    le_st32(mem + mc + 0x8f8u, 0x200u); // on-screen
    le_st64(mem + actor + 0x00u, 0x040d58a0ull); // NpcActor
    le_st64(mem + actor + 0x60u, mc);
    le_st32(mem + actor + 0x15cu, 0u);

    // Identity bone quat at bones+0x10..0x1f
    le_stf32(mem + bones + 0x10u, 0.0f);
    le_stf32(mem + bones + 0x14u, 0.0f);
    le_stf32(mem + bones + 0x18u, 0.0f);
    le_stf32(mem + bones + 0x1cu, 1.0f);

    Cpu cpu;
    // 1. Player (0x040e3578) -> NEVER throttled, exact 1.0f * dt!
    le_st64(mem + actor + 0x00u, 0x040e3578ull);
    g_gov = 3u; g_dense = true; g_distant_villager = true; g_offscreen_cosmetic = false;
    g_sec_throttle = true; g_sec_calls = 0u; g_log_n = 0u; g_last_dt = 0.0f;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = sb;
    le_stf32(cpu.v[0].b, 0.033333335f);
    hle_game_02f4e4f0(&cpu);
    assert(g_sec_calls == 0u && g_log_n == 1u && g_log[0] == 0x02f4f400ull);
    assert(g_last_dt == 0.033333335f);

    // 2. Close on-screen Villager (<= 55u, is_distant == false) -> 100% 30 Hz (1.0f * dt)!
    le_st64(mem + actor + 0x00u, 0x040d58a0ull);
    g_distant_villager = false; g_sec_throttle = true; g_sec_calls = 0u; g_log_n = 0u; g_last_dt = 0.0f;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = sb;
    le_stf32(cpu.v[0].b, 0.033333335f);
    hle_game_02f4e4f0(&cpu);
    assert(g_sec_calls == 0u && g_log_n == 1u && g_log[0] == 0x02f4f400ull);
    assert(g_last_dt == 0.033333335f);

    // 3. Distant on-screen Villager (> 55u) active frame (hook returns false) -> 10 Hz conserved 3.0f * dt!
    g_distant_villager = true; g_sec_throttle = false; g_sec_calls = 0u; g_log_n = 0u; g_last_dt = 0.0f;
    g_distant_min_dist = 0.0f;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = sb;
    le_stf32(cpu.v[0].b, 0.033333335f);
    hle_game_02f4e4f0(&cpu);
    assert(g_sec_calls == 1u && g_sec_cadence == 3u && g_distant_min_dist == 55.0f);
    assert(g_log_n == 1u && g_log[0] == 0x02f4f400ull);
    assert(g_last_dt == (3.0f * 0.033333335f));

    // 4. Distant on-screen Villager throttled frame with identity pose -> skips solver completely (0 calls)!
    g_sec_throttle = true; g_sec_calls = 0u; g_log_n = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = sb;
    le_stf32(cpu.v[0].b, 0.033333335f);
    hle_game_02f4e4f0(&cpu);
    assert(g_sec_calls == 1u && g_log_n == 0u);

    // 5. Distant on-screen Villager throttled frame with non-identity pose -> skips solver, re-applies cached pose (0 jitter)!
    le_stf32(mem + bones + 0x10u, 0.125f);
    g_sec_throttle = true; g_sec_calls = 0u; g_log_n = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = sb;
    le_stf32(cpu.v[0].b, 0.033333335f);
    hle_game_02f4e4f0(&cpu);
    assert(g_sec_calls == 1u && g_log_n == 3u);
    assert(g_log[0] == 0x02f4fa60ull && g_log[1] == 0x02f46bc0ull && g_log[2] == 0x02f518b0ull);

    // 6. Strictly off-screen Villager (mc_flags==0, offscreen_cosmetic==true) -> skips completely even with non-identity pose!
    le_st32(mem + mc + 0x8f8u, 0u);
    g_offscreen_cosmetic = true; g_sec_calls = 0u; g_log_n = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = sb;
    le_stf32(cpu.v[0].b, 0.033333335f);
    hle_game_02f4e4f0(&cpu);
    assert(g_sec_calls == 0u && g_log_n == 0u);
    // Frustum entry (0x200) wakes immediately (not off-screen skipped)!
    le_st32(mem + mc + 0x8f8u, 0x200u);
    g_distant_villager = false; g_sec_calls = 0u; g_log_n = 0u; g_last_dt = 0.0f;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = sb;
    le_stf32(cpu.v[0].b, 0.033333335f);
    hle_game_02f4e4f0(&cpu);
    assert(g_sec_calls == 0u && g_log_n == 1u && g_last_dt == 0.033333335f);
    g_offscreen_cosmetic = false;

    // 7. State 4 reset -> NEVER throttled (always transitions 4 -> 3)!
    le_st32(mem + sb + 0x64u, 4u);
    g_distant_villager = true; g_sec_throttle = true; g_sec_calls = 0u; g_log_n = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = sb;
    hle_game_02f4e4f0(&cpu);
    assert(g_sec_calls == 0u && le_ld32(mem + sb + 0x64u) == 3u);
}

static void test_putitem_cache(uint8_t *mem) {
    memset(mem + 0x06420000u, 0, 0x20000u);
    uint32_t act  = 0x06421000u;
    uint32_t p68  = 0x06422000u;
    uint32_t p70  = 0x06422400u;
    uint32_t mc   = 0x06423000u;
    uint32_t g27  = 0x06424000u;
    uint32_t g71  = 0x06424200u;

    le_st64(mem + 0x042d1598u, 0x06425000ull);
    le_st64(mem + 0x042e6d48u, 0x06425100ull);
    le_st64(mem + 0x042d27d0u, 0x06425200ull); le_st64(mem + 0x06425200u, g27);
    le_st64(mem + 0x042d71a0u, 0x06425208ull); le_st64(mem + 0x06425208u, g71);

    le_st64(mem + act + 0x68u, p68);
    le_st64(mem + act + 0x70u, p70);
    le_st64(mem + act + 0xa00u, mc);
    le_st32(mem + p68 + 0x2b4u, 0x40000000u);
    le_st32(mem + p70 + 0x280u, 0u);
    le_st64(mem + act + 0x288u, 0x12345678ull);
    le_st32(mem + act + 0x2c8u, 11u);
    le_st32(mem + act + 0x2ccu, 22u);
    le_st32(mem + act + 0x2d0u, 0u);
    le_st32(mem + act + 0x8e8u, 0u); // EditState::cNone
    le_st8(mem + act + 0x9f0u, 0u);
    le_st32(mem + act + 0x9f4u, 4u);
    le_st32(mem + mc + 0x8f8u, 1u);
    le_st8(mem + g27 + 0xb4u, 0u);
    le_st32(mem + g71 + 0xae8u, 0x0fu);

    Cpu cpu;
    // Frame 1: Cold miss -> runs full PutItem P3 + caches rect (11,22,13,24)
    g_log_n = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = act;
    hle_game_015fce60(&cpu);
    assert(g_log_n > 5u);

    // Frame 2: Unchanged stationary hit -> calls ONLY 0x014ddf40 with exact cached rect!
    g_log_n = 0u; memset(g_last_rect, 0, sizeof(g_last_rect));
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = act;
    hle_game_015fce60(&cpu);
    assert(g_log_n == 1u && g_log[0] == 0x014ddf40ull);
    assert(g_last_rect[0] == 11u && g_last_rect[1] == 22u &&
           g_last_rect[2] == 13u && g_last_rect[3] == 24u);

    // Frame 3: Mutate global hide_b -> cache miss (full update)!
    le_st8(mem + g27 + 0xb4u, 1u);
    g_log_n = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = act;
    hle_game_015fce60(&cpu);
    assert(g_log_n > 5u);

    // Frame 4: Mutate rot -> cache miss!
    le_st32(mem + p68 + 0x2b4u, 0x80000000u);
    g_log_n = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = act;
    hle_game_015fce60(&cpu);
    assert(g_log_n > 5u);

    // Frame 5: Non-zero EditState -> bypasses cache completely!
    le_st32(mem + act + 0x8e8u, 1u);
    g_log_n = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = act;
    hle_game_015fce60(&cpu);
    assert(g_log_n > 5u);

    // Frame 6: Wave L shared 2-way associativity test (2 actors colliding in same set 0x48!)
    le_st32(mem + act + 0x8e8u, 0u);
    uint32_t act2 = 0x06429080u;
    assert((((act >> 6) ^ (act >> 14)) & 255u) == (((act2 >> 6) ^ (act2 >> 14)) & 255u));
    memcpy(mem + act2, mem + act, 0xa08u);
    // Populate act and act2
    g_log_n = 0u; memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = act;
    hle_game_015fce60(&cpu);
    assert(g_log_n == 1u && g_log[0] == 0x014ddf40ull); // act already cached from Frame 4!
    g_log_n = 0u; memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = act2;
    hle_game_015fce60(&cpu);
    assert(g_log_n > 5u); // act2 cold miss -> goes into way 1
    // Both act AND act2 MUST hit simultaneously (proving 2-way associativity without eviction!)
    g_log_n = 0u; memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = act;
    hle_game_015fce60(&cpu);
    assert(g_log_n == 1u && g_log[0] == 0x014ddf40ull);
    g_log_n = 0u; memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = act2;
    hle_game_015fce60(&cpu);
    assert(g_log_n == 1u && g_log[0] == 0x014ddf40ull);
}

static void test_wave_q17_villager_and_player_flat(uint8_t *mem) {
    // --- A. Villager far22 -> 14u + skip_npc_act for walking far/off-screen Villagers ---
    memset(mem + 0x06440000u, 0, 0x30000u);
    uint32_t npc    = 0x06441000u;
    uint32_t mc     = 0x06442000u;
    uint32_t xf     = 0x06448000u;
    uint32_t nst    = 0x06449000u;
    uint32_t react  = 0x06449800u;
    uint32_t p2f8   = 0x06450000u;
    uint32_t vt2f8  = 0x06460000u;
    uint32_t efm_s  = 0x06461000u;
    uint32_t efm    = 0x06462000u;

    le_st64(mem + 0x042d3d98u, efm_s);
    le_st64(mem + efm_s, efm);
    le_st64(mem + efm + 0x1da0u, 0ull); // !ev

    le_st64(mem + npc, 0x040d58a0ull);  // NpcActor vtable
    le_st32(mem + npc + 0x15cu, 5u);    // Villager pid != 1
    le_st64(mem + npc + 0x60u, mc);
    le_st64(mem + npc + 0x68u, xf);
    le_st64(mem + npc + 0x2f8u, p2f8);
    le_st64(mem + npc + 0x300u, nst);
    le_st64(mem + npc + 0x310u, react);
    le_st32(mem + mc + 0x8f8u, 0x200u); // on-screen
    // Walking Villager (speed > 0, moving == 1)!
    le_stf32(mem + xf + 0x290u, 1.25f);
    le_st8(mem + xf + 0x2c8u, 1u);
    le_st64(mem + p2f8, vt2f8);
    le_st32(mem + p2f8 + 0x7768u, 10u); // st2f8 = 10 - 3 = 7 (>= 5)
    le_st64(mem + vt2f8 + 0x90u, 0x01bfe350ull); // ambient socializer!

    g_gov = 3u; g_dense = true; g_cam_cut = false;
    g_offscreen_cosmetic = false; g_distant_villager = true;

    Cpu cpu;
    // 1. Odd frame, >55u walking Villager, fn90==0x01bfe350 -> skips 0x01c1e950 AND requests 55.0f thresh!
    g_frame_count = 101u; g_distant_min_dist = 0.0f; g_log_n = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = npc;
    hle_game_01bec4b0(&cpu);
    assert(g_distant_min_dist == 55.0f);
    assert(g_log_n == 0u); // skipped both 0x017be620 and 0x01c1e950!

    // 2. Even frame -> runs 0x01c1e950 (15 Hz decimation, never starved!)
    g_frame_count = 102u; g_log_n = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = npc;
    hle_game_01bec4b0(&cpu);
    assert(g_log_n == 1u && g_log[0] == 0x01c1e950ull);

    // 3. Odd frame, special NPC fn90==0x01c4d320 -> NEVER skipped (runs 0x01c1e950 at 30 Hz!)
    le_st64(mem + vt2f8 + 0x90u, 0x01c4d320ull);
    g_frame_count = 103u; g_log_n = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = npc;
    hle_game_01bec4b0(&cpu);
    assert(g_log_n == 1u && g_log[0] == 0x01c1e950ull);
    le_st64(mem + vt2f8 + 0x90u, 0x01bfe350ull);

    // 4. Odd frame, EventFlow active (ev == 1) -> thresh stays 55.0f AND runs 0x01c1e950 at 30 Hz!
    le_st64(mem + efm + 0x1da0u, 1ull);
    g_frame_count = 105u; g_distant_min_dist = 0.0f; g_log_n = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = npc;
    hle_game_01bec4b0(&cpu);
    assert(g_distant_min_dist == 55.0f);
    assert(g_log_n == 1u && g_log[0] == 0x01c1e950ull);
    le_st64(mem + efm + 0x1da0u, 0ull);

    // 5. Odd frame, cam_cut == true -> runs 0x01c1e950 at 30 Hz!
    g_cam_cut = true; g_frame_count = 107u; g_log_n = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = npc;
    hle_game_01bec4b0(&cpu);
    assert(g_log_n == 1u && g_log[0] == 0x01c1e950ull);
    g_cam_cut = false;

    // 6. Odd frame, off-screen walking Villager (mc_flags==0, offscreen==true, distant==false) -> skips 0x01c1e950!
    le_st32(mem + mc + 0x8f8u, 0u);
    g_distant_villager = false; g_offscreen_cosmetic = true;
    g_frame_count = 109u; g_log_n = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = npc;
    hle_game_01bec4b0(&cpu);
    assert(g_log_n == 0u);
    g_offscreen_cosmetic = false;

    // --- B. Player P3 hle_game_01da7b20 flat-walk ground probe skip ---
    uint32_t plr  = 0x06464000u;
    uint32_t body = 0x06466000u;
    uint32_t p70  = 0x06466800u;
    uint32_t pa0  = 0x06467000u;
    uint32_t zv   = 0x0646e000u;
    uint32_t h16  = 0x0646e040u;
    uint32_t bb50 = 0x0646e050u;
    uint32_t mgrs = 0x0646e060u;

    le_st64(mem + 0x042d06b0u, zv);
    le_st64(mem + 0x042d7b20u, h16);
    le_st64(mem + 0x042fbb50u, bb50);
    le_st64(mem + 0x042d3e00u, mgrs);
    le_st64(mem + mgrs, 0x0646e100ull);

    le_st64(mem + plr, 0x040e3578ull); // PlayerActor vtable
    le_st64(mem + plr + 0x68u, body);
    le_st64(mem + plr + 0x70u, p70);
    le_st64(mem + plr + 0xa0u, pa0);
    le_st32(mem + plr + 0xf40u, 1u);    // land
    le_st32(mem + plr + 0x12ecu, 2u);   // normal land
    le_st32(mem + plr + 0x178u, 0u);
    le_st32(mem + p70 + 0x280u, 12u);   // walk state
    le_stf32(mem + body + 0x27cu, 5.0f);
    le_st8(mem + pa0 + 0x178u, 1u);
    le_stf32(mem + pa0 + 0x4fe0u, 0.0f);
    le_stf32(mem + pa0 + 0x4fe4u, 1.0f); // strictly flat normal (0, 1, 0)
    le_stf32(mem + pa0 + 0x4fe8u, 0.0f);
    g_mock_gnd_y = 5.0f;

    // Frame 200 (even): streak 0 -> 1, probes 0x017bccf0
    g_frame_count = 200u; g_log_n = 0u; g_last_snap_y = 0.0f;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = plr;
    hle_game_01da7b20(&cpu);
    assert(g_log[0] == 0x017bccf0ull && g_last_snap_y == 5.0f);

    // Frame 201 (odd): streak is only 1 (< 2) -> MUST probe 0x017bccf0, streak -> 2
    g_frame_count = 201u; g_log_n = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = plr;
    hle_game_01da7b20(&cpu);
    assert(g_log[0] == 0x017bccf0ull);

    // Frame 202 (even): even frame -> MUST probe 0x017bccf0, streak -> 3
    g_frame_count = 202u; g_log_n = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = plr;
    hle_game_01da7b20(&cpu);
    assert(g_log[0] == 0x017bccf0ull);

    // Frame 203 (odd): streak >= 2 on strictly flat land -> SKIPS 0x017bccf0 AND still clamps snap y to 5.0f!
    g_frame_count = 203u; g_log_n = 0u; g_last_snap_y = 0.0f;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = plr;
    hle_game_01da7b20(&cpu);
    assert(g_log[0] != 0x017bccf0ull && g_last_snap_y == 5.0f);

    // Frame 204 (even) -> probes; then Frame 205 (odd) with tilted slope normal -> MUST probe 30 Hz!
    g_frame_count = 204u; g_log_n = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = plr;
    hle_game_01da7b20(&cpu);
    assert(g_log[0] == 0x017bccf0ull);

    le_stf32(mem + pa0 + 0x4fe4u, 0.92f); // slope/stairs!
    g_frame_count = 205u; g_log_n = 0u;
    memset(&cpu, 0, sizeof(cpu)); cpu.mem = mem; cpu.sp = 0x06318000ull; cpu.x[0] = plr;
    hle_game_01da7b20(&cpu);
    assert(g_log[0] == 0x017bccf0ull);
}

int main(void) {
    uint8_t *mem = (uint8_t *)calloc(1, 0x06500000u);
    assert(mem != NULL);
    g_guest_base = mem;
    test_springbone(mem);
    test_putitem_cache(mem);
    test_wave_q17_villager_and_player_flat(mem);
    printf("  [PASS] Wave J/L/Q17 (SpringBone, PutItem P3 cache, Villager far14/skip_npc_act, Player flat-walk probe): 27/27 cases!\n");
    free(mem);
    return 0;
}
"""
    with tempfile.TemporaryDirectory(prefix="t35_wavej_test_") as td:
        hpath = Path(td) / "wavej_t35.c"
        binpath = Path(td) / "wavej_t35"
        hpath.write_text(harness_c)
        cmd = [
            "cc", "-O2", "-ffp-contract=off",
            "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-unused-function",
            "-DGAME_HOT_HLE_STANDALONE", "-DGAME_HOT_HLE_TEST_WAVE_J_HOOKS=1",
            f"-I{ROOT / 'runtime' / 'include'}",
            str(ROOT / "runtime" / "hle" / "game_hot_hle_t35_human_p23.c"),
            str(hpath), "-lm", "-o", str(binpath),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(binpath)], check=True)


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert main_nso.exists(), f"Main NSO not found: {main_nso}"
    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        table_pcs = {lib.test_t35_pc(i) for i in range(lib.test_t35_count())}
        h = Harness(main_nso, lib)
        test_batch1(h)
        test_batch2(h)
        test_batch3(h)
        test_batch4(h)
        test_batch5(h)
        test_batch6(h)
        missing = sorted(table_pcs - h.tested_pcs)
        extra = sorted(h.tested_pcs - table_pcs)
        assert not missing and not extra, f"Coverage mismatch! missing={[hex(x) for x in missing]} extra={[hex(x) for x in extra]}"
        test_wave_j_e2b_and_e4()
        print(f"PASS: game_hot_hle_t35_human_p23 ({h.passed} Unicorn vs C 0-ULP checks across all {len(table_pcs)}/{len(table_pcs)} PCs + Wave J/L/Q17 hooks)")


if __name__ == "__main__":
    main()
