#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t28_world_hot.c (42 registered PCs):

   1. 0x01fe5dc0: Scene::calc orchestrator (101i, 5.56% self / 7.34% incl)
   2. 0x02ae7b00: gsys::Model::setFlag258 (2i pure leaf, 0.68% self)
   3. 0x010317d0: ClothComponent::getParam10 (6i pure leaf, 0.89% self)
   4. 0x01044c70: ModelComponent::vfn_1b8 (35i, 4.41% incl)
   5. 0x01f41b80: LockGuard::unlockPair (16i, 0.65% PC)
   6. 0x01047660: Frustum::isSphereInside (94i pure FP leaf, 0.35% PC)
   7. 0x0149a930: FieldObj::updateTimerAndDrift (94i, 0.74% self)
   8. 0x011889b0: FieldGrid::queryRegion (72i, 0.30% self)
   9. 0x01175600: FieldCol::queryEdgeWall2 (184i, 0.57% self)
  10. 0x01172c60: FieldCol::getGroundHeight (257i, 0.43% self)
  11. 0x01760550: WorldField::bindAndDraw (200i, 0.40% self / 0.59% PC)
  12. 0x01748120: WorldField::stageUniformBlocks (301i, 0.44% Isl / 0.85% Tit)
  13..14. Renderer::calc (0x02a2ac80) & Renderer::draw (0x02a2b0c0)
  15..21. 7 ModelScene stage pushers (0x02ad0c80..0x02ad0ed0)
  22..29. 8 ModelScene inner helpers (0x02aef8a0..0x02af1350 incl. 0x02aef960)
  30..42. 13 tiny MainScene::calc callees (0x010b2540..0x01b12d30)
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
#include "game_hot_hle_t28_world_hot.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t28_count(void) {
    uint32_t n = 0;
    game_hot_hle_t28_world_hot_entries(&n);
    return n;
}

uint32_t test_t28_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t28_world_hot_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t28_world_hot_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t28_world_hot_test.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t28_world_hot.c"),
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
    lib.test_t28_count.restype = ctypes.c_uint32
    lib.test_t28_pc.argtypes = [ctypes.c_uint32]
    lib.test_t28_pc.restype = ctypes.c_uint32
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
    def __init__(self, get_x, set_x, get_s, set_s, get_s_bits, set_s_bits, get_sp, get_lr, rd, wr, log):
        self.get_x = get_x
        self.set_x = set_x
        self.get_s = get_s
        self.set_s = set_s
        self.get_s_bits = get_s_bits
        self.set_s_bits = set_s_bits
        self.get_sp = get_sp
        self.get_lr = get_lr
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

    def rd_clean64(self, va: int) -> int:
        off = va - MAIN_BASE
        return struct.unpack_from("<Q", self.main_img_clean, off)[0]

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

        def uc_get_x(r): return self.mu.reg_read(UC_XREGS[r])
        def uc_set_x(r, v): self.mu.reg_write(UC_XREGS[r], v & 0xFFFFFFFFFFFFFFFF)
        def uc_get_s_bits(r): return self.mu.reg_read(UC_QREGS[r]) & 0xFFFFFFFF
        def uc_set_s_bits(r, u): self.mu.reg_write(UC_QREGS[r], u & 0xFFFFFFFF)
        def uc_get_s(r): return bits_f32(uc_get_s_bits(r))
        def uc_set_s(r, val): uc_set_s_bits(r, f32_bits(val))
        def uc_get_sp(): return self.mu.reg_read(UC_ARM64_REG_SP)
        def uc_get_lr(): return self.mu.reg_read(UC_ARM64_REG_X30)
        def uc_rd(a, sz): return bytes(self.mu.mem_read(a, sz))
        def uc_wr(a, b): self.mu.mem_write(a, b)

        uc_ctx = StubCtx(uc_get_x, uc_set_x, uc_get_s, uc_set_s, uc_get_s_bits, uc_set_s_bits,
                         uc_get_sp, uc_get_lr, uc_rd, uc_wr, uc_log)

        hooks = []
        for s_addr, s_fn in stubs.items():
            def _make_hook(fn, sa):
                def _hook(uc, address, size, user_data):
                    fn(uc_ctx, sa)
                    lr = uc.reg_read(UC_ARM64_REG_X30)
                    uc.reg_write(UC_ARM64_REG_PC, lr)
                return _hook
            hooks.append((s_addr, self.mu.hook_add(UC_HOOK_CODE, _make_hook(s_fn, s_addr), begin=s_addr, end=s_addr)))
            self.mu.ctl_remove_cache(s_addr, s_addr + 4)

        for r in range(9):
            self.mu.reg_write(UC_XREGS[r], x_in.get(r, 0) & 0xFFFFFFFFFFFFFFFF)
        for r in range(4):
            if r in s_bits_in:
                self.mu.reg_write(UC_QREGS[r], s_bits_in[r] & 0xFFFFFFFF)
            elif r in s_in:
                self.mu.reg_write(UC_QREGS[r], f32_bits(s_in[r]))
            else:
                self.mu.reg_write(UC_QREGS[r], 0)
        for reg, val in zip(UC_CALLEE_SAVED, callee_x_sentinels):
            self.mu.reg_write(reg, val)
        for reg, val in zip(UC_V_CALLEE, callee_v_sentinels):
            self.mu.reg_write(reg, val)
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)

        try:
            self.mu.emu_start(pc, RET_LR, timeout=5_000_000, count=200_000)
        finally:
            for s_addr, h in hooks:
                self.mu.hook_del(h)
                self.mu.ctl_remove_cache(s_addr, s_addr + 4)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_s0 = self.mu.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF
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
        for idx, val in enumerate(callee_x_sentinels):
            c_cpu.x[19 + idx] = val
        for r in range(4):
            bits = s_bits_in[r] if r in s_bits_in else (f32_bits(s_in[r]) if r in s_in else 0)
            struct.pack_into("<I", c_cpu.v[r].b, 0, bits & 0xFFFFFFFF)
        for idx, val in enumerate(callee_v_sentinels):
            lo = val & 0xFFFFFFFFFFFFFFFF
            hi = (val >> 64) & 0xFFFFFFFFFFFFFFFF
            struct.pack_into("<QQ", c_cpu.v[8 + idx].b, 0, lo, hi)

        c_log = []

        def _guest_cb(cp, addr):
            cpu_obj = cp.contents
            def c_get_x(r): return cpu_obj.x[r]
            def c_set_x(r, v): cpu_obj.x[r] = v & 0xFFFFFFFFFFFFFFFF
            def c_get_s_bits(r): return struct.unpack_from("<I", bytes(cpu_obj.v[r].b), 0)[0]
            def c_set_s_bits(r, u):
                buf = struct.pack("<I", u & 0xFFFFFFFF) + b"\x00" * 12
                for k in range(16):
                    cpu_obj.v[r].b[k] = buf[k]
            def c_get_s(r): return bits_f32(c_get_s_bits(r))
            def c_set_s(r, val): c_set_s_bits(r, f32_bits(val))
            def c_get_sp(): return cpu_obj.sp
            def c_get_lr(): return cpu_obj.x[30]
            def c_rd(a, sz): return ctypes.string_at(base_ptr + a, sz)
            def c_wr(a, b): ctypes.memmove(base_ptr + a, b, len(b))
            ctx = StubCtx(c_get_x, c_set_x, c_get_s, c_set_s, c_get_s_bits, c_set_s_bits,
                          c_get_sp, c_get_lr, c_rd, c_wr, c_log)
            fn = stubs.get(addr)
            if fn is None:
                raise AssertionError(f"[{label}] Unstubbed guest_call to 0x{addr:08x}")
            fn(ctx, addr)

        self._cb_ref = GUEST_CALL_CB(_guest_cb)
        self.lib.test_set_guest_callback(self._cb_ref)

        ok = self.lib.test_invoke(pc, ctypes.byref(c_cpu))
        assert ok == 1, f"PC 0x{pc:08x} not registered in table!"

        c_x0 = c_cpu.x[0]
        c_s0 = struct.unpack_from("<I", bytes(c_cpu.v[0].b), 0)[0]
        c_sp = c_cpu.sp
        c_mem = {a: ctypes.string_at(base_ptr + a, sz) for a, sz in check_ranges}

        for addr, orig in main_patches:
            ctypes.memmove(base_ptr + addr, orig, len(orig))

        # ---- 3. Bit-exact assertions ----
        tag = f"0x{pc:08x} ({label})"
        assert uc_sp == sp_init and c_sp == sp_init, f"{tag}: SP mismatch uc=0x{uc_sp:x} c=0x{c_sp:x} init=0x{sp_init:x}"
        for idx, val in enumerate(callee_x_sentinels):
            assert c_cpu.x[19 + idx] == val, f"{tag}: callee-saved x{19 + idx} clobbered: 0x{c_cpu.x[19 + idx]:x} != 0x{val:x}"
        for idx, val in enumerate(callee_v_sentinels):
            got = int.from_bytes(bytes(c_cpu.v[8 + idx].b), "little")
            assert got == val, f"{tag}: callee-saved v{8 + idx} clobbered"
        if check_x0:
            assert c_x0 == uc_x0, f"{tag}: x0 mismatch uc=0x{uc_x0:016x} c=0x{c_x0:016x}"
        if check_x0_w:
            assert (c_x0 & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), (
                f"{tag}: w0 mismatch uc=0x{uc_x0 & 0xFFFFFFFF:08x} c=0x{c_x0 & 0xFFFFFFFF:08x}"
            )
        if check_s0:
            assert c_s0 == uc_s0, (
                f"{tag}: s0 mismatch (0-ULP) uc=0x{uc_s0:08x} ({bits_f32(uc_s0)!r}) "
                f"c=0x{c_s0:08x} ({bits_f32(c_s0)!r})"
            )
        assert c_log == uc_log, f"{tag}: call trace mismatch:\n  UC={uc_log}\n  C ={c_log}"
        for a, sz in check_ranges:
            if c_mem[a] != uc_mem[a]:
                for off in range(sz):
                    if c_mem[a][off] != uc_mem[a][off]:
                        raise AssertionError(
                            f"{tag}: RAM diff at 0x{a + off:08x} (base 0x{a:08x}+0x{off:x}): "
                            f"uc=0x{uc_mem[a][off]:02x} c=0x{c_mem[a][off]:02x}"
                        )
        self.passed += 1


# ============================================================================
# Per-function test suites
# ============================================================================

def test_01fe5dc0(h: Harness):
    """1. 0x01fe5dc0: Scene::calc orchestrator (101i, 5.56% self / 7.34% incl)."""
    got_slots = [
        0x042d0de0, 0x042f5de8, 0x042d0780, 0x042d3df0, 0x042d3e00,
        0x042d1ba8, 0x042d4c98, 0x042d0de8, 0x042d1a40, 0x042d6f98,
        0x042e43f0, 0x042d3d98, 0x042d3e18, 0x042d0f28, 0x042d5028,
        0x042d2a60, 0x042d71a0,
    ]
    direct_callees = [
        0x02f06900, 0x01794d70, 0x02665d20, 0x0109be90, 0x01ff1bf0,
        0x017f6710, 0x01e8b500, 0x0104a1d0, 0x015652a0, 0x016415f0,
        0x010b2540, 0x0148c520, 0x0156feb0, 0x01f1dae0, 0x014616d0,
        0x01f1db10, 0x01ca3460, 0x01b12d30, 0x021014c0, 0x010cf220,
        0x01851d00, 0x01794dc0, 0x015652f0, 0x0152fef0,
    ]
    vfn_de8 = STUB_BASE + 0x100
    vfn_x19 = STUB_BASE + 0x200

    stubs = {}
    for addr in direct_callees + [vfn_de8, vfn_x19]:
        def _mk(a):
            def _fn(ctx, sa):
                ctx.log.append((sa, ctx.get_x(0), ctx.get_lr()))
                ctx.set_x(0, 0xDEAD0000 + (sa & 0xFFFF))
            return _fn
        stubs[addr] = _mk(addr)

    for state_val in (0, 2, 3, 4, 5, 10):
        for has_opt in (False, True):
            mem = {}
            base = HEAP_BASE + 0x1000
            x19 = base
            vtbl_x19 = base + 0x100
            mem[x19] = u64(vtbl_x19)
            mem[vtbl_x19 + 0x98] = u64(vfn_x19)

            obj_de8 = base + 0x200
            vtbl_de8 = base + 0x300
            mem[obj_de8] = u64(vtbl_de8)
            mem[vtbl_de8 + 0x40] = u64(vfn_de8)

            act_mgr = base + 0x1000
            mem[act_mgr + 0x5d0] = u32(state_val)

            for i, gva in enumerate(got_slots):
                slot_va = h.rd_clean64(gva)
                if gva == 0x042d0de0:
                    val = act_mgr
                elif gva == 0x042d0de8:
                    val = obj_de8
                elif gva == 0x042d71a0:
                    val = (base + 0x5000) if has_opt else 0
                else:
                    val = base + 0x2000 + i * 0x100
                mem[slot_va] = u64(val)

            h.run_both(
                0x01fe5dc0,
                x_in={0: x19},
                mem_init=mem,
                stubs=stubs,
                label=f"state={state_val}_opt={int(has_opt)}",
            )


def test_02ae7b00(h: Harness):
    """2. 0x02ae7b00: gsys::Model::setFlag258 (2i pure leaf)."""
    obj = HEAP_BASE + 0x1000
    for val in (0, 1, 0x7F, 0xFF, 0x123456AB):
        h.run_both(
            0x02ae7b00,
            x_in={0: obj, 1: val},
            mem_init={obj + 0x250: b"\xAA" * 16},
            check_ranges=[(obj + 0x250, 16)],
            label=f"val=0x{val:x}",
        )


def test_010317d0(h: Harness):
    """3. 0x010317d0: ClothComponent::getParam10 (6i pure leaf)."""
    obj = HEAP_BASE + 0x1000
    sub = HEAP_BASE + 0x2000
    h.run_both(0x010317d0, x_in={0: obj}, mem_init={obj + 0x288: u64(0)}, check_x0=True, label="null")
    for v in (0, 1, 0x12345678, 0xFFFFFFFF):
        h.run_both(
            0x010317d0,
            x_in={0: obj},
            mem_init={obj + 0x288: u64(sub), sub + 0x10: u32(v)},
            check_x0=True,
            label=f"v=0x{v:x}",
        )


def test_01044c70(h: Harness):
    """4. 0x01044c70: ModelComponent::vfn_1b8 (35i, 4.41% incl)."""
    mc = HEAP_BASE + 0x1000
    mc_vtbl = HEAP_BASE + 0x2000
    actor = HEAP_BASE + 0x2400
    xf = HEAP_BASE + 0x2800
    xf_vtbl = HEAP_BASE + 0x2C00
    xf_sub = HEAP_BASE + 0x3000
    mdl = HEAP_BASE + 0x3400

    fn_e0 = STUB_BASE + 0x100
    fn_e8 = STUB_BASE + 0x140
    fn_1c0 = STUB_BASE + 0x180
    fn_tail = 0x02ab7f90

    for has_xf in (False, True):
        for idx170 in (0xFFFFFFFF, 0, 5):
            for e0_ret in (0, 1):
                for has_mdl in (False, True):
                    mem = {
                        mc: u64(mc_vtbl),
                        mc + 0x48: u64(actor),
                        mc + 0x170: u32(idx170),
                        mc + 0x8a8: u64(mdl if has_mdl else 0),
                        mc_vtbl + 0x1c0: u64(fn_1c0),
                        actor + 0x68: u64(xf if has_xf else 0),
                        xf: u64(xf_vtbl),
                        xf_vtbl + 0xe0: u64(fn_e0),
                        xf_vtbl + 0xe8: u64(fn_e8),
                    }
                    stubs = {
                        fn_e0: lambda ctx, sa, r=e0_ret: (ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())), ctx.set_x(0, r)),
                        fn_e8: lambda ctx, sa: (ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_lr())), ctx.set_x(0, xf_sub)),
                        fn_1c0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
                        fn_tail: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                    }
                    h.run_both(
                        0x01044c70,
                        x_in={0: mc},
                        mem_init=mem,
                        stubs=stubs,
                        label=f"xf={int(has_xf)}_idx={idx170:x}_e0={e0_ret}_mdl={int(has_mdl)}",
                    )

    # Wave Q6: Real NSO TransformComponent::vfn_e0 (0x010262f0: `mov w0, #1; ret`) fast-path!
    for has_mdl in (False, True):
        mem = {
            mc: u64(mc_vtbl),
            mc + 0x48: u64(actor),
            mc + 0x170: u32(3),
            mc + 0x8a8: u64(mdl if has_mdl else 0),
            mc_vtbl + 0x1c0: u64(fn_1c0),
            actor + 0x68: u64(xf),
            xf: u64(xf_vtbl),
            xf_vtbl + 0xe0: u64(0x010262f0),
            xf_vtbl + 0xe8: u64(fn_e8),
        }
        stubs = {
            fn_e8: lambda ctx, sa: (ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_lr())), ctx.set_x(0, xf_sub)),
            fn_1c0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
            fn_tail: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
        }
        h.run_both(
            0x01044c70,
            x_in={0: mc},
            mem_init=mem,
            stubs=stubs,
            label=f"fast_010262f0_mdl={int(has_mdl)}",
        )


def test_01f41b80(h: Harness):
    """5. 0x01f41b80: LockGuard::unlockPair (16i)."""
    guard = HEAP_BASE + 0x1000
    a_ptr = HEAP_BASE + 0x2000
    b_ptr = HEAP_BASE + 0x2100
    stubs = {
        0x02669bd0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
    }
    for p0, p1 in ((0, 0), (0, b_ptr), (a_ptr, 0), (a_ptr, b_ptr)):
        h.run_both(
            0x01f41b80,
            x_in={0: guard},
            mem_init={guard: u64(p0) + u64(p1)},
            stubs=stubs,
            label=f"p0={p0:x}_p1={p1:x}",
        )


def test_01047660(h: Harness):
    """6. 0x01047660: Frustum::isSphereInside (94i pure FP leaf)."""
    rng = random.Random(2806)
    fr = HEAP_BASE + 0x1000
    pos = HEAP_BASE + 0x1400

    # Standard frustum + edge cases + NaN + 60 random fuzz cases
    cases = [
        ("inside_center", 0.0, 0.0, -20.0, 2.0),
        ("near_clip_out", 0.0, 0.0, -0.1, 0.5),
        ("near_clip_in",  0.0, 0.0, -1.0, 0.5),
        ("far_clip_out",  0.0, 0.0, -200.0, 5.0),
        ("far_clip_in",   0.0, 0.0, -95.0, 5.0),
        ("left_out",     -50.0, 0.0, -10.0, 1.0),
        ("right_out",     50.0, 0.0, -10.0, 1.0),
        ("top_out",       0.0,  50.0, -10.0, 1.0),
        ("bot_out",       0.0, -50.0, -10.0, 1.0),
        ("exact_boundary", 10.0, 0.0, -10.0, 0.0),
        ("nan_radius",    0.0, 0.0, -20.0, float("nan")),
        ("nan_pos_z",     0.0, 0.0, float("nan"), 2.0),
        ("nan_pos_x",     float("nan"), 0.0, -20.0, 2.0),
        ("neg_zero",     -0.0, -0.0, -20.0, -0.0),
    ]
    for k in range(60):
        cases.append((
            f"fuzz_{k}",
            rng.uniform(-40.0, 40.0),
            rng.uniform(-40.0, 40.0),
            rng.uniform(-120.0, 10.0),
            rng.uniform(-2.0, 15.0),
        ))

    for name, px, py, pz, rad in cases:
        mem = bytearray(0x150)
        # Random-ish or identity view matrix
        if name.startswith("fuzz_"):
            for i in range(12):
                struct.pack_into("<f", mem, i * 4, rng.uniform(-1.5, 1.5))
            near_z = rng.uniform(0.1, 5.0)
            far_z = rng.uniform(20.0, 150.0)
            planes = [
                (rng.uniform(-1, 1), rng.uniform(-1, 1), rng.uniform(-1, 1), rng.uniform(-5, 5))
                for _ in range(4)
            ]
        else:
            # Identity view matrix
            struct.pack_into("<12f", mem, 0,
                             1, 0, 0, 0,
                             0, 1, 0, 0,
                             0, 0, 1, 0)
            near_z, far_z = 1.0, 100.0
            s = math.sqrt(0.5)
            planes = [
                ( s,  0, s, 0.0),
                (-s,  0, s, 0.0),
                ( 0,  s, s, 0.0),
                ( 0, -s, s, 0.0),
            ]
        struct.pack_into("<2f", mem, 0xe0, near_z, far_z)
        for p_i, (nx, ny, nz, pd) in enumerate(planes):
            struct.pack_into("<3f", mem, 0x104 + p_i * 12, nx, ny, nz)
            struct.pack_into("<f", mem, 0x134 + p_i * 4, pd)

        h.run_both(
            0x01047660,
            x_in={0: fr, 1: pos},
            s_in={0: rad},
            mem_init={fr: bytes(mem), pos: struct.pack("<3f", px, py, pz)},
            check_x0=True,
            label=name,
        )


def test_0149a930(h: Harness):
    """7. 0x0149a930: FieldObj::updateTimerAndDrift (94i, 0.74% self)."""
    obj = HEAP_BASE + 0x1000
    mgr = HEAP_BASE + 0x2000
    vtbl_1b8 = HEAP_BASE + 0x2400
    vtbl_1e8 = HEAP_BASE + 0x2600
    vtbl_0f8 = HEAP_BASE + 0x2800
    ret_f0 = HEAP_BASE + 0x2A00
    ret_f1 = HEAP_BASE + 0x2A10
    ret_i0 = HEAP_BASE + 0x2A20

    fn_1b8 = STUB_BASE + 0x100
    fn_1e8 = STUB_BASE + 0x140
    fn_0f8 = STUB_BASE + 0x180

    got_e60 = h.rd_clean64(0x042d3e60)
    got_430 = h.rd_clean64(0x042d1430)

    stubs = {
        fn_1b8: lambda ctx, sa: (ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())), ctx.set_x(0, ret_f0)),
        fn_1e8: lambda ctx, sa: (ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())), ctx.set_x(0, ret_f1)),
        fn_0f8: lambda ctx, sa: (ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())), ctx.set_x(0, ret_i0)),
        0x01494960: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
        0x01d8ae30: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_lr())),
    }

    cases = [
        # (da_s8, db_u8, flags_d0, s2_8c, f0, f1)
        (5,  1, 0x00,  0.5, 0.25, 0.125),
        (5,  1, 0x00, -0.5, -0.75, 0.5),
        (1,  1, 0x00,  0.0, 1.5, -0.25),
        (1,  1, 0x00,  float("nan"), 0.5, 0.5),
        (3,  0, 0x00,  0.5, 0.1, 0.2),
        (0,  1, 0x00,  0.0, 0.0, 0.0),
        (0,  1, 0x10,  0.0, 0.0, 0.0),
        (-1, 1, 0x15,  0.0, 0.0, 0.0),
        (0,  0, 0x01,  0.0, 0.0, 0.0),
        (-5, 0, 0x00,  0.0, 0.0, 0.0),
    ]
    for idx, (da, db, fl, s2, f0, f1) in enumerate(cases):
        obuf = bytearray(0x100)
        struct.pack_into("<6f", obuf, 0x80, 10.0, 20.0, 30.0, s2, 1.25, -0.75)
        struct.pack_into("<3I", obuf, 0x98, 0x1000, 0x2000, 0x3000)
        struct.pack_into("<f", obuf, 0xbc, 0.375)
        struct.pack_into("<I", obuf, 0xcc, 0x42)
        struct.pack_into("<Q", obuf, 0xd0, fl)
        struct.pack_into("<bB", obuf, 0xda, da, db)
        obuf[0xde] = 7

        mem = {
            obj: bytes(obuf),
            got_e60: u64(mgr),
            got_430: u32(0x55AA1234),
            mgr + 0x1b8: u64(vtbl_1b8),
            mgr + 0x1e8: u64(vtbl_1e8),
            mgr + 0x0f8: u64(vtbl_0f8),
            vtbl_1b8 + 0xf0: u64(fn_1b8),
            vtbl_1e8 + 0xf0: u64(fn_1e8),
            vtbl_0f8 + 0xf0: u64(fn_0f8),
            ret_f0: f32p(f0),
            ret_f1: f32p(f1),
            ret_i0: u32(19),
        }
        h.run_both(
            0x0149a930,
            x_in={0: obj},
            mem_init=mem,
            check_ranges=[(obj, 0x100)],
            stubs=stubs,
            label=f"case_{idx}_da={da}_db={db}_fl={fl:x}",
        )


def test_011889b0(h: Harness):
    """8. 0x011889b0: FieldGrid::queryRegion (72i, 0.30% self)."""
    got_de8 = h.rd_clean64(0x042d0de8)
    mgr = HEAP_BASE + 0x2000
    arg0 = HEAP_BASE + 0x1000
    arg1 = HEAP_BASE + 0x1100

    for (minx, minz, maxx, maxz, has_mgr, has_a0, hit_xy) in [
        (0, 0, 2, 1, True,  True,  (1, 1)),
        (-2, -1, 0, 1, True, True, (99, 99)),
        (3, 4, 3, 4, True,  True,  (3, 4)),
        (1, 1, 2, 2, False, False, (1, 1)),
        (1, 1, 2, 2, True,  False, (1, 1)),
    ]:
        def _stub_15685d0(ctx, sa, r=(minx, minz, maxx, maxz)):
            rng_va = ctx.get_x(1)
            ctx.log.append((sa, ctx.get_x(0), ctx.get_lr()))
            ctx.wr(rng_va + 0x10, i32(r[0]) + i32(r[1]))
            ctx.wr(rng_va + 0x20, i32(r[2]) + i32(r[3]))

        def _stub_1163370(ctx, sa, hit=hit_xy):
            pos_va = ctx.get_x(1)
            cx, cz = struct.unpack("<ii", ctx.rd(pos_va + 8, 8))
            ctx.log.append((sa, ctx.get_x(0), cx, cz, ctx.get_x(2), ctx.get_lr()))
            ctx.set_x(0, 1 if (cx, cz) == hit else 0)

        mem = {
            got_de8: u64(mgr if has_mgr else 0),
            mgr + 0xa0: u64(0x12345678 if has_a0 else 0),
        }
        h.run_both(
            0x011889b0,
            x_in={0: arg0, 1: arg1},
            mem_init=mem,
            stubs={0x015685d0: _stub_15685d0, 0x01163370: _stub_1163370},
            check_x0=True,
            label=f"r={minx},{minz}..{maxx},{maxz}_mgr={int(has_mgr)}_a0={int(has_a0)}",
        )


def test_01175600(h: Harness):
    """9. 0x01175600: FieldCol::queryEdgeWall2 (184i, 0.57% self)."""
    rng = random.Random(2809)
    self_va = HEAP_BASE + 0x1000
    col_va  = HEAP_BASE + 0x2000
    v20_va  = HEAP_BASE + 0x8000
    v22_va  = HEAP_BASE + 0x8040
    upos_va = HEAP_BASE + 0x8080
    got_c88 = h.rd_clean64(0x042d1c88)

    def _stub_1176b10(ctx, sa):
        sp = ctx.get_sp()
        p1 = ctx.rd(ctx.get_x(1), 12)
        p2 = ctx.rd(ctx.get_x(2), 12)
        p3 = ctx.rd(ctx.get_x(3), 12)
        p4 = ctx.rd(ctx.get_x(4), 12)
        b0 = ctx.rd(sp + 0, 1)[0]
        b8 = ctx.rd(sp + 8, 1)[0]
        ctx.log.append((sa, ctx.get_x(0), p1, p2, p3, p4, ctx.get_x(5), ctx.get_x(6), ctx.get_x(7), b0, b8, ctx.get_lr()))

    stubs = {0x01176b10: _stub_1176b10}

    cases = []
    for w5 in (0, 1, 2, 3, 4, 5, 9):
        for w6 in (0, 8, 0x1c):
            for flag4c99 in (0, 1):
                cases.append((w5, w6, flag4c99,
                              (1.0, 2.0, 2.5), (1.0, 4.5, 4.0), 0.8))
                cases.append((w5, w6, flag4c99,
                              (1.0, 2.0, 2.2), (1.0, 0.1, 0.2), 1.5))
                cases.append((w5, w6, flag4c99,
                              (1.0, 2.0, 2.2), (1.0, 2.0, 2.2), 0.5))
                cases.append((w5, w6, flag4c99,
                              (1.0, 2.0, 2.2), (4.0, 2.0, 2.2), 1.5))
    for k in range(30):
        cases.append((
            rng.choice([0, 1, 2, 3, 4, 5]),
            rng.choice([0, 8, 0x1c, 7]),
            rng.choice([0, 1]),
            (rng.uniform(-5, 10), rng.uniform(-5, 10), rng.uniform(-5, 10)),
            (rng.uniform(-5, 10), rng.uniform(-5, 10), rng.uniform(-5, 10)),
            rng.uniform(0.1, 4.0),
        ))

    for i, (w5, w6, f4c, a20, a22, lim) in enumerate(cases):
        mem = {
            self_va + 0x20: f32p(5.0),
            self_va + 0x28: f32p(lim),
            col_va + 0x4c99: u8(f4c),
            v20_va: struct.pack("<3f", *a20),
            v22_va: struct.pack("<3f", *a22),
            upos_va + 8: i32(-3) + i32(7),
            got_c88: u32(0x13572468),
        }
        h.run_both(
            0x01175600,
            x_in={0: self_va, 1: col_va, 2: v20_va, 3: v22_va, 4: upos_va, 5: w5, 6: w6},
            mem_init=mem,
            stubs=stubs,
            label=f"c{i}_w5={w5}_w6={w6}",
        )


def test_01172c60(h: Harness):
    """10. 0x01172c60: FieldCol::getGroundHeight (257i, 0.43% self)."""
    rng = random.Random(2810)
    self_va = HEAP_BASE + 0x1000
    pos_va  = HEAP_BASE + 0x1200
    out_va  = HEAP_BASE + 0x1400
    base_arr = HEAP_BASE + 0x2000
    ovr_arr  = HEAP_BASE + 0x4000
    mgr_va   = HEAP_BASE + 0x6000
    got_de8  = h.rd_clean64(0x042d0de8)
    got_198  = h.rd_clean64(0x042d7198)
    got_c88  = h.rd_clean64(0x042d1c88)

    # Stub only the external HLE'd callees (0x0152b280, 0x01172b00, 0x0101adc0)
    # so both Unicorn and C execute identical triangle plane setup!
    def _stub_152b280(ctx, sa):
        upos = ctx.get_x(0)
        p = ctx.get_x(1)
        px, _py, pz = struct.unpack("<3f", ctx.rd(p, 12))
        gx = math.floor(px / 5.0)
        gz = math.floor(pz / 5.0)
        ctx.wr(upos + 8, i32(gx) + i32(gz))
        ctx.log.append((sa, gx, gz, ctx.get_lr()))

    def _stub_1172b00(ctx, sa):
        dst = ctx.get_x(0)
        p0 = struct.unpack("<3f", ctx.rd(ctx.get_x(1), 12))
        p1 = struct.unpack("<3f", ctx.rd(ctx.get_x(2), 12))
        p2 = struct.unpack("<3f", ctx.rd(ctx.get_x(3), 12))
        # Build normalized plane at dst+0x38..0x47
        e1 = (p1[0]-p0[0], p1[1]-p0[1], p1[2]-p0[2])
        e2 = (p2[0]-p0[0], p2[1]-p0[1], p2[2]-p0[2])
        nx = e1[1]*e2[2] - e1[2]*e2[1]
        ny = e1[2]*e2[0] - e1[0]*e2[2]
        nz = e1[0]*e2[1] - e1[1]*e2[0]
        ln = math.sqrt(nx*nx + ny*ny + nz*nz)
        if ln > 0.0:
            nx /= ln; ny /= ln; nz /= ln
        d = -(nx*p0[0] + ny*p0[1] + nz*p0[2])
        ctx.wr(dst + 0x38, struct.pack("<4f", nx, ny, nz, d))
        ctx.log.append((sa, p0, p1, p2, ctx.get_lr()))

    def _stub_101adc0(ctx, sa):
        ctx.log.append((sa, ctx.get_lr()))

    stubs = {
        0x0152b280: _stub_152b280,
        0x01172b00: _stub_1172b00,
        0x0101adc0: _stub_101adc0,
    }

    # Build 4x4 grid of base & override tiles
    gw, gh = 4, 4
    base_buf = bytearray(gw * gh * 0x34)
    ovr_buf  = bytearray(gw * gh * 0x34)
    for idx in range(gw * gh):
        off = idx * 0x34
        for q in range(4):
            h0 = rng.uniform(0.0, 12.0)
            h1 = rng.uniform(0.0, 12.0)
            h2 = rng.uniform(0.0, 12.0)
            struct.pack_into("<3f", base_buf, off + q * 12, h0, h1, h2)
            struct.pack_into("<3f", ovr_buf,  off + q * 12, h0 + 2.0, h1 + 1.5, h2 + 0.5)
        base_buf[off + 0x30:off + 0x34] = bytes([1, 2, 3, 4])
        # Mix override attr == 7 (fallback to base) and != 7 (use override)
        ovr_buf[off + 0x30:off + 0x34] = bytes([7 if (idx & 1) else 5, 6, 7, 2])

    test_pts = [
        # Out of bounds (both mgr flag 0 and 1)
        ("oob_neg_x", -2.0, 7.0, 0, True,  0),
        ("oob_neg_z",  7.0, -1.0, 0, True, 1),
        ("oob_hi_x",  25.0, 7.0, 0, False, 0),
        ("oob_hi_z",   7.0, 25.0, 0, True, 0),
        # All 4 quadrants inside tile (1, 2) = [5..10, 10..15]
        ("q0_base", 7.0, 11.0, 1, True, 0),
        ("q0_ovr",  7.0, 11.0, 0, True, 0),
        ("q1_base", 6.0, 12.0, 1, True, 0),
        ("q1_ovr",  6.0, 12.0, 0, True, 0),
        ("q2_base", 9.0, 13.0, 1, True, 0),
        ("q2_ovr",  9.0, 13.0, 0, True, 0),
        ("q3_base", 7.5, 14.2, 1, True, 0),
        ("q3_ovr",  7.5, 14.2, 0, True, 0),
        # Tile (0,0) even idx (override active for q0)
        ("q0_ovr_active", 2.0, 0.5, 0, True, 0),
        # Flat plane (nx=nz=0 fast path in 0x0101a480)
        ("flat_tile", 12.0, 16.0, 0, False, 0),
    ]
    # Make tile (2,3) completely flat in base_buf
    flat_off = (3 * gw + 2) * 0x34
    for q in range(4):
        struct.pack_into("<3f", base_buf, flat_off + q * 12, 4.5, 4.5, 4.5)

    for name, px, pz, w3, has_ovr, mgr_fl in test_pts:
        mem = {
            self_va + 0x20: f32p(5.0),
            self_va + 0x24: f32p(2.5),
            self_va + 0x30: u32(gw),
            self_va + 0x34: u32(gh),
            self_va + 0x48: u64(base_arr),
            self_va + 0x50: u32(gw * gh),
            self_va + 0x58: u64(ovr_arr if has_ovr else 0),
            base_arr: bytes(base_buf),
            ovr_arr: bytes(ovr_buf),
            pos_va: struct.pack("<3f", px, 0.0, pz),
            out_va: b"\x00" * 0x80,
            out_va + 0x4c: u32(0x100),
            got_de8: u64(mgr_va),
            mgr_va + 0xa0: u64(1),
            mgr_va + 0xf10: u8(mgr_fl),
            got_198: f32p(-100.0),
            got_c88: u32(0xCAFEBABE),
        }
        h.run_both(
            0x01172c60,
            x_in={0: self_va, 1: pos_va, 2: out_va, 3: w3},
            mem_init=mem,
            check_ranges=[(out_va, 0x80)],
            stubs=stubs,
            check_s0=True,
            label=name,
        )


def test_01760550(h: Harness):
    """11. 0x01760550: WorldField::bindAndDraw (200i, 0.40% self / 0.59% PC)."""
    wf = HEAP_BASE + 0x1000
    arg1 = HEAP_BASE + 0x1400
    p0 = HEAP_BASE + 0x1500
    p8 = HEAP_BASE + 0x1600
    p10 = HEAP_BASE + 0x1700
    p10_sub = HEAP_BASE + 0x1800
    info_obj = HEAP_BASE + 0x1900
    info_70 = HEAP_BASE + 0x1A00
    slots = HEAP_BASE + 0x2000
    elem0 = HEAP_BASE + 0x2400
    elem1 = HEAP_BASE + 0x2500
    ubo_vtbl = HEAP_BASE + 0x2800
    mdl_20 = HEAP_BASE + 0x3000
    mdl_8 = HEAP_BASE + 0x4000
    shapes = HEAP_BASE + 0x4200
    e10_arr = HEAP_BASE + 0x4800
    cmd_obj = HEAP_BASE + 0x5000

    fn_align = STUB_BASE + 0x100
    fn_nvn   = STUB_BASE + 0x140
    got_1c8  = h.rd_clean64(0x042e71c8)

    stubs = {
        fn_align: lambda ctx, sa: (ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())), ctx.set_x(0, 0x100)),
        0x01661000: lambda ctx, sa: ctx.log.append((
            sa, ctx.get_x(0), ctx.get_x(1),
            struct.unpack("<Q", ctx.rd(ctx.get_x(2), 8))[0],
            ctx.get_x(3), ctx.get_x(4), ctx.get_x(5), ctx.get_lr(),
        )),
        0x02953320: lambda ctx, sa: ctx.log.append((
            sa, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4), ctx.get_lr(),
        )),
        fn_nvn: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_lr())),
    }

    for w21 in (0, 1, 2, 3, 9, 10):
        for empty in (False, True):
            for use_nvn in (False, True):
                link_off = 0x10
                slot0 = slots + 0x78  # idx = 1
                head = slot0 + 0x20
                mem = {
                    arg1 + 0x00: u64(p0),
                    arg1 + 0x08: u64(p8),
                    arg1 + 0x10: u64(p10),
                    arg1 + 0x18: u32(2),
                    p0 + 0x18: u64(cmd_obj),
                    p0 + 0x21: u8(w21),
                    p0 + 0x36: u8(0x20 if use_nvn else 0x00),
                    cmd_obj + 0xc0: u64(0x99887766),
                    p8 + 0x08: u64(info_obj),
                    p8 + 0x20: u64(mdl_20),
                    mdl_20 + 0x08: u64(mdl_8),
                    mdl_20 + 0xe10: u64(e10_arr),
                    mdl_8 + 0x18: u64(shapes),
                    shapes + 2 * 0x38 + 0x34: u16(7),
                    e10_arr + 2 * 0x260 + 0x258: u8(1 if use_nvn else 0),
                    info_obj + 0x70: u64(info_70),
                    info_70 + 0x04: u32(1),
                    p10 + 0x08: u64(p10_sub),
                    wf + 0x10: u32(4),
                    wf + 0x18: u64(slots),
                    wf + 0xa8: u64(ubo_vtbl),
                    ubo_vtbl + 0x20: u64(fn_align),
                    wf + 0xd8: u32(0x140),
                    wf + 0xe1: u8(2),
                    wf + 0xe2: u16(16),
                    wf + 0x118: u64(0x80000000),
                    slot0 + 0x34: i32(link_off),
                    got_1c8: u64(fn_nvn),
                }
                if empty:
                    mem[slot0 + 0x28] = u64(head)
                else:
                    mem[slot0 + 0x28] = u64(elem0 + link_off)
                    mem[elem0 + 0x00] = i32(3)
                    mem[elem0 + 0x28] = u8(0x40)
                    mem[elem0 + link_off + 8] = u64(elem1 + link_off)
                    mem[elem1 + 0x00] = i32(5)
                    mem[elem1 + 0x28] = u8(0x80)
                    mem[elem1 + link_off + 8] = u64(head)

                h.run_both(
                    0x01760550,
                    x_in={0: wf, 1: arg1},
                    mem_init=mem,
                    stubs=stubs,
                    label=f"w21={w21}_empty={int(empty)}_nvn={int(use_nvn)}",
                )


def test_01748120(h: Harness):
    """12. 0x01748120: WorldField::stageUniformBlocks (301i)."""
    wf = HEAP_BASE + 0x1000
    vtbl0 = HEAP_BASE + 0x2000
    vtbl1 = HEAP_BASE + 0x2100
    fn_align = STUB_BASE + 0x100
    fn_getaddr = STUB_BASE + 0x140
    got_060 = h.rd_clean64(0x042e7060)

    stubs = {
        fn_align: lambda ctx, sa: (ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())), ctx.set_x(0, 0x100)),
        0x029dab90: lambda ctx, sa: ctx.log.append((
            sa, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3),
            ctx.get_x(4), ctx.get_x(5), ctx.get_x(6), ctx.get_lr(),
        )),
        0x029daa30: lambda ctx, sa: ctx.log.append((
            sa, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3),
            ctx.get_x(4), ctx.get_x(5), ctx.get_lr(),
        )),
        0x029c3a70: lambda ctx, sa: ctx.log.append((
            sa, ctx.rd(ctx.get_x(0), 24), ctx.get_x(1), ctx.get_lr(),
        )),
        fn_getaddr: lambda ctx, sa: (ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())), ctx.set_x(0, 0x70000000)),
    }

    # Early-return when w1 != 0xd
    h.run_both(0x01748120, x_in={0: wf, 1: 0x0c}, stubs=stubs, label="skip_w1_0c")

    for p0, p1, has_buf in ((0, 0, True), (1, 0, True), (0, 1, False), (1, 1, True)):
        buf = bytearray(0x400)
        for k in range(5):
            struct.pack_into("<Q", buf, 0x290 + k * 8, 0x6500000 + k * 0x100)
        struct.pack_into("<I", buf, 0x3b0, 0x180)
        for base_off, vt, pp in ((0x2b8, vtbl0, p0), (0x330, vtbl1, p1)):
            struct.pack_into("<Q", buf, base_off + 0x00, vt)
            struct.pack_into("<Q", buf, base_off + 0x10, 0x6600000 + base_off)
            struct.pack_into("<II", buf, base_off + 0x18, 0x40, 0x80)
            struct.pack_into("<QQ", buf, base_off + 0x20, (0x6700000 + base_off) if has_buf else 0, 0xCAFE0000 + base_off)
            struct.pack_into("<I", buf, base_off + 0x30, 0x240)
            buf[base_off + 0x39] = pp
            struct.pack_into("<H", buf, base_off + 0x3a, 3)

        mem = {
            wf: bytes(buf),
            vtbl0 + 0x20: u64(fn_align),
            vtbl1 + 0x20: u64(fn_align),
            got_060: u64(fn_getaddr),
        }
        h.run_both(
            0x01748120,
            x_in={0: wf, 1: 0x0d},
            mem_init=mem,
            check_ranges=[(wf, 0x400)],
            stubs=stubs,
            label=f"p0={p0}_p1={p1}_buf={int(has_buf)}",
        )

    # Also test real ARM64 0x029dad00 (`mov w0, #0x100; ret`) inlined fast-path!
    buf = bytearray(0x400)
    for k in range(5):
        struct.pack_into("<Q", buf, 0x290 + k * 8, 0x6500000 + k * 0x100)
    struct.pack_into("<I", buf, 0x3b0, 0x180)
    for base_off, vt, pp in ((0x2b8, vtbl0, 0), (0x330, vtbl1, 1)):
        struct.pack_into("<Q", buf, base_off + 0x00, vt)
        struct.pack_into("<Q", buf, base_off + 0x10, 0x6600000 + base_off)
        struct.pack_into("<II", buf, base_off + 0x18, 0x40, 0x80)
        struct.pack_into("<QQ", buf, base_off + 0x20, 0x6700000 + base_off, 0xCAFE0000 + base_off)
        struct.pack_into("<I", buf, base_off + 0x30, 0x240)
        buf[base_off + 0x39] = pp
        struct.pack_into("<H", buf, base_off + 0x3a, 3)
    h.run_both(
        0x01748120,
        x_in={0: wf, 1: 0x0d},
        mem_init={
            wf: bytes(buf),
            vtbl0 + 0x20: u64(0x029dad00),
            vtbl1 + 0x20: u64(0x029dad00),
            got_060: u64(fn_getaddr),
        },
        check_ranges=[(wf, 0x400)],
        stubs=stubs,
        label="real_029dad00_inline_256",
    )


def test_02a2ac80(h: Harness):
    """13. 0x02a2ac80: Renderer::calc (261i; heapsort + 4-bucket dispatch)."""
    rng = random.Random(2813)
    self_va = HEAP_BASE + 0x1000
    rarr_va = HEAP_BASE + 0x2000
    jobs_va = HEAP_BASE + 0x4000  # job objects (0x40 bytes each)

    # Early-out cases (including w9==0 ARM64 udiv-by-zero!)
    for desc, b539, b53a, b194 in [
        ("early_rem_nz", 3, 2, 1),
        ("early_div0_nz", 1, 0, 1),
        ("early_state0", 0, 1, 0),
        ("early_state2", 4, 2, 2),
    ]:
        h.run_both(
            0x02a2ac80,
            x_in={0: self_va, 1: 1, 2: 0xFFFFFFFF},
            mem_init={
                self_va + 0x194: u8(b194),
                self_va + 0x539: u8(b539),
                self_va + 0x53a: u8(b53a),
            },
            stubs={},
            label=desc,
        )

    # Structured + 22 randomized cases covering both w1&1==0 and w1&1==1,
    # equal priorities, negative priorities, bucket thresholds, and bucket 3!
    for case_idx in range(25):
        w1_arg = 0 if case_idx in (0, 1) else (1 | (case_idx << 1))
        n_rend = 0 if case_idx == 2 else (rng.randint(1, 5) if case_idx >= 5 else case_idx + 1)
        mask   = 0xFFFFFFFF if case_idx < 5 else rng.randint(0, 0x3F)
        lim_d0 = 10 if case_idx < 5 else rng.randint(-50, 50)
        lim_cc = 20 if case_idx < 5 else lim_d0 + rng.randint(0, 50)

        mem = {
            self_va + 0x10: u32(n_rend),
            self_va + 0x18: u64(rarr_va),
            self_va + 0x194: u8(1),
            self_va + 0x4cc: i32(lim_cc),
            self_va + 0x4d0: i32(lim_d0),
            self_va + 0x539: u8(0 if case_idx == 3 else 6),
            self_va + 0x53a: u8(0 if case_idx == 3 else 3),
        }

        # Map each renderer ptr -> list of job VAs produced by 0x02a28a80 and 0x02a28b70
        rend_jobs_a = {}
        rend_jobs_b = {}
        next_job = 0
        for ri in range(n_rend):
            rptr = HEAP_BASE + 0x2400 + ri * 0x100
            mem[rarr_va + ri * 8] = u64(rptr)
            ja = []
            if case_idx == 4:
                # Edge case: heavy duplicates + exact boundaries
                prios = [lim_d0, lim_d0 + 1, lim_cc, lim_cc + 1, lim_d0, lim_cc, -100, 100, 0, 0, lim_d0]
            else:
                cnt_a = rng.randint(0, 8)
                prios = [rng.choice([lim_d0 - 5, lim_d0, lim_d0 + 1, lim_cc, lim_cc + 1, rng.randint(-200, 200)])
                         for _ in range(cnt_a)]
            for pr in prios:
                jva = jobs_va + next_job * 0x40
                next_job += 1
                mem[jva + 0x30] = i32(pr)
                ja.append(jva)
            rend_jobs_a[rptr] = ja

            jb = []
            cnt_b = rng.randint(0, 6)
            for _ in range(cnt_b):
                jva = jobs_va + next_job * 0x40
                next_job += 1
                pr = rng.choice([-10, 0, 5, 5, 10, rng.randint(-100, 100)])
                mem[jva + 0x30] = i32(pr)
                jb.append(jva)
            rend_jobs_b[rptr] = jb

        def _append_ptr_arr(ctx, arr_va, items):
            cnt = struct.unpack("<i", ctx.rd(arr_va, 4))[0]
            cap = struct.unpack("<i", ctx.rd(arr_va + 4, 4))[0]
            buf = struct.unpack("<Q", ctx.rd(arr_va + 8, 8))[0]
            for it in items:
                if cnt < cap:
                    ctx.wr(buf + cnt * 8, u64(it))
                    cnt += 1
            ctx.wr(arr_va, i32(cnt))

        def st_8a80(ctx, sa, rja=rend_jobs_a):
            rptr = ctx.get_x(0)
            arr_va = ctx.get_x(1)
            ctx.log.append(("8a80", rptr, arr_va != 0, ctx.get_lr()))
            if arr_va != 0:
                _append_ptr_arr(ctx, arr_va, rja.get(rptr, []))

        def st_8b70(ctx, sa, rjb=rend_jobs_b):
            rptr = ctx.get_x(0)
            arr_va = ctx.get_x(1)
            ctx.log.append(("8b70", rptr, ctx.get_lr()))
            _append_ptr_arr(ctx, arr_va, rjb.get(rptr, []))

        def st_6340(ctx, sa):
            ctx.log.append(("6340", ctx.get_x(0), ctx.get_x(1), ctx.get_lr()))

        stubs = {
            0x02a28a80: st_8a80,
            0x02a28b70: st_8b70,
            0x029b6340: st_6340,
        }
        h.run_both(
            0x02a2ac80,
            x_in={0: self_va, 1: w1_arg, 2: mask},
            mem_init=mem,
            stubs=stubs,
            label=f"case_{case_idx}_w1={w1_arg & 1}_n={n_rend}",
        )


def test_02a2b0c0(h: Harness):
    """14. 0x02a2b0c0: Renderer::draw (28i)."""
    self_va = HEAP_BASE + 0x1000
    arr1 = HEAP_BASE + 0x2000
    arr2 = HEAP_BASE + 0x2200

    stubs = {
        0x02a28b60: lambda ctx, sa: ctx.log.append(("8b60", ctx.get_x(0), ctx.get_lr())),
        0x02a26070: lambda ctx, sa: ctx.log.append(("6070", ctx.get_x(0), ctx.get_lr())),
    }
    cases = [
        ("st0_empty", 0, [], []),
        ("st0_list2", 0, [0x6500100], [0x6600100, 0, 0x6600200]),
        ("st1_empty", 1, [], []),
        ("st1_both",  1, [0x6500100, 0x6500200], [0, 0x6600300, 0x6600400]),
    ]
    for desc, st, l1, l2 in cases:
        mem = {
            self_va + 0x194: u8(st),
            self_va + 0x10: u32(len(l1)),
            self_va + 0x18: u64(arr1),
            self_va + 0x20: u32(len(l2)),
            self_va + 0x28: u64(arr2),
        }
        for i, v in enumerate(l1):
            mem[arr1 + i * 8] = u64(v)
        for i, v in enumerate(l2):
            mem[arr2 + i * 8] = u64(v)
        h.run_both(0x02a2b0c0, x_in={0: self_va}, mem_init=mem, stubs=stubs, label=desc)


def test_modelscene_pushers(h: Harness):
    """15..21. 7 ModelScene stage pushers (0x02ad0c80..0x02ad0ed0)."""
    self_va = HEAP_BASE + 0x1000
    arr_va  = HEAP_BASE + 0x2000
    arg1    = HEAP_BASE + 0x3000
    items   = [HEAP_BASE + 0x4000, HEAP_BASE + 0x4100, HEAP_BASE + 0x4200]

    # 0x02ad0c80
    st_c80 = {0x02aef8a0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_lr()))}
    for cnt in (0, 1, 3):
        mem = {self_va + 0x30: u32(cnt), self_va + 0x38: u64(arr_va)}
        for i in range(cnt):
            mem[arr_va + i * 8] = u64(items[i])
        h.run_both(0x02ad0c80, x_in={0: self_va, 1: arg1}, mem_init=mem, stubs=st_c80, label=f"c80_n={cnt}")

    # 0x02ad0cd0
    st_cd0 = {
        0x029a25a0: lambda ctx, sa: ctx.log.append(("lock", ctx.get_x(0), ctx.get_lr())),
        0x029a25c0: lambda ctx, sa: ctx.log.append(("unlock", ctx.get_x(0), ctx.get_lr())),
        0x02aef8d0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
    }
    for fl in (0, 1, 2, 3):
        for cnt in (0, 2):
            mem = {
                self_va + 0x08: u32(fl),
                self_va + 0x30: u32(cnt),
                self_va + 0x38: u64(arr_va),
                self_va + 0x1a0: u64(0xDEADBEEF),
            }
            for i in range(cnt):
                mem[arr_va + i * 8] = u64(items[i])
            h.run_both(
                0x02ad0cd0, x_in={0: self_va, 1: arg1}, mem_init=mem,
                check_ranges=[(self_va + 0x1a0, 8)], stubs=st_cd0,
                label=f"cd0_fl={fl}_n={cnt}",
            )

    # 0x02ad0d50, 0x02ad0db0, 0x02ad0e10, 0x02ad0e70, 0x02ad0ed0
    table = [
        (0x02ad0d50, 0x04, 0x02aef8e0),
        (0x02ad0db0, 0x04, 0x02aef950),
        (0x02ad0e10, 0x08, 0x02aefd90),
        (0x02ad0e70, 0x10, 0x02af11d0),
        (0x02ad0ed0, 0x20, 0x02af1350),
    ]
    for pc, bit, callee in table:
        stubs = {callee: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_lr()))}
        for fl in (0, 1, bit, bit | 1):
            for cnt in (0, 2):
                mem = {self_va + 0x08: u32(fl), self_va + 0x30: u32(cnt), self_va + 0x38: u64(arr_va)}
                for i in range(cnt):
                    mem[arr_va + i * 8] = u64(items[i])
                h.run_both(pc, x_in={0: self_va, 1: arg1}, mem_init=mem, stubs=stubs,
                           label=f"{pc:x}_fl={fl:x}_n={cnt}")


def test_modelscene_inners(h: Harness):
    """22..29. 8 ModelScene inner helpers (0x02aef8a0..0x02af1350 incl. 0x02aef960)."""
    obj = HEAP_BASE + 0x1000
    wmgr = HEAP_BASE + 0x12000

    # 0x02aef8a0
    st_8a0 = {0x02af9fe0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_lr()))}
    for flags in (0x00, 0x40, 0x80, 0xC0, 0xFF, 0x123400C0):
        h.run_both(0x02aef8a0, x_in={0: obj, 1: wmgr}, mem_init={obj + 0x55e4: u32(flags)},
                   stubs=st_8a0, label=f"8a0_fl={flags:x}")

    # 0x02aef8d0
    st_8d0 = {0x02afa160: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_lr()))}
    h.run_both(0x02aef8d0, x_in={0: obj, 1: wmgr}, stubs=st_8d0, label="8d0")

    # 0x02aef8e0
    sub_arr = HEAP_BASE + 0x14000
    st_8e0 = {
        0x02b50250: lambda ctx, sa: ctx.log.append(("0250", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
        0x02afa1e0: lambda ctx, sa: ctx.log.append(("a1e0", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
        0x02b246f0: lambda ctx, sa: ctx.log.append(("46f0", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
    }
    for cnt in (0, 1, 3):
        mem = {obj + 0x108: u32(cnt), obj + 0x110: u64(sub_arr), obj + 0x5628: u64(HEAP_BASE + 0x18000)}
        h.run_both(0x02aef8e0, x_in={0: obj, 1: wmgr}, mem_init=mem, stubs=st_8e0, label=f"8e0_n={cnt}")

    # 0x02aef950, 0x02aefd90, 0x02af11d0, 0x02af1350 (stubbing 0x02aef960)
    st_960 = {
        0x02aef960: lambda ctx, sa: ctx.log.append((
            "960", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4), ctx.get_lr(),
        )),
    }
    h.run_both(0x02aef950, x_in={0: obj, 1: wmgr}, stubs=st_960, label="950")
    h.run_both(0x02aefd90, x_in={0: obj, 1: wmgr}, stubs=st_960, label="d90")
    h.run_both(0x02af11d0, x_in={0: obj, 1: wmgr}, stubs=st_960, label="11d0")

    cb_obj  = HEAP_BASE + 0x15000
    cb_vtbl = HEAP_BASE + 0x15200
    fn_cb68 = STUB_BASE + 0x0400
    st_1350 = {
        **st_960,
        fn_cb68: lambda ctx, sa: ctx.log.append(("cb68", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
    }
    for has_cb in (False, True):
        mem = {
            obj + 0x55d8: u64(cb_obj if has_cb else 0),
            cb_obj: u64(cb_vtbl),
            cb_vtbl + 0x68: u64(fn_cb68),
        }
        h.run_both(0x02af1350, x_in={0: obj, 1: wmgr}, mem_init=mem, stubs=st_1350, label=f"1350_cb={int(has_cb)}")

    # 0x02aef960 full test (both w2>1 & w2<=1, w4==0 & w4!=0, wmgr!=0 & wmgr==0, cap clamping)
    job_pool = HEAP_BASE + 0x16000
    job_vtbl = HEAP_BASE + 0x17000
    fn_job10 = STUB_BASE + 0x0440
    got_908  = h.rd_clean64(0x04319908)

    stubs_full = {
        0x029b6380: lambda ctx, sa: ctx.log.append(("6380", ctx.get_x(0), ctx.get_lr())),
        0x029b6340: lambda ctx, sa: ctx.log.append(("6340", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
        0x029b6b90: lambda ctx, sa: ctx.log.append((
            "6b90", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
            ctx.get_x(3), ctx.get_x(4), ctx.get_x(5), ctx.get_lr(),
        )),
        fn_job10: lambda ctx, sa: ctx.log.append(("job10", ctx.get_x(0), ctx.get_lr())),
    }
    cases_960 = [
        ("s2_cnt3_start0_wmgr", 2, 3, 0, wmgr, 16, 0),
        ("s2_cnt3_start2_nowm", 2, 3, 2, 0,    16, 0),
        ("s2_cnt0_start0_nowm", 2, 0, 0, 0,    16, 0),
        ("s2_cap_clamp",        3, 4, 1, wmgr, 3,  0),
        ("s0_sub3_wmgr",        0, 2, 0, wmgr, 16, 3),
        ("s1_sub3_start3_nowm", 1, 2, 3, 0,    16, 3),
        ("s1_sub0_start0_nowm", 1, 2, 0, 0,    16, 0),
    ]
    for desc, stage, cnt, start, wm, cap, n_sub in cases_960:
        mem = {
            obj + 0x108: u32(n_sub),
            obj + 0x110: u64(sub_arr),
            obj + 0x56f8: u32(cap),
            obj + 0x5700: u64(job_pool),
            got_908: u32(0x5),
            job_vtbl + 0x10: u64(fn_job10),
        }
        for ji in range(16):
            mem[job_pool + ji * 0x30] = u64(job_vtbl)
        for si in range(n_sub):
            # Alternate bit0 set/clear
            mem[sub_arr + si * 0x430 + 0x3c8] = u8(1 if (si != 1) else 0)
        h.run_both(
            0x02aef960,
            x_in={0: obj, 1: wm, 2: stage, 3: cnt, 4: start},
            mem_init=mem,
            check_ranges=[(job_pool, 16 * 0x30)],
            stubs=stubs_full,
            label=desc,
        )


def test_mainscene_tiny_callees(h: Harness):
    """30..42. 13 tiny MainScene::calc callees (1..14 insns each)."""
    obj = HEAP_BASE + 0x1000

    # 30, 31: 0x010b2540, 0x010cf220 (1i ret)
    h.run_both(0x010b2540, x_in={0: obj}, check_x0=True, stubs={}, label="noop_010b2540")
    h.run_both(0x010cf220, x_in={0: obj}, check_x0=True, stubs={}, label="noop_010cf220")

    # 32..35: 2i thunks
    h.run_both(0x017f6710, x_in={0: obj},
               stubs={0x017f64a0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr()))},
               label="017f6710")
    h.run_both(0x0148c520, x_in={0: obj},
               stubs={0x0147c1d0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr()))},
               label="0148c520")
    h.run_both(0x01851d00, x_in={0: obj},
               stubs={0x01876e70: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr()))},
               label="01851d00")
    h.run_both(0x015652f0, x_in={0: obj},
               stubs={0x0154f1b0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr()))},
               label="015652f0")

    # 36: 0x01ff1bf0 (direct load from 0x042ffd28 -> b 0x01ffcd80)
    h.run_both(0x01ff1bf0, x_in={0: obj},
               stubs={0x01ffcd80: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr()))},
               label="01ff1bf0")

    # 37: 0x02665d20 (GOT 0x042d4110 -> optional b 0x02f33560)
    got_4110 = h.rd_clean64(0x042d4110)
    for ptr in (0, HEAP_BASE + 0x2200):
        h.run_both(0x02665d20, mem_init={got_4110: u64(ptr)},
                   stubs={0x02f33560: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr()))},
                   label=f"02665d20_p={ptr:x}")

    # 38 & 39: 0x01f1dae0 & 0x01f1db10 (GOT 0x042d3d30, offset +0x4fa3d0)
    got_3d30 = h.rd_clean64(0x042d3d30)
    target_va = HEAP_BASE + 0xa3d0
    fake_base = target_va - 0x004fa3d0
    for pc, init_val in ((0x01f1dae0, 0x00000123), (0x01f1dae0, 0x00000400),
                         (0x01f1db10, 0xFFFFFFFF), (0x01f1db10, 0x00000421)):
        h.run_both(pc, mem_init={got_3d30: u64(0)}, stubs={}, label=f"{pc:x}_null")
        h.run_both(pc, mem_init={got_3d30: u64(fake_base), target_va: u32(init_val)},
                   check_ranges=[(target_va, 4)], stubs={}, label=f"{pc:x}_v={init_val:x}")

    # 40: 0x021014c0
    h.run_both(0x021014c0, x_in={0: obj},
               stubs={
                   0x02089140: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                   0x02082c90: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
               },
               label="021014c0")

    # 41: 0x0156feb0
    arr = HEAP_BASE + 0x3000
    for cnt in (0, 1, 4):
        h.run_both(0x0156feb0, x_in={0: obj},
                   mem_init={obj + 0x10: u32(cnt), obj + 0x18: u64(arr)},
                   stubs={0x015726b0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr()))},
                   label=f"0156feb0_n={cnt}")

    # 42: 0x01b12d30
    h.run_both(0x01b12d30, x_in={0: obj},
               stubs={
                   0x01af3200: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                   0x01b262a0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                   0x01b02870: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
               },
               label="01b12d30")


def test_wave_e_mainscene_callees(h: Harness):
    """Wave E (12 PCs): Remaining cold callees of MainScene::calc (0x01fe5dc0).
    Note: Test callers BEFORE callees so Unicorn never reuses an unhooked cached TB for a hooked stub!
    """
    dst = HEAP_BASE + 0x100
    obj = HEAP_BASE + 0x1000
    ret_obj_a = HEAP_BASE + 0x3000
    ret_obj_b = HEAP_BASE + 0x3800

    # 46: 0x01e8b500 (counters + loop: 0 iters, 3 iters w/ null / active / +0x4d8!=0)
    for c_d4c, c_d30, c_d34, n_iters in ((0, 0, 0, 0), (5, 1, 9, 3)):
        st_cnt = [0]
        def s_b40(ctx, sa):
            st_cnt[0] = 0
            ctx.log.append((sa, ctx.get_x(8), ctx.get_lr()))
            ctx.wr(ctx.get_x(8), struct.pack("<B3xIB", 0, 0x11223344, 1))
        def s_b60(ctx, sa):
            ctx.log.append((sa, ctx.get_x(8), ctx.get_lr()))
            ctx.wr(ctx.get_x(8), struct.pack("<B3xIB", 0xFF, 1, 0))
        def s_3fc0(ctx, sa):
            ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_lr()))
            ctx.wr(ctx.get_x(0), ctx.rd(ctx.get_x(1), 1))
        def s_6950(ctx, sa, lim=n_iters):
            ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_lr()))
            ctx.set_x(0, 1 if st_cnt[0] < lim else 0)
        def s_6810(ctx, sa):
            ctx.log.append((sa, ctx.get_x(0), ctx.get_lr()))
            st_cnt[0] += 1
        def s_ab780(ctx, sa):
            ctx.log.append((sa, ctx.get_x(0), ctx.get_lr()))
            ctx.set_x(0, 0 if st_cnt[0] == 0 else (ret_obj_a if st_cnt[0] == 1 else ret_obj_b))
        def s_a6240(ctx, sa):
            ctx.log.append((sa, ctx.get_x(0), ctx.get_lr()))
            ctx.set_x(0, 1 if ctx.get_x(0) == ret_obj_a + 0x10 else 0)
        def s_f1d850(ctx, sa):
            ctx.log.append((sa, ctx.get_lr()))
        h.run_both(0x01e8b500, x_in={0: obj},
                   mem_init={
                       obj + 0xd30: u32(c_d30), obj + 0xd34: u32(c_d34), obj + 0xd4c: u32(c_d4c),
                       ret_obj_a + 0x4d8: u32(0),
                       ret_obj_b + 0x4d8: u32(7),
                   },
                   check_ranges=[(obj + 0xd30, 0x24)],
                   stubs={
                       0x01e66b40: s_b40, 0x01e66b60: s_b60, 0x01da3fc0: s_3fc0,
                       0x01e66950: s_6950, 0x01e66810: s_6810, 0x01eab780: s_ab780,
                       0x01ea6240: s_a6240, 0x01f1d850: s_f1d850,
                   },
                   label=f"01e8b500_n={n_iters}")

    # 43: 0x01e66b40 (tail-call 0x01e665e0(x8, 1, 1, 0))
    h.run_both(0x01e66b40, x_in={8: dst},
               stubs={0x01e665e0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_lr()))},
               label="01e66b40")

    # 44: 0x01e66b60 (PlayerIdIter::end_x8 -> [x8]=0xff, [x8+4]=1, [x8+8]=0)
    h.run_both(0x01e66b60, x_in={8: dst},
               mem_init={dst: b"\xAA" * 16},
               check_ranges=[(dst, 16)],
               stubs={},
               label="01e66b60")

    # 45: 0x01e66950 (PlayerIdIter::operator!= across valid 0..7 and invalid 8, 0x7f, 0xff)
    p0 = HEAP_BASE + 0x200
    p1 = HEAP_BASE + 0x220
    for b0 in (0, 3, 7, 8, 0x80, 0xFF):
        for b1 in (0, 3, 7, 8, 0xFE, 0xFF):
            h.run_both(0x01e66950, x_in={0: p0, 1: p1},
                       mem_init={p0: bytes([b0]), p1: bytes([b1])},
                       check_x0=True, stubs={},
                       label=f"01e66950_{b0:02x}_{b1:02x}")

    # 48: 0x016415f0 (caller of 0x0163e9a0)
    got_0780 = h.rd_clean64(0x042d0780)
    mgr_0780 = HEAP_BASE + 0x4000
    sub_p    = HEAP_BASE + 0x4400
    for f_ab0, b68, p_val, f_ff10 in (
        (0, 0, 0, 0), (1, 0, 0, 0), (0, 1, 0, 0), (1, 1, sub_p, 0), (0, 1, sub_p, 1)
    ):
        def s_ab0(ctx, sa, r=f_ab0):
            ctx.log.append((sa, struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0], ctx.get_lr()))
            ctx.set_x(0, r)
        def s_ff10(ctx, sa, r=f_ff10):
            ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_lr()))
            ctx.set_x(0, r)
        h.run_both(0x016415f0, x_in={0: obj},
                   mem_init={
                       obj + 0x68: bytes([b68]),
                       got_0780: u64(mgr_0780),
                       mgr_0780 + 0x100: u64(p_val),
                   },
                   check_ranges=[(obj + 0x68, 4)],
                   stubs={
                       0x0163e9a0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                       0x01fe8ab0: s_ab0,
                       0x01641680: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                       0x0168ff10: s_ff10,
                       0x010b5f20: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                   },
                   label=f"016415f0_{f_ab0}_{b68}_{int(p_val!=0)}_{f_ff10}")

    # 47: 0x0163e9a0 (6x calls to 0x014de3a0 on GOT slots)
    h.run_both(0x0163e9a0, x_in={0: obj},
               stubs={0x014de3a0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr()))},
               label="0163e9a0")

    # 49: 0x014616d0 (EventFlowMgr::calc: null x20, state!=5, state==5 w/ match & mismatch x1da0)
    ev_mgr = HEAP_BASE + 0x5000
    ev_x20 = HEAP_BASE + 0x9000
    ev_vt  = HEAP_BASE + 0x9100
    STUB_EV_V0 = STUB_BASE + 0x900
    for x20_v, st8, x1da0_match in ((0, 0, False), (ev_x20, 3, True), (ev_x20, 5, False), (ev_x20, 5, True)):
        h.run_both(0x014616d0, x_in={0: ev_mgr},
                   mem_init={
                       ev_mgr + 0x1d90: u64(x20_v),
                       ev_mgr + 0x1da0: u64(ev_x20 if x1da0_match else (ev_x20 + 0x100)),
                       ev_x20 + 0x00: u64(ev_vt),
                       ev_x20 + 0x08: u32(st8),
                       ev_vt  + 0x00: u64(STUB_EV_V0),
                   },
                   check_ranges=[(ev_mgr + 0x1d90, 0x18)],
                   stubs={
                       0x01461730: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                       0x01462f80: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                       STUB_EV_V0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                   },
                   label=f"014616d0_{int(x20_v!=0)}_{st8}_{int(x1da0_match)}")

    # 51: 0x01ca3460 (caller of 0x01fe8230)
    got_3e50 = h.rd_clean64(0x042d3e50)
    tail_obj = HEAP_BASE + 0x9400
    for active in (0, 1):
        def s_8230(ctx, sa, a=active):
            ctx.log.append((sa, ctx.get_lr()))
            ctx.set_x(0, a)
        def s_fcf0(ctx, sa):
            ctx.log.append((sa, ctx.get_lr()))
            ctx.set_x(0, 0x06412340)
        h.run_both(0x01ca3460, x_in={0: obj},
                   mem_init={got_3e50: u64(tail_obj)},
                   stubs={
                       0x01fe8230: s_8230,
                       0x01ca3500: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                       0x010e4d50: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                       0x01d1fcf0: s_fcf0,
                       0x01d26b70: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                       0x01d23660: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_lr())),
                       0x01d29710: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                       0x01bdb290: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                       0x01ca3760: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                       0x01ca3820: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                       0x01cc2ae0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                   },
                   label=f"01ca3460_act={active}")

    # 50: 0x01fe8230 (null, non-match hash, exact 0x758f7eaf match)
    for r_7b0, r_bf0 in ((0, 0), (0x1234, 0x11111111), (0x5678, 0x758f7eaf)):
        def s_7b0(ctx, sa, v=r_7b0):
            ctx.log.append((sa, ctx.get_lr()))
            ctx.set_x(0, v)
        def s_870(ctx, sa):
            ctx.log.append((sa, ctx.get_x(0), ctx.get_lr()))
            ctx.set_x(0, 0xABCD0000)
        def s_bf0(ctx, sa, v=r_bf0):
            ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_lr()))
            ctx.set_x(0, v)
        h.run_both(0x01fe8230, check_x0=True,
                   stubs={0x02f027b0: s_7b0, 0x02f02870: s_870, 0x01001bf0: s_bf0},
                   label=f"01fe8230_{int(r_7b0!=0)}_{r_bf0:x}")

    # 53: 0x011978b0 (caller of 0x011570e0)
    for b_f60 in (1, 0):
        h.run_both(0x011978b0, x_in={0: obj},
                   mem_init={obj + 0xf60: bytes([b_f60])},
                   stubs={
                       0x0118d860: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                       0x011570e0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                   },
                   label=f"011978b0_f60={b_f60}")

    # 52: 0x011570e0 (fe8ab0=0/1 x flag_f20=0/1)
    for f_ab0, b_f20 in ((0, 0), (0, 1), (1, 0), (1, 1)):
        def s_ab0_2(ctx, sa, r=f_ab0):
            ctx.log.append((sa, struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0], ctx.get_lr()))
            ctx.set_x(0, r)
        h.run_both(0x011570e0, x_in={0: obj},
                   mem_init={obj + 0xf20: bytes([b_f20])},
                   check_ranges=[(obj + 0xf20, 4)],
                   stubs={
                       0x01fe8ab0: s_ab0_2,
                       0x0156d720: lambda ctx, sa: ctx.log.append((sa, ctx.get_lr())),
                   },
                   label=f"011570e0_{f_ab0}_{b_f20}")

    # 54: 0x01fed850 (MainScene->vt[+0x98]: opt null vs non-null tail 0x01d18dd0)
    got_1a38 = h.rd_clean64(0x042d1a38)
    got_1cd8 = h.rd_clean64(0x042d1cd8)
    got_79e0 = h.rd_clean64(0x042d79e0)
    got_aa38 = h.rd_clean64(0x042faa38)
    for opt_v in (0, HEAP_BASE + 0x9800):
        h.run_both(0x01fed850,
                   mem_init={
                       got_1a38: u64(HEAP_BASE + 0x9500),
                       got_1cd8: u64(HEAP_BASE + 0x9600),
                       got_79e0: u64(HEAP_BASE + 0x9700),
                       got_aa38: u64(opt_v),
                   },
                   stubs={
                       0x01201170: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                       0x010f69a0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                       0x011f3d40: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                       0x01d18dd0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                   },
                   label=f"01fed850_opt={int(opt_v!=0)}")


def test_wave_f_eng5_other(h: Harness):
    def mk_log(tag, nargs=1, ret=0, ret_s0=None):
        def fn(ctx, sa):
            ctx.log.append((tag, ctx.get_lr(), tuple(ctx.get_x(i) for i in range(nargs))))
            if ret_s0 is not None:
                ctx.set_s(0, ret_s0)
            else:
                ctx.set_x(0, ret)
        return fn

    # ---- 55. 0x01462f80: EventFlow::tickStateMachine ----
    ev = HEAP_BASE + 0x10000
    for desc, st0, cnt0, ea0, r1, r2, rb360, r3, r4 in (
        ("st0_noop",           0, 0, 0, 6, 0, 0, 6, 6),
        ("st1_stay6",          1, 4, 0, 6, 0, 0, 6, 6),
        ("st1_2_fail2_5_ea0",  1, 0, 0, 2, 0, 0, 6, 6),
        ("st1_2_ok2_failb_5",  1, 0, 1, 2, 1, 0, 6, 6),
        ("st1_2_3_4_5_chain",  1, 0, 0, 2, 1, 1, 4, 5),
        ("st3_stay6",          3, 7, 0, 6, 0, 0, 6, 6),
        ("st4_stay6",          4, 2, 0, 6, 0, 0, 6, 6),
        ("st5_nonzero_cnt",    5, 3, 0, 6, 0, 0, 6, 6),
    ):
        def st_5300(ctx, sa):
            val = struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]
            ctx.log.append(("5300", ctx.get_lr(), ctx.get_x(0), val))
        h.run_both(
            0x01462f80, x_in={0: ev},
            mem_init={ev + 8: u32(st0), ev + 0xc: u32(cnt0), ev + 0x2ea0: u32(ea0)},
            check_ranges=[(ev + 8, 8)],
            stubs={
                0x01463130: mk_log("t1", 1, ret=r1),
                0x014638a0: mk_log("t2", 1, ret=r2),
                0x0144b360: mk_log("b360", 2, ret=rb360),
                0x01465300: st_5300,
                0x01463450: mk_log("t3", 1, ret=r3),
                0x01463740: mk_log("t4", 1, ret=r4),
                0x0144b4f0: mk_log("b4f0", 1),
                0x0265fee0: mk_log("fee0", 0),
            },
            label=f"01462f80_{desc}",
        )

    # ---- 56. 0x01463130: EventFlow::tickState1 ----
    vt_s  = HEAP_BASE + 0x20000
    s1_in = HEAP_BASE + 0x20100
    s2_in = HEAP_BASE + 0x20200
    d1_bf = HEAP_BASE + 0x20300
    d2_bf = HEAP_BASE + 0x20400
    emp_s = HEAP_BASE + 0x20500
    STUB_S18 = STUB_BASE + 0x1010
    for desc, cnt0, ea0, s2b, cap1, same_d2, r_load, r_61e0, r_ff60 in (
        ("nz_err1",      1, 0, b"ok\x00",     16, False, 1, 1, 0),
        ("nz_0_ea0_f0",  1, 0, b"ok\x00",     16, False, 1, 0, 0),
        ("nz_0_ea0_f1",  1, 0, b"ok\x00",     16, False, 1, 0, 1),
        ("nz_0_ea1",     1, 1, b"ok\x00",     16, False, 1, 0, 0),
        ("nz_other2",    1, 0, b"ok\x00",     16, False, 1, 2, 0),
        ("init_ea0_ok",  0, 0, b"\x00",       16, False, 1, 0, 1),
        ("init_trunc",   0, 1, b"hello\x00",   4, True,  0, 0, 0),
        ("init_ea1_ok",  0, 1, b"ab\x00",     16, False, 1, 2, 0),
    ):
        def st_memcpy(ctx, sa):
            d, s, n = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
            ctx.log.append(("memcpy", ctx.get_lr(), d, s, n))
            if n > 0:
                ctx.wr(d, ctx.rd(s, n))
        def st_5300_b(ctx, sa):
            val = struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]
            ctx.log.append(("5300", ctx.get_lr(), ctx.get_x(0), val))
        mem = {
            ev + 0xc:    u32(cnt0),
            ev + 0x2df0: u64(vt_s),
            ev + 0x2df8: u64(s1_in),
            ev + 0x2e48: u64(vt_s),
            ev + 0x2e50: u64(s2_in),
            ev + 0x2ea0: u32(ea0),
            ev + 0x2ed8: u64(d1_bf),
            ev + 0x2ee0: u32(cap1),
            ev + 0x2f30: u64(s2_in if same_d2 else d2_bf),
            ev + 0x2f38: u32(16),
            ev + 0x5884: u8(0x20),
            vt_s + 0x18: u64(STUB_S18),
            s1_in:       b"EventName123\x00",
            s2_in:       s2b,
            d1_bf:       b"\xCC" * 16,
            d2_bf:       b"\xDD" * 16,
            emp_s:       b"\x00",
            0x042d0668:  u64(vt_s - 0x10),
            0x042d0660:  u64(emp_s),
        }
        h.run_both(
            0x01463130, x_in={0: ev}, mem_init=mem,
            check_ranges=[(ev + 0x5884, 4), (d1_bf, 16), (d2_bf, 16)],
            check_x0=True,
            stubs={
                STUB_S18:   mk_log("s18", 1),
                0x029904f0: mk_log("904f0", 2),
                0x010568c0: mk_log("568c0", 3),
                0x0265fec0: mk_log("5fec0", 1),
                0x0320e430: st_memcpy,
                0x01465e40: mk_log("5e40", 1, ret=r_load),
                0x01465ad0: mk_log("5ad0", 1, ret=r_load),
                0x01465300: st_5300_b,
                0x014661e0: mk_log("61e0", 1, ret=r_61e0),
                0x0265ff60: mk_log("5ff60", 0, ret=r_ff60),
            },
            label=f"01463130_{desc}",
        )

    # ---- 57. 0x014638a0: EventFlow::tickState2 ----
    arr_out = HEAP_BASE + 0x21000
    arr_in  = HEAP_BASE + 0x21200
    for desc, r_63b0, n_out in (("fail", 0, 0), ("ok_0", 1, 0), ("ok_2", 1, 2)):
        mem = {
            ev + 0x38: u64(arr_out),
            ev + 0x40: u32(n_out),
            ev + 0xa8: u64(0x06412340),
            # outer[0]: w9=0 (skipped)
            arr_out + 0x18: u64(0), arr_out + 0x20: u32(0),
            # outer[1]: 3 inner items
            arr_out + 0x30 + 0x18: u64(arr_in), arr_out + 0x30 + 0x20: u32(3),
            arr_in + 0x00 + 0x40: u8(0), arr_in + 0x00 + 0x41: u8(0),
            arr_in + 0x48 + 0x40: u8(1), arr_in + 0x48 + 0x41: u8(1),
            arr_in + 0x90 + 0x38: u64(0x06422220), arr_in + 0x90 + 0x40: u8(0), arr_in + 0x90 + 0x41: u8(1),
        }
        def st_dd50(ctx, sa):
            p = ctx.get_x(0)
            ctx.log.append(("dd50", ctx.get_lr(), struct.unpack("<6Q", ctx.rd(p, 48)), ctx.get_x(1), ctx.get_x(2)))
        h.run_both(
            0x014638a0, x_in={0: ev}, mem_init=mem,
            check_ranges=[(ev + 0x78, 8)],
            check_x0=True,
            stubs={
                0x014663b0: mk_log("63b0", 3, ret=r_63b0),
                0x0145dd50: st_dd50,
                0x01463b80: mk_log("3b80", 2),
                0x01463cf0: mk_log("3cf0", 2),
                0x0144b300: mk_log("b300", 2),
                0x01463e60: mk_log("3e60", 2),
                0x01463fe0: mk_log("3fe0", 2),
            },
            label=f"014638a0_{desc}",
        )

    # ---- 58. 0x01463450: EventFlow::tickState3 ----
    act_p  = HEAP_BASE + 0x22000
    act_vt = HEAP_BASE + 0x22100
    p98_o  = HEAP_BASE + 0x22200
    id_buf = HEAP_BASE + 0x22300
    g_478  = HEAP_BASE + 0x22400
    r_480  = HEAP_BASE + 0x22410
    STUB_ACT20 = STUB_BASE + 0x1020
    for desc, cnt0, ea0, ea4, x94, r_bb70, fa40_hit, r_b7f0, gv, rtti_ok in (
        ("nz_fin_ea0",   1, 0, 0, 0, 0, 0, 0, 1, 1),
        ("nz_stay6",     1, 0, 0, 1, 0, 0, 0, 1, 1),
        ("nz_fin_ea1",   1, 1, 0, 1, 1, 0, 0, 1, 1),
        ("init_ea1",     0, 1, 0, 0, 0, 0, 0, 1, 1),
        ("init_ea4_hit", 0, 0, 7, 0, 0, 1, 0, 1, 1),
        ("init_rtti_ok", 0, 0, 7, 0, 0, 2, 0, 0, 1),
        ("init_rtti_no", 0, 0, 0, 0, 0, 2, 0, 1, 0),
        ("init_b7f0_nz", 0, 0, 0, 0, 0, 3, 5, 1, 1),
    ):
        def st_fa40(ctx, sa, _mode=fa40_hit):
            dst_s = ctx.get_x(0)
            k_p   = ctx.get_x(1)
            k_v   = struct.unpack("<I", ctx.rd(k_p, 4))[0] if k_p else 0
            lr    = ctx.get_lr()
            ctx.log.append(("fa40", lr, k_v, ctx.get_x(2)))
            if _mode == 1 or (_mode == 2 and lr != 0x01463568) or (_mode == 3):
                ctx.wr(dst_s, u64(act_p) + u8(1) + u8(1))
            else:
                ctx.wr(dst_s, u64(0) + u8(0) + u8(0))
        def st_ga_3450(ctx, sa):
            ctx.log.append(("ga", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, 1)
        def st_gr_3450(ctx, sa):
            ctx.log.append(("gr", ctx.get_lr(), ctx.get_x(0)))
            ctx.wr(ctx.get_x(0), u8(1))
        def st_memcpy2(ctx, sa):
            d, s, n = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
            ctx.log.append(("memcpy", ctx.get_lr(), d, s, n))
            if n > 0:
                ctx.wr(d, ctx.rd(s, n))
        mem = {
            ev + 0xc:    u32(cnt0),
            ev + 0x94:   u32(x94),
            ev + 0x2ea0: u32(ea0),
            ev + 0x2ea4: u32(ea4),
            ev + 0x2ed0: u64(vt_s),
            ev + 0x2ed8: u64(s1_in),
            ev + 0x5830: u64(d1_bf),
            ev + 0x5838: u32(8),
            ev + 0x5880: u32(0),
            vt_s + 0x18: u64(STUB_S18),
            s1_in:       b"FlowRun\x00",
            d1_bf:       b"\xEE" * 16,
            emp_s:       b"\x00",
            act_p:       u64(act_vt),
            act_p + 0x98: u64(p98_o),
            act_vt + 0x20: u64(STUB_ACT20),
            p98_o + 0x290: u64(0x06433330),
            id_buf:      u32(r_b7f0),
            id_buf + 8:  u32(42),
            g_478:       u8(gv),
            r_480:       u64(0),
            0x042d0660:  u64(emp_s),
            0x042e1470:  u64(id_buf),
            0x042e1478:  u64(g_478),
            0x042e1480:  u64(r_480),
        }
        h.run_both(
            0x01463450, x_in={0: ev}, mem_init=mem,
            check_ranges=[(d1_bf, 16), (ev + 0x5880, 4), (r_480, 8)],
            check_x0=True,
            stubs={
                STUB_S18:   mk_log("s18", 1),
                0x0320e430: st_memcpy2,
                0x0144b550: mk_log("b550", 1),
                0x0103fa40: st_fa40,
                0x0103fcc0: mk_log("fcc0", 1),
                0x01af2540: mk_log("2540", 2),
                0x0144b7f0: mk_log("b7f0", 1, ret=id_buf),
                0x0320e3e0: st_ga_3450,
                0x0320e3f0: st_gr_3450,
                STUB_ACT20: mk_log("rtti", 2, ret=rtti_ok),
                0x014692f0: mk_log("92f0", 1, ret=id_buf + 8),
                0x0144b410: mk_log("b410", 1),
                0x01468380: mk_log("8380", 1),
                0x032049f0: mk_log("49f0", 2),
                0x0144b5b0: mk_log("b5b0", 1),
                0x0144bb70: mk_log("bb70", 1, ret=r_bb70),
                0x0144b480: mk_log("b480", 1),
                0x0144b620: mk_log("b620", 1),
            },
            label=f"01463450_{desc}",
        )

    # ---- 59. 0x01463740: EventFlow::tickState4 ----
    for desc, cnt0, id5880, gv, rtti_ok, ea0, r_2640 in (
        ("nz_ea1",       1, 5, 1, 1, 1, 0),
        ("init_rtti_ok", 0, 5, 0, 1, 0, 1),
        ("init_rtti_no", 0, 5, 1, 0, 0, 0),
        ("init_id0",     0, 0, 1, 1, 0, 1),
    ):
        def st_fa40_4(ctx, sa):
            ctx.log.append(("fa40", ctx.get_lr(), ctx.get_x(1), ctx.get_x(2)))
            ctx.wr(ctx.get_x(0), u64(act_p) + u8(1) + u8(1))
        def st_5300_4(ctx, sa):
            val = struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]
            ctx.log.append(("5300", ctx.get_lr(), ctx.get_x(0), val))
        mem = {
            ev + 0xc:     u32(cnt0),
            ev + 0x2ea0:  u32(ea0),
            ev + 0x5880:  u32(id5880),
            act_p:        u64(act_vt),
            act_vt + 0x20: u64(STUB_ACT20),
            g_478:        u8(gv),
            r_480:        u64(0),
            0x042e1470:   u64(id_buf),
            0x042e1478:   u64(g_478),
            0x042e1480:   u64(r_480),
        }
        h.run_both(
            0x01463740, x_in={0: ev}, mem_init=mem,
            check_ranges=[(r_480, 8)], check_x0=True,
            stubs={
                0x0103fa40: st_fa40_4,
                0x0103fcc0: mk_log("fcc0", 1),
                0x0320e3e0: lambda ctx, sa: (ctx.log.append(("ga", ctx.get_lr())), ctx.set_x(0, 1)),
                0x0320e3f0: lambda ctx, sa: (ctx.log.append(("gr", ctx.get_lr())), ctx.wr(ctx.get_x(0), u8(1))),
                STUB_ACT20: mk_log("rtti", 2, ret=rtti_ok),
                0x01469350: mk_log("9350", 2),
                0x01af2640: mk_log("2640", 1, ret=r_2640),
                0x01af25f0: mk_log("25f0", 1),
                0x01af2580: mk_log("2580", 1),
                0x01468510: mk_log("8510", 2),
                0x01465300: st_5300_4,
            },
            label=f"01463740_{desc}",
        )

    # ---- 60. 0x01201170: MainScene::vfn_98 weather/time calc ----
    w_obj  = HEAP_BASE + 0x30000
    w_got  = HEAP_BASE + 0x23000
    w_vt   = HEAP_BASE + 0x23100
    w_pos  = HEAP_BASE + 0x23200
    w_vals = HEAP_BASE + 0x23300
    w_g70  = HEAP_BASE + 0x23400
    w_r78  = HEAP_BASE + 0x23410
    STUB_F0 = STUB_BASE + 0x1030
    for desc, r_9640, hr, r_b970, same_f, fe_hit, gv, rtti_ok, b23c, diff_v in (
        ("early_0",     0,  8, 1, True,  0, 1, 1, 0, 0),
        ("hr2_diff",    1,  2, 0, False, 1, 0, 1, 1, 450),
        ("hr10_same",   1, 10, 1, True,  1, 1, 0, 1, 950),
        ("hr5_negdiff", 1,  5, 1, False, 0, 1, 1, 1, -50),
        ("hr6_b23c0",   1,  6, 1, True,  1, 1, 1, 0, 0),
    ):
        t_pack = (2020 & 0xffff) | (4 << 16) | (15 << 24) | ((hr & 0xff) << 32) | (30 << 40) | (45 << 48)
        lr_to_f0 = {0x012013bc: 0, 0x012013d0: 1, 0x012013f8: 2, 0x01201414: 3, 0x01201430: 4}
        def st_f0(ctx, sa):
            i = lr_to_f0[ctx.get_lr()]
            ctx.log.append(("f0", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, w_vals + i * 4)
        def st_fe00(ctx, sa, _h=fe_hit):
            ctx.log.append(("fe00", ctx.get_lr(), ctx.get_x(1), ctx.get_x(2)))
            ctx.wr(ctx.get_x(0), (u64(act_p) + u8(1) + u8(0) + u8(1)) if _h else (u64(0) + u8(0) + u8(0) + u8(0)))
        mem = {
            w_got: u64(0x06411110),
            w_obj + 0x64da0: u64(w_vt),
            w_obj + 0x64dd0: u64(w_vt),
            w_obj + 0x64e00: u64(w_vt),
            w_obj + 0x64e30: u64(w_vt),
            w_vt + 0xf0:     u64(STUB_F0),
            w_obj + 0x651c8: u16(2020) + u8(4) + u8(15) + u8(hr),
            w_obj + 0x651d8: u16(2020) + u8(4) + u8(15 if same_f else 14) + u8(hr),
            w_obj + 0x651e8: u64(t_pack),
            w_obj + 0x651c8 + 0x23c: u32(b23c),
            w_obj + 0x65448: u8(1),
            w_pos:           f32p(100.5) + f32p(20.0) + f32p(-40.25),
            w_vals:          f32p(12.25) + f32p(7.75) + u32(0x12345678) + f32p(5.5) + f32p(3.25),
            act_p:           u64(act_vt),
            act_vt + 0x20:   u64(STUB_ACT20),
            w_g70:           u8(gv),
            w_r78:           u64(0),
            0x042d1cd0:      u64(w_got),
            0x042d1d68:      u64(id_buf),
            0x042d1d70:      u64(w_g70),
            0x042d1d78:      u64(w_r78),
        }
        h.run_both(
            0x01201170, x_in={0: w_obj}, mem_init=mem,
            check_ranges=[(w_obj + 0x651d0, 0x20), (w_obj + 0x65334, 0x24), (w_obj + 0x653f0, 0x20), (w_obj + 0x65448, 4)],
            stubs={
                0x01ee9640: mk_log("9640", 1, ret=r_9640),
                0x011fcac0: mk_log("cac0", 1, ret=t_pack),
                0x011fbcd0: mk_log("bcd0", 4),
                0x011fb970: mk_log("b970", 1, ret=r_b970),
                0x01201050: mk_log("1050", 2, ret=0x77),
                0x011fb9c0: mk_log("b9c0", 1),
                0x01200970: mk_log("0970", 1, ret=0x11),
                0x01200bc0: mk_log("0bc0", 1, ret=0x22),
                0x01200d80: mk_log("0d80", 1, ret_s0=0.75),
                0x0103fe00: st_fe00,
                0x0320e3e0: lambda ctx, sa: (ctx.log.append(("ga", ctx.get_lr())), ctx.set_x(0, 1)),
                0x0320e3f0: lambda ctx, sa: (ctx.log.append(("gr", ctx.get_lr())), ctx.wr(ctx.get_x(0), u8(1))),
                STUB_ACT20: mk_log("rtti", 2, ret=rtti_ok),
                0x01133c80: mk_log("3c80", 1, ret=w_pos),
                STUB_F0:    st_f0,
                0x01040040: mk_log("0040", 1),
                0x011fd420: mk_log("d420", 2, ret=(diff_v & 0xffffffff)),
                0x01201590: mk_log("1590", 1),
            },
            label=f"01201170_{desc}",
        )

    # ---- 61. 0x01d18dd0: MainScene::vfn_98 tail ----
    d1_g   = HEAP_BASE + 0x24000
    d1_tbl = HEAP_BASE + 0x24010
    d1_arr = HEAP_BASE + 0x24040
    for desc, gv, arr_v in (
        ("uninit_found", 0, [1, 2, 3, 4]),
        ("ready_empty",  1, []),
        ("ready_miss",   1, [9, 8, 7]),
    ):
        def st_5f40(ctx, sa):
            v = struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]
            ctx.log.append(("5f40", ctx.get_lr(), v, ctx.get_x(2)))
        mem = {
            d1_g: u8(gv),
            d1_tbl: u32(len(arr_v)),
            d1_tbl + 8: u64(d1_arr),
            d1_arr: b"".join(u32(v) for v in arr_v) if arr_v else u32(0),
            0x042d4b80: u64(d1_g),
            0x042d4b88: u64(d1_tbl),
        }
        h.run_both(
            0x01d18dd0, x_in={0: HEAP_BASE + 0x24100}, mem_init=mem,
            check_ranges=[(d1_g, 4)],
            stubs={
                0x0320e3e0: lambda ctx, sa: (ctx.log.append(("ga", ctx.get_lr())), ctx.set_x(0, 1)),
                0x010b55f0: mk_log("55f0", 1),
                0x0320e3f0: lambda ctx, sa: (ctx.log.append(("gr", ctx.get_lr())), ctx.wr(ctx.get_x(0), u8(1))),
                0x010b5f40: st_5f40,
                0x01d18ec0: mk_log("8ec0", 2),
                0x010b6250: mk_log("6250", 1),
            },
            label=f"01d18dd0_{desc}",
        )

    # ---- 62. 0x01d1fcf0: MainScene::calc #16 singleton getter ----
    h.run_both(0x01d1fcf0, check_x0=True, stubs={}, label="01d1fcf0")

    # ---- 63. 0x01ca3760: MainScene::calc #16 flag scan ----
    c760_obj = HEAP_BASE + 0x25000
    for desc, seq in (
        ("empty",      []),
        ("hit_280",    [(1, 0x280)]),
        ("hit_283",    [(0, 0), (1, 0x281), (1, 0x283), (1, 0x286)]),
        ("miss_all",   [(1, 0x27f), (1, 0x282), (1, 0x287)]),
        ("hit_286",    [(1, 0x284), (1, 0x286)]),
    ):
        def st_5640(ctx, sa):
            ctx.log.append(("5640", ctx.get_lr(), (ctx.get_x(0), ctx.get_x(1))))
            ctx.wr(ctx.get_x(0), u64(0))
        def st_6140(ctx, sa, _seq=seq):
            cur_i = struct.unpack("<Q", ctx.rd(ctx.get_x(0), 8))[0]
            ctx.log.append(("6140", ctx.get_lr()))
            ctx.set_x(0, 1 if cur_i >= len(_seq) else 0)
        def st_6240(ctx, sa, _seq=seq):
            cur_i = struct.unpack("<Q", ctx.rd(ctx.get_x(0), 8))[0]
            ctx.log.append(("6240", ctx.get_lr()))
            ctx.set_x(0, 0x06455000 + cur_i if _seq[cur_i][0] else 0)
        def st_e8c0(ctx, sa, _seq=seq):
            cur_i = ctx.get_x(0) - 0x06455000
            ctx.log.append(("e8c0", ctx.get_lr()))
            ctx.set_x(0, _seq[cur_i][1])
        def st_5c40(ctx, sa):
            p = ctx.get_x(0)
            cur_i = struct.unpack("<Q", ctx.rd(p, 8))[0]
            ctx.log.append(("5c40", ctx.get_lr()))
            ctx.wr(p, u64(cur_i + 1))
        h.run_both(
            0x01ca3760, x_in={0: c760_obj},
            mem_init={c760_obj + 0x2960: u8(0xAA)},
            check_ranges=[(c760_obj + 0x2960, 4)],
            stubs={
                0x01955640: st_5640,
                0x01955c30: mk_log("5c30", 2),
                0x01956140: st_6140,
                0x01956240: st_6240,
                0x0194e8c0: st_e8c0,
                0x01955c40: st_5c40,
            },
            label=f"01ca3760_{desc}",
        )

    # ---- 64. 0x01ca3820: MainScene::calc #16 villager group convo ----
    cv_mgr  = HEAP_BASE + 0x28000
    cv_grp  = HEAP_BASE + 0x2c000   # group base x22; list node at x25 = cv_grp + 0xe0
    cv_m0   = HEAP_BASE + 0x2c200   # member 0; link at +0x10
    cv_m1   = HEAP_BASE + 0x2c240   # member 1; link at +0x10
    cv_g21  = HEAP_BASE + 0x2c400
    cv_r23  = HEAP_BASE + 0x2c410
    cv_g30  = HEAP_BASE + 0x2c420
    cv_r38  = HEAP_BASE + 0x2c430
    cv_rng  = HEAP_BASE + 0x2c440
    cv_act  = HEAP_BASE + 0x2c500
    cv_avt  = HEAP_BASE + 0x2c580
    cv_sub  = HEAP_BASE + 0x40000
    cv_svt  = HEAP_BASE + 0x2c600
    cv_fvt  = HEAP_BASE + 0x2c640
    STUB_CV_F0  = STUB_BASE + 0x1040
    STUB_CV_A20 = STUB_BASE + 0x1050
    STUB_CV_S0  = STUB_BASE + 0x1060

    # Empty list fast path
    h.run_both(0x01ca3820, x_in={0: cv_mgr},
               mem_init={cv_mgr + 0x2488: u64(cv_mgr + 0x2480)},
               stubs={}, label="01ca3820_empty")

    for desc, has_spk, ok0, ok1, spk_t, bdc, spk_st, m1_t, m1_st, gv, rng_v in (
        ("null_spk",       False, 1, 1, 0, 0, 0, 0, 0, 1, 0),
        ("all_ok_st1_rng", True,  1, 1, 1, 0, 1, 1, 4, 0, 0x80000000),
        ("ok0_fail_st3",   True,  0, 1, 1, 0, 3, 1, 5, 1, 0),
        ("ok1_fail_bdc1",  True,  1, 0, 1, 1, 0, 2, 4, 1, 0),
        ("spk_t2_st0",     True,  1, 1, 2, 0, 0, 0, 4, 1, 0),
    ):
        sent_g = cv_mgr + 0x2480
        sent_m = cv_grp - 0x10  # x19 = x25 - 0xf0 = cv_grp - 0x10! (head at cv_grp+8, sentinel node at cv_grp)
        def st_fa40_cv(ctx, sa):
            ctx.log.append(("fa40", ctx.get_lr(), ctx.get_x(1), ctx.get_x(2)))
            ctx.wr(ctx.get_x(0), u64(cv_act) + u8(1) + u8(1))
        mem = {
            cv_mgr + 0x2488:  u64(cv_grp + 0xe0),
            cv_grp + 0xe0 + 8: u64(sent_g),
            cv_grp + 0x08:    u64(cv_m0 + 0x10),
            cv_grp + 0x10:    u32(2),
            cv_grp + 0xd0:    u64(cv_m0 if has_spk else 0),
            cv_grp + 0xd8:    u32(99),
            cv_grp + 0xdc:    u8(bdc),
            cv_m0 + 0x04:     u32(spk_st),
            cv_m0 + 0x08:     u32(spk_t),
            cv_m0 + 0x10 + 8: u64(cv_m1 + 0x10),
            cv_m1 + 0x04:     u32(m1_st),
            cv_m1 + 0x08:     u32(m1_t),
            cv_m1 + 0x10 + 8: u64(cv_grp),
            cv_g21:           u8(gv),
            cv_r23:           u64(0),
            cv_g30:           u8(gv),
            cv_r38:           u64(0),
            cv_rng:           u32(77),
            cv_act:           u64(cv_avt),
            cv_act + 0x2f8:   u64(cv_sub),
            cv_avt + 0x20:    u64(STUB_CV_A20),
            cv_sub:           u64(cv_svt),
            cv_sub + 0xac1c:  u32(0xdead),
            cv_svt:           u64(STUB_CV_S0),
            cv_fvt:           u64(STUB_CV_F0),
            0x040dc578:       u64(STUB_CV_F0),
            0x042d2630:       u64(cv_g21),
            0x042d2638:       u64(cv_r23),
            0x042d2b68:       u64(cv_rng),
            0x042d9030:       u64(cv_g30),
            0x042d9038:       u64(cv_r38),
        }
        h.run_both(
            0x01ca3820, x_in={0: cv_mgr}, mem_init=mem,
            check_ranges=[(cv_grp + 0xd0, 0x10), (cv_m0, 0x10), (cv_m1, 0x10), (cv_sub + 0xac1c, 4)],
            stubs={
                0x01cb2560: mk_log("2560", 2, ret=ok0),
                STUB_CV_F0: mk_log("f0", 2, ret=ok1),
                0x02967d30: mk_log("7d30", 2, ret=cv_m0 + 0x10),
                0x0103fa40: st_fa40_cv,
                0x0103fcc0: mk_log("fcc0", 1),
                0x0320e3e0: lambda ctx, sa: (ctx.log.append(("ga", ctx.get_lr(), ctx.get_x(0))), ctx.set_x(0, 1)),
                0x0320e3f0: lambda ctx, sa: (ctx.log.append(("gr", ctx.get_lr(), ctx.get_x(0))), ctx.wr(ctx.get_x(0), u8(1))),
                STUB_CV_A20: mk_log("a20", 2, ret=1),
                STUB_CV_S0:  mk_log("s0", 2, ret=1),
                0x01c0d210: mk_log("d210", 2),
                0x0320e5c0: mk_log("e5c0", 1),
                0x029aa0e0: mk_log("a0e0", 0, ret=rng_v),
            },
            label=f"01ca3820_{desc}",
        )

    # ---- 65. 0x01d29710: MainScene::calc #16 New Year countdown ----
    ny_obj = HEAP_BASE + 0x50000
    ny_g0  = HEAP_BASE + 0x2d000
    ny_g1  = HEAP_BASE + 0x2d010
    ny_g2  = HEAP_BASE + 0x2d020
    for desc, r_8740, mon, day, hr, mn, b50_1, b50_2, rng_v, pop_v in (
        ("skip_8740",      0,  1,  1,  0,  0, 0, 0, 0, 0),
        ("normal_day",     1,  6, 15, 12,  0, 0, 0, 0, 0),
        ("jan1_h0_st2",    1,  1,  1,  0, 10, 0, 2, 0, 0),
        ("jan1_h1_rng",    1,  1,  1,  1, 40, 2, 4, 0x30000000, 0),
        ("jan1_h3_clr",    1,  1,  1,  3,  0, 4, 0, 0, 0),
        ("jan1_h6_skip",   1,  1,  1,  6,  0, 0, 0, 0, 0),
        ("dec31_m10_clr",  1, 12, 31, 23, 10, 0, 0, 0, 0),
        ("dec31_m40_pop",  1, 12, 31, 23, 40, 0, 0, 0x40000000, 4),
        ("dec31_m40_lowp", 1, 12, 31, 23, 40, 0, 0, 0xf0000000, 2),
        ("dec31_m55_0",    1, 12, 31, 23, 55, 0, 0, 0, 0),
        ("dec31_m55_1",    1, 12, 31, 23, 55, 1, 1, 0, 0),
        ("dec31_m55_skip", 1, 12, 31, 23, 55, 2, 2, 0, 0),
    ):
        t_pk = 2020 | (mon << 16) | (day << 24) | (hr << 32) | (mn << 40)
        def st_b50(ctx, sa, _v1=b50_1, _v2=b50_2):
            lr = ctx.get_lr()
            ctx.log.append(("b50", lr))
            ctx.set_x(0, _v2 if lr in (0x01d29858, 0x01d297b8) else _v1)
        def st_b590(ctx, sa, _p=pop_v):
            lr = ctx.get_lr()
            ctx.log.append(("b590", lr, ctx.get_x(0)))
            ctx.set_x(0, 1 if (_p == 2 and lr == 0x01d2a1d0) else _p)
        mem = {
            ny_g0: u64(0x06410100),
            ny_g1: u64(0x06410200),
            ny_g2: u64(0x06410300),
            cv_rng: u32(55),
            0x042d0df0: u64(ny_g0),
            0x042d1cd0: u64(ny_g1),
            0x042d3e50: u64(ny_g2),
            0x042d2b68: u64(cv_rng),
        }
        for vi in (0, 2, 5, 9):
            mem[ny_obj + 0x9ed + vi * 0x9f8] = u8(1)
        h.run_both(
            0x01d29710, x_in={0: ny_obj}, mem_init=mem,
            stubs={
                0x01bc8740: mk_log("8740", 1, ret=r_8740),
                0x011fcac0: mk_log("cac0", 1, ret=t_pk),
                0x01f46b50: st_b50,
                0x01f46c70: mk_log("6c70", 2),
                0x01fe8370: mk_log("8370", 1, ret=0x33),
                0x0320e5c0: mk_log("e5c0", 1),
                0x029aa0e0: mk_log("a0e0", 0, ret=rng_v),
                0x01cc1ea0: mk_log("1ea0", 3, ret=0x06499000),
                0x01cc18c0: mk_log("18c0", 2, ret=1),
                0x0298b590: st_b590,
                0x0298b630: mk_log("b630", 2, ret=7),
                0x01cc4f00: mk_log("4f00", 2),
            },
            label=f"01d29710_{desc}",
        )

    # ---- 66..71. TaskMgr / Framework COLD thunks (0x02c703a0..0x02c703f0) ----
    for thunk_pc, tgt_pc in (
        (0x02c703a0, 0x02977c50),
        (0x02c703b0, 0x02977960),
        (0x02c703c0, 0x02977d00),
        (0x02c703d0, 0x02977f20),
        (0x02c703e0, 0x02977e30),
        (0x02c703f0, 0x02978330),
    ):
        h.run_both(
            thunk_pc, x_in={0: HEAP_BASE + 0x2e000, 1: 0x1234},
            stubs={tgt_pc: mk_log("tgt", 2)},
            label=f"thunk_{thunk_pc:08x}",
        )

    # ---- 72. 0x02977c50: Framework::procCalc_ ----
    fw = HEAP_BASE + 0x2e000
    fw_x40 = HEAP_BASE + 0x2e400
    fw_vt  = HEAP_BASE + 0x2e500
    fw_g   = HEAP_BASE + 0x2e600
    fw_r   = HEAP_BASE + 0x2e610
    STUB_FW0 = STUB_BASE + 0x1070
    for desc, p40, gv, rtti_ok in (
        ("null_p40",  0,      1, 0),
        ("uninit_ok", fw_x40, 0, 1),
        ("ready_no",  fw_x40, 1, 0),
    ):
        mem = {
            fw + 0x38: u64(0x06412300),
            fw + 0x40: u64(p40),
            fw_x40:    u64(fw_vt),
            fw_vt:     u64(STUB_FW0),
            fw_g:      u8(gv),
            fw_r:      u64(0),
            0x043192c0: u64(fw_g),
            0x043192c8: u64(fw_r),
        }
        h.run_both(
            0x02977c50, x_in={0: fw}, mem_init=mem,
            check_ranges=[(fw_r, 8)],
            stubs={
                0x0297ce70: mk_log("ce70", 1),
                0x0320e3e0: lambda ctx, sa: (ctx.log.append(("ga", ctx.get_lr())), ctx.set_x(0, 1)),
                0x0320e3f0: lambda ctx, sa: (ctx.log.append(("gr", ctx.get_lr())), ctx.wr(ctx.get_x(0), u8(1))),
                STUB_FW0:   mk_log("fw0", 2, ret=rtti_ok),
                0x0297abe0: mk_log("abe0", 1),
            },
            label=f"02977c50_{desc}",
        )

    # ---- 73. 0x02977d00: Framework::procDrawEnd_ ----
    fw_mgr = HEAP_BASE + 0x2e700
    fw_g_d8 = HEAP_BASE + 0x2e720
    fw_s_vt = HEAP_BASE + 0x2e740
    fw_m_vt = HEAP_BASE + 0x2e780
    got_ptrs = [HEAP_BASE + 0x2e800 + i * 8 for i in range(6)]
    STUB_D0 = STUB_BASE + 0x1080
    STUB_D10 = STUB_BASE + 0x1090
    STUB_D100 = STUB_BASE + 0x10a0
    STUB_G = [STUB_BASE + 0x10b0 + i * 0x10 for i in range(6)]
    for desc, b243, r_d10, p1b8, p1c0 in (
        ("skip_0",   0, 0, 100, 200),
        ("d10_1_hi", 1, 1, 500, 10),
        ("d10_0_lo", 1, 0, 10,  500),
    ):
        mem = {
            fw:         u64(fw_m_vt),
            fw + 0x188: u64(0x06411880),
            fw + 0x1b8: u64(p1b8),
            fw + 0x1c0: u64(p1c0),
            fw + 0x1c8: u64(0x06411c80),
            fw + 0x1f0: u64(0x06411f00),
            fw + 0x241: u8(0),
            fw + 0x243: u8(b243),
            fw + 0x248: u64(fw_s_vt),
            fw_s_vt + 0x00: u64(STUB_D0),
            fw_s_vt + 0x10: u64(STUB_D10),
            fw_m_vt + 0x100: u64(STUB_D100),
            fw_g_d8:    u64(fw_mgr),
            0x042e7ad8: u64(fw_g_d8),
            0x04317e78: u64(got_ptrs[0]),
            0x043189f0: u64(got_ptrs[1]),
            0x04317e80: u64(got_ptrs[2]),
            0x04318700: u64(got_ptrs[3]),
            0x04318718: u64(got_ptrs[4]),
            got_ptrs[0]: u64(STUB_G[0]),
            got_ptrs[1]: u64(STUB_G[1]),
            got_ptrs[2]: u64(STUB_G[2]),
            got_ptrs[3]: u64(STUB_G[3]),
            got_ptrs[4]: u64(STUB_G[4]),
        }
        h.run_both(
            0x02977d00, x_in={0: fw}, mem_init=mem,
            check_ranges=[(fw + 0x1b8, 0x10), (fw + 0x240, 4)],
            stubs={
                0x029a25a0: mk_log("lock", 1),
                0x029a25c0: mk_log("unlock", 1),
                STUB_D10:   mk_log("d10", 1, ret=r_d10),
                STUB_D0:    mk_log("d0", 3),
                STUB_D100:  mk_log("d100", 1),
                STUB_G[0]:  mk_log("g0", 3),
                STUB_G[1]:  mk_log("g1", 4),
                STUB_G[2]:  mk_log("g2", 1),
                STUB_G[3]:  mk_log("g3", 1, ret=250),
                STUB_G[4]:  mk_log("g4", 1, ret=250),
            },
            label=f"02977d00_{desc}",
        )

    # ---- 74. 0x02977e30: Framework::procPresent_ ----
    STUB_CB = STUB_BASE + 0x1110
    for desc, w50, cb_v, bbe in (
        ("skip_st",  1, STUB_CB, 0),
        ("cb0_be0",  2, 0,       0),
        ("cb1_be1",  2, STUB_CB, 1),
    ):
        h.run_both(
            0x02977e30, x_in={0: fw},
            mem_init={fw + 0x50: u32(w50), fw + 0xbe: u8(bbe), fw + 0x158: u64(0x06415800), fw + 0x170: u64(cb_v)},
            stubs={
                STUB_CB:    mk_log("cb", 1),
                0x0297f220: mk_log("f220", 1),
                0x0297f1c0: mk_log("f1c0", 1),
            },
            label=f"02977e30_{desc}",
        )

    # ---- 75. 0x02978330: Framework::procFrameTime_ ----
    for desc, b242, t_base, t_cur, old_max in (
        ("skip_3",     3, 100, 500, 10),
        ("update_max", 1, 100, 500, 200),
        ("keep_max",   2, 100, 250, 200),
        ("neg_dt",     0, 500, 100, -1000),
    ):
        h.run_both(
            0x02978330, x_in={0: fw},
            mem_init={
                fw + 0x242: u8(b242),
                fw + 0x198: u64(0x06419800),
                fw + 0x0f8: u64(t_base),
                fw + 0x130: struct.pack("<q", old_max),
            },
            check_ranges=[(fw + 0x130, 8)],
            stubs={0x029801a0: mk_log("01a0", 1, ret=t_cur)},
            label=f"02978330_{desc}",
        )

    # ---- 76. 0x02979420: TaskMgr::dispatchCalc ----
    tm_d = HEAP_BASE + 0x2f000
    n0   = HEAP_BASE + 0x2f100
    n1   = HEAP_BASE + 0x2f140
    o0   = HEAP_BASE + 0x2f200
    o1   = HEAP_BASE + 0x2f280
    ovt  = HEAP_BASE + 0x2f300
    STUB_TM0 = STUB_BASE + 0x1120
    for desc, b8, has_nodes in (("skip_0", 0, False), ("empty", 1, False), ("2nodes", 1, True)):
        mem = {
            tm_d + 0x08: u8(b8),
            tm_d + 0x10: u64(0x06410010),
            tm_d + 0x28: u64(n0 if has_nodes else (tm_d + 0x20)),
            tm_d + 0x38: u64(0x06438000),
            n0 + 0x08:   u64(n1),
            n0 + 0x10:   u64(o0),
            n1 + 0x08:   u64(tm_d + 0x20),
            n1 + 0x10:   u64(o1),
            o0 + 0x40:   u64(ovt),
            o1 + 0x40:   u64(ovt),
            ovt:         u64(STUB_TM0),
        }
        h.run_both(
            0x02979420, x_in={0: tm_d}, mem_init=mem,
            check_ranges=[(tm_d + 8, 16)],
            stubs={
                STUB_TM0:   mk_log("tm0", 2),
                0x0297cc70: mk_log("cc70", 1),
            },
            label=f"02979420_{desc}",
        )

    # ---- 77. 0x0297cc70: sead::TaskMgr::calc ----
    tm   = HEAP_BASE + 0x2f400
    tm40 = HEAP_BASE + 0x2f700
    tm44 = HEAP_BASE + 0x2f780
    tc_cnt = HEAP_BASE + 0x2f800
    tc_o0  = HEAP_BASE + 0x2f840
    tc_vt  = HEAP_BASE + 0x2f880
    STUB_TC58 = STUB_BASE + 0x1130
    for desc, p120, r_25b0, has_l, cnt_v, p1b0 in (
        ("minimal",   0,             0, False, 0, 0),
        ("full_c470", 0x06412000,    1, True,  3, 0),
        ("p1b0_d7a0", 0x06412000,    0, False, 1, 0x0641b000),
    ):
        mem = {
            tm + 0x40:  u64(tm40),
            tm40 + 0x40: u64(tm44),
            tm + 0x60:  u64(tm + 0x58), tm + 0x68: u32(0),
            tm + 0x90:  u64(tm + 0x88), tm + 0x98: u32(0),
            tm + 0xc0:  u64(tm + 0xb8), tm + 0xc8: u32(0),
            tm + 0xd8:  u64(tm + 0xd0), tm + 0xe0: u32(0),
            tm + 0xe8:  u64(tc_o0),
            tm + 0xf0:  u64(0),
            tm + 0xf8:  u64(tc_o0),
            tm + 0x120: u64(p120),
            tc_cnt:     u32(cnt_v),
            tc_o0:      u64(tc_vt),
            tc_vt + 0x58: u64(STUB_TC58),
            0x04319380: u64(tc_cnt),
        }
        if has_l:
            # Put 2 nodes in list 0 (one with +0x18!=0, one with +0x18==0) and 1 node in list 3
            ln0 = HEAP_BASE + 0x2f900
            ln1 = HEAP_BASE + 0x2f940
            ln3 = HEAP_BASE + 0x2f980
            mem[tm + 0x60] = u64(ln0); mem[tm + 0x68] = u32(5)
            mem[ln0 + 8] = u64(ln1); mem[ln0 + 0x18] = u64(1)
            mem[ln1 + 8] = u64(tm + 0x58); mem[ln1 + 0x18] = u64(0)
            mem[tm + 0xd8] = u64(ln3); mem[tm + 0xe0] = u32(2)
            mem[ln3 + 8] = u64(tm + 0xd0); mem[ln3 + 0x18] = u64(9)
        def st_lock_cc70(ctx, sa, _p1b0=p1b0):
            ctx.log.append(("lock", ctx.get_lr(), ctx.get_x(0)))
            if ctx.get_lr() == 0x0297ce20 and _p1b0:
                ctx.wr(tm + 0x1b0, u64(_p1b0))
        h.run_both(
            0x0297cc70, x_in={0: tm}, mem_init=mem,
            check_ranges=[(tm + 0x68, 4), (tm + 0xe0, 4), (tm + 0x120, 8), (tm + 0x1b0, 0x28)],
            stubs={
                0x029a25a0: st_lock_cc70,
                0x029a25b0: mk_log("trylk", 1, ret=r_25b0),
                0x029a25c0: mk_log("unlk", 1),
                0x0297c740: mk_log("c740", 2),
                0x02967c60: mk_log("erase", 1),
                STUB_TC58:  mk_log("tc58", 1),
                0x0297b900: mk_log("b900", 1),
                0x0297d7a0: mk_log("d7a0", 2),
                0x0297c470: mk_log("c470", 3),
            },
            label=f"0297cc70_{desc}",
        )


def test_0179f720(h: Harness):
    """78. 0x0179f720: WorldAoMap::calcViewMatrix (227i, NEON view*proj*bias)."""
    rng = random.Random(2878)
    self_va   = HEAP_BASE + 0x1000
    sub280    = HEAP_BASE + 0x1800
    param_obj = HEAP_BASE + 0x2000
    view_arg  = HEAP_BASE + 0x2800
    ubo_buf   = HEAP_BASE + 0x4000   # needs +0x6db0..+0x6eaf -> up to +0xB000
    id_mtx    = HEAP_BASE + 0xB800
    cam_vt    = HEAP_BASE + 0xB900
    up_vec    = HEAP_BASE + 0xBA00
    p_vtbl    = HEAP_BASE + 0xBB00
    p_vals    = HEAP_BASE + 0xBC00   # parameter value storage
    proj_mtx  = HEAP_BASE + 0xBD00   # 64-byte 4x4 projection matrix
    world_mgr = HEAP_BASE + 0xBE00
    world_70  = HEAP_BASE + 0xC000
    ao_res    = HEAP_BASE + 0xC400   # needs +0x290..+0x2e8

    got_17b0 = h.rd_clean64(0x042d17b0)
    got_5cc8 = h.rd_clean64(0x042d5cc8)
    got_4a50 = h.rd_clean64(0x042d4a50)
    got_0780 = h.rd_clean64(0x042d0780)
    # Note: 0x042d17b0 / 0x042d5cc8 / 0x042d4a50 are direct GOT pointers (1 deref)
    # while 0x042d0780 is a GOT pointer to pointer (2 derefs)!

    STUB_PF0 = STUB_BASE + 0x600
    STUB_CAM = STUB_BASE + 0x620

    # Early-out when w1 != 0
    for w1_nz in (1, 2, 0xffffffff):
        h.run_both(
            0x0179f720,
            x_in={0: self_va, 1: w1_nz, 2: 0, 3: view_arg},
            stubs={},
            label=f"0179f720_skip_w1_{w1_nz}",
        )

    param_offsets = {
        0x250: 0x00,
        0x1f0: 0x10,
        0x220: 0x18,
        0x2f0: 0x20,
        0x380: 0x28,
        0x3b0: 0x30,
    }

    cases = [
        ("ao_res_norm",   True,  (0.0, 1.0, 0.0),    (10.0, 20.0, -5.0)),
        ("ao_null_diag",  False, (0.3, -0.7, 0.5),   (-15.5, 42.25, 8.75)),
        ("zero_up_vec",   True,  (0.0, 0.0, 0.0),    (0.0, -0.0, 1.5)),
        ("neg_zero_edge", True,  (-0.0, -2.0, -0.0), (-0.0, 100.0, -0.0)),
        ("rand_stress_0", True,  (1.25, -3.5, 0.75), (33.3, -12.1, 77.7)),
        ("rand_stress_1", False, (-0.125, 0.25, -4.0), (-99.0, 0.5, 12.345)),
    ]

    for cname, has_ao, up_xyz, ctr_xyz in cases:
        # Build identity/random camera matrix returned by STUB_CAM
        cam_m = [rng.uniform(-4.0, 4.0) if "rand" in cname else (
            -0.0 if (cname == "neg_zero_edge" and i % 3 == 0) else (1.0 if i in (0, 5, 10) else (i - 5) * 0.25)
        ) for i in range(12)]
        pr_m = [rng.uniform(-2.0, 2.0) if "rand" in cname else (
            -0.0 if (cname == "neg_zero_edge" and i % 4 == 1) else ((i + 1) * 0.125 * (-1 if i % 2 else 1))
        ) for i in range(16)]

        def st_pf0(ctx, sa):
            arg0 = ctx.get_x(0)
            ctx.log.append(("pf0", arg0, ctx.get_lr()))
            off = arg0 - param_obj
            ctx.set_x(0, p_vals + param_offsets[off])

        def st_cam(ctx, sa, _cm=cam_m):
            cam_va = ctx.get_x(0)
            out_va = ctx.get_x(1)
            ctx.log.append(("cam", ctx.rd(cam_va + 0x38, 0x24), ctx.get_lr()))
            ctx.wr(out_va, b"".join(f32p(v) for v in _cm))

        def st_ortho(ctx, sa):
            ctx.log.append((
                "ortho", ctx.get_x(0),
                ctx.get_s(0), ctx.get_s(1), ctx.get_s(2),
                ctx.get_s(3), ctx.get_s(4), ctx.get_s(5),
                ctx.get_lr(),
            ))

        def st_update_proj(ctx, sa):
            ctx.log.append(("uproj", ctx.get_x(0), ctx.get_lr()))
            ctx.set_x(0, proj_mtx)

        def st_5ae0(ctx, sa, _ao=has_ao):
            ctx.log.append(("5ae0", ctx.get_x(0), ctx.get_x(1), ctx.get_lr()))
            ctx.set_x(0, ao_res if _ao else 0)

        def st_e860(ctx, sa):
            ctx.log.append((
                "e860", ctx.get_x(0), ctx.get_x(1),
                ctx.get_x(2), ctx.get_x(3), ctx.get_x(4), ctx.get_lr(),
            ))

        mem = {
            0x042d17b0: u64(id_mtx),
            0x042d5cc8: u64(cam_vt),
            0x042d4a50: u64(up_vec),
            got_0780:   u64(world_mgr),
            id_mtx:     b"".join(f32p(float(i)) for i in range(12)),
            cam_vt + 0x30: u64(STUB_CAM),
            up_vec:     f32p(up_xyz[0]) + f32p(up_xyz[1]) + f32p(up_xyz[2]),
            self_va + 0x280: u64(sub280),
            self_va + 0x734: f32p(ctr_xyz[0]) + f32p(ctr_xyz[1]) + f32p(ctr_xyz[2]),
            sub280 + 8: u64(param_obj),
            view_arg + 0x18: u64(ubo_buf),
            p_vtbl + 0xf0: u64(STUB_PF0),
            p_vals + 0x00: f32p(64.0) + f32p(48.0),
            p_vals + 0x10: f32p(0.5),
            p_vals + 0x18: f32p(250.0),
            p_vals + 0x20: u32(0x3f400000),
            p_vals + 0x28: u32(0x11223344),
            p_vals + 0x30: u32(0x55667788),
            proj_mtx:      b"".join(f32p(v) for v in pr_m),
            world_mgr + 0x70: u64(world_70),
            world_70 + 0x1f8: u32(0xAABBCCDD),
            ao_res + 0x2e0: u64(0xDEADBEEF12345678),
        }
        for poff in param_offsets:
            mem[param_obj + poff] = u64(p_vtbl)

        stubs = {
            STUB_PF0:   st_pf0,
            STUB_CAM:   st_cam,
            0x029a75a0: st_ortho,
            0x029a6c70: st_update_proj,
            0x01795ae0: st_5ae0,
            0x02ade860: st_e860,
            0x029a6c50: lambda ctx, sa: ctx.log.append(("dtor_proj", ctx.get_x(0), ctx.get_lr())),
            0x029a4dd0: lambda ctx, sa: ctx.log.append(("dtor_cam", ctx.get_x(0), ctx.get_lr())),
        }

        h.run_both(
            0x0179f720,
            x_in={0: self_va, 1: 0, 2: 0, 3: view_arg},
            mem_init=mem,
            check_ranges=[
                (self_va + 0x420, 0x40),
                (ubo_buf + 0x6db0, 0x30),
                (ubo_buf + 0x6e70, 0x40),
                (ao_res + 0x290, 0x58),
            ],
            stubs=stubs,
            label=f"0179f720_{cname}",
        )


NATIVE_T28_HARNESS_C = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "guest_mem.h"
#include "acnh_perf_hooks.h"
#include "game_hot_hle_t28_world_hot.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;
AcnhPhaseTimers g_acnh_phase_timers;

uint64_t wiiu_time_ns(void) { return 1000ull; }
void hle_override(uint64_t pc, void (*fn)(Cpu *), const char *name) { (void)pc; (void)fn; (void)name; }
void wiiu_log(const char *fmt, ...) { (void)fmt; }
void rt_dispatch(Cpu *c);
void guest_call(Cpu *c, uint64_t addr) { c->pc = addr; rt_dispatch(c); }

// Forward decls for non-standalone entrypoints in t28_world_hot.c
extern void hle_game_01fe5dc0(Cpu *c);
extern void hle_game_02aef950(Cpu *c);
extern void hle_game_02aefd90(Cpu *c);
extern void hle_game_02af11d0(Cpu *c);
extern void hle_game_02af1350(Cpu *c);
extern void hle_game_02aef960(Cpu *c);

// ---- Event recording for Window A + P1.3a verification ----
#define MAX_EV 256
typedef struct Ev {
    uint32_t core;   // 1 = Core 1, 2 = Core 2
    uint32_t tag;    // step/pc id
    uint64_t a0;
    uint64_t a1;
    uint64_t a2;
} Ev;

static Ev       s_evs[MAX_EV];
static uint32_t s_ev_n = 0u;
static uint32_t s_cur_core = 1u;

static void rec_ev(uint32_t tag, uint64_t a0, uint64_t a1, uint64_t a2) {
    if (s_ev_n < MAX_EV) {
        s_evs[s_ev_n].core = s_cur_core;
        s_evs[s_ev_n].tag  = tag;
        s_evs[s_ev_n].a0   = a0;
        s_evs[s_ev_n].a1   = a1;
        s_evs[s_ev_n].a2   = a2;
        s_ev_n++;
    }
}

// Mock Core-2 MainScene submit/join latch
typedef void (*C2Fn)(Cpu *c, uint64_t a0, uint64_t a1);
static C2Fn     s_c2_fn = NULL;
static uint64_t s_c2_a0 = 0ull;
static uint64_t s_c2_a1 = 0ull;
static bool     s_c2_allow = true;
static uint32_t s_c2_submits = 0u;
static uint32_t s_c2_joins   = 0u;
static bool     s_c0_allow = true;
static uint32_t s_c0_submits = 0u;
static uint32_t s_c0_joins   = 0u;
static uint8_t  s_arena[0x06600000];

bool t12_c2_mainscene_submit(C2Fn fn, uint64_t a0, uint64_t a1) {
    if (!s_c2_allow) return false;
    s_c2_submits++;
    s_c2_fn = fn;
    s_c2_a0 = a0;
    s_c2_a1 = a1;
    // Execute immediately under core=2 marker so we see exact C2 work before C1 runs!
    Cpu c2;
    memset(&c2, 0, sizeof(c2));
    c2.mem = s_arena;
    c2.sp  = 0x06310000ull;
    uint32_t prev = s_cur_core;
    s_cur_core = 2u;
    fn(&c2, a0, a1);
    s_cur_core = prev;
    return true;
}

void t12_c2_mainscene_join(void) {
    s_c2_joins++;
    rec_ev(0xFFFFu, 0ull, 0ull, 0ull);
}

bool t12_c0_mainscene_submit_bg(C2Fn fn, uint64_t a0, uint64_t a1) {
    if (!s_c0_allow) return false;
    s_c0_submits++;
    Cpu c0;
    memset(&c0, 0, sizeof(c0));
    c0.mem = s_arena;
    c0.sp  = 0x06318000ull;
    uint32_t prev = s_cur_core;
    s_cur_core = 0u;
    fn(&c0, a0, a1);
    s_cur_core = prev;
    return true;
}

void t12_c0_mainscene_join(void) {
    s_c0_joins++;
    rec_ev(0xFFFEu, 0ull, 0ull, 0ull);
}

// Strong overrides for cross-TU weak symbols hit by MainScene::calc steps
void hle_game_01ca3500(Cpu *c) { rec_ev(0x16Du, c->x[0], 0ull, 0ull); }
void hle_game_01794dc0(Cpu *c) { rec_ev(0x20u,  c->x[0], 0ull, 0ull); }
void hle_game_01b262a0(Cpu *c) { rec_ev(0x16Eu, c->x[0], 0ull, 0ull); }
void hle_game_02089140(Cpu *c) { rec_ev(0x17u,  c->x[0], 0ull, 0ull); }
void hle_game_02082c90(Cpu *c) { rec_ev(0x17Bu, c->x[0], 0ull, 0ull); }
void hle_game_0154f1b0(Cpu *c) { rec_ev(0x21u,  c->x[0], 0ull, 0ull); }
void hle_game_0152fef0(Cpu *c) { rec_ev(0x22u,  c->x[0], 0ull, 0ull); }
void hle_game_015726b0(Cpu *c) { rec_ev(0x15u,  c->x[0], 0ull, 0ull); }
void hle_game_02f06900(Cpu *c) { (void)c; }
void hle_game_01794d70(Cpu *c) { (void)c; }
void hle_game_0104a1d0(Cpu *c) { (void)c; }
void hle_game_015652a0(Cpu *c) { (void)c; }
void hle_game_015685d0(Cpu *c) { (void)c; }

void hle_game_014de3a0(Cpu *c) { (void)c; }
void hle_game_01fe8ab0(Cpu *c) { c->x[0] = 1ull; }
void hle_game_01da3fc0(Cpu *c) {
    // Copy 1 byte at [x1] -> [x0], and force end-sentinel match for fast 0-iter exit in 0x01e8b500
    le_st8(c->mem + (uint32_t)c->x[0], 0xFFu);
}

// P1.3a job queue capture via rt_dispatch
#define MAX_JQ_REC 128
static uint32_t s_jq_clears = 0u;
static uint32_t s_jq_pushes = 0u;
static uint32_t s_jq_last_mask = 0u;
static uint32_t s_jq_enq_n = 0u;
static uint32_t s_jq_enq_jobs[MAX_JQ_REC];
static uint32_t s_jq_sync_runs = 0u;

void rt_dispatch(Cpu *c) {
    uint64_t pc = c->pc;
    if (pc == 0x01876e70ull) {
        rec_ev(0x19u, c->x[0], 0ull, 0ull);
    } else if (pc == 0x029b6380ull) {
        s_jq_clears++;
    } else if (pc == 0x029b6340ull) {
        if (s_jq_enq_n < MAX_JQ_REC) {
            s_jq_enq_jobs[s_jq_enq_n++] = (uint32_t)c->x[1];
        }
    } else if (pc == 0x029b6b90ull) {
        s_jq_pushes++;
        s_jq_last_mask = (uint32_t)c->x[3];
    } else if (pc == 0x02af3540ull || pc == 0x00817777ull) {
        s_jq_sync_runs++;
    } else if (pc == 0x02f027b0ull) {
        // Entry to #16d (0x01ca3460 -> 0x01fe8230 -> 0x02f027b0): record & fast-return 0!
        rec_ev(0x16Du, c->x[0], 0ull, 0ull);
        c->x[0] = 0ull;
    } else if (pc == 0x01956140ull) {
        c->x[0] = 1ull;
    } else if (pc == 0x01e66810ull) {
        // Safety fallback: force end-sentinel so 0x01e8b500 never loops
        le_st8(c->mem + (uint32_t)c->x[0], 0xFFu);
        le_st32(c->mem + (uint32_t)c->x[0] + 4u, 1u);
        le_st8(c->mem + (uint32_t)c->x[0] + 8u, 0u);
    } else {
        c->x[0] = 0ull;
    }
}

static void init_mainscene_got(uint32_t w22_val, uint64_t arg19_val) {
    memset(s_arena + 0x042d0000u, 0, 0x00050000u);
    memset(s_arena + 0x06400000u, 0, 0x00080000u);
    uint32_t gbase = 0x06400000u;
    // Map every GOT slot read by hle_game_01fe5dc0 to valid pointers in s_arena
    static const uint32_t got_slots[] = {
        0x042d0de0u, 0x042f5de8u, 0x042d0780u, 0x042d3df0u, 0x042d3e00u,
        0x042d1ba8u, 0x042d4c98u, 0x042d0de8u, 0x042d1a40u, 0x042d6f98u,
        0x042e43f0u, 0x042d3d98u, 0x042d3e18u, 0x042d0f28u, 0x042d5028u,
        0x042d2a60u, 0x042d71a0u, 0x042d4110u, 0x042d3d30u,
    };
    for (uint32_t i = 0u; i < (uint32_t)(sizeof(got_slots)/sizeof(got_slots[0])); i++) {
        uint32_t slot_va = gbase + 0x1000u + i * 0x100u;
        uint32_t obj_va  = gbase + 0x4000u + i * 0x1000u;
        le_st64(s_arena + got_slots[i], (uint64_t)slot_va);
        le_st64(s_arena + slot_va, (uint64_t)obj_va);
    }
    // 0x042ffd28 == 0 -> s5_idle == 0 -> Window C skipped so only Window A runs!
    le_st64(s_arena + 0x042ffd28u, 0ull);
    // ActorMgr (0x042d0de0): w22 = [act + 0x5d0] - 3
    uint32_t act_va = le_ld32(s_arena + le_ld32(s_arena + 0x042d0de0u));
    le_st32(s_arena + act_va + 0x5d0u, w22_val + 3u);
    // Step 11 (0x042d0de8): valid vtable+0x40
    uint32_t obj11 = le_ld32(s_arena + le_ld32(s_arena + 0x042d0de8u));
    uint32_t vt11  = gbase + 0x1E000u;
    le_st64(s_arena + obj11, (uint64_t)vt11);
    le_st64(s_arena + vt11 + 0x40u, 0x00816000ull);
    // Skip optional null-checked singletons
    le_st64(s_arena + le_ld32(s_arena + 0x042d3d30u), 0ull);
    le_st64(s_arena + le_ld32(s_arena + 0x042d4110u), 0ull);
    // Step 16b (0x042d3d98): mark [self+0xdf40] bit 0 = 1 so EventFlowMgr::calc early-outs
    uint32_t evf_va = gbase + 0x24000u;
    le_st64(s_arena + le_ld32(s_arena + 0x042d3d98u), (uint64_t)evf_va);
    le_st8(s_arena + evf_va + 0xdf40u, 1u);
    // Step 19 (0x042d71a0)
    le_st64(s_arena + le_ld32(s_arena + 0x042d71a0u), arg19_val);
    // Step 15 (0x042e43f0): count +0x10 = 0 so Window B does not trigger
    uint32_t arg15 = le_ld32(s_arena + le_ld32(s_arena + 0x042e43f0u));
    le_st32(s_arena + arg15 + 0x10u, 0u);
    // self (x19): vtable+0x98 = 0x01fe6300 (skip Step 14 & Window B)
    uint32_t self_va = gbase + 0x20000u;
    uint32_t self_vt = gbase + 0x20400u;
    le_st64(s_arena + self_va, (uint64_t)self_vt);
    le_st64(s_arena + self_vt + 0x98u, 0x01fe6300ull);
}

static int find_ev(uint32_t core, uint32_t tag) {
    for (uint32_t i = 0u; i < s_ev_n; i++) {
        if (s_evs[i].core == core && s_evs[i].tag == tag) return (int)i;
    }
    return -1;
}

int test_wavej_window_a_inversion(void) {
    g_guest_base = s_arena;
    uint32_t self_va = 0x06420000u;
    uint64_t arg19_va = 0x06419000ull;

    // Case 1: w22=2, arg19!=0, Core-2 + Core-0 submit succeed (Wave Q6 3-way split!) ->
    //   Step #16d runs strictly on Core 1 BEFORE Window A (SaveMgr + isMainThread safe!)
    //   Core 2 runs ONLY LIGHT #19 + #20!
    //   Core 0 runs #17 (0x021014c0 -> 0x02089140 + 0x02082c90)!
    //   Core 1 runs #16d -> #16e, joins Core 0 strictly BEFORE #21 -> #22, then joins Core 2!
    init_mainscene_got(2u, arg19_va);
    s_ev_n = 0u; s_c2_allow = true; s_c2_submits = 0u; s_c2_joins = 0u;
    s_c0_allow = true; s_c0_submits = 0u; s_c0_joins = 0u;
    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = s_arena; c.sp = 0x06308000ull; c.x[0] = (uint64_t)self_va;
    hle_game_01fe5dc0(&c);

    if (s_c2_submits != 1u || s_c2_joins != 1u) return -1;
    if (s_c0_submits != 1u || s_c0_joins != 1u) return -101;
    // Light SaveMgr-free steps on Core 2:
    int i19  = find_ev(2u, 0x19u);
    int i20  = find_ev(2u, 0x20u);
    if (i19 < 0 || i20 < 0 || !(i19 < i20)) return -2;
    // Step #17 on Core 0:
    int i17_c0 = find_ev(0u, 0x17u);
    int i17b_c0 = find_ev(0u, 0x17Bu);
    if (i17_c0 < 0 || i17b_c0 < 0 || !(i17_c0 < i17b_c0)) return -102;
    // Must NOT run #16d on Core 2/0, must NOT run #19/#20 on Core 1, must NOT run #17 on Core 1/2:
    if (find_ev(2u, 0x16Du) >= 0 || find_ev(0u, 0x16Du) >= 0 ||
        find_ev(1u, 0x19u) >= 0 || find_ev(1u, 0x20u) >= 0 ||
        find_ev(1u, 0x17u) >= 0 || find_ev(2u, 0x17u) >= 0) return -3;
    // #16d + #16e + Core-0 join strictly BEFORE #21 -> #22 -> Core-2 join on Core 1:
    int i16d = find_ev(1u, 0x16Du);
    int i16e = find_ev(1u, 0x16Eu);
    int ijn0 = find_ev(1u, 0xFFFEu);
    int i21  = find_ev(1u, 0x21u);
    int i22  = find_ev(1u, 0x22u);
    int ijn  = find_ev(1u, 0xFFFFu);
    if (i16d < 0 || i16e < 0 || ijn0 < 0 || i21 < 0 || i22 < 0 || ijn < 0) return -4;
    if (!(i16d < i16e && i16e < ijn0 && ijn0 < i21 && i21 < i22 && i22 < ijn)) return -5;
    // Must NOT run #16e or #21/#22 on Core 2 or Core 0:
    if (find_ev(2u, 0x16Eu) >= 0 || find_ev(0u, 0x16Eu) >= 0 ||
        find_ev(2u, 0x21u) >= 0 || find_ev(2u, 0x22u) >= 0 ||
        find_ev(0u, 0x21u) >= 0 || find_ev(0u, 0x22u) >= 0) return -6;

    // Case 2: w22=1 (skip #16d and #16e), arg19=0 (skip #19) -> Core 2 runs ONLY #20, Core 1 runs #17+#21+#22!
    init_mainscene_got(1u, 0ull);
    s_ev_n = 0u; s_c2_allow = true; s_c2_submits = 0u; s_c2_joins = 0u;
    s_c0_allow = true; s_c0_submits = 0u; s_c0_joins = 0u;
    memset(&c, 0, sizeof(c));
    c.mem = s_arena; c.sp = 0x06308000ull; c.x[0] = (uint64_t)self_va;
    hle_game_01fe5dc0(&c);
    if (s_c2_submits != 1u || s_c2_joins != 1u) return -10;
    if (s_c0_submits != 0u || s_c0_joins != 0u) return -110;
    if (find_ev(2u, 0x16Du) >= 0 || find_ev(2u, 0x19u) >= 0) return -11;
    if (find_ev(2u, 0x20u) < 0) return -12;
    if (find_ev(1u, 0x16Eu) >= 0) return -13;
    if (find_ev(1u, 0x17u) < 0 || find_ev(1u, 0x21u) < 0 || find_ev(1u, 0x22u) < 0) return -14;

    // Case 3: both submits fail -> inline fallback runs ALL steps on Core 1 in exact stock order!
    init_mainscene_got(2u, arg19_va);
    s_ev_n = 0u; s_c2_allow = false; s_c2_submits = 0u; s_c2_joins = 0u;
    s_c0_allow = false; s_c0_submits = 0u; s_c0_joins = 0u;
    memset(&c, 0, sizeof(c));
    c.mem = s_arena; c.sp = 0x06308000ull; c.x[0] = (uint64_t)self_va;
    hle_game_01fe5dc0(&c);
    if (s_c2_submits != 0u || s_c2_joins != 0u || s_c0_submits != 0u || s_c0_joins != 0u) return -20;
    i16d = find_ev(1u, 0x16Du);
    i16e = find_ev(1u, 0x16Eu);
    int i17 = find_ev(1u, 0x17u);
    i19  = find_ev(1u, 0x19u);
    i20  = find_ev(1u, 0x20u);
    i21  = find_ev(1u, 0x21u);
    i22  = find_ev(1u, 0x22u);
    if (!(i16d >= 0 && i16d < i16e && i16e < i17 && i17 < i19 && i19 < i20 && i20 < i21 && i21 < i22)) {
        return -21;
    }

    // Case 4: Core 2 succeeds, Core 0 busy/rejects -> #17 falls back inline on Core 1!
    init_mainscene_got(2u, arg19_va);
    s_ev_n = 0u; s_c2_allow = true; s_c2_submits = 0u; s_c2_joins = 0u;
    s_c0_allow = false; s_c0_submits = 0u; s_c0_joins = 0u;
    memset(&c, 0, sizeof(c));
    c.mem = s_arena; c.sp = 0x06308000ull; c.x[0] = (uint64_t)self_va;
    hle_game_01fe5dc0(&c);
    if (s_c2_submits != 1u || s_c2_joins != 1u || s_c0_submits != 0u || s_c0_joins != 0u) return -30;
    i16d = find_ev(1u, 0x16Du);
    i16e = find_ev(1u, 0x16Eu);
    i17  = find_ev(1u, 0x17u);
    i21  = find_ev(1u, 0x21u);
    i22  = find_ev(1u, 0x22u);
    if (!(i16d >= 0 && i16d < i16e && i16e < i17 && i17 < i21 && i21 < i22)) return -31;
    return 0;
}

static void setup_model_scene(uint32_t obj, uint32_t sub_arr, uint32_t job_pool,
                              uint32_t job_vtbl, uint64_t job_fn) {
    memset(s_arena + obj, 0, 0x6000u);
    memset(s_arena + sub_arr, 0, 0x2000u);
    memset(s_arena + job_pool, 0, 0x2000u);
    memset(s_arena + job_vtbl, 0, 0x40u);
    uint32_t mask_slot = 0x06470000u;
    le_st64(s_arena + 0x04319908u, (uint64_t)mask_slot);
    le_st32(s_arena + mask_slot, 0x7u);

    le_st32(s_arena + obj + 0x108u, 3u); // 3 views: view 0 & 2 active, view 1 inactive
    le_st64(s_arena + obj + 0x110u, (uint64_t)sub_arr);
    le_st8(s_arena + sub_arr + 0u * 0x430u + 0x3c8u, 1u);
    le_st8(s_arena + sub_arr + 1u * 0x430u + 0x3c8u, 0u);
    le_st8(s_arena + sub_arr + 2u * 0x430u + 0x3c8u, 1u);

    le_st32(s_arena + obj + 0x56f8u, 64u);
    le_st64(s_arena + obj + 0x5700u, (uint64_t)job_pool);
    le_st64(s_arena + job_vtbl + 0x10u, job_fn);
    for (uint32_t i = 0u; i < 64u; i++) {
        le_st64(s_arena + job_pool + i * 0x30u, (uint64_t)job_vtbl);
    }
}

int test_wavej_p13a_dead_jobs_lpt_coalesce(void) {
    g_guest_base = s_arena;
    uint32_t obj      = 0x06440000u;
    uint32_t sub_arr  = 0x06450000u;
    uint32_t job_pool = 0x06454000u;
    uint32_t job_vtbl = 0x06458000u;
    uint32_t wmgr     = 0x06460000u;

    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = s_arena; c.sp = 0x06308000ull;

    // 1) Stage 6 (hle_game_02aef950, kind=2): 7 jobs in exact LPT order {0,4,3,5,1,2,6}, mask=0x7
    setup_model_scene(obj, sub_arr, job_pool, job_vtbl, 0x02af3540ull);
    s_jq_clears = s_jq_pushes = s_jq_enq_n = s_jq_last_mask = 0u;
    c.x[0] = (uint64_t)obj; c.x[1] = (uint64_t)wmgr;
    hle_game_02aef950(&c);
    if (s_jq_clears != 1u || s_jq_pushes != 1u || s_jq_last_mask != 0x7u || s_jq_enq_n != 7u) return -1;
    static const uint32_t exp_k2[7] = { 0u, 4u, 3u, 5u, 1u, 2u, 6u };
    for (uint32_t i = 0u; i < 7u; i++) {
        uint32_t j = s_jq_enq_jobs[i];
        if (le_ld32(s_arena + j + 0x20u) != 2u || le_ld32(s_arena + j + 0x24u) != exp_k2[i]) return -10 - (int)i;
    }

    // 2) Stage 7 (hle_game_02aefd90, kind=0): 11*2 = 22 jobs (skips dead sub=10!) in LPT order, mask=0x7
    setup_model_scene(obj, sub_arr, job_pool, job_vtbl, 0x02af3540ull);
    s_jq_clears = s_jq_pushes = s_jq_enq_n = s_jq_last_mask = 0u;
    c.x[0] = (uint64_t)obj; c.x[1] = (uint64_t)wmgr;
    hle_game_02aefd90(&c);
    if (s_jq_clears != 1u || s_jq_pushes != 1u || s_jq_last_mask != 0x7u || s_jq_enq_n != 22u) return -20;
    static const uint32_t exp_k0[11] = { 1u, 2u, 4u, 9u, 8u, 0u, 3u, 11u, 6u, 7u, 5u };
    for (uint32_t i = 0u; i < 11u; i++) {
        uint32_t j0 = s_jq_enq_jobs[i * 2u + 0u];
        uint32_t j1 = s_jq_enq_jobs[i * 2u + 1u];
        if (le_ld32(s_arena + j0 + 0x20u) != 0u || le_ld32(s_arena + j0 + 0x24u) != exp_k0[i] ||
            le_ld32(s_arena + j0 + 0x28u) != 0u) return -30 - (int)i;
        if (le_ld32(s_arena + j1 + 0x20u) != 0u || le_ld32(s_arena + j1 + 0x24u) != exp_k0[i] ||
            le_ld32(s_arena + j1 + 0x28u) != 2u) return -50 - (int)i;
    }

    // 3) Stage 11 (hle_game_02af11d0): COALESCED into 1 clear + 1 pushJobQueue!
    //    2 jobs for kind=3 (sub=0,1; skips dead sub=2!) + 4*2 = 8 jobs for kind=1 = 10 total!
    setup_model_scene(obj, sub_arr, job_pool, job_vtbl, 0x02af3540ull);
    s_jq_clears = s_jq_pushes = s_jq_enq_n = s_jq_last_mask = 0u;
    c.x[0] = (uint64_t)obj; c.x[1] = (uint64_t)wmgr;
    hle_game_02af11d0(&c);
    if (s_jq_clears != 1u || s_jq_pushes != 1u || s_jq_last_mask != 0x7u || s_jq_enq_n != 10u) return -70;
    for (uint32_t i = 0u; i < 2u; i++) {
        uint32_t j = s_jq_enq_jobs[i];
        if (le_ld32(s_arena + j + 0x20u) != 3u || le_ld32(s_arena + j + 0x24u) != i) return -75 - (int)i;
    }
    for (uint32_t s = 0u; s < 4u; s++) {
        uint32_t j0 = s_jq_enq_jobs[2u + s * 2u + 0u];
        uint32_t j1 = s_jq_enq_jobs[2u + s * 2u + 1u];
        if (le_ld32(s_arena + j0 + 0x20u) != 1u || le_ld32(s_arena + j0 + 0x24u) != s ||
            le_ld32(s_arena + j0 + 0x28u) != 0u) return -80 - (int)s;
        if (le_ld32(s_arena + j1 + 0x20u) != 1u || le_ld32(s_arena + j1 + 0x24u) != s ||
            le_ld32(s_arena + j1 + 0x28u) != 2u) return -90 - (int)s;
    }

    // 4) Stage 12 (hle_game_02af1350, kind=4): ONLY 4 jobs (sub=0..3; skips 3 dead jobs sub=4,5,6!), mask=0x7
    setup_model_scene(obj, sub_arr, job_pool, job_vtbl, 0x02af3540ull);
    s_jq_clears = s_jq_pushes = s_jq_enq_n = s_jq_last_mask = 0u;
    c.x[0] = (uint64_t)obj; c.x[1] = (uint64_t)wmgr;
    hle_game_02af1350(&c);
    if (s_jq_clears != 1u || s_jq_pushes != 1u || s_jq_last_mask != 0x7u || s_jq_enq_n != 4u) return -100;
    for (uint32_t i = 0u; i < 4u; i++) {
        uint32_t j = s_jq_enq_jobs[i];
        if (le_ld32(s_arena + j + 0x20u) != 4u || le_ld32(s_arena + j + 0x24u) != i) return -105 - (int)i;
    }

    // 5) Non-0x02af3540 job vtable -> zero skipping (all 7 kind=4 jobs pushed!)
    setup_model_scene(obj, sub_arr, job_pool, job_vtbl, 0x00817777ull);
    s_jq_clears = s_jq_pushes = s_jq_enq_n = 0u;
    c.x[0] = (uint64_t)obj; c.x[1] = (uint64_t)wmgr;
    hle_game_02af1350(&c);
    if (s_jq_enq_n != 7u) return -120;

    // 6) wmgr == 0 synchronous fallback -> zero stale-slot gap in 0x02af11d0 (contiguous slots 0..10)!
    setup_model_scene(obj, sub_arr, job_pool, job_vtbl, 0x02af3540ull);
    s_jq_clears = s_jq_pushes = s_jq_enq_n = s_jq_sync_runs = 0u;
    c.x[0] = (uint64_t)obj; c.x[1] = 0ull;
    hle_game_02af11d0(&c);
    if (s_jq_pushes != 0u || s_jq_enq_n != 11u || s_jq_sync_runs != 14u) return -130;
    return 0;
}
"""


def test_wavej_native_window_a_and_p13a(tmpdir: Path) -> int:
    harness_c = tmpdir / "t28_native_harness.c"
    harness_c.write_text(NATIVE_T28_HARNESS_C)
    wrap_c = tmpdir / "t28_wrap.c"
    wrap_c.write_text(
        '#include "rt.h"\n'
        '#ifdef __APPLE__\n'
        '#undef ACNH_HOT\n'
        '#define ACNH_HOT\n'
        '#endif\n'
        f'#include "{ROOT / "runtime" / "hle" / "game_hot_hle_t28_world_hot.c"}"\n'
    )
    lib_path = tmpdir / "libgame_hot_hle_t28_native.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(wrap_c),
        str(harness_c),
        "-lm",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("T28 NATIVE COMPILE FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    nlib = ctypes.CDLL(str(lib_path))
    nlib.test_wavej_window_a_inversion.restype = ctypes.c_int
    nlib.test_wavej_p13a_dead_jobs_lpt_coalesce.restype = ctypes.c_int

    rc1 = nlib.test_wavej_window_a_inversion()
    assert rc1 == 0, f"Wave J Window A inversion test failed rc={rc1}"
    rc2 = nlib.test_wavej_p13a_dead_jobs_lpt_coalesce()
    assert rc2 == 0, f"Wave J P1.3a dead-job/LPT/coalesce test failed rc={rc2}"
    return 9


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert main_nso.exists(), f"main NSO not found at {main_nso}"

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        n = lib.test_t28_count()
        pcs = [lib.test_t28_pc(i) for i in range(n)]
        expected = [
            0x01fe5dc0, 0x02ae7b00, 0x010317d0, 0x01044c70,
            0x01f41b80, 0x01047660, 0x0149a930, 0x011889b0,
            0x01175600, 0x01172c60, 0x01760550, 0x01748120,
            0x02a2ac80, 0x02a2b0c0,
            0x02ad0c80, 0x02ad0cd0, 0x02ad0d50, 0x02ad0db0,
            0x02ad0e10, 0x02ad0e70, 0x02ad0ed0,
            0x02aef8a0, 0x02aef8d0, 0x02aef8e0, 0x02aef950,
            0x02aef960, 0x02aefd90, 0x02af11d0, 0x02af1350,
            0x010b2540, 0x010cf220, 0x017f6710, 0x0148c520,
            0x01851d00, 0x015652f0, 0x01ff1bf0, 0x02665d20,
            0x01f1dae0, 0x01f1db10, 0x021014c0, 0x0156feb0,
            0x01b12d30,
            0x01e66b40, 0x01e66b60, 0x01e66950, 0x01e8b500,
            0x0163e9a0, 0x016415f0, 0x014616d0, 0x01fe8230,
            0x01ca3460, 0x011570e0, 0x011978b0, 0x01fed850,
            0x01462f80, 0x01463130, 0x014638a0, 0x01463450, 0x01463740,
            0x01201170, 0x01d18dd0,
            0x01d1fcf0, 0x01ca3760, 0x01ca3820, 0x01d29710,
            0x02c703a0, 0x02c703b0, 0x02c703c0, 0x02c703d0, 0x02c703e0, 0x02c703f0,
            0x02977c50, 0x02977d00, 0x02977e30, 0x02978330,
            0x02979420, 0x0297cc70,
            0x0179f720,
        ]
        assert pcs == expected, f"Registered PC list mismatch:\n  got={[hex(p) for p in pcs]}\n  exp={[hex(p) for p in expected]}"
        print(f"Table verified: {n} PCs registered.")

        h = Harness(main_nso, lib)
        tests = [
            ("0x01fe5dc0 Scene::calc",               test_01fe5dc0),
            ("0x02ae7b00 gsys::Model::setFlag258",   test_02ae7b00),
            ("0x010317d0 ClothComp::getParam10",     test_010317d0),
            ("0x01044c70 ModelComp::vfn_1b8",        test_01044c70),
            ("0x01f41b80 LockGuard::unlockPair",     test_01f41b80),
            ("0x01047660 Frustum::isSphereInside",   test_01047660),
            ("0x0149a930 FieldObj::updateTimer",     test_0149a930),
            ("0x011889b0 FieldGrid::queryRegion",    test_011889b0),
            ("0x01175600 FieldCol::queryEdgeWall2",  test_01175600),
            ("0x01172c60 FieldCol::getGroundHeight", test_01172c60),
            ("0x01760550 WorldField::bindAndDraw",   test_01760550),
            ("0x01748120 WorldField::stageUBO",      test_01748120),
            ("0x02a2ac80 Renderer::calc",            test_02a2ac80),
            ("0x02a2b0c0 Renderer::draw",            test_02a2b0c0),
            ("0x02ad0c80..ed0 7 ModelScene pushers", test_modelscene_pushers),
            ("0x02aef8a0..1350 8 ModelScene inners", test_modelscene_inners),
            ("0x010b2540..1b12d30 13 MainScene tiny", test_mainscene_tiny_callees),
            ("Wave E: 12 MainScene cold callees",     test_wave_e_mainscene_callees),
            ("Wave F: 23 EventFlow/Main/TaskMgr",    test_wave_f_eng5_other),
            ("0x0179f720 WorldAoMap::calcViewMtx",   test_0179f720),
        ]
        for title, fn in tests:
            before = h.passed
            fn(h)
            print(f"  [PASS] {title:<42s} ({h.passed - before:3d} cases, 0 ULP, 0 RAM diffs)")

        n_wavej = test_wavej_native_window_a_and_p13a(Path(td))
        print(f"  [PASS] {'Wave J: Window A inversion + P1.3a JQ':<42s} ({n_wavej:3d} cases, native SMP/LPT)")

        print(f"\nALL {n} TIER-28 WORLD_HOT + WAVE C5 FUNCTIONS PASSED ({h.passed} differential + {n_wavej} Wave J native cases, 0 ULP, 0 RAM diffs)!")


if __name__ == "__main__":
    main()
