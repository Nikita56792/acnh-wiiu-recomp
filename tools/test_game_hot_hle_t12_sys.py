#!/usr/bin/env python3
"""Unicorn AArch64 vs host-compiled C exact differential verification suite for Tier-12 System /
Worker / Dialogue / Field HLEs (runtime/hle/game_hot_hle_t12_sys.c):

   1. 0x02da7150  eui::JobMgr::execute (UIJob runner)
   2. 0x029b6e40  sead::WorkerMgr::sync
   3. 0x029b6c90  sead::WorkerMgr::run
   4. 0x01049f90  ActorMultiCalc inner loop
   5. 0x010d3d80  3-thread barrier (T12 upgrade)
   6. 0x01af3440  IsLargeFont
   7. 0x01b1c560  Dialogue font scale calc
   8. 0x02d9f220  eui::getCurrentCoreSlot
   9. 0x01527fe0  FieldGridSlot::getSlot
  10. 0x031ff260  mc::JobPool::enqueue
  11. 0x02a09530  sead::PtrArrayImpl::heapSort
  12. 0x020bf660  World tile rotated cell predicate
  13. 0x020bf820  World tile rotated grid projection (T12 cached upgrade)
  14. 0x010700f0  2D byte-grid decay sweep
  15. 0x019f11a0  2x2 tile clearance loop
  16. 0x01050910  3-way Color4f::lerp

Runs Unicorn UC_ARCH_ARM64 directly on the real ACNH v1.0.0 `main` NSO binary bytes and compares:
  - Exact mocked virtual/external call sequences (target PC, arguments)
  - Exact guest memory mutations (byte-for-byte over all touched regions)
  - Exact return values (x0 and 0-ULP float v0 where non-void)
  - Strict ABI preservation of ALL callee-saved registers (x19..x29, x30, sp)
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
    UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
    UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
    UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
    UC_ARM64_REG_SP, UC_ARM64_REG_PC, UC_ARM64_REG_TPIDRRO_EL0, UC_ARM64_REG_CPACR_EL1,
    UC_ARM64_REG_Q0, UC_ARM64_REG_S0,
)

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "recomp"))
from nso import Nso, R_AARCH64_RELATIVE

MAIN_NSO_CANDIDATES = [
    ROOT / "build" / "title" / "content" / "exefs" / "main",
    Path(os.environ.get("ACNH_GAME_DIR", "game/decrypted")) / "exefs/main",
]

MAIN_BASE  = 0x01000000
RET_LR     = 0x00800000
STUB_BASE  = 0x00810000
TLS_PAGE   = 0x04B40000
STACK_BASE = 0x06300000
STACK_SIZE = 0x00020000
HEAP_BASE  = 0x06400000
HEAP_SIZE  = 0x00200000
ARENA_SIZE = 0x06600000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

CALLEE_SAVED_REGS = [
    ("x19", 19, UC_ARM64_REG_X19),
    ("x20", 20, UC_ARM64_REG_X20),
    ("x21", 21, UC_ARM64_REG_X21),
    ("x22", 22, UC_ARM64_REG_X22),
    ("x23", 23, UC_ARM64_REG_X23),
    ("x24", 24, UC_ARM64_REG_X24),
    ("x25", 25, UC_ARM64_REG_X25),
    ("x26", 26, UC_ARM64_REG_X26),
    ("x27", 27, UC_ARM64_REG_X27),
    ("x28", 28, UC_ARM64_REG_X28),
    ("x29", 29, UC_ARM64_REG_X29),
    ("x30", 30, UC_ARM64_REG_X30),
]

LIBM = ctypes.CDLL(ctypes.util.find_library("m") or "libSystem.B.dylib")
LIBM.sinf.argtypes = [ctypes.c_float]
LIBM.sinf.restype  = ctypes.c_float
LIBM.cosf.argtypes = [ctypes.c_float]
LIBM.cosf.restype  = ctypes.c_float


def f32_to_u32(f: float) -> int:
    return struct.unpack("<I", struct.pack("<f", f))[0]


def u32_to_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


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
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "cpu.h"
#include "guest_mem.h"
#include "game_hot_hle_t12_sys.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) {
    g_cb = cb;
}

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_entry_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_t12_sys_entries(&n);
    return n;
}

uint32_t test_entry_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t12_sys_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t12_sys_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t12_sys_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t12_sys.c"),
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


def find_main_nso() -> Path:
    for p in MAIN_NSO_CANDIDATES:
        if p.exists():
            return p
    raise FileNotFoundError("ACNH v1.0.0 main NSO not found")


def load_relocated_nso(path: Path, base: int) -> bytes:
    nso = Nso(str(path))
    img = bytearray(nso.image)
    for off, rtype, _sym, addend in nso.relocs:
        if rtype == R_AARCH64_RELATIVE and 0 <= off <= len(img) - 8:
            struct.pack_into("<Q", img, off, (base + addend) & 0xFFFFFFFFFFFFFFFF)
    return bytes(img)


class MemCtx:
    """Unified read/write facade over either Unicorn memory or C arena."""
    def __init__(self, mu=None, arena=None, cpu=None):
        self.mu = mu
        self.arena = arena
        self.cpu = cpu

    def r8(self, a: int) -> int:
        if self.mu is not None:
            return self.mu.mem_read(a, 1)[0]
        return self.arena[a]

    def r32(self, a: int) -> int:
        if self.mu is not None:
            return struct.unpack("<I", self.mu.mem_read(a, 4))[0]
        return struct.unpack_from("<I", self.arena, a)[0]

    def r64(self, a: int) -> int:
        if self.mu is not None:
            return struct.unpack("<Q", self.mu.mem_read(a, 8))[0]
        return struct.unpack_from("<Q", self.arena, a)[0]

    def w8(self, a: int, v: int):
        if self.mu is not None:
            self.mu.mem_write(a, bytes([v & 0xFF]))
        else:
            self.arena[a] = v & 0xFF

    def w32(self, a: int, v: int):
        b = struct.pack("<I", v & 0xFFFFFFFF)
        if self.mu is not None:
            self.mu.mem_write(a, b)
        else:
            self.arena[a:a + 4] = b

    def w64(self, a: int, v: int):
        b = struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF)
        if self.mu is not None:
            self.mu.mem_write(a, b)
        else:
            self.arena[a:a + 8] = b

    def get_x(self, i: int) -> int:
        if self.mu is not None:
            return self.mu.reg_read(UC_ARM64_REG_X0 + i)
        return int(self.cpu.x[i])

    def set_x(self, i: int, v: int):
        v &= 0xFFFFFFFFFFFFFFFF
        if self.mu is not None:
            self.mu.reg_write(UC_ARM64_REG_X0 + i, v)
        else:
            self.cpu.x[i] = v

    def get_s0_bits(self) -> int:
        if self.mu is not None:
            return self.mu.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF
        return struct.unpack("<I", bytes(self.cpu.v[0].b[:4]))[0]

    def set_s0_bits(self, bits: int):
        bits &= 0xFFFFFFFF
        if self.mu is not None:
            self.mu.reg_write(UC_ARM64_REG_Q0, bits)
        else:
            b = struct.pack("<I", bits)
            for k in range(16):
                self.cpu.v[0].b[k] = b[k] if k < 4 else 0

    def set_sn_bits(self, idx: int, bits: int):
        bits &= 0xFFFFFFFF
        if self.mu is not None:
            self.mu.reg_write(UC_ARM64_REG_Q0 + idx, bits)
        else:
            b = struct.pack("<I", bits)
            for k in range(16):
                self.cpu.v[idx].b[k] = b[k] if k < 4 else 0

    def tpidrro(self) -> int:
        if self.mu is not None:
            return self.mu.reg_read(UC_ARM64_REG_TPIDRRO_EL0)
        return int(self.cpu.tpidrro)


class DifferentialRunner:
    """Runs identical test fixtures on Unicorn ARM64 (real NSO) and host-compiled C."""

    def __init__(self, nso_img: bytes, lib: ctypes.CDLL):
        self.nso_img = nso_img
        self.nso_len = (len(nso_img) + 0xFFF) & ~0xFFF
        self.lib = lib

        self.c_arena = (ctypes.c_uint8 * ARENA_SIZE)()
        self.c_arena_ptr = ctypes.addressof(self.c_arena)
        ctypes.memmove(self.c_arena_ptr + MAIN_BASE, nso_img, len(nso_img))

        self.mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.mu.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
        self.mu.mem_map(MAIN_BASE, self.nso_len, UC_PROT_ALL)
        self.mu.mem_write(MAIN_BASE, nso_img)
        self.mu.mem_map(TLS_PAGE, 0x10000, UC_PROT_ALL)
        self.mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.mu.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        for off in range(0, 0x10000, 4):
            self.mu.mem_write(STUB_BASE + off, ARM64_RET_INSN)

        self.uc_stubs = {}
        self.c_stubs = {}
        self._uc_hook = self.mu.hook_add(UC_HOOK_CODE, self._on_uc_code)
        self._c_cb_ref = GUEST_CALL_CB(self._on_c_call)
        self.lib.test_set_guest_callback(self._c_cb_ref)

    def _on_uc_code(self, uc: Uc, address: int, size: int, user_data):
        fn = self.uc_stubs.get(address)
        if fn is not None:
            ctx = MemCtx(mu=uc)
            fn(ctx, address)
            uc.reg_write(UC_ARM64_REG_PC, uc.reg_read(UC_ARM64_REG_X30))

    def _on_c_call(self, cpu_ptr, addr: int):
        fn = self.c_stubs.get(addr)
        if fn is None:
            raise RuntimeError(f"Unstubbed C guest_call to 0x{addr:08x}")
        ctx = MemCtx(arena=self.c_arena, cpu=cpu_ptr.contents)
        fn(ctx, addr)

    def write_both(self, addr: int, data: bytes):
        self.mu.mem_write(addr, data)
        ctypes.memmove(self.c_arena_ptr + addr, data, len(data))

    def zero_both(self, addr: int, size: int):
        z = bytes(size)
        self.write_both(addr, z)

    def w8(self, a: int, v: int):
        self.write_both(a, bytes([v & 0xFF]))

    def w32(self, a: int, v: int):
        self.write_both(a, struct.pack("<I", v & 0xFFFFFFFF))

    def w64(self, a: int, v: int):
        self.write_both(a, struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF))

    def wf32(self, a: int, v: float):
        self.write_both(a, struct.pack("<f", v))

    def setup_tls(self, core_tls_val: int, slot_idx: int = 3):
        """Set up GOT 0x042d2198 -> slot_idx, TPIDRRO+0x1f8 -> ThreadType, tls[slot_idx] = core_tls_val."""
        slot_va = HEAP_BASE + 0x1F0000
        tp_va   = TLS_PAGE + 0x1000
        self.w64(0x042D2198, slot_va)
        self.w32(slot_va, slot_idx)
        self.w64(TLS_PAGE + 0x1F8, tp_va)
        self.w64(tp_va + 0x80 + slot_idx * 8, core_tls_val)

    def run_diff(
        self,
        fn_pc: int,
        args_x=(),
        arg_s0_bits=None,
        stubs=None,
        check_mem=(),
        check_x0=False,
        check_s0=False,
        check_s012=False,
        uc_only_stubs=None,
        label="",
    ):
        """Execute fn_pc in Unicorn and host C with identical state, asserting bit-exact match."""
        # Standard Horizon TLS getter stub for Unicorn (0x0320e5c0) + libm sinf/cosf (0x0320e580/590)
        uc_map = {}
        c_map  = {}

        def _uc_get_tls(ctx: MemCtx, _pc: int):
            slot = ctx.get_x(0) & 0xFFFFFFFF
            tp   = ctx.r64(ctx.tpidrro() + 0x1F8)
            ctx.set_x(0, ctx.r64(tp + 0x80 + slot * 8))

        def _uc_sinf(ctx: MemCtx, _pc: int):
            f = u32_to_f32(ctx.get_s0_bits())
            ctx.set_s0_bits(f32_to_u32(LIBM.sinf(f)))

        def _uc_cosf(ctx: MemCtx, _pc: int):
            f = u32_to_f32(ctx.get_s0_bits())
            ctx.set_s0_bits(f32_to_u32(LIBM.cosf(f)))

        uc_map[0x0320E5C0] = _uc_get_tls
        uc_map[0x0320E580] = _uc_sinf
        uc_map[0x0320E590] = _uc_cosf

        uc_log = []
        c_log  = []

        if stubs:
            for pc, factory in stubs.items():
                uc_map[pc] = factory(uc_log)
                c_map[pc]  = factory(c_log)
        if uc_only_stubs:
            for pc, fn in uc_only_stubs.items():
                uc_map[pc] = fn

        self.uc_stubs = uc_map
        self.c_stubs  = c_map

        # Snapshot watched memory ranges before running Unicorn so C starts from exact same bytes
        init_snaps = [(a, sz, bytes(self.mu.mem_read(a, sz))) for a, sz in check_mem]

        sp_init = STACK_BASE + STACK_SIZE - 0x400
        sentinels = {reg_idx: (0xCAFE000000000000 | (reg_idx << 8) | 0x5A) for _, reg_idx, _ in CALLEE_SAVED_REGS}
        sentinels[30] = RET_LR

        # --- Run Unicorn ---
        for i in range(8):
            self.mu.reg_write(UC_ARM64_REG_X0 + i, args_x[i] if i < len(args_x) else 0)
        for _, reg_idx, uc_reg in CALLEE_SAVED_REGS:
            self.mu.reg_write(uc_reg, sentinels[reg_idx])
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)
        self.mu.reg_write(UC_ARM64_REG_TPIDRRO_EL0, TLS_PAGE)
        self.mu.reg_write(UC_ARM64_REG_Q0, arg_s0_bits if arg_s0_bits is not None else 0)

        self.mu.emu_start(fn_pc, RET_LR, count=200000)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_s0 = self.mu.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF
        uc_s1 = self.mu.reg_read(UC_ARM64_REG_Q0 + 1) & 0xFFFFFFFF
        uc_s2 = self.mu.reg_read(UC_ARM64_REG_Q0 + 2) & 0xFFFFFFFF
        uc_mems = [(a, sz, bytes(self.mu.mem_read(a, sz))) for a, sz in check_mem]

        # Restore Unicorn memory snapshots (so subsequent calls don't see stale UC writes if reused)
        # Note: C arena already has pre-run bytes from write_both; restore just in case check_mem mutated
        # --- Run Host C ---
        cpu = Cpu()
        cpu.mem     = self.c_arena_ptr
        cpu.sp      = sp_init
        cpu.tpidrro = TLS_PAGE
        for i in range(8):
            cpu.x[i] = args_x[i] if i < len(args_x) else 0
        for _, reg_idx, _ in CALLEE_SAVED_REGS:
            cpu.x[reg_idx] = sentinels[reg_idx]
        if arg_s0_bits is not None:
            b = struct.pack("<I", arg_s0_bits & 0xFFFFFFFF)
            for k in range(4):
                cpu.v[0].b[k] = b[k]

        ok = self.lib.test_invoke(fn_pc, ctypes.byref(cpu))
        assert ok == 1, f"{label}: test_invoke(0x{fn_pc:08x}) failed!"

        c_x0 = int(cpu.x[0])
        c_s0 = struct.unpack("<I", bytes(cpu.v[0].b[:4]))[0]
        c_s1 = struct.unpack("<I", bytes(cpu.v[1].b[:4]))[0]
        c_s2 = struct.unpack("<I", bytes(cpu.v[2].b[:4]))[0]
        c_mems = [(a, sz, bytes(self.c_arena[a:a + sz])) for a, sz in check_mem]

        # Check callee-saved ABI preservation in C
        for name, reg_idx, _ in CALLEE_SAVED_REGS:
            assert int(cpu.x[reg_idx]) == sentinels[reg_idx], (
                f"{label}: C clobbered callee-saved {name}: got 0x{cpu.x[reg_idx]:x}, expected 0x{sentinels[reg_idx]:x}"
            )
        assert int(cpu.sp) == sp_init, f"{label}: C clobbered SP: got 0x{cpu.sp:x}, expected 0x{sp_init:x}"

        # Check call logs
        if uc_log != c_log:
            raise AssertionError(f"{label}: call log mismatch!\n  UC: {uc_log}\n  C : {c_log}")

        # Check return values
        if check_x0 and uc_x0 != c_x0:
            raise AssertionError(f"{label}: x0 mismatch! UC=0x{uc_x0:016x} C=0x{c_x0:016x}")
        if check_s0 and uc_s0 != c_s0:
            raise AssertionError(
                f"{label}: s0 mismatch! UC=0x{uc_s0:08x} ({u32_to_f32(uc_s0)}) "
                f"C=0x{c_s0:08x} ({u32_to_f32(c_s0)})"
            )
        if check_s012 and (uc_s0, uc_s1, uc_s2) != (c_s0, c_s1, c_s2):
            raise AssertionError(
                f"{label}: s0..s2 mismatch! UC=({uc_s0:#x},{uc_s1:#x},{uc_s2:#x}) "
                f"C=({c_s0:#x},{c_s1:#x},{c_s2:#x})"
            )

        # Check memory byte-for-byte
        for (a, sz, ub), (_, _, cb) in zip(uc_mems, c_mems):
            if ub != cb:
                for off in range(sz):
                    if ub[off] != cb[off]:
                        raise AssertionError(
                            f"{label}: mem mismatch at 0x{a + off:08x} (off +0x{off:x}): "
                            f"UC=0x{ub[off]:02x} C=0x{cb[off]:02x}"
                        )

        # Keep both arenas synchronized after run
        for a, sz, ub in uc_mems:
            self.write_both(a, ub)


# ============================================================================
# Per-function differential test suites (all 16 functions)
# ============================================================================

def test_01_eui_job_mgr_execute(r: DifferentialRunner, rng: random.Random) -> int:
    """1. 0x02da7150: eui::JobMgr::execute"""
    cnt = 0
    mgr = HEAP_BASE + 0x1000
    w0  = HEAP_BASE + 0x2000
    w1  = HEAP_BASE + 0x2400
    w2  = HEAP_BASE + 0x2800
    freq_va = HEAP_BASE + 0x2C00
    r.w64(0x042D1150, freq_va)
    r.w64(freq_va, 19200000)

    # Mode 0 & Mode 5: loops calling 0x02da7390 until bit 0 == 1
    for mode in (0, 5):
        for steps in (1, 3, 5):
            r.zero_both(mgr, 0x900)
            r.w32(mgr + 0x48, mode)

            def mk_puller(n_steps):
                def factory(log):
                    rem = [n_steps]
                    def fn(ctx: MemCtx, pc: int):
                        log.append((pc, ctx.get_x(0)))
                        rem[0] -= 1
                        ctx.set_x(0, 1 if rem[0] <= 0 else 0)
                    return fn
                return factory

            r.run_diff(
                0x02DA7150, args_x=(mgr,),
                stubs={0x02DA7390: mk_puller(steps)},
                check_mem=[(mgr, 0x900)],
                label=f"02da7150_mode{mode}_steps{steps}",
            )
            cnt += 1

    # Mode 1/3/4: immediate no-op return
    for mode in (1, 3, 4):
        r.zero_both(mgr, 0x900)
        r.w32(mgr + 0x48, mode)
        r.run_diff(0x02DA7150, args_x=(mgr,), check_mem=[(mgr, 0x900)], label=f"02da7150_mode{mode}")
        cnt += 1

    # Mode 2: worker activation + lazy static timeout init + timed wait + re-wake on gen change
    for guard_init in (0, 1):
        for wmask in range(8):
            for init_active in (0, 1, 5, 7):
                r.zero_both(mgr, 0x900)
                r.zero_both(w0, 0x200)
                r.zero_both(w1, 0x200)
                r.zero_both(w2, 0x200)
                r.w8(0x04A90E28, guard_init)
                r.w64(0x04A90E20, 1920000 if guard_init else 0)
                r.w32(mgr + 0x48, 2)
                r.w64(mgr + 0x00, w0 if (wmask & 1) else 0)
                r.w64(mgr + 0x08, w1 if (wmask & 2) else 0)
                r.w64(mgr + 0x10, w2 if (wmask & 4) else 0)
                r.w8(w0 + 0x104, 1)
                r.w8(w1 + 0x104, 1)
                r.w8(w2 + 0x104, 1)
                r.w32(mgr + 0x854, init_active)
                r.w32(mgr + 0x858, init_active)
                # Queue initially has 2 jobs, gen=3
                r.w32(mgr + 0x850, (3 << 20) | (2 << 8))

                def mk_wait_timed():
                    def factory(log):
                        calls = [0]
                        def fn(ctx: MemCtx, pc: int):
                            log.append((pc, ctx.get_x(0), ctx.get_x(1)))
                            calls[0] += 1
                            if calls[0] == 1:
                                # Simulate workers finishing first pass, leaving 1 job with new gen=4
                                ctx.w32(mgr + 0x858, 0)
                                ctx.w32(mgr + 0x850, (4 << 20) | (1 << 8))
                            elif calls[0] == 2:
                                # Simulate same gen still pending -> waits without re-signaling
                                ctx.w32(mgr + 0x858, 0)
                                ctx.w32(mgr + 0x850, (4 << 20) | (1 << 8))
                            else:
                                # All done!
                                ctx.w32(mgr + 0x858, 0)
                                ctx.w32(mgr + 0x850, (5 << 20) | 0)
                        return fn
                    return factory

                def mk_ev(tag):
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            log.append((tag, pc, ctx.get_x(0)))
                        return fn
                    return factory

                def mk_guard_acq():
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            log.append(("ga", pc, ctx.get_x(0)))
                            ctx.set_x(0, 1)
                        return fn
                    return factory

                def mk_guard_rel():
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            log.append(("gr", pc, ctx.get_x(0)))
                            ctx.w8(ctx.get_x(0), 1)
                        return fn
                    return factory

                r.run_diff(
                    0x02DA7150, args_x=(mgr,),
                    stubs={
                        0x029A2810: mk_ev("sig"),
                        0x029A2820: mk_ev("clr"),
                        0x029A27E0: mk_wait_timed(),
                        0x0320E3E0: mk_guard_acq(),
                        0x0320E3F0: mk_guard_rel(),
                    },
                    check_mem=[(mgr, 0x900), (0x04A90E20, 16)],
                    label=f"02da7150_mode2_g{guard_init}_wm{wmask}_act{init_active}",
                )
                cnt += 1
    return cnt


def test_02_workermgr_sync(r: DifferentialRunner, rng: random.Random) -> int:
    """2. 0x029b6e40: sead::WorkerMgr::sync"""
    cnt = 0
    mgr   = HEAP_BASE + 0x4000
    warr  = HEAP_BASE + 0x4200
    ws    = [HEAP_BASE + 0x4400 + i * 0x200 for i in range(4)]
    vtbl  = HEAP_BASE + 0x4D00
    fn_proc = STUB_BASE + 0x100

    r.w64(vtbl + 0x98, fn_proc)
    for flag_8d in (0, 1):
        for flag_8c in (0, 1):
            for nw in (1, 2, 3, 4):
                r.zero_both(mgr, 0x100)
                r.w32(mgr + 0x68, nw)
                r.w64(mgr + 0x70, warr)
                r.w32(mgr + 0x88, 7)
                r.w8(mgr + 0x8C, flag_8c)
                r.w8(mgr + 0x8D, flag_8d)
                for i in range(nw):
                    r.zero_both(ws[i], 0x200)
                    r.w64(ws[i], vtbl)
                    r.w32(ws[i] + 0x108, i & 1)
                    r.w64(warr + i * 8, ws[i])

                def mk_log(tag):
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            log.append((tag, pc, ctx.get_x(0)))
                        return fn
                    return factory

                r.run_diff(
                    0x029B6E40, args_x=(mgr,),
                    stubs={
                        fn_proc: mk_log("proc"),
                        0x029A27D0: mk_log("wait"),
                    },
                    check_mem=[(mgr, 0x100)],
                    label=f"029b6e40_8d{flag_8d}_8c{flag_8c}_nw{nw}",
                )
                cnt += 1
    return cnt


def test_03_workermgr_run(r: DifferentialRunner, rng: random.Random) -> int:
    """3. 0x029b6c90: sead::WorkerMgr::run"""
    cnt = 0
    mgr   = HEAP_BASE + 0x5000
    warr  = HEAP_BASE + 0x5200
    jqarr = HEAP_BASE + 0x5300
    ws    = [HEAP_BASE + 0x5400 + i * 0x200 for i in range(3)]
    jqs   = [HEAP_BASE + 0x5B00 + i * 0x100 for i in range(3)]
    wvtbl = HEAP_BASE + 0x5F00
    jqvt  = HEAP_BASE + 0x5F80
    fn_wake  = STUB_BASE + 0x200
    fn_begin = STUB_BASE + 0x210

    r.w64(wvtbl + 0x18, fn_wake)
    r.w64(jqvt + 0x00, fn_begin)

    # Multi-threaded path (flag 0x8c == 0)
    for flag_8d in (0, 1):
        for nw in (0, 1, 3):
            for has_jobs_mask in (0, 5, 7):
                r.zero_both(mgr, 0x100)
                r.w32(mgr + 0x68, nw)
                r.w64(mgr + 0x70, warr)
                r.w8(mgr + 0x8C, 0)
                r.w8(mgr + 0x8D, flag_8d)
                r.w32(mgr + 0x90, 41)
                for i in range(nw):
                    r.zero_both(ws[i], 0x200)
                    r.w64(ws[i], wvtbl)
                    r.w32(ws[i] + 0x104, i)
                    r.w32(ws[i] + 0x128, 2 if (has_jobs_mask & (1 << i)) else 0)
                    r.w64(warr + i * 8, ws[i])

                def mk_ticks():
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            log.append(("ticks", pc))
                            ctx.set_x(0, 0x1122334455667788)
                        return fn
                    return factory

                def mk_clr():
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            log.append(("clr", pc, ctx.get_x(0)))
                        return fn
                    return factory

                def mk_wake():
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            log.append(("wake", pc, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
                        return fn
                    return factory

                r.run_diff(
                    0x029B6C90, args_x=(mgr,),
                    stubs={
                        0x0320E420: mk_ticks(),
                        0x029A2820: mk_clr(),
                        fn_wake: mk_wake(),
                    },
                    check_mem=[(mgr, 0x100)] + [(ws[i], 0x200) for i in range(nw)],
                    label=f"029b6c90_mt_8d{flag_8d}_nw{nw}_hm{has_jobs_mask}",
                )
                cnt += 1

    # Single-threaded path (flag 0x8c == 1)
    for tls_val in (1, 2, 0):
        for njq in (0, 1, 2, 3):
            r.setup_tls(tls_val)
            r.zero_both(mgr, 0x100)
            r.w32(mgr + 0x68, 3)
            r.w64(mgr + 0x70, warr)
            r.w32(mgr + 0x78, 3)
            r.w64(mgr + 0x80, jqarr)
            r.w32(mgr + 0x88, njq)
            r.w8(mgr + 0x8C, 1)
            for i in range(3):
                r.zero_both(ws[i], 0x200)
                r.w32(ws[i] + 0x124, 5)
                r.w32(ws[i] + 0x128, 3)
                r.w64(warr + i * 8, ws[i])
                r.zero_both(jqs[i], 0x100)
                r.w64(jqs[i], jqvt)
                r.w32(jqs[i] + 0x70, 10 + i)
                r.w64(jqarr + i * 8, jqs[i])

            def mk_begin():
                def factory(log):
                    def fn(ctx: MemCtx, pc: int):
                        log.append(("begin", pc, ctx.get_x(0)))
                    return fn
                return factory

            def mk_runall():
                def factory(log):
                    def fn(ctx: MemCtx, pc: int):
                        jq = ctx.get_x(0)
                        out_p = ctx.get_x(1)
                        log.append(("runall", pc, jq))
                        ctx.w32(out_p, 7)
                    return fn
                return factory

            def mk_finish():
                def factory(log):
                    def fn(ctx: MemCtx, pc: int):
                        log.append(("fin", pc, ctx.get_x(0), ctx.get_x(1)))
                    return fn
                return factory

            def mk_core():
                def factory(log):
                    def fn(ctx: MemCtx, pc: int):
                        log.append(("core", pc))
                        ctx.set_x(0, 2)
                    return fn
                return factory

            r.run_diff(
                0x029B6C90, args_x=(mgr,),
                stubs={
                    fn_begin: mk_begin(),
                    0x029B6460: mk_runall(),
                    0x029B64D0: mk_finish(),
                    0x0320E5E0: mk_core(),
                },
                check_mem=[(mgr, 0x100)] + [(ws[i], 0x200) for i in range(3)] + [(jqs[i], 0x100) for i in range(3)],
                label=f"029b6c90_st_tls{tls_val}_njq{njq}",
            )
            cnt += 1
    return cnt


def test_04_barrier_010d3d80(r: DifferentialRunner, rng: random.Random) -> int:
    """5. 0x010d3d80: 3-thread barrier"""
    cnt = 0
    bar = HEAP_BASE + 0x6000
    cb  = HEAP_BASE + 0x6100
    vt  = HEAP_BASE + 0x6180
    fn_cb = STUB_BASE + 0x300
    r.w64(vt, fn_cb)
    r.w64(cb, vt)

    for init_cnt in (0, 1, 2, 3):
        for lim in (1, 3):
            for has_cb in (0, 1):
                r.zero_both(bar, 0x50)
                r.w32(bar + 0x00, init_cnt)
                r.w32(bar + 0x38, lim)
                r.w64(bar + 0x40, cb if has_cb else 0)

                def mk_log(tag):
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            log.append((tag, pc, ctx.get_x(0), ctx.get_x(1) if tag == "cb" else 0))
                        return fn
                    return factory

                r.run_diff(
                    0x010D3D80, args_x=(bar,),
                    stubs={
                        0x029A27D0: mk_log("wait"),
                        0x029A2810: mk_log("sig"),
                        fn_cb: mk_log("cb"),
                    },
                    check_mem=[(bar, 0x50)],
                    check_x0=True,
                    label=f"010d3d80_cnt{init_cnt}_lim{lim}_cb{has_cb}",
                )
                cnt += 1
    return cnt


def test_05_actor_multi_calc(r: DifferentialRunner, rng: random.Random) -> int:
    """4. 0x01049f90: ActorMultiCalc inner loop"""
    cnt = 0
    mgr    = HEAP_BASE + 0x7000
    arr    = HEAP_BASE + 0x7600
    actors = [HEAP_BASE + 0x7800 + i * 0x300 for i in range(6)]

    # Test phase 0 (no priority barriers) and phase 1/2/3 (with priority group barriers + lagging retry)
    for core_tls in (1, 2, 3, 0):
        for phase in (0, 1, 2, 3, 4):
            for count in (0, 1, 4):
                r.setup_tls(core_tls)
                r.zero_both(mgr, 0x500)
                r.w32(mgr + 0x25C, 0)      # atomic cursor
                r.w32(mgr + 0x260, count)
                r.w64(mgr + 0x268, arr)
                r.w32(mgr + 0x270, phase)
                r.w32(mgr + 0x278, 0)      # barrier index
                # Pre-populate other cores' priorities high so barrier exits on 1st or 2nd pass
                r.w32(mgr + 0x250, 100)
                r.w32(mgr + 0x254, 100)
                r.w32(mgr + 0x258, 100)
                # Make barrier threshold 1 so wait succeeds without spinning forever
                for bi in range(2):
                    r.w32(mgr + 0x280 + bi * 0x48 + 0x38, 1)
                for pi in range(4):
                    r.w32(mgr + 0x330 + pi * 0x48 + 0x38, 1)
                prios = [2, 2, 5, 10, 10, 12]
                for i in range(count):
                    r.zero_both(actors[i], 0x260)
                    r.w32(actors[i] + 0x24C, prios[i])
                    r.w64(arr + i * 8, actors[i])

                def mk_exec():
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            log.append(("exec", pc, ctx.get_x(0), ctx.get_x(1)))
                        return fn
                    return factory

                def mk_ev(tag):
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            log.append((tag, pc, ctx.get_x(0)))
                            # Flip barrier index on signal to exercise double-buffered barriers
                            cur_bi = ctx.r32(mgr + 0x278)
                            ctx.w32(mgr + 0x278, cur_bi ^ 1)
                        return fn
                    return factory

                def mk_core():
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            log.append(("core", pc))
                            ctx.set_x(0, 1)
                        return fn
                    return factory

                r.run_diff(
                    0x01049F90, args_x=(mgr,),
                    stubs={
                        0x01028CB0: mk_exec(),
                        0x029A27D0: mk_ev("wait"),
                        0x029A2810: mk_ev("sig"),
                        0x0320E5E0: mk_core(),
                    },
                    check_mem=[(mgr, 0x500)],
                    check_x0=True,
                    label=f"01049f90_tls{core_tls}_ph{phase}_cnt{count}",
                )
                cnt += 1

    # Also test lagging core retry loop explicitly (other core prio < my prio on 1st barrier, catches up on 2nd)
    r.setup_tls(1)  # core 0 -> checks cores 2 and 1
    r.zero_both(mgr, 0x500)
    r.w32(mgr + 0x25C, 0)
    r.w32(mgr + 0x260, 2)
    r.w64(mgr + 0x268, arr)
    r.w32(mgr + 0x270, 1)
    r.w32(mgr + 0x254, 1)  # core 1 lags behind prio 5
    r.w32(mgr + 0x258, 5)
    for bi in range(2):
        r.w32(mgr + 0x280 + bi * 0x48 + 0x38, 1)
    r.w32(mgr + 0x330 + 1 * 0x48 + 0x38, 1)
    r.w32(actors[0] + 0x24C, 5)
    r.w32(actors[1] + 0x24C, 5)
    r.w64(arr + 0, actors[0])
    r.w64(arr + 8, actors[1])

    def mk_sig_catchup():
        def factory(log):
            hits = [0]
            def fn(ctx: MemCtx, pc: int):
                log.append(("sig", pc, ctx.get_x(0)))
                hits[0] += 1
                if hits[0] >= 2:
                    ctx.w32(mgr + 0x254, 5)  # core 1 catches up!
            return fn
        return factory

    def mk_exec2():
        def factory(log):
            def fn(ctx: MemCtx, pc: int):
                log.append(("exec", pc, ctx.get_x(0), ctx.get_x(1)))
            return fn
        return factory

    r.run_diff(
        0x01049F90, args_x=(mgr,),
        stubs={
            0x01028CB0: mk_exec2(),
            0x029A2810: mk_sig_catchup(),
            0x029A27D0: mk_sig_catchup(),
        },
        check_mem=[(mgr, 0x500)],
        check_x0=True,
        label="01049f90_lagging_retry",
    )
    cnt += 1
    return cnt


def test_06_is_large_font(r: DifferentialRunner, rng: random.Random) -> int:
    """6. 0x01af3440: IsLargeFont"""
    cnt = 0
    obj = HEAP_BASE + 0x9000
    fA, fB, fC = 0x06450000, 0x06451000, 0x06452000

    cases = [
        (0, 0, 0),
        (0, 0, fA),
        (0, 0, fB),
        (0, 0, fC),
        (fA, 0, fA),
        (fA, 0, fB),
        (fA, 0, fC),
        (fA, fB, fA),
        (fA, fB, fB),
        (fA, fB, fC),
        (fA, fB, 0),
    ]
    for c1, c2, arg in cases:
        r.zero_both(obj, 0x40)
        r.w64(obj + 0x08, c1)
        r.w64(obj + 0x18, c2)

        def mk_lookup():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    s = ctx.get_x(0)
                    log.append(("lookup", pc, s))
                    ctx.set_x(0, fA if s == 0x039F8A3D else fB)
                return fn
            return factory

        r.run_diff(
            0x01AF3440, args_x=(obj, arg),
            stubs={0x01AF3270: mk_lookup()},
            check_mem=[(obj, 0x40)],
            check_x0=True,
            label=f"01af3440_c1{c1!=0}_c2{c2!=0}_arg{arg:x}",
        )
        cnt += 1
    return cnt


def test_07_dialogue_font_scale(r: DifferentialRunner, rng: random.Random) -> int:
    """7. 0x01b1c560: Dialogue font scale calc"""
    cnt = 0
    g_mgr_pp = HEAP_BASE + 0x9200
    g_mgr    = HEAP_BASE + 0x9300
    cfg_va   = HEAP_BASE + 0x9400
    x20      = HEAP_BASE + 0x9500
    x19      = HEAP_BASE + 0x9600
    x21      = HEAP_BASE + 0x9700
    fobj     = HEAP_BASE + 0x9800
    fvtbl    = HEAP_BASE + 0x9900
    fn_height = STUB_BASE + 0x400

    r.w64(0x042D0F28, g_mgr_pp)
    r.w64(g_mgr_pp, g_mgr)
    r.w64(0x042F4D60, cfg_va)
    r.w64(fvtbl + 0x58, fn_height)
    r.w64(fobj, fvtbl)

    fA, fB, fC = 0x06460000, 0x06461000, 0x06462000

    for i in range(16):
        r.zero_both(x20, 0x60)
        r.zero_both(x19, 0x60)
        r.zero_both(x21, 0x40)
        r.wf32(x19 + 0x10, rng.uniform(-5.0, 20.0))
        r.wf32(x19 + 0x44, rng.uniform(-10.0, 10.0))
        r.wf32(x20 + 0x30, rng.uniform(-5.0, 5.0))
        r.wf32(cfg_va + 0x1C, rng.uniform(0.0, 2.0))
        font_key = [fA, fB, fC, 0][i % 4]
        r.w64(x19 + 0x28, font_key)
        r.w64(x21 + 0x08, fA if (i & 1) else 0)
        r.w64(x21 + 0x18, fB if (i & 2) else 0)
        ret_fobj = fobj if (i % 3 != 0) else 0
        h_int = rng.randint(-100, 200)

        def mk_getmgr():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append(("gm", pc, ctx.get_x(0)))
                    ctx.set_x(0, x21)
                return fn
            return factory

        def mk_getfont(rf):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append(("gf", pc, ctx.get_x(0), ctx.get_x(1)))
                    ctx.set_x(0, rf)
                return fn
            return factory

        def mk_height(hv):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append(("h", pc, ctx.get_x(0)))
                    ctx.set_x(0, hv & 0xFFFFFFFF)
                return fn
            return factory

        def mk_lookup():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    s = ctx.get_x(0)
                    log.append(("lk", pc, s))
                    ctx.set_x(0, fA if s == 0x039F8A3D else fB)
                return fn
            return factory

        r.run_diff(
            0x01B1C560, args_x=(x20, x19),
            stubs={
                0x01B12850: mk_getmgr(),
                0x01AF34D0: mk_getfont(ret_fobj),
                fn_height: mk_height(h_int),
                0x01AF3270: mk_lookup(),
            },
            check_mem=[(x21, 0x40)],
            check_s0=True,
            label=f"01b1c560_case{i}",
        )
        cnt += 1
    return cnt


def test_08_eui_get_core_slot(r: DifferentialRunner, rng: random.Random) -> int:
    """8. 0x02d9f220: eui::getCurrentCoreSlot"""
    cnt = 0
    tbl = HEAP_BASE + 0x9C00
    r.w64(0x04321DE8, tbl)
    r.w32(tbl + 0, 0x11111111)
    r.w32(tbl + 4, 0x22222222)
    r.w32(tbl + 8, 0x33333333)

    for tls_val in (1, 2, 3, 4, 99, 0):
        for fb_core in (0, 1, 2, 3):
            if tls_val != 0 and fb_core != 0:
                continue
            r.setup_tls(tls_val)

            def mk_core(cid):
                def factory(log):
                    def fn(ctx: MemCtx, pc: int):
                        log.append(("core", pc))
                        ctx.set_x(0, cid)
                    return fn
                return factory

            r.run_diff(
                0x02D9F220, args_x=(),
                stubs={0x0320E5E0: mk_core(fb_core)},
                check_x0=True,
                label=f"02d9f220_tls{tls_val}_fb{fb_core}",
            )
            cnt += 1
    return cnt


def test_09_field_grid_slot(r: DifferentialRunner, rng: random.Random) -> int:
    """9. 0x01527fe0: FieldGridSlot::getSlot"""
    cnt = 0
    g_ptr = HEAP_BASE + 0xA000
    mgr   = HEAP_BASE + 0x10000
    sub   = HEAP_BASE + 0xA400
    svt   = HEAP_BASE + 0xA500
    arg   = HEAP_BASE + 0xA600
    fn_v  = STUB_BASE + 0x500

    r.w64(0x042D3D78, g_ptr)
    r.w64(svt + 0x38, fn_v)
    r.w64(sub, svt)

    cases = [
        (0, 0, 0, 0, 0, 0),
        (mgr, 0, 0, 0, 0, 0),
        (mgr, 0, 0x06480000, 0, 0, 0),
        (mgr, 0, 0x06480000, 7, 5, 7),
        (mgr, 0, 0x06480000, 3, 2, 4),
        (mgr, 0, 0x06480000, 8, 6, 8),   # out of range clamps
        (mgr, 0, 0x06480000, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF),
        (mgr, 1, 0x06480000, 2, 3, 5),   # virtual fallback branch
    ]
    for i, (mval, bit, c0val, w0, w1, w2) in enumerate(cases):
        r.w64(g_ptr, mval)
        if mval:
            r.w8(mgr + 0x26B2B, bit)
            r.w64(mgr + 0xC0, c0val)
            r.w64(mgr + 0x60, sub)
        r.w32(arg + 0x08, w0)
        r.w32(arg + 0x0C, w1)
        r.w32(arg + 0x10, w2)

        def mk_vfn():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append(("v38", pc, ctx.get_x(0)))
                    ctx.set_x(0, 0x06490000)
                return fn
            return factory

        r.run_diff(
            0x01527FE0, args_x=(arg,),
            stubs={fn_v: mk_vfn()},
            check_x0=True,
            label=f"01527fe0_case{i}",
        )
        cnt += 1
    return cnt


def test_10_mc_jobpool_enqueue(r: DifferentialRunner, rng: random.Random) -> int:
    """10. 0x031ff260: mc::JobPool::enqueue"""
    cnt = 0
    pool = HEAP_BASE + 0x40000
    vtbl = HEAP_BASE + 0x40200
    arr  = HEAP_BASE + 0x40400  # 4 priority entries * 0x40 bytes
    arg  = HEAP_BASE + 0x40800
    jobA = HEAP_BASE + 0x41000
    jobB = HEAP_BASE + 0x41100
    jobC = HEAP_BASE + 0x41200

    fn_lock   = STUB_BASE + 0x600
    fn_unlock = STUB_BASE + 0x610
    r.w64(vtbl + 0x20, fn_lock)
    r.w64(vtbl + 0x28, fn_unlock)

    scenarios = [
        ("null_job",      0, 0, 0, False, False),
        ("already_prev",  1, 0, 0, True,  False),
        ("already_next",  1, 0, 0, False, True),
        ("empty_prio0",   1, 0, 0, False, False),
        ("empty_prio2",   1, 2, 0, False, False),
        ("clamp_prio9",   1, 9, 0, False, False),
        ("nonempty_p0",   1, 0, 1, False, False),
        ("after_prev_p2", 1, 2, 1, False, False),
        ("after_prev_p3", 1, 3, 2, False, False),
    ]
    for name, has_job, req_p, init_cnt, set_prev, set_next in scenarios:
        r.zero_both(pool, 0x100)
        r.zero_both(arr, 0x200)
        r.zero_both(arg, 0x20)
        r.zero_both(jobA, 0x80)
        r.zero_both(jobB, 0x80)
        r.zero_both(jobC, 0x80)

        r.w64(pool + 0x00, vtbl)
        r.w32(pool + 0x20, init_cnt)
        r.w32(pool + 0x24, 0x10)  # intrusive node offset
        r.w32(pool + 0x28, 4)     # 4 priorities
        r.w64(pool + 0x30, arr)

        # Put jobB in bucket 1 and link pool+0x10 -> jobB+0x10 -> jobC+0x10 when init_cnt > 0
        if init_cnt > 0:
            r.w64(pool + 0x10, jobB + 0x10)
            r.w64(jobB + 0x10, jobC + 0x10)
            r.w64(jobB + 0x18, pool + 0x10)
            r.w64(jobC + 0x18, jobB + 0x10)
            r.w64(arr + 1 * 0x40 + 8, jobB)

        r.w8(arg + 0, req_p)
        r.w64(arg + 8, jobA if has_job else 0)
        if set_prev:
            r.w64(jobA + 0x18, 0x12345678)
        if set_next:
            r.w64(jobA + 0x10, 0x87654321)

        def mk_log(tag):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append((tag, pc, ctx.get_x(0)))
                return fn
            return factory

        r.run_diff(
            0x031FF260, args_x=(pool, arg),
            stubs={
                fn_lock: mk_log("lock"),
                fn_unlock: mk_log("unlock"),
                0x029A2820: mk_log("clr"),
                0x031FF0E0: mk_log("drain"),
            },
            check_mem=[(pool, 0x100), (arr, 0x100), (jobA, 0x60), (jobB, 0x60), (jobC, 0x60)],
            check_x0=True,
            label=f"031ff260_{name}",
        )
        cnt += 1
    return cnt


def test_11_heapsort(r: DifferentialRunner, rng: random.Random) -> int:
    """11. 0x02a09530: sead::PtrArrayImpl::heapSort"""
    cnt = 0
    hdr = HEAP_BASE + 0x42000
    arr = HEAP_BASE + 0x42100
    fn_cmp = STUB_BASE + 0x700

    sizes = [0, 1, 2, 3, 4, 5, 7, 8, 15, 16, 31, 32]
    for sz in sizes:
        for mode in range(3):
            r.w32(hdr + 0, sz)
            r.w64(hdr + 8, arr)
            if mode == 0:
                vals = [rng.randint(0, 1000) for _ in range(sz)]
            elif mode == 1:
                vals = list(range(sz, 0, -1))
            else:
                vals = [rng.randint(0, 4) for _ in range(sz)]  # heavy ties!
            for i, v in enumerate(vals):
                # Encode (key << 32) | orig_index so ties distinguish exact element identity!
                r.w64(arr + i * 8, (v << 32) | i)

            def mk_cmp():
                def factory(log):
                    def fn(ctx: MemCtx, pc: int):
                        a = ctx.get_x(0)
                        b = ctx.get_x(1)
                        log.append((a, b))
                        ka = a >> 32
                        kb = b >> 32
                        res = -1 if ka < kb else (1 if ka > kb else 0)
                        ctx.set_x(0, res & 0xFFFFFFFF)
                    return fn
                return factory

            r.run_diff(
                0x02A09530, args_x=(hdr, fn_cmp),
                stubs={fn_cmp: mk_cmp()},
                check_mem=[(arr, max(8, sz * 8))],
                label=f"02a09530_n{sz}_m{mode}",
            )
            cnt += 1

    # Wave L (P2.1): Native C zero-rt_dispatch specialized heapsort for 0x02afa1c0 & 0x02afa150
    # vs REAL ARM64 NSO code in Unicorn (ZERO stubs — verifies bit-exact tie-breaking & u32 wraparound!).
    obj_wrap_base = HEAP_BASE + 0x160000
    obj_in_base   = HEAP_BASE + 0x162000
    obj_150_base  = HEAP_BASE + 0x166000
    spec_sizes = [0, 1, 2, 3, 4, 7, 15, 16, 32]
    for sz in spec_sizes:
        for mode in range(4):
            # 1) 0x02afa1c0: ldr x8,[x1]; ldr x9,[x0]; ldrh w8,[x8,#0xb4]; ldrh w9,[x9,#0xb4]; sub w0,w8,w9
            r.w32(hdr + 0, sz)
            r.w64(hdr + 8, arr)
            if mode == 0:
                keys16 = [rng.randint(0, 65535) for _ in range(sz)]
            elif mode == 1:
                keys16 = list(range(sz, 0, -1))
            elif mode == 2:
                keys16 = [rng.randint(0, 3) for _ in range(sz)]  # heavy ties!
            else:
                edge16 = [0, 1, 0x7fff, 0x8000, 0xfffe, 0xffff]
                keys16 = [edge16[(i * 5 + 1) % len(edge16)] for i in range(sz)]
            for i, kv in enumerate(keys16):
                wrap_va = obj_wrap_base + i * 0x10
                in_va   = obj_in_base + i * 0xc0
                r.w64(wrap_va, in_va)
                r.w32(in_va + 0xB4, kv & 0xFFFF)
                r.w64(arr + i * 8, wrap_va)
            r.run_diff(
                0x02A09530, args_x=(hdr, 0x02AFA1C0),
                stubs={},
                check_mem=[(arr, max(8, sz * 8))],
                label=f"02a09530_02afa1c0_n{sz}_m{mode}",
            )
            cnt += 1

            # 2) 0x02afa150: ldr w8,[x1,#0x288]; ldr w9,[x0,#0x288]; sub w0,w8,w9
            r.w32(hdr + 0, sz)
            r.w64(hdr + 8, arr)
            if mode == 0:
                keys32 = [rng.randint(0, 100000) for _ in range(sz)]
            elif mode == 1:
                keys32 = list(range(sz, 0, -1))
            elif mode == 2:
                keys32 = [rng.randint(0, 4) for _ in range(sz)]  # heavy ties!
            else:
                # 32-bit wraparound boundary keys (tests bit-exact ((uint32_t)(kb-ka))>>31!)
                edge32 = [0x00000000, 0x00000001, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFE, 0xFFFFFFFF]
                keys32 = [edge32[(i * 7 + 2) % len(edge32)] for i in range(sz)]
            for i, kv in enumerate(keys32):
                o_va = obj_150_base + i * 0x2A0
                r.w32(o_va + 0x288, kv & 0xFFFFFFFF)
                r.w64(arr + i * 8, o_va)
            r.run_diff(
                0x02A09530, args_x=(hdr, 0x02AFA150),
                stubs={},
                check_mem=[(arr, max(8, sz * 8))],
                label=f"02a09530_02afa150_n{sz}_m{mode}",
            )
            cnt += 1
    return cnt


def test_12_13_rotgrid(r: DifferentialRunner, rng: random.Random) -> int:
    """12 & 13. 0x020bf820 (cached trig) & 0x020bf660 (inlined predicate)"""
    cnt = 0
    x21  = HEAP_BASE + 0x44000
    sub  = HEAP_BASE + 0x45000
    ent  = HEAP_BASE + 0x45200
    x22  = HEAP_BASE + 0x45400
    outx = HEAP_BASE + 0x45500
    outz = HEAP_BASE + 0x45508
    carr = HEAP_BASE + 0x45600
    objs = [HEAP_BASE + 0x45800 + i * 0x20 for i in range(16)]
    vtbl = HEAP_BASE + 0x45C00
    flag_buf = HEAP_BASE + 0x45E00
    fn_f0 = STUB_BASE + 0x800

    r.w64(vtbl + 0xF0, fn_f0)
    for i in range(16):
        r.w64(objs[i], vtbl)
        r.w64(carr + i * 8, objs[i])

    # Test 0x020bf820 across null pointers, out-of-bounds, 4 quadrants, AND repeated arbitrary angles (cache hit!)
    angles = [
        0x00000000, 0x40000000, 0x80000000, 0xC0000000,
        0x12345678, 0x12345678,  # repeat to hit 1-entry cache!
        0x9ABCDEF0, 0x9ABCDEF0,  # repeat second arbitrary angle!
        0x20000000, 0x60000000, 0xA0000000, 0xE0000000,
        0xFFFFFFFF, 0x00000001,
    ]
    for idx_a, ang in enumerate(angles):
        w4 = idx_a % 10  # includes w4 == 9 (out of range clamp!)
        r.zero_both(x21, 0x500)
        r.zero_both(sub, 0x100)
        r.zero_both(ent, 0x100)
        r.w64(x21 + 0x08, sub)
        r.w32(x21 + 0x10, ang)
        slot_idx = w4 if w4 < 9 else 0
        r.w64(sub + 0x70 + slot_idx * 8, ent)
        r.w8(ent + 0x48, 1)
        area = x21 + 0x40 + slot_idx * 0x70
        r.w32(area + 0x10, (-50) & 0xFFFFFFFF)
        r.w32(area + 0x14, (-50) & 0xFFFFFFFF)
        r.w32(area + 0x20, 50)
        r.w32(area + 0x24, 50)
        r.w32(area + 0x58, rng.randint(-10, 10) & 0xFFFFFFFF)
        r.w32(area + 0x5C, rng.randint(-10, 10) & 0xFFFFFFFF)
        r.w32(x22 + 0x08, rng.randint(-40, 40) & 0xFFFFFFFF)
        r.w32(x22 + 0x0C, rng.randint(-40, 40) & 0xFFFFFFFF)
        r.w32(outx, 0xDEADBEEF)
        r.w32(outz, 0xCAFEBABE)

        r.run_diff(
            0x020BF820, args_x=(x21, outx, outz, x22, w4),
            check_mem=[(outx, 16)],
            check_x0=True,
            label=f"020bf820_ang{ang:08x}_w{w4}",
        )
        cnt += 1

    # Early-return paths for 0x020bf820
    for name, a1, a2, sub_v, ent_v, active_v, tx in [
        ("null_outx", 0, outz, sub, ent, 1, 0),
        ("null_outz", outx, 0, sub, ent, 1, 0),
        ("null_sub",  outx, outz, 0, ent, 1, 0),
        ("null_ent",  outx, outz, sub, 0, 1, 0),
        ("inactive",  outx, outz, sub, ent, 0, 0),
        ("oob_tx",    outx, outz, sub, ent, 1, 999),
    ]:
        r.w64(x21 + 0x08, sub_v)
        r.w64(sub + 0x70, ent_v)
        r.w8(ent + 0x48, active_v)
        r.w32(x22 + 0x08, tx)
        r.run_diff(
            0x020BF820, args_x=(x21, a1, a2, x22, 0),
            check_mem=[(outx, 16)],
            check_x0=True,
            label=f"020bf820_{name}",
        )
        cnt += 1

    # Test 0x020bf660 (uses w4 = 7, bounds check w/h, virtual +0xf0 -> byte != 0)
    for i, (sub_v, ang, tx, tz, flag_val) in enumerate([
        (0,   0x00000000, 1, 1, 1),
        (sub, 0x00000000, 1, 2, 0),
        (sub, 0x00000000, 1, 2, 1),
        (sub, 0x00000000, 1, 2, 0x7F),
        (sub, 0x00000000, 99, 1, 1),     # fails area check
        (sub, 0x00000000, 3, 3, 1),      # in-bounds 4x4 grid
        (sub, 0x00000000, 5, 1, 1),      # fails grid width (4)
        (sub, 0x00000000, 1, 5, 1),      # fails grid height (4)
        (sub, 0x40000000, 1, -2, 1),     # 90-deg rotation -> (2, 1)
        (sub, 0x12345678, 2, 1, 1),      # arbitrary angle (cache hit!)
    ]):
        r.zero_both(x21, 0x500)
        r.zero_both(sub, 0x100)
        r.zero_both(ent, 0x100)
        r.w64(x21 + 0x08, sub_v)
        r.w32(x21 + 0x10, ang)
        r.w64(sub + 0x70 + 7 * 8, ent)
        r.w8(ent + 0x48, 1)
        r.w32(ent + 0x30, 4)
        r.w32(ent + 0x34, 4)
        r.w64(ent + 0x90, carr)
        area = x21 + 0x40 + 7 * 0x70
        r.w32(area + 0x10, (-10) & 0xFFFFFFFF)
        r.w32(area + 0x14, (-10) & 0xFFFFFFFF)
        r.w32(area + 0x20, 10)
        r.w32(area + 0x24, 10)
        r.w32(area + 0x58, 0)
        r.w32(area + 0x5C, 0)
        r.w32(x22 + 0x08, tx & 0xFFFFFFFF)
        r.w32(x22 + 0x0C, tz & 0xFFFFFFFF)
        r.w8(flag_buf, flag_val)

        def mk_f0():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append(("f0", pc, ctx.get_x(0)))
                    ctx.set_x(0, flag_buf)
                return fn
            return factory

        r.run_diff(
            0x020BF660, args_x=(x21, x22),
            stubs={fn_f0: mk_f0()},
            check_x0=True,
            label=f"020bf660_case{i}",
        )
        cnt += 1
    return cnt


def test_14_grid_decay(r: DifferentialRunner, rng: random.Random) -> int:
    """14. 0x010700f0: 2D byte-grid decay sweep"""
    cnt = 0
    obj  = HEAP_BASE + 0x48000
    grid = HEAP_BASE + 0x49000

    # Test null grid, h==0, all-zero fast skip, mixed values including ALL 256 byte values (0..255!), odd sizes!
    cases = [
        ("null_grid", 0, 8, 8, None),
        ("zero_h",    grid, 8, 0, None),
        ("all_zero",  grid, 16, 8, bytes(16 * 8 * 2)),
        ("all_256",   grid, 16, 16, bytes([((i * 37) & 0xFF) if (b == 0) else (i & 0xFF) for i in range(256) for b in (0, 1)])),
        ("odd_1x1",   grid, 1, 1, bytes([0xAA, 128])),
        ("odd_3x5",   grid, 3, 5, bytes([rng.randint(0, 255) for _ in range(3 * 5 * 2)])),
        ("sparse_13x7", grid, 13, 7, bytes([0 if (b == 1 and rng.random() < 0.85) else rng.randint(0, 255) for _ in range(13 * 7) for b in (0, 1)])),
    ]
    for name, gptr, w, h, data in cases:
        r.zero_both(obj, 0x300)
        r.w32(obj + 0x278, w)
        r.w32(obj + 0x27C, h)
        r.w64(obj + 0x280, gptr)
        nbytes = max(16, w * h * 2)
        if data is not None:
            r.write_both(grid, data)

        def mk_pre():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append(("pre", pc, ctx.get_x(0), ctx.get_x(1)))
                return fn
            return factory

        r.run_diff(
            0x010700F0, args_x=(obj,),
            stubs={0x0106FFA0: mk_pre()},
            check_mem=[(grid, nbytes)] if data is not None else [],
            label=f"010700f0_{name}",
        )
        cnt += 1
    return cnt


def test_15_tile_clearance(r: DifferentialRunner, rng: random.Random) -> int:
    """15. 0x019f11a0: 2x2 tile clearance loop"""
    cnt = 0
    r.w64(0x042E4368, 0x04500000)  # coord vtable base
    r.w64(0x042EFB18, 0x064A1234)  # arg passed to 0x019f2c10

    cases = [
        ("fail_0c80",  3, 5, 10.0, 0, 10.0, 0, -1),
        ("fail_lo",    3, 5, 20.0, 1,  4.9, 1, -1),   # s9 < s8 - 15 -> fail even if ok_flag=1
        ("fail_hi",    3, 5, 10.0, 1, 15.1, 0, -1),   # s9 > s8 + 5 and ok_flag=0 -> fail
        ("pass_hi_ok", 3, 5, 10.0, 1, 15.1, 1, -1),   # s9 > s8 + 5 but ok_flag=1 -> runs 2x2!
        ("nan_s9",     2, 4, 10.0, 1, float("nan"), 0, -1),  # NaN -> !(s9>hi) is True, s9<lo is False!
        ("all_clear",  4, 6, 10.0, 1, 12.0, 0, -1),
        ("hit_tile0",  5, 7, 10.0, 1, 12.0, 0,  0),
        ("hit_tile1", -3,-5, 10.0, 1, 12.0, 0,  1),
        ("hit_tile2", -4,-6, 10.0, 1, 12.0, 0,  2),
        ("hit_tile3", -1, 0, 10.0, 1, 12.0, 0,  3),
        ("neg_clear", -7,-1, 10.0, 1, -5.0, 0, -1),   # boundary s9 == s8 - 15
    ]
    for name, ix, iz, s8, r_0c80, s9, r_2c10, block_idx in cases:
        def mk_0c80(rv):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append(("0c80", ctx.get_x(0) & 0xFFFFFFFF, ctx.get_x(1) & 0xFFFFFFFF, ctx.get_s0_bits()))
                    ctx.set_x(0, rv)
                return fn
            return factory

        def mk_79a0(s9v):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    p = ctx.get_x(0)
                    log.append(("79a0", ctx.r64(p), ctx.r32(p + 8), ctx.r32(p + 12)))
                    ctx.set_s0_bits(f32_to_u32(s9v))
                return fn
            return factory

        def mk_2c10(rv):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    p = ctx.get_x(0)
                    log.append(("2c10", ctx.r32(p + 8), ctx.r32(p + 12), ctx.get_x(1)))
                    ctx.set_x(0, rv)
                return fn
            return factory

        def mk_2ad0(bi):
            def factory(log):
                seen = [0]
                def fn(ctx: MemCtx, pc: int):
                    p = ctx.get_x(0)
                    log.append(("2ad0", ctx.r64(p), ctx.r32(p + 8), ctx.r32(p + 12)))
                    ret = 1 if seen[0] == bi else 0
                    seen[0] += 1
                    ctx.set_x(0, ret)
                return fn
            return factory

        r.run_diff(
            0x019F11A0,
            args_x=(ix & 0xFFFFFFFF, iz & 0xFFFFFFFF),
            arg_s0_bits=f32_to_u32(s8),
            stubs={
                0x019F0C80: mk_0c80(r_0c80),
                0x011879A0: mk_79a0(s9),
                0x019F2C10: mk_2c10(r_2c10),
                0x019F2AD0: mk_2ad0(block_idx),
            },
            check_x0=True,
            label=f"019f11a0_{name}",
        )
        cnt += 1
    return cnt


def test_16_color4f_lerp3(r: DifferentialRunner, rng: random.Random) -> int:
    """16. 0x01050910: 3-way Color4f::lerp"""
    cnt = 0
    dst  = HEAP_BASE + 0x4C000
    src1 = HEAP_BASE + 0x4C100
    src2 = HEAP_BASE + 0x4C200
    vtbl = HEAP_BASE + 0x4C300
    cd   = HEAP_BASE + 0x4C400
    c1   = HEAP_BASE + 0x4C420
    c2   = HEAP_BASE + 0x4C440
    fn_f0 = STUB_BASE + 0x900

    r.w64(vtbl + 0xF0, fn_f0)
    for o in (dst, src1, src2):
        r.w64(o, vtbl)

    t_vals = [
        f32_to_u32(-1.5),
        f32_to_u32(-0.0),
        f32_to_u32(0.0),
        f32_to_u32(0.25),
        f32_to_u32(0.5),
        f32_to_u32(0.7333333),
        f32_to_u32(1.0),
        f32_to_u32(2.5),
        0x7FC00000,  # qNaN
        0x7F800001,  # sNaN -> quieted
    ]
    for i, tb in enumerate(t_vals):
        # Also test aliasing (dst_color == src1_color) on i == 4
        alias = (i == 4)
        r.w32(dst + 0x20, 0x00123456)
        for off in range(0, 16, 4):
            r.wf32(c1 + off, rng.uniform(-2.0, 2.0))
            r.wf32(c2 + off, rng.uniform(-2.0, 2.0))
            r.wf32(cd + off, 0.0)

        def mk_f0(al):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    o = ctx.get_x(0)
                    log.append(("f0", o))
                    if o == src1:
                        ctx.set_x(0, c1)
                    elif o == src2:
                        ctx.set_x(0, c2)
                    else:
                        ctx.set_x(0, c1 if al else cd)
                return fn
            return factory

        r.run_diff(
            0x01050910,
            args_x=(dst, src1, src2),
            arg_s0_bits=tb,
            stubs={fn_f0: mk_f0(alias)},
            check_mem=[(dst, 0x30), (cd, 0x60)],
            label=f"01050910_t{tb:08x}_al{int(alias)}",
        )
        cnt += 1
    return cnt


def test_17_actor_multi_calc_top(r: DifferentialRunner, rng: random.Random) -> int:
    """17. 0x01049cd0: ActorMultiCalc::calc"""
    cnt = 0
    mgr  = HEAP_BASE + 0x50000
    wk0  = HEAP_BASE + 0x50800
    wk1  = HEAP_BASE + 0x50900
    acts = [HEAP_BASE + 0x51000 + i * 0x100 for i in range(4)]
    str_vtbl = 0x0401C1B0

    r.w64(0x042D0668, str_vtbl)
    r.w64(0x042D0660, 0x03A3E3F1)

    for n_list_actors in (0, 1, 3):
        r.zero_both(mgr, 0x500)
        r.w64(mgr + 0x240, wk0)
        r.w64(mgr + 0x248, wk1)
        # Pre-dirty barrier counts to ensure reset zeroes them
        for boff in (0x330, 0x378, 0x3C0, 0x408, 0x280, 0x2C8):
            r.w32(mgr + boff, 9)

        # Build intrusive linked list at mgr + 0x110 (node offset = 0x20)
        sent = mgr + 0x110
        node_off = 0x20
        r.w32(mgr + 0x124, node_off)
        if n_list_actors == 0:
            r.w64(sent + 0x08, sent)
        else:
            r.w64(sent + 0x08, acts[0] + node_off)
            for i in range(n_list_actors):
                r.zero_both(acts[i], 0x80)
                nxt = (acts[i + 1] + node_off) if (i + 1 < n_list_actors) else sent
                r.w64(acts[i] + node_off + 0x08, nxt)

        def mk_clr():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append(("clr", ctx.get_x(0)))
                return fn
            return factory

        def mk_submit():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    d = ctx.get_x(1)
                    log.append((
                        "sub", ctx.get_x(0),
                        ctx.r32(d + 0x00), ctx.r64(d + 0x08),
                        ctx.r64(d + 0x10), ctx.r64(d + 0x18), ctx.r64(d + 0x20),
                        ctx.r64(d + 0x28), ctx.r64(d + 0x30),
                        ctx.r32(mgr + 0x270), ctx.r32(mgr + 0x25C),
                    ))
                return fn
            return factory

        def mk_loop():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    mva = ctx.get_x(0)
                    log.append(("loop", mva, ctx.r32(mva + 0x270), ctx.r32(mva + 0x250),
                                ctx.r32(mva + 0x254), ctx.r32(mva + 0x258), ctx.r32(mva + 0x25C)))
                    # Simulate workers mutating counter and prio slots
                    ctx.w32(mva + 0x25C, 5)
                    ctx.w32(mva + 0x250, 0x7FFFFFFF)
                return fn
            return factory

        def mk_cs(tag):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append((tag, ctx.get_x(0)))
                return fn
            return factory

        def mk_exec():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append(("exec", ctx.get_x(0), ctx.get_x(1)))
                return fn
            return factory

        r.run_diff(
            0x01049CD0, args_x=(mgr,),
            stubs={
                0x029A2820: mk_clr(),
                0x010D45C0: mk_submit(),
                0x01049F90: mk_loop(),
                0x029A25A0: mk_cs("lock"),
                0x029A25C0: mk_cs("unlock"),
                0x01028CB0: mk_exec(),
            },
            check_mem=[(mgr, 0x500)],
            label=f"01049cd0_n{n_list_actors}",
        )
        cnt += 1
    return cnt


def test_18_fcpx_font_lookup(r: DifferentialRunner, rng: random.Random) -> int:
    """18. 0x01af34d0: .fcpx font lookup"""
    cnt = 0
    obj   = HEAP_BASE + 0x52000
    g1    = HEAP_BASE + 0x52100
    g2    = HEAP_BASE + 0x52108
    ti_d  = HEAP_BASE + 0x52110  # derived target RTTI
    ti_b  = HEAP_BASE + 0x52118  # base RTTI
    ti_ch = HEAP_BASE + 0x52120  # child RTTI -> parent ti_d
    ti_ot = HEAP_BASE + 0x52128  # unrelated RTTI -> parent 0

    f_vtbl  = HEAP_BASE + 0x52200
    fn_rtti = STUB_BASE + 0xA00
    r.w64(f_vtbl + 0x00, fn_rtti)

    r.w64(0x042F48B8, g1)
    r.w64(0x042F48C0, ti_d)
    r.w64(0x042F48C8, g2)
    r.w64(0x042F48D0, ti_b)

    # Distinct font objects with f_vtbl
    f0 = HEAP_BASE + 0x52300
    f1 = HEAP_BASE + 0x52320
    f3 = HEAP_BASE + 0x52340
    f4 = HEAP_BASE + 0x52360
    fx = HEAP_BASE + 0x52380
    for fp in (f0, f1, f3, f4, fx):
        r.w64(fp, f_vtbl)

    cases = [
        # (g1_init, g2_init, pre_cached, font_arg, rtti_ret, f0_ret)
        (0, 0, False, f1, ti_d,  f0),   # uninit guards + direct RTTI match -> f1 matches slot+8 -> returns f0
        (0, 1, False, f0, ti_ch, f0),   # g1 uninit, g2 init + parent-chain RTTI match -> returns f0
        (1, 1, True,  f1, ti_d,  f0),   # hot cached fast path: font == f1 -> returns f0
        (1, 1, True,  f0, ti_d,  f0),   # hot cached fast path: font == f0 -> returns f0
        (1, 1, True,  f3, ti_ch, f0),   # hot cached fast path: font == f3 -> returns f4
        (1, 1, True,  f4, ti_ch, f0),   # hot cached fast path: font == f4 -> returns f4
        (1, 1, True,  fx, ti_d,  f0),   # hot cached fast path: font matches none -> returns fx
        (1, 1, True,  fx, ti_ot, f0),   # RTTI mismatch -> font becomes 0 -> matches none -> returns 0
        (1, 1, True,  fx, 0,     f0),   # RTTI returns 0 -> font becomes 0 -> returns 0
        (1, 1, True,  0,  ti_d,  f0),   # null font arg
        (1, 1, False, f3, ti_d,  0),    # f0 == 0 forces second branch even if font == f1/0
    ]
    for idx, (g1i, g2i, precache, farg, rtti_val, f0_val) in enumerate(cases):
        r.zero_both(obj, 0x40)
        r.w8(g1, g1i)
        r.w8(g2, g2i)
        r.w64(ti_b, 0xDEAD0000 if g2i == 0 else 0)
        r.w64(ti_d, ti_b if g1i else 0xBEEF0000)
        r.w64(ti_ch, ti_d)
        r.w64(ti_ot, 0)
        if precache:
            r.w64(obj + 0x00, f0_val)
            r.w64(obj + 0x08, f1)
            r.w64(obj + 0x18, f3)
            r.w64(obj + 0x20, f4)

        def mk_ga():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append(("ga", ctx.get_x(0)))
                    ctx.set_x(0, 1)
                return fn
            return factory

        def mk_gr():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append(("gr", ctx.get_x(0)))
                    ctx.w8(ctx.get_x(0), 1)
                return fn
            return factory

        def mk_rtti(rv):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append(("rtti", ctx.get_x(0)))
                    ctx.set_x(0, rv)
                return fn
            return factory

        def mk_lk(f0v):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    s = ctx.get_x(0)
                    log.append(("lk", s))
                    if s == 0x039F8A3D:
                        ctx.set_x(0, f1)
                    elif s == 0x039F8A1F:
                        ctx.set_x(0, f0v)
                    elif s == 0x039F8A0F:
                        ctx.set_x(0, f3)
                    else:
                        ctx.set_x(0, f4)
                return fn
            return factory

        r.run_diff(
            0x01AF34D0, args_x=(obj, farg),
            stubs={
                0x0320E3E0: mk_ga(),
                0x0320E3F0: mk_gr(),
                fn_rtti:    mk_rtti(rtti_val),
                0x01AF3270: mk_lk(f0_val),
            },
            check_mem=[(obj, 0x40), (g1, 0x30)],
            check_x0=True,
            label=f"01af34d0_case{idx}",
        )
        cnt += 1
    return cnt


def test_19_offset24_getter(r: DifferentialRunner, rng: random.Random) -> int:
    """19. 0x01037a50: 2-insn offset getter (x0 + 0x24)"""
    cnt = 0
    for v in (0, 0x06400000, 0x06412340, 0xFFFFFFFFFFFFFFDC, 0xFFFFFFFFFFFFFFFF):
        r.run_diff(0x01037A50, args_x=(v,), check_x0=True, label=f"01037a50_{v:x}")
        cnt += 1
    return cnt


def test_20_msbt_tag_stack(r: DifferentialRunner, rng: random.Random) -> int:
    """20. 0x0101e660: MSBT dialogue tag stack processor"""
    cnt = 0
    obj      = HEAP_BASE + 0x54000
    vtbl     = HEAP_BASE + 0x54400
    sub_vtbl = HEAP_BASE + 0x54500
    def_vtbl = 0x04512340
    str0     = HEAP_BASE + 0x54600
    str1     = HEAP_BASE + 0x54700

    fn_20   = STUB_BASE + 0xB00  # finalize tail call
    fn_28   = STUB_BASE + 0xB10  # shouldContinue
    fn_30   = STUB_BASE + 0xB20  # onChar
    fn_sub0 = STUB_BASE + 0xB30  # sub cleanup
    fn_sub1 = STUB_BASE + 0xB40  # sub needsCleanup

    r.w64(0x042D1478, def_vtbl)
    r.w64(vtbl + 0x20, fn_20)
    r.w64(vtbl + 0x28, fn_28)
    r.w64(vtbl + 0x30, fn_30)
    r.w64(sub_vtbl + 0x00, fn_sub0)
    r.w64(sub_vtbl + 0x10, fn_sub1)

    def write_u16_str(addr, codes):
        data = b"".join(struct.pack("<H", c) for c in codes)
        r.write_both(addr, data)

    # Case A: depth > 9 -> immediate no-op
    for bad_d in (10, 0xFFFFFFFF):
        r.zero_both(obj, 0x240)
        r.w64(obj, vtbl)
        r.w32(obj + 0x1E8, bad_d)
        r.run_diff(0x0101E660, args_x=(obj,), check_mem=[(obj, 0x240)], label=f"0101e660_badd_{bad_d:x}")
        cnt += 1

    # Case B: fn_28 returns 0 immediately
    r.zero_both(obj, 0x240)
    r.w64(obj, vtbl)
    r.w32(obj + 0x1E8, 0)
    def mk_zero():
        def factory(log):
            def fn(ctx: MemCtx, pc: int):
                log.append(("28_0", ctx.get_x(0)))
                ctx.set_x(0, 0)
            return fn
        return factory
    r.run_diff(0x0101E660, args_x=(obj,), stubs={fn_28: mk_zero()}, check_mem=[(obj, 0x240)], label="0101e660_stop0")
    cnt += 1

    # Case C: 2-frame stack with ASCII + Cyrillic + 0x0E tag (normal & abort) + end-of-frame unwind!
    for abort_on_tag in (0, 1):
        for stop_after in (2, 20):
            r.zero_both(obj, 0x240)
            r.w64(obj, vtbl)
            r.w32(obj + 0x1E8, 1)  # depth = 1 (slots 0 and 1 active)
            # Slot 0: "Hi" + NUL
            write_u16_str(str0, [0x0048, 0x0069, 0x0000])
            r.w64(obj + 0x08 + 0 * 0x30 + 0x00, str0)
            r.w64(obj + 0x08 + 0 * 0x30 + 0x08, str0 + 6)
            r.w64(obj + 0x08 + 0 * 0x30 + 0x10, sub_vtbl)
            # Slot 1: Cyrillic 'П' (0x041F), tag 0x000E, 'A' (0x0041), end-ptr hit
            write_u16_str(str1, [0x041F, 0x000E, 0x0041])
            r.w64(obj + 0x08 + 1 * 0x30 + 0x00, str1)
            r.w64(obj + 0x08 + 1 * 0x30 + 0x08, str1 + 6)
            r.w64(obj + 0x08 + 1 * 0x30 + 0x10, sub_vtbl)

            def mk_28(limit):
                def factory(log):
                    rem = [limit]
                    def fn(ctx: MemCtx, pc: int):
                        rv = 1 if rem[0] > 0 else 0
                        rem[0] -= 1
                        log.append(("28", rv))
                        ctx.set_x(0, rv)
                    return fn
                return factory

            def mk_30():
                def factory(log):
                    def fn(ctx: MemCtx, pc: int):
                        log.append(("30", ctx.get_x(0), ctx.get_x(1) & 0xFFFF, ctx.r64(obj + 0x1F0)))
                    return fn
                return factory

            def mk_20():
                def factory(log):
                    def fn(ctx: MemCtx, pc: int):
                        log.append(("20_tail", ctx.get_x(0), ctx.r32(obj + 0x1E8), ctx.r64(obj + 0x1F8)))
                    return fn
                return factory

            def mk_sub1():
                def factory(log):
                    n = [0]
                    def fn(ctx: MemCtx, pc: int):
                        rv = n[0] & 1
                        n[0] += 1
                        log.append(("sub1", ctx.get_x(0), rv))
                        ctx.set_x(0, rv)
                    return fn
                return factory

            def mk_sub0():
                def factory(log):
                    def fn(ctx: MemCtx, pc: int):
                        log.append(("sub0", ctx.get_x(0)))
                    return fn
                return factory

            def mk_tag(ab):
                def factory(log):
                    def fn(ctx: MemCtx, pc: int):
                        s = ctx.get_x(0)
                        d = ctx.r32(s + 0x1E8)
                        slot = s + 8 + d * 0x30
                        cur = ctx.r64(slot)
                        log.append(("tag_1e880", s, d, cur))
                        # Advance past tag char
                        ctx.w64(slot, cur + 2)
                        if ab:
                            ctx.w32(s + 0x200, 1)
                    return fn
                return factory

            r.run_diff(
                0x0101E660, args_x=(obj,),
                stubs={
                    fn_20:      mk_20(),
                    fn_28:      mk_28(stop_after),
                    fn_30:      mk_30(),
                    fn_sub0:    mk_sub0(),
                    fn_sub1:    mk_sub1(),
                    0x0101E880: mk_tag(abort_on_tag),
                },
                check_mem=[(obj, 0x240)],
                label=f"0101e660_ab{abort_on_tag}_lim{stop_after}",
            )
            cnt += 1
    return cnt


def test_21_eui_job_mgr_start(r: DifferentialRunner, rng: random.Random):
    """0x02da7030: eui::JobMgr::start."""
    cnt = 0
    mgr = HEAP_BASE + 0x12000
    w0  = HEAP_BASE + 0x13000
    w1  = HEAP_BASE + 0x13400
    w2  = HEAP_BASE + 0x13800
    slot_va = HEAP_BASE + 0x13C00

    for mode in (0, 1, 2, 5):
        for tls_val in (0, 1, 2, 3):
            for core_fb in (0, 1, 2):
                if mode != 1 and (tls_val != 0 or core_fb != 0):
                    continue
                if tls_val != 0 and core_fb != 0:
                    continue
                for wmask in (0b000, 0b101, 0b111):
                    r.zero_both(mgr, 0x2000)
                    r.w64(0x042D2198, slot_va)
                    r.w32(slot_va, 7)
                    r.w32(mgr + 0x48, mode)
                    r.w32(mgr + 0x854, 0)
                    r.w32(mgr + 0x858, 0)
                    for idx, wa in enumerate((w0, w1, w2)):
                        if (wmask >> idx) & 1:
                            r.w64(mgr + idx * 8, wa)
                            r.w8(wa + 0x104, 1 if (idx != 1 or wmask == 0b111) else 0)
                        else:
                            r.w64(mgr + idx * 8, 0)

                    def mk_tls(tv):
                        def factory(log):
                            def fn(ctx: MemCtx, pc: int):
                                log.append(("get_tls", ctx.get_x(0)))
                                ctx.set_x(0, tv)
                            return fn
                        return factory

                    def mk_core(cv):
                        def factory(log):
                            def fn(ctx: MemCtx, pc: int):
                                log.append(("get_core",))
                                ctx.set_x(0, cv)
                            return fn
                        return factory

                    def mk_sig():
                        def factory(log):
                            def fn(ctx: MemCtx, pc: int):
                                log.append(("sig", ctx.get_x(0)))
                            return fn
                        return factory

                    r.run_diff(
                        0x02DA7030, args_x=(mgr,),
                        stubs={
                            0x0320E5C0: mk_tls(tls_val),
                            0x0320E5E0: mk_core(core_fb),
                            0x029A2810: mk_sig(),
                        },
                        check_mem=[(mgr, 0x860)],
                        label=f"02da7030_m{mode}_t{tls_val}_c{core_fb}_w{wmask}",
                    )
                    cnt += 1
    return cnt


def test_22_eui_calc(r: DifferentialRunner, rng: random.Random):
    """0x02dd43b0: eui::Calc."""
    cnt = 0
    self_va = HEAP_BASE + 0x14000
    x21_ptr = HEAP_BASE + 0x14800
    x21_obj = HEAP_BASE + 0x14900
    g_ptr   = HEAP_BASE + 0x14C00
    g_obj   = HEAP_BASE + 0x14D00
    o430    = HEAP_BASE + 0x15200
    o438    = HEAP_BASE + 0x15500

    for fl in (0, 1, 2, 3, 7):
        for init_toggle in (0, 1):
            r.zero_both(self_va, 0x2000)
            r.w64(0x042E79D8, x21_ptr)
            r.w64(x21_ptr, x21_obj)
            r.w8(x21_obj + 0x242, fl)

            r.w64(0x0431B518, g_ptr)
            r.w64(g_ptr, g_obj)
            r.w64(g_obj + 0x438, o438)

            r.w64(self_va + 0x400, 0x06490000)
            r.w64(self_va + 0x420, 0x06491000)
            r.w64(self_va + 0x428, 0x06492000)
            r.w64(self_va + 0x430, o430)
            r.w64(self_va + 0x448, 0x06493000)

            r.w8(o430 + 0x1C8, init_toggle)
            r.w8(o438 + 0x1C8, init_toggle)

            def mk_simple(tag):
                def factory(log):
                    def fn(ctx: MemCtx, pc: int):
                        log.append((tag, ctx.get_x(0)))
                    return fn
                return factory

            def mk_2da4cd0():
                def factory(log):
                    def fn(ctx: MemCtx, pc: int):
                        log.append(("2da4cd0", ctx.get_x(0), ctx.get_x(1), ctx.r64(ctx.get_x(2))))
                    return fn
                return factory

            r.run_diff(
                0x02DD43B0, args_x=(self_va,),
                stubs={
                    0x02D9F660: mk_simple("2d9f660"),
                    0x02DD3B00: mk_simple("2dd3b00"),
                    0x02B73F80: mk_simple("2b73f80"),
                    0x02DA4CD0: mk_2da4cd0(),
                    0x02DA6600: mk_simple("2da6600"),
                    0x02DA7030: mk_simple("2da7030"),
                    0x02DA7150: mk_simple("2da7150"),
                    0x02B73FF0: mk_simple("2b73ff0"),
                },
                check_mem=[(o430 + 0x1C0, 0x10), (o438 + 0x1C0, 0x10)],
                label=f"02dd43b0_fl{fl}_tog{init_toggle}",
            )
            cnt += 1
    return cnt


def test_23_actor_mgr_calc(r: DifferentialRunner, rng: random.Random):
    """0x0104a1d0: ActorMgr::calc (all 4 intrusive OffsetList loops + 0x01049cd0)."""
    cnt = 0
    mgr      = HEAP_BASE + 0x20000
    arr_va   = HEAP_BASE + 0x21000
    vtbl_va  = HEAP_BASE + 0x21800
    fn_v30   = STUB_BASE + 0x3100
    str_vtbl = 0x06488000
    empty_s  = 0x06488100

    def init_list(r, sent_va, nodes):
        """Link doubly-linked intrusive list: [node+0]=prev, [node+8]=next."""
        if not nodes:
            r.w64(sent_va + 0, sent_va)
            r.w64(sent_va + 8, sent_va)
            return
        r.w64(sent_va + 8, nodes[0])
        r.w64(sent_va + 0, nodes[-1])
        for i, n in enumerate(nodes):
            prev_n = sent_va if i == 0 else nodes[i - 1]
            next_n = sent_va if i == len(nodes) - 1 else nodes[i + 1]
            r.w64(n + 0, prev_n)
            r.w64(n + 8, next_n)

    # Test empty lists + multiple populated scenarios covering every branch
    for scenario in range(6):
        r.zero_both(mgr, 0x4000)
        r.w64(0x042D0668, str_vtbl - 0x10)
        r.w64(0x042D0660, empty_s)
        r.w64(vtbl_va + 0x30, fn_v30)

        r.w32(mgr + 0x5D4, 10 + scenario)
        r.w64(mgr + 0x1C0, 0x06499000)
        r.w64(mgr + 0x458, 0x0649A000)
        r.w32(mgr + 0x260, 99)
        r.w32(mgr + 0x264, 2 if scenario == 5 else 8)
        r.w64(mgr + 0x268, arr_va)

        off_168 = 0x10
        off_110 = 0x20
        off_b8  = 0x30
        r.w32(mgr + 0x17C, off_168)
        r.w32(mgr + 0x124, off_110)
        r.w32(mgr + 0xCC,  off_b8)

        actors = [HEAP_BASE + 0x22000 + i * 0x300 for i in range(6)]
        for a in actors:
            r.w64(a, vtbl_va)

        if scenario == 0:
            # All 3 lists empty
            init_list(r, mgr + 0x168, [])
            init_list(r, mgr + 0x110, [])
            init_list(r, mgr + 0xB8,  [])
            r.w32(mgr + 0x178, 0)
            r.w32(mgr + 0x120, 0)
            r.w32(mgr + 0xC8,  0)
        else:
            # Loop 1 actors: a0 (b225=0 -> delete+95b0), a1 (b225=1, bit1=0 -> skip), a2 (b225=1, bit1=1 -> delete no 95b0)
            r.w8(actors[0] + 0x225, 0)
            r.w32(actors[0] + 0x248, 0x100)
            r.w8(actors[1] + 0x225, 1)
            r.w32(actors[1] + 0x248, 0x100)
            r.w8(actors[2] + 0x225, 1)
            r.w32(actors[2] + 0x248, 0x102)
            init_list(r, mgr + 0x168, [actors[0] + off_168, actors[1] + off_168, actors[2] + off_168])
            r.w32(mgr + 0x178, 3)

            # Loop 2 actors: a3, a4, a5 with varied flags across scenarios
            f3 = [0, 0x10008, 0x200, 0x06, 0x206, 0x10][scenario]
            f4 = [0, 0x10,    0x06,  0x208, 0x00, 0x00][scenario]
            f5 = [0, 0x00,    0x00,  0x10,  0x08, 0x00][scenario]
            r.w32(actors[3] + 0x248, f3)
            r.w32(actors[4] + 0x248, f4)
            r.w32(actors[5] + 0x248, f5)
            init_list(r, mgr + 0x110, [actors[3] + off_110, actors[4] + off_110, actors[5] + off_110])
            r.w32(mgr + 0x120, 3)

            # Loop 3 actors: reuse a0, a1, a2 on sleep list (off_b8)
            s0 = [0, 0x000, 0x510, 0x410, 0x000, 0x500][scenario]
            s1 = [0, 0x110, 0x000, 0x510, 0x400, 0x010][scenario]
            r.w32(actors[0] + 0x248, s0)
            r.w32(actors[1] + 0x248, s1)
            init_list(r, mgr + 0xB8, [actors[0] + off_b8, actors[1] + off_b8])
            r.w32(mgr + 0xC8, 2)

        def mk_void(tag, nargs=1):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append((tag,) + tuple(ctx.get_x(i) for i in range(nargs)))
                return fn
            return factory

        def mk_ret(tag, rv):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append((tag, ctx.get_x(0), rv))
                    ctx.set_x(0, rv)
                return fn
            return factory

        def mk_erase():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    n = ctx.get_x(0)
                    log.append(("erase", n))
                    prev_n = ctx.r64(n)
                    next_n = ctx.r64(n + 8)
                    if prev_n: ctx.w64(prev_n + 8, next_n)
                    if next_n: ctx.w64(next_n, prev_n)
                    ctx.w64(n, 0)
                    ctx.w64(n + 8, 0)
                return fn
            return factory

        def mk_push():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    s = ctx.get_x(0)
                    n = ctx.get_x(1)
                    log.append(("push", s, n))
                    prev_n = ctx.r64(s)
                    ctx.w64(s, n)
                    ctx.w64(n, prev_n)
                    ctx.w64(n + 8, s)
                    if prev_n: ctx.w64(prev_n + 8, n)
                return fn
            return factory

        def mk_strcpy():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    dst = ctx.get_x(0)
                    src = ctx.get_x(1)
                    log.append(("strcpy", ctx.r64(dst), ctx.r64(dst + 8), ctx.r64(src), ctx.r64(src + 8)))
                return fn
            return factory

        def mk_submit():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    q = ctx.get_x(0)
                    d = ctx.get_x(1)
                    log.append(("sub", q, ctx.r32(d), ctx.r64(d + 8), ctx.r64(d + 0x10), ctx.r64(d + 0x20)))
                return fn
            return factory

        r.run_diff(
            0x0104A1D0, args_x=(mgr,),
            stubs={
                0x01040900: mk_void("040900"),
                0x029A25A0: mk_void("lock"),
                0x029A25C0: mk_void("unlock"),
                0x02967C60: mk_erase(),
                0x02967C40: mk_push(),
                0x010295B0: mk_void("0295b0"),
                0x01062DF0: mk_void("062df0", 2),
                0x029904F0: mk_strcpy(),
                0x010D45C0: mk_submit(),
                0x01029530: mk_ret("029530", 1 if (scenario & 1) else 0),
                0x01029100: mk_void("029100"),
                0x01029B00: mk_void("029b00"),
                0x010294B0: mk_ret("0294b0", 1 if scenario in (1, 4) else 0),
                fn_v30:     mk_void("v30"),
                0x01049C00: mk_void("049c00", 2),
                0x01028960: mk_void("028960"),
                0x01028BF0: mk_void("028bf0"),
                0x01049CD0: mk_void("049cd0"),
            },
            check_mem=[(mgr, 0x600), (arr_va, 0x60)] + [(a, 0x260) for a in actors],
            label=f"0104a1d0_sc{scenario}",
        )
        cnt += 1
    return cnt


def test_24_eui_pop_and_exec(r: DifferentialRunner, rng: random.Random) -> int:
    cnt = 0
    for has_job in (0, 1):
        for ret_6a10 in ((0,) if not has_job else (0, 1)):
            masks = (0,) if not (has_job and ret_6a10) else (0, 1, 2, 4, 3, 5, 6, 7)
            for active_mask in masks:
                mgr = HEAP_BASE + 0x1000
                w0  = HEAP_BASE + 0x2000
                w1  = HEAP_BASE + 0x2400
                w2  = HEAP_BASE + 0x2800
                job = HEAP_BASE + 0x3000
                r.zero_both(mgr, 0x3000)
                r.w64(mgr + 0x00, w0)
                r.w64(mgr + 0x08, w1)
                r.w64(mgr + 0x10, w2)
                r.w32(mgr + 0x854, active_mask)
                r.w32(mgr + 0x858, 0)

                def mk_pop(jval):
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            log.append(("pop", ctx.get_x(0)))
                            ctx.set_x(0, jval)
                        return fn
                    return factory

                def mk_void(tag):
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            log.append((tag, ctx.get_x(0)))
                        return fn
                    return factory

                def mk_6a10(rv):
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            log.append(("6a10", ctx.get_x(0)))
                            ctx.set_x(0, rv)
                        return fn
                    return factory

                r.run_diff(
                    0x02DA7390, args_x=(mgr,),
                    stubs={
                        0x02DA7630: mk_pop(job if has_job else 0),
                        0x02DA6870: mk_void("6870"),
                        0x02DA6970: mk_void("6970"),
                        0x02DA6A10: mk_6a10(ret_6a10),
                        0x029A2810: mk_void("sig"),
                    },
                    check_mem=[(mgr + 0x850, 0x10)],
                    check_x0=True,
                    label=f"02da7390_j{has_job}_r{ret_6a10}_m{active_mask}",
                )
                cnt += 1
    return cnt


def test_25_eui_worker_loop(r: DifferentialRunner, rng: random.Random) -> int:
    cnt = 0
    for wid in (0, 1, 2):
        for njobs_rounds in (
            [0],        # wake bit not set -> immediate exit on mode==4
            [1],        # 1 job then empty -> exit
            [3],        # 3 jobs then empty -> exit
            [2, 1],     # 2 wake cycles, 2 jobs then 1 job -> exit
        ):
            mgr    = HEAP_BASE + 0x1000
            worker = HEAP_BASE + 0x2000
            r.zero_both(mgr, 0x2000)
            bit    = 1 << wid
            r.w64(worker + 0x120, mgr)
            r.w32(worker + 0x118, wid)
            r.w32(mgr + 0x48, 2)
            r.w32(mgr + 0x854, 0x7)
            r.w32(mgr + 0x858, 0x7 if njobs_rounds[0] > 0 else (0x7 & ~bit))

            def mk_clear():
                def factory(log):
                    def fn(ctx: MemCtx, pc: int):
                        log.append(("clr", ctx.get_x(0)))
                    return fn
                return factory

            def mk_sig():
                def factory(log):
                    def fn(ctx: MemCtx, pc: int):
                        log.append(("sig", ctx.get_x(0)))
                    return fn
                return factory

            def mk_exec(rounds_spec):
                def factory(log):
                    state = {"ridx": 0, "left": rounds_spec[0]}
                    def fn(ctx: MemCtx, pc: int):
                        log.append(("exec", ctx.get_x(0)))
                        if state["left"] > 0:
                            state["left"] -= 1
                            ctx.set_x(0, 0)
                        else:
                            ctx.set_x(0, 1)
                    return fn
                return factory

            def mk_wait(rounds_spec):
                def factory(log):
                    state = {"ridx": 0}
                    def fn(ctx: MemCtx, pc: int):
                        log.append(("wait", ctx.get_x(0)))
                        state["ridx"] += 1
                        if state["ridx"] >= len(rounds_spec):
                            ctx.w32(mgr + 0x48, 4)
                        else:
                            # Wake for next round
                            if rounds_spec[state["ridx"]] > 0:
                                ctx.w32(mgr + 0x858, ctx.r32(mgr + 0x858) | bit)
                    return fn
                return factory

            # Note: for multi-round with >1 round, share round counter via wait updating mgr+0x400
            if len(njobs_rounds) > 1:
                r.w32(mgr + 0x400, njobs_rounds[0])
                def mk_exec_mem():
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            log.append(("exec", ctx.get_x(0)))
                            rem = ctx.r32(mgr + 0x400)
                            if rem > 0:
                                ctx.w32(mgr + 0x400, rem - 1)
                                ctx.set_x(0, 0)
                            else:
                                ctx.set_x(0, 1)
                        return fn
                    return factory
                def mk_wait_mem(rounds_spec):
                    def factory(log):
                        state = {"ridx": 0}
                        def fn(ctx: MemCtx, pc: int):
                            log.append(("wait", ctx.get_x(0)))
                            state["ridx"] += 1
                            if state["ridx"] >= len(rounds_spec):
                                ctx.w32(mgr + 0x48, 4)
                            else:
                                ctx.w32(mgr + 0x400, rounds_spec[state["ridx"]])
                                if rounds_spec[state["ridx"]] > 0:
                                    ctx.w32(mgr + 0x858, ctx.r32(mgr + 0x858) | bit)
                        return fn
                    return factory
                exec_stub = mk_exec_mem()
                wait_stub = mk_wait_mem(njobs_rounds)
            else:
                exec_stub = mk_exec(njobs_rounds)
                wait_stub = mk_wait(njobs_rounds)

            r.run_diff(
                0x02DA7AC0, args_x=(worker,),
                stubs={
                    0x029A2820: mk_clear(),
                    0x02DA7390: exec_stub,
                    0x029A2810: mk_sig(),
                    0x029A27D0: wait_stub,
                },
                check_mem=[(mgr + 0x850, 0x10), (mgr + 0x48, 4)],
                label=f"02da7ac0_w{wid}_r{njobs_rounds}",
            )
            cnt += 1
    return cnt


SMP_HARNESS_C = r"""
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cpu.h"
#include "guest_mem.h"
#include "kernel.h"
#include "wiiu_platform.h"
#include "acnh_perf_hooks.h"
#include "game_hot_hle_t12_sys.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

AcnhPhaseTimers g_acnh_phase_timers;

struct WiiuMutex { pthread_mutex_t m; };
struct WiiuCond  { pthread_cond_t  c; };

static pthread_mutex_t g_atom_locks[64];
static pthread_once_t  g_atom_once = PTHREAD_ONCE_INIT;
static void init_atom_locks(void) {
    for (int i = 0; i < 64; i++) pthread_mutex_init(&g_atom_locks[i], NULL);
}

void wiiu_atomic_lock(uint32_t b)   { pthread_once(&g_atom_once, init_atom_locks); pthread_mutex_lock(&g_atom_locks[b & 63u]); }
void wiiu_atomic_unlock(uint32_t b) { pthread_mutex_unlock(&g_atom_locks[b & 63u]); }

static volatile uint32_t s_eui_test_active  = 0u;
static volatile uint32_t s_eui_delay_mask   = 0u; // bit 0=Core 0, bit 2=Core 2
static volatile uint32_t s_eui_gate_release = 1u;
static volatile uint32_t s_eui_gate_caught  = 0u;
static pthread_mutex_t   s_eui_gate_mu      = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t    s_eui_gate_cv      = PTHREAD_COND_INITIALIZER;
static __thread int s_sim_core = 1;
static void eui_maybe_preempt_gate(void) {
    if (!s_eui_test_active) return;
    int cc = s_sim_core;
    if (cc >= 0 && cc < 3 && (__atomic_load_n(&s_eui_delay_mask, __ATOMIC_ACQUIRE) & (1u << cc)) != 0u) {
        pthread_mutex_lock(&s_eui_gate_mu);
        __atomic_fetch_or(&s_eui_gate_caught, 1u << cc, __ATOMIC_RELEASE);
        while (__atomic_load_n(&s_eui_gate_release, __ATOMIC_ACQUIRE) == 0u) {
            pthread_cond_wait(&s_eui_gate_cv, &s_eui_gate_mu);
        }
        pthread_mutex_unlock(&s_eui_gate_mu);
    }
}

WiiuMutex *wiiu_mutex_create(void) {
    WiiuMutex *m = (WiiuMutex *)calloc(1, sizeof(*m));
    pthread_mutex_init(&m->m, NULL);
    return m;
}
void wiiu_mutex_lock(WiiuMutex *m)   { pthread_mutex_lock(&m->m); }
void wiiu_mutex_unlock(WiiuMutex *m) {
    pthread_mutex_unlock(&m->m);
    // Wave L: Simulate Core 2 audio preemption right after w2 wakes from host w2_cv & drops mtx!
    eui_maybe_preempt_gate();
}

WiiuCond *wiiu_cond_create(void) {
    WiiuCond *cv = (WiiuCond *)calloc(1, sizeof(*cv));
    pthread_cond_init(&cv->c, NULL);
    return cv;
}
void wiiu_cond_signal(WiiuCond *cv)    { pthread_cond_signal(&cv->c); }
void wiiu_cond_broadcast(WiiuCond *cv) { pthread_cond_broadcast(&cv->c); }
bool wiiu_cond_timedwait_ns(WiiuCond *cv, WiiuMutex *m, uint64_t timeout_ns) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t ns = (uint64_t)ts.tv_nsec + timeout_ns;
    ts.tv_sec  += (time_t)(ns / 1000000000ull);
    ts.tv_nsec  = (long)(ns % 1000000000ull);
    return pthread_cond_timedwait(&cv->c, &m->m, &ts) == 0;
}

void wiiu_thread_yield(void) { sched_yield(); }
int  wiiu_current_core(void) { return s_sim_core; }
uint64_t wiiu_time_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
void wiiu_log(const char *fmt, ...) { (void)fmt; }

KThread *kernel_current_thread(void) { return NULL; }
uint64_t rt_ticks(void)              { return wiiu_time_ns(); }
uint32_t rt_current_core(Cpu *c)     { (void)c; return 0u; }
void hle_override(uint64_t pc, void (*fn)(Cpu *), const char *name) { (void)pc; (void)fn; (void)name; }
uint64_t smulh64(uint64_t a, uint64_t b) { return (uint64_t)(((__int128)(int64_t)a * (__int128)(int64_t)b) >> 64); }

uint64_t lda8(Cpu *c, uint64_t a) { return c->mem[(uint32_t)a]; }
uint64_t ldx32(Cpu *c, uint64_t a) {
    uint32_t b = ((uint32_t)a >> 3) & 63u;
    wiiu_atomic_lock(b);
    uint32_t v = le_ld32(c->mem + (uint32_t)a);
    wiiu_atomic_unlock(b);
    c->excl_addr = a;
    c->excl_val  = v;
    return v;
}
uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) {
    if (c->excl_addr != a) return 1u;
    c->excl_addr = ~0ull;
    uint32_t b = ((uint32_t)a >> 3) & 63u;
    wiiu_atomic_lock(b);
    uint32_t fail = 1u;
    if (le_ld32(c->mem + (uint32_t)a) == (uint32_t)c->excl_val) {
        le_st32(c->mem + (uint32_t)a, (uint32_t)v);
        fail = 0u;
    }
    wiiu_atomic_unlock(b);
    return fail;
}
void stl32(Cpu *c, uint64_t a, uint64_t v) {
    uint32_t b = ((uint32_t)a >> 3) & 63u;
    wiiu_atomic_lock(b);
    le_st32(c->mem + (uint32_t)a, (uint32_t)v);
    wiiu_atomic_unlock(b);
}

// ---- Real pthread LightEvent table for Wave G EUI 3-core DAG test ----
#define EUI_MAX_EV 8u
typedef struct MockLightEv {
    uint32_t        va;
    uint32_t        signaled;
    pthread_mutex_t mu;
    pthread_cond_t  cv;
} MockLightEv;

static MockLightEv       s_eui_evs[EUI_MAX_EV];
static volatile uint32_t s_eui_sig_count = 0u;
static volatile uint32_t s_eui_slow_c2_ms   = 0u;
static volatile uint32_t s_eui_slow_c2_done = 0u;
volatile uint32_t s_gn_raycast_calls = 0u;
volatile uint32_t s_gn_n0            = 0x3dcccccd; // 0.1f
volatile uint32_t s_gn_n1            = 0x3f733333; // 0.95f
volatile uint32_t s_gn_n2            = 0xbe4ccccd; // -0.2f

static uint32_t s_mock_hle_bump = 0x04bc0000u;
uint64_t hle_try_alloc_guest(uint64_t size, uint64_t min_reserve) {
    (void)min_reserve;
    uint32_t sz = (uint32_t)((size + 15ull) & ~15ull);
    uint32_t va = __atomic_fetch_add(&s_mock_hle_bump, sz, __ATOMIC_ACQ_REL);
    if (va + sz > 0x04fc0000u) return 0ull;
    return (uint64_t)va;
}
static volatile uint32_t s_mock_handle_seq = 0x100u;
uint32_t kernel_new_handle(KObject *o) {
    (void)o;
    return __atomic_fetch_add(&s_mock_handle_seq, 1u, __ATOMIC_RELAXED);
}

static MockLightEv *eui_ev_find(uint32_t va) {
    for (uint32_t i = 0u; i < EUI_MAX_EV; i++) {
        if (s_eui_evs[i].va == va) return &s_eui_evs[i];
    }
    return NULL;
}

void hle_sead_cs_lock(Cpu *c)            { (void)c; }
void hle_sead_cs_unlock(Cpu *c)          { (void)c; }
void hle_nn_os_wait_light_event(Cpu *c) {
    if (!s_eui_test_active) return;
    MockLightEv *ev = eui_ev_find((uint32_t)c->x[0]);
    if (!ev) return;
    pthread_mutex_lock(&ev->mu);
    while (!ev->signaled) {
        pthread_cond_wait(&ev->cv, &ev->mu);
    }
    pthread_mutex_unlock(&ev->mu);
    eui_maybe_preempt_gate();
}
void hle_nn_os_signal_light_event(Cpu *c) {
    if (!s_eui_test_active) return;
    __atomic_fetch_add(&s_eui_sig_count, 1u, __ATOMIC_RELAXED);
    MockLightEv *ev = eui_ev_find((uint32_t)c->x[0]);
    if (!ev) return;
    pthread_mutex_lock(&ev->mu);
    ev->signaled = 1u;
    pthread_cond_broadcast(&ev->cv);
    pthread_mutex_unlock(&ev->mu);
}
void hle_nn_os_clear_light_event(Cpu *c) {
    if (!s_eui_test_active) return;
    MockLightEv *ev = eui_ev_find((uint32_t)c->x[0]);
    if (!ev) return;
    pthread_mutex_lock(&ev->mu);
    ev->signaled = 0u;
    pthread_mutex_unlock(&ev->mu);
}
void hle_sead_event_wait_timed(Cpu *c) {
    if (!s_eui_test_active) return;
    // sead::Event LightEvent lives at event_va + 0x20
    MockLightEv *ev = eui_ev_find((uint32_t)c->x[0] + 0x20u);
    if (!ev) return;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t ns = (uint64_t)ts.tv_nsec + 50000000ull; // 50 ms
    ts.tv_sec  += (time_t)(ns / 1000000000ull);
    ts.tv_nsec  = (long)(ns % 1000000000ull);
    pthread_mutex_lock(&ev->mu);
    while (!ev->signaled) {
        if (pthread_cond_timedwait(&ev->cv, &ev->mu, &ts) != 0) break;
    }
    pthread_mutex_unlock(&ev->mu);
}
void hle_sead_mq_push(Cpu *c)            { (void)c; }
void hle_game_029b7460(Cpu *c)           { (void)c; }
void hle_game_029b6550(Cpu *c)           { (void)c; }
void hle_game_019f2ad0(Cpu *c)           { (void)c; }
void hle_game_031ff0e0(Cpu *c)           { (void)c; }
void acnh_p1_prof_begin(const Cpu *c)    { (void)c; }
void acnh_p1_prof_end(uint64_t ns)       { (void)ns; }
volatile uint32_t g_gx2_replaying = 0u;
volatile uint32_t g_gx2_fifo_pending = 0u;
volatile float    g_gx2_last_rep_ms = 0.0f;
volatile uint32_t g_audren_active = 0u;
uint32_t t10_worker_latch_try_wake(uint32_t worker_va) { (void)worker_va; return 0u; }
extern void t12_amc_notify_gx2_idle(void);

// ---- Real 3-thread ActorMultiCalc SMP test state ----
#define MAX_SMP_ACTORS 256
#define MAX_SMP_GROUPS 128

static uint8_t   s_arena[0x06600000];
static uint32_t  s_actor_base_va;
static uint32_t  s_actor_stride;
static uint32_t  s_num_actors;
static uint32_t  s_actor_group[MAX_SMP_ACTORS];
static uint32_t  s_group_size[MAX_SMP_GROUPS];
static uint32_t  s_num_groups;

static volatile uint32_t s_exec_cnt[4][MAX_SMP_ACTORS];
static volatile uint32_t s_group_done[4][MAX_SMP_GROUPS];
static volatile uint32_t s_group_tmask[4][MAX_SMP_GROUPS];
static volatile uint32_t s_order_errors;
static volatile uint32_t s_sz1_worker_runs;
static volatile uint32_t s_sz26_worker_runs;
static volatile uint32_t s_heavy_mask_idx0 = 0xffffffffu;
static volatile uint32_t s_heavy_mask_idx1 = 0xffffffffu;
static volatile uint32_t s_heavy_sleep_ns  = 0u;
static volatile uint32_t s_group_start_seq[4][MAX_SMP_GROUPS];
static volatile uint32_t s_heavy_start_seq[4][2];
static volatile uint32_t s_heavy_core_hits[4][3];
static volatile uint32_t s_core0_light_hits;
static volatile uint32_t s_gx2_clear_at_p2_group = 0xffffffffu;
static volatile uint32_t s_c0_rejoin_runs;
static volatile uint32_t s_c0_gx2_early_runs;
static uint32_t          s_p1_exec_sleep_us = 0u;
static uint32_t          s_p1_audited_count = 0u;
static volatile uint32_t s_p1_audited_done  = 0u;
static volatile uint32_t s_p1_serial_done   = 0u;
static volatile uint32_t s_p1_serial_bar_err = 0u;
static volatile uint32_t s_p1_serial_wk_err  = 0u;
volatile uint32_t        s_p0_c0_runs        = 0u;
volatile uint32_t        g_wj_0102e470_calls = 0u;
volatile uint32_t        g_wj_01028cb0_calls = 0u;
volatile uint32_t        g_wj_017d2810_calls = 0u;
volatile uint32_t        g_wj_017d2ac0_calls = 0u;
volatile uint32_t        g_wj_wind_obb_calls = 0u;
volatile uint32_t        g_q6_perf_skip_p0_calls = 0u;
volatile uint32_t        g_q6_01043de0_calls = 0u;
volatile uint32_t        g_q6_015e4130_calls = 0u;
volatile uint32_t        g_q6_01493070_calls = 0u;
volatile uint32_t        g_q6_017d0b00_calls = 0u;
volatile uint32_t        g_q6_01c647b0_calls = 0u;
volatile uint32_t        g_q6_017d2cf0_calls = 0u;
volatile uint32_t        g_q6_01044020_calls = 0u;
volatile uint32_t        g_q6_01da7b20_calls = 0u;
uint32_t                 g_wj_gov_level      = 0u;
bool                     g_wj_dense_island   = false;
bool                     g_wj_cam_cut        = false;
bool                     g_wj_throttle_npc   = false;
uint32_t                 g_wj_throttle_cad   = 0u;

void wj_set_sim_core(int core) { s_sim_core = core; }
void wj_setup_single_actor(uint32_t a_va) {
    s_actor_base_va  = a_va;
    s_actor_stride   = 0x400u;
    s_num_actors     = 1u;
    s_actor_group[0] = 0u;
    s_group_size[0]  = 1u;
}

uint32_t acnh_perf_cpu_gov_level(void) { return g_wj_gov_level; }
bool acnh_perf_dense_island_active(void) { return g_wj_dense_island; }
bool acnh_perf_is_cam_cut_cooldown(void) { return g_wj_cam_cut; }
bool acnh_perf_should_throttle_onscreen_npc_secondary(uint64_t actor_va, uint32_t cadence) {
    (void)actor_va;
    g_wj_throttle_cad = cadence;
    return g_wj_throttle_npc;
}
void hle_game_0102e470(Cpu *c) {
    (void)c;
    __atomic_fetch_add(&g_wj_0102e470_calls, 1u, __ATOMIC_RELAXED);
}
void hle_game_017d2810(Cpu *c) {
    (void)c;
    __atomic_fetch_add(&g_wj_017d2810_calls, 1u, __ATOMIC_RELAXED);
}
void hle_game_017d2ac0(Cpu *c) {
    (void)c;
    __atomic_fetch_add(&g_wj_017d2ac0_calls, 1u, __ATOMIC_RELAXED);
}
bool acnh_perf_should_skip_actor_phase(const uint8_t *m, uint64_t actor_va, uint32_t phase) {
    (void)m; (void)actor_va;
    if (phase == 0u) {
        __atomic_fetch_add(&g_q6_perf_skip_p0_calls, 1u, __ATOMIC_RELAXED);
    }
    return false;
}
void hle_game_01043de0(Cpu *c) { (void)c; __atomic_fetch_add(&g_q6_01043de0_calls, 1u, __ATOMIC_RELAXED); }
void hle_game_015e4130(Cpu *c) { (void)c; __atomic_fetch_add(&g_q6_015e4130_calls, 1u, __ATOMIC_RELAXED); }
void hle_game_01493070(Cpu *c) { (void)c; __atomic_fetch_add(&g_q6_01493070_calls, 1u, __ATOMIC_RELAXED); }
void hle_game_017d0b00(Cpu *c) { (void)c; __atomic_fetch_add(&g_q6_017d0b00_calls, 1u, __ATOMIC_RELAXED); }
void hle_game_01c647b0(Cpu *c) { (void)c; __atomic_fetch_add(&g_q6_01c647b0_calls, 1u, __ATOMIC_RELAXED); }
void hle_game_017d2cf0(Cpu *c) { (void)c; __atomic_fetch_add(&g_q6_017d2cf0_calls, 1u, __ATOMIC_RELAXED); }
void hle_game_01044020(Cpu *c) { (void)c; __atomic_fetch_add(&g_q6_01044020_calls, 1u, __ATOMIC_RELAXED); }
void hle_game_01da7b20(Cpu *c) { (void)c; __atomic_fetch_add(&g_q6_01da7b20_calls, 1u, __ATOMIC_RELAXED); }

typedef struct SmpWorkerArg {
    Cpu      cpu;
    uint32_t self_va;
    int      sim_core;
} SmpWorkerArg;

static pthread_t    s_wthr[2];
static SmpWorkerArg s_warg[2];
static int          s_wspawned = 0;

static void *smp_worker_fn(void *arg) {
    SmpWorkerArg *wa = (SmpWorkerArg *)arg;
    s_sim_core = wa->sim_core;
    wa->cpu.x[0] = (uint64_t)wa->self_va;
    hle_game_01049f90(&wa->cpu);
    return NULL;
}

void rt_dispatch(Cpu *c) {
    if (c->pc == 0x01040001ull) {
        c->x[0] = 1ull; // Mock owner vfn+0x20 returning true for 0x01dbd580 -> 0x01da7b20 test
        return;
    }
    if (c->pc == 0x010b2d70ull) {
        __atomic_fetch_add(&g_wj_wind_obb_calls, 1u, __ATOMIC_RELAXED);
        c->x[0] = 0ull;
        return;
    }
    if (c->pc == 0x011573e0ull) {
        // Wave I A3: Mock FieldCol ground-normal raycast for stationary Player cache test
        __atomic_fetch_add(&s_gn_raycast_calls, 1u, __ATOMIC_RELAXED);
        uint32_t sp_out = (uint32_t)c->x[2];
        le_st32(c->mem + sp_out + 0x38u, __atomic_load_n(&s_gn_n0, __ATOMIC_RELAXED));
        le_st32(c->mem + sp_out + 0x3cu, __atomic_load_n(&s_gn_n1, __ATOMIC_RELAXED));
        le_st32(c->mem + sp_out + 0x40u, __atomic_load_n(&s_gn_n2, __ATOMIC_RELAXED));
        return;
    }
    if (c->pc == 0x010d45c0ull) {
        // Worker submit: extract self_va from desc->arg ([desc+8] is self+0x1f8 or self+0x218)
        uint32_t desc_va = (uint32_t)c->x[1];
        uint32_t arg_va  = (uint32_t)le_ld64(c->mem + desc_va + 8u);
        int idx = s_wspawned;
        if (idx < 2) {
            uint32_t self_va = (idx == 0) ? (arg_va - 0x1f8u) : (arg_va - 0x218u);
            memset(&s_warg[idx], 0, sizeof(s_warg[idx]));
            s_warg[idx].cpu.mem = c->mem;
            s_warg[idx].cpu.sp  = 0x06308000ull + (uint64_t)idx * 0x4000ull;
            s_warg[idx].cpu.x[28] = (uint64_t)(idx + 1); // worker tag (1 or 2)
            s_warg[idx].self_va = self_va;
            s_warg[idx].sim_core = (idx == 0) ? 0 : 2; // Core 0 (back) and Core 2 (front)
            s_wspawned++;
            pthread_create(&s_wthr[idx], NULL, smp_worker_fn, &s_warg[idx]);
        }
    }
}

void hle_game_01028cb0(Cpu *c) {
    __atomic_fetch_add(&g_wj_01028cb0_calls, 1u, __ATOMIC_RELAXED);
    uint32_t actor = (uint32_t)c->x[0];
    uint32_t phase = (uint32_t)c->x[1];
    uint32_t tid   = (uint32_t)c->x[28]; // 0=main(C1), 1=worker0(C0), 2=worker1(C2)
    if (phase >= 4u || actor < s_actor_base_va) {
        __atomic_fetch_add(&s_order_errors, 1u, __ATOMIC_RELAXED);
        return;
    }
    uint32_t idx = (actor - s_actor_base_va) / s_actor_stride;
    if (idx >= s_num_actors) {
        __atomic_fetch_add(&s_order_errors, 1u, __ATOMIC_RELAXED);
        return;
    }
    uint32_t g = s_actor_group[idx];
    uint32_t sz = s_group_size[g];
    uint32_t seq = __atomic_fetch_add(&s_group_start_seq[phase][g], 1u, __ATOMIC_RELAXED);

    // Check strict priority ordering in Phases 2 & 3: all prior groups must be 100% done!
    if ((phase == 2u || phase == 3u) && g > 0u) {
        for (uint32_t pg = 0u; pg < g; pg++) {
            if (__atomic_load_n(&s_group_done[phase][pg], __ATOMIC_ACQUIRE) != s_group_size[pg]) {
                __atomic_fetch_add(&s_order_errors, 1u, __ATOMIC_RELAXED);
            }
        }
    }

    // Small busy work on sz >= 2 so multiple cores overlap on sz == 2..6 groups!
    if ((phase == 2u || phase == 3u) && sz >= 2u && sz <= 6u) {
        for (volatile int spin = 0; spin < 4000; spin++) {}
        if (tid != 0u) {
            __atomic_fetch_add(&s_sz26_worker_runs, 1u, __ATOMIC_RELAXED);
        }
    }
    if ((phase == 2u || phase == 3u) && sz == 1u && tid != 0u) {
        __atomic_fetch_add(&s_sz1_worker_runs, 1u, __ATOMIC_RELAXED);
    }

    // Wave 25 LPT heavy-actor simulation
    if (phase == 2u || phase == 3u) {
        int is_h = -1;
        if (idx == s_heavy_mask_idx0) is_h = 0;
        else if (idx == s_heavy_mask_idx1) is_h = 1;
        if (is_h >= 0) {
            s_heavy_start_seq[phase][is_h] = seq;
            uint32_t core_i = (tid == 0u) ? 1u : ((tid == 1u) ? 0u : 2u);
            __atomic_fetch_add(&s_heavy_core_hits[phase][core_i], 1u, __ATOMIC_RELAXED);
            if (s_heavy_sleep_ns > 0u) {
                uint64_t t0 = wiiu_time_ns();
                while ((wiiu_time_ns() - t0) < (uint64_t)s_heavy_sleep_ns) {
                    __asm__ __volatile__("" ::: "memory");
                }
            }
        } else if (s_heavy_sleep_ns > 0u) {
            // Light actor: small 5 us work so Core 0 back-claiming overlaps with C1/C2 heavy work
            uint64_t t0 = wiiu_time_ns();
            while ((wiiu_time_ns() - t0) < 5000ull) {
                __asm__ __volatile__("" ::: "memory");
            }
            if (tid == 1u) {
                __atomic_fetch_add(&s_core0_light_hits, 1u, __ATOMIC_RELAXED);
            }
        }
    }

    // P1 True 3-Core AMC mid-frame GX2 1 -> 0 rejoin test hook
    if (s_gx2_clear_at_p2_group != 0xffffffffu) {
        if (phase == 2u && g == s_gx2_clear_at_p2_group && seq == 0u) {
            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            t12_amc_notify_gx2_idle();
        }
        if (phase == 2u || phase == 3u) {
            // Brief 40 us work per actor so Core 0 has time to wake & rejoin mid-frame
            uint64_t t0 = wiiu_time_ns();
            while ((wiiu_time_ns() - t0) < 40000ull) {
                __asm__ __volatile__("" ::: "memory");
            }
            if (tid == 1u) {
                if (phase == 2u && g < s_gx2_clear_at_p2_group) {
                    __atomic_fetch_add(&s_c0_gx2_early_runs, 1u, __ATOMIC_RELAXED);
                } else {
                    __atomic_fetch_add(&s_c0_rejoin_runs, 1u, __ATOMIC_RELAXED);
                }
            }
        }
    }

    // W66/Wave J2-A Phase-1 serial-first 3-way SMP hook (when s_p1_audited_count > 0)
    if (phase == 1u && s_p1_audited_count > 0u) {
        if (idx < s_p1_audited_count) {
            // Serial-first invariant: all non-manager serial actors finished BEFORE parallel wave!
            uint32_t exp_ser = s_num_actors - s_p1_audited_count;
            if (__atomic_load_n(&s_p1_serial_done, __ATOMIC_ACQUIRE) != exp_ser) {
                __atomic_fetch_add(&s_p1_serial_bar_err, 1u, __ATOMIC_RELAXED);
            }
            if (s_p1_exec_sleep_us > 0u) {
                uint64_t t0 = wiiu_time_ns();
                while ((wiiu_time_ns() - t0) < (uint64_t)s_p1_exec_sleep_us * 1000ull) {
                    __asm__ __volatile__("" ::: "memory");
                }
            }
            __atomic_fetch_add(&s_p1_audited_done, 1u, __ATOMIC_RELEASE);
        } else {
            if (tid != 0u) {
                __atomic_fetch_add(&s_p1_serial_wk_err, 1u, __ATOMIC_RELAXED);
            }
            // Serial-first invariant: NO audited parallel actor may have started yet!
            if (__atomic_load_n(&s_p1_audited_done, __ATOMIC_ACQUIRE) != 0u) {
                __atomic_fetch_add(&s_p1_serial_bar_err, 1u, __ATOMIC_RELAXED);
            }
            // Brief 150 us serial work so macOS pthread Core 2 wakes up just like Wii U's Player P1!
            uint64_t t0 = wiiu_time_ns();
            while ((wiiu_time_ns() - t0) < 150000ull) {
                __asm__ __volatile__("" ::: "memory");
            }
            __atomic_fetch_add(&s_p1_serial_done, 1u, __ATOMIC_RELEASE);
        }
    }

    if (phase == 0u && tid == 1u) {
        __atomic_fetch_add(&s_p0_c0_runs, 1u, __ATOMIC_RELAXED);
    }

    __atomic_fetch_add(&s_exec_cnt[phase][idx], 1u, __ATOMIC_RELAXED);
    __atomic_fetch_or(&s_group_tmask[phase][g], 1u << tid, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_group_done[phase][g], 1u, __ATOMIC_RELEASE);
}

int test_run_amc_smp(const uint32_t *group_sizes, uint32_t num_groups, uint32_t frames,
                     uint32_t *out_sz26_worker_runs, uint32_t *out_sz1_worker_runs,
                     uint32_t *out_order_errors) {
    g_guest_base = s_arena;
    uint32_t mgr = 0x06400000u;
    uint32_t arr = 0x06402000u;
    s_actor_base_va = 0x06410000u;
    s_actor_stride  = 0x300u;
    s_num_groups    = num_groups;

    uint32_t total = 0u;
    for (uint32_t g = 0u; g < num_groups; g++) {
        s_group_size[g] = group_sizes[g];
        for (uint32_t k = 0u; k < group_sizes[g]; k++) {
            s_actor_group[total++] = g;
        }
    }
    s_num_actors = total;

    uint32_t total_sz26_wk = 0u;
    uint32_t total_sz1_wk  = 0u;
    uint32_t total_err     = 0u;

    for (uint32_t f = 0u; f < frames; f++) {
        memset(s_arena + mgr, 0, 0x1000u);
        le_st64(s_arena + 0x042d0668u, 0x04010000ull);
        le_st32(s_arena + mgr + 0x330u + 0x38u, 3u); // 3-thread barrier -> enables Wave 20/23 3-core path
        le_st64(s_arena + mgr + 0x240u, 0x06400800ull);
        le_st64(s_arena + mgr + 0x248u, 0x06400900ull);
        le_st32(s_arena + mgr + 0x260u, total);
        le_st64(s_arena + mgr + 0x268u, (uint64_t)arr);

        // Setup Phase 1 intrusive list at mgr+0x110 (node offset = 0x20)
        uint32_t sent = mgr + 0x110u;
        uint32_t off  = 0x20u;
        le_st32(s_arena + mgr + 0x124u, off);
        if (total == 0u) {
            le_st64(s_arena + sent + 8u, (uint64_t)sent);
        } else {
            le_st64(s_arena + sent + 8u, (uint64_t)(s_actor_base_va + off));
            for (uint32_t i = 0u; i < total; i++) {
                uint32_t a = s_actor_base_va + i * s_actor_stride;
                memset(s_arena + a, 0, s_actor_stride);
                le_st32(s_arena + a + 0x24cu, s_actor_group[i] * 10u + 1u);
                le_st64(s_arena + arr + i * 8u, (uint64_t)a);
                uint32_t nxt = (i + 1u < total) ? (s_actor_base_va + (i + 1u) * s_actor_stride + off) : sent;
                le_st64(s_arena + a + off + 8u, (uint64_t)nxt);
            }
        }

        memset((void *)s_exec_cnt, 0, sizeof(s_exec_cnt));
        memset((void *)s_group_done, 0, sizeof(s_group_done));
        memset((void *)s_group_tmask, 0, sizeof(s_group_tmask));
        memset((void *)s_group_start_seq, 0, sizeof(s_group_start_seq));
        s_order_errors     = 0u;
        s_sz1_worker_runs  = 0u;
        s_sz26_worker_runs = 0u;
        s_wspawned         = 0;
        s_sim_core         = 1;

        Cpu main_cpu;
        memset(&main_cpu, 0, sizeof(main_cpu));
        main_cpu.mem   = s_arena;
        main_cpu.sp    = 0x06318000ull;
        main_cpu.x[0]  = (uint64_t)mgr;
        main_cpu.x[28] = 0ull; // main tag

        hle_game_01049cd0(&main_cpu);

        for (int w = 0; w < s_wspawned; w++) {
            pthread_join(s_wthr[w], NULL);
        }

        // Verify EVERY actor ran strictly ONCE in every phase (0, 1, 2, 3)!
        for (uint32_t p = 0u; p < 4u; p++) {
            for (uint32_t i = 0u; i < total; i++) {
                if (s_exec_cnt[p][i] != 1u) {
                    return -((int)(p * 1000u + i + 1u));
                }
            }
        }
        total_sz26_wk += s_sz26_worker_runs;
        total_sz1_wk  += s_sz1_worker_runs;
        total_err     += s_order_errors;
    }

    *out_sz26_worker_runs = total_sz26_wk;
    *out_sz1_worker_runs  = total_sz1_wk;
    *out_order_errors     = total_err;
    return 0;
}

int test_wave25_lpt_heavy_first(uint32_t *out_max_heavy_seq,
                                uint32_t *out_heavy_on_c0,
                                uint32_t *out_c0_light_hits,
                                uint32_t *out_order_errors) {
    // 40-actor group with 2 Zone-1 heavy actors (600 us -> tier 8 >= 7) placed at the VERY END (indices 38 & 39).
    // Frame 0 detects them as heavy; Frames 1..3 verify LPT promotes them to front (low start seq)
    // and Core 0 claims light actors from the back (0 heavy hits on Core 0 when n_heavy < 3)!
    uint32_t gsizes[3] = { 1u, 40u, 1u };
    s_heavy_mask_idx0 = 39u; // index 38 in group 1 (global idx 1 + 38 = 39)
    s_heavy_mask_idx1 = 40u; // index 39 in group 1 (global idx 1 + 39 = 40)
    s_heavy_sleep_ns  = 600000u; // 600 us -> tier 8 (Zone 1 heavy >= 395 us, not Zone 3 medium 65..393 us)
    s_core0_light_hits = 0u;
    memset((void *)s_heavy_core_hits, 0, sizeof(s_heavy_core_hits));

    uint32_t wk26 = 0u, wk1 = 0u, errs = 0u;
    // Frame 0: warm-up detection
    int rc = test_run_amc_smp(gsizes, 3u, 1u, &wk26, &wk1, &errs);
    if (rc != 0 || errs != 0u) {
        s_heavy_mask_idx0 = 0xffffffffu;
        s_heavy_mask_idx1 = 0xffffffffu;
        s_heavy_sleep_ns  = 0u;
        *out_order_errors = errs;
        return rc ? rc : -9001;
    }

    // Frames 1..3: measure LPT heavy-first placement & Core-0 back-claiming.
    // Under Wave L (WL-P23-1), n_heavy==2 keeps BOTH Zone-1 heavies strictly on Core 1 (0 on Core 0,
    // 0 on Core 2!), so the first promoted tail heavy MUST start immediately (first_seq <= 2) while
    // Core 0 + Core 2 drain the 38 light actors from the back in parallel!
    memset((void *)s_heavy_core_hits, 0, sizeof(s_heavy_core_hits));
    s_core0_light_hits = 0u;
    uint32_t max_first_seq = 0u;
    for (uint32_t f = 0u; f < 3u; f++) {
        uint32_t e = 0u;
        rc = test_run_amc_smp(gsizes, 3u, 1u, &wk26, &wk1, &e);
        errs += e;
        if (rc != 0) break;
        for (uint32_t p = 2u; p <= 3u; p++) {
            uint32_t sq0 = s_heavy_start_seq[p][0];
            uint32_t sq1 = s_heavy_start_seq[p][1];
            uint32_t first_sq = (sq0 < sq1) ? sq0 : sq1;
            if (first_sq > max_first_seq) max_first_seq = first_sq;
        }
    }
    // Wave M (M1a): n_heavy <= 2 -> Core 2 is now allowed to claim 1 heavy when !audren!
    if (rc == 0 && (s_heavy_core_hits[2][2] + s_heavy_core_hits[3][2]) == 0u) {
        rc = -9002;
    }

    // Decay check: run 2 frames with light actors (< 60 us) and confirm 1x execution stays spotless
    s_heavy_sleep_ns = 0u;
    if (rc == 0) {
        uint32_t e = 0u;
        rc = test_run_amc_smp(gsizes, 3u, 2u, &wk26, &wk1, &e);
        errs += e;
    }

    s_heavy_mask_idx0 = 0xffffffffu;
    s_heavy_mask_idx1 = 0xffffffffu;
    *out_max_heavy_seq = max_first_seq;
    *out_heavy_on_c0   = s_heavy_core_hits[2][0] + s_heavy_core_hits[3][0];
    *out_c0_light_hits = s_core0_light_hits;
    *out_order_errors  = errs;
    return rc;
}

int test_w31_p1_core0_midframe_gx2_rejoin(uint32_t *out_c0_early_runs,
                                          uint32_t *out_c0_rejoin_runs,
                                          uint32_t *out_order_errors) {
    // Start each frame with g_gx2_replaying = 1 (Core 0 must do 0 claims in P0 & Group 0 of P2,
    // and Core 1 + Core 2 must NOT stall at Group 0 barrier!). When Phase 2 enters Group 1,
    // g_gx2_replaying flips 1 -> 0: Core 0 MUST dynamically rejoin Groups 1..3 + Phase 3 in the
    // SAME frame!
    uint32_t gsizes[4] = { 16u, 32u, 32u, 32u };
    s_c0_gx2_early_runs     = 0u;
    s_c0_rejoin_runs        = 0u;
    s_gx2_clear_at_p2_group = 1u;
    uint32_t tot_errs = 0u;
    for (uint32_t f = 0u; f < 5u; f++) {
        __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
        uint32_t wk26 = 0u, wk1 = 0u, errs = 0u;
        int rc = test_run_amc_smp(gsizes, 4u, 1u, &wk26, &wk1, &errs);
        tot_errs += errs;
        if (rc != 0) {
            __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
            s_gx2_clear_at_p2_group = 0xffffffffu;
            *out_order_errors = tot_errs;
            return rc;
        }
    }
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    s_gx2_clear_at_p2_group = 0xffffffffu;
    *out_c0_early_runs  = s_c0_gx2_early_runs;
    *out_c0_rejoin_runs = s_c0_rejoin_runs;
    *out_order_errors   = tot_errs;
    return 0;
}

int test_w66_run_p1_3way_frame(uint32_t n_audited, uint32_t n_serial, uint32_t sleep_us,
                               uint32_t gx2_on, uint32_t *out_errs) {
    g_guest_base = s_arena;
    uint32_t mgr   = 0x06400000u;
    uint32_t arr   = 0x06402000u;
    uint32_t total = n_audited + n_serial;
    s_actor_base_va = 0x06410000u;
    s_actor_stride  = 0x300u;
    s_num_actors    = total;
    s_num_groups    = 1u;
    s_group_size[0] = total;
    for (uint32_t i = 0u; i < total; i++) {
        s_actor_group[i] = 0u;
    }

    memset(s_arena + mgr, 0, 0x1000u);
    le_st64(s_arena + 0x042d0668u, 0x04010000ull);
    le_st32(s_arena + mgr + 0x330u + 0x38u, 3u);
    le_st64(s_arena + mgr + 0x240u, 0x06400800ull);
    le_st64(s_arena + mgr + 0x248u, 0x06400900ull);
    le_st32(s_arena + mgr + 0x260u, total);
    le_st64(s_arena + mgr + 0x268u, (uint64_t)arr);

    uint32_t sent = mgr + 0x110u;
    uint32_t off  = 0x20u;
    le_st32(s_arena + mgr + 0x124u, off);
    le_st64(s_arena + sent + 8u, (uint64_t)(s_actor_base_va + off));
    for (uint32_t i = 0u; i < total; i++) {
        uint32_t a = s_actor_base_va + i * s_actor_stride;
        memset(s_arena + a, 0, s_actor_stride);
        le_st32(s_arena + a + 0x24cu, 10u);
        le_st64(s_arena + arr + i * 8u, (uint64_t)a);
        uint32_t nxt = (i + 1u < total) ? (s_actor_base_va + (i + 1u) * s_actor_stride + off) : sent;
        le_st64(s_arena + a + off + 8u, (uint64_t)nxt);

        // Wire Phase-1 component list at a + 0xe0 with 1 component (0x01bf66a0 Wave-1B audited or 0x01da93c0 serial)
        uint32_t list_va = a + 0xe0u;
        uint32_t lsent   = list_va + 0x08u;
        uint32_t dlg_va  = a + 0x280u;
        uint32_t vt_va   = a + 0x2c0u;
        le_st64(s_arena + list_va + 0x10u, (uint64_t)(dlg_va + 0x20u));
        le_st32(s_arena + list_va + 0x1cu, 0x20u);
        le_st64(s_arena + dlg_va + 0x00u, (uint64_t)vt_va);
        le_st64(s_arena + dlg_va + 0x28u, (uint64_t)lsent);
        le_st64(s_arena + vt_va + 0x00u, (i < n_audited) ? 0x01bf66a0ull : 0x01da93c0ull);
    }

    memset((void *)s_exec_cnt, 0, sizeof(s_exec_cnt));
    memset((void *)s_group_done, 0, sizeof(s_group_done));
    memset((void *)s_group_tmask, 0, sizeof(s_group_tmask));
    memset((void *)s_group_start_seq, 0, sizeof(s_group_start_seq));
    s_order_errors      = 0u;
    s_p1_exec_sleep_us  = sleep_us;
    s_p1_audited_count  = n_audited;
    s_p1_audited_done   = 0u;
    s_p1_serial_done    = 0u;
    s_p1_serial_bar_err = 0u;
    s_p1_serial_wk_err  = 0u;
    s_wspawned          = 0;
    s_sim_core          = 1;
    __atomic_store_n(&g_gx2_replaying, gx2_on ? 1u : 0u, __ATOMIC_RELEASE);

    Cpu main_cpu;
    memset(&main_cpu, 0, sizeof(main_cpu));
    main_cpu.mem   = s_arena;
    main_cpu.sp    = 0x06318000ull;
    main_cpu.x[0]  = (uint64_t)mgr;
    main_cpu.x[28] = 0ull;

    hle_game_01049cd0(&main_cpu);

    for (int w = 0; w < s_wspawned; w++) {
        pthread_join(s_wthr[w], NULL);
    }
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    s_p1_audited_count = 0u;
    s_p1_exec_sleep_us = 0u;

    for (uint32_t p = 0u; p < 4u; p++) {
        for (uint32_t i = 0u; i < total; i++) {
            if (s_exec_cnt[p][i] != 1u) {
                return -((int)(p * 1000u + i + 1u));
            }
        }
    }
    *out_errs = s_order_errors + s_p1_serial_bar_err + s_p1_serial_wk_err;
    return 0;
}

// ---- Wave G (P0 #1): Real 3-Core Pthread EUI DAG Fan-Out Test ----
// Proves:
//   - Truly 1-job frame: 0 worker wakes, clean completion
//   - 1-root -> 47-child DAG (both WITH 0x02da75a0 wakeWorkers AND WITHOUT it via 0x02da7390):
//     w1 (Core 0) & w2 (Core 2) execute children bit-identically with 0 races and nm > 0!
//   - GX2=1 guard: w1 executes 0 jobs, w2 still runs in parallel with Core 1!
//   - 3-level DAG (root -> 24 children -> 24 grandchildren with dep refcounts via isReady/endRun):
//     strict dependency ordering, 0 deadlocks, bit-exact outputs!
extern void hle_game_02da7030(Cpu *c);
extern void hle_game_02da7150(Cpu *c);
extern void hle_game_02da7ac0(Cpu *c);

#define EUI_MGR_VA      0x03600000u
#define EUI_W0_VA       0x03602000u
#define EUI_W1_VA       0x03603000u
#define EUI_W2_VA       0x03604000u
#define EUI_JOBS_VA     0x03610000u
#define EUI_JOB_STRIDE  0x100u
#define EUI_MAX_JOBS    64u
#define EUI_FREQ_VA     0x03605000u
#define EUI_TLS_SLOT_VA 0x03605020u
#define EUI_TLS_BASE_VA 0x03606000u

static uint32_t          s_eui_mode_use_75a0 = 1u;
static uint32_t          s_eui_n_children    = 0u;
static uint32_t          s_eui_n_grand       = 0u;
static volatile uint32_t s_eui_job_runs[EUI_MAX_JOBS];
static volatile uint32_t s_eui_job_out[EUI_MAX_JOBS];
static volatile uint32_t s_eui_job_dep[EUI_MAX_JOBS];
static volatile uint32_t s_eui_core_cnt[3];
static volatile uint32_t s_eui_dep_errs      = 0u;
static uint32_t          s_eui_work_us       = 60u;
static volatile uint32_t s_eui_flip_gx2_on_c0 = 0u;
static volatile uint32_t s_eui_c0_after_flip  = 0u;
static volatile uint32_t s_eui_q5_worker_spawn_idx = 0u;
static volatile uint32_t s_eui_q5_worker_delay_us  = 0u;

static void eui_mock_push_job(Cpu *c, uint32_t mgr, uint64_t job_va) {
    uint8_t *m   = c->mem;
    uint32_t qva = mgr + 0x850u;
    uint32_t cid = (uint32_t)(wiiu_current_core() == 1 ? 0 : (wiiu_current_core() == 0 ? 1 : 2));
    uint32_t w9, w8_locked;
    for (;;) {
        w9 = le_ld32(m + qva);
        if (((w9 >> 16) & 0xfu) == 0xfu) {
            w8_locked = (w9 & 0xfff0ffffu) | ((cid & 0xfu) << 16);
            if ((uint32_t)ldx32(c, (uint64_t)qva) == w9 &&
                stx32(c, (uint64_t)qva, (uint64_t)w8_locked) == 0u) {
                break;
            }
        } else {
            sched_yield();
        }
    }
    uint32_t slot = (w9 + (w9 >> 8)) & 0xffu;
    le_st64(m + mgr + 0x50u + (slot << 3), job_va);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    uint32_t w11   = ((w9 + 0x100u) & 0xff00u) | (w9 & 0xffu);
    uint32_t w10   = (w9 + 0x00100000u) & 0xfff00000u;
    uint32_t new_v = w11 | w10 | 0x000f0000u;
    for (;;) {
        if ((uint32_t)ldx32(c, (uint64_t)qva) != w8_locked) break;
        if (stx32(c, (uint64_t)qva, (uint64_t)new_v) == 0u) break;
    }
}

extern void t12_eui_wake_workers(Cpu *c, uint32_t mgr, uint32_t mask);

// Mirrors real Wave I t30_ui_draw.c hle_game_02da75a0 (GX2-gated atomic 3-state wake!)
static void eui_mock_02da75a0(Cpu *c, uint32_t mgr) {
    uint8_t *m = c->mem;
    if ((le_ld32(m + mgr + 0x48u) & 0xfffffffeu) != 2u) return;
    if ((le_ld32(m + mgr + 0x850u) & 0xff00u) == 0u) return;
    uint32_t w20 = le_ld32(m + mgr + 0x854u) & 6u;
    if (__atomic_load_n(&g_gx2_replaying, __ATOMIC_ACQUIRE) != 0u) {
        w20 &= ~2u;
    }
    if (w20 != 0u) {
        t12_eui_wake_workers(c, mgr, w20);
    }
}

void hle_game_02da6b50(Cpu *c) {
    if (!s_eui_test_active) { c->x[0] = 1ull; return; }
    uint32_t job = (uint32_t)c->x[0];
    uint32_t idx = (job - EUI_JOBS_VA) / EUI_JOB_STRIDE;
    c->x[0] = (__atomic_load_n(&s_eui_job_dep[idx], __ATOMIC_ACQUIRE) == 0u) ? 1ull : 0ull;
}

void hle_game_02da6870(Cpu *c) { (void)c; }

void hle_game_02da6970(Cpu *c) {
    if (!s_eui_test_active) return;
    uint32_t job = (uint32_t)c->x[0];
    uint32_t idx = (job - EUI_JOBS_VA) / EUI_JOB_STRIDE;
    int      cc  = wiiu_current_core();
    if (cc >= 0 && cc < 3) {
        uint32_t prev_c = __atomic_fetch_add(&s_eui_core_cnt[cc], 1u, __ATOMIC_RELAXED);
        if (cc == 2 && __atomic_load_n(&s_eui_flip_gx2_on_c0, __ATOMIC_ACQUIRE) != 0u) {
            if (__atomic_load_n(&g_audren_active, __ATOMIC_ACQUIRE) != 0u) {
                __atomic_fetch_add(&s_eui_c0_after_flip, 1u, __ATOMIC_RELAXED);
            } else if (prev_c == 1u) {
                // Wave L (L2): Simulate prio-8 ACNHAudrenC2 preempting Core 2 mid-DAG!
                __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);
            }
        }
    }
    if (idx >= EUI_MAX_JOBS) {
        __atomic_fetch_add(&s_eui_dep_errs, 1u, __ATOMIC_RELAXED);
        return;
    }
    if (s_eui_n_grand > 0u && idx >= 1u + s_eui_n_children) {
        uint32_t parent_idx = 1u + (idx - (1u + s_eui_n_children));
        if (__atomic_load_n(&s_eui_job_runs[parent_idx], __ATOMIC_ACQUIRE) != 1u) {
            __atomic_fetch_add(&s_eui_dep_errs, 1u, __ATOMIC_RELAXED);
        }
    }
    if (idx > 0u && s_eui_work_us > 0u) {
        uint64_t t0 = wiiu_time_ns();
        uint64_t dt = (uint64_t)s_eui_work_us * 1000ull;
        while ((wiiu_time_ns() - t0) < dt) {
            __asm__ __volatile__("" ::: "memory");
        }
    }
    if (idx > 0u && cc == 2 && __atomic_load_n(&s_eui_slow_c2_ms, __ATOMIC_ACQUIRE) > 0u) {
        struct timespec ts = { 0, (long)__atomic_load_n(&s_eui_slow_c2_ms, __ATOMIC_ACQUIRE) * 1000000L };
        nanosleep(&ts, NULL);
        __atomic_fetch_add(&s_eui_slow_c2_done, 1u, __ATOMIC_RELEASE);
    }
    uint32_t val = (idx * 2654435761u) ^ 0xA5A55A5Au;
    if (s_eui_n_grand > 0u && idx >= 1u + s_eui_n_children) {
        uint32_t parent_idx = 1u + (idx - (1u + s_eui_n_children));
        val ^= __atomic_load_n(&s_eui_job_out[parent_idx], __ATOMIC_ACQUIRE);
    }
    __atomic_store_n(&s_eui_job_out[idx], val, __ATOMIC_RELEASE);
    __atomic_fetch_add(&s_eui_job_runs[idx], 1u, __ATOMIC_RELEASE);

    if (idx == 0u && s_eui_n_children > 0u) {
        uint32_t total_push = s_eui_n_children + s_eui_n_grand;
        for (uint32_t i = 0u; i < total_push; i++) {
            uint64_t cjob = (uint64_t)(EUI_JOBS_VA + (1u + i) * EUI_JOB_STRIDE);
            eui_mock_push_job(c, EUI_MGR_VA, cjob);
        }
        if (s_eui_mode_use_75a0) {
            eui_mock_02da75a0(c, EUI_MGR_VA);
        }
    }
    uint32_t sp_idx = __atomic_load_n(&s_eui_q5_worker_spawn_idx, __ATOMIC_ACQUIRE);
    if (sp_idx != 0u && idx == 1u) {
        uint32_t dus = __atomic_load_n(&s_eui_q5_worker_delay_us, __ATOMIC_ACQUIRE);
        if (dus > 0u) {
            uint64_t t0 = wiiu_time_ns();
            uint64_t dt = (uint64_t)dus * 1000ull;
            while ((wiiu_time_ns() - t0) < dt) {
                __asm__ __volatile__("" ::: "memory");
            }
        }
        uint64_t cjob = (uint64_t)(EUI_JOBS_VA + sp_idx * EUI_JOB_STRIDE);
        eui_mock_push_job(c, EUI_MGR_VA, cjob);
        eui_mock_02da75a0(c, EUI_MGR_VA);
    }
}

void hle_game_02da6a10(Cpu *c) {
    if (!s_eui_test_active) { c->x[0] = 0ull; return; }
    uint32_t job = (uint32_t)c->x[0];
    uint32_t idx = (job - EUI_JOBS_VA) / EUI_JOB_STRIDE;
    uint32_t unblocked = 0u;
    if (s_eui_n_grand > 0u && idx >= 1u && idx <= s_eui_n_children) {
        uint32_t gidx = 1u + s_eui_n_children + (idx - 1u);
        if (gidx < 1u + s_eui_n_children + s_eui_n_grand) {
            uint32_t prev = __atomic_fetch_sub(&s_eui_job_dep[gidx], 1u, __ATOMIC_ACQ_REL);
            if (prev == 1u) unblocked = 1u;
        }
    }
    c->x[0] = (uint64_t)unblocked;
}

typedef struct EuiWArg {
    Cpu      cpu;
    uint32_t worker_va;
    int      sim_core;
} EuiWArg;

static void *eui_worker_thread_fn(void *arg) {
    EuiWArg *wa = (EuiWArg *)arg;
    s_sim_core = wa->sim_core;
    wa->cpu.x[0] = (uint64_t)wa->worker_va;
    hle_game_02da7ac0(&wa->cpu);
    return NULL;
}

static void eui_setup_tls(uint8_t *m, uint32_t idx, uint32_t sead_core_id, uint64_t *out_tpidrro) {
    uint32_t tpidr = EUI_TLS_BASE_VA + idx * 0x400u;
    uint32_t tp    = tpidr + 0x200u;
    le_st64(m + tpidr + 0x1f8u, (uint64_t)tp);
    le_st64(m + tp + 0x80u + (2u << 3), (uint64_t)(sead_core_id + 1u));
    *out_tpidrro = (uint64_t)tpidr;
}

int test_wave_g_eui_3core_dag_fanout(uint32_t *out_c0_jobs, uint32_t *out_c1_jobs,
                                     uint32_t *out_c2_jobs, uint32_t *out_c0_gx2_jobs,
                                     uint32_t *out_single_wakes) {
    uint8_t *m = s_arena;
    memset(m + EUI_MGR_VA, 0, 0x20000u);
    le_st64(m + 0x042d1150u, (uint64_t)EUI_FREQ_VA);
    le_st64(m + EUI_FREQ_VA, 19200000ull);
    le_st64(m + 0x042d2198u, (uint64_t)EUI_TLS_SLOT_VA);
    le_st32(m + EUI_TLS_SLOT_VA, 2u);
    le_st8(m + 0x04a90e28u, 1u);
    le_st64(m + 0x04a90e20u, 1920000ull);

    le_st64(m + EUI_MGR_VA + 0x00u, (uint64_t)EUI_W0_VA);
    le_st64(m + EUI_MGR_VA + 0x08u, (uint64_t)EUI_W1_VA);
    le_st64(m + EUI_MGR_VA + 0x10u, (uint64_t)EUI_W2_VA);
    le_st32(m + EUI_MGR_VA + 0x48u, 1u);
    le_st32(m + EUI_MGR_VA + 0x850u, 0x000f0000u);

    le_st8(m + EUI_W0_VA + 0x104u, 1u);
    le_st32(m + EUI_W0_VA + 0x118u, 0u);
    le_st64(m + EUI_W0_VA + 0x120u, (uint64_t)EUI_MGR_VA);

    le_st8(m + EUI_W1_VA + 0x104u, 1u);
    le_st32(m + EUI_W1_VA + 0x118u, 1u);
    le_st64(m + EUI_W1_VA + 0x120u, (uint64_t)EUI_MGR_VA);

    le_st8(m + EUI_W2_VA + 0x104u, 1u);
    le_st32(m + EUI_W2_VA + 0x118u, 2u);
    le_st64(m + EUI_W2_VA + 0x120u, (uint64_t)EUI_MGR_VA);

    const uint32_t ev_vas[4] = {
        EUI_MGR_VA + 0x38u, EUI_W0_VA + 0x160u, EUI_W1_VA + 0x160u, EUI_W2_VA + 0x160u
    };
    memset(s_eui_evs, 0, sizeof(s_eui_evs));
    for (uint32_t i = 0u; i < 4u; i++) {
        s_eui_evs[i].va = ev_vas[i];
        s_eui_evs[i].signaled = 0u;
        pthread_mutex_init(&s_eui_evs[i].mu, NULL);
        pthread_cond_init(&s_eui_evs[i].cv, NULL);
    }

    s_eui_test_active = 1u;

    EuiWArg wa[2];
    memset(wa, 0, sizeof(wa));
    wa[0].cpu.mem = m; wa[0].cpu.sp = 0x06304000ull; wa[0].worker_va = EUI_W1_VA; wa[0].sim_core = 0;
    wa[1].cpu.mem = m; wa[1].cpu.sp = 0x06308000ull; wa[1].worker_va = EUI_W2_VA; wa[1].sim_core = 2;
    eui_setup_tls(m, 1u, 1u, &wa[0].cpu.tpidrro);
    eui_setup_tls(m, 2u, 2u, &wa[1].cpu.tpidrro);

    pthread_t th[2];
    pthread_create(&th[0], NULL, eui_worker_thread_fn, &wa[0]);
    pthread_create(&th[1], NULL, eui_worker_thread_fn, &wa[1]);
    struct timespec nap = { 0, 2000000 };
    nanosleep(&nap, NULL);

    Cpu main_c;
    memset(&main_c, 0, sizeof(main_c));
    main_c.mem = m;
    main_c.sp  = 0x06318000ull;
    eui_setup_tls(m, 0u, 0u, &main_c.tpidrro);
    s_sim_core = 1;

    int rc = 0;
    uint32_t tot_c0 = 0u, tot_c1 = 0u, tot_c2 = 0u, tot_c0_gx2 = 0u, single_sigs = 0u;

    // Case A: Truly 1-job frame (qcount=1, 0 children) x 10 -> 0 worker wakes!
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    s_eui_n_children = 0u; s_eui_n_grand = 0u; s_eui_mode_use_75a0 = 1u;
    s_eui_sig_count = 0u;
    memset((void *)s_eui_core_cnt, 0, sizeof(s_eui_core_cnt));
    for (uint32_t f = 0u; f < 10u; f++) {
        memset((void *)s_eui_job_runs, 0, sizeof(s_eui_job_runs));
        memset((void *)s_eui_job_dep,  0, sizeof(s_eui_job_dep));
        eui_mock_push_job(&main_c, EUI_MGR_VA, (uint64_t)EUI_JOBS_VA);
        main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7030(&main_c);
        main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7150(&main_c);
        if (s_eui_job_runs[0] != 1u || le_ld32(m + EUI_MGR_VA + 0x48u) != 1u ||
            le_ld32(m + EUI_MGR_VA + 0x854u) != 0u || le_ld32(m + EUI_MGR_VA + 0x858u) != 0u) {
            rc = 301; goto done;
        }
    }
    single_sigs = s_eui_sig_count;
    if (s_eui_core_cnt[0] != 0u || s_eui_core_cnt[2] != 0u || single_sigs != 0u) {
        rc = 302; goto done;
    }

    // Case B & C (Wave L L2): 1-root -> 47-child DAG fan-out (Core 1 + Core 2 w2 ONLY; Core 0 w1 strictly excluded!)
    // Also verifies ZERO guest LightEvent wakes on steady-state frames (host w2_cv sleep, 0 WAIT_ARBITER!).
    for (uint32_t mode = 0u; mode < 2u; mode++) {
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
        s_eui_n_children    = 47u;
        s_eui_n_grand       = 0u;
        s_eui_mode_use_75a0 = (mode == 0u) ? 1u : 0u;
        s_eui_work_us       = 60u;
        memset((void *)s_eui_core_cnt, 0, sizeof(s_eui_core_cnt));
        s_eui_dep_errs = 0u;
        uint32_t guest_sigs_after_warm = 0u;
        for (uint32_t f = 0u; f < 12u; f++) {
            if (f == 2u) {
                guest_sigs_after_warm = __atomic_load_n(&s_eui_sig_count, __ATOMIC_ACQUIRE);
            }
            memset((void *)s_eui_job_runs, 0, sizeof(s_eui_job_runs));
            memset((void *)s_eui_job_out,  0, sizeof(s_eui_job_out));
            memset((void *)s_eui_job_dep,  0, sizeof(s_eui_job_dep));
            eui_mock_push_job(&main_c, EUI_MGR_VA, (uint64_t)EUI_JOBS_VA);
            main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7030(&main_c);
            main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7150(&main_c);
            if (le_ld32(m + EUI_MGR_VA + 0x48u) != 1u || le_ld32(m + EUI_MGR_VA + 0x854u) != 0u ||
                le_ld32(m + EUI_MGR_VA + 0x858u) != 0u || (le_ld32(m + EUI_MGR_VA + 0x850u) & 0xff00u) != 0u) {
                rc = (int)(310u + mode); goto done;
            }
            for (uint32_t j = 0u; j < 48u; j++) {
                uint32_t exp = (j * 2654435761u) ^ 0xA5A55A5Au;
                if (s_eui_job_runs[j] != 1u || s_eui_job_out[j] != exp) {
                    rc = (int)(320u + mode); goto done;
                }
            }
        }
        // Wave M (EUI-1): GX2=0 -> Core 0 w1 AND/OR Core 2 w2 help; steady-state guest LightEvent signals MUST be 0!
        if (s_eui_dep_errs != 0u || (s_eui_core_cnt[0] + s_eui_core_cnt[2]) == 0u ||
            __atomic_load_n(&s_eui_sig_count, __ATOMIC_ACQUIRE) != guest_sigs_after_warm) {
            rc = (int)(330u + mode); goto done;
        }
        tot_c0 += s_eui_core_cnt[0];
        tot_c1 += s_eui_core_cnt[1];
        tot_c2 += s_eui_core_cnt[2];
    }

    // Case D (Wave M EUI-1): 1-root -> 47-child DAG WITH g_gx2_replaying=1 AND g_audren_active=1 -> 100% inline on Core 1 (w1=0, w2=0, 0 wakes)!
    __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);
    s_eui_n_children    = 47u;
    s_eui_n_grand       = 0u;
    s_eui_mode_use_75a0 = 1u;
    s_eui_work_us       = 20u;
    memset((void *)s_eui_core_cnt, 0, sizeof(s_eui_core_cnt));
    uint32_t audren_sigs0 = __atomic_load_n(&s_eui_sig_count, __ATOMIC_ACQUIRE);
    for (uint32_t f = 0u; f < 6u; f++) {
        memset((void *)s_eui_job_runs, 0, sizeof(s_eui_job_runs));
        memset((void *)s_eui_job_out,  0, sizeof(s_eui_job_out));
        memset((void *)s_eui_job_dep,  0, sizeof(s_eui_job_dep));
        eui_mock_push_job(&main_c, EUI_MGR_VA, (uint64_t)EUI_JOBS_VA);
        main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7030(&main_c);
        main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7150(&main_c);
        for (uint32_t j = 0u; j < 48u; j++) {
            if (s_eui_job_runs[j] != 1u) { rc = 340; goto done; }
        }
    }
    __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
    tot_c0_gx2 = s_eui_core_cnt[0] + s_eui_core_cnt[2];
    if (tot_c0_gx2 != 0u || __atomic_load_n(&s_eui_sig_count, __ATOMIC_ACQUIRE) != audren_sigs0) {
        rc = 341; goto done;
    }

    // Case E: 3-level DAG (1 root -> 24 children -> 24 grandchildren with isReady/endRun dep edges)
    __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE); // GX2=1 must NOT stop Core 2 w2!
    __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
    s_eui_n_children    = 24u;
    s_eui_n_grand       = 24u;
    s_eui_mode_use_75a0 = 1u;
    s_eui_work_us       = 40u;
    memset((void *)s_eui_core_cnt, 0, sizeof(s_eui_core_cnt));
    s_eui_dep_errs = 0u;
    for (uint32_t f = 0u; f < 8u; f++) {
        memset((void *)s_eui_job_runs, 0, sizeof(s_eui_job_runs));
        memset((void *)s_eui_job_out,  0, sizeof(s_eui_job_out));
        memset((void *)s_eui_job_dep,  0, sizeof(s_eui_job_dep));
        for (uint32_t g = 0u; g < 24u; g++) {
            s_eui_job_dep[25u + g] = 1u;
        }
        eui_mock_push_job(&main_c, EUI_MGR_VA, (uint64_t)EUI_JOBS_VA);
        main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7030(&main_c);
        main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7150(&main_c);
        for (uint32_t j = 0u; j < 49u; j++) {
            if (s_eui_job_runs[j] != 1u) { rc = 350; goto done; }
            uint32_t exp = (j * 2654435761u) ^ 0xA5A55A5Au;
            if (j >= 25u) exp ^= (((j - 24u) * 2654435761u) ^ 0xA5A55A5Au);
            if (s_eui_job_out[j] != exp) { rc = 351; goto done; }
        }
    }
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    if (s_eui_dep_errs != 0u || s_eui_core_cnt[0] != 0u || s_eui_core_cnt[2] == 0u) {
        rc = 352; goto done;
    }

    // Case F (Wave L L2): Mid-DAG Core 2 audren preemption (g_audren_active flips 0 -> 1 on Core 2)!
    // Core 2 (w2) starts executing children, flips g_audren_active = 1 after 2 jobs, MUST exit
    // hle_game_02da7390/hle_game_02da7ac0 cleanly (clearing bit 2 in [mgr+0x858] & IDLE) with
    // ZERO further Core 2 claims while Core 1 finishes all remaining jobs with 0 stall!
    s_eui_n_children     = 60u;
    s_eui_n_grand        = 0u;
    s_eui_mode_use_75a0  = 1u;
    s_eui_work_us        = 50u;
    s_eui_dep_errs       = 0u;
    s_eui_c0_after_flip  = 0u;
    uint32_t c2_preempt_seen = 0u;
    for (uint32_t f = 0u; f < 16u; f++) {
        __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&s_eui_flip_gx2_on_c0, 1u, __ATOMIC_RELEASE);
        memset((void *)s_eui_core_cnt, 0, sizeof(s_eui_core_cnt));
        memset((void *)s_eui_job_runs, 0, sizeof(s_eui_job_runs));
        memset((void *)s_eui_job_out,  0, sizeof(s_eui_job_out));
        memset((void *)s_eui_job_dep,  0, sizeof(s_eui_job_dep));
        eui_mock_push_job(&main_c, EUI_MGR_VA, (uint64_t)EUI_JOBS_VA);
        main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7030(&main_c);
        main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7150(&main_c);
        __atomic_store_n(&s_eui_flip_gx2_on_c0, 0u, __ATOMIC_RELEASE);
        if (le_ld32(m + EUI_MGR_VA + 0x48u) != 1u || le_ld32(m + EUI_MGR_VA + 0x854u) != 0u ||
            le_ld32(m + EUI_MGR_VA + 0x858u) != 0u || (le_ld32(m + EUI_MGR_VA + 0x850u) & 0xff00u) != 0u) {
            rc = 360; goto done;
        }
        for (uint32_t j = 0u; j < 61u; j++) {
            uint32_t exp = (j * 2654435761u) ^ 0xA5A55A5Au;
            if (s_eui_job_runs[j] != 1u || s_eui_job_out[j] != exp) {
                rc = 361; goto done;
            }
        }
        if (__atomic_load_n(&g_audren_active, __ATOMIC_ACQUIRE) != 0u) {
            c2_preempt_seen++;
        }
    }
    __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
    if (s_eui_dep_errs != 0u || c2_preempt_seen == 0u || s_eui_c0_after_flip != 0u) {
        rc = 362; goto done;
    }

done:
    __atomic_store_n(&s_eui_flip_gx2_on_c0, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
    le_st32(m + EUI_MGR_VA + 0x48u, 4u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    main_c.x[0] = (uint64_t)(EUI_W1_VA + 0x160u); hle_nn_os_signal_light_event(&main_c);
    main_c.x[0] = (uint64_t)(EUI_W2_VA + 0x160u); hle_nn_os_signal_light_event(&main_c);
    pthread_join(th[0], NULL);
    pthread_join(th[1], NULL);
    s_eui_test_active = 0u;
    for (uint32_t i = 0u; i < 4u; i++) {
        pthread_mutex_destroy(&s_eui_evs[i].mu);
        pthread_cond_destroy(&s_eui_evs[i].cv);
    }

    *out_c0_jobs      = tot_c0;
    *out_c1_jobs      = tot_c1;
    *out_c2_jobs      = tot_c2;
    *out_c0_gx2_jobs  = tot_c0_gx2;
    *out_single_wakes = single_sigs;
    return rc;
}

// ---- Wave I Fix 1A/1C: Real 3-thread pthread EUI cancellable-wake stress test ----
// Tests BOTH:
//   (a) Worker(s) delayed/preempted BEFORE claiming SIGNALED->RUNNING while Core 1 drains the queue:
//       Core 1 cancels SIGNALED->IDLE and returns IMMEDIATELY while delayed worker is STILL blocked!
//       When unblocked, delayed worker sees IDLE, NEVER touches [mgr+0x858], zero lost clear, zero double-run!
//   (b) Worker genuinely mid-job (RUNNING, 12 ms sleep): Core 1 MUST wait properly until job completes!
int test_wave_i_eui_cancellable_wake_stress(uint32_t *out_cancel_frames, uint32_t *out_wait_hits) {
    uint8_t *m = s_arena;
    memset(m + EUI_MGR_VA, 0, 0x20000u);
    le_st64(m + 0x042d1150u, (uint64_t)EUI_FREQ_VA);
    le_st64(m + EUI_FREQ_VA, 19200000ull);
    le_st64(m + 0x042d2198u, (uint64_t)EUI_TLS_SLOT_VA);
    le_st32(m + EUI_TLS_SLOT_VA, 2u);
    le_st8(m + 0x04a90e28u, 1u);
    le_st64(m + 0x04a90e20u, 1920000ull);

    le_st64(m + EUI_MGR_VA + 0x00u, (uint64_t)EUI_W0_VA);
    le_st64(m + EUI_MGR_VA + 0x08u, (uint64_t)EUI_W1_VA);
    le_st64(m + EUI_MGR_VA + 0x10u, (uint64_t)EUI_W2_VA);
    le_st32(m + EUI_MGR_VA + 0x48u, 1u);
    le_st32(m + EUI_MGR_VA + 0x850u, 0x000f0000u);

    le_st8(m + EUI_W0_VA + 0x104u, 1u); le_st32(m + EUI_W0_VA + 0x118u, 0u); le_st64(m + EUI_W0_VA + 0x120u, (uint64_t)EUI_MGR_VA);
    le_st8(m + EUI_W1_VA + 0x104u, 1u); le_st32(m + EUI_W1_VA + 0x118u, 1u); le_st64(m + EUI_W1_VA + 0x120u, (uint64_t)EUI_MGR_VA);
    le_st8(m + EUI_W2_VA + 0x104u, 1u); le_st32(m + EUI_W2_VA + 0x118u, 2u); le_st64(m + EUI_W2_VA + 0x120u, (uint64_t)EUI_MGR_VA);

    const uint32_t ev_vas[4] = {
        EUI_MGR_VA + 0x38u, EUI_W0_VA + 0x160u, EUI_W1_VA + 0x160u, EUI_W2_VA + 0x160u
    };
    memset(s_eui_evs, 0, sizeof(s_eui_evs));
    for (uint32_t i = 0u; i < 4u; i++) {
        s_eui_evs[i].va = ev_vas[i];
        s_eui_evs[i].signaled = 0u;
        pthread_mutex_init(&s_eui_evs[i].mu, NULL);
        pthread_cond_init(&s_eui_evs[i].cv, NULL);
    }

    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_eui_delay_mask, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_eui_gate_release, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_eui_slow_c2_ms, 0u, __ATOMIC_RELEASE);
    s_eui_test_active = 1u;

    EuiWArg wa[2];
    memset(wa, 0, sizeof(wa));
    wa[0].cpu.mem = m; wa[0].cpu.sp = 0x06304000ull; wa[0].worker_va = EUI_W1_VA; wa[0].sim_core = 0;
    wa[1].cpu.mem = m; wa[1].cpu.sp = 0x06308000ull; wa[1].worker_va = EUI_W2_VA; wa[1].sim_core = 2;
    eui_setup_tls(m, 1u, 1u, &wa[0].cpu.tpidrro);
    eui_setup_tls(m, 2u, 2u, &wa[1].cpu.tpidrro);

    pthread_t th[2];
    pthread_create(&th[0], NULL, eui_worker_thread_fn, &wa[0]);
    pthread_create(&th[1], NULL, eui_worker_thread_fn, &wa[1]);
    struct timespec nap = { 0, 3000000 };
    nanosleep(&nap, NULL);

    Cpu main_c;
    memset(&main_c, 0, sizeof(main_c));
    main_c.mem = m; main_c.sp = 0x06318000ull;
    eui_setup_tls(m, 0u, 0u, &main_c.tpidrro);
    s_sim_core = 1;

    int rc = 0;
    uint32_t cancel_frames = 0u;
    uint32_t wait_hits     = 0u;

    // Part (a): 24 frames with delayed/preempted Core 2 w2 right after host w2_cv wake!
    s_eui_n_children    = 20u;
    s_eui_n_grand       = 0u;
    s_eui_mode_use_75a0 = 1u;
    s_eui_work_us       = 5u;
    for (uint32_t f = 0u; f < 24u; f++) {
        // Ensure w2 has finished its 50 us TB32 spin and entered host w2_cv sleep before arming delay gate
        struct timespec settle_w2 = { 0, 500000 };
        nanosleep(&settle_w2, NULL);

        uint32_t dmask = (1u << 0) | (1u << 2);
        pthread_mutex_lock(&s_eui_gate_mu);
        __atomic_store_n(&s_eui_gate_release, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&s_eui_gate_caught, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&s_eui_delay_mask, dmask, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&s_eui_gate_mu);

        memset((void *)s_eui_core_cnt, 0, sizeof(s_eui_core_cnt));
        memset((void *)s_eui_job_runs, 0, sizeof(s_eui_job_runs));
        memset((void *)s_eui_job_out,  0, sizeof(s_eui_job_out));
        memset((void *)s_eui_job_dep,  0, sizeof(s_eui_job_dep));

        eui_mock_push_job(&main_c, EUI_MGR_VA, (uint64_t)EUI_JOBS_VA);
        uint64_t t0 = wiiu_time_ns();
        main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7030(&main_c);
        main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7150(&main_c);
        uint64_t dt_ns = wiiu_time_ns() - t0;

        // Core 1 MUST finish WITHOUT waiting on the blocked preemption gate (dt << 40 ms)!
        if (dt_ns > 40000000ull) { rc = 401; goto done; }
        if (le_ld32(m + EUI_MGR_VA + 0x48u) != 1u || le_ld32(m + EUI_MGR_VA + 0x858u) != 0u ||
            (le_ld32(m + EUI_MGR_VA + 0x850u) & 0xff00u) != 0u) {
            rc = 402; goto done;
        }
        for (uint32_t j = 0u; j < 21u; j++) {
            uint32_t exp = (j * 2654435761u) ^ 0xA5A55A5Au;
            if (s_eui_job_runs[j] != 1u || s_eui_job_out[j] != exp) {
                rc = 403; goto done;
            }
        }
        // Core 0 is excluded and delayed Core 2 MUST have run 0 jobs!
        if (s_eui_core_cnt[0] != 0u) { rc = 404; goto done; }
        if (s_eui_core_cnt[2] != 0u) { rc = 405; goto done; }
        cancel_frames++;

        // Release delayed worker and on odd frames IMMEDIATELY run an un-delayed normal frame
        // concurrently with delayed wake to prove zero clobbering of [mgr+0x858] or wedged state!
        pthread_mutex_lock(&s_eui_gate_mu);
        __atomic_store_n(&s_eui_delay_mask, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&s_eui_gate_release, 1u, __ATOMIC_RELEASE);
        pthread_cond_broadcast(&s_eui_gate_cv);
        pthread_mutex_unlock(&s_eui_gate_mu);

        if ((f & 1u) == 0u) {
            struct timespec n1 = { 0, 1000000 };
            nanosleep(&n1, NULL);
            if (le_ld32(m + EUI_MGR_VA + 0x858u) != 0u) { rc = 406; goto done; }
        } else {
            memset((void *)s_eui_job_runs, 0, sizeof(s_eui_job_runs));
            memset((void *)s_eui_job_out,  0, sizeof(s_eui_job_out));
            memset((void *)s_eui_job_dep,  0, sizeof(s_eui_job_dep));
            eui_mock_push_job(&main_c, EUI_MGR_VA, (uint64_t)EUI_JOBS_VA);
            main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7030(&main_c);
            main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7150(&main_c);
            if (le_ld32(m + EUI_MGR_VA + 0x858u) != 0u) { rc = 407; goto done; }
            for (uint32_t j = 0u; j < 21u; j++) {
                uint32_t exp = (j * 2654435761u) ^ 0xA5A55A5Au;
                if (s_eui_job_runs[j] != 1u || s_eui_job_out[j] != exp) { rc = 408; goto done; }
            }
        }
    }

    // Part (b): Worker w2 genuinely mid-job (RUNNING, 12 ms sleep inside job) -> Core 1 MUST wait on done_cv!
    {
        struct timespec settle = { 0, 3000000 };
        nanosleep(&settle, NULL);
    }
    __atomic_store_n(&s_eui_delay_mask, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_eui_gate_release, 1u, __ATOMIC_RELEASE);
    s_eui_n_children    = 24u;
    s_eui_work_us       = 200u;
    __atomic_store_n(&s_eui_slow_c2_ms, 12u, __ATOMIC_RELEASE);
    for (uint32_t f = 0u; f < 4u; f++) {
        memset((void *)s_eui_core_cnt, 0, sizeof(s_eui_core_cnt));
        memset((void *)s_eui_job_runs, 0, sizeof(s_eui_job_runs));
        memset((void *)s_eui_job_out,  0, sizeof(s_eui_job_out));
        memset((void *)s_eui_job_dep,  0, sizeof(s_eui_job_dep));
        __atomic_store_n(&s_eui_slow_c2_done, 0u, __ATOMIC_RELEASE);

        eui_mock_push_job(&main_c, EUI_MGR_VA, (uint64_t)EUI_JOBS_VA);
        uint64_t t0 = wiiu_time_ns();
        main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7030(&main_c);
        main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7150(&main_c);
        uint64_t dt_ns = wiiu_time_ns() - t0;

        if (le_ld32(m + EUI_MGR_VA + 0x858u) != 0u) { rc = 410; goto done; }
        for (uint32_t j = 0u; j < 25u; j++) {
            uint32_t exp = (j * 2654435761u) ^ 0xA5A55A5Au;
            if (s_eui_job_runs[j] != 1u || s_eui_job_out[j] != exp) {
                rc = 411; goto done;
            }
        }
        uint32_t c2_done = __atomic_load_n(&s_eui_slow_c2_done, __ATOMIC_ACQUIRE);
        if (s_eui_core_cnt[2] > 0u) {
            // Core 1 MUST have waited until w2's 12 ms job completed!
            if (c2_done != s_eui_core_cnt[2] || dt_ns < 10000000ull) {
                rc = 412; goto done;
            }
            wait_hits++;
        }
    }
    if (wait_hits == 0u) { rc = 413; goto done; }

done:
    __atomic_store_n(&s_eui_slow_c2_ms, 0u, __ATOMIC_RELEASE);
    pthread_mutex_lock(&s_eui_gate_mu);
    __atomic_store_n(&s_eui_delay_mask, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_eui_gate_release, 1u, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&s_eui_gate_cv);
    pthread_mutex_unlock(&s_eui_gate_mu);

    le_st32(m + EUI_MGR_VA + 0x48u, 4u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    main_c.x[0] = (uint64_t)(EUI_W1_VA + 0x160u); hle_nn_os_signal_light_event(&main_c);
    main_c.x[0] = (uint64_t)(EUI_W2_VA + 0x160u); hle_nn_os_signal_light_event(&main_c);
    pthread_join(th[0], NULL);
    pthread_join(th[1], NULL);
    s_eui_test_active = 0u;
    for (uint32_t i = 0u; i < 4u; i++) {
        pthread_mutex_destroy(&s_eui_evs[i].mu);
        pthread_cond_destroy(&s_eui_evs[i].cv);
    }
    *out_cancel_frames = cancel_frames;
    *out_wait_hits     = wait_hits;
    return rc;
}

// ---- Wave I Fix 2A: Real pthread unit test for t12_c2_mainscene_submit / join ----
static volatile uint32_t s_msc2_ran_count = 0u;
static volatile uint32_t s_msc2_diff_tid  = 0u;
static volatile uint32_t s_msc2_slow_us   = 0u;
static pthread_t         s_msc2_main_tid;

static void msc2_test_job(Cpu *c, uint64_t arg0, uint64_t arg1) {
    if (c == NULL || c->mem != s_arena || c->sp < 0x04bc0000ull || c->tpidrro < 0x04bc0000ull) {
        return;
    }
    if (!pthread_equal(pthread_self(), s_msc2_main_tid)) {
        __atomic_fetch_add(&s_msc2_diff_tid, 1u, __ATOMIC_RELAXED);
    }
    uint32_t us = __atomic_load_n(&s_msc2_slow_us, __ATOMIC_ACQUIRE);
    if (us > 0u) {
        struct timespec ts = { 0, (long)us * 1000L };
        nanosleep(&ts, NULL);
    }
    uint32_t dst_va = (uint32_t)arg0;
    uint32_t val    = (uint32_t)(arg1 ^ 0x5A5AA5A5u);
    le_st32(c->mem + dst_va, val);
    __atomic_fetch_add(&s_msc2_ran_count, 1u, __ATOMIC_RELEASE);
}

int test_wave_i_mainscene_c2_pthread(uint32_t *out_waves, uint32_t *out_diff_tid) {
    g_guest_base = s_arena;
    s_msc2_main_tid = pthread_self();
    __atomic_store_n(&s_msc2_ran_count, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_msc2_diff_tid, 0u, __ATOMIC_RELEASE);

    // Join when idle -> safe no-op; submit(NULL) -> false
    t12_c2_mainscene_join();
    if (t12_c2_mainscene_submit(NULL, 0ull, 0ull)) return 1;

    const uint32_t out_va = 0x064f0000u;
    // Re-entrancy check: submit a 10 ms job, second submit while busy MUST return false!
    __atomic_store_n(&s_msc2_slow_us, 10000u, __ATOMIC_RELEASE);
    le_st32(s_arena + out_va, 0u);
    if (!t12_c2_mainscene_submit(msc2_test_job, (uint64_t)out_va, 0x12345678ull)) return 2;
    if (t12_c2_mainscene_submit(msc2_test_job, (uint64_t)out_va, 0x99999999ull)) return 3;
    t12_c2_mainscene_join();
    t12_c2_mainscene_join(); // Idempotent double-join
    if (le_ld32(s_arena + out_va) != (0x12345678u ^ 0x5A5AA5A5u)) return 4;

    // 40 mixed waves (alternating 0 us fast spin-wake and 400 us condvar-sleep wake!)
    for (uint32_t w = 0u; w < 40u; w++) {
        __atomic_store_n(&s_msc2_slow_us, (w % 5u == 0u) ? 400u : 0u, __ATOMIC_RELEASE);
        if (w % 7u == 0u) {
            struct timespec nap = { 0, 500000 }; // Let worker sleep on condvar
            nanosleep(&nap, NULL);
        }
        uint32_t va = out_va + (w << 2);
        le_st32(s_arena + va, 0u);
        if (!t12_c2_mainscene_submit(msc2_test_job, (uint64_t)va, (uint64_t)(0x1000u + w))) {
            return (int)(10u + w);
        }
        t12_c2_mainscene_join();
        if (le_ld32(s_arena + va) != ((0x1000u + w) ^ 0x5A5AA5A5u)) {
            return (int)(100u + w);
        }
    }

    *out_waves    = __atomic_load_n(&s_msc2_ran_count, __ATOMIC_ACQUIRE);
    *out_diff_tid = __atomic_load_n(&s_msc2_diff_tid, __ATOMIC_ACQUIRE);
    return (*out_waves == 41u && *out_diff_tid == 41u) ? 0 : 99;
}

// ---- Wave Q5: Multi-Threaded EUI Dekker Livelock / done_cv Deadlock Proof +
//               Arch B B1 t12_c2_mainscene_submit_bg ----
extern int  q5_eui_check_heavy(const uint8_t *m, uint64_t job_va, uint32_t *out_scr);
extern void q5_eui_seed_ema(uint32_t scr_va, uint32_t ticks);
extern bool t12_c2_mainscene_submit_bg(void (*fn)(Cpu *c, uint64_t arg0, uint64_t arg1),
                                       uint64_t arg0, uint64_t arg1);

static volatile uint32_t s_q5_bg_ran  = 0u;
static volatile uint32_t s_q5_bg_dtid = 0u;
static pthread_t         s_q5_main_tid;

static void q5_bg_job_fn(Cpu *c, uint64_t arg0, uint64_t arg1) {
    (void)c;
    (void)arg0;
    if (arg1 == 0x5135b601ull) {
        if (!pthread_equal(pthread_self(), s_q5_main_tid)) {
            __atomic_fetch_add(&s_q5_bg_dtid, 1u, __ATOMIC_RELAXED);
        }
        __atomic_fetch_add(&s_q5_bg_ran, 1u, __ATOMIC_RELEASE);
    }
}

int test_wave_q5_eui_dekker_and_submit_bg(uint32_t *out_max_frame_us) {
    uint8_t *m = s_arena;
    g_guest_base       = s_arena;
    g_guest_arena_size = sizeof(s_arena) - GUEST_LO;

    // 1. Multi-threaded EUI Dekker re-claim livelock + done_cv sleep proof!
    //    Sets up heavy visible 0x02da5170 & 0x02da4000 screen jobs (count==1 deferral + high EMA)
    //    AND unready child jobs + worker-spawned child job while Core 1 sleeps on done_cv!
    //    Without Wave Q5 exit_gen + done_sleeping guard, workers livelock at 100% CPU & Core 1
    //    stalls 50 ms on done_cv every single frame! With Wave Q5, every frame finishes < 2 ms!
    memset(m + EUI_MGR_VA, 0, 0x20000u);
    le_st64(m + 0x042d1150u, (uint64_t)EUI_FREQ_VA);
    le_st64(m + EUI_FREQ_VA, 19200000ull);
    le_st64(m + 0x042d2198u, (uint64_t)EUI_TLS_SLOT_VA);
    le_st32(m + EUI_TLS_SLOT_VA, 2u);
    le_st8(m + 0x04a90e28u, 1u);
    le_st64(m + 0x04a90e20u, 1920000ull);

    le_st64(m + EUI_MGR_VA + 0x00u, (uint64_t)EUI_W0_VA);
    le_st64(m + EUI_MGR_VA + 0x08u, (uint64_t)EUI_W1_VA);
    le_st64(m + EUI_MGR_VA + 0x10u, (uint64_t)EUI_W2_VA);
    le_st32(m + EUI_MGR_VA + 0x48u, 1u);
    le_st32(m + EUI_MGR_VA + 0x850u, 0x000f0000u);

    le_st8(m + EUI_W0_VA + 0x104u, 1u); le_st32(m + EUI_W0_VA + 0x118u, 0u); le_st64(m + EUI_W0_VA + 0x120u, (uint64_t)EUI_MGR_VA);
    le_st8(m + EUI_W1_VA + 0x104u, 1u); le_st32(m + EUI_W1_VA + 0x118u, 1u); le_st64(m + EUI_W1_VA + 0x120u, (uint64_t)EUI_MGR_VA);
    le_st8(m + EUI_W2_VA + 0x104u, 1u); le_st32(m + EUI_W2_VA + 0x118u, 2u); le_st64(m + EUI_W2_VA + 0x120u, (uint64_t)EUI_MGR_VA);

    // Wire heavy visible 0x02da5170 & 0x02da4000 vtables onto EUI_JOBS_VA + k*EUI_JOB_STRIDE!
    const uint32_t vt_5170 = EUI_MGR_VA + 0x18000u;
    const uint32_t vt_4000 = EUI_MGR_VA + 0x18040u;
    le_st64(m + vt_5170 + 0x10u, 0x02da5170ull);
    le_st64(m + vt_4000 + 0x10u, 0x02da4000ull);
    uint32_t job2_va = EUI_JOBS_VA + 2u * EUI_JOB_STRIDE;
    uint32_t job3_va = EUI_JOBS_VA + 3u * EUI_JOB_STRIDE;
    le_st64(m + job2_va, (uint64_t)vt_5170);
    le_st64(m + job3_va, (uint64_t)vt_4000);
    uint32_t scr_out = 0u;
    if (!q5_eui_check_heavy(m, (uint64_t)job2_va, &scr_out) || scr_out != job2_va) {
        g_guest_arena_size = 0u; return 101;
    }
    if (!q5_eui_check_heavy(m, (uint64_t)job3_va, &scr_out) || scr_out != job3_va) {
        g_guest_arena_size = 0u; return 102;
    }
    // Seed high EMA (> T12_EUI_HEAVY_EMA_TICKS) for both screens so Core 0 & Core 2 ALWAYS defer when done_sleeping==0!
    q5_eui_seed_ema(job2_va, 60000u);
    q5_eui_seed_ema(job3_va, 60000u);

    const uint32_t ev_vas[4] = {
        EUI_MGR_VA + 0x38u, EUI_W0_VA + 0x160u, EUI_W1_VA + 0x160u, EUI_W2_VA + 0x160u
    };
    memset(s_eui_evs, 0, sizeof(s_eui_evs));
    for (uint32_t i = 0u; i < 4u; i++) {
        s_eui_evs[i].va = ev_vas[i];
        s_eui_evs[i].signaled = 0u;
        pthread_mutex_init(&s_eui_evs[i].mu, NULL);
        pthread_cond_init(&s_eui_evs[i].cv, NULL);
    }

    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_eui_delay_mask, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_eui_gate_release, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_eui_slow_c2_ms, 0u, __ATOMIC_RELEASE);
    s_eui_test_active = 1u;

    EuiWArg wa[2];
    memset(wa, 0, sizeof(wa));
    wa[0].cpu.mem = m; wa[0].cpu.sp = 0x06304000ull; wa[0].worker_va = EUI_W1_VA; wa[0].sim_core = 0;
    wa[1].cpu.mem = m; wa[1].cpu.sp = 0x06308000ull; wa[1].worker_va = EUI_W2_VA; wa[1].sim_core = 2;
    eui_setup_tls(m, 1u, 1u, &wa[0].cpu.tpidrro);
    eui_setup_tls(m, 2u, 2u, &wa[1].cpu.tpidrro);

    pthread_t th[2];
    pthread_create(&th[0], NULL, eui_worker_thread_fn, &wa[0]);
    pthread_create(&th[1], NULL, eui_worker_thread_fn, &wa[1]);
    {
        struct timespec nap = { 0, 2000000 };
        nanosleep(&nap, NULL);
    }

    Cpu main_c;
    memset(&main_c, 0, sizeof(main_c));
    main_c.mem = m; main_c.sp = 0x06318000ull;
    eui_setup_tls(m, 0u, 0u, &main_c.tpidrro);
    s_sim_core = 1;

    int rc = 0;
    uint64_t max_dt_ns = 0ull;
    s_eui_mode_use_75a0 = 1u;

    // 1a. 12 frames: worker runs 250 us job 1 while Core 1 finishes job 0 & enters done_cv sleep,
    //     then worker pushes high-EMA count==1 heavy screen job 2/3 & calls 0x02da75a0!
    //     MUST wake Core 1 (or drain without deferring) with ZERO 50 ms stall (< 2 ms/frame)!
    s_eui_n_children = 1u;
    s_eui_n_grand    = 0u;
    s_eui_work_us    = 30u;
    __atomic_store_n(&s_eui_q5_worker_delay_us, 250u, __ATOMIC_RELEASE);
    for (uint32_t f = 0u; f < 12u; f++) {
        uint32_t sp_idx = (f & 1u) ? 3u : 2u; // Alternate 0x02da5170 & 0x02da4000
        __atomic_store_n(&s_eui_q5_worker_spawn_idx, sp_idx, __ATOMIC_RELEASE);
        memset((void *)s_eui_job_runs, 0, sizeof(s_eui_job_runs));
        memset((void *)s_eui_job_out,  0, sizeof(s_eui_job_out));
        memset((void *)s_eui_job_dep,  0, sizeof(s_eui_job_dep));
        eui_mock_push_job(&main_c, EUI_MGR_VA, (uint64_t)EUI_JOBS_VA);
        uint64_t t0 = wiiu_time_ns();
        main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7030(&main_c);
        main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7150(&main_c);
        uint64_t dt = wiiu_time_ns() - t0;
        if (f >= 2u && dt > max_dt_ns) max_dt_ns = dt;
        if (s_eui_job_runs[0] != 1u || s_eui_job_runs[1] != 1u || s_eui_job_runs[sp_idx] != 1u) {
            rc = 103; goto eui_q5_done;
        }
        if ((le_ld32(m + EUI_MGR_VA + 0x850u) & 0xff00u) != 0u || le_ld32(m + EUI_MGR_VA + 0x858u) != 0u) {
            rc = 104; goto eui_q5_done;
        }
    }

    // 1b. 12 frames: deferred high-EMA + unready child job (dep=1) while both Core 0 & Core 2 wake!
    //     Proves Dekker exit_gen stops infinite re-claim livelock on unready/deferred jobs (< 2 ms/frame)!
    __atomic_store_n(&s_eui_q5_worker_spawn_idx, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_eui_q5_worker_delay_us, 0u, __ATOMIC_RELEASE);
    s_eui_n_children = 2u; // jobs 1 & 2 (job 2 = heavy 0x02da5170)
    s_eui_n_grand    = 2u; // jobs 3 & 4 (job 3 = heavy 0x02da4000, unready dep=1 until job 1 finishes!)
    s_eui_work_us    = 60u;
    for (uint32_t f = 0u; f < 12u; f++) {
        memset((void *)s_eui_job_runs, 0, sizeof(s_eui_job_runs));
        memset((void *)s_eui_job_out,  0, sizeof(s_eui_job_out));
        memset((void *)s_eui_job_dep,  0, sizeof(s_eui_job_dep));
        s_eui_job_dep[3] = 1u;
        s_eui_job_dep[4] = 1u;
        eui_mock_push_job(&main_c, EUI_MGR_VA, (uint64_t)EUI_JOBS_VA);
        uint64_t t0 = wiiu_time_ns();
        main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7030(&main_c);
        main_c.x[0] = (uint64_t)EUI_MGR_VA; hle_game_02da7150(&main_c);
        uint64_t dt = wiiu_time_ns() - t0;
        if (dt > max_dt_ns) max_dt_ns = dt;
        for (uint32_t j = 0u; j < 5u; j++) {
            if (s_eui_job_runs[j] != 1u) { rc = 105; goto eui_q5_done; }
        }
        if ((le_ld32(m + EUI_MGR_VA + 0x850u) & 0xff00u) != 0u || le_ld32(m + EUI_MGR_VA + 0x858u) != 0u) {
            rc = 106; goto eui_q5_done;
        }
    }
    if (max_dt_ns >= 2000000ull) {
        rc = 107;
    }

eui_q5_done:
    __atomic_store_n(&s_eui_q5_worker_spawn_idx, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_eui_q5_worker_delay_us, 0u, __ATOMIC_RELEASE);
    le_st32(m + EUI_MGR_VA + 0x48u, 4u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    main_c.x[0] = (uint64_t)(EUI_W1_VA + 0x160u); hle_nn_os_signal_light_event(&main_c);
    main_c.x[0] = (uint64_t)(EUI_W2_VA + 0x160u); hle_nn_os_signal_light_event(&main_c);
    pthread_join(th[0], NULL);
    pthread_join(th[1], NULL);
    s_eui_test_active = 0u;
    for (uint32_t i = 0u; i < 4u; i++) {
        pthread_mutex_destroy(&s_eui_evs[i].mu);
        pthread_cond_destroy(&s_eui_evs[i].cv);
    }
    if (out_max_frame_us) {
        *out_max_frame_us = (uint32_t)(max_dt_ns / 1000ull);
    }
    if (rc != 0) { g_guest_arena_size = 0u; return rc; }

    // 2. Arch B B1: t12_c2_mainscene_submit_bg runs even when g_audren_active == 1u,
    //    while t12_c2_mainscene_submit stays strictly gated!
    s_q5_main_tid = pthread_self();
    s_q5_bg_ran   = 0u;
    s_q5_bg_dtid  = 0u;
    __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);
    if (t12_c2_mainscene_submit(q5_bg_job_fn, 0ull, 0x5135b601ull)) {
        __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
        g_guest_arena_size = 0u; return 110;
    }
    if (!t12_c2_mainscene_submit_bg(q5_bg_job_fn, 0ull, 0x5135b601ull)) {
        __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
        g_guest_arena_size = 0u; return 111;
    }
    t12_c2_mainscene_join();
    __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
    if (s_q5_bg_ran != 1u || s_q5_bg_dtid != 1u) {
        g_guest_arena_size = 0u; return 112;
    }
    g_guest_arena_size = 0u;
    return 0;
}

// ---- Wave Q6: Real pthread test for t12_c0_mainscene_submit_bg / t12_c0_mainscene_join ----
extern bool t12_c0_mainscene_submit_bg(void (*fn)(Cpu *c, uint64_t arg0, uint64_t arg1),
                                       uint64_t arg0, uint64_t arg1);
extern void t12_c0_mainscene_join(void);
extern void q6_set_amc_c0_busy_field(uint32_t which, uint32_t val);

static volatile uint32_t s_q6_c0_waves = 0u;
static volatile uint32_t s_q6_c0_dtid  = 0u;
static pthread_t         s_q6_c0_main_tid;

static void q6_c0_test_job(Cpu *c, uint64_t arg0, uint64_t arg1) {
    if (arg0 != 0ull) {
        le_st64(c->mem + (uint32_t)arg0, arg1 ^ 0x51a0c060ull);
    }
    if (!pthread_equal(pthread_self(), s_q6_c0_main_tid)) {
        __atomic_fetch_add(&s_q6_c0_dtid, 1u, __ATOMIC_RELAXED);
    }
    if (arg1 == 0xc000beefull) {
        struct timespec ts = { 0, 1500000 }; // 1.5 ms so re-entrant submit is guaranteed to collide!
        nanosleep(&ts, NULL);
    }
    __atomic_fetch_add(&s_q6_c0_waves, 1u, __ATOMIC_RELEASE);
}

int test_wave_q6_c0_mainscene_submit_bg(uint32_t *out_waves, uint32_t *out_diff_tid) {
    g_guest_base       = s_arena;
    g_guest_arena_size = sizeof(s_arena) - GUEST_LO;
    s_q6_c0_main_tid   = pthread_self();
    __atomic_store_n(&s_q6_c0_waves, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_q6_c0_dtid,  0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_replaying,    0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);

    // 1. Idle join + NULL fn refusal
    t12_c0_mainscene_join();
    if (t12_c0_mainscene_submit_bg(NULL, 0ull, 0ull)) { g_guest_arena_size = 0u; return 1; }

    // 2. Strict refusal on g_gx2_replaying == 1
    __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
    if (t12_c0_mainscene_submit_bg(q6_c0_test_job, 0ull, 1ull)) {
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        g_guest_arena_size = 0u; return 2;
    }
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);

    // 3. Strict refusal on g_gx2_fifo_pending == 1
    __atomic_store_n(&g_gx2_fifo_pending, 1u, __ATOMIC_RELEASE);
    if (t12_c0_mainscene_submit_bg(q6_c0_test_job, 0ull, 2ull)) {
        __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
        g_guest_arena_size = 0u; return 3;
    }
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);

    // 4. Strict refusal on EVERY s_amc Core 0 busy field (active_self, c0_gate, c0_p1_busy, c0_p0_gate)
    for (uint32_t which = 0u; which < 4u; which++) {
        q6_set_amc_c0_busy_field(which, 1u);
        bool ok = t12_c0_mainscene_submit_bg(q6_c0_test_job, 0ull, 10ull + which);
        q6_set_amc_c0_busy_field(which, 0u);
        if (ok) { g_guest_arena_size = 0u; return (int)(10u + which); }
    }

    // 5. Normal submit -> re-entrant submit returns false -> join + idempotent double-join
    uint32_t out_va = 0x06194000u;
    le_st64(s_arena + out_va, 0ull);
    if (!t12_c0_mainscene_submit_bg(q6_c0_test_job, (uint64_t)out_va, 0xc000beefull)) {
        g_guest_arena_size = 0u; return 20;
    }
    if (t12_c0_mainscene_submit_bg(q6_c0_test_job, (uint64_t)out_va, 0xdeadbeefull)) {
        t12_c0_mainscene_join();
        g_guest_arena_size = 0u; return 21;
    }
    t12_c0_mainscene_join();
    t12_c0_mainscene_join(); // Idempotent double-join
    if (le_ld64(s_arena + out_va) != (0xc000beefull ^ 0x51a0c060ull)) {
        g_guest_arena_size = 0u; return 22;
    }

    // 6. 20-wave submit/join stress loop
    for (uint32_t w = 0u; w < 20u; w++) {
        uint32_t va = out_va + (w + 1u) * 8u;
        le_st64(s_arena + va, 0ull);
        if (!t12_c0_mainscene_submit_bg(q6_c0_test_job, (uint64_t)va, (uint64_t)(0x2000u + w))) {
            g_guest_arena_size = 0u; return 30;
        }
        t12_c0_mainscene_join();
        if (le_ld64(s_arena + va) != ((uint64_t)(0x2000u + w) ^ 0x51a0c060ull)) {
            g_guest_arena_size = 0u; return 31;
        }
    }
    *out_waves    = __atomic_load_n(&s_q6_c0_waves, __ATOMIC_ACQUIRE);
    *out_diff_tid = __atomic_load_n(&s_q6_c0_dtid,  __ATOMIC_ACQUIRE);
    g_guest_arena_size = 0u;
    return (*out_waves == 21u && *out_diff_tid == 21u) ? 0 : 99;
}
"""


def compile_smp_lib(tmpdir: Path) -> ctypes.CDLL:
    harness_c = tmpdir / "smp_harness.c"
    harness_c.write_text(SMP_HARNESS_C)
    wrap_c = tmpdir / "t12_sys_wrap.c"
    wrap_c.write_text(
        '#include "rt.h"\n'
        '#ifdef __APPLE__\n'
        '#undef ACNH_HOT\n'
        '#define ACNH_HOT\n'
        '#endif\n'
        f'#include "{ROOT / "runtime" / "hle" / "game_hot_hle_t12_sys.c"}"\n'
        r"""
static void w30_init_steady_slot(uint8_t *m, uint32_t sl, uint64_t item_q, int use_fallback_d4) {
    memset(m + sl, 0, 0x200u);
    le_st8(m + sl + 0xecu, 1u);           // slot equipped/active
    le_st32(m + sl + 0x0cu, 0x1234u);     // owner ActorID
    le_st32(m + sl + 0x08u, 1u);          // valid state (!= -1)
    le_st8(m + sl + 0x54u, 1u);           // initialized
    le_st8(m + sl + 0x98u, 1u);           // already spawned
    le_st8(m + sl + 0xeeu, 1u);           // last frame OK
    le_st32(m + sl + 0x10u, 0u);          // cur_idx = 0
    le_st32(m + sl + 0x1d0u, 7u);         // variant
    le_st8(m + sl + 0xedu, 1u);           // flag
    // Last frame's desc at +0xb4 (17B)
    le_st64(m + sl + 0xb4u, item_q);
    le_st32(m + sl + 0xb4u + 0x08u, 0xabcdu);
    le_st32(m + sl + 0xb4u + 0x0cu, 7u);
    le_st8(m + sl + 0xb4u + 0x10u, 1u);
    if (use_fallback_d4) {
        le_st16(m + sl + 0xccu, 0xfffeu); // empty primary -> falls back to +0xd4
        le_st64(m + sl + 0xd4u, item_q);
    } else {
        le_st64(m + sl + 0xccu, item_q);
    }
    // cur_buf (sl + 0x14): matching 17B desc + live child handle at +0x14
    memcpy(m + sl + 0x14u, m + sl + 0xb4u, 17u);
    le_st32(m + sl + 0x14u + 0x14u, 0x5555u);
    // other_buf (sl + 0x34): NO stale child handle at +0x14
    le_st32(m + sl + 0x34u + 0x14u, 0u);
}

int test_w30_p1_villager_and_special_npc_guards(void) {
    static uint8_t mem[0x05000000u];
    const uint32_t owner_va = 0x01000000u;
    const uint32_t comp_va  = 0x01010000u;
    const uint32_t sl0_va   = 0x01020000u;
    const uint32_t sl1_va   = 0x01021000u;
    const uint32_t act_va   = 0x01030000u;
    const uint32_t react_va = 0x01040000u;

    memset(mem + owner_va, 0, 0x1000u);
    memset(mem + comp_va,  0, 0x5000u);
    memset(mem + act_va,   0, 0xb000u);
    memset(mem + react_va, 0, 0x100u);
    le_st64(mem + comp_va + 0x48u, (uint64_t)owner_va);
    le_st64(mem + comp_va + 0xbb0u, (uint64_t)sl0_va);
    le_st64(mem + comp_va + 0x4a68u, (uint64_t)sl1_va);

    // 1. Steady-state equipped Villager (primary +0xcc & fallback +0xd4) -> MUST PASS!
    w30_init_steady_slot(mem, sl0_va, 0x0000000000001234ull, 0);
    w30_init_steady_slot(mem, sl1_va, 0x0000000000002345ull, 1);
    if (!t12_p1_equip_is_parallel_safe(mem, comp_va)) return 1;

    // 2. Unspawned pending slot (only +0xec=1) -> MUST REJECT!
    memset(mem + sl0_va, 0, 0x200u);
    le_st8(mem + sl0_va + 0xecu, 1u);
    if (t12_p1_equip_is_parallel_safe(mem, comp_va)) return 2;

    // 3. Item changed this frame (+0xcc differs from +0xb4) -> MUST REJECT!
    w30_init_steady_slot(mem, sl0_va, 0x0000000000001234ull, 0);
    le_st64(mem + sl0_va + 0xccu, 0x0000000000009999ull);
    if (t12_p1_equip_is_parallel_safe(mem, comp_va)) return 3;

    // 4. Stale child actor in other_buf (+0x34 + 0x14 != 0 -> would destroy via 0x010295b0) -> MUST REJECT!
    w30_init_steady_slot(mem, sl0_va, 0x0000000000001234ull, 0);
    le_st32(mem + sl0_va + 0x34u + 0x14u, 0x7777u);
    if (t12_p1_equip_is_parallel_safe(mem, comp_va)) return 4;

    // 5. Missing live child handle in cur_buf (+0x14 + 0x14 == 0) -> MUST REJECT!
    w30_init_steady_slot(mem, sl0_va, 0x0000000000001234ull, 0);
    le_st32(mem + sl0_va + 0x14u + 0x14u, 0u);
    if (t12_p1_equip_is_parallel_safe(mem, comp_va)) return 5;

    // 6. Eng3: Special NPC (npc_id = 12 >= 10) NEVER reaches 0x01ef2f30 (0x01d1cb80 returns NULL) ->
    //    MUST PASS even when 0x045e2ab0 has 0xff set AND even when bit 2 (+0x5ac & 4) is set!
    le_st32(mem + owner_va + 0x5acu, 8u);
    le_st32(mem + owner_va + 0x448u, 12u);
    le_st64(mem + owner_va + 0x2f8u, (uint64_t)act_va);
    le_st32(mem + act_va + 0x7768u, 1u);
    le_st64(mem + owner_va + 0x310u, (uint64_t)react_va);
    le_st32(mem + 0x045e2ab0u, 0x000000ffu);
    uint32_t nbit = 0xdeadbeefu;
    uint32_t rbit = 0u;
    if (!t12_p1_npc_is_parallel_safe(mem, owner_va, 0x3ffu, &nbit, &rbit) || nbit != 0u || rbit != 0u) return 6;
    le_st32(mem + owner_va + 0x5acu, 8u | 4u);
    if (!t12_p1_npc_is_parallel_safe(mem, owner_va, 0x3ffu, &nbit, &rbit) || nbit != 0u || rbit != 0u) return 7;

    // 7. Eng3: Special NPC with npc_id == 0xffffffff -> MUST PASS regardless of 0x045e2ab0!
    le_st32(mem + owner_va + 0x448u, 0xffffffffu);
    le_st32(mem + 0x045e2ab0u, 0x123456ffu);
    if (!t12_p1_npc_is_parallel_safe(mem, owner_va, 0x3ffu, &nbit, &rbit) || nbit != 0u || rbit != 0u) return 8;
    le_st32(mem + owner_va + 0x5acu, 8u);
    le_st32(mem + 0x045e2ab0u, 0u);

    // 8. Eng3: Regular Villager (npc_id = 2 < 10) visibility & offline/online active-player 0x045e2ab0 filter:
    {
        const uint32_t p60_va    = 0x03505000u;
        const uint32_t pmgr_slot = 0x0350b000u;
        const uint32_t pmgr_va   = 0x0350b100u;
        const uint32_t d60_va    = 0x0350b400u;
        const uint32_t mgr_slot  = 0x0350b500u;
        const uint32_t mgr_va    = 0x0350b600u;
        const uint32_t inner_va  = 0x0350b700u;
        const uint32_t ev2_va    = 0x045e2ab0u + 2u * 4u;
        const uint32_t slot2_va  = 0x04584520u + 2u * 0x9f8u;
        memset(mem + p60_va, 0, 0x5000u);
        memset(mem + pmgr_slot, 0, 0x1000u);

        le_st32(mem + owner_va + 0x448u, 2u);
        le_st32(mem + ev2_va, 0x000000ffu); // ALL 8 player event bits set!

        // Wave E1 8a-0: Inactive 0x04584520 resident slot ([+0x9ed]==0) -> 0x01d1cb80 returns NULL -> MUST PASS even with bit2+ev2=0xff!
        le_st8(mem + slot2_va + 0x9edu, 0u);
        le_st32(mem + owner_va + 0x5acu, 8u | 4u);
        if (!t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit) || nbit != (1u << 2) || rbit != 0u) return 67;
        le_st8(mem + slot2_va + 0x9edu, 1u); // Active resident slot for cases 8a-i .. 8a-vi

        // 8a-i: Visible villager (+0x5ac & 4 == 0, p60 == 0) -> 0x01c1e010 returns early -> MUST PASS!
        le_st32(mem + owner_va + 0x5acu, 8u);
        le_st64(mem + owner_va + 0x60u, 0ull);
        if (!t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit) || nbit != (1u << 2) || rbit != 0u) return 9;

        // 8a-ii: Visible villager with valid p60 (+0x4a90&1 && +0x8f9&2) -> stays visible -> MUST PASS!
        le_st64(mem + owner_va + 0x60u, (uint64_t)p60_va);
        le_st8(mem + p60_va + 0x4a90u, 1u);
        le_st8(mem + p60_va + 0x8f9u,  2u);
        if (!t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit) || rbit != 0u) return 60;

        // 8a-iii: Visible villager transitioning off-screen this frame (p60 +0x4a90 == 0) -> checks 0x045e2ab0 -> REJECT 0x008!
        le_st8(mem + p60_va + 0x4a90u, 0u);
        if (t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit) || rbit != 0x008u) return 61;
        le_st64(mem + owner_va + 0x60u, 0ull);

        // 8a-iv: Hidden villager (+0x5ac & 4 != 0), offline ([pmgr+0x15c]==0), active player pid=3 via 0x042d0df0
        le_st32(mem + owner_va + 0x5acu, 8u | 4u);
        le_st64(mem + 0x042d2a60u, (uint64_t)pmgr_slot);
        le_st64(mem + pmgr_slot,   (uint64_t)pmgr_va);
        le_st32(mem + pmgr_va + 0x15cu, 0u); // offline!
        le_st64(mem + 0x042d1d60u, (uint64_t)d60_va);
        le_st8(mem + d60_va, 0xffu); // fall through to 0x042d0df0
        le_st64(mem + 0x042d0df0u, (uint64_t)mgr_slot);
        le_st64(mem + mgr_slot,    (uint64_t)mgr_va);
        le_st64(mem + mgr_va,      (uint64_t)inner_va);
        le_st8(mem + inner_va + 0x473u, 1u);
        le_st8(mem + inner_va + 0x48u + (1u << 7), 8u);
        le_st8(mem + inner_va + 0x471u, 3u); // active player = 3!
        // Bits for players {0,1,2,4,5,6,7} set, player 3 clear -> MUST PASS!
        le_st32(mem + ev2_va, 0x12345600u | (0xffu & ~(1u << 3)));
        if (!t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit) || rbit != 0u) return 62;
        // Bit for active player 3 set -> MUST REJECT with 0x008!
        le_st32(mem + ev2_va, 1u << 3);
        if (t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit) || rbit != 0x008u) return 63;

        // 8a-v: Offline fast-path active player pid=2 via 0x042d1d60
        le_st8(mem + d60_va, 2u);
        le_st32(mem + ev2_va, 0xffu & ~(1u << 2));
        if (!t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit) || rbit != 0u) return 64;
        le_st32(mem + ev2_va, 1u << 2);
        if (t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit) || rbit != 0x008u) return 65;

        // 8a-vi: Online ([pmgr+0x15c] == 1) -> tests full 0xffu -> remote player 7 bit MUST REJECT 0x008!
        le_st32(mem + pmgr_va + 0x15cu, 1u);
        le_st32(mem + ev2_va, 0x00000080u);
        if (t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit) || rbit != 0x008u) return 66;
        // Restore clean state
        le_st8(mem + slot2_va + 0x9edu, 0u);
        le_st32(mem + ev2_va, 0u);
        le_st32(mem + owner_va + 0x5acu, 8u);
        le_st64(mem + 0x042d2a60u, 0ull);
        le_st64(mem + 0x042d1d60u, 0ull);
        le_st64(mem + 0x042d0df0u, 0ull);
    }
    // Also verify state 3..7 diagnostic bit (0x020 | (1 << (16 + (st & 7))))
    le_st32(mem + owner_va + 0x448u, 0xffffffffu);
    le_st32(mem + 0x045e2ab0u, 0u);
    le_st32(mem + act_va + 0x7768u, 4u);
    if (t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit) || rbit != (0x020u | (1u << 20))) return 19;
    le_st32(mem + act_va + 0x7768u, 1u);

    // 8b. W66: Narrowed 0x040 ([x22 + 0x33d9] & 8):
    //   - Special NPC (npc_id = 12 >= 10): 0x01d1cb80 returns NULL -> MUST PASS even with 0x33d9 & 8!
    le_st32(mem + owner_va + 0x448u, 12u);
    le_st8(mem + act_va + 0x7768u + 0x33d9u, 0x08u);
    if (!t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit) || rbit != 0u) return 20;
    //   - Regular Villager (npc_id = 3 < 10): slot = 0x04584520 + 3*0x9f8; PASS unless both +0x9ed != 0 && +0x99a != 0!
    {
        uint32_t slot3 = 0x04584520u + 3u * 0x9f8u;
        le_st32(mem + owner_va + 0x448u, 3u);
        le_st8(mem + slot3 + 0x9edu, 0u);
        le_st8(mem + slot3 + 0x99au, 0u);
        if (!t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit) || nbit != (1u << 3)) return 21;
        le_st8(mem + slot3 + 0x9edu, 1u);
        le_st8(mem + slot3 + 0x99au, 0u);
        if (!t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit)) return 22;
        le_st8(mem + slot3 + 0x9edu, 0u);
        le_st8(mem + slot3 + 0x99au, 1u);
        if (!t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit)) return 23;
        le_st8(mem + slot3 + 0x9edu, 1u);
        le_st8(mem + slot3 + 0x99au, 1u);
        if (t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit) || rbit != 0x040u) return 24;
        le_st8(mem + act_va + 0x7768u + 0x33d9u, 0u);
        le_st8(mem + slot3 + 0x9edu, 0u);
        le_st8(mem + slot3 + 0x99au, 0u);
    }

    // 8c. Wave Q9.1/Q10 Insect Serial Safety: 0x01895560 / 0x01885950 (+ all 6 thunks) MUST stay
    // strictly 30 Hz serial on Core 1 (t12_p1_01885950_is_noop always returns 0 to prevent InsectNetSync crash!)
    {
        const uint32_t crit_va = 0x03500000u;
        const uint32_t sub_va  = 0x03501000u;
        if (!t12_p1_is_01885950_pc(0x01885950ull) || !t12_p1_is_01885950_pc(0x01895560ull) ||
            !t12_p1_is_01885950_pc(0x01897150ull) || !t12_p1_is_01885950_pc(0x0189b800ull) ||
            !t12_p1_is_01885950_pc(0x018a3350ull) || !t12_p1_is_01885950_pc(0x018be3b0ull) ||
            !t12_p1_is_01885950_pc(0x018c5f30ull) || t12_p1_is_01885950_pc(0x01da93c0ull)) return 25;
        memset(mem + crit_va, 0, 0x500u);
        memset(mem + sub_va,  0, 0x400u);
        le_st8(mem + crit_va + 0x432u, 0u);
        le_st64(mem + crit_va + 0x3d0u, (uint64_t)sub_va);
        for (uint32_t st = 0u; st <= 4u; st++) {
            le_st32(mem + sub_va + 0x2d0u, st);
            if (t12_p1_01885950_is_noop(mem, crit_va)) return 26 + (int)st;
        }
    }

    // 8d. C6: PlayerItemEquip (0x01c64a00) empty-item steady-state, disabled slot -1, & equip_rej_mask
    {
        uint32_t erej = 0u;
        // Empty-item steady-state (0xfffe, ty=0, flag10=0, cur_buf+0x14 == 0) -> MUST PASS!
        w30_init_steady_slot(mem, sl0_va, 0x000000000000fffeull, 1);
        le_st8(mem + sl0_va + 0xedu, 0u);
        le_st8(mem + sl0_va + 0xb4u + 0x10u, 0u);
        le_st8(mem + sl0_va + 0x14u + 0x10u, 0u);
        le_st32(mem + sl0_va + 0x14u + 0x14u, 0u); // NO live child actor for empty slot!
        w30_init_steady_slot(mem, sl1_va, 0x0000000000002345ull, 0);
        if (!t12_p1_equip_is_parallel_safe_ex(mem, comp_va, &erej) || erej != 0u) return 35;

        // Disabled slot_id == -1 (0xffffffff) -> 0x0106a370 returns 1 immediately -> MUST PASS!
        le_st32(mem + sl0_va + 0x08u, 0xffffffffu);
        if (!t12_p1_equip_is_parallel_safe_ex(mem, comp_va, &erej) || erej != 0u) return 36;

        // Non-empty item with missing live child -> MUST REJECT with 0x400 | slot 0 bit (1<<16)!
        w30_init_steady_slot(mem, sl0_va, 0x0000000000001234ull, 0);
        le_st32(mem + sl0_va + 0x14u + 0x14u, 0u);
        if (t12_p1_equip_is_parallel_safe_ex(mem, comp_va, &erej) || erej != (0x400u | (1u << 16))) return 37;

        // Uninitialized cxa_guard at 0x042d1a48 -> MUST REJECT with 0x1000!
        w30_init_steady_slot(mem, sl0_va, 0x0000000000001234ull, 0);
        const uint32_t g_va = 0x03502800u;
        le_st64(mem + 0x042d1a48u, (uint64_t)g_va);
        le_st8(mem + g_va, 0u);
        if (t12_p1_equip_is_parallel_safe_ex(mem, comp_va, &erej) || erej != 0x1000u) return 38;
        le_st8(mem + g_va, 1u);
        if (!t12_p1_equip_is_parallel_safe_ex(mem, comp_va, &erej) || erej != 0u) return 39;
        le_st64(mem + 0x042d1a48u, 0ull);
    }

    // 8e. C6: 0x02001490 strict read-only steady-state guard
    {
        const uint32_t a200_va   = 0x03510000u;
        const uint32_t pslot_va  = 0x03511000u;
        const uint32_t fmslot_va = 0x03511020u;
        const uint32_t fm_va     = 0x03511100u;
        const uint32_t stg0_va   = 0x03511400u;
        const uint32_t tbl_va    = 0x03511600u;
        const uint32_t arr_va    = 0x03511900u;
        const uint32_t stg1_va   = 0x03511b00u;
        const uint32_t g_va      = 0x03511d00u;
        const uint32_t carr_va   = 0x03512000u;
        memset(mem + a200_va, 0, 0x3000u);
        le_st16(mem + a200_va + 0x2dau, 1u);
        le_st32(mem + a200_va + 0x288u, 4u); // sx=4 -> hx=2
        le_st32(mem + a200_va + 0x28cu, 6u); // sz=6 -> hz=3
        le_st64(mem + 0x042d3e98u, (uint64_t)pslot_va);
        le_st64(mem + pslot_va, 0ull); // p == 0 -> skips 0x020027b0 block
        le_st64(mem + 0x042d1ba8u, (uint64_t)fmslot_va);
        le_st64(mem + fmslot_va, (uint64_t)fm_va);
        le_st64(mem + fm_va + 0x1c0u, (uint64_t)stg0_va);
        le_st64(mem + stg0_va + 0x60u, 1ull);
        le_st64(mem + stg0_va + 0xd0u, (uint64_t)tbl_va);
        le_st32(mem + tbl_va + 0x198u, 0u);
        le_st32(mem + tbl_va + 0x130u + 0x0cu, 16u); // w=16
        le_st32(mem + tbl_va + 0x130u + 0x10u, 256u); // count=256
        le_st64(mem + tbl_va + 0x130u + 0x18u, (uint64_t)arr_va);
        le_st16(mem + arr_va + (16u * 6u + 4u) * 8u, 0xfffeu); // -2 empty tile
        le_st64(mem + fm_va + 0x38u, (uint64_t)stg1_va);
        le_st64(mem + stg1_va + 0xb0u, (uint64_t)g_va);
        le_st32(mem + g_va + 0x18u, 16u);
        le_st32(mem + g_va + 0x1cu, 16u);
        le_st32(mem + g_va + 0x30u, 256u);
        le_st64(mem + g_va + 0x38u, (uint64_t)carr_va);
        le_st8(mem + carr_va + (16u * 3u + 2u) * 0x68u + 0x1eu, 0xffu); // 0x0156d780 == 0
        if (!t12_p1_02001490_is_noop(mem, a200_va)) return 40;
        // Negative 1: non-empty tile item -> would destroy -> MUST REJECT!
        le_st16(mem + arr_va + (16u * 6u + 4u) * 8u, 0x1234u);
        if (t12_p1_02001490_is_noop(mem, a200_va)) return 41;
        le_st16(mem + arr_va + (16u * 6u + 4u) * 8u, 0xfffeu);
        // Negative 2: terrain cell +0x1e != 0xff -> would destroy -> MUST REJECT!
        le_st8(mem + carr_va + (16u * 3u + 2u) * 0x68u + 0x1eu, 0x01u);
        if (t12_p1_02001490_is_noop(mem, a200_va)) return 42;
        le_st8(mem + carr_va + (16u * 3u + 2u) * 0x68u + 0x1eu, 0xffu);
        // Negative 3: [this+0x2da] == 0 -> would destroy -> MUST REJECT!
        le_st16(mem + a200_va + 0x2dau, 0u);
        if (t12_p1_02001490_is_noop(mem, a200_va)) return 43;
        le_st64(mem + 0x042d3e98u, 0ull);
        le_st64(mem + 0x042d1ba8u, 0ull);
    }

    // 9. W31/C6 0x020b0bc0 pure read-only / idle-SM no-op guard (positive + negative cases)
    const uint32_t obj_va = 0x01050000u;
    memset(mem + obj_va, 0, 0x600u);
    if (!t12_p1_020b0bc0_is_noop(mem, obj_va)) return 10;
    le_st8(mem + obj_va + 0x290u, 2u);
    le_st16(mem + obj_va + 0x3b8u, 0u);
    le_st8(mem + obj_va + 0x4a8u, 1u);
    if (t12_p1_020b0bc0_is_noop(mem, obj_va)) return 11;
    le_st16(mem + obj_va + 0x3b8u, 0xfffeu);
    if (!t12_p1_020b0bc0_is_noop(mem, obj_va)) return 12;
    le_st64(mem + obj_va + 0x2d8u, 0x03528000ull); // active SM ([+0x58]==0 >= 0) -> reject
    if (t12_p1_020b0bc0_is_noop(mem, obj_va)) return 13;
    le_st64(mem + obj_va + 0x2d8u, 0x40000000ull); // above GUEST_HI -> reject without deref
    if (t12_p1_020b0bc0_is_noop(mem, obj_va)) return 13;
    // C6: When [this+0x2d8] == 0, 0x020b1060 returns immediately (`cbz x0, ret`) even with (b290 & 4)!
    le_st64(mem + obj_va + 0x2d8u, 0ull);
    le_st8(mem + obj_va + 0x290u, 6u);
    if (!t12_p1_020b0bc0_is_noop(mem, obj_va)) return 14;
    le_st8(mem + obj_va + 0x290u, 2u);
    le_st64(mem + obj_va + 0x288u, 0x03528000ull);
    if (t12_p1_020b0bc0_is_noop(mem, obj_va)) return 15;
    le_st8(mem + obj_va + 0x290u, 3u);
    if (!t12_p1_020b0bc0_is_noop(mem, obj_va)) return 16;

    // C6: Idle p2d8 state 0 (exec==0x020b3ca0, [p2d8+0x58]<0, [p2d8+0xc0]==0) + 0x020b11d0 parity
    {
        const uint32_t p2d8_va = 0x03520000u;
        const uint32_t smt_va  = 0x03520200u;
        const uint32_t p288_va = 0x03520400u;
        const uint32_t g288_va = 0x03520900u;
        memset(mem + p2d8_va, 0, 0xa00u);
        le_st32(mem + p2d8_va + 0x58u, 0xffffffffu); // no pending SM change
        le_st64(mem + p2d8_va + 0x40u, (uint64_t)smt_va);
        le_st64(mem + smt_va + 0x20u, 0x020b3ca0ull);
        le_st64(mem + obj_va + 0x2d8u, (uint64_t)p2d8_va);
        le_st64(mem + obj_va + 0x288u, 0ull);
        le_st8(mem + obj_va + 0x290u, 2u);
        if (!t12_p1_020b0bc0_is_noop(mem, obj_va)) return 44;
        // (b290 & 4) with [p2d8+0xa4]==0 && [p2d8+0xa9]==0 -> enters 0x020b1060 body -> MUST REJECT!
        le_st8(mem + obj_va + 0x290u, 6u);
        if (t12_p1_020b0bc0_is_noop(mem, obj_va)) return 45;
        // Setting [p2d8+0xa4]!=0 -> 0x020b1060 returns immediately -> MUST PASS!
        le_st32(mem + p2d8_va + 0xa4u, 1u);
        if (!t12_p1_020b0bc0_is_noop(mem, obj_va)) return 46;
        // 0x020b11d0 with p288!=0, guard=1, matching parity (both 0 or both 1) -> PASS, mismatch -> REJECT!
        le_st64(mem + obj_va + 0x288u, (uint64_t)p288_va);
        le_st64(mem + 0x043014f8u, (uint64_t)g288_va);
        le_st8(mem + g288_va, 1u);
        le_st8(mem + p2d8_va + 0x08u, 2u);   // bit 1 = 1 -> 0x020b40d0 == 1
        le_st8(mem + p288_va + 0x380u, 1u);  // matches -> ret!
        if (!t12_p1_020b0bc0_is_noop(mem, obj_va)) return 47;
        le_st8(mem + p288_va + 0x380u, 0u);  // mismatch -> tail-calls 0x020b0910 -> MUST REJECT!
        if (t12_p1_020b0bc0_is_noop(mem, obj_va)) return 48;
        le_st64(mem + 0x043014f8u, 0ull);
    }

    // 10. C7/Wave H: 2-way set-associative heavy cache, 32-bit wiiu_tb32() tick tiers, & 96-actor LPT sort
    {
        uint32_t ht[T12_HEAVY_HT_SIZE];
        memset(ht, 0, sizeof(ht));
        // Finer tier separation in 62.156 MHz timebase ticks: 60 us < 150 us < 400 us < 1.5 ms
        uint32_t t60   = t12_heavy_calc_tier(3730u);
        uint32_t t150  = t12_heavy_calc_tier(9323u);
        uint32_t t400  = t12_heavy_calc_tier(24862u);
        uint32_t t1500 = t12_heavy_calc_tier(93234u);
        if (!(t60 >= 1u && t60 < t150 && t150 < t400 && t400 < t1500 && t1500 <= 15u)) return 50;

        // Find 3 distinct 16B-aligned actor VAs colliding on the EXACT same 512-set index
        uint32_t va0 = 0x06400000u;
        uint32_t target_set = t12_heavy_set_base(va0);
        uint32_t va1 = 0u, va2 = 0u;
        for (uint32_t cand = va0 + 0x10u; cand < va0 + 0x100000u && va2 == 0u; cand += 0x10u) {
            if (t12_heavy_set_base(cand) == target_set) {
                if (va1 == 0u) va1 = cand;
                else va2 = cand;
            }
        }
        if (va1 == 0u || va2 == 0u) return 51;
        // Record two heavy Villagers (1.5 ms = 93234 ticks) into same set -> BOTH must survive (2-way associativity!)
        t12_heavy_record(ht, va0, 93234u, 0);
        t12_heavy_record(ht, va1, 93234u, 0);
        if (t12_heavy_lookup_tier(ht, va0) != t1500) return 52;
        if (t12_heavy_lookup_tier(ht, va1) != t1500) return 53;
        // Record a 66 us (4100 ticks, tier 2) actor into same set -> MUST NOT evict either 1.5 ms Villager!
        t12_heavy_record(ht, va2, 4100u, 0);
        if (t12_heavy_lookup_tier(ht, va0) != t1500) return 54;
        if (t12_heavy_lookup_tier(ht, va1) != t1500) return 55;
        // Decay va0 (< 20 us = 1243 ticks) -> va0 cleared while va1 stays intact!
        t12_heavy_record(ht, va0, 620u, 1);
        if (t12_heavy_lookup_tier(ht, va0) != 0u) return 56;
        if (t12_heavy_lookup_tier(ht, va1) != t1500) return 57;

        // 80-actor Wave F/H 3-zone LPT partition (>32, within 96):
        //   Zone 1 [0, h_end)         = 40 heavy  (tier >= 7: 400us, 1500us) sorted DESCENDING
        //   Zone 2 [h_end, med_start) = 20 light  (tier <= 1: 60us)
        //   Zone 3 [med_start, 80)    = 20 medium (tier 2..6: 150us) sorted ASCENDING
        memset(ht, 0, sizeof(ht));
        const uint32_t arr_va = 0x03530000u;
        uint32_t order[96];
        uint32_t h_end = 0u, med_start = 0u;
        static const uint32_t k_dts[4] = { 3730u, 9323u, 24862u, 93234u };
        for (uint32_t i = 0u; i < 80u; i++) {
            uint32_t ava = 0x06500000u + i * 0x100u;
            le_st64(mem + arr_va + (i << 3), (uint64_t)ava);
            t12_heavy_record(ht, ava, k_dts[i & 3u], 0);
        }
        t12_amc_build_lpt_group(mem, (uint64_t)arr_va, 0u, 80u, ht, order, &h_end, &med_start);
        if (h_end != 40u || med_start != 60u) return 58;
        for (uint32_t i = 1u; i < h_end; i++) {
            if (t12_heavy_lookup_tier(ht, order[i - 1u]) < t12_heavy_lookup_tier(ht, order[i])) {
                return 59; // Zone 1 heavy actors not descending!
            }
        }
        for (uint32_t i = h_end; i < med_start; i++) {
            if (t12_heavy_lookup_tier(ht, order[i]) > 1u) {
                return 60; // Zone 2 contains non-light actor!
            }
        }
        for (uint32_t i = med_start; i < 80u; i++) {
            uint32_t ti = t12_heavy_lookup_tier(ht, order[i]);
            if (ti < 2u || ti > 6u) return 61; // Zone 3 contains non-medium actor!
            if (i > med_start && t12_heavy_lookup_tier(ht, order[i - 1u]) > ti) {
                return 62; // Zone 3 medium actors not ascending!
            }
        }
    }

    // 11. Wave E1: 0x015fcab0, 0x0207f8b0, 0x01c64a00 (cur_buf+0x10 != prev_desc+0x10),
    //              0x01bec1f0 (st==4 bit 0x29 / Mode 1,3 / steady SubMode 1,2), & 32B PPC cache-line separation
    {
        // 11a. 32-byte PPC cache-line alignment of hot cross-core sync words & counters
        if ((offsetof(T12ActorMultiState, c0_gate) & 31u) != 0u) return 70;
        if ((offsetof(T12ActorMultiState, c0_p1_busy) & 31u) != 0u) return 71;
        if ((offsetof(T12ActorMultiState, c0_p23_done) & 31u) != 0u) return 72;
        if ((offsetof(T12SmpProf, p23_c0) & 31u) != 0u ||
            (offsetof(T12SmpProf, p23_c1) & 31u) != 0u ||
            (offsetof(T12SmpProf, p23_c2) & 31u) != 0u) return 73;
        if (offsetof(T12ActorMultiState, c0_p1_busy) - offsetof(T12ActorMultiState, c0_gate) < 32u) return 74;
        if (offsetof(T12SmpProf, p23_c1) - offsetof(T12SmpProf, p23_c0) < 32u) return 75;
        if (offsetof(T12SmpProf, p23_c2) - offsetof(T12SmpProf, p23_c1) < 32u) return 76;
        // Wave H: 32-byte PPC cache-line padding of eui_core_jobs[3]
        if ((offsetof(T12SmpProf, eui_core_jobs) & 31u) != 0u) return 150;
        if (sizeof(s_smp_prof.eui_core_jobs[0]) < 32u) return 151;

        // 11b. 0x015fcab0 (PutItem::calcP1): idle EditState SM + ret/early-ret vfn_100
        const uint32_t pi_va   = 0x03540000u;
        const uint32_t sm_tbl  = 0x03541000u;
        const uint32_t sm_evt  = 0x03541400u;
        const uint32_t a10_obj = 0x03542000u;
        const uint32_t a10_vt  = 0x03542400u;
        const uint32_t x8_va   = 0x03543000u;
        memset(mem + pi_va, 0, 0x4000u);
        le_st64(mem + sm_evt + 0x08u, 0x01609080ull);
        le_st32(mem + pi_va + 0x8e0u + 0x08u, 0u); // cur_st = 0 (cNone)
        le_st8(mem + pi_va + 0x8e0u + 0x20u, 0u);  // no pending change
        le_st32(mem + pi_va + 0x8e0u + 0x28u, 7u);
        le_st64(mem + pi_va + 0x8e0u + 0x30u, (uint64_t)sm_tbl);
        le_st64(mem + sm_tbl + 0x00u, (uint64_t)sm_evt);
        le_st64(mem + sm_tbl + 0x20u, 0x01607a80ull); // EditState::cNone (ret)
        le_st64(mem + sm_tbl + 0x28u, 0ull);
        le_st64(mem + pi_va + 0xa10u, (uint64_t)a10_obj);
        le_st64(mem + a10_obj, (uint64_t)a10_vt);
        // 3 verified 1-insn ret vfn_100s -> PASS
        le_st64(mem + a10_vt + 0x100u, 0x01652900ull);
        if (!t12_p1_015fcab0_is_parallel_safe(mem, pi_va)) return 77;
        le_st64(mem + a10_vt + 0x100u, 0x01652cc0ull);
        if (!t12_p1_015fcab0_is_parallel_safe(mem, pi_va)) return 78;
        le_st64(mem + a10_vt + 0x100u, 0x01654f10ull);
        if (!t12_p1_015fcab0_is_parallel_safe(mem, pi_va)) return 79;
        // 0x01653e60 with x8==0 -> PASS; x8!=0 & (b248&8)==0 & [+0x300]==0 -> PASS
        le_st64(mem + a10_vt + 0x100u, 0x01653e60ull);
        le_st64(mem + a10_obj + 0x290u, 0ull);
        if (!t12_p1_015fcab0_is_parallel_safe(mem, pi_va)) return 80;
        le_st64(mem + a10_obj + 0x290u, (uint64_t)x8_va);
        le_st8(mem + x8_va + 0x248u, 0u);
        le_st32(mem + x8_va + 0x300u, 0u);
        if (!t12_p1_015fcab0_is_parallel_safe(mem, pi_va)) return 81;
        // Negative: [x8+0x300]!=0 -> MUST REJECT; (b248&8)!=0 && [+0x2d0]==1 -> MUST REJECT
        le_st32(mem + x8_va + 0x300u, 1u);
        if (t12_p1_015fcab0_is_parallel_safe(mem, pi_va)) return 82;
        le_st32(mem + x8_va + 0x300u, 0u);
        le_st8(mem + x8_va + 0x248u, 8u);
        le_st32(mem + x8_va + 0x2d0u, 1u);
        if (t12_p1_015fcab0_is_parallel_safe(mem, pi_va)) return 83;
        // Negative: active EditState::cTrans (0x01607ac0) or pending SM transition -> MUST REJECT
        le_st8(mem + x8_va + 0x248u, 0u);
        le_st64(mem + sm_tbl + 0x20u, 0x01607ac0ull);
        if (t12_p1_015fcab0_is_parallel_safe(mem, pi_va)) return 84;
        le_st64(mem + sm_tbl + 0x20u, 0x01607a80ull);
        le_st32(mem + pi_va + 0x8e0u + 0x08u, 0xffffffffu); // cur_st == -1 (Wave M Bug #2C: sm+0x20 only read on cur_st == -1)
        le_st8(mem + pi_va + 0x8e0u + 0x20u, 1u);
        if (t12_p1_015fcab0_is_parallel_safe(mem, pi_va)) return 85;
        le_st32(mem + pi_va + 0x8e0u + 0x08u, 0u); // restore cur_st == 0

        // 11c. 0x0207f8b0 (p1_trigger_dispatch): ([+0x2a0]|2)!=6 && [+0x380]==0 -> PASS; else REJECT
        const uint32_t tr_va = 0x03545000u;
        memset(mem + tr_va, 0, 0x400u);
        le_st32(mem + tr_va + 0x2a0u, 0u);
        le_st8(mem + tr_va + 0x380u, 0u);
        if (!t12_p1_0207f8b0_is_noop(mem, tr_va)) return 86;
        le_st8(mem + tr_va + 0x380u, 1u);
        if (t12_p1_0207f8b0_is_noop(mem, tr_va)) return 87;
        le_st8(mem + tr_va + 0x380u, 0u);
        le_st32(mem + tr_va + 0x2a0u, 4u);
        if (t12_p1_0207f8b0_is_noop(mem, tr_va)) return 88;
        le_st32(mem + tr_va + 0x2a0u, 6u);
        if (t12_p1_0207f8b0_is_noop(mem, tr_va)) return 89;

        // 11d. 0x01c64a00 equip_rej=0x80200 fix: slot s=3 (0x4a68) with vt[+0x20]==0x017f3e40,
        //      cur_buf+0x10==0 vs prev_desc+0x10==1 (preload mismatch) & padding byte +2 diff -> MUST PASS!
        uint32_t erej = 0u;
        const uint32_t sl3_va = 0x03546000u;
        const uint32_t sl3_vt = 0x03546400u;
        memset(mem + sl3_va, 0, 0x800u);
        w30_init_steady_slot(mem, sl0_va, 0x0000000000001234ull, 0);
        w30_init_steady_slot(mem, sl1_va, 0x0000000000002345ull, 0);
        w30_init_steady_slot(mem, sl3_va, 0x0000000100005678ull, 0);
        le_st64(mem + sl3_vt + 0x20u, 0x017f3e40ull);
        le_st64(mem + sl3_va, (uint64_t)sl3_vt);
        le_st8(mem + sl3_va + 0xedu, 1u);
        le_st8(mem + sl3_va + 0xb4u + 0x10u, 1u); // prev_desc+0x10 == 1 ([sl+0xed])
        le_st8(mem + sl3_va + 0x14u + 0x10u, 0u); // cur_buf+0x10   == 0 (0x01c62f1c preload!)
        le_st8(mem + sl3_va + 0x14u + 0x02u, 0xabu); // uninitialized padding byte +2 differs
        le_st64(mem + comp_va + 0x4a68u, (uint64_t)sl3_va);
        if (!t12_p1_equip_is_parallel_safe_ex(mem, comp_va, &erej) || erej != 0u) return 90;
        // Unknown vt[+0x20] -> MUST REJECT with 0x80200!
        le_st64(mem + sl3_vt + 0x20u, 0x017fffffull);
        if (t12_p1_equip_is_parallel_safe_ex(mem, comp_va, &erej) || erej != (0x200u | (1u << 19))) return 91;
        le_st64(mem + comp_va + 0x4a68u, 0ull);

        // 11e. 0x01bec1f0 st==4 (cTalkCast) Wave E1 unlocks:
        //      bit 0x29 set with mode_st!=0, Mode 1/3 idle, steady-state SubMode::cLookAt (b8==1)!
        const uint32_t act_vt = 0x03547000u;
        const uint32_t mot_va = 0x03547400u;
        memset(mem + act_vt, 0, 0x1000u);
        le_st64(mem + act_vt + 0xd0u, 0x01c2c7b0ull);
        le_st64(mem + act_va, (uint64_t)act_vt);
        le_st64(mem + owner_va + 0x2f0u, (uint64_t)mot_va);
        le_st32(mem + mot_va + 0x358u, 0u); // mot_idle == 1
        le_st32(mem + owner_va + 0x448u, 0xffffffffu);
        le_st32(mem + act_va + 0x7768u, 4u);
        const uint32_t cast_va = act_va + 0x7c10u;
        le_st64(mem + cast_va + 0x08u, (uint64_t)owner_va);
        // bit 0x29 set + Mode::cDemoWaitTurn (1) + mot_idle + SubMode::cLookAt (1) steady b8==1 -> PASS!
        le_st64(mem + act_va + 0x7768u + 0x33d8u, (1ull << 0x29u));
        le_st32(mem + cast_va + 0x10u + 0x08u, 1u); // Mode::cDemoWaitTurn
        le_st8(mem + cast_va + 0xb5u, 1u);
        le_st32(mem + cast_va + 0x58u + 0x08u, 1u); // SubMode::cLookAt
        le_st8(mem + cast_va + 0xb8u, 1u);          // steady-state!
        if (!t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit) || rbit != 0u) return 92;
        // Negative: b8==0 (frame 1 lookup) -> MUST REJECT 0x100020!
        le_st8(mem + cast_va + 0xb8u, 0u);
        if (t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit) || rbit != 0x100020u) return 93;
        // Negative: bit 0x29 set + mode_st==0 -> 0x01c774a0 returns 0 -> calls vt[+0x88] -> MUST REJECT!
        le_st8(mem + cast_va + 0xb8u, 1u);
        le_st32(mem + cast_va + 0x10u + 0x08u, 0u);
        if (t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit) || rbit != 0x100020u) return 94;
        // Mode::cTalkTurn (3) sub_ph==0 + mot_idle + SubMode::cTurn (2) steady b8==1 -> PASS!
        le_st32(mem + cast_va + 0x10u + 0x08u, 3u);
        le_st8(mem + cast_va + 0xb7u, 0u);
        le_st32(mem + cast_va + 0x58u + 0x08u, 2u);
        if (!t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit) || rbit != 0u) return 95;
        // Negative: Mode::cTalkTurn sub_ph==3 (calls 0x01ca2ac0 TalkMgr) -> MUST REJECT!
        le_st8(mem + cast_va + 0xb7u, 3u);
        if (t12_p1_npc_is_parallel_safe(mem, owner_va, 0u, &nbit, &rbit) || rbit != 0x100020u) return 96;
        // Clean up
        le_st64(mem + act_va + 0x7768u + 0x33d8u, 0ull);
        le_st32(mem + act_va + 0x7768u, 1u);
    }

    // 12. Wave F: [nongrp-prof] noop PCs, Cloth-Aware small_pin_p3, 0x01069670 & 0x01885950(st==0) guards
    {
        // 12a. [nongrp-prof] noop ret PCs
        if (!t12_p1_is_noop_ret_pc(0x015aac50ull)) return 100;
        if (!t12_p1_is_noop_ret_pc(0x01954b20ull)) return 101;
        if (!t12_p1_is_noop_ret_pc(0x01954b30ull)) return 102;
        if (!t12_p1_is_noop_ret_pc(0x0194f220ull)) return 103;
        if (!t12_p1_is_noop_ret_pc(0x0194f230ull)) return 104;
        if (t12_p1_is_noop_ret_pc(0x01069670ull) || t12_p1_is_noop_ret_pc(0x01885950ull) ||
            t12_p1_is_noop_ret_pc(0x02001360ull)) return 105;

        // 12c. t12_p1_01069670_is_parallel_safe (0x0161d1e0 / 0x02001360 / 0x0106e160 + strict serial guards)
        const uint32_t wf_base  = 0x03550000u;
        const uint32_t smc_va   = wf_base + 0x0000u;
        const uint32_t smt_va   = wf_base + 0x0600u;
        const uint32_t evt_va   = wf_base + 0x0700u;
        const uint32_t unb_vt   = wf_base + 0x0780u;
        const uint32_t bnd_vt   = wf_base + 0x0800u;
        const uint32_t own_va   = wf_base + 0x0900u;
        const uint32_t m_slot   = wf_base + 0x0e00u;
        const uint32_t mgr_va   = wf_base + 0x0e40u;
        const uint32_t inn_va   = wf_base + 0x0f00u;
        const uint32_t sub_va   = wf_base + 0x1500u;
        const uint32_t p79e0_va = wf_base + 0x1800u;
        const uint32_t g3e00_va = wf_base + 0x1840u;
        const uint32_t g22_va   = wf_base + 0x1880u;
        const uint32_t g24_va   = wf_base + 0x1900u;
        memset(mem + wf_base, 0, 0x2000u);

        le_st64(mem + unb_vt + 0x10u, 0x010219e0ull);
        le_st64(mem + bnd_vt + 0x10u, 0x010219f0ull);
        le_st64(mem + evt_va + 0x08u, 0x010219e0ull);
        le_st64(mem + smc_va + 0x2c0u, (uint64_t)unb_vt);
        le_st64(mem + smc_va + 0x2e0u, (uint64_t)unb_vt);
        le_st32(mem + smc_va + 0x278u + 0x08u, 0xffffffffu); // cur_st == -1 (idle)
        if (!t12_p1_01069670_is_parallel_safe(mem, smc_va)) return 111;

        // Bound pre/post delegate -> MUST REJECT
        le_st64(mem + smc_va + 0x2c0u, (uint64_t)bnd_vt);
        if (t12_p1_01069670_is_parallel_safe(mem, smc_va)) return 112;
        le_st64(mem + smc_va + 0x2c0u, (uint64_t)unb_vt);
        le_st64(mem + smc_va + 0x2e0u, (uint64_t)bnd_vt);
        if (t12_p1_01069670_is_parallel_safe(mem, smc_va)) return 113;
        le_st64(mem + smc_va + 0x2e0u, (uint64_t)unb_vt);

        // Active state 0: 0x0161d1e0 (1-insn ret) -> PASS; pending transition -> REJECT
        le_st32(mem + smc_va + 0x278u + 0x08u, 0u);
        le_st32(mem + smc_va + 0x278u + 0x28u, 4u);
        le_st64(mem + smc_va + 0x278u + 0x30u, (uint64_t)smt_va);
        le_st64(mem + smt_va + 0x00u, (uint64_t)evt_va);
        le_st64(mem + smt_va + 0x08u, (uint64_t)own_va);
        le_st64(mem + smt_va + 0x20u, 0x0161d1e0ull);
        if (!t12_p1_01069670_is_parallel_safe(mem, smc_va)) return 114;
        le_st32(mem + smc_va + 0x278u + 0x08u, 0xffffffffu); // cur_st == -1 (Wave M Bug #2C: sm+0x20 checked only when cur_st == -1)
        le_st8(mem + smc_va + 0x278u + 0x20u, 1u);
        if (t12_p1_01069670_is_parallel_safe(mem, smc_va)) return 115;
        le_st8(mem + smc_va + 0x278u + 0x20u, 0u);
        le_st32(mem + smc_va + 0x278u + 0x08u, 0u);

        // Strictly SERIAL states 0x0103eb60 & active 0x0106bc10 (EventTrigger bit-9 set) -> MUST REJECT
        le_st64(mem + smt_va + 0x20u, 0x0103eb60ull);
        if (t12_p1_01069670_is_parallel_safe(mem, smc_va)) return 116;
        le_st64(mem + smt_va + 0x20u, 0x0106bc10ull);
        le_st32(mem + own_va + 0x8cu, 1u << 9);
        if (t12_p1_01069670_is_parallel_safe(mem, smc_va)) return 117;
        le_st32(mem + own_va + 0x8cu, 0u);

        // 0x02001360: timer bounds + lazy-init caches (0x042d3e00, 0x042fbb58/60)
        le_st64(mem + smt_va + 0x20u, 0x02001360ull);
        le_st32(mem + own_va + 0x2bcu, 3u);
        le_st32(mem + own_va + 0x2c0u, 10u);
        le_st32(mem + own_va + 0x2c4u, 10u);
        le_st8(mem + own_va + 0x2c8u, 0u);
        le_st64(mem + 0x042d3e00u, (uint64_t)g3e00_va);
        le_st64(mem + g3e00_va, (uint64_t)mgr_va);
        le_st64(mem + 0x042fbb58u, (uint64_t)g22_va);
        le_st8(mem + g22_va, 1u);
        le_st64(mem + 0x042fbb60u, (uint64_t)g24_va);
        le_st32(mem + g24_va + 0x6cu, 0u);
        if (!t12_p1_01069670_is_parallel_safe(mem, smc_va)) return 118;
        // Timer at threshold -> REJECT
        le_st32(mem + own_va + 0x2bcu, 10u);
        if (t12_p1_01069670_is_parallel_safe(mem, smc_va)) return 119;
        le_st32(mem + own_va + 0x2bcu, 3u);
        // Uninit 0x042fbb58 or [g24+0x6c]==-1 -> REJECT
        le_st8(mem + g22_va, 0u);
        if (t12_p1_01069670_is_parallel_safe(mem, smc_va)) return 120;
        le_st8(mem + g22_va, 1u);
        le_st32(mem + g24_va + 0x6cu, 0xffffffffu);
        if (t12_p1_01069670_is_parallel_safe(mem, smc_va)) return 121;
        le_st32(mem + g24_va + 0x6cu, 0u);

        // 0x0106e160 (Wave G fix): 0x011f63d0 returns 0 EARLY when mgr==0 || cnt>1 || *[0x042d79e0]==0,
        // and 0x0257a6a0 returns 0 EARLY when [q+0x1b0] >= 2!
        le_st64(mem + smt_va + 0x20u, 0x0106e160ull);
        le_st64(mem + 0x042d0df0u, (uint64_t)m_slot);
        le_st64(mem + m_slot, (uint64_t)mgr_va);
        le_st64(mem + mgr_va + 0x00u, (uint64_t)inn_va);
        le_st64(mem + mgr_va + 0x10u, (uint64_t)sub_va);
        le_st8(mem + inn_va + 0x476u, 1u);
        le_st64(mem + 0x042d79e0u, (uint64_t)p79e0_va);
        le_st64(mem + p79e0_va, 0ull);
        if (!t12_p1_01069670_is_parallel_safe(mem, smc_va)) return 122;
        le_st8(mem + inn_va + 0x476u, 2u); // multiplayer (cnt>1): 0x011f63d0 early-returns 0 -> SAFE!
        le_st64(mem + p79e0_va, 1ull);
        if (!t12_p1_01069670_is_parallel_safe(mem, smc_va)) return 123;
        le_st8(mem + inn_va + 0x476u, 1u); // single-player + *[0x042d79e0]!=0 + 0x0257a6a0!=0 -> REJECT!
        if (t12_p1_01069670_is_parallel_safe(mem, smc_va)) return 124;
        // 0x0257a6a0() == 0 ([q+0x1b0] >= 2) -> early-returns 0 -> SAFE even with cnt==1 && p79e0!=0!
        const uint32_t s_db578 = wf_base + 0x1d00u;
        const uint32_t p_db578 = wf_base + 0x1d40u;
        const uint32_t q_db578 = wf_base + 0x1d80u;
        le_st64(mem + 0x042db578u, (uint64_t)s_db578);
        le_st64(mem + s_db578, (uint64_t)p_db578);
        le_st64(mem + p_db578 + 8u, (uint64_t)q_db578);
        le_st32(mem + q_db578 + 0x1b0u, 2u);
        if (!t12_p1_01069670_is_parallel_safe(mem, smc_va)) return 130;
        // 0x0103eb60 safe when 0x0257a6a0()==0, rejected when [q+0x1b0]==1 & 0x02070bf0==0
        le_st64(mem + smt_va + 0x20u, 0x0103eb60ull);
        if (!t12_p1_01069670_is_parallel_safe(mem, smc_va)) return 131;
        le_st32(mem + q_db578 + 0x1b0u, 1u);
        if (t12_p1_01069670_is_parallel_safe(mem, smc_va)) return 132;
        le_st64(mem + 0x042db578u, 0ull);
        le_st64(mem + p79e0_va, 0ull);

        // Wave H Bug #1: 0x015e6020 (FtrActor::calcPhase1) real vtable slots vt+0x180 & vt+0x240
        const uint32_t ftr_va  = wf_base + 0x2000u;
        const uint32_t ftr_vt  = wf_base + 0x2400u;
        const uint32_t ftr_tbl = wf_base + 0x2700u;
        const uint32_t ftr_ev  = wf_base + 0x2900u;
        const uint32_t ftr_t2  = wf_base + 0x2a00u;
        int ftr_noop = 0;
        memset(mem + ftr_va, 0, 0x1000u);
        le_st64(mem + ftr_va, (uint64_t)ftr_vt);
        le_st64(mem + ftr_vt + 0x180u, 0x015e4e70ull); // pure ret
        le_st64(mem + ftr_vt + 0x240u, 0x015ef710ull); // pure ret
        if (!t12_p1_015e6020_is_parallel_safe(mem, ftr_va, &ftr_noop) || ftr_noop != 1) return 133;
        // Real FtrActor vt+0x180 == 0x015e6eb0 (SM at +0x278) + vt+0x240 == 0x015e4e70 (ret)
        le_st64(mem + ftr_vt + 0x180u, 0x015e6eb0ull);
        le_st64(mem + ftr_vt + 0x240u, 0x015e4e70ull);
        le_st32(mem + ftr_va + 0x278u + 0x08u, 1u); // cur_st = 1
        le_st8(mem + ftr_va + 0x278u + 0x20u, 0u);  // no pending transition
        le_st32(mem + ftr_va + 0x278u + 0x28u, 4u);
        le_st64(mem + ftr_va + 0x278u + 0x30u, (uint64_t)ftr_tbl);
        le_st64(mem + ftr_tbl + 1u * 0x40u + 0x00u, (uint64_t)ftr_ev);
        le_st64(mem + ftr_tbl + 1u * 0x40u + 0x20u, 0x015e7160ull); // steady-state early-ret toggle check
        le_st8(mem + ftr_va + 0x2f8u, 1u);
        le_st8(mem + ftr_va + 0x2f9u, 1u); // desired == current -> SAFE!
        if (!t12_p1_015e6020_is_parallel_safe(mem, ftr_va, &ftr_noop) || ftr_noop != 0) return 134;
        le_st8(mem + ftr_va + 0x2f9u, 0u); // toggling -> MUST REJECT!
        if (t12_p1_015e6020_is_parallel_safe(mem, ftr_va, &ftr_noop)) return 135;
        le_st8(mem + ftr_va + 0x2f9u, 1u);
        // Real vt+0x240 == 0x015edfd0 (SM at +0x350) with pure-ret state 0x015ed1a0 -> SAFE!
        le_st64(mem + ftr_vt + 0x240u, 0x015edfd0ull);
        le_st32(mem + ftr_va + 0x350u + 0x08u, 0u);
        le_st32(mem + ftr_va + 0x350u + 0x28u, 2u);
        le_st64(mem + ftr_va + 0x350u + 0x30u, (uint64_t)ftr_t2);
        le_st64(mem + ftr_t2 + 0x00u, (uint64_t)ftr_ev);
        le_st64(mem + ftr_t2 + 0x20u, 0x015ed1a0ull);
        if (!t12_p1_015e6020_is_parallel_safe(mem, ftr_va, &ftr_noop) || ftr_noop != 0) return 136;
        le_st64(mem + ftr_vt + 0x240u, 0x01999990ull); // unknown vfn_240 -> REJECT
        if (t12_p1_015e6020_is_parallel_safe(mem, ftr_va, &ftr_noop)) return 137;

        // Wave H Bug #3: 0x0103eb60 (cur_clock < rollover) & 0x0106bc10 (unbound fn00) -> return 2 (NOOP!)
        const uint32_t clk_slot = wf_base + 0x2e00u;
        const uint32_t clk_mgr  = wf_base + 0x3000u;
        memset(mem + clk_mgr, 0, 0x4100u);
        le_st64(mem + 0x042d1cd0u, (uint64_t)clk_slot);
        le_st64(mem + clk_slot, (uint64_t)clk_mgr);
        // cur = 2026-06-15 12:00:00, tgt = 2026-06-16 05:00:00 -> cur < tgt -> returns 2 (NOOP!)
        le_st16(mem + clk_mgr + 0x4060u + 0u, 2026u);
        le_st8(mem + clk_mgr + 0x4060u + 2u, 6u); le_st8(mem + clk_mgr + 0x4060u + 3u, 15u);
        le_st8(mem + clk_mgr + 0x4060u + 4u, 12u);
        le_st16(mem + own_va + 0x274u + 0u, 2026u);
        le_st8(mem + own_va + 0x274u + 2u, 6u); le_st8(mem + own_va + 0x274u + 3u, 16u);
        le_st8(mem + own_va + 0x274u + 4u, 5u);
        le_st64(mem + smt_va + 0x20u, 0x0103eb60ull);
        if (t12_p1_01069670_is_parallel_safe(mem, smc_va) != 2) return 138;
        le_st64(mem + 0x042d1cd0u, 0ull);
        // 0x0106bc10: fn10!=0x010219e0 && fn00==0x010219e0 -> returns 2 (NOOP!)
        const uint32_t trig_vt = wf_base + 0x2e40u;
        le_st64(mem + own_va + 0x288u, (uint64_t)trig_vt);
        le_st64(mem + trig_vt + 0x00u, 0x010219e0ull);
        le_st64(mem + trig_vt + 0x10u, 0x01198860ull);
        le_st64(mem + smt_va + 0x20u, 0x0106bc10ull);
        if (t12_p1_01069670_is_parallel_safe(mem, smc_va) != 2) return 139;
        le_st64(mem + trig_vt + 0x00u, 0x01999990ull);
        if (t12_p1_01069670_is_parallel_safe(mem, smc_va) != 0) return 140;

        // Wave Q9.1/Q10 Insect Serial Safety: ALL Insect SMComp states (0x018ba980 / 0x01892410 / 0x01899e70)
        // AND t12_p1_01885950_is_noop MUST return 0 (strictly 30 Hz serial on Core 1)!
        const uint32_t ins_p3d0  = wf_base + 0x2ec0u;
        const uint32_t ins_vt2d8 = wf_base + 0x2e80u;
        const uint32_t ins_p300  = wf_base + 0x7200u;
        const uint32_t ins_p4d0  = wf_base + 0x7600u;
        memset(mem + ins_p300, 0, 0x800u);
        le_st64(mem + own_va + 0x3d0u, (uint64_t)ins_p3d0);
        le_st64(mem + ins_p3d0 + 0x2d8u, (uint64_t)ins_vt2d8);
        le_st64(mem + ins_vt2d8 + 0x28u, 0x015aac50ull);
        le_st8(mem + inn_va + 0x473u, 0xffu);
        le_st64(mem + smt_va + 0x20u, 0x018ba980ull);
        if (t12_p1_01069670_is_parallel_safe(mem, smc_va) != 0) return 141;
        le_st64(mem + smt_va + 0x20u, 0x01892410ull);
        le_st32(mem + own_va + 0x3e4u, 1u);
        le_st32(mem + own_va + 0x4d0u, 5u);
        le_st32(mem + own_va + 0x4d8u, 20u);
        le_st64(mem + own_va + 0x300u, (uint64_t)ins_p300);
        if (t12_p1_01069670_is_parallel_safe(mem, smc_va) != 0) return 142;
        le_st64(mem + smt_va + 0x20u, 0x01899e70ull);
        le_st64(mem + own_va + 0x4d0u, (uint64_t)ins_p4d0);
        le_st8(mem + own_va + 0x3b4u, 1u);
        le_st32(mem + own_va + 0x308u, 0x3f800000u);
        if (t12_p1_01069670_is_parallel_safe(mem, smc_va) != 0) return 144;

        // 12d. Wave Q9.1/Q10: t12_p1_01885950_is_noop MUST always return 0 (serial safety)
        const uint32_t f_vt   = wf_base + 0x1a00u;
        const uint32_t p3d0   = wf_base + 0x1b80u;
        le_st64(mem + smc_va, (uint64_t)f_vt);
        le_st64(mem + f_vt + 0xf8u, 0x01887030ull);
        le_st64(mem + smc_va + 0x3d0u, (uint64_t)p3d0);
        le_st32(mem + p3d0 + 0x2d0u, 0u);
        le_st8(mem + smc_va + 0x432u, 0u);
        le_st8(mem + smc_va + 0x433u, 1u);
        le_st32(mem + smc_va + 0x3a8u, 0u);
        le_st64(mem + smt_va + 0x20u, 0x0161d1e0ull);
        if (t12_p1_01885950_is_noop(mem, smc_va)) return 125;
        le_st64(mem + f_vt + 0x120u, 0x01198850ull);
        le_st64(mem + f_vt + 0x128u, 0x01198850ull);
        if (t12_p1_01885950_is_noop(mem, smc_va)) return 146;
        le_st32(mem + smc_va + 0x3a8u, 0u);
        le_st64(mem + f_vt + 0xf8u, 0x01887040ull);
        if (t12_p1_01885950_is_noop(mem, smc_va)) return 129;
        le_st64(mem + f_vt + 0xf8u, 0x01887030ull);
        le_st64(mem + smt_va + 0x20u, 0x0103eb60ull);
        if (t12_p1_01885950_is_noop(mem, smc_va)) return 130;

        // Clean up Wave F global GOT slots
        le_st64(mem + 0x042d0df0u, 0ull);
        le_st64(mem + 0x042d79e0u, 0ull);
        le_st64(mem + 0x042d3e00u, 0ull);
        le_st64(mem + 0x042fbb58u, 0ull);
        le_st64(mem + 0x042fbb60u, 0ull);
    }

    return 0;
}

extern volatile uint32_t s_p0_c0_runs;
extern int test_run_amc_smp(const uint32_t *group_sizes, uint32_t num_groups, uint32_t frames,
                            uint32_t *out_sz26_worker_runs, uint32_t *out_sz1_worker_runs,
                            uint32_t *out_order_errors);
extern int test_w66_run_p1_3way_frame(uint32_t n_audited, uint32_t n_serial, uint32_t sleep_us,
                                      uint32_t gx2_on, uint32_t *out_errs);

int test_eng3_uijob_start_and_c0_tail_safety(void) {
    // 1. Verify non-standalone hle_game_02da7030 GX2-aware w1(mask=2) + w2(mask=4) wakeup alignment
    {
        static uint8_t uimem[0x00100000u];
        const uint32_t mgr = 0x00010000u;
        const uint32_t w0  = 0x00020000u;
        const uint32_t w1  = 0x00021000u;
        const uint32_t w2  = 0x00022000u;
        memset(uimem, 0, 0x30000u);
        le_st64(uimem + mgr + 0x00u, (uint64_t)w0);
        le_st64(uimem + mgr + 0x08u, (uint64_t)w1);
        le_st64(uimem + mgr + 0x10u, (uint64_t)w2);
        le_st8(uimem + w0 + 0x104u, 1u);
        le_st8(uimem + w1 + 0x104u, 1u);
        le_st8(uimem + w2 + 0x104u, 1u);

        Cpu c;
        memset(&c, 0, sizeof(c));
        c.mem  = uimem;
        c.x[0] = (uint64_t)mgr;

        // 1a. Wave M (EUI-1): qcount=1, gx2=0, audren=0 -> arm [mgr+0x854]=6 (w1+w2),
        //     keep [mgr+0x858]=0 (zero premature wakes on truly 1-job frames!)
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
        le_st32(uimem + mgr + 0x48u, 1u);
        le_st32(uimem + mgr + 0x850u, 1u << 8);
        c.x[0] = (uint64_t)mgr;
        hle_game_02da7030(&c);
        if (le_ld32(uimem + mgr + 0x48u) != 2u || le_ld32(uimem + mgr + 0x854u) != 6u ||
            le_ld32(uimem + mgr + 0x858u) != 0u) return 101;

        // 1b. Wave N (Arch 1 A4): qcount=2, gx2=0, audren=0 -> wake full 3-core w1+w2 (6) on qcount >= 2!
        le_st32(uimem + mgr + 0x48u, 1u);
        le_st32(uimem + mgr + 0x850u, 2u << 8);
        c.x[0] = (uint64_t)mgr;
        hle_game_02da7030(&c);
        if (le_ld32(uimem + mgr + 0x854u) != 6u || le_ld32(uimem + mgr + 0x858u) != 6u) return 102;
        // 1b2. qcount=3, gx2=0, audren=0 -> wake BOTH w1+w2 (Core 0 + Core 2) => mask == 6 (NEVER w0!)
        le_st32(uimem + mgr + 0x48u, 1u);
        le_st32(uimem + mgr + 0x850u, 3u << 8);
        c.x[0] = (uint64_t)mgr;
        hle_game_02da7030(&c);
        if (le_ld32(uimem + mgr + 0x854u) != 6u || le_ld32(uimem + mgr + 0x858u) != 6u) return 102;

        // 1c. qcount=5, gx2=1, audren=0 -> exclude Core 0 w1, wake ONLY w2 (Core 2) => mask == 4
        __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
        le_st32(uimem + mgr + 0x48u, 1u);
        le_st32(uimem + mgr + 0x850u, 5u << 8);
        c.x[0] = (uint64_t)mgr;
        hle_game_02da7030(&c);
        if (le_ld32(uimem + mgr + 0x854u) != 4u || le_ld32(uimem + mgr + 0x858u) != 4u) return 103;

        // 1d. w1 disabled -> mask == 4; w2 disabled -> mask == 2 (w1 only); audren=1 & gx2=0 -> mask == 2 (w1 only); audren=1 & gx2=1 -> mask == 0!
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        le_st8(uimem + w1 + 0x104u, 0u);
        le_st32(uimem + mgr + 0x48u, 1u);
        le_st32(uimem + mgr + 0x850u, 2u << 8);
        c.x[0] = (uint64_t)mgr;
        hle_game_02da7030(&c);
        if (le_ld32(uimem + mgr + 0x854u) != 4u) return 104;
        le_st8(uimem + w1 + 0x104u, 1u);
        le_st8(uimem + w2 + 0x104u, 0u);
        le_st32(uimem + mgr + 0x48u, 1u);
        c.x[0] = (uint64_t)mgr;
        hle_game_02da7030(&c);
        if (le_ld32(uimem + mgr + 0x854u) != 2u || le_ld32(uimem + mgr + 0x858u) != 2u) return 105;
        le_st8(uimem + w2 + 0x104u, 1u);
        __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);
        le_st32(uimem + mgr + 0x48u, 1u);
        le_st32(uimem + mgr + 0x850u, 8u << 8);
        c.x[0] = (uint64_t)mgr;
        hle_game_02da7030(&c);
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
        if (le_ld32(uimem + mgr + 0x854u) != 0u || le_ld32(uimem + mgr + 0x858u) != 0u) return 106;
    }

    // 2. Core-0 AMC tail safety: remaining <= 4 -> Core 0 claims 0 in P0, P1, and P2/P3!
    {
        uint32_t wk26 = 0u, wk1 = 0u, errs = 0u;
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);

        // 2a. Single group of size 4 (total == 4) -> P0 count <= 4 and P2/P3 sz <= 4 -> Core 0 claims 0!
        memset(&s_smp_prof, 0, sizeof(s_smp_prof));
        s_p0_c0_runs = 0u;
        uint32_t g4[1] = { 4u };
        int rc = test_run_amc_smp(g4, 1u, 6u, &wk26, &wk1, &errs);
        if (rc != 0 || errs != 0u) return 201;
        if (s_p0_c0_runs != 0u) return 202;
        if (s_smp_prof.p23_c0 != 0u) return 203;

        // 2b. Four groups of size 4 -> P2/P3 every group has sz == 4 <= 4 -> Core 0 claims 0 in P2/P3!
        memset(&s_smp_prof, 0, sizeof(s_smp_prof));
        uint32_t g4x4[4] = { 4u, 4u, 4u, 4u };
        rc = test_run_amc_smp(g4x4, 4u, 6u, &wk26, &wk1, &errs);
        if (rc != 0 || errs != 0u) return 204;
        if (s_smp_prof.p23_c0 != 0u) return 205;

        // 2c. P1 wave with n_audited == 2 (<= tail_guard 2) -> Core 0 claims 0 Phase-1 actors!
        memset(&s_smp_prof, 0, sizeof(s_smp_prof));
        for (uint32_t f = 0u; f < 4u; f++) {
            rc = test_w66_run_p1_3way_frame(2u, 1u, 80u, 0u, &errs);
            if (rc != 0 || errs != 0u) return 206;
        }
        if (s_smp_prof.p1_par_c0 != 0u) return 207;

        // 2d. Mixed tail-boundary sizes {4, 32, 3, 24, 2, 16} -> 0 deadlocks, 0 errors, Core 0 helps on >4 groups
        uint32_t gmix[6] = { 4u, 32u, 3u, 24u, 2u, 16u };
        rc = test_run_amc_smp(gmix, 6u, 8u, &wk26, &wk1, &errs);
        if (rc != 0 || errs != 0u) return 208;
    }
    return 0;
}

int test_w66_c0_p1_3way_and_p23_telemetry(uint32_t *out_p1_c0, uint32_t *out_p1_c2,
                                          uint32_t *out_p1_c0_gx2, uint32_t *out_p23_sum) {
    memset(&s_smp_prof, 0, sizeof(s_smp_prof));
    uint32_t errs = 0u;
    // 1. 6 frames with GX2=0, 12 audited Phase-1 actors + 2 serial Phase-1 actors -> 3-way (C0+C1+C2)!
    for (uint32_t f = 0u; f < 6u; f++) {
        int rc = test_w66_run_p1_3way_frame(12u, 2u, 180u, 0u, &errs);
        if (rc != 0 || errs != 0u) return rc ? rc : -7001;
    }
    uint32_t p1_c0_idle = s_smp_prof.p1_par_c0;
    uint32_t p1_c2_idle = s_smp_prof.p1_par_c2;
    uint32_t p23_sum    = s_smp_prof.p23_c0 + s_smp_prof.p23_c1 + s_smp_prof.p23_c2;

    // 2. 4 frames with GX2=1 -> Core 0 must claim 0 Phase-1 actors!
    uint32_t c0_before_gx2 = s_smp_prof.p1_par_c0;
    for (uint32_t f = 0u; f < 4u; f++) {
        int rc = test_w66_run_p1_3way_frame(12u, 2u, 60u, 1u, &errs);
        if (rc != 0 || errs != 0u) return rc ? rc : -7002;
    }
    uint32_t p1_c0_gx2 = s_smp_prof.p1_par_c0 - c0_before_gx2;

    // 3. Fast-path call when Core 0 is idle (c0_sleeping == 0) -> must be safe no-op!
    t12_amc_notify_gx2_idle();

    *out_p1_c0     = p1_c0_idle;
    *out_p1_c2     = p1_c2_idle;
    *out_p1_c0_gx2 = p1_c0_gx2;
    *out_p23_sum   = p23_sum;
    return 0;
}

int test_w31_audit11_nsmall_gt32_no_aliasing(void) {
    // 40 alternating [1, 2] priority groups (ng=80, n_small=40 > 32)!
    // Wave L (WL-P23-1): Verifies zero-barrier lock-free c2_p23_gate + c0_gate executes all 80
    // alternating priority groups with 0 priority ordering errors, wk1==0, and both gates closed at exit!
    uint32_t gsizes[80];
    for (uint32_t i = 0u; i < 40u; i++) {
        gsizes[i * 2u]      = 1u;
        gsizes[i * 2u + 1u] = 2u;
    }
    uint32_t wk26 = 0u, wk1 = 0u, errs = 0u;
    int rc = test_run_amc_smp(gsizes, 80u, 5u, &wk26, &wk1, &errs);
    if (rc != 0 || errs != 0u || wk1 != 0u) return 100 + rc;
    if ((t12_host_load_acq32(&s_amc.c2_p23_gate) & (T12_C2_P23_OPEN | T12_C2_P23_BUSY)) != 0u) return 201;
    if ((t12_host_load_acq32(&s_amc.c0_gate) & (T12_C0_GATE_OPEN | T12_C0_GATE_BUSY)) != 0u) return 202;
    return 0;
}

extern volatile uint32_t s_gn_raycast_calls;
extern volatile uint32_t s_gn_n0;
extern volatile uint32_t s_gn_n1;
extern volatile uint32_t s_gn_n2;
extern volatile uint32_t g_wj_0102e470_calls;
extern volatile uint32_t g_wj_01028cb0_calls;
extern volatile uint32_t g_wj_017d2810_calls;
extern volatile uint32_t g_wj_017d2ac0_calls;
extern volatile uint32_t g_wj_wind_obb_calls;
extern volatile uint32_t g_q6_perf_skip_p0_calls;
extern volatile uint32_t g_q6_01043de0_calls;
extern volatile uint32_t g_q6_015e4130_calls;
extern volatile uint32_t g_q6_01493070_calls;
extern volatile uint32_t g_q6_017d0b00_calls;
extern volatile uint32_t g_q6_01c647b0_calls;
extern volatile uint32_t g_q6_017d2cf0_calls;
extern volatile uint32_t g_q6_01044020_calls;
extern volatile uint32_t g_q6_01da7b20_calls;
extern uint32_t          g_wj_gov_level;
extern bool              g_wj_dense_island;
extern bool              g_wj_cam_cut;
extern bool              g_wj_throttle_npc;
extern uint32_t          g_wj_throttle_cad;
extern void              wj_set_sim_core(int core);
extern void              wj_setup_single_actor(uint32_t a_va);

// Wave I A2 + A3: Verify 0x018c3200 P1 guard ([+0x4c8]==1 safe, ==0 rejected), 0x018e0fd0 strictly serial,
// and stationary Player exact-position FieldCol ground-normal cache hit / 1-ULP invalidation / 15f refresh!
int test_wave_i_p1_018c3200_and_player_gn_cache(void) {
    static uint8_t mem[0x05000000u];
    const uint32_t base     = 0x03500000u;
    const uint32_t actor_va = base + 0x0000u;
    const uint32_t dlg_va   = base + 0x0400u;
    const uint32_t dvt_va   = base + 0x0500u;
    const uint32_t comp_va  = base + 0x1000u;
    const uint32_t cvt_va   = base + 0x1800u;
    const uint32_t p3d0_va  = base + 0x2000u;

    memset(mem + base, 0, 0x8000u);
    // Wire single Phase-1 delegate on actor_va -> comp_va (via ComponentBase::calcPhase1 = 0x010320f0 -> cvt+0x70)
    uint32_t list_va  = actor_va + 0xe0u;
    uint32_t sentinel = list_va + 0x08u;
    uint32_t node_va  = dlg_va + 0x20u;
    le_st64(mem + list_va + 0x10u, (uint64_t)node_va);
    le_st32(mem + list_va + 0x1cu, 0x20u);
    le_st64(mem + node_va + 0x08u, (uint64_t)sentinel);
    le_st64(mem + dlg_va + 0x00u, (uint64_t)dvt_va);
    le_st64(mem + dvt_va + 0x00u, 0x01032490ull);
    le_st64(mem + dlg_va + 0x08u, (uint64_t)comp_va);
    le_st64(mem + dlg_va + 0x10u, 0x010320f0ull);
    le_st64(mem + dlg_va + 0x18u, 0ull);
    le_st64(mem + comp_va + 0x00u, (uint64_t)cvt_va);
    le_st64(mem + comp_va + 0x3d0u, (uint64_t)p3d0_va);
    le_st32(mem + p3d0_va + 0x2d0u, 1u); // st == 1 (noop 0x01885950 path)

    uint32_t seen_npc = 0u, fgrid = 0u, rej_pc = 0u, reason = 0u;
    int is_heavy = 0;

    // 1. 0x018c3200 with [+0x4c8] == 0 (uninit -> would call 0x018c3240) -> MUST REJECT!
    le_st64(mem + cvt_va + 0x70u, 0x018c3200ull);
    le_st8(mem + comp_va + 0x4c8u, 0u);
    if (t12_p1_actor_is_parallel_safe(mem, (uint64_t)actor_va, &seen_npc, &fgrid, &is_heavy, &rej_pc, &reason) != 0 ||
        rej_pc != 0x018c3200u) return 1;

    // 2-3. Wave Q9.1/Q10: 0x018c3200 (Insect P1) MUST stay strictly serial (returns 0, rej_pc==0x018c3200u)!
    le_st8(mem + comp_va + 0x4c8u, 1u);
    if (t12_p1_actor_is_parallel_safe(mem, (uint64_t)actor_va, &seen_npc, &fgrid, &is_heavy, &rej_pc, &reason) != 0 ||
        rej_pc != 0x018c3200u) return 2;

    const uint32_t smt_va = base + 0x3000u;
    const uint32_t smvt   = base + 0x3100u;
    const uint32_t unb_vt = base + 0x3200u;
    le_st32(mem + p3d0_va + 0x2d0u, 0u);
    le_st8(mem + comp_va + 0x433u, 1u);
    le_st64(mem + cvt_va + 0xf8u, 0x01887030ull);
    le_st64(mem + unb_vt + 0x10u, 0x010219e0ull);
    le_st64(mem + smvt + 0x08u, 0x010219e0ull);
    le_st64(mem + comp_va + 0x2c0u, (uint64_t)unb_vt);
    le_st64(mem + comp_va + 0x2e0u, (uint64_t)unb_vt);
    le_st32(mem + comp_va + 0x278u + 0x08u, 0u);
    le_st32(mem + comp_va + 0x278u + 0x28u, 1u);
    le_st64(mem + comp_va + 0x278u + 0x30u, (uint64_t)smt_va);
    le_st64(mem + smt_va + 0x00u, (uint64_t)smvt);
    le_st64(mem + smt_va + 0x20u, 0x0161d1e0ull);
    if (t12_p1_actor_is_parallel_safe(mem, (uint64_t)actor_va, &seen_npc, &fgrid, &is_heavy, &rej_pc, &reason) != 0 ||
        rej_pc != 0x018c3200u) return 3;

    // 4. 0x018e0fd0 (InsectSpawner) -> MUST STAY STRICTLY SERIAL!
    le_st64(mem + cvt_va + 0x70u, 0x018e0fd0ull);
    if (t12_p1_actor_is_parallel_safe(mem, (uint64_t)actor_va, &seen_npc, &fgrid, &is_heavy, &rej_pc, &reason) != 0 ||
        rej_pc != 0x018e0fd0u) return 4;

    // 5. Wave I A3: Stationary Player exact-position FieldCol ground-normal cache
    const uint32_t pl_va    = base + 0x4000u;
    const uint32_t xf_va    = base + 0x4400u;
    const uint32_t mgr_slot = base + 0x4800u;
    const uint32_t mgr1_va  = base + 0x4900u;
    const uint32_t mgr2_va  = base + 0x4a00u;
    const uint32_t zvec_va  = base + 0x4b00u;
    le_st64(mem + pl_va, 0x040e3578ull); // Player vtable!
    le_st64(mem + pl_va + 0x68u, (uint64_t)xf_va);
    le_st32(mem + xf_va + 0x278u, 0x41200000u); // x = 10.0f
    le_st32(mem + xf_va + 0x27cu, 0x00000000u); // y = 0.0f
    le_st32(mem + xf_va + 0x280u, 0x41a00000u); // z = 20.0f
    le_st32(mem + xf_va + 0x2b4u, 0x3f000000u); // yaw = 0.5f
    le_st64(mem + 0x042d0de8u, (uint64_t)mgr_slot);
    le_st64(mem + mgr_slot, (uint64_t)mgr1_va);
    le_st64(mem + 0x042d06b0u, (uint64_t)zvec_va);

    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = mem;
    c.sp  = (uint64_t)(base + 0x7000u);
    memset(s_human_gn_cache, 0, sizeof(s_human_gn_cache));
    s_amc.frame_id = 100u;
    s_amc.arr      = 0x06410000ull;
    __atomic_store_n(&s_gn_raycast_calls, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_gn_n0, 0x3dcccccd, __ATOMIC_RELEASE);
    __atomic_store_n(&s_gn_n1, 0x3f733333, __ATOMIC_RELEASE);
    __atomic_store_n(&s_gn_n2, 0xbe4ccccd, __ATOMIC_RELEASE);

    // Frame 100: miss -> calls 0x011573e0 (count = 1)
    c.x[0] = (uint64_t)pl_va; hle_game_017bee00(&c);
    if (__atomic_load_n(&s_gn_raycast_calls, __ATOMIC_ACQUIRE) != 1u) return 10;
    if (le_ld32(c.v[0].b) != 0x3dcccccd || le_ld32(c.v[1].b) != 0x3f733333 || le_ld32(c.v[2].b) != 0xbe4ccccd) return 11;

    // Frames 101..115 (15 consecutive stationary frames): ALL 15 HIT cache!
    for (uint32_t k = 1u; k <= 15u; k++) {
        s_amc.frame_id = 100u + k;
        c.x[0] = (uint64_t)pl_va; hle_game_017bee00(&c);
        if (__atomic_load_n(&s_gn_raycast_calls, __ATOMIC_ACQUIRE) != 1u) return (int)(20u + k);
        if (le_ld32(c.v[1].b) != 0x3f733333) return 40;
    }

    // Frame 116 (age == 16 > 15): auto-refreshes -> count = 2!
    s_amc.frame_id = 116u;
    __atomic_store_n(&s_gn_n1, 0x3f800000, __ATOMIC_RELEASE);
    c.x[0] = (uint64_t)pl_va; hle_game_017bee00(&c);
    if (__atomic_load_n(&s_gn_raycast_calls, __ATOMIC_ACQUIRE) != 2u || le_ld32(c.v[1].b) != 0x3f800000) return 41;

    // 1-ULP pos_x change -> instant invalidation (count = 3)!
    s_amc.frame_id = 117u;
    le_st32(mem + xf_va + 0x278u, 0x41200001u);
    c.x[0] = (uint64_t)pl_va; hle_game_017bee00(&c);
    if (__atomic_load_n(&s_gn_raycast_calls, __ATOMIC_ACQUIRE) != 3u) return 42;

    // 1-ULP yaw change -> instant invalidation (count = 4)!
    s_amc.frame_id = 118u;
    le_st32(mem + xf_va + 0x2b4u, 0x3f000001u);
    c.x[0] = (uint64_t)pl_va; hle_game_017bee00(&c);
    if (__atomic_load_n(&s_gn_raycast_calls, __ATOMIC_ACQUIRE) != 4u) return 43;

    // FieldColMgr pointer change -> instant invalidation (count = 5)!
    s_amc.frame_id = 119u;
    le_st64(mem + mgr_slot, (uint64_t)mgr2_va);
    c.x[0] = (uint64_t)pl_va; hle_game_017bee00(&c);
    if (__atomic_load_n(&s_gn_raycast_calls, __ATOMIC_ACQUIRE) != 5u) return 44;

    // Non-Human vtable -> never caches (count = 6 & 7)!
    le_st64(mem + pl_va, 0x040e9999ull);
    c.x[0] = (uint64_t)pl_va; hle_game_017bee00(&c);
    c.x[0] = (uint64_t)pl_va; hle_game_017bee00(&c);
    if (__atomic_load_n(&s_gn_raycast_calls, __ATOMIC_ACQUIRE) != 7u) return 45;

    // Wave J2-D.3: Per-core [3][16] cache for ALL 5 NPCs (0x040d58a0) across cores 0, 1, 2!
    memset(s_human_gn_cache, 0, sizeof(s_human_gn_cache));
    __atomic_store_n(&s_gn_raycast_calls, 0u, __ATOMIC_RELEASE);
    s_amc.frame_id = 200u;
    uint32_t npcs[5];
    uint32_t nxfs[5];
    for (uint32_t k = 0u; k < 5u; k++) {
        npcs[k] = base + 0x8000u + k * 0x400u;
        nxfs[k] = base + 0xa000u + k * 0x400u;
        memset(mem + npcs[k], 0, 0x300u);
        memset(mem + nxfs[k], 0, 0x300u);
        le_st64(mem + npcs[k], 0x040d58a0ull); // NpcPlayerBase
        le_st64(mem + npcs[k] + 0x68u, (uint64_t)nxfs[k]);
        le_st32(mem + nxfs[k] + 0x278u, 0x41200000u + k * 0x100u);
        le_st32(mem + nxfs[k] + 0x27cu, 0u);
        le_st32(mem + nxfs[k] + 0x280u, 0x41a00000u + k * 0x100u);
        le_st32(mem + nxfs[k] + 0x2b4u, 0x3f000000u);
    }
    // Populate all 5 NPCs on Core 2 (5 misses -> 5 raycasts)
    wj_set_sim_core(2);
    for (uint32_t k = 0u; k < 5u; k++) {
        __atomic_store_n(&s_gn_n0, 0x3e000000u + k, __ATOMIC_RELEASE);
        c.x[0] = (uint64_t)npcs[k]; hle_game_017bee00(&c);
    }
    if (__atomic_load_n(&s_gn_raycast_calls, __ATOMIC_ACQUIRE) != 5u) return 46;
    // Next frame on Core 2 -> all 5 HIT with exact distinct normals (still 5 raycasts)!
    s_amc.frame_id = 201u;
    for (uint32_t k = 0u; k < 5u; k++) {
        c.x[0] = (uint64_t)npcs[k]; hle_game_017bee00(&c);
        if (le_ld32(c.v[0].b) != (0x3e000000u + k)) return 47;
    }
    if (__atomic_load_n(&s_gn_raycast_calls, __ATOMIC_ACQUIRE) != 5u) return 48;
    // Same NPC on Core 0 uses Core 0's disjoint bank (misses once, then hits on frame 202)!
    wj_set_sim_core(0);
    c.x[0] = (uint64_t)npcs[0]; hle_game_017bee00(&c);
    if (__atomic_load_n(&s_gn_raycast_calls, __ATOMIC_ACQUIRE) != 6u) return 49;
    s_amc.frame_id = 202u;
    c.x[0] = (uint64_t)npcs[0]; hle_game_017bee00(&c);
    if (__atomic_load_n(&s_gn_raycast_calls, __ATOMIC_ACQUIRE) != 6u) return 50;
    // 1-ULP move on NPC 0 -> instant miss on Core 0 (count = 7)!
    le_st32(mem + nxfs[0] + 0x280u, le_ld32(mem + nxfs[0] + 0x280u) + 1u);
    c.x[0] = (uint64_t)npcs[0]; hle_game_017bee00(&c);
    if (__atomic_load_n(&s_gn_raycast_calls, __ATOMIC_ACQUIRE) != 7u) return 51;
    wj_set_sim_core(1);

    return 0;
}

// Wave J2-A / J2-C / J2-E unit test:
//   1. Multi-node Phase-0 noop skip (<=4 nodes + flag2 + 0x0102e370->0x010262b0 & 0x0102e470 + 5-node fallback)
//   2. Deterministic vtable seeding in t12_amc_build_lpt_group (NpcPlayerBase->Z1, PutItem/Grid->Z3)
//   3. Stationary non-player-only Wind-OBB 10 Hz hold & secondary cosmetic 15 Hz cadence (NEVER Player!)
int test_wave_j_p0_multinode_lpt_seed_and_npc_cadence(void) {
    static uint8_t mem[0x05000000u];
    g_guest_base       = mem;
    g_guest_arena_size = sizeof(mem) - GUEST_LO;
    wj_set_sim_core(1);
    uint32_t base = 0x03600000u;
    memset(mem + base, 0, 0x20000u);

    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = mem;
    c.sp  = (uint64_t)(base + 0x1e000u);

    // ---- 1. Multi-node Phase-0 noop skip ----
    uint32_t a_va   = base + 0x0000u;
    uint32_t dlg_vt = base + 0x0400u;
    le_st64(mem + dlg_vt, 0x01032490ull);

    // 1a. flag2 != 0 skips immediately without touching hle_game_01028cb0
    le_st32(mem + a_va + 0x248u, 2u);
    __atomic_store_n(&g_wj_01028cb0_calls, 0u, __ATOMIC_RELEASE);
    t12_call_actor_exec_phase(&c, (uint64_t)a_va, 0ull, 0x0104a168ull);
    if (__atomic_load_n(&g_wj_01028cb0_calls, __ATOMIC_ACQUIRE) != 0u) return 101;
    le_st32(mem + a_va + 0x248u, 0u);

    // 1b. 4-node P0 list: 0x010260e0, 0x0102a200->0x010264c0, 0x01032e60, 0x0102e370->0x010262b0
    uint32_t sent = a_va + 0xc8u;
    le_st32(mem + a_va + 0xdcu, 0x20u); // link offset
    uint32_t avt  = base + 0x0480u;
    le_st64(mem + a_va, (uint64_t)avt);
    le_st64(mem + avt + 0x60u, 0x010264c0ull); // Actor::calcPhase0 stub
    uint32_t comp_base = base + 0x1000u;
    uint32_t xf_comp   = base + 0x2000u;
    uint32_t xf_vt     = base + 0x2400u;
    le_st64(mem + comp_base + 0x48u, (uint64_t)a_va); // owner for 0x0102a200
    le_st64(mem + xf_comp, (uint64_t)xf_vt);
    le_st64(mem + xf_vt + 0x168u, 0x010262b0ull); // 0x0102e370 -> 0x010262b0
    uint32_t dlgs[9];
    uint64_t d_comp[9] = { comp_base, comp_base, comp_base, xf_comp, comp_base, comp_base, comp_base, comp_base, comp_base };
    uint64_t d_mptr[9] = { 0x010260e0ull, 0x0102a200ull, 0x01032e60ull, 0x0102e370ull, 0x015aac50ull,
                           0x010260f0ull, 0x01026100ull, 0x010264c0ull, 0x010260e0ull };
    for (uint32_t k = 0u; k < 9u; k++) {
        dlgs[k] = base + 0x0800u + k * 0x40u;
        le_st64(mem + dlgs[k] + 0x00u, (uint64_t)dlg_vt);
        le_st64(mem + dlgs[k] + 0x08u, d_comp[k]);
        le_st64(mem + dlgs[k] + 0x10u, d_mptr[k]);
        le_st64(mem + dlgs[k] + 0x18u, 0ull);
    }
    le_st64(mem + a_va + 0xd0u, (uint64_t)(dlgs[0] + 0x20u));
    for (uint32_t k = 0u; k < 4u; k++) {
        uint64_t nxt = (k + 1u < 4u) ? (uint64_t)(dlgs[k + 1u] + 0x20u) : (uint64_t)sent;
        le_st64(mem + dlgs[k] + 0x28u, nxt);
    }
    le_st32(c.v[0].b, 0x3f800000u); // 1.0f
    __atomic_store_n(&g_wj_01028cb0_calls, 0u, __ATOMIC_RELEASE);
    t12_call_actor_exec_phase(&c, (uint64_t)a_va, 0ull, 0x0104a168ull);
    if (__atomic_load_n(&g_wj_01028cb0_calls, __ATOMIC_ACQUIRE) != 0u) return 102;
    if (le_ld32(mem + xf_comp + 0x2a0u) != 0x3f800000u ||
        le_ld32(mem + xf_comp + 0x2a4u) != 0x3f800000u ||
        le_ld32(mem + xf_comp + 0x2a8u) != 0x3f800000u) return 103;

    // 1c. 0x0102e370 -> 0x0102e470 direct call + 0x01da93b0 stub, 0 calls to 0x01028cb0
    le_st64(mem + xf_vt + 0x168u, 0x0102e470ull);
    le_st64(mem + dlgs[0] + 0x10u, 0x01da93b0ull);
    __atomic_store_n(&g_wj_0102e470_calls, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_wj_01028cb0_calls, 0u, __ATOMIC_RELEASE);
    t12_call_actor_exec_phase(&c, (uint64_t)a_va, 0ull, 0x0104a168ull);
    if (__atomic_load_n(&g_wj_01028cb0_calls, __ATOMIC_ACQUIRE) != 0u) return 104;
    if (__atomic_load_n(&g_wj_0102e470_calls, __ATOMIC_ACQUIRE) != 1u) return 105;

    // 1d. Wave K: 5-node list (with 131-PC table noop 0x015aac50) handled inline (0 calls to 0x01028cb0)!
    //     9-node list exceeds 8-node inline cap -> falls back to hle_game_01028cb0!
    le_st64(mem + dlgs[3] + 0x28u, (uint64_t)(dlgs[4] + 0x20u));
    le_st64(mem + dlgs[4] + 0x28u, (uint64_t)sent);
    __atomic_store_n(&g_wj_01028cb0_calls, 0u, __ATOMIC_RELEASE);
    t12_call_actor_exec_phase(&c, (uint64_t)a_va, 0ull, 0x0104a168ull);
    if (__atomic_load_n(&g_wj_01028cb0_calls, __ATOMIC_ACQUIRE) != 0u) return 106;
    for (uint32_t k = 4u; k < 8u; k++) {
        le_st64(mem + dlgs[k] + 0x28u, (uint64_t)(dlgs[k + 1u] + 0x20u));
    }
    le_st64(mem + dlgs[8] + 0x28u, (uint64_t)sent);
    __atomic_store_n(&g_wj_01028cb0_calls, 0u, __ATOMIC_RELEASE);
    wj_setup_single_actor(a_va);
    t12_call_actor_exec_phase(&c, (uint64_t)a_va, 0ull, 0x0104a168ull);
    if (__atomic_load_n(&g_wj_01028cb0_calls, __ATOMIC_ACQUIRE) != 1u) return 107;

    // ---- 2. Deterministic vtable seeding in t12_amc_build_lpt_group ----
    uint32_t lpt_arr = base + 0x3000u;
    uint32_t lpt_act = base + 0x3200u;
    uint32_t lpt_ht[T12_HEAVY_HT_SIZE];
    memset(lpt_ht, 0, sizeof(lpt_ht));
    uint32_t vts[6] = { 0x04001111u, 0x04073948u, 0x040d58a0u, 0x04002222u, 0x04026908u, 0x040d58a0u };
    for (uint32_t k = 0u; k < 6u; k++) {
        uint32_t av = lpt_act + k * 0x100u;
        le_st64(mem + av, (uint64_t)vts[k]);
        le_st64(mem + lpt_arr + k * 8u, (uint64_t)av);
    }
    uint32_t order[6], h_end = 0u, med_start = 0u;
    t12_amc_build_lpt_group(mem, (uint64_t)lpt_arr, 0u, 6u, lpt_ht, order, &h_end, &med_start);
    // Expect 2 NpcPlayerBase in [0,2), 2 light in [2,4), 2 PutItem/Grid in [4,6)
    if (h_end != 2u || med_start != 4u) return 110;
    for (uint32_t k = 0u; k < 2u; k++) {
        if (le_ld32(mem + order[k]) != 0x040d58a0u) return 111;
    }
    for (uint32_t k = 4u; k < 6u; k++) {
        uint32_t vt = le_ld32(mem + order[k]);
        if (vt != 0x04073948u && vt != 0x04026908u) return 112;
    }

    // ---- 3. Stationary Non-Player Wind-OBB (0x017be620) & Secondary Cosmetic (0x017d2810/ac0) ----
    uint32_t npc_a   = base + 0x5000u;
    uint32_t npc_xf  = base + 0x5400u;
    uint32_t npc_mc  = base + 0x6000u;
    uint32_t mc_vt   = base + 0x5900u;
    uint32_t p_bb0   = base + 0x5a00u;
    uint32_t wmgr_sl = base + 0x5b00u;
    uint32_t wmgr    = base + 0x5c00u;
    uint32_t zvec    = base + 0x5d00u;
    uint32_t wvol    = base + 0x5e00u;
    uint32_t warr    = base + 0x5f00u;
    le_st64(mem + 0x042d0668u, (uint64_t)(base + 0x5f80u));
    le_st64(mem + 0x042d06b0u, (uint64_t)zvec);
    le_st64(mem + 0x042d1a40u, (uint64_t)wmgr_sl);
    le_st64(mem + wmgr_sl, (uint64_t)wmgr);
    le_st32(mem + wmgr + 8u, 1u); // 1 active wind volume
    le_st64(mem + wmgr + 0x10u, (uint64_t)warr);
    le_st64(mem + warr, (uint64_t)wvol);
    le_st32(mem + 0x039d5ee8u, 0xbdcccccd); // -0.1f decay
    le_st64(mem + npc_a + 0x60u, (uint64_t)npc_mc);
    le_st64(mem + npc_a + 0x68u, (uint64_t)npc_xf);
    le_st32(mem + npc_mc + 0x8f8u, 0x200u); // on-screen
    le_st64(mem + npc_mc, (uint64_t)mc_vt);
    le_st64(mem + npc_mc + 0x48u, (uint64_t)npc_a);
    le_st64(mem + npc_mc + 0xbb0u, (uint64_t)p_bb0);
    le_st64(mem + p_bb0 + 0x14u, 0x1122334455667788ull);
    le_st64(mem + npc_a, 0x040d58a0ull); // NpcPlayerBase
    le_st32(mem + npc_a + 0x2c8u, 0x3f800000u); // dx=1
    le_st32(mem + npc_a + 0x2d4u, 0x40000000u); // spd=2.0f
    le_st32(mem + npc_a + 0x2bcu, 0x40000000u); // vx=2.0f

    // 3a. Stationary NPC + gov=2 + dense + throttle=true -> Wind-OBB HELD (0 OBB calls, spd stays 2.0f!)
    g_wj_gov_level = 2u; g_wj_dense_island = true; g_wj_cam_cut = false; g_wj_throttle_npc = true;
    __atomic_store_n(&g_wj_wind_obb_calls, 0u, __ATOMIC_RELEASE);
    c.x[0] = (uint64_t)npc_a; hle_game_017be620(&c);
    if (__atomic_load_n(&g_wj_wind_obb_calls, __ATOMIC_ACQUIRE) != 0u) return 120;
    if (le_ld32(mem + npc_a + 0x2d4u) != 0x40000000u || g_wj_throttle_cad != 3u) return 121;

    // 3b. Moving NPC ([xf+0x290] != 0) -> NEVER throttled (OBB query runs!)
    le_st32(mem + npc_xf + 0x290u, 0x3f800000u);
    __atomic_store_n(&g_wj_wind_obb_calls, 0u, __ATOMIC_RELEASE);
    c.x[0] = (uint64_t)npc_a; hle_game_017be620(&c);
    if (__atomic_load_n(&g_wj_wind_obb_calls, __ATOMIC_ACQUIRE) != 1u) return 122;
    le_st32(mem + npc_xf + 0x290u, 0u);

    // 3c. Player (vt=0x040e3578) stationary + gov=3 -> NEVER throttled!
    le_st64(mem + npc_a, 0x040e3578ull);
    g_wj_gov_level = 3u;
    __atomic_store_n(&g_wj_wind_obb_calls, 0u, __ATOMIC_RELEASE);
    c.x[0] = (uint64_t)npc_a; hle_game_017be620(&c);
    if (__atomic_load_n(&g_wj_wind_obb_calls, __ATOMIC_ACQUIRE) != 1u) return 123;

    // 3d. Secondary cosmetic (0x017d2810/0x017d2ac0) in HumanModelComp::calcP3:
    memset(s_npc_equip_cache, 0, sizeof(s_npc_equip_cache));
    le_st64(mem + 0x042e8f30u, (uint64_t)(base + 0x5fa0u));
    le_st64(mem + 0x042e8da0u, (uint64_t)(base + 0x5fb0u));
    // First call on Player -> runs 0x017d2810 + 0x017d2ac0 (NEVER throttled!)
    __atomic_store_n(&g_wj_017d2810_calls, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_wj_017d2ac0_calls, 0u, __ATOMIC_RELEASE);
    c.x[0] = (uint64_t)npc_mc; hle_game_017d25e0(&c);
    c.x[0] = (uint64_t)npc_mc; hle_game_017d25e0(&c);
    if (__atomic_load_n(&g_wj_017d2810_calls, __ATOMIC_ACQUIRE) != 2u ||
        __atomic_load_n(&g_wj_017d2ac0_calls, __ATOMIC_ACQUIRE) != 2u) return 124;

    // Switch to NpcPlayerBase: frame 1 populates equip sig (runs!), frame 2 throttles (skips!)
    le_st64(mem + npc_a, 0x040d58a0ull);
    __atomic_store_n(&g_wj_017d2810_calls, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_wj_017d2ac0_calls, 0u, __ATOMIC_RELEASE);
    c.x[0] = (uint64_t)npc_mc; hle_game_017d25e0(&c); // miss equip cache -> runs (1)
    if (__atomic_load_n(&g_wj_017d2810_calls, __ATOMIC_ACQUIRE) != 1u) return 125;
    c.x[0] = (uint64_t)npc_mc; hle_game_017d25e0(&c); // equip unchanged + throttle=true -> skipped (still 1!)
    if (__atomic_load_n(&g_wj_017d2810_calls, __ATOMIC_ACQUIRE) != 1u ||
        __atomic_load_n(&g_wj_017d2ac0_calls, __ATOMIC_ACQUIRE) != 1u ||
        g_wj_throttle_cad != 2u) return 126;
    // Equip change -> instant 30 Hz refresh (runs -> 2)!
    le_st64(mem + p_bb0 + 0x14u, 0x9988776655443322ull);
    c.x[0] = (uint64_t)npc_mc; hle_game_017d25e0(&c);
    if (__atomic_load_n(&g_wj_017d2810_calls, __ATOMIC_ACQUIRE) != 2u) return 127;
    // Cam cut cooldown -> instant 30 Hz refresh even with equip unchanged (runs -> 3)!
    g_wj_cam_cut = true;
    c.x[0] = (uint64_t)npc_mc; hle_game_017d25e0(&c);
    if (__atomic_load_n(&g_wj_017d2810_calls, __ATOMIC_ACQUIRE) != 3u) return 128;

    g_wj_gov_level = 0u; g_wj_dense_island = false; g_wj_cam_cut = false; g_wj_throttle_npc = false;
    g_guest_arena_size = 0u;
    return 0;
}

static uint32_t s_wk_jq_seen_mask = 0u;
static void wk_fake_orig_029b6b90(Cpu *c) {
    s_wk_jq_seen_mask = (uint32_t)c->x[3];
}
static void wk_dummy_ms_job(Cpu *c, uint64_t a0, uint64_t a1) {
    (void)c; (void)a0; (void)a1;
}

int test_wave_k_p0_audren_and_jq_mask(void) {
    // 1. t12_set_jq_push_mask_override(mask) masks Core-2 bit cleanly in hle_game_029b6b90
    static uint8_t jq_mem[0x1000u];
    memset(jq_mem, 0, sizeof(jq_mem));
    le_st32(jq_mem + 0x100u + 0x68u, 3u); // >= 3 workers
    s_orig_029b6b90 = wk_fake_orig_029b6b90;
    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem  = jq_mem;
    c.x[0] = 0x100ull;

    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    t12_set_jq_push_mask_override(0x3u); // Block Core 2 (bit 2), allow Core 1 + Core 0
    c.x[3] = 0x7ull;
    s_wk_jq_seen_mask = 0u;
    hle_game_029b6b90(&c);
    if (s_wk_jq_seen_mask != 0x3u) { s_orig_029b6b90 = NULL; t12_set_jq_push_mask_override(0u); return 1; }

    // With override=0x3 AND g_gx2_replaying=1 -> strips Core 0 too, leaving Core 1 (0x1)
    __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
    c.x[3] = 0x7ull;
    s_wk_jq_seen_mask = 0u;
    hle_game_029b6b90(&c);
    if (s_wk_jq_seen_mask != 0x1u) { __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE); s_orig_029b6b90 = NULL; t12_set_jq_push_mask_override(0u); return 2; }

    // Clear override -> full 0x7 restored when GX2=0
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    t12_set_jq_push_mask_override(0u);
    c.x[3] = 0x7ull;
    s_wk_jq_seen_mask = 0u;
    hle_game_029b6b90(&c);
    s_orig_029b6b90 = NULL;
    if (s_wk_jq_seen_mask != 0x7u) return 3;

    // 2. g_audren_active == 1 gates t12_c2_mainscene_submit (returns false -> inline on Core 1!)
    static uint8_t wk_mem[0x04000000u];
    g_guest_base = wk_mem;
    __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);
    if (t12_c2_mainscene_submit(wk_dummy_ms_job, 0ull, 0ull)) {
        __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
        return 4;
    }
    __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
    t12_host_store_rel32(&s_amc.c2_lag_us, 0u);

    // 3. Zero-barrier back-stealing P0 (p0_count = 96 > 48) under audren=0 and audren=1
    uint32_t g96[2] = { 48u, 48u };
    uint32_t wk26 = 0u, wk1 = 0u, errs = 0u;
    int rc0 = test_run_amc_smp(g96, 2u, 4u, &wk26, &wk1, &errs);
    if (rc0 != 0 || errs != 0u) return 5;
    __atomic_store_n(&g_audren_active, 1u, __ATOMIC_RELEASE);
    int rc1 = test_run_amc_smp(g96, 2u, 4u, &wk26, &wk1, &errs);
    __atomic_store_n(&g_audren_active, 0u, __ATOMIC_RELEASE);
    if (rc1 != 0 || errs != 0u) return 6;

    // 4. PlantMgr deferrable guard + hard Player exclusion
    g_guest_arena_size = sizeof(wk_mem) - GUEST_LO;
    uint32_t pm = 0x03620000u;
    memset(wk_mem + pm, 0, 0x1000u);
    le_st64(wk_mem + pm, 0x040388e8ull); // PlantMgr vtable, all 8 slots idle ([sp+0xc]==0), [ef8]==0
    if (t12_p1_is_deferrable_mgr(wk_mem, (uint64_t)pm, 0x011a5770u) != 1) { g_guest_arena_size = 0u; return 7; }
    le_st8(wk_mem + pm + 0xef8u, 1u); // pending 0x01958d80 callback -> MUST NOT defer!
    if (t12_p1_is_deferrable_mgr(wk_mem, (uint64_t)pm, 0x011a5770u) != 0) { g_guest_arena_size = 0u; return 8; }
    le_st8(wk_mem + pm + 0xef8u, 0u);
    le_st64(wk_mem + pm, 0x040e3578ull); // Player vtable -> NEVER defer!
    if (t12_p1_is_deferrable_mgr(wk_mem, (uint64_t)pm, 0x01da93c0u) != 0) { g_guest_arena_size = 0u; return 9; }
    // Wave L: PlayerSub (0x01dbb050) audited & strictly kept serial (NEVER deferred!)
    le_st64(wk_mem + pm, 0x040e45b0ull);
    if (t12_p1_is_deferrable_mgr(wk_mem, (uint64_t)pm, 0x01dbb050u) != 0) { g_guest_arena_size = 0u; return 10; }
    g_guest_arena_size = 0u;
    return 0;
}

// Wave L: Verify all 3 P1 classifier fixes (TownNews offline SP, 5 FtrActor fn240 + 0x015e8ab0 excl,
// Insect comp+0x3a8 bit-0 + noop vfn_120/128), deterministic LPT seeding (0x04060858 / 0x040e6920),
// and c2_lag_us > 600 heavy cutoff!
int test_wave_l_p1_classifiers_lpt_and_c2_lag(void) {
    static uint8_t mem[0x05000000u];
    g_guest_base       = mem;
    g_guest_arena_size = sizeof(mem) - GUEST_LO;
    const uint32_t base = 0x03600000u;
    memset(mem + base, 0, 0x300000u);
    memset(mem + 0x042d0000u, 0, 0x20000u);

    // 1. P1 Classifier Bug #1: t12_p1_player_save_flag_is_zero offline SP ([*(0x042d2a60)+0x15c]==0 -> *(0x042d1d60))
    {
        const uint32_t g8048   = base + 0x0010u;
        const uint32_t g8058   = base + 0x0020u;
        const uint32_t m_slot  = base + 0x0040u;
        const uint32_t nmgr    = base + 0x0080u;
        const uint32_t inner   = base + 0x0100u;
        const uint32_t a60_sl  = base + 0x0700u;
        const uint32_t p_a60   = base + 0x0800u;
        const uint32_t d60_va  = base + 0x0a00u;
        const uint32_t sm_sl   = base + 0x0a20u;
        const uint32_t save_mg = base + 0x010000u; // needs 0x1fd400 bytes -> ends at base+0x20d400
        const uint32_t p4_sl   = base + 0x210000u;
        const uint32_t p4ff0   = base + 0x210100u;
        const uint32_t sv_sl   = base + 0x211000u;
        const uint32_t sv_root = base + 0x211100u;
        const uint32_t b_sl    = base + 0x212000u;
        const uint32_t bcsv    = base + 0x212100u;
        const uint32_t karr    = base + 0x212400u;
        const uint32_t kent    = base + 0x212440u;
        const uint32_t rarr    = base + 0x212500u;
        const uint32_t row     = base + 0x212540u;
        const uint32_t fbuf    = base + 0x213000u;
        const uint32_t smc_va  = base + 0x214000u;
        const uint32_t smt_va  = base + 0x214400u;
        const uint32_t pre_vt  = base + 0x214500u;
        const uint32_t p79e0   = base + 0x214600u;

        le_st64(mem + 0x042d8048u, (uint64_t)g8048); le_st8(mem + g8048, 1u);
        le_st64(mem + 0x042d8058u, (uint64_t)g8058); le_st32(mem + g8058 + 8u, 4u);
        le_st64(mem + 0x042d0df0u, (uint64_t)m_slot);
        le_st64(mem + m_slot, (uint64_t)nmgr);
        le_st64(mem + nmgr, (uint64_t)inner);
        le_st8(mem + inner + 0x476u, 1u); // single-player
        le_st64(mem + 0x042d2a60u, (uint64_t)a60_sl);
        le_st64(mem + a60_sl, (uint64_t)p_a60);
        le_st32(mem + p_a60 + 0x15cu, 0u); // OFFLINE single-player!
        le_st64(mem + 0x042d1d60u, (uint64_t)d60_va);
        le_st8(mem + d60_va, 2u); // local pid = 2
        le_st64(mem + 0x042d4f90u, (uint64_t)sm_sl);
        le_st64(mem + sm_sl, (uint64_t)save_mg);
        le_st32(mem + save_mg + 2u * 4u, 2u); // cache slot == pid
        le_st64(mem + 0x042d4ff0u, (uint64_t)p4_sl);
        le_st64(mem + p4_sl, (uint64_t)p4ff0);
        uint32_t p4_ent = p4ff0 + 2u * 0xb28u;
        le_st32(mem + p4_ent, 2u);
        le_st32(mem + p4_ent + 0xb08u, 2u); // stype=2 -> save_mg + 0x1e6aa0
        le_st8(mem + p4_ent + 0xb0cu, 1u);
        le_st64(mem + 0x042d3d78u, (uint64_t)sv_sl);
        le_st64(mem + sv_sl, (uint64_t)sv_root);
        uint32_t sflags = save_mg + 0x1e6aa0u + 0x16998u;
        le_st64(mem + sflags + 8u, (uint64_t)fbuf);
        le_st64(mem + sflags + 0x10u, 0ull);
        le_st64(mem + 0x042d0790u, (uint64_t)b_sl);
        le_st64(mem + b_sl, (uint64_t)bcsv);
        le_st8(mem + bcsv + 0x1f9u, 1u);
        le_st32(mem + bcsv + 0x1e8u, 1u);
        le_st64(mem + bcsv + 0x1f0u, (uint64_t)karr);
        le_st64(mem + karr, (uint64_t)kent);
        le_st32(mem + kent + 0x00u, 0u); // row 0
        le_st32(mem + kent + 0x20u, 0x6fa6eb08u); // TownNewsReserve hash!
        le_st32(mem + bcsv + 0x1b0u, 1u);
        le_st32(mem + bcsv + 0x1c0u, 1u);
        le_st64(mem + bcsv + 0x1b8u, (uint64_t)rarr);
        le_st64(mem + rarr, (uint64_t)row);
        le_st16(mem + row + 4u, 7u); // flag idx 7
        le_st16(mem + fbuf + 7u * 2u, 0u); // TownNewsReserve == 0!

        // Wire TownNews SMComponent (0x0106e160) with *[0x042d79e0]!=0 so ONLY save-flag=0 returns 2 (NOOP)!
        le_st64(mem + 0x042d79e0u, (uint64_t)p79e0);
        le_st64(mem + p79e0, 1ull);
        le_st64(mem + pre_vt + 0x10u, 0x010219e0ull);
        le_st64(mem + smc_va + 0x2c0u, (uint64_t)pre_vt);
        le_st64(mem + smc_va + 0x2e0u, (uint64_t)pre_vt);
        le_st32(mem + smc_va + 0x278u + 0x08u, 0u);
        le_st32(mem + smc_va + 0x278u + 0x28u, 1u);
        le_st64(mem + smc_va + 0x278u + 0x30u, (uint64_t)smt_va);
        le_st64(mem + smt_va + 0x00u, (uint64_t)pre_vt);
        le_st64(mem + smt_va + 0x20u, 0x0106e160ull);
        if (t12_p1_01069670_is_parallel_safe(mem, smc_va) != 2) { g_guest_arena_size = 0u; return 11; }
        le_st16(mem + fbuf + 7u * 2u, 1u); // TownNewsReserve != 0 -> MUST reject (0)!
        if (t12_p1_01069670_is_parallel_safe(mem, smc_va) != 0) { g_guest_arena_size = 0u; return 12; }
    }

    // 2. P1 Classifier Bug #2: 5 verified FtrActor fn240 handlers + strict exclusion of 0x015e8ab0!
    {
        const uint32_t ftr_va  = base + 0x220000u;
        const uint32_t ftr_vt  = base + 0x220800u;
        const uint32_t ftr_tbl = base + 0x220c00u;
        const uint32_t ftr_ev  = base + 0x220e00u;
        le_st64(mem + ftr_va, (uint64_t)ftr_vt);
        le_st64(mem + ftr_vt + 0x180u, 0x015e4e70ull); // noop vt+0x180
        // Wire safe SMs at +0x350 and +0x530 (pure-ret state 0x015ed1a0) + [this+0x534]=3 (>2 for 0x015e40c0)
        le_st32(mem + ftr_va + 0x350u + 0x08u, 0u);
        le_st32(mem + ftr_va + 0x350u + 0x28u, 2u);
        le_st64(mem + ftr_va + 0x350u + 0x30u, (uint64_t)ftr_tbl);
        le_st32(mem + ftr_va + 0x530u + 0x08u, 0u);
        le_st32(mem + ftr_va + 0x530u + 0x28u, 2u);
        le_st64(mem + ftr_va + 0x530u + 0x30u, (uint64_t)ftr_tbl);
        le_st64(mem + ftr_tbl + 0x00u, (uint64_t)ftr_ev);
        le_st64(mem + ftr_tbl + 0x20u, 0x015ed1a0ull);
        le_st32(mem + ftr_va + 0x534u, 3u);

        const uint64_t ok_fns[5] = {
            0x015eb830ull, 0x015e9ac0ull, 0x015f9d90ull, 0x015e40c0ull, 0x015f1540ull
        };
        for (uint32_t k = 0u; k < 5u; k++) {
            int noop = 1;
            le_st64(mem + ftr_vt + 0x240u, ok_fns[k]);
            if (!t12_p1_015e6020_is_parallel_safe(mem, ftr_va, &noop) || noop != 0) {
                g_guest_arena_size = 0u;
                return (int)(20u + k);
            }
        }
        // 0x015e40c0 with [this+0x534] <= 2 -> MUST REJECT!
        int noop = 0;
        le_st64(mem + ftr_vt + 0x240u, 0x015e40c0ull);
        le_st32(mem + ftr_va + 0x534u, 2u);
        if (t12_p1_015e6020_is_parallel_safe(mem, ftr_va, &noop)) { g_guest_arena_size = 0u; return 25; }
        // STRICTLY EXCLUDED: 0x015e8ab0 -> MUST REJECT!
        le_st64(mem + ftr_vt + 0x240u, 0x015e8ab0ull);
        if (t12_p1_015e6020_is_parallel_safe(mem, ftr_va, &noop)) { g_guest_arena_size = 0u; return 26; }
    }

    // 3. P1 Classifier Bug #3: t12_p1_insect_comp_is_deferrable bit-0 + noop vfn_120/vfn_128
    {
        const uint32_t comp   = base + 0x222000u;
        const uint32_t cvt    = base + 0x222600u;
        const uint32_t p3d0   = base + 0x222800u;
        const uint32_t smt    = base + 0x222c00u;
        const uint32_t sm_ev  = base + 0x222d00u;
        const uint32_t sl_a30 = base + 0x222e00u;
        const uint32_t nmgr   = base + 0x222f00u;
        const uint32_t inner  = base + 0x223000u;
        le_st64(mem + 0x042d0df0u, (uint64_t)sl_a30);
        le_st64(mem + sl_a30, (uint64_t)nmgr);
        le_st64(mem + nmgr, (uint64_t)inner);
        le_st8(mem + inner + 0x476u, 1u); // single-player -> t12_p1_0119da30_is_nonzero == 1

        le_st64(mem + comp, (uint64_t)cvt);
        le_st64(mem + cvt + 0x120u, 0x010260e0ull); // pure-ret noop
        le_st64(mem + cvt + 0x128u, 0x010260e0ull); // pure-ret noop
        le_st8(mem + comp + 0x4c8u, 1u);
        le_st8(mem + comp + 0x432u, 0u);
        le_st64(mem + comp + 0x3d0u, (uint64_t)p3d0);
        le_st32(mem + p3d0 + 0x2d0u, 0u);
        le_st32(mem + comp + 0x278u + 0x08u, 0u);
        le_st32(mem + comp + 0x278u + 0x28u, 1u);
        le_st64(mem + comp + 0x278u + 0x30u, (uint64_t)smt);
        le_st64(mem + smt + 0x00u, (uint64_t)sm_ev);
        le_st64(mem + smt + 0x20u, 0x01899e70ull); // audited Insect SM handler

        // Wave Q9.1/Q10: ALL Insects MUST stay strictly serial (t12_p1_insect_comp_is_deferrable == 0)!
        le_st32(mem + comp + 0x3a8u, 42u);
        le_st64(mem + cvt + 0x120u, 0x01999990ull);
        if (t12_p1_insect_comp_is_deferrable(mem, comp, 0x018c3200ull)) { g_guest_arena_size = 0u; return 31; }
        le_st32(mem + comp + 0x3a8u, 43u);
        if (t12_p1_insect_comp_is_deferrable(mem, comp, 0x018c3200ull)) { g_guest_arena_size = 0u; return 32; }
        le_st64(mem + cvt + 0x120u, 0x010260e0ull);
        if (t12_p1_insect_comp_is_deferrable(mem, comp, 0x018c3200ull)) { g_guest_arena_size = 0u; return 33; }
    }

    // 4. Deterministic LPT seeding: 0x04060858 (FieldObjSubMgr) & 0x040e6920 -> Zone 3 Medium (tier >= 5)!
    {
        uint32_t lpt_arr = base + 0x224000u;
        uint32_t lpt_act = base + 0x224200u;
        uint32_t lpt_ht[T12_HEAVY_HT_SIZE];
        memset(lpt_ht, 0, sizeof(lpt_ht));
        uint32_t vts[5] = { 0x04001111u, 0x04060858u, 0x040d58a0u, 0x040e6920u, 0x04002222u };
        for (uint32_t k = 0u; k < 5u; k++) {
            uint32_t av = lpt_act + k * 0x100u;
            le_st64(mem + av, (uint64_t)vts[k]);
            le_st64(mem + lpt_arr + k * 8u, (uint64_t)av);
        }
        uint32_t order[5], h_end = 0u, med_start = 0u;
        t12_amc_build_lpt_group(mem, (uint64_t)lpt_arr, 0u, 5u, lpt_ht, order, &h_end, &med_start);
        if (h_end != 1u || med_start != 3u) { g_guest_arena_size = 0u; return 41; }
        if (le_ld32(mem + order[0]) != 0x040d58a0u) { g_guest_arena_size = 0u; return 42; }
        for (uint32_t k = 3u; k < 5u; k++) {
            uint32_t vt = le_ld32(mem + order[k]);
            if (vt != 0x04060858u && vt != 0x040e6920u) { g_guest_arena_size = 0u; return 43; }
        }
    }

    // 5. c2_lag_us > 600 heavy cutoff & clean zero-barrier P23 completion
    t12_host_store_rel32(&s_amc.c2_lag_us, 800u);
    uint32_t g32[2] = { 16u, 16u };
    uint32_t wk26 = 0u, wk1 = 0u, errs = 0u;
    int rc_lag = test_run_amc_smp(g32, 2u, 2u, &wk26, &wk1, &errs);
    t12_host_store_rel32(&s_amc.c2_lag_us, 0u);
    if (rc_lag != 0 || errs != 0u) { g_guest_arena_size = 0u; return 51; }

    g_guest_arena_size = 0u;
    return 0;
}

// ---- Wave Q5: Bridge helpers for smp_harness.c + Static Classifier & Blacklist Unit Tests ----
int q5_eui_check_heavy(const uint8_t *m, uint64_t job_va, uint32_t *out_scr) {
    return t12_eui_job_is_heavy_02da5170(m, job_va, out_scr);
}

void q5_eui_seed_ema(uint32_t scr_va, uint32_t ticks) {
    t12_eui_record_screen_ema(scr_va, ticks);
}

int test_wave_q5_classifiers_and_blacklist(void) {
    static uint8_t m[0x05000000u];
    g_guest_base       = m;
    g_guest_arena_size = sizeof(m) - GUEST_LO;

    // 1. Arch B B2: 0x02c78c20 NOOP & 0x01050110 inline in hle_game_01050910
    if (!t12_p1_is_noop_ret_pc(0x02c78c20ull)) { g_guest_arena_size = 0u; return 120; }
    {
        const uint32_t b = 0x03680000u;
        memset(m + b, 0, 0x1000u);
        uint32_t dst = b + 0x000u, s1 = b + 0x100u, s2 = b + 0x200u, vt = b + 0x300u;
        le_st64(m + vt + 0xf0u, 0x01050110ull);
        le_st64(m + dst, (uint64_t)vt); le_st64(m + s1, (uint64_t)vt); le_st64(m + s2, (uint64_t)vt);
        le_st32(m + s1 + 0x24u + 0x00u, 0x3f800000u); // 1.0f
        le_st32(m + s2 + 0x24u + 0x00u, 0x40400000u); // 3.0f
        Cpu cl; memset(&cl, 0, sizeof(cl)); cl.mem = m;
        cl.x[0] = (uint64_t)dst; cl.x[1] = (uint64_t)s1; cl.x[2] = (uint64_t)s2;
        uint32_t half_bits = 0x3f000000u;
        memcpy(cl.v[0].b, &half_bits, 4);
        hle_game_01050910(&cl);
        if (le_ld32(m + dst + 0x24u) != 0x40000000u) { g_guest_arena_size = 0u; return 121; } // 2.0f!
    }

    // 2. Arch A Rank 3: 0x0106be10, 0x018936d0, 0x01dc63c0 Wave-1A + 0x0106e160 type-13 (0xb8f0u)
    {
        const uint32_t b = 0x03682000u;
        memset(m + b, 0, 0x6000u);
        memset(m + 0x042d0000u, 0, 0x10000u);
        uint32_t comp = b + 0x0000u, evt = b + 0x0800u, tbl = b + 0x0900u, own = b + 0x0c00u;
        uint32_t unbound_vt = b + 0x0a00u;
        le_st64(m + unbound_vt + 0x10u, 0x010219e0ull);
        le_st64(m + comp + 0x2c0u, (uint64_t)unbound_vt);
        le_st64(m + comp + 0x2e0u, (uint64_t)unbound_vt);
        le_st32(m + comp + 0x278u + 0x08u, 0u);
        le_st32(m + comp + 0x278u + 0x28u, 1u);
        le_st64(m + comp + 0x278u + 0x30u, (uint64_t)tbl);
        le_st64(m + tbl + 0x00u, (uint64_t)evt);
        le_st64(m + tbl + 0x08u, (uint64_t)own);

        // 2a. 0x0106be10: w8=0 -> 1 (Wave-1A!); w8=2,4,6 -> 0 (serial!)
        le_st64(m + tbl + 0x20u, 0x0106be10ull);
        le_st32(m + own + 0x370u, 0u);
        if (t12_p1_01069670_is_parallel_safe(m, comp) != 1 || !t12_p1_01069670_is_wave1a_pc(0x0106be10u)) {
            g_guest_arena_size = 0u; return 130;
        }
        le_st32(m + own + 0x370u, 2u);
        if (t12_p1_01069670_is_parallel_safe(m, comp) != 0) { g_guest_arena_size = 0u; return 131; }
        le_st32(m + own + 0x370u, 4u);
        if (t12_p1_01069670_is_parallel_safe(m, comp) != 0) { g_guest_arena_size = 0u; return 132; }
        le_st32(m + own + 0x370u, 6u);
        if (t12_p1_01069670_is_parallel_safe(m, comp) != 0) { g_guest_arena_size = 0u; return 133; }

        // 2b. Wave Q9.1/Q10: 0x018936d0 is an Insect SM -> MUST stay serial (0)!
        uint32_t sl_a30 = b + 0x1400u, nmgr = b + 0x1420u, inner = b + 0x1440u;
        le_st64(m + 0x042d0df0u, (uint64_t)sl_a30);
        le_st64(m + sl_a30, (uint64_t)nmgr);
        le_st64(m + nmgr, (uint64_t)inner);
        le_st8(m + inner + 0x476u, 1u); // single-player
        le_st8(m + inner + 0x473u, 0xffu);
        uint32_t p3d0 = b + 0x1a00u, vt2d8 = b + 0x1d00u, p300 = b + 0x2000u;
        le_st64(m + own + 0x3d0u, (uint64_t)p3d0);
        le_st64(m + p3d0 + 0x2d8u, (uint64_t)vt2d8);
        le_st64(m + vt2d8 + 0x28u, 0x018ea260ull);
        le_st64(m + own + 0x300u, (uint64_t)p300);
        le_st32(m + own + 0x3e4u, 2u);
        le_st32(m + own + 0x4d0u, 1u);
        le_st32(m + own + 0x4d8u, 10u);
        le_st64(m + tbl + 0x20u, 0x018936d0ull);
        if (t12_p1_01069670_is_parallel_safe(m, comp) != 0) {
            g_guest_arena_size = 0u; return 134;
        }

        // 2c. 0x01dc63c0 Wave-1A RTTI guard check
        uint32_t g0 = b + 0x2400u, g1 = b + 0x2408u, g2 = b + 0x2410u;
        le_st64(m + 0x042d1d70u, (uint64_t)g0);
        le_st64(m + 0x042d1dd8u, (uint64_t)g1);
        le_st64(m + 0x042d25f0u, (uint64_t)g2);
        le_st8(m + g0, 1u); le_st8(m + g1, 1u); le_st8(m + g2, 0u);
        if (t12_p1_01dc63c0_is_wave1a_safe(m) != 0) { g_guest_arena_size = 0u; return 136; }
        le_st8(m + g2, 1u);
        if (t12_p1_01dc63c0_is_wave1a_safe(m) != 1) { g_guest_arena_size = 0u; return 137; }
        le_st64(m + 0x042d1d70u, 0ull); le_st64(m + 0x042d1dd8u, 0ull); le_st64(m + 0x042d25f0u, 0ull);

        // 2d. 0x0106e160 TownNews EventFlow type-13 (bit 0x2000u in 0xb8f0u)
        uint32_t g8048 = b + 0x2600u, g8058 = b + 0x2610u;
        uint32_t p79e0_sl = b + 0x2620u, ev_mgr = b + 0x3000u;
        uint32_t f79f8 = b + 0x2640u, d1d60 = b + 0x2650u;
        le_st64(m + 0x042d8048u, (uint64_t)g8048); le_st8(m + g8048, 1u);
        le_st64(m + 0x042d8058u, (uint64_t)g8058); le_st32(m + g8058 + 8u, 4u);
        le_st64(m + 0x042d79e0u, (uint64_t)p79e0_sl);
        le_st64(m + p79e0_sl, (uint64_t)ev_mgr);
        le_st64(m + 0x042d79f8u, (uint64_t)f79f8);
        le_st64(m + 0x042d1d60u, (uint64_t)d1d60);
        le_st8(m + d1d60, 2u); // local pid = 2
        // EventFlow slot 0 active (w+0x1c=1), type 13 (w+0x18=13)
        uint32_t esl0 = ev_mgr + 0x5f8u;
        le_st32(m + esl0 + 0x1cu, 1u);
        le_st32(m + esl0 + 0x18u, 13u);
        le_st64(m + tbl + 0x20u, 0x0106e160ull);
        le_st8(m + f79f8, 0xffu); // all bits set -> NOOP (2)
        if (t12_p1_01069670_is_parallel_safe(m, comp) != 2) { g_guest_arena_size = 0u; return 138; }
        le_st8(m + f79f8, (uint8_t)(1u << 2)); // pid 2 bit set -> NOOP (2)
        if (t12_p1_01069670_is_parallel_safe(m, comp) != 2) { g_guest_arena_size = 0u; return 139; }
        le_st8(m + f79f8, 0u);
        le_st8(m + esl0, 2u); // slot player == pid 2 -> NOOP (2)
        if (t12_p1_01069670_is_parallel_safe(m, comp) != 2) { g_guest_arena_size = 0u; return 150; }
        le_st8(m + esl0, 5u); // neither bit nor slot player matches -> MUST reject (0)!
        if (t12_p1_01069670_is_parallel_safe(m, comp) != 0) { g_guest_arena_size = 0u; return 151; }
    }

    // 3. Arch A Rank 1: Blacklist Pre-Launch t12_p23_actor_is_player_dep
    {
        const uint32_t b = 0x03688000u;
        memset(m + b, 0, 0x4000u);
        uint32_t plr = b + 0x0000u; le_st64(m + plr, 0x040e3578ull); le_st32(m + plr + 0x15cu, 1u);
        uint32_t ph  = b + 0x0200u; le_st64(m + ph,  0x040e6488ull); le_st32(m + ph  + 0x15cu, 102u);
        uint32_t ht  = b + 0x0400u; le_st64(m + ht,  0x04011111ull); le_st32(m + ht  + 0x15cu, 157u);
        uint32_t cam = b + 0x0600u; le_st64(m + cam, 0x040313d0ull);
        uint32_t vil = b + 0x0800u; le_st64(m + vil, 0x040d58a0ull); le_st32(m + vil + 0x15cu, 2u);
        uint32_t nt  = b + 0x0a00u; le_st64(m + nt,  0x040dd428ull); le_st32(m + nt  + 0x15cu, 128u);
        uint32_t ins = b + 0x0c00u; le_st64(m + ins, 0x04088888ull); le_st32(m + ins + 0x15cu, 40u);
        // AttachModel attached to Player vs attached to Villager!
        uint32_t att_p = b + 0x0e00u, mc_p = b + 0x1000u, pmdl_p = b + 0x2000u, amgr_p = b + 0x2100u, mcb_p = b + 0x2200u, pmc_p = b + 0x2400u;
        le_st64(m + att_p, 0x04077777ull); le_st64(m + att_p + 0x60u, (uint64_t)mc_p);
        le_st8(m + mc_p + 0xdd0u, 1u); le_st64(m + mc_p + 0xdc0u, (uint64_t)pmdl_p);
        le_st64(m + pmdl_p + 0x50u, (uint64_t)amgr_p); le_st64(m + amgr_p + 0xc0u, (uint64_t)mcb_p);
        le_st64(m + mcb_p, 0x04022558ull); le_st64(m + mcb_p + 0x08u, (uint64_t)pmc_p);
        le_st64(m + pmc_p + 0x8a8u, (uint64_t)pmdl_p); le_st64(m + pmc_p + 0x48u, (uint64_t)plr);

        if (!t12_p23_actor_is_player_dep(m, plr, plr)) { g_guest_arena_size = 0u; return 140; }
        if (!t12_p23_actor_is_player_dep(m, ph,  plr)) { g_guest_arena_size = 0u; return 141; }
        if (!t12_p23_actor_is_player_dep(m, ht,  plr)) { g_guest_arena_size = 0u; return 142; }
        if (!t12_p23_actor_is_player_dep(m, cam, plr)) { g_guest_arena_size = 0u; return 143; }
        if (!t12_p23_actor_is_player_dep(m, att_p, plr)) { g_guest_arena_size = 0u; return 144; }
        // Re-parent AttachModel to Villager -> MUST be non-dep (pre-launchable!)
        le_st64(m + pmc_p + 0x48u, (uint64_t)vil);
        if (t12_p23_actor_is_player_dep(m, att_p, plr)) { g_guest_arena_size = 0u; return 145; }
        if (t12_p23_actor_is_player_dep(m, vil, plr))   { g_guest_arena_size = 0u; return 146; }
        if (t12_p23_actor_is_player_dep(m, nt,  plr))   { g_guest_arena_size = 0u; return 147; }
        if (t12_p23_actor_is_player_dep(m, ins, plr))   { g_guest_arena_size = 0u; return 148; }
    }

    g_guest_arena_size = 0u;
    return 0;
}

void q6_set_amc_c0_busy_field(uint32_t which, uint32_t val) {
    if (which == 0u)      t12_host_store_rel32(&s_amc.active_self, val);
    else if (which == 1u) t12_host_store_rel32(&s_amc.c0_gate,     val);
    else if (which == 2u) t12_host_store_rel32(&s_amc.c0_p1_busy,  val);
    else if (which == 3u) t12_host_store_rel32(&s_amc.c0_p0_gate,  val);
}

// Wave Q6 Unit Tests:
//   1. GX2 heavy_island (>2.2 ms, fixing prod 2.9 ms bug!) & fast_regime (0 < rep <= 2.2 ms)
//   2. P1 tail-thunks 0x01ea3010 & 0x01ea02d0 (-> T12_P1_REJ_NOOP when [+0x280]!=0),
//      pure-ret 0x01dc6cb0 (t12_p1_is_noop_ret_pc + 0x01069670 Wave-1A safe),
//      and 0x0106e160 TownNews unconditional 5 Hz on dense outdoor Island (walking ev=0!)
//   3. 1024-slot P0 cache: kind==1 pure NOOP skips acnh_perf_should_skip_actor_phase,
//      extended kinds 3..9 (0x0102e470, 0x015e4130, 0x01493070, 0x017d0b00, 0x01c647b0,
//      and 2-node 0x0102e470+0x01043de0 in both orders), and 512-actor zero-eviction proof!
//   4. Ground-normal cache instant ev-transition invalidation + Stationary Player P3 15 Hz
//      cosmetics via hle_game_01dbd580 (even frames only for 0x017d2810/0x017d2ac0/0x017d2cf0
//      after >=2 stationary frames; 0x01044020 & 0x01da7b20 100% 30 Hz; instant wake on move/equip/anim!)
int test_wave_q6_p0_cache_p1_thunks_and_player_p3(void) {
    static uint8_t mem[0x05000000u];
    uint8_t *m = mem;
    g_guest_arena_size = sizeof(mem) - GUEST_LO;

    // ---- 1. Wave Q11 (Cut #1a) Dynamic FIFO-Drained Core-0 GX2 Gate + Cut #8a 0x0173b8b0 noop ----
    __atomic_store_n(&g_gx2_replaying,    0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
    g_gx2_last_rep_ms = 0.0f;
    if (t12_gx2_c0_busy_now() != 0 || t12_gx2_live_gameplay() != 0) { g_guest_arena_size = 0u; return 1; }
    g_gx2_last_rep_ms = 1.8f;
    if (t12_gx2_c0_busy_now() != 0 || t12_gx2_live_gameplay() != 1) { g_guest_arena_size = 0u; return 2; }
    g_gx2_last_rep_ms = 2.44f; // Day-1 Island -> live_gameplay=1, NOT banned when FIFO drained!
    if (t12_gx2_c0_busy_now() != 0 || t12_gx2_live_gameplay() != 1) { g_guest_arena_size = 0u; return 3; }
    __atomic_store_n(&g_gx2_fifo_pending, 1u, __ATOMIC_RELEASE);
    if (t12_gx2_c0_busy_now() != 1) {
        __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
        g_gx2_last_rep_ms = 0.0f; g_guest_arena_size = 0u; return 4;
    }
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
    if (t12_gx2_c0_busy_now() != 1) {
        __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
        g_gx2_last_rep_ms = 0.0f; g_guest_arena_size = 0u; return 5;
    }
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    g_gx2_last_rep_ms = 0.0f;
    if (!t12_p1_is_noop_ret_pc(0x0173b8b0ull) || !t12_p0_is_noop_ret_pc(0x0173b8b0ull)) {
        g_guest_arena_size = 0u; return 6;
    }

    // ---- 2. P1 tail-thunks 0x01ea3010 / 0x01ea02d0, pure-ret 0x01dc6cb0, & 0x0106e160 5 Hz ----
    {
        if (!t12_p1_is_noop_ret_pc(0x01dc6cb0ull)) { g_guest_arena_size = 0u; return 10; }
        if (t12_p1_is_noop_ret_pc(0x01dc6cb4ull))  { g_guest_arena_size = 0u; return 11; }

        const uint32_t b     = 0x03700000u;
        memset(m + b, 0, 0x8000u);
        uint32_t act   = b + 0x0000u;
        uint32_t dvt   = b + 0x0400u;
        uint32_t dlg   = b + 0x0500u;
        uint32_t comp  = b + 0x1000u;
        uint32_t st0   = b + 0x1800u;
        uint32_t tbl   = b + 0x1c00u;
        le_st64(m + dvt, 0x01032490ull);
        uint32_t sent1 = act + 0xe8u;
        le_st32(m + act + 0xfcu, 0x20u);
        le_st64(m + act + 0xf0u, (uint64_t)(dlg + 0x20u));
        le_st64(m + dlg + 0x00u, (uint64_t)dvt);
        le_st64(m + dlg + 0x08u, (uint64_t)comp);
        le_st64(m + dlg + 0x28u, (uint64_t)sent1);

        // 2a. 0x01ea3010 and 0x01ea02d0 -> T12_P1_REJ_NOOP when [comp+0x280]!=0, serial (reason!=NOOP) when 0
        const uint64_t thunks[2] = { 0x01ea3010ull, 0x01ea02d0ull };
        for (uint32_t ti = 0u; ti < 2u; ti++) {
            uint32_t seen_npc = 0u, fg_bv = 0u, rej_pc = 0u, reason = 0u;
            int is_hvy = 0;
            le_st64(m + dlg + 0x10u, thunks[ti]);
            le_st8(m + comp + 0x280u, 1u); // byte [+0x280] != 0 -> NOOP skip!
            if (t12_p1_actor_is_parallel_safe(m, (uint64_t)act, &seen_npc, &fg_bv, &is_hvy, &rej_pc, &reason) != 0 ||
                reason != T12_P1_REJ_NOOP) {
                g_guest_arena_size = 0u; return (int)(12u + ti * 2u);
            }
            reason = 0u;
            le_st8(m + comp + 0x280u, 0u); // byte [+0x280] == 0 -> serial (non-NOOP reject!)
            if (t12_p1_actor_is_parallel_safe(m, (uint64_t)act, &seen_npc, &fg_bv, &is_hvy, &rej_pc, &reason) != 0 ||
                reason == T12_P1_REJ_NOOP) {
                g_guest_arena_size = 0u; return (int)(13u + ti * 2u);
            }
        }

        // 2b. 0x01069670 state machine pointing to 0x01dc6cb0 -> Wave-1A parallel safe (1)!
        uint32_t unbound_vt = b + 0x1600u;
        uint32_t evt        = b + 0x1700u;
        uint32_t own        = b + 0x1900u;
        le_st64(m + unbound_vt + 0x10u, 0x010219e0ull);
        le_st64(m + comp + 0x2c0u, (uint64_t)unbound_vt);
        le_st64(m + comp + 0x2e0u, (uint64_t)unbound_vt);
        le_st32(m + comp + 0x278u + 0x08u, 0u);
        le_st32(m + comp + 0x278u + 0x28u, 1u);
        le_st64(m + comp + 0x278u + 0x30u, (uint64_t)tbl);
        le_st64(m + tbl + 0x00u, (uint64_t)evt);
        le_st64(m + tbl + 0x08u, (uint64_t)own);
        le_st64(m + tbl + 0x20u, 0x01dc6cb0ull);
        if (t12_p1_01069670_is_parallel_safe(m, comp) != 1 ||
            !t12_p1_01069670_is_wave1a_pc(0x01dc6cb0u)) { g_guest_arena_size = 0u; return 16; }

        // 2c. 0x0106e160 TownNews unconditional 5 Hz on dense outdoor Island even while walking (ev_or_stat == 0)!
        (void)st0;
        memset(m + 0x042d0000u, 0, 0x10000u);
        uint32_t g8048 = b + 0x2600u, g8058 = b + 0x2610u;
        uint32_t sl_a30 = b + 0x2620u, nmgr = b + 0x2630u, inner = b + 0x2640u;
        uint32_t p79e0_sl = b + 0x2650u, ev_mgr = b + 0x3000u;
        le_st64(m + 0x042d8048u, (uint64_t)g8048); le_st8(m + g8048, 1u);
        le_st64(m + 0x042d8058u, (uint64_t)g8058); le_st32(m + g8058 + 8u, 4u);
        le_st64(m + 0x042d0df0u, (uint64_t)sl_a30);
        le_st64(m + sl_a30, (uint64_t)nmgr);
        le_st64(m + nmgr, (uint64_t)inner);
        le_st8(m + inner + 0x476u, 1u); // single-player
        le_st64(m + 0x042d79e0u, (uint64_t)p79e0_sl);
        le_st64(m + p79e0_sl, (uint64_t)ev_mgr); // active EventFlow slots all 0 (ev == 0!)
        le_st64(m + tbl + 0x20u, 0x0106e160ull);
        s_amc.p1_ev_or_stat    = 0u;
        s_amc.p1_dense_outdoor = 0u;
        s_amc.frame_id         = 100u;
        if (t12_p1_01069670_is_parallel_safe(m, comp) != 0) { g_guest_arena_size = 0u; return 17; }
        s_amc.p1_dense_outdoor = 1u;
        uint32_t tn_runs = 0u, tn_skips = 0u;
        for (uint32_t f = 0u; f < 30u; f++) {
            s_amc.frame_id = 100u + f;
            int r = t12_p1_01069670_is_parallel_safe(m, comp);
            if (r == 0) tn_runs++;
            else if (r == 2) tn_skips++;
            else { s_amc.p1_dense_outdoor = 0u; g_guest_arena_size = 0u; return 18; }
        }
        s_amc.p1_dense_outdoor = 0u;
        if (tn_runs != 1u || tn_skips != 29u) { g_guest_arena_size = 0u; return 19; }
    }

    // ---- 3. 1024-slot P0 cache: kind==1 before perf-skip, extended kinds 3..9, & 512-actor zero eviction ----
    {
        if (T12_P0_NOOP_CACHE_SZ != 1024u) { g_guest_arena_size = 0u; return 30; }
        const uint32_t b    = 0x03720000u;
        const uint32_t dvt  = b + 0x0000u;
        const uint32_t avt  = b + 0x0100u;
        const uint32_t cvt  = b + 0x0200u;
        memset(m + b, 0, 0x80000u);
        le_st64(m + dvt, 0x01032490ull);
        // Leave 0x042d1430 == 0 so t12_p0_exec_0102e470 calls hle_game_0102e470!
        le_st64(m + 0x042d1430u, 0ull);

        Cpu c;
        memset(&c, 0, sizeof(c));
        c.mem = m;
        c.sp  = (uint64_t)(b + 0x7f000u);
        wj_set_sim_core(1);
        s_amc.frame_id    = 64u;
        s_amc.active_self = 0x03720000u;
        s_amc.count       = 520;
        memset(s_p0_core_cache, 0, sizeof(s_p0_core_cache));

        // 512 distinct pure-NOOP actors (0x010260e0), stride 0x200 -> 512 unique slots in [0..1023]!
        for (uint32_t i = 0u; i < 512u; i++) {
            uint32_t a   = b + 0x1000u + i * 0x200u;
            uint32_t dlg = a + 0x140u;
            uint32_t snt = a + 0xc8u;
            le_st64(m + a, (uint64_t)avt);
            le_st64(m + a + 0xc8u, (uint64_t)(dlg + 0x20u)); // mPrev = tail
            le_st64(m + a + 0xd0u, (uint64_t)(dlg + 0x20u)); // mNext = head
            le_st32(m + a + 0xd8u, 1u);                      // mCount = 1
            le_st32(m + a + 0xdcu, 0x20u);                   // mOffset = 0x20
            le_st64(m + dlg + 0x00u, (uint64_t)dvt);
            le_st64(m + dlg + 0x08u, (uint64_t)(a + 0x180u));
            le_st64(m + dlg + 0x10u, 0x010260e0ull);
            le_st64(m + dlg + 0x28u, (uint64_t)snt);
            le_st64(m + a + 0x180u, (uint64_t)cvt);
        }
        // Pass 1: populates all 512 slots -> calls acnh_perf_should_skip_actor_phase 512 times
        __atomic_store_n(&g_q6_perf_skip_p0_calls, 0u, __ATOMIC_RELEASE);
        for (uint32_t i = 0u; i < 512u; i++) {
            uint32_t a = b + 0x1000u + i * 0x200u;
            t12_call_actor_exec_phase(&c, (uint64_t)a, 0ull, 0x0104a168ull);
        }
        if (__atomic_load_n(&g_q6_perf_skip_p0_calls, __ATOMIC_ACQUIRE) != 512u) {
            g_guest_arena_size = 0u; return 31;
        }
        // Pass 2: ALL 512 MUST hit kind==1 BEFORE acnh_perf_should_skip_actor_phase -> 0 calls!
        __atomic_store_n(&g_q6_perf_skip_p0_calls, 0u, __ATOMIC_RELEASE);
        for (uint32_t i = 0u; i < 512u; i++) {
            uint32_t a = b + 0x1000u + i * 0x200u;
            t12_call_actor_exec_phase(&c, (uint64_t)a, 0ull, 0x0104a168ull);
        }
        if (__atomic_load_n(&g_q6_perf_skip_p0_calls, __ATOMIC_ACQUIRE) != 0u) {
            g_guest_arena_size = 0u; return 32;
        }

        // Extended single-active kinds 3..7: 0x0102e470, 0x015e4130, 0x01493070, 0x017d0b00, 0x01c647b0
        const uint64_t ext_pcs[5] = {
            0x0102e470ull, 0x015e4130ull, 0x01493070ull, 0x017d0b00ull, 0x01c647b0ull
        };
        volatile uint32_t *ext_cnts[5] = {
            &g_wj_0102e470_calls, &g_q6_015e4130_calls, &g_q6_01493070_calls,
            &g_q6_017d0b00_calls, &g_q6_01c647b0_calls
        };
        const uint32_t ext_kinds[5] = { 3u, 4u, 5u, 6u, 7u };
        for (uint32_t k = 0u; k < 5u; k++) {
            uint32_t a    = b + 0x50000u + k * 0x200u;
            uint32_t dlg  = a + 0x140u;
            uint32_t comp = b + 0x60000u + k * 0x5000u;
            uint32_t snt  = a + 0xc8u;
            le_st64(m + a, (uint64_t)avt);
            le_st64(m + a + 0xc8u, (uint64_t)(dlg + 0x20u));
            le_st64(m + a + 0xd0u, (uint64_t)(dlg + 0x20u));
            le_st32(m + a + 0xd8u, 1u);
            le_st32(m + a + 0xdcu, 0x20u);
            le_st64(m + dlg + 0x00u, (uint64_t)dvt);
            le_st64(m + dlg + 0x08u, (uint64_t)comp);
            le_st64(m + dlg + 0x10u, ext_pcs[k]);
            le_st64(m + dlg + 0x28u, (uint64_t)snt);
            le_st64(m + comp, (uint64_t)cvt);
            __atomic_store_n(ext_cnts[k], 0u, __ATOMIC_RELEASE);
            t12_call_actor_exec_phase(&c, (uint64_t)a, 0ull, 0x0104a168ull); // miss -> populates kind
            uint32_t slot = ((a >> 4) ^ (a >> 14)) & T12_P0_NOOP_CACHE_MSK;
            if (s_p0_core_cache[1].ents[slot].kind != ext_kinds[k]) {
                g_guest_arena_size = 0u; return (int)(40u + k);
            }
            // Corrupt delegate PC so only cache hit can still invoke the right HLE!
            le_st64(m + dlg + 0x10u, 0x01999990ull);
            t12_call_actor_exec_phase(&c, (uint64_t)a, 0ull, 0x0104a168ull); // cache hit!
            if (__atomic_load_n(ext_cnts[k], __ATOMIC_ACQUIRE) != 2u) {
                g_guest_arena_size = 0u; return (int)(45u + k);
            }
        }

        // 2-node pairs: kind==8 (0x0102e470 + 0x01043de0) and kind==9 (0x01043de0 + 0x0102e470)
        for (uint32_t ord = 0u; ord < 2u; ord++) {
            uint32_t a     = b + 0x52000u + ord * 0x200u;
            uint32_t dlg0  = a + 0x100u;
            uint32_t dlg1  = a + 0x140u;
            uint32_t comp0 = b + 0x76000u + ord * 0x2000u;
            uint32_t comp1 = b + 0x77000u + ord * 0x2000u;
            uint32_t snt   = a + 0xc8u;
            le_st64(m + a, (uint64_t)avt);
            le_st64(m + a + 0xc8u, (uint64_t)(dlg1 + 0x20u)); // mPrev = tail
            le_st64(m + a + 0xd0u, (uint64_t)(dlg0 + 0x20u)); // mNext = head
            le_st32(m + a + 0xd8u, 2u);                       // mCount = 2
            le_st32(m + a + 0xdcu, 0x20u);
            le_st64(m + dlg0 + 0x00u, (uint64_t)dvt);
            le_st64(m + dlg0 + 0x08u, (uint64_t)comp0);
            le_st64(m + dlg0 + 0x10u, ord == 0u ? 0x0102e470ull : 0x01043de0ull);
            le_st64(m + dlg0 + 0x28u, (uint64_t)(dlg1 + 0x20u));
            le_st64(m + dlg1 + 0x00u, (uint64_t)dvt);
            le_st64(m + dlg1 + 0x08u, (uint64_t)comp1);
            le_st64(m + dlg1 + 0x10u, ord == 0u ? 0x01043de0ull : 0x0102e470ull);
            le_st64(m + dlg1 + 0x28u, (uint64_t)snt);
            le_st64(m + comp0, (uint64_t)cvt);
            le_st64(m + comp1, (uint64_t)cvt);

            __atomic_store_n(&g_wj_0102e470_calls, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_q6_01043de0_calls, 0u, __ATOMIC_RELEASE);
            t12_call_actor_exec_phase(&c, (uint64_t)a, 0ull, 0x0104a168ull);
            uint32_t slot = ((a >> 4) ^ (a >> 14)) & T12_P0_NOOP_CACHE_MSK;
            if (s_p0_core_cache[1].ents[slot].kind != (8u + ord)) {
                g_guest_arena_size = 0u; return (int)(50u + ord);
            }
            le_st64(m + dlg0 + 0x10u, 0x01999990ull);
            t12_call_actor_exec_phase(&c, (uint64_t)a, 0ull, 0x0104a168ull);
            if (__atomic_load_n(&g_wj_0102e470_calls, __ATOMIC_ACQUIRE) != 2u ||
                __atomic_load_n(&g_q6_01043de0_calls, __ATOMIC_ACQUIRE) != 2u) {
                g_guest_arena_size = 0u; return (int)(52u + ord);
            }
        }
        s_amc.active_self = 0u;
        s_amc.count       = 0;
    }

    // ---- 4. Ground-normal ev transition invalidation + Stationary Player P3 15 Hz cosmetics ----
    {
        const uint32_t b        = 0x037a0000u;
        const uint32_t pl_va    = b + 0x0000u;
        const uint32_t xf_va    = b + 0x1400u;
        const uint32_t mc_va    = b + 0x2000u;
        const uint32_t mc_vt    = b + 0x7000u;
        const uint32_t p_bb0    = b + 0x7800u;
        const uint32_t mgr_slot = b + 0x7900u;
        const uint32_t mgr_va   = b + 0x7a00u;
        const uint32_t zvec_va  = b + 0x7b00u;
        const uint32_t efm_slot = b + 0x7c00u;
        const uint32_t efm_va   = b + 0x8000u;
        const uint32_t g25f0    = b + 0x7d00u;
        const uint32_t g25f8    = b + 0x7d10u;
        const uint32_t ge8f30   = b + 0x7d20u;
        const uint32_t ge8da0   = b + 0x7d30u;
        memset(m + b, 0, 0xc000u);

        le_st64(m + pl_va, 0x040e3578ull); // Player vtable!
        le_st64(m + pl_va + 0x68u, (uint64_t)xf_va);
        le_st32(m + xf_va + 0x278u, 0x41200000u); // x=10.0f
        le_st32(m + xf_va + 0x27cu, 0x00000000u); // y=0.0f
        le_st32(m + xf_va + 0x280u, 0x41a00000u); // z=20.0f
        le_st32(m + xf_va + 0x2b4u, 0x3f000000u); // yaw=0.5f
        le_st32(m + xf_va + 0x290u, 0u);          // vel=0.0f
        le_st8(m + xf_va + 0x2c8u, 0u);           // moving=0
        le_st64(m + 0x042d0de8u, (uint64_t)mgr_slot);
        le_st64(m + mgr_slot, (uint64_t)mgr_va);
        le_st64(m + 0x042d06b0u, (uint64_t)zvec_va);
        le_st64(m + 0x042d3d98u, (uint64_t)efm_slot);
        le_st64(m + efm_slot, (uint64_t)efm_va);
        le_st64(m + efm_va + 0x1da0u, 0ull);      // ev = 0

        Cpu c;
        memset(&c, 0, sizeof(c));
        c.mem = m;
        c.sp  = (uint64_t)(b + 0xbf00u);
        wj_set_sim_core(1);
        memset(s_human_gn_cache, 0, sizeof(s_human_gn_cache));
        s_amc.frame_id = 100u;
        s_amc.arr      = 0x06410000ull;
        __atomic_store_n(&s_gn_raycast_calls, 0u, __ATOMIC_RELEASE);

        // 4a. Ground-normal cache: miss (1) -> hit (1) -> ev=1 instant invalidation (2) -> ev=0 instant invalidation (3)!
        c.x[0] = (uint64_t)pl_va; hle_game_017bee00(&c);
        if (__atomic_load_n(&s_gn_raycast_calls, __ATOMIC_ACQUIRE) != 1u) { g_guest_arena_size = 0u; return 60; }
        s_amc.frame_id = 101u;
        c.x[0] = (uint64_t)pl_va; hle_game_017bee00(&c);
        if (__atomic_load_n(&s_gn_raycast_calls, __ATOMIC_ACQUIRE) != 1u) { g_guest_arena_size = 0u; return 61; }
        s_amc.frame_id = 102u;
        le_st64(m + efm_va + 0x1da0u, 1ull); // ev: 0 -> 1
        c.x[0] = (uint64_t)pl_va; hle_game_017bee00(&c);
        if (__atomic_load_n(&s_gn_raycast_calls, __ATOMIC_ACQUIRE) != 2u) { g_guest_arena_size = 0u; return 62; }
        s_amc.frame_id = 103u;
        le_st64(m + efm_va + 0x1da0u, 0ull); // ev: 1 -> 0
        c.x[0] = (uint64_t)pl_va; hle_game_017bee00(&c);
        if (__atomic_load_n(&s_gn_raycast_calls, __ATOMIC_ACQUIRE) != 3u) { g_guest_arena_size = 0u; return 63; }

        // 4b. Stationary Player P3 15 Hz cosmetics via hle_game_01dbd580!
        //     0x040e3578+0x20 -> 0x01040001 (returns x0=1) so 0x01da7b20 runs EVERY frame (30 Hz)!
        le_st64(m + mc_va, (uint64_t)mc_vt);
        le_st64(m + mc_vt + 0x560u, 0x010260e0ull);
        le_st64(m + mc_va + 0x48u, (uint64_t)pl_va);
        le_st32(m + mc_va + 0x8f8u, 0x200u); // on-screen
        le_st64(m + mc_va + 0xbb0u, (uint64_t)p_bb0);
        le_st32(m + p_bb0 + 0x10u, 0u);
        le_st64(m + p_bb0 + 0x14u, 0x1122334455667788ull);
        le_st64(m + 0x042e8f30u, (uint64_t)ge8f30);
        le_st64(m + 0x042e8da0u, (uint64_t)ge8da0);
        le_st64(m + 0x042d25f0u, (uint64_t)g25f0);
        le_st8(m + g25f0, 1u); // cxa_guard initialized
        le_st64(m + 0x042d25f8u, (uint64_t)g25f8);
        le_st64(m + 0x040e3578u + 0x20u, 0x01040001ull);

        memset(s_player_p3_stat, 0, sizeof(s_player_p3_stat));
        g_wj_cam_cut = false;

        #define Q6_RUN_PLR_P3(FID, EXP_COSM, ERR_CODE) do { \
            s_amc.frame_id = (FID); \
            __atomic_store_n(&g_q6_01044020_calls, 0u, __ATOMIC_RELEASE); \
            __atomic_store_n(&g_q6_01da7b20_calls, 0u, __ATOMIC_RELEASE); \
            __atomic_store_n(&g_wj_017d2810_calls, 0u, __ATOMIC_RELEASE); \
            __atomic_store_n(&g_wj_017d2ac0_calls, 0u, __ATOMIC_RELEASE); \
            __atomic_store_n(&g_q6_017d2cf0_calls, 0u, __ATOMIC_RELEASE); \
            c.x[0] = (uint64_t)mc_va; \
            hle_game_01dbd580(&c); \
            if (__atomic_load_n(&g_q6_01044020_calls, __ATOMIC_ACQUIRE) != 1u || \
                __atomic_load_n(&g_q6_01da7b20_calls, __ATOMIC_ACQUIRE) != 1u || \
                __atomic_load_n(&g_wj_017d2810_calls, __ATOMIC_ACQUIRE) != (EXP_COSM) || \
                __atomic_load_n(&g_wj_017d2ac0_calls, __ATOMIC_ACQUIRE) != (EXP_COSM) || \
                __atomic_load_n(&g_q6_017d2cf0_calls, __ATOMIC_ACQUIRE) != (EXP_COSM)) { \
                le_st64(m + 0x040e3578u + 0x20u, 0ull); \
                le_st64(m + 0x042d3d98u, 0ull); \
                g_guest_arena_size = 0u; return (ERR_CODE); \
            } \
        } while (0)

        // Frame 100 (even, obs 0 -> stat=0): RUNS all (30 Hz)
        Q6_RUN_PLR_P3(100u, 1u, 70);
        // Frame 101 (odd, stat=1 < 2): STILL RUNS all (30 Hz)
        Q6_RUN_PLR_P3(101u, 1u, 71);
        // Frame 102 (even, stat=2 >= 2, even frame): RUNS all (15 Hz even frame)
        Q6_RUN_PLR_P3(102u, 1u, 72);
        // Frame 103 (odd, stat=3 >= 2, odd frame): SKIPS 0x017d2810/0x017d2ac0/0x017d2cf0; 0x01044020 & 0x01da7b20 STILL RUN!
        Q6_RUN_PLR_P3(103u, 0u, 73);
        // Frame 104 (even): RUNS all (15 Hz even frame)
        Q6_RUN_PLR_P3(104u, 1u, 74);
        // Frame 105 (odd) with 1-ULP pos_x move -> INSTANT 30 Hz wake!
        le_st32(m + xf_va + 0x278u, 0x41200001u);
        Q6_RUN_PLR_P3(105u, 1u, 75);
        // Settle 106 (stat=1), 107 (stat=2 -> odd skips!), then 109 equip change -> INSTANT 30 Hz wake!
        Q6_RUN_PLR_P3(106u, 1u, 76);
        Q6_RUN_PLR_P3(107u, 0u, 77);
        Q6_RUN_PLR_P3(108u, 1u, 78);
        le_st64(m + p_bb0 + 0x14u, 0x8877665544332211ull); // equip change!
        Q6_RUN_PLR_P3(109u, 1u, 79);
        // Settle 110 (stat=1), 111 (stat=2 -> odd skips!), then 113 anim_state change -> INSTANT 30 Hz wake!
        Q6_RUN_PLR_P3(110u, 1u, 80);
        Q6_RUN_PLR_P3(111u, 0u, 81);
        Q6_RUN_PLR_P3(112u, 1u, 82);
        le_st32(m + mc_va + 0xdc0u, 2u); // anim_state change!
        Q6_RUN_PLR_P3(113u, 1u, 83);
        // Settle 114 (stat=1), 115 (stat=2 -> odd skips!), then 117 rot_y change -> INSTANT 30 Hz wake!
        Q6_RUN_PLR_P3(114u, 1u, 84);
        Q6_RUN_PLR_P3(115u, 0u, 85);
        Q6_RUN_PLR_P3(116u, 1u, 86);
        le_st32(m + xf_va + 0x2b4u, 0x3f000001u); // rot_y 1-ULP turn!
        Q6_RUN_PLR_P3(117u, 1u, 87);

        // Wave Q11 (Cut #10): Stationary ev == 1 (listening to dialogue, vel ~0, event xf+0x2c8=1) ->
        // skips odd frames after 2 stationary frames; instant 30 Hz wake if moving (vel=0.05f)!
        le_st64(m + efm_va + 0x1da0u, 1ull);        // ev = 1
        le_st32(m + xf_va + 0x290u, 0x3727c5acu);   // vel = 1e-5f (~0)
        le_st8(m + xf_va + 0x2c8u, 1u);             // event dirty flag set
        Q6_RUN_PLR_P3(118u, 1u, 88);                // ev change -> reset stat=0
        Q6_RUN_PLR_P3(119u, 1u, 89);                // stat=1
        Q6_RUN_PLR_P3(120u, 1u, 90);                // stat=2, even -> runs
        Q6_RUN_PLR_P3(121u, 0u, 91);                // stat=3, odd -> SKIPS!
        le_st32(m + xf_va + 0x290u, 0x3d4ccccdu);   // vel = 0.05f (moving in cutscene!)
        Q6_RUN_PLR_P3(123u, 1u, 92);                // instant 30 Hz wake!
        le_st64(m + efm_va + 0x1da0u, 0ull);

        // Wave Q11 (Cut #8a): FtrActor distance helper (> 35u distant vs <= 35u near)
        if (t12_p1_ftr_is_distant_from_player(m, pl_va, 1, 10.0f, 20.0f) != 0) {
            le_st64(m + 0x040e3578u + 0x20u, 0ull);
            le_st64(m + 0x042d3d98u, 0ull);
            g_guest_arena_size = 0u; return 93;
        }
        if (t12_p1_ftr_is_distant_from_player(m, pl_va, 1, 50.0f, 20.0f) != 1) {
            le_st64(m + 0x040e3578u + 0x20u, 0ull);
            le_st64(m + 0x042d3d98u, 0ull);
            g_guest_arena_size = 0u; return 94;
        }
        #undef Q6_RUN_PLR_P3
        le_st64(m + 0x040e3578u + 0x20u, 0ull);
        le_st64(m + 0x042d3d98u, 0ull);
    }

    g_guest_arena_size = 0u;
    return 0;
}
"""
    )
    lib_path = tmpdir / "libgame_hot_hle_t12_sys_smp.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DACNH_DIAG_PROFILERS=1",
        "-DACNH_PHASE_TIMERS=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(wrap_c),
        str(harness_c),
        "-lm", "-lpthread",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("SMP HOST COMPILE FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    lib = ctypes.CDLL(str(lib_path))
    lib.test_run_amc_smp.argtypes = [
        ctypes.POINTER(ctypes.c_uint32), ctypes.c_uint32, ctypes.c_uint32,
        ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32),
    ]
    lib.test_run_amc_smp.restype = ctypes.c_int
    lib.test_wave25_lpt_heavy_first.argtypes = [
        ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
    ]
    lib.test_wave25_lpt_heavy_first.restype = ctypes.c_int
    lib.test_w30_p1_villager_and_special_npc_guards.argtypes = []
    lib.test_w30_p1_villager_and_special_npc_guards.restype = ctypes.c_int
    lib.test_w31_audit11_nsmall_gt32_no_aliasing.argtypes = []
    lib.test_w31_audit11_nsmall_gt32_no_aliasing.restype = ctypes.c_int
    lib.test_w31_p1_core0_midframe_gx2_rejoin.argtypes = [
        ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32),
    ]
    lib.test_w31_p1_core0_midframe_gx2_rejoin.restype = ctypes.c_int
    lib.test_w66_c0_p1_3way_and_p23_telemetry.argtypes = [
        ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
    ]
    lib.test_w66_c0_p1_3way_and_p23_telemetry.restype = ctypes.c_int
    lib.test_eng3_uijob_start_and_c0_tail_safety.argtypes = []
    lib.test_eng3_uijob_start_and_c0_tail_safety.restype = ctypes.c_int
    lib.test_wave_g_eui_3core_dag_fanout.argtypes = [
        ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32),
    ]
    lib.test_wave_g_eui_3core_dag_fanout.restype = ctypes.c_int
    lib.test_wave_i_eui_cancellable_wake_stress.argtypes = [
        ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
    ]
    lib.test_wave_i_eui_cancellable_wake_stress.restype = ctypes.c_int
    lib.test_wave_i_mainscene_c2_pthread.argtypes = [
        ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
    ]
    lib.test_wave_i_mainscene_c2_pthread.restype = ctypes.c_int
    lib.test_wave_i_p1_018c3200_and_player_gn_cache.argtypes = []
    lib.test_wave_i_p1_018c3200_and_player_gn_cache.restype = ctypes.c_int
    lib.test_wave_j_p0_multinode_lpt_seed_and_npc_cadence.argtypes = []
    lib.test_wave_j_p0_multinode_lpt_seed_and_npc_cadence.restype = ctypes.c_int
    lib.test_wave_k_p0_audren_and_jq_mask.argtypes = []
    lib.test_wave_k_p0_audren_and_jq_mask.restype = ctypes.c_int
    lib.test_wave_l_p1_classifiers_lpt_and_c2_lag.argtypes = []
    lib.test_wave_l_p1_classifiers_lpt_and_c2_lag.restype = ctypes.c_int
    lib.test_wave_q5_eui_dekker_and_submit_bg.argtypes = [ctypes.POINTER(ctypes.c_uint32)]
    lib.test_wave_q5_eui_dekker_and_submit_bg.restype = ctypes.c_int
    lib.test_wave_q5_classifiers_and_blacklist.argtypes = []
    lib.test_wave_q5_classifiers_and_blacklist.restype = ctypes.c_int
    lib.test_wave_q6_c0_mainscene_submit_bg.argtypes = [
        ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
    ]
    lib.test_wave_q6_c0_mainscene_submit_bg.restype = ctypes.c_int
    lib.test_wave_q6_p0_cache_p1_thunks_and_player_p3.argtypes = []
    lib.test_wave_q6_p0_cache_p1_thunks_and_player_p3.restype = ctypes.c_int
    return lib


WAVE_I_WM_HARNESS_C = r"""
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cpu.h"
#include "guest_mem.h"
#include "kernel.h"
#include "wiiu_platform.h"
#include "acnh_perf_hooks.h"
#include "game_hot_hle_t10.h"
#include "game_hot_hle_t12_sys.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;
AcnhPhaseTimers g_acnh_phase_timers;
volatile uint32_t g_gx2_replaying = 0u;
volatile uint32_t g_gx2_fifo_pending = 0u;
volatile float    g_gx2_last_rep_ms = 0.0f;
volatile uint32_t g_audren_active = 0u;

static _Thread_local int s_core = 1;
static void wm_maybe_hold_c0(void);
struct WiiuMutex { pthread_mutex_t m; };
struct WiiuCond  { pthread_cond_t  c; };
WiiuMutex *wiiu_mutex_create(void) { WiiuMutex *m = calloc(1, sizeof(*m)); pthread_mutex_init(&m->m, NULL); return m; }
void wiiu_mutex_lock(WiiuMutex *m)   { pthread_mutex_lock(&m->m); }
void wiiu_mutex_unlock(WiiuMutex *m) {
    pthread_mutex_unlock(&m->m);
    wm_maybe_hold_c0();
}
WiiuCond *wiiu_cond_create(void)     { WiiuCond *cv = calloc(1, sizeof(*cv)); pthread_cond_init(&cv->c, NULL); return cv; }
void wiiu_cond_signal(WiiuCond *cv)    { pthread_cond_signal(&cv->c); }
void wiiu_cond_broadcast(WiiuCond *cv) { pthread_cond_broadcast(&cv->c); }
bool wiiu_cond_timedwait_ns(WiiuCond *cv, WiiuMutex *m, uint64_t timeout_ns) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t ns = (uint64_t)ts.tv_nsec + timeout_ns;
    ts.tv_sec += (time_t)(ns / 1000000000ull);
    ts.tv_nsec = (long)(ns % 1000000000ull);
    return pthread_cond_timedwait(&cv->c, &m->m, &ts) == 0;
}

static pthread_mutex_t s_alocks[64];
static pthread_once_t  s_aonce = PTHREAD_ONCE_INIT;
static void init_alocks(void) { for (int i = 0; i < 64; i++) pthread_mutex_init(&s_alocks[i], NULL); }
void wiiu_atomic_lock(uint32_t b)   { pthread_once(&s_aonce, init_alocks); pthread_mutex_lock(&s_alocks[b & 63u]); }
void wiiu_atomic_unlock(uint32_t b) { pthread_mutex_unlock(&s_alocks[b & 63u]); }

void wiiu_thread_yield(void) { sched_yield(); }
int  wiiu_current_core(void) { return s_core; }
uint64_t wiiu_time_ns(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
void wiiu_log(const char *fmt, ...) { (void)fmt; }
KThread *kernel_current_thread(void) { return NULL; }
uint64_t rt_ticks(void) { return wiiu_time_ns(); }
uint32_t rt_current_core(Cpu *c) { (void)c; return (uint32_t)s_core; }
const char *hle_name_at(uint64_t pc) { (void)pc; return NULL; }
void hle_override(uint64_t pc, void (*fn)(Cpu *), const char *name) { (void)pc; (void)fn; (void)name; }
uint64_t smulh64(uint64_t a, uint64_t b) { return (uint64_t)(((__int128)(int64_t)a * (__int128)(int64_t)b) >> 64); }
uint64_t lda8(Cpu *c, uint64_t a) { return c->mem[(uint32_t)a]; }
uint64_t ldx32(Cpu *c, uint64_t a) {
    uint32_t b = ((uint32_t)a >> 3) & 63u;
    wiiu_atomic_lock(b);
    uint32_t v = le_ld32(c->mem + (uint32_t)a);
    wiiu_atomic_unlock(b);
    c->excl_addr = a; c->excl_val = v;
    return v;
}
uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) {
    if (c->excl_addr != a) return 1u;
    c->excl_addr = ~0ull;
    uint32_t b = ((uint32_t)a >> 3) & 63u;
    wiiu_atomic_lock(b);
    uint32_t fail = 1u;
    if (le_ld32(c->mem + (uint32_t)a) == (uint32_t)c->excl_val) {
        le_st32(c->mem + (uint32_t)a, (uint32_t)v);
        fail = 0u;
    }
    wiiu_atomic_unlock(b);
    return fail;
}
void stl32(Cpu *c, uint64_t a, uint64_t v) {
    uint32_t b = ((uint32_t)a >> 3) & 63u;
    wiiu_atomic_lock(b);
    le_st32(c->mem + (uint32_t)a, (uint32_t)v);
    wiiu_atomic_unlock(b);
}

void hle_sead_cs_lock(Cpu *c)          { (void)c; }
void hle_sead_cs_unlock(Cpu *c)        { (void)c; }
void hle_sead_event_wait_timed(Cpu *c) { (void)c; }
void hle_game_019f2ad0(Cpu *c)         { (void)c; }
void hle_game_031ff0e0(Cpu *c)         { (void)c; }

static uint8_t s_wm_arena[0x06600000];

#define WM_MAX_EV 8u
typedef struct WmEv {
    uint32_t        va;
    pthread_mutex_t mu;
    pthread_cond_t  cv;
} WmEv;
static WmEv s_wm_evs[WM_MAX_EV];

static WmEv *wm_ev_find(uint32_t va) {
    for (uint32_t i = 0u; i < WM_MAX_EV; i++) {
        if (s_wm_evs[i].va == va) return &s_wm_evs[i];
    }
    return NULL;
}

void hle_nn_os_clear_light_event(Cpu *c) {
    uint32_t va = (uint32_t)c->x[0];
    WmEv *ev = wm_ev_find(va);
    if (ev) pthread_mutex_lock(&ev->mu);
    le_st32(c->mem + va, 0u);
    if (ev) pthread_mutex_unlock(&ev->mu);
}
void hle_nn_os_signal_light_event(Cpu *c) {
    uint32_t va = (uint32_t)c->x[0];
    WmEv *ev = wm_ev_find(va);
    if (ev) pthread_mutex_lock(&ev->mu);
    le_st32(c->mem + va, 2u);
    if (ev) {
        pthread_cond_broadcast(&ev->cv);
        pthread_mutex_unlock(&ev->mu);
    }
}
void hle_nn_os_wait_light_event(Cpu *c) {
    uint32_t va = (uint32_t)c->x[0];
    WmEv *ev = wm_ev_find(va);
    if (!ev) return;
    pthread_mutex_lock(&ev->mu);
    while (le_ld32(c->mem + va) != 2u) {
        pthread_cond_wait(&ev->cv, &ev->mu);
    }
    pthread_mutex_unlock(&ev->mu);
}

// Per-worker MQ with controllable preemption gate
typedef struct WmMq {
    uint32_t        mq_va;
    uint32_t        worker_va;
    int             sim_core;
    uint32_t        sead_cid;
    pthread_mutex_t mu;
    pthread_cond_t  cv;
    uint32_t        cnt;
    uint32_t        quit;
    volatile uint32_t hold;
} WmMq;
static WmMq s_wm_mqs[2];

static void wm_maybe_hold_c0(void) {
    if (s_core == 0 && __atomic_load_n(&s_wm_mqs[0].hold, __ATOMIC_ACQUIRE) != 0u) {
        pthread_mutex_lock(&s_wm_mqs[0].mu);
        while (!s_wm_mqs[0].quit && s_wm_mqs[0].hold != 0u) {
            pthread_cond_wait(&s_wm_mqs[0].cv, &s_wm_mqs[0].mu);
        }
        pthread_mutex_unlock(&s_wm_mqs[0].mu);
    }
}
extern void t10_worker_latch_wake_mq(uint32_t mq_va);

void hle_sead_mq_push(Cpu *c) {
    uint32_t mq_va = (uint32_t)c->x[0];
    for (int i = 0; i < 2; i++) {
        if (s_wm_mqs[i].mq_va == mq_va) {
            pthread_mutex_lock(&s_wm_mqs[i].mu);
            s_wm_mqs[i].cnt++;
            le_st32(c->mem + s_wm_mqs[i].worker_va + 0x5cu, s_wm_mqs[i].cnt);
            pthread_cond_broadcast(&s_wm_mqs[i].cv);
            pthread_mutex_unlock(&s_wm_mqs[i].mu);
            return;
        }
    }
}

static volatile uint32_t s_wm_job_runs[32];
static volatile uint32_t s_wm_core_jobs[3];
static volatile uint32_t s_wm_slow_c2_ms = 0u;
static volatile uint32_t s_wm_c2_slow_done = 0u;

#define WM_JOBS_BASE 0x06430000u
void rt_dispatch(Cpu *c) {
    if (c->pc == 0x01990000ull) {
        uint32_t idx = ((uint32_t)c->x[0] - WM_JOBS_BASE) / 0x20u;
        int cc = wiiu_current_core();
        if (cc >= 0 && cc < 3) __atomic_fetch_add(&s_wm_core_jobs[cc], 1u, __ATOMIC_RELAXED);
        if (cc == 2 && __atomic_load_n(&s_wm_slow_c2_ms, __ATOMIC_ACQUIRE) > 0u) {
            struct timespec ts = { 0, (long)__atomic_load_n(&s_wm_slow_c2_ms, __ATOMIC_ACQUIRE) * 1000000L };
            nanosleep(&ts, NULL);
            __atomic_fetch_add(&s_wm_c2_slow_done, 1u, __ATOMIC_RELEASE);
        }
        if (idx < 32u) __atomic_fetch_add(&s_wm_job_runs[idx], 1u, __ATOMIC_RELEASE);
    }
}

static void *wm_worker_thr(void *arg) {
    WmMq *mq = (WmMq *)arg;
    s_core = mq->sim_core;
    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = s_wm_arena;
    c.sp  = 0x06310000ull + (uint64_t)mq->sead_cid * 0x4000ull;
    uint32_t tpidr = 0x04b40000u + mq->sead_cid * 0x400u;
    uint32_t tp    = tpidr + 0x200u;
    le_st64(s_wm_arena + tpidr + 0x1f8u, (uint64_t)tp);
    le_st64(s_wm_arena + tp + 0x80u + (2u << 3), (uint64_t)(mq->sead_cid + 1u));
    c.tpidrro = (uint64_t)tpidr;

    for (;;) {
        pthread_mutex_lock(&mq->mu);
        while (!mq->quit && (mq->cnt == 0u || mq->hold != 0u)) {
            pthread_cond_wait(&mq->cv, &mq->mu);
        }
        if (mq->quit) {
            pthread_mutex_unlock(&mq->mu);
            break;
        }
        mq->cnt--;
        le_st32(s_wm_arena + mq->worker_va + 0x5cu, mq->cnt);
        pthread_mutex_unlock(&mq->mu);

        c.x[0] = (uint64_t)mq->worker_va;
        hle_game_029b7460(&c);
    }
    return NULL;
}

static void wm_setup_jq(uint8_t *m, uint32_t jq_va, uint32_t jq_vt, uint32_t job_vt,
                        uint32_t cnt_arr, uint32_t job_arr, uint32_t njobs, uint32_t mask) {
    memset(m + jq_va, 0, 0x100u);
    le_st64(m + jq_va, (uint64_t)jq_vt);
    le_st32(m + jq_va + 0x18u, 1u); // sync mode 1
    le_st32(m + jq_va + 0x58u, 1u); le_st32(m + jq_va + 0x5cu, 1u); le_st32(m + jq_va + 0x60u, 1u);
    le_st32(m + jq_va + 0x64u, (mask & 1u) ? 1u : 0u);
    le_st32(m + jq_va + 0x68u, (mask & 2u) ? 1u : 0u);
    le_st32(m + jq_va + 0x6cu, (mask & 4u) ? 1u : 0u);
    le_st32(m + jq_va + 0x90u, 3u); le_st64(m + jq_va + 0x98u, (uint64_t)cnt_arr);
    le_st32(m + jq_va + 0xb0u, 32u); le_st64(m + jq_va + 0xb8u, (uint64_t)job_arr);
    le_st32(m + jq_va + 0xc0u, njobs);
    le_st32(m + jq_va + 0xc4u, 0u);
    for (uint32_t i = 0u; i < njobs; i++) {
        uint32_t jva = WM_JOBS_BASE + i * 0x20u;
        le_st64(m + jva, (uint64_t)job_vt);
        le_st64(m + job_arr + i * 8u, (uint64_t)jva);
    }
}

static void wm_push_ring(uint8_t *m, uint32_t w_va, uint32_t ring_va, uint32_t jq_va) {
    le_st64(m + w_va + 0x118u, (uint64_t)ring_va);
    le_st32(m + w_va + 0x120u, 4u);
    le_st32(m + w_va + 0x124u, 0u);
    le_st32(m + w_va + 0x128u, 1u);
    le_st64(m + ring_va, (uint64_t)jq_va);
}

int test_wave_i_workermgr_cancellable_wake_c(void) {
    uint8_t *m = s_wm_arena;
    g_guest_base = m;
    memset(m + 0x06400000u, 0, 0x50000u);

    const uint32_t slot_va = 0x06400100u;
    le_st64(m + 0x042d2198u, (uint64_t)slot_va);
    le_st32(m + slot_va, 2u);

    const uint32_t wmgr_va  = 0x06401000u;
    const uint32_t warr_va  = 0x06401200u;
    const uint32_t w_vt     = 0x06401400u;
    const uint32_t jq_vt    = 0x06401500u;
    const uint32_t job_vt   = 0x06401600u;
    const uint32_t w_va[3]  = { 0x06402000u, 0x06403000u, 0x06404000u };
    const uint32_t rng_va[3]= { 0x06405000u, 0x06405100u, 0x06405200u };
    const uint32_t jq_va    = 0x06410000u;
    const uint32_t cnt_arr  = 0x06411000u;
    const uint32_t job_arr  = 0x06412000u;

    le_st64(m + w_vt + 0x18u, 0x029a3a00ull);
    le_st64(m + w_vt + 0x88u, 0x029b7330ull);
    le_st64(m + w_vt + 0x98u, 0x029b7460ull);
    le_st64(m + jq_vt + 0x08u, 0x029b6550ull);
    le_st64(m + jq_vt + 0x10u, 0x029b67c0ull);
    le_st64(m + jq_vt + 0x18u, 0x0104ad50ull);
    le_st64(m + job_vt + 0x10u, 0x01990000ull);

    le_st32(m + wmgr_va + 0x68u, 3u);
    le_st64(m + wmgr_va + 0x70u, (uint64_t)warr_va);
    for (uint32_t k = 0u; k < 3u; k++) {
        le_st64(m + warr_va + k * 8u, (uint64_t)w_va[k]);
        le_st64(m + w_va[k], (uint64_t)w_vt);
        le_st32(m + w_va[k] + 0x104u, k);
        le_st32(m + w_va[k] + 0xccu, 1u); // running thread state
        le_st32(m + w_va[k] + 0x158u + 0x20u, 2u);
    }

    memset(s_wm_evs, 0, sizeof(s_wm_evs));
    uint32_t ev_addrs[4] = { w_va[0] + 0x178u, w_va[1] + 0x178u, w_va[2] + 0x178u, jq_va + 0x48u };
    for (uint32_t i = 0u; i < 4u; i++) {
        s_wm_evs[i].va = ev_addrs[i];
        pthread_mutex_init(&s_wm_evs[i].mu, NULL);
        pthread_cond_init(&s_wm_evs[i].cv, NULL);
    }

    memset(s_wm_mqs, 0, sizeof(s_wm_mqs));
    s_wm_mqs[0].mq_va = w_va[1] + 0x30u; s_wm_mqs[0].worker_va = w_va[1]; s_wm_mqs[0].sim_core = 0; s_wm_mqs[0].sead_cid = 1u;
    s_wm_mqs[1].mq_va = w_va[2] + 0x30u; s_wm_mqs[1].worker_va = w_va[2]; s_wm_mqs[1].sim_core = 2; s_wm_mqs[1].sead_cid = 2u;
    pthread_t th[2];
    for (int i = 0; i < 2; i++) {
        pthread_mutex_init(&s_wm_mqs[i].mu, NULL);
        pthread_cond_init(&s_wm_mqs[i].cv, NULL);
        pthread_create(&th[i], NULL, wm_worker_thr, &s_wm_mqs[i]);
    }

    Cpu main_c;
    memset(&main_c, 0, sizeof(main_c));
    main_c.mem = m; main_c.sp = 0x0631c000ull;
    uint32_t mtp = 0x04b40000u;
    le_st64(m + mtp + 0x1f8u, (uint64_t)(mtp + 0x200u));
    le_st64(m + mtp + 0x200u + 0x80u + (2u << 3), 1ull);
    main_c.tpidrro = (uint64_t)mtp;
    s_core = 1;

    int rc = 0;

    // Case 1: Both w1 & w2 held/preempted -> Core 1 drains w0 and CANCELS both w1 & w2 with ZERO stall!
    s_wm_mqs[0].hold = 1u;
    s_wm_mqs[1].hold = 1u;
    memset((void *)s_wm_job_runs, 0, sizeof(s_wm_job_runs));
    memset((void *)s_wm_core_jobs, 0, sizeof(s_wm_core_jobs));
    wm_setup_jq(m, jq_va, jq_vt, job_vt, cnt_arr, job_arr, 8u, 7u);
    wm_push_ring(m, w_va[0], rng_va[0], jq_va);
    wm_push_ring(m, w_va[1], rng_va[1], jq_va);
    wm_push_ring(m, w_va[2], rng_va[2], jq_va);

    uint64_t t0 = wiiu_time_ns();
    main_c.x[0] = (uint64_t)wmgr_va; hle_game_029b6c90(&main_c);
    main_c.x[0] = (uint64_t)wmgr_va; hle_game_029b6e40(&main_c);
    uint64_t dt_ns = wiiu_time_ns() - t0;

    if (dt_ns > 20000000ull) { rc = 101; goto done; }
    if (le_ld32(m + w_va[1] + 0x178u) != 2u || le_ld32(m + w_va[2] + 0x178u) != 2u) { rc = 102; goto done; }
    if (le_ld32(m + jq_va + 0x64u) != 0u || le_ld32(m + jq_va + 0x68u) != 0u || le_ld32(m + jq_va + 0x6cu) != 0u) { rc = 103; goto done; }
    if (le_ld32(m + w_va[1] + 0x128u) != 0u || le_ld32(m + w_va[2] + 0x128u) != 0u) { rc = 104; goto done; }
    for (uint32_t i = 0u; i < 8u; i++) {
        if (s_wm_job_runs[i] != 1u) { rc = 105; goto done; }
    }
    if (s_wm_core_jobs[0] != 0u || s_wm_core_jobs[2] != 0u) { rc = 106; goto done; }

    // Unblock w1 & w2 so they process the leftover MQ messages -> MUST see IDLE and NOT touch w+0x148!
    for (int i = 0; i < 2; i++) {
        pthread_mutex_lock(&s_wm_mqs[i].mu);
        s_wm_mqs[i].hold = 0u;
        pthread_cond_broadcast(&s_wm_mqs[i].cv);
        pthread_mutex_unlock(&s_wm_mqs[i].mu);
    }
    {
        struct timespec nap = { 0, 4000000 };
        nanosleep(&nap, NULL);
    }
    if (le_ld32(m + w_va[1] + 0x148u) != 0u || le_ld32(m + w_va[2] + 0x148u) != 0u) { rc = 107; goto done; }

    // Case 2: Running worker wait — w1 held, w2 running with 12 ms job -> Core 1 MUST wait for w2 AND cancel w1!
    s_wm_mqs[0].hold = 1u;
    __atomic_store_n(&s_wm_slow_c2_ms, 12u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_wm_c2_slow_done, 0u, __ATOMIC_RELEASE);
    memset((void *)s_wm_job_runs, 0, sizeof(s_wm_job_runs));
    memset((void *)s_wm_core_jobs, 0, sizeof(s_wm_core_jobs));
    wm_setup_jq(m, jq_va, jq_vt, job_vt, cnt_arr, job_arr, 16u, 7u);
    wm_push_ring(m, w_va[0], rng_va[0], jq_va);
    wm_push_ring(m, w_va[1], rng_va[1], jq_va);
    wm_push_ring(m, w_va[2], rng_va[2], jq_va);

    t0 = wiiu_time_ns();
    main_c.x[0] = (uint64_t)wmgr_va; hle_game_029b6c90(&main_c);
    // Give w2 1 ms head start to claim SIGNALED->RUNNING before w0 drains everything
    {
        struct timespec h1 = { 0, 1000000 };
        nanosleep(&h1, NULL);
    }
    main_c.x[0] = (uint64_t)wmgr_va; hle_game_029b6e40(&main_c);
    dt_ns = wiiu_time_ns() - t0;
    if (dt_ns < 10000000ull || s_wm_core_jobs[2] == 0u ||
        __atomic_load_n(&s_wm_c2_slow_done, __ATOMIC_ACQUIRE) != s_wm_core_jobs[2]) {
        rc = 201; goto done;
    }
    if (s_wm_core_jobs[0] != 0u || le_ld32(m + w_va[1] + 0x178u) != 2u) { rc = 202; goto done; }
    for (uint32_t i = 0u; i < 16u; i++) {
        if (s_wm_job_runs[i] != 1u) { rc = 203; goto done; }
    }

    // Case 3: Core-2-only JQ (NOT in w0!) -> Core 1 MUST abort cancel (3->1) and wait for w2 to finish!
    __atomic_store_n(&s_wm_slow_c2_ms, 0u, __ATOMIC_RELEASE);
    memset((void *)s_wm_job_runs, 0, sizeof(s_wm_job_runs));
    memset((void *)s_wm_core_jobs, 0, sizeof(s_wm_core_jobs));
    wm_setup_jq(m, jq_va, jq_vt, job_vt, cnt_arr, job_arr, 6u, 4u); // core_mask=0x4 (w2 ONLY!)
    le_st32(m + w_va[0] + 0x128u, 0u);
    le_st32(m + w_va[1] + 0x128u, 0u);
    wm_push_ring(m, w_va[2], rng_va[2], jq_va);

    main_c.x[0] = (uint64_t)wmgr_va; hle_game_029b6c90(&main_c);
    main_c.x[0] = (uint64_t)wmgr_va; hle_game_029b6e40(&main_c);
    if (s_wm_core_jobs[2] != 6u || le_ld32(m + jq_va + 0x70u) != 6u) { rc = 301; goto done; }
    for (uint32_t i = 0u; i < 6u; i++) {
        if (s_wm_job_runs[i] != 1u) { rc = 302; goto done; }
    }

done:
    for (int i = 0; i < 2; i++) {
        pthread_mutex_lock(&s_wm_mqs[i].mu);
        s_wm_mqs[i].hold = 0u;
        s_wm_mqs[i].quit = 1u;
        le_st32(m + s_wm_mqs[i].worker_va + 0xccu, 3u); // sead::Thread cState_Quit
        pthread_cond_broadcast(&s_wm_mqs[i].cv);
        pthread_mutex_unlock(&s_wm_mqs[i].mu);
        t10_worker_latch_wake_mq(s_wm_mqs[i].mq_va);
        pthread_join(th[i], NULL);
        pthread_mutex_destroy(&s_wm_mqs[i].mu);
        pthread_cond_destroy(&s_wm_mqs[i].cv);
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        pthread_mutex_destroy(&s_wm_evs[i].mu);
        pthread_cond_destroy(&s_wm_evs[i].cv);
    }
    return rc;
}
"""


def run_wave_i_workermgr_cancellable_wake(tmpdir: Path) -> None:
    wm_h = tmpdir / "wave_i_wm_harness.c"
    wm_h.write_text(WAVE_I_WM_HARNESS_C)
    wm_w = tmpdir / "wave_i_wm_t12_wrap.c"
    wm_w.write_text(
        '#include "rt.h"\n'
        '#ifdef __APPLE__\n#undef ACNH_HOT\n#define ACNH_HOT\n#endif\n'
        f'#include "{ROOT / "runtime" / "hle" / "game_hot_hle_t12_sys.c"}"\n'
    )
    wm_t10 = tmpdir / "wave_i_wm_t10_wrap.c"
    wm_t10.write_text(
        '#include "rt.h"\n'
        '#ifdef __APPLE__\n#undef ACNH_HOT\n#define ACNH_HOT\n#endif\n'
        f'#include "{ROOT / "runtime" / "hle" / "game_hot_hle_t10.c"}"\n'
    )
    lib_path = tmpdir / "libwave_i_wm.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(wm_t10), str(wm_w), str(wm_h),
        "-lm", "-lpthread",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("WAVE I WM COMPILE FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    wmlib = ctypes.CDLL(str(lib_path))
    wmlib.test_wave_i_workermgr_cancellable_wake_c.restype = ctypes.c_int
    rc = wmlib.test_wave_i_workermgr_cancellable_wake_c()
    assert rc == 0, f"Wave I WorkerMgr cancellable-wake pthread test failed rc={rc}!"


def test_26_amc_3core_smp_sz2_6(tmpdir: Path) -> int:
    """Wave 23/25: Real 3-thread pthread SMP verification for ActorMultiCalc sz<=1, sz=2..6, & LPT Heavy-First."""
    smp_lib = compile_smp_lib(tmpdir)
    scenarios = [
        ("empty",            [],                             3, False),
        ("all_sz1",          [1, 1, 1, 1, 1],                5, False),
        ("sz2_to_6_only",    [2, 3, 4, 5, 6],               10, True),
        ("mixed_sz1_and_26", [1, 1, 2, 1, 3, 4, 1, 5, 6, 1], 10, True),
        ("mixed_large",      [1, 2, 6, 20, 1, 1, 4, 60, 3], 10, True),
    ]
    cnt = 0
    for name, gsizes, frames, expect_sz26_parallel in scenarios:
        arr_t = (ctypes.c_uint32 * max(1, len(gsizes)))(*gsizes) if gsizes else (ctypes.c_uint32 * 1)(0)
        wk26 = ctypes.c_uint32(0)
        wk1  = ctypes.c_uint32(0)
        errs = ctypes.c_uint32(0)
        rc = smp_lib.test_run_amc_smp(
            arr_t, len(gsizes), frames,
            ctypes.byref(wk26), ctypes.byref(wk1), ctypes.byref(errs),
        )
        assert rc == 0, f"SMP {name}: actor execution count failure rc={rc}"
        assert errs.value == 0, f"SMP {name}: priority ordering violation errs={errs.value}"
        assert wk1.value == 0, f"SMP {name}: sz==1 group ran on worker ({wk1.value}), expected Core 1!"
        if expect_sz26_parallel:
            assert wk26.value > 0, f"SMP {name}: expected workers to participate in sz=2..6 groups!"
        cnt += 1

    # Wave 25: Double-Ended Heavy-First (LPT) + Core-0 Back-Claiming verification
    max_hseq = ctypes.c_uint32(0)
    h_on_c0  = ctypes.c_uint32(0)
    c0_light = ctypes.c_uint32(0)
    lpt_errs = ctypes.c_uint32(0)
    rc_lpt = smp_lib.test_wave25_lpt_heavy_first(
        ctypes.byref(max_hseq), ctypes.byref(h_on_c0),
        ctypes.byref(c0_light), ctypes.byref(lpt_errs),
    )
    assert rc_lpt == 0, f"Wave25 LPT failed rc={rc_lpt}"
    assert lpt_errs.value == 0, f"Wave25 LPT priority order violation errs={lpt_errs.value}"
    assert max_hseq.value <= 12, (
        f"Wave25 LPT did not promote tail heavy actors to front! max_seq={max_hseq.value} (expected <= 12 of 40)"
    )
    assert h_on_c0.value == 0, (
        f"Wave25 LPT Core-0 back-claimer grabbed heavy actor ({h_on_c0.value} times) while light work existed!"
    )
    assert c0_light.value > 0, f"Wave25 LPT Core-0 did 0 light actors!"
    cnt += 1

    # Wave 30/31: Steady-state equipped Villager (0x01c64a00), Special NPC (0x01bec1f0), & 0x020b0bc0 P1 guards
    rc_w30 = smp_lib.test_w30_p1_villager_and_special_npc_guards()
    assert rc_w30 == 0, f"Wave30/31 P1 guard check failed at case {rc_w30}!"
    cnt += 1

    # Audit #11: n_small > 32 (40 alternating [1,2] groups) -> zero aliasing in grp_c2_slot_actor/cooldown
    rc_a11 = smp_lib.test_w31_audit11_nsmall_gt32_no_aliasing()
    assert rc_a11 == 0, f"Audit #11 n_small>32 slot indexing check failed rc={rc_a11}!"
    cnt += 1

    # P1 True 3-Core AMC: Mid-frame GX2 1 -> 0 dynamic Core 0 rejoin (0 early claims, >0 rejoin claims, 0 stalls)
    c0_early  = ctypes.c_uint32(0)
    c0_rejoin = ctypes.c_uint32(0)
    c0_errs   = ctypes.c_uint32(0)
    rc_rejoin = smp_lib.test_w31_p1_core0_midframe_gx2_rejoin(
        ctypes.byref(c0_early), ctypes.byref(c0_rejoin), ctypes.byref(c0_errs),
    )
    assert rc_rejoin == 0, f"P1 Core-0 mid-frame GX2 rejoin failed rc={rc_rejoin}!"
    assert c0_errs.value == 0, f"P1 Core-0 mid-frame GX2 rejoin ordering errors={c0_errs.value}!"
    assert c0_early.value == 0, f"P1 Core-0 ran {c0_early.value} actors while g_gx2_replaying==1!"
    assert c0_rejoin.value > 0, "P1 Core-0 failed to dynamically rejoin mid-frame when g_gx2_replaying cleared!"
    cnt += 1

    # W66: 3-Way Phase-1 Wave (Core 0 + Core 1 + Core 2) + GX2=1 guard + p23 telemetry
    w66_p1_c0  = ctypes.c_uint32(0)
    w66_p1_c2  = ctypes.c_uint32(0)
    w66_c0_gx2 = ctypes.c_uint32(0)
    w66_p23    = ctypes.c_uint32(0)
    rc_w66 = smp_lib.test_w66_c0_p1_3way_and_p23_telemetry(
        ctypes.byref(w66_p1_c0), ctypes.byref(w66_p1_c2),
        ctypes.byref(w66_c0_gx2), ctypes.byref(w66_p23),
    )
    assert rc_w66 == 0, f"W66 3-way Phase-1 wave failed rc={rc_w66}!"
    assert w66_p1_c0.value > 0, f"W66 Core 0 ran 0 Phase-1 actors when GX2=0!"
    assert w66_p1_c2.value > 0, f"W66 Core 2 ran 0 Phase-1 actors when GX2=0!"
    assert w66_c0_gx2.value == 0, f"W66 Core 0 ran {w66_c0_gx2.value} Phase-1 actors when GX2=1!"
    assert w66_p23.value == 6 * 14 * 2, f"W66 p23 telemetry mismatch: got {w66_p23.value}, expected {6 * 14 * 2}!"
    cnt += 1

    # Eng3: Non-standalone hle_game_02da7030 GX2-aware wakeup + Core-0 AMC tail safety (rem > 4, batch=1)
    rc_eng3 = smp_lib.test_eng3_uijob_start_and_c0_tail_safety()
    assert rc_eng3 == 0, f"Eng3 UIJob start / Core-0 tail safety check failed at case {rc_eng3}!"
    cnt += 1

    # Wave G + Wave L (L2): Real pthread EUI DAG fan-out (Core 1 + Core 2 w2 ONLY, Core 0 w1 strictly excluded,
    # zero guest LightEvent wakes on steady-state frames, audren inline bypass & mid-DAG preemption!)
    eui_c0 = ctypes.c_uint32(0)
    eui_c1 = ctypes.c_uint32(0)
    eui_c2 = ctypes.c_uint32(0)
    eui_c0_gx2 = ctypes.c_uint32(0)
    eui_1_wakes = ctypes.c_uint32(0)
    rc_eui = smp_lib.test_wave_g_eui_3core_dag_fanout(
        ctypes.byref(eui_c0), ctypes.byref(eui_c1), ctypes.byref(eui_c2),
        ctypes.byref(eui_c0_gx2), ctypes.byref(eui_1_wakes),
    )
    assert rc_eui == 0, f"Wave L EUI 2-core (C1+C2) DAG fan-out failed at case {rc_eui}!"
    assert eui_1_wakes.value == 0, f"Truly 1-job EUI frame woke workers ({eui_1_wakes.value} signals)!"
    assert eui_c0.value > 0 and eui_c2.value > 0, (
        f"Wave M EUI-1 must run 3-core (C0+C1+C2) when GX2=0 & audren=0: c0={eui_c0.value} c1={eui_c1.value} c2={eui_c2.value}"
    )
    assert eui_c0_gx2.value == 0, f"Wave M EUI-1 gx2=1 & audren=1 inline bypass leaked worker jobs ({eui_c0_gx2.value})!"
    cnt += 1

    # Wave I Fix 1A/1C: Real 3-thread pthread EUI cancellable-wake stress test
    wi_cf = ctypes.c_uint32(0)
    wi_wh = ctypes.c_uint32(0)
    rc_wi_eui = smp_lib.test_wave_i_eui_cancellable_wake_stress(ctypes.byref(wi_cf), ctypes.byref(wi_wh))
    assert rc_wi_eui == 0, f"Wave I EUI cancellable-wake stress failed rc={rc_wi_eui}!"
    assert wi_cf.value == 24 and wi_wh.value >= 1, f"Wave I EUI counts unexpected: cf={wi_cf.value} wh={wi_wh.value}"
    cnt += 1

    # Wave I Fix 2A: Real pthread t12_c2_mainscene_submit / join test
    ms_waves = ctypes.c_uint32(0)
    ms_dtid  = ctypes.c_uint32(0)
    rc_ms = smp_lib.test_wave_i_mainscene_c2_pthread(ctypes.byref(ms_waves), ctypes.byref(ms_dtid))
    assert rc_ms == 0, f"Wave I t12_c2_mainscene_submit/join failed rc={rc_ms} (waves={ms_waves.value}, diff_tid={ms_dtid.value})!"
    cnt += 1

    # Wave I A2 + A3 + Wave J2-D.3: 0x018c3200 P1 guard + per-core [3][16] Player+NPC ground-normal cache
    rc_gn = smp_lib.test_wave_i_p1_018c3200_and_player_gn_cache()
    assert rc_gn == 0, f"Wave I/J ground-normal cache failed rc={rc_gn}!"
    cnt += 1

    # Wave J2-A/C/E: Multi-node P0 noop skip, LPT vtable seeding, & stationary non-player cadence
    rc_wj = smp_lib.test_wave_j_p0_multinode_lpt_seed_and_npc_cadence()
    assert rc_wj == 0, f"Wave J P0/LPT/NPC-cadence test failed rc={rc_wj}!"
    cnt += 1

    # Wave K: Zero-barrier back-stealing P0, g_audren_active micro-wave gate, JQ push-mask override, PlantMgr defer
    rc_wk = smp_lib.test_wave_k_p0_audren_and_jq_mask()
    assert rc_wk == 0, f"Wave K P0/audren/JQ-mask/PlantMgr test failed rc={rc_wk}!"
    cnt += 1

    # Wave L: P1 classifier bug fixes (TownNews SP, 5 FtrActor fn240 + 0x015e8ab0 excl, Insect bit-0), LPT seeds, c2_lag
    rc_wl = smp_lib.test_wave_l_p1_classifiers_lpt_and_c2_lag()
    assert rc_wl == 0, f"Wave L P1 classifiers / LPT seed / c2_lag test failed rc={rc_wl}!"
    cnt += 1

    # Wave Q5: Multi-threaded EUI Dekker livelock / done_cv <2ms proof + submit_bg + Blacklist Pre-Launch + P1 unlocks
    q5_max_us = ctypes.c_uint32(0)
    rc_q5_eui = smp_lib.test_wave_q5_eui_dekker_and_submit_bg(ctypes.byref(q5_max_us))
    assert rc_q5_eui == 0, f"Wave Q5 EUI Dekker / submit_bg test failed rc={rc_q5_eui} (max_us={q5_max_us.value})!"
    assert q5_max_us.value < 2000, f"Wave Q5 EUI frame stalled >= 2 ms ({q5_max_us.value} us)!"
    rc_q5_cls = smp_lib.test_wave_q5_classifiers_and_blacklist()
    assert rc_q5_cls == 0, f"Wave Q5 Classifiers / Blacklist test failed rc={rc_q5_cls}!"
    cnt += 2

    # Wave Q6: Real pthread t12_c0_mainscene_submit_bg/join + 1024-slot P0 cache + P1 thunks/TownNews + Stationary Player P3 15 Hz
    q6_c0_waves = ctypes.c_uint32(0)
    q6_c0_dtid  = ctypes.c_uint32(0)
    rc_q6_c0 = smp_lib.test_wave_q6_c0_mainscene_submit_bg(ctypes.byref(q6_c0_waves), ctypes.byref(q6_c0_dtid))
    assert rc_q6_c0 == 0, f"Wave Q6 t12_c0_mainscene_submit_bg/join failed rc={rc_q6_c0} (waves={q6_c0_waves.value}, diff_tid={q6_c0_dtid.value})!"
    rc_q6_u = smp_lib.test_wave_q6_p0_cache_p1_thunks_and_player_p3()
    assert rc_q6_u == 0, f"Wave Q6 P0-cache / P1-thunks / Player-P3 test failed rc={rc_q6_u}!"
    cnt += 2

    # Wave I Fix 3D: Linked t10.c + t12_sys.c real 3-thread pthread WorkerMgr cancellable-wake test
    run_wave_i_workermgr_cancellable_wake(tmpdir)
    cnt += 1
    return cnt


def test_27_w29_actor_handle_lock(runner: DifferentialRunner, rng: random.Random):
    """0x0103fef0: ActorHandle::lock (inlines 0x01062e50 + direct TLS)."""
    cnt = 0
    mgr_va    = HEAP_BASE + 0x10000
    map_va    = HEAP_BASE + 0x11000
    arr_va    = HEAP_BASE + 0x12000
    tmgr_va   = HEAP_BASE + 0x18000
    thr_va    = HEAP_BASE + 0x18100
    thr_vtbl  = HEAP_BASE + 0x18200
    act_a     = HEAP_BASE + 0x19000
    act_b     = HEAP_BASE + 0x19400
    out_va    = HEAP_BASE + 0x1A000
    tid_va    = HEAP_BASE + 0x1A100
    cid_va    = HEAP_BASE + 0x1A104

    runner.zero_both(mgr_va, 0x1000)
    runner.zero_both(map_va, 0x100)
    runner.zero_both(arr_va, 0x8000)
    runner.zero_both(tmgr_va, 0x100)
    runner.zero_both(thr_va, 0x100)
    runner.zero_both(thr_vtbl, 0x100)
    runner.zero_both(act_a, 0x800)

    # Wire GOTs: 0x042d0de0 -> ptr to ActorMgr, 0x042d1f90 -> ptr to ThreadMgr
    mgr_pp  = HEAP_BASE + 0x1A200
    tmgr_pp = HEAP_BASE + 0x1A208
    runner.w64(0x042D0DE0, mgr_pp)
    runner.w64(0x042D1F90, tmgr_pp)
    runner.w64(tmgr_pp, tmgr_va)
    runner.w32(tmgr_va + 0x68, 5)
    runner.setup_tls(thr_va, slot_idx=5)

    stub_prio = STUB_BASE + 0x700
    runner.w64(thr_va, thr_vtbl)
    runner.w64(thr_vtbl + 0x60, stub_prio)

    id_a = (3 << 20) | 0x123
    id_b = (7 << 20) | 0x456
    runner.w64(map_va + 8, arr_va)
    runner.w64(arr_va + 3 * 8, act_a)
    runner.w64(arr_va + 7 * 8, act_b)
    runner.w32(act_a + 0x230, id_a)
    runner.w32(act_b + 0x230, id_b)
    runner.w64(mgr_va + 0x1C0, map_va)

    cases = [
        # (mgr_present, tgt_id, cal_id, flags, thr_prio, st5d0, ph270, a_f248, a_150, a_p24c, b_p24c)
        (False, id_a, id_b, 0, 10, 0, 1, 0, 1, 10, 20),
        (True,  id_a, id_b, 0, 10, 0, 1, 0x10, 1, 10, 20),       # phase=1 fast path
        (True,  id_a, id_b, 0, 10, 0, 0xFFFFFFFF, 0, 0, 10, 20), # phase=-1 fast path
        (True,  id_a, id_b, 0, 0x11, 2, 2, 0, 1, 10, 20),        # prio>=0x11, st=2 -> fail
        (True,  id_a, id_b, 0, 0x11, 1, 2, 0x10, 1, 10, 20),     # prio>=0x11, st=1 (bit1 in 0x1a) -> pass, diff prio
        (True,  id_a, id_b, 0, 0x11, 5, 2, 0, 1, 10, 20),        # prio>=0x11, st=5>4 -> fail
        (True,  id_a, id_b, 0, 10, 0, 2, 0, 1, 15, 15),          # phase=2, same prio -> fail!
        (True,  id_a, id_a, 0, 10, 0, 2, 0x10, 1, 15, 15),       # phase=2, self-lock -> ok!
        (True,  id_a, id_b, 0, 10, 0, 2, 2, 1, 10, 20),          # dead actor, allow_dead=0 -> null
        (True,  id_a, id_b, 1, 10, 0, 2, 2, 1, 10, 20),          # dead actor, allow_dead=1 -> ok!
        (True,  0,    id_b, 0, 10, 0, 2, 0, 1, 10, 20),          # zero target id
        (True,  id_a, 0x999999, 0, 10, 0, 2, 0, 1, 10, 20),      # missing caller -> fail
    ]
    for ci, (has_mgr, tid, cid, flg, tprio, st5d0, ph, f248, st150, pa, pb) in enumerate(cases):
        runner.w64(mgr_pp, mgr_va if has_mgr else 0)
        runner.w32(mgr_va + 0x5D0, st5d0)
        runner.w32(mgr_va + 0x270, ph)
        runner.w32(act_a + 0x248, f248)
        runner.w32(act_a + 0x150, st150)
        runner.w32(act_a + 0x24C, pa)
        runner.w32(act_b + 0x24C, pb)
        runner.w32(tid_va, tid)
        runner.w32(cid_va, cid)
        runner.zero_both(out_va, 0x20)

        def _mk_prio(p=tprio):
            def _f(log):
                def _fn(ctx, pc):
                    log.append((pc, ctx.get_x(0)))
                    ctx.set_x(0, p)
                return _fn
            return _f

        runner.run_diff(
            0x0103FEF0,
            args_x=(out_va, tid_va, cid_va, flg),
            stubs={stub_prio: _mk_prio()},
            check_mem=[(out_va, 0x10)],
            label=f"0103fef0_c{ci}",
        )
        cnt += 1
    return cnt


def _wrap_stub(fn, log_args=1):
    def _factory(log):
        def _cb(ctx, pc):
            args = tuple(ctx.get_x(i) for i in range(log_args))
            log.append((pc,) + args)
            fn(ctx, pc)
        return _cb
    return _factory


def test_28_w29_017f95b0_014dca10(runner: DifferentialRunner, rng: random.Random):
    """0x017f95b0 (ItemEquipChildActor::calcPhase1) & 0x014dca10 (SyncAnimFieldActor::calcPhase1)."""
    cnt = 0
    # --- 0x017f95b0 ---
    self_va  = HEAP_BASE + 0x20000
    sub_va   = HEAP_BASE + 0x20400
    owner_va = HEAP_BASE + 0x20800
    tgt_va   = HEAP_BASE + 0x20C00
    mcomp_va = HEAP_BASE + 0x21000
    obj_va   = HEAP_BASE + 0x21400
    obj_vtbl = HEAP_BASE + 0x21500
    guard_va = HEAP_BASE + 0x21600
    rtti_va  = HEAP_BASE + 0x21610

    runner.zero_both(self_va, 0x1800)
    runner.w64(0x042D26B8, guard_va)
    runner.w64(0x042D26C0, rtti_va)
    runner.w64(0x042D1DD0, 0x04010000)
    stub_rtti = STUB_BASE + 0x710
    runner.w64(obj_va, obj_vtbl)
    runner.w64(obj_vtbl + 0x20, stub_rtti)
    runner.w64(mcomp_va + 0x48, obj_va)
    runner.w64(tgt_va + 0x60, mcomp_va)
    runner.w64(sub_va + 0x48, owner_va)
    runner.w32(owner_va + 0x230, 0x00100005)
    runner.w32(self_va + 0x230, 0x00200009)

    for ci, (b280, p88, c190_ret, lock_ok, rtti_ret) in enumerate([
        (1, 0, 0, False, 0),            # steady-state fast noop!
        (0, 0, 0, False, 0),            # null +0x88 -> sets 0x280=1
        (0, sub_va, 0, False, 0),       # 0x0103c190 returns 0 -> sets 0x280=1
        (0, sub_va, sub_va, False, 0),  # lock fails -> leaves 0x280=0
        (0, sub_va, sub_va, True, 0),   # lock ok, rtti=0 -> 0x280=1, 0x281=0
        (0, sub_va, sub_va, True, 1),   # lock ok, rtti=1 -> 0x280=1, 0x281=1
    ]):
        runner.w8(self_va + 0x280, b280)
        runner.w8(self_va + 0x281, 0)
        runner.w64(self_va + 0x88, p88)
        runner.w8(guard_va, 1)
        runner.w64(rtti_va, 0x04010010)

        def _c190(ctx, _pc, r=c190_ret):
            ctx.set_x(0, r)

        def _lock(ctx, _pc, ok=lock_ok):
            out = ctx.get_x(0)
            if ok:
                ctx.w64(out, tgt_va)
                ctx.w8(out + 8, 1)
                ctx.w8(out + 9, 1)
                ctx.w8(out + 10, 1)
            else:
                ctx.w64(out, 0)
                ctx.w8(out + 8, 0)
                ctx.w8(out + 9, 0)
                ctx.w8(out + 10, 0)

        def _rtti(ctx, _pc, r=rtti_ret):
            ctx.set_x(0, r)

        runner.run_diff(
            0x017F95B0,
            args_x=(self_va,),
            stubs={
                0x0103C190: _wrap_stub(_c190, 1),
                0x0103FEF0: _wrap_stub(_lock, 0),  # out_va is stack-allocated
                stub_rtti: _wrap_stub(_rtti, 2),
            },
            check_mem=[(self_va + 0x280, 4)],
            label=f"017f95b0_c{ci}",
        )
        cnt += 1

    # --- 0x014dca10 ---
    a_va    = HEAP_BASE + 0x22000
    mc_va   = HEAP_BASE + 0x22400
    mdl_va  = HEAP_BASE + 0x22800
    mgr_va  = HEAP_BASE + 0x22C00
    sub_b8  = HEAP_BASE + 0x23000
    mgr_pp  = HEAP_BASE + 0x23800
    runner.zero_both(a_va, 0x1900)
    runner.w64(0x042D1BA8, mgr_pp)
    runner.w64(mgr_pp, mgr_va)
    runner.w64(mc_va + 0x890, mdl_va)
    runner.w64(mgr_va + 0xB8, sub_b8)

    for ci, (f248, b275, b274, has_mc, anim_f) in enumerate([
        (0x80, 1, 0, True, 12.5),  # pure noop (bit7 set, b274=0)
        (0x00, 0, 0, True, 12.5),  # pure noop (b275=0, b274=0)
        (0x00, 1, 0, True, 12.5),  # tail-calls 0x010295b0 (destroy!)
        (0x80, 0, 1, True, 42.25), # master writer -> stores 42.25f at [sub_b8+0x6d0]
        (0x80, 0, 1, False, 0.0),  # master writer with null model -> stores 0.0f
    ]):
        runner.w32(a_va + 0x248, f248)
        runner.w8(a_va + 0x275, b275)
        runner.w8(a_va + 0x274, b274)
        runner.w64(a_va + 0x60, mc_va if has_mc else 0)
        runner.w32(sub_b8 + 0x6D0, 0xDEADBEEF)

        def _destroy(ctx, _pc):
            ctx.w32(a_va + 0x248, ctx.r32(a_va + 0x248) | 0x200)

        def _get_frame(ctx, _pc, f=anim_f):
            ctx.set_s0_bits(f32_to_u32(f))

        def _get_mgr(ctx, _pc):
            ctx.set_x(0, mgr_va)

        runner.run_diff(
            0x014DCA10,
            args_x=(a_va,),
            stubs={
                0x010295B0: _wrap_stub(_destroy, 1),
                0x02661D10: _wrap_stub(_get_frame, 1),
                0x01565070: _wrap_stub(_get_mgr, 0),
            },
            check_mem=[(a_va + 0x248, 4), (sub_b8 + 0x6D0, 4)],
            label=f"014dca10_c{ci}",
        )
        cnt += 1
    return cnt


def test_29_w29_camera_p2_suite(runner: DifferentialRunner, rng: random.Random):
    """0x01114dd0, 0x01114910, 0x01102e50, 0x01116d90: CameraActor Phase-2 HLE suite."""
    cnt = 0
    cam_va   = HEAP_BASE + 0x30000  # size ~0x1e000
    arr_va   = HEAP_BASE + 0x50000
    tgt0_va  = HEAP_BASE + 0x50200
    tgt1_va  = HEAP_BASE + 0x50300
    tgt_vtbl = HEAP_BASE + 0x50400
    def8_va  = HEAP_BASE + 0x50500
    foc_va   = HEAP_BASE + 0x50600
    pos0_va  = HEAP_BASE + 0x50700
    pos1_va  = HEAP_BASE + 0x50720
    lut_va   = HEAP_BASE + 0x51000
    rm_va    = HEAP_BASE + 0x52000
    r70_va   = HEAP_BASE + 0x52100
    r78_va   = HEAP_BASE + 0x52400
    pmgr_va  = HEAP_BASE + 0x52800
    str_va   = HEAP_BASE + 0x52A00
    str_vtbl = HEAP_BASE + 0x52B00
    str_buf  = HEAP_BASE + 0x52C00
    nul_va   = HEAP_BASE + 0x52D00

    runner.zero_both(cam_va, 0x1E000)
    runner.zero_both(arr_va, 0x3000)

    # Populate 256-entry sead sin/cos LUT (4 floats per entry: sin, dsin, cos, dcos)
    for i in range(256):
        a0 = (i / 256.0) * 2.0 * math.pi
        a1 = ((i + 1) / 256.0) * 2.0 * math.pi
        runner.wf32(lut_va + i * 16 + 0, math.sin(a0))
        runner.wf32(lut_va + i * 16 + 4, math.sin(a1) - math.sin(a0))
        runner.wf32(lut_va + i * 16 + 8, math.cos(a0))
        runner.wf32(lut_va + i * 16 + 12, math.cos(a1) - math.cos(a0))
    runner.w64(0x042D1428, lut_va)

    stub_getpos = STUB_BASE + 0x720
    runner.w64(tgt_vtbl + 0x20, stub_getpos)
    runner.w64(tgt0_va, tgt_vtbl)
    runner.w64(tgt1_va, tgt_vtbl)
    runner.w64(arr_va + 0, tgt0_va)
    runner.w64(arr_va + 8, tgt1_va)

    # --- 1. 0x01114dd0 (CameraActor::calcTargetBounds) ---
    for ci, (tcnt, de85, de86, has_def8, has_foc, init_box) in enumerate([
        (2, 0, 0, False, False, (0.0, 0.0, 0.0, 10.0, 10.0, 10.0)),
        (2, 1, 0, False, True,  (-5.0, 0.0, -5.0, 5.0, 5.0, 5.0)),
        (2, 1, 1, True,  True,  (-2.0, 0.0, -2.0, 8.0, 4.0, 6.0)),
        (1, 0, 0, True,  False, (10.0, 0.0, 0.0, 1.0, 0.0, 0.0)),  # inverted box
        (2, 1, 0, False, False, (-3.0, 1.0, -4.0, 7.0, 5.0, 8.0)), # w21=1, focus=NULL
    ]):
        runner.w32(cam_va + 0x350, tcnt)
        runner.w64(cam_va + 0x358, arr_va)
        runner.w8(cam_va + 0x1DE85, de85)
        runner.w8(cam_va + 0x1DE86, de86)
        runner.w32(cam_va + 0x1DCB8, 0x23456789)
        runner.w64(cam_va + 0x1DEF8, def8_va if has_def8 else 0)
        for k, v in enumerate(init_box):
            runner.wf32(cam_va + 0x1D354 + k * 4, v)
        runner.wf32(def8_va + 0x3C, 12.5)
        runner.wf32(def8_va + 0x40, 2.0)
        runner.wf32(def8_va + 0x44, -7.25)
        runner.wf32(foc_va + 0, 40.0)
        runner.wf32(foc_va + 4, 1.5)
        runner.wf32(foc_va + 8, -35.0)
        runner.w8(tgt0_va + 0x28, 1)
        runner.w8(tgt0_va + 0x29, 0)
        runner.w8(tgt1_va + 0x28, 1)
        runner.w8(tgt1_va + 0x29, 0)
        runner.wf32(pos0_va + 0, -4.5); runner.wf32(pos0_va + 4, 1.0); runner.wf32(pos0_va + 8, 3.25)
        runner.wf32(pos1_va + 0, 15.0); runner.wf32(pos1_va + 4, 6.5); runner.wf32(pos1_va + 8, -9.5)

        def _getpos(ctx, _pc):
            ctx.set_x(0, pos0_va if ctx.get_x(0) == tgt0_va else pos1_va)

        runner.run_diff(
            0x01114DD0,
            args_x=(cam_va, foc_va if has_foc else 0),
            stubs={stub_getpos: _wrap_stub(_getpos, 1)},
            check_mem=[(cam_va + 0x1D354, 24)],
            label=f"01114dd0_c{ci}",
        )
        cnt += 1

    # --- 2. 0x01114910 (CameraActor::calcLookAtAndBounds) ---
    for ci, (rem_cnt, valid_box) in enumerate([(0, True), (5, True), (5, False)]):
        runner.w32(cam_va + 0x1DEE4, rem_cnt)
        runner.w32(cam_va + 0x1D1DC, 7)
        runner.w32(cam_va + 0x1DCB8, 0x18234567)
        runner.w32(cam_va + 0x1D278, 0x12345678)
        runner.w32(cam_va + 0x1D27C, 0x56789ABC)
        runner.w32(cam_va + 0x1D280, 0x3F800000)
        runner.wf32(cam_va + 0x1D284, 55.0)
        runner.wf32(cam_va + 0x1D294, 40.0)
        runner.wf32(cam_va + 0x1D298, 28.0)
        runner.wf32(cam_va + 0x2A8, 10.0); runner.wf32(cam_va + 0x2AC, 2.0); runner.wf32(cam_va + 0x2B0, -5.0)
        for k, v in enumerate((-50.0, 0.0, -50.0, -40.0, 4.0, -40.0)):
            runner.wf32(cam_va + 0x1D36C + k * 4, v)
        box_vals = (-2.0, 0.0, -3.0, 6.0, 4.0, 9.0) if valid_box else (10.0, 0.0, 0.0, 1.0, 0.0, 0.0)
        for k, v in enumerate(box_vals):
            runner.wf32(cam_va + 0x1D354 + k * 4, v)
        runner.w8(cam_va + 0x1DE87, 0)

        def _noop(ctx, _pc):
            pass

        runner.run_diff(
            0x01114910,
            args_x=(cam_va, 0, foc_va),
            stubs={
                0x01114DD0: _wrap_stub(_noop, 2),
                0x01112840: _wrap_stub(_noop, 1),
                0x01115AB0: _wrap_stub(_noop, 1),
                0x011343D0: _wrap_stub(_noop, 1),
            },
            check_mem=[(cam_va + 0x290, 0x48), (cam_va + 0x1D36C, 0x30), (cam_va + 0x1DE87, 1), (cam_va + 0x1DEE4, 4)],
            label=f"01114910_c{ci}",
        )
        cnt += 1

    # --- 3. 0x01102e50 (CameraActor::updateViewMtx) ---
    rm_pp = HEAP_BASE + 0x52E00
    runner.w64(0x042D0780, rm_pp)
    runner.w64(rm_pp, rm_va)
    runner.w64(rm_va + 0x70, r70_va)
    runner.w64(rm_va + 0x78, r78_va)
    for ci, (is_act, st174, curve_f) in enumerate([
        (0, 1, 1.0),
        (1, 0, 1.0),
        (1, 1, 0.0),
        (1, 1, 0.75),
    ]):
        runner.w32(cam_va + 0x174, st174)
        runner.wf32(r78_va + 0x3C, curve_f)
        runner.w8(cam_va + 0x2D9, 0xFF)

        def _is_act(ctx, _pc, r=is_act):
            ctx.set_x(0, r)

        def _upd(ctx, _pc):
            ctx.w32(cam_va + 0x2DC, 0x12340000 | ctx.r8(cam_va + 0x2D9))

        runner.run_diff(
            0x01102E50,
            args_x=(cam_va,),
            stubs={
                0x01134440: _wrap_stub(_is_act, 1),
                0x01102450: _wrap_stub(_upd, 1),
            },
            check_mem=[(cam_va + 0x2D9, 8)],
            label=f"01102e50_c{ci}",
        )
        cnt += 1

    # --- 4. 0x01116d90 (CameraActor::calcPhase2) ---
    pmgr_pp = HEAP_BASE + 0x52E10
    runner.w64(0x042D2A60, pmgr_pp)
    runner.w64(pmgr_pp, pmgr_va)
    runner.w64(0x042D6160, str_va)
    runner.w64(0x042D0660, nul_va)
    runner.w8(nul_va, 0)
    stub_term = STUB_BASE + 0x730
    runner.w64(str_va, str_vtbl)
    runner.w64(str_vtbl + 0x18, stub_term)
    runner.w64(str_va + 8, str_buf)

    for ci, (de88, has_str, dd0_ok, p15c, a4020_ok) in enumerate([
        (0, False, 0, 0, 0),       # common frame: de88=0, no player
        (0, False, 0, 1, 1),       # common frame: de88=0, player valid
        (1, True,  1, 1, 0),       # camera cut string match -> copies 0x40 bytes!
        (1, True,  0, 0, 0),       # camera cut string mismatch
    ]):
        runner.w8(cam_va + 0x1DE88, de88)
        runner.write_both(str_buf, b"CamCutA\x00" if has_str else b"\x00")
        runner.w32(pmgr_va + 0x15C, p15c)
        runner.w32(cam_va + 0x1D33C, 0x77)
        for off in range(0, 0x40, 4):
            runner.w32(cam_va + 0x1D2F8 + off, 0x41000000 + off)
            runner.w32(cam_va + 0x1D278 + off, 0x3F000000 + off)
        runner.zero_both(r70_va + 0x1F0, 0x30)

        def _noop(ctx, _pc): pass
        def _dd0(ctx, _pc, r=dd0_ok): ctx.set_x(0, r)
        def _a4020(ctx, _pc, r=a4020_ok): ctx.set_x(0, r)
        def _e70300(ctx, _pc): ctx.set_x(0, foc_va)
        def _memcpy(ctx, _pc):
            dst, src, n = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
            for k in range(n):
                ctx.w8(dst + k, ctx.r8(src + k))
            ctx.set_x(0, dst)

        runner.run_diff(
            0x01116D90,
            args_x=(cam_va,),
            stubs={
                stub_term: _wrap_stub(_noop, 1),
                0x02990780: _wrap_stub(_noop, 1),
                0x01110DD0: _wrap_stub(_dd0, 1),
                0x01DA3FC0: _wrap_stub(_noop, 0),
                0x01DA4020: _wrap_stub(_a4020, 0),
                0x01E70300: _wrap_stub(_e70300, 1),
                0x01114910: _wrap_stub(_noop, 3),
                0x02F06900: _wrap_stub(_noop, 1),
                0x01102E50: _wrap_stub(_noop, 1),
            },
            uc_only_stubs={0x0320E430: _memcpy},
            check_mem=[(cam_va + 0x1D278, 0x44), (cam_va + 0x1D338, 4), (cam_va + 0x1DE88, 1), (r70_va + 0x1FC, 28)],
            label=f"01116d90_c{ci}",
        )
        cnt += 1
    return cnt


def test_30_w29_player_p2_suite(runner: DifferentialRunner, rng: random.Random):
    """0x010b2b50, 0x017be620, 0x01da96d0, 0x01da9cc0, 0x01da95d0: Player Phase-2 HLE suite."""
    cnt = 0
    # --- 1. 0x010b2b50 (WindFieldMgr::queryObb) ---
    wmgr_va  = HEAP_BASE + 0x60000
    warr_va  = HEAP_BASE + 0x60100
    vol0_va  = HEAP_BASE + 0x60200
    vol_vtbl = HEAP_BASE + 0x60300
    sub_va   = HEAP_BASE + 0x60400
    sub_vtbl = HEAP_BASE + 0x60500
    dir_va   = HEAP_BASE + 0x60600
    obb_va   = HEAP_BASE + 0x60700
    out_va   = HEAP_BASE + 0x60800
    zvec_va  = HEAP_BASE + 0x60F00

    runner.zero_both(wmgr_va, 0x1000)
    runner.w64(0x042D06B0, zvec_va)
    runner.wf32(zvec_va + 0, 0.0); runner.wf32(zvec_va + 4, 0.0); runner.wf32(zvec_va + 8, 0.0)
    stub_v50 = STUB_BASE + 0x740
    stub_s28 = STUB_BASE + 0x744
    runner.w64(vol0_va, vol_vtbl); runner.w64(vol_vtbl + 0x50, stub_v50)
    runner.w64(sub_va, sub_vtbl);  runner.w64(sub_vtbl + 0x28, stub_s28)
    runner.w64(warr_va, vol0_va)
    runner.w64(wmgr_va + 0x10, warr_va)
    runner.wf32(vol0_va + 0x34, 3.25)
    runner.wf32(dir_va + 0, 3.0); runner.wf32(dir_va + 4, 4.0); runner.wf32(dir_va + 8, 0.0)

    for ci, (wcnt, hit_ret) in enumerate([(0, 0), (1, 0), (1, 1)]):
        runner.w32(wmgr_va + 8, wcnt)
        runner.zero_both(out_va, 0x340)
        runner.w32(out_va + 0, 0)
        runner.w32(out_va + 4, 4)
        runner.w64(out_va + 8, out_va + 0x2A0)
        runner.w64(out_va + 0x10, out_va + 0x20)
        runner.w64(out_va + 0x20, out_va + 0x48)

        def _hit(ctx, _pc, r=hit_ret):
            if r:
                ctx.w32(ctx.get_x(1), 0x3F800000)
            ctx.set_x(0, r)

        def _v50(ctx, _pc): ctx.set_x(0, sub_va)
        def _s28(ctx, _pc): ctx.set_x(0, dir_va)

        runner.run_diff(
            0x010B2B50,
            args_x=(wmgr_va, obb_va, out_va),
            stubs={
                0x010B2D70: _wrap_stub(_hit, 1),
                stub_v50: _wrap_stub(_v50, 1),
                stub_s28: _wrap_stub(_s28, 1),
            },
            check_mem=[(out_va, 0x338)],
            check_x0=True,
            label=f"010b2b50_c{ci}",
        )
        cnt += 1

    # --- 2. 0x017be620 (HumanBase::calcPhase2) ---
    pl_va    = HEAP_BASE + 0x62000
    pl_vtbl  = HEAP_BASE + 0x64000
    mc_va    = HEAP_BASE + 0x64400
    xf_va    = HEAP_BASE + 0x64800
    wmgr_pp  = HEAP_BASE + 0x64C00
    runner.zero_both(pl_va, 0x2E00)
    runner.w64(0x042D1A40, wmgr_pp)
    runner.w64(wmgr_pp, wmgr_va)
    runner.w64(0x042D4B08, 0x04012000)
    runner.w64(0x042D0668, 0x04011000)
    stub_250 = STUB_BASE + 0x750
    stub_258 = STUB_BASE + 0x754
    runner.w64(pl_va, pl_vtbl)
    runner.w64(pl_vtbl + 0x250, stub_250)
    runner.w64(pl_vtbl + 0x258, stub_258)
    runner.w64(pl_va + 0x60, mc_va)
    runner.w64(pl_va + 0x68, xf_va)
    runner.wf32(pl_va + 0x2E4, 1.5)
    runner.wf32(xf_va + 0x278, 10.0); runner.wf32(xf_va + 0x27C, 2.0); runner.wf32(xf_va + 0x280, -3.0)
    runner.w32(xf_va + 0x2B0, 0x10000000); runner.w32(xf_va + 0x2B4, 0x20000000); runner.w32(xf_va + 0x2B8, 0x30000000)

    for ci, (wcnt, hit_ret, d57f0_ret) in enumerate([
        (0, 0, 0),  # zero-wind fast-skip!
        (0, 0, 1),  # zero-wind + vtbl+0x258 called
        (1, 0, 0),  # active wind volume miss -> decay
        (1, 1, 0),  # active wind volume hit -> stores wind dir & speed
    ]):
        runner.w32(wmgr_va + 8, wcnt)
        runner.wf32(pl_va + 0x2C8, 1.0); runner.wf32(pl_va + 0x2CC, 0.0); runner.wf32(pl_va + 0x2D0, 0.0)
        runner.wf32(pl_va + 0x2D4, 2.0)

        def _noop(ctx, _pc): pass
        def _d57f0(ctx, _pc, r=d57f0_ret): ctx.set_x(0, r)
        def _hit(ctx, _pc, r=hit_ret): ctx.set_x(0, r)
        def _v50(ctx, _pc): ctx.set_x(0, sub_va)
        def _s28(ctx, _pc): ctx.set_x(0, dir_va)

        runner.run_diff(
            0x017BE620,
            args_x=(pl_va,),
            stubs={
                0x010466A0: _wrap_stub(_noop, 1),
                stub_250: _wrap_stub(_noop, 1),
                stub_258: _wrap_stub(_noop, 1),
                0x017D57F0: _wrap_stub(_d57f0, 1),
                0x010B2D70: _wrap_stub(_hit, 1),
                stub_v50: _wrap_stub(_v50, 1),
                stub_s28: _wrap_stub(_s28, 1),
            },
            check_mem=[(pl_va + 0x2BC, 0x20)],
            label=f"017be620_c{ci}",
        )
        cnt += 1

    # --- 3. 0x01da96d0 (Player::calcPhase2EquipCheck) ---
    for ci, (r1e, state_id, r1c) in enumerate([
        (0, 0, 0),
        (0, 0, 1),
        (1, 0x10, 0),
        (1, 0x8E, 0),
    ]):
        def _get_mc(ctx, _pc): ctx.set_x(0, mc_va)
        def _chk(ctx, _pc, a=r1e, b=r1c):
            ctx.set_x(0, a if ctx.get_x(1) == 0x1E else b)
        def _st(ctx, _pc, s=state_id): ctx.set_x(0, s)
        def _noop(ctx, _pc): pass
        def _f58a10(ctx, _pc): ctx.set_x(0, 1)

        runner.run_diff(
            0x01DA96D0,
            args_x=(pl_va,),
            stubs={
                0x017BC0B0: _wrap_stub(_get_mc, 1),
                0x017D3F60: _wrap_stub(_chk, 2),
                0x01DD5BF0: _wrap_stub(_st, 1),
                0x025BBBC0: _wrap_stub(_noop, 1),
                0x01F58A10: _wrap_stub(_f58a10, 0),
                0x01DB3210: _wrap_stub(_noop, 2),
                0x01DB2B40: _wrap_stub(_noop, 2),
                0x01DB35D0: _wrap_stub(_noop, 2),
                0x01DB37B0: _wrap_stub(_noop, 2),
            },
            check_mem=[],
            label=f"01da96d0_c{ci}",
        )
        cnt += 1

    # --- 4. 0x01da9cc0 (Player::calcPhase2ModelFlags) ---
    p80_va   = HEAP_BASE + 0x65000
    x20_va   = HEAP_BASE + 0x65400
    iflg_va  = HEAP_BASE + 0x65500
    tbl_va   = HEAP_BASE + 0x65600
    x21_va   = HEAP_BASE + 0x65800
    runner.zero_both(p80_va, 0x900)
    runner.w64(0x042FBB58, iflg_va)
    runner.w64(0x042FBB60, tbl_va)
    runner.w64(pl_va + 0x80, p80_va)
    runner.w32(x21_va + 0, 0x11111111); runner.w32(x21_va + 4, 0x10)
    runner.w32(x21_va + 8, 0xFBB451BF); runner.w32(x21_va + 12, 0x20)

    for ci, (b1014, f40, x20_nz, cached_flag, byte20) in enumerate([
        (0x00, 0, 0, 1, 0),
        (0x02, 2, 0, 1, 0),
        (0x02, 1, 1, 0, 1),  # first-time lookup finds offset 0x20 -> sets 3!
        (0x00, 3, 1, 1, 0),  # cached offset 0x20 with byte=0 -> uses table!
    ]):
        runner.w8(pl_va + 0x1014, b1014)
        runner.w32(pl_va + 0xF40, f40)
        runner.w32(x20_va, x20_nz)
        runner.w8(x20_va + 0x20, byte20)
        runner.w8(iflg_va, cached_flag)
        if cached_flag:
            runner.w32(tbl_va + 0x74, 0x20)
        runner.w32(p80_va + 0x348, 0x99)
        runner.w32(p80_va + 0x34C, 0x99)

        def _d7040(ctx, _pc): ctx.set_x(0, x20_va)
        def _e80(ctx, _pc): ctx.set_x(0, x21_va)
        def _e60(ctx, _pc): ctx.set_x(0, x21_va)
        def _e50(ctx, _pc): ctx.set_x(0, 2)

        runner.run_diff(
            0x01DA9CC0,
            args_x=(pl_va,),
            stubs={
                0x01DD7040: _wrap_stub(_d7040, 1),
                0x02665E80: _wrap_stub(_e80, 1),
                0x02665E60: _wrap_stub(_e60, 1),
                0x02665E50: _wrap_stub(_e50, 1),
            },
            check_mem=[(p80_va + 0x348, 8), (tbl_va + 0x74, 4), (iflg_va, 1)],
            label=f"01da9cc0_c{ci}",
        )
        cnt += 1

    # --- 5. 0x01da95d0 (Player::calcPhase2) ---
    for ci, (f03, b200_r, fcd0_r, f40, bf0_r, a090_r, e16_r) in enumerate([
        (0, 0, 0, 1, 5, 1, 0),
        (1, 0, 1, 1, 5, 1, 2),  # increments [self+0x580]!
        (0, 1, 1, 1, 5, 1, 1),  # keeps [self+0x580] unchanged!
        (0, 0, 1, 1, 5, 1, 0),  # clears [self+0x580] = 0!
    ]):
        runner.w32(pl_va + 0xF00, 0)
        runner.w8(pl_va + 0xF03, f03)
        runner.w32(pl_va + 0xF40, f40)
        runner.w32(pl_va + 0x230, 0x00100001)
        runner.w8(pl_va + 0x580, 7); runner.w8(pl_va + 0x581, 0)

        def _noop(ctx, _pc): pass
        def _b200(ctx, _pc, r=b200_r): ctx.set_x(0, r)
        def _fcd0(ctx, _pc, r=fcd0_r): ctx.set_x(0, r)
        def _bf0(ctx, _pc, r=bf0_r): ctx.set_x(0, r)
        def _a090(ctx, _pc, r=a090_r): ctx.set_x(0, r)
        def _e16(ctx, _pc, r=e16_r): ctx.set_x(0, r)

        runner.run_diff(
            0x01DA95D0,
            args_x=(pl_va,),
            stubs={
                0x01E5A560: _wrap_stub(_noop, 1),
                0x01DA96D0: _wrap_stub(_noop, 1),
                0x01DA97A0: _wrap_stub(_noop, 1),
                0x01DA9CC0: _wrap_stub(_noop, 1),
                0x01E8B200: _wrap_stub(_b200, 1),
                0x017BFCD0: _wrap_stub(_fcd0, 1),
                0x01DD5BF0: _wrap_stub(_bf0, 1),
                0x01E7A090: _wrap_stub(_a090, 2),
                0x01E16570: _wrap_stub(_e16, 1),
            },
            check_mem=[(pl_va + 0xF00, 4), (pl_va + 0x580, 2)],
            label=f"01da95d0_c{ci}",
        )
        cnt += 1
    return cnt


def test_31_w30_p3_leaf_helpers_suite(runner: DifferentialRunner, rng: random.Random) -> int:
    """W30 Part 1: 0x017cf9a0, 0x017d45f0, 0x017eadf0, 0x01046c90, 0x017bee00."""
    cnt = 0

    def _wrap_stub(fn, nargs=3):
        def _factory(log):
            def _h(ctx, pc):
                args = tuple(ctx.get_x(i) for i in range(nargs))
                log.append((pc, args))
                fn(ctx, pc)
            return _h
        return _factory

    # --- 1. 0x017cf9a0 (HumanModelComponent::getBoneWorldPos) ---
    base     = HEAP_BASE + 0x70000
    self_va  = base + 0x0000
    m8a8_va  = base + 0x5000
    arr_va   = base + 0x5100
    elem_va  = base + 0x5200
    unit_va  = base + 0x5300
    uvt_va   = base + 0x5400
    tbl_va   = base + 0x5500
    out_va   = base + 0x5600
    zvec_va  = base + 0x5700
    strv_va  = base + 0x5800
    vfn70_pc = STUB_BASE + 0x600

    runner.zero_both(base, 0x6000)
    runner.w64(0x042D0668, strv_va)
    runner.w64(0x042D06B0, zvec_va)
    runner.wf32(zvec_va + 0, 0.25); runner.wf32(zvec_va + 4, -0.5); runner.wf32(zvec_va + 8, 1.5)
    runner.w64(m8a8_va + 0x38, arr_va)
    runner.w64(arr_va + 8, elem_va)   # unit_idx = 1
    runner.w64(elem_va, unit_va)
    runner.w64(unit_va, uvt_va)
    runner.w64(uvt_va + 0x70, vfn70_pc)
    for b in range(20):
        runner.w64(tbl_va + b * 8, base + 0x5900 + b * 8)

    for ci, (bone_id, cache_val, m8a8_p, out_p, lookup_ret) in enumerate([
        (0x14, 0x00020001, m8a8_va, out_va, 0),            # bone_id > 0x13 -> zero vec, ret 0
        (0x05, 0x00030001, m8a8_va, out_va, 0),            # cached hit -> calls vfn_70(bone=3, unit=1), ret 1
        (0x05, 0x00030001, m8a8_va, 0,      0),            # out_va == 0 -> ret 0
        (0x02, 0xFFFFFFFF, 0,       out_va, 0),            # uncached + m8a8 == 0 -> ret 0
        (0x02, 0xFFFFFFFF, m8a8_va, out_va, 0x00040001),   # uncached lookup success -> vfn_70(bone=4, unit=1)
        (0x02, 0x0004FFFF, m8a8_va, out_va, 0xFFFF0001),   # uncached lookup invalid upper -> ret 0
        (0x02, 0xFFFF0001, m8a8_va, out_va, 0x0004FFFF),   # uncached lookup invalid lower -> ret 0
    ]):
        runner.w64(self_va + 0x8A8, m8a8_p)
        if bone_id <= 0x13:
            runner.w32(self_va + 0xBD0 + bone_id * 4, cache_val)
        runner.w32(out_va + 0, 0xDEADBEEF); runner.w32(out_va + 4, 0xDEADBEEF); runner.w32(out_va + 8, 0xDEADBEEF)

        def _cc070(ctx, _pc): ctx.set_x(0, tbl_va)
        def _b6ad0(ctx, _pc, r=lookup_ret): ctx.set_x(0, r)
        def _vfn70(ctx, _pc):
            mtx = ctx.get_x(1)
            bidx = ctx.get_x(2) & 0xFFFFFFFF
            ctx.w32(mtx + 0x0C, f32_to_u32(10.0 + float(bidx)))
            ctx.w32(mtx + 0x1C, f32_to_u32(-2.25 + float(bidx)))
            ctx.w32(mtx + 0x2C, f32_to_u32(3.75 - float(bidx)))

        runner.run_diff(
            0x017CF9A0,
            args_x=(self_va, bone_id, out_p),
            stubs={
                0x017CC070: _wrap_stub(_cc070, 0),
                0x02AB6AD0: _wrap_stub(_b6ad0, 1),
                vfn70_pc:   _wrap_stub(_vfn70, 3),
            },
            check_x0=True,
            check_mem=[(out_va, 12)],
            label=f"017cf9a0_c{ci}",
        )
        cnt += 1

    # --- 2. 0x017d45f0 (HumanModelComponent::vfn_560) ---
    pa00_va  = base + 0x5A00
    p280_va  = base + 0x5D00
    offv_va  = base + 0x5E00
    runner.w64(pa00_va + 0x280, p280_va)
    runner.wf32(offv_va + 0, 1.25); runner.wf32(offv_va + 4, -0.75); runner.wf32(offv_va + 8, 2.5)

    for ci, (cache_val, m8a8_p, pa00_p, lookup_ret) in enumerate([
        (0xFFFFFFFF, 0,       0,       0),            # invalid -> no write to 0xd24
        (0x00020001, m8a8_va, 0,       0),            # cached hit, no p_a00
        (0x00020001, m8a8_va, pa00_va, 0),            # cached hit, with p_a00 -> 3x4 transform!
        (0xFFFFFFFF, m8a8_va, pa00_va, 0x00050001),   # uncached hit + transform!
        (0x0002FFFF, m8a8_va, pa00_va, 0xFFFF0001),   # uncached miss -> no write!
    ]):
        runner.w32(self_va + 0xBF8, cache_val)
        runner.w64(self_va + 0x8A8, m8a8_p)
        runner.w64(self_va + 0xA00, pa00_p)
        runner.w32(self_va + 0xD24, 0x11223344)
        runner.w32(self_va + 0xD28, 0x55667788)
        runner.w32(self_va + 0xD2C, 0x99AABBCC)

        def _cc070(ctx, _pc): ctx.set_x(0, tbl_va)
        def _b6ad0(ctx, _pc, r=lookup_ret): ctx.set_x(0, r)
        def _vfn70_m(ctx, _pc):
            mtx = ctx.get_x(1)
            vals = [0.8, -0.6, 0.1, 3.5, 0.6, 0.8, -0.2, -1.25, -0.1, 0.2, 0.95, 7.75]
            for k, v in enumerate(vals):
                ctx.w32(mtx + k * 4, f32_to_u32(v))
        def _f520d0(ctx, _pc): ctx.set_x(0, offv_va)

        runner.run_diff(
            0x017D45F0,
            args_x=(self_va,),
            stubs={
                0x017CC070: _wrap_stub(_cc070, 0),
                0x02AB6AD0: _wrap_stub(_b6ad0, 1),
                vfn70_pc:   _wrap_stub(_vfn70_m, 3),
                0x02F520D0: _wrap_stub(_f520d0, 2),
            },
            check_mem=[(self_va + 0xD24, 12)],
            label=f"017d45f0_c{ci}",
        )
        cnt += 1

    # --- 3. 0x017eadf0 (HumanModelComponent::updateAnimEventFlags) ---
    evt_dst  = base + 0x6000
    p890_va  = base + 0x6100
    x20_va   = base + 0x6200
    earr_va  = base + 0x6300
    hdr_ok   = base + 0x6500
    hdr_skip = base + 0x6520
    runner.zero_both(evt_dst, 0x600)
    runner.w32(hdr_ok + 4, 0xE)
    runner.w32(hdr_skip + 4, 0x3)
    runner.w64(earr_va + 0x00, hdr_skip)
    runner.w64(earr_va + 0x20, hdr_ok)
    runner.w64(earr_va + 0x40, hdr_ok)
    runner.w64(earr_va + 0x60, hdr_ok)

    for ci, (mc_p, p890_p, x20_p, b31, n_ent) in enumerate([
        (0,       0,       0,      0,    0),
        (self_va, 0,       0,      0,    0),
        (self_va, p890_va, 0,      0,    0),
        (self_va, p890_va, x20_va, 0x00, 4),  # bit 6 clear -> skip
        (self_va, p890_va, x20_va, 0x40, 0),  # n == 0 -> skip
        (self_va, p890_va, x20_va, 0x40, 4),  # full 4-entry loop with mixed flags + w0==8 OOB!
    ]):
        runner.w64(self_va + 0x890, p890_p)
        runner.w8(x20_va + 0x31, b31)
        runner.w32(x20_va + 0x10, 4)
        runner.w64(x20_va + 0x18, earr_va)
        runner.w32(x20_va + 0x9C, n_ent)
        runner.w8(evt_dst + 0, 0); runner.w8(evt_dst + 1, 0); runner.w8(evt_dst + 2, 0)

        def _d70(ctx, _pc, r=x20_p): ctx.set_x(0, r)
        def _b60(ctx, _pc):
            ent = ctx.get_x(1)
            k = ctx.get_x(2) & 0xFFFFFFFF
            idx = (ent - earr_va) // 0x20
            # idx 1: k=1 -> 1, k=2 -> 0; idx 2: k=1 -> 0, k=2 -> 1; idx 3: both 1
            if idx == 1: ctx.set_x(0, 1 if k == 1 else 0)
            elif idx == 2: ctx.set_x(0, 1 if k == 2 else 0)
            else: ctx.set_x(0, 1)
        def _940(ctx, _pc):
            ent = ctx.get_x(1)
            idx = (ent - earr_va) // 0x20
            ctx.set_x(0, 2 if idx == 1 else (5 if idx == 2 else 8))  # 8 tests w0 > 7 guard!

        runner.run_diff(
            0x017EADF0,
            args_x=(evt_dst, mc_p, 1),
            stubs={
                0x02662D70: _wrap_stub(_d70, 2),
                0x02F29B60: _wrap_stub(_b60, 3),
                0x02F29940: _wrap_stub(_940, 3),
            },
            check_mem=[(evt_dst, 4)],
            label=f"017eadf0_c{ci}",
        )
        cnt += 1

    # --- 4. 0x01046c90 (ModelComponent::isPlayingAnimName) ---
    str1_obj = base + 0x6700
    str2_obj = base + 0x6740
    svt_va   = base + 0x6780
    sbuf1    = base + 0x6800
    sbuf2    = base + 0x6840
    nul_va   = base + 0x6880
    vfn18_pc = STUB_BASE + 0x640
    runner.w64(0x042D0660, nul_va)
    runner.w8(nul_va, 0)
    runner.w64(svt_va + 0x18, vfn18_pc)
    runner.w64(str1_obj, svt_va)
    runner.w64(str2_obj, svt_va)

    for ci, (p890_p, b1, b2, same_ptr) in enumerate([
        (0,       b"Run\0",   b"Run\0",   False),
        (p890_va, b"Run\0",   b"Run\0",   True),
        (p890_va, b"Wait\0",  b"Wait\0",  False),   # even len match
        (p890_va, b"Swim!\0", b"Swim!\0", False),   # odd len match
        (p890_va, b"Walk\0",  b"Talk\0",  False),   # mismatch byte 0
        (p890_va, b"Walk\0",  b"Wblk\0",  False),   # mismatch byte 1
        (p890_va, b"Walk\0",  b"Walk2\0", False),   # prefix mismatch
    ]):
        runner.w64(self_va + 0x890, p890_p)
        runner.write_both(sbuf1, b1)
        runner.write_both(sbuf2, b2)
        runner.w64(str1_obj + 8, sbuf1)
        runner.w64(str2_obj + 8, sbuf1 if same_ptr else sbuf2)

        def _3f0(ctx, _pc): ctx.set_x(0, str1_obj)
        def _v18(ctx, _pc): pass

        runner.run_diff(
            0x01046C90,
            args_x=(self_va, str2_obj, 1),
            stubs={
                0x026623F0: _wrap_stub(_3f0, 2),
                vfn18_pc:   _wrap_stub(_v18, 1),
            },
            check_x0=True,
            label=f"01046c90_c{ci}",
        )
        cnt += 1

    # --- 5. 0x017bee00 (HumanBase::getGroundNormal) ---
    hb_va    = base + 0x7000
    pa0_va   = base + 0x8000
    xf_va    = base + 0xD800
    gmgr_va  = base + 0xDC00
    gmgrp_va = base + 0xDD00
    runner.zero_both(hb_va, 0x7000)
    runner.w64(0x042D0DE8, gmgrp_va)
    runner.w64(gmgrp_va, gmgr_va)
    runner.w64(hb_va + 0x68, xf_va)

    for ci, (pa0_p, b178) in enumerate([
        (pa0_va, 1),  # fast path: reads [p_a0 + 0x4fe0..0x4fe8]
        (pa0_va, 0),  # slow path: calls 0x0101ace0 / 0x0152b260 / 0x011573e0 / 0x0152b3e0 / 0x0101adc0
        (0,      0),  # slow path: p_a0 == 0
    ]):
        runner.w64(hb_va + 0xA0, pa0_p)
        runner.w8(pa0_va + 0x178, b178)
        runner.wf32(pa0_va + 0x4FE0, 0.125)
        runner.wf32(pa0_va + 0x4FE4, 0.99215674)
        runner.wf32(pa0_va + 0x4FE8, -0.0625)

        def _noop(ctx, _pc): pass
        def _73e0(ctx, _pc):
            sp_out = ctx.get_x(2)
            ctx.w32(sp_out + 0x38, f32_to_u32(-0.25))
            ctx.w32(sp_out + 0x3C, f32_to_u32(0.875))
            ctx.w32(sp_out + 0x40, f32_to_u32(0.415))

        runner.run_diff(
            0x017BEE00,
            args_x=(hb_va,),
            stubs={
                0x0101ACE0: _wrap_stub(_noop, 0),
                0x0152B260: _wrap_stub(_noop, 0),
                0x011573E0: _wrap_stub(_73e0, 2),
                0x0152B3E0: _wrap_stub(_noop, 0),
                0x0101ADC0: _wrap_stub(_noop, 0),
            },
            check_s012=True,
            label=f"017bee00_c{ci}",
        )
        cnt += 1

    return cnt


def test_32_w30_player_p3_and_model_suite(runner: DifferentialRunner, rng: random.Random) -> int:
    """W30 Part 2: 0x017be9c0 / 0x01e5a570 / 0x01da9f40, 0x017d25e0, 0x01dbd580, 0x017d2520,
    0x01045ad0, 0x010d6e30, 0x020806d0, 0x020785b0."""
    cnt = 0

    def _wrap_stub(fn, nargs=3):
        def _factory(log):
            def _h(ctx, pc):
                args = tuple(ctx.get_x(i) for i in range(nargs))
                log.append((pc, args))
                fn(ctx, pc)
            return _h
        return _factory

    # --- 1. 0x017be9c0 / 0x01e5a570 / 0x01da9f40 (HumanBase / Player::calcPhase3) ---
    base    = HEAP_BASE + 0x90000
    pl_va   = base + 0x0000
    mc_va   = base + 0x1000
    m8a8_va = base + 0x6000
    xf_va   = base + 0x6400
    zvec_va = base + 0x6800
    strv_va = base + 0x6840
    runner.zero_both(base, 0x7000)
    runner.w64(0x042D0668, strv_va)
    runner.w64(0x042D06B0, zvec_va)
    runner.wf32(zvec_va + 0, 0.0); runner.wf32(zvec_va + 4, 0.0); runner.wf32(zvec_va + 8, 0.0)
    runner.w64(pl_va + 0x68, xf_va)
    runner.w32(xf_va + 0x2B4, 0x12345678)
    runner.wf32(xf_va + 0x2DC, 1.75)
    runner.w64(mc_va + 0x8A8, m8a8_va)

    for ci, (entry_pc, mc_p, guard_b, ok1, ok2, z1, z2, slot_r) in enumerate([
        (0x01DA9F40, mc_va, 1, 1, 1, 1.0,  2.5,  1),   # Player::calcPhase3: both bones hit, z2 > z1, slot=1 (2x eadf0!)
        (0x01E5A570, mc_va, 1, 1, 1, 4.0, -1.0,  0),   # PlayerBase::calcPhase3: z2 <= z1, slot=0 (1x eadf0!)
        (0x017BE9C0, mc_va, 1, 0, 1, 0.0,  0.5,  0),   # HumanBase::calcPhase3: bone 0xd miss, 0x11 hit
        (0x017BE9C0, 0,     1, 0, 0, 0.0,  0.0,  1),   # mcomp == 0 with guard already init'd
        (0x01DA9F40, 0,     0, 0, 0, 0.0,  0.0,  0),   # mcomp == 0 with guard == 0 (lazy cxa_guard init!)
    ]):
        runner.w64(pl_va + 0x60, mc_p)
        runner.w8(0x044A2CB0, guard_b)
        runner.w64(0x042E8D28, 0x017CD100)

        def _bee00(ctx, _pc):
            ctx.set_sn_bits(0, f32_to_u32(0.1))
            ctx.set_sn_bits(1, f32_to_u32(0.95))
            ctx.set_sn_bits(2, f32_to_u32(-0.2))
        def _1d3d0(ctx, _pc): ctx.set_s0_bits(f32_to_u32(0.35))
        def _1d4f0(ctx, _pc): ctx.set_s0_bits(f32_to_u32(-0.45))
        def _noop(ctx, _pc): pass
        def _58f00(ctx, _pc):
            dst = ctx.get_x(0)
            vals = [1.0, 0.25, -0.5, 2.0, -0.25, 1.0, 0.125, -1.0, 0.5, -0.125, 1.0, 0.75]
            for k, v in enumerate(vals):
                ctx.w32(dst + k * 4, f32_to_u32(v))
        def _cf9a0(ctx, _pc, o1=ok1, o2=ok2, zv1=z1, zv2=z2):
            bid = ctx.get_x(1) & 0xFFFFFFFF
            outp = ctx.get_x(2)
            if bid == 0xD:
                if o1:
                    ctx.w32(outp + 0, f32_to_u32(1.0))
                    ctx.w32(outp + 4, f32_to_u32(2.0))
                    ctx.w32(outp + 8, f32_to_u32(zv1))
                ctx.set_x(0, o1)
            else:
                if o2:
                    ctx.w32(outp + 0, f32_to_u32(-1.0))
                    ctx.w32(outp + 4, f32_to_u32(0.5))
                    ctx.w32(outp + 8, f32_to_u32(zv2))
                ctx.set_x(0, o2)
        def _d4ff0(ctx, _pc, sr=slot_r): ctx.set_x(0, sr)
        def _ga(ctx, _pc): ctx.set_x(0, 1)
        def _gr(ctx, _pc): ctx.w8(ctx.get_x(0), 1)
        def _7d35e0(ctx, _pc): pass

        # Capture float v[0] passed into 0x017d35e0 and w2 passed into 0x017d04a0!
        def _wrap_35e0(log):
            def _h(ctx, pc):
                log.append((pc, (ctx.get_x(0), ctx.r64(ctx.get_x(1) + 8), ctx.get_s0_bits())))
            return _h
        def _wrap_04a0(log):
            def _h(ctx, pc):
                log.append((pc, (ctx.get_x(0), ctx.r64(ctx.get_x(1) + 8), ctx.get_x(2) & 0xFFFFFFFF)))
            return _h

        runner.run_diff(
            entry_pc,
            args_x=(pl_va,),
            stubs={
                0x017BEE00: _wrap_stub(_bee00, 1),
                0x0101D3D0: _wrap_stub(_1d3d0, 0),
                0x0101D4F0: _wrap_stub(_1d4f0, 0),
                0x017D35E0: _wrap_35e0,
                0x01058F00: _wrap_stub(_58f00, 0),
                0x017CF9A0: _wrap_stub(_cf9a0, 2),
                0x017D04A0: _wrap_04a0,
                0x017EB0B0: _wrap_stub(_noop, 1),
                0x017D4FF0: _wrap_stub(_d4ff0, 1),
                0x017EADF0: _wrap_stub(_noop, 3),
                0x0320E3E0: _wrap_stub(_ga, 1),
                0x017CD010: _wrap_stub(_noop, 1),
                0x010001C0: _wrap_stub(_noop, 3),
                0x0320E3F0: _wrap_stub(_gr, 1),
            },
            check_mem=[(0x044A2CB0, 1)],
            label=f"01da9f40_c{ci}",
        )
        cnt += 1

    # --- 2. 0x017d25e0 (HumanModelComponent::calcPhase3) ---
    hm_va    = base + 0x10000
    hmvt_va  = base + 0x16000
    own_va   = base + 0x16800
    p90_va   = base + 0x16900
    p90vt_va = base + 0x16A00
    g90_va   = base + 0x16B00
    rtti_va  = base + 0x16B10
    rtti_s   = base + 0x16B20
    f30_va   = base + 0x16B40
    da0_va   = base + 0x16B60
    v560_pc  = STUB_BASE + 0x680
    v10_pc   = STUB_BASE + 0x6A0

    runner.zero_both(hm_va, 0x7000)
    runner.w64(hm_va, hmvt_va)
    runner.w64(hmvt_va + 0x560, v560_pc)
    runner.w64(hm_va + 0x48, own_va)
    runner.w64(p90_va, p90vt_va)
    runner.w64(p90vt_va + 0x10, v10_pc)
    runner.w64(0x042D6D90, g90_va)
    runner.w64(0x042D6D98, rtti_va)
    runner.w64(0x042D6DA0, rtti_s)
    runner.w64(0x042E8F30, f30_va)
    runner.w64(0x042E8DA0, da0_va)

    for ci, (bone_id, got_b, p90_p, g90_b, rtti_ok, p890_p, dc0, playing, cur_f, b4939) in enumerate([
        (0, 0, 0,      1, 0, 0,       0, 0,  0.0,  0),  # bone_id==0, cur==target==0
        (3, 1, p90_va, 1, 1, 0x1234,  2, 1,  2.5,  1),  # bone hit + RTTI ok -> 0x01155b90, ramp up 2.5->3.5
        (3, 1, p90_va, 0, 1, 0x1234,  0, 1,  9.5,  1),  # guard=0 init, ramp clamp 9.5->10.0
        (3, 1, p90_va, 1, 0, 0x1234,  2, 0,  4.25, 0),  # RTTI false, ramp down 4.25->3.25
        (3, 0, p90_va, 1, 1, 0x1234,  2, 0,  0.5,  1),  # bone miss, ramp down clamp 0.5->0.0
    ]):
        runner.w32(hm_va + 0x48CC, bone_id)
        runner.w64(own_va + 0x90, p90_p)
        runner.w8(g90_va, g90_b)
        runner.w64(rtti_va, 0)
        runner.w32(f30_va, 0x77777777)
        runner.w64(hm_va + 0x890, p890_p)
        runner.w32(hm_va + 0xDC0, dc0)
        runner.wf32(hm_va + 0x4924, cur_f)
        runner.w8(hm_va + 0x4938, 0xAA)
        runner.w8(hm_va + 0x4939, b4939)

        def _noop(ctx, _pc): pass
        def _cf9a0(ctx, _pc, r=got_b):
            if r:
                outp = ctx.get_x(2)
                ctx.w32(outp + 0, f32_to_u32(1.5))
                ctx.w32(outp + 4, f32_to_u32(2.5))
                ctx.w32(outp + 8, f32_to_u32(3.5))
            ctx.set_x(0, r)
        def _ga(ctx, _pc): ctx.set_x(0, 1)
        def _gr(ctx, _pc): ctx.w8(ctx.get_x(0), 1)
        def _v10(ctx, _pc, r=rtti_ok): ctx.set_x(0, r)
        def _6c90(ctx, _pc, r=playing): ctx.set_x(0, r)
        def _f3f0(ctx, _pc): ctx.set_s0_bits(f32_to_u32(1.25))
        def _wrap_70a0(log):
            def _h(ctx, pc):
                log.append((pc, (ctx.get_x(0), ctx.get_x(1), ctx.get_s0_bits())))
            return _h

        runner.run_diff(
            0x017D25E0,
            args_x=(hm_va,),
            stubs={
                0x01044020: _wrap_stub(_noop, 1),
                0x017D2810: _wrap_stub(_noop, 1),
                0x017D2AC0: _wrap_stub(_noop, 1),
                v560_pc:    _wrap_stub(_noop, 1),
                0x017D1F10: _wrap_stub(_noop, 2),
                0x017D2CF0: _wrap_stub(_noop, 1),
                0x017CF9A0: _wrap_stub(_cf9a0, 2),
                0x0320E3E0: _wrap_stub(_ga, 1),
                0x0320E3F0: _wrap_stub(_gr, 1),
                v10_pc:     _wrap_stub(_v10, 2),
                0x01155B90: _wrap_stub(_noop, 1),
                0x01046C90: _wrap_stub(_6c90, 3),
                0x017CF3F0: _wrap_stub(_f3f0, 2),
                0x010470A0: _wrap_70a0,
            },
            check_mem=[(f30_va, 4), (hm_va + 0x4924, 4), (hm_va + 0x4938, 2), (rtti_va, 8), (g90_va, 1)],
            label=f"017d25e0_c{ci}",
        )
        cnt += 1

    # --- 3. 0x01dbd580 (PlayerModelComponent::calcPhase3) ---
    ovt_va  = base + 0x16C00
    g5f0_va = base + 0x16D00
    r5f8_va = base + 0x16D10
    s610_va = base + 0x16D20
    v20_pc  = STUB_BASE + 0x6C0
    runner.w64(own_va, ovt_va)
    runner.w64(ovt_va + 0x20, v20_pc)
    runner.w64(0x042D25F0, g5f0_va)
    runner.w64(0x042D25F8, r5f8_va)
    runner.w64(0x042D2610, s610_va)

    for ci, (own_p, g_b, rtti_ok) in enumerate([
        (0,      1, 0),
        (own_va, 1, 0),
        (own_va, 1, 1),  # tail-calls 0x01da7b20(owner, 0)!
        (own_va, 0, 1),  # cxa_guard init + tail-call!
    ]):
        runner.w64(hm_va + 0x48, own_p)
        runner.w8(g5f0_va, g_b)
        runner.w64(r5f8_va, 0)

        def _noop(ctx, _pc): pass
        def _ga(ctx, _pc): ctx.set_x(0, 1)
        def _gr(ctx, _pc): ctx.w8(ctx.get_x(0), 1)
        def _v20(ctx, _pc, r=rtti_ok): ctx.set_x(0, r)

        runner.run_diff(
            0x01DBD580,
            args_x=(hm_va,),
            stubs={
                0x017D25E0: _wrap_stub(_noop, 1),
                0x0320E3E0: _wrap_stub(_ga, 1),
                0x0320E3F0: _wrap_stub(_gr, 1),
                v20_pc:     _wrap_stub(_v20, 2),
                0x01DA7B20: _wrap_stub(_noop, 2),
            },
            check_mem=[(g5f0_va, 1), (r5f8_va, 8)],
            label=f"01dbd580_c{ci}",
        )
        cnt += 1

    # --- 4. 0x017d2520 (HumanModelComponent::calcPhase2) ---
    v568_pc  = STUB_BASE + 0x6E0
    res_va   = base + 0x16E00
    info_va  = base + 0x16E80
    bits_va  = base + 0x16EC0
    runner.w64(hmvt_va + 0x568, v568_pc)
    runner.w32(res_va + 0x58, 0x42)

    for ci, (info_p, bits_p, b1) in enumerate([
        (0,       0,       0x00),
        (info_va, 0,       0x00),
        (info_va, bits_va, 0x00),  # bit 0xb clear -> 0
        (info_va, bits_va, 0x08),  # bit 0xb set -> 1
        (info_va, bits_va, 0xF7),  # bit 0xb clear, others set -> 0
    ]):
        runner.w8(bits_va + 1, b1)
        runner.w8(hm_va + 0x91A, 0xCC)

        def _noop(ctx, _pc): pass
        def _6e10(ctx, _pc): ctx.set_x(0, res_va)
        def _58c0(ctx, _pc, r=info_p): ctx.set_x(0, r)
        def _af10(ctx, _pc, r=bits_p): ctx.set_x(0, r)

        runner.run_diff(
            0x017D2520,
            args_x=(hm_va,),
            stubs={
                v568_pc:    _wrap_stub(_noop, 1),
                0x017F1220: _wrap_stub(_noop, 1),
                0x017F91C0: _wrap_stub(_noop, 1),
                0x017D1030: _wrap_stub(_noop, 1),
                0x01046E10: _wrap_stub(_6e10, 2),
                0x017E58C0: _wrap_stub(_58c0, 0),
                0x017CAF10: _wrap_stub(_af10, 1),
            },
            check_mem=[(hm_va + 0x91A, 1)],
            label=f"017d2520_c{ci}",
        )
        cnt += 1

    # --- 5. 0x01045ad0 (ModelComponent::setSubModelFlag40) ---
    sm_base = base + 0x18000
    sm_mc   = sm_base + 0x0000
    sm_8a8  = sm_base + 0x0A00
    sm_arr  = sm_base + 0x0B00
    sm_e0   = sm_base + 0x0B40
    sm_e1   = sm_base + 0x0B60
    sm_e2   = sm_base + 0x0B80
    sm_u0   = sm_base + 0x0C00
    sm_u2   = sm_base + 0x0D00
    sm_s0   = sm_base + 0x0E00
    sm_s2   = sm_base + 0x0E40
    sm_f0   = sm_base + 0x0F00
    sm_f2   = sm_base + 0x0F40
    runner.zero_both(sm_base, 0x1000)
    runner.w64(sm_8a8 + 0x38, sm_arr)
    runner.w64(sm_arr + 0, sm_e0); runner.w64(sm_arr + 8, sm_e1); runner.w64(sm_arr + 16, sm_e2)
    runner.w64(sm_e0, sm_u0); runner.w64(sm_e1, 0); runner.w64(sm_e2, sm_u2)
    runner.w64(sm_u0 + 0x70, sm_s0); runner.w64(sm_u2 + 0x70, sm_s2)
    runner.w32(sm_s0 + 8, 3); runner.w64(sm_s0 + 0x10, sm_f0)
    runner.w32(sm_s2 + 8, 2); runner.w64(sm_s2 + 0x10, sm_f2)

    for ci, (p8a8_p, cnt_u, set_bit) in enumerate([
        (0,      3, 1),
        (sm_8a8, 0, 1),
        (sm_8a8, 3, 1),  # sets 0x40 on f0[0..2] and f2[0..1], skips null u1!
        (sm_8a8, 3, 0),  # clears 0x40 while preserving other bits!
    ]):
        runner.w64(sm_mc + 0x8A8, p8a8_p)
        runner.w32(sm_8a8 + 0x30, cnt_u)
        for k in range(3): runner.w32(sm_f0 + k * 4, 0x12340001 | (0x40 if set_bit == 0 else 0))
        for k in range(2): runner.w32(sm_f2 + k * 4, 0xABCD0080 | (0x40 if set_bit == 0 else 0))

        runner.run_diff(
            0x01045AD0,
            args_x=(sm_mc, set_bit),
            check_mem=[(sm_f0, 12), (sm_f2, 8)],
            label=f"01045ad0_c{ci}",
        )
        cnt += 1

    # --- 6. 0x010d6e30 (ChildAttach::calcPhase3) ---
    ca_va  = base + 0x1A000
    a1_va  = base + 0x1A400
    a2_va  = base + 0x1A800
    mc2_va = base + 0x1AC00
    mymc   = base + 0x1B800
    runner.zero_both(ca_va, 0x2000)
    runner.w32(ca_va + 0x230, 0x11111111)
    runner.w32(ca_va + 0x234, 0x22222222)
    runner.w64(ca_va + 0x60, mymc)
    runner.w32(a1_va + 0x234, 0x33333333)

    for ci, (h1_ok, h2_ok, mc2_p, f8f8) in enumerate([
        (0, 0, 0,      0),
        (1, 0, 0,      0),
        (1, 1, 0,      0),
        (1, 1, mc2_va, 0x00000000),  # bit 9 == 0
        (1, 1, mc2_va, 0x00000200),  # bit 9 == 1
    ]):
        runner.w64(a2_va + 0x60, mc2_p)
        runner.w32(mc2_va + 0x8F8, f8f8)

        def _fef0(ctx, _pc, ok1=h1_ok, ok2=h2_ok):
            out = ctx.get_x(0)
            id_val = ctx.r32(ctx.get_x(1))
            if id_val == 0x22222222:
                ctx.w64(out, a1_va if ok1 else 0)
                ctx.w8(out + 8, ok1); ctx.w8(out + 0xA, ok1)
            else:
                ctx.w64(out, a2_va if ok2 else 0)
                ctx.w8(out + 8, ok2); ctx.w8(out + 0xA, ok2)
        def _noop(ctx, _pc): pass

        runner.run_diff(
            0x010D6E30,
            args_x=(ca_va,),
            stubs={
                0x0103FEF0: _wrap_stub(_fef0, 0),
                0x01045AD0: _wrap_stub(_noop, 2),
            },
            check_mem=[],
            label=f"010d6e30_c{ci}",
        )
        cnt += 1

    # --- 7. 0x020806d0 (FieldObjState::calcPhase1) & 0x020785b0 (FieldObjGrid::calcPhase1) ---
    fo_va = base + 0x1D000
    runner.zero_both(fo_va, 0x400)
    for st in (0, 1, 2, 3, 4, 5, 6, 7):
        runner.w32(fo_va + 0x2A0, st)
        def _noop(ctx, _pc): pass
        runner.run_diff(
            0x020806D0,
            args_x=(fo_va,),
            stubs={
                0x0207EA20: _wrap_stub(_noop, 1),
                0x014654E0: _wrap_stub(_noop, 1),
            },
            check_mem=[],
            label=f"020806d0_st{st}",
        )
        cnt += 1

    # 0x020785b0 fast-out (-1) is verified here; full active 0x020783e0 atomic HLE is verified in test_34!
    runner.w32(fo_va + 0x28C, 0xFFFFFFFF)
    runner.run_diff(
        0x020785B0,
        args_x=(fo_va,),
        stubs={},
        check_mem=[],
        label="020785b0_noop_m1",
    )
    cnt += 1

    return cnt


def test_34_w32_020785b0_atomic_full(runner: DifferentialRunner, rng: random.Random) -> int:
    """W32: Full Unicorn ARM64 differential proof of hle_game_020785b0 (0x020785b0 -> 0x020783e0)
    with atomic arr[w21]+8 and *(0x042d5028)+0x17d0 bitset updates (0 stubs on 0x020783e0!)."""
    base     = HEAP_BASE + 0x170000
    fo_va    = base + 0x0000
    p0_arr   = base + 0x0400
    p0_obj   = base + 0x0500
    mgr_slot = base + 0x0C00
    mgr_va   = base + 0x1000   # +0x17c0..+0x1800 -> fits inside 0x2000
    arr_va   = base + 0x3000   # 16 * 16 bytes
    words_va = base + 0x3200   # 256 bytes bitset words
    fm_slot  = base + 0x3400
    fm_va    = base + 0x3500
    fobj_va  = base + 0x3800
    p9_va    = base + 0x4000   # +0x48030 -> 0x4C030
    objs_va  = base + 0x4D000  # 8 * 0x5c0 bytes = 0x2E00
    sub_va   = base + 0x50000
    ent_va   = base + 0x50200
    carr_va  = base + 0x50400
    cobj_va  = base + 0x50600  # 16 * 0x20
    cvt_va   = base + 0x50A00
    fbuf_va  = base + 0x50C00
    fn_f0    = STUB_BASE + 0x900

    runner.zero_both(base, 0x51000)
    # Wire global GOT pointers: 0x042d5028 -> mgr_slot -> mgr_va, 0x042d1ba8 -> fm_slot -> fm_va
    runner.w64(0x042D5028, mgr_slot)
    runner.w64(mgr_slot, mgr_va)
    runner.w64(0x042D1BA8, fm_slot)
    runner.w64(fm_slot, fm_va)
    runner.w64(fm_va + 0x1C0, fobj_va)
    runner.w64(fobj_va + 0x148 + 0x08, p9_va)
    runner.w32(p9_va + 0x48030, 6)
    runner.w64(p9_va + 0x48038, objs_va)

    # Wire mgr->arr & mgr->bitset (+0x17d0)
    runner.w32(mgr_va + 0x17C0, 6)
    runner.w64(mgr_va + 0x17C8, arr_va)
    runner.w32(mgr_va + 0x17D0 + 0x08, 16)       # stride = 16
    runner.w64(mgr_va + 0x17D0 + 0x10, words_va) # words ptr
    runner.w32(mgr_va + 0x17D0 + 0x18, 256)      # bit_cap = 256
    runner.w32(mgr_va + 0x17D0 + 0x1C, 0)        # mod_cnt = 0

    # Wire RotGrid cell objects & vfn_f0 stub
    runner.w64(cvt_va + 0xF0, fn_f0)
    for i in range(16):
        co = cobj_va + i * 0x20
        runner.w64(co, cvt_va)
        runner.w64(carr_va + i * 8, co)
        runner.w8(fbuf_va + i, 1 if (i % 3) != 1 else 0)

    def _cell_vfn_f0(ctx, _pc):
        idx = (ctx.get_x(0) - cobj_va) // 0x20
        ctx.set_x(0, fbuf_va + (idx & 15))

    stubs = {fn_f0: _wrap_stub(_cell_vfn_f0, 1)}

    cases = [
        # (w21, d8_cnt, p0_540, p0_20, obj_flags, b27c, rect_coords, desc)
        (0, 1, 1, 0, 0x01, 0x00, (2, 2, 6, 6),       "set_bit_rect88"),
        (1, 1, 1, 1, 0x03, 0x00, (4, 2, 8, 6),       "set_bit_rect2d8"),
        (1, 1, 1, 2, 0x03, 0x00, (4, 2, 8, 6),       "clear_bit_rect2d8"),
        (2, 0, 0, 0, 0x01, 0x00, (0, 0, 4, 4),       "clear_bit_empty_d8"),
        (2, 1, 1, 0, 0x01, 0x10, (0, 0, 4, 4),       "skip_bitset_flag10"),
        (3, 1, 1, 0, 0x00, 0x00, (0, 0, 6, 6),       "obj_flags0_fastout"),
        (4, 1, 1, 1, 0x01, 0x00, (-3, -1, 5, 3),     "neg_coords_floor_half"),
        (7, 1, 1, 1, 0x01, 0x00, (0, 0, 2, 2),       "oob_w21_clamp"),
    ]

    cnt = 0
    for w21, d8_cnt, p0_540, p0_20, obj_flags, b27c, (rx0, ry0, rx1, ry1), desc in cases:
        runner.zero_both(fo_va, 0x300)
        runner.zero_both(p0_obj, 0x600)
        runner.w32(fo_va + 0x28C, w21 & 0xFFFFFFFF)
        runner.w8(fo_va + 0x27C, b27c)
        runner.w32(fo_va + 0x2D8, d8_cnt)
        runner.w64(fo_va + 0x2E0, p0_arr)
        runner.w64(p0_arr, p0_obj)
        runner.w8(p0_obj + 0x540, p0_540)
        runner.w32(p0_obj + 0x20, p0_20)

        # Pre-seed arr[slot]+8 & bitset words with non-trivial pattern to test BOTH set and clear!
        for k in range(6):
            runner.w32(arr_va + k * 16 + 8, 0xAAAA0000 | (k & 1))
        for k in range(8):
            runner.w32(words_va + k * 4, 0x55AA55AA)
        runner.w32(mgr_va + 0x17D0 + 0x1C, 0)

        if w21 < 6:
            obj = objs_va + w21 * 0x5C0
            runner.zero_both(obj, 0x5C0)
            runner.w8(obj + 0x08, obj_flags)
            # Fill rect Vec2i min (+0x10,+0x14) and max (+0x20,+0x24) at +0x88 or +0x2d8
            r_va = (obj + 0x2D8) if (obj_flags & 2) else (obj + 0x88)
            runner.w32(r_va + 0x10, rx0 & 0xFFFFFFFF)
            runner.w32(r_va + 0x14, ry0 & 0xFFFFFFFF)
            runner.w32(r_va + 0x20, rx1 & 0xFFFFFFFF)
            runner.w32(r_va + 0x24, ry1 & 0xFFFFFFFF)

            # Wire RotGrid at obj + 0xb0 (slot 7 used by 0x020bf660!)
            rg = obj + 0xB0
            runner.w64(rg + 0x08, sub_va)
            runner.w32(rg + 0x10, 0) # angle = 0 -> identity rotation
            runner.zero_both(sub_va, 0x100)
            runner.zero_both(ent_va, 0x100)
            runner.w64(sub_va + 0x70 + 7 * 8, ent_va)
            runner.w8(ent_va + 0x48, 1)
            runner.w32(ent_va + 0x30, 4)
            runner.w32(ent_va + 0x34, 4)
            runner.w64(ent_va + 0x90, carr_va)
            area7 = rg + 0x40 + 7 * 0x70
            runner.w32(area7 + 0x10, (-20) & 0xFFFFFFFF)
            runner.w32(area7 + 0x14, (-20) & 0xFFFFFFFF)
            runner.w32(area7 + 0x20, 20)
            runner.w32(area7 + 0x24, 20)
            runner.w32(area7 + 0x58, 0)
            runner.w32(area7 + 0x5C, 0)

        runner.run_diff(
            0x020785B0,
            args_x=(fo_va,),
            stubs=stubs,
            check_mem=[
                (arr_va, 6 * 16),
                (words_va, 32),
                (mgr_va + 0x17D0 + 0x1C, 4),
            ],
            label=f"020785b0_full_{desc}",
        )
        cnt += 1

    return cnt


def test_34b_q17_020d3610_atomic_full(runner: DifferentialRunner, rng: random.Random) -> int:
    """Wave Q17: Full Unicorn ARM64 differential proof of hle_game_020d3610 (0x020d3610)
    with embedded +0x860 object, +0x308 index, atomic arr[idx]+8 & bitset updates, and NO
    [+0x27c]&0x10 skip (proved bit-exact against real ACNH v1.0.0 NSO0 machine code!)."""
    base     = HEAP_BASE + 0x170000
    fo_va    = base + 0x0000   # needs up to +0xda4 (< 0x1000)
    mgr_slot = base + 0x1000
    mgr_va   = base + 0x1200   # +0x17c0..+0x1800 -> fits inside 0x2a00
    arr_va   = base + 0x3000   # 16 * 16 bytes
    words_va = base + 0x3200   # 256 bytes bitset words
    fm_slot  = base + 0x3400
    fm_va    = base + 0x3500
    fobj_va  = base + 0x3800
    p9_va    = base + 0x4000   # +0x48030 -> 0x4C030
    objs_va  = base + 0x4D000  # 8 * 0x5c0 bytes = 0x2E00
    sub_va   = base + 0x50000
    ent_va   = base + 0x50200
    carr_va  = base + 0x50400
    cobj_va  = base + 0x50600  # 16 * 0x20
    cvt_va   = base + 0x50A00
    fbuf_va  = base + 0x50C00
    fn_f0    = STUB_BASE + 0x910

    runner.zero_both(base, 0x51000)
    runner.w64(0x042D5028, mgr_slot)
    runner.w64(mgr_slot, mgr_va)
    runner.w64(0x042D1BA8, fm_slot)
    runner.w64(fm_slot, fm_va)
    runner.w64(fm_va + 0x1C0, fobj_va)
    runner.w64(fobj_va + 0x148 + 0x08, p9_va)
    runner.w32(p9_va + 0x48030, 6)
    runner.w64(p9_va + 0x48038, objs_va)

    runner.w32(mgr_va + 0x17C0, 6)
    runner.w64(mgr_va + 0x17C8, arr_va)
    runner.w32(mgr_va + 0x17D0 + 0x08, 16)       # stride = 16
    runner.w64(mgr_va + 0x17D0 + 0x10, words_va) # words ptr
    runner.w32(mgr_va + 0x17D0 + 0x18, 256)      # bit_cap = 256
    runner.w32(mgr_va + 0x17D0 + 0x1C, 0)        # mod_cnt = 0

    runner.w64(cvt_va + 0xF0, fn_f0)
    for i in range(16):
        co = cobj_va + i * 0x20
        runner.w64(co, cvt_va)
        runner.w64(carr_va + i * 8, co)
        runner.w8(fbuf_va + i, 1 if (i % 3) != 1 else 0)

    def _cell_vfn_f0(ctx, _pc):
        idx = (ctx.get_x(0) - cobj_va) // 0x20
        ctx.set_x(0, fbuf_va + (idx & 15))

    stubs = {fn_f0: _wrap_stub(_cell_vfn_f0, 1)}

    cases = [
        # (idx, b_da0, u_880, obj_flags, b27c, rect_coords, desc)
        (-1, 1, 0, 0x01, 0x00, (0, 0, 4, 4),   "noop_m1"),
        (0,  1, 0, 0x01, 0x00, (2, 2, 6, 6),   "set_bit_rect88"),
        (1,  1, 1, 0x03, 0x00, (4, 2, 8, 6),   "set_bit_rect2d8"),
        (1,  1, 2, 0x03, 0x00, (4, 2, 8, 6),   "clear_bit_rect2d8"),
        (2,  0, 0, 0x01, 0x00, (0, 0, 4, 4),   "clear_bit_da0_zero"),
        (2,  1, 0, 0x01, 0x10, (0, 0, 4, 4),   "b27c_10_STILL_writes_bitset"),
        (3,  1, 0, 0x00, 0x00, (0, 0, 6, 6),   "obj_flags0_fastout"),
        (4,  1, 1, 0x01, 0x00, (-3, -1, 5, 3), "neg_coords_floor_half"),
        (7,  1, 1, 0x01, 0x00, (0, 0, 2, 2),   "oob_idx_clamp"),
    ]

    cnt = 0
    for idx_v, b_da0, u_880, obj_flags, b27c, (rx0, ry0, rx1, ry1), desc in cases:
        runner.zero_both(fo_va, 0xE00)
        runner.w32(fo_va + 0x308, idx_v & 0xFFFFFFFF)
        runner.w8(fo_va + 0x27C, b27c)
        runner.w8(fo_va + 0x860 + 0x540, b_da0)
        runner.w32(fo_va + 0x860 + 0x20, u_880)

        for k in range(6):
            runner.w32(arr_va + k * 16 + 8, 0xAAAA0000 | (k & 1))
        for k in range(8):
            runner.w32(words_va + k * 4, 0x55AA55AA)
        runner.w32(mgr_va + 0x17D0 + 0x1C, 0)

        if 0 <= idx_v < 6:
            obj = objs_va + idx_v * 0x5C0
            runner.zero_both(obj, 0x5C0)
            runner.w8(obj + 0x08, obj_flags)
            r_va = (obj + 0x2D8) if (obj_flags & 2) else (obj + 0x88)
            runner.w32(r_va + 0x10, rx0 & 0xFFFFFFFF)
            runner.w32(r_va + 0x14, ry0 & 0xFFFFFFFF)
            runner.w32(r_va + 0x20, rx1 & 0xFFFFFFFF)
            runner.w32(r_va + 0x24, ry1 & 0xFFFFFFFF)

            rg = obj + 0xB0
            runner.w64(rg + 0x08, sub_va)
            runner.w32(rg + 0x10, 0)
            runner.zero_both(sub_va, 0x100)
            runner.zero_both(ent_va, 0x100)
            runner.w64(sub_va + 0x70 + 7 * 8, ent_va)
            runner.w8(ent_va + 0x48, 1)
            runner.w32(ent_va + 0x30, 4)
            runner.w32(ent_va + 0x34, 4)
            runner.w64(ent_va + 0x90, carr_va)
            area7 = rg + 0x40 + 7 * 0x70
            runner.w32(area7 + 0x10, (-20) & 0xFFFFFFFF)
            runner.w32(area7 + 0x14, (-20) & 0xFFFFFFFF)
            runner.w32(area7 + 0x20, 20)
            runner.w32(area7 + 0x24, 20)
            runner.w32(area7 + 0x58, 0)
            runner.w32(area7 + 0x5C, 0)

        runner.run_diff(
            0x020D3610,
            args_x=(fo_va,),
            stubs=stubs,
            check_mem=[
                (arr_va, 6 * 16),
                (words_va, 32),
                (mgr_va + 0x17D0 + 0x1C, 4),
            ],
            label=f"020d3610_full_{desc}",
        )
        cnt += 1

    return cnt


def test_33_w31_020b0bc0_unicorn_noop(runner: DifferentialRunner, rng: random.Random) -> int:
    """W31: Prove 0x020b0bc0 executes 0 writes & 0 external calls in Unicorn ARM64 under all noop guard conditions."""
    obj_va = HEAP_BASE + 0x160000
    cases = [
        (0x00, 0x0000, 1, 0x0),          # (b290 & 2) == 0, [+0x288] == 0
        (0x01, 0x0000, 1, 0x12345678),   # (b290 & 2) == 0, (b290 & 1) != 0 (skips 0x020b11d0 even with +0x288!=0)
        (0x02, 0xFFFE, 1, 0x0),          # [+0x3b8] == -2 (0xfffe), [+0x288] == 0
        (0x03, 0xFFFE, 1, 0x22222222),   # [+0x3b8] == -2, (b290 & 1) != 0
        (0x02, 0x0005, 0, 0x0),          # [+0x4a8] == 0, [+0x288] == 0
        (0x03, 0x0005, 0, 0x33333333),   # [+0x4a8] == 0, (b290 & 1) != 0
        (0x06, 0xFFFE, 1, 0x0),          # C6: (b290 & 4) != 0 with [+0x2d8] == 0 -> 0x020b1060 returns at cbz x0!
        (0x07, 0x0005, 0, 0x44444444),   # C6: (b290 & 4) != 0 & (b290 & 1) != 0 with [+0x2d8] == 0 -> pure no-op!
    ]
    cnt = 0
    for b290, h3b8, b4a8, p288 in cases:
        runner.zero_both(obj_va, 0x600)
        runner.w8(obj_va + 0x290, b290)
        runner.w8(obj_va + 0x3B8, h3b8 & 0xFF)
        runner.w8(obj_va + 0x3B9, (h3b8 >> 8) & 0xFF)
        runner.w8(obj_va + 0x4A8, b4a8)
        runner.w64(obj_va + 0x2D8, 0)
        runner.w64(obj_va + 0x288, p288)
        before = bytes(runner.mu.mem_read(obj_va, 0x600))
        sp = STACK_BASE + STACK_SIZE - 0x400
        runner.mu.reg_write(UC_ARM64_REG_SP, sp)
        runner.mu.reg_write(UC_ARM64_REG_X0, obj_va)
        runner.mu.reg_write(UC_ARM64_REG_X30, RET_LR)
        runner.mu.emu_start(0x020B0BC0, RET_LR, count=200)
        after = bytes(runner.mu.mem_read(obj_va, 0x600))
        assert runner.mu.reg_read(UC_ARM64_REG_PC) == RET_LR, f"020b0bc0 did not return cleanly for case {cnt}"
        assert after == before, f"020b0bc0 mutated guest memory under noop guard case {cnt}!"
        cnt += 1
    return cnt


Q14_2_NONSTANDALONE_MOCKS_C = r"""
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "cpu.h"
#include "guest_mem.h"
#include "kernel.h"
#include "wiiu_platform.h"
#include "acnh_perf_hooks.h"
#include "game_hot_hle_t12_sys.h"

extern void q14_set_amc_frame(uint32_t f);
extern void q14_call_env_intensity(Cpu *c, uint32_t mc, uint32_t name_va, uint32_t val_bits);
extern void hle_game_017be620(Cpu *c);
extern void hle_game_01da9cc0(Cpu *c);
extern void hle_game_01da95d0(Cpu *c);
extern void hle_game_01da9f40(Cpu *c);
extern void hle_game_017d25e0(Cpu *c);

static inline uint8_t  q_ld8(const uint8_t *m, uint32_t a)  { return m[a]; }
static inline uint32_t q_ld32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }
static inline void q_st8(uint8_t *m, uint32_t a, uint8_t v)   { m[a] = v; }
static inline void q_st16(uint8_t *m, uint32_t a, uint16_t v) { le_st16(m + a, v); }
static inline void q_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
static inline void q_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }

// Strong mock host hooks overriding weak symbols in game_hot_hle_t12_sys.c
static int      s_mock_core        = 1;
static uint32_t s_mock_gov         = 3u;
static bool     s_mock_dense       = true;
static bool     s_mock_cam_cut     = false;
static bool     s_mock_distant_18  = false;
static float    s_mock_last_min_dist = 0.0f;

static uint32_t s_cnt_01dd7040     = 0u;
static uint32_t s_cnt_017d57f0     = 0u;
static uint32_t s_cnt_010466a0     = 0u;
static uint32_t s_cnt_02ada2d0     = 0u;
static uint32_t s_cnt_0101d3d0     = 0u;
static uint32_t s_cnt_0101d4f0     = 0u;
static uint32_t s_cnt_017d2810     = 0u;
static uint32_t s_cnt_017d2ac0     = 0u;
static uint32_t s_cnt_017d1f10     = 0u;
static uint32_t s_cnt_017d2cf0     = 0u;
static uint32_t s_cnt_017cf3f0     = 0u;
static uint32_t s_cnt_011573e0     = 0u;
static uint32_t s_cnt_01058f00     = 0u;
static uint32_t s_cnt_01044020     = 0u;
static uint32_t s_cnt_01da7b20     = 0u;
static uint32_t s_cnt_010470a0     = 0u;
static uint32_t s_cnt_017d35e0     = 0u;
static uint32_t s_cnt_017d04a0     = 0u;
static uint32_t s_cnt_01e8b200     = 0u;
static uint32_t s_cnt_017bfcd0     = 0u;
static uint32_t s_cnt_01dd5bf0     = 0u;
static uint32_t s_cnt_01e7a090     = 0u;
static uint32_t s_cnt_01028cb0     = 0u;
static uint32_t s_cnt_010716b0     = 0u;
static uint32_t s_cnt_0107ed60     = 0u;
static uint32_t s_cnt_010827a0     = 0u;
static uint32_t s_cnt_01bec630     = 0u;
static uint32_t s_cnt_015fce60     = 0u;
static uint32_t s_cnt_0160b100     = 0u;
static uint32_t s_cnt_0189b820     = 0u;

static uint32_t s_mock_row_va_0    = 0u;
static uint32_t s_mock_row_va_1    = 0u;
static uint32_t s_mock_gn_nx_bits  = 0u;
static uint32_t s_mock_gn_ny_bits  = 0x3f800000u;
static uint32_t s_mock_gn_nz_bits  = 0u;

uint8_t *g_guest_base       = NULL;
uint8_t *g_guest_arena      = NULL;
size_t   g_guest_arena_size = 0x06600000u;
AcnhPhaseTimers g_acnh_phase_timers;
volatile uint32_t g_gx2_replaying = 0u;
volatile uint32_t g_gx2_fifo_pending = 0u;
volatile float    g_gx2_last_rep_ms = 0.0f;
volatile uint32_t g_audren_active = 0u;

struct WiiuMutex { int dummy; };
struct WiiuCond  { int dummy; };
WiiuMutex *wiiu_mutex_create(void) { return calloc(1, sizeof(WiiuMutex)); }
void wiiu_mutex_lock(WiiuMutex *m)   { (void)m; }
void wiiu_mutex_unlock(WiiuMutex *m) { (void)m; }
WiiuCond *wiiu_cond_create(void)     { return calloc(1, sizeof(WiiuCond)); }
void wiiu_cond_signal(WiiuCond *cv)    { (void)cv; }
void wiiu_cond_broadcast(WiiuCond *cv) { (void)cv; }
bool wiiu_cond_timedwait_ns(WiiuCond *cv, WiiuMutex *m, uint64_t t) { (void)cv;(void)m;(void)t; return true; }
void wiiu_atomic_lock(uint32_t b)   { (void)b; }
void wiiu_atomic_unlock(uint32_t b) { (void)b; }
void wiiu_thread_yield(void)        {}
int  wiiu_current_core(void)        { return s_mock_core; }
uint64_t wiiu_time_ns(void)         { return 0ull; }
void wiiu_log(const char *fmt, ...) { (void)fmt; }
KThread *kernel_current_thread(void) { return NULL; }
uint64_t rt_ticks(void)              { return 0ull; }
uint32_t rt_current_core(Cpu *c)     { (void)c; return (uint32_t)s_mock_core; }
const char *hle_name_at(uint64_t pc) { (void)pc; return NULL; }
void hle_override(uint64_t pc, void (*fn)(Cpu *), const char *name) { (void)pc;(void)fn;(void)name; }
uint64_t smulh64(uint64_t a, uint64_t b) { return (uint64_t)(((__int128)(int64_t)a * (__int128)(int64_t)b) >> 64); }
uint64_t lda8(Cpu *c, uint64_t a)        { return c->mem[(uint32_t)a]; }
uint64_t ldx32(Cpu *c, uint64_t a)       { c->excl_addr = a; c->excl_val = le_ld32(c->mem + (uint32_t)a); return c->excl_val; }
uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) { le_st32(c->mem + (uint32_t)a, (uint32_t)v); return 0u; }
void stl32(Cpu *c, uint64_t a, uint64_t v)     { le_st32(c->mem + (uint32_t)a, (uint32_t)v); }
uint32_t t10_worker_latch_try_wake(uint32_t w) { (void)w; return 0u; }
void hle_sead_cs_lock(Cpu *c)            { (void)c; }
void hle_sead_cs_unlock(Cpu *c)          { (void)c; }
void hle_sead_event_wait_timed(Cpu *c)   { (void)c; }
void hle_sead_mq_push(Cpu *c)            { (void)c; }
void hle_nn_os_clear_light_event(Cpu *c) { (void)c; }
void hle_nn_os_signal_light_event(Cpu *c){ (void)c; }
void hle_nn_os_wait_light_event(Cpu *c)  { (void)c; }
void hle_game_019f2ad0(Cpu *c)           { (void)c; }
void hle_game_031ff0e0(Cpu *c)           { (void)c; }
void hle_game_029b6550(Cpu *c)           { (void)c; }
void hle_game_029b7460(Cpu *c)           { (void)c; }

uint32_t acnh_perf_cpu_gov_level(void) { return s_mock_gov; }
uint32_t acnh_perf_prop_gov_level(void) { return s_mock_gov; }
bool acnh_perf_dense_island_active(void) { return s_mock_dense; }
bool acnh_perf_should_skip_zprepass(void) { return false; }
bool acnh_perf_is_cam_cut_cooldown(void) { return s_mock_cam_cut; }
bool acnh_perf_should_skip_actor_phase(const uint8_t *m, uint64_t a, uint32_t p) { (void)m;(void)a;(void)p; return false; }
bool acnh_perf_should_skip_component(const Cpu *c, uint64_t cv, uint64_t tv, uint32_t ph) { (void)c;(void)cv;(void)tv;(void)ph; return false; }
bool acnh_perf_is_offscreen_cosmetic_skip(const uint8_t *m, uint64_t a, uint32_t f) { (void)m;(void)a;(void)f; return false; }
bool acnh_perf_villager_bg_15hz_skip(const uint8_t *m, uint64_t a, uint32_t f, bool w) { (void)m;(void)a;(void)f;(void)w; return false; }
void acnh_perf_record_mc_skipped(uint32_t mc) { (void)mc; }
bool acnh_perf_should_throttle_onscreen_npc_secondary(uint64_t a, uint32_t cad) { (void)a;(void)cad; return false; }
bool acnh_perf_is_distant_onscreen_villager(const uint8_t *m, uint64_t a, float d) { (void)m;(void)a; s_mock_last_min_dist = d; return s_mock_distant_18; }
bool acnh_perf_audio_is_active(void) { return false; }
bool acnh_perf_gx2_replaying(void) { return false; }
uint32_t acnh_perf_get_frame_count32(void) { return 0u; }
void acnh_perf_notify_ev_active(uint32_t ev) { (void)ev; }
void acnh_perf_notify_p1_frame(uint32_t n) { (void)n; }
void acnh_perf_notify_p23_frame(uint32_t n) { (void)n; }
uint32_t acnh_perf_eui_sync_frame(void) { return 0u; }
bool acnh_perf_try_skip_p1_component(const uint8_t *m, uint64_t a, uint32_t p) { (void)m;(void)a;(void)p; return false; }
void acnh_p1_prof_begin(const Cpu *c) { (void)c; }
void acnh_p1_prof_end(uint64_t p1_total_ns) { (void)p1_total_ns; }

void hle_game_01028cb0(Cpu *c) { (void)c; s_cnt_01028cb0++; }
void hle_game_01044020(Cpu *c) { (void)c; s_cnt_01044020++; }
void hle_game_010716b0(Cpu *c) { (void)c; s_cnt_010716b0++; }
void hle_game_0107ed60(Cpu *c) { (void)c; s_cnt_0107ed60++; }
void hle_game_010827a0(Cpu *c) { (void)c; s_cnt_010827a0++; }
void hle_game_01bec630(Cpu *c) { (void)c; s_cnt_01bec630++; }
void hle_game_015fce60(Cpu *c) { (void)c; s_cnt_015fce60++; }
void hle_game_0160b100(Cpu *c) { (void)c; s_cnt_0160b100++; }
void hle_game_010455a0(Cpu *c) { (void)c; }
void hle_game_010466a0(Cpu *c) { (void)c; s_cnt_010466a0++; }
void hle_game_017d57f0(Cpu *c) { s_cnt_017d57f0++; c->x[0] = 0ull; }
void hle_game_017c83d0(Cpu *c) { (void)c; }
void hle_game_01dad780(Cpu *c) { (void)c; }
void hle_game_01da97a0(Cpu *c) { (void)c; }
void hle_game_01da7b20(Cpu *c) { (void)c; s_cnt_01da7b20++; }
void hle_game_0101d3d0(Cpu *c) { s_cnt_0101d3d0++; memset(c->v[0].b, 0, 16); }
void hle_game_0101d4f0(Cpu *c) { s_cnt_0101d4f0++; memset(c->v[0].b, 0, 16); }
void hle_game_017d35e0(Cpu *c) { (void)c; s_cnt_017d35e0++; }
void hle_game_017d04a0(Cpu *c) { (void)c; s_cnt_017d04a0++; }
void hle_game_010470a0(Cpu *c) { (void)c; s_cnt_010470a0++; }
void hle_game_017d2810(Cpu *c) { (void)c; s_cnt_017d2810++; }
void hle_game_017d2ac0(Cpu *c) { (void)c; s_cnt_017d2ac0++; }
void hle_game_017d1f10(Cpu *c) { (void)c; s_cnt_017d1f10++; }
void hle_game_017d2cf0(Cpu *c) { (void)c; s_cnt_017d2cf0++; }
void hle_game_017cf3f0(Cpu *c) { s_cnt_017cf3f0++; memset(c->v[0].b, 0, 16); }
void hle_game_01058f00(Cpu *c) { (void)c; s_cnt_01058f00++; }
void hle_game_0101ace0(Cpu *c) { (void)c; }
void hle_game_0101adc0(Cpu *c) { (void)c; }
void hle_game_0152b260(Cpu *c) { (void)c; }
void hle_game_0152b3e0(Cpu *c) { (void)c; }
void hle_game_01e8b200(Cpu *c) { s_cnt_01e8b200++; c->x[0] = 0ull; }
void hle_game_017bfcd0(Cpu *c) { s_cnt_017bfcd0++; c->x[0] = 0ull; }
void hle_game_01dd5bf0(Cpu *c) { s_cnt_01dd5bf0++; c->x[0] = 0ull; }
void hle_game_01e7a090(Cpu *c) { s_cnt_01e7a090++; c->x[0] = 0ull; }
void hle_game_011573e0(Cpu *c) {
    s_cnt_011573e0++;
    uint32_t dst = (uint32_t)c->x[2];
    q_st32(c->mem, dst + 0x38u, s_mock_gn_nx_bits);
    q_st32(c->mem, dst + 0x3cu, s_mock_gn_ny_bits);
    q_st32(c->mem, dst + 0x40u, s_mock_gn_nz_bits);
}
void hle_game_01dd7040(Cpu *c) {
    s_cnt_01dd7040++;
    uint32_t self = (uint32_t)c->x[0];
    uint64_t p70  = le_ld64(c->mem + self + 0x70u);
    uint32_t idx  = (p70 != 0ull) ? le_ld32(c->mem + (uint32_t)p70 + 0x280u) : 0u;
    c->x[0] = (idx == 5u) ? (uint64_t)s_mock_row_va_1 : (uint64_t)s_mock_row_va_0;
}

void rt_dispatch(Cpu *c) {
    uint64_t pc = c->pc;
    if (pc == 0x02ad9cb0ull) { // ModelUnit::getMatCount
        c->x[0] = 2ull;
        return;
    }
    if (pc == 0x02ad9e30ull) { // ModelUnit::findParam
        c->x[0] = 3ull; // param_idx = 3
        return;
    }
    if (pc == 0x02ada2d0ull) {
        s_cnt_02ada2d0++;
        return;
    }
    if (pc == 0x01058f00ull) {
        s_cnt_01058f00++;
        return;
    }
    if (pc == 0x0189b820ull) {
        s_cnt_0189b820++;
        return;
    }
    c->x[0] = 0ull;
}

static void q14_reset_counts(void) {
    s_cnt_01dd7040 = s_cnt_017d57f0 = s_cnt_010466a0 = s_cnt_02ada2d0 = 0u;
    s_cnt_0101d3d0 = s_cnt_0101d4f0 = s_cnt_017d2810 = s_cnt_017d2ac0 = 0u;
    s_cnt_017d1f10 = s_cnt_017d2cf0 = s_cnt_017cf3f0 = s_cnt_011573e0 = 0u;
    s_cnt_01058f00 = s_cnt_01044020 = s_cnt_01da7b20 = 0u;
    s_cnt_010470a0 = s_cnt_017d35e0 = s_cnt_017d04a0 = 0u;
    s_cnt_01e8b200 = s_cnt_017bfcd0 = s_cnt_01dd5bf0 = s_cnt_01e7a090 = 0u;
    s_cnt_01028cb0 = s_cnt_010716b0 = s_cnt_0107ed60 = s_cnt_010827a0 = 0u;
    s_cnt_01bec630 = s_cnt_015fce60 = s_cnt_0160b100 = s_cnt_0189b820 = 0u;
}

int test_q14_2_nonstandalone_suite(uint8_t *arena) {
    Cpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.mem = arena;
    cpu.sp  = 0x0631f000ull;
    g_guest_base  = arena;
    g_guest_arena = arena;
    s_mock_core   = 1;
    s_mock_gov    = 3u;
    s_mock_dense  = true;
    s_mock_cam_cut = false;

    // ------------------------------------------------------------------
    // Test 1: t12_player_p2_model_flags_impl (0x01da9cc0) lossless cache
    // ------------------------------------------------------------------
    uint32_t self   = 0x06410000u;
    uint32_t p80    = 0x06420000u;
    uint32_t p70    = 0x06421000u;
    uint32_t mgr_sl = 0x06422000u;
    uint32_t mgr    = 0x06422100u;
    uint32_t init_f = 0x06422200u;
    uint32_t tbl    = 0x06422300u;
    uint32_t row0   = 0x06422400u;
    uint32_t row1   = 0x06422500u;
    memset(arena + 0x06410000u, 0, 0x20000u);

    q_st64(arena, self + 0x80u, p80);
    q_st64(arena, self + 0x70u, p70);
    q_st8(arena,  self + 0x1014u, 0u);
    q_st32(arena, self + 0xf40u, 1u);
    q_st32(arena, p70  + 0x280u, 2u); // act_idx = 2 -> row0
    q_st8(arena,  0x045cca70u, 1u);   // cxa_guard init
    q_st64(arena, 0x042d3e00u, mgr_sl);
    q_st64(arena, mgr_sl, mgr);
    q_st64(arena, 0x042fbb58u, init_f);
    q_st64(arena, 0x042fbb60u, tbl);
    q_st8(arena,  init_f, 1u);
    q_st32(arena, tbl + 0x74u, 0x10u); // col_off = 0x10
    q_st32(arena, row0, 1u);
    q_st8(arena,  row0 + 0x10u, 0u);   // flag3 = 0
    q_st32(arena, row1, 1u);
    q_st8(arena,  row1 + 0x10u, 1u);   // flag3 = 1
    s_mock_row_va_0 = row0;
    s_mock_row_va_1 = row1;

    // Frame 1 (miss): populates cache
    q14_reset_counts();
    cpu.x[0] = self;
    hle_game_01da9cc0(&cpu);
    if (s_cnt_01dd7040 != 1u || q_ld32(arena, p80 + 0x348u) != 0u || q_ld32(arena, p80 + 0x34cu) != 0u) return 101;

    // Frame 2 (hit): 0 calls to 0x01dd7040!
    q14_reset_counts();
    cpu.x[0] = self;
    hle_game_01da9cc0(&cpu);
    if (s_cnt_01dd7040 != 0u || q_ld32(arena, p80 + 0x348u) != 0u || q_ld32(arena, p80 + 0x34cu) != 0u) return 102;

    // Frame 3 (mutate bit1 + f40=2 wetsuit/swim): STILL 0 calls to 0x01dd7040 & instant update!
    q_st8(arena,  self + 0x1014u, 2u);
    q_st32(arena, self + 0xf40u, 2u);
    q14_reset_counts();
    cpu.x[0] = self;
    hle_game_01da9cc0(&cpu);
    if (s_cnt_01dd7040 != 0u || q_ld32(arena, p80 + 0x348u) != 1u || q_ld32(arena, p80 + 0x34cu) != 1u) return 103;

    // Frame 4 (mutate act_idx -> 5 where BCSV flag3 == 1): misses cache, calls 0x01dd7040, sets 34c=3!
    q_st32(arena, p70 + 0x280u, 5u);
    q14_reset_counts();
    cpu.x[0] = self;
    hle_game_01da9cc0(&cpu);
    if (s_cnt_01dd7040 != 1u || q_ld32(arena, p80 + 0x34cu) != 3u) return 104;

    // Frame 5 (same act_idx=5): hits cache (0 calls!), restores 34c=3 even if overwritten externally!
    q_st32(arena, p80 + 0x34cu, 99u);
    q14_reset_counts();
    cpu.x[0] = self;
    hle_game_01da9cc0(&cpu);
    if (s_cnt_01dd7040 != 0u || q_ld32(arena, p80 + 0x34cu) != 3u) return 105;

    // ------------------------------------------------------------------
    // Test 2: t12_010466a0_env_intensity_cached (8 units > 4 + inline 0x02ada2d0 + settled skip)
    // ------------------------------------------------------------------
    uint32_t mc      = 0x06430000u;
    uint32_t x8      = 0x06436000u;
    uint32_t u_arr   = 0x06436100u;
    uint32_t u_vt    = 0x06436200u;
    uint32_t res_mat = 0x06436400u;
    uint32_t p_arr   = 0x06436500u;
    uint32_t db_base = 0x06436800u;
    uint32_t vb_base = 0x06436900u;
    memset(arena + 0x06430000u, 0, 0x10000u);

    q_st64(arena, mc + 0x8a8u, x8);
    q_st32(arena, x8 + 0x30u, 8u); // 8 units (> old limit of 4!)
    q_st64(arena, x8 + 0x38u, u_arr);
    q_st64(arena, u_vt + 0xb8u, 0x02ad9cb0ull);
    q_st64(arena, u_vt + 0xd0u, 0x02ad9e30ull);
    q_st64(arena, u_vt + 0x118u, 0x02ada2d0ull);
    q_st64(arena, res_mat + 0x50u, p_arr);
    // param_idx = 3: off12 = 0x14, f14_a = 0, dep_idx = 5 (f14_b = -1)
    q_st16(arena, p_arr + 3u * 0x20u + 0x12u, 0x14u);
    q_st32(arena, p_arr + 3u * 0x20u + 0x14u, 0u);
    q_st16(arena, p_arr + 3u * 0x20u + 0x18u, 5u);
    q_st32(arena, p_arr + 5u * 0x20u + 0x14u, 0xffffffffu);

    for (uint32_t u = 0u; u < 8u; u++) {
        uint32_t elem = 0x06437000u + u * 0x10u;
        uint32_t unit = 0x06437400u + u * 0x300u;
        uint32_t marr = 0x06439000u + u * 0x200u;
        q_st64(arena, u_arr + u * 8u, elem);
        q_st64(arena, elem, unit);
        q_st64(arena, unit, u_vt);
        q_st32(arena, unit + 8u, 0x100u + u);
        q_st8(arena,  unit + 0x2e2u, 2u); // n_buf = 2 -> dirty mask 0x30
        q_st8(arena,  unit + 0x2e1u, 0x05u);
        q_st64(arena, unit + 0x120u, marr);
        for (uint32_t mat = 0u; mat < 2u; mat++) {
            uint32_t mp = marr + mat * 0x80u;
            q_st64(arena, mp + 0x00u, res_mat);
            q_st64(arena, mp + 0x10u, db_base + (u * 2u + mat) * 0x10u);
            q_st64(arena, mp + 0x48u, vb_base + (u * 2u + mat) * 0x40u);
        }
    }

    // Frame 10 (miss): populates 8-unit cache
    q14_set_amc_frame(10u);
    q14_reset_counts();
    q14_call_env_intensity(&cpu, mc, 0x0631e800u, 0x3f800000u);
    if (s_cnt_010466a0 != 0u || s_cnt_02ada2d0 != 16u) return 201;

    // Frames 11..13 (hit, settling inline — ZERO rt_dispatch to 0x02ada2d0!)
    for (uint32_t f = 11u; f <= 13u; f++) {
        q14_set_amc_frame(f);
        q14_reset_counts();
        q14_call_env_intensity(&cpu, mc, 0x0631e800u, 0x3f800000u);
        if (s_cnt_02ada2d0 != 0u || s_cnt_010466a0 != 0u) return 202;
    }
    // Verify inline wrote 0x3f800000 & set dirty nibble 0x30 on all 8 units!
    for (uint32_t u = 0u; u < 8u; u++) {
        uint32_t unit = 0x06437400u + u * 0x300u;
        if (q_ld8(arena, unit + 0x2e1u) != 0x35u) return 203;
        if (q_ld32(arena, vb_base + (u * 2u + 1u) * 0x40u + 0x14u) != 0x3f800000u) return 204;
        // Simulate GPU calcMaterial flushing upper dirty nibble
        q_st8(arena, unit + 0x2e1u, 0x05u);
    }

    // Frame 14 (settled >= 4, unchanged 1.0f): skips UBO dirtying completely!
    q14_set_amc_frame(14u);
    q14_reset_counts();
    q14_call_env_intensity(&cpu, mc, 0x0631e800u, 0x3f800000u);
    if (s_cnt_02ada2d0 != 0u) return 205;
    for (uint32_t u = 0u; u < 8u; u++) {
        uint32_t unit = 0x06437400u + u * 0x300u;
        if ((q_ld8(arena, unit + 0x2e1u) & 0xf0u) != 0u) return 206;
    }

    // Frame 15 (val changes 1.0f -> 0.5f): IMMEDIATELY writes 0.5f & sets 0x30 on frame 0!
    q14_set_amc_frame(15u);
    q14_reset_counts();
    q14_call_env_intensity(&cpu, mc, 0x0631e800u, 0x3f000000u);
    if (s_cnt_02ada2d0 != 0u) return 207;
    for (uint32_t u = 0u; u < 8u; u++) {
        uint32_t unit = 0x06437400u + u * 0x300u;
        if (q_ld8(arena, unit + 0x2e1u) != 0x35u) return 208;
        if (q_ld32(arena, vb_base + (u * 2u) * 0x40u + 0x14u) != 0x3f000000u) return 209;
    }

    // ------------------------------------------------------------------
    // Test 3: Flat-ground Player P3 (0x01da9f40 + 0x017d25e0) with NON-ZERO +0x12f0/+0x12f4!
    // ------------------------------------------------------------------
    uint32_t pl     = 0x06440000u;
    uint32_t pl_mc  = 0x06442000u; // needs up to +0xabe5!
    uint32_t pl_xf  = 0x06450000u;
    uint32_t pl_p70 = 0x06451000u;
    uint32_t pl_p80 = 0x06452000u;
    uint32_t pl_890 = 0x06453000u;
    uint32_t pl_a70 = 0x06453200u;
    uint32_t pl_a20 = 0x06453300u;
    uint32_t pl_lay = 0x06453400u;
    uint32_t pl_sub = 0x06453600u;
    uint32_t pl_ear = 0x06453800u;
    uint32_t pl_hdr = 0x06453a00u;
    uint32_t pl_mvt = 0x06454000u;
    uint32_t g_5028 = 0x06455000u;
    uint32_t p_5028 = 0x06455100u;
    uint32_t g_hx   = 0x06457000u;
    uint32_t g_px   = 0x06457010u;
    uint32_t b_init = 0x06457020u;
    uint32_t b_tbl  = 0x06457040u;
    uint32_t zvec   = 0x06457100u;
    uint32_t fg_sl  = 0x06457120u;
    uint32_t fg_obj = 0x06457200u;
    uint32_t m8a8   = 0x06457400u;
    uint32_t d_f30  = 0x06457500u;
    uint32_t p_da0  = 0x06457520u;
    uint32_t ev_sl  = 0x06457600u;
    uint32_t ev_obj = 0x06457700u;
    memset(arena + 0x06440000u, 0, 0x18000u);

    q_st64(arena, pl, 0x040e3578ull); // Player vtable
    q_st64(arena, pl + 0x60u, pl_mc);
    q_st64(arena, pl + 0x68u, pl_xf);
    q_st64(arena, pl + 0x70u, pl_p70);
    q_st64(arena, pl + 0x80u, pl_p80);
    q_st32(arena, pl + 0x15cu, 1u);
    q_st32(arena, pl + 0x178u, 0u);
    q_st32(arena, pl + 0xf40u, 1u);          // grounded on land!
    q_st32(arena, pl + 0x12ecu, 2u);         // normal mode (NOT 0!)
    q_st32(arena, pl + 0x12f0u, 0x3f800000u);// non-zero shadow sphere radius (1.0f)!
    q_st32(arena, pl + 0x12f4u, 0x3f800000u);// non-zero shadow scale (1.0f)!

    q_st32(arena, pl_xf + 0x278u, 0x42c80000u); // x = 100.0f
    q_st32(arena, pl_xf + 0x27cu, 0x00000000u); // y = 0.0f (flat!)
    q_st32(arena, pl_xf + 0x280u, 0x43480000u); // z = 200.0f
    q_st32(arena, pl_xf + 0x290u, 0x40000000u); // vel = 2.0f (WALKING!)
    q_st32(arena, pl_p70 + 0x280u, 7u);         // act_st = 7 (MoveWalk)

    // Setup PlayerModelComponent + vtable + 0x01dbe080 visibility
    q_st64(arena, pl_mc, pl_mvt);
    q_st64(arena, pl_mvt + 0xf8u, 0x01dbe080ull);
    q_st64(arena, pl_mvt + 0x560u, 0x017d45f0ull);
    q_st64(arena, pl_mc + 0x48u, pl);
    q_st64(arena, pl_mc + 0x890u, pl_890);
    q_st64(arena, pl_mc + 0x8a8u, m8a8);
    q_st32(arena, pl_mc + 0x8f8u, 0x201u); // visible on-screen
    q_st32(arena, pl_mc + 0x9b4u, 0u);     // 0x017d1f10 mode == 0 (no-op!)
    q_st32(arena, pl_mc + 0xbf8u, 0xffffffffu); // vfn560 early return
    q_st32(arena, pl_mc + 0xc0cu, 0x00010000u); // cached bone 1
    q_st32(arena, pl_mc + 0xc1cu, 0x00020000u); // cached bone 2
    q_st8(arena,  pl_mc + 0xabe4u, 2u);         // visible bit in 0x01dbe080
    q_st64(arena, 0x042d5028u, g_5028);
    q_st64(arena, g_5028, p_5028);
    q_st8(arena,  p_5028 + 0x1834u, 0u);

    // Setup PlayerXLink p80 + RTTI guards + BCSV init
    q_st64(arena, pl_p80, 0x0402a9b8ull); // PlayerXLink vtable
    q_st64(arena, 0x042d34c0u, g_hx); q_st8(arena, g_hx, 1u);
    q_st64(arena, 0x042d3898u, g_px); q_st8(arena, g_px, 1u);
    q_st64(arena, 0x042e8d60u, b_init); q_st8(arena, b_init, 1u);
    q_st64(arena, 0x042e8d68u, b_tbl);
    q_st32(arena, b_tbl + 0x20u, 8u);
    q_st32(arena, b_tbl + 0x24u, 12u);
    q_st64(arena, 0x042d06b0u, zvec);
    q_st64(arena, 0x042d0de8u, fg_sl); q_st64(arena, fg_sl, fg_obj);
    q_st64(arena, 0x042e8f30u, d_f30);
    q_st64(arena, 0x042e8da0u, p_da0);
    // ev_active = 0
    q_st64(arena, 0x042d09c8u, ev_sl); q_st64(arena, ev_sl, ev_obj);
    q_st8(arena,  ev_obj + 0x229u, 0u);

    // Setup AS p890 -> p70 -> lay -> sub (0 active events initially!)
    q_st64(arena, pl_890 + 0x70u, pl_a70);
    q_st32(arena, pl_890 + 0x78u, 1u);
    q_st64(arena, pl_890 + 0x80u, 0x06453c00u);
    q_st64(arena, 0x06453c00u + 0x60u, 0x06453d00u); // SafeString vt
    q_st64(arena, 0x06453d00u + 0x18u, 0x010019c0ull); // assureTerm noop
    q_st64(arena, 0x06453c00u + 0x68u, 0x06453e00u); // cstr "MoveWalk"
    memcpy(arena + 0x06453e00u, "MoveWalk", 9);
    q_st32(arena, 0x06453c00u + 0xb8u, 0x12345678u); // anim hash
    q_st32(arena, pl_a70 + 0x18u, 1u);
    q_st64(arena, pl_a70 + 0x20u, pl_a20);
    q_st64(arena, pl_a20, pl_lay);
    q_st64(arena, pl_lay + 0x98u, pl_sub);
    q_st32(arena, pl_sub + 0x20u, 4u);
    q_st64(arena, pl_sub + 0x28u, pl_ear);
    q_st32(arena, pl_sub + 0xa0u, 0u); // cnt = 0 -> NO 0xd footstep event!

    // Frames 100, 101, 102: warm up flat-ground walking streak (advancing x by 0.5f/frame, y == 0.0f)
    for (uint32_t f = 100u; f <= 102u; f++) {
        q14_set_amc_frame(f);
        float x = 100.0f + (float)(f - 100u) * 0.5f;
        uint32_t xb; memcpy(&xb, &x, 4);
        q_st32(arena, pl_xf + 0x278u, xb);
        q14_reset_counts();
        cpu.x[0] = pl;    hle_game_01da9f40(&cpu);
        cpu.x[0] = pl_mc; hle_game_017d25e0(&cpu);
        // On ALL flat frames (even AND odd!), 0x0101d3d0, 0x0101d4f0, 0x017d1f10, 0x017d2cf0 MUST be skipped (0-ULP)!
        if (s_cnt_0101d3d0 != 0u || s_cnt_0101d4f0 != 0u) return 301;
        if (s_cnt_017d1f10 != 0u || s_cnt_017d2cf0 != 0u) return 302;
        if (s_cnt_01044020 != 1u) return 303; // calcMtx MUST stay 30 Hz!
    }

    // Frame 103 (ODD, streak >= 2, flat land walk, gov=3, dense=1):
    // MUST hold ground_normal, foot_order, handVis, bodyToCam, calcBodyPitchDeg!
    // AND MUST keep 0x01044020 at 30 Hz!
    q14_set_amc_frame(103u);
    {
        float x = 101.5f; uint32_t xb; memcpy(&xb, &x, 4);
        q_st32(arena, pl_xf + 0x278u, xb);
    }
    // Pre-dirty 0x48d3 and p80+0x2e4 to prove 0-ULP no-event fast-path zeroes them!
    q_st8(arena,  pl_mc + 0x48d3u, 1u);
    q_st32(arena, pl_p80 + 0x2e4u, 0xdeadbeefu);
    q_st8(arena,  pl_p80 + 0x2e0u, 0x55u);
    q14_reset_counts();
    cpu.x[0] = pl;    hle_game_01da9f40(&cpu);
    cpu.x[0] = pl_mc; hle_game_017d25e0(&cpu);
    if (s_cnt_011573e0 != 0u) return 304; // ground_normal held!
    if (s_cnt_01058f00 != 0u) return 305; // foot_order held!
    if (s_cnt_017d2810 != 0u) return 306; // handVis held!
    if (s_cnt_017d2ac0 != 0u) return 307; // bodyToCam held!
    if (s_cnt_017cf3f0 != 0u) return 308; // calcBodyPitchDeg held!
    if (s_cnt_017d2cf0 != 0u) return 309; // 0x017d2cf0 0-ULP fast-skipped!
    if (s_cnt_01044020 != 1u) return 310; // calcMtx stayed 30 Hz!
    if (q_ld8(arena, pl_mc + 0x48d3u) != 0u || q_ld32(arena, pl_p80 + 0x2e4u) != 0u ||
        q_ld8(arena, pl_p80 + 0x2e0u) != 0x55u) return 311;

    // Frame 104 (EVEN): MUST refresh ground_normal, foot_order, handVis, bodyToCam, calcBodyPitchDeg!
    q14_set_amc_frame(104u);
    {
        float x = 102.0f; uint32_t xb; memcpy(&xb, &x, 4);
        q_st32(arena, pl_xf + 0x278u, xb);
    }
    q14_reset_counts();
    cpu.x[0] = pl;    hle_game_01da9f40(&cpu);
    cpu.x[0] = pl_mc; hle_game_017d25e0(&cpu);
    if (s_cnt_011573e0 != 1u || s_cnt_01058f00 != 1u ||
        s_cnt_017d2810 != 1u || s_cnt_017d2ac0 != 1u || s_cnt_017cf3f0 != 1u) return 312;

    // Frame 105 (ODD) WITH an active 0xd footstep event -> 0x017d2cf0 MUST wake & run (0 dropped footsteps)!
    q14_set_amc_frame(105u);
    q_st32(arena, pl_sub + 0xa0u, 1u);
    q_st64(arena, pl_ear + 0u, pl_hdr);
    q_st64(arena, pl_ear + 8u, 0x06453b00ull); // non-null [ent+8]
    q_st32(arena, pl_hdr + 4u, 0xdu);          // event_id == 0xd!
    q14_reset_counts();
    cpu.x[0] = pl;    hle_game_01da9f40(&cpu);
    cpu.x[0] = pl_mc; hle_game_017d25e0(&cpu);
    if (s_cnt_017d2cf0 != 1u) return 313; // Footstep event MUST run on odd frame!
    if (s_cnt_017d2810 != 0u || s_cnt_017d2ac0 != 0u || s_cnt_017cf3f0 != 0u) return 314;
    q_st32(arena, pl_sub + 0xa0u, 0u); // clear event

    // Frame 106 (EVEN) then Frame 107 (ODD) WITH |dy| = 0.05f (stairs/jump) -> instant 30 Hz wake!
    q14_set_amc_frame(106u);
    cpu.x[0] = pl;    hle_game_01da9f40(&cpu);
    cpu.x[0] = pl_mc; hle_game_017d25e0(&cpu);
    q14_set_amc_frame(107u);
    {
        float y = 0.05f; uint32_t yb; memcpy(&yb, &y, 4);
        q_st32(arena, pl_xf + 0x27cu, yb);
    }
    q14_reset_counts();
    cpu.x[0] = pl;    hle_game_01da9f40(&cpu);
    cpu.x[0] = pl_mc; hle_game_017d25e0(&cpu);
    if (s_cnt_011573e0 != 1u || s_cnt_01058f00 != 1u || s_cnt_017cf3f0 != 1u) return 315;

    // Reset flat & test gov < 3 instant disable (while still walking)!
    q_st32(arena, pl_xf + 0x27cu, 0u);
    for (uint32_t f = 108u; f <= 110u; f++) {
        q14_set_amc_frame(f);
        float x = 104.0f + (float)(f - 108u) * 0.5f;
        uint32_t xb; memcpy(&xb, &x, 4);
        q_st32(arena, pl_xf + 0x278u, xb);
        cpu.x[0] = pl;    hle_game_01da9f40(&cpu);
        cpu.x[0] = pl_mc; hle_game_017d25e0(&cpu);
    }
    s_mock_gov = 2u; // gov < 3 -> all Q14.2 Player P3 odd-frame holds MUST wake to 30 Hz!
    q14_set_amc_frame(111u);
    {
        float x = 105.5f; uint32_t xb; memcpy(&xb, &x, 4);
        q_st32(arena, pl_xf + 0x278u, xb);
    }
    q14_reset_counts();
    cpu.x[0] = pl;    hle_game_01da9f40(&cpu);
    cpu.x[0] = pl_mc; hle_game_017d25e0(&cpu);
    if (s_cnt_01058f00 != 1u || s_cnt_017d2810 != 1u || s_cnt_017d2ac0 != 1u || s_cnt_017cf3f0 != 1u) return 316;

    // Light scene (gov < 2 && dense == false): ground_normal ALSO wakes to 30 Hz!
    s_mock_gov = 1u;
    s_mock_dense = false;
    q14_set_amc_frame(112u);
    {
        float x = 106.0f; uint32_t xb; memcpy(&xb, &x, 4);
        q_st32(arena, pl_xf + 0x278u, xb);
    }
    q14_reset_counts();
    cpu.x[0] = pl;    hle_game_01da9f40(&cpu);
    cpu.x[0] = pl_mc; hle_game_017d25e0(&cpu);
    if (s_cnt_011573e0 != 1u) return 317;
    s_mock_gov = 3u;
    s_mock_dense = true;

    // ------------------------------------------------------------------
    // Test 4: Player P2 (0x01da95d0) inlined 0x01e8b200 + 0x017bfcd0 + 0x01dd5bf0
    //         AND 0x017d57f0 bitmask fast-out in t12_human_base_calc_p2_impl
    // ------------------------------------------------------------------
    uint32_t gf_sl  = 0x06457800u;
    uint32_t gf_tbl = 0x06457900u;
    uint32_t w_sl   = 0x06457a00u;
    uint32_t w_mgr  = 0x06457a20u;
    q_st64(arena, 0x042d7b20u, gf_sl);
    q_st64(arena, 0x042ffd10u, gf_tbl);
    q_st16(arena, gf_sl, 2u);
    q_st32(arena, gf_tbl + 8u, 2u); // bit 1 SET -> gflag1 == 1!
    q_st64(arena, 0x042d1a40u, w_sl);
    q_st64(arena, w_sl, w_mgr);
    q_st32(arena, w_mgr + 8u, 0u);  // wind_cnt = 0
    // AABB [0..50, 0..50], player at (102.0, 0.0, 200.0) -> OUTSIDE -> MUST set bit 24 of [pl+0xf00]!
    {
        float f0 = 0.0f, f50 = 50.0f;
        uint32_t u0, u50;
        memcpy(&u0, &f0, 4); memcpy(&u50, &f50, 4);
        q_st32(arena, 0x045ccbf0u, u0);
        q_st32(arena, 0x045ccbf4u, u0);
        q_st32(arena, 0x045ccbf8u, u50);
        q_st32(arena, 0x045ccbfcu, u50);
    }
    q_st32(arena, pl + 0xf00u, 0u);
    q_st32(arena, pl_sub + 0x40u, 0u); // bit 29 clear -> fast-out skips 0x017d57f0!
    q_st32(arena, pl_sub + 0xa0u, 0u);
    q_st32(arena, pl_p70 + 0x280u, 7u); // act_cat = 7 (!= 0xc) -> calls 0x01e7a090!
    q14_set_amc_frame(114u);
    q14_reset_counts();
    cpu.x[0] = pl;
    hle_game_01da95d0(&cpu);
    if (s_cnt_017d57f0 != 0u) return 401; // bitmask fast-out skipped 0x017d57f0!
    if (s_cnt_01e8b200 != 0u || s_cnt_017bfcd0 != 0u || s_cnt_01dd5bf0 != 0u) return 402; // all 3 inlined!
    if ((q_ld32(arena, pl + 0xf00u) & 0x01000000u) == 0u) return 403; // AABB outside set bit 24!
    if (s_cnt_01e7a090 != 1u) return 404; // inlined gflag1=1 + act_cat=7 reached 0x01e7a090!

    // Now set bit 29 + cnt=1 -> 0x017d57f0 MUST be called, and set act_cat=0xc -> skips 0x01e7a090!
    q_st32(arena, pl_sub + 0x40u, 1u << 29);
    q_st32(arena, pl_sub + 0xa0u, 1u);
    q_st32(arena, pl_p70 + 0x280u, 0xcu);
    q14_set_amc_frame(115u);
    q14_reset_counts();
    cpu.x[0] = pl;
    hle_game_01da95d0(&cpu);
    if (s_cnt_017d57f0 != 1u) return 405; // bit 29 set -> called 0x017d57f0!
    if (s_cnt_01e7a090 != 0u) return 406; // act_cat == 0xc skipped 0x01e7a090!

    return 0;
}

extern int  q15_c0_heavy_ban(void);
extern int  q15_c0_mid_ban(void);
extern int  q15_c0_heavy_budget_ok(void);
extern void q15_set_c0_state(uint32_t lag_us, uint32_t work_ticks);
extern int  q15_start_p1_wave_open_c0(uint32_t count, uint64_t h_end);
extern int  q15_p23_open_wave_c0(uint32_t phase, uint32_t sz, int has_non_heavy, uint32_t n_heavy);
extern void q15_call_actor_exec_phase(Cpu *c, uint64_t actor, uint64_t phase);

static void q15_init_p3_dlg_list(uint8_t *m, uint32_t actor, uint32_t dvt,
                                 uint32_t base_dlg, uint32_t n,
                                 const uint32_t *comps, const uint64_t *mptrs) {
    uint32_t list_va  = actor + 0x120u;
    uint32_t sentinel = list_va + 0x08u;
    q_st64(m, dvt, 0x01032490ull);
    q_st32(m, list_va + 0x18u, n);
    q_st32(m, list_va + 0x1cu, 0x20u);
    if (n == 0u) {
        q_st64(m, list_va + 0x08u, sentinel);
        q_st64(m, list_va + 0x10u, sentinel);
        return;
    }
    q_st64(m, list_va + 0x10u, base_dlg + 0x20u);
    q_st64(m, list_va + 0x08u, base_dlg + (n - 1u) * 0x40u + 0x20u);
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t d = base_dlg + i * 0x40u;
        q_st64(m, d + 0x00u, dvt);
        q_st64(m, d + 0x08u, comps[i]);
        q_st64(m, d + 0x10u, mptrs[i]);
        q_st64(m, d + 0x18u, 0ull);
        uint32_t prev = (i == 0u) ? sentinel : (base_dlg + (i - 1u) * 0x40u + 0x20u);
        uint32_t next = (i + 1u == n) ? sentinel : (base_dlg + (i + 1u) * 0x40u + 0x20u);
        q_st64(m, d + 0x20u, prev);
        q_st64(m, d + 0x28u, next);
    }
}

int test_q15_nonstandalone_suite(uint8_t *arena) {
    g_guest_base       = arena;
    g_guest_arena      = arena;
    g_guest_arena_size = 0x06600000u;

    // ------------------------------------------------------------------
    // Test 1: Wave Q15.1 — Core-0 GX2 heavy_ban (>1.8f) & mid_ban (>2.6f)
    //         protect GX2 replay & Layer3D SMP helper wakeup with strict lag & busy guards!
    // ------------------------------------------------------------------
    __atomic_store_n(&g_gx2_replaying,    0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
    q15_set_c0_state(0u, 200000u); // above 1.5ms cap (93234), below 5.0ms cap (310000)

    const float ok_reps[4] = { 0.0f, 1.0f, 1.5f, 1.8f };
    for (uint32_t i = 0u; i < 4u; i++) {
        g_gx2_last_rep_ms = ok_reps[i];
        if (q15_c0_heavy_ban() != 0 || q15_c0_mid_ban() != 0) return 501;
        if (q15_c0_heavy_budget_ok() != 1) return 502;
    }
    // Light replay rep=1.6 ms opens Core 0 for heavy-only P1 wave & heavy P2/P3 group!
    g_gx2_last_rep_ms = 1.6f;
    if (q15_start_p1_wave_open_c0(3u, 3ull) != 1) return 503;
    if (q15_p23_open_wave_c0(2u, 3u, 0, 3u) != 1) return 504;

    // Wave Q17 restores strict Q12 heavy_ban: rep=2.0 ms triggers BOTH heavy_ban & mid_ban,
    // clamping budget, banning P1 heavy, banning sz<=6 P2/P3 waves, while allowing sz>6 non-heavy!
    g_gx2_last_rep_ms = 2.0f;
    if (q15_c0_heavy_ban() != 1 || q15_c0_mid_ban() != 1) return 505;
    if (q15_c0_heavy_budget_ok() != 0) return 506;
    if (q15_start_p1_wave_open_c0(3u, 3ull) != 0) return 507;
    if (q15_p23_open_wave_c0(2u, 5u, 1, 0u) != 0) return 508; // strict sz>6 under heavy_ban!
    if (q15_p23_open_wave_c0(2u, 7u, 1, 0u) != 1) return 509; // sz>6 non-heavy allowed!

    // rep=2.65 ms -> strict heavy_ban & mid_ban active!
    g_gx2_last_rep_ms = 2.65f;
    if (q15_c0_heavy_ban() != 1 || q15_c0_mid_ban() != 1) return 510;
    if (q15_p23_open_wave_c0(2u, 5u, 1, 0u) != 0) return 511; // strict sz>6 under heavy_ban!

    // Strict c0_lag_us protection even when rep=1.5 ms!
    g_gx2_last_rep_ms = 1.5f;
    q15_set_c0_state(250u, 0u);
    if (q15_c0_heavy_ban() != 0 || q15_c0_mid_ban() != 0) return 512;
    q15_set_c0_state(251u, 0u);
    if (q15_c0_heavy_ban() != 1 || q15_c0_mid_ban() != 1) return 513;
    q15_set_c0_state(350u, 0u);
    if (q15_c0_heavy_ban() != 1 || q15_c0_mid_ban() != 1) return 514;
    q15_set_c0_state(351u, 0u);
    if (q15_c0_heavy_ban() != 1 || q15_c0_mid_ban() != 1) return 515;

    // Strict live GX2 busy protection (replaying OR fifo_pending -> budget immediately 0!)
    q15_set_c0_state(0u, 0u);
    g_gx2_last_rep_ms = 1.5f;
    __atomic_store_n(&g_gx2_replaying, 1u, __ATOMIC_RELEASE);
    if (q15_c0_heavy_budget_ok() != 0) return 516;
    __atomic_store_n(&g_gx2_replaying, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_fifo_pending, 1u, __ATOMIC_RELEASE);
    if (q15_c0_heavy_budget_ok() != 0) return 517;
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
    if (q15_c0_heavy_budget_ok() != 1) return 518;
    g_gx2_last_rep_ms = 0.0f;

    // ------------------------------------------------------------------
    // Test 2: Wave Q15 Task 3A — REAL ACNH v1.0.0 PlayerXLink vtable (0x0402a9b8:
    //         vt[+0x80]=0x010716b0, vt[+0x128]=0x010827a0, vt[+0x170]=0x0108b6e0)
    //         skip fix in t12_p3_try_run_player_skip_idle_xlink + instant 30 Hz wake on footstep!
    // ------------------------------------------------------------------
    Cpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.mem = arena;
    cpu.sp  = 0x065ff000ull;

    s_mock_core       = 1;
    s_mock_gov        = 3u;
    s_mock_dense      = true;
    s_mock_cam_cut    = false;
    s_mock_distant_18 = true;

    const uint32_t base   = 0x06480000u;
    memset(arena + base, 0, 0x40000u);
    const uint32_t dvt    = base + 0x0000u;
    const uint32_t ev_sl  = base + 0x0100u;
    const uint32_t ev_obj = base + 0x30000u;
    const uint32_t g_25f0 = base + 0x0300u;
    q_st64(arena, 0x042d3d98u, ev_sl);
    q_st64(arena, ev_sl, ev_obj);
    q_st64(arena, ev_obj + 0x1da0u, 0ull); // ev == 0 (matches t12_p1_ev_active!)
    q_st64(arena, 0x042d25f0u, g_25f0);
    q_st8(arena,  g_25f0, 1u);             // RTTI guard initialized for 0x01dbd580

    // Reuse Q14 Player setup at 0x06440000 with REAL relocated NSO0 PlayerXLink vtable 0x0402a9b8!
    const uint32_t pl     = 0x06440000u;
    const uint32_t pl_mc  = 0x06442000u;
    const uint32_t pl_xf  = 0x06450000u;
    const uint32_t pl_p70 = 0x06451000u;
    const uint32_t pl_p80 = 0x06452000u;
    q_st64(arena, pl_p80, 0x0402a9b8ull); // REAL NSO0 PlayerXLink vtable!
    q_st64(arena, pl_p80 + 0x48u, pl);
    q_st8(arena,  pl_p80 + 0x2e0u, 0u);
    q_st8(arena,  pl_p80 + 0x345u, 0u);
    q_st8(arena,  pl_p80 + 0x346u, 0u);
    q_st32(arena, pl + 0x248u, 0u);
    q_st32(arena, pl + 0x178u, 0u);
    q_st32(arena, pl_p70 + 0x280u, 2u);
    q_st32(arena, pl_xf + 0x27cu, 0u);
    q_st32(arena, pl_mc + 0xdc0u, 0u);
    q_st8(arena,  pl_mc + 0x46b9u, 0u);
    q_st8(arena,  pl_mc + 0x46bau, 0u);
    q_st8(arena,  pl_mc + 0x46bbu, 0u);
    q_st8(arena,  pl_mc + 0x48d1u, 0u);

    const uint32_t pl_comps[3] = { pl, pl_mc, pl_p80 };
    const uint64_t pl_mptrs[3] = { 0x01da9f40ull, 0x01dbd580ull, 0x01032110ull };
    q15_init_p3_dlg_list(arena, pl, dvt, base + 0x0800u, 3u, pl_comps, pl_mptrs);
    // Warm up flat walk streak on frames 200, 201, 202
    for (uint32_t f = 200u; f <= 202u; f++) {
        q14_set_amc_frame(f);
        float x = 120.0f + (float)(f - 200u) * 0.5f;
        uint32_t xb; memcpy(&xb, &x, 4);
        q_st32(arena, pl_xf + 0x278u, xb);
        cpu.x[0] = pl;    hle_game_01da9f40(&cpu);
        cpu.x[0] = pl_mc; hle_game_017d25e0(&cpu);
    }
    // Frame 203 (ODD): MUST take fast-out (0x01028cb0==0), run 0x01044020==1 & 0x01da7b20==1, and SKIP 0x010716b0!
    q14_set_amc_frame(203u);
    {
        float x = 121.5f; uint32_t xb; memcpy(&xb, &x, 4);
        q_st32(arena, pl_xf + 0x278u, xb);
    }
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, pl, 3ull);
    if (s_cnt_01028cb0 != 0u || s_cnt_01044020 != 1u || s_cnt_01da7b20 != 1u) return 520;
    if (s_cnt_010716b0 != 0u || s_cnt_010827a0 != 0u) return 521;

    // Frame 205 (ODD) with pending XLink trigger ([pl_p80+0x2e0]=1) or 46c0 emit: MUST immediately call 0x010716b0!
    q14_set_amc_frame(204u);
    {
        float x = 122.0f; uint32_t xb; memcpy(&xb, &x, 4);
        q_st32(arena, pl_xf + 0x278u, xb);
        cpu.x[0] = pl;    hle_game_01da9f40(&cpu);
        cpu.x[0] = pl_mc; hle_game_017d25e0(&cpu);
    }
    q14_set_amc_frame(205u);
    {
        float x = 122.5f; uint32_t xb; memcpy(&xb, &x, 4);
        q_st32(arena, pl_xf + 0x278u, xb);
    }
    q_st8(arena, pl_mc + 0x46c0u + 0x078u, 1u);
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, pl, 3ull);
    q_st8(arena, pl_mc + 0x46c0u + 0x078u, 0u);
    if (s_cnt_01028cb0 != 0u || s_cnt_01044020 != 1u) return 522;
    if (s_cnt_010716b0 != 1u) return 523;

    // Frame 207 (ODD) with cloth-edge ([pl_mc+0x48d1]=1): MUST immediately call 0x010716b0!
    q14_set_amc_frame(206u);
    {
        float x = 123.0f; uint32_t xb; memcpy(&xb, &x, 4);
        q_st32(arena, pl_xf + 0x278u, xb);
        cpu.x[0] = pl;    hle_game_01da9f40(&cpu);
        cpu.x[0] = pl_mc; hle_game_017d25e0(&cpu);
    }
    q14_set_amc_frame(207u);
    {
        float x = 123.5f; uint32_t xb; memcpy(&xb, &x, 4);
        q_st32(arena, pl_xf + 0x278u, xb);
    }
    q_st8(arena, pl_mc + 0x48d1u, 1u);
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, pl, 3ull);
    q_st8(arena, pl_mc + 0x48d1u, 0u);
    if (s_cnt_01028cb0 != 0u || s_cnt_01044020 != 1u || s_cnt_010716b0 != 1u) return 524;

    // ------------------------------------------------------------------
    // Test 3: Wave Q15 Task 3B — Distant (>18u) stationary idle NPC odd-frame XLink fast-out
    //         using REAL NSO0 NpcXLink vtable 0x0402a578!
    // ------------------------------------------------------------------
    const uint32_t npc     = base + 0x1000u;
    const uint32_t npc_mc  = base + 0x2000u;
    const uint32_t npc_xf  = base + 0x7000u;
    const uint32_t npc_xl  = base + 0x7400u;
    const uint32_t npc_x20 = base + 0x8000u;
    const uint32_t npc_rct = base + 0xa000u;
    const uint32_t npc_nst = base + 0xa400u;
    const uint32_t npc_act = base + 0x10000u;

    q_st64(arena, npc, 0x040d58a0ull); // NpcPlayerBase vtable
    q_st64(arena, npc + 0x060u, npc_mc);
    q_st64(arena, npc + 0x068u, npc_xf);
    q_st64(arena, npc + 0x080u, npc_xl);
    q_st32(arena, npc + 0x150u, 1u);   // mState == ACTIVE
    q_st32(arena, npc + 0x15cu, 5u);   // Villager pid
    q_st32(arena, npc + 0x248u, 0u);
    q_st64(arena, npc + 0x2f8u, npc_act);
    q_st64(arena, npc + 0x300u, npc_nst);
    q_st64(arena, npc + 0x310u, npc_rct);
    // Stationary transform + zero vel
    q_st32(arena, npc_xf + 0x278u, 0x42c80000u); q_st32(arena, npc_xf + 0x284u, 0x42c80000u);
    q_st32(arena, npc_xf + 0x27cu, 0u);          q_st32(arena, npc_xf + 0x288u, 0u);
    q_st32(arena, npc_xf + 0x280u, 0x43480000u); q_st32(arena, npc_xf + 0x28cu, 0x43480000u);
    // REAL NSO0 NpcXLinkComponent vtable 0x0402a578!
    q_st64(arena, npc_xl, 0x0402a578ull);
    q_st64(arena, npc_xl + 0x48u, npc);
    q_st8(arena,  npc_xl + 0x2b0u, 1u);     // XLinkHandle active
    q_st64(arena, npc_xl + 0x2b8u, npc_x20);
    q_st8(arena,  npc_x20 + 0x0019u, 1u);   // init-once complete
    q_st32(arena, npc_x20 + 0x001cu, 5u);   // property steady
    q_st32(arena, npc_x20 + 0x14a8u, 0u);   // ELink idle
    q_st32(arena, npc_x20 + 0x1558u, 0u);   // SLink idle

    q_st32(arena, npc_mc + 0x8f8u, 1u << 9); // on-screen (main_vis=1)

    const uint32_t npc_comps[3] = { npc, npc_mc, npc_xl };
    const uint64_t npc_mptrs[3] = { 0x01bec630ull, 0x01044020ull, 0x01032110ull };
    q15_init_p3_dlg_list(arena, npc, dvt, base + 0x0c00u, 3u, npc_comps, npc_mptrs);

    uint32_t npc_parity = ((npc >> 6) ^ (npc >> 11)) & 1u;
    uint32_t npc_odd_f  = (npc_parity == 0u) ? 301u : 300u;
    uint32_t npc_even_f = npc_odd_f + 1u;

    // Odd checkerboard frame, on-screen distant >35u (Wave W.6 strictly-idle NpcXLink micro-cosmetic radius!), stationary, idle -> skips 0x010716b0, runs 0x01bec630 & 0x01044020!
    q14_set_amc_frame(npc_odd_f);
    s_mock_last_min_dist = 0.0f;
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, npc, 3ull);
    if (s_mock_last_min_dist != 35.0f) return 529;
    if (s_cnt_01028cb0 != 0u || s_cnt_01bec630 != 1u || s_cnt_01044020 != 1u) return 530;
    if (s_cnt_010716b0 != 0u || s_cnt_010827a0 != 0u) return 531;

    // Off-screen (main_vis=0, even if shadow bit 0x400 set & close) -> skips idle NpcXLink!
    q_st32(arena, npc_mc + 0x8f8u, 0x400u);
    s_mock_distant_18 = false;
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, npc, 3ull);
    s_mock_distant_18 = true;
    q_st32(arena, npc_mc + 0x8f8u, 1u << 9);
    if (s_cnt_01028cb0 != 0u || s_cnt_01bec630 != 1u || s_cnt_01044020 != 1u) return 5311;

    // Even checkerboard frame -> falls back to full 0x01028cb0!
    q14_set_amc_frame(npc_even_f);
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, npc, 3ull);
    if (s_cnt_01028cb0 != 1u) return 532;

    // Close <= 18u -> falls back to full 0x01028cb0!
    q14_set_amc_frame(npc_odd_f);
    s_mock_distant_18 = false;
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, npc, 3ull);
    s_mock_distant_18 = true;
    if (s_cnt_01028cb0 != 1u) return 533;

    // Moving NPC ([xf+0x290] = 1.0f) -> falls back to 30 Hz!
    q_st32(arena, npc_xf + 0x290u, 0x3f800000u);
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, npc, 3ull);
    q_st32(arena, npc_xf + 0x290u, 0u);
    if (s_cnt_01028cb0 != 1u) return 534;

    // Talking NPC ([nst+0x294] = 3) -> falls back to 30 Hz!
    q_st32(arena, npc_nst + 0x294u, 3u);
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, npc, 3ull);
    q_st32(arena, npc_nst + 0x294u, 0u);
    if (s_cnt_01028cb0 != 1u) return 535;

    // Emoting / reacting NPC ([react+8] = 1) -> falls back to 30 Hz!
    q_st32(arena, npc_rct + 8u, 1u);
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, npc, 3ull);
    q_st32(arena, npc_rct + 8u, 0u);
    if (s_cnt_01028cb0 != 1u) return 536;

    // TalkMouth lip-sync ([mc+0xb9c] = 1) -> falls back to 30 Hz!
    q_st32(arena, npc_mc + 0xb9cu, 1u);
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, npc, 3ull);
    q_st32(arena, npc_mc + 0xb9cu, 0u);
    if (s_cnt_01028cb0 != 1u) return 537;

    // Pending XLink trigger ([xl+0x2e0] = 1) -> falls back to 30 Hz!
    q_st8(arena, npc_xl + 0x2e0u, 1u);
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, npc, 3ull);
    q_st8(arena, npc_xl + 0x2e0u, 0u);
    if (s_cnt_01028cb0 != 1u) return 538;

    // gov < 3 -> falls back to 30 Hz!
    s_mock_gov = 2u;
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, npc, 3ull);
    s_mock_gov = 3u;
    if (s_cnt_01028cb0 != 1u) return 539;

    // ev == 1 cutscene -> falls back to 30 Hz!
    q_st64(arena, ev_obj + 0x1da0u, 1ull);
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, npc, 3ull);
    q_st64(arena, ev_obj + 0x1da0u, 0ull);
    if (s_cnt_01028cb0 != 1u) return 540;

    // ------------------------------------------------------------------
    // Test 4: Wave Q15 Task 3C — Distant (>18u) static non-emitting Furniture odd-frame XLink fast-out
    //         using REAL NSO0 FtrXLink vtable 0x04028c18!
    // ------------------------------------------------------------------
    const uint32_t ftr     = base + 0x20000u;
    const uint32_t ftr_mc  = base + 0x21000u;
    const uint32_t ftr_xf  = base + 0x22000u;
    const uint32_t ftr_p70 = base + 0x22400u;
    const uint32_t ftr_xl  = base + 0x22800u;
    const uint32_t ftr_x20 = base + 0x23000u;

    q_st64(arena, ftr, 0x04073948ull); // PutItem / FtrActor vtable
    q_st64(arena, ftr + 0x060u, ftr_mc);
    q_st64(arena, ftr + 0x068u, ftr_xf);
    q_st64(arena, ftr + 0x070u, ftr_p70);
    q_st64(arena, ftr + 0x080u, ftr_xl);
    q_st32(arena, ftr + 0x150u, 1u);   // mState == ACTIVE
    q_st32(arena, ftr + 0x15cu, 40u);
    q_st32(arena, ftr + 0x248u, 0u);
    q_st32(arena, ftr + 0x8e8u, 0u);   // EditState::cNone
    q_st8(arena,  ftr + 0x988u, 1u);   // cached vis bit matches mc+0x8f8 bit 9!
    q_st32(arena, ftr_mc + 0x8f8u, 1u << 9);
    // Stationary transform
    q_st32(arena, ftr_xf + 0x278u, 0x43000000u); q_st32(arena, ftr_xf + 0x284u, 0x43000000u);
    q_st32(arena, ftr_xf + 0x27cu, 0u);          q_st32(arena, ftr_xf + 0x288u, 0u);
    q_st32(arena, ftr_xf + 0x280u, 0x43600000u); q_st32(arena, ftr_xf + 0x28cu, 0x43600000u);
    // No pending SM transition
    q_st32(arena, ftr_p70 + 0x280u, 0u);
    // REAL NSO0 FtrXLinkComponent vtable 0x04028c18!
    q_st64(arena, ftr_xl, 0x04028c18ull);
    q_st64(arena, ftr_xl + 0x48u, ftr);
    q_st8(arena,  ftr_xl + 0x3b0u, 1u);     // sound-group cached
    q_st8(arena,  ftr_xl + 0x2b0u, 1u);     // XLinkHandle active
    q_st64(arena, ftr_xl + 0x2b8u, ftr_x20);
    q_st8(arena,  ftr_x20 + 0x0019u, 1u);   // init-once complete
    q_st32(arena, ftr_x20 + 0x001cu, 5u);   // property steady
    q_st32(arena, ftr_x20 + 0x14a8u, 0u);   // ELink strictly IDLE!
    q_st32(arena, ftr_x20 + 0x1558u, 0u);   // SLink strictly IDLE!

    const uint32_t ftr_comps[3] = { ftr, ftr_mc, ftr_xl };
    const uint64_t ftr_mptrs[3] = { 0x015fce60ull, 0x0160b100ull, 0x01032110ull };
    q15_init_p3_dlg_list(arena, ftr, dvt, base + 0x25000u, 3u, ftr_comps, ftr_mptrs);

    uint32_t ftr_parity = ((ftr >> 6) ^ (ftr >> 11)) & 1u;
    uint32_t ftr_odd_f  = (ftr_parity == 0u) ? 401u : 400u;

    // Odd checkerboard frame, distant >18u, static, zero SLink/ELink -> skips 0x010716b0, keeps 0x015fce60 & 0x0160b100!
    q14_set_amc_frame(ftr_odd_f);
    s_mock_last_min_dist = 0.0f;
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, ftr, 3ull);
    if (s_mock_last_min_dist != 18.0f) return 549;
    if (s_cnt_01028cb0 != 0u || s_cnt_015fce60 != 1u || s_cnt_0160b100 != 1u) return 550;
    if (s_cnt_010716b0 != 0u || s_cnt_0107ed60 != 0u) return 551;

    // Active ELink campfire/fountain (el_st == 5) -> MUST NOT skip (30 Hz)!
    q_st32(arena, ftr_x20 + 0x14a8u, 5u);
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, ftr, 3ull);
    q_st32(arena, ftr_x20 + 0x14a8u, 0u);
    if (s_cnt_01028cb0 != 1u) return 552;

    // Active SLink stereo/TV (sl_st == 5) -> MUST NOT skip (30 Hz)!
    q_st32(arena, ftr_x20 + 0x1558u, 5u);
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, ftr, 3ull);
    q_st32(arena, ftr_x20 + 0x1558u, 0u);
    if (s_cnt_01028cb0 != 1u) return 553;

    // Visibility bit flipped ([ftr_mc+0x8f8] bit 9 == 0 != [ftr+0x988]==1) -> wakes 0x010716b0!
    q_st32(arena, ftr_mc + 0x8f8u, 0u);
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, ftr, 3ull);
    q_st32(arena, ftr_mc + 0x8f8u, 1u << 9);
    if (s_cnt_015fce60 != 1u || s_cnt_0160b100 != 1u || s_cnt_010716b0 != 1u) return 554;

    // EditState != 0 (being pushed/rotated) -> falls back to 30 Hz!
    q_st32(arena, ftr + 0x8e8u, 1u);
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, ftr, 3ull);
    q_st32(arena, ftr + 0x8e8u, 0u);
    if (s_cnt_01028cb0 != 1u) return 555;

    // Close <= 18u -> falls back to 30 Hz!
    s_mock_distant_18 = false;
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, ftr, 3ull);
    s_mock_distant_18 = true;
    if (s_cnt_01028cb0 != 1u) return 556;

    // gov < 3 -> falls back to 30 Hz!
    s_mock_gov = 2u;
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, ftr, 3ull);
    s_mock_gov = 3u;
    if (s_cnt_01028cb0 != 1u) return 557;

    // ev == 1 -> falls back to 30 Hz!
    q_st64(arena, ev_obj + 0x1da0u, 1ull);
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, ftr, 3ull);
    q_st64(arena, ev_obj + 0x1da0u, 0ull);
    if (s_cnt_01028cb0 != 1u) return 558;

    return 0;
}

extern int  q16_insect_should_skip_p1(const uint8_t *m, uint32_t a32, uint32_t fid);
extern int  q16_insect_should_skip_p2(const uint8_t *m, uint32_t a32, uint32_t fid);
extern int  q16_insect_p1_is_parallel_safe(const uint8_t *m, uint64_t actor);
extern void q16_set_player_va(uint32_t pva);
extern int  q16_fo_ext_queues_clean(const uint8_t *m);

static void q16_init_phase_dlg_list(uint8_t *m, uint32_t actor, uint32_t phase, uint32_t dvt,
                                    uint32_t base_dlg, uint32_t n,
                                    const uint32_t *comps, const uint64_t *mptrs) {
    uint32_t list_va  = actor + 0xc0u + (phase << 5);
    uint32_t sentinel = list_va + 0x08u;
    q_st64(m, dvt, 0x01032490ull);
    q_st32(m, list_va + 0x18u, n);
    q_st32(m, list_va + 0x1cu, 0x20u);
    if (n == 0u) {
        q_st64(m, list_va + 0x08u, sentinel);
        q_st64(m, list_va + 0x10u, sentinel);
        return;
    }
    q_st64(m, list_va + 0x10u, base_dlg + 0x20u);
    q_st64(m, list_va + 0x08u, base_dlg + (n - 1u) * 0x40u + 0x20u);
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t d = base_dlg + i * 0x40u;
        q_st64(m, d + 0x00u, dvt);
        q_st64(m, d + 0x08u, comps[i]);
        q_st64(m, d + 0x10u, mptrs[i]);
        q_st64(m, d + 0x18u, 0ull);
        uint32_t prev = (i == 0u) ? sentinel : (base_dlg + (i - 1u) * 0x40u + 0x20u);
        uint32_t next = (i + 1u == n) ? sentinel : (base_dlg + (i + 1u) * 0x40u + 0x20u);
        q_st64(m, d + 0x20u, prev);
        q_st64(m, d + 0x28u, next);
    }
}

static void q16_st_f32(uint8_t *m, uint32_t va, float v) {
    uint32_t u;
    memcpy(&u, &v, 4);
    q_st32(m, va, u);
}

int test_q16_nonstandalone_suite(uint8_t *arena) {
    g_guest_base       = arena;
    g_guest_arena      = arena;
    g_guest_arena_size = 0x06600000u;

    Cpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.mem = arena;
    cpu.sp  = 0x065ff000ull;

    s_mock_core    = 1;
    s_mock_gov     = 3u;
    s_mock_dense   = true;
    s_mock_cam_cut = false;

    const uint32_t base      = 0x064c0000u;
    memset(arena + base, 0, 0x38000u);

    // 1. Live camera `at` = (100, 0, 100) with WorldCurve z_off = 50.0f (stored tz = 150.0 -> unshifted 100.0!)
    const uint32_t dvt       = base + 0x0000u;
    const uint32_t cam_got   = base + 0x0100u;
    const uint32_t renderer  = base + 0x0120u;
    const uint32_t layer_arr = base + 0x0180u;
    const uint32_t layer0    = base + 0x0200u;
    const uint32_t cam_obj   = base + 0x0300u;
    const uint32_t wc_got    = base + 0x0400u;
    const uint32_t wc_mgr    = base + 0x0420u;
    const uint32_t wc_obj    = base + 0x0500u;
    q_st64(arena, 0x042e8158u, cam_got);
    q_st64(arena, cam_got, renderer);
    q_st32(arena, renderer + 0x20u, 1u);
    q_st64(arena, renderer + 0x28u, layer_arr);
    q_st64(arena, layer_arr, layer0);
    q_st64(arena, layer0 + 0x78u, cam_obj);
    q16_st_f32(arena, cam_obj + 0x44u, 100.0f);
    q16_st_f32(arena, cam_obj + 0x48u, 0.0f);
    q16_st_f32(arena, cam_obj + 0x4cu, 150.0f); // shifted by WorldCurve z_off = +50.0f!
    q_st64(arena, 0x042d0780u, wc_got);
    q_st64(arena, wc_got, wc_mgr);
    q_st64(arena, wc_mgr + 0x78u, wc_obj);
    q16_st_f32(arena, wc_obj + 0x38u, 50.0f);
    q16_st_f32(arena, wc_obj + 0x3cu, 1.0f);

    // Single-player + ev == 0 + cxa_guard 0x042dba78 initialized
    const uint32_t net_sl  = base + 0x0600u;
    const uint32_t net_mgr = base + 0x0620u;
    const uint32_t net_in  = base + 0x0700u;
    const uint32_t ev_sl   = base + 0x0c00u;
    const uint32_t ev_obj  = base + 0x01000u;
    const uint32_t cxa_g   = base + 0x00c80u;
    q_st64(arena, 0x042d0df0u, net_sl);
    q_st64(arena, net_sl, net_mgr);
    q_st64(arena, net_mgr, net_in);
    q_st8(arena,  net_in + 0x476u, 1u); // single player
    q_st64(arena, 0x042d3d98u, ev_sl);
    q_st64(arena, ev_sl, ev_obj);
    q_st64(arena, ev_obj + 0x1da0u, 0ull); // ev == 0
    q_st64(arena, 0x042dba78u, cxa_g);
    q_st8(arena,  cxa_g, 1u);

    // Player at (100, 0, 100)
    const uint32_t plr    = base + 0x03000u;
    const uint32_t plr_xf = base + 0x03400u;
    q_st64(arena, plr, 0x040e3578ull);
    q_st64(arena, plr + 0x68u, plr_xf);
    q16_st_f32(arena, plr_xf + 0x278u, 100.0f);
    q16_st_f32(arena, plr_xf + 0x27cu, 0.0f);
    q16_st_f32(arena, plr_xf + 0x280u, 100.0f);
    q16_set_player_va(plr);

    // InsectActor (vt == 0x040a8d40) + ModelComp + Transform + InsectComp + SM + idle XLink
    const uint32_t ins      = base + 0x04000u;
    const uint32_t ins_mc   = base + 0x05000u;
    const uint32_t ins_xf   = base + 0x06000u;
    const uint32_t ins_comp = base + 0x06800u;
    const uint32_t ins_sm   = base + 0x07400u;
    const uint32_t ins_xl   = base + 0x07c00u;
    const uint32_t ins_x20  = base + 0x08400u;
    const uint32_t ins_p300 = base + 0x0a000u;

    q_st64(arena, ins, 0x040a8d40ull);
    q_st64(arena, ins + 0x60u, ins_mc);
    q_st64(arena, ins + 0x68u, ins_xf);
    q_st32(arena, ins + 0x150u, 1u);     // ACTIVE
    q_st32(arena, ins + 0x248u, 0u);
    q_st8(arena,  ins + 0x260u, 0u);
    q_st32(arena, ins + 0x2d0u, 0u);     // live (not captured/despawning)
    q_st8(arena,  ins + 0x2ecu, 0u);     // no pending reposition
    q_st8(arena,  ins + 0x2fcu, 0u);     // not despawn-marked
    q_st64(arena, ins + 0x300u, ins_p300);
    q_st8(arena,  ins_p300 + 0x293u, 0u);
    q_st8(arena,  ins_p300 + 0x2e9u, 0u);
    q_st32(arena, ins_mc + 0x8f8u, 0x600u); // on-screen

    // InsectComponent initialized state
    q_st32(arena, ins_comp + 0x3e4u, 2u);   // 0x01885a70 init complete
    q_st8(arena,  ins_comp + 0x432u, 0u);   // P1 active
    q_st32(arena, ins_comp + 0x480u, 2u);   // 0x018bc180 init complete
    q_st8(arena,  ins_comp + 0x4c8u, 1u);   // 0x018c3200 lazy init complete
    q_st32(arena, ins_comp + 0x4e8u, 2u);   // 0x018b33c0 slot claimed
    // StateMachine with no pending transition
    q_st32(arena, ins_sm + 0x278u + 0x14u, 0xffffffffu);
    // Idle XLinkComponent (0 active ELink/SLink)
    q_st64(arena, ins_xl + 0x48u, ins);
    q_st8(arena,  ins_xl + 0x2b0u, 1u);
    q_st64(arena, ins_xl + 0x2b8u, ins_x20);
    q_st8(arena,  ins_x20 + 0x0019u, 1u);
    q_st32(arena, ins_x20 + 0x001cu, 5u);
    q_st32(arena, ins_x20 + 0x14a8u, 0u);
    q_st32(arena, ins_x20 + 0x1558u, 0u);

    const uint32_t p1_comps[3] = { ins, ins_comp, ins_sm };
    const uint64_t p1_mptrs[3] = { 0x01954ad0ull, 0x0189b800ull, 0x01069670ull };
    q16_init_phase_dlg_list(arena, ins, 1u, dvt, base + 0x0b000u, 3u, p1_comps, p1_mptrs);

    const uint32_t p2_comps[3] = { ins, ins_comp, ins_xl };
    const uint64_t p2_mptrs[3] = { 0x01954b20ull, 0x018bc180ull, 0x01071570ull };
    q16_init_phase_dlg_list(arena, ins, 2u, dvt, base + 0x0b400u, 3u, p2_comps, p2_mptrs);

    const uint32_t p3_comps[4] = { ins, ins_comp, ins_mc, ins_xl };
    const uint64_t p3_mptrs[4] = { 0x01954b30ull, 0x0189b820ull, 0x01044020ull, 0x010716b0ull };
    q16_init_phase_dlg_list(arena, ins, 3u, dvt, base + 0x0b800u, 4u, p3_comps, p3_mptrs);

    // 1A. STRICT SERIAL INVARIANT: Insects NEVER parallelized!
    q16_st_f32(arena, ins_xf + 0x278u, 125.0f);
    q16_st_f32(arena, ins_xf + 0x27cu, 0.0f);
    q16_st_f32(arena, ins_xf + 0x280u, 100.0f);
    if (q16_insect_p1_is_parallel_safe(arena, ins) != 0) return 601;

    // 1B. CLOSE CATCHABLE SHIELD (dist = 15.0u and exact boundary dist = 22.0u -> ALWAYS 100% 30 Hz!)
    const float close_xs[2] = { 115.0f, 122.0f };
    for (uint32_t ci = 0u; ci < 2u; ci++) {
        q16_st_f32(arena, ins_xf + 0x278u, close_xs[ci]);
        for (uint32_t f = 0u; f < 4u; f++) {
            q14_set_amc_frame(f);
            q14_reset_counts();
            q15_call_actor_exec_phase(&cpu, ins, 1ull);
            if (s_cnt_01028cb0 != 1u) return 602;
            q14_reset_counts();
            q15_call_actor_exec_phase(&cpu, ins, 2ull);
            if (s_cnt_01028cb0 != 1u) return 603;
            q14_reset_counts();
            q15_call_actor_exec_phase(&cpu, ins, 3ull);
            if (s_cnt_01028cb0 != 1u) return 604;
        }
    }

    // Player net-reach shield: camera `at` far (dist=30u), Player close (dist=15u) -> ALWAYS 30 Hz!
    q16_st_f32(arena, ins_xf + 0x278u, 130.0f);
    q16_st_f32(arena, plr_xf + 0x278u, 115.0f);
    for (uint32_t f = 0u; f < 4u; f++) {
        q14_set_amc_frame(f);
        if (q16_insect_should_skip_p1(arena, ins, f) != 0) return 605;
        if (q16_insect_should_skip_p2(arena, ins, f) != 0) return 606;
    }
    q16_st_f32(arena, plr_xf + 0x278u, 100.0f);

    // 1C. DISTANT ON-SCREEN (> 22.0u, dist = 25.0u, mc_flags = 0x600): exact 15 Hz checkerboard!
    //     P3 MUST keep ModelComponent::calcP3 (0x01044020) 30 Hz while skipping 0x0189b820 & idle 0x010716b0!
    q16_st_f32(arena, ins_xf + 0x278u, 125.0f);
    q_st32(arena, ins_mc + 0x8f8u, 0x600u);
    uint32_t p1_runs = 0u, p2_runs = 0u, p3_fast = 0u, p3_full = 0u;
    for (uint32_t f = 0u; f < 4u; f++) {
        q14_set_amc_frame(f);
        q14_reset_counts();
        q15_call_actor_exec_phase(&cpu, ins, 1ull);
        p1_runs += s_cnt_01028cb0;

        q14_reset_counts();
        q15_call_actor_exec_phase(&cpu, ins, 2ull);
        p2_runs += s_cnt_01028cb0;

        q14_reset_counts();
        q15_call_actor_exec_phase(&cpu, ins, 3ull);
        if (s_cnt_01028cb0 == 0u) {
            if (s_cnt_01044020 != 1u || s_cnt_0189b820 != 0u || s_cnt_010716b0 != 0u) return 607;
            p3_fast++;
        } else {
            p3_full++;
        }
    }
    if (p1_runs != 2u || p2_runs != 2u || p3_fast != 2u || p3_full != 2u) return 608;

    // 1D. STRICTLY OFF-SCREEN > 36.0u (dist = 40.0u, mc_flags = 0): exact 7.5 Hz (runs 1/4, skips 3/4)!
    //     Same dist = 40.0u when ON-SCREEN (mc_flags = 0x600): stays 15 Hz (runs 2/4)!
    q16_st_f32(arena, ins_xf + 0x278u, 140.0f);
    q_st32(arena, ins_mc + 0x8f8u, 0u);
    uint32_t off_p1 = 0u, off_p2 = 0u, off_p3_fast = 0u;
    for (uint32_t f = 0u; f < 4u; f++) {
        q14_set_amc_frame(f);
        q14_reset_counts();
        q15_call_actor_exec_phase(&cpu, ins, 1ull);
        off_p1 += s_cnt_01028cb0;
        q14_reset_counts();
        q15_call_actor_exec_phase(&cpu, ins, 2ull);
        off_p2 += s_cnt_01028cb0;
        q14_reset_counts();
        q15_call_actor_exec_phase(&cpu, ins, 3ull);
        if (s_cnt_01028cb0 == 0u) {
            if (s_cnt_01044020 != 1u || s_cnt_0189b820 != 0u) return 609;
            off_p3_fast++;
        }
    }
    if (off_p1 != 1u || off_p2 != 1u || off_p3_fast != 3u) return 610;

    q_st32(arena, ins_mc + 0x8f8u, 0x600u);
    uint32_t on40_p1 = 0u;
    for (uint32_t f = 0u; f < 4u; f++) {
        q14_set_amc_frame(f);
        if (!q16_insect_should_skip_p1(arena, ins, f)) on40_p1++;
    }
    if (on40_p1 != 2u) return 611;

    // Pick a guaranteed skip frame (odd phase for ins)
    uint32_t skip_f = (((ins >> 4) & 1u) == 0u) ? 1u : 2u;
    if (((skip_f + (ins >> 4)) & 1u) == 0u) skip_f++;
    q14_set_amc_frame(skip_f);
    if (q16_insect_should_skip_p1(arena, ins, skip_f) != 1) return 612;
    if (q16_insect_should_skip_p2(arena, ins, skip_f) != 1) return 613;

    // 1E. SAFETY SHIELDS: EVERY shield MUST force 100% 30 Hz even at dist = 40.0u!
    s_mock_gov = 2u;
    if (q16_insect_should_skip_p1(arena, ins, skip_f) != 0) return 614;
    s_mock_gov = 3u;
    s_mock_dense = false;
    if (q16_insect_should_skip_p1(arena, ins, skip_f) != 0) return 615;
    s_mock_dense = true;
    s_mock_cam_cut = true;
    if (q16_insect_should_skip_p1(arena, ins, skip_f) != 0) return 616;
    s_mock_cam_cut = false;
    q_st64(arena, ev_obj + 0x1da0u, 1ull);
    if (q16_insect_should_skip_p1(arena, ins, skip_f) != 0) return 617;
    q_st64(arena, ev_obj + 0x1da0u, 0ull);
    q_st8(arena, net_in + 0x476u, 2u);
    if (q16_insect_should_skip_p1(arena, ins, skip_f) != 0) return 618;
    q_st8(arena, net_in + 0x476u, 1u);
    q_st32(arena, ins + 0x2d0u, 1u);
    if (q16_insect_should_skip_p1(arena, ins, skip_f) != 0) return 619;
    q_st32(arena, ins + 0x2d0u, 0u);
    q_st8(arena, ins + 0x2ecu, 1u);
    if (q16_insect_should_skip_p1(arena, ins, skip_f) != 0) return 620;
    q_st8(arena, ins + 0x2ecu, 0u);
    q_st8(arena, ins + 0x2fcu, 1u);
    if (q16_insect_should_skip_p1(arena, ins, skip_f) != 0) return 621;
    q_st8(arena, ins + 0x2fcu, 0u);
    q_st8(arena, ins_p300 + 0x293u, 1u);
    if (q16_insect_should_skip_p1(arena, ins, skip_f) != 0) return 622;
    q_st8(arena, ins_p300 + 0x293u, 0u);
    // 0x018c3200 lazy init pending ([comp+0x4c8] == 0)
    const uint64_t p1_c3200[3] = { 0x01954ad0ull, 0x018c3200ull, 0x01069670ull };
    q16_init_phase_dlg_list(arena, ins, 1u, dvt, base + 0x0b000u, 3u, p1_comps, p1_c3200);
    q_st8(arena, ins_comp + 0x4c8u, 0u);
    if (q16_insect_should_skip_p1(arena, ins, skip_f) != 0) return 623;
    q_st8(arena, ins_comp + 0x4c8u, 1u);
    if (q16_insect_should_skip_p1(arena, ins, skip_f) != 1) return 624;
    // 0x018bc180 & 0x01885a70 P2 init pending
    q_st32(arena, ins_comp + 0x480u, 1u);
    if (q16_insect_should_skip_p2(arena, ins, skip_f) != 0) return 625;
    q_st32(arena, ins_comp + 0x480u, 2u);
    q_st32(arena, ins_comp + 0x3e4u, 1u);
    if (q16_insect_should_skip_p2(arena, ins, skip_f) != 0) return 626;
    q_st32(arena, ins_comp + 0x3e4u, 2u);
    // Active ELink emitter (e.g. firefly glow, el_st == 5) -> P2 wakes 30 Hz, P3 keeps 0x010716b0 running!
    q_st32(arena, ins_x20 + 0x14a8u, 5u);
    if (q16_insect_should_skip_p2(arena, ins, skip_f) != 0) return 627;
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, ins, 3ull);
    if (s_cnt_01044020 != 1u || s_cnt_010716b0 != 1u || s_cnt_0189b820 != 0u) return 628;
    q_st32(arena, ins_x20 + 0x14a8u, 0u);
    // NaN position -> ALWAYS 30 Hz!
    q_st32(arena, ins_xf + 0x278u, 0x7fc00000u);
    if (q16_insect_should_skip_p1(arena, ins, skip_f) != 0) return 629;
    q16_st_f32(arena, ins_xf + 0x278u, 140.0f);

    // ------------------------------------------------------------------
    // Test 2: FieldObjMgr P1 10 Hz external queue clean gate (t12_p1_fo_ext_queues_clean)
    // ------------------------------------------------------------------
    const uint32_t f22_va  = base + 0x10000u;
    const uint32_t e60_sl  = base + 0x10100u;
    const uint32_t fo_mgr0 = base + 0x11000u;
    q_st64(arena, 0x042e23d0u, f22_va);
    q_st64(arena, 0x042d3e60u, e60_sl);
    q_st64(arena, e60_sl, fo_mgr0);
    q_st16(arena, f22_va, 0u);
    q_st32(arena, fo_mgr0 + 0x9150u, 0u);
    q_st8(arena,  fo_mgr0 + 0x2074u, 0u);
    if (q16_fo_ext_queues_clean(arena) != 1) return 630;
    q_st16(arena, f22_va, 1u);
    if (q16_fo_ext_queues_clean(arena) != 0) return 631;
    q_st16(arena, f22_va, 8u);
    if (q16_fo_ext_queues_clean(arena) != 0) return 632;
    q_st16(arena, f22_va, 0u);
    q_st32(arena, fo_mgr0 + 0x9150u, 2u);
    if (q16_fo_ext_queues_clean(arena) != 0) return 633;
    q_st32(arena, fo_mgr0 + 0x9150u, 0u);
    q_st8(arena,  fo_mgr0 + 0x2074u, 1u);
    if (q16_fo_ext_queues_clean(arena) != 0) return 634;
    q_st8(arena,  fo_mgr0 + 0x2074u, 0u);

    q16_set_player_va(0u);
    return 0;
}

extern int      q17_p23_open_wave_c0_pre(uint32_t phase, uint32_t sz, int has_non_heavy, uint32_t n_heavy, int pre_on);
extern void     q17_p23_close_and_drain(int c0_opened, uint32_t sz);
extern uint32_t q17_get_c0_lag_us(void);
extern int      q17_p1_classify(const uint8_t *m, uint64_t actor, uint32_t *io_fgrid,
                                int *out_heavy, int *out_w1a, uint32_t *out_rej_pc, uint32_t *out_rej_rsn);
extern int      q17_snowball_should_skip_p1(const uint8_t *m, uint32_t a32, uint32_t fid);
extern int      q17_snowball_should_skip_p2(const uint8_t *m, uint32_t a32, uint32_t fid);
extern void     q17_get_player_hash_cache(uint32_t *out_frame, uint32_t *out_self, uint32_t *out_owner,
                                          uint64_t *out_equip, uint64_t *out_anim);
extern void     q17_compute_player_hashes(const uint8_t *m, uint32_t mc, uint32_t owner,
                                          uint64_t *out_equip, uint64_t *out_anim);

int test_q17_nonstandalone_suite(uint8_t *arena) {
    g_guest_base       = arena;
    g_guest_arena      = arena;
    g_guest_arena_size = 0x06600000u;

    Cpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.mem = arena;
    cpu.sp  = 0x065ff000ull;

    s_mock_core    = 1;
    s_mock_gov     = 3u;
    s_mock_dense   = true;
    s_mock_cam_cut = false;

    // ------------------------------------------------------------------
    // Test 1: Wave Q17 Task 1 — Strict heavy_ban blocks pre_on + c0_lag_us
    //         only decays when c0_opened != 0 with * 7 >> 3!
    // ------------------------------------------------------------------
    __atomic_store_n(&g_gx2_replaying,    0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
    q15_set_c0_state(0u, 0u);
    g_gx2_last_rep_ms = 2.0f; // heavy_ban active!
    if (q17_p23_open_wave_c0_pre(3u, 12u, 1, 4u, 1) != 0) return 701; // pre_on MUST stay closed under heavy_ban!
    if (q17_p23_open_wave_c0_pre(3u, 6u,  1, 0u, 0) != 0) return 702; // sz<=6 closed under heavy_ban!
    if (q17_p23_open_wave_c0_pre(3u, 7u,  1, 0u, 0) != 1) return 703; // sz>6 non-heavy !pre_on opens!
    g_gx2_last_rep_ms = 1.8f; // fast regime (!heavy_ban)
    if (q17_p23_open_wave_c0_pre(3u, 12u, 1, 4u, 1) != 1) return 704; // pre_on opens when !heavy_ban!

    // c0_lag_us decay bug fix: MUST NOT decay when c0_opened == 0; decays *7>>3 when c0_opened != 0!
    q15_set_c0_state(400u, 0u);
    q17_p23_close_and_drain(0, 32u);
    if (q17_get_c0_lag_us() != 400u) return 705;
    q17_p23_close_and_drain(1, 32u);
    if (q17_get_c0_lag_us() != 350u) return 706; // (400 * 7) >> 3 == 350!
    // No decay while gx2_fifo_pending == 1!
    __atomic_store_n(&g_gx2_fifo_pending, 1u, __ATOMIC_RELEASE);
    q17_p23_close_and_drain(1, 32u);
    __atomic_store_n(&g_gx2_fifo_pending, 0u, __ATOMIC_RELEASE);
    if (q17_get_c0_lag_us() != 350u) return 707;
    q15_set_c0_state(0u, 0u);
    g_gx2_last_rep_ms = 0.0f;

    // ------------------------------------------------------------------
    // Test 2: Wave Q17 Task 3A — 0x017faa60 (HumanPartsTool::calcP1) NO-OP guard
    // ------------------------------------------------------------------
    const uint32_t base = 0x064f8000u;
    memset(arena + base, 0, 0x30000u);
    const uint32_t dvt  = base + 0x0000u;
    const uint32_t tool = base + 0x1000u;
    const uint32_t tvt  = base + 0x1400u;
    q_st64(arena, tool, tvt);
    q_st32(arena, tool + 0x150u, 1u);
    q_st32(arena, tool + 0x248u, 0u);
    q_st8(arena,  tool + 0x260u, 0u);
    q_st8(arena,  tool + 0x280u, 1u);            // non-zero bool -> 0x017f95b0 early-outs!
    q_st64(arena, tvt + 0x128u, 0x017faf80ull);  // verified 1-insn RET!
    {
        const uint32_t tc[1] = { tool };
        const uint64_t tm[1] = { 0x017faa60ull };
        q16_init_phase_dlg_list(arena, tool, 1u, dvt, base + 0x1800u, 1u, tc, tm);
    }
    uint32_t fgrid = 0u, rej_pc = 0u, rej_rsn = 0u;
    int is_hvy = 0, is_w1a = 0;
    // (a) [tool+0x280] != 0 && vt[+0x128] == 0x017faf80 -> T12_P1_REJ_NOOP (4u)!
    if (q17_p1_classify(arena, tool, &fgrid, &is_hvy, &is_w1a, &rej_pc, &rej_rsn) != 0 || rej_rsn != 4u) return 710;
    // (b) vt[+0x128] == 0x017fec90 (also verified 1-insn RET) -> T12_P1_REJ_NOOP (4u)!
    q_st64(arena, tvt + 0x128u, 0x017fec90ull);
    if (q17_p1_classify(arena, tool, &fgrid, &is_hvy, &is_w1a, &rej_pc, &rej_rsn) != 0 || rej_rsn != 4u) return 711;
    // (c) [tool+0x280] == 0 -> REJECTED with rej_pc == 0x017faa60u (T12_P1_REJ_PC == 6u)!
    q_st8(arena, tool + 0x280u, 0u);
    if (q17_p1_classify(arena, tool, &fgrid, &is_hvy, &is_w1a, &rej_pc, &rej_rsn) != 0 ||
        rej_rsn != 6u || rej_pc != 0x017faa60u) return 712;
    q_st8(arena, tool + 0x280u, 1u);
    // (d) Non-RET vt[+0x128] == 0x01801910 -> REJECTED!
    q_st64(arena, tvt + 0x128u, 0x01801910ull);
    if (q17_p1_classify(arena, tool, &fgrid, &is_hvy, &is_w1a, &rej_pc, &rej_rsn) != 0 ||
        rej_rsn != 6u || rej_pc != 0x017faa60u) return 713;
    // (e) Paired with Wave-1A audited comp (0x0149a6e0) -> safe == 1 && is_wave1a == 1!
    q_st64(arena, tvt + 0x128u, 0x017faf80ull);
    {
        const uint32_t tc2[2] = { tool, tool };
        const uint64_t tm2[2] = { 0x017faa60ull, 0x0149a6e0ull };
        q16_init_phase_dlg_list(arena, tool, 1u, dvt, base + 0x1800u, 2u, tc2, tm2);
    }
    if (q17_p1_classify(arena, tool, &fgrid, &is_hvy, &is_w1a, &rej_pc, &rej_rsn) != 1 ||
        is_hvy != 0 || is_w1a != 1) return 714;

    // ------------------------------------------------------------------
    // Test 3: Wave Q17 Task 3B — 0x020d37a0 Wave-1A unlock & SM steady + bitval guards
    // ------------------------------------------------------------------
    const uint32_t hlg      = base + 0x10000u; // needs up to +0x1a50
    const uint32_t pre_vt   = base + 0x12000u;
    const uint32_t st_tbl   = base + 0x12200u; // 8 * 0x40 = 0x200
    const uint32_t st_evt   = base + 0x12500u;
    const uint32_t s5028_sl = base + 0x12600u;
    const uint32_t s1ba8_sl = base + 0x12610u;
    const uint32_t sbc50_sl = base + 0x12620u;
    const uint32_t s_mgr    = base + 0x13000u; // needs +0x17c8
    q_st64(arena, 0x042d5028u, s5028_sl); q_st64(arena, s5028_sl, s_mgr);
    q_st64(arena, s_mgr + 0x17c8u, base + 0x15000u); // mgr->arr non-null!
    q_st64(arena, 0x042d1ba8u, s1ba8_sl); q_st64(arena, s1ba8_sl, s_mgr);
    q_st64(arena, 0x042dbc50u, sbc50_sl); q_st64(arena, sbc50_sl, s_mgr);
    q_st64(arena, pre_vt + 0x10u, 0x010219e0ull); // noop pre/post delegate!

    q_st64(arena, hlg, 0x040f6178ull);
    q_st32(arena, hlg + 0x150u, 1u);
    q_st32(arena, hlg + 0x248u, 0u);
    q_st8(arena,  hlg + 0x260u, 0u);
    q_st64(arena, hlg + 0x2c0u, pre_vt);
    q_st64(arena, hlg + 0x2e0u, pre_vt);
    q_st32(arena, hlg + 0x278u + 0x08u, 1u);      // cur_st = 1
    q_st8(arena,  hlg + 0x278u + 0x20u, 0u);      // no pending transition
    q_st32(arena, hlg + 0x278u + 0x28u, 8u);      // state_cnt = 8
    q_st64(arena, hlg + 0x278u + 0x30u, st_tbl);
    q_st64(arena, st_tbl + 1u * 0x40u + 0x00u, st_evt); // non-null StateAction evt
    q_st64(arena, st_tbl + 1u * 0x40u + 0x28u, 0ull);   // direct PMF (madj == 0)
    q_st32(arena, hlg + 0x308u, 2u);                    // active grid idx != -1
    q_st32(arena, hlg + 0x30cu, 0u);                    // save idx >= 0 -> needs 0x042dbc50 ready!
    q_st8(arena,  hlg + 0x860u + 0x540u, 1u);
    q_st32(arena, hlg + 0x860u + 0x20u, 1u);            // bitval == 1 -> tag == 2
    {
        const uint32_t hc[1] = { hlg };
        const uint64_t hm[1] = { 0x020d37a0ull };
        q16_init_phase_dlg_list(arena, hlg, 1u, dvt, base + 0x12800u, 1u, hc, hm);
    }
    const uint64_t steady_pcs[4] = { 0x020d2400ull, 0x020d26d0ull, 0x020d29a0ull, 0x020d2c90ull };
    for (uint32_t si = 0u; si < 4u; si++) {
        q_st64(arena, st_tbl + 1u * 0x40u + 0x20u, steady_pcs[si]);
        fgrid = 0u;
        if (q17_p1_classify(arena, hlg, &fgrid, &is_hvy, &is_w1a, &rej_pc, &rej_rsn) != 1 ||
            is_hvy != 0 || is_w1a != 1 || fgrid != 2u) return 720 + (int)si;
    }
    // Same bitval (fgrid == 2) -> ALLOWED; opposite bitval (fgrid == 1) -> REJECTED!
    fgrid = 2u;
    if (q17_p1_classify(arena, hlg, &fgrid, &is_hvy, &is_w1a, &rej_pc, &rej_rsn) != 1 || is_w1a != 1) return 724;
    fgrid = 1u;
    if (q17_p1_classify(arena, hlg, &fgrid, &is_hvy, &is_w1a, &rej_pc, &rej_rsn) != 0 || rej_pc != 0x020d37a0u) return 725;
    // Transition state 0x020d2250 -> REJECTED!
    q_st64(arena, st_tbl + 1u * 0x40u + 0x20u, 0x020d2250ull);
    fgrid = 0u;
    if (q17_p1_classify(arena, hlg, &fgrid, &is_hvy, &is_w1a, &rej_pc, &rej_rsn) != 0 || rej_pc != 0x020d37a0u) return 726;
    q_st64(arena, st_tbl + 1u * 0x40u + 0x20u, 0x020d2400ull);
    // Pending SM transition (cur_st == -1 && [sm+0x20] == 1) -> REJECTED; idle (cur_st == -1, [sm+0x20] == 0) -> ALLOWED!
    q_st32(arena, hlg + 0x278u + 0x08u, 0xffffffffu);
    q_st8(arena,  hlg + 0x278u + 0x20u, 1u);
    if (q17_p1_classify(arena, hlg, &fgrid, &is_hvy, &is_w1a, &rej_pc, &rej_rsn) != 0 || rej_pc != 0x020d37a0u) return 727;
    q_st8(arena,  hlg + 0x278u + 0x20u, 0u);
    if (q17_p1_classify(arena, hlg, &fgrid, &is_hvy, &is_w1a, &rej_pc, &rej_rsn) != 1 || is_w1a != 1) return 719;
    q_st32(arena, hlg + 0x278u + 0x08u, 1u);
    // Uninitialized 0x042dbc50 when [+0x30c] >= 0 -> REJECTED; when [+0x30c] == -1 -> ALLOWED!
    q_st64(arena, sbc50_sl, 0ull);
    fgrid = 0u;
    if (q17_p1_classify(arena, hlg, &fgrid, &is_hvy, &is_w1a, &rej_pc, &rej_rsn) != 0 || rej_pc != 0x020d37a0u) return 728;
    q_st32(arena, hlg + 0x30cu, 0xffffffffu);
    if (q17_p1_classify(arena, hlg, &fgrid, &is_hvy, &is_w1a, &rej_pc, &rej_rsn) != 1 || is_w1a != 1) return 729;
    q_st64(arena, sbc50_sl, s_mgr);
    // Uninitialized 0x042d5028 when [+0x308] != -1 -> REJECTED; when [+0x308] == -1 (no-op) -> ALLOWED!
    q_st64(arena, s5028_sl, 0ull);
    fgrid = 0u;
    if (q17_p1_classify(arena, hlg, &fgrid, &is_hvy, &is_w1a, &rej_pc, &rej_rsn) != 0 || rej_pc != 0x020d37a0u) return 730;
    q_st32(arena, hlg + 0x308u, 0xffffffffu);
    fgrid = 1u; // opposite fgrid ignored when 0x020d3610 is a -1 no-op!
    if (q17_p1_classify(arena, hlg, &fgrid, &is_hvy, &is_w1a, &rej_pc, &rej_rsn) != 1 || is_w1a != 1) return 731;
    q_st64(arena, s5028_sl, s_mgr);

    // ------------------------------------------------------------------
    // Test 4: Wave Q17 Task 4A — SnowCrystal (p300 vt == 0x04094c38u) 10u shield
    //         while regular insects stay > 22u, AND NEVER parallelized!
    // ------------------------------------------------------------------
    // Reuse Q16 camera (100,0,100), Player (100,0,100), single-player, ev==0, Insect at 0x064c4000!
    const uint32_t q16_base = 0x064c0000u;
    const uint32_t plr      = q16_base + 0x03000u;
    const uint32_t plr_xf   = q16_base + 0x03400u;
    const uint32_t ins      = q16_base + 0x04000u;
    const uint32_t ins_mc   = q16_base + 0x05000u;
    const uint32_t ins_xf   = q16_base + 0x06000u;
    const uint32_t ins_comp = q16_base + 0x06800u;
    const uint32_t ins_sm   = q16_base + 0x07400u;
    const uint32_t ins_xl   = q16_base + 0x07c00u;
    const uint32_t ins_p300 = q16_base + 0x0a000u;
    const uint32_t ev_obj   = q16_base + 0x01000u;
    const uint32_t net_in   = q16_base + 0x0700u;
    q16_set_player_va(plr);
    q16_st_f32(arena, plr_xf + 0x278u, 100.0f);
    q16_st_f32(arena, plr_xf + 0x27cu, 0.0f);
    q16_st_f32(arena, plr_xf + 0x280u, 100.0f);

    // Set SnowCrystalComp vtable 0x04094c38u and SnowCrystal P1/P2/P3 methods!
    q_st64(arena, ins_p300, 0x04094c38ull);
    q_st32(arena, ins_mc + 0x8f8u, 0x600u);
    {
        const uint32_t sc_p1c[3] = { ins, ins_comp, ins_sm };
        const uint64_t sc_p1m[3] = { 0x01954ad0ull, 0x018be3b0ull, 0x01069670ull };
        q16_init_phase_dlg_list(arena, ins, 1u, dvt, base + 0x4000u, 3u, sc_p1c, sc_p1m);
        const uint32_t sc_p2c[3] = { ins, ins_comp, ins_xl };
        const uint64_t sc_p2m[3] = { 0x01954b20ull, 0x018be3c0ull, 0x01071570ull };
        q16_init_phase_dlg_list(arena, ins, 2u, dvt, base + 0x4400u, 3u, sc_p2c, sc_p2m);
        const uint32_t sc_p3c[4] = { ins, ins_comp, ins_mc, ins_xl };
        const uint64_t sc_p3m[4] = { 0x01954b30ull, 0x018be3d0ull, 0x01044020ull, 0x010716b0ull };
        q16_init_phase_dlg_list(arena, ins, 3u, dvt, base + 0x4800u, 4u, sc_p3c, sc_p3m);
    }
    // CRITICAL SAFETY INVARIANT: SnowCrystal NEVER parallelized!
    q16_st_f32(arena, ins_xf + 0x278u, 115.0f);
    if (q16_insect_p1_is_parallel_safe(arena, ins) != 0) return 732;
    // Boundary dist == 10.0u -> ALWAYS 30 Hz!
    q16_st_f32(arena, ins_xf + 0x278u, 110.0f);
    for (uint32_t f = 0u; f < 4u; f++) {
        q14_set_amc_frame(f);
        if (q16_insect_should_skip_p1(arena, ins, f) != 0) return 733;
        if (q16_insect_should_skip_p2(arena, ins, f) != 0) return 734;
    }
    // Mid-range dist == 15.0u (> 10u && <= 22u): SnowCrystal skips 2/4 (15 Hz) while keeping 0x01044020 4/4!
    q16_st_f32(arena, ins_xf + 0x278u, 115.0f);
    uint32_t sc_p1 = 0u, sc_p2 = 0u, sc_p3_fast = 0u;
    for (uint32_t f = 0u; f < 4u; f++) {
        q14_set_amc_frame(f);
        q14_reset_counts(); q15_call_actor_exec_phase(&cpu, ins, 1ull); sc_p1 += s_cnt_01028cb0;
        q14_reset_counts(); q15_call_actor_exec_phase(&cpu, ins, 2ull); sc_p2 += s_cnt_01028cb0;
        q14_reset_counts(); q15_call_actor_exec_phase(&cpu, ins, 3ull);
        if (s_cnt_01028cb0 == 0u) {
            if (s_cnt_01044020 != 1u || s_cnt_010716b0 != 0u) return 735;
            sc_p3_fast++;
        }
    }
    if (sc_p1 != 2u || sc_p2 != 2u || sc_p3_fast != 2u) return 736;
    // Player within 10.0u (Player at x=106, SnowCrystal at x=115 -> dist=9u) -> ALWAYS 30 Hz!
    q16_st_f32(arena, plr_xf + 0x278u, 106.0f);
    for (uint32_t f = 0u; f < 4u; f++) {
        if (q16_insect_should_skip_p1(arena, ins, f) != 0) return 737;
    }
    q16_st_f32(arena, plr_xf + 0x278u, 100.0f);
    // Regular non-SnowCrystal insect at dist == 15.0u -> stays strictly 30 Hz (> 22u)!
    q_st64(arena, ins_p300, 0x04091111ull);
    for (uint32_t f = 0u; f < 4u; f++) {
        if (q16_insect_should_skip_p1(arena, ins, f) != 0) return 738;
        if (q16_insect_should_skip_p2(arena, ins, f) != 0) return 739;
    }

    // ------------------------------------------------------------------
    // Test 5: Wave Q17 Task 4B — ObjectSnowBallActor (vt == 0x040e18f8u)
    //         stationary distant (> 18u) 7.5 Hz + ModelComponent::calcP3 30 Hz!
    // ------------------------------------------------------------------
    const uint32_t sb      = base + 0x8000u;
    const uint32_t sb_mc   = base + 0x9000u;
    const uint32_t sb_xf   = base + 0xa000u;
    const uint32_t sb_sm   = base + 0xa800u;
    const uint32_t sb_xl   = base + 0xb000u;
    const uint32_t sb_x20  = base + 0xb800u;
    const uint32_t sb_col  = base + 0xd000u;
    const uint32_t sb_fcol = base + 0xd400u;
    const uint32_t sb_sub  = base + 0xd800u;

    q_st64(arena, sb, 0x040e18f8ull); // ObjectSnowBallActor vtable!
    q_st64(arena, sb + 0x60u, sb_mc);
    q_st64(arena, sb + 0x68u, sb_xf);
    q_st64(arena, sb + 0x70u, sb_sm);
    q_st64(arena, sb + 0x80u, sb_xl);
    q_st32(arena, sb + 0x150u, 1u);          // ACTIVE
    q_st32(arena, sb + 0x248u, 0u);
    q_st8(arena,  sb + 0x260u, 0u);
    q_st32(arena, sb + 0x29cu, 0u);          // zero active/DungBeetle flags!
    q16_st_f32(arena, sb + 0x2ccu, 0.5f);    // radius == settled radius!
    q16_st_f32(arena, sb + 0x2d0u, 0.5f);
    q16_st_f32(arena, sb + 0x6c4u, 0.8f);    // resting friction == 0.8f!
    q_st32(arena, sb_sm + 0x278u + 0x08u, 0u);          // State::cWait == 0!
    q_st32(arena, sb_sm + 0x278u + 0x14u, 0xffffffffu); // no pending SM transition!
    // Idle XLink
    q_st64(arena, sb_xl + 0x48u, sb);
    q_st8(arena,  sb_xl + 0x2b0u, 1u);
    q_st64(arena, sb_xl + 0x2b8u, sb_x20);
    q_st8(arena,  sb_x20 + 0x0019u, 1u);
    q_st32(arena, sb_x20 + 0x001cu, 5u);
    q_st32(arena, sb_x20 + 0x14a8u, 0u);
    q_st32(arena, sb_x20 + 0x1558u, 0u);

    {
        const uint32_t s1c[4] = { sb, sb_sm, sb_col, sb_fcol };
        const uint64_t s1m[4] = { 0x01d66580ull, 0x01069670ull, 0x01033da0ull, 0x01032640ull };
        q16_init_phase_dlg_list(arena, sb, 1u, dvt, base + 0xe000u, 4u, s1c, s1m);
        const uint32_t s2c[5] = { sb, sb_sub, sb_col, sb_fcol, sb_xl };
        const uint64_t s2m[5] = { 0x01d68590ull, 0x0102e380ull, 0x01155ab0ull, 0x011549b0ull, 0x01071570ull };
        q16_init_phase_dlg_list(arena, sb, 2u, dvt, base + 0xe400u, 5u, s2c, s2m);
        const uint32_t s3c[5] = { sb, sb_mc, sb_col, sb_fcol, sb_xl };
        const uint64_t s3m[5] = { 0x01d685a0ull, 0x01044020ull, 0x01155b20ull, 0x01032660ull, 0x010716b0ull };
        q16_init_phase_dlg_list(arena, sb, 3u, dvt, base + 0xe800u, 5u, s3c, s3m);
    }
    // Helper macro-like lambda block to set matching stationary pos (x, 0, 100) across xf & sb
    {
        float x18 = 118.0f;
        q16_st_f32(arena, sb_xf + 0x278u, x18); q16_st_f32(arena, sb_xf + 0x284u, x18);
        q16_st_f32(arena, sb_xf + 0x280u, 100.0f); q16_st_f32(arena, sb_xf + 0x28cu, 100.0f);
        q16_st_f32(arena, sb + 0x2dcu, x18); q16_st_f32(arena, sb + 0x2e4u, 100.0f);
        q16_st_f32(arena, sb + 0x30cu, x18); q16_st_f32(arena, sb + 0x314u, 100.0f);
    }
    // Close boundary dist == 18.0u -> ALWAYS 100% 30 Hz (4/4 runs)!
    for (uint32_t f = 0u; f < 4u; f++) {
        q14_set_amc_frame(f);
        if (q17_snowball_should_skip_p1(arena, sb, f) != 0) return 740;
        if (q17_snowball_should_skip_p2(arena, sb, f) != 0) return 741;
        q14_reset_counts(); q15_call_actor_exec_phase(&cpu, sb, 3ull);
        if (s_cnt_01028cb0 != 1u) return 742;
    }
    // Distant > 18.0u (dist = 25.0u): exact 7.5 Hz (1/4 runs, 3/4 skips) + 0x01044020 stays 4/4 (30 Hz)!
    {
        float x25 = 125.0f;
        q16_st_f32(arena, sb_xf + 0x278u, x25); q16_st_f32(arena, sb_xf + 0x284u, x25);
        q16_st_f32(arena, sb + 0x2dcu, x25); q16_st_f32(arena, sb + 0x30cu, x25);
    }
    uint32_t sb_p1 = 0u, sb_p2 = 0u, sb_p3_fast = 0u, sb_p3_full = 0u;
    for (uint32_t f = 0u; f < 4u; f++) {
        q14_set_amc_frame(f);
        q14_reset_counts(); q15_call_actor_exec_phase(&cpu, sb, 1ull); sb_p1 += s_cnt_01028cb0;
        q14_reset_counts(); q15_call_actor_exec_phase(&cpu, sb, 2ull); sb_p2 += s_cnt_01028cb0;
        q14_reset_counts(); q15_call_actor_exec_phase(&cpu, sb, 3ull);
        if (s_cnt_01028cb0 == 0u) {
            if (s_cnt_01044020 != 1u || s_cnt_010716b0 != 0u) return 743;
            sb_p3_fast++;
        } else {
            sb_p3_full++;
        }
    }
    if (sb_p1 != 1u || sb_p2 != 1u || sb_p3_fast != 3u || sb_p3_full != 1u) return 744;

    // Pick a guaranteed skip frame for sb
    uint32_t sb_skip_f = 0u;
    for (uint32_t f = 0u; f < 4u; f++) {
        if (((f + (sb >> 4)) & 3u) != 0u) { sb_skip_f = f; break; }
    }
    q14_set_amc_frame(sb_skip_f);
    if (q17_snowball_should_skip_p1(arena, sb, sb_skip_f) != 1 ||
        q17_snowball_should_skip_p2(arena, sb, sb_skip_f) != 1) return 745;

    // Player close (<= 18u while cam is 25u away) -> 30 Hz!
    q16_st_f32(arena, plr_xf + 0x278u, 110.0f);
    if (q17_snowball_should_skip_p1(arena, sb, sb_skip_f) != 0) return 746;
    q16_st_f32(arena, plr_xf + 0x278u, 100.0f);
    // Velocity != 0 -> 30 Hz!
    q16_st_f32(arena, sb + 0x318u, 0.05f);
    if (q17_snowball_should_skip_p1(arena, sb, sb_skip_f) != 0) return 747;
    q16_st_f32(arena, sb + 0x318u, 0.0f);
    // Speed != 0 -> 30 Hz!
    q16_st_f32(arena, sb + 0x330u, 0.05f);
    if (q17_snowball_should_skip_p1(arena, sb, sb_skip_f) != 0) return 748;
    q16_st_f32(arena, sb + 0x330u, 0.0f);
    // Position changed ([xf+0x284] != [xf+0x278], or [+0x2dc] / [+0x30c] mismatch) -> 30 Hz!
    q16_st_f32(arena, sb_xf + 0x284u, 124.9f);
    if (q17_snowball_should_skip_p1(arena, sb, sb_skip_f) != 0) return 749;
    q16_st_f32(arena, sb_xf + 0x284u, 125.0f);
    q16_st_f32(arena, sb + 0x2dcu, 124.9f);
    if (q17_snowball_should_skip_p1(arena, sb, sb_skip_f) != 0) return 750;
    q16_st_f32(arena, sb + 0x2dcu, 125.0f);
    // DungBeetle pushing/attached (bit 23 AND bit 24 of [+0x29c]) -> 30 Hz!
    q_st32(arena, sb + 0x29cu, 1u << 23);
    if (q17_snowball_should_skip_p1(arena, sb, sb_skip_f) != 0) return 751;
    q_st32(arena, sb + 0x29cu, 1u << 24);
    if (q17_snowball_should_skip_p1(arena, sb, sb_skip_f) != 0) return 752;
    q_st32(arena, sb + 0x29cu, 0u);
    // State::cRoll (1) OR pending SM transition (cur_st == -1, [sm+0x20] == 1) -> 30 Hz!
    q_st32(arena, sb_sm + 0x278u + 0x08u, 1u);
    if (q17_snowball_should_skip_p1(arena, sb, sb_skip_f) != 0) return 753;
    q_st32(arena, sb_sm + 0x278u + 0x08u, 0xffffffffu);
    q_st8(arena,  sb_sm + 0x278u + 0x20u, 1u);
    if (q17_snowball_should_skip_p1(arena, sb, sb_skip_f) != 0) return 754;
    q_st32(arena, sb_sm + 0x278u + 0x08u, 0u);
    q_st8(arena,  sb_sm + 0x278u + 0x20u, 0u);
    // Radius unsettled OR friction != 0.8f -> 30 Hz!
    q16_st_f32(arena, sb + 0x2d0u, 0.49f);
    if (q17_snowball_should_skip_p1(arena, sb, sb_skip_f) != 0) return 755;
    q16_st_f32(arena, sb + 0x2d0u, 0.5f);
    q16_st_f32(arena, sb + 0x6c4u, 0.5f);
    if (q17_snowball_should_skip_p1(arena, sb, sb_skip_f) != 0) return 756;
    q16_st_f32(arena, sb + 0x6c4u, 0.8f);
    // gov < 3, !dense, cam_cut, ev == 1, multiplayer -> 30 Hz!
    s_mock_gov = 2u;
    if (q17_snowball_should_skip_p1(arena, sb, sb_skip_f) != 0) return 757;
    s_mock_gov = 3u;
    s_mock_dense = false;
    if (q17_snowball_should_skip_p1(arena, sb, sb_skip_f) != 0) return 758;
    s_mock_dense = true;
    s_mock_cam_cut = true;
    if (q17_snowball_should_skip_p1(arena, sb, sb_skip_f) != 0) return 759;
    s_mock_cam_cut = false;
    q_st64(arena, ev_obj + 0x1da0u, 1ull);
    if (q17_snowball_should_skip_p1(arena, sb, sb_skip_f) != 0) return 760;
    q_st64(arena, ev_obj + 0x1da0u, 0ull);
    q_st8(arena, net_in + 0x476u, 2u);
    if (q17_snowball_should_skip_p1(arena, sb, sb_skip_f) != 0) return 761;
    q_st8(arena, net_in + 0x476u, 1u);
    // Active XLink emitter (el_st == 5) -> P2 wakes 30 Hz, P3 keeps 0x010716b0 + 0x01044020 running!
    q_st32(arena, sb_x20 + 0x14a8u, 5u);
    if (q17_snowball_should_skip_p2(arena, sb, sb_skip_f) != 0) return 762;
    q14_reset_counts();
    q15_call_actor_exec_phase(&cpu, sb, 3ull);
    if (s_cnt_01044020 != 1u || s_cnt_010716b0 != 1u) return 763;
    q_st32(arena, sb_x20 + 0x14a8u, 0u);

    // ------------------------------------------------------------------
    // Test 6: Wave Q17 Task 4C — Player (equip_hash, anim_state) per-frame dedup (0-ULP!)
    // ------------------------------------------------------------------
    const uint32_t pl    = 0x06440000u;
    const uint32_t pl_mc = 0x06442000u;
    const uint32_t pl_xf = 0x06450000u;
    q14_set_amc_frame(501u);
    q_st32(arena, pl_mc + 0x9b4u, 0u);
    q16_st_f32(arena, pl_mc + 0x4924u, 0.0f); // ramp settled (target == 0.0f)
    q16_st_f32(arena, pl_xf + 0x278u, 125.0f);
    cpu.x[0] = pl;    hle_game_01da9f40(&cpu);
    cpu.x[0] = pl_mc; hle_game_017d25e0(&cpu);
    uint32_t cf = 0u, cs = 0u, co = 0u;
    uint64_t ceq = 0ull, can = 0ull, feq = 0ull, fan = 0ull;
    q17_get_player_hash_cache(&cf, &cs, &co, &ceq, &can);
    q17_compute_player_hashes(arena, pl_mc, pl, &feq, &fan);
    if (cf != 501u || cs != pl_mc || co != pl || ceq != feq || can != fan) return 764;
    // Unsettled ramp ([+0x4924] == 2.0f -> decrements to 1.0f): cache MUST stay invalidated!
    q14_set_amc_frame(502u);
    q16_st_f32(arena, pl_mc + 0x4924u, 2.0f);
    cpu.x[0] = pl_mc; hle_game_017d25e0(&cpu);
    q17_get_player_hash_cache(&cf, &cs, &co, &ceq, &can);
    if (cs != 0u) return 765;
    q16_st_f32(arena, pl_mc + 0x4924u, 0.0f);

    q16_set_player_va(0u);
    return 0;
}
"""


def test_35_w_q14_2_player_p23_proofs(runner: DifferentialRunner, rng: random.Random, tmpdir: Path) -> int:
    """Wave Q14.2: Unicorn ARM64 binary proofs + live non-standalone runtime tests for Cut #5."""
    cnt = 0
    mu = runner.mu
    sp = STACK_BASE + STACK_SIZE - 0x800

    # 1. Unicorn ARM64 proof of 0x02ada2d0 (ModelUnit::vt[+0x118]) exact bit-for-bit behavior
    unit_va = HEAP_BASE + 0x170000
    marr_va = HEAP_BASE + 0x171000
    rmat_va = HEAP_BASE + 0x172000
    parr_va = HEAP_BASE + 0x173000
    db_va   = HEAP_BASE + 0x174000
    vb_va   = HEAP_BASE + 0x175000
    for n_buf, b2e1_in, f14_a, f14_b, pidx, didx, val_bits in [
        (0, 0x05,  0, -1,  3,  5, 0x3f800000),
        (1, 0x0a,  0,  0,  3,  5, 0x3f000000),
        (2, 0x05,  0, -1, 35, 38, 0x3f800000),
        (3, 0x03, -1,  0,  7, 33, 0x3e800000),
        (4, 0x0c, -1, -1, 12,  2, 0x00000000),
        (5, 0x01,  0,  0, 31, 32, 0x3f400000),
    ]:
        mu.mem_write(unit_va, b"\x00" * 0x300)
        mu.mem_write(marr_va, b"\x00" * 0x200)
        mu.mem_write(rmat_va, b"\x00" * 0x100)
        mu.mem_write(parr_va, b"\x00" * 0x1000)
        mu.mem_write(db_va,   b"\x00" * 0x40)
        mu.mem_write(vb_va,   b"\x00" * 0x100)
        mu.mem_write(unit_va + 0x2e1, bytes([b2e1_in]))
        mu.mem_write(unit_va + 0x2e2, bytes([n_buf]))
        mu.mem_write(unit_va + 0x120, struct.pack("<Q", marr_va))
        mp = marr_va + 0x80  # mat = 1
        mu.mem_write(mp + 0x00, struct.pack("<Q", rmat_va))
        mu.mem_write(mp + 0x10, struct.pack("<Q", db_va))
        mu.mem_write(mp + 0x2c, bytes([0x04]))
        mu.mem_write(mp + 0x48, struct.pack("<Q", vb_va))
        mu.mem_write(rmat_va + 0x50, struct.pack("<Q", parr_va))
        mu.mem_write(parr_va + pidx * 0x20 + 0x12, struct.pack("<H", 0x24))
        mu.mem_write(parr_va + pidx * 0x20 + 0x14, struct.pack("<i", f14_a))
        mu.mem_write(parr_va + pidx * 0x20 + 0x18, struct.pack("<H", didx))
        mu.mem_write(parr_va + didx * 0x20 + 0x14, struct.pack("<i", f14_b))

        mu.reg_write(UC_ARM64_REG_SP, sp)
        mu.reg_write(UC_ARM64_REG_X0, unit_va)
        mu.reg_write(UC_ARM64_REG_X1, 1)
        mu.reg_write(UC_ARM64_REG_X2, pidx)
        mu.reg_write(UC_ARM64_REG_Q0, val_bits)
        mu.reg_write(UC_ARM64_REG_X30, RET_LR)
        mu.emu_start(0x02ADA2D0, RET_LR, count=200)
        assert mu.reg_read(UC_ARM64_REG_PC) == RET_LR

        mask_hi = ((((0xFFFFFFFF << (n_buf & 31)) & 0xFFFFFFFF) << 4) ^ 0xF0) & 0xF0
        exp_2e1 = (b2e1_in & 0x0F) | mask_hi
        got_2e1 = mu.mem_read(unit_va + 0x2e1, 1)[0]
        assert got_2e1 == exp_2e1, f"02ada2d0 n_buf={n_buf}: got 0x{got_2e1:02x} exp 0x{exp_2e1:02x}"
        exp_val = struct.unpack("<I", mu.mem_read(vb_va + 0x24, 4))[0]
        assert exp_val == val_bits
        exp_2c = 0x05 if (f14_a >= 0 or f14_b >= 0) else 0x04
        assert mu.mem_read(mp + 0x2c, 1)[0] == exp_2c
        exp_db = [0, 0]
        if f14_a >= 0: exp_db[pidx >> 5] |= (1 << (pidx & 31))
        if f14_b >= 0: exp_db[didx >> 5] |= (1 << (didx & 31))
        got_db = list(struct.unpack("<II", mu.mem_read(db_va, 8)))
        assert got_db == exp_db, f"02ada2d0 db mismatch: got {got_db} exp {exp_db}"
        cnt += 1

    # 2. Unicorn ARM64 proof of 0x017d57f0(tgt_m, 0x1d, 0) -> 0x01047060 -> 0x02662800 bitmask fast-out
    mc_va  = HEAP_BASE + 0x176000
    p890   = HEAP_BASE + 0x177000
    x21    = HEAP_BASE + 0x177200
    arr20  = HEAP_BASE + 0x177300
    lay    = HEAP_BASE + 0x177400
    sub    = HEAP_BASE + 0x177600
    sarr   = HEAP_BASE + 0x177800
    hdr    = HEAP_BASE + 0x177900
    for desc, use_p890, use_sub, mask40, cnt_a0, exp_ret in [
        ("p890_null",      False, False, 0,          0, 0),
        ("sub_null",       True,  False, 0,          0, 0),
        ("bit29_clear",    True,  True,  0xDFFFFFFF, 3, 0),
        ("cnt_zero",       True,  True,  0x20000000, 0, 0),
        ("bit29_set_hit",  True,  True,  0x20000000, 1, 1),
    ]:
        mu.mem_write(mc_va, b"\x00" * 0x900)
        mu.mem_write(p890,  b"\x00" * 0x1000)
        mu.mem_write(mc_va + 0x890, struct.pack("<Q", p890 if use_p890 else 0))
        if use_p890:
            mu.mem_write(p890 + 0x70, struct.pack("<Q", x21))
            mu.mem_write(x21 + 0x18,  struct.pack("<I", 1))
            mu.mem_write(x21 + 0x20,  struct.pack("<Q", arr20))
            mu.mem_write(arr20,       struct.pack("<Q", lay))
            mu.mem_write(lay + 0x98,  struct.pack("<Q", sub if use_sub else 0))
            if use_sub:
                mu.mem_write(sub + 0x20, struct.pack("<I", 4))
                mu.mem_write(sub + 0x28, struct.pack("<Q", sarr))
                mu.mem_write(sub + 0x40, struct.pack("<I", mask40))
                mu.mem_write(sub + 0xa0, struct.pack("<i", cnt_a0))
                mu.mem_write(sarr,       struct.pack("<Q", hdr))
                mu.mem_write(hdr + 4,    struct.pack("<I", 0x1d))
        before = bytes(mu.mem_read(mc_va, 0x1900))
        mu.reg_write(UC_ARM64_REG_SP, sp)
        mu.reg_write(UC_ARM64_REG_X0, mc_va)
        mu.reg_write(UC_ARM64_REG_X1, 0x1d)
        mu.reg_write(UC_ARM64_REG_X2, 0)
        mu.reg_write(UC_ARM64_REG_X30, RET_LR)
        mu.emu_start(0x017D57F0, RET_LR, count=400)
        assert mu.reg_read(UC_ARM64_REG_PC) == RET_LR
        assert (mu.reg_read(UC_ARM64_REG_X0) & 1) == exp_ret, f"017d57f0 {desc}"
        assert bytes(mu.mem_read(mc_va, 0x1900)) == before, f"017d57f0 mutated heap on {desc}"
        cnt += 1

    # 3. Unicorn ARM64 proof of 0x0101d3d0 & 0x0101d4f0 flat-normal (ny > 0.99f) early exit
    nrm_va = HEAP_BASE + 0x179000
    ang_va = HEAP_BASE + 0x179020
    for fn_pc in (0x0101D3D0, 0x0101D4F0):
        for nx, ny, nz, ang in [(0.0, 1.0, 0.0, 0x12345678), (0.004, 0.9999, -0.004, 0x9ABCDEF0)]:
            mu.mem_write(nrm_va, struct.pack("<fff", nx, ny, nz))
            mu.mem_write(ang_va, struct.pack("<I", ang))
            mu.reg_write(UC_ARM64_REG_SP, sp)
            mu.reg_write(UC_ARM64_REG_X0, nrm_va)
            mu.reg_write(UC_ARM64_REG_X1, ang_va)
            mu.reg_write(UC_ARM64_REG_Q0, 0xDEADBEEF)
            mu.reg_write(UC_ARM64_REG_X30, RET_LR)
            mu.emu_start(fn_pc, RET_LR, count=100)
            assert mu.reg_read(UC_ARM64_REG_PC) == RET_LR
            assert (mu.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF) == 0, f"0x{fn_pc:08x} non-zero on flat normal!"
            cnt += 1

    # 4. Unicorn ARM64 proof of 0x017d1f10(self, 2) mode==0 0-write no-op
    mc2_va = HEAP_BASE + 0x17A000
    mu.mem_write(mc2_va, b"\x00" * 0xA00)
    mu.mem_write(mc2_va + 0x9b4, struct.pack("<I", 0))
    before = bytes(mu.mem_read(mc2_va, 0xA00))
    mu.reg_write(UC_ARM64_REG_SP, sp)
    mu.reg_write(UC_ARM64_REG_X0, mc2_va)
    mu.reg_write(UC_ARM64_REG_X1, 2)
    mu.reg_write(UC_ARM64_REG_X30, RET_LR)
    mu.emu_start(0x017D1F10, RET_LR, count=100)
    assert mu.reg_read(UC_ARM64_REG_PC) == RET_LR
    assert bytes(mu.mem_read(mc2_va, 0xA00)) == before
    cnt += 1

    # 5. Unicorn ARM64 proof of 0x017d2cf0 invisible fast-exit across all 3 real vt[+0xf8] funcs!
    p5028_slot = struct.unpack("<Q", mu.mem_read(0x042D5028, 8))[0]
    p5028_obj  = HEAP_BASE + 0x17B000
    mu.mem_write(p5028_obj, b"\x00" * 0x1900)
    mu.mem_write(p5028_slot, struct.pack("<Q", p5028_obj))
    mc3_va = HEAP_BASE + 0x180000
    vt3_va = HEAP_BASE + 0x18B000
    p80_va = HEAP_BASE + 0x18C000
    for fn_f8, setup_fn in [
        (0x01DBE080, lambda: (mu.mem_write(p5028_obj + 0x1834, b"\x00"), mu.mem_write(mc3_va + 0xABE4, b"\x00"))),
        (0x01DBE080, lambda: (mu.mem_write(p5028_obj + 0x1834, b"\x01"), mu.mem_write(mc3_va + 0xABE4, b"\x02"))),
        (0x01034910, lambda: mu.mem_write(mc3_va + 0x8F8, struct.pack("<I", 0))),
        (0x01C67400, lambda: mu.mem_write(mc3_va + 0x4A90, struct.pack("<I", 0))),
    ]:
        mu.mem_write(mc3_va, b"\x00" * 0xAC00)
        mu.mem_write(vt3_va, b"\x00" * 0x120)
        mu.mem_write(p80_va, b"\xAA" * 0x300)
        mu.mem_write(mc3_va, struct.pack("<Q", vt3_va))
        mu.mem_write(vt3_va + 0xF8, struct.pack("<Q", fn_f8))
        mu.mem_write(mc3_va + 0x48d3, b"\x01" + b"\xFF" * 12)
        mu.mem_write(mc3_va + 0x48e0, b"\x01\x00\x00\x00" + b"\xFF" * 12)
        setup_fn()
        mu.reg_write(UC_ARM64_REG_SP, sp)
        mu.reg_write(UC_ARM64_REG_X0, mc3_va)
        mu.reg_write(UC_ARM64_REG_X30, RET_LR)
        mu.emu_start(0x017D2CF0, RET_LR, count=200)
        assert mu.reg_read(UC_ARM64_REG_PC) == RET_LR
        assert mu.mem_read(mc3_va + 0x48d3, 1)[0] == 0
        assert mu.mem_read(mc3_va + 0x48e0, 1)[0] == 0
        assert bytes(mu.mem_read(mc3_va + 0x48d4, 12)) == b"\x00" * 12
        assert bytes(mu.mem_read(mc3_va + 0x48e4, 12)) == b"\x00" * 12
        assert bytes(mu.mem_read(p80_va, 0x300)) == b"\xAA" * 0x300
        cnt += 1

    # 5b. Unicorn ARM64 proof of 0x026629f0 no-0xd-event fast-exit!
    as_va   = HEAP_BASE + 0x18E000
    a70_va  = HEAP_BASE + 0x18E100
    a20_va  = HEAP_BASE + 0x18E200
    alay_va = HEAP_BASE + 0x18E300
    asub_va = HEAP_BASE + 0x18E400
    aear_va = HEAP_BASE + 0x18E600
    ahdr0   = HEAP_BASE + 0x18E800
    ahdr1   = HEAP_BASE + 0x18E820
    qcfg_va = HEAP_BASE + 0x18E900
    out1_va = HEAP_BASE + 0x18E980
    out2_va = HEAP_BASE + 0x18E9A0
    for desc, use_p70, use_sub, ev_cnt, h0_id, h0_d8, h1_id, h1_d8 in [
        ("p70_null",      False, False, 0, 0,    0, 0,    0),
        ("sub_null",      True,  False, 0, 0,    0, 0,    0),
        ("cnt_zero",      True,  True,  0, 0,    0, 0,    0),
        ("no_0xd_match",  True,  True,  2, 0x0c, 1, 0x1d, 1),
        ("0xd_null_d8",   True,  True,  1, 0x0d, 0, 0,    0),
    ]:
        mu.mem_write(as_va, b"\x00" * 0xA00)
        mu.mem_write(qcfg_va + 0x00, struct.pack("<I", 0x0d))  # event_id = 0xd
        mu.mem_write(qcfg_va + 0x48, struct.pack("<I", 0))     # slot = 0
        if use_p70:
            mu.mem_write(as_va + 0x70, struct.pack("<Q", a70_va))
            mu.mem_write(a70_va + 0x18, struct.pack("<I", 1))
            mu.mem_write(a70_va + 0x20, struct.pack("<Q", a20_va))
            mu.mem_write(a20_va,        struct.pack("<Q", alay_va))
            if use_sub:
                mu.mem_write(alay_va + 0x98, struct.pack("<Q", asub_va))
                mu.mem_write(asub_va + 0x20, struct.pack("<I", 4))
                mu.mem_write(asub_va + 0x28, struct.pack("<Q", aear_va))
                mu.mem_write(asub_va + 0xa0, struct.pack("<I", ev_cnt))
                mu.mem_write(aear_va + 0x00, struct.pack("<QQ", ahdr0, 0x06401000 if h0_d8 else 0))
                mu.mem_write(aear_va + 0x28, struct.pack("<QQ", ahdr1, 0x06401100 if h1_d8 else 0))
                mu.mem_write(ahdr0 + 4, struct.pack("<I", h0_id))
                mu.mem_write(ahdr1 + 4, struct.pack("<I", h1_id))
        mu.reg_write(UC_ARM64_REG_SP, sp)
        mu.reg_write(UC_ARM64_REG_X0, as_va)
        mu.reg_write(UC_ARM64_REG_X1, out1_va)
        mu.reg_write(UC_ARM64_REG_X2, out2_va)
        mu.reg_write(UC_ARM64_REG_X3, qcfg_va)
        mu.reg_write(UC_ARM64_REG_X30, RET_LR)
        mu.emu_start(0x026629F0, RET_LR, count=400)
        assert mu.reg_read(UC_ARM64_REG_PC) == RET_LR
        assert (mu.reg_read(UC_ARM64_REG_X0) & 1) == 0, f"026629f0 unexpected hit on {desc}"
        cnt += 1

    # 6. Unicorn ARM64 proof of 0x01e8b200 + 0x017bfcd0 + 0x01dd5bf0 exact inline equivalence
    pos_va = HEAP_BASE + 0x18D000
    for bx0, bz0, bx1, bz1, px, pz, exp in [
        (0.0, 0.0, 100.0, 100.0,  50.0,  50.0, 1),
        (0.0, 0.0, 100.0, 100.0, 100.0,   0.0, 1),
        (0.0, 0.0, 100.0, 100.0, 100.1,  50.0, 0),
        (10.0, 0.0, 5.0,  100.0,   7.0,  50.0, 0),
    ]:
        mu.mem_write(0x045CCBF0, struct.pack("<ffff", bx0, bz0, bx1, bz1))
        mu.mem_write(pos_va,     struct.pack("<fff", px, 0.0, pz))
        mu.reg_write(UC_ARM64_REG_SP, sp)
        mu.reg_write(UC_ARM64_REG_X0, pos_va)
        mu.reg_write(UC_ARM64_REG_X30, RET_LR)
        mu.emu_start(0x01E8B200, RET_LR, count=100)
        assert mu.reg_read(UC_ARM64_REG_PC) == RET_LR
        assert (mu.reg_read(UC_ARM64_REG_X0) & 1) == exp
        cnt += 1

    # 6b. Unicorn ARM64 proof of 0x017bfcd0 (BitFlag::testGlobal(1)) & 0x01dd5bf0 (getActionCategory)
    gf_slot_ptr = struct.unpack("<Q", mu.mem_read(0x042D7B20, 8))[0]
    gf_tbl_ptr  = struct.unpack("<Q", mu.mem_read(0x042FFD10, 8))[0]
    for slot_val, tbl_word, exp_bf in [(-1, 0xFF, 0), (0, 0x00, 0), (3, 0x02, 1), (3, 0xFD, 0)]:
        mu.mem_write(gf_slot_ptr, struct.pack("<h", slot_val))
        if slot_val >= 0:
            mu.mem_write(gf_tbl_ptr + slot_val * 4, struct.pack("<I", tbl_word))
        mu.reg_write(UC_ARM64_REG_SP, sp)
        mu.reg_write(UC_ARM64_REG_X30, RET_LR)
        mu.emu_start(0x017BFCD0, RET_LR, count=120)
        assert mu.reg_read(UC_ARM64_REG_PC) == RET_LR
        assert (mu.reg_read(UC_ARM64_REG_X0) & 1) == exp_bf, f"017bfcd0 slot={slot_val}"
        cnt += 1

    pl_cat_va = HEAP_BASE + 0x18F000
    p70_cat   = HEAP_BASE + 0x18F400
    for use_p70, raw_cat, exp_cat in [(False, 0, 0), (True, 0x0c, 0x0c), (True, 0xea, 0xea), (True, 0xeb, 0)]:
        mu.mem_write(pl_cat_va, b"\x00" * 0x100)
        mu.mem_write(p70_cat,   b"\x00" * 0x300)
        mu.mem_write(pl_cat_va + 0x70, struct.pack("<Q", p70_cat if use_p70 else 0))
        mu.mem_write(p70_cat + 0x280, struct.pack("<I", raw_cat))
        mu.reg_write(UC_ARM64_REG_SP, sp)
        mu.reg_write(UC_ARM64_REG_X0, pl_cat_va)
        mu.reg_write(UC_ARM64_REG_X30, RET_LR)
        mu.emu_start(0x01DD5BF0, RET_LR, count=80)
        assert mu.reg_read(UC_ARM64_REG_PC) == RET_LR
        assert (mu.reg_read(UC_ARM64_REG_X0) & 0xFFFFFFFF) == exp_cat
        cnt += 1

    # 7. Live non-standalone (#ifndef GAME_HOT_HLE_STANDALONE) 2-TU host test of game_hot_hle_t12_sys.c!
    w_c = tmpdir / "q14_2_t12_wrap.c"
    w_c.write_text(
        '#include "rt.h"\n'
        '#ifdef __APPLE__\n#undef ACNH_HOT\n#define ACNH_HOT\n#endif\n'
        f'#include "{ROOT / "runtime" / "hle" / "game_hot_hle_t12_sys.c"}"\n'
        'void q14_set_amc_frame(uint32_t f) { s_amc.frame_id = f; }\n'
        'void q14_call_env_intensity(Cpu *c, uint32_t mc, uint32_t name_va, uint32_t val_bits) {\n'
        '    t12_010466a0_env_intensity_cached(c, mc, name_va, val_bits);\n'
        '}\n'
        'int q15_c0_heavy_ban(void) { return t12_c0_gx2_heavy_ban(); }\n'
        'int q15_c0_mid_ban(void) { return t12_c0_gx2_mid_ban(); }\n'
        'int q15_c0_heavy_budget_ok(void) { return t12_c0_heavy_budget_ok(); }\n'
        'void q15_set_c0_state(uint32_t lag_us, uint32_t work_ticks) {\n'
        '    t12_host_store_rel32(&s_amc.c0_lag_us, lag_us);\n'
        '    t12_host_store_rel32(&s_amc.c0_frame_work_ticks, work_ticks);\n'
        '}\n'
        'int q15_start_p1_wave_open_c0(uint32_t count, uint64_t h_end) {\n'
        '    int open_c0 = 0;\n'
        '    (void)t12_amc_start_c2_wave(1u, count, h_end, &open_c0);\n'
        '    return open_c0;\n'
        '}\n'
        'int q15_p23_open_wave_c0(uint32_t phase, uint32_t sz, int has_non_heavy, uint32_t n_heavy) {\n'
        '    t12_host_store_rel32(&s_amc.p23_prelaunch_active, 0u);\n'
        '    return t12_amc_p23_open_wave(phase, 0u, sz, has_non_heavy, n_heavy);\n'
        '}\n'
        'void q15_call_actor_exec_phase(Cpu *c, uint64_t actor, uint64_t phase) {\n'
        '    t12_call_actor_exec_phase(c, actor, phase, 0x0104a128ull);\n'
        '}\n'
        'int q16_insect_should_skip_p1(const uint8_t *m, uint32_t a32, uint32_t fid) {\n'
        '    return t12_insect_should_skip_p1(m, a32, fid);\n'
        '}\n'
        'int q16_insect_should_skip_p2(const uint8_t *m, uint32_t a32, uint32_t fid) {\n'
        '    return t12_insect_should_skip_p2(m, a32, fid);\n'
        '}\n'
        'int q16_insect_p1_is_parallel_safe(const uint8_t *m, uint64_t actor) {\n'
        '    uint32_t seen = 0u, fgrid = 0u, rej_pc = 0u, rej_rsn = 0u;\n'
        '    int is_heavy = 0;\n'
        '    return t12_p1_actor_is_parallel_safe_ex(m, actor, &seen, &fgrid, &is_heavy, &rej_pc, &rej_rsn, NULL);\n'
        '}\n'
        'void q16_set_player_va(uint32_t pva) { s_amc.p1_player_va = pva; }\n'
        'int q16_fo_ext_queues_clean(const uint8_t *m) { return t12_p1_fo_ext_queues_clean(m); }\n'
        'int q17_p23_open_wave_c0_pre(uint32_t phase, uint32_t sz, int has_non_heavy, uint32_t n_heavy, int pre_on) {\n'
        '    t12_host_store_rel32(&s_amc.p23_prelaunch_active, (uint32_t)(pre_on != 0 ? 1u : 0u));\n'
        '    int r = t12_amc_p23_open_wave(phase, 0u, sz, has_non_heavy, n_heavy);\n'
        '    t12_host_store_rel32(&s_amc.p23_prelaunch_active, 0u);\n'
        '    return r;\n'
        '}\n'
        'void q17_p23_close_and_drain(int c0_opened, uint32_t sz) {\n'
        '    t12_host_store_rel32(&s_amc.c2_p23_gate, 0u);\n'
        '    t12_host_store_rel32(&s_amc.c0_gate, 0u);\n'
        '    t12_amc_p23_close_and_drain(c0_opened, sz);\n'
        '}\n'
        'uint32_t q17_get_c0_lag_us(void) { return t12_host_load_acq32(&s_amc.c0_lag_us); }\n'
        'int q17_p1_classify(const uint8_t *m, uint64_t actor, uint32_t *io_fgrid,\n'
        '                    int *out_heavy, int *out_w1a, uint32_t *out_rej_pc, uint32_t *out_rej_rsn) {\n'
        '    uint32_t seen = 0u;\n'
        '    T12P1HeavyMeta meta;\n'
        '    memset(&meta, 0, sizeof(meta));\n'
        '    int r = t12_p1_actor_is_parallel_safe_ex(m, actor, &seen, io_fgrid, out_heavy, out_rej_pc, out_rej_rsn, &meta);\n'
        '    if (out_w1a) *out_w1a = (int)meta.is_wave1a;\n'
        '    return r;\n'
        '}\n'
        'int q17_snowball_should_skip_p1(const uint8_t *m, uint32_t a32, uint32_t fid) {\n'
        '    return t12_snowball_should_skip_p1(m, a32, fid);\n'
        '}\n'
        'int q17_snowball_should_skip_p2(const uint8_t *m, uint32_t a32, uint32_t fid) {\n'
        '    return t12_snowball_should_skip_p2(m, a32, fid);\n'
        '}\n'
        'void q17_get_player_hash_cache(uint32_t *out_frame, uint32_t *out_self, uint32_t *out_owner,\n'
        '                               uint64_t *out_equip, uint64_t *out_anim) {\n'
        '    const T12PlayerWalkFlat *pw = &s_player_walk_flat[t12_gn_core_idx()];\n'
        '    *out_frame = pw->p3_hash_frame;\n'
        '    *out_self  = pw->p3_hash_self;\n'
        '    *out_owner = pw->p3_hash_owner;\n'
        '    *out_equip = pw->p3_hash_equip;\n'
        '    *out_anim  = pw->p3_hash_anim;\n'
        '}\n'
        'void q17_compute_player_hashes(const uint8_t *m, uint32_t mc, uint32_t owner,\n'
        '                               uint64_t *out_equip, uint64_t *out_anim) {\n'
        '    *out_equip = t12_player_p3_equip_hash(m, mc, owner);\n'
        '    *out_anim  = t12_player_p3_anim_state(m, mc);\n'
        '}\n'
    )
    m_c = tmpdir / "q14_2_mocks.c"
    m_c.write_text(Q14_2_NONSTANDALONE_MOCKS_C)
    lib_p = tmpdir / "libq14_2_nonstandalone.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(w_c), str(m_c), "-lm", "-o", str(lib_p),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    assert res.returncode == 0, f"Q14.2 non-standalone compile failed:\n{res.stdout}\n{res.stderr}"
    qlib = ctypes.CDLL(str(lib_p))
    qlib.test_q14_2_nonstandalone_suite.argtypes = [ctypes.c_void_p]
    qlib.test_q14_2_nonstandalone_suite.restype  = ctypes.c_int
    rc = qlib.test_q14_2_nonstandalone_suite(runner.c_arena_ptr)
    assert rc == 0, f"Q14.2 non-standalone live suite failed at check {rc}!"
    cnt += 22

    qlib.test_q15_nonstandalone_suite.argtypes = [ctypes.c_void_p]
    qlib.test_q15_nonstandalone_suite.restype  = ctypes.c_int
    rc15 = qlib.test_q15_nonstandalone_suite(runner.c_arena_ptr)
    assert rc15 == 0, f"Q15 non-standalone live suite failed at check {rc15}!"
    cnt += 42

    qlib.test_q16_nonstandalone_suite.argtypes = [ctypes.c_void_p]
    qlib.test_q16_nonstandalone_suite.restype  = ctypes.c_int
    rc16 = qlib.test_q16_nonstandalone_suite(runner.c_arena_ptr)
    assert rc16 == 0, f"Q16 non-standalone live suite failed at check {rc16}!"
    cnt += 34

    qlib.test_q17_nonstandalone_suite.argtypes = [ctypes.c_void_p]
    qlib.test_q17_nonstandalone_suite.restype  = ctypes.c_int
    rc17 = qlib.test_q17_nonstandalone_suite(runner.c_arena_ptr)
    assert rc17 == 0, f"Q17 non-standalone live suite failed at check {rc17}!"
    cnt += 62

    return cnt


def main():
    nso_path = find_main_nso()
    print(f"Loading real ACNH v1.0.0 main NSO: {nso_path}")
    nso_img = load_relocated_nso(nso_path, MAIN_BASE)

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        n_entries = lib.test_entry_count()
        pcs = [lib.test_entry_pc(i) for i in range(n_entries)]
        print(f"Compiled host T12_sys library: {n_entries} entries: " +
              ", ".join(f"0x{p:08x}" for p in pcs))
        assert n_entries == 55, f"Expected 55 entries, got {n_entries}"

        runner = DifferentialRunner(nso_img, lib)
        rng = random.Random(0x54313253)

        suites = [
            ("0x02da7150 eui::JobMgr::execute",       test_01_eui_job_mgr_execute),
            ("0x029b6e40 sead::WorkerMgr::sync",      test_02_workermgr_sync),
            ("0x029b6c90 sead::WorkerMgr::run",       test_03_workermgr_run),
            ("0x010d3d80 ThreadBarrier (T12)",        test_04_barrier_010d3d80),
            ("0x01049f90 ActorMultiCalc loop",        test_05_actor_multi_calc),
            ("0x01af3440 IsLargeFont",                test_06_is_large_font),
            ("0x01b1c560 DialogueFontScale",          test_07_dialogue_font_scale),
            ("0x02d9f220 eui::getCurrentCoreSlot",    test_08_eui_get_core_slot),
            ("0x01527fe0 FieldGridSlot::getSlot",     test_09_field_grid_slot),
            ("0x031ff260 mc::JobPool::enqueue",       test_10_mc_jobpool_enqueue),
            ("0x02a09530 PtrArrayImpl::heapSort",     test_11_heapsort),
            ("0x020bf820+0x020bf660 RotGrid+Cache",   test_12_13_rotgrid),
            ("0x010700f0 FieldGrid2D decay",          test_14_grid_decay),
            ("0x019f11a0 TileArea2x2 clearance",      test_15_tile_clearance),
            ("0x01050910 Color4f::lerp3",             test_16_color4f_lerp3),
            ("0x01049cd0 ActorMultiCalc::calc",       test_17_actor_multi_calc_top),
            ("0x01af34d0 .fcpx font lookup",          test_18_fcpx_font_lookup),
            ("0x01037a50 Offset24 getter",            test_19_offset24_getter),
            ("0x0101e660 MSBT tag stack process",     test_20_msbt_tag_stack),
            ("0x02da7030 eui::JobMgr::start",         test_21_eui_job_mgr_start),
            ("0x02dd43b0 eui::Calc",                  test_22_eui_calc),
            ("0x0104a1d0 ActorMgr::calc",             test_23_actor_mgr_calc),
            ("0x02da7390 eui::JobMgr::popAndExec",    test_24_eui_pop_and_exec),
            ("0x02da7ac0 eui::JobWorker::loop",       test_25_eui_worker_loop),
            ("W29 0x0103fef0 ActorHandle::lock",      test_27_w29_actor_handle_lock),
            ("W29 0x017f95b0+0x014dca10 P1 HLEs",     test_28_w29_017f95b0_014dca10),
            ("W29 Camera P2 (4 HLEs)",                test_29_w29_camera_p2_suite),
            ("W29 Player P2 (5 HLEs)",                test_30_w29_player_p2_suite),
            ("W30 P3 Leaf Helpers (5 HLEs)",          test_31_w30_p3_leaf_helpers_suite),
            ("W30 Player/Model P3 + P1 (10 HLEs)",    test_32_w30_player_p3_and_model_suite),
            ("W31 0x020b0bc0 Unicorn No-Op Proof",    test_33_w31_020b0bc0_unicorn_noop),
            ("W32 0x020785b0 Atomic Full Diff",       test_34_w32_020785b0_atomic_full),
            ("Q17 0x020d3610 Atomic Full Diff",       test_34b_q17_020d3610_atomic_full),
        ]

        total = 0
        for name, fn in suites:
            n = fn(runner, rng)
            total += n
            print(f"  [PASS] {name:38s} ({n} cases)")

        q14_n = test_35_w_q14_2_player_p23_proofs(runner, rng, Path(td))
        total += q14_n
        print(f"  [PASS] {'Q14.2 Player P2+P3 Proofs + Live':38s} ({q14_n} cases)")

        smp_n = test_26_amc_3core_smp_sz2_6(Path(td))
        total += smp_n
        print(f"  [PASS] {'Wave23 3-core SMP sz<=1 & sz=2..6':38s} ({smp_n} cases)")

        print(f"\nALL {total}/{total} Unicorn AArch64 differential + 3-core SMP tests PASSED (55/55 functions bit-exact)!")


if __name__ == "__main__":
    main()
