#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t23_phive.c:
    1. 0x02f5ec70: PhiveCloth step wrapper (end-to-end 02f5edb0 + 02f5f360 + 02f5f500 + 02f5fa00)
    2. 0x02f5edb0: PhiveCloth pre-step / transition state machine (inlined 0x030986c0 & 0x03098960)
    3. 0x02f5f360: PhiveCloth coupled-cloth transform copy (102 insns, pure leaf)
    4. 0x02f5f500: PhiveCloth simulation step (inlined 0x02f5a290/02a01060/02f67c60/02f67c50/03097320)
    5. 0x02f41180: Phive/Anim event track trigger processor (SafeString + hold/trigger loops)
    6. 0x02f25930: Phive/Anim root-motion delta evaluator (inlined 0x029537c0/0x02953880 + Euler XYZ)
    7. 0x02f831a0: Havok hkQuaternion::set(hkRotation) 3x3 mat -> quat
    8. 0x02f518b0: Phive skeleton bone quaternion apply loop (all 5 callees inlined, 0 calls)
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

_libm_name = ctypes.util.find_library("m") or "libSystem.B.dylib"
LIBM = ctypes.CDLL(_libm_name)
for _fn in ("sqrtf", "sinf", "cosf"):
    _f = getattr(LIBM, _fn)
    _f.argtypes = [ctypes.c_float]
    _f.restype = ctypes.c_float
LIBM.powf.argtypes = [ctypes.c_float, ctypes.c_float]
LIBM.powf.restype = ctypes.c_float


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

const GameHotHleEntry *game_hot_hle_t23_phive_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t23_count(void) {
    uint32_t n = 0;
    game_hot_hle_t23_phive_entries(&n);
    return n;
}

uint32_t test_t23_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t23_phive_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t23_phive_entries(&n);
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


def compile_host_lib(tmpdir: Path, extra_defs: list[str] | None = None, name: str = "libgame_hot_hle_t23_phive_test.dylib") -> ctypes.CDLL:
    harness_c = tmpdir / "harness.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmpdir / name
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        *(extra_defs or []),
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t23_phive.c"),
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
    lib.test_t23_count.restype = ctypes.c_uint32
    lib.test_t23_pc.argtypes = [ctypes.c_uint32]
    lib.test_t23_pc.restype = ctypes.c_uint32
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


def f32(v: float) -> float:
    return struct.unpack("<f", struct.pack("<f", v))[0]


def f32_bits(v: float) -> int:
    return struct.unpack("<I", struct.pack("<f", v))[0]


def bits_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


def pack_f32s(*vals) -> bytes:
    return struct.pack(f"<{len(vals)}f", *vals)


def pack_u32s(*vals) -> bytes:
    return struct.pack(f"<{len(vals)}I", *[v & 0xFFFFFFFF for v in vals])


def pack_u64s(*vals) -> bytes:
    return struct.pack(f"<{len(vals)}Q", *[v & 0xFFFFFFFFFFFFFFFF for v in vals])


def rand_quat(rng: random.Random):
    while True:
        q = [rng.uniform(-1.0, 1.0) for _ in range(4)]
        n2 = sum(v * v for v in q)
        if n2 > 0.05:
            inv = 1.0 / math.sqrt(n2)
            return [f32(v * inv) for v in q]


def quat_to_rot33_cols(q):
    qx, qy, qz, qw = q
    c0 = [1 - 2*(qy*qy + qz*qz), 2*(qx*qy + qz*qw), 2*(qx*qz - qy*qw), 0.0]
    c1 = [2*(qx*qy - qz*qw), 1 - 2*(qx*qx + qz*qz), 2*(qy*qz + qx*qw), 0.0]
    c2 = [2*(qx*qz + qy*qw), 2*(qy*qz - qx*qw), 1 - 2*(qx*qx + qy*qy), 0.0]
    return c0 + c1 + c2


class StubCtx:
    """Uniform view of guest registers + memory for both Unicorn and C callbacks."""
    def __init__(self, get_x, set_x, get_s, set_s, get_d, rd, wr, log):
        self.get_x = get_x
        self.set_x = set_x
        self.get_s = get_s
        self.set_s = set_s
        self.get_d = get_d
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
        x_in: dict[int, int],
        s_in: dict[int, float],
        mem_init: dict[int, bytes],
        check_ranges: list[tuple[int, int]],
        stubs: dict[int, callable] = None,
        uc_only_stubs: dict[int, callable] = None,
        label: str = "",
        check_call_log: bool = True,
    ):
        stubs = stubs or {}
        uc_only_stubs = uc_only_stubs or {}
        all_uc_stubs = dict(stubs)
        all_uc_stubs.update(uc_only_stubs)

        # Track non-heap writes into MAIN image so we restore clean bytes after each test
        main_patches = []
        heap_writes = []
        for addr, data in mem_init.items():
            if MAIN_BASE <= addr < MAIN_BASE + self.main_img_size:
                off = addr - MAIN_BASE
                main_patches.append((addr, bytes(self.main_img_clean[off:off + len(data)])))
            heap_writes.append((addr, data))

        max_heap = HEAP_BASE + 0x20000
        for a, d in heap_writes:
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
        for addr, data in heap_writes:
            self.mu.mem_write(addr, data)

        uc_log = []

        def uc_get_x(r):
            return self.mu.reg_read(UC_XREGS[r])

        def uc_set_x(r, v):
            self.mu.reg_write(UC_XREGS[r], v & 0xFFFFFFFFFFFFFFFF)

        def uc_get_s(r):
            q = self.mu.reg_read(UC_QREGS[r])
            return bits_f32(q & 0xFFFFFFFF)

        def uc_set_s(r, val):
            self.mu.reg_write(UC_QREGS[r], f32_bits(val))

        def uc_get_d(r):
            q = self.mu.reg_read(UC_QREGS[r])
            return struct.unpack("<d", struct.pack("<Q", q & 0xFFFFFFFFFFFFFFFF))[0]

        def uc_rd(a, sz):
            return bytes(self.mu.mem_read(a, sz))

        def uc_wr(a, b):
            self.mu.mem_write(a, b)

        uc_ctx = StubCtx(uc_get_x, uc_set_x, uc_get_s, uc_set_s, uc_get_d, uc_rd, uc_wr, uc_log)

        hooks = []
        for s_addr, s_fn in all_uc_stubs.items():
            def _make_hook(fn, sa):
                def _hook(uc, address, size, user_data):
                    fn(uc_ctx, sa)
                    lr = uc.reg_read(UC_ARM64_REG_X30)
                    uc.reg_write(UC_ARM64_REG_SP, uc.reg_read(UC_ARM64_REG_SP))
                    # Redirect execution to LR
                    uc.reg_write(UC_ARM64_REG_X30, lr)
                    # Note: in unicorn hook_code, setting PC jumps directly
                    from unicorn.arm64_const import UC_ARM64_REG_PC
                    uc.reg_write(UC_ARM64_REG_PC, lr)
                return _hook
            hooks.append(self.mu.hook_add(UC_HOOK_CODE, _make_hook(s_fn, s_addr), begin=s_addr, end=s_addr))

        for i in range(9):
            self.mu.reg_write(UC_XREGS[i], x_in.get(i, 0))
        for i in range(4):
            self.mu.reg_write(UC_QREGS[i], f32_bits(s_in[i]) if i in s_in else 0)
        for reg, val in zip(UC_CALLEE_SAVED, callee_x_sentinels):
            self.mu.reg_write(reg, val)
        for reg, val in zip(UC_V_CALLEE, callee_v_sentinels):
            self.mu.reg_write(reg, val)
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)

        try:
            self.mu.emu_start(pc, RET_LR, timeout=5_000_000)
        finally:
            for h in hooks:
                self.mu.hook_del(h)

        uc_mems = [bytes(self.mu.mem_read(a, sz)) for a, sz in check_ranges]
        for addr, orig in main_patches:
            self.mu.mem_write(addr, orig)

        # ---- 2. Host-compiled C HLE ----
        ctypes.memset(ctypes.addressof(self.arena) + HEAP_BASE, 0, zero_len)
        ctypes.memset(ctypes.addressof(self.arena) + STACK_BASE, 0, STACK_SIZE)
        for addr, data in heap_writes:
            ctypes.memmove(ctypes.addressof(self.arena) + addr, data, len(data))

        c_cpu = Cpu()
        c_cpu.mem = ctypes.addressof(self.arena)
        c_cpu.sp = sp_init
        for i in range(9):
            c_cpu.x[i] = x_in.get(i, 0)
        for i in range(4):
            if i in s_in:
                b = struct.pack("<f", s_in[i]) + b"\x00" * 12
                for bi in range(16):
                    c_cpu.v[i].b[bi] = b[bi]
        for idx, val in enumerate(callee_x_sentinels):
            c_cpu.x[19 + idx] = val
        for idx, val in enumerate(callee_v_sentinels):
            b = val.to_bytes(16, "little")
            for bi in range(16):
                c_cpu.v[8 + idx].b[bi] = b[bi]

        c_log = []
        arena_addr = ctypes.addressof(self.arena)

        def _c_cb(cpu_ptr, target_addr):
            c = cpu_ptr.contents
            fn = stubs.get(target_addr)
            if fn is None:
                raise RuntimeError(f"[{label}] Unexpected C guest_call to 0x{target_addr:08x}")

            def c_get_x(r):
                return int(c.x[r])

            def c_set_x(r, v):
                c.x[r] = v & 0xFFFFFFFFFFFFFFFF

            def c_get_s(r):
                return struct.unpack("<f", bytes(c.v[r].b[:4]))[0]

            def c_set_s(r, val):
                b = struct.pack("<f", val) + b"\x00" * 12
                for bi in range(16):
                    c.v[r].b[bi] = b[bi]

            def c_get_d(r):
                return struct.unpack("<d", bytes(c.v[r].b[:8]))[0]

            def c_rd(a, sz):
                return ctypes.string_at(arena_addr + a, sz)

            def c_wr(a, data):
                ctypes.memmove(arena_addr + a, data, len(data))

            fn(StubCtx(c_get_x, c_set_x, c_get_s, c_set_s, c_get_d, c_rd, c_wr, c_log), target_addr)

        self._cb_ref = GUEST_CALL_CB(_c_cb)
        self.lib.test_set_guest_callback(self._cb_ref)

        ok = self.lib.test_invoke(pc, ctypes.byref(c_cpu))
        assert ok == 1, f"PC 0x{pc:08x} not found in t23 table"

        c_mems = [ctypes.string_at(arena_addr + a, sz) for a, sz in check_ranges]
        for addr, orig in main_patches:
            ctypes.memmove(arena_addr + addr, orig, len(orig))

        # ---- 3. Bit-exact assertions ----
        assert c_cpu.sp == sp_init, f"[{label}] C SP drifted: 0x{c_cpu.sp:x} != 0x{sp_init:x}"
        for idx, val in enumerate(callee_x_sentinels):
            assert c_cpu.x[19 + idx] == val, f"[{label}] C x[{19+idx}] clobbered: 0x{c_cpu.x[19+idx]:x} != 0x{val:x}"
        for idx, val in enumerate(callee_v_sentinels):
            got = int.from_bytes(bytes(c_cpu.v[8 + idx].b), "little")
            assert got == val, f"[{label}] C v[{8+idx}] clobbered"

        if check_call_log:
            if uc_log != c_log:
                raise AssertionError(
                    f"[{label}] Call log mismatch!\n  Unicorn ({len(uc_log)}): {uc_log}\n  C       ({len(c_log)}): {c_log}"
                )

        for (addr, sz), ub, cb in zip(check_ranges, uc_mems, c_mems):
            if ub != cb:
                for off in range(0, sz, 4):
                    if ub[off:off+4] != cb[off:off+4]:
                        u32 = struct.unpack("<I", ub[off:off+4])[0] if off + 4 <= sz else 0
                        c32 = struct.unpack("<I", cb[off:off+4])[0] if off + 4 <= sz else 0
                        raise AssertionError(
                            f"[{label}] Memory mismatch at 0x{addr+off:08x} (+0x{off:x}): "
                            f"Unicorn=0x{u32:08x} ({bits_f32(u32)!r}) vs C=0x{c32:08x} ({bits_f32(c32)!r})"
                        )
        self.passed += 1


# ============================================================================
# 1. Tests for 0x02f831a0 (hkQuaternion::set(hkRotation))
# ============================================================================

def test_02f831a0(h: Harness):
    rng = random.Random(2301)
    dst = HEAP_BASE + 0x100
    src = HEAP_BASE + 0x200

    # Test cases covering trace > 0, i=0, i=1, i=2, and exact boundary trace == 0
    cases = [
        ("identity", [1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0]),
        ("rot180_x", [1, 0, 0, 0,  0, -1, 0, 0,  0, 0, -1, 0]),
        ("rot180_y", [-1, 0, 0, 0,  0, 1, 0, 0,  0, 0, -1, 0]),
        ("rot180_z", [-1, 0, 0, 0,  0, -1, 0, 0,  0, 0, 1, 0]),
        ("trace_zero_i0", [0.5, 0.2, -0.1, 0,  -0.2, -0.25, 0.3, 0,  0.1, -0.3, -0.25, 0]),
        ("trace_zero_i1", [-0.25, 0.2, -0.1, 0,  -0.2, 0.5, 0.3, 0,  0.1, -0.3, -0.25, 0]),
        ("trace_zero_i2", [-0.25, 0.2, -0.1, 0,  -0.2, -0.25, 0.3, 0,  0.1, -0.3, 0.5, 0]),
    ]
    for i in range(40):
        q = rand_quat(rng)
        cases.append((f"rand_{i}", quat_to_rot33_cols(q)))

    for name, mat in cases:
        h.run_both(
            pc=0x02f831a0,
            x_in={0: dst, 1: src},
            s_in={},
            mem_init={src: pack_f32s(*mat)},
            check_ranges=[(dst, 16)],
            label=f"02f831a0/{name}",
        )
    print(f"  [PASS] 0x02f831a0 ({len(cases)} cases, 0-ULP bit-exact)")


# ============================================================================
# 2. Tests for 0x02f518b0 (Phive skeleton bone quaternion apply loop)
# ============================================================================

def test_02f518b0(h: Harness):
    rng = random.Random(2302)
    self_va = HEAP_BASE + 0x100
    skel_va = HEAP_BASE + 0x200
    sdef_va = HEAP_BASE + 0x300
    pars_va = HEAP_BASE + 0x380
    loc_va  = HEAP_BASE + 0x400
    mod_va  = HEAP_BASE + 0x600
    flg_va  = HEAP_BASE + 0x800
    ent_va  = HEAP_BASE + 0x900
    q1_va   = HEAP_BASE + 0xB00
    q2_va   = HEAP_BASE + 0xB20

    # Early-out: skel == 0
    h.run_both(
        pc=0x02f518b0,
        x_in={0: self_va, 1: q1_va, 2: q2_va},
        s_in={},
        mem_init={self_va: b"\x00" * 0x80},
        check_ranges=[(self_va, 0x80)],
        label="02f518b0/null_skel",
    )

    # Early-out: count == 0
    s_buf = bytearray(0x80)
    struct.pack_into("<Q", s_buf, 0x18, skel_va)
    struct.pack_into("<I", s_buf, 0x70, 0)
    h.run_both(
        pc=0x02f518b0,
        x_in={0: self_va, 1: q1_va, 2: q2_va},
        s_in={},
        mem_init={self_va: bytes(s_buf)},
        check_ranges=[(skel_va, 0x48)],
        label="02f518b0/zero_cnt",
    )

    # Multi-bone hierarchy tests covering clean, dirty-model (0x2), dirty-local (0x1),
    # small norm2 <= eps, and descendant propagation
    parents = [-1, 0, 1, 2, 1]
    nbones = len(parents)
    flag_patterns = [
        [0, 0, 0, 0, 0],
        [2, 2, 2, 2, 2],
        [0, 1, 1, 1, 1],
        [0, 2, 1, 2, 1],
        [1, 2, 0, 1, 2],
    ]
    n_cases = 2
    for t in range(15):
        fpat = flag_patterns[t % len(flag_patterns)]
        cnt = 1 + (t % 3)

        self_b = bytearray(0x80)
        struct.pack_into("<Q", self_b, 0x18, skel_va)
        struct.pack_into("<I", self_b, 0x70, cnt)
        struct.pack_into("<Q", self_b, 0x78, ent_va)

        skel_b = bytearray(0x48)
        struct.pack_into("<Q", skel_b, 0x08, sdef_va)
        struct.pack_into("<I", skel_b, 0x10, nbones)
        struct.pack_into("<Q", skel_b, 0x18, loc_va)
        struct.pack_into("<I", skel_b, 0x20, nbones)
        struct.pack_into("<Q", skel_b, 0x28, mod_va)
        struct.pack_into("<I", skel_b, 0x30, nbones)
        struct.pack_into("<Q", skel_b, 0x38, flg_va)
        skel_b[0x40] = 1
        skel_b[0x41] = 1

        sdef_b = bytearray(0x30)
        struct.pack_into("<I", sdef_b, 0x08, nbones)
        struct.pack_into("<I", sdef_b, 0x18, nbones)
        struct.pack_into("<Q", sdef_b, 0x20, pars_va)

        pars_b = struct.pack(f"<{nbones}h", *parents)
        loc_b = bytearray()
        mod_b = bytearray()
        for bi in range(nbones):
            ql = rand_quat(rng)
            qm = [0.0, 0.0, 0.0, 0.0] if (t == 7 and bi == 1) else rand_quat(rng)
            tl = [rng.uniform(-5.0, 5.0) for _ in range(3)]
            tm = [rng.uniform(-5.0, 5.0) for _ in range(3)]
            loc_b.extend(pack_f32s(*ql, *tl))
            mod_b.extend(pack_f32s(*qm, *tm))

        ent_b = bytearray(cnt * 0x40)
        for ei in range(cnt):
            qe = rand_quat(rng)
            struct.pack_into("<4f", ent_b, ei * 0x40 + 0x10, *qe)
            struct.pack_into("<h", ent_b, ei * 0x40 + 0x32, (ei + t) % nbones)

        q1 = rand_quat(rng)
        q2 = rand_quat(rng)

        h.run_both(
            pc=0x02f518b0,
            x_in={0: self_va, 1: q1_va, 2: q2_va},
            s_in={},
            mem_init={
                self_va: bytes(self_b),
                skel_va: bytes(skel_b),
                sdef_va: bytes(sdef_b),
                pars_va: pars_b,
                loc_va: bytes(loc_b),
                mod_va: bytes(mod_b),
                flg_va: bytes(fpat),
                ent_va: bytes(ent_b),
                q1_va: pack_f32s(*q1),
                q2_va: pack_f32s(*q2),
                0x041a9980: pack_f32s(1.0),
            },
            check_ranges=[
                (skel_va, 0x48),
                (loc_va, nbones * 0x1c),
                (mod_va, nbones * 0x1c),
                (flg_va, nbones),
            ],
            label=f"02f518b0/hier_{t}",
        )
        n_cases += 1
    print(f"  [PASS] 0x02f518b0 ({n_cases} cases, 0-ULP bit-exact, 0 calls)")


# ============================================================================
# 3. Tests for 0x02f5f360 (PhiveCloth coupled-cloth transform copy)
# ============================================================================

def test_02f5f360(h: Harness):
    rng = random.Random(2303)
    self_va  = HEAP_BASE + 0x100
    other_va = HEAP_BASE + 0x200
    c_arr    = HEAP_BASE + 0x300
    s_insts  = HEAP_BASE + 0x600
    o_insts  = HEAP_BASE + 0x800
    s_subs   = HEAP_BASE + 0xA00
    o_subs   = HEAP_BASE + 0xB00
    s_obj0   = HEAP_BASE + 0xC00
    o_obj0   = HEAP_BASE + 0xD00
    s_ts_arr = HEAP_BASE + 0xE00
    o_ts_arr = HEAP_BASE + 0xE40
    s_tset   = HEAP_BASE + 0xF00
    o_tset   = HEAP_BASE + 0xF80
    s_map    = HEAP_BASE + 0x1000
    o_map    = HEAP_BASE + 0x1080
    s_b2t    = HEAP_BASE + 0x1100
    o_b2t    = HEAP_BASE + 0x1140
    s_tbuf   = HEAP_BASE + 0x1200
    o_tbuf   = HEAP_BASE + 0x1600

    # Early-out cnt == 0
    h.run_both(
        pc=0x02f5f360,
        x_in={0: self_va, 1: other_va},
        s_in={},
        mem_init={self_va: b"\x00" * 0x80, other_va: b"\x00" * 0x80},
        check_ranges=[(s_tbuf, 0x100)],
        label="02f5f360/zero_cnt",
    )

    # Multi-entry test: 2 valid copies + 5 guarded skips
    entries = [
        # (s_i0, s_i1, s_bone, o_i0, o_i1, o_bone)
        (0, 0, 1, 0, 0, 2),   # valid copy: o_tf[3] -> s_tf[1]
        (0, 0, 2, 0, 0, 0),   # valid copy: o_tf[0] -> s_tf[2]
        (0, 0, -1, 0, 0, 0),  # negative s_bone -> skip
        (0, 0, 0, 0, 0, 99),  # o_bone >= cap -> skip
        (0, 0, 3, 0, 0, 0),   # s_b2t[3] = -1 -> skip
        (1, 0, 0, 0, 0, 0),   # s_inst[1].obj0 == 0 -> skip
        (0, 0, 0, 1, 0, 0),   # o_inst[1].obj0 == 0 -> skip
    ]
    ent_b = bytearray(len(entries) * 0x28)
    for i, e in enumerate(entries):
        struct.pack_into("<6i", ent_b, i * 0x28, *e)

    self_b = bytearray(0x80)
    struct.pack_into("<I", self_b, 0x10, 2)
    struct.pack_into("<Q", self_b, 0x18, s_insts)
    struct.pack_into("<I", self_b, 0x58, len(entries))
    struct.pack_into("<Q", self_b, 0x60, c_arr)

    other_b = bytearray(0x80)
    struct.pack_into("<I", other_b, 0x10, 2)
    struct.pack_into("<Q", other_b, 0x18, o_insts)

    si_b = bytearray(2 * 0x48)
    struct.pack_into("<QIIQ", si_b, 0x00, s_obj0, 1, 0, s_subs)
    struct.pack_into("<QIIQ", si_b, 0x48, 0, 1, 0, s_subs)

    oi_b = bytearray(2 * 0x48)
    struct.pack_into("<QIIQ", oi_b, 0x00, o_obj0, 1, 0, o_subs)
    struct.pack_into("<QIIQ", oi_b, 0x48, 0, 1, 0, o_subs)

    ss_b = bytearray(0x20)
    struct.pack_into("<Q", ss_b, 0x10, s_map)
    os_b = bytearray(0x20)
    struct.pack_into("<Q", os_b, 0x10, o_map)

    so0 = bytearray(0x40)
    struct.pack_into("<QI", so0, 0x30, s_ts_arr, 2)
    oo0 = bytearray(0x40)
    struct.pack_into("<QI", oo0, 0x30, o_ts_arr, 2)

    sts_b = bytearray(0x30)
    struct.pack_into("<QI", sts_b, 0x18, s_tbuf, 4)
    ots_b = bytearray(0x30)
    struct.pack_into("<QI", ots_b, 0x18, o_tbuf, 4)

    smap_b = bytearray(0x30)
    struct.pack_into("<i", smap_b, 0x00, 0)
    struct.pack_into("<Q", smap_b, 0x08, s_b2t)
    struct.pack_into("<I", smap_b, 0x10, 4)
    struct.pack_into("<I", smap_b, 0x20, 4)

    omap_b = bytearray(0x30)
    struct.pack_into("<i", omap_b, 0x00, 0)
    struct.pack_into("<Q", omap_b, 0x08, o_b2t)
    struct.pack_into("<I", omap_b, 0x10, 4)
    struct.pack_into("<I", omap_b, 0x20, 4)

    o_raw = bytes(rng.getrandbits(8) for _ in range(4 * 64))
    s_raw = bytes(rng.getrandbits(8) for _ in range(4 * 64))

    h.run_both(
        pc=0x02f5f360,
        x_in={0: self_va, 1: other_va},
        s_in={},
        mem_init={
            self_va: bytes(self_b), other_va: bytes(other_b),
            c_arr: bytes(ent_b),
            s_insts: bytes(si_b), o_insts: bytes(oi_b),
            s_subs: bytes(ss_b), o_subs: bytes(os_b),
            s_obj0: bytes(so0), o_obj0: bytes(oo0),
            s_ts_arr: pack_u64s(s_tset, 0), o_ts_arr: pack_u64s(o_tset, 0),
            s_tset: bytes(sts_b), o_tset: bytes(ots_b),
            s_map: bytes(smap_b), o_map: bytes(omap_b),
            s_b2t: struct.pack("<4i", 0, 1, 2, -1),
            o_b2t: struct.pack("<4i", 0, 1, 3, 2),
            s_tbuf: s_raw, o_tbuf: o_raw,
        },
        check_ranges=[(s_tbuf, 4 * 64)],
        label="02f5f360/multi_entry",
    )
    print("  [PASS] 0x02f5f360 (2 cases, 0-ULP bit-exact, 0 calls)")


# ============================================================================
# 4. Tests for 0x02f5edb0 (PhiveCloth pre-step / transition state machine)
# ============================================================================

def test_02f5edb0(h: Harness):
    self_va   = HEAP_BASE + 0x100
    inst_arr  = HEAP_BASE + 0x300
    sub_arr   = HEAP_BASE + 0x500
    state_arr = HEAP_BASE + 0x700
    owner_arr = HEAP_BASE + 0x900
    world_va  = HEAP_BASE + 0xB00
    wmgr_va   = HEAP_BASE + 0xE00
    cloth0_va = HEAP_BASE + 0x1000
    c_cfg_va  = HEAP_BASE + 0x1100
    p50_va    = HEAP_BASE + 0x1200
    p28_va    = HEAP_BASE + 0x1280
    p38_va    = HEAP_BASE + 0x1300
    p38_b     = HEAP_BASE + 0x1310
    vobj_va   = HEAP_BASE + 0x1380
    vtbl_va   = HEAP_BASE + 0x1400
    STUB_V70  = STUB_BASE + 0x100

    # Early-out when (f48 & 0x4000) == 0 && (w1 & 1) != 0
    s_early = bytearray(0x100)
    struct.pack_into("<I", s_early, 0x48, 0x00000000)
    h.run_both(
        pc=0x02f5edb0,
        x_in={0: self_va, 1: 1, 2: 0},
        s_in={0: 1.0 / 30.0},
        mem_init={self_va: bytes(s_early)},
        check_ranges=[(self_va, 0x100)],
        label="02f5edb0/early_out",
    )

    # Helper to build comprehensive test scenarios
    def make_stubs(fc50_ret: int):
        def s_fc50(ctx: StubCtx, _a):
            mat = ctx.rd(ctx.get_x(1), 48)
            ctx.log.append(("fc50", ctx.get_x(0), ctx.get_x(2), mat))
            ctx.wr(ctx.get_x(1), pack_f32s(*[float(i + 1) for i in range(12)]))
            ctx.set_x(0, fc50_ret)

        def s_8720(ctx: StubCtx, _a):
            ctx.log.append(("8720", ctx.get_x(0)))

        def s_8840(ctx: StubCtx, _a):
            ctx.log.append(("8840", ctx.get_x(0)))

        def s_86d0(ctx: StubCtx, _a):
            ctx.log.append(("86d0", ctx.get_x(0)))

        def s_8600(ctx: StubCtx, _a):
            ev = ctx.rd(ctx.get_x(2), 16)
            ctx.log.append(("8600", ctx.get_x(0), ctx.get_x(1), ev))

        def s_fe70(ctx: StubCtx, _a):
            mat = ctx.rd(ctx.get_x(2), 48)
            ctx.log.append(("fe70", ctx.get_x(0), ctx.get_x(1), ctx.get_x(3), mat))

        def s_2cd0(ctx: StubCtx, _a):
            ctx.log.append(("2cd0", ctx.get_x(0)))

        def s_c9a0(ctx: StubCtx, _a):
            ctx.log.append(("c9a0", ctx.get_x(0), ctx.get_x(1)))

        def s_v70(ctx: StubCtx, _a):
            ctx.log.append(("v70", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            ctx.wr(ctx.get_x(1), pack_f32s(1, 0, 0, 2.5,  0, 1, 0, -1.25,  0, 0, 1, 4.0))

        return {
            0x02f5fc50: s_fc50,
            0x03098720: s_8720,
            0x03098840: s_8840,
            0x030986d0: s_86d0,
            0x03098600: s_8600,
            0x02f5fe70: s_fe70,
            0x03092cd0: s_2cd0,
            0x0305c9a0: s_c9a0,
            STUB_V70: s_v70,
        }

    # Test matrix: states 0/1/2/3, f18 bit0 0/1, force_case1, timer expiry & non-expiry, step_cnt 0/1/2/3
    scenarios = [
        ("st0_bit0_1_step0_v70",   0x24000, 0, 1, 0, 0x01, 0.2, 0.5, 0, True),
        ("st0_bit0_0_step1",       0x24000, 0, 0, 0, 0x02, 0.2, 0.5, 1, False),
        ("st1_bit0_1_step2",       0x04000, 0, 0, 1, 0x01, 0.2, 0.5, 2, False),
        ("st1_bit0_0_step3",       0x04000, 0, 0, 1, 0x02, 0.2, 0.5, 3, False),
        ("st2_expire",             0x04000, 0, 0, 2, 0x01, 0.48, 0.5, 0, False),
        ("st2_no_expire_neg",      0x04000, 0, 0, 2, 0x01, 1.3, 2.0, 4, False),
        ("st3_expire",             0x04000, 0, 0, 3, 0x01, 0.49, 0.5, 4, False),
        ("st3_no_expire_clamp",    0x04000, 0, 0, 3, 0x01, -0.2, 1.0, 4, False),
        ("force_case1_w1_bit6",    0x04000, 1, 0, 0, 0x09, 0.1, 1.0, 4, False),
    ]

    for name, f48, w1, fc50_ret, st_val, f18, t_val, lim_val, step_cnt, use_v70 in scenarios:
        self_b = bytearray(0x100)
        struct.pack_into("<I", self_b, 0x10, 1)
        struct.pack_into("<Q", self_b, 0x18, inst_arr)
        struct.pack_into("<I", self_b, 0x48, f48)
        if use_v70:
            struct.pack_into("<Q", self_b, 0x50, p50_va)

        inst_b = bytearray(0x48)
        struct.pack_into("<Q", inst_b, 0x00, cloth0_va)
        struct.pack_into("<I", inst_b, 0x08, 1)
        struct.pack_into("<Q", inst_b, 0x10, sub_arr)
        struct.pack_into("<I", inst_b, 0x18, f18)
        struct.pack_into("<f", inst_b, 0x1c, 0.5)
        struct.pack_into("<I", inst_b, 0x20, step_cnt)

        sub_b = bytearray(0x20)
        struct.pack_into("<Q", sub_b, 0x08, state_arr)

        st_b = bytearray(0x50)
        struct.pack_into("<f", st_b, 0x28, t_val)
        struct.pack_into("<Q", st_b, 0x30, owner_arr)
        struct.pack_into("<Q", st_b, 0x38, world_va)
        struct.pack_into("<I", st_b, 0x40, st_val)

        ow_b = bytearray(0x50)
        struct.pack_into("<f", ow_b, 0x3c, lim_val)
        struct.pack_into("<f", ow_b, 0x44, lim_val)

        wld_b = bytearray(0x280)
        struct.pack_into("<Q", wld_b, 0x270, wmgr_va)

        cl0_b = bytearray(0x20)
        struct.pack_into("<Q", cl0_b, 0x18, c_cfg_va)
        cfg_b = bytearray(0x70)
        struct.pack_into("<I", cfg_b, 0x68, 3)

        p50_b = bytearray(0x30)
        struct.pack_into("<Q", p50_b, 0x28, p28_va)
        p28_b = bytearray(0x40)
        struct.pack_into("<Q", p28_b, 0x38, p38_va)
        vt_b = bytearray(0x80)
        struct.pack_into("<Q", vt_b, 0x70, STUB_V70)

        h.run_both(
            pc=0x02f5edb0,
            x_in={0: self_va, 1: w1, 2: 0x06409990},
            s_in={0: 0.05},
            mem_init={
                self_va: bytes(self_b),
                inst_arr: bytes(inst_b),
                sub_arr: bytes(sub_b),
                state_arr: bytes(st_b),
                owner_arr: bytes(ow_b),
                world_va: bytes(wld_b),
                cloth0_va: bytes(cl0_b),
                c_cfg_va: bytes(cfg_b),
                p50_va: bytes(p50_b),
                p28_va: bytes(p28_b),
                p38_va: pack_u64s(p38_b),
                p38_b: pack_u64s(vobj_va),
                vobj_va: pack_u64s(vtbl_va),
                vtbl_va: bytes(vt_b),
            },
            check_ranges=[
                (self_va, 0x100),
                (inst_arr, 0x48),
                (state_arr, 0x50),
            ],
            stubs=make_stubs(fc50_ret),
            label=f"02f5edb0/{name}",
        )
    print(f"  [PASS] 0x02f5edb0 ({1 + len(scenarios)} cases, 0-ULP bit-exact)")


# ============================================================================
# 5. Tests for 0x02f5f500 (PhiveCloth simulation step)
# ============================================================================

def test_02f5f500(h: Harness):
    self_va   = HEAP_BASE + 0x100
    parent_va = HEAP_BASE + 0x200
    mgr_va    = HEAP_BASE + 0x300
    mgr8_va   = HEAP_BASE + 0x320
    ctx_va    = HEAP_BASE + 0x340
    hcl_ctx   = HEAP_BASE + 0x400
    world_va  = HEAP_BASE + 0x480
    inst_arr  = HEAP_BASE + 0x500
    wind_mgr  = HEAP_BASE + 0x800
    wind_arr  = HEAP_BASE + 0x3000
    hk_alloc  = HEAP_BASE + 0x3800
    arr_buf   = HEAP_BASE + 0x3900
    p50_va    = HEAP_BASE + 0x3A00
    p28_va    = HEAP_BASE + 0x3A80
    p38_va    = HEAP_BASE + 0x3B00
    p38_b     = HEAP_BASE + 0x3B10
    vobj_va   = HEAP_BASE + 0x3B80
    vtbl_va   = HEAP_BASE + 0x3C00
    STUB_V70  = STUB_BASE + 0x120

    def make_stubs(tls_val: int, core_num: int, own_cap: bool = True):
        def s_tls(ctx: StubCtx, _a):
            ctx.log.append(("tls", ctx.get_x(0)))
            ctx.set_x(0, tls_val)

        def s_core(ctx: StubCtx, _a):
            ctx.log.append(("core",))
            ctx.set_x(0, core_num)

        def s_v70(ctx: StubCtx, _a):
            ctx.log.append(("v70", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            ctx.wr(ctx.get_x(1), pack_f32s(1, 0, 0, 5.5,  0, 1, 0, 2.25,  0, 0, 1, -3.75))

        def s_2b2c1e0(ctx: StubCtx, _a):
            v = struct.unpack("<3f", ctx.rd(ctx.get_x(1), 12))
            ctx.log.append(("2b2c1e0", ctx.get_x(0), v, ctx.get_x(2)))

        def s_103f520(ctx: StubCtx, _a):
            ctx.log.append(("103f520", ctx.get_x(1), ctx.get_d(0), ctx.get_d(1)))

        def s_69bf0(ctx: StubCtx, _a):
            v2 = ctx.rd(ctx.get_x(2), 12)
            v3 = ctx.rd(ctx.get_x(3), 12)
            ctx.log.append(("69bf0", ctx.get_x(0), ctx.get_x(1), v2, v3, ctx.get_x(4), ctx.get_x(5), f32_bits(ctx.get_s(0))))

        def s_c9c0(ctx: StubCtx, _a):
            arr_va = ctx.get_x(1)
            ctx.log.append(("c9c0", ctx.get_x(0), ctx.get_x(2)))
            cap = 1 if own_cap else 0x80000001
            ctx.wr(arr_va, struct.pack("<QII", arr_buf, 0, cap))

        def s_97330(ctx: StubCtx, _a):
            a2 = ctx.get_x(2)
            ctx.log.append(("97330", ctx.get_x(0), ctx.get_x(1), a2, f32_bits(ctx.get_s(0))))

        def s_60ba0(ctx: StubCtx, _a):
            ctx.log.append(("60ba0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))

        def s_71390(ctx: StubCtx, _a):
            ctx.log.append(("71390", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))

        def s_fe70(ctx: StubCtx, _a):
            ctx.log.append(("fe70", ctx.get_x(0), ctx.get_x(1), ctx.get_x(3)))

        def s_c9a0(ctx: StubCtx, _a):
            ctx.log.append(("c9a0", ctx.get_x(0), ctx.get_x(1)))

        def s_2cd0(ctx: StubCtx, _a):
            ctx.log.append(("2cd0", ctx.get_x(0)))

        return {
            0x0320e5c0: s_tls,
            0x0320e5e0: s_core,
            STUB_V70:   s_v70,
            0x02b2c1e0: s_2b2c1e0,
            0x0103f520: s_103f520,
            0x02f69bf0: s_69bf0,
            0x02f6c9c0: s_c9c0,
            0x03097330: s_97330,
            0x02f60ba0: s_60ba0,
            0x02f71390: s_71390,
            0x02f5fe70: s_fe70,
            0x0305c9a0: s_c9a0,
            0x03092cd0: s_2cd0,
        }

    def base_mem(self_b, inst_b, wm_b, par_b=None):
        m8_b = pack_u64s(0, ctx_va)
        mg_b = pack_u64s(0, mgr8_va)
        cx_b = bytearray(0x60)
        struct.pack_into("<3Q", cx_b, 0x38, hcl_ctx, hcl_ctx + 0x10, hcl_ctx + 0x20)
        p50_b = bytearray(0x30)
        struct.pack_into("<Q", p50_b, 0x28, p28_va)
        p28_b = bytearray(0x40)
        struct.pack_into("<Q", p28_b, 0x38, p38_va)
        vt_b = bytearray(0x80)
        struct.pack_into("<Q", vt_b, 0x70, STUB_V70)
        d = {
            0x04a9eb48: pack_u64s(mgr_va),     # GOT 0x42d3ca0 -> 0x4a9eb48
            0x04a73910: pack_u32s(7),          # GOT 0x42d2198 -> 0x4a73910
            0x04216520: pack_u64s(hk_alloc),   # GOT 0x43275e8 -> 0x4216520
            0x041a9980: pack_f32s(2.0),        # 0x02a01060 global float
            mgr_va: mg_b,
            mgr8_va: m8_b,
            ctx_va: bytes(cx_b),
            self_va: bytes(self_b),
            inst_arr: bytes(inst_b),
            wind_mgr: bytes(wm_b),
            p50_va: bytes(p50_b),
            p28_va: bytes(p28_b),
            p38_va: pack_u64s(p38_b),
            p38_b: pack_u64s(vobj_va),
            vobj_va: pack_u64s(vtbl_va),
            vtbl_va: bytes(vt_b),
        }
        if par_b is not None:
            d[parent_va] = bytes(par_b)
        return d

    # 1. Normal frame with wind (clamped step), v70, 2 instances (1 with f18&0x3c0), TLS hit
    sb = bytearray(0xD0)
    struct.pack_into("<I", sb, 0x10, 2)
    struct.pack_into("<Q", sb, 0x18, inst_arr)
    struct.pack_into("<I", sb, 0x20, 0x1000)
    struct.pack_into("<Q", sb, 0x28, world_va)
    struct.pack_into("<I", sb, 0x48, 0x00000000)
    struct.pack_into("<Q", sb, 0x50, p50_va)
    struct.pack_into("<f", sb, 0x74, 1.0)
    struct.pack_into("<f", sb, 0x84, 2.0)
    struct.pack_into("<f", sb, 0x94, 3.0)
    struct.pack_into("<3f", sb, 0xa4, 0.5, -0.25, 1.5)
    struct.pack_into("<3f", sb, 0xb0, 0.1, 0.2, 0.3)
    struct.pack_into("<Q", sb, 0xc0, wind_mgr)

    ib = bytearray(2 * 0x48)
    struct.pack_into("<Q", ib, 0x00, 0x06450000)
    struct.pack_into("<I", ib, 0x18, 0x00000040) # hits 0x3c0 -> calls 0x02f60ba0
    struct.pack_into("<Q", ib, 0x28, 0x06460000)
    struct.pack_into("<i", ib, 0x30, 0)
    struct.pack_into("<Q", ib, 0x48 + 0x00, 0x06451000)
    struct.pack_into("<I", ib, 0x48 + 0x18, 0x00200000)
    struct.pack_into("<Q", ib, 0x48 + 0x28, 0x06461000)
    struct.pack_into("<i", ib, 0x48 + 0x30, 1)

    wmb = bytearray(0x2220)
    struct.pack_into("<I", wmb, 0x20, 2)
    struct.pack_into("<Q", wmb, 0x28, wind_arr)
    struct.pack_into("<I", wmb, 0x2214, 0)

    h.run_both(
        pc=0x02f5f500,
        x_in={0: self_va, 1: 0, 2: 0},
        s_in={0: 1.0 / 30.0},
        mem_init=base_mem(sb, ib, wmb),
        check_ranges=[(self_va, 0xD0), (arr_buf, 16)],
        stubs=make_stubs(tls_val=2, core_num=0, own_cap=True),
        label="02f5f500/normal_wind_clamped",
    )

    # 2. Normal frame with parent != 0, GetCurrentCoreNumber fallback, debug bit 24, non-owned cap
    pb = bytearray(0xD0)
    struct.pack_into("<3f", pb, 0x98, 0.05, -0.02, 0.01)
    wmb2 = bytearray(wmb)
    struct.pack_into("<I", wmb2, 0x2214, (1 << 24) | (1 << 21))
    h.run_both(
        pc=0x02f5f500,
        x_in={0: self_va, 1: 0, 2: parent_va},
        s_in={0: 1.0 / 30.0},
        mem_init=base_mem(sb, ib, wmb2, pb),
        check_ranges=[(self_va, 0xD0)],
        stubs=make_stubs(tls_val=0, core_num=1, own_cap=False),
        label="02f5f500/parent_debug_core_fallback",
    )

    # 3. Identity fallback (p50==0), bit 4 of 0x4a set (zero wind tgt), early-out w20 > 0x5000
    sb3 = bytearray(sb)
    struct.pack_into("<Q", sb3, 0x50, 0)
    sb3[0x4a] = 0x10
    h.run_both(
        pc=0x02f5f500,
        x_in={0: self_va, 1: 0, 2: 0},
        s_in={0: 1.0 / 60.0},
        mem_init=base_mem(sb3, ib, wmb),
        check_ranges=[(self_va, 0xD0)],
        stubs=make_stubs(tls_val=1, core_num=0),
        label="02f5f500/no_p50_zero_wind",
    )

    # 4. 30-step settle loop (self+0x49 bit 6 set!)
    sb4 = bytearray(sb)
    struct.pack_into("<I", sb4, 0x10, 1)
    struct.pack_into("<I", sb4, 0x48, 0x00004000) # bit 14 == byte 0x49 bit 6
    struct.pack_into("<Q", sb4, 0xc0, 0) # no wind
    ib4 = bytearray(0x48)
    struct.pack_into("<Q", ib4, 0x00, 0x06450000)
    struct.pack_into("<I", ib4, 0x18, 0x00) # skip inner loop in 02f5edb0 cleanly
    h.run_both(
        pc=0x02f5f500,
        x_in={0: self_va, 1: 1, 2: 0},
        s_in={0: 1.0 / 30.0},
        mem_init=base_mem(sb4, ib4, wmb),
        check_ranges=[(self_va, 0xD0)],
        stubs=make_stubs(tls_val=1, core_num=0),
        label="02f5f500/settle_30_steps",
    )

    # 5. Early-out: w20 > 0x5000
    sb5 = bytearray(sb)
    struct.pack_into("<I", sb5, 0x20, 0x5001)
    h.run_both(
        pc=0x02f5f500,
        x_in={0: self_va, 1: 0, 2: 0},
        s_in={0: 1.0 / 30.0},
        mem_init=base_mem(sb5, ib, wmb),
        check_ranges=[(self_va, 0xD0)],
        stubs=make_stubs(tls_val=1, core_num=0),
        label="02f5f500/early_out_20_hi",
    )
    print("  [PASS] 0x02f5f500 (5 cases incl. 30-step settle loop, 0-ULP bit-exact)")


# ============================================================================
# 6. Tests for 0x02f5ec70 (PhiveCloth Step Wrapper — full integrated chain!)
# ============================================================================

def test_02f5ec70(h: Harness):
    self_va   = HEAP_BASE + 0x100
    parent_va = HEAP_BASE + 0x200
    mgr_va    = HEAP_BASE + 0x300
    mgr8_va   = HEAP_BASE + 0x320
    ctx_va    = HEAP_BASE + 0x340
    hcl_ctx   = HEAP_BASE + 0x400
    world_va  = HEAP_BASE + 0x480
    inst_arr  = HEAP_BASE + 0x500
    hk_alloc  = HEAP_BASE + 0x600
    arr_buf   = HEAP_BASE + 0x680

    def s_tls(ctx: StubCtx, _a):
        ctx.set_x(0, 1)

    def s_c9c0(ctx: StubCtx, _a):
        ctx.wr(ctx.get_x(1), struct.pack("<QII", arr_buf, 0, 1))
        ctx.log.append(("c9c0",))

    def s_97330(ctx: StubCtx, _a):
        ctx.log.append(("97330", ctx.get_x(0), ctx.get_x(1), f32_bits(ctx.get_s(0))))

    def s_71390(ctx: StubCtx, _a):
        ctx.log.append(("71390", ctx.get_x(1), ctx.get_x(3)))

    def s_fe70(ctx: StubCtx, _a):
        ctx.log.append(("fe70", ctx.get_x(0), ctx.get_x(1), ctx.get_x(3)))

    def s_fa00(ctx: StubCtx, _a):
        sstr_va = ctx.get_x(1)
        vt, buf_va, cap = struct.unpack("<QQI", ctx.rd(sstr_va, 20))
        b0 = ctx.rd(buf_va, 1)[0]
        bend = ctx.rd(buf_va + 0x3ff, 1)[0]
        ctx.log.append(("fa00", ctx.get_x(0), sstr_va, vt, buf_va, cap, b0, bend, ctx.get_x(2), ctx.get_x(3), f32_bits(ctx.get_s(0))))

    stubs = {
        0x0320e5c0: s_tls,
        0x02f6c9c0: s_c9c0,
        0x03097330: s_97330,
        0x02f71390: s_71390,
        0x02f5fe70: s_fe70,
        0x02f5fa00: s_fa00,
    }

    sb = bytearray(0xD0)
    struct.pack_into("<I", sb, 0x10, 1)
    struct.pack_into("<Q", sb, 0x18, inst_arr)
    struct.pack_into("<I", sb, 0x20, 0x100)
    struct.pack_into("<Q", sb, 0x28, world_va)
    struct.pack_into("<I", sb, 0x48, 0)
    struct.pack_into("<f", sb, 0x74, 2.0)
    struct.pack_into("<f", sb, 0x84, -1.0)
    struct.pack_into("<f", sb, 0x94, 0.5)

    ib = bytearray(0x48)
    struct.pack_into("<Q", ib, 0x00, 0x06450000)
    struct.pack_into("<I", ib, 0x18, 0x01)
    struct.pack_into("<f", ib, 0x1c, 0.75)
    struct.pack_into("<I", ib, 0x20, 5)

    cx_b = bytearray(0x60)
    struct.pack_into("<Q", cx_b, 0x38, hcl_ctx)

    mem_base = {
        0x04a9eb48: pack_u64s(mgr_va),
        0x04a73910: pack_u32s(3),
        0x04216520: pack_u64s(hk_alloc),
        mgr_va: pack_u64s(0, mgr8_va),
        mgr8_va: pack_u64s(0, ctx_va),
        ctx_va: bytes(cx_b),
        self_va: bytes(sb),
        parent_va: bytes(0x80),
        inst_arr: bytes(ib),
    }

    for pname, pval in [("no_parent", 0), ("with_parent", parent_va)]:
        h.run_both(
            pc=0x02f5ec70,
            x_in={0: self_va, 1: 99, 2: pval},
            s_in={0: 1.0 / 30.0},
            mem_init=mem_base,
            check_ranges=[(self_va, 0xD0), (inst_arr, 0x48)],
            stubs=stubs,
            label=f"02f5ec70/{pname}",
        )
    print("  [PASS] 0x02f5ec70 (2 end-to-end cases, 0-ULP bit-exact)")


# ============================================================================
# 7. Tests for 0x02f41180 (Phive/Anim event track trigger processor)
# ============================================================================

def test_02f41180(h: Harness):
    self_va  = HEAP_BASE + 0x100
    s10_va   = HEAP_BASE + 0x140
    s10_8_va = HEAP_BASE + 0x180
    arg1_va  = HEAP_BASE + 0x200
    a1_8_va  = HEAP_BASE + 0x240
    arg2_va  = HEAP_BASE + 0x400
    arg3_va  = HEAP_BASE + 0x500
    obj_va   = HEAP_BASE + 0x600
    vtbl_va  = HEAP_BASE + 0x680
    x23_va   = HEAP_BASE + 0x800
    x21_va   = HEAP_BASE + 0x900
    rec_hdr  = HEAP_BASE + 0x940
    x27_va   = HEAP_BASE + 0xA00
    trk_arr  = HEAP_BASE + 0xB00
    str_base = HEAP_BASE + 0x1000
    key_base = HEAP_BASE + 0x1400
    slot_arr = HEAP_BASE + 0x1800
    ev_pool  = HEAP_BASE + 0x2000
    ev_mgr   = HEAP_BASE + 0x2800
    STUB_C8  = STUB_BASE + 0x200

    # Track names: 1 invalid prefix, 1 wrong suffix, 1 hold filtered out, 1 hold active, 1 trigger active
    names = [
        b"OTHER_Track_Frame\x00",
        b"AS_H_BadSuffix_End\x00",
        b"AS_H_Filtered_Frame\x00",
        b"AS_H_Sub_Hold_Frame\x00",
        b"AS_T_Step_Trig_Frame\x00",
    ]
    mem = {}
    name_vas = []
    cur_s = str_base
    for nm in names:
        # Format: 2-byte length header + null-terminated string (name_va = raw + 2)
        mem[cur_s] = struct.pack("<H", len(nm) - 1) + nm
        name_vas.append(cur_s)
        cur_s += 0x40

    # Keyframes:
    # Track 3 (hold): 2 pairs = (2.0, 5.0) and (8.0, 12.0) -> 4 floats
    # Track 4 (trig): 3 keys = 1.0, 4.5, 9.0 -> 3 floats
    k_hold_va = key_base
    k_trig_va = key_base + 0x40
    mem[k_hold_va] = pack_f32s(2.0, 5.0, 8.0, 12.0)
    mem[k_trig_va] = pack_f32s(1.0, 4.5, 9.0)

    trk_b = bytearray(len(names) * 0x40)
    for i, nva in enumerate(name_vas):
        struct.pack_into("<Q", trk_b, i * 0x40 + 0x00, nva)
    struct.pack_into("<QI", trk_b, 3 * 0x40 + 0x08, k_hold_va, 4)
    struct.pack_into("<QI", trk_b, 4 * 0x40 + 0x08, k_trig_va, 3)

    x27_b = bytearray(0x60)
    struct.pack_into("<Q", x27_b, 0x30, trk_arr)
    struct.pack_into("<H", x27_b, 0x4e, len(names))

    self_b = bytearray(0x20)
    struct.pack_into("<Q", self_b, 0x10, s10_va)
    s10_b = bytearray(0x20)
    struct.pack_into("<Q", s10_b, 0x08, s10_8_va)
    s10_8_b = bytearray(0x30)
    struct.pack_into("<i", s10_8_b, 0x08, 0x10)
    struct.pack_into("<i", s10_8_b, 0x24, 0x20)

    arg1_b = bytearray(0x20)
    struct.pack_into("<Q", arg1_b, 0x08, a1_8_va)
    a1_8_b = bytearray(0x140)
    struct.pack_into("<Q", a1_8_b, 0x30, obj_va)
    struct.pack_into("<Q", a1_8_b, 0x98, x23_va)
    # Bitmask at +0xfc: allow ev_id 1 and 2, block ev_id 0 ("Filtered")
    struct.pack_into("<I", a1_8_b, 0xfc, 0b110)

    arg2_b = bytearray(0x80)
    struct.pack_into("<f", arg2_b, 0x54, 0.85)
    arg2_b[0x7a] = 0x08 # enable bitmask filter 0x02f384e0

    arg3_b = bytearray(0x40)
    struct.pack_into("<f", arg3_b, 0x04, 1.5)
    struct.pack_into("<f", arg3_b, 0x0c, 0.25)
    struct.pack_into("<f", arg3_b, 0x14, 10.0)
    struct.pack_into("<H", arg3_b, 0x30, 7)

    vt_b = bytearray(0xD0)
    struct.pack_into("<Q", vt_b, 0xc8, STUB_C8)

    x23_b = bytearray(0xC0)
    struct.pack_into("<I", x23_b, 0x80, 16)
    struct.pack_into("<Q", x23_b, 0x88, slot_arr)
    struct.pack_into("<I", x23_b, 0xb0, 0)

    mem.update({
        0x04a9e948: pack_u64s(ev_mgr), # GOT 0x42d4110 -> 0x4a9e948
        self_va: bytes(self_b), s10_va: bytes(s10_b), s10_8_va: bytes(s10_8_b),
        arg1_va: bytes(arg1_b), a1_8_va: bytes(a1_8_b),
        arg2_va: bytes(arg2_b), arg3_va: bytes(arg3_b),
        obj_va: pack_u64s(vtbl_va), vtbl_va: bytes(vt_b),
        x23_va: bytes(x23_b), x27_va: bytes(x27_b), trk_arr: bytes(trk_b),
    })

    def make_stubs(intervals, alloc_fail=False):
        alloc_idx = [0]

        def s_c8(ctx: StubCtx, _a):
            ctx.log.append(("c8", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, x27_va)

        def s_9500(ctx: StubCtx, _a):
            ctx.log.append(("9500", ctx.get_x(0)))
            ctx.set_x(0, x21_va)

        def s_8e80(ctx: StubCtx, _a):
            ctx.log.append(("8e80", ctx.get_x(0), ctx.get_x(1),
                            f32_bits(ctx.get_s(0)), f32_bits(ctx.get_s(1)),
                            f32_bits(ctx.get_s(2)), f32_bits(ctx.get_s(3))))
            ctx.set_x(0, rec_hdr)

        def s_b260(ctx: StubCtx, _a):
            iv_va = ctx.get_x(1)
            for i, (a, b) in enumerate(intervals):
                ctx.wr(iv_va + i * 8, pack_f32s(a, b))
            ctx.log.append(("b260", ctx.get_x(0), ctx.get_x(2)))
            ctx.set_x(0, len(intervals))

        def s_35d0(ctx: StubCtx, _a):
            raw = ctx.rd(ctx.get_x(1), 32).split(b"\x00")[0]
            ctx.log.append(("35d0", ctx.get_x(0), raw, ctx.get_x(2), ctx.get_x(3)))
            if raw == b"Filtered":
                ctx.set_x(0, 0)
            elif raw == b"Sub_Hold":
                ctx.set_x(0, 1)
            else:
                ctx.set_x(0, 2)

        def s_alloc(tag):
            def _fn(ctx: StubCtx, _a):
                ctx.log.append((tag, ctx.get_x(0)))
                if alloc_fail:
                    ctx.set_x(0, 0)
                    return
                va = ev_pool + alloc_idx[0] * 0x40
                alloc_idx[0] += 1
                ctx.set_x(0, va)
            return _fn

        def s_1ca0(ctx: StubCtx, _a):
            sstr = ctx.get_x(1)
            buf_va = struct.unpack("<Q", ctx.rd(sstr + 8, 8))[0]
            nm = ctx.rd(buf_va, 32).split(b"\x00")[0]
            slot = ctx.get_x(5)
            ctx.wr(slot + 0x30, bytes([0x2A]))
            ctx.log.append(("1ca0", ctx.get_x(0), nm, ctx.get_x(2), ctx.get_x(3), ctx.get_x(4), slot, ctx.get_x(6)))

        def s_92d0(ctx: StubCtx, _a):
            ev_b = ctx.rd(ctx.get_x(1), 0x20)
            ctx.log.append(("92d0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4), ev_b))

        def s_8f70(ctx: StubCtx, _a):
            ev_b = ctx.rd(ctx.get_x(1), 0x20)
            ctx.log.append(("8f70", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ev_b))

        return {
            STUB_C8:    s_c8,
            0x02f29500: s_9500,
            0x02f28e80: s_8e80,
            0x02f3b260: s_b260,
            0x02f335d0: s_35d0,
            0x02f296c0: s_alloc("96c0"),
            0x02f295e0: s_alloc("95e0"),
            0x02f41ca0: s_1ca0,
            0x02f292d0: s_92d0,
            0x02f28f70: s_8f70,
        }

    # Case 1: 2 intervals hitting BOTH hold_flag=1 (4.5 in [2,5]), hold_flag=0 ([7,13] straddles [8,12]),
    # and trigger keys (4.5 and 9.0, while 1.0 is skipped)
    # Note: reset alloc_idx per side by creating fresh stub closures inside run_both!
    # Wait: run_both reuses the SAME stubs dict for Unicorn AND C, so stateful alloc_idx must be reset!
    # Let's index ev_pool deterministically from [x23+0xb0] instead of closure counter!
    def make_stateless_stubs(intervals, alloc_fail=False):
        st = make_stubs(intervals, alloc_fail=alloc_fail)
        def _stateless_alloc(tag):
            def _fn(ctx: StubCtx, _a):
                x23 = ctx.get_x(0)
                idx = struct.unpack("<I", ctx.rd(x23 + 0xb0, 4))[0]
                ctx.log.append((tag, x23, idx))
                ctx.set_x(0, 0 if alloc_fail else (ev_pool + idx * 0x40))
            return _fn
        st[0x02f296c0] = _stateless_alloc("96c0")
        st[0x02f295e0] = _stateless_alloc("95e0")
        return st

    def s_memcpy(ctx: StubCtx, _a):
        dst, src, n = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
        if n > 0:
            ctx.wr(dst, ctx.rd(src, n))

    h.run_both(
        pc=0x02f41180,
        x_in={0: self_va, 1: arg1_va, 2: arg2_va, 3: arg3_va, 4: 1},
        s_in={},
        mem_init=mem,
        check_ranges=[(x21_va, 8), (x23_va, 0xC0), (ev_pool, 0x200), (slot_arr, 0x200)],
        stubs=make_stateless_stubs([(1.0, 4.5), (7.0, 13.0)]),
        uc_only_stubs={0x0320e430: s_memcpy},
        label="02f41180/full_hold_and_trigger",
    )

    # Case 2: alloc failure returns cleanly
    h.run_both(
        pc=0x02f41180,
        x_in={0: self_va, 1: arg1_va, 2: arg2_va, 3: arg3_va, 4: 0},
        s_in={},
        mem_init=mem,
        check_ranges=[(x21_va, 8), (x23_va, 0xC0)],
        stubs=make_stateless_stubs([(1.0, 4.5)], alloc_fail=True),
        uc_only_stubs={0x0320e430: s_memcpy},
        label="02f41180/alloc_fail",
    )

    # Case 3: 0 intervals (still increments counters at x21 / x21+4!)
    h.run_both(
        pc=0x02f41180,
        x_in={0: self_va, 1: arg1_va, 2: arg2_va, 3: arg3_va, 4: 0},
        s_in={},
        mem_init=mem,
        check_ranges=[(x21_va, 8)],
        stubs=make_stateless_stubs([]),
        uc_only_stubs={0x0320e430: s_memcpy},
        label="02f41180/zero_intervals",
    )
    print("  [PASS] 0x02f41180 (3 cases covering hold/trigger/filter/alloc-fail, 0-ULP bit-exact)")


def test_03097320(h: Harness):
    def s_97330(ctx: StubCtx, _a):
        ctx.log.append(("97330", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), f32_bits(ctx.get_s(0))))

    for i, (w, c, dt) in enumerate([
        (HEAP_BASE + 0x100, HEAP_BASE + 0x200, 1.0 / 30.0),
        (HEAP_BASE + 0x400, HEAP_BASE + 0x800, 1.0 / 60.0),
    ]):
        h.run_both(
            pc=0x03097320,
            x_in={0: w, 1: c, 2: 0xDEAD},
            s_in={0: dt},
            mem_init={},
            check_ranges=[],
            stubs={0x03097330: s_97330},
            label=f"03097320/case_{i}",
        )
    print("  [PASS] 0x03097320 (2 cases, bit-exact)")


# ============================================================================
# 8. Tests for 0x02f25930 (Phive/Anim root-motion delta evaluator)
# ============================================================================

def test_02f25930(h: Harness):
    rng = random.Random(2308)
    self_va  = HEAP_BASE + 0x100
    arg1_va  = HEAP_BASE + 0x200
    vtbl_va  = HEAP_BASE + 0x240
    arg2_va  = HEAP_BASE + 0x380
    arg3_va  = HEAP_BASE + 0x400
    out_vel  = HEAP_BASE + 0x480
    out_ang  = HEAP_BASE + 0x4A0
    res_anim = HEAP_BASE + 0x500
    ba_arr   = HEAP_BASE + 0x600
    base_val = HEAP_BASE + 0x700
    crv_arr  = HEAP_BASE + 0x800
    res_bone = HEAP_BASE + 0xA00
    str_va   = HEAP_BASE + 0xB00
    STUB_C8  = STUB_BASE + 0x300
    STUB_70  = STUB_BASE + 0x310
    STUB_D0  = STUB_BASE + 0x320

    def s_sinf(ctx: StubCtx, _a):
        ctx.set_s(0, LIBM.sinf(ctypes.c_float(ctx.get_s(0))))

    def s_cosf(ctx: StubCtx, _a):
        ctx.set_s(0, LIBM.cosf(ctypes.c_float(ctx.get_s(0))))

    def make_stubs(has_byaml=False, found_bone=True, use_bind=True, curve_seed=1):
        def s_c8(ctx: StubCtx, _a):
            ctx.set_x(0, res_anim)

        def s_70(ctx: StubCtx, _a):
            ctx.set_x(0, str_va + (0x42 if found_bone else 0x82))

        def s_d0(ctx: StubCtx, _a):
            ctx.set_x(0, res_bone if use_bind else 0)

        def s_bf60(ctx: StubCtx, _a):
            ctx.wr(ctx.get_x(1), pack_u64s(0x06401111, 0x06402222))
            ctx.set_x(0, 1 if has_byaml else 0)

        def s_c6e0(ctx: StubCtx, _a):
            idx = ctx.get_x(2)
            vals = [1.25, 0.75, 2.5]
            ctx.wr(ctx.get_x(1), pack_f32s(vals[idx % 3]))

        def s_fa50(ctx: StubCtx, _a):
            crv = ctx.get_x(0)
            fr = ctx.get_s(0)
            ci = (crv - crv_arr) // 0x30
            # Deterministic smooth curve value
            val = f32(math.sin(fr * 0.37 + (ci + curve_seed) * 1.13) * (1.5 if ci < 3 else 0.7))
            ctx.set_s(0, val)

        return {
            STUB_C8:    s_c8,
            STUB_70:    s_70,
            STUB_D0:    s_d0,
            0x02b7bf60: s_bf60,
            0x02b7c6e0: s_c6e0,
            0x0294fa50: s_fa50,
            0x0320e580: s_sinf,
            0x0320e590: s_cosf,
        }

    # Build 6 curves targeting pos.x/y/z (offsets 0x10,0x14,0x18) and rot.x/y/z (0x20,0x24,0x28)
    crv_b = bytearray(6 * 0x30)
    for ci, off in enumerate([0x10, 0x14, 0x18, 0x20, 0x24, 0x28]):
        struct.pack_into("<I", crv_b, ci * 0x30 + 0x14, off)

    # Strings: anim_name at +0, bone0="Other" at +0x20, bone1="Root" at +0x40, missing="None" at +0x80
    str_mem = {
        str_va + 0x00: b"\x04\x00Anim\x00",
        str_va + 0x20: b"\x05\x00Other\x00",
        str_va + 0x40: b"\x04\x00Root\x00",
        str_va + 0x80: b"\x04\x00None\x00",
    }

    vt_b = bytearray(0xE0)
    struct.pack_into("<Q", vt_b, 0x70, STUB_70)
    struct.pack_into("<Q", vt_b, 0xc8, STUB_C8)
    struct.pack_into("<Q", vt_b, 0xd0, STUB_D0)

    rb_b = bytearray(0x70)
    struct.pack_into("<I", rb_b, 0x34, 0x3000)
    struct.pack_into("<3f", rb_b, 0x38, 1.0, 1.0, 1.0)
    struct.pack_into("<4f", rb_b, 0x44, 0.1, 0.2, 0.3, 1.0)
    struct.pack_into("<3f", rb_b, 0x54, 0.5, -0.5, 0.25)

    ba_b = bytearray(2 * 0x38)
    struct.pack_into("<Q", ba_b, 0x00, str_va + 0x20)
    struct.pack_into("<Q", ba_b, 0x38 + 0x00, str_va + 0x40)
    struct.pack_into("<Q", ba_b, 0x38 + 0x08, crv_arr)
    struct.pack_into("<Q", ba_b, 0x38 + 0x10, base_val)
    struct.pack_into("<I", ba_b, 0x38 + 0x28, 0x38) # bits 3|4|5 set -> read from base_val
    ba_b[0x38 + 0x2e] = 6

    ra_b = bytearray(0x60)
    struct.pack_into("<Q", ra_b, 0x08, str_va + 0x00)
    struct.pack_into("<Q", ra_b, 0x28, ba_arr)
    struct.pack_into("<H", ra_b, 0x4c, 2)

    bval_b = pack_f32s(1, 1, 1,  0.2, -0.3, 0.4, 1.0,  1.0, 2.0, 3.0)

    # Comprehensive test cases across all flag bits and frame-selection paths
    cases = [
        # (name, flags, cur_f, prev_f_or_None, end_f, has_byaml, found_bone, use_bind, ba_flags)
        ("missing_bone",      0x003, 5.0, None, 30.0, False, False, True,  0x38),
        ("normal_fwd",        0x003, 5.5, 4.5,  30.0, True,  True,  True,  0x38),
        ("wrapped_fwd",       0x003, 1.2, 28.5, 30.0, True,  True,  True,  0x38),
        ("wrapped_rev",       0x403, 28.5, 1.2, 30.0, False, True,  True,  0x00),
        ("wrapped_fwd_mir",   0x013, 1.2, 28.5, 30.0, False, True,  False, 0x00),
        ("wrapped_rev_mir",   0x413, 28.5, 1.2, 30.0, True,  True,  True,  0x18),
        ("flag4_fwd",         0x007, 5.0, None, 30.0, False, True,  True,  0x28),
        ("flag4_rev",         0x407, 5.0, None, 30.0, False, True,  True,  0x38),
        ("flag200_fwd",       0x203, 6.0, None, 30.0, False, True,  True,  0x38),
        ("flag200_rev",       0x603, 6.0, None, 30.0, False, True,  True,  0x38),
        ("normal_no_prev",    0x003, 7.0, None, 30.0, False, True,  True,  0x38),
        ("rev_no_prev",       0x403, 7.0, None, 30.0, False, True,  True,  0x38),
        ("bnd_flag80_fwd",    0x083, 0.5, None, 30.0, False, True,  True,  0x38),
        ("bnd_flag80_rev",    0x483, 29.5, None, 30.0, False, True, True,  0x38),
        ("bnd_flag100_fwd",   0x103, 0.5, None, 30.0, False, True,  True,  0x38),
        ("bnd_default_fwd",   0x003, 0.5, None, 30.0, False, True,  True,  0x38),
        ("bnd_default_rev",   0x403, 29.5, None, 30.0, False, True, True,  0x38),
        ("vel_only",          0x001, 5.5, 4.5,  30.0, False, True,  True,  0x38),
        ("ang_only",          0x002, 5.5, 4.5,  30.0, False, True,  True,  0x38),
        ("neither_out",       0x000, 5.5, 4.5,  30.0, False, True,  True,  0x38),
    ]

    for idx, (name, fl, cf, pf, ef, has_byaml, found, use_bind, ba_fl) in enumerate(cases):
        sb = bytearray(0x40)
        struct.pack_into("<hh", sb, 0x08, 0, 1)
        struct.pack_into("<Q", sb, 0x28, 0x06401234 if has_byaml else 0)

        a2 = bytearray(0x40)
        struct.pack_into("<f", a2, 0x04, cf)
        struct.pack_into("<H", a2, 0x18, 2)
        struct.pack_into("<f", a2, 0x1c, f32(rng.uniform(0.5, 2.0)))
        struct.pack_into("<f", a2, 0x2c, ef)

        a3 = bytearray(0x40)
        if pf is not None:
            struct.pack_into("<f", a3, 0x04, pf)

        ba_cur = bytearray(ba_b)
        struct.pack_into("<I", ba_cur, 0x38 + 0x28, ba_fl)

        mem = dict(str_mem)
        mem.update({
            self_va: bytes(sb),
            arg1_va: pack_u64s(vtbl_va),
            vtbl_va: bytes(vt_b),
            arg2_va: bytes(a2),
            arg3_va: bytes(a3),
            res_anim: bytes(ra_b),
            ba_arr: bytes(ba_cur),
            base_val: bval_b,
            crv_arr: bytes(crv_b),
            res_bone: bytes(rb_b),
        })

        h.run_both(
            pc=0x02f25930,
            x_in={
                0: self_va, 1: arg1_va, 2: arg2_va,
                3: arg3_va if pf is not None else 0,
                4: out_vel, 5: out_ang, 6: fl,
            },
            s_in={0: f32(rng.uniform(0.2, 3.0)), 1: f32(rng.uniform(0.2, 3.0))},
            mem_init=mem,
            check_ranges=[(out_vel, 12), (out_ang, 12)],
            stubs=make_stubs(has_byaml=has_byaml, found_bone=found, use_bind=use_bind, curve_seed=idx + 1),
            label=f"02f25930/{name}",
            check_call_log=False, # sinf/cosf call order matches math; outputs checked bit-exact
        )
    print(f"  [PASS] 0x02f25930 ({len(cases)} cases covering all branches & Euler XYZ, 0-ULP bit-exact)")


def test_02f5f500_stack_hkarray(main_nso: Path, td: Path):
    """Wave E: Verify cnt==1 Player cloth uses stack-allocated hkArray (0 Havok heap alloc/free calls)."""
    lib_s = compile_host_lib(td, extra_defs=["-DT23_PHIVE_STACK_HKARRAY_TEST"], name="libt23_stack_hkarray.dylib")
    h_s = Harness(main_nso, lib_s)

    self_va  = HEAP_BASE + 0x100
    mgr_va   = HEAP_BASE + 0x300
    mgr8_va  = HEAP_BASE + 0x320
    ctx_va   = HEAP_BASE + 0x340
    hcl_ctx  = HEAP_BASE + 0x400
    world_va = HEAP_BASE + 0x480
    inst_arr = HEAP_BASE + 0x500
    ci_ptr   = HEAP_BASE + 0x700
    hk_alloc = HEAP_BASE + 0x3800
    arr_buf  = HEAP_BASE + 0x3900

    # Track calls per run (run_both runs Unicorn first, then HLE second -> log entries accumulate in lists)
    run_calls = [[], []]
    run_idx = [-1]

    def s_tls(ctx: StubCtx, _a):
        run_idx[0] += 1
        ctx.set_x(0, 0)

    def s_core(ctx: StubCtx, _a):
        ctx.set_x(0, 0)

    def s_c9c0(ctx: StubCtx, _a):
        run_calls[run_idx[0]].append(("c9c0",))
        ctx.wr(ctx.get_x(1), struct.pack("<QII", arr_buf, 0, 1))

    def s_71390(ctx: StubCtx, _a):
        run_calls[run_idx[0]].append(("71390",))

    def s_97330(ctx: StubCtx, _a):
        arr_va = ctx.get_x(2)
        m_data, m_size, m_cap = struct.unpack("<QII", ctx.rd(arr_va, 16))
        elem0 = struct.unpack("<Q", ctx.rd(m_data, 8))[0]
        run_calls[run_idx[0]].append(("97330", ctx.get_x(0), ctx.get_x(1), arr_va, m_data, m_size, m_cap, elem0, f32_bits(ctx.get_s(0))))

    def s_60ba0(ctx: StubCtx, _a):
        run_calls[run_idx[0]].append(("60ba0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))

    sb = bytearray(0xD0)
    struct.pack_into("<I", sb, 0x10, 1)         # cnt == 1 (Player cloth!)
    struct.pack_into("<Q", sb, 0x18, inst_arr)
    struct.pack_into("<I", sb, 0x20, 0x1000)
    struct.pack_into("<Q", sb, 0x28, world_va)
    struct.pack_into("<I", sb, 0x48, 0x00000000)

    inst_b = bytearray(0x48)
    struct.pack_into("<Q", inst_b, 0x00, ci_ptr)
    struct.pack_into("<I", inst_b, 0x18, 0x40)  # triggers post-step 0x02f60ba0 check

    cx_b = bytearray(0x60)
    struct.pack_into("<3Q", cx_b, 0x38, hcl_ctx, hcl_ctx + 0x10, hcl_ctx + 0x20)

    mem_init = {
        0x04a9eb48: pack_u64s(mgr_va),
        0x04a73910: pack_u32s(7),
        0x04216520: pack_u64s(hk_alloc),
        mgr_va: pack_u64s(0, mgr8_va),
        mgr8_va: pack_u64s(0, ctx_va),
        ctx_va: bytes(cx_b),
        self_va: bytes(sb),
        inst_arr: bytes(inst_b),
    }

    dt_val = f32(1.0 / 30.0)
    h_s.run_both(
        pc=0x02f5f500,
        x_in={0: self_va, 1: 0, 2: 0},
        s_in={0: dt_val},
        mem_init=mem_init,
        check_ranges=[(self_va, 0xD0), (inst_arr, 0x48)],
        stubs={0x0320e5c0: s_tls, 0x0320e5e0: s_core, 0x02f6c9c0: s_c9c0, 0x02f71390: s_71390, 0x03097330: s_97330, 0x02f60ba0: s_60ba0},
        label="02f5f500/wave_e_stack_hkarray",
        check_call_log=False,
    )
    uc_c, hle_c = run_calls[0], run_calls[1]
    assert any(x[0] == "c9c0" for x in uc_c) and any(x[0] == "71390" for x in uc_c)
    assert not any(x[0] in ("c9c0", "71390") for x in hle_c), f"HLE still called Havok alloc/free: {hle_c}"
    uc_step  = [x for x in uc_c  if x[0] == "97330"]
    hle_step = [x for x in hle_c if x[0] == "97330"]
    assert len(uc_step) == 1 and len(hle_step) == 1
    _, w, hc, arr_va, m_data, m_size, m_cap, elem0, dt_b = hle_step[0]
    assert (w, hc, m_size, elem0, dt_b) == (uc_step[0][1], uc_step[0][2], uc_step[0][5], uc_step[0][7], uc_step[0][8])
    assert m_data == arr_va + 0x10 and m_cap == 0x80000001
    assert [x for x in hle_c if x[0] == "60ba0"] == [("60ba0", self_va, 0, 0x40)]
    print("  [PASS] 0x02f5f500 Wave E cnt==1 stack hkArray (Unicorn bit-exact, 0 Havok heap alloc/free, exact hclWorld::step inputs)")


# ============================================================================
# 9. Tests for 0x02f69bf0 (PhiveCloth wind update, Wave F Bomb #4)
# ============================================================================

def test_02f69bf0(h: Harness):
    rng = random.Random(2309)
    self_va   = HEAP_BASE + 0x100
    went_va   = HEAP_BASE + 0x200
    vela_va   = HEAP_BASE + 0x500
    velb_va   = HEAP_BASE + 0x520
    owner_va  = HEAP_BASE + 0x600
    p50_va    = HEAP_BASE + 0x700
    p28_va    = HEAP_BASE + 0x780
    p38_va    = HEAP_BASE + 0x800
    p38a_va   = HEAP_BASE + 0x820
    vobj_va   = HEAP_BASE + 0x840
    vtbl_va   = HEAP_BASE + 0x880
    rng_va    = HEAP_BASE + 0x980
    STUB_V70  = STUB_BASE + 0x420

    def s_tls(ctx: StubCtx, _a):
        ctx.set_x(0, rng_va)

    def s_powf(ctx: StubCtx, _a):
        ctx.set_s(0, LIBM.powf(ctypes.c_float(ctx.get_s(0)), ctypes.c_float(ctx.get_s(1))))

    def make_v70(mat12):
        def s_v70(ctx: StubCtx, _a):
            ctx.wr(ctx.get_x(1), pack_f32s(*mat12))
        return s_v70

    cases = [
        ("null_went",        False, (0, 0, 0),     (0, 0, 0),    (0, 0, 0),      0.0, 0.0, 0.0, 0.0, 1.0/30.0, 0, False),
        ("zero_vel_zero_w",  True,  (0, 0, 0),     (0, 0, 0),    (0, 0, 0),      1.0, 2.0, 0.5, 0.5, 1.0/30.0, 0, False),
        ("nonzero_owner_id", True,  (1.5,-0.5,2),  (0.5, 1.0,-1),(3.0,-1.0,2.0), 1.2, 0.8, 0.4, 0.6, 1.0/30.0, 1, False),
        ("nonzero_owner_xf", True,  (2.0, 0.5,-1), (0.0,-0.5, 1),(0.0, 4.0,-2.0), 2.5, 1.5, 0.7, 0.3, 1.0/30.0, 0, True),
        ("clamp_high_vel",   True,  (50, 20, -30), (10, -5, 5),  (5.0, 1.0, 1.0), 3.0, 2.0, 1.8, 1.5, 1.0/30.0, 1, True),
        ("neg_clamp_w168",   True,  (0.1, 0.2, 0), (0, 0, 0),    (1.0, 2.0, 3.0), 0.5, 0.4,-0.3, 0.2, 1.0/60.0, 0, True),
        ("fcvtzu_sat_one",   True,  (10, 0, 0),    (0, 0, 0),    (2.0, 0.0, 1.0), 1.0, 90.0, 0.5, 80.0, 1.0/30.0, 1, True),
        ("fcvtzu_neg_zero",  True,  (0.5, 0, 0),   (0, 0, 0),    (0.0, 0.0, 1.0), 1.0,-5.0, 0.5,-3.0, 1.0/30.0, 0, False),
        ("w5_mask_bits",     True,  (0.2, 0.1, 0), (0.3, 0, 0),  (-1.0, 0.5, 2.0), 0.7, 1.1, 0.2, 0.9, 1.0/30.0, 0xFE, True),
    ]
    for ri in range(16):
        cases.append((
            f"rand_{ri}", True,
            (rng.uniform(-4, 4), rng.uniform(-4, 4), rng.uniform(-4, 4)),
            (rng.uniform(-2, 2), rng.uniform(-2, 2), rng.uniform(-2, 2)),
            (rng.uniform(-5, 5), rng.uniform(-5, 5), rng.uniform(-5, 5)),
            rng.uniform(0.1, 3.0), rng.uniform(-1.0, 20.0),
            rng.uniform(-0.5, 1.5), rng.uniform(-1.0, 20.0),
            rng.choice([1.0/60.0, 1.0/30.0, 0.05]),
            rng.randint(0, 3), (ri % 2 == 0),
        ))

    for idx, (name, has_went, va, vb, wv, s9, s11, w168, s12e, dt, w5, has_owner_xf) in enumerate(cases):
        sb = bytearray(0x70)
        struct.pack_into("<I", sb, 0x44, rng.getrandbits(32))
        struct.pack_into("<I", sb, 0x48, rng.getrandbits(32))

        wb = bytearray(0x200)
        struct.pack_into("<f", wb, 0xc0, f32(s9))
        struct.pack_into("<f", wb, 0xe0, f32(s11))
        struct.pack_into("<3f", wb, 0x140, f32(wv[0]), f32(wv[1]), f32(wv[2]))
        struct.pack_into("<f", wb, 0x168, f32(w168))
        struct.pack_into("<f", wb, 0x188, f32(s12e))

        ob = bytearray(0x60)
        p50b = bytearray(0x40)
        p28b = bytearray(0x50)
        if has_owner_xf:
            struct.pack_into("<Q", ob, 0x50, p50_va)
            struct.pack_into("<Q", p50b, 0x28, p28_va)
            struct.pack_into("<Q", p28b, 0x38, p38_va)
        elif idx % 3 == 1:
            struct.pack_into("<Q", ob, 0x50, p50_va) # p50 non-null, p28 == 0

        vtb = bytearray(0x80)
        struct.pack_into("<Q", vtb, 0x70, STUB_V70)

        rng_state = [rng.getrandbits(32) | 1 for _ in range(4)]
        mat12 = [f32(rng.uniform(-1.5, 1.5)) for _ in range(12)]

        mem = {
            0x04a737f8: pack_u32s(11),              # *(u64*)0x042d2b68 -> TLS slot ptr
            0x041a9980: pack_f32s(rng.uniform(0.5, 2.0)),  # 0x02a01070 global scale
            self_va: bytes(sb),
            went_va: bytes(wb),
            vela_va: pack_f32s(*va),
            velb_va: pack_f32s(*vb),
            owner_va: bytes(ob),
            p50_va: bytes(p50b),
            p28_va: bytes(p28b),
            p38_va: pack_u64s(p38a_va),
            p38a_va: pack_u64s(vobj_va),
            vobj_va: pack_u64s(vtbl_va),
            vtbl_va: bytes(vtb),
            rng_va: pack_u32s(*rng_state),
        }

        h.run_both(
            pc=0x02f69bf0,
            x_in={0: self_va, 1: went_va if has_went else 0, 2: vela_va, 3: velb_va, 4: owner_va, 5: w5},
            s_in={0: f32(dt)},
            mem_init=mem,
            check_ranges=[(self_va, 0x70), (rng_va, 16)],
            stubs={0x0320e5c0: s_tls, 0x0320ec70: s_powf, STUB_V70: make_v70(mat12)},
            label=f"02f69bf0/{name}",
        )
    print(f"  [PASS] 0x02f69bf0 ({len(cases)} cases incl. null/zero/PRNG/fcvtzu/LUT/powf/owner-xf, 0-ULP bit-exact)")


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert main_nso.exists(), f"main NSO not found at {main_nso}"

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        n = lib.test_t23_count()
        pcs = [lib.test_t23_pc(i) for i in range(n)]
        print(f"Loaded game_hot_hle_t23_phive.c ({n} registered entries: {[hex(p) for p in pcs]})")
        assert 0x02f69bf0 in pcs, f"0x02f69bf0 missing from t23 table: {[hex(p) for p in pcs]}"

        h = Harness(main_nso, lib)
        test_02f831a0(h)
        test_02f518b0(h)
        test_02f5f360(h)
        test_02f5edb0(h)
        test_02f5f500(h)
        test_02f5ec70(h)
        test_03097320(h)
        test_02f41180(h)
        test_02f25930(h)
        test_02f69bf0(h)
        test_02f5f500_stack_hkarray(main_nso, Path(td))
        print(f"\nALL {h.passed} UNICORN ARM64 DIFFERENTIAL TESTS + WAVE E STACK HKARRAY TEST PASSED!")


if __name__ == "__main__":
    main()
