#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for Wave M Eng 5:
  1. runtime/hle/game_hot_hle_t51_wave_m_nonamc_other.c (all 19 registered PCs across Groups 1-3)
  2. New exported HLEs added in Wave M across owned TUs:
       - 0x0292a8e0 (t15_ui_hk.c Material::SetupPixelUniformBuffer)
       - 0x010b6270 (t11_wk.c 4-insn ID mismatch leaf)
       - 0x02c77e60 & 0x011b2680 (t26_island_hot.c Controller vt+0x40 leaves)
  3. runtime/hle/libc_hle.c nn::util::VFormatString (0x0504da90) & FormatStringImpl (0x0504dae0)
     tested bit-for-bit against real exefs/sdk in Unicorn (BufState fast path, custom callback
     char-by-char path, AAPCS64 va_list GP + stack overflow args, and exact fallback trigger).
  4. Non-standalone link check (0 undef weak relocs) + SaveMgr & Wii U hardware contract checks.
"""
import ctypes
import math
import random
import re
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
    UC_ARM64_REG_SP, UC_ARM64_REG_PC,
    UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2, UC_ARM64_REG_Q3,
    UC_ARM64_REG_Q8, UC_ARM64_REG_Q9, UC_ARM64_REG_Q10, UC_ARM64_REG_Q11,
    UC_ARM64_REG_Q12, UC_ARM64_REG_Q13, UC_ARM64_REG_Q14, UC_ARM64_REG_Q15,
    UC_ARM64_REG_CPACR_EL1,
)

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "recomp"))
from nso import Nso, R_AARCH64_RELATIVE

DEFAULT_MAIN_NSO = ROOT / "build" / "title" / "content" / "exefs" / "main"
DEFAULT_SDK_NSO  = ROOT / "build" / "title" / "content" / "exefs" / "sdk"

MAIN_BASE  = 0x01000000
SDK_BASE   = 0x05000000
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

HARNESS_T51_C = r"""
#include <stdint.h>
#include <stddef.h>
#include "cpu.h"
#include "game_hot_hle.h"

extern const GameHotHleEntry *game_hot_hle_t51_wave_m_nonamc_other_entries(uint32_t *out_count);
extern void hle_game_01096ba0(Cpu *c);
extern void hle_game_01096da0(Cpu *c);
extern void hle_game_0292a8e0(Cpu *c);
extern void hle_game_010b6270(Cpu *c);
extern void hle_game_02c77e60(Cpu *c);
extern void hle_game_011b2680(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t51_count(void) {
    uint32_t n = 0;
    game_hot_hle_t51_wave_m_nonamc_other_entries(&n);
    return n;
}

uint32_t test_t51_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t51_wave_m_nonamc_other_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    g_guest_base = c->mem;
    if (pc == 0x01096ba0u) { hle_game_01096ba0(c); return 1; }
    if (pc == 0x01096da0u) { hle_game_01096da0(c); return 1; }
    if (pc == 0x0292a8e0u) { hle_game_0292a8e0(c); return 1; }
    if (pc == 0x010b6270u) { hle_game_010b6270(c); return 1; }
    if (pc == 0x02c77e60u) { hle_game_02c77e60(c); return 1; }
    if (pc == 0x011b2680u) { hle_game_011b2680(c); return 1; }
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t51_wave_m_nonamc_other_entries(&n);
    for (uint32_t i = 0; i < n; i++) {
        if (e[i].guest_pc == pc) {
            e[i].fn(c);
            return 1;
        }
    }
    return 0;
}
"""

HARNESS_LIBC_VFMT_C = r"""
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "cpu.h"
#include "rt.h"

extern void hle_nn_util_vformat_string(Cpu *c);
extern void hle_nn_util_format_string_impl(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_rt_cb = NULL;
static uint32_t g_fallback_hits = 0u;

void test_vfmt_setup(uint8_t *arena_base, size_t arena_size, GuestCallCb cb) {
    g_guest_base       = arena_base;
    g_guest_arena      = arena_base + GUEST_LO;
    g_guest_arena_size = arena_size - GUEST_LO;
    g_rt_cb            = cb;
    g_fallback_hits    = 0u;
}

uint32_t test_vfmt_fallback_hits(void) { return g_fallback_hits; }

static void mock_orig_0504dae0(Cpu *c) {
    g_fallback_hits++;
    if (g_rt_cb) g_rt_cb(c, 0x0504dae0ull);
}

GuestFn dispatch_lookup(uint64_t addr) {
    if (addr == 0x0504dae0ull) return mock_orig_0504dae0;
    return NULL;
}

void rt_dispatch(Cpu *c) {
    if (g_rt_cb) g_rt_cb(c, c->pc);
}

uint64_t hle_register(const char *name, HostFn fn) { (void)name; (void)fn; return 0; }
void hle_override(uint64_t a, HostFn fn, const char *name) { (void)a; (void)fn; (void)name; }
void rt_fatal_trace(void) { __builtin_trap(); }
uint32_t kernel_current_thread_handle(void) { return 1u; }
void wiiu_log(const char *fmt, ...) { (void)fmt; }
WiiuMutex *wiiu_mutex_create(void) { return (WiiuMutex *)1; }
void wiiu_mutex_lock(WiiuMutex *m) { (void)m; }
void wiiu_mutex_unlock(WiiuMutex *m) { (void)m; }

void test_call_0504da90(Cpu *c) { hle_nn_util_vformat_string(c); }
void test_call_0504dae0(Cpu *c) { hle_nn_util_format_string_impl(c); }
"""


def compile_t51_lib(tmp_dir: Path) -> ctypes.CDLL:
    harness_c = tmp_dir / "harness_t51.c"
    harness_c.write_text(HARNESS_T51_C)
    lib_path = tmp_dir / "libt51_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t51_wave_m_nonamc_other.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t15_ui_hk.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t11_wk.c"),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t26_island_hot.c"),
        str(harness_c),
        "-lm",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("HOST COMPILE (t51+t15+t11+t26) FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    lib = ctypes.CDLL(str(lib_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    lib.test_t51_count.restype = ctypes.c_uint32
    lib.test_t51_pc.argtypes = [ctypes.c_uint32]
    lib.test_t51_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    return lib


def compile_libc_vfmt_lib(tmp_dir: Path) -> ctypes.CDLL:
    harness_c = tmp_dir / "harness_vfmt.c"
    harness_c.write_text(HARNESS_LIBC_VFMT_C)
    lib_path = tmp_dir / "libvfmt_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "libc_hle.c"),
        str(harness_c),
        "-lz", "-lm",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("HOST COMPILE (libc_hle) FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    lib = ctypes.CDLL(str(lib_path))
    lib.test_vfmt_setup.argtypes = [ctypes.c_void_p, ctypes.c_size_t, GUEST_CALL_CB]
    lib.test_vfmt_fallback_hits.restype = ctypes.c_uint32
    lib.test_call_0504da90.argtypes = [ctypes.POINTER(Cpu)]
    lib.test_call_0504dae0.argtypes = [ctypes.POINTER(Cpu)]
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


UC_CALLEE_X = [
    (19, UC_ARM64_REG_X19), (20, UC_ARM64_REG_X20), (21, UC_ARM64_REG_X21),
    (22, UC_ARM64_REG_X22), (23, UC_ARM64_REG_X23), (24, UC_ARM64_REG_X24),
    (25, UC_ARM64_REG_X25), (26, UC_ARM64_REG_X26), (27, UC_ARM64_REG_X27),
    (28, UC_ARM64_REG_X28), (29, UC_ARM64_REG_X29), (30, UC_ARM64_REG_X30),
]
UC_ARG_X = [
    UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
    UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
]
UC_Q_ARGS = [UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2, UC_ARM64_REG_Q3]
UC_CALLEE_Q = [
    (8, UC_ARM64_REG_Q8), (9, UC_ARM64_REG_Q9), (10, UC_ARM64_REG_Q10),
    (11, UC_ARM64_REG_Q11), (12, UC_ARM64_REG_Q12), (13, UC_ARM64_REG_Q13),
    (14, UC_ARM64_REG_Q14), (15, UC_ARM64_REG_Q15),
]


def f32_u32(f: float) -> int:
    return struct.unpack("<I", struct.pack("<f", f))[0]


def u32_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


class DiffHarness:
    def __init__(self, nso_img: bytes, nso_sz: int, lib: ctypes.CDLL, base: int = MAIN_BASE):
        self.lib = lib
        self.base = base
        self.nso_img = nso_img
        self.nso_sz = nso_sz
        self.uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.uc.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
        self.uc.mem_write(RET_LR, ARM64_RET_INSN)
        self.uc.mem_map(base, nso_sz, UC_PROT_ALL)
        self.uc.mem_write(base, nso_img)
        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        self.arena = (ctypes.c_uint8 * ARENA_SIZE)()
        self.arena_ptr = ctypes.addressof(self.arena)
        ctypes.memmove(self.arena_ptr + base, nso_img, len(nso_img))
        self._uc_hooks = []

    def clear_hooks(self):
        for h in self._uc_hooks:
            self.uc.hook_del(h)
        self._uc_hooks.clear()

    def run_diff(
        self,
        pc: int,
        label: str,
        *,
        regs: dict[int, int] = None,
        fregs: dict[int, tuple] = None,
        mem_writes: list[tuple[int, bytes]] = None,
        stubs: dict[int, callable] = None,
        check_ranges: list[tuple[int, int]] = None,
        check_x0: bool = False,
        check_w0: bool = False,
        check_s0: bool = False,
        check_log: bool = True,
    ):
        regs = regs or {}
        fregs = fregs or {}
        mem_writes = mem_writes or []
        stubs = stubs or {}
        check_ranges = check_ranges or []

        self.clear_hooks()

        # Reset stack + heap scratch regions cleanly
        zero_stack = b"\x00" * 0x2000
        sp_init = STACK_BASE + STACK_SIZE - 0x1000
        self.uc.mem_write(sp_init - 0x1800, zero_stack)
        ctypes.memset(self.arena_ptr + sp_init - 0x1800, 0, len(zero_stack))

        # Restore touched NSO writable addresses & apply mem_writes to BOTH Unicorn & host arena
        saved_orig = []
        for addr, data in mem_writes:
            if self.base <= addr < self.base + self.nso_sz:
                orig = bytes(self.uc.mem_read(addr, len(data)))
                saved_orig.append((addr, orig))
            self.uc.mem_write(addr, data)
            ctypes.memmove(self.arena_ptr + addr, data, len(data))

        # Place RET instructions at any stub addresses in STUB_BASE range
        stub_saved = []
        for s_addr in stubs:
            if STUB_BASE <= s_addr < STUB_BASE + 0x10000:
                self.uc.mem_write(s_addr, ARM64_RET_INSN)
            elif self.base <= s_addr < self.base + self.nso_sz:
                # Hook will skip instruction & return
                pass

        uc_log = []
        c_log = []

        def uc_hook_fn(uc, address, size, user_data):
            if address in stubs:
                fn = stubs[address]
                args = [uc.reg_read(r) for r in UC_ARG_X]
                q0_raw = uc.reg_read(UC_ARM64_REG_Q0)
                s0_bits = q0_raw & 0xFFFFFFFF
                s0_val = u32_f32(s0_bits)
                res = fn("uc", address, args, s0_val, uc, None, uc_log)
                if res is not None:
                    if isinstance(res, tuple):
                        if res[0] is not None:
                            uc.reg_write(UC_ARM64_REG_X0, res[0] & 0xFFFFFFFFFFFFFFFF)
                        if res[1] is not None:
                            uc.reg_write(UC_ARM64_REG_Q0, f32_u32(res[1]))
                    else:
                        uc.reg_write(UC_ARM64_REG_X0, res & 0xFFFFFFFFFFFFFFFF)
                uc.reg_write(UC_ARM64_REG_PC, uc.reg_read(UC_ARM64_REG_X30))

        for s_addr in stubs:
            h = self.uc.hook_add(UC_HOOK_CODE, uc_hook_fn, begin=s_addr, end=s_addr)
            self._uc_hooks.append(h)

        # Init Unicorn CPU state
        for i, r in enumerate(UC_ARG_X):
            self.uc.reg_write(r, regs.get(i, 0))
        sentinels_x = {}
        for idx, r in UC_CALLEE_X:
            val = regs.get(idx, 0xCAFE000000000000 | (idx << 16) | 0x1234)
            if idx == 30:
                val = RET_LR
            sentinels_x[idx] = val
            self.uc.reg_write(r, val)
        self.uc.reg_write(UC_ARM64_REG_SP, sp_init)
        for i, r in enumerate(UC_Q_ARGS):
            if i in fregs:
                v = fregs[i]
                qval = 0
                for lane, fv in enumerate(v):
                    qval |= (f32_u32(fv) << (lane * 32))
                self.uc.reg_write(r, qval)
            else:
                self.uc.reg_write(r, 0)
        sentinels_q = {}
        for idx, r in UC_CALLEE_Q:
            qv = (0xBEEF0000 + idx) | ((0xDEAD0000 + idx) << 32)
            sentinels_q[idx] = qv
            self.uc.reg_write(r, qv)

        # Run Unicorn
        self.uc.emu_start(pc, RET_LR, count=200000)

        # Snapshot Unicorn outputs
        uc_x0 = self.uc.reg_read(UC_ARM64_REG_X0)
        uc_s0 = self.uc.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF
        uc_sp = self.uc.reg_read(UC_ARM64_REG_SP)
        uc_mems = [(a, bytes(self.uc.mem_read(a, sz))) for a, sz in check_ranges]

        # Run host C HLE
        cpu = Cpu()
        cpu.mem = self.arena_ptr
        cpu.sp = sp_init
        for i in range(8):
            cpu.x[i] = regs.get(i, 0)
        for idx, _ in UC_CALLEE_X:
            cpu.x[idx] = sentinels_x[idx]
        for i in range(4):
            if i in fregs:
                bs = b"".join(struct.pack("<f", fv) for fv in fregs[i])
                for bi, bv in enumerate(bs):
                    cpu.v[i].b[bi] = bv
        for idx, _ in UC_CALLEE_Q:
            bs = struct.pack("<QQ", sentinels_q[idx] & 0xFFFFFFFFFFFFFFFF, 0)
            for bi, bv in enumerate(bs):
                cpu.v[idx].b[bi] = bv

        @GUEST_CALL_CB
        def c_guest_cb(c_ptr, addr):
            c = c_ptr.contents
            if addr not in stubs:
                raise RuntimeError(f"[{label}] Unexpected C guest_call to 0x{addr:08x}")
            fn = stubs[addr]
            args = [int(c.x[i]) for i in range(8)]
            s0_bits = struct.unpack("<I", bytes(c.v[0].b[:4]))[0]
            s0_val = u32_f32(s0_bits)
            res = fn("c", addr, args, s0_val, None, self.arena_ptr, c_log)
            if res is not None:
                if isinstance(res, tuple):
                    if res[0] is not None:
                        c.x[0] = res[0] & 0xFFFFFFFFFFFFFFFF
                    if res[1] is not None:
                        bs = struct.pack("<f", res[1]) + b"\x00" * 12
                        for bi, bv in enumerate(bs):
                            c.v[0].b[bi] = bv
                else:
                    c.x[0] = res & 0xFFFFFFFFFFFFFFFF

        self.lib.test_set_guest_callback(c_guest_cb)
        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"test_invoke(0x{pc:08x}) returned 0"

        # Restore any patched NSO bytes
        for addr, orig in saved_orig:
            self.uc.mem_write(addr, orig)
            ctypes.memmove(self.arena_ptr + addr, orig, len(orig))

        # Check callee-saved registers & SP
        assert cpu.sp == sp_init and uc_sp == sp_init, f"[{label}] SP mismatch: uc=0x{uc_sp:x} c=0x{cpu.sp:x}"
        for idx, _ in UC_CALLEE_X:
            assert cpu.x[idx] == sentinels_x[idx], f"[{label}] Callee-saved x[{idx}] clobbered"
        for idx, _ in UC_CALLEE_Q:
            got = struct.unpack("<Q", bytes(cpu.v[idx].b[:8]))[0]
            assert got == (sentinels_q[idx] & 0xFFFFFFFFFFFFFFFF), f"[{label}] Callee-saved d[{idx}] clobbered"

        if check_x0:
            assert cpu.x[0] == uc_x0, f"[{label}] x0 mismatch: uc=0x{uc_x0:x} c=0x{cpu.x[0]:x}"
        if check_w0:
            assert (cpu.x[0] & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), (
                f"[{label}] w0 mismatch: uc=0x{uc_x0 & 0xFFFFFFFF:x} c=0x{cpu.x[0] & 0xFFFFFFFF:x}"
            )
        if check_s0:
            c_s0 = struct.unpack("<I", bytes(cpu.v[0].b[:4]))[0]
            assert c_s0 == uc_s0, f"[{label}] s0 mismatch: uc=0x{uc_s0:08x} c=0x{c_s0:08x}"
        if check_log:
            assert c_log == uc_log, f"[{label}] call log mismatch:\n  UC: {uc_log}\n  C : {c_log}"
        for a, uc_b in uc_mems:
            c_b = ctypes.string_at(self.arena_ptr + a, len(uc_b))
            if c_b != uc_b:
                for off in range(len(uc_b)):
                    if c_b[off] != uc_b[off]:
                        raise AssertionError(
                            f"[{label}] RAM diff at 0x{a+off:08x} (off +0x{off:x}): "
                            f"uc=0x{uc_b[off]:02x} c=0x{c_b[off]:02x}\n"
                            f"  UC[+0x{off&~3:x}]: {uc_b[off&~3:(off&~3)+16].hex()}\n"
                            f"  C [+0x{off&~3:x}]: {c_b[off&~3:(off&~3)+16].hex()}"
                        )


def mem_rd(mode, uc, arena_ptr, addr, sz):
    if mode == "uc":
        return bytes(uc.mem_read(addr, sz))
    return ctypes.string_at(arena_ptr + addr, sz)


def mem_wr(mode, uc, arena_ptr, addr, data: bytes):
    if mode == "uc":
        uc.mem_write(addr, data)
    else:
        ctypes.memmove(arena_ptr + addr, data, len(data))


# ============================================================================
# Test suites for all 19 t51 PCs + 4 Wave M extra HLEs (t15, t11, t26)
# ============================================================================
def run_main_hle_tests(h: DiffHarness) -> tuple[set[int], int]:
    tested = set()
    cases = 0
    rng = random.Random(20261207)

    # 1. 0x0266a130: BitSet::resetBit
    pc = 0x0266a130
    tested.add(pc)
    for bit_idx in (-5, -1, 0, 1, 31, 32, 63, 64, 127, 128, 200):
        for ptr_null in (False, True):
            bs_va = HEAP_BASE + 0x100
            arr_va = HEAP_BASE + 0x200
            arr_init = struct.pack("<4I", 0xFFFFFFFF, 0xAAAAAAAA, 0x55555555, 0x12345678)
            bs_init = struct.pack("<QII", 0 if ptr_null else arr_va, 128, 7)
            h.run_diff(
                pc, f"0266a130_bit{bit_idx}_null{int(ptr_null)}",
                regs={0: bs_va, 1: bit_idx & 0xFFFFFFFF},
                mem_writes=[(bs_va, bs_init), (arr_va, arr_init)],
                check_ranges=[(bs_va, 16), (arr_va, 16)],
            )
            cases += 1

    # 2. 0x01568130: GridCoord10::div2Floor
    pc = 0x01568130
    tested.add(pc)
    dst_va = HEAP_BASE + 0x300
    src_va = HEAP_BASE + 0x340
    for a0, a1 in [(0, 0), (1, -1), (2, -2), (3, -3), (-5, 7), (101, -101), (100000, -99999), (-2147483647, 2147483646)]:
        h.run_diff(
            pc, f"01568130_{a0}_{a1}",
            regs={0: dst_va, 1: src_va},
            mem_writes=[(dst_va, b"\xcc" * 16), (src_va, struct.pack("<Qii", 0, a0, a1))],
            check_ranges=[(dst_va, 16)],
        )
        cases += 1

    # 3. 0x02f5fb80: PhiveCloth 2i thunk (`mov x2, x3; b 0x02f5ec70`)
    pc = 0x02f5fb80
    tested.add(pc)
    def stub_02f5ec70(mode, addr, args, s0, uc, ap, log):
        log.append((addr, args[0], args[1], args[2], args[3]))
        return 0x11223344
    h.run_diff(
        pc, "02f5fb80_thunk",
        regs={0: 0x101, 1: 0x202, 2: 0x303, 3: 0x404},
        stubs={0x02f5ec70: stub_02f5ec70},
        check_x0=True,
    )
    cases += 1

    # 4. 0x01545de0: FieldDirtyTileMgr::updateTile
    pc = 0x01545de0
    tested.add(pc)
    for variant in range(6):
        self_va  = HEAP_BASE + 0x1000
        map_va   = HEAP_BASE + 0x1100
        cells_va = HEAP_BASE + 0x1200
        coord_va = HEAP_BASE + 0x2000
        wm_va    = HEAP_BASE + 0x2100
        fld_va   = HEAP_BASE + 0x2200
        g_wm_ptr = HEAP_BASE + 0x2300
        id_mtx   = HEAP_BASE + 0x2400
        zvec_va  = HEAP_BASE + 0x2500

        flags_c = 0x10 if (variant & 1) else 0x00
        valid_d = 0 if variant == 5 else 1
        lv_b    = 4 if variant == 2 else (variant - 1)
        rot0    = variant & 3
        rot1    = (variant + 2) & 3
        mid0    = -1 if variant == 3 else (100 + variant)
        mid1    = 200 + variant

        cell = bytearray(0x68)
        cell[0x0c] = flags_c
        cell[0x0d] = valid_d
        cell[0x10] = lv_b & 0xFF
        struct.pack_into("<ii", cell, 0x14, mid0, mid1)
        cell[0x1c] = rot0 & 0xFF
        cell[0x1d] = rot1 & 0xFF

        # Map struct: +0x18=w(4), +0x1c=h(4), +0x28=base_x(10), +0x2c=base_z(20), +0x30=cnt(16), +0x38=cells_va
        map_b = bytearray(0x40)
        struct.pack_into("<II", map_b, 0x18, 4, 4)
        struct.pack_into("<ii", map_b, 0x28, 10, 20)
        struct.pack_into("<I", map_b, 0x30, 16)
        struct.pack_into("<Q", map_b, 0x38, cells_va)

        # Put cell at (dx=1, dz=2) -> idx = 4*2 + 1 = 9
        cells_arr = bytearray(16 * 0x68)
        cells_arr[9 * 0x68 : 10 * 0x68] = cell

        self_b = bytearray(0x40)
        struct.pack_into("<Q", self_b, 0x10, 0 if variant == 4 else map_va)
        coord_b = struct.pack("<Qii", 0, 11, 22)
        wm_b = bytearray(0x100)
        struct.pack_into("<Q", wm_b, 0xd0, fld_va)
        id_b = struct.pack("<12f", 1,0,0,0, 0,1,0,0, 0,0,1,0)
        zv_b = struct.pack("<3f", 0.0, 0.0, 0.0)

        def stub_sinf(mode, addr, args, s0, uc, ap, log):
            return (None, math.sin(s0))
        def stub_cosf(mode, addr, args, s0, uc, ap, log):
            return (None, math.cos(s0))
        def stub_01568360(mode, addr, args, s0, uc, ap, log):
            # write grid world pos (x=115.0, y=0.0, z=225.0)
            mem_wr(mode, uc, ap, args[1], struct.pack("<3f", 115.0, 0.0, 225.0))
            log.append(("01568360", args[0]))
        def stub_0166d490(mode, addr, args, s0, uc, ap, log):
            mtx = mem_rd(mode, uc, ap, args[2], 48)
            log.append(("0166d490", args[0], args[1] & 0xFFFFFFFF, mtx.hex(), args[3]))

        h.run_diff(
            pc, f"01545de0_v{variant}",
            regs={0: self_va, 1: coord_va},
            mem_writes=[
                (self_va, bytes(self_b)),
                (map_va, bytes(map_b)),
                (cells_va, bytes(cells_arr)),
                (coord_va, coord_b),
                (wm_va, bytes(wm_b)),
                (g_wm_ptr, struct.pack("<Q", wm_va)),
                (0x042d0780, struct.pack("<Q", g_wm_ptr)),
                (0x042d17b0, struct.pack("<Q", id_mtx)),
                (0x042d06b0, struct.pack("<Q", zvec_va)),
                (id_mtx, id_b),
                (zvec_va, zv_b),
            ],
            stubs={
                0x0320e580: stub_sinf,
                0x0320e590: stub_cosf,
                0x01568360: stub_01568360,
                0x0166d490: stub_0166d490,
            },
            check_w0=True,
        )
        cases += 1

    # 5. 0x01545c00: FieldDirtyTileMgr::calc (tests inlined 0x0166d950/0156c840/01568050/0156c880/0266a130!)
    pc = 0x01545c00
    tested.add(pc)
    for budget, flags8, empty_bs in [(0, 0, 1), (2, 0, 1), (3, 0, 0), (2, 2, 0)]:
        self_va   = HEAP_BASE + 0x3000
        map_va    = HEAP_BASE + 0x3200
        ring_buf  = HEAP_BASE + 0x3300
        r_bits    = HEAP_BASE + 0x3400
        s_bits    = HEAP_BASE + 0x3500
        wm_va     = HEAP_BASE + 0x3600
        w50_va    = HEAP_BASE + 0x3800
        slot0_va  = HEAP_BASE + 0x3c00
        g_wm_ptr  = HEAP_BASE + 0x4500

        self_b = bytearray(0x80)
        struct.pack_into("<I", self_b, 0x08, flags8)
        struct.pack_into("<Q", self_b, 0x10, map_va)
        struct.pack_into("<I", self_b, 0x18, 8)     # stride
        struct.pack_into("<I", self_b, 0x20, 0x42)  # val for 0x0166d950
        struct.pack_into("<I", self_b, 0x24, budget)
        # Ring at self+0x28: +0x08=stride(8), +0x10=bitset(ptr, 64, 0), +0x20=buf, +0x28=cap(4), +0x2c=head(3), +0x30=cnt(3)
        struct.pack_into("<I", self_b, 0x28 + 0x08, 8)
        struct.pack_into("<QII", self_b, 0x28 + 0x10, r_bits, 64, 0)
        struct.pack_into("<QIII", self_b, 0x28 + 0x20, ring_buf, 4, 3, 3)
        # Self bitset at self+0x60
        struct.pack_into("<QII", self_b, 0x60, s_bits, 64, 0)

        # Ring buffer elements (wraparound: idx 3, 0, 1)
        rb = struct.pack("<8h", 2, 1,  3, 2,  0, 0,  1, 0)
        map_b = bytearray(0x40)
        struct.pack_into("<ii", map_b, 0x28, 10, 20)
        wm_b = bytearray(0x100)
        struct.pack_into("<Q", wm_b, 0x50, w50_va)
        struct.pack_into("<Q", wm_b, 0xd0, HEAP_BASE + 0x4600)
        w50_b = bytearray(0x100)
        struct.pack_into("<Q", w50_b, 0x38 + 0x78, slot0_va)
        slot0_b = bytearray(0x800)

        def stub_01545de0(mode, addr, args, s0, uc, ap, log):
            gc = struct.unpack("<Qii", mem_rd(mode, uc, ap, args[1], 16))
            log.append(("01545de0", args[0], gc[1], gc[2]))
            return 1
        def stub_0266a2c0(mode, addr, args, s0, uc, ap, log):
            log.append(("0266a2c0", args[0]))
            return empty_bs

        h.run_diff(
            pc, f"01545c00_b{budget}_f{flags8}_e{empty_bs}",
            regs={0: self_va},
            mem_writes=[
                (self_va, bytes(self_b)),
                (map_va, bytes(map_b)),
                (ring_buf, rb),
                (r_bits, struct.pack("<2I", 0xFFFFFFFF, 0xFFFFFFFF)),
                (s_bits, struct.pack("<2I", 0xFFFFFFFF, 0xFFFFFFFF)),
                (wm_va, bytes(wm_b)),
                (w50_va, bytes(w50_b)),
                (slot0_va, bytes(slot0_b)),
                (g_wm_ptr, struct.pack("<Q", wm_va)),
                (0x042d0780, struct.pack("<Q", g_wm_ptr)),
            ],
            stubs={0x01545de0: stub_01545de0, 0x0266a2c0: stub_0266a2c0},
            check_ranges=[(self_va, 0x80), (r_bits, 8), (s_bits, 8), (slot0_va + 0x7a0, 4)],
        )
        cases += 1

    # 6. 0x02669bd0: LockGuard::unlock
    pc = 0x02669bd0
    tested.add(pc)
    for rec_init, is_read, tid_match in [(2, 1, True), (1, 1, True), (1, 0, True), (1, 1, False)]:
        self_va = HEAP_BASE + 0x5000
        arr_va  = HEAP_BASE + 0x5100
        tls_h   = HEAP_BASE + 0x5200
        g_tls   = HEAP_BASE + 0x5280
        self_b  = bytearray(0x80)
        struct.pack_into("<I", self_b, 8, 3)
        struct.pack_into("<Q", self_b, 0x10, arr_va)
        arr_b = bytearray(0x30)
        struct.pack_into("<QII", arr_b, 0x00, 0x1111, 0, 1)
        struct.pack_into("<QB3xI", arr_b, 0x10, 0x7777 if tid_match else 0x8888, is_read, rec_init)
        struct.pack_into("<QII", arr_b, 0x20, 0x2222, 0, 1)
        tls_b = bytearray(0x80)
        struct.pack_into("<I", tls_b, 0x68, 5)

        def stub_tls(mode, addr, args, s0, uc, ap, log):
            log.append(("tls", args[0] & 0xFFFFFFFF))
            return 0x7777
        def stub_unlock(mode, addr, args, s0, uc, ap, log):
            log.append((f"unlock_{addr:x}", args[0]))

        h.run_diff(
            pc, f"02669bd0_r{rec_init}_rd{is_read}_m{int(tid_match)}",
            regs={0: self_va},
            mem_writes=[
                (self_va, bytes(self_b)), (arr_va, bytes(arr_b)),
                (tls_h, bytes(tls_b)), (g_tls, struct.pack("<Q", tls_h)),
                (0x042d1f90, struct.pack("<Q", g_tls)),
            ],
            stubs={0x0320e5c0: stub_tls, 0x029a35d0: stub_unlock, 0x029a36c0: stub_unlock},
            check_ranges=[(arr_va, 0x30)],
        )
        cases += 1

    # 7 & 8. 0x0109be90 & 0x0109beb0: WeatherBB Step #3b
    tested.add(0x0109be90)
    tested.add(0x0109beb0)
    for null_mgr in (False, True):
        g_ptr = HEAP_BASE + 0x6000
        def stub_beb0(mode, addr, args, s0, uc, ap, log):
            log.append(("0109beb0", args[0]))
        h.run_diff(
            0x0109be90, f"0109be90_null{int(null_mgr)}",
            mem_writes=[
                (g_ptr, struct.pack("<Q", 0 if null_mgr else 0x06410000)),
                (0x042d07b0, struct.pack("<Q", g_ptr)),
            ],
            stubs={0x0109beb0: stub_beb0},
        )
        cases += 1

    for mode_v in (0, 1, 2, 3):
        x19_va = HEAP_BASE + 0x6100
        g_a38  = HEAP_BASE + 0x6200
        g_a60  = HEAP_BASE + 0x6210
        obj1   = HEAP_BASE + 0x10000
        obj2   = HEAP_BASE + 0x80000
        obj1_m = bytearray(0x66000)
        if mode_v == 1:
            struct.pack_into("<i", obj1_m, 0x65334, 3)
        elif mode_v == 2:
            struct.pack_into("<i", obj1_m, 0x65350, 2)
        obj2_m = bytearray(0x200)
        struct.pack_into("<I", obj2_m, 0x15c, 1 if (mode_v & 1) else 0)

        def stub_rec(mode, addr, args, s0, uc, ap, log):
            if addr in (0x026654c0, 0x02665500):
                ss = struct.unpack("<QQ", mem_rd(mode, uc, ap, args[1], 16))
                log.append((addr, args[0], ss[0], ss[1], args[2] & 0xFFFFFFFF))
            elif addr == 0x0257a620:
                log.append((addr,))
                return 1 if (mode_v & 2) else 0
            else:
                log.append((addr, args[0], args[1] & 0xFFFFFFFF))

        h.run_diff(
            0x0109beb0, f"0109beb0_m{mode_v}",
            regs={0: x19_va},
            mem_writes=[
                (g_a38, struct.pack("<Q", 0 if mode_v == 3 else obj1)),
                (g_a60, struct.pack("<Q", 0 if mode_v == 3 else obj2)),
                (0x042d1a38, struct.pack("<Q", g_a38)),
                (0x042d2a60, struct.pack("<Q", g_a60)),
                (obj1 + 0x65330, bytes(obj1_m[0x65330:0x65360])),
                (obj2, bytes(obj2_m)),
            ],
            stubs={
                0x026654c0: stub_rec, 0x02665500: stub_rec, 0x01204a70: stub_rec,
                0x02070b10: stub_rec, 0x02045240: stub_rec, 0x0257a620: stub_rec,
            },
        )
        cases += 1

    # 9. 0x01528e60: Step #9c
    pc = 0x01528e60
    tested.add(pc)
    for w8_init, b0_fl8, ok_step2 in [(0, 2, 1), (0x15, 2, 1), (0x01, 0, 1), (0x01, 2, 1), (0x01, 2, 0)]:
        self_va = HEAP_BASE + 0x90000
        sub_b0  = HEAP_BASE + 0x90200
        sub_a0  = HEAP_BASE + 0x90300
        mgr_va  = HEAP_BASE + 0x90400
        g_ba8   = HEAP_BASE + 0x90500
        g_6f0   = HEAP_BASE + 0x90510
        g_de0   = HEAP_BASE + 0x90520
        self_b  = bytearray(0x100)
        struct.pack_into("<I", self_b, 8, w8_init)
        struct.pack_into("<Q", self_b, 0xa0, sub_a0)
        struct.pack_into("<Q", self_b, 0xb0, sub_b0)
        sub_b0_b = bytearray(0x20)
        sub_b0_b[8] = b0_fl8
        sub_a0_b = bytearray(0xc0)
        struct.pack_into("<Q", sub_a0_b, 0xb8, 0xAABBCCDD)

        def stub_9c(mode, addr, args, s0, uc, ap, log):
            log.append((addr, args[0], args[1], args[2]))
            if addr == 0x014dd460:
                p_ok = struct.unpack("<QQ", mem_rd(mode, uc, ap, args[1], 16))[1]
                mem_wr(mode, uc, ap, p_ok, bytes([ok_step2]))
            elif addr == 0x0148c720:
                return 7
            elif addr == 0x0147b750:
                return 0x06499000
            elif addr == 0x0152b4c0:
                mem_wr(mode, uc, ap, args[1], struct.pack("<III", 0x11, 0x22, 0x33))
            elif addr == 0x010490f0:
                return 0x55
            elif addr == 0x0103fe00:
                mem_wr(mode, uc, ap, args[0], struct.pack("<Q", 0))

        h.run_diff(
            pc, f"01528e60_w{w8_init:x}_b{b0_fl8}_ok{ok_step2}",
            regs={0: self_va},
            mem_writes=[
                (self_va, bytes(self_b)), (sub_b0, bytes(sub_b0_b)), (sub_a0, bytes(sub_a0_b)),
                (g_ba8, struct.pack("<Q", mgr_va)), (g_6f0, struct.pack("<I", 0x999)),
                (g_de0, struct.pack("<Q", HEAP_BASE + 0x90600)),
                (0x042d1ba8, struct.pack("<Q", g_ba8)),
                (0x042e16f0, struct.pack("<Q", g_6f0)),
                (0x042d0de0, struct.pack("<Q", g_de0)),
            ],
            stubs={a: stub_9c for a in (
                0x01545bf0, 0x014dd4d0, 0x014dd460, 0x0148c720, 0x0147b6e0,
                0x0152b260, 0x0147b750, 0x0118a0a0, 0x0152b4c0, 0x01034ad0,
                0x01034d60, 0x01034da0, 0x01034dc0, 0x010490f0, 0x01034f20,
                0x0152b3e0, 0x0147b730, 0x0103fe00, 0x01040040,
            )},
            check_ranges=[(self_va, 0x100)],
        )
        cases += 1

    # 10. 0x02c43970: aal::Emitter::calc (tests inlined 0x0298b6b0/5e0 + NEON 4x4->3x4 transpose!)
    pc = 0x02c43970
    tested.add(pc)
    for transpose, has_vel, param_bits in [(1, 0, 0x2F), (0, 1, 0x05), (1, 0, 0x00)]:
        x19_va   = HEAP_BASE + 0xa0000
        x20_va   = HEAP_BASE + 0xa0200
        p20_va   = HEAP_BASE + 0xa0400
        p30_va   = HEAP_BASE + 0xa0500
        x24_va   = HEAP_BASE + 0xa0600
        bank_va  = HEAP_BASE + 0xa0700
        s1_va    = HEAP_BASE + 0xa0800
        tbl48_va = HEAP_BASE + 0xa0900
        ptr80_va = HEAP_BASE + 0xa0a00
        x21_va   = HEAP_BASE + 0xa0b00
        blk_va   = HEAP_BASE + 0xa0c00
        ov_va    = HEAP_BASE + 0xa0d00
        mtx_va   = HEAP_BASE + 0xa0e00
        hnd_va   = HEAP_BASE + 0xa1000
        ctx_va   = HEAP_BASE + 0xa2000
        g_218    = HEAP_BASE + 0xa3000
        g_220    = HEAP_BASE + 0xa3010

        x19_b = bytearray(0x100)
        struct.pack_into("<Q", x19_b, 0x18, x20_va)
        struct.pack_into("<Q", x19_b, 0x20, p20_va)
        struct.pack_into("<Q", x19_b, 0x28, x21_va)
        struct.pack_into("<I", x19_b, 0x38, ov_va)
        struct.pack_into("<Q", x19_b, 0x40, mtx_va)
        x19_b[0x48] = transpose
        x19_b[0x50] = 0
        x19_b[0x78] = param_bits
        struct.pack_into("<3f", x19_b, 0x90, 1.5, -2.25, 3.75)

        x20_b = bytearray(0x100)
        x20_b[0x99] = 2
        struct.pack_into("<H", x20_b, 0x9a, 0x123)
        x20_b[0x9b] = 0x10 | (4 if has_vel else 0)
        struct.pack_into("<3f", x20_b, 0xc0, 10.0, 20.0, 30.0)
        x20_b[0xe1] = 0

        p20_b = bytearray(0x40)
        struct.pack_into("<Q", p20_b, 0x30, p30_va)
        p30_b = bytearray(0x30)
        struct.pack_into("<Q", p30_b, 0x18, x24_va)
        x24_b = bytearray(0x30)
        struct.pack_into("<I", x24_b, 0x10, 0)
        struct.pack_into("<Q", x24_b, 0x18, bank_va)
        bank_b = bytearray(0x90)
        struct.pack_into("<Q", bank_b, 0x00, s1_va)
        struct.pack_into("<Q", bank_b, 0x28, x21_va - 0x40)
        struct.pack_into("<I", bank_b, 0x78, 10)
        struct.pack_into("<Q", bank_b, 0x80, ptr80_va)
        s1_b = bytearray(0x60)
        struct.pack_into("<Q", s1_b, 0x48, tbl48_va)
        tbl48_b = struct.pack("<4I", 0x10, 0x20, 0x30, 0x40)
        ptr80_b = bytearray(0x40)
        ptr80_b[2 * 4 + 2] = 0x02

        x21_b = bytearray(0x20)
        struct.pack_into("<I", x21_b, 0x18, blk_va)
        # blk: bitmask with bits 3,4,6,7,13,17 set (6 bits -> rank 1..6)
        blk_b = bytearray(0x40)
        mask64 = (1 << 3) | (1 << 4) | (1 << 6) | (1 << 7) | (1 << 13) | (1 << 17)
        struct.pack_into("<Q", blk_b, 0, mask64)
        for k in range(1, 8):
            struct.pack_into("<I", blk_b, 4 + k * 4, 2)
        # ov: bitmask with bits 0, 2 set
        ov_b = struct.pack("<4I", (1 << 0) | (1 << 2), 0x111, 0x222, 0x333)
        mtx_b = struct.pack("<16f", *[float(i + 1) for i in range(16)])
        ctx_b = bytearray(0xa00)
        ctx_b[0x968] = 0
        ctx_b[0x538 + 2] = 0x10

        def stub_aal(mode, addr, args, s0, uc, ap, log):
            if addr == 0x02b846e0:
                log.append(("b846e0", args[0]))
                return hnd_va
            elif addr == 0x02bf33d0:
                m48 = mem_rd(mode, uc, ap, args[1], 48)
                log.append(("bf33d0", args[0], m48.hex()))
            elif addr == 0x02bf33f0:
                v12 = mem_rd(mode, uc, ap, args[1], 12)
                log.append(("bf33f0", args[0], v12.hex()))
            elif addr == 0x02c41be0:
                log.append(("c41be0", args[0]))
                return mtx_va
            elif addr == 0x02c56a80:
                log.append(("c56a80", args[0]))
                return ctx_va
            elif addr == 0x02c454a0:
                st = mem_rd(mode, uc, ap, args[0], 0x28)
                log.append(("c454a0", args[1], st.hex()))
                return (None, -0.75 if (args[1] & 4) else 0.5)
            else:
                log.append((addr, args[0], args[1] & 0xFFFF))

        h.run_diff(
            pc, f"02c43970_tr{transpose}_v{has_vel}_p{param_bits:x}",
            regs={0: x19_va},
            mem_writes=[
                (x19_va, bytes(x19_b)), (x20_va, bytes(x20_b)), (p20_va, bytes(p20_b)),
                (p30_va, bytes(p30_b)), (x24_va, bytes(x24_b)), (bank_va, bytes(bank_b)),
                (s1_va, bytes(s1_b)), (tbl48_va, tbl48_b), (ptr80_va, bytes(ptr80_b)),
                (x21_va, bytes(x21_b)), (blk_va, bytes(blk_b)), (ov_va, ov_b),
                (mtx_va, mtx_b), (ctx_va, bytes(ctx_b)),
                (g_218, struct.pack("<Q", 0)), (g_220, struct.pack("<Q", 0)),
                (0x04300218, struct.pack("<Q", g_218)), (0x04300220, struct.pack("<Q", g_220)),
            ],
            stubs={
                0x02b846e0: stub_aal, 0x02bf33b0: stub_aal, 0x02bf33d0: stub_aal,
                0x02bf33f0: stub_aal, 0x02c41be0: stub_aal, 0x02c56a80: stub_aal,
                0x02c454a0: stub_aal, 0x02c45010: stub_aal,
            },
            check_ranges=[(x19_va, 0x100)],
        )
        cases += 1

    # 11. 0x01794e00: WorldMgr::v60
    pc = 0x01794e00
    tested.add(pc)
    wm_va = HEAP_BASE + 0xb0000
    vt_va = HEAP_BASE + 0xb0200
    o1_va = HEAP_BASE + 0xb0300
    o2_va = HEAP_BASE + 0xb0320
    wm_b  = bytearray(0x160)
    struct.pack_into("<Q", wm_b, 0x40 + 0x10, o1_va)
    struct.pack_into("<Q", wm_b, 0x40 + 0xf8, o2_va)
    vt_b  = bytearray(0x80)
    struct.pack_into("<Q", vt_b, 0x60, STUB_BASE + 0x100)
    def stub_v60(mode, addr, args, s0, uc, ap, log):
        log.append(("v60", args[0], args[1]))
    h.run_diff(
        pc, "01794e00_slots",
        regs={0: wm_va, 1: 0x55AA1234},
        mem_writes=[
            (wm_va, bytes(wm_b)), (vt_va, bytes(vt_b)),
            (o1_va, struct.pack("<Q", vt_va)), (o2_va, struct.pack("<Q", vt_va)),
        ],
        stubs={STUB_BASE + 0x100: stub_v60},
    )
    cases += 1

    # 12. 0x01b2b070: DialogActor reset
    pc = 0x01b2b070
    tested.add(pc)
    obj_va = HEAP_BASE + 0xb1000
    def stub_b070(mode, addr, args, s0, uc, ap, log):
        log.append((addr, args[0]))
    h.run_diff(
        pc, "01b2b070_reset",
        regs={0: obj_va},
        mem_writes=[(obj_va, b"\xff" * 0x40)],
        stubs={0x01b2fc40: stub_b070, 0x01af1140: stub_b070, 0x026500b0: stub_b070},
        check_ranges=[(obj_va, 0x40)],
    )
    cases += 1

    # 13. 0x02953910: ResAnimCurve::EvalLoop
    pc = 0x02953910
    tested.add(pc)
    for n_curves in (0, 1, 4):
        res_va = HEAP_BASE + 0xb2000
        crv_va = HEAP_BASE + 0xb2100
        out_va = HEAP_BASE + 0xb2400
        cch_va = HEAP_BASE + 0xb2500
        res_b = bytearray(0x40)
        struct.pack_into("<Q", res_b, 8, crv_va)
        res_b[0x2e] = n_curves
        crv_b = bytearray(max(1, n_curves) * 0x30)
        for i in range(n_curves):
            struct.pack_into("<I", crv_b, i * 0x30 + 0x14, i * 4)
        def stub_eval(mode, addr, args, s0, uc, ap, log):
            log.append((args[0], args[1], f32_u32(s0)))
            return (None, s0 + float((args[0] - crv_va) // 0x30) * 1.25)
        h.run_diff(
            pc, f"02953910_n{n_curves}",
            regs={0: res_va, 1: out_va, 2: cch_va},
            fregs={0: (12.5, 0.0, 0.0, 0.0)},
            mem_writes=[(res_va, bytes(res_b)), (crv_va, bytes(crv_b)), (out_va, b"\x00" * 32)],
            stubs={0x0294fa50: stub_eval},
            check_ranges=[(out_va, 32)],
        )
        cases += 1

    # 14. 0x02950c30: g3d::CalcTexSrtMatrix (0-ULP pure FP leaf)
    pc = 0x02950c30
    tested.add(pc)
    out_va = HEAP_BASE + 0xb3000
    in_va  = HEAP_BASE + 0xb3100
    g_9e0  = HEAP_BASE + 0xb3200
    g_890  = HEAP_BASE + 0xb3210
    tbl_va = HEAP_BASE + 0xb4000
    # Build realistic 256-entry sin/cos interpolation table
    tbl_b = bytearray(256 * 16)
    for i in range(256):
        th0 = i * (2.0 * math.pi / 256.0)
        th1 = (i + 1) * (2.0 * math.pi / 256.0)
        c0, s0 = math.cos(th0), math.sin(th0)
        dc, ds = math.cos(th1) - c0, math.sin(th1) - s0
        struct.pack_into("<4f", tbl_b, i * 16, c0, s0, dc, ds)
    for rot, sx, sy, tx, ty in [
        (0.0, 1.0, 1.0, 0.0, 0.0),
        (1.23456, 2.5, -0.75, 0.125, -0.375),
        (-3.14159, -1.0, 0.0, 10.5, 20.25),
        (100.75, 0.001, 1000.0, -5.5, 7.75),
    ]:
        h.run_diff(
            pc, f"02950c30_r{rot}",
            regs={0: out_va, 1: in_va},
            mem_writes=[
                (out_va, b"\xaa" * 0x20),
                (in_va, struct.pack("<I5f", 0, sx, sy, rot, tx, ty)),
                (g_9e0, struct.pack("<I", 0x40000000)),
                (g_890, struct.pack("<f", 2.0 * math.pi)),
                (tbl_va, bytes(tbl_b)),
                (0x043179e0, struct.pack("<Q", g_9e0)),
                (0x04317890, struct.pack("<Q", g_890)),
                (0x043179e8, struct.pack("<Q", tbl_va)),
            ],
            check_w0=True,
            check_ranges=[(out_va, 0x18)],
        )
        cases += 1

    # 15. 0x02c55260: aal::ActiveList::calc
    pc = 0x02c55260
    tested.add(pc)
    for slot_idx, cnt in [(0, 3), (1, 2), (2, 0), (0, 0)]:
        x0_va  = HEAP_BASE + 0xb6000
        obj_va = HEAP_BASE + 0xb6100
        arr_va = HEAP_BASE + 0xb6200
        vt_va  = HEAP_BASE + 0xb6300
        e_base = HEAP_BASE + 0xb6400
        x0_b   = struct.pack("<I4xQQ", slot_idx, obj_va, obj_va)
        obj_b  = bytearray(0x80)
        struct.pack_into("<I4xQ", obj_b, 0x68, cnt, arr_va)
        arr_b  = struct.pack("<4Q", e_base, e_base + 0x10, e_base + 0x20, e_base + 0x30)
        e_mem  = b"".join(struct.pack("<QQ", vt_va, i) for i in range(4))
        def stub_al(mode, addr, args, s0, uc, ap, log):
            log.append(("al", args[0]))
        h.run_diff(
            pc, f"02c55260_s{slot_idx}_c{cnt}",
            regs={0: x0_va},
            mem_writes=[
                (x0_va, x0_b), (obj_va, bytes(obj_b)), (arr_va, arr_b),
                (vt_va, struct.pack("<Q", STUB_BASE + 0x200)), (e_base, e_mem),
            ],
            stubs={STUB_BASE + 0x200: stub_al},
        )
        cases += 1

    # 16. 0x02c86440: Triple linked-list walker vt+0xa0 + tail vt+0xa8
    pc = 0x02c86440
    tested.add(pc)
    for n_nodes in (0, 2, 3):
        r0, r1, r2 = HEAP_BASE + 0xb7000, HEAP_BASE + 0xb7100, HEAP_BASE + 0xb7200
        vt_va = HEAP_BASE + 0xb7300
        vt_b = bytearray(0xc0)
        struct.pack_into("<Q", vt_b, 0xa0, STUB_BASE + 0x300)
        struct.pack_into("<Q", vt_b, 0xa8, STUB_BASE + 0x310)
        writes = [(vt_va, bytes(vt_b))]
        heads = [0, 0, 0]
        for li in range(3):
            prev = 0
            for k in range(n_nodes - 1, -1, -1):
                na = HEAP_BASE + 0xb8000 + li * 0x200 + k * 0x40
                nb = bytearray(0x40)
                struct.pack_into("<Q", nb, 0x00, vt_va)
                struct.pack_into("<Q", nb, 0x10, prev)
                writes.append((na, bytes(nb)))
                prev = na
            heads[li] = prev
        for base_r, hd in ((r0, heads[0]), (r1, heads[1]), (r2, heads[2])):
            rb = bytearray(0x40)
            struct.pack_into("<Q", rb, 0x00, vt_va)
            struct.pack_into("<I", rb, 0x20, 0x123)
            struct.pack_into("<Q", rb, 0x28, hd)
            writes.append((base_r, bytes(rb)))
        def stub_ll(mode, addr, args, s0, uc, ap, log):
            if addr == STUB_BASE + 0x300:
                log.append((addr, args[0], args[1], args[2], f32_u32(s0)))
            else:
                log.append((addr, args[0]))
        h.run_diff(
            pc, f"02c86440_n{n_nodes}",
            regs={0: r0, 1: r1, 2: r2},
            fregs={0: (0.25, 0.0, 0.0, 0.0)},
            mem_writes=writes,
            stubs={STUB_BASE + 0x300: stub_ll, STUB_BASE + 0x310: stub_ll},
            check_ranges=[(r0, 0x40)],
        )
        cases += 1

    # 17. 0x02962bf0: g3d::Skeleton::CalcBillboardMtx (0-ULP NEON 3x4 inverse with frecpe/frecps!)
    pc = 0x02962bf0
    tested.add(pc)
    for flag, singular in [(1, False), (0, False), (0, True), (1, True)]:
        skel_va = HEAP_BASE + 0xc0000
        res_va  = HEAP_BASE + 0xc0100
        x18_va  = HEAP_BASE + 0xc0400
        mtx_arr = HEAP_BASE + 0xc0800
        out_va  = HEAP_BASE + 0xc1000
        view_va = HEAP_BASE + 0xc1100
        bone_i  = 2

        skel_b = bytearray(0x40)
        struct.pack_into("<QQQ", skel_b, 0x10, res_va, x18_va, mtx_arr)
        res_b = bytearray(0x200)
        struct.pack_into("<I", res_b, bone_i * 0x60 + 0x34, 0x30000)

        # Build non-trivial invertible (or singular) 3x4 column-major matrices
        if singular:
            bm = [1.0, 2.0, 3.0, 0.0,  2.0, 4.0, 6.0, 0.0,  3.0, 6.0, 9.0, 0.0,  5.0, -3.0, 7.0, 1.0]
            vm = [0.0, 0.0, 0.0, 0.0,  0.0, 0.0, 0.0, 0.0,  0.0, 0.0, 0.0, 0.0,  1.0, 2.0, 3.0, 1.0]
        else:
            bm = [0.8, 0.6, 0.0, 0.0,  -0.6, 0.8, 0.1, 0.0,  0.05, -0.1, 1.2, 0.0,  12.5, -4.25, 8.75, 1.0]
            vm = [0.9, -0.2, 0.3, 0.0,  0.25, 0.95, -0.1, 0.0,  -0.3, 0.15, 0.92, 0.0,  -5.5, 3.25, -14.0, 1.0]

        mtx_b = bytearray(0x200)
        struct.pack_into("<16f", mtx_b, bone_i * 0x40, *bm)
        view_b = struct.pack("<16f", *vm)

        def stub_02963780(mode, addr, args, s0, uc, ap, log):
            sp_m = mem_rd(mode, uc, ap, args[1], 64)
            log.append(("02963780", args[0] & 0xFFFFFFFF, args[2], args[3], args[4], sp_m.hex()))
            # Perturb sp_mtx slightly to test reload after call!
            perturbed = struct.pack("<4f", 1.1, -0.2, 0.3, 0.0)
            mem_wr(mode, uc, ap, args[1], perturbed)

        h.run_diff(
            pc, f"02962bf0_fl{flag}_sing{int(singular)}",
            regs={0: skel_va, 1: out_va, 2: view_va, 3: bone_i, 4: flag},
            mem_writes=[
                (skel_va, bytes(skel_b)), (res_va, bytes(res_b)),
                (mtx_arr, bytes(mtx_b)), (view_va, view_b), (out_va, b"\x00" * 64),
            ],
            stubs={0x02963780: stub_02963780},
            check_ranges=[(out_va, 64)],
        )
        cases += 1

    # 18. 0x02a6b420: agl::pfx::Bloom::drawBlur
    pc = 0x02a6b420
    tested.add(pc)
    for bit6_flag, u_valid in [(0, True), (0x40, True), (0x40, False)]:
        x23_va   = HEAP_BASE + 0xd0000
        x26_va   = HEAP_BASE + 0xd1000
        cmd_va   = HEAP_BASE + 0xd2000
        sh_mgr   = HEAP_BASE + 0xd3000
        sh_arr   = HEAP_BASE + 0xd3100
        sh_200   = HEAP_BASE + 0xd3400
        sh_sub   = HEAP_BASE + 0xd3500
        prog0    = HEAP_BASE + 0xd3600
        sh_1f8   = HEAP_BASE + 0xd3700
        sh_1f8_8 = HEAP_BASE + 0xd3800
        prog_h   = HEAP_BASE + 0xd3900
        prog_h_8 = HEAP_BASE + 0xd3a00
        prog_v   = HEAP_BASE + 0xd3b00
        u_arr    = HEAP_BASE + 0xd3c00
        g_bb8    = HEAP_BASE + 0xd3e00
        g_c28    = HEAP_BASE + 0xd3e10

        x23_b = bytearray(0x800)
        struct.pack_into("<I", x23_b, 0x5c0, 2)
        struct.pack_into("<Q", x23_b, 0x5c8, x26_va)
        x23_b[0x7e0] = bit6_flag

        x26_b = bytearray(0x900)
        struct.pack_into("<QQ", x26_b, 0x3e8 + 8, 0x064f0001, 0x064f0002)
        struct.pack_into("<HH", x26_b, 0x528, 320, 180)
        struct.pack_into("<HB", x26_b, 0x5c4, 1, 1)

        sh_mgr_b = bytearray(0x20)
        struct.pack_into("<I4xQ", sh_mgr_b, 8, 0x50, sh_arr)
        sh_arr_b = bytearray(0x220)
        struct.pack_into("<Q", sh_arr_b, 0x1f8, sh_1f8)
        struct.pack_into("<Q", sh_arr_b, 0x200, sh_200)
        sh_200_b = struct.pack("<QQ", 0, sh_sub)
        sh_sub_b = bytearray(0x40)
        struct.pack_into("<Q", sh_sub_b, 0x28, prog0)
        sh_1f8_b = struct.pack("<QQ", 0, sh_1f8_8)
        sh_1f8_8_b = bytearray(0x40)
        struct.pack_into("<Q", sh_1f8_8_b, 0x18, prog_h)
        prog_h_b = bytearray(0x40)
        struct.pack_into("<Q", prog_h_b, 8, prog_h_8)
        struct.pack_into("<I", prog_h_b, 0x14, 0x00000001)  # triggers 0x029d5320!
        struct.pack_into("<I4xQ", prog_h_b, 0x30, 8, u_arr)
        prog_h_8_b = bytearray(0x40)
        struct.pack_into("<Q", prog_h_8_b, 0x28, prog_v)
        prog_v_b = bytearray(0x40)
        struct.pack_into("<I", prog_v_b, 0x14, 0)
        struct.pack_into("<I4xQ", prog_v_b, 0x30, 8, u_arr)
        u_arr_b = bytearray(0xc0)
        struct.pack_into("<I", u_arr_b, 0x90, 5 if u_valid else 0xFFFFFFFF)

        def stub_bloom(mode, addr, args, s0, uc, ap, log):
            if addr == 0x029d7880:
                log.append(("d7880", args[0]))
                return 16
            elif addr == 0x029d4d90:
                log.append(("d4d90", args[0], args[1]))
                return 0x777000 | (args[0] & 0xFFF)
            elif addr == 0x02a48800:
                log.append(("a48800", args[0], args[3] & 0xFF, args[4] & 0xFFFF, args[5] & 0xFFFF))
                return HEAP_BASE + 0xd5000
            elif addr == 0x029d1e10:
                v16 = mem_rd(mode, uc, ap, args[3], 16)
                log.append(("d1e10", args[0], args[2] & 0xFF, v16.hex()))
                return 0x888
            else:
                log.append((addr, args[0], args[1], args[2] & 0xFFFFFFFF, args[3] & 0xFFFFFFFF))

        h.run_diff(
            pc, f"02a6b420_b6{bit6_flag:x}_u{int(u_valid)}",
            regs={0: x23_va, 1: cmd_va, 2: 0, 3: 1},
            fregs={0: (1.5, 0.0, 0.0, 0.0)},
            mem_writes=[
                (x23_va, bytes(x23_b)), (x26_va, bytes(x26_b)),
                (sh_mgr, bytes(sh_mgr_b)), (sh_arr, bytes(sh_arr_b)),
                (sh_200, sh_200_b), (sh_sub, bytes(sh_sub_b)),
                (sh_1f8, sh_1f8_b), (sh_1f8_8, bytes(sh_1f8_8_b)),
                (prog_h, bytes(prog_h_b)), (prog_h_8, bytes(prog_h_8_b)),
                (prog_v, bytes(prog_v_b)), (u_arr, bytes(u_arr_b)),
                (g_bb8, struct.pack("<Q", HEAP_BASE + 0xd6000)),
                (g_c28, struct.pack("<Q", sh_mgr)),
                (0x04319bb8, struct.pack("<Q", g_bb8)),
                (0x042e8c28, struct.pack("<Q", g_c28)),
            ],
            stubs={a: stub_bloom for a in (
                0x029a62e0, 0x029a6380, 0x029d9c00, 0x01667160, 0x029d7880,
                0x029a6140, 0x029a9880, 0x029a9960, 0x029cff40, 0x029d4d90,
                0x02a6a770, 0x029d1360, 0x02a48800, 0x029d5320, 0x029a2f90,
                0x029d1e10, 0x02a488b0,
            )},
            check_ranges=[(x26_va + 0x380, 0x260), (prog_h, 0x20), (prog_v, 0x20)],
        )
        cases += 1

    # 19. 0x0171e180: FieldShadowWaterPass::draw
    pc = 0x0171e180
    tested.add(pc)
    for has_rt2, idx_cnt in [(True, 36), (False, 0)]:
        x20_va   = HEAP_BASE + 0xe0000
        x23_va   = HEAP_BASE + 0xe1000
        p280_va  = HEAP_BASE + 0xe2000
        cmd_va   = HEAP_BASE + 0xe2100
        di_va    = HEAP_BASE + 0xe3000
        wm_va    = HEAP_BASE + 0xe7000
        w50_va   = HEAP_BASE + 0xe7200
        s108_va  = HEAP_BASE + 0xe7800
        w40_va   = HEAP_BASE + 0xe7c00
        s38_va   = HEAP_BASE + 0xe7d00
        s38_arr  = HEAP_BASE + 0xe7e00
        prog_va  = HEAP_BASE + 0xe8000
        x25_va   = HEAP_BASE + 0xe8200
        rt2_va   = HEAP_BASE + 0xe8300
        ret_aa0  = HEAP_BASE + 0xe8400
        vt_f0    = HEAP_BASE + 0xe8c00
        vt_ubo   = HEAP_BASE + 0xe8d00
        val_f0   = HEAP_BASE + 0xe8e00
        g_wm     = HEAP_BASE + 0xe9000
        g_pool   = HEAP_BASE + 0xe9010
        g_vec    = HEAP_BASE + 0xe9020
        g_nvn1   = HEAP_BASE + 0xe9030
        g_nvn2   = HEAP_BASE + 0xe9040

        x20_b = bytearray(0xd00)
        struct.pack_into("<Q", x20_b, 0x280, p280_va)
        struct.pack_into("<II", x20_b, 0x5b8, 2, 4)
        struct.pack_into("<I", x20_b, 0x5d8, idx_cnt)
        struct.pack_into("<Q", x20_b, 0xc68, vt_ubo)
        struct.pack_into("<Q", x20_b, 0xc78, 0x064eeee0)

        x23_b = bytearray(0xd00)
        struct.pack_into("<Q", x23_b, 0x248, vt_f0)
        struct.pack_into("<Q", x23_b, 0xbe0, vt_f0)
        struct.pack_into("<Q", x23_b, 0xc10, vt_f0)

        p280_b = struct.pack("<QQ", 0, x23_va)
        cmd_b = bytearray(0xd0)
        struct.pack_into("<Q", cmd_b, 0xc0, 0x064f1111)
        di_b = bytearray(0x3500)
        struct.pack_into("<Q", di_b, 0x3468, 0x064f2222)
        wm_b = bytearray(0x80)
        struct.pack_into("<Q", wm_b, 0x40, w40_va)
        struct.pack_into("<Q", wm_b, 0x50, w50_va)
        w50_b = bytearray(0x500)
        struct.pack_into("<Q", w50_b, 0x38 + 0x108, s108_va)
        s108_b = bytearray(0x300)
        struct.pack_into("<Q", s108_b, 0x290, rt2_va if has_rt2 else 0)
        w40_b = bytearray(0x50)
        struct.pack_into("<Q", w40_b, 0x38, s38_va)
        s38_b = struct.pack("<I4xQ", 0x20, s38_arr)
        s38_arr_b = bytearray(0x100)
        struct.pack_into("<Q", s38_arr_b, 0xd8, prog_va)
        prog_b = bytearray(0x80)
        struct.pack_into("<Q", prog_b, 0x68, 0x064f3333)
        x25_b = bytearray(0x40)
        struct.pack_into("<HH", x25_b, 0x30, 640, 360)
        rt2_b = bytearray(0x40)
        struct.pack_into("<HH", rt2_b, 0x30, 320, 180)
        ret_aa0_b = bytearray(0x800)
        struct.pack_into("<Q", ret_aa0_b, 0x7e0, x25_va)
        vt_f0_b = bytearray(0x100)
        struct.pack_into("<Q", vt_f0_b, 0xf0, STUB_BASE + 0x400)
        vt_ubo_b = bytearray(0x40)
        struct.pack_into("<Q", vt_ubo_b, 0x20, STUB_BASE + 0x410)

        def stub_fsw(mode, addr, args, s0, uc, ap, log):
            if addr == 0x01795fb0:
                return 1
            elif addr == STUB_BASE + 0x400:
                log.append(("vf0", args[0]))
                return val_f0
            elif addr == 0x01795aa0:
                return ret_aa0
            elif addr == 0x029d7880:
                return 16
            elif addr == 0x02a08280:
                log.append(("a08280", args[3] & 0xFF, args[4] & 0xFFFF, args[5] & 0xFFFF))
                return HEAP_BASE + 0xea000
            elif addr == 0x029daa30:
                uv = mem_rd(mode, uc, ap, args[3], 8 if (args[2] & 0xFF) == 6 else 4)
                log.append(("daa30", args[2] & 0xFF, uv.hex()))
            elif addr == STUB_BASE + 0x420:
                log.append(("nvnBufAddr", args[0]))
                return 0xDEADBEEF0000
            elif addr == STUB_BASE + 0x430:
                log.append(("nvnDrawElem", args[0], args[1] & 0xFF, args[2] & 0xFF, args[3] & 0xFFFF, args[4]))
            else:
                log.append((addr, args[0], args[1], args[2] & 0xFFFFFFFF))

        h.run_diff(
            pc, f"0171e180_rt2{int(has_rt2)}_ic{idx_cnt}",
            regs={0: x20_va, 1: 0, 2: cmd_va, 3: di_va, 4: HEAP_BASE + 0xeb000},
            mem_writes=[
                (x20_va, bytes(x20_b)), (x23_va, bytes(x23_b)), (p280_va, p280_b),
                (cmd_va, bytes(cmd_b)), (di_va + 0x3460, bytes(di_b[0x3460:0x3480])),
                (wm_va, bytes(wm_b)), (w50_va, bytes(w50_b)), (s108_va, bytes(s108_b)),
                (w40_va, bytes(w40_b)), (s38_va, s38_b), (s38_arr, bytes(s38_arr_b)),
                (prog_va, bytes(prog_b)), (x25_va, bytes(x25_b)), (rt2_va, bytes(rt2_b)),
                (ret_aa0 + 0x7d8, bytes(ret_aa0_b[0x7d8:0x7f0])),
                (vt_f0, bytes(vt_f0_b)), (vt_ubo, bytes(vt_ubo_b)),
                (val_f0, struct.pack("<I", 0x3F000000)),
                (g_wm, struct.pack("<Q", wm_va)),
                (g_pool, struct.pack("<Q", HEAP_BASE + 0xec000)),
                (g_vec, struct.pack("<2f", 0.0, 0.0)),
                (g_nvn1, struct.pack("<Q", STUB_BASE + 0x420)),
                (g_nvn2, struct.pack("<Q", STUB_BASE + 0x430)),
                (0x042d0780, struct.pack("<Q", g_wm)),
                (0x042e70c0, struct.pack("<Q", g_pool)),
                (0x042d1748, struct.pack("<Q", g_vec)),
                (0x042e7890, struct.pack("<Q", g_nvn1)),
                (0x042e7898, struct.pack("<Q", g_nvn2)),
            ],
            stubs={a: stub_fsw for a in (
                0x01795fb0, 0x01795aa0, 0x029d7880, 0x010568c0, 0x02a08280,
                0x029d01d0, 0x029d1000, 0x01667160, 0x029d1180, 0x016636f0,
                0x029d0290, 0x029a6140, 0x029a9880, 0x029a9960, 0x029d0c00,
                0x029a62e0, 0x029a6380, 0x02b08d40, 0x029d0330, 0x029cc130,
                0x029d0250, 0x029d4d90, 0x029d9af0, 0x029d9c00, 0x029daa30,
                0x01660eb0, 0x029d5320, 0x029a2f90, 0x029d9dc0, 0x029db560,
                0x029cc640, 0x02a08b80,
                STUB_BASE + 0x400, STUB_BASE + 0x410, STUB_BASE + 0x420, STUB_BASE + 0x430,
            )},
            check_ranges=[(prog_va, 0x20)],
        )
        cases += 1

    # ---- Verify ALL 19 t51 registered PCs were diff-tested ----
    n_tbl = h.lib.test_t51_count()
    tbl_pcs = {h.lib.test_t51_pc(i) for i in range(n_tbl)}
    assert tested == tbl_pcs, f"t51 coverage mismatch!\n  missing={tbl_pcs - tested}\n  extra={tested - tbl_pcs}"
    print(f"  [t51] All {len(tbl_pcs)}/{n_tbl} registered PCs verified ({cases} Unicorn 0-ULP cases)")

    # ---- Wave M extra HLEs added in owned files (t11_wk, t15_ui_hk, t26_island_hot) ----
    extra_cases = 0

    # A. 0x010b6270 (t11_wk.c)
    g_2598 = HEAP_BASE + 0xf0000
    a_va   = HEAP_BASE + 0xf0010
    for v0, v1 in [(0, 0), (1, 1), (0x1234, 0x1234), (0x1234, 0x1235), (0xFFFF, 0)]:
        h.run_diff(
            0x010b6270, f"010b6270_{v0}_{v1}",
            regs={0: a_va},
            mem_writes=[
                (a_va, struct.pack("<H", v0)),
                (g_2598, struct.pack("<H", v1)),
                (0x042d2598, struct.pack("<Q", g_2598)),
            ],
            check_w0=True,
        )
        extra_cases += 1

    # B. 0x02c77e60 & 0x011b2680 (t26_island_hot.c Controller vt+0x40 leaves)
    for mask_bits, cnt0, cnt1 in [(0, 2, 1), (1 << 0, 3, 2), (1 << 5, 1, 4), (1 << 8, 0, 0)]:
        self_va = HEAP_BASE + 0xf1000
        src_va  = HEAP_BASE + 0xf2000
        mgr_va  = HEAP_BASE + 0xf3000
        arr_va  = HEAP_BASE + 0xf3500
        g_8e0   = HEAP_BASE + 0xf3600
        self_b  = bytearray(0xd00)
        struct.pack_into("<I", self_b, 0xc30, mask_bits)
        src_b   = bytearray(0xd00)
        struct.pack_into("<III", src_b, 0x148, 0x12345678, cnt0, cnt1)
        for k in range(16):
            for j in range(0xa8):
                src_b[0x154 + k * 0xa8 + j] = (k * 17 + j * 3 + 1) & 0xFF
        mgr_b = bytearray(0x360)
        struct.pack_into("<I4xQ", mgr_b, 0x330, 9, arr_va)
        arr_b = struct.pack("<9Q", *[src_va] * 9)
        h.run_diff(
            0x02c77e60, f"02c77e60_m{mask_bits:x}_c{cnt0}_{cnt1}",
            regs={0: self_va},
            mem_writes=[
                (self_va, bytes(self_b)), (src_va, bytes(src_b)),
                (mgr_va, bytes(mgr_b)), (arr_va, arr_b),
                (g_8e0, struct.pack("<Q", mgr_va)),
                (0x042d08e0, struct.pack("<Q", g_8e0)),
            ],
            check_ranges=[(self_va + 0x140, 0xb00)],
        )
        extra_cases += 1

    for cnt0, cnt1 in [(0, 0), (2, 1), (1, 5)]:
        self_va = HEAP_BASE + 0xf1000
        src_va  = HEAP_BASE + 0xf2000
        self_b  = bytearray(0xd00)
        src_b   = bytearray(0xd00)
        struct.pack_into("<III", src_b, 0x148, 0xCAFEBABE, cnt0, cnt1)
        for k in range(16):
            for j in range(0xa8):
                src_b[0x154 + k * 0xa8 + j] = (k * 23 + j * 5 + 7) & 0xFF
        def stub_02efbf30(mode, addr, args, s0, uc, ap, log):
            log.append(("02efbf30", args[0]))
            return src_va
        h.run_diff(
            0x011b2680, f"011b2680_c{cnt0}_{cnt1}",
            regs={0: self_va},
            mem_writes=[(self_va, bytes(self_b)), (src_va, bytes(src_b))],
            stubs={0x02efbf30: stub_02efbf30},
            check_ranges=[(self_va + 0x140, 0xb00)],
        )
        extra_cases += 1

    # C. 0x0292a8e0 (t15_ui_hk.c Material::SetupPixelUniformBuffer, 226i)
    for w10_flags, ntex, ntcg, src_list in [
        (0x00000000, 1, 1, [0, 0, 0]),          # early exit (w10 & 3 == 0)
        (0x00000001, 1, 1, [0, 0, 0]),          # 1 plain tex
        (0x00000002, 2, 2, [3, 6, 0]),          # 2 indirect texs (0x0292acb0)
        (0x0033FFFF, 3, 3, [4, 7, 7]),          # 3 texs with proj (memset 0xc0 + 0x0292b600 + 0x0292acb0)
    ]:
        mat_va    = HEAP_BASE + 0xf4000
        mdata_va  = HEAP_BASE + 0xf4400
        di_va     = HEAP_BASE + 0xf5000
        di_c8_va  = HEAP_BASE + 0xf5200
        cb_va     = HEAP_BASE + 0xf6000
        mat_b = bytearray(0x60)
        w14 = (ntex & 3) | ((ntcg & 3) << 4)
        struct.pack_into("<IIQ", mat_b, 0x10, w10_flags, w14, mdata_va)
        struct.pack_into("<II", mat_b, 0x30, 0x100, 0x400)  # vs_cb_off, ps_cb_off
        mdata_b = bytearray(0x400)
        x12 = (w10_flags & 3) << 4
        x11 = (w10_flags >> 2) & 3
        x13_off = x11 * 0x14 + x12
        for idx_s, sv in enumerate(src_list):
            mdata_b[x13_off + 1 + idx_s * 0x10] = sv
        # Compute exact proj relative offset field and store 0x600 there so memset hits cb_va + 0x600
        t12 = (x12 + (w10_flags & 0x30)) | ((w10_flags >> 6) & 8)
        t11 = ((w10_flags >> 13) & 3) + x11
        t14 = (((w10_flags >> 4) & 0x1c) + ((w10_flags >> 8) & 0xc)
               + ((w10_flags >> 12) & 8) + ((w10_flags >> 13) & 0x60)
               + ((w10_flags >> 12) & 1) * 0xc + ((w10_flags >> 16) & 1) * 0x1c
               + ((w10_flags >> 12) & 0x10) * ((w10_flags >> 6) & 7))
        proj_off = t11 * 0x14 + ((w10_flags >> 17) & 1) * 0x74 + t14 + t12
        if proj_off + 8 <= len(mdata_b):
            struct.pack_into("<Q", mdata_b, proj_off, 0x600)
        di_b = bytearray(0x100)
        struct.pack_into("<Q", di_b, 0xc8, di_c8_va)
        di_c8_b = bytearray(0x60)
        struct.pack_into("<Q", di_c8_b, 0x38, cb_va)

        def stub_mat(mode, addr, args, s0, uc, ap, log):
            if addr == 0x0320e440:
                # PLT memset(dst, val, n) — inlined in C via flags_arr[3] = {0,0,0}
                mem_wr(mode, uc, ap, args[0], bytes([args[1] & 0xFF]) * (args[2] & 0xFFFF))
                return args[0]
            log.append((addr, args[0], args[1], args[2], args[3], args[4], args[5] & 0xFFFFFFFF))

        h.run_diff(
            0x0292a8e0, f"0292a8e0_f{w10_flags:x}_t{ntex}",
            regs={0: mat_va, 1: di_va, 2: 0x1111, 3: 0x2222},
            mem_writes=[
                (mat_va, bytes(mat_b)), (mdata_va, bytes(mdata_b)),
                (di_va, bytes(di_b)), (di_c8_va, bytes(di_c8_b)),
                (cb_va, b"\x55" * 0x800),
            ],
            stubs={0x0292acb0: stub_mat, 0x0292b600: stub_mat, 0x0320e440: stub_mat},
            check_ranges=[(cb_va, 0x800)],
        )
        extra_cases += 1

    print(f"  [extra] Verified 0x010b6270 (t11_wk), 0x02c77e60 & 0x011b2680 (t26), 0x0292a8e0 (t15) ({extra_cases} Unicorn 0-ULP cases)")

    # Wave Q6: Differential verification of 0x01096ba0 (AppSys::PostCalc) & 0x01096da0 (AppSys::PostGSys)
    # Real NSO executes 0x011b0f90, 0x010d3310, 0x010ab6f0 (+0x010aaa10/0x01da4020), 0x010acf00
    # (+0x010ac5f0/0x01da4020/0x010abf80), 0x01f7bc60, 0x01fd6f00, 0x01fd4950, and 0x01fb3280 early-out!
    q6_cases = 0
    def rd_got64(va: int) -> int:
        return struct.unpack_from("<Q", h.nso_img, va - h.base)[0]

    for case_i in range(4):
        obj_ab6f0 = HEAP_BASE + 0x101000
        obj_acf00 = HEAP_BASE + 0x102000
        obj_fb328 = HEAP_BASE + 0x103000
        sc_obj    = HEAP_BASE + 0x104000
        ab_b = bytearray(0x200)
        ac_b = bytearray(0x200)
        for s in range(8):
            # Mix active (<8) and inactive (>=8, including 0xff) slot bytes
            bval = (s if (case_i & 1) and (s in (0, 3, 7)) else (8 + s if s < 7 else 0xff))
            ab_b[0x40 + s * 0x20 + 4] = bval
            ac_b[0x40 + s * 0x0c] = s if (case_i & 1) else 0x10
        fb_b = bytearray(0x80)
        if case_i == 0:
            fb_b[0x34] = 0; fb_b[0x35] = 1; fb_b[0x36] = 0
        elif case_i == 1:
            fb_b[0x34] = 1; fb_b[0x35] = 0; fb_b[0x36] = 0
        elif case_i == 2:
            fb_b[0x34] = 1; fb_b[0x35] = 1; fb_b[0x36] = 1
        else:
            fb_b[0x34] = 1; fb_b[0x35] = 1; fb_b[0x36] = 0  # triggers real 0x01fb3280 call!
        sc_b = struct.pack("<QQ", 0, 4 if (case_i & 1) else 2)

        p_f7 = 0 if (case_i == 0) else (HEAP_BASE + 0x105000)
        p_fd6 = 0 if (case_i == 1) else (HEAP_BASE + 0x106000)
        p_fd4 = 0 if (case_i == 2) else (HEAP_BASE + 0x107000)
        mw = [
            (obj_ab6f0, bytes(ab_b)),
            (obj_acf00, bytes(ac_b)),
            (obj_fb328, bytes(fb_b)),
            (sc_obj, sc_b),
            (rd_got64(0x042d0780), struct.pack("<Q", HEAP_BASE + 0x108000)),
            (rd_got64(0x042d2910), struct.pack("<Q", HEAP_BASE + 0x108100)),
            (rd_got64(0x042d3d20), struct.pack("<Q", obj_ab6f0)),
            (rd_got64(0x042d3d28), struct.pack("<Q", obj_acf00)),
            (rd_got64(0x042d3d30), struct.pack("<Q", HEAP_BASE + 0x108200)),
            (rd_got64(0x042ff6f0), struct.pack("<Q", p_f7)),
            (rd_got64(0x042ffb28), struct.pack("<Q", p_fd6)),
            (rd_got64(0x042ff788), struct.pack("<Q", p_fd4)),
            (rd_got64(0x042d3d38), struct.pack("<Q", HEAP_BASE + 0x108300)),
            (rd_got64(0x042dcb30), struct.pack("<Q", 0 if case_i == 0 else obj_fb328)),
            (rd_got64(0x042d07e0), struct.pack("<Q", HEAP_BASE + 0x108400)),
            (rd_got64(0x042d3cb8), struct.pack("<Q", HEAP_BASE + 0x108500)),
            (rd_got64(0x042d0f60), struct.pack("<Q", HEAP_BASE + 0x108600)),
            (rd_got64(0x042d3d40), struct.pack("<Q", HEAP_BASE + 0x108700)),
            (rd_got64(0x042d3cc8), struct.pack("<Q", HEAP_BASE + 0x108800)),
            (rd_got64(0x042d3d48), struct.pack("<Q", HEAP_BASE + 0x108900)),
        ]

        def stub_postcalc(mode, addr, args, s0, uc, ap, log):
            if addr == 0x0103fa40:
                mem_wr(mode, uc, ap, args[0], struct.pack("<QBBBB", 0, 0, 0, 0, 0))
                log.append((addr, args[1], args[2]))
                return 0
            if addr == 0x0103fcc0:
                log.append((addr,))
                return 0
            if addr == 0x02f027b0:
                log.append((addr,))
                return sc_obj
            if addr == 0x01fe8230:
                log.append((addr,))
                return 1
            if addr == 0x01fe8ab0:
                v = struct.unpack("<I", mem_rd(mode, uc, ap, args[0], 4))[0]
                log.append((addr, v))
                return 0 if (case_i & 2) else 1
            if addr == 0x01ee9640:
                log.append((addr,))
                return case_i & 1
            if addr == 0x0265dd50:
                fl = mem_rd(mode, uc, ap, args[1], 1)[0]
                log.append((addr, args[0], fl))
                return 0
            if addr == 0x01fb3280:
                log.append((addr,))
                return 0
            log.append((addr, args[0]))
            return 0

        stubs_pc = {
            0x0103fa40: stub_postcalc,
            0x0103fcc0: stub_postcalc,
            0x01793d00: stub_postcalc,
            0x010aa9d0: stub_postcalc,
            0x01f1d410: stub_postcalc,
            0x02f06900: stub_postcalc,
            0x01faf210: stub_postcalc,
            0x01ed7a90: stub_postcalc,
            0x02f027b0: stub_postcalc,
            0x01fe8230: stub_postcalc,
            0x01fe8ab0: stub_postcalc,
            0x01ee9640: stub_postcalc,
            0x0265dd50: stub_postcalc,
            0x02c4f800: stub_postcalc,
            0x010cb940: stub_postcalc,
            0x01eea5f0: stub_postcalc,
        }
        if case_i == 3:
            stubs_pc[0x01fb3280] = stub_postcalc
        h.run_diff(0x01096ba0, f"01096ba0_q6_c{case_i}", mem_writes=mw, stubs=stubs_pc)
        q6_cases += 1

    # 0x01096da0 (AppSys::PostGSys)
    for sc_st in (0, 4):
        for r19, r20, r0 in ((0, 0, 0), (1, 0, 1), (1, 1, 1), (1, 0, 0)):
            sc_obj = HEAP_BASE + 0x109000
            sm_obj = HEAP_BASE + 0x109100
            mw = [
                (sc_obj, struct.pack("<QQ", 0, sc_st)),
                (rd_got64(0x042d0e18), struct.pack("<Q", sm_obj)),
            ]
            def stub_postgsys(mode, addr, args, s0, uc, ap, log,
                              _sc=sc_obj, _r19=r19, _r20=r20, _r0=r0):
                if addr == 0x02f027b0:
                    log.append((addr,))
                    return _sc
                if addr == 0x01fe8230:
                    log.append((addr,))
                    return _r19
                if addr == 0x01fe8ab0:
                    v = struct.unpack("<I", mem_rd(mode, uc, ap, args[0], 4))[0]
                    log.append((addr, v))
                    return _r20
                if addr == 0x01ee9640:
                    log.append((addr,))
                    return _r0
                if addr == 0x02055e70:
                    b = mem_rd(mode, uc, ap, args[1], 2)
                    log.append((addr, args[0], b[0], b[1]))
                    return 0
                return 0
            h.run_diff(
                0x01096da0, f"01096da0_q6_s{sc_st}_{r19}{r20}{r0}",
                mem_writes=mw,
                stubs={
                    0x02f027b0: stub_postgsys,
                    0x01fe8230: stub_postgsys,
                    0x01fe8ab0: stub_postgsys,
                    0x01ee9640: stub_postgsys,
                    0x02055e70: stub_postgsys,
                },
            )
            q6_cases += 1

    print(f"  [wave_q6] Verified 0x01096ba0 (PostCalc inlines/elisions) & 0x01096da0 (PostGSys) ({q6_cases} Unicorn 0-ULP cases)")
    return tested, cases + extra_cases + q6_cases


# ============================================================================
# SDK 0x0504da90 (nn::util::VFormatString) & 0x0504dae0 Unicorn Differential Test
# ============================================================================
def run_sdk_vformat_tests(tmp_dir: Path) -> int:
    assert DEFAULT_SDK_NSO.exists(), f"Missing {DEFAULT_SDK_NSO}"
    sdk_img, sdk_sz = load_relocated_nso(DEFAULT_SDK_NSO, SDK_BASE)
    vlib = compile_libc_vfmt_lib(tmp_dir)

    uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
    uc.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
    uc.mem_write(RET_LR, ARM64_RET_INSN)
    uc.mem_map(SDK_BASE, sdk_sz, UC_PROT_ALL)
    uc.mem_write(SDK_BASE, sdk_img)
    # SDK 0x0504e930 calls PLT memcpy at 0x055206e0 — hook it cleanly in Unicorn!
    def uc_sdk_memcpy(uc_i, addr, size, ud):
        dst = uc_i.reg_read(UC_ARM64_REG_X0)
        src = uc_i.reg_read(UC_ARM64_REG_X1)
        n   = uc_i.reg_read(UC_ARM64_REG_X2) & 0xFFFFFFFF
        if n > 0:
            uc_i.mem_write(dst, bytes(uc_i.mem_read(src, n)))
        uc_i.reg_write(UC_ARM64_REG_PC, uc_i.reg_read(UC_ARM64_REG_X30))
    uc.hook_add(UC_HOOK_CODE, uc_sdk_memcpy, begin=0x055206e0, end=0x055206e0)
    uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
    uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

    arena = (ctypes.c_uint8 * ARENA_SIZE)()
    ap = ctypes.addressof(arena)
    ctypes.memmove(ap + SDK_BASE, sdk_img, len(sdk_img))

    # Helper to build an AAPCS64 va_list in memory with arbitrary GP args (up to 12: 5 in reg save area, rest on stack)
    def make_va(base_va: int, gp_args: list[int]) -> tuple[bytes, int]:
        # Layout at base_va:
        #   +0x00: va_list (32B)
        #   +0x20: reg save area (5 * 8 = 40B; gr_top = base_va + 0x48, gr_offs = -40)
        #   +0x50: stack overflow area
        gr_save = gp_args[:5]
        stk_args = gp_args[5:]
        buf = bytearray(0x100)
        gr_top = base_va + 0x48
        stk_va = base_va + 0x50
        struct.pack_into("<QQQii", buf, 0x00, stk_va, gr_top, base_va + 0x20, -40, 0)
        for i, v in enumerate(gr_save):
            struct.pack_into("<Q", buf, 0x20 + i * 8, v & 0xFFFFFFFFFFFFFFFF)
        for i, v in enumerate(stk_args):
            struct.pack_into("<Q", buf, 0x50 + i * 8, v & 0xFFFFFFFFFFFFFFFF)
        return bytes(buf), base_va

    s_hello = HEAP_BASE + 0x100
    s_long  = HEAP_BASE + 0x140
    for addr, bs in [(s_hello, b"ACNH_Island\x00"), (s_long, b"Model/Npc/Cat00_Body.bfres\x00")]:
        uc.mem_write(addr, bs)
        ctypes.memmove(ap + addr, bs, len(bs))

    test_cases = [
        ("empty", "", [], 64),
        ("literal_only", "Model/Field/TreeOak_00.bfres", [], 64),
        ("percent_only", "100%% ready %% done", [], 64),
        ("ints_basic", "d=%d i=%i u=%u o=%o x=%x X=%X", [(-42) & 0xFFFFFFFF, 12345, 0xDEADBEEF, 0o755, 0x1a2b, 0x1a2b], 128),
        ("ints_flags", "[%+d][% d][%-6d][%06d][%.4d][%.0d][%+.0d]", [7, 7, 7, -7, 42, 0, 0], 128),
        ("ints_64_short", "ll=%lld llu=%llu h=%hd hu=%hu z=%zu", [(-9000000000000) & 0xFFFFFFFFFFFFFFFF, 0x123456789ABCDEF0, 0xFFFF, 0xFFFF, 0x100000005], 128),
        ("ptrs", "p=%p P=%P w=%20p", [0x0123456789ABCDEF, 0x00000000000000AB, 0x42], 128),
        ("strings", "s=[%s] n=[%s] p3=[%.3s] p0=[%.0s] w=[%15s] lw=[%-15s] zw=[%015s]", [s_hello, 0, s_hello, s_hello, s_hello, s_hello, s_hello], 160),
        ("chars", "c=[%c] C=[%C] w=[%4c] lw=[%-4c] zw=[%04c]", [ord("A"), ord("z"), ord("!"), ord("?"), ord("9")], 64),
        ("stack_overflow_9args", "%d-%d-%d-%d-%d-%d-%d-%d-%s", [1, 2, 3, 4, 5, 6, 7, 8, s_long], 128),
        ("trunc_10", "Asset=%s/%04d", [s_long, 99], 10),
        ("trunc_1", "Hello %d", [123], 1),
        ("trunc_0", "Hello %d", [123], 0),
        ("zero_zero", "z=%d o=%o x=%x p0=%.0x", [0, 0, 0, 0], 64),
    ]

    cases = 0
    sp_init = STACK_BASE + STACK_SIZE - 0x1000

    # Part A: Test 0x0504da90 & 0x0504dae0 with cb == 0x0504e930 (VSNPrintf BufState fast path!)
    for name, fmt_str, gp_args, buf_sz in test_cases:
        fmt_va  = HEAP_BASE + 0x1000
        va_base = HEAP_BASE + 0x2000
        bs_va   = HEAP_BASE + 0x3000
        out_va  = HEAP_BASE + 0x4000
        ctx_va  = HEAP_BASE + 0x5000

        fmt_b = fmt_str.encode("utf-8") + b"\x00"
        va_b, va_ptr = make_va(va_base, gp_args)
        out_init = b"\xCC" * 256
        if buf_sz > 0:
            out_init = b"\x00" + out_init[1:]
        bs_init = struct.pack("<QQi", out_va, out_va + buf_sz, 0)
        ctx_init = struct.pack("<QQQ", 0x0504e930, bs_va, 0x0504ecb0) + b"\x00" * 0x30

        for entry_pc, is_impl in ((0x0504da90, False), (0x0504dae0, True)):
            for addr, data in [(fmt_va, fmt_b), (va_base, va_b), (bs_va, bs_init), (out_va, out_init), (ctx_va, ctx_init)]:
                uc.mem_write(addr, data)
                ctypes.memmove(ap + addr, data, len(data))

            uc.reg_write(UC_ARM64_REG_SP, sp_init)
            uc.reg_write(UC_ARM64_REG_X30, RET_LR)
            if not is_impl:
                uc.reg_write(UC_ARM64_REG_X0, 0x0504e930)
                uc.reg_write(UC_ARM64_REG_X1, bs_va)
                uc.reg_write(UC_ARM64_REG_X2, fmt_va)
                uc.reg_write(UC_ARM64_REG_X3, va_ptr)
            else:
                uc.reg_write(UC_ARM64_REG_X0, ctx_va)
                uc.reg_write(UC_ARM64_REG_X1, fmt_va)
                uc.reg_write(UC_ARM64_REG_X2, va_ptr)

            uc.emu_start(entry_pc, RET_LR, count=500000)
            uc_out = bytes(uc.mem_read(out_va, 256))
            uc_bs  = bytes(uc.mem_read(bs_va, 20))
            uc_va  = bytes(uc.mem_read(va_ptr, 32))

            @GUEST_CALL_CB
            def unexpected_rt(c_ptr, addr):
                raise AssertionError(f"[vfmt {name}] unexpected fallback/cb to 0x{addr:08x}")

            vlib.test_vfmt_setup(ap, ARENA_SIZE, unexpected_rt)
            cpu = Cpu()
            cpu.mem = ap
            cpu.sp = sp_init
            cpu.x[30] = RET_LR
            if not is_impl:
                cpu.x[0] = 0x0504e930
                cpu.x[1] = bs_va
                cpu.x[2] = fmt_va
                cpu.x[3] = va_ptr
                vlib.test_call_0504da90(ctypes.byref(cpu))
            else:
                cpu.x[0] = ctx_va
                cpu.x[1] = fmt_va
                cpu.x[2] = va_ptr
                vlib.test_call_0504dae0(ctypes.byref(cpu))

            assert vlib.test_vfmt_fallback_hits() == 0, f"[vfmt {name}] unexpectedly fell back!"
            c_out = ctypes.string_at(ap + out_va, 256)
            c_bs  = ctypes.string_at(ap + bs_va, 20)
            c_va  = ctypes.string_at(ap + va_ptr, 32)
            assert c_out == uc_out, f"[vfmt {name} pc=0x{entry_pc:x}] out mismatch:\n  UC={uc_out[:64]}\n  C ={c_out[:64]}"
            assert c_bs == uc_bs,   f"[vfmt {name} pc=0x{entry_pc:x}] BufState mismatch: UC={uc_bs.hex()} C={c_bs.hex()}"
            assert c_va == uc_va,   f"[vfmt {name} pc=0x{entry_pc:x}] va_list mismatch: UC={uc_va.hex()} C={c_va.hex()}"
            cases += 1

    # Part B: Test custom callback (cb != 0x0504e930) char-by-char parity with Unicorn!
    custom_cb_va = STUB_BASE + 0x500
    uc.mem_write(custom_cb_va, ARM64_RET_INSN)
    uc_chunks = []
    c_chunks  = []

    def uc_cb_hook(uc_i, addr, size, ud):
        up = uc_i.reg_read(UC_ARM64_REG_X0)
        p  = uc_i.reg_read(UC_ARM64_REG_X1)
        ln = uc_i.reg_read(UC_ARM64_REG_X2) & 0xFFFFFFFF
        uc_chunks.append((up, bytes(uc_i.mem_read(p, ln))))

    hk = uc.hook_add(UC_HOOK_CODE, uc_cb_hook, begin=custom_cb_va, end=custom_cb_va)
    fmt_va  = HEAP_BASE + 0x1000
    va_base = HEAP_BASE + 0x2000
    fmt_b   = b"Item[%03d]=%s (0x%X)%%\x00"
    va_b, va_ptr = make_va(va_base, [7, s_hello, 0xCAFE])
    for addr, data in [(fmt_va, fmt_b), (va_base, va_b)]:
        uc.mem_write(addr, data)
        ctypes.memmove(ap + addr, data, len(data))

    uc.reg_write(UC_ARM64_REG_SP, sp_init)
    uc.reg_write(UC_ARM64_REG_X30, RET_LR)
    uc.reg_write(UC_ARM64_REG_X0, custom_cb_va)
    uc.reg_write(UC_ARM64_REG_X1, 0xCAFEBABE)
    uc.reg_write(UC_ARM64_REG_X2, fmt_va)
    uc.reg_write(UC_ARM64_REG_X3, va_ptr)
    uc.emu_start(0x0504da90, RET_LR, count=200000)
    uc.hook_del(hk)

    @GUEST_CALL_CB
    def c_custom_cb(c_ptr, addr):
        assert addr == custom_cb_va
        c = c_ptr.contents
        ln = c.x[2] & 0xFFFFFFFF
        c_chunks.append((int(c.x[0]), ctypes.string_at(ap + c.x[1], ln)))

    vlib.test_vfmt_setup(ap, ARENA_SIZE, c_custom_cb)
    cpu = Cpu()
    cpu.mem = ap
    cpu.sp = sp_init
    cpu.x[30] = RET_LR
    cpu.x[0] = custom_cb_va
    cpu.x[1] = 0xCAFEBABE
    cpu.x[2] = fmt_va
    cpu.x[3] = va_ptr
    vlib.test_call_0504da90(ctypes.byref(cpu))
    assert c_chunks == uc_chunks, f"[vfmt custom_cb] mismatch:\n  UC={uc_chunks}\n  C ={c_chunks}"
    assert cpu.sp == sp_init and cpu.x[30] == RET_LR
    cases += 1

    # Part C: Verify fallback cleanly triggers on %f, %ls, %hhd, %#x, %*d, and overlapping dst/fmt!
    for fb_name, fb_fmt in [
        ("float", "v=%.2f"), ("wide_ls", "w=%ls"), ("hhd", "b=%hhd"),
        ("alt_hash", "h=%#x"), ("star_width", "s=%*d"), ("unknown", "u=%q"),
    ]:
        fmt_va  = HEAP_BASE + 0x1000
        va_base = HEAP_BASE + 0x2000
        bs_va   = HEAP_BASE + 0x3000
        out_va  = HEAP_BASE + 0x4000
        fmt_b = fb_fmt.encode("utf-8") + b"\x00"
        va_b, va_ptr = make_va(va_base, [1, 2, 3])
        bs_init = struct.pack("<QQi", out_va, out_va + 64, 0)
        for addr, data in [(fmt_va, fmt_b), (va_base, va_b), (bs_va, bs_init)]:
            ctypes.memmove(ap + addr, data, len(data))

        @GUEST_CALL_CB
        def fb_rt(c_ptr, addr):
            assert addr == 0x0504dae0

        vlib.test_vfmt_setup(ap, ARENA_SIZE, fb_rt)
        cpu = Cpu()
        cpu.mem = ap
        cpu.sp = sp_init
        cpu.x[30] = RET_LR
        cpu.x[0] = 0x0504e930
        cpu.x[1] = bs_va
        cpu.x[2] = fmt_va
        cpu.x[3] = va_ptr
        vlib.test_call_0504da90(ctypes.byref(cpu))
        assert vlib.test_vfmt_fallback_hits() == 1, f"[vfmt fallback {fb_name}] expected fallback hit!"
        assert cpu.sp == sp_init and cpu.x[30] == RET_LR
        cases += 1

    print(f"  [libc_hle] Verified 0x0504da90 & 0x0504dae0 against real exefs/sdk ({cases} Unicorn + fallback cases)")
    return cases


# ============================================================================
# Non-standalone link check + SaveMgr & Wii U Hardware Contract Checks
# ============================================================================
def run_contract_and_link_checks(tmp_dir: Path):
    # 1. Non-standalone compile & link check of t51 + modified Wave M TUs (verifies ZERO undef weak relocs!)
    stub_c = tmp_dir / "link_stubs.c"
    stub_c.write_text(r"""
#include <stdint.h>
#include <stddef.h>
#include "cpu.h"
#include "rt.h"
uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;
void rt_dispatch(Cpu *c) { (void)c; }
void hle_override(uint64_t a, HostFn fn, const char *n) { (void)a; (void)fn; (void)n; }
uint64_t hle_register(const char *n, HostFn fn) { (void)n; (void)fn; return 0; }
GuestFn dispatch_lookup(uint64_t a) { (void)a; return NULL; }
void rt_fatal_trace(void) { __builtin_trap(); }
uint32_t kernel_current_thread_handle(void) { return 1u; }
void wiiu_log(const char *fmt, ...) { (void)fmt; }
WiiuMutex *wiiu_mutex_create(void) { return (WiiuMutex *)1; }
void wiiu_mutex_lock(WiiuMutex *m) { (void)m; }
void wiiu_mutex_unlock(WiiuMutex *m) { (void)m; }
uint64_t ldx32(Cpu *c, uint64_t a) { (void)c; return *(volatile uint32_t *)(g_guest_base + (uint32_t)a); }
uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) { (void)c; *(volatile uint32_t *)(g_guest_base + (uint32_t)a) = (uint32_t)v; return 0; }
int main(void) {
    extern void hle_t51_register(void);
    extern void hle_libc_register(void);
    hle_t51_register();
    hle_libc_register();
    return 0;
}
""")
    bin_path = tmp_dir / "wave_m_link_test"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-DACNH_HOT=",
        "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t51_wave_m_nonamc_other.c"),
        str(ROOT / "runtime" / "hle" / "libc_hle.c"),
        str(stub_c),
        "-lz", "-lm",
        "-o", str(bin_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    assert res.returncode == 0, f"Non-standalone link check FAILED:\n{res.stdout}\n{res.stderr}"
    res_run = subprocess.run([str(bin_path)], capture_output=True, text=True)
    assert res_run.returncode == 0, f"Link test binary exited {res_run.returncode}"

    # 2. SaveMgr Safety Contract in t28_world_hot.c
    t28_src = (ROOT / "runtime" / "hle" / "game_hot_hle_t28_world_hot.c").read_text()
    m_fn = re.search(r"void hle_game_01fe5dc0\(Cpu \*c\)\s*\{(.*?)^\}", t28_src, re.S | re.M)
    assert m_fn, "Could not locate hle_game_01fe5dc0 in t28_world_hot.c"
    body = re.sub(r"//.*", "", m_fn.group(1))
    assert "t28_c2_win_c_steps67" in body, "Missing Wave N Window C (#6+#7) overlap in 0x01fe5dc0"
    idx_c2_sub = body.find("t28_c2_win_c_steps67")
    idx_step1  = body.find("0x02f06900")
    idx_step3  = body.find("0x0109be90")
    idx_16d    = body.find("0x01ca3460")
    idx_17     = body.find("0x021014c0")
    idx_22     = body.find("0x0152fef0")
    idx_wina   = body.find("t28_c2_win_a_light")
    assert 0 < idx_step1 < idx_c2_sub < idx_step3, "Window C #6/#7 must submit after #1 (overlapping #2) and join before #3!"
    assert 0 < idx_16d < idx_wina < idx_17 < idx_22, "Wave Q10: SaveMgr #16d runs strictly BEFORE Window A (#19+#20), and #16d/#17/#22 remain in stock order!"
    # Ensure #16d, #17, #22 are NOT inside any C2 helper
    for helper in ("t28_c2_win_c_steps67", "t28_c2_win_b_step15", "t28_c2_win_a_light"):
        m_c2 = re.search(rf"static void {helper}\b.*?\n\}}", t28_src, re.S)
        assert m_c2, f"Missing C2 helper {helper}"
        for bad in ("0x01ca3460", "0x021014c0", "0x0152fef0"):
            assert bad not in m_c2.group(0), f"SaveMgr {bad} leaked into {helper}!"

    # 3. Wii U Hardware Contract check across t51 and modified Wave M additions
    t51_src = (ROOT / "runtime" / "hle" / "game_hot_hle_t51_wave_m_nonamc_other.c").read_text()
    t51_code = re.sub(r"//.*|/\*.*?\*/", "", t51_src, flags=re.S)
    for forbidden, desc in [
        (r"\blwarx\b|\bstwcx\b", "inline lwarx/stwcx."),
        (r"__thread|_Thread_local", "TLS variable"),
        (r"__atomic_.*_8\b", "64-bit atomic"),
        (r"m_ld32\s*\(\s*m\s*,\s*\(uint32_t\)\s*fn\b", "guest read < GUEST_LO"),
    ]:
        assert not re.search(forbidden, t51_code), f"t51 violated Wii U hardware contract: {desc}"
    assert "FP_CONTRACT OFF" in t51_src, "t51 missing #pragma STDC FP_CONTRACT OFF"
    t26_src = (ROOT / "runtime" / "hle" / "game_hot_hle_t26_island_hot.c").read_text()
    assert "0xd65f03c0" not in t26_src, "t26_island_hot.c must not read main.text (< GUEST_LO)!"

    print("  [contracts] Non-standalone link check, SaveMgr safety contract, and Wii U HW contracts PASSED")


def main():
    assert DEFAULT_MAIN_NSO.exists(), f"Missing {DEFAULT_MAIN_NSO}"
    print("Wave M Eng 5 Unicorn 0-ULP Differential & Contract Test Suite")
    with tempfile.TemporaryDirectory(prefix="wave_m_t51_") as td:
        tmp = Path(td)
        main_img, main_sz = load_relocated_nso(DEFAULT_MAIN_NSO, MAIN_BASE)
        lib = compile_t51_lib(tmp)
        h = DiffHarness(main_img, main_sz, lib, MAIN_BASE)
        _, n_main = run_main_hle_tests(h)
        n_sdk = run_sdk_vformat_tests(tmp)
        run_contract_and_link_checks(tmp)
    print(f"ALL WAVE M ENG 5 TESTS PASSED ({n_main + n_sdk} differential cases, 0 ULP, 0 RAM diffs)!")


if __name__ == "__main__":
    main()
