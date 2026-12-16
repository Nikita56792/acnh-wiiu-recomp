#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t52_wave_m_render.c (all 6 registered PCs)
  + Cross-TU strong link & registration verification (t52 linked with t23_gsys).

Verifies for EVERY registered PC:
  - 0-ULP exact return registers (x0 / w0)
  - 0-ULP exact guest memory writes across all mutated structs & stack params
  - Exact callee invocation order, target PC, and arguments (including inlined
    leaves 0x029815b0/0x0297ebb0/0x0297e740/0x02aa9370/0x02ade800 executed live
    in Unicorn ARM64!)
  - Strict callee-saved guest register preservation (x19..x30, q8..q15, sp)
  - 100% table coverage assertion (tested_pcs == table_pcs)
"""
import os
import ctypes
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_PROT_ALL, UC_HOOK_CODE
from unicorn.arm64_const import (
    UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
    UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
    UC_ARM64_REG_X8, UC_ARM64_REG_X9, UC_ARM64_REG_X10, UC_ARM64_REG_X11,
    UC_ARM64_REG_X12, UC_ARM64_REG_X13, UC_ARM64_REG_X14, UC_ARM64_REG_X15,
    UC_ARM64_REG_X16, UC_ARM64_REG_X17, UC_ARM64_REG_X18, UC_ARM64_REG_X19,
    UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22, UC_ARM64_REG_X23,
    UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26, UC_ARM64_REG_X27,
    UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30, UC_ARM64_REG_SP,
    UC_ARM64_REG_PC,
    UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2, UC_ARM64_REG_Q3,
    UC_ARM64_REG_Q4, UC_ARM64_REG_Q5, UC_ARM64_REG_Q6, UC_ARM64_REG_Q7,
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
HEAP_SIZE  = 0x00500000
ARENA_SIZE = 0x06A00000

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

extern const GameHotHleEntry *game_hot_hle_t52_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t52_count(void) {
    uint32_t n = 0;
    game_hot_hle_t52_entries(&n);
    return n;
}

uint32_t test_t52_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t52_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t52_entries(&n);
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


def compile_host_lib(tmp_dir: Path) -> ctypes.CDLL:
    harness_c = tmp_dir / "harness_t52.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt52_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t52_wave_m_render.c"),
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
    lib.test_t52_count.restype = ctypes.c_uint32
    lib.test_t52_pc.argtypes = [ctypes.c_uint32]
    lib.test_t52_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    return lib


def load_relocated_nso(path: Path, base: int) -> tuple[bytes, int]:
    nso = Nso(str(path))
    img = bytearray(nso.image)
    for r_off, r_typ, _sym, r_add in nso.relocs:
        if r_typ == R_AARCH64_RELATIVE and r_off + 8 <= len(img):
            struct.pack_into("<Q", img, r_off, (base + r_add) & 0xFFFFFFFFFFFFFFFF)
    sz = (len(img) + 0xFFF) & ~0xFFF
    if len(img) < sz:
        img.extend(b"\x00" * (sz - len(img)))
    return bytes(img), sz


UC_XREGS = [
    UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
    UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
    UC_ARM64_REG_X8, UC_ARM64_REG_X9, UC_ARM64_REG_X10, UC_ARM64_REG_X11,
    UC_ARM64_REG_X12, UC_ARM64_REG_X13, UC_ARM64_REG_X14, UC_ARM64_REG_X15,
    UC_ARM64_REG_X16, UC_ARM64_REG_X17, UC_ARM64_REG_X18, UC_ARM64_REG_X19,
    UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22, UC_ARM64_REG_X23,
    UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26, UC_ARM64_REG_X27,
    UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
]
UC_QREGS = [
    UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2, UC_ARM64_REG_Q3,
    UC_ARM64_REG_Q4, UC_ARM64_REG_Q5, UC_ARM64_REG_Q6, UC_ARM64_REG_Q7,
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


def f32_bits(v: float) -> int:
    return struct.unpack("<I", struct.pack("<f", v))[0]


def bits_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


def u8(v: int) -> bytes:  return struct.pack("<B", v & 0xFF)
def u16(v: int) -> bytes: return struct.pack("<H", v & 0xFFFF)
def i16(v: int) -> bytes: return struct.pack("<h", v)
def u32(v: int) -> bytes: return struct.pack("<I", v & 0xFFFFFFFF)
def i32(v: int) -> bytes: return struct.pack("<i", v)
def u64(v: int) -> bytes: return struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF)
def f32(v: float) -> bytes: return struct.pack("<f", v)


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


class Harness:
    def __init__(self, main_nso: Path, lib: ctypes.CDLL):
        self.lib = lib
        self.table_pcs = {lib.test_t52_pc(i) for i in range(lib.test_t52_count())}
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
        self.tested_pcs: set[int] = set()

    def got_ptr(self, got_va: int) -> int:
        off = got_va - MAIN_BASE
        return struct.unpack("<Q", self.main_img_clean[off:off + 8])[0]

    def sp_init(self) -> int:
        return STACK_BASE + STACK_SIZE - 0x4000

    def run_both(
        self,
        pc: int,
        x_in: dict[int, int] = None,
        s_in: dict[int, float] = None,
        q_in: dict[int, int] = None,
        mem_init: dict[int, bytes] = None,
        check_ranges: list[tuple[int, int]] = None,
        stubs: dict[int, callable] = None,
        check_x0: bool = False,
        check_x0_w: bool = False,
        label: str = "",
    ):
        x_in = x_in or {}
        s_in = s_in or {}
        q_in = dict(q_in or {})
        for r, fval in s_in.items():
            q_in[r] = f32_bits(fval)
        mem_init = mem_init or {}
        check_ranges = check_ranges or []
        stubs = stubs or {}

        sp_init = self.sp_init()

        main_patches = []
        for addr, data in mem_init.items():
            if MAIN_BASE <= addr < MAIN_BASE + self.main_img_size:
                off = addr - MAIN_BASE
                main_patches.append((addr, bytes(self.main_img_clean[off:off + len(data)])))
        for addr, sz in check_ranges:
            if MAIN_BASE <= addr < MAIN_BASE + self.main_img_size:
                off = addr - MAIN_BASE
                main_patches.append((addr, bytes(self.main_img_clean[off:off + sz])))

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

        hooks = []
        self.mu.ctl_remove_cache(pc, pc + 4)
        for s_addr, s_fn in stubs.items():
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
        for r in range(8):
            self.mu.reg_write(UC_QREGS[r], q_in.get(r, 0) & ((1 << 128) - 1))
        for reg, val in zip(UC_CALLEE_SAVED, callee_x_sentinels):
            self.mu.reg_write(reg, val)
        for reg, val in zip(UC_V_CALLEE, callee_v_sentinels):
            self.mu.reg_write(reg, val)
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)

        try:
            self.mu.emu_start(pc, RET_LR, timeout=5_000_000, count=500_000)
        except Exception as e:
            cur_pc = self.mu.reg_read(UC_ARM64_REG_PC)
            cur_lr = self.mu.reg_read(UC_ARM64_REG_X30)
            raise AssertionError(
                f"[{label}] PC=0x{pc:08x}: Unicorn crashed at 0x{cur_pc:08x} (LR=0x{cur_lr:08x}): {e}"
            ) from e
        finally:
            for hk in hooks:
                self.mu.hook_del(hk)
            for s_addr in stubs:
                self.mu.ctl_remove_cache(s_addr, s_addr + 4)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_sp = self.mu.reg_read(UC_ARM64_REG_SP)
        uc_mem = {a: bytes(self.mu.mem_read(a, sz)) for a, sz in check_ranges}

        for addr, orig in reversed(main_patches):
            self.mu.mem_write(addr, orig)

        # ---- 2. Host C HLE ----
        base_ptr = ctypes.addressof(self.arena)
        ctypes.memset(base_ptr + HEAP_BASE, 0, zero_len)
        ctypes.memset(base_ptr + STACK_BASE, 0, STACK_SIZE)
        for addr, data in mem_init.items():
            ctypes.memmove(base_ptr + addr, data, len(data))

        c_log = []
        cpu = Cpu()
        cpu.mem = base_ptr
        cpu.sp = sp_init
        for r in range(9):
            cpu.x[r] = x_in.get(r, 0) & 0xFFFFFFFFFFFFFFFF
        for r in range(8):
            val = q_in.get(r, 0) & ((1 << 128) - 1)
            bs = val.to_bytes(16, "little")
            for k in range(16):
                cpu.v[r].b[k] = bs[k]
        for i, val in enumerate(callee_x_sentinels):
            cpu.x[19 + i] = val
        for i, val in enumerate(callee_v_sentinels):
            bs = val.to_bytes(16, "little")
            for k in range(16):
                cpu.v[8 + i].b[k] = bs[k]

        def c_cb(c_ptr, target):
            st = c_ptr.contents
            if target not in stubs:
                raise AssertionError(f"[{label}] Unexpected C guest_call to 0x{target:08x}")
            def c_get_x(r): return st.x[r]
            def c_set_x(r, v): st.x[r] = v & 0xFFFFFFFFFFFFFFFF
            def c_get_q(r): return int.from_bytes(bytes(st.v[r].b), "little")
            def c_set_q(r, v):
                bs = (v & ((1 << 128) - 1)).to_bytes(16, "little")
                for k in range(16):
                    st.v[r].b[k] = bs[k]
            def c_get_s_bits(r): return struct.unpack("<I", bytes(st.v[r].b[:4]))[0]
            def c_set_s_bits(r, u):
                bs = struct.pack("<I", u & 0xFFFFFFFF) + b"\x00" * 12
                for k in range(16):
                    st.v[r].b[k] = bs[k]
            def c_get_s(r): return bits_f32(c_get_s_bits(r))
            def c_set_s(r, val): c_set_s_bits(r, f32_bits(val))
            def c_get_sp(): return st.sp
            def c_get_lr(): return st.x[30]
            def c_rd(a, sz): return ctypes.string_at(base_ptr + a, sz)
            def c_wr(a, b): ctypes.memmove(base_ptr + a, b, len(b))
            c_ctx = StubCtx(c_get_x, c_set_x, c_get_q, c_set_q,
                            c_get_s, c_set_s, c_get_s_bits, c_set_s_bits,
                            c_get_sp, c_get_lr, c_rd, c_wr, c_log)
            stubs[target](c_ctx, target)

        self._cb_ref = GUEST_CALL_CB(c_cb)
        self.lib.test_set_guest_callback(self._cb_ref)
        found = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert found == 1, f"PC 0x{pc:08x} not found in T52 table"

        c_x0 = cpu.x[0]
        c_sp = cpu.sp
        c_mem = {a: ctypes.string_at(base_ptr + a, sz) for a, sz in check_ranges}

        for addr, orig in reversed(main_patches):
            ctypes.memmove(base_ptr + addr, orig, len(orig))

        # ---- 3. Bit-exact assertions ----
        assert c_sp == sp_init and uc_sp == sp_init, (
            f"[{label}] SP mismatch: uc=0x{uc_sp:x} c=0x{c_sp:x} init=0x{sp_init:x}"
        )
        for i, exp in enumerate(callee_x_sentinels):
            assert cpu.x[19 + i] == exp, (
                f"[{label}] Callee-saved x{19+i} clobbered: got 0x{cpu.x[19+i]:x}, exp 0x{exp:x}"
            )
        for i, exp in enumerate(callee_v_sentinels):
            got = int.from_bytes(bytes(cpu.v[8 + i].b), "little")
            assert got == exp, (
                f"[{label}] Callee-saved v{8+i} clobbered: got 0x{got:x}, exp 0x{exp:x}"
            )
        if check_x0:
            assert c_x0 == uc_x0, f"[{label}] x0 mismatch: uc=0x{uc_x0:016x} c=0x{c_x0:016x}"
        if check_x0_w:
            assert (c_x0 & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), (
                f"[{label}] w0 mismatch: uc=0x{uc_x0 & 0xFFFFFFFF:08x} c=0x{c_x0 & 0xFFFFFFFF:08x}"
            )
        assert c_log == uc_log, (
            f"[{label}] Callee log mismatch:\n  UC({len(uc_log)}): {uc_log}\n  C ({len(c_log)}): {c_log}"
        )
        for a, sz in check_ranges:
            if c_mem[a] != uc_mem[a]:
                for off in range(sz):
                    if c_mem[a][off] != uc_mem[a][off]:
                        raise AssertionError(
                            f"[{label}] Mem diff at 0x{a+off:08x} (base+0x{off:x}): "
                            f"uc={uc_mem[a][off:off+16].hex()} c={c_mem[a][off:off+16].hex()}"
                        )
        self.passed += 1
        self.tested_pcs.add(pc)


# ============================================================================
# 1. 0x02977960: sead::Framework::procDraw_
# ============================================================================

def test_02977960_procDraw(h: Harness):
    self_va   = HEAP_BASE + 0x1000
    self_vt   = HEAP_BASE + 0x1400
    dev_mgr   = HEAP_BASE + 0x1800
    cb_va     = HEAP_BASE + 0x1C00
    cmd_pool  = HEAP_BASE + 0x1D00
    ctrl_mem  = HEAP_BASE + 0x1E00
    cnt_buf   = HEAP_BASE + 0x1F00
    scr_pool  = HEAP_BASE + 0x2000
    p100_va   = HEAP_BASE + 0x2200
    p100_vt   = HEAP_BASE + 0x2300
    p1d0_va   = HEAP_BASE + 0x2400
    p1d0_vt   = HEAP_BASE + 0x2500
    x20_va    = HEAP_BASE + 0x2600
    x20_vt    = HEAP_BASE + 0x2700
    e8_va     = HEAP_BASE + 0x2800
    e8_vt     = HEAP_BASE + 0x2900
    r0_va     = HEAP_BASE + 0x3000
    r1_va     = HEAP_BASE + 0x4000
    r2_va     = HEAP_BASE + 0x5000

    # Stub addresses
    ST_HOOK   = STUB_BASE + 0x0100
    ST_ADDCMD = STUB_BASE + 0x0120
    ST_ADDCTL = STUB_BASE + 0x0140
    ST_BEGREC = STUB_BASE + 0x0160
    ST_ENDREC = STUB_BASE + 0x0180
    ST_BUFADR = STUB_BASE + 0x01A0
    ST_REPCNT = STUB_BASE + 0x01C0
    ST_SETSMP = STUB_BASE + 0x01E0
    ST_SETTEX = STUB_BASE + 0x0200
    ST_SETSCR = STUB_BASE + 0x0220
    ST_V108   = STUB_BASE + 0x0240
    ST_VF8    = STUB_BASE + 0x0260
    ST_RTTI   = STUB_BASE + 0x0280
    ST_DT20   = STUB_BASE + 0x02A0
    ST_E818   = STUB_BASE + 0x02C0

    got_addcmd = h.got_ptr(0x043186E8)
    got_addctl = h.got_ptr(0x043186F0)
    got_begrec = h.got_ptr(0x04318728)
    got_endrec = h.got_ptr(0x04318730)
    got_bufadr = h.got_ptr(0x042E7890)
    got_repcnt = h.got_ptr(0x043188A0)
    got_settex = h.got_ptr(0x04318900)
    got_setsmp = h.got_ptr(0x04318908)
    got_setscr = h.got_ptr(0x04318910)
    got_devmgr = h.got_ptr(0x042E7AD8)
    got_guard  = h.got_ptr(0x043192C0)
    got_rtti_o = h.got_ptr(0x043192C8)
    got_r0     = h.got_ptr(0x043192D8)
    got_r1     = h.got_ptr(0x043192E0)
    got_r2     = h.got_ptr(0x043192E8)

    # Case 0: early-out when (self+0x242 & 3) == 1
    self_early = bytearray(0x280)
    self_early[0x241] = 0x77
    self_early[0x242] = 0x81  # & 3 == 1
    h.run_both(
        0x02977960,
        x_in={0: self_va},
        mem_init={self_va: bytes(self_early)},
        check_ranges=[(self_va, 0x280)],
        stubs={},
        label="02977960_early_out",
    )

    # Matrix of active draw paths
    cases = [
        # (name, b242, hook, p100, p1d0, x20, rtti_ret, guard_b, acq_ret, b240, wrap_rings)
        ("full_all",      0, ST_HOOK, p100_va, p1d0_va, x20_va, 1, 1, 0, 0, False),
        ("no_hook_p100",  2, 0,       0,       0,       0,      0, 1, 0, 1, True),
        ("dt_from_p100",  3, ST_HOOK, p100_va, 0,       x20_va, 0, 0, 1, 1, False),
        ("guard_acq0",    0, 0,       p100_va, p1d0_va, x20_va, 1, 0, 0, 0, True),
        ("null_rings",    0, 0,       0,       0,       0,      0, 1, 0, 0, False),
    ]
    for (cname, b242, hook, p100, p1d0, x20, rtti_ret, guard_b, acq_ret, b240, wrap) in cases:
        self_b = bytearray(0x280)
        struct.pack_into("<Q", self_b, 0x000, self_vt)
        struct.pack_into("<Q", self_b, 0x040, x20)
        struct.pack_into("<Q", self_b, 0x098, hook)
        struct.pack_into("<I", self_b, 0x0C4, 0x20000)
        struct.pack_into("<I", self_b, 0x0C8, 0x4000)
        struct.pack_into("<Q", self_b, 0x100, p100)
        struct.pack_into("<Q", self_b, 0x158, 0xCAFEBABE)
        struct.pack_into("<Q", self_b, 0x178, cmd_pool)
        struct.pack_into("<Q", self_b, 0x180, ctrl_mem)
        struct.pack_into("<Q", self_b, 0x188, cb_va)
        struct.pack_into("<Q", self_b, 0x190, cnt_buf)
        struct.pack_into("<Q", self_b, 0x1A0, scr_pool)
        struct.pack_into("<I", self_b, 0x1A8, 0x8000)
        struct.pack_into("<Q", self_b, 0x1D0, p1d0)
        struct.pack_into("<Q", self_b, 0x1E8, e8_va)
        self_b[0x240] = b240
        self_b[0x241] = 1
        self_b[0x242] = b242

        r0_b = bytearray(0x800)
        r1_b = bytearray(0x600)
        r2_b = bytearray(0x600)
        for rb, off, w4, wcap, w10 in [
            (r0_b, 0x798, 0x120, 0x1000, 0xFFFFF800 if wrap else 0x500),
            (r1_b, 0x4F8, 0x240, 0x0800, 0xFFFFFA00 if wrap else 0x300),
            (r2_b, 0x500, 0x080, 0x0400, 0xFFFFFD00 if wrap else 0x180),
        ]:
            rb[off + 0x00] = 1
            struct.pack_into("<IIII", rb, off + 0x04, w4, wcap, 0xDEAD, w10)

        mem_init = {
            self_va: bytes(self_b),
            self_vt + 0xF8: u64(ST_VF8),
            self_vt + 0x108: u64(ST_V108),
            dev_mgr: b"\x00" * 0x240,
            p100_va: u64(p100_vt),
            p100_vt + 0x20: u64(ST_DT20),
            p1d0_va: u64(p1d0_vt),
            p1d0_vt + 0x20: u64(ST_DT20),
            x20_va: u64(x20_vt),
            x20_vt + 0x00: u64(ST_RTTI),
            e8_va: u64(e8_vt),
            e8_vt + 0x18: u64(ST_E818),
            r0_va: bytes(r0_b),
            r1_va: bytes(r1_b),
            r2_va: bytes(r2_b),
            got_addcmd: u64(ST_ADDCMD),
            got_addctl: u64(ST_ADDCTL),
            got_begrec: u64(ST_BEGREC),
            got_endrec: u64(ST_ENDREC),
            got_bufadr: u64(ST_BUFADR),
            got_repcnt: u64(ST_REPCNT),
            got_settex: u64(ST_SETTEX),
            got_setsmp: u64(ST_SETSMP),
            got_setscr: u64(ST_SETSCR),
            got_devmgr: u64(dev_mgr),
            got_guard:  u8(guard_b) + b"\x00" * 7,
            got_rtti_o: u64(0x1122334455667788),
            got_r0:     u64(0 if cname == "null_rings" else r0_va),
            got_r1:     u64(0 if cname == "null_rings" else r1_va),
            got_r2:     u64(0 if cname == "null_rings" else r2_va),
        }

        buf_addr_calls = [0]

        def _bufadr(ctx, _a):
            buf_addr_calls[0] += 1
            ctx.log.append(("BufAddr", ctx.get_x(0)))
            ctx.set_x(0, 0x0000001000001000 + 0x100 * buf_addr_calls[0])

        def _endrec(ctx, _a):
            ctx.log.append(("EndRec", ctx.get_x(0), ctx.rd(dev_mgr + 0x200, 1)))
            ctx.set_x(0, 0x00000022AABBCCDD)

        def _ctx_init(ctx, _a):
            ctx.log.append(("029820a0", ctx.get_x(0) == h.sp_init() - 0x130))

        def _p100_apply(ctx, _a):
            ctx.log.append(("029a6140", ctx.get_x(0), ctx.rd(ctx.get_x(1) + 0xC0, 8)))

        def _dt_draw(ctx, _a):
            ctx.log.append(("dt_v20", ctx.get_x(0), ctx.rd(ctx.get_x(1) + 0xC0, 8), ctx.get_x(2)))

        def _ctx_dtor(ctx, _a):
            ctx.log.append(("029820f0", ctx.get_x(0) == h.sp_init() - 0x130))

        def _rtti(ctx, _a, _ret=rtti_ret):
            ctx.log.append(("rtti", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, _ret)

        def _acq(ctx, _a, _ret=acq_ret):
            ctx.log.append(("cxa_acq", ctx.get_x(0)))
            ctx.set_x(0, _ret)

        def _rel(ctx, _a):
            ctx.log.append(("cxa_rel", ctx.get_x(0), ctx.rd(got_rtti_o, 8)))
            ctx.wr(got_guard, u8(1))

        stubs = {
            ST_HOOK:   lambda ctx, _a: ctx.log.append(("hook", ctx.get_x(0))),
            0x029820A0: _ctx_init,
            ST_ADDCMD: lambda ctx, _a: ctx.log.append(("AddCmd", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3))),
            ST_ADDCTL: lambda ctx, _a: ctx.log.append(("AddCtl", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
            ST_BEGREC: lambda ctx, _a: ctx.log.append(("BegRec", ctx.get_x(0))),
            ST_BUFADR: _bufadr,
            ST_REPCNT: lambda ctx, _a: ctx.log.append(("RepCnt", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.rd(dev_mgr + 0x200, 1))),
            ST_SETSMP: lambda ctx, _a: ctx.log.append(("SetSmp", ctx.get_x(0), ctx.get_x(1))),
            ST_SETTEX: lambda ctx, _a: ctx.log.append(("SetTex", ctx.get_x(0), ctx.get_x(1))),
            ST_SETSCR: lambda ctx, _a: ctx.log.append(("SetScr", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3))),
            0x029A6140: _p100_apply,
            ST_V108:   lambda ctx, _a: ctx.log.append(("v108", ctx.get_x(0), ctx.get_x(1))),
            0x0320E3E0: _acq,
            0x0320E3F0: _rel,
            ST_RTTI:   _rtti,
            0x0297ABF0: lambda ctx, _a: ctx.log.append(("0297abf0", ctx.get_x(0))),
            ST_DT20:   _dt_draw,
            ST_ENDREC: _endrec,
            ST_VF8:    lambda ctx, _a: ctx.log.append(("vf8", ctx.get_x(0))),
            0x029820F0: _ctx_dtor,
            ST_E818:   lambda ctx, _a: ctx.log.append(("e8_v18", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
            # NOTE: 0x029815b0, 0x0297ebb0, 0x0297e740 are intentionally UNSTUBBED
            # so Unicorn runs real ARM64 ring resets and we diff r0/r1/r2 bytes!
        }

        # Reset counter between UC and C runs via closure re-init? Wait: _bufadr runs
        # twice in UC and twice in C — reset via BegRec!
        def _begrec(ctx, _a):
            buf_addr_calls[0] = 0
            ctx.log.append(("BegRec", ctx.get_x(0)))
        stubs[ST_BEGREC] = _begrec

        h.run_both(
            0x02977960,
            x_in={0: self_va},
            mem_init=mem_init,
            check_ranges=[
                (self_va, 0x280),
                (dev_mgr + 0x200, 16),
                (got_rtti_o, 8),
                (r0_va + 0x790, 0x28),
                (r1_va + 0x4F0, 0x28),
                (r2_va + 0x4F8, 0x28),
            ],
            stubs=stubs,
            label=f"02977960_{cname}",
        )


# ============================================================================
# 2. 0x02b08d40: gsys::ModelSceneView::drawEffectPass
# ============================================================================

def test_02b08d40_drawEffectPass(h: Harness):
    view_va = HEAP_BASE + 0x1000
    fx_va   = HEAP_BASE + 0x1600
    rbm_va  = HEAP_BASE + 0x1A00
    rb_arr  = HEAP_BASE + 0x2000   # 2 entries * 0x2558 = 0x4AB0
    cam_arr = HEAP_BASE + 0x8000   # 3 cams * 0x410
    db8_obj = HEAP_BASE + 0xA000
    a6_va   = HEAP_BASE + 0xA600
    ctx_va  = HEAP_BASE + 0xB000

    got_db8 = h.got_ptr(0x042E7DB8)

    # Early-out 1: (view+0x3c9 & 3) != 3
    for b3c9 in (0x00, 0x01, 0x02, 0xFC):
        vb = bytearray(0x400)
        vb[0x3C9] = b3c9
        h.run_both(
            0x02B08D40,
            x_in={0: view_va, 1: ctx_va, 2: rbm_va, 3: 8, 4: 0x33, 6: a6_va},
            mem_init={view_va: bytes(vb), got_db8: u64(db8_obj)},
            check_ranges=[(view_va, 0x400)],
            stubs={},
            label=f"02b08d40_early_3c9_{b3c9:02x}",
        )

    # Early-out 2: obj_db8 == 0
    vb = bytearray(0x400)
    vb[0x3C9] = 0x03
    h.run_both(
        0x02B08D40,
        x_in={0: view_va, 1: ctx_va, 2: rbm_va, 3: 8, 4: 0x33, 6: 0},
        mem_init={view_va: bytes(vb), got_db8: u64(0)},
        check_ranges=[(view_va, 0x400)],
        stubs={},
        label="02b08d40_early_null_db8",
    )

    # Active & hasGroupMaskA == 0 cases
    cases = [
        # (name, has_grp, db8_flag, pass_id, b3c9, vid, r_cap, use_a6, cam_idx, zero_db8_after)
        ("no_groups",      0, 0, 8,    0x03, 0, 2, True,  0, False),
        ("std_pass7",      1, 0, 7,    0x03, 0, 2, False, 0, False),
        ("std_pass8_v1",   1, 1, 8,    0x07, 1, 2, True,  2, False),
        ("std_pass17_b3",  1, 1, 0x17, 0x0F, 1, 2, True,  1, False),
        ("std_pass14_b3",  1, 1, 0x14, 0x0B, 0, 2, True,  0, False),
        ("std_pass1a_oob", 1, 1, 0x1A, 0x03, 3, 2, True,  1, False),
        ("null_db8_after", 1, 1, 8,    0x07, 0, 2, True,  0, True),
        ("signed_zeros",   1, 0, 9,    0x03, 0, 2, False, 0, False),
    ]
    for (cname, has_grp, db8_flag, pass_id, b3c9, vid, r_cap, use_a6, cam_idx, zero_after) in cases:
        vb = bytearray(0x400)
        vb[0x008] = vid
        struct.pack_into("<Q", vb, 0x018, cam_arr)
        vb[0x3C9] = b3c9
        struct.pack_into("<Q", vb, 0x3E0, fx_va)

        fx_b = bytearray(0x140)
        struct.pack_into("<I", fx_b, 0x108, 5)

        rbm_b = bytearray(0x40)
        struct.pack_into("<I", rbm_b, 0x08, r_cap)
        struct.pack_into("<Q", rbm_b, 0x10, rb_arr)

        db8_b = bytearray(0x400)
        struct.pack_into("<Q", db8_b, 0x018, 0x06499000)
        db8_b[0x39C] = db8_flag

        a6_b = bytearray(0x80)
        a6_b[0x39] = cam_idx

        # Non-trivial camera matrices & projection params with varied signs/magnitudes
        cam_b = bytearray(0x410 * 3)
        for ci in range(3):
            base = ci * 0x410
            # 3x4 view matrix (row-major float)
            if cname == "signed_zeros":
                vm = [
                    0.0,  -0.0,  0.0,  1.0,
                   -0.0,   0.0, -0.0, -0.0,
                    0.0,   0.0,  0.0,  0.0,
                ]
            else:
                vm = [
                    0.8660254,  -0.25 + ci * 0.1,  0.4330127,  -12.375 + ci * 3.125,
                    0.5,         0.8660254,       -0.0,          7.625 - ci * 1.5,
                   -0.3535534,   0.4330127,        0.8291562,  -41.125 - ci * 2.25,
                ]
            for k, val in enumerate(vm):
                struct.pack_into("<f", cam_b, base + k * 4, val)
            # 4x4 projection at +0xc0
            for k in range(16):
                struct.pack_into("<f", cam_b, base + 0xC0 + k * 4, float(k + 1 + ci) * 0.25)
            # scalar params at +0x140..+0x160
            for off, uval in [
                (0x140, 0x3DCCCCCD + ci),
                (0x144, 0x447A0000 + ci),
                (0x148, 0x3F400000 + ci),
                (0x14C, 0x3FC00000 + ci),
                (0x154, 0x40000000 + ci),
                (0x15C, 0x44A00000 + ci),
                (0x160, 0x44340000 + ci),
            ]:
                struct.pack_into("<I", cam_b, base + off, uval)

        def _f80(ctx, _a, _hg=has_grp, _za=zero_after):
            ctx.log.append(("02b52f80", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))
            if _za:
                ctx.wr(got_db8, u64(0))
            ctx.set_x(0, _hg)

        def _ce0(ctx, _a):
            ctx.log.append(("02b4fce0", ctx.get_x(0), ctx.get_x(1), ctx.rd(fx_va, 16)))

        def _790(ctx, _a):
            p5 = ctx.get_x(5)
            buf = ctx.rd(p5, 0xD0)
            ctx.log.append((
                "02b52790",
                ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3),
                ctx.get_x(4), ctx.get_x(6), buf.hex(),
            ))

        stubs = {
            0x02B52F80: _f80,
            0x02B4FCE0: _ce0,
            0x02B52790: _790,
        }

        h.run_both(
            0x02B08D40,
            x_in={0: view_va, 1: ctx_va, 2: rbm_va, 3: pass_id, 4: 0x42, 5: 0x999, 6: a6_va if use_a6 else 0},
            mem_init={
                view_va: bytes(vb),
                fx_va:   bytes(fx_b),
                rbm_va:  bytes(rbm_b),
                cam_arr: bytes(cam_b),
                db8_obj: bytes(db8_b),
                a6_va:   bytes(a6_b),
                got_db8: u64(db8_obj),
            },
            check_ranges=[(fx_va, 0x20)],
            stubs=stubs,
            label=f"02b08d40_{cname}",
        )


# ============================================================================
# 3. 0x02adf330: gsys::ModelSceneView::applyRenderBuffer
# ============================================================================

def test_02adf330_applyRenderBuffer(h: Harness):
    view_va = HEAP_BASE + 0x1000
    ctx_va  = HEAP_BASE + 0x1400
    rb_va   = HEAP_BASE + 0x1800
    vp_va   = HEAP_BASE + 0x1C00

    # Case 1: rb == 0
    vb0 = bytearray(0x340)
    h.run_both(
        0x02ADF330,
        x_in={0: view_va, 1: ctx_va},
        mem_init={view_va: bytes(vb0)},
        check_ranges=[],
        stubs={},
        check_x0=True,
        label="02adf330_null_rb",
    )

    # Case 2: rb != 0
    vb1 = bytearray(0x340)
    struct.pack_into("<Q", vb1, 0x318, rb_va)
    struct.pack_into("<Q", vb1, 0x320, vp_va)
    stubs = {
        0x029A6140: lambda ctx, _a: ctx.log.append(("029a6140", ctx.get_x(0), ctx.get_x(1))),
        0x029A9960: lambda ctx, _a: (
            ctx.log.append(("029a9960", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
            ctx.set_x(0, 0x12345678),
        ),
    }
    h.run_both(
        0x02ADF330,
        x_in={0: view_va, 1: ctx_va},
        mem_init={view_va: bytes(vb1)},
        check_ranges=[],
        stubs=stubs,
        check_x0=True,
        label="02adf330_active",
    )


# ============================================================================
# 4. 0x02b265b0: gsys::ModelSceneShadow::drawShadowMask
# ============================================================================

def test_02b265b0_drawShadowMask(h: Harness):
    self_va = HEAP_BASE + 0x1000   # size 0x1400
    p8_va   = HEAP_BASE + 0x2600   # size 0xC00
    sm_va   = HEAP_BASE + 0x3400   # size 0x900
    sm_arr  = HEAP_BASE + 0x4000   # 2 * 0x13E8 = 0x27D0
    sv_arr  = HEAP_BASE + 0x7000   # 2 * 0x1010 = 0x2020
    c_arr   = HEAP_BASE + 0xA000   # 3 * 0x5D0  = 0x1170
    d_ptr   = HEAP_BASE + 0xB400
    ao_va   = HEAP_BASE + 0xB800   # size 0x700
    ao_arr  = HEAP_BASE + 0xC000   # 2 * 0x678
    rbm_va  = HEAP_BASE + 0xD000
    rb_arr  = HEAP_BASE + 0xE000   # 2 * 0x2558 = 0x4AB0
    view_va = HEAP_BASE + 0x14000  # size 0x400
    gb78_va = HEAP_BASE + 0x14800
    ctx_va  = HEAP_BASE + 0x15000

    got_b78 = h.got_ptr(0x042D1B78)

    # Early-outs
    for ename, f5f0, sm_ptr, f468 in [
        ("f5f0_zero", 0, sm_va, 1),
        ("sm_null",   1, 0,     1),
        ("f468_zero", 1, sm_va, 0),
    ]:
        sb = bytearray(0x1400)
        struct.pack_into("<Q", sb, 0x008, p8_va)
        struct.pack_into("<Q", sb, 0x430, sm_ptr)
        p8b = bytearray(0xC00)
        p8b[0x5F0] = f5f0
        smb = bytearray(0x900)
        smb[0x468] = f468
        h.run_both(
            0x02B265B0,
            x_in={0: self_va, 1: ctx_va, 2: view_va, 3: rbm_va},
            mem_init={self_va: bytes(sb), p8_va: bytes(p8b), sm_va: bytes(smb)},
            check_ranges=[(sm_va, 0x900)],
            stubs={},
            label=f"02b265b0_early_{ename}",
        )

    # Full matrix covering cascades 0/1/2/3, cap clamp, b558 override, static shadow volume, AO on/off, r_ent flags
    cases = [
        # (name, vid, b558, sidx, svid, nc, c_cap, sm528, sm548, c_vol, ao_on, r8, r9)
        ("nc3_ao_custom",  0, 0, 0, 0, 3, 3, 1, 0, "ok",    True,  1, 0x20),
        ("nc3_b558_match", 1, 1, 0, 1, 3, 3, 1, 0, "ok",    True,  0, 0x00),
        ("nc2_b558_miss",  1, 1, 0, 0, 2, 1, 1, 0, "fail0", False, 1, 0x20),
        ("nc1_vol_fail1",  0, 0, 0, 0, 1, 3, 1, 0, "fail1", False, 0, 0x00),
        ("nc0_vol_fail2",  0, 0, 0, 0, 0, 3, 1, 0, "fail2", True,  1, 0x00),
        ("nc3_cap2_no528", 0, 0, 0, 0, 3, 2, 0, 0, "ok",    True,  1, 0x20),
        ("nc3_548_set",    1, 0, 0, 0, 3, 3, 1, 1, "ok",    False, 1, 0x20),
        ("nc2_vol_nan",    0, 0, 0, 0, 2, 3, 1, 0, "nan",   True,  1, 0x20),
    ]
    for (cname, vid, b558, sidx, svid, nc, c_cap, sm528, sm548, c_vol, ao_on, r8, r9) in cases:
        sb = bytearray(0x1400)
        struct.pack_into("<Q", sb, 0x008, p8_va)
        struct.pack_into("<Q", sb, 0x420, ao_va if ao_on else 0)
        struct.pack_into("<Q", sb, 0x430, sm_va)
        sb[0x43C] = 1
        struct.pack_into("<I", sb, 0x478, 2)
        struct.pack_into("<Q", sb, 0x480, sv_arr)
        sb[0x558] = b558
        sb[0x559] = sidx & 0xFF
        sb[0x55A] = svid & 0xFF
        struct.pack_into("<f", sb, 0x55C, 0.0025)
        struct.pack_into("<Q", sb, 0x1330, 0x06477000)
        # Custom AABB min [0x1340..0x1348] vs max [0x134c..0x1354]
        mins = [1.0, 2.0, 3.0]
        maxs = [10.0, 20.0, 30.0]
        if c_vol == "fail0":
            mins[0] = 15.0
        elif c_vol == "fail1":
            mins[1] = 25.0
        elif c_vol == "fail2":
            mins[2] = 35.0
        elif c_vol == "nan":
            mins[1] = float("nan")
        for i in range(3):
            struct.pack_into("<f", sb, 0x1340 + i * 4, mins[i])
            struct.pack_into("<f", sb, 0x134C + i * 4, maxs[i])

        p8b = bytearray(0xC00)
        p8b[0x510] = 1
        p8b[0x5F0] = 1
        p8b[0x650] = 1 if ao_on else 0
        p8b[0xB90] = 1 if ao_on else 0

        smb = bytearray(0x900)
        struct.pack_into("<I", smb, 0x1D0, 2)
        struct.pack_into("<Q", smb, 0x1D8, sm_arr)
        struct.pack_into("<I", smb, 0x1E0, 0x10 if ao_on else 0x11)
        smb[0x468] = 1
        smb[0x528] = sm528
        smb[0x548] = sm548

        aob = bytearray(0x700)
        struct.pack_into("<I", aob, 0x1D0, 2)
        struct.pack_into("<Q", aob, 0x1D8, ao_arr)
        aob[0x6C8] = 1 if ao_on else 0

        # Populate both sv_arr[0] and sv_arr[1]
        svb = bytearray(0x1010 * 2)
        for si in range(2):
            base = si * 0x1010
            struct.pack_into("<i", svb, base + 0x238, nc)
            struct.pack_into("<Q", svb, base + 0x318, d_ptr)
            struct.pack_into("<I", svb, base + 0x370, c_cap)
            struct.pack_into("<Q", svb, base + 0x378, c_arr)
            struct.pack_into("<Q", svb, base + 0x550, 0x06488000 + si * 0x100)

        cb = bytearray(0x5D0 * 3)
        for ci in range(3):
            for k in range(16):
                struct.pack_into("<f", cb, ci * 0x5D0 + 0x2E0 + k * 4, float(ci * 16 + k + 1) * 0.5)

        db = bytearray(0x40)
        struct.pack_into("<ffff", db, 0x00, 0.0, 12.5, 45.25, 120.75)

        rbmb = bytearray(0x40)
        struct.pack_into("<I", rbmb, 0x08, 2)
        struct.pack_into("<Q", rbmb, 0x10, rb_arr)

        rbb = bytearray(0x2558 * 2)
        for ri in range(2):
            rbb[ri * 0x2558 + 8] = r8
            rbb[ri * 0x2558 + 9] = r9

        vb = bytearray(0x400)
        vb[8] = vid
        struct.pack_into("<Q", vb, 0x40, 0x00000000DEADBEEF)  # old slot 4 tex ptr

        gb78b = bytearray(0x100)
        struct.pack_into("<Q", gb78b, 0xC0, 0x06466000)

        def _a960(ctx, _a):
            mats  = ctx.rd(ctx.get_x(2), 0xC0)
            dists = ctx.rd(ctx.get_x(3), 0x0C)
            ctx.log.append((
                "02aaa960",
                ctx.get_x(0), ctx.get_x(1), ctx.get_x(4),
                mats.hex(), dists.hex(),
                ctx.rd(sm_va + 0x814, 16).hex(),
            ))

        def _a890(ctx, _a):
            ctx.log.append(("02aaa890", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))

        def _b370(ctx, _a):
            param = ctx.rd(ctx.get_x(1), 0x30)
            ctx.log.append(("02aab370", ctx.get_x(0), param.hex()))

        stubs = {
            0x02AAA960: _a960,
            0x02AAA890: _a890,
            0x02AAB370: _b370,
            # NOTE: 0x02aa9370 and 0x02ade800 are UNSTUBBED so Unicorn runs real ARM64!
        }

        h.run_both(
            0x02B265B0,
            x_in={0: self_va, 1: ctx_va, 2: view_va, 3: rbm_va},
            mem_init={
                self_va: bytes(sb),
                p8_va:   bytes(p8b),
                sm_va:   bytes(smb),
                sm_arr:  b"\xAA" * (0x13E8 * 2),
                sv_arr:  bytes(svb),
                c_arr:   bytes(cb),
                d_ptr:   bytes(db),
                ao_va:   bytes(aob),
                rbm_va:  bytes(rbmb),
                rb_arr:  bytes(rbb),
                view_va: bytes(vb),
                gb78_va: bytes(gb78b),
                got_b78: u64(gb78_va),
            },
            check_ranges=[
                (sm_va + 0x1E0, 4),
                (sm_va + 0x814, 16),
                (sm_arr, 0x13E8 * 2),
                (view_va, 0x200),
            ],
            stubs=stubs,
            label=f"02b265b0_{cname}",
        )


# ============================================================================
# 5. 0x02ab6b80: gsys::ModelUnit virtual dispatch thunk
# ============================================================================

def test_02ab6b80_thunk(h: Harness):
    self_va = HEAP_BASE + 0x1000
    idx_va  = HEAP_BASE + 0x1100
    arr_mid = HEAP_BASE + 0x2000  # allow negative i0 indexing too!
    node_va = HEAP_BASE + 0x3000
    obj_va  = HEAP_BASE + 0x3100
    vt_va   = HEAP_BASE + 0x3200
    ST_V50  = STUB_BASE + 0x0400

    for i0, i1 in [(0, 0), (3, 17), (-2, -1), (5, -32768), (-1, 32767)]:
        stubs = {
            ST_V50: lambda ctx, _a: (
                ctx.log.append(("v50", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
                ctx.set_x(0, 0x55AA0000 | (ctx.get_x(2) & 0xFFFF)),
            ),
        }
        h.run_both(
            0x02AB6B80,
            x_in={0: self_va, 1: idx_va, 2: 0x06412345},
            mem_init={
                self_va + 0x38: u64(arr_mid),
                idx_va: i16(i0) + i16(i1),
                arr_mid + i0 * 8: u64(node_va),
                node_va: u64(obj_va),
                obj_va: u64(vt_va),
                vt_va + 0x50: u64(ST_V50),
            },
            check_ranges=[],
            stubs=stubs,
            check_x0=True,
            label=f"02ab6b80_i0_{i0}_i1_{i1}",
        )


# ============================================================================
# 6. 0x02ae3bf0: gsys::ModelScene empty predicate leaf
# ============================================================================

def test_02ae3bf0_return0(h: Harness):
    for x0_in in (0, 1, 0xDEADBEEFCAFEBABE):
        h.run_both(
            0x02AE3BF0,
            x_in={0: x0_in, 1: 0x1234},
            check_x0=True,
            label=f"02ae3bf0_{x0_in:x}",
        )


# ============================================================================
# Non-standalone cross-TU strong link + registration + t23->t52 wiring check
# ============================================================================

def test_cross_tu_link_and_register(tmp_dir: Path, table_pcs: set[int]):
    (tmp_dir / "rt.h").write_text(
        '#include_next "rt.h"\n'
        '#undef ACNH_HOT\n'
        '#define ACNH_HOT\n'
        '#ifndef ACNH_COLD\n'
        '#define ACNH_COLD\n'
        '#endif\n'
    )
    mock_c = tmp_dir / "mock_rt_t52.c"
    mock_c.write_text(r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cpu.h"
#include "game_hot_hle.h"

typedef void (*HostFn)(Cpu *);
extern void hle_t52_register(void);
extern const GameHotHleEntry *game_hot_hle_t52_entries(uint32_t *out_count);
extern void hle_game_02adf330(Cpu *c);
extern void hle_game_02b08d40(Cpu *c);
extern void hle_game_02b265b0(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;
static uint32_t g_override_count = 0u;
static uint64_t g_override_pcs[64];
static uint32_t g_nvn_reg_count = 0u;
static uint32_t g_nvn_dummy_va = 0x05000000u;
static uint32_t g_rt_dispatch_calls = 0u;

uint64_t hle_register(const char *name, HostFn fn) {
    (void)name; (void)fn;
    g_nvn_reg_count++;
    g_nvn_dummy_va += 4u;
    return g_nvn_dummy_va;
}
void hle_override(uint64_t pc, GuestFn fn, const char *name) {
    (void)fn; (void)name;
    if (g_override_count < 64u) g_override_pcs[g_override_count] = pc;
    g_override_count++;
}
void rt_dispatch(Cpu *c) { (void)c; g_rt_dispatch_calls++; }
void guest_call(Cpu *c, uint64_t addr) { (void)c; (void)addr; }
uint32_t rt_current_core(const Cpu *c) { (void)c; return 1u; }
uint64_t rt_ticks(void) { return 0ull; }
void hle_sead_cs_lock(Cpu *c) { (void)c; }
void hle_sead_cs_unlock(Cpu *c) { (void)c; }
void hle_game_029d9dc0(Cpu *c) { (void)c; }
void hle_game_02ab8640(Cpu *c) { (void)c; }
void hle_game_02abd050(Cpu *c) { (void)c; }
void hle_game_02adea80(Cpu *c) { (void)c; }
void hle_game_02b52cd0(Cpu *c) { (void)c; }
void hle_nvnCommandBufferAddCommandMemory(Cpu * __restrict c) { (void)c; }
void hle_nvnCommandBufferAddControlMemory(Cpu * __restrict c) { (void)c; }
void hle_nvnCommandBufferBeginRecording(Cpu * __restrict c) { (void)c; }
void hle_nvnCommandBufferEndRecording(Cpu * __restrict c) { (void)c; }
void hle_nvnCommandBufferReportCounter(Cpu * __restrict c) { (void)c; }
void hle_nvnCommandBufferSetTexturePool(Cpu * __restrict c) { (void)c; }
void hle_nvnCommandBufferSetSamplerPool(Cpu * __restrict c) { (void)c; }
void hle_nvnCommandBufferSetShaderScratchMemory(Cpu * __restrict c) { (void)c; }
void hle_nvnBufferGetAddress(Cpu * __restrict c) { (void)c; }
int  acnh_perf_is_shadow_skipped(void) { return 0; }
int  acnh_perf_should_skip_zprepass(void) { return 0; }
void acnh_perf_note_zprepass_skipped(void) {}

int main(void) {
    uint32_t n = 0u;
    const GameHotHleEntry *tbl = game_hot_hle_t52_entries(&n);
    hle_t52_register();
    if (g_override_count != n || n != 6u) {
        fprintf(stderr, "Expected 6 overrides, got %u (table=%u)\n", g_override_count, n);
        return 1;
    }
    if (g_nvn_reg_count != 9u) {
        fprintf(stderr, "Expected 9 NVN proc registrations, got %u\n", g_nvn_reg_count);
        return 1;
    }
    for (uint32_t i = 0u; i < n; i++) {
        if (g_override_pcs[i] != (uint64_t)tbl[i].guest_pc) {
            fprintf(stderr, "PC mismatch at %u\n", i);
            return 1;
        }
    }

    // Verify strong override of t23_gsys weak symbols: invoking early-out
    // paths on 02adf330/02b08d40/02b265b0 must NOT fall back to rt_dispatch!
    static uint8_t mem[0x10000];
    memset(mem, 0, sizeof(mem));
    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = mem;
    c.sp  = 0xF000u;

    c.x[0] = 0x1000u; // view with rb==0 -> 02adf330 returns 0 directly
    hle_game_02adf330(&c);
    c.x[0] = 0x1000u; // view with +0x3c9==0 -> 02b08d40 returns directly
    hle_game_02b08d40(&c);
    le_st32(mem + 0x1008u, 0x2000u); // self+8 -> p8 with +0x5f0==0
    c.x[0] = 0x1000u;
    hle_game_02b265b0(&c);

    if (g_rt_dispatch_calls != 0u) {
        fprintf(stderr, "Weak fallback unexpectedly invoked (%u times)\n", g_rt_dispatch_calls);
        return 1;
    }

    printf("LINK+REGISTER OK: %u T52 HLEs + %u NVN procs registered (t52+t23_gsys strong-linked)\n",
           g_override_count, g_nvn_reg_count);
    return 0;
}
""")
    exe = tmp_dir / "test_t52_link"
    cmd = [
        "cc", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{tmp_dir}",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'nvn'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t52_wave_m_render.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t23_gsys.c"),
        str(mock_c),
        "-lm",
        "-o", str(exe),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise AssertionError(f"Non-standalone link failed:\n{res.stdout}\n{res.stderr}")
    run = subprocess.run([str(exe)], capture_output=True, text=True)
    if run.returncode != 0:
        raise AssertionError(f"Registration test failed:\n{run.stdout}\n{run.stderr}")
    print(f"  {run.stdout.strip()}")
    assert len(table_pcs) == 6, f"Expected 6 T52 PCs, got {len(table_pcs)}"


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert main_nso.exists(), f"main NSO not found at {main_nso}"

    with tempfile.TemporaryDirectory(prefix="t52_test_") as td:
        tmp_dir = Path(td)
        lib = compile_host_lib(tmp_dir)
        h = Harness(main_nso, lib)

        test_02977960_procDraw(h)
        test_02b08d40_drawEffectPass(h)
        test_02adf330_applyRenderBuffer(h)
        test_02b265b0_drawShadowMask(h)
        test_02ab6b80_thunk(h)
        test_02ae3bf0_return0(h)
        test_cross_tu_link_and_register(tmp_dir, h.table_pcs)

        missing = h.table_pcs - h.tested_pcs
        assert not missing, f"Untested table PCs: {[hex(x) for x in sorted(missing)]}"
        print(
            f"PASS: {h.passed} differential test cases across "
            f"{len(h.tested_pcs)}/{len(h.table_pcs)} T52 HLEs (0 FAIL, 0 SKIP, 0-ULP bit-exact!)"
        )


if __name__ == "__main__":
    main()
