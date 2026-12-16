#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t27_cold_leaves.c (24 registered PCs):

  Group A — Micro-Leaves, Wrapper & Havok Leaves (12 PCs):
    1.  0x02abd160: gsys::ModelAnimation::calcSkeletalBlend flag wrapper (4i -> tail-call 0x02abd170)
    2.  0x02990780: sead::BufferedSafeStringBase::assureTerminationImpl_ (5i, pure leaf)
    3.  0x0298b400: sead::Mathf::atanIdx LUT (15i, pure leaf)
    4.  0x029da180: agl::TextureFormat pixel-size table lookup (5i, pure leaf)
    5.  0x01f59280: ItemId check thunk (1i -> inlined 0x014d7bf0 -> 0x01f58a10 -> 0x01ab4420)
    6.  0x02c4cda0: sead/App table entry lookup (13i, pure leaf)
    7.  0x0173cbd0: World curvature cylinder unbend (79i, pure FP math + atan2f/cosf)
    8.  0x01f2c420: Lock/unlock guard helper (36i)
    9.  0x0118f700: BCSV/FieldParam bit lookup (83i, fully inlined 0x0118f070 + 7 leaf getters)
   10.  0x03084330: hclClothState::updateAabb (91i)
   11.  0x030b59a0: hclStretchLinkConstraintSet::solve (72i, exact frsqrte/frsqrts)
   12.  0x030a31b0: hclTransformSet::applyToParticles (96i)

  Group B — COLD RPL Monsters (12 PCs):
   13.  0x01794d20: WorldMgr::calcAllSubsystems (17i, main_p1)
   14.  0x01055e20: StateMachine/Action cleanup loop (109i, main_p0)
   15.  0x011743b0: FieldCol::queryEdgeWall (179i, main_p0)
   16.  0x011758e0: FieldCol::queryCornerNW (289i, main_p0)
   17.  0x01175d70: FieldCol::queryCornerSW (290i, main_p0)
   18.  0x01176200: FieldCol::queryCornerSE (288i, main_p0)
   19.  0x01176680: FieldCol::queryCornerNE (289i, main_p0)
   20.  0x02f5e6d0: phive::ClothComponent::setup (358i, main_p8)
   21.  0x02b4c7c0: gsys::ModelScene::commitRenderState (451i, main_p7)
   22.  0x02b4e5b0: gsys::ModelScene empty callback leaf (1i)
   23.  0x0149aab0: FieldObj::submitDraw (200i)
   24.  0x02ae7b10: gsys::Model::applyShaderAndDraw (223i)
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
#include "game_hot_hle_t27_cold_leaves.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t27_count(void) {
    uint32_t n = 0;
    game_hot_hle_t27_cold_leaves_entries(&n);
    return n;
}

uint32_t test_t27_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t27_cold_leaves_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t27_cold_leaves_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t27_cold_leaves_test.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t27_cold_leaves.c"),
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
    lib.test_t27_count.restype = ctypes.c_uint32
    lib.test_t27_pc.argtypes = [ctypes.c_uint32]
    lib.test_t27_pc.restype = ctypes.c_uint32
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


def u8(v: int) -> bytes:
    return struct.pack("<B", v & 0xFF)


def u16(v: int) -> bytes:
    return struct.pack("<H", v & 0xFFFF)


def u32(v: int) -> bytes:
    return struct.pack("<I", v & 0xFFFFFFFF)


def i32(v: int) -> bytes:
    return struct.pack("<i", v)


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
        check_hfa3: bool = False,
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

        def uc_get_x(r): return self.mu.reg_read(UC_XREGS[r])
        def uc_set_x(r, v): self.mu.reg_write(UC_XREGS[r], v & 0xFFFFFFFFFFFFFFFF)
        def uc_get_s_bits(r): return self.mu.reg_read(UC_QREGS[r]) & 0xFFFFFFFF
        def uc_set_s_bits(r, u): self.mu.reg_write(UC_QREGS[r], u & 0xFFFFFFFF)
        def uc_get_s(r): return bits_f32(uc_get_s_bits(r))
        def uc_set_s(r, val): uc_set_s_bits(r, f32_bits(val))
        def uc_get_sp(): return self.mu.reg_read(UC_ARM64_REG_SP)
        def uc_rd(a, sz): return bytes(self.mu.mem_read(a, sz))
        def uc_wr(a, b): self.mu.mem_write(a, b)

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
        uc_s_bits = [self.mu.reg_read(UC_QREGS[i]) & 0xFFFFFFFF for i in range(3)]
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
                raise RuntimeError(f"[{label}] Unstubbed guest_call to 0x{target:08x}")

            def c_get_x(r): return int(c_ref.x[r])
            def c_set_x(r, v): c_ref.x[r] = v & 0xFFFFFFFFFFFFFFFF
            def c_get_s_bits(r): return struct.unpack("<I", bytes(c_ref.v[r].b[:4]))[0]
            def c_set_s_bits(r, u):
                b4 = struct.pack("<I", u & 0xFFFFFFFF)
                for k in range(4): c_ref.v[r].b[k] = b4[k]
                for k in range(4, 16): c_ref.v[r].b[k] = 0
            def c_get_s(r): return bits_f32(c_get_s_bits(r))
            def c_set_s(r, val): c_set_s_bits(r, f32_bits(val))
            def c_get_sp(): return int(c_ref.sp)
            def c_rd(a, sz): return bytes(ctypes.string_at(arena_ptr + a, sz))
            def c_wr(a, b): ctypes.memmove(arena_ptr + a, b, len(b))

            c_ctx = StubCtx(c_get_x, c_set_x, c_get_s, c_set_s, c_get_s_bits, c_set_s_bits,
                            c_get_sp, c_rd, c_wr, c_log)
            fn(c_ctx, target)

        self._cb_ref = GUEST_CALL_CB(c_callback)
        self.lib.test_set_guest_callback(self._cb_ref)

        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"PC 0x{pc:08x} not in t27 table!"

        c_x0 = int(cpu.x[0])
        c_s_bits = [struct.unpack("<I", bytes(cpu.v[i].b[:4]))[0] for i in range(3)]
        c_sp = int(cpu.sp)
        c_mem = [(a, sz, bytes(ctypes.string_at(arena_ptr + a, sz))) for a, sz in check_ranges]

        for addr, orig in main_patches:
            ctypes.memmove(arena_ptr + addr, orig, len(orig))

        # ---- 3. Bit-exact assertions ----
        assert uc_sp == sp_init and c_sp == sp_init, \
            f"[{label}] SP mismatch: uc=0x{uc_sp:x} c=0x{c_sp:x} init=0x{sp_init:x}"

        for idx in range(11):
            assert int(cpu.x[19 + idx]) == callee_x_sentinels[idx], \
                f"[{label}] Callee-saved x[{19+idx}] clobbered"
        assert int(cpu.x[30]) == RET_LR, f"[{label}] x[30] clobbered: 0x{int(cpu.x[30]):x}"
        for idx in range(8):
            got = int.from_bytes(bytes(cpu.v[8 + idx].b), "little")
            assert got == callee_v_sentinels[idx], f"[{label}] Callee-saved v[{8+idx}] clobbered"

        if check_x0:
            assert c_x0 == uc_x0, f"[{label}] x0 mismatch: uc=0x{uc_x0:016x} c=0x{c_x0:016x}"
        if check_x0_w:
            assert (c_x0 & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), \
                f"[{label}] w0 mismatch: uc=0x{uc_x0 & 0xFFFFFFFF:08x} c=0x{c_x0 & 0xFFFFFFFF:08x}"
        if check_s0:
            assert c_s_bits[0] == uc_s_bits[0], \
                f"[{label}] s0 mismatch: uc=0x{uc_s_bits[0]:08x}({bits_f32(uc_s_bits[0])}) c=0x{c_s_bits[0]:08x}({bits_f32(c_s_bits[0])})"
        if check_hfa3:
            for k in range(3):
                assert c_s_bits[k] == uc_s_bits[k], \
                    f"[{label}] s{k} mismatch: uc=0x{uc_s_bits[k]:08x}({bits_f32(uc_s_bits[k])}) c=0x{c_s_bits[k]:08x}({bits_f32(c_s_bits[k])})"

        assert c_log == uc_log, f"[{label}] Call log mismatch:\n  UC: {uc_log}\n  C : {c_log}"

        for (a, sz, um), (_, _, cm) in zip(uc_mem, c_mem):
            if um != cm:
                for off in range(sz):
                    if um[off] != cm[off]:
                        raise AssertionError(
                            f"[{label}] RAM mismatch at 0x{a + off:08x} (off +0x{off:x}): "
                            f"uc=0x{um[off]:02x} c=0x{cm[off]:02x}\n"
                            f"  UC[+0x{off&~3:x}]: {um[off&~3:(off&~3)+16].hex()}\n"
                            f"  C [+0x{off&~3:x}]: {cm[off&~3:(off&~3)+16].hex()}"
                        )

        self.passed += 1


# ============================================================================
# Group A Tests (12 functions)
# ============================================================================

def test_01_02abd160(h: Harness):
    obj2 = HEAP_BASE + 0x1000
    def stub_blend(ctx: StubCtx, addr: int):
        b = ctx.rd(ctx.get_x(2) + 0x2e0, 1)[0]
        ctx.log.append(("blend", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), b))
        ctx.set_x(0, 0x1234)
    for init_b in [0x00, 0x05, 0x20, 0xdf, 0xff]:
        h.run_both(
            0x02abd160,
            x_in={0: 0xAA, 1: 0xBB, 2: obj2},
            mem_init={obj2 + 0x2e0: u8(init_b)},
            check_ranges=[(obj2 + 0x2e0, 4)],
            stubs={0x02abd170: stub_blend},
            check_x0=True,
            label=f"02abd160_b{init_b:02x}",
        )


def test_02_02990780(h: Harness):
    s_obj = HEAP_BASE + 0x1000
    buf   = HEAP_BASE + 0x2000
    for cap in [1, 4, 16, 64, 256]:
        h.run_both(
            0x02990780,
            x_in={0: s_obj},
            mem_init={
                s_obj + 8: u64(buf),
                s_obj + 0x10: u32(cap),
                buf: b"\xAA" * (cap + 8),
            },
            check_ranges=[(buf, cap + 8)],
            label=f"02990780_cap{cap}",
        )


def test_03_0298b400(h: Harness):
    tbl = HEAP_BASE + 0x2000
    rng = random.Random(298400)
    # Build synthetic 129-entry table for [0.0 .. 1.0] + negative indices guard
    # Place table at tbl + 0x400 so negative w9 won't underflow HEAP_BASE
    tbl_mid = tbl + 0x400
    tbl_data = bytearray()
    for i in range(256):
        base_v = (i * 0x00200000) & 0xFFFFFFFF
        slope = float(rng.uniform(1000.0, 2000000.0))
        tbl_data.extend(u32(base_v) + f32p(slope))
    mem = {0x04319678: u64(tbl_mid), tbl_mid: bytes(tbl_data)}

    test_vals = [0.0, -0.0, 0.001, 0.25, 0.5, 0.75, 0.999, 1.0, 1.5, 1.99]
    for v in test_vals:
        h.run_both(0x0298b400, s_in={0: v}, mem_init=mem, check_x0_w=True, label=f"0298b400_{v}")
    for i in range(30):
        v = rng.uniform(0.0, 1.95)
        h.run_both(0x0298b400, s_in={0: v}, mem_init=mem, check_x0_w=True, label=f"0298b400_rnd{i}")
    # NaN edge case -> w9 = 0
    h.run_both(0x0298b400, s_bits_in={0: 0x7fc00000}, mem_init=mem, check_x0_w=True, label="0298b400_nan")


def test_04_029da180(h: Harness):
    for idx in [0, 1, 2, 3, 5, 10, 15, 20, 31, 40]:
        h.run_both(0x029da180, x_in={0: 0x1234, 1: idx}, check_x0_w=True, label=f"029da180_{idx}")


def test_05_01f59280(h: Harness):
    item = HEAP_BASE + 0x1000
    cases = [
        (0xea79, 0x00),  # kind=0, match!
        (0x1234, 0x00),  # kind=0, no match
        (0x16a1, 0x01),  # kind=1, w9==0x16a1
        (0xea79, 0x02),  # kind=2 -> 0x1180
        (0xea79, 0x03),  # kind=3 -> 0x1225
    ]
    for sub in range(16):
        cases.append((0x0042, (sub << 2) | 1))  # kind=1, LUT idx 0..15
    for idx, (id16, b3) in enumerate(cases):
        h.run_both(
            0x01f59280,
            x_in={0: item},
            mem_init={item: u16(id16) + u8(0) + u8(b3)},
            check_x0_w=True,
            label=f"01f59280_{idx}",
        )


def test_06_02c4cda0(h: Harness):
    obj = HEAP_BASE + 0x1000
    x8  = HEAP_BASE + 0x1100
    p1a = HEAP_BASE + 0x1200
    p1b = HEAP_BASE + 0x1220
    p2a = HEAP_BASE + 0x1300
    p2b = HEAP_BASE + 0x1380
    tbl_a = HEAP_BASE + 0x2000
    tbl_b = HEAP_BASE + 0x3000
    key_p = HEAP_BASE + 0x1400

    mem = {
        obj + 0x10: u64(x8),
        x8 + 0x18: u64(p1a),
        x8 + 0x20: u64(p1b),
        p1a: u64(p2a),
        p1b: u64(p2b),
        p2a + 0x48: u64(tbl_a),
        p2b + 0x48: u64(tbl_b),
        tbl_a: b"".join(u32(0xA0000000 + i) for i in range(64)),
        tbl_b: b"".join(u32(0xB0000000 + i) for i in range(64)),
    }
    for sel in [-1, 0, 1, 2, 99]:
        for raw_key in [0, 7, 0xFF000015, 0xAB00003F]:
            m = dict(mem)
            m[x8 + 0x10] = i32(sel)
            m[key_p] = u32(raw_key)
            h.run_both(0x02c4cda0, x_in={0: obj, 1: key_p}, mem_init=m, check_x0_w=True,
                       label=f"02c4cda0_sel{sel}_k{raw_key:x}")


def test_07_0173cbd0(h: Harness):
    vec = HEAP_BASE + 0x1000
    x19 = HEAP_BASE + 0x1100
    mgr = HEAP_BASE + 0x1200
    cfg = HEAP_BASE + 0x1300

    # Use host libm via ctypes for bit-exact atan2f/cosf stubs
    libm = ctypes.CDLL(None)
    c_atan2f = libm.atan2f
    c_atan2f.argtypes = [ctypes.c_float, ctypes.c_float]
    c_atan2f.restype = ctypes.c_float
    c_cosf = libm.cosf
    c_cosf.argtypes = [ctypes.c_float]
    c_cosf.restype = ctypes.c_float

    def stub_atan2f(ctx: StubCtx, addr: int):
        r = c_atan2f(ctx.get_s(0), ctx.get_s(1))
        ctx.set_s(0, r)

    def stub_cosf(ctx: StubCtx, addr: int):
        r = c_cosf(ctx.get_s(0))
        ctx.set_s(0, r)

    stubs = {0x0320e5a0: stub_atan2f, 0x0320e590: stub_cosf}

    # Case 0: cfg == NULL (passthrough)
    h.run_both(
        0x0173cbd0,
        x_in={0: vec},
        mem_init={
            vec: f32p(12.5) + f32p(-3.25) + f32p(45.75),
            0x042d0780: u64(x19),
            x19: u64(mgr),
            mgr + 0x78: u64(0),
        },
        stubs=stubs,
        check_hfa3=True,
        label="0173cbd0_nullcfg",
    )

    rng = random.Random(1730)
    for i in range(20):
        px = rng.uniform(-500.0, 500.0)
        py = rng.uniform(-100.0, 200.0)
        pz = rng.uniform(-500.0, 500.0)
        curv = rng.uniform(0.5, 5.0)
        blend = rng.uniform(0.0, 1.0)
        zoff = rng.uniform(-20.0, 20.0)
        h.run_both(
            0x0173cbd0,
            x_in={0: vec},
            mem_init={
                vec: f32p(px) + f32p(py) + f32p(pz),
                0x042d0780: u64(x19),
                x19: u64(mgr),
                mgr + 0x78: u64(cfg),
                cfg + 0x38: f32p(zoff) + f32p(blend) + f32p(curv),
            },
            stubs=stubs,
            check_hfa3=True,
            label=f"0173cbd0_rnd{i}",
        )

    # Edge case: cosf returns 0.0 -> fallback 0.001f
    def stub_cosf_zero(ctx: StubCtx, addr: int):
        ctx.set_s(0, 0.0)
    h.run_both(
        0x0173cbd0,
        x_in={0: vec},
        mem_init={
            vec: f32p(1.0) + f32p(10.0) + f32p(20.0),
            0x042d0780: u64(x19),
            x19: u64(mgr),
            mgr + 0x78: u64(cfg),
            cfg + 0x38: f32p(0.0) + f32p(1.0) + f32p(1.0),
        },
        stubs={0x0320e5a0: stub_atan2f, 0x0320e590: stub_cosf_zero},
        check_hfa3=True,
        label="0173cbd0_cos0",
    )


def test_08_01f2c420(h: Harness):
    obj = HEAP_BASE + 0x1000
    def mk_stub(name):
        def _s(ctx: StubCtx, addr: int):
            ctx.log.append((name, ctx.get_x(0)))
        return _s
    stubs = {
        0x029a25c0: mk_stub("unlock_29a25c0"),
        0x01f41b80: mk_stub("tail_1f41b80"),
        0x01f41c00: mk_stub("tail_1f41c00"),
    }
    cases = [
        (0, 0, 1, 1),          # x19[0]==0 -> early exit
        (0x1111, 0, 1, 1),     # x19[8]==0 -> early exit
        (0x1111, 0x2222, 0, 0),  # w21=0, w22=0
        (0x1111, 0x2222, 1, 0),  # w21=1, w22=0 -> tail 1f41b80
        (0x1111, 0x2222, 2, 0),  # w21=2, w22=0 -> tail 1f41c00
        (0x1111, 0x2222, 1, 1),  # w21=1, w22=1 -> call + tail 1f41b80
        (0x1111, 0x2222, 2, 1),  # w21=2, w22=1 -> call + tail 1f41c00
        (0x1111, 0x2222, 3, 1),  # w21=3, w22=1 -> call + ret
    ]
    for idx, (p0, p1, w21, w22) in enumerate(cases):
        h.run_both(
            0x01f2c420,
            x_in={0: obj},
            mem_init={
                obj + 0x710: u64(p0) + u64(p1),
                obj + 0x26a40: u32(w21) + u8(w22),
            },
            stubs=stubs,
            label=f"01f2c420_{idx}",
        )


def test_09_0118f700(h: Harness):
    obj = HEAP_BASE + 0x1000
    tbl = obj + 8
    arr = HEAP_BASE + 0x1800
    bcsv_wrap = HEAP_BASE + 0x2000
    bcsv_hdr = HEAP_BASE + 0x3000
    valid_arr = HEAP_BASE + 0x2800
    g_init = HEAP_BASE + 0x5000
    g_cache = HEAP_BASE + 0x5100

    # Build a synthetic BCSV with 4 rows, stride=16, 3 fields, ext=1 (header 0x1c)
    # Field 1 has hash 0x5baf48a0, offset = 6
    fields = (
        u32(0x11111111) + u32(4) +
        u32(0x5baf48a0) + u32(6) +
        u32(0x22222222) + u32(8)
    )
    row_base_off = 0x1c + 3 * 8  # 0x34
    rows = bytearray()
    for r in range(4):
        row = bytearray(16)
        struct.pack_into("<I", row, 0, row_base_off + r * 16)  # back-offset to header
        row[6] = 1 if (r % 2 == 1) else 0
        rows.extend(row)

    bcsv_bytes = (
        u32(4) + u32(16) + u16(3) + u8(1) + b"\x00" * (0x1c - 11) +
        fields + bytes(rows)
    )

    base_mem = {
        0x042d7210: u64(g_init),
        0x042d7220: u64(g_cache),
        bcsv_wrap + 8: u64(bcsv_hdr),
        bcsv_hdr: bcsv_bytes,
    }

    # Path A: cached row array ([tbl+0x1c0] >= 1) + cold global init (g_init==0)
    for row_idx in [0, 1, 2, 3, 4]:
        m = dict(base_mem)
        m[tbl + 0x1c0] = i32(4)
        m[tbl + 0x1b0] = u32(4)
        m[tbl + 0x1b8] = u64(arr)
        m[arr] = b"".join(u64(bcsv_hdr + row_base_off + r * 16) for r in range(4))
        m[g_init] = u8(0)
        h.run_both(
            0x0118f700,
            x_in={0: obj, 1: row_idx},
            mem_init=m,
            check_ranges=[(g_init, 4), (g_cache, 0x38)],
            check_x0_w=True,
            label=f"0118f700_cached_cold_r{row_idx}",
        )

    # Path B: cached row array + already initialized cache
    for row_idx in [0, 1, 2, 3]:
        m = dict(base_mem)
        m[tbl + 0x1c0] = i32(4)
        m[tbl + 0x1b0] = u32(4)
        m[tbl + 0x1b8] = u64(arr)
        m[arr] = b"".join(u64(bcsv_hdr + row_base_off + r * 16) for r in range(4))
        m[g_init] = u8(1)
        m[g_cache + 0x24] = u32(6)
        h.run_both(
            0x0118f700,
            x_in={0: obj, 1: row_idx},
            mem_init=m,
            check_x0_w=True,
            label=f"0118f700_cached_warm_r{row_idx}",
        )

    # Path C: uncached BCSV path ([tbl+0x1c0] == 0) + valid_arr mask
    for row_idx in [0, 1, 2, 3, 5]:
        m = dict(base_mem)
        m[tbl + 0x1c0] = i32(0)
        m[tbl + 0xb0]  = u64(bcsv_wrap)
        m[tbl + 0xc8]  = u32(4)
        m[tbl + 0xd0]  = u64(valid_arr)
        m[valid_arr]   = bytes([1, 1, 0, 1])
        m[g_init]      = u8(1)
        m[g_cache + 0x24] = i32(-1)  # force lookup
        h.run_both(
            0x0118f700,
            x_in={0: obj, 1: row_idx},
            mem_init=m,
            check_ranges=[(g_cache, 0x38)],
            check_x0_w=True,
            label=f"0118f700_bcsv_r{row_idx}",
        )

    # Path D: field not found -> sets cache[+0x24] = -2, returns 0
    m = dict(base_mem)
    bcsv_nofield = bytearray(bcsv_bytes)
    struct.pack_into("<I", bcsv_nofield, 0x1c + 8, 0x99999999)
    m[bcsv_hdr] = bytes(bcsv_nofield)
    m[tbl + 0x1c0] = i32(4)
    m[tbl + 0x1b0] = u32(4)
    m[tbl + 0x1b8] = u64(arr)
    m[arr] = u64(bcsv_hdr + row_base_off)
    m[g_init] = u8(0)
    h.run_both(
        0x0118f700,
        x_in={0: obj, 1: 0},
        mem_init=m,
        check_ranges=[(g_cache, 0x38)],
        check_x0_w=True,
        label="0118f700_notfound",
    )


def test_10_03084330(h: Harness):
    cloth = HEAP_BASE + 0x1000
    state = HEAP_BASE + 0x1400
    consts = HEAP_BASE + 0x1800
    tls_key = HEAP_BASE + 0x1c00
    pos_arr = HEAP_BASE + 0x2000
    prv_arr = HEAP_BASE + 0x2400
    flg_arr = HEAP_BASE + 0x2800
    inv_arr = HEAP_BASE + 0x2c00
    ov_obj  = HEAP_BASE + 0x3000

    rng = random.Random(3084330)
    for mon_ret, cnt, use_ov in [(0, 0, False), (0, 6, False), (0xCAFE0000, 5, True)]:
        def stub_tls(ctx: StubCtx, addr: int, mr=mon_ret):
            ctx.log.append(("tls", ctx.get_x(0)))
            ctx.set_x(0, mr)
        def stub_beg(ctx: StubCtx, addr: int):
            ctx.log.append(("beg", ctx.get_x(0), ctx.get_x(1)))
        def stub_end(ctx: StubCtx, addr: int):
            ctx.log.append(("end", ctx.get_x(0), ctx.get_x(1)))

        pos_b = bytearray()
        prv_b = bytearray()
        flg_b = bytearray()
        inv_b = bytearray()
        for i in range(max(cnt, 1)):
            for _ in range(4):
                pos_b.extend(f32p(rng.uniform(-50.0, 50.0)))
                prv_b.extend(f32p(rng.uniform(-50.0, 50.0)))
            fval = [0, 1, 0x80000000, 0x80000001, 0][i % 5]
            flg_b.extend(u32(fval))
            inv_w = 0.0 if (i % 3 == 0) else rng.uniform(0.1, 2.0)
            inv_b.extend(f32p(0.0) + f32p(inv_w) + f32p(0.0) + f32p(0.0))

        h.run_both(
            0x03084330,
            x_in={0: cloth},
            mem_init={
                0x0432a848: u64(tls_key),
                tls_key: u16(0x42),
                0x043275e0: u64(consts),
                consts + 0x240: f32p(1e30) * 4,
                cloth + 0x18: u64(state),
                cloth + 0x20: u64(pos_arr),
                cloth + 0x28: i32(cnt),
                cloth + 0x30: u64(prv_arr),
                cloth + 0x258: u64(ov_obj if use_ov else 0),
                state + 0x40: u64(inv_arr),
                state + 0xe8: u64(flg_arr),
                state + 0x140 + 0x14: f32p(0.25),
                ov_obj + 0x14: f32p(0.75),
                pos_arr: bytes(pos_b),
                prv_arr: bytes(prv_b),
                flg_arr: bytes(flg_b),
                inv_arr: bytes(inv_b),
            },
            check_ranges=[(cloth + 0x60, 0x70)],
            stubs={0x02f86e40: stub_tls, 0x02fb7d70: stub_beg, 0x02fb7de0: stub_end},
            label=f"03084330_m{mon_ret:x}_n{cnt}_ov{int(use_ov)}",
        )


def test_11_030b59a0(h: Harness):
    cset = HEAP_BASE + 0x1000
    st   = HEAP_BASE + 0x1100
    tls_key = HEAP_BASE + 0x1200
    pos_arr = HEAP_BASE + 0x2000
    links   = HEAP_BASE + 0x3000

    rng = random.Random(0x030b59a0)
    # Early exits: s0 <= 0.0f
    for s0_v in [0.0, -0.0, -1.0]:
        h.run_both(0x030b59a0, x_in={0: cset, 1: st}, s_in={0: s0_v}, label=f"030b59a0_early_{s0_v}")

    for mon_ret, n_links in [(0, 0), (0, 8), (0xDEAD0000, 6)]:
        def stub_tls(ctx: StubCtx, addr: int, mr=mon_ret):
            ctx.log.append(("tls", ctx.get_x(0)))
            ctx.set_x(0, mr)
        def stub_beg(ctx: StubCtx, addr: int):
            ctx.log.append(("beg", ctx.get_x(0), ctx.get_x(1)))
        def stub_end(ctx: StubCtx, addr: int):
            ctx.log.append(("end", ctx.get_x(0), ctx.get_x(1)))

        pos_b = bytearray()
        for i in range(10):
            # Include coincident points (i==0,1) to exercise dist_sq==0 -> fcmle mask!
            if i == 1:
                pos_b.extend(pos_b[:16])
            else:
                for _ in range(4):
                    pos_b.extend(f32p(rng.uniform(-10.0, 10.0)))
        link_b = bytearray()
        for i in range(max(n_links, 1)):
            i0 = 0 if i == 0 else rng.randint(0, 9)
            i1 = 1 if i == 0 else rng.randint(0, 9)
            rest = rng.uniform(0.1, 8.0)
            stiff = rng.uniform(0.1, 1.0)
            link_b.extend(u16(i0) + u16(i1) + f32p(rest) + f32p(stiff))

        h.run_both(
            0x030b59a0,
            x_in={0: cset, 1: st},
            s_in={0: 0.75},
            mem_init={
                0x0432a848: u64(tls_key),
                tls_key: u16(0x11),
                st + 0x20: u64(pos_arr),
                cset + 0x28: u64(links),
                cset + 0x30: i32(n_links),
                pos_arr: bytes(pos_b),
                links: bytes(link_b),
            },
            check_ranges=[(pos_arr, 10 * 16)],
            stubs={0x02f86e40: stub_tls, 0x02fb7d70: stub_beg, 0x02fb7de0: stub_end},
            label=f"030b59a0_m{mon_ret:x}_n{n_links}",
        )


def test_12_030a31b0(h: Harness):
    op   = HEAP_BASE + 0x1000
    st   = HEAP_BASE + 0x1100
    st_d = HEAP_BASE + 0x1200
    tset = HEAP_BASE + 0x1300
    tls  = HEAP_BASE + 0x1500
    pairs = HEAP_BASE + 0x2000
    src   = HEAP_BASE + 0x2400
    pos   = HEAP_BASE + 0x2800
    prv   = HEAP_BASE + 0x2c00

    rng = random.Random(0x030a31b0)
    for has_prev in [0, 1]:
        for mon_ret, cnt in [(0, 0), (0, 5), (0xBEEF0000, 4)]:
            def stub_tls(ctx: StubCtx, addr: int, mr=mon_ret):
                ctx.log.append(("tls", ctx.get_x(0)))
                ctx.set_x(0, mr)
            def stub_beg(ctx: StubCtx, addr: int):
                ctx.log.append(("beg", ctx.get_x(0), ctx.get_x(1)))
            def stub_end(ctx: StubCtx, addr: int):
                ctx.log.append(("end", ctx.get_x(0), ctx.get_x(1)))

            pair_b = b"".join(u16(i) + u16((i * 2) % 8) for i in range(max(cnt, 1)))
            src_b = b"".join(f32p(rng.uniform(-5.0, 5.0)) for _ in range(8 * 4))
            pos_b = b"".join(f32p(rng.uniform(-5.0, 5.0)) for _ in range(8 * 4))
            prv_b = b"".join(f32p(rng.uniform(-5.0, 5.0)) for _ in range(8 * 4))
            mtx_b = b"".join(f32p(rng.uniform(-2.0, 2.0)) for _ in range(16))

            h.run_both(
                0x030a31b0,
                x_in={0: op, 1: st, 2: tset},
                mem_init={
                    0x0432a848: u64(tls),
                    tls: u16(0x7),
                    op + 0x48: u64(pairs),
                    op + 0x50: i32(cnt),
                    st + 0x18: u64(st_d),
                    st + 0x20: u64(pos),
                    st + 0x30: u64(prv),
                    st_d + 0x58: u32(has_prev),
                    tset + 0x18: u64(src),
                    tset + 0x24: u8(16),
                    tset + 0x90: mtx_b,
                    pairs: pair_b,
                    src: src_b,
                    pos: pos_b,
                    prv: prv_b,
                },
                check_ranges=[(pos, 8 * 16), (prv, 8 * 16)],
                stubs={0x02f86e40: stub_tls, 0x02fb7d70: stub_beg, 0x02fb7de0: stub_end},
                label=f"030a31b0_p{has_prev}_m{mon_ret:x}_n{cnt}",
            )


# ============================================================================
# Group B Tests (12 COLD RPL Monsters)
# ============================================================================

def test_13_01794d20(h: Harness):
    mgr = HEAP_BASE + 0x1000
    vt1 = HEAP_BASE + 0x2000
    vt2 = HEAP_BASE + 0x2100
    fn1 = STUB_BASE + 0x100
    fn2 = STUB_BASE + 0x200
    sub1 = HEAP_BASE + 0x3000
    sub2 = HEAP_BASE + 0x3100
    sub3 = HEAP_BASE + 0x3200

    def s1(ctx: StubCtx, addr: int):
        ctx.log.append(("v48_a", ctx.get_x(0)))
    def s2(ctx: StubCtx, addr: int):
        ctx.log.append(("v48_b", ctx.get_x(0)))

    mem = {
        mgr + 0x140: u32(0x12345678),
        mgr + 0x40 + 0 * 8: u64(sub1),
        mgr + 0x40 + 5 * 8: u64(sub2),
        mgr + 0x40 + 31 * 8: u64(sub3),
        sub1: u64(vt1),
        sub2: u64(vt2),
        sub3: u64(vt1),
        vt1 + 0x48: u64(fn1),
        vt2 + 0x48: u64(fn2),
    }
    h.run_both(
        0x01794d20,
        x_in={0: mgr},
        mem_init=mem,
        check_ranges=[(mgr + 0x140, 4)],
        stubs={fn1: s1, fn2: s2},
        label="01794d20_mixed",
    )

    # Verify static PC-table of 9 real 1-insn `ret` WorldMgr v48 slots against real main NSO!
    noop_pcs = [
        0x01661b70, 0x01660db0, 0x0173b880,
        0x0175e2f0, 0x0178df20, 0x01791640,
        0x01797c30, 0x0179cf20, 0x017a20b0,
    ]
    mem2 = {
        mgr + 0x140: u32(0xdeadbeef),
        vt1 + 0x48: u64(fn1),
        vt2 + 0x48: u64(fn2),
        sub1: u64(vt1),
        sub2: u64(vt2),
        mgr + 0x40 + 0 * 8: u64(sub1),
        mgr + 0x40 + 20 * 8: u64(sub2),
    }
    for idx, npc in enumerate(noop_pcs):
        vt_n = HEAP_BASE + 0x2200 + idx * 0x80
        sub_n = HEAP_BASE + 0x3400 + idx * 0x40
        mem2[vt_n + 0x48] = u64(npc)
        mem2[sub_n] = u64(vt_n)
        mem2[mgr + 0x40 + (idx + 2) * 8] = u64(sub_n)
    h.run_both(
        0x01794d20,
        x_in={0: mgr},
        mem_init=mem2,
        check_ranges=[(mgr + 0x140, 4)],
        stubs={fn1: s1, fn2: s2},
        label="01794d20_noop_ret_table",
    )


def test_14_01055e20(h: Harness):
    obj = HEAP_BASE + 0x1000
    arr = HEAP_BASE + 0x2000
    g_term = HEAP_BASE + 0x1800
    g_mgr_p = HEAP_BASE + 0x1810
    mgr_inst = HEAP_BASE + 0x1900
    prev_n = HEAP_BASE + 0x3000
    next_n = HEAP_BASE + 0x3100
    str_buf = HEAP_BASE + 0x3200

    def stub_c6870(ctx: StubCtx, addr: int):
        ctx.log.append(("c6870", ctx.get_x(0)))
    def stub_c7b90(ctx: StubCtx, addr: int):
        ctx.log.append(("c7b90", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
    def stub_memcpy(ctx: StubCtx, addr: int):
        dst, src, n = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
        if n:
            ctx.wr(dst, ctx.rd(src, n))
        ctx.set_x(0, dst)

    stubs = {0x010c6870: stub_c6870, 0x010c7b90: stub_c7b90, 0x0320e430: stub_memcpy}

    # Early exits: ptr==0 or cnt==0
    h.run_both(0x01055e20, x_in={0: obj}, mem_init={obj + 0x298: u64(0), obj + 0x290: u32(3)}, label="01055e20_null")
    h.run_both(0x01055e20, x_in={0: obj}, mem_init={obj + 0x298: u64(arr), obj + 0x290: u32(0)}, label="01055e20_zero")

    # 4 entries exercising all states:
    # e0: empty (both ptrs 0 -> skipped)
    # e1: active, state=1 -> transitions to state=2
    # e2: active, state=2 -> unlinks node, decs count, calls 10c7b90, copies string, clears +0xf8 & state=0
    # e3: active, state=0 -> no transition
    e0 = arr + 0 * 0x108
    e1 = arr + 1 * 0x108
    e2 = arr + 2 * 0x108
    e3 = arr + 3 * 0x108
    node_e2 = e2 + 8
    mem = {
        0x042d0660: u64(g_term),
        g_term: u8(0),
        0x042d05f8: u64(g_mgr_p),
        g_mgr_p: u64(mgr_inst),
        obj + 0x288: u32(10),
        obj + 0x28c: i32(8),
        obj + 0x290: u32(4),
        obj + 0x298: u64(arr),
        # e1
        e1 + 0x00: u8(1),
        e1 + 0x10: u64(0x5555),
        # e2
        e2 + 0x00: u8(2),
        e2 + 0x08: u64(prev_n),
        e2 + 0x10: u64(next_n),
        e2 + 0x68: u64(str_buf),
        e2 + 0x70: u32(16),
        e2 + 0xf8: u32(0x99),
        prev_n + 8: u64(node_e2),
        next_n + 0: u64(node_e2),
        str_buf: b"ABCDEFGH\x00" + b"\xAA" * 8,
        # e3
        e3 + 0x00: u8(0),
        e3 + 0x08: u64(0x7777),
    }
    h.run_both(
        0x01055e20,
        x_in={0: obj},
        mem_init=mem,
        check_ranges=[
            (obj + 0x288, 0x18),
            (arr, 4 * 0x108),
            (prev_n, 16),
            (next_n, 16),
            (str_buf, 16),
        ],
        stubs=stubs,
        label="01055e20_full",
    )


def _fieldcol_quad_stub(ctx: StubCtx, addr: int):
    # Log every arg + exact bytes of the 4 Vec3s and stack flags [sp], [sp+8]
    sp = ctx.get_sp()
    v1 = ctx.rd(ctx.get_x(1), 12)
    v2 = ctx.rd(ctx.get_x(2), 12)
    v3 = ctx.rd(ctx.get_x(3), 12)
    v4 = ctx.rd(ctx.get_x(4), 12)
    f0 = ctx.rd(sp, 1)[0]
    f8 = ctx.rd(sp + 8, 1)[0]
    ctx.log.append((
        "quad", ctx.get_x(0), v1.hex(), v2.hex(), v3.hex(), v4.hex(),
        ctx.get_x(5), ctx.get_x(6), ctx.get_x(7), f0, f8,
    ))


def test_15_011743b0(h: Harness):
    self_p = HEAP_BASE + 0x1000
    col_p  = HEAP_BASE + 0x2000
    h0_p   = HEAP_BASE + 0x8000
    h1_p   = HEAP_BASE + 0x8100
    gpos   = HEAP_BASE + 0x8200
    g_val  = HEAP_BASE + 0x8300

    base = {
        0x042d1c88: u64(g_val),
        g_val: u32(0x1357),
        self_p + 0x20: f32p(5.0),
        self_p + 0x28: f32p(0.5),
        gpos + 8: i32(3) + i32(-2),
    }

    cases = [
        # (w5, w6, col_flag, h0_3f, h1_3f, tag)
        (1, 0, 0, (1.0, 1.0, 1.0), (1.0, 1.0, 1.0), "sw1"),
        (2, 0, 0, (1.0, 1.0, 1.0), (1.0, 1.0, 1.0), "sw2"),
        (3, 0, 0, (1.0, 1.0, 1.0), (1.0, 1.0, 1.0), "sw3"),
        (4, 8, 1, (1.0, 1.0, 1.0), (1.0, 3.0, 3.0), "sw4_slope_attr8"),
        (4, 3, 1, (1.0, 1.0, 1.0), (1.0, 3.0, 3.0), "sw4_slope_attr3"),
        (4, 0, 0, (1.0, 1.0, 1.0), (1.0, 1.1, 1.1), "sw4_flat_hi"),
        (4, 0, 0, (3.0, 3.0, 3.0), (1.0, 1.0, 1.0), "sw4_flat_lo"),
        (4, 0, 0, (1.0, 2.0, 1.0), (1.0, 1.1, 1.1), "sw4_steep"),
        (0, 0x1c, 1, (1.0, 1.0, 1.0), (1.0, 3.0, 1.0), "def_slope_1c"),
        (0, 0, 0, (1.0, 1.0, 1.0), (1.0, -1.0, 1.0), "def_neg"),
        (0, 0, 0, (1.0, 1.0, 1.0), (0.0, 1.0, 1.0), "def_h1_steep"),
        (0, 0, 0, (1.0, 1.0, 1.0), (1.0, 1.0, 1.0), "def_noop"),
        (0, 0, 0, (1.0, 2.0, 1.0), (1.0, 1.0, 1.0), "def_h0_steep_noop"),
    ]
    for w5, w6, cf, h0v, h1v, tag in cases:
        m = dict(base)
        m[col_p + 0x4c99] = u8(cf)
        m[h0_p] = b"".join(f32p(v) for v in h0v)
        m[h1_p] = b"".join(f32p(v) for v in h1v)
        h.run_both(
            0x011743b0,
            x_in={0: self_p, 1: col_p, 2: h0_p, 3: h1_p, 4: gpos, 5: w5, 6: w6},
            mem_init=m,
            stubs={0x01176b10: _fieldcol_quad_stub},
            label=f"011743b0_{tag}",
        )


def _test_fieldcol_corner(h: Harness, pc: int, sub_a: int, sub_b: int, offs: tuple[int, int, int, int]):
    self_p = HEAP_BASE + 0x1000
    col_p  = HEAP_BASE + 0x2000
    h_p    = HEAP_BASE + 0x8000
    gpos   = HEAP_BASE + 0x8200
    g_val  = HEAP_BASE + 0x8300

    base = {
        0x042d1c88: u64(g_val),
        g_val: u32(0x2468),
        self_p + 0x20: f32p(5.0),
        self_p + 0x24: f32p(2.5),
        gpos + 8: i32(4) + i32(-3),
    }

    o0, o1, o2, o3 = offs  # d0 = h[o2]-h[o0], d1 = h[o3]-h[o1]
    def mk_h(v0, v1, v2, v3):
        buf = bytearray(0x40)
        for i in range(16):
            struct.pack_into("<f", buf, i * 4, float(i) * 0.1)
        struct.pack_into("<f", buf, o0, v0)
        struct.pack_into("<f", buf, o1, v1)
        struct.pack_into("<f", buf, o2, v2)
        struct.pack_into("<f", buf, o3, v3)
        return bytes(buf)

    for ret_a, ret_b, hvals, w4, w5, cf, tag in [
        (0, 0, (1.0, 1.0, 3.0, 1.0), 0, 5, 1, "pos_not8"),
        (0, 0, (1.0, 1.0, 3.0, 1.0), 0, 8, 1, "pos_attr8"),
        (0, 0, (1.0, 1.0, 1.0, 3.0), 0, 0x1c, 0, "pos_cf0"),
        (0, 0, (3.0, 1.0, 1.0, 1.0), 5, 0, 1, "neg_not8"),
        (0, 0, (1.0, 3.0, 1.0, 1.0), 8, 0, 1, "neg_attr8"),
        (1, 0, (1.0, 1.0, 1.5, 1.5), 0, 0, 0, "mid_subA1"),
        (2, 0, (1.0, 1.0, 1.5, 1.5), 0, 0, 0, "mid_subA2"),
        (0, 1, (1.0, 1.0, 1.5, 1.5), 0, 0, 0, "mid_subB1"),
        (0, 2, (1.0, 1.0, 1.5, 1.5), 0, 0, 0, "mid_subB2"),
        (0, 0, (1.0, 1.0, 1.5, 1.5), 0, 0, 0, "mid_none"),
    ]:
        def stub_a(ctx: StubCtx, addr: int, r=ret_a):
            ctx.log.append(("subA", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, r)
        def stub_b(ctx: StubCtx, addr: int, r=ret_b):
            ctx.log.append(("subB", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, r)
        m = dict(base)
        m[col_p + 0x4c99] = u8(cf)
        m[h_p] = mk_h(*hvals)
        h.run_both(
            pc,
            x_in={0: self_p, 1: col_p, 2: h_p, 3: gpos, 4: w4, 5: w5},
            mem_init=m,
            stubs={0x01176b10: _fieldcol_quad_stub, sub_a: stub_a, sub_b: stub_b},
            label=f"{pc:08x}_{tag}",
        )


def test_16_to_19_fieldcol_corners(h: Harness):
    _test_fieldcol_corner(h, 0x011758e0, 0x01178690, 0x01178050, (0x00, 0x08, 0x0c, 0x10))
    _test_fieldcol_corner(h, 0x01175d70, 0x01179310, 0x01178cd0, (0x0c, 0x14, 0x18, 0x1c))
    _test_fieldcol_corner(h, 0x01176200, 0x01179f90, 0x01179950, (0x18, 0x20, 0x24, 0x28))
    _test_fieldcol_corner(h, 0x01176680, 0x0117abf0, 0x0117a5c0, (0x24, 0x2c, 0x00, 0x04))


def test_20_02f5e6d0(h: Harness):
    comp    = HEAP_BASE + 0x1000
    res_obj = HEAP_BASE + 0x1200
    entries = HEAP_BASE + 0x1400
    c_inst  = HEAP_BASE + 0x2000
    c_arr   = HEAP_BASE + 0x2100
    c0      = HEAP_BASE + 0x2200
    c0_d    = HEAP_BASE + 0x2500
    c0_ops  = HEAP_BASE + 0x2700
    op_a    = HEAP_BASE + 0x2800
    op_b    = HEAP_BASE + 0x2840
    c0_map  = HEAP_BASE + 0x2900
    c0_st   = HEAP_BASE + 0x2a00
    sub_buf = HEAP_BASE + 0x3000
    hk_mem_p = HEAP_BASE + 0x3800
    hk_mem  = HEAP_BASE + 0x3900
    consts  = HEAP_BASE + 0x4000
    tset_arr = HEAP_BASE + 0x4400
    tset0   = HEAP_BASE + 0x4500
    ts_obj  = HEAP_BASE + 0x5000
    ts_buf1 = HEAP_BASE + 0x5400
    ts_buf2 = HEAP_BASE + 0x5800

    for inst_ret, flag_ret, sim_op_type, tag in [
        (0, 0, 8, "null_inst"),
        (c_inst, 1, 8, "full_ok"),
        (c_inst, 0, 5, "fail_no_sim"),
    ]:
        alloc_seq = [ts_buf1, ts_buf2]
        def s_2f65820(ctx: StubCtx, a: int):
            ctx.log.append(("2f65820", ctx.get_x(0)))
            ctx.set_x(0, res_obj)
        def s_305c020(ctx: StubCtx, a: int):
            ctx.log.append(("305c020",))
        def s_305c070(ctx: StubCtx, a: int, ir=inst_ret):
            ctx.log.append(("305c070", ctx.get_x(0)))
            ctx.set_x(0, ir)
        def s_2f66520(ctx: StubCtx, a: int, fr=flag_ret):
            ctx.log.append(("2f66520", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, fr)
        def s_2967940(ctx: StubCtx, a: int):
            ctx.log.append(("2967940", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            ctx.set_x(0, sub_buf)
        def s_3098840(ctx: StubCtx, a: int):
            ctx.log.append(("3098840", ctx.get_x(0)))
        def s_311d710(ctx: StubCtx, a: int):
            p = ctx.get_x(0)
            ctx.log.append(("311d710", ctx.rd(p, 0x20).hex()))
        def s_2f83570(ctx: StubCtx, a: int):
            ctx.log.append(("2f83570", ctx.get_x(0)))
            ctx.set_x(0, ts_obj)
        def s_2f6c750(ctx: StubCtx, a: int):
            # Emulate Havok reserve: update cap at [x5], return buffer based on cap field addr
            cnt = ctx.get_x(1)
            cap_p = ctx.get_x(5)
            ctx.log.append(("2f6c750", ctx.get_x(0), cnt, ctx.get_x(2), ctx.get_x(3), ctx.get_x(4)))
            ctx.wr(cap_p, u32(cnt))
            buf = ts_buf1 if cap_p == ts_obj + 0x24 else ts_buf2
            ctx.set_x(0, buf)
        def s_311cc80(ctx: StubCtx, a: int):
            ctx.log.append(("311cc80", ctx.get_x(0)))
        def s_305cc40(ctx: StubCtx, a: int):
            ctx.log.append(("305cc40", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
        def s_2f8d970(ctx: StubCtx, a: int):
            ctx.log.append(("2f8d970", ctx.get_x(0)))

        stubs = {
            0x02f65820: s_2f65820, 0x0305c020: s_305c020, 0x0305c070: s_305c070,
            0x02f66520: s_2f66520, 0x02967940: s_2967940, 0x03098840: s_3098840,
            0x0311d710: s_311d710, 0x02f83570: s_2f83570, 0x02f6c750: s_2f6c750,
            0x0311cc80: s_311cc80, 0x0305cc40: s_305cc40, 0x02f8d970: s_2f8d970,
        }
        id_mtx = b"".join(u64(0x1000 + k) for k in range(8))
        mem = {
            0x042d1060: u64(0xCAFEBABE),
            0x043276d8: u64(0x01234000),
            0x043275e8: u64(hk_mem_p),
            hk_mem_p: u64(hk_mem),
            0x043275e0: u64(consts),
            consts + 0x200: id_mtx,
            0x043275f0: u64(0x02345000),
            comp + 8: u64(0x5566),
            comp + 0x10: u32(2),
            comp + 0x18: u64(entries),
            c_inst + 0x40: u64(c_arr),
            c_inst + 0x48: i32(1),
            c_arr: u64(c0),
            c0 + 0x18: u64(c0_d),
            c0 + 0x158: u64(c0_map),
            c0 + 0x160: i32(1),
            c0 + 0x240: u64(c0_st),
            c0_st + 0x10: u32(0x777),
            c0_d + 0x88: u64(c0_ops),
            c0_d + 0x90: i32(2),
            c0_ops: u64(op_a) + u64(op_b),
            op_a + 0x24: u32(5),
            op_b + 0x24: u32(sim_op_type),
            c0_map: u32(1) + u32(0) + u64(0x667788),
            res_obj + 0x40: u64(tset_arr),
            res_obj + 0x48: i32(1),
            tset_arr: u64(tset0),
            tset0 + 0x24: i32(2),
        }
        h.run_both(
            0x02f5e6d0,
            x_in={0: comp, 1: 1, 2: 0x9999},
            mem_init=mem,
            check_ranges=[(entries, 2 * 0x48), (sub_buf, 0x40), (ts_obj, 0x38), (ts_buf1, 0x80), (ts_buf2, 0x80)],
            stubs=stubs,
            check_x0_w=True,
            label=f"02f5e6d0_{tag}",
        )


def test_21_02b4c7c0(h: Harness):
    scn    = HEAP_BASE + 0x1000
    x26    = HEAP_BASE + 0x1800
    prof_p = HEAP_BASE + 0x2000
    prof   = HEAP_BASE + 0x2020
    dyn_p  = HEAP_BASE + 0x2100
    dyn    = HEAP_BASE + 0x2120
    b0_obj = HEAP_BASE + 0x2200
    ctx_o  = HEAP_BASE + 0x2300
    ctx_vt = HEAP_BASE + 0x2600
    tgt_p  = HEAP_BASE + 0x2700
    tgt    = HEAP_BASE + 0x2800
    lay_arr = HEAP_BASE + 0x3000
    lay0   = HEAP_BASE + 0x3100
    lay1   = HEAP_BASE + 0x3d00
    lay_vt = HEAP_BASE + 0x4900
    g1     = HEAP_BASE + 0x4a00
    rtti1  = HEAP_BASE + 0x4a10
    g2     = HEAP_BASE + 0x4a20
    rtti2  = HEAP_BASE + 0x4a30
    g3     = HEAP_BASE + 0x4a40
    rtti3  = HEAP_BASE + 0x4a50
    aa0_p  = HEAP_BASE + 0x4a60
    aa0    = HEAP_BASE + 0x4a70
    a768_p = HEAP_BASE + 0x4a80
    a768   = HEAP_BASE + 0x4a90
    d60_p  = HEAP_BASE + 0x4aa0
    d60    = HEAP_BASE + 0x4ab0
    f48_p  = HEAP_BASE + 0x4b00
    a790_p = HEAP_BASE + 0x4b10

    fn_ctx_rtti = STUB_BASE + 0x300
    fn_lay_rtti = STUB_BASE + 0x310
    fn_lay_v88  = STUB_BASE + 0x320
    fn_prof_pop = STUB_BASE + 0x330
    fn_prof_push = STUB_BASE + 0x340
    prof_inner  = HEAP_BASE + 0x4c00
    prof_ivt    = HEAP_BASE + 0x4c40

    def mk_log1(name, ret=0):
        def _f(ctx: StubCtx, addr: int):
            ctx.log.append((name, ctx.get_x(0)))
            if ret is not None:
                ctx.set_x(0, ret)
        return _f

    def mk_log2(name, ret=0):
        def _f(ctx: StubCtx, addr: int):
            ctx.log.append((name, ctx.get_x(0), ctx.get_x(1)))
            if ret is not None:
                ctx.set_x(0, ret)
        return _f

    def stub_guard_acq(ctx: StubCtx, addr: int):
        ctx.log.append(("guard_acq", ctx.get_x(0)))
        ctx.set_x(0, 1)

    def stub_guard_rel(ctx: StubCtx, addr: int):
        ctx.log.append(("guard_rel", ctx.get_x(0)))
        ctx.wr(ctx.get_x(0), u8(1))

    def stub_lay_rtti(ctx: StubCtx, addr: int):
        r = ctx.get_x(1)
        ctx.log.append(("lay_rtti", ctx.get_x(0), r))
        # Match rtti2 -> 1, rtti3 -> 0 so vtable[+0x88] runs too!
        ctx.set_x(0, 1 if r == rtti2 else 0)

    def stub_prof_push(ctx: StubCtx, addr: int):
        ctx.log.append(("prof_push", ctx.get_x(0), ctx.rd(ctx.get_x(1), 16).hex(), ctx.rd(ctx.get_x(2), 16).hex()))

    stubs = {
        0x02b447c0: mk_log1("2b447c0", None),
        0x02a08200: mk_log1("2a08200", None),
        0x02ad0410: mk_log2("2ad0410", None),
        0x02aeb550: mk_log2("2aeb550", None),
        0x02ac1100: mk_log1("2ac1100", None),
        0x0320e3e0: stub_guard_acq,
        0x0320e3f0: stub_guard_rel,
        fn_ctx_rtti: mk_log2("ctx_rtti", 1),
        fn_lay_rtti: stub_lay_rtti,
        fn_lay_v88:  mk_log1("lay_v88", 0),
        fn_prof_pop: mk_log1("prof_pop", None),
        fn_prof_push: stub_prof_push,
    }

    for mode_cur, mode_prev, dyn_res_flag, f465, g_init_val, prof_en, dim_w, tag in [
        (0, 0, 1, 1, 1, 0, 960, "m0_same_res1"),
        (1, 0, 1, 0, 0, 0, 960, "m1_chg_res0_coldguard"),
        (1, 1, 1, 0, 1, 1, 1600, "m1_same_wide_prof"),
        (2, 1, 0, 0, 1, 0, 960, "m2_chg"),
    ]:
        mem = {
            0x0431a6e8: u64(prof_p),
            prof_p: u64(prof),
            prof + 0x90: u32(prof_en),
            prof + 0x94: u8(prof_en),
            prof + 0x98: u64(prof_inner),
            prof_inner: u64(prof_ivt),
            prof_ivt + 0x10: u64(fn_prof_push),
            prof_ivt + 0x18: u64(fn_prof_pop),
            0x042e8158: u64(HEAP_BASE + 0x4b40),
            HEAP_BASE + 0x4b40: u64(x26),
            0x042e70c0: u64(dyn_p),
            dyn_p: u64(dyn),
            0x043192f0: u64(g1), g1: u8(g_init_val),
            0x043192f8: u64(rtti1),
            0x04319320: u64(0x11110000),
            0x0431afd0: u64(0x77778888),
            0x042e8160: u64(g2), g2: u8(g_init_val),
            0x042e8168: u64(rtti2),
            0x042e8170: u64(0x22220000),
            0x042e8230: u64(g3), g3: u8(g_init_val),
            0x042e8238: u64(rtti3),
            0x042e8248: u64(0x33330000),
            0x042e8aa0: u64(aa0_p), aa0_p: u64(aa0),
            0x0431a768: u64(a768_p), a768_p: u64(a768),
            0x042d4d60: u64(d60_p), d60_p: u64(d60), d60 + 0x58: u64(0x998877),
            0x04319be0: u64(HEAP_BASE + 0x4b50), HEAP_BASE + 0x4b50: u64(0x1234),
            0x0431af48: u64(f48_p), f48_p: u64(0x5678),
            0x0431a790: u64(a790_p), a790_p: u64(0x9abc),
            # scn fields
            scn + 0xb0: u64(b0_obj),
            b0_obj + 0x40: u64(ctx_o),
            ctx_o: u64(ctx_vt),
            ctx_vt: u64(fn_ctx_rtti),
            ctx_o + 0x242: u8(1),
            scn + 0x338: u64(lay0),
            scn + 0x340: u64(lay0),
            scn + 0x348: u64(lay1),
            scn + 0x368: i32(1280) + i32(720),
            scn + 0x3a8: i32(1280) + i32(720),
            scn + 0x5d0: i32(dim_w) + i32(720),
            scn + 0x465: u8(f465),
            scn + 0x468: u32(0x03 | (0x01000000 if dyn_res_flag else 0) | 0x40),
            scn + 0x46c: u32(0x20),
            scn + 0x470: u32(0x400),
            scn + 0x480: u32(mode_cur),
            scn + 0x484: u32(mode_prev),
            scn + 0x488: u32(5),
            scn + 0x48c: u8(1),
            scn + 0x490: u32(0x03),
            # x26 fields
            x26 + 0x10: i32(2),
            x26 + 0x18: u64(tgt_p),
            tgt_p: u64(tgt),
            x26 + 0x20: i32(2),
            x26 + 0x28: u64(lay_arr),
            x26 + 0x518: u32(1),
            lay_arr: u64(lay0) + u64(lay1),
            lay0: u64(lay_vt), lay0 + 0x90: u8(0) + u8(0xff), lay0 + 0xaa4: u16(0x40),
            lay1: u64(lay_vt), lay1 + 0x90: u8(1) + u8(0),    lay1 + 0xaa4: u16(0x40),
            lay_vt + 0x10: u64(fn_lay_rtti),
            lay_vt + 0x88: u64(fn_lay_v88),
        }
        h.run_both(
            0x02b4c7c0,
            x_in={0: scn},
            mem_init=mem,
            check_ranges=[
                (scn + 0x338, 0x20),
                (scn + 0x368, 8),
                (scn + 0x468, 0x30),
                (scn + 0x4c8, 8),
                (ctx_o + 0x160, 0x10),
                (ctx_o + 0x240, 4),
                (tgt + 0x6c0, 8),
                (tgt + 0x710, 4),
                (lay0 + 0xaa4, 4),
                (lay1 + 0xaa4, 4),
                (x26 + 0x190, 4),
                (rtti1, 8), (rtti2, 8), (rtti3, 8),
            ],
            stubs=stubs,
            label=f"02b4c7c0_{tag}",
        )


def test_22_02b4e5b0(h: Harness):
    h.run_both(0x02b4e5b0, x_in={0: 0x1234}, label="02b4e5b0_noop")


def test_23_0149aab0(h: Harness):
    obj   = HEAP_BASE + 0x1000
    x19   = HEAP_BASE + 0x1200
    tbl   = HEAP_BASE + 0x1400
    actor = HEAP_BASE + 0x2000
    act_vt = HEAP_BASE + 0x2100
    comp  = HEAP_BASE + 0x2200
    id_box = HEAP_BASE + 0x3000
    g_guard = HEAP_BASE + 0x3100
    g_rtti  = HEAP_BASE + 0x3110
    fn_rtti = STUB_BASE + 0x400

    def s_a13760(ctx: StubCtx, a: int):
        ctx.log.append(("a13760",))
    def s_63cc00(ctx: StubCtx, a: int):
        ctx.log.append(("63cc00", ctx.get_x(1), ctx.get_x(2)))
        ctx.set_x(0, id_box)
    def s_03fef0(ctx: StubCtx, a: int):
        sp0 = ctx.get_x(0)
        ctx.log.append(("03fef0", ctx.get_x(2), ctx.get_x(3)))
        ctx.wr(sp0, u64(actor) + u8(1) + u8(0) + u8(1))
    def s_rtti(ctx: StubCtx, a: int):
        ctx.log.append(("rtti", ctx.get_x(0), ctx.get_x(1)))
        ctx.set_x(0, 1)
    def s_4a43c0(ctx: StubCtx, a: int):
        ctx.log.append(("4a43c0", ctx.get_x(0)))
        ctx.set_x(0, 1)
    def s_059400(ctx: StubCtx, a: int):
        ctx.log.append((
            "059400", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
            ctx.rd(ctx.get_x(3), 12).hex(),
            ctx.rd(ctx.get_x(4), 16).hex(),
            ctx.get_x(5),
        ))
        ctx.set_x(0, 3)  # check `and w0, w0, #1`!
    def s_ga(ctx: StubCtx, a: int):
        ctx.log.append(("ga", ctx.get_x(0)))
        ctx.set_x(0, 1)
    def s_gr(ctx: StubCtx, a: int):
        ctx.log.append(("gr", ctx.get_x(0)))
        ctx.wr(ctx.get_x(0), u8(1))

    stubs = {
        0x01a13760: s_a13760, 0x0163cc00: s_63cc00, 0x0103fef0: s_03fef0,
        fn_rtti: s_rtti, 0x014a43c0: s_4a43c0, 0x01059400: s_059400,
        0x0320e3e0: s_ga, 0x0320e3f0: s_gr,
    }

    base = {
        0x042e2100: u64(0x55550000),
        0x042d1610: u64(g_guard), g_guard: u8(1),
        0x042d1618: u64(g_rtti),
        0x042d0520: u64(0x66660000),
        0x042e22d0: u64(tbl),
        tbl + 2 * 0x28 + 0x10: f32p(0.1) + f32p(0.2) + f32p(0.3),
        id_box: u32(42),
        actor: u64(act_vt), actor + 0x60: u64(comp),
        act_vt + 0x20: u64(fn_rtti),
        comp + 0x8f8: u32(1 << 9),
        obj + 0xa4: f32p(1.0) + f32p(0.5) + f32p(0.25) + f32p(0.75),
        obj + 0xb4: f32p(0.8) + f32p(0.6),
    }

    cases = [
        (0x100, 0, 0, 0, 0, 0, "skip_bit8"),
        (0x8,   0, 0, 0, 0, 0, "skip_bit3"),
        (0x0,   0, 0, 2, 0x02, 0, "k0_fade_slot2"),
        (0x0,   0, 0, -1, 0x00, 0x19, "k0_neg_c8_19"),
        (0x0,   0, 0, -1, 0x00, 0x10, "k0_neg_ok"),
        (0x0,   0, 1, 0, 0x00, 0, "k1"),
        (0x0,   0, 2, 2, 0x00, 0, "k2_slot2"),
        (0x0,   0, 2, -1, 0x00, 0, "k2_neg"),
        (0x0,   0, 3, 0, 0x00, 0, "k3"),
        (0x4,   0, 1, 0, 0x00, 0, "bit2_actor_pass"),
    ]
    for flg, w2, kind, slot_s, b_d2, c8, tag in cases:
        m = dict(base)
        m[obj + 0xc4] = u32(kind)
        m[obj + 0xc8] = u32(c8)
        m[obj + 0xd0] = u64(flg | (b_d2 << 16))
        m[obj + 0xdc] = u8(4)
        m[obj + 0xe0] = u8(slot_s & 0xFF)
        h.run_both(
            0x0149aab0,
            x_in={0: obj, 1: x19, 2: w2, 3: 0x3333},
            s_in={0: 0.25},
            mem_init=m,
            check_ranges=[(obj + 0xb4, 0x30)],
            stubs=stubs,
            check_x0_w=True,
            label=f"0149aab0_{tag}",
        )


def test_24_02ae7b10(h: Harness):
    x21 = HEAP_BASE + 0x1000
    x19 = HEAP_BASE + 0x1400
    x22 = HEAP_BASE + 0x1800
    x13 = HEAP_BASE + 0x2000
    mdl = HEAP_BASE + 0x3000
    mats = HEAP_BASE + 0x3400
    ubo_arr = HEAP_BASE + 0x3800
    ubo_sub = HEAP_BASE + 0x3900
    utbl = HEAP_BASE + 0x3c00
    pass_o = HEAP_BASE + 0x4000
    frust_a = HEAP_BASE + 0x4100
    sub_arr = HEAP_BASE + 0x4800
    sub_p   = HEAP_BASE + 0x4900
    dst_b   = HEAP_BASE + 0x4a00
    shp     = HEAP_BASE + 0x4c00
    meshes  = HEAP_BASE + 0x4d00
    lod_arr = HEAP_BASE + 0x5000
    fn_ind_p = HEAP_BASE + 0x5800
    fn_ind   = STUB_BASE + 0x500

    for adc_ret, b25a, w23, fast_ok, use_ind, tag in [
        (0, 0x1f, 0x0f, True, False, "adc_fail"),
        (1, 0x18, 0x08, True, False, "ubo_and_bit3"),
        (1, 0x05, 0x05, True, False, "bit2_and_fast"),
        (1, 0x01, 0x01, False, False, "slow_frust"),
        (1, 0x00, 0x00, False, False, "direct_draw"),
        (1, 0x00, 0x00, False, True,  "indirect_draw"),
    ]:
        frust_calls = [0]
        def s_adc(ctx: StubCtx, a: int, r=adc_ret):
            ctx.log.append(("adc4e0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))
            ctx.set_x(0, r)
        def s_e8410(ctx: StubCtx, a: int):
            ctx.log.append(("e8410", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            ctx.set_x(0, 1)
        def s_8fa0e0(ctx: StubCtx, a: int):
            ctx.log.append(("8fa0e0", ctx.get_x(0)))
            ctx.wr(ctx.get_x(1), u64(0xABC0) + u64(0xDEF0))
        def s_8fa790(ctx: StubCtx, a: int):
            ctx.log.append(("8fa790", ctx.get_x(0), ctx.get_x(1), ctx.rd(ctx.get_x(2), 16).hex(), ctx.get_x(3), ctx.get_x(4)))
        def s_e82f0(ctx: StubCtx, a: int):
            ctx.log.append(("e82f0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
        def s_963cf0(ctx: StubCtx, a: int):
            ctx.log.append(("963cf0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            # Copy range table into dst_b
            ctx.wr(ctx.get_x(0), u16(10) + u16(3) + u16(0) + u16(0) + u16(0))
        def s_953320(ctx: StubCtx, a: int):
            ctx.log.append(("953320", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4)))
        def s_965ca0(ctx: StubCtx, a: int):
            it_p = ctx.get_x(1)
            step = struct.unpack("<I", ctx.rd(it_p + 0x10, 4))[0] + 1
            ctx.wr(it_p + 0x10, u32(step))
            ctx.log.append(("965ca0", ctx.get_x(0), ctx.get_x(2), ctx.get_x(3), step))
            if step <= 2:
                ctx.wr(it_p + 8, u32(step * 10) + u32(5))
                ctx.set_x(0, 1)
            else:
                ctx.set_x(0, 0)
        def s_ind(ctx: StubCtx, a: int):
            ctx.log.append(("ind", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))

        stubs = {
            0x02adc4e0: s_adc, 0x02ae8410: s_e8410, 0x028fa0e0: s_8fa0e0,
            0x028fa790: s_8fa790, 0x02ae82f0: s_e82f0, 0x02963cf0: s_963cf0,
            0x02953320: s_953320, 0x02965ca0: s_965ca0, fn_ind: s_ind,
        }

        mem = {
            0x042e71c8: u64(fn_ind_p), fn_ind_p: u64(fn_ind),
            x21 + 8: u64(mdl),
            x21 + 0x14: u16(1),
            x21 + 0x230: u32(0x00000004),  # slot=1 -> shift 2 -> bits=1 -> idx = (1<<2)|1 = 5
            x21 + 0x248: u64(sub_arr),
            x21 + 0x250: u64(0x7777),
            x21 + 0x25a: u8(b25a) + u8(4),  # b25b=4 > w20=1
            x19 + 0x10: u64(pass_o),
            x19 + 0x18: u64(x22),
            x19 + 0x20: u8(0) + u8(1),      # +0x20=0, +0x21=1
            x19 + 0x36: u16(0x20 if use_ind else 0x00),
            x19 + 0x39: u8(0 if fast_ok else 1),
            x19 + 0x1c0: u64(x13),
            x19 + 0x258: u64(dst_b),
            x19 + 0x260: u32(64),
            x22 + 0xc0: u64(0x8888),
            x13 + 8: u64(shp),
            x13 + 5 * 0x38 + 0x28: u64(utbl),
            x13 + 0xe10: u64(lod_arr),
            lod_arr + 1 * 0x260 + 0x258: u8(1 if use_ind else 0),
            mdl + 0x118: u64(mats),
            mdl + 0x2e5: u8(1),
            mats + 1 * 0x70 + 8: u32(0xe),
            mats + 1 * 0x70 + 0x48: u64(ubo_arr),
            ubo_arr + 2 * 8: u64(ubo_sub),
            utbl + 0: u8(1),
            utbl + 0x10: u32(0x33) + u32(0x44) + u8(2),
            pass_o + 0xc: u8(0),
            pass_o + 0x18: u64(frust_a),
            sub_arr + 0: u64(sub_p) + u64(0x5555) + u8(1),  # +0x10 == w20(1)
            sub_p: u16(0) + u16(2) + u16(1) + u16(0) + u16(0),
            shp + 0x18: u64(meshes),
            shp + 0x5b: u8(1),
            meshes + 1 * 0x38 + 0x34: u16(4),
        }
        h.run_both(
            0x02ae7b10,
            x_in={0: x21, 1: x19, 2: 1, 3: w23},
            mem_init=mem,
            check_ranges=[(x19 + 0x36, 2), (dst_b, 16)],
            stubs=stubs,
            label=f"02ae7b10_{tag}",
        )


def test_25_to_27_wave_j_model_inst(h: Harness):
    """25-27. Wave J callees of 0x02ae7b10: 0x029ca9b0, 0x02ae8410, 0x02ae82f0."""
    # 25. 0x029ca9b0: agl::driver::NVN::setPrimitiveRestart
    ctx_cb = HEAP_BASE + 0x1000
    s_pr = struct.unpack_from("<Q", h.main_img_clean, 0x04318798 - MAIN_BASE)[0]
    for w2_v in (0, 0xFFFF, 0xFFFFFFFF):
        h.run_both(
            0x029ca9b0, x_in={0: HEAP_BASE + 0x1100, 1: ctx_cb, 2: w2_v},
            mem_init={ctx_cb + 0xc0: u64(0x06450000), s_pr: u64(STUB_BASE + 0x600)},
            stubs={STUB_BASE + 0x600: lambda ctx, pc: ctx.log.append((pc, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))},
            label=f"029ca9b0_w2={w2_v:x}",
        )

    # 26. 0x02ae8410: gsys::ModelInstance::bindUniformBlock
    inst = HEAP_BASE + 0x1200
    arr = HEAP_BASE + 0x1400
    ubo0 = HEAP_BASE + 0x1800
    ubo1 = HEAP_BASE + 0x1900
    for tag, slot2c, cnt, w2_i, w3_i in [
        ("neg1", 0xFFFFFFFF, 2, 0, 0),
        ("in_bounds", 5, 2, 1, 3),
        ("oob_clamp", 7, 2, 5, 2),
    ]:
        h.run_both(
            0x02ae8410, x_in={0: inst, 1: ctx_cb, 2: w2_i, 3: w3_i},
            mem_init={
                inst + 0x08: u32(cnt),
                inst + 0x10: u64(arr),
                inst + 0x2c: u32(slot2c),
                arr + 0x00: u64(ubo0) + u32(0x100) + u32(0) + u64(0x40),
                arr + 0x20: u64(ubo1) + u32(0x200) + u32(0) + u64(0x80),
                ubo0 + 0x70: u64(0x10001000),
                ubo1 + 0x70: u64(0x20002000),
            },
            stubs={0x01661000: lambda ctx, pc: ctx.log.append((
                pc, ctx.get_x(0), ctx.get_x(1),
                struct.unpack("<Q", ctx.rd(ctx.get_x(2), 8))[0],
                ctx.get_x(3), ctx.get_x(4), ctx.get_x(5),
            ))},
            check_x0=True, label=f"02ae8410_{tag}",
        )

    # 27. 0x02ae82f0: gsys::ModelInstance::drawIndirect
    drv_slot = struct.unpack_from("<Q", h.main_img_clean, 0x0430dda0 - MAIN_BASE)[0]
    s_draw = struct.unpack_from("<Q", h.main_img_clean, 0x043187d0 - MAIN_BASE)[0]
    for w2_i in (0, 1, 5):
        h.run_both(
            0x02ae82f0, x_in={0: inst, 1: ctx_cb, 2: w2_i},
            mem_init={
                drv_slot: u64(HEAP_BASE + 0x2000),
                s_draw: u64(STUB_BASE + 0x608),
                ctx_cb + 0xc0: u64(0x06450000),
                inst + 0x08: u32(2),
                inst + 0x10: u64(arr),
                inst + 0x28: u32(2),
                inst + 0x30: u32(0xFFFF),
                arr + 0x00: u64(ubo0) + u64(0x100),
                arr + 0x20: u64(ubo1) + u64(0x200),
                ubo0 + 0x70: u64(0x30000000),
                ubo1 + 0x70: u64(0x40000000),
            },
            stubs={
                0x029ca9b0: lambda ctx, pc: ctx.log.append((pc, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
                STUB_BASE + 0x608: lambda ctx, pc: ctx.log.append((pc, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4))),
            },
            label=f"02ae82f0_w2={w2_i}",
        )


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    if not main_nso.exists():
        print(f"ERROR: main NSO not found at {main_nso}")
        sys.exit(1)

    with tempfile.TemporaryDirectory(prefix="t27_test_") as td:
        lib = compile_host_lib(Path(td))
        n = lib.test_t27_count()
        pcs = [lib.test_t27_pc(i) for i in range(n)]
        print(f"Loaded t27_cold_leaves table: {n} PCs -> {[f'0x{p:08x}' for p in pcs]}")
        assert n == 27, f"Expected 27 PCs, got {n}"

        h = Harness(main_nso, lib)
        tests = [
            ("01. 0x02abd160", test_01_02abd160),
            ("02. 0x02990780", test_02_02990780),
            ("03. 0x0298b400", test_03_0298b400),
            ("04. 0x029da180", test_04_029da180),
            ("05. 0x01f59280", test_05_01f59280),
            ("06. 0x02c4cda0", test_06_02c4cda0),
            ("07. 0x0173cbd0", test_07_0173cbd0),
            ("08. 0x01f2c420", test_08_01f2c420),
            ("09. 0x0118f700", test_09_0118f700),
            ("10. 0x03084330", test_10_03084330),
            ("11. 0x030b59a0", test_11_030b59a0),
            ("12. 0x030a31b0", test_12_030a31b0),
            ("13. 0x01794d20", test_13_01794d20),
            ("14. 0x01055e20", test_14_01055e20),
            ("15. 0x011743b0", test_15_011743b0),
            ("16-19. 0x011758e0/5d70/6200/6680", test_16_to_19_fieldcol_corners),
            ("20. 0x02f5e6d0", test_20_02f5e6d0),
            ("21. 0x02b4c7c0", test_21_02b4c7c0),
            ("22. 0x02b4e5b0", test_22_02b4e5b0),
            ("23. 0x0149aab0", test_23_0149aab0),
            ("24. 0x02ae7b10", test_24_02ae7b10),
            ("25-27. Wave J ModelInst callees", test_25_to_27_wave_j_model_inst),
        ]
        for name, fn in tests:
            before = h.passed
            fn(h)
            print(f"  [PASS] {name:34s} ({h.passed - before:2d} cases, 0 ULP, 0 RAM diffs)")

        print(f"\nALL {h.passed} UNICORN DIFFERENTIAL CASES PASSED ACROSS ALL {n} TIER-27 PCs!")


if __name__ == "__main__":
    main()
