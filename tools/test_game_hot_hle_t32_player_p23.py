#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t32_player_p23.c (8 registered PCs):

   1. 0x010466a0: HumanBase P2/P3 material/bone param update (97i)
   2. 0x017d1f10: HumanModelComp::calcP3 effect / position updater (387i)
   3. 0x017d2810: HumanModelComp::calcP3 hand/equip visibility (170i)
   4. 0x017d2ac0: HumanModelComp::calcP3 BodyToCamera angle check (139i)
   5. 0x017d2cf0: HumanModelComp::calcP3 foot ground / Ankle_L IK (569i)
   6. 0x017d35e0: HumanBase::calcP3 3x leaf (-> 010470a0 -> 02662eb0)
   7. 0x01da97a0: Player::calcP2 ground wetness / shadow / state (327i)
   8. 0x02ab6ad0: ModelUnit bone-name search (31i)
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

extern const GameHotHleEntry *game_hot_hle_t32_player_p23_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t32_count(void) {
    uint32_t n = 0;
    game_hot_hle_t32_player_p23_entries(&n);
    return n;
}

uint32_t test_t32_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t32_player_p23_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t32_player_p23_entries(&n);
    for (uint32_t i = 0; i < n; i++) {
        if (e[i].guest_pc == pc) {
            e[i].fn(c);
            return 1;
        }
    }
    return 0;
}
"""


def compile_host_lib(tmp_dir: Path) -> ctypes.CDLL:
    harness_c = tmp_dir / "harness_t32.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt32_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t32_player_p23.c"),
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
    lib.test_t32_count.restype = ctypes.c_uint32
    lib.test_t32_pc.argtypes = [ctypes.c_uint32]
    lib.test_t32_pc.restype = ctypes.c_uint32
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


def u8(v: int) -> bytes:
    return struct.pack("<B", v & 0xFF)


def u16(v: int) -> bytes:
    return struct.pack("<H", v & 0xFFFF)


def u32(v: int) -> bytes:
    return struct.pack("<I", v & 0xFFFFFFFF)


def i32(v: int) -> bytes:
    return struct.pack("<i", v)


def u64(v: int) -> bytes:
    return struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF)


def f32(v: float) -> bytes:
    return struct.pack("<f", v)


class StubCtx:
    def __init__(self, get_x, set_x, get_q, set_q, get_s, set_s, get_s_bits, set_s_bits,
                 get_sp, get_lr, rd, wr, log):
        self.get_x = get_x
        self.set_x = set_x
        self.get_q = get_q
        self.set_q = set_q
        self.get_s = get_s
        self.set_s = set_s
        self.get_s_bits = get_s_bits
        self.set_s_bits = set_s_bits
        self.get_sp = get_sp
        self.get_lr = get_lr
        self.rd = rd
        self.wr = wr
        self.log = log


# Silent PLT stubs for libc functions executed inline in C HLE
def plt_memset_silent(ctx: StubCtx, _addr: int):
    dst = ctx.get_x(0)
    val = ctx.get_x(1) & 0xFF
    n   = ctx.get_x(2)
    if n > 0:
        ctx.wr(dst, bytes([val]) * n)
    ctx.set_x(0, dst)


def plt_memcpy_silent(ctx: StubCtx, _addr: int):
    dst = ctx.get_x(0)
    src = ctx.get_x(1)
    n   = ctx.get_x(2)
    if n > 0:
        ctx.wr(dst, ctx.rd(src, n))
    ctx.set_x(0, dst)


def plt_sqrtf_silent(ctx: StubCtx, _addr: int):
    val = ctx.get_s(0)
    if math.isnan(val) or val < 0.0:
        ctx.set_s_bits(0, 0x7FC00000)
    else:
        ctx.set_s(0, math.sqrt(val))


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
        off = va - MAIN_BASE
        return struct.unpack_from("<Q", self.main_img_clean, off)[0]

    def run_both(
        self,
        pc: int,
        x_in: dict[int, int] = None,
        q_in: dict[int, int] = None,
        mem_init: dict[int, bytes] = None,
        check_ranges: list[tuple[int, int]] = None,
        stubs: dict[int, callable] = None,
        uc_only_stubs: dict[int, callable] = None,
        check_x0: bool = False,
        check_s0: bool = False,
        check_s012: bool = False,
        label: str = "",
    ):
        x_in = x_in or {}
        q_in = q_in or {}
        mem_init = mem_init or {}
        check_ranges = check_ranges or []
        stubs = stubs or {}
        uc_only_stubs = uc_only_stubs or {}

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
        def uc_get_q(r): return self.mu.reg_read(UC_QREGS[r])
        def uc_set_q(r, v): self.mu.reg_write(UC_QREGS[r], v & ((1 << 128) - 1))
        def uc_get_s_bits(r): return self.mu.reg_read(UC_QREGS[r]) & 0xFFFFFFFF
        def uc_set_s_bits(r, u): self.mu.reg_write(UC_QREGS[r], u & 0xFFFFFFFF)
        def uc_get_s(r): return bits_f32(uc_get_s_bits(r))
        def uc_set_s(r, val): uc_set_s_bits(r, f32_bits(val))
        def uc_get_sp(): return self.mu.reg_read(UC_ARM64_REG_SP)
        def uc_get_lr(): return self.mu.reg_read(UC_ARM64_REG_X30)
        def uc_rd(a, sz): return bytes(self.mu.mem_read(a, sz))
        def uc_wr(a, b): self.mu.mem_write(a, b)

        uc_ctx = StubCtx(uc_get_x, uc_set_x, uc_get_q, uc_set_q,
                         uc_get_s, uc_set_s, uc_get_s_bits, uc_set_s_bits,
                         uc_get_sp, uc_get_lr, uc_rd, uc_wr, uc_log)

        all_uc_stubs = dict(stubs)
        all_uc_stubs.update(uc_only_stubs)
        hooks = []
        self.mu.ctl_remove_cache(pc, pc + 4)
        for s_addr, s_fn in all_uc_stubs.items():
            self.mu.ctl_remove_cache(s_addr, s_addr + 4)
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
            self.mu.reg_write(UC_QREGS[r], q_in.get(r, 0) & ((1 << 128) - 1))
        for reg, val in zip(UC_CALLEE_SAVED, callee_x_sentinels):
            self.mu.reg_write(reg, val)
        for reg, val in zip(UC_V_CALLEE, callee_v_sentinels):
            self.mu.reg_write(reg, val)
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)

        try:
            self.mu.emu_start(pc, RET_LR, timeout=5_000_000, count=200_000)
        finally:
            for h in hooks:
                self.mu.hook_del(h)
            for s_addr in all_uc_stubs:
                self.mu.ctl_remove_cache(s_addr, s_addr + 4)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_s0 = self.mu.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF
        uc_s012 = tuple(self.mu.reg_read(UC_QREGS[k]) & 0xFFFFFFFF for k in range(3))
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
            val_q = q_in.get(r, 0) & ((1 << 128) - 1)
            qb = val_q.to_bytes(16, "little")
            for k in range(16):
                c_cpu.v[r].b[k] = qb[k]
        for idx, val in enumerate(callee_x_sentinels):
            reg_num = (19 + idx) if idx < 11 else 30
            c_cpu.x[reg_num] = val
        for idx, val in enumerate(callee_v_sentinels):
            qb = val.to_bytes(16, "little")
            for k in range(16):
                c_cpu.v[8 + idx].b[k] = qb[k]

        c_log = []

        def c_get_x(r): return c_cpu.x[r]
        def c_set_x(r, v): c_cpu.x[r] = v & 0xFFFFFFFFFFFFFFFF
        def c_get_q(r): return int.from_bytes(bytes(c_cpu.v[r].b), "little")
        def c_set_q(r, v):
            qb = (v & ((1 << 128) - 1)).to_bytes(16, "little")
            for k in range(16):
                c_cpu.v[r].b[k] = qb[k]
        def c_get_s_bits(r): return struct.unpack_from("<I", bytes(c_cpu.v[r].b), 0)[0]
        def c_set_s_bits(r, u):
            b = struct.pack("<I", u & 0xFFFFFFFF) + b"\x00" * 12
            for k in range(16):
                c_cpu.v[r].b[k] = b[k]
        def c_get_s(r): return bits_f32(c_get_s_bits(r))
        def c_set_s(r, val): c_set_s_bits(r, f32_bits(val))
        def c_get_sp(): return c_cpu.sp
        def c_get_lr(): return c_cpu.x[30]
        def c_rd(a, sz): return ctypes.string_at(base_ptr + a, sz)
        def c_wr(a, b): ctypes.memmove(base_ptr + a, b, len(b))

        c_ctx = StubCtx(c_get_x, c_set_x, c_get_q, c_set_q,
                        c_get_s, c_set_s, c_get_s_bits, c_set_s_bits,
                        c_get_sp, c_get_lr, c_rd, c_wr, c_log)

        def _guest_cb(_cpu_ptr, target):
            fn = stubs.get(target)
            if fn is None:
                raise RuntimeError(f"Unexpected guest_call(0x{target:08x}) in {label}")
            fn(c_ctx, target)

        self._cb_ref = GUEST_CALL_CB(_guest_cb)
        self.lib.test_set_guest_callback(self._cb_ref)
        ok = self.lib.test_invoke(pc, ctypes.byref(c_cpu))
        assert ok == 1, f"PC 0x{pc:08x} not found in t32 table"

        c_x0 = c_cpu.x[0]
        c_s0 = struct.unpack_from("<I", bytes(c_cpu.v[0].b), 0)[0]
        c_s012 = tuple(struct.unpack_from("<I", bytes(c_cpu.v[k].b), 0)[0] for k in range(3))
        c_sp = c_cpu.sp
        c_mem = {a: ctypes.string_at(base_ptr + a, sz) for a, sz in check_ranges}

        for addr, orig in main_patches:
            ctypes.memmove(base_ptr + addr, orig, len(orig))

        # ---- 3. Assertions ----
        assert uc_sp == sp_init and c_sp == sp_init, (
            f"[{label}] SP mismatch: uc=0x{uc_sp:x} c=0x{c_sp:x} init=0x{sp_init:x}"
        )
        for idx, val in enumerate(callee_x_sentinels):
            reg_num = (19 + idx) if idx < 11 else 30
            assert c_cpu.x[reg_num] == val, (
                f"[{label}] C clobbered callee-saved x{reg_num}: 0x{c_cpu.x[reg_num]:x} != 0x{val:x}"
            )
        for idx, val in enumerate(callee_v_sentinels):
            got = int.from_bytes(bytes(c_cpu.v[8 + idx].b), "little")
            assert got == val, f"[{label}] C clobbered callee-saved v{8+idx}: 0x{got:x} != 0x{val:x}"

        if check_x0:
            assert uc_x0 == c_x0, f"[{label}] x0 mismatch: uc=0x{uc_x0:016x} c=0x{c_x0:016x}"
        if check_s0:
            assert uc_s0 == c_s0, f"[{label}] s0 mismatch: uc=0x{uc_s0:08x} ({bits_f32(uc_s0)}) c=0x{c_s0:08x} ({bits_f32(c_s0)})"
        if check_s012:
            for lane in range(3):
                assert uc_s012[lane] == c_s012[lane], (
                    f"[{label}] s{lane} 0-ULP mismatch: uc=0x{uc_s012[lane]:08x} ({bits_f32(uc_s012[lane])}) "
                    f"c=0x{c_s012[lane]:08x} ({bits_f32(c_s012[lane])})"
                )
        assert uc_log == c_log, (
            f"[{label}] call log mismatch:\n  UC: {uc_log}\n  C : {c_log}"
        )
        for a, sz in check_ranges:
            if uc_mem[a] != c_mem[a]:
                raise AssertionError(
                    f"[{label}] mem mismatch at 0x{a:08x}..0x{a+sz:08x}:\n"
                    f"  UC: {uc_mem[a].hex()}\n  C : {c_mem[a].hex()}"
                )
        self.passed += 1


# ============================================================================
# Helper: build a synthetic BCSV table + row in heap
# ============================================================================
def build_bcsv(base: int, cols: list[tuple[int, int]], row_bytes: bytes,
               flag_a: int = 0) -> tuple[dict[int, bytes], int]:
    """Build BCSV header at `base` and row right after columns.
    Returns (mem_init_dict, row_va).
    """
    hdr_sz = 0x0C if flag_a == 0 else 0x1C
    col_off = hdr_sz
    row_off = col_off + len(cols) * 8
    buf = bytearray(row_off + len(row_bytes))
    struct.pack_into("<H", buf, 8, len(cols))
    buf[0x0A] = flag_a & 0xFF
    for i, (h, off) in enumerate(cols):
        struct.pack_into("<II", buf, col_off + i * 8, h & 0xFFFFFFFF, off & 0xFFFFFFFF)
    buf[row_off:row_off + len(row_bytes)] = row_bytes
    struct.pack_into("<I", buf, row_off, row_off)  # row[0] = rel offset back to hdr
    return {base: bytes(buf)}, base + row_off


# ============================================================================
# 1. Test 0x017d35e0: HumanBase::calcP3 3x leaf (-> 0x010470a0 -> 0x02662eb0)
# ============================================================================
def test_017d35e0(h: Harness):
    PC = 0x017d35e0
    SELF = HEAP_BASE + 0x1000
    P890 = HEAP_BASE + 0x2000
    P70  = HEAP_BASE + 0x3000
    OBJ  = HEAP_BASE + 0x4000
    VTBL = HEAP_BASE + 0x5000
    FN   = STUB_BASE + 0x0100

    def stub_fn(ctx: StubCtx, addr: int):
        ctx.log.append(("v30", hex(ctx.get_x(0)), hex(ctx.get_x(1)), hex(ctx.get_lr())))
        ctx.set_x(0, 0xCAFEBABE)

    # Case 1: [self+0x890] == 0
    h.run_both(PC, x_in={0: SELF, 1: 0x1234}, mem_init={SELF + 0x890: u64(0)},
               check_x0=True, label="017d35e0_null_890")
    # Case 2: [p890+0x70] == 0
    h.run_both(PC, x_in={0: SELF, 1: 0x1234},
               mem_init={SELF + 0x890: u64(P890), P890 + 0x70: u64(0)},
               check_x0=True, label="017d35e0_null_70")
    # Case 3: [p70+0x48] == 0
    h.run_both(PC, x_in={0: SELF, 1: 0x1234},
               mem_init={SELF + 0x890: u64(P890), P890 + 0x70: u64(P70), P70 + 0x48: u64(0)},
               check_x0=True, label="017d35e0_null_obj")
    # Case 4: full chain -> tail-call vtbl[+0x30]
    h.run_both(PC, x_in={0: SELF, 1: 0x5678},
               mem_init={
                   SELF + 0x890: u64(P890),
                   P890 + 0x70: u64(P70),
                   P70 + 0x48: u64(OBJ),
                   OBJ: u64(VTBL),
                   VTBL + 0x30: u64(FN),
               },
               stubs={FN: stub_fn}, check_x0=True, label="017d35e0_tailcall")


# ============================================================================
# 2. Test 0x02ab6ad0: ModelUnit bone-name search
# ============================================================================
def test_02ab6ad0(h: Harness):
    PC = 0x02ab6ad0
    MU   = HEAP_BASE + 0x1000
    ARR  = HEAP_BASE + 0x2000
    EL0  = HEAP_BASE + 0x2100
    EL1  = HEAP_BASE + 0x2110
    EL2  = HEAP_BASE + 0x2120
    OBJ0 = HEAP_BASE + 0x3000
    OBJ1 = HEAP_BASE + 0x3100
    OBJ2 = HEAP_BASE + 0x3200
    VTBL = HEAP_BASE + 0x4000
    FN   = STUB_BASE + 0x0200
    NAME = HEAP_BASE + 0x5000

    # Case 1: cnt == 0
    h.run_both(PC, x_in={0: MU, 1: NAME}, mem_init={MU + 0x30: u32(0)},
               check_x0=True, label="02ab6ad0_cnt0")

    base_mem = {
        MU + 0x30: u32(3), MU + 0x38: u64(ARR),
        ARR: u64(EL0) + u64(EL1) + u64(EL2),
        EL0: u64(OBJ0), EL1: u64(OBJ1), EL2: u64(OBJ2),
        OBJ0: u64(VTBL), OBJ1: u64(VTBL), OBJ2: u64(VTBL),
        VTBL + 0x38: u64(FN),
    }

    # Case 2: found on index 1 with bone_idx = 0x123
    def stub_hit1(ctx: StubCtx, _a: int):
        o = ctx.get_x(0)
        ctx.log.append(("v38", hex(o), hex(ctx.get_x(1)), hex(ctx.get_lr())))
        ctx.set_x(0, 0x123 if o == OBJ1 else 0xFFFFFFFF)

    h.run_both(PC, x_in={0: MU, 1: NAME}, mem_init=base_mem,
               stubs={FN: stub_hit1}, check_x0=True, label="02ab6ad0_hit1")

    # Case 3: not found (all return -1)
    def stub_miss(ctx: StubCtx, _a: int):
        ctx.log.append(("v38", hex(ctx.get_x(0))))
        ctx.set_x(0, 0xFFFFFFFF)

    h.run_both(PC, x_in={0: MU, 1: NAME}, mem_init=base_mem,
               stubs={FN: stub_miss}, check_x0=True, label="02ab6ad0_miss")


# ============================================================================
# 3. Test 0x010466a0: HumanBase P2/P3 material/bone param update
# ============================================================================
def test_010466a0(h: Harness):
    PC = 0x010466a0
    SELF = HEAP_BASE + 0x1000
    MU   = HEAP_BASE + 0x2000
    ARR  = HEAP_BASE + 0x2200
    EL0  = HEAP_BASE + 0x2300
    EL1  = HEAP_BASE + 0x2310
    OBJ0 = HEAP_BASE + 0x3000
    OBJ1 = HEAP_BASE + 0x3100
    VTBL = HEAP_BASE + 0x4000
    FN_B8  = STUB_BASE + 0x0300
    FN_118 = STUB_BASE + 0x0310
    NAME   = HEAP_BASE + 0x5000

    # Case 1: [self+0x8a8] == 0
    h.run_both(PC, x_in={0: SELF, 1: NAME}, mem_init={SELF + 0x8a8: u64(0)},
               label="010466a0_null_mu")
    # Case 2: cnt <= 0
    h.run_both(PC, x_in={0: SELF, 1: NAME},
               mem_init={SELF + 0x8a8: u64(MU), MU + 0x30: i32(-1)},
               label="010466a0_cnt_neg")

    base_mem = {
        SELF + 0x8a8: u64(MU),
        MU + 0x30: u32(2), MU + 0x38: u64(ARR),
        ARR: u64(EL0) + u64(EL1),
        EL0: u64(OBJ0), EL1: u64(OBJ1),
        OBJ0: u64(VTBL), OBJ1: u64(VTBL),
        VTBL + 0xb8: u64(FN_B8), VTBL + 0x118: u64(FN_118),
    }

    # Case 3: exercises all 3 invalid-tuple branches + caching valid tuple + sxth sign-ext
    seq = [
        0x0001_0002_FFFF,  # low16 == 0xffff -> skip
        0x0001_FFFF_0002,  # mid16 == 0xffff -> skip
        0xFFFF_0003_0002,  # hi16  == 0xffff -> skip
        0xFFFE_0004_0005,  # valid (sxth(0xfffe) == -2 = 0xfffffffe) -> cached!
    ]
    def make_stubs():
        idx = [0]
        def st_b8(ctx: StubCtx, _a: int):
            o = ctx.get_x(0)
            ctx.log.append(("b8", hex(o), hex(ctx.get_lr())))
            ctx.set_x(0, 5 if o == OBJ0 else 2)
        def st_lookup(ctx: StubCtx, _a: int):
            pair = struct.unpack("<HH", ctx.rd(ctx.get_x(1), 4))
            ctx.log.append(("2ab6e20", hex(ctx.get_x(0)), pair, hex(ctx.get_x(2)), hex(ctx.get_lr())))
            v = seq[min(idx[0], len(seq) - 1)]
            idx[0] += 1
            ctx.set_x(0, v)
        def st_118(ctx: StubCtx, _a: int):
            ctx.log.append(("118", hex(ctx.get_x(0)), ctx.get_x(1), hex(ctx.get_x(2)),
                            hex(ctx.get_q(0)), hex(ctx.get_lr())))
        return {FN_B8: st_b8, 0x02ab6e20: st_lookup, FN_118: st_118}

    q0_val = int.from_bytes(struct.pack("<QQ", 0x3F800000_40400000, 0xDEADBEEF_12345678), "little")
    # Need fresh seq counter for UC vs C -> pass deterministic counter driven by (w26, w24)
    def st_b8_det(ctx: StubCtx, _a: int):
        o = ctx.get_x(0)
        ctx.log.append(("b8", hex(o), hex(ctx.get_lr())))
        ctx.set_x(0, 5 if o == OBJ0 else 2)

    def st_lookup_det(ctx: StubCtx, _a: int):
        pair = struct.unpack("<HH", ctx.rd(ctx.get_x(1), 4))
        ctx.log.append(("2ab6e20", hex(ctx.get_x(0)), pair, hex(ctx.get_x(2)), hex(ctx.get_lr())))
        v = seq[min(pair[1], len(seq) - 1)]
        ctx.set_x(0, v)

    def st_118_det(ctx: StubCtx, _a: int):
        ctx.log.append(("118", hex(ctx.get_x(0)), ctx.get_x(1), hex(ctx.get_x(2)),
                        hex(ctx.get_q(0)), hex(ctx.get_lr())))

    h.run_both(PC, x_in={0: SELF, 1: NAME}, q_in={0: q0_val}, mem_init=base_mem,
               stubs={FN_B8: st_b8_det, 0x02ab6e20: st_lookup_det, FN_118: st_118_det},
               label="010466a0_all_branches_and_cache")


# ============================================================================
# 4. Test 0x017d2810: HumanModelComp::calcP3 hand/equip visibility
# ============================================================================
def test_017d2810(h: Harness):
    PC = 0x017d2810
    SELF  = HEAP_BASE + 0x1000
    BB0   = HEAP_BASE + 0x2000
    P48   = HEAP_BASE + 0x2400
    ITEMR = HEAP_BASE + 0x2600
    BCSV  = HEAP_BASE + 0x2800
    BITS  = HEAP_BASE + 0x2900
    HND0  = HEAP_BASE + 0x3000
    HND1  = HEAP_BASE + 0x3400

    for variant in ["early_1f58d00", "branchA_bit1", "branchA_bit0_null890", "branchB_bit1", "branchB_null_bcsv"]:
        is_a = variant.startswith("branchA")
        mem = {
            SELF + 0x48: u64(P48),
            SELF + 0x890: u64(0 if "null890" in variant else HEAP_BASE + 0x2200),
            SELF + 0xbb0: u64(BB0),
            SELF + 0xdc0: u32(0x2 if is_a else 0x0),
            BB0 + 0x10: u32(1 if is_a else 0),
            BB0 + 0x14 + (0x20 if is_a else 0): struct.pack("<HBBI", 0x1234, 0x56, 0x78, 0x9ABCDEF0),
            P48 + 0x230: u32(0x77),
            ITEMR + 0x58: u32(0x4455),
            BITS + 2: u8(0x02 if "bit1" in variant else 0x00),
        }

        def make_1f58d00(ret_v):
            def fn(ctx: StubCtx, _a: int):
                ctx.log.append(("1f58d00", ctx.rd(ctx.get_x(0), 8).hex(), hex(ctx.get_lr())))
                ctx.set_x(0, ret_v)
            return fn

        def st_1a9c290(ctx: StubCtx, _a: int):
            ctx.log.append(("1a9c290", hex(ctx.get_x(0)), ctx.rd(ctx.get_x(1), 8).hex(), hex(ctx.get_lr())))

        def st_ret(name, rv):
            def fn(ctx: StubCtx, _a: int):
                ctx.log.append((name, hex(ctx.get_x(0)), hex(ctx.get_x(1)), hex(ctx.get_lr())))
                ctx.set_x(0, rv)
            return fn

        def st_1046e10(ctx: StubCtx, _a: int):
            ctx.log.append(("1046e10", hex(ctx.get_x(0)), ctx.get_x(1), hex(ctx.get_lr())))
            ctx.set_x(0, ITEMR)

        def st_17e58c0(ctx: StubCtx, _a: int):
            v = struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0]
            ctx.log.append(("17e58c0", hex(v), hex(ctx.get_lr())))
            ctx.set_x(0, 0 if "null_bcsv" in variant else BCSV)

        def st_17caf10(ctx: StubCtx, _a: int):
            ctx.log.append(("17caf10", hex(ctx.get_x(0)), hex(ctx.get_lr())))
            ctx.set_x(0, BITS)

        def st_17d4000(ctx: StubCtx, _a: int):
            ctx.log.append(("17d4000", hex(ctx.get_x(0)), ctx.get_x(1), ctx.get_x(2), hex(ctx.get_lr())))
            ctx.set_x(0, HND0 if ctx.get_x(2) == 0 else HND1)

        def st_17599f0(ctx: StubCtx, _a: int):
            ctx.log.append(("17599f0", hex(ctx.get_x(0)), ctx.get_x(1), ctx.get_x(2), hex(ctx.get_lr())))

        stubs = {
            0x01f58d00: make_1f58d00(0 if variant == "early_1f58d00" else 1),
            0x01a9c290: st_1a9c290,
            0x01a9f140: st_ret("1a9f140", 1),
            0x01a9dba0: st_ret("1a9dba0", 1),
            0x01a9e320: st_ret("1a9e320", 1),
            0x01a9e240: st_ret("1a9e240", 1 if is_a else 0),
            0x01a9e2b0: st_ret("1a9e2b0", 1),
            0x01046e10: st_1046e10,
            0x017e58c0: st_17e58c0,
            0x017caf10: st_17caf10,
            0x017d4000: st_17d4000,
            0x017599f0: st_17599f0,
        }
        h.run_both(PC, x_in={0: SELF}, mem_init=mem, stubs=stubs, label=f"017d2810_{variant}")


# ============================================================================
# 5. Test 0x017d2ac0: HumanModelComp::calcP3 BodyToCamera angle check
# ============================================================================
def test_017d2ac0(h: Harness):
    PC = 0x017d2ac0
    SELF = HEAP_BASE + 0x1000
    P48  = HEAP_BASE + 0x2000
    P68  = HEAP_BASE + 0x2400
    OBJ1 = HEAP_BASE + 0x3000
    OBJ2 = HEAP_BASE + 0x3400
    VT1  = HEAP_BASE + 0x4000
    VT2  = HEAP_BASE + 0x4100
    FN1  = STUB_BASE + 0x0400
    FN2  = STUB_BASE + 0x0410

    g1_va = h.rd_clean64(0x042d1d70)
    g2_va = h.rd_clean64(0x042d1dd8)
    d1_va = h.rd_clean64(0x042d1d78)
    d2_va = h.rd_clean64(0x042d1de0)

    for case, diff_val, guard_inited, obj1_ok, rtti_ok in [
        ("null_obj1",  0.0,            True,  False, True),
        ("rtti_fail",  0.0,            True,  True,  False),
        ("below_90",   -45.0,          True,  True,  True),
        ("eq_90",      90.0,           True,  True,  True),
        ("above_90",   -90.5,          True,  True,  True),
        ("nan_hi",     float("nan"),   True,  True,  True),
        ("init_guard", 10.0,           False, True,  True),
    ]:
        mem = {
            SELF + 0x48: u64(P48),
            P48 + 0x230: u32(0x11),
            P48 + 0x68: u64(P68),
            P68 + 0x2b4: u32(0x40000000),
            OBJ1: u64(VT1),
            OBJ1 + 0x274: u32(0x22),
            OBJ2: u64(VT2),
            VT1 + 0x20: u64(FN1),
            VT2 + 0x20: u64(FN2),
            g1_va: u8(1 if guard_inited else 0),
            g2_va: u8(1 if guard_inited else 0),
        }

        def st_lock(ctx: StubCtx, _a: int):
            out = ctx.get_x(0)
            id_v = struct.unpack("<I", ctx.rd(ctx.get_x(2), 4))[0]
            ctx.log.append(("103fef0", hex(out), hex(ctx.get_x(1)), hex(id_v), hex(ctx.get_lr())))
            if not obj1_ok:
                ctx.wr(out, u64(0) + u8(0) + u8(0) + u8(0))
            elif ctx.get_lr() == 0x017d2af8:
                ctx.wr(out, u64(OBJ1) + u8(1) + u8(0) + u8(1))
            else:
                ctx.wr(out, u64(OBJ2) + u8(1) + u8(0) + u8(1))

        def st_rtti1(ctx: StubCtx, _a: int):
            ctx.log.append(("rtti1", hex(ctx.get_x(0)), hex(ctx.get_x(1)), hex(ctx.get_lr())))
            ctx.set_x(0, 1 if rtti_ok else 0)

        def st_rtti2(ctx: StubCtx, _a: int):
            ctx.log.append(("rtti2", hex(ctx.get_x(0)), hex(ctx.get_x(1)), hex(ctx.get_lr())))
            ctx.set_x(0, 1)

        def st_101c780(ctx: StubCtx, _a: int):
            ctx.log.append(("101c780", hex(ctx.get_x(0)), hex(ctx.get_x(1)), hex(ctx.get_x(8)), hex(ctx.get_lr())))
            ctx.wr(ctx.get_x(8), u32(0x12345678))

        def st_101c6a0(ctx: StubCtx, _a: int):
            ctx.log.append(("101c6a0", hex(ctx.get_x(0)),
                            hex(ctx.get_s_bits(0)), hex(ctx.get_s_bits(1)), hex(ctx.get_s_bits(2)),
                            hex(ctx.get_lr())))
            ctx.wr(ctx.get_x(0), f32(diff_val))

        def st_1047080(ctx: StubCtx, _a: int):
            vt, sptr = struct.unpack("<QQ", ctx.rd(ctx.get_x(1), 16))
            ctx.log.append(("1047080", hex(ctx.get_x(0)), hex(vt), hex(sptr), ctx.get_x(2), hex(ctx.get_lr())))

        def st_ga(ctx: StubCtx, _a: int):
            ctx.log.append(("cxa_ga", hex(ctx.get_x(0)), hex(ctx.get_lr())))
            ctx.set_x(0, 1)

        def st_gr(ctx: StubCtx, _a: int):
            ctx.log.append(("cxa_gr", hex(ctx.get_x(0)), hex(ctx.get_lr())))
            ctx.wr(ctx.get_x(0), u8(1))

        stubs = {
            0x0103fef0: st_lock,
            FN1: st_rtti1,
            FN2: st_rtti2,
            0x0101c780: st_101c780,
            0x0101c6a0: st_101c6a0,
            0x01047080: st_1047080,
            0x0320e3e0: st_ga,
            0x0320e3f0: st_gr,
        }
        h.run_both(PC, x_in={0: SELF}, mem_init=mem,
                   check_ranges=[(d1_va, 8), (d2_va, 8)],
                   stubs=stubs, check_x0=True, label=f"017d2ac0_{case}")


# ============================================================================
# 6. Test 0x01da97a0: Player::calcP2 ground wetness / shadow / state
# ============================================================================
def test_01da97a0(h: Harness):
    PC = 0x01da97a0
    SELF  = HEAP_BASE + 0x1000
    P68   = HEAP_BASE + 0x3000
    P90   = HEAP_BASE + 0x3400
    P278  = HEAP_BASE + 0x3800
    VT90  = HEAP_BASE + 0x4000
    GPH   = HEAP_BASE + 0x4400
    VTGPH = HEAP_BASE + 0x4C00
    F_OUT = HEAP_BASE + 0x4E00
    SUBOBJ = HEAP_BASE + 0x5000
    VTSUB = HEAP_BASE + 0x5100
    TBL   = HEAP_BASE + 0x5200
    TARR  = HEAP_BASE + 0x5300

    FN_RTTI = STUB_BASE + 0x0500
    FN_F0   = STUB_BASE + 0x0510
    FN_F8   = STUB_BASE + 0x0520

    guard_va = h.rd_clean64(0x042d6d90)
    bcsv_init_va = h.rd_clean64(0x042fbb58)
    bcsv_tbl_va  = h.rd_clean64(0x042fbb60)
    mode_tbl_va  = h.rd_clean64(0x042fbb70)

    bcsv_mem, row_va = build_bcsv(
        HEAP_BASE + 0x6000,
        [(0x11111111, 4), (0x38762EAA, 8)],
        u32(0) + u32(0) + f32(0.75),
    )

    for case, water, cur_wet, w12f4, w12ec, f03, st76, init_bcsv, bcsv_miss, guard_inited in [
        ("water_ramp_up",   1, 0.05,  0.5, 2, 0x00, 0x76, True,  False, True),
        ("water_clamp_up",  1, 0.39,  0.5, 2, 0x00, 0x76, True,  False, True),
        ("bcsv_ramp_down",  0, 0.90,  0.5, 2, 0x40, 0x10, False, False, False),
        ("bcsv_clamp_down", 0, 0.46,  0.5, 2, 0x00, 0x10, True,  False, True),
        ("bcsv_miss_col",   0, 0.20,  0.5, 2, 0x00, 0x76, False, True,  True),
        ("bcsv_cached_eq",  0, 0.75,  2.0, 0, 0x00, 0x10, True,  False, True),
        ("mode2_clear",     0, 0.0,   0.01, 2, 0x00, 0x76, True,  False, True),
        ("nan_wet",         0, float("nan"), 0.5, 1, 0x00, 0x10, True, False, True),
    ]:
        if bcsv_miss:
            cmem, rva = build_bcsv(HEAP_BASE + 0x6000, [(0x11111111, 4)], u32(0) + u32(0))
        else:
            cmem, rva = bcsv_mem, row_va
        mem = dict(cmem)
        mem.update({
            SELF + 0x68: u64(P68),
            SELF + 0x90: u64(P90),
            SELF + 0x178: u32(0 if case == "bcsv_cached_eq" else 3),
            SELF + 0x230: u32(0x99),
            SELF + 0xf03: u8(f03),
            SELF + 0x1100: u32(0x55),
            SELF + 0x12ec: u32(w12ec),
            SELF + 0x12f0: f32(cur_wet),
            SELF + 0x12f4: f32(w12f4),
            SELF + 0x15e8: u8(3 if case != "mode2_clear" else 9),
            P90: u64(VT90),
            P90 + 0x178: u32(0x10),
            P90 + 0x278: u64(P278),
            VT90 + 0x10: u64(FN_RTTI),
            GPH + 0x210: u64(VTGPH),
            GPH + 0x270: u64(VTGPH),
            GPH + 0x480: u64(VTGPH),
            GPH + 0x4b0: u64(VTGPH),
            GPH + 0x4e0: u64(VTGPH),
            VTGPH + 0xf0: u64(FN_F0),
            F_OUT + 0x00: f32(1.2),
            F_OUT + 0x04: f32(0.8),
            F_OUT + 0x08: f32(2.5),
            F_OUT + 0x0c: u32(0x3F400000),
            F_OUT + 0x10: u32(0x40000000),
            SUBOBJ: u64(VTSUB),
            VTSUB + 0xf8: u64(FN_F8),
            guard_va: u8(1 if guard_inited else 0),
            bcsv_init_va: u8(1 if init_bcsv else 0),
            bcsv_tbl_va + 8: i32(8 if init_bcsv else -1),
            mode_tbl_va: u32(4),
            mode_tbl_va + 8: u64(TARR),
            TARR: u16(0) + u16(1) + u16(2) + u16(5),
        })

        def st_1dd7040(ctx: StubCtx, _a: int):
            ctx.log.append(("1dd7040", hex(ctx.get_x(0))))
            ctx.set_x(0, rva)

        def st_ga(ctx: StubCtx, _a: int):
            ctx.log.append(("cxa_ga", hex(ctx.get_x(0)), hex(ctx.get_lr())))
            ctx.set_x(0, 1)

        def st_gr(ctx: StubCtx, _a: int):
            ctx.log.append(("cxa_gr", hex(ctx.get_x(0)), hex(ctx.get_lr())))
            ctx.wr(ctx.get_x(0), u8(1))

        def st_rtti(ctx: StubCtx, _a: int):
            ctx.log.append(("rtti", hex(ctx.get_x(0)), hex(ctx.get_x(1))))
            ctx.set_x(0, 1)

        def st_gph(ctx: StubCtx, _a: int):
            ctx.log.append(("1e6fb50", hex(ctx.get_lr())))
            ctx.set_x(0, GPH)

        def st_f0(ctx: StubCtx, _a: int):
            off = ctx.get_x(0) - GPH
            ctx.log.append(("gph_f0", hex(off), hex(ctx.get_lr())))
            m_map = {0x210: 0, 0x270: 4, 0x480: 8, 0x4b0: 12, 0x4e0: 16}
            ctx.set_x(0, F_OUT + m_map[off])

        def st_17c05d0(ctx: StubCtx, _a: int):
            ctx.log.append(("17c05d0", hex(ctx.get_x(0)), hex(ctx.get_s_bits(0))))
            ctx.set_x(0, water)

        def st_17bc0b0(ctx: StubCtx, _a: int):
            ctx.log.append(("17bc0b0", hex(ctx.get_x(0)), hex(ctx.get_lr())))
            ctx.set_x(0, SUBOBJ)

        def st_f8(ctx: StubCtx, _a: int):
            ctx.log.append(("sub_f8", hex(ctx.get_x(0)), hex(ctx.get_lr())))
            ctx.set_x(0, 1)

        def st_1155b60(ctx: StubCtx, _a: int):
            ctx.log.append(("1155b60", hex(ctx.get_x(0)), hex(ctx.get_x(1)),
                            hex(ctx.get_s_bits(0)), hex(ctx.get_s_bits(1))))

        def st_2665ea0(ctx: StubCtx, _a: int):
            ctx.log.append(("2665ea0", hex(ctx.get_x(0))))
            ctx.set_x(0, 2 if case == "mode2_clear" else 1)

        def st_1dd5bf0(ctx: StubCtx, _a: int):
            ctx.log.append(("1dd5bf0", hex(ctx.get_x(0))))
            ctx.set_x(0, st76)

        def st_17bf0e0(ctx: StubCtx, _a: int):
            ctx.log.append(("17bf0e0", hex(ctx.get_x(0)), hex(ctx.get_s_bits(0)), hex(ctx.get_s_bits(1))))
            ctx.set_s(0, 1.5)
            ctx.set_s(1, -2.25)
            ctx.set_s(2, 3.75)

        def st_1da3fc0(ctx: StubCtx, _a: int):
            ctx.log.append(("1da3fc0", hex(ctx.get_x(0)), hex(ctx.get_x(1))))
            ctx.wr(ctx.get_x(0), b"\xAA" * 4)

        def st_17cc9e0(ctx: StubCtx, _a: int):
            ctx.log.append(("17cc9e0", ctx.get_x(0), ctx.rd(ctx.get_x(1), 0x18).hex(), ctx.get_x(2)))

        stubs = {
            0x01dd7040: st_1dd7040,
            FN_RTTI: st_rtti,
            0x01e6fb50: st_gph,
            FN_F0: st_f0,
            0x017c05d0: st_17c05d0,
            0x017bc0b0: st_17bc0b0,
            FN_F8: st_f8,
            0x01155b60: st_1155b60,
            0x02665ea0: st_2665ea0,
            0x01dd5bf0: st_1dd5bf0,
            0x017bf0e0: st_17bf0e0,
            0x01da3fc0: st_1da3fc0,
            0x017cc9e0: st_17cc9e0,
            0x0320e3e0: st_ga,
            0x0320e3f0: st_gr,
        }
        h.run_both(PC, x_in={0: SELF}, mem_init=mem,
                   check_ranges=[(SELF + 0x12f0, 4), (P90 + 0x178, 4), (P278 + 0x40, 4), (bcsv_tbl_va, 0x90)],
                   stubs=stubs, label=f"01da97a0_{case}")


# ============================================================================
# 7. Test 0x017d1f10: HumanModelComp::calcP3 effect / position updater
# ============================================================================
def test_017d1f10(h: Harness):
    PC = 0x017d1f10
    SELF = HEAP_BASE + 0x1000
    P48  = HEAP_BASE + 0x3000
    P68  = HEAP_BASE + 0x3400
    VT68 = HEAP_BASE + 0x3800
    MU   = HEAP_BASE + 0x4000
    ARR  = HEAP_BASE + 0x4100
    EL0  = HEAP_BASE + 0x4200
    MDL  = HEAP_BASE + 0x4300
    VTMD = HEAP_BASE + 0x4400
    NAMT = HEAP_BASE + 0x4500

    FN_110 = STUB_BASE + 0x0600
    FN_70  = STUB_BASE + 0x0610

    for case, w1, mode, smooth, b9b8, bone_ok in [
        ("w1_zero",        0, 2, 0, 0, True),
        ("mode0_copyz",    1, 0, 0, 0, True),
        ("mode1_reset",    3, 1, 0, 0, True),
        ("mode2_direct",   3, 2, 0, 0, True),
        ("mode2_smooth",   3, 2, 1, 0, True),
        ("mode3_mat_s0",   2, 3, 0, 0, True),
        ("mode3_lookup",   2, 3, 1, 0, True),
        ("mode3_fail",     2, 3, 0, 0, False),
        ("mode4_mid_s1",   3, 4, 1, 0, True),
        ("mode4_mid_s0",   2, 4, 0, 1, True),
        ("mode5_default",  2, 5, 0, 0, True),
    ]:
        mem = {
            SELF + 0x48: u64(P48),
            SELF + 0x8a8: u64(MU if bone_ok else 0),
            SELF + 0x948: struct.pack("<HBBI", 10, 20, 30, 40),
            SELF + 0x950: f32(1.25) + f32(-0.5) + f32(2.75) + f32(1.0),
            SELF + 0x971: u8(1), SELF + 0x974: f32(0.8), SELF + 0x978: u8(0),
            SELF + 0x97c: f32(0.5) + f32(1.5),
            SELF + 0x9b4: u32(mode),
            SELF + 0x9b8: u8(b9b8),
            SELF + 0x9c8: f32(7.0) + f32(8.0) + f32(9.0),
            SELF + 0x9d4: f32(0.1) + f32(0.2) + f32(0.3),
            SELF + 0x9f5: u8(smooth),
            SELF + 0xbe8: u32(0x00020000 if case == "mode3_mat_s0" else 0xFFFFFFFF),
            P48 + 0x68: u64(P68),
            P68: u64(VT68),
            P68 + 0x27c: f32(1.0),
            VT68 + 0x110: u64(FN_110),
            MU + 0x38: u64(ARR),
            ARR: u64(EL0),
            EL0: u64(MDL),
            MDL: u64(VTMD),
            VTMD + 0x70: u64(FN_70),
            NAMT + 0x30: u64(HEAP_BASE + 0x4600),
        }

        def st_1f58d00(ctx: StubCtx, _a: int):
            ctx.log.append(("1f58d00", hex(ctx.get_x(0)), hex(ctx.get_lr())))
            ctx.set_x(0, 1)

        def st_1a9c290(ctx: StubCtx, _a: int):
            ctx.log.append(("1a9c290", hex(ctx.get_x(0)), hex(ctx.get_x(1)), hex(ctx.get_lr())))

        def st_1aae7f0(ctx: StubCtx, _a: int):
            ctx.log.append(("1aae7f0", hex(ctx.get_x(0)), hex(ctx.get_lr())))
            ctx.set_x(0, 1 if (w1 & 1) else 0)

        def st_17bccf0(ctx: StubCtx, _a: int):
            ctx.log.append(("17bccf0", hex(ctx.get_x(0)), hex(ctx.get_s_bits(0))))
            ctx.set_s(0, 5.0)  # > P68[0x27c] = 1.0 -> triggers vtable[+0x110]

        def st_110(ctx: StubCtx, _a: int):
            ctx.log.append(("p68_110", hex(ctx.get_x(0))))

        def st_1044be0(ctx: StubCtx, _a: int):
            ctx.log.append(("1044be0", hex(ctx.get_x(0))))

        def st_17cf9a0(ctx: StubCtx, _a: int):
            bidx = ctx.get_x(1)
            ctx.log.append(("17cf9a0", hex(ctx.get_x(0)), bidx, hex(ctx.get_x(2)), hex(ctx.get_lr())))
            if bidx == 8:
                ctx.wr(ctx.get_x(2), f32(3.5) + f32(-1.25) + f32(4.0))
            else:
                ctx.wr(ctx.get_x(2), f32(1.5) + f32(2.75) + f32(-2.0))
            ctx.set_x(0, 1)

        def st_17cc070(ctx: StubCtx, _a: int):
            ctx.log.append(("17cc070",))
            ctx.set_x(0, NAMT)

        def st_2ab6ad0(ctx: StubCtx, _a: int):
            ctx.log.append(("2ab6ad0", hex(ctx.get_x(0)), hex(ctx.get_x(1))))
            ctx.set_x(0, 0x00030000 if bone_ok else 0xFFFFFFFF)

        def st_70(ctx: StubCtx, _a: int):
            ctx.log.append(("mdl_70", hex(ctx.get_x(0)), hex(ctx.get_x(1)), ctx.get_x(2)))
            # Write non-trivial 3x4 affine matrix to verify 0-ULP order
            mat = struct.pack("<12f",
                              0.8660254, -0.5, 0.125, 10.5,
                              0.5, 0.8660254, -0.25, -3.25,
                              -0.125, 0.25, 0.96, 7.75)
            ctx.wr(ctx.get_x(1), mat)

        def st_18051e0(ctx: StubCtx, _a: int):
            v1 = ctx.rd(ctx.get_x(1), 12).hex()
            v2 = ctx.rd(ctx.get_x(2), 12).hex()
            ctx.log.append(("18051e0", hex(ctx.get_x(0)), v1, v2))
            ctx.set_s(0, 11.125)
            ctx.set_s(1, -22.25)
            ctx.set_s(2, 33.5)

        def st_1804fd0(ctx: StubCtx, _a: int):
            ctx.log.append(("1804fd0", hex(ctx.get_x(0))))

        def st_101ce00(ctx: StubCtx, _a: int):
            ctx.log.append(("101ce00", hex(ctx.get_x(0)), hex(ctx.get_x(1)), hex(ctx.get_x(2)), hex(ctx.get_x(3))))
            ctx.wr(ctx.get_x(0), f32(0.0) + f32(1.0) + f32(0.0))

        def st_17d8e10(ctx: StubCtx, _a: int):
            sp_arg = struct.unpack("<Q", ctx.rd(ctx.get_sp(), 8))[0]
            pos_b = ctx.rd(ctx.get_x(2), 12).hex()
            ctx.log.append(("17d8e10", hex(ctx.get_x(0)), hex(ctx.get_x(1)), pos_b,
                            ctx.get_x(5), ctx.get_x(6), ctx.get_x(7), hex(sp_arg),
                            hex(ctx.get_s_bits(0)), hex(ctx.get_s_bits(1)),
                            hex(ctx.get_s_bits(2)), hex(ctx.get_s_bits(3))))

        stubs = {
            0x01f58d00: st_1f58d00,
            0x01a9c290: st_1a9c290,
            0x01aae7f0: st_1aae7f0,
            0x017bccf0: st_17bccf0,
            FN_110: st_110,
            0x01044be0: st_1044be0,
            0x017cf9a0: st_17cf9a0,
            0x017cc070: st_17cc070,
            0x02ab6ad0: st_2ab6ad0,
            FN_70: st_70,
            0x018051e0: st_18051e0,
            0x01804fd0: st_1804fd0,
            0x0101ce00: st_101ce00,
            0x017d8e10: st_17d8e10,
        }
        h.run_both(PC, x_in={0: SELF, 1: w1}, mem_init=mem,
                   check_ranges=[(SELF + 0x948, 0x98)],
                   stubs=stubs, label=f"017d1f10_{case}")


# ============================================================================
# 8. Test 0x017d2cf0: HumanModelComp::calcP3 foot ground / Ankle_L IK
# ============================================================================
def test_017d2cf0(h: Harness):
    PC = 0x017d2cf0
    SELF = HEAP_BASE + 0x1000
    P48  = HEAP_BASE + 0x6000
    P68  = HEAP_BASE + 0x6100
    P80  = HEAP_BASE + 0x6400
    VT_S = HEAP_BASE + 0x6800
    VT80 = HEAP_BASE + 0x6900
    MU   = HEAP_BASE + 0x6A00
    ARR  = HEAP_BASE + 0x6B00
    EL0  = HEAP_BASE + 0x6C00
    MDL  = HEAP_BASE + 0x6D00
    VTMD = HEAP_BASE + 0x6E00
    NAMT = HEAP_BASE + 0x6F00
    ITEM = HEAP_BASE + 0x7000
    ISTR = HEAP_BASE + 0x7100
    FG   = HEAP_BASE + 0x7200

    FN_F8   = STUB_BASE + 0x0700
    FN_RTTI = STUB_BASE + 0x0710
    FN_70   = STUB_BASE + 0x0720

    guard_va = h.rd_clean64(0x042d34c0)
    fg_got   = h.rd_clean64(0x042d0de8)
    bi_va    = h.rd_clean64(0x042e8d60)
    bt_va    = h.rd_clean64(0x042e8d68)

    # BCSV with both 0x84761fb6 (off 4) and 0xfc3116b5 (off 5)
    for case, f1_b, f2_b, lv, rv, empty_str, cached_bcsv, guard_inited, col_miss in [
        ("both_feet_bcsv_init",  0, 0, (1.0, 2.0, 3.0), (0.0, 0.5, 0.0), False, False, False, False),
        ("only_flag1_left_zero", 0, 1, (0.0, 0.0, 0.0), (-1.5, 0.25, 4.0), False, True, True, False),
        ("both_blocked_early",   1, 1, (1.0, 1.0, 1.0), (1.0, 1.0, 1.0), False, True, True, False),
        ("bcsv_col_miss",        1, 1, (0.5, 0.0, 0.0), (0.0, 0.5, 0.0), False, False, True, True),
        ("empty_item_str",       1, 1, (0.25, 0.0, 0.0), (0.0, 0.0, -0.5), True, True, True, False),
        ("nan_foot_vec",         0, 0, (float("nan"), 0.0, 0.0), (1e-22, 0.0, 0.0), True, True, True, False),
    ]:
        cols_list = [(0x12345678, 4)] if col_miss else [(0x84761FB6, 4), (0xFC3116B5, 5)]
        bcsv_mem, row_va = build_bcsv(
            HEAP_BASE + 0x8000,
            cols_list,
            u32(0) + u8(f1_b) + u8(f2_b) + u16(0),
        )
        mem = dict(bcsv_mem)
        mem.update({
            SELF: u64(VT_S),
            SELF + 0x48: u64(P48),
            SELF + 0x890: u64(HEAP_BASE + 0x7400),
            SELF + 0x8a8: u64(MU),
            SELF + 0xc0c: u32(0x00010000),  # cached foot 1
            SELF + 0xc1c: u32(0xFFFFFFFF),  # triggers 0x017cc070 + 0x02ab6ad0 for foot 2
            VT_S + 0xf8: u64(FN_F8),
            P48 + 0x68: u64(P68),
            P48 + 0x80: u64(P80),
            P68 + 0x278: f32(1.0) + f32(2.0) + f32(3.0),
            P80: u64(VT80),
            P80 + 0x2e0: u8(0x10),
            VT80 + 0x10: u64(FN_RTTI),
            MU + 0x38: u64(ARR),
            ARR: u64(EL0),
            EL0: u64(MDL),
            MDL: u64(VTMD),
            VTMD + 0x70: u64(FN_70),
            NAMT + 0x98: u64(HEAP_BASE + 0x7500),
            ITEM + 8: u64(ISTR),
            ITEM + 0x58: u32(0x333),
            ISTR: b"\x00" if empty_str else b"Shoe\x00",
            guard_va: u8(1 if guard_inited else 0),
            fg_got: u64(FG),
            bi_va: u8(1 if cached_bcsv else 0),
            bt_va + 0x20: i32(4 if cached_bcsv else -1),
            bt_va + 0x24: i32(5 if cached_bcsv else -1),
        })

        def st_f8(ctx: StubCtx, _a: int):
            ctx.log.append(("v_f8", hex(ctx.get_x(0))))
            ctx.set_x(0, 1)

        def st_rtti(ctx: StubCtx, _a: int):
            ctx.log.append(("p80_rtti", hex(ctx.get_x(0)), hex(ctx.get_x(1))))
            ctx.set_x(0, 1)

        def st_17cc070(ctx: StubCtx, _a: int):
            ctx.log.append(("17cc070",))
            ctx.set_x(0, NAMT)

        def st_2ab6ad0(ctx: StubCtx, _a: int):
            ctx.log.append(("2ab6ad0", hex(ctx.get_x(0))))
            ctx.set_x(0, 0x00020000)

        def st_70(ctx: StubCtx, _a: int):
            ctx.log.append(("mdl_70", ctx.get_x(2)))
            ctx.wr(ctx.get_x(1) + 0x0c, f32(4.0))
            ctx.wr(ctx.get_x(1) + 0x1c, f32(5.0))
            ctx.wr(ctx.get_x(1) + 0x2c, f32(6.0))

        def st_1157270(ctx: StubCtx, _a: int):
            ctx.log.append(("1157270", hex(ctx.get_x(0)), ctx.rd(ctx.get_x(1), 12).hex()))

        def st_1046e30(ctx: StubCtx, _a: int):
            ctx.log.append(("1046e30", hex(ctx.get_x(0)), ctx.get_x(1)))
            ctx.set_x(0, ITEM)

        def st_17e58c0(ctx: StubCtx, _a: int):
            ctx.log.append(("17e58c0", struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0]))
            ctx.set_x(0, row_va)

        def st_26629f0(ctx: StubCtx, _a: int):
            qstr = ctx.rd(ctx.get_x(3) + 0x24, 8)
            qhdr = struct.unpack("<QII", ctx.rd(ctx.get_x(3), 16))
            ctx.log.append(("26629f0", hex(ctx.get_x(0)), qhdr, qstr))
            ctx.wr(ctx.get_x(1), f32(lv[0]) + f32(lv[1]) + f32(lv[2]))
            ctx.wr(ctx.get_x(2), f32(rv[0]) + f32(rv[1]) + f32(rv[2]))
            ctx.set_x(0, 1)

        def st_ga(ctx: StubCtx, _a: int):
            ctx.log.append(("cxa_ga", hex(ctx.get_x(0)), hex(ctx.get_lr())))
            ctx.set_x(0, 1)

        def st_gr(ctx: StubCtx, _a: int):
            ctx.log.append(("cxa_gr", hex(ctx.get_x(0)), hex(ctx.get_lr())))
            ctx.wr(ctx.get_x(0), u8(1))

        stubs = {
            FN_F8: st_f8,
            FN_RTTI: st_rtti,
            0x017cc070: st_17cc070,
            0x02ab6ad0: st_2ab6ad0,
            FN_70: st_70,
            0x01157270: st_1157270,
            0x01046e30: st_1046e30,
            0x017e58c0: st_17e58c0,
            0x026629f0: st_26629f0,
            0x0320e3e0: st_ga,
            0x0320e3f0: st_gr,
        }
        uc_only = {
            0x0320e440: plt_memset_silent,
            0x0320e430: plt_memcpy_silent,
            0x0320e570: plt_sqrtf_silent,
        }
        h.run_both(PC, x_in={0: SELF}, mem_init=mem,
                   check_ranges=[
                       (SELF + 0x48d3, 0x1d),
                       (P80 + 0x2e0, 0x1c),
                       (bt_va, 0x30),
                   ],
                   stubs=stubs, uc_only_stubs=uc_only, label=f"017d2cf0_{case}")


def test_wave_e_player_p23_callees(h: Harness):
    """Wave E (15 PCs): 0-ULP Unicorn differential tests for every newly added Player P2/P3 callee."""
    # Note: Test callers before callees so Unicorn TB caches stay fresh for hooked callees.

    # 12: 0x0101d4f0 (HumanBase::calcSlopePitchOffset -> 0x0101d3d0)
    got_0630 = h.rd_clean64(0x042d0630)
    nrm_va   = HEAP_BASE + 0x100
    ang_va   = HEAP_BASE + 0x120
    for g_off, a_in in ((0x10000000, 0x20000000), (0x80000000, 0xC0000000)):
        def s_d3d0(ctx, sa):
            ctx.log.append((sa, ctx.get_x(0), struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0], ctx.get_lr()))
            ctx.set_s(0, 0.375)
        h.run_both(0x0101d4f0, x_in={0: nrm_va, 1: ang_va},
                   mem_init={got_0630: u32(g_off), ang_va: u32(a_in)},
                   stubs={0x0101d3d0: s_d3d0}, check_s0=True,
                   label=f"0101d4f0_{g_off:x}")

    # 11: 0x0101d3d0 (HumanBase::calcSlopePitch — early-out ny>thr + full FP path incl. sign flip)
    def s_atan2(ctx, sa):
        y = ctx.get_s(0); x = ctx.get_s(1)
        ctx.log.append((sa, f32_bits(y), f32_bits(x), ctx.get_lr()))
        ctx.set_s(0, math.atan2(y, x))
    for idx, (nx, ny, nz, ang_v, c510_ret) in enumerate((
        (0.0, 1.0, 0.0, 0, 0),                       # early-out ny > thr -> 0.0f
        (0.5, 0.8, 0.3, 0x10000000, 0x12000000),     # small angle diff -> positive
        (-0.6, 0.5, 0.6, 0x10000000, 0x90000000),    # large angle diff -> negative
        (0.3, -0.2, -0.9, 0xE0000000, 0x30000000),   # wrap-around angle diff
    )):
        def s_c510(ctx, sa, ret=c510_ret):
            ctx.log.append((sa, f32_bits(ctx.get_s(0)), f32_bits(ctx.get_s(1)), ctx.get_lr()))
            ctx.set_x(0, ret)
        def s_c640(ctx, sa):
            out_a, w1, w2 = ctx.get_x(0), ctx.get_x(1) & 0xFFFFFFFF, ctx.get_x(2) & 0xFFFFFFFF
            ctx.log.append((sa, w1, w2, ctx.get_lr()))
            d = (w2 - w1) & 0xFFFFFFFF if w2 >= w1 else (w1 - w2) & 0xFFFFFFFF
            if d >= 0x80000001: d = (-d) & 0xFFFFFFFF
            ctx.wr(out_a, u32(d))
            ctx.set_x(0, 1)
        def s_c3a0(ctx, sa):
            v = ctx.get_x(0) & 0xFFFFFFFF
            ctx.log.append((sa, v, ctx.get_lr()))
            ctx.set_s(0, math.cos(v * (2.0 * math.pi / 4294967296.0)))
        h.run_both(0x0101d3d0, x_in={0: nrm_va, 1: ang_va},
                   mem_init={nrm_va: struct.pack("<3f", nx, ny, nz), ang_va: u32(ang_v)},
                   stubs={0x0101c510: s_c510, 0x0101c640: s_c640, 0x0101c3a0: s_c3a0, 0x0320e5a0: s_atan2},
                   uc_only_stubs={0x0320e570: plt_sqrtf_silent},
                   check_s0=True, label=f"0101d3d0_{idx}")

    # 9: 0x0101c640 (sead::Math::angleDiff pure leaf — equal, wrap, boundary 0x80000000/0x80000001)
    out_ang = HEAP_BASE + 0x200
    for w1, w2 in (
        (0, 0), (0x12345678, 0x12345678), (0x1000, 0x2000), (0x2000, 0x1000),
        (0x00000000, 0x80000000), (0x80000000, 0x00000000),
        (0x00000000, 0x80000001), (0x80000001, 0x00000000),
        (0xF0000000, 0x10000000), (0x10000000, 0xF0000000),
        (0xFFFFFFFF, 0x00000001), (0x00000001, 0xFFFFFFFF),
    ):
        h.run_both(0x0101c640, x_in={0: out_ang, 1: w1, 2: w2},
                   check_ranges=[(out_ang, 4)], check_x0=True, stubs={},
                   label=f"0101c640_{w1:x}_{w2:x}")

    # 10: 0x0101c3a0 (sead::Math::cosIdx pure FP leaf across quadrants)
    for idx_v in (0, 0x00FFFFFF, 0x40000000, 0x7F801234, 0x80000000, 0xC0ABCDEF, 0xFFFFFFFF):
        h.run_both(0x0101c3a0, x_in={0: idx_v}, check_s0=True, stubs={},
                   label=f"0101c3a0_{idx_v:x}")

    # 15: 0x017e58c0 (BCSV::findRowByHash -> 0x017e5910 + tail 0x017e5770)
    got_3df8 = h.rd_clean64(0x042d3df8)
    key_va   = HEAP_BASE + 0x300
    bcsv_mgr = HEAP_BASE + 0x1000
    for mgr_v, ret_idx in ((0, 5), (bcsv_mgr, 0x12345)):
        def s_5910(ctx, sa, r=ret_idx):
            ctx.log.append((sa, struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0], ctx.get_lr()))
            ctx.set_x(0, r)
        def s_5770(ctx, sa):
            ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_lr()))
            ctx.set_x(0, HEAP_BASE + 0x5550)
        h.run_both(0x017e58c0, x_in={0: key_va},
                   mem_init={key_va: u32(0xDEADBEEF), got_3df8: u64(mgr_v)},
                   stubs={0x017e5910: s_5910, 0x017e5770: s_5770},
                   check_x0=True, label=f"017e58c0_{int(mgr_v!=0)}")

    # 13: 0x017e5770 (BCSV::getRowPtr pure leaf — fast-path array + slow-path header + all bounds)
    row_ptrs = HEAP_BASE + 0x1400
    p_b0_va  = HEAP_BASE + 0x1500
    hdr_va   = HEAP_BASE + 0x1600
    mask_va  = HEAP_BASE + 0x1700
    # (a) Fast-path [x0+0x1c0] >= 1: in-bounds, cap<=idx fallback, out-of-bounds
    for w19, cap in ((0, 4), (2, 4), (3, 2), (4, 4)):
        mem = {
            bcsv_mgr + 0x1c0: u32(4),
            bcsv_mgr + 0x1b0: u32(cap),
            bcsv_mgr + 0x1b8: u64(row_ptrs),
            row_ptrs: b"".join(u64(HEAP_BASE + 0x2000 + i * 0x40) for i in range(4)),
        }
        h.run_both(0x017e5770, x_in={0: bcsv_mgr, 1: w19}, mem_init=mem,
                   check_x0=True, stubs={}, label=f"017e5770_fast_{w19}_{cap}")
    # (b) Slow-path [x0+0x1c0] <= 0: null p_b0, mask==0, n_rows<=idx, row_sz==0, n_cols==0, flag_a=0 & 1
    for case, p_b0, mask_b, n_rows, rsz, ncols, fl_a, idx in (
        ("null_b0", 0, 1, 5, 16, 2, 0, 1),
        ("masked",  p_b0_va, 0, 5, 16, 2, 0, 1),
        ("oob",     p_b0_va, 1, 2, 16, 2, 0, 2),
        ("rsz0",    p_b0_va, 1, 5, 0,  2, 0, 1),
        ("ncols0",  p_b0_va, 1, 5, 16, 0, 0, 1),
        ("ok_fa0",  p_b0_va, 1, 5, 24, 3, 0, 2),
        ("ok_fa1",  p_b0_va, 1, 5, 24, 3, 1, 2),
    ):
        hdr_b = bytearray(0x20)
        struct.pack_into("<IIHB", hdr_b, 0, n_rows, rsz, ncols, fl_a)
        mem = {
            bcsv_mgr + 0x1c0: u32(0),
            bcsv_mgr + 0x0b0: u64(p_b0),
            bcsv_mgr + 0x0c8: u32(5),
            bcsv_mgr + 0x0d0: u64(mask_va),
            mask_va: bytes([1, mask_b, 1, 1, 1]),
            p_b0_va + 8: u64(hdr_va),
            hdr_va: bytes(hdr_b),
        }
        h.run_both(0x017e5770, x_in={0: bcsv_mgr, 1: idx}, mem_init=mem,
                   check_x0=True, stubs={}, label=f"017e5770_slow_{case}")

    # 14: 0x017e5910 (BCSV::findRowIndex — null mgr, sorted binsearch n=0/1/5 hit+miss, unsorted linear scan, rcnt<=0)
    ent_arr = HEAP_BASE + 0x2000
    ents    = [HEAP_BASE + 0x2200 + i * 0x40 for i in range(5)]
    keys    = [0x100, 0x200, 0x300, 0x400, 0x500]
    rows    = [2, 0, 4, 1, 3]
    base_ents = {ent_arr: b"".join(u64(e) for e in ents)}
    for i in range(5):
        eb = bytearray(0x28)
        struct.pack_into("<I", eb, 0x00, rows[i])
        struct.pack_into("<I", eb, 0x20, keys[i])
        base_ents[ents[i]] = bytes(eb)
    h.run_both(0x017e5910, x_in={0: key_va}, mem_init={got_3df8: u64(0), key_va: u32(0x100)},
               check_x0=True, stubs={}, label="017e5910_null")
    for sorted_f, n_cnt, k_q, rcnt_v in (
        (1, 0, 0x100, 5), (1, 1, 0x100, 5), (1, 1, 0x999, 5),
        (1, 5, 0x100, 5), (1, 5, 0x300, 5), (1, 5, 0x500, 5), (1, 5, 0x250, 5),
        (1, 5, 0x300, 0),  # rcnt<=0 -> fallback header n_rows
        (0, 5, 0x400, 5), (0, 5, 0x999, 5),
    ):
        mem = dict(base_ents)
        mem.update({
            got_3df8: u64(bcsv_mgr),
            key_va: u32(k_q),
            bcsv_mgr + 0x1f9: u8(sorted_f),
            bcsv_mgr + 0x1e8: u32(n_cnt),
            bcsv_mgr + 0x1f0: u64(ent_arr),
            bcsv_mgr + 0x1c0: u32(rcnt_v),
            bcsv_mgr + 0x0b0: u64(p_b0_va),
            p_b0_va + 8: u64(hdr_va),
            hdr_va: u32(5),
        })
        h.run_both(0x017e5910, x_in={0: key_va}, mem_init=mem, check_x0=True, stubs={},
                   label=f"017e5910_s{sorted_f}_n{n_cnt}_k{k_q:x}_r{rcnt_v}")

    # 16: 0x017caf10 (BCSV cached col lookup 0x42ad246a: null rel, cold init hit/miss, cached hit/-2)
    got_d60 = h.rd_clean64(0x042e8d60)
    got_d68 = h.rd_clean64(0x042e8d68)
    bcsv_mem, row_va = build_bcsv(HEAP_BASE + 0x3000, [(0x11111111, 4), (0x42ad246a, 12)], b"\x00" * 24, flag_a=1)
    bcsv_miss, row_miss = build_bcsv(HEAP_BASE + 0x3400, [(0x11111111, 4)], b"\x00" * 16, flag_a=0)
    # Null rel
    h.run_both(0x017caf10, x_in={0: HEAP_BASE + 0x3800}, mem_init={HEAP_BASE + 0x3800: u32(0)},
               check_x0=True, stubs={}, label="017caf10_rel0")
    # Cold init hit, cold init miss, warm hit, warm miss (-2)
    for cname, bmem, rva, init_b, cval in (
        ("cold_hit",  bcsv_mem,  row_va,   0, 0),
        ("cold_miss", bcsv_miss, row_miss, 0, 0),
        ("warm_hit",  bcsv_mem,  row_va,   1, 12),
        ("warm_miss", bcsv_mem,  row_va,   1, 0xFFFFFFFE),
    ):
        mem = dict(bmem)
        mem[got_d60] = u8(init_b)
        mem[got_d68] = b"\x00" * 0x2c + u32(cval)
        h.run_both(0x017caf10, x_in={0: rva}, mem_init=mem,
                   check_ranges=[(got_d60, 1), (got_d68, 0x30)], check_x0=True, stubs={},
                   label=f"017caf10_{cname}")

    # 17: 0x017cc070 (HumanModelComp::getBoneNameTable — fast-path non-null + cold locked init)
    got_e08 = h.rd_clean64(0x042e8e08)
    got_e10 = h.rd_clean64(0x042e8e10)
    got_e18 = h.rd_clean64(0x042e8e18)
    got_e20 = h.rd_clean64(0x042e8e20)
    # Fast-path
    h.run_both(0x017cc070, mem_init={got_e08: u64(HEAP_BASE + 0x4000)},
               check_x0=True, stubs={}, label="017cc070_fast")
    # Cold path (guard already set -> skips cxa_guard_acquire, runs lock + vfn18 + 0x0298b970 + unlock)
    STUB_V18 = STUB_BASE + 0x800
    vt_s = HEAP_BASE + 0x4200
    h.run_both(0x017cc070,
               mem_init={
                   got_e08: u64(0),
                   got_e10: u8(1),
                   got_e18: u64(vt_s) + u64(0x03992059),
                   vt_s + 0x18: u64(STUB_V18),
               },
               check_ranges=[(got_e08, 8)],
               stubs={
                   0x0298b870: lambda ctx, sa: (ctx.log.append((sa, ctx.get_lr())), ctx.set_x(0, HEAP_BASE + 0x4300)),
                   0x029a25a0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                   0x029a25c0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                   STUB_V18:   lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                   0x0298b970: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_lr())),
               },
               check_x0=True, label="017cc070_cold_g1")
    # Cold path with guard == 0 (runs full string copy + cxa_guard_acquire/release)
    h.run_both(0x017cc070,
               mem_init={got_e08: u64(0), got_e10: u8(0), got_e18: b"\x00" * 0x40},
               check_ranges=[(got_e08, 8), (got_e18, 0x30)],
               stubs={
                   0x0298b870: lambda ctx, sa: (ctx.log.append((sa, ctx.get_lr())), ctx.set_x(0, HEAP_BASE + 0x4300)),
                   0x029a25a0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                   0x029a25c0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                   0x0320e3e0: lambda ctx, sa: (ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())), ctx.set_x(0, 1)),
                   0x0320e3f0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                   0x02990780: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                   0x0298b970: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_lr())),
               },
               uc_only_stubs={0x0320e430: plt_memcpy_silent},
               check_x0=True, label="017cc070_cold_g0")

    # 18: 0x017bc0b0 (HumanBase::getEquipState: fast [x0+0x60], guard==1, cold guard==0)
    self_h = HEAP_BASE + 0x5000
    h.run_both(0x017bc0b0, x_in={0: self_h}, mem_init={self_h + 0x60: u64(HEAP_BASE + 0x5200)},
               check_x0=True, stubs={}, label="017bc0b0_fast")
    h.run_both(0x017bc0b0, x_in={0: self_h}, mem_init={self_h + 0x60: u64(0), 0x044a2cb0: u8(1)},
               check_x0=True, stubs={}, label="017bc0b0_guard1")
    h.run_both(0x017bc0b0, x_in={0: self_h}, mem_init={self_h + 0x60: u64(0), 0x044a2cb0: u8(0)},
               stubs={
                   0x0320e3e0: lambda ctx, sa: (ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())), ctx.set_x(0, 1)),
                   0x017cd010: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
                   0x010001c0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_lr())),
                   0x0320e3f0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_lr())),
               },
               check_x0=True, label="017bc0b0_cold")

    # 19: 0x017bfcd0 (HumanBase::isGlobalFlag1 -> 0x01fe8ab0(&1) & 1)
    for rv in (0, 1, 2, 0xFF):
        def s_ab0(ctx, sa, r=rv):
            ctx.log.append((sa, struct.unpack("<I", ctx.rd(ctx.get_x(0), 4))[0], ctx.get_lr()))
            ctx.set_x(0, r)
        h.run_both(0x017bfcd0, stubs={0x01fe8ab0: s_ab0}, check_x0=True, label=f"017bfcd0_{rv}")

    # 20: 0x01dd5bf0 (Player::getActionCategory pure leaf)
    p70_va = HEAP_BASE + 0x5400
    for p70_v, cat in ((0, 0), (p70_va, 0), (p70_va, 0x76), (p70_va, 0xea), (p70_va, 0xeb), (p70_va, 0xffffffff)):
        h.run_both(0x01dd5bf0, x_in={0: self_h},
                   mem_init={self_h + 0x70: u64(p70_v), p70_va + 0x280: u32(cat)},
                   check_x0=True, stubs={}, label=f"01dd5bf0_{int(p70_v!=0)}_{cat:x}")

    # 21: 0x010470a0 (ModelComp::applyAnimSlot -> null / tail 0x02662eb0)
    for p890 in (0, HEAP_BASE + 0x5800):
        h.run_both(0x010470a0, x_in={0: self_h, 1: 0x42},
                   mem_init={self_h + 0x890: u64(p890)},
                   stubs={0x02662eb0: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_lr()))},
                   label=f"010470a0_{int(p890!=0)}")

    # 22: 0x01155b90 (ActorComp::dispatchVfnF8)
    STUB_VF8 = STUB_BASE + 0x880
    vt_a = HEAP_BASE + 0x5A00
    h.run_both(0x01155b90, x_in={0: self_h, 1: 0x99},
               mem_init={self_h: u64(vt_a), self_h + 0x284: u32(0x1234), vt_a + 0xf8: u64(STUB_VF8)},
               stubs={STUB_VF8: lambda ctx, sa: ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_lr()))},
               label="01155b90")

    # 23: 0x01046e10 (ModelComp::getCurAnimName -> null 0x04344110 / tail 0x026623f0)
    for p890 in (0, HEAP_BASE + 0x5C00):
        h.run_both(0x01046e10, x_in={0: self_h, 1: 1},
                   mem_init={self_h + 0x890: u64(p890)},
                   stubs={0x026623f0: lambda ctx, sa: (ctx.log.append((sa, ctx.get_x(0), ctx.get_x(1), ctx.get_lr())), ctx.set_x(0, HEAP_BASE + 0x5D00))},
                   check_x0=True, label=f"01046e10_{int(p890!=0)}")


def test_wave_l_leaves(h: Harness):
    """Wave L WL-P23-2d: Unicorn 0-ULP differential tests for 0x01046e30, 0x01155b60, 0x017bf0e0."""
    self_h = HEAP_BASE + 0x7000
    p890_v = HEAP_BASE + 0x8000
    p70_v  = HEAP_BASE + 0x8400
    arr_v  = HEAP_BASE + 0x9000

    # 24: 0x01046e30 (ModelComp::getCurAnimSlotStruct -> inlines 0x02662430 pure leaf)
    for p890, p70, w8, w9, w1 in [
        (0,      0,     0, 0, 0),
        (p890_v, 0,     0, 4, 2),
        (p890_v, p70_v, 4, 4, 0),
        (p890_v, p70_v, 4, 4, 2),
        (p890_v, p70_v, 4, 4, 4),   # w1 >= w8 -> idx=0
        (p890_v, p70_v, 5, 2, 3),   # w1 < w8, idx >= w9 -> fallback x10
        (p890_v, p70_v, 5, 0, 0),   # w9 == 0 -> fallback x10
        (p890_v, p70_v, 4, 4, 0xFFFFFFFF),
    ]:
        mem = {
            self_h + 0x890: u64(p890),
            p890_v + 0x70:  u64(p70),
            p890_v + 0x78:  u32(w9),
            p890_v + 0x80:  u64(arr_v),
            p70_v  + 0x18:  u32(w8),
        }
        h.run_both(0x01046e30, x_in={0: self_h, 1: w1}, mem_init=mem, stubs={},
                   check_x0=True, label=f"01046e30_{int(p890!=0)}_{int(p70!=0)}_{w8}_{w9}_{w1:x}")

    # 25: 0x01155b60 (ActorComp::setShadowSphereParams -> inlines 0x010192a0/0x01018f40 pure leaf)
    src_v = HEAP_BASE + 0x8800
    for pos, s0_b, s1_b in [
        ((1.25, -3.5, 42.0),    f32_bits(2.5),  f32_bits(0.75)),
        ((-0.0, 0.0, 1e-20),    0x80000000,     0x7FC00000),
        ((123.456, -78.9, 0.5), 0x3F800000,     0xBF800000),
    ]:
        mem = {
            src_v + 0: f32(pos[0]),
            src_v + 4: f32(pos[1]),
            src_v + 8: f32(pos[2]),
        }
        h.run_both(0x01155b60, x_in={0: self_h, 1: src_v},
                   q_in={0: s0_b, 1: s1_b},
                   mem_init=mem,
                   check_ranges=[(self_h + 0x368, 0x20)],
                   stubs={}, check_x0=True,
                   label=f"01155b60_{s0_b:08x}_{s1_b:08x}")

    # 26: 0x017bf0e0 (ActorBase::calcOffsetWorldPos 77i pure leaf, 0 FMA, exact fcvtzs!)
    p68_v = HEAP_BASE + 0x8C00
    # Null x8 -> returns Vec3 at *(0x042d4a48)
    h.run_both(0x017bf0e0, x_in={0: self_h}, q_in={0: f32_bits(5.0), 1: f32_bits(45.0)},
               mem_init={self_h + 0x68: u64(0)}, stubs={}, check_s012=True, label="017bf0e0_null")
    for px, py, pz, yaw, dist, deg in [
        (10.0,  2.5,  -20.0, 0x00000000, 1.0,    0.0),
        (10.0,  2.5,  -20.0, 0x40000000, 3.75,   90.0),
        (-5.25, 0.0,   12.5, 0x80000000, 10.0,  -45.0),
        (100.0, -3.125, 50.0, 0x12345678, 7.5,  135.25),
        (0.0,   0.0,    0.0, 0xABCDEF01, -2.5, -180.0),
        (1.5,  -1.5,    2.5, 0xFFFFFFFF, 0.0,    360.0),
        (33.3,  4.4,  -55.5, 0x7FFFFFFF, 12.34,  720.5),
        (-0.0,  0.0,   -0.0, 0x55555555, 1e-4,  -0.125),
        (8.0,   1.0,    9.0, 0x22222222, 4.0,    1e20),   # fcvtzs saturation +inf/huge
        (8.0,   1.0,    9.0, 0x22222222, 4.0,   -1e20),   # fcvtzs saturation -huge
    ]:
        mem = {
            self_h + 0x68: u64(p68_v),
            p68_v + 0x278: f32(px),
            p68_v + 0x27c: f32(py),
            p68_v + 0x280: f32(pz),
            p68_v + 0x2b4: u32(yaw),
        }
        h.run_both(0x017bf0e0, x_in={0: self_h},
                   q_in={0: f32_bits(dist), 1: f32_bits(deg)},
                   mem_init=mem, stubs={}, check_s012=True,
                   label=f"017bf0e0_y{yaw:08x}_d{dist}_a{deg}")
    # NaN degree edge case -> fcvtzs(NaN) == 0
    h.run_both(0x017bf0e0, x_in={0: self_h},
               q_in={0: f32_bits(2.0), 1: 0x7FC00000},
               mem_init={
                   self_h + 0x68: u64(p68_v),
                   p68_v + 0x278: f32(1.0), p68_v + 0x27c: f32(2.0), p68_v + 0x280: f32(3.0),
                   p68_v + 0x2b4: u32(0x33333333),
               },
               stubs={}, check_s012=True, label="017bf0e0_nan_deg")


def test_wave_j_footik_exact_pose_cache(td: Path):
    """Wave J2-D.3: Verify lock-free per-core [3][16] FootIK (0x017d2cf0) exact-pose cache."""
    harness_c = td / "footik_cache_test.c"
    harness_c.write_text(r"""
#include <stdint.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"

extern uint32_t t32_test_footik_core_id;
extern uint32_t t32_test_footik_frame_id;
extern uint64_t t32_test_footik_arena_hi;
extern void     t32_test_footik_cache_reset(void);
extern void     hle_game_017d2cf0(Cpu *c);

static uint32_t s_calls_26629f0 = 0u;
static uint32_t s_calls_1157270 = 0u;
static uint32_t s_cur_lv[3]     = { 0x3f800000u, 0x40000000u, 0x40400000u };
static uint32_t s_cur_rv[3]     = { 0xbf800000u, 0x3f000000u, 0xc0000000u };
static uint32_t s_item_va       = 0u;
static uint32_t s_row_va        = 0u;

void guest_call(Cpu *c, uint64_t addr) {
    uint8_t *m = c->mem;
    if (addr == 0x01010000ull || addr == 0x01010010ull) { // vt[+0xf8] and p80->vt[+0x10]
        c->x[0] = 1ull;
        return;
    }
    if (addr == 0x02ad78f0ull) { // ModelUnit 4x4->3x4 transpose
        uint32_t mdl  = (uint32_t)c->x[0];
        uint32_t dst  = (uint32_t)c->x[1];
        uint32_t bone = (uint32_t)c->x[2];
        uint32_t base = le_ld32(m + le_ld32(m + mdl + 0x110u) + 0x20u);
        uint32_t src  = base + (bone << 6);
        le_st32(m + dst + 0x0cu, le_ld32(m + src + 0x30u));
        le_st32(m + dst + 0x1cu, le_ld32(m + src + 0x34u));
        le_st32(m + dst + 0x2cu, le_ld32(m + src + 0x38u));
        return;
    }
    if (addr == 0x01157270ull) {
        s_calls_1157270++;
        return;
    }
    if (addr == 0x01046e30ull) {
        c->x[0] = (uint64_t)s_item_va;
        return;
    }
    if (addr == 0x017e58c0ull) {
        c->x[0] = (uint64_t)s_row_va;
        return;
    }
    if (addr == 0x026629f0ull) {
        s_calls_26629f0++;
        uint32_t lout = (uint32_t)c->x[1];
        uint32_t rout = (uint32_t)c->x[2];
        le_st32(m + lout + 0u, s_cur_lv[0]);
        le_st32(m + lout + 4u, s_cur_lv[1]);
        le_st32(m + lout + 8u, s_cur_lv[2]);
        le_st32(m + rout + 0u, s_cur_rv[0]);
        le_st32(m + rout + 4u, s_cur_rv[1]);
        le_st32(m + rout + 8u, s_cur_rv[2]);
        c->x[0] = 1ull;
        return;
    }
}

int run_footik_cache_tests(void) {
    static uint8_t mem[0x06900000u];
    memset(mem, 0, 0x06900000u);
    t32_test_footik_arena_hi = 0x06900000ull;
    t32_test_footik_cache_reset();

    const uint32_t B      = 0x06400000u;
    const uint32_t ZVEC   = B + 0x0010u;
    const uint32_t GUARD  = B + 0x0020u;
    const uint32_t FG_SL  = B + 0x0030u;
    const uint32_t FG     = B + 0x0040u;
    const uint32_t BI     = B + 0x0050u;
    const uint32_t BT     = B + 0x0060u;
    const uint32_t NULCH  = B + 0x00a0u;
    const uint32_t ITEM   = B + 0x0100u;
    const uint32_t ISTR   = B + 0x0180u;
    const uint32_t ROW    = B + 0x0200u;
    const uint32_t VT_S   = B + 0x0300u;
    const uint32_t VT_80  = B + 0x0400u;
    const uint32_t VT_MD  = B + 0x0500u;
    const uint32_t MU     = B + 0x0600u;
    const uint32_t ARR    = B + 0x0700u;
    const uint32_t EL0    = B + 0x0740u;
    const uint32_t MDL    = B + 0x0800u;
    const uint32_t SKEL   = B + 0x0a00u;
    const uint32_t BMAT   = B + 0x0c00u; // bone 1 @ +0x40, bone 2 @ +0x80
    const uint32_t P48    = B + 0x1000u;
    const uint32_t P68    = B + 0x1200u;
    const uint32_t P80    = B + 0x1600u;
    const uint32_t P890   = B + 0x1a00u;
    const uint32_t P70    = B + 0x1b00u;
    const uint32_t A20    = B + 0x1c00u;
    const uint32_t SOBJ   = B + 0x1d00u;
    const uint32_t X22    = B + 0x1e00u;
    const uint32_t SELF   = B + 0x10000u;

    s_item_va = ITEM;
    s_row_va  = ROW;
    le_st64(mem + 0x042d06b0u, (uint64_t)ZVEC);
    le_st64(mem + 0x042d0660u, (uint64_t)NULCH);
    le_st64(mem + 0x042d0668u, (uint64_t)(B + 0x00b0u));
    le_st64(mem + 0x042d0670u, (uint64_t)(B + 0x00b0u));
    le_st64(mem + 0x042d0678u, (uint64_t)(B + 0x00b0u));
    le_st64(mem + 0x042d0680u, (uint64_t)(B + 0x00b0u));
    le_st64(mem + 0x042d34c0u, (uint64_t)GUARD);
    le_st8(mem + GUARD, 1u);
    le_st64(mem + 0x042d0de8u, (uint64_t)FG_SL);
    le_st64(mem + FG_SL, (uint64_t)FG);
    le_st64(mem + 0x042e8d60u, (uint64_t)BI);
    le_st64(mem + 0x042e8d68u, (uint64_t)BT);
    le_st8(mem + BI, 1u);
    le_st32(mem + BT + 0x20u, 4u);
    le_st32(mem + BT + 0x24u, 5u);
    le_st32(mem + ROW, 1u); // non-zero row
    le_st8(mem + ROW + 4u, 0u); // flag1 = 1
    le_st8(mem + ROW + 5u, 0u); // flag2 = 1
    le_st64(mem + ITEM + 8u, (uint64_t)ISTR);
    mem[ISTR] = 'A';
    le_st64(mem + VT_S + 0xf8u, 0x01010000ull);
    le_st64(mem + VT_80 + 0x10u, 0x01010010ull);
    le_st64(mem + VT_MD + 0x70u, 0x02ad78f0ull);
    le_st64(mem + MU + 0x38u, (uint64_t)ARR);
    le_st64(mem + ARR, (uint64_t)EL0);
    le_st64(mem + EL0, (uint64_t)MDL);
    le_st64(mem + MDL, (uint64_t)VT_MD);
    le_st64(mem + MDL + 0x110u, (uint64_t)SKEL);
    le_st64(mem + SKEL + 0x20u, (uint64_t)BMAT);
    le_st32(mem + BMAT + 0x40u + 0x30u, 0x3f800000u); // foot1 x=1.0
    le_st32(mem + BMAT + 0x40u + 0x34u, 0x00000000u);
    le_st32(mem + BMAT + 0x40u + 0x38u, 0x40000000u);
    le_st32(mem + BMAT + 0x80u + 0x30u, 0xbf800000u); // foot2 x=-1.0
    le_st32(mem + BMAT + 0x80u + 0x34u, 0x00000000u);
    le_st32(mem + BMAT + 0x80u + 0x38u, 0x40400000u);

    le_st64(mem + SELF, (uint64_t)VT_S);
    le_st64(mem + SELF + 0x48u, (uint64_t)P48);
    le_st64(mem + SELF + 0x890u, (uint64_t)P890);
    le_st64(mem + SELF + 0x8a8u, (uint64_t)MU);
    le_st32(mem + SELF + 0xc0cu, 0x00010000u); // elem 0, bone 1
    le_st32(mem + SELF + 0xc1cu, 0x00020000u); // elem 0, bone 2
    le_st64(mem + P48 + 0x68u, (uint64_t)P68);
    le_st64(mem + P48 + 0x80u, (uint64_t)P80);
    le_st32(mem + P68 + 0x278u, 0x41200000u); // pos x=10
    le_st32(mem + P68 + 0x27cu, 0x00000000u);
    le_st32(mem + P68 + 0x280u, 0x41a00000u); // pos z=20
    le_st32(mem + P68 + 0x2b4u, 0x3f000000u); // yaw=0.5
    le_st64(mem + P80, (uint64_t)VT_80);
    le_st64(mem + P890 + 0x70u, (uint64_t)P70);
    le_st32(mem + P70 + 0x18u, 1u);
    le_st64(mem + P70 + 0x20u, (uint64_t)A20);
    le_st64(mem + A20, (uint64_t)SOBJ);
    le_st64(mem + SOBJ + 0x98u, (uint64_t)X22);
    le_st32(mem + SOBJ + 0xb4u, 0x3f800000u);
    le_st32(mem + X22 + 0xa0u, 2u);

    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = mem;
    c.sp  = (uint64_t)(B + 0x20000u);

    // 1. Frame 10 on Core 1: cold miss -> populates cache & writes outputs
    t32_test_footik_core_id  = 1u;
    t32_test_footik_frame_id = 10u;
    le_st8(mem + P80 + 0x2e0u, 0x10u);
    s_calls_26629f0 = 0u; s_calls_1157270 = 0u;
    c.x[0] = (uint64_t)SELF;
    hle_game_017d2cf0(&c);
    if (s_calls_26629f0 != 1u || s_calls_1157270 != 2u) return 1;
    if (le_ld8(mem + P80 + 0x2e0u) != 0x1fu) return 2;
    if (le_ld8(mem + SELF + 0x48d3u) != 1u || le_ld8(mem + SELF + 0x48e0u) != 1u) return 3;
    if (le_ld32(mem + SELF + 0x48d4u) != s_cur_lv[0] || le_ld32(mem + P80 + 0x2f8u) != s_cur_rv[2]) return 4;

    // 2. Frames 11..25 (15 consecutive frames): ALL HIT cache, restoring exact outputs & OR-mask!
    for (uint32_t k = 1u; k <= 15u; k++) {
        t32_test_footik_frame_id = 10u + k;
        le_st8(mem + P80 + 0x2e0u, 0x20u); // fresh base bits
        memset(mem + P80 + 0x2e4u, 0, 24u);
        c.x[0] = (uint64_t)SELF;
        hle_game_017d2cf0(&c);
        if (s_calls_26629f0 != 1u || s_calls_1157270 != 2u) return (int)(10u + k);
        if (le_ld8(mem + P80 + 0x2e0u) != 0x2fu) return 30;
        if (le_ld8(mem + SELF + 0x48d3u) != 1u || le_ld8(mem + SELF + 0x48e0u) != 1u) return 31;
        if (le_ld32(mem + SELF + 0x48d8u) != s_cur_lv[1] || le_ld32(mem + P80 + 0x2f4u) != s_cur_rv[1]) return 32;
    }

    // 3. Frame 26 (age 16 > 15): auto-refreshes!
    t32_test_footik_frame_id = 26u;
    s_cur_lv[0] = 0x41000000u;
    c.x[0] = (uint64_t)SELF;
    hle_game_017d2cf0(&c);
    if (s_calls_26629f0 != 2u || le_ld32(mem + SELF + 0x48d4u) != 0x41000000u) return 40;

    // 4. 1-ULP pos_x change -> instant miss (3)!
    t32_test_footik_frame_id = 27u;
    le_st32(mem + P68 + 0x278u, 0x41200001u);
    c.x[0] = (uint64_t)SELF; hle_game_017d2cf0(&c);
    if (s_calls_26629f0 != 3u) return 41;

    // 5. 1-ULP yaw change -> instant miss (4)!
    t32_test_footik_frame_id = 28u;
    le_st32(mem + P68 + 0x2b4u, 0x3f000001u);
    c.x[0] = (uint64_t)SELF; hle_game_017d2cf0(&c);
    if (s_calls_26629f0 != 4u) return 42;

    // 6. 1-ULP foot1_x change -> instant miss (5)!
    t32_test_footik_frame_id = 29u;
    le_st32(mem + BMAT + 0x40u + 0x30u, 0x3f800001u);
    c.x[0] = (uint64_t)SELF; hle_game_017d2cf0(&c);
    if (s_calls_26629f0 != 5u) return 43;

    // 7. 1-ULP foot2_z change -> instant miss (6)!
    t32_test_footik_frame_id = 30u;
    le_st32(mem + BMAT + 0x80u + 0x38u, 0x40400001u);
    c.x[0] = (uint64_t)SELF; hle_game_017d2cf0(&c);
    if (s_calls_26629f0 != 6u) return 44;

    // 8. Anim blend weight (as_s8_w) change -> instant miss (7)!
    t32_test_footik_frame_id = 31u;
    le_st32(mem + SOBJ + 0xb4u, 0x3f000000u);
    c.x[0] = (uint64_t)SELF; hle_game_017d2cf0(&c);
    if (s_calls_26629f0 != 7u) return 45;

    // 9. Wave L WL-P23-2d: Shared 64-slot (32-set x 2-way) cache hits ACROSS CORES (Core 2 & Core 0)!
    t32_test_footik_core_id = 2u;
    c.x[0] = (uint64_t)SELF; hle_game_017d2cf0(&c);
    if (s_calls_26629f0 != 7u) return 46;
    t32_test_footik_core_id = 0u;
    t32_test_footik_frame_id = 32u;
    c.x[0] = (uint64_t)SELF; hle_game_017d2cf0(&c);
    if (s_calls_26629f0 != 7u) return 47;

    // 10. Wave L 2-way set associativity: find SELF2 colliding in the same 32-set bucket!
    uint32_t self_set = (((SELF >> 4) * 2654435761u) >> 27) & 31u;
    uint32_t SELF2 = B + 0x30000u;
    while (((((SELF2 >> 4) * 2654435761u) >> 27) & 31u) != self_set) {
        SELF2 += 0x10u;
    }
    memcpy(mem + SELF2, mem + SELF, 0x4900u);
    // Cold miss for SELF2 -> installs into way 1 (8)
    t32_test_footik_core_id = 1u;
    t32_test_footik_frame_id = 33u;
    c.x[0] = (uint64_t)SELF2; hle_game_017d2cf0(&c);
    if (s_calls_26629f0 != 8u) return 48;
    // BOTH SELF and SELF2 now hit simultaneously across Core 2 & Core 0 (no eviction)!
    t32_test_footik_core_id = 2u;
    c.x[0] = (uint64_t)SELF;  hle_game_017d2cf0(&c);
    if (s_calls_26629f0 != 8u) return 49;
    t32_test_footik_core_id = 0u;
    c.x[0] = (uint64_t)SELF2; hle_game_017d2cf0(&c);
    if (s_calls_26629f0 != 8u) return 50;

    return 0;
}
""")
    lib_path = td / "libfootik_cache_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE",
        "-DT32_ENABLE_FOOTIK_CACHE_TEST",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t32_player_p23.c"),
        str(harness_c),
        "-lm",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("FOOTIK CACHE TEST COMPILE FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    clib = ctypes.CDLL(str(lib_path))
    clib.run_footik_cache_tests.restype = ctypes.c_int
    rc = clib.run_footik_cache_tests()
    assert rc == 0, f"FootIK exact-pose cache test failed rc={rc}!"


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    if not main_nso.exists():
        print(f"SKIP: main NSO not found at {main_nso}")
        sys.exit(0)

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        expected_pcs = sorted([
            0x0101c3a0, 0x0101c640, 0x0101d3d0, 0x0101d4f0,
            0x010466a0, 0x01046e10, 0x01046e30, 0x010470a0,
            0x01155b60, 0x01155b90,
            0x017bc0b0, 0x017bf0e0, 0x017bfcd0, 0x017caf10, 0x017cc070,
            0x017d1f10, 0x017d2810, 0x017d2ac0, 0x017d2cf0,
            0x017d35e0, 0x017e5770, 0x017e58c0, 0x017e5910,
            0x01da97a0, 0x01dd5bf0, 0x02ab6ad0,
        ])
        got_n = lib.test_t32_count()
        got_pcs = sorted(lib.test_t32_pc(i) for i in range(got_n))
        assert got_pcs == expected_pcs, f"Table PCs mismatch: {[hex(x) for x in got_pcs]}"

        h = Harness(main_nso, lib)
        test_017d35e0(h)
        test_02ab6ad0(h)
        test_010466a0(h)
        test_017d2810(h)
        test_017d2ac0(h)
        test_01da97a0(h)
        test_017d1f10(h)
        test_017d2cf0(h)
        test_wave_e_player_p23_callees(h)
        test_wave_l_leaves(h)
        test_wave_j_footik_exact_pose_cache(Path(td))
        print(f"PASS: game_hot_hle_t32_player_p23 ({h.passed} Unicorn vs C 0-ULP checks across all {got_n} PCs + Wave L shared 2-way FootIK cache)")


if __name__ == "__main__":
    main()
