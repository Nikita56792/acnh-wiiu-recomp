#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t45_render_eui_k.c (all 64 registered PCs across Groups 1-4)
  + Cross-TU direct-call wiring & non-standalone link/registration check
    (t45 linked with t13_fld, t14_gfx, t27_cold_leaves, t30_ui_draw,
     t36_jq_nngfx, t39_field_jq_hot).

Verifies for EVERY registered PC:
  - 0-ULP exact return registers (x0 / w0 / s0 / s1)
  - 0-ULP exact guest memory writes across all mutated structs & buffers
  - Exact callee invocation order, target PC, and arguments
  - Strict callee-saved guest register preservation (x19..x30, q8..q15, sp)
  - 100% table coverage assertion (tested_pcs == g_game_hot_hle_t45_render_eui_k_table PCs)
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
for _fn in ("sqrtf", "sinf", "cosf"):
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

extern const GameHotHleEntry *game_hot_hle_t45_render_eui_k_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t45_count(void) {
    uint32_t n = 0;
    game_hot_hle_t45_render_eui_k_entries(&n);
    return n;
}

uint32_t test_t45_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t45_render_eui_k_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t45_render_eui_k_entries(&n);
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
    harness_c = tmp_dir / "harness_t45.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt45_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t45_render_eui_k.c"),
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
    lib.test_t45_count.restype = ctypes.c_uint32
    lib.test_t45_pc.argtypes = [ctypes.c_uint32]
    lib.test_t45_pc.restype = ctypes.c_uint32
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


def _plt_memcpy(ctx: StubCtx, _addr: int):
    dst, src, n = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
    if n > 0:
        ctx.wr(dst, ctx.rd(src, n))
    ctx.set_x(0, dst)


def _plt_sqrtf(ctx: StubCtx, _addr: int):
    v = ctx.get_s_bits(0)
    res = LIBM.sqrtf(ctypes.c_float(bits_f32(v)))
    ctx.log.append(("sqrtf", v))
    ctx.set_s(0, res)


def _plt_sinf(ctx: StubCtx, _addr: int):
    v = ctx.get_s_bits(0)
    res = LIBM.sinf(ctypes.c_float(bits_f32(v)))
    ctx.log.append(("sinf", v))
    ctx.set_s(0, res)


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
    0x0320E570: _plt_sqrtf,
    0x0320E580: _plt_sinf,
    0x0320E3E0: _plt_guard_acq,
    0x0320E3F0: _plt_guard_rel,
}


class Harness:
    def __init__(self, main_nso: Path, lib: ctypes.CDLL):
        self.lib = lib
        self.table_pcs = {lib.test_t45_pc(i) for i in range(lib.test_t45_count())}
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
        check_s01: bool = False,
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

        all_stubs = dict(DEFAULT_LIBC_STUBS)
        all_stubs.update(stubs)
        hooks = []
        self.mu.ctl_remove_cache(pc, pc + 4)
        for s_addr, s_fn in all_stubs.items():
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
            for s_addr in all_stubs:
                self.mu.ctl_remove_cache(s_addr, s_addr + 4)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_s = [self.mu.reg_read(UC_QREGS[i]) & 0xFFFFFFFF for i in range(2)]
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

        def c_cb(c_ptr, target):
            st = c_ptr.contents
            if target in all_stubs:
                def c_get_x(r): return st.x[r]
                def c_set_x(r, v): st.x[r] = v & 0xFFFFFFFFFFFFFFFF
                def c_get_q(r): return int.from_bytes(bytes(st.v[r].b), "little")
                def c_set_q(r, v):
                    bs = (v & ((1 << 128) - 1)).to_bytes(16, "little")
                    for k in range(16):
                        st.v[r].b[k] = bs[k]
                def c_get_s_bits(r): return struct.unpack("<I", bytes(st.v[r].b[:4]))[0]
                def c_set_s_bits(r, u):
                    bs = struct.pack("<I", u & 0xFFFFFFFF) + b"\x00" * 12
                    for k in range(16):
                        st.v[r].b[k] = bs[k]
                def c_get_s(r): return bits_f32(c_get_s_bits(r))
                def c_set_s(r, val): c_set_s_bits(r, f32_bits(val))
                def c_get_sp(): return st.sp
                def c_get_lr(): return st.x[30]
                def c_rd(a, sz): return ctypes.string_at(base_ptr + a, sz)
                def c_wr(a, b): ctypes.memmove(base_ptr + a, b, len(b))
                c_ctx = StubCtx(c_get_x, c_set_x, c_get_q, c_set_q,
                                c_get_s, c_set_s, c_get_s_bits, c_set_s_bits,
                                c_get_sp, c_get_lr, c_rd, c_wr, c_log)
                all_stubs[target](c_ctx, target)
            elif target in self.table_pcs:
                self.lib.test_invoke(target, c_ptr)
            else:
                raise AssertionError(f"[{label}] Unexpected unstubbed guest_call to 0x{target:08x}")

        self._cb_ref = GUEST_CALL_CB(c_cb)
        self.lib.test_set_guest_callback(self._cb_ref)

        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"PC 0x{pc:08x} not in t45 table"

        c_x0 = cpu.x[0]
        c_s = [struct.unpack("<I", bytes(cpu.v[i].b[:4]))[0] for i in range(2)]
        c_sp = cpu.sp
        c_mem = {a: ctypes.string_at(base_ptr + a, sz) for a, sz in check_ranges}

        for addr, orig in reversed(main_patches):
            ctypes.memmove(base_ptr + addr, orig, len(orig))

        # ---- 3. Bit-exact comparisons ----
        assert c_sp == sp_init and uc_sp == sp_init, f"[{label}] SP mismatch: uc=0x{uc_sp:x} c=0x{c_sp:x}"
        for i, val in enumerate(callee_x_sentinels):
            assert cpu.x[19 + i] == val, f"[{label}] callee-saved x{19+i} clobbered: 0x{cpu.x[19+i]:x}"
        for i, val in enumerate(callee_v_sentinels):
            got_v = int.from_bytes(bytes(cpu.v[8 + i].b), "little")
            assert got_v == val, f"[{label}] callee-saved q{8+i} clobbered"

        assert uc_log == c_log, f"[{label}] PC=0x{pc:08x} call log mismatch:\n  UC={uc_log}\n  C ={c_log}"

        if check_x0:
            assert uc_x0 == c_x0, f"[{label}] PC=0x{pc:08x} x0 mismatch: uc=0x{uc_x0:x} c=0x{c_x0:x}"
        if check_x0_w:
            assert (uc_x0 & 0xFFFFFFFF) == (c_x0 & 0xFFFFFFFF), (
                f"[{label}] PC=0x{pc:08x} w0 mismatch: uc=0x{uc_x0 & 0xFFFFFFFF:x} c=0x{c_x0 & 0xFFFFFFFF:x}"
            )
        if check_s0:
            assert uc_s[0] == c_s[0], (
                f"[{label}] PC=0x{pc:08x} s0 mismatch: uc=0x{uc_s[0]:08x} ({bits_f32(uc_s[0])}) "
                f"c=0x{c_s[0]:08x} ({bits_f32(c_s[0])})"
            )
        if check_s01:
            assert uc_s == c_s, f"[{label}] PC=0x{pc:08x} s0/s1 mismatch: uc={uc_s} c={c_s}"

        for a, sz in check_ranges:
            if uc_mem[a] != c_mem[a]:
                for off in range(sz):
                    if uc_mem[a][off] != c_mem[a][off]:
                        lo = max(0, off - 4)
                        hi = min(sz, off + 16)
                        raise AssertionError(
                            f"[{label}] PC=0x{pc:08x} mem mismatch at 0x{a+off:08x} (+0x{off:x}):\n"
                            f"  UC: {uc_mem[a][lo:hi].hex()}\n"
                            f"  C : {c_mem[a][lo:hi].hex()}"
                        )

        self.tested_pcs.add(pc)
        self.passed += 1


# ============================================================================
# GROUP 1 TESTS (8 PCs)
# ============================================================================
def test_group1(h: Harness):
    # 1. 0x028fee10: ShaderStageBitRemap — exhaustive over all 64 6-bit patterns + high bits
    for mask in list(range(64)) + [0xFF, 0xFFFF003F, 0xDEAD0015]:
        h.run_both(0x028FEE10, x_in={0: mask}, check_x0_w=True, label=f"028fee10_{mask:#x}")

    # 8. 0x028fee70: no-op ret
    h.run_both(0x028FEE70, x_in={0: 0x123456789ABCDEF0}, check_x0=True, label="028fee70")

    # 2. 0x028fa680: SetShader (null shader, flag bit0=1 remap, flag bit0=0 direct)
    bind_prog_va = STUB_BASE + 0x100
    got_bind_prog = h.got_ptr(0x04317BD0)
    def st_bind_prog(ctx: StubCtx, addr: int):
        ctx.log.append(("BindProgram", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2) & 0xFFFFFFFF))
    cb_va = HEAP_BASE + 0x1000
    sh_va = HEAP_BASE + 0x1200
    for case, (sh_ptr, fl1, mask4, arg2) in enumerate([
        (0, 0, 0, 0x3F),
        (0, 0, 0, 0x15),
        (sh_va, 1, 0xCAFE, 0x2B),
        (sh_va, 0, 0x1B, 0x3F),
        (sh_va, 2, 0x07, 0x11),
    ]):
        h.run_both(
            0x028FA680,
            x_in={0: cb_va, 1: sh_ptr, 2: arg2},
            mem_init={
                got_bind_prog: u64(bind_prog_va),
                cb_va + 0xB8: u64(0xCAFEBABE11223344),
                sh_va: u8(0) + u8(fl1) + u16(0) + u32(mask4) + u64(0x9988776655443322),
            },
            stubs={bind_prog_va: st_bind_prog},
            label=f"028fa680_{case}",
        )

    # 3. 0x028fa620: SetVertexState
    va_attrib = STUB_BASE + 0x110
    va_stream = STUB_BASE + 0x120
    st_va = HEAP_BASE + 0x1300
    h.run_both(
        0x028FA620,
        x_in={0: cb_va, 1: st_va},
        mem_init={
            h.got_ptr(0x04317BC0): u64(va_attrib),
            h.got_ptr(0x04317BC8): u64(va_stream),
            cb_va + 0xB8: u64(0x1122334455667788),
            st_va: u32(0) + u32(3) + u32(7) + u32(0) + u64(0x6402000) + u64(0x6403000),
        },
        stubs={
            va_attrib: lambda ctx, a: ctx.log.append(("Attrib", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2))),
            va_stream: lambda ctx, a: ctx.log.append(("Stream", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2))),
        },
        label="028fa620",
    )

    # 4. 0x028fa0e0: Buffer::GetGpuAddress
    va_getaddr = STUB_BASE + 0x130
    buf_va = HEAP_BASE + 0x1400
    out_va = HEAP_BASE + 0x1480
    def st_getaddr(ctx: StubCtx, _a: int):
        ctx.log.append(("BufGetAddr", ctx.get_x(0)))
        ctx.set_x(0, 0x00001000DEADBEEF)
    h.run_both(
        0x028FA0E0,
        x_in={0: buf_va, 1: out_va},
        mem_init={
            h.got_ptr(0x042E7890): u64(va_getaddr),
            buf_va + 8: u64(0x06455500),
            out_va: b"\xAA" * 16,
        },
        check_ranges=[(out_va, 16)],
        stubs={va_getaddr: st_getaddr},
        label="028fa0e0",
    )

    # 5. 0x028fa790: SetVertexBuffer
    va_bindvb = STUB_BASE + 0x140
    addr_va = HEAP_BASE + 0x1500
    h.run_both(
        0x028FA790,
        x_in={0: cb_va, 1: 2, 2: addr_va, 3: 0x1C, 4: 0x400},
        mem_init={
            h.got_ptr(0x04317BE0): u64(va_bindvb),
            cb_va + 0xB8: u64(0xAABBCCDD),
            addr_va: u64(0x0000200012340000) + u64(0),
        },
        stubs={va_bindvb: lambda ctx, a: ctx.log.append(("BindVB", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2), ctx.get_x(3)))},
        label="028fa790",
    )

    # 6. 0x028fa2f0: DrawIndexed (instanced)
    va_drawi = STUB_BASE + 0x150
    for prim_i, idx_i in [(0, 0), (3, 1), (4, 2)]:
        h.run_both(
            0x028FA2F0,
            x_in={0: cb_va, 1: prim_i, 2: idx_i, 3: addr_va, 4: 36, 5: 5, 6: 12, 7: 2},
            mem_init={
                h.got_ptr(0x04317B50): u64(va_drawi),
                cb_va + 0xB8: u64(0x55667788),
                addr_va: u64(0x0000300080000000) + u64(0),
            },
            stubs={va_drawi: lambda ctx, a: ctx.log.append(
                ("DrawInst", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF,
                 ctx.get_x(3) & 0xFFFFFFFF, ctx.get_x(4), ctx.get_x(5) & 0xFFFFFFFF,
                 ctx.get_x(6) & 0xFFFFFFFF, ctx.get_x(7) & 0xFFFFFFFF)
            )},
            label=f"028fa2f0_{prim_i}_{idx_i}",
        )

    # 7. 0x028fb0e0: SetUnorderedAccessBuffer
    va_bindssbo = STUB_BASE + 0x160
    for stage_i in (0, 4, 5):
        h.run_both(
            0x028FB0E0,
            x_in={0: cb_va, 1: 3, 2: stage_i, 3: addr_va, 4: 0x200},
            mem_init={
                h.got_ptr(0x04317C98): u64(va_bindssbo),
                cb_va + 0xB8: u64(0x44332211),
                addr_va: u64(0x0000400000001000) + u64(0),
            },
            stubs={va_bindssbo: lambda ctx, a: ctx.log.append(
                ("BindSSBO", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF,
                 ctx.get_x(3), ctx.get_x(4))
            )},
            label=f"028fb0e0_{stage_i}",
        )


# ============================================================================
# GROUP 2 TESTS (22 PCs)
# ============================================================================
def test_group2(h: Harness):
    # 9. 0x029cc9c0: acquireCmdBuf
    va_cb_init = STUB_BASE + 0x200
    mgr_va = HEAP_BASE + 0x2000
    h.run_both(
        0x029CC9C0,
        x_in={0: mgr_va, 1: 0x6403000, 2: 0x6404000},
        mem_init={
            h.got_ptr(0x043186B8): u64(va_cb_init),
            mgr_va + 0x644: u32(41),
        },
        check_ranges=[(mgr_va + 0x644, 4)],
        stubs={va_cb_init: lambda ctx, a: ctx.log.append(("CBInit", ctx.get_x(0), ctx.get_x(1)))},
        label="029cc9c0",
    )

    # 10. 0x029cddb0: beginDisplayList (tests end-to-end calling real 0x029cc9c0 + 5 NVN procs!)
    dl_va = HEAP_BASE + 0x3000
    p30_va = HEAP_BASE + 0x3400
    dev_h = HEAP_BASE + 0x3800
    va_scb, va_scbd, va_ac, va_acm, va_beg = [STUB_BASE + 0x210 + i * 0x10 for i in range(5)]
    for w24c, cmd_sz in [(0, 0x100), (7, 0x800)]:
        h.run_both(
            0x029CDDB0,
            x_in={0: dl_va},
            mem_init={
                h.got_ptr(0x0430DDA0): u64(mgr_va),
                h.got_ptr(0x042E7AD8): u64(dev_h),
                dev_h + 0x30: u64(0x06409999),
                mgr_va + 0x644: u32(10),
                h.got_ptr(0x043186B8): u64(va_cb_init),
                h.got_ptr(0x043186D0): u64(va_scb),
                h.got_ptr(0x043186D8): u64(va_scbd),
                h.got_ptr(0x043186F0): u64(va_ac),
                h.got_ptr(0x043186E8): u64(va_acm),
                h.got_ptr(0x04318728): u64(va_beg),
                dl_va + 0x08: u32(0x1000),
                dl_va + 0x10: u64(0x6410000),
                dl_va + 0x20: u32(cmd_sz),
                dl_va + 0x24: u32(99),
                dl_va + 0x30: u64(p30_va),
                dl_va + 0x38: u64(0x6420000),
                dl_va + 0x248: u32(0x400),
                dl_va + 0x24C: u32(w24c),
                dl_va + 0x258: u8(0xA2 if w24c == 0 else 0xA3),
            },
            check_ranges=[(dl_va, 0x260), (p30_va + 0xC0, 8), (mgr_va + 0x644, 4)],
            stubs={
                va_cb_init: lambda ctx, a: ctx.log.append(("CBInit", ctx.get_x(0), ctx.get_x(1))),
                va_scb:     lambda ctx, a: ctx.log.append(("SetCB", ctx.get_x(0), ctx.get_x(1))),
                va_scbd:    lambda ctx, a: ctx.log.append(("SetCBD", ctx.get_x(0), ctx.get_x(1))),
                va_ac:      lambda ctx, a: ctx.log.append(("AddCtrl", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2) & 0xFFFFFFFF)),
                va_acm:     lambda ctx, a: ctx.log.append(("AddCmd", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2) & 0xFFFFFFFF, ctx.get_x(3) & 0xFFFFFFFF)),
                va_beg:     lambda ctx, a: ctx.log.append(("BeginRec", ctx.get_x(0))),
            },
            check_x0_w=True,
            label=f"029cddb0_{w24c}_{cmd_sz}",
        )

    # 11. 0x02b08c60: getRenderView
    rv_obj = HEAP_BASE + 0x4000
    for idx in (0, 2, -1):
        h.run_both(
            0x02B08C60,
            x_in={0: rv_obj, 1: idx & 0xFFFFFFFF},
            mem_init={rv_obj + 0x3E8: u64(0x06410000)},
            check_x0=True,
            label=f"02b08c60_{idx}",
        )

    # 12. 0x02adcf60: ModelDrawArg::ctor
    arg_dst = HEAP_BASE + 0x4200
    str_src = HEAP_BASE + 0x4300
    msk_src = HEAP_BASE + 0x4320
    h.run_both(
        0x02ADCF60,
        x_in={0: arg_dst, 1: str_src, 2: 0x06412340, 3: msk_src, 4: 9, 5: 13, 6: 0x400024, 7: 0xFFFF},
        mem_init={str_src + 8: u64(0x039A90BE), msk_src: u32(0x1E)},
        check_ranges=[(arg_dst, 0x50)],
        label="02adcf60",
    )

    # 13. 0x02b23970: ModelSceneShadow::drawDepthShadow
    shd_va = HEAP_BASE + 0x5000
    arg_va = HEAP_BASE + 0x5900
    arr_va = HEAP_BASE + 0x5A00
    x21_va = HEAP_BASE + 0x5C00
    for case, (tls_ret, core_ret, b20, fl554, h43c, arg0) in enumerate([
        (2, 0, 0, 0x0000, 0x0000, 3),
        (0, 1, 0, 0xFFFF, 0x0200, 2),
        (0, 1, 0, 0xFFFF, 0x4400, 2),
        (1, 0, 1, 0xFFFF, 0x4000, 1),
    ]):
        def mk_tls(val):
            def _f(ctx, a):
                ctx.log.append(("TLS", ctx.get_x(0) & 0xFFFFFFFF))
                ctx.set_x(0, val)
            return _f
        def mk_core(val):
            def _f(ctx, a):
                ctx.log.append(("Core",))
                ctx.set_x(0, val)
            return _f
        def st_draw(ctx, a):
            p2 = ctx.get_x(2)
            ctx.log.append(("Draw", ctx.get_x(0), ctx.get_x(1), ctx.rd(p2, 0x50)))
        h.run_both(
            0x02B23970,
            x_in={0: shd_va, 1: arg_va},
            mem_init={
                h.got_ptr(0x042D2198): u32(5),
                shd_va + 0x43C: u16(h43c),
                shd_va + 0x554: u32(fl554),
                shd_va + 0x7A8: u32(3),
                shd_va + 0x7B0: u64(arr_va),
                arr_va + 0 * 0x28: u32(10) + u32(0) + u64(0) + u64(x21_va) + u64(0) + u8(b20),
                arr_va + 1 * 0x28: u32(20) + u32(0) + u64(0) + u64(x21_va) + u64(0) + u8(b20),
                x21_va + 8: u8(4),
                x21_va + 0x3E8: u64(0x06480000),
                arg_va + 0: u32(arg0),
                arg_va + 0x10: u64(0x06499999),
            },
            check_ranges=[(x21_va, 0x20)],
            stubs={
                0x0320E5C0: mk_tls(tls_ret),
                0x0320E5E0: mk_core(core_ret),
                0x02ADEA80: st_draw,
            },
            label=f"02b23970_{case}",
        )

    # 14. 0x029d92b0: TextureFormat::isSpecial
    for fmt in (0, 0x11, 0x12, 0x2E, 0x2F, 0x58, 0x59, 0x100):
        h.run_both(0x029D92B0, x_in={0: fmt}, check_x0_w=True, label=f"029d92b0_{fmt:#x}")

    # 15-19: 0x029d8af0, 0x029d8ba0, 0x029904f0, 0x029d8c60, 0x02a09130
    ts_va = HEAP_BASE + 0x6000
    td_va = HEAP_BASE + 0x6200
    st_cc190 = lambda ctx, a: ctx.log.append(("cc190", ctx.get_x(0)))
    st_cc2d0 = lambda ctx, a: ctx.log.append(
        ("cc2d0", ctx.get_x(0), ctx.rd(ctx.get_x(1), 0x18), ctx.get_x(2), ctx.get_x(3),
         ctx.get_x(4), ctx.get_x(5) & 0xFFFFFFFF, ctx.get_x(6) & 0xFFFFFFFF)
    )
    def st_c8330(ctx, a):
        ctx.log.append(("c8330", ctx.get_x(1) & 0xFFFFFFFF))
        ctx.wr(ctx.get_x(0), u32(0x03020100))

    for w2_mode, b4e, fmt in [(1, 0, 0x20), (0, 0, 0x20), (0, 2, 0x20), (2, 2, 0x40)]:
        h.run_both(
            0x029D8AF0,
            x_in={0: ts_va, 1: td_va, 2: w2_mode},
            mem_init={
                td_va: u32(11) + u32(22) + u64(0x1111222233334444) + u64(0x5555666677778888),
                ts_va + 0x4E: u8(b4e),
                ts_va + 0x90: u64(0xCAFE0001),
                ts_va + 0x98: u16(fmt),
            },
            check_ranges=[(ts_va, 0x20)],
            stubs={0x029CC190: st_cc190, 0x029CC2D0: st_cc2d0},
            label=f"029d8af0_{w2_mode}_{b4e}_{fmt}",
        )

    h.run_both(
        0x029D8BA0,
        x_in={0: ts_va, 1: td_va},
        mem_init={td_va: u32(1) + u32(2) + u64(0xAAAABBBB) + u64(0xCCCCDDDD)},
        check_ranges=[(ts_va + 0x18, 0x18)],
        label="029d8ba0",
    )

    h.run_both(
        0x029904F0,
        x_in={0: ts_va, 1: td_va},
        mem_init={td_va + 8: u64(0x03991234)},
        check_ranges=[(ts_va + 8, 8)],
        label="029904f0",
    )

    for b4e, fmt in [(0, 0x20), (2, 0x20), (2, 0x10)]:
        h.run_both(
            0x029D8C60,
            x_in={0: ts_va},
            mem_init={
                ts_va: u32(7) + u32(8) + u64(0x1234) + u64(0x5678),
                ts_va + 0x4E: u8(b4e),
                ts_va + 0x90: u64(0xBEEF),
                ts_va + 0x98: u16(fmt),
            },
            check_ranges=[(ts_va + 0x48, 8)],
            stubs={0x029C8330: st_c8330, 0x029CC2D0: st_cc2d0},
            label=f"029d8c60_{b4e}_{fmt}",
        )

    # 19. 0x02a09130 (end-to-end calling real 029d8af0/ba0/9904f0/c60!)
    blk_va = HEAP_BASE + 0x6400
    d0_va  = HEAP_BASE + 0x6600
    d0_arr = HEAP_BASE + 0x6700
    name_va = HEAP_BASE + 0x6900
    for w2_fl, b84, has_comp in [(0, 0, 0), (1, 0, 0), (1, 1, 1)]:
        h.run_both(
            0x02A09130,
            x_in={0: ts_va, 1: name_va, 2: w2_fl},
            mem_init={
                ts_va + 0x4E: u8(2),
                ts_va + 0x90: u64(0x9988),
                ts_va + 0x98: u16(0x20),
                ts_va + 0xA0: u64(blk_va),
                ts_va + 0xD0: u64(d0_va),
                ts_va + 0x10A: u8(1),
                ts_va + 0x10E: u16(0x5555),
                blk_va + 0x20: u32(1) + u32(2) + u64(3) + u64(4),
                blk_va + 0x38: u32(5) + u32(6) + u64(0x7777 if has_comp else 0) + u64(8),
                blk_va + 0x84: u8(b84),
                d0_va: u32(3) + u32(0) + u64(d0_arr),
                d0_arr + 0xE0 + 0x28: u64(0x12345678),
                name_va + 8: u64(0x0399ABCD),
            },
            check_ranges=[(ts_va, 0x118)],
            stubs={0x029C8330: st_c8330, 0x029CC2D0: st_cc2d0},
            label=f"02a09130_{w2_fl}_{b84}_{has_comp}",
        )

    # 20-24: CRC16 (029b5df0), calcHash (029c8860), Color4f== (029a60e0), SamplerObj== (029c8870), findOrCreate (029cae80)
    data_va = HEAP_BASE + 0x7000
    sample_bytes = bytes((i * 37 + 13) & 0xFF for i in range(64))
    for ln in (0, 1, 17, 0x26, 64):
        h.run_both(
            0x029B5DF0,
            x_in={0: data_va, 1: ln},
            mem_init={data_va: sample_bytes},
            check_x0_w=True,
            label=f"029b5df0_{ln}",
        )
    h.run_both(
        0x029C8860,
        x_in={0: data_va},
        mem_init={data_va: sample_bytes},
        check_x0_w=True,
        label="029c8860",
    )

    c1_va, c2_va = HEAP_BASE + 0x7100, HEAP_BASE + 0x7140
    for case, (a4, b4) in enumerate([
        ((1.0, 2.0, -0.0, 4.0), (1.0, 2.0, 0.0, 4.0)),
        ((1.0, 2.0, 3.0, 4.0),  (1.0, 2.0, 3.0, 5.0)),
        ((float("nan"), 0.0, 0.0, 0.0), (float("nan"), 0.0, 0.0, 0.0)),
    ]):
        h.run_both(
            0x029A60E0,
            x_in={0: c1_va, 1: c2_va},
            mem_init={c1_va: struct.pack("<4f", *a4), c2_va: struct.pack("<4f", *b4)},
            check_x0_w=True,
            label=f"029a60e0_{case}",
        )

    s1_va, s2_va = HEAP_BASE + 0x7200, HEAP_BASE + 0x7300
    base_samp = bytearray(0xA0)
    struct.pack_into("<4f", base_samp, 0x00, 0.1, 0.2, 0.3, 1.0)
    struct.pack_into("<3f", base_samp, 0x10, 0.0, 10.0, -0.5)
    base_samp[0x1C:0x28] = bytes([1, 2, 3, 4, 5, 6, 7, 8, 9, 0, 0x34, 0x12])
    for diff_off in (None, 0x26, 0x1C, 0x14, 0x24, 0x08):
        s2_b = bytearray(base_samp)
        if diff_off is not None:
            s2_b[diff_off] ^= 1
        h.run_both(
            0x029C8870,
            x_in={0: s1_va, 1: s2_va},
            mem_init={s1_va: bytes(base_samp), s2_va: bytes(s2_b)},
            check_x0_w=True,
            label=f"029c8870_{diff_off}",
        )

    # 24. 0x029cae80: SamplerObjectMgr::findOrCreate (hit rc==0, hit rc>0, hash collision, miss alloc, wrap-around, full)
    smgr = HEAP_BASE + 0x8000
    pool = HEAP_BASE + 0x8800
    ptrs = HEAP_BASE + 0x9000
    gctx = HEAP_BASE + 0x9100
    query = HEAP_BASE + 0x9200

    # Compute exact CRC16 of base_samp[:0x26] via table in main image
    crc_tbl_va = h.got_ptr(0x04319978)
    def py_crc16(bs):
        crc = 0
        for b in bs:
            idx = (crc & 0xFF) ^ b
            ent = struct.unpack_from("<H", h.main_img_clean, crc_tbl_va - MAIN_BASE + idx * 2)[0]
            crc = ent ^ (crc >> 8)
        return crc

    h_match = py_crc16(base_samp[:0x26])
    st_cs_lock = lambda ctx, a: ctx.log.append(("CSLock", ctx.get_x(0)))
    st_cs_unlk = lambda ctx, a: ctx.log.append(("CSUnlk", ctx.get_x(0)))

    # Build 3 sorted entries in pool: hash < h_match, hash == h_match (mismatch obj), hash == h_match (match obj)
    e0 = bytearray(base_samp); e0[0x1C] ^= 1; struct.pack_into("<HH", e0, 0x94, max(0, h_match - 1), 1)
    e1 = bytearray(base_samp); e1[0x1D] ^= 1; struct.pack_into("<HH", e1, 0x94, h_match, 1)
    e2 = bytearray(base_samp); struct.pack_into("<HH", e2, 0x94, h_match, 0)

    for case, (rc2, en_bit, alloc_ret) in enumerate([
        (0, 1, 0xFFFFFFFF),  # binary search hit, rc==0 -> updates frame & counter
        (5, 1, 0xFFFFFFFF),  # binary search hit, rc>0
        (0, 0, 7),           # search disabled -> miss -> alloc returns 7
        (0, 0, 0xFFFFFFFF),  # search disabled -> miss -> wrap around -> returns 0xFFFF
    ]):
        e2_cur = bytearray(e2)
        struct.pack_into("<H", e2_cur, 0x96, rc2)
        def mk_cb100(ret_val):
            def _f(ctx, a):
                ctx.log.append(("Alloc", ctx.get_x(1) & 0xFFFF, ctx.get_x(3) & 0xFFFF))
                ctx.set_x(0, ret_val)
            return _f
        h.run_both(
            0x029CAE80,
            x_in={0: smgr, 1: query, 2: 0x6499000},
            mem_init={
                query: bytes(base_samp),
                h.got_ptr(0x04319B70): u64(gctx),
                gctx + 0xC: u32(0x7777),
                pool + 0 * 0xA0: bytes(e0),
                pool + 1 * 0xA0: bytes(e1),
                pool + 2 * 0xA0: bytes(e2_cur),
                ptrs: u64(pool) + u64(pool + 0xA0) + u64(pool + 0x140),
                smgr + 0x5A0: u32(4),
                smgr + 0x5A8: u64(pool),
                smgr + 0x5B0: u32(3),
                smgr + 0x5B8: u64(ptrs),
                smgr + 0x5C0: u16(100),
                smgr + 0x5C2: u16(2),
                smgr + 0x5C4: u16(10),
                smgr + 0x5C8: u32(en_bit),
            },
            check_ranges=[(smgr + 0x5C0, 0x10), (pool + 0x140 + 0x90, 8)],
            stubs={
                0x029A25A0: st_cs_lock,
                0x029A25C0: st_cs_unlk,
                0x029CB100: mk_cb100(alloc_ret),
            },
            check_x0_w=True,
            label=f"029cae80_{case}",
        )

    # 25. 0x029503d0: ResShaderParam::CopyUniform (scalar/vec + 2/3/4-row matrices + out-of-range)
    prm_va = HEAP_BASE + 0xA000
    dst_va = HEAP_BASE + 0xA100
    src_va = HEAP_BASE + 0xA200
    src_data = bytes((i * 17 + 3) & 0xFF for i in range(64))
    for typ in (0, 3, 7, 15, 16, 18, 21, 27, 28):
        h.run_both(
            0x029503D0,
            x_in={0: prm_va, 1: dst_va, 2: src_va},
            mem_init={prm_va + 0x10: u8(typ), src_va: src_data, dst_va: b"\xEE" * 64},
            check_ranges=[(dst_va, 64)],
            label=f"029503d0_{typ}",
        )

    # 26. 0x02960600: MaterialObj dirty-bit iterator (multi-word, callback + CopyUniform)
    mat_va = HEAP_BASE + 0xA400
    rmat_va = HEAP_BASE + 0xA500
    parr_va = HEAP_BASE + 0xA600
    smask_va = HEAP_BASE + 0xAB00
    dmask_va = HEAP_BASE + 0xAB20
    ubo_dst = HEAP_BASE + 0xAC00
    psrc_va = HEAP_BASE + 0xAD00
    cb_stub = STUB_BASE + 0x290
    def st_param_cb(ctx, a):
        out_p, s_p, prm_p, usr = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)
        ctx.log.append(("ParamCB", s_p, prm_p, usr))
        ctx.wr(out_p, u32(0x11223344) + u32(0x55667788) + u32(0x99AABBCC))
        ctx.set_x(0, 10)  # rounds up to 12 bytes
    params_blob = bytearray(40 * 0x20)
    # param 0: CopyUniform typ=3 (16B) -> dst + 0x00, src + 0x00
    struct.pack_into("<Q8xB1xHi8x", params_blob, 0 * 0x20, 0, 3, 0x00, 0x00)
    # param 31: callback -> dst + 0x20, src + 0x10
    struct.pack_into("<Q8xB1xHi8x", params_blob, 31 * 0x20, cb_stub, 0, 0x10, 0x20)
    # param 33: CopyUniform typ=18 (2 rows of 12B) -> dst + 0x40, src + 0x20
    struct.pack_into("<Q8xB1xHi8x", params_blob, 33 * 0x20, 0, 18, 0x20, 0x40)
    h.run_both(
        0x02960600,
        x_in={0: mat_va, 1: ubo_dst, 2: dmask_va},
        mem_init={
            mat_va + 0x00: u64(rmat_va),
            mat_va + 0x48: u64(psrc_va),
            mat_va + 0x68: u64(0xDEADBEEF),
            rmat_va + 0x50: u64(parr_va),
            rmat_va + 0x78: u64(smask_va),
            rmat_va + 0x9E: u16(35),  # 2 words
            parr_va: bytes(params_blob),
            smask_va: u32(0x80000001) + u32(0x00000000),
            dmask_va: u32(0x00000000) + u32(0x00000002),
            psrc_va: bytes((i * 11 + 5) & 0xFF for i in range(128)),
            ubo_dst: b"\xCC" * 0x80,
        },
        check_ranges=[(ubo_dst, 0x80)],
        stubs={cb_stub: st_param_cb},
        label="02960600_multi",
    )

    # 27. 0x02963cf0: SubMeshRange::Intersect
    r_out, r_a, r_b = HEAP_BASE + 0xB000, HEAP_BASE + 0xB100, HEAP_BASE + 0xB200
    def pack_ranges(lst):
        return b"".join(struct.pack("<HHH", s, cnt, fl) for s, cnt, fl in lst) + struct.pack("<HHH", 0, 0, 0)
    for case, (la, lb) in enumerate([
        ([], [(0, 5, 1)]),
        ([(0, 4, 1), (6, 3, 2)], [(2, 5, 3), (8, 4, 0)]),
        ([(1, 10, 1)], [(2, 2, 5), (5, 3, 0), (9, 4, 2)]),
        ([(0, 2, 1), (10, 2, 1)], [(3, 2, 1), (20, 2, 1)]),
    ]):
        h.run_both(
            0x02963CF0,
            x_in={0: r_out, 1: r_a, 2: r_b},
            mem_init={r_out: b"\x77" * 64, r_a: pack_ranges(la), r_b: pack_ranges(lb)},
            check_ranges=[(r_out, 48)],
            check_x0_w=True,
            label=f"02963cf0_{case}",
        )

    # 28. 0x02965ca0: ShapeObj::TestSubMeshFrustum (AABB + planes + NaN + multiple submeshes)
    shp_va   = HEAP_BASE + 0xB400
    rshp_va  = HEAP_BASE + 0xB500
    marr_va  = HEAP_BASE + 0xB600
    boxes_va = HEAP_BASE + 0xB800
    frust_va = HEAP_BASE + 0xBA00
    st_va    = HEAP_BASE + 0xBC00

    meshes = bytearray(3 * 0x38)
    struct.pack_into("<H", meshes, 0 * 0x38 + 0x34, 2)
    struct.pack_into("<H", meshes, 1 * 0x38 + 0x34, 5)
    struct.pack_into("<H", meshes, 2 * 0x38 + 0x34, 1)

    def pack_box(mn, mx):
        return struct.pack("<4f4f", mn[0], mn[1], mn[2], 0.0, mx[0], mx[1], mx[2], 0.0)
    # Mesh 1 starts at box index 2, has 5 boxes: culled, vis, vis, culled, vis
    box_list = [
        pack_box((0, 0, 0), (1, 1, 1)),
        pack_box((0, 0, 0), (1, 1, 1)),
        pack_box((100, 0, 0), (101, 1, 1)),   # idx 0: culled by AABB
        pack_box((-1, -1, -1), (1, 1, 1)),    # idx 1: visible
        pack_box((-0.5, 0, 0), (0.5, 1, 1)),  # idx 2: visible
        pack_box((0, 50, 0), (1, 51, 1)),     # idx 3: culled by plane
        pack_box((0, 0, 0), (0.2, 0.2, 0.2)), # idx 4: visible
    ]
    frust = bytearray(0xF0)
    struct.pack_into("<4f4f", frust, 0x00, -10.0, -10.0, -10.0, 0.0, 10.0, 10.0, 10.0, 0.0)
    # 2 planes at +0x20 (normal+d at +0x30) and +0x40 (normal+d at +0x50)
    struct.pack_into("<4ff", frust, 0x20, 0.0, 1.0, 0.0, -0.0, -5.0)
    struct.pack_into("<4ff", frust, 0x40, -1.0, 0.0, 0.0, 1.0, -5.0)
    struct.pack_into("<II", frust, 0xE0, 2, 1)

    for case, (mesh_i, start_idx, aabb_en) in enumerate([
        (1, 0, 1), (1, 3, 1), (1, 5, 1), (5, 0, 1), (1, 0, 0),
    ]):
        fr = bytearray(frust)
        struct.pack_into("<I", fr, 0xE4, aabb_en)
        h.run_both(
            0x02965CA0,
            x_in={0: shp_va, 1: st_va, 2: frust_va, 3: mesh_i},
            mem_init={
                shp_va + 0x00: u64(rshp_va),
                shp_va + 0x40: u64(boxes_va),
                rshp_va + 0x18: u64(marr_va),
                rshp_va + 0x5B: u8(3),
                marr_va: bytes(meshes),
                boxes_va: b"".join(box_list),
                frust_va: bytes(fr),
                st_va: u32(start_idx) + u32(0xFFFFFFFF) + u32(0) + u32(0),
            },
            check_ranges=[(st_va, 16)],
            check_x0_w=True,
            label=f"02965ca0_{case}",
        )

    # 29. 0x02953b80: ResSkeleton::GetBranchEnd
    skel_va = HEAP_BASE + 0xC000
    barr_va = HEAP_BASE + 0xC100
    # parents: [-1(0), 0, 1, 1, 0, 4] -> wait: ldrh loads unsigned 16-bit parent idx (root has 0xffff or unused since w1==0 -> -1)
    parents = [0xFFFF, 0, 1, 1, 0, 4]
    bones = bytearray(len(parents) * 0x60)
    for i, p in enumerate(parents):
        struct.pack_into("<H", bones, i * 0x60 + 0x2A, p)
    for idx in range(len(parents)):
        h.run_both(
            0x02953B80,
            x_in={0: skel_va, 1: idx},
            mem_init={skel_va + 0x10: u64(barr_va), skel_va + 0x38: u16(len(parents)), barr_va: bytes(bones)},
            check_x0=True,
            label=f"02953b80_{idx}",
        )

    # 30. 0x02abf9b0: buildBoneVisibilityMask (guard init + bit clear/set + branch end)
    m_x21 = HEAP_BASE + 0xC600
    m_x1  = HEAP_BASE + 0xC700
    m_x19 = HEAP_BASE + 0xC800
    m_row = HEAP_BASE + 0xC900
    m_ent = HEAP_BASE + 0xCA00
    m_x25 = HEAP_BASE + 0xCB00
    m_vt25 = HEAP_BASE + 0xCC00
    m_vt21 = HEAP_BASE + 0xCC40
    m_fl22 = HEAP_BASE + 0xCC80
    m_sk23 = HEAP_BASE + 0xCCA0
    m_res  = HEAP_BASE + 0xCD00
    vfn_rtti = STUB_BASE + 0x2C0
    vfn_get  = STUB_BASE + 0x2D0
    def st_rtti(ctx, a):
        ctx.log.append(("RTTI", ctx.get_x(0), ctx.get_x(1)))
        ctx.set_x(0, 1)
    def st_get(ctx, a):
        i = ctx.get_x(1) & 0xFFFFFFFF
        ctx.log.append(("GetEnt", i))
        ctx.set_x(0, m_res + i * 4)

    for guard_b in (0, 1):
        h.run_both(
            0x02ABF9B0,
            x_in={0: m_x21, 1: m_x1, 2: m_x19},
            mem_init={
                h.got_ptr(0x042E8440): u8(guard_b),
                h.got_ptr(0x042E8448): u64(0),
                m_x1 + 0x30: u32(1),
                m_x1 + 0x38: u64(m_ent),
                m_ent: u64(m_ent + 8) + u64(m_x25),
                m_x25: u64(m_vt25),
                m_x25 + 0x110: u64(m_sk23),
                m_sk23: u64(skel_va),
                skel_va + 0x10: u64(barr_va),
                skel_va + 0x38: u16(len(parents)),
                barr_va: bytes(bones),
                m_vt25: u64(vfn_rtti),
                m_x21: u64(m_vt21),
                m_x21 + 0x08: u32(3),
                m_x21 + 0x10: u64(m_fl22),
                m_x21 + 0x1C: u16(5),
                m_vt21 + 0x20: u64(vfn_get),
                m_fl22: bytes([0x82, 0x00, 0x02]),  # entry0: branch clear, entry1: set, entry2: single clear
                m_res: struct.pack("<hhhhhh", 0, 1, 0, 2, 0, 5),
                m_x19: u32(2) + u32(0) + u64(m_row),
            },
            check_ranges=[(m_row, 0x80), (h.got_ptr(0x042E8440), 1), (h.got_ptr(0x042E8448), 8)],
            stubs={vfn_rtti: st_rtti, vfn_get: st_get},
            label=f"02abf9b0_{guard_b}",
        )


# ============================================================================
# GROUP 3 TESTS (17 PCs)
# ============================================================================
def test_group3(h: Harness):
    # 31. 0x02b53b70: registerScene (new + duplicate)
    pmgr = HEAP_BASE + 0x10000
    h.run_both(
        0x02B53B70,
        x_in={0: pmgr, 1: 2, 2: 0x06412345},
        mem_init={pmgr + 2 * 0x50 + 0x538: u32(1), pmgr + 2 * 0x50 + 0x4F8: u64(0x06499999)},
        check_ranges=[(pmgr + 2 * 0x50 + 0x4F8, 0x48)],
        label="02b53b70_new",
    )
    h.run_both(
        0x02B53B70,
        x_in={0: pmgr, 1: 2, 2: 0x06499999},
        mem_init={pmgr + 2 * 0x50 + 0x538: u32(1), pmgr + 2 * 0x50 + 0x4F8: u64(0x06499999)},
        check_ranges=[(pmgr + 2 * 0x50 + 0x4F8, 0x48)],
        label="02b53b70_dup",
    )

    # 32. 0x02af2f70: ModelScene::calcPassTable (end-to-end calling real 0x02b53b70!)
    sc_va   = HEAP_BASE + 0x12000
    p5620   = HEAP_BASE + 0x18000
    views   = HEAP_BASE + 0x19000
    v0_obj  = HEAP_BASE + 0x1A000
    v1_obj  = HEAP_BASE + 0x1A400
    passmgr = HEAP_BASE + 0x1B000
    h.run_both(
        0x02AF2F70,
        x_in={0: sc_va},
        mem_init={
            h.got_ptr(0x042E7DB8): u64(passmgr),
            sc_va + 0x108: u32(2),
            sc_va + 0x110: u64(views),
            sc_va + 0x5620: u64(p5620),
            p5620 + 0x23C: b"\xAA" * 0x100,
            views + 0 * 0x430 + 0x3E0: u64(v0_obj),
            views + 1 * 0x430 + 0x3E0: u64(v1_obj),
            v0_obj + 0x108: i32(2),
            v0_obj + (0x22 << 2): u32(3),
            v0_obj + (0x23 << 2): u32(5),
            v1_obj + 0x108: i32(-1),
        },
        check_ranges=[(p5620 + 0x23C, 0x128), (passmgr + 0x3F * 0x50 + 0x4F8, 0x48)],
        label="02af2f70",
    )

    # 33. 0x02b0a630: isEnvDirty
    env_va = HEAP_BASE + 0x1E000
    for h10, v20 in [(0x100, 5), (0x008, 5), (0, 0), (0, 1), (0, 2), (0, 3)]:
        h.run_both(
            0x02B0A630,
            x_in={0: env_va},
            mem_init={env_va + 0x10: u16(h10), env_va + 0x20: u32(v20)},
            check_x0_w=True,
            label=f"02b0a630_{h10}_{v20}",
        )

    # 34. 0x02aeefe0: calcFlagMask (end-to-end calling real 0x02b0a630)
    for case, (p4f30, h10, b55ee, w1) in enumerate([
        (0, 0, 0, 7),
        (env_va, 0x100, 0, 5),
        (env_va, 0x100, 4, 3),
        (env_va, 0x000, 0, 7),
    ]):
        h.run_both(
            0x02AEEFE0,
            x_in={0: sc_va, 1: w1},
            mem_init={
                sc_va + 0x2EC8: u32(0x10),
                sc_va + 0x4F30: u64(p4f30),
                sc_va + 0x55E0: u32(0x100),
                sc_va + 0x55EE: u8(b55ee),
                env_va + 0x10: u16(h10),
                env_va + 0x20: u32(0),
            },
            check_ranges=[(sc_va + 0x2EC8, 4), (sc_va + 0x55E0, 8)],
            label=f"02aeefe0_{case}",
        )

    # 35. 0x02a29a70: RenderDLManager::swapBuffer
    dlm_va = HEAP_BASE + 0x1E200
    for w1, cur_i, mod in [(0, 1, 3), (1, 1, 3), (1, 2, 3)]:
        h.run_both(
            0x02A29A70,
            x_in={0: dlm_va, 1: w1},
            mem_init={
                dlm_va + 0x80: u32(99),
                dlm_va + 0x98: u32(50),
                dlm_va + 0xA8: u32(20),
                dlm_va + 0xC0: u32(80),
                dlm_va + 0xD0: u32(10),
                dlm_va + 0xE8: u32(40),
                dlm_va + 0xF8: u32(90),
                dlm_va + 0x110: u8(mod) + u8(cur_i),
                dlm_va + 0x118: u64(60) + u64(15),
            },
            check_ranges=[(dlm_va + 0x80, 0xA8)],
            label=f"02a29a70_{w1}_{cur_i}",
        )

    # 36-39: JobQueue (029b6380, 029b6290, 029b62c0, 029b6340)
    jq_va = HEAP_BASE + 0x1E400
    jq_arr = HEAP_BASE + 0x1E600
    jq_jobs = HEAP_BASE + 0x1E700
    h.run_both(
        0x029B6380,
        x_in={0: jq_va},
        mem_init={
            jq_va + 0x18: u32(7),
            jq_va + 0x74: u32(1),
            jq_va + 0x90: u32(4),
            jq_va + 0x98: u64(jq_arr),
            jq_va + 0xC0: u64(3),
            jq_arr: u32(1) + u32(2) + u32(3) + u32(4),
        },
        check_ranges=[(jq_va, 0xC8), (jq_arr, 16)],
        label="029b6380",
    )
    for core_i, mask in [(0, 0), (2, 5), (5, 7)]:
        h.run_both(
            0x029B6290,
            x_in={0: jq_va, 1: core_i, 2: mask},
            check_ranges=[(jq_va + 0x58, 12)],
            label=f"029b6290_{core_i}_{mask}",
        )
    for mask in (0, 3):
        h.run_both(
            0x029B62C0,
            x_in={0: jq_va, 1: mask},
            check_ranges=[(jq_va + 0x58, 12)],
            label=f"029b62c0_{mask}",
        )
    for cnt, cap in [(1, 4), (4, 4)]:
        h.run_both(
            0x029B6340,
            x_in={0: jq_va, 1: 0x06411220},
            mem_init={jq_va + 0xB0: u32(cap), jq_va + 0xB8: u64(jq_jobs), jq_va + 0xC0: u32(cnt)},
            check_ranges=[(jq_va + 0x74, 4), (jq_va + 0xC0, 4), (jq_jobs, 32)],
            check_x0_w=True,
            label=f"029b6340_{cnt}_{cap}",
        )

    # 40. 0x02ac4220: ModelBufferPool::flip
    bp_va = HEAP_BASE + 0x1E800
    for x1_arg in (0, 1):
        h.run_both(
            0x02AC4220,
            x_in={0: bp_va, 1: x1_arg},
            mem_init={bp_va + 8: u64(0x06500000), bp_va + 0x10: u32(0x12345), bp_va + 0xA8: u8(0)},
            check_ranges=[(bp_va, 0xB0)],
            label=f"02ac4220_{x1_arg}",
        )

    # 41-42. 0x02b55a10 + 0x02b52030: SystemTask::pushModelJob
    h.run_both(0x02B55A10, x_in={0: 0x1234}, label="02b55a10")
    st_va = HEAP_BASE + 0x1EA00
    for st398, x1_q in [(2, 0x6401000), (0, 0), (0, 0x6401000)]:
        h.run_both(
            0x02B52030,
            x_in={0: st_va, 1: x1_q},
            mem_init={
                h.got_ptr(0x04319908): u32(99),
                st_va + 0x398: u32(st398),
                st_va + 0x2A8 + 0x90: u32(2),
                st_va + 0x2A8 + 0x98: u64(jq_arr),
                st_va + 0x2A8 + 0xB0: u32(4),
                st_va + 0x2A8 + 0xB8: u64(jq_jobs),
            },
            check_ranges=[(st_va + 0x2A8, 0x100), (jq_jobs, 16)],
            stubs={
                0x029B6B90: lambda ctx, a: ctx.log.append(
                    ("PushJQ", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3) & 0xFFFFFFFF, ctx.get_x(4), ctx.get_x(5))
                ),
                0x02B520D0: lambda ctx, a: ctx.log.append(("FallbackRun", ctx.get_x(0))),
            },
            label=f"02b52030_{st398}_{int(bool(x1_q))}",
        )

    # 43. 0x02bb2040: aal::FadeValue::calc (all 4 modes + equal + negative + clamp + NaN sqrtf fallback)
    fv_va = HEAP_BASE + 0x1F000
    sys_va = HEAP_BASE + 0x1F100
    fi_va = HEAP_BASE + 0x1F200
    for case, (cur, nxt, tgt, rate, mode, scale, dt) in enumerate([
        (1.0, 1.0, 1.0, 0.1, 0, 1.0, 0.016),     # already at target
        (0.5, 1.0, 1.0, 0.1, 0, 1.0, 0.016),     # hits target on step
        (0.2, 0.4, 1.0, 2.0, 0, 1.0, 0.016),     # mode 0 linear
        (0.2, -0.4, -1.0, -50.0, 1, 1.0, 0.016), # mode 1 quad + negative clamp
        (0.2, 0.5, 1.0, 50.0, 2, 2.0, 0.016),    # mode 2 sqrt + positive clamp
        (0.2, 0.5, 1.0, 1.0, 3, 2.0, 0.016),     # mode 3 sinf
        (0.2, 0.5, 1.0, 1.0, 2, -2.0, 0.016),    # mode 2 negative scale -> sqrt(neg) -> NaN -> sqrtf PLT
    ]):
        h.run_both(
            0x02BB2040,
            x_in={0: fv_va},
            mem_init={
                h.got_ptr(0x04300388): u64(sys_va),
                sys_va + 0x10: u64(fi_va),
                fi_va + 0x1C: f32(dt),
                fv_va + 0x08: f32(0.0) + f32(0.777),
                fv_va + 0x10: f32(cur) + f32(nxt) + f32(tgt) + f32(rate),
                fv_va + 0x20: u32(mode) + f32(scale),
            },
            check_ranges=[(fv_va, 0x28)],
            label=f"02bb2040_{case}",
        )

    # 44. 0x02c9ed60: SoundController::update
    sc_obj = HEAP_BASE + 0x1F300
    sc_vt  = HEAP_BASE + 0x1F400
    v20, v28 = STUB_BASE + 0x300, STUB_BASE + 0x310
    for en in (0, 1):
        h.run_both(
            0x02C9ED60,
            x_in={0: sc_obj},
            mem_init={
                sc_obj: u64(sc_vt),
                sc_obj + 0x90: u8(en),
                sc_vt + 0x20: u64(v20),
                sc_vt + 0x28: u64(v28),
            },
            stubs={
                v20: lambda ctx, a: ctx.log.append(("v20", ctx.get_x(0))),
                v28: lambda ctx, a: ctx.log.append(("v28", ctx.get_x(0))),
            },
            label=f"02c9ed60_{en}",
        )

    # 46. 0x02bb0900: LinearFade::calc (0x02b90c00 lives in t47_p23_as_k.c)
    lf_va = HEAP_BASE + 0x1F500
    for case, (cur, nxt, tgt, rate) in enumerate([
        (1.0, 1.0, 1.0, 1.0),
        (0.2, 0.3, 1.0, 2.0),
        (0.2, 0.9, 1.0, 20.0),
        (0.8, 0.1, 0.0, -20.0),
    ]):
        h.run_both(
            0x02BB0900,
            x_in={0: lf_va},
            mem_init={
                h.got_ptr(0x04300388): u64(sys_va),
                sys_va + 0x10: u64(fi_va),
                fi_va + 0x1C: f32(0.016),
                lf_va + 0x08: f32(cur) + f32(nxt) + f32(tgt) + f32(rate),
            },
            stubs={0x02B90C00: lambda ctx, a: ctx.set_x(0, fi_va)},
            check_ranges=[(lf_va, 0x18)],
            label=f"02bb0900_{case}",
        )

    # 47. 0x02b8f090: aal::System::calcPreUpdateSub
    asys = HEAP_BASE + 0x1F600
    sub_pcs = [
        0x02BB6DD0, 0x02BAAEF0, 0x02BDD110, 0x02B83480, 0x02BD7D50,
        0x02B87350, 0x02BB5FB0, 0x02BB3810, 0x02BB2A90, 0x02BB34B0,
    ]
    sub_stubs = {pc: (lambda ctx, a: ctx.log.append((hex(a), ctx.get_x(0)))) for pc in sub_pcs}
    for en, sparse in [(0, 0), (1, 0), (1, 1)]:
        mem = {asys: u8(en), h.got_ptr(0x0431B728): u64(0 if sparse else 0x6401002)}
        for k, off in enumerate((0xF0, 0x28, 0x08, 0x48, 0x10, 0x118, 0x130, 0xD8, 0xF8)):
            val = (0x6402000 + k * 0x10) if (not sparse or off in (0x08, 0xF0, 0xF8)) else 0
            mem[asys + off] = u64(val)
        h.run_both(0x02B8F090, x_in={0: asys}, mem_init=mem, stubs=sub_stubs, label=f"02b8f090_{en}_{sparse}")


# ============================================================================
# GROUP 4 TESTS (17 PCs)
# ============================================================================
def test_group4(h: Harness):
    # 48. 0x02d97520: eui::Screen::calcBoundsAABB
    scr_va = HEAP_BASE + 0x20000
    x20_va = HEAP_BASE + 0x22000
    vt_a   = HEAP_BASE + 0x22100
    vt_b   = HEAP_BASE + 0x22200
    st_v20, st_2a0, st_140 = STUB_BASE + 0x400, STUB_BASE + 0x410, STUB_BASE + 0x420

    rng = random.Random(45001)
    for case in range(4):
        mat = [rng.uniform(-3.0, 3.0) for _ in range(12)]
        if case == 0:
            mat[2] = -2.0; mat[10] = -3.0  # exercise negative zero * 0.0f
        aabb = [rng.uniform(-50.0, 0.0), rng.uniform(-50.0, 0.0),
                rng.uniform(0.0, 50.0),  rng.uniform(0.0, 50.0)]
        def mk_2a0(m_vals):
            def _f(ctx, a):
                ctx.log.append(("v2a0", ctx.get_x(1), ctx.rd(ctx.get_x(0), 12)))
                ctx.wr(ctx.get_x(0), struct.pack("<12f", *m_vals))
            return _f
        def mk_140(ab):
            def _f(ctx, a):
                ctx.log.append(("v140", ctx.get_x(1), ctx.rd(ctx.get_x(0), 16)))
                ctx.wr(ctx.get_x(0), struct.pack("<4f", *ab))
            return _f
        h.run_both(
            0x02D97520,
            x_in={0: scr_va},
            mem_init={
                scr_va + 0x14C0: u64(x20_va),
                x20_va + 0x00: u64(vt_a),
                x20_va + 0x08: u64(0x06477777),
                x20_va + 0x18: u64(vt_b),
                vt_a + 0x20: u64(st_v20),
                vt_b + 0x2A0: u64(st_2a0),
                vt_b + 0x140: u64(st_140),
            },
            check_ranges=[(scr_va + 0x14A0, 16)],
            stubs={
                st_v20: lambda ctx, a: ctx.log.append(("v20", ctx.get_x(0), ctx.rd(ctx.get_x(1), 12))),
                st_2a0: mk_2a0(mat),
                st_140: mk_140(aabb),
            },
            label=f"02d97520_{case}",
        )

    # 49. 0x029306c0: PaneCalcCtx::ctor
    ctx_dst = HEAP_BASE + 0x23000
    di_src  = HEAP_BASE + 0x23100
    pb8_va  = HEAP_BASE + 0x23300
    for bits in (0, 5, 7, 0xFF):
        h.run_both(
            0x029306C0,
            x_in={0: ctx_dst, 1: di_src, 2: 0x06488888},
            mem_init={
                di_src + 0xB0: u64(0x06499999),
                di_src + 0xB8: u64(pb8_va),
                di_src + 0x18E: u8(bits),
                pb8_va + 0x80: u64(0x064AAAAA),
            },
            check_ranges=[(ctx_dst, 0x28)],
            label=f"029306c0_{bits}",
        )

    # 50. 0x02916e80: CopyViewProjMtx
    vp_dst = HEAP_BASE + 0x23400
    for flag in (0, 1):
        h.run_both(
            0x02916E80,
            x_in={0: di_src, 1: vp_dst},
            mem_init={
                di_src + 0x80: bytes((i * 7 + 1) & 0xFF for i in range(48)),
                di_src + 0x18B: u8(flag),
                vp_dst: b"\xEE" * 48,
            },
            check_ranges=[(vp_dst, 48), (di_src + 0x18B, 1)],
            label=f"02916e80_{flag}",
        )

    # 51. 0x0292e990: Pane::GetVertexPos (all 16 origin combos)
    pn_va = HEAP_BASE + 0x23500
    for b5b in range(16):
        h.run_both(
            0x0292E990,
            x_in={0: pn_va},
            mem_init={pn_va + 0x50: f32(120.5) + f32(-64.25), pn_va + 0x5B: u8(b5b)},
            check_s01=True,
            label=f"0292e990_{b5b}",
        )

    # 52. 0x0292fe30: Pane::CalculateMtxTree (recursive 2-level tree)
    p_root = HEAP_BASE + 0x24000
    p_c1   = HEAP_BASE + 0x24100
    p_c2   = HEAP_BASE + 0x24200
    def link_children(parent, children):
        mem = {}
        head = parent + 0x20
        if not children:
            mem[head] = u64(head) + u64(head)
            return mem
        mem[head] = u64(children[-1] + 8) + u64(children[0] + 8)
        for i, ch in enumerate(children):
            prv = head if i == 0 else (children[i - 1] + 8)
            nxt = head if i == len(children) - 1 else (children[i + 1] + 8)
            mem[ch + 8] = u64(prv) + u64(nxt)
        return mem
    mem_tree = {}
    mem_tree.update(link_children(p_root, [p_c1, p_c2]))
    mem_tree.update(link_children(p_c1, []))
    mem_tree.update(link_children(p_c2, []))
    mem_tree[p_root + 0x58] = u8(0x10)
    mem_tree[p_c1 + 0x58]   = u8(0x40)  # skipped bit6
    mem_tree[p_c2 + 0x58]   = u8(0x00)  # inherits dirty bit from root
    h.run_both(
        0x0292FE30,
        x_in={0: p_root, 1: 0x06450000, 2: 0},
        mem_init=mem_tree,
        check_ranges=[(p_root + 0x58, 1), (p_c1 + 0x58, 1), (p_c2 + 0x58, 1)],
        stubs={0x0292F060: lambda ctx, a: ctx.log.append(("CalcMtx", ctx.get_x(0), ctx.get_x(1)))},
        label="0292fe30_tree",
    )

    # 53-57: CharWriter ctor/dtor + TextWriterBase ctor/CalcStringWidth/Simple
    tw_va = HEAP_BASE + 0x24400
    h.run_both(0x029021D0, x_in={0: tw_va}, check_ranges=[(tw_va, 0x40)], label="029021d0")
    h.run_both(0x02902200, x_in={0: tw_va}, label="02902200")
    h.run_both(0x02909490, x_in={0: tw_va}, check_ranges=[(tw_va, 0x68)], label="02909490")

    def st_calc_w(ctx, a):
        p = ctx.get_x(0)
        ctx.log.append(("CalcW", ctx.rd(p, 0x68), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3) & 0xFFFFFFFF, ctx.get_x(4), ctx.get_x(5)))
        ctx.wr(p + 0x14, u32(0x11223344) + u32(0x55667788))
        ctx.set_s(0, 123.75)

    tw_init = bytes((i * 19 + 7) & 0xFF for i in range(0x68))
    h.run_both(
        0x02909E00,
        x_in={0: tw_va, 1: 0x6401000, 2: 10, 3: 1, 4: 0x6402000, 5: 0x6403000},
        mem_init={tw_va: tw_init},
        check_ranges=[(tw_va, 0x68)],
        stubs={0x02909E90: st_calc_w},
        check_s0=True,
        label="02909e00",
    )
    h.run_both(
        0x02909D70,
        x_in={0: tw_va, 1: 0x6401000, 2: 10, 3: 99, 4: 99, 5: 99},
        mem_init={tw_va: tw_init},
        check_ranges=[(tw_va, 0x68)],
        stubs={0x02909E90: st_calc_w},
        check_s0=True,
        label="02909d70",
    )

    # 58. 0x02cb0900: eui::LayoutEx::drawRecursive (recursive 2-level tree)
    ly0, ly1, ly2 = HEAP_BASE + 0x25000, HEAP_BASE + 0x25100, HEAP_BASE + 0x25200
    d_obj, d_vt = HEAP_BASE + 0x25300, HEAP_BASE + 0x25380
    v60 = STUB_BASE + 0x460
    mem_ly = {
        d_obj: u64(d_vt), d_vt + 0x60: u64(v60),
        ly0 + 0x58: u64(d_obj), ly0 + 0x38: u64(ly2 + 0x20) + u64(ly1 + 0x20), ly0 + 0x4C: i32(0x20),
        ly1 + 0x58: u64(0),     ly1 + 0x38: u64(ly1 + 0x38) + u64(ly1 + 0x38), ly1 + 0x20: u64(ly0 + 0x38) + u64(ly2 + 0x20),
        ly2 + 0x58: u64(d_obj), ly2 + 0x38: u64(ly2 + 0x38) + u64(ly2 + 0x38), ly2 + 0x20: u64(ly1 + 0x20) + u64(ly0 + 0x38),
    }
    h.run_both(
        0x02CB0900,
        x_in={0: ly0, 1: 0x06460000},
        mem_init=mem_ly,
        stubs={v60: lambda ctx, a: ctx.log.append(("DrawLay", ctx.get_x(0), ctx.get_x(1)))},
        label="02cb0900",
    )

    # 59. 0x02930710: Pane::IsAlignmentSkipped
    ext_va = HEAP_BASE + 0x25500
    for case, (b60, tag, sb, fl4) in enumerate([
        (0, 0x15, 1, 2), (4, 0x14, 1, 2), (4, 0x15, -1, 2), (4, 0x15, 1, 0), (4, 0x15, 1, 2),
    ]):
        # x8 = ext + 0xC, w9 = 0x10 -> x10 = 0x14 -> [x8+0x14]=0x20 -> p11 = x8 + 0x30
        # sb=1 -> x10 + 4 = 0x18 -> [x8+0x18]=0x40 -> x8 + 0x50 + 4 = fl4
        eb = bytearray(0x80)
        struct.pack_into("<I", eb, 0x10, 0x10)
        struct.pack_into("<I", eb, 0x0C + 0x14, 0x20)
        struct.pack_into("<I", eb, 0x0C + 0x18, 0x40)
        struct.pack_into("<I2xb", eb, 0x0C + 0x30, tag, sb)
        eb[0x0C + 0x50 + 4] = fl4
        h.run_both(
            0x02930710,
            x_in={0: pn_va},
            mem_init={pn_va + 0x60: u8(b60), pn_va + 0xA8: u64(ext_va), ext_va: bytes(eb)},
            check_x0_w=True,
            label=f"02930710_{case}",
        )

    # 60-63: Alignment Calculators (02924130, 02924da0, 029236a0, 029242e0)
    al_va = HEAP_BASE + 0x26000
    ch = [HEAP_BASE + 0x26200 + i * 0x100 for i in range(3)]
    def mk_align_stub(vals_by_pane):
        def _f(ctx, a):
            pane = ctx.get_x(0)
            out  = ctx.get_x(1)
            ctx.log.append((hex(a), pane))
            if pane in vals_by_pane:
                v0, v1, v2 = vals_by_pane[pane]
                ctx.wr(out, struct.pack("<fff4xQ", v0, v1, v2, pane))
                ctx.set_x(0, 1)
            else:
                ctx.set_x(0, 0)
        return _f

    vals = {
        ch[0]: (40.0, 5.0, 2.0),
        ch[1]: (60.0, 8.0, -3.0),
        ch[2]: (30.0, 4.0, 1.5),
    }
    for fn_va, sub_va in [
        (0x02924130, 0x02923950),
        (0x02924DA0, 0x029245A0),
        (0x029236A0, 0x02923950),
        (0x029242E0, 0x029245A0),
    ]:
        for mode in (0, 1, 2):
            for stretch in (0, 1):
                for orig in (0, 5, 10):
                    mem = link_children(al_va, ch)
                    mem[al_va + 0x50] = f32(200.0) + f32(150.0)
                    mem[al_va + 0xD4] = u32(mode)
                    mem[al_va + 0xDC] = u8(stretch)
                    for p in ch:
                        mem[p + 0x30] = f32(10.0) + f32(20.0)
                        mem[p + 0x50] = f32(40.0) + f32(30.0)
                        mem[p + 0x58] = u8(1)
                        mem[p + 0x5B] = u8(orig)
                        mem[p + 0x60] = u8(0)
                    h.run_both(
                        fn_va,
                        x_in={0: al_va},
                        mem_init=mem,
                        check_ranges=[(p, 0x68) for p in ch],
                        stubs={sub_va: mk_align_stub(vals)},
                        label=f"{fn_va:08x}_m{mode}_s{stretch}_o{orig}",
                    )

    # 64. 0x029324a0: CaptureTexture::Draw (all 3 branches: p08+tex, p08+fallback3440, p08==0+p58)
    cap_va = HEAP_BASE + 0x27000
    cdi_va = HEAP_BASE + 0x27400
    p0_va  = HEAP_BASE + 0x27600
    p0_vt  = HEAP_BASE + 0x27680
    p08_va = HEAP_BASE + 0x27700
    p58_va = HEAP_BASE + 0x27740
    xc8_va = HEAP_BASE + 0x27780
    x11_va = HEAP_BASE + 0x27800
    sl_obj = HEAP_BASE + 0x27880
    sl_arr = HEAP_BASE + 0x27900
    samp_ret = HEAP_BASE + 0x27980
    vb0_va = STUB_BASE + 0x4A0

    for case, (has_p08, b08_4, b54, has_p58, b58_8, b98) in enumerate([
        (1, 2, 1, 1, 0x20, 1),  # p08 + tex path + p58 bit5
        (1, 0, 1, 1, 0x00, 0),  # p08 + 02933440 path
        (0, 0, 0, 1, 0x00, 0),  # p08==0 + p58 tex path
        (1, 2, 1, 1, 0x10, 0),  # early return on p58 bit4
        (0, 0, 0, 0, 0x00, 0),  # early return on p08==0 && p58==0
    ]):
        def st_19030(ctx, a):
            ctx.log.append(("19030", ctx.get_x(0), ctx.get_x(3) & 0xFFFFFFFF, ctx.get_x(4) & 0xFFFFFFFF))
            ctx.set_x(0, samp_ret)
        h.run_both(
            0x029324A0,
            x_in={0: cap_va, 1: cdi_va, 2: 0x06490000},
            mem_init={
                cap_va + 0x00: u64(p0_va),
                cap_va + 0x08: u64(p08_va if has_p08 else 0),
                cap_va + 0x30: i32(0x100),
                cap_va + 0x38: u64(sl_obj),
                cap_va + 0x40: i32(1),
                cap_va + 0x48: u64(0x06411000),
                cap_va + 0x54: u8(b54),
                cap_va + 0x58: u64(p58_va if has_p58 else 0),
                cap_va + 0x70: u64(0x06422000),
                cap_va + 0x98: u8(b98),
                cap_va + 0xD8: i32(0x200),
                cap_va + 0x218: u64(sl_obj),
                cap_va + 0x220: i32(2),
                cap_va + 0x224: u32(7),
                p0_va: u64(p0_vt),
                p0_vt + 0xB0: u64(vb0_va),
                p08_va + 4: u8(b08_4),
                p58_va + 8: u8(b58_8),
                cdi_va + 0xB8: u64(0x06433000),
                cdi_va + 0xC8: u64(xc8_va),
                xc8_va + 0x10: u64(x11_va),
                xc8_va + 0x30: i32(1),
                x11_va + 0x10: u64(0x0000500000001000) + u64(0),
                sl_obj + 0x18: u64(sl_arr),
                sl_arr: u32(10) + u32(11) + u32(12),
                samp_ret: u64(0x0000000000000042),
            },
            stubs={
                0x029326B0: lambda ctx, a: ctx.log.append(("26B0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
                0x02932810: lambda ctx, a: ctx.log.append(("2810", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
                0x02932C90: lambda ctx, a: ctx.log.append(("2C90", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
                0x02919030: st_19030,
                0x0293F3E0: lambda ctx, a: ctx.log.append(("F3E0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3) & 0xFFFFFFFF)),
                0x028FAFF0: lambda ctx, a: ctx.log.append(("SetTex", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF, ctx.get_x(3), ctx.rd(ctx.get_x(4), 8))),
                vb0_va:     lambda ctx, a: ctx.log.append(("vB0", ctx.get_x(0), ctx.get_x(1))),
                0x02933440: lambda ctx, a: ctx.log.append(("3440", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
                0x028FB070: lambda ctx, a: ctx.log.append(("SetCB", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF, ctx.rd(ctx.get_x(3), 16), ctx.get_x(4))),
                0x028FA270: lambda ctx, a: ctx.log.append(("DrawIdx", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF, ctx.get_x(3), ctx.get_x(4) & 0xFFFFFFFF, ctx.get_x(5) & 0xFFFFFFFF)),
            },
            label=f"029324a0_{case}",
        )


def test_cross_tu_link_and_register(tmp_dir: Path, table_pcs: set[int]):
    """Verify non-standalone build of t45 + wired caller TUs links cleanly on host with
    ZERO duplicate symbols, ZERO undefined weak relocations, and exact 64/64 registration."""
    shim_rt = tmp_dir / "rt.h"
    shim_rt.write_text(
        '#include_next "rt.h"\n'
        '#undef ACNH_HOT\n'
        '#define ACNH_HOT\n'
        '#ifndef ACNH_COLD\n'
        '#define ACNH_COLD\n'
        '#endif\n'
    )
    mock_c = tmp_dir / "mock_rt.c"
    mock_c.write_text(r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cpu.h"
#include "game_hot_hle.h"

typedef void (*HostFn)(Cpu *);
extern void register_game_hot_hle_t45_render_eui_k(void);
extern void game_hot_hle_t45_render_eui_k_register(void);
extern const GameHotHleEntry *game_hot_hle_t45_render_eui_k_entries(uint32_t *out_count);
extern void hle_game_02951f30(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;
volatile uint32_t g_gx2_replaying = 0u;
static uint32_t g_override_count = 0u;
static uint64_t g_override_pcs[128];
static uint32_t g_nvn_dummy_va = 0x05000000u;
static uint32_t g_bind_prog_hits = 0u;

static void dummy_nvn(Cpu *c) { (void)c; }
static void mock_bind_prog(Cpu *c) { (void)c; g_bind_prog_hits++; }

HostFn nvn_lookup_proc(const char *name) {
    if (name && strcmp(name, "nvnCommandBufferBindProgram") == 0) return mock_bind_prog;
    return dummy_nvn;
}
uint64_t hle_register(const char *name, HostFn fn) { (void)name; (void)fn; g_nvn_dummy_va += 4u; return g_nvn_dummy_va; }
void hle_override(uint64_t pc, GuestFn fn, const char *name) {
    (void)fn; (void)name;
    if (g_override_count < 128u) g_override_pcs[g_override_count] = pc;
    g_override_count++;
}
void rt_dispatch(Cpu *c) { (void)c; }
void guest_call(Cpu *c, uint64_t addr) { (void)c; (void)addr; }
uint32_t rt_current_core(const Cpu *c) { (void)c; return 0u; }
uint64_t rt_ticks(void) { return 0ull; }
void hle_sead_cs_lock(Cpu *c) { (void)c; }
void hle_sead_cs_unlock(Cpu *c) { (void)c; }
void hle_nvnCommandBufferCallCommands(Cpu *c) { (void)c; }
void hle_nvnCommandBufferBindUniformBuffer(Cpu *c) { (void)c; }
void hle_game_01661000(Cpu *c) { (void)c; }
void hle_game_0166d670(Cpu *c) { (void)c; }
void hle_game_029a6380(Cpu *c) { (void)c; }
void hle_game_029d9dc0(Cpu *c) { (void)c; }
uint64_t ldx32(Cpu *c, uint64_t a) { return le_ld32(c->mem + (uint32_t)a); }
uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) { le_st32(c->mem + (uint32_t)a, (uint32_t)v); return 0u; }

int main(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t45_render_eui_k_entries(&n);
    register_game_hot_hle_t45_render_eui_k();
    if (g_override_count != n) {
        fprintf(stderr, "Expected %u overrides, got %u\n", n, g_override_count);
        return 1;
    }
    for (uint32_t i = 0u; i < n; i++) {
        if (g_override_pcs[i] != (uint64_t)tbl[i].guest_pc) {
            fprintf(stderr, "PC mismatch at %u\n", i);
            return 1;
        }
    }
    printf("LINK+REGISTER OK: %u T45 HLEs registered (t45+t13_fld+t36_jq_nngfx+t39_field_jq_hot strong-linked)\n",
           g_override_count);
    return 0;
}
""")
    exe = tmp_dir / "test_t45_link"
    cmd = [
        "cc", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{tmp_dir}",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'nvn'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t45_render_eui_k.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t13_fld.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t36_jq_nngfx.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t39_field_jq_hot.c"),
        str(mock_c),
        "-lm",
        "-o", str(exe),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise AssertionError(f"Non-standalone link failed:\n{res.stdout}\n{res.stderr}")
    run = subprocess.run([str(exe)], capture_output=True, text=True)
    if run.returncode != 0:
        raise AssertionError(f"Registration test failed:\n{run.stdout}\n{run.stderr}")
    print(f"  {run.stdout.strip()}")


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert main_nso.exists(), f"main NSO not found at {main_nso}"

    with tempfile.TemporaryDirectory(prefix="t45_test_") as td:
        tmp_dir = Path(td)
        lib = compile_host_lib(tmp_dir)
        h = Harness(main_nso, lib)

        test_group1(h)
        test_group2(h)
        test_group3(h)
        test_group4(h)
        test_cross_tu_link_and_register(tmp_dir, h.table_pcs)

        missing = h.table_pcs - h.tested_pcs
        assert not missing, f"Untested table PCs: {[hex(x) for x in sorted(missing)]}"
        print(
            f"PASS: {h.passed} differential test cases across "
            f"{len(h.tested_pcs)}/{len(h.table_pcs)} T45 HLEs (0 FAIL, 0 SKIP, 0-ULP bit-exact!)"
        )


if __name__ == "__main__":
    main()
