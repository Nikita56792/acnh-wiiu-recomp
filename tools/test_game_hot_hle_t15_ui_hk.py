#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  - runtime/hle/game_hot_hle_t15_ui_hk.c:
      Group A (nn::ui2d):
        1. 0x0292f060: nn::ui2d::Pane::CalculateMtx (no-rot, Z-rot, 3D-rot, parent/origin/scale)
        2. 0x0292a500: nn::ui2d::Material::CalculateColors (all color/alpha/TEV/indirect/tail-call modes)
        3. 0x0292a1c0: nn::ui2d::Material::CalculateTexCoords (SRT, Y-flip, memset elision, tail 0x0292a8e0)
        4. 0x02929e10: nn::ui2d::Material::SetupConstantBuffer (full C chain + virtual Size + shader params)
      Group B (Havok / Phive):
        5. 0x0311cc80: Havok cloth inverse-transpose matrix loop (inlined 0x02fcbfd0 + 0x0301aeb0 + realloc)
        6. 0x02f57ac0: phive skeleton bone-transform getter (in/out-of-bounds, tail-call 0x02f57b20)
      Group C (aal / Audio Worker):
        7. 0x02b87da0: aal param combine (all float sign/NaN combos, sub-array loop, flags)
        8. 0x02b92ad0: aal elapsed audio frame updater (atomic load/store + optional tail 0x02b99280)
        9. 0x02b91780: aal::drainCmdQueue (memmove, virtual callbacks, dynamic push, stack ctx_va)
       10. 0x02b91690: aal::System::calcAudioFrame (div3 across 64-bit range, frame delta wraparound)
       11. 0x02bd5320: aal sound priority comparator (inlined 0x02b89ee0 + virtual + NaN/tie-break)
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
    UC_ARM64_REG_X30, UC_ARM64_REG_SP,
    UC_ARM64_REG_Q0, UC_ARM64_REG_CPACR_EL1,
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

CALLEE_SAVED_REGS = [
    (19, UC_ARM64_REG_X19), (20, UC_ARM64_REG_X20), (21, UC_ARM64_REG_X21),
    (22, UC_ARM64_REG_X22), (23, UC_ARM64_REG_X23), (24, UC_ARM64_REG_X24),
    (25, UC_ARM64_REG_X25), (26, UC_ARM64_REG_X26), (27, UC_ARM64_REG_X27),
    (28, UC_ARM64_REG_X28), (29, UC_ARM64_REG_X29), (30, UC_ARM64_REG_X30),
]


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
#include <math.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"
#include "game_hot_hle_t15_ui_hk.h"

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

uint32_t test_t15_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_t15_ui_hk_entries(&n);
    return n;
}

uint32_t test_t15_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t15_ui_hk_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t15_ui_hk_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t15_ui_hk_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t15_ui_hk.c"),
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
    lib.test_t15_count.restype = ctypes.c_uint32
    lib.test_t15_pc.argtypes = [ctypes.c_uint32]
    lib.test_t15_pc.restype = ctypes.c_uint32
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


def build_sincos_table() -> bytes:
    """Realistic 256-entry nn::util::detail::SinCosSampleTable: {cos, sin, dcos, dsin}."""
    out = bytearray()
    for i in range(256):
        a0 = 2.0 * math.pi * (i / 256.0)
        a1 = 2.0 * math.pi * ((i + 1) / 256.0)
        c0, s0 = math.cos(a0), math.sin(a0)
        c1, s1 = math.cos(a1), math.sin(a1)
        out.extend(struct.pack("<4f", c0, s0, c1 - c0, s1 - s0))
    return bytes(out)


def rand_f32(rng: random.Random, scale: float = 10.0) -> float:
    r = rng.random()
    if r < 0.10:
        return rng.choice([0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 1e-4, -1e-4, 2.0, -2.0])
    return struct.unpack("<f", struct.pack("<f", rng.uniform(-scale, scale)))[0]


def rand_f32_with_nan(rng: random.Random, scale: float = 5.0) -> float:
    r = rng.random()
    if r < 0.06:
        return float("nan")
    if r < 0.20:
        return rng.choice([0.0, -0.0, 1.0, -1.0, -0.25, 0.25, 1e-6, -1e-6])
    return struct.unpack("<f", struct.pack("<f", rng.uniform(-scale, scale)))[0]


class DiffHarness:
    """Runs a function simultaneously on Unicorn ARM64 (real NSO) and host C HLE."""

    def __init__(self, lib: ctypes.CDLL, nso_img: bytes, nso_sz: int):
        self.lib = lib
        self.nso_img = nso_img
        self.nso_sz = nso_sz

        # Build host arena (0 .. ARENA_SIZE)
        self.host_buf = (ctypes.c_uint8 * ARENA_SIZE)()
        self.host_ptr = ctypes.addressof(self.host_buf)
        ctypes.memmove(self.host_ptr + MAIN_BASE, nso_img, nso_sz)

        # Build Unicorn instance
        self.uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.uc.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
        self.uc.mem_write(RET_LR, ARM64_RET_INSN)
        self.uc.mem_map(MAIN_BASE, nso_sz, UC_PROT_ALL)
        self.uc.mem_write(MAIN_BASE, nso_img)
        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        # Populate nn::util SinCos GOT entries at HEAP_BASE + 0x3F0000
        self.sincos_base = HEAP_BASE + 0x3F0000
        self.half_round_va = self.sincos_base + 0x0000
        self.deg180_va     = self.sincos_base + 0x0010
        self.sincos_tab_va = self.sincos_base + 0x0100
        self.write_both(self.half_round_va, struct.pack("<I", 0x80000000))
        self.write_both(self.deg180_va, struct.pack("<f", 180.0))
        self.write_both(self.sincos_tab_va, build_sincos_table())
        self.write_both(0x043179E0, struct.pack("<Q", self.half_round_va))
        self.write_both(0x043178E0, struct.pack("<Q", self.deg180_va))
        self.write_both(0x043179E8, struct.pack("<Q", self.sincos_tab_va))

        self._active_stubs = {}
        self._uc_log = []
        self._c_log = []

        # Hook code for stubs in Unicorn
        self._hook_handle = self.uc.hook_add(UC_HOOK_CODE, self._uc_code_hook)

        # Callback for host C guest_call
        self._c_cb = GUEST_CALL_CB(self._c_guest_call)
        self.lib.test_set_guest_callback(self._c_cb)

    def write_both(self, va: int, data: bytes):
        self.uc.mem_write(va, data)
        ctypes.memmove(self.host_ptr + va, data, len(data))

    def read_uc(self, va: int, size: int) -> bytes:
        return bytes(self.uc.mem_read(va, size))

    def read_c(self, va: int, size: int) -> bytes:
        return ctypes.string_at(self.host_ptr + va, size)

    def set_stubs(self, stubs: dict):
        """stubs maps guest_va -> fn(backend, rw, regs) where backend in ('uc', 'c').
        fn receives (mem_read, mem_write, get_x, set_x, set_s0, log_list)."""
        self._active_stubs = stubs
        # Ensure stub addresses in STUB_BASE have a valid instruction if needed
        for va in stubs:
            if STUB_BASE <= va < STUB_BASE + 0x10000:
                self.uc.mem_write(va, ARM64_RET_INSN)

    def _uc_code_hook(self, uc, address, size, user_data):
        fn = self._active_stubs.get(address)
        if fn is None:
            return
        def mem_read(a, n):
            return bytes(uc.mem_read(a, n))
        def mem_write(a, b):
            uc.mem_write(a, b)
        def get_x(idx):
            reg_map = [UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
                       UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
                       UC_ARM64_REG_X8]
            return uc.reg_read(reg_map[idx])
        def set_x(idx, val):
            reg_map = [UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
                       UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
                       UC_ARM64_REG_X8]
            uc.reg_write(reg_map[idx], val & 0xFFFFFFFFFFFFFFFF)
        def set_s0(val_f32):
            u = struct.unpack("<I", struct.pack("<f", val_f32))[0]
            uc.reg_write(UC_ARM64_REG_Q0, u)
        fn("uc", mem_read, mem_write, get_x, set_x, set_s0, self._uc_log)
        # Return to LR
        lr = uc.reg_read(UC_ARM64_REG_X30)
        uc.reg_write(UC_ARM64_REG_X30, lr)
        from unicorn.arm64_const import UC_ARM64_REG_PC
        uc.reg_write(UC_ARM64_REG_PC, lr)

    def _c_guest_call(self, cpu_ptr, addr):
        c = cpu_ptr.contents
        fn = self._active_stubs.get(addr)
        if fn is None:
            raise RuntimeError(f"Unstubbed C guest_call to 0x{addr:08x}")
        def mem_read(a, n):
            return ctypes.string_at(self.host_ptr + a, n)
        def mem_write(a, b):
            ctypes.memmove(self.host_ptr + a, b, len(b))
        def get_x(idx):
            return int(c.x[idx])
        def set_x(idx, val):
            c.x[idx] = val & 0xFFFFFFFFFFFFFFFF
        def set_s0(val_f32):
            bs = struct.pack("<f", val_f32)
            for k in range(4):
                c.v[0].b[k] = bs[k]
            for k in range(4, 16):
                c.v[0].b[k] = 0
        fn("c", mem_read, mem_write, get_x, set_x, set_s0, self._c_log)

    def run_both(self, fn_va: int, args: list[int], stack_args: bytes = b"",
                 check_x0: bool = False, check_regions: list[tuple[int, int]] = (),
                 check_log: bool = False, label: str = ""):
        self._uc_log = []
        self._c_log = []

        sp_init = STACK_BASE + STACK_SIZE - 0x1000
        if stack_args:
            self.write_both(sp_init, stack_args)

        # Initialize callee-saved sentinels
        sentinels = {idx: (0xCAFE000000000000 | (idx << 8) | 0x5A) for idx, _ in CALLEE_SAVED_REGS}
        sentinels[30] = RET_LR

        # Setup Unicorn regs
        arg_regs = [UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
                    UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7]
        for i in range(8):
            self.uc.reg_write(arg_regs[i], (args[i] if i < len(args) else 0) & 0xFFFFFFFFFFFFFFFF)
        for idx, ureg in CALLEE_SAVED_REGS:
            self.uc.reg_write(ureg, sentinels[idx])
        self.uc.reg_write(UC_ARM64_REG_SP, sp_init)

        # Setup C Cpu
        cpu = Cpu()
        cpu.mem = self.host_ptr
        cpu.sp = sp_init
        for i in range(8):
            cpu.x[i] = (args[i] if i < len(args) else 0) & 0xFFFFFFFFFFFFFFFF
        for idx, _ in CALLEE_SAVED_REGS:
            cpu.x[idx] = sentinels[idx]

        # Run Unicorn
        self.uc.emu_start(fn_va, RET_LR, count=200000)

        # Run C HLE
        ok = self.lib.test_invoke(fn_va, ctypes.byref(cpu))
        assert ok == 1, f"test_invoke failed for 0x{fn_va:08x}"

        # Verify callee-saved registers & SP
        assert cpu.sp == sp_init, f"[{label}] C SP clobbered: 0x{cpu.sp:x} != 0x{sp_init:x}"
        assert self.uc.reg_read(UC_ARM64_REG_SP) == sp_init, f"[{label}] UC SP clobbered"
        for idx, ureg in CALLEE_SAVED_REGS:
            assert cpu.x[idx] == sentinels[idx], f"[{label}] C x{idx} clobbered: 0x{cpu.x[idx]:x}"
            assert self.uc.reg_read(ureg) == sentinels[idx], f"[{label}] UC x{idx} clobbered"

        if check_x0:
            uc_x0 = self.uc.reg_read(UC_ARM64_REG_X0)
            c_x0 = int(cpu.x[0])
            if uc_x0 != c_x0:
                raise AssertionError(f"[{label}] x0 mismatch: UC=0x{uc_x0:016x} C=0x{c_x0:016x}")

        if check_log:
            if self._uc_log != self._c_log:
                raise AssertionError(
                    f"[{label}] call log mismatch:\n  UC={self._uc_log}\n  C ={self._c_log}"
                )

        for va, sz in check_regions:
            b_uc = self.read_uc(va, sz)
            b_c = self.read_c(va, sz)
            if b_uc != b_c:
                # Find first mismatching word/byte
                for off in range(0, sz, 4):
                    if b_uc[off:off+4] != b_c[off:off+4]:
                        u_uc = struct.unpack_from("<I", b_uc, off)[0] if off + 4 <= sz else 0
                        u_c = struct.unpack_from("<I", b_c, off)[0] if off + 4 <= sz else 0
                        f_uc = struct.unpack_from("<f", b_uc, off)[0] if off + 4 <= sz else 0.0
                        f_c = struct.unpack_from("<f", b_c, off)[0] if off + 4 <= sz else 0.0
                        raise AssertionError(
                            f"[{label}] mem mismatch at 0x{va+off:08x} (+0x{off:x}): "
                            f"UC=0x{u_uc:08x} ({f_uc!r}) vs C=0x{u_c:08x} ({f_c!r})"
                        )


# ============================================================================
# Individual Function Differential Test Suites
# ============================================================================

def test_0292f060(h: DiffHarness, rng: random.Random) -> int:
    """0x0292f060: nn::ui2d::Pane::CalculateMtx"""
    h.set_stubs({})
    pane_va   = HEAP_BASE + 0x001000
    parent_va = HEAP_BASE + 0x002000
    di_va     = HEAP_BASE + 0x003000
    dmtx_va   = HEAP_BASE + 0x004000
    cases = 0

    rot_modes = ["none", "z_only", "3d_x", "3d_y", "3d_all", "z_large", "3d_large", "neg_zero"]
    for trial in range(160):
        mode = rot_modes[trial % len(rot_modes)]
        has_parent = (trial % 5) != 0
        di_flag = (trial >> 1) & 1
        pane_flag58 = 0x04 if ((trial >> 2) & 1) else 0x00
        orig_x = (trial % 3) if has_parent else 0
        orig_y = ((trial // 3) % 3) if has_parent else 0
        orig_byte = ((orig_y & 3) << 6) | ((orig_x & 3) << 4) | (rng.randint(0, 15))

        pane = bytearray(0x100)
        parent = bytearray(0x100)
        di = bytearray(0x100)
        dmtx = bytearray(0x40)

        struct.pack_into("<Q", pane, 0x18, parent_va if has_parent else 0)
        tx, ty, tz = rand_f32(rng, 500.0), rand_f32(rng, 500.0), rand_f32(rng, 100.0)
        struct.pack_into("<3f", pane, 0x30, tx, ty, tz)
        if mode == "none":
            rx, ry, rz = 0.0, 0.0, 0.0
        elif mode == "neg_zero":
            rx, ry, rz = -0.0, -0.0, -0.0
        elif mode == "z_only":
            rx, ry, rz = 0.0, 0.0, rng.uniform(-179.0, 179.0)
            if rz == 0.0: rz = 37.5
        elif mode == "z_large":
            rx, ry, rz = 0.0, 0.0, rng.choice([-725.25, -360.0, -270.5, 180.0, 270.25, 1080.75, 1e6])
        elif mode == "3d_x":
            rx, ry, rz = rng.uniform(-179.0, 179.0) or 15.0, 0.0, 0.0
        elif mode == "3d_y":
            rx, ry, rz = 0.0, rng.uniform(-179.0, 179.0) or -25.0, 0.0
        elif mode == "3d_all":
            rx, ry, rz = rng.uniform(-180.0, 180.0) or 11.0, rng.uniform(-180.0, 180.0), rng.uniform(-180.0, 180.0)
        else:
            rx, ry, rz = rng.uniform(-1000.0, 1000.0) or 222.0, rng.uniform(-1000.0, 1000.0), rng.uniform(-1000.0, 1000.0)
        struct.pack_into("<3f", pane, 0x3C, rx, ry, rz)
        struct.pack_into("<2f", pane, 0x48, rand_f32(rng, 4.0), rand_f32(rng, 4.0))
        pane[0x58] = pane_flag58
        pane[0x5B] = orig_byte

        # Parent size & mtx
        struct.pack_into("<2f", parent, 0x50, rand_f32(rng, 400.0), rand_f32(rng, 400.0))
        for k in range(12):
            struct.pack_into("<f", parent, 0x70 + k * 4, rand_f32(rng, 5.0))
            struct.pack_into("<f", dmtx, k * 4, rand_f32(rng, 5.0))

        struct.pack_into("<Q", di, 0x08, dmtx_va)
        struct.pack_into("<2f", di, 0x10, rand_f32(rng, 2.0), rand_f32(rng, 2.0))
        di[0x1C] = di_flag

        h.write_both(pane_va, bytes(pane))
        h.write_both(parent_va, bytes(parent))
        h.write_both(di_va, bytes(di))
        h.write_both(dmtx_va, bytes(dmtx))

        h.run_both(0x0292F060, [pane_va, di_va],
                   check_regions=[(pane_va + 0x70, 0x30)],
                   label=f"0292f060#{trial}({mode})")
        cases += 1
    return cases


def test_0292a500(h: DiffHarness, rng: random.Random) -> int:
    """0x0292a500: nn::ui2d::Material::CalculateColors"""
    mat_va  = HEAP_BASE + 0x010000
    di_va   = HEAP_BASE + 0x011000
    c8_va   = HEAP_BASE + 0x011400
    cb_va   = HEAP_BASE + 0x012000
    ext_va  = HEAP_BASE + 0x013000
    blob_va = HEAP_BASE + 0x014000

    def mk_tail_stub(tag):
        def _stub(be, mr, mw, gx, sx, ss0, log):
            log.append((tag, gx(0), gx(1), gx(2), gx(3), gx(4)))
        return _stub

    h.set_stubs({
        0x0292B950: mk_tail_stub("tail_0292b950"),
        0x0292BF40: mk_tail_stub("tail_0292bf40"),
    })

    cases = 0
    for trial in range(140):
        mat = bytearray(0x80)
        di = bytearray(0x200)
        c8 = bytearray(0x80)
        cb = bytearray([0xCC] * 0x100)
        ext = bytearray(0x40)
        blob = bytearray(0x200)

        # Tail call modes on first 6 trials
        if trial < 3:
            w14 = 0x10000 | rng.randint(0, 0xFFFF)
        elif trial < 6:
            w14 = 0x20000 | rng.randint(0, 0xFFFF)
        else:
            tex_cnt = trial % 4
            tev_cnt = (trial // 4) % 8
            w14 = tex_cnt | (tev_cnt << 6)

        flg49 = (rng.randint(0, 7) << 2) | (rng.randint(0, 3))
        if (flg49 & 0x18) != 0:
            struct.pack_into("<Q", mat, 0x08, ext_va)
            for k in range(8):
                struct.pack_into("<f", ext, k * 4, rand_f32(rng, 2.0))
        else:
            for k in range(8):
                mat[0x08 + k] = rng.randint(0, 255)

        b10 = (rng.randint(0, 3)) | (rng.randint(0, 3) << 2) | (rng.randint(0, 3) << 4) \
            | (rng.randint(0, 7) << 6) | (rng.randint(0, 3) << 10) | ((trial & 1) << 12)
        struct.pack_into("<I", mat, 0x10, b10)
        struct.pack_into("<I", mat, 0x14, w14)
        struct.pack_into("<Q", mat, 0x18, blob_va)
        struct.pack_into("<I", mat, 0x34, 0x20)
        mat[0x49] = flg49

        # Fill blob with random bytes + valid indirect floats at ind offset
        for i in range(len(blob)):
            blob[i] = rng.choice([0, 1, 1, 2])
        x11 = ((b10 >> 2) & 3) * 0x14 + ((b10 >> 8) & 0xC)
        x13 = (((b10 & 3) << 4) + (b10 & 0x30)) | ((b10 >> 6) & 8)
        ind_off = x11 + x13
        struct.pack_into("<3f", blob, ind_off, rng.uniform(-720.0, 720.0), rand_f32(rng, 4.0), rand_f32(rng, 4.0))

        struct.pack_into("<Q", di, 0xC8, c8_va)
        struct.pack_into("<Q", c8, 0x38, cb_va)

        h.write_both(mat_va, bytes(mat))
        h.write_both(di_va, bytes(di))
        h.write_both(c8_va, bytes(c8))
        h.write_both(cb_va, bytes(cb))
        h.write_both(ext_va, bytes(ext))
        h.write_both(blob_va, bytes(blob))

        h.run_both(0x0292A500, [mat_va, di_va, 0x1111, 0x2222, 0x3333],
                   check_regions=[(cb_va, 0x100)],
                   check_log=True,
                   label=f"0292a500#{trial}")
        cases += 1
    return cases


def test_0292a1c0(h: DiffHarness, rng: random.Random) -> int:
    """0x0292a1c0: nn::ui2d::Material::CalculateTexCoords"""
    mat_va  = HEAP_BASE + 0x020000
    di_va   = HEAP_BASE + 0x021000
    c8_va   = HEAP_BASE + 0x021400
    cb_va   = HEAP_BASE + 0x022000
    blob_va = HEAP_BASE + 0x024000

    def stub_memset(be, mr, mw, gx, sx, ss0, log):
        dst, val, n = gx(0), gx(1) & 0xFF, gx(2)
        mw(dst, bytes([val]) * n)
        sx(0, dst)

    def stub_tail_a8e0(be, mr, mw, gx, sx, ss0, log):
        log.append(("tail_0292a8e0", gx(0), gx(1), gx(2), gx(3)))

    h.set_stubs({
        0x0320E440: stub_memset,
        0x0292A8E0: stub_tail_a8e0,
    })

    cases = 0
    for trial in range(120):
        mat = bytearray(0x80)
        di = bytearray(0x200)
        c8 = bytearray(0x80)
        cb = bytearray([0xAA] * 0x140)
        blob = bytearray(0x200)

        t_maps = trial % 4
        t_srts = (trial // 4) % 4
        n_tcg  = (trial // 16) % 4
        max_tex = rng.randint(0, 3)
        w14 = t_maps | (t_srts << 2) | (n_tcg << 4)
        b10 = t_maps | (t_srts << 2)

        struct.pack_into("<I", mat, 0x10, b10)
        struct.pack_into("<I", mat, 0x14, w14)
        struct.pack_into("<Q", mat, 0x18, blob_va)
        struct.pack_into("<I", mat, 0x30, 0x10)

        tex_off = (b10 & 3) << 4
        tcg_off = ((b10 >> 2) & 3) * 0x14 + tex_off
        for i in range(3):
            srt = tex_off + i * 0x14
            struct.pack_into("<5f", blob, srt,
                             rand_f32(rng, 2.0), rand_f32(rng, 2.0),
                             rng.uniform(-720.0, 720.0),
                             rand_f32(rng, 3.0), rand_f32(rng, 3.0))
            blob[tcg_off + i * 16 + 1] = rng.choice([0, 1, 2, 5, 6, 7])

        struct.pack_into("<Q", di, 0xC8, c8_va)
        di[0x18D] = max_tex
        di[0x188:0x18B] = b"\x55\x55\x55"
        struct.pack_into("<Q", c8, 0x38, cb_va)

        h.write_both(mat_va, bytes(mat))
        h.write_both(di_va, bytes(di))
        h.write_both(c8_va, bytes(c8))
        h.write_both(cb_va, bytes(cb))
        h.write_both(blob_va, bytes(blob))

        h.run_both(0x0292A1C0, [mat_va, di_va, 0xABCD, 0xEF01],
                   check_regions=[(cb_va, 0x140), (di_va + 0x180, 0x20)],
                   check_log=True,
                   label=f"0292a1c0#{trial}")
        cases += 1
    return cases


def test_02929e10(h: DiffHarness, rng: random.Random) -> int:
    """0x02929e10: nn::ui2d::Material::SetupConstantBuffer (end-to-end with real 0x0292a1c0 & 0x0292a500!)"""
    mat_va   = HEAP_BASE + 0x030000
    di_va    = HEAP_BASE + 0x031000
    c8_va    = HEAP_BASE + 0x031400
    cb_va    = HEAP_BASE + 0x032000
    cbcol_va = HEAP_BASE + 0x033000
    blob_va  = HEAP_BASE + 0x034000
    tex_va   = HEAP_BASE + 0x035000
    tvtbl_va = HEAP_BASE + 0x035100
    param_vas = [HEAP_BASE + 0x036000 + i * 0x200 for i in range(3)]
    vfn_size_va = STUB_BASE + 0x100

    size_pair = [128, 64]

    def stub_memset(be, mr, mw, gx, sx, ss0, log):
        dst, val, n = gx(0), gx(1) & 0xFF, gx(2)
        mw(dst, bytes([val]) * n)
        sx(0, dst)

    def stub_tail_a8e0(be, mr, mw, gx, sx, ss0, log):
        log.append(("a8e0", gx(0), gx(1), gx(2), gx(3)))

    def stub_tail_b950(be, mr, mw, gx, sx, ss0, log):
        log.append(("b950", gx(0), gx(1), gx(2), gx(3), gx(4)))

    def stub_tail_bf40(be, mr, mw, gx, sx, ss0, log):
        log.append(("bf40", gx(0), gx(1), gx(2), gx(3), gx(4)))

    def stub_tex_size(be, mr, mw, gx, sx, ss0, log):
        out_ptr = gx(8)
        mw(out_ptr, struct.pack("<HH", size_pair[0], size_pair[1]))
        log.append(("tex_size", gx(0), size_pair[0], size_pair[1]))

    h.set_stubs({
        0x0320E440: stub_memset,
        0x0292A8E0: stub_tail_a8e0,
        0x0292B950: stub_tail_b950,
        0x0292BF40: stub_tail_bf40,
        vfn_size_va: stub_tex_size,
    })

    def shader_param_off(b):
        w11 = (((b & 3) << 4) + (b & 0x30)) | ((b >> 6) & 8)
        w12 = ((b >> 4) & 0x1C) + ((b >> 8) & 0xC) + ((b >> 12) & 8) \
            + ((b >> 12) & 1) * 0xC + ((b >> 16) & 1) * 0x1C \
            + ((b >> 12) & 0x10) * ((b >> 6) & 7)
        w10 = ((b >> 17) & 1) * 0x74 + w12 + w11
        w13 = ((b >> 13) & 3) + ((b >> 2) & 3)
        return w13 * 0x14 + w10

    cases = 0
    for trial in range(80):
        mat = bytearray(0x80)
        di = bytearray(0x200)
        c8 = bytearray(0x80)
        cb = bytearray([0x77] * 0x300)
        blob = bytearray(0x400)
        tex = bytearray(0x40)
        tvtbl = bytearray(0x40)

        t_maps = trial % 3
        t_srts = (trial // 3) % 3
        n_tcg  = (trial // 9) % 3
        n_sp   = (trial // 27) % 4
        b10 = t_maps | (t_srts << 2) | (rng.randint(0, 1) << 12) | (rng.randint(0, 1) << 16)
        w14 = t_maps | (t_srts << 2) | (n_tcg << 4) | (rng.randint(0, 3) << 6) | (n_sp << 18)
        if trial % 19 == 0:
            w14 |= 0x10000
        elif trial % 23 == 0:
            w14 |= 0x20000

        flg49 = (0x02 if (trial % 7 == 0) else 0x00) | (rng.choice([0, 4]))
        hi48 = 0xF if (trial % 4 == 0) else rng.randint(0, 14)
        mat[0x48] = (hi48 << 4) | rng.randint(0, 15)
        mat[0x49] = flg49
        struct.pack_into("<H", mat, 0x4A, rng.randint(0, 100))
        for k in range(8):
            mat[0x08 + k] = rng.randint(0, 255)
        struct.pack_into("<I", mat, 0x10, b10)
        struct.pack_into("<I", mat, 0x14, w14)
        struct.pack_into("<Q", mat, 0x18, blob_va)
        struct.pack_into("<Q", mat, 0x20, 0 if (trial % 2 == 0) else 0x06401234)
        struct.pack_into("<I", mat, 0x30, 0x00)
        struct.pack_into("<I", mat, 0x34, 0x240)

        # DrawInfo
        for k in range(16):
            struct.pack_into("<f", di, 0x10 + k * 4, rand_f32(rng, 2.0))
        struct.pack_into("<Q", di, 0xB8, 0x06409999)
        struct.pack_into("<Q", di, 0xC8, c8_va)
        di[0x18D] = rng.randint(0, 3)
        struct.pack_into("<Q", c8, 0x38, cb_va)

        # Texture object at blob+8: exercise all 3 fast-inlined TextureInfo::GetSize targets
        # (real ARM64 code in Unicorn!) plus unknown-vtable fallback.
        tex_res_va = HEAP_BASE + 0x035200
        tex_res = bytearray(0x40)
        tw_val = rng.choice([16, 64, 128, 256, 512, 1024])
        th_val = rng.choice([16, 32, 128, 256, 512])
        struct.pack_into("<Q", blob, 8, tex_va if (trial % 5 != 0) else 0)
        struct.pack_into("<Q", tex, 0, tvtbl_va)
        tex_mode = trial % 4
        if tex_mode == 0:
            struct.pack_into("<Q", tvtbl, 0x20, vfn_size_va)
            size_pair[0] = tw_val
            size_pair[1] = th_val
        elif tex_mode == 1:
            # Real 0x0247c8e0: PlacementTextureInfo / RenderTargetTextureInfo::GetSize
            struct.pack_into("<Q", tvtbl, 0x20, 0x0247C8E0)
            struct.pack_into("<HH", tex, 0x10, tw_val, th_val)
        elif tex_mode == 2:
            # Real 0x024a09f0: ResourceTextureInfo::GetSize
            struct.pack_into("<Q", tvtbl, 0x20, 0x024A09F0)
            struct.pack_into("<Q", tex, 0x10, tex_res_va)
            struct.pack_into("<II", tex_res, 0x24, tw_val, th_val)
            h.write_both(tex_res_va, bytes(tex_res))
        else:
            # Real 0x0293e1e0: DummyRenderTargetTextureInfo::GetSize (returns 0, 0 -> +inf)
            struct.pack_into("<Q", tvtbl, 0x20, 0x0293E1E0)

        # Shader params at sp_off
        sp_off = shader_param_off(b10)
        for j in range(3):
            pbuf = bytearray(0x180)
            old_v = rand_f32(rng, 5.0)
            new_v = old_v if (j == 1 and (trial & 1)) else rand_f32(rng, 5.0)
            struct.pack_into("<f", pbuf, 0x150, old_v)
            pbuf[0x158] = rng.randint(0, 0xFC)
            h.write_both(param_vas[j], bytes(pbuf))
            struct.pack_into("<f", blob, sp_off + j * 0x20, new_v)
            struct.pack_into("<Q", blob, sp_off + 0x18 + j * 0x20,
                             0 if (j == 2 and (trial % 5 == 0)) else param_vas[j])

        h.write_both(mat_va, bytes(mat))
        h.write_both(di_va, bytes(di))
        h.write_both(c8_va, bytes(c8))
        h.write_both(cb_va, bytes(cb))
        h.write_both(blob_va, bytes(blob))
        h.write_both(tex_va, bytes(tex))
        h.write_both(tvtbl_va, bytes(tvtbl))

        alpha = rng.randint(0, 255)
        a3 = trial % 3
        a4 = rng.randint(0, 3)
        arg8 = rng.randint(0, 0xFFFF)

        h.run_both(
            0x02929E10,
            [mat_va, di_va, alpha, a3, a4, 0x5555, 0x6666, 0x7777],
            stack_args=struct.pack("<H6x", arg8),
            check_regions=[
                (mat_va, 0x50),
                (di_va + 0x180, 0x18),
                (cb_va, 0x300),
                (param_vas[0] + 0x150, 0x10),
                (param_vas[1] + 0x150, 0x10),
                (param_vas[2] + 0x150, 0x10),
            ],
            check_log=True,
            label=f"02929e10#{trial}",
        )
        cases += 1

    # Wave F Eng 5: verify fast-inlined TextureInfo::GetSize targets (0x0247c8e0, 0x024a09f0, 0x0293e1e0)
    # against UNSTUBBED real ARM64 execution in Unicorn!
    res_va = HEAP_BASE + 0x035400
    for kind_idx, (vfn_real, tw_v, th_v) in enumerate([
        (0x0247C8E0, 256, 128),
        (0x0247C8E0, 64, 512),
        (0x0247C8E0, 1024, 1024),
        (0x024A09F0, 128, 64),
        (0x024A09F0, 512, 256),
        (0x024A09F0, 32, 32),
        (0x0293E1E0, 0, 0),
        (0x0293E1E0, 0, 0),
    ]):
        mat = bytearray(0x80)
        di = bytearray(0x200)
        c8 = bytearray(0x80)
        cb = bytearray([0x55] * 0x300)
        blob = bytearray(0x400)
        tex = bytearray(0x40)
        tvtbl = bytearray(0x40)
        res = bytearray(0x40)

        struct.pack_into("<I", mat, 0x10, 1)
        struct.pack_into("<I", mat, 0x14, 1)
        struct.pack_into("<Q", mat, 0x18, blob_va)
        struct.pack_into("<Q", mat, 0x20, 0x06401234)
        struct.pack_into("<I", mat, 0x30, 0x00)
        struct.pack_into("<I", mat, 0x34, 0x240)
        mat[0x48] = 0x11
        mat[0x49] = 0x00
        struct.pack_into("<H", mat, 0x4A, 2)

        for k in range(16):
            struct.pack_into("<f", di, 0x10 + k * 4, float(k + 1) * 0.25)
        struct.pack_into("<Q", di, 0xB8, 0x06409999)
        struct.pack_into("<Q", di, 0xC8, c8_va)
        di[0x18D] = 1
        struct.pack_into("<Q", c8, 0x38, cb_va)

        struct.pack_into("<Q", blob, 8, tex_va)
        struct.pack_into("<Q", tex, 0, tvtbl_va)
        struct.pack_into("<Q", tvtbl, 0x20, vfn_real)
        if vfn_real == 0x0247C8E0:
            struct.pack_into("<HH", tex, 0x10, tw_v, th_v)
        elif vfn_real == 0x024A09F0:
            struct.pack_into("<Q", tex, 0x10, res_va)
            struct.pack_into("<II", res, 0x24, tw_v | 0x12340000, th_v | 0x56780000)

        h.write_both(mat_va, bytes(mat))
        h.write_both(di_va, bytes(di))
        h.write_both(c8_va, bytes(c8))
        h.write_both(cb_va, bytes(cb))
        h.write_both(blob_va, bytes(blob))
        h.write_both(tex_va, bytes(tex))
        h.write_both(tvtbl_va, bytes(tvtbl))
        h.write_both(res_va, bytes(res))

        h.run_both(
            0x02929E10,
            [mat_va, di_va, 200, 0, 0, 0x5555, 0x6666, 0x7777],
            stack_args=struct.pack("<H6x", 0),
            check_regions=[(mat_va, 0x50), (di_va + 0x180, 0x18), (cb_va, 0x300)],
            check_log=True,
            label=f"02929e10#texinline_{kind_idx}_{hex(vfn_real)}",
        )
        cases += 1
    return cases


def test_0311cc80(h: DiffHarness, rng: random.Random) -> int:
    """0x0311cc80: Havok cloth inverse-transpose matrix loop (real unstubbed 0x02fcbfd0 + 0x0301aeb0!)"""
    obj_va   = HEAP_BASE + 0x040000
    src_va   = HEAP_BASE + 0x041000
    dst_va   = HEAP_BASE + 0x043000
    dst2_va  = HEAP_BASE + 0x045000

    def stub_reserve(be, mr, mw, gx, sx, ss0, log):
        # 0x02f6c750(alloc, reqCap, elemSize, oldData, size, &capFlags)
        log.append(("reserve", gx(0), gx(1), gx(2), gx(3), gx(4), gx(5)))
        mw(gx(5), struct.pack("<I", gx(1) & 0x3FFFFFFF))
        sx(0, dst2_va)

    h.set_stubs({0x02F6C750: stub_reserve})

    cases = 0
    for trial in range(50):
        cnt = rng.choice([0, 1, 2, 3, 5, 12])
        need_realloc = (trial % 4 == 0) and cnt > 0
        cap = (cnt - 1) if need_realloc else (cnt + rng.randint(0, 8))
        old_size = rng.choice([0, cnt, cnt + 1])
        alias = (trial % 7 == 0) and not need_realloc

        obj = bytearray(0x40)
        struct.pack_into("<Q", obj, 0x18, src_va)
        struct.pack_into("<I", obj, 0x20, cnt)
        struct.pack_into("<Q", obj, 0x28, src_va if alias else dst_va)
        struct.pack_into("<I", obj, 0x30, old_size)
        struct.pack_into("<I", obj, 0x34, cap | 0x80000000)

        src = bytearray(max(1, cnt) * 0x40)
        for i in range(cnt):
            for k in range(16):
                struct.pack_into("<f", src, i * 0x40 + k * 4, rand_f32(rng, 5.0))

        h.write_both(obj_va, bytes(obj))
        h.write_both(src_va, bytes(src))
        h.write_both(dst_va, bytes([0xEE] * (max(1, cnt) * 0x40)))
        h.write_both(dst2_va, bytes([0xDD] * (max(1, cnt) * 0x40)))

        out_va = dst2_va if need_realloc else (src_va if alias else dst_va)
        h.run_both(0x0311CC80, [obj_va],
                   check_regions=[(obj_va, 0x40), (out_va, max(1, cnt) * 0x40)],
                   check_log=True,
                   label=f"0311cc80#{trial}(cnt={cnt},realloc={need_realloc},alias={alias})")
        cases += 1
    return cases


def test_02f57ac0(h: DiffHarness, rng: random.Random) -> int:
    """0x02f57ac0: phive skeleton bone-transform getter"""
    skel_va  = HEAP_BASE + 0x050000
    flags_va = HEAP_BASE + 0x051000
    xf_va    = HEAP_BASE + 0x052000

    def stub_02f57b20(be, mr, mw, gx, sx, ss0, log):
        log.append(("tail_02f57b20", gx(0), gx(1)))
        sx(0, 0x06459999)

    h.set_stubs({0x02F57B20: stub_02f57b20})

    cases = 0
    for trial in range(60):
        n_flags = rng.choice([0, 1, 8, 32])
        n_xf    = rng.choice([0, 1, 8, 32])
        idx     = rng.choice([0, 1, 5, 7, 8, 31, 32, 0xFFFFFFFF])

        skel = bytearray(0x50)
        struct.pack_into("<I", skel, 0x20, n_xf)
        struct.pack_into("<Q", skel, 0x28, xf_va)
        struct.pack_into("<I", skel, 0x30, n_flags)
        struct.pack_into("<Q", skel, 0x38, flags_va)
        flags = bytes([rng.choice([0, 1, 2, 3, 0xFF]) for _ in range(64)])

        h.write_both(skel_va, bytes(skel))
        h.write_both(flags_va, flags)

        h.run_both(0x02F57AC0, [skel_va, idx],
                   check_x0=True,
                   check_log=True,
                   label=f"02f57ac0#{trial}")
        cases += 1
    return cases


def test_02b87da0(h: DiffHarness, rng: random.Random) -> int:
    """0x02b87da0: aal param combine (real unstubbed 0x02b82140!)"""
    h.set_stubs({})
    dst_va = HEAP_BASE + 0x060000
    a_va   = HEAP_BASE + 0x060100
    b_va   = HEAP_BASE + 0x060200
    d40_va = HEAP_BASE + 0x061000
    a40_va = HEAP_BASE + 0x061100
    b40_va = HEAP_BASE + 0x061200
    dbuf_va = HEAP_BASE + 0x062000
    abuf_va = HEAP_BASE + 0x062100
    bbuf_va = HEAP_BASE + 0x062200

    cases = 0
    for trial in range(100):
        has_sub = (trial % 4) != 0
        dn = rng.choice([0, 1, 2, 4, 8])
        an = rng.choice([1, 2, 4, 8])
        bn = rng.choice([1, 2, 4, 8])

        dst = bytearray(0x50)
        a = bytearray(0x50)
        b = bytearray(0x50)
        for off in [0x08, 0x0C, 0x10, 0x14, 0x18, 0x1C, 0x20, 0x24, 0x28, 0x30, 0x38]:
            struct.pack_into("<f", a, off, rand_f32_with_nan(rng, 4.0))
            struct.pack_into("<f", b, off, rand_f32_with_nan(rng, 4.0))
        struct.pack_into("<i", a, 0x2C, rng.randint(-100, 100))
        struct.pack_into("<i", b, 0x2C, rng.randint(-100, 100))
        struct.pack_into("<I", a, 0x34, rng.randint(0, 10000))
        struct.pack_into("<I", b, 0x34, rng.randint(0, 10000))

        struct.pack_into("<Q", dst, 0x40, d40_va if has_sub else 0)
        struct.pack_into("<Q", a, 0x40, a40_va if has_sub else 0)
        struct.pack_into("<Q", b, 0x40, b40_va if has_sub else 0)
        a[0x48] = rng.randint(0, 1)
        a[0x49] = rng.randint(0, 255)
        struct.pack_into("<H", a, 0x4A, rng.randint(0, 0xFFFF))
        b[0x48] = rng.randint(0, 2)
        b[0x49] = rng.randint(0, 255)
        struct.pack_into("<H", b, 0x4A, rng.randint(0, 0xFFFF))

        d40 = struct.pack("<I4xQf", dn, dbuf_va, 0.0)
        a40 = struct.pack("<I4xQf", an, abuf_va, rand_f32_with_nan(rng, 4.0))
        b40 = struct.pack("<I4xQf", bn, bbuf_va, rand_f32_with_nan(rng, 4.0))

        dbuf = bytearray([0xAA] * 32)
        abuf = struct.pack("<8f", *[rand_f32_with_nan(rng, 4.0) for _ in range(8)])
        bbuf = struct.pack("<8f", *[rand_f32_with_nan(rng, 4.0) for _ in range(8)])

        h.write_both(dst_va, bytes(dst))
        h.write_both(a_va, bytes(a))
        h.write_both(b_va, bytes(b))
        h.write_both(d40_va, d40)
        h.write_both(a40_va, a40)
        h.write_both(b40_va, b40)
        h.write_both(dbuf_va, bytes(dbuf))
        h.write_both(abuf_va, abuf)
        h.write_both(bbuf_va, bbuf)

        h.run_both(0x02B87DA0, [dst_va, a_va, b_va],
                   check_regions=[(dst_va, 0x50), (d40_va, 0x18), (dbuf_va, 32)],
                   label=f"02b87da0#{trial}")
        cases += 1
    return cases


def test_02b92ad0(h: DiffHarness, rng: random.Random) -> int:
    """0x02b92ad0: aal elapsed audio frame updater"""
    self_va = HEAP_BASE + 0x070000
    sys_va  = HEAP_BASE + 0x071000
    obj_va  = HEAP_BASE + 0x072000
    ret_val = [0]

    def stub_get_frames(be, mr, mw, gx, sx, ss0, log):
        log.append(("get_frames", gx(0)))
        sx(0, ret_val[0])

    def stub_tail_9280(be, mr, mw, gx, sx, ss0, log):
        log.append(("tail_02b99280", gx(0), gx(1)))

    h.set_stubs({
        0x03210900: stub_get_frames,
        0x02B99280: stub_tail_9280,
    })

    cases = 0
    for trial in range(40):
        prev = rng.choice([0, 1, 100, 0xFFFFFFFF, 0x100000005, 0xFFFFFFFFFFFFFFFE])
        cur  = rng.choice([0, 1, 105, 0x100000002, 0x200000010, 0xFFFFFFFFFFFFFFFF])
        has_1b8 = (trial % 2) == 0
        ret_val[0] = cur

        sys_b = bytearray(0x200)
        struct.pack_into("<Q", sys_b, 8, prev)
        struct.pack_into("<Q", sys_b, 0x1B8, obj_va if has_1b8 else 0)

        h.write_both(self_va, struct.pack("<Q", sys_va))
        h.write_both(sys_va, bytes(sys_b))

        h.run_both(0x02B92AD0, [self_va],
                   check_regions=[(sys_va, 0x20)],
                   check_log=True,
                   label=f"02b92ad0#{trial}")
        cases += 1
    return cases


def test_02b91780(h: DiffHarness, rng: random.Random) -> int:
    """0x02b91780: aal::drainCmdQueue (real unstubbed 0x02b92be0/bf0/ff0!)"""
    sys_va   = HEAP_BASE + 0x080000
    mgr_va   = HEAP_BASE + 0x081000
    q_va     = HEAP_BASE + 0x082000
    arr_va   = HEAP_BASE + 0x082100
    cmd_base = HEAP_BASE + 0x083000
    vtbl_va  = HEAP_BASE + 0x084000

    vfn_exec = STUB_BASE + 0x200
    vfn_done = STUB_BASE + 0x210
    vfn_kind = STUB_BASE + 0x220

    # Set global aal::System* at [[0x0431b670]] = [0x04a77fd8]
    glob_ptr_va = struct.unpack_from("<Q", h.nso_img, 0x0431B670 - MAIN_BASE)[0]
    h.write_both(glob_ptr_va, struct.pack("<Q", sys_va))
    sys_b = bytearray(0x200)
    struct.pack_into("<Q", sys_b, 0x190, mgr_va)
    h.write_both(sys_va, bytes(sys_b))

    vtbl = bytearray(0x60)
    struct.pack_into("<Q", vtbl, 0x10, vfn_done)
    struct.pack_into("<Q", vtbl, 0x38, vfn_kind)
    struct.pack_into("<Q", vtbl, 0x40, vfn_exec)
    h.write_both(vtbl_va, bytes(vtbl))

    def stub_memmove(be, mr, mw, gx, sx, ss0, log):
        dst, src, n = gx(0), gx(1), gx(2)
        if n > 0:
            mw(dst, mr(src, n))
        sx(0, dst)

    def stub_exec(be, mr, mw, gx, sx, ss0, log):
        cmd = gx(0)
        b_ret = mr(cmd + 8, 1)[0]
        push_va = struct.unpack("<Q", mr(cmd + 16, 8))[0]
        log.append(("exec", cmd, b_ret))
        if push_va != 0:
            # Dynamically enqueue a new command!
            cnt = struct.unpack("<I", mr(q_va, 4))[0]
            mw(arr_va + cnt * 8, struct.pack("<Q", push_va))
            mw(q_va, struct.pack("<I", cnt + 1))
        sx(0, b_ret)

    def stub_done(be, mr, mw, gx, sx, ss0, log):
        log.append(("done", gx(0)))

    def stub_kind(be, mr, mw, gx, sx, ss0, log):
        cmd = gx(0)
        k = mr(cmd + 9, 1)[0]
        log.append(("kind", cmd, k))
        sx(0, k)

    def stub_d50(be, mr, mw, gx, sx, ss0, log):
        sys_p = struct.unpack("<Q", mr(gx(0), 8))[0]
        log.append(("02b92d50", sys_p, gx(1)))

    def stub_dc0(be, mr, mw, gx, sx, ss0, log):
        sys_p = struct.unpack("<Q", mr(gx(0), 8))[0]
        log.append(("02b92dc0", sys_p, gx(1)))

    def stub_ee30(be, mr, mw, gx, sx, ss0, log):
        log.append(("02b9ee30", gx(0), gx(1)))

    h.set_stubs({
        0x0320E600: stub_memmove,
        vfn_exec: stub_exec,
        vfn_done: stub_done,
        vfn_kind: stub_kind,
        0x02B92D50: stub_d50,
        0x02B92DC0: stub_dc0,
        0x02B9EE30: stub_ee30,
    })

    cases = 0
    # Case 0: null queue
    h.run_both(0x02B91780, [0], check_log=True, label="02b91780#null")
    cases += 1

    for trial in range(40):
        cnt = rng.choice([0, 1, 2, 3, 5])
        arr = bytearray(64)
        for i in range(cnt):
            if trial % 7 == 0 and i == cnt // 2:
                struct.pack_into("<Q", arr, i * 8, 0)
            else:
                cva = cmd_base + i * 0x20
                c_b = bytearray(0x20)
                struct.pack_into("<Q", c_b, 0, vtbl_va)
                c_b[8] = rng.choice([0, 1, 2, 3])   # exec ret (bit0 tested!)
                c_b[9] = rng.choice([0, 1, 2, 3, 4]) # kind
                # Occasionally dynamically push cmd #6
                if trial % 5 == 0 and i == 0:
                    extra_va = cmd_base + 6 * 0x20
                    eb = bytearray(0x20)
                    struct.pack_into("<Q", eb, 0, vtbl_va)
                    eb[8] = 1
                    eb[9] = 2
                    h.write_both(extra_va, bytes(eb))
                    struct.pack_into("<Q", c_b, 16, extra_va)
                h.write_both(cva, bytes(c_b))
                struct.pack_into("<Q", arr, i * 8, cva)

        h.write_both(q_va, struct.pack("<I4xQ", cnt, arr_va))
        h.write_both(arr_va, bytes(arr))

        h.run_both(0x02B91780, [q_va],
                   check_regions=[(q_va, 0x10), (arr_va, 64)],
                   check_log=True,
                   label=f"02b91780#{trial}")
        cases += 1
    return cases


def test_02b91690(h: DiffHarness, rng: random.Random) -> int:
    """0x02b91690: aal::System::calcAudioFrame (end-to-end with real 0x02b92ad0, 0x02b91780, 0x02b92b40/b90!)"""
    ctx_va = HEAP_BASE + 0x090000
    sys_va = HEAP_BASE + 0x091000
    mgr_va = HEAP_BASE + 0x092000
    obj_va = HEAP_BASE + 0x093000
    frame_val = [0]

    glob_ptr_va = struct.unpack_from("<Q", h.nso_img, 0x0431B670 - MAIN_BASE)[0]
    h.write_both(glob_ptr_va, struct.pack("<Q", sys_va))

    def stub_get_frames(be, mr, mw, gx, sx, ss0, log):
        log.append(("get_frames", gx(0)))
        sx(0, frame_val[0])

    def stub_9280(be, mr, mw, gx, sx, ss0, log):
        log.append(("02b99280", gx(0), gx(1)))

    def stub_f1c0(be, mr, mw, gx, sx, ss0, log):
        log.append(("02b9f1c0", gx(0), gx(1)))
        sx(0, 0)  # empty/null queue (non-empty drainCmdQueue already exhaustively tested!)

    def stub_32108f0(be, mr, mw, gx, sx, ss0, log):
        log.append(("032108f0", gx(0), gx(1), gx(2)))

    def stub_2a20(be, mr, mw, gx, sx, ss0, log):
        log.append(("02b92a20", gx(0)))

    def stub_2f20(be, mr, mw, gx, sx, ss0, log):
        log.append(("02b92f20", gx(0)))

    def stub_2eb0(be, mr, mw, gx, sx, ss0, log):
        log.append(("02b92eb0", gx(0)))

    def stub_efe0(be, mr, mw, gx, sx, ss0, log):
        log.append(("02b9efe0", gx(0)))

    h.set_stubs({
        0x03210900: stub_get_frames,
        0x02B99280: stub_9280,
        0x02B9F1C0: stub_f1c0,
        0x032108F0: stub_32108f0,
        0x02B92A20: stub_2a20,
        0x02B92F20: stub_2f20,
        0x02B92EB0: stub_2eb0,
        0x02B9EFE0: stub_efe0,
    })

    test_frames = [
        0, 1, 2, 3, 4, 5, 6, 9, 10, 11, 12,
        0xFFFFFFFF, 0x100000000, 0x100000001, 0x100000002, 0x100000003,
        0xFFFFFFFFFFFFFFFC, 0xFFFFFFFFFFFFFFFD, 0xFFFFFFFFFFFFFFFE, 0xFFFFFFFFFFFFFFFF,
    ]
    cases = 0
    for trial, cur in enumerate(test_frames):
        frame_val[0] = cur
        prev10 = rng.choice([0, cur, (cur - 1) & 0xFFFFFFFFFFFFFFFF, (cur + 5) & 0xFFFFFFFFFFFFFFFF])
        prev20 = rng.choice([0, cur, (cur - 3) & 0xFFFFFFFFFFFFFFFF, (cur + 7) & 0xFFFFFFFFFFFFFFFF])

        sys_b = bytearray(0x200)
        struct.pack_into("<Q", sys_b, 0x08, (cur - 1) & 0xFFFFFFFFFFFFFFFF)
        struct.pack_into("<Q", sys_b, 0x10, prev10)
        struct.pack_into("<Q", sys_b, 0x20, prev20)
        struct.pack_into("<Q", sys_b, 0x88, 0x06401111)
        struct.pack_into("<Q", sys_b, 0x90, 0x06402222)
        struct.pack_into("<Q", sys_b, 0x190, mgr_va)
        struct.pack_into("<Q", sys_b, 0x1B8, obj_va if (trial % 2 == 0) else 0)

        h.write_both(ctx_va, struct.pack("<Q", sys_va))
        h.write_both(sys_va, bytes(sys_b))

        h.run_both(0x02B91690, [ctx_va, sys_va],
                   check_regions=[(sys_va, 0x30)],
                   check_log=True,
                   label=f"02b91690#{trial}(cur=0x{cur:x})")
        cases += 1
    return cases


def test_02bd5320(h: DiffHarness, rng: random.Random) -> int:
    """0x02bd5320: aal sound priority comparator (real unstubbed 0x02b89ee0!)"""
    a_va    = HEAP_BASE + 0x0A0000
    b_va    = HEAP_BASE + 0x0A1000
    a1e8_va = HEAP_BASE + 0x0A2000
    b1e8_va = HEAP_BASE + 0x0A2100
    a118_va = HEAP_BASE + 0x0A2200
    b118_va = HEAP_BASE + 0x0A2300
    vtbl_va = HEAP_BASE + 0x0A2400
    vfn_vol = STUB_BASE + 0x300

    vtbl = bytearray(0x60)
    struct.pack_into("<Q", vtbl, 0x48, vfn_vol)
    h.write_both(vtbl_va, bytes(vtbl))

    def stub_vol(be, mr, mw, gx, sx, ss0, log):
        obj = gx(0)
        v = struct.unpack("<f", mr(obj + 8, 4))[0]
        log.append(("vvol", obj))
        ss0(v)

    h.set_stubs({vfn_vol: stub_vol})

    cases = 0
    # Null edge cases
    for pa, pb in [(0, 0), (0, b_va), (a_va, 0)]:
        h.run_both(0x02BD5320, [pa, pb], check_x0=True, check_log=True, label=f"02bd5320#null({pa},{pb})")
        cases += 1

    for trial in range(100):
        a = bytearray(0x200)
        b = bytearray(0x200)
        mode_a = trial % 3
        mode_b = (trial // 3) % 3
        force_tie = (trial % 2) == 0

        f4_a = rand_f32_with_nan(rng, 2.0)
        fc_a = rand_f32_with_nan(rng, 2.0)
        f4_b = f4_a if force_tie else rand_f32_with_nan(rng, 2.0)
        fc_b = fc_a if force_tie else rand_f32_with_nan(rng, 2.0)
        if trial % 17 == 0:
            f4_a, fc_a = 1e8, 100.0  # saturating overflow test!

        struct.pack_into("<f", a, 0x1C, rand_f32_with_nan(rng, 5.0))
        struct.pack_into("<f", b, 0x1C, struct.unpack_from("<f", a, 0x1C)[0] if (trial % 7 == 0) else rand_f32_with_nan(rng, 5.0))
        struct.pack_into("<f", a, 0xF4, f4_a)
        struct.pack_into("<f", a, 0xFC, fc_a)
        struct.pack_into("<f", b, 0xF4, f4_b)
        struct.pack_into("<f", b, 0xFC, fc_b)

        va_ext = rand_f32(rng, 2.0)
        vb_ext = va_ext if force_tie else rand_f32(rng, 2.0)
        if mode_a == 0:
            struct.pack_into("<Q", a, 0x1E8, a1e8_va)
            h.write_both(a1e8_va, struct.pack("<24xf", va_ext))
        elif mode_a == 1:
            struct.pack_into("<Q", a, 0x118, a118_va)
            h.write_both(a118_va, struct.pack("<Qf", vtbl_va, va_ext))
        if mode_b == 0:
            struct.pack_into("<Q", b, 0x1E8, b1e8_va)
            h.write_both(b1e8_va, struct.pack("<24xf", vb_ext))
        elif mode_b == 1:
            struct.pack_into("<Q", b, 0x118, b118_va)
            h.write_both(b118_va, struct.pack("<Qf", vtbl_va, vb_ext))

        h.write_both(a_va, bytes(a))
        h.write_both(b_va, bytes(b))

        h.run_both(0x02BD5320, [a_va, b_va],
                   check_x0=True,
                   check_log=True,
                   label=f"02bd5320#{trial}")
        cases += 1
    return cases


def test_0292c060(h: DiffHarness, rng: random.Random) -> int:
    """0x0292c060: nn::ui2d::Material::SetupCustomShaderColors (107i pure leaf)"""
    mat_va  = HEAP_BASE + 0x0B0000
    cb_va   = HEAP_BASE + 0x0B1000
    ext_va  = HEAP_BASE + 0x0B2000
    blob_va = HEAP_BASE + 0x0B3000
    h.set_stubs({})

    cases = 0
    for trial in range(80):
        mat = bytearray(0x80)
        cb = bytearray([0xAA] * 0x100)
        ext = bytearray(0x40)
        blob = bytearray(0x300)

        flg49 = (trial & 3) << 3  # exercises 0, 8, 16, 24!
        if (flg49 & 0x18) != 0:
            struct.pack_into("<Q", mat, 0x08, ext_va)
            for k in range(8):
                struct.pack_into("<f", ext, k * 4, rand_f32(rng, 2.0))
        else:
            for k in range(8):
                mat[0x08 + k] = rng.randint(0, 255)

        b10 = (rng.randint(0, 3)) | (rng.randint(0, 3) << 2) | (rng.randint(0, 3) << 4) \
            | (rng.randint(0, 7) << 6) | (rng.randint(0, 3) << 10) | ((trial & 1) << 12) \
            | (rng.randint(0, 3) << 13) | (((trial >> 2) & 1) << 16)
        struct.pack_into("<I", mat, 0x10, b10)
        struct.pack_into("<Q", mat, 0x18, blob_va)
        mat[0x49] = flg49
        for i in range(len(blob)):
            blob[i] = rng.randint(0, 255)

        h.write_both(mat_va, bytes(mat))
        h.write_both(cb_va, bytes(cb))
        h.write_both(ext_va, bytes(ext))
        h.write_both(blob_va, bytes(blob))
        h.run_both(0x0292C060, [mat_va, cb_va],
                   check_regions=[(cb_va, 0x90)],
                   label=f"0292c060#{trial}")
        cases += 1
    return cases


def test_0292c210(h: DiffHarness, rng: random.Random) -> int:
    """0x0292c210: nn::ui2d::Material::SetupCustomShaderMatrices (108i pure NEON leaf)"""
    mat_va = HEAP_BASE + 0x0B4000
    cb_va  = HEAP_BASE + 0x0B5000
    di_va  = HEAP_BASE + 0x0B6000
    h.set_stubs({})

    cases = 0
    for trial in range(80):
        cb = bytearray([0x55] * 0x140)
        di = bytearray(0x100)
        if trial < 5:
            # Singular (det == 0) matrices!
            vals = [0.0] * 12
        else:
            vals = [rand_f32(rng, 10.0) for _ in range(12)]
        struct.pack_into("<12f", di, 0x50, *vals)
        pvals = [rand_f32(rng, 10.0) for _ in range(12)]
        struct.pack_into("<12f", di, 0x80, *pvals)

        h.write_both(cb_va, bytes(cb))
        h.write_both(di_va, bytes(di))
        h.run_both(0x0292C210, [mat_va, cb_va, di_va],
                   check_regions=[(cb_va + 0x80, 0xA0)],
                   label=f"0292c210#{trial}")
        cases += 1
    return cases


def test_0292c3c0(h: DiffHarness, rng: random.Random) -> int:
    """0x0292c3c0: nn::ui2d::Material::SetupCustomShaderUserParams (399i)"""
    mat_va = HEAP_BASE + 0x0B7000
    cb_va  = HEAP_BASE + 0x0B8000
    eud_va = HEAP_BASE + 0x0B9000

    all_keys = [
        b"__CUS_Vec2_0", b"__CUS_Vec2_1", b"__CUS_Vec2_2", b"__CUS_Vec2_3",
        b"__CUS_Vec3_0", b"__CUS_Vec3_1", b"__CUS_Vec3_2", b"__CUS_Vec3_3",
        b"__CUS_Rgba_0", b"__CUS_Rgba_1", b"__CUS_Rgba_2", b"__CUS_Rgba_3",
        b"__CUS_Float_0", b"__CUS_Float_1", b"__CUS_Float_2", b"__CUS_Float_3",
        b"OtherKey",
    ]

    def read_cstr(mr, va):
        if va == 0:
            return b""
        buf = mr(va, 64)
        idx = buf.find(b"\x00")
        return buf[:idx] if idx >= 0 else buf

    def stub_strcmp(be, mr, mw, gx, sx, ss0, log):
        a = read_cstr(mr, gx(0))
        b = read_cstr(mr, gx(1))
        log.append(("strcmp", gx(0), gx(1)))
        sx(0, 0 if a == b else (1 if a > b else 0xFFFFFFFF))

    h.set_stubs({0x0320F030: stub_strcmp})

    cases = 0
    # Null / zero count edge cases
    for p, cnt in [(0, 3), (eud_va, 0)]:
        h.write_both(cb_va, bytes(0x200))
        h.run_both(0x0292C3C0, [mat_va, cb_va, p, cnt],
                   check_regions=[(cb_va, 0x200)], check_log=True, label=f"0292c3c0#edge({p},{cnt})")
        cases += 1

    # Full test covering all 16 __CUS_* keys + non-matching + zero-name-offset
    for trial in range(18):
        cb = bytearray(0x200)
        eud = bytearray(0x800)
        chosen = all_keys if trial == 0 else [all_keys[trial % len(all_keys)], all_keys[(trial * 5 + 3) % len(all_keys)]]
        cnt = len(chosen)
        data_cur = cnt * 12 + 16
        for i, key in enumerate(chosen):
            ent_off = i * 12
            name_off = data_cur
            eud[name_off:name_off + len(key) + 1] = key + b"\x00"
            data_cur = (data_cur + len(key) + 4) & ~3
            val_off = data_cur
            for j in range(4):
                struct.pack_into("<i", eud, val_off + j * 4, rng.randint(-500, 500))
            data_cur += 16
            struct.pack_into("<III", eud, ent_off, name_off - ent_off, val_off - ent_off, 0)

        h.write_both(cb_va, bytes(cb))
        h.write_both(eud_va, bytes(eud))
        h.run_both(0x0292C3C0, [mat_va, cb_va, eud_va, cnt],
                   check_regions=[(cb_va + 0x120, 0xD0)], check_log=True, label=f"0292c3c0#{trial}")
        cases += 1
    return cases


def test_0292bf40(h: DiffHarness, rng: random.Random) -> int:
    """0x0292bf40: nn::ui2d::Material::SetupCustomShaderConstantBuffer (69i)"""
    mat_va  = HEAP_BASE + 0x0BC000
    di_va   = HEAP_BASE + 0x0BC400
    c8_va   = HEAP_BASE + 0x0BC800
    cb_va   = HEAP_BASE + 0x0BD000
    eud_va  = HEAP_BASE + 0x0BE000
    sz_va   = HEAP_BASE + 0x0BE400
    arr_va  = HEAP_BASE + 0x0BE600
    tex_va  = HEAP_BASE + 0x0BE800
    vt_va   = HEAP_BASE + 0x0BEA00
    v20_va  = STUB_BASE + 0x380

    def stub_memset(be, mr, mw, gx, sx, ss0, log):
        dst, val, n = gx(0), gx(1) & 0xFF, gx(2)
        log.append(("memset", dst, val, n))
        mw(dst, bytes([val]) * n)
        sx(0, dst)

    def stub_sub(tag, nargs):
        def _fn(be, mr, mw, gx, sx, ss0, log):
            log.append((tag,) + tuple(gx(k) for k in range(nargs)))
        return _fn

    def stub_v20(be, mr, mw, gx, sx, ss0, log):
        sret = gx(8)
        log.append(("tex_v20", gx(0)))
        mw(sret, struct.pack("<HH", 256, 128))

    h.set_stubs({
        0x0320E440: stub_memset,
        0x0292C060: stub_sub("c060", 2),
        0x0292C210: stub_sub("c210", 3),
        0x0292C3C0: stub_sub("c3c0", 4),
        v20_va:     stub_v20,
    })

    cases = 0
    for trial in range(20):
        mat = bytearray(0x80)
        di = bytearray(0x100)
        c8 = bytearray(0x60)
        cb = bytearray([0xEE] * 0x280)
        arr = bytearray(0x60)
        tex = bytearray(0x20)
        vt = bytearray(0x40)

        ntex = trial % 4
        struct.pack_into("<I", mat, 0x14, ntex)
        struct.pack_into("<Q", mat, 0x18, arr_va)
        struct.pack_into("<I", mat, 0x34, 0x20)
        struct.pack_into("<Q", di, 0xC8, c8_va)
        struct.pack_into("<Q", c8, 0x38, cb_va)
        struct.pack_into("<Q", tex, 0x00, vt_va)
        struct.pack_into("<Q", vt, 0x20, v20_va)
        for i in range(ntex):
            struct.pack_into("<Q", arr, i * 16 + 8, tex_va if (i != 1 or trial % 2 == 0) else 0)
        sz_b = struct.pack("<ff", rand_f32(rng, 400.0), rand_f32(rng, 400.0))

        h.write_both(mat_va, bytes(mat))
        h.write_both(di_va, bytes(di))
        h.write_both(c8_va, bytes(c8))
        h.write_both(cb_va, bytes(cb))
        h.write_both(arr_va, bytes(arr))
        h.write_both(tex_va, bytes(tex))
        h.write_both(vt_va, bytes(vt))
        h.write_both(sz_va, sz_b)

        h.run_both(0x0292BF40, [mat_va, di_va, eud_va, trial % 5, sz_va],
                   check_regions=[(cb_va, 0x260)], check_log=True, label=f"0292bf40#{trial}")
        cases += 1
    return cases


def main() -> int:
    nso_path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    if not nso_path.exists():
        print(f"ERROR: ACNH main NSO not found at {DEFAULT_MAIN_NSO} or {FALLBACK_MAIN_NSO}")
        return 1

    print(f"Loading ACNH v1.0.0 main NSO from {nso_path} ...")
    nso_img, nso_sz = load_relocated_nso(nso_path, MAIN_BASE)

    with tempfile.TemporaryDirectory() as tmp:
        lib = compile_host_lib(Path(tmp))
        count = lib.test_t15_count()
        addrs = [lib.test_t15_pc(i) for i in range(count)]
        print(f"Compiled host C HLE library: {count} entries -> {[hex(a) for a in addrs]}")
        assert count == 15, f"Expected 15 entries, got {count}"

        h = DiffHarness(lib, nso_img, nso_sz)
        rng = random.Random(20261129)

        tests = [
            ("0x0292f060 ui2d::Pane::CalculateMtx",            test_0292f060),
            ("0x0292a500 ui2d::Material::CalculateColors",     test_0292a500),
            ("0x0292a1c0 ui2d::Material::CalculateTexCoords",  test_0292a1c0),
            ("0x02929e10 ui2d::Material::SetupConstantBuffer", test_02929e10),
            ("0x0292bf40 ui2d::Material::SetupCustomShaderCB", test_0292bf40),
            ("0x0292c060 ui2d::Material::SetupCustomColors",   test_0292c060),
            ("0x0292c210 ui2d::Material::SetupCustomMatrices", test_0292c210),
            ("0x0292c3c0 ui2d::Material::SetupCustomParams",   test_0292c3c0),
            ("0x0311cc80 Havok cloth inv-transpose loop",      test_0311cc80),
            ("0x02f57ac0 phive skeleton bone-transform",       test_02f57ac0),
            ("0x02b87da0 aal param combine",                   test_02b87da0),
            ("0x02b92ad0 aal elapsed audio frame updater",     test_02b92ad0),
            ("0x02b91780 aal::drainCmdQueue",                  test_02b91780),
            ("0x02b91690 aal::System::calcAudioFrame",         test_02b91690),
            ("0x02bd5320 aal sound priority comparator",       test_02bd5320),
        ]

        total = 0
        for name, fn in tests:
            n = fn(h, rng)
            total += n
            print(f"  [PASS] {name:50s} : {n:4d}/{n:4d} 0-ULP bit-exact")

        print(f"\nALL {len(tests)}/15 FUNCTIONS PASSED: {total}/{total} Unicorn AArch64 differential cases 100% 0-ULP bit-exact!")
    return 0


if __name__ == "__main__":
    sys.exit(main())
