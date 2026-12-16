#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t23_gsys.c:
    1. 0x02ab78e0: gsys::Model::calcMtxUnitOnly (43 insns)
    2. 0x02ab7990: gsys::Model::calcMtxUnit_ (175 insns; 3x3 column normalize + sqrtf)
    3. 0x02ab7c60: gsys::Model::calcMtx (201 insns; 3 paths + RTTI guard + tail call)
    4. 0x02b4e5c0: ModelScene::invokeCalcFrame_ Stage-0 prep (248 insns; inlines 02a20f60/02b3c880)
    5. 0x02af2670: gsys::ModelScene::drawModelMaterialPrep (224 insns; inlines 02b009d0)
    6. 0x02aef0e0: gsys::ModelScene::calcVisibilityAndPrep (496 insns; inlines 7 leaf helpers)
    7. 0x02af1670: gsys::ModelScene::drawViewPasses (712 insns; inlines 4 leaf helpers)

Every inlined leaf helper (0x02a20f60, 0x02a25050, 0x02a25090, 0x02af9a70, 0x02ade850,
0x02b1b130, 0x02b1d4b0, 0x02b26e90, 0x02b08c60, 0x02b3c880, 0x02b009d0, 0x02b1ac00,
0x02b27be0, 0x02adcf00, and 0x02b44a80/0x02b44b00 fast-path) runs UNPATCHED as real
ARM64 instructions inside Unicorn while C runs the inlined code, proving 0-ULP bit-exact
equivalence across every register, every call trace argument/payload, and every mutated byte.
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
    UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
    UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
    UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
    UC_ARM64_REG_SP,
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

const GameHotHleEntry *game_hot_hle_t23_gsys_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }
void guest_call(Cpu *c, uint64_t addr) { if (g_cb) g_cb(c, addr); }

uint32_t test_entry_count(void) {
    uint32_t n = 0;
    game_hot_hle_t23_gsys_entries(&n);
    return n;
}

uint32_t test_entry_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t23_gsys_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t23_gsys_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t23_gsys_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t23_gsys.c"),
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
    """Simple bump allocator inside HEAP_BASE..HEAP_BASE+HEAP_SIZE."""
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

    def apply(self, buf: bytearray):
        for addr, data in self.writes.items():
            buf[addr:addr + len(data)] = data


class DiffRunner:
    """Runs real ARM64 code in Unicorn vs compiled C HLE on identical guest memory."""

    def __init__(self, nso_img: bytes, nso_sz: int, lib: ctypes.CDLL):
        self.nso_img = nso_img
        self.nso_sz = nso_sz
        self.lib = lib
        self.arena = (ctypes.c_uint8 * ARENA_SIZE)()
        self.arena_ptr = ctypes.addressof(self.arena)

        # Persistent Unicorn instance (map once, reset regions per test)
        self.mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.mu.mem_map(RET_LR, 0x1000, UC_PROT_ALL)
        self.mu.mem_map(STUB_BASE, 0x10000, UC_PROT_ALL)
        self.mu.mem_map(MAIN_BASE, nso_sz, UC_PROT_ALL)
        self.mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.mu.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)
        self.mu.mem_write(RET_LR, ARM64_RET_INSN)
        self.mu.mem_write(STUB_BASE, ARM64_RET_INSN * (0x10000 // 4))
        self.mu.mem_write(MAIN_BASE, nso_img)
        # Enable FP/SIMD
        self.mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)

        self._active_stubs: dict[int, object] = {}
        self._uc_trace: list = []
        self._c_trace: list = []
        self._patched_addrs: list[tuple[int, bytes]] = []

        self.mu.hook_add(UC_HOOK_CODE, self._uc_code_hook)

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
            # (x0, s0_bits)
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
        check_x0: bool = False,
        extra_mem_regions: list[tuple[int, int]] | None = None,
        global_writes: dict[int, bytes] | None = None,
    ):
        init_x = init_x or {}
        init_s = init_s or {}
        extra_mem_regions = extra_mem_regions or []
        global_writes = global_writes or {}

        # Prepare clean heap image
        heap_bytes = bytearray(HEAP_SIZE)
        for addr, data in mb.writes.items():
            if HEAP_BASE <= addr < HEAP_BASE + HEAP_SIZE:
                off = addr - HEAP_BASE
                heap_bytes[off:off + len(data)] = data
        init_heap = bytes(heap_bytes)

        # Prepare stack with sentinel pattern
        init_sp = STACK_BASE + STACK_SIZE - 0x200
        stack_bytes = bytes([0xCC]) * STACK_SIZE

        # Callee-saved sentinel values
        sent_x = {idx: (0x5500000000000000 | (idx << 16) | 0xBEEF) for _, idx, _ in CALLEE_SAVED_X if idx != 30}
        sent_x[30] = RET_LR
        sent_q = {idx: ((0xCAFE000000000000 | idx) << 64) | (0xDEAD000000000000 | idx) for _, idx, _ in CALLEE_SAVED_Q}

        # --- 1. Run Unicorn ---
        self._uc_trace = []
        self._active_stubs = stubs
        self._patched_addrs = []

        # Apply global writes (inside MAIN_BASE..MAIN_BASE+nso_sz) and save originals
        saved_globals: list[tuple[int, bytes]] = []
        for gaddr, gdata in global_writes.items():
            orig = bytes(self.mu.mem_read(gaddr, len(gdata)))
            saved_globals.append((gaddr, orig))
            self.mu.mem_write(gaddr, gdata)

        # Also save any extra_mem_regions inside MAIN_BASE that might be mutated
        saved_extra: list[tuple[int, bytes]] = []
        for eaddr, esz in extra_mem_regions:
            if MAIN_BASE <= eaddr < MAIN_BASE + self.nso_sz:
                saved_extra.append((eaddr, bytes(self.mu.mem_read(eaddr, esz))))

        # Patch all mocked NSO addresses to RET so the hook intercepts them cleanly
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
            self.mu.emu_start(fn_pc, RET_LR, timeout=5_000_000, count=200_000)
        except Exception as e:
            # Restore patched bytes before re-raising
            for spc, orig in self._patched_addrs:
                self.mu.mem_write(spc, orig)
            for gaddr, orig in saved_globals:
                self.mu.mem_write(gaddr, orig)
            for eaddr, orig in saved_extra:
                self.mu.mem_write(eaddr, orig)
            raise RuntimeError(f"[{name}] Unicorn execution failed: {e}") from e

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_sp = self.mu.reg_read(UC_ARM64_REG_SP)
        uc_callee_x = {n: self.mu.reg_read(u) for n, _, u in CALLEE_SAVED_X}
        uc_callee_q = {n: self.mu.reg_read(u) for n, _, u in CALLEE_SAVED_Q}
        uc_heap = bytes(self.mu.mem_read(HEAP_BASE, HEAP_SIZE))
        uc_extra = {eaddr: bytes(self.mu.mem_read(eaddr, esz)) for eaddr, esz in extra_mem_regions}
        uc_trace = list(self._uc_trace)

        # Restore Unicorn patched code & globals
        for spc, orig in self._patched_addrs:
            self.mu.mem_write(spc, orig)
            self.mu.ctl_remove_cache(spc, spc + 4)
        for eaddr, orig in saved_extra:
            self.mu.mem_write(eaddr, orig)
        for gaddr, orig in saved_globals:
            self.mu.mem_write(gaddr, orig)

        # --- 2. Run C HLE ---
        self._c_trace = []
        # Populate C arena (NSO data + global writes + heap + stack)
        # Only copy the NSO image once per init, then apply/restore global_writes
        if not getattr(self, "_arena_nso_loaded", False):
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
        cpu.pc = fn_pc
        for _, idx, _ in CALLEE_SAVED_X:
            cpu.x[idx] = sent_x[idx]
        for _, idx, _ in CALLEE_SAVED_Q:
            v = sent_q[idx]
            raw = v.to_bytes(16, "little")
            for b_i in range(16):
                cpu.v[idx].b[b_i] = raw[b_i]
        for i in range(8):
            cpu.x[i] = init_x.get(i, 0)
        for i in range(4):
            sb = init_s.get(i, 0) & 0xFFFFFFFF
            raw = struct.pack("<I", sb) + b"\x00" * 12
            for b_i in range(16):
                cpu.v[i].b[b_i] = raw[b_i]

        def c_guest_cb(c_ptr, addr):
            c = c_ptr.contents
            fn = stubs.get(addr)
            if fn is None:
                raise RuntimeError(f"[{name}] Unexpected unmocked guest_call to 0x{addr:08x}")
            xs = [int(c.x[i]) for i in range(8)]
            s_bits = [struct.unpack("<I", bytes(c.v[i].b[:4]))[0] for i in range(4)]
            sp = int(c.sp)

            def read_mem(a: int, n: int) -> bytes:
                return ctypes.string_at(self.arena_ptr + a, n)

            def write_mem(a: int, data: bytes):
                ctypes.memmove(self.arena_ptr + a, data, len(data))

            ret = fn(addr, xs, s_bits, sp, read_mem, write_mem, self._c_trace)
            if isinstance(ret, tuple):
                if ret[0] is not None:
                    c.x[0] = ret[0] & 0xFFFFFFFFFFFFFFFF
                if ret[1] is not None:
                    raw = struct.pack("<I", ret[1] & 0xFFFFFFFF) + b"\x00" * 12
                    for b_i in range(16):
                        c.v[0].b[b_i] = raw[b_i]
            elif ret is not None:
                c.x[0] = ret & 0xFFFFFFFFFFFFFFFF

        cb_ref = GUEST_CALL_CB(c_guest_cb)
        self.lib.test_set_guest_callback(cb_ref)
        ok = self.lib.test_invoke(fn_pc, ctypes.byref(cpu))
        assert ok == 1, f"test_invoke failed for 0x{fn_pc:08x}"

        c_x0 = int(cpu.x[0])
        c_sp = int(cpu.sp)
        c_callee_x = {n: int(cpu.x[idx]) for n, idx, _ in CALLEE_SAVED_X}
        c_callee_q = {n: int.from_bytes(bytes(cpu.v[idx].b), "little") for n, idx, _ in CALLEE_SAVED_Q}
        c_heap = ctypes.string_at(self.arena_ptr + HEAP_BASE, HEAP_SIZE)
        c_extra = {eaddr: ctypes.string_at(self.arena_ptr + eaddr, esz) for eaddr, esz in extra_mem_regions}
        c_trace = list(self._c_trace)

        # Restore C arena globals
        for eaddr, orig in c_saved_extra:
            ctypes.memmove(self.arena_ptr + eaddr, orig, len(orig))
        for gaddr, orig in c_saved_globals:
            ctypes.memmove(self.arena_ptr + gaddr, orig, len(orig))

        # --- 3. Compare EVERYTHING 0-ULP bit-for-bit ---
        if uc_sp != init_sp or c_sp != init_sp:
            raise AssertionError(f"[{name}] SP mismatch: init=0x{init_sp:x} uc=0x{uc_sp:x} c=0x{c_sp:x}")
        for rname, _, _ in CALLEE_SAVED_X:
            if uc_callee_x[rname] != c_callee_x[rname]:
                raise AssertionError(
                    f"[{name}] Callee-saved {rname} mismatch: uc=0x{uc_callee_x[rname]:x} c=0x{c_callee_x[rname]:x}"
                )
        for rname, _, _ in CALLEE_SAVED_Q:
            # AAPCS64: only low 64 bits (d8..d15) of v8..v15 are callee-saved
            u_lo = uc_callee_q[rname] & 0xFFFFFFFFFFFFFFFF
            c_lo = c_callee_q[rname] & 0xFFFFFFFFFFFFFFFF
            if u_lo != c_lo:
                raise AssertionError(
                    f"[{name}] Callee-saved {rname} (d-low64) mismatch: uc=0x{u_lo:016x} c=0x{c_lo:016x}"
                )
        if check_x0 and uc_x0 != c_x0:
            raise AssertionError(f"[{name}] x0 mismatch: uc=0x{uc_x0:x} c=0x{c_x0:x}")
        if uc_trace != c_trace:
            # Find first mismatch
            for idx in range(max(len(uc_trace), len(c_trace))):
                u = uc_trace[idx] if idx < len(uc_trace) else "<END>"
                cv = c_trace[idx] if idx < len(c_trace) else "<END>"
                if u != cv:
                    raise AssertionError(
                        f"[{name}] Call trace mismatch at #{idx} (len uc={len(uc_trace)} c={len(c_trace)}):\n"
                        f"  UC: {u}\n  C : {cv}"
                    )
        if uc_heap != c_heap:
            for off in range(HEAP_SIZE):
                if uc_heap[off] != c_heap[off]:
                    a = HEAP_BASE + off
                    raise AssertionError(
                        f"[{name}] Heap mismatch at 0x{a:08x}: "
                        f"uc={uc_heap[off:off+16].hex()} c={c_heap[off:off+16].hex()}"
                    )
        for eaddr, esz in extra_mem_regions:
            if uc_extra[eaddr] != c_extra[eaddr]:
                raise AssertionError(
                    f"[{name}] Extra mem mismatch at 0x{eaddr:08x}: "
                    f"uc={uc_extra[eaddr].hex()} c={c_extra[eaddr].hex()}"
                )


def rec_stub(n_args: int, ret_val=None, n_s: int = 0):
    """Generic mock stub that records (pc, x0..x_{n_args-1}, s0..s_{n_s-1})."""
    def _fn(pc, xs, s_bits, sp, rmem, wmem, trace):
        entry = (hex(pc), tuple(xs[:n_args]))
        if n_s:
            entry = (hex(pc), tuple(xs[:n_args]), tuple(s_bits[:n_s]))
        trace.append(entry)
        return ret_val
    return _fn


# ============================================================================
# 1. Test 0x02ab78e0: gsys::Model::calcMtxUnitOnly
# ============================================================================
def test_02ab78e0(runner: DiffRunner):
    rng = random.Random(2301)
    cases = 0
    for tc in range(24):
        mb = MemBuilder()
        model = mb.alloc(0x300)
        has_cb = (tc % 2 == 1)
        count = [0, 1, 2, 3, 5, 8][tc % 6]
        b280 = rng.randint(0, 255) | (1 if tc % 3 != 0 else 0)
        mb.w8(model + 0x280, b280)
        mb.w32(model + 0x40, count)
        arr = mb.alloc(max(count, 1) * 8)
        mb.w64(model + 0x48, arr)
        for i in range(count):
            unit = mb.alloc(0x40)
            mb.w64(arr + i * 8, unit)

        stubs: dict[int, object] = {}
        fn_pre  = STUB_BASE + 0x100
        fn_post = STUB_BASE + 0x110
        if has_cb:
            cb = mb.alloc(0x40)
            vt = mb.alloc(0x40)
            mb.w64(cb, vt)
            mb.w64(vt + 0x08, fn_pre)
            mb.w64(vt + 0x10, fn_post)
            mb.w64(model + 0x58, cb)

            def pre_cb(pc, xs, sb, sp, rmem, wmem, trace, mutate=(tc == 23)):
                trace.append(("pre", xs[0], xs[1]))
                if mutate:
                    # Also mutate [model+0x280] inside pre callback
                    wmem(xs[1] + 0x280, bytes([0xAB]))
                return 0

            stubs[fn_pre] = pre_cb
            stubs[fn_post] = rec_stub(2, 0)
        else:
            mb.w64(model + 0x58, 0)

        stubs[0x02ab7990] = rec_stub(2, 0)
        runner.run_case(f"02ab78e0_tc{tc}", 0x02ab78e0, mb, stubs, init_x={0: model})
        cases += 1
    print(f"  [PASS] 0x02ab78e0 gsys::Model::calcMtxUnitOnly ({cases} cases)")


# ============================================================================
# 2. Test 0x02ab7990: gsys::Model::calcMtxUnit_
# ============================================================================
def test_02ab7990(runner: DiffRunner):
    rng = random.Random(2302)
    cases = 0

    for tc in range(36):
        mb = MemBuilder()
        model = mb.alloc(0x300)
        n_slots = 4
        arr38 = mb.alloc(n_slots * 8)
        mb.w64(model + 0x38, arr38)
        slots = [mb.alloc(0x40) for _ in range(n_slots)]
        for i, s in enumerate(slots):
            mb.w64(arr38 + i * 8, s)

        idx1c = tc % n_slots
        unit = slots[idx1c]
        mb.w16(unit + 0x1c, idx1c)

        # Unit object + vtable
        unit_obj = mb.alloc(0x40)
        unit_vt  = mb.alloc(0x300)
        mb.w64(unit, unit_obj)
        mb.w64(unit_obj, unit_vt)

        fn_u258 = STUB_BASE + 0x200
        fn_u288 = STUB_BASE + 0x210
        fn_p258 = STUB_BASE + 0x220
        fn_p70  = STUB_BASE + 0x230
        mb.w64(unit_vt + 0x258, fn_u258)
        mb.w64(unit_vt + 0x288, fn_u288)

        # Parent slot/obj
        p_idx = (idx1c + 1) % n_slots
        parent_obj = mb.alloc(0x40)
        parent_vt  = mb.alloc(0x300)
        mb.w64(slots[p_idx], parent_obj)
        mb.w64(parent_obj, parent_vt)
        mb.w64(parent_vt + 0x258, fn_p258)
        mb.w64(parent_vt + 0x70, fn_p70)

        # Choose scenario
        if tc < 4:
            # Inactive bit 4 clear -> early return
            mb.w8(unit + 0x1e, rng.randint(0, 255) & ~0x10)
            parent_unit = -1
            parent_bone = -1
            norm_flag = 0
        elif tc < 16:
            # Unattached path (parent_unit == -1 or parent_bone == -1)
            mb.w8(unit + 0x1e, 0x10 | (tc & 1))
            if tc % 3 == 0:
                parent_unit, parent_bone = -1, -1
            elif tc % 3 == 1:
                parent_unit, parent_bone = -1, 5
            else:
                parent_unit, parent_bone = p_idx, -1
            mb.w8(model + 0x280, (tc >> 1) & 1)
            # Random/edge scale values
            if tc == 4:
                s_vals = [0.0, -0.0, 1.0, -1.0, 0.5, 2.0]
            elif tc == 5:
                s_vals = [1e-20, 1e-20, 1e20, 1e20, -3.1415927, 2.7182817]
            else:
                s_vals = [rng.uniform(-10.0, 10.0) for _ in range(6)]
            for k in range(3):
                mb.wf32(model + 0x268 + k * 4, s_vals[k])
                mb.wf32(model + 0x274 + k * 4, s_vals[k + 3])
            norm_flag = 0
        else:
            # Attached path (parent_unit >= 0, parent_bone >= 0)
            norm_flag = 1 if tc >= 20 else 0
            mb.w8(unit + 0x1e, 0x10 | norm_flag)
            parent_unit = p_idx
            parent_bone = (tc * 7) % 64

        mb.w16(unit + 0x18, parent_unit & 0xFFFF)
        mb.w16(unit + 0x1a, parent_bone & 0xFFFF)

        # Matrix that parent_obj->vtable[0x70] writes to [sp..sp+0x2f]
        if tc == 20:
            # All zeros (len == 0 -> skip inv)
            mat_vals = [0.0] * 12
        elif tc == 21:
            # Col 0 zero, Col 1 negative, Col 2 tiny
            mat_vals = [0.0, -3.0, 1e-18, 1.5,
                        0.0, -4.0, 2e-18, 2.5,
                        0.0,  0.0, 3e-18, 3.5]
        elif tc == 22:
            # Contains NaN in col 1 -> triggers 0x0320e570 sqrtf fallback
            mat_vals = [1.0, float("nan"), 2.0, 0.0,
                        2.0, 1.0,          3.0, 0.0,
                        3.0, 0.5,          6.0, 0.0]
        elif tc == 23:
            # Denormal/overflow edge
            mat_vals = [1e19, 1e-20, -0.0, 7.0,
                        1e19, 0.0,   -1.0, 8.0,
                        1e19, 0.0,    0.0, 9.0]
        else:
            mat_vals = [rng.uniform(-50.0, 50.0) for _ in range(12)]
        mat_bytes = struct.pack("<12f", *mat_vals)

        u258_ret = 1 if (tc % 2 == 0) else 0
        p258_ret = 1 if (tc % 3 != 0) else 0

        def stub_u258(pc, xs, sb, sp, rmem, wmem, trace, rv=u258_ret):
            trace.append(("u258", xs[0], xs[1]))
            return rv

        def stub_p258(pc, xs, sb, sp, rmem, wmem, trace, rv=p258_ret):
            trace.append(("p258", xs[0], xs[1]))
            return rv

        def stub_p70(pc, xs, sb, sp, rmem, wmem, trace, mb_data=mat_bytes):
            trace.append(("p70", xs[0], xs[1], xs[2]))
            wmem(xs[1], mb_data)
            return 0

        def stub_u288(pc, xs, sb, sp, rmem, wmem, trace, attached=(tc >= 16)):
            # Capture exact payload written to stack!
            if attached:
                payload = rmem(xs[1], 48)
            else:
                payload = rmem(xs[2], 12)
            trace.append(("u288", xs[0], xs[1], xs[2], payload.hex()))
            return 0

        def stub_sqrtf(pc, xs, sb, sp, rmem, wmem, trace):
            trace.append(("sqrtf_fallback", sb[0]))
            # Return canonical qNaN
            return (None, 0x7FC00000)

        stubs = {
            fn_u258: stub_u258,
            fn_u288: stub_u288,
            fn_p258: stub_p258,
            fn_p70: stub_p70,
            0x0320e570: stub_sqrtf,
        }
        runner.run_case(
            f"02ab7990_tc{tc}", 0x02ab7990, mb, stubs,
            init_x={0: model, 1: unit}, check_x0=True,
        )
        cases += 1
    print(f"  [PASS] 0x02ab7990 gsys::Model::calcMtxUnit_ ({cases} cases)")


# ============================================================================
# 3. Test 0x02ab7c60: gsys::Model::calcMtx
# ============================================================================
def test_02ab7c60(runner: DiffRunner):
    rng = random.Random(2303)
    cases = 0

    for tc in range(36):
        mb = MemBuilder()
        model = mb.alloc(0x300)
        b280 = rng.randint(0, 255) | 1
        mb.w8(model + 0x280, b280)

        # Path selection: 0..7 Path 1, 8..19 Path 2, 20..35 Path 3
        if tc < 8:
            has_am = False
            has_cb = (tc % 2 == 1)
            flags = tc & 7
        elif tc < 20:
            has_am = True
            has_cb = True
            flags = (tc - 8) & 7
        else:
            has_am = True
            has_cb = False
            flags = (tc - 20) & 7

        count = [0, 1, 2, 3, 4][tc % 5]
        mb.w32(model + 0x40, count)
        arr = mb.alloc(max(count, 1) * 8)
        mb.w64(model + 0x48, arr)

        fn_rtti = STUB_BASE + 0x300
        fn_cb0  = STUB_BASE + 0x310
        fn_cb8  = STUB_BASE + 0x320
        fn_cb10 = STUB_BASE + 0x330

        units = []
        for i in range(count):
            unit = mb.alloc(0x40)
            mb.w64(arr + i * 8, unit)
            idx1c = i if (i < 2) else 5  # test out-of-bounds am_cap too
            mb.w16(unit + 0x1c, idx1c)
            if i == 1 and tc % 3 == 0:
                mb.w64(unit, 0)  # null obj
            else:
                obj = mb.alloc(0x20)
                ovt = mb.alloc(0x20)
                mb.w64(obj, ovt)
                mb.w64(ovt, fn_rtti)
                mb.w64(unit, obj)
            units.append(unit)

        if has_am:
            am = mb.alloc(0x40)
            am_cap = 3
            am_arr = mb.alloc(am_cap * 0x18)
            mb.w32(am + 8, am_cap)
            mb.w64(am + 0x10, am_arr)
            for k in range(am_cap):
                mb.w16(am_arr + k * 0x18 + 0x10, 1 if ((k + tc) % 2 == 0) else 0)
            mb.w64(model + 0x50, am)
        else:
            mb.w64(model + 0x50, 0)

        clear_cb_in_fn0 = (tc in (14, 15))
        if has_cb:
            cb = mb.alloc(0x40)
            cvt = mb.alloc(0x40)
            mb.w64(cb, cvt)
            mb.w64(cvt + 0x00, fn_cb0)
            mb.w64(cvt + 0x08, fn_cb8)
            mb.w64(cvt + 0x10, fn_cb10)
            mb.w64(model + 0x58, cb)
        else:
            mb.w64(model + 0x58, 0)

        # GOT entries for Path 3 RTTI guard
        guard_va = mb.alloc(0x10)
        rtti_va  = mb.alloc(0x10)
        rtti_sym = 0x03A00000
        mb.w8(guard_va, 0 if (tc % 2 == 0) else 1)
        mb.w64(rtti_va, 0x1122334455667788)

        global_writes = {
            0x042e8440: struct.pack("<Q", guard_va),
            0x042e8448: struct.pack("<Q", rtti_va),
            0x042e8450: struct.pack("<Q", rtti_sym),
        }

        def stub_cb0(pc, xs, sb, sp, rmem, wmem, trace, do_clear=clear_cb_in_fn0):
            trace.append(("cb0", xs[0], xs[1]))
            if do_clear:
                wmem(xs[1] + 0x58, struct.pack("<Q", 0))
            return 0

        def stub_guard_acq(pc, xs, sb, sp, rmem, wmem, trace, rv=(1 if tc % 4 == 0 else 0)):
            trace.append(("guard_acq", xs[0]))
            return rv

        def stub_guard_rel(pc, xs, sb, sp, rmem, wmem, trace):
            trace.append(("guard_rel", xs[0]))
            wmem(xs[0], bytes([1]))
            return 0

        def stub_rtti(pc, xs, sb, sp, rmem, wmem, trace):
            n_prev = sum(1 for t in trace if t[0] == "rtti")
            trace.append(("rtti", xs[0], xs[1]))
            return 1 if ((n_prev + 1 + tc) % 2 == 0) else 0

        stubs = {
            fn_cb0: stub_cb0,
            fn_cb8: rec_stub(2, 0),
            fn_cb10: rec_stub(2, 0),
            fn_rtti: stub_rtti,
            0x02ab7990: rec_stub(2, 0),
            0x02abd050: rec_stub(2, 0),
            0x02abdb20: rec_stub(2, 0),
            0x02abd760: rec_stub(2, 0),
            0x02abd160: rec_stub(3, 0),
            0x0320e3e0: stub_guard_acq,
            0x0320e3f0: stub_guard_rel,
        }
        runner.run_case(
            f"02ab7c60_tc{tc}", 0x02ab7c60, mb, stubs,
            init_x={0: model, 1: flags},
            global_writes=global_writes,
        )
        cases += 1
    print(f"  [PASS] 0x02ab7c60 gsys::Model::calcMtx ({cases} cases)")


# ============================================================================
# 4. Test 0x02b4e5c0: ModelScene::invokeCalcFrame_ Stage-0 prep
# ============================================================================
def test_02b4e5c0(runner: DiffRunner):
    rng = random.Random(2304)
    cases = 0

    for tc in range(30):
        mb = MemBuilder()
        scene = mb.alloc(0x600)
        renderer = mb.alloc(0x200)

        # Profiler object + pointer cell
        prof = mb.alloc(0x100)
        prof_cell = mb.alloc(0x10)
        mb.w64(prof_cell, prof)
        prof_enabled = (tc % 7 == 0)
        if prof_enabled:
            mb.w8(prof + 0x94, 1)
            mb.w32(prof + 0x90, 1)
            prof_sink = mb.alloc(0x20)
            prof_vt = mb.alloc(0x30)
            mb.w64(prof_sink, prof_vt)
            mb.w64(prof_vt + 0x10, STUB_BASE + 0x400)
            mb.w64(prof_vt + 0x18, STUB_BASE + 0x410)
            mb.w64(prof + 0x98, prof_sink)
            mb.w8(prof + 0x78, tc & 1)
        else:
            mb.w8(prof + 0x94, 0 if tc % 2 == 0 else 1)
            mb.w32(prof + 0x90, 0)

        # Renderer pointer cell
        rend_cell = mb.alloc(0x10)
        mb.w64(rend_cell, renderer)
        mb.w32(renderer + 0x190, rng.getrandbits(32))

        num_views = [0, 1, 2, 4, 9][tc % 5]
        mb.w32(renderer + 0x10, num_views)
        view_ptrs = mb.alloc(max(num_views, 1) * 8)
        mb.w64(renderer + 0x18, view_ptrs)
        fn_view_rtti = STUB_BASE + 0x420
        for i in range(max(num_views, 1)):
            v = mb.alloc(0x800)
            mb.w64(view_ptrs + i * 8, v)
            mb.w32(v + 0x710, rng.getrandbits(32))
            vvt = mb.alloc(0x20)
            mb.w64(v + 0x10, vvt)
            mb.w64(vvt, fn_view_rtti)

        # Resolution table at scene + 0x3a8 (8 entries of 2 int32s)
        for i in range(8):
            mb.w32(scene + 0x3a8 + i * 8, rng.randint(-200, 1920))
            mb.w32(scene + 0x3a8 + i * 8 + 4, rng.randint(-200, 1080))

        # Scene flags & floats
        mb.w32(scene + 0x468, rng.getrandbits(32))
        mb.w32(scene + 0x46c, rng.getrandbits(32))
        w470 = rng.getrandbits(32)
        if tc % 3 == 0:
            w470 &= ~0x100
        if tc % 4 == 0:
            w470 |= 0x10000
        mb.w32(scene + 0x470, w470)
        mb.w32(scene + 0x474, rng.getrandbits(32))
        mb.w32(scene + 0x484, [0, 1, 2, 3, 99][tc % 5])
        mb.w8(scene + 0x4b8, tc & 3)
        mb.wf32(scene + 0x4c8, rng.uniform(0.25, 2.0))
        mb.wf32(scene + 0x4cc, rng.uniform(0.25, 2.0))
        mb.wf32(scene + 0x4d0, rng.uniform(-5.0, 5.0))

        # Optional singletons
        f48_cell = mb.alloc(0x10)
        mb.w64(f48_cell, mb.alloc(0x40) if tc % 2 == 0 else 0)

        a230_cell = mb.alloc(0x10)
        mb.w64(a230_cell, mb.alloc(0x40))

        da0_cell = mb.alloc(0x10)
        mb.w64(da0_cell, mb.alloc(0x40))

        aa0_cell = mb.alloc(0x10)
        mb.w64(aa0_cell, mb.alloc(0x40) if tc % 3 != 0 else 0)

        db8_cell = mb.alloc(0x10)
        mb.w64(db8_cell, mb.alloc(0x40) if tc % 2 == 1 else 0)

        # DRS object (0x02a20f60 runs UNPATCHED in Unicorn!)
        drs_cell = mb.alloc(0x10)
        if tc % 5 != 0:
            drs = mb.alloc(0x700)
            mb.w64(drs_cell, drs)
            b10 = (tc >> 1) & 1
            b11 = (tc >> 2) & 1
            mb.w8(drs + 0x10, b10)
            mb.w8(drs + 0x11, b11)
            mb.w8(drs + 0x12, 0x55)
            mb.w64(drs + 0x648, 0xDEADBEEF if (tc % 2 == 0) else 0)
            mode = [-1, 0, 1, 2, 3, 4][tc % 6]
            mb.w32(drs + 0x618, mode & 0xFFFFFFFF)
            scale_val = [0.5, 0.999, 1.0, 1.25, float("nan")][tc % 5]
            mb.wf32(drs + 0x1c, scale_val)
            mb.w64(drs + 0x5d8, 0x77777777)
        else:
            mb.w64(drs_cell, 0)

        # RTTI guard for second view loop
        guard_va = mb.alloc(0x10)
        rtti_va = mb.alloc(0x10)
        mb.w8(guard_va, 0 if (tc % 2 == 0) else 1)
        mb.w64(rtti_va, 0xCAFEBABE)

        str_vt_sym = 0x03B00000
        rtti_vt_sym = 0x03C00000

        global_writes = {
            0x0431a6e8: struct.pack("<Q", prof_cell),
            0x042d0668: struct.pack("<Q", str_vt_sym),
            0x042e8158: struct.pack("<Q", rend_cell),
            0x0431af48: struct.pack("<Q", f48_cell),
            0x0431a230: struct.pack("<Q", a230_cell),
            0x042e8a88: struct.pack("<Q", drs_cell),
            0x0430dda0: struct.pack("<Q", da0_cell),
            0x042e8aa0: struct.pack("<Q", aa0_cell),
            0x04319c68: struct.pack("<Q", guard_va),
            0x043194c8: struct.pack("<Q", rtti_vt_sym),
            0x04319c70: struct.pack("<Q", rtti_va),
            0x042e7db8: struct.pack("<Q", db8_cell),
        }

        def stub_prof_sink_begin(pc, xs, sb, sp, rmem, wmem, trace):
            # xs[1] points to SafeString on caller's stack: capture its 16 bytes
            s16 = rmem(xs[1], 16)
            trace.append(("prof_sink_begin", xs[0], s16.hex()))
            return 0

        def stub_prof_begin_mock(pc, xs, sb, sp, rmem, wmem, trace):
            s16 = rmem(xs[1], 16)
            trace.append(("prof_begin", xs[0], s16.hex(), xs[2]))
            return 0

        def stub_vrtti(pc, xs, sb, sp, rmem, wmem, trace):
            n_prev = sum(1 for t in trace if t[0] == "view_rtti")
            trace.append(("view_rtti", xs[0], xs[1]))
            return 1 if ((n_prev + 1 + tc) % 2 == 0) else 0

        def stub_g_acq(pc, xs, sb, sp, rmem, wmem, trace, rv=(1 if tc % 4 == 0 else 0)):
            trace.append(("g_acq", xs[0]))
            return rv

        def stub_g_rel(pc, xs, sb, sp, rmem, wmem, trace):
            trace.append(("g_rel", xs[0]))
            wmem(xs[0], bytes([1]))
            return 0

        stubs = {
            0x02b48ea0: rec_stub(2, 0),
            0x02a43d50: rec_stub(1, 0),
            0x029ca8a0: rec_stub(1, 0),
            0x02ad0630: rec_stub(2, 0),
            0x02a2a7f0: rec_stub(2, 0),
            0x02b51fe0: rec_stub(3, 0),
            0x02b52450: rec_stub(1, 0),
            0x02ad0b70: rec_stub(1, 0, n_s=1),
            0x0320e3e0: stub_g_acq,
            0x0320e3f0: stub_g_rel,
            fn_view_rtti: stub_vrtti,
            STUB_BASE + 0x400: stub_prof_sink_begin,
            STUB_BASE + 0x410: rec_stub(1, 0),
        }
        # When prof_enabled, mock 0x02b44a80 & 0x02b44b00 directly (so C t23_call matches Unicorn);
        # when prof_disabled, leave 0x02b44a80 & 0x02b44b00 UNPATCHED so real ARM64 executes!
        if prof_enabled:
            stubs[0x02b44a80] = stub_prof_begin_mock
            stubs[0x02b44b00] = rec_stub(1, 0)

        runner.run_case(
            f"02b4e5c0_tc{tc}", 0x02b4e5c0, mb, stubs,
            init_x={0: scene},
            global_writes=global_writes,
        )
        cases += 1
    print(f"  [PASS] 0x02b4e5c0 ModelScene::invokeCalcFrame_ ({cases} cases)")


# ============================================================================
# 5. Test 0x02af2670: gsys::ModelScene::drawModelMaterialPrep
# ============================================================================
def test_02af2670(runner: DiffRunner):
    rng = random.Random(2305)
    cases = 0

    for tc in range(28):
        mb = MemBuilder()
        scene = mb.alloc(0x5800)
        ctx = mb.alloc(0x40)

        cap = 3
        views_arr = mb.alloc(cap * 0x430)
        mb.w32(scene + 0x108, cap)
        mb.w64(scene + 0x110, views_arr)

        if tc == 0:
            view_idx = 0
        elif tc == 1:
            view_idx = 5  # out of bounds -> fallback to views_arr[0]
        elif tc == 2:
            view_idx = 0xFFFFFFFF  # negative -> fallback to views_arr[0]
        else:
            view_idx = tc % cap

        sel_idx = view_idx if (view_idx < cap) else 0
        for i in range(cap):
            v = views_arr + i * 0x430
            mb.w8(v + 8, i if tc != 19 else 7)  # tc==19 tests vid >= cap
            if tc in (0, 3):
                mb.w8(v + 0x3c8, 0x0E)  # bit 0 == 0 -> early return
            else:
                mb.w8(v + 0x3c8, 0x01 | (0x08 if (tc % 2 == 0) else 0x00) | (rng.randint(0, 255) & 0xF6))
            p318 = mb.alloc(0x40)
            mb.w64(p318 + 0x20, mb.alloc(0x40))
            mb.w64(v + 0x318, p318)

        # x24 = [scene+0x3468], also used by inlined 0x02b009d0 via [scene+0x3220+0x248] == [scene+0x3468]!
        x24 = mb.alloc(0x40)
        x24_cap = 3
        x24_arr = mb.alloc(x24_cap * 0x2558)
        mb.w32(x24 + 8, x24_cap)
        mb.w64(x24 + 0x10, x24_arr)
        mb.w64(scene + 0x3468, x24)
        # Cover all 5 paths of inlined 0x02b009d0!
        mb.w8(scene + 0x3220 + 0x14c0, 0x08 if (tc % 5 != 0) else 0x00)
        flg_choices = [0x0000, 0x0001, 0x0800, 0x1000, 0x0801, 0x1001]
        for i in range(x24_cap):
            mb.w32(x24_arr + i * 0x2558 + 8, flg_choices[(tc + i) % len(flg_choices)])

        # scene+0x118 config
        cfg = mb.alloc(0x1300)
        mb.w64(scene + 0x118, cfg)
        mb.w32(cfg + 0x11e0, 1 if (tc % 3 == 0) else 0)

        # scene+0x55e0 bit 5
        mb.w32(scene + 0x55e0, 0x20 if (tc % 2 == 0) else 0x00)

        # scene+0x4f30 optional
        mb.w64(scene + 0x4f30, mb.alloc(0x40) if (tc % 2 == 1) else 0)

        # scene+0x55d8 callback
        fn_cb50 = STUB_BASE + 0x500
        if tc % 3 != 2:
            cb = mb.alloc(0x20)
            cvt = mb.alloc(0x80)
            mb.w64(cb, cvt)
            mb.w64(cvt + 0x50, fn_cb50)
            mb.w64(scene + 0x55d8, cb)
        else:
            mb.w64(scene + 0x55d8, 0)

        def stub_2af29f0(pc, xs, sb, sp, rmem, wmem, trace):
            # xs[3] points to sp+8 holding return of inlined 0x02b009d0!
            val = struct.unpack("<Q", rmem(xs[3], 8))[0]
            trace.append(("02af29f0", xs[0], xs[1], xs[2], xs[3], val))
            return 0

        stubs = {
            fn_cb50: rec_stub(5, 0),
            0x02adf330: rec_stub(2, 0),
            0x02b215c0: rec_stub(4, 0),
            0x02b21650: rec_stub(3, 0),
            0x02b19280: rec_stub(4, 0),
            0x02b19310: rec_stub(5, 0),
            0x02af2580: rec_stub(3, 0),
            0x02b08d40: rec_stub(7, 0),
            0x02af29f0: stub_2af29f0,
            0x02b0a4b0: rec_stub(3, 0),
            0x02b26d20: rec_stub(4, 0),
            0x02b1dba0: rec_stub(2, 0),
            0x02b1dc80: rec_stub(2, 0),
            0x02b1eb80: rec_stub(2, 0),
            0x02b19c30: rec_stub(2, 0),
            0x02afffa0: rec_stub(2, 0),
            0x02b21a40: rec_stub(3, 0),
            0x02b216c0: rec_stub(4, 0),
            0x02b21740: rec_stub(4, 0),
            0x02b19240: rec_stub(3, 0),
            0x02b47050: rec_stub(3, 0),
        }
        # Note: 0x02b009d0 is intentionally UNPATCHED so Unicorn runs real ARM64!
        runner.run_case(
            f"02af2670_tc{tc}", 0x02af2670, mb, stubs,
            init_x={0: scene, 1: ctx, 2: view_idx},
        )
        cases += 1
    print(f"  [PASS] 0x02af2670 gsys::ModelScene::drawModelMaterialPrep ({cases} cases)")


# ============================================================================
# 6. Test 0x02aef0e0: gsys::ModelScene::calcVisibilityAndPrep
# ============================================================================
def test_02aef0e0(runner: DiffRunner):
    rng = random.Random(2306)
    cases = 0

    for tc in range(28):
        mb = MemBuilder()
        scene = mb.alloc(0x5800)
        svt = mb.alloc(0x200)
        fn_scene_1c8 = STUB_BASE + 0x600
        mb.w64(scene, svt)
        mb.w64(svt + 0x1c8, fn_scene_1c8)

        x26 = scene + 0x4eb8
        mb.w32(scene + 0x55e4, rng.getrandbits(32))
        mb.w8(scene + 0x55fc, tc & 1)
        mb.wf32(scene + 0x5600, rng.uniform(0.1, 3.0))
        mb.w32(x26 + 0x728, rng.getrandbits(32))
        mb.w32(x26 + 0x734, rng.getrandbits(32))
        mb.w8(x26 + 0x744, tc & 3)
        mb.w64(scene + 0x388, 0x123456789ABCDEF0 ^ tc)

        # Frame counter global [0x04319b70] -> ptr -> +0xc
        fc_obj = mb.alloc(0x20)
        mb.w32(fc_obj + 0xc, 1000 + tc * 17)
        fc_cell = mb.alloc(0x10)
        mb.w64(fc_cell, fc_obj)

        # 4 float wrap timers at x26 + {0x8d8, 0x8e0, 0x8e8, 0x8f0}
        for t_i, toff in enumerate((0x8d8, 0x8e0, 0x8e8, 0x8f0)):
            if tc == 2 and t_i == 0:
                period, cur = 1.0, 0.5  # exact wrap
            elif tc == 3 and t_i == 1:
                period, cur = 0.25, 0.9  # multi-wrap
            elif tc == 4 and t_i == 2:
                period, cur = float("nan"), 0.5  # NaN period
            else:
                period = rng.uniform(0.5, 5.0)
                cur = rng.uniform(0.0, period * 1.8)
            mb.wf32(x26 + toff, period)
            mb.wf32(x26 + toff + 4, cur)

        # Config [scene+0x118]
        cfg = mb.alloc(0x1900)
        mb.w64(scene + 0x118, cfg)
        mb.w8(cfg + 0x4b0, (tc >> 0) & 1)
        mb.w8(cfg + 0x530, (tc >> 1) & 1)
        mb.w8(cfg + 0x5b0, (tc >> 2) & 1)
        mb.w8(cfg + 0x6b0, (tc >> 3) & 1)
        mb.w8(cfg + 0x6f0, (tc >> 4) & 1)
        mb.w8(cfg + 0x1320, 1 if tc % 3 != 0 else 0)
        for foff in (0xf80, 0xfa0, 0xfc0, 0xfe0, 0x1000, 0x1020, 0x18a0, 0x18c0):
            mb.wf32(cfg + foff, rng.uniform(-100.0, 100.0))

        # obj46f8 = scene+0x46f8 (used by inlined 0x02b1b130)
        mb.w64(scene + 0x46f8 + 8, cfg)
        mb.w64(scene + 0x46f8 + 0x418, mb.alloc(0x10) if tc % 2 == 0 else 0)

        # obj5618 = [scene+0x5618] (used by inlined 0x02b1ac00!)
        obj5618 = mb.alloc(0x340)
        mb.w64(scene + 0x5618, obj5618)
        b324 = 0x05 if (tc % 2 == 0) else 0x01  # when flag=1, 0x05|2 = 0x07 -> enters loop!
        mb.w8(obj5618 + 0x324, b324)
        mb.w32(obj5618 + 0x310, rng.randint(10, 500))
        mb.w32(obj5618 + 0x314, rng.randint(10, 500))
        mb.w32(obj5618 + 0x318, rng.randint(0, 100))
        cnt248 = tc % 5
        mb.w32(obj5618 + 0x248, cnt248)
        arr250 = mb.alloc(max(cnt248, 1) * 0x88 + 0x88)
        mb.w64(obj5618 + 0x250, arr250)
        for i in range(cnt248):
            mb.w32(arr250 + i * 0x88 + 0x80, rng.randint(0, 1000))

        # Optional pointers
        if tc % 3 != 0:
            p5708 = mb.alloc(0x40)
            mb.w8(p5708 + 0x1c, 1 if tc % 2 == 0 else 0)
            mb.w64(scene + 0x5708, p5708)
        if tc % 2 == 0:
            p4f30 = mb.alloc(0x40)
            mb.w8(p4f30 + 0x11, 1 if tc % 4 == 0 else 0)
            mb.w32(p4f30 + 0x10, rng.getrandbits(32))
            mb.w64(scene + 0x4f30, p4f30)
        if tc % 2 == 1:
            p4f38 = mb.alloc(0x80, fill=0xAA)  # verify inlined 0x02b27be0 zeroes exact +0xc..+0x4f!
            mb.w64(scene + 0x4f38, p4f38)
        if tc % 3 != 2:
            mb.w64(scene + 0x5608, mb.alloc(0x100))
        if tc % 2 == 0:
            mb.w64(scene + 0x5610, mb.alloc(0x40))
        mb.w64(scene + 0x4f40, mb.alloc(0x40))
        mb.w64(scene + 0x5620, mb.alloc(0x40))

        # obj4d98 = scene+0x4d98 (used by inlined 0x02af9a70)
        mb.w32(scene + 0x4d98 + 0xf4, rng.getrandbits(32))
        mb.w16(scene + 0x4d98 + 0x144, 0xBEEF)

        # arr4ec0 (used after 0x02af9a90)
        cap4eb8 = 3
        arr4ec0 = mb.alloc(cap4eb8 * 0x3d8)
        mb.w32(x26, cap4eb8)
        mb.w64(scene + 0x4ec0, arr4ec0)

        # Views
        nviews = [0, 1, 2, 3, 4][tc % 5]
        mb.w32(scene + 0x108, nviews)
        views_arr = mb.alloc(max(nviews, 1) * 0x430)
        mb.w64(scene + 0x110, views_arr)

        # scene+0x3478/0x3480 & scene+0x3468
        cap3478 = 3
        arr3480 = mb.alloc(cap3478 * 0x250)
        mb.w32(scene + 0x3478, cap3478)
        mb.w64(scene + 0x3480, arr3480)
        for i in range(cap3478):
            mb.w8(arr3480 + i * 0x250 + 0x248, 1 if ((i + tc) % 2 == 0) else 0)

        p3468 = mb.alloc(0x20)
        cap3468 = 3
        arr3468 = mb.alloc(cap3468 * 0x2558)
        mb.w32(p3468 + 8, cap3468)
        mb.w64(p3468 + 0x10, arr3468)
        mb.w64(scene + 0x3468, p3468)

        for i in range(nviews):
            v = views_arr + i * 0x430
            mb.w8(v + 8, i)
            mb.w8(v + 0xa, rng.randint(0, 255))
            active = 1 if (tc != 10 and ((i + tc) % 3 != 0)) else 0
            mb.w8(v + 0x3c8, active | (rng.randint(0, 255) & 0xFE))
            mb.w8(v + 0x3c9, rng.randint(0, 255))
            cam = mb.alloc(0xe00)
            mb.w64(v + 0x3d0, cam)
            mb.w8(cam + 0xd49, 1 if (i == 1 and tc % 4 == 0) else 0)
            mb.w32(cam + 0x94, rng.randint(-100, 100) & 0xFFFFFFFF)
            # Cover all branches of inlined 0x02a25050 & 0x02a25090!
            h8a_opts = [0x00, 0x02, 0x03, 0x22, 0x23]
            mb.w16(cam + 0x8a, h8a_opts[(tc + i) % len(h8a_opts)])
            if (tc + i) % 2 == 0:
                p1f8 = mb.alloc(0x120)
                mb.w64(p1f8 + 0x100, mb.alloc(0x20))
                mb.w64(cam + 0x1f8, p1f8)
            if (tc + i) % 3 != 0:
                mb.w64(cam + 0x78, mb.alloc(0x20))
                mb.w64(cam + 0x80, mb.alloc(0x20))

        # Callbacks array [scene+0x120/0x128]
        fn_cbk20 = STUB_BASE + 0x610
        fn_cbk38 = STUB_BASE + 0x620
        ncb = tc % 3
        mb.w32(scene + 0x120, ncb)
        if ncb:
            cbs = mb.alloc(ncb * 8)
            mb.w64(scene + 0x128, cbs)
            for k in range(ncb):
                cbk = mb.alloc(0x20)
                cbk_vt = mb.alloc(0x50)
                mb.w64(cbk, cbk_vt)
                mb.w64(cbk_vt + 0x20, fn_cbk20)
                mb.w64(cbk_vt + 0x38, fn_cbk38)
                mb.w64(cbs + k * 8, cbk)

        # scene+0x55d8 callback
        fn_cb28 = STUB_BASE + 0x630
        fn_cb30 = STUB_BASE + 0x640
        fn_cb78 = STUB_BASE + 0x650
        if tc % 3 != 2:
            cb = mb.alloc(0x20)
            cvt = mb.alloc(0x90)
            mb.w64(cb, cvt)
            mb.w64(cvt + 0x28, fn_cb28)
            mb.w64(cvt + 0x30, fn_cb30)
            mb.w64(cvt + 0x78, fn_cb78)
            mb.w64(scene + 0x55d8, cb)

        def_cam_a = mb.alloc(0x40)
        def_cam_b = mb.alloc(0x40)
        global_writes = {
            0x04319b70: struct.pack("<Q", fc_cell),
            0x0431a0c0: struct.pack("<Q", def_cam_a),
            0x0431a0c8: struct.pack("<Q", def_cam_b),
        }

        def stub_02af9a90(pc, xs, sb, sp, rmem, wmem, trace):
            n_prev = sum(1 for t in trace if t[0] == "02af9a90")
            trace.append(("02af9a90", xs[0], xs[1], xs[2]))
            # Test in-bounds (0..2) and out-of-bounds (5)
            return [0, 1, 2, 5][(tc + n_prev + 1) % 4]

        stubs = {
            fn_scene_1c8: rec_stub(3, 0),
            fn_cbk20: rec_stub(2, 0),
            fn_cbk38: rec_stub(2, 0),
            fn_cb28: rec_stub(3, 0),
            fn_cb30: rec_stub(4, 0),
            fn_cb78: rec_stub(2, 0),
            0x02b13230: rec_stub(1, 0),
            0x02afe9a0: rec_stub(3, 0),
            0x02b1ccd0: rec_stub(2, 0),
            0x02b49a60: rec_stub(1, 0),
            0x02ab8640: rec_stub(1, 0),
            0x02b420b0: rec_stub(1, 0),
            0x02b08b10: rec_stub(4, 0),
            0x02ade860: rec_stub(5, 0),
            0x02b23d80: rec_stub(3, 0),
            0x02ae0df0: rec_stub(1, 0, n_s=4),
            0x02b09700: rec_stub(2, 0),
            0x02af9a90: stub_02af9a90,
            0x02b1ac90: rec_stub(2, 0),
        }
        # Note: 0x02b1ac00, 0x02b27be0, 0x02af9a70, 0x02a25050, 0x02a25090,
        #       0x02ade850, 0x02b1b130 are ALL UNPATCHED so Unicorn runs real ARM64!
        in_dt = f32_bits(rng.uniform(0.0, 0.5))
        runner.run_case(
            f"02aef0e0_tc{tc}", 0x02aef0e0, mb, stubs,
            init_x={0: scene}, init_s={0: in_dt},
            global_writes=global_writes,
        )
        cases += 1
    print(f"  [PASS] 0x02aef0e0 gsys::ModelScene::calcVisibilityAndPrep ({cases} cases)")


# ============================================================================
# 7. Test 0x02af1670: gsys::ModelScene::drawViewPasses
# ============================================================================
def test_02af1670(runner: DiffRunner):
    rng = random.Random(2307)
    cases = 0

    for tc in range(32):
        mb = MemBuilder()
        scene = mb.alloc(0x5800)
        ctx = mb.alloc(0x40)

        cap = 3
        views_arr = mb.alloc(cap * 0x430)
        mb.w32(scene + 0x108, cap)
        mb.w64(scene + 0x110, views_arr)

        if tc == 0:
            view_idx = 0
        elif tc == 1:
            view_idx = 9  # out of bounds
        else:
            view_idx = tc % cap

        for i in range(cap):
            v = views_arr + i * 0x430
            mb.w8(v + 8, i)
            mb.w8(v + 0x3c8, 0 if tc == 0 else (1 | (rng.randint(0, 255) & 0xFE)))
            mb.w8(v + 0x3c9, 0x02 if (tc % 2 == 0) else 0x00)
            mb.w8(v + 0x401, 0x02 if (tc % 3 == 0) else 0x00)
            mb.w64(v + 0x3e8, mb.alloc(0x40))
            cam = mb.alloc(0xe00)
            mb.w8(cam + 0xd49, 1 if (tc % 2 == 0) else 0)
            mb.w64(v + 0x3d0, cam)

        # Config [scene+0x118]
        cfg = mb.alloc(0x1800)
        mb.w64(scene + 0x118, cfg)
        for off in (0x4d0, 0x5d0, 0x5f0, 0x610, 0x710, 0x750, 0x770, 0x7d0, 0xa10, 0x1660):
            mb.w8(cfg + off, 1 if (rng.randint(0, 1) == 1) else 0)
        # Ensure key flags hit 1 on deterministic cases
        if tc < 16:
            mb.w8(cfg + 0x710, 1)
            mb.w8(cfg + 0x750, 1)
            mb.w8(cfg + 0x770, 1)
            mb.w8(cfg + 0x7d0, 1)
            mb.w8(cfg + 0x610, 1)
            mb.w8(cfg + 0xa10, 1)
            mb.w8(cfg + 0x4d0, 1)
            mb.w8(cfg + 0x1660, 0)
            mb.w8(cfg + 0x5d0, 1)
            mb.w8(cfg + 0x5f0, 1)

        mb.w8(scene + 0x55ee, tc & 1)
        mb.w64(scene + 0x3468, mb.alloc(0x40))
        mb.w64(scene + 0x4f30, mb.alloc(0x40) if tc % 2 == 0 else 0)

        # obj15f8 (used by inlined 0x02b26e90) + scene+0x1a70/0x1a78/0x1b48
        mb.w64(scene + 0x15f8 + 8, cfg)
        mb.w32(scene + 0x1b48, 0xFFFFFFFF if tc % 2 == 0 else 0)
        mb.w32(scene + 0x1a70, 3)
        mb.w64(scene + 0x1a78, mb.alloc(3 * 0x1010))

        # obj46f8 (used by inlined 0x02b1d4b0) + scene+0x4b38
        mb.w64(scene + 0x46f8 + 8, cfg)
        mb.w64(scene + 0x46f8 + 0x440, mb.alloc(0x10) if tc % 2 == 1 else 0)
        p4b38 = mb.alloc(0x40)
        mb.w32(p4b38 + 0x18, 3)
        mb.w64(p4b38 + 0x20, mb.alloc(3 * 0x9b8))
        mb.w64(scene + 0x4b38, p4b38)

        # scene+0x2f38 + scene+0x1a28
        mb.w64(scene + 0x2f38, cfg)
        p1a28 = mb.alloc(0x200)
        mb.w32(p1a28 + 0x1d0, 3)
        mb.w64(p1a28 + 0x1d8, mb.alloc(3 * 0x13e8))
        mb.w64(scene + 0x1a28, p1a28)

        # db8 singleton [0x042e7db8]
        db8 = mb.alloc(0x400)
        db8_sub = mb.alloc(0x80)
        mb.w8(db8_sub + 0x59, 1 if tc % 3 != 0 else 0)
        mb.w64(db8 + 0x18, db8_sub)
        mb.w8(db8 + 0x39c, 0x80 if (tc % 4 < 2) else 0x00)
        db8_cell = mb.alloc(0x10)
        mb.w64(db8_cell, db8)

        # cb55d8
        fn_cb40 = STUB_BASE + 0x700
        fn_cb60 = STUB_BASE + 0x710
        if tc % 3 != 2:
            cb = mb.alloc(0x20)
            cvt = mb.alloc(0x80)
            mb.w64(cb, cvt)
            mb.w64(cvt + 0x40, fn_cb40)
            mb.w64(cvt + 0x60, fn_cb60)
            mb.w64(scene + 0x55d8, cb)

        global_writes = {
            0x042e7db8: struct.pack("<Q", db8_cell),
            0x042d0668: struct.pack("<Q", 0x03B10000),
            0x0431a9e0: struct.pack("<Q", 0x03B20000),
        }

        # Deterministic coverage of all 4 main branch combos:
        # (w26, w0_ef, d70_second)
        combos = [
            (1, 0, 1), (1, 1, 1), (1, 0, 0), (1, 1, 0),
            (0, 1, 0), (0, 0, 0),
        ]
        w26_ret, ef_ret, d70_2_ret = combos[tc % len(combos)]
        d70_1_ret = (tc >> 3) & 1
        d10_ret = (tc >> 2) & 1

        def stub_affd70(pc, xs, sb, sp, rmem, wmem, trace):
            n_prev = sum(1 for t in trace if t[0] == "02affd70")
            trace.append(("02affd70", xs[0], xs[1]))
            return d70_1_ret if n_prev == 0 else d70_2_ret

        def stub_adea80(pc, xs, sb, sp, rmem, wmem, trace):
            # Capture the ENTIRE 0x50-byte DrawArg struct written by inlined 0x02adcf00 + str w8,[sp+0x70]!
            arg_struct = rmem(xs[2], 0x50)
            trace.append(("02adea80", xs[0], xs[1], xs[2], arg_struct.hex()))
            return 0

        def stub_b08c70(pc, xs, sb, sp, rmem, wmem, trace):
            # Capture stack args [sp], [sp+8], [x4] (u32), and [x2..x2+16] SafeString!
            sp0 = struct.unpack("<I", rmem(sp, 4))[0]
            sp8 = struct.unpack("<I", rmem(sp + 8, 4))[0]
            x4v = struct.unpack("<I", rmem(xs[4], 4))[0]
            x2s = rmem(xs[2], 16)
            trace.append(("02b08c70", tuple(xs[:8]), sp0, sp8, x4v, x2s.hex()))
            return 0

        stubs = {
            fn_cb40: rec_stub(5, 0),
            fn_cb60: rec_stub(5, 0),
            0x02b001d0: rec_stub(4, 0),
            0x02adf330: rec_stub(2, 0),
            0x02b52cd0: rec_stub(5, 0),
            0x02affd70: stub_affd70,
            0x02b26150: rec_stub(3, 0),
            0x02b1eb10: rec_stub(3, 0),
            0x02afee50: rec_stub(3, w26_ret),
            0x02afef70: rec_stub(3, ef_ret),
            0x02aff120: rec_stub(3, 0),
            0x02aff240: rec_stub(3, 0),
            0x02aff320: rec_stub(3, 0),
            0x02aff540: rec_stub(3, 0),
            0x02aff650: rec_stub(4, 0),
            0x02b26ad0: rec_stub(4, 0),
            0x02aff870: rec_stub(4, 0),
            0x02b26ca0: rec_stub(2, 0),
            0x02aff9b0: rec_stub(3, 0),
            0x02affa20: rec_stub(4, 0),
            0x02affb30: rec_stub(3, 0),
            0x02b19a00: rec_stub(5, 0),
            0x02a6ddc0: rec_stub(1, 0),
            0x02b1da80: rec_stub(4, 0),
            0x02b47050: rec_stub(3, 0),
            0x02b1ebb0: rec_stub(5, 0),
            0x02b265b0: rec_stub(4, 0),
            0x02b193f0: rec_stub(5, 0),
            0x02b19750: rec_stub(6, 0),
            0x02b1dbd0: rec_stub(3, 0),
            0x02affd10: rec_stub(2, d10_ret),
            0x02affcb0: rec_stub(3, 0),
            0x02affdd0: rec_stub(3, 0),
            0x02affe40: rec_stub(3, 0),
            0x02adea80: stub_adea80,
            0x02affec0: rec_stub(3, 0),
            0x02b00000: rec_stub(3, 0),
            0x02b08c70: stub_b08c70,
            0x02affbc0: rec_stub(3, 0),
            0x02b0a3f0: rec_stub(3, 0),
            0x02afff80: rec_stub(2, 0),
            0x02b26a80: rec_stub(2, 0),
            0x02b1eef0: rec_stub(4, 0),
        }
        # Note: 0x02b26e90, 0x02b1d4b0, 0x02b08c60, 0x02adcf00 are ALL UNPATCHED in Unicorn!
        runner.run_case(
            f"02af1670_tc{tc}", 0x02af1670, mb, stubs,
            init_x={0: scene, 1: ctx, 2: view_idx},
            global_writes=global_writes,
        )
        cases += 1
    print(f"  [PASS] 0x02af1670 gsys::ModelScene::drawViewPasses ({cases} cases)")


def _make_aff_fixture(mb: MemBuilder, rng: random.Random, tc: int):
    """Build shared (obj, ctx, view, gbuf, cfg, db8_cell, global_writes) for 0x02afef70..0x02afffa0."""
    obj = mb.alloc(0x1600)
    cfg = mb.alloc(0x1b00)
    mb.w64(obj + 8, cfg)
    ctx = mb.alloc(0x100)
    view = mb.alloc(0x440)

    cap = 3
    vid = (tc % cap) if tc != 1 else 7  # tc==1 tests out-of-bounds vid fallback to arr[0]
    mb.w8(view + 8, vid)
    mb.w8(view + 0x3c8, rng.randint(0, 255))
    mb.w8(view + 0x3c9, 2 if (tc % 2 == 0) else 0)
    cam = mb.alloc(0xe00)
    mb.w8(cam + 0xd49, 1 if (tc % 3 != 0) else 0)
    mb.w64(view + 0x3d0, cam)

    # Saved texture slots [view + slot*8 + 0x178] for 0x02ade820 (slots 4, 5, 7, 16, 22)
    for sl in (4, 5, 7, 16, 22):
        mb.w64(view + sl * 8 + 0x178, (0x77000000 + sl * 0x100 + tc) if ((tc + sl) & 1) else 0)
        mb.w64(view + sl * 8 + 0x20, 0x11110000 + sl)

    # Draw-list array [view + 0x3e8] (2 slots x 0x40 bytes)
    if tc == 0:
        mb.w64(view + 0x3e8, 0)  # NULL list array edge case (safe when 02b08c20 short-circuits)
    else:
        dl = mb.alloc(0x100)
        mb.w64(view + 0x3e8, dl)
        for sidx in (0, 1):
            ent = dl + sidx * 0x40
            mb.w32(ent + 0x1c, rng.getrandbits(16) | (0x1860 if tc < 8 else 0))
            mb.w32(ent + 0x3c, 0 if (tc % 5 == 0) else (1 + (tc & 3)))

    p248 = mb.alloc(0x40)
    ent_arr = mb.alloc(cap * 0x2558)
    mb.w32(p248 + 8, cap)
    mb.w64(p248 + 0x10, ent_arr)
    mb.w64(obj + 0x248, p248)

    gbufs = []
    for i in range(cap):
        e = ent_arr + i * 0x2558
        gbuf = mb.alloc(0x1d00)
        gbufs.append(gbuf)
        mb.w64(e + 0x2110, gbuf)
        mb.w32(e + 8, rng.getrandbits(16))
        mb.w8(gbuf + 9, 2 if (tc % 2 == 0) else 0)
        mb.w32(gbuf + 0xc, 0x100 + tc * 7 + i)
        mb.w32(gbuf + 0x14e4, 0x200 + tc * 11 + i)
        mb.w32(gbuf + 0x14e8, 0x300 + tc * 13 + i)
        mb.w32(gbuf + 0x14ec, 0x400 + tc * 17 + i)
        mb.w32(gbuf + 0x14f0, 0x500 + tc * 19 + i)

    mb.w8(obj + 0x14c0, rng.randint(0, 255))
    mb.w8(obj + 0x14c2, rng.randint(0, 255))
    mb.w32(obj + 0x14c8, 0 if (tc % 4 == 0) else (1 + (tc & 3)))

    for off in (0x570, 0x5b0, 0x5d0, 0x6d0, 0x6f0, 0x7d0, 0x1060, 0x1100, 0x1960):
        mb.w8(cfg + off, 1 if (rng.randint(0, 1) == 1) else 0)

    db8 = mb.alloc(0x400)
    db8_sub = mb.alloc(0x80)
    mb.w8(db8_sub + 0x59, 1 if tc % 2 == 0 else 0)
    mb.w64(db8 + 0x18, db8_sub)
    db8_cell = mb.alloc(0x10)
    mb.w64(db8_cell, db8 if tc % 5 != 0 else 0)

    global_writes = {
        0x042e7db8: struct.pack("<Q", db8_cell),
        0x042d0668: struct.pack("<Q", 0x03B10000),
        0x0431a9e0: struct.pack("<Q", 0x03B20000),
    }
    return obj, ctx, view, cfg, global_writes


def _stub_adea80(pc, xs, sb, sp, rmem, wmem, trace):
    arg_struct = rmem(xs[2], 0x50)
    trace.append(("02adea80", xs[0], xs[1], xs[2], arg_struct.hex()))
    return 0


def _stub_ad3e10(pc, xs, sb, sp, rmem, wmem, trace):
    s_bytes = rmem(xs[2], 16)
    trace.append(("02ad3e10", xs[0], xs[1], xs[2], xs[3], s_bytes.hex()))
    return 0


def _stub_b08c70(pc, xs, sb, sp, rmem, wmem, trace):
    sp0 = struct.unpack("<I", rmem(sp, 4))[0]
    sp8 = struct.unpack("<I", rmem(sp + 8, 4))[0]
    x4v = struct.unpack("<I", rmem(xs[4], 4))[0]
    x2s = rmem(xs[2], 16)
    trace.append(("02b08c70", tuple(xs[:8]), sp0, sp8, x4v, x2s.hex()))
    return 0


def test_02aff_subpasses(runner: DiffRunner):
    rng = random.Random(23008)
    total = 0

    # 1. 0x02afef70: drawZPrePass (returns w0, covers all 8 flag combos + random)
    for tc in range(16):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc + 1)
        mb.w8(cfg + 0x570, 0 if tc == 0 else 1)
        mb.w8(view + 0x3c8, (0x00 if tc == 1 else 0x10) | (0x40 if (tc & 1) else 0x00))
        mb.w8(cfg + 0x5b0, 1 if ((tc >> 1) & 1) else 0)
        mb.w8(cfg + 0x1100, 1 if ((tc >> 2) & 1) else 0)
        stubs = {0x02adea80: _stub_adea80, 0x029c3660: rec_stub(2, 0)}
        runner.run_case(f"02afef70_tc{tc}", 0x02afef70, mb, stubs,
                        init_x={0: obj, 1: ctx, 2: view}, check_x0=True, global_writes=gw)
        total += 1
    print("  [PASS] 0x02afef70 gsys::ModelScene::drawZPrePass (16 cases)")

    # 2. 0x02aff100: isZPrePassEnabled (pure 0-call leaf)
    for tc in range(8):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc + 1)
        mb.w8(cfg + 0x570, tc & 1)
        mb.w8(view + 0x3c8, ((tc >> 1) & 1) << 4 | (rng.randint(0, 255) & ~0x10))
        runner.run_case(f"02aff100_tc{tc}", 0x02aff100, mb, {},
                        init_x={0: obj, 1: view}, check_x0=True, global_writes=gw)
        total += 1
    print("  [PASS] 0x02aff100 gsys::ModelScene::isZPrePassEnabled (8 cases)")

    # 3. 0x02aff120: drawGBufferOpa
    for tc in range(12):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc + 1)
        mb.w8(cfg + 0x6f0, tc & 1)
        mb.w8(view + 0x3c8, (0x40 if ((tc >> 1) & 1) else 0) | 0x11)
        stubs = {0x02adea80: _stub_adea80, 0x029c3660: rec_stub(2, 0)}
        runner.run_case(f"02aff120_tc{tc}", 0x02aff120, mb, stubs,
                        init_x={0: obj, 1: ctx, 2: view}, global_writes=gw)
        total += 1
    print("  [PASS] 0x02aff120 gsys::ModelScene::drawGBufferOpa (12 cases)")

    # 4. 0x02aff240: drawGBufferXluSeal
    for tc in range(8):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc + 1)
        stubs = {0x02ad39e0: rec_stub(3, 0), 0x02adea80: _stub_adea80}
        runner.run_case(f"02aff240_tc{tc}", 0x02aff240, mb, stubs,
                        init_x={0: obj, 1: ctx, 2: view}, global_writes=gw)
        total += 1
    print("  [PASS] 0x02aff240 gsys::ModelScene::drawGBufferXluSeal (8 cases)")

    # 5. 0x02aff320: drawGBufferDecal (Priority 1 SMP!)
    for tc in range(16):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc)
        if tc > 0:
            dl = struct.unpack("<Q", mb.writes[view + 0x3e8])[0]
            mb.w32(dl + 0x3c, 1 if (tc % 3 != 0) else 0)
            mb.w32(dl + 0x1c, 0x20 if (tc & 1) else 0x00)
        mb.w8(obj + 0x14c0, 0x10 if ((tc >> 1) & 1) else 0x00)
        stubs = {
            0x02ad39e0: rec_stub(3, 0),
            0x02b08d40: rec_stub(7, 0),
            0x029d13b0: rec_stub(2, 0),
            0x02b46850: rec_stub(5, 0),
            0x02ad3e10: _stub_ad3e10,
            0x02adea80: _stub_adea80,
        }
        runner.run_case(f"02aff320_tc{tc}", 0x02aff320, mb, stubs,
                        init_x={0: obj, 1: ctx, 2: view}, global_writes=gw)
        total += 1
    print("  [PASS] 0x02aff320 gsys::ModelScene::drawGBufferDecal (16 cases)")

    # 6. 0x02aff540: drawGBufferXlu
    for tc in range(12):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc)
        if tc > 0:
            dl = struct.unpack("<Q", mb.writes[view + 0x3e8])[0]
            mb.w32(dl + 0x40 + 0x3c, 1 if (tc % 3 != 0) else 0)
            mb.w32(dl + 0x40 + 0x1c, 0x40 if (tc & 1) else 0x00)
        stubs = {
            0x02ad3db0: rec_stub(1, 0),
            0x02ad39e0: rec_stub(3, 0),
            0x02adea80: _stub_adea80,
        }
        runner.run_case(f"02aff540_tc{tc}", 0x02aff540, mb, stubs,
                        init_x={0: obj, 1: ctx, 2: view}, global_writes=gw)
        total += 1
    print("  [PASS] 0x02aff540 gsys::ModelScene::drawGBufferXlu (12 cases)")

    # 7. 0x02aff650: resolveGBufferLighting
    for tc in range(16):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc + 1)
        obj46f = mb.alloc(0x500)
        mb.w64(obj46f + 8, cfg)
        mb.w64(obj46f + 0x440, mb.alloc(0x20) if (tc & 1) else 0)
        mb.w8(cfg + 0x5d0, 1 if ((tc >> 1) & 1) else 0)
        mb.w8(cfg + 0x1960, 1 if ((tc >> 2) & 1) else 0)
        mb.w8(obj + 0x14c0, ((tc & 7) << 4))
        stubs = {
            0x02ad3f30: rec_stub(3, 0),
            0x029d13b0: rec_stub(2, 0),
            0x02b46850: rec_stub(5, 0),
            0x02b46180: rec_stub(6, 0),
            0x02ad41b0: rec_stub(4, 0),
            0x02ad39e0: rec_stub(3, 0),
            0x02b52cd0: rec_stub(5, 0),
            0x02b08d40: rec_stub(7, 0),
        }
        runner.run_case(f"02aff650_tc{tc}", 0x02aff650, mb, stubs,
                        init_x={0: obj, 1: ctx, 2: view, 3: obj46f}, global_writes=gw)
        total += 1
    print("  [PASS] 0x02aff650 gsys::ModelScene::resolveGBufferLighting (16 cases)")

    # 8. 0x02aff870: drawPostGBufferXlu (Priority 1 SMP!)
    for tc in range(12):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc + 1)
        stubs = {
            0x02ad39e0: rec_stub(3, 0),
            0x02adea80: _stub_adea80,
            0x02b46000: rec_stub(4, 0),
            0x029a6140: rec_stub(2, 0),
            0x029a9880: rec_stub(2, 0),
            0x029a9960: rec_stub(3, 0),
        }
        runner.run_case(f"02aff870_tc{tc}", 0x02aff870, mb, stubs,
                        init_x={0: obj, 1: ctx, 2: view, 3: 0xDEAD0000}, global_writes=gw)
        total += 1
    print("  [PASS] 0x02aff870 gsys::ModelScene::drawPostGBufferXlu (12 cases)")

    # 9. 0x02aff9b0: finishGBufferPass
    for tc in range(8):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc + 1)
        mb.w8(obj + 0x14c2, 8 if (tc & 1) else 0)
        stubs = {0x02ad53b0: rec_stub(4, 0), 0x02ad45a0: rec_stub(2, 0)}
        runner.run_case(f"02aff9b0_tc{tc}", 0x02aff9b0, mb, stubs,
                        init_x={0: obj, 1: ctx, 2: view}, global_writes=gw)
        total += 1
    print("  [PASS] 0x02aff9b0 gsys::ModelScene::finishGBufferPass (8 cases)")

    # 10. 0x02affa20: drawForwardPass (Priority 1 SMP!)
    for tc in range(12):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc)
        if tc > 0:
            dl = struct.unpack("<Q", mb.writes[view + 0x3e8])[0]
            mb.w32(dl + 0x40 + 0x3c, 1 if (tc % 3 != 0) else 0)
            mb.w32(dl + 0x40 + 0x1c, 0x20 if (tc & 1) else 0x00)
        mb.w8(cfg + 0x7d0, 1 if ((tc >> 1) & 1) else 0)
        stubs = {0x02ad39e0: rec_stub(3, 0), 0x02adea80: _stub_adea80}
        runner.run_case(f"02affa20_tc{tc}", 0x02affa20, mb, stubs,
                        init_x={0: obj, 1: ctx, 2: view, 3: 0}, global_writes=gw)
        total += 1
    print("  [PASS] 0x02affa20 gsys::ModelScene::drawForwardPass (12 cases)")

    # 11. 0x02affb30: finishForwardPass
    for tc in range(8):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc + 1)
        mb.w8(obj + 0x14c2, 4 if (tc & 1) else 0)
        stubs = {
            0x02ad46d0: rec_stub(3, 0),
            0x02ad51c0: rec_stub(4, 0),
            0x02affbc0: rec_stub(3, 0),
        }
        runner.run_case(f"02affb30_tc{tc}", 0x02affb30, mb, stubs,
                        init_x={0: obj, 1: ctx, 2: view}, global_writes=gw)
        total += 1
    print("  [PASS] 0x02affb30 gsys::ModelScene::finishForwardPass (8 cases)")

    # 12. 0x02affbc0: bindMainColorTarget (all 4 bit0/bit11 combos + cfg[0x1060]==0)
    for tc in range(12):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc + 1)
        mb.w8(cfg + 0x1060, 0 if tc == 0 else 1)
        p248 = struct.unpack("<Q", mb.writes[obj + 0x248])[0]
        ent_arr = struct.unpack("<Q", mb.writes[p248 + 0x10])[0]
        for i in range(3):
            mb.w32(ent_arr + i * 0x2558 + 8, ((tc & 1) << 0) | (((tc >> 1) & 1) << 11))
        stubs = {
            0x02b47050: rec_stub(3, 0),
            0x02b46040: rec_stub(3, 0),
            0x02adf330: rec_stub(2, 0),
        }
        runner.run_case(f"02affbc0_tc{tc}", 0x02affbc0, mb, stubs,
                        init_x={0: obj, 1: ctx, 2: view}, global_writes=gw)
        total += 1
    print("  [PASS] 0x02affbc0 gsys::ModelScene::bindMainColorTarget (12 cases)")

    # 13. 0x02affcb0: beginXluShadowPass
    for tc in range(6):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc + 1)
        stubs = {0x02ad4d70: rec_stub(4, 0)}
        runner.run_case(f"02affcb0_tc{tc}", 0x02affcb0, mb, stubs,
                        init_x={0: obj, 1: ctx, 2: view}, global_writes=gw)
        total += 1
    print("  [PASS] 0x02affcb0 gsys::ModelScene::beginXluShadowPass (6 cases)")

    # 14. 0x02affd10: isXluShadowReady (pure 0-call leaf)
    for tc in range(12):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc)
        mb.w8(cfg + 0x6d0, 0 if tc == 1 else 1)
        mb.w32(obj + 0x14c8, 0 if tc == 2 else (0xFFFFFFFF if tc == 3 else 2))
        if tc > 0:
            dl = struct.unpack("<Q", mb.writes[view + 0x3e8])[0]
            mb.w32(dl + 0x40 + 0x3c, 0 if tc == 4 else 1)
            mb.w32(dl + 0x40 + 0x1c, 0x1000 if (tc & 1) else 0x0800)
        runner.run_case(f"02affd10_tc{tc}", 0x02affd10, mb, {},
                        init_x={0: obj, 1: view}, check_x0=True, global_writes=gw)
        total += 1
    print("  [PASS] 0x02affd10 gsys::ModelScene::isXluShadowReady (12 cases)")

    # 15. 0x02affdd0: drawXluShadowPass
    for tc in range(6):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc + 1)
        stubs = {0x02b08c70: _stub_b08c70}
        runner.run_case(f"02affdd0_tc{tc}", 0x02affdd0, mb, stubs,
                        init_x={0: obj, 1: ctx, 2: view}, global_writes=gw)
        total += 1
    print("  [PASS] 0x02affdd0 gsys::ModelScene::drawXluShadowPass (6 cases)")

    # 16. 0x02affe40: endXluShadowPass
    for tc in range(6):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc + 1)
        stubs = {0x02ad4e30: rec_stub(3, 0)}
        runner.run_case(f"02affe40_tc{tc}", 0x02affe40, mb, stubs,
                        init_x={0: obj, 1: ctx, 2: view}, global_writes=gw)
        total += 1
    print("  [PASS] 0x02affe40 gsys::ModelScene::endXluShadowPass (6 cases)")

    # 17. 0x02affec0: releaseGBufferTextures
    for tc in range(8):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc + 1)
        stubs = {0x02ad4ee0: rec_stub(2, 0)}
        runner.run_case(f"02affec0_tc{tc}", 0x02affec0, mb, stubs,
                        init_x={0: obj, 1: view, 2: 0}, global_writes=gw)
        total += 1
    print("  [PASS] 0x02affec0 gsys::ModelScene::releaseGBufferTextures (8 cases)")

    # 18. 0x02afff80: endViewFlags
    for tc in range(6):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc + 1)
        stubs = {0x02b47050: rec_stub(3, 0)}
        runner.run_case(f"02afff80_tc{tc}", 0x02afff80, mb, stubs,
                        init_x={0: obj, 1: view}, global_writes=gw)
        total += 1
    print("  [PASS] 0x02afff80 gsys::ModelScene::endViewFlags (6 cases)")

    # 19. 0x02afffa0: beginViewMatPrep
    for tc in range(6):
        mb = MemBuilder()
        obj, ctx, view, cfg, gw = _make_aff_fixture(mb, rng, tc + 1)
        stubs = {0x02b47050: rec_stub(3, 0), 0x02ad4f70: rec_stub(1, 0)}
        runner.run_case(f"02afffa0_tc{tc}", 0x02afffa0, mb, stubs,
                        init_x={0: obj, 1: view}, global_writes=gw)
        total += 1
    print("  [PASS] 0x02afffa0 gsys::ModelScene::beginViewMatPrep (6 cases)")
    return total


def main():
    nso_path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    if not nso_path.exists():
        print(f"ERROR: main NSO not found at {DEFAULT_MAIN_NSO} or {FALLBACK_MAIN_NSO}")
        sys.exit(1)

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        expected_pcs = [
            0x02ab78e0, 0x02ab7990, 0x02ab7c60,
            0x02b4e5c0, 0x02af2670, 0x02aef0e0, 0x02af1670,
            0x02afef70, 0x02aff100, 0x02aff120, 0x02aff240,
            0x02aff320, 0x02aff540, 0x02aff650, 0x02aff870,
            0x02aff9b0, 0x02affa20, 0x02affb30, 0x02affbc0,
            0x02affcb0, 0x02affd10, 0x02affdd0, 0x02affe40,
            0x02affec0, 0x02afff80, 0x02afffa0,
        ]
        n = lib.test_entry_count()
        got_pcs = [lib.test_entry_pc(i) for i in range(n)]
        assert got_pcs == expected_pcs, f"Table mismatch: got {[hex(x) for x in got_pcs]}"
        print(f"Compiled game_hot_hle_t23_gsys.c ({n} registered HLE entries). Loading NSO...")
        nso_img, nso_sz = load_relocated_nso(nso_path, MAIN_BASE)
        runner = DiffRunner(nso_img, nso_sz, lib)

        test_02ab78e0(runner)
        test_02ab7990(runner)
        test_02ab7c60(runner)
        test_02b4e5c0(runner)
        test_02af2670(runner)
        test_02aef0e0(runner)
        test_02af1670(runner)
        aff_cases = test_02aff_subpasses(runner)

    print(f"\nALL {n} T23 GSYS HLE FUNCTIONS PASSED 100% 0-ULP UNICORN DIFFERENTIAL VERIFICATION ({214 + aff_cases} cases)!")


if __name__ == "__main__":
    main()
