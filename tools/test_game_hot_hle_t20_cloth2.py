#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  - runtime/hle/game_hot_hle_t20_cloth2.c:
      1. 0x0311ed90: hclSimulateOperator::operate thunk (b 0x0311eda0)
      2. 0x02f86e40: Havok TLS getter (direct guest TLS read)
      3. 0x03124910: hclSimulateOperator::solve (inlined 0x0311e6d0/e0, 0x03085de0, 0x03124e70)
      4. 0x031877e0: hclSimulateOperator::integrate (Verlet 4-wide + rem 0..3, LIFO, actions)
      5. 0x03126500: hclSimulateOperator capsule & tri/edge-sample collider (all modes & layers)
      6. 0x02f5fa00: PhiveCloth update wrapper (all flag paths, sp_mat init, calls)
      7. 0x02f61700: PhiveCloth bone transform output / aim / blend / twist / fmla leaf
      8. 0x02f49e80: Phive bone constraint driver cache leaf (inlined 0x02f4a330 & 0x02a3bbb0)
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

const GameHotHleEntry *game_hot_hle_t20_cloth2_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t20_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_t20_cloth2_entries(&n);
    return n;
}

uint32_t test_t20_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t20_cloth2_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t20_cloth2_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t20_cloth2_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t20_cloth2.c"),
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
    lib.test_t20_count.restype = ctypes.c_uint32
    lib.test_t20_pc.argtypes = [ctypes.c_uint32]
    lib.test_t20_pc.restype = ctypes.c_uint32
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


def f32_bits(v: float) -> int:
    return struct.unpack("<I", struct.pack("<f", v))[0]


def quat_norm(q):
    n = math.sqrt(sum(v * v for v in q))
    return [f32(v / n) for v in q]


def rand_quat(rng: random.Random):
    while True:
        q = [rng.uniform(-1.0, 1.0) for _ in range(4)]
        if sum(v * v for v in q) > 0.05:
            return quat_norm(q)


def quat_to_rot33(q):
    qx, qy, qz, qw = q
    return [
        [1 - 2*(qy*qy + qz*qz), 2*(qx*qy + qz*qw), 2*(qx*qz - qy*qw)],
        [2*(qx*qy - qz*qw), 1 - 2*(qx*qx + qz*qz), 2*(qy*qz + qx*qw)],
        [2*(qx*qz + qy*qw), 2*(qy*qz - qx*qw), 1 - 2*(qx*qx + qy*qy)],
    ]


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

    def run_both(
        self,
        pc: int,
        x_in: dict[int, int],
        s_in: dict[int, float],
        mem_init: dict[int, bytes],
        check_ranges: list[tuple[int, int]],
        stubs: dict[int, callable] = None,
        uc_only_stubs: dict[int, callable] = None,
        check_x0: bool = False,
        tpidrro: int = 0,
        label: str = "",
    ):
        stubs = stubs or {}
        uc_only_stubs = uc_only_stubs or {}
        all_uc_stubs = dict(stubs)
        all_uc_stubs.update(uc_only_stubs)
        heap_writes = [(addr, data) for addr, data in mem_init.items()]

        max_heap = HEAP_BASE + 0x20000
        for a, d in heap_writes:
            if a >= HEAP_BASE:
                max_heap = max(max_heap, a + len(d))
        for a, sz in check_ranges:
            if a >= HEAP_BASE:
                max_heap = max(max_heap, a + sz)
        zero_len = min(HEAP_SIZE, ((max_heap - HEAP_BASE) + 0xFFF) & ~0xFFF)
        zero_buf = b"\x00" * zero_len

        # ---- 1. Unicorn ARM64 ----
        self.mu.mem_write(HEAP_BASE, zero_buf)
        self.mu.mem_write(STACK_BASE, b"\x00" * STACK_SIZE)
        for addr, data in heap_writes:
            self.mu.mem_write(addr, data)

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
        uc_hooks = []
        if all_uc_stubs:
            def make_cb(fn):
                def _cb(mu, address, size, user_data):
                    fn("uc", address, uc_get_x, uc_set_x, uc_get_s0, uc_set_s0, uc_rd, uc_wr, uc_log)
                return _cb

            for saddr, sfn in all_uc_stubs.items():
                saved_stub_bytes[saddr] = bytes(self.mu.mem_read(saddr, 4))
                self.mu.mem_write(saddr, ARM64_RET_INSN)
                self.mu.ctl_remove_cache(saddr, saddr + 4)
                h = self.mu.hook_add(UC_HOOK_CODE, make_cb(sfn), begin=saddr, end=saddr)
                uc_hooks.append(h)

        sp_init = STACK_BASE + STACK_SIZE - 0x400
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)
        for i in range(9):
            self.mu.reg_write(UC_XREGS[i], x_in.get(i, 0))
        for i, r in enumerate(UC_CALLEE_SAVED):
            self.mu.reg_write(r, 0x11110000 + i if r != UC_ARM64_REG_X30 else RET_LR)
        for i, r in enumerate(UC_V_CALLEE):
            self.mu.reg_write(r, 0x22220000 + i)
        self.mu.reg_write(UC_ARM64_REG_Q0, 0)
        qregs = [UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2, UC_ARM64_REG_Q3]
        for reg_idx, fval in s_in.items():
            self.mu.reg_write(qregs[reg_idx], f32_bits(fval))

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

        for addr, data in heap_writes:
            if MAIN_BASE <= addr < MAIN_BASE + self.main_img_size:
                off = addr - MAIN_BASE
                self.mu.mem_write(addr, self.main_img_clean[off:off + len(data)])

        # ---- 2. Host C HLE ----
        ctypes.memset(ctypes.addressof(self.arena) + HEAP_BASE, 0, zero_len)
        ctypes.memset(ctypes.addressof(self.arena) + STACK_BASE, 0, STACK_SIZE)
        for addr, data in heap_writes:
            ctypes.memmove(ctypes.addressof(self.arena) + addr, data, len(data))

        c_log = []
        cb_error = []

        def c_rd(addr: int, sz: int) -> bytes:
            return bytes(ctypes.string_at(ctypes.addressof(self.arena) + addr, sz))

        def c_wr(addr: int, data: bytes):
            ctypes.memmove(ctypes.addressof(self.arena) + addr, data, len(data))

        @GUEST_CALL_CB
        def c_guest_cb(cpu_ptr, target):
            c = cpu_ptr.contents
            if target not in stubs:
                cb_error.append(RuntimeError(f"Unstubbed C guest_call to {target:#x} in test {label}"))
                return
            fn = stubs[target]

            def c_get_x(i): return int(c.x[i])
            def c_set_x(i, v): c.x[i] = v & 0xFFFFFFFFFFFFFFFF
            def c_get_s0(): return struct.unpack("<f", bytes(c.v[0].b[:4]))[0]
            def c_set_s0(val):
                b = struct.pack("<f", val)
                for k in range(4):
                    c.v[0].b[k] = b[k]
                for k in range(4, 16):
                    c.v[0].b[k] = 0

            fn("c", target, c_get_x, c_set_x, c_get_s0, c_set_s0, c_rd, c_wr, c_log)

        self._cb_ref = c_guest_cb
        self.lib.test_set_guest_callback(c_guest_cb)

        cpu = Cpu()
        cpu.mem = ctypes.addressof(self.arena)
        cpu.sp = sp_init
        cpu.tpidrro = tpidrro
        for i in range(9):
            cpu.x[i] = x_in.get(i, 0)
        for i in range(11):
            cpu.x[19 + i] = 0x11110000 + i
        cpu.x[30] = RET_LR
        for i in range(8):
            b = struct.pack("<Q", 0x22220000 + i) + b"\x00" * 8
            for k in range(16):
                cpu.v[8 + i].b[k] = b[k]
        for reg_idx, fval in s_in.items():
            b = struct.pack("<f", fval)
            for k in range(4):
                cpu.v[reg_idx].b[k] = b[k]

        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"HLE {pc:#x} not registered"
        if cb_error:
            raise cb_error[0]

        c_x0 = int(cpu.x[0])
        c_mem = {rng: c_rd(rng[0], rng[1]) for rng in check_ranges}

        for addr, data in heap_writes:
            if MAIN_BASE <= addr < MAIN_BASE + self.main_img_size:
                off = addr - MAIN_BASE
                ctypes.memmove(ctypes.addressof(self.arena) + addr,
                               self.main_img_clean[off:off + len(data)], len(data))

        # ---- 3. Strict 0-ULP comparison ----
        assert cpu.sp == sp_init, f"[{label}] sp clobbered: {cpu.sp:#x} != {sp_init:#x}"
        for i in range(11):
            assert cpu.x[19 + i] == 0x11110000 + i, f"[{label}] x[{19+i}] clobbered"
        assert cpu.x[30] == RET_LR, f"[{label}] x[30] clobbered: {cpu.x[30]:#x}"
        for i in range(8):
            got = struct.unpack("<Q", bytes(cpu.v[8 + i].b[:8]))[0]
            assert got == 0x22220000 + i, f"[{label}] d[{8+i}] clobbered"

        if check_x0 and uc_x0 != c_x0:
            raise AssertionError(f"[{label}] x0 mismatch: uc={uc_x0:#x} vs c={c_x0:#x}")

        if uc_log != c_log:
            raise AssertionError(f"[{label}] call log mismatch:\n  uc={uc_log}\n  c ={c_log}")

        for rng in check_ranges:
            u_b, c_b = uc_mem[rng], c_mem[rng]
            if u_b != c_b:
                for off in range(0, len(u_b), 4):
                    if u_b[off:off+4] != c_b[off:off+4]:
                        u_u = struct.unpack_from("<I", u_b, off)[0]
                        c_u = struct.unpack_from("<I", c_b, off)[0]
                        u_f = struct.unpack_from("<f", u_b, off)[0]
                        c_f = struct.unpack_from("<f", c_b, off)[0]
                        raise AssertionError(
                            f"[{label}] RAM diff at {rng[0]+off:#x} (off +{off:#x}):\n"
                            f"  uc = {u_u:#010x} ({u_f!r})\n"
                            f"  c  = {c_u:#010x} ({c_f!r})"
                        )


# ============================================================================
# 1. Test 0x0311ed90 (thunk -> 0x0311eda0)
# ============================================================================

def test_0311ed90(h: Harness) -> int:
    rng = random.Random(2001)
    n = 0
    for i in range(10):
        vals = {k: rng.getrandbits(32) for k in range(6)}
        dt = f32(rng.uniform(0.001, 0.1))
        ret_v = rng.getrandbits(64)

        def stub_eda0(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("0311eda0", gx(0), gx(1), gx(2), gx(3), f32_bits(gs0())))
            sx(0, ret_v)

        h.run_both(
            0x0311ed90,
            x_in=vals,
            s_in={0: dt},
            mem_init={},
            check_ranges=[],
            stubs={0x0311eda0: stub_eda0},
            check_x0=True,
            label=f"0311ed90_case_{i}",
        )
        n += 1
    return n


# ============================================================================
# 2. Test 0x02f86e40 (Havok TLS getter)
# ============================================================================

def test_02f86e40(h: Harness) -> int:
    rng = random.Random(2002)
    n = 0
    tpidrro = HEAP_BASE + 0x1000
    tp_base = HEAP_BASE + 0x2000
    arr_base = HEAP_BASE + 0x3000

    for i in range(30):
        slot = rng.randint(0, 15)
        key = rng.randint(0, 511)
        upper = rng.choice([0, 0x12340000, 0xFFFF0000])
        w0 = upper | key
        expected_val = rng.getrandbits(64)

        mem = {
            0x04aa4094: struct.pack("<I", slot),
            tpidrro + 0x1F8: struct.pack("<Q", tp_base),
            tp_base + 0x80 + (slot << 3): struct.pack("<Q", arr_base),
            arr_base + (key << 3): struct.pack("<Q", expected_val),
        }

        def stub_get_tls(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            s = gx(0) & 0xFFFFFFFF
            tp = struct.unpack("<Q", rd(tpidrro + 0x1F8, 8))[0]
            val = struct.unpack("<Q", rd(tp + 0x80 + (s << 3), 8))[0]
            sx(0, val)

        h.run_both(
            0x02f86e40,
            x_in={0: w0},
            s_in={},
            mem_init=mem,
            check_ranges=[],
            uc_only_stubs={0x0320e5c0: stub_get_tls},
            check_x0=True,
            tpidrro=tpidrro,
            label=f"02f86e40_case_{i}",
        )
        n += 1
    return n


# ============================================================================
# 3. Test 0x03124910 (hclSimulateOperator::solve)
# ============================================================================

def test_03124910(h: Harness) -> int:
    rng = random.Random(2003)
    n = 0

    for i in range(25):
        op      = HEAP_BASE + 0x1000
        ctx     = HEAP_BASE + 0x1200
        inst    = HEAP_BASE + 0x1400
        sd      = HEAP_BASE + 0x1800
        cfg_obj = HEAP_BASE + 0x1C00
        map1    = HEAP_BASE + 0x1E00
        cfg_val = HEAP_BASE + 0x2000
        map2    = HEAP_BASE + 0x2100
        op_cfg  = HEAP_BASE + 0x2200
        cfg_arr = HEAP_BASE + 0x2400
        lst_arr = HEAP_BASE + 0x2800
        cs_arr  = HEAP_BASE + 0x2A00
        disp_o  = HEAP_BASE + 0x2C00
        fn_tbl  = HEAP_BASE + 0x2D00
        cs_objs = HEAP_BASE + 0x3000
        cs_vtbl = HEAP_BASE + 0x3400
        post_arr = HEAP_BASE + 0x3600
        post_objs = HEAP_BASE + 0x3700
        post_map = HEAP_BASE + 0x3A00
        t_obj   = HEAP_BASE + 0x3C00
        t_info  = HEAP_BASE + 0x3D00
        t_tmrs  = HEAP_BASE + 0x3E00
        t_sts   = HEAP_BASE + 0x3F00

        ms_val = 0 if (i % 3 == 0) else (HEAP_BASE + 0x4000)
        ms_key = 7 + (i % 5)
        w24_in = [0, 1, 2, 3][i % 4]
        e43    = i % 2
        sub_n  = [0, 1, 2][i % 3]
        s1_v   = 1.0 if (i % 2 == 0) else f32(rng.uniform(0.5, 1.5))
        s0_v   = 1.0 if ((i // 2) % 2 == 0) else f32(rng.uniform(0.5, 1.5))
        iters  = [0, 1, 2, 3][i % 4]
        dt     = f32(rng.uniform(0.005, 0.05))
        arg_w3 = rng.randint(0, 7)

        if i == 0:
            c_list = []
        else:
            c_list = [rng.choice([-1, 0, 1, 2]) for _ in range(rng.randint(1, 5))]

        cfg_idx = rng.randint(0, 2)
        op_id = 100 + i

        mem = {}
        mem[0x04aa4f90] = struct.pack("<H", ms_key)

        mem[op + 32] = struct.pack("<I", op_id)
        mem[op + 80] = struct.pack("<Q", cfg_arr)

        mem[inst + 24]  = struct.pack("<Q", sd)
        mem[inst + 320] = struct.pack("<I", w24_in)
        mem[inst + 324] = struct.pack("<f", s1_v)
        mem[inst + 328] = struct.pack("<f", s0_v)
        mem[inst + 624] = struct.pack("<Q", cfg_obj)
        mem[inst + 632] = struct.pack("<Q", disp_o)

        mem[cfg_obj + 136] = struct.pack("<Q", map1)
        mem[cfg_obj + 144] = struct.pack("<i", 2)
        mem[cfg_obj + 308] = struct.pack("<I", 42)
        mem[map1] = struct.pack("<IIQIIQ", 11, 0, 0, 42, 0, cfg_val)

        mem[cfg_val + 32] = struct.pack("<Q", map2)
        mem[cfg_val + 40] = struct.pack("<i", 2)
        mem[map2] = struct.pack("<IIQIIQ", 99, 0, 0, op_id, 0, op_cfg)

        mem[op_cfg + 24] = struct.pack("<Q", op)
        mem[op_cfg + 36] = struct.pack("<i", cfg_idx)
        mem[op_cfg + 40] = struct.pack("<i", sub_n)

        ent = cfg_arr + cfg_idx * 48
        mem[ent + 8]  = struct.pack("<Q", lst_arr)
        mem[ent + 16] = struct.pack("<i", len(c_list))
        mem[ent + 40] = struct.pack("<B", 1 if (i % 2 == 0) else 2)
        mem[ent + 41] = struct.pack("<B", iters)
        mem[ent + 43] = struct.pack("<B", e43)

        if c_list:
            mem[lst_arr] = struct.pack(f"<{len(c_list)}i", *c_list)

        mem[sd + 136] = struct.pack("<Q", cs_arr)
        for k in range(3):
            cs_va = cs_objs + k * 0x40
            mem[cs_arr + k * 8] = struct.pack("<Q", cs_va)
            mem[cs_va] = struct.pack("<Q", cs_vtbl)
        mem[cs_vtbl + 56] = struct.pack("<Q", STUB_BASE + 0x100)

        mem[disp_o + 24] = struct.pack("<Q", fn_tbl)
        for k in range(4):
            mem[fn_tbl + k * 8] = struct.pack("<Q", STUB_BASE + 0x200 + k * 0x10)

        do_post = 1 if (i % 2 == 1) else 0
        mem[inst + 617] = struct.pack("<B", do_post)
        if do_post:
            mem[sd + 152] = struct.pack("<Q", post_arr)
            mem[sd + 160] = struct.pack("<i", 2)
            p0 = post_objs
            p1 = post_objs + 0x40
            mem[post_arr] = struct.pack("<QQ", p0, p1)
            mem[p0 + 32] = struct.pack("<II", 55, 18)
            mem[p1 + 32] = struct.pack("<II", 77, 19)
            mem[inst + 512] = struct.pack("<Q", post_map)
            mem[inst + 520] = struct.pack("<i", 1)
            mem[post_map] = struct.pack("<IIQ", 77, 0, t_obj)

            ecnt = 6
            mem[t_obj + 40] = struct.pack("<Q", t_tmrs)
            mem[t_obj + 56] = struct.pack("<Q", t_sts)
            mem[t_obj + 72] = struct.pack("<Q", t_info)
            mem[t_info + 48] = struct.pack("<i", ecnt)
            mem[t_info + 56] = struct.pack("<ff", f32(0.05), f32(0.04))
            tmrs = [f32(rng.uniform(0.01, 0.06)) for _ in range(ecnt)]
            sts  = [0, 1, 2, 2, 3, 3]
            mem[t_tmrs] = struct.pack(f"<{ecnt}f", *tmrs)
            mem[t_sts]  = bytes(sts)

        def stub_tls(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("tls", gx(0) & 0xFFFF))
            sx(0, ms_val)

        def stub_mbegin(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("mbegin", gx(0), gx(1)))

        def stub_mend(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("mend", gx(0), gx(1)))

        def stub_col(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("03126070", gx(0), gx(1), gx(2), f32_bits(gs0())))

        def stub_solve(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("solve", gx(0), gx(1), gx(2) & 0xFFFFFFFF))

        def make_prep(k):
            def _s(side, addr, gx, sx, gs0, ss0, rd, wr, log):
                log.append((f"prep_{k}", gx(0), gx(1), gx(2) & 0xFFFFFFFF, gx(3) & 0xFFFFFFFF))
            return _s

        stubs = {
            0x02f86e40: stub_tls,
            0x02fb7d70: stub_mbegin,
            0x02fb7de0: stub_mend,
            0x03126070: stub_col,
            STUB_BASE + 0x100: stub_solve,
        }
        for k in range(4):
            stubs[STUB_BASE + 0x200 + k * 0x10] = make_prep(k)

        h.run_both(
            0x03124910,
            x_in={0: op, 1: ctx, 2: inst, 3: arg_w3},
            s_in={0: dt},
            mem_init=mem,
            check_ranges=[(t_tmrs, 0x40), (t_sts, 0x20)],
            stubs=stubs,
            label=f"03124910_case_{i}",
        )
        n += 1
    return n


# ============================================================================
# 4. Test 0x031877e0 (hclSimulateOperator::integrate)
# ============================================================================

def test_031877e0(h: Harness) -> int:
    rng = random.Random(2004)
    n = 0
    counts = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 13, 16, 25]

    for i in range(30):
        op       = HEAP_BASE + 0x1000
        inst     = HEAP_BASE + 0x1200
        sd       = HEAP_BASE + 0x1600
        grav_ext = HEAP_BASE + 0x1A00
        pdata    = HEAP_BASE + 0x2000
        cur_p    = HEAP_BASE + 0x3000
        prev_p   = HEAP_BASE + 0x4000
        act_arr  = HEAP_BASE + 0x5000
        act_objs = HEAP_BASE + 0x5200
        act_vtbl = HEAP_BASE + 0x5400
        lifo_o   = HEAP_BASE + 0x6000
        lifo_buf = HEAP_BASE + 0x7000
        slow_buf = HEAP_BASE + 0x9000

        np = counts[i % len(counts)]
        dt = f32(rng.uniform(0.004, 0.033))
        damp = f32(rng.uniform(0.0, 1.0))
        use_ext_grav = (i % 2 == 0)
        ms_val = 0 if (i % 3 == 0) else (HEAP_BASE + 0xA000)
        slow_alloc = (i % 5 == 4)
        use_default_lifo = (i % 7 == 6)

        mem = {}
        mem[0x04aa4f90] = struct.pack("<H", 11)
        mem[0x04aa3f40] = struct.pack("<H", 22)
        mem[0x04aa3f48] = struct.pack("<Q", lifo_o)

        mem[inst + 24]  = struct.pack("<Q", sd)
        mem[inst + 32]  = struct.pack("<Q", cur_p)
        mem[inst + 40]  = struct.pack("<i", np)
        mem[inst + 48]  = struct.pack("<Q", prev_p)
        mem[inst + 84]  = struct.pack("<f", damp)
        mem[inst + 576] = struct.pack("<Q", grav_ext if use_ext_grav else 0)

        gvec = [f32(rng.uniform(-12.0, 12.0)) for _ in range(4)]
        mem[grav_ext if use_ext_grav else (sd + 32)] = struct.pack("<4f", *gvec)

        mem[sd + 64] = struct.pack("<Q", pdata)
        pd_bytes = bytearray()
        cur_bytes = bytearray()
        prev_bytes = bytearray()
        for p in range(np):
            mass = f32(rng.uniform(0.0, 5.0))
            invm = 0.0 if (p % 4 == 0) else f32(1.0 / max(mass, 0.1))
            pd_bytes += struct.pack("<4f", mass, invm, f32(0.05), f32(0.2))
            cur_bytes += struct.pack("<4f", *[f32(rng.uniform(-50.0, 50.0)) for _ in range(4)])
            prev_bytes += struct.pack("<4f", *[f32(rng.uniform(-50.0, 50.0)) for _ in range(4)])
        if np > 0:
            mem[pdata]  = bytes(pd_bytes)
            mem[cur_p]  = bytes(cur_bytes)
            mem[prev_p] = bytes(prev_bytes)

        cap = 0x10 if slow_alloc else 0x1000
        mem[lifo_o + 16] = struct.pack("<Q", cap)
        mem[lifo_o + 24] = struct.pack("<Q", lifo_buf + 0x80)
        mem[lifo_o + 32] = struct.pack("<Q", lifo_buf + 0x1000)
        mem[lifo_o + 40] = struct.pack("<Q", lifo_buf)

        n_act = i % 4
        mem[inst + 232] = struct.pack("<Q", act_arr)
        mem[inst + 240] = struct.pack("<i", n_act)
        for a in range(n_act):
            ao = 0 if (a == 1) else (act_objs + a * 0x20)
            mem[act_arr + a * 8] = struct.pack("<Q", ao)
            if ao:
                mem[ao] = struct.pack("<Q", act_vtbl)
        mem[act_vtbl + 32] = struct.pack("<Q", STUB_BASE + 0x300)

        mem[lifo_buf] = b"\xAB" * 0x400

        def stub_tls(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            k = gx(0) & 0xFFFF
            if k == 11:
                sx(0, ms_val)
            else:
                sx(0, 0 if use_default_lifo else lifo_o)

        def stub_mbegin(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("mb", gx(0), gx(1)))

        def stub_mend(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("me", gx(0), gx(1)))

        def stub_refer(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            pass

        def stub_memset(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            dst, val, cnt = gx(0), gx(1) & 0xFF, gx(2)
            wr(dst, bytes([val]) * cnt)
            sx(0, dst)

        def stub_lalloc(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("lalloc", gx(0), gx(1)))
            sx(0, slow_buf)

        def stub_lfree(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("lfree", gx(0), gx(1), gx(2)))

        def stub_act(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            act_p, inst_p, f_p = gx(0), gx(1), gx(2)
            log.append(("act", act_p, inst_p, f_p, f32_bits(gs0())))
            if f_p != 0 and np > 0:
                for p in range(np):
                    cur_f = list(struct.unpack("<4f", rd(f_p + p * 16, 16)))
                    cur_f[0] = f32(cur_f[0] + 1.25 * (p + 1))
                    cur_f[1] = f32(cur_f[1] - 0.75 * (p + 1))
                    cur_f[2] = f32(cur_f[2] + 0.5)
                    wr(f_p + p * 16, struct.pack("<4f", *cur_f))

        stubs = {
            0x02f86e40: stub_tls,
            0x02fb7d70: stub_mbegin,
            0x02fb7de0: stub_mend,
            0x02f84270: stub_lalloc,
            0x02f846e0: stub_lfree,
            STUB_BASE + 0x300: stub_act,
        }
        uc_only = {
            0x0320f190: stub_refer,
            0x0320e440: stub_memset,
        }

        h.run_both(
            0x031877e0,
            x_in={0: op, 1: inst},
            s_in={0: dt},
            mem_init=mem,
            check_ranges=[
                (cur_p, max(16, np * 16)),
                (prev_p, max(16, np * 16)),
                (lifo_o, 0x40),
            ],
            stubs=stubs,
            uc_only_stubs=uc_only,
            label=f"031877e0_case_{i}_n{np}",
        )
        n += 1
    return n


# ============================================================================
# 5. Test 0x03126500 (hclSimulateOperator capsule & tri/edge-sample collider)
# ============================================================================

def test_03126500(h: Harness) -> int:
    rng = random.Random(2005)
    n = 0

    for i in range(35):
        inst     = HEAP_BASE + 0x1000
        sd       = HEAP_BASE + 0x1400
        cols     = HEAP_BASE + 0x1A00
        shape    = HEAP_BASE + 0x2400
        pdata    = HEAP_BASE + 0x2600
        masks    = HEAP_BASE + 0x2A00
        lflags   = HEAP_BASE + 0x2C00
        cur_p    = HEAP_BASE + 0x3000
        lifo_o   = HEAP_BASE + 0x4000
        lifo_buf = HEAP_BASE + 0x5000

        tri_idx_arr  = HEAP_BASE + 0x8000
        tri_hdr_arr  = HEAP_BASE + 0x8200
        tri_list_arr = HEAP_BASE + 0x8400
        tri_shdr_arr = HEAP_BASE + 0x8600
        tri_bary_arr = HEAP_BASE + 0x8800

        edge_idx_arr  = HEAP_BASE + 0x9000
        edge_hdr_arr  = HEAP_BASE + 0x9200
        edge_list_arr = HEAP_BASE + 0x9400
        edge_shdr_arr = HEAP_BASE + 0x9600
        edge_u_arr    = HEAP_BASE + 0x9800

        l_f0   = HEAP_BASE + 0xA000
        l_skip = HEAP_BASE + 0xA100
        l_val  = HEAP_BASE + 0xA200
        l_f3   = HEAP_BASE + 0xA300

        col_idx  = [0, 1, 5, 29, 30, 35][i % 6]
        ign_mask = i % 2
        layered  = (i // 2) % 2
        col_mode = [0, 1, 2, 1, 2][i % 5]
        np       = 0 if (i == 0) else rng.randint(4, 12)
        dt       = f32(0.0166667)

        mem = {}
        mem[0x04aa3f40] = struct.pack("<H", 22)
        mem[0x04aa3f48] = struct.pack("<Q", lifo_o)
        mem[lifo_o + 16] = struct.pack("<Q", 0x2000)
        mem[lifo_o + 24] = struct.pack("<Q", lifo_buf + 0x80)
        mem[lifo_o + 32] = struct.pack("<Q", lifo_buf + 0x2000)
        mem[lifo_o + 40] = struct.pack("<Q", lifo_buf)

        mem[inst + 24]  = struct.pack("<Q", sd)
        mem[inst + 32]  = struct.pack("<Q", cur_p)
        mem[inst + 400] = struct.pack("<Q", cols)
        mem[inst + 528] = struct.pack("<Q", l_f3)
        mem[inst + 544] = struct.pack("<Q", l_f0)
        mem[inst + 552] = struct.pack("<Q", l_skip)
        mem[inst + 560] = struct.pack("<Q", l_val)

        cva = cols + col_idx * 160
        rot = quat_to_rot33(rand_quat(rng))
        tr  = [f32(rng.uniform(-1.0, 1.0)) for _ in range(3)] + [1.0]
        mem[cva + 32] = struct.pack("<4f", rot[0][0], rot[0][1], rot[0][2], 0.0)
        mem[cva + 48] = struct.pack("<4f", rot[1][0], rot[1][1], rot[1][2], 0.0)
        mem[cva + 64] = struct.pack("<4f", rot[2][0], rot[2][1], rot[2][2], 0.0)
        mem[cva + 80] = struct.pack("<4f", *tr)
        mem[cva + 136] = struct.pack("<Q", shape)
        mem[cva + 156] = struct.pack("<b", rng.randint(-1, 2))

        ls = [f32(rng.uniform(-0.5, 0.5)) for _ in range(3)] + [0.0]
        if i == 7:
            le = list(ls)
        else:
            le = [f32(ls[k] + rng.uniform(0.3, 1.2)) for k in range(3)] + [0.0]
        mem[shape + 32] = struct.pack("<4f", *ls)
        mem[shape + 48] = struct.pack("<4f", *le)
        mem[shape + 80] = struct.pack("<f", f32(rng.uniform(0.5, 1.5)))

        mem[sd + 64]  = struct.pack("<Q", pdata)
        mem[sd + 72]  = struct.pack("<i", np)
        mem[sd + 232] = struct.pack("<Q", masks)
        mem[sd + 392] = struct.pack("<Q", lflags)
        mem[sd + 424] = struct.pack("<H", 0)

        pd_b = bytearray()
        mk_b = bytearray()
        lf_b = bytearray()
        cp_b = bytearray()
        bit = 1 << min(col_idx, 30)
        for p in range(np):
            invm = 0.0 if (p == 0 and i % 3 == 0) else f32(rng.uniform(0.5, 2.0))
            rad  = f32(rng.uniform(0.1, 0.6))
            fric = f32(rng.uniform(0.0, 0.9))
            pd_b += struct.pack("<4f", f32(1.0), invm, rad, fric)
            mk_b += struct.pack("<I", bit if (p % 3 != 2 or i % 2 == 0) else 0)
            lf_b += struct.pack("<B", p % 2 if layered else 0)
            cp_b += struct.pack("<4f",
                                f32(tr[0] + rng.uniform(-1.0, 1.0)),
                                f32(tr[1] + rng.uniform(-1.0, 1.0)),
                                f32(tr[2] + rng.uniform(-1.0, 1.0)),
                                f32(rng.uniform(-2.0, 2.0)))
        if np > 0:
            mem[pdata]  = bytes(pd_b)
            mem[masks]  = bytes(mk_b)
            mem[lflags] = bytes(lf_b)
            mem[cur_p]  = bytes(cp_b)
            mem[l_skip] = bytes([1 if (p % 4 == 3) else 0 for p in range(np)])
            mem[l_val]  = struct.pack(f"<{np}b", *[rng.randint(-2, 2) for _ in range(np)])

        is_m2 = (col_mode == 2)
        mem[sd + 480] = struct.pack("<Q", edge_u_arr)
        mem[sd + 496] = struct.pack("<Q", edge_shdr_arr)
        mem[sd + 512] = struct.pack("<Q", tri_bary_arr)
        mem[sd + 528] = struct.pack("<Q", tri_shdr_arr)

        if is_m2:
            mem[sd + 720] = struct.pack("<Q", tri_idx_arr)
            mem[sd + 656] = struct.pack("<Q", tri_hdr_arr)
            mem[sd + 640] = struct.pack("<Q", tri_list_arr)
            mem[sd + 632] = struct.pack("<I", 1 if np >= 4 else 0)
            mem[sd + 704] = struct.pack("<Q", edge_idx_arr)
            mem[sd + 624] = struct.pack("<Q", edge_hdr_arr)
            mem[sd + 608] = struct.pack("<Q", edge_list_arr)
            hdr_str, cnt_off = 8, 6
        else:
            mem[sd + 688] = struct.pack("<Q", tri_idx_arr)
            mem[sd + 592] = struct.pack("<Q", tri_hdr_arr)
            mem[sd + 576] = struct.pack("<Q", tri_list_arr)
            mem[sd + 568] = struct.pack("<I", 1 if np >= 4 else 0)
            mem[sd + 672] = struct.pack("<Q", edge_idx_arr)
            mem[sd + 560] = struct.pack("<Q", edge_hdr_arr)
            mem[sd + 544] = struct.pack("<Q", edge_list_arr)
            hdr_str, cnt_off = 6, 4

        if np >= 4:
            t_idxs = [0xFFFF if (p % 4 == 0) else (p % 3) for p in range(np)]
            e_idxs = [0xFFFF if (p % 4 == 1) else (p % 3) for p in range(np)]
            mem[tri_idx_arr]  = struct.pack(f"<{np}H", *t_idxs)
            mem[edge_idx_arr] = struct.pack(f"<{np}H", *e_idxs)

            th_b = bytearray(3 * hdr_str)
            eh_b = bytearray(3 * hdr_str)
            for k in range(3):
                struct.pack_into("<H", th_b, k * hdr_str + 2, k)
                th_b[k * hdr_str + cnt_off] = 0 if k == 2 else 2
                struct.pack_into("<H", eh_b, k * hdr_str + 2, k)
                eh_b[k * hdr_str + cnt_off] = 0 if k == 2 else 2
            mem[tri_hdr_arr]  = bytes(th_b)
            mem[edge_hdr_arr] = bytes(eh_b)

            tl_b = bytearray()
            for k in range(5):
                v1 = (k + 1) % np
                v2 = (k + 2) % np
                tl_b += struct.pack("<HHH", v1, v2, k % 2)
            mem[tri_list_arr] = bytes(tl_b)

            el_b = bytearray()
            for k in range(5):
                el_b += struct.pack("<HH", (k + 1) % np, k % 2)
            mem[edge_list_arr] = bytes(el_b)

            mem[tri_shdr_arr]  = struct.pack("<HBBHBB", 0, 3, 0, 2, 0, 0)
            mem[edge_shdr_arr] = struct.pack("<HBBHBB", 0, 3, 0, 2, 0, 0)

            mem[tri_bary_arr] = struct.pack("<6f", 0.25, 0.25, 0.5, 0.2, 0.1, 0.7)
            mem[edge_u_arr]   = struct.pack("<3f", 0.25, 0.5, 0.75)

        def stub_tls(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            sx(0, lifo_o)

        def stub_lfree(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("lfree", gx(0), gx(1), gx(2)))

        def stub_3139f40(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            col_p, a_h, r_h, f_h, inst_p = gx(0), gx(1), gx(2), gx(3), gx(4)
            a_ptr, a_sz = struct.unpack("<QI", rd(a_h, 12))
            r_ptr, r_sz = struct.unpack("<QI", rd(r_h, 12))
            f_ptr, f_sz = struct.unpack("<QI", rd(f_h, 12))
            idxs = struct.unpack(f"<{a_sz}H", rd(a_ptr, a_sz * 2)) if a_sz else ()
            rads = struct.unpack(f"<{r_sz}I", rd(r_ptr, r_sz * 4)) if r_sz else ()
            frcs = struct.unpack(f"<{f_sz}I", rd(f_ptr, f_sz * 4)) if f_sz else ()
            log.append(("03139f40", col_p, inst_p, f32_bits(gs0()), idxs, rads, frcs))

        def stub_3134a10(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            col_p, a_h, r_h, inst_p, lctx = gx(0), gx(1), gx(2), gx(3), gx(4)
            a_ptr, a_sz = struct.unpack("<QI", rd(a_h, 12))
            r_ptr, r_sz = struct.unpack("<QI", rd(r_h, 12))
            idxs = struct.unpack(f"<{a_sz}H", rd(a_ptr, a_sz * 2)) if a_sz else ()
            rads = struct.unpack(f"<{r_sz}I", rd(r_ptr, r_sz * 4)) if r_sz else ()
            lc = struct.unpack("<QQQQH", rd(lctx, 34))
            log.append(("03134a10", col_p, inst_p, f32_bits(gs0()), idxs, rads, lc))

        stubs = {
            0x02f86e40: stub_tls,
            0x02f846e0: stub_lfree,
            0x03139f40: stub_3139f40,
            0x03134a10: stub_3134a10,
        }

        h.run_both(
            0x03126500,
            x_in={0: col_idx, 1: ign_mask, 2: inst, 3: layered, 4: layered, 5: col_mode},
            s_in={0: dt},
            mem_init=mem,
            check_ranges=[
                (cur_p, max(16, np * 16)),
                (lifo_o, 0x40),
            ],
            stubs=stubs,
            label=f"03126500_case_{i}_m{col_mode}_l{layered}_n{np}",
        )
        n += 1
    return n


# ============================================================================
# 6. Test 0x02f5fa00 (PhiveCloth update wrapper)
# ============================================================================

def test_02f5fa00(h: Harness) -> int:
    rng = random.Random(2006)
    n = 0

    for i in range(20):
        self_p = HEAP_BASE + 0x1000
        x22    = HEAP_BASE + 0x1200
        x22_40 = HEAP_BASE + 0x1300
        arr    = HEAP_BASE + 0x1400
        err_p  = HEAP_BASE + 0x1A00
        ctx_p  = HEAP_BASE + 0x1B00

        dt = f32(rng.uniform(0.01, 0.05))
        flag_w2 = i % 3
        mem = {}

        if i == 0:
            mem[self_p + 80] = struct.pack("<Q", 0)
        elif i == 1:
            mem[self_p + 80] = struct.pack("<Q", x22)
            mem[x22 + 40] = struct.pack("<Q", 0)
        else:
            mem[self_p + 80] = struct.pack("<Q", x22)
            mem[x22 + 40] = struct.pack("<Q", x22_40)
            mem[self_p + 74] = struct.pack("<B", 2 if (i % 2 == 0) else 0)
            cnt = 0 if (i == 2) else rng.randint(1, 5)
            mem[self_p + 16] = struct.pack("<i", cnt)
            mem[self_p + 24] = struct.pack("<Q", arr)
            flag_choices = [
                0x0000,         # bits 0,1 clear, bit 12 clear -> 0x02f645e0
                0x1000,         # bits 0,1 clear, bit 12 set -> skip
                0x0009,         # bit 3 set -> skip
                0x0001,         # active -> 0x02f61700
                0x1002,         # active + bit 12 -> 0x02f61700 + 0x02f64320
                0x0401,         # bit 10 set, bit 12 clear -> skip 0x02f61700
                0x1401,         # bit 10 & bit 12 set -> skip 0x02f61700 + call 0x02f64320
            ]
            for k in range(cnt):
                fl = flag_choices[(i + k) % len(flag_choices)]
                e32 = 0 if (k == 3 and i % 3 == 0) else 1
                mem[arr + k * 72 + 24] = struct.pack("<I", fl)
                mem[arr + k * 72 + 32] = struct.pack("<I", e32)

        fail_at = 1 if (i % 5 == 4) else -1

        def stub_614b0(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            mat_b = rd(gx(1), 48)
            log.append(("02f614b0", gx(0), gx(2), mat_b))
            wr(gx(1), struct.pack("<12f", *[float(v + 1) for v in range(12)]))

        def stub_61700(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            idx = gx(1) & 0xFFFFFFFF
            mat_b = rd(gx(2), 48)
            log.append(("02f61700", gx(0), idx, gx(3), gx(4), gx(5) & 0xFFFFFFFF, f32_bits(gs0()), mat_b))
            sx(0, 0 if idx == fail_at else 1)

        def stub_64320(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("02f64320", gx(0), gx(1) & 0xFFFFFFFF))

        def stub_645e0(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("02f645e0", gx(0), gx(1) & 0xFFFFFFFF))

        stubs = {
            0x02f614b0: stub_614b0,
            0x02f61700: stub_61700,
            0x02f64320: stub_64320,
            0x02f645e0: stub_645e0,
        }

        h.run_both(
            0x02f5fa00,
            x_in={0: self_p, 1: err_p, 2: flag_w2, 3: ctx_p},
            s_in={0: dt},
            mem_init=mem,
            check_ranges=[],
            stubs=stubs,
            check_x0=True,
            label=f"02f5fa00_case_{i}",
        )
        n += 1
    return n


# ============================================================================
# 7. Test 0x02f61700 (PhiveCloth bone transform output / aim / blend / twist)
# ============================================================================

def test_02f61700(h: Harness) -> int:
    rng = random.Random(2007)
    n = 0

    for i in range(40):
        self_p   = HEAP_BASE + 0x1000
        x22      = HEAP_BASE + 0x1200
        skel_p   = HEAP_BASE + 0x1300
        skel_arr = HEAP_BASE + 0x1380
        vobj_ptr = HEAP_BASE + 0x1400
        vobj     = HEAP_BASE + 0x1420
        vobj_vtb = HEAP_BASE + 0x1480
        elem_arr = HEAP_BASE + 0x1600
        out_obj  = HEAP_BASE + 0x1800
        mesh_arr = HEAP_BASE + 0x1900
        mesh_o   = HEAP_BASE + 0x1980
        xf_arr   = HEAP_BASE + 0x2000
        p_mat34  = HEAP_BASE + 0x2400
        ctx_x3   = HEAP_BASE + 0x2500
        err_buf  = HEAP_BASE + 0x2600
        out_name_o = HEAP_BASE + 0x2700

        lvl1_arr = HEAP_BASE + 0x3000
        lvl2_arr = HEAP_BASE + 0x3100
        binfo_arr = HEAP_BASE + 0x3200
        r_arr    = HEAP_BASE + 0x4000
        err_vtbl = HEAP_BASE + 0x4200

        c_idx = i % 2
        dt = f32(rng.uniform(0.015, 0.035))
        flag_w5 = 1 if (i % 7 == 6) else 0

        mem = {}
        if i == 0:
            mem[self_p + 80] = struct.pack("<Q", 0)
        elif i == 1:
            mem[self_p + 80] = struct.pack("<Q", x22)
            mem[x22 + 40] = struct.pack("<Q", 0)
        elif i == 2:
            mem[self_p + 16] = struct.pack("<I", 2)
            mem[self_p + 24] = struct.pack("<Q", elem_arr)
            mem[self_p + 80] = struct.pack("<Q", x22)
            mem[x22 + 40] = struct.pack("<Q", skel_p)
            mem[elem_arr + c_idx * 72] = struct.pack("<Q", 0)
        else:
            mem[self_p + 16] = struct.pack("<I", 2)
            mem[self_p + 24] = struct.pack("<Q", elem_arr)
            mem[self_p + 72] = struct.pack("<I", (1 << 17) if (i % 3 == 1) else 0)
            mem[self_p + 80] = struct.pack("<Q", x22)

            mem[x22 + 8]  = struct.pack("<I", 2)
            mem[x22 + 16] = struct.pack("<Q", lvl1_arr)
            mem[x22 + 24] = struct.pack("<I", 2)
            mem[x22 + 32] = struct.pack("<Q", r_arr)
            mem[x22 + 40] = struct.pack("<Q", skel_p)

            mem[skel_p + 56] = struct.pack("<Q", skel_arr)
            mem[skel_arr]    = struct.pack("<Q", vobj_ptr)
            mem[vobj_ptr]    = struct.pack("<Q", vobj)
            mem[vobj]        = struct.pack("<Q", vobj_vtb)
            mem[vobj_vtb + 104] = struct.pack("<Q", STUB_BASE + 0x400)
            mem[vobj_vtb + 112] = struct.pack("<Q", STUB_BASE + 0x410)

            el = elem_arr + c_idx * 72
            mem[el + 0] = struct.pack("<Q", out_obj)
            blend = 0.0 if (i == 3) else (1.0 if (i % 4 != 3) else f32(rng.uniform(0.2, 0.85)))
            mem[el + 28] = struct.pack("<f", blend)

            e24 = 0x20 if (i == 38) else 0
            e25 = 0x20 if (i == 4) else (0x08 if (i >= 5 and i <= 26) else 0)
            e27 = 0
            if i in (5, 6, 7):
                e27 |= 0x10
            if i in (27, 28, 29, 30, 31):
                e27 |= 0x08
            mem[el + 24] = struct.pack("<BBBB", e24, e25, 0, e27)
            mem[el + 52] = struct.pack("<i", i % 6)
            mem[el + 56] = struct.pack("<f", f32(rng.uniform(0.5, 3.0)))
            mem[el + 60] = struct.pack("<f", f32(rng.uniform(5.0, 25.0)))
            mem[el + 64] = struct.pack("<I", i % 2)

            rm_rot = quat_to_rot33(rand_quat(rng))
            r_ent = r_arr + c_idx * 56
            mem[r_ent] = struct.pack("<12f",
                                     rm_rot[0][0], rm_rot[1][0], rm_rot[2][0], f32(0.5),
                                     rm_rot[0][1], rm_rot[1][1], rm_rot[2][1], f32(-0.3),
                                     rm_rot[0][2], rm_rot[1][2], rm_rot[2][2], f32(0.8))
            mem[r_ent + 48] = struct.pack("<ii", 0, 0)

            pm_rot = quat_to_rot33(rand_quat(rng))
            mem[p_mat34] = struct.pack("<12f",
                                       pm_rot[0][0], pm_rot[1][0], pm_rot[2][0], f32(1.2),
                                       pm_rot[0][1], pm_rot[1][1], pm_rot[2][1], f32(-2.5),
                                       pm_rot[0][2], pm_rot[1][2], pm_rot[2][2], f32(0.7))

            mem[out_obj + 24] = struct.pack("<Q", out_name_o)
            mem[out_name_o + 24] = struct.pack("<Q", 0x03953f25)
            mem[out_obj + 48] = struct.pack("<Q", mesh_arr)
            mem[out_obj + 56] = struct.pack("<i", 1)
            mem[mesh_arr] = struct.pack("<Q", mesh_o)

            nb = 3
            mem[mesh_o + 24] = struct.pack("<Q", xf_arr)
            mem[mesh_o + 32] = struct.pack("<i", nb)

            mem[lvl1_arr + c_idx * 16] = struct.pack("<IIQ", 1, 0, lvl2_arr)
            mem[lvl2_arr] = struct.pack("<IIQ", nb, 0, binfo_arr)

            for bi in range(nb):
                binf = binfo_arr + bi * 168
                b0 = -1 if (bi == 2 and i % 4 == 0) else 0
                b1 = bi
                bf = 1
                if i in (10, 11, 12, 13):
                    bf |= 2
                if i % 2 == 1:
                    bf |= 4
                mem[binf + 48]  = struct.pack("<3f", f32(1.0), f32(1.1), f32(0.9))
                mem[binf + 112] = struct.pack("<hh", b0, b1)
                mem[binf + 120] = struct.pack("<i", (bi + 1) % nb if bi < 2 else -1)
                mem[binf + 132] = struct.pack("<I", bf)
                mem[binf + 136] = struct.pack("<4f", *rand_quat(rng))
                if i in (28, 29, 30, 31):
                    mem[binf + 152] = struct.pack("<3f", f32(rng.uniform(-2, 2)),
                                                  f32(rng.uniform(-2, 2)),
                                                  f32(rng.uniform(-2, 2)))
                    mem[binf + 164] = struct.pack("<f", f32(rng.uniform(-5, 5)))

                br = quat_to_rot33(rand_quat(rng))
                sc = f32(rng.uniform(0.7, 1.5))
                if i == 25 and bi == 1:
                    c0 = [1.0, 0.0, 0.0, 0.0]
                    c1 = [1.0, 0.0, 0.0, 0.0]
                    c2 = [0.0, 0.0, 1.0, 0.0]
                else:
                    c0 = [f32(br[0][k] * sc) for k in range(3)] + [0.0]
                    c1 = [f32(br[1][k] * sc) for k in range(3)] + [0.0]
                    c2 = [f32(br[2][k] * sc) for k in range(3)] + [0.0]
                bp = [f32(rng.uniform(-5.0, 5.0)) for _ in range(3)] + [1.0]
                xf_b = bytearray(struct.pack("<16f", *(c0 + c1 + c2 + bp)))
                if i in (32, 33, 34, 35, 36, 37) and bi == 0:
                    nan_offs = [0, 4, 8, 16, 40, 56]
                    struct.pack_into("<I", xf_b, nan_offs[i - 32], 0x7FC00001)
                mem[xf_arr + bi * 64] = bytes(xf_b)

            if i == 6:
                mem[ctx_x3 + 80] = struct.pack("<Q", 0)
            elif i == 7:
                mem[ctx_x3 + 80] = struct.pack("<Q", x22)

        x3_arg = ctx_x3 if i in (6, 7) else 0
        eb_arg = err_buf if i in (32, 34, 36) else 0

        anim_m = struct.pack("<12f",
                             1.0, 0.0, 0.0, 0.5,
                             0.0, 0.8, -0.6, -0.25,
                             0.0, 0.6, 0.8, 1.5)
        inv_m_b = struct.pack("<12f",
                              0.8, 0.6, 0.0, -0.1,
                              -0.6, 0.8, 0.0, 0.2,
                              0.0, 0.0, 1.0, -0.3)

        def stub_write_bone(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            mat_b = rd(gx(1), 48)
            log.append(("write_bone", gx(0), gx(2) & 0xFFFFFFFF, mat_b))

        def stub_read_bone(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("read_bone", gx(0), gx(2) & 0xFFFFFFFF))
            wr(gx(1), anim_m)

        def stub_inv34(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            in_b = rd(gx(1), 48)
            log.append(("inv34", in_b))
            wr(gx(0), inv_m_b)

        def stub_2a01070(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            v = gs0()
            log.append(("02a01070", f32_bits(v)))
            ss0(f32(v * 0.5 + 0.25))

        def stub_sinf(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            v = gs0()
            log.append(("sinf", f32_bits(v)))
            ss0(f32(math.sin(v)))

        def stub_cosf(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            v = gs0()
            log.append(("cosf", f32_bits(v)))
            ss0(f32(math.cos(v)))

        def stub_2b2c160(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("02b2c160", gx(0), gx(2) & 0xFFFFFFFF, rd(gx(1), 48)))

        def stub_2f64280(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("02f64280", gx(0), gx(1) & 0xFFFFFFFF, gx(2) & 0xFFFFFFFF, gx(3) & 0xFFFFFFFF))
            s_out = gx(8)
            wr(s_out, struct.pack("<QQ", err_vtbl, 0x03953f25))
            wr(err_vtbl + 24, struct.pack("<Q", STUB_BASE + 0x420))

        def stub_err_dtor(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("err_vcall",))

        def stub_2990820(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("02990820", gx(0), gx(1), gx(2), gx(3) & 0xFFFFFFFF, gx(4)))

        stubs = {
            STUB_BASE + 0x400: stub_write_bone,
            STUB_BASE + 0x410: stub_read_bone,
            STUB_BASE + 0x420: stub_err_dtor,
            0x01058f00: stub_inv34,
            0x02a01070: stub_2a01070,
            0x0320e580: stub_sinf,
            0x0320e590: stub_cosf,
            0x02b2c160: stub_2b2c160,
            0x02f64280: stub_2f64280,
            0x02990820: stub_2990820,
        }

        h.run_both(
            0x02f61700,
            x_in={0: self_p, 1: c_idx, 2: p_mat34, 3: x3_arg, 4: eb_arg, 5: flag_w5},
            s_in={0: dt},
            mem_init=mem,
            check_ranges=[(elem_arr, 0x100), (binfo_arr, 3 * 168)],
            stubs=stubs,
            check_x0=True,
            label=f"02f61700_case_{i}",
        )
        n += 1
    return n


# ============================================================================
# 8. Test 0x02f49e80 (Phive bone constraint driver cache leaf)
# ============================================================================

def test_02f49e80(h: Harness) -> int:
    rng = random.Random(2008)
    n = 0

    special_quats = [
        [0.1, 0.2, 0.15, 0.96],
        [0.95, 0.1, 0.2, 0.1],
        [0.1, 0.96, 0.15, 0.1],
        [0.1, 0.15, 0.95, 0.1],
    ]

    for i in range(30):
        self_p  = HEAP_BASE + 0x1000
        skel_p  = HEAP_BASE + 0x1100
        res_p   = HEAP_BASE + 0x1200
        drv_arr = HEAP_BASE + 0x1600
        b_arr   = HEAP_BASE + 0x2000
        dst_arr = HEAP_BASE + 0x2200
        flg_arr = HEAP_BASE + 0x2400
        qp_buf  = HEAP_BASE + 0x2600

        drv_idx = i % 3
        drv = drv_arr + drv_idx * 304

        mem = {}
        mem[self_p + 8]  = struct.pack("<Q", skel_p)
        mem[self_p + 16] = struct.pack("<Q", res_p)
        mem[self_p + 32] = struct.pack("<I", 4)
        mem[self_p + 40] = struct.pack("<Q", b_arr)
        mem[self_p + 64] = struct.pack("<I", 3)
        mem[self_p + 72] = struct.pack("<Q", dst_arr)
        mem[self_p + 80] = struct.pack("<I", 3)
        mem[self_p + 88] = struct.pack("<Q", flg_arr)

        mem[res_p + 616] = struct.pack("<I", 3)
        mem[res_p + 624] = struct.pack("<Q", drv_arr)

        b_ents = [(0, 1), (0, 2), (-1, 3), (0, -1)]
        mem[b_arr] = struct.pack("<8h", *[v for pair in b_ents for v in pair])

        if i == 0:
            b_idx, mode = 2, -1
        elif i == 1:
            b_idx, mode = 3, -1
        elif i == 2:
            b_idx, mode = 0, 2
        elif i == 3:
            b_idx, mode = 0, 3
        else:
            b_idx = 0
            mode = [-2, -1, 1, 1][i % 4]

        mem[drv + 72]  = struct.pack("<i", b_idx)
        mem[drv + 184] = struct.pack("<3f", *[f32(rng.uniform(-2.0, 2.0)) for _ in range(3)])
        mem[drv + 264] = struct.pack("<i", mode)

        if i < 4 + 4:
            off_q = quat_norm(special_quats[(i - 4) % 4])
            bone_q = [0.0, 0.0, 0.0, 1.0]
        else:
            off_q = rand_quat(rng)
            bone_q = rand_quat(rng)
        mem[drv + 272] = struct.pack("<4f", *off_q)

        ref_q = [0.0, 0.0, 0.0, 0.0] if (i == 11) else rand_quat(rng)

        mem[qp_buf + 1 * 32] = struct.pack("<4f", *bone_q)
        mem[qp_buf + 2 * 32] = struct.pack("<4f", *ref_q)

        def stub_577f0(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            b = gx(1) & 0xFFFF
            log.append(("02f577f0", gx(0), b))
            sx(0, qp_buf + b * 32)

        def stub_57ac0(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            b = gx(1) & 0xFFFF
            log.append(("02f57ac0", gx(0), b))
            sx(0, qp_buf + b * 32)

        def stub_59220(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            q_b = rd(gx(2), 16)
            v_b = rd(gx(3), 12)
            log.append(("02f59220", gx(0), gx(1), gx(4), gx(5), gx(6), q_b, v_b))
            wr(gx(0), b"\x5A" * 28)
            sx(0, 1)

        stubs = {
            0x02f577f0: stub_577f0,
            0x02f57ac0: stub_57ac0,
            0x02f59220: stub_59220,
        }

        h.run_both(
            0x02f49e80,
            x_in={0: self_p, 1: drv_idx},
            s_in={},
            mem_init=mem,
            check_ranges=[(dst_arr, 3 * 28), (flg_arr, 16)],
            stubs=stubs,
            label=f"02f49e80_case_{i}_m{mode}",
        )
        n += 1
    return n


# ============================================================================
# 9. Test 0x030a94a0 (hclLocalRangeConstraintSet::solve + 8 inlined normal helpers)
# ============================================================================

def test_030a94a0(h: Harness) -> int:
    rng = random.Random(2009)
    n = 0

    def run_lr_case(
        stiff_scale: float,
        base_stiff: float,
        apply_norm: int,
        has_norm_arr: bool,
        shape_mode: int,
        w8_bit: int,
        w9_bit: int,
        upd_prev: int,
        per_stiff: bool,
        n_parts: int,
        n_cstrs: int,
        rpos_stride: int,
        rnorm_stride: int,
        ms_val: int,
        degen_same_pos: bool = False,
        label: str = "",
    ):
        nonlocal n
        SELF      = HEAP_BASE + 0x1000
        SIM_DATA  = HEAP_BASE + 0x1200
        CLOTH     = HEAP_BASE + 0x1600
        BUFS_ARR  = HEAP_BASE + 0x1800
        REF_OBJ   = HEAP_BASE + 0x1A00
        REF_BUF   = HEAP_BASE + 0x1C00
        RPOS_ARR  = HEAP_BASE + 0x2000
        RNORM_ARR = HEAP_BASE + 0x3000
        CSTR_ARR  = HEAP_BASE + 0x4000
        POS_ARR   = HEAP_BASE + 0x5000
        PREV_ARR  = HEAP_BASE + 0x6000

        mem = {}
        mem[0x04aa4f90] = struct.pack("<H", 13)

        mem[SIM_DATA + 0x20]  = struct.pack("<Q", POS_ARR)
        mem[SIM_DATA + 0x30]  = struct.pack("<Q", PREV_ARR)
        mem[SIM_DATA + 0x270] = struct.pack("<Q", CLOTH)
        mem[CLOTH + 0x20]     = struct.pack("<Q", BUFS_ARR)

        ref_idx = 1
        buf_idx = 2
        mem[BUFS_ARR + ref_idx * 8] = struct.pack("<Q", REF_OBJ)
        mem[BUFS_ARR + buf_idx * 8] = struct.pack("<Q", REF_BUF)
        mem[REF_OBJ + 0x110]        = struct.pack("<i", buf_idx)

        rot = quat_to_rot33(rand_quat(rng))
        tr  = [f32(rng.uniform(-3.0, 3.0)) for _ in range(3)] + [f32(1.0)]
        rb = bytearray(0xE0)
        struct.pack_into("<Q", rb, 0x18, RPOS_ARR)
        struct.pack_into("<B", rb, 0x24, rpos_stride)
        struct.pack_into("<I", rb, 0x28, w8_bit)
        struct.pack_into("<Q", rb, 0x40, RNORM_ARR if has_norm_arr else 0)
        struct.pack_into("<B", rb, 0x4C, rnorm_stride)
        struct.pack_into("<I", rb, 0x50, w9_bit)
        struct.pack_into("<4f", rb, 0x90, rot[0][0], rot[0][1], rot[0][2], 0.0)
        struct.pack_into("<4f", rb, 0xA0, rot[1][0], rot[1][1], rot[1][2], 0.0)
        struct.pack_into("<4f", rb, 0xB0, rot[2][0], rot[2][1], rot[2][2], 0.0)
        struct.pack_into("<4f", rb, 0xC0, *tr)
        mem[REF_BUF] = bytes(rb)

        rpos_b = bytearray(max(1, n_parts) * rpos_stride + 16)
        rnorm_b = bytearray(max(1, n_parts) * rnorm_stride + 16)
        pos_b = bytearray()
        prev_b = bytearray()
        ref_world = []
        for p in range(max(1, n_parts)):
            rx, ry, rz = [f32(rng.uniform(-2.0, 2.0)) for _ in range(3)]
            struct.pack_into("<3f", rpos_b, p * rpos_stride, rx, ry, rz)
            nv = [rng.uniform(-1.0, 1.0) for _ in range(3)]
            nl = math.sqrt(sum(v * v for v in nv)) or 1.0
            nx, ny, nz = [f32(v / nl) for v in nv]
            struct.pack_into("<3f", rnorm_b, p * rnorm_stride, nx, ny, nz)

            wx = tr[0] + rot[0][0]*rx + rot[1][0]*ry + rot[2][0]*rz
            wy = tr[1] + rot[0][1]*rx + rot[1][1]*ry + rot[2][1]*rz
            wz = tr[2] + rot[0][2]*rx + rot[1][2]*ry + rot[2][2]*rz
            ref_world.append((wx, wy, wz))
            if degen_same_pos and (p % 2 == 0):
                px, py, pz, pw = f32(wx), f32(wy), f32(wz), f32(0.0)
            else:
                px = f32(wx + rng.uniform(-1.5, 1.5))
                py = f32(wy + rng.uniform(-1.5, 1.5))
                pz = f32(wz + rng.uniform(-1.5, 1.5))
                pw = f32(rng.uniform(-1.0, 1.0))
            pos_b += struct.pack("<4f", px, py, pz, pw)
            prev_b += struct.pack("<4f",
                                  f32(px + rng.uniform(-0.1, 0.1)),
                                  f32(py + rng.uniform(-0.1, 0.1)),
                                  f32(pz + rng.uniform(-0.1, 0.1)),
                                  f32(pw + rng.uniform(-0.1, 0.1)))
        mem[RPOS_ARR]  = bytes(rpos_b)
        mem[RNORM_ARR] = bytes(rnorm_b)
        mem[POS_ARR]   = bytes(pos_b)
        mem[PREV_ARR]  = bytes(prev_b)

        cstr_b = bytearray()
        for k in range(n_cstrs):
            pid = k % max(1, n_parts)
            rid = rng.randrange(max(1, n_parts))
            max_d = f32(rng.uniform(0.05, 1.2))
            max_n = f32(rng.uniform(0.05, 0.8))
            min_n = f32(rng.uniform(-0.8, 0.05))
            if per_stiff:
                st = f32(rng.uniform(0.1, 1.2))
                cstr_b += struct.pack("<HHffff", pid, rid, max_d, max_n, min_n, st)
            else:
                cstr_b += struct.pack("<HHfff", pid, rid, max_d, max_n, min_n)
        if cstr_b:
            mem[CSTR_ARR] = bytes(cstr_b)

        sb = bytearray(0x60)
        if not per_stiff:
            struct.pack_into("<Q", sb, 0x28, CSTR_ARR)
            struct.pack_into("<i", sb, 0x30, n_cstrs)
            struct.pack_into("<Q", sb, 0x38, 0)
            struct.pack_into("<i", sb, 0x40, 0)
        else:
            struct.pack_into("<Q", sb, 0x28, 0)
            struct.pack_into("<i", sb, 0x30, 0)
            struct.pack_into("<Q", sb, 0x38, CSTR_ARR)
            struct.pack_into("<i", sb, 0x40, n_cstrs)
        struct.pack_into("<i", sb, 0x48, ref_idx)
        struct.pack_into("<f", sb, 0x4C, base_stiff)
        struct.pack_into("<I", sb, 0x50, shape_mode)
        struct.pack_into("<B", sb, 0x54, apply_norm)
        mem[SELF] = bytes(sb)

        def stub_tls(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            sx(0, ms_val)

        def stub_mbegin(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("mb", gx(0), gx(1)))

        def stub_mend(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("me", gx(0), gx(1)))

        stubs = {
            0x02f86e40: stub_tls,
            0x02fb7d70: stub_mbegin,
            0x02fb7de0: stub_mend,
        }

        h.run_both(
            0x030a94a0,
            x_in={0: SELF, 1: SIM_DATA, 2: upd_prev},
            s_in={0: stiff_scale},
            mem_init=mem,
            check_ranges=[(POS_ARR, len(pos_b)), (PREV_ARR, len(prev_b))],
            stubs=stubs,
            label=label,
        )
        n += 1

    # (a) Early-out stiffness_scale <= 0
    for sc in [0.0, -0.0, -0.5]:
        run_lr_case(f32(sc), f32(0.8), 0, False, 0, 1, 1, 1, False, 4, 4, 16, 16, 0, label=f"030a94a0_early_{sc}")

    # (b) No-normal paths: all (w8, upd_prev, per_stiff) combinations + zero count + active monitor
    for w8 in [0, 1]:
        for upd_prev in [0, 1]:
            for per_stiff in [False, True]:
                run_lr_case(
                    f32(rng.uniform(0.2, 1.0)), f32(rng.uniform(0.3, 1.0)),
                    0 if (w8 == 0) else 1, False if (w8 == 1) else True,
                    0, w8, 0, upd_prev, per_stiff, 12, 16, 16, 16,
                    0 if (upd_prev == 0) else (HEAP_BASE + 0x9000),
                    degen_same_pos=True,
                    label=f"030a94a0_nonorm_w8{w8}_p{upd_prev}_ps{int(per_stiff)}",
                )
    run_lr_case(f32(1.0), f32(1.0), 0, False, 0, 1, 0, 1, False, 4, 0, 16, 16, 0, label="030a94a0_zero_cnt")

    # (c) Normal-component paths: ALL 8 helper dispatch variants (w8 x w9 x upd_prev) x shape_mode {0, 1, 2} x per_stiff {F, T}
    for w8 in [0, 1]:
        for w9 in [0, 1]:
            for upd_prev in [0, 1]:
                for smode in [0, 1]:
                    for per_stiff in [False, True]:
                        rstr = 12 if (w8 == 0 and per_stiff) else 16
                        nstr = 12 if (w9 == 0 and smode == 1) else 16
                        run_lr_case(
                            f32(rng.uniform(0.2, 1.0)), f32(rng.uniform(0.3, 1.0)),
                            1, True, smode, w8, w9, upd_prev, per_stiff,
                            10, 14, rstr, nstr,
                            (HEAP_BASE + 0x9000) if (w8 == 1 and w9 == 1 and smode == 0) else 0,
                            degen_same_pos=(smode == 0),
                            label=f"030a94a0_norm_w8{w8}_w9{w9}_p{upd_prev}_m{smode}_ps{int(per_stiff)}",
                        )
    # Invalid shape_mode == 2 (no-op)
    run_lr_case(f32(1.0), f32(1.0), 1, True, 2, 1, 1, 1, False, 4, 4, 16, 16, 0, label="030a94a0_mode2_noop")
    return n


# ============================================================================
# 10. Test 0x03125c50 (hclSimulateOperator::collideCollidables)
# ============================================================================

def test_03125c50(h: Harness) -> int:
    rng = random.Random(2010)
    n = 0

    for i in range(24):
        SIM_DATA = HEAP_BASE + 0x1000
        SETUP    = HEAP_BASE + 0x1400
        COLS     = HEAP_BASE + 0x2000
        SHAPES   = HEAP_BASE + 0x4000

        num_cols   = 0 if i == 0 else 10
        per_inst_n = 5
        flag1      = (i >> 0) & 1
        flag2      = (i >> 1) & 1
        flag3      = (i >> 2) & 1
        flags26c   = (i * 3) & 7
        ms_val     = 0 if (i % 3 != 0) else (HEAP_BASE + 0x8000)
        dt         = f32(rng.uniform(0.005, 0.033))

        mem = {}
        mem[0x04aa4f90] = struct.pack("<H", 14)
        mem[SIM_DATA + 0x18]  = struct.pack("<Q", SETUP)
        mem[SIM_DATA + 0x188] = struct.pack("<i", num_cols)
        mem[SIM_DATA + 0x190] = struct.pack("<Q", COLS)
        mem[SIM_DATA + 0x26C] = struct.pack("<I", flags26c)
        mem[SETUP + 0xD8]     = struct.pack("<i", per_inst_n)
        if ms_val:
            # cur >= end so monitor name push is not triggered (or cur < end tested below)
            mem[ms_val + 0x08] = struct.pack("<Q", 0x1000)
            mem[ms_val + 0x18] = struct.pack("<Q", 0x1000)

        stypes = [0, 1, 2, 3, 4, 5, 6, 9, 10, 11]
        for ci in range(num_cols):
            cva = COLS + ci * 0xA0
            sva = SHAPES + ci * 0x40
            cb = bytearray(0xA0)
            struct.pack_into("<Q", cb, 0x88, sva)
            cb[0x9D] = ci & 1              # is_layered
            cb[0x9E] = (ci + i) & 1        # flag 0x9e
            cb[0x9F] = 0 if (ci == 4) else 1  # enabled
            mem[cva] = bytes(cb)
            sb = bytearray(0x40)
            struct.pack_into("<I", sb, 0x18, stypes[ci % len(stypes)])
            mem[sva] = bytes(sb)

        def stub_tls(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            sx(0, ms_val)

        def stub_mon(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append((hex(addr), gx(0), gx(1)))

        def make_shape_stub(tag):
            def _s(side, addr, gx, sx, gs0, ss0, rd, wr, log):
                log.append((tag, gx(0) & 0xFFFFFFFF, gx(1) & 0xFFFFFFFF, gx(2),
                            gx(3) & 0xFFFFFFFF, gx(4) & 0xFFFFFFFF, gx(5) & 0xFFFFFFFF, f32_bits(gs0())))
            return _s

        stubs = {
            0x02f86e40: stub_tls,
            0x02fb7d70: stub_mon,
            0x02fb7de0: stub_mon,
            0x0312f6a0: make_shape_stub("s0"),
            0x0312dc90: make_shape_stub("s1"),
            0x03126500: make_shape_stub("s2_cap"),
            0x031282f0: make_shape_stub("s3"),
            0x0312a120: make_shape_stub("s5"),
            0x0312bf40: make_shape_stub("s9"),
            0x031312a0: make_shape_stub("s10"),
            0x03132cc0: make_shape_stub("s11"),
        }

        h.run_both(
            0x03125c50,
            x_in={0: SIM_DATA, 1: flag1, 2: flag2, 3: flag3},
            s_in={0: dt},
            mem_init=mem,
            check_ranges=[],
            stubs=stubs,
            label=f"03125c50_case_{i}_f{flag1}{flag2}{flag3}",
        )
        n += 1
    return n


# ============================================================================
# 11. Test 0x03126070 (hclSimulateOperator::collide)
# ============================================================================

def test_03126070(h: Harness) -> int:
    rng = random.Random(2011)
    n = 0

    for i in range(16):
        OP       = HEAP_BASE + 0x1000
        CTX      = HEAP_BASE + 0x1100
        WORLD    = HEAP_BASE + 0x1200
        SIM_DATA = HEAP_BASE + 0x1400
        SETUP    = HEAP_BASE + 0x1800
        COLS     = HEAP_BASE + 0x2000
        POS_ARR  = HEAP_BASE + 0x3000
        PREV_ARR = HEAP_BASE + 0x3400
        PDATA    = HEAP_BASE + 0x3800
        RECS     = HEAP_BASE + 0x4000
        HIT_B    = HEAP_BASE + 0x4800
        SKIP_B   = HEAP_BASE + 0x4A00
        LVAL_B   = HEAP_BASE + 0x4C00
        POST_ARR = HEAP_BASE + 0x5000
        POST_CS  = HEAP_BASE + 0x5100
        CS_VTBL  = HEAP_BASE + 0x5200
        DBG_OUT  = HEAP_BASE + 0x5800

        b_layered = 1 if (i >= 6) else 0
        n_layered_cols = 0 if i < 4 else (1 if i < 6 else 3)
        flags26c  = 1 if (i % 2 == 1) else 0
        dbg_flag  = 1 if (i in (2, 10)) else 0
        ms_val    = 0 if (i % 3 != 0 and not dbg_flag) else (HEAP_BASE + 0x6000)
        dt        = f32(0.0166667)

        mem = {}
        mem[0x04aa4f90] = struct.pack("<H", 15)
        mem[CTX + 0x08] = struct.pack("<Q", WORLD)

        sd_b = bytearray(0x280)
        struct.pack_into("<Q", sd_b, 0x18, SETUP)
        struct.pack_into("<Q", sd_b, 0x20, POS_ARR)
        struct.pack_into("<Q", sd_b, 0x30, PREV_ARR)
        struct.pack_into("<4f", sd_b, 0x80, -1.0, -2.0, -3.0, 0.0)
        struct.pack_into("<4f", sd_b, 0x90,  4.0,  5.0,  6.0, 0.0)
        struct.pack_into("<i", sd_b, 0x188, 4)
        struct.pack_into("<Q", sd_b, 0x190, COLS)
        struct.pack_into("<Q", sd_b, 0x210, RECS)
        struct.pack_into("<Q", sd_b, 0x220, HIT_B)
        struct.pack_into("<Q", sd_b, 0x228, SKIP_B)
        struct.pack_into("<Q", sd_b, 0x230, LVAL_B)
        sd_b[0x269] = b_layered
        struct.pack_into("<I", sd_b, 0x26C, flags26c)
        mem[SIM_DATA] = bytes(sd_b)

        for ci in range(4):
            cb = bytearray(0xA0)
            cb[0x9D] = 1 if ci < n_layered_cols else 0
            mem[COLS + ci * 0xA0] = bytes(cb)

        su_b = bytearray(0x1C0)
        struct.pack_into("<Q", su_b, 0x40, PDATA)
        struct.pack_into("<Q", su_b, 0x98, POST_ARR)
        struct.pack_into("<i", su_b, 0xA0, 2 if (i % 2 == 0) else 0)
        struct.pack_into("<HH", su_b, 0x1A8, 2, 7)
        mem[SETUP] = bytes(su_b)

        mem[POST_ARR] = struct.pack("<QQ", POST_CS, POST_CS + 0x40)
        mem[POST_CS] = struct.pack("<Q", CS_VTBL)
        mem[POST_CS + 0x40] = struct.pack("<Q", CS_VTBL)
        mem[CS_VTBL + 0x38] = struct.pack("<Q", STUB_BASE + 0x500)

        pos_b = bytearray()
        prev_b = bytearray()
        pd_b = bytearray()
        for p in range(10):
            pos_b  += struct.pack("<4f", *[f32(rng.uniform(-2.0, 2.0)) for _ in range(4)])
            prev_b += struct.pack("<4f", *[f32(rng.uniform(-2.0, 2.0)) for _ in range(4)])
            pd_b   += struct.pack("<4f", f32(1.0), f32(1.0), f32(0.15), f32(0.6))
        mem[POS_ARR]  = bytes(pos_b)
        mem[PREV_ARR] = bytes(prev_b)
        mem[PDATA]    = bytes(pd_b)
        mem[HIT_B]    = b"\x55" * 0x40
        mem[SKIP_B]   = b"\x66" * 0x40
        mem[LVAL_B]   = b"\x77" * 0x40

        recs_b = bytearray()
        for r in range(8):
            recs_b += struct.pack("<4f", f32(0.1*r), f32(-0.2), f32(0.3), f32(0.0))
            recs_b += struct.pack("<4f", f32(0.0), f32(1.0), f32(0.0), f32(0.0))
            recs_b += struct.pack("<4f", f32(0.5), f32(-0.3), f32(0.2), f32(0.0))
        mem[RECS] = bytes(recs_b)

        def stub_tls(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            sx(0, ms_val)

        def stub_mon(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append((hex(addr), gx(0), gx(1)))

        def stub_030966a0(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("030966a0", gx(0), gx(1), gx(2) & 0xFFFFFFFF))
            sx(0, dbg_flag)

        def stub_03125c50(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            f1, f2, f3 = gx(1) & 0xFF, gx(2) & 0xFF, gx(3) & 0xFF
            log.append(("03125c50", gx(0), f1, f2, f3, f32_bits(gs0())))
            if f1 == 1 and f2 == 0:
                # Simulate layered collision hits on particles 2, 4, 7 (rel 0, 2, 5)
                wr(HIT_B, bytes([1, 0, 1, 0, 0, 1, 0, 0]))

        def stub_03125b10(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("03125b10", gx(0), gx(1), gx(2), gx(3) & 0xFF, gx(4) & 0xFF, gx(5) & 0xFF, f32_bits(gs0())))

        def stub_post_cs(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("post_cs", gx(0), gx(1), gx(2) & 0xFF, f32_bits(gs0())))

        def stub_0301ba40(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("0301ba40", gx(0)))
            sx(0, 0 if i == 2 else 1)

        def stub_03084330(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("03084330", gx(0)))

        def stub_02fb80c0(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            log.append(("02fb80c0", gx(0), gx(1), gx(4), gx(5)))
            wr(gx(2), struct.pack("<Q", DBG_OUT))

        def stub_memset(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            wr(gx(0), bytes([gx(1) & 0xFF]) * gx(2))
            sx(0, gx(0))

        stubs = {
            0x02f86e40: stub_tls,
            0x02fb7d70: stub_mon,
            0x02fb7de0: stub_mon,
            0x030966a0: stub_030966a0,
            0x03125c50: stub_03125c50,
            0x03125b10: stub_03125b10,
            STUB_BASE + 0x500: stub_post_cs,
            0x0301ba40: stub_0301ba40,
            0x03084330: stub_03084330,
            0x02fb80c0: stub_02fb80c0,
        }
        uc_only = {
            0x0320e440: stub_memset,
        }

        h.run_both(
            0x03126070,
            x_in={0: OP, 1: CTX, 2: SIM_DATA},
            s_in={0: dt},
            mem_init=mem,
            check_ranges=[
                (POS_ARR, len(pos_b)),
                (PREV_ARR, len(prev_b)),
                (HIT_B, 0x20),
                (SKIP_B, 0x20),
                (LVAL_B, 0x20),
                (DBG_OUT, 0x20),
            ],
            stubs=stubs,
            uc_only_stubs=uc_only,
            label=f"03126070_case_{i}_lay{b_layered}",
        )
        n += 1
    return n


# ============================================================================
# 12. Wave F Tests: 0x03098c50 / 0x03098ce0 / 0x03099110 / 0x03099510 / 0x03099940
#     (hclTransitionConstraintSet)
# ============================================================================

def test_03098c50_transition(h: Harness) -> int:
    rng = random.Random(2012)
    n = 0

    def build_transition_mem(mode, elap_case):
        CS     = HEAP_BASE + 0x1000
        SIM    = HEAP_BASE + 0x1200
        INST   = HEAP_BASE + 0x1600
        BUFS   = HEAP_BASE + 0x1700
        REF_B0 = HEAP_BASE + 0x1800
        REF_B1 = HEAP_BASE + 0x1A00
        RPOS   = HEAP_BASE + 0x1C00
        POS    = HEAP_BASE + 0x2000
        PREV   = HEAP_BASE + 0x2400
        ST_ARR = HEAP_BASE + 0x2800
        TR_ST  = HEAP_BASE + 0x2900
        INIT_D = HEAP_BASE + 0x2A00
        ENTS   = HEAP_BASE + 0x2C00

        n_parts = 12
        n_c = 8
        cs_b = bytearray(0x60)
        struct.pack_into("<I", cs_b, 0x20, 777)          # key
        struct.pack_into("<Q", cs_b, 0x28, ENTS)
        struct.pack_into("<i", cs_b, 0x30, n_c)
        struct.pack_into("<f", cs_b, 0x38, f32(0.5))     # dur_mode2
        struct.pack_into("<f", cs_b, 0x40, f32(0.4))     # dur_mode3
        struct.pack_into("<i", cs_b, 0x48, 0)            # ref_idx

        sim_b = bytearray(0x280)
        struct.pack_into("<Q", sim_b, 0x20, POS)
        struct.pack_into("<Q", sim_b, 0x30, PREV)
        struct.pack_into("<Q", sim_b, 0x158, ST_ARR)
        struct.pack_into("<i", sim_b, 0x160, 2)
        struct.pack_into("<Q", sim_b, 0x270, INST)

        inst_b = bytearray(0x40)
        struct.pack_into("<Q", inst_b, 0x20, BUFS)

        # ref_obj[0]->+0x110 = 1 -> redirects to REF_B1!
        rb0 = bytearray(0x120)
        struct.pack_into("<i", rb0, 0x110, 1)
        rb1 = bytearray(0x120)
        struct.pack_into("<Q", rb1, 0x18, RPOS)
        rb1[0x24] = 16
        # Non-trivial 4x4 matrix in REF_B1 + 0x90..0xcf
        struct.pack_into("<4f", rb1, 0x90, f32(0.8), f32(0.6), f32(0.0), 0.0)
        struct.pack_into("<4f", rb1, 0xA0, f32(-0.6), f32(0.8), f32(0.0), 0.0)
        struct.pack_into("<4f", rb1, 0xB0, f32(0.0), f32(0.0), f32(1.0), 0.0)
        struct.pack_into("<4f", rb1, 0xC0, f32(0.5), f32(-0.3), f32(0.2), 1.0)

        cur_t = 0.02 if elap_case == "zero" else (0.25 if elap_case == "mid" else 1.50)
        tr_b = bytearray(0x60)
        struct.pack_into("<Q", tr_b, 0x18, INIT_D)
        struct.pack_into("<f", tr_b, 0x28, f32(cur_t))
        struct.pack_into("<I", tr_b, 0x40, mode)

        st_arr_b = struct.pack("<IIQIIQ", 111, 0, 0, 777, 0, TR_ST)

        pos_b   = bytearray(n_parts * 16)
        prev_b  = bytearray(n_parts * 16)
        rpos_b  = bytearray(n_parts * 16)
        init_db = bytearray(n_parts * 4)
        for p in range(n_parts):
            struct.pack_into("<4f", pos_b, p * 16, *[f32(rng.uniform(-3, 3)) for _ in range(4)])
            struct.pack_into("<4f", prev_b, p * 16, *[f32(rng.uniform(-3, 3)) for _ in range(4)])
            struct.pack_into("<4f", rpos_b, p * 16, *[f32(rng.uniform(-3, 3)) for _ in range(4)])
            struct.pack_into("<f", init_db, p * 4, f32(rng.uniform(0.3, 2.0)))

        ents_b = bytearray(n_c * 16)
        for k in range(n_c):
            # Vary delays so a single case exercises elap<=0, 0<elap<dur, and elap>=dur!
            d2 = f32(0.05 * k)
            d3 = f32(0.05 * k) if elap_case != "done" else f32(0.1 * (k // 2))
            struct.pack_into("<HHfff", ents_b, k * 16,
                             k % n_parts, (k * 2 + 1) % n_parts,
                             d2, d3, f32(rng.uniform(0.4, 2.5)))

        mem = {
            0x04aa4f90: struct.pack("<H", 14),
            CS: bytes(cs_b), SIM: bytes(sim_b), INST: bytes(inst_b),
            BUFS: struct.pack("<2Q", REF_B0, REF_B1),
            REF_B0: bytes(rb0), REF_B1: bytes(rb1), RPOS: bytes(rpos_b),
            POS: bytes(pos_b), PREV: bytes(prev_b),
            ST_ARR: st_arr_b, TR_ST: bytes(tr_b), INIT_D: bytes(init_db), ENTS: bytes(ents_b),
        }
        return CS, SIM, REF_B1, TR_ST, POS, PREV, INIT_D, n_parts, mem

    def s_tls(side, addr, gx, sx, gs0, ss0, rd, wr, log):
        sx(0, 0)

    for mode in (0, 1, 2, 3):
        for upd_prev in (0, 1):
            for elap_case in ("zero", "mid", "done"):
                for s0_val in (0.0, 0.5, 1.0):
                    if mode == 0 and (upd_prev != 0 or elap_case != "mid"):
                        continue
                    if s0_val == 0.0 and elap_case != "mid":
                        continue
                    CS, SIM, REF_B1, TR_ST, POS, PREV, INIT_D, n_parts, mem = build_transition_mem(mode, elap_case)
                    h.run_both(
                        pc=0x03098C50,
                        x_in={0: CS, 1: SIM, 2: upd_prev},
                        s_in={0: f32(s0_val)},
                        mem_init=mem,
                        check_ranges=[(POS, n_parts * 16), (PREV, n_parts * 16), (INIT_D, n_parts * 4)],
                        stubs={0x02f86e40: s_tls},
                        label=f"03098c50_m{mode}_u{upd_prev}_{elap_case}_s{s0_val}",
                    )
                    n += 1

    # Explicitly test all 4 template entrypoints (0x03098ce0, 0x03099110, 0x03099510, 0x03099940)
    for t_pc in (0x03098CE0, 0x03099110, 0x03099510, 0x03099940):
        for mode in (1, 2, 3):
            CS, SIM, REF_B1, TR_ST, POS, PREV, INIT_D, n_parts, mem = build_transition_mem(mode, "mid")
            h.run_both(
                pc=t_pc,
                x_in={0: CS, 1: SIM, 2: REF_B1, 3: TR_ST},
                s_in={0: f32(0.65)},
                mem_init=mem,
                check_ranges=[(POS, n_parts * 16), (PREV, n_parts * 16), (INIT_D, n_parts * 4)],
                stubs={0x02f86e40: s_tls},
                label=f"{t_pc:#x}_m{mode}",
            )
            n += 1
    return n


# ============================================================================
# 13. Wave F Tests: 0x030c37a0 (hclBendStiffnessConstraintSet)
# ============================================================================

def test_030c37a0_bend_stiffness(h: Harness) -> int:
    rng = random.Random(2013)
    n = 0
    for use_rest in (0, 1):
        for clamp_curv in (0, 1):
            for n_links, degen, s0_val in [(0, False, 1.0), (1, True, 0.5), (6, False, 0.75), (12, True, 1.0), (4, False, 0.0)]:
                CS    = HEAP_BASE + 0x1000
                SIM   = HEAP_BASE + 0x1200
                SETUP = HEAP_BASE + 0x1300
                POS   = HEAP_BASE + 0x2000
                PDATA = HEAP_BASE + 0x2400
                LINKS = HEAP_BASE + 0x3000

                n_parts = 16
                cs_b = bytearray(0x60)
                struct.pack_into("<Q", cs_b, 0x28, LINKS)
                struct.pack_into("<i", cs_b, 0x30, n_links)
                struct.pack_into("<f", cs_b, 0x38, f32(1.2))
                cs_b[0x3C] = clamp_curv
                cs_b[0x3D] = use_rest

                sim_b = bytearray(0x60)
                struct.pack_into("<Q", sim_b, 0x18, SETUP)
                struct.pack_into("<Q", sim_b, 0x20, POS)
                setup_b = bytearray(0x60)
                struct.pack_into("<Q", setup_b, 0x40, PDATA)

                pos_b = bytearray(n_parts * 16)
                pdata_b = bytearray(n_parts * 16)
                for p in range(n_parts):
                    if degen and p < 4:
                        struct.pack_into("<4f", pos_b, p * 16, f32(p * 0.5), 0.0, 0.0, 1.0)
                    else:
                        struct.pack_into("<4f", pos_b, p * 16, *[f32(rng.uniform(-2.5, 2.5)) for _ in range(4)])
                    struct.pack_into("<4f", pdata_b, p * 16, 1.0, 0.0 if p == 0 else f32(rng.uniform(0.3, 2.0)), 0.1, 0.2)

                links_b = bytearray(max(1, n_links) * 32)
                for li in range(n_links):
                    off = li * 32
                    if degen and li == 0:
                        ia, ib, ic, id_ = 0, 1, 2, 3
                    else:
                        ia = (li * 2) % n_parts
                        ib = (ia + 1) % n_parts
                        ic = (ia + 2) % n_parts
                        id_ = (ia + 3) % n_parts
                    struct.pack_into("<4f", links_b, off + 0,
                                     f32(rng.uniform(0.1, 0.9)), f32(rng.uniform(0.1, 0.9)),
                                     f32(rng.uniform(0.1, 0.9)), f32(rng.uniform(0.1, 0.9)))
                    struct.pack_into("<ff", links_b, off + 16, f32(rng.uniform(0.2, 0.95)), f32(rng.uniform(-0.8, 0.8)))
                    struct.pack_into("<4H", links_b, off + 24, ia, ib, ic, id_)

                def s_tls(side, addr, gx, sx, gs0, ss0, rd, wr, log):
                    sx(0, 0)

                h.run_both(
                    pc=0x030C37A0,
                    x_in={0: CS, 1: SIM},
                    s_in={0: f32(s0_val)},
                    mem_init={
                        0x04aa4f90: struct.pack("<H", 14),
                        CS: bytes(cs_b), SIM: bytes(sim_b), SETUP: bytes(setup_b),
                        POS: bytes(pos_b), PDATA: bytes(pdata_b), LINKS: bytes(links_b),
                    },
                    check_ranges=[(POS, n_parts * 16)],
                    stubs={0x02f86e40: s_tls},
                    label=f"030c37a0_r{use_rest}_c{clamp_curv}_n{n_links}_d{int(degen)}_s{s0_val}",
                )
                n += 1
    return n


# ============================================================================
# 14. Wave F Tests: 0x030a2d30 (hclBendLinkConstraintSet)
# ============================================================================

def test_030a2d30_bend_link(h: Harness) -> int:
    rng = random.Random(2014)
    n = 0
    for n_links, degen, s0_val in [(0, False, 1.0), (1, True, 0.5), (10, False, 0.8), (16, True, 1.0), (5, False, 0.0)]:
        CS    = HEAP_BASE + 0x1000
        SIM   = HEAP_BASE + 0x1200
        SETUP = HEAP_BASE + 0x1300
        POS   = HEAP_BASE + 0x2000
        PDATA = HEAP_BASE + 0x2400
        LINKS = HEAP_BASE + 0x3000

        n_parts = 14
        cs_b = bytearray(0x50)
        struct.pack_into("<Q", cs_b, 0x28, LINKS)
        struct.pack_into("<i", cs_b, 0x30, n_links)

        sim_b = bytearray(0x60)
        struct.pack_into("<Q", sim_b, 0x18, SETUP)
        struct.pack_into("<Q", sim_b, 0x20, POS)
        setup_b = bytearray(0x60)
        struct.pack_into("<Q", setup_b, 0x40, PDATA)

        pos_b = bytearray(n_parts * 16)
        pdata_b = bytearray(n_parts * 16)
        for p in range(n_parts):
            if degen and p < 2:
                struct.pack_into("<4f", pos_b, p * 16, 1.0, -1.0, 0.5, 1.0)
            else:
                struct.pack_into("<4f", pos_b, p * 16, *[f32(rng.uniform(-2.0, 2.0)) for _ in range(4)])
            struct.pack_into("<4f", pdata_b, p * 16, 1.0, 0.0 if p == 0 else f32(rng.uniform(0.3, 2.0)), 0.1, 0.2)

        links_b = bytearray(max(1, n_links) * 20)
        for li in range(n_links):
            off = li * 20
            ia = 0 if (degen and li == 0) else (li % n_parts)
            ib = 1 if (degen and li == 0) else ((li * 3 + 1) % n_parts)
            bmin = f32(rng.uniform(0.1, 1.2))
            smax = f32(bmin + rng.uniform(0.2, 2.0))
            struct.pack_into("<HHffff", links_b, off, ia, ib,
                             bmin, smax, f32(rng.uniform(0.1, 0.9)), f32(rng.uniform(0.1, 0.9)))

        def s_tls(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            sx(0, 0)

        h.run_both(
            pc=0x030A2D30,
            x_in={0: CS, 1: SIM},
            s_in={0: f32(s0_val)},
            mem_init={
                0x04aa4f90: struct.pack("<H", 14),
                CS: bytes(cs_b), SIM: bytes(sim_b), SETUP: bytes(setup_b),
                POS: bytes(pos_b), PDATA: bytes(pdata_b), LINKS: bytes(links_b),
            },
            check_ranges=[(POS, n_parts * 16)],
            stubs={0x02f86e40: s_tls},
            label=f"030a2d30_n{n_links}_d{int(degen)}_s{s0_val}",
        )
        n += 1
    return n


# ============================================================================
# 15. Wave F Tests: 0x02f614b0 (PhiveCloth coupled-cloth matrix, REAL 0x02f63040)
# ============================================================================

def test_02f614b0_couple_mtx(h: Harness) -> int:
    n = 0
    SELF   = HEAP_BASE + 0x1000
    OWNER  = HEAP_BASE + 0x1100
    OUT_M  = HEAP_BASE + 0x1200
    SP50   = HEAP_BASE + 0x1300
    SP28   = HEAP_BASE + 0x1380
    SP38   = HEAP_BASE + 0x1400
    SP38A  = HEAP_BASE + 0x1420
    SOBJ   = HEAP_BASE + 0x1440
    SVTBL  = HEAP_BASE + 0x1480
    OP50   = HEAP_BASE + 0x1600
    OP28   = HEAP_BASE + 0x1680
    OP38   = HEAP_BASE + 0x1700
    OP38A  = HEAP_BASE + 0x1720
    OOBJ   = HEAP_BASE + 0x1740
    OVTBL  = HEAP_BASE + 0x1780

    STUB_SV70 = STUB_BASE + 0x510
    STUB_OV70 = STUB_BASE + 0x520

    def make_rot_scale_mat(sx, sy, sz, yaw, pitch, tx, ty, tz):
        cy, sy_ = math.cos(yaw), math.sin(yaw)
        cp, sp_ = math.cos(pitch), math.sin(pitch)
        return [
            f32(cy * sx),         f32(-sy_ * cp * sy), f32(sy_ * sp_ * sz),  f32(tx),
            f32(sy_ * sx),        f32(cy * cp * sy),   f32(-cy * sp_ * sz),  f32(ty),
            f32(0.0),             f32(sp_ * sy),       f32(cp * sz),         f32(tz),
        ]

    cases = [
        ("no_owner_unit",          False, True,  True,  make_rot_scale_mat(1, 1, 1, 0.3, -0.2, 1, 2, 3), None),
        ("no_owner_scaled",        False, True,  True,  make_rot_scale_mat(1.5, 0.7, 2.0, 0.5, 0.4, -1, 3, 2), None),
        ("owner_p50_null",         True,  False, True,  make_rot_scale_mat(1, 1, 1, 0.0, 0.0, 0, 0, 0), None),
        ("self_p50_null",          False, True,  False, make_rot_scale_mat(1, 1, 1, 0.0, 0.0, 0, 0, 0), None),
        ("both_unit",              True,  True,  True,  make_rot_scale_mat(1, 1, 1, 0.4, -0.5, 2, -1, 3),
                                                        make_rot_scale_mat(1, 1, 1, -0.7, 0.2, -3, 1, 4)),
        ("owner_scaled_self_unit", True,  True,  True,  make_rot_scale_mat(1, 1, 1, 0.2, 0.3, 1, 1, 1),
                                                        make_rot_scale_mat(1.8, 0.6, 1.2, -0.4, 0.6, 2, -2, 0.5)),
        ("both_scaled_1",          True,  True,  True,  make_rot_scale_mat(0.8, 1.3, 0.9, 1.1, -0.3, -2, 4, 1),
                                                        make_rot_scale_mat(1.4, 0.75, 1.6, 0.6, 0.8, 3, -1, -2)),
        ("both_scaled_2",          True,  True,  True,  make_rot_scale_mat(2.2, 2.2, 2.2, -1.2, 0.9, 0.5, -0.5, 2.5),
                                                        make_rot_scale_mat(0.5, 1.5, 0.8, 0.9, -1.1, -1.5, 2.5, 0.0)),
    ]

    # Scratch Unicorn instance to run REAL ARM64 0x02f63040 on C fallback
    mu2 = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    mu2.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
    mu2.mem_map(RET_LR, 0x1000, UC_PROT_ALL)
    mu2.mem_write(RET_LR, ARM64_RET_INSN)
    mu2.mem_map(MAIN_BASE, h.main_img_size, UC_PROT_ALL)
    mu2.mem_write(MAIN_BASE, h.main_img_clean)
    mu2.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
    mu2.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

    for name, has_owner, owner_ok, self_ok, smat, omat in cases:
        self_b  = bytearray(0x60)
        owner_b = bytearray(0x60)
        sp50_b  = bytearray(0x40)
        sp28_b  = bytearray(0x50)
        op50_b  = bytearray(0x40)
        op28_b  = bytearray(0x50)
        if self_ok:
            struct.pack_into("<Q", self_b, 0x50, SP50)
            struct.pack_into("<Q", sp50_b, 0x28, SP28)
            struct.pack_into("<Q", sp28_b, 0x38, SP38)
        if has_owner and owner_ok:
            struct.pack_into("<Q", owner_b, 0x50, OP50)
            struct.pack_into("<Q", op50_b, 0x28, OP28)
            struct.pack_into("<Q", op28_b, 0x38, OP38)

        svt_b = bytearray(0x80)
        ovt_b = bytearray(0x80)
        struct.pack_into("<Q", svt_b, 0x70, STUB_SV70)
        struct.pack_into("<Q", ovt_b, 0x70, STUB_OV70)

        def make_v70(mat):
            def _s(side, addr, gx, sx, gs0, ss0, rd, wr, log):
                wr(gx(1), struct.pack("<12f", *mat))
            return _s

        def s_02f63040(side, addr, gx, sx, gs0, ss0, rd, wr, log):
            dst_va, src_va, inv_f = gx(1), gx(2), gx(3)
            mu2.mem_write(src_va, rd(src_va, 48))
            mu2.mem_write(dst_va, rd(dst_va, 48))
            mu2.reg_write(UC_ARM64_REG_SP, STACK_BASE + 0x8000)
            mu2.reg_write(UC_ARM64_REG_X30, RET_LR)
            mu2.reg_write(UC_ARM64_REG_X1, dst_va)
            mu2.reg_write(UC_ARM64_REG_X2, src_va)
            mu2.reg_write(UC_ARM64_REG_X3, inv_f)
            mu2.emu_start(0x02F63040, RET_LR)
            wr(dst_va, bytes(mu2.mem_read(dst_va, 48)))
            sx(0, mu2.reg_read(UC_ARM64_REG_X0))

        h.run_both(
            pc=0x02F614B0,
            x_in={0: SELF, 1: OUT_M, 2: OWNER if has_owner else 0},
            s_in={},
            mem_init={
                SELF: bytes(self_b), OWNER: bytes(owner_b), OUT_M: bytes([0xAA] * 48),
                SP50: bytes(sp50_b), SP28: bytes(sp28_b),
                SP38: struct.pack("<Q", SP38A), SP38A: struct.pack("<Q", SOBJ),
                SOBJ: struct.pack("<Q", SVTBL), SVTBL: bytes(svt_b),
                OP50: bytes(op50_b), OP28: bytes(op28_b),
                OP38: struct.pack("<Q", OP38A), OP38A: struct.pack("<Q", OOBJ),
                OOBJ: struct.pack("<Q", OVTBL), OVTBL: bytes(ovt_b),
            },
            check_ranges=[(OUT_M, 48)],
            stubs={STUB_SV70: make_v70(smat), STUB_OV70: make_v70(omat or smat), 0x02F63040: s_02f63040},
            check_x0=True,
            label=f"02f614b0/{name}",
        )
        n += 1
    return n


# ============================================================================
# 16. Wave F Native-Buffer (_nb) Unicorn 0-ULP Tests:
#     - All 4 new _nb constraints (0x030b59a0 StretchLink, 0x03098c50 Transition,
#       0x030c37a0 BendStiffness, 0x030a2d30 BendLink) — ZERO nb flush!
#     - All 3 new _nb colliders (Sphere 0x0312f6a0, Plane 0x0312dc90,
#       TaperedCapsule 0x031282f0) across counts 0..49 + degenerate/layered fallback!
# ============================================================================

WAVE_F_NB_HARNESS_C = r"""
#include <math.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"
#include "game_hot_hle.h"
#include "game_hot_hle_t17_cloth.h"
#include "game_hot_hle_t20_cloth2.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;
void test_nb_set_cb(GuestCallCb cb) { g_cb = cb; }
void guest_call(Cpu *c, uint64_t addr) { if (g_cb) g_cb(c, addr); }

uint32_t test_nb_run_solve(Cpu *c, uint32_t sim_data, uint32_t setup_data,
                           uint32_t pos_va, uint32_t prev_va, uint32_t pdata_va, uint32_t n_parts) {
    g_guest_base = c->mem;
    ClothNativeBuf nb;
    cloth_nbuf_load_all(c->mem, &nb, sim_data, setup_data, pos_va, prev_va, pdata_va, n_parts);
    hle_game_03124910_nb(c, &nb);
    uint32_t still_valid = nb.valid;
    cloth_nbuf_flush(c->mem, &nb);
    return still_valid;
}

uint32_t test_nb_run_collide_cols(Cpu *c, uint32_t sim_data, uint32_t setup_data,
                                  uint32_t pos_va, uint32_t prev_va, uint32_t pdata_va, uint32_t n_parts) {
    g_guest_base = c->mem;
    ClothNativeBuf nb;
    cloth_nbuf_load_all(c->mem, &nb, sim_data, setup_data, pos_va, prev_va, pdata_va, n_parts);
    hle_game_03125c50_nb(c, &nb);
    uint32_t still_valid = nb.valid;
    cloth_nbuf_flush(c->mem, &nb);
    return still_valid;
}
"""


def test_wave_f_nb_unicorn(main_nso: Path, tmp_dir: Path) -> int:
    from unicorn.arm64_const import UC_ARM64_REG_PC
    harness_c = tmp_dir / "wave_f_nb.c"
    harness_c.write_text(WAVE_F_NB_HARNESS_C)
    so_path = tmp_dir / "libwave_f_nb.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE",
        "-DCLOTH_CHAIN_TEST",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t17_cloth.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t20_cloth2.c"),
        str(harness_c),
        "-lm",
        "-o", str(so_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("WAVE F NB COMPILE FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    lib = ctypes.CDLL(str(so_path))
    lib.test_nb_set_cb.argtypes = [GUEST_CALL_CB]
    for fn_name in ("test_nb_run_solve", "test_nb_run_collide_cols"):
        fn = getattr(lib, fn_name)
        fn.argtypes = [ctypes.POINTER(Cpu), ctypes.c_uint32, ctypes.c_uint32,
                       ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32]
        fn.restype = ctypes.c_uint32

    img, img_sz = load_relocated_nso(main_nso, MAIN_BASE)
    arena = (ctypes.c_uint8 * ARENA_SIZE)()
    ctypes.memmove(ctypes.addressof(arena) + MAIN_BASE, img, img_sz)
    ms_key_va = struct.unpack_from("<Q", img, 0x0432A848 - MAIN_BASE)[0]
    mem_key_va = struct.unpack_from("<Q", img, 0x04329EF8 - MAIN_BASE)[0]
    mem_rtr_va = struct.unpack_from("<Q", img, 0x04329F00 - MAIN_BASE)[0]

    def run_uc_real(pc, x_in, s_in, mem_init, extra_stubs=None):
        mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        mu.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
        mu.mem_write(RET_LR, ARM64_RET_INSN)
        mu.mem_map(MAIN_BASE, img_sz, UC_PROT_ALL)
        mu.mem_write(MAIN_BASE, img)
        mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        mu.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)
        for va, bs in mem_init.items():
            mu.mem_write(va, bs)
        stubs = dict(extra_stubs or {})
        def on_code(m_uc, addr, size, _u):
            if addr in stubs:
                stubs[addr](m_uc)
                m_uc.reg_write(UC_ARM64_REG_PC, m_uc.reg_read(UC_ARM64_REG_X30))
        if stubs:
            mu.hook_add(UC_HOOK_CODE, on_code)
        mu.reg_write(UC_ARM64_REG_SP, STACK_BASE + STACK_SIZE - 0x400)
        mu.reg_write(UC_ARM64_REG_X30, RET_LR)
        for k, v in x_in.items():
            mu.reg_write(UC_XREGS[k], v)
        if 0 in s_in:
            mu.reg_write(UC_ARM64_REG_Q0, f32_bits(s_in[0]))
        mu.emu_start(pc, RET_LR)
        return mu

    rng = random.Random(2016)
    total_cases = 0

    # --- PART A: _nb Constraint Solvers inside hle_game_03124910_nb ---
    # All 4 new constraint types run back-to-back inside 0x03124910 with ZERO nb flushes!
    for case_i in range(4):
        OP      = HEAP_BASE + 0x0100
        CTX     = HEAP_BASE + 0x0200
        SIM     = HEAP_BASE + 0x0300
        SETUP   = HEAP_BASE + 0x0700
        CFG_OBJ = HEAP_BASE + 0x0A00
        MAP1    = HEAP_BASE + 0x0C00
        CFG_VAL = HEAP_BASE + 0x0D00
        MAP2    = HEAP_BASE + 0x0E00
        OP_CFG  = HEAP_BASE + 0x0F00
        CFG_ARR = HEAP_BASE + 0x1000
        LST_ARR = HEAP_BASE + 0x1100
        DISP_O  = HEAP_BASE + 0x1200
        FN_TBL  = HEAP_BASE + 0x1300
        BUFS    = HEAP_BASE + 0x1400
        REF_B   = HEAP_BASE + 0x1500
        RPOS    = HEAP_BASE + 0x1700
        POS     = HEAP_BASE + 0x2000
        PREV    = HEAP_BASE + 0x2400
        PDATA   = HEAP_BASE + 0x2800
        CS_ARR  = HEAP_BASE + 0x2C00
        CS_SL   = HEAP_BASE + 0x2D00
        CS_TR   = HEAP_BASE + 0x2E00
        CS_BS   = HEAP_BASE + 0x2F00
        CS_BL   = HEAP_BASE + 0x3000
        VT_SL   = HEAP_BASE + 0x3100
        VT_TR   = HEAP_BASE + 0x3180
        VT_BS   = HEAP_BASE + 0x3200
        VT_BL   = HEAP_BASE + 0x3280
        SL_DAT  = HEAP_BASE + 0x3400
        TR_ENTS = HEAP_BASE + 0x3600
        TR_SARR = HEAP_BASE + 0x3700
        TR_ST   = HEAP_BASE + 0x3800
        INIT_D  = HEAP_BASE + 0x3900
        BS_DAT  = HEAP_BASE + 0x3A00
        BL_DAT  = HEAP_BASE + 0x3C00

        n_parts = 12
        pos_b   = bytearray(n_parts * 16)
        prev_b  = bytearray(n_parts * 16)
        rpos_b  = bytearray(n_parts * 16)
        pdata_b = bytearray(n_parts * 16)
        init_db = bytearray(n_parts * 4)
        for p in range(n_parts):
            struct.pack_into("<4f", pos_b, p * 16, *[f32(rng.uniform(-2, 2)) for _ in range(4)])
            struct.pack_into("<4f", prev_b, p * 16, *[f32(rng.uniform(-2, 2)) for _ in range(4)])
            struct.pack_into("<4f", rpos_b, p * 16, *[f32(rng.uniform(-2, 2)) for _ in range(4)])
            struct.pack_into("<4f", pdata_b, p * 16, 1.0, 0.0 if p == 0 else f32(rng.uniform(0.4, 2.0)), 0.1, 0.2)
            struct.pack_into("<f", init_db, p * 4, f32(rng.uniform(0.3, 1.8)))

        # StretchLink (0x030b59a0)
        sl_b = bytearray(6 * 12)
        for k in range(6):
            struct.pack_into("<HHff", sl_b, k * 12, k, (k + 2) % n_parts, f32(rng.uniform(0.3, 1.5)), f32(rng.uniform(0.3, 0.95)))
        cs_sl_b = bytearray(0x40)
        struct.pack_into("<Q", cs_sl_b, 0x00, VT_SL)
        struct.pack_into("<Q", cs_sl_b, 0x28, SL_DAT)
        struct.pack_into("<i", cs_sl_b, 0x30, 6)
        vt_sl_b = bytearray(0x48)
        struct.pack_into("<Q", vt_sl_b, 0x38, 0x030B59A0)

        # Transition (0x03098c50)
        tr_ents_b = bytearray(6 * 16)
        for k in range(6):
            struct.pack_into("<HHfff", tr_ents_b, k * 16, k, (k + 4) % n_parts, f32(0.05 * k), f32(0.05 * k), f32(1.2))
        cs_tr_b = bytearray(0x60)
        struct.pack_into("<Q", cs_tr_b, 0x00, VT_TR)
        struct.pack_into("<I", cs_tr_b, 0x20, 777)
        struct.pack_into("<Q", cs_tr_b, 0x28, TR_ENTS)
        struct.pack_into("<i", cs_tr_b, 0x30, 6)
        struct.pack_into("<f", cs_tr_b, 0x38, f32(0.5))
        struct.pack_into("<f", cs_tr_b, 0x40, f32(0.4))
        struct.pack_into("<i", cs_tr_b, 0x48, 0)
        vt_tr_b = bytearray(0x48)
        struct.pack_into("<Q", vt_tr_b, 0x38, 0x03098C50)
        tr_st_b = bytearray(0x60)
        struct.pack_into("<Q", tr_st_b, 0x18, INIT_D)
        struct.pack_into("<f", tr_st_b, 0x28, f32(0.22))
        struct.pack_into("<I", tr_st_b, 0x40, (case_i % 3) + 1)

        # BendStiffness (0x030c37a0)
        bs_b = bytearray(4 * 32)
        for k in range(4):
            struct.pack_into("<4fff4H", bs_b, k * 32,
                             f32(0.4), f32(0.5), f32(0.3), f32(0.6),
                             f32(0.6), f32(0.25), k, (k + 1) % n_parts, (k + 2) % n_parts, (k + 3) % n_parts)
        cs_bs_b = bytearray(0x48)
        struct.pack_into("<Q", cs_bs_b, 0x00, VT_BS)
        struct.pack_into("<Q", cs_bs_b, 0x28, BS_DAT)
        struct.pack_into("<i", cs_bs_b, 0x30, 4)
        struct.pack_into("<f", cs_bs_b, 0x38, f32(1.0))
        cs_bs_b[0x3C] = case_i & 1
        cs_bs_b[0x3D] = (case_i >> 1) & 1
        vt_bs_b = bytearray(0x48)
        struct.pack_into("<Q", vt_bs_b, 0x38, 0x030C37A0)

        # BendLink (0x030a2d30)
        bl_b = bytearray(6 * 20)
        for k in range(6):
            struct.pack_into("<HHffff", bl_b, k * 20, k, (k + 3) % n_parts, f32(0.4), f32(1.6), f32(0.5), f32(0.6))
        cs_bl_b = bytearray(0x40)
        struct.pack_into("<Q", cs_bl_b, 0x00, VT_BL)
        struct.pack_into("<Q", cs_bl_b, 0x28, BL_DAT)
        struct.pack_into("<i", cs_bl_b, 0x30, 6)
        vt_bl_b = bytearray(0x48)
        struct.pack_into("<Q", vt_bl_b, 0x38, 0x030A2D30)

        # Wire 0x03124910 config executing all 4 constraint sets [0, 1, 2, 3] for 2 iterations
        op_b = bytearray(0x80)
        struct.pack_into("<I", op_b, 32, 100)
        struct.pack_into("<Q", op_b, 80, CFG_ARR)

        sim_b = bytearray(0x2A0)
        struct.pack_into("<Q", sim_b, 0x18, SETUP)
        struct.pack_into("<Q", sim_b, 0x20, POS)
        struct.pack_into("<Q", sim_b, 0x30, PREV)
        struct.pack_into("<I", sim_b, 0x140, 0)         # prep_fn idx 0 -> 0x03085d30 (returns 1.0f!)
        struct.pack_into("<f", sim_b, 0x144, f32(1.0))
        struct.pack_into("<f", sim_b, 0x148, f32(1.0))
        struct.pack_into("<Q", sim_b, 0x158, TR_SARR)
        struct.pack_into("<i", sim_b, 0x160, 1)
        struct.pack_into("<Q", sim_b, 0x270, CFG_OBJ)
        struct.pack_into("<Q", sim_b, 0x278, DISP_O)

        setup_b = bytearray(0xA0)
        struct.pack_into("<Q", setup_b, 0x40, PDATA)
        struct.pack_into("<I", setup_b, 0x48, n_parts)
        struct.pack_into("<Q", setup_b, 0x88, CS_ARR)

        cfg_obj_b = bytearray(0x160)
        struct.pack_into("<Q", cfg_obj_b, 0x20, BUFS)
        struct.pack_into("<Q", cfg_obj_b, 136, MAP1)
        struct.pack_into("<i", cfg_obj_b, 144, 1)
        struct.pack_into("<I", cfg_obj_b, 308, 42)

        cfg_val_b = bytearray(0x40)
        struct.pack_into("<Q", cfg_val_b, 32, MAP2)
        struct.pack_into("<i", cfg_val_b, 40, 1)

        op_cfg_b = bytearray(0x40)
        struct.pack_into("<Q", op_cfg_b, 24, OP)
        struct.pack_into("<i", op_cfg_b, 36, 0)
        struct.pack_into("<i", op_cfg_b, 40, 1)

        cfg_ent_b = bytearray(48)
        struct.pack_into("<Q", cfg_ent_b, 8, LST_ARR)
        struct.pack_into("<i", cfg_ent_b, 16, 4)
        cfg_ent_b[40] = 1
        cfg_ent_b[41] = 2 # 2 iterations across all 4 constraints!
        cfg_ent_b[43] = case_i & 1 # upd_prev

        ref_b = bytearray(0x120)
        struct.pack_into("<Q", ref_b, 0x18, RPOS)
        ref_b[0x24] = 16
        struct.pack_into("<4f", ref_b, 0x90, 1, 0, 0, 0)
        struct.pack_into("<4f", ref_b, 0xA0, 0, 1, 0, 0)
        struct.pack_into("<4f", ref_b, 0xB0, 0, 0, 1, 0)
        struct.pack_into("<4f", ref_b, 0xC0, 0, 0, 0, 1)

        disp_b = bytearray(0x30)
        struct.pack_into("<Q", disp_b, 24, FN_TBL)

        mem_init = {
            ms_key_va: struct.pack("<H", 7),
            OP: bytes(op_b), CTX: bytes(0x40), SIM: bytes(sim_b), SETUP: bytes(setup_b),
            CFG_OBJ: bytes(cfg_obj_b),
            MAP1: struct.pack("<IIQ", 42, 0, CFG_VAL),
            CFG_VAL: bytes(cfg_val_b),
            MAP2: struct.pack("<IIQ", 100, 0, OP_CFG),
            OP_CFG: bytes(op_cfg_b),
            CFG_ARR: bytes(cfg_ent_b),
            LST_ARR: struct.pack("<4i", 0, 1, 2, 3),
            DISP_O: bytes(disp_b), FN_TBL: struct.pack("<Q", 0x03085D30),
            BUFS: struct.pack("<Q", REF_B), REF_B: bytes(ref_b),
            RPOS: bytes(rpos_b), POS: bytes(pos_b), PREV: bytes(prev_b), PDATA: bytes(pdata_b),
            CS_ARR: struct.pack("<4Q", CS_SL, CS_TR, CS_BS, CS_BL),
            CS_SL: bytes(cs_sl_b), CS_TR: bytes(cs_tr_b), CS_BS: bytes(cs_bs_b), CS_BL: bytes(cs_bl_b),
            VT_SL: bytes(vt_sl_b), VT_TR: bytes(vt_tr_b), VT_BS: bytes(vt_bs_b), VT_BL: bytes(vt_bl_b),
            SL_DAT: bytes(sl_b), TR_ENTS: bytes(tr_ents_b),
            TR_SARR: struct.pack("<IIQ", 777, 0, TR_ST), TR_ST: bytes(tr_st_b), INIT_D: bytes(init_db),
            BS_DAT: bytes(bs_b), BL_DAT: bytes(bl_b),
        }

        def uc_tls(m_uc):
            m_uc.reg_write(UC_ARM64_REG_X0, 0)
        def uc_noop(m_uc):
            pass

        # Run REAL ARM64 0x03124910 (calls REAL 0x030b59a0, 0x03098c50, 0x030c37a0, 0x030a2d30!)
        dt_val = f32(1.0 / 30.0)
        mu = run_uc_real(0x03124910, {0: OP, 1: CTX, 2: SIM, 3: 0}, {0: dt_val}, mem_init,
                         extra_stubs={0x02F86E40: uc_tls, 0x03126070: uc_noop})
        uc_pos  = bytes(mu.mem_read(POS, n_parts * 16))
        uc_prev = bytes(mu.mem_read(PREV, n_parts * 16))

        # Run C _nb solver
        ctypes.memset(ctypes.addressof(arena) + HEAP_BASE, 0, HEAP_SIZE)
        for va, bs in mem_init.items():
            ctypes.memmove(ctypes.addressof(arena) + va, bs, len(bs))
        c_calls = []

        @GUEST_CALL_CB
        def c_cb_solve(c_ptr, addr):
            if addr == 0x02F86E40:
                c_ptr.contents.x[0] = 0
                return
            if addr == 0x03126070:
                return
            c_calls.append(hex(addr))

        lib.test_nb_set_cb(c_cb_solve)
        cpu = Cpu()
        cpu.mem = ctypes.addressof(arena)
        cpu.sp = STACK_BASE + STACK_SIZE - 0x400
        cpu.x[0], cpu.x[1], cpu.x[2], cpu.x[3] = OP, CTX, SIM, 0
        bs0 = struct.pack("<I", f32_bits(dt_val)) + b"\x00" * 12
        for j in range(16):
            cpu.v[0].b[j] = bs0[j]
        still_valid = lib.test_nb_run_solve(ctypes.byref(cpu), SIM, SETUP, POS, PREV, PDATA, n_parts)
        assert still_valid == 1, f"Wave F _nb solve case {case_i} flushed ClothNativeBuf! calls={c_calls}"
        assert c_calls == [], f"Wave F _nb solve case {case_i} fell back to guest: {c_calls}"
        c_pos  = ctypes.string_at(ctypes.addressof(arena) + POS, n_parts * 16)
        c_prev = ctypes.string_at(ctypes.addressof(arena) + PREV, n_parts * 16)
        assert uc_pos == c_pos, f"Wave F _nb solve case {case_i} POS mismatch!"
        assert uc_prev == c_prev, f"Wave F _nb solve case {case_i} PREV mismatch!"
        total_cases += 1

    # --- PART B: _nb Non-Capsule Colliders (Sphere, Plane, TaperedCapsule) inside hle_game_03125c50_nb ---
    col_specs = []
    for stype in (0, 1, 3):
        for n_parts in (0, 1, 7, 15, 16, 17, 32, 33, 49):
            col_specs.append((stype, n_parts, 0, False, False))
        col_specs.append((stype, 21, 1, False, False))
    col_specs.append((3, 19, 0, True,  False))  # degenerate TaperedCapsule -> fallback
    col_specs.append((0, 19, 0, False, True))   # layered Sphere -> fallback
    col_specs.append((1, 19, 0, False, True))   # layered Plane -> fallback
    col_specs.append((3, 19, 0, False, True))   # layered TaperedCapsule -> fallback

    for stype, n_parts, ign_mask, degen_taper, is_layered in col_specs:
        SIM    = HEAP_BASE + 0x0200
        SETUP  = HEAP_BASE + 0x0600
        POS    = HEAP_BASE + 0x1000
        PREV   = HEAP_BASE + 0x1800
        PDATA  = HEAP_BASE + 0x2000
        MASKS  = HEAP_BASE + 0x2800
        COLS   = HEAP_BASE + 0x3000
        SHAPE  = HEAP_BASE + 0x3400
        L_SKIP = HEAP_BASE + 0x3800
        L_VAL  = HEAP_BASE + 0x3900
        L_FLG  = HEAP_BASE + 0x3A00
        L_CVAL = HEAP_BASE + 0x3B00
        L_CONT = HEAP_BASE + 0x3C00
        ROUTER = HEAP_BASE + 0x4800
        LIFO_B = HEAP_BASE + 0x5800

        ang1 = rng.uniform(-3.0, 3.0)
        ang2 = rng.uniform(-1.2, 1.2)
        c1, s1 = math.cos(ang1), math.sin(ang1)
        c2, s2 = math.cos(ang2), math.sin(ang2)
        col0 = (f32(c1),       f32(s1),       f32(0.0), 0.0)
        col1 = (f32(-s1 * c2), f32(c1 * c2),  f32(s2),  0.0)
        col2 = (f32(s1 * s2),  f32(-c1 * s2), f32(c2),  0.0)
        tr   = (f32(rng.uniform(-0.5, 0.5)), f32(rng.uniform(-0.5, 0.5)), f32(rng.uniform(-0.5, 0.5)), 1.0)
        lvel = (f32(rng.uniform(-1.0, 1.0)), f32(rng.uniform(-1.0, 1.0)), f32(rng.uniform(-1.0, 1.0)), 0.0)
        avel = (f32(rng.uniform(-1.5, 1.5)), f32(rng.uniform(-1.5, 1.5)), f32(rng.uniform(-1.5, 1.5)), 0.0)

        cb = bytearray(0xA0)
        struct.pack_into("<4f", cb, 0x20, *col0)
        struct.pack_into("<4f", cb, 0x30, *col1)
        struct.pack_into("<4f", cb, 0x40, *col2)
        struct.pack_into("<4f", cb, 0x50, *tr)
        struct.pack_into("<4f", cb, 0x60, *lvel)
        struct.pack_into("<4f", cb, 0x70, *avel)
        struct.pack_into("<f",  cb, 0x80, f32(rng.uniform(0.0, 0.8)))
        struct.pack_into("<Q",  cb, 0x88, SHAPE)
        cb[0x9D] = 1 if is_layered else 0
        cb[0x9E] = 0
        cb[0x9F] = 1

        sb = bytearray(0xA0)
        struct.pack_into("<I", sb, 0x18, stype)
        if stype == 0:
            struct.pack_into("<4f", sb, 0x20, f32(0.1), f32(-0.05), f32(0.08), f32(0.75))
        elif stype == 1:
            struct.pack_into("<4f", sb, 0x20, f32(0.36), f32(0.48), f32(0.80), f32(-0.15))
        elif stype == 3:
            r_sm = f32(0.495) if degen_taper else f32(0.25)
            r_bg = f32(0.500) if degen_taper else f32(0.65)
            struct.pack_into("<4f", sb, 0x20, f32(0.0), f32(-0.45), f32(0.0), 0.0)
            struct.pack_into("<4f", sb, 0x30, f32(0.0), f32(0.55),  f32(0.0), 0.0)
            struct.pack_into("<ff", sb, 0x90, r_sm, r_bg)

        sim_b = bytearray(0x300)
        struct.pack_into("<Q", sim_b, 0x18, SETUP)
        struct.pack_into("<Q", sim_b, 0x20, POS)
        struct.pack_into("<I", sim_b, 0x28, n_parts)
        struct.pack_into("<Q", sim_b, 0x30, PREV)
        struct.pack_into("<I", sim_b, 0x188, 1)
        struct.pack_into("<Q", sim_b, 0x190, COLS)
        struct.pack_into("<Q", sim_b, 0x210, L_CONT)
        struct.pack_into("<Q", sim_b, 0x220, L_CVAL)
        struct.pack_into("<Q", sim_b, 0x228, L_SKIP)
        struct.pack_into("<Q", sim_b, 0x230, L_VAL)
        struct.pack_into("<I", sim_b, 0x26C, 0)

        setup_b = bytearray(0x300)
        struct.pack_into("<Q", setup_b, 0x40, PDATA)
        struct.pack_into("<I", setup_b, 0x48, n_parts)
        struct.pack_into("<I", setup_b, 0xD8, 0 if ign_mask else 1)
        struct.pack_into("<f", setup_b, 0xE0, f32(0.35))
        struct.pack_into("<Q", setup_b, 0xE8, MASKS)
        struct.pack_into("<Q", setup_b, 0x188, L_FLG)

        pos_b   = bytearray(max(1, n_parts) * 16)
        prev_b  = bytearray(max(1, n_parts) * 16)
        pdata_b = bytearray(max(1, n_parts) * 16)
        masks_b = bytearray(max(1, n_parts) * 4)
        lflg_b  = bytearray(max(1, n_parts))
        for p in range(n_parts):
            spread = 2.5 if (p % 5 == 4) else 0.9
            px = f32(tr[0] + rng.uniform(-spread, spread))
            py = f32(tr[1] + rng.uniform(-spread, spread))
            pz = f32(tr[2] + rng.uniform(-spread, spread))
            if p == 0 and stype == 0:
                px, py, pz = tr[0], tr[1], tr[2]
            struct.pack_into("<4f", pos_b, p * 16, px, py, pz, f32(rng.uniform(-1, 1)))
            struct.pack_into("<4f", prev_b, p * 16,
                             f32(px + rng.uniform(-0.1, 0.1)),
                             f32(py + rng.uniform(-0.1, 0.1)),
                             f32(pz + rng.uniform(-0.1, 0.1)), 0.0)
            invm = 0.0 if (p == 1) else f32(rng.uniform(0.5, 2.0))
            rad  = f32(rng.uniform(0.05, 0.35))
            fric = f32(rng.uniform(0.0, 0.8))
            struct.pack_into("<4f", pdata_b, p * 16, 1.0, invm, rad, fric)
            struct.pack_into("<I", masks_b, p * 4, 1 if (p % 4 != 3) else 0)
            lflg_b[p] = 1 if (is_layered and (p % 2 == 0)) else 0

        router_b = bytearray(0x68)
        struct.pack_into("<Q", router_b, 0x10, 0x10000)
        struct.pack_into("<Q", router_b, 0x18, LIFO_B + 0x80)
        struct.pack_into("<Q", router_b, 0x20, LIFO_B + 0x10000)
        struct.pack_into("<Q", router_b, 0x28, LIFO_B)

        dt_val = f32(1.0 / 30.0)
        mem_init = {
            ms_key_va: struct.pack("<H", 7),
            mem_key_va: struct.pack("<H", 8),
            mem_rtr_va: struct.pack("<Q", ROUTER),
            SIM: bytes(sim_b), SETUP: bytes(setup_b),
            POS: bytes(pos_b), PREV: bytes(prev_b), PDATA: bytes(pdata_b),
            MASKS: bytes(masks_b), COLS: bytes(cb), SHAPE: bytes(sb),
            L_SKIP: bytes(max(1, n_parts)), L_VAL: bytes([0xFF] * max(1, n_parts)), L_FLG: bytes(lflg_b),
            L_CVAL: bytes(max(1, n_parts)), L_CONT: bytes(max(1, n_parts) * 0x30),
            ROUTER: bytes(router_b),
        }

        def uc_tls(m_uc):
            k = m_uc.reg_read(UC_ARM64_REG_X0) & 0xFFFF
            m_uc.reg_write(UC_ARM64_REG_X0, ROUTER if k == 8 else 0)
        def uc_warn(m_uc):
            pass
        def uc_memset(m_uc):
            d, v, c_n = m_uc.reg_read(UC_ARM64_REG_X0), m_uc.reg_read(UC_ARM64_REG_X1) & 0xFF, m_uc.reg_read(UC_ARM64_REG_X2)
            if c_n:
                m_uc.mem_write(d, bytes([v]) * c_n)
            m_uc.reg_write(UC_ARM64_REG_X0, d)
        def uc_memcpy(m_uc):
            d, s, c_n = m_uc.reg_read(UC_ARM64_REG_X0), m_uc.reg_read(UC_ARM64_REG_X1), m_uc.reg_read(UC_ARM64_REG_X2)
            if c_n:
                m_uc.mem_write(d, bytes(m_uc.mem_read(s, c_n)))
            m_uc.reg_write(UC_ARM64_REG_X0, d)

        flag2 = 0 if is_layered else 1
        mu = run_uc_real(
            0x03125C50,
            {0: SIM, 1: 1, 2: flag2, 3: 0},
            {0: dt_val},
            mem_init,
            extra_stubs={0x02F86E40: uc_tls, 0x0320E440: uc_memset, 0x0320E430: uc_memcpy, 0x02F829D0: uc_warn, 0x02F6CCF0: uc_warn, 0x02F8D030: uc_warn, 0x02F855F0: uc_warn, 0x02F8D0C0: uc_warn},
        )
        uc_pos  = bytes(mu.mem_read(POS, max(1, n_parts) * 16))
        uc_prev = bytes(mu.mem_read(PREV, max(1, n_parts) * 16))

        ctypes.memset(ctypes.addressof(arena) + HEAP_BASE, 0, HEAP_SIZE)
        for va, bs in mem_init.items():
            ctypes.memmove(ctypes.addressof(arena) + va, bs, len(bs))
        fallback_calls = []

        @GUEST_CALL_CB
        def c_cb_col(c_ptr, addr):
            if addr == 0x02F86E40:
                k = c_ptr.contents.x[0] & 0xFFFF
                c_ptr.contents.x[0] = ROUTER if k == 8 else 0
                return
            fallback_calls.append(hex(addr))
            cur_mem = dict(mem_init)
            cur_mem[POS]  = ctypes.string_at(ctypes.addressof(arena) + POS, max(1, n_parts) * 16)
            cur_mem[PREV] = ctypes.string_at(ctypes.addressof(arena) + PREV, max(1, n_parts) * 16)
            xin = {k: c_ptr.contents.x[k] for k in range(7)}
            s0b = struct.unpack_from("<f", bytes(c_ptr.contents.v[0].b), 0)[0]
            mu_fb = run_uc_real(addr, xin, {0: s0b}, cur_mem,
                                extra_stubs={0x02F86E40: uc_tls, 0x0320E440: uc_memset, 0x0320E430: uc_memcpy, 0x02F829D0: uc_warn, 0x02F6CCF0: uc_warn, 0x02F8D030: uc_warn, 0x02F855F0: uc_warn, 0x02F8D0C0: uc_warn})
            fb_pos  = bytes(mu_fb.mem_read(POS, max(1, n_parts) * 16))
            fb_prev = bytes(mu_fb.mem_read(PREV, max(1, n_parts) * 16))
            ctypes.memmove(ctypes.addressof(arena) + POS, fb_pos, len(fb_pos))
            ctypes.memmove(ctypes.addressof(arena) + PREV, fb_prev, len(fb_prev))

        lib.test_nb_set_cb(c_cb_col)
        cpu = Cpu()
        cpu.mem = ctypes.addressof(arena)
        cpu.sp = STACK_BASE + STACK_SIZE - 0x400
        cpu.x[0], cpu.x[1], cpu.x[2], cpu.x[3] = SIM, 1, flag2, 0
        bs0 = struct.pack("<I", f32_bits(dt_val)) + b"\x00" * 12
        for j in range(16):
            cpu.v[0].b[j] = bs0[j]

        expect_fast = (not is_layered) and (not degen_taper) and (n_parts >= 1)
        still_valid = lib.test_nb_run_collide_cols(ctypes.byref(cpu), SIM, SETUP, POS, PREV, PDATA, n_parts)
        if expect_fast:
            if n_parts >= 1:
                assert still_valid == 1, f"stype={stype} n={n_parts} ign={ign_mask} flushed ClothNativeBuf! fb={fallback_calls}"
            assert fallback_calls == [], f"stype={stype} n={n_parts} ign={ign_mask} fell back to guest: {fallback_calls}"
        else:
            assert len(fallback_calls) == 1, f"Expected fallback for stype={stype} degen={degen_taper} lay={is_layered}, got {fallback_calls}"

        c_pos  = ctypes.string_at(ctypes.addressof(arena) + POS, max(1, n_parts) * 16)
        c_prev = ctypes.string_at(ctypes.addressof(arena) + PREV, max(1, n_parts) * 16)
        if uc_pos != c_pos or uc_prev != c_prev:
            for p in range(n_parts):
                up = struct.unpack_from("<4I", uc_pos, p * 16)
                cp = struct.unpack_from("<4I", c_pos, p * 16)
                if up != cp:
                    raise AssertionError(
                        f"_nb collider stype={stype} n={n_parts} ign={ign_mask} degen={degen_taper} lay={is_layered} "
                        f"POS[{p}] mismatch: UC={[hex(x) for x in up]} vs C={[hex(x) for x in cp]}"
                    )
                uv = struct.unpack_from("<4I", uc_prev, p * 16)
                cv = struct.unpack_from("<4I", c_prev, p * 16)
                if uv != cv:
                    raise AssertionError(
                        f"_nb collider stype={stype} n={n_parts} ign={ign_mask} degen={degen_taper} lay={is_layered} "
                        f"PREV[{p}] mismatch: UC={[hex(x) for x in uv]} vs C={[hex(x) for x in cv]}"
                    )
        total_cases += 1

    return total_cases


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    if not main_nso.exists():
        print(f"ERROR: main NSO not found at {main_nso}")
        sys.exit(1)

    with tempfile.TemporaryDirectory() as tmp:
        lib = compile_host_lib(Path(tmp))
        cnt = lib.test_t20_count()
        pcs = [lib.test_t20_pc(i) for i in range(cnt)]
        print(f"Loaded game_hot_hle_t20_cloth2: {cnt} entries -> {[hex(p) for p in pcs]}")
        assert cnt == 19, f"Expected 19 entries, got {cnt}"

        h = Harness(main_nso, lib)
        suites = [
            ("0x0311ed90 (hclSimulateOperator::operate thunk)", test_0311ed90),
            ("0x02f86e40 (Havok TLS getter)",                   test_02f86e40),
            ("0x03124910 (hclSimulateOperator::solve)",         test_03124910),
            ("0x031877e0 (hclSimulateOperator::integrate)",     test_031877e0),
            ("0x03126500 (hclSimulateOperator capsule driver)", test_03126500),
            ("0x030a94a0 (hclLocalRangeConstraintSet::solve)",  test_030a94a0),
            ("0x03098c50+ (hclTransitionConstraintSet x5)",     test_03098c50_transition),
            ("0x030c37a0 (hclBendStiffnessConstraintSet)",      test_030c37a0_bend_stiffness),
            ("0x030a2d30 (hclBendLinkConstraintSet)",           test_030a2d30_bend_link),
            ("0x03125c50 (hclSimulateOperator::collideCols)",   test_03125c50),
            ("0x03126070 (hclSimulateOperator::collide)",       test_03126070),
            ("0x02f5fa00 (PhiveCloth update wrapper)",          test_02f5fa00),
            ("0x02f614b0 (PhiveCloth coupled-cloth matrix)",    test_02f614b0_couple_mtx),
            ("0x02f61700 (PhiveCloth bone transform leaf)",     test_02f61700),
            ("0x02f49e80 (Phive bone driver cache leaf)",       test_02f49e80),
        ]

        total = 0
        for name, fn in suites:
            c = fn(h)
            total += c
            print(f"  PASS  {name}: {c} cases (0 ULP, 0 RAM diffs)")

        nb_cases = test_wave_f_nb_unicorn(main_nso, Path(tmp))
        total += nb_cases
        print(f"  PASS  Wave F _nb Constraints (Stretch/Trans/BendStiff/BendLink) & _nb Colliders (Sphere/Plane/TaperedCapsule): "
              f"{nb_cases} REAL ARM64 cases (0 ULP, 0 RAM diffs, 0 nb flushes on fast paths!)")

        print(f"\nALL {total} Tier-20 Unicorn differential tests PASSED (100% 0-ULP, 0 RAM diffs)!")

        smp_cases = test_w30_cloth_c2_smp(Path(tmp))
        print(f"  PASS  W30 Core-2 Parallel Cloth Fan-Out (integrate + capsule + localRange + f5fa00): "
              f"{smp_cases} cases (0 ULP, 0 races, n=24/cnt1=16/count=16 & aliased fallbacks verified)")


W30_SMP_HARNESS_C = r"""
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"
#include "game_hot_hle.h"
#include "game_hot_hle_t17_cloth.h"
#include "game_hot_hle_t20_cloth2.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

static volatile uint32_t s_can_fanout = 0u;
static volatile uint32_t s_can_probes = 0u;
static volatile uint32_t s_c2_runs = 0u;
static volatile uint32_t s_tot_items = 0u;

// Mock guest_call for 0x02f61700 bone matrix write (vobj->vtable[+104]) and TLS/monitor no-ops
static uint32_t s_skel_mats_va = 0u;
void guest_call(Cpu *c, uint64_t addr) {
    if (addr == 0x02f86e40ull) { c->x[0] = 0ull; return; } // TLS -> monitor stream NULL
    if (addr == 0x02f61700ull) { hle_game_02f61700(c); return; }
    if (addr == 0x0320e580ull) { float v = le_ldf32(c->v[0].b); le_stf32(c->v[0].b, sinf(v)); return; }
    if (addr == 0x0320e590ull) { float v = le_ldf32(c->v[0].b); le_stf32(c->v[0].b, cosf(v)); return; }
    if (addr == 0x00810100ull) {
        // Mock setBoneMatrix(vobj, src_mat34_va, bone_idx) -> writes 48B to s_skel_mats_va + bone_idx*48
        uint32_t src = (uint32_t)c->x[1];
        uint32_t bi  = (uint32_t)c->x[2];
        memcpy(c->mem + s_skel_mats_va + bi * 48u, c->mem + src, 48u);
        return;
    }
}

typedef struct {
    Cpu     c2_cpu;
    void  (*fn)(Cpu *, uint32_t, void *);
    void   *user;
    uint32_t count;
    volatile uint32_t c2_ready;
    volatile uint32_t cursor;
} SmpWave;

static void *c2_thread_fn(void *arg) {
    SmpWave *w = (SmpWave *)arg;
    // Claim one item immediately on Core 2 so test reliably exercises true 2-thread execution
    uint32_t first = __atomic_fetch_add(&w->cursor, 1u, __ATOMIC_ACQ_REL);
    __atomic_store_n(&w->c2_ready, 1u, __ATOMIC_RELEASE);
    if (first < w->count) {
        w->fn(&w->c2_cpu, first, w->user);
        __atomic_fetch_add(&s_c2_runs, 1u, __ATOMIC_RELAXED);
    }
    for (;;) {
        uint32_t idx = __atomic_fetch_add(&w->cursor, 1u, __ATOMIC_ACQ_REL);
        if (idx >= w->count) break;
        w->fn(&w->c2_cpu, idx, w->user);
        __atomic_fetch_add(&s_c2_runs, 1u, __ATOMIC_RELAXED);
    }
    return NULL;
}

uint32_t t12_amc_can_fanout_cloth(const Cpu *c) {
    (void)c;
    s_can_probes++;
    return s_can_fanout;
}

uint32_t t12_amc_try_fanout_cloth_insts(
    Cpu *c, uint32_t count, void (*fn)(Cpu *c, uint32_t idx, void *user), void *user)
{
    if (!s_can_fanout || count < 2u || fn == NULL) return 0u;
    s_can_fanout = 0u;
    s_tot_items += count;

    SmpWave w;
    memset(&w, 0, sizeof(w));
    w.c2_cpu.mem = c->mem;
    w.c2_cpu.sp  = 0x000f0000ull; // Private Core-2 guest stack!
    w.fn         = fn;
    w.user       = user;
    w.count      = count;
    w.c2_ready   = 0u;
    w.cursor     = 0u;

    pthread_t th;
    pthread_create(&th, NULL, c2_thread_fn, &w);
    while (__atomic_load_n(&w.c2_ready, __ATOMIC_ACQUIRE) == 0u) {}
    for (;;) {
        uint32_t idx = __atomic_fetch_add(&w.cursor, 1u, __ATOMIC_ACQ_REL);
        if (idx >= count) break;
        fn(c, idx, user);
    }
    pthread_join(th, NULL);
    s_can_fanout = 1u;
    return 1u;
}

static uint32_t xorshift32(uint32_t *st) {
    uint32_t x = *st;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    *st = x;
    return x;
}

static float rand_f(uint32_t *st, float lo, float hi) {
    float t = (float)(xorshift32(st) & 0xffffu) / 65535.0f;
    return lo + t * (hi - lo);
}

int test_w30_run_all(void) {
    uint8_t *mem = (uint8_t *)calloc(1, 0x05000000u);
    if (!mem) return 1;
    g_guest_base = mem;

    // ------------------------------------------------------------------------
    // Case 1: hle_game_031877e0_nb (Verlet integrate: n=23 below, n=24/25/96 SMP)
    // ------------------------------------------------------------------------
    {
        static const uint32_t kIntCounts[4] = { 23u, 24u, 25u, 96u };
        for (uint32_t ci = 0u; ci < 4u; ci++) {
            uint32_t rng = 0x12345678u + ci * 0x101u;
            uint32_t inst = 0x00100000u, sd = 0x00101000u, grav = 0x00102000u;
            uint32_t pos_va = 0x00110000u, prev_va = 0x00112000u, pd_va = 0x00114000u;
            uint32_t n = kIntCounts[ci];

            // Setup LIFO allocator with ample room so t20_lifo_fast_noop_ok succeeds
            uint32_t lifo = 0x00108000u;
            le_st64(mem + 0x043276f8u, 0x00109000ull);
            le_st64(mem + 0x04329f00u, 0x00109010ull);
            le_st64(mem + 0x00109010u, (uint64_t)lifo);
            le_st64(mem + 0x0432a848u, 0x00109020ull);
            le_st64(mem + lifo + 16u, 0x10000ull);
            le_st64(mem + lifo + 24u, 0x00120000ull);
            le_st64(mem + lifo + 32u, 0x00130000ull);
            le_st64(mem + lifo + 40u, 0x00118000ull);

            le_st64(mem + inst + 24u, (uint64_t)sd);
            le_st64(mem + inst + 32u, (uint64_t)pos_va);
            le_st64(mem + inst + 48u, (uint64_t)prev_va);
            le_st32(mem + inst + 40u, n);
            le_stf32(mem + inst + 84u, 0.98f);
            le_st32(mem + inst + 240u, 0u);
            le_st64(mem + inst + 576u, (uint64_t)grav);
            le_st64(mem + sd + 64u, (uint64_t)pd_va);
            le_stf32(mem + grav + 0u, 0.0f); le_stf32(mem + grav + 4u, -9.81f);
            le_stf32(mem + grav + 8u, 0.25f); le_stf32(mem + grav + 12u, 0.0f);

            ClothNativeBuf nb_ser, nb_smp;
            memset(&nb_ser, 0, sizeof(nb_ser));
            for (uint32_t i = 0u; i < n; i++) {
                for (uint32_t k = 0u; k < 4u; k++) {
                    le_stf32(mem + pos_va + (i << 4) + (k << 2), rand_f(&rng, -5.0f, 5.0f));
                    le_stf32(mem + prev_va + (i << 4) + (k << 2), rand_f(&rng, -5.0f, 5.0f));
                }
                le_stf32(mem + pd_va + (i << 4) + 0u, rand_f(&rng, 0.5f, 2.0f));
                le_stf32(mem + pd_va + (i << 4) + 4u, (i % 7u == 0u) ? 0.0f : rand_f(&rng, 0.2f, 2.0f));
                le_stf32(mem + pd_va + (i << 4) + 8u, 0.05f);
                le_stf32(mem + pd_va + (i << 4) + 12u, 0.1f);
            }
            cloth_nbuf_load_all(mem, &nb_ser, inst, sd, pos_va, prev_va, pd_va, n);
            memcpy(&nb_smp, &nb_ser, sizeof(nb_ser));

            Cpu c;
            memset(&c, 0, sizeof(c));
            c.mem = mem; c.sp = 0x000e0000ull; c.x[1] = inst;
            le_stf32(c.v[0].b, 1.0f / 60.0f);

            s_can_fanout = 0u;
            hle_game_031877e0_nb(&c, &nb_ser);

            s_can_fanout = 1u; s_can_probes = 0u; s_c2_runs = 0u; s_tot_items = 0u;
            hle_game_031877e0_nb(&c, &nb_smp);
            if (n < 24u) {
                if (s_can_probes != 0u || s_tot_items != 0u || s_c2_runs != 0u) {
                    free(mem); return 10;
                }
            } else {
                if (s_tot_items != 2u || s_c2_runs == 0u) { free(mem); return 11 + (int)ci; }
            }
            if (memcmp(nb_ser.pos, nb_smp.pos, n * sizeof(ClothVec4)) != 0 ||
                memcmp(nb_ser.prev, nb_smp.prev, n * sizeof(ClothVec4)) != 0) {
                free(mem); return 15 + (int)ci;
            }
        }
    }

    // ------------------------------------------------------------------------
    // Case 2: hle_game_03126500_nb (Capsule: cnt1=15 below, cnt1=16 contig/holey, cnt1=32)
    // ------------------------------------------------------------------------
    {
        static const uint32_t kCapCnts[4]  = { 15u, 16u, 16u, 32u };
        static const uint32_t kCapHoley[4] = {  0u,  0u,  1u,  0u };
        for (uint32_t ci = 0u; ci < 4u; ci++) {
            uint32_t rng = 0x2468ace0u + ci * 31u;
            uint32_t inst = 0x00140000u, sd = 0x00141000u;
            uint32_t cols = 0x00142000u, shape = 0x00143000u;
            uint32_t pos_va = 0x00150000u, prev_va = 0x00152000u, pd_va = 0x00154000u;
            uint32_t target_cnt1 = kCapCnts[ci];
            uint32_t holey = kCapHoley[ci];
            // Holey case skips particle 0 (inv_mass=0) so pidx_stack[7]=8, pidx_stack[8]=9 share a cache line!
            uint32_t num_parts = target_cnt1 + holey;

            uint32_t lifo = 0x00108000u;
            le_st64(mem + 0x043276f8u, 0x00109000ull);
            le_st64(mem + 0x04329f00u, 0x00109010ull);
            le_st64(mem + 0x00109010u, (uint64_t)lifo);
            le_st64(mem + lifo + 16u, 0x10000ull);
            le_st64(mem + lifo + 24u, 0x00120000ull);
            le_st64(mem + lifo + 32u, 0x00130000ull);
            le_st64(mem + lifo + 40u, 0x00118000ull);

            le_st64(mem + inst + 24u, (uint64_t)sd);
            le_st64(mem + inst + 32u, (uint64_t)pos_va);
            le_st32(mem + inst + 40u, num_parts);
            le_st64(mem + inst + 48u, (uint64_t)prev_va);
            le_st64(mem + inst + 400u, (uint64_t)cols);
            le_st64(mem + sd + 64u, (uint64_t)pd_va);
            le_st32(mem + sd + 72u, num_parts);

            // Identity collider transform + capsule along Y in [-0.5, 0.5], radius 0.6
            memset(mem + cols, 0, 160u);
            le_stf32(mem + cols + 0x20u, 1.0f);
            le_stf32(mem + cols + 0x34u, 1.0f);
            le_stf32(mem + cols + 0x48u, 1.0f);
            le_stf32(mem + cols + 0x5cu, 1.0f);
            le_st64(mem + cols + 0x88u, (uint64_t)shape);
            le_stf32(mem + cols + 0x60u, 0.1f);
            le_stf32(mem + cols + 0x74u, 0.2f);
            memset(mem + shape, 0, 0x60u);
            le_stf32(mem + shape + 0x24u, -0.5f);
            le_stf32(mem + shape + 0x34u,  0.5f);
            le_stf32(mem + shape + 0x50u,  0.6f);

            uint16_t pidx_ref[64];
            uint32_t pidx_n = 0u;
            for (uint32_t i = 0u; i < num_parts; i++) {
                float inv_m = (holey && i == 0u) ? 0.0f : 1.0f;
                // Place particles near capsule so hits occur across both halves
                float px = rand_f(&rng, -0.35f, 0.35f);
                float py = rand_f(&rng, -0.45f, 0.45f);
                float pz = rand_f(&rng, -0.35f, 0.35f);
                le_stf32(mem + pos_va + (i << 4) + 0u, px);
                le_stf32(mem + pos_va + (i << 4) + 4u, py);
                le_stf32(mem + pos_va + (i << 4) + 8u, pz);
                le_stf32(mem + pos_va + (i << 4) + 12u, 0.0f);
                le_stf32(mem + prev_va + (i << 4) + 0u, px - 0.02f);
                le_stf32(mem + prev_va + (i << 4) + 4u, py + 0.01f);
                le_stf32(mem + prev_va + (i << 4) + 8u, pz - 0.01f);
                le_stf32(mem + prev_va + (i << 4) + 12u, 0.0f);
                le_stf32(mem + pd_va + (i << 4) + 0u, 1.0f);
                le_stf32(mem + pd_va + (i << 4) + 4u, inv_m);
                le_stf32(mem + pd_va + (i << 4) + 8u, 0.1f);
                le_stf32(mem + pd_va + (i << 4) + 12u, 0.35f);
                if (inv_m != 0.0f) {
                    pidx_ref[pidx_n++] = (uint16_t)i;
                }
            }
            if (pidx_n != target_cnt1) { free(mem); return 40; }

            ClothNativeBuf nb_ref, nb_smp;
            memset(&nb_ref, 0, sizeof(nb_ref));
            cloth_nbuf_load_all(mem, &nb_ref, inst, sd, pos_va, prev_va, pd_va, num_parts);
            memcpy(&nb_smp, &nb_ref, sizeof(nb_ref));

            float dt = 1.0f / 60.0f;
            Cpu c;
            memset(&c, 0, sizeof(c));
            c.mem = mem; c.sp = 0x000e0000ull;
            c.x[0] = 0ull; c.x[1] = 1ull; c.x[2] = inst;
            c.x[3] = 0ull; c.x[4] = 0ull; c.x[5] = 0ull;
            le_stf32(c.v[0].b, dt);

            if (target_cnt1 < 16u || (target_cnt1 == 32u && !holey)) {
                // Exact 0-ULP match vs single-call serial hle_game_03126500_nb
                s_can_fanout = 0u;
                hle_game_03126500_nb(&c, &nb_ref);
            } else {
                // Exact 0-ULP match vs serial execution of the same two cache-line-disjoint slices
                uint32_t mid = target_cnt1 >> 1;
                if ((pidx_ref[mid] >> 1) == (pidx_ref[mid - 1u] >> 1)) mid++;
                hle_game_03139f40_direct_nb(mem, cols, pidx_ref, mid, &nb_ref, dt);
                hle_game_03139f40_direct_nb(mem, cols, pidx_ref + mid, target_cnt1 - mid, &nb_ref, dt);
            }

            c.x[0] = 0ull; c.x[1] = 1ull; c.x[2] = inst;
            c.x[3] = 0ull; c.x[4] = 0ull; c.x[5] = 0ull;
            le_stf32(c.v[0].b, dt);
            s_can_fanout = 1u; s_can_probes = 0u; s_c2_runs = 0u; s_tot_items = 0u;
            hle_game_03126500_nb(&c, &nb_smp);

            if (target_cnt1 < 16u) {
                if (s_can_probes != 0u || s_tot_items != 0u || s_c2_runs != 0u) {
                    free(mem); return 41;
                }
            } else {
                if (s_tot_items != 2u || s_c2_runs == 0u) { free(mem); return 42 + (int)ci; }
            }
            if (memcmp(nb_ref.pos, nb_smp.pos, num_parts * sizeof(ClothVec4)) != 0 ||
                memcmp(nb_ref.prev, nb_smp.prev, num_parts * sizeof(ClothVec4)) != 0) {
                free(mem); return 46 + (int)ci;
            }
        }
    }

    // ------------------------------------------------------------------------
    // Case 3: hle_game_030a94a0_nb (LocalRange: count=15 below, count=16/18/64 + aliased fallback)
    // ------------------------------------------------------------------------
    {
        static const uint32_t kLrCounts[4] = { 15u, 16u, 18u, 64u };
        for (uint32_t ci = 0u; ci < 4u; ci++) {
            uint32_t n = kLrCounts[ci];
            uint32_t n_modes = (n == 15u) ? 1u : 4u;
            for (uint32_t mode = 0u; mode < n_modes; mode++) {
                uint32_t rng = 0x99887766u + ci * 97u + mode * 17u;
                uint32_t cs = 0x00200000u, sim = 0x00201000u, sd = 0x00202000u;
                uint32_t cinst = 0x00203000u, bufs = 0x00204000u, ref_obj = 0x00205000u, ref_buf = 0x00206000u;
                uint32_t ent_arr = 0x00210000u, rpos = 0x00214000u, rnorm = 0x00218000u;
                uint32_t pos_va = 0x00220000u, prev_va = 0x00222000u, pd_va = 0x00224000u;
                int alias_case = (mode == 3u);
                uint32_t alias_mod = (n >> 1) & ~1u;

                le_st64(mem + sim + 0x18u, (uint64_t)sd);
                le_st64(mem + sim + 0x20u, (uint64_t)pos_va);
                le_st32(mem + sim + 0x28u, n);
                le_st64(mem + sim + 0x30u, (uint64_t)prev_va);
                le_st64(mem + sim + 0x270u, (uint64_t)cinst);
                le_st64(mem + sd + 0x40u, (uint64_t)pd_va);
                le_st64(mem + cinst + 0x20u, (uint64_t)bufs);
                le_st64(mem + bufs + 0u, (uint64_t)ref_obj);
                le_st64(mem + bufs + 8u, (uint64_t)ref_buf);
                le_st32(mem + ref_obj + 0x110u, 1u);

                le_st64(mem + cs + 0x28u, (uint64_t)ent_arr);
                le_st32(mem + cs + 0x30u, n);
                le_st32(mem + cs + 0x48u, 0u);
                le_stf32(mem + cs + 0x4cu, 0.75f);
                le_st32(mem + cs + 0x50u, (mode == 2u) ? 1u : 0u);
                le_st8(mem + cs + 0x54u, (mode == 0u) ? 0u : 1u);

                le_st64(mem + ref_buf + 0x18u, (uint64_t)rpos);
                le_st8(mem + ref_buf + 0x24u, 16u);
                le_st64(mem + ref_buf + 0x40u, (mode == 0u) ? 0ull : (uint64_t)rnorm);
                le_st8(mem + ref_buf + 0x4cu, 16u);
                // Identity transform at ref_buf + 0x90..0xcf
                for (uint32_t k = 0u; k < 16u; k++) le_stf32(mem + ref_buf + 0x90u + (k << 2), (k % 5u == 0u) ? 1.0f : 0.0f);

                for (uint32_t i = 0u; i < n; i++) {
                    uint32_t pi = alias_case ? (i % alias_mod) : i; // mode==3 aliases Half A & Half B particles!
                    le_st16(mem + ent_arr + i * 16u + 0u, (uint16_t)pi);
                    le_st16(mem + ent_arr + i * 16u + 2u, (uint16_t)i);
                    le_stf32(mem + ent_arr + i * 16u + 4u, 0.25f);
                    le_stf32(mem + ent_arr + i * 16u + 8u, 0.4f);
                    le_stf32(mem + ent_arr + i * 16u + 12u, -0.4f);
                    for (uint32_t k = 0u; k < 4u; k++) {
                        le_stf32(mem + pos_va + (i << 4) + (k << 2), rand_f(&rng, -2.0f, 2.0f));
                        le_stf32(mem + prev_va + (i << 4) + (k << 2), rand_f(&rng, -2.0f, 2.0f));
                        le_stf32(mem + rpos + (i << 4) + (k << 2), rand_f(&rng, -1.0f, 1.0f));
                        le_stf32(mem + rnorm + (i << 4) + (k << 2), (k == 1u) ? 1.0f : 0.0f);
                    }
                }
                ClothNativeBuf nb_ser, nb_smp;
                memset(&nb_ser, 0, sizeof(nb_ser));
                cloth_nbuf_load_all(mem, &nb_ser, sim, sd, pos_va, prev_va, pd_va, n);
                memcpy(&nb_smp, &nb_ser, sizeof(nb_ser));

                Cpu c;
                memset(&c, 0, sizeof(c));
                c.mem = mem; c.sp = 0x000e0000ull;
                c.x[0] = cs; c.x[1] = sim; c.x[2] = 1ull;
                le_stf32(c.v[0].b, 1.0f);

                s_can_fanout = 0u;
                hle_game_030a94a0_nb(&c, &nb_ser);

                c.x[0] = cs; c.x[1] = sim; c.x[2] = 1ull;
                le_stf32(c.v[0].b, 1.0f);
                s_can_fanout = 1u; s_can_probes = 0u; s_c2_runs = 0u; s_tot_items = 0u;
                hle_game_030a94a0_nb(&c, &nb_smp);
                if (n < 16u) {
                    if (s_can_probes != 0u || s_tot_items != 0u || s_c2_runs != 0u) {
                        free(mem); return 20;
                    }
                } else if (alias_case) {
                    if (s_tot_items != 0u || s_c2_runs != 0u) { free(mem); return 21; }
                } else {
                    if (s_tot_items != 2u || s_c2_runs == 0u) { free(mem); return 22 + (int)mode; }
                }
                if (memcmp(nb_ser.pos, nb_smp.pos, n * sizeof(ClothVec4)) != 0 ||
                    memcmp(nb_ser.prev, nb_smp.prev, n * sizeof(ClothVec4)) != 0) {
                    free(mem); return 26 + (int)mode;
                }
            }
        }
    }

    // ------------------------------------------------------------------------
    // Case 4: hle_game_02f5fa00 (4 disjoint PhiveCloth instances + aliased bone fallback)
    // ------------------------------------------------------------------------
    for (int collide_bones = 0; collide_bones < 2; collide_bones++) {
        uint32_t rng = 0x55aa3311u + (uint32_t)collide_bones;
        uint32_t self = 0x00300000u, x22 = 0x00301000u, skel = 0x00302000u;
        uint32_t vobj = 0x00303000u, vtbl = 0x00303100u, skel_arr = 0x00303200u, skel_ptr = 0x00303300u;
        uint32_t id_va = 0x00304000u, z_va = 0x00304100u;
        uint32_t arr_va = 0x00305000u, lvl1_arr = 0x00306000u;
        uint32_t mats_ser = 0x00340000u, mats_smp = 0x00348000u;
        uint32_t n_inst = 4u, bones_per = 6u;

        le_st64(mem + 0x042d17b0u, (uint64_t)id_va);
        le_st64(mem + 0x042d06b0u, (uint64_t)z_va);
        for (uint32_t k = 0u; k < 12u; k++) le_stf32(mem + id_va + (k << 2), (k == 0u || k == 5u || k == 10u) ? 1.0f : 0.0f);
        le_st64(mem + vtbl + 104u, 0x00810100ull); // mock setBoneMatrix
        le_st64(mem + vobj, (uint64_t)vtbl);
        le_st64(mem + skel_ptr, (uint64_t)vobj);
        le_st64(mem + skel_arr, (uint64_t)skel_ptr);
        le_st64(mem + skel + 56u, (uint64_t)skel_arr);
        le_st64(mem + x22 + 40u, (uint64_t)skel);
        le_st32(mem + x22 + 8u, n_inst);
        le_st64(mem + x22 + 16u, (uint64_t)lvl1_arr);

        le_st32(mem + self + 16u, n_inst);
        le_st64(mem + self + 24u, (uint64_t)arr_va);
        le_st32(mem + self + 72u, 0u);
        le_st64(mem + self + 80u, (uint64_t)x22);

        for (uint32_t i = 0u; i < n_inst; i++) {
            uint32_t elem    = arr_va + i * 72u;
            uint32_t out_obj = 0x00310000u + i * 0x1000u;
            uint32_t mesh_a  = out_obj + 0x100u;
            uint32_t mesh    = out_obj + 0x200u;
            uint32_t xf_arr  = out_obj + 0x300u;
            uint32_t lvl2    = 0x00320000u + i * 0x2000u;
            uint32_t b_arr   = lvl2 + 0x100u;

            le_st64(mem + elem + 0u, (uint64_t)out_obj);
            le_st32(mem + elem + 24u, 1u); // active, no skip/debug/post
            le_stf32(mem + elem + 28u, 1.0f); // blend == 1.0f
            le_st32(mem + elem + 32u, 1u);

            le_st64(mem + out_obj + 48u, (uint64_t)mesh_a);
            le_st32(mem + out_obj + 56u, 1u);
            le_st64(mem + mesh_a, (uint64_t)mesh);
            le_st64(mem + mesh + 24u, (uint64_t)xf_arr);
            le_st32(mem + mesh + 32u, bones_per);

            le_st32(mem + lvl1_arr + (i << 4) + 0u, 1u);
            le_st64(mem + lvl1_arr + (i << 4) + 8u, (uint64_t)lvl2);
            le_st32(mem + lvl2 + 0u, bones_per);
            le_st64(mem + lvl2 + 8u, (uint64_t)b_arr);

            for (uint32_t bi = 0u; bi < bones_per; bi++) {
                uint32_t binfo = b_arr + bi * 168u;
                uint32_t out_bone = collide_bones ? bi : (i * bones_per + bi);
                le_st16(mem + binfo + 112u, 0u);
                le_st16(mem + binfo + 114u, (uint16_t)out_bone);
                le_st32(mem + binfo + 132u, 1u);
                uint32_t xf = xf_arr + (bi << 6);
                for (uint32_t col = 0u; col < 4u; col++) {
                    le_stf32(mem + xf + col * 16u + 0u, rand_f(&rng, -1.0f, 1.0f) + ((col == 0u) ? 2.0f : 0.0f));
                    le_stf32(mem + xf + col * 16u + 4u, rand_f(&rng, -1.0f, 1.0f) + ((col == 1u) ? 2.0f : 0.0f));
                    le_stf32(mem + xf + col * 16u + 8u, rand_f(&rng, -1.0f, 1.0f) + ((col == 2u) ? 2.0f : 0.0f));
                }
            }
        }

        memset(mem + mats_ser, 0, 0x2000u);
        memset(mem + mats_smp, 0, 0x2000u);

        Cpu c;
        memset(&c, 0, sizeof(c));
        c.mem = mem; c.sp = 0x000e0000ull;
        c.x[0] = self; c.x[1] = 0ull; c.x[2] = 0ull; c.x[3] = 0ull;
        le_stf32(c.v[0].b, 1.0f / 30.0f);

        s_skel_mats_va = mats_ser;
        s_can_fanout = 0u;
        hle_game_02f5fa00(&c);
        if (c.x[0] != 1ull) { free(mem); return 30; }

        c.x[0] = self; c.x[1] = 0ull; c.x[2] = 0ull; c.x[3] = 0ull;
        le_stf32(c.v[0].b, 1.0f / 30.0f);
        s_skel_mats_va = mats_smp;
        s_can_fanout = 1u; s_c2_runs = 0u; s_tot_items = 0u;
        hle_game_02f5fa00(&c);
        if (c.x[0] != 1ull) { free(mem); return 31; }
        if (collide_bones) {
            if (s_tot_items != 0u || s_c2_runs != 0u) { free(mem); return 32; }
        } else {
            if (s_tot_items != n_inst || s_c2_runs == 0u) { free(mem); return 33; }
        }
        if (memcmp(mem + mats_ser, mem + mats_smp, n_inst * bones_per * 48u) != 0) {
            free(mem); return 34;
        }
    }

    free(mem);
    return 0;
}
"""


def test_w30_cloth_c2_smp(tmp_dir: Path) -> int:
    harness_c = tmp_dir / "w30_cloth_smp.c"
    harness_c.write_text(W30_SMP_HARNESS_C)
    out_so = tmp_dir / "libt20_cloth2_smp.so"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE",
        "-DCLOTH_CHAIN_TEST",
        "-DT20_CLOTH_SMP_TEST",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t17_cloth.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t20_cloth2.c"),
        str(harness_c),
        "-lm", "-lpthread",
        "-o", str(out_so),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("W30 CLOTH SMP COMPILE FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    lib = ctypes.CDLL(str(out_so))
    lib.test_w30_run_all.argtypes = []
    lib.test_w30_run_all.restype = ctypes.c_int
    rc = lib.test_w30_run_all()
    assert rc == 0, f"W30 Core-2 cloth SMP test failed with rc={rc}"
    return 23


if __name__ == "__main__":
    main()
