#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t24_p1_hot.c (13 functions):
    1.  0x0115f290: FieldCol::playerGroundSolve (3.3% island wait, 0x011549b0 callee)
    2.  0x029daa30: sead::GfxBuffer::copyStridedRows (0.6% cpuprof/pc)
    3.  0x02990780: sead::BufferedSafeString::assureTerm (1.0% cpuprof/pc, pure leaf)
    4.  0x01fe8ab0: BitFlag::testGlobal (0.5% cpuprof/pc, pure leaf)
    5.  0x0152b260: FieldPos::ctorDefault (0.5% cpuprof/pc, pure leaf)
    6.  0x01c1e2e0: NpcAct::calcPhase1 (direct callee of 0x01bec1f0 #2 [p1prof])
    7.  0x017bdaa0: ActorBase::calcFieldTouch (0.4% self, 0x017bde90 callee)
    8.  0x01c79240: Npc::calcSoundSensor (direct callee of 0x01bec1f0)
    9.  0x01be9480: Npc::calcTalkState (direct callee of 0x01bec1f0)
   10.  0x0101c360: Math::sinIdx (pure leaf, called by 0x0149a6e0)
   11.  0x0149a6e0: FieldObj::calcWindSway (0.4% self)
   12.  0x0148f1a0: FieldObj::calcPhase1Fade (0.11 ms/f top-16 [p1prof])
   13.  0x011a5770: PlantMgr::calcPhase1 (0.13 ms/f top-16 [p1prof])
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

const GameHotHleEntry *game_hot_hle_t24_p1_hot_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t24_count(void) {
    uint32_t n = 0;
    game_hot_hle_t24_p1_hot_entries(&n);
    return n;
}

uint32_t test_t24_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t24_p1_hot_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t24_p1_hot_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t24_p1_hot_test.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t24_p1_hot.c"),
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
    lib.test_t24_count.restype = ctypes.c_uint32
    lib.test_t24_pc.argtypes = [ctypes.c_uint32]
    lib.test_t24_pc.restype = ctypes.c_uint32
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


def u32(v: int) -> bytes:
    return struct.pack("<I", v & 0xFFFFFFFF)


def u64(v: int) -> bytes:
    return struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF)


def f32p(v: float) -> bytes:
    return struct.pack("<f", v)


class StubCtx:
    """Uniform view of guest registers + memory for both Unicorn and C callbacks."""
    def __init__(self, get_x, set_x, get_s, set_s, get_sp, rd, wr, log):
        self.get_x = get_x
        self.set_x = set_x
        self.get_s = get_s
        self.set_s = set_s
        self.get_sp = get_sp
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

    def run_both(
        self,
        pc: int,
        x_in: dict[int, int] = None,
        s_in: dict[int, float] = None,
        s_bits_in: dict[int, int] = None,
        mem_init: dict[int, bytes] = None,
        check_ranges: list[tuple[int, int]] = None,
        stubs: dict[int, callable] = None,
        check_x0: bool = False,
        check_s0: bool = False,
        label: str = "",
    ):
        x_in = x_in or {}
        s_in = s_in or {}
        s_bits_in = s_bits_in or {}
        mem_init = mem_init or {}
        check_ranges = check_ranges or []
        stubs = stubs or {}

        main_patches = []
        for addr, data in mem_init.items():
            if MAIN_BASE <= addr < MAIN_BASE + self.main_img_size:
                off = addr - MAIN_BASE
                main_patches.append((addr, bytes(self.main_img_clean[off:off + len(data)])))

        max_heap = HEAP_BASE + 0x20000
        for a, d in mem_init.items():
            if a >= HEAP_BASE:
                max_heap = max(max_heap, a + len(d))
        for a, sz in check_ranges:
            if a >= HEAP_BASE:
                max_heap = max(max_heap, a + sz)
        zero_len = min(HEAP_SIZE, ((max_heap - HEAP_BASE) + 0xFFF) & ~0xFFF)
        zero_buf = b"\x00" * zero_len

        sp_init = STACK_BASE + STACK_SIZE - 0x2000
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

        def uc_get_x(r):
            return self.mu.reg_read(UC_XREGS[r])

        def uc_set_x(r, v):
            self.mu.reg_write(UC_XREGS[r], v & 0xFFFFFFFFFFFFFFFF)

        def uc_get_s(r):
            return bits_f32(self.mu.reg_read(UC_QREGS[r]) & 0xFFFFFFFF)

        def uc_set_s(r, val):
            self.mu.reg_write(UC_QREGS[r], f32_bits(val))

        def uc_get_sp():
            return self.mu.reg_read(UC_ARM64_REG_SP)

        def uc_rd(a, sz):
            return bytes(self.mu.mem_read(a, sz))

        def uc_wr(a, b):
            self.mu.mem_write(a, b)

        uc_ctx = StubCtx(uc_get_x, uc_set_x, uc_get_s, uc_set_s, uc_get_sp, uc_rd, uc_wr, uc_log)

        hooks = []
        for s_addr, s_fn in stubs.items():
            def _make_hook(fn, sa):
                def _hook(uc, address, size, user_data):
                    fn(uc_ctx, sa)
                    lr = uc.reg_read(UC_ARM64_REG_X30)
                    uc.reg_write(UC_ARM64_REG_PC, lr)
                return _hook
            hooks.append(self.mu.hook_add(UC_HOOK_CODE, _make_hook(s_fn, s_addr), begin=s_addr, end=s_addr))

        for r in range(9):
            self.mu.reg_write(UC_XREGS[r], x_in.get(r, 0) & 0xFFFFFFFFFFFFFFFF)
        for r in range(4):
            if r in s_bits_in:
                self.mu.reg_write(UC_QREGS[r], s_bits_in[r] & 0xFFFFFFFF)
            else:
                self.mu.reg_write(UC_QREGS[r], f32_bits(s_in.get(r, 0.0)))
        for idx, reg in enumerate(UC_CALLEE_SAVED):
            self.mu.reg_write(reg, callee_x_sentinels[idx])
        for idx, reg in enumerate(UC_V_CALLEE):
            self.mu.reg_write(reg, callee_v_sentinels[idx])
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)

        try:
            self.mu.emu_start(pc, RET_LR, timeout=5_000_000, count=200_000)
        finally:
            for h in hooks:
                self.mu.hook_del(h)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_s0_bits = self.mu.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF
        uc_sp = self.mu.reg_read(UC_ARM64_REG_SP)
        uc_mem = [(a, sz, bytes(self.mu.mem_read(a, sz))) for a, sz in check_ranges]

        # Restore main patches in Unicorn
        for addr, orig in main_patches:
            self.mu.mem_write(addr, orig)

        # ---- 2. Host C HLE ----
        arena_ptr = ctypes.addressof(self.arena)
        ctypes.memset(arena_ptr + HEAP_BASE, 0, zero_len)
        ctypes.memset(arena_ptr + STACK_BASE, 0, STACK_SIZE)
        for addr, data in mem_init.items():
            ctypes.memmove(arena_ptr + addr, data, len(data))

        c_log = []
        cpu = Cpu()
        cpu.mem = arena_ptr
        cpu.sp = sp_init
        for r in range(9):
            cpu.x[r] = x_in.get(r, 0) & 0xFFFFFFFFFFFFFFFF
        for r in range(4):
            bits = s_bits_in[r] if r in s_bits_in else f32_bits(s_in.get(r, 0.0))
            b4 = struct.pack("<I", bits & 0xFFFFFFFF)
            for k in range(4):
                cpu.v[r].b[k] = b4[k]
        for idx in range(11):
            cpu.x[19 + idx] = callee_x_sentinels[idx]
        cpu.x[30] = RET_LR
        for idx in range(8):
            b16 = callee_v_sentinels[idx].to_bytes(16, "little")
            for k in range(16):
                cpu.v[8 + idx].b[k] = b16[k]

        def c_callback(cp, target):
            c_ref = cp.contents
            fn = stubs.get(target)
            if fn is None:
                raise RuntimeError(f"Unstubbed C guest_call to 0x{target:08x} in {label}")

            def c_get_x(r):
                return int(c_ref.x[r])

            def c_set_x(r, v):
                c_ref.x[r] = v & 0xFFFFFFFFFFFFFFFF

            def c_get_s(r):
                b = bytes(c_ref.v[r].b[k] for k in range(4))
                return struct.unpack("<f", b)[0]

            def c_set_s(r, val):
                b = struct.pack("<f", val)
                for k in range(4):
                    c_ref.v[r].b[k] = b[k]
                for k in range(4, 16):
                    c_ref.v[r].b[k] = 0

            def c_get_sp():
                return int(c_ref.sp)

            def c_rd(a, sz):
                return ctypes.string_at(arena_ptr + a, sz)

            def c_wr(a, b):
                ctypes.memmove(arena_ptr + a, b, len(b))

            fn(StubCtx(c_get_x, c_set_x, c_get_s, c_set_s, c_get_sp, c_rd, c_wr, c_log), target)

        self._cb_ref = GUEST_CALL_CB(c_callback)
        self.lib.test_set_guest_callback(self._cb_ref)

        try:
            ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
            assert ok == 1, f"test_invoke failed for 0x{pc:08x}"
            c_mem = [(a, sz, ctypes.string_at(arena_ptr + a, sz)) for a, sz in check_ranges]
        finally:
            for addr, orig in main_patches:
                ctypes.memmove(arena_ptr + addr, orig, len(orig))

        # ---- 3. Verify 0-ULP bit-exact identity ----
        assert uc_sp == sp_init, f"[{label}] UC SP drift: 0x{uc_sp:x} != 0x{sp_init:x}"
        assert cpu.sp == sp_init, f"[{label}] C SP drift: 0x{cpu.sp:x} != 0x{sp_init:x}"
        for idx in range(11):
            assert cpu.x[19 + idx] == callee_x_sentinels[idx], (
                f"[{label}] C clobbered x{19+idx}: 0x{cpu.x[19+idx]:x}"
            )
        assert cpu.x[30] == RET_LR, f"[{label}] C clobbered x30: 0x{cpu.x[30]:x}"
        for idx in range(8):
            got = int.from_bytes(bytes(cpu.v[8 + idx].b[k] for k in range(16)), "little")
            assert got == callee_v_sentinels[idx], f"[{label}] C clobbered v{8+idx}"

        if check_x0:
            assert cpu.x[0] == uc_x0, f"[{label}] x0 mismatch: C=0x{cpu.x[0]:x} UC=0x{uc_x0:x}"
        if check_s0:
            c_s0_bits = struct.unpack("<I", bytes(cpu.v[0].b[k] for k in range(4)))[0]
            assert c_s0_bits == uc_s0_bits, (
                f"[{label}] s0 mismatch: C=0x{c_s0_bits:08x} ({bits_f32(c_s0_bits)!r}) "
                f"UC=0x{uc_s0_bits:08x} ({bits_f32(uc_s0_bits)!r})"
            )

        assert c_log == uc_log, f"[{label}] call log mismatch:\n  C ={c_log}\n  UC={uc_log}"

        for (a, sz, u_bytes), (_, _, c_bytes) in zip(uc_mem, c_mem):
            if c_bytes != u_bytes:
                for off in range(sz):
                    if c_bytes[off] != u_bytes[off]:
                        raise AssertionError(
                            f"[{label}] mem mismatch at 0x{a+off:08x} (off +0x{off:x}): "
                            f"C=0x{c_bytes[off]:02x} UC=0x{u_bytes[off]:02x}"
                        )
        self.passed += 1


# ============================================================================
# Per-function differential test suites
# ============================================================================

def test_0115f290(h: Harness, rng: random.Random):
    """1. 0x0115f290: FieldCol::playerGroundSolve"""
    mgr = HEAP_BASE + 0x1000
    ctx = HEAP_BASE + 0x2000  # size ~0x5000

    # Edge cases + randomized cases
    cases = [
        # (vx, vz, count, f0, f2, h1, h2, lim, mutate_count_on_loop)
        (0.0, 0.0, 0, 0, 0, 1.5, 2.5, 1.0, False),
        (1e-8, 0.0, 3, 1, 1, 5.0, 0.5, 2.0, False),
        (3.0, 4.0, 1, 0, 0, -1.0, 3.0, 0.0, False),
        (3.0, 4.0, 5, 0, 0, 10.0, 2.0, 5.0, False),
        (-3.0, 4.0, 4, 1, 0, float("nan"), 1.0, 0.0, False),
        (float("nan"), 1.0, 3, 0, 1, 2.0, 4.0, 3.0, False),
        (1.0, 2.0, 68, 1, 1, 2.0, 3.0, 1.5, False),  # tests idx >= 0x40 clamping!
        (1.0, 2.0, 4, 0, 0, 3.0, 1.0, 2.0, True),    # mutates count during 0x115eb20!
        (0.0, 0.0, -2147483648, 0, 0, 1.0, 1.0, 0.0, False),  # INT32_MIN!
    ]
    for _ in range(25):
        vx = rng.uniform(-20.0, 20.0)
        vz = rng.uniform(-20.0, 20.0)
        cnt = rng.choice([0, 1, 2, 3, 6, 10, 66])
        cases.append((
            vx, vz, cnt, rng.randint(0, 1), rng.randint(0, 1),
            rng.uniform(-50.0, 50.0), rng.uniform(-50.0, 50.0),
            rng.uniform(-50.0, 50.0), rng.choice([False, True]),
        ))

    for ci, (vx, vz, cnt, f0, f2, h1, h2, lim, mut_cnt) in enumerate(cases):
        buf = bytearray(0x5000)
        struct.pack_into("<fff", buf, 0x08, rng.uniform(-100, 100), rng.uniform(-100, 100), rng.uniform(-100, 100))
        struct.pack_into("<f", buf, 0xc0, rng.uniform(-5, 5))
        struct.pack_into("<ff", buf, 0xc8, rng.uniform(-5, 5), rng.uniform(-5, 5))
        struct.pack_into("<f", buf, 0xd4, rng.uniform(-5, 5))
        struct.pack_into("<f", buf, 0xd8, vx)
        struct.pack_into("<f", buf, 0xe0, vz)
        struct.pack_into("<i", buf, 0xe4, cnt)
        buf[0x4c98] = f0
        buf[0x4c9a] = f2
        struct.pack_into("<f", buf, 0x4c98 + 0x24, lim)
        for k in range(64):
            buf[0xe8 + k * 0x90 + 0x54] = rng.choice([0x00, 0x08, 0x10, 0x18, 0x24])

        h_seq = [h1, h2]
        h_idx = [0]

        def s_115e120(s: StubCtx, a):
            s.log.append(("115e120", s.get_x(0), s.get_x(1)))

        def s_320e570(s: StubCtx, a):
            val = s.get_s(0)
            s.log.append(("320e570", f32_bits(val)))
            s.set_s(0, 2.0)

        def s_115e200(s: StubCtx, a):
            p = s.get_x(2)
            v2 = struct.unpack("<II", s.rd(p, 8))
            s.log.append(("115e200", s.get_x(0), s.get_x(1), v2, s.get_x(3) & 0xFFFFFFFF, s.get_x(4) & 0xFFFFFFFF))

        def s_115eb20(s: StubCtx, a):
            cptr = s.get_x(1)
            mode = s.get_x(2) & 0xFFFFFFFF
            idx = s.get_x(3) & 0xFFFFFFFF
            s.log.append(("115eb20", cptr, mode, idx))
            # Mutate [cptr+8] and [cptr+0x10] slightly
            ox, oz = struct.unpack("<ff", s.rd(cptr + 8, 4) + s.rd(cptr + 0x10, 4))
            s.wr(cptr + 8, f32p(ox + 0.125))
            s.wr(cptr + 0x10, f32p(oz - 0.25))
            if mut_cnt and mode == 0 and idx == 1:
                s.wr(cptr + 0xe4, u32(2))

        def s_118b470(s: StubCtx, a):
            p = s.get_x(0)
            xyz = struct.unpack("<III", s.rd(p, 12))
            s.log.append(("118b470", p, s.get_x(1), xyz))
            val = h_seq[h_idx[0] % 2]
            h_idx[0] += 1
            s.set_s(0, val)

        stubs = {
            0x0115e120: s_115e120,
            0x0320e570: s_320e570,
            0x0115e200: s_115e200,
            0x0115eb20: s_115eb20,
            0x0118b470: s_118b470,
        }
        h.run_both(
            0x0115f290,
            x_in={0: mgr, 1: ctx},
            mem_init={ctx: bytes(buf)},
            check_ranges=[(ctx, 0x200), (ctx + 0x4c90, 0x40)],
            stubs=stubs,
            label=f"0115f290#{ci}",
        )


def test_029daa30(h: Harness, rng: random.Random):
    """2. 0x029daa30: sead::GfxBuffer::copyStridedRows"""
    self_ptr = HEAP_BASE + 0x1000
    vtbl = HEAP_BASE + 0x1100
    holder = HEAP_BASE + 0x1200
    descs = HEAP_BASE + 0x1300
    dst_buf = HEAP_BASE + 0x4000
    src_buf = HEAP_BASE + 0x8000
    fn_stride = STUB_BASE + 0x100

    # Valid types in 0x03a57180: 0..18 -> word counts 1,1,1,1,2,3,4,4,4,8,8,8,12,12,12,16,16,16,1
    for ci in range(30):
        field_idx = rng.randint(0, 7)
        typ = rng.choice([0, 4, 5, 6, 9, 12, 15, 18])
        field_off = rng.choice([0, 4, 16, 32, 64])
        stride_words = rng.choice([16, 20, 24, 32, 48])
        start_row = rng.randint(0, 4)
        row_cnt = rng.choice([-2, 0, 1, 2, 5, 11])
        overlap = (ci >= 26 and row_cnt >= 1)

        desc_bytes = bytearray(12 * 10)
        struct.pack_into("<H", desc_bytes, field_idx * 12 + 4, field_off)
        desc_bytes[field_idx * 12 + 8] = typ

        src_data = bytes(rng.getrandbits(8) for _ in range(0x1000))
        dst_init = bytes(rng.getrandbits(8) for _ in range(0x2000))
        actual_src = (dst_buf + field_off + start_row * stride_words * 4 - 8) if overlap else src_buf

        def s_stride(s: StubCtx, a, sw=stride_words):
            s.log.append(("vt18", s.get_x(0), s.get_x(1) & 0xFFFFFFFF))
            s.set_x(0, sw | 0xAB00)

        mem = {
            self_ptr: u64(vtbl) + u64(holder),
            vtbl + 0x18: u64(fn_stride),
            holder: u64(descs),
            descs: bytes(desc_bytes),
            dst_buf: dst_init,
            src_buf: src_data,
        }
        h.run_both(
            0x029daa30,
            x_in={0: self_ptr, 1: dst_buf, 2: field_idx, 3: actual_src, 4: start_row, 5: row_cnt & 0xFFFFFFFF},
            mem_init=mem,
            check_ranges=[(dst_buf, 0x2000)],
            stubs={fn_stride: s_stride},
            label=f"029daa30#{ci}",
        )


def test_0298b400(h: Harness, rng: random.Random):
    """3. 0x0298b400: sead::Mathf::lutIdx (pure leaf)"""
    tbl = HEAP_BASE + 0x4000
    tbl_data = bytearray(8 * 512)
    for i in range(512):
        struct.pack_into("<If", tbl_data, i * 8, rng.getrandbits(32), rng.uniform(-1e6, 1e6))

    test_vals = [0.0, -0.0, 0.001, 0.5, 0.9999, 1.0, 1.99, 2.5, 3.9921875, float("nan")]
    test_vals += [rng.uniform(0.0, 3.99) for _ in range(30)]
    for ci, v in enumerate(test_vals):
        h.run_both(
            0x0298b400,
            s_in={0: v},
            mem_init={0x04319678: u64(tbl), tbl: bytes(tbl_data)},
            check_x0=True,
            label=f"0298b400#{ci}",
        )


def test_02990780(h: Harness, rng: random.Random):
    """4. 0x02990780: sead::BufferedSafeString::assureTerm (pure leaf)"""
    obj = HEAP_BASE + 0x1000
    buf = HEAP_BASE + 0x2000
    for ci, cap in enumerate([1, 2, 16, 64, 256, 1024]):
        init = bytes([0x5A] * (cap + 8))
        h.run_both(
            0x02990780,
            x_in={0: obj},
            mem_init={obj: u64(0) + u64(buf) + u32(cap), buf: init},
            check_ranges=[(buf, cap + 8)],
            label=f"02990780#{ci}",
        )


def test_01fe8ab0(h: Harness, rng: random.Random):
    """5. 0x01fe8ab0: BitFlag::testGlobal (pure leaf)"""
    slot_va = HEAP_BASE + 0x1000
    tbl_va = HEAP_BASE + 0x2000
    arg_va = HEAP_BASE + 0x1100
    tbl_data = bytes(rng.getrandbits(8) for _ in range(0x400))

    cases = [
        (-1, 0), (-1, 5), (0, 0), (0, 0x18), (0, 0x19), (0, 0xffffffff),
        (5, 12), (0xb3, 7), (0xb4, 7), (0x100, 3), (-2, 4),
    ]
    for _ in range(20):
        cases.append((rng.randint(-3, 200), rng.randint(0, 30)))
    for ci, (slot, bit) in enumerate(cases):
        h.run_both(
            0x01fe8ab0,
            x_in={0: arg_va},
            mem_init={
                0x042d7b20: u64(slot_va),
                0x042ffd10: u64(tbl_va),
                slot_va: struct.pack("<h", slot),
                arg_va: u32(bit),
                tbl_va: tbl_data,
            },
            check_x0=True,
            label=f"01fe8ab0#{ci}",
        )


def test_0152b260(h: Harness, rng: random.Random):
    """6. 0x0152b260: FieldPos::ctorDefault (pure leaf)"""
    dst = HEAP_BASE + 0x1000
    for ci in range(8):
        vt_sym = 0x04100000 + ci * 0x100
        h.run_both(
            0x0152b260,
            x_in={0: dst},
            mem_init={0x042e4368: u64(vt_sym), dst: b"\xFF" * 16},
            check_ranges=[(dst, 16)],
            label=f"0152b260#{ci}",
        )


def test_01c1e2e0(h: Harness, rng: random.Random):
    """7. 0x01c1e2e0: NpcAct::calcPhase1"""
    self_va = HEAP_BASE + 0x10000  # size ~0xb000
    owner_va = HEAP_BASE + 0x2000
    sub_va = HEAP_BASE + 0x3000
    self_vt = HEAP_BASE + 0x4000
    owner_vt = HEAP_BASE + 0x4400
    sub_vt = HEAP_BASE + 0x4800
    g_d60 = HEAP_BASE + 0x5000
    g_7a8 = HEAP_BASE + 0x5100
    fn_170 = STUB_BASE + 0x200
    fn_68 = STUB_BASE + 0x210
    fn_sub10 = STUB_BASE + 0x220
    fn_sub0 = STUB_BASE + 0x230
    fn_250 = STUB_BASE + 0x240
    fn_88 = STUB_BASE + 0x250

    for ci in range(30):
        w20_ret = 0 if ci in (0, 1) else 1
        w21_bits = rng.choice([0, 8, 0x10])
        timer = rng.choice([-5, 0, 1, 10, -2147483648, 2147483647])
        state = rng.choice([0, 2, 3, 5, 7, 8, 9])
        b_33da = rng.choice([0, 0x20])
        b_33d9 = rng.choice([0, 0x08])
        sub10_ret = rng.randint(0, 1)
        sub0_ret = rng.randint(0, 1)
        d1cb80_ret = rng.choice([0, HEAP_BASE + 0x6000])
        d1f870_ret = rng.randint(0, 1)
        bfcd0_ret = rng.randint(0, 1)
        f64 = (rng.choice([0, 1]) << 0x2c) | (rng.choice([0, 1]) << 0x29) | rng.getrandbits(16)
        c774a0_ret = rng.randint(0, 1)
        g_byte = rng.choice([0, 1, 5, 7, 8, 0xfe, 0xff])

        self_buf = bytearray(0xb000)
        struct.pack_into("<Q", self_buf, 0x00, self_vt)
        struct.pack_into("<Q", self_buf, 0x08, owner_va)
        struct.pack_into("<Q", self_buf, 0x18, sub_va)
        struct.pack_into("<Q", self_buf, 0x7ea0, sub_vt)
        struct.pack_into("<Q", self_buf, 0xab40, rng.getrandbits(64))
        struct.pack_into("<I", self_buf, 0x7768, state)
        struct.pack_into("<i", self_buf, 0x7768 + 0x3480, timer)
        struct.pack_into("<Q", self_buf, 0x7768 + 0x33d8, f64)
        self_buf[0x7768 + 0x33da] = b_33da
        self_buf[0x7768 + 0x33d9] = b_33d9
        struct.pack_into("<I", self_buf, 0x7768 + 0x3544, rng.choice([0, 1, 7]))

        owner_buf = bytearray(0x600)
        struct.pack_into("<Q", owner_buf, 0x00, owner_vt)
        struct.pack_into("<I", owner_buf, 0x448, 0x12345)
        struct.pack_into("<I", owner_buf, 0x5ac, w21_bits)

        def make_log_ret(name, ret_val=None, n_args=1):
            def _fn(s: StubCtx, a):
                args = tuple(s.get_x(i) for i in range(n_args))
                s.log.append((name, args))
                if ret_val is not None:
                    s.set_x(0, ret_val)
            return _fn

        stubs = {
            fn_170: make_log_ret("fn_170", w20_ret, 1),
            fn_68: make_log_ret("fn_68", None, 1),
            fn_sub10: make_log_ret("fn_sub10", sub10_ret, 1),
            fn_sub0: make_log_ret("fn_sub0", sub0_ret, 2),
            fn_250: make_log_ret("fn_250", None, 1),
            fn_88: make_log_ret("fn_88", None, 1),
            0x01c8ef90: make_log_ret("1c8ef90", None, 1),
            0x01c1e560: make_log_ret("1c1e560", None, 1),
            0x01c1e670: make_log_ret("1c1e670", None, 1),
            0x011ef650: make_log_ret("11ef650", None, 2),
            0x01d1cb80: make_log_ret("1d1cb80", d1cb80_ret, 2),
            0x01d1f870: make_log_ret("1d1f870", d1f870_ret, 1),
            0x01c1c380: make_log_ret("1c1c380", None, 1),
            0x01d1f880: make_log_ret("1d1f880", None, 1),
            0x01c1ef60: make_log_ret("1c1ef60", None, 6),
            0x017bfcd0: make_log_ret("17bfcd0", bfcd0_ret, 0),
            0x01d49cc0: make_log_ret("1d49cc0", None, 1),
            0x01ceb1f0: make_log_ret("1ceb1f0", None, 1),
            0x01c774a0: make_log_ret("1c774a0", c774a0_ret, 1),
            0x02f06900: make_log_ret("2f06900", None, 1),
            0x01c1e010: make_log_ret("1c1e010", None, 1),
        }
        mem = {
            self_va: bytes(self_buf),
            owner_va: bytes(owner_buf),
            owner_vt + 0x170: u64(fn_170),
            self_vt + 0x68: u64(fn_68),
            self_vt + 0x88: u64(fn_88),
            self_vt + 0x250: u64(fn_250),
            sub_vt + 0x00: u64(fn_sub0),
            sub_vt + 0x10: u64(fn_sub10),
            0x042d1d60: u64(g_d60),
            0x042d07a8: u64(g_7a8),
            g_d60: bytes([g_byte]),
        }
        h.run_both(
            0x01c1e2e0,
            x_in={0: self_va},
            mem_init=mem,
            check_ranges=[
                (self_va + 0x7760, 0x600),
                (self_va + 0xab30, 0x200),
            ],
            stubs=stubs,
            label=f"01c1e2e0#{ci}",
        )


def test_017bdaa0(h: Harness, rng: random.Random):
    """8. 0x017bdaa0: ActorBase::calcFieldTouch"""
    self_va = HEAP_BASE + 0x1000
    self_vt = HEAP_BASE + 0x1400
    x22_va = HEAP_BASE + 0x2000
    x21_va = HEAP_BASE + 0x3000
    x21_vt = HEAP_BASE + 0x3400
    cfg_va = HEAP_BASE + 0x4000
    cfg_vt1 = HEAP_BASE + 0x4800
    cfg_vt2 = HEAP_BASE + 0x4c00
    rad_va = HEAP_BASE + 0x5000
    val_va = HEAP_BASE + 0x5010
    fn_f0_a = STUB_BASE + 0x300
    fn_f0_b = STUB_BASE + 0x310
    fn_f8 = STUB_BASE + 0x320
    fn_180 = STUB_BASE + 0x330
    fn_170 = STUB_BASE + 0x340

    for ci in range(24):
        use_singleton = (ci % 3 == 0)
        guard_init = 0 if (ci == 0 or ci == 3) else 1
        cxa_ret = 1 if ci == 0 else 0
        f8_ret = 0 if ci in (1, 2) else 1
        f180_ret = rng.randint(0, 1)
        f170_ret = rng.randint(0, 1)
        w19_in = rng.choice([0, 1, 2, 3])
        rad = rng.uniform(0.0, 20.0)
        v_s0 = rng.choice([-5.0, -0.0, 0.0, 5.0, float("nan"), rng.uniform(-100, 100)])
        spd = rng.uniform(-1.0, 2.0)

        x22_buf = bytearray(0x300)
        struct.pack_into("<fff", x22_buf, 0x278, rng.uniform(-50, 50), rng.uniform(-50, 50), rng.uniform(-50, 50))
        struct.pack_into("<f", x22_buf, 0x2dc, spd)

        def s_1e6fb50(s: StubCtx, a):
            s.log.append(("1e6fb50",))
            s.set_x(0, cfg_va)

        def s_f0_a(s: StubCtx, a):
            s.log.append(("f0_a", s.get_x(0)))
            s.set_x(0, rad_va)

        def s_f0_b(s: StubCtx, a):
            s.log.append(("f0_b", s.get_x(0)))
            s.set_x(0, val_va)

        def s_f8(s: StubCtx, a):
            s.log.append(("f8", s.get_x(0)))
            s.set_x(0, f8_ret)

        def s_152b280(s: StubCtx, a):
            dst = s.get_x(0)
            src = s.get_x(1)
            vec = struct.unpack("<III", s.rd(src, 12))
            s.log.append(("152b280", vec))
            s.wr(dst, struct.pack("<III", *vec))

        def s_152bc00(s: StubCtx, a):
            b = s.get_x(0)
            p1 = s.rd(s.get_x(1), 12)
            p2 = s.rd(s.get_x(2), 12)
            s.log.append(("152bc00", p1, p2))
            s.wr(b, p1 + p2)

        def s_box_op(name):
            def _fn(s: StubCtx, a):
                s.log.append((name, s.rd(s.get_x(0), 24)))
                s.set_x(0, 0x7777)
            return _fn

        def s_17bdd80(s: StubCtx, a):
            s.log.append(("17bdd80", s.get_x(0), s.get_x(1), s.get_x(2) & 0xFFFFFFFF))

        def s_180(s: StubCtx, a):
            s.log.append(("180", s.get_x(0), s.get_x(1) & 0xFFFFFFFF))
            s.set_x(0, f180_ret)

        def s_170(s: StubCtx, a):
            s.log.append(("170", s.get_x(0)))
            s.set_x(0, f170_ret)

        def s_cxa_acq(s: StubCtx, a):
            s.log.append(("cxa_acq", s.get_x(0)))
            s.set_x(0, cxa_ret)

        def s_17cd010(s: StubCtx, a):
            s.log.append(("17cd010", s.get_x(0)))
            s.wr(0x0449e370, u64(x21_vt))

        def s_10001c0(s: StubCtx, a):
            s.log.append(("10001c0", s.get_x(0), s.get_x(1), s.get_x(2)))

        def s_cxa_rel(s: StubCtx, a):
            s.log.append(("cxa_rel", s.get_x(0)))
            s.wr(s.get_x(0), b"\x01")

        stubs = {
            0x01e6fb50: s_1e6fb50,
            fn_f0_a: s_f0_a,
            fn_f0_b: s_f0_b,
            fn_f8: s_f8,
            0x0152b280: s_152b280,
            0x0152bc00: s_152bc00,
            0x017f1490: s_box_op("17f1490"),
            0x017f14b0: s_box_op("17f14b0"),
            0x017f14f0: s_box_op("17f14f0"),
            0x0152c0e0: s_box_op("152c0e0"),
            0x017bdd80: s_17bdd80,
            fn_180: s_180,
            fn_170: s_170,
            0x0320e3e0: s_cxa_acq,
            0x017cd010: s_17cd010,
            0x010001c0: s_10001c0,
            0x0320e3f0: s_cxa_rel,
        }
        mem = {
            self_va: u64(self_vt) + b"\x00" * 0x58 + u64(0 if use_singleton else x21_va) + u64(x22_va),
            self_vt + 0x170: u64(fn_170),
            self_vt + 0x180: u64(fn_180),
            x22_va: bytes(x22_buf),
            x21_va: u64(x21_vt),
            0x0449e370: u64(x21_vt),
            0x044a2cb0: bytes([guard_init]),
            0x042e8d28: u64(0x12345678),
            x21_vt + 0xf8: u64(fn_f8),
            cfg_va + 0x2a0: u64(cfg_vt1),
            cfg_va + 0x750: u64(cfg_vt2),
            cfg_vt1 + 0xf0: u64(fn_f0_a),
            cfg_vt2 + 0xf0: u64(fn_f0_b),
            rad_va: f32p(rad),
            val_va: f32p(v_s0),
        }
        h.run_both(
            0x017bdaa0,
            x_in={0: self_va, 1: w19_in},
            mem_init=mem,
            check_ranges=[(0x044a2cb0, 1)],
            stubs=stubs,
            label=f"017bdaa0#{ci}",
        )


def test_01c79240(h: Harness, rng: random.Random):
    """9. 0x01c79240: Npc::calcSoundSensor"""
    self_va = HEAP_BASE + 0x1000
    item_va = HEAP_BASE + 0x2000

    for ci in range(20):
        flag50 = 0 if ci < 3 else 1
        n_iters = 0 if ci == 3 else rng.randint(1, 5)
        vals = [rng.choice([0.0, -1.0, float("nan"), rng.uniform(-5.0, 10.0)]) for _ in range(max(1, n_iters))]

        self_buf = bytearray(0x200)
        struct.pack_into("<I", self_buf, 0x50, flag50)
        struct.pack_into("<f", self_buf, 0x148, rng.uniform(-5.0, 5.0))
        struct.pack_into("<H", self_buf, 0x14e, 0x1234)

        def s_begin(s: StubCtx, a):
            dst = s.get_x(8)
            s.log.append(("1e66a20",))
            s.wr(dst, struct.pack("<IIB", 0, 0x11223344, 0x77))

        def s_end(s: StubCtx, a, lim=n_iters):
            dst = s.get_x(8)
            s.log.append(("1e66a40",))
            s.wr(dst, struct.pack("<IIB", lim, 0, 0))

        def s_copy(s: StubCtx, a):
            dst, src = s.get_x(0), s.get_x(1)
            s.wr(dst, s.rd(src, 4))
            s.log.append(("1da3fc0", struct.unpack("<I", s.rd(src, 4))[0]))

        def s_ne(s: StubCtx, a):
            cur = struct.unpack("<I", s.rd(s.get_x(0), 4))[0]
            end = struct.unpack("<I", s.rd(s.get_x(1), 4))[0]
            s.log.append(("1e66950", cur, end))
            s.set_x(0, 1 if cur < end else 0)

        def s_inc(s: StubCtx, a):
            p = s.get_x(0)
            cur = struct.unpack("<I", s.rd(p, 4))[0]
            s.wr(p, u32(cur + 1))
            s.log.append(("1e66810", cur + 1))

        def s_deref(s: StubCtx, a):
            cur = struct.unpack("<I", s.rd(s.get_x(0), 4))[0]
            s.wr(item_va, u32(0x100 + cur))
            s.log.append(("1e669b0", cur))
            s.set_x(0, item_va)

        def s_eval(s: StubCtx, a, vs=vals):
            idx = struct.unpack("<I", s.rd(s.get_x(1), 4))[0] - 0x100
            v = vs[idx % len(vs)]
            s.log.append(("1c79090", s.get_x(0), idx))
            s.set_s(0, v)

        def s_2f06900(s: StubCtx, a):
            s.log.append(("2f06900", s.get_x(0)))

        stubs = {
            0x01e66a20: s_begin,
            0x01e66a40: s_end,
            0x01da3fc0: s_copy,
            0x01e66950: s_ne,
            0x01e66810: s_inc,
            0x01e669b0: s_deref,
            0x01c79090: s_eval,
            0x02f06900: s_2f06900,
        }
        h.run_both(
            0x01c79240,
            x_in={0: self_va},
            mem_init={self_va: bytes(self_buf)},
            check_ranges=[(self_va, 0x200)],
            stubs=stubs,
            label=f"01c79240#{ci}",
        )


def test_01be9480(h: Harness, rng: random.Random):
    """10. 0x01be9480: Npc::calcTalkState"""
    self_va = HEAP_BASE + 0x1000
    x20_va = HEAP_BASE + 0x2000
    sub_va = HEAP_BASE + 0x3000
    g_e50 = HEAP_BASE + 0x4000
    g_df0 = HEAP_BASE + 0x4100

    for ci in range(32):
        null_x20 = (ci == 0)
        b7 = rng.choice([0x00, 0x10, 0x20, 0x30, 0x7f, 0xbf, 0xf5, 0xff])
        b8 = rng.choice([0x00, 0x3f, 0x7f, 0xab, 0xff])
        b11 = rng.getrandbits(8)
        r_bc8790 = rng.randint(0, 1)
        r_bc7ee0 = rng.randint(0, 1)
        r_c774a0 = rng.randint(0, 1)
        b_5ad = rng.choice([0, 0x20, 0xff])

        self_buf = bytearray(0x600)
        struct.pack_into("<Q", self_buf, 0x5a0, 0 if null_x20 else x20_va)
        struct.pack_into("<I", self_buf, 0x5a8, 0x42 + ci)
        struct.pack_into("<Q", self_buf, 0x2f8, sub_va)
        struct.pack_into("<I", self_buf, 0x5ac, (b_5ad << 8) | 0x3fff)
        struct.pack_into("<Q", self_buf, 0x5e8, 0xdeadbeef0000 + ci)
        self_buf[0x286] = rng.getrandbits(8)

        x20_buf = bytearray(0x20)
        x20_buf[7] = b7
        x20_buf[8] = b8
        x20_buf[11] = b11

        def mk(name, ret=None, n=1):
            def _fn(s: StubCtx, a):
                s.log.append((name, tuple(s.get_x(i) for i in range(n))))
                if ret is not None:
                    s.set_x(0, ret)
            return _fn

        stubs = {
            0x01cc1ed0: mk("1cc1ed0", None, 3),
            0x01bc8790: mk("1bc8790", r_bc8790, 1),
            0x01be7c20: mk("1be7c20", None, 1),
            0x01bc7ee0: mk("1bc7ee0", r_bc7ee0, 1),
            0x01c774a0: mk("1c774a0", r_c774a0, 1),
            0x011efd60: mk("11efd60", None, 2),
        }
        mem = {
            self_va: bytes(self_buf),
            x20_va: bytes(x20_buf),
            0x042d3e50: u64(g_e50),
            0x042d0df0: u64(g_df0),
            g_e50: u64(0x11112222),
            g_df0: u64(0x33334444),
        }
        h.run_both(
            0x01be9480,
            x_in={0: self_va},
            mem_init=mem,
            check_ranges=[(self_va, 0x600), (x20_va, 0x20)],
            stubs=stubs,
            label=f"01be9480#{ci}",
        )


def test_017c24a0(h: Harness, rng: random.Random):
    """11. 0x017c24a0: Actor::checkFieldDist"""
    pos_va = HEAP_BASE + 0x1000
    cases = [
        # (w1, f59_ret, s9, s8, px, pz, sqrt_fb)
        (0, 0, 0.0, 0.0, 0.0, 0.0, 1.0),
        (1, 1, 100.0, 100.0, 0.0, 0.0, 1.0),
        (0, 1, 3.0, 4.0, 0.0, 0.0, 1.0),          # dist == 5.0 exactly
        (0, 1, 3.0, 4.0001, 0.0, 0.0, 1.0),       # dist > 5.0
        (0, 1, float("nan"), 0.0, 0.0, 0.0, 4.9), # NaN -> fallback <= 5.0
        (0, 1, float("nan"), 0.0, 0.0, 0.0, 5.1), # NaN -> fallback > 5.0
        (0, 1, float("nan"), 0.0, 0.0, 0.0, float("nan")),
    ]
    for _ in range(20):
        cases.append((
            rng.randint(0, 1), rng.randint(0, 1),
            rng.uniform(-10, 10), rng.uniform(-10, 10),
            rng.uniform(-10, 10), rng.uniform(-10, 10),
            rng.uniform(0, 10),
        ))

    for ci, (w1, f59_ret, s9, s8, px, pz, fb) in enumerate(cases):
        def s_17bd740(s: StubCtx, a):
            s.log.append(("17bd740", s.get_x(0)))
            s.set_s(0, s9)
            s.set_s(1, 1.25)
            s.set_s(2, s8)

        def s_152b280(s: StubCtx, a):
            s.wr(s.get_x(0), u64(0x1111) + u64(0x2222))
            s.log.append(("152b280", s.get_x(1)))

        def s_1a13760(s: StubCtx, a):
            s.wr(s.get_x(0), u64(0x5555))
            s.log.append(("1a13760",))

        def s_1a14d00(s: StubCtx, a):
            s.log.append(("1a14d00", s.get_x(1), s.rd(s.get_x(2), 16), s.rd(s.get_x(3), 16)))
            s.set_x(0, 0x8888)

        def s_1a13820(s: StubCtx, a):
            s.log.append(("1a13820",))

        def s_1f59280(s: StubCtx, a):
            s.log.append(("1f59280", s.get_x(0)))
            s.set_x(0, f59_ret)

        def s_320e570(s: StubCtx, a):
            s.log.append(("320e570", f32_bits(s.get_s(0))))
            s.set_s(0, fb)

        stubs = {
            0x017bd740: s_17bd740,
            0x0152b280: s_152b280,
            0x01a13760: s_1a13760,
            0x01a14d00: s_1a14d00,
            0x01a13820: s_1a13820,
            0x01f59280: s_1f59280,
            0x0320e570: s_320e570,
        }
        h.run_both(
            0x017c24a0,
            x_in={0: pos_va, 1: w1},
            mem_init={
                pos_va: struct.pack("<fff", px, 0.0, pz),
                0x042e4368: u64(0x04123400),
            },
            stubs=stubs,
            check_x0=True,
            label=f"017c24a0#{ci}",
        )


def test_01c8e460(h: Harness, rng: random.Random):
    """12. 0x01c8e460: Npc::findTargetActorPos"""
    self_va = HEAP_BASE + 0x1000
    p8_va = HEAP_BASE + 0x1100
    p48_va = HEAP_BASE + 0x1200
    actor_va = HEAP_BASE + 0x2000
    x24_va = HEAP_BASE + 0x3000
    guard_va = HEAP_BASE + 0x4000
    rtti_slot = HEAP_BASE + 0x4010
    def_vec = HEAP_BASE + 0x4020
    c1_va = HEAP_BASE + 0x5000
    c2_va = HEAP_BASE + 0x5100
    c3_va = HEAP_BASE + 0x5200
    vt_no = HEAP_BASE + 0x6000
    vt_yes = HEAP_BASE + 0x6100
    fn_rtti_no = STUB_BASE + 0x400
    fn_rtti_yes = STUB_BASE + 0x410

    for ci in range(24):
        mode = ci % 8
        # 0: p48==0, 1: sp+1a==0, 2: actor==0, 3: x24==0, 4: empty list, 5: 3-node no match, 6: match on 2nd (guard=1), 7: match on 1st (guard=0)
        p48 = 0 if mode == 0 else p48_va
        valid_1a = 0 if mode == 1 else 1
        out_actor = 0 if mode == 2 else actor_va
        out_x24 = 0 if mode == 3 else x24_va
        guard_init = 0 if mode == 7 else 1
        cxa_ret = 1 if (mode == 7 and ci < 16) else 0
        link_off = 0x18

        actor_buf = bytearray(0x100)
        struct.pack_into("<Q", actor_buf, 0x68, out_x24)
        struct.pack_into("<i", actor_buf, 0xbc, link_off)
        list_head = actor_va + 0xa8
        if mode == 4:
            struct.pack_into("<Q", actor_buf, 0xb0, list_head)
        else:
            struct.pack_into("<Q", actor_buf, 0xb0, c1_va + link_off)

        x24_buf = bytearray(0x300)
        struct.pack_into("<fff", x24_buf, 0x278, rng.uniform(-50, 50), rng.uniform(-50, 50), rng.uniform(-50, 50))

        def build_comp(vt, next_node):
            b = bytearray(0x40)
            struct.pack_into("<Q", b, 0x00, vt)
            struct.pack_into("<Q", b, link_off + 8, next_node)
            return bytes(b)

        c1_vt = vt_yes if mode == 7 else vt_no
        c2_vt = vt_yes if mode == 6 else vt_no
        c3_vt = vt_no

        ret_620 = rng.choice([0, 1, 2, 3])
        bone_vec = (rng.uniform(-10, 10), rng.uniform(-10, 10), rng.uniform(-10, 10))

        def s_103fef0(s: StubCtx, a):
            dst = s.get_x(0)
            s.log.append(("103fef0", s.get_x(1), struct.unpack("<I", s.rd(s.get_x(2), 4))[0], s.get_x(3)))
            s.wr(dst, u64(out_actor) + bytes([0, 0, valid_1a, 0]))

        def s_rtti(ret_v):
            def _fn(s: StubCtx, a):
                s.log.append(("rtti", s.get_x(0), s.get_x(1), struct.unpack("<Q", s.rd(rtti_slot, 8))[0]))
                s.set_x(0, ret_v)
            return _fn

        def s_17d6d40(s: StubCtx, a):
            s.log.append(("17d6d40", s.get_x(0), s.get_x(1), s.get_x(2)))
            s.set_s(0, bone_vec[0])
            s.set_s(1, bone_vec[1])
            s.set_s(2, bone_vec[2])

        def s_1c8e620(s: StubCtx, a):
            vec = struct.unpack("<III", s.rd(s.get_x(1), 12))
            s.log.append(("1c8e620", s.get_x(0), vec, s.get_x(2)))
            s.set_x(0, ret_620)

        def s_cxa_acq(s: StubCtx, a):
            s.log.append(("cxa_acq", s.get_x(0)))
            s.set_x(0, cxa_ret)

        def s_cxa_rel(s: StubCtx, a):
            s.log.append(("cxa_rel", s.get_x(0)))
            s.wr(s.get_x(0), b"\x01")

        stubs = {
            0x0103fef0: s_103fef0,
            fn_rtti_no: s_rtti(0),
            fn_rtti_yes: s_rtti(1),
            0x017d6d40: s_17d6d40,
            0x01c8e620: s_1c8e620,
            0x0320e3e0: s_cxa_acq,
            0x0320e3f0: s_cxa_rel,
        }
        mem = {
            self_va + 8: u64(p8_va),
            p8_va + 0x48: u64(p48),
            p48_va + 0x230: u32(0x7788),
            actor_va: bytes(actor_buf),
            x24_va: bytes(x24_buf),
            c1_va: build_comp(c1_vt, c2_va + link_off),
            c2_va: build_comp(c2_vt, c3_va + link_off),
            c3_va: build_comp(c3_vt, list_head),
            vt_no + 0x10: u64(fn_rtti_no),
            vt_yes + 0x10: u64(fn_rtti_yes),
            0x042d26d8: u64(guard_va),
            0x042d26e0: u64(rtti_slot),
            0x042d1908: u64(0x04111100),
            0x042d06b0: u64(def_vec),
            guard_va: bytes([guard_init]),
            rtti_slot: u64(0),
            def_vec: struct.pack("<fff", 1.5, 2.5, 3.5),
        }
        h.run_both(
            0x01c8e460,
            x_in={0: self_va, 1: 0x5566, 2: 0x99aa},
            mem_init=mem,
            check_ranges=[(guard_va, 16), (rtti_slot, 8)],
            stubs=stubs,
            check_x0=True,
            label=f"01c8e460#{ci}",
        )


def test_0101c360(h: Harness, rng: random.Random):
    """13. 0x0101c360: Math::sinIdx (pure leaf)"""
    tbl = HEAP_BASE + 0x4000
    tbl_data = bytearray(16 * 256)
    for i in range(256):
        a0 = 2.0 * math.pi * i / 256.0
        a1 = 2.0 * math.pi * (i + 1) / 256.0
        struct.pack_into("<ff", tbl_data, i * 16, math.sin(a0), math.sin(a1) - math.sin(a0))

    vals = [0, 1, 0x00ffffff, 0x01000000, 0x40000000, 0x80000000, 0xffffffff]
    vals += [rng.getrandbits(32) for _ in range(30)]
    for ci, w in enumerate(vals):
        h.run_both(
            0x0101c360,
            x_in={0: w},
            mem_init={0x042d1428: u64(tbl), tbl: bytes(tbl_data)},
            check_s0=True,
            label=f"0101c360#{ci}",
        )


def test_0149a6e0(h: Harness, rng: random.Random):
    """14. 0x0149a6e0: FieldObj::calcWindSway"""
    self_va = HEAP_BASE + 0x1000
    g_en_va = HEAP_BASE + 0x2000
    g_env_va = HEAP_BASE + 0x2100
    env_obj = HEAP_BASE + 0x2200
    sin_tbl = HEAP_BASE + 0x4000

    tbl_data = bytearray(16 * 256)
    for i in range(256):
        a0 = 2.0 * math.pi * i / 256.0
        a1 = 2.0 * math.pi * (i + 1) / 256.0
        struct.pack_into("<ff", tbl_data, i * 16, math.sin(a0), math.sin(a1) - math.sin(a0))

    for ci in range(28):
        en = 0 if ci == 0 else 1
        wind = rng.choice([0.0, -0.0, 1.0, 75.0, -3.5, float("nan"), rng.uniform(0.0, 120.0)])
        f8c = rng.choice([0.0, 355.0, 719.0, -10.0, rng.uniform(0.0, 360.0)])
        f90 = rng.uniform(-5.0, 5.0)
        f94 = rng.uniform(-5.0, 5.0)

        self_buf = bytearray(0x100)
        struct.pack_into("<fff", self_buf, 0x8c, f8c, f90, f94)

        def s_177abe0(s: StubCtx, a, w=wind):
            s.log.append(("177abe0", s.get_x(0)))
            s.set_s(0, w)

        def s_1494960(s: StubCtx, a):
            s.log.append(("1494960", s.get_x(0)))

        mem = {
            self_va: bytes(self_buf),
            0x042d1a38: u64(g_en_va),
            g_en_va: u64(en),
            0x042d0780: u64(g_env_va),
            g_env_va: u64(env_obj),
            env_obj + 0x70: u64(0x55aa55aa),
            0x042d1428: u64(sin_tbl),
            sin_tbl: bytes(tbl_data),
        }
        h.run_both(
            0x0149a6e0,
            x_in={0: self_va},
            mem_init=mem,
            check_ranges=[(self_va, 0x100)],
            stubs={0x0177abe0: s_177abe0, 0x01494960: s_1494960},
            label=f"0149a6e0#{ci}",
        )


def test_0148f1a0(h: Harness, rng: random.Random):
    """15. 0x0148f1a0: FieldObj::calcPhase1Fade"""
    self_va = HEAP_BASE + 0x1000
    mdl_va = HEAP_BASE + 0x2000

    for ci in range(32):
        flags = rng.choice([0x00, 0x01, 0x08, 0x09, 0xff])
        has_mdl = rng.choice([0, 1]) if ci > 2 else 1
        fade = rng.choice([0.0, 0.5, 0.85, 1.0, 1.5, float("nan")])
        r_a9070 = rng.randint(0, 1)
        r_f340 = rng.randint(0, 1)
        r_f630 = rng.randint(0, 1)
        r_a3af0 = rng.randint(0, 1)
        mdl_8f8 = rng.choice([0x000, 0x001, 0x200, 0x201])

        self_buf = bytearray(0x300)
        struct.pack_into("<Q", self_buf, 0x60, mdl_va if has_mdl else 0)
        struct.pack_into("<I", self_buf, 0x174, 0x10 + ci)
        struct.pack_into("<I", self_buf, 0x230, 0x200 + ci)
        struct.pack_into("<f", self_buf, 0x278, fade)
        self_buf[0x29b] = flags

        mdl_buf = bytearray(0x920)
        struct.pack_into("<I", mdl_buf, 0x8f8, mdl_8f8)

        def s_a9070(s: StubCtx, a):
            s.log.append(("14a9070", struct.unpack("<I", s.rd(s.get_x(0), 4))[0]))
            s.set_x(0, r_a9070)

        def s_1046aa0(s: StubCtx, a):
            s.log.append(("1046aa0", s.get_x(0), struct.unpack("<QQ", s.rd(s.get_x(1), 16)), s.get_x(2), s.get_x(3), s.get_x(4)))

        def s_14c0cb0(s: StubCtx, a):
            w0 = s.get_x(0) & 0xFFFFFFFF
            dst = s.get_x(8)
            s.wr(dst, u64(0xaa00 + w0) + u64(0xbb00 + w0))
            s.log.append(("14c0cb0", w0))

        def s_14c1390(s: StubCtx, a):
            s.log.append(("14c1390", s.rd(s.get_x(0), 16), s.get_x(1)))

        def s_148f340(s: StubCtx, a):
            s.log.append(("148f340", s.get_x(0)))
            s.set_x(0, r_f340)

        def s_148f630(s: StubCtx, a):
            s.log.append(("148f630", s.get_x(0)))
            s.set_x(0, r_f630)

        def s_1045fd0(s: StubCtx, a):
            s.log.append(("1045fd0", s.get_x(0), s.get_x(1), s.get_x(2)))

        def s_14a3af0(s: StubCtx, a):
            s.log.append(("14a3af0", struct.unpack("<I", s.rd(s.get_x(0), 4))[0], s.rd(s.get_x(1), 16)))
            s.set_x(0, r_a3af0)

        def s_1492b40(s: StubCtx, a):
            s.log.append(("1492b40", s.rd(s.get_x(0), 16)))

        stubs = {
            0x014a9070: s_a9070,
            0x01046aa0: s_1046aa0,
            0x014c0cb0: s_14c0cb0,
            0x014c1390: s_14c1390,
            0x0148f340: s_148f340,
            0x0148f630: s_148f630,
            0x01045fd0: s_1045fd0,
            0x014a3af0: s_14a3af0,
            0x01492b40: s_1492b40,
        }
        mem = {
            self_va: bytes(self_buf),
            mdl_va: bytes(mdl_buf),
            0x042d0668: u64(0x04112200),
        }
        h.run_both(
            0x0148f1a0,
            x_in={0: self_va},
            mem_init=mem,
            check_ranges=[(self_va, 0x300), (mdl_va + 0x8f0, 0x20)],
            stubs=stubs,
            label=f"0148f1a0#{ci}",
        )


def test_011a5770(h: Harness, rng: random.Random):
    """16. 0x011a5770: PlantMgr::calcPhase1"""
    self_va = HEAP_BASE + 0x1000
    g_eb8 = HEAP_BASE + 0x3000

    for ci in range(10):
        buf = bytearray(0x1000)
        for i in range(8):
            slot = 0x278 + i * 0x190
            struct.pack_into("<II", buf, slot, rng.getrandbits(32), rng.getrandbits(32))
            buf[slot + 0x124] = rng.choice([0, 1, 2])
            buf[slot + 0x18a] = 0x7f
        buf[0xef8] = ci % 2

        def s_11a6990(s: StubCtx, a):
            st0 = struct.unpack("<Q", s.rd(s.get_sp(), 8))[0]
            s.log.append((
                "11a6990",
                tuple(s.get_x(i) for i in range(8)),
                st0,
            ))

        def s_1958d80(s: StubCtx, a):
            s.log.append(("1958d80", s.get_x(0)))

        h.run_both(
            0x011a5770,
            x_in={0: self_va},
            mem_init={
                self_va: bytes(buf),
                0x042d3eb8: u64(g_eb8),
                g_eb8: u64(0x05556666),
            },
            check_ranges=[(self_va, 0x1000)],
            stubs={0x011a6990: s_11a6990, 0x01958d80: s_1958d80},
            label=f"011a5770#{ci}",
        )


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert main_nso.exists(), f"NSO main not found: {main_nso}"

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        n = lib.test_t24_count()
        pcs = [lib.test_t24_pc(i) for i in range(n)]
        print(f"Loaded t24_p1_hot table ({n} functions): {[hex(p) for p in pcs]}")
        assert n == 12, f"Expected 12 functions, got {n}"

        h = Harness(main_nso, lib)
        rng = random.Random(0x20261201)

        # Note: 0x02990780 (sead::BufferedSafeString::assureTerm) was deduplicated out of
        # game_hot_hle_t24_p1_hot.c (provided by game_hot_hle_t3.c / t27_cold_leaves.c).
        tests = [
            (0x0115f290, "0x0115f290 FieldCol::playerGroundSolve", test_0115f290),
            (0x029daa30, "0x029daa30 sead::GfxBuffer::copyStridedRows", test_029daa30),
            (0x01fe8ab0, "0x01fe8ab0 BitFlag::testGlobal", test_01fe8ab0),
            (0x0152b260, "0x0152b260 FieldPos::ctorDefault", test_0152b260),
            (0x01c1e2e0, "0x01c1e2e0 NpcAct::calcPhase1", test_01c1e2e0),
            (0x017bdaa0, "0x017bdaa0 ActorBase::calcFieldTouch", test_017bdaa0),
            (0x01c79240, "0x01c79240 Npc::calcSoundSensor", test_01c79240),
            (0x01be9480, "0x01be9480 Npc::calcTalkState", test_01be9480),
            (0x0101c360, "0x0101c360 Math::sinIdx", test_0101c360),
            (0x0149a6e0, "0x0149a6e0 FieldObj::calcWindSway", test_0149a6e0),
            (0x0148f1a0, "0x0148f1a0 FieldObj::calcPhase1Fade", test_0148f1a0),
            (0x011a5770, "0x011a5770 PlantMgr::calcPhase1", test_011a5770),
        ]
        assert set(pcs) == set(pc for pc, _, _ in tests), (
            f"Table/test mismatch: {[hex(p) for p in pcs]} vs {[hex(pc) for pc, _, _ in tests]}"
        )

        for _pc, name, fn in tests:
            before = h.passed
            fn(h, rng)
            print(f"  [PASS] {name}: {h.passed - before} cases (0-ULP bit-exact)")

        print(f"\nALL {h.passed} UNICORN ARM64 DIFFERENTIAL TEST CASES PASSED ({len(tests)}/{len(tests)} FUNCTIONS, 0-ULP)!")


if __name__ == "__main__":
    main()
