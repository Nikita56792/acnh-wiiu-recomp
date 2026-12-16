#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t49_wave_l_render_leaves.c (all 15 registered PCs)
  + Cross-TU direct-call wiring & non-standalone link/registration verification
    (t49 linked with t13_fld + t45_render_eui_k).

Verifies for EVERY registered PC:
  - 0-ULP exact return registers (x0 / w0)
  - 0-ULP exact guest memory writes across all mutated structs & buffers
  - Exact callee invocation order, target PC, and arguments
  - Strict callee-saved guest register preservation (x19..x30, q8..q15, sp)
  - 100% table coverage assertion (tested_pcs == g_game_hot_hle_t49_table PCs)
"""
import os
import ctypes
import ctypes.util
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
    UC_ARM64_REG_X8, UC_ARM64_REG_X9, UC_ARM64_REG_X10, UC_ARM64_REG_X11,
    UC_ARM64_REG_X12, UC_ARM64_REG_X13, UC_ARM64_REG_X14, UC_ARM64_REG_X15,
    UC_ARM64_REG_X16, UC_ARM64_REG_X17, UC_ARM64_REG_X18, UC_ARM64_REG_X19,
    UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22, UC_ARM64_REG_X23,
    UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26, UC_ARM64_REG_X27,
    UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30, UC_ARM64_REG_SP,
    UC_ARM64_REG_PC,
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

extern const GameHotHleEntry *game_hot_hle_t49_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t49_count(void) {
    uint32_t n = 0;
    game_hot_hle_t49_entries(&n);
    return n;
}

uint32_t test_t49_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t49_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t49_entries(&n);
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
    harness_c = tmp_dir / "harness_t49.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt49_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t49_wave_l_render_leaves.c"),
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
    lib.test_t49_count.restype = ctypes.c_uint32
    lib.test_t49_pc.argtypes = [ctypes.c_uint32]
    lib.test_t49_pc.restype = ctypes.c_uint32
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


def _plt_sqrtf(ctx: StubCtx, _addr: int):
    v = ctx.get_s_bits(0)
    res = LIBM.sqrtf(ctypes.c_float(bits_f32(v)))
    ctx.log.append(("sqrtf", v))
    ctx.set_s(0, res)


DEFAULT_LIBC_STUBS = {
    0x0320E570: _plt_sqrtf,
}


class Harness:
    def __init__(self, main_nso: Path, lib: ctypes.CDLL):
        self.lib = lib
        self.table_pcs = {lib.test_t49_pc(i) for i in range(lib.test_t49_count())}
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

    def sp_init(self) -> int:
        return STACK_BASE + STACK_SIZE - 0x4000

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

        sp_init = self.sp_init()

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
            if target not in all_stubs:
                raise AssertionError(f"[{label}] Unexpected C guest_call to 0x{target:08x}")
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

        self._cb_ref = GUEST_CALL_CB(c_cb)
        self.lib.test_set_guest_callback(self._cb_ref)
        found = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert found == 1, f"PC 0x{pc:08x} not found in T49 table"

        c_x0 = cpu.x[0]
        c_sp = cpu.sp
        c_mem = {a: ctypes.string_at(base_ptr + a, sz) for a, sz in check_ranges}

        for addr, orig in reversed(main_patches):
            ctypes.memmove(base_ptr + addr, orig, len(orig))

        # ---- 3. Bit-exact assertions ----
        assert c_sp == sp_init and uc_sp == sp_init, (
            f"[{label}] SP mismatch: uc=0x{uc_sp:x} c=0x{c_sp:x} init=0x{sp_init:x}"
        )
        for i, exp in enumerate(callee_x_sentinels):
            assert cpu.x[19 + i] == exp, (
                f"[{label}] Callee-saved x{19+i} clobbered: got 0x{cpu.x[19+i]:x}, exp 0x{exp:x}"
            )
        for i, exp in enumerate(callee_v_sentinels):
            got = int.from_bytes(bytes(cpu.v[8 + i].b), "little")
            assert got == exp, (
                f"[{label}] Callee-saved v{8+i} clobbered: got 0x{got:x}, exp 0x{exp:x}"
            )
        if check_x0:
            assert c_x0 == uc_x0, f"[{label}] x0 mismatch: uc=0x{uc_x0:016x} c=0x{c_x0:016x}"
        if check_x0_w:
            assert (c_x0 & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), (
                f"[{label}] w0 mismatch: uc=0x{uc_x0 & 0xFFFFFFFF:08x} c=0x{c_x0 & 0xFFFFFFFF:08x}"
            )
        assert c_log == uc_log, (
            f"[{label}] Callee log mismatch:\n  UC({len(uc_log)}): {uc_log}\n  C ({len(c_log)}): {c_log}"
        )
        for a, sz in check_ranges:
            if c_mem[a] != uc_mem[a]:
                for off in range(sz):
                    if c_mem[a][off] != uc_mem[a][off]:
                        raise AssertionError(
                            f"[{label}] Mem diff at 0x{a+off:08x} (base+0x{off:x}): "
                            f"uc={uc_mem[a][off:off+16].hex()} c={c_mem[a][off:off+16].hex()}"
                        )
        self.passed += 1
        self.tested_pcs.add(pc)


# ============================================================================
# Group 1 tests: 0x02adcdf0, 0x02a2cf90, 0x02ac3670, 0x02ae76c0
# ============================================================================

def test_group1(h: Harness):
    # 1. 0x02adcdf0: gsys::ModelMaterial::setRenderState
    dst = HEAP_BASE + 0x1000
    src = HEAP_BASE + 0x2000
    src_pattern = bytes([(i * 37 + 11) & 0xFF for i in range(0x90)])
    dst_init = bytes([(i * 13 + 7) & 0xFF for i in range(0x280)])

    for mode in (0, 1, 2, 3, 5, 7, 0x82, 0x85):
        for en18 in (0, 1):
            for fl36 in (0x00, 0x10, 0xff):
                s = bytearray(src_pattern)
                s[9] = mode
                struct.pack_into("<I", s, 0x18, en18)
                d = bytearray(dst_init)
                d[0x35] = 0x5A
                d[0x36] = fl36
                h.run_both(
                    0x02adcdf0,
                    x_in={0: dst, 1: src},
                    mem_init={dst: bytes(d), src: bytes(s)},
                    check_ranges=[(dst, 0x280)],
                    label=f"02adcdf0_m{mode}_e{en18}_f{fl36:x}",
                )

    # 2. 0x02a2cf90: agl::UniformBlock::bind
    nvn_get_addr = STUB_BASE + 0x0100
    nvn_bind_ubo = STUB_BASE + 0x0104
    draw_ctx = HEAP_BASE + 0x1000
    loc_va   = HEAP_BASE + 0x1200
    buf_wrap = HEAP_BASE + 0x1300
    buf_obj  = HEAP_BASE + 0x1400

    def stub_get_addr(ctx: StubCtx, _a):
        ctx.log.append(("nvnBufferGetAddress", ctx.get_x(0)))
        ctx.set_x(0, 0x06550000 + (ctx.get_x(0) & 0xFF))

    def stub_bind_ubo(ctx: StubCtx, _a):
        ctx.log.append((
            "nvnBindUBO", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4)
        ))

    got_get_addr = h.got_ptr(0x042e7890)
    got_bind_ubo = h.got_ptr(0x04317c90)
    base_mem = {
        got_get_addr: u64(nvn_get_addr),
        got_bind_ubo: u64(nvn_bind_ubo),
        draw_ctx + 0xc0: u64(0x06660000),
        buf_wrap + 0x08: u64(buf_obj),
    }
    stubs_ubo = {nvn_get_addr: stub_get_addr, nvn_bind_ubo: stub_bind_ubo}

    for sz, locs in [
        (0, bytes([1, 2, 3, 4])),
        (0x100, bytes([0xff, 0xff, 0xff, 0xff])),
        (0x1234567800000200, bytes([0, 0xff, 5, 0xff])),
        (0x80, bytes([0xff, 0xff, 0xff, 7])),
        (0x400, bytes([1, 2, 0x80, 0xfe])),
    ]:
        mem = dict(base_mem)
        mem[loc_va] = locs
        h.run_both(
            0x02a2cf90,
            x_in={0: draw_ctx, 1: loc_va, 2: buf_wrap, 3: sz, 4: 0},
            mem_init=mem,
            stubs=stubs_ubo,
            label=f"02a2cf90_sz{sz & 0xfff:x}_{locs.hex()}",
        )

    # 3. 0x02ac3670: gsys::ModelShape::bindVertexAndUBO
    arr_shape = HEAP_BASE + 0x1000
    vtx_obj   = HEAP_BASE + 0x2000
    x21_obj   = HEAP_BASE + 0x2500
    x21_arr   = HEAP_BASE + 0x2600
    elem_obj  = HEAP_BASE + 0x2700
    p0_obj    = HEAP_BASE + 0x2900
    p58_arr   = HEAP_BASE + 0x2b00
    x22_prog  = HEAP_BASE + 0x2d00

    def stub_set_vtx_state(ctx: StubCtx, _a):
        ctx.log.append(("028fa620", ctx.get_x(0), ctx.get_x(1)))

    def stub_get_gpu_addr(ctx: StubCtx, _a):
        ctx.log.append(("028fa0e0", ctx.get_x(0), ctx.get_x(1)))
        ctx.wr(ctx.get_x(1), u64(0x06700000 + (ctx.get_x(0) & 0xFF)))

    def stub_set_vtx_buf(ctx: StubCtx, _a):
        gpu = struct.unpack("<Q", ctx.rd(ctx.get_x(2), 8))[0]
        ctx.log.append(("028fa790", ctx.get_x(0), ctx.get_x(1), gpu, ctx.get_x(3), ctx.get_x(4)))

    def stub_02a2cf90(ctx: StubCtx, _a):
        ctx.log.append(("02a2cf90", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4)))

    stubs_ac3670 = {
        0x028fa620: stub_set_vtx_state,
        0x028fa0e0: stub_get_gpu_addr,
        0x028fa790: stub_set_vtx_buf,
        0x02a2cf90: stub_02a2cf90,
    }

    for has_prog, vtx_en, n_vb, mask_hit, res_bit0, idx9_s8 in [
        (0, 1, 2, 1, 1, 1),
        (1, 0, 2, 0, 1, 1),
        (1, 1, 0, 1, 0, 1),
        (1, 1, 3, 1, 1, -1),
        (1, 1, 2, 1, 1, 2),
    ]:
        w3, w4 = 1, 2
        idx = w4 + (w3 << 2)
        ent = arr_shape + idx * 0x38
        vtx_bytes = bytearray(0x240)
        vtx_bytes[0x229] = vtx_en
        vtx_bytes[0] = n_vb
        for vb in range(n_vb):
            off = 8 + vb * 0x18
            struct.pack_into("<QII", vtx_bytes, off, 0x06800000 + vb * 0x20, 0x20 + vb * 4, 0x100 + vb * 0x10)
        elem_bytes = bytearray(0x100)
        struct.pack_into("<I", elem_bytes, 0xc0, (1 << w3) if mask_hit else 0)
        struct.pack_into("<Q", elem_bytes, 8, p0_obj)
        elem_bytes[0x10] = res_bit0
        struct.pack_into("<Q", elem_bytes, 0x48, 0x06900000)

        p0_bytes = bytearray(0x100)
        p0_bytes[0xf3] = idx9_s8 & 0xFF
        struct.pack_into("<Q", p0_bytes, 0x58, p58_arr)
        p58_bytes = bytearray(0x100)
        struct.pack_into("<H", p58_bytes, 2 * 0x20 + 0x1a, 0x340)

        mem = {
            ent + 0x20: u64(x22_prog if has_prog else 0),
            ent + 0x28: u64(vtx_obj),
            ent + 0x43: u8(1),
            vtx_obj: bytes(vtx_bytes),
            x21_obj + 0x18: u32(4),
            x21_obj + 0x20: u64(x21_arr),
            x21_arr + 8: u64(elem_obj),
            elem_obj: bytes(elem_bytes),
            p0_obj: bytes(p0_bytes),
            p58_arr: bytes(p58_bytes),
        }
        h.run_both(
            0x02ac3670,
            x_in={0: arr_shape, 1: draw_ctx, 2: x21_obj, 3: w3, 4: w4},
            mem_init=mem,
            stubs=stubs_ac3670,
            label=f"02ac3670_p{has_prog}_v{vtx_en}_n{n_vb}_m{mask_hit}_b{res_bit0}_i{idx9_s8}",
        )

    # 4. 0x02ae76c0: gsys::ModelMaterial::bindUBOs
    ctx_obj = HEAP_BASE + 0x1000
    p8_obj  = HEAP_BASE + 0x1200
    arr120  = HEAP_BASE + 0x1400
    arr118  = HEAP_BASE + 0x1800
    obj110  = HEAP_BASE + 0x1c00
    x2_ent  = HEAP_BASE + 0x1e00

    def stub_02a2ce50(ctx: StubCtx, _a):
        ctx.log.append(("02a2ce50", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))

    stubs_ae76c0 = {0x02a2cf90: stub_02a2cf90, 0x02a2ce50: stub_02a2ce50}
    for has_x24, f120, f118, bd, p20_nz, p40_110_nz, x19_arg in [
        (0, 1, 1, 1, 1, 1, 0x06550000),
        (1, 0, 0, 0, 0, 0, 0),
        (1, 1, 1, 0, 1, 1, 0),
        (1, 1, 1, 1, 1, 1, 0x06551234),
        (1, 1, 1, 1, 0, 0, 0x06551234),
    ]:
        e120 = arr120 + (2 << 7)
        e118 = arr118 + 3 * 0x70
        mem = {
            x2_ent + 8: u64(x22_prog if has_x24 else 0),
            ctx_obj + 8: u64(p8_obj),
            ctx_obj + 0x14: u16(3),
            ctx_obj + 0x16: u16(2),
            p8_obj + 0x110: u64(obj110),
            p8_obj + 0x118: u64(arr118),
            p8_obj + 0x120: u64(arr120),
            e120 + 8: u8(f120),
            e120 + 0x40: u64(0x06710000),
            e120 + 0x60: u64(0x180),
            e118 + 8: u8(f118),
            e118 + 0xd: u8(bd),
            e118 + 0xf: u8(4),
            e118 + 0x20: u64(0x06720000 if p20_nz else 0),
            obj110 + 0x40: u64(0x06730000 if p40_110_nz else 0),
            obj110 + 0x48: u64(0x200),
        }
        h.run_both(
            0x02ae76c0,
            x_in={0: ctx_obj, 1: draw_ctx, 2: x2_ent, 3: x19_arg, 4: 2, 5: 3},
            mem_init=mem,
            stubs=stubs_ae76c0,
            label=f"02ae76c0_x{has_x24}_f{f120}{f118}_b{bd}_p{p20_nz}{p40_110_nz}_c{1 if x19_arg else 0}",
        )


# ============================================================================
# Group 2 tests: 0x02addf10, 0x029cc2d0, 0x029cb730
# ============================================================================

def test_group2(h: Harness):
    # 5. 0x02addf10: gsys::ModelSceneEnv::writeFogLayerUBO
    fog_a = HEAP_BASE + 0x1000
    fog_b = HEAP_BASE + 0x1400
    ubo   = HEAP_BASE + 0x1800
    vtbl  = HEAP_BASE + 0x1a00
    custom_v20 = STUB_BASE + 0x0200

    def make_fog(en, col, dir_v, start, end, density):
        b = bytearray(0x200)
        b[0x58] = en
        struct.pack_into("<f", b, 0x128, start)
        struct.pack_into("<f", b, 0x148, end)
        struct.pack_into("<f", b, 0x168, density)
        struct.pack_into("<4f", b, 0x188, *col)
        struct.pack_into("<3f", b, 0x1b0, *dir_v)
        return bytes(b)

    def stub_029daa30(ctx: StubCtx, _a):
        slot = ctx.get_x(2)
        src  = ctx.get_x(3)
        # Read 16 bytes for color/vec3 slots, 4 bytes for scalar slots (slot%5 >= 2)
        rel = (slot - 0x0b) % 5
        nbytes = 16 if rel == 0 else (12 if rel == 1 else 4)
        payload = ctx.rd(src, nbytes)
        ctx.log.append(("029daa30", ctx.get_x(0), ctx.get_x(1), slot, payload, ctx.get_x(4), ctx.get_x(5)))

    def stub_custom_v20(ctx: StubCtx, _a):
        ctx.log.append(("custom_v20", ctx.get_x(0)))
        ctx.set_x(0, 0x100)

    stubs_fog = {0x029daa30: stub_029daa30, custom_v20: stub_custom_v20}

    cases_fog = [
        ("both_null_dad00", 0, 0, 0.25, 1.0, 0x029dad00, None, None),
        ("both_null_custom", 0, 0, 0.25, 0.0, custom_v20, None, None),
        ("a_only_c4910", fog_a, 0, 0.4, 0.0, 0x029c4910,
         make_fog(1, (0.2, 0.4, 0.6, 1.0), (1.0, 2.0, -3.0), 10.0, 110.0, 0.8), None),
        ("a_only_start0_neg0", fog_a, 0, 0.4, 0.0, 0x029dad00,
         make_fog(1, (0.1, 0.2, 0.3, 0.5), (0.0, 0.0, 0.0), 0.0, 50.0, 0.5), None),
        ("a_only_diff0", fog_a, 0, 0.4, 0.0, 0x029dad00,
         make_fog(1, (0.5, 0.5, 0.5, 1.0), (0.0, 1.0, 0.0), 25.0, 25.0, 0.75), None),
        ("b_only_a_disabled", fog_a, fog_b, 0.3, 0.0, 0x029dad00,
         make_fog(0, (1, 1, 1, 1), (1, 0, 0), 1, 2, 3),
         make_fog(1, (0.7, 0.2, 0.1, 0.9), (-2.0, 0.5, 4.0), 5.0, 85.0, 0.6)),
        ("blend_ab", fog_a, fog_b, 0.37, 1.0, 0x029dad00,
         make_fog(1, (0.2, 0.4, 0.6, 1.0), (1.0, 2.0, 3.0), 10.0, 210.0, 0.4),
         make_fog(1, (0.8, 0.1, 0.3, 0.5), (-0.5, 1.5, -2.5), 30.0, 130.0, 0.9)),
        ("nan_dir_sqrtf_fallback", fog_a, 0, 0.0, 0.0, 0x029dad00,
         make_fog(1, (0.2, 0.4, 0.6, 1.0), (float("nan"), 1.0, 0.0), -0.0, 100.0, 0.5), None),
    ]
    for name, fa, fb, t, s1_def, v20_va, ba, bb in cases_fog:
        mem = {
            ubo: u64(vtbl),
            ubo + 0x10: u64(0x06600000),
            ubo + 0x7c: u32(0x100),
            vtbl + 0x20: u64(v20_va),
        }
        if ba is not None:
            mem[fog_a] = ba
        if bb is not None:
            mem[fog_b] = bb
        h.run_both(
            0x02addf10,
            x_in={0: fa, 1: fb, 2: ubo, 3: 0x0b},
            s_in={0: t, 1: s1_def},
            mem_init=mem,
            stubs=stubs_fog,
            label=f"02addf10_{name}",
        )

    # 6. 0x029cc2d0: agl::TextureSampler::updateDescriptor
    desc  = HEAP_BASE + 0x1000
    gbuf  = HEAP_BASE + 0x1200
    view  = HEAP_BASE + 0x1300
    drv   = HEAP_BASE + 0x1500
    got_drv = h.got_ptr(0x0430dda0)

    def stub_029cbd10(ctx: StubCtx, _a):
        ctx.log.append(("029cbd10", ctx.get_x(0), struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]))

    def stub_029cbb90(ctx: StubCtx, _a):
        ctx.log.append(("029cbb90", ctx.get_x(0), struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0],
                        ctx.get_x(2), ctx.get_x(3), ctx.get_x(4)))
        ctx.set_x(0, 77)

    def stub_029cb730(ctx: StubCtx, _a):
        arg1 = ctx.rd(ctx.get_x(1), 0x18)
        ctx.log.append(("029cb730", ctx.get_x(0), arg1, ctx.get_x(2), ctx.get_x(3), ctx.get_x(4), ctx.get_x(5)))
        ctx.set_x(0, 42)

    stubs_cc2d0 = {
        0x029cbd10: stub_029cbd10,
        0x029cbb90: stub_029cbb90,
        0x029cb730: stub_029cb730,
    }

    def make_view(seed, diff_ignored=False):
        b = bytearray(0x20)
        for i in range(0x20):
            b[i] = (seed + i * 7) & 0xFF
        if diff_ignored:
            for i in range(0x0c, 0x1a):
                b[i] ^= 0xFF
            b[0x1f] ^= 0xFF
        return bytes(b)

    for case_name, old_id, gb_ptr, match_gbuf, match_view, diff_ign, x23, w5, w6 in [
        ("null_id_neg1", 0xffffffff, 0, False, False, False, 0, 0, 0),
        ("null_id_valid", 12, 0, False, False, False, 0, 0, 0),
        ("fast_hit_zero_calls", 15, 0x06700000, True, True, True, 0, 0, 1),
        ("fast_hit_with_x23", 15, 0x06700000, True, True, False, 0x06880000, 0, 1),
        ("forced_rebuild_w5w6", 15, 0x06700000, True, True, False, 0, 1, 1),
        ("miss_view_diff", 15, 0x06700000, True, False, False, 0, 0, 1),
        ("miss_new_slot", 0xffffffff, 0x06700000, False, False, False, 0, 0, 0),
        ("miss_gbuf_off0", 15, 0x06700000, True, True, False, 0, 0, 0),
        ("miss_gbuf_off4", 15, 0x06700000, True, True, False, 0, 0, 0),
    ]:
        d_bytes = bytearray([0xAA] * 0x50)
        struct.pack_into("<I", d_bytes, 0, old_id)
        d0 = 0x112 if case_name == "miss_gbuf_off0" else 0x111
        d4 = 0x223 if case_name == "miss_gbuf_off4" else 0x222
        struct.pack_into("<IIQQ", d_bytes, 8, d0, d4, 0x06700000 if match_gbuf else 0x06710000, 0x333)
        d_bytes[0x20:0x40] = make_view(10, diff_ignored=diff_ign)
        gb_bytes = struct.pack("<IIQQ", 0x111, 0x222, gb_ptr, 0x444)
        vw_bytes = make_view(10 if match_view else 20)
        mem = {got_drv: u64(drv), desc: bytes(d_bytes), gbuf: gb_bytes, view: vw_bytes}
        h.run_both(
            0x029cc2d0,
            x_in={0: desc, 1: gbuf, 2: view, 3: x23, 4: 0x06990000, 5: w5, 6: w6},
            mem_init=mem,
            check_ranges=[(desc, 0x50)],
            stubs=stubs_cc2d0,
            check_x0_w=True,
            label=f"029cc2d0_{case_name}",
        )

    # 7. 0x029cb730: agl::driver::NVNtexture::registerTexture
    mgr   = HEAP_BASE + 0x1000
    x20_h = HEAP_BASE + 0x1800
    tex_o = HEAP_BASE + 0x1900
    slots = HEAP_BASE + 0x1c00
    free_t = HEAP_BASE + 0x2000
    free_h = HEAP_BASE + 0x2200
    mapped_mem = HEAP_BASE + 0x2400

    nvn_tb_storage = STUB_BASE + 0x0300
    nvn_tb_size    = STUB_BASE + 0x0304
    nvn_tex_init   = STUB_BASE + 0x0308
    nvn_tex_label  = STUB_BASE + 0x030c
    nvn_pool_map   = STUB_BASE + 0x0310

    for res_id, old_ref, cap_c8, cap_a8 in [
        (105, 2, 4, 4),
        (500, 2, 4, 4),  # out of bounds of cnt368 -> fallback arr370
        (0xffffffff, 1, 4, 4),
        (0xffffffff, 1, 1, 1),  # full lists (cnt == cap)
        (0xffffffff, 3, 4, 4),
    ]:
        def _mk_stubs(rid):
            return {
                0x029cb570: lambda ctx, _a: (ctx.log.append(("029cb570", ctx.get_x(0), struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0])), ctx.set_x(0, x20_h)),
                0x029c8620: lambda ctx, _a: ctx.log.append(("029c8620", ctx.get_x(0), ctx.get_x(1))),
                nvn_tb_storage: lambda ctx, _a: ctx.log.append(("tbSetStorage", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
                nvn_tb_size: lambda ctx, _a: (ctx.log.append(("tbGetSize", ctx.get_x(0))), ctx.set_x(0, 0x1000)),
                nvn_tex_init: lambda ctx, _a: (ctx.log.append(("texInit", ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, 1)),
                nvn_tex_label: lambda ctx, _a: ctx.log.append(("texLabel", ctx.get_x(0), ctx.get_x(1))),
                0x029cb940: lambda ctx, _a: (ctx.log.append(("029cb940", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4))), ctx.set_x(0, rid)),
                0x029c3940: lambda ctx, _a: (ctx.log.append(("029c3940", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))), ctx.wr(ctx.get_x(0), struct.pack("<IIQ", 0x40, 0, 0x06770000))),
                0x029c3ad0: lambda ctx, _a: ctx.log.append(("029c3ad0", ctx.get_x(0), ctx.get_x(1))),
                nvn_pool_map: lambda ctx, _a: (ctx.log.append(("poolMap", ctx.get_x(0))), ctx.set_x(0, mapped_mem)),
                0x029c3a70: lambda ctx, _a: ctx.log.append(("029c3a70", ctx.get_x(0), ctx.get_x(1))),
                0x029a25a0: lambda ctx, _a: ctx.log.append(("cs_lock", ctx.get_x(0))),
                0x029a25c0: lambda ctx, _a: ctx.log.append(("cs_unlock", ctx.get_x(0))),
                0x029cca60: lambda ctx, _a: ctx.log.append(("029cca60", ctx.get_x(0), ctx.get_x(1))),
            }

        mgr_bytes = bytearray(0x660)
        struct.pack_into("<I", mgr_bytes, 0x368, 32)
        struct.pack_into("<Q", mgr_bytes, 0x370, slots)
        struct.pack_into("<H", mgr_bytes, 0x3da, 100)
        struct.pack_into("<IIQ", mgr_bytes, 0x3a8, 1, cap_a8, free_h)
        struct.pack_into("<IIQ", mgr_bytes, 0x3c8, 1, cap_c8, free_t)
        tex_bytes = bytearray(0xd0)
        struct.pack_into("<I", tex_bytes, 0xc0, old_ref)
        struct.pack_into("<H", tex_bytes, 0xc4, 7)

        mem = {
            got_drv: u64(drv),
            h.got_ptr(0x04318138): u64(nvn_tb_storage),
            h.got_ptr(0x04318128): u64(nvn_tb_size),
            h.got_ptr(0x04318250): u64(nvn_tex_init),
            h.got_ptr(0x04318268): u64(nvn_tex_label),
            h.got_ptr(0x042e7060): u64(nvn_pool_map),
            mgr: bytes(mgr_bytes),
            x20_h: u64(tex_o),
            tex_o: bytes(tex_bytes),
            gbuf: struct.pack("<IIQQ", 0x200, 0, 0x06880000, 0),
        }
        h.run_both(
            0x029cb730,
            x_in={0: mgr, 1: gbuf, 2: view, 3: 0x06771111, 4: 0x06772222, 5: 1},
            mem_init=mem,
            check_ranges=[(mgr, 0x660), (x20_h, 0x10), (tex_o, 0xd0), (slots, 0x200), (free_t, 0x40), (free_h, 0x40), (mapped_mem, 0x80)],
            stubs=_mk_stubs(res_id),
            check_x0=True,
            label=f"029cb730_id{res_id:x}_r{old_ref}_c{cap_c8}",
        )


# ============================================================================
# Group 3 tests: 0x029fa3d0, 0x02a6a8a0, 0x02a697f0, 0x02a28bd0, 0x02afa160,
#                0x02a08b00, 0x029d7540, 0x016636f0
# ============================================================================

def test_group3(h: Harness):
    # ---- 8. 0x029fa3d0: agl::fx::Bloom::drawBlur ----
    x0_blm   = HEAP_BASE + 0x1000
    draw_ctx = HEAP_BASE + 0x2000
    x19_arg  = HEAP_BASE + 0x2400
    p8_obj   = HEAP_BASE + 0x2800
    p10_obj  = HEAP_BASE + 0x3000
    prog0    = HEAP_BASE + 0x3800
    prog1    = HEAP_BASE + 0x3a00
    prog2    = HEAP_BASE + 0x3c00
    u_locs   = HEAP_BASE + 0x3e00
    s_locs   = HEAP_BASE + 0x4000
    ubo_mgr  = HEAP_BASE + 0x4200
    nvn_upd  = STUB_BASE + 0x0400

    def _mk_prog(lock_val=0):
        b = bytearray(0x80)
        struct.pack_into("<I", b, 0x14, lock_val)
        struct.pack_into("<I4xQ", b, 0x30, 12, u_locs)
        struct.pack_into("<I4xQ", b, 0x60, 8, s_locs)
        return bytes(b)

    ul_bytes = bytearray(0x18 * 12)
    for k in range(12):
        struct.pack_into("<i", ul_bytes, k * 0x18, k * 16)
    sl_bytes = bytearray(0x18 * 8)
    for k in range(8):
        struct.pack_into("<I", sl_bytes, k * 0x18, 100 + k)

    def stub_29d5320(ctx: StubCtx, _a):
        ctx.log.append(("029d5320", ctx.get_x(0), ctx.get_x(1)))

    def stub_29a2f90(ctx: StubCtx, _a):
        ctx.log.append(("029a2f90", ctx.get_x(0)))
        # Clear busy bit on all progs so spin terminates after 1 iteration
        for pa in (prog0, prog1, prog2, HEAP_BASE + 0x3900, HEAP_BASE + 0x3900 + 0x190):
            ctx.wr(pa + 0x14, u32(0))

    stubs_bloom = {
        0x029a6380: lambda ctx, _a: ctx.log.append(("029a6380", ctx.rd(ctx.get_x(0), 0x74), ctx.get_x(1))),
        0x01667160: lambda ctx, _a: ctx.log.append(("01667160", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3))),
        0x029d1000: lambda ctx, _a: (ctx.log.append(("029d1000", ctx.get_x(0))), ctx.wr(ctx.get_x(0) + 0xd4, struct.pack("<HB", 2, 7))),
        0x029d4d90: lambda ctx, _a: ctx.log.append(("029d4d90", ctx.get_x(0), ctx.get_x(1))),
        0x029f9be0: lambda ctx, _a: ctx.log.append(("029f9be0", ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4))),
        0x02a09be0: lambda ctx, _a: ctx.log.append(("02a09be0", ctx.get_x(0), ctx.get_x(1))),
        0x029d1360: lambda ctx, _a: ctx.log.append(("029d1360", ctx.get_x(0), ctx.get_x(1))),
        0x029d9dc0: lambda ctx, _a: ctx.log.append(("029d9dc0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4))),
        0x029fb510: lambda ctx, _a: ctx.log.append(("029fb510", ctx.get_x(1), ctx.get_x(2), ctx.get_x(3))),
        0x029fb9b0: lambda ctx, _a: ctx.log.append(("029fb9b0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
        0x029cc130: lambda ctx, _a: ctx.log.append(("029cc130", ctx.get_x(0))),
        0x029d5320: stub_29d5320,
        0x029a2f90: stub_29a2f90,
        nvn_upd: lambda ctx, _a: ctx.log.append(("nvnUpdUBO", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4), ctx.rd(ctx.get_x(5), ctx.get_x(4)))),
    }

    for cname, loop_cnt, b118, s238, b198, b580, b30, b98, lock_v in [
        ("loop0", 0, 0, 0.0, 0, 0, 0, 0, 0),
        ("fl1_neg_frac", 2, 1, 0.5, 0, 1, 0, 0, 0),
        ("fl0_b580_0", 3, 1, -0.5, 0, 0, 0, 0, 0),
        ("fl0_b580_1_b30_0", 3, 1, 1.5, 0, 1, 0, 1, 1),
        ("fl0_b580_1_b30_1_spin", 2, 0, 0.0, 0, 1, 1, 0, 0x80000001),
        ("fl1_zero", 2, 1, 0.0, 0, 1, 0, 0, 0),
        ("fl0_neg1_b198_1", 2, 1, -1.0, 1, 1, 0, 0, 0),
        ("fl0_nan_s238", 2, 1, float("nan"), 0, 1, 0, 0, 0),
    ]:
        x0_b = bytearray(0x900)
        x0_b[0x188] = 1
        struct.pack_into("<f", x0_b, 0x8c4, 1.25)
        p8_b = bytearray(0x600)
        struct.pack_into("<HH", p8_b, 0x30, 320, 180)
        struct.pack_into("<H", p8_b, 0x3a, 3)
        struct.pack_into("<HH", p8_b, 0x358, 160, 90)
        struct.pack_into("<H", p8_b, 0x362, 1)
        p8_b[0x361] = loop_cnt
        p8_b[0x531] = 4
        struct.pack_into("<Q", p8_b, 0x408, 0x06670000)
        p10_b = bytearray(0x600)
        p10_b[0x18] = 1
        p10_b[0x38] = 1
        p10_b[0x58] = 1
        p10_b[0x98] = b98
        p10_b[0x118] = b118
        p10_b[0x198] = b198
        p10_b[0x580] = b580
        struct.pack_into("<Q", p10_b, 0x548, 0x06700000)
        struct.pack_into("<f", p10_b, 0x1b8, 0.2)
        struct.pack_into("<f", p10_b, 0x1d8, 0.8)
        struct.pack_into("<f", p10_b, 0x1f8, 1.5)
        struct.pack_into("<f", p10_b, 0x218, 0.9)
        struct.pack_into("<f", p10_b, 0x238, s238)
        struct.pack_into("<f", p10_b, 0x258, 2.5)
        struct.pack_into("<QQQ", p10_b, 0x4d8, prog0, prog1, prog2)

        x19_b = bytearray(0x40)
        struct.pack_into("<QQ", x19_b, 8, p8_obj, p10_obj)
        struct.pack_into("<ff", x19_b, 0x20, 0.5, 2.0)
        x19_b[0x30] = b30

        mem = {
            x0_blm: bytes(x0_b),
            draw_ctx + 0xc0: u64(0x06660000),
            x19_arg: bytes(x19_b),
            p8_obj: bytes(p8_b),
            p10_obj: bytes(p10_b),
            prog0: _mk_prog(lock_v),
            prog1: _mk_prog(0),
            prog2: _mk_prog(0),
            u_locs: bytes(ul_bytes),
            s_locs: bytes(sl_bytes),
            h.got_ptr(0x042d1150): u64(19200000),
            h.got_ptr(0x04319bc8): u64(ubo_mgr),
            h.got_ptr(0x04318898): u64(nvn_upd),
            ubo_mgr + 0x18: u64(0x200),
            ubo_mgr + 0x70: u64(0x06590000),
        }
        h.run_both(
            0x029fa3d0,
            x_in={0: x0_blm, 1: draw_ctx, 2: x19_arg},
            mem_init=mem,
            check_ranges=[(p8_obj, 0x600), (x19_arg, 0x40)],
            stubs=stubs_bloom,
            label=f"029fa3d0_{cname}",
        )

    # ---- 9. 0x02a6a8a0: agl::fx::DepthOfField::drawCoc ----
    dof_obj  = HEAP_BASE + 0x1000
    dof_cfg  = HEAP_BASE + 0x1900
    dof_arr  = HEAP_BASE + 0x2200
    dof_cfg_arr = HEAP_BASE + 0x1800
    sh_mgr   = HEAP_BASE + 0x3000
    sh_arr   = HEAP_BASE + 0x3100
    sh_ent   = HEAP_BASE + 0x3400
    sh_hdr   = HEAP_BASE + 0x3500
    sh_vars  = HEAP_BASE + 0x3600
    sh_progs = HEAP_BASE + 0x3900
    quad_mgr = HEAP_BASE + 0x4500
    rb_vtbl  = HEAP_BASE + 0x4c00
    vfn38_st = STUB_BASE + 0x0500
    nvn_get_addr = STUB_BASE + 0x0504
    nvn_draw_el  = STUB_BASE + 0x0508

    sh_vars_b = bytearray(8 * 0x38)
    for k in range(8):
        struct.pack_into("<H", sh_vars_b, k * 0x38 + 0x30, 1 << k)

    sh_progs_b = bytearray(4 * 0x190)
    for k in range(4):
        struct.pack_into("<I4xQ", sh_progs_b, k * 0x190 + 0x30, 12, u_locs)
        struct.pack_into("<I4xQ", sh_progs_b, k * 0x190 + 0x60, 8, s_locs)

    stubs_coc = {
        0x029a6380: lambda ctx, _a: ctx.log.append(("029a6380", ctx.rd(ctx.get_x(0), 0x74), ctx.get_x(1))),
        0x029d4d90: lambda ctx, _a: ctx.log.append(("029d4d90", ctx.get_x(0), ctx.get_x(1))),
        0x029d9dc0: lambda ctx, _a: ctx.log.append(("029d9dc0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4))),
        0x029a9960: lambda ctx, _a: ctx.log.append(("029a9960", ctx.rd(ctx.get_x(0), 0x24), ctx.get_x(1), ctx.get_x(2))),
        0x029d1360: lambda ctx, _a: ctx.log.append(("029d1360", ctx.get_x(0), ctx.get_x(1))),
        0x029d5320: stub_29d5320,
        0x029a2f90: stub_29a2f90,
        vfn38_st: lambda ctx, _a: ctx.log.append(("vfn38", ctx.get_x(0), ctx.get_x(1))),
        nvn_upd: lambda ctx, _a: ctx.log.append(("nvnUpdUBO", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4), ctx.rd(ctx.get_x(5), ctx.get_x(4)))),
        nvn_get_addr: lambda ctx, _a: (ctx.log.append(("nvnBufAddr", ctx.get_x(0))), ctx.set_x(0, 0x06888000)),
        nvn_draw_el: lambda ctx, _a: ctx.log.append(("nvnDrawEl", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4))),
    }

    for cname, w3_fl, cfg450, cfg490, s_pos, quad_cnt, dev_ori, loc_neg1, lk_val in [
        ("var0_quad6", 0, 0, 0, True, 6, 0, False, 0),
        ("var_all_quad0", 1, 1, 1, True, 0, 1, False, 1),
        ("var_neg_s_spin", 1, 0, 1, False, 3, 2, True, 0x80000001),
        ("dev_ori_oob", 0, 0, 0, True, 3, 6, False, 0),
    ]:
        dof_b = bytearray(0x800)
        struct.pack_into("<I", dof_b, 0x18, 1)
        dof_b[0x4e0] = 1 if w3_fl else 0
        dof_b[0x500] = 0
        struct.pack_into("<f", dof_b, 0x560, 0.75)
        struct.pack_into("<f", dof_b, 0x5a0, 1.5)
        struct.pack_into("<3f", dof_b, 0x5b0, 0.25, 0.5, 0.75)
        struct.pack_into("<I4xQ", dof_b, 0x5c0, 2, dof_arr)
        struct.pack_into("<I4xQ", dof_b, 0x5d0, 2, dof_cfg_arr)

        cfg_b = bytearray(0x520)
        struct.pack_into("<f", cfg_b, 0x18, 10.0)
        struct.pack_into("<f", cfg_b, 0x38, 20.0 if s_pos else -5.0)
        struct.pack_into("<f", cfg_b, 0x58, 0.3)
        struct.pack_into("<f", cfg_b, 0xc0, 50.0)
        struct.pack_into("<f", cfg_b, 0xe0, 40.0 if s_pos else 0.0)
        struct.pack_into("<f", cfg_b, 0x100, 0.6)
        cfg_b[0x168] = 1
        struct.pack_into("<f", cfg_b, 0x188, 1.0)
        struct.pack_into("<f", cfg_b, 0x1a8, 5.0)
        struct.pack_into("<f", cfg_b, 0x1c8, 0.5 if s_pos else 0.0)
        struct.pack_into("<f", cfg_b, 0x1e8, 0.8)
        cfg_b[0x208] = 1
        struct.pack_into("<f", cfg_b, 0x228, 2.0)
        struct.pack_into("<f", cfg_b, 0x248, 8.0)
        struct.pack_into("<f", cfg_b, 0x268, 0.4 if s_pos else -1.0)
        cfg_b[0x2a8] = 0
        struct.pack_into("<f", cfg_b, 0x2c8, 3.0)
        struct.pack_into("<f", cfg_b, 0x2e8, 9.0)
        struct.pack_into("<f", cfg_b, 0x308, 0.1)
        struct.pack_into("<f", cfg_b, 0x328, 0.2)
        struct.pack_into("<I", cfg_b, 0x450, cfg450)
        cfg_b[0x490] = cfg490

        ent_b = bytearray(0x838)
        struct.pack_into("<HH", ent_b, 0x1f0, 640, 360)
        struct.pack_into("<Q", ent_b, 0x380, rb_vtbl)
        struct.pack_into("<HH", ent_b, 0x528, 320, 180)
        struct.pack_into("<f", ent_b, 0x7fc, 2.0)
        struct.pack_into("<ff", ent_b, 0x800, 0.1, 100.0)

        hdr_b = bytearray(0x40)
        struct.pack_into("<Q", hdr_b, 0x18, sh_progs)
        struct.pack_into("<I4xQ", hdr_b, 0x20, 4, sh_progs)
        struct.pack_into("<I4xQ", hdr_b, 0x30, 8, sh_vars)

        qm_b = bytearray(0x500)
        struct.pack_into("<III", qm_b, 0x460, 1, 4, quad_cnt)
        struct.pack_into("<I", qm_b, 0x480, quad_cnt)

        sh_p_local = bytearray(sh_progs_b)
        struct.pack_into("<I", sh_p_local, 0x14, lk_val)
        ul_local = bytearray(ul_bytes)
        if loc_neg1:
            for k in range(12):
                struct.pack_into("<i", ul_local, k * 0x18, -1)

        mem = {
            dof_obj: bytes(dof_b),
            dof_cfg_arr: u64(dof_cfg),
            dof_cfg_arr + 8: u64(dof_cfg),
            dof_cfg: bytes(cfg_b),
            dof_arr: bytes(ent_b),
            draw_ctx + 0xc0: u64(0x06660000),
            rb_vtbl + 0x38: u64(vfn38_st),
            h.got_ptr(0x042e8c28): u64(sh_mgr),
            sh_mgr + 8: u32(0x50),
            sh_mgr + 0x10: u64(sh_arr),
            sh_arr + 0x1f0: u64(sh_ent),
            sh_ent + 8: u64(sh_hdr),
            sh_hdr: bytes(hdr_b),
            sh_vars: bytes(sh_vars_b),
            sh_progs: bytes(sh_p_local),
            u_locs: bytes(ul_local),
            s_locs: bytes(sl_bytes),
            h.got_ptr(0x042d1150): u64(19200000),
            h.got_ptr(0x04319bc8): u64(ubo_mgr),
            h.got_ptr(0x04318898): u64(nvn_upd),
            ubo_mgr + 0x18: u64(0x200),
            ubo_mgr + 0x70: u64(0x06590000),
            h.got_ptr(0x042e8368): u64(quad_mgr),
            quad_mgr: bytes(qm_b),
            h.got_ptr(0x042e7890): u64(nvn_get_addr),
            h.got_ptr(0x042e7898): u64(nvn_draw_el),
            h.got_ptr(0x04319870): u32(dev_ori),
        }
        h.run_both(
            0x02a6a8a0,
            x_in={0: dof_obj, 1: draw_ctx, 2: 0, 3: w3_fl},
            mem_init=mem,
            check_ranges=[(dof_arr, 0x838)],
            stubs=stubs_coc,
            label=f"02a6a8a0_{cname}",
        )

    # ---- 10. 0x02a697f0: agl::fx::DepthOfField::draw ----
    x24_arg = HEAP_BASE + 0x5000
    fb_orig = HEAP_BASE + 0x5100
    vp_orig = HEAP_BASE + 0x5200
    tex_pool_alloc_base = [HEAP_BASE + 0x6000]
    ext_tex = HEAP_BASE + 0x5400
    sh_200_ent = HEAP_BASE + 0x5600
    sh_200_hdr = HEAP_BASE + 0x5640

    def _run_dof_draw(cname, en7d8, mask8, w21, pool_ok, vp_w, f7e0, mode418, bmode, w27, dbg_mask, has_ext, a0_val=0.25):
        def stub_alloc_tex(ctx: StubCtx, _a):
            alloc_idx = sum(1 for e in ctx.log if e[0] == "02a48800")
            s_va = struct.unpack("<Q", ctx.rd(ctx.get_x(2) + 8, 8))[0]
            ctx.log.append((
                "02a48800", ctx.get_x(0), ctx.get_x(1), s_va,
                ctx.get_x(3), ctx.get_x(4), ctx.get_x(5), ctx.get_x(6), ctx.get_x(7),
                struct.unpack("<I", ctx.rd(ctx.get_sp(), 4))[0],
                ctx.rd(ctx.get_sp() + 8, 1)[0],
            ))
            out = HEAP_BASE + 0x6000 + alloc_idx * 0x100
            ctx.wr(out + 0x30, struct.pack("<HH", max(1, ctx.get_x(4) & 0xFFFF), max(1, ctx.get_x(5) & 0xFFFF)))
            ctx.set_x(0, out)

        stubs_dof = dict(stubs_coc)
        stubs_dof.update({
            0x02a485b0: lambda ctx, _a: (ctx.log.append(("02a485b0", ctx.get_x(0))), ctx.set_x(0, 1 if pool_ok else 0)),
            0x02a48630: lambda ctx, _a: ctx.log.append(("02a48630", ctx.get_x(0))),
            0x02a48800: stub_alloc_tex,
            0x02a488b0: lambda ctx, _a: ctx.log.append(("02a488b0", ctx.get_x(0), ctx.get_x(1))),
            0x029d9c00: lambda ctx, _a: ctx.log.append(("029d9c00", ctx.get_x(0), ctx.get_x(1))),
            0x029db560: lambda ctx, _a: ctx.log.append(("029db560", ctx.get_x(0), ctx.get_x(1))),
            0x01667160: lambda ctx, _a: ctx.log.append(("01667160", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3))),
            0x02a6a8a0: lambda ctx, _a: ctx.log.append(("02a6a8a0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3))),
            0x02a6b420: lambda ctx, _a: ctx.log.append(("02a6b420", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_s_bits(0))),
            0x02a6b9d0: lambda ctx, _a: ctx.log.append(("02a6b9d0", ctx.get_x(1), ctx.get_x(2), ctx.rd(ctx.get_x(3), 16), ctx.rd(ctx.get_x(4), 16))),
            0x02a6bb50: lambda ctx, _a: ctx.log.append(("02a6bb50", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
            0x02a6c130: lambda ctx, _a: ctx.log.append(("02a6c130", ctx.get_x(0), ctx.get_x(1))),
            0x02a6c1c0: lambda ctx, _a: ctx.log.append(("02a6c1c0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3))),
            0x02a048d0: lambda ctx, _a: ctx.log.append(("02a048d0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.rd(ctx.get_x(3), 8), ctx.rd(ctx.get_x(4), 32), ctx.get_s_bits(0), ctx.get_s_bits(1))),
        })

        dof_b = bytearray(0x800)
        struct.pack_into("<I", dof_b, 8, mask8)
        struct.pack_into("<I", dof_b, 0x18, 1)
        struct.pack_into("<I", dof_b, 0x418, mode418)
        dof_b[0x520] = 1 if (mode418 == 0) else 0
        struct.pack_into("<H", dof_b, 0x5ac, dbg_mask)
        struct.pack_into("<I4xQ", dof_b, 0x5c0, 2, dof_arr)
        struct.pack_into("<I4xQ", dof_b, 0x5d0, 2, dof_cfg_arr)
        dof_b[0x7d8] = en7d8
        struct.pack_into("<H", dof_b, 0x7e0, f7e0)

        cfg_b = bytearray(0x520)
        struct.pack_into("<4f", cfg_b, 0x78, 0.9, 0.8, 0.7, 0.6)
        struct.pack_into("<f", cfg_b, 0xa0, a0_val)
        cfg_b[0x168] = 1
        struct.pack_into("<f", cfg_b, 0x188, 1.0)
        struct.pack_into("<f", cfg_b, 0x1a8, 2.0)
        cfg_b[0x208] = 1
        struct.pack_into("<f", cfg_b, 0x228, 3.0)
        struct.pack_into("<f", cfg_b, 0x248, 4.0)
        cfg_b[0x2a8] = 1
        struct.pack_into("<f", cfg_b, 0x2c8, 5.0)
        struct.pack_into("<f", cfg_b, 0x2e8, 6.0)
        for k, off in enumerate((0x348, 0x370, 0x398, 0x3c0)):
            struct.pack_into("<4f", cfg_b, off, 0.1 * (k + 1), 0.2 * (k + 1), 0.3 * (k + 1), 1.0)
        struct.pack_into("<I", cfg_b, 0x408, bmode)

        ent_b = bytearray(0x838)
        struct.pack_into("<Q", ent_b, 0x380, rb_vtbl)
        struct.pack_into("<HB", ent_b, 0x5c4, 1, 2)
        struct.pack_into("<HB", ent_b, 0x7c4, 1, 2)
        struct.pack_into("<Q", ent_b, 0x7e8, ext_tex if has_ext else 0)
        struct.pack_into("<ff", ent_b, 0x7f0, 0.5, 1.0)
        struct.pack_into("<ff", ent_b, 0x800, 0.25, 10.0)

        fb_b = bytearray(0x80)
        struct.pack_into("<Q", fb_b, 0, rb_vtbl)
        struct.pack_into("<ff", fb_b, 0x08, 1280.0, 720.0)
        struct.pack_into("<4f", fb_b, 0x10, 0.0, 0.0, 1280.0, 720.0)
        struct.pack_into("<Q", fb_b, 0x20, 0x06610000)
        struct.pack_into("<Q", fb_b, 0x60, 0x06620000)

        vp_b = bytearray(0x28)
        struct.pack_into("<4f", vp_b, 0x08, 0.0, 0.0, vp_w, 720.0)
        struct.pack_into("<I", vp_b, 0x18, 0)

        x24_b = bytearray(0x30)
        struct.pack_into("<QQQQ", x24_b, 0, fb_orig, vp_orig, 0, 0)
        x24_b[0x20] = 1
        struct.pack_into("<Q", x24_b, 0x28, 0x06630000)

        qm_b = bytearray(0x500)
        struct.pack_into("<III", qm_b, 0x460, 1, 4, 6)
        struct.pack_into("<I", qm_b, 0x480, 6)

        mem = {
            dof_obj: bytes(dof_b),
            dof_cfg_arr: u64(dof_cfg),
            dof_cfg_arr + 8: u64(dof_cfg),
            dof_cfg: bytes(cfg_b),
            dof_arr: bytes(ent_b),
            x24_arg: bytes(x24_b),
            fb_orig: bytes(fb_b),
            vp_orig: bytes(vp_b),
            ext_tex + 0x30: struct.pack("<HH", 320, 180),
            draw_ctx + 0xc0: u64(0x06660000),
            rb_vtbl + 0x38: u64(vfn38_st),
            h.got_ptr(0x042d1b78): u64(HEAP_BASE + 0x5700),
            HEAP_BASE + 0x5718: u64(0x06690000),
            h.got_ptr(0x042e8360): u64(HEAP_BASE + 0x5800),
            h.got_ptr(0x042e8c28): u64(sh_mgr),
            sh_mgr + 8: u32(0x50),
            sh_mgr + 0x10: u64(sh_arr),
            sh_arr + 0x200: u64(sh_200_ent),
            sh_arr + 0x208: u64(sh_progs),
            sh_200_ent + 8: u64(sh_200_hdr),
            sh_200_hdr + 0x28: u64(sh_progs),
            sh_progs: bytes(sh_progs_b),
            u_locs: bytes(ul_bytes),
            s_locs: bytes(sl_bytes),
            h.got_ptr(0x042e8368): u64(quad_mgr),
            quad_mgr: bytes(qm_b),
            h.got_ptr(0x042e7890): u64(nvn_get_addr),
            h.got_ptr(0x042e7898): u64(nvn_draw_el),
            h.got_ptr(0x04319870): u32(0),
        }
        h.run_both(
            0x02a697f0,
            x_in={0: dof_obj, 1: draw_ctx, 2: w21, 3: x24_arg, 4: w27},
            mem_init=mem,
            check_ranges=[(dof_arr, 0x838)],
            stubs=stubs_dof,
            label=f"02a697f0_{cname}",
        )

    _run_dof_draw("disabled", 0, 1, 0, True, 1280.0, 0, 0, 0, 0, 0, False)
    _run_dof_draw("mask_miss", 1, 0, 0, True, 1280.0, 0, 0, 0, 0, 0, False)
    _run_dof_draw("mask_neg1_zero", 1, 0, 0xffffffff, True, 1280.0, 0, 0, 0, 0, 0, False)
    _run_dof_draw("pool_fail", 1, 1, 0, False, 1280.0, 0, 0, 0, 0, 0, False)
    _run_dof_draw("too_small", 1, 1, 0, True, 32.0, 0, 0, 0, 0, 0, False)
    _run_dof_draw("full_5mip_reduce_m0", 1, 1, 0, True, 1280.0, 0x80, 0, 2, 0, 0x70, True)
    _run_dof_draw("full_mipmapped_m1_lt", 1, 1, 0, True, 1280.0, 0x40, 1, 1, 0, 0x00, False, a0_val=0.2)
    _run_dof_draw("full_mipmapped_m1_ge_skip", 1, 1, 0, True, 1280.0, 0x60, 1, 0, 1, 0x00, False, a0_val=0.75)
    _run_dof_draw("full_mode2_f7e0_1c", 1, 1, 0, True, 1280.0, 0x1c, 2, 2, 0, 0x00, False)

    # ---- 11. 0x02a28bd0: agl::RenderDisplay::executeDisplayLists ----
    disp  = HEAP_BASE + 0x1000
    d6d8  = HEAP_BASE + 0x2000
    src_l = HEAP_BASE + 0x2100
    dst_b = HEAP_BASE + 0x2200
    out_l = HEAP_BASE + 0x4000
    dl_in = HEAP_BASE + 0x4100
    nvn_call_cmd = STUB_BASE + 0x0600

    stubs_dl = {
        0x02a29350: lambda ctx, _a: (ctx.log.append(("02a29350", ctx.get_x(0), ctx.get_x(1))), ctx.wr(ctx.get_x(1) + 0x24, u32(0x100 + (ctx.get_x(0) & 0xFF)))),
        nvn_call_cmd: lambda ctx, _a: ctx.log.append(("nvnCallCmds", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
        0x029ce0f0: lambda ctx, _a: ctx.log.append(("029ce0f0", ctx.get_x(0), ctx.get_x(1))),
        0x029ca150: lambda ctx, _a: ctx.log.append(("029ca150", ctx.get_x(0), ctx.get_x(1))),
    }

    for cname, w2_reb, flg112, flg711, n_in, init_max in [
        ("rebuild_nvn_5", 1, 0, 0x60, 5, 100),
        ("norebuild_nvn_1", 0, 0, 0x00, 1, 99999),
        ("rebuild_ce0f0_3", 1, 4, 0x20, 3, 0),
        ("empty_0", 1, 0, 0x40, 0, 50),
    ]:
        disp_b = bytearray(0xd00)
        struct.pack_into("<Q", disp_b, 0x6d8, d6d8)
        disp_b[0x711] = flg711
        struct.pack_into("<Q", disp_b, 0x760, init_max)
        struct.pack_into("<I", disp_b, 0xc28, n_in)
        struct.pack_into("<Q", disp_b, 0xc30, src_l)
        struct.pack_into("<I", disp_b, 0xc38, 8)
        struct.pack_into("<Q", disp_b, 0xc40, dst_b)
        struct.pack_into("<I", disp_b, 0xc48, n_in)
        struct.pack_into("<Q", disp_b, 0xc50, out_l)

        mem = {
            disp: bytes(disp_b),
            d6d8 + 0x112: u8(flg112),
            draw_ctx + 0xc0: u64(0x06660000),
            h.got_ptr(0x042e71c8): u64(nvn_call_cmd),
            h.got_ptr(0x0430dda0): u64(0x06770000),
        }
        for i in range(n_in):
            dl_i = dl_in + i * 0x300
            mem[src_l + i * 8] = u64(dl_i)
            mem[out_l + i * 8] = u64(dl_i)
            mem[dl_i + 0x24] = u32(0x40 + i * 0x10)
            mem[dl_i + 0x258] = u8(1 if (i != 2) else 0)

        h.run_both(
            0x02a28bd0,
            x_in={0: disp, 1: draw_ctx, 2: w2_reb},
            mem_init=mem,
            check_ranges=[(disp + 0x750, 0x20), (disp + 0xc40, 0x20), (out_l, 0x40)],
            stubs=stubs_dl,
            label=f"02a28bd0_{cname}",
        )

    # ---- 12. 0x02afa160: gsys::ModelScene::sortAndDispatchStage2 ----
    sc_obj = HEAP_BASE + 0x1000
    stubs_sort = {
        0x02a09530: lambda ctx, _a: ctx.log.append(("02a09530", ctx.get_x(0), ctx.get_x(1))),
        0x029b6380: lambda ctx, _a: ctx.log.append(("029b6380", ctx.get_x(0))),
        0x02af9410: lambda ctx, _a: ctx.log.append(("02af9410", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4), ctx.get_x(5))),
    }
    for f4 in (0x00, 0x10, 0xff):
        sc_b = bytearray(0x160)
        struct.pack_into("<I", sc_b, 0xd0, 0xdeadbeef)
        struct.pack_into("<H", sc_b, 0xea, 0x123)
        sc_b[0xf4] = f4
        struct.pack_into("<I", sc_b, 0x130, 42)
        sc_b[0x146] = 5
        h.run_both(
            0x02afa160,
            x_in={0: sc_obj, 1: 0x06554321},
            mem_init={sc_obj: bytes(sc_b)},
            check_ranges=[(sc_obj, 0x160)],
            stubs=stubs_sort,
            label=f"02afa160_f{f4:x}",
        )

    # ---- 13. 0x02a08b00: agl::RenderBuffer::allocFBWrapper ----
    sp0 = h.sp_init()
    def stub_02a08370(ctx: StubCtx, _a):
        sp = ctx.get_sp()
        ctx.log.append((
            "02a08370",
            ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3),
            ctx.get_x(4), ctx.get_x(5), ctx.get_x(6), ctx.get_x(7),
            struct.unpack("<I", ctx.rd(sp + 0x00, 4))[0],
            struct.unpack("<I", ctx.rd(sp + 0x08, 4))[0],
            struct.unpack("<I", ctx.rd(sp + 0x10, 4))[0],
            struct.unpack("<Q", ctx.rd(sp + 0x18, 8))[0],
            ctx.rd(sp + 0x20, 1)[0],
            struct.unpack("<I", ctx.rd(sp + 0x28, 4))[0],
            ctx.rd(sp + 0x30, 1)[0],
            ctx.rd(sp + 0x38, 1)[0],
        ))
        ctx.set_x(0, 0x06543210)

    for w6_val, st10, st20 in [(0, 0x11, 0), (1, 0x22, 1), (7, 0x33, 0xfe), (0, 0x44, 0xff)]:
        h.run_both(
            0x02a08b00,
            x_in={0: 0x06410000, 1: 0x06420000, 2: 0x06430000, 3: 0x1a, 4: 640, 5: 360, 6: w6_val, 7: 0x06440000},
            mem_init={sp0 + 0x00: u32(st10), sp0 + 0x10: u8(st20)},
            stubs={0x02a08370: stub_02a08370},
            check_x0=True,
            label=f"02a08b00_w6_{w6_val}_s{st20:x}",
        )

    # ---- 14. 0x029d7540: agl::TextureData::initialize ----
    td_obj = HEAP_BASE + 0x1000
    for fmt3a, w6_mip, max_m, flag_b in [
        (5, 4, 8, 0),
        (6, 4, 8, 1),
        (4, 0, 8, 0),
        (4, 3, 8, 1),
        (7, 10, 4, 2),
        (7, 0xffffffff, 4, 3),
    ]:
        def _mk_td_stubs(f3a, mm):
            return {
                0x029c83b0: lambda ctx, _a: (ctx.log.append(("029c83b0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4), ctx.get_x(5))), ctx.wr(ctx.get_x(0) + 0x0a, u16(f3a))),
                0x029d7660: lambda ctx, _a: (ctx.log.append(("029d7660", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3))), ctx.wr(ctx.get_x(0) + 0x9a, u8(mm))),
                0x029c8580: lambda ctx, _a: ctx.log.append(("029c8580", ctx.get_x(0))),
            }
        td_init = bytearray([0xCC] * 0xb0)
        h.run_both(
            0x029d7540,
            x_in={0: td_obj, 1: 1, 2: 0x1a, 3: 512, 4: 256, 5: 1, 6: w6_mip, 7: 0},
            mem_init={td_obj: bytes(td_init), sp0 + 0x00: u32(3), sp0 + 0x08: u8(flag_b)},
            check_ranges=[(td_obj, 0xb0)],
            stubs=_mk_td_stubs(fmt3a, max_m),
            label=f"029d7540_f{fmt3a}_m{w6_mip & 0xff}_b{flag_b}",
        )

    # ---- 15. 0x016636f0: agl::RenderTargetColor::applyTextureData ----
    rtc_obj = HEAP_BASE + 0x1000
    tex_src = HEAP_BASE + 0x1200
    rtc_vt  = HEAP_BASE + 0x1400
    vfn10   = STUB_BASE + 0x0700

    stubs_rtc = {
        0x029cc190: lambda ctx, _a: ctx.log.append(("029cc190", ctx.get_x(0))),
        0x029cc200: lambda ctx, _a: ctx.log.append(("029cc200", ctx.get_x(0), ctx.get_x(1))),
        vfn10: lambda ctx, _a: ctx.log.append(("vfn10", ctx.get_x(0))),
    }
    src_b = bytes([(i * 29 + 5) & 0xFF for i in range(0xb0)])
    for d4_init, w3_in, d6_init, w2_in in [
        (5, 5, 2, 2),
        (5, 6, 2, 2),
        (5, 5, 2, 3),
        (5, 0x10005, 2, 0x102),
    ]:
        rtc_b = bytearray([0xEE] * 0xe0)
        struct.pack_into("<Q", rtc_b, 0, rtc_vt)
        struct.pack_into("<IHB", rtc_b, 0xd0, 0x10, d4_init, d6_init)
        h.run_both(
            0x016636f0,
            x_in={0: rtc_obj, 1: tex_src, 2: w2_in, 3: w3_in},
            mem_init={rtc_obj: bytes(rtc_b), tex_src: src_b, rtc_vt + 0x10: u64(vfn10)},
            check_ranges=[(rtc_obj, 0xe0)],
            stubs=stubs_rtc,
            label=f"016636f0_d4_{d4_init}_{w3_in:x}_d6_{d6_init}_{w2_in:x}",
        )


# ============================================================================
# Non-standalone cross-TU strong link + registration + direct-call wiring test
# ============================================================================

def test_cross_tu_link_and_register(tmp_dir: Path, table_pcs: set[int]):
    (tmp_dir / "rt.h").write_text(
        '#include_next "rt.h"\n'
        '#undef ACNH_HOT\n'
        '#define ACNH_HOT\n'
        '#ifndef ACNH_COLD\n'
        '#define ACNH_COLD\n'
        '#endif\n'
    )
    mock_c = tmp_dir / "mock_rt_t49.c"
    mock_c.write_text(r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cpu.h"
#include "game_hot_hle.h"

typedef void (*HostFn)(Cpu *);
extern void game_hot_hle_t49_register(void);
extern const GameHotHleEntry *game_hot_hle_t49_entries(uint32_t *out_count);
extern void game_hot_hle_t13_fld_register(void);
extern void game_hot_hle_t45_render_eui_k_register(void);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;
volatile uint32_t g_gx2_replaying = 0u;
static uint32_t g_override_count = 0u;
static uint64_t g_override_pcs[128];
static uint32_t g_nvn_dummy_va = 0x05000000u;

static void dummy_nvn(Cpu *c) { (void)c; }

HostFn nvn_lookup_proc(const char *name) { (void)name; return dummy_nvn; }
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
    const GameHotHleEntry *tbl = game_hot_hle_t49_entries(&n);
    game_hot_hle_t49_register();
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
    printf("LINK+REGISTER OK: %u T49 HLEs registered (t49+t13_fld+t45_render_eui_k strong-linked)\n",
           g_override_count);
    return 0;
}
""")
    exe = tmp_dir / "test_t49_link"
    cmd = [
        "cc", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{tmp_dir}",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'nvn'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t49_wave_l_render_leaves.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t13_fld.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t45_render_eui_k.c"),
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
    assert len(table_pcs) == 15, f"Expected 15 T49 PCs, got {len(table_pcs)}"


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert main_nso.exists(), f"main NSO not found at {main_nso}"

    with tempfile.TemporaryDirectory(prefix="t49_test_") as td:
        tmp_dir = Path(td)
        lib = compile_host_lib(tmp_dir)
        h = Harness(main_nso, lib)

        test_group1(h)
        test_group2(h)
        test_group3(h)
        test_cross_tu_link_and_register(tmp_dir, h.table_pcs)

        missing = h.table_pcs - h.tested_pcs
        assert not missing, f"Untested table PCs: {[hex(x) for x in sorted(missing)]}"
        print(
            f"PASS: {h.passed} differential test cases across "
            f"{len(h.tested_pcs)}/{len(h.table_pcs)} T49 HLEs (0 FAIL, 0 SKIP, 0-ULP bit-exact!)"
        )


if __name__ == "__main__":
    main()
