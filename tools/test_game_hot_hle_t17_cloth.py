#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  - runtime/hle/game_hot_hle_t17_cloth.c:
      1. 0x03139f40: hclCapsuleShape::collideParticles (all 4x16 switch masks, counts 0..49,
                     friction 0/0.5/1.0, degenerate zero-length capsule, shuffled indices)
      2. 0x030c35e0: hclStandardLinkConstraintSet::solve (early-out, self-link, zero-len, pinned)
      3. 0x0311eda0: hclSimulateOperator::operate (inlined 0x03085a30, 0x02f831a0, 0x02f833f0,
                     0x02f82b30, 0x03084260, substeps, transfer-motion, LIFO fast/slow, AABB)
      4. 0x03097330: hclWorld::step (0..3 instances, override reps, scratch pool, listeners, dbg)
      5. 0x01c8e620: Actor 2D/3D Sight/Range Sensor (all 8 octants, yaw wrap, vtbl checks, REAL leaves)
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
#include <math.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"
#include "game_hot_hle.h"

const GameHotHleEntry *game_hot_hle_t17_cloth_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;
static uint32_t    g_c_guest_call_count = 0;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }
void test_reset_guest_call_count(void) { g_c_guest_call_count = 0; }
uint32_t test_get_guest_call_count(void) { return g_c_guest_call_count; }

void guest_call(Cpu *c, uint64_t addr) {
    g_c_guest_call_count++;
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t17_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_t17_cloth_entries(&n);
    return n;
}

uint32_t test_t17_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t17_cloth_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t17_cloth_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t17_cloth_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t17_cloth.c"),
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
    lib.test_reset_guest_call_count.argtypes = []
    lib.test_get_guest_call_count.restype = ctypes.c_uint32
    lib.test_t17_count.restype = ctypes.c_uint32
    lib.test_t17_pc.argtypes = [ctypes.c_uint32]
    lib.test_t17_pc.restype = ctypes.c_uint32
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
UC_CALLEE_SAVED = [
    UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
    UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
    UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
]
UC_V_CALLEE = [
    UC_ARM64_REG_Q8, UC_ARM64_REG_Q9, UC_ARM64_REG_Q10, UC_ARM64_REG_Q11,
    UC_ARM64_REG_Q12, UC_ARM64_REG_Q13, UC_ARM64_REG_Q14, UC_ARM64_REG_Q15,
]


def f32(v: float) -> float:
    return struct.unpack("<f", struct.pack("<f", v))[0]


def quat_to_rot33(qx: float, qy: float, qz: float, qw: float) -> list[list[float]]:
    n = math.sqrt(qx*qx + qy*qy + qz*qz + qw*qw)
    qx, qy, qz, qw = qx/n, qy/n, qz/n, qw/n
    c0 = [1 - 2*(qy*qy + qz*qz), 2*(qx*qy + qz*qw), 2*(qx*qz - qy*qw), 0.0]
    c1 = [2*(qx*qy - qz*qw), 1 - 2*(qx*qx + qz*qz), 2*(qy*qz + qx*qw), 0.0]
    c2 = [2*(qx*qz + qy*qw), 2*(qy*qz - qx*qw), 1 - 2*(qx*qx + qy*qy), 0.0]
    return [c0, c1, c2]


def rand_rot33(rng: random.Random) -> list[list[float]]:
    while True:
        q = [rng.uniform(-1.0, 1.0) for _ in range(4)]
        if sum(v*v for v in q) > 0.05:
            return quat_to_rot33(*q)


def rot_axis_angle(ax: float, ay: float, az: float, ang: float) -> list[list[float]]:
    n = math.sqrt(ax*ax + ay*ay + az*az)
    s = math.sin(ang * 0.5) / n
    c = math.cos(ang * 0.5)
    return quat_to_rot33(ax * s, ay * s, az * s, c)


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

        self.stubs = {}
        self._uc_hook = None
        self._cb_ref = None
        self.cur_side = None

    def run_both(
        self,
        pc: int,
        x_in: dict[int, int],
        s_in: dict[int, float],
        mem_init: dict[int, bytes],
        check_ranges: list[tuple[int, int]],
        stubs: dict[int, callable] = None,
        check_x0: bool = False,
        label: str = "",
    ):
        stubs = stubs or {}
        heap_writes = [(addr, data) for addr, data in mem_init.items()]

        # ---- 1. Run Unicorn ARM64 ----
        # Reset heap slice touched by checks/writes
        max_heap = HEAP_BASE + 0x20000
        for a, d in heap_writes:
            if a >= HEAP_BASE:
                max_heap = max(max_heap, a + len(d))
        for a, sz in check_ranges:
            if a >= HEAP_BASE:
                max_heap = max(max_heap, a + sz)
        zero_len = min(HEAP_SIZE, ((max_heap - HEAP_BASE) + 0xFFF) & ~0xFFF)
        zero_buf = b"\x00" * zero_len

        self.mu.mem_write(HEAP_BASE, zero_buf)
        self.mu.mem_write(STACK_BASE, b"\x00" * STACK_SIZE)
        for addr, data in heap_writes:
            self.mu.mem_write(addr, data)

        # Register Unicorn stub hook
        if self._uc_hook is not None:
            self.mu.hook_del(self._uc_hook)
            self._uc_hook = None

        uc_log = []

        def uc_rd(addr: int, sz: int) -> bytes:
            return bytes(self.mu.mem_read(addr, sz))

        def uc_wr(addr: int, data: bytes):
            self.mu.mem_write(addr, data)

        def uc_get_x(idx: int) -> int:
            return self.mu.reg_read(UC_XREGS[idx])

        def uc_set_x(idx: int, val: int):
            self.mu.reg_write(UC_XREGS[idx], val & 0xFFFFFFFFFFFFFFFF)

        def uc_get_s0() -> float:
            q0 = self.mu.reg_read(UC_ARM64_REG_Q0)
            return struct.unpack("<f", struct.pack("<I", q0 & 0xFFFFFFFF))[0]

        def uc_set_s0(val: float):
            bits = struct.unpack("<I", struct.pack("<f", val))[0]
            self.mu.reg_write(UC_ARM64_REG_Q0, bits)

        saved_stub_bytes = {}
        if stubs:
            uc_hooks = []

            def make_cb(fn):
                def _cb(mu, address, size, user_data):
                    fn("uc", address, uc_get_x, uc_set_x, uc_get_s0, uc_set_s0, uc_rd, uc_wr, uc_log)
                return _cb

            for saddr, sfn in stubs.items():
                saved_stub_bytes[saddr] = bytes(self.mu.mem_read(saddr, 4))
                self.mu.mem_write(saddr, ARM64_RET_INSN)
                self.mu.ctl_remove_cache(saddr, saddr + 4)
                h = self.mu.hook_add(UC_HOOK_CODE, make_cb(sfn), begin=saddr, end=saddr)
                uc_hooks.append(h)
        else:
            uc_hooks = []

        # Init Unicorn regs
        sp_init = STACK_BASE + STACK_SIZE - 0x400
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)
        for i in range(9):
            self.mu.reg_write(UC_XREGS[i], x_in.get(i, 0))
        for i, r in enumerate(UC_CALLEE_SAVED):
            self.mu.reg_write(r, 0x11110000 + i if r != UC_ARM64_REG_X30 else RET_LR)
        for i, r in enumerate(UC_V_CALLEE):
            self.mu.reg_write(r, (0x22220000 + i))
        self.mu.reg_write(UC_ARM64_REG_Q0, 0)
        for reg_idx, fval in s_in.items():
            qregs = [UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2, UC_ARM64_REG_Q3]
            bits = struct.unpack("<I", struct.pack("<f", fval))[0]
            self.mu.reg_write(qregs[reg_idx], bits)

        try:
            self.mu.emu_start(pc, RET_LR)
        finally:
            for h in uc_hooks:
                self.mu.hook_del(h)
            for saddr, orig in saved_stub_bytes.items():
                self.mu.mem_write(saddr, orig)
                self.mu.ctl_remove_cache(saddr, saddr + 4)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_mem = {rng: bytes(self.mu.mem_read(rng[0], rng[1])) for rng in check_ranges}

        # Restore any main_img bytes overwritten by mem_init (globals)
        for addr, data in heap_writes:
            if MAIN_BASE <= addr < MAIN_BASE + self.main_img_size:
                off = addr - MAIN_BASE
                self.mu.mem_write(addr, self.main_img_clean[off:off + len(data)])

        # ---- 2. Run C HLE ----
        ctypes.memset(ctypes.addressof(self.arena) + HEAP_BASE, 0, zero_len)
        ctypes.memset(ctypes.addressof(self.arena) + STACK_BASE, 0, STACK_SIZE)
        for addr, data in heap_writes:
            ctypes.memmove(ctypes.addressof(self.arena) + addr, data, len(data))

        c_log = []

        def c_rd(addr: int, sz: int) -> bytes:
            return bytes(ctypes.string_at(ctypes.addressof(self.arena) + addr, sz))

        def c_wr(addr: int, data: bytes):
            ctypes.memmove(ctypes.addressof(self.arena) + addr, data, len(data))

        @GUEST_CALL_CB
        def c_guest_cb(cpu_ptr, target):
            c = cpu_ptr.contents
            if target not in stubs:
                raise RuntimeError(f"Unstubbed C guest_call to {target:#x} in test {label}")
            fn = stubs[target]
            def c_get_x(i): return int(c.x[i])
            def c_set_x(i, v): c.x[i] = v & 0xFFFFFFFFFFFFFFFF
            def c_get_s0(): return struct.unpack("<f", bytes(c.v[0].b[:4]))[0]
            def c_set_s0(val):
                raw = struct.pack("<f", val)
                for k in range(4):
                    c.v[0].b[k] = raw[k]
                for k in range(4, 16):
                    c.v[0].b[k] = 0
            fn("c", target, c_get_x, c_set_x, c_get_s0, c_set_s0, c_rd, c_wr, c_log)

        self._cb_ref = c_guest_cb
        self.lib.test_set_guest_callback(c_guest_cb)
        self.lib.test_reset_guest_call_count()

        cpu = Cpu()
        cpu.mem = ctypes.addressof(self.arena)
        cpu.sp = sp_init
        for i in range(9):
            cpu.x[i] = x_in.get(i, 0)
        for i in range(19, 30):
            cpu.x[i] = 0x11110000 + (i - 19)
        cpu.x[30] = RET_LR
        for reg_idx, fval in s_in.items():
            raw = struct.pack("<f", fval)
            for k in range(4):
                cpu.v[reg_idx].b[k] = raw[k]

        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"pc {pc:#x} not found in t17 table!"

        # Verify callee-saved regs + sp + lr preserved
        assert cpu.sp == sp_init, f"[{label}] SP clobbered: {cpu.sp:#x} != {sp_init:#x}"
        assert cpu.x[30] == RET_LR, f"[{label}] LR clobbered: {cpu.x[30]:#x} != {RET_LR:#x}"
        for i in range(19, 30):
            exp = 0x11110000 + (i - 19)
            assert cpu.x[i] == exp, f"[{label}] x[{i}] clobbered: {cpu.x[i]:#x} != {exp:#x}"

        c_x0 = int(cpu.x[0])
        c_mem = {rng: c_rd(rng[0], rng[1]) for rng in check_ranges}

        # Restore globals in C arena
        for addr, data in heap_writes:
            if MAIN_BASE <= addr < MAIN_BASE + self.main_img_size:
                off = addr - MAIN_BASE
                ctypes.memmove(ctypes.addressof(self.arena) + addr,
                               self.main_img_clean[off:off + len(data)], len(data))

        if check_x0 and uc_x0 != c_x0:
            raise AssertionError(f"[{label}] x0 mismatch: UC={uc_x0:#x} vs C={c_x0:#x}")

        if uc_log != c_log:
            raise AssertionError(f"[{label}] call log mismatch:\n  UC={uc_log}\n  C ={c_log}")

        for rng in check_ranges:
            if uc_mem[rng] != c_mem[rng]:
                ub, cb = uc_mem[rng], c_mem[rng]
                diffs = []
                for off in range(0, len(ub), 4):
                    if ub[off:off+4] != cb[off:off+4]:
                        u32 = struct.unpack_from("<I", ub, off)[0]
                        c32 = struct.unpack_from("<I", cb, off)[0]
                        uf = struct.unpack_from("<f", ub, off)[0]
                        cf = struct.unpack_from("<f", cb, off)[0]
                        diffs.append(
                            f"  +{off:#x} (va={rng[0]+off:#x}): UC={u32:#010x}({uf:.7g}) vs C={c32:#010x}({cf:.7g})"
                        )
                        if len(diffs) >= 12:
                            break
                raise AssertionError(f"[{label}] RAM diff in {rng[0]:#x}+{rng[1]:#x}:\n" + "\n".join(diffs))

        return self.lib.test_get_guest_call_count()


# ============================================================================
# 1. Test 0x03139f40 (hclCapsuleShape::collideParticles)
# ============================================================================

def test_03139f40(h: Harness):
    print("[1/6] Testing 0x03139f40 (hclCapsuleShape::collideParticles)...")
    rng = random.Random(20261201)
    cases = 0

    def run_capsule_case(
        num_particles: int,
        cap_start: tuple[float, float, float],
        cap_end: tuple[float, float, float],
        cap_rad: float,
        rot: list[list[float]],
        trans: tuple[float, float, float],
        lin_vel: tuple[float, float, float],
        ang_vel: tuple[float, float, float],
        dt: float,
        positions: list[tuple[float, float, float, float]],
        prev_positions: list[tuple[float, float, float, float]],
        indices: list[int],
        radii: list[float],
        frictions: list[float],
        label: str,
    ):
        nonlocal cases
        COLLIDER   = HEAP_BASE + 0x0000
        SHAPE      = HEAP_BASE + 0x0100
        IDX_ARR    = HEAP_BASE + 0x0200
        RAD_ARR    = HEAP_BASE + 0x0220
        FRIC_ARR   = HEAP_BASE + 0x0240
        SIM_DATA   = HEAP_BASE + 0x0300
        SETUP_DATA = HEAP_BASE + 0x0400

        IDX_BUF    = HEAP_BASE + 0x1000
        RAD_BUF    = HEAP_BASE + 0x1400
        FRIC_BUF   = HEAP_BASE + 0x1800
        POS_BUF    = HEAP_BASE + 0x2000
        PREV_BUF   = HEAP_BASE + 0x3000
        PDATA_BUF  = HEAP_BASE + 0x4000

        n_slots = max(len(positions), (max(indices) + 1) if indices else 1)

        col_buf = bytearray(0xA0)
        struct.pack_into("<4f", col_buf, 0x20, *rot[0])
        struct.pack_into("<4f", col_buf, 0x30, *rot[1])
        struct.pack_into("<4f", col_buf, 0x40, *rot[2])
        struct.pack_into("<4f", col_buf, 0x50, trans[0], trans[1], trans[2], 0.0)
        struct.pack_into("<4f", col_buf, 0x60, lin_vel[0], lin_vel[1], lin_vel[2], 0.0)
        struct.pack_into("<4f", col_buf, 0x70, ang_vel[0], ang_vel[1], ang_vel[2], 0.0)
        struct.pack_into("<Q",  col_buf, 0x88, SHAPE)

        shape_buf = bytearray(0x80)
        struct.pack_into("<4f", shape_buf, 0x20, cap_start[0], cap_start[1], cap_start[2], 0.0)
        struct.pack_into("<4f", shape_buf, 0x30, cap_end[0], cap_end[1], cap_end[2], 0.0)
        struct.pack_into("<f",  shape_buf, 0x50, cap_rad)

        idx_hdr  = struct.pack("<QI", IDX_BUF, num_particles)
        rad_hdr  = struct.pack("<QI", RAD_BUF, num_particles)
        fric_hdr = struct.pack("<QI", FRIC_BUF, num_particles)

        sim_buf = bytearray(0x60)
        struct.pack_into("<Q", sim_buf, 0x18, SETUP_DATA)
        struct.pack_into("<Q", sim_buf, 0x20, POS_BUF)
        struct.pack_into("<Q", sim_buf, 0x30, PREV_BUF)

        setup_buf = bytearray(0x60)
        struct.pack_into("<Q", setup_buf, 0x40, PDATA_BUF)

        idx_bytes  = struct.pack(f"<{len(indices)}H", *indices) if indices else b""
        rad_bytes  = struct.pack(f"<{len(radii)}f", *radii) if radii else b""
        fric_bytes = struct.pack(f"<{len(frictions)}f", *frictions) if frictions else b""

        pos_bytes  = b"".join(struct.pack("<4f", *p) for p in positions)
        prev_bytes = b"".join(struct.pack("<4f", *p) for p in prev_positions)

        pdata_bytes = bytearray(n_slots * 16)
        for k, pid in enumerate(indices):
            struct.pack_into("<4f", pdata_bytes, pid * 16, 1.0, 1.0, radii[k], frictions[k])

        mem_init = {
            COLLIDER: bytes(col_buf),
            SHAPE: bytes(shape_buf),
            IDX_ARR: idx_hdr,
            RAD_ARR: rad_hdr,
            FRIC_ARR: fric_hdr,
            SIM_DATA: bytes(sim_buf),
            SETUP_DATA: bytes(setup_buf),
            IDX_BUF: idx_bytes,
            RAD_BUF: rad_bytes,
            FRIC_BUF: fric_bytes,
            POS_BUF: pos_bytes,
            PREV_BUF: prev_bytes,
            PDATA_BUF: bytes(pdata_bytes),
        }

        h.run_both(
            pc=0x03139F40,
            x_in={0: COLLIDER, 1: IDX_ARR, 2: RAD_ARR, 3: FRIC_ARR, 4: SIM_DATA},
            s_in={0: dt},
            mem_init=mem_init,
            check_ranges=[(POS_BUF, n_slots * 16), (PREV_BUF, n_slots * 16)],
            label=label,
        )
        cases += 1

    # (a) Exhaustive test of ALL 16 hit masks (0..15) in EACH of the 4 groups (g=0,1,2,3)!
    #     64 cases covering every single one of the 60 unrolled switch arms in 0x03139f40!
    for g in range(4):
        for mask in range(16):
            rot = rand_rot33(rng)
            trans = (rng.uniform(-2, 2), rng.uniform(-2, 2), rng.uniform(-2, 2))
            lin_vel = (rng.uniform(-3, 3), rng.uniform(-3, 3), rng.uniform(-3, 3))
            ang_vel = (rng.uniform(-4, 4), rng.uniform(-4, 4), rng.uniform(-4, 4))
            c0, c1, c2 = rot
            # Capsule local: (0, -0.5, 0) -> (0, 0.5, 0), radius 0.4
            positions = []
            prevs = []
            radii = []
            frics = []
            for i in range(16):
                grp = i // 4
                lane = i % 4
                hit = (grp == g) and ((mask >> lane) & 1) != 0
                # Transform a local point near or far from capsule
                ly = rng.uniform(-0.8, 0.8)
                if hit:
                    lx = rng.uniform(-0.2, 0.2)
                    lz = rng.uniform(-0.2, 0.2)
                    if abs(lx) < 0.02 and abs(lz) < 0.02:
                        lx = 0.08
                else:
                    lx = rng.uniform(2.0, 4.0)
                    lz = rng.uniform(2.0, 4.0)
                wx = trans[0] + c0[0]*lx + c1[0]*ly + c2[0]*lz
                wy = trans[1] + c0[1]*lx + c1[1]*ly + c2[1]*lz
                wz = trans[2] + c0[2]*lx + c1[2]*ly + c2[2]*lz
                positions.append((wx, wy, wz, rng.uniform(-1, 1)))
                prevs.append((wx + rng.uniform(-0.1, 0.1), wy + rng.uniform(-0.1, 0.1),
                              wz + rng.uniform(-0.1, 0.1), rng.uniform(-1, 1)))
                radii.append(0.15)
                frics.append(rng.choice([0.0, 0.5, 1.0, rng.uniform(0.1, 0.9)]))
            indices = list(range(16))
            rng.shuffle(indices)
            # Re-align positions so pidx[i] gets the intended position
            pos_by_id = [(0.0, 0.0, 0.0, 0.0)] * 16
            prev_by_id = [(0.0, 0.0, 0.0, 0.0)] * 16
            for i, pid in enumerate(indices):
                pos_by_id[pid] = positions[i]
                prev_by_id[pid] = prevs[i]
            run_capsule_case(
                16, (0.0, -0.5, 0.0), (0.0, 0.5, 0.0), 0.4,
                rot, trans, lin_vel, ang_vel, 1.0 / 30.0,
                pos_by_id, prev_by_id, indices, radii, frics,
                f"capsule_g{g}_mask{mask:02d}",
            )

    # (b) Diverse particle counts: 0, 1, 7, 15, 16, 17, 31, 32, 33, 49 with varied frictions
    for n in [0, 1, 7, 15, 16, 17, 31, 32, 33, 49]:
        for fric_mode in [0.0, 0.5, 1.0]:
            rot = rand_rot33(rng)
            trans = (0.5, -0.25, 1.2)
            positions = [(rng.uniform(-0.8, 1.8), rng.uniform(-1.0, 1.0), rng.uniform(0.2, 2.2), 0.0)
                         for _ in range(max(n, 1))]
            prevs = [(p[0] - 0.02, p[1] + 0.03, p[2] - 0.01, 0.0) for p in positions]
            indices = list(range(n))
            radii = [rng.uniform(0.05, 0.25) for _ in range(n)]
            frics = [fric_mode for _ in range(n)]
            run_capsule_case(
                n, (-0.3, -0.6, 0.1), (0.4, 0.7, -0.2), 0.5,
                rot, trans, (0.2, -0.1, 0.3), (0.5, -0.7, 0.2), 1.0 / 30.0,
                positions, prevs, indices, radii, frics,
                f"capsule_n{n}_f{fric_mode}",
            )

    # (c) Degenerate zero-length capsule (start == end) for both batch-16 and scalar remainder!
    for n in [1, 7, 16, 17]:
        positions = [(rng.uniform(-0.3, 0.3), rng.uniform(-0.3, 0.3), rng.uniform(-0.3, 0.3), 0.0)
                     for _ in range(n)]
        prevs = [(p[0] - 0.01, p[1], p[2] + 0.01, 0.0) for p in positions]
        run_capsule_case(
            n, (0.0, 0.0, 0.0), (0.0, 0.0, 0.0), 0.5,
            quat_to_rot33(0, 0, 0, 1), (0.0, 0.0, 0.0), (0.1, 0.2, 0.3), (0.4, 0.5, 0.6), 1.0 / 30.0,
            positions, prevs, list(range(n)), [0.1] * n, [0.5] * n,
            f"capsule_degen_n{n}",
        )

    # (d) Particle sitting directly ON the capsule axis (d2 == 0 in scalar, d2 == eps in batch-16)
    for n in [3, 19]:
        positions = [(0.0, 0.0, 0.0, 0.0)] * n
        prevs = [(0.05, -0.05, 0.02, 0.0)] * n
        run_capsule_case(
            n, (0.0, -1.0, 0.0), (0.0, 1.0, 0.0), 0.5,
            quat_to_rot33(0, 0, 0, 1), (0.0, 0.0, 0.0), (0.0, 0.0, 0.0), (0.0, 0.0, 0.0), 1.0 / 30.0,
            positions, prevs, list(range(n)), [0.1] * n, [0.8] * n,
            f"capsule_on_axis_n{n}",
        )

    print(f"      PASS: 0x03139f40 ({cases} cases incl. all 64 switch masks, counts 0..49, degenerate) — 0-ULP bit-exact!")
    return cases


# ============================================================================
# 2. Test 0x030c35e0 (hclStandardLinkConstraintSet::solve)
# ============================================================================

def test_030c35e0(h: Harness):
    print("[2/6] Testing 0x030c35e0 (hclStandardLinkConstraintSet::solve)...")
    rng = random.Random(20261202)
    cases = 0

    def run_link_case(stiff_scale: float, links: list[tuple[int, int, float, float]],
                      positions: list[tuple[float, float, float, float]],
                      inv_masses: list[float], ms_ptr: int, label: str):
        nonlocal cases
        SELF  = HEAP_BASE + 0x0000
        CTX   = HEAP_BASE + 0x0100
        SETUP = HEAP_BASE + 0x0200
        LINKS = HEAP_BASE + 0x0400
        POS   = HEAP_BASE + 0x1000
        PDATA = HEAP_BASE + 0x2000

        self_buf = bytearray(0x40)
        struct.pack_into("<Q", self_buf, 0x28, LINKS)
        struct.pack_into("<i", self_buf, 0x30, len(links))

        ctx_buf = bytearray(0x40)
        struct.pack_into("<Q", ctx_buf, 0x18, SETUP)
        struct.pack_into("<Q", ctx_buf, 0x20, POS)

        setup_buf = bytearray(0x50)
        struct.pack_into("<Q", setup_buf, 0x40, PDATA)

        link_bytes = b"".join(struct.pack("<HHff", a, b, r, s) for a, b, r, s in links)
        pos_bytes  = b"".join(struct.pack("<4f", *p) for p in positions)
        pdata_bytes = b"".join(struct.pack("<4f", 0.0, w, 0.1, 0.5) for w in inv_masses)

        def stub_tls(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            sx(0, ms_ptr)

        def stub_mon(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append((addr, gx(0), gx(1)))

        stubs = {
            0x02F86E40: stub_tls,
            0x02FB7D70: stub_mon,
            0x02FB7DE0: stub_mon,
        }

        h.run_both(
            pc=0x030C35E0,
            x_in={0: SELF, 1: CTX},
            s_in={0: stiff_scale},
            mem_init={
                SELF: bytes(self_buf),
                CTX: bytes(ctx_buf),
                SETUP: bytes(setup_buf),
                LINKS: link_bytes,
                POS: pos_bytes,
                PDATA: pdata_bytes,
            },
            check_ranges=[(POS, len(pos_bytes))],
            stubs=stubs,
            label=label,
        )
        cases += 1

    # Early-out cases
    for sc in [0.0, -0.0, -1.0]:
        run_link_case(sc, [(0, 1, 1.0, 0.5)], [(0, 0, 0, 0), (2, 0, 0, 0)], [1.0, 1.0], 0, f"link_early_{sc}")

    # Zero count
    run_link_case(1.0, [], [(1, 2, 3, 4)], [1.0], 0, "link_zero_count")

    # Self-link (idxA == idxB), zero-length (pA == pB), pinned (w=0), active monitor
    for ms_ptr in [0, HEAP_BASE + 0x5000]:
        pos = [(0.0, 0.0, 0.0, 1.0), (0.0, 0.0, 0.0, 2.0), (1.5, -0.5, 2.0, 0.5), (-1.0, 3.0, 0.5, -0.2)]
        ws  = [0.0, 1.0, 0.5, 0.25]
        links = [
            (0, 1, 0.5, 0.8),   # zero-length degenerate + pinned A
            (2, 2, 1.0, 0.6),   # self-link idxA == idxB
            (1, 2, 0.5, 1.0),   # stretched
            (2, 3, 5.0, 0.4),   # compressed
            (0, 3, 2.0, 0.9),   # pinned A
        ]
        run_link_case(0.75, links, pos, ws, ms_ptr, f"link_edge_ms{ms_ptr:#x}")

    # Random cloth meshes (20 cases)
    for t in range(20):
        np = rng.randint(4, 32)
        nl = rng.randint(1, 40)
        pos = [(rng.uniform(-5, 5), rng.uniform(-5, 5), rng.uniform(-5, 5), rng.uniform(-1, 1)) for _ in range(np)]
        ws  = [0.0 if rng.random() < 0.15 else rng.uniform(0.1, 2.0) for _ in range(np)]
        links = [(rng.randrange(np), rng.randrange(np), rng.uniform(0.05, 3.0), rng.uniform(0.0, 1.0))
                 for _ in range(nl)]
        run_link_case(rng.uniform(0.05, 1.5), links, pos, ws, 0 if (t % 3) else HEAP_BASE + 0x5000, f"link_rand_{t}")

    print(f"      PASS: 0x030c35e0 ({cases} cases incl. early-out, self-link, zero-len, pinned, monitor) — 0-ULP bit-exact!")
    return cases


# ============================================================================
# 3. Test 0x0311eda0 (hclSimulateOperator::operate)
# ============================================================================

def test_0311eda0(h: Harness):
    print("[3/6] Testing 0x0311eda0 (hclSimulateOperator::operate)...")
    rng = random.Random(20261203)
    cases = 0

    def run_sim_case(
        num_substeps: int,
        cfg_substeps_override: int,
        col_ts_idx: int,
        num_per_inst: int,
        num_extra: int,
        cap_cols: int,
        all_en: int,
        num_fixed: int,
        num_particles: int,
        mode: int,
        transfer_motion: int,
        aabb_mode: int,
        recompute_normals: int,
        empty_listeners: bool,
        lifo_fast: bool,
        dbg_flag: int,
        ms_ptr: int,
        col_rot_cases: list[tuple[list[list[float]], list[list[float]]]] = None,
        label: str = "",
    ):
        nonlocal cases
        OP          = HEAP_BASE + 0x0000
        CTX         = HEAP_BASE + 0x0100
        WORLD       = HEAP_BASE + 0x0200
        CLOTH_INST  = HEAP_BASE + 0x0400
        SIM_ARR     = HEAP_BASE + 0x0600
        SIM_DATA    = HEAP_BASE + 0x0800
        SETUP_DATA  = HEAP_BASE + 0x0C00
        TS_ARR      = HEAP_BASE + 0x1000
        TS_OBJ      = HEAP_BASE + 0x1100
        BONE_TFS    = HEAP_BASE + 0x1400
        COL_BONEIDX = HEAP_BASE + 0x1C00
        COL_OFFTFS  = HEAP_BASE + 0x1E00
        COL_PTRS    = HEAP_BASE + 0x2400
        EXT_PTRS    = HEAP_BASE + 0x2480
        COLS_MEM    = HEAP_BASE + 0x2600
        EXT_MEM     = HEAP_BASE + 0x3000
        ACT_COLS    = HEAP_BASE + 0x4000
        REALLOC_BUF = HEAP_BASE + 0x5000
        CFG_MAP1    = HEAP_BASE + 0x6000
        CFG_MID     = HEAP_BASE + 0x6100
        CFG_MAP2    = HEAP_BASE + 0x6200
        CFG_ENTRY   = HEAP_BASE + 0x6300
        CFGS_BASE   = HEAP_BASE + 0x6400
        EN_ARR      = HEAP_BASE + 0x6600
        FIXED_IDX   = HEAP_BASE + 0x6800
        POS_BUF     = HEAP_BASE + 0x7000
        PREV_BUF    = HEAP_BASE + 0x8000
        ROUTER      = HEAP_BASE + 0x9000
        LIFO_POOL   = HEAP_BASE + 0xA000
        LIFO_SLOW   = HEAP_BASE + 0xC000
        DBG_OUT     = HEAP_BASE + 0xD000

        op_buf = bytearray(0x80)
        struct.pack_into("<I", op_buf, 0x20, 7)          # opIdx
        struct.pack_into("<i", op_buf, 0x48, 0)          # simClothIdx
        struct.pack_into("<Q", op_buf, 0x50, CFGS_BASE)

        ctx_buf = bytearray(0x40)
        struct.pack_into("<f", ctx_buf, 0x00, 1.0 / 30.0)
        struct.pack_into("<Q", ctx_buf, 0x08, WORLD)
        struct.pack_into("<Q", ctx_buf, 0x10, CLOTH_INST)

        cloth_buf = bytearray(0x160)
        struct.pack_into("<Q", cloth_buf, 0x30, TS_ARR)
        struct.pack_into("<Q", cloth_buf, 0x40, SIM_ARR)
        struct.pack_into("<Q", cloth_buf, 0x88, CFG_MAP1)
        struct.pack_into("<Q", cloth_buf, 0xB8, 0 if empty_listeners else (HEAP_BASE + 0xD800))
        struct.pack_into("<I", cloth_buf, 0x134, 3)      # active stateIdx

        sim_arr = struct.pack("<Q", SIM_DATA)

        sim_buf = bytearray(0x2A0)
        struct.pack_into("<Q", sim_buf, 0x18, SETUP_DATA)
        struct.pack_into("<Q", sim_buf, 0x20, POS_BUF)
        struct.pack_into("<i", sim_buf, 0x28, num_particles)
        struct.pack_into("<Q", sim_buf, 0x30, PREV_BUF)
        sim_buf[0xA0] = aabb_mode
        struct.pack_into("<f", sim_buf, 0x144, rng.choice([1.0, 0.5, 2.0]))
        struct.pack_into("<Q", sim_buf, 0x168, COL_PTRS)
        struct.pack_into("<i", sim_buf, 0x170, num_per_inst)
        struct.pack_into("<Q", sim_buf, 0x178, EXT_PTRS)
        struct.pack_into("<i", sim_buf, 0x180, num_extra)
        struct.pack_into("<i", sim_buf, 0x18C, cap_cols)
        struct.pack_into("<Q", sim_buf, 0x190, ACT_COLS)
        sim_buf[0x248] = transfer_motion
        sim_buf[0x268] = 0

        setup_buf = bytearray(0x160)
        struct.pack_into("<Q", setup_buf, 0x50, FIXED_IDX)
        struct.pack_into("<i", setup_buf, 0x58, num_fixed)
        setup_buf[0x60] = recompute_normals
        # Default col_desc at setup+0xa8
        struct.pack_into("<i", setup_buf, 0xA8, col_ts_idx)
        struct.pack_into("<Q", setup_buf, 0xB0, COL_BONEIDX)
        struct.pack_into("<Q", setup_buf, 0xC0, COL_OFFTFS)
        # Default tm_desc at setup+0x10c
        struct.pack_into("<ii", setup_buf, 0x10C, 0, 0)

        ts_arr = struct.pack("<Q", TS_OBJ)
        ts_obj = bytearray(0x30)
        struct.pack_into("<Q", ts_obj, 0x18, BONE_TFS)

        # Populate bone transforms, offset transforms, and colliders
        bone_tfs = bytearray(max(num_per_inst, 2) * 0x40)
        off_tfs  = bytearray(max(num_per_inst, 1) * 0x40)
        col_bidx = bytearray(max(num_per_inst, 1) * 4)
        col_ptrs = bytearray(max(num_per_inst, 1) * 8)
        cols_mem = bytearray(max(num_per_inst, 1) * 0xA0)

        for i in range(max(num_per_inst, 1)):
            if col_rot_cases and i < len(col_rot_cases):
                old_r, bone_r = col_rot_cases[i]
                off_r = quat_to_rot33(0, 0, 0, 1)
            else:
                old_r  = rand_rot33(rng)
                bone_r = rand_rot33(rng)
                off_r  = rand_rot33(rng)
            struct.pack_into("<i", col_bidx, i * 4, i)
            for c_i in range(3):
                struct.pack_into("<4f", bone_tfs, i*0x40 + c_i*0x10, *bone_r[c_i])
                struct.pack_into("<4f", off_tfs,  i*0x40 + c_i*0x10, *off_r[c_i])
                struct.pack_into("<4f", cols_mem, i*0xA0 + 0x20 + c_i*0x10, *old_r[c_i])
            struct.pack_into("<4f", bone_tfs, i*0x40 + 0x30, rng.uniform(-2, 2), rng.uniform(-2, 2), rng.uniform(-2, 2), 1.0)
            struct.pack_into("<4f", off_tfs,  i*0x40 + 0x30, rng.uniform(-0.5, 0.5), rng.uniform(-0.5, 0.5), rng.uniform(-0.5, 0.5), 1.0)
            struct.pack_into("<4f", cols_mem, i*0xA0 + 0x50, rng.uniform(-2, 2), rng.uniform(-2, 2), rng.uniform(-2, 2), 0.0)
            struct.pack_into("<4f", cols_mem, i*0xA0 + 0x60, rng.uniform(-1, 1), rng.uniform(-1, 1), rng.uniform(-1, 1), 0.0)
            struct.pack_into("<4f", cols_mem, i*0xA0 + 0x70, rng.uniform(-2, 2), rng.uniform(-2, 2), rng.uniform(-2, 2), 0.0)
            cols_mem[i*0xA0 + 0x9F] = 1
            struct.pack_into("<Q", col_ptrs, i * 8, COLS_MEM + i * 0xA0)

        ext_ptrs = bytearray(max(num_extra, 1) * 8)
        ext_mem  = bytearray(max(num_extra, 1) * 0xA0)
        for i in range(num_extra):
            r = rand_rot33(rng)
            for c_i in range(3):
                struct.pack_into("<4f", ext_mem, i*0xA0 + 0x20 + c_i*0x10, *r[c_i])
            struct.pack_into("<4f", ext_mem, i*0xA0 + 0x50, 1.0, 2.0, 3.0, 0.0)
            struct.pack_into("<4f", ext_mem, i*0xA0 + 0x60, 0.5, -0.5, 0.25, 0.0)
            struct.pack_into("<4f", ext_mem, i*0xA0 + 0x70, 0.3, -0.2, 0.1, 0.0)
            struct.pack_into("<Q", ext_ptrs, i * 8, EXT_MEM + i * 0xA0)

        # Config lookup maps (16-byte stride: u32 key at +0, 4-byte pad, u64 ptr at +8)
        cfg_map1 = struct.pack("<I4xQ", 99, 0) + struct.pack("<I4xQ", 3, CFG_MID)
        cfg_mid  = bytearray(0x30)
        struct.pack_into("<Q", cfg_mid, 0x20, CFG_MAP2)
        cfg_map2 = struct.pack("<I4xQ", 1, 0) + struct.pack("<I4xQ", 7, CFG_ENTRY)
        cfg_entry = bytearray(0x30)
        struct.pack_into("<Q", cfg_entry, 0x18, OP)
        struct.pack_into("<i", cfg_entry, 0x24, 1)  # cfg_idx = 1
        struct.pack_into("<I", cfg_entry, 0x28, cfg_substeps_override)

        cfgs_base = bytearray(2 * 0x30)
        struct.pack_into("<i", cfgs_base, 0x30 + 0x10, mode)
        struct.pack_into("<Q", cfgs_base, 0x30 + 0x18, EN_ARR)
        cfgs_base[0x30 + 0x28] = num_substeps
        cfgs_base[0x30 + 0x2A] = all_en
        en_arr = bytes([1 if (i % 2 == 0) else 0 for i in range(max(num_per_inst, 4))])

        fixed_idx = struct.pack(f"<{max(num_fixed, 1)}H", *range(max(num_fixed, 1)))
        pos_buf   = b"".join(struct.pack("<4f", rng.uniform(-3, 3), rng.uniform(-3, 3), rng.uniform(-3, 3), 0.0)
                             for _ in range(max(num_particles, 1)))
        prev_buf  = b"".join(struct.pack("<4f", rng.uniform(-3, 3), rng.uniform(-3, 3), rng.uniform(-3, 3), 0.0)
                             for _ in range(max(num_particles, 1)))

        router = bytearray(0x68)
        struct.pack_into("<Q", router, 0x10, 0x1000 if lifo_fast else 0x0)
        struct.pack_into("<Q", router, 0x18, LIFO_POOL + 0x80)
        struct.pack_into("<Q", router, 0x20, LIFO_POOL + 0x1000)
        struct.pack_into("<Q", router, 0x28, LIFO_POOL)
        struct.pack_into("<Q", router, 0x58, HEAP_BASE + 0xDC00)

        ms_key_va  = struct.unpack_from("<Q", h.main_img_clean, 0x0432A848 - MAIN_BASE)[0]
        mem_key_va = struct.unpack_from("<Q", h.main_img_clean, 0x043276F8 - MAIN_BASE)[0]
        ms_key     = 11
        mem_key    = 22

        def stub_tls(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            k = gx(0) & 0xFFFF
            if k == ms_key:
                sx(0, ms_ptr)
            elif k == mem_key:
                sx(0, ROUTER)
            else:
                sx(0, 0)

        def stub_acosf(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            ss0(math.acos(gs0()))

        def stub_030966a0(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("030966a0", gx(0), gx(1), gx(2) & 0xFFFFFFFF))
            sx(0, dbg_flag)

        def stub_log(name, nx=2, has_s0=False, ret_val=None):
            def _fn(side, addr, gx, sx, gs0, ss0, rd, wr, log):
                entry = [name] + [gx(i) for i in range(nx)]
                if has_s0:
                    entry.append(struct.unpack("<I", struct.pack("<f", gs0()))[0])
                log.append(tuple(entry))
                if ret_val is not None:
                    sx(0, ret_val)
            return _fn

        def stub_0311f850(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("0311f850", gx(1)))

        def stub_03093350(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            # Write s0=1.0, s1=0.0 into x3/x4 to exercise the follow-up transfer calls!
            log.append(("03093350", gx(0), gx(1), gx(2), gx(3), gx(4), struct.unpack("<I", struct.pack("<f", gs0()))[0]))
            wr(gx(3), struct.pack("<f", 1.0))
            wr(gx(4), struct.pack("<f", 0.0))

        def stub_02fb80c0(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("02fb80c0", gx(0), gx(1), gx(4) & 0xFFFFFFFF, gx(5) & 0xFFFFFFFF))
            wr(gx(2), struct.pack("<Q", DBG_OUT))

        def stub_alloc(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("alloc", gx(0), gx(1) & 0xFFFFFFFF))
            sx(0, REALLOC_BUF)

        def stub_free(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("free", gx(0), gx(1)))

        def stub_lifo_alloc(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("lifo_alloc", gx(0), gx(1)))
            sx(0, LIFO_SLOW)

        def stub_lifo_free(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("lifo_free", gx(0), gx(1), gx(2)))

        def stub_memcpy(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            dst, src, n = gx(0), gx(1), gx(2)
            if n:
                wr(dst, rd(src, n))
            sx(0, dst)

        stubs = {
            0x02F86E40: stub_tls,
            0x0320E8A0: stub_acosf,
            0x0320E430: stub_memcpy,
            0x02FB7D70: stub_log("timerBegin", nx=2),
            0x02FB7DE0: stub_log("timerEnd", nx=2),
            0x030966A0: stub_030966a0,
            0x0301ACC0: stub_log("0301acc0", nx=2),
            0x0301B0C0: stub_log("0301b0c0", nx=2),
            0x0301B140: stub_log("0301b140", nx=2),
            0x03093350: stub_03093350,
            0x03092F40: stub_log("03092f40", nx=3),
            0x03094040: stub_log("03094040", nx=2),
            0x03093670: stub_log("03093670", nx=2),
            0x02FCBF90: stub_log("02fcbf90", nx=2),
            0x02F83830: stub_free,
            0x02F837D0: stub_alloc,
            0x02F84270: stub_lifo_alloc,
            0x02F846E0: stub_lifo_free,
            0x031877E0: stub_log("031877e0", nx=2, has_s0=True),
            0x03124910: stub_log("03124910", nx=4, has_s0=True),
            0x03124620: stub_log("03124620", nx=4, has_s0=True),
            0x03084330: stub_log("03084330", nx=1),
            0x02FB80C0: stub_02fb80c0,
            0x0311F850: stub_0311f850,
            0x031201D0: stub_log("031201d0", nx=2, has_s0=True),
        }
        if not empty_listeners:
            pass
        else:
            # Note: in ARM64 0x031201d0 is called and writes 0 to [list]; in C fast-path it writes 0 directly!
            # So when empty_listeners=True, do NOT stub 0x031201d0 so Unicorn runs the real 0x031201d0!
            del stubs[0x031201D0]

        mem_init = {
            ms_key_va: struct.pack("<H", ms_key),
            mem_key_va: struct.pack("<H", mem_key),
            OP: bytes(op_buf),
            CTX: bytes(ctx_buf),
            CLOTH_INST: bytes(cloth_buf),
            SIM_ARR: sim_arr,
            SIM_DATA: bytes(sim_buf),
            SETUP_DATA: bytes(setup_buf),
            TS_ARR: ts_arr,
            TS_OBJ: bytes(ts_obj),
            BONE_TFS: bytes(bone_tfs),
            COL_BONEIDX: bytes(col_bidx),
            COL_OFFTFS: bytes(off_tfs),
            COL_PTRS: bytes(col_ptrs),
            EXT_PTRS: bytes(ext_ptrs),
            COLS_MEM: bytes(cols_mem),
            EXT_MEM: bytes(ext_mem),
            CFG_MAP1: cfg_map1,
            CFG_MID: bytes(cfg_mid),
            CFG_MAP2: cfg_map2,
            CFG_ENTRY: bytes(cfg_entry),
            CFGS_BASE: bytes(cfgs_base),
            EN_ARR: en_arr,
            FIXED_IDX: fixed_idx,
            POS_BUF: pos_buf,
            PREV_BUF: prev_buf,
            ROUTER: bytes(router),
        }

        total_cols = num_per_inst + num_extra
        act_check_va = REALLOC_BUF if cap_cols < total_cols else ACT_COLS
        check_ranges = [
            (SIM_DATA, 0x2A0),
            (COLS_MEM, max(num_per_inst, 1) * 0xA0),
            (act_check_va, max(total_cols, 1) * 0xA0),
            (POS_BUF, max(num_particles, 1) * 16),
            (PREV_BUF, max(num_particles, 1) * 16),
            (ROUTER, 0x68),
            (CLOTH_INST + 0xB8, 8),
        ]
        if dbg_flag and ms_ptr:
            check_ranges.append((DBG_OUT, 0x18))

        h.run_both(
            pc=0x0311EDA0,
            x_in={0: OP, 1: CTX},
            s_in={},
            mem_init=mem_init,
            check_ranges=check_ranges,
            stubs=stubs,
            check_x0=True,
            label=label,
        )
        cases += 1

    # Case 1: All 4 branches of mat3->quat (trace>0, m00 max, m11 max, m22 max) + stationary + q.w < 0!
    rot_id = quat_to_rot33(0, 0, 0, 1)
    rot_x180 = rot_axis_angle(1, 0, 0, math.pi)
    rot_y180 = rot_axis_angle(0, 1, 0, math.pi)
    rot_z180 = rot_axis_angle(0, 0, 1, math.pi)
    rot_240  = rot_axis_angle(1, 1, 1, 4.0)  # q.w < 0 relative to id
    run_sim_case(
        num_substeps=3, cfg_substeps_override=0, col_ts_idx=0,
        num_per_inst=5, num_extra=1, cap_cols=8, all_en=0,
        num_fixed=4, num_particles=9, mode=1, transfer_motion=0,
        aabb_mode=0, recompute_normals=1, empty_listeners=True,
        lifo_fast=True, dbg_flag=0, ms_ptr=0,
        col_rot_cases=[
            (rot_id, rot_id),      # stationary (angle == 0)
            (rot_id, rot_x180),    # m00 max
            (rot_id, rot_y180),    # m11 max
            (rot_id, rot_z180),    # m22 max
            (rot_id, rot_240),     # q.w < 0 sign flip
        ],
        label="sim_all_quat_branches",
    )

    # Case 1b: Stationary colliders (old_rot == new_rot, identity AND rotated in all 4 mat3->quat branches!)
    run_sim_case(
        num_substeps=3, cfg_substeps_override=0, col_ts_idx=0,
        num_per_inst=5, num_extra=0, cap_cols=8, all_en=1,
        num_fixed=2, num_particles=8, mode=1, transfer_motion=0,
        aabb_mode=0, recompute_normals=0, empty_listeners=True,
        lifo_fast=True, dbg_flag=0, ms_ptr=0,
        col_rot_cases=[
            (rot_id, rot_id),
            (rot_x180, rot_x180),
            (rot_y180, rot_y180),
            (rot_z180, rot_z180),
            (rot_240, rot_240),
        ],
        label="sim_stationary_colliders_all_branches",
    )

    # Case 2: Transfer motion enabled (verifies fixed x29 stack offsets!), realloc, LIFO slow, mode=0, dbg=1
    run_sim_case(
        num_substeps=2, cfg_substeps_override=2, col_ts_idx=0,
        num_per_inst=2, num_extra=1, cap_cols=1, all_en=1,
        num_fixed=3, num_particles=5, mode=0, transfer_motion=1,
        aabb_mode=0, recompute_normals=0, empty_listeners=False,
        lifo_fast=False, dbg_flag=1, ms_ptr=HEAP_BASE + 0xE000,
        label="sim_transfer_realloc_lifoslow_dbg",
    )

    # Case 3: col_ts_idx < 0, substeps = 0, aabb_mode = 1, num_particles = 0
    run_sim_case(
        num_substeps=0, cfg_substeps_override=0, col_ts_idx=-1,
        num_per_inst=0, num_extra=0, cap_cols=0, all_en=1,
        num_fixed=0, num_particles=0, mode=0, transfer_motion=0,
        aabb_mode=1, recompute_normals=0, empty_listeners=True,
        lifo_fast=True, dbg_flag=0, ms_ptr=0,
        label="sim_empty_zero_substeps",
    )

    # Case 4..15: Randomized stress suite
    for t in range(12):
        run_sim_case(
            num_substeps=rng.choice([1, 2, 4]),
            cfg_substeps_override=rng.choice([0, 2]),
            col_ts_idx=rng.choice([-1, 0]),
            num_per_inst=rng.randint(0, 4),
            num_extra=rng.randint(0, 2),
            cap_cols=rng.choice([0, 6]),
            all_en=rng.choice([0, 1]),
            num_fixed=rng.randint(0, 6),
            num_particles=rng.choice([0, 1, 2, 7, 16]),
            mode=rng.choice([-1, 0, 1]),
            transfer_motion=rng.choice([0, 1]),
            aabb_mode=rng.choice([0, 1]),
            recompute_normals=rng.choice([0, 1]),
            empty_listeners=rng.choice([True, False]),
            lifo_fast=rng.choice([True, False]),
            dbg_flag=rng.choice([0, 1]),
            ms_ptr=0 if (t % 2 == 0) else (HEAP_BASE + 0xE000),
            label=f"sim_rand_{t}",
        )

    print(f"      PASS: 0x0311eda0 ({cases} cases incl. all 4 mat3->quat branches, transfer-motion, LIFO, AABB) — 0-ULP bit-exact!")
    return cases


# ============================================================================
# 4. Test 0x03097330 (hclWorld::step)
# ============================================================================

def test_03097330(h: Harness):
    print("[4/6] Testing 0x03097330 (hclWorld::step)...")
    cases = 0

    def run_world_case(
        inst_specs: list[dict],
        nslots: int,
        initial_used: list[int],
        pre_empty: bool,
        post_empty: bool,
        dbg_flag: int,
        ms_ptr: int,
        ms_has_space: bool,
        label: str,
    ):
        nonlocal cases
        WORLD     = HEAP_BASE + 0x0000
        INST_ARR  = HEAP_BASE + 0x0200
        INST_PTRS = HEAP_BASE + 0x0300
        BUF_ARR   = HEAP_BASE + 0x0400
        USED_ARR  = HEAP_BASE + 0x0480
        MS_BUF    = HEAP_BASE + 0x0500
        DBG_OUT   = HEAP_BASE + 0x0600

        world_buf = bytearray(0x140)
        struct.pack_into("<Q", world_buf, 0xC0, 0 if pre_empty else (HEAP_BASE + 0xE000))
        struct.pack_into("<Q", world_buf, 0xC8, 0 if post_empty else (HEAP_BASE + 0xE100))
        struct.pack_into("<Q", world_buf, 0xE0, BUF_ARR)
        struct.pack_into("<i", world_buf, 0xE8, nslots)
        struct.pack_into("<Q", world_buf, 0xF0, USED_ARR)
        world_buf[0x120] = 1

        buf_arr = b"".join(struct.pack("<Q", HEAP_BASE + 0xD000 + s * 0x100) for s in range(max(nslots, 1)))
        used_arr = bytes(initial_used) if initial_used else b"\x00"

        mem_init = {
            WORLD: bytes(world_buf),
            INST_ARR: struct.pack("<Qi", INST_PTRS, len(inst_specs)),
            BUF_ARR: buf_arr,
            USED_ARR: used_arr,
        }

        if ms_ptr:
            ms_b = bytearray(0x28)
            struct.pack_into("<Q", ms_b, 0x08, 0x100)
            struct.pack_into("<Q", ms_b, 0x18, 0x200 if ms_has_space else 0x100)
            mem_init[ms_ptr] = bytes(ms_b)

        inst_ptrs = bytearray(max(len(inst_specs), 1) * 8)
        stubs = {}

        for idx, spec in enumerate(inst_specs):
            base = HEAP_BASE + 0x1000 + idx * 0x800
            INST       = base + 0x000
            CD         = base + 0x200
            STATES_ARR = base + 0x300
            STATE      = base + 0x340
            OP_IDXS    = base + 0x380
            OPS_ARR    = base + 0x3C0
            OV_ARR     = base + 0x400
            OV_OBJ     = base + 0x440
            OV_EXEC    = base + 0x480
            REP_ARR    = base + 0x4C0

            struct.pack_into("<Q", inst_ptrs, idx * 8, INST)
            ib = bytearray(0x140)
            struct.pack_into("<Q", ib, 0x18, CD)
            ib[0x130] = spec["active"]
            struct.pack_into("<i", ib, 0x134, 1)  # stateIdx = 1
            if spec.get("reps") is not None:
                struct.pack_into("<Q", ib, 0x88, OV_ARR)
                struct.pack_into("<i", ib, 0x90, 2)
                mem_init[OV_ARR] = struct.pack("<I4xQ", 99, 0) + struct.pack("<I4xQ", 1, OV_OBJ)
                ov_obj = bytearray(0x20)
                struct.pack_into("<Q", ov_obj, 0x18, OV_EXEC)
                mem_init[OV_OBJ] = bytes(ov_obj)
                ov_exec = bytearray(0x20)
                struct.pack_into("<Q", ov_exec, 0x18, REP_ARR)
                mem_init[OV_EXEC] = bytes(ov_exec)
                mem_init[REP_ARR] = struct.pack(f"<{len(spec['reps'])}i", *spec["reps"])

            cd = bytearray(0x80)
            struct.pack_into("<Q", cd, 0x18, 0x03900001)  # tagged name ptr (low bit cleared)
            struct.pack_into("<Q", cd, 0x50, OPS_ARR)
            struct.pack_into("<Q", cd, 0x60, STATES_ARR)

            mem_init[STATES_ARR] = struct.pack("<QQ", 0, STATE)
            st = bytearray(0x30)
            nops = spec["nops"]
            struct.pack_into("<Q", st, 0x20, OP_IDXS)
            struct.pack_into("<i", st, 0x28, nops)
            mem_init[STATE] = bytes(st)
            if nops > 0:
                mem_init[OP_IDXS] = struct.pack(f"<{nops}i", *range(nops))
                ops_arr = bytearray(nops * 8)
                for oi in range(nops):
                    OP_OBJ  = base + 0x500 + oi * 0x40
                    OP_VTBL = base + 0x600 + oi * 0x40
                    OP_FN   = STUB_BASE + 0x100 + (idx * 8 + oi) * 0x10
                    struct.pack_into("<Q", ops_arr, oi * 8, OP_OBJ)
                    mem_init[OP_OBJ] = struct.pack("<Q", OP_VTBL)
                    vt = bytearray(0x30)
                    struct.pack_into("<Q", vt, 0x28, OP_FN)
                    mem_init[OP_VTBL] = bytes(vt)
                    def make_op_stub(tag):
                        def _fn(side, addr, gx, sx, gs0, ss0, rd, wr, log):
                            ctx = gx(1)
                            ctx_snap = struct.unpack("<fQQQBI", rd(ctx, 4 + 4 + 24 + 8)[:4] + rd(ctx + 8, 24) + rd(ctx + 32, 1) + rd(ctx + 36, 4))
                            log.append((tag, gx(0), ctx_snap))
                        return _fn
                    stubs[OP_FN] = make_op_stub(f"op_{idx}_{oi}")
                mem_init[OPS_ARR] = bytes(ops_arr)

            mem_init[INST] = bytes(ib)
            mem_init[CD]   = bytes(cd)

        mem_init[INST_PTRS] = bytes(inst_ptrs)

        ms_key_va = struct.unpack_from("<Q", h.main_img_clean, 0x0432A848 - MAIN_BASE)[0]
        ms_key    = 11
        mem_init[ms_key_va] = struct.pack("<H", ms_key)

        def stub_tls(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            sx(0, ms_ptr if (gx(0) & 0xFFFF) == ms_key else 0)

        def stub_rec(name, nx=2, ret_val=None):
            def _fn(side, addr, gx, sx, gs0, ss0, rd, wr, log):
                log.append(tuple([name] + [gx(i) for i in range(nx)]))
                if ret_val is not None:
                    sx(0, ret_val)
            return _fn

        def stub_03093c50(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("03093c50", gx(0)))
            wr(gx(1), struct.pack("<8f", 1, 2, 3, 0, 4, 5, 6, 0))

        def stub_02fb80c0(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("02fb80c0", gx(0), gx(1), gx(4) & 0xFFFFFFFF))
            wr(gx(2), struct.pack("<Q", DBG_OUT))

        stubs.update({
            0x02F86E40: stub_tls,
            0x03097000: stub_rec("03097000", nx=4),
            0x030966A0: stub_rec("030966a0", nx=3, ret_val=dbg_flag),
            0x02FB7D70: stub_rec("timerBegin", nx=2),
            0x02FB7DE0: stub_rec("timerEnd", nx=2),
            0x02FB7E40: stub_rec("02fb7e40", nx=3),
            0x0320E990: stub_rec("lockMutex", nx=1),
            0x0320E9D0: stub_rec("unlockMutex", nx=1),
            0x0305CF70: stub_rec("preOps", nx=2),
            0x0305D5E0: stub_rec("postOps", nx=2),
            0x03093C50: stub_03093c50,
            0x02FB80C0: stub_02fb80c0,
        })
        if not (pre_empty and post_empty):
            # When non-empty, stub 0x03097250 on both sides; when empty, let Unicorn run real 0x03097250!
            stubs[0x03097250] = stub_rec("03097250", nx=2)

        check_ranges = [
            (WORLD + 0xC0, 0x10),
            (USED_ARR, len(used_arr)),
        ]
        if dbg_flag and ms_ptr:
            check_ranges.append((DBG_OUT, 0x18))

        h.run_both(
            pc=0x03097330,
            x_in={0: WORLD, 1: 0x1234, 2: INST_ARR},
            s_in={0: 1.0 / 30.0},
            mem_init=mem_init,
            check_ranges=check_ranges,
            stubs=stubs,
            label=label,
        )
        cases += 1

    # 1. Empty instance list, empty listeners (fast-out)
    run_world_case([], 2, [0, 0], True, True, 0, 0, False, "world_empty")
    # 2. Mix of inactive, 0-op, normal ops, override reps=[0, 2, 1], scratch pool partial
    run_world_case(
        [
            {"active": 0, "nops": 2},
            {"active": 1, "nops": 0},
            {"active": 1, "nops": 2},
            {"active": 1, "nops": 3, "reps": [0, 2, 1]},
        ],
        nslots=2, initial_used=[1, 0], pre_empty=True, post_empty=True,
        dbg_flag=0, ms_ptr=0, ms_has_space=False, label="world_mixed_overrides",
    )
    # 3. Non-empty listeners, active monitor with space (triggers 0x02fb7e40) + dbg_flag=1
    run_world_case(
        [{"active": 1, "nops": 2}],
        nslots=0, initial_used=[], pre_empty=False, post_empty=False,
        dbg_flag=1, ms_ptr=HEAP_BASE + 0x0500, ms_has_space=True, label="world_listeners_dbg_mon",
    )
    # 4. Active monitor FULL (cur == end, skips 0x02fb7e40) + pool exhausted
    run_world_case(
        [{"active": 1, "nops": 1}, {"active": 1, "nops": 1}],
        nslots=1, initial_used=[1], pre_empty=True, post_empty=True,
        dbg_flag=0, ms_ptr=HEAP_BASE + 0x0500, ms_has_space=False, label="world_mon_full_pool_empty",
    )

    print(f"      PASS: 0x03097330 ({cases} cases incl. overrides, scratch pool, empty/full listeners, dbg) — 0-ULP bit-exact!")
    return cases


# ============================================================================
# 5. Test 0x01c8e620 (Actor 2D/3D Sight/Range Sensor)
# ============================================================================

def test_01c8e620(h: Harness):
    print("[5/6] Testing 0x01c8e620 (Actor 2D/3D Sight/Range Sensor, REAL leaves)...")
    rng = random.Random(20261205)
    cases = 0

    def run_sight_case(
        has_comp: bool, has_x22: bool, out_d_en: bool,
        v1_ret: int, v2_ret: int,
        eye_off: tuple[float, float, float],
        scale: tuple[float, float, float],
        pos: tuple[float, float, float],
        target: tuple[float, float, float],
        yaw: int, max_dist: float, max_ang: int, label: str,
    ):
        nonlocal cases
        SELF   = HEAP_BASE + 0x0000
        ACTOR  = HEAP_BASE + 0x0400
        COMP   = HEAP_BASE + 0x1400
        X22    = HEAP_BASE + 0x1600
        TARGET = HEAP_BASE + 0x1A00
        OUT_D  = HEAP_BASE + 0x1A20
        VTBL   = HEAP_BASE + 0x1B00
        FN1    = STUB_BASE + 0x200
        FN2    = STUB_BASE + 0x210

        self_buf = bytearray(0x2B0)
        struct.pack_into("<Q", self_buf, 0x08, ACTOR)
        struct.pack_into("<I", self_buf, 0x298, max_ang)
        struct.pack_into("<f", self_buf, 0x29C, max_dist)
        struct.pack_into("<Q", self_buf, 0x2A0, VTBL)

        actor_buf = bytearray(0xD00)
        struct.pack_into("<Q", actor_buf, 0x48, COMP if has_comp else 0)
        struct.pack_into("<3f", actor_buf, 0xC20 + 10 * 12, *eye_off)

        comp_buf = bytearray(0x80)
        struct.pack_into("<Q", comp_buf, 0x68, X22 if has_x22 else 0)

        x22_buf = bytearray(0x2C0)
        struct.pack_into("<3f", x22_buf, 0x278, *pos)
        struct.pack_into("<3f", x22_buf, 0x2A0, *scale)
        struct.pack_into("<I",  x22_buf, 0x2B4, yaw & 0xFFFFFFFF)

        vtbl_buf = bytearray(0x20)
        struct.pack_into("<Q", vtbl_buf, 0x00, FN2)
        struct.pack_into("<Q", vtbl_buf, 0x10, FN1)

        def stub_fn1(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("fn1", gx(0)))
            sx(0, v1_ret)

        def stub_fn2(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("fn2", gx(0), gx(1)))
            sx(0, v2_ret)

        h.run_both(
            pc=0x01C8E620,
            x_in={0: SELF, 1: TARGET, 2: OUT_D if out_d_en else 0},
            s_in={},
            mem_init={
                SELF: bytes(self_buf),
                ACTOR: bytes(actor_buf),
                COMP: bytes(comp_buf),
                X22: bytes(x22_buf),
                TARGET: struct.pack("<3f", *target),
                OUT_D: struct.pack("<f", -999.0),
                VTBL: bytes(vtbl_buf),
            },
            check_ranges=[(OUT_D, 4)],
            stubs={FN1: stub_fn1, FN2: stub_fn2},
            check_x0=True,
            label=label,
        )
        cases += 1

    # Null early-outs
    run_sight_case(False, False, True, 0, 0, (0, 0, 0), (1, 1, 1), (0, 0, 0), (1, 0, 1), 0, 50.0, 0x40000000, "sight_null_comp")
    run_sight_case(True, False, True, 0, 0, (0, 0, 0), (1, 1, 1), (0, 0, 0), (1, 0, 1), 0, 50.0, 0x40000000, "sight_null_x22")
    # Vtable rejection + acceptance
    run_sight_case(True, True, True, 1, 0, (0, 1, 0), (1, 1, 1), (0, 0, 0), (1, 0, 1), 0, 50.0, 0x40000000, "sight_v2_reject")
    run_sight_case(True, True, False, 1, 1, (0, 1, 0), (1, 1, 1), (0, 0, 0), (1, 0, 1), 0, 50.0, 0x40000000, "sight_v2_accept_noout")
    # Height boundaries (-15.0, 40.0) & zero vector (dx=0, dz=0)
    for dy in [-15.1, -15.0, 0.0, 40.0, 40.1]:
        run_sight_case(True, True, True, 0, 0, (0, 0, 0), (1, 1, 1), (0, 0, 0), (0.0, dy, 0.0), 0, 10.0, 0x10000000, f"sight_dy_{dy}")
    # All 8 octants + yaw wrap-around
    octants = [
        (1, 3), (3, 1), (3, -1), (1, -3),
        (-1, -3), (-3, -1), (-3, 1), (-1, 3),
    ]
    for oi, (dx, dz) in enumerate(octants):
        for yaw in [0, 0x20000000, 0x7FFFFFFF, 0x80000000, 0xF0000000]:
            run_sight_case(
                True, True, True, 0, 0,
                (0.2, 1.5, -0.3), (1.1, 0.9, 1.2), (10.0, 5.0, -4.0),
                (10.0 + 0.22 + dx, 5.0 + 1.35 + rng.uniform(-10, 30), -4.0 - 0.36 + dz),
                yaw, 20.0, 0x30000000, f"sight_oct{oi}_yaw{yaw:#x}",
            )

    print(f"      PASS: 0x01c8e620 ({cases} cases across all 8 octants, boundaries, REAL ARM64 leaves) — 0-ULP bit-exact!")
    return cases


# ============================================================================
# 6. Test 0x02f449b0 (Phive Skeleton Chain/IK/Spring Solver)
# ============================================================================

def _rand_unit_quat(rng: random.Random) -> list[float]:
    qx, qy, qz, qw = [rng.uniform(-1.0, 1.0) for _ in range(4)]
    n = math.sqrt(qx*qx + qy*qy + qz*qz + qw*qw)
    if n < 1e-6:
        return [0.0, 0.0, 0.0, 1.0]
    return [qx/n, qy/n, qz/n, qw/n]


def _rand_mat34(rng: random.Random, pos_scale: float = 5.0) -> list[float]:
    qx, qy, qz, qw = _rand_unit_quat(rng)
    xx, yy, zz = qx*qx, qy*qy, qz*qz
    xy, xz, yz = qx*qy, qx*qz, qy*qz
    wx, wy, wz = qw*qx, qw*qy, qw*qz
    px, py, pz = [rng.uniform(-pos_scale, pos_scale) for _ in range(3)]
    return [
        1 - 2*(yy + zz), 2*(xy - wz),     2*(xz + wy),     px,
        2*(xy + wz),     1 - 2*(xx + zz), 2*(yz - wx),     py,
        2*(xz - wy),     2*(yz + wx),     1 - 2*(xx + yy), pz,
    ]


def test_02f449b0(h: Harness):
    print("[6/8] Testing 0x02f449b0 (Phive Skeleton Chain/IK/Spring Solver)...")
    rng = random.Random(202605)
    cases = 0

    for tc in range(60):
        SELF  = HEAP_BASE + 0x0000
        M34   = HEAP_BASE + 0x0200
        SKEL  = HEAP_BASE + 0x0300
        PARAM = HEAP_BASE + 0x0400
        NODES = HEAP_BASE + 0x1000
        LOC   = HEAP_BASE + 0x3000
        WLD   = HEAP_BASE + 0x3400

        if tc == 0:
            flags, ra, rb, n_nodes = 1, 0, 1, 3
        elif tc == 1:
            flags, ra, rb, n_nodes = 0, -1, 1, 3
        elif tc == 2:
            flags, ra, rb, n_nodes = 0, 0, -1, 3
        else:
            flags = 2 if (tc % 5 == 0) else 0
            ra, rb = 0, 0
            n_nodes = rng.choice([0, 2, 3, 4, 5])

        has_par_bone = (tc % 3 != 0)
        self_buf = bytearray(0xB0)
        struct.pack_into("<H", self_buf, 0x18, flags)
        struct.pack_into("<Q", self_buf, 0x20, SKEL)
        struct.pack_into("<Q", self_buf, 0x28, PARAM)
        struct.pack_into("<hh", self_buf, 0x30, ra, rb)
        struct.pack_into("<3f", self_buf, 0x34, *[rng.uniform(-0.5, 0.5) for _ in range(3)])
        struct.pack_into("<7f", self_buf, 0x40, *(_rand_unit_quat(rng) + [rng.uniform(-3, 3) for _ in range(3)]))
        struct.pack_into("<7f", self_buf, 0x5C, *(_rand_unit_quat(rng) + [rng.uniform(-1, 1) for _ in range(3)]))
        struct.pack_into("<hh", self_buf, 0x78, 1 if has_par_bone else -1, 1 if has_par_bone else -1)
        struct.pack_into("<f",  self_buf, 0x7C, rng.uniform(0.0, 1.0))
        struct.pack_into("<3f", self_buf, 0x80, *[rng.uniform(-0.5, 0.5) for _ in range(3)])
        struct.pack_into("<3f", self_buf, 0x8C, *[rng.uniform(-0.2, 0.2) for _ in range(3)])
        struct.pack_into("<i",  self_buf, 0x98, n_nodes)
        struct.pack_into("<Q",  self_buf, 0xA0, NODES)

        skel_buf = bytearray(0x20)
        struct.pack_into("<Q", skel_buf, 0x08, HEAP_BASE + 0x3800)

        param_buf = bytearray(0x340)
        min_a = rng.uniform(0.0, 0.5)
        max_a = min_a + rng.uniform(0.5, 3.0)
        struct.pack_into("<i", param_buf, 0x2F0, rng.randint(1, 20))
        struct.pack_into("<f", param_buf, 0x310, min_a)
        struct.pack_into("<f", param_buf, 0x330, max_a)

        loc_buf = bytearray(12 * 0x20)
        wld_buf = bytearray(12 * 0x20)
        for bi in range(12):
            struct.pack_into("<7f", loc_buf, bi * 0x20, *(_rand_unit_quat(rng) + [rng.uniform(-1, 1) for _ in range(3)]))
            struct.pack_into("<7f", wld_buf, bi * 0x20, *(_rand_unit_quat(rng) + [rng.uniform(-2, 2) for _ in range(3)]))

        nodes_buf = bytearray(max(n_nodes, 1) * 0xE0)
        for ni in range(n_nodes):
            off = ni * 0xE0
            par_va = 0 if ni == 0 else (NODES + (ni - 1) * 0xE0)
            chd_va = 0 if ni == n_nodes - 1 else (NODES + (ni + 1) * 0xE0)
            is_dummy = (ni == n_nodes - 1 and ni > 0 and tc % 4 == 0)
            ba = -1 if is_dummy else (ni + 2)
            bb = -1 if is_dummy else (ni + 2)
            rest_q = _rand_unit_quat(rng)
            rest_p = [rng.uniform(0.2, 1.5), rng.uniform(-0.5, 0.5), rng.uniform(-0.5, 0.5)]
            struct.pack_into("<7f", nodes_buf, off + 0x00, *(rest_q + rest_p))
            struct.pack_into("<hh", nodes_buf, off + 0x1C, ba, bb)
            struct.pack_into("<QQ", nodes_buf, off + 0x20, par_va, chd_va)
            struct.pack_into("<7f", nodes_buf, off + 0x30, *(_rand_unit_quat(rng) + [rng.uniform(-2, 2) for _ in range(3)]))
            struct.pack_into("<7f", nodes_buf, off + 0x4C, *(_rand_unit_quat(rng) + [rng.uniform(-2, 2) for _ in range(3)]))
            struct.pack_into("<6fff", nodes_buf, off + 0x68,
                             *[rng.uniform(-3, 3) for _ in range(3)],
                             *[rng.uniform(-0.5, 0.5) for _ in range(3)],
                             rng.uniform(0.05, 0.8), rng.uniform(0.05, 0.8))
            struct.pack_into("<7f", nodes_buf, off + 0x88, *(_rand_unit_quat(rng) + [rng.uniform(-1, 1) for _ in range(3)]))
            struct.pack_into("<6fff", nodes_buf, off + 0xA4,
                             *[rng.uniform(-3, 3) for _ in range(3)],
                             *[rng.uniform(-0.5, 0.5) for _ in range(3)],
                             rng.uniform(0.05, 0.8), rng.uniform(0.05, 0.8))
            struct.pack_into("<7f", nodes_buf, off + 0xC4, *(_rand_unit_quat(rng) + [rng.uniform(-1, 1) for _ in range(3)]))

        def stub_get_local(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            b = gx(1) & 0xF
            sx(0, LOC + b * 0x20)

        def stub_get_world(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            b = gx(1) & 0xF
            sx(0, WLD + b * 0x20)

        def stub_set_local(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            b = gx(1) & 0xF
            data = rd(gx(2), 28)
            wr(LOC + b * 0x20, data)
            log.append(("set_local", b, data))

        def stub_acosf(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            ss0(math.acos(max(-1.0, min(1.0, gs0()))))

        def stub_sinf(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            ss0(math.sin(gs0()))

        stubs = {
            0x02F577F0: stub_get_local,
            0x02F57AC0: stub_get_world,
            0x02F57FE0: stub_set_local,
            0x0320E8A0: stub_acosf,
            0x0320E580: stub_sinf,
        }

        check_ranges = [(SELF, 0xA8), (LOC, 12 * 0x20)]
        if n_nodes:
            check_ranges.append((NODES, n_nodes * 0xE0))

        h.run_both(
            pc=0x02F449B0,
            x_in={0: SELF, 1: M34},
            s_in={},
            mem_init={
                SELF: bytes(self_buf),
                M34: struct.pack("<12f", *_rand_mat34(rng, 4.0)),
                SKEL: bytes(skel_buf),
                PARAM: bytes(param_buf),
                NODES: bytes(nodes_buf),
                LOC: bytes(loc_buf),
                WLD: bytes(wld_buf),
            },
            check_ranges=check_ranges,
            stubs=stubs,
            check_x0=False,
            label=f"phive_ik_{tc}",
        )
        cases += 1

    print(f"      PASS: 0x02f449b0 ({cases} cases across reset/steady, 0..5 chains, dummy tail, slerp, expf LUT) — 0-ULP bit-exact!")
    return cases


# ============================================================================
# 7. Test 0x02f49150 (Phive Bone Position/Rotation Constraint Solver)
# ============================================================================

def test_02f49150(h: Harness):
    print("[7/8] Testing 0x02f49150 (Phive Bone Position/Rotation Constraint Solver)...")
    rng = random.Random(202606)
    cases = 0

    for tc in range(60):
        SELF  = HEAP_BASE + 0x0000
        PARAM = HEAP_BASE + 0x0200
        FLG   = HEAP_BASE + 0x0400
        SKEL  = HEAP_BASE + 0x0500
        CFG   = HEAP_BASE + 0x0600
        BMAP  = HEAP_BASE + 0x0C00
        CHANS = HEAP_BASE + 0x1000
        DESCS = HEAP_BASE + 0x2000
        LOC   = HEAP_BASE + 0x3000
        WLD   = HEAP_BASE + 0x3400

        flg = rng.choice([0, 4, 8, 12])
        mode_p = rng.choice([-2, -1, 1])
        mode_r = rng.choice([-2, -1, 1])
        weight = 1.0 if (tc % 3 == 0) else rng.uniform(0.05, 0.95)
        rot_ok = 0 if (tc % 7 == 0) else 1
        bad_bone = (tc == 0)

        self_buf = bytearray(0x30)
        struct.pack_into("<QQ",  self_buf, 0x08, SKEL, CFG)
        struct.pack_into("<IIQ", self_buf, 0x20, 4, 0, BMAP)

        bmap_buf = struct.pack("<hhhh", -1 if bad_bone else 0, 2, 1, 3)

        param_buf = bytearray(0xD0)
        struct.pack_into("<i", param_buf, 0x48, 0)
        struct.pack_into("<i", param_buf, 0x88, -1 if (tc == 1) else 0)
        struct.pack_into("<i", param_buf, 0xC8, -1 if (tc == 2) else 1)

        cfg_buf = bytearray(0x370)
        struct.pack_into("<IIQ", cfg_buf, 0x1F0, 6, 0, CHANS)
        struct.pack_into("<IIQ", cfg_buf, 0x358, 2, 0, DESCS)

        chans_buf = bytearray(6 * 0xB0)
        for ci in range(6):
            off = ci * 0xB0
            s1 = -1 if (ci == 0 and tc % 4 == 0) else ci
            s2 = -1 if (ci % 2 == 0) else (ci + 10)
            lo = rng.uniform(-2.0, 0.0)
            hi = lo + rng.uniform(0.5, 4.0)
            struct.pack_into("<i", chans_buf, off + 0x48, s1)
            struct.pack_into("<i", chans_buf, off + 0x68, s2)
            struct.pack_into("<f", chans_buf, off + 0x88, lo)
            struct.pack_into("<f", chans_buf, off + 0xA8, hi)

        descs_buf = bytearray(2 * 0x290)
        # Pos desc (idx 0)
        struct.pack_into("<3f", descs_buf, 0x48, *[rng.uniform(-2, 2) for _ in range(3)])
        struct.pack_into("<i",  descs_buf, 0xE8, mode_p)
        struct.pack_into("<f",  descs_buf, 0x168, rng.uniform(-1, 1))
        struct.pack_into("<f",  descs_buf, 0x188, rng.uniform(-1, 1))
        struct.pack_into("<f",  descs_buf, 0x1A8, rng.uniform(-1, 1))
        struct.pack_into("<i",  descs_buf, 0x228, -1 if (tc % 2 == 0) else 0)
        struct.pack_into("<i",  descs_buf, 0x248, -1 if (tc % 3 == 0) else 1)
        struct.pack_into("<i",  descs_buf, 0x268, 2)
        # Rot desc (idx 1)
        ro = 0x290
        struct.pack_into("<4f", descs_buf, ro + 0x70, *_rand_unit_quat(rng))
        struct.pack_into("<i",  descs_buf, ro + 0xE8, mode_r)
        struct.pack_into("<f",  descs_buf, ro + 0x108, rng.uniform(-1, 1))
        struct.pack_into("<f",  descs_buf, ro + 0x128, rng.uniform(-1, 1))
        struct.pack_into("<f",  descs_buf, ro + 0x148, rng.uniform(-1, 1))
        struct.pack_into("<i",  descs_buf, ro + 0x1C8, -1 if (tc % 2 == 1) else 3)
        struct.pack_into("<i",  descs_buf, ro + 0x1E8, 4)
        struct.pack_into("<i",  descs_buf, ro + 0x208, -1 if (tc % 5 == 0) else 5)

        loc_buf = bytearray(8 * 0x20)
        wld_buf = bytearray(8 * 0x20)
        for bi in range(8):
            struct.pack_into("<7f", loc_buf, bi * 0x20, *(_rand_unit_quat(rng) + [rng.uniform(-2, 2) for _ in range(3)]))
            struct.pack_into("<7f", wld_buf, bi * 0x20, *(_rand_unit_quat(rng) + [rng.uniform(-2, 2) for _ in range(3)]))

        q_out_rand = _rand_unit_quat(rng)
        chan_vals = [rng.uniform(-3.0, 3.0) for _ in range(20)]

        def stub_get_local(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            sx(0, LOC + (gx(1) & 0xF) * 0x20)

        def stub_get_world(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            sx(0, WLD + (gx(1) & 0xF) * 0x20)

        def stub_set_local(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            b = gx(1) & 0xF
            data = rd(gx(2), 28)
            wr(LOC + b * 0x20, data)
            log.append(("set_local", b, data))

        def stub_set_world(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            b = gx(1) & 0xF
            data = rd(gx(2), 28)
            wr(WLD + b * 0x20, data)
            log.append(("set_world", b, gx(3) & 0xFF, data))

        def stub_eval_chan(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            idx = gx(1) & 0xFFFFFFFF
            log.append(("chan", idx))
            ss0(chan_vals[idx % len(chan_vals)])

        def stub_euler_to_quat(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            eul = struct.unpack("<3I", rd(gx(1), 12))
            log.append(("eul", eul, gx(2), gx(3), gx(4)))
            wr(gx(0), struct.pack("<4f", *q_out_rand))
            sx(0, rot_ok)

        def stub_qp_inv_mul(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            a = rd(gx(1), 28)
            b = rd(gx(2), 28)
            log.append(("inv_mul", a, b))
            wr(gx(0), b)

        def stub_acosf(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            ss0(math.acos(max(-1.0, min(1.0, gs0()))))

        def stub_sinf(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            ss0(math.sin(gs0()))

        stubs = {
            0x02F577F0: stub_get_local,
            0x02F57AC0: stub_get_world,
            0x02F57FE0: stub_set_local,
            0x02F57D60: stub_set_world,
            0x02F49C30: stub_eval_chan,
            0x02F59530: stub_euler_to_quat,
            0x02F46D20: stub_qp_inv_mul,
            0x0320E8A0: stub_acosf,
            0x0320E580: stub_sinf,
        }

        h.run_both(
            pc=0x02F49150,
            x_in={0: SELF, 1: PARAM, 2: FLG},
            s_in={0: weight},
            mem_init={
                SELF: bytes(self_buf),
                PARAM: bytes(param_buf),
                FLG: struct.pack("<B", flg),
                CFG: bytes(cfg_buf),
                BMAP: bmap_buf,
                CHANS: bytes(chans_buf),
                DESCS: bytes(descs_buf),
                LOC: bytes(loc_buf),
                WLD: bytes(wld_buf),
            },
            check_ranges=[(LOC, 8 * 0x20), (WLD, 8 * 0x20)],
            stubs=stubs,
            check_x0=False,
            label=f"phive_cstr_{tc}",
        )
        cases += 1

    print(f"      PASS: 0x02f49150 ({cases} cases across pos/rot, modes -2/-1/bone, weight==1/slerp, channels) — 0-ULP bit-exact!")
    return cases


def compile_chain_lib(tmpdir: Path) -> ctypes.CDLL:
    harness_c = tmpdir / "harness_chain.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmpdir / "libcloth_chain_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        "-DCLOTH_CHAIN_TEST",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t17_cloth.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t20_cloth2.c"),
        str(harness_c),
        "-lm",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("CHAIN HOST COMPILE FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    lib = ctypes.CDLL(str(lib_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    lib.test_reset_guest_call_count.argtypes = []
    lib.test_get_guest_call_count.restype = ctypes.c_uint32
    lib.test_t17_count.restype = ctypes.c_uint32
    lib.test_t17_pc.argtypes = [ctypes.c_uint32]
    lib.test_t17_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    return lib


# ============================================================================
# 9. End-to-End Multi-Substep Native-Buffer Direct-C Cloth Chain Test
#    Runs REAL UNSTUBBED ARM64 0x0311eda0 -> 0x031877e0 -> 0x03124910 ->
#      {0x03085d30/40/50, 0x030c35e0, 0x030a94a0 -> 0x030a9d20..0x030ac4a0,
#       0x03126070 -> 0x03125c50 -> 0x03126500 -> 0x03139f40}
#    against linked t17_cloth.c + t20_cloth2.c with ClothNativeBuf!
# ============================================================================

def test_cloth_native_chain(main_nso: Path, tmpdir: Path) -> int:
    print("[9/9] Testing End-to-End Multi-Substep Native-Buffer Direct-C Cloth Chain (REAL ARM64)...")
    lib_chain = compile_chain_lib(tmpdir)
    h = Harness(main_nso, lib_chain)
    rng = random.Random(20261209)
    cases = 0

    configs = [
        # (n_parts, substeps, iters, w24_mode, act_cnt, lr_apply_norm, lr_shape, n_cols, label)
        (5,  2, 2, 0, 0, 0, 0, 2, "chain_n5_s2_i2_noact_sphere"),
        (16, 3, 2, 1, 0, 1, 0, 3, "chain_n16_s3_i2_noact_sphnorm"),
        (19, 2, 3, 2, 1, 1, 1, 2, "chain_n19_s2_i3_act_cyl"),
        (35, 4, 2, 1, 0, 1, 0, 3, "chain_n35_s4_i2_noact_batch_rem"),
        (64, 3, 2, 2, 1, 0, 0, 4, "chain_n64_s3_i2_act_4caps"),
        (24, 2, 2, 2, 0, 1, 1, 2, "chain_n24_s2_i2_prep50_powf"),
    ]

    for ci_cfg, (n_parts, substeps, iters, w24_mode, act_cnt, lr_apply_norm, lr_shape, n_cols, label) in enumerate(configs):
        OP          = HEAP_BASE + 0x0000
        CTX         = HEAP_BASE + 0x0100
        WORLD       = HEAP_BASE + 0x0200
        CLOTH_INST  = HEAP_BASE + 0x0400
        SIM_ARR     = HEAP_BASE + 0x0600
        SIM_DATA    = HEAP_BASE + 0x0800
        SETUP_DATA  = HEAP_BASE + 0x0C00
        TS_ARR      = HEAP_BASE + 0x1000
        TS_OBJ      = HEAP_BASE + 0x1100
        BONE_TFS    = HEAP_BASE + 0x1400
        COL_BONEIDX = HEAP_BASE + 0x1C00
        COL_OFFTFS  = HEAP_BASE + 0x1E00
        COL_PTRS    = HEAP_BASE + 0x2400
        COLS_MEM    = HEAP_BASE + 0x2600
        SHAPES_MEM  = HEAP_BASE + 0x3400
        ACT_COLS    = HEAP_BASE + 0x4000
        CFG_MAP1    = HEAP_BASE + 0x5000
        CFG_MID     = HEAP_BASE + 0x5100
        CFG_MAP2    = HEAP_BASE + 0x5200
        CFG_ENTRY   = HEAP_BASE + 0x5300
        CFGS_BASE   = HEAP_BASE + 0x5400
        SOLVE_LIST  = HEAP_BASE + 0x5600
        DISP_OBJ    = HEAP_BASE + 0x5700
        FN_TBL      = HEAP_BASE + 0x5800
        CS_ARR      = HEAP_BASE + 0x5900
        CS_LINK     = HEAP_BASE + 0x5A00
        CS_LR       = HEAP_BASE + 0x5B00
        VTBL_LINK   = HEAP_BASE + 0x5C00
        VTBL_LR     = HEAP_BASE + 0x5D00
        LINKS_BUF   = HEAP_BASE + 0x6000
        LR_BUF      = HEAP_BASE + 0x7000
        BUFS_ARR    = HEAP_BASE + 0x8000
        REF_OBJ     = HEAP_BASE + 0x8100
        REF_BUF     = HEAP_BASE + 0x8400
        RPOS_BUF    = HEAP_BASE + 0x9000
        RNORM_BUF   = HEAP_BASE + 0xA000
        FIXED_IDX   = HEAP_BASE + 0xB000
        MASKS_BUF   = HEAP_BASE + 0xB200
        PDATA_BUF   = HEAP_BASE + 0xC000
        POS_BUF     = HEAP_BASE + 0xD000
        PREV_BUF    = HEAP_BASE + 0xE000
        ACT_ARR     = HEAP_BASE + 0xF000
        ACT_OBJ     = HEAP_BASE + 0xF100
        ACT_VTBL    = HEAP_BASE + 0xF200
        ROUTER      = HEAP_BASE + 0xF400
        LIFO_BASE   = HEAP_BASE + 0x10000

        ms_key = 3
        mem_key = 7
        mem_key_va = struct.unpack_from("<Q", h.main_img_clean, 0x043276F8 - MAIN_BASE)[0]
        ms_key_va  = struct.unpack_from("<Q", h.main_img_clean, 0x0432A848 - MAIN_BASE)[0]

        op_buf = bytearray(0x80)
        struct.pack_into("<I", op_buf, 0x20, 42)
        struct.pack_into("<i", op_buf, 0x48, 0)
        struct.pack_into("<Q", op_buf, 0x50, CFGS_BASE)

        ctx_buf = bytearray(0x40)
        struct.pack_into("<f", ctx_buf, 0x00, 1.0 / 30.0)
        struct.pack_into("<Q", ctx_buf, 0x08, WORLD)
        struct.pack_into("<Q", ctx_buf, 0x10, CLOTH_INST)

        cloth_buf = bytearray(0x180)
        struct.pack_into("<Q", cloth_buf, 0x20, BUFS_ARR)
        struct.pack_into("<Q", cloth_buf, 0x30, TS_ARR)
        struct.pack_into("<Q", cloth_buf, 0x40, SIM_ARR)
        struct.pack_into("<Q", cloth_buf, 0x88, CFG_MAP1)
        struct.pack_into("<i", cloth_buf, 0x90, 1)
        struct.pack_into("<I", cloth_buf, 0x134, 99)

        sim_buf = bytearray(0x2A0)
        struct.pack_into("<Q", sim_buf, 0x18, SETUP_DATA)
        struct.pack_into("<Q", sim_buf, 0x20, POS_BUF)
        struct.pack_into("<i", sim_buf, 0x28, n_parts)
        struct.pack_into("<Q", sim_buf, 0x30, PREV_BUF)
        struct.pack_into("<f", sim_buf, 0x54, f32(0.92))
        struct.pack_into("<Q", sim_buf, 0xE8, ACT_ARR)
        struct.pack_into("<i", sim_buf, 0xF0, act_cnt)
        struct.pack_into("<I", sim_buf, 0x140, w24_mode)
        struct.pack_into("<f", sim_buf, 0x144, f32(1.0 if ci_cfg != 5 else 1.25))
        struct.pack_into("<f", sim_buf, 0x148, f32(1.0 if ci_cfg != 5 else 0.9))
        struct.pack_into("<Q", sim_buf, 0x168, COL_PTRS)
        struct.pack_into("<i", sim_buf, 0x170, n_cols)
        struct.pack_into("<i", sim_buf, 0x180, 0)
        struct.pack_into("<i", sim_buf, 0x18C, n_cols + 2)
        struct.pack_into("<Q", sim_buf, 0x190, ACT_COLS)
        struct.pack_into("<Q", sim_buf, 0x270, CLOTH_INST)
        struct.pack_into("<Q", sim_buf, 0x278, DISP_OBJ)

        n_fixed = min(3, n_parts)
        setup_buf = bytearray(0x1C0)
        struct.pack_into("<4f", setup_buf, 0x20, f32(0.0), f32(-9.81), f32(0.0), f32(0.0))
        struct.pack_into("<Q", setup_buf, 0x40, PDATA_BUF)
        struct.pack_into("<i", setup_buf, 0x48, n_parts)
        struct.pack_into("<Q", setup_buf, 0x50, FIXED_IDX)
        struct.pack_into("<i", setup_buf, 0x58, n_fixed)
        struct.pack_into("<Q", setup_buf, 0x88, CS_ARR)
        struct.pack_into("<i", setup_buf, 0xA8, 0)
        struct.pack_into("<Q", setup_buf, 0xB0, COL_BONEIDX)
        struct.pack_into("<Q", setup_buf, 0xC0, COL_OFFTFS)
        struct.pack_into("<i", setup_buf, 0xD8, n_cols)
        struct.pack_into("<Q", setup_buf, 0xE8, MASKS_BUF)

        rot_id = quat_to_rot33(0, 0, 0, 1)
        bone_tfs = bytearray(n_cols * 64)
        col_offtfs = bytearray(n_cols * 64)
        col_boneidx = bytearray(n_cols * 4)
        col_ptrs = bytearray(n_cols * 8)
        cols_mem = bytearray(n_cols * 0xA0)
        shapes_mem = bytearray(n_cols * 0x80)
        for k in range(n_cols):
            struct.pack_into("<i", col_boneidx, k * 4, k)
            if k == 0:
                old_r, new_r = rot_id, rot_id
                old_t = (0.0, 0.0, 0.0)
                new_t = (0.0, 0.0, 0.0)
            elif k == 1:
                r0 = rand_rot33(rng)
                old_r, new_r = r0, r0
                old_t = (0.3, -0.2, 0.1)
                new_t = (0.35, -0.2, 0.1)
            else:
                old_r = rand_rot33(rng)
                new_r = rand_rot33(rng)
                old_t = (rng.uniform(-0.5, 0.5), rng.uniform(-0.5, 0.5), rng.uniform(-0.5, 0.5))
                new_t = (old_t[0] + 0.05, old_t[1] - 0.03, old_t[2] + 0.02)

            struct.pack_into("<4f", col_offtfs, k * 64 + 0x00, *rot_id[0])
            struct.pack_into("<4f", col_offtfs, k * 64 + 0x10, *rot_id[1])
            struct.pack_into("<4f", col_offtfs, k * 64 + 0x20, *rot_id[2])
            struct.pack_into("<4f", col_offtfs, k * 64 + 0x30, 0.0, 0.0, 0.0, 1.0)

            struct.pack_into("<4f", bone_tfs, k * 64 + 0x00, *new_r[0])
            struct.pack_into("<4f", bone_tfs, k * 64 + 0x10, *new_r[1])
            struct.pack_into("<4f", bone_tfs, k * 64 + 0x20, *new_r[2])
            struct.pack_into("<4f", bone_tfs, k * 64 + 0x30, new_t[0], new_t[1], new_t[2], 1.0)

            cva = COLS_MEM + k * 0xA0
            sva = SHAPES_MEM + k * 0x80
            struct.pack_into("<Q", col_ptrs, k * 8, cva)
            struct.pack_into("<4f", cols_mem, k * 0xA0 + 0x20, *old_r[0])
            struct.pack_into("<4f", cols_mem, k * 0xA0 + 0x30, *old_r[1])
            struct.pack_into("<4f", cols_mem, k * 0xA0 + 0x40, *old_r[2])
            struct.pack_into("<4f", cols_mem, k * 0xA0 + 0x50, old_t[0], old_t[1], old_t[2], 1.0)
            struct.pack_into("<Q",  cols_mem, k * 0xA0 + 0x88, sva)
            cols_mem[k * 0xA0 + 0x9F] = 1

            struct.pack_into("<I",  shapes_mem, k * 0x80 + 0x18, 2)
            struct.pack_into("<4f", shapes_mem, k * 0x80 + 0x20, 0.0, -0.4, 0.0, 0.0)
            struct.pack_into("<4f", shapes_mem, k * 0x80 + 0x30, 0.0,  0.4, 0.0, 0.0)
            struct.pack_into("<f",  shapes_mem, k * 0x80 + 0x50, f32(0.45))

        solve_list = struct.pack("<3i", 0, 1, -1)
        cfg_map1 = struct.pack("<IIQ", 99, 0, CFG_MID)
        cfg_mid  = bytearray(0x30)
        struct.pack_into("<Q", cfg_mid, 0x20, CFG_MAP2)
        struct.pack_into("<i", cfg_mid, 0x28, 1)
        cfg_map2 = struct.pack("<IIQ", 42, 0, CFG_ENTRY)
        cfg_entry = bytearray(0x30)
        struct.pack_into("<Q", cfg_entry, 0x18, OP)
        struct.pack_into("<i", cfg_entry, 0x24, 0)
        struct.pack_into("<i", cfg_entry, 0x28, substeps)

        cfgs_base = bytearray(0x30)
        struct.pack_into("<Q", cfgs_base, 0x08, SOLVE_LIST)
        struct.pack_into("<i", cfgs_base, 0x10, 3)
        cfgs_base[0x28] = substeps
        cfgs_base[0x29] = iters
        cfgs_base[0x2A] = 1
        cfgs_base[0x2B] = 1 if w24_mode == 1 else 0

        disp_obj = bytearray(0x30)
        struct.pack_into("<Q", disp_obj, 0x18, FN_TBL)
        fn_tbl = struct.pack("<3Q", 0x03085D30, 0x03085D40, 0x03085D50)

        links = []
        for p in range(n_parts - 1):
            links.append((p, p + 1, f32(rng.uniform(0.1, 0.5)), f32(rng.uniform(0.4, 0.9))))
        links.append((1, 1, f32(0.2), f32(0.5)))
        links_bytes = b"".join(struct.pack("<HHff", a, b, r, s) for a, b, r, s in links)
        cs_link = bytearray(0x40)
        struct.pack_into("<Q", cs_link, 0x00, VTBL_LINK)
        struct.pack_into("<I", cs_link, 0x24, 8 if ci_cfg == 3 else (5 if ci_cfg == 1 else 1))
        struct.pack_into("<Q", cs_link, 0x28, LINKS_BUF)
        struct.pack_into("<i", cs_link, 0x30, len(links))
        vtbl_link = bytearray(0x40)
        struct.pack_into("<Q", vtbl_link, 0x38, 0x030C35E0)

        lr_entries = bytearray()
        for p in range(n_parts):
            lr_entries += struct.pack("<HHfff", p, p, f32(0.6), f32(0.35), f32(-0.35))
        cs_lr = bytearray(0x60)
        struct.pack_into("<Q", cs_lr, 0x00, VTBL_LR)
        struct.pack_into("<I", cs_lr, 0x24, 10 if ci_cfg == 3 else 2)
        struct.pack_into("<Q", cs_lr, 0x28, LR_BUF)
        struct.pack_into("<i", cs_lr, 0x30, n_parts)
        struct.pack_into("<i", cs_lr, 0x48, 0)
        struct.pack_into("<f", cs_lr, 0x4C, f32(0.85))
        struct.pack_into("<I", cs_lr, 0x50, lr_shape)
        struct.pack_into("<B", cs_lr, 0x54, lr_apply_norm)
        vtbl_lr = bytearray(0x40)
        struct.pack_into("<Q", vtbl_lr, 0x38, 0x030A94A0)

        bufs_arr = struct.pack("<2Q", REF_OBJ, REF_BUF)
        ref_obj = bytearray(0x120)
        struct.pack_into("<i", ref_obj, 0x110, 1)
        rb_rot = rand_rot33(rng)
        ref_buf = bytearray(0xE0)
        struct.pack_into("<Q", ref_buf, 0x18, RPOS_BUF)
        struct.pack_into("<B", ref_buf, 0x24, 16)
        struct.pack_into("<I", ref_buf, 0x28, 1)
        struct.pack_into("<Q", ref_buf, 0x40, RNORM_BUF if lr_apply_norm else 0)
        struct.pack_into("<B", ref_buf, 0x4C, 16)
        struct.pack_into("<I", ref_buf, 0x50, 1)
        struct.pack_into("<4f", ref_buf, 0x90, *rb_rot[0])
        struct.pack_into("<4f", ref_buf, 0xA0, *rb_rot[1])
        struct.pack_into("<4f", ref_buf, 0xB0, *rb_rot[2])
        struct.pack_into("<4f", ref_buf, 0xC0, 0.1, -0.1, 0.2, 1.0)

        pos_b = bytearray()
        prev_b = bytearray()
        pdata_b = bytearray()
        rpos_b = bytearray()
        rnorm_b = bytearray()
        masks_b = bytearray()
        for p in range(n_parts):
            px, py, pz = rng.uniform(-0.8, 0.8), rng.uniform(-0.8, 0.8), rng.uniform(-0.8, 0.8)
            pos_b   += struct.pack("<4f", f32(px), f32(py), f32(pz), f32(0.0))
            prev_b  += struct.pack("<4f", f32(px - 0.02), f32(py + 0.01), f32(pz - 0.01), f32(0.0))
            invm = 0.0 if p < n_fixed else f32(rng.uniform(0.5, 2.0))
            pdata_b += struct.pack("<4f", f32(1.0), invm, f32(0.15), f32(0.5))
            rpos_b  += struct.pack("<4f", f32(px * 0.5), f32(py * 0.5), f32(pz * 0.5), f32(0.0))
            rnorm_b += struct.pack("<4f", f32(0.0), f32(1.0), f32(0.0), f32(0.0))
            masks_b += struct.pack("<I", 0xFFFFFFFF if (p >= n_fixed) else 0)

        fixed_idx = struct.pack(f"<{n_fixed}H", *range(n_fixed))
        router = bytearray(0x68)
        struct.pack_into("<Q", router, 0x10, 0x4000)
        struct.pack_into("<Q", router, 0x18, LIFO_BASE + 0x80)
        struct.pack_into("<Q", router, 0x20, LIFO_BASE + 0x4000)
        struct.pack_into("<Q", router, 0x28, LIFO_BASE)

        act_arr = struct.pack("<Q", ACT_OBJ)
        act_obj = struct.pack("<Q", ACT_VTBL)
        act_vtbl = bytearray(0x30)
        struct.pack_into("<Q", act_vtbl, 0x20, STUB_BASE + 0x400)

        def stub_tls(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            k = gx(0) & 0xFFFF
            sx(0, ROUTER if k == mem_key else 0)

        def stub_acosf(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            ss0(math.acos(max(-1.0, min(1.0, gs0()))))

        def stub_powf(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            a = gs0()
            ss0(f32(math.pow(a, f32(-1.725))))

        def stub_030966a0(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            sx(0, 0)

        def stub_refer(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            pass

        def stub_memcpy(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            dst, src, cnt = gx(0), gx(1), gx(2)
            if cnt:
                wr(dst, rd(src, cnt))
            sx(0, dst)

        def stub_memset(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            dst, val, cnt = gx(0), gx(1) & 0xFF, gx(2)
            if cnt:
                wr(dst, bytes([val]) * cnt)
            sx(0, dst)

        def stub_wind_action(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            inst_p, f_p = gx(1), gx(2)
            pos_va = struct.unpack("<Q", rd(inst_p + 0x20, 8))[0]
            log.append(("act", inst_p, struct.unpack("<I", struct.pack("<f", gs0()))[0]))
            for p in range(n_parts):
                px = struct.unpack("<f", rd(pos_va + p * 16, 4))[0]
                wr(f_p + p * 16, struct.pack("<4f", f32(0.5 + 0.1 * px), f32(-0.2), f32(0.3), f32(0.0)))

        stubs = {
            0x02F86E40: stub_tls,
            0x0320E8A0: stub_acosf,
            0x02F82090: stub_powf,
            0x030966A0: stub_030966a0,
            0x0320F190: stub_refer,
            0x0320E430: stub_memcpy,
            0x0320E440: stub_memset,
            STUB_BASE + 0x400: stub_wind_action,
        }

        mem_init = {
            ms_key_va: struct.pack("<H", ms_key),
            mem_key_va: struct.pack("<H", mem_key),
            OP: bytes(op_buf),
            CTX: bytes(ctx_buf),
            WORLD: bytes(0x100),
            CLOTH_INST: bytes(cloth_buf),
            SIM_ARR: struct.pack("<Q", SIM_DATA),
            SIM_DATA: bytes(sim_buf),
            SETUP_DATA: bytes(setup_buf),
            TS_ARR: struct.pack("<Q", TS_OBJ),
            TS_OBJ: struct.pack("<QQQQ", 0, 0, 0, BONE_TFS),
            BONE_TFS: bytes(bone_tfs),
            COL_BONEIDX: bytes(col_boneidx),
            COL_OFFTFS: bytes(col_offtfs),
            COL_PTRS: bytes(col_ptrs),
            COLS_MEM: bytes(cols_mem),
            SHAPES_MEM: bytes(shapes_mem),
            CFG_MAP1: cfg_map1,
            CFG_MID: bytes(cfg_mid),
            CFG_MAP2: cfg_map2,
            CFG_ENTRY: bytes(cfg_entry),
            CFGS_BASE: bytes(cfgs_base),
            SOLVE_LIST: solve_list,
            DISP_OBJ: bytes(disp_obj),
            FN_TBL: fn_tbl,
            CS_ARR: struct.pack("<2Q", CS_LINK, CS_LR),
            CS_LINK: bytes(cs_link),
            CS_LR: bytes(cs_lr),
            VTBL_LINK: bytes(vtbl_link),
            VTBL_LR: bytes(vtbl_lr),
            LINKS_BUF: links_bytes,
            LR_BUF: bytes(lr_entries),
            BUFS_ARR: bufs_arr,
            REF_OBJ: bytes(ref_obj),
            REF_BUF: bytes(ref_buf),
            RPOS_BUF: bytes(rpos_b),
            RNORM_BUF: bytes(rnorm_b),
            FIXED_IDX: fixed_idx,
            MASKS_BUF: bytes(masks_b),
            PDATA_BUF: bytes(pdata_b),
            POS_BUF: bytes(pos_b),
            PREV_BUF: bytes(prev_b),
            ACT_ARR: act_arr,
            ACT_OBJ: act_obj,
            ACT_VTBL: bytes(act_vtbl),
            ROUTER: bytes(router),
        }

        h.run_both(
            pc=0x0311EDA0,
            x_in={0: OP, 1: CTX},
            s_in={},
            mem_init=mem_init,
            check_ranges=[
                (POS_BUF, n_parts * 16),
                (PREV_BUF, n_parts * 16),
                (SIM_DATA + 0x60, 0x70),
                (COLS_MEM, n_cols * 0xA0),
                (ROUTER, 0x68),
            ],
            stubs=stubs,
            check_x0=True,
            label=label,
        )
        cases += 1

    print(f"      PASS: End-to-End Native-Buffer Direct-C Cloth Chain ({cases} multi-substep REAL ARM64 cases) — 0-ULP bit-exact!")
    return cases


def test_wave_f_wrappers(h: Harness) -> int:
    print("[10/13] Testing 0x0318a350 / 0x030a3da0 / 0x030b20f0 (Wave F Bug #1 +0x20 vtable wrappers)...")
    OP   = HEAP_BASE + 0x100
    CTX  = HEAP_BASE + 0x200
    INST = HEAP_BASE + 0x300
    BUFS = HEAP_BASE + 0x400
    XFS  = HEAP_BASE + 0x500
    B0   = HEAP_BASE + 0x600
    B1   = HEAP_BASE + 0x800
    B2   = HEAP_BASE + 0xA00
    XF0  = HEAP_BASE + 0xC00
    XF1  = HEAP_BASE + 0xD00

    cases = 0
    for wrap_pc, target_pc, op_off, swap_args in [
        (0x0318A350, 0x0318A380, 0x48, False),
        (0x030A3DA0, 0x030A3DD0, 0x58, True),
        (0x030B20F0, 0x030B2120, 0x68, True),
    ]:
        for i0, bidx, i1 in [(0, 0, 0), (0, 2, 1), (1, 0, 1)]:
            op_b = bytearray(0x80)
            struct.pack_into("<ii", op_b, op_off, i0, i1)
            ctx_b = bytearray(0x40)
            struct.pack_into("<Q", ctx_b, 0x10, INST)
            inst_b = bytearray(0x40)
            struct.pack_into("<Q", inst_b, 0x20, BUFS)
            struct.pack_into("<Q", inst_b, 0x30, XFS)
            b0_b = bytearray(0x120)
            b1_b = bytearray(0x120)
            struct.pack_into("<i", b0_b, 0x110, bidx)
            struct.pack_into("<i", b1_b, 0x110, bidx)

            def make_target_stub(exp_t):
                def _st(side, addr, gx, sx, gs0, ss0, rd, wr, log):
                    log.append(("target", exp_t, gx(0), gx(1), gx(2)))
                return _st

            h.run_both(
                pc=wrap_pc,
                x_in={0: OP, 1: CTX},
                s_in={},
                mem_init={
                    OP: bytes(op_b), CTX: bytes(ctx_b), INST: bytes(inst_b),
                    BUFS: struct.pack("<3Q", B0, B1, B2),
                    XFS:  struct.pack("<2Q", XF0, XF1),
                    B0: bytes(b0_b), B1: bytes(b1_b),
                },
                check_ranges=[],
                stubs={target_pc: make_target_stub(target_pc)},
                label=f"wrap_{wrap_pc:#x}_i{i0}_b{bidx}_x{i1}",
            )
            cases += 1
    print(f"      PASS: Wave F Bug #1 wrappers ({cases} cases across all 3 operators) — 100% bit-exact!")
    return cases


def test_0305cf70(h: Harness) -> int:
    print("[11/13] Testing 0x0305cf70 (hclClothInstance pre-op + inlined 0x0305d310)...")
    ms_key_va = struct.unpack_from("<Q", h.main_img_clean, 0x0432A848 - MAIN_BASE)[0]

    INST   = HEAP_BASE + 0x0100
    CTX    = HEAP_BASE + 0x0300
    WORLD  = HEAP_BASE + 0x0400
    CD     = HEAP_BASE + 0x0600
    STATES = HEAP_BASE + 0x0700
    ST0    = HEAP_BASE + 0x0800
    OPS    = HEAP_BASE + 0x0900
    OP0    = HEAP_BASE + 0x0A00
    OP1    = HEAP_BASE + 0x0A80
    VT_OP0 = HEAP_BASE + 0x0B00
    VT_OP1 = HEAP_BASE + 0x0B80
    BUFS   = HEAP_BASE + 0x0C00
    BUF0   = HEAP_BASE + 0x0D00
    BUF1   = HEAP_BASE + 0x0F00
    VT_BUF = HEAP_BASE + 0x1100
    XFS    = HEAP_BASE + 0x1200
    XF0    = HEAP_BASE + 0x1280
    VT_XF  = HEAP_BASE + 0x1300
    BENT   = HEAP_BASE + 0x1400
    XENT   = HEAP_BASE + 0x1500
    OIDX   = HEAP_BASE + 0x1600
    OV_ARR = HEAP_BASE + 0x1700
    OV_OBJ = HEAP_BASE + 0x1780
    OV_EX  = HEAP_BASE + 0x1800
    OV_REP = HEAP_BASE + 0x1880
    OV_B   = HEAP_BASE + 0x1900

    STUB_BL28 = STUB_BASE + 0x600
    STUB_BL30 = STUB_BASE + 0x610
    STUB_XL20 = STUB_BASE + 0x620
    STUB_OP20 = STUB_BASE + 0x630
    STUB_OP48 = STUB_BASE + 0x640
    STUB_OP50 = STUB_BASE + 0x650
    STUB_OP58 = STUB_BASE + 0x660

    cases = 0
    for name, use_ov, lock_en, has_scr, cd90, shadow_diff, zero_mask, use_noop_op, mon_on in [
        ("basic_no_scr",      False, 1, False, 0, False, 0,    True,  False),
        ("shadow_all_zero",   False, 1, False, 0, True,  0x1F, True,  False),
        ("shadow_partial",    False, 0, False, 0, True,  0x0A, True,  False),
        ("with_scr_noop_ops", False, 1, True,  0, True,  0x15, True,  False),
        ("with_scr_real_ops", False, 1, True,  0, False, 0,    False, False),
        ("with_override_scr", True,  1, True,  1, True,  0x1F, False, True),
    ]:
        inst_b = bytearray(0x180)
        struct.pack_into("<Q", inst_b, 0x18, CD)
        struct.pack_into("<Q", inst_b, 0x20, BUFS)
        struct.pack_into("<Q", inst_b, 0x30, XFS)
        struct.pack_into("<i", inst_b, 0x134, 0)
        if use_ov:
            struct.pack_into("<Q", inst_b, 0x88, OV_ARR)
            struct.pack_into("<i", inst_b, 0x90, 1)

        ctx_b = bytearray(0x40)
        struct.pack_into("<Q", ctx_b, 0x08, WORLD)
        struct.pack_into("<Q", ctx_b, 0x10, INST)
        struct.pack_into("<Q", ctx_b, 0x18, 0x06500000)
        ctx_b[0x20] = lock_en
        struct.pack_into("<I", ctx_b, 0x24, 0x12345678)

        w_b = bytearray(0x120)
        struct.pack_into("<i", w_b, 0xE8, 2 if has_scr else 0)

        cd_b = bytearray(0xA0)
        struct.pack_into("<Q", cd_b, 0x50, OPS)
        struct.pack_into("<Q", cd_b, 0x60, STATES)
        cd_b[0x90] = cd90

        st_b = bytearray(0x60)
        struct.pack_into("<Q", st_b, 0x20, OIDX)
        struct.pack_into("<i", st_b, 0x28, 2)
        struct.pack_into("<Q", st_b, 0x30, BENT)
        struct.pack_into("<i", st_b, 0x38, 1)
        struct.pack_into("<Q", st_b, 0x40, XENT)
        struct.pack_into("<i", st_b, 0x48, 1)

        vt0 = bytearray(0x68)
        vt1 = bytearray(0x68)
        # OP0 uses fast-pathed real Havok no-op vfuncs (0x0311c790 / 0x0311c7b0 / 0x0311c7c0 / 0x0311c7d0)
        struct.pack_into("<Q", vt0, 0x20, 0x0311C790)
        struct.pack_into("<Q", vt0, 0x48, 0x03120E40 if use_noop_op else 0x0311C7B0)
        struct.pack_into("<Q", vt0, 0x50, 0x0311C7C0)
        struct.pack_into("<Q", vt0, 0x58, 0x0311C7D0)
        # OP1 uses either no-ops or custom stubs
        struct.pack_into("<Q", vt1, 0x20, 0x0311C790 if use_noop_op else STUB_OP20)
        struct.pack_into("<Q", vt1, 0x48, 0x0311C7B0 if use_noop_op else STUB_OP48)
        struct.pack_into("<Q", vt1, 0x50, 0x0311C7C0 if use_noop_op else STUB_OP50)
        struct.pack_into("<Q", vt1, 0x58, 0x0311C7D0 if use_noop_op else STUB_OP58)

        vt_b = bytearray(0x48)
        struct.pack_into("<Q", vt_b, 0x28, STUB_BL28)
        struct.pack_into("<Q", vt_b, 0x30, STUB_BL30)

        vt_x = bytearray(0x40)
        struct.pack_into("<Q", vt_x, 0x20, STUB_XL20)

        buf0_b = bytearray(0x120)
        buf1_b = bytearray(0x120)
        struct.pack_into("<Q", buf0_b, 0x00, VT_BUF)
        struct.pack_into("<Q", buf1_b, 0x00, VT_BUF)
        for off in range(0x18, 0x110, 4):
            struct.pack_into("<I", buf0_b, off, 0xA0000000 | off)
            struct.pack_into("<I", buf1_b, off, 0xB0000000 | off)
        for bit, off in enumerate([0x38, 0x20, 0x48, 0x60, 0x78]):
            struct.pack_into("<I", buf1_b, off, 0 if (zero_mask & (1 << bit)) else 7)

        bent_b = struct.pack("<iiii", 0, 1, 2, 1 if shadow_diff else 0)
        xent_b = struct.pack("<ii6I", 0, 0, 1, 2, 3, 4, 5, 6)

        ov_arr_b = struct.pack("<iIQ", 0, 0, OV_OBJ)
        ov_obj_b = bytearray(0x28)
        struct.pack_into("<Q", ov_obj_b, 0x18, OV_EX)
        ov_ex_b = bytearray(0x40)
        struct.pack_into("<Q", ov_ex_b, 0x18, OV_REP)
        struct.pack_into("<Q", ov_ex_b, 0x28, OV_B)
        struct.pack_into("<i", ov_ex_b, 0x30, 1)
        ov_rep_b = struct.pack("<ii", 0, 1) # skip op0, run op1

        ms_ptr = HEAP_BASE + 0x2000 if mon_on else 0

        def s_tls(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            sx(0, ms_ptr)
        def s_mon(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("mon", addr, gx(0), gx(1)))
        def s_mon1(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("mon1", addr, gx(0)))
        def s_bl28(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("bl28", gx(0), gx(1)))
            sx(0, gx(1) + 0x40)
        def s_bl30(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("bl30", gx(0), gx(1)))
        def s_xl20(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("xl20", gx(0), gx(1)))
        def s_op20(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("op20", gx(0), gx(1)))
        def s_op48(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("op48", gx(0), gx(1), gx(2), gx(3)))
            sx(0, 0x80)
        def s_op50(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("op50", gx(0), gx(1)))
            sx(0, 0x100)
        def s_op58(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("op58", gx(0), gx(1), gx(2)))

        h.run_both(
            pc=0x0305CF70,
            x_in={0: INST, 1: CTX},
            s_in={},
            mem_init={
                ms_key_va: struct.pack("<H", 7),
                INST: bytes(inst_b), CTX: bytes(ctx_b), WORLD: bytes(w_b),
                CD: bytes(cd_b), STATES: struct.pack("<Q", ST0), ST0: bytes(st_b),
                OPS: struct.pack("<2Q", OP0, OP1),
                OP0: struct.pack("<Q", VT_OP0), OP1: struct.pack("<Q", VT_OP1),
                VT_OP0: bytes(vt0), VT_OP1: bytes(vt1),
                BUFS: struct.pack("<2Q", BUF0, BUF1),
                BUF0: bytes(buf0_b), BUF1: bytes(buf1_b), VT_BUF: bytes(vt_b),
                XFS: struct.pack("<Q", XF0), XF0: struct.pack("<Q", VT_XF), VT_XF: bytes(vt_x),
                BENT: bent_b, XENT: xent_b, OIDX: struct.pack("<ii", 0, 1),
                OV_ARR: ov_arr_b, OV_OBJ: bytes(ov_obj_b), OV_EX: bytes(ov_ex_b),
                OV_REP: ov_rep_b, OV_B: bent_b,
            },
            check_ranges=[(CTX, 0x40), (BUF0, 0x120), (BUF1, 0x120)],
            stubs={
                0x02F86E40: s_tls,
                0x02FB7D70: s_mon, 0x02FB7DE0: s_mon, 0x02FB8100: s_mon, 0x02FB8130: s_mon1,
                STUB_BL28: s_bl28, STUB_BL30: s_bl30, STUB_XL20: s_xl20,
                STUB_OP20: s_op20, STUB_OP48: s_op48, STUB_OP50: s_op50, STUB_OP58: s_op58,
            },
            label=f"0305cf70/{name}",
        )
        cases += 1
    print(f"      PASS: 0x0305cf70 ({cases} cases incl. shadow copy, scratch 0x0305d310, override, monitor) — 100% bit-exact!")
    return cases


def test_0305d5e0(h: Harness) -> int:
    print("[12/13] Testing 0x0305d5e0 (hclClothInstance post-op + inlined 0x030971d0)...")
    ms_key_va = struct.unpack_from("<Q", h.main_img_clean, 0x0432A848 - MAIN_BASE)[0]

    INST   = HEAP_BASE + 0x0100
    CTX    = HEAP_BASE + 0x0300
    WORLD  = HEAP_BASE + 0x0400
    CD     = HEAP_BASE + 0x0600
    STATES = HEAP_BASE + 0x0700
    ST0    = HEAP_BASE + 0x0800
    BUFS   = HEAP_BASE + 0x0900
    BUF0   = HEAP_BASE + 0x0A00
    BUF1   = HEAP_BASE + 0x0C00
    VT_BUF = HEAP_BASE + 0x0E00
    XFS    = HEAP_BASE + 0x0F00
    XF0    = HEAP_BASE + 0x0F80
    VT_XF  = HEAP_BASE + 0x1000
    BENT   = HEAP_BASE + 0x1100
    XENT   = HEAP_BASE + 0x1200
    SCR_A  = HEAP_BASE + 0x1300
    USED_A = HEAP_BASE + 0x1340

    STUB_BU38 = STUB_BASE + 0x670
    STUB_XU28 = STUB_BASE + 0x680

    cases = 0
    for name, lock_en, shadow_diff, match_mask, has_scr, mon_on in [
        ("basic_no_scr",     1, False, 0,    False, False),
        ("shadow_all_match", 1, True,  0x1F, True,  False),
        ("shadow_partial",   0, True,  0x0B, True,  True),
        ("scr_not_found",    1, True,  0x00, True,  False),
    ]:
        inst_b = bytearray(0x180)
        struct.pack_into("<Q", inst_b, 0x18, CD)
        struct.pack_into("<Q", inst_b, 0x20, BUFS)
        struct.pack_into("<Q", inst_b, 0x30, XFS)
        struct.pack_into("<i", inst_b, 0x134, 0)

        scr_val = 0x06500100 if name != "scr_not_found" else 0x06599999
        ctx_b = bytearray(0x40)
        struct.pack_into("<Q", ctx_b, 0x08, WORLD)
        struct.pack_into("<Q", ctx_b, 0x10, INST)
        struct.pack_into("<Q", ctx_b, 0x18, scr_val)
        ctx_b[0x20] = lock_en
        struct.pack_into("<I", ctx_b, 0x24, 0x00C0FFEE)

        w_b = bytearray(0x140)
        struct.pack_into("<Q", w_b, 0xE0, SCR_A)
        struct.pack_into("<i", w_b, 0xE8, 3 if has_scr else 0)
        struct.pack_into("<Q", w_b, 0xF0, USED_A)

        cd_b = bytearray(0x80)
        struct.pack_into("<Q", cd_b, 0x60, STATES)

        st_b = bytearray(0x60)
        struct.pack_into("<Q", st_b, 0x30, BENT)
        struct.pack_into("<i", st_b, 0x38, 1)
        struct.pack_into("<Q", st_b, 0x40, XENT)
        struct.pack_into("<i", st_b, 0x48, 1)

        vt_b = bytearray(0x48)
        struct.pack_into("<Q", vt_b, 0x38, STUB_BU38)
        vt_x = bytearray(0x40)
        struct.pack_into("<Q", vt_x, 0x28, STUB_XU28)

        buf0_b = bytearray(0x120)
        buf1_b = bytearray(0x120)
        struct.pack_into("<Q", buf0_b, 0x00, VT_BUF)
        struct.pack_into("<Q", buf1_b, 0x00, VT_BUF)
        struct.pack_into("<i", buf0_b, 0x110, 99)
        for bit, (p_off, c_off) in enumerate([(0x30, 0x38), (0x18, 0x20), (0x40, 0x48), (0x58, 0x60), (0x70, 0x78)]):
            struct.pack_into("<Q", buf0_b, p_off, 0x11110000 + p_off)
            struct.pack_into("<Q", buf1_b, p_off, (0x11110000 + p_off) if (match_mask & (1 << bit)) else (0x22220000 + p_off))
            struct.pack_into("<I", buf1_b, c_off, 55)

        ms_ptr = HEAP_BASE + 0x2000 if mon_on else 0

        def s_tls(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            sx(0, ms_ptr)
        def s_mon(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("mon", addr, gx(0), gx(1)))
        def s_mtx(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("mtx", addr, gx(0)))
        def s_bu38(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("bu38", gx(0)))
        def s_xu28(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("xu28", gx(0)))

        h.run_both(
            pc=0x0305D5E0,
            x_in={0: INST, 1: CTX},
            s_in={},
            mem_init={
                ms_key_va: struct.pack("<H", 7),
                INST: bytes(inst_b), CTX: bytes(ctx_b), WORLD: bytes(w_b),
                CD: bytes(cd_b), STATES: struct.pack("<Q", ST0), ST0: bytes(st_b),
                BUFS: struct.pack("<2Q", BUF0, BUF1),
                BUF0: bytes(buf0_b), BUF1: bytes(buf1_b), VT_BUF: bytes(vt_b),
                XFS: struct.pack("<Q", XF0), XF0: struct.pack("<Q", VT_XF), VT_XF: bytes(vt_x),
                BENT: struct.pack("<iiii", 0, 0, 0, 1 if shadow_diff else 0),
                XENT: struct.pack("<8I", 0, 0, 0, 0, 0, 0, 0, 0),
                SCR_A: struct.pack("<3Q", 0x06500000, 0x06500100, 0x06500200),
                USED_A: bytes([1, 1, 1, 0]),
            },
            check_ranges=[(INST, 0x180), (CTX, 0x40), (BUF0, 0x120), (BUF1, 0x120), (USED_A, 4)],
            stubs={
                0x02F86E40: s_tls,
                0x02FB7D70: s_mon, 0x02FB7DE0: s_mon,
                0x0320E990: s_mtx, 0x0320E9D0: s_mtx,
                STUB_BU38: s_bu38, STUB_XU28: s_xu28,
            },
            label=f"0305d5e0/{name}",
        )
        cases += 1
    print(f"      PASS: 0x0305d5e0 ({cases} cases incl. un-alias, unlock, scratch release 0x030971d0) — 100% bit-exact!")
    return cases


def test_0311f850(h: Harness) -> int:
    print("[13/13] Testing 0x0311f850 (hclSimulateOperator vertex normal recomputation)...")
    rng = random.Random(1713)
    ms_key_va = struct.unpack_from("<Q", h.main_img_clean, 0x0432A848 - MAIN_BASE)[0]

    SIM_DATA = HEAP_BASE + 0x0100
    SETUP    = HEAP_BASE + 0x0300
    POS_BUF  = HEAP_BASE + 0x0600
    NORM_BUF = HEAP_BASE + 0x1000
    IDX_BUF  = HEAP_BASE + 0x1A00
    FLIPS    = HEAP_BASE + 0x2000

    cases = 0
    for n_verts, n_tris, flip_pat, degen, mon_on in [
        (0,  0,  0x00, False, False),
        (3,  1,  0x00, False, False),
        (3,  1,  0x80, False, False),
        (6,  7,  0xAA, False, False),
        (8,  8,  0xFF, False, False),
        (9,  9,  0x55, False, True),
        (15, 16, 0xC3, False, False),
        (17, 17, 0x96, False, False),
        (20, 25, 0x3C, False, False),
        (12, 10, 0xF0, True,  False),
    ]:
        sim_b = bytearray(0x60)
        struct.pack_into("<Q", sim_b, 0x18, SETUP)
        struct.pack_into("<Q", sim_b, 0x20, POS_BUF)
        struct.pack_into("<Q", sim_b, 0x40, NORM_BUF)

        setup_b = bytearray(0x180)
        struct.pack_into("<i", setup_b, 0x48, n_verts)
        struct.pack_into("<Q", setup_b, 0x160, IDX_BUF)
        struct.pack_into("<i", setup_b, 0x168, n_tris * 3)
        struct.pack_into("<Q", setup_b, 0x170, FLIPS)

        pos_b = bytearray(max(1, n_verts) * 16)
        for v in range(n_verts):
            if degen and v < 3:
                px, py, pz, pw = 1.0, 2.0, 3.0, 1.0
            else:
                px, py, pz, pw = (f32(rng.uniform(-5, 5)) for _ in range(4))
            struct.pack_into("<4f", pos_b, v * 16, px, py, pz, pw)

        norm_b = bytes([0xCC] * (max(1, n_verts) * 16))
        idx_b = bytearray(max(1, n_tris) * 6)
        for t in range(n_tris):
            if degen and t == 0:
                a, b, c_i = 0, 1, 2
            else:
                a = t % n_verts
                b = (t * 3 + 1) % n_verts
                c_i = (t * 5 + 2) % n_verts
            struct.pack_into("<3H", idx_b, t * 6, a, b, c_i)

        flips_b = bytes([(flip_pat ^ (i * 0x1D)) & 0xFF for i in range(max(1, (n_tris + 7) // 8 + 1))])
        ms_ptr = HEAP_BASE + 0x2800 if mon_on else 0

        def s_tls(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            sx(0, ms_ptr)
        def s_mon(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("mon", addr, gx(0), gx(1)))
        def s_memset(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            dst, val, cnt = gx(0), gx(1) & 0xFF, gx(2)
            if cnt:
                wr(dst, bytes([val]) * cnt)
            sx(0, dst)

        h.run_both(
            pc=0x0311F850,
            x_in={0: 0, 1: SIM_DATA},
            s_in={},
            mem_init={
                ms_key_va: struct.pack("<H", 7),
                SIM_DATA: bytes(sim_b), SETUP: bytes(setup_b),
                POS_BUF: bytes(pos_b), NORM_BUF: norm_b,
                IDX_BUF: bytes(idx_b), FLIPS: flips_b,
            },
            check_ranges=[(NORM_BUF, max(1, n_verts) * 16)],
            stubs={0x02F86E40: s_tls, 0x02FB7D70: s_mon, 0x02FB7DE0: s_mon, 0x0320E440: s_memset},
            label=f"0311f850/v{n_verts}_t{n_tris}_f{flip_pat:02x}",
        )
        cases += 1
    print(f"      PASS: 0x0311f850 ({cases} cases across batch-8/rem, flips, degenerate, .w lane) — 0-ULP bit-exact!")
    return cases


def test_wave_t_cloth_lod_sync(tmpdir: Path) -> int:
    """Wave T Fix 1: Verify Core-1 -> Core-2 cloth_lod synchronization across T17HclBatch fan-out."""
    print("[14/14] Testing Wave T Fix 1 (Core-1/Core-2 cloth_lod sync in T17HclBatch fan-out)...")
    t17_wrap = f"""
#include "rt.h"
#undef ACNH_HOT
#define ACNH_HOT
#include "{ROOT / 'runtime' / 'hle' / 'game_hot_hle_t17_cloth.c'}"
"""
    harness_src = r"""
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"
#include "game_hot_hle_t17_cloth.h"

extern void hle_game_03097330_ex(Cpu *c, uint32_t alt_hcl_ctx);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

static uint32_t g_lod_by_core[4] = { 0u, 0u, 0u, 0u };
static uint32_t g_cur_core = 1u;
static uint32_t g_seen_lod[2] = { 0xffffffffu, 0xffffffffu };
static uint32_t g_seen_core[2] = { 0xffffffffu, 0xffffffffu };
static uint32_t g_op_calls = 0u;

uint64_t wiiu_time_ns(void) { return 0ull; }
void hle_override(uint64_t a, void (*fn)(Cpu *), const char *name) { (void)a; (void)fn; (void)name; }
void hle_nn_os_lock_mutex(Cpu *c) { (void)c; }
void hle_nn_os_unlock_mutex(Cpu *c) { (void)c; }
uint32_t rt_current_core(const Cpu *c) { (void)c; return g_cur_core; }

uint32_t acnh_perf_get_cloth_lod(uint32_t core_idx) { return g_lod_by_core[core_idx & 3u]; }
void acnh_perf_set_cloth_lod(uint32_t core_idx, uint32_t lod) { g_lod_by_core[core_idx & 3u] = lod; }

// Stubs for other non-standalone direct-call targets in t17_cloth.c
void hle_game_02fb7d70(Cpu *c) { (void)c; }
void hle_game_02fb7de0(Cpu *c) { (void)c; }
void hle_game_030a3dd0(Cpu *c) { (void)c; }
void hle_game_030b2120(Cpu *c) { (void)c; }
void hle_game_0311cc80(Cpu *c) { (void)c; }
void hle_game_03124910_nb(Cpu *c, ClothNativeBuf *nb) { (void)c; (void)nb; }
void hle_game_031877e0_nb(Cpu *c, ClothNativeBuf *nb) { (void)c; (void)nb; }
void hle_game_0318a380(Cpu *c) { (void)c; }

void rt_dispatch(Cpu *c) {
    if (c->pc == 0x03190000ull) {
        if (g_op_calls < 2u) {
            g_seen_core[g_op_calls] = g_cur_core;
            g_seen_lod[g_op_calls]  = acnh_perf_get_cloth_lod(g_cur_core);
        }
        g_op_calls++;
    }
}

uint32_t t12_amc_can_fanout_cloth(const Cpu *c) { (void)c; return 1u; }
uint32_t t12_amc_try_fanout_cloth_insts(
    Cpu *c,
    uint32_t count,
    void (*fn)(Cpu *c, uint32_t idx, void *user),
    void *user) {
    // Run idx 0 on Core 1 and idx 1 on Core 2!
    if (count >= 1u) {
        g_cur_core = 1u;
        fn(c, 0u, user);
    }
    if (count >= 2u) {
        g_cur_core = 2u;
        fn(c, 1u, user);
        g_cur_core = 1u;
    }
    return 1u;
}

int test_run_lod_sync(uint8_t *mem, uint32_t world, uint32_t arg1, uint32_t alt_ctx,
                      uint32_t inst_arr, uint32_t c1_lod, uint32_t c2_stale_lod,
                      uint32_t *out_c1_seen, uint32_t *out_c2_seen,
                      uint32_t *out_c1_after, uint32_t *out_c2_after) {
    g_guest_base = mem;
    g_lod_by_core[1] = c1_lod;
    g_lod_by_core[2] = c2_stale_lod;
    g_cur_core = 1u;
    g_op_calls = 0u;
    g_seen_lod[0] = g_seen_lod[1] = 0xffffffffu;
    g_seen_core[0] = g_seen_core[1] = 0xffffffffu;

    Cpu c;
    memset(&c, 0, sizeof c);
    c.mem  = mem;
    c.sp   = 0x06318000ull;
    c.x[0] = (uint64_t)world;
    c.x[1] = (uint64_t)arg1;
    c.x[2] = (uint64_t)inst_arr;
    float dt = 1.0f / 30.0f;
    le_stf32(c.v[0].b, dt);

    hle_game_03097330_ex(&c, alt_ctx);

    *out_c1_seen  = g_seen_lod[0];
    *out_c2_seen  = g_seen_lod[1];
    *out_c1_after = g_lod_by_core[1];
    *out_c2_after = g_lod_by_core[2];
    return (g_op_calls == 2u && g_seen_core[0] == 1u && g_seen_core[1] == 2u) ? 1 : 0;
}
"""
    wc = tmpdir / "t17_wave_t_wrap.c"
    wc.write_text(t17_wrap)
    hc = tmpdir / "t17_wave_t_harness.c"
    hc.write_text(harness_src)
    so = tmpdir / "libt17_wave_t.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(wc), str(hc), "-lm", "-o", str(so),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"Wave T t17 host compile failed:\n{res.stdout}\n{res.stderr}")
    tlib = ctypes.CDLL(str(so))
    u32p = ctypes.POINTER(ctypes.c_uint32)
    tlib.test_run_lod_sync.argtypes = [
        ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32,
        ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32,
        u32p, u32p, u32p, u32p,
    ]
    tlib.test_run_lod_sync.restype = ctypes.c_int

    mem = (ctypes.c_uint8 * ARENA_SIZE)()
    mem_ptr = ctypes.addressof(mem)

    def wr8(va, v):  mem[va] = v & 0xFF
    def wr32(va, v): struct.pack_into("<I", mem, va, v & 0xFFFFFFFF)
    def wr64(va, v): struct.pack_into("<Q", mem, va, v & 0xFFFFFFFFFFFFFFFF)

    base     = HEAP_BASE + 0x10000
    world    = base + 0x0000
    arg1_ctx = base + 0x0400
    alt_ctx  = base + 0x0500
    inst_arr = base + 0x0600
    arr_ptr  = base + 0x0620
    inst0    = base + 0x0800
    inst1    = base + 0x0A00
    cd       = base + 0x0C00
    states_a = base + 0x0D00
    state0   = base + 0x0D40
    op_idx_a = base + 0x0DC0
    ops_arr  = base + 0x0E00
    op_obj   = base + 0x0E40
    op_vtbl  = base + 0x0E80

    # Minimal valid hclWorld + 2 disjoint hclClothInstances each with 1 operator (0x03190000)
    wr64(world + 0xc0, 0)
    wr64(world + 0xc8, 0)
    wr32(world + 0x58, 0)
    wr8(world + 0x120, 0)

    wr64(inst_arr + 0x00, arr_ptr)
    wr32(inst_arr + 0x08, 2)
    wr64(arr_ptr + 0x00, inst0)
    wr64(arr_ptr + 0x08, inst1)

    for inst in (inst0, inst1):
        wr8(inst + 0x130, 1)    # enabled
        wr32(inst + 0x134, 0)   # state_idx = 0
        wr64(inst + 0x18, cd)   # cloth_data
        wr32(inst + 0x28, 0)    # 0 buffers (trivially disjoint)
        wr32(inst + 0x38, 0)    # 0 transform sets

    wr64(cd + 0x50, ops_arr)
    wr64(cd + 0x60, states_a)
    wr64(states_a + 0x00, state0)
    wr64(state0 + 0x20, op_idx_a)
    wr32(state0 + 0x28, 1)      # num_ops = 1
    wr32(op_idx_a + 0x00, 0)
    wr64(ops_arr + 0x00, op_obj)
    wr64(op_obj + 0x00, op_vtbl)
    wr64(op_vtbl + 0x28, 0x03190000)

    cases = 0
    for c1_lod, c2_stale in [(0, 2), (1, 0), (1, 2), (0, 1), (2, 0), (2, 2)]:
        c1_seen, c2_seen, c1_after, c2_after = (
            ctypes.c_uint32(), ctypes.c_uint32(), ctypes.c_uint32(), ctypes.c_uint32()
        )
        ok = tlib.test_run_lod_sync(
            mem_ptr, world, arg1_ctx, alt_ctx, inst_arr, c1_lod, c2_stale,
            ctypes.byref(c1_seen), ctypes.byref(c2_seen),
            ctypes.byref(c1_after), ctypes.byref(c2_after),
        )
        assert ok == 1, f"Fan-out did not run on both cores for ({c1_lod}, {c2_stale})"
        assert c1_seen.value == c1_lod, f"Core 1 saw LOD {c1_seen.value}, expected {c1_lod}"
        assert c2_seen.value == c1_lod, (
            f"Core 2 saw stale LOD {c2_seen.value}, expected Core-1 LOD {c1_lod} (stale was {c2_stale})"
        )
        assert c1_after.value == c1_lod, f"Core 1 LOD mutated to {c1_after.value}"
        assert c2_after.value == c2_stale, (
            f"Core 2 LOD not restored: got {c2_after.value}, expected {c2_stale}"
        )
        cases += 1

    print(f"      PASS: Wave T Fix 1 ({cases} C1/C2 cloth_lod sync + restore combinations) — 100% exact!")
    return cases


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    if not main_nso.exists():
        print(f"ERROR: main NSO not found at {DEFAULT_MAIN_NSO} or {FALLBACK_MAIN_NSO}")
        sys.exit(1)

    with tempfile.TemporaryDirectory() as tmp:
        lib = compile_host_lib(Path(tmp))
        h = Harness(main_nso, lib)

        total = 0
        total += test_03139f40(h)
        total += test_030c35e0(h)
        total += test_0311eda0(h)
        total += test_03097330(h)
        total += test_01c8e620(h)
        total += test_02f449b0(h)
        total += test_02f49150(h)

        print("[8/13] Checking registration table entries...")
        n = lib.test_t17_count()
        pcs = [lib.test_t17_pc(i) for i in range(n)]
        expected = {
            0x03139F40, 0x0311EDA0, 0x030C35E0, 0x03097330,
            0x0318A350, 0x030A3DA0, 0x030B20F0,
            0x0305CF70, 0x0305D5E0, 0x0311F850,
            0x01C8E620, 0x02F449B0, 0x02F49150,
        }
        assert expected.issubset(set(pcs)), f"Missing entries: {[hex(x) for x in expected - set(pcs)]}"
        print(f"      PASS: {n} entries registered: {', '.join(f'{x:#010x}' for x in pcs)}")

        total += test_cloth_native_chain(main_nso, Path(tmp))
        total += test_wave_f_wrappers(h)
        total += test_0305cf70(h)
        total += test_0305d5e0(h)
        total += test_0311f850(h)
        total += test_wave_t_cloth_lod_sync(Path(tmp))
        print(f"\nALL TIER-17 CLOTH, PHIVE IK, SENSOR & WAVE-F/WAVE-T TESTS PASSED ({total} CASES, 100% 0-ULP BIT-EXACT)!")


if __name__ == "__main__":
    main()
