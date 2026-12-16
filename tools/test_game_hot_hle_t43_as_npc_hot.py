#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  1. runtime/hle/game_hot_hle_t43_as_npc_hot.c (all 50 registered PCs across Group A + B1 + B2)
  2. Cross-TU direct-call wiring verification (t41 -> t43, t35 -> t43, t34 -> t43, register())
  3. Wave I perf hook contract unit tests (W1 & W4 in t23_p1, W2 in t37 & t41)

Verifies for EVERY registered PC:
  - 0-ULP exact return registers (x0 / s0..s2)
  - 0-ULP exact guest memory writes across all mutated structs & stack arguments
  - Exact callee invocation order, target PC, and arguments
  - Strict callee-saved guest register preservation (x19..x30, q8..q15, sp)
  - 100% table coverage assertion (tested_pcs == g_game_hot_hle_t43_as_npc_hot_table PCs)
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

extern const GameHotHleEntry *game_hot_hle_t43_as_npc_hot_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t43_count(void) {
    uint32_t n = 0;
    game_hot_hle_t43_as_npc_hot_entries(&n);
    return n;
}

uint32_t test_t43_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t43_as_npc_hot_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t43_as_npc_hot_entries(&n);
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
    harness_c = tmp_dir / "harness_t43.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt43_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t43_as_npc_hot.c"),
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
    lib.test_t43_count.restype = ctypes.c_uint32
    lib.test_t43_pc.argtypes = [ctypes.c_uint32]
    lib.test_t43_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    return lib


def u8(v):  return struct.pack("<B", v & 0xFF)
def u16(v): return struct.pack("<H", v & 0xFFFF)
def u32(v): return struct.pack("<I", v & 0xFFFFFFFF)
def u64(v): return struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF)
def f32(v): return struct.pack("<f", float(v))
def f32_bits(v): return struct.unpack("<I", struct.pack("<f", float(v)))[0]
def bits_f32(u): return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]
def vec3(x, y, z): return struct.pack("<3f", float(x), float(y), float(z))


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


class StubCtx:
    def __init__(self, get_x, set_x, get_s, set_s, get_s_bits, set_s_bits,
                 get_sp, get_lr, rd, wr, log):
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
        self.state = {}


class Harness:
    def __init__(self, nso_path: Path, lib: ctypes.CDLL):
        self.lib = lib
        self.nso = Nso(str(nso_path))
        img = bytearray(self.nso.image)
        for off, rtype, sym, addend in self.nso.relocs:
            if rtype == R_AARCH64_RELATIVE:
                struct.pack_into("<Q", img, off, (MAIN_BASE + addend) & 0xFFFFFFFFFFFFFFFF)
        self.main_img_clean = bytes(img)
        self.main_img_size = (len(img) + 0xFFF) & ~0xFFF

        self.mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.mu.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
        self.mu.mem_write(RET_LR, ARM64_RET_INSN)
        for off in range(0, 0x2000, 4):
            self.mu.mem_write(STUB_BASE + off, ARM64_RET_INSN)
        self.mu.mem_map(MAIN_BASE, self.main_img_size, UC_PROT_ALL)
        self.mu.mem_write(MAIN_BASE, self.main_img_clean)
        self.mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.mu.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        self.arena = (ctypes.c_uint8 * ARENA_SIZE)()
        ctypes.memmove(ctypes.addressof(self.arena) + MAIN_BASE, self.main_img_clean, len(self.main_img_clean))
        self.passed = 0
        self.tested_pcs = set()

    def got_q(self, va):
        return struct.unpack("<Q", self.main_img_clean[va - MAIN_BASE : va - MAIN_BASE + 8])[0]

    def run_both(self, pc, x_in=None, s_in=None, s_bits_in=None, mem_init=None,
                 check_ranges=None, stubs=None, check_x0=False, check_x0_w=False,
                 check_s0=False, check_q_regs=None, label=""):
        x_in = x_in or {}
        s_in = s_in or {}
        s_bits_in = s_bits_in or {}
        mem_init = mem_init or {}
        check_ranges = check_ranges or []
        stubs = stubs or {}
        check_q_regs = check_q_regs or []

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
        uc_ctx = StubCtx(
            lambda r: self.mu.reg_read(UC_XREGS[r]),
            lambda r, v: self.mu.reg_write(UC_XREGS[r], v & 0xFFFFFFFFFFFFFFFF),
            lambda r: bits_f32(self.mu.reg_read(UC_QREGS[r]) & 0xFFFFFFFF),
            lambda r, val: self.mu.reg_write(UC_QREGS[r], f32_bits(val)),
            lambda r: self.mu.reg_read(UC_QREGS[r]) & 0xFFFFFFFF,
            lambda r, u: self.mu.reg_write(UC_QREGS[r], u & 0xFFFFFFFF),
            lambda: self.mu.reg_read(UC_ARM64_REG_SP),
            lambda: self.mu.reg_read(UC_ARM64_REG_X30),
            lambda a, sz: bytes(self.mu.mem_read(a, sz)),
            lambda a, b: self.mu.mem_write(a, b),
            uc_log,
        )

        hooks = []
        for s_addr, s_fn in stubs.items():
            self.mu.ctl_remove_cache(s_addr, s_addr + 4)
            def _make_hook(fn, sa):
                def _hook(uc, address, size, user_data):
                    lr = uc.reg_read(UC_ARM64_REG_X30)
                    if sa == pc and lr == RET_LR:
                        return
                    fn(uc_ctx, sa)
                    uc.reg_write(UC_ARM64_REG_PC, lr)
                return _hook
            hooks.append(self.mu.hook_add(UC_HOOK_CODE, _make_hook(s_fn, s_addr), begin=s_addr, end=s_addr))

        self.mu.ctl_remove_cache(pc, pc + 4)
        for r in range(9):
            self.mu.reg_write(UC_XREGS[r], x_in.get(r, 0) & 0xFFFFFFFFFFFFFFFF)
        for r in range(8):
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
            self.mu.emu_start(pc, RET_LR, timeout=5_000_000, count=250_000)
        finally:
            for hk in hooks:
                self.mu.hook_del(hk)
            for s_addr in stubs:
                self.mu.ctl_remove_cache(s_addr, s_addr + 4)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_qs = [self.mu.reg_read(UC_QREGS[r]) for r in range(4)]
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

        cpu = Cpu()
        cpu.mem = base_ptr
        cpu.sp = sp_init
        for r in range(9):
            cpu.x[r] = x_in.get(r, 0) & 0xFFFFFFFFFFFFFFFF
        for r in range(8):
            if r in s_bits_in:
                b = struct.pack("<I", s_bits_in[r] & 0xFFFFFFFF)
                for j in range(4): cpu.v[r].b[j] = b[j]
            elif r in s_in:
                b = f32(s_in[r])
                for j in range(4): cpu.v[r].b[j] = b[j]
        for idx, val in enumerate(callee_x_sentinels):
            cpu.x[19 + idx] = val
        for idx, val in enumerate(callee_v_sentinels):
            b = val.to_bytes(16, "little")
            for j in range(16): cpu.v[8 + idx].b[j] = b[j]

        c_log = []
        c_ctx = StubCtx(
            lambda r: int(cpu.x[r]),
            lambda r, v: setattr(cpu.x, str(r), v & 0xFFFFFFFFFFFFFFFF) if False else cpu.x.__setitem__(r, v & 0xFFFFFFFFFFFFFFFF),
            lambda r: bits_f32(struct.unpack("<I", bytes(cpu.v[r].b[:4]))[0]),
            lambda r, val: [cpu.v[r].b.__setitem__(j, (f32(val) + b"\x00" * 12)[j]) for j in range(16)],
            lambda r: struct.unpack("<I", bytes(cpu.v[r].b[:4]))[0],
            lambda r, u: [cpu.v[r].b.__setitem__(j, (u32(u) + b"\x00" * 12)[j]) for j in range(16)],
            lambda: int(cpu.sp),
            lambda: int(cpu.x[30]),
            lambda a, sz: ctypes.string_at(base_ptr + a, sz),
            lambda a, b: ctypes.memmove(base_ptr + a, b, len(b)),
            c_log,
        )

        @GUEST_CALL_CB
        def on_guest_call(cpu_p, target):
            fn = stubs.get(int(target))
            if fn is None:
                raise RuntimeError(f"[{label}] Unexpected guest_call to {hex(int(target))}")
            fn(c_ctx, int(target))

        self.lib.test_set_guest_callback(on_guest_call)
        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"PC {hex(pc)} not found in t43 table"

        c_x0 = int(cpu.x[0])
        c_qs = [int.from_bytes(bytes(cpu.v[r].b), "little") for r in range(4)]
        c_sp = int(cpu.sp)
        c_mem = {a: ctypes.string_at(base_ptr + a, sz) for a, sz in check_ranges}

        for addr, orig in main_patches:
            ctypes.memmove(base_ptr + addr, orig, len(orig))

        # ---- 3. 0-ULP Bit-Exact Comparison ----
        assert c_sp == uc_sp == sp_init, f"[{label}] SP mismatch: c={hex(c_sp)} uc={hex(uc_sp)}"
        for idx, val in enumerate(callee_x_sentinels):
            assert int(cpu.x[19 + idx]) == val, f"[{label}] Clobbered x{19+idx}: {hex(cpu.x[19+idx])}"
        for idx, val in enumerate(callee_v_sentinels):
            got_v = int.from_bytes(bytes(cpu.v[8 + idx].b), "little")
            assert got_v == val, f"[{label}] Clobbered q{8+idx}: {hex(got_v)}"
        assert c_log == uc_log, f"[{label}] Call log mismatch:\n  C : {c_log}\n  UC: {uc_log}"
        if check_x0:
            assert c_x0 == uc_x0, f"[{label}] x0 mismatch: C={hex(c_x0)} UC={hex(uc_x0)}"
        if check_x0_w:
            assert (c_x0 & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), (
                f"[{label}] w0 mismatch: C={hex(c_x0 & 0xFFFFFFFF)} UC={hex(uc_x0 & 0xFFFFFFFF)}"
            )
        if check_s0:
            assert (c_qs[0] & 0xFFFFFFFF) == (uc_qs[0] & 0xFFFFFFFF), (
                f"[{label}] s0 mismatch: C={hex(c_qs[0] & 0xFFFFFFFF)} UC={hex(uc_qs[0] & 0xFFFFFFFF)}"
            )
        for r in check_q_regs:
            assert c_qs[r] == uc_qs[r], f"[{label}] q{r} mismatch: C={hex(c_qs[r])} UC={hex(uc_qs[r])}"
        for a, sz in check_ranges:
            if c_mem[a] != uc_mem[a]:
                for off in range(sz):
                    if c_mem[a][off] != uc_mem[a][off]:
                        raise AssertionError(
                            f"[{label}] RAM mismatch at {hex(a)}+{hex(off)}: "
                            f"C={c_mem[a][off:off+16].hex()} UC={uc_mem[a][off:off+16].hex()}"
                        )
        self.passed += 1
        self.tested_pcs.add(pc)


# ============================================================================
# Group A — ASController Core Engine Callees & Leaves (30 PCs)
# ============================================================================

def test_group_a_leaves(h: Harness):
    B = HEAP_BASE + 0x10000

    # A.13: 0x02f38880 (ASNodeCtx::getChildCtx)
    ctx_va, lay_va, arr_va = B + 0x000, B + 0x200, B + 0x1000
    ch_ctxs = [B + 0x1400 + i * 0x100 for i in range(4)]
    for slot in [0, 1, 2, 3, 4, 0xFFFFFFFF]:
        mem = {lay_va + 0x78: u32(0xCAFE0000 + (slot & 0xFF))}
        for i in range(4):
            mem[ctx_va + 0x28 + i * 8] = u64(ch_ctxs[i])
        h.run_both(0x02F38880, x_in={0: ctx_va, 1: lay_va, 2: slot}, mem_init=mem,
                   check_ranges=[(ch_ctxs[i] + 0x78, 8) for i in range(4)], check_x0=True,
                   label=f"8880_s{slot:#x}")

    # A.14: 0x02f24480 (ASLayer::getClipState)
    for cap, idx in [(4, 0), (4, 3), (4, 4), (0, 1)]:
        mem = {lay_va + 0x58: u32(cap), lay_va + 0x60: u64(arr_va)}
        h.run_both(0x02F24480, x_in={0: lay_va, 1: idx}, mem_init=mem, check_x0=True,
                   label=f"4480_cap{cap}_i{idx}")

    # A.15 & A.16: 0x02f23620 (evalIntParam) & 0x02f24560 (evalBoolParam)
    res_va, bb_va, r_vt, b_vt, val_va, node_va, out_va = (
        B + 0x2000, B + 0x2100, B + 0x2200, B + 0x2400, B + 0x2600, B + 0x2700, B + 0x2800
    )
    V_R128, V_B168, V_B128, V_B138 = STUB_BASE + 0x100, STUB_BASE + 0x108, STUB_BASE + 0x110, STUB_BASE + 0x118
    for pc, v_get, tag in [(0x02F23620, V_B128, "3620"), (0x02F24560, V_B138, "4560")]:
        for raw_val, raw_tag, out_p in [(0, 0xFFFFFFFF, 0), (42, 0xFFFFFFFF, out_va), (7, 0x0003, 0), (7, 0x0003, out_va)]:
            mem = {
                lay_va + 0x18: u64(res_va), lay_va + 0x20: u64(bb_va),
                res_va: u64(r_vt), bb_va: u64(b_vt),
                r_vt + 0x128: u64(V_R128), b_vt + 0x168: u64(V_B168),
                b_vt + 0x128: u64(V_B128), b_vt + 0x138: u64(V_B138),
                val_va: u32(raw_val) + u32(raw_tag),
                node_va + 0x10: u64(B + 0x2900),
            }
            stubs = {
                V_R128: lambda ctx, a: (ctx.log.append(("r128", ctx.get_x(1), ctx.get_x(2))), ctx.set_x(0, 9)),
                V_B168: lambda ctx, a: (ctx.log.append(("b168", ctx.get_x(1))), ctx.set_x(0, 0x123456789ABCDEF0)),
                V_B128: lambda ctx, a: (ctx.log.append(("b128", ctx.get_x(1))), ctx.set_x(0, 0x55)),
                V_B138: lambda ctx, a: (ctx.log.append(("b138", ctx.get_x(1))), ctx.set_x(0, 1)),
            }
            h.run_both(pc, x_in={0: lay_va, 1: val_va, 2: node_va, 3: out_p}, mem_init=mem,
                       check_ranges=[(out_va, 8)], stubs=stubs, check_x0=True,
                       label=f"{tag}_v{raw_val}_t{raw_tag:#x}_o{int(out_p!=0)}")

    # A.17, A.18, A.23, A.24: 0x02f37ed0, 0x02f2de90, 0x02f2de00, 0x02f2de30
    ntbl_va = B + 0x3000
    hdr_va  = B + 0x3400
    mem_res = {
        res_va + 0x08: u64(hdr_va), res_va + 0x18: u64(ntbl_va),
        node_va + 0x10: u64(res_va), node_va + 0x0A: u16(2),
        ntbl_va + 0 * 0x24 + 4: u32(0),      # node 0: no tags
        ntbl_va + 2 * 0x24 + 4: u32(0x100),  # node 2: tags at hdr+0x100
        hdr_va + 0x24: u32(0x200),           # string pool at hdr+0x200
        hdr_va + 0x100: u32(2) + u32(0x10) + u32(0x30),
    }
    h.run_both(0x02F2DE90, x_in={0: res_va, 1: 2}, mem_init=mem_res, check_x0=True, label="de90_n2")
    h.run_both(0x02F37ED0, x_in={0: node_va}, mem_init=mem_res, check_x0=True, label="7ed0_n2")
    for nid in [0, 2]:
        h.run_both(0x02F2DE00, x_in={0: res_va, 1: nid}, mem_init=mem_res, check_x0=True, label=f"de00_n{nid}")
        for idx in [0, 1, 2]:
            h.run_both(0x02F2DE30, x_in={0: res_va, 1: nid, 2: idx}, mem_init=mem_res, check_x0=True,
                       label=f"de30_n{nid}_i{idx}")

    # A.19: 0x02f2a7e0 (ASClipState::getNormFrame)
    clip_va = B + 0x3800
    for use_alt, f04, f14, f20, f24, f28 in [
        (0, 15.0, 30.0, 0.0, 10.0, 20.0),
        (1, 15.0, 30.0, 5.0, 15.0, 25.0),
        (1, 15.0, 30.0, 5.0, 15.0, -1.0),
        (0, 5.0,  5.0,  5.0, 5.0,  -1.0),  # den == 0
        (0, 5.0,  2.0,  5.0, 5.0,  -1.0),  # den < 0
    ]:
        mem = {
            clip_va + 0x04: f32(f04), clip_va + 0x14: f32(f14),
            clip_va + 0x20: f32(f20), clip_va + 0x24: f32(f24), clip_va + 0x28: f32(f28),
        }
        h.run_both(0x02F2A7E0, x_in={0: clip_va, 1: use_alt}, mem_init=mem, check_s0=True,
                   label=f"a7e0_a{use_alt}_{f14}_{f20}_{f28}")

    # A.20: 0x02f38490 (ASNode::shouldEmitEvents)
    for fc, f100, f104, f108, fl7a in [
        (1, 0, 0, 0, 8), (0, 1, 0, 0, 8), (0, 0, 1, 0, 8), (0, 0, 0, 1, 8),
        (0, 0, 0, 0, 8), (0, 0, 0, 0, 0),
    ]:
        mem = {
            lay_va + 0xFC: u32(fc), lay_va + 0x100: u32(f100),
            lay_va + 0x104: u32(f104), lay_va + 0x108: u32(f108),
            ctx_va + 0x7A: u16(fl7a),
        }
        h.run_both(0x02F38490, x_in={0: node_va, 1: ctx_va, 2: lay_va}, mem_init=mem,
                   check_x0=True, label=f"8490_{fc}{f100}{f104}{f108}_{fl7a}")

    # A.21 & A.22: 0x02f26620 (ASBlendTimer::start) & 0x02f26690 (ASBlendTimer::step)
    tmr_va = B + 0x3900
    for dur in [-1.0, 0.0, 0.005, 0.01, 0.5, 2.0]:
        h.run_both(0x02F26620, x_in={0: tmr_va}, s_in={0: dur}, mem_init={tmr_va: b"\xAA" * 0x18},
                   check_ranges=[(tmr_va, 0x18)], label=f"6620_d{dur}")
    for c0c, c00, inv, b11, dt in [
        (1.0, 0.5, 0.2, 0, 0.1),    # already done
        (0.0, 0.9, 1.0, 0, 0.2),    # finishes (>= 1.0)
        (0.0, 0.1, 1.0, 0, 0.2),    # smooth < 0.5
        (0.0, 0.4, 1.0, 0, 0.3),    # smooth >= 0.5
        (0.0, 0.2, 1.0, 1, 0.3),    # linear (b11 != 0)
    ]:
        mem = {tmr_va: f32(c00) + f32(0.0) + f32(inv) + f32(c0c) + u8(1) + u8(b11)}
        h.run_both(0x02F26690, x_in={0: tmr_va}, s_in={0: dt}, mem_init=mem,
                   check_ranges=[(tmr_va, 0x18)], label=f"6690_{c0c}_{c00}_{b11}_{dt}")

    # A.25: 0x02f2b530 (ASLayerEvent::notifyBlendDone)
    ev_va, ev_obj, ev_vt = B + 0x3A00, B + 0x3B00, B + 0x3C00
    V_EV30 = STUB_BASE + 0x130
    for obj, w1, w2 in [(0, 1, 0), (ev_obj, 0, 0), (ev_obj, 1, 1), (ev_obj, 1, 0)]:
        mem = {ev_va + 0x18: u64(obj), ev_obj: u64(ev_vt), ev_vt + 0x30: u64(V_EV30)}
        stubs = {V_EV30: lambda ctx, a: ctx.log.append(("ev30", ctx.get_x(0), ctx.get_x(1)))}
        h.run_both(0x02F2B530, x_in={0: ev_va, 1: w1, 2: w2}, mem_init=mem,
                   check_ranges=[(ev_va + 0x20, 8)], stubs=stubs, label=f"b530_o{int(obj!=0)}_{w1}_{w2}")

    # A.26..A.29: 0x02f38730, 0x02f38760, 0x02f38770, 0x02f38780
    V_C0 = STUB_BASE + 0x138
    mem_th = {node_va: u64(r_vt), r_vt + 0xC0: u64(V_C0)}
    h.run_both(0x02F38730, x_in={0: node_va, 1: B + 0x10, 2: B + 0x20}, mem_init=mem_th,
               stubs={V_C0: lambda ctx, a: ctx.log.append(("c0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))},
               label="8730_thunk")
    h.run_both(0x02F38760, x_in={0: node_va}, label="8760_nop")
    h.run_both(0x02F38770, x_in={0: node_va}, label="8770_nop")
    h.run_both(0x02F38780, x_in={0: node_va}, check_x0=True, label="8780_neg1")


def test_group_a_core(h: Harness):
    B = HEAP_BASE + 0x20000

    # A.12: 0x02f38790 (ASNodeCtx::reset)
    ctx_va, src_va = B + 0x000, B + 0x200
    for s_ptr, s_fl in [(0, 0), (src_va, 0), (src_va, 8), (src_va, 0x80), (src_va, 0x88)]:
        mem = {ctx_va: b"\xEE" * 0x98, src_va + 0x7A: u16(s_fl)}
        h.run_both(0x02F38790, x_in={0: ctx_va, 1: B + 0x300, 2: s_ptr}, mem_init=mem,
                   check_ranges=[(ctx_va, 0x98)], label=f"8790_s{int(s_ptr!=0)}_f{s_fl:#x}")

    # A.11: 0x02f34b80 (ASNode::deactivateTree)
    nd, cctx, lay, nctx, ch0, ch3 = B + 0x1000, B + 0x1100, B + 0x1200, B + 0x1300, B + 0x1400, B + 0x1500
    vt = B + 0x1600
    V_B0 = STUB_BASE + 0x140
    mem = {
        nd: u64(vt), vt + 0xB0: u64(V_B0), cctx + 8: u64(lay),
        nctx + 0x00: u64(ch0), nctx + 0x18: u64(ch3),
    }
    stubs = {
        V_B0: lambda ctx, a: ctx.log.append(("b0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
        0x02F38880: lambda ctx, a: (ctx.log.append(("8880", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
                                    ctx.set_x(0, B + 0x1800 + ctx.get_x(2) * 0x100)),
        0x02F34B80: lambda ctx, a: ctx.log.append(("4b80", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
        0x02F38790: lambda ctx, a: ctx.log.append(("8790", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
    }
    h.run_both(0x02F34B80, x_in={0: nd, 1: cctx, 2: nctx}, mem_init=mem, stubs=stubs, label="4b80_slots03")

    # A.10: 0x02f37c50 (ASNode::collectTags)
    res_va, hdr_va, arr_va, buf_va = B + 0x2000, B + 0x2080, B + 0x2100, B + 0x2200
    s_tag0, s_tag1, s_tag2 = B + 0x2300, B + 0x2320, B + 0x2340
    for lbl, nid, cnt, cur, cap in [
        ("skip_root", 2, 2, 0, 8),
        ("zero_tags", 5, 0, 0, 8),
        ("add_and_dedup", 5, 3, 1, 8),
        ("overflow", 5, 2, 1, 1),
    ]:
        mem = {
            nd + 0x10: u64(res_va), nd + 0x0A: u16(nid),
            res_va + 0x08: u64(hdr_va), res_va + 0x38: u32(5),
            hdr_va + 0x10: u32(1),  # w8=4 > w9=1; nid==2 triggers early skip!
            arr_va + 0: u32(cur), arr_va + 4: u32(cap), arr_va + 8: u64(buf_va),
            buf_va + 0: u64(s_tag0),
            s_tag0: b"walk\x00", s_tag1: b"walk\x00", s_tag2: b"run\x00",
        }
        tag_ptrs = [s_tag0, s_tag1, s_tag2]
        stubs = {
            0x02F2DE00: lambda ctx, a, cn=cnt: (ctx.log.append(("de00", ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, cn)),
            0x02F2DE30: lambda ctx, a, cn=cnt: ctx.set_x(0, tag_ptrs[ctx.get_x(2)] if ctx.get_x(2) < cn else 0),
            0x010019C0: lambda ctx, a: None,
            0x02990780: lambda ctx, a: ctx.log.append(("0780",)),
            0x0298D320: lambda ctx, a: ctx.log.append(("d320",)),
            0x029905B0: lambda ctx, a: ctx.log.append(("05b0",)),
        }
        h.run_both(0x02F37C50, x_in={0: nd, 1: arr_va}, mem_init=mem,
                   check_ranges=[(arr_va, 16), (buf_va, 32)], stubs=stubs, label=f"7c50_{lbl}")

    # A.8: 0x02f32f50 (ASPrevResult::copyFromResult)
    prev_va, res_s = B + 0x3000, B + 0x3100
    d0, d1, d2 = B + 0x3200, B + 0x3300, B + 0x3400
    s0, s1, s2 = B + 0x3500, B + 0x3700, B + 0x3900
    scx, snode = B + 0x3B00, B + 0x3C00
    for n0, n1, n2 in [(0, 0, 0), (2, 1, 2)]:
        mem = {
            prev_va + 0x00: u32(4), prev_va + 0x08: u64(d0),
            prev_va + 0x18: u32(4), prev_va + 0x20: u64(d1),
            prev_va + 0x30: u32(4), prev_va + 0x38: u64(d2),
            res_s + 0x08: u32(4), res_s + 0x10: u64(s0), res_s + 0x18: u32(n0),
            res_s + 0x20: u32(4), res_s + 0x28: u64(s1), res_s + 0x30: u32(n1),
            res_s + 0x38: u32(4), res_s + 0x40: u64(s2), res_s + 0x48: u32(n2),
            scx + 0x70: u64(snode), snode + 0x10: u64(0xCAFEBABE12345678),
        }
        for i in range(3):
            mem[s0 + i * 0x30] = u64(0x100 + i) + u32(0x200 + i) + u32(0) + u64(scx) + u64(0) + u32(0) + u16(0) + u16(0x70 + i)
            mem[s1 + i * 0x28] = u64(0x300 + i) + u32(0x400 + i) + u32(0) + u64(scx)
            mem[s2 + i * 0x28] = u64(0x500 + i) + u32(0x600 + i) + u32(0) + u64(scx)
        h.run_both(0x02F32F50, x_in={0: prev_va, 1: res_s}, mem_init=mem,
                   check_ranges=[(prev_va, 0x48), (d0, 0x60), (d1, 0x48), (d2, 0x48)],
                   label=f"2f50_{n0}_{n1}_{n2}")

    # A.7: 0x02f25630 (ASRootMotion::accumulate)
    rm_va, p30_va, r_va, prev2, ev_a, p_arr = B + 0x4000, B + 0x4200, B + 0x4400, B + 0x4600, B + 0x4800, B + 0x4A00
    scx0, scx1 = B + 0x4B00, B + 0x4C00
    for lbl, cnt, fl0, fl1, cf1 in [
        ("empty", 0, 0, 0, 0),
        ("zero_w", 1, 0, 0, 0),
        ("normal_bit3_0", 2, 3, 3, 8),
        ("normal_bit3_1", 2, 0xB, 3, 0),
    ]:
        mem = {
            r_va + 0x08: u32(4), r_va + 0x10: u64(ev_a), r_va + 0x18: u32(cnt),
            prev2 + 0x00: u32(4), prev2 + 0x08: u64(p_arr), prev2 + 0x10: u32(1),
            p_arr + 0x18: u16(0x42),
            scx0 + 0x7A: u16(0), scx1 + 0x7A: u16(cf1),
            ev_a + 0x00 + 0x10: u64(scx0), ev_a + 0x00 + 0x1C: f32(0.6), ev_a + 0x00 + 0x24: u16(fl0) + u16(0x42) + u16(0xFFFF),
            ev_a + 0x30 + 0x10: u64(scx1), ev_a + 0x30 + 0x1C: f32(0.4), ev_a + 0x30 + 0x24: u16(fl1) + u16(0x99) + u16(0xFFFF),
        }
        def _5930(ctx, a):
            ctx.log.append(("5930", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3),
                            ctx.get_x(6) & 0xFFFF, ctx.get_s_bits(0), ctx.get_s_bits(1)))
            ctx.wr(ctx.get_x(4), vec3(1.0, 2.0, 3.0))
            ctx.wr(ctx.get_x(5), vec3(0.25, -0.5, 0.75))
        h.run_both(0x02F25630, x_in={0: rm_va, 1: p30_va, 2: r_va, 3: prev2}, mem_init=mem,
                   check_ranges=[(rm_va, 0x28)], stubs={0x02F25930: _5930},
                   label=f"5630_{lbl}")

    # A.6: 0x02f246a0 (ASClipList::collectFromResult — pure leaf!)
    cl_va, dst_r = B + 0x5000, B + 0x7000
    skl_arr, vis_arr, mat_arr = B + 0x7100, B + 0x7300, B + 0x7500
    p_skl_ptrs, p_vis_ptrs, p_mat_ptrs = B + 0x7700, B + 0x7780, B + 0x7800
    n_skl0, n_skl1, n_vis0, n_mat0 = B + 0x7900, B + 0x7940, B + 0x7980, B + 0x79C0
    mem = {
        cl_va + 0x00: u32(0) + u32(4) + u64(p_skl_ptrs) + u64(n_skl0),
        cl_va + 0x1420: u32(0) + u32(4) + u64(p_vis_ptrs) + u64(n_vis0),
        cl_va + 0x1840: u32(0) + u32(4) + u64(p_mat_ptrs) + u64(n_mat0),
        cl_va + 0x1C60: u16(10),
        n_skl0: u64(n_skl1), n_skl1: u64(0), n_vis0: u64(0), n_mat0: u64(0),
        dst_r + 0x08: u32(4), dst_r + 0x10: u64(skl_arr), dst_r + 0x18: u32(2),
        dst_r + 0x20: u32(4), dst_r + 0x28: u64(vis_arr), dst_r + 0x30: u32(1),
        dst_r + 0x38: u32(4), dst_r + 0x40: u64(mat_arr), dst_r + 0x48: u32(1),
        scx0 + 0x7A: u16(8), scx1 + 0x7A: u16(0),
        # skl[0] has flag 0x40 (links to skl[1]!), skl[1] clears prev_node
        skl_arr + 0x04: f32(1.5), skl_arr + 0x10: u64(scx0), skl_arr + 0x18: u16(7),
        skl_arr + 0x1C: f32(0.8), skl_arr + 0x24: u16(0x70), skl_arr + 0x28: u16(3),
        skl_arr + 0x34: f32(2.5), skl_arr + 0x40: u64(scx1), skl_arr + 0x48: u16(9),
        skl_arr + 0x4C: f32(0.2), skl_arr + 0x54: u16(0x10), skl_arr + 0x58: u16(4),
        vis_arr + 0x04: f32(3.0), vis_arr + 0x18: u32(2), vis_arr + 0x1C: u16(11),
        mat_arr + 0x04: f32(4.0), mat_arr + 0x18: u16(12), mat_arr + 0x1C: f32(0.5),
    }
    h.run_both(0x02F246A0, x_in={0: cl_va, 1: dst_r, 2: 3}, mem_init=mem,
               check_ranges=[(cl_va, 0x20), (cl_va + 0x1420, 0x20), (cl_va + 0x1840, 0x20),
                             (cl_va + 0x1C60, 4), (n_skl0, 0xE0), (p_skl_ptrs, 16)],
               label="46a0_skl_vis_mat")

    # A.9: 0x02f236a0 (ASLayer::updateBlend)
    l_va, r_va2, p90_va, p70_va, nd_va, vt70 = B + 0x7B00, B + 0x7C00, B + 0x7D00, B + 0x7E00, B + 0x7F00, B + 0x7F80
    V_78 = STUB_BASE + 0x150
    for lbl, b25, b24, slot_v, n_a0, f4c, fa8, f88, v78_f in [
        ("ev25_node", 1, 1, 0, 1, 0.2, 0.5, 1.0, 1.5),
        ("ev25_neg",  1, 0, -1, 0, 0.0, 0.75, 0.5, 0.0),
        ("no_ev25",   0, 1, 0, 2, 0.4, 0.9, 1.0, 0.0),
        ("zero_dur",  0, 0, 0, 0, 0.0, 0.0, 0.5, 0.0),
    ]:
        mem = {
            l_va + 0x18: u64(B + 0x7A00), l_va + 0x70: u64(p70_va),
            l_va + 0x88: f32(f88), l_va + 0x90: u64(p90_va), l_va + 0xA8: f32(fa8),
            p90_va + 0x24: u8(b24), p90_va + 0x25: u8(b25),
            p70_va + 0x00: u64(nd_va), p70_va + 0x5A: u16(slot_v & 0xFFFF),
            nd_va: u64(vt70), vt70 + 0x78: u64(V_78),
            r_va2 + 0x4C: f32(f4c), r_va2 + 0xA0: u32(n_a0), r_va2 + 0xB0: u32(0),
        }
        def _v78(ctx, a, rf=v78_f):
            stk = ctx.rd(ctx.get_x(1), 16)
            ctx.log.append(("v78", ctx.get_x(0), stk, ctx.get_x(2), ctx.get_s_bits(0)))
            ctx.set_x(0, f32_bits(rf))
        stubs = {
            0x02F38880: lambda ctx, a: (ctx.log.append(("8880", ctx.get_x(2))), ctx.set_x(0, B + 0x7A80)),
            V_78: _v78,
            0x02F26620: lambda ctx, a: ctx.log.append(("6620", ctx.get_x(0), ctx.get_s_bits(0))),
            0x02F26690: lambda ctx, a: ctx.log.append(("6690", ctx.get_x(0), ctx.get_s_bits(0))),
            0x02F2B530: lambda ctx, a: ctx.log.append(("b530", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF)),
        }
        h.run_both(0x02F236A0, x_in={0: l_va, 1: r_va2}, s_in={0: 0.25}, mem_init=mem,
                   check_ranges=[(p90_va + 0x24, 4), (r_va2 + 0xB0, 4)],
                   stubs=stubs, label=f"36a0_{lbl}")

    # A.1: 0x02f3e380 (ASStateNode::update)
    st_nd, st_vt, cc_va, nctx2, ch_nd, next_nd = B + 0x8000, B + 0x8100, B + 0x8200, B + 0x8300, B + 0x8400, B + 0x8500
    V_88 = STUB_BASE + 0x160
    for slot_val, ret_c7d0 in [(-1, 0), (0, 0), (2, next_nd)]:
        mem = {
            st_nd: u64(st_vt), st_vt + 0x88: u64(V_88),
            cc_va + 8: u64(lay), lay + 0xA4: f32(0.75),
            nctx2 + 0x5A: u16(slot_val & 0xFFFF),
            nctx2 + 0x00: u64(ch_nd), nctx2 + 0x10: u64(ch_nd),
            nctx2 + 0x90: u64(ch_nd if slot_val == 0 else 0),
            ch_nd + 0x10: u64(res_va), ch_nd + 0x0A: u16(7),
            next_nd + 0x0A: u16(11),
        }
        stubs = {
            0x02F34220: lambda ctx, a: ctx.log.append(("4220", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3) & 0xFFFFFFFF, ctx.get_x(4))),
            0x02F38880: lambda ctx, a: (ctx.log.append(("8880", ctx.get_x(2))), ctx.set_x(0, B + 0x8700)),
            0x02F2C7D0: lambda ctx, a, r=ret_c7d0: (ctx.log.append(("c7d0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(4) & 0xFFFFFFFF)), ctx.set_x(0, r)),
            0x02F35F90: lambda ctx, a: ctx.log.append(("5f90", ctx.get_x(3) & 0xFFFFFFFF, ctx.get_x(4) & 0xFFFFFFFF, ctx.get_s_bits(0))),
            V_88: lambda ctx, a: ctx.log.append(("v88", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
        }
        h.run_both(0x02F3E380, x_in={0: st_nd, 1: cc_va, 2: nctx2}, mem_init=mem,
                   check_ranges=[(nctx2 + 0x54, 4)], stubs=stubs, label=f"e380_s{slot_val}_{int(ret_c7d0!=0)}")

    # A.2: 0x02f37800 (ASBlendNode::updateWeights)
    bn_ctx = B + 0x9000
    ch_nds = [B + 0x9200 + i * 0x40 for i in range(4)]
    ch_ctxs = [B + 0x9400 + i * 0x100 for i in range(4)]
    V_B88 = STUB_BASE + 0x168
    for mask_slots, fl7a, f84s in [
        (0b0000, 0, [0.0, 0.0, 0.0, 0.0]),
        (0b0101, 8, [0.6, 0.0, 0.4, 0.0]),
        (0b1111, 0, [-1.0, 0.8, 0.2, 0.5]),
    ]:
        mem = {
            cc_va + 8: u64(lay),
            bn_ctx + 0x54: f32(0.5), bn_ctx + 0x7A: u16(fl7a),
        }
        for i in range(4):
            mem[bn_ctx + i * 8] = u64(ch_nds[i] if (mask_slots & (1 << i)) else 0)
            mem[ch_nds[i]] = u64(st_vt)
            mem[ch_ctxs[i] + 0x48] = f32(0.25 * (i + 1))
            mem[ch_ctxs[i] + 0x84] = f32(f84s[i])
            mem[ch_ctxs[i] + 0x7A] = u16(1)
        mem[st_vt + 0x88] = u64(V_B88)
        stubs = {
            0x02F38880: lambda ctx, a: ctx.set_x(0, ch_ctxs[ctx.get_x(2)]),
            V_B88: lambda ctx, a: ctx.log.append(("v88", ctx.get_x(0), ctx.get_x(2))),
        }
        h.run_both(0x02F37800, x_in={0: st_nd, 1: cc_va, 2: bn_ctx}, mem_init=mem,
                   check_ranges=[(bn_ctx + 0x80, 12)] + [(ch_ctxs[i], 0x90) for i in range(4)],
                   stubs=stubs, label=f"7800_m{mask_slots:#x}_f{fl7a}")

    # A.3: 0x02f35f90 (ASStateNode::switchChildWeights — smoothstep, linear, 2-child blend, w26&1)
    sw_nd, sw_ctx, sw_cc = B + 0xA000, B + 0xA100, B + 0xA200
    sw_ch = [B + 0xA400 + i * 0x40 for i in range(4)]
    sw_cx = [B + 0xA600 + i * 0x100 for i in range(4)]
    sw_vt, sw_res_arr = B + 0xAC00, B + 0xAD80
    V_SW78, V_SWB8, V_SWC8 = STUB_BASE + 0x170, STUB_BASE + 0x174, STUB_BASE + 0x17C
    for lbl, w27, w22, w5, w6, s0_in, fl7a, dur0, lin_mode in [
        ("same_slot_smooth", 10, -1, 0, 0, 0.0, 0, 2.0, 0),
        ("switch_new_linear", 20, -1, 0, 0, 0.0, 0, 4.0, 1),
        ("dual_blend", 10, 30, 1, 0, 0.35, 0, 2.0, 0),
        ("flag8_fade_match", 10, -1, 1, 1, 0.0, 8, 0.5, 0),
        ("instant_flag10", 20, -1, 0, 0, 0.0, 0x10, 2.0, 0),
    ]:
        mem = {
            sw_nd: u64(sw_vt), sw_nd + 0x10: u64(res_va),
            res_va + 0x38: u32(4), res_va + 0x40: u64(sw_res_arr),
            sw_res_arr: u64(B + 0xAE00) + u64(B + 0xAE40) + u64(B + 0xAE80) + u64(B + 0xAEC0),
            sw_cc + 0: u64(B + 0xAD00), sw_cc + 8: u64(lay), sw_cc + 0x10: f32(0.5),
            lay + 0xA0: f32(1.0), lay + 0xA8: f32(1.0),
            sw_ctx + 0x00: u64(sw_ch[0]), sw_ctx + 0x08: u64(sw_ch[1]),
            sw_ctx + 0x20: u16(10) + u16(15) + u16(0xFFFF) + u16(0xFFFF),
            sw_ctx + 0x5A: u16(0), sw_ctx + 0x7A: u16(fl7a),
            sw_ctx + 0x80: f32(-1.0), sw_ctx + 0x84: f32(0.25),
            sw_vt + 0x78: u64(V_SW78), sw_vt + 0xB8: u64(V_SWB8), sw_vt + 0xC8: u64(V_SWC8),
        }
        for i in range(4):
            mem[sw_ctx + 0x28 + i * 8] = u64(sw_cx[i])
            mem[sw_ch[i]] = u64(sw_vt)
            mem[sw_cx[i] + 0x48] = f32(1.0 if i == 0 else 0.0)
            mem[sw_cx[i] + 0x4C] = f32(0.8 if i == 0 else 0.2)
            mem[sw_cx[i] + 0x50] = f32(0.0)
            mem[sw_cx[i] + 0x7A] = u16(8 if (lbl == "flag8_fade_match" and i == 0) else 0)
        def _4cb0(ctx, a):
            slot = ctx.get_x(5) & 0xFFFFFFFF
            cid  = ctx.get_x(4) & 0xFFFF
            ctx.log.append(("4cb0", ctx.get_x(3), cid, slot))
            ctx.wr(sw_ctx + slot * 8, u64(sw_ch[slot]))
            ctx.wr(sw_ctx + 0x20 + slot * 2, u16(cid))
            ctx.set_x(0, sw_cx[slot])
        def _sw78(ctx, a, d=dur0, lm=lin_mode):
            stk = ctx.rd(ctx.get_x(1), 16)
            ctx.log.append(("sw78", ctx.get_x(0), stk, ctx.get_x(2), ctx.get_s_bits(0)))
            ctx.set_x(0, f32_bits(d) | (lm << 32))
        def _swb8(ctx, a):
            ctx.log.append(("swb8", ctx.rd(ctx.get_x(3), 8)))
            ctx.wr(ctx.get_x(3), f32(0.2) + f32(0.5))
        stubs = {
            0x02F38880: lambda ctx, a: ctx.set_x(0, sw_cx[ctx.get_x(2)]),
            0x02F34CB0: _4cb0,
            0x02F34B80: lambda ctx, a: ctx.log.append(("4b80", ctx.get_x(0), ctx.get_x(2))),
            0x02F38790: lambda ctx, a: ctx.log.append(("8790", ctx.get_x(0))),
            V_SW78: _sw78,
            V_SWB8: _swb8,
            V_SWC8: lambda ctx, a: (ctx.log.append(("swc8", ctx.get_x(1) & 0xFFFFFFFF)), ctx.set_x(0, 1)),
        }
        h.run_both(0x02F35F90, x_in={0: sw_nd, 1: sw_cc, 2: sw_ctx, 3: w27, 4: w22 & 0xFFFFFFFF, 5: w5, 6: w6},
                   s_in={0: s0_in}, mem_init=mem,
                   check_ranges=[(sw_ctx, 0x80)] + [(sw_cx[i], 0x80) for i in range(4)],
                   stubs=stubs, label=f"5f90_{lbl}")

    # A.4: 0x02f40ea0 (ASClipNode::evalClip)
    cn_nd, cn_data, cn_cc, cn_ctx, cn_clip, cn_res, cn_lay = (
        B + 0xB000, B + 0xB100, B + 0xB200, B + 0xB300, B + 0xB400, B + 0xB500, B + 0xB600
    )
    cn_bld, cn_bvt = B + 0xB780, B + 0xB800
    V_B20 = STUB_BASE + 0x178
    for lbl, cidx, cfl, f28, r_bool, r_int2, b58, b_b0, emit_ev in [
        ("neg_clip", -1, 0, 0.0, 0, 0, 0, 0, 0),
        ("normal_eval", 0, 0, -1.0, 0, 1, 1, 2, 1),
        ("rev_bool1_wrap", 0, 6, -1.0, 1, 2, 0, 0, 0),
    ]:
        mem = {
            cn_nd + 0x18: u64(cn_data),
            cn_cc + 8: u64(cn_lay), cn_cc + 0x18: u64(cn_res),
            cn_lay + 0x30: u64(cn_bld), cn_bld: u64(cn_bvt), cn_bvt + 0x20: u64(V_B20),
            cn_ctx + 0x54: f32(0.7), cn_ctx + 0x5C: u16(0x42), cn_ctx + 0x70: u64(B + 0xB700),
            cn_ctx + 0x78: u8(cidx & 0xFF), cn_ctx + 0x7A: u16(0),
            cn_ctx + 0x80: f32(-1.0), cn_ctx + 0x84: f32(0.0),
            cn_clip + 0x00: u32(cfl), cn_clip + 0x04: f32(25.0), cn_clip + 0x14: f32(30.0),
            cn_clip + 0x20: f32(2.0), cn_clip + 0x28: f32(f28), cn_clip + 0x30: u16(9), cn_clip + 0x32: u8(1),
            cn_res + 0x08: u32(4), cn_res + 0x10: u64(B + 0xBA00), cn_res + 0x18: u32(0),
            cn_res + 0x50: u16(0x11), cn_res + 0x58: u8(b58), cn_res + 0xB0: u32(b_b0),
        }
        def _3620_ea(ctx, a, ri2=r_int2):
            idx = ctx.state.get("i3620", 0)
            ctx.state["i3620"] = idx + 1
            ctx.log.append(("3620", ctx.get_x(1)))
            ctx.set_x(0, 1 if idx == 0 else ri2)
        stubs = {
            0x02F24480: lambda ctx, a: ctx.set_x(0, cn_clip),
            0x02F23620: _3620_ea,
            0x02F24560: lambda ctx, a, rb=r_bool: (ctx.log.append(("4560", ctx.get_x(1))), ctx.set_x(0, rb)),
            0x02F23960: lambda ctx, a: (ctx.log.append(("3960", ctx.get_x(1))), ctx.set_s(0, 10.0)),
            V_B20: lambda ctx, a: (ctx.log.append(("b20", ctx.get_x(2) & 0xFFFF)), ctx.set_s(0, 30.0)),
            0x02F37ED0: lambda ctx, a: (ctx.log.append(("7ed0",)), ctx.set_x(0, 0x123)),
            0x02F2A7E0: lambda ctx, a: (ctx.log.append(("a7e0", ctx.get_x(1) & 0xFFFFFFFF)), ctx.set_s(0, 0.4)),
            0x02F38490: lambda ctx, a, ev=emit_ev: (ctx.log.append(("8490",)), ctx.set_x(0, ev)),
            0x02F34DC0: lambda ctx, a: ctx.log.append(("4dc0", ctx.get_x(4), ctx.get_x(5) & 0xFFFFFFFF)),
            0x02F41180: lambda ctx, a: ctx.log.append(("1180", ctx.get_x(0), ctx.get_x(4) & 0xFFFFFFFF)),
        }
        h.run_both(0x02F40EA0, x_in={0: cn_nd, 1: cn_cc, 2: cn_ctx}, mem_init=mem,
                   check_ranges=[(cn_ctx + 0x80, 8), (cn_clip + 0x30, 4), (cn_lay + 0x118, 4),
                                 (cn_res + 0x18, 4), (B + 0xBA00, 0x30)],
                   stubs=stubs, label=f"0ea0_{lbl}")

    # A.30: 0x02f40d80 (ASClipNode::update)
    p68_va = B + 0xBC00
    for lbl, cidx, p68, r0, r1, r3620, fl7a, r620 in [
        ("neg_clip", -1, 0, 0.0, 0.0, 0, 0, 0),
        ("null_p68", 0, 0, 0.0, 0.0, 0, 0, 1),
        ("s8_ge0", 0, p68_va, 1.5, -1.0, 0, 0, 0),
        ("s0_ge0", 0, p68_va, -1.0, 0.5, 1, 8, 1),
        ("both_neg", 0, p68_va, -1.0, -2.0, 1, 0, 0),
    ]:
        mem = {
            cn_nd + 0x18: u64(cn_data),
            cn_cc + 8: u64(cn_lay),
            cn_ctx + 0x68: u64(p68), cn_ctx + 0x70: u64(B + 0xB700),
            cn_ctx + 0x78: u8(cidx & 0xFF), cn_ctx + 0x7A: u16(fl7a),
            cn_clip + 0x18: f32(9.0),
        }
        def _3960(ctx, a, v0=r0, v1=r1):
            idx = ctx.state.get("n3960", 0)
            ctx.state["n3960"] = idx + 1
            ctx.log.append(("3960", ctx.get_x(1), ctx.get_x(3) & 0xFFFFFFFF))
            ctx.set_s(0, v0 if idx == 0 else v1)
        stubs = {
            0x02F24480: lambda ctx, a: ctx.set_x(0, cn_clip),
            0x02F23960: _3960,
            0x02F2A850: lambda ctx, a: (ctx.log.append(("a850", ctx.get_x(0), ctx.get_s_bits(0))), ctx.set_s(0, 3.25)),
            0x02F23620: lambda ctx, a, r=r3620: (ctx.log.append(("3620", ctx.get_x(1))), ctx.set_x(0, r)),
            0x02F353D0: lambda ctx, a: ctx.log.append(("53d0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(4), ctx.get_x(5) & 0xFFFFFFFF)),
            0x02F2A620: lambda ctx, a, r=r620: (ctx.log.append(("a620", ctx.get_x(0))), ctx.set_x(0, r)),
        }
        h.run_both(0x02F40D80, x_in={0: cn_nd, 1: cn_cc, 2: cn_ctx}, mem_init=mem,
                   check_ranges=[(cn_clip + 0x18, 4), (cn_ctx + 0x7A, 2)],
                   stubs=stubs, label=f"0d80_{lbl}")

    # A.5: 0x02f3ecc0 (ASSelectorNode::update)
    sel_nd, sel_vt, sel_cc, sel_ctx, ret_ctx = B + 0xC000, B + 0xC100, B + 0xC200, B + 0xC300, B + 0xC500
    V_E0, V_D0, V_D8 = STUB_BASE + 0x180, STUB_BASE + 0x188, STUB_BASE + 0x190
    for lbl, mode, fl7a, new_sel, sync_r, ret_p, ret_fl in [
        ("mode0_unchg", 0, 0, 2, 0, 0, 0),
        ("mode1_chg",   1, 0, 5, 1, ret_ctx, 1),
        ("mode2_fl8",   2, 8, 5, 0, ret_ctx, 0),
        ("mode2_fl0",   2, 0x80, 4, 0, ret_ctx, 0),
    ]:
        mem = {
            sel_nd: u64(sel_vt),
            sel_vt + 0xD0: u64(V_D0), sel_vt + 0xD8: u64(V_D8), sel_vt + 0xE0: u64(V_E0),
            sel_ctx + 0x60: u16(2), sel_ctx + 0x7A: u16(fl7a),
            ret_ctx + 0x7A: u16(ret_fl),
        }
        stubs = {
            V_E0: lambda ctx, a, m=mode: (ctx.log.append(("ve0",)), ctx.set_x(0, m)),
            V_D0: lambda ctx, a, ns=new_sel: (ctx.log.append(("vd0",)), ctx.set_x(0, ns)),
            V_D8: lambda ctx, a, sr=sync_r: (ctx.log.append(("vd8",)), ctx.set_x(0, sr)),
            0x02F35F90: lambda ctx, a: ctx.log.append(("5f90", ctx.get_x(3) & 0xFFFFFFFF, ctx.get_x(5) & 0xFFFFFFFF, ctx.get_x(6) & 0xFFFFFFFF)),
            0x02F34220: lambda ctx, a, rp=ret_p: (ctx.log.append(("4220", ctx.get_x(3) & 0xFFFFFFFF, ctx.get_x(4))), ctx.set_x(0, rp)),
        }
        h.run_both(0x02F3ECC0, x_in={0: sel_nd, 1: sel_cc, 2: sel_ctx}, mem_init=mem,
                   check_ranges=[(sel_ctx + 0x60, 2), (sel_ctx + 0x7A, 2)], stubs=stubs, label=f"ecc0_{lbl}")


# ============================================================================
# Group B1 & B2 — Hot Player/NPC Leaves & 0x01bec4b0 Callees (20 PCs)
# ============================================================================

def test_group_b(h: Harness, rng: random.Random):
    B = HEAP_BASE + 0x30000
    mgr = B + 0x0000
    obj = B + 0x0100
    out = B + 0x0900

    # B1.3: 0x01b8b1a0 (ActivePlayer::isActiveFlag — pure leaf)
    for b46b, slot_val in [(0xFF, 0x08), (0, 0x00), (0, 0x08), (3, 0x08), (7, 0x00), (8, 0x08)]:
        mem = {obj + 0x46B: u8(b46b)}
        ea = obj + 0x40 + ((b46b << 7) if b46b < 8 else 0)
        mem[ea] = u8(slot_val)
        h.run_both(0x01B8B1A0, x_in={0: obj}, mem_init=mem, check_x0=True,
                   label=f"b1a0_{b46b}_{slot_val:#x}")

    # B1.1, B1.2, B1.4: 0x01bc8610, 0x01bc85b0, 0x01bc82f0
    for active in [0, 1]:
        for val_id in [2, 7, 0xFF]:
            mem = {
                mgr: u64(obj),
                obj + 8 + 0x46B: u8(1 if active else 0xFF),
                obj + 8 + 0x40 + (1 << 7): u8(0x08 if active else 0x00),
                obj + 0x471: u8(val_id), obj + 0x472: u8(val_id), obj + 0x473: u8(val_id),
            }
            h.run_both(0x01BC8610, x_in={0: mgr, 8: out}, mem_init=mem, check_ranges=[(out, 1)],
                       label=f"8610_a{active}_v{val_id}")
            h.run_both(0x01BC85B0, x_in={0: mgr, 8: out}, mem_init=mem, check_ranges=[(out, 1)],
                       label=f"85b0_a{active}_v{val_id}")
            h.run_both(0x01BC82F0, x_in={0: mgr, 8: out}, mem_init=mem, check_ranges=[(out, 1)],
                       label=f"82f0_a{active}_v{val_id}")

    # B1.5: 0x01bc8790 (ActivePlayer::checkRemote)
    for active in [0, 1]:
        mem = {
            mgr: u64(obj), mgr + 0x10: u64(B + 0x0980),
            obj + 8 + 0x46B: u8(1 if active else 0xFF),
            obj + 8 + 0x40 + (1 << 7): u8(0x08 if active else 0x00),
        }
        stubs = {0x01BAB740: lambda ctx, a: (ctx.log.append(("b740", ctx.get_x(0))), ctx.set_x(0, 0))}
        h.run_both(0x01BC8790, x_in={0: mgr}, mem_init=mem, stubs=stubs, check_x0=True,
                   label=f"8790_a{active}")

    # B1.6: 0x01bc5af0 (NetId::copy)
    for b in [0, 3, 7, 8, 0xFF]:
        h.run_both(0x01BC5AF0, x_in={0: out, 1: B + 0x0910}, mem_init={B + 0x0910: u8(b)},
                   check_ranges=[(out, 1)], label=f"5af0_{b}")

    # B1.7: 0x01c5f400 (NpcModel::calcOffsetMtx — 0-ULP FMA 3x4 affine matmul!)
    npc = B + 0x1000
    mtx_out = B + 0x1800
    for trial in range(12):
        if trial == 0:
            vals = [1.0, 0.0, 0.0, 10.0, 0.0, 1.0, 0.0, -2.5, 0.0, 0.0, 1.0, 3.75]
            offv = [1.5, -0.5, 2.25]
        elif trial == 1:
            vals = [-0.0, 0.0, -0.0, -0.0] * 3
            offv = [-0.0, 0.0, -0.0]
        else:
            vals = [rng.uniform(-50.0, 50.0) for _ in range(12)]
            offv = [rng.uniform(-20.0, 20.0) for _ in range(3)]
        mem = {npc + 0x2E4: struct.pack("<3f", *offv)}
        def _e580(ctx, a, v=vals):
            ctx.log.append(("e580", ctx.get_x(0), ctx.get_x(8)))
            ctx.wr(ctx.get_x(8), struct.pack("<12f", *v))
        h.run_both(0x01C5F400, x_in={0: npc, 8: mtx_out}, mem_init=mem,
                   check_ranges=[(mtx_out, 48)], stubs={0x0102E580: _e580}, label=f"f400_t{trial}")

    # B2.13: 0x01da3fb0 (PlayerId::initInvalid)
    h.run_both(0x01DA3FB0, x_in={0: out}, mem_init={out: u8(0x33)},
               check_ranges=[(out, 1)], label="3fb0_init")

    # B2.9: 0x01bc5b00 (NetId::set)
    for w1 in [0, 5, 7, 8, 0xFF, 0x100]:
        h.run_both(0x01BC5B00, x_in={0: out, 1: w1}, check_ranges=[(out, 1)], label=f"5b00_{w1}")

    # B2.11: 0x01e6f120 (PlayerMgr::getActorId — pure leaf)
    pid_b = B + 0x2000
    g3e00 = h.got_q(0x042D3E00)
    pmgr3 = B + 0x2100
    for lbl, b, mp in [("inv_ff", 0xFF, pmgr3), ("null_mgr", 2, 0), ("valid_0", 0, pmgr3), ("valid_7", 7, pmgr3)]:
        mem = {pid_b: u8(b), g3e00: u64(mp), pmgr3 + 0xC64 + 0: u32(0x11111111), pmgr3 + 0xC64 + 28: u32(0x77777777)}
        h.run_both(0x01E6F120, x_in={0: pid_b}, mem_init=mem, check_x0=True, label=f"f120_{lbl}")

    # B2.6: 0x01e664a0 (PlayerIter::matchSlot)
    it = B + 0x3000
    slot_va = B + 0x3040
    s_1e00  = B + 0x3080
    for lbl, mask, b8, r_b820, r_5e00, r_ac40, r_ace0, r_aeb0, r_ae10, r_f120, h_1e00 in [
        ("b820_5e00_reject", 7, 0, 1, 1, 1, 0, 0, 0, 1, 1),
        ("mask7_fail",       7, 0, 0, 0, 0, 0, 0, 0, 1, 1),
        ("mask7_ok_b8_0",    7, 0, 0, 0, 1, 0, 0, 0, 1, 1),
        ("mask7_f120_0",     7, 1, 0, 0, 1, 0, 0, 0, 0, 1),
        ("mask7_b8_1_ok",    7, 1, 0, 0, 1, 0, 1, 0, 9, 1),
        ("mask7_b8_1_h0",    7, 1, 0, 0, 1, 0, 1, 0, 9, 0),
        ("mask1_hit",        1, 1, 0, 0, 0, 1, 0, 0, 9, 0),
        ("mask2_hit",        2, 1, 0, 0, 0, 0, 1, 0, 9, 1),
        ("mask4_hit",        4, 0, 0, 0, 0, 0, 0, 1, 0, 0),
        ("mask4_miss",       4, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        ("mask0_miss",       0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    ]:
        mem = {it + 4: u32(mask), it + 8: u8(b8), s_1e00 + 3: u16(h_1e00)}
        stubs = {
            0x01EAB820: lambda ctx, a, r=r_b820: ctx.set_x(0, r),
            0x01E25E00: lambda ctx, a, r=r_5e00: ctx.set_x(0, r),
            0x01EAAC40: lambda ctx, a, r=r_ac40: (ctx.log.append(("ac40", ctx.get_x(1) & 0xFFFFFFFF)), ctx.set_x(0, r)),
            0x01EAACE0: lambda ctx, a, r=r_ace0: ctx.set_x(0, r),
            0x01EAAEB0: lambda ctx, a, r=r_aeb0: ctx.set_x(0, r),
            0x01EAAE10: lambda ctx, a, r=r_ae10: ctx.set_x(0, r),
            0x01E6F120: lambda ctx, a, r=r_f120: ctx.set_x(0, r),
            0x01E71E00: lambda ctx, a: ctx.set_x(0, s_1e00),
        }
        h.run_both(0x01E664A0, x_in={0: it, 1: slot_va}, mem_init=mem, stubs=stubs, check_x0=True,
                   label=f"64a0_{lbl}")

    # B2.5: 0x01e665e0 (PlayerIter::ctor)
    tbl_e28 = h.got_q(0x042E4E28)
    for w20, hit_idx in [(0, -1), (1, -1), (1, 0), (1, 5)]:
        stubs = {
            0x01E664A0: lambda ctx, a, hi=hit_idx: (
                ctx.log.append(("64a0", ctx.get_x(1) - tbl_e28)),
                ctx.set_x(0, 1 if (ctx.get_x(1) - tbl_e28) == hi else 0),
            ),
        }
        h.run_both(0x01E665E0, x_in={0: it, 1: 7, 2: w20, 3: 1}, check_ranges=[(it, 12)],
                   stubs=stubs, label=f"65e0_w{w20}_h{hit_idx}")

    # B2.1, B2.2, B2.3, B2.4: 0x01e669c0, 0x01e669e0, 0x01e669b0, 0x01e66810
    h.run_both(0x01E669C0, x_in={8: it},
               stubs={0x01E665E0: lambda ctx, a: ctx.log.append(("65e0", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF, ctx.get_x(3) & 0xFFFFFFFF))},
               label="69c0_begin")
    h.run_both(0x01E669E0, x_in={8: it}, check_ranges=[(it, 12)], label="69e0_end")
    h.run_both(0x01E669B0, x_in={0: it}, check_x0=True, label="69b0_deref")
    for cur_id, hit_idx in [(0xFF, 0), (8, 0), (7, 0), (0, 3), (2, -1)]:
        stubs = {
            0x01E664A0: lambda ctx, a, hi=hit_idx: (
                ctx.log.append(("64a0", ctx.get_x(1) - tbl_e28)),
                ctx.set_x(0, 1 if (ctx.get_x(1) - tbl_e28) == hi else 0),
            ),
        }
        h.run_both(0x01E66810, x_in={0: it}, mem_init={it: u8(cur_id)},
                   check_ranges=[(it, 1)], stubs=stubs, check_x0=True, label=f"6810_c{cur_id}_h{hit_idx}")

    # B2.7: 0x01c1e950 (NpcAct::checkState)
    na, na_vt, p08, p08_vt = B + 0x4000, B + 0x4100, B + 0x4200, B + 0x4300
    V_170, V_90 = STUB_BASE + 0x1A0, STUB_BASE + 0x1A8
    for r170, st in [(0, 0), (1, 3), (1, 7), (1, 2), (1, 8)]:
        mem = {
            na: u64(na_vt), na + 8: u64(p08), na + 0x7768: u32(st),
            na_vt + 0x90: u64(V_90), p08: u64(p08_vt), p08_vt + 0x170: u64(V_170),
        }
        stubs = {
            V_170: lambda ctx, a, r=r170: (ctx.log.append(("v170", ctx.get_x(0))), ctx.set_x(0, r)),
            V_90:  lambda ctx, a: ctx.log.append(("v90", ctx.get_x(0))),
        }
        h.run_both(0x01C1E950, x_in={0: na}, mem_init=mem, stubs=stubs, label=f"e950_r{r170}_s{st}")

    # B2.8: 0x01cc1b00 (NpcTalk::isTargetLocal)
    nt = B + 0xC000
    mgr_0df0 = h.got_q(0x042D0DF0)
    def_5038 = h.got_q(0x042D5038)
    inv_b    = h.main_img_clean[def_5038 - MAIN_BASE]
    for lbl, b5, b6, b7, v8_ret, r8790 in [
        ("kind_in_1_3_bit4_0", 0x0C, 0x00, 0x20, 3, 0),
        ("kind_in_1_3_bit4_1", 0x0C, 0x00, 0x10, 3, 0),
        ("kind0_eq",           0x0C, 0x00, 0x00, 3, 0),
        ("kind0_inv_rem1",     (inv_b << 2) & 0xFF, (inv_b >> 6) & 0xFF, 0x00, 3, 1),
        ("kind0_ne",           0x14, 0x00, 0x00, 3, 0),
    ]:
        mem = {nt + 5: u8(b5), nt + 6: u8(b6), nt + 7: u8(b7), mgr_0df0: u64(mgr)}
        stubs = {
            0x01BC82F0: lambda ctx, a, v=v8_ret: (ctx.log.append(("82f0", ctx.get_x(0))), ctx.wr(ctx.get_x(8), u8(v))),
            0x01BC5B00: lambda ctx, a: (ctx.log.append(("5b00", ctx.get_x(1) & 0xFF)), ctx.wr(ctx.get_x(0), u8(ctx.get_x(1) & 0xFF))),
            0x01BC8790: lambda ctx, a, r=r8790: (ctx.log.append(("8790", ctx.get_x(0))), ctx.set_x(0, r)),
        }
        h.run_both(0x01CC1B00, x_in={0: nt}, mem_init=mem, stubs=stubs, check_x0=True, label=f"1b00_{lbl}")

    # B2.10: 0x01e76cd0 (PlayerNet::getSlotPtr)
    stubs = {0x01EAA590: lambda ctx, a: (ctx.log.append(("a590", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF)), ctx.set_x(0, B + 0xC200))}
    h.run_both(0x01E76CD0, x_in={0: pid_b}, stubs=stubs, check_x0=True, label="6cd0_tail")

    # B2.12: 0x01c8ccb0 (NpcState::requestTalk)
    stubs = {0x01C8C920: lambda ctx, a: ctx.log.append(("c920", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4)))}
    h.run_both(0x01C8CCB0, x_in={0: B + 0xC300, 1: 0xFFFFFFFF00000001, 2: 0xFFFFFFFF00000099},
               stubs=stubs, label="ccb0_tail")


# ============================================================================
# Cross-TU Direct Wiring + register() + Wave I Perf Hook Unit Tests
# ============================================================================

def test_cross_tu_and_wave_i_hooks(nso_path: Path, tmp_dir: Path, t43_pcs: set):
    inc = tmp_dir / "mock_inc"
    inc.mkdir()
    (inc / "rt.h").write_text(r"""
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "cpu.h"
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
typedef void (*HostFn)(Cpu *c);
void hle_override(uint64_t guest_addr, HostFn fn, const char *name);
void rt_dispatch(Cpu *c);
void guest_call(Cpu *c, uint64_t addr);
""")
    (inc / "kernel.h").write_text(r"""
#pragma once
#include <stdint.h>
typedef struct KThread { uint64_t nn_ttype_ga; } KThread;
""")

    xtu_c = tmp_dir / "xtu_wave_i.c"
    xtu_c.write_text(r"""
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include "cpu.h"
#include "game_hot_hle.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

extern void game_hot_hle_t43_as_npc_hot_register(void);
extern void hle_game_02f3e380(Cpu *c);
extern void hle_game_02f34220(Cpu *c);
extern void hle_game_01e712f0(Cpu *c);
extern void hle_game_01044020(Cpu *c);
extern void hle_game_017cbe60(Cpu *c);
extern void hle_game_01088870(Cpu *c);
extern void hle_game_02f27c00(Cpu *c);
extern void hle_game_02f27850(Cpu *c);

// External strong stubs for t23_p1 non-weak externs
static uint32_t g_02ab7f90_calls = 0;
void hle_game_010455a0(Cpu *c) { (void)c; }
void hle_game_010582a0(Cpu *c) { (void)c; }
void hle_game_0152b280(Cpu *c) { (void)c; }
void hle_game_017bccf0(Cpu *c) { (void)c; }
void hle_game_017bd740(Cpu *c) { (void)c; }
void hle_game_01dd28f0(Cpu *c) { (void)c; }
void hle_game_01e6fb50(Cpu *c) { (void)c; }
void hle_game_02ab7f90(Cpu *c) { (void)c; g_02ab7f90_calls++; }
void hle_game_02f06900(Cpu *c) { (void)c; }
void hle_game_01da4020(Cpu *c) { uint8_t b = c->mem[(uint32_t)c->x[0]]; c->x[0] = (b <= 7u) ? 1ull : 0ull; }
void hle_game_01da3fc0(Cpu *c) { uint8_t b = c->mem[(uint32_t)c->x[1]]; c->mem[(uint32_t)c->x[0]] = (b <= 7u) ? b : 0xffu; }
void hle_sead_cs_lock(Cpu *c) { (void)c; }
void hle_sead_cs_unlock(Cpu *c) { (void)c; }

static uint32_t g_reg_count = 0;
static uint32_t g_reg_pcs[64];
void hle_override(uint64_t addr, void (*fn)(Cpu *), const char *name) {
    (void)fn; (void)name;
    if (g_reg_count < 64) g_reg_pcs[g_reg_count++] = (uint32_t)addr;
}

static uint32_t g_dispatch_count = 0;
static uint64_t g_dispatch_pcs[64];
static uint64_t g_inv_id_va = 0;
void xtu_set_inv_id_va(uint64_t va) { g_inv_id_va = va; }
void rt_dispatch(Cpu *c) {
    if (g_dispatch_count < 64) g_dispatch_pcs[g_dispatch_count++] = c->pc;
    if ((c->pc == 0x01e25d30ull || c->pc == 0x01e25d00ull) && g_inv_id_va != 0ull) c->x[0] = g_inv_id_va;
}
void guest_call(Cpu *c, uint64_t addr) {
    c->pc = addr;
    rt_dispatch(c);
}

// Strong mock Wave I perf hooks (overriding weak fallbacks in t23_p1, t37, t41!)
static int      g_w1_ret = 0;
static uint32_t g_w1_calls = 0, g_w1_last_mc = 0;
bool acnh_perf_last_msync_was_t1_static(uint32_t mc_va) {
    g_w1_calls++;
    g_w1_last_mc = mc_va;
    return g_w1_ret != 0;
}

static int      g_w4_ret = 0;
static uint32_t g_w4_calls = 0, g_w4_last_mc = 0, g_w4_last_pmc = 0;
bool acnh_perf_should_throttle_attach_model(const uint8_t *mem, uint32_t mc_va, uint32_t parent_mc_va) {
    (void)mem;
    g_w4_calls++;
    g_w4_last_mc = mc_va;
    g_w4_last_pmc = parent_mc_va;
    return g_w4_ret != 0;
}

static int      g_w2x_ret = 0;
static uint32_t g_w2x_calls = 0, g_w2x_last_flags = 0;
static uint64_t g_w2x_last_actor = 0;
bool acnh_perf_should_throttle_offscreen_npc_xlink(const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags) {
    (void)mem;
    g_w2x_calls++;
    g_w2x_last_actor = actor_va;
    g_w2x_last_flags = mc_flags;
    return g_w2x_ret != 0;
}

static int      g_w2a_ret = 0;
static float    g_w2a_add_dt = 0.0f;
static uint32_t g_w2a_calls = 0, g_w2a_last_flags = 0;
static uint64_t g_w2a_last_actor = 0;
static float    g_w2a_last_in_dt = 0.0f;
bool acnh_perf_villager_as_conserved_dt(const uint8_t *mem, uint64_t actor_va, uint32_t mc_flags,
                                        float incoming_dt, float *out_dt) {
    (void)mem;
    g_w2a_calls++;
    g_w2a_last_actor = actor_va;
    g_w2a_last_flags = mc_flags;
    g_w2a_last_in_dt = incoming_dt;
    if (out_dt) *out_dt = incoming_dt + g_w2a_add_dt;
    return g_w2a_ret != 0;
}

void xtu_reset(void) {
    g_02ab7f90_calls = 0;
    g_dispatch_count = 0;
    g_w1_calls = 0; g_w1_last_mc = 0;
    g_w4_calls = 0; g_w4_last_mc = 0; g_w4_last_pmc = 0;
    g_w2x_calls = 0; g_w2x_last_actor = 0; g_w2x_last_flags = 0;
    g_w2a_calls = 0; g_w2a_last_actor = 0; g_w2a_last_flags = 0; g_w2a_last_in_dt = 0.0f;
}

uint32_t xtu_reg_t43(uint32_t *out_pcs) {
    g_reg_count = 0;
    game_hot_hle_t43_as_npc_hot_register();
    for (uint32_t i = 0; i < g_reg_count; i++) out_pcs[i] = g_reg_pcs[i];
    return g_reg_count;
}

uint32_t xtu_dispatch_count(void) { return g_dispatch_count; }
uint64_t xtu_dispatch_pc(uint32_t i) { return (i < g_dispatch_count) ? g_dispatch_pcs[i] : 0ull; }
uint32_t xtu_02ab7f90_calls(void) { return g_02ab7f90_calls; }

void xtu_set_w1(int r) { g_w1_ret = r; }
uint32_t xtu_w1_calls(void) { return g_w1_calls; }
uint32_t xtu_w1_mc(void) { return g_w1_last_mc; }

void xtu_set_w4(int r) { g_w4_ret = r; }
uint32_t xtu_w4_calls(void) { return g_w4_calls; }
uint32_t xtu_w4_pmc(void) { return g_w4_last_pmc; }

void xtu_set_w2x(int r) { g_w2x_ret = r; }
uint32_t xtu_w2x_calls(void) { return g_w2x_calls; }
uint64_t xtu_w2x_actor(void) { return g_w2x_last_actor; }
uint32_t xtu_w2x_flags(void) { return g_w2x_last_flags; }

void xtu_set_w2a(int r, float add_dt) { g_w2a_ret = r; g_w2a_add_dt = add_dt; }
uint32_t xtu_w2a_calls(void) { return g_w2a_calls; }
uint64_t xtu_w2a_actor(void) { return g_w2a_last_actor; }
uint32_t xtu_w2a_flags(void) { return g_w2a_last_flags; }

void xtu_call_02f3e380(Cpu *c) { g_guest_base = c->mem; hle_game_02f3e380(c); }
void xtu_call_01e712f0(Cpu *c) { g_guest_base = c->mem; hle_game_01e712f0(c); }
void xtu_call_01044020(Cpu *c) { g_guest_base = c->mem; hle_game_01044020(c); }
void xtu_call_017cbe60(Cpu *c) { g_guest_base = c->mem; hle_game_017cbe60(c); }
void xtu_call_01088870(Cpu *c) { g_guest_base = c->mem; hle_game_01088870(c); }
void xtu_call_02f27c00(Cpu *c) { g_guest_base = c->mem; hle_game_02f27c00(c); }
""")

    lib_path = tmp_dir / "libxtu_wave_i.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{inc}",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t43_as_npc_hot.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t41_amc_p23_hot.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t35_human_p23.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t37_xlink_p3.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t23_p1.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t34_p1_serial.c"),
        str(xtu_c),
        "-lm",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("CROSS-TU LINK FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)

    lib = ctypes.CDLL(str(lib_path))
    lib.xtu_reg_t43.argtypes = [ctypes.POINTER(ctypes.c_uint32)]
    lib.xtu_reg_t43.restype = ctypes.c_uint32
    lib.xtu_dispatch_count.restype = ctypes.c_uint32
    lib.xtu_dispatch_pc.argtypes = [ctypes.c_uint32]
    lib.xtu_dispatch_pc.restype = ctypes.c_uint64
    lib.xtu_02ab7f90_calls.restype = ctypes.c_uint32
    lib.xtu_w1_calls.restype = ctypes.c_uint32
    lib.xtu_w1_mc.restype = ctypes.c_uint32
    lib.xtu_w4_calls.restype = ctypes.c_uint32
    lib.xtu_w4_pmc.restype = ctypes.c_uint32
    lib.xtu_w2x_calls.restype = ctypes.c_uint32
    lib.xtu_w2x_actor.restype = ctypes.c_uint64
    lib.xtu_w2x_flags.restype = ctypes.c_uint32
    lib.xtu_set_w2a.argtypes = [ctypes.c_int, ctypes.c_float]
    lib.xtu_w2a_calls.restype = ctypes.c_uint32
    lib.xtu_w2a_actor.restype = ctypes.c_uint64
    lib.xtu_w2a_flags.restype = ctypes.c_uint32

    # 1. Verify game_hot_hle_t43_as_npc_hot_register() registers all 50 PCs
    arr = (ctypes.c_uint32 * 64)()
    n_reg = lib.xtu_reg_t43(arr)
    reg_set = {int(arr[i]) for i in range(n_reg)}
    assert n_reg == 50 and reg_set == t43_pcs, f"register() mismatch: n={n_reg}"

    arena = (ctypes.c_uint8 * ARENA_SIZE)()
    base_ptr = ctypes.addressof(arena)
    nso = Nso(str(nso_path))
    img = bytearray(nso.image)
    for off, rtype, sym, addend in nso.relocs:
        if rtype == R_AARCH64_RELATIVE:
            struct.pack_into("<Q", img, off, (MAIN_BASE + addend) & 0xFFFFFFFFFFFFFFFF)
    ctypes.memmove(base_ptr + MAIN_BASE, bytes(img), len(img))

    def wr(va, b): ctypes.memmove(base_ptr + va, b, len(b))
    def rd(va, n): return ctypes.string_at(base_ptr + va, n)
    def mk_cpu():
        c = Cpu()
        c.mem = base_ptr
        c.sp = STACK_BASE + STACK_SIZE - 0x4000
        return c

    B = HEAP_BASE + 0x40000

    # 2. Cross-TU t43 (0x02f3e380) -> t41 (0x02f34220) -> t43 (0x02f38730 -> 0x02f37800 -> 0x02f40ea0) with ZERO rt_dispatch!
    lib.xtu_reset()
    nd, vt, cc, lay, ctx0, ch_nd, ch_vt, ch_ctx = (
        B + 0x000, B + 0x100, B + 0x200, B + 0x300, B + 0x400, B + 0x500, B + 0x600, B + 0x700
    )
    res_va, hdr_va, ntbl_va = B + 0x800, B + 0x900, B + 0xA00
    wr(nd, u64(vt)); wr(nd + 0x10, u64(res_va))
    wr(vt + 0x88, u64(0x02F38730)); wr(vt + 0xC0, u64(0x02F37800))
    wr(ch_nd, u64(ch_vt)); wr(ch_nd + 0x0A, u16(0)); wr(ch_nd + 0x10, u64(res_va))
    wr(ch_vt + 0xA8, u64(0x02F38760))  # 1-insn nop fast-skipped in t41 0x02f34220!
    wr(ch_vt + 0x88, u64(0x02F38730))  # fast-dispatched in t43 0x02f37800!
    wr(ch_vt + 0xC0, u64(0x02F40EA0))  # fast-dispatched in t43 0x02f38730!
    wr(cc + 8, u64(lay)); wr(lay + 0x78, u32(7)); wr(lay + 0xA4, f32(1.0))
    wr(ctx0 + 0x00, u64(ch_nd)); wr(ctx0 + 0x28, u64(ch_ctx)); wr(ctx0 + 0x5A, u16(0xFFFF))
    wr(ch_ctx + 0x48, f32(1.0)); wr(ch_ctx + 0x78, u8(0xFF)); wr(ch_ctx + 0x80, f32(0.5))
    wr(res_va + 8, u64(hdr_va)); wr(res_va + 0x18, u64(ntbl_va)); wr(res_va + 0x38, u32(1))
    wr(hdr_va + 0x10, u32(0)); wr(ntbl_va + 2, u8(0))
    c = mk_cpu(); c.x[0] = nd; c.x[1] = cc; c.x[2] = ctx0
    lib.xtu_call_02f3e380(ctypes.byref(c))
    assert lib.xtu_dispatch_count() == 0, f"Expected 0 rt_dispatch hops in AS tree, got {lib.xtu_dispatch_count()}"
    assert struct.unpack("<f", rd(ctx0 + 0x84, 4))[0] == 0.5, "AS tree eval result mismatch"

    # 3. Cross-TU t34 (0x01e712f0) -> t43 (0x01bc8610) with ZERO rt_dispatch to 0x01bc8610!
    lib.xtu_reset()
    lib.xtu_set_inv_id_va.argtypes = [ctypes.c_uint64]
    g_0df0 = struct.unpack("<Q", img[0x042D0DF0 - MAIN_BASE : 0x042D0DF8 - MAIN_BASE])[0]
    g_a60  = struct.unpack("<Q", img[0x042D2A60 - MAIN_BASE : 0x042D2A68 - MAIN_BASE])[0]
    mgr_pl, obj_pl, out_id, inv_va = B + 0x1000, B + 0x1200, B + 0x1100, B + 0x1140
    wr(inv_va, u8(0xFF)); lib.xtu_set_inv_id_va(inv_va)
    wr(g_a60, u64(0)); wr(g_0df0, u64(mgr_pl))
    wr(mgr_pl, u64(obj_pl))
    wr(obj_pl + 8 + 0x46B, u8(1)); wr(obj_pl + 8 + 0x40 + (1 << 7), u8(0x08))
    wr(obj_pl + 0x471, u8(3))
    c = mk_cpu(); c.x[8] = out_id
    lib.xtu_call_01e712f0(ctypes.byref(c))
    dpcs = [int(lib.xtu_dispatch_pc(i)) for i in range(lib.xtu_dispatch_count())]
    assert dpcs == [0x01E25D30, 0x01E25D00], f"Expected only [0x01e25d30, 0x01e25d00] (0x01bc8610 direct!), got {[hex(x) for x in dpcs]}"
    assert rd(out_id, 1)[0] == 3

    # 4. Wave I W1: t23_p1 (0x01044020) skips 0x02ab7f90 ONLY on 0x01044d00 T1 static hit!
    mc_va, mc_vt, act_va, mdl_va = B + 0x2000, B + 0x2A00, B + 0x2B00, B + 0x2D00
    wr(mc_va, u64(mc_vt)); wr(mc_va + 0x48, u64(act_va)); wr(mc_va + 0x8A8, u64(mdl_va))
    wr(act_va + 0x68, u64(0))
    wr(mc_vt + 0x1B8, u64(0x01044C70)); wr(mc_vt + 0x1C0, u64(0x01044D00)); wr(mc_vt + 0x1D0, u64(0x010455A0))
    # W1 = true -> 0x02ab7f90 skipped!
    lib.xtu_reset(); lib.xtu_set_w1(1)
    c = mk_cpu(); c.x[0] = mc_va
    lib.xtu_call_01044020(ctypes.byref(c))
    assert lib.xtu_w1_calls() >= 1 and lib.xtu_w1_mc() == mc_va
    assert lib.xtu_02ab7f90_calls() == 0, "W1 failed to skip 0x02ab7f90 on T1 static hit!"
    # W1 = false -> 0x02ab7f90 runs!
    lib.xtu_reset(); lib.xtu_set_w1(0)
    c = mk_cpu(); c.x[0] = mc_va
    lib.xtu_call_01044020(ctypes.byref(c))
    assert lib.xtu_w1_calls() >= 1 and lib.xtu_02ab7f90_calls() == 1, "W1 skipped when false!"

    # 5. Wave I W4: t23_p1 (0x017cbe60) resolves parent_mc_va accurately & shields uninit ([+0xdd0]==0)
    amc_va, p_mdl, p_amgr, p_cb, p_mc = B + 0x3000, B + 0x4000, B + 0x4100, B + 0x4200, B + 0x4300
    wr(amc_va + 0xDC0, u64(p_mdl)); wr(amc_va + 0xDC8, u64(0)); wr(amc_va + 0xDD1, u8(0))
    wr(p_mdl + 0x50, u64(p_amgr)); wr(p_amgr + 0xC0, u64(p_cb))
    wr(p_cb, u64(0x04022558)); wr(p_cb + 8, u64(p_mc)); wr(p_mc + 0x8A8, u64(p_mdl))
    # Uninitialized ([+0xdd0]==0): MUST NOT call W4 hook!
    wr(amc_va + 0xDD0, u8(0)); wr(amc_va + 0x48, u64(act_va)); wr(act_va + 0x230, u32(0))
    lib.xtu_reset(); lib.xtu_set_w4(1)
    c = mk_cpu(); c.x[0] = amc_va
    lib.xtu_call_017cbe60(ctypes.byref(c))
    assert lib.xtu_w4_calls() == 0, "W4 called on uninitialized AttachModelComponent!"
    # Initialized ([+0xdd0]==1): resolves parent_mc_va == p_mc and early-returns with 0 dispatches!
    wr(amc_va + 0xDD0, u8(1))
    lib.xtu_reset(); lib.xtu_set_w4(1)
    c = mk_cpu(); c.x[0] = amc_va
    lib.xtu_call_017cbe60(ctypes.byref(c))
    assert lib.xtu_w4_calls() == 1 and lib.xtu_w4_pmc() == p_mc, f"W4 parent_mc mismatch: {hex(lib.xtu_w4_pmc())}"
    assert lib.xtu_dispatch_count() == 0, "W4 did not early-return when throttled!"

    # 6. Wave I W2 (t37 0x01088870): preserves m_st8(x19+0x2e0, 0), skips heavy work when off-screen
    nxl, v_act, v_mc = B + 0x6000, B + 0x6400, B + 0x6800
    wr(nxl + 0x48, u64(v_act)); wr(nxl + 0x2E0, u8(0x0F))
    wr(v_act + 0x60, u64(v_mc)); wr(v_act + 0x15C, u32(2))  # Villager (pid != 1)
    wr(v_mc + 0x8F8, u32(0x000))  # Off-screen ((flags & 0x600) == 0)
    lib.xtu_reset(); lib.xtu_set_w2x(1)
    c = mk_cpu(); c.x[0] = nxl
    lib.xtu_call_01088870(ctypes.byref(c))
    assert lib.xtu_w2x_calls() == 1 and lib.xtu_w2x_actor() == v_act and lib.xtu_w2x_flags() == 0
    assert rd(nxl + 0x2E0, 1)[0] == 0, "W2 (t37) failed to preserve m_st8(x19+0x2e0, 0)!"
    assert lib.xtu_dispatch_count() == 0, "W2 (t37) did not skip heavy work!"
    # Player shield (pid == 1): MUST NOT call W2 hook!
    wr(v_act + 0x15C, u32(1)); wr(nxl + 0x2E0, u8(0x0F))
    wr(v_act + 0x60, u64(0)); wr(v_act + 0x70, u64(0)); wr(v_act + 0x68, u64(0)); wr(v_act + 0x2F8, u64(0))
    wr(v_act + 0x320, u64(0)); wr(v_act + 0x328, u64(B + 0x6700)); wr(B + 0x6700, u8(0))
    wr(nxl + 0x308, u64(B + 0x6700))
    lib.xtu_reset(); lib.xtu_set_w2x(1)
    c = mk_cpu(); c.x[0] = nxl
    lib.xtu_call_01088870(ctypes.byref(c))
    assert lib.xtu_w2x_calls() == 0, "W2 (t37) touched Player (pid == 1)!"

    # 7. Wave I W2 (t41 0x02f27c00): pointer chain, off-screen throttle, visible banked_dt flush, Player shield!
    asc, bld, mdl2, am2, cb2, mc2, act2 = (
        B + 0x8000, B + 0xA000, B + 0xA100, B + 0xA200, B + 0xA300, B + 0xA400, B + 0xB000
    )
    wr(asc + 0x28, u64(bld)); wr(asc + 0x40, u64(0)); wr(asc + 0x18, u32(0)); wr(asc + 0x58, u32(0))
    wr(bld, u64(0x0415A2D0)); wr(bld + 8, u64(mdl2))
    wr(mdl2 + 0x50, u64(am2)); wr(am2 + 0xC0, u64(cb2))
    wr(cb2, u64(0x04022558)); wr(cb2 + 8, u64(mc2))
    wr(mc2 + 0x8A8, u64(mdl2)); wr(mc2 + 0x48, u64(act2))
    # 7a. Off-screen Villager (pid == 6, flags == 0), hook returns true -> early-return (0 dispatches, 1CE8 untouched!)
    wr(act2 + 0x15C, u32(6)); wr(mc2 + 0x8F8, u32(0)); wr(asc + 0x1CE8, u16(0xBEEF))
    lib.xtu_reset(); lib.xtu_set_w2a(1, 0.0)
    c = mk_cpu(); c.x[0] = asc
    for j in range(4): c.v[0].b[j] = f32(1.0 / 30.0)[j]
    lib.xtu_call_02f27c00(ctypes.byref(c))
    assert lib.xtu_w2a_calls() == 1 and lib.xtu_w2a_actor() == act2 and lib.xtu_w2a_flags() == 0
    assert struct.unpack("<H", rd(asc + 0x1CE8, 2))[0] == 0xBEEF, "W2 (t41) ran 0x02f27850 when throttled!"
    # 7b. Visible Villager (flags == 0x200), hook returns false with banked_dt=+0.1f -> flushes dt & runs 0x02f27850!
    wr(mc2 + 0x8F8, u32(0x200)); wr(asc + 0x1CE8, u16(0xBEEF))
    lib.xtu_reset(); lib.xtu_set_w2a(0, 0.1)
    c = mk_cpu(); c.x[0] = asc
    for j in range(4): c.v[0].b[j] = f32(1.0 / 30.0)[j]
    lib.xtu_call_02f27c00(ctypes.byref(c))
    assert lib.xtu_w2a_calls() == 1 and lib.xtu_w2a_flags() == 0x200, "W2 (t41) failed to flush banked_dt on visible frame!"
    assert struct.unpack("<H", rd(asc + 0x1CE8, 2))[0] == 0, "W2 (t41) did not execute 0x02f27850 on visible frame!"
    # 7c. Player (pid == 1, even if off-screen!): MUST NEVER call hook!
    wr(act2 + 0x15C, u32(1)); wr(mc2 + 0x8F8, u32(0)); wr(asc + 0x1CE8, u16(0xBEEF))
    lib.xtu_reset(); lib.xtu_set_w2a(1, 0.0)
    c = mk_cpu(); c.x[0] = asc
    for j in range(4): c.v[0].b[j] = f32(1.0 / 30.0)[j]
    lib.xtu_call_02f27c00(ctypes.byref(c))
    assert lib.xtu_w2a_calls() == 0, "W2 (t41) VIOLATED Player shield (pid == 1)!"
    assert struct.unpack("<H", rd(asc + 0x1CE8, 2))[0] == 0, "Player ASController did not run!"

    print("  [PASS] Cross-TU direct wiring (t43<->t41, t34->t43, register()) + ALL Wave I hooks (W1/W2/W4 + Player shield)!")


def main():
    nso_path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert nso_path.exists(), f"main NSO not found at {nso_path}"

    rng = random.Random(0xAC432026)
    with tempfile.TemporaryDirectory(prefix="test_t43_") as td:
        tmp_dir = Path(td)
        lib = compile_host_lib(tmp_dir)
        cnt = lib.test_t43_count()
        table_pcs = {lib.test_t43_pc(i) for i in range(cnt)}
        assert cnt == 50 and len(table_pcs) == 50, f"Expected 50 unique PCs, got cnt={cnt} unique={len(table_pcs)}"

        h = Harness(nso_path, lib)
        before = h.passed
        test_group_a_leaves(h)
        print(f"  [PASS] Group A ASController leaves & thunks (18 PCs, {h.passed - before} cases, 0-ULP bit-exact)")
        before = h.passed
        test_group_a_core(h)
        print(f"  [PASS] Group A ASController core callees (12 PCs, {h.passed - before} cases, 0-ULP bit-exact)")
        before = h.passed
        test_group_b(h, rng)
        print(f"  [PASS] Group B1/B2 Player/NPC & 0x01bec4b0 callees (20 PCs, {h.passed - before} cases, 0-ULP bit-exact)")

        missing = table_pcs - h.tested_pcs
        assert not missing, f"Untested table PCs: {[hex(p) for p in sorted(missing)]}"
        assert h.tested_pcs == table_pcs, "Tested PC set mismatch"

        test_cross_tu_and_wave_i_hooks(nso_path, tmp_dir, table_pcs)

        print(f"\nPASS: ALL {h.passed} Unicorn vs C 0-ULP checks across all {len(table_pcs)}/50 PCs + Cross-TU + Wave I hooks!")


if __name__ == "__main__":
    main()
