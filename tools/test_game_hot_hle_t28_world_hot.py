#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t28_world_hot.c (12 registered PCs):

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
"""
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
FALLBACK_MAIN_NSO = Path(
    "../game/decrypted/"
    "bd68bf29c8500e9c88ca844e1a6f77e8/0/main"
)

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
            hooks.append(self.mu.hook_add(UC_HOOK_CODE, _make_hook(s_fn, s_addr), begin=s_addr, end=s_addr))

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
            for h in hooks:
                self.mu.hook_del(h)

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
        ]
        assert pcs == expected, f"Registered PC list mismatch:\n  got={pcs}\n  exp={expected}"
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
        ]
        for title, fn in tests:
            before = h.passed
            fn(h)
            print(f"  [PASS] {title:<40s} ({h.passed - before:3d} cases, 0 ULP, 0 RAM diffs)")

        print(f"\nALL {len(tests)} TIER-28 WORLD_HOT FUNCTIONS PASSED ({h.passed} differential cases, 0 ULP, 0 RAM diffs)!")


if __name__ == "__main__":
    main()
