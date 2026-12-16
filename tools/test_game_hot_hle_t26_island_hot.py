#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t26_island_hot.c (20 primary + 6 thunks + 7 subclass wrappers = 33 PCs):

  Cluster A — Micro-Leaves & Camera/World Hot Helpers:
    1.  0x02c3b850: Global singleton getter A (4i, pure leaf)
    2.  0x02c49140: Global singleton getter B (4i, pure leaf)
    3.  0x0152c9e0: FieldPos iterator ptr +0x10 (2i, pure leaf)
    4.  0x01660e60: Constant true predicate (2i, pure leaf)
    5.  0x02afa1c0: Draw-sort key comparator (6i, pure leaf)
    6.  0x02b25fb0: gsys::Light::calcFadeFactor (12i, pure leaf)
    7.  0x0101adc0: FieldObj::ShapeBase::dtor (13i, pure leaf)
    8.  0x02c75760: sead::Camera::updateMatrix snapshot (37i)

  Cluster B — Island Actor / P1 / Event / Allocator Workhorses:
    9.  0x01885950: FieldActor/Critter::calcPhase1State (54i)
        + 6 standalone thunks: 0x01895560, 0x01897150, 0x0189b800,
                               0x018a3350, 0x018be3b0, 0x018c5f30
        + 7 subclass wrappers: 0x01891210, 0x018988d0, 0x018a7d40, 0x018b33c0,
                               0x018b8600, 0x018c0410, 0x018c3200
   10.  0x01793d00: WorldMgr::dispatchListeners (57i)
   11.  0x0176c880: EventMgr::notifyList (58i)
   12.  0x017c24a0: Actor::checkPlayerFieldDist (61i)
   13.  0x02f94330: hkThreadMemory::deallocate (70i)
   14.  0x01071570: XLinkComponent::calcPhase2 (80i)
   15.  0x01c8e460: Npc::checkLookTarget (112i)

  Cluster C — Heavy Island Terrain / FieldCol / gsys Render & Skeletal Workhorses:
   16.  0x02b001d0: gsys::ModelScene::setupViewUniforms (162i)
   17.  0x01176b10: FieldCol::queryQuadTwoTris (182i)
   18.  0x02b50b30: gsys::ShadowMap::buildViewUBO (198i)
   19.  0x02abd170: gsys::ModelAnimation::calcSkeletalBlend (292i)
   20.  0x0115eb20: FieldCol::solveWallSlide (474i)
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
#include "game_hot_hle_t26_island_hot.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t26_count(void) {
    uint32_t n = 0;
    game_hot_hle_t26_island_hot_entries(&n);
    return n;
}

uint32_t test_t26_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t26_island_hot_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t26_island_hot_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t26_island_hot_test.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t26_island_hot.c"),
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
    lib.test_t26_count.restype = ctypes.c_uint32
    lib.test_t26_pc.argtypes = [ctypes.c_uint32]
    lib.test_t26_pc.restype = ctypes.c_uint32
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


def f32_bits(v: float) -> int:
    return struct.unpack("<I", struct.pack("<f", v))[0]


def bits_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


def u16(v: int) -> bytes:
    return struct.pack("<H", v & 0xFFFF)


def u32(v: int) -> bytes:
    return struct.pack("<I", v & 0xFFFFFFFF)


def u64(v: int) -> bytes:
    return struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF)


def f32p(v: float) -> bytes:
    return struct.pack("<f", v)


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
        x_in: dict[int, int] = None,
        s_in: dict[int, float] = None,
        s_bits_in: dict[int, int] = None,
        mem_init: dict[int, bytes] = None,
        stack_args: bytes = b"",
        check_ranges: list[tuple[int, int]] = None,
        stubs: dict[int, callable] = None,
        check_x0: bool = False,
        check_x0_w: bool = False,
        check_s0: bool = False,
        label: str = "",
    ):
        x_in = x_in or {}
        s_in = s_in or {}
        s_bits_in = s_bits_in or {}
        mem_init = mem_init or {}
        check_ranges = check_ranges or []
        stubs = stubs or {}

        sp_init = STACK_BASE + STACK_SIZE - 0x4000
        if stack_args:
            mem_init = dict(mem_init)
            mem_init[sp_init] = stack_args

        main_patches = []
        for addr, data in mem_init.items():
            if MAIN_BASE <= addr < MAIN_BASE + self.main_img_size:
                off = addr - MAIN_BASE
                main_patches.append((addr, bytes(self.main_img_clean[off:off + len(data)])))

        max_heap = HEAP_BASE + 0x20000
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

        def uc_get_x(r):
            return self.mu.reg_read(UC_XREGS[r])

        def uc_set_x(r, v):
            self.mu.reg_write(UC_XREGS[r], v & 0xFFFFFFFFFFFFFFFF)

        def uc_get_s_bits(r):
            return self.mu.reg_read(UC_QREGS[r]) & 0xFFFFFFFF

        def uc_set_s_bits(r, u):
            self.mu.reg_write(UC_QREGS[r], u & 0xFFFFFFFF)

        def uc_get_s(r):
            return bits_f32(uc_get_s_bits(r))

        def uc_set_s(r, val):
            uc_set_s_bits(r, f32_bits(val))

        def uc_get_sp():
            return self.mu.reg_read(UC_ARM64_REG_SP)

        def uc_rd(a, sz):
            return bytes(self.mu.mem_read(a, sz))

        def uc_wr(a, b):
            self.mu.mem_write(a, b)

        uc_ctx = StubCtx(uc_get_x, uc_set_x, uc_get_s, uc_set_s, uc_get_s_bits, uc_set_s_bits,
                         uc_get_sp, uc_rd, uc_wr, uc_log)

        hooks = []
        for s_addr, s_fn in stubs.items():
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
            if r in s_bits_in:
                self.mu.reg_write(UC_QREGS[r], s_bits_in[r] & 0xFFFFFFFF)
            else:
                self.mu.reg_write(UC_QREGS[r], f32_bits(s_in.get(r, 0.0)))
        for idx, reg in enumerate(UC_CALLEE_SAVED):
            self.mu.reg_write(reg, callee_x_sentinels[idx])
        for idx, reg in enumerate(UC_V_CALLEE):
            self.mu.reg_write(reg, callee_v_sentinels[idx])
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)

        try:
            self.mu.emu_start(pc, RET_LR, timeout=5_000_000, count=200_000)
        finally:
            for h in hooks:
                self.mu.hook_del(h)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_s0_bits = self.mu.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF
        uc_sp = self.mu.reg_read(UC_ARM64_REG_SP)
        uc_mem = [(a, sz, bytes(self.mu.mem_read(a, sz))) for a, sz in check_ranges]

        for addr, orig in main_patches:
            self.mu.mem_write(addr, orig)

        # ---- 2. Host C HLE ----
        arena_ptr = ctypes.addressof(self.arena)
        ctypes.memset(arena_ptr + HEAP_BASE, 0, zero_len)
        ctypes.memset(arena_ptr + STACK_BASE, 0, STACK_SIZE)
        for addr, data in mem_init.items():
            ctypes.memmove(arena_ptr + addr, data, len(data))

        c_log = []
        cpu = Cpu()
        cpu.mem = arena_ptr
        cpu.sp = sp_init
        for r in range(9):
            cpu.x[r] = x_in.get(r, 0) & 0xFFFFFFFFFFFFFFFF
        for r in range(4):
            bits = s_bits_in[r] if r in s_bits_in else f32_bits(s_in.get(r, 0.0))
            b4 = struct.pack("<I", bits & 0xFFFFFFFF)
            for k in range(4):
                cpu.v[r].b[k] = b4[k]
        for idx in range(11):
            cpu.x[19 + idx] = callee_x_sentinels[idx]
        cpu.x[30] = RET_LR
        for idx in range(8):
            b16 = callee_v_sentinels[idx].to_bytes(16, "little")
            for k in range(16):
                cpu.v[8 + idx].b[k] = b16[k]

        def c_callback(cp, target):
            c_ref = cp.contents
            fn = stubs.get(target)
            if fn is None:
                raise RuntimeError(f"Unstubbed C guest_call to 0x{target:08x} in {label}")

            def c_get_x(r):
                return int(c_ref.x[r])

            def c_set_x(r, v):
                c_ref.x[r] = v & 0xFFFFFFFFFFFFFFFF

            def c_get_s_bits(r):
                return struct.unpack("<I", bytes(c_ref.v[r].b[:4]))[0]

            def c_set_s_bits(r, u):
                b4 = struct.pack("<I", u & 0xFFFFFFFF)
                for k in range(4):
                    c_ref.v[r].b[k] = b4[k]
                for k in range(4, 16):
                    c_ref.v[r].b[k] = 0

            def c_get_s(r):
                return bits_f32(c_get_s_bits(r))

            def c_set_s(r, val):
                c_set_s_bits(r, f32_bits(val))

            def c_get_sp():
                return int(c_ref.sp)

            def c_rd(a, sz):
                return ctypes.string_at(arena_ptr + a, sz)

            def c_wr(a, b):
                ctypes.memmove(arena_ptr + a, b, len(b))

            fn(StubCtx(c_get_x, c_set_x, c_get_s, c_set_s, c_get_s_bits, c_set_s_bits,
                       c_get_sp, c_rd, c_wr, c_log), target)

        self._cb_ref = GUEST_CALL_CB(c_callback)
        self.lib.test_set_guest_callback(self._cb_ref)

        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"PC 0x{pc:08x} not registered in t26 table!"

        c_x0 = int(cpu.x[0])
        c_s0_bits = struct.unpack("<I", bytes(cpu.v[0].b[:4]))[0]
        c_sp = int(cpu.sp)
        c_mem = [(a, sz, ctypes.string_at(arena_ptr + a, sz)) for a, sz in check_ranges]

        for addr, orig in main_patches:
            ctypes.memmove(arena_ptr + addr, orig, len(orig))

        # ---- 3. Bit-exact assertions ----
        assert c_sp == sp_init and uc_sp == sp_init, (
            f"[{label}] SP mismatch: uc=0x{uc_sp:x} c=0x{c_sp:x} init=0x{sp_init:x}"
        )
        for idx in range(11):
            assert int(cpu.x[19 + idx]) == callee_x_sentinels[idx], (
                f"[{label}] C clobbered callee-saved x{19 + idx}"
            )
        assert int(cpu.x[30]) == RET_LR, f"[{label}] C clobbered x30"
        for idx in range(8):
            got_v = int.from_bytes(bytes(cpu.v[8 + idx].b), "little")
            assert got_v == callee_v_sentinels[idx], f"[{label}] C clobbered v{8 + idx}"

        if check_x0:
            assert c_x0 == uc_x0, f"[{label}] x0 mismatch: uc=0x{uc_x0:016x} c=0x{c_x0:016x}"
        if check_x0_w:
            assert (c_x0 & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), (
                f"[{label}] w0 mismatch: uc=0x{uc_x0 & 0xFFFFFFFF:08x} c=0x{c_x0 & 0xFFFFFFFF:08x}"
            )
        if check_s0:
            assert c_s0_bits == uc_s0_bits, (
                f"[{label}] s0 0-ULP mismatch: uc=0x{uc_s0_bits:08x} ({bits_f32(uc_s0_bits)}) "
                f"c=0x{c_s0_bits:08x} ({bits_f32(c_s0_bits)})"
            )

        assert c_log == uc_log, f"[{label}] call trace mismatch:\n  uc={uc_log}\n  c ={c_log}"

        for (a, sz, um), (_, _, cm) in zip(uc_mem, c_mem):
            if um != cm:
                for off in range(sz):
                    if um[off] != cm[off]:
                        raise AssertionError(
                            f"[{label}] mem mismatch at 0x{a + off:08x} (off +0x{off:x}): "
                            f"uc=0x{um[off]:02x} c=0x{cm[off]:02x}"
                        )
        self.passed += 1


# ============================================================================
# Shared PLT / libc stubs
# ============================================================================

def stub_memcpy_silent(ctx: StubCtx, _pc: int):
    dst, src, n = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
    ctx.wr(dst, ctx.rd(src, n))


def stub_sqrtf(ctx: StubCtx, _pc: int):
    val = ctx.get_s(0)
    ub = ctx.get_s_bits(0)
    ctx.log.append(("sqrtf", ub))
    if (ub & 0x7FFFFFFF) > 0x7F800000:
        ctx.set_s_bits(0, ub | 0x00400000)
    elif val < 0.0:
        ctx.set_s_bits(0, 0x7FC00000)
    elif (ub & 0x7FFFFFFF) == 0:
        ctx.set_s_bits(0, ub)
    else:
        ctx.set_s(0, math.sqrt(val))


def stub_sinf(ctx: StubCtx, _pc: int):
    val = ctx.get_s(0)
    ctx.log.append(("sinf", ctx.get_s_bits(0)))
    ctx.set_s(0, math.sin(val))


def stub_cosf(ctx: StubCtx, _pc: int):
    val = ctx.get_s(0)
    ctx.log.append(("cosf", ctx.get_s_bits(0)))
    ctx.set_s(0, math.cos(val))


# ============================================================================
# Per-function test suites (>= 10 vectors each)
# ============================================================================

def test_02c3b850(h: Harness):
    """1. 0x02c3b850: Global singleton getter A (4 insns)."""
    slot = HEAP_BASE + 0x100
    vals = [0, 1, 0x06401234, 0xFFFFFFFF, 0x123456789ABCDEF0, 0x8000000000000000,
            0x01000000, 0x042D0F60, 0xDEADBEEFCAFEBABE, 0x7FFFFFFFFFFFFFFF]
    for i, v in enumerate(vals):
        h.run_both(
            0x02c3b850,
            mem_init={0x042d0f60: u64(slot), slot: u64(v)},
            check_x0=True,
            label=f"02c3b850_{i}",
        )


def test_02c49140(h: Harness):
    """2. 0x02c49140: Global singleton getter B (4 insns)."""
    slot = HEAP_BASE + 0x180
    vals = [0, 42, 0x06409999, 0xFFFFFFFE, 0xFEDCBA9876543210, 0x80000000,
            0x02C49140, 0x042D3C98, 0x0123456789ABCDEF, 0xFFFFFFFFFFFFFFFF]
    for i, v in enumerate(vals):
        h.run_both(
            0x02c49140,
            mem_init={0x042d3c98: u64(slot), slot: u64(v)},
            check_x0=True,
            label=f"02c49140_{i}",
        )


def test_0152c9e0(h: Harness):
    """3. 0x0152c9e0: FieldPos iterator ptr +0x10 (2 insns)."""
    vals = [0, 0x10, 0x06400000, 0x0640FFF0, 0xFFFFFFF0, 0xFFFFFFFF,
            0x100000000, 0x7FFFFFFFFFFFFFF0, 0xFFFFFFFFFFFFFFF0, 0xFFFFFFFFFFFFFFFC]
    for i, v in enumerate(vals):
        h.run_both(0x0152c9e0, x_in={0: v}, check_x0=True, label=f"0152c9e0_{i}")


def test_01660e60(h: Harness):
    """4. 0x01660e60: Constant true predicate (2 insns)."""
    vals = [0, 1, 2, 0xFF, 0x12345678, 0xFFFFFFFF, 0x06400000,
            0x8000000000000000, 0xFFFFFFFFFFFFFFFF, 0xDEADBEEF]
    for i, v in enumerate(vals):
        h.run_both(0x01660e60, x_in={0: v, 1: v ^ 0x55}, check_x0=True, label=f"01660e60_{i}")


def test_02afa1c0(h: Harness):
    """5. 0x02afa1c0: Draw-sort key comparator (6 insns)."""
    p0_ref, p1_ref = HEAP_BASE + 0x100, HEAP_BASE + 0x108
    obj0, obj1 = HEAP_BASE + 0x200, HEAP_BASE + 0x400
    pairs = [
        (0, 0), (0, 1), (1, 0), (100, 200), (200, 100),
        (0xFFFF, 0), (0, 0xFFFF), (0x7FFF, 0x8000), (0x8000, 0x7FFF),
        (0x1234, 0x1234), (0xABCD, 0x0012), (0x0001, 0xFFFF),
    ]
    for i, (k0, k1) in enumerate(pairs):
        h.run_both(
            0x02afa1c0,
            x_in={0: p0_ref, 1: p1_ref},
            mem_init={
                p0_ref: u64(obj0), p1_ref: u64(obj1),
                obj0 + 0xb4: u16(k0), obj1 + 0xb4: u16(k1),
            },
            check_x0=True,
            label=f"02afa1c0_{i}",
        )


def test_02b25fb0(h: Harness):
    """6. 0x02b25fb0: gsys::Light::calcFadeFactor (12 insns, NaN / -0.0 / Inf / clamp)."""
    obj = HEAP_BASE + 0x1000
    cases = [
        (f32_bits(0.5), f32_bits(0.5)),
        (f32_bits(-1.0), f32_bits(0.5)),
        (f32_bits(0.5), f32_bits(-2.0)),
        (f32_bits(2.5), f32_bits(3.0)),
        (f32_bits(0.0), f32_bits(1.0)),
        (0x80000000, f32_bits(0.5)),         # -0.0f * 0.5f -> -0.0f!
        (f32_bits(0.5), 0x80000000),         # 0.5f * -0.0f -> -0.0f!
        (0x80000000, 0x80000000),            # -0.0f * -0.0f -> +0.0f!
        (0x7FC00001, f32_bits(0.5)),         # qNaN payload
        (f32_bits(0.5), 0x7F800001),         # sNaN -> quieted!
        (0x7F800000, f32_bits(0.25)),        # +Inf -> clamped to 1.0 * 0.25
        (0xFF800000, f32_bits(0.25)),        # -Inf -> clamped to 0.0 * 0.25
        (0xFF800000, 0x7FC00000),            # 0.0 * NaN -> NaN
        (f32_bits(1e-20), f32_bits(0.999999)),
    ]
    for i, (b0, b3) in enumerate(cases):
        h.run_both(
            0x02b25fb0,
            x_in={0: obj},
            mem_init={obj + 0x4d8: u32(b0), obj + 0x59c: u32(b3)},
            check_s0=True,
            label=f"02b25fb0_{i}",
        )


def test_0101adc0(h: Harness):
    """7. 0x0101adc0: FieldObj::ShapeBase::dtor (13 insns, inlines 0x0101a400/ab10)."""
    for i in range(10):
        obj = HEAP_BASE + 0x100 + i * 0x40
        vt_sym = 0x04100000 + i * 0x100
        h.run_both(
            0x0101adc0,
            x_in={0: obj},
            mem_init={0x042d1408: u64(vt_sym), obj: u64(0xDEADBEEF)},
            check_ranges=[(obj, 8)],
            check_x0=True,
            label=f"0101adc0_{i}",
        )


def test_02c75760(h: Harness):
    """8. 0x02c75760: sead::Camera::updateMatrix snapshot (37 insns)."""
    cam = HEAP_BASE + 0x1000
    vt = HEAP_BASE + 0x3000
    fn38, fn40 = STUB_BASE + 0x100, STUB_BASE + 0x110
    rng = random.Random(2608)

    for i in range(12):
        f_bd8 = i % 2
        f_bd9 = (i >> 1) % 2
        mut_bd9 = (i >= 8)  # vcall38 toggles bd9!
        payload = bytes(rng.getrandbits(8) for _ in range(0xa0))

        def mk_fn38(do_mut):
            def _f(ctx, pc):
                ctx.log.append(("v38", ctx.get_x(0)))
                if do_mut:
                    ctx.wr(ctx.get_x(0) + 0xbd9, b"\x01")
            return _f

        def _fn40(ctx, pc):
            ctx.log.append(("v40", ctx.get_x(0)))

        h.run_both(
            0x02c75760,
            x_in={0: cam},
            mem_init={
                cam: u64(vt),
                cam + 8: payload,
                cam + 0xbd8: bytes([f_bd8, f_bd9]),
                vt + 0x38: u64(fn38),
                vt + 0x40: u64(fn40),
            },
            check_ranges=[(cam + 0xa8, 0xa0), (cam + 0xbd8, 2)],
            stubs={
                0x0320e430: stub_memcpy_silent,
                fn38: mk_fn38(mut_bd9),
                fn40: _fn40,
            },
            label=f"02c75760_{i}",
        )


def test_01885950_and_thunks(h: Harness):
    """9. 0x01885950 + ALL 6 standalone thunks (54 insns + 6x 1-insn b thunks)."""
    act = HEAP_BASE + 0x1000
    sub = HEAP_BASE + 0x2000
    vt = HEAP_BASE + 0x3000
    fn218 = STUB_BASE + 0x200

    # Test matrix covering every branch of 0x01885950
    scenarios = [
        # (ret_4e20_1, f432, sub_ptr, state, ret_4e00, ret_4e10, ret_4e20_2, f433, clear_sub_on_4e10)
        (1, 1, sub, 0, 0, 0, 0, 0, False),  # clear 3e4 + f432!=0 -> tail 018d9070
        (0, 1, sub, 0, 0, 0, 0, 0, False),  # no clear + f432!=0 -> tail 018d9070
        (0, 0, 0,   0, 0, 0, 0, 0, False),  # sub==0 -> tail 018d9070
        (1, 0, sub, 3, 0, 0, 0, 0, False),  # state==3, 4e00==0 -> ret
        (0, 0, sub, 3, 1, 0, 0, 0, False),  # state==3, 4e00==1, 4e10==0 -> ret
        (0, 0, sub, 3, 1, 1, 0, 0, False),  # state==3, 4e00==1, 4e10==1 -> tail 010295b0
        (0, 0, sub, 3, 1, 1, 0, 0, True),   # state==3, sub nulled during 4e10 -> ret
        (0, 0, sub, 2, 0, 0, 0, 0, False),  # state==2 (!=0, !=3) -> ret
        (0, 0, sub, 0, 0, 0, 0, 0, False),  # state==0, 4e20_2==0 -> tail 018d9070
        (0, 0, sub, 0, 0, 0, 1, 1, False),  # state==0, 4e20_2==1, f433==1 -> tail 018d9070
        (1, 0, sub, 0, 0, 0, 1, 0, False),  # state==0, 4e20_2==1, f433==0 -> 4e40 + v218 + tail 018d9070
        (0, 0, sub, 5, 0, 0, 0, 0, False),  # state==5 -> ret
    ]

    for i, sc in enumerate(scenarios):
        r4e20_1, f432, sp_val, state, r4e00, r4e10, r4e20_2, f433, null_on_4e10 = sc
        call_cnt = [0]

        def _s4e20(ctx, pc):
            idx = call_cnt[0]
            call_cnt[0] += 1
            ctx.log.append(("4e20", ctx.get_x(0)))
            ctx.set_x(0, r4e20_1 if idx == 0 else r4e20_2)

        def _s4e00(ctx, pc):
            ctx.log.append(("4e00", ctx.get_x(0)))
            ctx.set_x(0, r4e00)

        def _s4e10(ctx, pc):
            ctx.log.append(("4e10", ctx.get_x(0)))
            if null_on_4e10:
                ctx.wr(act + 0x3d0, u64(0))
            ctx.set_x(0, r4e10)

        def _s4e40(ctx, pc):
            ctx.log.append(("4e40", ctx.get_x(0)))
            ctx.set_x(0, 0x06405555)

        def _s218(ctx, pc):
            ctx.log.append(("v218", ctx.get_x(0), ctx.get_x(1)))

        def _stail_8d9070(ctx, pc):
            ctx.log.append(("tail_8d9070", ctx.get_x(0)))

        def _stail_0295b0(ctx, pc):
            ctx.log.append(("tail_0295b0", ctx.get_x(0)))

        mem = {
            act: u64(vt),
            act + 0x3d0: u64(sp_val),
            act + 0x3e4: u32(0x12345678),
            act + 0x432: bytes([f432, f433]),
            vt + 0x218: u64(fn218),
        }
        if sp_val:
            mem[sp_val + 0x2d0] = u32(state)

        # Reset call_cnt between Unicorn and C via wrapper? Wait: run_both calls stubs for UC then C!
        # Use state-free per-run counter by tracking len(ctx.log)!
        def _s4e20_stateless(ctx, pc, _r1=r4e20_1, _r2=r4e20_2):
            seen = sum(1 for e in ctx.log if e[0] == "4e20")
            ctx.log.append(("4e20", ctx.get_x(0)))
            ctx.set_x(0, _r1 if seen == 0 else _r2)

        h.run_both(
            0x01885950,
            x_in={0: act},
            mem_init=mem,
            check_ranges=[(act + 0x3e4, 4)],
            stubs={
                0x01954e20: _s4e20_stateless,
                0x01954e00: _s4e00,
                0x01954e10: _s4e10,
                0x01954e40: _s4e40,
                fn218: _s218,
                0x018d9070: _stail_8d9070,
                0x010295b0: _stail_0295b0,
            },
            label=f"01885950_{i}",
        )

    # Verify ALL 6 standalone 1-insn b thunks!
    thunks = [0x01895560, 0x01897150, 0x0189b800, 0x018a3350, 0x018be3b0, 0x018c5f30]
    for t_pc in thunks:
        def _s4e20(ctx, pc):
            ctx.log.append(("4e20", ctx.get_x(0)))
            ctx.set_x(0, 1)

        def _s4e40(ctx, pc):
            ctx.log.append(("4e40", ctx.get_x(0)))
            ctx.set_x(0, 0xCAFE)

        def _s218(ctx, pc):
            ctx.log.append(("v218", ctx.get_x(0), ctx.get_x(1)))

        def _stail(ctx, pc):
            ctx.log.append(("tail_8d9070", ctx.get_x(0)))

        h.run_both(
            t_pc,
            x_in={0: act},
            mem_init={
                act: u64(vt), act + 0x3d0: u64(sub), act + 0x3e4: u32(99),
                act + 0x432: b"\x00\x00", sub + 0x2d0: u32(0), vt + 0x218: u64(fn218),
            },
            check_ranges=[(act + 0x3e4, 4)],
            stubs={
                0x01954e20: _s4e20, 0x01954e40: _s4e40, fn218: _s218, 0x018d9070: _stail,
            },
            label=f"thunk_{t_pc:08x}",
        )


def test_01885950_subclass_wrappers(h: Harness):
    """9b-f. All 7 cold main_p2 FieldActor/Critter P1 subclass wrappers around 0x01885950."""
    act   = HEAP_BASE + 0x1000
    owner = HEAP_BASE + 0x2000
    pos_o = HEAP_BASE + 0x2400
    g_obj = HEAP_BASE + 0x3000
    fx_o  = HEAP_BASE + 0x3800
    child = HEAP_BASE + 0x3c00

    # --- 9b. 0x01891210, 0x018988d0, 0x018c0410 ---
    for w_pc in (0x01891210, 0x018988d0, 0x018c0410):
        for ci, (p3d8, r_chk) in enumerate([
            (0, 0),
            (0, 1),
            (child, 0),
            (child, 2),  # bit 0 clear -> skip tail-call!
            (child, 1),  # bit 0 set -> tail-call 0x01199370(child)
            (child, 3),  # bit 0 set -> tail-call 0x01199370(child)
        ]):
            def _s_base(ctx, pc):
                ctx.log.append(("01885950", ctx.get_x(0)))

            def _s_chk(ctx, pc, _r=r_chk):
                ctx.log.append(("019e0520", ctx.get_x(0)))
                ctx.set_x(0, _r)

            def _s_tail(ctx, pc):
                ctx.log.append(("01199370", ctx.get_x(0)))

            h.run_both(
                w_pc,
                x_in={0: act},
                mem_init={act + 0x3d8: u64(p3d8)},
                stubs={
                    0x01885950: _s_base,
                    0x019e0520: _s_chk,
                    0x01199370: _s_tail,
                },
                label=f"{w_pc:08x}_{ci}",
            )

    # --- 9c. 0x018b33c0 ---
    g_slot = HEAP_BASE + 0x4000
    for ci, (st4e8, g620, own_id) in enumerate([
        (0, 0, 0x11223344),
        (2, 0, 0x11223344),
        (3, 0, 0x11223344),
        (1, 0xAABBCCDD, 0x11223344),  # occupied -> state=3, g+0x620 unchanged
        (1, 0, 0x55667788),           # free -> claims g+0x620=own_id, state=2
        (1, 0, 0),                    # free, own_id=0 -> state=2
    ]):
        def _s_base(ctx, pc):
            ctx.log.append(("01885950", ctx.get_x(0)))

        h.run_both(
            0x018b33c0,
            x_in={0: act},
            mem_init={
                0x042d3eb8: u64(g_slot),
                g_slot: u64(g_obj),
                g_obj + 0x620: u32(g620),
                act + 0x48: u64(owner),
                act + 0x4e8: u32(st4e8),
                owner + 0x230: u32(own_id),
            },
            check_ranges=[(act + 0x4e8, 4), (g_obj + 0x620, 4)],
            stubs={0x01885950: _s_base},
            label=f"018b33c0_{ci}",
        )

    # --- 9d. 0x018b8600 ---
    fx_slot = HEAP_BASE + 0x4020
    for ci, (st280, f534_bits) in enumerate([
        (0, 0x3f800000),
        (3, 0x3f800000),
        (5, 0x3f800000),
        (6, 0x3f800000),
        (4, 0x3fc00000),  # 1.5f
        (7, 0x80000000),  # -0.0f
        (4, 0x7fc12345),  # qNaN payload preserved bit-exact!
        (7, 0x7f801234),  # sNaN payload preserved bit-exact!
    ]):
        def _s_base(ctx, pc):
            ctx.log.append(("01885950", ctx.get_x(0)))

        def _s_f588a0(ctx, pc):
            ctx.log.append(("01f588a0", ctx.get_x(0), ctx.get_x(1)))
            ctx.wr(ctx.get_x(0), u64(0xDEAD0000 | ctx.get_x(1)))

        def _s_4be580(ctx, pc):
            tag = struct.unpack("<Q", ctx.rd(ctx.get_x(2), 8))[0]
            ctx.log.append((
                "014be580",
                ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3),
                ctx.get_s_bits(0), tag,
            ))

        h.run_both(
            0x018b8600,
            x_in={0: act},
            mem_init={
                0x042d3e60: u64(fx_slot),
                fx_slot: u64(fx_o),
                act + 0x280: u32(st280),
                act + 0x300: u64(pos_o),
                act + 0x534: u32(f534_bits),
            },
            stubs={
                0x01885950: _s_base,
                0x01f588a0: _s_f588a0,
                0x014be580: _s_4be580,
            },
            label=f"018b8600_{ci}",
        )

    # --- 9e. 0x018c3200 ---
    for ci, (b4c8, r3240) in enumerate([
        (0, 0),
        (0, 1),
        (0, 2),     # bit 0 clear -> stores 0!
        (0, 3),     # bit 0 set -> stores 1!
        (1, 0),     # already nonzero -> skips 0x018c3240, stores 1
        (0x5a, 0),  # nonzero != 1 -> skips 0x018c3240, normalizes to 1
    ]):
        def _s_3240(ctx, pc, _r=r3240):
            ctx.log.append(("018c3240", ctx.get_x(0)))
            ctx.set_x(0, _r)

        def _s_base(ctx, pc):
            ctx.log.append(("tail_01885950", ctx.get_x(0)))

        h.run_both(
            0x018c3200,
            x_in={0: act},
            mem_init={act + 0x4c8: bytes([b4c8])},
            check_ranges=[(act + 0x4c8, 1)],
            stubs={
                0x018c3240: _s_3240,
                0x01885950: _s_base,
            },
            label=f"018c3200_{ci}",
        )

    # --- 9f. 0x018a7d40 ---
    # Uses real sead::Mathf::cSinCosTbl already in main NSO (pointed to by GOT 0x042d1428)!
    for ci, (st280, ang520, px, py, pz) in enumerate([
        (0, 0x00000000, 1.0, 2.0, 3.0),
        (3, 0x40000000, 1.0, 2.0, 3.0),
        (5, 0x80000000, 1.0, 2.0, 3.0),
        (4, 0x00000000, 10.5, -2.25, 33.75),
        (4, 0x00123456, -1.0, 0.0, 4.5),
        (4, 0x40000000, 0.0, 0.0, 0.0),
        (4, 0x7fffffff, 123.456, -78.9, 0.125),
        (7, 0x80000000, -0.0, 1.0, -0.0),
        (7, 0xc0abcdef, 5.5, 6.5, 7.5),
        (7, 0xffffffff, 99.0, -100.0, 0.0001),
        (4, 0x23456789, 1e-6, -1e6, 3.1415927),
        (7, 0xdeadbeef, -42.0, 0.5, 17.25),
    ]):
        def _s_base(ctx, pc):
            ctx.log.append(("01885950", ctx.get_x(0)))

        def _s_f588a0(ctx, pc):
            ctx.log.append(("01f588a0", ctx.get_x(0), ctx.get_x(1)))
            ctx.wr(ctx.get_x(0), u64(0xCAFE0000 | ctx.get_x(1)))

        def _s_4be590(ctx, pc):
            tag = struct.unpack("<Q", ctx.rd(ctx.get_x(2), 8))[0]
            mtx = struct.unpack("<12I", ctx.rd(ctx.get_x(3), 48))
            ctx.log.append((
                "014be590",
                ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3),
                ctx.get_s_bits(0), tag, mtx,
            ))

        h.run_both(
            0x018a7d40,
            x_in={0: act},
            mem_init={
                0x042d3e60: u64(fx_slot),
                fx_slot: u64(fx_o),
                act + 0x280: u32(st280),
                act + 0x300: u64(pos_o),
                act + 0x520: u32(ang520),
                pos_o + 0x278: f32p(px) + f32p(py) + f32p(pz),
            },
            stubs={
                0x01885950: _s_base,
                0x01f588a0: _s_f588a0,
                0x014be590: _s_4be590,
            },
            label=f"018a7d40_{ci}",
        )


def test_01793d00(h: Harness):
    """10. 0x01793d00: WorldMgr::dispatchListeners (57 insns, 32-slot loop + guard)."""
    mgr = HEAP_BASE + 0x1000
    guard = HEAP_BASE + 0x2000
    rtti = HEAP_BASE + 0x2010
    status_obj = HEAP_BASE + 0x2100
    vt_elem = HEAP_BASE + 0x2200
    fn_chk, fn_cb = STUB_BASE + 0x300, STUB_BASE + 0x310

    for case in range(10):
        mem = {
            0x042e7078: u64(guard),
            0x042e7080: u64(rtti),
            0x042e70a0: u64(0x04112200),
            guard: bytes([1 if case >= 3 else 0]),
            rtti: u64(0x11111111),
            vt_elem: u64(fn_chk),
            vt_elem + 0x78: u64(fn_cb),
            status_obj + 8: u32(4 if (case % 3 == 0) else 2),
        }
        # Populate subset of 32 slots
        for s in range(32):
            if (case == 0) or ((s + case) % 5 == 0):
                e_va = HEAP_BASE + 0x3000 + s * 0x20
                mem[mgr + 0x40 + s * 8] = u64(e_va)
                mem[e_va] = u64(vt_elem)
        use_null_status = (case == 2)
        acq_ret = 1 if (case != 1) else 0

        def _f_2f027b0(ctx, pc, _ns=use_null_status):
            ctx.log.append(("2f027b0",))
            ctx.set_x(0, 0 if _ns else status_obj)

        def _f_acq(ctx, pc, _r=acq_ret):
            ctx.log.append(("acq", ctx.get_x(0)))
            ctx.set_x(0, _r)

        def _f_rel(ctx, pc):
            ctx.log.append(("rel", ctx.get_x(0)))
            ctx.wr(ctx.get_x(0), b"\x01")

        def _f_chk(ctx, pc, _c=case):
            e = ctx.get_x(0)
            ctx.log.append(("chk", e, ctx.get_x(1)))
            ctx.set_x(0, 1 if (((e >> 5) + _c) & 1) else 0)

        def _f_cb(ctx, pc):
            ctx.log.append(("cb", ctx.get_x(0)))

        h.run_both(
            0x01793d00,
            x_in={0: mgr},
            mem_init=mem,
            check_ranges=[(guard, 1), (rtti, 8)],
            stubs={
                0x02f027b0: _f_2f027b0,
                0x0320e3e0: _f_acq,
                0x0320e3f0: _f_rel,
                fn_chk: _f_chk,
                fn_cb: _f_cb,
            },
            label=f"01793d00_{case}",
        )


def test_0176c880(h: Harness):
    """11. 0x0176c880: EventMgr::notifyList (58 insns, linked-list walk + guard)."""
    mgr = HEAP_BASE + 0x1000
    head = mgr + 0x10
    ev = HEAP_BASE + 0x1100
    guard = HEAP_BASE + 0x2000
    rtti = HEAP_BASE + 0x2010
    vt = HEAP_BASE + 0x2200
    fn_chk, fn_not = STUB_BASE + 0x400, STUB_BASE + 0x410

    cases = [
        (0, 0, 1, 1),  # ignored ev kind 0
        (5, 2, 1, 1),  # ignored ev kind 5
        (3, 0, 1, 1),  # empty list
        (6, 0, 1, 1),  # empty list
        (3, 1, 0, 1),  # uninit guard, acq=1, 1 node
        (6, 2, 0, 0),  # uninit guard, acq=0, 2 nodes
        (3, 4, 1, 1),  # init guard, 4 nodes (1 null obj)
        (6, 5, 1, 1),  # init guard, 5 nodes
        (3, 3, 0, 1),  # uninit guard + null first obj!
        (6, 6, 1, 1),  # 6 nodes alternating match
    ]
    for ci, (kind, n_nodes, g_init, acq_ret) in enumerate(cases):
        mem = {
            0x042e6ff8: u64(guard),
            0x042e7000: u64(rtti),
            0x042e7008: u64(0x04123400),
            guard: bytes([g_init]),
            rtti: u64(0x22222222),
            ev: u32(kind),
            vt: u64(fn_chk),
            vt + 0xf0: u64(fn_not),
        }
        if n_nodes == 0:
            mem[mgr + 0x18] = u64(head)
        else:
            nodes = [HEAP_BASE + 0x3000 + k * 0x20 for k in range(n_nodes)]
            mem[mgr + 0x18] = u64(nodes[0])
            for k, nd in enumerate(nodes):
                nxt = nodes[k + 1] if (k + 1 < n_nodes) else head
                mem[nd + 8] = u64(nxt)
                if (ci == 6 and k == 1) or (ci == 8 and k == 0):
                    mem[nd + 0x10] = u64(0)
                else:
                    obj = HEAP_BASE + 0x4000 + k * 0x20
                    mem[nd + 0x10] = u64(obj)
                    mem[obj] = u64(vt)

        def _acq(ctx, pc, _r=acq_ret):
            ctx.log.append(("acq", ctx.get_x(0)))
            ctx.set_x(0, _r)

        def _rel(ctx, pc):
            ctx.log.append(("rel", ctx.get_x(0)))
            ctx.wr(ctx.get_x(0), b"\x01")

        def _chk(ctx, pc, _ci=ci):
            ctx.log.append(("chk", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, 1 if (((ctx.get_x(0) >> 5) + _ci) & 1) else 0)

        def _not(ctx, pc):
            ctx.log.append(("notify", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))

        h.run_both(
            0x0176c880,
            x_in={0: mgr, 1: ev},
            mem_init=mem,
            check_ranges=[(guard, 1), (rtti, 8)],
            stubs={0x0320e3e0: _acq, 0x0320e3f0: _rel, fn_chk: _chk, fn_not: _not},
            label=f"0176c880_{ci}",
        )


def test_017c24a0(h: Harness):
    """12. 0x017c24a0: Actor::checkPlayerFieldDist (61 insns, dist <= 5.0 + NaN)."""
    pos = HEAP_BASE + 0x1000
    cases = [
        # (px, pz, ax, az, w1_skip, f59280_ret)
        (0.0, 0.0, 3.0, 4.0, 0, 1),           # dist == 5.0 -> 1
        (0.0, 0.0, 3.0, 4.0001, 0, 1),        # dist > 5.0 -> 0
        (10.0, 20.0, 11.0, 21.0, 0, 1),       # dist = sqrt(2) -> 1
        (10.0, 20.0, 100.0, 200.0, 1, 1),     # skip dist -> 1
        (0.0, 0.0, 0.0, 0.0, 0, 0),           # f59280 == 0 -> 0
        (0.0, 0.0, 0.0, 0.0, 1, 0),           # f59280 == 0 even if skip=1 -> 0
        (-2.5, -2.5, 1.0, 1.0, 0, 1),         # dist = 4.949 -> 1
        (-2.5, -2.5, 1.1, 1.1, 0, 1),         # dist = 5.091 -> 0
        (float("nan"), 0.0, 0.0, 0.0, 0, 1),  # NaN -> sqrtf fallback -> 0
        (0.0, float("inf"), 0.0, 0.0, 0, 1),  # +Inf -> 0
        (-0.0, -0.0, 0.0, 0.0, 0, 1),         # -0.0 -> 1
    ]
    for ci, (px, pz, ax, az, skip, ok_ret) in enumerate(cases):
        def _s_17bd740(ctx, pc, _px=px, _pz=pz):
            ctx.log.append(("17bd740",))
            ctx.set_s(0, _px)
            ctx.set_s(1, 0.0)
            ctx.set_s(2, _pz)

        def _s_152b280(ctx, pc):
            ctx.log.append(("152b280", ctx.get_x(1)))
            ctx.wr(ctx.get_x(0), u64(0x11223344))

        def _s_152b260(ctx, pc):
            ctx.log.append(("152b260",))
            ctx.wr(ctx.get_x(0), u64(0x55667788))

        def _s_1a13760(ctx, pc):
            ctx.log.append(("1a13760",))

        def _s_1a14d00(ctx, pc):
            ctx.log.append(("1a14d00", ctx.get_x(1)))
            ctx.set_x(0, 0x0640ABCD)

        def _s_1a13820(ctx, pc):
            ctx.log.append(("1a13820",))

        def _s_1f59280(ctx, pc, _r=ok_ret):
            ctx.log.append(("1f59280", ctx.get_x(0)))
            ctx.set_x(0, _r)

        h.run_both(
            0x017c24a0,
            x_in={0: pos, 1: skip},
            mem_init={pos: f32p(ax) + f32p(1.25) + f32p(az)},
            stubs={
                0x017bd740: _s_17bd740,
                0x0152b280: _s_152b280,
                0x0152b260: _s_152b260,
                0x01a13760: _s_1a13760,
                0x01a14d00: _s_1a14d00,
                0x01a13820: _s_1a13820,
                0x01f59280: _s_1f59280,
                0x0320e570: stub_sqrtf,
            },
            check_x0=True,
            label=f"017c24a0_{ci}",
        )


def test_02f94330(h: Harness):
    """13. 0x02f94330: hkThreadMemory::deallocate (70 insns)."""
    tm = HEAP_BASE + 0x1000
    mgr = HEAP_BASE + 0x3000
    vt = HEAP_BASE + 0x3100
    tbl_small = HEAP_BASE + 0x3200
    tbl_large = HEAP_BASE + 0x3300
    tbl_sz = HEAP_BASE + 0x3400
    fn_free_big, fn_flush = STUB_BASE + 0x500, STUB_BASE + 0x510

    small_bytes = bytes((i % 8) for i in range(0x30))
    large_words = b"".join(u32(8 + (i % 6)) for i in range(0x20))
    sz_words = b"".join(u32(16 * (i + 1)) for i in range(16))

    cases = [
        (0, 0x20, 0),            # null ptr -> no-op
        (0x06408000, 0x2001, 0), # > 0x2000 -> tail vtable+0x18
        (0x06408010, 0x10000, 0),# huge -> tail vtable+0x18
        (0x06408020, 0, 0),      # size 0 -> small tbl[0]
        (0x06408030, 0x10, 0),   # small cnt=0
        (0x06408040, 0x280, 7),  # boundary 0x280, cnt=7 (still <=7!)
        (0x06408050, 0x280, 8),  # boundary 0x280, cnt=8 -> FLUSH!
        (0x06408060, 0x281, 3),  # large tbl (> 0x280), cnt=3
        (0x06408070, 0x2000, 7), # boundary 0x2000, cnt=7
        (0x06408080, 0x2000, 8), # boundary 0x2000, cnt=8 -> FLUSH!
        (0x06408090, 0x500, 9),  # cnt=9 -> FLUSH!
    ]
    for ci, (ptr, sz, init_cnt) in enumerate(cases):
        mem = {
            0x0432a100: u64(tbl_small),
            0x0432a108: u64(tbl_large),
            0x0432a0f8: u64(tbl_sz),
            tbl_small: small_bytes,
            tbl_large: large_words,
            tbl_sz: sz_words,
            tm + 8: u64(mgr),
            mgr: u64(vt),
            vt + 0x18: u64(fn_free_big),
            vt + 0x30: u64(fn_flush),
        }
        # Pre-populate all 16 cache rows
        for r in range(16):
            rb = tm + r * 0x48
            for k in range(8):
                mem[rb + 0x18 + k * 8] = u64(0x06500000 + r * 0x100 + k * 8)
            mem[rb + 0x58] = u32(init_cnt)

        def _fbig(ctx, pc):
            ctx.log.append(("free_big", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))

        def _fflush(ctx, pc):
            ctx.log.append(("flush", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))

        h.run_both(
            0x02f94330,
            x_in={0: tm, 1: ptr, 2: sz},
            mem_init=mem,
            check_ranges=[(tm, 16 * 0x48 + 0x60)],
            stubs={
                fn_free_big: _fbig,
                fn_flush: _fflush,
                0x0320e430: stub_memcpy_silent,
            },
            label=f"02f94330_{ci}",
        )


def test_01071570(h: Harness):
    """14. 0x01071570: XLinkComponent::calcPhase2 (80 insns, Euler Mtx34 + tail v120)."""
    comp = HEAP_BASE + 0x1000
    owner = HEAP_BASE + 0x1400
    body = HEAP_BASE + 0x1800
    vt = HEAP_BASE + 0x2000
    fn120 = STUB_BASE + 0x600

    cases = [
        (False, 0, 0, 0, (0.0, 0.0, 0.0)),                # body == NULL -> tail only
        (True, 0, 0, 0, (1.0, 2.0, 3.0)),                 # zero angles
        (True, 0x40000000, 0, 0, (-1.5, 0.0, 2.5)),       # 90 deg X
        (True, 0, 0x40000000, 0, (10.0, -20.0, 30.0)),    # 90 deg Y
        (True, 0, 0, 0x40000000, (0.1, 0.2, 0.3)),        # 90 deg Z
        (True, 0x80000000, 0x80000000, 0x80000000, (-0.0, -0.0, -0.0)),
        (True, 0x12345678, 0x9ABCDEF0, 0x55555555, (123.456, -789.012, 0.001)),
        (True, 0xFFFFFFFF, 0x7FFFFFFF, 0x00000001, (1e5, -1e5, 42.0)),
        (True, 0x20000000, 0x60000000, 0xA0000000, (3.14, 2.71, 1.41)),
        (True, 0x33333333, 0xCCCCCCCC, 0x0F0F0F0F, (-50.5, 12.25, 99.75)),
    ]
    for ci, (has_body, ax, ay, az, (px, py, pz)) in enumerate(cases):
        mem = {
            comp: u64(vt),
            comp + 0x48: u64(owner),
            owner + 0x68: u64(body if has_body else 0),
            vt + 0x120: u64(fn120),
        }
        if has_body:
            mem[body + 0x278] = f32p(px) + f32p(py) + f32p(pz)
            mem[body + 0x2b0] = u32(ax) + u32(ay) + u32(az)

        def _ftail(ctx, pc):
            ctx.log.append(("tail_120", ctx.get_x(0)))

        h.run_both(
            0x01071570,
            x_in={0: comp},
            mem_init=mem,
            check_ranges=[(comp + 0x278, 0x30)],
            stubs={
                0x0320e580: stub_sinf,
                0x0320e590: stub_cosf,
                fn120: _ftail,
            },
            label=f"01071570_{ci}",
        )


def test_01c8e460(h: Harness):
    """15. 0x01c8e460: Npc::checkLookTarget (112 insns, component walk + hle_game_01c8e620)."""
    self_p = HEAP_BASE + 0x1000
    p8 = HEAP_BASE + 0x1100
    p48 = HEAP_BASE + 0x1200
    actor = HEAP_BASE + 0x1400
    body = HEAP_BASE + 0x1800
    guard = HEAP_BASE + 0x2000
    rtti = HEAP_BASE + 0x2010
    zvec = HEAP_BASE + 0x2020
    vt_c = HEAP_BASE + 0x2100
    fn_rtti = STUB_BASE + 0x700

    # (has_p48, ok_1a, has_actor, has_body, n_comps, match_idx, guard_init, acq_ret, ret_e620)
    cases = [
        (False, 0, False, False, 0, -1, 1, 1, 0),  # p48 == NULL -> early return 0
        (True,  0, True,  True,  0, -1, 1, 1, 0),  # [sp+0x1a] == 0 -> dtor + 0
        (True,  1, False, False, 0, -1, 1, 1, 0),  # actor == NULL -> dtor + 0
        (True,  1, True,  False, 0, -1, 1, 1, 0),  # body == NULL -> dtor + 0
        (True,  1, True,  True,  0, -1, 1, 1, 1),  # empty comp list -> zvec + body -> 1
        (True,  1, True,  True,  2, -1, 1, 1, 0),  # 2 comps, none match -> zvec + body -> 0
        (True,  1, True,  True,  2,  0, 0, 1, 1),  # uninit guard, acq=1, match comp 0 -> 17d6d40
        (True,  1, True,  True,  3,  2, 0, 0, 1),  # uninit guard, acq=0, match comp 2
        (True,  1, True,  True,  3,  1, 1, 1, 3),  # ret_e620=3 -> masked &1 = 1
        (True,  1, True,  True,  1,  0, 1, 1, 2),  # ret_e620=2 -> masked &1 = 0
    ]
    for ci, (has_p48, ok1a, has_act, has_body, n_c, m_idx, g_init, acq_r, r_e620) in enumerate(cases):
        node_off = 0x20
        head = actor + 0xa8
        mem = {
            0x042d26d8: u64(guard),
            0x042d26e0: u64(rtti),
            0x042d1908: u64(0x04155500),
            0x042d06b0: u64(zvec),
            guard: bytes([g_init]),
            rtti: u64(0x33333333),
            zvec: f32p(0.5) + f32p(-1.25) + f32p(2.0),
            self_p + 8: u64(p8),
            p8 + 0x48: u64(p48 if has_p48 else 0),
            p48 + 0x230: u32(0x777 + ci),
            actor + 0x68: u64(body if has_body else 0),
            actor + 0xbc: u32(node_off),
            body + 0x278: f32p(10.0) + f32p(20.0) + f32p(-30.0),
            vt_c + 0x10: u64(fn_rtti),
        }
        comps = [HEAP_BASE + 0x3000 + k * 0x40 for k in range(n_c)]
        if n_c == 0:
            mem[actor + 0xb0] = u64(head)
        else:
            mem[actor + 0xb0] = u64(comps[0] + node_off)
            for k, cp in enumerate(comps):
                mem[cp] = u64(vt_c)
                nxt = (comps[k + 1] + node_off) if (k + 1 < n_c) else head
                mem[cp + node_off + 8] = u64(nxt)

        def _s_fef0(ctx, pc, _ok=ok1a, _ha=has_act):
            out = ctx.get_x(0)
            id_val = struct.unpack("<I", ctx.rd(ctx.get_x(2), 4))[0]
            ctx.log.append(("103fef0", ctx.get_x(1), id_val, ctx.get_x(3)))
            ctx.wr(out, u64(actor if _ha else 0))
            ctx.wr(out + 0xa, bytes([_ok]))

        def _s_40040(ctx, pc):
            ctx.log.append(("1040040",))

        def _s_acq(ctx, pc, _r=acq_r):
            ctx.log.append(("acq", ctx.get_x(0)))
            ctx.set_x(0, _r)

        def _s_rel(ctx, pc):
            ctx.log.append(("rel", ctx.get_x(0)))
            ctx.wr(ctx.get_x(0), b"\x01")

        def _s_rtti(ctx, pc, _mi=m_idx, _cs=comps):
            cur = ctx.get_x(0)
            ctx.log.append(("rtti", cur, ctx.get_x(1)))
            ctx.set_x(0, 1 if (_mi >= 0 and cur == _cs[_mi]) else 0)

        def _s_6d40(ctx, pc):
            ctx.log.append(("17d6d40", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            ctx.set_s(0, 1.5)
            ctx.set_s(1, -2.25)
            ctx.set_s(2, 3.75)

        def _s_e620(ctx, pc, _re=r_e620):
            v = struct.unpack("<3I", ctx.rd(ctx.get_x(1), 12))
            ctx.log.append(("1c8e620", ctx.get_x(0), v, ctx.get_x(2)))
            ctx.set_x(0, _re)

        h.run_both(
            0x01c8e460,
            x_in={0: self_p, 1: 0x111, 2: 0x222},
            mem_init=mem,
            check_ranges=[(guard, 1), (rtti, 8)],
            stubs={
                0x0103fef0: _s_fef0,
                0x01040040: _s_40040,
                0x0320e3e0: _s_acq,
                0x0320e3f0: _s_rel,
                fn_rtti: _s_rtti,
                0x017d6d40: _s_6d40,
                0x01c8e620: _s_e620,
            },
            check_x0=True,
            label=f"01c8e460_{ci}",
        )


def test_02b001d0(h: Harness):
    """16. 0x02b001d0: gsys::ModelScene::setupViewUniforms (162 insns)."""
    scene = HEAP_BASE + 0x1000
    vmgr = HEAP_BASE + 0x1400
    varr = HEAP_BASE + 0x2000  # 2 slots * 0x2558 = 0x4ab0
    x19 = HEAP_BASE + 0x8000
    ctx_obj = HEAP_BASE + 0x8600
    p18 = HEAP_BASE + 0x9200
    x3_ov = HEAP_BASE + 0x9400
    col_rgba = HEAP_BASE + 0x9500

    # (vidx, vcnt, slot_flags, has_x3, r_a630, ctx_93, ctx_aa4, has_p318)
    cases = [
        (0, 2, 0x10, False, 0, 0, 0, False),  # early return (bit 4 set)
        (1, 2, 0x10, False, 0, 0, 0, False),  # slot 1 early return
        (5, 2, 0x10, False, 0, 0, 0, False),  # out-of-bounds falls back to slot 0 (bit 4 set)
        (0, 2, 0x00, False, 0, 0, 0, False),  # mode=0
        (1, 2, 0x00, False, 0, 1, 2, True),   # w23=1, aa4&2=2, p318!=0 -> mode=7
        (0, 2, 0x00, True,  0, 0, 2, False),  # x3!=0, a630==0 -> mode=2
        (0, 2, 0x00, True,  1, 0, 2, False),  # x3!=0, a630==1 -> RGBA/255, mode=4
        (1, 2, 0x00, True,  1, 3, 0, True),   # x3!=0, a630==1, p318!=0 -> mode=5
        (3, 2, 0x00, False, 0, 2, 2, False),  # OOB vidx falls back to slot 0, mode=6
        (0, 2, 0x00, True,  1, 0, 0, True),   # all-max RGBA (255,128,64,0)
    ]
    for ci, (vidx, vcnt, sflags, has_x3, ra630, c93, caa4, has_p318) in enumerate(cases):
        slot0 = varr
        slot1 = varr + 0x2558
        active_slot = slot1 if (vcnt > vidx and vidx == 1) else slot0
        mem = {
            scene + 0x248: u64(vmgr),
            vmgr + 8: u32(vcnt),
            vmgr + 0x10: u64(varr),
            active_slot: bytes([sflags]),
            active_slot + 0xb20: f32p(10.0) + f32p(20.0) + f32p(1290.0) + f32p(740.0),
            x19 + 8: bytes([vidx]),
            x19 + 0x18: u64(p18),
            x19 + 0x318: u64(0x06401111 if has_p318 else 0),
            x19 + 0x3d0: u64(ctx_obj),
            ctx_obj + 0x93: bytes([c93]),
            ctx_obj + 0x9c: f32p(0.1) + f32p(0.2) + f32p(0.3) + f32p(1.0),
            ctx_obj + 0xaa4: u16(caa4),
            col_rgba: bytes([0, 64, 128, 255]) if ci == 9 else bytes([10, 20, 30, 40]),
        }

        def _a630(ctx, pc, _r=ra630):
            ctx.log.append(("a630", ctx.get_x(0)))
            ctx.set_x(0, _r)

        def _a610(ctx, pc):
            ctx.log.append(("a610", ctx.get_x(0)))
            ctx.set_x(0, col_rgba)

        def _45880(ctx, pc):
            col4 = struct.unpack("<4I", ctx.rd(ctx.get_x(4), 16))
            ctx.log.append(("45880", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), col4, ctx.get_x(5)))

        def _9a9be0(ctx, pc):
            ctx.log.append(("9a9be0", ctx.get_x(0), ctx.get_x(2)))
            ctx.wr(ctx.get_x(1), f32p(1280.0) + f32p(720.0))

        def _ae0880(ctx, pc):
            v2 = struct.unpack("<2I", ctx.rd(ctx.get_x(2), 8))
            v3 = struct.unpack("<2I", ctx.rd(ctx.get_x(3), 8))
            ctx.log.append(("ae0880", ctx.get_x(0), ctx.get_x(1), v2, v3))

        h.run_both(
            0x02b001d0,
            x_in={0: scene, 1: 0x0640BEEF, 2: x19, 3: x3_ov if has_x3 else 0},
            mem_init=mem,
            check_ranges=[(x19 + 0xa8, 16)],
            stubs={
                0x02b0a630: _a630,
                0x02b0a610: _a610,
                0x02b45880: _45880,
                0x029a9be0: _9a9be0,
                0x02ae0880: _ae0880,
            },
            label=f"02b001d0_{ci}",
        )


def test_01176b10(h: Harness):
    """17. 0x01176b10: FieldCol::queryQuadTwoTris (182 insns, stack args + 2 tris)."""
    mgr = HEAP_BASE + 0x1000
    v1 = HEAP_BASE + 0x7000
    v2 = HEAP_BASE + 0x7020
    v3 = HEAP_BASE + 0x7040
    v4 = HEAP_BASE + 0x7060
    zvec = HEAP_BASE + 0x7100

    # (w5_flags, flg_4cc2, flg_4c98, arg8, arg9, t1_ok, t2_ok, p3_t1, p3_t2, hit1, hit2)
    cases = [
        (0x000, 0, 0, 0, 0, 0, 0,  0.0,  0.0, 0, 0),  # neither tri passes 1176df0
        (0x004, 0, 1, 1, 0, 1, 1,  1.0,  1.0, 1, 0),  # bit2, flg=0, 4c98=1, both pass
        (0x004, 1, 0, 0, 1, 1, 0, -2.5,  0.0, 1, 0),  # bit2, flg=1, arg9=1, signed_d == -2.5 (<= -> skip!)
        (0x004, 0, 0, 0, 0, 1, 1, -2.4, -3.0, 0, 1),  # bit2, neither 4c98 nor arg9 -> no +20
        (0x008, 0, 0, 1, 0, 1, 1,  0.0,  0.0, 0, 1),  # bit3 -> +20.0f
        (0x010, 0, 0, 0, 0, 0, 1,  5.0,  5.0, 0, 1),  # bit4 -> +50.0f
        (0x400, 0, 0, 1, 1, 1, 1,  0.0,  0.0, 1, 1),  # bit10 (0x400) -> +50.0f
        (0x004, 1, 1, 0, 0, 1, 1, float("nan"), 0.0, 1, 0),  # NaN plane -> skip tri 1!
        (0x001, 0, 0, 3, 0, 1, 1,  2.0,  2.0, 2, 0),  # hit=2 -> masked &1 = 0!
        (0x004, 0, 1, 0, 0, 1, 1,  0.0,  0.0, 0, 3),  # high Y no boost, hit2=3 -> 1
    ]
    for ci, (w5, f4cc2, f4c98, a8, a9, t1_ok, t2_ok, p3_1, p3_2, h1, h2) in enumerate(cases):
        mem = {
            0x042d6de0: u64(0x04166600),
            0x042d06b0: u64(zvec),
            0x042d1408: u64(0x04177700),
            zvec: f32p(0.0) + f32p(1.0) + f32p(0.0),
            mgr + 8: f32p(1.0) + f32p(5.0 if ci != 9 else 100.0) + f32p(2.0),
            mgr + 0x38: f32p(3.0),
            mgr + 0x4c98: bytes([f4c98]),
            mgr + 0x4cc2: bytes([f4cc2]),
            v1: f32p(0.0) + f32p(10.0) + f32p(0.0),
            v2: f32p(1.0) + f32p(10.0) + f32p(0.0),
            v3: f32p(1.0) + f32p(10.0) + f32p(1.0),
            v4: f32p(0.0) + f32p(10.0) + f32p(1.0),
        }
        sargs = u64(a8) + u64(a9)

        def _ace0(ctx, pc):
            ctx.log.append(("101ace0",))
            ctx.wr(ctx.get_x(0) + 0x4c, u32(0x100))  # [sp+0x7c]

        def _b260(ctx, pc):
            ctx.log.append(("152b260",))

        def _6df0(ctx, pc, _o1=t1_ok, _o2=t2_ok):
            seen = sum(1 for e in ctx.log if e[0] == "1176df0")
            p2 = struct.unpack("<3I", ctx.rd(ctx.get_x(2), 12))
            p3 = struct.unpack("<3I", ctx.rd(ctx.get_x(3), 12))
            ctx.log.append(("1176df0", ctx.get_x(0), p2, p3))
            ctx.set_x(0, _o1 if seen == 0 else _o2)

        def _aee0(ctx, pc, _p1=p3_1, _p2=p3_2):
            seen = sum(1 for e in ctx.log if e[0] == "101aee0")
            ctx.log.append(("101aee0",))
            # writes plane at [sp+0x68..0x74] == [x19+0x38..0x44]
            x19 = ctx.get_x(0)
            p3v = _p1 if seen == 0 else _p2
            ctx.wr(x19 + 0x38, f32p(0.0) + f32p(0.0) + f32p(0.0) + f32p(p3v))

        def _9c50(ctx, pc, _h1=h1, _h2=h2):
            seen = sum(1 for e in ctx.log if e[0] == "1159c50")
            st = ctx.get_x(1)
            f7c = struct.unpack("<I", ctx.rd(st + 0x54, 4))[0]  # sp+0x7c
            f90 = ctx.rd(st + 0x68, 1)[0]                       # sp+0x90
            ctx.log.append(("1159c50", ctx.get_x(0), f7c, f90))
            ctx.set_x(0, _h1 if seen == 0 else _h2)

        h.run_both(
            0x01176b10,
            x_in={0: mgr, 1: v1, 2: v2, 3: v3, 4: v4, 5: w5, 6: 0x42, 7: 0x06409999},
            mem_init=mem,
            stack_args=sargs,
            stubs={
                0x0101ace0: _ace0,
                0x0152b260: _b260,
                0x01176df0: _6df0,
                0x0101aee0: _aee0,
                0x01159c50: _9c50,
            },
            check_x0=True,
            label=f"01176b10_{ci}",
        )


def test_02b50b30(h: Harness):
    """18. 0x02b50b30: gsys::ShadowMap::buildViewUBO (198 insns)."""
    x0_obj = HEAP_BASE + 0x1000
    x20 = HEAP_BASE + 0x1100
    c8_obj = HEAP_BASE + 0x1300
    ubo = HEAP_BASE + 0x1500
    x21_tex = HEAP_BASE + 0x1800
    def_blk = HEAP_BASE + 0x1900
    x22 = HEAP_BASE + 0x2000      # needs +0x2c20
    light = HEAP_BASE + 0x5000    # needs +0x5a0
    sh_arr = HEAP_BASE + 0x6000   # 2 * 0x1010
    casc_arr = HEAP_BASE + 0x8200 # 3 * 0x5d0
    splits = HEAP_BASE + 0x9500
    rng = random.Random(2618)

    # (alloc_ok, has_x22, has_light, r_6e90, mask, cascades, has_x21, tex_w, tex_h, tex_3a)
    cases = [
        (0, True,  True,  1, 0xFF, 3, True,  1024, 512, 3),  # alloc failed -> return 0
        (1, False, False, 0, 0x00, 0, False, 0,    0,   0),  # x22==0, x21==0
        (1, True,  False, 0, 0x00, 0, True,  0,    0,   1),  # no light, 6e90==0, w=0->1, h=0->1
        (1, True,  True,  1, 0x00, 3, True,  1,    256, 3),  # mask bit clear
        (1, True,  True,  1, 0xFF, 0, True,  512,  512, 2),  # 0 cascades -> fill all 3
        (1, True,  True,  1, 0xFF, 1, True,  1280, 720, 3),  # 1 cascade -> fill 2
        (1, True,  True,  1, 0xFF, 2, True,  256,  128, 3),  # 2 cascades -> fill 1
        (1, True,  True,  1, 0xFF, 3, True,  640,  480, 3),  # 3 cascades -> fill 0
        (1, True,  True,  1, 0xFF, 3, True,  640,  480, 1),  # tex_3a != 3 (29d7880 returns 1)
        (1, True,  True,  1, 0xFF, -1, True, 320,  240, 3),  # negative cascades edge case!
    ]
    for ci, (aok, hx22, hlt, r6e90, mask, casc, hx21, tw, th, t3a) in enumerate(cases):
        sh_slot = sh_arr + 0x1010  # idx = 1
        mem = {
            0x042d17b0: u64(def_blk),
            def_blk: bytes(rng.getrandbits(8) for _ in range(48)),
            x0_obj + 0x18: u64(0x0640AAAA),
            x20 + 0x84: f32p(2.5),
            x20 + 0x8c: f32p(0.75) + f32p(1.25) + f32p(-0.5),
            x20 + 0xb0: u32(1),
            x20 + 0xc8: u64(c8_obj),
            c8_obj + 8: u64(x21_tex if hx21 else 0),
            c8_obj + 0x10: u64(x22 if hx22 else 0),
            ubo + 0x160: b"\xFF" * 64,  # verify zeroed!
            x22 + 0x2658: bytes(rng.getrandbits(8) for _ in range(64)),
            x22 + 0x2c10: u32(1 if hlt else 0),
            x22 + 0x2c18: u64(light),
            x22 + 0x1b48: u32(mask),
            x22 + 0x1a70: u32(2),
            x22 + 0x1a78: u64(sh_arr),
            light + 0x4d8: f32p(0.6),
            light + 0x59c: f32p(0.8),
            light + 0x520: bytes(rng.getrandbits(8) for _ in range(48)),
            sh_slot + 0x238: u32(casc & 0xFFFFFFFF),
            sh_slot + 0x318: u64(splits),
            sh_slot + 0x370: u32(3),
            sh_slot + 0x378: u64(casc_arr),
            splits + 4: f32p(10.0) + f32p(50.0) + f32p(200.0),
            casc_arr + 0x2e0: bytes(rng.getrandbits(8) for _ in range(64)),
            casc_arr + 0x5d0 + 0x2e0: bytes(rng.getrandbits(8) for _ in range(64)),
            casc_arr + 0xba0 + 0x2e0: bytes(rng.getrandbits(8) for _ in range(64)),
            x21_tex + 0x30: u16(tw) + u16(th),
            x21_tex + 0x3a: u16(t3a),
        }

        def _alloc(ctx, pc, _ok=aok):
            ctx.log.append(("2b41670", ctx.get_x(0), ctx.get_x(2)))
            ctx.wr(ctx.get_x(1), u64(ubo))
            ctx.set_x(0, _ok)

        def _6e90(ctx, pc, _r=r6e90):
            ctx.log.append(("2b26e90", ctx.get_x(0)))
            ctx.set_x(0, _r)

        h.run_both(
            0x02b50b30,
            x_in={0: x0_obj, 1: x20},
            mem_init=mem,
            check_ranges=[(ubo, 0x1b0)],
            stubs={0x02b41670: _alloc, 0x02b26e90: _6e90},
            check_x0=True,
            label=f"02b50b30_{ci}",
        )


def test_02abd170(h: Harness):
    """19. 0x02abd170: gsys::ModelAnimation::calcSkeletalBlend (292 insns)."""
    x20 = HEAP_BASE + 0x1000
    grp_arr = HEAP_BASE + 0x1200
    idx_arr = HEAP_BASE + 0x1300
    slot_arr = HEAP_BASE + 0x1400  # 6 * 0xb8
    sub_arr = HEAP_BASE + 0x2000   # 6 * 0x28
    mdl = HEAP_BASE + 0x2400
    skel = HEAP_BASE + 0x2600
    cb_obj = HEAP_BASE + 0x2800
    cb_vt = HEAP_BASE + 0x2820
    fn_cb0, fn_cb8 = STUB_BASE + 0x800, STUB_BASE + 0x810

    # (anim_cnt, max_cnt, sub_flag, f24, fec, has_cb, slot_configs)
    # slot_configs: list of (sflags, base_idx, weight)
    cases = [
        (1, 1, 0x00, 0, 0, False, [(0, 0, 1.0)]),           # single anim, sub bit2==0 -> return
        (1, 1, 0x04, 0, 0, False, [(0, 0, 1.0)]),           # single anim, no cb -> tail 295a100
        (1, 1, 0x04, 0, 0, True,  [(0, 0, 1.0)]),           # single anim, with cb -> cb0 + tail
        (0, 0, 0x04, 0, 0, False, []),                      # 0 anims -> multi path empty
        (2, 2, 0x04, 0, 0, False, [(0, 0, 0.5), (0, 0, 0.5)]),                 # 2 normal anims
        (2, 2, 0x04, 2, 0, True,  [(1, 0, 0.7), (0, 0, 0.3)]),                 # f24&2 -> mode=2 + post
        (3, 3, 0x04, 0, 1, True,  [(0, 0, 0.4), (8, 0, 0.6), (1, 0, 0.2)]),    # list1 + list2 (clears flag[0]!) + list3
        (4, 4, 0x04, 0, 0, False, [(0, 0, 0.25), (0, 0, 0.25), (9, 1, 0.5), (8, 2, 0.5)]), # 4 anims mixed
        (5, 3, 0x04, 0, 1, False, [(0, 0, 0.3), (0, 0, 0.7), (1, 0, 0.5), (0, 0, 0.1), (0, 0, 0.1)]), # min(cnt_b, cnt_a) = 3
        (3, 3, 0x00, 0, 0, False, [(0, 0, 0.5), (8, 0, 0.5), (1, 0, 0.5)]),    # all sub bit2==0
    ]
    for ci, (acnt, mcnt, sflg, f24, fec, hcb, cfgs) in enumerate(cases):
        grp = grp_arr + 0x18  # w1 = 1
        mem = {
            x20 + 8: u32(2),
            x20 + 0x10: u64(grp_arr),
            x20 + 0x24: bytes([f24]),
            x20 + 0x38: u32(6),
            x20 + 0x40: u64(slot_arr),
            x20 + 0x80: u32(6),
            x20 + 0x88: u64(sub_arr),
            x20 + 0xc0: u64(cb_obj if hcb else 0),
            x20 + 0xec: bytes([fec]),
            grp: u32(mcnt),
            grp + 8: u64(idx_arr),
            grp + 0x10: u16(acnt),
            mdl + 0x110: u64(skel),
            skel + 0x50: u16(42),
            cb_obj: u64(cb_vt),
            cb_vt: u64(fn_cb0),
            cb_vt + 8: u64(fn_cb8),
        }
        for k in range(len(cfgs)):
            mem[idx_arr + k * 2] = u16(k)
            sl = slot_arr + k * 0xb8
            sf, bi, wt = cfgs[k]
            mem[sl] = u32(0x100 + k)
            mem[sl + 2] = u16(k)
            mem[sl + 0x10] = f32p(wt)
            mem[sl + 0xa8] = u32(sf)
            mem[sl + 0xb0] = u16(bi)
            mem[sub_arr + k * 0x28 + 0x20] = bytes([sflg])

        def _600(ctx, pc): ctx.log.append(("2abd600", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))
        def _a070(ctx, pc): ctx.log.append(("295a070", ctx.get_x(0)))
        def _a100(ctx, pc): ctx.log.append(("295a100", ctx.get_x(0), ctx.get_x(1)))
        def _cd80(ctx, pc): ctx.log.append(("295cd80", ctx.get_x(0)))
        def _d380(ctx, pc): ctx.log.append(("295d380", ctx.get_x(0), ctx.get_x(1)))
        def _cdb0(ctx, pc): ctx.log.append(("295cdb0", ctx.get_x(0), ctx.get_x(1), ctx.get_s_bits(0)))
        def _ce60(ctx, pc): ctx.log.append(("295ce60", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_s_bits(0)))
        def _d3e0(ctx, pc): ctx.log.append(("295d3e0", ctx.get_x(0)))
        def _d330(ctx, pc): ctx.log.append(("295d330", ctx.get_x(0), ctx.get_x(1)))
        def _cb0(ctx, pc): ctx.log.append(("cb0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4)))
        def _cb8(ctx, pc): ctx.log.append(("cb8", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))

        h.run_both(
            0x02abd170,
            x_in={0: x20, 1: 1, 2: mdl},
            mem_init=mem,
            check_ranges=[(x20 + 0x22, 2), (x20 + 0xd8, 8), (x20 + 0xea, 2)],
            stubs={
                0x02abd600: _600, 0x0295a070: _a070, 0x0295a100: _a100,
                0x0295cd80: _cd80, 0x0295d380: _d380, 0x0295cdb0: _cdb0,
                0x0295ce60: _ce60, 0x0295d3e0: _d3e0, 0x0295d330: _d330,
                fn_cb0: _cb0, fn_cb8: _cb8,
            },
            label=f"02abd170_{ci}",
        )


def test_0115eb20(h: Harness):
    """20. 0x0115eb20: FieldCol::solveWallSlide (474 insns, interior & endpoint quadratic solver)."""
    x19 = HEAP_BASE + 0x1000  # needs up to +0x4cd0

    # Each case exercises a distinct geometric branch!
    cases = [
        # (name, w22, w20, wall_flag, f4cc2, h_4cc4, px, py, pz, r2c, r30, h38, nx, nz, seg_ret, sx0, sz0, sx1, sz1, gnd_ret, h4cbc)
        ("early_diff_zero",   0, 0, 0, 1, 5.0,  0.0, 5.0,  0.0, 1.0, 0.5, 2.0, 0.0, 1.0, 0, -2.0, 0.0, 2.0, 0.0, 4.0, 5.0),
        ("4cc2_neg_diff",     0, 0, 0, 1, 4.0,  0.0, 5.0,  0.5, 1.0, 0.5, 2.0, 0.0, 1.0, 0, -2.0, 0.0, 2.0, 0.0, 4.0, 5.0),
        ("4cc2_scaled_r",     0, 0, 8, 1, 6.0,  0.0, 5.0,  0.2, 1.0, 0.8, 2.0, 0.0, 1.0, 0, -2.0, 0.0, 2.0, 0.0, 4.0, 5.0),
        ("zero_normal",       0, 1, 0, 0, 0.0,  0.0, 5.0,  0.0, 1.0, 0.5, 2.0, 0.0, 0.0, 0, -2.0, 0.0, 2.0, 0.0, 4.0, 5.0),
        ("seg_miss",          0, 0, 0, 0, 0.0,  0.0, 5.0,  0.5, 1.0, 0.5, 2.0, 0.0, 1.0, 1, -2.0, 0.0, 2.0, 0.0, 4.0, 5.0),
        ("zero_seg_len",      0, 0, 0, 0, 0.0,  0.0, 5.0,  0.5, 1.0, 0.5, 2.0, 0.0, 1.0, 0,  1.0, 0.0, 1.0, 0.0, 4.0, 5.0),
        ("interior_push_w0",  0, 2, 0, 0, 0.0,  0.0, 5.0,  0.4, 1.0, 0.5, 2.0, 0.0, 1.0, 0, -2.0, 0.0, 2.0, 0.0, 4.0, 5.0),
        ("interior_skip_w1",  1, 0, 0, 0, 0.0,  0.0, 5.0,  0.4, 1.0, 0.5, 2.0, 0.0, 1.0, 0, -2.0, 0.0, 2.0, 0.0, 4.0, 5.0),
        ("interior_oob_d2",   0, 0, 0, 0, 0.0,  0.0, 5.0, -0.5, 1.0, 0.5, 2.0, 0.0, 1.0, 0, -2.0, 0.0, 2.0, 0.0, 4.0, 5.0),
        ("end0_quad_push",    1, 0, 0, 0, 0.0, -2.3, 5.0,  0.5, 1.0, 0.5, 2.0, 0.0, 1.0, 0, -2.0, 0.0, 2.0, 0.0, 6.5, 5.0),
        ("end1_quad_push",    1, 1, 0, 0, 0.0,  2.3, 5.0,  0.5, 1.0, 0.5, 2.0, 0.0, 1.0, 0, -2.0, 0.0, 2.0, 0.0, 3.0, 5.0),
        ("end0_near_zero_d0", 1, 0, 0, 0, 0.0, -2.0, 5.0,  0.0, 1.0, 0.5, 2.0, 0.0, 1.0, 0, -2.0, 0.0, 2.0, 0.0, 7.0, 5.0),
        ("end1_near_zero_d1", 1, 0, 0, 0, 0.0,  2.0, 5.0,  0.0, 1.0, 0.5, 2.0, 0.0, 1.0, 0, -2.0, 0.0, 2.0, 0.0, 7.0, 5.0),
        ("end0_oob_w22_0",    0, 0, 0, 0, 0.0, -2.3, 5.0,  0.5, 1.0, 0.5, 2.0, 0.0, 1.0, 0, -2.0, 0.0, 2.0, 0.0, 6.5, 5.0),
        ("end_angled_norm",   1, 3, 8, 0, 0.0,  1.8, 5.0,  1.2, 1.5, 1.2, 2.0, 0.6, 0.8, 0, -1.0, 0.0, 1.5, 0.5, 5.5, 5.0),
        ("end_oob_w20_64",    1, 64, 0, 0, 0.0, -2.2, 5.0, 0.4, 1.0, 0.5, 2.0, 0.0, 1.0, 0, -2.0, 0.0, 2.0, 0.0, 6.0, 5.0),
        ("end0_neg_zero_py",  1, 0, 0, 0, 0.0, -2.3, -0.0, 0.5, 1.0, 0.5, 2.0, 0.0, 1.0, 0, -2.0, 0.0, 2.0, 0.0, -5.0, 5.0),
        ("end0_fabd_skip",    1, 0, 0, 0, 0.0, -2.999, 5.0, 0.0, 1.0, 0.5, 2.0, 0.0, 1.0, 0, -2.0, 0.0, 2.0, 0.0, 4.0, 5.0),
        ("nan_normal",        0, 0, 0, 0, 0.0,  0.0, 5.0,  0.4, 1.0, 0.5, 2.0, float("nan"), 1.0, 0, -2.0, 0.0, 2.0, 0.0, 4.0, 5.0),
        ("nan_4cc4",          0, 0, 0, 1, float("nan"), 0.0, 5.0, 0.4, 1.0, 0.5, 2.0, 0.0, 1.0, 0, -2.0, 0.0, 2.0, 0.0, 4.0, 5.0),
        ("end1_near_zero_eps",1, 0, 0, 0, 0.0,  2.0 + 1e-8, 5.0, 1e-8, 1.0, 0.5, 2.0, 0.0, 1.0, 0, -2.0, 0.0, 2.0, 0.0, 6.0, 5.0),
        ("end0_tiny_a_lin",   1, 0, 0, 0, 0.0, -2.0 + 1e-4, 5.0, 0.0, 1.0, 0.5, 2.0, 0.0, 1.0, 0, -2.0, 0.0, 2.0, 0.0, 6.0, 5.0),
    ]
    for ci, row in enumerate(cases):
        (nm, w22, w20, wflg, f4cc2, h4cc4, px, py, pz, r2c, r30, h38,
         nx, nz, sret, sx0, sz0, sx1, sz1, gret, h4cbc) = row
        wslot = x19 + 0xe8 + (w20 * 0x90 if w20 < 0x40 else 0)
        mem = {
            x19 + 8: f32p(px) + f32p(py) + f32p(pz),
            x19 + 0x2c: f32p(r2c) + f32p(r30),
            x19 + 0x38: f32p(h38),
            x19 + 0x4cbc: f32p(h4cbc),
            x19 + 0x4cc2: bytes([f4cc2]),
            x19 + 0x4cc4: f32p(h4cc4),
            wslot + 0x40: f32p(nx) + f32p(0.0) + f32p(nz),
            wslot + 0x54: bytes([wflg]),
        }

        def _8ea0(ctx, pc):
            ctx.log.append(("1018ea0", ctx.get_x(1), ctx.get_s_bits(0)))

        def _e690(ctx, pc, _sr=sret, _x0=sx0, _z0=sz0, _x1=sx1, _z1=sz1):
            ctx.log.append(("115e690", ctx.get_x(1), ctx.get_s_bits(0)))
            ctx.wr(ctx.get_x(2), f32p(_x0))
            ctx.wr(ctx.get_x(3), f32p(_z0))
            ctx.wr(ctx.get_x(4), f32p(_x1))
            ctx.wr(ctx.get_x(5), f32p(_z1))
            ctx.set_x(0, _sr)

        def _e930(ctx, pc):
            p3 = struct.unpack("<3I", ctx.rd(ctx.get_x(3), 12))
            p4 = struct.unpack("<3I", ctx.rd(ctx.get_x(4), 12))
            ctx.log.append(("115e930", ctx.get_x(1), ctx.get_x(2), p3, p4))

        def _b470(ctx, pc, _gr=gret):
            pos = struct.unpack("<3I", ctx.rd(ctx.get_x(0), 12))
            ctx.log.append(("118b470", ctx.get_x(0), ctx.get_x(1), pos))
            ctx.set_s(0, _gr)

        h.run_both(
            0x0115eb20,
            x_in={0: 0x06400000, 1: x19, 2: w22, 3: w20},
            mem_init=mem,
            check_ranges=[(x19 + 8, 12)],
            stubs={
                0x01018ea0: _8ea0,
                0x0115e690: _e690,
                0x0115e930: _e930,
                0x0118b470: _b470,
                0x0320e570: stub_sqrtf,
            },
            label=f"0115eb20_{ci}_{nm}",
        )


def test_wave_j_skel_blend_callees(h: Harness):
    """21-25. Wave J direct-call skeletal blend callees (0x0295cd80/d380/d3e0/a070/a100)."""
    def _memset_silent(ctx, _pc):
        dst, val, n = ctx.get_x(0), ctx.get_x(1) & 0xFF, ctx.get_x(2)
        if n:
            ctx.wr(dst, bytes([val]) * n)
        ctx.set_x(0, dst)

    # 21. 0x0295cd80: ClearResult
    bl = HEAP_BASE + 0x1000
    buf = HEAP_BASE + 0x2000
    for cnt, fl in [(0, 0x02), (3, 0x01), (1, 0x10)]:
        h.run_both(
            0x0295cd80, x_in={0: bl},
            mem_init={bl: u64(buf) + u16(0) + u16(cnt) + u32(fl), buf: b"\xA5" * (max(cnt, 1) * 0x50)},
            check_ranges=[(bl + 0xc, 4), (buf, max(cnt, 1) * 0x50)],
            stubs={0x0320e440: _memset_silent}, check_x0=True, label=f"0295cd80_cnt{cnt}",
        )

    # 22. 0x0295d380: BeginBlend
    tbl = HEAP_BASE + 0x3000
    for old_f, new_m in [(0, 0), (0, 2), (2, 1), (2, 3), (0xFF, 0)]:
        h.run_both(
            0x0295d380, x_in={0: bl, 1: new_m},
            mem_init={
                bl + 0xc: u32(old_f),
                0x04318fc0: u64(tbl),
                tbl + 0x00: u64(STUB_BASE + 0x400) + u64(0x20),        # adj=+0x10
                tbl + 0x10: u64(STUB_BASE + 0x408) + u64((-16) & 0xFFFFFFFFFFFFFFFF),  # adj=-8
            },
            check_ranges=[(bl + 0xc, 4)],
            stubs={
                STUB_BASE + 0x400: lambda ctx, pc: ctx.log.append((pc, ctx.get_x(0))),
                STUB_BASE + 0x408: lambda ctx, pc: ctx.log.append((pc, ctx.get_x(0))),
            }, label=f"0295d380_{old_f}_{new_m}",
        )

    # 23. 0x0295d3e0: EndBlend (pure FP leaf)
    for fl in (0x08, 0x09, 0x00):
        mem_e = {bl: u64(buf) + u16(0) + u16(4) + u32(fl)}
        weights = [0.0005, 1.0005, 2.5, -0.75]
        for idx, w in enumerate(weights):
            base = buf + idx * 0x50
            mem_e[base] = b"".join(f32p(float(k + 1) * (idx + 1) * 0.375) for k in range(8))
            mem_e[base + 0x44] = f32p(w)
        h.run_both(
            0x0295d3e0, x_in={0: bl}, mem_init=mem_e,
            check_ranges=[(bl + 0xc, 4), (buf, 4 * 0x50)], label=f"0295d3e0_fl{fl:x}",
        )
    h.run_both(0x0295d3e0, x_in={0: bl}, mem_init={bl + 0xa: u16(0), bl + 0xc: u32(0x0A)},
               check_ranges=[(bl + 0xc, 4)], label="0295d3e0_cnt0")

    # 24. 0x0295a070: SkeletalAnimObj::Calculate (fast cache hit + miss)
    anim = HEAP_BASE + 0x1000
    frm = HEAP_BASE + 0x1400
    for f_cur, f_new, idx_m in [(12.5, 12.5, 0), (12.5, 13.0, 2), (float("nan"), 0.0, 3)]:
        h.run_both(
            0x0295a070, x_in={0: anim},
            mem_init={
                anim + 0x08: u64(frm),
                anim + 0x40: f32p(f_cur),
                anim + 0x7c: u32(idx_m << 5),
                frm: f32p(f_new),
                0x04318f78: u64(tbl),
                tbl + idx_m * 0x10: u64(STUB_BASE + 0x410) + u64(0x10),
            },
            check_ranges=[(anim + 0x40, 4)],
            stubs={STUB_BASE + 0x410: lambda ctx, pc: ctx.log.append((pc, ctx.get_x(0)))},
            label=f"0295a070_idx{idx_m}",
        )

    # 25. 0x0295a100: SkeletalAnimObj::ApplyTo
    res = HEAP_BASE + 0x1800
    for idx_m in (0, 5, 7):
        h.run_both(
            0x0295a100, x_in={0: anim, 1: HEAP_BASE + 0x5000},
            mem_init={
                anim + 0x68: u64(res),
                res + 0x04: u32(idx_m << 12),
                0x04318f80: u64(tbl),
                tbl + idx_m * 0x10: u64(STUB_BASE + 0x418) + u64(0x08),
            },
            stubs={STUB_BASE + 0x418: lambda ctx, pc: ctx.log.append((pc, ctx.get_x(0), ctx.get_x(1)))},
            label=f"0295a100_idx{idx_m}",
        )


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert main_nso.exists(), f"main NSO not found: {main_nso}"

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        cnt = lib.test_t26_count()
        pcs = [lib.test_t26_pc(i) for i in range(cnt)]
        print(f"Loaded t26_island_hot: {cnt} registered PCs ({', '.join(f'0x{p:08x}' for p in pcs[:6])}, ...)")
        assert cnt == 38, f"Expected 38 registered PCs (25 primary + 6 thunks + 7 wrappers), got {cnt}"

        h = Harness(main_nso, lib)
        suites = [
            test_02c3b850,
            test_02c49140,
            test_0152c9e0,
            test_01660e60,
            test_02afa1c0,
            test_02b25fb0,
            test_0101adc0,
            test_02c75760,
            test_01885950_and_thunks,
            test_01885950_subclass_wrappers,
            test_01793d00,
            test_0176c880,
            test_017c24a0,
            test_02f94330,
            test_01071570,
            test_01c8e460,
            test_02b001d0,
            test_01176b10,
            test_02b50b30,
            test_02abd170,
            test_0115eb20,
            test_wave_j_skel_blend_callees,
        ]
        for fn in suites:
            before = h.passed
            fn(h)
            print(f"  PASS {fn.__name__:32s}: {h.passed - before:2d} vectors (0-ULP bit-exact)")

        print(f"\nALL {h.passed} / {h.passed} UNICORN ARM64 DIFFERENTIAL VECTORS PASSED (38/38 PCs, 0-ULP)!")


if __name__ == "__main__":
    main()
