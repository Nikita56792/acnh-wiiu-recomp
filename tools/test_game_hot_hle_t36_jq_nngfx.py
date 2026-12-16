#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t36_jq_nngfx.c (ALL 94 registered PCs!)

Covers:
  - Section 1: 4 nn::gfx::CommandBuffer wrappers (0x028fa270, 0x028fb070, 0x028faff0, 0x028fa490)
  - Section 2: 11 tbl1 common inner helpers (0x02b1e8f0..0x02aca390)
  - Section 3: ALL 16 tbl1[0..15] unified entries (0x02b2c2b0..0x02b2fe90) + 0x02b31b90/0x02b31f90
  - Section 4: Job #1 thunk 0x02afa720 + 11 hot callees
  - Section 5: Job #2 (0x02af3540) — 19 functions + 5 pure-ret COLD stubs
  - Section 6: Job #3 (0x02a29050) — 11 functions
  - Section 7: Job #4 (0x02b4f1a0) — 5 functions
  - Section 8: Job #5 (0x02c6fea0) — 9 functions

Asserts 100% coverage of g_game_hot_hle_t36_jq_nngfx_table[], 0-ULP float/memory/call-trace
parity, and strict callee-saved register (x19..x30, q8..q15, sp) preservation.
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
    UC_ARM64_REG_X8,
    UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
    UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
    UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
    UC_ARM64_REG_SP, UC_ARM64_REG_PC,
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
HEAP_SIZE  = 0x00200000
ARENA_SIZE = 0x06700000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

CALLEE_SAVED_X = [
    ("x19", 19, UC_ARM64_REG_X19), ("x20", 20, UC_ARM64_REG_X20),
    ("x21", 21, UC_ARM64_REG_X21), ("x22", 22, UC_ARM64_REG_X22),
    ("x23", 23, UC_ARM64_REG_X23), ("x24", 24, UC_ARM64_REG_X24),
    ("x25", 25, UC_ARM64_REG_X25), ("x26", 26, UC_ARM64_REG_X26),
    ("x27", 27, UC_ARM64_REG_X27), ("x28", 28, UC_ARM64_REG_X28),
    ("x29", 29, UC_ARM64_REG_X29), ("x30", 30, UC_ARM64_REG_X30),
]

CALLEE_SAVED_Q = [
    ("q8",  8,  UC_ARM64_REG_Q8),  ("q9",  9,  UC_ARM64_REG_Q9),
    ("q10", 10, UC_ARM64_REG_Q10), ("q11", 11, UC_ARM64_REG_Q11),
    ("q12", 12, UC_ARM64_REG_Q12), ("q13", 13, UC_ARM64_REG_Q13),
    ("q14", 14, UC_ARM64_REG_Q14), ("q15", 15, UC_ARM64_REG_Q15),
]

ARG_X_REGS = [
    UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
    UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
    UC_ARM64_REG_X8,
]
ARG_Q_REGS = [UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2, UC_ARM64_REG_Q3]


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

const GameHotHleEntry *game_hot_hle_t36_jq_nngfx_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }
void guest_call(Cpu *c, uint64_t addr) { if (g_cb) g_cb(c, addr); }

uint32_t test_entry_count(void) {
    uint32_t n = 0;
    game_hot_hle_t36_jq_nngfx_entries(&n);
    return n;
}

uint32_t test_entry_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t36_jq_nngfx_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t36_jq_nngfx_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t36_test.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'nvn'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t36_jq_nngfx.c"),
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
    lib.test_entry_count.restype = ctypes.c_uint32
    lib.test_entry_pc.argtypes = [ctypes.c_uint32]
    lib.test_entry_pc.restype = ctypes.c_uint32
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


def f32_bits(f: float) -> int:
    return struct.unpack("<I", struct.pack("<f", f))[0]


def bits_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


class MemBuilder:
    def __init__(self, base: int = HEAP_BASE):
        self.base = base
        self.cur = base
        self.writes: dict[int, bytes] = {}

    def alloc(self, size: int, align: int = 16, fill: int = 0) -> int:
        self.cur = (self.cur + align - 1) & ~(align - 1)
        addr = self.cur
        self.cur += size
        if fill != 0:
            self.writes[addr] = bytes([fill]) * size
        return addr

    def w8(self, addr: int, val: int):
        self.writes[addr] = struct.pack("<B", val & 0xFF)

    def w16(self, addr: int, val: int):
        self.writes[addr] = struct.pack("<H", val & 0xFFFF)

    def w32(self, addr: int, val: int):
        self.writes[addr] = struct.pack("<I", val & 0xFFFFFFFF)

    def w64(self, addr: int, val: int):
        self.writes[addr] = struct.pack("<Q", val & 0xFFFFFFFFFFFFFFFF)

    def wf32(self, addr: int, val: float):
        self.writes[addr] = struct.pack("<f", val)

    def wbytes(self, addr: int, data: bytes):
        self.writes[addr] = data


class DiffRunner:
    def __init__(self, nso_img: bytes, nso_sz: int, lib: ctypes.CDLL):
        self.nso_img = nso_img
        self.nso_sz = nso_sz
        self.lib = lib
        self.arena = (ctypes.c_uint8 * ARENA_SIZE)()
        self.arena_ptr = ctypes.addressof(self.arena)
        self.tested_pcs: set[int] = set()
        self.total_cases = 0

        self.mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.mu.mem_map(RET_LR, 0x1000, UC_PROT_ALL)
        self.mu.mem_map(STUB_BASE, 0x10000, UC_PROT_ALL)
        self.mu.mem_map(MAIN_BASE, nso_sz, UC_PROT_ALL)
        self.mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.mu.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)
        self.mu.mem_write(RET_LR, ARM64_RET_INSN)
        self.mu.mem_write(STUB_BASE, ARM64_RET_INSN * (0x10000 // 4))
        self.mu.mem_write(MAIN_BASE, nso_img)
        self.mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)

        self._active_stubs: dict[int, object] = {}
        self._uc_trace: list = []
        self._c_trace: list = []
        self._patched_addrs: list[tuple[int, bytes]] = []
        self._arena_nso_loaded = False

        self.mu.hook_add(UC_HOOK_CODE, self._uc_code_hook)

    def read_nso_u64(self, va: int) -> int:
        off = va - MAIN_BASE
        return struct.unpack_from("<Q", self.nso_img, off)[0]

    def _uc_code_hook(self, mu, address, size, user_data):
        fn = self._active_stubs.get(address)
        if fn is None:
            return
        xs = [mu.reg_read(r) for r in ARG_X_REGS]
        qs = [mu.reg_read(r) for r in ARG_Q_REGS]
        s_bits = [q & 0xFFFFFFFF for q in qs]
        sp = mu.reg_read(UC_ARM64_REG_SP)

        def read_mem(addr: int, n: int) -> bytes:
            return bytes(mu.mem_read(addr, n))

        def write_mem(addr: int, data: bytes):
            mu.mem_write(addr, data)

        ret = fn(address, xs, s_bits, sp, read_mem, write_mem, self._uc_trace)
        if isinstance(ret, tuple):
            if ret[0] is not None:
                mu.reg_write(UC_ARM64_REG_X0, ret[0] & 0xFFFFFFFFFFFFFFFF)
            if ret[1] is not None:
                mu.reg_write(UC_ARM64_REG_Q0, ret[1] & 0xFFFFFFFF)
        elif ret is not None:
            mu.reg_write(UC_ARM64_REG_X0, ret & 0xFFFFFFFFFFFFFFFF)

    def run_case(
        self,
        name: str,
        fn_pc: int,
        mb: MemBuilder,
        stubs: dict[int, object],
        init_x: dict[int, int] | None = None,
        init_s: dict[int, int] | None = None,
        init_stack_writes: dict[int, bytes] | None = None,
        check_x0: bool = False,
        check_x0_w32: bool = False,
        extra_mem_regions: list[tuple[int, int]] | None = None,
        global_writes: dict[int, bytes] | None = None,
    ):
        init_x = init_x or {}
        init_s = init_s or {}
        init_stack_writes = init_stack_writes or {}
        extra_mem_regions = extra_mem_regions or []
        global_writes = global_writes or {}

        heap_bytes = bytearray(HEAP_SIZE)
        for addr, data in mb.writes.items():
            if HEAP_BASE <= addr < HEAP_BASE + HEAP_SIZE:
                off = addr - HEAP_BASE
                heap_bytes[off:off + len(data)] = data
        init_heap = bytes(heap_bytes)

        init_sp = STACK_BASE + STACK_SIZE - 0x400
        stack_ba = bytearray([0xCC]) * STACK_SIZE
        for rel_off, data in init_stack_writes.items():
            pos = (init_sp - STACK_BASE) + rel_off
            stack_ba[pos:pos + len(data)] = data
        stack_bytes = bytes(stack_ba)

        sent_x = {idx: (0x5500000000000000 | (idx << 16) | 0xBEEF) for _, idx, _ in CALLEE_SAVED_X if idx != 30}
        sent_x[30] = RET_LR
        sent_q = {idx: ((0xCAFE000000000000 | idx) << 64) | (0xDEAD000000000000 | idx) for _, idx, _ in CALLEE_SAVED_Q}

        # --- 1. Run Unicorn ---
        self._uc_trace = []
        self._active_stubs = stubs
        self._patched_addrs = []

        saved_globals: list[tuple[int, bytes]] = []
        for gaddr, gdata in global_writes.items():
            orig = bytes(self.mu.mem_read(gaddr, len(gdata)))
            saved_globals.append((gaddr, orig))
            self.mu.mem_write(gaddr, gdata)

        saved_extra: list[tuple[int, bytes]] = []
        for eaddr, esz in extra_mem_regions:
            if MAIN_BASE <= eaddr < MAIN_BASE + self.nso_sz:
                saved_extra.append((eaddr, bytes(self.mu.mem_read(eaddr, esz))))

        for spc in stubs:
            if MAIN_BASE <= spc < MAIN_BASE + self.nso_sz:
                orig = bytes(self.mu.mem_read(spc, 4))
                self._patched_addrs.append((spc, orig))
                self.mu.mem_write(spc, ARM64_RET_INSN)
                self.mu.ctl_remove_cache(spc, spc + 4)

        self.mu.mem_write(HEAP_BASE, init_heap)
        self.mu.mem_write(STACK_BASE, stack_bytes)
        for _, idx, ureg in CALLEE_SAVED_X:
            self.mu.reg_write(ureg, sent_x[idx])
        for _, idx, ureg in CALLEE_SAVED_Q:
            self.mu.reg_write(ureg, sent_q[idx])
        for i, ureg in enumerate(ARG_X_REGS):
            self.mu.reg_write(ureg, init_x.get(i, 0))
        for i, ureg in enumerate(ARG_Q_REGS):
            self.mu.reg_write(ureg, init_s.get(i, 0))
        self.mu.reg_write(UC_ARM64_REG_SP, init_sp)

        try:
            self.mu.emu_start(fn_pc, RET_LR, timeout=5_000_000, count=250_000)
        except Exception as e:
            for spc, orig in self._patched_addrs:
                self.mu.mem_write(spc, orig)
                self.mu.ctl_remove_cache(spc, spc + 4)
            for eaddr, orig in saved_extra:
                self.mu.mem_write(eaddr, orig)
            for gaddr, orig in saved_globals:
                self.mu.mem_write(gaddr, orig)
            raise RuntimeError(f"[{name}] Unicorn execution failed at PC=0x{self.mu.reg_read(UC_ARM64_REG_PC):x}: {e}") from e

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_sp = self.mu.reg_read(UC_ARM64_REG_SP)
        uc_heap = bytes(self.mu.mem_read(HEAP_BASE, HEAP_SIZE))
        uc_extra = {eaddr: bytes(self.mu.mem_read(eaddr, esz)) for eaddr, esz in extra_mem_regions}
        uc_trace = list(self._uc_trace)

        for spc, orig in self._patched_addrs:
            self.mu.mem_write(spc, orig)
            self.mu.ctl_remove_cache(spc, spc + 4)
        for eaddr, orig in saved_extra:
            self.mu.mem_write(eaddr, orig)
        for gaddr, orig in saved_globals:
            self.mu.mem_write(gaddr, orig)

        # --- 2. Run C HLE ---
        self._c_trace = []
        if not self._arena_nso_loaded:
            ctypes.memmove(self.arena_ptr + MAIN_BASE, self.nso_img, len(self.nso_img))
            self._arena_nso_loaded = True

        c_saved_globals: list[tuple[int, bytes]] = []
        for gaddr, gdata in global_writes.items():
            orig = ctypes.string_at(self.arena_ptr + gaddr, len(gdata))
            c_saved_globals.append((gaddr, orig))
            ctypes.memmove(self.arena_ptr + gaddr, gdata, len(gdata))

        c_saved_extra: list[tuple[int, bytes]] = []
        for eaddr, esz in extra_mem_regions:
            if MAIN_BASE <= eaddr < MAIN_BASE + self.nso_sz:
                c_saved_extra.append((eaddr, ctypes.string_at(self.arena_ptr + eaddr, esz)))

        ctypes.memmove(self.arena_ptr + HEAP_BASE, init_heap, HEAP_SIZE)
        ctypes.memmove(self.arena_ptr + STACK_BASE, stack_bytes, STACK_SIZE)

        cpu = Cpu()
        cpu.mem = self.arena_ptr
        cpu.sp = init_sp
        for _, idx, _ in CALLEE_SAVED_X:
            cpu.x[idx] = sent_x[idx]
        for _, idx, _ in CALLEE_SAVED_Q:
            val128 = sent_q[idx]
            raw = val128.to_bytes(16, "little")
            for bi in range(16):
                cpu.v[idx].b[bi] = raw[bi]
        for i in range(len(ARG_X_REGS)):
            cpu.x[i] = init_x.get(i, 0)
        for i in range(len(ARG_Q_REGS)):
            raw = (init_s.get(i, 0) & 0xFFFFFFFF).to_bytes(16, "little")
            for bi in range(16):
                cpu.v[i].b[bi] = raw[bi]

        def c_guest_cb(c_ptr, addr):
            fn = stubs.get(addr)
            if fn is None:
                raise RuntimeError(f"[{name}] C HLE called unstubbed PC 0x{addr:08x}")
            c_obj = c_ptr.contents
            xs = [int(c_obj.x[i]) for i in range(len(ARG_X_REGS))]
            s_bits = [struct.unpack_from("<I", bytes(c_obj.v[i].b), 0)[0] for i in range(len(ARG_Q_REGS))]
            sp = int(c_obj.sp)

            def read_mem(a: int, n: int) -> bytes:
                return ctypes.string_at(self.arena_ptr + a, n)

            def write_mem(a: int, data: bytes):
                ctypes.memmove(self.arena_ptr + a, data, len(data))

            ret = fn(addr, xs, s_bits, sp, read_mem, write_mem, self._c_trace)
            if isinstance(ret, tuple):
                if ret[0] is not None:
                    c_obj.x[0] = ret[0] & 0xFFFFFFFFFFFFFFFF
                if ret[1] is not None:
                    raw = (ret[1] & 0xFFFFFFFF).to_bytes(16, "little")
                    for bi in range(16):
                        c_obj.v[0].b[bi] = raw[bi]
            elif ret is not None:
                c_obj.x[0] = ret & 0xFFFFFFFFFFFFFFFF

        cb_ref = GUEST_CALL_CB(c_guest_cb)
        self.lib.test_set_guest_callback(cb_ref)
        ok = self.lib.test_invoke(fn_pc, ctypes.byref(cpu))
        assert ok == 1, f"PC 0x{fn_pc:08x} not found in t36 table!"

        c_x0 = int(cpu.x[0])
        c_sp = int(cpu.sp)
        c_heap = ctypes.string_at(self.arena_ptr + HEAP_BASE, HEAP_SIZE)
        c_extra = {eaddr: ctypes.string_at(self.arena_ptr + eaddr, esz) for eaddr, esz in extra_mem_regions}
        c_trace = list(self._c_trace)

        for eaddr, orig in c_saved_extra:
            ctypes.memmove(self.arena_ptr + eaddr, orig, len(orig))
        for gaddr, orig in c_saved_globals:
            ctypes.memmove(self.arena_ptr + gaddr, orig, len(orig))

        # --- 3. Strict bit-exact comparisons ---
        assert c_sp == init_sp and uc_sp == init_sp, f"[{name}] SP mismatch: uc=0x{uc_sp:x} c=0x{c_sp:x}"
        for rname, idx, _ in CALLEE_SAVED_X:
            assert int(cpu.x[idx]) == sent_x[idx], f"[{name}] C clobbered {rname}: 0x{int(cpu.x[idx]):x}"
        for rname, idx, _ in CALLEE_SAVED_Q:
            got = int.from_bytes(bytes(cpu.v[idx].b), "little")
            assert got == sent_q[idx], f"[{name}] C clobbered {rname}: 0x{got:x}"
        if check_x0:
            assert c_x0 == uc_x0, f"[{name}] X0 mismatch: uc=0x{uc_x0:x} c=0x{c_x0:x}"
        elif check_x0_w32:
            assert (c_x0 & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), (
                f"[{name}] W0 mismatch: uc=0x{uc_x0 & 0xFFFFFFFF:x} c=0x{c_x0 & 0xFFFFFFFF:x}"
            )
        if c_trace != uc_trace:
            raise AssertionError(
                f"[{name}] CALL TRACE MISMATCH:\n  UC ({len(uc_trace)}): {uc_trace}\n  C  ({len(c_trace)}): {c_trace}"
            )
        if c_heap != uc_heap:
            diffs = []
            for off in range(0, HEAP_SIZE, 4):
                u4 = uc_heap[off:off+4]
                c4 = c_heap[off:off+4]
                if u4 != c4:
                    uu = struct.unpack("<I", u4)[0]
                    cu = struct.unpack("<I", c4)[0]
                    diffs.append(f"0x{HEAP_BASE+off:08x}: uc=0x{uu:08x} ({bits_f32(uu):.6g}) c=0x{cu:08x} ({bits_f32(cu):.6g})")
                    if len(diffs) >= 12:
                        break
            raise AssertionError(f"[{name}] HEAP MISMATCH ({len(diffs)}+ words):\n  " + "\n  ".join(diffs))
        for eaddr, esz in extra_mem_regions:
            if c_extra[eaddr] != uc_extra[eaddr]:
                raise AssertionError(
                    f"[{name}] EXTRA REGION 0x{eaddr:08x}..+{esz} MISMATCH:\n"
                    f"  uc={uc_extra[eaddr].hex()}\n  c ={c_extra[eaddr].hex()}"
                )

        self.tested_pcs.add(fn_pc)
        self.total_cases += 1


# ============================================================================
# Reusable mock helpers
# ============================================================================

def mk_log_stub(tag: str, n_x: int = 4, n_s: int = 0, ret_x0: int | None = 0, ret_s0: int | None = None):
    def _stub(pc, xs, s_bits, sp, rmem, wmem, trace):
        entry = [tag, tuple(xs[:n_x])]
        if n_s:
            entry.append(tuple(s_bits[:n_s]))
        trace.append(tuple(entry))
        if ret_s0 is not None:
            return (ret_x0, ret_s0)
        return ret_x0
    return _stub


# ============================================================================
# SECTION 1: 4 nn::gfx::CommandBuffer wrappers
# ============================================================================

def test_section1_nngfx(dr: DiffRunner):
    # 1. 0x028fa270 DrawIndexed
    got_draw = dr.read_nso_u64(0x04317b48)
    for prim in range(5):
        for idx_f in range(3):
            mb = MemBuilder()
            this_p = mb.alloc(0x100)
            addr_p = mb.alloc(0x20)
            mb.w64(this_p + 0xb8, 0x06412340)
            mb.w64(addr_p, 0x0000001234567890)
            stub_pc = STUB_BASE + 0x100
            stubs = {stub_pc: mk_log_stub("DrawElementsBaseVertex", n_x=6, ret_x0=None)}
            dr.run_case(
                f"028fa270_p{prim}_i{idx_f}", 0x028fa270, mb, stubs,
                init_x={0: this_p, 1: prim, 2: idx_f, 3: addr_p, 4: 360 + prim, 5: 12 + idx_f},
                global_writes={got_draw: struct.pack("<Q", stub_pc)},
            )

    # 2. 0x028fb070 SetConstantBuffer
    got_ubo = dr.read_nso_u64(0x04317c90)
    for stage in range(5):
        mb = MemBuilder()
        this_p = mb.alloc(0x100)
        addr_p = mb.alloc(0x20)
        mb.w64(this_p + 0xb8, 0x06415550)
        mb.w64(addr_p, 0x0000000080010200 + stage * 0x100)
        stub_pc = STUB_BASE + 0x110
        stubs = {stub_pc: mk_log_stub("BindUniformBuffer", n_x=5, ret_x0=None)}
        dr.run_case(
            f"028fb070_s{stage}", 0x028fb070, mb, stubs,
            init_x={0: this_p, 1: stage + 2, 2: stage, 3: addr_p, 4: 0x400 + stage * 0x10},
            global_writes={got_ubo: struct.pack("<Q", stub_pc)},
        )

    # 3. 0x028faff0 SetTextureAndSampler
    got_geth = dr.read_nso_u64(0x04317c80)
    got_bindt = dr.read_nso_u64(0x04317c88)
    for stage in range(5):
        mb = MemBuilder()
        this_p = mb.alloc(0x100)
        dev_box = mb.alloc(0x20)
        tex_p = mb.alloc(0x10)
        smp_p = mb.alloc(0x10)
        mb.w64(dev_box, 0x06417770)
        mb.w64(this_p + 8, dev_box)
        mb.w64(this_p + 0xb8, 0x06418880)
        mb.w32(tex_p, 0x123 + stage)
        mb.w32(smp_p, 0x45 + stage)
        st_get = STUB_BASE + 0x120
        st_bind = STUB_BASE + 0x130
        stubs = {
            st_get: mk_log_stub("GetTextureHandle", n_x=3, ret_x0=0x0000000099880000 | stage),
            st_bind: mk_log_stub("BindTexture", n_x=4, ret_x0=None),
        }
        dr.run_case(
            f"028faff0_s{stage}", 0x028faff0, mb, stubs,
            init_x={0: this_p, 1: 3 + stage, 2: stage, 3: tex_p, 4: smp_p},
            global_writes={got_geth: struct.pack("<Q", st_get), got_bindt: struct.pack("<Q", st_bind)},
        )

    # 4. 0x028fa490 SetBlendState
    got_bs = dr.read_nso_u64(0x04317b78)
    got_cm = dr.read_nso_u64(0x04317b80)
    got_cs = dr.read_nso_u64(0x04317b88)
    got_bc = dr.read_nso_u64(0x04317b90)
    for cnt in (0, 1, 4):
        mb = MemBuilder()
        this_p = mb.alloc(0x100)
        state_p = mb.alloc(0x40)
        blend_arr = mb.alloc(0x40)
        mb.w64(this_p + 0xb8, 0x06419990)
        mb.w64(state_p, blend_arr)
        mb.w8(state_p + 0x25, cnt)
        st_bs, st_cm, st_cs, st_bc = STUB_BASE + 0x140, STUB_BASE + 0x150, STUB_BASE + 0x160, STUB_BASE + 0x170
        stubs = {
            st_bs: mk_log_stub("BindBlendState", n_x=2, ret_x0=None),
            st_cm: mk_log_stub("BindChannelMaskState", n_x=2, ret_x0=None),
            st_cs: mk_log_stub("BindColorState", n_x=2, ret_x0=None),
            st_bc: mk_log_stub("SetBlendColor", n_x=2, ret_x0=None),
        }
        dr.run_case(
            f"028fa490_c{cnt}", 0x028fa490, mb, stubs,
            init_x={0: this_p, 1: state_p},
            global_writes={
                got_bs: struct.pack("<Q", st_bs), got_cm: struct.pack("<Q", st_cm),
                got_cs: struct.pack("<Q", st_cs), got_bc: struct.pack("<Q", st_bc),
            },
        )
    print("  [PASS] Section 1: 4 nn::gfx::CommandBuffer wrappers (28 cases)")


# ============================================================================
# SECTION 2: 11 tbl1 Common Inner Helpers
# ============================================================================

def test_section2_tbl1_helpers(dr: DiffRunner):
    rng = random.Random(3602)

    # 0x02b1e8f0
    for p420, b550 in [(0, 0), (0, 1), (0x06410000, 0), (0x06410000, 1), (0x06410000, 7)]:
        mb = MemBuilder()
        obj = mb.alloc(0x440)
        sub = mb.alloc(0x600)
        mb.w64(obj + 8, sub)
        mb.w64(obj + 0x420, p420)
        mb.w8(sub + 0x550, b550)
        dr.run_case(f"02b1e8f0_{p420}_{b550}", 0x02b1e8f0, mb, {}, init_x={0: obj}, check_x0_w32=True)

    # 0x02b33af0 (frustum sphere test — 20 randomized + NaN/boundary cases)
    for i in range(20):
        mb = MemBuilder()
        fr = mb.alloc(0x160)
        pt = mb.alloc(0x20)
        for off in range(0, 0x150, 4):
            mb.wf32(fr + off, rng.uniform(-50.0, 50.0))
        if i % 4 == 0:
            # Put point well inside all planes
            for p_off in (0x110, 0x120, 0x130):
                for k in range(4):
                    mb.wf32(fr + p_off + k * 4, 0.0)
            for k in range(4):
                mb.wf32(fr + 0x140 + k * 4, 100.0)
        mb.wf32(pt + 0, rng.uniform(-20.0, 20.0))
        mb.wf32(pt + 4, rng.uniform(-20.0, 20.0))
        mb.wf32(pt + 8, rng.uniform(-20.0, 20.0))
        rad = float("nan") if i == 19 else rng.uniform(-5.0, 25.0)
        zv = rng.uniform(-50.0, 50.0)
        dr.run_case(
            f"02b33af0_{i}", 0x02b33af0, mb, {},
            init_x={0: fr, 1: pt}, init_s={0: f32_bits(rad), 1: f32_bits(zv)},
            check_x0_w32=True,
        )

    # 0x02b3c7b0 (LOD level selector — all 4 branches incl. global 0x04a76b50 0/1, NaN, max_lod=1..5)
    for case_i, (b11, ext_ptr, gflag, max_lod, f08) in enumerate([
        (1, False, 0, 4, 50.0),
        (0, True,  0, 4, 50.0),
        (0, True,  0, 2, 50.0),
        (0, False, 1, 1, 50.0),
        (0, False, 1, 4, 5.0),
        (0, False, 1, 4, 25.0),
        (0, False, 1, 4, 500.0),
        (0, False, 1, 4, float("nan")),
        (0, False, 0, 4, 10.0),
        (0, False, 0, 4, 80.0),
        (0, False, 0, 0, 10.0),
    ]):
        mb = MemBuilder()
        vs = mb.alloc(0x30)
        lp = mb.alloc(0x40)
        ext = mb.alloc(0x10)
        mb.w8(ext, 5)
        mb.w8(vs + 0x11, b11)
        mb.w64(vs + 8, ext if ext_ptr else (vs + 0x10))
        mb.w8(vs + 0x10, 0xAA)
        mb.wf32(vs + 0x14, 12.0 if case_i % 2 == 0 else 200.0)
        mb.wf32(vs + 0x18, 10.0)
        mb.wf32(lp + 0x00, 5.0)
        mb.wf32(lp + 0x08, 0.02)
        for k in range(5):
            mb.wf32(lp + 0x0c + k * 4, 5.0 + k * 20.0)
        dr.run_case(
            f"02b3c7b0_{case_i}", 0x02b3c7b0, mb, {},
            init_x={0: vs, 1: max_lod, 2: lp}, init_s={0: f32_bits(f08)},
            global_writes={0x04a76b50: bytes([gflag])},
        )

    # 0x02aa17a0 (DepthShadow::calcCascadeVisibility) + 0x02b25110 (wrapper)
    for case_i in range(10):
        mb = MemBuilder()
        ds = mb.alloc(0x500)
        sph = mb.alloc(0x20)
        mb.w8(ds + 0x18, 0 if case_i == 0 else (2 if case_i < 5 else 4))
        mb.w8(ds + 0x3b8, 0 if case_i % 3 == 0 else 1)
        mb.wf32(sph + 0, rng.uniform(-10.0, 10.0))
        mb.wf32(sph + 4, rng.uniform(-10.0, 10.0))
        mb.wf32(sph + 8, rng.uniform(-10.0, 10.0))
        mb.wf32(sph + 12, rng.uniform(0.5, 6.0))
        for ci in range(4):
            c_va = mb.alloc(0x480)
            mb.w64(ds + 0x20 + ci * 8, c_va)
            mb.w32(c_va + 0x2c8, 1 if (case_i % 2 == 0 or ci < 2) else 0)
            mb.w32(c_va + 0x2d0, 1 if ci % 2 == 0 else 0)
            for off in (0x20, 0x24, 0x28, 0x2c, 0x30, 0x34, 0x38, 0x3c, 0x40, 0x44, 0x48, 0x4c):
                mb.wf32(c_va + off, rng.uniform(-2.0, 2.0))
            mb.wf32(c_va + 0x2bc, 25.0)
            mb.wf32(c_va + 0x2c0, 25.0)
            mb.wf32(c_va + 0x2c4, -20.0)
            mb.wf32(c_va + 0x2cc, 20.0)
            for core in range(3):
                ab = c_va + 0x3d8 + core * 0x18
                mb.wf32(ab + 0, 5.0); mb.wf32(ab + 4, 5.0); mb.wf32(ab + 8, 5.0)
                mb.wf32(ab + 12, -5.0); mb.wf32(ab + 16, -5.0); mb.wf32(ab + 20, -5.0)
        core_id = case_i % 3
        skip_m = 0x2 if case_i % 2 == 1 else 0
        dr.run_case(
            f"02aa17a0_{case_i}", 0x02aa17a0, mb, {},
            init_x={0: ds, 1: sph, 2: core_id, 3: skip_m},
            check_x0_w32=True,
        )
        # Wrapper 0x02b25110 (ModelSceneShadow::calcCascadeVisibility)
        mb2 = MemBuilder()
        shad = mb2.alloc(0x500)
        p8 = mb2.alloc(0x2000)
        mb2.w64(shad + 8, p8)
        mb2.wf32(p8 + 0x18e0, 0.5)
        mb2.wf32(p8 + 0x1900, 1.5)
        mb2.wf32(p8 + 0x1920, 3.0)
        mb2.wf32(p8 + 0x1940, 10.0)
        ds2_arr = mb2.alloc(0x1010 * 2)
        mb2.w32(shad + 0x478, 2)
        mb2.w64(shad + 0x480, ds2_arr)
        elem = ds2_arr + (case_i % 2) * 0x1010
        mb2.w64(elem + 0x1e0, 0x02aa17a0)
        mb2.w64(elem + 0x1e8, 0)
        mb2.w32(elem + 0x18, 4)
        for ci in range(4):
            c_va = mb2.alloc(0x480)
            mb2.w64(elem + 0x20 + ci * 8, c_va)
            mb2.w32(c_va + 0x2c8, 1 if (case_i % 2 == 0 or ci < 2) else 0)
            mb2.w32(c_va + 0x2d0, 1 if ci % 2 == 0 else 0)
            for off in (0x20, 0x24, 0x28, 0x2c, 0x30, 0x34, 0x38, 0x3c, 0x40, 0x44, 0x48, 0x4c):
                mb2.wf32(c_va + off, rng.uniform(-2.0, 2.0))
            mb2.wf32(c_va + 0x2bc, 25.0); mb2.wf32(c_va + 0x2c0, 25.0)
            mb2.wf32(c_va + 0x2c4, -20.0); mb2.wf32(c_va + 0x2cc, 20.0)
            for core in range(3):
                ab = c_va + 0x3d8 + core * 0x18
                mb2.wf32(ab + 0, 5.0); mb2.wf32(ab + 4, 5.0); mb2.wf32(ab + 8, 5.0)
                mb2.wf32(ab + 12, -5.0); mb2.wf32(ab + 16, -5.0); mb2.wf32(ab + 20, -5.0)
        sph2 = mb2.alloc(0x20)
        mb2.wf32(sph2 + 0, 1.0); mb2.wf32(sph2 + 4, -2.0); mb2.wf32(sph2 + 8, 3.0); mb2.wf32(sph2 + 12, 2.0)
        dr.run_case(
            f"02b25110_{case_i}", 0x02b25110, mb2, {},
            init_x={0: shad, 1: case_i % 2, 2: sph2, 3: core_id, 4: 0x0F ^ (case_i & 3)},
            init_s={0: f32_bits(2.0 if case_i % 2 == 0 else 0.1)},
            check_x0_w32=True,
        )

    # 0x02b35100, 0x02b35140, 0x02b351c0, 0x02b35ab0, 0x02b35ac0
    slot_a7b0 = struct.unpack_from("<Q", dr.nso_img, 0x0431a7b0 - MAIN_BASE)[0]
    for core_id in range(4):
        mb = MemBuilder()
        this_p = mb.alloc(0x40)
        p_cur = mb.alloc(0x10)
        mb.w64(p_cur, 0x06490000 + core_id * 0x100)
        stubs = {0x02ac4330: mk_log_stub("02ac4330", n_x=2, ret_x0=p_cur)}
        dr.run_case(f"02b35100_{core_id}", 0x02b35100, mb, stubs,
                    init_x={0: this_p, 1: core_id},
                    global_writes={slot_a7b0: struct.pack("<Q", 0x06480000)})

    for case_i, (has_p8, idx, w2, b3) in enumerate([(0, 0, 1, 0), (1, 0, 0x12, 1), (1, 2, 0x34, 3)]):
        mb = MemBuilder()
        this_p = mb.alloc(0x40)
        out_buf = mb.alloc(0x200)
        sub = mb.alloc(0x140)
        mb.w32(this_p + 0x00, idx)
        mb.w64(this_p + 0x08, out_buf if has_p8 else 0)
        mb.w64(sub + 0x10, 0x06470000)
        mb.w16(sub + 0x11c, 0x22)
        mb.w16(sub + 0x120, 3)
        mb.w8(sub + 0x123, (2 << 2) | 1)
        stubs = {0x02aca370: mk_log_stub("02aca370", n_x=1, ret_x0=0x06460000)}
        dr.run_case(f"02b35140_{case_i}", 0x02b35140, mb, stubs,
                    init_x={0: this_p, 1: sub, 2: w2, 3: b3})

    for has_p8, cnt in ((0, 0), (1, 2), (1, 5)):
        mb = MemBuilder()
        this_p = mb.alloc(0x40)
        p_cur = mb.alloc(0x10)
        mb.w32(this_p + 0x00, cnt)
        mb.w64(this_p + 0x08, 0x06490000 if has_p8 else 0)
        mb.w64(p_cur, 0x06490000)
        stubs = {
            0x02ac4330: mk_log_stub("02ac4330", n_x=2, ret_x0=p_cur),
            0x02ac42a0: mk_log_stub("02ac42a0", n_x=3),
        }
        dr.run_case(f"02b351c0_{has_p8}_{cnt}", 0x02b351c0, mb, stubs,
                    init_x={0: this_p, 1: 1},
                    global_writes={slot_a7b0: struct.pack("<Q", 0x06480000)})

    for b1 in (0, 1, 2, 3):
        mb = MemBuilder()
        this_p = mb.alloc(0x40)
        mb.w32(this_p + 0x1c, 0x33 + b1)
        dr.run_case(f"02b35ab0_{b1}", 0x02b35ab0, mb, {}, init_x={0: this_p}, check_x0_w32=True)

    for vi in (0, 1, 2, 5):
        mb = MemBuilder()
        this_p = mb.alloc(0x40)
        arr = mb.alloc(0x90 * 4)
        mb.w64(this_p + 0x10, 0x06451234 + vi)
        mb.w32(this_p + 0x28, 4)
        mb.w64(this_p + 0x30, arr)
        dr.run_case(f"02b35ac0_{vi}", 0x02b35ac0, mb, {}, init_x={0: this_p, 1: vi})

    # 0x02aca390 (SubMesh::updateBoundingSphere_ & UBO flush — 6 branch combos)
    for case_i, (flags, b122, pa8_on, ret_9fc0) in enumerate([
        (0, 0x00, False, 0),
        (1, 0x01, True,  0),
        (7, 0x03, True,  1),
        (0, 0x11, True,  1),
        (1, 0x00, False, 1),
        (3, 0x12, False, 0),
    ]):
        mb = MemBuilder()
        sub = mb.alloc(0x160)
        sph = mb.alloc(0x20)
        pm = mb.alloc(0x40)
        aabb = mb.alloc(0x20)
        ubo = mb.alloc(0x60)
        ubo_vt = mb.alloc(0x40)
        pa8 = mb.alloc(0x40)
        scene = mb.alloc(0x40)
        st_vt20 = STUB_BASE + 0x180
        mb.w64(ubo_vt + 0x20, st_vt20)
        mb.w64(ubo + 0x00, ubo_vt)
        mb.w64(ubo + 0x10, 0x06480000)
        mb.w32(ubo + 0x18, 0x100)
        mb.w32(ubo + 0x1c, 0x200)
        mb.w64(ubo + 0x20, 0x06481000)
        mb.w64(ubo + 0x28, 0x06482000)
        mb.w32(ubo + 0x30, 0x140)
        mb.w8(ubo + 0x39, 1)
        mb.w16(ubo + 0x3a, 4)
        mb.w64(sub + 0x10, ubo)
        mb.w64(sub + 0xa8, pa8 if pa8_on else 0)
        mb.w16(sub + 0x11e, 3)
        mb.w16(sub + 0x120, 4)
        mb.w8(sub + 0x122, b122)
        mb.w8(sub + 0x123, (3 << 2) | 1)  # ring_n=3, cur_slot=1
        mb.wf32(sub + 0x110, 1.5); mb.wf32(sub + 0x114, 2.25); mb.wf32(sub + 0x118, 0.75)
        for off in range(0xb0, 0xe0, 4):
            mb.wf32(sub + off, rng.uniform(-3.0, 3.0))
        mb.wf32(sub + 0x98, 1.0); mb.wf32(sub + 0x9c, -2.0); mb.wf32(sub + 0xa0, 3.0); mb.wf32(sub + 0xa4, 0.5)
        for k in range(4):
            mb.wf32(sph + k * 4, rng.uniform(0.2, 4.0))
        for off in range(0, 0x30, 4):
            mb.wf32(pm + off, rng.uniform(-2.0, 2.0))
        mb.wf32(aabb + 0, 100.0); mb.wf32(aabb + 4, 100.0); mb.wf32(aabb + 8, 100.0)
        mb.wf32(aabb + 12, -100.0); mb.wf32(aabb + 16, -100.0); mb.wf32(aabb + 20, -100.0)

        def _st_9c3a70(pc, xs, s_bits, sp, rmem, wmem, trace):
            trace.append(("029c3a70", xs[1], rmem(xs[0], 0x18).hex()))
            return 0

        stubs = {
            st_vt20: mk_log_stub("ubo_align", n_x=1, ret_x0=0x100),
            0x029daa30: mk_log_stub("029daa30", n_x=6, ret_x0=0),
            0x02b29fc0: mk_log_stub("02b29fc0", n_x=5, ret_x0=ret_9fc0),
            0x029c3a70: _st_9c3a70,
            0x02aca9a0: mk_log_stub("02aca9a0", n_x=7, ret_x0=0),
        }
        dr.run_case(
            f"02aca390_{case_i}", 0x02aca390, mb, stubs,
            init_x={0: sub, 1: flags, 2: sph, 3: pm, 4: aabb, 5: scene},
        )
    print("  [PASS] Section 2: 11 tbl1 common inner helpers (66 cases)")


# ============================================================================
# SECTION 3: ALL 16 tbl1[0..15] entries + 0x02b31b90 / 0x02b31f90
# ============================================================================

TBL1_PCS = [
    0x02b2c2b0, 0x02b2c630, 0x02b2c9c0, 0x02b2cd70,
    0x02b2d160, 0x02b2d5a0, 0x02b2da20, 0x02b2deb0,
    0x02b2e370, 0x02b2e6f0, 0x02b2ea80, 0x02b2ee00,
    0x02b2f190, 0x02b2f5d0, 0x02b2fa50, 0x02b2fe90,
]

def _build_tbl1_fixture(dr: DiffRunner, rng: random.Random, instanced: bool, near_clamp: bool,
                        frustum_hit: bool, with_shadow: bool, b122_dirty: bool):
    mb = MemBuilder()
    mu = mb.alloc(0x100)
    p18 = mb.alloc(0x60)
    sph_va = mb.alloc(0x20)
    vslot_arr = mb.alloc(0x58 * 3)
    scene = mb.alloc(0x5000)
    sc8 = mb.alloc(0x2000)
    views = mb.alloc(0x3d8 * 3)
    out_arr = mb.alloc(0x30 * 8)
    flag_buf = mb.alloc(0x10)
    p_cur = mb.alloc(0x10)
    rec_out = mb.alloc(0x400)
    mb.w64(p_cur, rec_out)

    # Wire scene: +0x46f8 (flag_46f8) and +0x15f8 (ModelSceneShadow)
    mb.w64(scene + 0x46f8 + 8, sc8)
    mb.w64(scene + 0x46f8 + 0x420, 0x06490000 if with_shadow else 0)
    mb.w8(sc8 + 0x550, 1 if with_shadow else 0)
    mb.w64(scene + 0x15f8 + 8, sc8)
    mb.wf32(sc8 + 0x18e0, 0.01); mb.wf32(sc8 + 0x1900, 0.05)
    mb.wf32(sc8 + 0x1920, 0.2);  mb.wf32(sc8 + 0x1940, 10.0)
    ds_arr = mb.alloc(0x1010 * 2)
    mb.w32(scene + 0x15f8 + 0x478, 2)
    mb.w64(scene + 0x15f8 + 0x480, ds_arr)
    for vi in range(2):
        ds = ds_arr + vi * 0x1010
        mb.w64(ds + 0x1e0, 0x02aa17a0)
        mb.w64(ds + 0x1e8, 0)
        mb.w8(ds + 0x18, 2)
        for ci in range(2):
            cv = mb.alloc(0x480)
            mb.w64(ds + 0x20 + ci * 8, cv)
            mb.w32(cv + 0x2c8, 1)
            mb.w32(cv + 0x2d0, 1)
            for off in (0x20, 0x24, 0x28, 0x2c, 0x30, 0x34, 0x38, 0x3c, 0x40, 0x44, 0x48, 0x4c):
                mb.wf32(cv + off, 0.5 if off in (0x20, 0x34, 0x48) else 0.0)
            mb.wf32(cv + 0x2bc, 20.0); mb.wf32(cv + 0x2c0, 20.0)
            mb.wf32(cv + 0x2c4, -20.0); mb.wf32(cv + 0x2cc, 20.0)

    # Bounding sphere at mu+0x38 -> sph_va
    mb.wf32(sph_va + 0, 1.0); mb.wf32(sph_va + 4, 2.0)
    mb.wf32(sph_va + 8, 3.0); mb.wf32(sph_va + 12, 4.0)
    mb.w64(mu + 0x38, sph_va)

    # View slots at mu+0x48 -> vslot_arr (stride 0x58)
    for vi in range(2):
        vs = vslot_arr + vi * 0x58
        mb.wf32(vs + 0x08, 1.0); mb.wf32(vs + 0x10, 0.05)
        for k in range(5):
            mb.wf32(vs + 0x14 + k * 4, 10.0 + k * 20.0)
        mb.w64(vs + 0x40, vs + 0x48)  # p8 == self_10 for 0x02b3c7b0
    mb.w64(mu + 0x48, vslot_arr)

    mb.w64(mu + 0x18, p18)
    mb.w16(p18 + 0x0a, 0)
    mb.w8(mu + 0xaf, 0)
    mb.w8(mu + 0xb0, 3)
    mb.w8(mu + 0xb1, 0x0f)
    mb.w8(mu + 0xb2, 0x3f if with_shadow else 0x0f)
    mb.w16(mu + 0xba, 0x0001)

    # Callback object at mu+0x80
    cb_vt = mb.alloc(0x20)
    mb.w64(cb_vt + 0x00, STUB_BASE + 0x184)
    mb.w64(cb_vt + 0x10, STUB_BASE + 0x188)
    mb.w64(mu + 0x80, cb_vt)

    # Sub-meshes (instanced vs non-instanced)
    if instanced:
        inst_mgr = mb.alloc(0x90)
        mb.w64(mu + 0x10, inst_mgr)
        sub_ptrs = mb.alloc(0x20)
        mb.w64(inst_mgr + 0x10, sub_ptrs)
        mb.w32(inst_mgr + 0x1c, 2)  # n_sub = 2
        mb.w32(inst_mgr + 0x28, 2)
        slot90 = mb.alloc(0x90 * 2)
        mb.w64(inst_mgr + 0x30, slot90)
        for off in range(0, 0x30, 4):
            mb.wf32(inst_mgr + 0x38 + off, 1.0 if off in (0, 0x14, 0x28) else 0.05)
        mb.w8(inst_mgr + 0x68, 1 if b122_dirty else 0)
        for k in range(3):
            mb.wf32(inst_mgr + 0x6c + k * 4, 100.0)
            mb.wf32(inst_mgr + 0x78 + k * 4, -100.0)

        for si in range(2):
            sub = mb.alloc(0x160)
            mb.w64(sub_ptrs + si * 8, sub)
            sub_vs = mb.alloc(0x40 * 2)
            for vi in range(2):
                mb.w64(sub_vs + vi * 0x20 + 8, sub_vs + vi * 0x20 + 0x10)
            mb.w64(sub + 0x08, sub_vs)
            mb.w16(sub + 0x2a, 0)
            mb.wf32(sub + 0x98, 1.0 + si); mb.wf32(sub + 0x9c, 2.0)
            mb.wf32(sub + 0xa0, 3.0); mb.wf32(sub + 0xa4, 2.5)
            mb.w16(sub + 0x11c, si)
            mb.w16(sub + 0x11e, 0xFFFF)
            mb.w16(sub + 0x120, 4)
            mb.w8(sub + 0x122, 0x07 if b122_dirty else 0x09)
            mb.w8(sub + 0x123, (3 << 2) | 0)
            mb.wf32(sub + 0x110, 1.0); mb.wf32(sub + 0x114, 1.0); mb.wf32(sub + 0x118, 1.0)
            for off in range(0xb0, 0xe0, 4):
                mb.wf32(sub + off, 1.0 if off in (0xb0, 0xc4, 0xd8) else 0.0)
            ubo = mb.alloc(0x60)
            uvt = mb.alloc(0x40)
            mb.w64(uvt + 0x20, STUB_BASE + 0x180)
            mb.w64(ubo, uvt)
            mb.w64(ubo + 0x10, 0x06491000)
            mb.w32(ubo + 0x30, 0x100)
            mb.w8(ubo + 0x39, 0); mb.w16(ubo + 0x3a, 2)
            mb.w64(sub + 0x10, ubo)
    else:
        mb.w64(mu + 0x10, 0)

    # 2 views (stride 0x3d8) with real frustum structs at +0x18 and +0x30
    for vi in range(2):
        v = views + vi * 0x3d8
        fr = mb.alloc(0x160)
        fr30 = mb.alloc(0x160)
        for fobj in (fr, fr30):
            mb.wf32(fobj + 0x20, 0.0); mb.wf32(fobj + 0x24, 0.0)
            mb.wf32(fobj + 0x28, -1.0); mb.wf32(fobj + 0x2c, -2.0 if near_clamp else -15.0)
            mb.wf32(fobj + 0xe4, 50.0)
            mb.wf32(fobj + 0xf8, 1.5)
            for p_off in (0x110, 0x120, 0x130):
                for k in range(4):
                    mb.wf32(fobj + p_off + k * 4, 0.0)
            for k in range(4):
                mb.wf32(fobj + 0x140 + k * 4, 100.0 if frustum_hit else -100.0)
        mb.w16(v + 0x00, vi)
        mb.w16(v + 0x02, 1 << vi)
        mb.wf32(v + 0x04, 10.0 if near_clamp else -100.0)
        mb.wf32(v + 0x08, 25.0 + vi * 10.0)
        mb.wf32(v + 0x0c, 5.0 if near_clamp else -100.0)
        mb.wf32(v + 0x10, 0.5)
        mb.w32(v + 0x14, 0x3f if with_shadow else 0x0f)
        mb.w64(v + 0x18, fr)
        mb.w64(v + 0x30, fr30)

    for i in range(6):
        e = out_arr + i * 0x30
        mb.w8(e + 0x08, 0); mb.w32(e + 0x0c, 0); mb.w32(e + 0x10, 0); mb.w32(e + 0x1c, 0)

    slot_a7b0 = struct.unpack_from("<Q", dr.nso_img, 0x0431a7b0 - MAIN_BASE)[0]
    gw = {0x04a76b50: b"\x01", slot_a7b0: struct.pack("<Q", 0x06480000)}
    def _cb_call(pc, xs, sb, sp, rmem, wmem, trace):
        trace.append(("cb_call", xs[0], rmem(xs[1], 0x24)))
        return 0
    def _flush_ubo(pc, xs, sb, sp, rmem, wmem, trace):
        trace.append(("029c3a70", rmem(xs[0], 0x18), xs[1]))
        return 0
    stubs = {
        STUB_BASE + 0x180: mk_log_stub("ubo_align", n_x=1, ret_x0=0x100),
        STUB_BASE + 0x184: _cb_call,
        STUB_BASE + 0x188: mk_log_stub("cb_has", n_x=1, ret_x0=1 if b122_dirty else 0),
        0x02ac4330: mk_log_stub("02ac4330", n_x=2, ret_x0=p_cur),
        0x02aca370: mk_log_stub("02aca370", n_x=1, ret_x0=0x06470000),
        0x02ac42a0: mk_log_stub("02ac42a0", n_x=3, ret_x0=0),
        0x029daa30: mk_log_stub("029daa30", n_x=6, ret_x0=0),
        0x02b29fc0: mk_log_stub("02b29fc0", n_x=5, ret_x0=0),
        0x029c3a70: _flush_ubo,
        0x02aca9a0: mk_log_stub("02aca9a0", n_x=7, ret_x0=0),
    }
    return mb, mu, views, out_arr, scene, flag_buf, stubs, gw


def test_section3_tbl1_all16(dr: DiffRunner):
    rng = random.Random(3603)
    # Test ALL 16 tbl1[0..15] entries across 5 distinct configs each = 80 differential cases!
    configs = [
        ("noninst_vis",    False, False, True,  True,  False),
        ("noninst_near",   False, True,  True,  True,  False),
        ("noninst_cull",   False, False, False, False, False),
        ("inst_vis_clean", True,  False, True,  True,  False),
        ("inst_near_dirty",True,  True,  True,  True,  True),
    ]
    for idx, pc in enumerate(TBL1_PCS):
        f13 = idx & 1
        f12 = (idx >> 1) & 1
        f11 = (idx >> 2) & 1
        f10 = (idx >> 3) & 1
        for cname, inst, nclamp, fhit, sh, dirty in configs:
            mb, mu, views, out_arr, scene, flag_buf, stubs, gw = _build_tbl1_fixture(
                dr, rng, inst, nclamp, fhit, sh, dirty
            )
            mb.w8(flag_buf + 0, f10)
            mb.w8(flag_buf + 1, f11)
            mb.w8(flag_buf + 2, f12)
            mb.w8(flag_buf + 3, f13)
            dr.run_case(
                f"tbl1[{idx:02d}]_0x{pc:08x}_{cname}", pc, mb, stubs,
                init_x={0: mu, 1: views, 2: 2, 3: out_arr, 4: scene, 5: 0x3, 6: (idx & 0xf), 7: 1},
                init_stack_writes={0: struct.pack("<Q", flag_buf)},
                check_x0_w32=True,
                global_writes=gw,
            )

    # Also test inner entries 0x02b31b90 (first view) and 0x02b31f90 (next view) directly!
    for inner_pc, tag in [(0x02b31b90, "first"), (0x02b31f90, "next")]:
        for dirty in (False, True):
            mb, mu, views, out_arr, scene, _fb, stubs, gw = _build_tbl1_fixture(dr, rng, True, False, True, False, dirty)
            mb.w64(out_arr + 0x20, views)
            mb.w32(out_arr + 0x0c, 0x07)
            mb.w32(out_arr + 0x10, 0x07)
            dr.run_case(
                f"0x{inner_pc:08x}_{tag}_d{int(dirty)}", inner_pc, mb, stubs,
                init_x={0: mu, 1: out_arr, 2: scene, 3: 4, 4: 0},
                check_x0_w32=True,
                global_writes=gw,
            )
    print("  [PASS] Section 3: ALL 16 tbl1[0..15] entries + 0x02b31b90/0x02b31f90 (84 cases)")


# ============================================================================
# SECTION 4: Job #1 thunk 0x02afa720 + 11 hot callees
# ============================================================================

def test_section4_job1(dr: DiffRunner):
    rng = random.Random(3604)

    # 1. 0x02afa720 thunk -> 0x02af9640
    for mode in (0, 1):
        mb = MemBuilder()
        job = mb.alloc(0x40)
        mb.w64(job + 0x18, 0x06411110)
        mb.w32(job + 0x20, mode)
        mb.w32(job + 0x24, 2)
        mb.w32(job + 0x28, 10)
        mb.w32(job + 0x2c, 40)
        stubs = {0x02af9640: mk_log_stub("02af9640", n_x=5, ret_x0=None)}
        dr.run_case(f"02afa720_m{mode}", 0x02afa720, mb, stubs, init_x={0: job})

    # 2. 0x0295fb70 setDirtyBit8
    for n in (0, 1, 4):
        mb = MemBuilder()
        obj = mb.alloc(0x60)
        arr = mb.alloc(0x70 * max(1, n))
        mb.w16(obj + 0x30, n)
        mb.w64(obj + 0x40, arr)
        for i in range(n):
            mb.w32(arr + i * 0x70 + 8, i * 3)
        dr.run_case(f"0295fb70_n{n}", 0x0295fb70, mb, {}, init_x={0: obj})

    # 3. 0x02955540 ShapeAnimObj::Calculate
    for case_i, (same_f, use_cache, n_v) in enumerate([(1, 0, 2), (0, 0, 3), (0, 1, 3), (0, 1, 0)]):
        mb = MemBuilder()
        obj = mb.alloc(0xa0)
        f_p = mb.alloc(0x10)
        mb.wf32(f_p, 12.5)
        mb.w64(obj + 0x08, f_p)
        mb.wf32(obj + 0x40, 12.5 if same_f else 5.0)
        mb.w32(obj + 0x38, 4)
        mb.w32(obj + 0x3c, 2 if use_cache else 0)
        mb.w64(obj + 0x30, mb.alloc(0x60))
        mb.w64(obj + 0x48, mb.alloc(0x80))
        bind = mb.alloc(0x20)
        mb.w32(bind + 0, 0)
        mb.w32(bind + 4, 0x40000000)  # skipped
        mb.w32(bind + 8, 1)
        mb.w64(obj + 0x58, bind)
        mb.w16(obj + 0x64, n_v)
        ents = mb.alloc(0x30 * 4)
        for i in range(n_v):
            mb.w32(ents + i * 0x30 + 0x24, i)
            mb.w32(ents + i * 0x30 + 0x28, i * 2)
        mb.w64(obj + 0x70, ents)
        mb.w64(obj + 0x80, mb.alloc(0x40))
        stubs = {
            0x02953530: mk_log_stub("02953530", n_x=4, n_s=1),
            0x02953480: mk_log_stub("02953480", n_x=3, n_s=1),
        }
        dr.run_case(f"02955540_{case_i}", 0x02955540, mb, stubs, init_x={0: obj})

    # 4. 0x02955670 ShapeAnimObj::ApplyTo
    for case_i, n_v in enumerate([0, 1, 3]):
        mb = MemBuilder()
        obj = mb.alloc(0xa0)
        mdl = mb.alloc(0x80)
        p48 = mb.alloc(0x80)
        for k in range(12):
            mb.wf32(p48 + k * 4, 0.1 * (k + 1))
        mb.w64(obj + 0x48, p48)
        bind = mb.alloc(0x20)
        mb.w32(bind + 0, 0)
        mb.w32(bind + 4, 0x80000001)  # skipped
        mb.w32(bind + 8, 1)
        mb.w64(obj + 0x58, bind)
        mb.w16(obj + 0x64, n_v)
        ents = mb.alloc(0x30 * 4)
        p80 = mb.alloc(0x40)
        for i in range(n_v):
            mb.w16(ents + i * 0x30 + 0x22, 3 if i == 0 else 1)
            mb.w32(ents + i * 0x30 + 0x28, i * 4)
            mb.w8(p80 + i * 4 + 0, 0)
            mb.w8(p80 + i * 4 + 1, 2)
            mb.w8(p80 + i * 4 + 2, 0xFF)  # -1 skip
        mb.w64(obj + 0x70, ents)
        mb.w64(obj + 0x80, p80)
        shp_arr = mb.alloc(0x70 * 3)
        for si in range(3):
            sh = shp_arr + si * 0x70
            mb.w64(sh + 0x28, mb.alloc(0x40))
            mb.w64(sh + 0x30, mb.alloc(0x20))
        mb.w64(mdl + 0x40, shp_arr)
        dr.run_case(f"02955670_{case_i}", 0x02955670, mb, {}, init_x={0: obj, 1: mdl})

    # 5. 0x02abca30 ModelAnim::resetMatAnim + 0x02abdb20 ModelAnim::calcMatAnim
    grd_440 = struct.unpack_from("<Q", dr.nso_img, 0x042e8440 - MAIN_BASE)[0]
    vt_tex = struct.unpack_from("<Q", dr.nso_img, 0x0431a758 - MAIN_BASE)[0] + 0x10
    vt_mat = struct.unpack_from("<Q", dr.nso_img, 0x0431a760 - MAIN_BASE)[0] + 0x10
    fn_tex20 = struct.unpack_from("<Q", dr.nso_img, vt_tex + 0x20 - MAIN_BASE)[0]
    fn_mat20 = struct.unpack_from("<Q", dr.nso_img, vt_mat + 0x20 - MAIN_BASE)[0]

    for case_i, w2_val in enumerate([0x0000FFFF, 0xFFFF0000, 0x00000004, 0x00000000, 0x00000002]):
        mb = MemBuilder()
        am = mb.alloc(0x100)
        mdl = mb.alloc(0x80)
        ent_arr = mb.alloc(0x18 * 4)
        u_idx_arr = mb.alloc(0x10)
        u_ptrs = mb.alloc(0x20)
        unit0 = mb.alloc(0x20)
        x25 = mb.alloc(0x300)
        x25_vt = mb.alloc(0x200)
        st_rtti = STUB_BASE + 0x18c
        mb.w64(x25_vt, st_rtti)
        mb.w64(x25, x25_vt)
        mb.w64(x25 + 0xd8, 0x0641d000)
        mb.w64(unit0, x25)
        mb.w64(u_ptrs, unit0)
        mb.w64(mdl + 0x38, u_ptrs)
        mb.w16(u_idx_arr, 0)
        res_h = mb.alloc(0x10)
        res = mb.alloc(0x80)
        mb.w64(res_h, res)
        mb.w16(res + 0x58, 2); mb.w16(res + 0x5a, 3); mb.w8(res + 4, 0)
        mb.w16(res + 0x62, 1); mb.w16(res + 0x64, 2); mb.w16(res + 0x66, 3); mb.w16(res + 0x68, 4); mb.w16(res + 0x6c, 5)
        mb.w32(am + 0x90, 4)
        mb.w64(am + 0x98, ent_arr)
        mb.w64(ent_arr + 0, res_h)
        mb.w32(ent_arr + 8, 1)
        mb.w64(ent_arr + 0x10, u_idx_arr)
        work = mb.alloc(0x200)
        mb.w64(am + 0x68, work)
        mb.w32(am + 0xe0, 0x20)
        mb.w16(am + 0xe4, 4); mb.w16(am + 0xe6, 5)
        cb = mb.alloc(0x40); cb_vt = mb.alloc(0x40)
        st_cb28, st_cb30 = STUB_BASE + 0x190, STUB_BASE + 0x194
        mb.w64(cb_vt + 0x28, st_cb28); mb.w64(cb_vt + 0x30, st_cb30)
        mb.w64(cb, cb_vt); mb.w64(am + 0xc0, cb)
        def _log_sp_init(tag):
            def _s(pc, xs, sb, sp, rm, wm, tr):
                tr.append((tag, rm(xs[0], 0x10)))
                return 0
            return _s
        def _log_build(tag):
            def _s(pc, xs, sb, sp, rm, wm, tr):
                tr.append((tag, xs[0], rm(xs[1], 0x10), xs[2], xs[3]))
                return 0
            return _s
        stubs = {
            st_rtti: mk_log_stub("rtti", n_x=2, ret_x0=1),
            st_cb28: mk_log_stub("cb28", n_x=6),
            st_cb30: mk_log_stub("cb30", n_x=6),
            fn_tex20: mk_log_stub("tex_vt20", n_x=2),
            fn_mat20: mk_log_stub("mat_vt20", n_x=2),
            0x0295df10: _log_sp_init("0295df10"),
            0x0295e000: _log_build("0295e000"),
            0x0295e160: mk_log_stub("0295e160", n_x=2),
            0x0295e7f0: mk_log_stub("0295e7f0", n_x=2),
            0x02955a40: _log_sp_init("02955a40"),
            0x02955b80: _log_build("02955b80"),
            0x02955d70: mk_log_stub("02955d70", n_x=2),
            0x02956e40: mk_log_stub("02956e40", n_x=2),
        }
        dr.run_case(f"02abca30_{case_i}", 0x02abca30, mb, stubs,
                    init_x={0: am, 1: mdl, 2: w2_val},
                    global_writes={grd_440: b"\x01"})

    for case_i, kind in enumerate([0, 1, 2, 3, 4, 5]):
        mb = MemBuilder()
        am = mb.alloc(0x100)
        mdl = mb.alloc(0x80)
        rs_arr = mb.alloc(0x10)
        mb.w32(rs_arr, 0x00010000 | kind)
        mb.w8(am + 0xed, 1); mb.w32(am + 0x70, 2); mb.w64(am + 0x78, rs_arr)
        mb.w32(am + 0x48, 2)
        m_arr = mb.alloc(0x30 * 2)
        mb.w64(am + 0x50, m_arr)
        mb.w16(m_arr + 0, kind); mb.w16(m_arr + 2, 1); mb.w16(m_arr + 0x18, 0); mb.w16(m_arr + 0x1a, 1)
        mb.w16(m_arr + 0x30, 0xFFFF)  # skipped
        anim = mb.alloc(0x40); avt = mb.alloc(0x50)
        st_a18, st_a20, st_a38 = STUB_BASE + 0x198, STUB_BASE + 0x19c, STUB_BASE + 0x1a0
        mb.w64(avt + 0x18, st_a18); mb.w64(avt + 0x20, st_a20); mb.w64(avt + 0x38, st_a38)
        mb.w64(anim, avt); mb.w64(m_arr + 0x10, anim)
        cb = mb.alloc(0x40); cb_vt = mb.alloc(0x40)
        st_c18, st_c20 = STUB_BASE + 0x1a4, STUB_BASE + 0x1a8
        mb.w64(cb_vt + 0x18, st_c18); mb.w64(cb_vt + 0x20, st_c20); mb.w64(cb, cb_vt)
        mb.w64(am + 0xc0, cb)
        u_ptrs = mb.alloc(0x10); unit0 = mb.alloc(0x20); x25 = mb.alloc(0x300)
        x25_vt = mb.alloc(0x20); st_rtti = STUB_BASE + 0x18c
        mb.w64(x25_vt, st_rtti); mb.w64(x25, x25_vt); mb.w64(x25 + 0xd8, 0x0641e000)
        mb.w8(x25 + 0x2e1, 0x55); mb.w8(x25 + 0x2e2, 2)
        mb.w64(unit0, x25); mb.w64(u_ptrs, unit0); mb.w64(mdl + 0x38, u_ptrs)
        stubs = {
            0x02abca30: mk_log_stub("02abca30", n_x=3),
            st_rtti: mk_log_stub("rtti", n_x=2, ret_x0=1),
            st_a18: mk_log_stub("a18", n_x=1),
            st_a20: mk_log_stub("a20", n_x=2),
            st_a38: mk_log_stub("a38", n_x=2),
            st_c18: mk_log_stub("c18", n_x=5),
            st_c20: mk_log_stub("c20", n_x=5),
        }
        dr.run_case(f"02abdb20_k{kind}", 0x02abdb20, mb, stubs,
                    init_x={0: am, 1: mdl}, global_writes={grd_440: b"\x01"})

    # 6. 0x02abd760 ModelAnim::calcShapeAnim
    for n_sh in (0, 1, 2):
        mb = MemBuilder()
        am = mb.alloc(0x100)
        mdl = mb.alloc(0x80)
        mb.w32(am + 0xb0, 2)
        slots_b8 = mb.alloc(0x20 * 2)
        u_idx_a = mb.alloc(0x10); mb.w16(u_idx_a, 0)
        mb.w32(slots_b8 + 8, 1); mb.w64(slots_b8 + 0x10, u_idx_a)
        mb.w64(am + 0xb8, slots_b8)
        mb.w32(am + 0x58, n_sh)
        arr60 = mb.alloc(0x98 * 2)
        mb.w64(am + 0x60, arr60)
        mb.w16(arr60 + 0, 0); mb.w16(arr60 + 2, 0); mb.w16(arr60 + 0x94, 1)
        mb.w16(arr60 + 0x98, 0xFFFF)
        u_ptrs = mb.alloc(0x10); unit0 = mb.alloc(0x20); x23 = mb.alloc(0x300)
        x23_vt = mb.alloc(0x200); st_rtti = STUB_BASE + 0x18c; st_1e0 = STUB_BASE + 0x1ac
        mb.w64(x23_vt, st_rtti); mb.w64(x23_vt + 0x1e0, st_1e0); mb.w64(x23, x23_vt)
        p168 = mb.alloc(0x10); s0 = mb.alloc(0x270); mb.w64(p168, s0); mb.w64(x23 + 0x168, p168)
        mb.w64(unit0, x23); mb.w64(u_ptrs, unit0); mb.w64(mdl + 0x38, u_ptrs)
        stubs = {
            st_rtti: mk_log_stub("rtti", n_x=2, ret_x0=1),
            0x02955310: mk_log_stub("02955310", n_x=2),
            0x0295fb70: mk_log_stub("0295fb70", n_x=1),
            st_1e0: mk_log_stub("x23_1e0", n_x=1, ret_x0=1),
            0x02955540: mk_log_stub("02955540", n_x=1),
            0x02955670: mk_log_stub("02955670", n_x=2),
        }
        dr.run_case(f"02abd760_n{n_sh}", 0x02abd760, mb, stubs,
                    init_x={0: am, 1: mdl}, global_writes={grd_440: b"\x01"})

    # 7. 0x02ab77a0 Model::calcAnimOnly + 0x02ab84e0 Model::calcPostAnim
    for b50, b283, flags in [(0, 0, 7), (1, 1, 7), (1, 3, 5), (1, 6, 3), (1, 7, 7)]:
        mb = MemBuilder()
        mdl = mb.alloc(0x300)
        ma = mb.alloc(0x100)
        mb.w64(mdl + 0x50, ma if b50 else 0)
        mb.w8(mdl + 0x283, b283)
        mb.w32(mdl + 0x40, 1)
        u_arr = mb.alloc(0x10); unit0 = mb.alloc(0x20); obj0 = mb.alloc(0x40)
        ovt = mb.alloc(0x280); st_260 = STUB_BASE + 0x1ec; mb.w64(ovt + 0x260, st_260)
        mb.w64(obj0, ovt); mb.w64(unit0, obj0); mb.w64(u_arr, unit0); mb.w64(mdl + 0x48, u_arr)
        stubs = {
            0x02abd050: mk_log_stub("02abd050", n_x=2, ret_x0=0),
            0x02abdb20: mk_log_stub("02abdb20", n_x=2, ret_x0=0),
            0x02abd760: mk_log_stub("02abd760", n_x=2, ret_x0=0),
            0x02ab7c60: mk_log_stub("02ab7c60", n_x=2, ret_x0=0),
            0x02ab7990: mk_log_stub("02ab7990", n_x=2, ret_x0=0),
            st_260: mk_log_stub("obj_260", n_x=1, ret_x0=0),
        }
        dr.run_case(f"02ab77a0_{b50}_{b283}_{flags}", 0x02ab77a0, mb, stubs, init_x={0: mdl, 1: mdl, 2: flags})
        dr.run_case(f"02ab84e0_{b50}_{b283}_{flags}", 0x02ab84e0, mb, stubs, init_x={0: mdl})

    # 8. 0x02b2b6f0 ModelUnit::updateMatFlags + 0x02b2bd00 ModelUnit::refreshDirty
    # Covers the fixed fccmp branch (b6&8 == 0 vs != 0, s0 <= 0 vs > 0) + all w25 modes!
    for case_i, (b50_f0, b50_f6, s0_val, x26_bits, n_views) in enumerate([
        (0x00000001, 0x00, 1.0,  0x0010, 2),
        (0x00000001, 0x08, 0.5,  0x001c, 2),
        (0x00000001, 0x08, 0.0,  0x01e0, 2),
        (0x00000001, 0x00, 0.0,  0x0003, 2),  # tests fccmp: (b6&8)==0 && s0==0 -> w12 MUST be 4!
        (0x00000001, 0x00, -1.0, 0x0002, 2),  # tests fccmp: (b6&8)==0 && s0<0  -> w12 MUST be 4!
        (0x00000002, 0x00, 1.0,  0x0010, 1),
        (0x00000080, 0x00, 1.0,  0x0000, 1),
        (0x00000100, 0x00, 1.0,  0x0000, 1),
        (0x00000020, 0x00, 1.0,  0x0000, 1),
        (0x00000000, 0x00, 1.0,  0x0000, 1),
    ]):
        mb = MemBuilder()
        mu = mb.alloc(0x100)
        vt = mb.alloc(0x240)
        m_arr = mb.alloc(0x40)
        f_arr = mb.alloc(0x60)
        st_218, st_190 = STUB_BASE + 0x1b0, STUB_BASE + 0x1c0
        mb.w64(vt + 0x218, st_218)
        mb.w64(vt + 0x190, st_190)
        mb.w64(mu, vt)
        mb.w64(mu + 0x40, f_arr)
        mb.w64(mu + 0x50, m_arr)
        mb.w8(mu + 0xb1, 0x05)
        mb.w16(mu + 0xb4, 1)
        mb.w32(m_arr + 0, b50_f0)
        mb.w8(m_arr + 6, b50_f6)
        for vi in range(n_views):
            mb.w16(f_arr + vi * 0x0c + 2, x26_bits)
        stubs = {
            st_218: mk_log_stub("getNumViews", n_x=1, ret_x0=n_views),
            st_190: mk_log_stub("getFade", n_x=3, ret_x0=0, ret_s0=f32_bits(s0_val)),
        }
        dr.run_case(f"02b2b6f0_{case_i}", 0x02b2b6f0, mb, stubs, init_x={0: mu, 1: 0})
        if case_i < 3:
            # 0x02b2bd00 wrapper
            st_b8 = STUB_BASE + 0x1c4
            mb.w64(vt + 0xb8, st_b8)
            mb.w16(m_arr + 6, 0x1f3)  # dirty bit 1 + flag bits
            mb.w16(m_arr + 8, 0x000a)
            mb.w8(f_arr + 0, 2); mb.w8(f_arr + 4, 0x14)
            stubs_bd = dict(stubs)
            stubs_bd[st_b8] = mk_log_stub("getNumMat", n_x=1, ret_x0=1)
            stubs_bd[0x02b2b6f0] = mk_log_stub("02b2b6f0", n_x=2, ret_x0=0)
            dr.run_case(f"02b2bd00_{case_i}", 0x02b2bd00, mb, stubs_bd, init_x={0: mu})

    # 9. 0x02b20340 ModelSceneEnv::submitRefl
    for case_i, (flag2, n_planes, n_shapes) in enumerate([(0, 2, 2), (1, 2, 2), (1, 2, 0), (0, 0, 1)]):
        mb = MemBuilder()
        env = mb.alloc(0x900)
        mu = mb.alloc(0x100)
        pool = mb.alloc(0x200)
        q0 = mb.alloc(0x80)
        q1 = mb.alloc(0x80)
        shp_ptrs = mb.alloc(0x20)
        m_arr = mb.alloc(0x40)
        mb.w8(env + 0x0a, 2)
        mb.w8(env + 0x0c, n_planes)
        mb.w32(env + 0x18, 0)
        mb.w32(env + 0x38, 16)
        mb.w64(env + 0x40, pool)
        mb.w64(env + 0x78, q0); mb.w32(env + 0x84, 0)
        mb.w64(env + 0xb8, q1); mb.w32(env + 0xc4, 0)
        mb.w64(env + 0xe0, mb.alloc(0x900))
        sph = mb.alloc(0x20)
        mb.wf32(sph + 0x0c, 2.5)
        mb.w64(mu + 0x38, sph)
        if case_i == 2:
            mb.w64(mu + 0x10, mb.alloc(0xa0))
        mb.w8(mu + 0xb0, 3)
        mb.w16(mu + 0xb6, n_shapes)
        mb.w64(mu + 0x08, shp_ptrs)
        mb.w64(mu + 0x50, m_arr)
        mb.w8(m_arr + 0, 0x04)
        mb.w8(m_arr + 0x0c, 0x08)
        st_s18 = STUB_BASE + 0x1d0
        svt = mb.alloc(0x40)
        mb.w64(svt + 0x18, st_s18)
        for si in range(n_shapes):
            sh = mb.alloc(0x40)
            mb.w64(shp_ptrs + si * 8, sh)
            mb.w64(sh, svt)
            mb.w32(sh + 0x10, 0x100 + si)
            mb.w16(sh + 0x16, si)
            mb.w8(sh + 0x18, 2 if si == 1 else 0)
        stubs = {
            0x01741bb0: mk_log_stub("01741bb0", n_x=3, ret_x0=1),
            0x02b209b0: mk_log_stub("02b209b0", n_x=2, n_s=1, ret_x0=1),
            st_s18: mk_log_stub("shp_vt18", n_x=1, ret_x0=2),
        }
        dr.run_case(
            f"02b20340_{case_i}", 0x02b20340, mb, stubs,
            init_x={0: env, 1: mu, 2: flag2}, check_x0_w32=True,
        )
    print("  [PASS] Section 4: Job #1 thunk + 11 hot callees (43 cases)")


# ============================================================================
# Reusable stack-safe stub helper for Sections 5-8
# ============================================================================

def mk_stub_ex(tag: str, n_x: int = 2, n_s: int = 0, ret=0, extra_fn=None, rec_x8: bool = False):
    def _stub(pc, xs, s_bits, sp, rmem, wmem, trace):
        rec = [tag]
        rec.extend(xs[:n_x])
        if rec_x8:
            rec.append(("x8_is_stack", STACK_BASE <= xs[8] < STACK_BASE + STACK_SIZE))
        if n_s:
            rec.append(tuple(s_bits[:n_s]))
        r = ret
        if extra_fn is not None:
            out = extra_fn(pc, xs, s_bits, sp, rmem, wmem, rec)
            if out is not None:
                r = out
        trace.append(tuple(rec))
        return r
    return _stub


# ============================================================================
# SECTION 5: Job #2 (0x02af3540 — 19 functions + 5 pure-ret COLD stubs)
# ============================================================================

def test_section5_job2(dr: DiffRunner):
    rng = random.Random(505)

    # 1..5: 5 pure-ret COLD stubs
    for pc in (0x02a69780, 0x02a93a20, 0x02a8f6c0, 0x02a88870, 0x02acd1c0):
        mb = MemBuilder()
        dr.run_case(f"noop_0x{pc:08x}", pc, mb, {}, init_x={0: 0x06410000, 1: 42})

    # 6. 0x02b3f3d0 (DynamicLightMgr::applyLights)
    for fl in (0, 2, 6):
        mb = MemBuilder()
        mgr = mb.alloc(0x80)
        c0 = mb.alloc(0x10); c1 = mb.alloc(0x10)
        dst = mb.alloc(0x80); x19 = mb.alloc(0x450)
        o28 = mb.alloc(0x40); o30 = mb.alloc(0x40)
        vt_o = mb.alloc(0xc0); fn_a0 = STUB_BASE + 0x500
        mb.w64(vt_o + 0xa0, fn_a0)
        mb.w64(o28, vt_o); mb.w64(o30, vt_o)
        mb.w64(dst + 0x28, o28); mb.w64(dst + 0x30, o30)
        mb.w32(mgr + 8, 3); mb.w32(mgr + 0x0c, 2)
        arr = mb.alloc(0x58 * 6)
        mb.w64(mgr + 0x10, arr)
        mb.w32(mgr + 0x18, 2); mb.w32(mgr + 0x1c, 1); mb.w32(mgr + 0x20, 0)
        for i in range(6):
            e = arr + i * 0x58
            mb.w32(e + 0x3c, fl)
            mb.wf32(e + 0x2c, 1.5); mb.wf32(e + 0x30, 2.5)
            mb.wf32(e + 0x34, -1.0 if i == 1 else (float("nan") if i == 3 else 0.5))
            mb.w32(e + 0x40, 100 + i)
            mb.wf32(e + 0x50, 0.25); mb.wf32(e + 0x54, 0.75)
        stubs = {
            0x029e6f40: mk_stub_ex("029e6f40", n_x=2),
            0x02a2fd50: mk_stub_ex("02a2fd50", n_x=6, n_s=2),
            0x02a2fe90: mk_stub_ex("02a2fe90", n_x=7, n_s=4),
            fn_a0: mk_stub_ex("vt_a0", n_x=3),
        }
        dr.run_case(f"02b3f3d0_fl{fl}", 0x02b3f3d0, mb, stubs,
                    init_x={0: mgr, 1: c0, 2: c1, 3: dst, 4: x19})

    # 7. 0x02b1ce20 (ModelSceneLight::calcLightPrePass)
    for en in (0, 1):
        mb = MemBuilder()
        sc = mb.alloc(0x700)
        p8 = mb.alloc(0xa00)
        mb.w64(sc + 8, p8)
        mb.w8(p8 + 0x5d0, en)
        mb.w8(p8 + 0x950, 1)
        lpp = mb.alloc(0x60)
        mb.w64(sc + 0x440, lpp if en else 0)
        vt_c = mb.alloc(0xc0); fn_a0 = STUB_BASE + 0x504; fn_68 = STUB_BASE + 0x508
        mb.w64(vt_c + 0xa0, fn_a0); mb.w64(vt_c + 0x68, fn_68)
        for off in (0x28, 0x30, 0x38):
            co = mb.alloc(0x40); mb.w64(co, vt_c); mb.w64(lpp + off, co)
        vt_lt = mb.alloc(0xd0); fn_b8 = STUB_BASE + 0x50c
        mb.w64(vt_lt + 0xb8, fn_b8)
        for lo, h_off, p_off in ((0x468, 0x33c, 0x328), (0x470, 0x36c, 0x358), (0x478, 0x484, 0x470)):
            lst = mb.alloc(0x60)
            mb.w32(lst + 0x18, 1)
            la = mb.alloc(0x10)
            lt = mb.alloc(0x500); mb.w64(lt, vt_lt)
            mb.w16(lt + h_off, 5); mb.w64(lt + p_off, 1); mb.w8(lt + 0x58, 1)
            mb.w64(la, lt); mb.w64(lst + 0x20, la)
            mb.w64(sc + lo, lst)
        env = mb.alloc(0x40)
        mb.w32(env + 0x18, 4)
        rng_a = mb.alloc(0x20); mb.w16(rng_a, 0); mb.w16(rng_a + 2, 1)
        mb.w64(env + 0x20, rng_a)
        o_arr = mb.alloc(0x20)
        eobj = mb.alloc(0x80); vt_e = mb.alloc(0x60); fn_48 = STUB_BASE + 0x510
        mb.w64(vt_e + 0x48, fn_48); mb.w64(eobj, vt_e); mb.w8(eobj + 0x58, 1)
        mb.w64(o_arr, eobj); mb.w64(env + 0x30, o_arr)
        mb.w64(sc + 0x458, env)
        vt_cb = mb.alloc(0x20); fn_cb0 = STUB_BASE + 0x514; fn_cb10 = STUB_BASE + 0x518
        mb.w64(vt_cb + 0, fn_cb0); mb.w64(vt_cb + 0x10, fn_cb10)
        mb.w64(sc + 0x680, vt_cb)
        mb.wf32(sc + 0x628, 1.0); mb.wf32(sc + 0x648, 2.0)
        x20 = mb.alloc(0x360); mb.w64(x20 + 0x340, mb.alloc(0x40))

        tid_a = dr.read_nso_u64(0x0431aab0)
        tid_b = dr.read_nso_u64(0x0431aab8)
        grd_a = dr.read_nso_u64(0x0431aaf0)
        grd_b = dr.read_nso_u64(0x0431ab18)
        tid_buf = mb.alloc(0x10)
        gw = {
            tid_a: struct.pack("<Q", tid_buf),
            tid_b: struct.pack("<Q", tid_buf),
            grd_a: b"\x01",
            grd_b: b"\x01",
        }
        def _st_3f3d0(pc, xs, sb, sp, rm, wm, tr):
            tr.append(("02b3f3d0", xs[0], rm(xs[1], 4), rm(xs[2], 4), xs[3], xs[4]))
            wm(xs[1], struct.pack("<I", struct.unpack("<I", rm(xs[1], 4))[0] + 1))
            return 0
        def _st_cb0(pc, xs, sb, sp, rm, wm, tr):
            p0, p1, p2 = struct.unpack("<QQQ", rm(xs[1], 24))
            tr.append(("cb0", xs[0], rm(p0, 4), rm(p1, 4), rm(p2, 4)))
            return 0
        stubs = {
            0x029a25a0: mk_stub_ex("cs_lock", n_x=1),
            0x029a25c0: mk_stub_ex("cs_unlock", n_x=1),
            fn_b8: mk_stub_ex("lt_b8", n_x=3, n_s=2),
            fn_a0: mk_stub_ex("vt_a0", n_x=3),
            fn_68: mk_stub_ex("vt_68", n_x=2),
            fn_48: mk_stub_ex("rtti48", n_x=2, ret=1),
            fn_cb10: mk_stub_ex("cb10", n_x=1, ret=1),
            fn_cb0: _st_cb0,
            0x02af57b0: mk_stub_ex("02af57b0", n_x=2, n_s=2),
            0x02af5b10: mk_stub_ex("02af5b10", n_x=2),
            0x02b3f3d0: _st_3f3d0,
            0x02a2e9c0: mk_stub_ex("02a2e9c0", n_x=1),
        }
        dr.run_case(f"02b1ce20_en{en}", 0x02b1ce20, mb, stubs,
                    init_x={0: sc, 1: x20}, global_writes=gw)

    # 8. 0x02a2eda0 (LightPrePass::updateViewUBO)
    for f50 in (0.0, -1.0, 2.5):
        mb = MemBuilder()
        lpp = mb.alloc(0x60)
        mb.w32(lpp + 0x18, 2)
        v_arr = mb.alloc(0x9b8 * 2)
        mb.w64(lpp + 0x20, v_arr)
        mb.wf32(lpp + 0x50, f50)
        vt_u = mb.alloc(0x40); fn_u20 = STUB_BASE + 0x520
        mb.w64(vt_u + 0x20, fn_u20)
        v0 = v_arr
        mb.w64(v0 + 0x238, vt_u)
        mb.w64(v0 + 0x248, 0x08400000)
        mb.w32(v0 + 0x250, 0x100); mb.w32(v0 + 0x254, 0x200)
        mb.w64(v0 + 0x258, 0x08500000); mb.w64(v0 + 0x260, 0x08600000)
        mb.w32(v0 + 0x268, 0x120); mb.w8(v0 + 0x271, 1); mb.w16(v0 + 0x272, 2)
        mb.wf32(v0 + 0x9b0, 3.0); mb.wf32(v0 + 0x0f4, 0.5)
        mb.w32(v0 + 0x0e0, 0x11); mb.w32(v0 + 0x9a0, 0x22)
        mb.w32(v0 + 0x9a4, 0x33); mb.w32(v0 + 0x9a8, 0x44)
        mb.w32(v0 + 0x9ac, 0x55); mb.w32(v0 + 0x998, 0x66); mb.w32(v0 + 0x99c, 0x77)
        vt_s = mb.alloc(0x40); fn_s38 = STUB_BASE + 0x524
        mb.w64(vt_s + 0x38, fn_s38)
        for off in (0x28, 0x30, 0x38):
            so = mb.alloc(0x20); mb.w64(so, vt_s); mb.w64(lpp + off, so)
        mb.w32(lpp + 0x40, 2)
        ea = mb.alloc(0x10); so2 = mb.alloc(0x20); mb.w64(so2, vt_s)
        mb.w64(ea, so2); mb.w64(ea + 8, 0)
        mb.w64(lpp + 0x48, ea)
        def _st_daa30(pc, xs, sb, sp, rm, wm, tr):
            pay = rm(xs[3], 16) if STACK_BASE <= xs[3] < STACK_BASE + STACK_SIZE else xs[3]
            tr.append(("029daa30", xs[0], xs[1], xs[2], pay, xs[4], xs[5]))
            return 0
        def _st_c3a70(pc, xs, sb, sp, rm, wm, tr):
            tr.append(("029c3a70", rm(xs[0], 0x18), xs[1]))
            return 0
        stubs = {
            fn_u20: mk_stub_ex("u20", n_x=1, ret=0x10),
            0x029daa30: _st_daa30,
            0x029c3a70: _st_c3a70,
            fn_s38: mk_stub_ex("s38", n_x=3),
        }
        dr.run_case(f"02a2eda0_f{f50}", 0x02a2eda0, mb, stubs, init_x={0: lpp, 1: 0})

    # 9. 0x02b1d5f0 (ModelSceneLight::calcViewLight)
    for has_l in (0, 1):
        mb = MemBuilder()
        sc = mb.alloc(0x600); vw = mb.alloc(0x400)
        p8 = mb.alloc(0x600); mb.w64(sc + 8, p8)
        mb.w8(p8 + 0x530, has_l); mb.w8(p8 + 0x470, has_l); mb.w8(p8 + 0x5d0, has_l)
        if has_l:
            p418 = mb.alloc(0x900); mb.wf32(p418 + 0x8b8, 512.0); mb.wf32(p418 + 0x8bc, 8.0)
            mb.w64(sc + 0x418, p418)
            mb.w64(sc + 0x448, mb.alloc(0x40))
            mb.w64(sc + 0x440, mb.alloc(0x40))
        mb.w32(sc + 0x560, 0 if has_l else 0xFFFFFFFF)
        mb.w32(sc + 0x5e0, 0 if has_l else 0xFFFFFFFF)
        env = mb.alloc(0x40); mb.w32(env + 0x18, 2)
        ra = mb.alloc(0x10); mb.w16(ra, 0); mb.w16(ra + 2, 1); mb.w64(env + 0x20, ra)
        oa = mb.alloc(0x10); lo = mb.alloc(0x220); vt_l = mb.alloc(0x60); fn_48 = STUB_BASE + 0x528
        mb.w64(vt_l + 0x48, fn_48); mb.w64(lo, vt_l); mb.wf32(lo + 0x1a0, 0.85)
        mb.w32(lo + 0x200, 2); dv = mb.alloc(0x20)
        mb.wf32(dv, 3.0); mb.wf32(dv + 4, 4.0); mb.wf32(dv + 8, 0.0)
        mb.w64(lo + 0x208, dv); mb.w64(oa, lo); mb.w64(env + 0x30, oa)
        mb.w64(sc + 0x458, env); mb.w64(sc + 0x460, env)
        tid_p = dr.read_nso_u64(0x042e8520)
        grd_p = dr.read_nso_u64(0x042e8528)
        tid_b = mb.alloc(0x10)
        stubs = {
            0x02a536c0: mk_stub_ex("02a536c0", n_x=4),
            0x02a2eda0: mk_stub_ex("02a2eda0", n_x=2),
            fn_48: mk_stub_ex("rtti48", n_x=2, ret=1),
            0x02ae0d10: mk_stub_ex("02ae0d10", n_x=1),
        }
        dr.run_case(f"02b1d5f0_l{has_l}", 0x02b1d5f0, mb, stubs,
                    init_x={0: sc, 1: vw},
                    global_writes={tid_p: struct.pack("<Q", tid_b), grd_p: b"\x01"})

    # 10. 0x02b25290 (ModelSceneShadow::setupClipPlanes_)
    for mask in (0, 0x5, 0xF):
        mb = MemBuilder()
        sh = mb.alloc(0x1700); ds = mb.alloc(0x300)
        p8 = mb.alloc(0x1900); mb.w64(sh + 8, p8)
        mb.w32(p8 + 0x16c0, mask)
        mb.w8(p8 + 0x1820, mask & 1)
        for k, off in enumerate((0x1700, 0x1728, 0x1750, 0x1778)):
            mb.wf32(p8 + off + 0, 1.0 + k); mb.wf32(p8 + off + 4, 2.0)
            mb.wf32(p8 + off + 8, -0.5); mb.wf32(p8 + off + 12, 10.0)
        mb.w32(sh + 0x1638, 2)
        ea = mb.alloc(0x40); mb.w8(ea + 0x10, 1); mb.w8(ea + 0x14 + 0x10, 0)
        mb.w64(sh + 0x1640, ea)
        def _st_23d0(pc, xs, sb, sp, rm, wm, tr):
            tr.append(("02aa23d0", xs[0], rm(xs[1], 0x10)))
            return 0
        stubs = {
            0x02aa1380: mk_stub_ex("02aa1380", n_x=3),
            0x02aa23d0: _st_23d0,
            0x02aa1310: mk_stub_ex("02aa1310", n_x=1),
            0x02aa2440: mk_stub_ex("02aa2440", n_x=1),
        }
        dr.run_case(f"02b25290_m{mask}", 0x02b25290, mb, stubs,
                    init_x={0: sh, 1: ds, 5: 0x06410000, 6: 0x06420000})

    # 11. 0x02b255c0 (ModelSceneShadow::calcExtraShadowViews_)
    for rot in (0, 1):
        for ortho in (0, 1):
            mb = MemBuilder()
            sh = mb.alloc(0x1700); vw = mb.alloc(0x400)
            p8 = mb.alloc(0x1c00); mb.w64(sh + 8, p8)
            mb.w8(p8 + 0x1968 + 0x18, 2); mb.wf32(p8 + 0x1968 + 0x58, 0.5); mb.wf32(p8 + 0x1968 + 0xd8, 50.0)
            mb.w64(vw + 0x18, mb.alloc(0x200))
            csrc = mb.alloc(0x100); mb.w64(vw + 0x3d0, csrc); mb.w64(csrc + 0x78, 0x06450000)
            mb.w8(sh + 0x43c, 8 if rot else 0)
            mb.w32(sh + 0x1628, 1)
            ea = mb.alloc(0x80); mb.w64(sh + 0x1630, ea)
            lt = mb.alloc(0x200); mb.w32(lt + 0x1a0, 1); mb.w8(lt + 0x180, 1)
            mb.w64(ea + 0x30, lt)
            mb.w8(ea + 0x38, rot); mb.wf32(ea + 0x3c, 1.0); mb.wf32(ea + 0x40, 2.0); mb.wf32(ea + 0x44, 3.0)
            mb.wf32(ea + 0x48, 0.3); mb.wf32(ea + 0x4c, 0.5); mb.wf32(ea + 0x50, 0.7)
            mb.w8(ea + 0x54, ortho)
            mb.wf32(ea + 0x58, 0.1); mb.wf32(ea + 0x5c, 100.0); mb.wf32(ea + 0x60, 1.5); mb.wf32(ea + 0x64, 1.0)
            ds = mb.alloc(0x1010); mb.w32(ea + 0, 1); mb.w64(ea + 8, ds)
            mb.w32(ds + 0x238, 1); mb.w64(ds + 0x318, mb.alloc(0x20))
            mb.w64(ds + 0x378, mb.alloc(0x400)); mb.w64(ds + 0x550, 0x06460000)
            co = mb.alloc(0x80); vt_co = mb.alloc(0x40); fn_c20 = STUB_BASE + 0x52c
            mb.w64(vt_co + 0x20, fn_c20); mb.w64(co, vt_co)
            mb.w32(ea + 0x10, 1); mb.w64(ea + 0x18, co)
            po = mb.alloc(0x100); mb.w32(ea + 0x20, 1); mb.w64(ea + 0x28, po)

            mat_init = struct.pack("<12f", 1, 0, 0, 10, 0, 1, 0, 20, 0, 0, 1, 30)
            mat44_src = mb.alloc(0x40)
            mb.wbytes(mat44_src, struct.pack("<16f", *[float(k + 1) for k in range(16)]))
            def _st_57e0(pc, xs, sb, sp, rm, wm, tr):
                tr.append(("02af57e0", xs[0]))
                wm(xs[1], mat_init)
                return 0
            def _st_59b0(pc, xs, sb, sp, rm, wm, tr):
                tr.append(("02af59b0", xs[0]))
                wm(xs[1], struct.pack("<16f", *[float(k) for k in range(16)]))
                return 0
            def _st_2830(pc, xs, sb, sp, rm, wm, tr):
                tr.append(("02aa2830", xs[0], rm(xs[1], 0x30), rm(xs[2], 0x40)))
                return 0
            stubs = {
                0x02af57e0: _st_57e0,
                0x0320e580: mk_stub_ex("sinf", n_x=0, n_s=1, extra_fn=lambda a, xs, sb, sp, rm, wm, rec: (None, f32_bits(math.sin(bits_f32(sb[0]))))),
                0x0320e590: mk_stub_ex("cosf", n_x=0, n_s=1, extra_fn=lambda a, xs, sb, sp, rm, wm, rec: (None, f32_bits(math.cos(bits_f32(sb[0]))))),
                0x029a7220: mk_stub_ex("029a7220", n_x=0, n_s=4),
                0x029a6c70: mk_stub_ex("029a6c70", n_x=0, ret=mat44_src),
                0x029a6c50: mk_stub_ex("029a6c50", n_x=0),
                0x02af59b0: _st_59b0,
                0x02aa2830: _st_2830,
                0x02a25050: mk_stub_ex("02a25050", n_x=1, ret=0x06455000),
                0x02b25290: mk_stub_ex("02b25290", n_x=7),
                fn_c20: mk_stub_ex("c20", n_x=2),
                0x029a7de0: mk_stub_ex("029a7de0", n_x=3),
                0x02ade860: mk_stub_ex("02ade860", n_x=5),
                0x02af5ab0: mk_stub_ex("02af5ab0", n_x=4),
            }
            dr.run_case(f"02b255c0_r{rot}_o{ortho}", 0x02b255c0, mb, stubs, init_x={0: sh, 1: vw})

    # 12. 0x02b25a10 (ModelSceneShadow::calcViewShadowUBO — NEVER skipped!)
    for has_casc in (0, 1):
        for fma_on in (0, 1):
            mb = MemBuilder()
            sh = mb.alloc(0x1700); vw = mb.alloc(0x400)
            p8 = mb.alloc(0x1c00); mb.w64(sh + 8, p8)
            mb.w8(sh + 0x43c, 1); mb.w8(p8 + 0x510, 1)
            mb.wf32(sh + 0x1340, -1.0); mb.wf32(sh + 0x1344, -2.0); mb.wf32(sh + 0x1348, -3.0)
            mb.wf32(sh + 0x134c,  1.0); mb.wf32(sh + 0x1350,  2.0); mb.wf32(sh + 0x1354,  3.0)
            mb.w8(p8 + 0xa10, has_casc); mb.w8(p8 + 0x4d0, 1); mb.w8(p8 + 0x1660, 0)
            mb.w8(p8 + 0x1840, fma_on); mb.w8(p8 + 0x1b00, fma_on)
            mb.wf32(p8 + 0x17a0, 2.0)
            mb.w32(sh + 0x550, 1); mb.w8(sh + 0x558, 1); mb.wf32(sh + 0x55c, 0.25)
            ds = mb.alloc(0x1010); mb.w32(sh + 0x478, 1); mb.w64(sh + 0x480, ds)
            mb.w32(ds + 0x238, 3); mb.w32(ds + 0x3e8, 1024); mb.w32(ds + 0x408, 1024)
            c_arr = mb.alloc(0x5d0 * 4); mb.w32(ds + 0x370, 4); mb.w64(ds + 0x378, c_arr)
            for ci in range(4):
                for k in range(16):
                    mb.wf32(c_arr + ci * 0x5d0 + 0x2e0 + k * 4, rng.uniform(-2.0, 2.0))
            d318 = mb.alloc(0x20)
            for ci in range(5):
                mb.wf32(d318 + ci * 4, (ci + 1) * 10.0)
            mb.w64(ds + 0x318, d318)
            vm = mb.alloc(0x500); mb.w64(vw + 0x18, vm)
            for k in range(12):
                mb.wf32(vm + 0x30 + k * 4, rng.uniform(-2.0, 2.0))
            mb.w32(sh + 0x1618, 2)
            va = mb.alloc(0x7e8 * 2); mb.w64(sh + 0x1620, va)
            mb.w8(va + 0x5a8, 0)
            v1 = va + 0x7e8
            mb.w8(v1 + 0x5a8, 1)
            mb.wf32(v1 + 0x4d8, -0.0 if fma_on == 0 else 0.6)
            mb.wf32(v1 + 0x59c, float("nan") if (has_casc == 0 and fma_on == 0) else 0.8)
            for ro in (0x550, 0x560, 0x580):
                for k in range(4):
                    mb.wf32(v1 + ro + k * 4, rng.uniform(-2.0, 2.0))
            def _st_a80(pc, xs, sb, sp, rm, wm, tr):
                pay = rm(xs[2], 0x40) if STACK_BASE <= xs[2] < STACK_BASE + STACK_SIZE else hex(xs[2])
                tr.append(("02ae0a80", xs[0], xs[1], pay))
                return 0
            def _st_9b0(pc, xs, sb, sp, rm, wm, tr):
                tr.append(("02ae09b0", xs[0], rm(xs[1], 8), tuple(sb[:4])))
                return 0
            def _st_bf0(pc, xs, sb, sp, rm, wm, tr):
                tr.append(("02ae0bf0", xs[0], rm(xs[1], 0x30), rm(xs[2], 0x30), tuple(sb[:2])))
                return 0
            stubs = {
                0x02ae0b00: mk_stub_ex("02ae0b00", n_x=2),
                0x02ae0b70: mk_stub_ex("02ae0b70", n_x=3),
                0x02ae0a80: _st_a80,
                0x02ae09b0: _st_9b0,
                0x02ae0bf0: _st_bf0,
            }
            dr.run_case(f"02b25a10_c{has_casc}_f{fma_on}", 0x02b25a10, mb, stubs, init_x={0: sh, 1: vw})

    # 13. 0x02b21260 & 14. 0x02b20fe0
    for w2 in (0, 1):
        for has_b0 in (0, 1):
            mb = MemBuilder()
            pf = mb.alloc(0x300); vw = mb.alloc(0x40); p8 = mb.alloc(0xa00)
            mb.w64(pf + 8, p8); mb.w8(p8 + 0x950, 1); mb.w8(p8 + 0x8b0, 1)
            mb.w8(p8 + 0x970, 1); mb.w8(p8 + 0x930, 1); mb.w8(p8 + 0x8f0, 1)
            mb.w8(pf + 0x278, 1)
            p2c0 = mb.alloc(0x60); mb.w32(p2c0 + 8, 2); mb.w64(p2c0 + 0x10, mb.alloc(0x300))
            mb.w64(pf + 0x2c0, p2c0)
            p288 = mb.alloc(0x800); mb.w8(p288 + 0x7d8, 1); mb.w32(p288 + 8, 1); mb.w32(p288 + 0x438, 2)
            mb.w32(p288 + 0x5c0, 2); mb.w64(p288 + 0x5c8, mb.alloc(0x1100))
            mb.w64(pf + 0x288, p288)
            p2a8 = mb.alloc(0x2400); mb.w8(p2a8 + 0x218, 1); mb.w8(p2a8 + 0x23f8, 0x10)
            mb.w64(pf + 0x2a8, p2a8)
            p2a0 = mb.alloc(0x200); mb.w8(p2a0 + 0x48, 1); mb.w32(p2a0 + 0x180, 2)
            mb.w64(p2a0 + 0x188, mb.alloc(0x1000))
            mb.w64(pf + 0x2a0, p2a0)
            if has_b0:
                p2b0 = mb.alloc(0x400); mb.w32(p2b0 + 0x1a8, 2); mb.w64(p2b0 + 0x1b0, mb.alloc(0x1500))
                mb.w64(pf + 0x2b0, p2b0)
            p2b8 = mb.alloc(0x200); mb.w32(p2b8 + 0x1e0, 2); mb.w64(p2b8 + 0x1e8, mb.alloc(0x1800))
            mb.w64(pf + 0x2b8, p2b8)
            v18 = mb.alloc(0x200); mb.wf32(v18 + 0x140, 0.1); mb.wf32(v18 + 0x144, 100.0)
            mb.w64(vw + 0x18, v18)
            stubs13 = {
                0x02a697a0: mk_stub_ex("02a697a0", n_x=2, n_s=2),
                0x02a988b0: mk_stub_ex("02a988b0", n_x=3),
                0x02a95500: mk_stub_ex("02a95500", n_x=3),
            }
            dr.run_case(f"02b21260_w{w2}_b{has_b0}", 0x02b21260, mb, stubs13, init_x={0: pf, 1: vw, 2: w2})
            def _st_1dcb0(pc, xs, sb, sp, rm, wm, tr):
                tr.append(("02b1dcb0", xs[0], rm(xs[1], 4), xs[2]))
                wm(xs[1], struct.pack("<I", 0x42))
                return 0
            stubs14 = {
                0x02a93a10: mk_stub_ex("02a93a10", n_x=1),
                0x02b1dcb0: _st_1dcb0,
                0x02a988a0: mk_stub_ex("02a988a0", n_x=1),
                0x02a954f0: mk_stub_ex("02a954f0", n_x=1),
                0x02a9c170: mk_stub_ex("02a9c170", n_x=1),
            }
            dr.run_case(f"02b20fe0_w{w2}_b{has_b0}", 0x02b20fe0, mb, stubs14, init_x={0: pf, 1: vw, 2: w2})

    # 15. 0x02b09500 (ALL 4 switch cases + default + b14 boundary values!)
    for mode in (0, 1, 2, 3, 4):
        for b14 in (0, 2, 3, 12, 13, 15, 16, 31, 40):
            mb = MemBuilder()
            o = mb.alloc(0xc0)
            mb.w32(o + 0x10, 0x105 if (b14 & 1) else 0x307)
            mb.w8(o + 0x14, b14); mb.w8(o + 0x15, mode)
            mb.w32(o + 0x18, 0x1234); mb.w64(o + 0x30, 0x0000000500000000)
            mb.w64(o + 0xb8, 0x06410000)
            stubs = {0x02ae0e70: mk_stub_ex("02ae0e70", n_x=6), 0x02a781c0: mk_stub_ex("02a781c0", n_x=1)}
            dr.run_case(f"02b09500_m{mode}_b{b14}", 0x02b09500, mb, stubs,
                        init_x={0: o, 1: 0x06420000, 2: 0 if mode == 0 else 0x06430000})

    # 16. 0x02a6cb50 & 17. 0x02a6c9c0
    fn_bufmap = STUB_BASE + 0x530
    slot_bm = dr.read_nso_u64(0x042e7060)
    for en in (0, 1):
        mb = MemBuilder()
        oq = mb.alloc(0xc0); mb.w8(oq, en); mb.w8(oq + 0xa4, 1)
        mb.w32(oq + 0x90, 2)
        va = mb.alloc(0xc8 * 2); mb.w64(oq + 0x98, va)
        vt_u = mb.alloc(0x40); fn_u20 = STUB_BASE + 0x534; mb.w64(vt_u + 0x20, fn_u20)
        mb.w64(va + 0x50, vt_u); mb.w32(va + 0x68, 0x20); mb.w64(va + 0x70, 0x06480000)
        mb.w32(va + 0x80, 0x40); mb.w16(va + 0x8a, 2)
        m34 = mb.alloc(0x30); m44 = mb.alloc(0x40)
        for k in range(12): mb.wf32(m34 + k * 4, rng.uniform(-2.0, 2.0))
        for k in range(16): mb.wf32(m44 + k * 4, rng.uniform(-2.0, 2.0))
        def _st_58f00(pc, xs, sb, sp, rm, wm, tr):
            tr.append(("01058f00", xs[1]))
            wm(xs[0], struct.pack("<12f", *[float(k) for k in range(12)]))
            return 0
        def _st_fl(pc, xs, sb, sp, rm, wm, tr):
            tr.append(("029c3a70", rm(xs[0], 0x18), xs[1]))
            return 0
        stubs = {
            0x01058f00: _st_58f00,
            fn_u20: mk_stub_ex("u20", n_x=1, ret=0x10),
            fn_bufmap: mk_stub_ex("bufmap", n_x=1, ret=0x08000000),
            0x029daa30: mk_stub_ex("029daa30", n_x=6),
            0x029c3a70: _st_fl,
        }
        dr.run_case(f"02a6cb50_en{en}", 0x02a6cb50, mb, stubs,
                    init_x={0: oq, 1: 0, 2: m34, 3: m44},
                    global_writes={slot_bm: struct.pack("<Q", fn_bufmap)})

        mb2 = MemBuilder()
        oq2 = mb2.alloc(0xc0); mb2.w8(oq2, en)
        mb2.w32(oq2 + 8, 2)
        ea = mb2.alloc(0x10)
        vt_e = mb2.alloc(0x40); fn_e20 = STUB_BASE + 0x538; mb2.w64(vt_e + 0x20, fn_e20)
        vt_u2 = mb2.alloc(0x40); mb2.w64(vt_u2 + 0x20, fn_u20)
        e0 = mb2.alloc(0x20); e1 = mb2.alloc(0x20)
        mb2.w64(e0, vt_e); mb2.w64(e1, vt_e); mb2.w8(e0 + 8, 2); mb2.w8(e1 + 8, 0)
        mb2.w64(ea, e0); mb2.w64(ea + 8, e1); mb2.w64(oq2 + 0x10, ea)
        mb2.w64(oq2 + 0x18, vt_u2); mb2.w32(oq2 + 0x30, 0x10); mb2.w64(oq2 + 0x38, 0x06480000)
        mb2.w32(oq2 + 0x48, 0x40); mb2.w16(oq2 + 0x52, 2); mb2.w8(oq2 + 0x18 + 0x8c, 1)
        stubs2 = {fn_u20: mk_stub_ex("u20", n_x=1, ret=0x10), fn_bufmap: mk_stub_ex("bufmap", n_x=1, ret=0x08000000),
                  fn_e20: mk_stub_ex("e20", n_x=3), 0x029c3a70: _st_fl}
        dr.run_case(f"02a6c9c0_en{en}", 0x02a6c9c0, mb2, stubs2,
                    init_x={0: oq2}, global_writes={slot_bm: struct.pack("<Q", fn_bufmap)})

    # 18. 0x02af0340 (ModelScene::buildViewRenderPassMask_)
    for ci in range(4):
        mb = MemBuilder()
        sc = mb.alloc(0x5700); vw = mb.alloc(0x500); out = mb.alloc(0x10)
        p118 = mb.alloc(0x1300); mb.w64(sc + 0x118, p118); mb.w64(sc + 0x1600, p118)
        mb.w8(p118 + 0x1080, ci & 1); mb.w8(p118 + 0x590, 1); mb.w8(p118 + 0x12e0, (ci >> 1) & 1)
        mb.w8(p118 + 0x1280, ci & 1); mb.w8(p118 + 0x830, 1); mb.w8(p118 + 0x1160, 1)
        mb.w8(p118 + 0x1180, ci & 1); mb.w8(p118 + 0x810, 1)
        mb.w32(vw + 0x400, 0xFFFF); mb.w8(sc + 0x4b30, ci & 1); mb.w8(sc + 0x55e8, 2)
        mb.w32(sc + 0x55ec, ci); mb.w8(sc + 0x55ee, 2)
        p1a20 = mb.alloc(0x600); mb.w32(p1a20 + 0x5d0, 3 if (ci & 1) else 5); mb.w64(sc + 0x1a20, p1a20)
        p1a28 = mb.alloc(0x500); mb.w32(p1a28 + 0x488, 1); mb.w64(sc + 0x1a28, p1a28)
        p31c0 = mb.alloc(0x500); mb.w32(p31c0 + 0x488, 1); mb.w64(sc + 0x31c0, p31c0)
        p3468 = mb.alloc(0x40); mb.w8(p3468 + 0x19, 8); mb.w64(sc + 0x3468, p3468)
        mb.w32(out, 0x00010000 if (ci & 1) else 0)
        stubs = {
            0x02b1d4b0: mk_stub_ex("02b1d4b0", n_x=1, ret=1),
            0x02b1e950: mk_stub_ex("02b1e950", n_x=1, ret=ci & 1),
            0x02b24950: mk_stub_ex("02b24950", n_x=1, ret=1),
            0x02b19180: mk_stub_ex("02b19180", n_x=1, ret=1),
            0x02b26a40: mk_stub_ex("02b26a40", n_x=1, ret=(ci >> 1) & 1),
        }
        dr.run_case(f"02af0340_{ci}", 0x02af0340, mb, stubs, init_x={0: sc, 1: vw, 2: out})

    # 19. 0x02af05a0 (ModelScene::updateViewContext_)
    slot_db8 = dr.read_nso_u64(0x042e7db8)
    slot_de0 = dr.read_nso_u64(0x042e7de0)
    slot_de8 = dr.read_nso_u64(0x042e7de8)
    slot_b78 = dr.read_nso_u64(0x042d1b78)
    slot_7e8 = dr.read_nso_u64(0x0431a7e8)
    for has_mgr in (0, 1):
        mb = MemBuilder()
        sc = mb.alloc(0x5500); vw = mb.alloc(0x430); ctx = mb.alloc(0x100)
        mb.w32(sc + 0x108, 1); mb.w64(sc + 0x110, vw); mb.w64(vw + 0x3e0, ctx)
        mb.w64(sc + 0x388, 0x06410000)
        p4b4 = mb.alloc(0x200); mb.w32(p4b4 + 0x1d0, 2); mb.w64(p4b4 + 0x1d8, mb.alloc(0x910 * 2))
        mb.w64(sc + 0x4b40, p4b4)
        mgr = mb.alloc(0x400) if has_mgr else 0
        env = mb.alloc(0x40); mb.w32(env + 0x18, 2); ra = mb.alloc(0x10); mb.w16(ra, 0); mb.w16(ra + 2, 2)
        mb.w64(env + 0x20, ra); oa = mb.alloc(0x20); eo = mb.alloc(0x40)
        vt_e = mb.alloc(0x60); fn_48 = STUB_BASE + 0x540; mb.w64(vt_e + 0x48, fn_48); mb.w64(eo, vt_e)
        mb.w64(oa, eo); mb.w64(oa + 8, eo); mb.w64(env + 0x30, oa)
        tid_b = mb.alloc(0x10); def_o = mb.alloc(0x40); mb.w64(def_o + 0x30, 0x06490000)
        gw = {
            slot_db8: struct.pack("<Q", mgr),
            slot_de0: struct.pack("<Q", tid_b),
            slot_de8: b"\x01",
            slot_b78: struct.pack("<Q", def_o),
            slot_7e8: struct.pack("<Q", 0x064a0000),
        }
        def _st_2b40(pc, xs, sb, sp, rm, wm, tr):
            vt, nm = struct.unpack("<QQ", rm(xs[1], 16))
            tr.append(("02a52b40", xs[0], vt, nm))
            return 0 if (nm & 1) == 0 else 0xFFFFFFFF
        stubs = {
            0x02a50ac0: mk_stub_ex("02a50ac0", n_x=2, ret=env),
            fn_48: mk_stub_ex("rtti48", n_x=2, ret=1),
            0x02b4fdf0: mk_stub_ex("02b4fdf0", n_x=2),
            0x02b4fe50: mk_stub_ex("02b4fe50", n_x=2),
            0x02ac6190: mk_stub_ex("02ac6190", n_x=1, ret=0x064b0000),
            0x02b40b70: mk_stub_ex("02b40b70", n_x=2, extra_fn=lambda a, xs, sb, sp, rm, wm, rec: 0x064c0000 + xs[1]),
            0x02a52b40: _st_2b40,
        }
        dr.run_case(f"02af05a0_m{has_mgr}", 0x02af05a0, mb, stubs,
                    init_x={0: sc, 1: 0}, global_writes=gw)

    # 20. 0x02af0ac0 (ModelScene::calcViewEnvProbe_)
    for blend in (0, 1):
        mb = MemBuilder()
        sc = mb.alloc(0x5000); vw = mb.alloc(0x400)
        mb.w64(sc + 0x1110, 1); mb.w8(sc + 0x1126, 1)
        mb.w8(sc + 0x1408, 1)
        p2f08 = mb.alloc(0x40); mb.w32(p2f08 + 8, 2); mb.w64(p2f08 + 0x10, mb.alloc(0x300))
        mb.w64(sc + 0x2f08, p2f08)
        mb.w64(sc + 0x2ed0, mb.alloc(0x20)); mb.w64(sc + 0x2ee0, mb.alloc(0x20))
        v18 = mb.alloc(0x100); mb.w64(vw + 0x18, v18)
        mb.wf32(v18 + 0x9c, 1.0); mb.wf32(v18 + 0xac, 2.0); mb.wf32(v18 + 0xbc, 3.0)
        mb.wf32(v18 + 0x98, -0.0); mb.wf32(v18 + 0xa8, 0.5); mb.wf32(v18 + 0xb8, -1.0)
        p3d0 = mb.alloc(0x100); mb.w8(p3d0 + 0x91, 0xFF); mb.w8(p3d0 + 0x90, 1)
        mb.w64(vw + 0x3d0, p3d0)
        mb.w32(sc + 0x4f68, 2); ra = mb.alloc(0x10); mb.w16(ra, 0); mb.w16(ra + 2, 2)
        mb.w64(sc + 0x4f70, ra); oa = mb.alloc(0x20); eo = mb.alloc(0x40)
        vt_e = mb.alloc(0x60); fn_48 = STUB_BASE + 0x544; mb.w64(vt_e + 0x48, fn_48); mb.w64(eo, vt_e)
        mb.w64(oa, eo); mb.w64(oa + 8, eo); mb.w64(sc + 0x4f80, oa)
        pr0 = mb.alloc(0x40); mb.w32(pr0, 0); mb.w32(pr0 + 4, 1); mb.w32(pr0 + 8, 5); mb.wf32(pr0 + 0x2c, 0.2)
        pr1 = mb.alloc(0x40); mb.w32(pr1, 1); mb.w32(pr1 + 4, 0); mb.w32(pr1 + 8, 6); mb.wf32(pr1 + 0x2c, 0.8)
        tid_b = mb.alloc(0x10)
        gw = {
            dr.read_nso_u64(0x0431a4c0): struct.pack("<Q", tid_b),
            dr.read_nso_u64(0x0431a498): struct.pack("<Q", tid_b),
            dr.read_nso_u64(0x0431a4b0): b"\x01",
            dr.read_nso_u64(0x0431a488): b"\x01",
        }
        def _st_c640(pc, xs, sb, sp, rm, wm, tr):
            tr.append(("02afc640", xs[0], rm(xs[2], 12), rm(xs[3], 12)))
            wm(xs[1], struct.pack("<IIf", 0, 1, 0.35))
            return blend
        stubs = {
            0x02afd580: mk_stub_ex("02afd580", n_x=2, ret=2),
            0x02afc640: _st_c640,
            0x02afc5e0: mk_stub_ex("02afc5e0", n_x=3, extra_fn=lambda a, xs, sb, sp, rm, wm, rec: pr0 if xs[1] == 0 else pr1),
            0x02afc620: mk_stub_ex("02afc620", n_x=2, ret=pr0),
            0x02ade7d0: mk_stub_ex("02ade7d0", n_x=4, n_s=1),
            fn_48: mk_stub_ex("rtti48", n_x=2, ret=1),
            0x02a001b0: mk_stub_ex("02a001b0", n_x=4, n_s=1),
            0x02a00110: mk_stub_ex("02a00110", n_x=3),
        }
        dr.run_case(f"02af0ac0_b{blend}", 0x02af0ac0, mb, stubs,
                    init_x={0: sc, 1: vw}, global_writes=gw)

    # 21. 0x02aefb70 (ALL 7 cases + out-of-range)
    for w1 in range(8):
        mb = MemBuilder()
        sc = mb.alloc(0x5800); p118 = mb.alloc(0x1500); mb.w64(sc + 0x118, p118)
        mb.w8(p118 + 0x1480, 1); mb.w8(p118 + 0x1040, 1); mb.w8(p118 + 0x6b0, 1)
        mb.w64(sc + 0x5620, 0x06410000); mb.wf32(sc + 0x5604, 0.75); mb.w64(sc + 0x5610, 0x06420000)
        stubs = {pc: mk_stub_ex(hex(pc), n_x=3, n_s=1) for pc in (
            0x029e7ed0, 0x02b18c90, 0x02b190d0, 0x02b18c40,
            0x02b1ce20, 0x02b1cd80, 0x02b20fe0, 0x02a6c9c0,
        )}
        dr.run_case(f"02aefb70_c{w1}", 0x02aefb70, mb, stubs, init_x={0: sc, 1: w1})

    # 22. 0x02af1220 (ALL 4 cases + out-of-range)
    for w1 in range(5):
        mb = MemBuilder()
        sc = mb.alloc(0x5000); vw = mb.alloc(0x430)
        mb.w32(sc + 0x108, 1); mb.w64(sc + 0x110, vw)
        cam = mb.alloc(0x100); mb.w64(vw + 0x3d0, cam); mb.w64(cam + 0x78, 0x06450000)
        p4f3 = mb.alloc(0x40); mb.w64(sc + 0x4f30, p4f3)
        stubs = {pc: mk_stub_ex(hex(pc), n_x=3) for pc in (
            0x02b1d5f0, 0x02b25a10, 0x02b21c40, 0x02a25050, 0x02b09500,
        )}
        dr.run_case(f"02af1220_c{w1}", 0x02af1220, mb, stubs, init_x={0: sc, 1: w1, 2: 0})

    # 23. 0x02aefda0 (ALL 12 cases 0..11 incl. case 3 flag matrix & case 10 no-op + out-of-range!)
    for w1 in range(13):
        mb = MemBuilder()
        sc = mb.alloc(0x5700); vw = mb.alloc(0x430); p118 = mb.alloc(0x1000)
        mb.w64(sc + 0x118, p118); mb.w8(p118 + 0x6b0, 1); mb.w8(p118 + 0x810, 1)
        mb.w8(p118 + 0x7f0, 1); mb.w8(p118 + 0x7b0, 1)
        mb.w32(sc + 0x108, 1); mb.w64(sc + 0x110, vw)
        mb.w64(vw + 0x18, 0x06440000); mb.w64(vw + 0x3e0, mb.alloc(0x120))
        mb.w64(sc + 0x5610, 0x06450000); mb.w32(sc + 0x55e0, 0x20)
        p3468 = mb.alloc(0x40); mb.w32(p3468 + 8, 2); mb.w64(p3468 + 0x10, mb.alloc(0x2600))
        mb.w32(p3468 + 0x18, 0x100000); mb.w64(sc + 0x3468, p3468)
        cb = mb.alloc(0x40); vt_cb = mb.alloc(0x40); fn_cb30 = STUB_BASE + 0x550
        mb.w64(vt_cb + 0x30, fn_cb30); mb.w64(cb, vt_cb); mb.w64(sc + 0x55d8, cb)
        mgr = mb.alloc(0x40)
        def _st_0340(pc, xs, sb, sp, rm, wm, tr):
            tr.append(("02af0340", xs[0], xs[1], rm(xs[2], 4)))
            return 0
        def _st_8c20(pc, xs, sb, sp, rm, wm, tr):
            tr.append(("02b08c20", xs[0], xs[1], rm(xs[2], 4)))
            return 0
        stubs = {pc: mk_stub_ex(hex(pc), n_x=4) for pc in (
            0x029e81c0, 0x02b191f0, 0x02b24990, 0x02b255c0, 0x02b1d4e0,
            0x02af05a0, 0x02a6cb50, 0x02b191c0, 0x02b1d520, 0x02b1e980,
            0x02b1e920, 0x02af0ac0, 0x02b21260, fn_cb30,
        )}
        stubs[0x02b52f80] = mk_stub_ex("02b52f80", n_x=4, ret=1)
        stubs[0x02b53020] = mk_stub_ex("02b53020", n_x=4, ret=1)
        stubs[0x02b08c20] = _st_8c20
        stubs[0x02afa4a0] = mk_stub_ex("02afa4a0", n_x=2, ret=0xAA)
        stubs[0x02af0340] = _st_0340
        dr.run_case(f"02aefda0_c{w1}", 0x02aefda0, mb, stubs,
                    init_x={0: sc, 1: w1, 2: 0},
                    global_writes={slot_db8: struct.pack("<Q", mgr)})

    # 24. 0x02af3540 (ALL 5 outer cases + ALL 4 inner cases + out-of-range!)
    for kind in range(6):
        subs = range(5) if kind in (3, 4) else (0,)
        for sub in subs:
            mb = MemBuilder()
            job = mb.alloc(0x40); sc = mb.alloc(0x5700); p118 = mb.alloc(0x500)
            mb.w64(sc + 0x118, p118); mb.w8(p118 + 0x4b0, 1); mb.w64(sc + 0x5608, 0x06460000)
            mb.w64(job + 0x18, sc); mb.w32(job + 0x20, kind); mb.w32(job + 0x24, sub); mb.w32(job + 0x28, 2)
            stubs = {pc: mk_stub_ex(hex(pc), n_x=3) for pc in (
                0x02aefda0, 0x02af1220, 0x02aefb70, 0x02b21bd0, 0x02b1d590,
                0x02b1ef60, 0x02b49c30, 0x02b21b10, 0x02b19ce0,
            )}
            dr.run_case(f"02af3540_k{kind}_s{sub}", 0x02af3540, mb, stubs, init_x={0: job})
    print("  [PASS] Section 5: Job #2 (19 fns + 5 stubs = 24 PCs, 128 cases)")


# ============================================================================
# SECTION 6: Job #3 (0x02a29050 — 11 functions)
# ============================================================================

def test_section6_job3(dr: DiffRunner):
    # 1. 0x02a250d0
    for cur, nxt in ((10, 20), (50, 20), (10, 10)):
        mb = MemBuilder(); o = mb.alloc(0xd0); mb.w32(o + 0xc0, cur)
        dr.run_case(f"02a250d0_{cur}_{nxt}", 0x02a250d0, mb, {}, init_x={0: o, 1: nxt})

    # 2. 0x02a2b710
    for b88 in (0, 4):
        mb = MemBuilder(); ri = mb.alloc(0x60); ly = mb.alloc(0xa0)
        mb.w32(ly + 0x94, 7); mb.w8(ly + 0x88, b88)
        stubs = {0x02a25050: mk_stub_ex("02a25050", n_x=1, ret=0x06410000),
                 0x02a25090: mk_stub_ex("02a25090", n_x=1, ret=0x06420000)}
        dr.run_case(f"02a2b710_b{b88}", 0x02a2b710, mb, stubs,
                    init_x={0: ri, 1: 0x06430000, 2: 1, 3: 2, 4: 0x06440000, 5: 1, 6: ly})

    # 3. 0x029c3350 & 4. 0x029c33f0
    slot_drv = dr.read_nso_u64(0x042e7ad8)
    slot_mgr = dr.read_nso_u64(0x0430dda0)
    mb = MemBuilder(); dc = mb.alloc(0x120); drv = mb.alloc(0x60); mb.w64(drv + 0x40, 0x06470000)
    dr.run_case("029c3350", 0x029c3350, mb, {0x029820a0: mk_stub_ex("029820a0", n_x=1)},
                init_x={0: dc}, global_writes={slot_drv: struct.pack("<Q", drv)})

    for b100 in (0, 1):
        mb = MemBuilder(); dc = mb.alloc(0x120); dl = mb.alloc(0x270); mgr = mb.alloc(0x100)
        mb.w8(dc + 0x100, b100); mb.w64(dc + 0xf0, dl); mb.w8(dl + 0x258, 1)
        stubs = {0x029cdee0: mk_stub_ex("029cdee0", n_x=1), 0x029ce0f0: mk_stub_ex("029ce0f0", n_x=2),
                 0x029a25c0: mk_stub_ex("cs_unlock", n_x=1), 0x029820f0: mk_stub_ex("029820f0", n_x=1)}
        dr.run_case(f"029c33f0_b{b100}", 0x029c33f0, mb, stubs,
                    init_x={0: dc}, global_writes={slot_mgr: struct.pack("<Q", mgr)})

    # 5. 0x02a286d0
    for has_cb in (0, 1):
        mb = MemBuilder(); disp = mb.alloc(0xd00)
        fn_cb = STUB_BASE + 0x600
        if has_cb:
            cb = mb.alloc(0x60); vt = mb.alloc(0x20)
            mb.w64(vt, fn_cb); mb.w8(cb + 0x38, 1); mb.w64(cb + 0x3c, vt)
            mb.w64(disp + 0xc60, cb)
        def _st_b790(pc, xs, sb, sp, rm, wm, tr):
            tr.append(("02a2b790", xs[1], xs[2], xs[3]))
            return 0
        def _st_endcb(pc, xs, sb, sp, rm, wm, tr):
            tr.append(("endcb", xs[0], rm(xs[1], 4)))
            return 0
        stubs = {0x02a2b790: _st_b790, fn_cb: _st_endcb}
        dr.run_case(f"02a286d0_c{has_cb}", 0x02a286d0, mb, stubs, init_x={0: disp, 1: 0x06410000})

    # 6. 0x02a27d40
    for b258, has_ly, b89 in ((0, 1, 4), (1, 0, 0), (1, 1, 0), (1, 1, 4)):
        mb = MemBuilder(); disp = mb.alloc(0xd00); dl = mb.alloc(0x280)
        mb.w64(disp + 0xc30, mb.alloc(0x40)); mb.w8(dl + 0x258, b258); mb.w32(dl + 0x24, 0x100)
        ly = mb.alloc(0xd0) if has_ly else 0
        if ly: mb.w8(ly + 0x89, b89)
        dr.run_case(f"02a27d40_{b258}_{has_ly}_{b89}", 0x02a27d40, mb,
                    {0x02a250d0: mk_stub_ex("02a250d0", n_x=2)}, init_x={0: disp, 1: dl, 2: ly})

    # 7. 0x02a29b80 & 8. 0x02a29d10
    for tls_v, ok_ret in ((0, 1), (2, 0), (1, 1)):
        mb = MemBuilder(); mgr = mb.alloc(0x140)
        mb.w32(mgr + 0x100, 4); dl_arr = mb.alloc(0x398 * 4); mb.w64(mgr + 0x108, dl_arr)
        mb.w8(mgr + 0x111, 0); mb.w8(mgr + 0x112, 4)
        for core in range(3):
            ch = mgr + core * 0x28
            mb.w32(ch + 0x88, 2); ba = mb.alloc(0x30); mb.w32(ba, 0x100); mb.w64(ch + 0x90, ba)
            mb.w32(ch + 0x98, 0x40); mb.w32(ch + 0x9c, 0x5000000 if core == 0 else 0x1000)
            mb.w64(ch + 0xa0, 0x06480000); mb.w32(ch + 0xa8, 0x10); mb.w32(ch + 0xac, 0x400)
        def _st_cdc70(pc, xs, sb, sp, rm, wm, tr):
            tr.append(("029cdc70", xs[0], rm(xs[1], 0x18), xs[2]))
            return 0
        stubs = {
            0x0320e5c0: mk_stub_ex("tls_get", n_x=1, ret=tls_v),
            0x0320e5e0: mk_stub_ex("core_id", n_x=0, ret=1),
            0x029cdba0: mk_stub_ex("029cdba0", n_x=3),
            0x029cdc70: _st_cdc70,
            0x02a29310: mk_stub_ex("02a29310", n_x=3),
            0x0320e420: mk_stub_ex("sys_tick", n_x=0, ret=0x123456789),
            0x029c33b0: mk_stub_ex("029c33b0", n_x=2),
            0x029cddb0: mk_stub_ex("029cddb0", n_x=1, ret=ok_ret),
            0x029cdee0: mk_stub_ex("029cdee0", n_x=1, ret=0x35),
        }
        dr.run_case(f"02a29b80_t{tls_v}_ok{ok_ret}", 0x02a29b80, mb, stubs,
                    init_x={0: mgr, 1: 0x06410000, 2: 0x06420000, 3: 0x06430000, 4: 0x99},
                    check_x0_w32=True)
        mb.w32(dl_arr + 0x24c, 0x13)
        dr.run_case(f"02a29d10_t{tls_v}_ok{ok_ret}", 0x02a29d10, mb, stubs,
                    init_x={0: mgr, 1: 0}, check_x0=True)

    # 9. 0x02a28650
    for fl in (0, 0x1040):
        mb = MemBuilder(); disp = mb.alloc(0x800); mb.w32(disp + 0x710, fl)
        stubs = {
            0x029c3350: mk_stub_ex("dc_ctor", n_x=0),
            0x02a27fe0: mk_stub_ex("02a27fe0", n_x=7, extra_fn=lambda a, xs, sb, sp, rm, wm, rec: (rec.__setitem__(2, "stack_dc"), None)[1]),
            0x029c33f0: mk_stub_ex("dc_dtor", n_x=0),
        }
        dr.run_case(f"02a28650_f{fl}", 0x02a28650, mb, stubs, init_x={0: disp, 1: 0x06410000, 2: 0x100})

    # 10. 0x02a28730 (calcGPU)
    mb = MemBuilder(); disp = mb.alloc(0xd00); ly = mb.alloc(0xd0); dl = mb.alloc(0x280)
    mb.w64(disp + 0x6d8, 0x06410000); mb.w32(disp + 0x710, 8); mb.w64(disp + 0xc30, mb.alloc(0x40))
    vt_ly = mb.alloc(0x90); fn20 = STUB_BASE + 0x610; fn78 = STUB_BASE + 0x614
    mb.w64(vt_ly + 0x20, fn20); mb.w64(vt_ly + 0x78, fn78); mb.w64(ly, vt_ly)
    mb.w8(ly + 0x89, 4); mb.w8(dl + 0x258, 1); mb.w32(dl + 0x24, 0x80)
    def _st_9b80_s(pc, xs, sb, sp, rm, wm, tr):
        tr.append(("02a29b80", xs[0], rm(xs[2], 16), rm(xs[3], 16), xs[4]))
        return 2
    def _st_b710_s(pc, xs, sb, sp, rm, wm, tr):
        tr.append(("02a2b710", xs[2], xs[3], xs[4], xs[5], xs[6]))
        return 0
    def _st_6100_s(pc, xs, sb, sp, rm, wm, tr):
        tr.append(("02a26100", xs[0], rm(xs[1], 4)))
        return 0
    stubs = {
        0x029c3350: mk_stub_ex("dc_ctor", n_x=0),
        0x02a29b80: _st_9b80_s,
        0x02a2b710: _st_b710_s,
        fn20: mk_stub_ex("ly_20", n_x=1, ret=2),
        fn78: mk_stub_ex("ly_78", n_x=2, extra_fn=lambda a, xs, sb, sp, rm, wm, rec: xs[1] & 1),
        0x02a26100: _st_6100_s,
        0x02a29d10: mk_stub_ex("02a29d10", n_x=2, ret=dl),
        0x02a250d0: mk_stub_ex("02a250d0", n_x=2),
        0x029c33f0: mk_stub_ex("dc_dtor", n_x=0),
    }
    dr.run_case("02a28730", 0x02a28730, mb, stubs, init_x={0: disp, 1: ly, 2: 5})

    # 11. 0x02a29050 (ALL 5 cases 0..4 + x1==0 pre-check + out-of-range!)
    for w8 in range(6):
        for has_x1 in (0, 1):
            if not has_x1 and w8 == 1:
                continue
            mb = MemBuilder(); job = mb.alloc(0x40); disp = mb.alloc(0x700); ly = mb.alloc(0xa0)
            mb.w32(ly + 0x94, 3); mb.w64(disp + 0x6d8, 0x06480000)
            mb.w32(job + 0x18, w8); mb.w64(job + 0x20, ly if has_x1 else 0); mb.w64(job + 0x28, disp)
            stubs = {
                0x02a282f0: mk_stub_ex("02a282f0", n_x=3),
                0x02a28650: mk_stub_ex("02a28650", n_x=3),
                0x029c3350: mk_stub_ex("dc_ctor", n_x=0),
                0x02a29b80: _st_9b80_s,
                0x02a27dd0: mk_stub_ex("02a27dd0", n_x=1),
                0x02a286d0: mk_stub_ex("02a286d0", n_x=1),
                0x02a29d10: mk_stub_ex("02a29d10", n_x=2, ret=0x06490000),
                0x02a27d40: mk_stub_ex("02a27d40", n_x=3),
                0x029c33f0: mk_stub_ex("dc_dtor", n_x=0),
                0x02a28730: mk_stub_ex("02a28730", n_x=3),
            }
            dr.run_case(f"02a29050_w{w8}_x1_{has_x1}", 0x02a29050, mb, stubs, init_x={0: job})
    print("  [PASS] Section 6: Job #3 (11 functions, 34 cases)")


# ============================================================================
# SECTION 7: Job #4 (0x02b4f1a0 — 5 functions)
# ============================================================================

def test_section7_job4(dr: DiffRunner):
    # 1. 0x02b4f1a0
    slot_290 = dr.read_nso_u64(0x042e8290)
    for w8 in (0, 1):
        mb = MemBuilder(); job = mb.alloc(0x20); mb.w32(job + 0x18, w8)
        dr.run_case(f"02b4f1a0_w{w8}", 0x02b4f1a0, mb, {0x02b4e5c0: mk_stub_ex("02b4e5c0", n_x=1)},
                    init_x={0: job}, global_writes={slot_290: struct.pack("<Q", 0x06450000)})

    # 2. 0x02a2a7f0 (agl::lyr::Renderer::calc)
    slot_920 = dr.read_nso_u64(0x04319920)
    for fl in (0x8010 | 0x2000 | 0x800 | 0x100 | 0x20 | 0x8, 0x0):
        mb = MemBuilder(); ren = mb.alloc(0x580)
        mb.w32(ren + 0x190, fl); mb.w8(ren + 0x195, 1)
        mb.w32(ren + 0x10, 1); da = mb.alloc(0x10); disp = mb.alloc(0x800)
        mb.w8(disp + 8, 1); mb.w8(disp + 0x710, 0x80); mb.w64(da, disp); mb.w64(ren + 0x18, da)
        mb.w32(ren + 0x20, 2); la = mb.alloc(0x10); l0 = mb.alloc(0xa0); l1 = mb.alloc(0xa0)
        mb.w16(l0 + 0x88, 0x820); mb.w8(l0 + 0x91, 0); mb.w16(l1 + 0x88, 0); mb.w8(l1 + 0x91, 0xFF)
        mb.w64(la, l0); mb.w64(la + 8, l1); mb.w64(ren + 0x28, la)
        mb.w32(ren + 0x518, 1); dbg = mb.alloc(0x120); mb.w32(dbg + 8, 0x20); mb.w32(dbg + 0x114, 4)
        mb.w64(ren + 0x520, dbg)
        def _st_72f0(pc, xs, sb, sp, rm, wm, tr):
            tr.append(("02a272f0", tuple(xs[:8]), rm(sp, 1)))
            return 0
        stubs = {
            0x029a25a0: mk_stub_ex("cs_lock", n_x=1), 0x029a25c0: mk_stub_ex("cs_unlock", n_x=1),
            0x02a27210: mk_stub_ex("02a27210", n_x=2), 0x02a26ce0: mk_stub_ex("02a26ce0", n_x=1),
            0x02a272f0: _st_72f0,
            0x02a25480: mk_stub_ex("02a25480", n_x=5), 0x02a27b50: mk_stub_ex("02a27b50", n_x=3),
            0x02a29a70: mk_stub_ex("02a29a70", n_x=2), 0x029b6380: mk_stub_ex("029b6380", n_x=1),
            0x029b6290: mk_stub_ex("029b6290", n_x=3),
        }
        dr.run_case(f"02a2a7f0_fl{hex(fl)}", 0x02a2a7f0, mb, stubs,
                    init_x={0: ren, 1: 1}, global_writes={slot_920: struct.pack("<I", 2)})

    # 3. 0x02ad0630 (gsys::ModelMgr::calcSceneList_) — modes 0, 1, 2
    for mode in (0, 1, 2):
        mb = MemBuilder(); mm = mb.alloc(0x280)
        mb.w8(mm + 8, 0x80); mb.w32(mm + 0x234, mode)
        head = mm + 0x158
        mb.w32(mm + 0x168, 2); mb.w32(mm + 0x16c, 0x20)
        o0 = mb.alloc(0x300); o1 = mb.alloc(0x300)
        n0 = o0 + 0x20; n1 = o1 + 0x20
        mb.w64(head + 0, n1); mb.w64(head + 8, n0)
        mb.w64(n0 + 0, head); mb.w64(n0 + 8, n1)
        mb.w64(n1 + 0, n0); mb.w64(n1 + 8, head)
        mb.w32(o0 + 0x2a0, 10); mb.w32(o1 + 0x2a0, 5)
        sc0 = mb.alloc(0x5800); mb.w32(sc0 + 0x57b0, 42)
        mb.w64(o0 + 0x70, sc0); mb.w64(o1 + 0x70, sc0)
        mb.w32(mm + 0x1b0, 1); ia = mb.alloc(0x10); io = mb.alloc(0x20)
        vt_i = mb.alloc(0x20); fn_i8 = STUB_BASE + 0x700; mb.w64(vt_i + 8, fn_i8); mb.w64(io, vt_i)
        mb.w64(ia, io); mb.w64(mm + 0x1b8, ia)
        mb.w32(mm + 0x14, 4); mb.w64(mm + 0x18, mb.alloc(0x20))
        mb.w32(mm + 0x20, 1); sa = mb.alloc(0x10); mb.w64(sa, sc0); mb.w64(mm + 0x28, sa)
        stubs = {
            0x029a25a0: mk_stub_ex("cs_lock", n_x=1), 0x029a25c0: mk_stub_ex("cs_unlock", n_x=1),
            0x02967d30: mk_stub_ex("02967d30", n_x=2, ret=n1),
            0x02967c60: mk_stub_ex("02967c60", n_x=1), 0x02967c20: mk_stub_ex("02967c20", n_x=2),
            0x02ad09c0: mk_stub_ex("02ad09c0", n_x=0, ret=0),
            0x02ab6cf0: mk_stub_ex("02ab6cf0", n_x=2, extra_fn=lambda a, xs, sb, sp, rm, wm, rec: (None, f32_bits(5.0 if xs[0] == o0 else 10.0))),
            fn_i8: mk_stub_ex("fn_i8", n_x=1),
            0x02ab6c60: mk_stub_ex("02ab6c60", n_x=1, ret=42),
            0x02ad09d0: mk_stub_ex("02ad09d0", n_x=2),
            0x02aeee40: mk_stub_ex("02aeee40", n_x=3),
            0x02aeefe0: mk_stub_ex("02aeefe0", n_x=2),
        }
        dr.run_case(f"02ad0630_m{mode}", 0x02ad0630, mb, stubs, init_x={0: mm, 1: 0x3F})

    # 4. 0x02ad0b70 (gsys::ModelMgr::calcActiveScenes_ — real NSO 0x02aeef50 & 0x02b53b50 inlined!)
    slot_db8 = dr.read_nso_u64(0x042e7db8)
    def _memset_silent(pc, xs, s_bits, sp, rmem, wmem, trace):
        wmem(xs[0], bytes([xs[1] & 0xFF]) * (xs[2] & 0xFFFFFFFF))
        return xs[0]

    for mgr_mode in (0, 2):
        mb = MemBuilder(); mm = mb.alloc(0x100)
        # 4 scenes covering all 0x02aeef50 branches:
        #   sc0: 2 layers — [0] layer=0, [1] b92=1, baa4=0 -> active=1
        #   sc1: 2 layers — [0] b92=0, [1] b92=1, baa4=0x10, p230!=0, sc+0x55e1 bit5=0 -> active=0
        #   sc2: 1 layer  — [0] b92=1, baa4=0x10, p230==0 -> active=1
        #   sc3: 0 layers — sc+0x55e1 bit5=1 -> active=1
        sc0 = mb.alloc(0x5800); sc1 = mb.alloc(0x5800); sc2 = mb.alloc(0x5800); sc3 = mb.alloc(0x5800)
        larr0 = mb.alloc(0x900); lay0_1 = mb.alloc(0xb00)
        mb.w8(lay0_1 + 0x92, 1); mb.w8(lay0_1 + 0xaa4, 0x00)
        mb.w64(larr0 + 0x3d0, 0); mb.w64(larr0 + 0x3d0 + 0x430, lay0_1)
        mb.w32(sc0 + 0x108, 2); mb.w64(sc0 + 0x110, larr0); mb.w8(sc0 + 0x55e1, 0)

        larr1 = mb.alloc(0x900); lay1_0 = mb.alloc(0xb00); lay1_1 = mb.alloc(0xb00)
        mb.w8(lay1_0 + 0x92, 0)
        mb.w8(lay1_1 + 0x92, 1); mb.w8(lay1_1 + 0xaa4, 0x10); mb.w64(lay1_1 + 0x230, 0x06499990)
        mb.w64(larr1 + 0x3d0, lay1_0); mb.w64(larr1 + 0x3d0 + 0x430, lay1_1)
        mb.w32(sc1 + 0x108, 2); mb.w64(sc1 + 0x110, larr1); mb.w8(sc1 + 0x55e1, 0)

        larr2 = mb.alloc(0x500); lay2_0 = mb.alloc(0xb00)
        mb.w8(lay2_0 + 0x92, 1); mb.w8(lay2_0 + 0xaa4, 0x10); mb.w64(lay2_0 + 0x230, 0)
        mb.w64(larr2 + 0x3d0, lay2_0)
        mb.w32(sc2 + 0x108, 1); mb.w64(sc2 + 0x110, larr2); mb.w8(sc2 + 0x55e1, 0)

        mb.w32(sc3 + 0x108, 0); mb.w8(sc3 + 0x55e1, 0x20)

        sa = mb.alloc(0x20)
        for idx_s, sc_va in enumerate((sc0, sc1, sc2, sc3)):
            mb.w64(sa + idx_s * 8, sc_va)
        mb.w32(mm + 0x10, 4); mb.w64(mm + 0x18, sa)
        mb.w32(mm + 0x34, 4); mb.w64(mm + 0x38, mb.alloc(0x20))

        g_mgr = mb.alloc(0x1a00)
        mb.w32(g_mgr + 0x398, mgr_mode)
        # Pre-fill [g_mgr+0x4f0 .. +0x1910] with sentinel 0xA5 to verify exact 0x1400-byte zeroing vs preserve!
        for off in range(0x4f0, 0x1910, 4):
            mb.w32(g_mgr + off, 0xA5A5A5A5)

        stubs = {
            0x029a25a0: mk_stub_ex("cs_lock", n_x=1), 0x029a25c0: mk_stub_ex("cs_unlock", n_x=1),
            0x02aeef30: mk_stub_ex("02aeef30", n_x=1),
            0x0320e440: _memset_silent,
            0x02af2f70: mk_stub_ex("02af2f70", n_x=1),
            0x02aef0e0: mk_stub_ex("02aef0e0", n_x=1, n_s=1),
            0x02ad1a50: mk_stub_ex("02ad1a50", n_x=2),
        }
        dr.run_case(f"02ad0b70_m{mgr_mode}", 0x02ad0b70, mb, stubs,
                    init_x={0: mm}, init_s={0: f32_bits(0.0333333)},
                    global_writes={slot_db8: struct.pack("<Q", g_mgr)})

    # 5. 0x02b48ea0 (gsys::SystemTask::calcDebugModel_)
    slot_aa0 = dr.read_nso_u64(0x042e8aa0)
    slot_790 = dr.read_nso_u64(0x0431a790)
    slot_d60 = dr.read_nso_u64(0x042d4d60)
    for case_i in (0, 1):
        mb = MemBuilder(); st = mb.alloc(0x900); mm = mb.alloc(0x40); p790 = mb.alloc(0x40); d60 = mb.alloc(0x80)
        mb.w64(d60 + 0x58, 0x06490000)
        mb.w32(mm + 0x10, 1 if case_i == 0 else 0)
        sa = mb.alloc(0x10); mb.w64(sa, 0x06440000); mb.w64(mm + 0x18, sa)
        mb.w64(st + 8, 0x06450000)
        mdl = mb.alloc(0x100); am = mb.alloc(0x100)
        mb.w64(mdl + 0x50, am); mb.w64(mdl + 0x70, 0x06440000)
        mb.w32(am + 0x80, 1); mb.w32(am + 0xb0, 1)
        mb.w32(am + 0x38, 1); e38 = mb.alloc(0xb8); mb.w32(e38, 0x00010002)
        fn_upd = STUB_BASE + 0x710
        x25 = mb.alloc(0x20); mb.wf32(x25, 2.0); mb.wf32(x25 + 4, 0.0); mb.wf32(x25 + 8, 10.0)
        mb.w64(x25 + 0x10, fn_upd); mb.w64(x25 + 0x18, 0x06460000)
        mb.w64(e38 + 0x20, x25); mb.w64(am + 0x40, e38)
        mb.w32(am + 0x48, 1); e48 = mb.alloc(0x30); mb.w32(e48, 0x00010002)
        p10 = mb.alloc(0x10); p8f = mb.alloc(0x10); mb.wf32(p8f, 3.5); mb.w64(p10 + 8, p8f)
        mb.w64(e48 + 0x10, p10); mb.w64(am + 0x50, e48)
        if case_i == 0:
            mb.w64(st + 0x878, 0x06470000)
        else:
            mb.w64(st + 0x880, mdl)
        def _st_5ae0(pc, xs, sb, sp, rm, wm, tr):
            tr.append(("02ab5ae0", xs[0], rm(xs[1], 16), rm(xs[2] + 4, 4), xs[3], xs[4]))
            return mdl
        def _st_6670(pc, xs, sb, sp, rm, wm, tr):
            tr.append(("02ab6670", xs[0], rm(xs[1], 8), xs[2], rm(xs[3] + 4, 4), xs[4]))
            return 0
        stubs = {
            0x02ac11b0: mk_stub_ex("02ac11b0", n_x=1), 0x02ac1140: mk_stub_ex("02ac1140", n_x=2),
            0x02ab57d0: mk_stub_ex("02ab57d0", n_x=0), 0x02ab5ae0: _st_5ae0,
            0x02ab8c20: mk_stub_ex("02ab8c20", n_x=0), 0x02ab6670: _st_6670,
            0x02abc6f0: mk_stub_ex("02abc6f0", n_x=4), 0x02abd9a0: mk_stub_ex("02abd9a0", n_x=2, ret=1),
            0x02abddf0: mk_stub_ex("02abddf0", n_x=3, n_s=1), 0x02abce20: mk_stub_ex("02abce20", n_x=3),
            0x02ab6310: mk_stub_ex("02ab6310", n_x=2), fn_upd: mk_stub_ex("upd", n_x=1, n_s=3, ret=(None, f32_bits(4.25))),
            0x02abe120: mk_stub_ex("02abe120", n_x=2, n_s=1), 0x02ab8440: mk_stub_ex("02ab8440", n_x=2),
            0x02ab8640: mk_stub_ex("02ab8640", n_x=1),
        }
        dr.run_case(f"02b48ea0_c{case_i}", 0x02b48ea0, mb, stubs,
                    init_x={0: st, 1: 1},
                    global_writes={
                        slot_aa0: struct.pack("<Q", mm),
                        slot_790: struct.pack("<Q", p790),
                        slot_d60: struct.pack("<Q", d60),
                    })
    print("  [PASS] Section 7: Job #4 (5 functions, 10 cases)")


# ============================================================================
# SECTION 8: Job #5 (0x02c6fea0 — 9 functions)
# ============================================================================

def test_section8_job5(dr: DiffRunner):
    # 1. 0x01029090 (Actor::calcPostUpdate)
    for fl in (0, 0x8002, 0x8000):
        mb = MemBuilder(); act = mb.alloc(0x280)
        mb.w32(act + 0x248, fl); mb.w32(act + 0xbc, 0x10)
        head = act + 0xa8; c0 = mb.alloc(0x30); n0 = c0 + 0x10
        mb.w64(act + 0xb0, n0); mb.w64(n0 + 8, head)
        dr.run_case(f"01029090_f{hex(fl)}", 0x01029090, mb, {0x010322f0: mk_stub_ex("010322f0", n_x=1)}, init_x={0: act})

    # 2. 0x0104ac30 (ActorMgr::calcPostUpdateJob)
    slot_de0 = dr.read_nso_u64(0x042d0de0)
    for st_v in (1, 2):
        mb = MemBuilder(); mgr = mb.alloc(0x600); mb.w32(mgr + 0x5d0, st_v); mb.w32(mgr + 0x260, 2)
        aa = mb.alloc(0x10); mb.w64(aa, 0x06410000); mb.w64(aa + 8, 0x06420000); mb.w64(mgr + 0x268, aa)
        dr.run_case(f"0104ac30_s{st_v}", 0x0104ac30, mb, {0x01029090: mk_stub_ex("01029090", n_x=1)},
                    global_writes={slot_de0: struct.pack("<Q", mgr)})

    # 3. 0x0156b470 (FieldUnitDirtyQueue::flush)
    mb = MemBuilder(); dq = mb.alloc(0xa0)
    mb.w8(dq + 8, 3); mb.w64(dq + 0x10, 0x06410000); mb.w32(dq + 0x18, 4)
    mb.w32(dq + 0x30, 16); mb.w64(dq + 0x38, mb.alloc(0x68 * 16))
    buf = mb.alloc(0x10); mb.w16(buf, 1); mb.w16(buf + 2, 2); mb.w16(buf + 4, 3); mb.w16(buf + 6, 1)
    mb.w64(dq + 0x60, buf); mb.w32(dq + 0x68, 2); mb.w32(dq + 0x6c, 1); mb.w32(dq + 0x70, 2)
    mb.w64(dq + 0x90, 0x06420000)
    def _st_8a50(pc, xs, sb, sp, rm, wm, tr):
        tr.append(("01568a50", xs[0], rm(xs[1], 10)))
        return 0
    stubs = {0x01568a50: _st_8a50, 0x01545d30: mk_stub_ex("01545d30", n_x=3), 0x0156c810: mk_stub_ex("0156c810", n_x=1)}
    dr.run_case("0156b470", 0x0156b470, mb, stubs, init_x={0: dq})

    # 4. 0x0152aad0 (FieldScanner::step — verifies AArch64 x8 sret pointers!)
    slot_ba8 = dr.read_nso_u64(0x042d1ba8)
    for b8, div_w in ((2, 4), (0, 4), (0, 0)):
        mb = MemBuilder(); sc = mb.alloc(0x30); fld = mb.alloc(0xc0)
        mb.w8(sc + 8, b8); mb.w32(sc + 0x0c, 2); mb.w32(sc + 0x10, 5); mb.w32(sc + 0x14, 10)
        mb.w64(fld + 0xa8, mb.alloc(0x40))
        def _st_41120(pc, xs, sb, sp, rm, wm, tr):
            tr.append(("01541120", xs[0], STACK_BASE <= xs[8] < STACK_BASE + STACK_SIZE))
            wm(xs[8], b"\x11\x22\x33\x44\x55\x66" * 2)
            return 0
        def _st_43320(pc, xs, sb, sp, rm, wm, tr):
            tr.append(("01543320", rm(xs[0], 6), STACK_BASE <= xs[8] < STACK_BASE + STACK_SIZE))
            wm(xs[8], struct.pack("<I", 0x77))
            return 0
        stubs = {
            0x01565070: mk_stub_ex("01565070", n_x=2, ret=fld),
            0x0156c050: mk_stub_ex("0156c050", n_x=1, ret=div_w),
            0x01568050: mk_stub_ex("01568050", n_x=3, extra_fn=lambda a, xs, sb, sp, rm, wm, rec: (rec.__setitem__(1, "stack_p"), None)[1]),
            0x0156c270: mk_stub_ex("0156c270", n_x=1, ret=1),
            0x01541120: _st_41120,
            0x01543320: _st_43320,
            0x01547860: mk_stub_ex("01547860", n_x=0, ret=0xFE),
            0x01547220: mk_stub_ex("01547220", n_x=0),
            0x01542fd0: mk_stub_ex("01542fd0", n_x=0),
            0x015681d0: mk_stub_ex("015681d0", n_x=0),
            0x0156c090: mk_stub_ex("0156c090", n_x=1, ret=6),
        }
        dr.run_case(f"0152aad0_b{b8}_d{div_w}", 0x0152aad0, mb, stubs,
                    init_x={0: sc}, global_writes={slot_ba8: struct.pack("<Q", 0x06410000)})

    # 5. 0x01565530 (FieldMgr::calcAsyncJob)
    slot_600 = dr.read_nso_u64(0x042d0600)
    mb = MemBuilder(); u0 = mb.alloc(0xc0); mb.w64(u0 + 0xb0, 0x06480000)
    def _st_e8ab0(pc, xs, sb, sp, rm, wm, tr):
        tr.append(("01fe8ab0", rm(xs[0], 4)))
        return 0
    stubs = {
        0x01fe8230: mk_stub_ex("01fe8230", n_x=0, ret=1),
        0x01fe8ab0: _st_e8ab0,
        0x01098b40: mk_stub_ex("01098b40", n_x=1, ret=1),
        0x0154f3b0: mk_stub_ex("0154f3b0", n_x=2, extra_fn=lambda a, xs, sb, sp, rm, wm, rec: u0 if xs[1] in (0, 7) else 0),
        0x0156b470: mk_stub_ex("0156b470", n_x=1),
        0x0152aad0: mk_stub_ex("0152aad0", n_x=1),
    }
    dr.run_case("01565530", 0x01565530, mb, stubs,
                global_writes={slot_600: struct.pack("<Q", 0x06410000),
                               slot_ba8: struct.pack("<Q", 0x06420000)})

    # 6. 0x02b8f130 (aal::System::updateAudioFrame_)
    slot_670 = dr.read_nso_u64(0x0431b670)
    for gsnd in (0, 0x06490000):
        mb = MemBuilder(); sys_o = mb.alloc(0x160)
        for o in (0x60, 0x78, 0x90, 0x98, 0xa0, 0x140):
            mb.w64(sys_o + o, 0x06410000 + o)
        mb.w32(sys_o + 0xc8, 9)
        stubs = {pc: mk_stub_ex(hex(pc), n_x=1) for pc in (
            0x02bfb320, 0x02b86bb0, 0x02bfb430, 0x02c002f0,
            0x02b7f2c0, 0x02bb7b80, 0x02b856c0, 0x02b92380, 0x02c14780,
        )}
        dr.run_case(f"02b8f130_g{int(gsnd!=0)}", 0x02b8f130, mb, stubs,
                    init_x={0: sys_o, 1: 2}, global_writes={slot_670: struct.pack("<Q", gsnd)})

    # 7. 0x02c98df0 (SoundSystem::calcPreUpdate_)
    slot_e80 = dr.read_nso_u64(0x042d0e80)
    slot_9f0 = dr.read_nso_u64(0x042d09f0)
    slot_a18 = dr.read_nso_u64(0x042d0a18)
    slot_c90 = dr.read_nso_u64(0x042d0c90)
    slot_388 = dr.read_nso_u64(0x04300388)
    for prev_b, new_b in ((0, 1), (1, 0), (1, 1)):
        mb = MemBuilder(); ss = mb.alloc(0x800)
        mb.w32(ss + 0x350, 0); mb.w8(ss + 0x7ec, prev_b)
        head = ss + 0x7a8; nd = mb.alloc(0x20); mb.w64(nd + 8, head); mb.w64(nd + 0x10, 0x06410000)
        mb.w64(ss + 0x7b0, nd)
        o9f0 = mb.alloc(0x20); vt9 = mb.alloc(0x60); fn9_48 = STUB_BASE + 0x800
        mb.w64(vt9 + 0x48, fn9_48); mb.w64(o9f0, vt9)
        vt_p = mb.alloc(0x100); fn_f0 = STUB_BASE + 0x804; mb.w64(vt_p + 0xf0, fn_f0)
        for o in (0x448, 0x478, 0x4a8): mb.w64(ss + o, vt_p)
        f_buf = mb.alloc(0x10); mb.wf32(f_buf, 0.42)
        mb.w64(ss + 0x7c8, 0x06420000); mb.w64(ss + 0x7d0, 0x06430000)
        mb.w64(ss + 0x7d8, 0x06440000); mb.w64(ss + 0x7e0, 0x06450000)
        oa18 = mb.alloc(0x20); vta = mb.alloc(0x20); fna_18 = STUB_BASE + 0x808
        mb.w64(vta + 0x18, fna_18); mb.w64(oa18, vta)
        stubs = {
            0x02c9f830: mk_stub_ex("02c9f830", n_x=1), 0x02c9ed60: mk_stub_ex("02c9ed60", n_x=1),
            fn9_48: mk_stub_ex("fn9_48", n_x=1, ret=new_b), fn_f0: mk_stub_ex("fn_f0", n_x=1, ret=f_buf),
            0x02bb2190: mk_stub_ex("02bb2190", n_x=1, n_s=2), 0x02bb2040: mk_stub_ex("02bb2040", n_x=1),
            0x02bb0900: mk_stub_ex("02bb0900", n_x=1), 0x02c01f60: mk_stub_ex("02c01f60", n_x=1),
            fna_18: mk_stub_ex("fna_18", n_x=1, ret=1), 0x02cac080: mk_stub_ex("02cac080", n_x=1),
            0x02b8f090: mk_stub_ex("02b8f090", n_x=1),
        }
        dr.run_case(f"02c98df0_{prev_b}_{new_b}", 0x02c98df0, mb, stubs, init_x={0: ss},
                    global_writes={
                        slot_e80: struct.pack("<Q", 0x06460000),
                        slot_9f0: struct.pack("<Q", o9f0),
                        slot_a18: struct.pack("<Q", oa18),
                        slot_c90: struct.pack("<Q", 0x06470000),
                        slot_388: struct.pack("<Q", 0x06480000),
                    })

    # 8. 0x02c99170 (SoundSystem::calcAsyncJob)
    slot_ca0 = dr.read_nso_u64(0x042d0ca0)
    mb = MemBuilder(); ss = mb.alloc(0x400); mb.w32(ss + 0x350, 1)
    o9f0 = mb.alloc(0x20); vt9 = mb.alloc(0x40); fn9_38 = STUB_BASE + 0x80c
    mb.w64(vt9 + 0x38, fn9_38); mb.w64(o9f0, vt9)
    stubs = {0x02c98df0: mk_stub_ex("02c98df0", n_x=1), fn9_38: mk_stub_ex("fn9_38", n_x=1, ret=3),
             0x02b8f130: mk_stub_ex("02b8f130", n_x=2)}
    dr.run_case("02c99170", 0x02c99170, mb, stubs,
                global_writes={slot_ca0: struct.pack("<Q", ss),
                               slot_9f0: struct.pack("<Q", o9f0),
                               slot_388: struct.pack("<Q", 0x06480000)})

    # 9. 0x02c6fea0 (Job #5 delegate thunk)
    fn_del = STUB_BASE + 0x810
    mb = MemBuilder(); job = mb.alloc(0x20); obj = mb.alloc(0x20); vt = mb.alloc(0x30)
    mb.w64(vt + 0x20, fn_del); mb.w64(obj, vt); mb.w64(job + 0x18, obj)
    dr.run_case("02c6fea0", 0x02c6fea0, mb, {fn_del: mk_stub_ex("del", n_x=1)}, init_x={0: job})
    print("  [PASS] Section 8: Job #5 (9 functions, 17 cases)")


def test_section8b_wavej(dr: DiffRunner):
    """Section 8B (Wave J Eng 3): 0x029e70d0, 0x02b24a80, 0x02b24c40 (cold main_p7!)."""
    # 1. 0x029e70d0 (agl::lght::LightObj::calcGlobal)
    fn_60 = STUB_BASE + 0x820
    for b_init in (0x00, 0x20, 0xDF, 0xFF):
        mb = MemBuilder()
        obj = mb.alloc(0x100); vt = mb.alloc(0x80)
        mb.w64(vt + 0x60, fn_60); mb.w64(obj, vt); mb.w8(obj + 0xb2, b_init)
        dr.run_case(f"029e70d0_{b_init:02x}", 0x029e70d0, mb,
                    {fn_60: mk_stub_ex("fn60", n_x=1)}, init_x={0: obj})

    # 2. 0x02b24a80 (gsys::ModelSceneShadow::calcCascadeViews)
    fn_cam20 = STUB_BASE + 0x824
    # Early-outs
    for tag, ba10, b4d0, b1660, mask550, vid, n_casc in (
        ("no_a10",  0, 1, 0, 0xF, 0, 2),
        ("no_4d0",  1, 0, 0, 0xF, 0, 2),
        ("has_1660",1, 1, 1, 0xF, 0, 2),
        ("no_bit",  1, 1, 0, 0x2, 0, 2),
        ("zero_c",  1, 1, 0, 0xF, 0, 0),
        ("c1_v0",   1, 1, 0, 0xF, 0, 1),
        ("c3_v2",   1, 1, 0, 0xF, 2, 3),
        ("oob_cl",  1, 1, 0, 0xF, 3, 2),
    ):
        mb = MemBuilder()
        x20 = mb.alloc(0x600)
        p8  = mb.alloc(0x1700)
        x19 = mb.alloc(0x40)
        mb.w64(x20 + 8, p8)
        mb.w8(p8 + 0xa10, ba10); mb.w8(p8 + 0x4d0, b4d0); mb.w8(p8 + 0x1660, b1660)
        mb.w32(x20 + 0x550, mask550)
        mb.w8(x19 + 8, vid)

        # arr480 (up to 4 x 0x1010)
        cap478 = 2 if tag == "oob_cl" else 4
        arr480 = mb.alloc(4 * 0x1010)
        mb.w32(x20 + 0x478, cap478); mb.w64(x20 + 0x480, arr480)
        x21 = arr480 + (vid * 0x1010 if vid < cap478 else 0)
        mb.w32(x21 + 0x238, n_casc)

        # e_arr (up to 3 x 0x5d0)
        e_cap = 1 if tag == "oob_cl" else 3
        e_arr = mb.alloc(3 * 0x5d0)
        mb.w32(x21 + 0x370, e_cap); mb.w64(x21 + 0x378, e_arr)
        for ci in range(3):
            for w in range(12):
                mb.w32(e_arr + ci * 0x5d0 + 0x270 + w * 4, 0x3F800000 + ci * 0x100 + w)

        # c_arr (dim0=3, dim1=3, stride 0x68) & p_arr (dim0=3, dim1=3, stride 0xf8)
        c_dim0 = 2 if tag == "oob_cl" else 3
        c_dim1 = 2 if tag == "oob_cl" else 3
        c_arr  = mb.alloc(9 * 0x68)
        p_arr  = mb.alloc(9 * 0xf8)
        cam_vt = mb.alloc(0x40); mb.w64(cam_vt + 0x20, fn_cam20)
        for ci in range(9):
            mb.w64(c_arr + ci * 0x68, cam_vt)
        mb.w32(x20 + 0x488, c_dim0); mb.w32(x20 + 0x48c, c_dim1); mb.w64(x20 + 0x490, c_arr)
        mb.w32(x20 + 0x498, c_dim0); mb.w32(x20 + 0x49c, c_dim1); mb.w64(x20 + 0x4a0, p_arr)

        def _st_7990(addr, xs, sbits, sp, rmem, wmem, rec, _skip=e_arr + 0x5d0 + 0x2a0):
            rec.append(("02b27990", xs[0]))
            return 1 if (xs[0] == _skip) else 0

        stubs = {
            0x02aa2440: mk_stub_ex("02aa2440", n_x=1),
            fn_cam20:   mk_stub_ex("cam20", n_x=2),
            0x02b27990: _st_7990,
            0x029a7de0: mk_stub_ex("029a7de0", n_x=3),
            0x02ade860: mk_stub_ex("02ade860", n_x=5),
        }
        dr.run_case(f"02b24a80_{tag}", 0x02b24a80, mb, stubs, init_x={0: x20, 1: x19})

    # 3. 0x02b24c40 (gsys::ModelSceneShadow::calcStaticBounds — cold main_p7!)
    fn_sub38 = STUB_BASE + 0x828
    fn_sub40 = STUB_BASE + 0x82c
    g_vec0   = dr.read_nso_u64(0x042d06b0)

    def _run_4c40(tag, h8, b7c0, b10e0, has_13d8, vid, cap13d8, init_bounds, mode):
        mb = MemBuilder()
        x20 = mb.alloc(0x1400)
        x19 = mb.alloc(0x420)
        mb.w16(x20 + 0x43c, h8)
        mb.w8(x20 + 0x7c0, b7c0)
        mb.w8(x20 + 0x10e0, b10e0)
        mb.w8(x19 + 8, vid)
        for i, fv in enumerate(init_bounds):
            mb.wf32(x20 + 0x1340 + i * 4, fv)

        if has_13d8:
            p13d8 = mb.alloc(0x240)
            v_arr = mb.alloc(4 * 0x0c)
            for i in range(4):
                mb.wf32(v_arr + i * 0x0c + 0, float(i + 1) * 1.5)
                mb.wf32(v_arr + i * 0x0c + 4, float(i + 1) * -2.25)
                mb.wf32(v_arr + i * 0x0c + 8, float(i + 1) * 3.75)
            mb.w32(p13d8 + 0x200, cap13d8)
            mb.w64(p13d8 + 0x208, v_arr)
            mb.w64(x20 + 0x13d8, p13d8)

        p3e8 = mb.alloc(0x100)
        mb.w64(x19 + 0x3e8, p3e8)
        ents_arr = mb.alloc(8 * 8)
        mb.w64(p3e8 + 0xa8, ents_arr)

        vt_single = mb.alloc(0x60); mb.w64(vt_single + 0x38, fn_sub38)
        vt_multi  = mb.alloc(0x60); mb.w64(vt_multi + 0x38, fn_sub38); mb.w64(vt_multi + 0x40, fn_sub40)
        sub38_ret = {}
        sub40_boxes = [
            (-30.5, -12.0, -40.25, 25.0, 18.5, 31.75),
            (0.0, 0.0, 0.0, 0.0, 0.0, 0.0),  # skipped (ret 0)
            (-5.0, -50.0, -2.0, 44.0, 9.0, 60.5),
        ]

        if mode == "empty":
            mb.w32(p3e8 + 0xbc, 0)
        elif mode == "mixed":
            mb.w32(p3e8 + 0xbc, 5)
            # Entry 0: bit 4 clear -> skipped
            e0 = mb.alloc(0x20); mb.w8(e0 + 8, 0x0f); mb.w64(ents_arr + 0, e0)
            # Entry 1: instanced (p10 != 0, 2 instances)
            e1 = mb.alloc(0x20); m1 = mb.alloc(0x20); x23_1 = mb.alloc(0x20)
            inst1 = mb.alloc(0x40); iarr1 = mb.alloc(0x20)
            o1a = mb.alloc(0xc0); o1b = mb.alloc(0xc0)
            mb.wf32(o1a + 0x98, 10.0); mb.wf32(o1a + 0x9c, -4.0); mb.wf32(o1a + 0xa0, 2.5); mb.wf32(o1a + 0xa4, 3.0)
            mb.wf32(o1b + 0x98, -8.5); mb.wf32(o1b + 0x9c, 15.0); mb.wf32(o1b + 0xa0, -12.0); mb.wf32(o1b + 0xa4, 5.5)
            mb.w64(iarr1 + 0, o1a); mb.w64(iarr1 + 8, o1b)
            mb.w64(inst1 + 0x10, iarr1); mb.w32(inst1 + 0x08, 2)
            mb.w64(x23_1 + 0x10, inst1); mb.w64(m1 + 8, x23_1); mb.w64(e1, m1); mb.w8(e1 + 8, 0x10)
            mb.w64(ents_arr + 8, e1)
            # Entry 2: non-instanced single sphere (vt[+0x38] -> 1)
            e2 = mb.alloc(0x20); m2 = mb.alloc(0x20); x23_2 = mb.alloc(0x20)
            mb.w64(m2, vt_single); mb.w64(m2 + 8, x23_2); mb.w64(e2, m2); mb.w8(e2 + 8, 0x10)
            mb.w64(ents_arr + 16, e2); sub38_ret[m2] = 1
            # Entry 3: non-instanced multi submesh (vt[+0x38] -> 3)
            e3 = mb.alloc(0x20); m3 = mb.alloc(0x20); x23_3 = mb.alloc(0x20)
            mb.w64(m3, vt_multi); mb.w64(m3 + 8, x23_3); mb.w64(e3, m3); mb.w8(e3 + 8, 0x10)
            mb.w64(ents_arr + 24, e3); sub38_ret[m3] = 3
            # Entry 4: instanced with 0 instances
            e4 = mb.alloc(0x20); m4 = mb.alloc(0x20); x23_4 = mb.alloc(0x20); inst4 = mb.alloc(0x40)
            mb.w32(inst4 + 0x08, 0)
            mb.w64(x23_4 + 0x10, inst4); mb.w64(m4 + 8, x23_4); mb.w64(e4, m4); mb.w8(e4 + 8, 0x10)
            mb.w64(ents_arr + 32, e4)

        def _st_35ab0(addr, xs, sbits, sp, rmem, wmem, rec):
            rec.append(("02b35ab0", xs[0]))
            return struct.unpack("<I", rmem(xs[0] + 8, 4))[0]

        def _st_38(addr, xs, sbits, sp, rmem, wmem, rec):
            rec.append(("vt38", xs[0], xs[1]))
            return sub38_ret.get(xs[0], 0)

        def _st_68c0(addr, xs, sbits, sp, rmem, wmem, rec):
            # Capture pre-call init at sp+8..sp+14 to verify x26 copy + 0.0f radius init!
            init_b = bytes(rmem(xs[1], 16))
            rec.append(("02ae68c0", xs[0], init_b))
            wmem(xs[1], struct.pack("<ffff", -20.0, 5.0, 14.0, 7.5))
            return 0

        def _st_40(addr, xs, sbits, sp, rmem, wmem, rec):
            sub_i = xs[2]
            init_b = bytes(rmem(xs[3], 24))
            rec.append(("vt40", xs[0], xs[1], sub_i, init_b))
            if sub_i == 1:
                return 0
            bx = sub40_boxes[sub_i]
            wmem(xs[3], struct.pack("<ffffff", *bx))
            return 1

        stubs = {
            0x02b35ab0: _st_35ab0,
            fn_sub38:   _st_38,
            0x02ae68c0: _st_68c0,
            fn_sub40:   _st_40,
            0x02aadf90: mk_stub_ex("02aadf90", n_x=1),
            0x02ade860: mk_stub_ex("02ade860", n_x=5),
        }
        dr.run_case(f"02b24c40_{tag}", 0x02b24c40, mb, stubs, init_x={0: x20, 1: x19},
                    global_writes={g_vec0: struct.pack("<fff", 1.25, -2.5, 3.75)})

    _run_4c40("early_out",  0x0000, 0, 0, False, 0, 2, (0, 0, 0, 1, 1, 1), "empty")
    _run_4c40("bit10_inv",  0x0400, 0, 0, True,  1, 3, (10.0, 0.0, 0.0, 5.0, 1.0, 1.0), "empty")
    _run_4c40("b7c0_valid", 0x0000, 1, 0, True,  3, 2, (-2.0, -3.0, -4.0, 5.0, 6.0, 7.0), "empty")
    _run_4c40("b10e0_invY", 0x0000, 0, 1, False, 0, 2, (-2.0, 9.0, -4.0, 5.0, 6.0, 7.0), "empty")
    _run_4c40("b10e0_invZ", 0x0000, 0, 1, False, 0, 2, (-2.0, -3.0, 8.0, 5.0, 6.0, 7.0), "empty")
    _run_4c40("scan_empty", 0x0404, 0, 0, True,  0, 3, (-1.0, -1.0, -1.0, 1.0, 1.0, 1.0), "empty")
    _run_4c40("scan_mixed", 0x0404, 0, 0, True,  2, 3, (0.0, 0.0, 0.0, 0.0, 0.0, 0.0), "mixed")
    print("  [PASS] Section 8B: Wave J Job #2 / cold main_p7 HLEs (3 functions, 19 cases)")


def test_native_tls_core_inline(tmp_dir: Path, nso_img: bytes, nso_sz: int):
    """Compile game_hot_hle_t36_jq_nngfx.c WITHOUT GAME_HOT_HLE_STANDALONE to verify that
    hle_game_02a29b80 & hle_game_02a29d10 inline GetTlsValue/GetCurrentCoreNumber/GetSystemTick
    directly via c->tpidrro + rt_current_core(c) + rt_ticks() with 0 dispatches to 0x0320e5c0/5e0/420."""
    native_c = tmp_dir / "native_t36_tls.c"
    native_c.write_text(r"""
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "cpu.h"
#include "nvn.h"
#include "game_hot_hle.h"

extern void hle_game_02a29b80(Cpu *c);
extern void hle_game_02a29d10(Cpu *c);
extern void hle_game_02b1e8f0(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

static uint32_t g_mock_core = 2u;
static uint64_t g_mock_tick = 0x11223344ull;
static int      g_forbidden_calls = 0;
static bool     g_mock_refl_cut = false;
bool acnh_perf_is_refl_cut(void) { return g_mock_refl_cut; }

HostFn   nvn_lookup_proc(const char *n) { (void)n; return NULL; }
uint64_t hle_register(const char *n, HostFn fn) { (void)n; (void)fn; return 0ull; }
void     hle_override(uint64_t a, HostFn fn, const char *n) { (void)a; (void)fn; (void)n; }
void     hle_sead_cs_lock(Cpu *c) { (void)c; }
void     hle_sead_cs_unlock(Cpu *c) { (void)c; }
uint32_t rt_current_core(const Cpu *c) { (void)c; return g_mock_core; }
uint64_t rt_ticks(void) { g_mock_tick += 7ull; return g_mock_tick; }
uint64_t ldx32(Cpu *c, uint64_t a) { return (uint64_t)le_ld32(c->mem + (uint32_t)a); }
uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) { le_st32(c->mem + (uint32_t)a, (uint32_t)v); return 0u; }

void rt_dispatch(Cpu *c) {
    if (c->pc == 0x0320e5c0ull || c->pc == 0x0320e5e0ull || c->pc == 0x0320e420ull) {
        g_forbidden_calls++;
    } else if (c->pc == 0x029cddb0ull) {
        c->x[0] = 1ull;
    } else if (c->pc == 0x029cdee0ull) {
        c->x[0] = 0x24ull;
    }
}

int run_t36_native_tls_test(uint8_t *arena, uint32_t slot_tls_idx) {
    g_guest_base = arena;
    uint32_t tpidrro = 0x06410000u, ttype = 0x06410400u;
    uint32_t mgr = 0x06420000u, dl_arr = 0x06421000u, ba = 0x06424000u;

    le_st32(arena + slot_tls_idx, 5u);
    le_st64(arena + tpidrro + 0x1f8u, (uint64_t)ttype);
    le_st32(arena + mgr + 0x100u, 4u);
    le_st64(arena + mgr + 0x108u, (uint64_t)dl_arr);
    arena[mgr + 0x111u] = 0u;
    arena[mgr + 0x112u] = 4u;
    for (uint32_t core = 0; core < 3u; core++) {
        uint32_t ch = mgr + core * 0x28u;
        le_st32(arena + ch + 0x88u, 2u);
        le_st64(arena + ch + 0x90u, (uint64_t)ba);
        le_st32(arena + ch + 0x98u, 0x40u);
        le_st32(arena + ch + 0x9cu, 0x1000u);
        le_st64(arena + ch + 0xa0u, 0x06480000ull);
        le_st32(arena + ch + 0xa8u, 0x10u);
        le_st32(arena + ch + 0xacu, 0x400u);
    }

    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = arena;
    c.sp  = 0x06310000ull;
    c.tpidrro = (uint64_t)tpidrro;

    // Case 1: TLS slot == 2 -> core = 1
    le_st64(arena + ttype + 0x80u + 5u * 8u, 2ull);
    g_forbidden_calls = 0;
    c.x[0] = (uint64_t)mgr; c.x[1] = 0x06430000ull; c.x[2] = 0x06431000ull; c.x[3] = 0x06432000ull; c.x[4] = 9u;
    hle_game_02a29b80(&c);
    if (g_forbidden_calls != 0 || (uint32_t)c.x[0] != 0u) return 1;
    if (arena[dl_arr + 0x278u] != 1u) return 2;
    if (le_ld64(arena + dl_arr + 0x268u) != 0x1122334bull) return 3;

    // endDL on core 1
    le_st32(arena + dl_arr + 0x24cu, 0x10u);
    c.x[0] = (uint64_t)mgr; c.x[1] = 0ull;
    hle_game_02a29d10(&c);
    if (g_forbidden_calls != 0 || c.x[0] != (uint64_t)dl_arr) return 4;
    if (le_ld32(arena + mgr + 1u * 0x28u + 0x98u) != 0x64u) return 5;
    if (le_ld64(arena + dl_arr + 0x270u) != 0x11223352ull) return 6;

    // Case 2: TLS slot == 0 -> fallback to rt_current_core(c) == 2
    le_st64(arena + ttype + 0x80u + 5u * 8u, 0ull);
    c.x[0] = (uint64_t)mgr; c.x[1] = 0x06430000ull; c.x[2] = 0x06431000ull; c.x[3] = 0x06432000ull; c.x[4] = 9u;
    hle_game_02a29b80(&c);
    if (g_forbidden_calls != 0 || (uint32_t)c.x[0] != 1u) return 7;
    if (arena[dl_arr + 0x398u + 0x278u] != 2u) return 8;

    c.x[0] = (uint64_t)mgr; c.x[1] = 1ull;
    hle_game_02a29d10(&c);
    if (g_forbidden_calls != 0 || le_ld32(arena + mgr + 2u * 0x28u + 0x98u) != 0x64u) return 9;

    // Case 3 (W3): 0x02b1e8f0 PlanarRefl gate respects acnh_perf_is_refl_cut()
    uint32_t pfx = 0x06440000u, cfg = 0x06441000u;
    le_st64(arena + pfx + 0x420u, 0x06442000ull);
    le_st64(arena + pfx + 8u, (uint64_t)cfg);
    arena[cfg + 0x550u] = 1u;
    g_mock_refl_cut = false;
    c.x[0] = (uint64_t)pfx;
    hle_game_02b1e8f0(&c);
    if (c.x[0] != 1ull) return 10;
    g_mock_refl_cut = true;
    c.x[0] = (uint64_t)pfx;
    hle_game_02b1e8f0(&c);
    if (c.x[0] != 0ull) return 11;
    g_mock_refl_cut = false;
    return 0;
}
""")
    wrap_c = tmp_dir / "t36_native_wrap.c"
    t36_src = (ROOT / "runtime" / "hle" / "game_hot_hle_t36_jq_nngfx.c").as_posix()
    wrap_c.write_text(f'#include "rt.h"\n#undef ACNH_HOT\n#define ACNH_HOT\n#include "{t36_src}"\n')
    lib_path = tmp_dir / "libt36_native_tls.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'nvn'}",
        str(wrap_c),
        str(native_c),
        "-lm",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    assert res.returncode == 0, f"Native t36 TLS compile failed:\n{res.stdout}\n{res.stderr}"
    lib = ctypes.CDLL(str(lib_path))
    lib.run_t36_native_tls_test.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    lib.run_t36_native_tls_test.restype = ctypes.c_int

    arena = (ctypes.c_uint8 * ARENA_SIZE)()
    ctypes.memmove(ctypes.addressof(arena) + MAIN_BASE, nso_img, nso_sz)
    slot_tls = struct.unpack_from("<Q", nso_img, 0x042d2198 - MAIN_BASE)[0]
    rc = lib.run_t36_native_tls_test(ctypes.addressof(arena), slot_tls)
    assert rc == 0, f"Native t36 TLS/core/tick inline check failed with code {rc}!"
    print("  [PASS] Native non-standalone TLS/Core/Tick inline (0x02a29b80/0x02a29d10: 0 PLT dispatches!)")


def main():
    nso_path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert nso_path.exists(), f"Missing ACNH main NSO at {nso_path}"

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        n_entries = lib.test_entry_count()
        table_pcs = [lib.test_entry_pc(i) for i in range(n_entries)]
        assert len(table_pcs) == len(set(table_pcs)), "Duplicate PC in t36 table!"
        print(f"Compiled game_hot_hle_t36_jq_nngfx.c ({n_entries} registered HLE entries). Loading NSO...")

        nso_img, nso_sz = load_relocated_nso(nso_path, MAIN_BASE)
        dr = DiffRunner(nso_img, nso_sz, lib)

        test_section1_nngfx(dr)
        test_section2_tbl1_helpers(dr)
        test_section3_tbl1_all16(dr)
        test_section4_job1(dr)
        test_section5_job2(dr)
        test_section6_job3(dr)
        test_section7_job4(dr)
        test_section8_job5(dr)
        test_section8b_wavej(dr)
        test_native_tls_core_inline(Path(td), nso_img, nso_sz)

        missing = sorted(set(table_pcs) - dr.tested_pcs)
        assert not missing, f"UNTESTED PCs in t36 table: {[hex(x) for x in missing]}"

        print(f"\nALL {n_entries}/{n_entries} T36 JQ+NNGFX+TBL1[0..15] HLE FUNCTIONS PASSED "
              f"100% 0-ULP UNICORN DIFFERENTIAL VERIFICATION ({dr.total_cases} cases + native TLS audit)!")


if __name__ == "__main__":
    main()
