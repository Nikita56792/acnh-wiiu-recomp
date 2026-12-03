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
    Path("../game/decrypted/"
         "bd68bf29c8500e9c88ca844e1a6f77e8/0/main"),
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

WiiuMutex *wiiu_mutex_create(void) {
    WiiuMutex *m = (WiiuMutex *)calloc(1, sizeof(*m));
    pthread_mutex_init(&m->m, NULL);
    return m;
}
void wiiu_mutex_lock(WiiuMutex *m)   { pthread_mutex_lock(&m->m); }
void wiiu_mutex_unlock(WiiuMutex *m) { pthread_mutex_unlock(&m->m); }

WiiuCond *wiiu_cond_create(void) {
    WiiuCond *cv = (WiiuCond *)calloc(1, sizeof(*cv));
    pthread_cond_init(&cv->c, NULL);
    return cv;
}
void wiiu_cond_broadcast(WiiuCond *cv) { pthread_cond_broadcast(&cv->c); }
bool wiiu_cond_timedwait_ns(WiiuCond *cv, WiiuMutex *m, uint64_t timeout_ns) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t ns = (uint64_t)ts.tv_nsec + timeout_ns;
    ts.tv_sec  += (time_t)(ns / 1000000000ull);
    ts.tv_nsec  = (long)(ns % 1000000000ull);
    return pthread_cond_timedwait(&cv->c, &m->m, &ts) == 0;
}

static __thread int s_sim_core = 1;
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

void hle_sead_cs_lock(Cpu *c)            { (void)c; }
void hle_sead_cs_unlock(Cpu *c)          { (void)c; }
void hle_nn_os_wait_light_event(Cpu *c)  { (void)c; }
void hle_nn_os_signal_light_event(Cpu *c){ (void)c; }
void hle_nn_os_clear_light_event(Cpu *c) { (void)c; }
void hle_sead_event_wait_timed(Cpu *c)   { (void)c; }
void hle_sead_mq_push(Cpu *c)            { (void)c; }
void hle_game_029b7460(Cpu *c)           { (void)c; }
void hle_game_029b6550(Cpu *c)           { (void)c; }
void hle_game_019f2ad0(Cpu *c)           { (void)c; }
void hle_game_031ff0e0(Cpu *c)           { (void)c; }
void acnh_p1_prof_begin(const Cpu *c)    { (void)c; }
void acnh_p1_prof_end(uint64_t ns)       { (void)ns; }
volatile uint32_t g_gx2_replaying = 0u;
uint32_t t10_worker_latch_try_wake(uint32_t worker_va) { (void)worker_va; return 0u; }

// ---- Real 3-thread ActorMultiCalc SMP test state ----
#define MAX_SMP_ACTORS 256
#define MAX_SMP_GROUPS 64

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
    // 40-actor group with 2 heavy actors (300 us) placed at the VERY END (indices 38 & 39).
    // Frame 0 detects them as heavy; Frames 1..3 verify LPT promotes them to front (low start seq)
    // and Core 0 claims light actors from the back (0 heavy hits on Core 0)!
    uint32_t gsizes[3] = { 1u, 40u, 1u };
    s_heavy_mask_idx0 = 39u; // index 38 in group 1 (global idx 1 + 38 = 39)
    s_heavy_mask_idx1 = 40u; // index 39 in group 1 (global idx 1 + 39 = 40)
    s_heavy_sleep_ns  = 300000u; // 300 us > 120 us threshold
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

    // Frames 1..3: measure LPT heavy-first placement & Core-0 back-claiming
    memset((void *)s_heavy_core_hits, 0, sizeof(s_heavy_core_hits));
    s_core0_light_hits = 0u;
    uint32_t max_seq = 0u;
    for (uint32_t f = 0u; f < 3u; f++) {
        uint32_t e = 0u;
        rc = test_run_amc_smp(gsizes, 3u, 1u, &wk26, &wk1, &e);
        errs += e;
        if (rc != 0) break;
        for (uint32_t p = 2u; p <= 3u; p++) {
            for (uint32_t h = 0u; h < 2u; h++) {
                uint32_t sq = s_heavy_start_seq[p][h];
                if (sq > max_seq) max_seq = sq;
            }
        }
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
    *out_max_heavy_seq = max_seq;
    *out_heavy_on_c0   = s_heavy_core_hits[2][0] + s_heavy_core_hits[3][0];
    *out_c0_light_hits = s_core0_light_hits;
    *out_order_errors  = errs;
    return rc;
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
    )
    lib_path = tmpdir / "libgame_hot_hle_t12_sys_smp.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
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
    return lib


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

    for idx_val in (0xFFFFFFFF, 0, 5):
        runner.w32(fo_va + 0x28C, idx_val)
        def _noop(ctx, _pc): pass
        runner.run_diff(
            0x020785B0,
            args_x=(fo_va,),
            stubs={} if idx_val == 0xFFFFFFFF else {0x020783E0: _wrap_stub(_noop, 1)},
            check_mem=[],
            label=f"020785b0_v{idx_val:x}",
        )
        cnt += 1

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
        assert n_entries == 54, f"Expected 54 entries, got {n_entries}"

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
        ]

        total = 0
        for name, fn in suites:
            n = fn(runner, rng)
            total += n
            print(f"  [PASS] {name:38s} ({n} cases)")

        smp_n = test_26_amc_3core_smp_sz2_6(Path(td))
        total += smp_n
        print(f"  [PASS] {'Wave23 3-core SMP sz<=1 & sz=2..6':38s} ({smp_n} cases)")

        print(f"\nALL {total}/{total} Unicorn AArch64 differential + 3-core SMP tests PASSED (54/54 functions bit-exact)!")


if __name__ == "__main__":
    main()
