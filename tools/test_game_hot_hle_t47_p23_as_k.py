#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t47_p23_as_k.c (all 50 registered PCs across Groups 1-6).

Verifies for EVERY registered PC:
  - 0-ULP exact return registers (x0 / w0 / s0)
  - 0-ULP exact guest memory writes across all mutated structs & buffers
  - Exact callee invocation order, target PC, and arguments
  - Strict callee-saved guest register preservation (x19..x30, q8..q15, sp)
  - 100% table coverage assertion (tested_pcs == g_t47_p23_as_k_table PCs)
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

extern const GameHotHleEntry *game_hot_hle_t47_p23_as_k_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t47_count(void) {
    uint32_t n = 0;
    game_hot_hle_t47_p23_as_k_entries(&n);
    return n;
}

uint32_t test_t47_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t47_p23_as_k_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t47_p23_as_k_entries(&n);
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
    harness_c = tmp_dir / "harness_t47.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt47_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t47_p23_as_k.c"),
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
    lib.test_t47_count.restype = ctypes.c_uint32
    lib.test_t47_pc.argtypes = [ctypes.c_uint32]
    lib.test_t47_pc.restype = ctypes.c_uint32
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
UC_QREGS = [UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2, UC_ARM64_REG_Q3]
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
    def __init__(self, get_x, set_x, get_s, set_s, get_s_bits, set_s_bits, get_sp, rd, wr, log):
        self.get_x = get_x
        self.set_x = set_x
        self.get_s = get_s
        self.set_s = set_s
        self.get_s_bits = get_s_bits
        self.set_s_bits = set_s_bits
        self.get_sp = get_sp
        self.rd = rd
        self.wr = wr
        self.log = log


def _plt_memset(ctx: StubCtx, _addr: int):
    dst, val, n = ctx.get_x(0), ctx.get_x(1) & 0xFF, ctx.get_x(2)
    ctx.log.append(("memset", dst, val, n))
    if n > 0:
        ctx.wr(dst, bytes([val]) * n)
    ctx.set_x(0, dst)


def _plt_guard_acq(ctx: StubCtx, addr: int):
    va = ctx.get_x(0)
    b = ctx.rd(va, 1)[0]
    ctx.log.append(("acq", va, b))
    ctx.set_x(0, 0 if (b & 1) else 1)


def _plt_guard_rel(ctx: StubCtx, addr: int):
    va = ctx.get_x(0)
    ctx.log.append(("rel", va))
    ctx.wr(va, u8(1))


DEFAULT_LIBC_STUBS = {
    0x0320E440: _plt_memset,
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
        self.table_pcs: set[int] = {
            self.lib.test_t47_pc(i) for i in range(self.lib.test_t47_count())
        }

    def run_both(
        self,
        pc: int,
        x_in: dict[int, int] = None,
        s_in: dict[int, float] = None,
        s_bits_in: dict[int, int] = None,
        mem_init: dict[int, bytes] = None,
        check_ranges: list[tuple[int, int]] = None,
        stubs: dict[int, callable] = None,
        check_x0: bool = False,
        check_x0_w: bool = False,
        check_s0: bool = False,
        allow_recurse: bool = False,
        label: str = "",
    ):
        x_in = x_in or {}
        s_in = s_in or {}
        s_bits_in = dict(s_bits_in or {})
        for r, fval in s_in.items():
            s_bits_in[r] = f32_bits(fval)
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

        max_heap = HEAP_BASE + 0x50000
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
        def uc_get_s_bits(r): return self.mu.reg_read(UC_QREGS[r]) & 0xFFFFFFFF
        def uc_set_s_bits(r, u): self.mu.reg_write(UC_QREGS[r], u & 0xFFFFFFFF)
        def uc_get_s(r): return bits_f32(uc_get_s_bits(r))
        def uc_set_s(r, val): uc_set_s_bits(r, f32_bits(val))
        def uc_get_sp(): return self.mu.reg_read(UC_ARM64_REG_SP)
        def uc_rd(a, sz): return bytes(self.mu.mem_read(a, sz))
        def uc_wr(a, b): self.mu.mem_write(a, b)

        uc_ctx = StubCtx(uc_get_x, uc_set_x, uc_get_s, uc_set_s,
                         uc_get_s_bits, uc_set_s_bits, uc_get_sp, uc_rd, uc_wr, uc_log)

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
        for r in range(4):
            self.mu.reg_write(UC_QREGS[r], s_bits_in.get(r, 0) & 0xFFFFFFFF)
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
        uc_s0 = self.mu.reg_read(UC_QREGS[0]) & 0xFFFFFFFF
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
        for r in range(4):
            struct.pack_into("<I", cpu.v[r].b, 0, s_bits_in.get(r, 0) & 0xFFFFFFFF)
        for idx_r, val in zip(list(range(19, 31)), callee_x_sentinels):
            cpu.x[idx_r] = val
        for idx_v, val in zip(range(8, 16), callee_v_sentinels):
            raw16 = val.to_bytes(16, "little")
            for k in range(16):
                cpu.v[idx_v].b[k] = raw16[k]

        def _c_cb(c_ptr, addr):
            cc = c_ptr.contents
            def c_get_x(r): return cc.x[r]
            def c_set_x(r, v): cc.x[r] = v & 0xFFFFFFFFFFFFFFFF
            def c_get_s_bits(r): return struct.unpack_from("<I", bytes(cc.v[r].b), 0)[0]
            def c_set_s_bits(r, u):
                b = struct.pack("<I", u & 0xFFFFFFFF) + b"\x00" * 12
                for k in range(16):
                    cc.v[r].b[k] = b[k]
            def c_get_s(r): return bits_f32(c_get_s_bits(r))
            def c_set_s(r, val): c_set_s_bits(r, f32_bits(val))
            def c_get_sp(): return cc.sp
            def c_rd(a, sz): return ctypes.string_at(base_ptr + a, sz)
            def c_wr(a, b): ctypes.memmove(base_ptr + a, b, len(b))

            c_ctx = StubCtx(c_get_x, c_set_x, c_get_s, c_set_s,
                            c_get_s_bits, c_set_s_bits, c_get_sp, c_rd, c_wr, c_log)
            if addr in all_uc_stubs:
                all_uc_stubs[addr](c_ctx, addr)
            elif allow_recurse and addr in self.table_pcs:
                self.lib.test_invoke(addr, c_ptr)
            else:
                raise AssertionError(f"[{label}] Unexpected C guest_call to unstubbed 0x{addr:08x}")

        self._cb_ref = GUEST_CALL_CB(_c_cb)
        self.lib.test_set_guest_callback(self._cb_ref)

        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"PC 0x{pc:08x} not registered in t47 table!"

        c_x0 = cpu.x[0]
        c_s0 = struct.unpack_from("<I", bytes(cpu.v[0].b), 0)[0]
        c_sp = cpu.sp
        c_mem = {a: ctypes.string_at(base_ptr + a, sz) for a, sz in check_ranges}

        for addr, orig in reversed(main_patches):
            ctypes.memmove(base_ptr + addr, orig, len(orig))

        # ---- 3. Assertions ----
        assert uc_sp == sp_init, f"[{label}] Unicorn SP corrupted: 0x{uc_sp:x} != 0x{sp_init:x}"
        assert c_sp == sp_init, f"[{label}] C HLE SP corrupted: 0x{c_sp:x} != 0x{sp_init:x}"
        for idx_r, val in zip(list(range(19, 31)), callee_x_sentinels):
            assert cpu.x[idx_r] == val, f"[{label}] C clobbered x{idx_r}: 0x{cpu.x[idx_r]:x} != 0x{val:x}"
        for idx_v, val in zip(range(8, 16), callee_v_sentinels):
            got = int.from_bytes(bytes(cpu.v[idx_v].b), "little")
            assert got == val, f"[{label}] C clobbered q{idx_v}: 0x{got:x} != 0x{val:x}"

        assert uc_log == c_log, (
            f"[{label}] PC=0x{pc:08x} call log mismatch!\n  UC: {uc_log}\n  C : {c_log}"
        )
        if check_x0:
            assert uc_x0 == c_x0, f"[{label}] PC=0x{pc:08x} x0 mismatch: UC=0x{uc_x0:016x} C=0x{c_x0:016x}"
        if check_x0_w:
            assert (uc_x0 & 0xFFFFFFFF) == (c_x0 & 0xFFFFFFFF), (
                f"[{label}] PC=0x{pc:08x} w0 mismatch: UC=0x{uc_x0 & 0xFFFFFFFF:08x} C=0x{c_x0 & 0xFFFFFFFF:08x}"
            )
        if check_s0:
            assert uc_s0 == c_s0, (
                f"[{label}] PC=0x{pc:08x} s0 mismatch: UC=0x{uc_s0:08x} ({bits_f32(uc_s0)}) "
                f"C=0x{c_s0:08x} ({bits_f32(c_s0)})"
            )
        for a, sz in check_ranges:
            if uc_mem[a] != c_mem[a]:
                raise AssertionError(
                    f"[{label}] PC=0x{pc:08x} mem[0x{a:08x}+0x{sz:x}] mismatch!\n"
                    f"  UC: {uc_mem[a].hex()}\n  C : {c_mem[a].hex()}"
                )

        self.passed += 1
        self.tested_pcs.add(pc)


# ============================================================================
# Group 1 — AS Driver Pack (7 PCs)
# ============================================================================

def test_group1_as_pack(h: Harness):
    obj = HEAP_BASE + 0x1000
    nan_b = 0x7FC00001
    snan_b = 0x7F800001

    # 1.1: 0x02f2a620 (ASClip::isFinished)
    cases_a620 = [
        (0, -1.0, 10.0, 2.0, 8.0),
        (0, -1.0, 10.0, 2.0, 1.999),
        (0, -1.0, 10.0, 2.0, 2.0),
        (0, 5.0,  10.0, 2.0, 3.0),
        (0, 5.0,  10.0, 2.0, 1.999),
        (2, 5.0,  10.0, 2.0, 9.0),     # bit 1 set -> 0
        (3, 5.0,  10.0, 0.0, 5.0),
        (0, 5.0,  10.0, -3.0, 5.0),    # s1 <= 0 -> s2=0
        (0, 5.0,  10.0, 8.0, 5.0),     # s0 - s1 < 0 -> fmax(..., 0.0) = 0
        (0, -0.0, 10.0, 2.0, 2.0),     # -0.0 not < 0.0
        (0, float("nan"), 10.0, 2.0, 5.0),
        (0, 5.0, 10.0, float("nan"), 5.0),
        (0, 5.0, 10.0, 2.0, float("nan")),
    ]
    for ci, (fl, v28, v14, v18, v24) in enumerate(cases_a620):
        mem = {
            obj: u32(fl),
            obj + 0x14: f32(v14),
            obj + 0x18: f32(v18),
            obj + 0x24: f32(v24),
            obj + 0x28: f32(v28),
        }
        h.run_both(0x02f2a620, x_in={0: obj}, mem_init=mem, check_x0_w=True, label=f"02f2a620_{ci}")

    # 1.2: 0x02f2a850 (ASClip::calcFrameFromRatio)
    for ci, (w1, v14, v20, v28, ratio) in enumerate([
        (0, 30.0, 5.0, 20.0, 0.25),
        (1, 30.0, 5.0, 20.0, 0.25),
        (1, 30.0, 5.0, -1.0, 0.5),
        (1, 30.0, 5.0, 0.0,  0.75),
        (1, 30.0, 5.0, -0.0, 0.33333334),
        (2, 30.0, 5.0, 20.0, 0.1),
        (3, 30.0, 5.0, float("nan"), 0.4),
        (1, 30.0, 5.0, 20.0, float("nan")),
        (0, 12.5, -3.25, 0.0, -0.5),
        (1, 100.0, 10.0, 50.0, 1.0),
    ]):
        mem = {obj + 0x14: f32(v14), obj + 0x20: f32(v20), obj + 0x28: f32(v28)}
        h.run_both(0x02f2a850, x_in={0: obj, 1: w1}, s_in={0: ratio}, mem_init=mem,
                   check_s0=True, label=f"02f2a850_{ci}")

    # 1.3: 0x02f2a8a0 (ASClip::setFrame)
    for ci, (fl, v14, v28, s0) in enumerate([
        (0, 10.0, -1.0, 4.0),       # s0 < s2, s0 < s1
        (0, 10.0, 3.0,  4.0),       # s0 < s2, s1 <= s0 -> clamp 0x24
        (0, 10.0, -1.0, 12.0),      # s2 <= s0, fl&2==0, s1<=s0 -> clamp 4 & 0x24
        (2, 10.0, -1.0, 12.0),      # loop, s0 < 2*s2 -> s0 - s2
        (2, 10.0, -1.0, 35.5),      # loop, s0 >= 2*s2 -> modulo
        (2, 0.0,  -1.0, 5.0),       # s2 <= 0 -> 0.0
        (2, -2.0, -1.0, 5.0),       # s2 < 0 -> 0.0
        (0, 10.0, 25.0, 12.0),      # s1 > s0, fl&2==0 -> wrap path!
        (0, 10.0, -1.0, float("nan")),
        (2, 10.0, 5.0,  float("nan")),
        (0, float("nan"), -1.0, 3.0),
        (2, 10.0, -1.0, 20.0),      # exact 2*s2 boundary
    ]):
        mem = {obj: u32(fl), obj + 0x14: f32(v14), obj + 0x28: f32(v28)}
        h.run_both(0x02f2a8a0, x_in={0: obj}, s_in={0: s0}, mem_init=mem,
                   check_ranges=[(obj, 0x30)], label=f"02f2a8a0_{ci}")

    # 1.4: 0x02f2a780 (constTrue)
    for ci in range(4):
        h.run_both(0x02f2a780, x_in={0: obj + ci * 0x10}, check_x0_w=True, label=f"02f2a780_{ci}")

    # 1.5: 0x02f2a500 (ASClip::advanceFrame)
    for ci, (fl, cur4, spd, lo10, len14, lim24, lim28, end2c, dt) in enumerate([
        (0x18, 2.0, 1.0, 0.0, 10.0, 2.0, -1.0, 9.0, 1.0),   # bit 3 set -> clear bits 3,4 & ret
        (0x10, 2.0, 1.5, 0.0, 10.0, 2.0, -1.0, 9.0, 2.0),   # normal advance < s2
        (0x00, 9.0, 1.0, 0.0, 10.0, 9.0, -1.0, 9.0, 2.0),   # s3 >= s2, non-loop clamp
        (0x02, 9.0, 1.0, 0.0, 10.0, 9.0, -1.0, 9.0, 2.0),   # loop wrap s3 < 2*s2
        (0x02, 9.0, 5.0, 0.0, 10.0, 9.0, -1.0, 9.0, 5.0),   # loop wrap s3 >= 2*s2
        (0x02, 9.0, 1.0, 0.0, 0.0,  9.0, -1.0, 9.0, 2.0),   # loop s2 <= 0 -> 0
        (0x06, 1.0, -2.0, 2.0, 10.0, 1.0, -1.0, 9.0, 1.0),  # reverse wrap (w8&6)==6, s3 < s4_10
        (0x02, 1.0, -2.0, 2.0, 10.0, 1.0, -1.0, 9.0, 1.0),  # (w8&6)!=6, no reverse wrap
        (0x00, 2.0, 1.0, 0.0, 10.0, 3.0, 5.0,  7.5, 1.0),   # s0_28 >= 0, s1_new < s0_28
        (0x00, 2.0, 1.0, 0.0, 10.0, 4.5, 5.0,  7.5, 1.0),   # s0_28 >= 0, s1_new >= s0_28 -> snap
        (0x00, 9.0, 1.0, 0.0, 10.0, 2.0, 20.0, 7.5, 2.0),   # s3 >= s2, s3 < s4, non-loop -> wrap!
        (0x00, 2.0, 1.0, 0.0, 10.0, 2.0, float("nan"), 7.5, 1.0),
        (0x02, 2.0, 1.0, 0.0, 10.0, 2.0, -1.0, 7.5, float("nan")),
    ]):
        mem = {
            obj: u32(fl),
            obj + 0x04: f32(cur4),
            obj + 0x0c: f32(spd),
            obj + 0x10: f32(lo10),
            obj + 0x14: f32(len14),
            obj + 0x24: f32(lim24),
            obj + 0x28: f32(lim28),
            obj + 0x2c: f32(end2c),
        }
        h.run_both(0x02f2a500, x_in={0: obj}, s_in={0: dt}, mem_init=mem,
                   check_ranges=[(obj, 0x30)], label=f"02f2a500_{ci}")

    # 1.6: 0x02f353d0 (ASNode::updateClipTime)
    node = HEAP_BASE + 0x1000
    clip = HEAP_BASE + 0x1200
    ctx_o = HEAP_BASE + 0x1400
    ctx8 = HEAP_BASE + 0x1600
    ctx70 = HEAP_BASE + 0x1800
    state = HEAP_BASE + 0x1A00
    desc = HEAP_BASE + 0x1C00
    p10 = HEAP_BASE + 0x1E00
    tbl10 = HEAP_BASE + 0x2000
    tbl40 = HEAP_BASE + 0x2200
    cmd0 = HEAP_BASE + 0x2400
    cmd1 = HEAP_BASE + 0x2440

    for ci, (cnt, cmd1_type, ret_c4f0, st80, clip_fl, has70, s11, slot_eq, w5) in enumerate([
        (0, 0,   -1.0, -1.0, 0x02, False, 0,  False, 0),  # cnt=0, s8<0, w5=0 -> tail 02f2a500
        (0, 0,   -1.0, -1.0, 0x02, False, 0,  False, 1),  # cnt=0, s8<0, w5=1 -> early ret
        (0, 0,   -1.0, 0.5,  0x02, False, 0,  False, 0),  # cnt=0, s8>=0, use_state=1 -> 2x a850 + a8a0 + a780
        (2, 0xc, 0.75, -1.0, 0x22, True,  1,  False, 0),  # cmd match, ret>=0, bit5 clears bit1
        (2, 0xc, -0.5, 0.25, 0x22, True,  1,  True,  0),  # cmd match, ret<0 -> state s8, x12==x13
        (2, 0xc, 0.0,  -1.0, 0x22, True,  -1, False, 0),  # s11 < 0 -> no clear bit1
        (2, 0xc, 0.25, -1.0, 0x22, True,  5,  False, 0),  # s11 >= 4 -> slot 0
        (2, 0x5, 0.5,  -1.0, 0x22, True,  0,  False, 0),  # no cmd==0xc match
        (0, 0,   -1.0, float("nan"), 0x02, False, 0, False, 0),
        (2, 0xc, float("nan"), -1.0, 0x02, False, 0, False, 1),
    ]):
        mem = {
            node + 0x10: u64(p10),
            p10 + 0x08: u64(tbl10),
            p10 + 0x40: u64(tbl40),
            desc + 0x12: u8(cnt) + u8(1),
            desc + 0x18: u32(0) + u32(2),
            tbl10: i16(0) + i16(1),
            tbl40: u64(cmd0) + u64(cmd1),
            cmd0 + 0x08: u16(3),
            cmd1 + 0x08: u16(cmd1_type),
            clip: u32(clip_fl),
            clip + 0x04: f32(4.25),
            clip + 0x08: f32(0.0),
            ctx_o + 0x08: u64(ctx8),
            ctx_o + 0x10: f32(0.01666667),
            ctx8 + 0x70: u64(ctx70 if has70 else 0),
            ctx8 + 0xa0: f32(1.5),
            ctx70 + 0x00: u64(0x06450000),
            ctx70 + 0x08: u64(0x06450010),
            ctx70 + 0x5a: i16(s11),
            ctx70 + 0x90: u64(0x06450010 if slot_eq else 0x06459999),
            state + 0x80: f32(st80),
            state + 0x88: f32(0.6),
        }

        def _s_c4f0(ctx, pc, _r=ret_c4f0):
            ctx.log.append(("c4f0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))
            ctx.set_s(0, _r)

        def _s_a500(ctx, pc):
            ctx.log.append(("a500", ctx.get_x(0), ctx.get_s_bits(0)))

        def _s_a850(ctx, pc):
            ctx.log.append(("a850", ctx.get_x(0), ctx.get_x(1), ctx.get_s_bits(0)))
            ctx.set_s(0, ctx.get_s(0) * 10.0)

        def _s_a8a0(ctx, pc):
            ctx.log.append(("a8a0", ctx.get_x(0), ctx.get_s_bits(0)))

        def _s_a780(ctx, pc):
            ctx.log.append(("a780", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, 1)

        h.run_both(
            0x02f353d0,
            x_in={0: node, 1: clip, 2: ctx_o, 3: state, 4: desc, 5: w5},
            mem_init=mem,
            check_ranges=[(clip, 0x10)],
            stubs={
                0x02f3c4f0: _s_c4f0,
                0x02f2a500: _s_a500,
                0x02f2a850: _s_a850,
                0x02f2a8a0: _s_a8a0,
                0x02f2a780: _s_a780,
            },
            label=f"02f353d0_{ci}",
        )

    # 1.7: 0x02f3d0c0 (ASClipNode::calc)
    for ci, (b78, ret_fin, init_7a) in enumerate([
        (-1, 1, 0x10),
        (-128, 1, 0x00),
        (0, 0, 0x20),
        (3, 1, 0x20),
        (127, 3, 0x04),
        (5, 2, 0x00),
    ]):
        mem = {
            node + 0x18: u64(desc),
            ctx_o + 0x08: u64(ctx8),
            state + 0x78: struct.pack("<b", b78),
            state + 0x7a: u16(init_7a),
        }

        def _s_24480(ctx, pc):
            ctx.log.append(("24480", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF))
            ctx.set_x(0, clip)

        def _s_353d0(ctx, pc):
            ctx.log.append(("353d0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
                            ctx.get_x(3), ctx.get_x(4), ctx.get_x(5) & 0xFFFFFFFF))

        def _s_2a620(ctx, pc, _r=ret_fin):
            ctx.log.append(("2a620", ctx.get_x(0)))
            ctx.set_x(0, _r)

        h.run_both(
            0x02f3d0c0,
            x_in={0: node, 1: ctx_o, 2: state},
            mem_init=mem,
            check_ranges=[(state + 0x78, 4)],
            stubs={0x02f24480: _s_24480, 0x02f353d0: _s_353d0, 0x02f2a620: _s_2a620},
            label=f"02f3d0c0_{ci}",
        )
    print(f"  PASS Group 1 (AS Driver Pack, 7 PCs)")


# ============================================================================
# Group 2 — Core-2 Guest `aal` Audio Worker Pack (13 PCs)
# ============================================================================

def test_group2_aal_pack(h: Harness):
    # 2.1: 0x02b9c7d0
    for ci, v in enumerate([0, 1, 2, 0xFF]):
        h.run_both(0x02b9c7d0, mem_init={0x04a78050: u8(v)}, check_x0_w=True, label=f"02b9c7d0_{ci}")

    # 2.2: 0x02b90c00
    slot = HEAP_BASE + 0x1000
    sys_o = HEAP_BASE + 0x1100
    for ci, (has_sys, val) in enumerate([(False, 0), (True, 0x06401234), (True, 0)]):
        mem = {0x04300388: u64(slot), slot: u64(sys_o if has_sys else 0), sys_o + 0x10: u64(val)}
        h.run_both(0x02b90c00, mem_init=mem, check_x0=True, label=f"02b90c00_{ci}")

    # 2.3: 0x02ba1af0
    v_obj = HEAP_BASE + 0x1200
    for ci, (flag, v38) in enumerate([(0, 0x0640ABCD), (1, 0x0640ABCD), (2, 0), (3, 0)]):
        def _s_c7d0(ctx, pc, _f=flag):
            ctx.log.append(("c7d0",))
            ctx.set_x(0, _f)
        def _s_1480(ctx, pc):
            ctx.log.append(("1480", ctx.get_x(0)))
            ctx.set_x(0, 0x06409999)
        h.run_both(0x02ba1af0, x_in={0: v_obj}, mem_init={v_obj + 0x38: u64(v38)},
                   stubs={0x02b9c7d0: _s_c7d0, 0x02ba1480: _s_1480}, check_x0=True, label=f"02ba1af0_{ci}")

    # 2.4: 0x02b8c910
    sub = HEAP_BASE + 0x1300
    for ci, (ret_p, b11) in enumerate([(0, 0), (sub, 0x00), (sub, 0x20), (sub, 0xDF), (sub, 0xFF)]):
        def _s_af0(ctx, pc, _p=ret_p):
            ctx.log.append(("af0", ctx.get_x(0)))
            ctx.set_x(0, _p)
        h.run_both(0x02b8c910, x_in={0: v_obj}, mem_init={v_obj + 8: u64(0x06402000), sub + 0x11: u8(b11)},
                   stubs={0x02ba1af0: _s_af0}, check_x0_w=True, label=f"02b8c910_{ci}")

    # 2.5: 0x02ba1a70
    for ci, (flag, v10) in enumerate([(0, 0), (0, 1), (0, 5), (1, 0), (2, 3)]):
        def _s_c7d0(ctx, pc, _f=flag):
            ctx.log.append(("c7d0",))
            ctx.set_x(0, _f)
        def _s_1260(ctx, pc):
            ctx.log.append(("1260", ctx.get_x(0)))
            ctx.set_x(0, 1)
        h.run_both(0x02ba1a70, x_in={0: v_obj}, mem_init={v_obj + 0x10: u32(v10)},
                   stubs={0x02b9c7d0: _s_c7d0, 0x02ba1260: _s_1260}, check_x0_w=True, label=f"02ba1a70_{ci}")

    # 2.6 & 2.7: 0x02ba1a20, 0x02ba17b0
    for pc_t, t1, t0 in [(0x02ba1a20, 0x02ba1420, 0x02b8c350), (0x02ba17b0, 0x02ba1050, 0x02b8c040)]:
        for ci, (flag, val) in enumerate([(0, 0.75), (1, 1.25), (2, -0.0), (3, float("nan"))]):
            def _s_c7d0(ctx, pc, _f=flag):
                ctx.log.append(("c7d0",))
                ctx.set_x(0, _f)
            def _s_t1(ctx, pc):
                ctx.log.append(("t1", ctx.get_x(0), ctx.get_s_bits(0)))
            def _s_t0(ctx, pc):
                ctx.log.append(("t0", ctx.get_x(0), ctx.get_s_bits(0)))
            h.run_both(pc_t, x_in={0: v_obj}, s_in={0: val},
                       stubs={0x02b9c7d0: _s_c7d0, t1: _s_t1, t0: _s_t0}, label=f"{pc_t:08x}_{ci}")

    # 2.8: 0x02b89fe0
    inst = HEAP_BASE + 0x2000
    d8 = HEAP_BASE + 0x2400
    p110 = HEAP_BASE + 0x2500
    p108 = HEAP_BASE + 0x2600
    for ci, (has110, r3100, has108) in enumerate([
        (False, 0, False), (True, 0, False), (True, 1, True), (False, 0, True),
    ]):
        mem = {
            inst + 0xd8: u64(d8),
            inst + 0x110: u64(p110 if has110 else 0),
            inst + 0x108: u64(p108 if has108 else 0),
            p108 + 0x138: u64(0x06407777),
        }
        def _log_args(name, n, has_s0=False, ret=None):
            def _f(ctx, pc):
                entry = [name] + [ctx.get_x(k) for k in range(n)]
                if has_s0:
                    entry.append(ctx.get_s_bits(0))
                ctx.log.append(tuple(entry))
                if ret is not None:
                    ctx.set_x(0, ret)
            return _f
        h.run_both(
            0x02b89fe0, x_in={0: inst}, mem_init=mem,
            stubs={
                0x02b87da0: _log_args("7da0", 3),
                0x02b87b60: _log_args("7b60", 2),
                0x02b83100: _log_args("3100", 1, ret=r3100),
                0x02b87840: _log_args("7840", 1, has_s0=True),
                0x02b87a50: _log_args("7a50", 1),
                0x02b87ad0: _log_args("7ad0", 1),
            },
            label=f"02b89fe0_{ci}",
        )

    # 2.9: 0x02b89090 (SoundInstance::calcVoice)
    p120 = HEAP_BASE + 0x2800
    v8 = HEAP_BASE + 0x2900
    mp = HEAP_BASE + 0x2A00
    p128 = HEAP_BASE + 0x2B00
    p1e8 = HEAP_BASE + 0x2C00
    p1f8 = HEAP_BASE + 0x2D00
    p118 = HEAP_BASE + 0x2E00
    vt118 = HEAP_BASE + 0x2F00
    fn118 = STUB_BASE + 0x100
    grd = HEAP_BASE + 0x3000
    arr_o = HEAP_BASE + 0x3100
    arr_d = HEAP_BASE + 0x3200
    for ci, (r_a70, r_c910_1, r_c910_2, has108, has128, cnt_ea, has1e8, has118, g_init, arr_n, w200, f14, cfb0_ret, has1f8) in enumerate([
        (0, 0, 0, False, False, 0, False, False, 1, 0, 0, 0x00, 10, False),   # inactive fast path
        (1, 0, 0, True,  True,  2, True,  False, 1, 3, 1, 0x08, 5,  True),    # active, found==1==w200, wrap inc
        (0, 1, 1, False, False, 1, False, True,  0, 3, 9, 0x08, -1, True),    # guard uninit, w200!=found, cfb0<0
        (1, 0, 0, True,  False, 0, False, False, 1, 0, 0xFFFFFFFF, 0x08, 25, False), # arr_n=0 -> found=-1==w200
    ]):
        mem = {
            0x04312c70: u64(grd),
            0x04312c78: u64(arr_o),
            grd: u8(g_init),
            arr_o: i32(arr_n) + u32(0) + u64(arr_d),
            arr_d: u32(7) + u32(0) + u32(9),
            inst + 0x14: u8(f14),
            inst + 0x20: i32(10),
            inst + 0x24: u32(3),
            inst + 0x34: u32(0x42),
            inst + 0xd8: u64(d8),
            inst + 0xea: u16(cnt_ea),
            inst + 0xf4: f32(0.8),
            inst + 0xf8: f32(0.5),
            inst + 0xfc: f32(0.9),
            inst + 0x108: u64(p108 if has108 else 0),
            inst + 0x118: u64(p118 if has118 else 0),
            inst + 0x120: u64(p120),
            inst + 0x128: u64(p128 if has128 else 0),
            inst + 0x1e8: u64(p1e8 if has1e8 else 0),
            inst + 0x1f8: u64(p1f8 if has1f8 else 0),
            inst + 0x200: u32(w200),
            p120 + 8: u64(v8),
            d8 + 8: f32(0.75),
            d8 + 0x20: f32(1.25),
            mp + 0x10: f32(0.6),
            p108 + 0x148: f32(0.7),
            p128 + 8: f32(0.4),
            p1e8 + 0x10: f32(1.1),
            p1e8 + 0x18: f32(0.85),
            p118: u64(vt118),
            vt118 + 0x48: u64(fn118),
        }
        def _s_9fe0(ctx, pc): ctx.log.append(("9fe0", ctx.get_x(0)))
        def _s_a70(ctx, pc, _r=r_a70): ctx.log.append(("a70", ctx.get_x(0))); ctx.set_x(0, _r)
        def _s_c910(ctx, pc, _seq=[r_c910_1, r_c910_2]):
            ix = sum(1 for e in ctx.log if e[0] == "c910")
            ctx.log.append(("c910", ctx.get_x(0)))
            ctx.set_x(0, _seq[ix % len(_seq)])
        def _s_0c00(ctx, pc): ctx.log.append(("0c00",)); ctx.set_x(0, mp)
        def _s_0ac0(ctx, pc): ctx.log.append(("0ac0", ctx.get_x(0) & 0xFFFFFFFF, ctx.get_s_bits(0))); ctx.set_s(0, 0.95)
        def _s_a8b0(ctx, pc): ctx.log.append(("a8b0", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_s_bits(0)))
        def _s_a060(ctx, pc): ctx.log.append(("a060", ctx.get_x(0)))
        def _s_17b0(ctx, pc): ctx.log.append(("17b0", ctx.get_x(0), ctx.get_s_bits(0)))
        def _s_6aa0(ctx, pc): ctx.log.append(("6aa0", ctx.get_x(0)))
        def _s_a380(ctx, pc): ctx.log.append(("a380", ctx.get_x(0)))
        def _s_a470(ctx, pc): ctx.log.append(("a470", ctx.get_x(0)))
        def _s_a640(ctx, pc): ctx.log.append(("a640", ctx.get_x(0)))
        def _s_cfb0(ctx, pc, _r=cfb0_ret): ctx.log.append(("cfb0", ctx.get_x(0))); ctx.set_x(0, _r & 0xFFFFFFFF)
        def _s_5d80(ctx, pc): ctx.log.append(("5d80", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF))
        def _s_fn118(ctx, pc): ctx.log.append(("fn118", ctx.get_x(0))); ctx.set_s(0, 0.65)
        def _s_1a20(ctx, pc): ctx.log.append(("1a20", ctx.get_x(0), ctx.get_s_bits(0)))

        h.run_both(
            0x02b89090, x_in={0: inst}, mem_init=mem,
            check_ranges=[(inst + 0x20, 8), (grd, 1)],
            stubs={
                0x02b89fe0: _s_9fe0, 0x02ba1a70: _s_a70, 0x02b8c910: _s_c910,
                0x02b90c00: _s_0c00, 0x02bb0ac0: _s_0ac0, 0x02b8a8b0: _s_a8b0,
                0x02b8a060: _s_a060, 0x02ba17b0: _s_17b0, 0x02626aa0: _s_6aa0,
                0x02b8a380: _s_a380, 0x02b8a470: _s_a470, 0x02b8a640: _s_a640,
                0x02b8cfb0: _s_cfb0, 0x02b85d80: _s_5d80, fn118: _s_fn118,
                0x02ba1a20: _s_1a20,
            },
            label=f"02b89090_{ci}",
        )

    # 2.10: 0x02b9fe30 (BusBitset::test)
    bs = HEAP_BASE + 0x4000
    arg1 = HEAP_BASE + 0x4500
    vt1 = HEAP_BASE + 0x4600
    fn48 = STUB_BASE + 0x120
    for ci, (bit_ret, words) in enumerate([
        (0, {0: 1}), (0, {0: 0}), (31, {0: 0x80000000}), (32, {1: 1}),
        (65, {2: 2}), (0x10005, {0: 0x20}),  # ubfx bit 5..15 masks bit 16+!
    ]):
        mem = {arg1: u64(vt1), vt1 + 0x48: u64(fn48)}
        for wi, wv in words.items():
            mem[bs + 0x10 + wi * 4] = u32(wv)
        def _s_fn48(ctx, pc, _b=bit_ret):
            ctx.log.append(("fn48", ctx.get_x(0)))
            ctx.set_x(0, _b)
        h.run_both(0x02b9fe30, x_in={0: bs, 1: arg1}, mem_init=mem,
                   stubs={fn48: _s_fn48}, check_x0_w=True, label=f"02b9fe30_{ci}")

    # 2.11: 0x02c56a80
    hobj = HEAP_BASE + 0x4700
    p18 = HEAP_BASE + 0x4800
    vt18 = HEAP_BASE + 0x4900
    fn20 = STUB_BASE + 0x140
    def _s_fn20(ctx, pc):
        ctx.log.append(("fn20", ctx.get_x(0)))
        ctx.set_x(0, 0x0640FACE)
    h.run_both(0x02c56a80, x_in={0: hobj},
               mem_init={hobj + 0x18: u64(p18), p18: u64(vt18), vt18 + 0x20: u64(fn20)},
               stubs={fn20: _s_fn20}, check_x0=True, label="02c56a80_0")

    # 2.12: 0x02c4a900 (aal::Emitter::calc)
    em = HEAP_BASE + 0x5000
    vt_em = HEAP_BASE + 0x5100
    p58 = HEAP_BASE + 0x5200
    vt_58 = HEAP_BASE + 0x5300
    p28 = HEAP_BASE + 0x5400
    vt_node = HEAP_BASE + 0x5500
    fn_em30, fn_5828, fn_5818, fn_n10 = STUB_BASE + 0x200, STUB_BASE + 0x210, STUB_BASE + 0x220, STUB_BASE + 0x230
    for ci, (fl8, has58, r28, n_nodes, erase_mask) in enumerate([
        (0x00, False, 0, 0, 0),       # empty, no flags
        (0x40, True,  1, 0, 0),       # bit 6 set, bit 4 clear -> calls 02c4a5c0; p58 done
        (0x50, True,  0, 2, 0b01),    # bit 6+4 set -> skips 02c4a5c0; p58 not done; 1 of 2 erased
        (0x00, False, 0, 3, 0b111),   # all 3 erased -> cnt88 reaches 0 -> returns 1
        (0x00, True,  1, 2, 0b10),    # only 2nd erased -> cnt88==1 -> returns 0
    ]):
        node_off = 0x10
        head = em + 0x78
        mem = {
            em: u64(vt_em),
            em + 0x08: u32(fl8),
            em + 0x28: u64(p28),
            em + 0x30: u64(0x06403333),
            em + 0x58: u64(p58 if has58 else 0),
            em + 0x88: u32(n_nodes),
            em + 0x8c: u32(node_off),
            vt_em + 0x30: u64(fn_em30),
            p58: u64(vt_58),
            vt_58 + 0x28: u64(fn_5828),
            vt_58 + 0x18: u64(fn_5818),
            p28 + 0x30: u64(0x06404444),
            vt_node + 0x10: u64(fn_n10),
        }
        nodes = [HEAP_BASE + 0x5800 + k * 0x40 for k in range(n_nodes)]
        if n_nodes == 0:
            mem[em + 0x80] = u64(head)
        else:
            mem[em + 0x80] = u64(nodes[0] + node_off)
            for k, nd in enumerate(nodes):
                mem[nd] = u64(vt_node)
                nxt = (nodes[k + 1] + node_off) if (k + 1 < n_nodes) else head
                mem[nd + node_off + 8] = u64(nxt)

        def _s_a5c0(ctx, pc): ctx.log.append(("a5c0", ctx.get_x(0), ctx.get_x(1)))
        def _s_em30(ctx, pc): ctx.log.append(("em30", ctx.get_x(0)))
        def _s_5828(ctx, pc, _r=r28): ctx.log.append(("5828", ctx.get_x(0))); ctx.set_x(0, _r)
        def _s_5818(ctx, pc): ctx.log.append(("5818", ctx.get_x(0)))
        def _s_n10(ctx, pc, _ns=nodes, _mk=erase_mask):
            cur = ctx.get_x(0)
            idx = _ns.index(cur)
            ctx.log.append(("n10", cur))
            ctx.set_x(0, 1 if (_mk & (1 << idx)) else 0)
        def _s_7c60(ctx, pc): ctx.log.append(("7c60", ctx.get_x(0)))
        def _s_6a80(ctx, pc): ctx.log.append(("6a80", ctx.get_x(0))); ctx.set_x(0, 0x06408888)
        def _s_0640(ctx, pc): ctx.log.append(("0640", ctx.get_x(0), ctx.get_x(1)))

        h.run_both(
            0x02c4a900, x_in={0: em}, mem_init=mem,
            check_ranges=[(em, 0x90)],
            stubs={
                0x02c4a5c0: _s_a5c0, fn_em30: _s_em30, fn_5828: _s_5828, fn_5818: _s_5818,
                fn_n10: _s_n10, 0x02967c60: _s_7c60, 0x02c56a80: _s_6a80, 0x02c50640: _s_0640,
            },
            check_x0_w=True, label=f"02c4a900_{ci}",
        )

    # 2.13: 0x02c4b3e0 (aal::EmitterVoice::step)
    ev = HEAP_BASE + 0x6000
    vt_ev = HEAP_BASE + 0x6100
    p10 = HEAP_BASE + 0x6200
    p18v = HEAP_BASE + 0x6300
    p18v_new = HEAP_BASE + 0x6380
    vt_v = HEAP_BASE + 0x6400
    mgr = HEAP_BASE + 0x6500
    vt_mgr = HEAP_BASE + 0x6600
    p21 = HEAP_BASE + 0x6700
    fn_ev20 = STUB_BASE + 0x300
    fn_v10, fn_v30, fn_v38, fn_v40 = STUB_BASE + 0x310, STUB_BASE + 0x320, STUB_BASE + 0x330, STUB_BASE + 0x340
    fn_mgr30 = STUB_BASE + 0x350

    for ci, (has18, v2c, v30, v28, r_v38, r_ev20, r_v10_a, r_v10_b) in enumerate([
        (False, -1.0, 0.5, 2, 0, 1, 0, 0),            # p18==0, v2c<0 -> ret 1
        (False, float("nan"), 0.5, 2, 0, 1, 0, 0),    # p18==0, v2c==NaN -> ret 0
        (False, 2.0, 5.0, 2, 0, 1, 0, 0),             # p18==0, timer > 0 -> ret 0
        (False, 2.0, 0.1, 1, 0, 1, 0, 0),             # p18==0, timer<=0, w28 1->0 -> cleanup ret 1
        (False, 2.0, 0.1, 3, 0, 1, 0, 0),             # p18==0, timer<=0, alloc new p18, st=0 -> ret 0
        (False, 2.0, 0.1, 3, 0, 1, 0, 1),             # p18==0, alloc new, st=1 -> cleanup ret 1
        (True,  -1.0, 0.5, 2, 0, 1, 2, 0),            # p18!=0, st==2 -> cleanup ret 1
        (True,  -1.0, 0.5, 2, 0, 1, 0, 0),            # p18!=0, v2c<0, st!=1 -> ret 0
        (True,  -1.0, 0.5, 2, 0, 1, 1, 3),            # p18!=0, v2c<0, st==1 -> step_counter, ret 0
        (True,  2.0, 0.1, 2, 1, 0, 0, 0),             # p18!=0, v38==1 -> recycle, ev20==0 -> cleanup ret 1
        (True,  2.0, 0.1, 2, 1, 1, 0, 0),             # p18!=0, v38==1 -> recycle, timer<=0 -> recycle again!
    ]):
        mem = {
            ev: u64(vt_ev),
            ev + 0x10: u64(p10),
            ev + 0x18: u64(p18v if has18 else 0),
            ev + 0x28: i32(v28),
            ev + 0x2c: f32(v2c),
            ev + 0x30: f32(v30),
            vt_ev + 0x20: u64(fn_ev20),
            p10 + 0x28: u64(p21),
            p10 + 0x70: u32(5),
            p10 + 0x74: u32(0x10),
            p10 + 0x88: u32(2),
            p10 + 0x8c: u32(0x20),
            p10 + 0x90: f32(2.0),
            p21 + 0x30: u64(0x06409900),
            p18v: u64(vt_v),
            p18v_new: u64(vt_v),
            vt_v + 0x10: u64(fn_v10),
            vt_v + 0x30: u64(fn_v30),
            vt_v + 0x38: u64(fn_v38),
            vt_v + 0x40: u64(fn_v40),
            mgr: u64(vt_mgr),
            mgr + 0x88: f32(0.5),
            vt_mgr + 0x30: u64(fn_mgr30),
        }
        def _s_v38(ctx, pc, _r=r_v38): ctx.log.append(("v38", ctx.get_x(0))); ctx.set_x(0, _r)
        def _s_v30(ctx, pc): ctx.log.append(("v30", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF))
        def _s_v40(ctx, pc): ctx.log.append(("v40", ctx.get_x(0)))
        def _s_v10(ctx, pc, _sq=[r_v10_a, r_v10_b]):
            ix = sum(1 for e in ctx.log if e[0] == "v10")
            ctx.log.append(("v10", ctx.get_x(0)))
            ctx.set_x(0, _sq[ix % len(_sq)])
        def _s_ev20(ctx, pc, _r=r_ev20): ctx.log.append(("ev20", ctx.get_x(0))); ctx.set_x(0, _r)
        def _s_mgr30(ctx, pc): ctx.log.append(("mgr30", ctx.get_x(0), ctx.get_x(1))); ctx.set_x(0, p18v_new)
        def _s_6a80(ctx, pc): ctx.log.append(("6a80", ctx.get_x(0))); ctx.set_x(0, mgr)
        def _s_7c60(ctx, pc): ctx.log.append(("7c60", ctx.get_x(0)))
        def _s_7c40(ctx, pc): ctx.log.append(("7c40", ctx.get_x(0), ctx.get_x(1)))
        def _s_0640(ctx, pc): ctx.log.append(("0640", ctx.get_x(0), ctx.get_x(1)))

        h.run_both(
            0x02c4b3e0, x_in={0: ev}, mem_init=mem,
            check_ranges=[(ev, 0x38), (p10 + 0x70, 0x20)],
            stubs={
                fn_v38: _s_v38, fn_v30: _s_v30, fn_v40: _s_v40, fn_v10: _s_v10,
                fn_ev20: _s_ev20, fn_mgr30: _s_mgr30, 0x02c56a80: _s_6a80,
                0x02967c60: _s_7c60, 0x02967c40: _s_7c40, 0x02c50640: _s_0640,
            },
            check_x0_w=True, label=f"02c4b3e0_{ci}",
        )
    print(f"  PASS Group 2 (Core-2 aal Audio Pack, 13 PCs)")


# ============================================================================
# Group 3 — 0x02155650 Scene Visitor Chain (5 PCs)
# ============================================================================

def test_group3_scene_chain(h: Harness):
    # 3.1: 0x02154c20
    obj = HEAP_BASE + 0x1000
    vt = HEAP_BASE + 0x1400
    fn1e0 = STUB_BASE + 0x400
    for ci, (f0, f4) in enumerate([
        (0xFFFFFFFF, 0xFFFFFFFF),
        (3, 0xFFFFFFFF),
        (0xFFFFFFFF, 7),
        (2, 9),
    ]):
        mem = {
            obj: u64(vt),
            obj + 0x1f0: u32(f0),
            obj + 0x1f4: u32(f4),
            obj + 0x201: u8(1),
            vt + 0x1e0: u64(fn1e0),
        }
        def _s_67b0(ctx, pc): ctx.log.append(("67b0", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF))
        def _s_1e0(ctx, pc): ctx.log.append(("1e0", ctx.get_x(0)))
        h.run_both(0x02154c20, x_in={0: obj}, mem_init=mem,
                   check_ranges=[(obj + 0x1f0, 0x14)],
                   stubs={0x02f067b0: _s_67b0, fn1e0: _s_1e0}, label=f"02154c20_{ci}")

    # 3.2: 0x0267ead0 (multi-level recursive tree walk!)
    vis = HEAP_BASE + 0x2000
    vt_vis = HEAP_BASE + 0x2040
    fn_vis = STUB_BASE + 0x410
    root = HEAP_BASE + 0x2200
    c1 = HEAP_BASE + 0x2600
    c2 = HEAP_BASE + 0x2A00
    gc1 = HEAP_BASE + 0x2E00

    def _s_lock(ctx, pc): ctx.log.append(("lock", ctx.get_x(0)))
    def _s_unlock(ctx, pc): ctx.log.append(("unlock", ctx.get_x(0)))
    def _s_vis(ctx, pc): ctx.log.append(("vis", ctx.get_x(0), ctx.get_x(1)))

    # Leaf node (empty child list)
    mem_leaf = {
        vis: u64(vt_vis), vt_vis: u64(fn_vis),
        root + 0x58: u64(root + 0x50),
    }
    h.run_both(0x0267ead0, x_in={0: root, 1: root, 2: vis}, mem_init=mem_leaf,
               stubs={fn_vis: _s_vis, 0x029a25a0: _s_lock, 0x029a25c0: _s_unlock},
               allow_recurse=True, label="0267ead0_leaf")

    # 3-level tree: root -> [c1 -> [gc1], c2]
    off = 0x20
    mem_tree = {
        vis: u64(vt_vis), vt_vis: u64(fn_vis),
        root + 0x58: u64(c1 + off), root + 0x64: u32(off),
        c1 + off + 8: u64(c2 + off),
        c2 + off + 8: u64(root + 0x50),
        c1 + 0x58: u64(gc1 + off), c1 + 0x64: u32(off),
        gc1 + off + 8: u64(c1 + 0x50),
        gc1 + 0x58: u64(gc1 + 0x50),
        c2 + 0x58: u64(c2 + 0x50),
    }
    h.run_both(0x0267ead0, x_in={0: root, 1: root, 2: vis}, mem_init=mem_tree,
               stubs={fn_vis: _s_vis, 0x029a25a0: _s_lock, 0x029a25c0: _s_unlock},
               allow_recurse=True, label="0267ead0_tree")

    # 3.3: 0x026801e0
    grp = HEAP_BASE + 0x3200
    n0, n1 = HEAP_BASE + 0x3400, HEAP_BASE + 0x3600
    for ci, empty in enumerate([True, False]):
        mem = {grp + 0x54: u32(0x18)}
        if empty:
            mem[grp + 0x48] = u64(grp + 0x40)
        else:
            mem[grp + 0x48] = u64(n0 + 0x18)
            mem[n0 + 0x18 + 8] = u64(n1 + 0x18)
            mem[n1 + 0x18 + 8] = u64(grp + 0x40)
        def _s_ead0(ctx, pc): ctx.log.append(("ead0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
        h.run_both(0x026801e0, x_in={0: grp, 1: grp, 2: vis}, mem_init=mem,
                   stubs={0x029a25a0: _s_lock, 0x029a25c0: _s_unlock, 0x0267ead0: _s_ead0},
                   label=f"026801e0_{ci}")

    # 3.4: 0x02681430 (note next link is at [cur + off], NOT +8!)
    mgr = HEAP_BASE + 0x4000
    g0, g1 = HEAP_BASE + 0x4600, HEAP_BASE + 0x4800
    for ci, empty in enumerate([True, False]):
        mem = {mgr + 0x504: u32(0x10)}
        if empty:
            mem[mgr + 0x4f0] = u64(mgr + 0x4f0)
        else:
            mem[mgr + 0x4f0] = u64(g0 + 0x10)
            mem[g0 + 0x10] = u64(g1 + 0x10)
            mem[g1 + 0x10] = u64(mgr + 0x4f0)
        def _s_01e0(ctx, pc): ctx.log.append(("01e0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
        h.run_both(0x02681430, x_in={0: mgr, 1: vis}, mem_init=mem,
                   stubs={0x029a25a0: _s_lock, 0x029a25c0: _s_unlock, 0x026801e0: _s_01e0},
                   label=f"02681430_{ci}")

    # 3.5: 0x02155470
    s_fa0, s_7c0 = HEAP_BASE + 0x4A00, HEAP_BASE + 0x4A10
    def _s_1430(ctx, pc):
        v = struct.unpack("<Q", ctx.rd(ctx.get_x(1), 8))[0]
        ctx.log.append(("1430", ctx.get_x(0), v))
    def _s_1d60(ctx, pc):
        ctx.log.append(("1d60", ctx.get_x(0)))
    h.run_both(
        0x02155470,
        mem_init={
            0x042d3fa0: u64(s_fa0), s_fa0: u64(0x06401111),
            0x042d07c0: u64(s_7c0), s_7c0: u64(0x06402222),
        },
        stubs={0x02681430: _s_1430, 0x02541d60: _s_1d60},
        label="02155470_0",
    )
    print(f"  PASS Group 3 (0x02155650 Scene Visitor Chain, 5 PCs)")


# ============================================================================
# Group 4 — 0x01055e20 Real COLD Callee Chain (4 PCs)
# ============================================================================

def test_group4_task_chain(h: Harness):
    obj = HEAP_BASE + 0x1000
    # 4.1: 0x031ed6c0
    for ci, b in enumerate([0, 1, 2, 3, 0xFD, 0xFF]):
        h.run_both(0x031ed6c0, x_in={0: obj}, mem_init={obj + 8: u8(b)}, check_x0_w=True, label=f"031ed6c0_{ci}")

    # 4.2: 0x010c6980
    for ci, (r6c0, b8) in enumerate([(1, 0), (0, 0), (0, 1), (0, 0x55), (2, 0)]):
        def _s_6c0(ctx, pc, _r=r6c0): ctx.log.append(("6c0", ctx.get_x(0))); ctx.set_x(0, _r)
        h.run_both(0x010c6980, x_in={0: obj}, mem_init={obj + 8: u8(b8)},
                   stubs={0x031ed6c0: _s_6c0}, check_x0_w=True, label=f"010c6980_{ci}")

    # 4.3: 0x010c7c00
    mgr = HEAP_BASE + 0x1200
    arr = HEAP_BASE + 0x1400
    task = HEAP_BASE + 0x1600
    for ci, (r6980, cnt, idx) in enumerate([(0, 4, 1), (1, 4, 2), (1, 4, 4), (1, 4, -1)]):
        mem = {
            mgr + 0x08: u32(cnt),
            mgr + 0x10: u64(arr),
            arr: u64(0x0640A000) + u64(0x0640A008) + u64(0x0640A010) + u64(0x0640A018),
            task + 0x108: i32(idx),
            task + 0x15a: u8(0),
        }
        def _s_6980(ctx, pc, _r=r6980): ctx.log.append(("6980", ctx.get_x(0))); ctx.set_x(0, _r)
        def _s_9c30(ctx, pc): ctx.log.append(("9c30", ctx.get_x(0), ctx.get_x(1)))
        h.run_both(0x010c7c00, x_in={0: mgr, 1: task}, mem_init=mem,
                   check_ranges=[(task + 0x15a, 1)],
                   stubs={0x010c6980: _s_6980, 0x010c9c30: _s_9c30}, label=f"010c7c00_{ci}")

    # 4.4: 0x010c6870
    g_slot = HEAP_BASE + 0x1A00
    for ci, (r6c0, r3c0, b8, has_p0, p159, r810, re010) in enumerate([
        (0, 0, 0, False, 0, 0, 0),  # not done, p0==NULL -> 0
        (0, 0, 0, True,  0, 0, 0),  # not done, p159==0 -> 0
        (0, 0, 0, True,  1, 1, 1),  # done via p159, sets b8=1, calls 7c00, clears p0
        (1, 1, 0, False, 0, 0, 0),  # done via 6c0+3c0, p0==NULL -> 1
        (1, 0, 1, True,  0, 1, 0),  # done via b8=1, r810=1, re010=0
        (1, 1, 0, True,  0, 0, 0),  # done via 6c0+3c0, r810=0
    ]):
        mem = {
            0x042d05f8: u64(g_slot), g_slot: u64(mgr),
            obj: u64(task if has_p0 else 0),
            obj + 8: u8(b8),
            task + 0x159: u8(p159),
        }
        def _s_6c0(ctx, pc, _r=r6c0): ctx.log.append(("6c0", ctx.get_x(0))); ctx.set_x(0, _r)
        def _s_3c0(ctx, pc, _r=r3c0): ctx.log.append(("3c0", ctx.get_x(0))); ctx.set_x(0, _r)
        def _s_810(ctx, pc, _r=r810): ctx.log.append(("810", ctx.get_x(0), ctx.get_x(1))); ctx.set_x(0, _r)
        def _s_e010(ctx, pc, _r=re010): ctx.log.append(("e010", ctx.get_x(0))); ctx.set_x(0, _r)
        def _s_7c00(ctx, pc): ctx.log.append(("7c00", ctx.get_x(0), ctx.get_x(1)))
        h.run_both(
            0x010c6870, x_in={0: obj}, mem_init=mem,
            check_ranges=[(obj, 0x10)],
            stubs={
                0x031ed6c0: _s_6c0, 0x031ed3c0: _s_3c0, 0x031ed810: _s_810,
                0x031ee010: _s_e010, 0x010c7c00: _s_7c00,
            },
            check_x0_w=True, label=f"010c6870_{ci}",
        )
    print(f"  PASS Group 4 (0x01055e20 COLD Task Chain, 4 PCs)")


# ============================================================================
# Group 5 — `grp` Player P2/P3 Un-HLE'd Callees (15 PCs)
# ============================================================================

def test_group5_player_p23(h: Harness):
    # 5.1: 0x010b2ed0 (Wind-OBB singleton)
    g1, tbl, g2, arr = HEAP_BASE + 0x1000, HEAP_BASE + 0x1010, HEAP_BASE + 0x1030, HEAP_BASE + 0x1040
    for ci, (g1v, g2v) in enumerate([(1, 1), (0, 0), (0, 1)]):
        mem = {
            0x042d4b10: u64(g1), 0x042d4b18: u64(tbl),
            0x042d4b20: u64(g2), 0x042d4b28: u64(arr),
            g1: u8(g1v), g2: u8(g2v),
        }
        def _s_b8f0(ctx, pc): ctx.log.append(("b8f0",)); ctx.set_x(0, 0x0640C500)
        def _s_lk(ctx, pc): ctx.log.append(("lk", ctx.get_x(0)))
        def _s_ul(ctx, pc): ctx.log.append(("ul", ctx.get_x(0)))
        h.run_both(0x010b2ed0, mem_init=mem, check_ranges=[(g1, 0x50)],
                   stubs={0x0298b8f0: _s_b8f0, 0x029a25a0: _s_lk, 0x029a25c0: _s_ul},
                   check_x0=True, label=f"010b2ed0_{ci}")

    # 5.2: 0x010b2d70 (Wind-OBB test)
    out = HEAP_BASE + 0x1200
    qry = HEAP_BASE + 0x1300
    wrap = HEAP_BASE + 0x1400
    p18 = HEAP_BASE + 0x1500
    vt18 = HEAP_BASE + 0x1540
    shp = HEAP_BASE + 0x1600
    vt_shp = HEAP_BASE + 0x1640
    fn_p18 = STUB_BASE + 0x500
    fn_shp = STUB_BASE + 0x510
    for ci, (kind_ret, tbl_vals, ret_f990) in enumerate([
        (5, [5, 9], 1),     # kind 5 -> 02ef9f90 + float negate & mla
        (5, [5, 9], 0),     # kind 5, ret 0 -> still updates floats!
        (9, [5, 9], 0),     # kind 9 -> tail 02efa240
        (3, [5, 9], 0),     # unmatched -> idx 0 -> kind 5
        (7, [7, 8], 0),     # kind 7 -> neither 5 nor 9 -> ret 0
    ]):
        mem = {
            wrap + 0x18: u64(p18), p18: u64(vt18), vt18 + 0x20: u64(fn_p18),
            shp: u64(vt_shp), vt_shp: u64(fn_shp),
            tbl: u32(len(tbl_vals)) + u32(0) + u64(arr),
            arr: b"".join(u32(v) for v in tbl_vals),
            out: b"".join(f32(v) for v in [1.25, -2.5, 0.75, 3.0, 10.0, -20.0, 5.5]),
        }
        def _s_p18(ctx, pc): ctx.log.append(("p18", ctx.get_x(0))); ctx.set_x(0, shp)
        def _s_shp(ctx, pc, _k=kind_ret): ctx.log.append(("shp", ctx.get_x(0))); ctx.set_x(0, _k)
        def _s_2ed0(ctx, pc): ctx.log.append(("2ed0",)); ctx.set_x(0, tbl)
        def _s_f990(ctx, pc, _r=ret_f990): ctx.log.append(("f990", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))); ctx.set_x(0, _r)
        def _s_a240(ctx, pc): ctx.log.append(("a240", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))); ctx.set_x(0, 1)
        h.run_both(0x010b2d70, x_in={0: 0, 1: out, 2: qry, 3: wrap}, mem_init=mem,
                   check_ranges=[(out, 0x20)],
                   stubs={fn_p18: _s_p18, fn_shp: _s_shp, 0x010b2ed0: _s_2ed0,
                          0x02ef9f90: _s_f990, 0x02efa240: _s_a240},
                   check_x0_w=True, label=f"010b2d70_{ci}")

    # 5.3: 0x01e16570 (Player step/cliff/water check)
    pl = HEAP_BASE + 0x2000
    body = HEAP_BASE + 0x3000
    zv = HEAP_BASE + 0x3400
    g_b50 = HEAP_BASE + 0x3440
    g_b78 = HEAP_BASE + 0x3460
    flag_buf = HEAP_BASE + 0x3480
    mgr7550 = HEAP_BASE + 0x3500
    vt_sub = HEAP_BASE + 0x4500
    thr_va = HEAP_BASE + 0x4600
    fn_f0 = STUB_BASE + 0x520

    for ci, (w20, cb0, r_ec80, r_5aa0, flag_b, v2e0, thr, r_5740_a, r_5740_b, r_1e80_seq, r_67e0_a, r_67e0_b) in enumerate([
        (1, 0, 0.5, 0, 0, 1.0, 2.0, 0, 1, [], 1, 0),           # ec80 < 0.9 -> 0
        (1, 1, 0.95, 1, 0x80, 1.0, 2.0, 0, 1, [], 1, 0),       # flag bit 7 set -> 0
        (1, 1, 0.95, 1, 0x00, -3.0, 2.0, 0, 1, [], 1, 0),      # |-3.0| > 2.0 -> 0
        (1, 1, 0.95, 0, 0x00, -1.5, 2.0, 1, 1, [], 1, 0),      # first 5740==1 -> 0
        (1, 1, 0.95, 0, 0x00, -1.5, 2.0, 0, 0, [], 1, 0),      # second 5740==0 -> 0
        (1, 1, 0.95, 0, 0x00, -1.5, 2.0, 0, 1, [], 0, 42),     # both pass, 1st 67e0==0 -> 2nd 67e0
        (1, 0, 0.95, 0, 0x00, float("nan"), 2.0, 0, 1, [], 7, 0),  # NaN v2e0
        (0, 0, 0.0, 0, 0, 0.0, 0.0, 0, 0, [0, 1, 1], 1, 0),    # w20=0, 1st 1e80==0
        (0, 0, 0.0, 0, 0, 0.0, 0.0, 0, 0, [1, 1, 1], 0, 99),   # w20=0, all 3 pass -> 2x 67e0
    ]):
        mem = {
            0x042d06b0: u64(zv), zv: f32(0.0) + f32(0.0) + f32(0.0),
            0x042fbb78: u64(g_b78),
            0x042fbb50: u64(g_b50), g_b50: f32(2.5),
            pl + 0x68: u64(body), pl + 0xcb0: u8(cb0),
            body + 0x2e0: f32(v2e0),
            flag_buf: u8(flag_b),
            mgr7550 + 0xde0: u64(vt_sub), vt_sub + 0xf0: u64(fn_f0),
            thr_va: f32(thr),
        }
        def _s_ec80(ctx, pc, _r=r_ec80): ctx.log.append(("ec80", ctx.get_x(0))); ctx.set_s(0, _r)
        def _s_c0b0(ctx, pc): ctx.log.append(("c0b0", ctx.get_x(0))); ctx.set_x(0, 0x0640AA00)
        def _s_14f0(ctx, pc): ctx.log.append(("14f0", ctx.get_x(0), ctx.get_x(1))); ctx.set_x(0, 0x0640BB00)
        def _s_5aa0(ctx, pc, _r=r_5aa0): ctx.log.append(("5aa0", ctx.get_x(0))); ctx.set_x(0, 0x0640CC00 if _r else 0)
        def _s_af10(ctx, pc): ctx.log.append(("af10", ctx.get_x(0))); ctx.set_x(0, flag_buf)
        def _s_7550(ctx, pc): ctx.log.append(("7550",)); ctx.set_x(0, mgr7550)
        def _s_fnf0(ctx, pc): ctx.log.append(("fnf0", ctx.get_x(0))); ctx.set_x(0, thr_va)
        def _s_5740(ctx, pc, _a=r_5740_a, _b=r_5740_b):
            ix = sum(1 for e in ctx.log if e[0] == "5740")
            p = ctx.get_x(1)
            mode = struct.unpack("<I", ctx.rd(p + 0x20, 4))[0]
            ptr = struct.unpack("<Q", ctx.rd(p + 0x28, 8))[0]
            ctx.log.append(("5740", ctx.get_x(0), mode, ptr))
            ctx.set_x(0, _a if ix == 0 else _b)
        def _s_f0e0(ctx, pc):
            ctx.log.append(("f0e0", ctx.get_x(0), ctx.get_s_bits(0), ctx.get_s_bits(1)))
            ctx.set_s(0, 1.0); ctx.set_s(1, 2.0); ctx.set_s(2, 3.0)
        def _s_1e80(ctx, pc, _sq=r_1e80_seq):
            ix = sum(1 for e in ctx.log if e[0] == "1e80")
            v = struct.unpack("<3I", ctx.rd(ctx.get_x(0), 12))
            ctx.log.append(("1e80", v, ctx.get_s_bits(0)))
            ctx.set_x(0, _sq[ix])
        def _s_67e0(ctx, pc, _a=r_67e0_a, _b=r_67e0_b):
            ix = sum(1 for e in ctx.log if e[0] == "67e0")
            v = struct.unpack("<3I", ctx.rd(ctx.get_x(2), 12))
            ctx.log.append(("67e0", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, v, ctx.get_x(3) & 0xFFFFFFFF))
            ctx.set_x(0, _a if ix == 0 else _b)

        h.run_both(
            0x01e16570, x_in={0: pl, 1: 3, 2: w20}, mem_init=mem,
            stubs={
                0x01e9ec80: _s_ec80, 0x017bc0b0: _s_c0b0, 0x017d14f0: _s_14f0,
                0x017e5aa0: _s_5aa0, 0x017caf10: _s_af10, 0x01da7550: _s_7550,
                fn_f0: _s_fnf0, 0x017c5740: _s_5740, 0x017bf0e0: _s_f0e0,
                0x017c1e80: _s_1e80, 0x01e167e0: _s_67e0,
            },
            check_x0_w=True, label=f"01e16570_{ci}",
        )

    # 5.3b: 0x01e167e0 (Wave L W2.1 Player jump/pole-vault landing search)
    g_6180 = HEAP_BASE + 0x4700
    g_0de8_t = HEAP_BASE + 0x4740
    dir_in = HEAP_BASE + 0x4780
    lim_db0 = HEAP_BASE + 0x4800
    lim_d20 = HEAP_BASE + 0x4810
    lim_d50 = HEAP_BASE + 0x4820
    lim_d80 = HEAP_BASE + 0x4830
    fn_f0_b = STUB_BASE + 0x530
    for ci, (w20_b, w19_b, d710_a, d710_b, r_ef0, dir_idx, b1, b2, b04c0,
             mid_h, end_h, fda0_r, attr_2d, cand_y, d2_flags_hit, r_1860, r_1bb0,
             s1_h, s2_h, r_7070) in enumerate([
        # Angle limit fail on 1st 0x0101d710
        (0, 1, 2.0, 0.1, 0, 0, 1, 0, 0, 0.0, 0.0, 0, 0, 0.0, 0, 1, 0, 0.0, 0.0, 1),
        # Angle limit fail on 2nd 0x0101d710
        (0, 1, 0.1, 2.0, 0, 0, 1, 0, 0, 0.0, 0.0, 0, 0, 0.0, 0, 1, 0, 0.0, 0.0, 1),
        # 0x01e16ef0 early-out
        (1, 0, 0.1, 0.1, 1, 0, 1, 0, 0, 0.0, 0.0, 0, 0, 0.0, 0, 1, 0, 0.0, 0.0, 1),
        # Even dir_idx, b1=1 -> d20 limit, fda0=1 + attr=0x2d early-out
        (0, 0, 0.1, 0.1, 0, 2, 1, 0, 0, 0.0, 0.0, 1, 0x2d, 0.0, 0, 1, 0, 0.0, 0.0, 1),
        # Odd dir_idx (diagonal), b1=1, w23=0 passes 3x 0x017c2d00 + 1860 + slope1/2 -> found=77!
        (0, 1, 0.2, 0.2, 0, 1, 1, 0, 0, 0.5, 0.5, 1, 0x05, 0.5, 0, 1, 0, 1.0, 1.0, 77),
        # b1=0, b2=1 -> d50 limit; w23=0 fails 0x017c2d00(0x04), w23=1 snaps via 0x017bd740 + passes 1bb0=0 -> found=55!
        (1, 0, 0.2, 0.2, 0, 1, 0, 1, 0, 0.0, 0.0, 0, 0x00, 0.2, 0x04, 1, 0, 1.0, 1.0, 55),
        # b1=0, b2=0, 04c0=1 -> d80 limit; do_b40 triggers min-clamp; slope1 fails (> 2.5) -> 0
        (0, 0, 0.2, 0.2, 0, 1, 0, 0, 1, 0.0, 9.0, 0, 0x00, 0.0, 0, 1, 0, 5.0, 0.0, 99),
        # slope2 fails (> 2.5) -> 0
        (0, 0, 0.2, 0.2, 0, 1, 1, 0, 0, 0.0, 0.0, 0, 0x00, 0.0, 0, 1, 0, 0.0, 5.0, 99),
        # w23=0 fails ady0 (> 5.0), w23=1 triggers 1bb0=1 -> outer step exceeds s9_maxd -> 0
        (0, 0, 0.2, 0.2, 0, 1, 1, 0, 0, 0.0, 0.0, 0, 0x00, 10.0, 0, 1, 1, 0.0, 0.0, 0),
        # w23=0 fails 0x017c2d00(0x30), w23=1 succeeds -> found=88
        (0, 0, 0.2, 0.2, 0, 1, 1, 0, 0, 0.0, 0.0, 0, 0x00, 0.0, 0x30, 1, 0, 0.0, 0.0, 88),
    ]):
        mem = {
            0x042d6180: u64(g_6180), g_6180: u32(0x10000000),
            0x042fbb50: u64(g_b50),  g_b50: f32(2.5),
            0x042d0de8: u64(g_0de8_t), g_0de8_t: u64(HEAP_BASE + 0x4900),
            pl + 0x68: u64(body),
            body + 0x278: f32(10.0) + f32(0.0) + f32(20.0),
            body + 0x284: f32(12.0) + f32(0.0) + f32(22.0),
            body + 0x2b4: u32(0x20000000),
            dir_in: f32(1.0) + f32(0.0) + f32(0.0),
            mgr7550 + 0xdb0: u64(vt_sub),
            mgr7550 + 0xd20: u64(vt_sub),
            mgr7550 + 0xd50: u64(vt_sub),
            mgr7550 + 0xd80: u64(vt_sub),
            vt_sub + 0xf0: u64(fn_f0_b),
            lim_db0: f32(1.0),
            lim_d20: f32(12.0),
            lim_d50: f32(11.0),
            lim_d80: f32(10.0),
        }
        def _sb_d530(ctx, pc): ctx.wr(ctx.get_x(8), u32(0x01000000))
        def _sb_7550(ctx, pc): ctx.set_x(0, mgr7550)
        def _sb_fnf0(ctx, pc):
            off = ctx.get_x(0) - mgr7550
            m_map = {0xdb0: lim_db0, 0xd20: lim_d20, 0xd50: lim_d50, 0xd80: lim_d80}
            ctx.set_x(0, m_map[off])
        def _sb_d710(ctx, pc, _a=d710_a, _b=d710_b):
            ix = sum(1 for e in ctx.log if e[0] == "d710")
            ctx.log.append(("d710",))
            ctx.set_s(0, _a if ix == 0 else _b)
        def _sb_eff0(ctx, pc): ctx.wr(ctx.get_x(8), u32(0x20000000))
        def _sb_ef0(ctx, pc, _r=r_ef0): ctx.set_x(0, _r)
        def _sb_cf30(ctx, pc, _d=dir_idx): ctx.set_x(0, _d)
        def _sb_cfb0(ctx, pc): ctx.wr(ctx.get_x(8), u32(0x30000000))
        def _sb_cb70(ctx, pc): ctx.wr(ctx.get_x(1), f32(1.0) + f32(0.0) + f32(0.0))
        def _sb_3b10(ctx, pc, _r=b1): ctx.set_x(0, _r)
        def _sb_3b80(ctx, pc, _r=b2): ctx.set_x(0, _r)
        def _sb_ccf0(ctx, pc, _mh=mid_h, _eh=end_h):
            ix = sum(1 for e in ctx.log if e[0] == "ccf0")
            ctx.log.append(("ccf0",))
            ctx.set_s(0, _mh if (ix & 1) == 0 else _eh)
        def _sb_04c0(ctx, pc, _r=b04c0): ctx.set_x(0, _r)
        def _sb_fda0(ctx, pc, _r=fda0_r): ctx.set_x(0, _r)
        def _sb_7270(ctx, pc, _at=attr_2d):
            ctx.wr(ctx.get_x(2), u32(_at))
            ctx.set_s(0, 0.0)
        def _sb_d740(ctx, pc):
            p = ctx.get_x(0)
            x, y, z = struct.unpack("<fff", ctx.rd(p, 12))
            ctx.set_s(0, x + 0.5); ctx.set_s(1, y); ctx.set_s(2, z)
        def _sb_d150(ctx, pc, _cy=cand_y):
            ix = sum(1 for e in ctx.log if e[0] == "d150")
            ctx.log.append(("d150",))
            ctx.set_s(0, _cy if ix == 0 else 0.0)
        def _sb_2d00(ctx, pc, _hf=d2_flags_hit):
            fl = struct.unpack("<I", ctx.rd(ctx.get_x(0) + 0x14, 4))[0]
            ix = sum(1 for e in ctx.log if e[0] == "2d00")
            ctx.log.append(("2d00", fl))
            ctx.set_x(0, 1 if (_hf != 0 and fl == _hf and ix < 3) else 0)
        def _sb_1860(ctx, pc, _r=r_1860): ctx.set_x(0, _r)
        def _sb_1bb0(ctx, pc, _r=r_1bb0): ctx.set_x(0, _r)
        def _sb_0390(ctx, pc, _s1=s1_h, _s2=s2_h):
            ix = sum(1 for e in ctx.log if e[0] == "0390")
            ctx.log.append(("0390", ctx.rd(ctx.get_x(0), 12)))
            ctx.set_s(0, _s1 if (ix & 1) == 0 else _s2)
        def _sb_7070(ctx, pc, _r=r_7070):
            ctx.log.append(("7070", ctx.get_x(2) & 0xFFFFFFFF, ctx.get_x(3) & 0xFFFFFFFF))
            ctx.set_x(0, _r)

        h.run_both(
            0x01e167e0, x_in={0: pl, 1: w20_b, 2: dir_in, 3: w19_b}, mem_init=mem,
            stubs={
                0x0101d530: _sb_d530, 0x01da7550: _sb_7550, fn_f0_b: _sb_fnf0,
                0x0101d710: _sb_d710, 0x01e9eff0: _sb_eff0, 0x01e16ef0: _sb_ef0,
                0x0101cf30: _sb_cf30, 0x0101cfb0: _sb_cfb0, 0x0101cb70: _sb_cb70,
                0x017c3b10: _sb_3b10, 0x017c3b80: _sb_3b80, 0x017bccf0: _sb_ccf0,
                0x017c04c0: _sb_04c0, 0x017bfda0: _sb_fda0, 0x01157270: _sb_7270,
                0x017bd740: _sb_d740, 0x01dad150: _sb_d150, 0x017c2d00: _sb_2d00,
                0x017c1860: _sb_1860, 0x017c1bb0: _sb_1bb0, 0x017c0390: _sb_0390,
                0x01e17070: _sb_7070,
            },
            check_x0_w=True, label=f"01e167e0_{ci}",
        )

    # 5.4: 0x01e7a090
    p_id = HEAP_BASE + 0x5000
    g_c88 = HEAP_BASE + 0x5020
    for ci, (valid, id_b, w2, w3, ret_acd0) in enumerate([
        (1, 5, 1, 0, 1), (0, 5, 0, 1, 3), (1, 0, 2, 3, 2),
    ]):
        mem = {p_id: u8(id_b), 0x042d1c88: u64(g_c88), g_c88: u32(0x12345678)}
        def _s_3fc0(ctx, pc): ctx.log.append(("3fc0", ctx.get_x(1))); ctx.wr(ctx.get_x(0), u32(0xAA))
        def _s_4020(ctx, pc, _v=valid): ctx.log.append(("4020", ctx.get_x(0))); ctx.set_x(0, _v)
        def _s_acd0(ctx, pc, _r=ret_acd0):
            buf = ctx.rd(ctx.get_x(0), 16)
            ctx.log.append(("acd0", buf))
            ctx.set_x(0, _r)
        h.run_both(0x01e7a090, x_in={0: p_id, 1: 0x42, 2: w2, 3: w3}, mem_init=mem,
                   stubs={0x01da3fc0: _s_3fc0, 0x01da4020: _s_4020, 0x01e7acd0: _s_acd0},
                   check_x0_w=True, label=f"01e7a090_{ci}")

    # 5.5: 0x01e8b200 (Global 2D AABB)
    pt = HEAP_BASE + 0x5100
    for ci, (x0, y0, x1, y1, px, py) in enumerate([
        (0.0, 0.0, 10.0, 20.0, 5.0, 10.0),
        (0.0, 0.0, 10.0, 20.0, 0.0, 20.0),
        (0.0, 0.0, 10.0, 20.0, -0.1, 10.0),
        (0.0, 0.0, 10.0, 20.0, 5.0, 20.1),
        (10.0, 0.0, 5.0, 20.0, 7.0, 10.0),   # inverted X
        (0.0, 20.0, 10.0, 5.0, 5.0, 10.0),   # inverted Y
        (float("nan"), 0.0, 10.0, 20.0, 5.0, 10.0),
        (0.0, 0.0, 10.0, 20.0, float("nan"), 10.0),
    ]):
        mem = {
            0x045ccbf0: f32(x0) + f32(y0) + f32(x1) + f32(y1),
            pt: f32(px) + f32(999.0) + f32(py),
        }
        h.run_both(0x01e8b200, x_in={0: pt}, mem_init=mem, check_x0_w=True, label=f"01e8b200_{ci}")

    # 5.6: 0x01e5a560 (1i tail thunk -> 0x017be620)
    def _s_e620(ctx, pc): ctx.log.append(("17be620", ctx.get_x(0), ctx.get_x(1)))
    h.run_both(0x01e5a560, x_in={0: 0x06401234, 1: 7}, stubs={0x017be620: _s_e620}, label="01e5a560_0")

    # 5.7: 0x02f520d0 (stride 0x88 getter)
    ao = HEAP_BASE + 0x5200
    for ci, (cnt, idx) in enumerate([(5, 0), (5, 4), (5, 5), (5, 0xFFFFFFFF), (0xFFFFFFFF, 0xFFFFFFFE)]):
        mem = {ao + 0x90: u32(cnt), ao + 0x98: u64(0x06500000)}
        h.run_both(0x02f520d0, x_in={0: ao, 1: idx}, mem_init=mem, check_x0=True, label=f"02f520d0_{ci}")

    # 5.8 & 5.9: 0x01dc80a0, 0x01da7b10
    for ci, v in enumerate([0, 1, 0xFFFFFFFF]):
        h.run_both(0x01dc80a0, x_in={0: pl}, mem_init={pl + 0x178: u32(v)}, check_x0_w=True, label=f"01dc80a0_{ci}")
    h.run_both(0x01da7b10, x_in={0: pl}, check_x0=True, label="01da7b10_0")

    # 5.10: 0x01e6f350
    g_e00 = HEAP_BASE + 0x5300
    for ci, (has_p, ginit) in enumerate([(True, 0), (False, 1), (False, 0)]):
        mem = {
            0x042d3e00: u64(g_e00), g_e00: u64(0x06410000 if has_p else 0),
            0x045cca30: u8(ginit), 0x045cc9f0: u32(0xDEADBEEF),
        }
        h.run_both(0x01e6f350, mem_init=mem, check_ranges=[(0x045cc9f0, 0x44)],
                   check_x0=True, label=f"01e6f350_{ci}")

    # 5.11: 0x01e70590
    for ci, (has_p, valid, b0, ginit) in enumerate([
        (True, 1, 3, 0), (True, 1, 7, 0), (True, 1, 8, 0), (True, 0, 3, 0),
        (False, 0, 0, 1), (False, 0, 0, 0),
    ]):
        mem = {
            0x042d3e00: u64(g_e00), g_e00: u64(0x06410000 if has_p else 0),
            p_id: u8(b0),
            0x045cca60: u8(ginit), 0x045cca58: u64(0x1122334455667788),
        }
        def _s_4020(ctx, pc, _v=valid): ctx.log.append(("4020", ctx.get_x(0))); ctx.set_x(0, _v)
        h.run_both(0x01e70590, x_in={0: p_id}, mem_init=mem,
                   check_ranges=[(0x045cca58, 0x10)],
                   stubs={0x01da4020: _s_4020}, check_x0=True, label=f"01e70590_{ci}")

    # 5.12..5.15: 0x01db3210, 0x01db2b40, 0x01db35d0, 0x01db37b0
    bs_mem = HEAP_BASE + 0x5600
    for pc_f, getter_pc, bit_pos, has_e25d in [
        (0x01db3210, 0x01e6f350, 4,  True),
        (0x01db2b40, 0x01e70590, 30, True),
        (0x01db35d0, 0x01e70590, 31, False),
        (0x01db37b0, 0x01e70590, 33, False),
    ]:
        for ci, (r_80a0, bit_set, r_25d0) in enumerate([
            (0, False, 0), (1, True, 0), (1, False, 1), (1, False, 0),
        ]):
            if not has_e25d and ci == 2:
                continue
            w_off = (bit_pos // 32) * 4
            w_mask = 1 << (bit_pos % 32)
            mem = {bs_mem: u32(0) + u32(0), bs_mem + w_off: u32(w_mask if bit_set else 0)}
            def _s_80a0(ctx, pc, _r=r_80a0): ctx.log.append(("80a0", ctx.get_x(0))); ctx.set_x(0, _r)
            def _s_7b10(ctx, pc): ctx.log.append(("7b10", ctx.get_x(0))); ctx.set_x(0, ctx.get_x(0) + 0x15e8)
            def _s_get(ctx, pc): ctx.log.append(("get",)); ctx.set_x(0, bs_mem)
            def _s_25d0(ctx, pc, _r=r_25d0): ctx.log.append(("25d0",)); ctx.set_x(0, _r)
            def _s_e330(ctx, pc): ctx.log.append(("e330", ctx.get_x(0))); ctx.set_x(0, 0x06420000)
            def _s_58d0(ctx, pc):
                s = struct.unpack("<2Q", ctx.rd(ctx.get_x(1), 16))
                ctx.log.append(("58d0", ctx.get_x(0), s, ctx.get_x(2) & 0xFFFFFFFF))
            def _s_0a10(ctx, pc): ctx.log.append(("0a10",)); ctx.set_x(0, 0x06430000)
            def _s_6a00(ctx, pc):
                s = struct.unpack("<2Q", ctx.rd(ctx.get_x(1), 16))
                ctx.log.append(("6a00", ctx.get_x(0), s))
            def _s_0480(ctx, pc):
                ctx.log.append(("0480", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF,
                                ctx.get_x(2) & 0xFFFFFFFF, ctx.get_s_bits(0)))
            h.run_both(
                pc_f, x_in={0: pl}, mem_init=mem, check_ranges=[(bs_mem, 8)],
                stubs={
                    0x01dc80a0: _s_80a0, 0x01da7b10: _s_7b10, getter_pc: _s_get,
                    0x01e25d00: _s_25d0, 0x017be330: _s_e330, 0x017f58d0: _s_58d0,
                    0x02070a10: _s_0a10, 0x02046a00: _s_6a00, 0x02070480: _s_0480,
                },
                check_x0_w=True, label=f"{pc_f:08x}_{ci}",
            )
    print(f"  PASS Group 5 (grp Player P2/P3 Callees, 15 PCs)")


# ============================================================================
# Group 6 — `nongrp` FieldObj / Insect P2/P3 Components (6 PCs)
# ============================================================================

def test_group6_fieldobj_insect(h: Harness):
    # 6.1: 0x014ac500
    buf = HEAP_BASE + 0x1000
    h.run_both(0x014ac500, x_in={0: buf}, mem_init={buf: b"\xAA" * 0x2400},
               check_ranges=[(buf, 0x2400)], label="014ac500_0")

    # 6.2: 0x01493960
    fo = HEAP_BASE + 0x10000
    for ci, (cnt, st_list) in enumerate([
        (0, []),
        (-5, []),
        (4, [1, 4, 2, 4]),
    ]):
        mem = {fo + 0x38cd0: i32(cnt)}
        for k, st in enumerate(st_list):
            mem[fo + 0x278 + k * 0xe8 + 0xc4] = u32(st)
        def _s_39e0(ctx, pc): ctx.log.append(("39e0", ctx.get_x(0)))
        def _s_c500(ctx, pc): ctx.log.append(("c500", ctx.get_x(0)))
        h.run_both(0x01493960, x_in={0: fo}, mem_init=mem,
                   stubs={0x014939e0: _s_39e0, 0x014ac500: _s_c500}, label=f"01493960_{ci}")

    # 6.3: 0x0149e6a0
    fl_va = HEAP_BASE + 0x5000
    for ci, (timers_init, h_init, r_ed60) in enumerate([
        (bytes(range(25)), 0x0002, 1),
        (bytes([0, 1, 255] * 8 + [42]), 0x0000, 0),
        (bytes([0] * 25), 0x000A, 0),
    ]):
        mem = {
            0x042e23d0: u64(fl_va),
            fl_va: u16(h_init),
            fo + 0x143a8: timers_init,
        }
        def _s_e8b0(ctx, pc): ctx.log.append(("e8b0", ctx.get_x(0)))
        def _s_ed60(ctx, pc, _r=r_ed60): ctx.log.append(("ed60", ctx.get_x(0))); ctx.set_x(0, _r)
        def _s_ef40(ctx, pc): ctx.log.append(("ef40", ctx.get_x(0)))
        def _s_f040(ctx, pc): ctx.log.append(("f040", ctx.get_x(0)))
        h.run_both(
            0x0149e6a0, x_in={0: fo}, mem_init=mem,
            check_ranges=[(fo + 0x143a8, 25), (fl_va, 2)],
            stubs={0x0149e8b0: _s_e8b0, 0x0149ed60: _s_ed60, 0x0149ef40: _s_ef40, 0x0149f040: _s_f040},
            label=f"0149e6a0_{ci}",
        )

    # 6.3a (Task 6c): 0x0149e8b0 FieldObjSubMgr::updatePlayerTrackers
    act_o  = HEAP_BASE + 0x04000
    p60_o  = HEAP_BASE + 0x04100
    p60_vt = HEAP_BASE + 0x09000
    sub_vt = HEAP_BASE + 0x09100
    p68_o  = HEAP_BASE + 0x09200
    tbl_e0 = HEAP_BASE + 0x09600
    tbuf   = HEAP_BASE + 0x09700
    g1_va  = HEAP_BASE + 0x09800
    r1_va  = HEAP_BASE + 0x09810
    g2_va  = HEAP_BASE + 0x09820
    V_P60_10 = STUB_BASE + 0x110
    V_SUB118 = STUB_BASE + 0x114
    for ci, cfg in enumerate([
        # (r_fe8, cnt, r_9470, r_91d0, it_ids, act_p, rtti60, r118, g_init, has68, r_ead0, spd, new_xy)
        (0, 1,  0,  0, [],        act_o, 0, 0, 1, True,  1, 1.0, (5, 6)),   # fe8==0 early exit
        (1, 0,  0,  0, [],        act_o, 0, 0, 1, True,  1, 1.0, (5, 6)),   # cnt==0 -> cleanup loop only
        (1, 1, -1, -1, [],        act_o, 0, 0, 1, True,  1, 1.0, (5, 6)),   # alloc fail -> skip
        (1, 1, -1,  0, [10, 42],  act_o, 0, 0, 1, True,  1, 1.0, (5, 6)),   # alloc new + found in iter + move + >=0.5
        (1, 1, -1,  1, [10, 20],  act_o, 1, 1, 0, True,  1, 0.2, (5, 6)),   # uninit guards + vfn118==1 -> clear slot
        (1, 1,  2,  0, [],        0,     0, 0, 1, False, 0, 0.0, (0, 0)),   # null act + bit4 set -> clear slot
        (1, 1,  2,  0, [],        act_o, 1, 0, 1, True,  1, 0.2, (1, 2)),   # existing slot, same xy, spd<0.5
    ]):
        (r_fe8, cnt, r9470, r91d0, it_ids, act_p, rtti60, r118, g_init, has68, r_ead0, spd, new_xy) = cfg
        mem = {
            fo + 0x230: u32(99),
            fo + 0x18e0c: u32(cnt),
            fo + 0x13df8: u32(42) + u32(43),
            # Seed slot 0..3 flags to exercise all post-loop cleanup branches!
            fo + 0x13af8 + 0 * 0x20 + 0x18: u8(0x02),          # bit0=0 -> clears bit1
            fo + 0x13af8 + 1 * 0x20 + 0x18: u8(0x05),          # bit0=1, bit2=1 -> clears bit2
            fo + 0x13af8 + 2 * 0x20 + 0x08: i32(1) + i32(2),
            fo + 0x13af8 + 2 * 0x20 + 0x10: u32(42) + f32(spd),
            fo + 0x13af8 + 2 * 0x20 + 0x18: u8(0x11),          # bit0=1, bit2=0, bit1=0, bit4=1
            fo + 0x13af8 + 3 * 0x20 + 0x18: u8(0x03),          # bit0=1, bit1=1 -> kept
            0x042d26d8: u64(g1_va),
            0x042d26e0: u64(r1_va),
            0x042e23d8: u64(g2_va),
            0x042e23e0: u64(tbl_e0),
            g1_va: u8(g_init), g2_va: u8(g_init),
            tbl_e0: u32(3) + u32(0) + u64(tbuf),
            tbuf: u32(1) + u32(0x14) + u32(2),
            act_o + 0x60: u64(p60_o),
            act_o + 0x68: u64(p68_o if has68 else 0),
            p60_o: u64(p60_vt), p60_vt + 0x10: u64(V_P60_10),
            p60_o + 0x4430: u64(sub_vt), sub_vt + 0x118: u64(V_SUB118),
            p68_o + 0x278: f32(10.0) + f32(3.5) + f32(20.0),
            p68_o + 0x2dc: f32(spd),
        }
        it_pos = {}
        def _ga(ctx, pc):
            va = ctx.get_x(0); b = ctx.rd(va, 1)[0]
            ctx.log.append(("ga", va, b)); ctx.set_x(0, 0 if (b & 1) else 1)
        def _gr(ctx, pc):
            va = ctx.get_x(0); ctx.log.append(("gr", va)); ctx.wr(va, u8(1))
        def _s_fef0(ctx, pc, ap=act_p):
            ctx.log.append(("fef0", struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]))
            ctx.wr(ctx.get_x(0), u64(ap) + u8(1 if ap else 0) + u8(1) + u8(1 if ap else 0))
        def _s_6950(ctx, pc, arr=it_ids):
            k = it_pos.get(id(ctx.log), 0)
            ctx.set_x(0, 1 if k < len(arr) else 0)
        def _s_66f0(ctx, pc, arr=it_ids):
            k = it_pos.get(id(ctx.log), 0)
            ctx.set_x(0, arr[k])
        def _s_6810(ctx, pc):
            it_pos[id(ctx.log)] = it_pos.get(id(ctx.log), 0) + 1
        def _s_b3a0(ctx, pc):
            ctx.wr(ctx.get_x(0), ctx.rd(ctx.get_x(1), 16))
        def _s_b280(ctx, pc, xy=new_xy):
            ctx.wr(ctx.get_x(0) + 8, i32(xy[0]) + i32(xy[1]))
        def _s_b400(ctx, pc):
            ctx.wr(ctx.get_x(0) + 8, ctx.rd(ctx.get_x(1) + 8, 8))
        stubs = {
            0x01fe8ab0: lambda ctx, pc, r=r_fe8: ctx.set_x(0, r),
            0x014a9470: lambda ctx, pc, r=r9470: ctx.set_x(0, r & 0xFFFFFFFF),
            0x014a91d0: lambda ctx, pc, r=r91d0: ctx.set_x(0, r & 0xFFFFFFFF),
            0x01e66a20: lambda ctx, pc: ctx.wr(ctx.get_x(8), b"\x11" * 12),
            0x01e66a40: lambda ctx, pc: ctx.wr(ctx.get_x(8), b"\x22" * 12),
            0x01da3fc0: lambda ctx, pc: ctx.wr(ctx.get_x(0), ctx.rd(ctx.get_x(1), 4)),
            0x01e66950: _s_6950,
            0x01e666f0: _s_66f0,
            0x01e66810: _s_6810,
            0x0103fef0: _s_fef0,
            0x0320e3e0: _ga,
            0x0320e3f0: _gr,
            0x014aaf40: lambda ctx, pc: ctx.log.append(("af40", ctx.get_x(0))),
            V_P60_10:   lambda ctx, pc, r=rtti60: (ctx.log.append(("p60_10",)), ctx.set_x(0, r)),
            V_SUB118:   lambda ctx, pc, r=r118: (ctx.log.append(("sub118", struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0])), ctx.set_x(0, r)),
            0x0152b3a0: _s_b3a0,
            0x0152b280: _s_b280,
            0x014bb640: lambda ctx, pc: ctx.log.append(("b640",)),
            0x0152b400: _s_b400,
            0x01a0ead0: lambda ctx, pc, r=r_ead0: (ctx.log.append(("ead0",)), ctx.set_x(0, r)),
            0x014a5700: lambda ctx, pc: ctx.log.append(("5700", ctx.get_x(2) & 0xFF, ctx.get_s_bits(0), ctx.get_s_bits(1))),
            0x014aa070: lambda ctx, pc: ctx.log.append(("a070", ctx.get_x(1))),
            0x0152b3e0: lambda ctx, pc: ctx.log.append(("b3e0",)),
        }
        h.run_both(
            0x0149e8b0, x_in={0: fo}, mem_init=mem,
            check_ranges=[(fo + 0x13af8, 4 * 0x20), (g1_va, 1), (g2_va, 1)],
            stubs=stubs, label=f"0149e8b0_{ci}",
        )

    # 6.3b (Task 6c): 0x0149ed60 FieldObjSubMgr::updateCameraFocus
    cm1 = HEAP_BASE + 0x0A000
    cm2 = HEAP_BASE + 0x0A400
    cm_vt = HEAP_BASE + 0x0A800
    g_d70 = HEAP_BASE + 0x0A900
    r_d78 = HEAP_BASE + 0x0A910
    g_dd8 = HEAP_BASE + 0x0A920
    r_de0 = HEAP_BASE + 0x0A930
    V_CM20 = STUB_BASE + 0x120
    for ci, (r_fe8, o1, r1, cid, o2, r2, g_init, r_7660) in enumerate([
        (1, cm1, 1, 55, cm2, 1, 1, 1),  # fe8==1 early exit -> 0
        (0, 0,   1, 55, cm2, 1, 1, 1),  # o1==0 -> 0
        (0, cm1, 0, 55, cm2, 1, 1, 1),  # o1 RTTI fail -> 0
        (0, cm1, 1,  0, cm2, 1, 1, 1),  # cam_id==0 -> 0
        (0, cm1, 1, 55, 0,   1, 1, 1),  # o2==0 -> 0
        (0, cm1, 1, 55, cm2, 0, 1, 1),  # o2 RTTI fail -> 0
        (0, cm1, 1, 55, cm2, 1, 0, 1),  # full hit + uninit guards -> 1
        (0, cm1, 1, 55, cm2, 1, 1, 0),  # full hit, 7660==0 -> 0
    ]):
        mem = {
            fo + 0x230: u32(77),
            0x042d1d70: u64(g_d70), 0x042d1d78: u64(r_d78),
            0x042d1dd8: u64(g_dd8), 0x042d1de0: u64(r_de0),
            g_d70: u8(g_init), g_dd8: u8(g_init),
            cm1: u64(cm_vt), cm2: u64(cm_vt), cm_vt + 0x20: u64(V_CM20),
            cm2 + 0x2a8: f32(1.0) + f32(2.0) + f32(3.0),
        }
        fef_c = {}
        def _s_fef(ctx, pc, a1=o1, a2=o2):
            k = fef_c.get(id(ctx.log), 0)
            fef_c[id(ctx.log)] = k + 1
            o = a1 if k == 0 else a2
            ctx.log.append(("fef0", k))
            ctx.wr(ctx.get_x(0), u64(o) + u8(1 if o else 0) + u8(1) + u8(1 if o else 0))
        def _s_cm20(ctx, pc, ok1=r1, ok2=r2):
            o = ctx.get_x(0)
            ctx.log.append(("cm20", o == cm1))
            ctx.set_x(0, ok1 if o == cm1 else ok2)
        def _ga2(ctx, pc):
            va = ctx.get_x(0); b = ctx.rd(va, 1)[0]
            ctx.log.append(("ga", va, b)); ctx.set_x(0, 0 if (b & 1) else 1)
        def _gr2(ctx, pc):
            va = ctx.get_x(0); ctx.log.append(("gr", va)); ctx.wr(va, u8(1))
        stubs = {
            0x01fe8ab0: lambda ctx, pc, r=r_fe8: ctx.set_x(0, r),
            0x0103fef0: _s_fef,
            0x0320e3e0: _ga2,
            0x0320e3f0: _gr2,
            V_CM20:     _s_cm20,
            0x01133b10: lambda ctx, pc, c=cid: (ctx.log.append(("3b10",)), ctx.set_x(0, c)),
            0x014a7660: lambda ctx, pc, r=r_7660: (ctx.log.append(("7660", ctx.rd(ctx.get_x(1), 12))), ctx.set_x(0, r)),
        }
        h.run_both(
            0x0149ed60, x_in={0: fo}, mem_init=mem,
            check_ranges=[(g_d70, 1), (g_dd8, 1)],
            stubs=stubs, check_x0_w=True, label=f"0149ed60_{ci}",
        )

    # 6.3c (Task 6c): 0x0149ef40 FieldObjSubMgr::updateEntryEffects
    hide_slot = HEAP_BASE + 0x0AA00
    hide_obj  = HEAP_BASE + 0x0AA20
    df0_slot  = HEAP_BASE + 0x0AB00
    for ci, (cnt, hide_p, hide_b, r_8740) in enumerate([
        (0, 0, 0, 0),
        (3, 0, 0, 0),
        (3, hide_obj, 1, 1),
        (3, hide_obj, 0, 1),
        (3, hide_obj, 0, 0),
    ]):
        mem = {
            fo + 0x230: u32(55),
            fo + 0x18e08: i32(cnt),
            0x042d27d0: u64(hide_slot), hide_slot: u64(hide_p), hide_obj + 0xb4: u8(hide_b),
            0x042d0df0: u64(df0_slot), df0_slot: u64(0x06412340),
            fo + 0x278 + 0 * 0x50 + 0x44: u8(0x00),   # bit3=0 -> skip
            fo + 0x278 + 1 * 0x50 + 0x44: u8(0x08),   # bit3=1, bit7=0 -> 0x03929d6f
            fo + 0x278 + 2 * 0x50 + 0x44: u8(0x88),   # bit3=1, bit7=1 -> checks 0x01bc8740
        }
        stubs = {
            0x014d9c20: lambda ctx, pc: (ctx.log.append(("9c20", ctx.get_x(0) - fo)), ctx.set_x(0, 1)),
            0x01bc8740: lambda ctx, pc, r=r_8740: (ctx.log.append(("8740", ctx.get_x(0))), ctx.set_x(0, r)),
            0x014a5c70: lambda ctx, pc: ctx.log.append(("5c70", ctx.get_x(1) - fo, ctx.get_x(2), ctx.get_s_bits(0))),
        }
        h.run_both(0x0149ef40, x_in={0: fo}, mem_init=mem, stubs=stubs, label=f"0149ef40_{ci}")

    # 6.3d (Task 6c): 0x0149f040 FieldObjSubMgr::update8SoundEmitters
    fm_slot = HEAP_BASE + 0x0AC00
    fm_obj  = HEAP_BASE + 0x0AC20
    for ci, (r_fe8, fl27, m0, m2, m4, hide_b, r_1d20_mask, b7c_mask, r_ead0_mask) in enumerate([
        (0, 0x00, 0x00, 0x00, 0x00, 0, 0x00, 0x00, 0x00),  # fe8==0 early exit
        (1, 0x20, 0x03, 0x01, 0x02, 0, 0x00, 0x00, 0x00),  # bit5 forced stop on slot 0 (m2) & slot 1 (m4)
        (1, 0x00, 0x00, 0x03, 0x0C, 1, 0xFF, 0x00, 0xFF),  # hidden_fl=1, bit6=0 -> stops m2 (0,1) and m4 (2,3), sets bit6!
        (1, 0x40, 0x00, 0x03, 0x0C, 1, 0xFF, 0x00, 0xFF),  # hidden_fl=1, bit6=1 -> skips all
        (1, 0x00, 0x00, 0x05, 0x0A, 0, 0x0F, 0x03, 0x0F),  # active slots 0..3 (both b7c=1 & b7c=0 transitions) + inactive 4..7
        (1, 0x40, 0x00, 0xFF, 0xFF, 0, 0x00, 0x00, 0x00),  # all inactive -> stops both m2 & m4 on all 8 + clears bit6
    ]):
        mem = {
            0x042e23d0: u64(fl_va), fl_va: u16(fl27),
            0x042d27d0: u64(hide_slot), hide_slot: u64(hide_obj), hide_obj + 0xb4: u8(hide_b),
            0x042d0de8: u64(fm_slot), fm_slot: u64(fm_obj),
            fo + 0x18e14: u16(m0) + u16(m2) + u16(m4),
        }
        def _s_1d20(ctx, pc, dm=r_1d20_mask, bm=b7c_mask):
            idx = ctx.get_x(0) & 7
            ctx.wr(ctx.get_x(2), u8(1 if (bm & (1 << idx)) else 0))
            ctx.set_x(0, 1 if (dm & (1 << idx)) else 0)
        def _s_ead0_f(ctx, pc, em=r_ead0_mask):
            ctx.set_x(0, 1 if em else 0)
        def _s_b530(ctx, pc):
            ctx.wr(ctx.get_x(1), f32(11.0) + f32(0.0) + f32(22.0))
        def _s_57270(ctx, pc):
            ctx.set_s(0, 7.5)
        def _s_0090(ctx, pc):
            ctx.log.append(("0090", ctx.get_x(0) - fo))
            ctx.set_x(0, 0x06455500)
        def _s_5c10(ctx, pc):
            mtx = ctx.rd(ctx.get_x(5), 48)
            ctx.log.append(("5c10", ctx.get_x(0), ctx.get_x(4) & 0xFF, mtx))
        stubs = {
            0x01fe8ab0: lambda ctx, pc, r=r_fe8: ctx.set_x(0, r),
            0x0152b260: lambda ctx, pc: None,
            0x0152b340: lambda ctx, pc: None,
            0x0152b3e0: lambda ctx, pc: None,
            0x0152b530: _s_b530,
            0x01157270: _s_57270,
            0x02650090: _s_0090,
            0x02615c10: _s_5c10,
            0x014c1d20: _s_1d20,
            0x01a0ead0: _s_ead0_f,
            0x014a2ac0: lambda ctx, pc: ctx.log.append(("2ac0", ctx.get_x(2) & 0xFF, ctx.get_x(3) & 0xFF, ctx.get_x(4) & 0xFF)),
        }
        h.run_both(
            0x0149f040, x_in={0: fo}, mem_init=mem,
            check_ranges=[(fo + 0x18e14, 6), (fl_va, 2)],
            stubs=stubs, label=f"0149f040_{ci}",
        )

    # 6.4 & 6.5: 0x01954e00, 0x01954e10
    def _s_7e0(ctx, pc): ctx.log.append(("7e0", ctx.get_x(0))); ctx.set_x(0, 1)
    def _s_800(ctx, pc): ctx.log.append(("800", ctx.get_x(0))); ctx.set_x(0, 1)
    h.run_both(0x01954e00, x_in={0: 0x06401000}, stubs={0x0119d7e0: _s_7e0}, check_x0_w=True, label="01954e00_0")
    h.run_both(0x01954e10, x_in={0: 0x06401000}, stubs={0x0119d800: _s_800}, check_x0_w=True, label="01954e10_0")

    # 6.6: 0x01885b50
    ins = HEAP_BASE + 0x6000
    sub3d0 = HEAP_BASE + 0x6500
    for ci, (has3d0, clear_in_fb0, r_e00, r_e10, b432) in enumerate([
        (False, False, 0, 0, 0),
        (True,  True,  0, 0, 0),
        (True,  False, 0, 0, 0),
        (True,  False, 1, 0, 0),
        (True,  False, 1, 1, 1),
        (True,  False, 1, 1, 0),
    ]):
        mem = {ins + 0x3d0: u64(sub3d0 if has3d0 else 0), ins + 0x432: u8(b432)}
        def _s_9090(ctx, pc): ctx.log.append(("9090", ctx.get_x(0)))
        def _s_4fb0(ctx, pc, _cl=clear_in_fb0):
            ctx.log.append(("4fb0", ctx.get_x(0)))
            if _cl:
                ctx.wr(ins + 0x3d0, u64(0))
        def _s_e00(ctx, pc, _r=r_e00): ctx.log.append(("e00", ctx.get_x(0))); ctx.set_x(0, _r)
        def _s_e10(ctx, pc, _r=r_e10): ctx.log.append(("e10", ctx.get_x(0))); ctx.set_x(0, _r)
        def _s_e80(ctx, pc): ctx.log.append(("e80", ctx.get_x(0)))
        h.run_both(
            0x01885b50, x_in={0: ins}, mem_init=mem,
            stubs={0x018d9090: _s_9090, 0x01884fb0: _s_4fb0,
                   0x01954e00: _s_e00, 0x01954e10: _s_e10, 0x01954e80: _s_e80},
            label=f"01885b50_{ci}",
        )
    print(f"  PASS Group 6 (nongrp FieldObj / Insect P2/P3, 6 PCs)")


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert main_nso.exists(), f"main NSO not found at {main_nso}"

    with tempfile.TemporaryDirectory(prefix="acnh_t47_") as td:
        lib = compile_host_lib(Path(td))
        n = lib.test_t47_count()
        pcs = [lib.test_t47_pc(i) for i in range(n)]
        print(f"Loaded t47_p23_as_k: {n} registered PCs")
        assert len(pcs) == len(set(pcs)), "Duplicate PC in g_t47_p23_as_k_table!"

        h = Harness(main_nso, lib)
        test_group1_as_pack(h)
        test_group2_aal_pack(h)
        test_group3_scene_chain(h)
        test_group4_task_chain(h)
        test_group5_player_p23(h)
        test_group6_fieldobj_insect(h)

        missing = h.table_pcs - h.tested_pcs
        assert not missing, f"Untested registered PCs: {[hex(x) for x in sorted(missing)]}"
        print(f"\nALL {h.passed} / {h.passed} UNICORN ARM64 DIFFERENTIAL VECTORS PASSED ({len(h.tested_pcs)}/{n} PCs, 0-ULP)!")


if __name__ == "__main__":
    main()
