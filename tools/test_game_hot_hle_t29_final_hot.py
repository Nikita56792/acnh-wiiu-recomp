#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t29_final_hot.c (14 registered PCs):

   1. 0x02af14d0: gsys::ModelScene::drawView (101i, 6.65% incl = 2.9 ms/f)
   2. 0x02affd70: gsys::ModelScene::isShadowDepthReady (23i, pure 0-call leaf)
   3. 0x02b193c0: gsys::ModelScene::drawVfxOrPost (11i)
   4. 0x02b1d9e0: gsys::ModelScene::drawShadowDepth (40i)
   5. 0x02b1ea30: gsys::ModelScene::drawEnvPost (55i)
   6. 0x02b1afb0: gsys::ModelScene::drawBatch (88i)
   7. 0x02b25fe0: gsys::ModelScene::drawShadowCaster (90i)
   8. 0x010d6e30: Actor::syncParentVisFlag (49i, P3 grp #4 singleton)
   9. 0x01045ad0: ModelComponent::setPartBit40All (64i, pure 0-call leaf)
  10. 0x01da7ef0: Player::updateAction (251i, 2.80% incl)
  11. 0x01dabc30: Player::tryStartInteraction (284i, 2.69% incl)
  12. 0x01e13cc0: Player::tryStartClimbOrJump (196i, 2.00% incl)
  13. 0x017493b0: WorldField::updateEnvUBO (443i, 0.39% self Island)
  14. 0x02b23f30: gsys::ModelSceneShadow::calcView (494i, 0.30% self)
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
#include "game_hot_hle_t29_final_hot.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t29_count(void) {
    uint32_t n = 0;
    game_hot_hle_t29_final_hot_entries(&n);
    return n;
}

uint32_t test_t29_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t29_final_hot_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t29_final_hot_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t29_final_hot_test.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t29_final_hot.c"),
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
    lib.test_t29_count.restype = ctypes.c_uint32
    lib.test_t29_pc.argtypes = [ctypes.c_uint32]
    lib.test_t29_pc.restype = ctypes.c_uint32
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

        # Silent PLT memcpy (0x0320e430) & memmove (0x0320e600) hooks for Unicorn
        def _uc_memcpy(uc, address, size, user_data):
            dst = uc.reg_read(UC_ARM64_REG_X0)
            src = uc.reg_read(UC_ARM64_REG_X1)
            n = uc.reg_read(UC_ARM64_REG_X2)
            if n > 0:
                data = bytes(uc.mem_read(src, n))
                uc.mem_write(dst, data)
            uc.reg_write(UC_ARM64_REG_PC, uc.reg_read(UC_ARM64_REG_X30))

        self.mu.hook_add(UC_HOOK_CODE, _uc_memcpy, begin=0x0320e430, end=0x0320e430)
        self.mu.hook_add(UC_HOOK_CODE, _uc_memcpy, begin=0x0320e600, end=0x0320e600)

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
            assert c_s0 == uc_s0, f"{tag}: s0 mismatch uc=0x{uc_s0:08x} c=0x{c_s0:08x}"
        assert c_log == uc_log, f"{tag}: call log mismatch:\n  UC={uc_log}\n  C ={c_log}"
        for a, sz in check_ranges:
            if uc_mem[a] != c_mem[a]:
                for off in range(sz):
                    if uc_mem[a][off] != c_mem[a][off]:
                        raise AssertionError(
                            f"{tag}: RAM diff at 0x{a + off:08x} (off +0x{off:x}): "
                            f"uc=0x{uc_mem[a][off]:02x} c=0x{c_mem[a][off]:02x}"
                        )
        self.passed += 1


# ============================================================================
# 1. 0x02af14d0: gsys::ModelScene::drawView
# ============================================================================
def test_02af14d0(h: Harness):
    SCENE   = HEAP_BASE + 0x00000
    VIEWS   = HEAP_BASE + 0x08000
    CFG     = HEAP_BASE + 0x0A000
    HOOK    = HEAP_BASE + 0x0B000
    HOOK_VT = HEAP_BASE + 0x0B100
    HOOK_FN = STUB_BASE + 0x0100
    DRAWCTX = HEAP_BASE + 0x0C000
    BATCH   = HEAP_BASE + 0x0D000
    SUB5608 = HEAP_BASE + 0x0E000

    for case_idx in range(12):
        view_cnt = 3
        view_idx = case_idx % 4  # tests in-bounds and out-of-bounds fallback!
        v_used   = VIEWS + (view_idx * 0x430 if view_idx < view_cnt else 0)
        flags    = 0 if case_idx == 0 else (1 if case_idx % 3 == 1 else 5)
        has_hook = (case_idx % 2 == 0)
        sd_ready = (case_idx % 2 == 1)
        flag610  = (case_idx % 3 != 0)
        has_5608 = (case_idx % 2 == 0)
        flag4b0  = (case_idx % 4 != 1)
        prev_slot = 0x06412340 if (case_idx % 2 == 0) else 0

        mem = {
            SCENE + 0x108:  u32(view_cnt),
            SCENE + 0x110:  u64(VIEWS),
            SCENE + 0x118:  u64(CFG),
            SCENE + 0x518:  u64(0x06455500),
            SCENE + 0x55d8: u64(HOOK if has_hook else 0),
            SCENE + 0x5608: u64(SUB5608 if has_5608 else 0),
            SCENE + 0x5618: u64(BATCH),
            CFG + 0x4b0:    u8(1 if flag4b0 else 0),
            CFG + 0x610:    u8(1 if flag610 else 0),
            HOOK:           u64(HOOK_VT),
            HOOK_VT + 0x38: u64(HOOK_FN),
            v_used + 8:     u8(1 if view_idx != 2 else 5),
            v_used + 0x3c8: u8(flags),
            v_used + (0x15 << 3) + 0x20:  u64(prev_slot),
            v_used + (0x15 << 3) + 0x178: u64(0xDEAD),
        }

        def _rec(name, nregs=3, ret=None):
            def _fn(ctx, addr):
                ctx.log.append((name, tuple(ctx.get_x(i) for i in range(nregs)), ctx.get_lr()))
                if ret is not None:
                    ctx.set_x(0, ret)
            return _fn

        def _b49d60(ctx, addr):
            # Verify 0x02ade800 wrote slot+0x20 and saved prev to slot+0x178
            v = ctx.get_x(2)
            s = v + (0x15 << 3)
            cur = struct.unpack("<Q", ctx.rd(s + 0x20, 8))[0]
            sav = struct.unpack("<Q", ctx.rd(s + 0x178, 8))[0]
            ctx.log.append(("2b49d60", ctx.get_x(0), ctx.get_x(1), v, cur, sav, ctx.get_lr()))

        stubs = {
            HOOK_FN:    _rec("hook", 5),
            0x02b1d9e0: _rec("2b1d9e0", 3),
            0x02affd70: _rec("2affd70", 2, ret=1 if sd_ready else 0),
            0x02b25fe0: _rec("2b25fe0", 3),
            0x02b193c0: _rec("2b193c0", 3),
            0x02b1afb0: _rec("2b1afb0", 3),
            0x02b1ea30: _rec("2b1ea30", 3),
            0x02b49d60: _b49d60,
        }
        h.run_both(
            0x02af14d0,
            x_in={0: SCENE, 1: DRAWCTX, 2: view_idx},
            mem_init=mem,
            check_ranges=[(VIEWS, 0x430 * 3)],
            stubs=stubs,
            label=f"drawView_{case_idx}",
        )


# ============================================================================
# 2. 0x02affd70: gsys::ModelScene::isShadowDepthReady
# ============================================================================
def test_02affd70(h: Harness):
    MGR  = HEAP_BASE + 0x0000
    CFG  = HEAP_BASE + 0x2000
    VIEW = HEAP_BASE + 0x3000
    ARR  = HEAP_BASE + 0x4000

    cases = [
        (0, 1, ARR, 1, 0x800),
        (1, 0, ARR, 1, 0x800),
        (1, -5, ARR, 1, 0x800),
        (1, 1, 0, 1, 0x800),
        (1, 2, ARR, 0, 0x800),
        (1, 2, ARR, -1, 0x800),
        (1, 2, ARR, 1, 0x0),
        (1, 2, ARR, 1, 0x800),
        (1, 2, ARR, 3, 0xFFFFF7FF),
        (1, 2, ARR, 3, 0x12340800),
    ]
    for idx, (f6d0, c14c8, arr, c3c, f1c) in enumerate(cases):
        mem = {
            MGR + 8:      u64(CFG),
            CFG + 0x6d0:  u8(f6d0),
            MGR + 0x14c8: i32(c14c8),
            VIEW + 0x3e8: u64(arr),
            ARR + 0x40 + 0x3c: i32(c3c),
            ARR + 0x40 + 0x1c: u32(f1c),
        }
        h.run_both(0x02affd70, x_in={0: MGR, 1: VIEW}, mem_init=mem, check_x0=True, label=f"sdReady_{idx}")


# ============================================================================
# 3. 0x02b193c0: gsys::ModelScene::drawVfxOrPost
# ============================================================================
def test_02b193c0(h: Harness):
    SUB = HEAP_BASE + 0x0000
    CFG = HEAP_BASE + 0x1000
    for idx, (p, f1, f2) in enumerate([(0, 1, 1), (0x6409000, 0, 1), (0x6409000, 1, 0), (0x6409000, 1, 1)]):
        mem = {SUB + 8: u64(CFG), SUB + 0x2a8: u64(p), CFG + 0x14a0: u8(f1), CFG + 0x610: u8(f2)}
        stubs = {0x02a7a290: lambda ctx, a: ctx.log.append(("2a7a290", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_lr()))}
        h.run_both(0x02b193c0, x_in={0: SUB, 1: 0x640A000, 2: 0x640B000}, mem_init=mem, stubs=stubs, label=f"vfx_{idx}")


# ============================================================================
# 4. 0x02b1d9e0: gsys::ModelScene::drawShadowDepth
# ============================================================================
def test_02b1d9e0(h: Harness):
    SUB   = HEAP_BASE + 0x0000
    CFG   = HEAP_BASE + 0x1000
    VIEW  = HEAP_BASE + 0x2000
    ITEMS = HEAP_BASE + 0x3000
    for idx, (p448, f470, vf, cnt) in enumerate([
        (0, 1, 4, 2),
        (0x6409000, 0, 4, 2),
        (0x6409000, 1, 1, 2),
        (0x6409000, 1, 4, 0),
        (0x6409000, 1, 5, 1),
        (0x6409000, 1, 7, 3),
    ]):
        mem = {
            SUB + 8:      u64(CFG),
            SUB + 0x448:  u64(p448),
            SUB + 0x660:  i32(cnt),
            SUB + 0x668:  u64(ITEMS),
            CFG + 0x470:  u8(f470),
            VIEW + 8:     u8(idx),
            VIEW + 0x3c8: u8(vf),
        }
        for k in range(max(cnt, 0)):
            mem[ITEMS + k * 8] = u64(0x6410000 + k * 0x100)
        stubs = {
            0x02a53740: lambda ctx, a: ctx.log.append(("2a53740", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_lr())),
            0x02a4ab90: lambda ctx, a: ctx.log.append(("2a4ab90", ctx.get_x(0), ctx.get_lr())),
            0x02a4abe0: lambda ctx, a: ctx.log.append(("2a4abe0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_lr())),
        }
        h.run_both(0x02b1d9e0, x_in={0: SUB, 1: 0x6408000, 2: VIEW}, mem_init=mem, stubs=stubs, label=f"sdDepth_{idx}")


# ============================================================================
# 5. 0x02b1ea30: gsys::ModelScene::drawEnvPost
# ============================================================================
def test_02b1ea30(h: Harness):
    SUB    = HEAP_BASE + 0x0000
    CFG    = HEAP_BASE + 0x1000
    VIEW   = HEAP_BASE + 0x2000
    CAM    = HEAP_BASE + 0x3000
    CAM_VT = HEAP_BASE + 0x3100
    CAM_FN = STUB_BASE + 0x0200
    GUARD  = h.rd_clean64(0x042e8ac0)
    RTTI   = h.rd_clean64(0x042e8ac8)

    for idx, (p418, f530, cam_ret, guard_v, acq_ret, is_type) in enumerate([
        (0, 1, CAM, 1, 0, 1),
        (0x6409000, 0, CAM, 1, 0, 1),
        (0x6409000, 1, 0, 1, 0, 0),
        (0x6409000, 1, CAM, 1, 0, 0),
        (0x6409000, 1, CAM, 1, 0, 1),
        (0x6409000, 1, CAM, 0, 1, 1),
        (0x6409000, 1, 0, 0, 1, 0),
        (0x6409000, 1, CAM, 0, 0, 1),
    ]):
        mem = {
            SUB + 8:      u64(CFG),
            SUB + 0x418:  u64(p418),
            CFG + 0x530:  u8(f530),
            VIEW + 8:     u8(2),
            VIEW + 0x3d0: u64(0x6407700),
            CAM:          u64(CAM_VT),
            CAM_VT:       u64(CAM_FN),
            GUARD:        u8(guard_v),
            RTTI:         u64(0x11223344),
        }

        def _make_2a25050(cr):
            def _fn(ctx, a):
                ctx.log.append(("2a25050", ctx.get_x(0), ctx.get_lr()))
                ctx.set_x(0, cr)
            return _fn

        def _make_acq(ar):
            def _fn(ctx, a):
                ctx.log.append(("acq", ctx.get_x(0), ctx.get_lr()))
                ctx.set_x(0, ar)
            return _fn

        def _make_vt(it):
            def _fn(ctx, a):
                ctx.log.append(("vt0", ctx.get_x(0), ctx.get_x(1), ctx.get_lr()))
                ctx.set_x(0, it)
            return _fn

        stubs = {
            0x02a25050: _make_2a25050(cam_ret),
            0x0320e3e0: _make_acq(acq_ret),
            0x0320e3f0: lambda ctx, a: ctx.log.append(("rel", ctx.get_x(0), ctx.get_lr())),
            CAM_FN:     _make_vt(is_type),
            0x02b205a0: lambda ctx, a: ctx.log.append(("2b205a0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_lr())),
        }
        h.run_both(
            0x02b1ea30,
            x_in={0: SUB, 1: 0x6408800, 2: VIEW},
            mem_init=mem,
            check_ranges=[(RTTI, 8)],
            stubs=stubs,
            label=f"envPost_{idx}",
        )


# ============================================================================
# 6. 0x02b1afb0: gsys::ModelScene::drawBatch
# ============================================================================
def test_02b1afb0(h: Harness):
    MGR    = HEAP_BASE + 0x0000
    ARR    = HEAP_BASE + 0x1000
    VT     = HEAP_BASE + 0x2000
    VFN    = STUB_BASE + 0x0300
    VIEW   = HEAP_BASE + 0x2200
    DCTX   = HEAP_BASE + 0x2400
    GLOB   = HEAP_BASE + 0x3000
    NVN_FN = STUB_BASE + 0x0340
    G_SLOT = h.rd_clean64(0x0431a8b0)
    N_SLOT = h.rd_clean64(0x04317b38)

    for idx, (f324, w80, g38, vi, cnt) in enumerate([
        (1, 5, 0x10, 0, 2),
        (2, 5, 0x10, 0, 2),
        (3, 0, 0x10, 0, 2),
        (3, 12, 0x10, 1, 2),
        (7, 8, 0x0B, 3, 2),  # out-of-bounds view_idx + g38 < 0xc
    ]):
        elem = ARR + (vi * 0x88 if vi < cnt else 0)
        mem = {
            MGR + 0x248: u32(cnt),
            MGR + 0x250: u64(ARR),
            MGR + 0x324: u8(f324),
            VIEW + 8:    u8(vi),
            DCTX + 0xc0: u64(0x6409990),
            elem + 0x00: u64(VT),
            elem + 0x18: u32(0x100),
            elem + 0x1c: u32(0x200),
            elem + 0x20: u64(0x1122334455667788),
            elem + 0x28: u64(0x99AABBCCDDEEFF00),
            elem + 0x30: u32(0x45),
            elem + 0x39: u8(3),
            elem + 0x3a: u16(5),
            elem + 0x80: u32(w80),
            VT + 0x20:   u64(VFN),
            G_SLOT:      u64(GLOB),
            GLOB + 0x38: u32(g38),
            GLOB + 0x40: u64(0x6420000),
            N_SLOT:      u64(NVN_FN),
        }

        def _vfn(ctx, a):
            ctx.log.append(("vfn20", ctx.get_x(0), ctx.get_lr()))
            ctx.set_x(0, 0x10)

        def _29c3a70(ctx, a):
            ctx.log.append(("29c3a70", ctx.rd(ctx.get_x(0), 0x20), ctx.get_x(1), ctx.get_lr()))

        def _29a6380(ctx, a):
            ctx.log.append(("29a6380", ctx.rd(ctx.get_x(0), 0x28), ctx.get_x(1), ctx.get_lr()))

        stubs = {
            VFN:        _vfn,
            0x029c3a70: _29c3a70,
            0x029a62e0: lambda ctx, a: ctx.log.append(("29a62e0", ctx.get_x(0), ctx.get_lr())),
            0x029a6380: _29a6380,
            0x029d4d90: lambda ctx, a: ctx.log.append(("29d4d90", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
            0x02a76ef0: lambda ctx, a: ctx.log.append(("2a76ef0", tuple(ctx.get_x(i) for i in range(5)), ctx.get_lr())),
            NVN_FN:     lambda ctx, a: ctx.log.append(("nvn", tuple(ctx.get_x(i) for i in range(4)), ctx.get_lr())),
            0x029c3660: lambda ctx, a: ctx.log.append(("29c3660", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
        }
        h.run_both(0x02b1afb0, x_in={0: MGR, 1: DCTX, 2: VIEW}, mem_init=mem, stubs=stubs, label=f"batch_{idx}")


# ============================================================================
# 7. 0x02b25fe0: gsys::ModelScene::drawShadowCaster
# ============================================================================
def test_02b25fe0(h: Harness):
    SHAD = HEAP_BASE + 0x0000
    CFG  = HEAP_BASE + 0x2000
    VIEW = HEAP_BASE + 0x3000
    ARR  = HEAP_BASE + 0x4000
    DCTX = HEAP_BASE + 0x5000

    cases = [
        # (v3c8, s43c, f510, f7c0, f10e0, bmin, bmax, arr_bc, arr_9c)
        (4, 1, 1, 1, 0, (0.0, 0.0, 0.0), (1.0, 1.0, 1.0), 1, 0x10),
        (4, 1, 1, 0, 1, (-2.0, 0.0, 1.0), (2.0, 0.0, 1.0), 2, 0x30),
        (4, 1, 1, 0, 0, (0.0, 0.0, 0.0), (1.0, 1.0, 1.0), 1, 0x10),  # skips draw, still writes [x19+0x40]!
        (0, 1, 1, 1, 1, (0.0, 0.0, 0.0), (1.0, 1.0, 1.0), 1, 0x10),  # bit2=0 -> skips draw, still writes [x19+0x40]!
        (4, 1, 1, 1, 1, (2.0, 0.0, 0.0), (1.0, 1.0, 1.0), 1, 0x10),  # x min > max -> skips both!
        (4, 1, 1, 1, 1, (float("nan"), 0.0, 0.0), (1.0, 1.0, 1.0), 1, 0x10),  # NaN: !(NaN > 1) is True!
        (4, 0, 1, 1, 1, (0.0, 0.0, 0.0), (1.0, 1.0, 1.0), 1, 0x10),
        (4, 1, 1, 1, 1, (0.0, 0.0, 0.0), (1.0, 1.0, 1.0), 0, 0x10),
        (4, 1, 1, 1, 1, (0.0, 0.0, 0.0), (1.0, 1.0, 1.0), 1, 0x00),
    ]
    for idx, (v3c8, s43c, f510, f7c0, f10e0, bmin, bmax, abc, a9c) in enumerate(cases):
        mem = {
            SHAD + 8:      u64(CFG),
            SHAD + 0x43c:  u8(s43c),
            SHAD + 0x7c0:  u8(f7c0),
            SHAD + 0x10e0: u8(f10e0),
            SHAD + 0x1330: u64(0x06499999),
            SHAD + 0x1340: f32p(bmin[0]) + f32p(bmin[1]) + f32p(bmin[2]),
            SHAD + 0x134c: f32p(bmax[0]) + f32p(bmax[1]) + f32p(bmax[2]),
            CFG + 0x510:   u8(f510),
            VIEW + 0x40:   u64(0xDEADBEEF),
            VIEW + 0x3c8:  u8(v3c8),
            VIEW + 0x3e8:  u64(ARR),
            ARR + 0x9c:    u8(a9c),
            ARR + 0xbc:    i32(abc),
        }

        def _2b08c70(ctx, a):
            sp = ctx.get_sp()
            sargs = struct.unpack("<II", ctx.rd(sp, 4) + ctx.rd(sp + 8, 4))
            str_obj = ctx.rd(ctx.get_x(2), 16)
            flag_v = struct.unpack("<I", ctx.rd(ctx.get_x(4), 4))[0]
            ctx.log.append(("2b08c70", ctx.get_x(0), ctx.get_x(1), str_obj, ctx.get_x(3), flag_v, ctx.get_x(5), ctx.get_x(6), ctx.get_x(7), sargs, ctx.get_lr()))

        stubs = {
            0x02aae3e0: lambda ctx, a: ctx.log.append(("2aae3e0", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
            0x02b08c70: _2b08c70,
            0x02aaec50: lambda ctx, a: ctx.log.append(("2aaec50", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
        }
        h.run_both(
            0x02b25fe0,
            x_in={0: SHAD, 1: DCTX, 2: VIEW},
            mem_init=mem,
            check_ranges=[(VIEW, 0x80)],
            stubs=stubs,
            label=f"caster_{idx}",
        )


# ============================================================================
# 8 & 9. 0x010d6e30 & 0x01045ad0
# ============================================================================
def test_01045ad0(h: Harness):
    COMP = HEAP_BASE + 0x0000
    LIST = HEAP_BASE + 0x1000
    PTRS = HEAP_BASE + 0x1100
    E0, E1, E2 = HEAP_BASE + 0x1200, HEAP_BASE + 0x1220, HEAP_BASE + 0x1240
    IN0, IN2 = HEAP_BASE + 0x1300, HEAP_BASE + 0x1400
    OB0, OB2 = HEAP_BASE + 0x1500, HEAP_BASE + 0x1600
    FL0, FL2 = HEAP_BASE + 0x1700, HEAP_BASE + 0x1800

    for idx, (has_list, cnt, set_bit) in enumerate([
        (False, 0, 1),
        (True, 0, 1),
        (True, -1, 0),
        (True, 3, 1),
        (True, 3, 0),
    ]):
        mem = {
            COMP + 0x8a8: u64(LIST if has_list else 0),
            LIST + 0x30:  i32(cnt),
            LIST + 0x38:  u64(PTRS),
            PTRS + 0:     u64(E0),
            PTRS + 8:     u64(E1),
            PTRS + 16:    u64(E2),
            E0:           u64(IN0),
            E1:           u64(0),
            E2:           u64(IN2),
            IN0 + 0x70:   u64(OB0),
            IN2 + 0x70:   u64(OB2),
            OB0 + 8:      i32(4),
            OB0 + 0x10:   u64(FL0),
            OB2 + 8:      i32(2),
            OB2 + 0x10:   u64(FL2),
            FL0:          u32(0x1) + u32(0x41) + u32(0xFF) + u32(0x0),
            FL2:          u32(0x40) + u32(0x100),
        }
        h.run_both(
            0x01045ad0,
            x_in={0: COMP, 1: set_bit},
            mem_init=mem,
            check_ranges=[(FL0, 16), (FL2, 8)],
            label=f"bit40_{idx}",
        )


def test_010d6e30(h: Harness):
    ACT   = HEAP_BASE + 0x0000
    PAR   = HEAP_BASE + 0x1000
    PAR2  = HEAP_BASE + 0x2000
    PCOMP = HEAP_BASE + 0x3000

    for idx, (r1_ok, r2_ok, has_pcomp, bit9) in enumerate([
        (False, False, False, 0),
        (True, False, False, 0),
        (True, True, False, 0),
        (True, True, True, 0),
        (True, True, True, 1),
    ]):
        mem = {
            ACT + 0x60:    u64(0x6409900),
            ACT + 0x230:   u32(0x11),
            ACT + 0x234:   u32(0x22),
            PAR + 0x234:   u32(0x33),
            PAR2 + 0x60:   u64(PCOMP if has_pcomp else 0),
            PCOMP + 0x8f8: u32((bit9 << 9) | 0x55),
        }
        def _0103fef0(ctx, a):
            n = sum(1 for e in ctx.log if e[0] == "103fef0")
            out = ctx.get_x(0)
            a1 = struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]
            a2 = struct.unpack("<I", ctx.rd(ctx.get_x(2), 4))[0]
            ctx.log.append(("103fef0", n, a1, a2, ctx.get_x(3), ctx.get_lr()))
            if n == 0:
                ctx.wr(out, u64(PAR if r1_ok else 0) + u8(1) + u8(0) + u8(1))
            else:
                ctx.wr(out, u64(PAR2 if r2_ok else 0) + u8(1) + u8(0) + u8(1))

        stubs = {
            0x0103fef0: _0103fef0,
            0x01045ad0: lambda ctx, a: ctx.log.append(("1045ad0", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
        }
        h.run_both(0x010d6e30, x_in={0: ACT}, mem_init=mem, stubs=stubs, label=f"syncVis_{idx}")


# ============================================================================
# 10. 0x01da7ef0: Player::updateAction
# ============================================================================
def test_01da7ef0(h: Harness):
    PLR   = HEAP_BASE + 0x0000
    BITS  = HEAP_BASE + 0x3000
    OBJ   = HEAP_BASE + 0x3100
    VT    = HEAP_BASE + 0x3200
    VFN   = STUB_BASE + 0x0400
    SBUF1 = HEAP_BASE + 0x4000
    SBUF2 = HEAP_BASE + 0x4100
    SBUF3 = HEAP_BASE + 0x4200
    G_ID  = h.rd_clean64(0x042d1c88)

    for idx in range(8):
        early_stop = (idx == 0)
        is_ctrl    = (idx in (1, 3, 4, 5, 6, 7))
        ctrl2      = (idx == 2)
        flg_efc    = 0x8 if (idx == 2) else 0x800008
        bit10      = 0 if idx == 1 else (1 << 10)
        vfn_ret    = 0 if idx == 3 else 1
        mode       = 0x11 if idx == 4 else (8 if idx == 5 else 3)
        c70, cb0   = (1, 0) if idx == 6 else (0, 0)
        a090_ret   = 1 if idx in (4, 7) else 0
        bf0_ret    = 0x44 if idx == 5 else 0x10
        c10_ret    = 1 if idx == 4 else 0

        mem = {
            PLR + 0x60:   u64(0x6409100),
            PLR + 0x230:  u32(0x77),
            PLR + 0x580:  u16(0x1234),
            PLR + 0xefc:  u32(flg_efc),
            PLR + 0x12fc: u32(0),
            BITS:         u32(bit10 | 0x5),
            OBJ:          u64(VT),
            VT + 0xf8:    u64(VFN),
            G_ID:         u32(0xABCDEF),
        }

        def _dc80a0(ctx, a):
            k = sum(1 for e in ctx.log if e[0] == "1dc80a0")
            ctx.log.append(("1dc80a0", ctx.get_x(0), ctx.get_lr()))
            ctx.set_x(0, 1 if (is_ctrl if k == 0 else ctrl2) else 0)

        def _ea5b50(ctx, a):
            base = ctx.get_x(0)
            ctx.log.append(("1ea5b50", ctx.get_lr()))
            # base = sp + 8 -> sp+0x10 = base+0x8, sp+0x68 = base+0x60, sp+0xc0 = base+0xb8
            ctx.wr(base + 0x08, u64(SBUF2) + u32(8))   # truncated cap=8!
            ctx.wr(base + 0x60, u64(SBUF3) + u32(64))
            ctx.wr(base + 0xb8, u64(SBUF1) + u32(64))

        def _e89c10(ctx, a):
            base = ctx.get_x(1)
            f110 = ctx.rd(base + 0x108, 1)
            f13c = ctx.rd(base + 0x134, 1)
            f140 = struct.unpack("<I", ctx.rd(base + 0x138, 4))[0]
            f14c = struct.unpack("<I", ctx.rd(base + 0x144, 4))[0]
            ctx.log.append(("1e89c10", ctx.get_x(0), ctx.get_x(2), f110, f13c, f140, f14c, ctx.get_lr()))
            ctx.set_x(0, c10_ret)

        def _ret(name, val):
            def _fn(ctx, a):
                ctx.log.append((name, ctx.get_x(0), ctx.get_lr()))
                ctx.set_x(0, val)
            return _fn

        stubs = {
            0x01047130: _ret("1047130", 1 if early_stop else 0),
            0x01dc80a0: _dc80a0,
            0x01dab940: _ret("1dab940", 0),
            0x01dabc30: _ret("1dabc30", 1 if idx % 2 == 0 else 0),
            0x01e2c510: _ret("1e2c510", 0),
            0x01805050: _ret("1805050", 1 if idx % 2 == 1 else 0),
            0x01804f80: _ret("1804f80", 0),
            0x01804fd0: _ret("1804fd0", 0),
            0x01e70590: _ret("1e70590", BITS),
            0x017bc0b0: _ret("17bc0b0", OBJ),
            VFN:        _ret("vfn_f8", vfn_ret),
            0x011f2800: _ret("11f2800", mode),
            0x011f5c70: _ret("11f5c70", c70),
            0x011f5cb0: _ret("11f5cb0", cb0),
            0x01e7a090: lambda ctx, a: (ctx.log.append(("1e7a090", tuple(ctx.get_x(i) for i in range(4)), ctx.get_lr())), ctx.set_x(0, a090_ret)),
            0x01dd5bf0: _ret("1dd5bf0", bf0_ret),
            0x01ea5b50: _ea5b50,
            0x01e89c10: _e89c10,
        }
        h.run_both(
            0x01da7ef0,
            x_in={0: PLR},
            mem_init=mem,
            check_ranges=[(PLR, 0x1310), (BITS, 8), (SBUF1, 64), (SBUF2, 64), (SBUF3, 64)],
            stubs=stubs,
            label=f"updateAction_{idx}",
        )


# ============================================================================
# 11. 0x01dabc30: Player::tryStartInteraction
# ============================================================================
def test_01dabc30(h: Harness):
    PLR  = HEAP_BASE + 0x0000
    BITS = HEAP_BASE + 0x3000
    B3F0 = HEAP_BASE + 0x3100

    for idx in range(10):
        cb0 = 0 if idx == 0 else 1
        bfee = 1 if idx == 1 else 0
        bf0  = 0x53 if idx == 2 else (0x54 if idx == 3 else (0xc if idx == 4 else 5))
        eff  = 8 if idx % 2 == 1 else 0
        f40  = 1 if idx >= 4 else 0
        dae1 = 1 if idx in (5, 6, 7) else 0
        c10  = 1 if idx == 5 else 0
        a090 = 1 if idx in (6, 8, 9) else 0
        m11d = 1 if idx == 8 else 0
        e13c = 1 if idx == 7 else 0
        e8c0 = 1 if idx == 9 else 0

        mem = {
            PLR + 0x230:  u32(0x99),
            PLR + 0xc40:  u32(2 if idx == 6 else 0),
            PLR + 0xcb0:  u8(cb0),
            PLR + 0xeff:  u8(eff),
            PLR + 0xf40:  u32(f40),
            PLR + 0x111d: u8(m11d),
            PLR + 0x188c: u8(0xAA),
            BITS:         u32((1 << 13) | 7),
            B3F0:         u32(4 if idx % 2 == 0 else 0),
        }

        def _r(name, val):
            def _fn(ctx, a):
                ctx.log.append((name, ctx.get_x(0), ctx.get_lr()))
                ctx.set_x(0, val)
            return _fn

        stubs = {
            0x017bfee0: _r("17bfee0", bfee),
            0x01dd5bf0: _r("1dd5bf0", bf0),
            0x01e87ff0: lambda ctx, a: (ctx.log.append(("1e87ff0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_lr())), ctx.set_x(0, 1 if idx == 4 else 0)),
            0x01dae320: _r("1dae320", 1 if idx == 4 else 0),
            0x01e8b1d0: _r("1e8b1d0", 0),
            0x01e6f3f0: _r("1e6f3f0", B3F0),
            0x01dd2b20: _r("1dd2b20", 0),
            0x01e25980: _r("1e25980", 0),
            0x01dae4f0: _r("1dae4f0", 0),
            0x017c97b0: _r("17c97b0", 1 if idx == 8 else 0),
            0x01dae5c0: _r("1dae5c0", 0),
            0x01dae1f0: _r("1dae1f0", dae1),
            0x01dd2c10: _r("1dd2c10", c10),
            0x01e7a090: lambda ctx, a: (ctx.log.append(("1e7a090", tuple(ctx.get_x(i) for i in range(4)), ctx.get_lr())), ctx.set_x(0, a090)),
            0x01e25750: _r("1e25750", 0),
            0x011f55d0: _r("11f55d0", 1 if idx == 6 else 0),
            0x01e13cc0: _r("1e13cc0", e13c),
            0x017bfcd0: _r("17bfcd0", 1),
            0x01e234a0: _r("1e234a0", 0),
            0x01805050: _r("1805050", 1),
            0x01dc80a0: _r("1dc80a0", 1 if idx == 9 else 0),
            0x01e2ce20: lambda ctx, a: ctx.log.append(("1e2ce20", ctx.get_x(0), ctx.get_s_bits(0), ctx.get_lr())),
            0x02574c80: _r("2574c80", 0),
            0x01dae8c0: _r("1dae8c0", e8c0),
            0x01e70590: _r("1e70590", BITS),
            0x01e254a0: _r("1e254a0", 1),
            0x01e5abb0: _r("1e5abb0", 0),
            0x01daea20: _r("1daea20", 0),
        }
        h.run_both(
            0x01dabc30,
            x_in={0: PLR},
            mem_init=mem,
            check_ranges=[(PLR + 0x1880, 0x20), (BITS, 8)],
            stubs=stubs,
            check_x0=True,
            label=f"interact_{idx}",
        )


# ============================================================================
# 12. 0x01e13cc0: Player::tryStartClimbOrJump
# ============================================================================
def test_01e13cc0(h: Harness):
    PLR   = HEAP_BASE + 0x0000
    P68   = HEAP_BASE + 0x1000
    X22   = HEAP_BASE + 0x2000
    P7550 = HEAP_BASE + 0x3000
    VT1   = HEAP_BASE + 0x3500
    VT2   = HEAP_BASE + 0x3600
    FN1   = STUB_BASE + 0x0500
    FN2   = STUB_BASE + 0x0540
    F1V   = HEAP_BASE + 0x3700
    F2V   = HEAP_BASE + 0x3710
    X21P  = HEAP_BASE + 0x4000
    ACT   = HEAP_BASE + 0x4800

    for idx in range(8):
        s_ec80 = 0.5 if idx == 0 else 0.9
        s_e4b0 = -40.0 if idx == 1 else -12.5
        c6a90  = 0 if idx == 2 else 1
        s_ef70 = 40.0 if idx == 3 else -20.0
        a4020  = 1 if idx % 2 == 0 else 0
        e715b0 = 1 if idx == 4 else 0
        w1_arg = 1 if idx == 5 else 0
        da3440 = 1 if idx in (6, 7) else 0
        dc7eb0 = 1 if idx == 7 else 0

        mem = {
            PLR + 0x68:    u64(P68),
            PLR + 0x230:   u32(0x42),
            PLR + 0xcb0:   u8(idx % 2),
            P68 + 0x278:   f32p(1.0) + f32p(2.0) + f32p(3.0),
            P68 + 0x2b4:   f32p(0.5),
            X22:           u8(0x3A),
            P7550 + 0x2a0: u64(VT1),
            P7550 + 0x210: u64(VT2),
            VT1 + 0xf0:    u64(FN1),
            VT2 + 0xf0:    u64(FN2),
            F1V:           f32p(12.25),
            F2V:           f32p(4.75),
        }

        def _fs(name, val):
            def _fn(ctx, a):
                ctx.log.append((name, ctx.get_x(0), ctx.get_lr()))
                ctx.set_s(0, val)
            return _fn

        def _r(name, val):
            def _fn(ctx, a):
                ctx.log.append((name, ctx.get_x(0), ctx.get_lr()))
                ctx.set_x(0, val)
            return _fn

        def _1e715b0(ctx, a):
            p = ctx.get_x(0)
            ctx.log.append(("1e715b0", ctx.rd(p, 0x28), ctx.get_x(1), ctx.get_lr()))
            ctx.set_x(0, e715b0)

        def _17bdcc0(ctx, a):
            ctx.log.append(("17bdcc0", ctx.get_x(0), ctx.get_s_bits(0), ctx.get_x(8), ctx.get_lr()))

        stubs = {
            0x01e9ec80: _fs("1e9ec80", s_ec80),
            0x01e9e4b0: _fs("1e9e4b0", s_e4b0),
            0x017c6a90: lambda ctx, a: (ctx.log.append(("17c6a90", ctx.rd(ctx.get_x(0), 16), ctx.get_lr())), ctx.set_x(0, c6a90)),
            0x0101c780: lambda ctx, a: ctx.log.append(("101c780", ctx.get_x(0), ctx.get_x(1), ctx.get_x(8), ctx.get_lr())),
            0x01e9ef70: _fs("1e9ef70", s_ef70),
            0x01da7b10: _r("1da7b10", X22),
            0x01da7550: lambda ctx, a: (ctx.log.append(("1da7550", ctx.get_lr())), ctx.set_x(0, P7550)),
            FN1:        _r("fn1", F1V),
            FN2:        _r("fn2", F2V),
            0x01da3fc0: lambda ctx, a: ctx.log.append(("1da3fc0", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
            0x01da4020: _r("1da4020", a4020),
            0x01e715b0: _1e715b0,
            0x01eaa510: _r("1eaa510", X21P),
            0x017bdcc0: _17bdcc0,
            0x0152c090: lambda ctx, a: ctx.log.append(("152c090", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
            0x01da3440: lambda ctx, a: (ctx.log.append(("1da3440", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_lr())), ctx.set_x(0, da3440)),
            0x0152c0e0: lambda ctx, a: ctx.log.append(("152c0e0", ctx.get_x(0), ctx.get_lr())),
            0x01dc7eb0: lambda ctx, a: (ctx.log.append(("1dc7eb0", ctx.get_lr())), ctx.set_x(0, dc7eb0)),
            0x01dd7c40: _r("1dd7c40", ACT),
            0x01e99550: lambda ctx, a: ctx.log.append(("1e99550", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
            0x01dd5c40: lambda ctx, a: ctx.log.append(("1dd5c40", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_lr())),
        }
        h.run_both(
            0x01e13cc0,
            x_in={0: PLR, 1: w1_arg},
            mem_init=mem,
            check_ranges=[(X21P + 0x420, 0xB0)],
            stubs=stubs,
            check_x0=True,
            label=f"climb_{idx}",
        )


# ============================================================================
# 13. 0x017493b0: WorldField::updateEnvUBO
# ============================================================================
def test_017493b0(h: Harness):
    SELF   = HEAP_BASE + 0x0000
    P8     = HEAP_BASE + 0x1000
    P78    = HEAP_BASE + 0x1600
    P240   = HEAP_BASE + 0x1800
    P10    = HEAP_BASE + 0x2000
    X21    = HEAP_BASE + 0x3000
    X20    = HEAP_BASE + 0x3200
    X20_18 = HEAP_BASE + 0x3300
    X26    = HEAP_BASE + 0x4000
    X26_A  = HEAP_BASE + 0x9000
    X26_B  = HEAP_BASE + 0x9400
    X27    = HEAP_BASE + 0xA000
    SCN    = HEAP_BASE + 0xB000
    SCN70  = HEAP_BASE + 0xB200
    SCNRES = HEAP_BASE + 0xB800
    VEC    = HEAP_BASE + 0xC000
    LOBJ   = HEAP_BASE + 0xC100
    LBASE  = HEAP_BASE + 0xC200
    LVT    = HEAP_BASE + 0xC900
    LVALS  = HEAP_BASE + 0xCA00
    ENV1   = HEAP_BASE + 0xD000
    ENV2   = HEAP_BASE + 0xD400
    EVT    = HEAP_BASE + 0xD800
    SLOTS  = HEAP_BASE + 0xD900
    EPTRS  = HEAP_BASE + 0xDA00
    X23VAL = HEAP_BASE + 0xDB00
    IDX1   = HEAP_BASE + 0xDC00
    IDX2   = HEAP_BASE + 0xDC10

    LFN = STUB_BASE + 0x0600
    EFN = STUB_BASE + 0x0640

    G780 = h.rd_clean64(0x042d0780)
    GDC0 = h.rd_clean64(0x042e7dc0)
    GDC8 = h.rd_clean64(0x042e7dc8)
    GDD0 = h.rd_clean64(0x042e7dd0)
    GDE0 = h.rd_clean64(0x042e7de0)
    GDE8 = h.rd_clean64(0x042e7de8)
    GDF0 = h.rd_clean64(0x042e7df0)

    for idx in range(7):
        skip_20  = (idx == 0)
        null_21  = (idx == 1)
        null_27  = (idx == 2)
        f20_flag = 0x202 if idx >= 3 else 0
        f25_flag = 0x10001 if idx in (3, 4, 5) else 0x10000
        w28      = 0 if idx in (3, 5) else 1
        g_init   = 0 if idx == 4 else 1
        has_x23  = (idx == 3)
        diff_z   = (idx == 5)
        vec_vals = (0.0, -1.0, 0.0) if idx == 5 else (3.0, -4.0, 12.0)

        mem = {
            SELF + 8:      u64(P8),
            SELF + 0x18:   u64(0 if null_21 else X21),
            SELF + 0x20:   u8(1 if skip_20 else 0),
            P8 + 0x78:     u64(P78),
            P8 + 0x240:    u64(P240),
            P8 + 0x4a0:    u64(0x640F000 if idx == 3 else 0),
            P78 + 0x1d0:   u64(X23VAL if has_x23 else 0),
            X23VAL:        f32p(7.5),
            P240 + 0x10:   u64(P10),
            P240 + 0x308:  u64(0x640F100),
            P10 + 0x968:   u64(f25_flag),
            P10 + 0x970:   u64(f20_flag),
            X21 + 0xa8:    u64(0x640E100),
            X21 + 0xc8:    u64(X20),
            X20 + 0x10:    u64(0 if idx == 6 else X26),
            X20 + 0x18:    u64(X20_18),
            X20 + 0x88:    u32(w28),
            X20_18 + 0x20: u64(0x640E200),
            X20_18 + 0xc8: u64(0x640E300),
            X26 + 0x1a78:  u64(X26_A),
            X26_A + 0x378: u64(X26_B),
            X26_B + 0x2e0: bytes(range(1, 65)),
            X26 + 0x4f68:  u32(4),
            X26 + 0x4f70:  u64(SLOTS),
            X26 + 0x4f80:  u64(EPTRS),
            SLOTS + 0:     u16(0) + u16(1),
            SLOTS + 4:     u16(1) + u16(1),
            EPTRS + 0:     u64(ENV1),
            EPTRS + 8:     u64(ENV2),
            ENV1 + 0:      u64(EVT),
            ENV1 + 0x58:   u8(1 if idx != 5 else 0),
            ENV1 + 0x178:  f32p(0.625),
            ENV2 + 0:      u64(EVT),
            ENV2 + 0x128:  f32p(2.0),
            ENV2 + 0x148:  f32p(2.0 if diff_z else 10.0),
            ENV2 + 0x188:  u64(0x1122334455667788),
            ENV2 + 0x190:  u32(0xAABBCCDD),
            ENV2 + 0x194:  u32(0x55667788),
            EVT + 0x48:    u64(EFN),
            G780:          u64(SCN),
            SCN + 0x70:    u64(SCN70),
            SCN70 + 0xc8:  u8(1),
            SCN70 + 0x24c: u64(0x0102030405060708) + u32(0x11) + u32(0x22) + u32(0x33) + u64(0x090A0B0C0D0E0F10) + u32(0x44),
            SCN70 + 0x26c: f32p(1.5) + f32p(-2.5) + f32p(3.25) + u32(0x7777) + f32p(0.5),
            SCNRES + 0x37c: u32(0x12345678),
            SCNRES + 0x3a0: u32(1) + u32(2) + u64(0x3333444455556666) + u32(7) + u32(8) + u32(9) + u32(0) + u32(10),
            SCNRES + 0x750: u32(0x98765432),
            VEC:           f32p(vec_vals[0]) + f32p(vec_vals[1]) + f32p(vec_vals[2]),
            LOBJ + 0x10:   u64(LBASE),
            LBASE + 0x210: u64(LVT),
            LBASE + 0x250: u64(LVT),
            LBASE + 0x280: u64(LVT),
            LBASE + 0x2b8: u64(LVT),
            LBASE + 0x5a8: u64(LVT),
            LVT + 0xf0:    u64(LFN),
            LVALS + 0x00:  f32p(1.0) + f32p(2.0) + f32p(3.0) + u32(0x3f000000),
            LVALS + 0x10:  f32p(2.5),
            LVALS + 0x20:  f32p(4.0),
            LVALS + 0x30:  u32(0xCAFEBABE),
            GDC0:          u64(IDX1),
            IDX1:          u16(0),
            GDC8:          u8(g_init),
            GDD0:          u64(0x9999),
            GDE0:          u64(IDX2),
            IDX2:          u16(1),
            GDE8:          u8(g_init),
            GDF0:          u64(0x8888),
        }

        def _2b41670(ctx, a):
            ctx.log.append(("2b41670", ctx.get_x(0), ctx.get_x(2), ctx.get_lr()))
            ctx.wr(ctx.get_x(1), u64(0 if null_27 else X27))

        def _lfn(ctx, a):
            off = ctx.get_x(0) - LBASE
            ctx.log.append(("lfn", off, ctx.get_lr()))
            if off in (0x280, 0x210):
                ctx.set_x(0, LVALS + 0x00)
            elif off == 0x250:
                ctx.set_x(0, LVALS + 0x10)
            elif off == 0x5a8:
                ctx.set_x(0, LVALS + 0x20)
            else:
                ctx.set_x(0, LVALS + 0x30)

        def _29a60a0(ctx, a):
            ctx.log.append(("29a60a0", ctx.get_x(0), ctx.get_s_bits(0), ctx.get_lr()))
            base = 0.25 if (ctx.get_x(0) == ENV1 + 0x128) else 0.75
            for r in range(4):
                ctx.set_s(r, base + r * 0.125)

        def _177aa90(ctx, a):
            ctx.log.append(("177aa90", ctx.get_x(0), ctx.get_x(1), ctx.get_lr()))
            ctx.set_s(0, 0.1); ctx.set_s(1, 0.2); ctx.set_s(2, 0.3)

        def _177a0e0(ctx, a):
            ctx.log.append(("177a0e0", ctx.get_x(0), ctx.get_x(1), ctx.get_lr()))
            ctx.set_x(0, VEC)
            ctx.set_x(8, 0x11111111)

        stubs = {
            0x02b4f9c0: lambda ctx, a: ctx.log.append(("2b4f9c0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_lr())),
            0x028cd660: lambda ctx, a: (ctx.log.append(("28cd660", ctx.get_x(0), ctx.get_lr())), ctx.set_x(0, 0x640EE00)),
            0x028cd680: lambda ctx, a: ctx.log.append(("28cd680", ctx.get_x(0), ctx.get_lr())),
            0x02b41670: _2b41670,
            0x02b26e90: lambda ctx, a: (ctx.log.append(("2b26e90", ctx.get_x(0), ctx.get_lr())), ctx.set_x(0, 1)),
            0x02b41500: lambda ctx, a: ctx.log.append(("2b41500", tuple(ctx.get_x(i) for i in range(4)), ctx.get_lr())),
            0x01795ae0: lambda ctx, a: (ctx.log.append(("1795ae0", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())), ctx.set_x(0, SCNRES)),
            0x0177a0e0: _177a0e0,
            0x0177aa90: _177aa90,
            0x0177bc30: lambda ctx, a: (ctx.log.append(("177bc30", ctx.get_x(0), ctx.get_lr())), ctx.set_x(0, LOBJ)),
            LFN:        _lfn,
            0x0320e3e0: lambda ctx, a: (ctx.log.append(("acq", ctx.get_x(0), ctx.get_lr())), ctx.set_x(0, 1)),
            0x0320e3f0: lambda ctx, a: ctx.log.append(("rel", ctx.get_x(0), ctx.get_lr())),
            EFN:        lambda ctx, a: (ctx.log.append(("efn", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())), ctx.set_x(0, 1)),
            0x029a60a0: _29a60a0,
            0x0177aba0: lambda ctx, a: (ctx.log.append(("177aba0", ctx.get_x(0), ctx.get_lr())), ctx.set_s(0, 9.25)),
            0x01749aa0: lambda ctx, a: ctx.log.append(("1749aa0", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
            0x028cd630: lambda ctx, a: (ctx.log.append(("28cd630", ctx.get_x(0), ctx.get_lr())), ctx.set_x(0, 0x640FF00)),
            0x02b416e0: lambda ctx, a: ctx.log.append(("2b416e0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(3), ctx.get_x(4), ctx.get_lr())),
        }
        h.run_both(
            0x017493b0,
            x_in={0: SELF},
            mem_init=mem,
            check_ranges=[(X27, 0x140), (GDD0, 8), (GDF0, 8)],
            stubs=stubs,
            check_x0=True,
            label=f"envUBO_{idx}",
        )


# ============================================================================
# 14. 0x02b23f30: gsys::ModelSceneShadow::calcView
# ============================================================================
def test_02b23f30(h: Harness):
    SHAD  = HEAP_BASE + 0x0000
    CFG   = HEAP_BASE + 0x2000
    VIEW  = HEAP_BASE + 0x4000
    X22   = HEAP_BASE + 0x4500
    CAM   = HEAP_BASE + 0x5500
    PROJ  = HEAP_BASE + 0x5600
    ARR   = HEAP_BASE + 0x6000
    DST318 = HEAP_BASE + 0x8000
    X25   = HEAP_BASE + 0x8200
    X25VT = HEAP_BASE + 0x8600
    X25AR = HEAP_BASE + 0x8700
    EXTRA = HEAP_BASE + 0x8800

    FN48 = STUB_BASE + 0x0700
    FN68 = STUB_BASE + 0x0740

    G528 = h.rd_clean64(0x042e8528)
    G530 = h.rd_clean64(0x042e8530)

    for idx in range(7):
        early = (idx == 0)
        f43c  = (0x48 if idx == 2 else (0x02 if idx == 3 else 0x00))
        has25 = (idx in (1, 4, 5))
        ginit = 0 if idx == 4 else 1
        mask  = 0xF if idx in (1, 5) else 0x5
        w12   = 0 if idx == 2 else (1 if idx == 4 else 5)
        ecnt  = 3 if idx in (1, 6) else 0
        f558  = 1 if idx == 6 else 0

        mem = {
            SHAD + 8:      u64(CFG),
            SHAD + 0x43c:  u16(f43c),
            SHAD + 0x478:  u32(2),
            SHAD + 0x480:  u64(ARR),
            SHAD + 0x548:  u64(X25 if has25 else 0),
            SHAD + 0x550:  u32(0 if early else 0xFF),
            SHAD + 0x554:  u32(0x1),
            SHAD + 0x558:  u8(f558),
            SHAD + 0x559:  u8(1),
            SHAD + 0x55a:  u8(2),
            SHAD + 0x560:  u64(1),
            SHAD + 0x568:  u64(1),
            SHAD + 0x570:  bytes(range(10, 58)),
            SHAD + 0x5d0:  bytes(range(60, 124)),
            SHAD + 0x1638: i32(ecnt),
            SHAD + 0x1640: u64(EXTRA),
            SHAD + 0x1648: f32p(5.0),
            CFG + 0x4d0:   u8(1),
            CFG + 0xa10:   u8(1),
            CFG + 0x1660:  u8(0),
            CFG + 0x16c0:  u32(mask),
            CFG + 0x1800:  u8(idx % 2),
            VIEW + 8:      u8(1 if idx != 5 else 0),
            VIEW + 0x3d0:  u64(X22),
            X22 + 0x78:    u64(CAM),
            X22 + 0x90:    u8(0),
            X22 + 0x91:    u8(0xFF),
            X22 + 0xd49:   u8(0),
            CAM + 8:       bytes(range(1, 49)),
            PROJ:          bytes((100 + i) & 0xFF for i in range(0xbc)),
            X25 + 0:       u64(X25VT),
            X25 + 0x200:   u32(2),
            X25 + 0x208:   u64(X25AR),
            X25VT + 0x48:  u64(FN48),
            X25VT + 0x68:  u64(FN68),
            X25AR + 0:     f32p(3.0) + f32p(4.0) + f32p(0.0),
            X25AR + 12:    f32p(-1.0) + f32p(2.0) + f32p(-2.0),
            G528:          u8(ginit),
            G530:          u64(0x7777),
        }
        # Fill ARR[0] and ARR[1]
        for v_i in range(2):
            base_a = ARR + v_i * 0x1010
            mem[base_a + 0x238] = i32(w12)
            mem[base_a + 0x318] = u64(DST318)
        # Fill CFG + 0x1968 table
        cbase = CFG + 0x1968
        for k in range(4):
            mem[cbase + 0x40 + k * 0x20 + 0x18] = u32(0x100 + k)
        mem[cbase + 0xd8]  = u32(0x999)
        mem[cbase + 0xf8]  = f32p(0.8)
        mem[cbase + 0x118] = f32p(1.25)
        # Fill 4 clip planes
        for b in range(4):
            off = 0x1700 + b * 0x28
            mem[CFG + off] = f32p(float(b + 1)) + f32p(-2.0) + f32p(float(b)) + u32(0x50 + b)
        # Fill extra planes
        for k in range(ecnt):
            mem[EXTRA + k * 0x14] = f32p(0.5) + f32p(0.5) + f32p(0.5) + f32p(1.0) + u8(1 if k != 1 else 0)

        def _2a9fca0(ctx, a):
            ctx.log.append(("2a9fca0", ctx.rd(ctx.get_x(1), 0x30), ctx.get_lr()))
            ctx.wr(ctx.get_x(0), f32p(0.25) + f32p(-0.5) + f32p(0.75))

        def _2aa23d0(ctx, a):
            ctx.log.append(("2aa23d0", ctx.get_x(0), ctx.rd(ctx.get_x(1), 16), ctx.get_lr()))

        def _2aa2630(ctx, a):
            ctx.log.append(("2aa2630", ctx.get_x(0), ctx.rd(ctx.get_x(1), 12), ctx.get_lr()))

        stubs = {
            0x02a25050: lambda ctx, a: (ctx.log.append(("2a25050", ctx.get_x(0), ctx.get_lr())), ctx.set_x(0, CAM)),
            0x02a25090: lambda ctx, a: (ctx.log.append(("2a25090", ctx.get_x(0), ctx.get_lr())), ctx.set_x(0, PROJ)),
            0x029a6c70: lambda ctx, a: (ctx.log.append(("29a6c70", ctx.get_x(0), ctx.get_lr())), ctx.set_x(0, PROJ)),
            0x02aa11b0: lambda ctx, a: ctx.log.append(("2aa11b0", ctx.get_x(0), ctx.get_lr())),
            0x02aa11d0: lambda ctx, a: ctx.log.append(("2aa11d0", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
            0x0320e3e0: lambda ctx, a: (ctx.log.append(("acq", ctx.get_x(0), ctx.get_lr())), ctx.set_x(0, 1)),
            0x0320e3f0: lambda ctx, a: ctx.log.append(("rel", ctx.get_x(0), ctx.get_lr())),
            FN48:       lambda ctx, a: (ctx.log.append(("fn48", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())), ctx.set_x(0, 1)),
            0x01058f00: lambda ctx, a: ctx.log.append(("1058f00", ctx.get_x(0), ctx.get_x(1), ctx.get_lr())),
            FN68:       lambda ctx, a: ctx.log.append(("fn68", ctx.get_x(0), ctx.rd(ctx.get_x(1), 0x30), ctx.rd(ctx.get_x(1) + 0x60, 0x40), ctx.get_x(2), ctx.get_lr())),
            0x02aa2630: _2aa2630,
            0x02a9fca0: _2a9fca0,
            0x029a7390: lambda ctx, a: (ctx.log.append(("29a7390", ctx.rd(ctx.get_x(0), 0xbc), ctx.get_lr())), ctx.set_s(0, 0.78539816)),
            0x029a71c0: lambda ctx, a: ctx.log.append(("29a71c0", ctx.get_x(0), ctx.get_s_bits(0), ctx.get_lr())),
            0x02aa1380: lambda ctx, a: ctx.log.append(("2aa1380", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_lr())),
            0x02aa23d0: _2aa23d0,
            0x02aa1310: lambda ctx, a: ctx.log.append(("2aa1310", ctx.get_x(0), ctx.get_lr())),
        }
        h.run_both(
            0x02b23f30,
            x_in={0: SHAD, 1: VIEW},
            mem_init=mem,
            check_ranges=[(SHAD + 0x550, 0x10), (ARR, 0x2020), (DST318, 0x30), (G530, 8)],
            stubs=stubs,
            label=f"shadCalc_{idx}",
        )


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert main_nso.exists(), f"main NSO not found at {main_nso}"

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        n = lib.test_t29_count()
        pcs = [lib.test_t29_pc(i) for i in range(n)]
        expected = [
            0x02af14d0, 0x02affd70, 0x02b193c0, 0x02b1d9e0,
            0x02b1ea30, 0x02b1afb0, 0x02b25fe0, 0x010d6e30,
            0x01045ad0, 0x01da7ef0, 0x01dabc30, 0x01e13cc0,
            0x017493b0, 0x02b23f30,
        ]
        assert pcs == expected, f"Table mismatch: got {[hex(x) for x in pcs]}"

        h = Harness(main_nso, lib)
        tests = [
            ("0x02af14d0 drawView",        test_02af14d0),
            ("0x02affd70 isShadowReady",   test_02affd70),
            ("0x02b193c0 drawVfxOrPost",   test_02b193c0),
            ("0x02b1d9e0 drawShadowDepth", test_02b1d9e0),
            ("0x02b1ea30 drawEnvPost",     test_02b1ea30),
            ("0x02b1afb0 drawBatch",       test_02b1afb0),
            ("0x02b25fe0 drawShadowCast",  test_02b25fe0),
            ("0x01045ad0 setPartBit40All", test_01045ad0),
            ("0x010d6e30 syncParentVis",   test_010d6e30),
            ("0x01da7ef0 updateAction",    test_01da7ef0),
            ("0x01dabc30 tryInteract",     test_01dabc30),
            ("0x01e13cc0 tryClimbJump",    test_01e13cc0),
            ("0x017493b0 updateEnvUBO",    test_017493b0),
            ("0x02b23f30 shadowCalcView",  test_02b23f30),
        ]
        for name, fn in tests:
            before = h.passed
            fn(h)
            print(f"  [PASS] {name:28s}: {h.passed - before:3d} cases (0 ULP, 0 RAM diffs)")
        print(f"\nALL {len(expected)} PCs PASSED — {h.passed} differential cases, 0 ULP, 0 RAM diffs!")


if __name__ == "__main__":
    main()
