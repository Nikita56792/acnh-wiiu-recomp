#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t34_p1_serial.c (11 registered PCs):

    1. 0x02001360: ProximityTimer StateMachine exec          ( 40i COLD)
    2. 0x020017d0: ProximityTimer player dist/speed loop     ( 68i COLD)
    3. 0x01e6fbf0: Player speed query leaf                   ( 33i COLD)
    4. 0x01e6f860: Player pos query leaf                     ( 31i)
    5. 0x01e66710: Player pos query thunk -> 0x01e6f860      (  2i)
    6. 0x011981a0: FieldActor/Critter P1 inner dispatcher    ( 39i COLD)
    7. 0x018d9070: Thunk -> 0x011981a0                       (  1i)
    8. 0x014931f0: FieldObjMgr::calcPhase1 (1000-entry loop) (122i hot_0_t0_001)
    9. 0x014933e0: FieldObjEntry::calcPhase1 (28-case switch)(242i hot_0_t0_001)
   10. 0x01dc63c0: Thunk -> 0x01dc63d0                       (  1i)
   11. 0x01dc63d0: PlayerCameraVisMgr::calcPhase1 + 01dc68f4 (440i hot_0_t0_000 + COLD tail)
"""
import os
import ctypes
import math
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

EXPECTED_PCS = [
    0x02001360,
    0x020017d0,
    0x01e6fbf0,
    0x01e6f860,
    0x01e66710,
    0x011981a0,
    0x018d9070,
    0x014931f0,
    0x014933e0,
    0x01dc63c0,
    0x01dc63d0,
    # Wave G — Fish P1 COLD pack (7 PCs)
    0x01585630,
    0x015866e0,
    0x01585800,
    0x01587980,
    0x01585970,
    0x01586bd0,
    0x01587610,
    # Wave G — FtrActor P1 + StateMachine pack (7 PCs)
    0x015e6020,
    0x02f06750,
    0x02f068d0,
    0x015e6ec0,
    0x015ed170,
    0x015e4b80,
    0x015e4130,
    # Wave G — [p1-sm-top] COLD SM handlers (7 PCs)
    0x01892410,
    0x018ba980,
    0x018b12a0,
    0x01899e70,
    0x0103eb60,
    0x0106bc10,
    0x0106e160,
    # Wave G — Field/Actor helpers (5 PCs)
    0x01493070,
    0x014bd270,
    0x014937b0,
    0x01885a70,
    0x0149f6e0,
    # Wave G — P0 Fast-Path pack (5 PCs)
    0x0102e370,
    0x010262b0,
    0x01dbab20,
    0x010d45c0,
    0x010c2a10,
    # Wave H — FtrActor vt+0x180 & General P1 COLD pack (7 PCs)
    0x015e6eb0,
    0x01e5a550,
    0x01047130,
    0x01e712f0,
    0x01e887f0,
    0x0149d960,
    0x01dbb050,
    # Wave H — Fish P1 COLD callees pack (8 PCs)
    0x01587120,
    0x01589920,
    0x01586a90,
    0x01587b60,
    0x015883f0,
    0x01588d40,
    0x01588db0,
    0x01587340,
    # Wave H — Insect P1 COLD callees pack (7 PCs)
    0x01884e20,
    0x01885de0,
    0x018bb130,
    0x018b1910,
    0x01893d00,
    0x01893f90,
    0x0189af60,
    # Wave H — FieldObjSubMgr P1 COLD callees pack (7 PCs)
    0x014be1c0,
    0x014a1d90,
    0x014a1f70,
    0x0149fb00,
    0x0149fcd0,
    0x0149fe30,
    0x0149ff60,
    # Wave I A2 — PlayerSub P1 (0x01dbb050) hot callees pack (22 PCs)
    0x017d1e80,
    0x01032310,
    0x0103fcc0,
    0x01034f20,
    0x01150650,
    0x01f589e0,
    0x01f589b0,
    0x01a9d000,
    0x01a9f670,
    0x017d1e60,
    0x01031710,
    0x010316f0,
    0x01dbcd60,
    0x01db6da0,
    0x01e76d70,
    0x01f4a810,
    0x01062e50,
    0x0103fa40,
    0x01034ad0,
    0x01dbcfd0,
    0x01db8cd0,
    0x0105ce40,
    # Wave J2-A — Phase-0 Model/HumanModel/PlayerItemEquip pack (3 PCs)
    0x01043de0,
    0x017d0b00,
    0x01c647b0,
    # Wave L Task 6b — P0 0x01c655c0 + FieldObjSubMgr/XLink leaves (4 PCs)
    0x014d9d60,
    0x014d9e20,
    0x02650090,
    0x01c655c0,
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
#include <stdint.h>
#include <stddef.h>
#include "cpu.h"
#include "game_hot_hle.h"

extern const GameHotHleEntry *game_hot_hle_t34_p1_serial_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t34_count(void) {
    uint32_t n = 0;
    game_hot_hle_t34_p1_serial_entries(&n);
    return n;
}

uint32_t test_t34_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t34_p1_serial_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    g_guest_base = c->mem;
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t34_p1_serial_entries(&n);
    for (uint32_t i = 0; i < n; i++) {
        if (e[i].guest_pc == pc) {
            e[i].fn(c);
            return 1;
        }
    }
    return 0;
}
"""


def compile_host_lib(tmpdir: Path) -> ctypes.CDLL:
    harness_c = tmpdir / "harness_t34.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmpdir / "libgame_hot_hle_t34_test.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t34_p1_serial.c"),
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
    lib.test_t34_count.restype = ctypes.c_uint32
    lib.test_t34_pc.argtypes = [ctypes.c_uint32]
    lib.test_t34_pc.restype = ctypes.c_uint32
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


def u8(v: int) -> bytes: return struct.pack("<B", v & 0xFF)
def u16(v: int) -> bytes: return struct.pack("<H", v & 0xFFFF)
def u32(v: int) -> bytes: return struct.pack("<I", v & 0xFFFFFFFF)
def i32(v: int) -> bytes: return struct.pack("<i", v)
def u64(v: int) -> bytes: return struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF)
def f32(v: float) -> bytes: return struct.pack("<f", v)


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

        self.arena = (ctypes.c_uint8 * ARENA_SIZE)()
        ctypes.memmove(ctypes.addressof(self.arena) + MAIN_BASE, self.main_img_clean, self.main_img_size)
        self._cb_ref = None
        self.passed = 0

    def rd_clean64(self, va: int) -> int:
        return struct.unpack_from("<Q", self.main_img_clean, va - MAIN_BASE)[0]

    def rd_clean_f32(self, va: int) -> float:
        return struct.unpack_from("<f", self.main_img_clean, va - MAIN_BASE)[0]

    def run_both(
        self,
        pc: int,
        x_in: dict[int, int] = None,
        s_in: dict[int, float] = None,
        mem_init: dict[int, bytes] = None,
        check_ranges: list[tuple[int, int]] = None,
        stubs: dict[int, callable] = None,
        check_x0: bool = False,
        check_s0: bool = False,
        check_s012: bool = False,
        label: str = "",
    ):
        x_in = x_in or {}
        s_in = s_in or {}
        mem_init = mem_init or {}
        check_ranges = check_ranges or []
        stubs = stubs or {}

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
            self.mu.ctl_remove_cache(s_addr, s_addr + 4)
            def _make_hook(fn, sa):
                def _hook(uc, address, size, user_data):
                    fn(uc_ctx, sa)
                    lr = uc.reg_read(UC_ARM64_REG_X30)
                    uc.reg_write(UC_ARM64_REG_PC, lr)
                return _hook
            hooks.append(self.mu.hook_add(UC_HOOK_CODE, _make_hook(s_fn, s_addr), begin=s_addr, end=s_addr))

        self.mu.ctl_remove_cache(pc, pc + 4)
        for r in range(9):
            self.mu.reg_write(UC_XREGS[r], x_in.get(r, 0) & 0xFFFFFFFFFFFFFFFF)
        for r in range(4):
            self.mu.reg_write(UC_QREGS[r], f32_bits(s_in[r]) if r in s_in else 0)
        for reg, val in zip(UC_CALLEE_SAVED, callee_x_sentinels):
            self.mu.reg_write(reg, val)
        for reg, val in zip(UC_V_CALLEE, callee_v_sentinels):
            self.mu.reg_write(reg, val)
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)

        try:
            self.mu.emu_start(pc, RET_LR, timeout=5_000_000, count=250_000)
        finally:
            for h in hooks:
                self.mu.hook_del(h)
            for s_addr in stubs:
                self.mu.ctl_remove_cache(s_addr, s_addr + 4)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_q0 = self.mu.reg_read(UC_ARM64_REG_Q0)
        uc_q1 = self.mu.reg_read(UC_ARM64_REG_Q1)
        uc_q2 = self.mu.reg_read(UC_ARM64_REG_Q2)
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
        for r in range(4):
            if r in s_in:
                struct.pack_into("<I", c_cpu.v[r].b, 0, f32_bits(s_in[r]))
        for idx, val in enumerate(callee_x_sentinels):
            c_cpu.x[19 + idx] = val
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
                raise AssertionError(f"[0x{pc:08x} {label}] Unstubbed guest_call to 0x{addr:08x}")
            fn(ctx, addr)

        self._cb_ref = GUEST_CALL_CB(_guest_cb)
        self.lib.test_set_guest_callback(self._cb_ref)

        rc = self.lib.test_invoke(pc, ctypes.byref(c_cpu))
        assert rc == 1, f"PC 0x{pc:08x} invoke rc={rc} expected 1"

        c_x0 = c_cpu.x[0]
        c_q0 = int.from_bytes(bytes(c_cpu.v[0].b), "little")
        c_q1 = int.from_bytes(bytes(c_cpu.v[1].b), "little")
        c_q2 = int.from_bytes(bytes(c_cpu.v[2].b), "little")
        c_sp = c_cpu.sp
        c_mem = {a: ctypes.string_at(base_ptr + a, sz) for a, sz in check_ranges}

        for addr, orig in main_patches:
            ctypes.memmove(base_ptr + addr, orig, len(orig))

        # ---- 3. Bit-exact assertions ----
        tag = f"0x{pc:08x} ({label})"
        assert uc_sp == sp_init and c_sp == sp_init, f"{tag}: SP mismatch uc=0x{uc_sp:x} c=0x{c_sp:x} init=0x{sp_init:x}"
        for idx, val in enumerate(callee_x_sentinels):
            assert c_cpu.x[19 + idx] == val, f"{tag}: callee-saved x{19 + idx} clobbered"
        for idx, val in enumerate(callee_v_sentinels):
            got = int.from_bytes(bytes(c_cpu.v[8 + idx].b), "little")
            assert got == val, f"{tag}: callee-saved v{8 + idx} clobbered"
        if check_x0:
            assert c_x0 == uc_x0, f"{tag}: x0 mismatch uc=0x{uc_x0:016x} c=0x{c_x0:016x}"
        if check_s0:
            assert c_q0 == uc_q0, f"{tag}: v0 mismatch uc=0x{uc_q0:032x} c=0x{c_q0:032x}"
        if check_s012:
            assert c_q0 == uc_q0, f"{tag}: v0 mismatch uc=0x{uc_q0:032x} c=0x{c_q0:032x}"
            assert c_q1 == uc_q1, f"{tag}: v1 mismatch uc=0x{uc_q1:032x} c=0x{c_q1:032x}"
            assert c_q2 == uc_q2, f"{tag}: v2 mismatch uc=0x{uc_q2:032x} c=0x{c_q2:032x}"
        assert c_log == uc_log, f"{tag}: call log mismatch!\n  UC ({len(uc_log)}): {uc_log}\n  C  ({len(c_log)}): {c_log}"
        for a, sz in check_ranges:
            if c_mem[a] != uc_mem[a]:
                raise AssertionError(
                    f"{tag}: mem[0x{a:08x}:+0x{sz:x}] mismatch!\n"
                    f"  UC: {uc_mem[a].hex()}\n"
                    f"  C : {c_mem[a].hex()}"
                )
        self.passed += 1


# ============================================================================
# 1. 0x01e6fbf0 (speed) + 0x01e6f860 & 0x01e66710 (pos)
# ============================================================================
def test_player_speed_and_pos(h: Harness):
    id_va   = HEAP_BASE + 0x100
    info_va = HEAP_BASE + 0x200
    gen_va  = h.rd_clean64(0x042d7b20)

    cases = [
        ("invalid_ff",    0xFF, 0, 1, 0x1234, 0x1234, 1, 2.5),
        ("invalid_8",     8,    0, 1, 0x1234, 0x1234, 1, 2.5),
        ("flag54_zero",   2,    0, 0, 0x1234, 0x1234, 1, 2.5),
        ("gen_mismatch",  3,    0, 1, 0x1234, 0x1235, 1, 2.5),
        ("d500_deny",     0,    0, 1, 0x4444, 0x4444, 0, 3.75),
        ("d500_allow_w0", 1,    0, 1, 0x4444, 0x4444, 1, 3.75),
        ("d500_allow_w1", 7,    1, 1, 0x9999, 0x9999, 1, -0.0),
        ("w1_highbits",   4,    3, 1, 0xABCD, 0xABCD, 1, 0.000123),
        ("neg_speed",     5,    0, 1, 0x0001, 0x0001, 1, -12.345),
    ]
    for name, pid, w1, flag54, g_slot, g_cur, d500_ret, spd in cases:
        mem = {
            id_va: u8(pid),
            gen_va: u16(g_cur),
            info_va + 0x00: u16(g_slot),
            info_va + 0x04: u32(0x11223344),
            info_va + 0x3c: f32(spd),
            info_va + 0x54: u8(flag54),
        }
        def stub_f6b0(ctx, addr):
            ctx.log.append(("f6b0", ctx.get_x(0)))
            ctx.set_x(0, info_va)
        def stub_d500(ctx, addr, ret=d500_ret):
            ctx.log.append(("d500", ctx.get_x(0) & 0xFFFFFFFF, ctx.get_x(1) & 0xFFFFFFFF))
            ctx.set_x(0, ret)
        stubs = {0x01e6f6b0: stub_f6b0, 0x01dad500: stub_d500}

        h.run_both(0x01e6fbf0, x_in={0: id_va, 1: w1}, mem_init=mem, stubs=stubs,
                   check_s0=True, label=f"spd_{name}")
        h.run_both(0x01e6f860, x_in={0: id_va, 1: w1}, mem_init=mem, stubs=stubs,
                   check_x0=True, label=f"pos_{name}")
        h.run_both(0x01e66710, x_in={0: id_va, 1: w1}, mem_init=mem, stubs=stubs,
                   check_x0=True, label=f"pos_thunk_{name}")


# ============================================================================
# 2. 0x020017d0 (proximity scan) + 0x02001360 (proximity timer SM exec)
# ============================================================================
def test_proximity_timer(h: Harness):
    s11 = h.rd_clean_f32(0x039d6108)
    actor_va = HEAP_BASE + 0x1000
    pos_base = HEAP_BASE + 0x2000

    # ---- 0x020017d0 ----
    scan_cases = [
        ("empty",       []),
        ("null_pos",    [(None, 0.0)]),
        ("far_still",   [((100.0, 100.0), 0.0)]),
        ("far_fast",    [((100.0, 100.0), 5.0)]),
        ("near_still",  [((1.0, 1.0), 0.0)]),
        ("near_moving", [((1.0, 1.0), 0.25)]),
        ("near_fast",   [((1.0, 1.0), 2.5)]),
        ("boundary_10", [((10.0, 0.0), 2.0), ((9.999, 0.0), 0.0), ((s11 - 0.01, 0.0), 0.0)]),
        ("multi_3",     [((50.0, 0.0), 3.0), ((0.5, 0.5), 1.6), ((s11 + 1.0, 0.0), 0.0)]),
        ("nan_pos",     [((float("nan"), 0.0), 1.0)]),
    ]
    for name, players in scan_cases:
        mem = {
            actor_va + 0x274: f32(0.0),
            actor_va + 0x27c: f32(0.0),
            actor_va + 0x2bc: u32(42),
        }
        for idx, (xy, _spd) in enumerate(players):
            if xy is not None:
                pva = pos_base + idx * 0x20
                mem[pva + 0] = f32(xy[0])
                mem[pva + 8] = f32(xy[1])

        def s_9c0(ctx, addr, n=len(players)):
            dst = ctx.get_x(8)
            ctx.wr(dst, u8(0 if n > 0 else 0xFF) + u32(7) + u8(1))
            ctx.log.append(("9c0",))
        def s_9e0(ctx, addr):
            dst = ctx.get_x(8)
            ctx.wr(dst, u8(0xFF) + u32(7) + u8(1))
        def s_950(ctx, addr):
            a = ctx.rd(ctx.get_x(0), 1)[0]
            b = ctx.rd(ctx.get_x(1), 1)[0]
            ctx.set_x(0, 1 if a != b else 0)
        def s_6710(ctx, addr, pls=players):
            idx = ctx.rd(ctx.get_x(0), 1)[0]
            xy, _ = pls[idx]
            ctx.set_x(0, 0 if xy is None else (pos_base + idx * 0x20))
            ctx.log.append(("6710", idx))
        def s_fbf0(ctx, addr, pls=players):
            idx = ctx.rd(ctx.get_x(0), 1)[0]
            _, spd = pls[idx]
            ctx.set_s(0, spd)
            ctx.log.append(("fbf0", idx))
        def s_810(ctx, addr, n=len(players)):
            p = ctx.get_x(0)
            idx = ctx.rd(p, 1)[0] + 1
            ctx.wr(p, u8(idx if idx < n else 0xFF))
        def s_sqrt_nan(ctx, addr):
            ctx.log.append(("sqrt_nan", ctx.get_s_bits(0)))
            ctx.set_s(0, float("nan"))

        stubs = {
            0x01e669c0: s_9c0,
            0x01e669e0: s_9e0,
            0x01e66950: s_950,
            0x01e66710: s_6710,
            0x01e6fbf0: s_fbf0,
            0x01e66810: s_810,
            0x0320e570: s_sqrt_nan,
        }
        h.run_both(0x020017d0, x_in={0: actor_va}, mem_init=mem,
                   check_ranges=[(actor_va + 0x2bc, 4)], stubs=stubs,
                   check_x0=True, label=name)

    # ---- 0x02001360 ----
    sm_owner = HEAP_BASE + 0x3000
    exec_cases = [
        # (name, scan_ret, w8, c0, c4, b2c8, da, p70)
        ("idle_no_near",     0, 10, 100, 50, 1, 5,      sm_owner),
        ("no_near_over_c0",  0, 101, 100, 50, 1, 0,     sm_owner),
        ("near_below_both",  1, 10, 100, 50, 0, 10,     sm_owner),
        ("near_hit_c4_only", 1, 50, 100, 50, 0, 10,     sm_owner),
        ("near_already_2c8", 1, 50, 100, 50, 1, 10,     sm_owner),
        ("near_hit_c0_only", 1, 100, 100, 200, 0, 10,   sm_owner),
        ("near_hit_both",    1, 100, 100, 50, 0, 1,     sm_owner),
        ("near_null_p70",    1, 100, 100, 50, 0, 0,     0),
        ("neg_timers",       1, -5, -1, -10, 0, 0xFFFF, sm_owner),
    ]
    for name, sret, w8, c0, c4, b2c8, da, p70 in exec_cases:
        mem = {
            actor_va + 0x70:  u64(p70),
            actor_va + 0x2bc: i32(w8),
            actor_va + 0x2c0: i32(c0),
            actor_va + 0x2c4: i32(c4),
            actor_va + 0x2c8: u8(b2c8),
            actor_va + 0x2da: u16(da),
        }
        def s_17d0(ctx, addr, r=sret):
            ctx.log.append(("17d0", ctx.get_x(0)))
            ctx.set_x(0, r)
        def s_67b0(ctx, addr):
            ctx.log.append(("67b0", ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF))
        stubs = {0x020017d0: s_17d0, 0x02f067b0: s_67b0}
        h.run_both(0x02001360, x_in={0: actor_va}, mem_init=mem,
                   check_ranges=[(actor_va + 0x2bc, 0x24)], stubs=stubs, label=name)


# ============================================================================
# 3. 0x011981a0 + 0x018d9070 (FieldActor/Critter P1 inner dispatcher)
# ============================================================================
def test_011981a0(h: Harness):
    comp_va = HEAP_BASE + 0x1000
    vtbl_va = HEAP_BASE + 0x2000
    vfn_f8_custom  = STUB_BASE + 0x100
    vfn_120_custom = STUB_BASE + 0x110
    vfn_128_custom = STUB_BASE + 0x120
    g_f_va = h.rd_clean64(0x042d73f0)

    cases = [
        ("b36b0_887030_off",    0, 0x01887030, 0, 0, 0x01198850,     0x01198850),
        ("b36b1_887030_off",    1, 0x01887030, 0, 0, 0x01198850,     0x01198850),
        ("b36b1_887030_on_nop", 1, 0x01887030, 1, 0, 0x01198850,     0x01198850),
        ("b36b0_887030_on_cus", 0, 0x01887030, 1, 0, vfn_120_custom, vfn_128_custom),
        ("b36b1_custom_f8_0",   1, vfn_f8_custom, 0, 0, vfn_120_custom, vfn_128_custom),
        ("b36b1_custom_f8_1",   1, vfn_f8_custom, 0, 1, vfn_120_custom, 0x01198850),
    ]
    for name, b36b, vf8, a3a8, f8_ret, v120, v128 in cases:
        mem = {
            g_f_va:          u32(0x3F800000),
            comp_va + 0x000: u64(vtbl_va),
            comp_va + 0x340: u64(0xDEADBEEF12345678),
            comp_va + 0x348: u32(0x99887766),
            comp_va + 0x36b: u8(b36b),
            comp_va + 0x3a8: u32(a3a8),
            vtbl_va + 0x0f8: u64(vf8),
            vtbl_va + 0x120: u64(v120),
            vtbl_va + 0x128: u64(v128),
        }
        def s_9670(ctx, addr): ctx.log.append(("01069670", ctx.get_x(0)))
        def s_f8(ctx, addr, r=f8_ret):
            ctx.log.append(("vfn_f8", ctx.get_x(0)))
            ctx.set_x(0, r)
        def s_120(ctx, addr): ctx.log.append(("vfn_120", ctx.get_x(0)))
        def s_128(ctx, addr): ctx.log.append(("vfn_128", ctx.get_x(0)))

        stubs = {
            0x01069670: s_9670,
            vfn_f8_custom: s_f8,
            vfn_120_custom: s_120,
            vfn_128_custom: s_128,
        }
        h.run_both(0x011981a0, x_in={0: comp_va}, mem_init=mem,
                   check_ranges=[(comp_va + 0x340, 0x20)], stubs=stubs, label=name)
        h.run_both(0x018d9070, x_in={0: comp_va}, mem_init=mem,
                   check_ranges=[(comp_va + 0x340, 0x20)], stubs=stubs, label=f"thunk_{name}")


# ============================================================================
# 4. 0x014933e0 (FieldObjEntry::calcPhase1 — ALL paths & 28 switch cases)
# ============================================================================
def test_014933e0(h: Harness):
    ent_va  = HEAP_BASE + 0x1000
    arr9_va = h.rd_clean64(0x042e22d0)

    def make_stubs(c360_val=0.5):
        def log_fn(tag):
            def _f(ctx, addr):
                ctx.log.append((tag, ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF))
            return _f
        def s_c360(ctx, addr):
            ctx.log.append(("c360", ctx.get_x(0)))
            ctx.set_s(0, c360_val)
        def s_d7c20(ctx, addr):
            ctx.log.append(("d7c20", ctx.get_x(8)))
            ctx.wr(ctx.get_x(8), u64(0x1122334455667788))
        def s_25b84c0(ctx, addr):
            sp_s = ctx.get_x(1)
            ctx.log.append(("25b84c0", ctx.get_x(0),
                            struct.unpack("<QQ", ctx.rd(sp_s, 16))))
        def s_14ad1f0(ctx, addr):
            ctx.log.append(("14ad1f0", ctx.get_x(1), ctx.get_x(3),
                            struct.unpack("<Q", ctx.rd(ctx.get_x(0), 8))[0]))
        return {
            0x014a03e0: log_fn("14a03e0"),
            0x014d8a10: log_fn("14d8a10"),
            0x01d8ae30: log_fn("1d8ae30"),
            0x014bd430: log_fn("14bd430"),
            0x014996f0: log_fn("14996f0"),
            0x01494960: log_fn("1494960"),
            0x025b84c0: s_25b84c0,
            0x0149a060: log_fn("149a060"),
            0x01499ef0: log_fn("1499ef0"),
            0x01e75f20: log_fn("1e75f20"),
            0x0101c360: s_c360,
            0x014aa360: log_fn("14aa360"),
            0x014aa9f0: log_fn("14aa9f0"),
            0x0149a140: log_fn("149a140"),
            0x0149a2d0: log_fn("149a2d0"),
            0x01a13760: log_fn("1a13760"),
            0x014d7c20: s_d7c20,
            0x014ad1f0: s_14ad1f0,
            0x014a0cd0: log_fn("14a0cd0"),
            0x01a13820: log_fn("1a13820"),
        }

    stubs = make_stubs()

    # A. Fast idle & bit14 tail
    for flags, st, lbl in [
        (0x0002, 5, "fast_idle"),
        (0x4002, 5, "idle_bit14_tail"),
        (0x0000, 0, "st0_noop"),
        (0x0000, 29, "st29_oob"),
        (0x4000, 3, "st3_noop_bit14"),
    ]:
        mem = {ent_va + 0xc8: u32(st), ent_va + 0xd0: u64(flags)}
        h.run_both(0x014933e0, x_in={0: ent_va}, mem_init=mem,
                   check_ranges=[(ent_va, 0xe8)], stubs=stubs, label=lbl)

    # B. bit0 == 1 paths: w9 == 0, 0x1a, 0x19 (found even/odd/last/none), default
    bit0_cases = [
        ("b0_st0_b29_set",     0,    (1 << 29) | 1, 0xFF, 0x05, 0),
        ("b0_st0_d9_neg1",     0,    0x01,          0xFF, 0x05, 0),
        ("b0_st0_d9_valid_b4", 0,    0x11,          0x03, 0x07, 0),
        ("b0_st0_bit14",       0,    0x4001,        0x02, 0x01, 0),
        ("b0_st1a",            0x1a, 0x09,          0xFF, 0x00, 0),
        ("b0_default",         5,    0x03,          0xFF, 0x00, 0),
    ]
    for lbl, st, flags, d9, de, cc in bit0_cases:
        mem = {
            ent_va + 0xc8: u32(st),
            ent_va + 0xcc: u32(cc),
            ent_va + 0xd0: u64(flags),
            ent_va + 0xd9: u8(d9),
            ent_va + 0xde: u8(de),
        }
        h.run_both(0x014933e0, x_in={0: ent_va}, mem_init=mem,
                   check_ranges=[(ent_va, 0xe8)], stubs=stubs, label=lbl)

    # w9 == 0x19 (120-slot float equality search)
    for match_idx, d9, de, lbl in [
        (0,   0xFF, 0x02, "b0_st19_match_0_even"),
        (1,   0xFF, 0x02, "b0_st19_match_1_odd"),
        (119, 0xFF, 0x02, "b0_st19_match_119_last"),
        (-1,  0xFF, 0x04, "b0_st19_nomatch_d9ff_depos"),
        (-1,  0xFF, 0xFE, "b0_st19_nomatch_d9ff_deneg"),
        (-1,  0x03, 0x04, "b0_st19_nomatch_d9valid"),
    ]:
        arr_bytes = bytearray(0x78 * 0x28)
        for i in range(0x78):
            a_val = 1.0 + i
            b_val = a_val if i == match_idx else (a_val + 0.5)
            struct.pack_into("<ff", arr_bytes, i * 0x28 + 0x1c, a_val, b_val)
        mem = {
            arr9_va:       bytes(arr_bytes),
            ent_va + 0xc8: u32(0x19),
            ent_va + 0xcc: u32(0x42),
            ent_va + 0xd0: u64(0x03),
            ent_va + 0xd9: u8(d9),
            ent_va + 0xde: u8(de),
        }
        h.run_both(0x014933e0, x_in={0: ent_va}, mem_init=mem,
                   check_ranges=[(ent_va, 0xe8)], stubs=stubs, label=lbl)

    # C. bit0==0 && bit1==0: ALL 28 switch cases!
    for st in range(1, 29):
        mem = {
            ent_va + 0x80: f32(10.0) + f32(20.0) + f32(30.0) + f32(1.5) + f32(2.5) + f32(3.5),
            ent_va + 0xbc: f32(0.75),
            ent_va + 0xc8: u32(st),
            ent_va + 0xd0: u64(0x0000),
            ent_va + 0xda: u8(5),
            ent_va + 0xdb: u8(1),
        }
        h.run_both(0x014933e0, x_in={0: ent_va}, mem_init=mem,
                   check_ranges=[(ent_va, 0xe8)], stubs=stubs, label=f"sw_case_{st}")

    # Extra branch variants for cases 14, 16, 19, 1 (with bit14)
    extra_sw = [
        ("sw14_lt2_b27_0", 14, 0,         1,    0),
        ("sw14_lt2_b27_1", 14, (1 << 27), 0,    0),
        ("sw14_neg_da",    14, (1 << 27), 0xFE, 0),
        ("sw16_da_0",      16, 0,         0,    0),
        ("sw16_da_1",      16, 0,         1,    0),
        ("sw16_da_neg",    16, 0,         0x80, 0),
        ("sw19_da0_db0",   19, 0,         0,    0),
        ("sw19_da0_db1",   19, 0,         0,    1),
        ("sw1_bit14",      1,  0x4000,    0,    0),
    ]
    for lbl, st, flg, da, db in extra_sw:
        mem = {
            ent_va + 0x80: f32(-2.25) + f32(3.5) + f32(4.0) + f32(0.25) + f32(-0.5) + f32(0.125),
            ent_va + 0xbc: f32(1.25),
            ent_va + 0xc8: u32(st),
            ent_va + 0xd0: u64(flg),
            ent_va + 0xda: u8(da),
            ent_va + 0xdb: u8(db),
        }
        h.run_both(0x014933e0, x_in={0: ent_va}, mem_init=mem,
                   check_ranges=[(ent_va, 0xe8)], stubs=stubs, label=lbl)


# ============================================================================
# 5. 0x014931f0 (FieldObjMgr::calcPhase1)
# ============================================================================
def test_014931f0(h: Harness):
    mgr_va   = HEAP_BASE + 0x10000   # size > 0x38d00 -> ends at ~0x06449000
    qbuf_va  = HEAP_BASE + 0x50000
    qvt_va   = HEAP_BASE + 0x51000
    p60_va   = HEAP_BASE + 0x52000
    p890_va  = HEAP_BASE + 0x53000
    str0_va  = HEAP_BASE + 0x54000
    str1_va  = HEAP_BASE + 0x54100
    buf0_va  = HEAP_BASE + 0x54200
    buf1_va  = HEAP_BASE + 0x54300
    qfn_va   = STUB_BASE + 0x200
    dst_f_va = h.rd_clean64(0x042e2258)
    nul_va   = h.rd_clean64(0x042d0660)

    cases = [
        ("empty_nosnow",     0x00, 0,    0,  0, 0, 0, 0, 0, False, False),
        ("b7_loop5_q3_wrap", 0x80, 5,    4,  2, 3, 1, 0, 1, True,  True),
        ("snow_both_diff",   0x00, 3,    4,  0, 1, 1, 0, 1, True,  True),
        ("snow_only_slot1",  0x00, 2,    0,  0, 0, 1, 0, 1, False, True),
        ("snow_null_p890",   0x00, 2,    0,  0, 0, 1, 0, 0, True,  True),
        ("phase1_secondary", 0x00, 4,    4,  3, 2, 1, 1, 1, True,  True),
    ]
    for lbl, b248, n_ent, qcap, qhead, qcnt, snow, x174, has890, ch0_ne, ch1_ne in cases:
        x21 = mgr_va + 0x38cb8
        mem = {
            mgr_va + 0x60:  u64(p60_va),
            mgr_va + 0x174: u32(x174),
            mgr_va + 0x248: u32(b248),
            x21 + 0x00:     u64(qbuf_va if qcap > 0 else 0),
            x21 + 0x08:     u32(qcap),
            x21 + 0x0c:     u32(qhead),
            x21 + 0x10:     u32(qcnt),
            x21 + 0x18:     u32(n_ent),
            p60_va + 0x890: u64(p890_va if has890 else 0),
            qvt_va:         u64(qfn_va),
            str0_va + 8:    u64(buf0_va),
            str1_va + 8:    u64(buf1_va),
            buf0_va:        u8(0x41 if ch0_ne else 0),
            buf1_va:        u8(0x42 if ch1_ne else 0),
            nul_va:         u8(0),
            dst_f_va:       u32(0),
        }
        for i in range(n_ent):
            mem[mgr_va + 0x278 + i * 0xe8 + 0xc4] = u32(4 if (i % 2 == 1) else 1)
        for i in range(qcap):
            mem[qbuf_va + i * 0x10] = u64(qvt_va)

        def s_3070(ctx, addr): ctx.log.append(("3070", ctx.get_x(0)))
        def s_33e0(ctx, addr): ctx.log.append(("33e0", ctx.get_x(0)))
        def s_37b0(ctx, addr): ctx.log.append(("37b0", ctx.get_x(0)))
        def s_qfn(ctx, addr):  ctx.log.append(("qfn",  ctx.get_x(0)))
        def s_d270(ctx, addr, r=snow):
            ctx.log.append(("d270",))
            ctx.set_x(0, r)
        def s_6e10(ctx, addr):
            sl = ctx.get_x(1) & 0xFFFFFFFF
            ctx.log.append(("6e10", ctx.get_x(0), sl))
            ctx.set_x(0, str0_va if sl == 0 else str1_va)
        def s_1d10(ctx, addr):
            sl = ctx.get_x(1) & 0xFFFFFFFF
            ctx.log.append(("1d10", ctx.get_x(0), sl))
            ctx.set_s(0, 12.5 if sl == 0 else 25.25)

        stubs = {
            0x01493070: s_3070,
            0x014933e0: s_33e0,
            0x014937b0: s_37b0,
            qfn_va:     s_qfn,
            0x014bd270: s_d270,
            0x01046e10: s_6e10,
            0x02661d10: s_1d10,
        }
        h.run_both(0x014931f0, x_in={0: mgr_va}, mem_init=mem,
                   check_ranges=[(x21, 0x20), (dst_f_va, 4)], stubs=stubs, label=lbl)


# ============================================================================
# 6. 0x01dc63c0 + 0x01dc63d0 (PlayerCameraVisMgr::calcPhase1 + 01dc68f4 loop)
# ============================================================================
def test_01dc63d0(h: Harness):
    self_va   = HEAP_BASE + 0x1000
    cam_mgr   = HEAP_BASE + 0x2000
    cam_act   = HEAP_BASE + 0x3000
    cam_vt    = HEAP_BASE + 0x4000
    cfg_va    = HEAP_BASE + 0x5000
    cfg_vt    = HEAP_BASE + 0x8000
    param_mem = HEAP_BASE + 0x9000
    plr_base  = HEAP_BASE + 0x10000   # 2 player actors (stride 0x2000)
    xf_base   = HEAP_BASE + 0x18000
    plr_vt    = HEAP_BASE + 0x19000
    bm_base   = HEAP_BASE + 0x1A000

    vfn_rtti_cam  = STUB_BASE + 0x300
    vfn_rtti_plr  = STUB_BASE + 0x310
    vfn_cfg_get   = STUB_BASE + 0x320

    g_d70 = h.rd_clean64(0x042d1d70)
    g_dd8 = h.rd_clean64(0x042d1dd8)
    g_5f0 = h.rd_clean64(0x042d25f0)
    slot_d78 = h.rd_clean64(0x042d1d78)
    slot_de0 = h.rd_clean64(0x042d1de0)
    slot_5f8 = h.rd_clean64(0x042d25f8)
    g_780    = h.rd_clean64(0x042d0780)
    g_6b0    = h.rd_clean64(0x042d06b0)

    def run_case(
        lbl: str,
        w20_ret: int = 1,
        fe8ab0_ret: int = 0,
        b8_ok: bool = True,
        a0_ok: bool = True,
        cam_ok: bool = True,
        guards_init: int = 1,
        rtti_cam_ret: int = 1,
        rtti_plr_ret: int = 1,
        players: list[dict] = None,
        c97b0_ret: int = 0,
        d00_ret: int = 1,
        test_thunk: bool = False,
    ):
        players = players if players is not None else []
        mem = {
            g_d70: u8(guards_init),
            g_dd8: u8(guards_init),
            g_5f0: u8(guards_init),
            slot_d78: u64(0xABCD0001 if guards_init else 0),
            slot_de0: u64(0xABCD0002 if guards_init else 0),
            slot_5f8: u64(0xABCD0003 if guards_init else 0),
            g_780: u64(HEAP_BASE + 0x1B000),
            g_6b0: f32(0.0) + f32(0.0) + f32(0.0),
            self_va + 0x230: u32(7),
            cam_mgr: u64(cam_vt),
            cam_act: u64(cam_vt),
            cam_act + 0x2a8: f32(1.0) + f32(2.0) + f32(50.0),
            cam_vt + 0x20: u64(vfn_rtti_cam),
            plr_vt + 0x20: u64(vfn_rtti_plr),
            cfg_vt + 0xf0: u64(vfn_cfg_get),
            cfg_va + 0x2230: u64(cfg_vt),
            cfg_va + 0x21a0: u64(cfg_vt),
            cfg_va + 0x21d0: u64(cfg_vt),
            cfg_va + 0x2140: u64(cfg_vt),
            cfg_va + 0x2170: u64(cfg_vt),
            param_mem + 0x00: u32(5),       # 0x2230: w22 timer limit = 5
            param_mem + 0x04: f32(10.0),    # 0x21a0: s10 = 10.0
            param_mem + 0x08: f32(30.0),    # 0x21d0: s9_cfg = 30.0 (s13 = 20.0)
            param_mem + 0x0c: f32(2.0),     # 0x2140: s11 = 2.0
            param_mem + 0x10: f32(4.0),     # 0x2170: s12 = 4.0 (s12_top = 6.0)
        }
        check = [(slot_d78, 8), (slot_de0, 8), (slot_5f8, 8)]
        for i, p in enumerate(players):
            pva = plr_base + i * 0x2000
            xva = xf_base + i * 0x300
            bva = bm_base + i * 0x10
            mem[pva + 0x000]  = u64(plr_vt)
            mem[pva + 0x068]  = u64(xva)
            mem[pva + 0xefc]  = u32(p.get("efc", 0))
            mem[pva + 0x1630] = u32(p.get("t1630", 0))
            mem[xva + 0x278]  = f32(p.get("x", 0.0)) + f32(p.get("y", 5.0)) + f32(p.get("z", 10.0))
            mem[bva]          = u32(p.get("bm", 0))
            check.append((pva + 0x1630, 4))
            check.append((bva, 4))

        fef0_seq = [0]
        probe_seq = [0]

        def s_7bfcd0(ctx, addr): ctx.set_x(0, w20_ret)
        def s_fe8ab0(ctx, addr):
            ctx.log.append(("fe8ab0", struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0]))
            ctx.set_x(0, fe8ab0_ret)
        def s_69c0(ctx, addr):
            dst = ctx.get_x(8)
            ctx.wr(dst, u8(0 if players else 0xFF) + u32(7) + u8(1))
        def s_69e0(ctx, addr):
            dst = ctx.get_x(8)
            ctx.wr(dst, u8(0xFF) + u32(7) + u8(1))
        def s_6a20(ctx, addr):
            dst = ctx.get_x(8)
            ctx.wr(dst, u8(0 if players else 0xFF) + u32(7) + u8(1))
        def s_6a40(ctx, addr):
            dst = ctx.get_x(8)
            ctx.wr(dst, u8(0xFF) + u32(7) + u8(1))
        def s_6950(ctx, addr):
            a = ctx.rd(ctx.get_x(0), 1)[0]
            b = ctx.rd(ctx.get_x(1), 1)[0]
            ctx.set_x(0, 1 if a != b else 0)
        def s_6810(ctx, addr):
            p = ctx.get_x(0)
            ni = ctx.rd(p, 1)[0] + 1
            ctx.wr(p, u8(ni if ni < len(players) else 0xFF))
        def s_fef0(ctx, addr):
            out = ctx.get_x(0)
            idx = fef0_seq[0]
            fef0_seq[0] += 1
            if idx == 0:
                ctx.wr(out, u64(cam_mgr if b8_ok else 0) + u8(1 if b8_ok else 0) + u8(0) + u8(1 if b8_ok else 0))
            else:
                ctx.wr(out, u64(cam_act if a0_ok else 0) + u8(1 if a0_ok else 0) + u8(0) + u8(1 if a0_ok else 0))
        def s_rtti_cam(ctx, addr):
            ctx.log.append(("rtti_cam", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, rtti_cam_ret)
        def s_rtti_plr(ctx, addr):
            ctx.log.append(("rtti_plr", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, rtti_plr_ret)
        def s_fb50(ctx, addr): ctx.set_x(0, cfg_va)
        def s_cfg_get(ctx, addr):
            off = ctx.get_x(0) - cfg_va
            mp = {0x2230: 0, 0x21a0: 4, 0x21d0: 8, 0x2140: 12, 0x2170: 16}
            ctx.set_x(0, param_mem + mp[off])
        def s_33b10(ctx, addr): ctx.set_x(0, 0x12345)
        def s_bccf0(ctx, addr): ctx.set_s(0, 5.0)
        def s_95640(ctx, addr): ctx.set_x(0, (HEAP_BASE + 0x1C000) if cam_ok else 0)
        def s_70590(ctx, addr):
            pid = ctx.rd(ctx.get_x(0), 1)[0]
            ctx.set_x(0, bm_base + pid * 0x10)
        def s_c97b0(ctx, addr): ctx.set_x(0, c97b0_ret)
        def s_f120(ctx, addr):
            pid = ctx.rd(ctx.get_x(0), 1)[0]
            ctx.set_x(0, 100 + pid)
        def s_fa40(ctx, addr):
            out = ctx.get_x(0)
            aid = struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]
            pid = aid - 100
            if 0 <= pid < len(players) and players[pid].get("valid", True):
                ctx.wr(out, u64(plr_base + pid * 0x2000) + u8(1) + u8(1))
            else:
                ctx.wr(out, u64(0) + u8(0) + u8(0))
        def s_70cb0(ctx, addr):
            pid = ctx.rd(ctx.get_x(0), 1)[0]
            ctx.log.append(("70cb0", pid, ctx.get_x(1) & 0xFFFFFFFF, ctx.get_s_bits(0)))
        def s_8d80(ctx, addr):
            pid = len(players) - 1 if players else 0
            # determine from last active player via probe_seq
            ctx.set_x(0, players[0].get("d8d80", 0) if players else 0)
        def s_d5b30(ctx, addr):
            pid = (ctx.get_x(0) - plr_base) // 0x2000
            ctx.set_x(0, players[pid].get("w26", 0))
        def s_3ca90(ctx, addr):
            px, py, pz = struct.unpack("<fff", ctx.rd(ctx.get_x(0), 12))
            ctx.set_s(0, px + 1.0)
            ctx.set_s(1, py + 2.0)
            ctx.set_s(2, pz + 3.0)
        def s_47660(ctx, addr):
            c = probe_seq[0]
            probe_seq[0] += 1
            # Use per-player visibility flags
            vis = players[0].get("probes", [1, 1])
            ctx.set_x(0, vis[c % len(vis)])
        def s_d5bf0(ctx, addr):
            pid = (ctx.get_x(0) - plr_base) // 0x2000
            ctx.set_x(0, players[pid].get("w25", 0))
        def s_712f0(ctx, addr): ctx.wr(ctx.get_x(8), u8(0))
        def s_f2800(ctx, addr): ctx.set_x(0, players[0].get("st40", 0) if players else 0)
        def s_f1ef0(ctx, addr): ctx.set_x(0, players[0].get("f1ef0", 0) if players else 0)
        def s_810f0(ctx, addr): ctx.set_x(0, players[0].get("810f0", 0) if players else 0)
        def s_c6d00(ctx, addr):
            pid = ctx.rd(ctx.get_x(1), 1)[0]
            ctx.log.append(("c6d00", pid, ctx.get_x(2) & 0xFFFFFFFF))
            ctx.set_x(0, d00_ret)
        def s_guard_acq(ctx, addr):
            g = ctx.get_x(0)
            ctx.log.append(("g_acq", g))
            ctx.set_x(0, 1)
        def s_guard_rel(ctx, addr):
            g = ctx.get_x(0)
            ctx.wr(g, u8(1))
            ctx.log.append(("g_rel", g))
        def s_noop(ctx, addr): pass

        stubs = {
            0x017bfcd0: s_7bfcd0,
            0x01fe8ab0: s_fe8ab0,
            0x01e669c0: s_69c0,
            0x01e669e0: s_69e0,
            0x01e66a20: s_6a20,
            0x01e66a40: s_6a40,
            0x01e66950: s_6950,
            0x01e66810: s_6810,
            0x0103fef0: s_fef0,
            vfn_rtti_cam: s_rtti_cam,
            vfn_rtti_plr: s_rtti_plr,
            0x01e6fb50: s_fb50,
            vfn_cfg_get: s_cfg_get,
            0x01133b10: s_33b10,
            0x017bccf0: s_bccf0,
            0x01795640: s_95640,
            0x01e70590: s_70590,
            0x017c97b0: s_c97b0,
            0x01e6f120: s_f120,
            0x0103fa40: s_fa40,
            0x01e70cb0: s_70cb0,
            0x011d8d80: s_8d80,
            0x01dd5b30: s_d5b30,
            0x0173ca90: s_3ca90,
            0x01047660: s_47660,
            0x01dd5bf0: s_d5bf0,
            0x01e712f0: s_712f0,
            0x011f2800: s_f2800,
            0x011f1ef0: s_f1ef0,
            0x01e810f0: s_810f0,
            0x01dc6d00: s_c6d00,
            0x0320e3e0: s_guard_acq,
            0x0320e3f0: s_guard_rel,
            0x0103fcc0: s_noop,
            0x01040040: s_noop,
        }
        # Reset sequence counters inside a wrapper so UC and C see identical sequences!
        def _run_pc(target_pc, tag):
            orig_fef0 = stubs[0x0103fef0]
            orig_47660 = stubs[0x01047660]
            # Harness runs UC first then C; reset on entry to 0x017bfcd0 (always called first)!
            def s_7bfcd0_rst(ctx, addr):
                # Only reset on the very first 0x017bfcd0 call (x[30] == 0x01dc6408)
                if ctx.get_lr() == 0x01dc6408:
                    fef0_seq[0] = 0
                    probe_seq[0] = 0
                ctx.set_x(0, w20_ret)
            stubs[0x017bfcd0] = s_7bfcd0_rst
            h.run_both(target_pc, x_in={0: self_va}, mem_init=mem,
                       check_ranges=check, stubs=stubs, label=tag)
            stubs[0x0103fef0] = orig_fef0
            stubs[0x01047660] = orig_47660

        _run_pc(0x01dc63d0, lbl)
        if test_thunk:
            _run_pc(0x01dc63c0, f"thunk_{lbl}")

    # Fallback clear paths
    run_case("fb_no_b8_no_players", b8_ok=False, players=[], test_thunk=True)
    run_case("fb_no_b8_2players_uninit_guard", b8_ok=False, guards_init=0,
             players=[{"t1630": 9}, {"t1630": 7}])
    run_case("fb_no_a0_rtti_fail", a0_ok=False, rtti_plr_ret=0,
             players=[{"t1630": 4}])
    run_case("fb_cam_null_w20_0", w20_ret=0, fe8ab0_ret=1, cam_ok=False,
             players=[{"t1630": 3}])

    # Active camera paths (0x01dc68f4 loop!)
    run_case("act_0_players", players=[])
    run_case("act_invalid_player_handle", players=[{"valid": False, "t1630": 5}])
    run_case("act_visible_probe0_in_z",
             players=[{"x": -0.0, "y": 4.0, "z": 45.0, "probes": [1, 1], "t1630": 3}],
             test_thunk=True)
    run_case("act_probe0_miss_probe1_hit_z_oob",
             players=[{"y": 15.0, "z": 0.0, "probes": [0, 1], "efc": 0x08000000, "t1630": 2, "w25": 0}])
    run_case("act_both_probes_culled_z_oob_warp",
             players=[{"y": 2.0, "z": 0.0, "probes": [0, 0], "efc": 0, "t1630": 1, "bm": (1 << 0x18)}])
    run_case("act_w26_and_bit27_set_warp",
             players=[{"y": 5.0, "z": 45.0, "probes": [1, 1], "d8d80": 1, "w26": 1,
                       "efc": 0x08000000, "t1630": 1, "bm": (1 << 0x18)}])
    run_case("act_cond0_reset_timer",
             players=[{"y": 5.0, "z": 0.0, "probes": [0, 0], "efc": 0x08000000, "t1630": 4,
                       "w25": 3, "st40": 0, "f1ef0": 1}])
    run_case("act_st40_11_810f0_cur_ge_lim",
             players=[{"y": 5.0, "z": 0.0, "probes": [0, 0], "efc": 0x08000000, "t1630": 6,
                       "w25": 0, "st40": 0x11, "810f0": 0, "bm": (1 << 0x18)}])
    run_case("act_2players_first_warps_blocks_second",
             guards_init=0,
             players=[
                 {"y": 5.0, "z": 0.0, "probes": [0, 0], "efc": 0, "t1630": 1, "bm": (1 << 0x18)},
                 {"y": 5.0, "z": 0.0, "probes": [0, 0], "efc": 0, "t1630": 1, "bm": (1 << 0x18)},
             ])
    run_case("act_w20_0_fe8ab0_0_no_timer",
             w20_ret=0, fe8ab0_ret=0,
             players=[{"y": 5.0, "z": 0.0, "probes": [0, 0], "t1630": 7}])
    run_case("act_d00_returns_0",
             d00_ret=0,
             players=[{"y": 5.0, "z": 0.0, "probes": [0, 0], "efc": 0, "t1630": 5, "bm": (1 << 0x18)}])


# ============================================================================
# 7. Wave G — Fish P1 COLD Monster Pack (7 PCs)
#    0x015866e0, 0x01587610, 0x01586bd0, 0x01585800, 0x01587980, 0x01585970, 0x01585630
# ============================================================================
def test_wave_g_fish_p1(h: Harness):
    # ---- 7a. 0x015866e0 Fish_getParam ----
    self_va = HEAP_BASE + 0x100
    p48_va  = HEAP_BASE + 0x400
    p258_va = HEAP_BASE + 0x800
    vt_258  = HEAP_BASE + 0x900
    vfn_10  = STUB_BASE + 0x100
    g1_va   = h.rd_clean64(0x042e4e10)
    ti1_va  = h.rd_clean64(0x042e4e18)
    g2_va   = 0x04463480

    for lbl, g1, has_p258, rtti_ok, g2, acq_ret in [
        ("rtti_ok_init",      1, True,  1, 1, 0),
        ("rtti_fail_g2_init", 1, True,  0, 1, 0),
        ("null_p258_g2_init", 1, False, 0, 1, 0),
        ("g1_uninit_acq1",    0, True,  1, 1, 1),
        ("g1_uninit_acq0",    0, True,  0, 1, 0),
        ("g2_uninit_acq1",    1, False, 0, 0, 1),
        ("g2_uninit_acq0",    1, False, 0, 0, 0),
    ]:
        mem = {
            self_va + 0x48: u64(p48_va),
            p48_va + 0x258: u64(p258_va if has_p258 else 0),
            p258_va: u64(vt_258),
            vt_258 + 0x10: u64(vfn_10),
            g1_va: u8(g1),
            ti1_va: u64(0xdeadbeef),
            g2_va: u8(g2),
        }
        def s_acq(ctx, a, ret=acq_ret):
            ctx.log.append(("acq", ctx.get_x(0)))
            ctx.set_x(0, ret)
        def s_rel(ctx, a):
            ctx.log.append(("rel", ctx.get_x(0)))
            ctx.wr(ctx.get_x(0), u8(1))
        def s_vfn10(ctx, a, ok=rtti_ok):
            ctx.log.append(("v10", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, ok)
        def s_d4e0(ctx, a):
            ctx.log.append(("d4e0", ctx.get_x(0), struct.unpack("<QQ", ctx.rd(ctx.get_x(1), 16))))
        def s_1c0(ctx, a):
            ctx.log.append(("atexit", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
        h.run_both(
            0x015866e0, x_in={0: self_va}, mem_init=mem,
            check_ranges=[(ti1_va, 8), (g1_va, 1), (g2_va, 1)],
            stubs={0x0320e3e0: s_acq, 0x0320e3f0: s_rel, vfn_10: s_vfn10,
                   0x015ad4e0: s_d4e0, 0x010001c0: s_1c0},
            check_x0=True, label=f"66e0_{lbl}",
        )

    # ---- 7b. 0x01587610 Fish_getRemoteFlags ----
    g_cb8 = h.rd_clean64(0x042e4cb8)
    ti_cc0 = h.rd_clean64(0x042e4cc0)
    out1 = HEAP_BASE + 0xA00
    out2 = HEAP_BASE + 0xA10
    p_obj = HEAP_BASE + 0xB00
    vt_obj = HEAP_BASE + 0xB80
    vfn_20 = STUB_BASE + 0x120

    for lbl, g_init, has_obj, b8, rtti_ok, f1, f2 in [
        ("null_obj",     1, False, 1, 1, 1, 1),
        ("b8_zero",      1, True,  0, 1, 1, 1),
        ("rtti_fail",    1, True,  1, 0, 1, 1),
        ("valid_1_0",    1, True,  1, 1, 1, 0),
        ("valid_0_1",    1, True,  1, 1, 0, 1),
        ("uninit_guard", 0, True,  1, 1, 1, 1),
    ]:
        mem = {
            out1: u8(0xAA), out2: u8(0xBB),
            p_obj: u64(vt_obj), vt_obj + 0x20: u64(vfn_20),
            g_cb8: u8(g_init), ti_cc0: u64(0x1234),
        }
        def s_fa40(ctx, a, ho=has_obj, hb8=b8):
            dst = ctx.get_x(0)
            ctx.log.append(("fa40", ctx.get_x(1), ctx.get_x(2)))
            ctx.wr(dst, u64(p_obj if ho else 0) + u8(hb8) + u8(1))
        def s_v20(ctx, a, ok=rtti_ok):
            ctx.log.append(("v20", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, ok)
        def s_ef0(ctx, a, v=f1): ctx.log.append(("ef0", ctx.get_x(0))); ctx.set_x(0, v)
        def s_6e0(ctx, a, v=f2): ctx.log.append(("6e0", ctx.get_x(0))); ctx.set_x(0, v)
        def s_fcc0(ctx, a): ctx.log.append(("fcc0",))
        def s_acq1(ctx, a): ctx.log.append(("acq", ctx.get_x(0))); ctx.set_x(0, 1)
        def s_rel1(ctx, a): ctx.log.append(("rel", ctx.get_x(0))); ctx.wr(ctx.get_x(0), u8(1))
        h.run_both(
            0x01587610, x_in={0: self_va, 1: out1, 2: out2}, mem_init=mem,
            check_ranges=[(out1, 1), (out2, 1), (ti_cc0, 8)],
            stubs={0x0103fa40: s_fa40, vfn_20: s_v20, 0x015aaef0: s_ef0, 0x015ab6e0: s_6e0,
                   0x0103fcc0: s_fcc0, 0x0320e3e0: s_acq1, 0x0320e3f0: s_rel1},
            check_x0=True, label=f"7610_{lbl}",
        )

    # ---- 7c. 0x01586bd0 Fish_checkPlayerBobbers ----
    mgr_slot = h.rd_clean64(0x042d3d20)
    mgr_va   = HEAP_BASE + 0x1000
    ids_va   = h.rd_clean64(0x042e4e28)
    d60_va   = h.rd_clean64(0x042d1d60)
    param_va = HEAP_BASE + 0x1200
    arr_va   = HEAP_BASE + 0x1A00
    sub_va   = HEAP_BASE + 0x1B00
    vt_sub   = HEAP_BASE + 0x1C00
    vfn_f0   = STUB_BASE + 0x140
    yoff_va  = HEAP_BASE + 0x1C80
    pos_va   = HEAP_BASE + 0x1D00

    for lbl, has_obj, f6f0, has_mgr, f670, hit_idx, b274, p6e0_ret, flag7610, f7720 in [
        ("null_obj",         False, 0, True,  1, -1, 0, 0, 0, 0),
        ("f6f0_skip",        True,  1, True,  1, -1, 0, 0, 0, 0),
        ("null_mgr",         True,  0, False, 1, -1, 0, 0, 0, 0),
        ("no_hit_all8",      True,  0, True,  1, -1, 0, 0, 0, 0),
        ("hit_p2_remote1",   True,  0, True,  1,  2, 0, 1, 0, 0),
        ("hit_p1_local_chg", True,  0, True,  1,  1, 0, 0, 1, 1),
        ("hit_p1_local_no7", True,  0, True,  1,  1, 0, 0, 1, 0),
        ("hit_p0_b274_same", True,  0, True,  1,  0, 1, 0, 0, 0),
    ]:
        mem = {
            self_va + 0x300: u8(0) + u8(0),
            self_va + 0x304: u32(1),
            self_va + 0x38c: f32(10.0) + f32(0.0) + f32(20.0),
            self_va + 0x39c: u32(0x40000000),
            self_va + 0x414: f32(15.0),
            self_va + 0x418: f32(0.8),
            self_va + 0x468: u8(0x55),
            p_obj: u64(vt_obj), p_obj + 0x274: u8(b274), vt_obj + 0x20: u64(vfn_20),
            g_cb8: u8(1), ti_cc0: u64(0x1111),
            mgr_slot: u64(mgr_va if has_mgr else 0),
            ids_va: bytes([0, 1, 2, 3, 4, 5, 6, 7]),
            d60_va: u8(0xff),
            param_va + 0x6e0: u64(arr_va),
            arr_va + 8: u64(sub_va),
            sub_va: u64(vt_sub), vt_sub + 0xf0: u64(vfn_f0),
            yoff_va: f32(1.5),
            pos_va: f32(12.0) + f32(5.0) + f32(21.0),
        }
        def s_fa40(ctx, a, ho=has_obj):
            ctx.wr(ctx.get_x(0), u64(p_obj if ho else 0) + u8(1) + u8(1))
        def s_v20(ctx, a): ctx.set_x(0, 1)
        def s_6f0(ctx, a, v=f6f0): ctx.set_x(0, v)
        def s_670(ctx, a, v=f670): ctx.set_x(0, v)
        def s_ab1b0(ctx, a):
            pid = ctx.rd(ctx.get_x(1), 1)[0]
            ctx.set_x(0, 0x9000 + pid)
        def s_aab90(ctx, a, hi=hit_idx):
            pid = ctx.get_x(0) - 0x9000
            ctx.set_x(0, 1 if pid == hi else 0)
        def s_aaf00(ctx, a): ctx.set_x(0, pos_va)
        def s_66e0(ctx, a): ctx.set_x(0, param_va)
        def s_vf0(ctx, a): ctx.set_x(0, yoff_va)
        def s_3190(ctx, a):
            ctx.log.append(("3190", ctx.get_x(0), ctx.get_s_bits(0), ctx.get_s_bits(1), ctx.get_s_bits(2)))
            ctx.set_x(0, 1)
        def s_c780(ctx, a): ctx.wr(ctx.get_x(8), u32(0x40001000))
        def s_c6a0(ctx, a):
            ctx.log.append(("c6a0", ctx.get_s_bits(0), ctx.get_s_bits(1)))
            ctx.wr(ctx.get_x(0), f32(-0.25))
        def s_712f0(ctx, a): ctx.wr(ctx.get_x(8), u8(0))
        def s_zero(ctx, a): ctx.log.append(("z", a)); ctx.set_x(0, 0)
        def s_one(ctx, a): ctx.log.append(("o", a)); ctx.set_x(0, 1)
        def s_log(ctx, a): ctx.log.append(("call", a, ctx.get_x(0), ctx.get_x(1)))
        def s_6e0(ctx, a, v=p6e0_ret): ctx.set_x(0, v)
        def s_7610(ctx, a, fl=flag7610):
            ctx.wr(ctx.get_x(1), u8(0))
            ctx.wr(ctx.get_x(2), u8(fl))
            ctx.set_x(0, 1)
        def s_7720(ctx, a, v=f7720): ctx.log.append(("7720",)); ctx.set_x(0, v)
        def s_fcc0(ctx, a): pass
        h.run_both(
            0x01586bd0, x_in={0: self_va}, mem_init=mem,
            check_ranges=[(self_va + 0x300, 4), (self_va + 0x3f0, 12), (self_va + 0x468, 1)],
            stubs={
                0x0103fa40: s_fa40, vfn_20: s_v20, 0x015ab6f0: s_6f0, 0x015ab670: s_670,
                0x010ab1b0: s_ab1b0, 0x010aab90: s_aab90, 0x010aaf00: s_aaf00,
                0x015866e0: s_66e0, vfn_f0: s_vf0, 0x015e3190: s_3190,
                0x0101c780: s_c780, 0x0101c6a0: s_c6a0, 0x01e712f0: s_712f0,
                0x01f46be0: s_one, 0x01f4a8d0: s_zero, 0x014c18c0: s_zero, 0x01efa9a0: s_zero,
                0x015aba30: s_log, 0x010aaa00: s_log, 0x015b0870: s_zero,
                0x01e5abc0: s_log, 0x015ab6e0: s_6e0, 0x015ab740: s_log, 0x015abb60: s_log,
                0x01587610: s_7610, 0x01587720: s_7720, 0x01587810: s_log,
                0x02f068d0: s_log, 0x0103fcc0: s_fcc0,
            },
            check_x0=True, label=f"6bd0_{lbl}",
        )

    # ---- 7d. 0x01585800 Fish_updateBobberAction ----
    tbl_slot = h.rd_clean64(0x042d3e80)
    tbl_va   = HEAP_BASE + 0x2000
    el_base  = HEAP_BASE + 0x2100
    for lbl, w1, w2, bd0_ret, f7120, f6a90, el_b6 in [
        ("early_ret",       1, 0, 0, 0, 0, 0),
        ("local_no_hit",    0, 0, 0, 1, 1, 0),
        ("remote_hit_st5",  1, 1, 1, 0, 1, 5),
        ("remote_hit_st3",  1, 1, 0, 0, 0, 3),
    ]:
        mem = {
            p_obj: u64(vt_obj), p_obj + 0x2a0: u32(2), vt_obj + 0x20: u64(vfn_20),
            g_cb8: u8(1), ti_cc0: u64(0x2222),
            tbl_slot: u64(tbl_va),
            tbl_va + 8: u32(5), tbl_va + 0x10: u64(el_base),
            el_base + 2 * 0xe + 6: u8(el_b6),
        }
        def s_bd0(ctx, a, v=bd0_ret): ctx.log.append(("bd0",)); ctx.set_x(0, v)
        def s_7120(ctx, a, v=f7120): ctx.log.append(("7120",)); ctx.set_x(0, v)
        def s_6a90(ctx, a, v=f6a90): ctx.log.append(("6a90",)); ctx.set_x(0, v)
        def s_log2(ctx, a): ctx.log.append(("call", a, ctx.get_x(0), ctx.get_x(1)))
        def s_fa40(ctx, a): ctx.wr(ctx.get_x(0), u64(p_obj) + u8(1) + u8(1))
        def s_v20(ctx, a): ctx.set_x(0, 1)
        def s_fcc0(ctx, a): ctx.log.append(("fcc0",))
        h.run_both(
            0x01585800, x_in={0: self_va, 1: w1, 2: w2}, mem_init=mem,
            stubs={0x01586bd0: s_bd0, 0x01587120: s_7120, 0x01589720: s_log2,
                   0x01589920: s_log2, 0x01586a90: s_6a90, 0x015870b0: s_log2,
                   0x0103fa40: s_fa40, vfn_20: s_v20, 0x0103fcc0: s_fcc0},
            label=f"5800_{lbl}",
        )

    # ---- 7e. 0x01587980 Fish_syncRemoteState (12-case switch + 12-bit signed unpack) ----
    dat_va = HEAP_BASE + 0x2400
    for lbl, cur_st, b6, sx12, sz12, px, pz, pid10 in [
        ("same_st_not7",  2, 2,   10,   20,  0.0,  0.0, 0),
        ("same_st7_inv",  7, 7,   10,   20,  0.0,  0.0, 0xff),
        ("same_st7_ok",   7, 7,   10,   20,  0.0,  0.0, 3),
        ("case0_near",    3, 0,  -15,   30, -14.0, 29.0, 0),
        ("case0_far",     3, 0,  -15,   30,  50.0, 50.0, 0),
        ("case1_skip",    0, 1,  100, -200,  0.0,  0.0, 0),
        ("case2_store",   0, 2,  -12,  -34,  0.0,  0.0, 0),
        ("case5_nostore", 0, 5,   77,   88,  0.0,  0.0, 0),
        ("case12_oob",    0, 12,  10,   10,  0.0,  0.0, 0),
    ]:
        x12 = sx12 & 0xfff
        z12 = sz12 & 0xfff
        b0 = x12 & 0xff
        b1 = ((x12 >> 8) & 0xf) | ((z12 & 0xf) << 4)
        b2 = (z12 >> 4) & 0xff
        mem = {
            self_va + 0x280: u32(cur_st),
            self_va + 0x330: f32(99.0) + f32(99.0) + f32(99.0),
            self_va + 0x38c: f32(px) + f32(0.0) + f32(pz),
            self_va + 0x3c8: f32(3.25),
            p_obj: u64(vt_obj), vt_obj + 0x20: u64(vfn_20),
            g_cb8: u8(1), ti_cc0: u64(0x3333),
            dat_va: bytes([b0, b1, b2, 0, 0, 0, b6, 0, 0, 0, pid10]),
        }
        def s_fa40(ctx, a): ctx.wr(ctx.get_x(0), u64(p_obj) + u8(1) + u8(1))
        def s_v20(ctx, a): ctx.set_x(0, 1)
        def s_5d0(ctx, a): ctx.log.append(("5d0", ctx.get_x(0)))
        def s_080(ctx, a): ctx.set_x(0, dat_va)
        def s_chg(ctx, a): ctx.log.append(("chg", ctx.get_x(0), ctx.get_x(1)))
        def s_fcc0(ctx, a): ctx.log.append(("fcc0",))
        h.run_both(
            0x01587980, x_in={0: self_va}, mem_init=mem,
            check_ranges=[(self_va + 0x330, 12)],
            stubs={0x0103fa40: s_fa40, vfn_20: s_v20, 0x015ab5d0: s_5d0,
                   0x015ab080: s_080, 0x02f068d0: s_chg, 0x0103fcc0: s_fcc0},
            label=f"7980_{lbl}",
        )

    # ---- 7f. 0x01585970 Fish_updateSwimPos ----
    xf_va  = HEAP_BASE + 0x2800
    vt_xf  = HEAP_BASE + 0x2900
    vfn100 = STUB_BASE + 0x160
    for lbl, w460, b300, r18, r1c, sx, sz, ok8230 in [
        ("local_m0_bit0_0",  0, 0, 0, 0, 12.0, 22.0, 1),
        ("local_m1_bit0_1",  1, 1, 1, 1, 12.0, 22.0, 1),
        ("remote_near_ok",   0, 1, 0, 1, 12.0, 22.0, 1),
        ("remote_near_fail", 0, 1, 0, 1, 12.0, 22.0, 0),
        ("remote_far_skip",  2, 0, 0, 1, 90.0, 90.0, 1),
    ]:
        mem = {
            self_va + 0x48: u64(p48_va),
            p48_va + 0x68: u64(xf_va),
            xf_va: u64(vt_xf), vt_xf + 0x100: u64(vfn100),
            self_va + 0x300: u8(b300),
            self_va + 0x318: f32(10.0) + f32(0.0) + f32(20.0),
            self_va + 0x38c: f32(1.0) + f32(2.0) + f32(3.0),
            self_va + 0x460: u32(w460),
        }
        def s_log3(ctx, a): ctx.log.append(("call", a, ctx.get_x(0), ctx.get_x(1)))
        def s_7610(ctx, a, a18=r18, a1c=r1c):
            ctx.wr(ctx.get_x(1), u8(a18)); ctx.wr(ctx.get_x(2), u8(a1c)); ctx.set_x(0, 1)
        def s_8d40(ctx, a, x=sx, z=sz):
            ctx.set_s(0, x); ctx.set_s(1, 4.5); ctx.set_s(2, z)
        def s_8230(ctx, a, ok=ok8230): ctx.log.append(("8230",)); ctx.set_x(0, ok)
        def s_v100(ctx, a): ctx.log.append(("v100", ctx.get_x(0), ctx.rd(ctx.get_x(1), 12)))
        h.run_both(
            0x01585970, x_in={0: self_va}, mem_init=mem,
            check_ranges=[(self_va + 0x38c, 12)],
            stubs={0x01587b60: s_log3, 0x015883f0: s_log3, 0x01587610: s_7610,
                   0x01588d40: s_8d40, 0x01588230: s_8230, vfn100: s_v100, 0x01588db0: s_log3},
            label=f"5970_{lbl}",
        )

    # ---- 7g. 0x01585630 Fish_calcP1State ----
    rng_slot = h.rd_clean64(0x042d2b68)
    vt_360   = HEAP_BASE + 0x2A00
    vt_330   = HEAP_BASE + 0x2B00
    v360_f0  = STUB_BASE + 0x180
    v330_f0  = STUB_BASE + 0x1A0
    fmin_va  = HEAP_BASE + 0x2C00
    fmax_va  = HEAP_BASE + 0x2C10

    for lbl, t0, fmin, fmax, r_c, r_8, dx, dz, rng_u32 in [
        ("tick_not5_local",  1.0, 2.0, 5.0, 0, 0,  0.0,  0.0, 0),
        ("tick5_min_lt_max", 4.0, 2.5, 7.5, 1, 0, 50.0,  0.0, 0xA5A5A5A5),
        ("tick5_min_ge_max", 4.0, 8.0, 4.0, 1, 0, 10.0, 10.0, 0),
        ("remote_near",      2.0, 1.0, 2.0, 1, 0,  3.0,  4.0, 0),
    ]:
        mem = {
            self_va + 0x308: f32(-1.0),
            self_va + 0x30c: f32(t0),
            self_va + 0x330: f32(dx) + f32(0.0) + f32(dz),
            self_va + 0x38c: f32(0.0) + f32(0.0) + f32(0.0),
            rng_slot: u32(7),
            param_va + 0x360: u64(vt_360), vt_360 + 0xf0: u64(v360_f0),
            param_va + 0x330: u64(vt_330), vt_330 + 0xf0: u64(v330_f0),
            fmin_va: f32(fmin), fmax_va: f32(fmax),
        }
        def s_66e0(ctx, a): ctx.set_x(0, param_va)
        def s_v360(ctx, a): ctx.set_x(0, fmin_va)
        def s_v330(ctx, a): ctx.set_x(0, fmax_va)
        def s_e5c0(ctx, a): ctx.log.append(("tls", ctx.get_x(0))); ctx.set_x(0, 0xCAFE)
        def s_rng(ctx, a, v=rng_u32): ctx.log.append(("rng", ctx.get_x(0))); ctx.set_x(0, v)
        def s_7610(ctx, a, c1=r_c, c8=r_8):
            ctx.wr(ctx.get_x(1), u8(c8)); ctx.wr(ctx.get_x(2), u8(c1)); ctx.set_x(0, 1)
        def s_log4(ctx, a): ctx.log.append(("call", a, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
        h.run_both(
            0x01585630, x_in={0: self_va}, mem_init=mem,
            check_ranges=[(self_va + 0x308, 8)],
            stubs={0x015866e0: s_66e0, v360_f0: s_v360, v330_f0: s_v330,
                   0x0320e5c0: s_e5c0, 0x029aa0e0: s_rng, 0x01587610: s_7610,
                   0x01585800: s_log4, 0x01587980: s_log4, 0x02f068d0: s_log4, 0x01585970: s_log4},
            label=f"5630_{lbl}",
        )


# ============================================================================
# 8. Wave G — FtrActor P1 + StateMachine Pack (7 PCs)
#    0x02f06750, 0x02f068d0, 0x015e6ec0, 0x015ed170, 0x015e4b80, 0x015e4130, 0x015e6020
# ============================================================================
def test_wave_g_ftr_and_sm(h: Harness):
    sm_va  = HEAP_BASE + 0x100
    tbl_va = HEAP_BASE + 0x300
    vt_ev  = HEAP_BASE + 0x600
    fn_ent = STUB_BASE + 0x200

    # 8a. 0x02f06750 StateMachine::changeStateInner
    for lbl, old_st, old_step, nst, cnt, has_ev in [
        ("to_neg1",     2, 9, -1, 4, True),
        ("to_st2_ev",   1, 5,  2, 4, True),
        ("to_st3_null", 0, 1,  3, 4, False),
        ("oob_clamps0", 1, 2,  9, 4, True),
    ]:
        mem = {
            sm_va + 0x08: i32(old_st),
            sm_va + 0x0c: u32(old_step),
            sm_va + 0x18: i32(nst),
            sm_va + 0x28: u32(cnt),
            sm_va + 0x30: u64(tbl_va),
            tbl_va + 0 * 0x40: u64(vt_ev),
            tbl_va + 2 * 0x40: u64(vt_ev if has_ev else 0),
            tbl_va + 3 * 0x40: u64(0),
            vt_ev: u64(fn_ent),
        }
        def s_ent(ctx, a): ctx.log.append(("enter", ctx.get_x(0)))
        h.run_both(
            0x02f06750, x_in={0: sm_va}, mem_init=mem,
            check_ranges=[(sm_va, 0x38)], stubs={fn_ent: s_ent}, label=f"6750_{lbl}",
        )

    # 8b. 0x02f068d0 StateMachine::requestChangeState
    for lbl, cur_st, req_st in [("same", 3, 3), ("diff", 1, 4)]:
        mem = {sm_va + 8: u32(cur_st)}
        def s_7b0(ctx, a): ctx.log.append(("7b0", ctx.get_x(0), ctx.get_x(1)))
        h.run_both(
            0x02f068d0, x_in={0: sm_va, 1: req_st}, mem_init=mem,
            stubs={0x02f067b0: s_7b0}, check_x0=True, label=f"68d0_{lbl}",
        )

    # 8c. 0x015e6ec0, 0x015ed170, 0x015e4b80, 0x015e4130, 0x015e6020
    ftr_va = HEAP_BASE + 0x800
    mgr_res = HEAP_BASE + 0xC00
    def s_6750(ctx, a): ctx.log.append(("6750", ctx.get_x(0)))
    for pc in (0x015e6ec0, 0x015ed170):
        for b2f8 in (0, 1):
            h.run_both(
                pc, x_in={0: ftr_va}, mem_init={ftr_va + 0x2f8: u8(b2f8)},
                check_ranges=[(ftr_va + 0x290, 4)], stubs={0x02f06750: s_6750},
                label=f"{pc:x}_f{b2f8}",
            )
    h.run_both(
        0x015e4b80, x_in={0: ftr_va}, check_ranges=[(ftr_va + 0x290, 4)],
        stubs={0x02f06750: s_6750}, label="4b80",
    )
    for lbl, has_res, val32 in [("null", False, 0), ("pos", True, 5), ("zero", True, 0), ("neg", True, -3)]:
        def s_4e0(ctx, a, hr=has_res): ctx.set_x(0, mgr_res if hr else 0)
        h.run_both(
            0x015e4130, x_in={0: ftr_va},
            mem_init={mgr_res + 0x32: struct.pack("<h", val32)},
            check_ranges=[(ftr_va + 0x290, 4)],
            stubs={0x020704e0: s_4e0, 0x02f06750: s_6750}, label=f"4130_{lbl}",
        )
    vt_ftr = HEAP_BASE + 0xD00
    fn180 = STUB_BASE + 0x220
    fn240 = STUB_BASE + 0x240
    for lbl, t180, t240 in [
        ("custom_both", fn180, fn240),
        ("real_ret_240", 0x015e4b80, 0x015e4e70),
        ("real_ret_both", 0x015e4e70, 0x015ef710),
        ("real_waveh_sm", 0x015e6eb0, 0x015edfd0),
    ]:
        def s_f(ctx, a): ctx.log.append(("vcall", a, ctx.get_x(0)))
        h.run_both(
            0x015e6020, x_in={0: ftr_va},
            mem_init={ftr_va: u64(vt_ftr), vt_ftr + 0x180: u64(t180), vt_ftr + 0x240: u64(t240)},
            stubs={fn180: s_f, fn240: s_f, 0x015e4b80: s_f, 0x015e6eb0: s_f, 0x02f06900: s_f},
            label=f"6020_{lbl}",
        )


# ============================================================================
# 9. Wave G — [p1-sm-top] COLD SM Handlers (7 PCs)
#    0x01892410, 0x018ba980, 0x018b12a0, 0x01899e70, 0x0103eb60, 0x0106bc10, 0x0106e160
# ============================================================================
def test_wave_g_sm_top(h: Harness):
    self_va = HEAP_BASE + 0x100
    p300_va = HEAP_BASE + 0x900
    vt_tmr  = HEAP_BASE + 0xA00
    tmr_f0  = STUB_BASE + 0x300
    tmr_f8  = STUB_BASE + 0x320

    # 9a. 0x01892410 Insect_smIdleWalk
    for lbl, r4e20, r4e20b, t0, t1, t2, t3, id3a8, b550, r3d, r3f, r44, dist_x, st3e4 in [
        ("early_4e20",     1, 0, 0, 0, 0, 0, 0,     0, 0, 0, 0, 100.0, 0),
        ("early_4e20b",    0, 1, 0, 0, 0, 0, 0,     0, 0, 0, 0, 100.0, 0),
        ("t0_hit_id_chg5", 0, 0, 5, 3, 0, 0, 0xd97, 0, 1, 0, 0, 100.0, 0),
        ("t0_hit_b550_c8", 0, 0, 5, 3, 0, 0, 0x27c, 1, 0, 0, 1, 100.0, 0),
        ("close_st0_to1",  0, 0, 1, 0, 0, 1, 0,     0, 0, 0, 0,   1.0, 0),
        ("close_st2_call", 0, 0, 1, 0, 0, 1, 0,     0, 0, 0, 0,   1.0, 2),
        ("close_st3_chg1", 0, 0, 1, 0, 0, 1, 0,     0, 0, 0, 0,   1.0, 3),
        ("far_t3_match",   0, 0, 5, 0, 7, 9, 0,     0, 0, 0, 0, 100.0, 0),
    ]:
        mem = {
            self_va + 0x300: u64(p300_va),
            self_va + 0x328: f32(0.0) + f32(0.0) + f32(0.0),
            self_va + 0x3a8: u32(id3a8),
            self_va + 0x3d0: u64(0x5555),
            self_va + 0x3e4: u32(st3e4),
            self_va + 0x4a0: f32(5.0),
            self_va + 0x4a8: u64(vt_tmr), self_va + 0x4b4: u32(99), self_va + 0x4b8: u32(9), self_va + 0x4bc: u8(0),
            self_va + 0x4c8: u64(vt_tmr), self_va + 0x4d4: u32(42), self_va + 0x4d8: u32(5), self_va + 0x4dc: u8(1),
            self_va + 0x4f8: u64(vt_tmr), self_va + 0x504: u32(77), self_va + 0x508: u32(7), self_va + 0x50c: u8(0),
            self_va + 0x538: u64(vt_tmr), self_va + 0x544: u32(88), self_va + 0x548: u32(3), self_va + 0x54c: u8(1),
            self_va + 0x550: u8(b550),
            p300_va + 0x278: f32(dist_x) + f32(0.0) + f32(0.0),
            vt_tmr: u64(tmr_f0) + u64(tmr_f8),
        }
        def s_tmr(ctx, a, vt0=t0, vt1=t1, vt2=t2, vt3=t3):
            off = ctx.get_x(0) - self_va
            mp = {0x4c8: vt0, 0x538: vt1, 0x4f8: vt2, 0x4a8: vt3}
            ctx.log.append(("tmr", a, off))
            ctx.set_x(0, mp[off])
        def mk_ret(v):
            def fn(ctx, a): ctx.log.append(("r", a, ctx.get_x(0))); ctx.set_x(0, v)
            return fn
        def s_log(ctx, a): ctx.log.append(("call", a, ctx.get_x(0), ctx.get_x(1)))
        h.run_both(
            0x01892410, x_in={0: self_va}, mem_init=mem,
            check_ranges=[(self_va + 0x3e0, 0x1e0)],
            stubs={
                0x01954e20: mk_ret(r4e20), 0x01884e20: mk_ret(r4e20b),
                tmr_f0: s_tmr, tmr_f8: s_tmr,
                0x01893d00: mk_ret(r3d), 0x01893f90: mk_ret(r3f), 0x01894490: mk_ret(r44),
                0x01893870: s_log, 0x02f068d0: s_log,
            },
            label=f"2410_{lbl}",
        )

    # 9b. 0x018ba980 & 0x018b12a0
    for lbl, rde, r1, r2 in [
        ("de0", 0, 1, 1), ("r1_0", 1, 0, 1), ("chg4", 1, 1, 1), ("die", 1, 1, 0),
    ]:
        def mk(v): return lambda ctx, a: (ctx.log.append(("r", a)), ctx.set_x(0, v))
        def s_t(ctx, a): ctx.log.append(("tail", a, ctx.get_x(0), ctx.get_x(1)))
        h.run_both(
            0x018ba980, x_in={0: self_va},
            stubs={0x01885de0: mk(rde), 0x018bb130: mk(r1), 0x018b9fc0: mk(r2),
                   0x02f068d0: s_t, 0x01884d20: s_t},
            label=f"a980_{lbl}",
        )
    for lbl, rde, r1 in [("de0", 0, 1), ("r0", 1, 0), ("r1_chg4", 1, 1), ("r2_die", 1, 2)]:
        def mk(v): return lambda ctx, a: (ctx.log.append(("r", a)), ctx.set_x(0, v))
        def s_t(ctx, a): ctx.log.append(("tail", a, ctx.get_x(0), ctx.get_x(1)))
        h.run_both(
            0x018b12a0, x_in={0: self_va},
            stubs={0x01885de0: mk(rde), 0x018b1910: mk(r1), 0x02f068d0: s_t, 0x01884d20: s_t},
            label=f"12a0_{lbl}",
        )

    # 9c. 0x01899e70 Insect_smFlyCycle
    p4d8 = HEAP_BASE + 0xC00
    vt_188 = HEAP_BASE + 0xF00
    v188_f0 = STUB_BASE + 0x340
    ang_va = HEAP_BASE + 0xF80
    f73f0 = h.rd_clean64(0x042d73f0)
    for lbl, b3b4, rcaa, rf00, s40c, r4e20, b4b0, ree0, eq490, t0, eq508, t1 in [
        ("b3b4_0_hit",    0, 1, 0, 0.0, 0, 0, 0, 0, 0, 0, 0),
        ("b3b4_0_miss",   0, 0, 0, 0.0, 0, 0, 0, 0, 0, 0, 0),
        ("b3b4_1_rf00_0", 1, 0, 0, 0.0, 0, 0, 0, 0, 0, 0, 0),
        ("b3b4_1_4e20_1", 1, 0, 1, 0.0, 1, 0, 0, 0, 0, 0, 0),
        ("b4b0_0_eq490",  1, 0, 1, 1.0, 0, 0, 1, 1, 0, 0, 0),
        ("b4b0_1_eq508",  1, 0, 1, 0.0, 0, 1, 0, 0, 5, 1, 7),
        ("b4b0_1_ne508",  1, 0, 1, 1.0, 0, 1, 1, 0, 5, 0, 0),
    ]:
        mem = {
            self_va + 0x3b4: u8(b3b4),
            self_va + 0x3d0: u64(0x4444),
            self_va + 0x3fa: u8(0xAA),
            self_va + 0x40c: f32(s40c),
            self_va + 0x490: u32(10), self_va + 0x498: u32(10 if eq490 else 20),
            self_va + 0x4a0: u32(123),
            self_va + 0x4b0: u8(b4b0),
            self_va + 0x4d8: u64(p4d8),
            p4d8 + 0x188: u64(vt_188), vt_188 + 0xf0: u64(v188_f0),
            ang_va: f32(1.25),
            f73f0: u32(0x13579BDF),
            self_va + 0x4e8: u64(vt_tmr), self_va + 0x4f8: u32(5), self_va + 0x4fc: u8(0),
            self_va + 0x508: u32(3), self_va + 0x50c: u32(9), self_va + 0x510: u32(3 if eq508 else 4),
            self_va + 0x530: u64(vt_tmr), self_va + 0x53c: u32(11), self_va + 0x540: u32(7), self_va + 0x544: u8(1),
            self_va + 0x550: u8(0),
            vt_tmr: u64(tmr_f0) + u64(tmr_f8),
        }
        def s_tmr2(ctx, a, vt0=t0, vt1=t1):
            off = ctx.get_x(0) - self_va
            ctx.log.append(("tmr", a, off))
            ctx.set_x(0, vt0 if off == 0x4e8 else vt1)
        def mk(v): return lambda ctx, a: (ctx.log.append(("r", a, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))), ctx.set_x(0, v))
        def s_vf0(ctx, a): ctx.set_x(0, ang_va)
        def s_log(ctx, a): ctx.log.append(("call", a, ctx.get_x(0), ctx.get_x(1)))
        h.run_both(
            0x01899e70, x_in={0: self_va}, mem_init=mem,
            check_ranges=[(self_va + 0x3b4, 0x1a0)],
            stubs={
                0x0189af60: s_log, v188_f0: s_vf0, 0x0101caa0: mk(rcaa),
                0x0189a7c0: s_log, 0x01886ec0: s_log,
                0x01197f00: mk(rf00), 0x01197f10: s_log, 0x01197f20: s_log,
                0x01954e20: mk(r4e20), 0x01886ee0: mk(ree0), 0x0189ac50: s_log,
                0x01885de0: mk(1), 0x0189aa50: s_log, 0x02f068d0: s_log,
                0x018d8c70: mk(0x77), 0x018857a0: s_log,
                tmr_f0: s_tmr2, tmr_f8: s_tmr2,
            },
            label=f"9e70_{lbl}",
        )

    # 9d. 0x0103eb60 GrowUp_smExec
    for lbl, r810, rfc0, rbf0, r6a0, rf70 in [
        ("save0",  0,  0, 0, 1, 1),
        ("time_n", 1, -1, 0, 1, 1),
        ("bf0_1",  1,  0, 1, 1, 1),
        ("6a0_0",  1,  1, 0, 0, 1),
        ("f70_0",  1,  1, 0, 1, 0),
        ("full",   1,  1, 0, 1, 1),
    ]:
        def s_712(ctx, a): ctx.wr(ctx.get_x(8), u8(2))
        def mk(v): return lambda ctx, a: (ctx.log.append(("r", a)), ctx.set_x(0, v & 0xffffffff))
        def s_780(ctx, a): ctx.log.append(("780", ctx.get_x(0)))
        def s_cpy(ctx, a):
            n = ctx.get_x(2)
            ctx.wr(ctx.get_x(0), ctx.rd(ctx.get_x(1), n))
            ctx.log.append(("cpy", n))
        def s_da0(ctx, a):
            ctx.log.append(("da0", ctx.rd(ctx.get_x(0) + 0x14, 7), ctx.rd(ctx.get_x(2), 0x15)))
        h.run_both(
            0x0103eb60, x_in={0: self_va},
            stubs={0x01e712f0: s_712, 0x01f4a810: mk(r810), 0x011fc000: mk(rfc0),
                   0x02070bf0: mk(rbf0), 0x0257a6a0: mk(r6a0), 0x011f5f70: mk(rf70),
                   0x02990780: s_780, 0x0320e430: s_cpy, 0x01fefda0: s_da0},
            label=f"eb60_{lbl}",
        )

    # 9e. 0x0106bc10 EventTrigger_smExec
    vt_288 = HEAP_BASE + 0x1100
    f_288_0 = STUB_BASE + 0x360
    f_288_10 = STUB_BASE + 0x380
    c88_va = h.rd_clean64(0x042d1c88)
    for lbl, r10, r0, r87f0 in [
        ("r10_0_f0", 0, 0, 0),
        ("r10_0_f1", 0, 0, 1),
        ("r10_1_r0_0", 1, 0, 1),
        ("r10_1_r0_1_f1", 1, 1, 1),
    ]:
        mem = {
            self_va + 0x288: u64(vt_288),
            vt_288: u64(f_288_0), vt_288 + 0x10: u64(f_288_10),
            c88_va: u32(0x42),
        }
        def s_712(ctx, a): ctx.wr(ctx.get_x(8), u8(1))
        def mk(v): return lambda ctx, a: (ctx.log.append(("r", a, ctx.get_x(1))), ctx.set_x(0, v))
        def s_6c0(ctx, a): ctx.log.append(("6c0", ctx.get_x(0)))
        h.run_both(
            0x0106bc10, x_in={0: self_va}, mem_init=mem,
            stubs={f_288_10: mk(r10), f_288_0: mk(r0), 0x01e712f0: s_712,
                   0x01e887f0: mk(r87f0), 0x011ef6c0: s_6c0},
            label=f"bc10_{lbl}",
        )

    # 9f. 0x0106e160 TownNews_smExec
    for lbl, r810, r8d0, r6a0, r3d0 in [
        ("save0", 0, 1, 1, 1),
        ("res0",  1, 0, 1, 1),
        ("6a0_0", 1, 1, 0, 1),
        ("3d0_0", 1, 1, 1, 0),
        ("fire",  1, 1, 1, 1),
    ]:
        def s_712(ctx, a): ctx.wr(ctx.get_x(8), u8(0))
        def mk(v): return lambda ctx, a: (ctx.log.append(("r", a)), ctx.set_x(0, v))
        def s_200(ctx, a): ctx.log.append(("200",))
        h.run_both(
            0x0106e160, x_in={0: self_va},
            stubs={0x01e712f0: s_712, 0x01f4a810: mk(r810), 0x01f4a8d0: mk(r8d0),
                   0x0257a6a0: mk(r6a0), 0x011f63d0: mk(r3d0), 0x0106e200: s_200},
            label=f"e160_{lbl}",
        )


# ============================================================================
# 10. Wave G — Field/Actor Helpers (5 PCs)
#     0x01493070, 0x014bd270, 0x014937b0, 0x01885a70, 0x0149f6e0
# ============================================================================
def test_wave_g_field_helpers(h: Harness):
    # 10a. 0x01493070 FieldObjMgr_syncModel
    self_va = HEAP_BASE + 0x100
    obj_va  = HEAP_BASE + 0x500
    vt_obj  = HEAP_BASE + 0x600
    p60_va  = HEAP_BASE + 0x700
    vt_p60  = HEAP_BASE + 0x800
    vfn_20  = STUB_BASE + 0x400
    vfn_10  = STUB_BASE + 0x420
    g1_va   = h.rd_clean64(0x042e2248)
    ti1_va  = h.rd_clean64(0x042e2250)
    g2_va   = h.rd_clean64(0x042d2578)
    ti2_va  = h.rd_clean64(0x042d2580)
    out_2f0 = 0x044342f0

    for lbl, id234, has_obj, r1, w174, has_p60, r2, g1, g2 in [
        ("id0_early",    0, True,  1, 0, True,  1, 1, 1),
        ("null_obj",     5, False, 1, 0, True,  1, 1, 1),
        ("rtti1_fail",   5, True,  0, 0, True,  1, 1, 1),
        ("w174_nz",      5, True,  1, 1, True,  1, 1, 1),
        ("full_sync",    5, True,  1, 0, True,  1, 1, 1),
        ("uninit_both",  5, True,  1, 0, True,  1, 0, 0),
        ("null_p60",     5, True,  1, 0, False, 1, 1, 0),
    ]:
        mem = {
            self_va + 0x60: u64(p60_va if has_p60 else 0),
            self_va + 0x174: u32(w174),
            self_va + 0x230: u32(0x123456),
            self_va + 0x234: u32(id234),
            obj_va: u64(vt_obj), vt_obj + 0x20: u64(vfn_20),
            p60_va: u64(vt_p60), vt_p60 + 0x10: u64(vfn_10),
            g1_va: u8(g1), ti1_va: u64(0),
            g2_va: u8(g2), ti2_va: u64(0),
            out_2f0: u32(0),
        }
        def s_fb30(ctx, a, ho=has_obj):
            ctx.wr(ctx.get_x(0), u64(obj_va if ho else 0) + u8(1) + u8(1) + u8(1))
        def s_v20(ctx, a, ok=r1): ctx.set_x(0, ok)
        def s_v10(ctx, a, ok=r2): ctx.set_x(0, ok)
        def s_d950(ctx, a): ctx.log.append(("d950", ctx.get_x(0), ctx.get_x(1)))
        def s_acq(ctx, a): ctx.log.append(("acq", ctx.get_x(0))); ctx.set_x(0, 1)
        def s_rel(ctx, a): ctx.log.append(("rel", ctx.get_x(0))); ctx.wr(ctx.get_x(0), u8(1))
        def s_fcc0(ctx, a): ctx.log.append(("fcc0",))
        h.run_both(
            0x01493070, x_in={0: self_va}, mem_init=mem,
            check_ranges=[(out_2f0, 4), (ti1_va, 8), (ti2_va, 8)],
            stubs={0x0103fb30: s_fb30, vfn_20: s_v20, vfn_10: s_v10, 0x0149d950: s_d950,
                   0x0320e3e0: s_acq, 0x0320e3f0: s_rel, 0x0103fcc0: s_fcc0},
            label=f"3070_{lbl}",
        )

    # 10b. 0x014bd270 FieldObjMgr_isWinterAnim
    cd0_slot = h.rd_clean64(0x042d1cd0)
    for lbl, mon, day in [
        ("jan_6", 1, 6), ("jan_7", 1, 7), ("jan_neg", 1, -1),
        ("dec_14", 12, 14), ("dec_15", 12, 15), ("dec_neg", 12, -5), ("jul_10", 7, 10),
    ]:
        raw = ((day & 0xff) << 24) | ((mon & 0xff) << 16) | 0x07e4
        def s_d800(ctx, a, v=raw): ctx.set_x(0, v)
        h.run_both(
            0x014bd270, mem_init={cd0_slot: u64(0x7777)},
            stubs={0x011fd800: s_d800}, check_x0=True, label=f"d270_{lbl}",
        )

    # 10c. 0x014937b0 FieldObjEntry_calcP1Sec
    df0_slot = h.rd_clean64(0x042d0df0)
    g2f8_va  = h.rd_clean64(0x042e22f8)
    tbl300   = h.rd_clean64(0x042e2300)
    arr300   = HEAP_BASE + 0x1000
    for lbl, d0_val, cnt_p, f20, f6d0, w7040, kind, g_init, faf0 in [
        ("fast_bit26_0", 0x00000000, 1, 1, 1, 0, 2, 1, 1),
        ("multiplayer",  0x04000000, 2, 1, 1, 0, 2, 1, 1),
        ("kind2_w0_0",   0x04000000, 1, 1, 1, 0, 2, 1, 1),
        ("kind3_w0_1",   0x04000000, 1, 1, 1, 1, 3, 0, 1),
        ("kind3_w0_0",   0x04000000, 1, 1, 1, 0, 3, 1, 1),
        ("kind2_af0_0",  0x04000000, 1, 1, 1, 0, 4, 1, 0),
        ("kind8_oob",    0x04000000, 1, 1, 1, 0, 8, 1, 1),
    ]:
        mem = {
            self_va + 0xc0: u32(1),
            self_va + 0xd0: u64(d0_val | 0x55),
            df0_slot: u64(0x8888),
            g2f8_va: u8(g_init),
            tbl300: u32(4) + u32(0) + u64(arr300),
            arr300 + 4: u32(kind),
        }
        def mk(v): return lambda ctx, a: (ctx.log.append(("r", a)), ctx.set_x(0, v))
        def s_log(ctx, a): ctx.log.append(("call", a, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
        def s_acq(ctx, a): ctx.log.append(("acq",)); ctx.set_x(0, 1)
        def s_rel(ctx, a): ctx.log.append(("rel",)); ctx.wr(ctx.get_x(0), u8(1))
        h.run_both(
            0x014937b0, x_in={0: self_va}, mem_init=mem,
            check_ranges=[(self_va + 0xd0, 8)],
            stubs={
                0x01bc82d0: mk(cnt_p), 0x01f58f20: mk(f20), 0x014d4a90: s_log,
                0x014d66d0: mk(f6d0), 0x014d7040: mk(w7040),
                0x0320e3e0: s_acq, 0x0149b2b0: s_log, 0x0320e3f0: s_rel,
                0x01a13760: s_log, 0x01a13fe0: s_log, 0x01f58af0: mk(faf0),
                0x014d70a0: s_log, 0x01f589e0: s_log, 0x014ad1f0: s_log, 0x01a13820: s_log,
            },
            label=f"37b0_{lbl}",
        )

    # 10d. 0x01885a70 Insect_calcP2Pos
    vt_ins = HEAP_BASE + 0x1200
    f210   = STUB_BASE + 0x440
    f1f0   = STUB_BASE + 0x460
    f1f8   = STUB_BASE + 0x480
    pos_va = HEAP_BASE + 0x1500
    for lbl, st3e4, r210, has_p3d0, rbd0 in [
        ("st1_ok_full",   1, 1, True,  0xBEEF),
        ("st1_fail_null", 1, 0, False, 0),
        ("st0_bd0_null",  0, 0, True,  0),
    ]:
        mem = {
            self_va: u64(vt_ins),
            self_va + 0x3d0: u64(0x7777 if has_p3d0 else 0),
            self_va + 0x3e4: u32(st3e4),
            vt_ins + 0x1f0: u64(f1f0), vt_ins + 0x1f8: u64(f1f8), vt_ins + 0x210: u64(f210),
            pos_va: f32(1.0) + f32(2.5) + f32(-3.25),
        }
        def s_210(ctx, a, v=r210): ctx.set_x(0, v)
        def s_9080(ctx, a): ctx.log.append(("9080", ctx.get_x(0)))
        def s_bd0(ctx, a, v=rbd0): ctx.set_x(0, v)
        def s_d10(ctx, a): ctx.set_x(0, pos_va)
        def s_1f0(ctx, a): ctx.set_s(0, 0.75)
        def s_1f8(ctx, a): ctx.set_s(0, -1.5)
        def s_bc0(ctx, a): ctx.set_s(0, 4.25)
        def s_b60(ctx, a):
            ctx.log.append(("b60", ctx.get_x(0), ctx.rd(ctx.get_x(1), 12), ctx.get_s_bits(0), ctx.get_s_bits(1)))
        h.run_both(
            0x01885a70, x_in={0: self_va}, mem_init=mem,
            check_ranges=[(self_va + 0x3e4, 4)],
            stubs={f210: s_210, 0x018d9080: s_9080, 0x01953bd0: s_bd0, 0x01197d10: s_d10,
                   f1f0: s_1f0, f1f8: s_1f8, 0x01953bc0: s_bc0, 0x01155b60: s_b60},
            label=f"5a70_{lbl}",
        )

    # 10e. 0x0149f6e0 FieldObjSubMgr_calcP1
    sub_va  = HEAP_BASE + 0x10000
    mgr_e60 = HEAP_BASE + 0x40000
    g_e60   = h.rd_clean64(0x042d3e60)
    g_3d0   = h.rd_clean64(0x042e23d0)
    r0_buf  = HEAP_BASE + 0x50000
    r2_buf  = HEAP_BASE + 0x50400
    vt_ring = HEAP_BASE + 0x50800
    fn_ring = STUB_BASE + 0x4A0

    for lbl, n_ev, fl_3d0, r_d90, r_f70, n_comp, r0_cnt, r2_cnt in [
        ("empty_fast", 0, 0, 0, 0, 0, 0, 0),
        ("full_rings", 2, 1, 0, 1, 3, 2, 2),
        ("flag9_only", 0, 8, 1, 0, 2, 0, 1),
    ]:
        mem = {
            g_e60: u64(mgr_e60),
            mgr_e60 + 0x9150: u32(n_ev),
            mgr_e60 + 0x87f0: u32(1) + u32(2) + u32(3) + u32(4) + u32(5) + u32(6),
            g_3d0: u16(fl_3d0),
            sub_va + 0x18e08: u32(n_comp),
            sub_va + 0x278 + 0 * 0x50 + 0x44: u8(0),
            sub_va + 0x278 + 1 * 0x50 + 0x44: u8(8),
            sub_va + 0x278 + 2 * 0x50 + 0x44: u8(8),
            # Ring 0 at sub_va + 0x143c8 (wrapping cap=3, head=2, cnt=r0_cnt)
            sub_va + 0x143c8 + 0x00: u64(r0_buf),
            sub_va + 0x143c8 + 0x08: u32(3) + u32(2) + u32(r0_cnt),
            r0_buf + 0 * 16: u64(vt_ring), r0_buf + 2 * 16: u64(vt_ring),
            vt_ring: u64(fn_ring),
            # Ring 2 (0x18 stride) at sub_va + 0x143c8 + 0x30
            sub_va + 0x143c8 + 0x30: u64(r2_buf),
            sub_va + 0x143c8 + 0x38: u32(2) + u32(1) + u32(r2_cnt),
        }
        def s_log(ctx, a): ctx.log.append(("call", a, ctx.get_x(0)))
        def s_090(ctx, a): ctx.log.append(("090", ctx.get_x(0))); ctx.set_x(0, 0xABCD)
        def s_200(ctx, a): ctx.log.append(("200", ctx.get_x(0), ctx.rd(ctx.get_x(1), 0x1e)))
        def s_0d0(ctx, a): ctx.log.append(("0d0", ctx.get_x(0), ctx.rd(ctx.get_x(1) + 0x10, 0x19)))
        def mk(v): return lambda ctx, a: (ctx.log.append(("r", a)), ctx.set_x(0, v))
        h.run_both(
            0x0149f6e0, x_in={0: sub_va}, mem_init=mem,
            check_ranges=[(mgr_e60 + 0x9150, 4), (g_3d0, 2), (sub_va + 0x18e08, 4), (sub_va + 0x143c8, 0x60)],
            stubs={
                0x014be1c0: s_log, 0x02650090: s_090, 0x02636200: s_200,
                0x014a1d90: mk(r_d90), 0x014a1f70: mk(r_f70),
                0x014d9d60: s_log, 0x014d9e20: s_log, 0x0149fb00: s_log,
                0x026500d0: s_0d0, 0x0149fcd0: s_log, 0x0149fe30: s_log,
                fn_ring: s_log, 0x0152b3e0: s_log, 0x0149ff60: s_log,
            },
            label=f"f6e0_{lbl}",
        )


# ============================================================================
# 11. Wave G — P0 Fast-Path Pack (5 PCs)
#     0x0102e370, 0x010262b0, 0x01dbab20, 0x010d45c0, 0x010c2a10
# ============================================================================
def test_wave_g_p0_fastpath(h: Harness):
    obj_va = HEAP_BASE + 0x100
    vt_va  = HEAP_BASE + 0x400
    f168   = STUB_BASE + 0x500

    # 11a. 0x0102e370 Actor_vfn168Thunk
    def s_168(ctx, a): ctx.log.append(("168", ctx.get_x(0), ctx.get_x(1)))
    h.run_both(
        0x0102e370, x_in={0: obj_va, 1: 0x99},
        mem_init={obj_va: u64(vt_va), vt_va + 0x168: u64(f168)},
        stubs={f168: s_168}, label="e370_thunk",
    )

    # 11b. 0x010262b0 Actor_setUniformScale
    for val in (0.0, 1.0, -3.5, 123.456):
        h.run_both(
            0x010262b0, x_in={0: obj_va}, s_in={0: val},
            check_ranges=[(obj_va + 0x2a0, 12)], label=f"62b0_{val}",
        )

    # 11c. 0x01dbab20 ModelComp_calcP2_thunk -> 0x01043e50
    def s_3e50(ctx, a): ctx.log.append(("3e50", ctx.get_x(0)))
    h.run_both(0x01dbab20, x_in={0: obj_va}, stubs={0x01043e50: s_3e50}, label="ab20_thunk")

    # 11d. 0x010d45c0 JobQueue_submitTask
    desc_va = HEAP_BASE + 0x600
    for lbl, has_q, dep in [("null_q", False, 0), ("dep0", True, 0), ("dep_nz", True, 0x55AA)]:
        mem = {
            obj_va + 0x08: u64(0x11112222),
            obj_va + 0x20: u64(0x33334444 if has_q else 0),
            desc_va + 0x00: u32(0x7),
            desc_va + 0x08: u64(0xAAAAAAAA),
            desc_va + 0x10: u64(0xBBBBBBBB),
            desc_va + 0x18: u64(dep),
            desc_va + 0x20: u64(0xCCCCCCCC),
            desc_va + 0x30: u64(0xDDDDDDDD),
        }
        def s_1820(ctx, a):
            req = ctx.get_x(1)
            job = struct.unpack("<Q", ctx.rd(req + 8, 8))[0]
            ctx.log.append(("1820", ctx.get_x(0), ctx.rd(req, 0x18), ctx.rd(job, 0x50)))
        h.run_both(
            0x010d45c0, x_in={0: obj_va, 1: desc_va}, mem_init=mem,
            stubs={0x03201820: s_1820}, label=f"45c0_{lbl}",
        )

    # 11e. 0x010c2a10 AsysParalell_submit
    def s_45c0(ctx, a):
        ctx.log.append(("45c0", ctx.get_x(0), ctx.rd(ctx.get_x(1), 0x38)))
    h.run_both(
        0x010c2a10, x_in={0: obj_va, 1: 0xDEAD1234},
        stubs={0x010d45c0: s_45c0}, label="2a10_submit",
    )


# ============================================================================
# 12. Wave H — FtrActor vt+0x180 & General P1 COLD Pack (7 PCs)
#     0x015e6eb0, 0x01e5a550, 0x01047130, 0x01e712f0,
#     0x01e887f0, 0x0149d960, 0x01dbb050
# ============================================================================
def run_counter(ctx: StubCtx, state: dict) -> int:
    k = id(ctx.log)
    v = state.get(k, 0)
    state[k] = v + 1
    return v


def test_wave_h_general_p1(h: Harness):
    obj_va = HEAP_BASE + 0x100

    # 12a. 0x015e6eb0 FtrActor vt+0x180 -> 0x02f06900(self + 0x278)
    def s_6900(ctx, a): ctx.log.append(("6900", ctx.get_x(0)))
    h.run_both(0x015e6eb0, x_in={0: obj_va}, stubs={0x02f06900: s_6900}, label="6eb0_thunk")

    # 12b. 0x01e5a550 PlayerBase::calcPhase1 -> 0x017bde90(self)
    def s_de90(ctx, a): ctx.log.append(("de90", ctx.get_x(0)))
    h.run_both(0x01e5a550, x_in={0: obj_va}, stubs={0x017bde90: s_de90}, label="a550_thunk")

    # 12c. 0x01047130 ModelComp::isAnimReady
    p890 = HEAP_BASE + 0x1000
    for lbl, ptr, b_a6, b_ac in [
        ("null", 0, 0, 0),
        ("a6_0", p890, 0, 0),
        ("a6_1_ac_0", p890, 1, 0),
        ("a6_1_ac_1", p890, 1, 1),
        ("a6_2_ac_7", p890, 2, 7),
    ]:
        mem = {obj_va + 0x890: u64(ptr), p890 + 0xa6: u8(b_a6), p890 + 0xac: u8(b_ac)}
        h.run_both(0x01047130, x_in={0: obj_va}, mem_init=mem, check_x0=True, label=f"7130_{lbl}")

    # 12d. 0x01e712f0 GetActivePlayerId (sret in x8)
    sret_va = HEAP_BASE + 0x2000
    id5d30  = HEAP_BASE + 0x2100
    mgr3e00 = HEAP_BASE + 0x3000
    slot3e  = h.rd_clean64(0x042d3e00)
    slotdf  = h.rd_clean64(0x042d0df0)
    for lbl, ok1, r5d00, has3e, ok2, hasdf, ok3 in [
        ("path1_5d30",   1, 0, False, 0, False, 0),
        ("path2_3e00",   0, 1, True,  1, False, 0),
        ("path3_df0",    0, 1, True,  0, True,  1),
        ("path4_def",    0, 0, False, 0, True,  0),
        ("path4_null",   0, 1, False, 0, False, 0),
    ]:
        mem = {
            slot3e: u64(mgr3e00 if has3e else 0),
            slotdf: u64(0x5555 if hasdf else 0),
            id5d30: u8(2),
            mgr3e00 + 0xd2d: u8(3),
            sret_va: u8(0xAA),
        }
        call_i = [0]
        def s_5d30(ctx, a): ctx.set_x(0, id5d30)
        def s_5d00(ctx, a, v=r5d00): ctx.set_x(0, v)
        def s_4020(ctx, a, o1=ok1, o2=ok2, o3=ok3):
            x0 = ctx.get_x(0)
            ctx.log.append(("4020", x0))
            if x0 == id5d30: ctx.set_x(0, o1)
            elif x0 == mgr3e00 + 0xd2d: ctx.set_x(0, o2)
            else: ctx.set_x(0, o3)
        def s_3fc0(ctx, a):
            ctx.log.append(("3fc0", ctx.get_x(0), ctx.get_x(1)))
            ctx.wr(ctx.get_x(0), u8(0x42))
        def s_8610(ctx, a):
            ctx.log.append(("8610", ctx.get_x(0), ctx.get_x(8)))
            ctx.wr(ctx.get_x(8), u8(5))
        h.run_both(
            0x01e712f0, x_in={8: sret_va}, mem_init=mem,
            check_ranges=[(sret_va, 4)],
            stubs={0x01e25d30: s_5d30, 0x01e25d00: s_5d00, 0x01da4020: s_4020,
                   0x01da3fc0: s_3fc0, 0x01bc8610: s_8610},
            label=f"12f0_{lbl}",
        )

    # 12e. 0x01e887f0 CheckPlayerEventFlag
    for lbl, r5d00, r850 in [("fast_0", 1, 0), ("fast_1", 1, 1), ("slow_0", 0, 0), ("slow_3", 0, 3)]:
        def s_5d00(ctx, a, v=r5d00): ctx.set_x(0, v)
        def s_12f0(ctx, a):
            ctx.log.append(("12f0",))
            ctx.wr(ctx.get_x(8), u8(0x7))
        def s_8850(ctx, a, v=r850):
            ctx.log.append(("8850", ctx.rd(ctx.get_x(0), 1) if r5d00 == 0 else ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            ctx.set_x(0, v)
        h.run_both(
            0x01e887f0, x_in={0: obj_va, 1: 0x123},
            stubs={0x01e25d00: s_5d00, 0x01e712f0: s_12f0, 0x01e88850: s_8850},
            check_x0=True, label=f"87f0_{lbl}",
        )

    # 12f. 0x0149d960 FieldObjSubMgr::calcPhase1Main
    sub_va  = HEAP_BASE + 0x10000
    g_df0   = h.rd_clean64(0x042d0df0)
    g_e60   = h.rd_clean64(0x042d3e60)
    g_3d0   = h.rd_clean64(0x042e23d0)
    g_3a0   = h.rd_clean64(0x042e23a0)
    g_398   = h.rd_clean64(0x042e2398)
    for lbl, n_pl, q_cnt, n_ent, fl3d0, val_vs, fed_ev in [
        ("sp_empty",  1, 0, 0, 0x10, 0, 1),
        ("mp_full",   2, 2, 3, 0x00, 1, 0),
        ("sp_no_ev",  1, 1, 2, 0x00, 0, 0),
    ]:
        mem = {
            g_df0: u64(0x7001),
            g_e60: u64(0x7002),
            g_3d0: u16(fl3d0),
            g_3a0: u8(0),
            sub_va + 0x18e08: u32(n_ent),
            sub_va + 0x18e10: u32(q_cnt),
            # 3 entries: [0] bit3=1 id=-2, [1] bit3=1 id=5, [2] bit3=0
            sub_va + 0x278 + 0 * 0x50 + 0x00: struct.pack("<h", -2),
            sub_va + 0x278 + 0 * 0x50 + 0x44: u8(8),
            sub_va + 0x278 + 1 * 0x50 + 0x00: struct.pack("<h", 5),
            sub_va + 0x278 + 1 * 0x50 + 0x44: u8(8),
            sub_va + 0x278 + 2 * 0x50 + 0x44: u8(0),
            # cooldown bytes at x22 + 0x28..0x100 step 0x18
            sub_va + 0x18e08 + 0x28: u8(3),
            sub_va + 0x18e08 + 0x40: u8(0),
            sub_va + 0x18e08 + 0x100: u8(1),
        }
        # 16 float-decay entries at g_398 (stride 0x18)
        for k in range(16):
            e_va = g_398 + k * 0x18
            if k == 0:
                mem[e_va + 8] = u32(5) + u32(6) + f32(4.75)   # < 5.0f -> +0.25f, flag=1
            elif k == 1:
                mem[e_va + 8] = u32(7) + u32(8) + f32(5.0)    # >= 5.0f -> reset 1.0f, -123
            else:
                mem[e_va + 8] = u32(0xffffff85) + u32(0xffffff85) + f32(1.0)
        # 24 grid entries at sub_va + 0x14098 (stride 0x10)
        for k in range(24):
            mem[sub_va + 0x14098 + k * 0x10 + 8] = u32(9 if k == 2 else 0xffffffff)

        def mk(v): return lambda ctx, a: (ctx.log.append(("r", a)), ctx.set_x(0, v))
        def s_log(ctx, a): ctx.log.append(("c", a, ctx.get_x(1) if a in (0x014a1a70, 0x014a1b60, 0x01fed4e0) else 0))
        def s_5b30(ctx, a): ctx.log.append(("5b30",)); ctx.set_x(0, 1)
        def s_5db0(ctx, a): ctx.log.append(("5db0",)); ctx.set_x(0, 1)
        def s_a400(ctx, a): ctx.log.append(("a400", ctx.get_x(0))); ctx.set_x(0, 1)
        h.run_both(
            0x0149d960, x_in={0: sub_va}, mem_init=mem,
            check_ranges=[(g_3d0, 2), (g_3a0, 1), (g_398, 16 * 0x18), (sub_va + 0x18e08, 0x110)],
            stubs={
                0x01bc82d0: mk(n_pl), 0x01da23c0: s_log, 0x01da2400: s_log,
                0x01571be0: s_log, 0x01571af0: s_log, 0x014bfa50: s_log,
                0x014d4a90: s_log, 0x014d5b30: s_5b30, 0x014d5db0: s_5db0,
                0x014d5ca0: s_log, 0x01da27b0: s_log, 0x014da400: s_a400,
                0x014a1a70: s_log, 0x014a1b60: s_log, 0x01f44ad0: mk(val_vs),
                0x01fed4e0: mk(fed_ev), 0x0149dd80: s_log, 0x0149de60: s_log,
                0x014da490: s_log, 0x014c2960: s_log, 0x0152b3a0: s_log,
                0x0149e070: s_log, 0x0152b3e0: s_log, 0x0152b340: s_log,
                0x0152b400: s_log,
            },
            label=f"d960_{lbl}",
        )

    # 12g. 0x01dbb050 PlayerSub::calcPhase1 (972 insns COLD)
    ps_va   = HEAP_BASE + 0x10000
    own_va  = HEAP_BASE + 0x20000
    eq_base = HEAP_BASE + 0x21000  # 10 equip slots, stride 0x200
    a_id1   = HEAP_BASE + 0x24000
    a_id2   = HEAP_BASE + 0x24400
    a_top   = HEAP_BASE + 0x25000
    a_bot   = HEAP_BASE + 0x25400
    mc_top  = HEAP_BASE + 0x26000
    c_top   = HEAP_BASE + 0x26800
    c_bot   = HEAP_BASE + 0x26C00
    vt_any  = HEAP_BASE + 0x27000
    vt_ss   = HEAP_BASE + 0x27100
    str_top = HEAP_BASE + 0x27200
    str_empty = HEAP_BASE + 0x27300
    str_non   = HEAP_BASE + 0x27320
    str_168   = HEAP_BASE + 0x27340
    a60_obj = HEAP_BASE + 0x27400
    g_a60   = h.rd_clean64(0x042d2a60)
    g_f18   = h.rd_clean64(0x042d3f18)
    g_nul   = h.rd_clean64(0x042d0660)
    g_bd08  = h.rd_clean64(0x042fbd08)
    g_bd18  = h.rd_clean64(0x042fbd18)
    g_1a48  = h.rd_clean64(0x042d1a48)
    f_v10   = STUB_BASE + 0x600
    f_v18   = STUB_BASE + 0x620
    f_v20   = STUB_BASE + 0x640

    for lbl, r32310, str49a8, has_id12, has_a60, r_fe8, itm_v, all_ef, has_tops, tops_has_coat in [
        ("minimal_idle", 0, str_empty, False, False, 0, 0,  0, 0, False),
        ("full_coat_ef", 1, str_empty, True,  True,  1, 10, 1, 1, True),
        ("nonempty_str", 1, str_non,   False, True,  0, 18, 0, 0, False),
    ]:
        p0, p1, p2, p18, p20, p38, p40, pbb0, p800 = [eq_base + i * 0x200 for i in range(9)]
        mem = {
            g_a60: u64(a60_obj if has_a60 else 0),
            a60_obj + 0x15c: u32(1),
            g_f18: u64(0x6666),
            g_nul: u8(0),
            g_bd08: u8(1), g_bd18: u8(1), g_1a48: u8(1),
            0x045bdd88: u32(0x11) + u8(1),
            str_empty: b"\x00",
            str_non: b"X\x00",
            str_168: b"Y\x00",
            str_top: (b"MyCoatModel\x00" if tops_has_coat else b"MyShirtModel\x00"),
            ps_va + 0x48: u64(own_va),
            ps_va + 0xbb0: u64(pbb0),
            ps_va + 0xd1c: u32(0),
            ps_va + 0x49a8: u64(str49a8),
            ps_va + 0xa7c0 + 0x00: u64(p0),
            ps_va + 0xa7c0 + 0x08: u64(p1),
            ps_va + 0xa7c0 + 0x10: u64(p2),
            ps_va + 0xa7c0 + 0x18: u64(p18),
            ps_va + 0xa7c0 + 0x20: u64(p20),
            ps_va + 0xa7e8: u64(p38),
            ps_va + 0xa7f0: u64(p38),
            ps_va + 0xa7c0 + 0x38: u64(p38),
            ps_va + 0xa7c0 + 0x40: u64(p40),
            ps_va + 0xa800: u64(p800),
            ps_va + 0xabe8: u8(1 if r32310 else 0),
            ps_va + 0xabf5: u8(1 if r32310 else 0),
            ps_va + 0xabf8: u8(0),
            ps_va + 0xabfa: u8(1),
            own_va + 0x224: u8(3),
            own_va + 0x248: u32(2),
            p0 + 0xe8: u32(0 if all_ef else 1), p0 + 0xef: u8(all_ef), p0 + 0x28: u32(101 if has_id12 else 0),
            p1 + 0xe8: u32(0 if all_ef else 1), p1 + 0xef: u8(all_ef),
            p2 + 0xe8: u32(0 if all_ef else 1), p2 + 0xef: u8(all_ef),
            p18 + 0xe8: u32(0 if all_ef else 1), p18 + 0xef: u8(all_ef), p18 + 0x28: u32(201),
            p20 + 0xe8: u32(0 if all_ef else 1), p20 + 0xef: u8(all_ef), p20 + 0x28: u32(202),
            p40 + 0xa4: u32(0 if all_ef else 1), p40 + 0x181: u8(all_ef),
            p800 + 0xa4: u32(0 if all_ef else 1), p800 + 0x1c: u32(100 if has_id12 else 0),
            a_id1: u64(vt_any), a_id2: u64(vt_any),
            a_top + 0x60: u64(mc_top),
            mc_top + 0x278: u64(vt_ss) + u64(str_top),
            # Intrusive component lists on a_top and a_bot
            a_top + 0xb0: u64(c_top + 0x20), a_top + 0xbc: u32(0x20),
            c_top: u64(vt_any), c_top + 0x28: u64(a_top + 0xa8),
            a_bot + 0xb0: u64(c_bot + 0x20), a_bot + 0xbc: u32(0x20),
            c_bot: u64(vt_any), c_bot + 0x28: u64(a_bot + 0xa8),
            vt_any + 0x10: u64(f_v10), vt_any + 0x20: u64(f_v20),
            vt_ss + 0x18: u64(f_v18),
        }
        def s_log(ctx, a): ctx.log.append(("c", a))
        def s_ret1(ctx, a): ctx.log.append(("r1", a)); ctx.set_x(0, 1)
        def s_ret0(ctx, a): ctx.log.append(("r0", a)); ctx.set_x(0, 0)
        def s_fa40(ctx, a):
            idv = struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]
            ctx.log.append(("fa40", idv))
            out = ctx.get_x(0)
            target = {100: a_id1, 101: a_id2, 201: a_top, 202: a_bot}.get(idv, 0)
            ctx.wr(out, u64(target) + u8(1 if target else 0) + u8(1 if target else 0))
        def s_89b0(ctx, a):
            ctx.log.append(("89b0",))
            ctx.wr(ctx.get_x(0), struct.pack("<h", 5 if has_tops else -2))
        def s_c440(ctx, a):
            ctx.log.append(("c440", ctx.get_x(1)))
            ctx.wr(ctx.get_x(8) + 0x30, u64(str_168))
        def s_d000(ctx, a, v=itm_v): ctx.set_x(0, v)
        def s_f670(ctx, a): ctx.set_x(0, 5)
        def s_6da0(ctx, a): ctx.set_x(0, own_va)
        def s_12f0(ctx, a): ctx.wr(ctx.get_x(8), u8(0))
        def s_4020(ctx, a): ctx.set_x(0, 1)
        def s_316f0(ctx, a): ctx.set_x(0, 1)
        def s_31710(ctx, a): ctx.log.append(("31710", ctx.get_x(1)))
        def s_v18(ctx, a): pass
        def s_ss_v18(ctx, a): pass
        # Also stub SafeString::vfn_18 at default SafeString vtable (+0x10 of [0x042d0668])
        ss_def_vt = h.rd_clean64(0x042d0668) + 0x10
        ss_def_f18 = h.rd_clean64(ss_def_vt + 0x18)
        h.run_both(
            0x01dbb050, x_in={0: ps_va}, mem_init=mem,
            check_ranges=[(ps_va + 0x48d1, 1), (ps_va + 0xabf8, 1), (p0 + 0xe8, 4), (p18 + 0xe8, 4)],
            stubs={
                0x017d1e80: s_log, 0x01032310: (s_ret1 if r32310 else s_ret0),
                0x01f58d00: (s_ret1 if has_tops else s_ret0), 0x01dbbf80: s_log,
                0x0103fa40: s_fa40, f_v20: s_ret1, f_v10: s_ret1, f_v18: s_v18,
                ss_def_f18: s_ss_v18, 0x01ea28f0: s_log, 0x01dbc140: s_log,
                0x0103fcc0: s_log, 0x01dbc380: s_log, 0x01dbc570: s_log,
                0x01150650: s_ret1, 0x01ea1870: s_log, 0x01dbc710: s_log,
                0x01db6da0: s_6da0, 0x01e712f0: s_12f0, 0x01da4020: s_4020,
                0x01e76d70: s_ret1, 0x01f4a810: s_ret1,
                0x01fe8ab0: (s_ret1 if r_fe8 else s_ret0),
                0x01034ad0: s_log, 0x01dbab30: s_log, 0x01dbcd60: s_log,
                0x01f589e0: s_log, 0x01f589b0: s_89b0, 0x0113c440: s_c440,
                0x01a9c290: s_log, 0x01a9d000: s_d000, 0x01dbce10: s_log,
                0x01dbcfd0: s_log, 0x017f4180: s_log, 0x01db89c0: s_ret1,
                0x017f42f0: s_log, 0x01db8cd0: s_ret0, 0x01a9f670: s_f670,
                0x01064a20: s_log, 0x017d1e60: s_ret1, 0x0105ce40: s_log,
                0x01dbd0f0: s_log, 0x01031710: s_31710, 0x010316f0: s_316f0,
                0x01034f20: s_log,
            },
            label=f"b050_{lbl}",
        )


# ============================================================================
# 13. Wave H — Fish P1 COLD Callees Pack (8 PCs)
#     0x01587120, 0x01589920, 0x01586a90, 0x01587b60,
#     0x015883f0, 0x01588d40, 0x01588db0, 0x01587340
# ============================================================================
def test_wave_h_fish_p1(h: Harness):
    fish_va = HEAP_BASE + 0x100
    own_va  = HEAP_BASE + 0x900
    par_va  = HEAP_BASE + 0x1000
    vt_par  = HEAP_BASE + 0x1600
    val_va  = HEAP_BASE + 0x1800
    f_par   = STUB_BASE + 0x700

    # 13a. 0x01587340 Fish_probeWaterDir
    g_de8 = h.rd_clean64(0x042d0de8)
    for lbl, dist_s3, mats in [
        ("zero_iters", 0.0,  []),
        ("none_water", 10.0, [0, 1, 5, 0, 1, 5]),
        ("win_dir1",   10.0, [2, 0, 0, 3, 4, 0]),
        ("win_dir2",   10.0, [0, 3, 2, 0, 4, 0]),
        ("win_dir4",   10.0, [2, 3, 4, 0, 0, 2]),
    ]:
        st = {}
        def s_7270(ctx, a, ms=mats):
            i = run_counter(ctx, st)
            mval = ms[i] if i < len(ms) else 0
            ctx.wr(ctx.get_x(2), u32(mval))
            ctx.set_s(0, 10.0)
        h.run_both(
            0x01587340, s_in={0: 12.0, 1: 1.5, 2: -8.0, 3: dist_s3},
            mem_init={g_de8: u64(0x4000)},
            stubs={0x01157270: s_7270}, check_x0=True, label=f"7340_{lbl}",
        )

    # 13b. 0x01587120 Fish_checkWaterBounds
    for lbl, w460, r1, r2 in [
        ("r_fail1", 0, 1, 0),
        ("r_fail2", 0, 0, 1),
        ("r_ok",    0, 0, 0),
        ("s_dir0",  1, 0, 0),
        ("s_fail2", 1, 1, 1),
        ("s_ok",    1, 2, 0),
        ("other",   2, 0, 0),
    ]:
        st = {}
        def s_7200(ctx, a, a1=r1, a2=r2):
            v = a1 if run_counter(ctx, st) == 0 else a2
            ctx.set_x(0, v)
        def s_7340(ctx, a, v=r1): ctx.set_x(0, v)
        def s_74f0(ctx, a, v=r2): ctx.set_x(0, v)
        h.run_both(
            0x01587120, x_in={0: fish_va},
            mem_init={fish_va + 0x460: u32(w460), fish_va + 0x38c: f32(1.0) + f32(2.0) + f32(3.0)},
            stubs={0x01587200: s_7200, 0x01587340: s_7340, 0x015874f0: s_74f0},
            check_x0=True, label=f"7120_{lbl}",
        )

    # 13c. 0x01586a90 Fish_isSwimTimerDone
    for lbl, s0, s1, b300 in [
        ("lt_1",   1.0, 2.0, 1),
        ("eq_0",   2.0, 2.0, 2),
        ("eq_1",   2.0, 2.0, 3),
        ("gt_1",   5.5, 2.0, 1),
        ("nan_1",  float("nan"), 2.0, 1),
    ]:
        mem = {fish_va + 0x30c: f32(s0), fish_va + 0x308: f32(s1), fish_va + 0x300: u8(b300)}
        h.run_both(0x01586a90, x_in={0: fish_va}, mem_init=mem, check_x0=True, label=f"6a90_{lbl}")

    # 13d. 0x01589920 Fish_checkDespawnScare
    g_df0  = h.rd_clean64(0x042d0df0)
    g_cb8  = h.rd_clean64(0x042e4cb8)
    g_440  = h.rd_clean64(0x042d7440)
    c_obj  = HEAP_BASE + 0x2000
    vt_c   = HEAP_BASE + 0x2200
    f_v10  = STUB_BASE + 0x720
    f_v20  = STUB_BASE + 0x740
    for lbl, npl, r_b670, r7720, st, r9630, has470, r9460, b18 in [
        ("mp_stop",       2, 0, 1, 6, 1, True,  1, 0),
        ("scare_dist_ok", 1, 1, 1, 6, 1, True,  0, 0),
        ("scare_470_b18", 1, 1, 0, 1, 0, True,  1, 1),
        ("scare_470_do",  1, 1, 1, 1, 0, True,  1, 1),
        ("find_comp470",  1, 1, 0, 1, 0, False, 0, 0),
    ]:
        mem = {
            g_df0: u64(0x7001), g_cb8: u8(1), g_440: u8(1),
            fish_va + 0x48: u64(own_va),
            fish_va + 0x280: u32(st),
            fish_va + 0x470: u64(c_obj if has470 else 0),
            own_va + 0x230: u32(77),
            own_va + 0xb0: u64(c_obj + 0x10), own_va + 0xbc: u32(0x10),
            c_obj: u64(vt_c), c_obj + 0x18: u64(own_va + 0xa8),
            vt_c + 0x10: u64(f_v10), vt_c + 0x20: u64(f_v20),
        }
        def mk(v): return lambda ctx, a: (ctx.log.append(("r", a)), ctx.set_x(0, v))
        def s_fa40(ctx, a): ctx.wr(ctx.get_x(0), u64(c_obj) + u8(1) + u8(1))
        def s_7610(ctx, a, b=b18): ctx.wr(ctx.get_x(2), u8(b))
        def s_log(ctx, a): ctx.log.append(("c", a, ctx.get_x(1) if a == 0x02f068d0 else 0))
        h.run_both(
            0x01589920, x_in={0: fish_va}, mem_init=mem,
            check_ranges=[(fish_va + 0x470, 8)],
            stubs={
                0x01bc82d0: mk(npl), 0x0103fa40: s_fa40, f_v20: mk(1), f_v10: mk(1),
                0x015ab670: mk(r_b670), 0x0103fcc0: s_log, 0x01587720: mk(r7720),
                0x01199630: mk(r9630), 0x01199460: mk(r9460), 0x01587610: s_7610,
                0x01587810: s_log, 0x02f068d0: s_log,
            },
            label=f"9920_{lbl}",
        )

    # 13e. 0x01588d40 Fish_applyCurrentDrift (check_s012=True!)
    pos_va = HEAP_BASE + 0x2400
    for lbl, px, py, pz, cx, cy, cz in [
        ("pos", 10.0, -2.5, 4.25, 1.5, 0.25, -3.0),
        ("zero", 0.0, 0.0, 0.0, 0.0, 0.0, 0.0),
        ("neg", -12.75, 0.125, -99.5, -0.3, 1.7, 2.9),
    ]:
        def s_dcd0(ctx, a, vx=cx, vy=cy, vz=cz):
            ctx.wr(ctx.get_x(0), f32(vx) + f32(vy) + f32(vz))
        h.run_both(
            0x01588d40, x_in={0: fish_va, 1: pos_va},
            mem_init={pos_va: f32(px) + f32(py) + f32(pz)},
            stubs={0x0171dcd0: s_dcd0}, check_s012=True, label=f"8d40_{lbl}",
        )

    # 13f. 0x01588db0 Fish_updateAnimSpeed (all 10 switch cases!)
    for lbl, w1, s8_in, p210, p240 in [
        ("c0",       0, 1.0, 1.25, 2.0),
        ("c1_lt",    1, 1.0, 1.25, 2.0),
        ("c1_ge",    1, 2.5, 1.25, 2.0),
        ("c2_gt",    2, 2.0, 1.25, 2.0),
        ("c2_le",    2, 0.5, 1.25, 2.0),
        ("c3_gt",    3, 2.0, 1.25, 2.0),
        ("c4_gt",    4, 2.0, 1.25, 2.0),
        ("c4_le",    4, 1.0, 1.25, 2.0),
        ("c5_noop",  5, 1.5, 1.25, 2.0),
        ("c6_lt_lt", 6, 1.0, 1.25, 2.0),
        ("c6_lt_ge", 6, 2.5, 1.25, 2.0),
        ("c6_ge",    6, 4.5, 1.25, 2.0),
        ("c7_noop",  7, 1.5, 1.25, 2.0),
        ("c8_2_5",   8, 1.0, 1.25, 2.0),
        ("c9_def",   9, 1.5, 1.25, 2.0),
    ]:
        mem = {
            fish_va + 0x48: u64(own_va),
            own_va + 0x60: u64(0x9999),
            fish_va + 0x368: f32(1.0),
            fish_va + 0x36c: f32(0.125),
            fish_va + 0x370: f32(0.25),
            par_va + 0x210: u64(vt_par),
            par_va + 0x240: u64(vt_par),
            vt_par + 0xf0: u64(f_par),
            val_va + 0x00: f32(p210),
            val_va + 0x04: f32(p240),
        }
        def s_f30(ctx, a, v=s8_in): ctx.set_s(0, v)
        def s_66e0(ctx, a): ctx.set_x(0, par_va)
        def s_fpar(ctx, a):
            off = ctx.get_x(0) - par_va
            ctx.set_x(0, val_va if off == 0x210 else val_va + 4)
        def s_f50(ctx, a): ctx.log.append(("f50", ctx.get_x(0), ctx.get_s_bits(0)))
        h.run_both(
            0x01588db0, x_in={0: fish_va, 1: w1}, mem_init=mem,
            check_ranges=[(fish_va + 0x35c, 4)],
            stubs={0x01046f30: s_f30, 0x015866e0: s_66e0, f_par: s_fpar, 0x01046f50: s_f50},
            label=f"8db0_{lbl}",
        )

    # 13g. 0x01587b60 Fish_pickRiverTarget & 0x015883f0 Fish_pickSeaTarget
    g_tls = h.rd_clean64(0x042d2b68)
    for pc, is_sea in [(0x01587b60, False), (0x015883f0, True)]:
        for lbl, b_rem, b_loc, dist_x, cur_x, bad1, bad2, r8270_1, w174, r8270_2 in [
            ("remote_skip", 1, 0,  1.0, 0.0, 0, 0, 1, 0, 1),
            ("far_home",    0, 0, 50.0, 0.0, 0, 0, 1, 0, 1),
            ("zero_cur_ok", 0, 0,  1.0, 0.0, 0, 0, 1, 0, 1),
            ("cur_bad1",    0, 0,  1.0, 2.0, 1, 0, 1, 0, 1),
            ("cur_bad2",    0, 0,  1.0, 2.0, 0, 1, 1, 0, 1),
            ("cur_8270_f1", 0, 0,  1.0, 2.0, 0, 0, 0, 0, 1),
            ("cur_w174_nz", 0, 0,  1.0, 2.0, 0, 0, 1, 1, 1),
            ("cur_ok",      0, 0,  1.0, 2.0, 0, 0, 1, 0, 1),
        ]:
            mem = {
                g_tls: u32(5),
                fish_va + 0x48: u64(own_va),
                own_va + 0x174: u32(w174),
                fish_va + 0x300: u8(0),
                fish_va + 0x308: f32(3.5),
                fish_va + 0x30c: f32(1.0),
                fish_va + 0x318: f32(0.0) + f32(0.0) + f32(0.0),
                fish_va + 0x330: f32(dist_x) + f32(0.0) + f32(0.0),
                fish_va + 0x38c: f32(2.0) + f32(1.0) + f32(-1.0),
                fish_va + 0x3c8: f32(0.5),
                fish_va + 0x460: u32(1 if is_sea else 0),
                par_va + 0xc0: u64(vt_par), par_va + 0xf0: u64(vt_par),
                par_va + 0x180: u64(vt_par), par_va + 0x1b0: u64(vt_par),
                par_va + 0x1e0: u64(vt_par),
                vt_par + 0xf0: u64(f_par),
                val_va + 0x00: f32(10.0),  # lim/dist param
                val_va + 0x04: f32(30.0),  # angle param
            }
            rng_seq = [0x12345678, 0x89ABCDEF, 0x55555555, 0x77777777]
            rng_st = {}
            c8270_st = {}
            def s_7610(ctx, a, r=b_rem, l=b_loc):
                ctx.wr(ctx.get_x(1), u8(l)); ctx.wr(ctx.get_x(2), u8(r))
            def s_66e0(ctx, a): ctx.set_x(0, par_va)
            def s_fpar(ctx, a):
                off = ctx.get_x(0) - par_va
                ctx.set_x(0, val_va + 4 if off == 0x1e0 else val_va)
            def s_dcd0(ctx, a, cx=cur_x): ctx.wr(ctx.get_x(0), f32(cx) + f32(0.0) + f32(0.5 * cx))
            def s_tls(ctx, a): ctx.set_x(0, 0x4444)
            def s_rng(ctx, a):
                v = rng_seq[run_counter(ctx, rng_st) % len(rng_seq)]; ctx.set_x(0, v)
            def s_trig(ctx, a): ctx.set_s(0, 0.5)
            def s_c780(ctx, a): ctx.wr(ctx.get_x(8), u32(0x10000000))
            def s_cb70(ctx, a): ctx.wr(ctx.get_x(1), f32(0.6) + f32(0.0) + f32(0.8))
            def s_noop(ctx, a): pass
            def s_75b0(ctx, a, v=bad1): ctx.set_x(0, v)
            def s_d180(ctx, a, v=bad2): ctx.set_x(0, v)
            def s_8270(ctx, a, v1=r8270_1, v2=r8270_2):
                v = v1 if run_counter(ctx, c8270_st) == 0 else v2; ctx.set_x(0, v)
            h.run_both(
                pc, x_in={0: fish_va}, mem_init=mem,
                check_ranges=[(fish_va + 0x300, 0x10), (fish_va + 0x330, 12)],
                stubs={
                    0x01587610: s_7610, 0x015866e0: s_66e0, f_par: s_fpar,
                    0x0171dcd0: s_dcd0, 0x0320e5c0: s_tls, 0x029aa0e0: s_rng,
                    0x0101c3f0: s_trig, 0x0101c3e0: s_trig, 0x0101c780: s_c780,
                    0x0101cb70: s_cb70, 0x0152b280: s_noop, 0x011875b0: s_75b0,
                    0x0152b3e0: s_noop, 0x017ad180: s_d180, 0x01588270: s_8270,
                },
                check_x0=True, label=f"{pc:x}_{lbl}",
            )


# ============================================================================
# 14. Wave H — Insect P1 COLD Callees Pack (7 PCs)
#     0x01884e20, 0x01885de0, 0x018bb130, 0x018b1910,
#     0x01893d00, 0x01893f90, 0x0189af60
# ============================================================================
def test_wave_h_insect_p1(h: Harness):
    ins_va = HEAP_BASE + 0x100

    # 14a. 0x01884e20 Insect_isNetCaught
    def s_4d20(ctx, a): ctx.log.append(("4d20", ctx.get_x(0))); ctx.set_x(0, 1)
    h.run_both(0x01884e20, x_in={0: ins_va}, mem_init={ins_va + 0x3d0: u64(0)},
               stubs={0x01954d20: s_4d20}, check_x0=True, label="4e20_null")
    h.run_both(0x01884e20, x_in={0: ins_va}, mem_init={ins_va + 0x3d0: u64(0x6666)},
               stubs={0x01954d20: s_4d20}, check_x0=True, label="4e20_nonnull")

    # 14b. 0x01885de0 Insect_isNotCaptured
    h.run_both(0x01885de0, x_in={0: ins_va}, mem_init={ins_va + 0x3d0: u64(0)},
               check_x0=True, label="5de0_null")
    for v in (0, 1, 3):
        h.run_both(0x01885de0, x_in={0: ins_va}, mem_init={ins_va + 0x3d0: u64(0x6666)},
                   stubs={0x01954e20: (lambda ctx, a, rv=v: ctx.set_x(0, rv))},
                   check_x0=True, label=f"5de0_r{v}")

    # 14c. 0x018bb130 Insect_isPlayerOnUnit
    p_ent = HEAP_BASE + 0x900
    for lbl, n_it, match_at in [("empty", 0, -1), ("nomatch", 2, -1), ("match_1", 3, 1)]:
        step_d = {}
        def s_7f90(ctx, a, ma=match_at):
            out = ctx.get_x(0)
            src = ctx.get_x(1)
            cur_s = step_d.get(id(ctx.log), 0)
            if src == ins_va + 0x334:
                ctx.wr(out + 8, u32(10) + u32(20))
            else:
                if cur_s == ma:
                    ctx.wr(out + 8, u32(10) + u32(20))
                else:
                    ctx.wr(out + 8, u32(10) + u32(99))
        def s_noop(ctx, a): pass
        def s_6950(ctx, a, ni=n_it): ctx.set_x(0, 1 if step_d.get(id(ctx.log), 0) < ni else 0)
        def s_6810(ctx, a): step_d[id(ctx.log)] = step_d.get(id(ctx.log), 0) + 1
        def s_69b0(ctx, a): ctx.set_x(0, p_ent)
        def s_59b0(ctx, a): ctx.set_x(0, 0 if (step_d.get(id(ctx.log), 0) == 0 and n_it == 2) else p_ent)
        h.run_both(
            0x018bb130, x_in={0: ins_va},
            stubs={
                0x01567f90: s_7f90, 0x01e669c0: s_noop, 0x01e669e0: s_noop,
                0x01e66950: s_6950, 0x01e669b0: s_69b0, 0x01da3fc0: s_noop,
                0x01da59b0: s_59b0, 0x015681d0: s_noop, 0x01e66810: s_6810,
            },
            check_x0=True, label=f"b130_{lbl}",
        )

    # 14d. 0x018b1910 Insect_checkTileState
    pos_va = HEAP_BASE + 0xA00
    itm_va = HEAP_BASE + 0xB00
    for lbl, r7f80, y_gnd, y_pos, r9280, item16 in [
        ("7f80_0",   0, 1.0, 1.0, 0, -2),
        ("y_diff",   1, 2.0, 1.0, 0, -2),
        ("r9280_1",  1, 1.0, 1.0, 1, -2),
        ("itm_neg2", 1, 1.0, 1.0, 0, -2),
        ("itm_real", 1, 1.0, 1.0, 0, 42),
    ]:
        mem = {pos_va + 4: f32(y_pos), itm_va: struct.pack("<h", item16)}
        def s_d10(ctx, a): ctx.set_x(0, pos_va)
        def s_noop(ctx, a): pass
        def s_7f80(ctx, a, v=r7f80): ctx.set_x(0, v)
        def s_21f0(ctx, a, y=y_gnd): ctx.set_s(0, y)
        def s_4d00(ctx, a): ctx.set_x(0, itm_va)
        def s_89b0(ctx, a): ctx.wr(ctx.get_x(0), ctx.rd(ctx.get_x(1), 2))
        def s_9280(ctx, a, v=r9280): ctx.set_x(0, v)
        h.run_both(
            0x018b1910, x_in={0: ins_va}, mem_init=mem,
            stubs={
                0x01197d10: s_d10, 0x01567f90: s_noop, 0x01187f80: s_7f80,
                0x019f21f0: s_21f0, 0x0152b280: s_noop, 0x01a13760: s_noop,
                0x01a14d00: s_4d00, 0x01f589b0: s_89b0, 0x01f59280: s_9280,
                0x01a13820: s_noop, 0x0152b3e0: s_noop, 0x015681d0: s_noop,
            },
            check_x0=True, label=f"1910_{lbl}",
        )

    # 14e. 0x01893d00 Insect_findPerchTarget
    for excl_id in (0xd95, 0xd97, 0xd9c, 0x248, 0x262):
        h.run_both(0x01893d00, x_in={0: ins_va}, mem_init={ins_va + 0x3a8: u32(excl_id)},
                   check_x0=True, label=f"3d00_excl_{excl_id:x}")
    it_end_va = HEAP_BASE + 0xC00
    for lbl, same_u, n_it, hit_loop, hit_fb in [
        ("same_unit",  True,  0, False, False),
        ("hit_loop",   False, 2, True,  False),
        ("hit_fb",     False, 1, False, True),
        ("miss_all",   False, 1, False, False),
    ]:
        mem = {
            ins_va + 0x3a8: u32(0x100),
            ins_va + 0x338: f32(2.5),
            ins_va + 0x3b4: u8(1),
            ins_va + 0x3fa: u8(9),
            ins_va + 0x598: u32(5) + u32(6),
            it_end_va: u64(0x1111) + u64(0x2222) + u64(0x3333),
        }
        it_d = {}
        def s_b280(ctx, a, su=same_u):
            ctx.wr(ctx.get_x(0) + 8, u32(5 if su else 7) + u32(6))
        def s_noop(ctx, a): pass
        def s_c970(ctx, a):
            if ctx.get_lr() == 0x01893dfc: ctx.set_x(0, it_end_va)
            else: it_d[id(ctx.log)] = it_d.get(id(ctx.log), 0) + 1
        def s_c9b0(ctx, a, ni=n_it): ctx.set_x(0, 1 if it_d.get(id(ctx.log), 0) < ni else 0)
        def s_c9e0(ctx, a): ctx.set_x(0, it_end_va)
        def s_5740(ctx, a, hl=hit_loop, hf=hit_fb):
            is_fb = (ctx.get_lr() == 0x01893f0c)
            ctx.set_x(0, 1 if (hf if is_fb else hl) else 0)
        def s_5980(ctx, a): ctx.set_x(0, 1)
        def s_8c70(ctx, a): ctx.set_x(0, 0x33)
        def s_57a0(ctx, a): ctx.log.append(("57a0", ctx.get_x(1)))
        h.run_both(
            0x01893d00, x_in={0: ins_va}, mem_init=mem,
            check_ranges=[(ins_va + 0x3b4, 1), (ins_va + 0x3fa, 1)],
            stubs={
                0x0152b280: s_b280, 0x0156b9d0: s_noop, 0x01197d10: s_noop,
                0x0156bd80: s_noop, 0x0152ba70: s_noop, 0x0156c390: s_noop,
                0x0152c950: s_noop, 0x0152c970: s_c970, 0x0152b3a0: s_noop,
                0x0152c960: s_noop, 0x0152c9b0: s_c9b0, 0x0152c9e0: s_c9e0,
                0x01895740: s_5740, 0x01895980: s_5980, 0x018d8c70: s_8c70,
                0x018857a0: s_57a0, 0x0152b3e0: s_noop, 0x0152bc00: s_noop,
                0x019f1bb0: s_noop, 0x0152c0e0: s_noop, 0x0156bf80: s_noop,
            },
            check_x0=True, label=f"3d00_{lbl}",
        )

    # 14f. 0x01893f90 Insect_findWaterLanding
    h.run_both(0x01893f90, x_in={0: ins_va}, mem_init={ins_va + 0x3a8: u32(0x100)},
               check_x0=True, label="3f90_excl")
    p490_va = HEAP_BASE + 0x1000
    vt_490  = HEAP_BASE + 0x1400
    f_490   = STUB_BASE + 0x760
    yadd_va = HEAP_BASE + 0x1480
    for lbl, sp_id, r3ce0, g_bad, r4830, rng_hi, itm16, h_eq in [
        ("3ce0_0",    0x248, 0, 0, 1, 0, -2, True),
        ("inner_bad", 0x262, 1, 1, 1, 0, -2, True),
        ("4830_0",    0xd95, 1, 0, 0, 0, -2, True),
        ("dir0_ok",   0xd9c, 1, 0, 1, 0, -2, True),
        ("dir1_ok",   0x248, 1, 0, 1, 1, -2, True),
        ("dir2_hneq", 0x262, 1, 0, 1, 2, -2, False),
        ("dir3_itm",  0xd95, 1, 0, 1, 3, 55, True),
    ]:
        mem = {
            ins_va + 0x3a8: u32(sp_id),
            ins_va + 0x490: u64(p490_va),
            p490_va + 0x150: u64(vt_490),
            vt_490 + 0xf0: u64(f_490),
            yadd_va: f32(1.25),
            itm_va: struct.pack("<h", itm16),
            it_end_va: u64(0x1111) + u64(0x2222) + u64(0x3333),
        }
        u_d = {}
        g_d = {}
        h_d = {}
        def s_noop(ctx, a): pass
        def s_3ce0(ctx, a, v=r3ce0): ctx.set_x(0, v)
        def s_64a0(ctx, a):
            if ctx.get_lr() == 0x01894070: ctx.set_x(0, it_end_va)
            else: u_d[id(ctx.log)] = u_d.get(id(ctx.log), 0) + 1
        def s_6520(ctx, a): ctx.set_x(0, 1 if u_d.get(id(ctx.log), 0) < 1 else 0)
        def s_6530(ctx, a): ctx.set_x(0, it_end_va)
        def s_c970(ctx, a):
            if ctx.get_lr() == 0x0189413c: ctx.set_x(0, it_end_va)
            else: g_d[id(ctx.log)] = g_d.get(id(ctx.log), 0) + 1
        def s_c9b0(ctx, a): ctx.set_x(0, 1 if g_d.get(id(ctx.log), 0) < 1 else 0)
        def s_c9e0(ctx, a): ctx.set_x(0, it_end_va)
        def s_6cb0(ctx, a, b=g_bad): ctx.set_x(0, b)
        def s_8360(ctx, a): ctx.wr(ctx.get_x(1), f32(10.0) + f32(1.0) + f32(20.0))
        def s_4830(ctx, a, v=r4830): ctx.set_x(0, v)
        def s_rng(ctx, a, hi=rng_hi): ctx.set_x(0, hi << 30)
        def s_4060(ctx, a): ctx.set_x(0, 0)
        def s_c8d0(ctx, a): ctx.set_x(0, 0)
        def s_4d00(ctx, a): ctx.set_x(0, itm_va)
        def s_c8f0(ctx, a, eq=h_eq):
            ci = run_counter(ctx, h_d)
            v = 10 if (eq or (ci & 1) == 0) else 11
            ctx.set_x(0, v)
        def s_b4f0(ctx, a): ctx.set_s(0, 3.5)
        def s_f490(ctx, a): ctx.set_x(0, yadd_va)
        h.run_both(
            0x01893f90, x_in={0: ins_va}, mem_init=mem,
            check_ranges=[(ins_va + 0x328, 12), (ins_va + 0x3fa, 1)],
            stubs={
                0x01713bc0: s_noop, 0x01713ce0: s_3ce0, 0x0156b9d0: s_noop,
                0x01197d10: s_noop, 0x0156bd80: s_noop, 0x0156c480: s_noop,
                0x0156c4a0: s_64a0, 0x01568190: s_noop, 0x0156c490: s_noop,
                0x0156c520: s_6520, 0x0156c530: s_6530, 0x01713f10: s_noop,
                0x0152ba70: s_noop, 0x015685d0: s_noop, 0x0152c950: s_noop,
                0x0152c970: s_c970, 0x0152b3a0: s_noop, 0x0152c960: s_noop,
                0x0152c9b0: s_c9b0, 0x0152c9e0: s_c9e0, 0x01186cb0: s_6cb0,
                0x0152b3e0: s_noop, 0x0152c0e0: s_noop, 0x01568360: s_8360,
                0x01714830: s_4830, 0x029aa0e0: s_rng, 0x01714060: s_4060,
                0x018dc8d0: s_c8d0, 0x01a13760: s_noop, 0x0152b280: s_noop,
                0x01a14d00: s_4d00, 0x0154c8f0: s_c8f0, 0x0118b4f0: s_b4f0,
                f_490: s_f490, 0x01a13820: s_noop, 0x015681d0: s_noop,
                0x0156bf80: s_noop,
            },
            check_x0=True, label=f"3f90_{lbl}",
        )

    # 14g. 0x0189af60 Insect_chaseFlyVelY
    p300_va = HEAP_BASE + 0x1600
    p4d0_va = HEAP_BASE + 0x1A00
    vt_p4d0 = HEAP_BASE + 0x1E00
    f_p4d0  = STUB_BASE + 0x780
    pval_va = HEAP_BASE + 0x1F00
    for lbl, posy, cur, tgt, step in [
        ("lo_up_step",  1.0,  0.5, 2.0, 0.25),
        ("lo_up_clamp", 1.0,  1.9, 2.0, 0.25),
        ("lo_dn_step",  1.0,  3.0, 2.0, 0.25),
        ("lo_dn_clamp", 1.0,  2.1, 2.0, 0.25),
        ("lo_eq",       1.0,  2.0, 2.0, 0.25),
        ("mid_noop",    5.0,  1.5, 2.0, 0.25),
        ("hi_cur_le0",  9.0,  0.0, 2.0, 0.25),
        ("hi_dn_step",  9.0,  1.0, 2.0, 0.25),
        ("hi_dn_clamp", 9.0,  0.1, 2.0, 0.25),
        ("nan_posy",    float("nan"), 1.0, 2.0, 0.25),
    ]:
        mem = {
            ins_va + 0x300: u64(p300_va),
            ins_va + 0x4d0: u64(p4d0_va),
            ins_va + 0x358: f32(2.0),
            ins_va + 0x554: f32(1.0),  # lo = 3.0
            ins_va + 0x558: f32(5.0),  # hi = 7.0
            ins_va + 0x40c: f32(cur),
            p300_va + 0x27c: f32(posy),
            p4d0_va + 0xc0: u64(vt_p4d0),
            p4d0_va + 0xf0: u64(vt_p4d0),
            vt_p4d0 + 0xf0: u64(f_p4d0),
            pval_va + 0: f32(tgt),
            pval_va + 4: f32(step),
        }
        def s_p4d0(ctx, a):
            off = ctx.get_x(0) - p4d0_va
            ctx.set_x(0, pval_va if off == 0xc0 else pval_va + 4)
        h.run_both(
            0x0189af60, x_in={0: ins_va}, mem_init=mem,
            check_ranges=[(ins_va + 0x40c, 4)],
            stubs={f_p4d0: s_p4d0}, label=f"af60_{lbl}",
        )


# ============================================================================
# 15. Wave H — FieldObjSubMgr P1 COLD Callees Pack (7 PCs)
#     0x014be1c0, 0x014a1d90, 0x014a1f70, 0x0149fb00,
#     0x0149fcd0, 0x0149fe30, 0x0149ff60
# ============================================================================
def test_wave_h_fieldobj_p1(h: Harness):
    sub_va = HEAP_BASE + 0x10000

    # 15a. 0x014be1c0 FieldObjEventBuf_clearAll
    vt_a   = HEAP_BASE + 0x400
    vt_b   = HEAP_BASE + 0x480
    f_dtor = STUB_BASE + 0x800
    f_act1 = STUB_BASE + 0x820
    f_act0 = STUB_BASE + 0x840
    mem = {
        vt_a + 0x00: u64(f_dtor), vt_a + 0x10: u64(f_act1),
        vt_b + 0x00: u64(f_dtor), vt_b + 0x10: u64(f_act0),
        sub_va + 0x7c58: u32(17),
    }
    for i in range(0x50):
        mem[sub_va + 0x7258 + i * 0x20] = u64(vt_a if (i % 7 == 0) else vt_b)
    def s_dtor(ctx, a): ctx.log.append(("dtor", ctx.get_x(0) - sub_va))
    def s_a1(ctx, a): ctx.set_x(0, 1)
    def s_a0(ctx, a): ctx.set_x(0, 0)
    h.run_both(
        0x014be1c0, x_in={0: sub_va}, mem_init=mem,
        check_ranges=[(sub_va + 0x7258, 0xa04)],
        stubs={f_dtor: s_dtor, f_act1: s_a1, f_act0: s_a0},
        label="e1c0_clear80",
    )

    # 15b. 0x014a1d90 FieldObjSubMgr_pruneOutOfRange
    for lbl, r_fe8, n_ent, r_c510, r_ead0, r_1a70 in [
        ("fe8_skip", 1, 2, 1, 0, 1),
        ("n0",       0, 0, 1, 0, 1),
        ("c510_1_p", 0, 3, 1, 0, 1),
        ("c510_0_p", 0, 3, 0, 0, 1),
        ("keep_all", 0, 3, 1, 1, 1),
        ("1a70_0",   0, 2, 0, 0, 0),
    ]:
        mem = {
            sub_va + 0x18e08: u32(n_ent),
            sub_va + 0x14530: u32(11), sub_va + 0x14590: u32(22),
            sub_va + 0x278 + 0 * 0x50 + 0x44: u16(8),    # eligible ((fl&0xc)==8)
            sub_va + 0x278 + 1 * 0x50 + 0x44: u16(0xc),  # skipped
            sub_va + 0x278 + 2 * 0x50 + 0x44: u16(8),    # eligible
        }
        def mk(v): return lambda ctx, a: (ctx.log.append(("r", a)), ctx.set_x(0, v))
        def s_log(ctx, a): ctx.log.append(("c", a))
        h.run_both(
            0x014a1d90, x_in={0: sub_va}, mem_init=mem,
            stubs={
                0x01fe8ab0: mk(r_fe8), 0x014ac510: mk(r_c510), 0x0152c090: s_log,
                0x01a0ead0: mk(r_ead0), 0x0152c0e0: s_log, 0x014a1a70: mk(r_1a70),
                0x014ac760: s_log,
            },
            check_x0=True, label=f"1d90_{lbl}",
        )

    # 15c. 0x014a1f70 FieldObjSubMgr_syncActiveEntries
    g_310 = h.rd_clean64(0x042e2310)
    g_e60 = h.rd_clean64(0x042d3e60)
    g_3d0 = h.rd_clean64(0x042e23d0)
    h1_va = HEAP_BASE + 0x3000
    h2_va = HEAP_BASE + 0x3200
    x25_a = HEAP_BASE + 0x3400
    x25_b = HEAP_BASE + 0x3600
    vt_h  = HEAP_BASE + 0x3800
    f_hv  = STUB_BASE + 0x860
    for lbl, both_ok, r2780, r27a0, r27c0, r0bd0 in [
        ("null_h_400", False, 0, 0, 0, 0),
        ("done_and_mp", True, 1, 1, 0, 1),
        ("pend_flush",  True, 0, 0, 1, 1),
    ]:
        mem = {
            g_310: u8(1), g_e60: u64(0x7002), g_3d0: u16(0),
            sub_va + 0x230: u32(0x99),
            sub_va + 0x18e08: u32(4),
            # [0]: fl=0x408 (bit10+bit3 -> remove)
            sub_va + 0x278 + 0 * 0x50 + 0x44: u16(0x408),
            # [1]: fl=0x00c, w25=-1 -> kind 0 & 1 handles
            sub_va + 0x278 + 1 * 0x50 + 0x38: u32(0xffffffff),
            sub_va + 0x278 + 1 * 0x50 + 0x44: u16(0x00c),
            # [2]: fl=0x00c, w25=3 -> active bit2=1
            sub_va + 0x278 + 2 * 0x50 + 0x38: u32(3),
            sub_va + 0x278 + 2 * 0x50 + 0x44: u16(0x00c),
            # [3]: fl=0x00c, w25=4 -> active bit2=0
            sub_va + 0x278 + 3 * 0x50 + 0x38: u32(4),
            sub_va + 0x278 + 3 * 0x50 + 0x44: u16(0x00c),
            h1_va: u64(vt_h), h2_va: u64(vt_h), vt_h + 0x20: u64(f_hv),
            x25_a + 0x44: f32(1.5), x25_a + 0x58: u8(4),
            x25_b + 0x44: f32(2.5), x25_b + 0x58: u8(0),
        }
        fb_d = {}
        def s_fb30(ctx, a, ok=both_ok):
            t = (h1_va if run_counter(ctx, fb_d) == 0 else h2_va) if ok else 0
            ctx.wr(ctx.get_x(0), u64(t) + u8(1 if ok else 0) + u8(1 if ok else 0))
        def mk(v): return lambda ctx, a: (ctx.log.append(("r", a)), ctx.set_x(0, v))
        def s_noop(ctx, a): pass
        def s_log(ctx, a): ctx.log.append(("c", a, ctx.get_x(1) if a in (0x014a1a70, 0x014d9aa0) else 0))
        def s_c50(ctx, a): ctx.set_x(0, x25_a if ctx.get_x(1) == 3 else x25_b)
        def s_f60(ctx, a): ctx.log.append(("f60", ctx.get_s_bits(0)))
        def s_190(ctx, a): ctx.log.append(("190", ctx.get_s_bits(0)))
        h.run_both(
            0x014a1f70, x_in={0: sub_va}, mem_init=mem,
            check_ranges=[(g_3d0, 2)],
            stubs={
                0x0103fb30: s_fb30, f_hv: mk(1), 0x0152b260: s_noop,
                0x014a1a70: s_log, 0x014d9aa0: mk(1), 0x01492780: mk(r2780),
                0x014927a0: mk(r27a0), 0x014a0dd0: s_log, 0x014927c0: mk(r27c0),
                0x0152b400: s_noop, 0x0152b3e0: s_noop, 0x014c0bd0: mk(r0bd0),
                0x014c0c50: s_c50, 0x014da190: s_190, 0x014a6f90: s_noop,
                0x014d9f60: s_f60, 0x014a1200: s_log, 0x0103fcc0: s_log,
            },
            check_x0=True, label=f"1f70_{lbl}",
        )

    # 15d. 0x0149fb00 FieldObjSubMgr_processPendingSpawns
    p21_a = HEAP_BASE + 0x4000
    p21_b = HEAP_BASE + 0x4100
    for lbl, fl3d0 in [("no_tail", 0), ("tail_bit0", 1), ("tail_bit3", 8)]:
        mem = {
            g_e60: u64(0x7002), g_3d0: u16(fl3d0),
            sub_va + 0x18e08: u32(2),
            sub_va + 0x278 + 0 * 0x50 + 0x44: u16(2),
            sub_va + 0x278 + 1 * 0x50 + 0x44: u16(0),
            sub_va + 0x18e28 + 0 * 0x18 + 0x08: u8(1),
            sub_va + 0x18e28 + 1 * 0x18 + 0x08: u8(0),
            p21_a + 0x3c: u32(5), p21_a + 0x47: u8(0),
            p21_b + 0x3c: u32(0x21), p21_b + 0x47: u8(0),
        }
        c510_d = {}
        def s_b70(ctx, a): ctx.set_x(0, 1 if ctx.get_x(1) == 3 else 0)
        def s_de0(ctx, a): ctx.log.append(("de0", ctx.get_x(1))); ctx.set_x(0, 1)
        def s_ba0(ctx, a): ctx.log.append(("ba0", ctx.get_x(1)))
        def s_log(ctx, a): ctx.log.append(("c", a))
        def s_72f0(ctx, a): ctx.log.append(("72f0",)); ctx.set_x(0, 1)
        def s_8b80(ctx, a): ctx.set_x(0, p21_a if ctx.get_x(0) == 2 else p21_b)
        def s_8bd0(ctx, a): ctx.set_x(0, 1)
        def s_79e0(ctx, a): ctx.log.append(("79e0", ctx.get_x(2)))
        def s_c510(ctx, a):
            v = 0 if run_counter(ctx, c510_d) == 0 else 1
            ctx.set_x(0, v)
        h.run_both(
            0x0149fb00, x_in={0: sub_va}, mem_init=mem,
            check_ranges=[(sub_va + 0x278 + 0x44, 2), (sub_va + 0x18e28 + 8, 1)],
            stubs={
                0x014c0b70: s_b70, 0x014a6de0: s_de0, 0x014c0ba0: s_ba0,
                0x014a2740: s_log, 0x014a72f0: s_72f0, 0x014d8b80: s_8b80,
                0x014d8bd0: s_8bd0, 0x014a79e0: s_79e0, 0x014ac510: s_c510,
                0x014a7fc0: s_log, 0x014a28f0: s_log,
            },
            label=f"fb00_{lbl}",
        )

    # 15e. 0x0149fcd0 FieldObjSubMgr_collectPlayerActorIds
    g_e18 = h.rd_clean64(0x042d3e18)
    for lbl, r_fe8, old_cnt, aids in [
        ("fe8_0",  0, 2, []),
        ("normal", 1, 3, [10, 0, 20]),
        ("hitcap", 1, 0, list(range(1, 26))),
    ]:
        mem = {
            g_e18: u64(0x8888),
            sub_va + 0x18e0c: u32(old_cnt),
            sub_va + 0x13df8: u32(0xAA) + u32(0xBB) + u32(0xCC),
        }
        ii_d = {}
        def s_fe8(ctx, a, v=r_fe8): ctx.set_x(0, v)
        def s_noop(ctx, a): pass
        def s_6950(ctx, a, arr=aids): ctx.set_x(0, 1 if ii_d.get(id(ctx.log), 0) < len(arr) else 0)
        def s_66f0(ctx, a, arr=aids): ctx.set_x(0, arr[ii_d.get(id(ctx.log), 0)])
        def s_6810(ctx, a): ii_d[id(ctx.log)] = ii_d.get(id(ctx.log), 0) + 1
        def s_4370(ctx, a): ctx.log.append(("4370", ctx.get_x(0), ctx.rd(ctx.get_x(1), 16)))
        h.run_both(
            0x0149fcd0, x_in={0: sub_va}, mem_init=mem,
            check_ranges=[(sub_va + 0x13df8, 0x60), (sub_va + 0x18e0c, 4)],
            stubs={
                0x01fe8ab0: s_fe8, 0x01e669c0: s_noop, 0x01e669e0: s_noop,
                0x01da3fc0: s_noop, 0x01e66950: s_6950, 0x01e666f0: s_66f0,
                0x01e66810: s_6810, 0x01ca4370: s_4370,
            },
            label=f"fcd0_{lbl}",
        )

    # 15f. 0x0149fe30 FieldObjSubMgr_tickAllEntries
    for lbl, has_h, rtti_ok, n_ent in [
        ("null_h",    False, 1, 3),
        ("rtti_fail", True,  0, 3),
        ("ok_n0",     True,  1, 0),
        ("ok_n3",     True,  1, 3),
    ]:
        mem = {
            g_310: u8(1), sub_va + 0x230: u32(0x55), sub_va + 0x18e08: u32(n_ent),
            h1_va: u64(vt_h), vt_h + 0x20: u64(f_hv),
        }
        def s_fb30(ctx, a, hh=has_h):
            ctx.wr(ctx.get_x(0), u64(h1_va if hh else 0) + u8(1 if hh else 0) + u8(1 if hh else 0))
        def s_hv(ctx, a, ok=rtti_ok): ctx.set_x(0, ok)
        def s_log(ctx, a): ctx.log.append(("c", a, ctx.get_x(0) - sub_va if a != 0x0103fcc0 else 0))
        h.run_both(
            0x0149fe30, x_in={0: sub_va}, mem_init=mem,
            stubs={0x0103fb30: s_fb30, f_hv: s_hv, 0x014d9d40: s_log,
                   0x014da640: s_log, 0x0103fcc0: s_log},
            label=f"fe30_{lbl}",
        )

    # 15g. 0x0149ff60 FieldObjSubMgr_flushPendingGridOps
    g_358 = h.rd_clean64(0x042e2358)
    g_360 = h.rd_clean64(0x042e2360)
    for lbl, r4d70, id1, id2, rtti_ok in [
        ("4d70_0",   0, 1, 2, 1),
        ("id1_0",    1, 0, 2, 1),
        ("id2_0",    1, 1, 0, 1),
        ("rtti_bad", 1, 1, 2, 0),
        ("full_ok",  1, 1, 2, 1),
    ]:
        mem = {
            g_310: u8(1), g_358: u32(id1), g_360: u32(id2),
            sub_va + 0x230: u32(0x77),
            h1_va: u64(vt_h), h2_va: u64(vt_h), vt_h + 0x20: u64(f_hv),
        }
        lk_d = {}
        def s_4d70(ctx, a, v=r4d70): ctx.set_x(0, v)
        def s_fef0(ctx, a):
            t = h1_va if run_counter(ctx, lk_d) == 0 else h2_va
            ctx.wr(ctx.get_x(0), u64(t) + u8(1) + u8(1) + u8(1))
        def s_hv(ctx, a, ok=rtti_ok): ctx.set_x(0, ok)
        def s_log(ctx, a): ctx.log.append(("c", a, ctx.get_x(0) if a == 0x01494760 else 0))
        h.run_both(
            0x0149ff60, x_in={0: sub_va}, mem_init=mem,
            stubs={
                0x01494d70: s_4d70, 0x0103fef0: s_fef0, f_hv: s_hv,
                0x01494760: s_log, 0x014947c0: s_log, 0x01040040: s_log,
            },
            label=f"ff60_{lbl}",
        )


def test_wave_i_a2_playersub_callees(h):
    """Wave I A2: 22 PlayerSub P1 (0x01dbb050) hot callees — 100% branch coverage."""
    B = HEAP_BASE + 0x10000
    def got_q(va):
        return struct.unpack("<Q", h.main_img_clean[va - MAIN_BASE : va - MAIN_BASE + 8])[0]

    # 1. 0x017d1e80 (HumanModelComp::preCalcP1)
    hmc = B + 0x0000
    own = B + 0x1000
    vt  = B + 0x1200
    f_4b8 = STUB_BASE + 0x100
    for flags, p0, p1, p2 in [(0, 0, 0, 0), (2, B + 0x1400, 0, B + 0x1500), (0xff, B + 0x1400, B + 0x1480, B + 0x1500)]:
        mem = {
            hmc: u64(vt), hmc + 0x48: u64(own), own + 0x248: u32(flags),
            hmc + 0xbb0: u64(p0), hmc + 0xbb8: u64(p1), hmc + 0xbc0: u64(p2),
            hmc + 0xd30: f32(1.25), vt + 0x4b8: u64(f_4b8),
        }
        stubs = {
            0x017f4180: lambda ctx, a: ctx.log.append(("4180", ctx.get_x(0), ctx.get_x(1) & 0xffffffff)),
            f_4b8:      lambda ctx, a: ctx.log.append(("4b8", ctx.get_x(0), ctx.get_s_bits(0))),
            0x017f2f00: lambda ctx, a: ctx.log.append(("2f00", ctx.get_x(0), ctx.get_x(1) & 0xffffffff)),
            0x017d1f10: lambda ctx, a: ctx.log.append(("1f10", ctx.get_x(0), ctx.get_x(1) & 0xffffffff)),
        }
        h.run_both(0x017d1e80, x_in={0: hmc}, mem_init=mem, stubs=stubs, label=f"1e80_f{flags}")

    # 2. 0x01032310 (Component::isOwnerFlagBit7)
    for fl in [0, 0x7f, 0x80, 0xffffffff]:
        h.run_both(0x01032310, x_in={0: hmc}, mem_init={hmc + 0x48: u64(own), own + 0x248: u32(fl)},
                   check_x0=True, label=f"2310_fl{fl:#x}")

    # 3 & 4. 0x0103fcc0 & 0x01034f20 (1-insn no-ops)
    h.run_both(0x0103fcc0, x_in={0: B}, label="fcc0_nop")
    h.run_both(0x01034f20, x_in={0: B}, label="4f20_nop")

    # 5. 0x01150650 (MotionKind::get)
    for v in [0, 1, 0x15, 0xff]:
        h.run_both(0x01150650, x_in={0: B}, mem_init={B: u8(v)}, check_x0=True, label=f"0650_v{v}")

    # 6 & 7. 0x01f589e0 & 0x01f589b0 (ItemParam 8-byte copy)
    src_i, dst_i = B + 0x2000, B + 0x2020
    payload = struct.pack("<HBBI", 0x1234, 0xab, 0xcd, 0xdeadbeef)
    h.run_both(0x01f589e0, x_in={0: dst_i, 1: src_i}, mem_init={src_i: payload},
               check_ranges=[(dst_i, 16)], label="89e0_copy")
    h.run_both(0x01f589b0, x_in={0: dst_i, 1: src_i}, mem_init={src_i: payload},
               check_ranges=[(dst_i, 16)], label="89b0_copy")

    # 8 & 9. 0x01a9d000 (getToolKind) & 0x01a9f670 (getCategory)
    for pc, got_va, max_v, tag in [
        (0x01a9d000, 0x042f0a98, 0x6b, "d000"),
        (0x01a9f670, 0x042f0a60, 0x77, "f670"),
    ]:
        tbl_hdr = got_q(got_va)
        arr = B + 0x2200
        # null p10
        h.run_both(pc, x_in={0: B + 0x2100}, mem_init={B + 0x2110: u64(0)}, check_x0=True, label=f"{tag}_null")
        for ret_idx, entries in [(0, [5, max_v, max_v + 1]), (1, [5, max_v, max_v + 1]),
                                 (2, [5, max_v, max_v + 1]), (3, [5, max_v, max_v + 1])]:
            mem = {
                B + 0x2110: u64(B + 0x2180),
                tbl_hdr: u32(len(entries)),
                tbl_hdr + 8: u64(arr),
                arr: b"".join(u16(e) for e in entries),
            }
            stubs = {0x02665ea0: lambda ctx, a, ri=ret_idx: (ctx.log.append(("ea0", ctx.get_x(0))), ctx.set_x(0, ri))}
            h.run_both(pc, x_in={0: B + 0x2100}, mem_init=mem, stubs=stubs, check_x0=True, label=f"{tag}_i{ret_idx}")

    # 10. 0x017d1e60 (HumanModelComp::isAnimPlayingThunk)
    h.run_both(0x017d1e60, x_in={0: B + 0x2300, 1: B + 0x2340, 2: 0xffffffff00000003},
               stubs={0x01046c90: lambda ctx, a: (ctx.log.append(("6c90", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))), ctx.set_x(0, 1))},
               check_x0=True, label="1e60_thunk")

    # 11 & 12. 0x01031710 & 0x010316f0 (ClothComp)
    cl = B + 0x2400
    for obj, w1, b339 in [(0, 1, 1), (B + 0x2800, 1, 1), (B + 0x2800, 0, 1), (B + 0x2800, 0, 0)]:
        mem = {cl + 0x288: u64(obj), cl + 0x339: u8(b339), cl + 0x33a: u8(0x55)}
        stubs = {0x02f5dce0: lambda ctx, a: ctx.log.append(("dce0", ctx.get_x(0), ctx.get_x(1) & 0xffffffff))}
        h.run_both(0x01031710, x_in={0: cl, 1: w1}, mem_init=mem, check_ranges=[(cl + 0x338, 4)],
                   stubs=stubs, label=f"1710_o{int(obj!=0)}_w{w1}_b{b339}")
    for b33a, b339 in [(1, 1), (1, 0), (0, 0), (0, 1), (0, 7)]:
        h.run_both(0x010316f0, x_in={0: cl}, mem_init={cl + 0x339: u8(b339), cl + 0x33a: u8(b33a)},
                   check_x0=True, label=f"16f0_{b33a}_{b339}")

    # 13. 0x01db6da0 (PlayerSub::getPlayerIdPtr)
    psub = B + 0x10000  # needs +0xabfb
    for lbl, init_b, c4a30_b, g90, acq, e712_b in [
        ("fast_valid", 2, 0, 1, 0, 0),
        ("retry_ok",   0xff, 3, 1, 0, 0),
        ("fallback_g1", 0xff, 0xff, 1, 0, 5),
        ("fallback_g0_acq1", 0xff, 0xff, 0, 1, 4),
        ("fallback_g0_acq0", 0xff, 0xff, 0, 0, 0xff),
    ]:
        mem = {psub + 0xabfb: u8(init_b), 0x045bdd90: u8(g90), 0x045bdd30: u8(0x77)}
        stubs = {
            0x01da4020: lambda ctx, a: ctx.set_x(0, 1 if ctx.rd(ctx.get_x(0), 1)[0] < 8 else 0),
            0x01dc4a30: lambda ctx, a, b=c4a30_b: (ctx.log.append(("4a30", ctx.get_x(0))), ctx.wr(ctx.get_x(8), u8(b))),
            0x0320e3e0: lambda ctx, a, r=acq: (ctx.log.append(("acq", ctx.get_x(0))), ctx.set_x(0, r)),
            0x01da3fb0: lambda ctx, a: (ctx.log.append(("3fb0", ctx.get_x(0))), ctx.wr(ctx.get_x(0), u8(0xff))),
            0x0320e3f0: lambda ctx, a: ctx.log.append(("rel", ctx.get_x(0))),
            0x01e712f0: lambda ctx, a, b=e712_b: (ctx.log.append(("12f0",)), ctx.wr(ctx.get_x(8), u8(b))),
        }
        h.run_both(0x01db6da0, x_in={0: psub}, mem_init=mem,
                   check_ranges=[(psub + 0xabfb, 1), (0x045bdd30, 1)],
                   stubs=stubs, check_x0=True, label=f"6da0_{lbl}")

    # 14. 0x01dbcd60 (PlayerSub::getOverrideItem)
    out_it = B + 0x3000
    s_va = B + 0x3100
    nul_va = got_q(0x042d0660)
    nul_ch = h.main_img_clean[nul_va - MAIN_BASE]
    for lbl, b_abf5, ch, valid, r7b8e in [
        ("abf5_set", 1, nul_ch, 1, 1),
        ("str_nonempty", 0, nul_ch ^ 1, 1, 1),
        ("id_invalid", 0, nul_ch, 0, 1),
        ("id_valid_no", 0, nul_ch, 1, 0),
        ("id_valid_yes", 0, nul_ch, 1, 1),
    ]:
        mem = {psub + 0xabf5: u8(b_abf5), psub + 0x49a8: u64(s_va), s_va: u8(ch)}
        pid_va = B + 0x3120
        mem[pid_va] = u8(2 if valid else 0xff)
        stubs = {
            0x01db6da0: lambda ctx, a, p=pid_va: (ctx.log.append(("6da0", ctx.get_x(0))), ctx.set_x(0, p)),
            0x01da3fc0: lambda ctx, a: (ctx.log.append(("3fc0",)), ctx.wr(ctx.get_x(0), ctx.rd(ctx.get_x(1), 1))),
            0x01da4020: lambda ctx, a: ctx.set_x(0, 1 if ctx.rd(ctx.get_x(0), 1)[0] < 8 else 0),
            0x01e7b8e0: lambda ctx, a, r=r7b8e: (ctx.log.append(("b8e0", ctx.rd(ctx.get_x(0), 1))), ctx.set_x(0, r)),
            0x01f588a0: lambda ctx, a: ctx.log.append(("88a0", ctx.get_x(0), ctx.get_x(1) & 0xffffffff)),
            0x01f589b0: lambda ctx, a: ctx.log.append(("89b0", ctx.get_x(0), ctx.get_x(1))),
        }
        h.run_both(0x01dbcd60, x_in={0: psub, 8: out_it}, mem_init=mem, stubs=stubs, label=f"cd60_{lbl}")

    # 15. 0x01e76d70 (PlayerEventFlag::isFlag2Set)
    mgr3e00 = got_q(0x042d3e00)
    obj3e00 = B + 0x3200
    for lbl, mptr, bits, g40, acq in [
        ("mgr_set", obj3e00, 4, 1, 0),
        ("mgr_clr", obj3e00, 0xfb, 1, 0),
        ("null_g1_set", 0, 4, 1, 0),
        ("null_g0_acq1", 0, 4, 0, 1),
        ("null_g0_acq0", 0, 4, 0, 0),
    ]:
        mem = {mgr3e00: u64(mptr), obj3e00 + 0x1fc: u32(bits), 0x045cc9f0: u32(bits), 0x045cca30: u8(g40)}
        stubs = {
            0x0320e3e0: lambda ctx, a, r=acq: (ctx.log.append(("acq", ctx.get_x(0))), ctx.set_x(0, r)),
            0x0320e3f0: lambda ctx, a: ctx.log.append(("rel", ctx.get_x(0))),
        }
        h.run_both(0x01e76d70, mem_init=mem, check_ranges=[(0x045cc9f0, 4)], stubs=stubs,
                   check_x0=True, label=f"6d70_{lbl}")

    # 16. 0x01f4a810 (PlayerSave::getEventFlagByName)
    pid_s = B + 0x3400
    name_s = B + 0x3420
    save_s = B + 0x3500
    arr_hdr = B + 0x3600
    tbl_s = B + 0x3700
    for lbl, sv, c1d0, idx_r in [
        ("save_null", 0, 0, 0),
        ("key_null", save_s, 0, 0),
        ("hit_idx", save_s, B + 0x3800, 3),
        ("oob_idx", save_s, B + 0x3800, 0x800),
    ]:
        mem = {
            pid_s: u8(1),
            arr_hdr + 8: u64(tbl_s), arr_hdr + 0x10: u64(0x10),
            tbl_s + 0x10: u16(0x1111) + u16(0x2222) + u16(0x3333) + u16(0x4444),
        }
        stubs = {
            0x01da3fc0: lambda ctx, a: ctx.wr(ctx.get_x(0), ctx.rd(ctx.get_x(1), 1)),
            0x01ef62e0: lambda ctx, a, s=sv: (ctx.log.append(("62e0", ctx.rd(ctx.get_x(0), 1))), ctx.set_x(0, s)),
            0x01f4a5f0: lambda ctx, a: (ctx.log.append(("a5f0", ctx.get_x(0))), ctx.set_x(0, 0x77)),
            0x01ee9350: lambda ctx, a: (ctx.log.append(("9350", ctx.get_x(1), ctx.get_x(2) & 0xffffffff)),
                                        ctx.wr(ctx.get_x(0) + 8, u64(arr_hdr))),
            0x01f4c1d0: lambda ctx, a, r=c1d0: (ctx.log.append(("c1d0", ctx.get_x(0))), ctx.set_x(0, r)),
            0x01f4a080: lambda ctx, a, r=idx_r: (ctx.log.append(("a080", ctx.get_x(0))), ctx.set_x(0, r)),
            0x01ee93d0: lambda ctx, a: ctx.log.append(("93d0", ctx.rd(ctx.get_x(0), 16))),
        }
        h.run_both(0x01f4a810, x_in={0: pid_s, 1: name_s}, mem_init=mem, stubs=stubs,
                   check_x0=True, label=f"a810_{lbl}")

    # 17. 0x01062e50 (ActorMgr::findByHandle)
    amgr, atbl, act = B + 0x4000, B + 0x4100, B + 0x4800
    hval = (5 << 20) | 0x1234
    for lbl, hv, w2, cand, fl, a230 in [
        ("zero", 0, 0, act, 0, hval),
        ("null_cand", hval, 0, 0, 0, hval),
        ("dead_skip", hval, 0, act, 2, hval),
        ("dead_allow", hval, 1, act, 2, hval),
        ("mismatch", hval, 0, act, 0, hval + 1),
        ("match", hval, 0, act, 0, hval),
    ]:
        mem = {amgr + 8: u64(atbl), atbl + 5 * 8: u64(cand), act + 0x248: u32(fl), act + 0x230: u32(a230)}
        h.run_both(0x01062e50, x_in={0: amgr, 1: hv, 2: w2}, mem_init=mem, check_x0=True, label=f"2e50_{lbl}")

    # 18. 0x0103fa40 (ActorRef::acquire)
    mgr_slot = got_q(0x042d0de0)
    tls_slot_ptr = got_q(0x042d1f90)
    tls_obj = B + 0x5000
    mgr_obj = B + 0x5100
    thr_obj = B + 0x5200
    thr_vt  = B + 0x5300
    ref_out = B + 0x5400
    h_in    = B + 0x5420
    f_prio  = STUB_BASE + 0x120
    for lbl, mgr_p, st, prio, m5d0, ret_act, a150, a248 in [
        ("null_mgr", 0, 1, 0x10, 0, act, 1, 0x10),
        ("st_bad", mgr_obj, 2, 0x10, 0, act, 1, 0x10),
        ("st1_lo_prio", mgr_obj, 1, 0x10, 0, act, 1, 0x10),
        ("stneg1_hi_ok", mgr_obj, 0xffffffff, 0x12, 3, act, 0, 0),
        ("st1_hi_bad", mgr_obj, 1, 0x12, 2, act, 1, 0x10),
        ("null_act", mgr_obj, 1, 0x10, 0, 0, 0, 0),
    ]:
        mem = {
            mgr_slot: u64(mgr_p), tls_slot_ptr: u64(tls_obj), tls_obj + 0x68: u32(7),
            mgr_obj + 0x1c0: u64(amgr), mgr_obj + 0x270: u32(st), mgr_obj + 0x5d0: u32(m5d0),
            thr_obj: u64(thr_vt), thr_vt + 0x60: u64(f_prio),
            h_in: u32(hval), act + 0x150: u32(a150), act + 0x248: u32(a248),
        }
        stubs = {
            0x01062e50: lambda ctx, a, ra=ret_act: (ctx.log.append(("2e50", ctx.get_x(0), ctx.get_x(1) & 0xffffffff, ctx.get_x(2) & 0xffffffff)), ctx.set_x(0, ra)),
            0x0320e5c0: lambda ctx, a: (ctx.log.append(("tls", ctx.get_x(0) & 0xffffffff)), ctx.set_x(0, thr_obj)),
            f_prio:     lambda ctx, a, p=prio: (ctx.log.append(("prio", ctx.get_x(0))), ctx.set_x(0, p)),
        }
        h.run_both(0x0103fa40, x_in={0: ref_out, 1: h_in, 2: 1}, mem_init=mem,
                   check_ranges=[(ref_out, 16)], stubs=stubs, label=f"fa40_{lbl}")

    # 19. 0x01034ad0 (ActorSpawnArg::ctor)
    sp_arg = B + 0x5800
    for lbl, buf_override in [("normal", None), ("const_empty", 0x039d4e28)]:
        def _0780(ctx, a, ov=buf_override):
            ctx.log.append(("0780", ctx.get_x(0), ctx.rd(ctx.get_x(0), 0x14)))
            if ov is not None:
                ctx.wr(ctx.get_x(0) + 8, u64(ov))
        stubs = {
            0x02990780: _0780,
            0x0320e440: lambda ctx, a: ctx.log.append(("memset", ctx.get_x(0), ctx.get_x(1) & 0xffffffff, ctx.get_x(2))),
        }
        h.run_both(0x01034ad0, x_in={0: sp_arg}, check_ranges=[(sp_arg, 0xd8)], stubs=stubs, label=f"4ad0_{lbl}")

    # 20. 0x01dbcfd0 (PlayerSub::updateGroundProbe)
    gp = B + 0x6000
    for w1 in [1, 0]:
        for a4 in [0, 1]:
            for r in ([0] if w1 else [0, 1, 2, 3, 4]):
                mem = {gp + 0x3c: u8(0), gp + 0x9c: u32(0x12345678), gp + 0xa0: u8(0x5a), gp + 0xa4: u32(a4)}
                def _20c0(ctx, a, rv=r):
                    stk0 = struct.unpack("<Q", ctx.rd(ctx.get_sp(), 8))[0]
                    ctx.log.append(("20c0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
                                    ctx.get_x(3) & 0xffffffff, stk0))
                    ctx.set_x(0, rv)
                h.run_both(0x01dbcfd0, x_in={0: gp, 1: w1}, mem_init=mem,
                           check_ranges=[(gp + 0x3c, 1), (gp + 0x90, 8), (gp + 0x180, 4)],
                           stubs={0x01dc20c0: _20c0}, label=f"cfd0_w{w1}_a{a4}_r{r}")

    # 21. 0x01db8cd0 (PlayerSub::isEquipFlags45)
    for valid, mask in [(0, 0x30), (1, 0x00), (1, 0x10), (1, 0x20), (1, 0x30), (1, 0xffff)]:
        stubs = {
            0x01f58d00: lambda ctx, a, v=valid: ctx.set_x(0, v),
            0x01a9c290: lambda ctx, a: ctx.log.append(("c290", ctx.get_x(1))),
            0x01a9e540: lambda ctx, a, m=mask: (ctx.log.append(("e540",)), ctx.set_x(0, m)),
        }
        h.run_both(0x01db8cd0, x_in={0: B + 0x6400}, stubs=stubs, check_x0=True, label=f"8cd0_v{valid}_m{mask:#x}")

    # 22. 0x0105ce40 (PlayerSub::updateSubState — all 5 switch paths)
    ss = B + 0x6800
    p30 = B + 0x6900
    g25a0 = got_q(0x042d25a0)
    g0780 = got_q(0x042d0780)
    g0780_obj = B + 0x6a00
    sub_mgr = B + 0x6c00
    for lbl, st, a8, a9, r6270, r7720, x0_100, rbda0 in [
        ("st0_a8_0", 0, 0, 0, 0, 0, 0, 0),
        ("st0_a8_1", 0, 1, 0, 0, 0, 0, 0),
        ("st1_6270_0", 1, 0, 0, 0, 0, sub_mgr, 0),
        ("st1_7720_1", 1, 0, 0, 1, 1, sub_mgr, 0),
        ("st1_x0_0", 1, 0, 0, 1, 0, 0, 0),
        ("st1_a9_0", 1, 0, 0, 1, 0, sub_mgr, 0),
        ("st1_a9_1", 1, 0, 1, 1, 0, sub_mgr, 0),
        ("st2_tail", 2, 0, 0, 0, 0, 0, 0),
        ("st3_busy", 3, 0, 0, 0, 0, 0, 1),
        ("st3_done", 3, 0, 0, 0, 0, 0, 0),
        ("st4_oob",  4, 0, 0, 0, 0, 0, 0),
    ]:
        mem = {
            ss: u32(st), ss + 0x30: u64(p30), ss + 0xa8: u8(a8), ss + 0xa9: u8(a9), ss + 0xaa: u8(1),
            g25a0: u64(B + 0x6d00), g0780: u64(g0780_obj), g0780_obj + 0x100: u64(x0_100),
        }
        stubs = {
            0x010b6260: lambda ctx, a: ctx.log.append(("6260", ctx.get_x(0), ctx.get_x(1))),
            0x010b6270: lambda ctx, a, r=r6270: (ctx.log.append(("6270", ctx.get_x(0))), ctx.set_x(0, r)),
            0x010b7720: lambda ctx, a, r=r7720: (ctx.log.append(("7720", ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, r)),
            0x0168ff10: lambda ctx, a: ctx.log.append(("ff10", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3) & 0xffffffff)),
            0x0168fc10: lambda ctx, a: ctx.log.append(("fc10", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3) & 0xffffffff)),
            0x0105cf60: lambda ctx, a: ctx.log.append(("cf60", ctx.get_x(0))),
            0x0168bda0: lambda ctx, a, r=rbda0: (ctx.log.append(("bda0", ctx.get_x(0))), ctx.set_x(0, r)),
            0x010b5f20: lambda ctx, a: ctx.log.append(("5f20", ctx.get_x(0))),
        }
        h.run_both(0x0105ce40, x_in={0: ss}, mem_init=mem, check_ranges=[(ss, 4), (ss + 0xa8, 4)],
                   stubs=stubs, label=f"ce40_{lbl}")


def test_wave_j2a_phase0_pack(h: Harness):
    """Wave J2-A: 0x01043de0, 0x017d0b00, 0x01c647b0 (3 PCs, 0-ULP bit-exact)."""
    B = HEAP_BASE + 0x260000
    s_vt_got = h.rd_clean64(0x042d0668)

    # 1. 0x01043de0 (ModelComponent::calcPhase0)
    mc = B + 0x0000
    mc_vt = B + 0x0200
    mdl = B + 0x0400
    fn_1d8 = STUB_BASE + 0x2000
    fn_1b8 = STUB_BASE + 0x2010
    for lbl, m8a8, res_1d8 in [
        ("null_mdl", 0, 0),
        ("has_mdl_0", mdl, 0),
        ("has_mdl_1", mdl, 1),
    ]:
        mem = {
            mc: u64(mc_vt),
            mc + 0x8a8: u64(m8a8),
            mc_vt + 0x1b8: u64(fn_1b8),
            mc_vt + 0x1d8: u64(fn_1d8),
        }
        stubs = {
            fn_1d8: lambda ctx, a, r=res_1d8: (ctx.log.append(("1d8", ctx.get_x(0))), ctx.set_x(0, r)),
            0x02ab6310: lambda ctx, a: ctx.log.append(("6310", ctx.get_x(0), ctx.get_x(1) & 0xffffffff)),
            fn_1b8: lambda ctx, a: ctx.log.append(("1b8", ctx.get_x(0))),
        }
        h.run_both(0x01043de0, x_in={0: mc}, mem_init=mem, stubs=stubs, label=f"3de0_{lbl}")

    # 2. 0x017d0b00 (HumanModelComponent::calcPhase0)
    hmc = B + 0x1000
    hmc_vt = B + 0x2000
    fn_530 = STUB_BASE + 0x2020
    for lbl, w1, d1c_bits in [
        ("w1_0", 0, 0x0),
        ("w1_2", 2, 0x4),
        ("w1_1_bit_clear", 1, 0x0),
        ("w1_1_bit_set", 1, 0x4),
        ("w1_1_other_bits", 1, 0xfffffffb),
    ]:
        mem = {
            hmc: u64(hmc_vt),
            hmc + 0xd1c: u32(d1c_bits),
            hmc_vt + 0x530: u64(fn_530),
            0x042d0668: u64(s_vt_got),
        }
        def _7080(ctx, a):
            x1 = ctx.get_x(1)
            ctx.log.append(("7080", ctx.get_x(0), ctx.rd(x1, 16), ctx.get_x(2) & 0xffffffff))
        stubs = {
            0x017d0be0: lambda ctx, a: ctx.log.append(("0be0", ctx.get_x(0))),
            0x01046150: lambda ctx, a: ctx.log.append(("6150", ctx.get_x(0), ctx.get_x(1) & 0xffffffff)),
            0x01047080: _7080,
            0x017d1030: lambda ctx, a: ctx.log.append(("1030", ctx.get_x(0))),
            0x017d1150: lambda ctx, a: ctx.log.append(("1150", ctx.get_x(0))),
            fn_530: lambda ctx, a: ctx.log.append(("530", ctx.get_x(0), ctx.get_x(1) & 0xffffffff)),
        }
        h.run_both(0x017d0b00, x_in={0: hmc, 1: w1}, mem_init=mem, stubs=stubs, label=f"0b00_{lbl}")

    # 3. 0x01c647b0 (PlayerItemEquip::calcPhase0)
    pie = B + 0x4000
    m8a8_obj = B + 0x9000
    p4a68 = B + 0x9200
    p4a70 = B + 0x9400
    p4a78 = B + 0x9600
    p4a80 = B + 0x9800
    pbb0 = B + 0x9a00
    g07b0_slot = h.rd_clean64(0x042d07b0)
    g07b0_obj = B + 0x9d00
    for lbl, has_m, r6da0, ok1, ok2, b4575, has_g, bit4_1, bit4_2, idxs in [
        ("nomdl_init_done", 0, 0, 1, 0, 1, 1, 0, 0, (0, 1, 0, 1, 0)),
        ("mdl_skip_lo_ffff", m8a8_obj, 0x0001ffff, 0, 1, 1, 1, 1, 0, (1, 0, 1, 0, 1)),
        ("mdl_skip_hi_ffff", m8a8_obj, 0xffff0002, 1, 1, 1, 1, 0, 1, (3, 2, 5, 4, 7)),
        ("mdl_valid_init_nullg", m8a8_obj, 0x00030005, 0, 0, 0, 0, 1, 1, (2, 3, 2, 3, 2)),
        ("mdl_valid_init_run", m8a8_obj, 0x00000001, 1, 0, 0, 1, 1, 1, (1, 1, 0, 0, 1)),
    ]:
        mem = {
            pie + 0x8a8: u64(has_m),
            pie + 0xbb0: u64(pbb0),
            pie + 0x4a68: u64(p4a68),
            pie + 0x4a70: u64(p4a70),
            pie + 0x4a78: u64(p4a78),
            pie + 0x4a80: u64(p4a80),
            p4a68 + 0x10: u32(idxs[0]),
            p4a70 + 0x10: u32(idxs[1]),
            p4a78 + 0x10: u32(idxs[2]),
            p4a80 + 0x10: u32(idxs[3]),
            pbb0 + 0x10: u32(idxs[4]),
            0x04575214: u8(b4575),
            g07b0_slot: u64(g07b0_obj if has_g else 0),
        }
        f58_d = {}
        b3230_d = {}
        def _6da0(ctx, a, r=r6da0):
            ctx.log.append(("6da0", ctx.get_x(0), ctx.rd(ctx.get_x(1), 16)))
            ctx.set_x(0, r)
        def _9730(ctx, a):
            ctx.log.append(("9730", ctx.get_x(0), ctx.get_x(1) & 0xffffffff,
                            ctx.rd(ctx.get_x(2), 16), ctx.rd(ctx.get_x(3), 16)))
        def _f58d00(ctx, a, o1=ok1, o2=ok2, d=f58_d):
            ctx.log.append(("f58d00", ctx.get_x(0)))
            ctx.set_x(0, o1 if run_counter(ctx, d) == 0 else o2)
        def _faf0(ctx, a):
            ctx.log.append(("faf0", ctx.get_x(0), ctx.rd(ctx.get_x(1), 16)))
            out = ctx.get_x(2)
            ctx.wr(out + 0, struct.pack("<fff", 1.25, -2.5, 3.75))
        def _5500(ctx, a):
            ctx.log.append(("5500", ctx.get_x(0), ctx.rd(ctx.get_x(1), 16),
                            ctx.get_x(2) & 0xffffffff, ctx.get_s_bits(0)))
        def _3230(ctx, a, b1=bit4_1, b2=bit4_2, d=b3230_d):
            ctx.log.append(("3230", ctx.get_x(0)))
            ctx.set_x(0, b1 if run_counter(ctx, d) == 0 else b2)
        stubs = {
            0x017d1710: lambda ctx, a: ctx.log.append(("1710", ctx.get_x(0))),
            0x02ab6da0: _6da0,
            0x01759730: _9730,
            0x01f58d00: _f58d00,
            0x01c62200: lambda ctx, a: ctx.log.append(("2200", ctx.get_x(0), ctx.get_x(1))),
            0x01c62830: lambda ctx, a: ctx.log.append(("2830", ctx.get_x(0), ctx.get_x(1))),
            0x017cfaf0: _faf0,
            0x02665500: _5500,
            0x01032300: _3230,
            0x01c634f0: lambda ctx, a: ctx.log.append(("34f0", ctx.get_x(0), ctx.get_x(1))),
            0x01c63ed0: lambda ctx, a: ctx.log.append(("3ed0", ctx.get_x(0), ctx.get_x(1))),
            0x01c655c0: lambda ctx, a: ctx.log.append(("55c0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2) & 0xffffffff)),
        }
        h.run_both(0x01c647b0, x_in={0: pie}, mem_init=mem, check_ranges=[(0x04575214, 1)],
                   stubs=stubs, label=f"47b0_{lbl}")


def test_wave_l_task6b(h: Harness):
    """Wave L Task 6b: 0x014d9d60, 0x014d9e20, 0x02650090, 0x01c655c0."""
    # Host libm for bit-exact trig stubs in Unicorn
    libm = ctypes.CDLL(None)
    for nm in ("sinf", "cosf", "asinf"):
        fn = getattr(libm, nm)
        fn.argtypes = [ctypes.c_float]
        fn.restype = ctypes.c_float
    libm.atan2f.argtypes = [ctypes.c_float, ctypes.c_float]
    libm.atan2f.restype = ctypes.c_float

    # 1. 0x014d9e20: clear u16 at [x0 + 0x44]
    e_va = HEAP_BASE + 0x1000
    for val in (0, 0xFFFF, 0x1234):
        h.run_both(0x014d9e20, x_in={0: e_va},
                   mem_init={e_va: b"\xAA" * 0x50, e_va + 0x44: u16(val)},
                   check_ranges=[(e_va, 0x50)], label=f"9e20_{val:x}")

    # 2. 0x014d9d60: FieldObjSubEntry::copyAssign
    dst_va = HEAP_BASE + 0x1100
    src_va = HEAP_BASE + 0x1200
    src_bytes = bytes([(i * 37 + 13) & 0xFF for i in range(0x50)])
    def _st_f589e0(ctx, a):
        ctx.log.append(("89e0", ctx.get_x(0), ctx.get_x(1)))
        ctx.wr(ctx.get_x(0), ctx.rd(ctx.get_x(1), 8))
    def _st_52b400(ctx, a):
        ctx.log.append(("b400", ctx.get_x(0), ctx.get_x(1)))
        ctx.wr(ctx.get_x(0), ctx.rd(ctx.get_x(1), 0x10))
    h.run_both(
        0x014d9d60, x_in={0: dst_va, 1: src_va},
        mem_init={dst_va: b"\x55" * 0x50, src_va: src_bytes},
        check_ranges=[(dst_va, 0x50)],
        stubs={0x01f589e0: _st_f589e0, 0x0152b400: _st_52b400},
        label="9d60_copy",
    )

    # 3. 0x02650090: XLinkHandle::getEventHandle
    xh_va = HEAP_BASE + 0x1300
    for lbl, b8, p10 in [("b8_0", 0, 0x06412340), ("p10_0", 1, 0), ("ok", 1, 0x06412340), ("b8_3", 3, 0x06412340)]:
        def _st_3e50(ctx, a):
            ctx.log.append(("3e50", ctx.get_x(0)))
            ctx.set_x(0, 0xDEADBEEF12345678)
        h.run_both(
            0x02650090, x_in={0: xh_va},
            mem_init={xh_va + 8: u8(b8), xh_va + 0x10: u64(p10)},
            stubs={0x02653e50: _st_3e50},
            check_x0=True, label=f"0090_{lbl}",
        )

    # 4. 0x01c655c0: PlayerItemEquip::applyToolTransform (COLD P0)
    pie    = HEAP_BASE + 0x10000
    item_p = HEAP_BASE + 0x02000
    str_tb = HEAP_BASE + 0x02100
    str_tx = HEAP_BASE + 0x02300
    ss_vt  = HEAP_BASE + 0x02500
    arr25b = HEAP_BASE + 0x02600
    x20_o  = HEAP_BASE + 0x02800
    x20_vt = HEAP_BASE + 0x02980
    pos_v  = HEAP_BASE + 0x02B00
    rot_v  = HEAP_BASE + 0x02B20
    scl_v  = HEAP_BASE + 0x02B40
    p4940  = HEAP_BASE + 0x02C00
    p2f0   = HEAP_BASE + 0x03000
    pbb0   = HEAP_BASE + 0x03500
    pbc0   = HEAP_BASE + 0x03600
    act_o  = HEAP_BASE + 0x03700
    act_vt = HEAP_BASE + 0x03800
    p68_o  = HEAP_BASE + 0x03900
    p68_vt = HEAP_BASE + 0x03E00
    p60_o  = HEAP_BASE + 0x03F00
    p60_vt = HEAP_BASE + 0x03F80

    V_SS18   = STUB_BASE + 0x900
    V_ACT20  = STUB_BASE + 0x904
    V_P68_10 = STUB_BASE + 0x908
    V_P60_10 = STUB_BASE + 0x90C
    V_PRM_F0 = STUB_BASE + 0x910

    g_0660 = h.rd_clean64(0x042d0660)
    g_f50  = h.rd_clean64(0x042e8f50)
    g_f58  = h.rd_clean64(0x042e8f58)
    g_7c0  = h.rd_clean64(0x042d17c0)
    g_7c8  = h.rd_clean64(0x042d17c8)
    g_6b0  = h.rd_clean64(0x042d16b0)
    g_6b8  = h.rd_clean64(0x042d16b8)

    # Pre-populate 36 distinct names in str_tb
    base_str_mem = {g_0660: u8(0)}
    for k in range(36):
        s_va = str_tx + k * 12
        base_str_mem[str_tb + k * 8] = u64(s_va)
        base_str_mem[s_va] = f"Tool_{k:02d}\x00".encode()

    cases = [
        # (lbl, item_id, w2, r1c90, kind_out, p4940_en, st358, h_val, act_p, rtti_a, rtti_68, g_init, rot_xyz)
        ("empty_m2",    -2, 0, 1,  3, 1, 0x01, 77, act_o, 1, 1, 1, (0.3, 0.4, 0.5)),
        ("no_1c90",     10, 0, 0,  3, 0, 0x00,  0, act_o, 1, 1, 1, (0.3, 0.4, 0.5)),
        ("kind3_w0",    10, 0, 1,  3, 1, 0x01, 77, act_o, 1, 1, 1, (0.3, -0.4, 0.5)),
        ("kind3_w1",    10, 1, 1,  3, 1, 0x02, 77, act_o, 1, 1, 0, (-0.2, 0.6, -0.8)),  # uninit guards!
        ("kind7_w1",    10, 1, 1,  7, 1, 0x0f, 88, act_o, 1, 1, 1, (0.2, 0.3, 0.4)),    # bc0 + skip 42a0
        ("kind7_w0_n",  10, 0, 1,  7, 1, 0x0e, 77, act_o, 1, 1, 1, (0.35, -0.45, 0.65)),# inv-euler normal!
        ("kind7_w0_gl", 10, 0, 1,  7, 1, 0x0e, 77, act_o, 1, 1, 1, (0.0, 1.5707964, 0.0)), # inv-euler gimbal lock!
        ("kind_oob",    10, 0, 1, 40, 0, 0x00, 77, act_o, 1, 1, 1, (0.1, 0.2, 0.3)),    # kind > 0x23 -> x20=0
        ("rtti_fail",   10, 0, 1,  3, 0, 0x00, 77, act_o, 0, 1, 1, (0.1, 0.2, 0.3)),
        ("p68_fail",    10, 0, 1,  3, 0, 0x00, 77, act_o, 1, 0, 1, (0.1, 0.2, 0.3)),
    ]
    for lbl, it_id, w2, r1c90, k_out, has_4940, st358, h_val, act_p, ra, r68, gi, rot_xyz in cases:
        mem = dict(base_str_mem)
        mem.update({
            item_p: struct.pack("<h", it_id) + b"\x00" * 6,
            pie + 0xbb0: u64(pbb0),
            pie + 0xbc0: u64(pbc0),
            pie + 0x25b0: u32(36),
            pie + 0x25b8: u64(arr25b),
            pie + 0x4940: u64(p4940 if has_4940 else 0),
            pie + 0x4a34: b"\xCC" * 0x30,
            p4940 + 0x2f0: u64(p2f0),
            p2f0 + 0x358: u32(st358),
            pbb0 + 0x10: u32(0), pbb0 + 0x28: u32(h_val),
            pbc0 + 0x10: u32(1), pbc0 + 0x48: u32(h_val),
            x20_o + 0x30: u64(x20_vt),
            x20_o + 0x60: u64(x20_vt),
            x20_o + 0x98: u64(x20_vt),
            x20_vt + 0xf0: u64(V_PRM_F0),
            pos_v: struct.pack("<3f", 1.25, -2.5, 3.75),
            rot_v: struct.pack("<3f", *rot_xyz),
            scl_v: f32(1.5),
            act_o: u64(act_vt), act_o + 0x60: u64(p60_o), act_o + 0x68: u64(p68_o),
            act_vt + 0x20: u64(V_ACT20),
            p68_o: u64(p68_vt), p68_o + 0x344: b"\xDD" * 0x30,
            p68_vt + 0x10: u64(V_P68_10),
            p60_o: u64(p60_vt), p60_vt + 0x10: u64(V_P60_10),
            g_f50: u8(gi), g_7c0: u8(gi), g_6b0: u8(gi),
        })
        # Patch SafeString vtable at got(0x042d0668) + 0x10 + 0x18? No, put V_SS18 at real vtable slot or patch 0x042d0668
        mem[0x042d0668] = u64(ss_vt)
        mem[ss_vt + 0x10 + 0x18] = u64(V_SS18)
        for k in range(36):
            mem[arr25b + k * 8] = u64(x20_o)

        def _st_1c90(ctx, a, r=r1c90, ko=k_out):
            ctx.log.append(("1c90", struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]))
            ctx.wr(ctx.get_x(0), u32(ko))
            ctx.set_x(0, r)
        def _st_fd00(ctx, a, ap=act_p):
            ctx.log.append(("fd00", struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]))
            ctx.wr(ctx.get_x(0), u64(ap) + u8(1 if ap else 0) + u8(1 if ap else 0))
        def _st_prm(ctx, a):
            o = ctx.get_x(0)
            ctx.log.append(("prm", o - x20_o))
            if o == x20_o + 0x98: ctx.set_x(0, pos_v)
            elif o == x20_o + 0x60: ctx.set_x(0, rot_v)
            else: ctx.set_x(0, scl_v)
        def _st_ga(ctx, a):
            va = ctx.get_x(0)
            b = ctx.rd(va, 1)[0]
            ctx.log.append(("ga", va, b))
            ctx.set_x(0, 0 if (b & 1) else 1)
        def _st_gr(ctx, a):
            va = ctx.get_x(0)
            ctx.log.append(("gr", va))
            ctx.wr(va, u8(1))
        def _st_sinf(ctx, a): ctx.set_s(0, libm.sinf(ctypes.c_float(ctx.get_s(0))))
        def _st_cosf(ctx, a): ctx.set_s(0, libm.cosf(ctypes.c_float(ctx.get_s(0))))
        def _st_asinf(ctx, a): ctx.set_s(0, libm.asinf(ctypes.c_float(ctx.get_s(0))))
        def _st_atan2f(ctx, a):
            y = bits_f32(ctx.get_s_bits(0))
            x = bits_f32(ctx.get_s_bits(1))
            ctx.set_s(0, libm.atan2f(ctypes.c_float(y), ctypes.c_float(x)))

        stubs = {
            0x01a9c290: lambda ctx, a: ctx.log.append(("c290",)),
            0x01a9d0b0: lambda ctx, a: (ctx.log.append(("d0b0",)), ctx.set_x(0, 5)),
            0x017f1c90: _st_1c90,
            0x017df8d0: lambda ctx, a: ctx.set_x(0, str_tb),
            V_SS18:     lambda ctx, a: None,
            0x017d42a0: lambda ctx, a: ctx.log.append(("42a0", ctx.get_s_bits(0))),
            0x017d41d0: lambda ctx, a: ctx.log.append(("41d0", ctx.get_s_bits(0))),
            0x0103fd00: _st_fd00,
            0x0103fcc0: lambda ctx, a: ctx.log.append(("fcc0",)),
            V_ACT20:    lambda ctx, a, ok=ra: (ctx.log.append(("act20", ctx.get_x(0))), ctx.set_x(0, ok)),
            V_P68_10:   lambda ctx, a, ok=r68: (ctx.log.append(("p68_10", ctx.get_x(0))), ctx.set_x(0, ok)),
            V_P60_10:   lambda ctx, a: (ctx.log.append(("p60_10", ctx.get_x(0))), ctx.set_x(0, 1)),
            V_PRM_F0:   _st_prm,
            0x017d7b20: lambda ctx, a: ctx.log.append(("7b20", ctx.get_x(0), ctx.get_s_bits(0))),
            0x017d7920: lambda ctx, a: ctx.log.append(("7920", ctx.get_x(0), ctx.get_s_bits(0))),
            0x0320e3e0: _st_ga,
            0x0320e3f0: _st_gr,
            0x0320e580: _st_sinf,
            0x0320e590: _st_cosf,
            0x0320e5a0: _st_atan2f,
            0x0320e5d0: _st_asinf,
        }
        h.run_both(
            0x01c655c0, x_in={0: pie, 1: item_p, 2: w2}, mem_init=mem,
            check_ranges=[(p68_o + 0x344, 0x30), (pie + 0x4a34, 0x30), (g_f50, 1), (g_7c0, 1), (g_6b0, 1)],
            stubs=stubs, label=f"55c0_{lbl}",
        )


Q16_T34_NONSTANDALONE_TEST_C = r"""
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"

static bool     s_q16_dense     = true;
static uint32_t s_q16_gov       = 3u;
static bool     s_q16_cam_cut   = false;
static uint32_t s_q16_frame     = 10u;
static uint32_t s_q16_epoch     = 1u;

static uint32_t s_cnt_be1c0_vfn10 = 0u;
static uint32_t s_cnt_be1c0_dtor  = 0u;
static uint32_t s_cnt_014a79e0    = 0u;
static uint32_t s_cnt_01155b60    = 0u;
static uint32_t s_cnt_026500d0    = 0u;
static uint32_t s_cnt_0103fef0    = 0u;

static uint32_t s_mock_h1_va = 0u;
static uint32_t s_mock_h2_va = 0u;

uint8_t *g_guest_base       = NULL;
uint8_t *g_guest_arena      = NULL;
size_t   g_guest_arena_size = 0x06600000u;

bool     acnh_perf_dense_island_active(void) { return s_q16_dense; }
uint32_t acnh_perf_cpu_gov_level(void)       { return s_q16_gov; }
bool     acnh_perf_is_cam_cut_cooldown(void) { return s_q16_cam_cut; }
uint32_t acnh_perf_get_frame_count32(void)   { return s_q16_frame; }
uint32_t acnh_perf_get_scene_epoch(void)     { return s_q16_epoch; }
bool     acnh_perf_should_throttle_insect_p2(const uint8_t *m, uint32_t a, uint32_t f, bool st) {
    (void)m; (void)a; (void)f; (void)st;
    return false;
}
void hle_override(uint64_t pc, void (*fn)(Cpu *), const char *name) {
    (void)pc; (void)fn; (void)name;
}

static inline void q_st8(uint8_t *m, uint32_t va, uint8_t v)   { le_st8(m + va, v); }
static inline void q_st16(uint8_t *m, uint32_t va, uint16_t v) { le_st16(m + va, v); }
static inline void q_st32(uint8_t *m, uint32_t va, uint32_t v) { le_st32(m + va, v); }
static inline void q_st64(uint8_t *m, uint32_t va, uint64_t v) { le_st64(m + va, v); }
static inline void q_stf32(uint8_t *m, uint32_t va, float v)   { le_stf32(m + va, v); }

void hle_game_0103fef0(Cpu *c) {
    s_cnt_0103fef0++;
    uint32_t out = (uint32_t)c->x[0];
    uint32_t src = (uint32_t)c->x[1];
    uint32_t hva = (src == le_ld32(c->mem + 0x042e2358u)) ? s_mock_h1_va : s_mock_h2_va;
    q_st64(c->mem, out + 0u, (uint64_t)hva);
    q_st8(c->mem,  out + 8u, 1u);
    q_st8(c->mem,  out + 10u, 1u);
}
void hle_game_026500d0(Cpu *c) { (void)c; s_cnt_026500d0++; }
void hle_game_01e669c0(Cpu *c) { (void)c; }
void hle_game_01e669e0(Cpu *c) { (void)c; }
void hle_game_01e66950(Cpu *c) { c->x[0] = 0ull; }
void hle_game_01e66810(Cpu *c) { (void)c; }

void rt_dispatch(Cpu *c) {
    uint64_t pc = c->pc;
    if (pc == 0x03881010ull) { // custom event-buf slot +0x10 returning 1
        s_cnt_be1c0_vfn10++;
        c->x[0] = 1ull;
        return;
    }
    if (pc == 0x03881000ull) { // custom event-buf slot +0x00 dtor
        s_cnt_be1c0_dtor++;
        return;
    }
    if (pc == 0x014a79e0ull) { // FieldObjSubMgr::processPendingSpawns inner spawn check
        s_cnt_014a79e0++;
        return;
    }
    if (pc == 0x01155b60ull) { // Insect P2 shadow/pos writeback
        s_cnt_01155b60++;
        return;
    }
    if (pc == 0x03882000ull) { // mock RTTI check vfn returning 1
        c->x[0] = 1ull;
        return;
    }
    if (pc == 0x03883000ull) { // mock insect vt+0x1f0/+0x1f8 returning 0.0f & thr prio 0
        c->x[0] = 0ull;
        memset(c->v[0].b, 0, 16);
        return;
    }
    if (pc == 0x011fd800ull) {
        c->x[0] = 0ull;
        return;
    }
    if (pc == 0x0320e5c0ull) { // TLS get -> mock thread obj
        c->x[0] = 0x06216200ull;
        return;
    }
    c->x[0] = 0ull;
}

void guest_call(Cpu *c, uint64_t addr) {
    c->pc = addr;
    rt_dispatch(c);
}

extern void     hle_game_014be1c0(Cpu *c);
extern void     hle_game_0149ff60(Cpu *c);
extern void     hle_game_014931f0(Cpu *c);
extern void     hle_game_0149f6e0(Cpu *c);
extern void     hle_game_01885a70(Cpu *c);
extern uint32_t t34_fo_p1_has_active_entries(uint32_t x19);
extern uint32_t t34_fo_p1_active_state(uint32_t x19);
extern uint8_t  q16_t34_get_ff60_saw_active(void);

int test_q16_t34_nonstandalone(uint8_t *arena) {
    g_guest_base       = arena;
    g_guest_arena      = arena;
    g_guest_arena_size = 0x06600000u;

    Cpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.mem = arena;
    cpu.sp  = 0x065ff000ull;

    s_q16_dense   = true;
    s_q16_gov     = 3u;
    s_q16_cam_cut = false;
    s_q16_frame   = 10u;
    s_q16_epoch   = 1u;

    const uint32_t base = 0x06200000u;
    memset(arena + base, 0, 0x300000u);

    // ------------------------------------------------------------------
    // Test 1: hle_game_014be1c0 (FieldObjEventBuf::clearAll) 0-ULP skip of reset_vt!
    // ------------------------------------------------------------------
    const uint32_t ebuf      = base + 0x001000u;
    const uint32_t reset_got = base + 0x000100u;
    const uint32_t reset_vt  = reset_got + 0x10u;
    const uint32_t act_vt    = base + 0x000200u;
    q_st64(arena, 0x042d1478u, reset_got);
    q_st64(arena, reset_vt + 0x10u, 0x010219e0ull);
    q_st64(arena, act_vt + 0x00u, 0x03881000ull);
    q_st64(arena, act_vt + 0x10u, 0x03881010ull);
    for (uint32_t off = 0u; off < 0xa00u; off += 0x20u) {
        q_st64(arena, ebuf + 0x7258u + off, reset_vt);
    }
    q_st32(arena, ebuf + 0x7c58u, 5u);
    s_cnt_be1c0_vfn10 = s_cnt_be1c0_dtor = 0u;
    cpu.x[0] = ebuf;
    hle_game_014be1c0(&cpu);
    if (s_cnt_be1c0_vfn10 != 0u || s_cnt_be1c0_dtor != 0u) return 701;
    if (le_ld32(arena + ebuf + 0x7c58u) != 0u) return 702;

    // Now put 1 active slot at index 17 -> MUST invoke +0x10 & +0x00 once and reset to reset_vt!
    q_st64(arena, ebuf + 0x7258u + 17u * 0x20u, act_vt);
    q_st32(arena, ebuf + 0x7c58u, 1u);
    cpu.x[0] = ebuf;
    hle_game_014be1c0(&cpu);
    if (s_cnt_be1c0_vfn10 != 1u || s_cnt_be1c0_dtor != 1u) return 703;
    if (le_ld64(arena + ebuf + 0x7258u + 17u * 0x20u) != reset_vt) return 704;

    // ------------------------------------------------------------------
    // Test 2: hle_game_0149ff60 (flushPendingGridOps) Q14 false-active fix!
    // ------------------------------------------------------------------
    const uint32_t anim_arr = base + 0x010000u;
    const uint32_t anim_def = base + 0x012000u;
    const uint32_t h1_slot  = base + 0x012100u;
    const uint32_t h2_slot  = base + 0x012110u;
    const uint32_t rtti_g   = base + 0x012120u;
    const uint32_t rtti_ti  = base + 0x012130u;
    const uint32_t rtti_vt  = base + 0x012200u;
    const uint32_t fo_mgr1  = base + 0x020000u;
    const uint32_t fo_mgr2  = base + 0x060000u;
    const uint32_t fsub     = base + 0x0a0000u;

    q_st64(arena, 0x042e22d0u, anim_arr);
    q_st64(arena, 0x042d06b0u, anim_def);
    q_st64(arena, 0x042e2358u, h1_slot);
    q_st64(arena, 0x042e2360u, h2_slot);
    q_st32(arena, h1_slot, 0x00100001u);
    q_st32(arena, h2_slot, 0x00200002u);
    q_st32(arena, fo_mgr1 + 0x230u, 0x00100001u);
    q_st32(arena, fo_mgr1 + 0x150u, 1u);
    q_st32(arena, fo_mgr2 + 0x230u, 0x00200002u);
    q_st32(arena, fo_mgr2 + 0x150u, 1u);
    // Wire ActorMgr (0x042d0de0) + TLS (0x042d1f90) so hle_game_0103fb30 resolves fo_mgr1 cleanly!
    const uint32_t amgr_sl  = base + 0x014f00u;
    const uint32_t amgr_obj = base + 0x015000u;
    const uint32_t id_mgr   = base + 0x015800u;
    const uint32_t id_tbl   = base + 0x015900u;
    const uint32_t tls_sl   = base + 0x016000u;
    const uint32_t tls_obj  = base + 0x016020u;
    const uint32_t thr_obj  = base + 0x016200u;
    const uint32_t thr_vt   = base + 0x016400u;
    q_st64(arena, 0x042d0de0u, amgr_sl);
    q_st64(arena, amgr_sl, amgr_obj);
    q_st64(arena, amgr_obj + 0x1c0u, id_mgr);
    q_st32(arena, amgr_obj + 0x270u, 1u);
    q_st64(arena, id_mgr + 0x08u, id_tbl);
    q_st64(arena, id_tbl + 1u * 8u, fo_mgr1);
    q_st64(arena, id_tbl + 2u * 8u, fo_mgr2);
    q_st64(arena, 0x042d1f90u, tls_sl);
    q_st64(arena, tls_sl, tls_obj);
    q_st32(arena, tls_obj + 0x68u, 0u);
    q_st64(arena, thr_obj, thr_vt);
    q_st64(arena, thr_vt + 0x60u, 0x03883000ull);
    q_st64(arena, 0x042e2310u, rtti_g);
    q_st8(arena,  rtti_g, 1u);
    q_st64(arena, 0x042e2318u, rtti_ti);
    q_st64(arena, 0x042e2298u, rtti_vt - 0x10u);
    q_st64(arena, rtti_vt + 0x20u, 0x03882000ull); // mock RTTI match -> returns 1
    q_st64(arena, fo_mgr1, rtti_vt);
    q_st64(arena, fo_mgr2, rtti_vt);
    s_mock_h1_va = fo_mgr1;
    s_mock_h2_va = fo_mgr2;

    // Active swaying tree anim slot 3 referenced by fo_mgr1 entry 0 -> NOT orphaned!
    q_stf32(arena, anim_arr + 3u * 0x28u + 0x1cu, 1.0f);
    q_stf32(arena, anim_arr + 3u * 0x28u + 0x20u, 2.0f);
    q_st32(arena, fo_mgr1 + 0x38cd0u, 1u);
    q_st8(arena,  fo_mgr1 + 0x278u + 0xe0u, 3u);
    q_st32(arena, fo_mgr2 + 0x38cd0u, 0u);
    cpu.x[0] = fsub;
    hle_game_0149ff60(&cpu);
    if (q16_t34_get_ff60_saw_active() != 0u) return 705; // MUST be 0 (not false-active!)
    if (le_ldf32(arena + anim_arr + 3u * 0x28u + 0x1cu) != 1.0f) return 706; // slot 3 untouched!

    // Now add orphaned slot 5 (no FieldObjMgr entry references 5) -> MUST release slot 5 & mark active=1!
    q_stf32(arena, anim_arr + 5u * 0x28u + 0x1cu, 3.0f);
    q_stf32(arena, anim_arr + 5u * 0x28u + 0x20u, 4.0f);
    cpu.x[0] = fsub;
    hle_game_0149ff60(&cpu);
    if (q16_t34_get_ff60_saw_active() != 1u) return 707;
    if (le_ld64(arena + anim_arr + 5u * 0x28u + 0x1cu) != 0ull) return 708; // slot 5 released!

    // ------------------------------------------------------------------
    // Test 3: hle_game_014931f0 + t34_fo_p1_has_active_entries(x19)
    // ------------------------------------------------------------------
    const uint32_t cal_sl = base + 0x012300u;
    q_st64(arena, 0x042d4f00u, cal_sl);
    // Clean sweep on fo_mgr1 (mgr_mode=0, 4 idle entries)
    q_st32(arena, fo_mgr1 + 0x174u, 0u);
    q_st32(arena, fo_mgr1 + 0x248u, 0u);
    q_st32(arena, fo_mgr1 + 0x38cd0u, 4u);
    for (uint32_t i = 0u; i < 4u; i++) {
        uint32_t e = fo_mgr1 + 0x278u + i * 0xe8u;
        q_st64(arena, e + 0xd0u, 2ull); // idle ((x8 & 3)==2 && (x8 & 0x4000)==0)
        q_st32(arena, e + 0xc4u, 0u);
    }
    s_q16_frame = 20u;
    cpu.x[0] = fo_mgr1;
    hle_game_014931f0(&cpu);
    if (t34_fo_p1_has_active_entries(fo_mgr1) != 0u) return 709;
    if (t34_fo_p1_active_state(fo_mgr1) != 0u) return 7091;

    // Make entry 2 active (state 14 with countdown=5 stays active after calcPhase1)
    q_st64(arena, fo_mgr1 + 0x278u + 2u * 0xe8u + 0xd0u, 0ull);
    q_st32(arena, fo_mgr1 + 0x278u + 2u * 0xe8u + 0xc8u, 14u);
    q_st8(arena,  fo_mgr1 + 0x278u + 2u * 0xe8u + 0xdau, 5u);
    s_q16_epoch = 2u; // force fresh full sweep
    s_q16_frame = 21u;
    cpu.x[0] = fo_mgr1;
    hle_game_014931f0(&cpu);
    if (t34_fo_p1_has_active_entries(fo_mgr1) != 1u) return 710;
    if (t34_fo_p1_active_state(fo_mgr1) != 2u) return 7101;
    // Restore entry 2 idle for Test 4
    q_st64(arena, fo_mgr1 + 0x278u + 2u * 0xe8u + 0xd0u, 2ull);
    q_st32(arena, fo_mgr1 + 0x38cd0u, 1u);
    q_st8(arena,  fo_mgr1 + 0x278u + 0xe0u, 3u);

    // ------------------------------------------------------------------
    // Test 4: hle_game_0149f6e0 (FieldObjSubMgr::calcP3) Wave Q16 15 Hz steady-walk + instant wake!
    // ------------------------------------------------------------------
    const uint32_t cam_got   = base + 0x013000u;
    const uint32_t renderer  = base + 0x013020u;
    const uint32_t layer_arr = base + 0x013080u;
    const uint32_t layer0    = base + 0x013100u;
    const uint32_t cam_obj   = base + 0x013200u;
    const uint32_t ev_sl     = base + 0x013300u;
    const uint32_t ev_obj    = base + 0x100000u;
    const uint32_t e60_sl    = base + 0x013400u;
    const uint32_t f22_va    = base + 0x013500u;
    const uint32_t sub_prm   = base + 0x017000u;

    q_st64(arena, 0x042e8158u, cam_got);
    q_st64(arena, cam_got, renderer);
    q_st32(arena, renderer + 0x20u, 1u);
    q_st64(arena, renderer + 0x28u, layer_arr);
    q_st64(arena, layer_arr, layer0);
    q_st64(arena, layer0 + 0x78u, cam_obj);
    q_stf32(arena, cam_obj + 0x38u, 100.0f);
    q_stf32(arena, cam_obj + 0x40u, 100.0f);
    q_stf32(arena, cam_obj + 0x44u, 100.0f);
    q_stf32(arena, cam_obj + 0x48u, 0.0f);
    q_stf32(arena, cam_obj + 0x4cu, 100.0f);
    q_st64(arena, 0x042d0780u, 0ull);

    q_st64(arena, 0x042d3d98u, ev_sl);
    q_st64(arena, ev_sl, ev_obj);
    q_st64(arena, ev_obj + 0x1da0u, 0ull); // ev == 0

    q_st64(arena, 0x042d3e60u, e60_sl);
    q_st64(arena, e60_sl, ebuf);
    q_st64(arena, 0x042e23d0u, f22_va);
    q_st16(arena, f22_va, 0u);
    q_st32(arena, ebuf + 0x9150u, 0u);
    q_st8(arena,  ebuf + 0x2074u, 0u);
    q_st64(arena, 0x042e28f0u, sub_prm);
    // Make sub_prm[0] spawnable kind=2 so 0x0149fb00 increments s_cnt_014a79e0 when NOT skipped!
    q_st32(arena, sub_prm + 0x3cu, 2u);
    q_st8(arena,  sub_prm + 0x47u, 0u);
    // Set other 39 entries non-spawnable (kind=0)
    for (uint32_t k = 1u; k < 0x28u; k++) {
        q_st32(arena, sub_prm + k * 0x48u + 0x3cu, 0u);
    }
    q_st32(arena, fsub + 0x18e08u, 0u); // n8 = 0

    // Frames 29 & 30: 2-frame warmup (Frame 29 registers s_fsub_last_x19; Frame 30 clears a1f70/fe30/ff60/fb00!)
    s_q16_frame = 29u;
    cpu.x[0] = fsub;
    hle_game_0149f6e0(&cpu);
    s_q16_frame = 30u;
    s_cnt_014a79e0 = 0u;
    cpu.x[0] = fsub;
    hle_game_0149f6e0(&cpu);
    if (s_cnt_014a79e0 != 1u) return 711;

    // Frame 31 (ODD), walking (move cam by +20u > 14u hysteresis!): MUST skip 0x0149fb00 via fsub_15hz_odd!
    q_stf32(arena, cam_obj + 0x38u, 120.0f);
    q_stf32(arena, cam_obj + 0x44u, 120.0f);
    s_q16_frame = 31u;
    s_cnt_014a79e0 = 0u;
    cpu.x[0] = fsub;
    hle_game_0149f6e0(&cpu);
    if (s_cnt_014a79e0 != 0u) return 712;

    // Frame 32 (EVEN), still walking (+40u): MUST run 0x0149fb00 (exact 15 Hz)!
    q_stf32(arena, cam_obj + 0x38u, 140.0f);
    q_stf32(arena, cam_obj + 0x44u, 140.0f);
    s_q16_frame = 32u;
    s_cnt_014a79e0 = 0u;
    cpu.x[0] = fsub;
    hle_game_0149f6e0(&cpu);
    if (s_cnt_014a79e0 != 1u) return 713;

    // Frame 33 (ODD), walking (+60u), but gov == 2 -> MUST wake 30 Hz!
    q_stf32(arena, cam_obj + 0x38u, 160.0f);
    q_stf32(arena, cam_obj + 0x44u, 160.0f);
    s_q16_frame = 33u;
    s_q16_gov   = 2u;
    s_cnt_014a79e0 = 0u;
    cpu.x[0] = fsub;
    hle_game_0149f6e0(&cpu);
    s_q16_gov = 3u;
    if (s_cnt_014a79e0 != 1u) return 714;

    // Frame 35 (ODD), walking (+80u), ev == 1 -> MUST wake 30 Hz!
    q_stf32(arena, cam_obj + 0x38u, 180.0f);
    q_stf32(arena, cam_obj + 0x44u, 180.0f);
    q_st64(arena, ev_obj + 0x1da0u, 1ull);
    s_q16_frame = 35u;
    s_cnt_014a79e0 = 0u;
    cpu.x[0] = fsub;
    hle_game_0149f6e0(&cpu);
    q_st64(arena, ev_obj + 0x1da0u, 0ull);
    if (s_cnt_014a79e0 != 1u) return 715;

    // Frame 37 (ODD), standing still (within 14u hyst!), but pending flag at ebuf+0x2b0+5*0x60 bit 1 set!
    // MUST wake with 0-frame latency!
    q_st8(arena, ebuf + 0x2b0u + 5u * 0x60u, 2u);
    s_q16_frame = 37u;
    s_cnt_014a79e0 = 0u;
    cpu.x[0] = fsub;
    hle_game_0149f6e0(&cpu);
    q_st8(arena, ebuf + 0x2b0u + 5u * 0x60u, 0u);
    if (s_cnt_014a79e0 != 1u) return 716;

    // Re-clean saw_bit2 on frame 38 (EVEN), then test retry slot [fsub+0x18e28+8]=1 wakes odd frame 39!
    s_q16_frame = 38u;
    cpu.x[0] = fsub;
    hle_game_0149f6e0(&cpu);
    q_stf32(arena, cam_obj + 0x38u, 200.0f);
    q_stf32(arena, cam_obj + 0x44u, 200.0f);
    q_st8(arena, fsub + 0x18e28u + 8u, 1u);
    s_q16_frame = 39u;
    s_cnt_014a79e0 = 0u;
    cpu.x[0] = fsub;
    hle_game_0149f6e0(&cpu);
    q_st8(arena, fsub + 0x18e28u + 8u, 0u);
    if (s_cnt_014a79e0 != 1u) return 717;

    // ------------------------------------------------------------------
    // Test 5: hle_game_01885a70 Wave Q16 distant flying insect P2 15 Hz / 7.5 Hz + <=22u 30 Hz shield!
    // ------------------------------------------------------------------
    const uint32_t net_sl   = base + 0x018000u;
    const uint32_t net_mgr  = base + 0x018020u;
    const uint32_t net_in   = base + 0x018100u;
    const uint32_t ins      = base + 0x019000u;
    const uint32_t ins_mc   = base + 0x01a000u;
    const uint32_t ins_xf   = base + 0x01b000u;
    const uint32_t ins_comp = base + 0x01c000u;
    const uint32_t ins_vt   = base + 0x01d000u;
    const uint32_t ins_3d0  = base + 0x01d400u;
    const uint32_t ins_shd  = base + 0x01d800u;

    q_st64(arena, 0x042d0df0u, net_sl);
    q_st64(arena, net_sl, net_mgr);
    q_st64(arena, net_mgr, net_in);
    q_st8(arena,  net_in + 0x476u, 1u); // single player
    q_stf32(arena, cam_obj + 0x44u, 100.0f);
    q_stf32(arena, cam_obj + 0x48u, 0.0f);
    q_stf32(arena, cam_obj + 0x4cu, 100.0f);

    q_st64(arena, ins + 0x60u, ins_mc);
    q_st64(arena, ins + 0x68u, ins_xf);
    q_st32(arena, ins + 0x150u, 1u);
    q_st32(arena, ins + 0x248u, 0u);
    q_st32(arena, ins + 0x2d0u, 0u);
    q_st8(arena,  ins + 0x2ecu, 0u);
    q_st8(arena,  ins + 0x2fcu, 0u);
    q_st32(arena, ins_mc + 0x8f8u, 0x600u); // on-screen

    q_st64(arena, ins_comp, ins_vt);
    q_st64(arena, ins_vt + 0x1f0u, 0x03883000ull);
    q_st64(arena, ins_vt + 0x1f8u, 0x03883000ull);
    q_st64(arena, ins_comp + 0x48u, ins);
    q_st64(arena, ins_comp + 0x300u, ins_xf);
    q_st64(arena, ins_comp + 0x3d0u, ins_3d0);
    q_st32(arena, ins_comp + 0x3e4u, 2u);   // init done
    q_st64(arena, ins_3d0 + 0x90u, ins_shd); // makes hle_game_01953bd0 return ins_shd != 0 -> calls 0x01155b60!
    // Mark flying/moving (speed != 0)
    q_stf32(arena, ins_xf + 0x290u, 1.5f);
    q_stf32(arena, ins_xf + 0x27cu, 0.0f);
    q_stf32(arena, ins_xf + 0x280u, 100.0f);

    // Close <= 22.0u (dist = 22.0u): ALWAYS runs 4/4 frames (30 Hz)!
    q_stf32(arena, ins_xf + 0x278u, 122.0f);
    s_cnt_01155b60 = 0u;
    for (uint32_t f = 0u; f < 4u; f++) {
        s_q16_frame = f;
        cpu.x[0] = ins_comp;
        hle_game_01885a70(&cpu);
    }
    if (s_cnt_01155b60 != 4u) return 718;

    // Distant on-screen > 22.0u (dist = 25.0u): exact 15 Hz (2/4 runs)!
    q_stf32(arena, ins_xf + 0x278u, 125.0f);
    s_cnt_01155b60 = 0u;
    for (uint32_t f = 0u; f < 4u; f++) {
        s_q16_frame = f;
        cpu.x[0] = ins_comp;
        hle_game_01885a70(&cpu);
    }
    if (s_cnt_01155b60 != 2u) return 719;

    // Strictly off-screen > 36.0u (dist = 40.0u, mc_flags = 0): exact 7.5 Hz (1/4 runs)!
    q_stf32(arena, ins_xf + 0x278u, 140.0f);
    q_st32(arena, ins_mc + 0x8f8u, 0u);
    s_cnt_01155b60 = 0u;
    for (uint32_t f = 0u; f < 4u; f++) {
        s_q16_frame = f;
        cpu.x[0] = ins_comp;
        hle_game_01885a70(&cpu);
    }
    if (s_cnt_01155b60 != 1u) return 720;

    // Shields (gov<3, ev==1, multiplayer, [x19+0x3e4]==1): ALWAYS 4/4 runs (30 Hz)!
    s_q16_gov = 2u;
    s_cnt_01155b60 = 0u;
    for (uint32_t f = 0u; f < 4u; f++) { s_q16_frame = f; cpu.x[0] = ins_comp; hle_game_01885a70(&cpu); }
    s_q16_gov = 3u;
    if (s_cnt_01155b60 != 4u) return 721;

    q_st8(arena, net_in + 0x476u, 2u);
    s_cnt_01155b60 = 0u;
    for (uint32_t f = 0u; f < 4u; f++) { s_q16_frame = f; cpu.x[0] = ins_comp; hle_game_01885a70(&cpu); }
    q_st8(arena, net_in + 0x476u, 1u);
    if (s_cnt_01155b60 != 4u) return 722;

    return 0;
}
"""


def test_wave_q16_nonstandalone(tmpdir: Path) -> int:
    wrap_c = tmpdir / "q16_t34_wrap.c"
    wrap_c.write_text(
        '#include "rt.h"\n'
        '#ifdef __APPLE__\n#undef ACNH_HOT\n#define ACNH_HOT\n#endif\n'
        f'#include "{ROOT / "runtime" / "hle" / "game_hot_hle_t34_p1_serial.c"}"\n'
        'uint8_t q16_t34_get_ff60_saw_active(void) { return s_t34_ff60_saw_active; }\n'
    )
    mock_c = tmpdir / "q16_t34_mock.c"
    mock_c.write_text(Q16_T34_NONSTANDALONE_TEST_C)
    lib_p = tmpdir / "libq16_t34_nonstandalone.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(wrap_c), str(mock_c), "-lm", "-o", str(lib_p),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    assert res.returncode == 0, f"Q16 T34 non-standalone compile failed:\n{res.stdout}\n{res.stderr}"
    qlib = ctypes.CDLL(str(lib_p))
    qlib.test_q16_t34_nonstandalone.argtypes = [ctypes.c_void_p]
    qlib.test_q16_t34_nonstandalone.restype  = ctypes.c_int
    arena = (ctypes.c_uint8 * 0x06600000)()
    rc = qlib.test_q16_t34_nonstandalone(ctypes.addressof(arena))
    assert rc == 0, f"Q16 T34 non-standalone test failed at check {rc}!"
    return 22


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert main_nso.exists(), f"main NSO not found: {main_nso}"

    with tempfile.TemporaryDirectory(prefix="t34_p1_serial_") as td:
        lib = compile_host_lib(Path(td))
        count = lib.test_t34_count()
        pcs = [lib.test_t34_pc(i) for i in range(count)]
        assert pcs == EXPECTED_PCS, f"Table mismatch:\n  got:      {[hex(p) for p in pcs]}\n  expected: {[hex(p) for p in EXPECTED_PCS]}"

        h = Harness(main_nso, lib)
        test_player_speed_and_pos(h)
        print(f"  [PASS] 0x01e6fbf0 + 0x01e6f860 + 0x01e66710 (27 cases, 0-ULP bit-exact)")
        before = h.passed
        test_proximity_timer(h)
        print(f"  [PASS] 0x020017d0 + 0x02001360 ({h.passed - before} cases, 0-ULP bit-exact)")
        before = h.passed
        test_011981a0(h)
        print(f"  [PASS] 0x011981a0 + 0x018d9070 ({h.passed - before} cases, 0-ULP bit-exact)")
        before = h.passed
        test_014933e0(h)
        print(f"  [PASS] 0x014933e0 FieldObjEntry::calcPhase1 ({h.passed - before} cases, 0-ULP bit-exact)")
        before = h.passed
        test_014931f0(h)
        print(f"  [PASS] 0x014931f0 FieldObjMgr::calcPhase1 ({h.passed - before} cases, 0-ULP bit-exact)")
        before = h.passed
        test_01dc63d0(h)
        print(f"  [PASS] 0x01dc63c0 + 0x01dc63d0 (+ 0x01dc68f4) ({h.passed - before} cases, 0-ULP bit-exact)")
        before = h.passed
        test_wave_g_fish_p1(h)
        print(f"  [PASS] Wave G Fish P1 COLD pack (7 PCs, {h.passed - before} cases, 0-ULP bit-exact)")
        before = h.passed
        test_wave_g_ftr_and_sm(h)
        print(f"  [PASS] Wave G FtrActor P1 + StateMachine pack (7 PCs, {h.passed - before} cases, 0-ULP bit-exact)")
        before = h.passed
        test_wave_g_sm_top(h)
        print(f"  [PASS] Wave G [p1-sm-top] COLD SM pack (7 PCs, {h.passed - before} cases, 0-ULP bit-exact)")
        before = h.passed
        test_wave_g_field_helpers(h)
        print(f"  [PASS] Wave G Field/Actor helpers pack (5 PCs, {h.passed - before} cases, 0-ULP bit-exact)")
        before = h.passed
        test_wave_g_p0_fastpath(h)
        print(f"  [PASS] Wave G P0 Fast-Path pack (5 PCs, {h.passed - before} cases, 0-ULP bit-exact)")
        before = h.passed
        test_wave_h_general_p1(h)
        print(f"  [PASS] Wave H General P1 COLD pack (7 PCs, {h.passed - before} cases, 0-ULP bit-exact)")
        before = h.passed
        test_wave_h_fish_p1(h)
        print(f"  [PASS] Wave H Fish P1 COLD callees pack (8 PCs, {h.passed - before} cases, 0-ULP bit-exact)")
        before = h.passed
        test_wave_h_insect_p1(h)
        print(f"  [PASS] Wave H Insect P1 COLD callees pack (7 PCs, {h.passed - before} cases, 0-ULP bit-exact)")
        before = h.passed
        test_wave_h_fieldobj_p1(h)
        print(f"  [PASS] Wave H FieldObjSubMgr P1 COLD callees pack (7 PCs, {h.passed - before} cases, 0-ULP bit-exact)")
        before = h.passed
        test_wave_i_a2_playersub_callees(h)
        print(f"  [PASS] Wave I A2 PlayerSub P1 callees pack (22 PCs, {h.passed - before} cases, 0-ULP bit-exact)")
        before = h.passed
        test_wave_j2a_phase0_pack(h)
        print(f"  [PASS] Wave J2-A Phase-0 pack (3 PCs, {h.passed - before} cases, 0-ULP bit-exact)")
        before = h.passed
        test_wave_l_task6b(h)
        print(f"  [PASS] Wave L Task 6b P0 + FieldObj/XLink pack (4 PCs, {h.passed - before} cases, 0-ULP bit-exact)")
        q16_n = test_wave_q16_nonstandalone(Path(td))
        print(f"  [PASS] Wave Q16 Non-Standalone T34 FieldObj/Insect suite ({q16_n} cases)")

        print(f"\nALL {h.passed + q16_n}/{h.passed + q16_n} Unicorn AArch64 differential + Q16 live tests PASSED "
              f"({count}/{count} PCs 0-ULP bit-exact)!")


if __name__ == "__main__":
    main()
