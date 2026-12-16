#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t18_phive.c:
    1. 0x02f449b0: Phive Skeleton Chain/IK/Spring Solver (1,813 insns)
    2. 0x02f49150: Phive Skeleton Bone Constraint #2 (646 insns + 0x02f49c30 x12)
    3. 0x01c8e620: Actor 2D/3D Sight/Range Sensor (85 insns)

Unicorn runs the REAL unstubbed ARM64 code from ACNH v1.0.0 `main` NSO for all
three functions and all their inlined callees (0x02f46990, 0x02f469c0, 0x02f46b30,
0x02f46d20, 0x02f46ec0, 0x02f470e0, 0x02f47170, 0x02a10870, 0x02a3bbb0, 0x0298b440,
0x02f577f0, 0x02f57ac0, 0x02f57b20, 0x02f57d60, 0x02f57ed0, 0x02f57fe0, 0x02f56a10,
0x02a01070, 0x02f49c30, 0x02f4bed0, 0x02f59530, 0x02f539c0, 0x017d6d40, 0x0101c780,
0x0101c520, 0x0298b400, 0x0101c640), with only libm PLTs (sqrtf/sinf/acosf/tanf)
and external/virtual callbacks hooked identically on both sides!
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
    UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
    UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
    UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
    UC_ARM64_REG_SP, UC_ARM64_REG_CPACR_EL1,
    UC_ARM64_REG_Q0, UC_ARM64_REG_Q1,
    UC_ARM64_REG_Q8, UC_ARM64_REG_Q9, UC_ARM64_REG_Q10, UC_ARM64_REG_Q11,
    UC_ARM64_REG_Q12, UC_ARM64_REG_Q13, UC_ARM64_REG_Q14, UC_ARM64_REG_Q15,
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
HEAP_SIZE  = 0x00100000
ARENA_SIZE = 0x06600000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

ADDR_PHIVE_CHAIN      = 0x02f449b0
ADDR_PHIVE_CONSTR2    = 0x02f49150
ADDR_PHIVE_EVAL_DRV   = 0x02f49c30
ADDR_ACTOR_SIGHT      = 0x01c8e620

ADDR_DEBUG_DRAW       = 0x02f46610
ADDR_CACHE_MISS_0     = 0x02f49e80
ADDR_CACHE_MISS_1     = 0x02f4a1a0

ADDR_SQRTF_PLT        = 0x0320e570
ADDR_SINF_PLT         = 0x0320e580
ADDR_ACOSF_PLT        = 0x0320e8a0
ADDR_TANF_PLT         = 0x0320ec50

GOT_SQRTF             = 0x042ce880
GOT_SINF              = 0x042ce888
GOT_ACOSF             = 0x042cea18
GOT_TANF              = 0x042cebf0

STUB_SQRTF            = STUB_BASE + 0x000
STUB_SINF             = STUB_BASE + 0x010
STUB_ACOSF            = STUB_BASE + 0x020
STUB_TANF             = STUB_BASE + 0x030
STUB_VFN1             = STUB_BASE + 0x040
STUB_VFN2             = STUB_BASE + 0x050

# Load host libm for bit-exact float32 trig/sqrt matching host-compiled C
_libm_name = ctypes.util.find_library("m") or "libSystem.B.dylib"
LIBM = ctypes.CDLL(_libm_name)
for _fn in ("sqrtf", "sinf", "acosf", "tanf"):
    _f = getattr(LIBM, _fn)
    _f.argtypes = [ctypes.c_float]
    _f.restype = ctypes.c_float


def f32_to_u32(v: float) -> int:
    return struct.unpack("<I", struct.pack("<f", v))[0]


def u32_to_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


def ulp_diff_u32(a: int, b: int) -> int:
    if a == b:
        return 0
    # Treat -0.0 and +0.0 as 0 ULP if needed, but let's report exact integer distance
    def to_ordered(u: int) -> int:
        if u & 0x80000000:
            return 0x80000000 - (u & 0x7FFFFFFF)
        return 0x80000000 + u
    return abs(to_ordered(a) - to_ordered(b))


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
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"

void hle_game_02f449b0(Cpu *c);
void hle_game_02f49150(Cpu *c);
void hle_game_02f49c30(Cpu *c);
void hle_game_01c8e620(Cpu *c);
#include "game_hot_hle.h"
const GameHotHleEntry *game_hot_hle_t18_phive_entries(uint32_t *out_count);
uint32_t test_t18_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_t18_phive_entries(&n);
    return n;
}
uint32_t test_t18_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t18_phive_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) {
    g_cb = cb;
}

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) {
        g_cb(c, addr);
    }
}
"""


def build_c_lib():
    tmp = tempfile.TemporaryDirectory(prefix="t18_phive_test_")
    harness_c = Path(tmp.name) / "harness.c"
    harness_c.write_text(HARNESS_C)
    so_path = Path(tmp.name) / "libt18phive.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-Wall", "-Wextra",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(harness_c),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t18_phive.c"),
        "-lm",
        "-o", str(so_path),
    ]
    subprocess.run(cmd, check=True)
    lib = ctypes.CDLL(str(so_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    for fn_name in ("hle_game_02f449b0", "hle_game_02f49150", "hle_game_02f49c30", "hle_game_01c8e620"):
        fn = getattr(lib, fn_name)
        fn.argtypes = [ctypes.POINTER(Cpu)]
        fn.restype = None
    lib.test_t18_count.argtypes = []
    lib.test_t18_count.restype = ctypes.c_uint32
    lib.test_t18_pc.argtypes = [ctypes.c_uint32]
    lib.test_t18_pc.restype = ctypes.c_uint32
    return tmp, lib


class DiffHarness:
    def __init__(self, nso_path: Path, lib):
        self.lib = lib
        self.nso = Nso(str(nso_path))
        img = bytearray(self.nso.image)
        for off, rtype, sym, addend in self.nso.relocs:
            if rtype == R_AARCH64_RELATIVE and off + 8 <= len(img):
                struct.pack_into("<Q", img, off, MAIN_BASE + addend)

        # Patch PLT GOT entries to our stub PCs
        for got_va, stub_va in [
            (GOT_SQRTF, STUB_SQRTF),
            (GOT_SINF,  STUB_SINF),
            (GOT_ACOSF, STUB_ACOSF),
            (GOT_TANF,  STUB_TANF),
        ]:
            struct.pack_into("<Q", img, got_va - MAIN_BASE, stub_va)

        self.base_img = bytes(img)
        self.img_len = len(self.base_img)

        self.arena = (ctypes.c_uint8 * ARENA_SIZE)()
        ctypes.memmove(ctypes.addressof(self.arena) + MAIN_BASE, self.base_img, self.img_len)

        self.mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        # Enable FP/SIMD in CPACR_EL1
        self.mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)

        # Map RET_LR + STUB_BASE page
        self.mu.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
        self.mu.mem_write(RET_LR, ARM64_RET_INSN)
        for stub_va in (STUB_SQRTF, STUB_SINF, STUB_ACOSF, STUB_TANF, STUB_VFN1, STUB_VFN2):
            self.mu.mem_write(stub_va, ARM64_RET_INSN)

        # Map NSO image (rounded up to 4K)
        map_len = (self.img_len + 0xFFF) & ~0xFFF
        self.mu.mem_map(MAIN_BASE, map_len, UC_PROT_ALL)
        self.mu.mem_write(MAIN_BASE, self.base_img)

        # Map stack and heap
        self.mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.mu.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        self.uc_handlers = {}
        self.c_handlers = {}
        self.uc_call_log = []
        self.c_call_log = []

        self._install_math_handlers()
        self.mu.hook_add(UC_HOOK_CODE, self._uc_code_hook, begin=STUB_BASE, end=STUB_BASE + 0x100)
        self.mu.hook_add(UC_HOOK_CODE, self._uc_ext_hook, begin=ADDR_DEBUG_DRAW, end=ADDR_DEBUG_DRAW + 4)
        self.mu.hook_add(UC_HOOK_CODE, self._uc_ext_hook, begin=ADDR_CACHE_MISS_0, end=ADDR_CACHE_MISS_0 + 4)
        self.mu.hook_add(UC_HOOK_CODE, self._uc_ext_hook, begin=ADDR_CACHE_MISS_1, end=ADDR_CACHE_MISS_1 + 4)

        self._c_cb_ref = GUEST_CALL_CB(self._c_guest_call)
        self.lib.test_set_guest_callback(self._c_cb_ref)

    def _install_math_handlers(self):
        def make_uc_math(fn):
            def h(mu):
                q0 = mu.reg_read(UC_ARM64_REG_Q0)
                v = u32_to_f32(q0 & 0xFFFFFFFF)
                r = fn(v)
                mu.reg_write(UC_ARM64_REG_Q0, f32_to_u32(r))
            return h

        def make_c_math(fn):
            def h(cpu):
                u = struct.unpack_from("<I", bytes(cpu.v[0].b), 0)[0]
                r = fn(u32_to_f32(u))
                bs = struct.pack("<I", f32_to_u32(r)) + b"\x00" * 12
                for i in range(16):
                    cpu.v[0].b[i] = bs[i]
            return h

        for stub_va, plt_va, fn in [
            (STUB_SQRTF, ADDR_SQRTF_PLT, LIBM.sqrtf),
            (STUB_SINF,  ADDR_SINF_PLT,  LIBM.sinf),
            (STUB_ACOSF, ADDR_ACOSF_PLT, LIBM.acosf),
            (STUB_TANF,  ADDR_TANF_PLT,  LIBM.tanf),
        ]:
            self.uc_handlers[stub_va] = make_uc_math(fn)
            self.c_handlers[plt_va] = make_c_math(fn)

    def _uc_code_hook(self, mu, address, size, user_data):
        h = self.uc_handlers.get(address)
        if h is not None:
            h(mu)

    def _uc_ext_hook(self, mu, address, size, user_data):
        h = self.uc_handlers.get(address)
        if h is not None:
            h(mu)
            # Return immediately to LR
            mu.reg_write(UC_ARM64_REG_X0, mu.reg_read(UC_ARM64_REG_X0))
            lr = mu.reg_read(UC_ARM64_REG_X30)
            from unicorn.arm64_const import UC_ARM64_REG_PC
            mu.reg_write(UC_ARM64_REG_PC, lr)

    def _c_guest_call(self, cpu_ptr, addr):
        cpu = cpu_ptr.contents
        h = self.c_handlers.get(addr)
        if h is not None:
            h(cpu)
            return
        raise RuntimeError(f"Unexpected C guest_call to 0x{addr:08x}")

    def run_and_compare(self, guest_pc: int, c_fn_name: str, heap_init: bytes,
                        x_args: dict, q0_f32: float = 0.0,
                        check_ret_x0: bool = False,
                        check_ret_s0: bool = False,
                        extra_uc_handlers=None, extra_c_handlers=None,
                        max_ulp: int = 0, label: str = ""):
        assert len(heap_init) <= HEAP_SIZE
        heap_padded = heap_init + b"\x00" * (HEAP_SIZE - len(heap_init))
        sp_init = STACK_BASE + STACK_SIZE - 0x400

        # Reset handlers
        saved_uc = dict(self.uc_handlers)
        saved_c = dict(self.c_handlers)
        self.uc_call_log.clear()
        self.c_call_log.clear()
        if extra_uc_handlers:
            self.uc_handlers.update(extra_uc_handlers)
        if extra_c_handlers:
            self.c_handlers.update(extra_c_handlers)

        try:
            # --- 1. Run Unicorn ---
            self.mu.mem_write(HEAP_BASE, heap_padded)
            self.mu.mem_write(STACK_BASE, b"\x00" * STACK_SIZE)
            self.mu.reg_write(UC_ARM64_REG_SP, sp_init)
            self.mu.reg_write(UC_ARM64_REG_X30, RET_LR)

            callee_regs = [
                UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
                UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
                UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29,
            ]
            for i, r in enumerate(callee_regs):
                self.mu.reg_write(r, 0x11110000 + i)
            callee_q = [
                UC_ARM64_REG_Q8, UC_ARM64_REG_Q9, UC_ARM64_REG_Q10, UC_ARM64_REG_Q11,
                UC_ARM64_REG_Q12, UC_ARM64_REG_Q13, UC_ARM64_REG_Q14, UC_ARM64_REG_Q15,
            ]
            for i, qr in enumerate(callee_q):
                self.mu.reg_write(qr, 0x22220000 + i)

            for r, val in [
                (UC_ARM64_REG_X0, x_args.get(0, 0)),
                (UC_ARM64_REG_X1, x_args.get(1, 0)),
                (UC_ARM64_REG_X2, x_args.get(2, 0)),
                (UC_ARM64_REG_X3, x_args.get(3, 0)),
            ]:
                self.mu.reg_write(r, val)
            self.mu.reg_write(UC_ARM64_REG_Q0, f32_to_u32(q0_f32))

            self.mu.emu_start(guest_pc, RET_LR)
            uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
            uc_s0 = self.mu.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF
            uc_heap = bytes(self.mu.mem_read(HEAP_BASE, len(heap_init)))

            # --- 2. Run C HLE ---
            ctypes.memmove(ctypes.addressof(self.arena) + HEAP_BASE, heap_padded, HEAP_SIZE)
            ctypes.memset(ctypes.addressof(self.arena) + STACK_BASE, 0, STACK_SIZE)
            cpu = Cpu()
            cpu.mem = ctypes.addressof(self.arena)
            cpu.sp = sp_init
            cpu.x[30] = RET_LR
            for i in range(19, 30):
                cpu.x[i] = 0x11110000 + (i - 19)
            for i in range(8, 16):
                bs = struct.pack("<QQ", 0x22220000 + (i - 8), 0)
                for j in range(16):
                    cpu.v[i].b[j] = bs[j]
            for k, val in x_args.items():
                cpu.x[k] = val
            bs0 = struct.pack("<I", f32_to_u32(q0_f32)) + b"\x00" * 12
            for j in range(16):
                cpu.v[0].b[j] = bs0[j]

            getattr(self.lib, c_fn_name)(ctypes.byref(cpu))
            c_x0 = cpu.x[0]
            c_s0 = struct.unpack_from("<I", bytes(cpu.v[0].b), 0)[0]
            c_heap = ctypes.string_at(ctypes.addressof(self.arena) + HEAP_BASE, len(heap_init))

            # --- 3. Verify callee-saved registers & SP/LR ---
            assert cpu.sp == sp_init, f"[{label}] SP mismatch: 0x{cpu.sp:x} != 0x{sp_init:x}"
            assert cpu.x[30] == RET_LR, f"[{label}] LR mismatch: 0x{cpu.x[30]:x} != 0x{RET_LR:x}"
            for i in range(19, 30):
                exp = 0x11110000 + (i - 19)
                assert cpu.x[i] == exp, f"[{label}] X{i} clobbered: 0x{cpu.x[i]:x} != 0x{exp:x}"
            for i in range(8, 16):
                got_lo = struct.unpack_from("<Q", bytes(cpu.v[i].b), 0)[0]
                exp_lo = 0x22220000 + (i - 8)
                assert got_lo == exp_lo, f"[{label}] D{i} clobbered: 0x{got_lo:x} != 0x{exp_lo:x}"

            # --- 4. Compare return value & call log ---
            if check_ret_x0:
                assert (uc_x0 & 0xFFFFFFFF) == (c_x0 & 0xFFFFFFFF), (
                    f"[{label}] X0 mismatch: UC=0x{uc_x0:x} vs C=0x{c_x0:x}"
                )
            if check_ret_s0:
                assert ulp_diff_u32(uc_s0, c_s0) <= max_ulp, (
                    f"[{label}] S0 mismatch: UC=0x{uc_s0:08x} ({u32_to_f32(uc_s0)!r}) "
                    f"vs C=0x{c_s0:08x} ({u32_to_f32(c_s0)!r})"
                )
            assert self.uc_call_log == self.c_call_log, (
                f"[{label}] Call log mismatch:\n  UC={self.uc_call_log}\n  C ={self.c_call_log}"
            )

            # --- 5. Compare Heap RAM (byte-exact, or ULP-checked for float32 words) ---
            if uc_heap != c_heap:
                diffs = []
                n_words = len(heap_init) // 4
                for wi in range(n_words):
                    off = wi * 4
                    u_uc = struct.unpack_from("<I", uc_heap, off)[0]
                    u_c  = struct.unpack_from("<I", c_heap,  off)[0]
                    if u_uc != u_c:
                        ulp = ulp_diff_u32(u_uc, u_c)
                        if ulp > max_ulp:
                            diffs.append(
                                f"  +0x{off:05x} (VA 0x{HEAP_BASE+off:08x}): "
                                f"UC=0x{u_uc:08x} ({u32_to_f32(u_uc)!r}) vs "
                                f"C=0x{u_c:08x} ({u32_to_f32(u_c)!r}) [ULP={ulp}]"
                            )
                if diffs:
                    raise AssertionError(
                        f"[{label}] Heap RAM mismatch ({len(diffs)} words > {max_ulp} ULP):\n"
                        + "\n".join(diffs[:20])
                    )
        finally:
            self.uc_handlers = saved_uc
            self.c_handlers = saved_c


# ============================================================================
# Helpers for building randomized valid quaternions, 3x4 matrices, skeletons
# ============================================================================

def rand_unit_quat(rng: random.Random):
    while True:
        q = [rng.uniform(-1.0, 1.0) for _ in range(4)]
        n = math.sqrt(sum(v * v for v in q))
        if n > 0.1:
            return tuple(v / n for v in q)


def quat_to_mat34(q, pos):
    qx, qy, qz, qw = q
    xx, yy, zz = qx * qx, qy * qy, qz * qz
    xy, xz, yz = qx * qy, qx * qz, qy * qz
    wx, wy, wz = qw * qx, qw * qy, qw * qz
    return [
        1 - 2 * (yy + zz), 2 * (xy - wz),     2 * (xz + wy),     pos[0],
        2 * (xy + wz),     1 - 2 * (xx + zz), 2 * (yz - wx),     pos[1],
        2 * (xz - wy),     2 * (yz + wx),     1 - 2 * (xx + yy), pos[2],
    ]


class HeapBuilder:
    def __init__(self, base=HEAP_BASE):
        self.base = base
        self.buf = bytearray()

    def alloc(self, size: int, align: int = 16) -> int:
        rem = len(self.buf) % align
        if rem:
            self.buf.extend(b"\x00" * (align - rem))
        va = self.base + len(self.buf)
        self.buf.extend(b"\x00" * size)
        return va

    def st8(self, va: int, v: int):
        self.buf[va - self.base] = v & 0xFF

    def st16(self, va: int, v: int):
        struct.pack_into("<H", self.buf, va - self.base, v & 0xFFFF)

    def st16s(self, va: int, v: int):
        struct.pack_into("<h", self.buf, va - self.base, v)

    def st32(self, va: int, v: int):
        struct.pack_into("<I", self.buf, va - self.base, v & 0xFFFFFFFF)

    def st32s(self, va: int, v: int):
        struct.pack_into("<i", self.buf, va - self.base, v)

    def st64(self, va: int, v: int):
        struct.pack_into("<Q", self.buf, va - self.base, v & 0xFFFFFFFFFFFFFFFF)

    def stf(self, va: int, v: float):
        struct.pack_into("<f", self.buf, va - self.base, v)

    def st_xf(self, va: int, q, pos):
        for i in range(4):
            self.stf(va + i * 4, q[i])
        for i in range(3):
            self.stf(va + 16 + i * 4, pos[i])


def build_phive_skeleton(hb: HeapBuilder, rng: random.Random, num_bones: int,
                         parents=None, dirty_mode: str = "mixed"):
    if parents is None:
        parents = [-1] + [i - 1 for i in range(1, num_bones)]
    skel = hb.alloc(0x50)
    sdef = hb.alloc(0x30)
    par_arr = hb.alloc(num_bones * 2)
    loc_arr = hb.alloc(num_bones * 0x1c)
    mdl_arr = hb.alloc(num_bones * 0x1c)
    flg_arr = hb.alloc(num_bones)

    hb.st64(skel + 0x08, sdef)
    hb.st32(skel + 0x10, num_bones)
    hb.st64(skel + 0x18, loc_arr)
    hb.st32(skel + 0x20, num_bones)
    hb.st64(skel + 0x28, mdl_arr)
    hb.st32(skel + 0x30, num_bones)
    hb.st64(skel + 0x38, flg_arr)
    hb.st8(skel + 0x40, 1)
    hb.st8(skel + 0x41, 1)

    hb.st32(sdef + 0x08, num_bones)
    hb.st32(sdef + 0x18, num_bones)
    hb.st64(sdef + 0x20, par_arr)

    for i in range(num_bones):
        hb.st16s(par_arr + i * 2, parents[i])
        lq = rand_unit_quat(rng)
        lp = (rng.uniform(-2.0, 2.0), rng.uniform(-2.0, 2.0), rng.uniform(-2.0, 2.0))
        mq = rand_unit_quat(rng)
        mp = (rng.uniform(-5.0, 5.0), rng.uniform(-5.0, 5.0), rng.uniform(-5.0, 5.0))
        hb.st_xf(loc_arr + i * 0x1c, lq, lp)
        hb.st_xf(mdl_arr + i * 0x1c, mq, mp)
        if dirty_mode == "clean":
            f = 0
        elif dirty_mode == "local_dirty":
            f = 1
        elif dirty_mode == "model_dirty":
            f = 2
        else:
            f = rng.choice([0, 0, 1, 2])
        hb.st8(flg_arr + i, f)

    return skel


# ============================================================================
# Test Suite 1: 0x02f449b0 (Phive Skeleton Chain/IK/Spring Solver)
# ============================================================================

def test_02f449b0(dh: DiffHarness):
    print("Testing 0x02f449b0 (Phive Skeleton Chain/IK/Spring Solver)...")
    rng = random.Random(2401)
    total = 0

    def run_case(label: str, flags=0, h30=1, h32=1, has_cfg=True, has_skel=True,
                 has_sdef=True, count=3, virtual_tip=False, h78=0, h7a=0,
                 force_opposite=False, debug_draw=False, dirty_mode="mixed",
                 cur_blend=None, force_quat_branch=None):
        nonlocal total
        hb = HeapBuilder()
        self_va = hb.alloc(0xc0)
        mtx_va  = hb.alloc(0x30)
        cfg_va  = hb.alloc(0x350) if has_cfg else 0

        num_bones = max(count + 4, 8)
        skel_va = build_phive_skeleton(hb, rng, num_bones, dirty_mode=dirty_mode) if has_skel else 0
        if has_skel and not has_sdef:
            hb.st64(skel_va + 0x08, 0)

        hb.st64(self_va + 0x10, hb.alloc(0x20) if debug_draw else 0)
        hb.st16(self_va + 0x18, flags)
        hb.st64(self_va + 0x20, skel_va)
        hb.st64(self_va + 0x28, cfg_va)
        hb.st16s(self_va + 0x30, h30)
        hb.st16s(self_va + 0x32, h32)
        for i in range(3):
            hb.stf(self_va + 0x34 + i * 4, rng.uniform(-0.5, 0.5))

        hb.st_xf(self_va + 0x40, rand_unit_quat(rng),
                 (rng.uniform(-10, 10), rng.uniform(-10, 10), rng.uniform(-10, 10)))
        hb.st_xf(self_va + 0x5c, rand_unit_quat(rng),
                 (rng.uniform(-1, 1), rng.uniform(-1, 1), rng.uniform(-1, 1)))
        hb.st16s(self_va + 0x78, h78)
        hb.st16s(self_va + 0x7a, h7a)
        hb.stf(self_va + 0x7c, cur_blend if cur_blend is not None else rng.uniform(0.0, 1.0))
        for i in range(3):
            hb.stf(self_va + 0x80 + i * 4, rng.uniform(-2.0, 2.0))
            hb.stf(self_va + 0x8c + i * 4, rng.uniform(-0.5, 0.5))

        hb.st32(self_va + 0x98, count)
        nodes_va = hb.alloc(max(count, 1) * 0xe0)
        hb.st64(self_va + 0xa0, nodes_va)

        if has_cfg:
            hb.st32s(cfg_va + 0x2f0, rng.randint(1, 30))
            min_a = rng.uniform(0.05, 0.5)
            max_a = min_a + rng.uniform(0.2, 2.5)
            hb.stf(cfg_va + 0x310, min_a)
            hb.stf(cfg_va + 0x330, max_a)

        for i in range(count):
            nva = nodes_va + i * 0xe0
            is_tip = virtual_tip and (i == count - 1) and (i > 0)
            q = rand_unit_quat(rng)
            t = (rng.uniform(-1, 1), rng.uniform(-1, 1), rng.uniform(-1, 1))
            hb.st_xf(nva + 0x00, q, t)
            hb.st16s(nva + 0x1c, -1 if is_tip else (i + 1))
            hb.st16s(nva + 0x1e, -1 if is_tip else (i + 1))
            hb.st64(nva + 0x20, (nodes_va + (i - 1) * 0xe0) if i > 0 else 0)
            hb.st64(nva + 0x28, (nodes_va + (i + 1) * 0xe0) if i + 1 < count else 0)
            hb.st_xf(nva + 0x30, rand_unit_quat(rng), (rng.uniform(-2, 2), rng.uniform(-2, 2), rng.uniform(-2, 2)))
            hb.st_xf(nva + 0x4c, rand_unit_quat(rng), (rng.uniform(-2, 2), rng.uniform(-2, 2), rng.uniform(-2, 2)))
            if force_opposite:
                # Force chain nodes directly along +Z so dir == (0,0,1) opposite to -axis (0,0,-1)
                hb.stf(nva + 0x68, 0.0)
                hb.stf(nva + 0x6c, 0.0)
                hb.stf(nva + 0x70, float(i) * 1.0)
                hb.stf(nva + 0xa4, 0.0)
                hb.stf(nva + 0xa8, 0.0)
                hb.stf(nva + 0xac, float(i) * 1.0)
            else:
                for off in (0x68, 0x74, 0xa4, 0xb0):
                    for k in range(3):
                        hb.stf(nva + off + k * 4, rng.uniform(-3.0, 3.0))
            hb.stf(nva + 0x80, rng.uniform(0.05, 0.9))
            hb.stf(nva + 0x84, rng.uniform(0.05, 0.9))
            hb.st_xf(nva + 0x88, rand_unit_quat(rng), (rng.uniform(-1, 1), rng.uniform(-1, 1), rng.uniform(-1, 1)))
            hb.stf(nva + 0xbc, rng.uniform(0.05, 0.9))
            hb.stf(nva + 0xc0, rng.uniform(0.05, 0.9))
            hb.st_xf(nva + 0xc4, rand_unit_quat(rng), (rng.uniform(-1, 1), rng.uniform(-1, 1), rng.uniform(-1, 1)))

        # Build world 3x4 matrix targeting specific mat34->quat branches if requested
        if force_quat_branch == 0:
            wq = (0.05, 0.05, 0.05, 0.996)
        elif force_quat_branch == 1:
            wq = (0.99, 0.05, 0.05, 0.05)
        elif force_quat_branch == 2:
            wq = (0.05, 0.99, 0.05, 0.05)
        elif force_quat_branch == 3:
            wq = (0.05, 0.05, 0.99, 0.05)
        elif force_opposite:
            wq = (0.0, 0.0, 0.0, 1.0)
        else:
            wq = rand_unit_quat(rng)
        n = math.sqrt(sum(v * v for v in wq))
        wq = tuple(v / n for v in wq)
        wpos = (0.0, 0.0, 0.0) if force_opposite else (rng.uniform(-10, 10), rng.uniform(-10, 10), rng.uniform(-10, 10))
        m34 = quat_to_mat34(wq, wpos)
        for i, v in enumerate(m34):
            hb.stf(mtx_va + i * 4, v)

        extra_uc = {}
        extra_c = {}
        if debug_draw:
            def uc_dd(mu):
                x0 = mu.reg_read(UC_ARM64_REG_X0)
                x1 = mu.reg_read(UC_ARM64_REG_X1)
                xf_bytes = bytes(mu.mem_read(x1, 28))
                dh.uc_call_log.append(("debug_draw", x0, xf_bytes))
            def c_dd(cpu):
                x0 = cpu.x[0]
                x1 = cpu.x[1]
                xf_bytes = ctypes.string_at(cpu.mem + x1, 28)
                dh.c_call_log.append(("debug_draw", x0, xf_bytes))
            extra_uc[ADDR_DEBUG_DRAW] = uc_dd
            extra_c[ADDR_DEBUG_DRAW] = c_dd

        dh.run_and_compare(
            ADDR_PHIVE_CHAIN, "hle_game_02f449b0", bytes(hb.buf),
            {0: self_va, 1: mtx_va},
            extra_uc_handlers=extra_uc, extra_c_handlers=extra_c,
            max_ulp=0, label=label,
        )
        total += 1

    # Early exits
    run_case("chain_disabled", flags=1)
    run_case("chain_h30_neg1", h30=-1)
    run_case("chain_h32_neg1", h32=-1)
    run_case("chain_no_cfg", has_cfg=False)
    run_case("chain_no_skel", has_skel=False)
    run_case("chain_no_sdef", has_sdef=False)

    # Reset branch edge cases
    run_case("chain_reset_0", flags=2, count=0)
    run_case("chain_reset_2", flags=2, count=2)
    run_case("chain_reset_4_tip", flags=2, count=4, virtual_tip=True)
    run_case("chain_reset_dirty", flags=2, count=5, dirty_mode="model_dirty")

    # Debug draw fallback
    run_case("chain_debug_draw", flags=4, count=3, debug_draw=True)

    # Opposite vector 180-deg edge cases & all 4 mat34->quat branches
    run_case("chain_opposite_vec", count=3, force_opposite=True, h78=-1, h7a=-1)
    for b in range(4):
        run_case(f"chain_mat34_branch_{b}", count=3, force_quat_branch=b)

    # Blend edge cases
    run_case("chain_blend_decay", count=3, cur_blend=1.0)
    run_case("chain_blend_zero", count=0, cur_blend=0.0)
    run_case("chain_no_ref_bone", count=4, h78=-1, h7a=-1, virtual_tip=True)

    # 55 randomized full chains (real chains have count >= 2 so every node has parent or child)
    for i in range(55):
        cnt = rng.randint(2, 6)
        run_case(
            f"chain_rand_{i}",
            flags=2 if (i % 11 == 0) else 0,
            h30=rng.randint(0, 2),
            h32=rng.randint(0, 2),
            count=cnt,
            virtual_tip=(cnt >= 2 and (i % 3 == 0)),
            h78=(-1 if (i % 5 == 0) else 0),
            h7a=(-1 if (i % 7 == 0) else rng.randint(0, 2)),
            dirty_mode=rng.choice(["clean", "local_dirty", "model_dirty", "mixed"]),
        )

    print(f"  PASS: {total} / {total} cases (0 ULP, 0 RAM diffs!)")


# ============================================================================
# Test Suite 2: 0x02f49150 (Phive Skeleton Bone Constraint #2)
# ============================================================================

def test_02f49150(dh: DiffHarness):
    print("Testing 0x02f49150 (Phive Skeleton Bone Constraint #2)...")
    rng = random.Random(2402)
    total = 0

    def run_case(label: str, flags_byte=0x0c, weight=1.0,
                 pos_idx=0, rot_idx=1, pos_space=-2, rot_space=-1,
                 pair_valid=True, ref_valid=True,
                 use_channels=True, cache_hit=True,
                 ch_types=None, hermite_mode="mid",
                 extreme_tan=False, opposite_aim=False,
                 dirty_mode="mixed"):
        nonlocal total
        hb = HeapBuilder()
        self_va  = hb.alloc(0x60)
        res_va   = hb.alloc(0x380)
        desc_va  = hb.alloc(0xe0)
        flags_va = hb.alloc(0x10)

        num_bones = 8
        skel_va = build_phive_skeleton(hb, rng, num_bones, dirty_mode=dirty_mode)

        # Bone pairs array at self+0x20/0x28 (6 entries)
        bmap_va = hb.alloc(6 * 4)
        for i in range(6):
            if i == 0 and not pair_valid:
                hb.st16s(bmap_va + i * 4, -1)
                hb.st16s(bmap_va + i * 4 + 2, -1)
            elif i == 2 and not ref_valid:
                hb.st16s(bmap_va + i * 4, 2)
                hb.st16s(bmap_va + i * 4 + 2, -1)
            else:
                hb.st16s(bmap_va + i * 4, i)
                hb.st16s(bmap_va + i * 4 + 2, min(i + 1, num_bones - 1))

        # Driver cache at self+0x40/0x48 (stride 0x1c) and cache flags at self+0x50/0x58
        n_drv = 6
        cache_va = hb.alloc(n_drv * 0x1c)
        cflg_va  = hb.alloc(n_drv)
        for i in range(n_drv):
            for k in range(7):
                hb.stf(cache_va + i * 0x1c + k * 4, rng.uniform(-1.5, 1.5))
            hb.st8(cflg_va + i, 3 if cache_hit else 0)

        hb.st64(self_va + 0x08, skel_va)
        hb.st64(self_va + 0x10, res_va)
        hb.st32(self_va + 0x20, 6)
        hb.st64(self_va + 0x28, bmap_va)
        hb.st32(self_va + 0x40, n_drv)
        hb.st64(self_va + 0x48, cache_va)
        hb.st32(self_va + 0x50, n_drv)
        hb.st64(self_va + 0x58, cflg_va)

        # Curves array at res+0x178/0x180 (stride 0xa0, 8 curves)
        n_curves = 8
        curves_va = hb.alloc(n_curves * 0xa0)
        hb.st32(res_va + 0x178, n_curves)
        hb.st64(res_va + 0x180, curves_va)
        for ci in range(n_curves):
            cva = curves_va + ci * 0xa0
            hb.st32s(cva + 0x48, ci % n_drv)
            ct = ch_types[ci % len(ch_types)] if ch_types else (ci % 7)
            hb.st32(cva + 0x68, ct)
            n_keys = 1 if hermite_mode == "one" else rng.randint(2, 5)
            keys_va = hb.alloc(n_keys * 0x28)
            hb.st32s(cva + 0x88, n_keys)
            hb.st32(cva + 0x90, n_keys)
            hb.st64(cva + 0x98, keys_va)
            t_cur = -2.0 if hermite_mode != "before" else 5.0
            if hermite_mode == "after":
                t_cur = -10.0
            for ki in range(n_keys):
                kva = keys_va + ki * 0x28
                hb.stf(kva + 0x18, t_cur)
                hb.stf(kva + 0x1c, rng.uniform(-1.0, 1.0))
                hb.stf(kva + 0x20, rng.uniform(-1.0, 1.0))
                hb.stf(kva + 0x24, rng.uniform(-1.0, 1.0))
                if hermite_mode == "dup" and ki == 0:
                    pass  # same t_cur for next key -> tk0 == tk1
                else:
                    t_cur += rng.uniform(0.3, 1.5)

        # Channels array at res+0x1f0/0x1f8 (stride 0xb0, 6 channels)
        n_ch = 6
        ch_arr_va = hb.alloc(n_ch * 0xb0)
        hb.st32(res_va + 0x1f0, n_ch)
        hb.st64(res_va + 0x1f8, ch_arr_va)
        for i in range(n_ch):
            chva = ch_arr_va + i * 0xb0
            hb.st32s(chva + 0x48, -1 if (i == 5 and rng.random() < 0.3) else (i % n_curves))
            hb.st32s(chva + 0x68, -1 if (i % 2 == 0) else ((i + 1) % n_curves))
            lo = rng.uniform(-2.0, -0.1)
            hi = rng.uniform(0.1, 2.0)
            hb.stf(chva + 0x88, lo)
            hb.stf(chva + 0xa8, hi)

        # Constraint descriptors at res+0x358/0x360 (stride 0x290, 2 entries: pos=0, rot=1)
        cons_va = hb.alloc(2 * 0x290)
        hb.st32(res_va + 0x358, 2)
        hb.st64(res_va + 0x360, cons_va)

        # Pos constraint [0]
        pcon = cons_va
        for k in range(3):
            hb.stf(pcon + 0x48 + k * 4, rng.uniform(-1.0, 1.0))
        hb.st32s(pcon + 0xe8, pos_space)
        hb.stf(pcon + 0x168, rng.uniform(-1.0, 1.0))
        hb.stf(pcon + 0x188, rng.uniform(-1.0, 1.0))
        hb.stf(pcon + 0x1a8, rng.uniform(-1.0, 1.0))
        hb.st32s(pcon + 0x228, 0 if use_channels else -1)
        hb.st32s(pcon + 0x248, 1 if use_channels else -1)
        hb.st32s(pcon + 0x268, 2 if use_channels else -1)

        # Rot constraint [1]
        rcon = cons_va + 0x290
        bq = rand_unit_quat(rng)
        for k in range(4):
            hb.stf(rcon + 0x70 + k * 4, bq[k])
        # Orthonormal basis vectors at +0x98, +0xc0, +0x280
        if opposite_aim:
            hb.stf(rcon + 0x98, 1.0); hb.stf(rcon + 0x9c, 0.0); hb.stf(rcon + 0xa0, 0.0)
            hb.stf(rcon + 0xc0, 0.0); hb.stf(rcon + 0xc4, 1.0); hb.stf(rcon + 0xc8, 0.0)
            hb.stf(rcon + 0x280, 0.0); hb.stf(rcon + 0x284, 0.0); hb.stf(rcon + 0x288, 1.0)
        else:
            rm = quat_to_mat34(rand_unit_quat(rng), (0, 0, 0))
            hb.stf(rcon + 0x98, rm[0]); hb.stf(rcon + 0x9c, rm[4]); hb.stf(rcon + 0xa0, rm[8])
            hb.stf(rcon + 0xc0, rm[1]); hb.stf(rcon + 0xc4, rm[5]); hb.stf(rcon + 0xc8, rm[9])
            hb.stf(rcon + 0x280, rm[2]); hb.stf(rcon + 0x284, rm[6]); hb.stf(rcon + 0x288, rm[10])

        hb.st32s(rcon + 0xe8, rot_space)
        if extreme_tan:
            hb.stf(rcon + 0x108, 0.25)
            hb.stf(rcon + 0x128, math.pi)  # tan(pi/2) huge -> > 1e7 branch
            hb.stf(rcon + 0x148, 0.0)
            use_rot_ch = False
        elif opposite_aim:
            hb.stf(rcon + 0x108, 0.5)
            hb.stf(rcon + 0x128, math.pi)
            hb.stf(rcon + 0x148, 0.0)
            use_rot_ch = False
        else:
            hb.stf(rcon + 0x108, rng.uniform(-2.0, 2.0))
            hb.stf(rcon + 0x128, rng.uniform(-2.0, 2.0))
            hb.stf(rcon + 0x148, rng.uniform(-2.0, 2.0))
            use_rot_ch = use_channels

        hb.st32s(rcon + 0x1c8, 3 if use_rot_ch else -1)
        hb.st32s(rcon + 0x1e8, 4 if use_rot_ch else -1)
        hb.st32s(rcon + 0x208, 5 if use_rot_ch else -1)

        # Desc & flags
        hb.st32s(desc_va + 0x48, 0)
        hb.st32s(desc_va + 0x88, pos_idx)
        hb.st32s(desc_va + 0xc8, rot_idx)
        hb.st8(flags_va, flags_byte)

        # Cache-miss stubs (0x02f49e80 sets bit 0 & fills offsets 0..8; 0x02f4a1a0 sets bit 1 & fills 0xc..0x14)
        extra_uc = {}
        extra_c = {}
        if not cache_hit:
            def uc_cm0(mu):
                s = mu.reg_read(UC_ARM64_REG_X0)
                idx = mu.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF
                dh.uc_call_log.append(("cm0", idx))
                fva = cflg_va + idx
                fb = mu.mem_read(fva, 1)[0]
                mu.mem_write(fva, bytes([fb | 1]))
                cva = cache_va + idx * 0x1c
                mu.mem_write(cva, struct.pack("<3f", 0.25 + idx * 0.1, -0.35 + idx * 0.05, 0.5))

            def c_cm0(cpu):
                idx = cpu.x[1] & 0xFFFFFFFF
                dh.c_call_log.append(("cm0", idx))
                fva = cflg_va + idx
                fb = ctypes.c_uint8.from_address(cpu.mem + fva).value
                ctypes.c_uint8.from_address(cpu.mem + fva).value = fb | 1
                cva = cache_va + idx * 0x1c
                bs = struct.pack("<3f", 0.25 + idx * 0.1, -0.35 + idx * 0.05, 0.5)
                ctypes.memmove(cpu.mem + cva, bs, 12)

            def uc_cm1(mu):
                s = mu.reg_read(UC_ARM64_REG_X0)
                idx = mu.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF
                dh.uc_call_log.append(("cm1", idx))
                fva = cflg_va + idx
                fb = mu.mem_read(fva, 1)[0]
                mu.mem_write(fva, bytes([fb | 2]))
                cva = cache_va + idx * 0x1c + 12
                mu.mem_write(cva, struct.pack("<3f", -0.2 + idx * 0.07, 0.4, -0.6))

            def c_cm1(cpu):
                idx = cpu.x[1] & 0xFFFFFFFF
                dh.c_call_log.append(("cm1", idx))
                fva = cflg_va + idx
                fb = ctypes.c_uint8.from_address(cpu.mem + fva).value
                ctypes.c_uint8.from_address(cpu.mem + fva).value = fb | 2
                cva = cache_va + idx * 0x1c + 12
                bs = struct.pack("<3f", -0.2 + idx * 0.07, 0.4, -0.6)
                ctypes.memmove(cpu.mem + cva, bs, 12)

            extra_uc[ADDR_CACHE_MISS_0] = uc_cm0
            extra_c[ADDR_CACHE_MISS_0] = c_cm0
            extra_uc[ADDR_CACHE_MISS_1] = uc_cm1
            extra_c[ADDR_CACHE_MISS_1] = c_cm1

        dh.run_and_compare(
            ADDR_PHIVE_CONSTR2, "hle_game_02f49150", bytes(hb.buf),
            {0: self_va, 1: desc_va, 2: flags_va}, q0_f32=weight,
            extra_uc_handlers=extra_uc, extra_c_handlers=extra_c,
            max_ulp=0, label=label,
        )
        total += 1

    # Early exits & guards
    run_case("c2_pair_invalid", pair_valid=False)
    run_case("c2_flags_none", flags_byte=0)
    run_case("c2_pos_only_neg", pos_idx=-1, rot_idx=-1)
    run_case("c2_pos_ref_invalid", pos_space=2, ref_valid=False)
    run_case("c2_rot_ref_invalid", flags_byte=8, rot_space=2, ref_valid=False)

    # Space combinations (-2, -1, 2) with weight=1.0 and weight=0.5
    for ps in (-2, -1, 2):
        for rs in (-2, -1, 2):
            run_case(f"c2_sp_{ps}_{rs}_w1", pos_space=ps, rot_space=rs, weight=1.0)
            run_case(f"c2_sp_{ps}_{rs}_w05", pos_space=ps, rot_space=rs, weight=0.37)

    # Cache misses across all 6 channel types
    run_case("c2_cache_miss_all", cache_hit=False, ch_types=[0, 1, 2, 3, 4, 5], weight=0.6)
    run_case("c2_ch_type_oob", ch_types=[6, 7, 99], weight=0.8)

    # Hermite spline edge cases
    for hm in ("before", "after", "one", "dup"):
        run_case(f"c2_hermite_{hm}", hermite_mode=hm, weight=0.75)

    # Aim-vec / aim-quat edge cases
    run_case("c2_extreme_tan", extreme_tan=True, weight=0.5)
    run_case("c2_opposite_aim", opposite_aim=True, weight=1.0)
    run_case("c2_no_channels", use_channels=False, weight=0.4)

    # 45 randomized cases
    for i in range(45):
        run_case(
            f"c2_rand_{i}",
            flags_byte=rng.choice([4, 8, 12, 12, 12]),
            weight=1.0 if (i % 4 == 0) else rng.uniform(0.01, 0.99),
            pos_space=rng.choice([-2, -1, 2, 3]),
            rot_space=rng.choice([-2, -1, 2, 3]),
            use_channels=(i % 5 != 0),
            cache_hit=(i % 3 != 0),
            ch_types=[rng.randint(0, 6) for _ in range(6)],
            hermite_mode=rng.choice(["mid", "before", "after", "dup"]),
            dirty_mode=rng.choice(["clean", "local_dirty", "model_dirty", "mixed"]),
        )

    print(f"  PASS: {total} / {total} cases (0 ULP, 0 RAM diffs!)")


# ============================================================================
# Test Suite 3: 0x01c8e620 (Actor 2D/3D Sight/Range Sensor)
# ============================================================================

def test_01c8e620(dh: DiffHarness):
    print("Testing 0x01c8e620 (Actor 2D/3D Sight/Range Sensor)...")
    rng = random.Random(2403)
    total = 0

    def run_case(label: str, has_p48=True, has_x22=True, has_out=True,
                 vfn1_ret=0, vfn2_ret=1,
                 pos=(0.0, 0.0, 0.0), scale=(1.0, 1.0, 1.0), off=(0.0, 0.0, 0.0),
                 tgt=(1.0, 0.0, 1.0), max_r=50.0, yaw=0, cone=0x40000000):
        nonlocal total
        hb = HeapBuilder()
        self_va = hb.alloc(0x2c0)
        sub_va  = hb.alloc(0xd00)
        p48_va  = hb.alloc(0x80) if has_p48 else 0
        x22_va  = hb.alloc(0x2c0) if has_x22 else 0
        tgt_va  = hb.alloc(0x10)
        out_va  = hb.alloc(0x10) if has_out else 0
        vtbl_va = hb.alloc(0x20)

        hb.st64(vtbl_va + 0x00, STUB_VFN2)
        hb.st64(vtbl_va + 0x10, STUB_VFN1)

        hb.st64(self_va + 0x08, sub_va)
        hb.st32(self_va + 0x298, cone)
        hb.stf(self_va + 0x29c, max_r)
        hb.st64(self_va + 0x2a0, vtbl_va)

        hb.st64(sub_va + 0x48, p48_va)
        for i in range(3):
            hb.stf(sub_va + 0xc98 + i * 4, off[i])

        if has_p48:
            hb.st64(p48_va + 0x68, x22_va)
        if has_x22:
            for i in range(3):
                hb.stf(x22_va + 0x278 + i * 4, pos[i])
                hb.stf(x22_va + 0x2a0 + i * 4, scale[i])
            hb.st32(x22_va + 0x2b4, yaw)

        for i in range(3):
            hb.stf(tgt_va + i * 4, tgt[i])

        def uc_v1(mu):
            dh.uc_call_log.append(("v1", mu.reg_read(UC_ARM64_REG_X0)))
            mu.reg_write(UC_ARM64_REG_X0, vfn1_ret)
        def c_v1(cpu):
            dh.c_call_log.append(("v1", cpu.x[0]))
            cpu.x[0] = vfn1_ret
        def uc_v2(mu):
            dh.uc_call_log.append(("v2", mu.reg_read(UC_ARM64_REG_X0), mu.reg_read(UC_ARM64_REG_X1)))
            mu.reg_write(UC_ARM64_REG_X0, vfn2_ret)
        def c_v2(cpu):
            dh.c_call_log.append(("v2", cpu.x[0], cpu.x[1]))
            cpu.x[0] = vfn2_ret

        dh.run_and_compare(
            ADDR_ACTOR_SIGHT, "hle_game_01c8e620", bytes(hb.buf),
            {0: self_va, 1: tgt_va, 2: out_va},
            check_ret_x0=True,
            extra_uc_handlers={STUB_VFN1: uc_v1, STUB_VFN2: uc_v2},
            extra_c_handlers={STUB_VFN1: c_v1, STUB_VFN2: c_v2},
            max_ulp=0, label=label,
        )
        total += 1

    # Early exits & vcall combinations
    run_case("sight_no_p48", has_p48=False)
    run_case("sight_no_x22", has_x22=False)
    run_case("sight_no_out", has_out=False)
    run_case("sight_v1_1_v2_0", vfn1_ret=1, vfn2_ret=0)
    run_case("sight_v1_1_v2_1", vfn1_ret=1, vfn2_ret=1)

    # Boundary tests for distance & Y-band (-15.0 .. 40.0)
    run_case("sight_dist_eq_max", tgt=(10.0, 0.0, 0.0), max_r=10.0)
    run_case("sight_dist_lt_max", tgt=(9.999, 0.0, 0.0), max_r=10.0, cone=0x80000001)
    run_case("sight_dist_zero",   tgt=(0.0, 0.0, 0.0), max_r=10.0, yaw=0, cone=1)
    run_case("sight_y_neg15_exact", tgt=(1.0, -15.0, 0.0), max_r=10.0, cone=0x80000001)
    run_case("sight_y_neg15_below", tgt=(1.0, -15.001, 0.0), max_r=10.0, cone=0x80000001)
    run_case("sight_y_pos40_exact", tgt=(1.0, 40.0, 0.0), max_r=10.0, cone=0x80000001)
    run_case("sight_y_pos40_above", tgt=(1.0, 40.001, 0.0), max_r=10.0, cone=0x80000001)

    # All 8 octants of atan2Idx + axis-aligned cases
    for dx, dz in [
        (0.0, 5.0), (0.0, -5.0), (5.0, 0.0), (-5.0, 0.0),
        (2.0, 5.0), (5.0, 2.0), (5.0, -2.0), (2.0, -5.0),
        (-2.0, -5.0), (-5.0, -2.0), (-5.0, 2.0), (-2.0, 5.0),
        (3.0, 3.0), (-3.0, 3.0), (-3.0, -3.0), (3.0, -3.0),
    ]:
        run_case(
            f"sight_oct_{dx}_{dz}",
            tgt=(dx, 0.0, dz), max_r=20.0,
            yaw=rng.getrandbits(32), cone=0x30000000,
        )

    # Exact angle-diff wrap-around boundary tests (0, 0x80000000, 0x80000001)
    for yaw_val, cone_val in [
        (0x00000000, 0x00000001),
        (0x80000000, 0x80000000),
        (0x80000000, 0x80000001),
        (0x80000001, 0x80000000),
        (0x7fffffff, 0x80000000),
        (0xffffffff, 0x00000002),
    ]:
        run_case(
            f"sight_wrap_{yaw_val:x}_{cone_val:x}",
            tgt=(0.0, 0.0, 5.0), max_r=20.0, yaw=yaw_val, cone=cone_val,
        )

    # 55 randomized cases
    for i in range(55):
        pos = (rng.uniform(-100, 100), rng.uniform(-50, 50), rng.uniform(-100, 100))
        off = (rng.uniform(-2, 2), rng.uniform(-2, 2), rng.uniform(-2, 2))
        scl = (rng.uniform(0.5, 2.0), rng.uniform(0.5, 2.0), rng.uniform(0.5, 2.0))
        dx  = rng.uniform(-30, 30)
        dy  = rng.uniform(-20, 45)
        dz  = rng.uniform(-30, 30)
        tgt = (pos[0] + dx, pos[1] + dy, pos[2] + dz)
        run_case(
            f"sight_rand_{i}",
            has_out=(i % 4 != 0),
            vfn1_ret=rng.choice([0, 1]),
            vfn2_ret=rng.choice([0, 1, 1]),
            pos=pos, scale=scl, off=off, tgt=tgt,
            max_r=rng.uniform(5.0, 45.0),
            yaw=rng.getrandbits(32),
            cone=rng.randint(0, 0x90000000),
        )

    print(f"  PASS: {total} / {total} cases (0 ULP, 0 RAM diffs!)")


# ============================================================================
# Test Suite 4: 0x02f49c30 (Exported Bone-Driver Curve Evaluator, Wave F)
# ============================================================================

def test_02f49c30(dh: DiffHarness):
    print("Testing 0x02f49c30 (Phive Bone-Driver Curve Evaluator)...")
    rng = random.Random(2404)
    total = 0

    def run_case(label: str, ch_type: int, cache_flags: int, curve_idx: int,
                 drv_idx: int, hermite_mode: str, cache_val: float,
                 oob_curve: bool = False, oob_drv: bool = False):
        nonlocal total
        hb = HeapBuilder()
        self_va = hb.alloc(0x60)
        res_va  = hb.alloc(0x200)

        n_drv = 4
        cache_va = hb.alloc(n_drv * 0x1c)
        cflg_va  = hb.alloc(n_drv)
        for i in range(n_drv):
            for k in range(7):
                hb.stf(cache_va + i * 0x1c + k * 4, cache_val + 0.1 * k)
            hb.st8(cflg_va + i, cache_flags)

        hb.st64(self_va + 0x10, res_va)
        hb.st32(self_va + 0x40, 1 if oob_drv else n_drv)
        hb.st64(self_va + 0x48, cache_va)
        hb.st32(self_va + 0x50, 1 if oob_drv else n_drv)
        hb.st64(self_va + 0x58, cflg_va)

        n_curves = 4
        curves_va = hb.alloc(n_curves * 0xa0)
        hb.st32(res_va + 0x178, 1 if oob_curve else n_curves)
        hb.st64(res_va + 0x180, curves_va)

        for ci in range(n_curves):
            cva = curves_va + ci * 0xa0
            hb.st32s(cva + 0x48, drv_idx)
            hb.st32(cva + 0x68, ch_type)
            if hermite_mode == "zero":
                keys_va = hb.alloc(0x28)
                hb.st32s(cva + 0x88, 0)
                hb.st32s(cva + 0x90, 0)
                hb.st64(cva + 0x98, keys_va)
            else:
                n_keys = 1 if hermite_mode == "one" else 4
                keys_va = hb.alloc(n_keys * 0x28)
                hb.st32s(cva + 0x88, n_keys)
                hb.st32s(cva + 0x90, n_keys)
                hb.st64(cva + 0x98, keys_va)
                t_cur = -2.0 if hermite_mode != "before" else 5.0
                if hermite_mode == "after":
                    t_cur = -8.0
                for ki in range(n_keys):
                    kva = keys_va + ki * 0x28
                    hb.stf(kva + 0x00, t_cur)
                    hb.stf(kva + 0x04, rng.uniform(-1.5, 1.5))
                    hb.stf(kva + 0x18, rng.uniform(-1.0, 1.0))
                    hb.stf(kva + 0x1c, rng.uniform(-1.0, 1.0))
                    hb.stf(kva + 0x20, rng.uniform(-1.0, 1.0))
                    hb.stf(kva + 0x24, rng.uniform(-1.0, 1.0))
                    if hermite_mode == "dup" and ki == 1:
                        pass
                    else:
                        t_cur += rng.uniform(0.4, 1.2)

        def uc_miss0(mu):
            s = mu.reg_read(UC_ARM64_REG_X0)
            d = mu.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF
            dh.uc_call_log.append(("miss0", s, d))
            off = d * 0x1c if d < (1 if oob_drv else n_drv) else 0
            mu.mem_write(cache_va + off, struct.pack("<7f", 0.25, -0.35, 0.55, 0.1, -0.2, 0.3, 0.0))
            mu.mem_write(cflg_va + (d if d < (1 if oob_drv else n_drv) else 0), bytes([cache_flags | 1]))

        def c_miss0(cpu):
            s = cpu.x[0]
            d = cpu.x[1] & 0xFFFFFFFF
            dh.c_call_log.append(("miss0", s, d))
            off = d * 0x1c if d < (1 if oob_drv else n_drv) else 0
            bs = struct.pack("<7f", 0.25, -0.35, 0.55, 0.1, -0.2, 0.3, 0.0)
            ctypes.memmove(ctypes.addressof(dh.arena) + cache_va + off, bs, len(bs))
            f_off = d if d < (1 if oob_drv else n_drv) else 0
            dh.arena[cflg_va + f_off] = cache_flags | 1

        def uc_miss1(mu):
            s = mu.reg_read(UC_ARM64_REG_X0)
            d = mu.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF
            dh.uc_call_log.append(("miss1", s, d))
            off = d * 0x1c if d < (1 if oob_drv else n_drv) else 0
            mu.mem_write(cache_va + off, struct.pack("<7f", 0.1, 0.2, 0.3, -0.45, 0.65, -0.15, 0.0))
            mu.mem_write(cflg_va + (d if d < (1 if oob_drv else n_drv) else 0), bytes([cache_flags | 2]))

        def c_miss1(cpu):
            s = cpu.x[0]
            d = cpu.x[1] & 0xFFFFFFFF
            dh.c_call_log.append(("miss1", s, d))
            off = d * 0x1c if d < (1 if oob_drv else n_drv) else 0
            bs = struct.pack("<7f", 0.1, 0.2, 0.3, -0.45, 0.65, -0.15, 0.0)
            ctypes.memmove(ctypes.addressof(dh.arena) + cache_va + off, bs, len(bs))
            f_off = d if d < (1 if oob_drv else n_drv) else 0
            dh.arena[cflg_va + f_off] = cache_flags | 2

        dh.run_and_compare(
            ADDR_PHIVE_EVAL_DRV, "hle_game_02f49c30", bytes(hb.buf),
            {0: self_va, 1: curve_idx},
            check_ret_s0=True,
            extra_uc_handlers={ADDR_CACHE_MISS_0: uc_miss0, ADDR_CACHE_MISS_1: uc_miss1},
            extra_c_handlers={ADDR_CACHE_MISS_0: c_miss0, ADDR_CACHE_MISS_1: c_miss1},
            max_ulp=0, label=label,
        )
        total += 1

    # All ch_types 0..6, cache hit/miss, all hermite modes, OOB fallback, NaN input
    for ct in range(7):
        for cf in (0, 1, 2, 3):
            run_case(f"drv_ct{ct}_cf{cf}", ct, cf, ct % 4, ct % 4, "mid", rng.uniform(-1.5, 1.5))
    for hm in ("zero", "one", "before", "after", "dup", "mid"):
        run_case(f"drv_hm_{hm}", 1, 3, 2, 1, hm, 0.3)
    run_case("drv_nan_input", 0, 3, 0, 0, "mid", float("nan"))
    run_case("drv_oob_curve", 2, 3, 9, 1, "mid", 0.2, oob_curve=True)
    run_case("drv_oob_drv",   4, 0, 1, 9, "mid", -0.4, oob_drv=True)
    print(f"  PASS: {total} / {total} cases (0 ULP, 0 RAM diffs!)")


def main():
    nso_path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert nso_path.exists(), f"main NSO not found at {nso_path}"
    tmp, lib = build_c_lib()
    try:
        cnt = lib.test_t18_count()
        pcs = [lib.test_t18_pc(i) for i in range(cnt)]
        assert pcs == [0x02f449b0, 0x02f49150, 0x02f49c30, 0x01c8e620], f"Unexpected t18 table: {[hex(p) for p in pcs]}"
        dh = DiffHarness(nso_path, lib)
        test_02f449b0(dh)
        test_02f49150(dh)
        test_02f49c30(dh)
        test_01c8e620(dh)
        print("ALL TIER-18 PHIVE & SIGHT HLE TESTS PASSED 100% (0 ULP, 0 RAM DIFFS)!")
    finally:
        tmp.cleanup()


if __name__ == "__main__":
    main()
