#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t25_phive_grp.c:
    1.  0x03085a30: hclCollider::setTransformAndVelocity (133 insns, 1.92% self)
    2.  0x02a10870: sead::Quatf::slerpTo (88 insns, 0.50% pc)
    3.  0x02f51670: Phive skeleton bone SLERP/damping loop (142 insns, 0.40% self)
    4.  0x02f59220: Phive LookAt/Aim swing-twist decomposition (194 insns, 0.27-0.40% self)
    5.  0x02f4a330: Phive Aim-constraint wrapper (80 insns, 0.11-0.30% self)
    6.  0x02f2f640 (+ 0x02f2bb50 thunk): Phive anim table SafeString lookup (+0x10/+0x12)
    7.  0x02f2f4d0 (+ 0x02f2bb40 thunk): Phive anim table SafeString lookup (+0x08/+0x0a)
    8.  0x02f46fa0: Phive bone world-space point transform q*v*conj(q)+pos (77 insns, 0.11% self)
    9.  0x02f57a20: Phive skeleton bone reset loop (39 insns, direct-calls hle_game_02f57270)
    10. 0x0102e470: grp Actor movement/velocity/heading step (62 insns, 0.30% self)
    11. 0x017d8270: grp Player/NPC ground-aligned attach matrix solver (260 insns, 0.34% self)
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

_libm_name = ctypes.util.find_library("m") or "libSystem.B.dylib"
LIBM = ctypes.CDLL(_libm_name)
for _fn in ("sqrtf", "sinf", "cosf", "acosf"):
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

const GameHotHleEntry *game_hot_hle_t25_phive_grp_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t25_count(void) {
    uint32_t n = 0;
    game_hot_hle_t25_phive_grp_entries(&n);
    return n;
}

uint32_t test_t25_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t25_phive_grp_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t25_phive_grp_entries(&n);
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


def compile_host_lib(tmpdir: Path) -> ctypes.CDLL:
    harness_c = tmpdir / "harness.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmpdir / "libgame_hot_hle_t25_phive_grp_test.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t25_phive_grp.c"),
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
    lib.test_t25_count.restype = ctypes.c_uint32
    lib.test_t25_pc.argtypes = [ctypes.c_uint32]
    lib.test_t25_pc.restype = ctypes.c_uint32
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


def f32(v: float) -> float:
    return struct.unpack("<f", struct.pack("<f", v))[0]


def f32_bits(v: float) -> int:
    return struct.unpack("<I", struct.pack("<f", v))[0]


def bits_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


def pack_f32s(*vals) -> bytes:
    return struct.pack(f"<{len(vals)}f", *vals)


def pack_u32s(*vals) -> bytes:
    return struct.pack(f"<{len(vals)}I", *[v & 0xFFFFFFFF for v in vals])


def pack_u64s(*vals) -> bytes:
    return struct.pack(f"<{len(vals)}Q", *[v & 0xFFFFFFFFFFFFFFFF for v in vals])


def rand_quat(rng: random.Random):
    while True:
        q = [rng.uniform(-1.0, 1.0) for _ in range(4)]
        n2 = sum(v * v for v in q)
        if n2 > 0.05:
            inv = 1.0 / math.sqrt(n2)
            return [f32(v * inv) for v in q]


def rand_unit_vec3(rng: random.Random):
    while True:
        v = [rng.uniform(-1.0, 1.0) for _ in range(3)]
        n2 = sum(x * x for x in v)
        if n2 > 0.05:
            inv = 1.0 / math.sqrt(n2)
            return [f32(x * inv) for x in v]


def quat_to_rot33_cols(q):
    qx, qy, qz, qw = q
    c0 = [1 - 2*(qy*qy + qz*qz), 2*(qx*qy + qz*qw), 2*(qx*qz - qy*qw), 0.0]
    c1 = [2*(qx*qy - qz*qw), 1 - 2*(qx*qx + qz*qz), 2*(qy*qz + qx*qw), 0.0]
    c2 = [2*(qx*qz + qy*qw), 2*(qy*qz - qx*qw), 1 - 2*(qx*qx + qy*qy), 0.0]
    return c0 + c1 + c2


def quat_to_sead_mat34(q, tx=0.0, ty=0.0, tz=0.0):
    qx, qy, qz, qw = q
    r0 = [1 - 2*(qy*qy + qz*qz), 2*(qx*qy - qz*qw), 2*(qx*qz + qy*qw), tx]
    r1 = [2*(qx*qy + qz*qw), 1 - 2*(qx*qx + qz*qz), 2*(qy*qz - qx*qw), ty]
    r2 = [2*(qx*qz - qy*qw), 2*(qy*qz + qx*qw), 1 - 2*(qx*qx + qy*qy), tz]
    return r0 + r1 + r2


def libm_stubs():
    def _sqrtf(ctx, _addr):
        ctx.set_s(0, LIBM.sqrtf(ctx.get_s(0)))
    def _sinf(ctx, _addr):
        ctx.set_s(0, LIBM.sinf(ctx.get_s(0)))
    def _atan2f(ctx, _addr):
        ctx.set_s(0, LIBM.atan2f(ctx.get_s(0), ctx.get_s(1)))
    def _acosf(ctx, _addr):
        ctx.set_s(0, LIBM.acosf(ctx.get_s(0)))
    return {
        0x0320e570: _sqrtf,
        0x0320e580: _sinf,
        0x0320e5a0: _atan2f,
        0x0320e8a0: _acosf,
    }


class StubCtx:
    def __init__(self, get_x, set_x, get_s, set_s, rd, wr, log):
        self.get_x = get_x
        self.set_x = set_x
        self.get_s = get_s
        self.set_s = set_s
        self.rd = rd
        self.wr = wr
        self.log = log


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

    def run_both(
        self,
        pc: int,
        x_in: dict[int, int],
        s_in: dict[int, float],
        mem_init: dict[int, bytes],
        check_ranges: list[tuple[int, int]],
        stubs: dict[int, callable] = None,
        uc_only_stubs: dict[int, callable] = None,
        check_x0: bool = False,
        check_w0: bool = False,
        check_s0: bool = False,
        label: str = "",
        check_call_log: bool = True,
    ):
        stubs = dict(stubs or {})
        uc_only_stubs = dict(uc_only_stubs or {})
        all_uc_stubs = dict(stubs)
        all_uc_stubs.update(uc_only_stubs)

        main_patches = []
        heap_writes = []
        for addr, data in mem_init.items():
            if MAIN_BASE <= addr < MAIN_BASE + self.main_img_size:
                off = addr - MAIN_BASE
                main_patches.append((addr, bytes(self.main_img_clean[off:off + len(data)])))
            heap_writes.append((addr, data))

        max_heap = HEAP_BASE + 0x20000
        for a, d in heap_writes:
            if a >= HEAP_BASE:
                max_heap = max(max_heap, a + len(d))
        for a, sz in check_ranges:
            if a >= HEAP_BASE:
                max_heap = max(max_heap, a + sz)
        zero_len = min(HEAP_SIZE, ((max_heap - HEAP_BASE) + 0xFFF) & ~0xFFF)
        zero_buf = b"\x00" * zero_len

        sp_init = STACK_BASE + STACK_SIZE - 0x2000
        callee_x_sentinels = [0x1111000000000000 + i * 0x101 for i in range(11)] + [RET_LR]
        callee_v_sentinels = [
            int.from_bytes(struct.pack("<QQ", 0xAAAA0000 + i, 0xBBBB0000 + i), "little")
            for i in range(8)
        ]

        # ---- 1. Unicorn ARM64 ----
        self.mu.mem_write(HEAP_BASE, zero_buf)
        self.mu.mem_write(STACK_BASE, b"\x00" * STACK_SIZE)
        for addr, data in heap_writes:
            self.mu.mem_write(addr, data)

        uc_log = []

        def uc_get_x(r):
            return self.mu.reg_read(UC_XREGS[r])

        def uc_set_x(r, v):
            self.mu.reg_write(UC_XREGS[r], v & 0xFFFFFFFFFFFFFFFF)

        def uc_get_s(r):
            return bits_f32(self.mu.reg_read(UC_QREGS[r]) & 0xFFFFFFFF)

        def uc_set_s(r, val):
            self.mu.reg_write(UC_QREGS[r], f32_bits(val))

        def uc_rd(a, sz):
            return bytes(self.mu.mem_read(a, sz))

        def uc_wr(a, b):
            self.mu.mem_write(a, b)

        uc_ctx = StubCtx(uc_get_x, uc_set_x, uc_get_s, uc_set_s, uc_rd, uc_wr, uc_log)

        hooks = []
        for s_addr, s_fn in all_uc_stubs.items():
            def _make_hook(fn, sa):
                def _hook(uc, address, size, user_data):
                    fn(uc_ctx, sa)
                    lr = uc.reg_read(UC_ARM64_REG_X30)
                    uc.reg_write(UC_ARM64_REG_PC, lr)
                return _hook
            hooks.append(self.mu.hook_add(UC_HOOK_CODE, _make_hook(s_fn, s_addr), begin=s_addr, end=s_addr))

        for i in range(9):
            self.mu.reg_write(UC_XREGS[i], x_in.get(i, 0))
        for i in range(4):
            self.mu.reg_write(UC_QREGS[i], f32_bits(s_in[i]) if i in s_in else 0)
        for reg, val in zip(UC_CALLEE_SAVED, callee_x_sentinels):
            self.mu.reg_write(reg, val)
        for reg, val in zip(UC_V_CALLEE, callee_v_sentinels):
            self.mu.reg_write(reg, val)
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)

        try:
            self.mu.emu_start(pc, RET_LR, timeout=5_000_000)
        finally:
            for h in hooks:
                self.mu.hook_del(h)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_s0_bits = self.mu.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF
        uc_mems = [bytes(self.mu.mem_read(a, sz)) for a, sz in check_ranges]
        for addr, orig in main_patches:
            self.mu.mem_write(addr, orig)

        # ---- 2. Host-compiled C HLE ----
        ctypes.memset(ctypes.addressof(self.arena) + HEAP_BASE, 0, zero_len)
        ctypes.memset(ctypes.addressof(self.arena) + STACK_BASE, 0, STACK_SIZE)
        for addr, data in heap_writes:
            ctypes.memmove(ctypes.addressof(self.arena) + addr, data, len(data))

        c_cpu = Cpu()
        c_cpu.mem = ctypes.addressof(self.arena)
        c_cpu.sp = sp_init
        for i in range(9):
            c_cpu.x[i] = x_in.get(i, 0)
        for i in range(4):
            if i in s_in:
                b = struct.pack("<f", s_in[i]) + b"\x00" * 12
                for bi in range(16):
                    c_cpu.v[i].b[bi] = b[bi]
        for idx, val in enumerate(callee_x_sentinels):
            c_cpu.x[19 + idx] = val
        for idx, val in enumerate(callee_v_sentinels):
            b = val.to_bytes(16, "little")
            for bi in range(16):
                c_cpu.v[8 + idx].b[bi] = b[bi]

        c_log = []
        arena_addr = ctypes.addressof(self.arena)

        def _c_cb(cpu_ptr, target_addr):
            c = cpu_ptr.contents
            fn = stubs.get(target_addr)
            if fn is None:
                raise RuntimeError(f"[{label}] Unexpected C guest_call to 0x{target_addr:08x}")

            def c_get_x(r):
                return int(c.x[r])

            def c_set_x(r, v):
                c.x[r] = v & 0xFFFFFFFFFFFFFFFF

            def c_get_s(r):
                return struct.unpack("<f", bytes(c.v[r].b[:4]))[0]

            def c_set_s(r, val):
                b = struct.pack("<f", val) + b"\x00" * 12
                for bi in range(16):
                    c.v[r].b[bi] = b[bi]

            def c_rd(a, sz):
                return ctypes.string_at(arena_addr + a, sz)

            def c_wr(a, data):
                ctypes.memmove(arena_addr + a, data, len(data))

            fn(StubCtx(c_get_x, c_set_x, c_get_s, c_set_s, c_rd, c_wr, c_log), target_addr)

        self._cb_ref = GUEST_CALL_CB(_c_cb)
        self.lib.test_set_guest_callback(self._cb_ref)
        ok = self.lib.test_invoke(pc, ctypes.byref(c_cpu))
        assert ok == 1, f"[{label}] test_invoke failed for 0x{pc:08x}"

        c_x0 = int(c_cpu.x[0])
        c_s0_bits = struct.unpack("<I", bytes(c_cpu.v[0].b[:4]))[0]
        c_mems = [ctypes.string_at(arena_addr + a, sz) for a, sz in check_ranges]

        for addr, orig in main_patches:
            ctypes.memmove(arena_addr + addr, orig, len(orig))

        # ---- 3. Verify callee-saved registers & SP ----
        assert c_cpu.sp == sp_init, f"[{label}] SP clobbered: 0x{c_cpu.sp:x} != 0x{sp_init:x}"
        for idx, val in enumerate(callee_x_sentinels):
            got = int(c_cpu.x[19 + idx])
            assert got == val, f"[{label}] x{19+idx} clobbered: 0x{got:x} != 0x{val:x}"
        for idx, val in enumerate(callee_v_sentinels):
            got = int.from_bytes(bytes(c_cpu.v[8 + idx].b), "little")
            assert got == val, f"[{label}] v{8+idx} clobbered: 0x{got:x} != 0x{val:x}"

        # ---- 4. Verify return values & memory byte-for-byte (0-ULP!) ----
        if check_x0:
            assert c_x0 == uc_x0, f"[{label}] x0 mismatch: C=0x{c_x0:016x} vs UC=0x{uc_x0:016x}"
        if check_w0:
            assert (c_x0 & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), (
                f"[{label}] w0 mismatch: C=0x{c_x0 & 0xFFFFFFFF:08x} vs UC=0x{uc_x0 & 0xFFFFFFFF:08x}"
            )
        if check_s0:
            assert c_s0_bits == uc_s0_bits, (
                f"[{label}] s0 mismatch: C=0x{c_s0_bits:08x} ({bits_f32(c_s0_bits)}) "
                f"vs UC=0x{uc_s0_bits:08x} ({bits_f32(uc_s0_bits)})"
            )
        if check_call_log:
            assert c_log == uc_log, f"[{label}] call log mismatch:\n  C ={c_log}\n  UC={uc_log}"

        for (a, sz), cm, um in zip(check_ranges, c_mems, uc_mems):
            if cm != um:
                for off in range(0, sz, 4):
                    if cm[off:off+4] != um[off:off+4]:
                        cw = struct.unpack_from("<I", cm, off)[0]
                        uw = struct.unpack_from("<I", um, off)[0]
                        cf = struct.unpack_from("<f", cm, off)[0]
                        uf = struct.unpack_from("<f", um, off)[0]
                        raise AssertionError(
                            f"[{label}] mem mismatch at 0x{a+off:08x} (+0x{off:x}): "
                            f"C=0x{cw:08x} ({cf}) vs UC=0x{uw:08x} ({uf})"
                        )
        self.passed += 1


# ============================================================================
# Individual test suites (all 14 registered entry points)
# ============================================================================

def test_03085a30(h: Harness, rng: random.Random):
    """1. 0x03085a30: hclCollider::setTransformAndVelocity"""
    stubs = libm_stubs()
    for tc in range(60):
        col = HEAP_BASE + 0x1000
        new_tf = HEAP_BASE + 0x1200
        old_tf = (col + 0x20) if (tc % 5 == 0) else (HEAP_BASE + 0x1300)
        norm_flg = tc & 1

        if tc == 0:
            q_new = [0.0, 0.0, 0.0, 1.0]
            q_old = [0.0, 0.0, 0.0, 1.0]
            dt = f32(1.0 / 30.0)
        elif tc == 1:
            # 180-degree rotation (trace <= 0 branch in mat33->quat!)
            q_new = [1.0, 0.0, 0.0, 0.0]
            q_old = [0.0, 1.0, 0.0, 0.0]
            dt = f32(1.0 / 60.0)
        elif tc == 2:
            # Tiny angle below eps -> zero angVel
            q_new = [0.0, 0.0, 1e-6, 1.0]
            q_old = [0.0, 0.0, 0.0, 1.0]
            dt = f32(1.0 / 30.0)
        elif tc == 3:
            # Opposite sign q0/q1 (qd.w < 0 -> sign flip branch)
            q_new = rand_quat(rng)
            q_old = [-v for v in q_new]
            q_old[0] = f32(q_old[0] + 0.25)
            dt = f32(0.0333333)
        else:
            q_new = rand_quat(rng)
            q_old = rand_quat(rng)
            dt = f32(rng.uniform(0.005, 0.2))

        m_new = quat_to_rot33_cols(q_new) + [f32(rng.uniform(-50, 50)) for _ in range(4)]
        m_old = quat_to_rot33_cols(q_old) + [f32(rng.uniform(-50, 50)) for _ in range(4)]
        if norm_flg:
            # Slightly perturb scale so normalization path is actively exercised
            s = f32(rng.uniform(0.85, 1.15))
            m_new = [f32(v * s) if i < 12 else v for i, v in enumerate(m_new)]

        mem = {
            new_tf: pack_f32s(*m_new),
            old_tf: pack_f32s(*m_old),
        }
        h.run_both(
            0x03085a30,
            x_in={0: col, 1: new_tf, 2: old_tf, 3: norm_flg},
            s_in={0: dt},
            mem_init=mem,
            check_ranges=[(col, 0x80)],
            stubs=stubs,
            label=f"0x03085a30#{tc}",
        )


def test_02a10870(h: Harness, rng: random.Random):
    """2. 0x02a10870: sead::Quatf::slerpTo"""
    stubs = libm_stubs()
    for tc in range(60):
        out = HEAP_BASE + 0x1000
        pq1 = out if (tc % 4 == 0) else (HEAP_BASE + 0x1040)
        pq2 = HEAP_BASE + 0x1080
        if tc == 0:
            q1 = [0.0, 0.0, 0.0, 1.0]
            q2 = [0.0, 0.0, 0.0, 1.0]
            t = f32(0.5)
        elif tc == 1:
            # Antipodal quaternions (dot < 0 -> negate w2)
            q1 = rand_quat(rng)
            q2 = [-v for v in q1]
            t = f32(0.35)
        elif tc == 2:
            # dot > 1.0 clamping
            q1 = [0.0, 0.0, 0.0, 1.2]
            q2 = [0.0, 0.0, 0.0, 1.2]
            t = f32(0.25)
        elif tc == 3:
            # dot < -1.0 clamping
            q1 = [0.0, 0.0, 0.0, 1.2]
            q2 = [0.0, 0.0, 0.0, -1.2]
            t = f32(0.75)
        else:
            q1 = rand_quat(rng)
            q2 = rand_quat(rng)
            if tc % 3 == 0:
                q2 = [-v for v in q2]
            t = f32(rng.uniform(0.0, 1.0))

        h.run_both(
            0x02a10870,
            x_in={0: out, 1: pq1, 2: pq2},
            s_in={0: t},
            mem_init={pq1: pack_f32s(*q1), pq2: pack_f32s(*q2)},
            check_ranges=[(out, 0x10)],
            stubs=stubs,
            label=f"0x02a10870#{tc}",
        )


def test_02f51670(h: Harness, rng: random.Random):
    """3. 0x02f51670: Phive skeleton bone SLERP/damping loop"""
    stubs = libm_stubs()
    for tc in range(40):
        self_p = HEAP_BASE + 0x1000
        bones_p = HEAP_BASE + 0x2000
        cfg_p = HEAP_BASE + 0x4000
        count = 0 if tc == 0 else rng.randint(1, 6)

        if tc == 1:
            dt_s, rate_s = f32(0.0), f32(1.0)
        elif tc == 2:
            dt_s, rate_s = f32(-0.5), f32(1.0)
        else:
            dt_s = f32(rng.uniform(0.05, 2.0))
            rate_s = f32(rng.uniform(0.2, 2.0))

        mem = {
            self_p + 0x70: pack_u32s(count),
            self_p + 0x78: pack_u64s(bones_p),
        }
        for b in range(count):
            bp = bones_p + b * 0x40
            cp = cfg_p + b * 0x140
            qt = rand_quat(rng)
            qc = qt[:] if (tc == 3 and b == 0) else rand_quat(rng)
            if tc == 4 and b == 0:
                qc = [0.0, 0.0, 0.0, 0.0]
            mem[bp + 0x00] = pack_f32s(*qt)
            mem[bp + 0x10] = pack_f32s(*qc)
            mem[bp + 0x38] = pack_u64s(cp)
            damp = f32(1.0) if (tc == 5 and b == 0) else f32(rng.uniform(0.05, 0.95))
            max_s = f32(rng.uniform(0.3, 3.0))
            min_s = f32(rng.uniform(0.0, max_s * 0.5))
            mem[cp + 0xd0] = pack_f32s(damp)
            mem[cp + 0xf0] = pack_f32s(max_s)
            mem[cp + 0x110] = pack_f32s(min_s)

        h.run_both(
            0x02f51670,
            x_in={0: self_p},
            s_in={0: dt_s, 1: rate_s},
            mem_init=mem,
            check_ranges=[(bones_p, max(1, count) * 0x40)],
            stubs=stubs,
            label=f"0x02f51670#{tc}",
        )


def test_02f59220(h: Harness, rng: random.Random):
    """4. 0x02f59220: Phive LookAt/Aim swing-twist decomposition"""
    stubs = libm_stubs()
    for tc in range(60):
        out_xy = HEAP_BASE + 0x1000
        out_tw = 0 if (tc % 5 == 0) else (HEAP_BASE + 0x1008)
        in_q = HEAP_BASE + 0x1020
        p_cur = HEAP_BASE + 0x1040
        p_ref = HEAP_BASE + 0x1060
        p_ax1 = HEAP_BASE + 0x1080
        p_ax2 = HEAP_BASE + 0x10a0

        if tc == 0:
            # Opposite vectors -> singularity early-out (returns 0)
            ref = [0.0, 0.0, 1.0]
            cur = [0.0, 0.0, -1.0]
        else:
            ref = rand_unit_vec3(rng)
            cur = rand_unit_vec3(rng)
        q = rand_quat(rng)
        ax1 = rand_unit_vec3(rng)
        ax2 = rand_unit_vec3(rng)

        mem = {
            out_xy: pack_u32s(0xDEADBEEF, 0xCAFEBABE, 0x12345678),
            in_q: pack_f32s(*q),
            p_cur: pack_f32s(*cur),
            p_ref: pack_f32s(*ref),
            p_ax1: pack_f32s(*ax1),
            p_ax2: pack_f32s(*ax2),
        }
        h.run_both(
            0x02f59220,
            x_in={0: out_xy, 1: out_tw, 2: in_q, 3: p_cur, 4: p_ref, 5: p_ax1, 6: p_ax2},
            s_in={},
            mem_init=mem,
            check_ranges=[(out_xy, 0x10)],
            stubs=stubs,
            check_w0=True,
            label=f"0x02f59220#{tc}",
        )


def test_02f4a330(h: Harness, rng: random.Random):
    """5. 0x02f4a330: Phive Aim-constraint wrapper (inlines 0x02a3bbb0 + 0x02f59220)"""
    stubs = libm_stubs()
    for tc in range(50):
        out_buf = HEAP_BASE + 0x1000
        mat_p = HEAP_BASE + 0x1040
        ref_p = HEAP_BASE + 0x1080
        ax1_p = HEAP_BASE + 0x10a0
        ax2_p = HEAP_BASE + 0x10c0

        if tc < 4:
            # Force all 4 branches of 0x02a3bbb0 (w/x/y/z dominant)
            qs = [
                [0.0, 0.0, 0.0, 1.0],
                [1.0, 0.0, 0.0, 0.0],
                [0.0, 1.0, 0.0, 0.0],
                [0.0, 0.0, 1.0, 0.0],
            ]
            q = qs[tc]
        else:
            q = rand_quat(rng)
        mat = quat_to_sead_mat34(q, rng.uniform(-5, 5), rng.uniform(-5, 5), rng.uniform(-5, 5))
        ref = [0.0, 0.0, 0.0] if tc == 4 else rand_unit_vec3(rng)
        ax1 = rand_unit_vec3(rng)
        ax2 = rand_unit_vec3(rng)

        mem = {
            out_buf: pack_u32s(0x11111111, 0x22222222, 0x33333333),
            mat_p: pack_f32s(*mat),
            ref_p: pack_f32s(*ref),
            ax1_p: pack_f32s(*ax1),
            ax2_p: pack_f32s(*ax2),
        }
        h.run_both(
            0x02f4a330,
            x_in={0: out_buf, 1: mat_p, 2: ref_p, 3: ax1_p, 4: ax2_p},
            s_in={},
            mem_init=mem,
            check_ranges=[(out_buf, 0x0c)],
            stubs=stubs,
            check_w0=True,
            label=f"0x02f4a330#{tc}",
        )


def test_02f2f640_and_02f2f4d0(h: Harness, rng: random.Random):
    """6 & 7. 0x02f2f640 (+0x02f2bb50) & 0x02f2f4d0 (+0x02f2bb40): Phive anim SafeString lookup"""
    # Read real SafeString vtable from GOT [0x042d0668] + 0x10
    ss_vtbl_got = struct.unpack_from("<Q", h.main_img_clean, 0x042d0668 - MAIN_BASE)[0]
    ss_vtbl = ss_vtbl_got + 0x10
    # Custom vtable to test slow-path virtual call too!
    custom_vtbl = HEAP_BASE + 0x8000
    custom_fn = STUB_BASE + 0x100

    for variant_idx, (fn_pc, thunk_pc, cnt_off, base_off) in enumerate([
        (0x02f2f640, 0x02f2bb50, 0x10, 0x12),
        (0x02f2f4d0, 0x02f2bb40, 0x08, 0x0a),
    ]):
        for tc in range(25):
            wrapper = HEAP_BASE + 0x1000
            self_p = HEAP_BASE + 0x1100
            hdr_p = HEAP_BASE + 0x1200
            res_p = HEAP_BASE + 0x2000
            str_tbl = HEAP_BASE + 0x2400
            q_ss = HEAP_BASE + 0x3000
            q_buf = HEAP_BASE + 0x3100

            names = [
                b"Root\0", b"Spine_01\0", b"Head_Attach\0",
                b"Cloth_Hem_L\0", b"Cloth_Hem_R\0", b"A\0", b"AB\0", b"ABC\0",
                b"LongAnimTrackName_0123456789\0",
            ]
            count = 0 if tc == 0 else rng.randint(1, len(names))
            base_idx = rng.randint(0, 4)

            mem = {
                wrapper + 0x10: pack_u64s(self_p),
                self_p + 0x08: pack_u64s(res_p),
                self_p + 0x20: pack_u64s(hdr_p),
                res_p + 0x24: struct.pack("<i", str_tbl - res_p),
                hdr_p + cnt_off: struct.pack("<H", count),
                hdr_p + base_off: struct.pack("<H", base_idx),
            }

            str_cur = 0
            str_addrs = []
            for i in range(count):
                s = names[i % len(names)]
                mem[str_tbl + str_cur] = s
                str_addrs.append(str_tbl + str_cur)
                ent_addr = hdr_p + 0x30 + ((base_idx + i) << 2)
                # Pack high tag byte to verify & 0x00ffffff mask
                mem[ent_addr] = pack_u32s((0xAB << 24) | str_cur)
                str_cur += len(s)

            # Query string: exact pointer match, content match, or miss
            if count > 0 and tc % 4 == 1:
                # Same pointer fast path
                q_ptr = str_addrs[rng.randrange(count)]
            elif count > 0 and tc % 4 != 2:
                target_name = names[rng.randrange(count) % len(names)]
                mem[q_buf] = target_name
                q_ptr = q_buf
            else:
                mem[q_buf] = b"NonExistent_Track_XYZ\0"
                q_ptr = q_buf

            use_custom = (tc == 24)
            stubs = {}
            if use_custom:
                mem[custom_vtbl + 0x18] = pack_u64s(custom_fn)
                mem[q_ss + 0x00] = pack_u64s(custom_vtbl)
                mem[q_ss + 0x08] = pack_u64s(q_ptr)
                def _custom_term(ctx, addr):
                    ctx.log.append(("term", ctx.get_x(0)))
                stubs[custom_fn] = _custom_term
            else:
                mem[q_ss + 0x00] = pack_u64s(ss_vtbl)
                mem[q_ss + 0x08] = pack_u64s(q_ptr)

            use_thunk = (tc % 2 == 1)
            pc = thunk_pc if use_thunk else fn_pc
            x0 = wrapper if use_thunk else self_p
            h.run_both(
                pc,
                x_in={0: x0, 1: q_ss},
                s_in={},
                mem_init=mem,
                check_ranges=[],
                stubs=stubs,
                check_w0=True,
                label=f"0x{pc:08x}#{tc}",
            )


def test_02f46fa0(h: Harness, rng: random.Random):
    """8. 0x02f46fa0: Phive bone world-space point transform q*v*conj(q)+pos"""
    for tc in range(45):
        bone_p = HEAP_BASE + 0x1000
        out_p = HEAP_BASE + 0x1100
        in_p = out_p if (tc % 5 == 0) else (HEAP_BASE + 0x1200)
        q = [0.0, 0.0, 0.0, 1.0] if tc == 0 else rand_quat(rng)
        pos = [f32(rng.uniform(-100, 100)) for _ in range(3)]
        vin = [f32(rng.uniform(-20, 20)) for _ in range(3)]

        def _s_02f46bc0(ctx, _a):
            dst = ctx.get_x(0)
            ctx.log.append(("02f46bc0", ctx.get_x(1)))
            ctx.wr(dst, pack_f32s(*q, *pos))

        h.run_both(
            0x02f46fa0,
            x_in={0: bone_p, 1: out_p, 2: in_p},
            s_in={},
            mem_init={in_p: pack_f32s(*vin)},
            check_ranges=[(out_p, 0x0c)],
            stubs={0x02f46bc0: _s_02f46bc0},
            label=f"0x02f46fa0#{tc}",
        )


def test_02f57a20(h: Harness, rng: random.Random):
    """9. 0x02f57a20: Phive skeleton bone reset loop"""
    for tc in range(30):
        self_p = HEAP_BASE + 0x1000
        skel_p = HEAP_BASE + 0x2000
        bones_p = HEAP_BASE + 0x3000
        flags_p = HEAP_BASE + 0x4000
        cnt = 0 if tc == 0 else (-1 if tc == 1 else rng.randint(1, 10))
        arr_n = rng.randint(1, 12)
        flg_n = rng.randint(1, 12)

        mem = {
            self_p + 0x08: pack_u64s(skel_p),
            self_p + 0x10: pack_u32s(arr_n),
            self_p + 0x18: pack_u64s(bones_p),
            self_p + 0x30: pack_u32s(flg_n),
            self_p + 0x38: pack_u64s(flags_p),
            self_p + 0x40: b"\x01",
            skel_p + 0x08: struct.pack("<i", cnt),
            flags_p: b"\x99" * 32,
        }

        def _s_02f57270(ctx, _a):
            ctx.log.append(("02f57270", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            ctx.wr(ctx.get_x(1), pack_u32s(0x100 + ctx.get_x(2)))

        h.run_both(
            0x02f57a20,
            x_in={0: self_p},
            s_in={},
            mem_init=mem,
            check_ranges=[(self_p + 0x40, 1), (flags_p, 32), (bones_p, 0x1c * 12)],
            stubs={0x02f57270: _s_02f57270},
            label=f"0x02f57a20#{tc}",
        )


def test_0102e470(h: Harness, rng: random.Random):
    """9. 0x0102e470: grp Actor movement/velocity/heading step"""
    stubs = libm_stubs()
    for tc in range(50):
        self_p = HEAP_BASE + 0x1000
        owner_p = 0 if tc == 0 else (HEAP_BASE + 0x2000)
        obj60_p = 0 if tc == 1 else (HEAP_BASE + 0x3000)
        sub890_p = 0 if tc == 2 else (HEAP_BASE + 0x4000)

        mem = {self_p + 0x48: pack_u64s(owner_p)}
        if owner_p:
            mem[owner_p + 0x60] = pack_u64s(obj60_p)
        if obj60_p:
            mem[obj60_p + 0x890] = pack_u64s(sub890_p)
        if sub890_p:
            if tc == 3:
                # f_a6 == 0 -> early skip!
                mem[sub890_p + 0xa6] = b"\x00"
                mem[sub890_p + 0xac] = b"\x00"
            elif tc == 4:
                # f_a6 != 0, f_ac != 0 -> early skip!
                mem[sub890_p + 0xa6] = b"\x01"
                mem[sub890_p + 0xac] = b"\x01"
            else:
                # proceed
                mem[sub890_p + 0xa6] = b"\x01"
                mem[sub890_p + 0xac] = b"\x00"

        if tc == 5:
            # Zero displacement -> default angle path
            pos = [10.0, 2.0, -5.0]
            prev = [10.0, 2.0, -5.0]
            a_prev, a_cur = 0x12345678, 0x12345678
        else:
            pos = [f32(rng.uniform(-100, 100)) for _ in range(3)]
            prev = [f32(rng.uniform(-100, 100)) for _ in range(3)]
            if tc == 6:
                a_prev, a_cur = 0x00000010, 0xFFFFFFF0  # wrap-around across 0
            elif tc == 7:
                a_prev, a_cur = 0xFFFFFFF0, 0x00000010  # wrap-around other way
            elif tc == 8:
                a_prev, a_cur = 0x00000000, 0x80000000  # exact 180 deg
            else:
                a_prev = rng.getrandbits(32)
                a_cur = rng.getrandbits(32)

        mem[self_p + 0x278] = pack_f32s(*pos)
        mem[self_p + 0x284] = pack_f32s(*prev)
        mem[self_p + 0x2ac] = pack_u32s(a_prev)
        mem[self_p + 0x2b4] = pack_u32s(a_cur)
        mem[self_p + 0x2cc] = pack_u32s(0xAAAAAAAA)

        h.run_both(
            0x0102e470,
            x_in={0: self_p},
            s_in={},
            mem_init=mem,
            check_ranges=[(self_p + 0x270, 0x80)],
            stubs=stubs,
            label=f"0x0102e470#{tc}",
        )


def test_017d8270(h: Harness, rng: random.Random):
    """12. 0x017d8270: grp Player/NPC ground-aligned attach matrix solver"""
    for tc in range(45):
        self_p = HEAP_BASE + 0x1000
        mdl_p = HEAP_BASE + 0x2000
        arr38_p = HEAP_BASE + 0x2400
        holder_p = HEAP_BASE + 0x2500
        obj_p = HEAP_BASE + 0x2600
        vtbl_p = HEAP_BASE + 0x2700
        name_tbl = HEAP_BASE + 0x2800
        out_mat = HEAP_BASE + 0x3000
        fn70 = STUB_BASE + 0x300

        slot_idx = 0x14 if tc == 0 else rng.randint(0, 0x13)
        mem = {
            out_mat: b"\xAA" * 0x30,
            self_p + 0x8a8: pack_u64s(0 if tc == 1 else mdl_p),
            mdl_p + 0x38: pack_u64s(arr38_p),
            arr38_p + 0x10: pack_u64s(holder_p),  # lo16 == 2
            holder_p: pack_u64s(obj_p),
            obj_p: pack_u64s(vtbl_p),
            vtbl_p + 0x70: pack_u64s(fn70),
        }

        if slot_idx <= 0x13:
            if tc == 1:
                cached = 0xFFFFFFFF  # invalid -> lookup -> mdl==0 -> return 0
            elif tc == 2:
                cached = 0xFFFFFFFF  # invalid -> lookup via 0x017cc070 + 0x02ab6ad0
            elif tc == 3:
                cached = 0xFFFF0002  # hi16 == -1 -> return 0
            else:
                cached = (3 << 16) | 2  # valid cached (hi16=3, lo16=2)
            mem[self_p + 0xbd0 + slot_idx * 4] = pack_u32s(cached)
            mem[name_tbl + slot_idx * 8] = pack_u64s(HEAP_BASE + 0x2900)

        q_bone = rand_quat(rng)
        bone_mat = quat_to_sead_mat34(
            q_bone,
            f32(rng.uniform(-50, 50)),
            f32(rng.uniform(-10, 10)),
            f32(rng.uniform(-50, 50)),
        )
        ground_y = f32(rng.uniform(-5.0, 20.0))
        if tc == 4:
            # Downward normal (0, -1, 0) -> singularity path (s5 <= eps) -> identity normal rot!
            gnorm = [0.0, -1.0, 0.0]
        elif tc == 5:
            gnorm = [0.0, 1.0, 0.0]
        else:
            gnorm = rand_unit_vec3(rng)
            if gnorm[1] < -0.95:
                gnorm[1] = f32(abs(gnorm[1]))

        def _s_017cc070(ctx, _a):
            ctx.log.append(("017cc070",))
            ctx.set_x(0, name_tbl)

        def _s_02ab6ad0(ctx, _a):
            ctx.log.append(("02ab6ad0", ctx.get_x(0)))
            ctx.set_x(0, (5 << 16) | 2)

        def _s_fn70(ctx, _a):
            ctx.log.append(("fn70", ctx.get_x(0), ctx.get_x(2)))
            ctx.wr(ctx.get_x(1), pack_f32s(*bone_mat))

        def _s_017bccf0(ctx, _a):
            pos_bits = struct.unpack("<3I", ctx.rd(ctx.get_x(0), 12))
            ctx.log.append(("017bccf0", pos_bits, ctx.get_x(1), ctx.get_x(2), f32_bits(ctx.get_s(0))))
            ctx.set_s(0, ground_y)

        def _s_017bd5d0(ctx, _a):
            pos_bits = struct.unpack("<3I", ctx.rd(ctx.get_x(0), 12))
            ctx.log.append(("017bd5d0", pos_bits))
            ctx.set_s(0, gnorm[0])
            ctx.set_s(1, gnorm[1])
            ctx.set_s(2, gnorm[2])

        stubs = libm_stubs()
        stubs.update({
            0x017cc070: _s_017cc070,
            0x02ab6ad0: _s_02ab6ad0,
            fn70: _s_fn70,
            0x017bccf0: _s_017bccf0,
            0x017bd5d0: _s_017bd5d0,
        })

        h.run_both(
            0x017d8270,
            x_in={0: self_p, 1: slot_idx, 2: out_mat},
            s_in={},
            mem_init=mem,
            check_ranges=[(out_mat, 0x30)],
            stubs=stubs,
            check_w0=True,
            label=f"0x017d8270#{tc}",
        )


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert main_nso.exists(), f"Missing main NSO at {main_nso}"

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        n = lib.test_t25_count()
        pcs = [lib.test_t25_pc(i) for i in range(n)]
        expected = [
            0x03085a30, 0x02a10870, 0x02f51670, 0x02f59220, 0x02f4a330,
            0x02f2f640, 0x02f2bb50, 0x02f2f4d0, 0x02f2bb40,
            0x02f46fa0, 0x02f57a20, 0x0102e470, 0x017d8270,
        ]
        assert pcs == expected, f"Registered PCs mismatch: {[hex(x) for x in pcs]}"
        print(f"Registered {n} entry points: {[hex(x) for x in pcs]}")

        h = Harness(main_nso, lib)
        rng = random.Random(20261201)

        suites = [
            ("0x03085a30 (hclCollider::setTransformAndVelocity)", test_03085a30),
            ("0x02a10870 (sead::Quatf::slerpTo)", test_02a10870),
            ("0x02f51670 (Phive bone SLERP/damping loop)", test_02f51670),
            ("0x02f59220 (Phive aim swing-twist)", test_02f59220),
            ("0x02f4a330 (Phive aim-constraint wrapper)", test_02f4a330),
            ("0x02f2f640/02f2bb50 & 0x02f2f4d0/02f2bb40 (Phive SafeString lookup)", test_02f2f640_and_02f2f4d0),
            ("0x02f46fa0 (Phive bone world-space point transform)", test_02f46fa0),
            ("0x02f57a20 (Phive skeleton bone reset loop)", test_02f57a20),
            ("0x0102e470 (grp actor move/vel/heading step)", test_0102e470),
            ("0x017d8270 (grp ground-aligned attach matrix)", test_017d8270),
        ]
        for name, fn in suites:
            before = h.passed
            fn(h, rng)
            print(f"  [PASS] {name}: {h.passed - before} cases (0-ULP bit-exact)")

        print(f"\nALL {h.passed} UNICORN ARM64 DIFFERENTIAL TESTS PASSED 100% (0-ULP)!")


if __name__ == "__main__":
    main()
