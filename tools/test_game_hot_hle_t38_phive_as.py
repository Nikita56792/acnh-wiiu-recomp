#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t38_phive_as.c (all 48 registered PCs across Groups A-E).

Verifies for EVERY registered PC:
  - 0-ULP exact return registers (x0 / s0)
  - 0-ULP exact guest memory writes across all mutated structs & buffers
  - Exact callee invocation order, target PC, and arguments (dereferenced for stack buffers)
  - Strict callee-saved guest register preservation (x19..x30, q8..q15, sp)
  - 100% table coverage assertion (tested_pcs == g_game_hot_hle_t38_phive_as_table PCs)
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
CONST_BASE = 0x06200000
CONST_SIZE = 0x00010000
STACK_BASE = 0x06300000
STACK_SIZE = 0x00020000
HEAP_BASE  = 0x06400000
HEAP_SIZE  = 0x00400000
ARENA_SIZE = 0x06900000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

# Host libm for bit-exact single-precision trig/sqrt matching host-compiled C
_libm_name = ctypes.util.find_library("m") or "libSystem.B.dylib"
LIBM = ctypes.CDLL(_libm_name)
for _fn in ("sqrtf", "sinf", "cosf", "tanf", "asinf", "acosf", "atanf"):
    _f = getattr(LIBM, _fn)
    _f.argtypes = [ctypes.c_float]
    _f.restype = ctypes.c_float
LIBM.atan2f.argtypes = [ctypes.c_float, ctypes.c_float]
LIBM.atan2f.restype = ctypes.c_float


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

extern const GameHotHleEntry *game_hot_hle_t38_phive_as_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t38_count(void) {
    uint32_t n = 0;
    game_hot_hle_t38_phive_as_entries(&n);
    return n;
}

uint32_t test_t38_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t38_phive_as_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t38_phive_as_entries(&n);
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
    harness_c = tmp_dir / "harness_t38.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt38_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t38_phive_as.c"),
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
    lib.test_t38_count.restype = ctypes.c_uint32
    lib.test_t38_pc.argtypes = [ctypes.c_uint32]
    lib.test_t38_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    return lib


def load_relocated_nso(path: Path, base: int) -> tuple[bytes, int]:
    nso = Nso(str(path))
    img = bytearray(nso.image)
    for r_off, r_typ, _sym, r_add in nso.relocs:
        if r_typ == R_AARCH64_RELATIVE and r_off + 8 <= len(img):
            struct.pack_into("<Q", img, r_off, (base + r_add) & 0xFFFFFFFFFFFFFFFF)
    # Populate external nn::util::detail GOT pointers into CONST_BASE
    struct.pack_into("<Q", img, 0x04317868 - base, CONST_BASE + 0x00)
    struct.pack_into("<Q", img, 0x04317870 - base, CONST_BASE + 0x04)
    struct.pack_into("<Q", img, 0x04317878 - base, CONST_BASE + 0x08)
    struct.pack_into("<Q", img, 0x04317880 - base, CONST_BASE + 0x20)
    struct.pack_into("<Q", img, 0x04317888 - base, CONST_BASE + 0x40)
    struct.pack_into("<Q", img, 0x04317890 - base, CONST_BASE + 0x0c)

    sz = (len(img) + 0xFFF) & ~0xFFF
    if len(img) < sz:
        img.extend(b"\x00" * (sz - len(img)))
    return bytes(img), sz


def build_const_page() -> bytes:
    buf = bytearray(CONST_SIZE)
    struct.pack_into("<f", buf, 0x00, 1.0 / (2.0 * math.pi))  # Float1Divided2Pi
    struct.pack_into("<f", buf, 0x04, 2.0 * math.pi)          # Float2Pi
    struct.pack_into("<f", buf, 0x08, math.pi * 0.5)          # FloatPiDivided2
    struct.pack_into("<f", buf, 0x0c, math.pi)                # FloatPi
    sin_c = [2.5052108e-8, 2.7557319e-6, 1.984127e-4, 8.333333e-3, 1.6666667e-1]
    cos_c = [2.0876757e-9, 2.7557314e-7, 2.4801587e-5, 1.3888889e-3, 4.1666668e-2]
    for k, v in enumerate(sin_c):
        struct.pack_into("<f", buf, 0x20 + k * 4, v)
    for k, v in enumerate(cos_c):
        struct.pack_into("<f", buf, 0x40 + k * 4, v)
    return bytes(buf)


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
def quat(x, y, z, w) -> bytes: return struct.pack("<4f", x, y, z, w)
def phive_xf(q, p) -> bytes: return struct.pack("<7f", q[0], q[1], q[2], q[3], p[0], p[1], p[2])


def rand_unit_quat(rng: random.Random):
    while True:
        x = rng.uniform(-1.0, 1.0)
        y = rng.uniform(-1.0, 1.0)
        z = rng.uniform(-1.0, 1.0)
        w = rng.uniform(-1.0, 1.0)
        n = math.sqrt(x * x + y * y + z * z + w * w)
        if n > 0.1:
            return (x / n, y / n, z / n, w / n)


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


def _make_libm1(fn_name):
    c_fn = getattr(LIBM, fn_name)
    def stub(ctx: StubCtx, _addr: int):
        res = c_fn(ctypes.c_float(ctx.get_s(0)))
        ctx.set_s(0, res)
    return stub


def _plt_atan2f(ctx: StubCtx, _addr: int):
    res = LIBM.atan2f(ctypes.c_float(ctx.get_s(0)), ctypes.c_float(ctx.get_s(1)))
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


DEFAULT_LIBM_STUBS = {
    0x0320E430: _plt_memcpy,
    0x0320E440: _plt_memset,
    0x0320E570: _make_libm1("sqrtf"),
    0x0320E580: _make_libm1("sinf"),
    0x0320E590: _make_libm1("cosf"),
    0x0320E5A0: _plt_atan2f,
    0x0320E5D0: _make_libm1("asinf"),
    0x0320E5F0: _make_libm1("atanf"),
    0x0320E8A0: _make_libm1("acosf"),
    0x0320EC50: _make_libm1("tanf"),
}


class Harness:
    def __init__(self, main_nso: Path, lib: ctypes.CDLL):
        self.lib = lib
        self.main_img_clean, self.main_img_size = load_relocated_nso(main_nso, MAIN_BASE)
        self.const_page = build_const_page()

        self.mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.mu.mem_map(RET_LR, 0x1000, UC_PROT_ALL)
        self.mu.mem_write(RET_LR, ARM64_RET_INSN)
        self.mu.mem_map(STUB_BASE, 0x10000, UC_PROT_ALL)
        self.mu.mem_write(STUB_BASE, ARM64_RET_INSN * (0x10000 // 4))
        self.mu.mem_map(MAIN_BASE, self.main_img_size, UC_PROT_ALL)
        self.mu.mem_write(MAIN_BASE, self.main_img_clean)
        self.mu.mem_map(CONST_BASE, CONST_SIZE, UC_PROT_ALL)
        self.mu.mem_write(CONST_BASE, self.const_page)
        self.mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.mu.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        self.arena = (ctypes.c_uint8 * ARENA_SIZE)()
        ctypes.memmove(ctypes.addressof(self.arena) + MAIN_BASE, self.main_img_clean, self.main_img_size)
        ctypes.memmove(ctypes.addressof(self.arena) + CONST_BASE, self.const_page, CONST_SIZE)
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

        all_uc_stubs = dict(DEFAULT_LIBM_STUBS)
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
        all_c_stubs = {0x0320E570: DEFAULT_LIBM_STUBS[0x0320E570]}
        all_c_stubs.update(stubs)

        def _guest_cb(cp_ptr, target):
            cp = cp_ptr.contents
            def c_get_x(r): return cp.x[r]
            def c_set_x(r, v): cp.x[r] = v & 0xFFFFFFFFFFFFFFFF
            def c_get_q(r): return int.from_bytes(bytes(cp.v[r].b), "little")
            def c_set_q(r, v):
                qb = (v & ((1 << 128) - 1)).to_bytes(16, "little")
                for k in range(16):
                    cp.v[r].b[k] = qb[k]
            def c_get_s_bits(r): return struct.unpack("<I", bytes(cp.v[r].b[:4]))[0]
            def c_set_s_bits(r, u):
                b4 = struct.pack("<I", u & 0xFFFFFFFF)
                for k in range(4):
                    cp.v[r].b[k] = b4[k]
                for k in range(4, 16):
                    cp.v[r].b[k] = 0
            def c_get_s(r): return bits_f32(c_get_s_bits(r))
            def c_set_s(r, val): c_set_s_bits(r, f32_bits(val))
            def c_get_sp(): return cp.sp
            def c_get_lr(): return cp.x[30]
            def c_rd(a, sz): return ctypes.string_at(base_ptr + a, sz)
            def c_wr(a, b): ctypes.memmove(base_ptr + a, b, len(b))

            c_ctx = StubCtx(c_get_x, c_set_x, c_get_q, c_set_q,
                            c_get_s, c_set_s, c_get_s_bits, c_set_s_bits,
                            c_get_sp, c_get_lr, c_rd, c_wr, c_log)
            fn = all_c_stubs.get(target)
            if fn is None:
                raise AssertionError(
                    f"[{label}] PC=0x{pc:08x}: unexpected C guest_call(0x{target:08x})"
                )
            fn(c_ctx, target)

        self._cb_ref = GUEST_CALL_CB(_guest_cb)
        self.lib.test_set_guest_callback(self._cb_ref)

        ok = self.lib.test_invoke(pc, ctypes.byref(c_cpu))
        assert ok == 1, f"PC 0x{pc:08x} not found in t38 table!"

        c_x0 = c_cpu.x[0]
        c_s0 = struct.unpack("<I", bytes(c_cpu.v[0].b[:4]))[0]
        c_mem = {a: ctypes.string_at(base_ptr + a, sz) for a, sz in check_ranges}

        for addr, orig in main_patches:
            ctypes.memmove(base_ptr + addr, orig, len(orig))

        # ---- 3. Strict 0-ULP Comparisons ----
        assert uc_sp == sp_init, f"[{label}] UC SP drift: 0x{uc_sp:x} != 0x{sp_init:x}"
        assert c_cpu.sp == sp_init, f"[{label}] C SP drift: 0x{c_cpu.sp:x} != 0x{sp_init:x}"

        for idx, val in enumerate(callee_x_sentinels):
            reg_num = (19 + idx) if idx < 11 else 30
            assert c_cpu.x[reg_num] == val, (
                f"[{label}] PC=0x{pc:08x}: C clobbered x{reg_num}: "
                f"0x{c_cpu.x[reg_num]:x} != 0x{val:x}"
            )
        for idx, val in enumerate(callee_v_sentinels):
            got_v = int.from_bytes(bytes(c_cpu.v[8 + idx].b), "little")
            assert got_v == val, (
                f"[{label}] PC=0x{pc:08x}: C clobbered q{8 + idx}: 0x{got_v:x} != 0x{val:x}"
            )

        if check_x0:
            assert c_x0 == uc_x0, (
                f"[{label}] PC=0x{pc:08x}: x0 mismatch: C=0x{c_x0:016x} vs UC=0x{uc_x0:016x}"
            )
        if check_x0_w:
            assert (c_x0 & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), (
                f"[{label}] PC=0x{pc:08x}: w0 mismatch: C=0x{c_x0 & 0xFFFFFFFF:08x} "
                f"vs UC=0x{uc_x0 & 0xFFFFFFFF:08x}"
            )
        if check_s0:
            assert c_s0 == uc_s0, (
                f"[{label}] PC=0x{pc:08x}: s0 mismatch: "
                f"C=0x{c_s0:08x} ({bits_f32(c_s0)!r}) vs UC=0x{uc_s0:08x} ({bits_f32(uc_s0)!r})"
            )

        assert c_log == uc_log, (
            f"[{label}] PC=0x{pc:08x}: call log mismatch:\n"
            f"  C ({len(c_log)}):  {c_log}\n"
            f"  UC ({len(uc_log)}): {uc_log}"
        )

        for a, sz in check_ranges:
            if c_mem[a] != uc_mem[a]:
                for off in range(0, sz, 4):
                    if c_mem[a][off:off + 4] != uc_mem[a][off:off + 4]:
                        cb = c_mem[a][off:off + 4]
                        ub = uc_mem[a][off:off + 4]
                        cu = struct.unpack("<I", cb)[0] if len(cb) == 4 else 0
                        uu = struct.unpack("<I", ub)[0] if len(ub) == 4 else 0
                        raise AssertionError(
                            f"[{label}] PC=0x{pc:08x}: mem mismatch at 0x{a + off:08x} (+0x{off:x}): "
                            f"C=0x{cu:08x} ({bits_f32(cu)!r}) vs UC=0x{uu:08x} ({bits_f32(uu)!r})"
                        )

        self.tested_pcs.add(pc)
        self.passed += 1


# ============================================================================
# Shared Semantic Stubs for Cross-TU External Callees
# ============================================================================

def make_phive_ext_stubs(model_xfs: dict[int, int], local_xfs: dict[int, int],
                         ret_9220: int = 1, ang_9220=(0.35, -0.22),
                         mutate_51670=None):
    """Semantic stubs for Phive external callees (0x02f57ac0, 0x02f577f0, 0x02f57fe0,
    0x02f57ed0, 0x02f56d70, 0x02f46fa0, 0x02f59220, 0x02a10870, 0x02ab6b50,
    0x02f51670, 0x02f518b0)."""
    def st_get_model_xf(ctx: StubCtx, addr: int):
        skel, bidx = ctx.get_x(0), ctypes.c_int32(ctx.get_x(1) & 0xFFFFFFFF).value
        ctx.log.append((addr, skel, bidx))
        ctx.set_x(0, model_xfs[bidx])

    def st_get_local_xf(ctx: StubCtx, addr: int):
        skel, bidx = ctx.get_x(0), ctypes.c_int32(ctx.get_x(1) & 0xFFFFFFFF).value
        ctx.log.append((addr, skel, bidx))
        ctx.set_x(0, local_xfs[bidx])

    def st_set_bone_xf_fe0(ctx: StubCtx, addr: int):
        skel = ctx.get_x(0)
        bidx = ctypes.c_int32(ctx.get_x(1) & 0xFFFFFFFF).value
        xf_bytes = ctx.rd(ctx.get_x(2), 28)
        ctx.log.append((addr, skel, bidx, xf_bytes))

    def st_ed0(ctx: StubCtx, addr: int):
        skel = ctx.get_x(0)
        bidx = ctypes.c_int32(ctx.get_x(1) & 0xFFFFFFFF).value
        ctx.log.append((addr, skel, bidx))

    def st_6d70(ctx: StubCtx, addr: int):
        mod = ctx.get_x(0)
        xf_bytes = ctx.rd(ctx.get_x(1), 28)
        bidx = ctypes.c_int32(ctx.get_x(2) & 0xFFFFFFFF).value
        do_rot = ctx.get_x(3) & 1
        do_pos = ctx.get_x(4) & 1
        ctx.log.append((addr, mod, xf_bytes, bidx, do_rot, do_pos))

    def st_inv_pt_46fa0(ctx: StubCtx, addr: int):
        # 0x02f46fa0(xf, out_v3, in_v3): inverse-transform point by xf
        xf_b = ctx.rd(ctx.get_x(0), 28)
        in_b = ctx.rd(ctx.get_x(2), 12)
        ctx.log.append((addr, xf_b, in_b))
        qx, qy, qz, qw, px, py, pz = struct.unpack("<7f", xf_b)
        ix, iy, iz = struct.unpack("<3f", in_b)
        dx, dy, dz = ix - px, iy - py, iz - pz
        # Rotate (dx,dy,dz) by conj(q)
        cx = (-qy * dz) - (-qz * dy)
        cy = (-qz * dx) - (-qx * dz)
        cz = (-qx * dy) - (-qy * dx)
        rx = dx + 2.0 * (qw * cx + (-qy * cz - -qz * cy))
        ry = dy + 2.0 * (qw * cy + (-qz * cx - -qx * cz))
        rz = dz + 2.0 * (qw * cz + (-qx * cy - -qy * cx))
        ctx.wr(ctx.get_x(1), vec3(rx, ry, rz))

    def st_9220(ctx: StubCtx, addr: int):
        # 0x02f59220(out_ang, q_or_0, base_q, dir3, ax0, ax1, ax2) -> bool
        out_p = ctx.get_x(0)
        q1 = ctx.get_x(1)
        bq = ctx.rd(ctx.get_x(2), 16)
        d3 = ctx.rd(ctx.get_x(3), 12)
        ax0, ax1, ax2 = ctx.get_x(4), ctx.get_x(5), ctx.get_x(6)
        ctx.log.append((addr, q1, bq, d3, ax0, ax1, ax2))
        if ret_9220:
            dx, dy, dz = struct.unpack("<3f", d3)
            # Deterministic angle pair derived from dir3
            a0 = ang_9220[0] + 0.1 * dx
            a1 = ang_9220[1] + 0.1 * dy
            ctx.wr(out_p, struct.pack("<2f", a0, a1))
        ctx.set_x(0, ret_9220)

    def st_slerp_a10870(ctx: StubCtx, addr: int):
        out_p = ctx.get_x(0)
        q0_b = ctx.rd(ctx.get_x(1), 16)
        q1_b = ctx.rd(ctx.get_x(2), 16)
        t_bits = ctx.get_s_bits(0)
        ctx.log.append((addr, q0_b, q1_b, t_bits))
        q0 = struct.unpack("<4f", q0_b)
        q1 = struct.unpack("<4f", q1_b)
        t = bits_f32(t_bits)
        dot = sum(a * b for a, b in zip(q0, q1))
        sgn = -1.0 if dot < 0.0 else 1.0
        res = [q0[k] * (1.0 - t) + sgn * q1[k] * t for k in range(4)]
        n = math.sqrt(sum(v * v for v in res)) or 1.0
        ctx.wr(out_p, quat(*(v / n for v in res)))

    def st_ab6b50(ctx: StubCtx, addr: int):
        owner = ctx.get_x(0)
        id_pair = ctx.rd(ctx.get_x(1), 4)
        mat48 = ctx.rd(ctx.get_x(2), 48)
        scl = ctx.rd(ctx.get_x(3), 12)
        ctx.log.append((addr, owner, id_pair, mat48, scl))

    def st_51670(ctx: StubCtx, addr: int):
        self_va = ctx.get_x(0)
        s0_b = ctx.get_s_bits(0)
        s1_b = ctx.get_s_bits(1)
        ctx.log.append((addr, self_va, s0_b, s1_b))
        if mutate_51670 is not None:
            mutate_51670(ctx, self_va)

    def st_518b0(ctx: StubCtx, addr: int):
        self_va = ctx.get_x(0)
        xf1 = ctx.rd(ctx.get_x(1), 28)
        xf2 = ctx.rd(ctx.get_x(2), 28)
        ctx.log.append((addr, self_va, xf1, xf2))

    return {
        0x02F57AC0: st_get_model_xf,
        0x02F577F0: st_get_local_xf,
        0x02F57FE0: st_set_bone_xf_fe0,
        0x02F57ED0: st_ed0,
        0x02F56D70: st_6d70,
        0x02F46FA0: st_inv_pt_46fa0,
        0x02F59220: st_9220,
        0x02A10870: st_slerp_a10870,
        0x02AB6B50: st_ab6b50,
        0x02F51670: st_51670,
        0x02F518B0: st_518b0,
    }


# ============================================================================
# Group A: Core Phive Math & Stereographic Helpers (9 PCs)
# ============================================================================

def test_group_a(h: Harness, rng: random.Random):
    print("Testing Group A (9 PCs: 0x02f46bc0..0x02f59d40)...")

    # 1. 0x02f46bc0: PhiveXf::inverse(out, in)
    for case in range(12):
        xf_in = HEAP_BASE + 0x100
        xf_out = xf_in if case >= 10 else (HEAP_BASE + 0x140)
        if case == 0:
            q = (0.0, 0.0, 0.0, 1.0)
            p = (0.0, 0.0, 0.0)
        elif case == 1:
            q = (0.0, 0.0, 0.0, 0.0)  # len2 <= eps branch!
            p = (1.5, -2.5, 3.5)
        elif case == 2:
            q = (1e-5, -1e-5, 2e-5, 0.0)  # tiny len2 <= eps
            p = (-4.0, 5.0, -6.0)
        else:
            q = rand_unit_quat(rng)
            if case % 2 == 0:
                s = rng.uniform(0.3, 3.0)  # non-unit quat
                q = tuple(v * s for v in q)
            p = (rng.uniform(-50, 50), rng.uniform(-50, 50), rng.uniform(-50, 50))
        h.run_both(
            0x02F46BC0,
            x_in={0: xf_out, 1: xf_in},
            mem_init={xf_in: phive_xf(q, p)},
            check_ranges=[(xf_out, 28)],
            label=f"02f46bc0_{case}",
        )

    # 2. 0x02f46ec0: PhiveXf::transformPoint(xf, out, in)
    for case in range(10):
        xf_va = HEAP_BASE + 0x100
        in_va = HEAP_BASE + 0x140
        out_va = in_va if case >= 8 else (HEAP_BASE + 0x180)
        q = rand_unit_quat(rng)
        p = (rng.uniform(-20, 20), rng.uniform(-20, 20), rng.uniform(-20, 20))
        v = (rng.uniform(-10, 10), rng.uniform(-10, 10), rng.uniform(-10, 10))
        h.run_both(
            0x02F46EC0,
            x_in={0: xf_va, 1: out_va, 2: in_va},
            mem_init={xf_va: phive_xf(q, p), in_va: vec3(*v)},
            check_ranges=[(out_va, 12)],
            label=f"02f46ec0_{case}",
        )

    # 3. 0x02f539c0: stereographic swing-direction builder
    ax0, ax1, ax2 = HEAP_BASE + 0x200, HEAP_BASE + 0x210, HEAP_BASE + 0x220
    ang_va, out_va = HEAP_BASE + 0x240, HEAP_BASE + 0x260
    cases_39c0 = [
        (0.0, 0.0, (0, 0, 1), (0, 1, 0), (1, 0, 0)),
        (0.5, -0.7, (0, 0, 1), (0, 1, 0), (1, 0, 0)),
        (-1.4, 1.2, (1, 0, 0), (0, 1, 0), (0, 0, 1)),
        (math.pi, 0.0, (0, 0, 1), (0, 1, 0), (1, 0, 0)),     # tan(pi/2) > 1e7 -> -ax0!
        (0.0, math.pi, (0, 0, 1), (0, 1, 0), (1, 0, 0)),     # abs_t1 > 1e7 -> -ax0!
        (0.3, 0.4, (0, 0, 0), (0, 0, 0), (0, 0, 0)),         # len == 0 -> returns 0!
        (float("nan"), 0.2, (0, 0, 1), (0, 1, 0), (1, 0, 0)), # NaN branch -> returns 0!
    ]
    for _ in range(8):
        cases_39c0.append((rng.uniform(-3.0, 3.0), rng.uniform(-3.0, 3.0),
                           (0, 0, 1), (0, 1, 0), (1, 0, 0)))
    for i, (a0, a1, v0, v1, v2) in enumerate(cases_39c0):
        h.run_both(
            0x02F539C0,
            x_in={0: out_va, 1: ang_va, 2: ax0, 3: ax1, 4: ax2},
            mem_init={
                ang_va: struct.pack("<2f", a0, a1),
                ax0: vec3(*v0), ax1: vec3(*v1), ax2: vec3(*v2),
            },
            check_ranges=[(out_va, 12)],
            check_x0=True,
            label=f"02f539c0_{i}",
        )

    # 4. 0x02f59530: swing-twist aim quaternion builder
    cases_9530 = [
        (0.0, 0.0, 0.0),
        (0.4, -0.3, 0.25),
        (-1.1, 0.8, -1.7),
        (math.pi, 0.0, 0.5),       # aim = -ax0 -> dp1 == 0 <= eps -> returns 0 & {0,0,0,1}!
        (2.5, -2.1, 6.0),
        (0.01, -0.02, -4.5),
    ]
    for _ in range(10):
        cases_9530.append((rng.uniform(-2.8, 2.8), rng.uniform(-2.8, 2.8), rng.uniform(-6.5, 6.5)))
    for i, (a0, a1, a2) in enumerate(cases_9530):
        h.run_both(
            0x02F59530,
            x_in={0: out_va, 1: ang_va, 2: ax0, 3: ax1, 4: ax2},
            mem_init={
                ang_va: vec3(a0, a1, a2),
                ax0: vec3(0, 0, 1), ax1: vec3(0, 1, 0), ax2: vec3(1, 0, 0),
            },
            check_ranges=[(out_va, 16)],
            check_x0=True,
            label=f"02f59530_{i}",
        )

    # 5 & 6. 0x02f537b0 & 0x02f53bf0: stereographic capsule containment
    cases_caps = [
        # (ang0, ang1, s0=lo_x, s1=hi_x, s2=lo_y, s3=hi_y)
        (0.0, 0.0, -0.5, 0.5, -0.5, 0.5),         # equal span circle inside
        (0.9, 0.9, -0.5, 0.5, -0.5, 0.5),         # equal span circle outside
        (0.1, 0.3, -0.4, 0.4, -1.2, 1.2),         # span_y > span_x middle rect inside
        (0.1, 1.1, -0.4, 0.4, -1.2, 1.2),         # span_y > span_x upper cap inside
        (0.1, -1.1, -0.4, 0.4, -1.2, 1.2),        # span_y > span_x lower cap inside
        (0.9, 0.0, -0.4, 0.4, -1.2, 1.2),         # span_y > span_x outside
        (0.3, 0.1, -1.2, 1.2, -0.4, 0.4),         # span_x > span_y middle rect inside
        (1.1, 0.1, -1.2, 1.2, -0.4, 0.4),         # span_x > span_y right cap inside
        (-1.1, 0.1, -1.2, 1.2, -0.4, 0.4),        # span_x > span_y left cap inside
        (0.0, 0.9, -1.2, 1.2, -0.4, 0.4),         # span_x > span_y outside
        (math.pi, 0.0, -0.5, 0.5, -0.5, 0.5),     # > 1e7 early return 0
        (0.0, 0.0, -math.pi, 0.5, -0.5, 0.5),     # bound > 1e7 early return 0
    ]
    for pc in (0x02F537B0, 0x02F53BF0):
        for i, (a0, a1, s0, s1, s2, s3) in enumerate(cases_caps):
            h.run_both(
                pc,
                x_in={0: ang_va},
                s_in={0: s0, 1: s1, 2: s2, 3: s3},
                mem_init={ang_va: struct.pack("<2f", a0, a1)},
                check_x0=True,
                label=f"{pc:08x}_{i}",
            )

    # 9. 0x02f59d40: stereographic circle nearest-point projection
    tdir_va = HEAP_BASE + 0x280
    cases_9d40 = [
        ((0.4, 0.5, 0.7), 0.9, 0.6, 0.1, -0.2, 0.4),    # det != 0 general
        ((0.0, 0.0, 1.0), 0.3, 0.3, 0.1, 0.1, 0.25),    # det == 0, d != 0
        ((0.0, 0.0, 1.0), 0.1, 0.1, 0.1, 0.1, 0.25),    # det == 0, d == 0!
        ((-0.5, 0.7, -0.3), -1.2, 0.8, -0.2, 0.3, 0.5), # negative quadrant
    ]
    for _ in range(6):
        vx, vy, vz = rng.uniform(-1, 1), rng.uniform(-1, 1), rng.uniform(-1, 1)
        n = math.sqrt(vx * vx + vy * vy + vz * vz) or 1.0
        cases_9d40.append(((vx / n, vy / n, vz / n),
                           rng.uniform(-2, 2), rng.uniform(-2, 2),
                           rng.uniform(-0.8, 0.8), rng.uniform(-0.8, 0.8),
                           rng.uniform(0.1, 0.8)))
    for i, (td, s0, s1, s2, s3, s4) in enumerate(cases_9d40):
        h.run_both(
            0x02F59D40,
            x_in={0: out_va, 1: tdir_va},
            s_in={0: s0, 1: s1, 2: s2, 3: s3, 4: s4},
            mem_init={tdir_va: vec3(*td)},
            check_ranges=[(out_va, 8)],
            check_s0=True,
            label=f"02f59d40_{i}",
        )

    # 8. 0x02f59710: stereographic capsule boundary clamp (6x tanf + 5x atanf)
    out0_va, out1_va, st_va = HEAP_BASE + 0x300, HEAP_BASE + 0x304, HEAP_BASE + 0x308
    cases_9710 = [
        # (a0, a1, hyst, lo_y, hi_y, lo_x, hi_x, init_st)
        (math.pi, 0.0, 0.1, -0.5, 0.5, -0.5, 0.5, 0),       # tan(a0/2) > 1e7
        (0.3, 0.2, 0.1, -math.pi, 0.5, -0.5, 0.5, 0),       # bound > 1e7
        (1.2, 0.8, 0.1, -0.5, 0.5, -0.5, 0.5, 0),           # equal-span circle (state=1)
        # span_y > span_x:
        (0.9, 0.2, 0.1, -1.2, 1.2, -0.4, 0.4, 0),           # side edge X=hi (s9 != 0, state=2)
        (-0.9, -0.3, 0.1, -1.2, 1.2, -0.4, 0.4, 0),         # side edge X=lo (s9 < 0, state=2)
        (0.9, 0.0, 0.1, -1.2, 1.2, -0.4, 0.4, 0),           # s9 ~ 0, s8 >= s14 (state=2)
        (-0.9, 0.0, 0.1, -1.2, 1.2, -0.4, 0.4, 0),          # s9 ~ 0, s8 <= s13 (state=2)
        (0.1, 1.8, 0.1, -1.2, 1.2, -0.4, 0.4, 0),           # endcap circle top (state=3)
        (0.1, -1.8, 0.1, -1.2, 1.2, -0.4, 0.4, 0),          # endcap circle bot (state=4)
        # span_x > span_y:
        (0.2, 0.9, 0.1, -0.4, 0.4, -1.2, 1.2, 0),           # side edge Y=hi (s8 != 0, state=2)
        (-0.3, -0.9, 0.1, -0.4, 0.4, -1.2, 1.2, 0),         # side edge Y=lo (s8 < 0, state=2)
        (0.0, 0.9, 0.1, -0.4, 0.4, -1.2, 1.2, 0),           # s8 ~ 0, s9 >= s12 (state=2)
        (0.0, -0.9, 0.1, -0.4, 0.4, -1.2, 1.2, 0),          # s8 ~ 0, s9 <= s11 (state=2)
        (1.8, 0.1, 0.1, -0.4, 0.4, -1.2, 1.2, 0),           # endcap right (state=5)
        (-1.8, 0.1, 0.1, -0.4, 0.4, -1.2, 1.2, 0),          # endcap left (state=6)
        (-0.02, 1.4, 0.5, -0.4, 0.4, -1.2, 1.2, 5),         # hysteresis prev_st==5
        (0.02, 1.4, 0.5, -0.4, 0.4, -1.2, 1.2, 6),          # hysteresis prev_st==6
        (0.02, 1.4, 0.01, -0.4, 0.4, -1.2, 1.2, 6),         # hysteresis exceeded prev_st==6
        (2.8, 0.0, 0.1, -1.2, 1.2, -0.4, 0.4, 0),           # s9~0, s8*(s8-2*s14) > 1 -> endcap!
        (-2.8, 0.0, 0.1, -1.2, 1.2, -0.4, 0.4, 0),          # s9~0, s8*(s8-2*s13) > 1 -> endcap!
        (0.0, 2.8, 0.1, -0.4, 0.4, -1.2, 1.2, 0),           # s8~0, s9*(s9-2*s12) > 1 -> endcap!
        (0.0, -2.8, 0.1, -0.4, 0.4, -1.2, 1.2, 0),          # s8~0, s9*(s9-2*s11) > 1 -> endcap!
    ]
    for _ in range(25):
        lx = rng.uniform(-1.5, -0.1)
        hx = rng.uniform(0.1, 1.5)
        ly = rng.uniform(-1.5, -0.1)
        hy = rng.uniform(0.1, 1.5)
        cases_9710.append((rng.uniform(-2.9, 2.9), rng.uniform(-2.9, 2.9),
                           rng.uniform(0.0, 0.4), ly, hy, lx, hx, rng.choice([0, 5, 6])))
    for i, (a0, a1, hyst, ly, hy, lx, hx, st0) in enumerate(cases_9710):
        h.run_both(
            0x02F59710,
            x_in={0: out0_va, 1: out1_va, 2: st_va},
            s_in={0: a0, 1: a1, 2: hyst, 3: ly, 4: hy, 5: lx, 6: hx},
            mem_init={st_va: u32(st0)},
            check_ranges=[(out0_va, 12)],
            check_x0=True,
            label=f"02f59710_{i}",
        )

    # 7. 0x02f59d10: 10-insn thunk -> 0x02f59710
    for i in range(4):
        a0, a1, hyst, ly, hy, lx, hx, st0 = cases_9710[2 + i * 3]
        h.run_both(
            0x02F59D10,
            x_in={0: out0_va, 1: ang_va, 2: st_va},
            s_in={0: hyst, 1: ly, 2: hy, 3: lx, 4: hx},
            mem_init={ang_va: struct.pack("<2f", a0, a1), st_va: u32(st0)},
            check_ranges=[(out0_va, 12)],
            check_x0=True,
            label=f"02f59d10_{i}",
        )


# ============================================================================
# Group B: Phive SpringBone Solver & Model Helpers (13 PCs)
# ============================================================================

def build_model_fixture(base: int, eul_by_bone: dict[int, tuple], pos_by_bone: dict[int, tuple],
                        world_q=(0, 0, 0, 1), world_p=(1.0, 2.0, 3.0),
                        vfn0_va=STUB_BASE + 0x100):
    """Build PhiveModel + Owner + SubModel + Skeleton + BoneArray for 0x02f56640 & 0x02f56a30."""
    model_va   = base + 0x000
    owner_va   = base + 0x100
    arr_va     = base + 0x400
    slot_va    = base + 0x420
    sub_va     = base + 0x500
    sub_vt_va  = base + 0x700
    skel_p_va  = base + 0x740
    skel_va    = base + 0x780
    bones_va   = base + 0x800
    map_va     = base + 0xB00

    mem = {}
    # map: bone_idx -> raw_bone_id (0..5)
    map_bytes = b"".join(i16(i) for i in range(6))
    mem[map_va] = map_bytes
    mem[model_va + 0x08] = u32(6)
    mem[model_va + 0x10] = u64(map_va)
    mem[model_va + 0x28] = u64(owner_va)
    mem[model_va + 0x30] = i16(1)  # sub_idx = 1

    mem[owner_va + 0x38] = u64(arr_va)
    mem[owner_va + 0x238] = quat_to_mat34(world_q, world_p)

    mem[arr_va + 8] = u64(slot_va)
    mem[slot_va] = u64(sub_va)
    mem[sub_va] = u64(sub_vt_va)
    mem[sub_va + 0x110] = u64(skel_p_va)
    mem[sub_vt_va + 0x00] = u64(vfn0_va)
    mem[skel_p_va] = u64(skel_va)
    mem[skel_va + 0x10] = u64(bones_va)

    for bi, eul in eul_by_bone.items():
        pos = pos_by_bone.get(bi, (0.0, 0.0, 0.0))
        b_off = bones_va + bi * 0x60
        mem[b_off + 0x44] = vec3(*eul)
        mem[b_off + 0x54] = vec3(*pos)

    return model_va, owner_va, sub_va, mem


def test_group_b(h: Harness, rng: random.Random):
    print("Testing Group B (13 PCs: 0x02f56640..0x02f4a1a0)...")

    # 10. 0x02f56640: PhiveModel::getWorldMtxPtr
    h.run_both(
        0x02F56640,
        x_in={0: HEAP_BASE + 0x100},
        mem_init={HEAP_BASE + 0x128: u64(HEAP_BASE + 0x2000)},
        check_x0=True,
        label="02f56640_basic",
    )

    # 11. 0x02f56a30: PhiveModel::getRestBoneXf(model, out_xf, bone_idx)
    vfn0_ok = STUB_BASE + 0x100
    def st_rtti_ok(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1)))
        ctx.set_x(0, 1)

    guard_va = 0x04493680
    rtti_dst = 0x04493678
    euls = {
        0: (0.0, 0.0, 0.0),
        1: (0.4, -0.7, 1.2),
        2: (2.8, -2.5, 4.9),    # > pi/2, < -pi/2, > 2pi range reduction!
        3: (-7.3, 1.9, -3.1),   # negative multi-turn!
        4: (1.57, -1.57, 3.14), # near pi/2 and pi
    }
    poss = {i: (float(i) * 0.5, -float(i) * 0.25, float(i) + 1.0) for i in range(5)}
    mod_va, _, _, base_mem = build_model_fixture(HEAP_BASE + 0x1000, euls, poss, vfn0_va=vfn0_ok)
    out_xf = HEAP_BASE + 0x200

    # Test guard==0 (acquire returns 1), guard==0 (acquire returns 0), and guard==1 fast path
    for g_case in range(3):
        def _mk_guard(acq_ret):
            def acq(ctx: StubCtx, addr: int):
                ctx.log.append((addr, ctx.get_x(0)))
                ctx.set_x(0, acq_ret)
            def rel(ctx: StubCtx, addr: int):
                ctx.log.append((addr, ctx.get_x(0)))
                ctx.wr(ctx.get_x(0), u8(1))
            return {0x0320E3E0: acq, 0x0320E3F0: rel}

        mem = dict(base_mem)
        mem[guard_va] = u8(1 if g_case == 2 else 0)
        mem[rtti_dst] = u64(0)
        stubs = {vfn0_ok: st_rtti_ok}
        stubs.update(_mk_guard(1 if g_case == 0 else 0))
        h.run_both(
            0x02F56A30,
            x_in={0: mod_va, 1: out_xf, 2: g_case},
            mem_init=mem,
            check_ranges=[(out_xf, 28), (guard_va, 1), (rtti_dst, 8)],
            stubs=stubs,
            label=f"02f56a30_guard_{g_case}",
        )
    # Test all 5 Euler sets + out-of-range bone_idx fallback (idx=99 -> map[0]) + 15 randomized Eulers
    for bi in (0, 1, 2, 3, 4, 99):
        mem = dict(base_mem)
        mem[guard_va] = u8(1)
        h.run_both(
            0x02F56A30,
            x_in={0: mod_va, 1: out_xf, 2: bi},
            mem_init=mem,
            check_ranges=[(out_xf, 28)],
            stubs={vfn0_ok: st_rtti_ok},
            label=f"02f56a30_bone_{bi}",
        )
    for r_i in range(15):
        reul = {0: (rng.uniform(-10.0, 10.0), rng.uniform(-10.0, 10.0), rng.uniform(-10.0, 10.0))}
        rpos = {0: (rng.uniform(-5, 5), rng.uniform(-5, 5), rng.uniform(-5, 5))}
        rmod, _, _, rmem = build_model_fixture(HEAP_BASE + 0x1000, reul, rpos, vfn0_va=vfn0_ok)
        rmem[guard_va] = u8(1)
        h.run_both(
            0x02F56A30,
            x_in={0: rmod, 1: out_xf, 2: 0},
            mem_init=rmem,
            check_ranges=[(out_xf, 28)],
            stubs={vfn0_ok: st_rtti_ok},
            label=f"02f56a30_rand_{r_i}",
        )

    # Helper to create realistic SpringBone + Skeleton + Setting fixtures
    def make_spring_fixture(base: int, n_bones: int = 3, idx: int = 0,
                            use_chain: int = 0, rate: float = 1.0,
                            use_ang_lim: int = 0, blend_lim: float = 0.0,
                            use_twist: int = 0, use_range: int = 0,
                            reset_rest: int = 0, prev_flags: int = 1,
                            state_38: int = 2, prog: float = 0.1, total: float = 1.0,
                            with_parent_bones: bool = True):
        self_va  = base + 0x000
        skel_va  = base + 0x100
        bones_va = base + 0x200  # n_bones * 0x40
        chain_va = base + 0x400  # 4 * 0x10
        ents_va  = base + 0x500  # 2 * 0x88
        set0_va  = base + 0x700  # 0x800 bytes
        set1_va  = base + 0xF00  # 0x800 bytes
        prm_va   = base + 0x1800 # 4 * 0x140
        mxf_base = base + 0x2000
        lxf_base = base + 0x2200

        model_va, _, _, mem = build_model_fixture(
            base + 0x3000, euls, poss,
            world_q=rand_unit_quat(rng), world_p=(2.5, -1.0, 4.0),
            vfn0_va=vfn0_ok,
        )
        mem[guard_va] = u8(1)
        mem[skel_va + 0x08] = u64(model_va)

        model_xfs = {}
        local_xfs = {}
        for bi in range(8):
            m_va = mxf_base + bi * 0x20
            l_va = lxf_base + bi * 0x20
            model_xfs[bi] = m_va
            local_xfs[bi] = l_va
            mem[m_va] = phive_xf(rand_unit_quat(rng), (0.3 * bi, 0.5 + 0.2 * bi, -0.4 * bi))
            mem[l_va] = phive_xf(rand_unit_quat(rng), (0.0, 0.4 + 0.1 * bi, 0.1))

        # Populate self
        mem[self_va + 0x18] = u64(skel_va)
        mem[self_va + 0x20] = u64(base + 0x180)  # non-null
        mem[self_va + 0x28] = u32(idx)
        mem[self_va + 0x30] = u32(2)             # setting count = 2
        mem[self_va + 0x38] = u32(state_38)
        mem[self_va + 0x44] = f32(0.45)
        mem[self_va + 0x48] = f32(prog)
        mem[self_va + 0x4C] = f32(total)
        mem[self_va + 0x50] = vec3(5.0, 1.5, 9.0)
        mem[self_va + 0x5C] = u32(0)
        mem[self_va + 0x60] = u16(prev_flags)
        mem[self_va + 0x64] = u32(1)
        mem[self_va + 0x68] = i16(0 if with_parent_bones else -1)
        mem[self_va + 0x6A] = i16(0 if with_parent_bones else -1)
        mem[self_va + 0x70] = u32(n_bones)
        mem[self_va + 0x78] = u64(bones_va)
        mem[self_va + 0x80] = u32(n_bones + 1 if n_bones > 0 else 0)  # chain count
        mem[self_va + 0x88] = u64(chain_va)
        mem[self_va + 0x90] = u32(2)
        mem[self_va + 0x98] = u64(ents_va)

        # Bones (stride 0x40)
        for bi in range(n_bones):
            bv = bones_va + bi * 0x40
            mem[bv + 0x00] = quat(*rand_unit_quat(rng))
            mem[bv + 0x10] = quat(*rand_unit_quat(rng))
            mem[bv + 0x30] = i16(bi + 1)
            mem[bv + 0x32] = i16(bi + 1)
            mem[bv + 0x34] = f32(0.0)
            mem[bv + 0x38] = u64(prm_va + bi * 0x140)
            # Per-bone param weights
            pv = prm_va + bi * 0x140
            mem[pv + 0x90] = f32(0.0 if (bi == 1 and n_bones >= 3) else 0.3 + 0.2 * bi)
            mem[pv + 0xB0] = f32(0.0 if (bi == 1 and n_bones >= 3) else 0.6 + 0.1 * bi)

        # Chain entries (stride 0x10): include one bone_va == 0 passthrough bone!
        if n_bones > 0:
            for k in range(n_bones):
                cv = chain_va + k * 0x10
                mem[cv + 0x00] = u64(bones_va + k * 0x40)
                mem[cv + 0x08] = i16(k + 1)
                mem[cv + 0x0A] = i16(k + 1)
            # Last entry (executed first in reverse loop): bone_va == 0
            cv_last = chain_va + n_bones * 0x10
            mem[cv_last + 0x00] = u64(0)
            mem[cv_last + 0x08] = i16(4)
            mem[cv_last + 0x0A] = i16(4)

        # Two setting entries (stride 0x88)
        for ei, sva in enumerate((set0_va, set1_va)):
            ev = ents_va + ei * 0x88
            pb = (1 if with_parent_bones else -1)
            mem[ev + 0x00] = i16(pb)
            mem[ev + 0x02] = i16(1 + ei if with_parent_bones else -1)
            mem[ev + 0x04] = i16(pb)
            mem[ev + 0x06] = i16(2 + ei if with_parent_bones else -1)
            mem[ev + 0x08] = vec3(0.2 + ei, -0.3, 0.5)
            mem[ev + 0x14] = quat(*rand_unit_quat(rng))
            mem[ev + 0x24] = phive_xf(rand_unit_quat(rng), (0.1, 0.2, -0.1))
            mem[ev + 0x40] = i16(pb)
            mem[ev + 0x42] = i16(2 if with_parent_bones else -1)
            mem[ev + 0x44] = i16(pb)
            mem[ev + 0x46] = i16(3 if with_parent_bones else -1)
            mem[ev + 0x48] = quat(*rand_unit_quat(rng))
            mem[ev + 0x58] = vec3(-0.1, 0.4, 0.2)
            mem[ev + 0x64] = quat(*rand_unit_quat(rng))
            mem[ev + 0x80] = u64(sva)

            # Setting struct fields
            mem[sva + 0xE0]  = f32(rate)
            mem[sva + 0x1E0] = u8(use_chain)
            mem[sva + 0x290] = u8(use_twist)
            mem[sva + 0x2B0] = f32(0.3)
            mem[sva + 0x2D0] = f32(1.2)
            mem[sva + 0x2F0] = u8(use_range)
            mem[sva + 0x3F0] = f32(1.2)
            mem[sva + 0x410] = f32(1.2)
            mem[sva + 0x430] = f32(1.0)
            mem[sva + 0x450] = f32(1.0)
            mem[sva + 0x470] = f32(0.1)
            mem[sva + 0x490] = f32(0.1)
            mem[sva + 0x4B0] = f32(0.1)
            mem[sva + 0x4D0] = f32(0.1)
            mem[sva + 0x4F0] = f32(20.0)
            mem[sva + 0x510] = f32(0.2)
            mem[sva + 0x530] = f32(1.0)
            mem[sva + 0x550] = f32(0.1)
            mem[sva + 0x570] = u8(use_ang_lim)
            mem[sva + 0x590] = f32(blend_lim)
            mem[sva + 0x5B0] = f32(0.45)
            mem[sva + 0x5D0] = f32(0.45)
            mem[sva + 0x5F0] = f32(0.65)
            mem[sva + 0x610] = f32(0.65)
            mem[sva + 0x630] = f32(0.25)
            mem[sva + 0x650] = f32(0.35)
            mem[sva + 0x670] = u8(reset_rest)
            mem[sva + 0x690] = f32(0.05)
            mem[sva + 0x748] = u32(n_bones)
            mem[sva + 0x750] = u64(prm_va)

        return self_va, ents_va, bones_va, model_xfs, local_xfs, mem

    # 12 & 13. 0x02f4fa60 (calcBaseWorldXf) & 0x02f533e0 (calcRangeWorldXf)
    for pc in (0x02F4FA60, 0x02F533E0):
        for with_pb in (True, False):
            self_va, _, _, mxfs, lxfs, mem = make_spring_fixture(HEAP_BASE + 0x4000, with_parent_bones=with_pb)
            out_va = HEAP_BASE + 0x200
            h.run_both(
                pc,
                x_in={0: self_va, 8: out_va},
                mem_init=mem,
                check_ranges=[(out_va, 28)],
                stubs=make_phive_ext_stubs(mxfs, lxfs),
                label=f"{pc:08x}_pb{int(with_pb)}",
            )

    # 14. 0x02f51f80: SpringBone::calcRootWorldXf
    for nb in (0, 2):
        self_va, _, _, mxfs, lxfs, mem = make_spring_fixture(HEAP_BASE + 0x4000, n_bones=nb)
        out_va = HEAP_BASE + 0x200
        h.run_both(
            0x02F51F80,
            x_in={0: self_va, 8: out_va},
            mem_init=mem,
            check_ranges=[(out_va, 28)],
            stubs=make_phive_ext_stubs(mxfs, lxfs),
            label=f"02f51f80_nb{nb}",
        )

    # 15. 0x02f51df0: SpringBone::calcTargetAngles
    for case in range(4):
        nb = 0 if case == 0 else 2
        self_va, _, _, mxfs, lxfs, mem = make_spring_fixture(HEAP_BASE + 0x4000, n_bones=nb)
        if case == 1:
            mem[self_va + 0x50] = vec3(0.0, 0.0, 0.0)
        dist_va = 0 if case == 2 else (HEAP_BASE + 0x208)
        h.run_both(
            0x02F51DF0,
            x_in={0: self_va, 1: HEAP_BASE + 0x200, 2: HEAP_BASE + 0x204, 3: dist_va},
            mem_init=mem,
            check_ranges=[(HEAP_BASE + 0x200, 12)],
            stubs=make_phive_ext_stubs(mxfs, lxfs),
            check_x0=True,
            label=f"02f51df0_{case}",
        )

    # 16. 0x02f53060: SpringBone::calcTwistFromAim
    self_va, _, _, mxfs, lxfs, mem = make_spring_fixture(HEAP_BASE + 0x4000)
    ang_va = HEAP_BASE + 0x200
    for i, (a0, a1) in enumerate([
        (0.4, 0.1),         # norm_a1 <= lo (w = 1)
        (0.5, 0.7),         # lo < norm_a1 < hi (smooth sin blend)
        (0.5, 1.4),         # norm_a1 >= hi (w = 0)
        (-2.2, 0.6),        # cos_check < 0 -> pi_s - twist
        (2.2, -0.6),        # opposite sign
        (math.pi, 0.0),     # aim_quat returns 0 -> fallback branch!
        (0.0, 1.5707963),   # near len==0 pole
    ]):
        m2 = dict(mem)
        m2[ang_va] = vec3(a0, a1, 99.0)
        h.run_both(
            0x02F53060,
            x_in={0: self_va, 1: ang_va},
            mem_init=m2,
            check_ranges=[(ang_va, 12)],
            label=f"02f53060_{i}",
        )

    # 17. 0x02f4f840: SpringBone::updateTargetInRange
    tgt_va = HEAP_BASE + 0x200
    for i, (pf, ret9, ang9, tv) in enumerate([
        (0, 1, (0.2, 0.2), (1.0, 0.5, 4.0)),     # enter range (0 -> 1)
        (0, 1, (2.5, 0.2), (1.0, 0.5, 4.0)),     # outside capsule -> stays 0
        (0, 1, (0.2, 0.2), (50.0, 0.0, 0.0)),    # too far -> stays 0
        (1, 1, (0.2, 0.2), (1.0, 0.5, 4.0)),     # stay in range (1 -> 1)
        (1, 1, (2.5, 0.2), (1.0, 0.5, 4.0)),     # leave capsule (1 -> 0)
        (1, 0, (0.0, 0.0), (1.0, 0.5, 4.0)),     # 0x02f59220 fails -> pi -> leaves range
        (1, 1, (0.0, 0.0), (0.0, 0.0, 0.0)),     # zero dist (if base==0)
    ]):
        self_va, ents_va, _, mxfs, lxfs, mem = make_spring_fixture(
            HEAP_BASE + 0x4000, prev_flags=pf, with_parent_bones=(i != 6)
        )
        if i == 6:
            mem[ents_va + 0x58] = vec3(0.0, 0.0, 0.0)
            mem[ents_va + 0x48] = quat(0.0, 0.0, 0.0, 1.0)
        mem[tgt_va] = vec3(*tv)
        h.run_both(
            0x02F4F840,
            x_in={0: self_va, 1: ents_va, 2: tgt_va},
            mem_init=mem,
            check_ranges=[(self_va + 0x60, 4)],
            stubs=make_phive_ext_stubs(mxfs, lxfs, ret_9220=ret9, ang_9220=ang9),
            label=f"02f4f840_{i}",
        )

    # 18. 0x02f4e690: SpringBone::switchSetting
    for i, new_idx in enumerate((-1, 2, 1, 0)):
        self_va, ents_va, bones_va, mxfs, lxfs, mem = make_spring_fixture(HEAP_BASE + 0x4000, n_bones=3, idx=0)
        if i == 3:
            # Test set64 == 0 path
            mem[ents_va + 0x80] = u64(0)
        h.run_both(
            0x02F4E690,
            x_in={0: self_va, 1: new_idx & 0xFFFFFFFF},
            mem_init=mem,
            check_ranges=[(self_va, 0xA0), (bones_va, 3 * 0x40)],
            stubs=make_phive_ext_stubs(mxfs, lxfs),
            label=f"02f4e690_{i}",
        )

    # 19. 0x02f4f400: SpringBone::calcReturn
    for i in range(4):
        self_va, _, bones_va, mxfs, lxfs, mem = make_spring_fixture(
            HEAP_BASE + 0x4000, n_bones=2, reset_rest=(1 if i == 1 else 0)
        )
        if i == 2:
            # Make accumulated bone+0x10 quat identity so ang <= thresh -> sets state=4!
            for bi in range(2):
                mem[bones_va + bi * 0x40 + 0x10] = quat(0.0, 0.0, 0.0, 1.0)
        elif i == 3:
            # Early return: skel == 0
            mem[self_va + 0x18] = u64(0)
        stubs = make_phive_ext_stubs(mxfs, lxfs)
        stubs[vfn0_ok] = st_rtti_ok
        h.run_both(
            0x02F4F400,
            x_in={0: self_va},
            s_in={0: 0.0166667},
            mem_init=mem,
            check_ranges=[(self_va, 0xA0), (bones_va, 2 * 0x40)],
            stubs=stubs,
            label=f"02f4f400_{i}",
        )

    # 21. 0x02f4fbe0: PhiveSpringBone core 1700-insn solver (ALL major branches!)
    tgt_va  = HEAP_BASE + 0x200
    bxf_va  = HEAP_BASE + 0x220
    ibxf_va = HEAP_BASE + 0x260
    cases_fbe0 = [
        # (use_chain, rate, use_ang_lim, blend_lim, use_twist, ret9, ang9, tv)
        (0, 0.0, 0, 0.0, 0, 1, (0.2, 0.1), (1.0, 2.0, 3.0)),      # rate == 0 early exit!
        (0, 1.0, 0, 0.0, 0, 1, (0.2, 0.1), (1.0, 2.0, 3.0)),      # simple path, rate=1
        (0, 0.6, 1, 0.0, 1, 1, (1.5, 0.9), (2.0, 1.0, 1.5)),      # simple path, rate!=1, clamp + twist
        (0, 0.6, 1, 0.35, 1, 1, (1.5, 0.9), (2.0, 1.0, 1.5)),     # blend_lim != 0!
        (0, 1.0, 1, 0.0, 0, 0, (0.0, 0.0), (2.0, 1.0, 1.5)),      # 0x02f59220 returns 0
        (1, 1.0, 0, 0.0, 0, 1, (0.3, -0.2), (2.5, 0.8, 3.5)),     # chain solver, no twist
        (1, 0.7, 1, 0.25, 1, 1, (1.4, -0.8), (2.5, 0.8, 3.5)),    # chain solver + rate!=1 + clamp + blend_lim + twist!
        (1, 1.0, 1, 0.0, 1, 1, (0.1, 0.1), (2.5, 0.8, 3.5)),      # chain solver inside capsule + twist
        (0, 0.5, 0, 0.0, 0, 1, (math.pi, 0.0), (0.0, 0.0, -5.0)), # anti-parallel v_from->v_to + aim_quat==0 fallback!
        (1, 0.5, 1, 0.4, 1, 1, (2.2, -1.3), (-3.0, -1.5, -2.0)),  # negative quadrant full chain
    ]
    for i, (uc, rt, ual, bl, ut, r9, a9, tv) in enumerate(cases_fbe0):
        self_va, ents_va, bones_va, mxfs, lxfs, mem = make_spring_fixture(
            HEAP_BASE + 0x4000, n_bones=3, use_chain=uc, rate=rt,
            use_ang_lim=ual, blend_lim=bl, use_twist=ut,
        )
        bq = (0.0, 0.0, 0.0, 1.0) if i == 8 else rand_unit_quat(rng)
        bp = (0.0, 0.0, 0.0) if i == 8 else (0.5, 1.0, -0.5)
        iq = (-bq[0], -bq[1], -bq[2], bq[3])
        mem[tgt_va]  = vec3(*tv)
        mem[bxf_va]  = phive_xf(bq, bp)
        mem[ibxf_va] = phive_xf(iq, (-bp[0], -bp[1], -bp[2]))
        h.run_both(
            0x02F4FBE0,
            x_in={0: self_va, 1: ents_va, 2: tgt_va, 3: bxf_va, 4: ibxf_va},
            mem_init=mem,
            check_ranges=[(self_va, 0xA0), (bones_va, 3 * 0x40)],
            stubs=make_phive_ext_stubs(mxfs, lxfs, ret_9220=r9, ang_9220=a9),
            label=f"02f4fbe0_{i}",
        )
    # Edge cases for 0x02f4fbe0: dist==0, rem_w<=1e-4 & tot_w<=1e-4, and 10 randomized chain solves
    for ec in range(12):
        uc = 1 if ec >= 1 else 0
        self_va, ents_va, bones_va, mxfs, lxfs, mem = make_spring_fixture(
            HEAP_BASE + 0x4000, n_bones=3, use_chain=uc,
            rate=rng.choice([1.0, 0.4, 0.85]),
            use_ang_lim=rng.choice([0, 1]),
            blend_lim=rng.choice([0.0, 0.3]),
            use_twist=1,
        )
        if ec == 0:
            # dist == 0 -> reset all bones to identity & exit
            mem[tgt_va] = vec3(0.0, 0.0, 0.0)
            mem[bxf_va] = phive_xf((0, 0, 0, 1), (0, 0, 0))
            mem[ibxf_va] = phive_xf((0, 0, 0, 1), (0, 0, 0))
        elif ec == 1:
            # Tiny weights -> rem_w <= 1e-4 & tot_w <= 1e-4 branches!
            for bi in range(3):
                pv = HEAP_BASE + 0x4000 + 0x1800 + bi * 0x140
                mem[pv + 0x90] = f32(2e-5)
                mem[pv + 0xB0] = f32(2e-5)
            mem[tgt_va] = vec3(1.5, -0.7, 2.3)
            mem[bxf_va] = phive_xf((0, 0, 0, 1), (0.2, -0.1, 0.3))
            mem[ibxf_va] = phive_xf((0, 0, 0, 1), (-0.2, 0.1, -0.3))
        else:
            bq = rand_unit_quat(rng)
            bp = (rng.uniform(-2, 2), rng.uniform(-2, 2), rng.uniform(-2, 2))
            iq = (-bq[0], -bq[1], -bq[2], bq[3])
            mem[tgt_va] = vec3(rng.uniform(-5, 5), rng.uniform(-5, 5), rng.uniform(-5, 5))
            mem[bxf_va] = phive_xf(bq, bp)
            mem[ibxf_va] = phive_xf(iq, (-bp[0], -bp[1], -bp[2]))
        h.run_both(
            0x02F4FBE0,
            x_in={0: self_va, 1: ents_va, 2: tgt_va, 3: bxf_va, 4: ibxf_va},
            mem_init=mem,
            check_ranges=[(self_va, 0xA0), (bones_va, 3 * 0x40)],
            stubs=make_phive_ext_stubs(mxfs, lxfs, ret_9220=1,
                                       ang_9220=(rng.uniform(-2.0, 2.0), rng.uniform(-2.0, 2.0))),
            label=f"02f4fbe0_edge_{ec}",
        )

    # 20. 0x02f4eaa0: PhiveSpringBone main active update(self, dt)
    def mut_51670(ctx: StubCtx, sva: int):
        # Slightly rotate bone[0]+0x10 so prog < total triggers v2/v3 angle diffs!
        b_arr = struct.unpack("<Q", ctx.rd(sva + 0x78, 8))[0]
        if b_arr:
            ctx.wr(b_arr + 0x10, quat(0.1, 0.2, 0.3, 0.92736185))

    cases_eaa0 = [
        # (state_38, prev_flags, use_range, use_chain, reset_rest, prog, total)
        (0, 0, 0, 0, 0, 0.0, 1.0),   # st==0 copy tgt->cur, prev_flags=0 init prog/total
        (1, 1, 0, 0, 1, 0.2, 1.0),   # st==1 identity cur + reset_rest=1
        (2, 1, 0, 1, 0, 0.2, 1.5),   # st==2 active chain solver + prog < total
        (2, 1, 0, 0, 0, 1.5, 1.0),   # st==2 prog >= total -> rate=1.0
        (2, 0, 1, 0, 0, 0.0, 1.0),   # use_range=1 out of range -> return branch (ang > thresh)
        (2, 0, 1, 0, 0, 0.0, 1.0),   # use_range=1 out of range -> return branch (ang <= thresh)
    ]
    for i, (st38, pf, ur, uc, rr, prg, tot) in enumerate(cases_eaa0):
        self_va, _, bones_va, mxfs, lxfs, mem = make_spring_fixture(
            HEAP_BASE + 0x4000, n_bones=2, use_chain=uc, use_range=ur,
            reset_rest=rr, prev_flags=pf, state_38=st38, prog=prg, total=tot,
        )
        if i in (4, 5):
            # Put target very far away so updateTargetInRange clears bit 0
            mem[self_va + 0x50] = vec3(500.0, 0.0, 0.0)
        if i == 5:
            for bi in range(2):
                mem[bones_va + bi * 0x40 + 0x10] = quat(0.0, 0.0, 0.0, 1.0)
        stubs = make_phive_ext_stubs(mxfs, lxfs, mutate_51670=mut_51670)
        stubs[vfn0_ok] = st_rtti_ok
        h.run_both(
            0x02F4EAA0,
            x_in={0: self_va},
            s_in={0: 0.0166667},
            mem_init=mem,
            check_ranges=[(self_va, 0xA0), (bones_va, 2 * 0x40)],
            stubs=stubs,
            label=f"02f4eaa0_{i}",
        )

    # 22. 0x02f4a1a0: PhiveBoneConstraint::evalDriverPos
    for mode in (-1, -2, 1, -99):
        base = HEAP_BASE + 0x5000
        self_va  = base + 0x000
        res_va   = base + 0x100
        descs_va = base + 0x500
        bmap_va  = base + 0x900
        cache_va = base + 0xA00
        flags_va = base + 0xB00
        mxf_va   = base + 0xC00
        lxf_va   = base + 0xD00

        mxfs = {i: mxf_va + i * 0x20 for i in range(6)}
        lxfs = {i: lxf_va + i * 0x20 for i in range(6)}
        mem = {}
        for i in range(6):
            mem[mxfs[i]] = phive_xf(rand_unit_quat(rng), (1.0 + i, -2.0 + i, 3.0))
            mem[lxfs[i]] = phive_xf(rand_unit_quat(rng), (0.5 + i, 1.5, -0.5))

        mem[self_va + 0x08] = u64(base + 0x80)  # skel
        mem[self_va + 0x10] = u64(res_va)
        mem[self_va + 0x20] = u32(4)
        mem[self_va + 0x28] = u64(bmap_va)
        mem[self_va + 0x40] = u32(2)
        mem[self_va + 0x48] = u64(cache_va)
        mem[self_va + 0x50] = u32(2)
        mem[self_va + 0x58] = u64(flags_va)

        mem[res_va + 0x268] = u32(2)
        mem[res_va + 0x270] = u64(descs_va)

        # desc[0]
        mem[descs_va + 0x48]  = u32(0)  # map_i = 0
        mem[descs_va + 0x68]  = vec3(0.25, -0.5, 0.75)
        mem[descs_va + 0x108] = i32(0 if mode == -99 else mode)

        # bmap[0] = (0, 2) or (-1, -1) for early exit
        mem[bmap_va + 0] = i16(-1 if mode == -99 else 0) + i16(2)
        mem[bmap_va + 4] = i16(0) + i16(3)

        h.run_both(
            0x02F4A1A0,
            x_in={0: self_va, 1: 0},
            mem_init=mem,
            check_ranges=[(cache_va, 0x38), (flags_va, 4)],
            stubs=make_phive_ext_stubs(mxfs, lxfs),
            label=f"02f4a1a0_mode_{mode}",
        )


# ============================================================================
# Group C: LookAt COLD Callees & Helpers (7 PCs)
# ============================================================================

def test_group_c(h: Harness, rng: random.Random):
    print("Testing Group C (7 PCs: 0x02f565d0..0x02f58110)...")
    vfn0_ok = STUB_BASE + 0x100
    vfn60_get = STUB_BASE + 0x140
    guard_va = 0x04493680

    def st_rtti_ok(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1)))
        ctx.set_x(0, 1)

    def st_vfn60_get(ctx: StubCtx, addr: int):
        sub = ctx.get_x(0)
        mat_p = ctx.get_x(1)
        scl_p = ctx.get_x(2)
        bid = ctx.get_x(3)
        ctx.log.append((addr, sub, bid))
        ctx.wr(mat_p, quat_to_mat34((0.0, 0.0, 0.0, 1.0), (1.0, 2.0, 3.0)))
        ctx.wr(scl_p, vec3(1.0, 1.0, 1.0))

    # 23. 0x02f565d0: PhiveModel::findBoneIdxById
    mod_va = HEAP_BASE + 0x100
    arr_va = HEAP_BASE + 0x200
    for i, (cnt, target_id) in enumerate([(0, 5), (4, 42), (4, 99), (4, 10)]):
        mem = {
            mod_va + 0x08: u32(cnt),
            mod_va + 0x10: u64(arr_va),
            arr_va: struct.pack("<4H", 10, 20, 42, 77),
        }
        h.run_both(
            0x02F565D0,
            x_in={0: mod_va, 1: target_id},
            mem_init=mem,
            check_x0=True,
            label=f"02f565d0_{i}",
        )

    # 24. 0x02f56fa0: PhiveModel::blendBoneXf
    euls = {i: (0.2 * i, -0.3 * i, 0.4 * i) for i in range(4)}
    poss = {i: (float(i), -float(i), 0.5) for i in range(4)}
    mod_va, _, sub_va, base_mem = build_model_fixture(HEAP_BASE + 0x1000, euls, poss, vfn0_va=vfn0_ok)
    base_mem[struct.unpack("<Q", base_mem[sub_va])[0] + 0x60] = u64(vfn60_get)
    xfa_va, xfb_va = HEAP_BASE + 0x200, HEAP_BASE + 0x240
    for i, (dr, dp) in enumerate([(1, 1), (1, 0), (0, 1), (0, 0)]):
        mem = dict(base_mem)
        mem[xfa_va] = phive_xf(rand_unit_quat(rng), (1.0, 2.0, 3.0))
        mem[xfb_va] = phive_xf(rand_unit_quat(rng), (4.0, -1.0, 0.5))
        stubs = make_phive_ext_stubs({}, {})
        stubs[vfn60_get] = st_vfn60_get
        h.run_both(
            0x02F56FA0,
            x_in={0: mod_va, 1: xfa_va, 2: xfb_va, 3: 1, 4: dr, 5: dp},
            s_in={0: 0.35},
            mem_init=mem,
            stubs=stubs,
            label=f"02f56fa0_{dr}_{dp}",
        )

    # Shared LookAt fixture builder
    def make_lookat_fixture(base: int):
        self_va  = base + 0x000
        other_va = base + 0x080
        skel_va  = base + 0x100
        oskel_va = base + 0x140
        res_va   = base + 0x200
        bmap_va  = base + 0x600
        warr_va  = base + 0x640
        oarr_va  = base + 0x680
        farr_va  = base + 0x700
        d2e_va   = base + 0x800   # 3 * 0xd0
        d26_va   = base + 0xC00   # 3 * 0x130
        mxf_va   = base + 0x1400
        lxf_va   = base + 0x1600

        m1_va, _, sub1_va, mem = build_model_fixture(base + 0x2000, euls, poss, vfn0_va=vfn0_ok)
        m2_va, _, sub2_va, mem2 = build_model_fixture(base + 0x4000, euls, poss, vfn0_va=vfn0_ok)
        mem.update(mem2)
        mem[guard_va] = u8(1)
        mem[struct.unpack("<Q", mem[sub1_va])[0] + 0x60] = u64(vfn60_get)
        mem[struct.unpack("<Q", mem[sub2_va])[0] + 0x60] = u64(vfn60_get)
        # Modify m2 map so bone 2 is NOT found in other (tests rest-pose fallback!)
        mem[base + 0x4000 + 0xB00] = struct.pack("<6h", 0, 1, 99, 3, 4, 5)

        mxfs = {i: mxf_va + i * 0x20 for i in range(6)}
        lxfs = {i: lxf_va + i * 0x20 for i in range(6)}
        for i in range(6):
            mem[mxfs[i]] = phive_xf(rand_unit_quat(rng), (0.5 * i, 1.0, -0.3 * i))
            mem[lxfs[i]] = phive_xf(rand_unit_quat(rng), (0.2 * i, -0.5, 0.4))

        mem[skel_va + 0x08]  = u64(m1_va)
        mem[oskel_va + 0x08] = u64(m2_va)

        mem[self_va + 0x08]  = u64(skel_va)
        mem[self_va + 0x10]  = u64(res_va)
        mem[self_va + 0x18]  = u32(1)  # flags & 0x41 == 1
        mem[self_va + 0x20]  = u32(4)
        mem[self_va + 0x28]  = u64(bmap_va)
        mem[self_va + 0x30]  = u32(3)
        mem[self_va + 0x38]  = u64(warr_va)
        mem[self_va + 0x40]  = u32(3)
        mem[self_va + 0x48]  = u64(oarr_va)
        mem[self_va + 0x50]  = u32(3)
        mem[self_va + 0x58]  = u64(farr_va)
        mem[other_va + 0x08] = u64(oskel_va)

        mem[res_va + 0x218] = u32(3)
        mem[res_va + 0x268] = u32(3)
        mem[res_va + 0x270] = u64(d26_va)
        mem[res_va + 0x290] = u32(3)
        mem[res_va + 0x2E0] = u32(3)
        mem[res_va + 0x2E8] = u64(d2e_va)

        # bmap[0..3]: (valid, bid)
        mem[bmap_va + 0]  = i16(0) + i16(1)
        mem[bmap_va + 4]  = i16(0) + i16(2)
        mem[bmap_va + 8]  = i16(-1) + i16(-1)
        mem[bmap_va + 12] = i16(0) + i16(3)

        # weights (stride 8)
        mem[warr_va + 0]  = u8(0x07) + b"\x00\x00\x00" + f32(0.5)   # active, tgt=1
        mem[warr_va + 8]  = u8(0x03) + b"\x00\x00\x00" + f32(0.8)   # no 0x0c, tgt=0
        mem[warr_va + 16] = u8(0x0F) + b"\x00\x00\x00" + f32(0.0)   # cur=0

        # d2e descriptors (stride 0xd0)
        for i, (bi, r_flag, p_flag) in enumerate([(0, 0, 0), (1, 0x80000000, 0), (2, 0, 0x80000000)]):
            dv = d2e_va + i * 0xD0
            mem[dv + 0x48] = i32(bi)
            mem[dv + 0x88] = u32(p_flag)
            mem[dv + 0xC8] = u32(r_flag)

        # overrides (stride 0x1c) + d26 descriptors (stride 0x130)
        for i, (en, ang, pos, bi) in enumerate([
            (1, (0.3, -0.4, 0.2), (1.0, 2.0, 3.0), 0),
            (0, (0.0, 0.0, 0.0), (0.0, 0.0, 0.0), 1),
            (1, (math.pi, 0.0, 0.0), (-1.0, 0.5, 0.2), 1),  # aim_quat returns 0!
        ]):
            ov = oarr_va + i * 0x1C
            mem[ov + 0x00] = vec3(*ang)
            mem[ov + 0x0C] = vec3(*pos)
            mem[ov + 0x18] = u8(en)
            dv = d26_va + i * 0x130
            mem[dv + 0x48]  = i32(bi)
            mem[dv + 0x68]  = vec3(0.1, -0.2, 0.3)
            mem[dv + 0x90]  = quat(*rand_unit_quat(rng))
            mem[dv + 0xB8]  = vec3(0, 0, 1)
            mem[dv + 0xE0]  = vec3(0, 1, 0)
            mem[dv + 0x120] = vec3(1, 0, 0)

        return self_va, other_va, warr_va, farr_va, mxfs, lxfs, mem

    # 25. 0x02f48a10: LookAt::applyDirect
    self_va, other_va, warr_va, farr_va, mxfs, lxfs, mem = make_lookat_fixture(HEAP_BASE + 0x6000)
    h.run_both(
        0x02F48A10,
        x_in={0: self_va},
        mem_init=mem,
        stubs=make_phive_ext_stubs(mxfs, lxfs),
        label="02f48a10_active",
    )

    # 26. 0x02f48b50: LookAt::applyBlend (tests both found-in-other AND rest-pose fallback!)
    stubs = make_phive_ext_stubs(mxfs, lxfs)
    stubs[vfn0_ok] = st_rtti_ok
    stubs[vfn60_get] = st_vfn60_get
    h.run_both(
        0x02F48B50,
        x_in={0: self_va, 1: other_va},
        s_in={0: 0.4},
        mem_init=mem,
        stubs=stubs,
        label="02f48b50_blend",
    )

    # 27. 0x02f48d30: LookAt::updateWeights
    for flags_val, step in [(1, 0.2), (1, 1.5), (0, 0.3), (0x41, 2.0)]:
        m2 = dict(mem)
        m2[self_va + 0x18] = u32(flags_val)
        h.run_both(
            0x02F48D30,
            x_in={0: self_va},
            s_in={0: step},
            mem_init=m2,
            check_ranges=[(warr_va, 24)],
            check_x0=True,
            label=f"02f48d30_f{flags_val:x}_{step}",
        )

    # 28. 0x02f48ed0: LookAt::applyOverride (direct-calls hle_game_02f59530!)
    h.run_both(
        0x02F48ED0,
        x_in={0: self_va},
        mem_init=mem,
        check_ranges=[(farr_va, 4)],
        stubs=make_phive_ext_stubs(mxfs, lxfs),
        label="02f48ed0_override",
    )

    # 29. 0x02f58110: PhiveSkel::resetBoneToRest
    skel_va = HEAP_BASE + 0x8000
    xf_arr  = HEAP_BASE + 0x8100
    fl_arr  = HEAP_BASE + 0x8200
    m3_va, _, _, mem3 = build_model_fixture(HEAP_BASE + 0x9000, euls, poss, vfn0_va=vfn0_ok)
    mem3[guard_va] = u8(1)
    mem3[skel_va + 0x08] = u64(m3_va)
    mem3[skel_va + 0x10] = u32(4)
    mem3[skel_va + 0x18] = u64(xf_arr)
    mem3[skel_va + 0x30] = u32(4)
    mem3[skel_va + 0x38] = u64(fl_arr)
    mem3[skel_va + 0x40] = u8(1)
    stubs = make_phive_ext_stubs({}, {})
    stubs[vfn0_ok] = st_rtti_ok
    h.run_both(
        0x02F58110,
        x_in={0: skel_va, 1: 2},
        mem_init=mem3,
        check_ranges=[(xf_arr, 4 * 28), (fl_arr, 4), (skel_va + 0x40, 1)],
        stubs=stubs,
        label="02f58110_reset",
    )


# ============================================================================
# Group D: ASModelCalcCallback & ASSkelBlender (17 PCs)
# ============================================================================

def test_group_d(h: Harness, rng: random.Random):
    print("Testing Group D (17 PCs: 0x02668b60..0x02f44270)...")

    # Virtual stub addresses
    VFN_DLG_TRUE   = STUB_BASE + 0x200
    VFN_DLG_INV    = STUB_BASE + 0x210
    VFN_SM_GET     = STUB_BASE + 0x220
    VFN_SM_SET     = STUB_BASE + 0x230
    VFN_CB_PRE     = STUB_BASE + 0x240
    VFN_CB_MID     = STUB_BASE + 0x250
    VFN_CB_POST    = STUB_BASE + 0x260
    VFN_TGT_58     = STUB_BASE + 0x270
    VFN_TGT_60     = STUB_BASE + 0x280
    VFN_TGT_78     = STUB_BASE + 0x290
    VFN_TGT_88     = STUB_BASE + 0x2A0
    VFN_NOTIF_50   = STUB_BASE + 0x2B0

    def st_dlg_true(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0)))
        ctx.set_x(0, 1)

    def st_dlg_inv(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1)))

    def st_dlg_inv_deref(ctx: StubCtx, addr: int):
        # For 0x02668ee0 where arg is stack {mat_ptr, -1}; for scalar args log raw value
        a = ctx.get_x(1)
        if STACK_BASE <= a < STACK_BASE + STACK_SIZE:
            mat_p = struct.unpack("<Q", ctx.rd(a, 8))[0]
            flag = struct.unpack("<I", ctx.rd(a + 8, 4))[0]
            ctx.log.append((addr, ctx.get_x(0), flag, ctx.rd(mat_p, 48)))
            ctx.wr(mat_p, f32(2.5))
        else:
            ctx.log.append((addr, ctx.get_x(0), a))

    def st_sm_get(ctx: StubCtx, addr: int):
        sm, mp, sp, j = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)
        ctx.log.append((addr, sm, j))
        ctx.wr(mp, quat_to_mat34((0.0, 0.0, 0.0, 1.0), (float(j), 1.0, -2.0)))
        ctx.wr(sp, vec3(1.0 + 0.1 * j, 1.0, 1.0))

    def st_sm_set(ctx: StubCtx, addr: int):
        sm, mp, sp, j = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)
        ctx.log.append((addr, sm, ctx.rd(mp, 48), ctx.rd(sp, 12), j))

    def st_cb_v(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_x(1)))

    def st_tgt_58(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0)))
        ctx.set_x(0, 2)  # 2 submodels

    def st_tgt_60(ctx: StubCtx, addr: int):
        mi = ctx.get_x(1)
        ctx.log.append((addr, ctx.get_x(0), mi))
        ctx.set_x(0, 3 if mi == 0 else 0)

    def st_tgt_78(ctx: StubCtx, addr: int):
        tgt, mp, sp, mi, bi = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4)
        ctx.log.append((addr, tgt, mi, bi))
        ctx.wr(mp, quat_to_mat34((0.1, 0.2, 0.3, 0.92736185), (1.0 + bi, -0.5, 2.0)))
        ctx.wr(sp, vec3(1.2, 0.9, 1.1))

    def st_tgt_88(ctx: StubCtx, addr: int):
        tgt, mp, sp, mi, bi = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4)
        ctx.log.append((addr, tgt, ctx.rd(mp, 48), ctx.rd(sp, 12), mi, bi))

    def st_notif_50(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_s_bits(0)))

    base_stubs = {
        VFN_DLG_TRUE: st_dlg_true,
        VFN_DLG_INV:  st_dlg_inv,
        VFN_SM_GET:   st_sm_get,
        VFN_SM_SET:   st_sm_set,
        VFN_CB_PRE:   st_cb_v,
        VFN_CB_MID:   st_cb_v,
        VFN_CB_POST:  st_cb_v,
        VFN_TGT_58:   st_tgt_58,
        VFN_TGT_60:   st_tgt_60,
        VFN_TGT_78:   st_tgt_78,
        VFN_TGT_88:   st_tgt_88,
        VFN_NOTIF_50: st_notif_50,
    }

    # Build ModelCalcCallback fixture (also usable as outer+0xb8 for ASModelCalcCallback)
    def make_cb_fixture(base: int, bound_mask: bool = True, flag170: int = 1,
                        flag171: int = 1, flag172: int = 1,
                        v40=0x01047B30, v48=0x02669200, v50=0x02669620):
        outer_va = base + 0x000
        cb_va    = outer_va + 0x0B8
        cb_vt    = base + 0x400
        dlg_vt_b = base + 0x480
        dlg_vt_e = 0x0415A510  # real NSO empty delegate vtable (+0=0x02664fc0, +10=0x02664fd0)
        mgr_va   = base + 0x500
        marr_va  = base + 0x560
        mslot0   = base + 0x580
        sm0_va   = base + 0x5A0
        sm_vt    = base + 0x600
        earr_va  = base + 0x680
        b0_va    = base + 0x700  # 2 * 0x60

        mem = {}
        mem[cb_va + 0x00] = u64(cb_vt)
        mem[cb_vt + 0x40] = u64(v40)
        mem[cb_vt + 0x48] = u64(v48)
        mem[cb_vt + 0x50] = u64(v50)

        mem[dlg_vt_b + 0x00] = u64(VFN_DLG_INV)
        mem[dlg_vt_b + 0x10] = u64(VFN_DLG_TRUE)

        # Delegates inside cb: +0x18 (pre), +0x38..+0x98 (4 mid), +0xb8..+0x118 (4 post)
        mem[cb_va + 0x18] = u64(dlg_vt_b if bound_mask else dlg_vt_e)
        for k in range(4):
            vt = dlg_vt_b if (bound_mask and (k % 2 == 0)) else dlg_vt_e
            mem[cb_va + 0x38 + k * 0x20] = u64(vt)
            mem[cb_va + 0xB8 + k * 0x20] = u64(vt)
            mem[cb_va + 0x178 + k] = u8(1 if k in (0, 1) else 0)

        mem[cb_va + 0x08]  = u32(1)
        mem[cb_va + 0x10]  = u64(earr_va)
        mem[cb_va + 0x160] = u64(mgr_va)
        mem[cb_va + 0x170] = u8(flag170)
        mem[cb_va + 0x171] = u8(flag171)
        mem[cb_va + 0x172] = u8(flag172)
        mem[cb_va + 0x174] = u32(0x12345678)

        mem[mgr_va + 0x30] = u32(1)
        mem[mgr_va + 0x38] = u64(marr_va)
        mem[marr_va] = u64(mslot0)
        mem[mslot0]  = u64(sm0_va)
        mem[sm0_va]  = u64(sm_vt)
        mem[sm_vt + 0x48] = u64(VFN_SM_SET)
        mem[sm_vt + 0x60] = u64(VFN_SM_GET)

        mem[earr_va + 0x00] = u32(2)
        mem[earr_va + 0x08] = u64(b0_va)
        # Bone 0: bound delegate, Bone 1: empty delegate
        mem[b0_va + 0x00] = u64(dlg_vt_b if bound_mask else dlg_vt_e)
        mem[b0_va + 0x60] = u64(dlg_vt_e)
        # Pre-fill saved mat/scale slots for restore tests
        for j in range(2):
            mem[b0_va + j * 0x60 + 0x20] = quat_to_mat34((0, 0, 0, 1), (float(j), 2.0, 3.0))
            mem[b0_va + j * 0x60 + 0x50] = vec3(1.0, 1.0, 1.0)

        return outer_va, cb_va, b0_va, dlg_vt_b, dlg_vt_e, mem

    # 30. 0x02668b60: ModelCalcCallback::saveBoneXfs
    for umask in (0, 1):
        _, cb_va, b0_va, _, _, mem = make_cb_fixture(HEAP_BASE + 0x1000, flag170=0)
        h.run_both(
            0x02668B60,
            x_in={0: cb_va, 1: umask},
            mem_init=mem,
            check_ranges=[(cb_va + 0x170, 4), (b0_va, 2 * 0x60)],
            stubs=base_stubs,
            label=f"02668b60_m{umask}",
        )

    # 31. 0x02668d20: ModelCalcCallback::restoreBoneXfs
    for umask, f170 in [(0, 1), (1, 1), (0, 0)]:
        _, cb_va, b0_va, _, _, mem = make_cb_fixture(HEAP_BASE + 0x1000, flag170=f170)
        h.run_both(
            0x02668D20,
            x_in={0: cb_va, 1: umask},
            mem_init=mem,
            stubs=base_stubs,
            label=f"02668d20_m{umask}_f{f170}",
        )

    # 32. 0x02668ee0: ModelCalcCallback::applyBoneCallbacks
    _, cb_va, _, _, _, mem = make_cb_fixture(HEAP_BASE + 0x1000)
    st_ee0 = dict(base_stubs)
    st_ee0[VFN_DLG_INV] = st_dlg_inv_deref
    h.run_both(
        0x02668EE0,
        x_in={0: cb_va},
        mem_init=mem,
        stubs=st_ee0,
        label="02668ee0_apply",
    )

    # 33. 0x02669020: ModelCalcCallback::syncSavedBones
    for f170 in (0, 1):
        _, cb_va, b0_va, _, _, mem = make_cb_fixture(HEAP_BASE + 0x1000, flag170=f170)
        h.run_both(
            0x02669020,
            x_in={0: cb_va},
            mem_init=mem,
            check_ranges=[(cb_va + 0x170, 4), (b0_va, 2 * 0x60)],
            stubs=base_stubs,
            label=f"02669020_f{f170}",
        )

    # 34. 0x02669200: ModelCalcCallback::calcMidBase
    for f171, f172 in [(0, 0), (1, 0), (0, 1)]:
        _, cb_va, b0_va, _, _, mem = make_cb_fixture(HEAP_BASE + 0x1000, flag171=f171, flag172=f172)
        h.run_both(
            0x02669200,
            x_in={0: cb_va},
            mem_init=mem,
            check_ranges=[(cb_va + 0x170, 4), (b0_va, 2 * 0x60)],
            stubs=st_ee0,
            label=f"02669200_{f171}_{f172}",
        )

    # 35. 0x02669240: ModelCalcCallback::calcPre
    for v40, bnd in [(0x01047B30, False), (0x01047B30, True), (VFN_CB_PRE, True)]:
        _, cb_va, _, _, _, mem = make_cb_fixture(HEAP_BASE + 0x1000, bound_mask=bnd, v40=v40)
        h.run_both(
            0x02669240,
            x_in={0: cb_va, 1: 0xDEAD0001},
            mem_init=mem,
            stubs=base_stubs,
            label=f"02669240_{v40:x}_{int(bnd)}",
        )

    # 36. 0x026692a0: ModelCalcCallback::calcMid
    for v48, f172 in [(0x02669200, 1), (VFN_CB_MID, 1), (VFN_CB_MID, 0)]:
        _, cb_va, _, _, _, mem = make_cb_fixture(HEAP_BASE + 0x1000, v48=v48, flag172=f172)
        h.run_both(
            0x026692A0,
            x_in={0: cb_va, 1: 0xDEAD0002},
            mem_init=mem,
            check_ranges=[(cb_va + 0x174, 4)],
            stubs=st_ee0,
            label=f"026692a0_{v48:x}_{f172}",
        )

    # 37. 0x026693b0: ModelCalcCallback::calcPost
    for v50 in (0x02669620, 0x02664FB0, VFN_CB_POST):
        _, cb_va, _, _, _, mem = make_cb_fixture(HEAP_BASE + 0x1000, v50=v50)
        h.run_both(
            0x026693B0,
            x_in={0: cb_va, 1: 0xDEAD0003},
            mem_init=mem,
            stubs=base_stubs,
            label=f"026693b0_{v50:x}",
        )

    # Build ASController + ASSkelBlender + Notify fixture for 0x02f255c0, 0x02f27c80,
    # 0x02f44270, 0x02f2ada0, 0x02f27d20, 0x02661520, 0x02661530, 0x02664e40, 0x02664f90
    def make_as_ctrl_fixture(base: int, bld_active: int = 1, notif_on: int = 1):
        ctrl_va  = base + 0x000
        larr_va  = base + 0x2000
        lay0_va  = base + 0x2100
        lay1_va  = base + 0x2200
        robj0_va = base + 0x2300
        tgt_va   = base + 0x2400
        tgt_vt   = base + 0x2480
        bld_va   = base + 0x2580
        bmarr_va = base + 0x25C0
        bst0_va  = base + 0x2640  # 3 * 0x28
        mask0_va = base + 0x2800
        mbits_va = base + 0x2840  # 2 * 0x80
        notif_va = base + 0x2A00
        nmarr_va = base + 0x2C00
        nbarr_va = base + 0x2C40
        ncb_va   = base + 0x2D00
        ncb_vt   = base + 0x2D40

        mem = {}
        mem[ctrl_va + 0x18]   = u32(2)
        mem[ctrl_va + 0x20]   = u64(larr_va)
        mem[ctrl_va + 0x28]   = u64(tgt_va)
        mem[ctrl_va + 0x30]   = u64(bld_va)
        mem[ctrl_va + 0x40]   = u64(notif_va)
        mem[ctrl_va + 0x1D09] = u8(0)

        # Layer entries (stride 0x10): [0]=layer_ptr, [8]=mask_ptr
        mem[larr_va + 0x00] = u64(lay0_va)
        mem[larr_va + 0x08] = u64(mask0_va)
        mem[larr_va + 0x10] = u64(lay1_va)
        mem[larr_va + 0x18] = u64(0)

        # Layer 0: has reset_obj, weight at +0x7c+0x0c = +0x88, need_blend at +0x8c
        mem[lay0_va + 0x28] = u64(robj0_va)
        mem[lay0_va + 0x88] = f32(0.4)
        mem[lay0_va + 0x8C] = u8(1)
        # Layer 1: no reset_obj, weight=0.6, need_blend=0
        mem[lay1_va + 0x28] = u64(0)
        mem[lay1_va + 0x88] = f32(0.6)
        mem[lay1_va + 0x8C] = u8(0)

        # Reset obj: m_idx=+8, b_idx=+10
        mem[robj0_va + 0x08] = i16(0)
        mem[robj0_va + 0x0A] = i16(2)

        # Skel target vtable
        mem[tgt_va] = u64(tgt_vt)
        mem[tgt_vt + 0x58] = u64(VFN_TGT_58)
        mem[tgt_vt + 0x60] = u64(VFN_TGT_60)
        mem[tgt_vt + 0x78] = u64(VFN_TGT_78)
        mem[tgt_vt + 0x88] = u64(VFN_TGT_88)

        # Mask 0: bitmask allows bone 0 and bone 2 (not bone 1 -> bone 1 falls through to layer 1 need_blend=0!)
        mem[mask0_va + 0x08] = u32(2)
        mem[mask0_va + 0x10] = u64(mbits_va)
        mem[mbits_va + 0x00] = u32(0b001)  # bone 0 masked IN for layer 0 (need_blend=1)

        # Blender
        mem[bld_va + 0x08] = u32(2)
        mem[bld_va + 0x10] = u64(bmarr_va)
        mem[bld_va + 0x18] = u8(bld_active)
        mem[bmarr_va + 0x00] = u32(3)
        mem[bmarr_va + 0x08] = u64(bst0_va)
        for bi in range(3):
            bs = bst0_va + bi * 0x28
            mem[bs + 0x00] = vec3(float(bi), -0.5, 0.25)
            mem[bs + 0x0C] = quat(*rand_unit_quat(rng))
            mem[bs + 0x1C] = vec3(1.0, 1.0, 1.0)

        # Notify obj
        mem[notif_va + 0xDC]  = u8(notif_on)
        mem[notif_va + 0x100] = u32(2)
        mem[notif_va + 0x108] = u64(nmarr_va)
        mem[nmarr_va + 0x08]  = u32(3)
        mem[nmarr_va + 0x10]  = u64(nbarr_va)
        mem[nbarr_va + 0x08]  = u64(ncb_va)   # bone 0 has cb
        mem[nbarr_va + 0x18]  = u64(0)        # bone 1 has null cb
        mem[nbarr_va + 0x28]  = u64(ncb_va)   # bone 2 has cb
        mem[ncb_va]           = u64(ncb_vt)
        mem[ncb_vt + 0x50]    = u64(VFN_NOTIF_50)

        return ctrl_va, lay0_va, lay1_va, robj0_va, tgt_va, bld_va, bst0_va, notif_va, mem

    ctrl_va, lay0_va, lay1_va, robj0_va, tgt_va, bld_va, bst0_va, notif_va, as_mem = make_as_ctrl_fixture(HEAP_BASE + 0x4000)
    as_stubs = dict(base_stubs)
    as_stubs.update(make_phive_ext_stubs({}, {}))

    # 43. 0x02f255c0: ASLayer::resetBoneToIdentity
    h.run_both(
        0x02F255C0,
        x_in={0: robj0_va, 1: tgt_va},
        mem_init=as_mem,
        stubs=as_stubs,
        label="02f255c0_reset",
    )

    # 42. 0x02f27c80: ASController::applyBoneResets
    for skip_flag in (0, 4):
        m2 = dict(as_mem)
        m2[ctrl_va + 0x1D09] = u8(skip_flag)
        h.run_both(
            0x02F27C80,
            x_in={0: ctrl_va},
            mem_init=m2,
            stubs=as_stubs,
            label=f"02f27c80_f{skip_flag}",
        )

    # 46. 0x02f44270: ASBlender::notifyBoneWeight
    for bi in (0, 1):
        h.run_both(
            0x02F44270,
            x_in={0: notif_va, 1: 0, 2: bi},
            s_in={0: 0.75},
            mem_init=as_mem,
            stubs=as_stubs,
            label=f"02f44270_b{bi}",
        )

    # 45. 0x02f2ada0: ASSkelBlender::blend (active blend, all_done=1 -> clears flag, inactive)
    arg_va = HEAP_BASE + 0x8000
    for case in range(3):
        m2 = dict(as_mem)
        m2[arg_va + 0x00] = u64(tgt_va)
        m2[arg_va + 0x08] = u32(2 if case < 2 else 0)
        m2[arg_va + 0x10] = u64(notif_va)
        m2[arg_va + 0x18] = u64(HEAP_BASE + 0x4000 + 0x2800)  # mask0
        m2[arg_va + 0x20] = u64(0)
        m2[arg_va + 0x118] = u64(lay0_va + 0x7C)
        m2[arg_va + 0x120] = u64(lay1_va + 0x7C)
        if case == 1:
            # All weights >= 1.0 -> all_done=1 clears [bld+0x18]!
            m2[lay0_va + 0x88] = f32(1.0)
            m2[lay1_va + 0x88] = f32(1.0)
        elif case == 2:
            m2[bld_va + 0x18] = u8(0)
        h.run_both(
            0x02F2ADA0,
            x_in={0: bld_va, 1: arg_va},
            mem_init=m2,
            check_ranges=[(bld_va, 0x20), (bst0_va, 3 * 0x28)],
            stubs=as_stubs,
            label=f"02f2ada0_{case}",
        )

    # 44. 0x02f27d20: ASController::calcSkeletalBlend
    h.run_both(
        0x02F27D20,
        x_in={0: ctrl_va},
        mem_init=as_mem,
        check_ranges=[(bld_va, 0x20), (bst0_va, 3 * 0x28), (lay0_va + 0x8C, 1), (lay1_va + 0x8C, 1)],
        stubs=as_stubs,
        label="02f27d20_blend",
    )

    # 38, 39, 40, 41: ASModelCalcCallback::calcMidImpl (0x02664e40), calcMidThunk (0x02664f90),
    #                 applyBoneResetsThunk (0x02661520), calcSkelBlendThunk (0x02661530)
    for f_a4, f_2b9 in [(1, 1), (1, 0), (0, 0)]:
        outer_va, cb_va, b0_va, dlg_vt_b, dlg_vt_e, mem = make_cb_fixture(HEAP_BASE + 0x1000, v48=0x02664F90)
        mem.update(as_mem)
        mem[outer_va + 0x70]  = u64(ctrl_va)
        mem[outer_va + 0xA4]  = u8(f_a4)
        mem[outer_va + 0x2B8] = u8(0)
        mem[outer_va + 0x2B9] = u8(f_2b9)
        mem[outer_va + 0x130] = u64(dlg_vt_b)  # triggers saveBoneXfs + [outer+0x2b8]=1!
        for k in range(4):
            mem[outer_va + 0x230 + k] = u8(1 if k < 2 else 0)
            mem[outer_va + 0x238 + k * 0x20] = u64(dlg_vt_b if k == 0 else dlg_vt_e)
        st_outer = dict(as_stubs)
        st_outer[VFN_DLG_INV] = st_dlg_inv_deref
        # For outer+0x238 delegate, arg is 0xCAFEBABE (not stack ptr!), so give it separate vtable
        dlg_vt_o = HEAP_BASE + 0x14C0
        mem[dlg_vt_o + 0x00] = u64(VFN_CB_POST)  # logs (addr, x0, x1) without deref
        mem[dlg_vt_o + 0x10] = u64(VFN_DLG_TRUE)
        mem[outer_va + 0x238] = u64(dlg_vt_o)

        h.run_both(
            0x02664E40,
            x_in={0: outer_va},
            mem_init=mem,
            check_ranges=[(outer_va + 0x2B8, 4), (cb_va + 0x170, 4), (b0_va, 2 * 0x60), (bst0_va, 3 * 0x28)],
            stubs=st_outer,
            label=f"02664e40_{f_a4}_{f_2b9}",
        )

    # 39. 0x02664f90 (thunk: x0 -= 0xb8 -> 0x02664e40)
    h.run_both(
        0x02664F90,
        x_in={0: cb_va},
        mem_init=mem,
        check_ranges=[(outer_va + 0x2B8, 4), (cb_va + 0x170, 4)],
        stubs=st_outer,
        label="02664f90_thunk",
    )

    # 40. 0x02661520 (thunk -> 0x02f27c80) & 41. 0x02661530 (thunk -> 0x02f27d20)
    h.run_both(0x02661520, x_in={0: outer_va}, mem_init=mem, stubs=as_stubs, label="02661520_thunk")
    h.run_both(
        0x02661530,
        x_in={0: outer_va},
        mem_init=mem,
        check_ranges=[(bld_va, 0x20), (bst0_va, 3 * 0x28)],
        stubs=as_stubs,
        label="02661530_thunk",
    )


# ============================================================================
# Group E: ModelComponent::calcPhase2 Callees (2 PCs)
# ============================================================================

def test_group_e(h: Harness, rng: random.Random):
    print("Testing Group E (2 PCs: 0x02f24270, 0x02660ff0)...")

    VFN_W50    = STUB_BASE + 0x300
    VFN_SSTERM = STUB_BASE + 0x310

    def st_w50(ctx: StubCtx, addr: int):
        obj = ctx.get_x(0)
        pair = ctx.rd(ctx.get_x(1), 16)
        arg2 = ctx.get_x(2)
        ctx.log.append((addr, obj, pair, arg2))
        ctx.set_s(0, 0.725)

    def st_ssterm(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0)))

    def st_27c00(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_s_bits(0)))

    def st_990820(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(1), ctx.get_x(2)))

    # 47. 0x02f24270: ASLayer::calcWeight(layer) -> float s0
    lay_va = HEAP_BASE + 0x100
    sub_va = HEAP_BASE + 0x200
    obj_va = HEAP_BASE + 0x400
    obj_vt = HEAP_BASE + 0x480
    for i, (idx, match_slot, null_obj) in enumerate([
        (-1, True, False),   # idx < 0 -> 0.0f
        (1, False, False),   # p_slot != obj90 -> 0.0f
        (1, True, True),     # obj90 == 0 -> 0.0f
        (2, True, False),    # valid -> calls vfn50 -> returns 0.725f
        (5, True, False),    # idx >= 4 -> clamps slot_i & arg2_off to 0
    ]):
        o_ptr = 0 if null_obj else obj_va
        slot_i = idx if (0 <= idx < 4) else 0
        mem = {
            lay_va + 0x18: u64(0x11223344),
            lay_va + 0x70: u64(sub_va),
            sub_va + 0x5A: i16(idx),
            sub_va + 0x90: u64(o_ptr),
            sub_va + slot_i * 8: u64(o_ptr if match_slot else (obj_va + 0x20)),
            sub_va + 0x28 + slot_i * 8: u64(0xAABBCCDD),
            obj_va: u64(obj_vt),
            obj_vt + 0x50: u64(VFN_W50),
        }
        h.run_both(
            0x02F24270,
            x_in={0: lay_va},
            mem_init=mem,
            stubs={VFN_W50: st_w50},
            check_s0=True,
            label=f"02f24270_{i}",
        )

    # 48. 0x02660ff0: ASModel::calc(model, arg)
    base    = HEAP_BASE + 0x1000
    self_va = base + 0x000
    arg_va  = base + 0x100
    ctrl_va = base + 0x200
    larr_va = base + 0x280
    lay0_va = base + 0x300
    lay1_va = base + 0x400
    sub0_va = base + 0x500
    sub1_va = base + 0x600
    obj_va  = base + 0x700
    obj_vt  = base + 0x780
    sarr_va = base + 0x800  # 2 * 0xe8
    buf_va  = base + 0xB00
    ss_vt_c = base + 0xC00  # custom SafeString vtable -> VFN_SSTERM
    ss_vt_b = base + 0xC40  # BufferedSafeString vtable -> 0x02990780
    ss_vt_n = base + 0xC80  # Noop SafeString vtable -> 0x010019c0
    res_p   = base + 0xD00
    res_va  = base + 0xD80
    rarr_va = base + 0xE80  # 2 * 0xb8
    tarr_va = base + 0x1100 # 2 * 0x28
    p1_slot = base + 0x1180
    p1_obj  = base + 0x11A0
    clip_nm = base + 0x11C0

    def make_60ff0_mem(en_a6: int = 1, step_98: int = 1, same_cstr: bool = False):
        mem = {}
        mem[self_va + 0x70] = u64(ctrl_va)
        mem[self_va + 0x78] = u32(2)
        mem[self_va + 0x80] = u64(sarr_va)
        mem[self_va + 0x98] = u64(res_p)
        mem[self_va + 0xA6] = u8(en_a6)
        mem[self_va + 0xA8] = u32(10)
        mem[arg_va + 0x98]  = u8(step_98)

        mem[ctrl_va + 0x18] = u32(2)
        mem[ctrl_va + 0x20] = u64(larr_va)
        mem[larr_va + 0x00] = u64(lay0_va)
        mem[larr_va + 0x10] = u64(lay1_va)

        # Layer 0: valid weight + bone_i = 0 (valid clip name!)
        mem[lay0_va + 0x18] = u64(0x1111)
        mem[lay0_va + 0x70] = u64(sub0_va)
        mem[lay0_va + 0xB0] = i16(0)
        mem[sub0_va + 0x5A] = i16(0)
        mem[sub0_va + 0x00] = u64(obj_va)
        mem[sub0_va + 0x90] = u64(obj_va)
        mem[sub0_va + 0x28] = u64(0x5555)
        mem[obj_va]         = u64(obj_vt)
        mem[obj_vt + 0x50]  = u64(VFN_W50)

        # Layer 1: idx=-1 (weight=0) + bone_i = 1 (invalid key -> fallback empty SafeString!)
        mem[lay1_va + 0x70] = u64(sub1_va)
        mem[lay1_va + 0xB0] = i16(1)
        mem[sub1_va + 0x5A] = i16(-1)

        # SafeString vtables
        mem[ss_vt_c + 0x18] = u64(VFN_SSTERM)
        mem[ss_vt_b + 0x18] = u64(0x02990780)
        mem[ss_vt_n + 0x18] = u64(0x010019C0)

        # Slot 0: dst != src (string copy + truncation), c4 != a8, c8 >= 0x2932e1 clamp!
        s0 = sarr_va
        dst0 = buf_va + 0x00
        src0 = dst0 if same_cstr else (buf_va + 0x40)
        mem[s0 + 0x08] = u64(dst0)
        mem[s0 + 0x10] = u32(8)  # small cap -> truncates to 7 chars + NUL!
        mem[s0 + 0x60] = u64(ss_vt_b)
        mem[s0 + 0x68] = u64(src0)
        mem[s0 + 0x70] = u32(16)
        mem[s0 + 0xB8] = u32(0x777)
        mem[s0 + 0xC4] = u32(9)
        mem[s0 + 0xC8] = u32(0x002932E0)  # +1 -> 0x2932e1 -> clamped to 0x278d00!
        mem[s0 + 0xD8] = u64(0x039D5000)
        mem[src0]      = b"HelloWorld12345\x00"

        # Slot 1: empty string (so slot+0xd0 falls back to 0x039d4e28), custom ss_vt_c
        s1 = sarr_va + 0xE8
        dst1 = buf_va + 0x80
        src1 = buf_va + 0xC0
        mem[s1 + 0x08] = u64(dst1)
        mem[s1 + 0x10] = u32(16)
        mem[s1 + 0x60] = u64(ss_vt_c)
        mem[s1 + 0x68] = u64(src1)
        mem[s1 + 0x70] = u32(16)
        mem[s1 + 0xB8] = u32(0x888)
        mem[s1 + 0xC4] = u32(10)  # == a8 -> c8 unchanged
        mem[s1 + 0xC8] = u32(42)
        mem[src1]      = b"\x00"

        # Resource clip name table
        mem[res_p + 0x50]  = u64(res_va)
        mem[res_va + 0x38] = u32(2)
        mem[res_va + 0x40] = u64(rarr_va)
        mem[res_va + 0x80] = u32(2)
        mem[res_va + 0x88] = u64(tarr_va)
        # rent[0]: key = (1 << 16) | 3 (valid -> tidx=1)
        mem[rarr_va + 0x00] = u32((1 << 16) | 3)
        # rent[1]: key = 0x0001ffff (low16 == 0xffff -> invalid -> fallback!)
        mem[rarr_va + 0xB8] = u32(0x0001FFFF)
        mem[tarr_va + 0x28] = u64(p1_slot)
        mem[p1_slot]        = u64(p1_obj)
        mem[p1_obj + 0x08]  = u64(clip_nm)
        return mem

    stubs_60ff0 = {
        VFN_W50:    st_w50,
        VFN_SSTERM: st_ssterm,
        0x02F27C00: st_27c00,
        0x02990820: st_990820,
    }
    for i, (en, stp, same) in enumerate([(0, 1, False), (1, 1, False), (1, 0, True)]):
        h.run_both(
            0x02660FF0,
            x_in={0: self_va, 1: arg_va},
            mem_init=make_60ff0_mem(en, stp, same),
            check_ranges=[(self_va + 0xA8, 4), (sarr_va, 2 * 0xE8), (buf_va, 0x100)],
            stubs=stubs_60ff0,
            label=f"02660ff0_{i}",
        )
    # Extra 0x02660ff0 edge cases: key=0xffff0001 (high16==0xffff), bone_i=-1, p1==0,
    # noop SafeString vtable (0x010019c0), and strlen mod 3 == 0/1/2 exact lengths!
    for ec, (key0, b1, null_p1, s_txt) in enumerate([
        (0xFFFF0001, 0, False, b"A\x00"),
        ((1 << 16) | 3, -1, False, b"AB\x00"),
        ((1 << 16) | 3, 0, True, b"ABC\x00"),
        ((1 << 16) | 3, 0, False, b"1234567\x00"),
    ]):
        m_ec = make_60ff0_mem(1, 0, False)
        m_ec[rarr_va + 0x00] = u32(key0)
        m_ec[lay1_va + 0xB0] = i16(b1)
        if null_p1:
            m_ec[p1_slot] = u64(0)
        m_ec[sarr_va + 0x60] = u64(ss_vt_n)
        m_ec[buf_va + 0x40]  = s_txt
        h.run_both(
            0x02660FF0,
            x_in={0: self_va, 1: arg_va},
            mem_init=m_ec,
            check_ranges=[(self_va + 0xA8, 4), (sarr_va, 2 * 0xE8), (buf_va, 0x100)],
            stubs=stubs_60ff0,
            label=f"02660ff0_edge_{ec}",
        )


def test_cross_tu_wiring(nso_path: Path, tmp_dir: Path, rng: random.Random):
    """Link t16_misc.c + t18_phive.c + t38_phive_as.c WITHOUT GAME_HOT_HLE_STANDALONE
    and verify strong T38 definitions override weak fallbacks with 0-ULP Unicorn parity."""
    print("Testing Cross-TU Linked Direct-Call Wiring (t16->t38, t18->t38, register())...")
    (tmp_dir / "rt.h").write_text(r"""
#pragma once
#include <stdint.h>
#include "cpu.h"
typedef void (*HostFn)(Cpu *c);
#define ACNH_HOT
void guest_call(Cpu *c, uint64_t addr);
void hle_override(uint64_t addr, HostFn fn, const char *name);
void wiiu_log(const char *fmt, ...);
""")
    link_harness = r"""
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include "cpu.h"
#include "rt.h"
#include "game_hot_hle.h"

extern void game_hot_hle_t38_phive_as_register(void);
extern void hle_game_01043e50(Cpu *c);
extern void hle_game_02f49c30(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;
void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }
void guest_call(Cpu *c, uint64_t addr) { if (g_cb) g_cb(c, addr); }
void rt_dispatch(Cpu *c) { if (g_cb) g_cb(c, c->pc); }
void wiiu_log(const char *fmt, ...) { (void)fmt; }

static uint32_t g_reg_pcs[128];
static uint32_t g_reg_cnt = 0;
void hle_override(uint64_t addr, HostFn fn, const char *name) {
    (void)fn; (void)name;
    if (g_reg_cnt < 128u) g_reg_pcs[g_reg_cnt++] = (uint32_t)addr;
}
uint32_t test_do_register(void) {
    g_reg_cnt = 0;
    game_hot_hle_t38_phive_as_register();
    return g_reg_cnt;
}
uint32_t test_reg_pc(uint32_t i) { return (i < g_reg_cnt) ? g_reg_pcs[i] : 0u; }

/* Shims for strong Tier-1 / SDK HLEs referenced by t16/t18/t38 */
void hle_0290ad70(Cpu *c)      { guest_call(c, 0x0290ad70ull); }
void hle_game_02f577f0(Cpu *c) { guest_call(c, 0x02f577f0ull); }
void hle_game_02f57ed0(Cpu *c) { guest_call(c, 0x02f57ed0ull); }
void hle_game_02f57fe0(Cpu *c) { guest_call(c, 0x02f57fe0ull); }

int test_invoke_linked(uint32_t pc, Cpu *c) {
    g_guest_base = c->mem;
    if (pc == 0x01043e50u) { hle_game_01043e50(c); return 1; }
    if (pc == 0x02f49c30u) { hle_game_02f49c30(c); return 1; }
    return 0;
}
"""
    hc = tmp_dir / "link_harness.c"
    hc.write_text(link_harness)
    so = tmp_dir / "libt38_linked.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{tmp_dir}",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t16_misc.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t18_phive.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t38_phive_as.c"),
        str(hc),
        "-lm",
        "-o", str(so),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("LINKED COMPILE FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)

    lib = ctypes.CDLL(str(so))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    lib.test_do_register.restype = ctypes.c_uint32
    lib.test_reg_pc.argtypes = [ctypes.c_uint32]
    lib.test_reg_pc.restype = ctypes.c_uint32
    lib.test_invoke_linked.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke_linked.restype = ctypes.c_int

    reg_n = lib.test_do_register()
    reg_pcs = [lib.test_reg_pc(i) for i in range(reg_n)]
    assert reg_n == 48 and len(set(reg_pcs)) == 48, f"Expected 48 registered PCs, got {reg_n}"

    # Attach linked invoke to Harness
    lib.test_invoke = lib.test_invoke_linked
    lh = Harness(nso_path, lib)

    # 1. t18 (0x02f49c30) -> direct call -> t38 (hle_game_02f4a1a0)!
    # Notice 0x02f4a1a0 is NOT in stubs: Unicorn runs real 0x02f49c30 -> 0x02f4a1a0,
    # and linked C runs t18 -> strong t38 hle_game_02f4a1a0 directly!
    base = HEAP_BASE + 0x5000
    self_va  = base + 0x000
    res_va   = base + 0x100
    curves   = base + 0x400
    descs    = base + 0x600
    bmap_va  = base + 0x900
    cache_va = base + 0xA00
    flags_va = base + 0xB00
    mxf_va   = base + 0xC00
    mxfs = {2: mxf_va}
    mem = {
        mxf_va: phive_xf((0, 0, 0, 1), (1.75, -0.5, 2.25)),
        self_va + 0x08: u64(base + 0x80),
        self_va + 0x10: u64(res_va),
        self_va + 0x20: u32(4),
        self_va + 0x28: u64(bmap_va),
        self_va + 0x40: u32(2),
        self_va + 0x48: u64(cache_va),
        self_va + 0x50: u32(2),
        self_va + 0x58: u64(flags_va),
        res_va + 0x178: u32(1),
        res_va + 0x180: u64(curves),
        res_va + 0x268: u32(1),
        res_va + 0x270: u64(descs),
        # curve[0]: drv_idx=0, ch_type=3 (pos.x -> calls 0x02f4a1a0 on cache miss!),
        #           2 Hermite keyframes (stride 0x28: t=+0x18, v=+0x1c, s=+0x20)
        curves + 0x48: u32(0),
        curves + 0x68: u32(3),
        curves + 0x88: u32(2),
        curves + 0x90: u32(2),
        curves + 0x98: u64(base + 0xD00),
        base + 0xD00 + 0x18: struct.pack("<3f", 0.0, 10.0, 1.0),
        base + 0xD28 + 0x18: struct.pack("<3f", 2.0, 30.0, 2.0),
        descs + 0x48: u32(0),
        descs + 0x68: vec3(0.25, 0.0, 0.0),
        descs + 0x108: i32(-1),
        bmap_va: i16(0) + i16(2),
        flags_va: u8(0),  # cache miss!
    }
    lh.run_both(
        0x02F49C30,
        x_in={0: self_va, 1: 0},
        mem_init=mem,
        check_ranges=[(cache_va, 0x1C), (flags_va, 4)],
        stubs=make_phive_ext_stubs(mxfs, {}),
        check_s0=True,
        label="cross_tu_t18_02f49c30_to_t38_02f4a1a0",
    )

    # 2. t16 (0x01043e50) -> direct call -> t38 (hle_game_02668d20 + hle_game_02660ff0)!
    # Neither 0x02668d20 nor 0x02660ff0 is in stubs: both Unicorn and linked C execute them end-to-end!
    b2      = HEAP_BASE + 0x10000
    mc_va   = b2 + 0x000
    mod_va  = b2 + 0x1000
    cb_va   = mod_va + 0x0B8
    mgr_va  = b2 + 0x2000
    marr_va = b2 + 0x2060
    mslot0  = b2 + 0x2080
    sm0_va  = b2 + 0x20A0
    sm_vt   = b2 + 0x2100
    earr_va = b2 + 0x2180
    b0_va   = b2 + 0x2200
    ctrl_va = b2 + 0x2400
    VFN_SM_SET = STUB_BASE + 0x230
    def st_sm_set(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.rd(ctx.get_x(1), 48), ctx.rd(ctx.get_x(2), 12), ctx.get_x(3)))
    def st_27c00(ctx: StubCtx, addr: int):
        ctx.log.append((addr, ctx.get_x(0), ctx.get_s_bits(0)))

    mem2 = {
        # ModelComponent (mc_va) + Actor (b2+0xA00)
        mc_va + 0x48:  u64(b2 + 0xA00),
        b2 + 0xA00 + 0x15C: u32(0x100),  # id > 0x9d -> empty SafeString
        mc_va + 0x890: u64(mod_va),
        mc_va + 0x898: u8(0),
        mc_va + 0x936: u8(0),
        # ASModel (mod_va): active (a6=1, ac=0), dirty restore flag (2b8=1 -> calls 0x02668d20!)
        mod_va + 0x70:  u64(ctrl_va),
        mod_va + 0xA6:  u8(1),
        mod_va + 0xA8:  u32(7),
        mod_va + 0xAC:  u8(0),
        mod_va + 0x2B8: u8(1),
        # Embedded ModelCalcCallback at mod_va + 0xb8
        cb_va + 0x08:  u32(1),
        cb_va + 0x10:  u64(earr_va),
        cb_va + 0x160: u64(mgr_va),
        cb_va + 0x170: u8(1),
        mgr_va + 0x30: u32(1),
        mgr_va + 0x38: u64(marr_va),
        marr_va:       u64(mslot0),
        mslot0:        u64(sm0_va),
        sm0_va:        u64(sm_vt),
        sm_vt + 0x48:  u64(VFN_SM_SET),
        earr_va + 0x00: u32(1),
        earr_va + 0x08: u64(b0_va),
        b0_va + 0x20:   quat_to_mat34((0, 0, 0, 1), (1.0, 2.0, 3.0)),
        b0_va + 0x50:   vec3(1.0, 1.0, 1.0),
        # ASController with 0 layers (still invokes 0x02f27c00 & increments [mod+0xa8]!)
        ctrl_va + 0x18: u32(0),
    }
    lh.run_both(
        0x01043E50,
        x_in={0: mc_va},
        mem_init=mem2,
        check_ranges=[(mc_va + 0x898, 4), (mod_va + 0xA8, 4), (mod_va + 0x2B8, 4)],
        stubs={VFN_SM_SET: st_sm_set, 0x02F27C00: st_27c00},
        label="cross_tu_t16_01043e50_to_t38_02668d20_02660ff0",
    )
    print(f"  [PASS] Cross-TU linked tests: {lh.passed}/{lh.passed} bit-exact (0-ULP), 48/48 registered!")


def main():
    nso_path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert nso_path.exists(), f"main NSO not found at {nso_path}"

    with tempfile.TemporaryDirectory(prefix="t38_phive_as_test_") as td:
        lib = compile_host_lib(Path(td))
        n = lib.test_t38_count()
        table_pcs = {lib.test_t38_pc(i) for i in range(n)}
        assert len(table_pcs) == n and n == 48, f"Expected 48 unique PCs, got {len(table_pcs)}/{n}"
        print(f"Compiled runtime/hle/game_hot_hle_t38_phive_as.c ({n} registered PCs)")

        h = Harness(nso_path, lib)
        rng = random.Random(20261206)

        test_group_a(h, rng)
        test_group_b(h, rng)
        test_group_c(h, rng)
        test_group_d(h, rng)
        test_group_e(h, rng)

        missing = sorted(table_pcs - h.tested_pcs)
        assert not missing, f"Untested PCs ({len(missing)}): {[hex(p) for p in missing]}"
        assert h.tested_pcs == table_pcs, "Tested PC set mismatch!"

        test_cross_tu_wiring(nso_path, Path(td), rng)

        print(f"ALL {h.passed} DIFFERENTIAL TESTS + CROSS-TU LINKING PASSED (48/48 PCs, 100% 0-ULP BIT-EXACT)!")


if __name__ == "__main__":
    main()
