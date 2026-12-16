#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for
runtime/hle/game_hot_hle_t13_fld.c:
  1. 0x01162dc0: 4-Point Ground-Attribute Sampler (runs REAL 0x01181cd0, 0x0152b5a0, 0x0118b570, 0x01880740 in Unicorn)
  2. 0x0176d7e0: Env UBO Uploader (runs REAL 0x029daa30, 0x029dad00, 0x029da180, 0x029c3a70 in Unicorn; tests fast & slow paths)
  3. 0x02adc4e0: gsys::IModelProcedural draw/bind (runs REAL 0x02ae7030, 0x029dad00 in Unicorn; all branches + 100 fuzz cases)
  4. 0x01667700: Field draw list wrapper (runs REAL 0x0175e250 in Unicorn; all pass/g140/bounds cases)
  5. 0x025c0760: NPC/Field ground-attribute query (runs REAL 0x01162dc0, 0x0152b340, 0x0152b3e0, 0x01186960, 0x01186a00, 0x01186a20 in Unicorn)
"""
import os
import ctypes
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
    UC_ARM64_REG_SP, UC_ARM64_REG_PC, UC_ARM64_REG_CPACR_EL1,
    UC_ARM64_REG_S0, UC_ARM64_REG_S1,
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
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"
#include "game_hot_hle_t13_fld.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t13_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_t13_fld_entries(&n);
    return n;
}
"""


def compile_shared_lib(tmpdir: Path) -> ctypes.CDLL:
    harness_c = tmpdir / "harness.c"
    harness_c.write_text(HARNESS_C)
    so_path = tmpdir / "libt13_fld.dylib"
    cmd = [
        "clang", "-shared", "-fPIC", "-O2",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function",
        str(harness_c),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t13_fld.c"),
        "-o", str(so_path),
    ]
    subprocess.run(cmd, check=True)
    lib = ctypes.CDLL(str(so_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    lib.test_t13_count.restype = ctypes.c_uint32
    for name in [
        "hle_game_01162dc0",
        "hle_game_0176d7e0",
        "hle_game_02adc4e0",
        "hle_game_01667700",
        "hle_game_025c0760",
        "hle_game_02951f30",
        "hle_game_02adf390",
        "hle_game_02adcbf0",
        "hle_game_02adf3e0",
    ]:
        fn = getattr(lib, name)
        fn.argtypes = [ctypes.POINTER(Cpu)]
        fn.restype = None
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


UC_ARG_REGS = [
    UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
    UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
]
UC_CALLEE_SAVED = [
    UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
    UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
    UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
]


class Harness:
    def __init__(self, main_nso: Path, lib: ctypes.CDLL):
        self.lib = lib
        self.main_img_clean, self.main_img_size = load_relocated_nso(main_nso, MAIN_BASE)

        self.host_mem = (ctypes.c_uint8 * ARENA_SIZE)()
        self.host_mem_ptr = ctypes.addressof(self.host_mem)
        ctypes.memmove(self.host_mem_ptr + MAIN_BASE, self.main_img_clean, self.main_img_size)

        self.mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.mu.mem_map(RET_LR, 0x1000, UC_PROT_ALL)
        self.mu.mem_map(STUB_BASE, 0x10000, UC_PROT_ALL)
        self.mu.mem_map(MAIN_BASE, self.main_img_size, UC_PROT_ALL)
        self.mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.mu.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        self.mu.mem_write(RET_LR, ARM64_RET_INSN)
        self.mu.mem_write(MAIN_BASE, self.main_img_clean)

        # Fill STUB_BASE with RET instructions so any stub address cleanly returns
        self.mu.mem_write(STUB_BASE, ARM64_RET_INSN * (0x10000 // 4))

        self.active_stubs: dict[int, callable] = {}
        self.uc_trace: list = []
        self.c_trace: list = []
        self._cur_cpu = None

        self.mu.hook_add(UC_HOOK_CODE, self._uc_hook)
        self._c_cb_ref = GUEST_CALL_CB(self._c_guest_call)
        self.lib.test_set_guest_callback(self._c_cb_ref)

    def reset_heap_and_globals(self, extra_patches: dict[int, bytes] | None = None):
        # Zero heap & stack
        zeros_heap = bytes(HEAP_SIZE)
        zeros_stack = bytes(STACK_SIZE)
        ctypes.memset(self.host_mem_ptr + HEAP_BASE, 0, HEAP_SIZE)
        ctypes.memset(self.host_mem_ptr + STACK_BASE, 0, STACK_SIZE)
        self.mu.mem_write(HEAP_BASE, zeros_heap)
        self.mu.mem_write(STACK_BASE, zeros_stack)
        if extra_patches:
            for addr, data in extra_patches.items():
                self.write_both(addr, data)

    def write_both(self, addr: int, data: bytes):
        ctypes.memmove(self.host_mem_ptr + addr, data, len(data))
        self.mu.mem_write(addr, data)

    def write_u8(self, addr: int, v: int):
        self.write_both(addr, struct.pack("<B", v & 0xFF))

    def write_u16(self, addr: int, v: int):
        self.write_both(addr, struct.pack("<H", v & 0xFFFF))

    def write_u32(self, addr: int, v: int):
        self.write_both(addr, struct.pack("<I", v & 0xFFFFFFFF))

    def write_u64(self, addr: int, v: int):
        self.write_both(addr, struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF))

    def read_uc(self, addr: int, size: int) -> bytes:
        return bytes(self.mu.mem_read(addr, size))

    def read_c(self, addr: int, size: int) -> bytes:
        return bytes(ctypes.string_at(self.host_mem_ptr + addr, size))

    def _uc_hook(self, uc, address, size, user_data):
        fn = self.active_stubs.get(address)
        if fn is None:
            return
        args = [uc.reg_read(r) for r in UC_ARG_REGS]
        ret = fn(self, "uc", address, args)
        if ret is not None:
            uc.reg_write(UC_ARM64_REG_X0, ret & 0xFFFFFFFFFFFFFFFF)
        # Return immediately to LR
        lr = uc.reg_read(UC_ARM64_REG_X30)
        uc.reg_write(UC_ARM64_REG_PC, lr)

    def read_sreg_u32(self, side: str, idx: int) -> int:
        if side == "uc":
            reg = UC_ARM64_REG_S0 if idx == 0 else UC_ARM64_REG_S1
            return self.mu.reg_read(reg) & 0xFFFFFFFF
        v = self._cur_cpu.v[idx].b
        return struct.unpack("<I", bytes(v[:4]))[0]

    def _c_guest_call(self, cpu_ptr, addr):
        cpu = cpu_ptr.contents
        self._cur_cpu = cpu
        fn = self.active_stubs.get(addr)
        if fn is None:
            raise RuntimeError(f"Unexpected C guest_call to unstubbed address 0x{addr:08x}")
        args = [int(cpu.x[i]) for i in range(8)]
        ret = fn(self, "c", addr, args)
        if ret is not None:
            cpu.x[0] = ret & 0xFFFFFFFFFFFFFFFF

    def run_both(self, guest_pc: int, c_fn_name: str, args: list[int],
                 stubs: dict[int, callable],
                 check_mem: list[tuple[int, int]] | None = None,
                 check_ret_w0: bool = True,
                 check_ret_x0: bool = False,
                 stack_init: bytes | None = None):
        sp0 = STACK_BASE + STACK_SIZE - 0x400
        if stack_init is not None:
            self.write_both(sp0 - len(stack_init), stack_init)

        # Snapshot watched memory regions so both sides start identically
        self.active_stubs = stubs
        self.uc_trace = []
        self.c_trace = []

        # ---- Run Unicorn ----
        sentinels = [0x1111000000000000 + i for i in range(len(UC_CALLEE_SAVED))]
        for r, v in zip(UC_CALLEE_SAVED, sentinels):
            self.mu.reg_write(r, v)
        self.mu.reg_write(UC_ARM64_REG_X30, RET_LR)
        self.mu.reg_write(UC_ARM64_REG_SP, sp0)
        for i, r in enumerate(UC_ARG_REGS):
            self.mu.reg_write(r, (args[i] if i < len(args) else 0) & 0xFFFFFFFFFFFFFFFF)

        self.mu.emu_start(guest_pc, RET_LR)
        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_sp = self.mu.reg_read(UC_ARM64_REG_SP)
        assert uc_sp == sp0, f"Unicorn SP mismatch: 0x{uc_sp:x} != 0x{sp0:x}"

        # ---- Run C HLE ----
        cpu = Cpu()
        cpu.mem = self.host_mem_ptr
        cpu.sp = sp0
        for idx, reg_idx in enumerate(range(19, 31)):
            cpu.x[reg_idx] = sentinels[idx] if reg_idx != 30 else RET_LR
        for i in range(len(args)):
            cpu.x[i] = args[i] & 0xFFFFFFFFFFFFFFFF

        c_fn = getattr(self.lib, c_fn_name)
        c_fn(ctypes.byref(cpu))

        # Check callee-saved registers & SP preserved by C HLE
        assert cpu.sp == sp0, f"{c_fn_name} corrupted SP: 0x{cpu.sp:x} != 0x{sp0:x}"
        for idx, reg_idx in enumerate(range(19, 30)):
            assert cpu.x[reg_idx] == sentinels[idx], f"{c_fn_name} clobbered x[{reg_idx}]"
        assert cpu.x[30] == RET_LR, f"{c_fn_name} clobbered LR x[30]"

        # Check return value
        if check_ret_x0:
            assert cpu.x[0] == uc_x0, f"{c_fn_name} x0 mismatch: C=0x{cpu.x[0]:x} UC=0x{uc_x0:x}"
        elif check_ret_w0:
            assert (cpu.x[0] & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), (
                f"{c_fn_name} w0 mismatch: C=0x{cpu.x[0]&0xffffffff:x} UC=0x{uc_x0&0xffffffff:x}"
            )

        # Check call traces
        assert self.c_trace == self.uc_trace, (
            f"{c_fn_name} trace mismatch!\n  C ({len(self.c_trace)}):  {self.c_trace[:8]}\n  UC ({len(self.uc_trace)}): {self.uc_trace[:8]}"
        )

        # Check memory regions byte-for-byte
        if check_mem:
            for addr, size in check_mem:
                mb_c = self.read_c(addr, size)
                mb_u = self.read_uc(addr, size)
                if mb_c != mb_u:
                    # Find first differing offset
                    for off in range(size):
                        if mb_c[off] != mb_u[off]:
                            raise AssertionError(
                                f"{c_fn_name} mem mismatch at 0x{addr+off:08x} (base+0x{off:x}): "
                                f"C={mb_c[off:off+16].hex()} UC={mb_u[off:off+16].hex()}"
                            )
        return uc_x0


# ============================================================================
# Test 1: 0x01162dc0 (4-Point Ground-Attribute Sampler)
# ============================================================================

def test_01162dc0(h: Harness):
    print("[1/5] Testing 0x01162dc0 (4-Point Ground-Attribute Sampler)...")
    rng = random.Random(1301)

    for case in range(40):
        h.reset_heap_and_globals()
        self_va = HEAP_BASE + 0x1000
        pbc_va  = HEAP_BASE + 0x2000
        tile_va = HEAP_BASE + 0x3000
        out_va  = HEAP_BASE + 0x3100
        base_arr = HEAP_BASE + 0x4000
        ov_arr   = HEAP_BASE + 0x8000
        g_flag_ptr = HEAP_BASE + 0x9000
        mgr_ptr_slot = HEAP_BASE + 0x9010
        mgr_va   = HEAP_BASE + 0xA000

        w = 8
        hh = 6
        if case == 0:
            tx, ty = -1, 2
        elif case == 1:
            tx, ty = 2, -1
        elif case == 2:
            tx, ty = 8, 2
        elif case == 3:
            tx, ty = 2, 6
        else:
            tx = rng.randint(-2, 9)
            ty = rng.randint(-2, 7)

        h.write_u64(self_va + 0x78, pbc_va)
        h.write_u32(tile_va + 0x08, tx & 0xFFFFFFFF)
        h.write_u32(tile_va + 0x0C, ty & 0xFFFFFFFF)

        # Pre-seed outputs with sentinels to verify untouched outputs on OOB / 7
        for i in range(4):
            h.write_u32(out_va + i * 4, 0xCAFE0000 + i)

        # Populate PBC
        h.write_u32(pbc_va + 0x30, w)
        h.write_u32(pbc_va + 0x34, hh)
        h.write_u32(pbc_va + 0x40, w * hh)
        h.write_u64(pbc_va + 0x48, base_arr)
        use_ov = (case % 3 != 0)
        h.write_u32(pbc_va + 0x50, (w * hh) if use_ov else 0)
        h.write_u64(pbc_va + 0x58, ov_arr if use_ov else 0)

        for idx in range(w * hh):
            for k in range(4):
                h.write_u8(base_arr + idx * 0x34 + 0x30 + k, rng.choice([0, 1, 2, 5, 7, 10, 0x1c, 0x33]))
                if use_ov:
                    h.write_u8(ov_arr + idx * 0x34 + 0x30 + k, rng.choice([7, 7, 7, 3, 9, 0x15]))

        # Wire globals for 0x01880740 and 0x0118b570
        h.write_u64(0x042d71a0, g_flag_ptr)
        h.write_u64(g_flag_ptr, 0 if (case % 7 == 0) else 0x12345678)
        h.write_u64(0x042d0de8, mgr_ptr_slot)
        if case % 9 == 0:
            h.write_u64(mgr_ptr_slot, 0)
        else:
            h.write_u64(mgr_ptr_slot, mgr_va)
            h.write_u64(mgr_va + 0xa0, 0 if (case % 11 == 0) else 0x8888)
            h.write_u8(mgr_va + 0xf60, 1 if (case % 13 == 0) else 0)

        ret_fef = 0 if (case % 5 == 0) else 1
        ov_vals = [rng.choice([7, 7, 4, 8, 12, 0x1c]) for _ in range(4)]
        call_idx = {"uc": 0, "c": 0}

        def stub_fef6b0(har, side, addr, args):
            (har.uc_trace if side == "uc" else har.c_trace).append(("fef6b0",))
            return ret_fef

        def stub_1157ab0(har, side, addr, args):
            pos_va = args[1]
            raw_pos = har.read_uc(pos_va, 12) if side == "uc" else har.read_c(pos_va, 12)
            # Record exact 32-bit IEEE754 float bit patterns (0-ULP check!)
            fx, fy, fz = struct.unpack("<III", raw_pos)
            (har.uc_trace if side == "uc" else har.c_trace).append(("1157ab0", args[0], fx, fy, fz))
            i = call_idx[side]
            call_idx[side] = i + 1
            return ov_vals[i % 4]

        # Seed deterministic stack bytes so uninitialized y_bits at sp+0x24 matches!
        stack_seed = bytes((i * 37 + case) & 0xFF for i in range(0x100))

        h.run_both(
            0x01162dc0, "hle_game_01162dc0",
            [self_va, tile_va, out_va, out_va + 4, out_va + 8, out_va + 12],
            stubs={0x01fef6b0: stub_fef6b0, 0x01157ab0: stub_1157ab0},
            check_mem=[(out_va, 16)],
            check_ret_w0=True,
            stack_init=stack_seed,
        )
    print("  PASS: 40/40 cases 0-ULP bit-exact (REAL 0x01181cd0 + 0x0152b5a0 + 4x 0x0118b570)!")


# ============================================================================
# Test 2: 0x0176d7e0 (Env UBO Uploader)
# ============================================================================

def test_0176d7e0(h: Harness):
    print("[2/5] Testing 0x0176d7e0 (Env UBO Uploader, 98 uniforms + flush)...")
    rng = random.Random(1302)

    # First test early exits when w1 != 0xd
    for bad_stage in [0, 1, 0xc, 0xe, 0x100, 0xFFFFFFFF]:
        h.reset_heap_and_globals()
        h.run_both(
            0x0176d7e0, "hle_game_0176d7e0",
            [HEAP_BASE + 0x1000, bad_stage],
            stubs={},
            check_ret_w0=False,
        )

    # Test fast path (vt[+0x20]==0x029dad00, vt[+0x18]==0x029da180) AND slow path (custom vtable)
    # Uniform kinds from disassembly:
    # cnt=4: midx 0, 41, 42, 43, 64
    # cnt=3: midx 47, 96
    # special 16B: midx 17 (VEC3_DUP_Z), 28 (VEC3_ONE)
    # global: midx 60, 61
    # scalars: all kind==1 entries (must use 1-word type 0..3 or 18)
    SCALAR_MIDX = {
        1, 2, 4, 5, 6, 7, 8, 9, 19, 20, 21, 22, 23, 24, 25, 26, 27,
        29, 30, 31, 33, 34, 36, 37, 38, 39, 40, 44, 48, 51, 52, 53,
        59, 62, 63, 71, 72, 73, 76, 81, 82, 89, 92, 93, 94, 97,
    }
    VEC4_MIDX = {17, 28, 60, 61}
    ARR4_MIDX = {0, 41, 42, 43, 64}
    ARR3_MIDX = {47, 96}

    for mode in ["fast_no_pool", "fast_uncached_pool", "fast_cached_pool", "fast_strided_arrays",
                 "slow_custom_vt", "slow_custom_align_only", "slow_custom_stride_only"]:
        h.reset_heap_and_globals()
        self_va    = HEAP_BASE + 0x1000
        ubo_va     = self_va + 0x758
        vt_va      = HEAP_BASE + 0x3000
        arr_ptr_va = HEAP_BASE + 0x3100
        arr_va     = HEAP_BASE + 0x4000
        dst_va     = HEAP_BASE + 0x10000
        g_const_va = HEAP_BASE + 0x3200
        get_flags_slot = HEAP_BASE + 0x3300
        flush_slot     = HEAP_BASE + 0x3308
        fn_get_flags   = STUB_BASE + 0x100
        fn_flush       = STUB_BASE + 0x110
        fn_custom_align  = STUB_BASE + 0x120
        fn_custom_stride = STUB_BASE + 0x130

        # Fill self[0x290..0x758] and global constant with deterministic random bytes
        self_data = bytes(rng.getrandbits(8) for _ in range(0x758 - 0x290))
        h.write_both(self_va + 0x290, self_data)
        h.write_both(g_const_va, bytes(rng.getrandbits(8) for _ in range(64)))
        h.write_u64(0x042e71a8, g_const_va)

        # Fill dst UBO buffer with sentinel pattern so untouched/padding bytes are verified!
        h.write_both(dst_va, bytes((i * 19 + 0x5A) & 0xFF for i in range(0x2000)))

        # Setup vtable
        if mode == "slow_custom_vt":
            h.write_u64(vt_va + 0x18, fn_custom_stride)
            h.write_u64(vt_va + 0x20, fn_custom_align)
        elif mode == "slow_custom_align_only":
            h.write_u64(vt_va + 0x18, 0x029da180)
            h.write_u64(vt_va + 0x20, fn_custom_align)
        elif mode == "slow_custom_stride_only":
            h.write_u64(vt_va + 0x18, fn_custom_stride)
            h.write_u64(vt_va + 0x20, 0x029dad00)
        else:
            h.write_u64(vt_va + 0x18, 0x029da180)
            h.write_u64(vt_va + 0x20, 0x029dad00)

        h.write_u64(ubo_va + 0x00, vt_va)
        h.write_u64(ubo_va + 0x08, arr_ptr_va)
        h.write_u64(arr_ptr_va, arr_va)
        h.write_u64(self_va + 0x768, dst_va)

        # Assign realistic uniform types & non-overlapping byte offsets across all 98 entries
        cur_off = 0
        for midx in range(98):
            if midx in SCALAR_MIDX:
                u_type = rng.choice([0, 1, 2, 3, 18])  # 1-word scalar
                cnt = 1
            elif midx in VEC4_MIDX:
                u_type = 6  # vec4 (4 words, stride 4)
                cnt = 1
            elif midx in ARR4_MIDX:
                u_type = 5 if mode == "fast_strided_arrays" else 6  # vec3 (stride 4 != words 3) or vec4
                cnt = 4
            elif midx in ARR3_MIDX:
                u_type = 5 if mode == "fast_strided_arrays" else 6
                cnt = 3
            else:
                u_type = rng.choice([4, 5, 6, 7])  # vec2 (8B), vec3 (12B), vec4 (16B)
                cnt = 1

            h.write_u16(arr_va + midx * 12 + 4, cur_off)
            h.write_u8(arr_va + midx * 12 + 8, u_type)
            cur_off += 16 * cnt

        # Setup memory pool flush fields
        h.write_u32(self_va + 0x770, 0x1200)        # base pool offset
        h.write_u32(self_va + 0x774, 0)
        h.write_u64(self_va + 0x778, 0 if mode == "fast_no_pool" else 0x06550000)
        h.write_u64(self_va + 0x780, 0)
        h.write_u32(self_va + 0x788, 0x1340)        # blk_sz (not 256-aligned -> rounds up!)
        h.write_u8(self_va + 0x791, 2)              # buf_idx
        h.write_u16(self_va + 0x792, 3)             # buf_cnt

        h.write_u64(0x04317b00, get_flags_slot)
        h.write_u64(get_flags_slot, fn_get_flags)
        h.write_u64(0x04317fc8, flush_slot)
        h.write_u64(flush_slot, fn_flush)

        pool_flags = 0x01 if mode == "fast_uncached_pool" else 0x05  # bit 2 = CPU_CACHED

        def stub_get_flags(har, side, addr, args):
            (har.uc_trace if side == "uc" else har.c_trace).append(("get_flags", args[0]))
            return pool_flags

        def stub_flush(har, side, addr, args):
            (har.uc_trace if side == "uc" else har.c_trace).append(("flush", args[0], args[1], args[2]))
            return 0

        def stub_custom_align(har, side, addr, args):
            (har.uc_trace if side == "uc" else har.c_trace).append(("custom_align", args[0]))
            return 0x200

        def stub_custom_stride(har, side, addr, args):
            (har.uc_trace if side == "uc" else har.c_trace).append(("custom_stride", args[0], args[1]))
            return 4

        stubs = {fn_get_flags: stub_get_flags, fn_flush: stub_flush}
        if mode.startswith("slow_"):
            stubs[fn_custom_align] = stub_custom_align
            stubs[fn_custom_stride] = stub_custom_stride
            if mode == "slow_custom_stride_only":
                stubs[0x029dad00] = lambda har, side, addr, args: 0x100
            def stub_set_uniform(har, side, addr, args):
                src_va = args[3]
                raw = har.read_uc(src_va, 16) if side == "uc" else har.read_c(src_va, 16)
                midx = args[2]
                cnt = args[5]
                n = 4 if midx in SCALAR_MIDX else 16
                (har.uc_trace if side == "uc" else har.c_trace).append(
                    ("setUniform", args[0], args[1], midx, args[4], cnt, raw[:n].hex())
                )
                return 0
            stubs[0x029daa30] = stub_set_uniform

        h.run_both(
            0x0176d7e0, "hle_game_0176d7e0",
            [self_va, 0x0d],
            stubs=stubs,
            check_mem=[(dst_va, 0x2000)],
            check_ret_w0=False,
        )
        if not mode.startswith("slow_"):
            # Spot-check special chunks 17 (VEC3_DUP_Z), 28 (VEC3_ONE), and 60/61 (GLOBAL_042E71A8)
            off17 = struct.unpack("<H", h.read_c(arr_va + 17 * 12 + 4, 2))[0]
            w17 = struct.unpack("<IIII", h.read_c(dst_va + off17, 16))
            s17 = struct.unpack("<III", h.read_c(self_va + 0x354, 12))
            assert w17 == (s17[0], s17[1], s17[2], s17[2]), f"midx 17 VEC3_DUP_Z mismatch: {w17} vs {s17}"

            off28 = struct.unpack("<H", h.read_c(arr_va + 28 * 12 + 4, 2))[0]
            w28 = struct.unpack("<IIII", h.read_c(dst_va + off28, 16))
            s28 = struct.unpack("<III", h.read_c(self_va + 0x390, 12))
            assert w28 == (s28[0], s28[1], s28[2], 0x3F800000), f"midx 28 VEC3_ONE mismatch: {w28} vs {s28}"

            for m_g in (60, 61):
                off_g = struct.unpack("<H", h.read_c(arr_va + m_g * 12 + 4, 2))[0]
                assert h.read_c(dst_va + off_g, 16) == h.read_c(g_const_va, 16), f"midx {m_g} global mismatch"
    print("  PASS: All 7 Env UBO modes (fast tight/strided/flushed + 3 slow custom vt) 100% byte-exact!")


# ============================================================================
# Test 3: 0x02adc4e0 (gsys::IModelProcedural draw/bind)
# ============================================================================

def test_02adc4e0(h: Harness):
    print("[3/5] Testing 0x02adc4e0 (gsys::IModelProcedural draw/bind, 100 fuzz + corner cases)...")
    rng = random.Random(1303)

    for case in range(100):
        h.reset_heap_and_globals()
        self_va   = HEAP_BASE + 0x1000
        ctx_va    = HEAP_BASE + 0x2000
        ctx8_va   = HEAP_BASE + 0x3000
        x21_va    = HEAP_BASE + 0x4000
        x23_va    = HEAP_BASE + 0x6000
        cmdctx_va = HEAP_BASE + 0x8000
        prog_va   = HEAP_BASE + 0x9000
        obj10_va  = HEAP_BASE + 0xA000
        p110_va   = HEAP_BASE + 0xA500
        p118_va   = HEAP_BASE + 0xB000
        ubo0_va   = HEAP_BASE + 0xC000
        ubo1_va   = HEAP_BASE + 0xC200
        ubo2_va   = HEAP_BASE + 0xC400
        ubo3_va   = HEAP_BASE + 0xC600
        vt_std    = HEAP_BASE + 0xC800
        vt_cust   = HEAP_BASE + 0xC900
        nvn_cc_slot = HEAP_BASE + 0xCA00
        fn_nvn_cc   = STUB_BASE + 0x200
        fn_cust_al  = STUB_BASE + 0x210

        # Setup NVN CallCommands GOT
        h.write_u64(0x042e71c8, nvn_cc_slot)
        h.write_u64(nvn_cc_slot, fn_nvn_cc)

        # Standard and custom UBO vtables
        h.write_u64(vt_std + 0x20, 0x029dad00)
        h.write_u64(vt_cust + 0x20, fn_cust_al)

        for idx, ubo in enumerate([ubo0_va, ubo1_va, ubo2_va, ubo3_va]):
            use_cust = (case % 17 == 0 and idx == 1)
            h.write_u64(ubo + 0x00, vt_cust if use_cust else vt_std)
            h.write_u32(ubo + 0x30, rng.choice([0x40, 0x100, 0x140, 0x280]))
            h.write_u8(ubo + 0x39, rng.randint(0, 3))
            h.write_u16(ubo + 0x3a, rng.randint(1, 5))
            h.write_u64(ubo + 0x70, 0x50000000 + idx * 0x100000)

        # Populate ctx + ctx8 + self
        pass_val = rng.randint(0, 15)
        w22_raw  = -1 if (case % 2 == 0) else rng.randint(0, 3)
        h.write_u8(self_va + 0x02, rng.choice([0, 1, 0x20, 0x21]))
        h.write_u64(self_va + 0x10, obj10_va)
        h.write_u64(self_va + 0x18, cmdctx_va)
        h.write_u64(cmdctx_va + 0xc0, 0x06560000)
        h.write_u8(self_va + 0x20, rng.choice([0, 1, 2]))
        h.write_u8(self_va + 0x21, pass_val)
        h.write_u8(self_va + 0x22, rng.randint(0, 0x3F))
        h.write_u8(self_va + 0x31, rng.randint(0, 0x3F))
        h.write_u8(self_va + 0x34, rng.randint(0, 3))
        h.write_u16(self_va + 0x36, rng.choice([0, 2, 0x20, 0x80, 0x200, 0x222, 0x2a2, 0x022]))
        h.write_u8(self_va + 0x38, w22_raw & 0xFF)
        h.write_u32(self_va + 0x164, rng.choice([0xFFFFFFFF, 0, 5]))
        h.write_u32(self_va + 0x188, rng.choice([0xFFFFFFFF, 1, 2]))
        h.write_u32(self_va + 0x18c, rng.choice([0xFFFFFFFF, 3, 4]))
        h.write_u64(self_va + 0x190, rng.choice([0, 0x70010000]))
        h.write_u64(self_va + 0x198, rng.choice([0, 0x70020000]))
        h.write_u64(self_va + 0x1c0, x21_va if (case % 3 == 0) else 0)
        h.write_u64(self_va + 0x1c8, prog_va if (case % 4 != 0) else prog_va + 0x200)
        h.write_u64(self_va + 0x1d0, rng.choice([0, 0x06570000 + 0x68]))
        h.write_u8(self_va + 0x24d, rng.randint(0, 0xFF))

        # Populate prog loc fields
        for off in [0xbc, 0xc0, 0xc4]:
            h.write_u32(prog_va + off, rng.choice([0xFFFFFFFF, 10 + off]))

        # Populate ctx
        h.write_u64(ctx_va + 0x08, ctx8_va)
        h.write_u16(ctx_va + 0x14, rng.randint(0, 3))
        h.write_u64(ctx_va + 0x20, x21_va)
        h.write_u64(ctx_va + 0x28, 0x06570000)
        for i in range(8):
            h.write_u32(ctx_va + 0x230 + i * 4, rng.getrandbits(32))
        h.write_u64(ctx_va + 0x238, rng.choice([0, 0x70010000, 0x70030000]))
        h.write_u64(ctx_va + 0x240, rng.choice([0, 0x70020000, 0x70040000]))
        h.write_u8(ctx_va + 0x258, rng.randint(0, 0x3F))
        h.write_u8(ctx_va + 0x259, rng.choice([0, 1, 2, 0xFE]))  # includes negative int8!
        h.write_u8(ctx_va + 0x25a, rng.choice([0, 2, 3]))
        h.write_u8(ctx_va + 0x260, rng.randint(0, 7))
        h.write_u8(ctx_va + 0x261, rng.choice([0, 1]))

        # Compute slot_idx to place x23 pointer
        if w22_raw == -1:
            word = struct.unpack("<I", h.read_c(ctx_va + 0x230 + ((pass_val >> 1) & 0x7c), 4))[0]
            eff_w22 = (word >> ((pass_val & 7) << 1)) & 3
        else:
            eff_w22 = w22_raw
        slot_idx = eff_w22 + (pass_val << 2)
        h.write_u64(ctx_va + 0x30 + slot_idx * 8, x23_va)

        # Populate x23
        h.write_u64(x23_va + 0x00, 0 if (case == 0) else 0x06580000)
        h.write_u64(x23_va + 0x08, prog_va)
        h.write_u8(x23_va + 0x18, rng.randint(0, 3))
        for s in range(4):
            h.write_u8(x23_va + s * 0x260 + 0x278, rng.randint(0, 3))

        # Populate x21 entry56
        entry56 = x21_va + slot_idx * 0x38
        h.write_u64(entry56 + 0x30, 0x06590000)

        # Populate ctx8 + p110 + p118 + obj10
        h.write_u64(ctx8_va + 0x58, ubo0_va)
        h.write_u64(ctx8_va + 0x60, ubo1_va)
        h.write_u64(ctx8_va + 0x68, ubo2_va)
        h.write_u64(ctx8_va + 0x110, p110_va)
        h.write_u64(ctx8_va + 0x118, p118_va)
        h.write_u8(ctx8_va + 0x2e3, rng.randint(0, 3))
        h.write_u8(ctx8_va + 0x2e5, rng.randint(0, 7))

        h.write_u64(p110_va + 0x40, rng.choice([0, 0x06600000]))
        h.write_u64(p110_va + 0x48, 0x1234)

        for j in range(4):
            rva = p118_va + j * 0x70
            h.write_u8(rva + 0x08, rng.choice([0, 1]))
            h.write_u8(rva + 0x0d, rng.choice([0, 1]))
            h.write_u8(rva + 0x0f, rng.randint(1, 4))
            h.write_u64(rva + 0x20, rng.choice([0, 0x06610000]))

        h.write_u64(obj10_va + 0x310, rng.choice([0, 0x06620000]))

        # Stubs for external callees
        def make_rec(name, n_args, ret_val=0, read_sp_ptr_arg=None, mutate_prog=False):
            def _stub(har, side, addr, args):
                rec = [name] + [args[i] for i in range(n_args)]
                if read_sp_ptr_arg is not None:
                    p = args[read_sp_ptr_arg]
                    raw = har.read_uc(p, 8) if side == "uc" else har.read_c(p, 8)
                    rec.append(struct.unpack("<Q", raw)[0])
                (har.uc_trace if side == "uc" else har.c_trace).append(tuple(rec))
                if mutate_prog:
                    # 0x02adcbf0 sets [self+0x1c8] = [x23+8]
                    if side == "uc":
                        har.mu.mem_write(self_va + 0x1c8, struct.pack("<Q", prog_va))
                    else:
                        ctypes.memmove(har.host_mem_ptr + self_va + 0x1c8, struct.pack("<Q", prog_va), 8)
                return ret_val
            return _stub

        stubs = {
            0x02adcbf0: make_rec("02adcbf0", 3, mutate_prog=True),
            0x02adcdf0: make_rec("02adcdf0", 2),
            0x02ac3670: make_rec("02ac3670", 5),
            0x029d9dc0: make_rec("029d9dc0", 5),
            0x02ae76c0: make_rec("02ae76c0", 6),
            0x02a2cf90: make_rec("02a2cf90", 5),
            0x01661000: make_rec("01661000", 6, read_sp_ptr_arg=2),
            0x02adf3e0: make_rec("02adf3e0", 2, ret_val=ubo3_va),
            0x029a6380: make_rec("029a6380", 2),
            fn_nvn_cc:  make_rec("nvnCallCommands", 3),
            fn_cust_al: make_rec("custAlign", 1, ret_val=0x200),
        }

        h.run_both(
            0x02adc4e0, "hle_game_02adc4e0",
            [self_va, ctx_va],
            stubs=stubs,
            check_mem=[(self_va, 0x260)],
            check_ret_w0=True,
        )
    print("  PASS: 100/100 cases bit-exact (REAL 0x02ae7030 + 0x029dad00 in Unicorn)!")


# ============================================================================
# Test 4: 0x01667700 (Field draw list wrapper)
# ============================================================================

def test_01667700(h: Harness):
    print("[4/5] Testing 0x01667700 (Field draw list wrapper)...")
    cases = [
        # (obj_null, res_null, w22, cnt488, pass_val, g140, mutate_on_call)
        (True,  False, 0,  4, 0x0d, 0, False),
        (False, True,  0,  4, 0x0d, 0, False),
        (False, False, 0,  4, 0x0d, 0, False),
        (False, False, 2,  4, 0x0d, 1, False),
        (False, False, 2,  4, 0x0d, 2, False),
        (False, False, 2,  4, 0x0d, 5, False),
        (False, False, 2,  4, 0x0d, -3, False),
        (False, False, 1,  4, 0x0e, 99, False),
        (False, False, 1,  4, 0x00, 99, False),
        (False, False, 1,  4, 0x0c, 99, False),
        (False, False, 1,  4, 0x0f, 99, False),
        (False, False, 1,  4, 0xFF, 99, False),
        (False, False, 4,  4, 0x0d, 0, False),  # cnt488 == w22 -> fallback arr490
        (False, False, -1, 4, 0x0d, 0, False),  # negative w22 -> unsigned > fails
        (False, False, 1,  4, 0x0d, 0, True),   # mutate arr490 during call -> 4th call reloads!
    ]

    for idx, (obj_null, res_null, w22, cnt488, pass_val, g140, mutate_on_call) in enumerate(cases):
        h.reset_heap_and_globals()
        self_va  = HEAP_BASE + 0x1000
        arg_va   = HEAP_BASE + 0x2000
        arg0_va  = HEAP_BASE + 0x2100
        arg8_va  = HEAP_BASE + 0x2200
        obj_va   = HEAP_BASE + 0x2300
        res_va   = HEAP_BASE + 0x2400
        arr_va   = HEAP_BASE + 0x4000
        arr2_va  = HEAP_BASE + 0x8000
        g0780_slot = HEAP_BASE + 0x3000
        g0780_obj  = HEAP_BASE + 0x3100
        g1b78_slot = HEAP_BASE + 0x3200
        g1b78_obj  = HEAP_BASE + 0x3300

        h.write_u64(arg_va + 0x00, arg0_va)
        h.write_u64(arg_va + 0x08, arg8_va)
        h.write_u8(arg0_va + 0x21, pass_val)
        h.write_u64(arg8_va + 0x08, 0 if obj_null else obj_va)
        h.write_u64(obj_va + 0x70, 0 if res_null else res_va)
        h.write_u32(res_va + 0x04, w22 & 0xFFFFFFFF)

        h.write_u32(self_va + 0x488, cnt488)
        h.write_u64(self_va + 0x490, arr_va)

        # Only populate 0x042d0780 when pass == 0x0d to verify non-0xd never touches it!
        if pass_val == 0x0d:
            h.write_u64(0x042d0780, g0780_slot)
            h.write_u64(g0780_slot, g0780_obj)
            h.write_u32(g0780_obj + 0x140, g140 & 0xFFFFFFFF)
        else:
            h.write_u64(0x042d0780, 0)

        h.write_u64(0x042d1b78, g1b78_slot)
        h.write_u64(g1b78_slot, g1b78_obj)
        h.write_u64(g1b78_obj + 0x58, 0xDEADBEEFCAFE0000 + idx)

        def stub_0166d670(har, side, addr, args):
            sp8_ptr = args[4]
            raw = har.read_uc(sp8_ptr, 8) if side == "uc" else har.read_c(sp8_ptr, 8)
            sp8_val = struct.unpack("<Q", raw)[0]
            (har.uc_trace if side == "uc" else har.c_trace).append(
                ("0166d670", args[0], args[1], args[2], args[3], sp8_val)
            )
            if mutate_on_call:
                if side == "uc":
                    har.mu.mem_write(self_va + 0x490, struct.pack("<Q", arr2_va))
                else:
                    ctypes.memmove(har.host_mem_ptr + self_va + 0x490, struct.pack("<Q", arr2_va), 8)
            return 0

        h.run_both(
            0x01667700, "hle_game_01667700",
            [self_va, arg_va],
            stubs={0x0166d670: stub_0166d670},
            check_ret_w0=False,
        )
    print(f"  PASS: {len(cases)}/{len(cases)} cases bit-exact (REAL 0x0175e250 in Unicorn)!")


# ============================================================================
# Test 5: 0x025c0760 (NPC/Field ground-attribute query)
# ============================================================================

def test_025c0760(h: Harness):
    print("[5/5] Testing 0x025c0760 (NPC/Field ground-attribute query)...")
    rng = random.Random(1305)

    # Test matrix:
    # - OOB tile -> ok == 0 -> returns 1
    # - corner k in {0,1,2,3} has attr 8 or 10 -> returns 1 immediately
    # - corner k in {0,1,2,3} triggers ef20 -> returns 1 immediately
    # - corner k in {0,1,2,3} triggers f700 -> returns 1 immediately
    # - corner k in {0,1,2,3} has attr 0x1c -> returns 1
    # - all clear -> returns 0
    # - plus overlay overrides via 0x01157ab0!
    scenarios = [
        ("oob_neg_x", -1, 1, [1, 2, 3, 4], [7, 7, 7, 7], set(), set()),
        ("oob_hi_y",   1, 9, [1, 2, 3, 4], [7, 7, 7, 7], set(), set()),
        ("attr8_c0",   1, 1, [8, 1, 2, 3], [7, 7, 7, 7], set(), set()),
        ("attr10_c1",  1, 1, [1, 10, 2, 3], [7, 7, 7, 7], set(), set()),
        ("attr8_c2",   1, 1, [1, 2, 8, 3], [7, 7, 7, 7], set(), set()),
        ("attr10_c3",  1, 1, [1, 2, 3, 10], [7, 7, 7, 7], set(), set()),
        ("ov_attr8",   1, 1, [1, 2, 3, 4], [7, 7, 8, 7], set(), set()),
        ("ef20_c0",    1, 1, [11, 12, 13, 14], [7, 7, 7, 7], {11}, set()),
        ("ef20_c3",    1, 1, [11, 12, 13, 14], [7, 7, 7, 7], {14}, set()),
        ("f700_c0",    1, 1, [11, 12, 13, 14], [7, 7, 7, 7], set(), {11}),
        ("f700_c2",    1, 1, [11, 12, 13, 14], [7, 7, 7, 7], set(), {13}),
        ("attr1c_c0",  1, 1, [0x1c, 2, 3, 4], [7, 7, 7, 7], set(), set()),
        ("attr1c_c3",  1, 1, [1, 2, 3, 0x1c], [7, 7, 7, 7], set(), set()),
        ("ov_attr1c",  1, 1, [1, 2, 3, 4], [7, 0x1c, 7, 7], set(), set()),
        ("all_clear",  2, 3, [1, 2, 3, 4], [7, 5, 7, 6], set(), set()),
    ]
    # Add 25 random scenarios
    for r in range(25):
        tx = rng.randint(-1, 6)
        ty = rng.randint(-1, 6)
        base_c = [rng.choice([0, 1, 2, 4, 8, 10, 15, 0x1c, 0x20]) for _ in range(4)]
        ov_c   = [rng.choice([7, 7, 7, 5, 8, 0x1c]) for _ in range(4)]
        ef_set = {rng.choice([15, 0x20, 99])}
        f7_set = {rng.choice([4, 5, 98])}
        scenarios.append((f"rand_{r}", tx, ty, base_c, ov_c, ef_set, f7_set))

    for name, tx, ty, base_c, ov_c, ef_set, f7_set in scenarios:
        h.reset_heap_and_globals()
        ctx_va   = HEAP_BASE + 0x1000
        self_va  = HEAP_BASE + 0x1100
        pbc_va   = HEAP_BASE + 0x2000
        base_arr = HEAP_BASE + 0x4000
        g_flag_ptr   = HEAP_BASE + 0x9000
        mgr_ptr_slot = HEAP_BASE + 0x9010
        mgr_va       = HEAP_BASE + 0xA000
        tbl_ptr_slot = HEAP_BASE + 0x9020
        tbl_mgr_va   = HEAP_BASE + 0xB000

        w, hh = 6, 6
        h.write_u64(ctx_va + 0x08, self_va)
        h.write_u64(self_va + 0x78, pbc_va)
        h.write_u32(pbc_va + 0x30, w)
        h.write_u32(pbc_va + 0x34, hh)
        h.write_u32(pbc_va + 0x40, w * hh)
        h.write_u64(pbc_va + 0x48, base_arr)
        h.write_u32(pbc_va + 0x50, 0)
        h.write_u64(pbc_va + 0x58, 0)

        if 0 <= tx < w and 0 <= ty < hh:
            idx = w * ty + tx
            for k in range(4):
                h.write_u8(base_arr + idx * 0x34 + 0x30 + k, base_c[k])

        # Wire globals
        h.write_u64(0x042d71a0, g_flag_ptr)
        h.write_u64(g_flag_ptr, 1)
        h.write_u64(0x042d0de8, mgr_ptr_slot)
        h.write_u64(mgr_ptr_slot, mgr_va)
        h.write_u64(mgr_va + 0xa0, 0x9999)
        h.write_u8(mgr_va + 0xf60, 0)
        h.write_u64(0x042d3d88, tbl_ptr_slot)
        h.write_u64(tbl_ptr_slot, tbl_mgr_va)

        ov_i = {"uc": 0, "c": 0}

        def stub_fef6b0(har, side, addr, args):
            (har.uc_trace if side == "uc" else har.c_trace).append(("fef6b0",))
            return 1

        def stub_1157ab0(har, side, addr, args):
            pos_va = args[1]
            raw = har.read_uc(pos_va, 12) if side == "uc" else har.read_c(pos_va, 12)
            fx, _, fz = struct.unpack("<III", raw)
            (har.uc_trace if side == "uc" else har.c_trace).append(("1157ab0", args[0], fx, fz))
            i = ov_i[side]
            ov_i[side] = i + 1
            return ov_c[i % 4]

        def stub_118ef20(har, side, addr, args):
            w1 = args[1] & 0xFFFFFFFF
            (har.uc_trace if side == "uc" else har.c_trace).append(("118ef20", args[0], w1))
            return 1 if w1 in ef_set else 0

        def stub_118f700(har, side, addr, args):
            w1 = args[1] & 0xFFFFFFFF
            (har.uc_trace if side == "uc" else har.c_trace).append(("118f700", args[0], w1))
            return 1 if w1 in f7_set else 0

        h.run_both(
            0x025c0760, "hle_game_025c0760",
            [tx & 0xFFFFFFFF, ty & 0xFFFFFFFF, ctx_va],
            stubs={
                0x01fef6b0: stub_fef6b0,
                0x01157ab0: stub_1157ab0,
                0x0118ef20: stub_118ef20,
                0x0118f700: stub_118f700,
            },
            check_ret_w0=True,
        )
    print(f"  PASS: {len(scenarios)}/{len(scenarios)} cases bit-exact (REAL 0x01162dc0 + 0x0152b340/3e0 + 0x01186960/a00/a20 in Unicorn)!")


def test_02951f30(h: Harness):
    print("[6/9] Testing 0x02951f30 (nn::g3d::ShaderProgram::Load)...")
    flags_list = [0x0000, 0x0001, 0x0004, 0x0008, 0x0010, 0x001c, 0x0018, 0x000c, 0xffe3]
    for ci, flg in enumerate(flags_list):
        h.reset_heap_and_globals()
        self_va = HEAP_BASE + 0x1000
        cmd_va  = HEAP_BASE + 0x2000
        tbl_va  = HEAP_BASE + 0x3000
        base_va = HEAP_BASE + 0x4000
        ent_va  = HEAP_BASE + 0x5000

        h.write_u16(self_va + 0x34, flg)
        h.write_u64(self_va + 0x20, base_va)
        h.write_u64(0x04318ad0, tbl_va)
        for i in range(3):
            off = 0x10 * (i + 1)
            h.write_u64(tbl_va + i * 8, off)
            e = ent_va + i * 0x100
            h.write_u64(base_va + off, e)
            h.write_u64(e + 0x68, 0x06500000 + i * 0x1000 + ci)

        def stub_28fa680(har, side, addr, args):
            (har.uc_trace if side == "uc" else har.c_trace).append(
                ("28fa680", args[0], args[1], args[2])
            )
            return None

        h.run_both(
            0x02951f30, "hle_game_02951f30",
            [self_va, cmd_va],
            stubs={0x028fa680: stub_28fa680},
            check_ret_w0=False,
        )
    print(f"  PASS: {len(flags_list)}/{len(flags_list)} cases bit-exact!")


def test_02adf390(h: Harness):
    print("[7/9] Testing 0x02adf390 (gsys::ModelSceneEnv::bindTexture)...")
    cases = [
        (0, 0, 0, 0),
        (1, 0, 0, 0),
        (1, 1, 0, 0),
        (1, 1, 1, 0),
        (1, 1, 1, 1),
        (1, 1, 1, 2),
        (1, 1, 1, 3),
        (1, 0xfe, 1, 2),
    ]
    for ci, (has_p380, b8, has_p40, slot_idx) in enumerate(cases):
        h.reset_heap_and_globals()
        self_va = HEAP_BASE + 0x1000
        x1_va   = HEAP_BASE + 0x1200
        x2_va   = HEAP_BASE + 0x1400
        p380    = HEAP_BASE + 0x2000 if has_p380 else 0
        p120    = HEAP_BASE + 0x3000
        p40     = HEAP_BASE + 0x4000 if has_p40 else 0

        h.write_u64(self_va + 0x380, p380)
        if p380:
            h.write_u64(p380 + 0x120, p120)
            h.write_u8(p380 + 0x2e5, slot_idx | (ci << 2))
            h.write_u8(p120 + 8, b8)
            h.write_u64(p120 + 0x40, p40)
            h.write_u64(p120 + 0x60, 0x06550000 + ci * 0x10)

        def stub_2a2cf90(har, side, addr, args):
            (har.uc_trace if side == "uc" else har.c_trace).append(
                ("2a2cf90", args[0], args[1], args[2], args[3], args[4])
            )
            return None

        h.run_both(
            0x02adf390, "hle_game_02adf390",
            [self_va, x1_va, x2_va],
            stubs={0x02a2cf90: stub_2a2cf90},
            check_ret_w0=False,
        )
    print(f"  PASS: {len(cases)}/{len(cases)} cases bit-exact!")


def test_02adcbf0(h: Harness):
    print("[8/9] Testing 0x02adcbf0 (gsys::ModelMaterial::apply)...")
    rng = random.Random(20261206)
    CUSTOM_ALIGN = STUB_BASE + 0x200
    n_cases = 45
    for ci in range(n_cases):
        h.reset_heap_and_globals()
        self_va = HEAP_BASE + 0x1000
        ctx_va  = HEAP_BASE + 0x2000
        x2_va   = HEAP_BASE + 0x2400
        x24_va  = HEAP_BASE + 0x3000
        ubo_va  = HEAP_BASE + 0x4000
        vt_va   = HEAP_BASE + 0x4400

        h.write_u64(x2_va + 0x00, HEAP_BASE + 0x5000)
        h.write_u64(x2_va + 0x08, x24_va)
        h.write_u64(self_va + 0x10, HEAP_BASE + 0x6000)
        h.write_u64(self_va + 0x18, HEAP_BASE + 0x6100)
        h.write_u64(self_va + 0x28, ubo_va)
        h.write_u8(self_va + 0x34, 5)

        same_id0 = (ci % 5 == 0)
        same_id4 = (ci % 7 == 0)
        h.write_u32(x24_va + 0x00, 100 + ci)
        h.write_u32(self_va + 0x148, (100 + ci) if same_id0 else (200 + ci))
        h.write_u32(x24_va + 0x9c, 0x1111 + ci)
        h.write_u32(x24_va + 0xa4, 0x2222 + ci)
        h.write_u32(x24_va + 0x94, 0x3333 + ci)
        h.write_u32(self_va + 0x150, (0x3333 + ci) if (ci % 3 == 0) else 0x9999)
        h.write_u32(x24_va + 0xb8, 0x4444 + ci)
        h.write_u32(self_va + 0x174, (0x4444 + ci) if (ci % 4 == 0) else 0x8888)
        h.write_u32(x24_va + 0xa8, 0x5555 + ci)
        h.write_u32(self_va + 0x164, (0x5555 + ci) if (ci % 6 == 0) else 0x7777)

        h.write_u32(x24_va + 0x04, 300 + ci)
        h.write_u32(self_va + 0x40, (300 + ci) if same_id4 else (400 + ci))
        if ci == 0:
            mask = 0
        elif ci == 1:
            mask = 0x1fffffff
        elif ci == 2:
            mask = 0xe0000000  # upper 3 bits must be ignored!
        else:
            mask = rng.getrandbits(32)
        h.write_u32(x24_va + 0x0c, mask)
        for i in range(29):
            h.write_u64(self_va + 0x48 + i * 8, HEAP_BASE + 0x10000 + i * 0x40)
            h.write_u32(x24_va + 0x10 + i * 4, 0x800 + i)
        h.write_u32(x24_va + 0x88, 10 + (ci & 3))
        h.write_u32(self_va + 0x188, 10)
        h.write_u64(self_va + 0x190, 0xdeadbeef)
        h.write_u32(x24_va + 0x8c, 20 + (ci & 1))
        h.write_u32(self_va + 0x18c, 20)
        h.write_u64(self_va + 0x198, 0xcafebabe)

        # UBO setup with 3 alignment vfn modes: 0x029dad00, 0x029c4910, custom stub
        mode = ci % 3
        vfn = [0x029dad00, 0x029c4910, CUSTOM_ALIGN][mode]
        h.write_u64(ubo_va + 0x00, vt_va)
        h.write_u64(vt_va + 0x20, vfn)
        h.write_u32(ubo_va + 0x30, 0x120 + ci * 4)
        h.write_u8(ubo_va + 0x39, (ci % 4) + 1)
        h.write_u16(ubo_va + 0x3a, (ci % 5) + 1)
        h.write_u64(ubo_va + 0x70, 0x06600000 + ci * 0x100)
        h.write_u32(ubo_va + 0x7c, 0x40)

        def stub_2951f30(har, side, addr, args):
            (har.uc_trace if side == "uc" else har.c_trace).append(("2951f30", args[0], args[1]))
            return None

        def stub_1661000(har, side, addr, args):
            gpu = struct.unpack("<Q", har.read_uc(args[2], 8) if side == "uc" else har.read_c(args[2], 8))[0]
            (har.uc_trace if side == "uc" else har.c_trace).append(
                ("1661000", args[0], args[1], gpu, args[3], args[4], args[5])
            )
            return None

        def stub_2adf390(har, side, addr, args):
            (har.uc_trace if side == "uc" else har.c_trace).append(("2adf390", args[0], args[1], args[2]))
            return None

        def stub_29d9dc0(har, side, addr, args):
            (har.uc_trace if side == "uc" else har.c_trace).append(
                ("29d9dc0", args[0], args[1], args[2], args[3], args[4])
            )
            return None

        def stub_custom_align(har, side, addr, args):
            (har.uc_trace if side == "uc" else har.c_trace).append(("align", args[0]))
            return 0x80

        stubs = {
            0x02951f30: stub_2951f30,
            0x01661000: stub_1661000,
            0x02adf390: stub_2adf390,
            0x029d9dc0: stub_29d9dc0,
        }
        if mode == 2:
            stubs[CUSTOM_ALIGN] = stub_custom_align

        h.run_both(
            0x02adcbf0, "hle_game_02adcbf0",
            [self_va, ctx_va, x2_va],
            stubs=stubs,
            check_mem=[(self_va, 0x200)],
            check_ret_w0=False,
        )
    print(f"  PASS: {n_cases}/{n_cases} cases bit-exact (REAL 0x029dad00 + 0x029c4910 + custom vfn)!")


def test_02adf3e0(h: Harness):
    print("[9/9] Testing 0x02adf3e0 (gsys::ModelSceneEnv::updateFogUBO, 1,086L Tier-1)...")
    rng = random.Random(20261207)
    STUB_RTTI_TRUE  = STUB_BASE + 0x300
    STUB_RTTI_FALSE = STUB_BASE + 0x310
    STUB_CB         = STUB_BASE + 0x320
    STUB_V20_CUSTOM = STUB_BASE + 0x330
    STUB_GUARD_ACQ  = 0x0320e3e0
    STUB_GUARD_REL  = 0x0320e3f0

    n_cases = 32
    for ci in range(n_cases):
        h.reset_heap_and_globals()
        self_va = HEAP_BASE + 0x1000
        arr390  = HEAP_BASE + 0x2000
        mgr_va  = HEAP_BASE + 0x4000
        mgr_arr = HEAP_BASE + 0x4400
        grp0    = HEAP_BASE + 0x5000
        grp1    = HEAP_BASE + 0x5200
        vt_x19  = HEAP_BASE + 0x6000
        vt_true = HEAP_BASE + 0x6100
        vt_fls  = HEAP_BASE + 0x6200
        vt_cb   = HEAP_BASE + 0x6300

        # Wire all GOT pointers for types, guards, typeinfo slots, and vtable base
        got_base = HEAP_BASE + 0x7000
        type_ptrs = {
            0x042e8520: (got_base + 0x00, got_base + 0x40, 0),  # DL
            0x04319e18: (got_base + 0x08, got_base + 0x44, 1),  # Ambient
            0x042e7dc0: (got_base + 0x10, got_base + 0x48, 2),  # Hemi
            0x042e7de0: (got_base + 0x18, got_base + 0x4c, 3),  # Fog
        }
        for got_va, (ptr_slot, val_va, tidx) in type_ptrs.items():
            h.write_u64(got_va, ptr_slot)
            h.write_u64(ptr_slot, val_va)
            h.write_u16(val_va, tidx)

        guard_warm = 0 if (ci % 8 == 3) else 1
        for gi, (g_got, ti_got) in enumerate([
            (0x042e8528, 0x042e8530),
            (0x04319e08, 0x04319e10),
            (0x042e7dc8, 0x042e7dd0),
            (0x042e7de8, 0x042e7df0),
        ]):
            g_va  = got_base + 0x80 + gi * 0x10
            ti_va = got_base + 0x100 + gi * 0x10
            h.write_u64(g_got, g_va)
            h.write_u8(g_va, guard_warm)
            h.write_u64(ti_got, ti_va)
            h.write_u64(ti_va, 0x06660000 + gi * 0x10)
        h.write_u64(0x042e7dd8, got_base + 0x200)

        h.write_u64(vt_true + 0x48, STUB_RTTI_TRUE)
        h.write_u64(vt_fls  + 0x48, STUB_RTTI_FALSE)
        h.write_u64(vt_cb   + 0x00, STUB_CB)

        # Select w1 & x19 slot
        if ci == 0:
            w1 = 0xFFFFFFFF  # early return -1
        elif ci == 1:
            w1 = 1           # clean flag (bit 0 == 0) early return
        elif ci == 2:
            w1 = 5           # out of range (>= cnt388=3) clamps to arr390
        else:
            w1 = ci % 3

        h.write_u8(self_va + 8, ci % 4)
        h.write_u32(self_va + 0x388, 3)
        h.write_u64(self_va + 0x390, arr390)
        h.write_u64(self_va + 0x310, mgr_va)
        h.write_u32(mgr_va + 0x1e8, 8)
        h.write_u64(mgr_va + 0x1f0, mgr_arr)
        for mi in range(8):
            h.write_u64(mgr_arr + mi * 8, grp1 if mi == 2 else grp0)

        # Configure x19 (all 3 entries in arr390)
        v20_mode = ci % 3
        v20_fn = [0x029c4910, 0x029dad00, STUB_V20_CUSTOM][v20_mode]
        h.write_u64(vt_x19 + 0x20, v20_fn)

        for slot_i in range(3):
            x19 = arr390 + slot_i * 0xb8
            h.write_u64(x19 + 0x00, vt_x19)
            h.write_u64(x19 + 0x10, HEAP_BASE + 0x9000)
            h.write_u32(x19 + 0x18, 0x400 + slot_i * 0x10)
            h.write_u32(x19 + 0x1c, 0x11)
            h.write_u64(x19 + 0x20, 0x06700000 + slot_i * 0x100)
            h.write_u64(x19 + 0x28, 0x2233445566778899)
            h.write_u32(x19 + 0x30, 0x140 + ci * 4)
            h.write_u8(x19 + 0x39, (ci % 3) + 1)
            h.write_u16(x19 + 0x3a, (ci % 4) + 1)
            if ci % 2 == 0:
                h.write_u16(x19 + 0x78, 0xFFFF)
                h.write_u16(x19 + 0x7a, 0xFFFF)
            else:
                h.write_u16(x19 + 0x78, 0)
                h.write_u16(x19 + 0x7a, 2 if (ci % 4 == 1) else 0xFFFF)
            h.write_u32(x19 + 0x7c, 0x40 if (ci % 2 == 0) else struct.unpack("<I", struct.pack("<f", 0.375))[0])
            if ci % 3 == 1:
                h.write_u64(x19 + 0x80, HEAP_BASE + 0x9400)
                h.write_u32(x19 + 0x88, 0x40)
                h.write_u64(x19 + 0x90, vt_cb)
            else:
                h.write_u64(x19 + 0x80, 0)
            h.write_u8(x19 + 0xb0, 0x00 if ci == 1 else 0x03)

        # Populate grp0 and grp1 env object tables
        def populate_grp(grp_va: int, base_off: int, seed_shift: int):
            tbl_va  = grp_va + 0x40
            ptrs_va = grp_va + 0x80
            h.write_u32(grp_va + 0x18, 4)
            h.write_u64(grp_va + 0x20, tbl_va)
            h.write_u64(grp_va + 0x30, ptrs_va)
            obj_cursor = HEAP_BASE + base_off
            ptr_idx = 0
            # type 0: DL (2 objs), type 1: Ambient (1 obj), type 2: Hemi (1 obj), type 3: Fog (4 objs)
            counts = [2, 1, 1, 4]
            for tidx, cnt in enumerate(counts):
                actual_cnt = 0 if ((ci + tidx + seed_shift) % 7 == 0) else cnt
                h.write_u16(tbl_va + tidx * 4 + 0, ptr_idx)
                h.write_u16(tbl_va + tidx * 4 + 2, actual_cnt)
                for j in range(actual_cnt):
                    obj = obj_cursor
                    obj_cursor += 0x240
                    if ((ci + tidx + j + seed_shift) % 9 == 0):
                        h.write_u64(ptrs_va + ptr_idx * 8, 0)
                    else:
                        h.write_u64(ptrs_va + ptr_idx * 8, obj)
                        use_rtti = ((ci + tidx + j + seed_shift) % 5 != 0)
                        h.write_u64(obj + 0x00, vt_true if use_rtti else vt_fls)
                        h.write_u8(obj + 0x58, 0 if ((ci + tidx + j) % 6 == 0) else 1)
                        # Populate Color4f + scale + vec3 arrays
                        for off in (0x128, 0x150, 0x178, 0x198, 0x1a0):
                            for k in range(4):
                                fv = rng.uniform(-2.0, 3.0)
                                h.write_u32(obj + off + k * 4, struct.unpack("<I", struct.pack("<f", fv))[0])
                        # vec3 arrays for DL (+0x1f0/+0x1f8, +0x200/+0x208) and Hemi (+0x1a8/+0x1b0)
                        v_arr1 = obj + 0x210
                        v_arr2 = obj + 0x220
                        h.write_u32(obj + 0x1f0, 3)
                        h.write_u64(obj + 0x1f8, v_arr1)
                        h.write_u32(obj + 0x200, 2)
                        h.write_u64(obj + 0x208, v_arr2)
                        h.write_u32(obj + 0x1a8, 3)
                        h.write_u64(obj + 0x1b0, v_arr1)
                    ptr_idx += 1

        populate_grp(grp0, 0x10000, 0)
        populate_grp(grp1, 0x18000, 3)

        def stub_rtti_true(har, side, addr, args):
            (har.uc_trace if side == "uc" else har.c_trace).append(("rtti1", args[0], args[1]))
            return 1

        def stub_rtti_false(har, side, addr, args):
            (har.uc_trace if side == "uc" else har.c_trace).append(("rtti0", args[0], args[1]))
            return 0

        def stub_guard_acq(har, side, addr, args):
            (har.uc_trace if side == "uc" else har.c_trace).append(("g_acq", args[0]))
            return 1

        def stub_guard_rel(har, side, addr, args):
            (har.uc_trace if side == "uc" else har.c_trace).append(("g_rel", args[0]))
            if side == "uc":
                har.mu.mem_write(args[0], b"\x01")
            else:
                ctypes.memmove(har.host_mem_ptr + args[0], b"\x01", 1)
            return None

        def stub_29daa30(har, side, addr, args):
            slot = args[2] & 0xFFFFFFFF
            src  = args[3]
            nbytes = 4 if slot == 5 else 16
            payload = har.read_uc(src, nbytes) if side == "uc" else har.read_c(src, nbytes)
            (har.uc_trace if side == "uc" else har.c_trace).append(
                ("29daa30", args[0], args[1], slot, args[4], args[5], payload.hex())
            )
            return None

        def stub_29dab90(har, side, addr, args):
            (har.uc_trace if side == "uc" else har.c_trace).append(
                ("29dab90", args[0], args[1], args[2], args[3], args[4], args[5], args[6])
            )
            return None

        def stub_2addf10(har, side, addr, args):
            s0 = har.read_sreg_u32(side, 0)
            s1 = har.read_sreg_u32(side, 1)
            (har.uc_trace if side == "uc" else har.c_trace).append(
                ("2addf10", args[0], args[1], args[2], args[3], s0, s1)
            )
            return None

        def stub_cb(har, side, addr, args):
            payload = har.read_uc(args[1], 24) if side == "uc" else har.read_c(args[1], 24)
            (har.uc_trace if side == "uc" else har.c_trace).append(("cb", args[0], payload.hex()))
            return None

        def stub_29c3a70(har, side, addr, args):
            gmem = har.read_uc(args[0], 24) if side == "uc" else har.read_c(args[0], 24)
            (har.uc_trace if side == "uc" else har.c_trace).append(("29c3a70", gmem.hex(), args[1]))
            return None

        def stub_v20_custom(har, side, addr, args):
            (har.uc_trace if side == "uc" else har.c_trace).append(("v20", args[0]))
            return 0x40

        stubs = {
            STUB_RTTI_TRUE:  stub_rtti_true,
            STUB_RTTI_FALSE: stub_rtti_false,
            STUB_CB:         stub_cb,
            STUB_GUARD_ACQ:  stub_guard_acq,
            STUB_GUARD_REL:  stub_guard_rel,
            0x029daa30:      stub_29daa30,
            0x029dab90:      stub_29dab90,
            0x02addf10:      stub_2addf10,
            0x029c3a70:      stub_29c3a70,
        }
        if v20_mode == 2:
            stubs[STUB_V20_CUSTOM] = stub_v20_custom

        h.run_both(
            0x02adf3e0, "hle_game_02adf3e0",
            [self_va, w1],
            stubs=stubs,
            check_mem=[(arr390, 3 * 0xb8)],
            check_ret_w0=False,
            check_ret_x0=True,
        )
    print(f"  PASS: {n_cases}/{n_cases} cases 0-ULP bit-exact (REAL 0x029c4910/0x029dad00/0x029a60a0 in Unicorn)!")


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert main_nso.exists(), f"NSO not found: {main_nso}"

    with tempfile.TemporaryDirectory() as td:
        lib = compile_shared_lib(Path(td))
        count = lib.test_t13_count()
        assert count == 9, f"Expected 9 T13 FLD entries, got {count}"
        h = Harness(main_nso, lib)

        test_01162dc0(h)
        test_0176d7e0(h)
        test_02adc4e0(h)
        test_01667700(h)
        test_025c0760(h)
        test_02951f30(h)
        test_02adf390(h)
        test_02adcbf0(h)
        test_02adf3e0(h)

    print("\nALL 9 TIER-13 FLD FUNCTIONS PASSED 100% BIT-EXACT UNICORN DIFFERENTIAL VERIFICATION!")


if __name__ == "__main__":
    main()
