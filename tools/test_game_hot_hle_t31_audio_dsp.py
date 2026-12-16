#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t31_audio_dsp.c (6 registered PCs):

   1. 0x0204f540: Doubutsugo O(N^2) pitch-period autocorrelation / difference search
   2. 0x020713c0: Doubutsugo TD-PSOLA Hann overlap-add synthesis loop
                  (tested both with stubbed 0x0204f540 and end-to-end with real 0x0204f540)
   3. 0x02011170: Doubutsugo decay/release envelope modulator step
   4. 0x020112d0: Doubutsugo decay/release envelope getter (ldr s0, [x0, #0xc])
   5. 0x02013290: Doubutsugo pitch/glissando linear ramp modulator step
   6. 0x02013410: Doubutsugo pitch/glissando linear ramp getter (ldr s0, [x0, #0x18])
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
STACK_SIZE = 0x00040000  # 256 KiB (0x020713c0 allocates 0x100f0 bytes on guest stack)
HEAP_BASE  = 0x06400000
HEAP_SIZE  = 0x00400000
ARENA_SIZE = 0x06900000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

PC_PITCH_AUTOCORR  = 0x0204F540
PC_TDPSOLA_SYNTH   = 0x020713C0
PC_BWAV_GET_SR     = 0x02BF8880
PC_BWAV_GET_TRK    = 0x02BF9680
PC_DECAY_ENV_STEP  = 0x02011170
PC_DECAY_ENV_GET   = 0x020112D0
PC_DECAY_ENV_GET2  = 0x020112C0
PC_PITCH_RAMP_STEP = 0x02013290
PC_PITCH_RAMP_GET  = 0x02013410
PC_PITCH_RAMP_GET2 = 0x02013400
PC_GAUSS_RNG       = 0x0204FB50
PC_IIR_LPF         = 0x0202F9A0
PC_IIR_INIT        = 0x0202F8C0
PC_IIR_CTOR        = 0x0202F880
PC_IIR_DTOR        = 0x0202F8A0
PC_MOD_STEP_EXP2   = 0x0201F4C0
PC_CHUNK_PSOLA     = 0x0201F350
PC_SYNTH_SYLLABLE  = 0x0201EF00
PC_PLT_COSF        = 0x0320E590
PC_PLT_SQRTF       = 0x0320E570
PC_PLT_EXP2F       = 0x0320EC90
PC_PLT_MEMSET      = 0x0320E440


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
#include "game_hot_hle_t31_audio_dsp.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t31_count(void) {
    uint32_t n = 0;
    game_hot_hle_t31_audio_dsp_entries(&n);
    return n;
}

uint32_t test_t31_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t31_audio_dsp_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t31_audio_dsp_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t31_audio_dsp_test.dylib"
    cmd = [
        "cc", "-O3", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t31_audio_dsp.c"),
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
    lib.test_t31_count.restype = ctypes.c_uint32
    lib.test_t31_pc.argtypes = [ctypes.c_uint32]
    lib.test_t31_pc.restype = ctypes.c_uint32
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


def u32(v: int) -> bytes:
    return struct.pack("<I", v & 0xFFFFFFFF)


def i32(v: int) -> bytes:
    return struct.pack("<i", v)


def u64(v: int) -> bytes:
    return struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF)


def i64(v: int) -> bytes:
    return struct.pack("<q", v)


def f32(v: float) -> bytes:
    return struct.pack("<f", v)


def pack_s16(samples: list[int]) -> bytes:
    return struct.pack(f"<{len(samples)}h", *samples)


def make_hann_lut(n: int = 2048) -> bytes:
    vals = [0.5 * (1.0 - math.cos(2.0 * math.pi * i / n)) for i in range(n)]
    return struct.pack(f"<{n}f", *vals)


class StubCtx:
    def __init__(self, get_x, set_x, get_sp, get_lr, rd, wr, log, get_s0_u32=None, set_s0_u32=None, get_s1_u32=None):
        self.get_x = get_x
        self.set_x = set_x
        self.get_sp = get_sp
        self.get_lr = get_lr
        self.rd = rd
        self.wr = wr
        self.log = log
        self.get_s0_u32 = get_s0_u32
        self.set_s0_u32 = set_s0_u32
        self.get_s1_u32 = get_s1_u32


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
        self.mismatches = 0

    def run_both(
        self,
        pc: int,
        x_in: dict[int, int] = None,
        v_in: dict[int, int] = None,
        mem_init: dict[int, bytes] = None,
        check_ranges: list[tuple[int, int]] = None,
        stubs: dict[int, callable] = None,
        dispatch_hle: set[int] = None,
        check_x0: bool = False,
        check_q0: bool = False,
        label: str = "",
        max_insns: int = 5_000_000,
    ):
        x_in = x_in or {}
        v_in = v_in or {}
        mem_init = mem_init or {}
        check_ranges = check_ranges or []
        stubs = stubs or {}
        dispatch_hle = dispatch_hle or set()

        sp_init = STACK_BASE + STACK_SIZE - 0x4000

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
        def uc_get_sp(): return self.mu.reg_read(UC_ARM64_REG_SP)
        def uc_get_lr(): return self.mu.reg_read(UC_ARM64_REG_X30)
        def uc_rd(a, sz): return bytes(self.mu.mem_read(a, sz))
        def uc_wr(a, b): self.mu.mem_write(a, b)
        def uc_get_s0_u32(): return self.mu.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF
        def uc_set_s0_u32(v): self.mu.reg_write(UC_ARM64_REG_Q0, v & 0xFFFFFFFF)
        def uc_get_s1_u32(): return self.mu.reg_read(UC_ARM64_REG_Q1) & 0xFFFFFFFF

        uc_ctx = StubCtx(uc_get_x, uc_set_x, uc_get_sp, uc_get_lr, uc_rd, uc_wr, uc_log, uc_get_s0_u32, uc_set_s0_u32, uc_get_s1_u32)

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

        for r in range(9):
            self.mu.reg_write(UC_XREGS[r], x_in.get(r, 0) & 0xFFFFFFFFFFFFFFFF)
        for r in range(4):
            self.mu.reg_write(UC_QREGS[r], v_in.get(r, 0))
        for reg, val in zip(UC_CALLEE_SAVED, callee_x_sentinels):
            self.mu.reg_write(reg, val)
        for reg, val in zip(UC_V_CALLEE, callee_v_sentinels):
            self.mu.reg_write(reg, val)
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)

        try:
            self.mu.emu_start(pc, RET_LR, timeout=15_000_000, count=max_insns)
        finally:
            for h in hooks:
                self.mu.hook_del(h)
            for s_addr in stubs:
                self.mu.ctl_remove_cache(s_addr, s_addr + 4)

        uc_pc_end = self.mu.reg_read(UC_ARM64_REG_PC)
        assert uc_pc_end == RET_LR, f"0x{pc:08x} ({label}): Unicorn did not reach RET_LR! stopped at 0x{uc_pc_end:08x}"
        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_q0 = self.mu.reg_read(UC_ARM64_REG_Q0)
        uc_sp = self.mu.reg_read(UC_ARM64_REG_SP)
        uc_mem = {a: bytes(self.mu.mem_read(a, sz)) for a, sz in check_ranges}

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
            vv = v_in.get(r, 0)
            struct.pack_into("<QQ", c_cpu.v[r].b, 0, vv & 0xFFFFFFFFFFFFFFFF, (vv >> 64) & 0xFFFFFFFFFFFFFFFF)
        for idx, val in enumerate(callee_x_sentinels):
            c_cpu.x[19 + idx] = val
        for idx, val in enumerate(callee_v_sentinels):
            lo = val & 0xFFFFFFFFFFFFFFFF
            hi = (val >> 64) & 0xFFFFFFFFFFFFFFFF
            struct.pack_into("<QQ", c_cpu.v[8 + idx].b, 0, lo, hi)

        c_log = []

        def _guest_cb(cp, addr):
            if addr in dispatch_hle:
                ok_sub = self.lib.test_invoke(addr, cp)
                assert ok_sub == 1, f"HLE dispatch target 0x{addr:08x} not registered"
                return
            cpu_obj = cp.contents
            def c_get_x(r): return cpu_obj.x[r]
            def c_set_x(r, v): cpu_obj.x[r] = v & 0xFFFFFFFFFFFFFFFF
            def c_get_sp(): return cpu_obj.sp
            def c_get_lr(): return cpu_obj.x[30]
            def c_rd(a, sz): return ctypes.string_at(base_ptr + a, sz)
            def c_wr(a, b): ctypes.memmove(base_ptr + a, b, len(b))
            def c_get_s0_u32(): return struct.unpack_from("<I", bytes(cpu_obj.v[0].b), 0)[0]
            def c_get_s1_u32(): return struct.unpack_from("<I", bytes(cpu_obj.v[1].b), 0)[0]
            def c_set_s0_u32(v):
                for bi in range(16):
                    cpu_obj.v[0].b[bi] = 0
                raw = struct.pack("<I", v & 0xFFFFFFFF)
                for bi in range(4):
                    cpu_obj.v[0].b[bi] = raw[bi]
            ctx = StubCtx(c_get_x, c_set_x, c_get_sp, c_get_lr, c_rd, c_wr, c_log, c_get_s0_u32, c_set_s0_u32, c_get_s1_u32)
            fn = stubs.get(addr)
            if fn is None:
                raise AssertionError(f"[{label}] Unstubbed guest_call to 0x{addr:08x}")
            fn(ctx, addr)

        self._cb_ref = GUEST_CALL_CB(_guest_cb)
        self.lib.test_set_guest_callback(self._cb_ref)

        ok = self.lib.test_invoke(pc, ctypes.byref(c_cpu))
        assert ok == 1, f"PC 0x{pc:08x} not registered in table!"

        c_x0 = c_cpu.x[0]
        c_q0 = int.from_bytes(bytes(c_cpu.v[0].b), "little")
        c_sp = c_cpu.sp
        c_mem = {a: ctypes.string_at(base_ptr + a, sz) for a, sz in check_ranges}

        # ---- 3. Bit-exact assertions ----
        tag = f"0x{pc:08x} ({label})"
        assert uc_sp == sp_init and c_sp == sp_init, f"{tag}: SP mismatch uc=0x{uc_sp:x} c=0x{c_sp:x} init=0x{sp_init:x}"
        for idx, val in enumerate(callee_x_sentinels):
            assert c_cpu.x[19 + idx] == val, f"{tag}: callee-saved x{19 + idx} clobbered"
        for idx, val in enumerate(callee_v_sentinels):
            got = int.from_bytes(bytes(c_cpu.v[8 + idx].b), "little")
            assert got == val, f"{tag}: callee-saved v{8 + idx} clobbered"
        if check_x0 and c_x0 != uc_x0:
            self.mismatches += 1
            raise AssertionError(f"{tag}: x0 mismatch uc=0x{uc_x0:016x} ({uc_x0}) c=0x{c_x0:016x} ({c_x0})")
        if check_q0 and c_q0 != uc_q0:
            self.mismatches += 1
            raise AssertionError(f"{tag}: q0 mismatch uc=0x{uc_q0:032x} c=0x{c_q0:032x}")
        if c_log != uc_log:
            self.mismatches += 1
            raise AssertionError(f"{tag}: call log mismatch!\n  UC ({len(uc_log)}): {uc_log}\n  C  ({len(c_log)}): {c_log}")
        for a, sz in check_ranges:
            if c_mem[a] != uc_mem[a]:
                self.mismatches += 1
                # Find first differing offset for clean diagnostics
                diff_off = next(i for i in range(sz) if c_mem[a][i] != uc_mem[a][i])
                raise AssertionError(
                    f"{tag}: mem[0x{a:08x}:+0x{sz:x}] first diff at +0x{diff_off:x}!\n"
                    f"  UC[+0x{diff_off:x}]: {uc_mem[a][diff_off:diff_off+32].hex()}\n"
                    f"  C [+0x{diff_off:x}]: {c_mem[a][diff_off:diff_off+32].hex()}"
                )
        self.passed += 1


# ============================================================================
# Waveform generators
# ============================================================================
def gen_voiced_wave(n: int, period: float, amp: int, rng: random.Random,
                    harmonics: int = 3, noise: int = 200, phase: float = 0.0) -> list[int]:
    out = []
    for i in range(n):
        v = 0.0
        for h in range(1, harmonics + 1):
            v += (1.0 / h) * math.sin(2.0 * math.pi * h * i / period + phase * h)
        s = int(round(amp * v / 1.5)) + rng.randint(-noise, noise)
        out.append(max(-32768, min(32767, s)))
    return out


# ============================================================================
# Suite 1: 0x0204f540 — Pitch-Period Autocorrelation / Difference Search
# ============================================================================
def test_0204f540(h: Harness) -> int:
    start_passed = h.passed
    self_p = HEAP_BASE + 0x1000
    desc_p = HEAP_BASE + 0x1100
    pcm_p  = HEAP_BASE + 0x2000

    def run_case(label, samples, buf_len, start_idx, min_p, max_p,
                 prev_p=0, stable_cnt=0, null_buf=False):
        ptr = 0 if null_buf else pcm_p
        mem = {
            self_p + 0x08: i32(prev_p) + i32(stable_cnt),
            desc_p: u64(ptr) + i32(buf_len) + i32(start_idx) + i32(min_p) + i32(max_p),
        }
        if samples:
            mem[pcm_p] = pack_s16(samples)
        h.run_both(
            PC_PITCH_AUTOCORR,
            x_in={0: self_p, 1: desc_p},
            mem_init=mem,
            check_ranges=[(self_p, 0x18)],
            check_x0=True,
            label=label,
        )

    # 1. Degenerate / boundary lengths & pointers
    run_case("buf_len=0", [100, -100], 0, 0, 20, 100, prev_p=50, stable_cnt=2)
    run_case("buf_len=-5", [100, -100], -5, 0, 20, 100, prev_p=50, stable_cnt=5)
    run_case("null_buf", [], 200, 0, 20, 100, prev_p=50, stable_cnt=1, null_buf=True)
    run_case("buf_len=1", [500], 1, 0, 1, 10, prev_p=4, stable_cnt=0)
    run_case("cur_pos>=end_pos", [500, -500] * 10, 20, 15, 10, 30, prev_p=12, stable_cnt=3)
    run_case("min_p==max_p", [500, -500] * 40, 80, 0, 20, 20, prev_p=20, stable_cnt=0)
    run_case("win_len=0 (max_p=1)", [0, 500, -500, 500, -500] * 4, 20, 0, 1, 1, prev_p=2, stable_cnt=0)
    run_case("win_len=0 (max_p=0)", [0, 500, -500, 500, -500] * 4, 20, 0, -5, 0, prev_p=2, stable_cnt=0)
    run_case("win_len=1 (odd=1)", [1000, -1000, 500, -500, 1000, -1000] * 10, 60, 0, 1, 3, prev_p=2, stable_cnt=0)
    run_case("win_len=2 (even=2)", [1000, -1000, 500, -500, 1000, -1000] * 10, 60, 0, 1, 4, prev_p=2, stable_cnt=0)
    run_case("win_len=3 (odd=3)", [1000, -1000, 500, -500, 1000, -1000] * 10, 60, 0, 2, 7, prev_p=4, stable_cnt=1)

    # 2. Peak threshold exact boundary (128 rejected vs 129 accepted) + INT16_MIN (-32768)
    w_128 = [128, -128] * 60
    w_129 = [129, -129] * 60
    run_case("peak==128 (below 0x81)", w_128, len(w_128), 0, 4, 40, prev_p=10, stable_cnt=0)
    run_case("peak==129 (exact 0x81)", w_129, len(w_129), 0, 4, 40, prev_p=10, stable_cnt=0)

    w_extreme = [32767, -32768, 32767, -1, 0, 200, -32768, 32767, -10] * 30
    run_case("int16_extremes_-32768_+32767", w_extreme, len(w_extreme), 0, 5, 80, prev_p=9, stable_cnt=2)
    run_case("int16_extremes_stable4", w_extreme, len(w_extreme), 10, 5, 80, prev_p=9, stable_cnt=4)

    # 3. Exact zero sum1 / sum2 (triggers kLargeInv = 10000000.0f)
    period_exact = [int(8000 * math.sin(2 * math.pi * i / 32)) for i in range(32)] * 16
    run_case("exact_periodic_sum1_zero_stab0", period_exact, len(period_exact), 0, 16, 128, prev_p=32, stable_cnt=0)
    run_case("exact_periodic_sum1_zero_stab3", period_exact, len(period_exact), 0, 16, 128, prev_p=32, stable_cnt=3)
    run_case("exact_periodic_sum1_zero_stab5", period_exact, len(period_exact), 0, 16, 128, prev_p=32, stable_cnt=5)

    # Half-lag sum2 == 0 while full-lag sum1 > 0 -> negative score (inv_sum1 - inv_sum2 < 0)!
    half_exact = ([2000, -2000] * 10 + [2000, -2000] * 10 + [2500, -2500] * 10) * 6
    run_case("negative_score_all_cands", half_exact, len(half_exact), 0, 18, 90, prev_p=20, stable_cnt=1)

    # 4. All zeros / constant positive / constant negative (0 candidates)
    run_case("all_zeros", [0] * 200, 200, 0, 20, 120, prev_p=40, stable_cnt=4)
    run_case("const_pos", [5000] * 200, 200, 0, 20, 120, prev_p=40, stable_cnt=4)
    run_case("const_neg", [-5000] * 200, 200, 0, 20, 120, prev_p=40, stable_cnt=4)

    # 5. Candidate cap == 8 saturation + out-of-bounds clamping (start_idx near end / negative)
    fast_zc = [1000, -1000] * 100
    run_case("cand_cap_8_stab0", fast_zc, len(fast_zc), 0, 4, 150, prev_p=10, stable_cnt=0)
    run_case("cand_cap_8_stab3", fast_zc, len(fast_zc), 0, 4, 150, prev_p=10, stable_cnt=3)
    run_case("cand_cap_8_stab6", fast_zc, len(fast_zc), 0, 4, 150, prev_p=10, stable_cnt=6)
    run_case("oob_near_end", fast_zc, len(fast_zc), 150, 4, 100, prev_p=10, stable_cnt=1)
    run_case("negative_start_idx", fast_zc, len(fast_zc), -6, 10, 60, prev_p=20, stable_cnt=1)

    # 6. Stability delta boundary: abs(result - old_prev) in {24, 25, 26}
    rng = random.Random(20261204)
    w_stab = gen_voiced_wave(600, 60.0, 12000, rng, harmonics=3, noise=150)
    for delta in (-26, -25, -24, 0, 24, 25, 26):
        run_case(f"stab_delta_{delta}", w_stab, len(w_stab), 30, 30, 180,
                 prev_p=60 + delta, stable_cnt=3)
        run_case(f"stab4_delta_{delta}", w_stab, len(w_stab), 30, 30, 180,
                 prev_p=60 + delta, stable_cnt=4)

    # 7. 60 randomized realistic 24kHz / 48kHz Doubutsugo waveforms across pitch & stability ranges
    for idx in range(60):
        sr = rng.choice([24000, 32000, 48000])
        min_freq = rng.choice([80, 100, 120, 150])
        max_freq = rng.choice([400, 500, 600, 800])
        min_p = sr // max_freq
        max_p = sr // min_freq
        true_p = rng.uniform(min_p * 1.05, max_p * 0.95)
        n = rng.randint(max_p + 64, max_p * 3 + 128)
        start_idx = rng.randint(0, max(0, n - max_p - 16))
        amp = rng.choice([200, 1500, 8000, 20000, 31000])
        noise = rng.choice([0, 50, 400, 2000])
        wave = gen_voiced_wave(n, true_p, amp, rng,
                               harmonics=rng.randint(1, 5),
                               noise=noise,
                               phase=rng.uniform(0, 6.28))
        prev_p = rng.randint(min_p, max_p)
        stab = rng.choice([0, 1, 2, 3, 4, 5, 8])
        run_case(f"rand_{idx:02d}_sr{sr}_p{int(true_p)}_s{stab}",
                 wave, n, start_idx, min_p, max_p, prev_p=prev_p, stable_cnt=stab)

    return h.passed - start_passed


# ============================================================================
# Suite 2: 0x020713c0 — Doubutsugo TD-PSOLA Hann Overlap-Add Synthesis
# ============================================================================
def test_020713c0(h: Harness) -> int:
    start_passed = h.passed
    self_p     = HEAP_BASE + 0x1000   # +0x08 pitch_det, +0x18 phase_accum, +0x1c float[2048] Hann LUT (8220 B)
    out_info_p = HEAP_BASE + 0x4000   # 0x40 bytes
    params_p   = HEAP_BASE + 0x4100   # 0x80 bytes
    reader_p   = HEAP_BASE + 0x4200   # [reader+0] -> bwav_hdr
    bwav_hdr_p = HEAP_BASE + 0x4300   # +0x18 in_len, +0x40 pcm_off
    out_desc_p = HEAP_BASE + 0x4400   # +0x00 total_len, +0x08 out_base
    in_pcm_p   = HEAP_BASE + 0x10000  # input PCM
    out_buf_p  = HEAP_BASE + 0x40000  # output PCM (primary + overflow)

    hann_bytes = make_hann_lut(2048)

    def run_synth_case(
        label: str,
        in_samples: list[int],
        in_len_hdr: int,
        sample_rate: int,
        ch_count: int,
        stride_mul: int,
        in_pos: int,
        max_freq: int,
        min_freq: int,
        pitch_scale: float,
        tempo_scale: float,
        gain: float,
        out_total_len: int,
        out_off: int,
        out_pos: int,
        max_out_frames: int,
        zero_watermark: int,
        phase_accum_init: int = 0,
        prev_period_init: int = 0,
        stable_cnt_init: int = 0,
        pre_out_fill: bytes = None,
        stub_pitch_fn=None,
    ):
        pcm_off = in_pcm_p - bwav_hdr_p
        # Build input PCM (pad extra tail to match in_len<<1 reads in 0x0204f540)
        in_bytes = pack_s16(in_samples) if in_samples else b"\x00\x00"
        out_alloc_len = max(64, out_total_len + 64)
        out_init = pre_out_fill if pre_out_fill is not None else (b"\x5A\xA5" * out_alloc_len)

        self_init = bytearray(0x2020)
        struct.pack_into("<iii", self_init, 0x10, prev_period_init, stable_cnt_init, phase_accum_init)
        self_init[0x1C:0x1C + len(hann_bytes)] = hann_bytes

        params_init = bytearray(0x60)
        struct.pack_into("<i", params_init, 0x00, ch_count)
        struct.pack_into("<Q", params_init, 0x08, stride_mul & 0xFFFFFFFFFFFFFFFF)
        struct.pack_into("<i", params_init, 0x10, in_pos)
        struct.pack_into("<I", params_init, 0x18, max_freq)
        struct.pack_into("<I", params_init, 0x1C, min_freq)
        struct.pack_into("<f", params_init, 0x20, pitch_scale)
        struct.pack_into("<f", params_init, 0x24, tempo_scale)
        struct.pack_into("<f", params_init, 0x28, gain)
        struct.pack_into("<Q", params_init, 0x30, reader_p)
        struct.pack_into("<i", params_init, 0x38, out_off)
        struct.pack_into("<Q", params_init, 0x40, out_desc_p)
        struct.pack_into("<i", params_init, 0x48, out_pos)
        struct.pack_into("<i", params_init, 0x50, max_out_frames)
        struct.pack_into("<q", params_init, 0x58, zero_watermark)

        bwav_hdr_init = bytearray(0x50)
        struct.pack_into("<i", bwav_hdr_init, 0x18, in_len_hdr)
        struct.pack_into("<I", bwav_hdr_init, 0x40, pcm_off)

        mem = {
            self_p: bytes(self_init),
            out_info_p: b"\xCC" * 0x40,
            params_p: bytes(params_init),
            reader_p: u64(bwav_hdr_p),
            bwav_hdr_p: bytes(bwav_hdr_init),
            out_desc_p: i32(out_total_len) + u32(0) + u64(out_buf_p),
            in_pcm_p: in_bytes,
            out_buf_p: out_init,
        }

        def st_bwav_sr(ctx, addr):
            ctx.log.append(("bwav_sr", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            ctx.set_x(0, sample_rate)

        stubs = {PC_BWAV_GET_SR: st_bwav_sr}
        dispatch_hle = set()
        if stub_pitch_fn is not None:
            stubs[PC_PITCH_AUTOCORR] = stub_pitch_fn
        else:
            # End-to-end: Unicorn runs real ARM64 0x0204f540, C runs hle_game_0204f540!
            dispatch_hle.add(PC_PITCH_AUTOCORR)

        h.run_both(
            PC_TDPSOLA_SYNTH,
            x_in={0: self_p, 1: out_info_p, 2: params_p},
            mem_init=mem,
            check_ranges=[
                (self_p, 0x20),
                (out_info_p, 0x30),
                (out_buf_p, len(out_init)),
            ],
            stubs=stubs,
            dispatch_hle=dispatch_hle,
            check_x0=False,
            label=label,
            max_insns=15_000_000,
        )

    rng = random.Random(31020713)

    # 1. Edge cases with stubbed pitch detector (isolated 0x020713c0 logic coverage)
    def fixed_pitch(val):
        def _st(ctx, addr):
            d = ctx.rd(ctx.get_x(1), 24)
            buf_ptr, blen, spos, min_p, max_p = struct.unpack("<Qiiii", d)
            ctx.log.append(("pitch", ctx.get_x(0), buf_ptr, blen, spos, min_p, max_p))
            ctx.set_x(0, val)
        return _st

    wave_small = gen_voiced_wave(800, 48.0, 16000, rng)

    # Zero-iteration cases
    run_synth_case("in_len=0", [0] * 16, 0, 24000, 1, 2, 0, 500, 100, 1.0, 1.0, 1.0,
                   256, 0, 0, 256, -1, stub_pitch_fn=fixed_pitch(48))
    run_synth_case("rem_in_lt_min_rem", wave_small, 200, 24000, 1, 2, 50, 500, 100, 1.0, 1.0, 1.0,
                   256, 0, 0, 256, -1, stub_pitch_fn=fixed_pitch(48))
    run_synth_case("prim_len=0_out_off_neg", wave_small, 400, 24000, 1, 2, 0, 500, 200, 1.0, 1.0, 1.0,
                   256, -10, 0, 128, -1, stub_pitch_fn=fixed_pitch(48))
    run_synth_case("prim_len=0_out_off_ge_total", wave_small, 400, 24000, 1, 2, 0, 500, 200, 1.0, 1.0, 1.0,
                   256, 256, 0, 128, -1, stub_pitch_fn=fixed_pitch(48))
    run_synth_case("ch_count=0", wave_small, 400, 24000, 0, 2, 0, 500, 200, 1.0, 1.0, 1.0,
                   256, 0, 0, 128, -1, stub_pitch_fn=fixed_pitch(48))
    run_synth_case("ch_count=3_general_path", wave_small, 500, 24000, 3, 6, 0, 500, 200, 1.0, 1.0, 1.0,
                   900, 0, 0, 600, -1, stub_pitch_fn=fixed_pitch(48))

    # Mono & Stereo fast paths with watermark boundaries (fresh, partial-even, partial-odd, fully-overlapped)
    for ch in (1, 2):
        for wm in (-1, 0, 15, 16, 47, 48, 5000):
            run_synth_case(
                f"fast_ch{ch}_wm{wm}",
                wave_small, 600, 24000, ch, 2 * ch, 0, 500, 200,
                1.15, 0.9, 1.0, 2048, 0, 0, 1600, wm,
                stub_pitch_fn=fixed_pitch(48),
            )

    # Primary -> overflow transition WITH overflow buffer (ovf_ptr != 0) and WITHOUT (ovf_ptr == 0)
    run_synth_case("prim_to_ovf_present_ch1", wave_small, 700, 24000, 1, 2, 0, 500, 200,
                   1.0, 1.0, 1.0, 300, 16, 0, 180, -1, stub_pitch_fn=fixed_pitch(60))
    run_synth_case("prim_to_ovf_present_ch2", wave_small, 700, 24000, 2, 4, 0, 500, 200,
                   0.9, 1.1, 1.0, 320, 8, 0, 180, 17, stub_pitch_fn=fixed_pitch(55))
    run_synth_case("prim_to_ovf_absent_ch1", wave_small, 700, 24000, 1, 2, 0, 500, 200,
                   1.0, 1.0, 1.0, 180, 0, 0, 180, -1, stub_pitch_fn=fixed_pitch(60))
    run_synth_case("prim_to_ovf_absent_ch2", wave_small, 700, 24000, 2, 4, 0, 500, 200,
                   1.0, 1.0, 1.0, 180, 0, 0, 180, 11, stub_pitch_fn=fixed_pitch(60))
    run_synth_case("ovf_clamp_overflow", wave_small, 700, 24000, 2, 4, 0, 500, 200,
                   0.7, 1.0, 1.0, 160, 0, 60, 120, 5, stub_pitch_fn=fixed_pitch(70))
    run_synth_case("neg_out_pos_clamp", wave_small, 600, 24000, 2, 4, 0, 500, 200,
                   1.0, 1.0, 1.0, 400, 0, -6, 300, -10, stub_pitch_fn=fixed_pitch(48))

    # Saturation / clipping (+32767 and -32768) + early break on src_idx >= in_len + last sample exact
    run_synth_case("clip_high_gain", wave_small, 600, 24000, 2, 4, 0, 500, 200,
                   1.0, 1.0, 5.0, 1200, 0, 0, 1000, -1, stub_pitch_fn=fixed_pitch(50))
    run_synth_case("early_break_high_pitch", wave_small, 500, 24000, 1, 2, 200, 500, 200,
                   8.5, 1.0, 1.0, 1000, 0, 0, 800, -1, stub_pitch_fn=fixed_pitch(90))
    run_synth_case("grain_len_neg_branch", wave_small, 600, 24000, 1, 2, 0, 500, 200,
                   -2.0, 1.0, 1.0, 400, 0, 0, 200, -1, phase_accum_init=50,
                   stub_pitch_fn=fixed_pitch(48))

    # 2. Full END-TO-END tests (real ARM64 0x020713c0 -> 0x0204f540 vs HLE 0x020713c0 -> 0x0204f540)
    # Realistic 24kHz & 48kHz Doubutsugo syllable sizes across randomized waveforms, pitches, tempos!
    e2e_configs = [
        # (label, sr, in_len, true_p, ch, pitch_scale, tempo_scale, gain, prim_len, ovf_extra, out_off, wm, phase)
        ("e2e_24k_mono_nom",      24000, 1200, 64.0,  1, 1.00, 1.00, 1.0, 1400, 256, 0,  -1, 0),
        ("e2e_24k_stereo_nom",    24000, 1200, 72.0,  2, 1.25, 0.85, 0.9, 2600, 512, 16, -1, 0),
        ("e2e_24k_stereo_hi",     24000, 1600, 52.0,  2, 1.60, 1.20, 1.4, 2400, 400, 8,  33, 25),
        ("e2e_24k_mono_lo",       24000, 1500, 110.0, 1, 0.70, 0.75, 1.8, 1800, 300, 0,  12, 10),
        ("e2e_48k_stereo_syll",   48000, 2400, 140.0, 2, 1.35, 1.10, 1.1, 3600, 600, 32, -1, 0),
        ("e2e_48k_mono_syll",     48000, 2200, 165.0, 1, 0.85, 1.30, 0.8, 1600, 400, 0,  45, 50),
        ("e2e_48k_no_ovf",        48000, 1800, 120.0, 2, 1.10, 1.00, 1.2, 2000, 0,   0,  -1, 0),
        ("e2e_24k_clip_ovf",      24000, 1400, 80.0,  2, 0.80, 0.80, 3.5, 1200, 400, 4,  99, 15),
    ]
    for cfg in e2e_configs:
        lbl, sr, in_len, true_p, ch, ps, ts, gn, prim_len, ovf_extra, out_off, wm, ph = cfg
        # Generate buffer of size in_len * 2 so 0x0204f540's in_len<<1 window is deterministic
        wave = gen_voiced_wave(in_len * 2, true_p, 18000, rng, harmonics=4, noise=250)
        total_out = out_off + prim_len + ovf_extra
        run_synth_case(
            lbl, wave, in_len, sr, ch, 2 * ch, 0, 500, 120,
            ps, ts, gn, total_out, out_off, 0, prim_len, wm,
            phase_accum_init=ph, prev_period_init=int(true_p), stable_cnt_init=2,
            stub_pitch_fn=None,
        )

    # 15 more randomized end-to-end tests
    for idx in range(15):
        sr = rng.choice([24000, 32000, 48000])
        min_f = rng.choice([120, 150, 180])
        max_f = rng.choice([450, 550, 700])
        min_p = sr // max_f
        max_p = sr // min_f
        true_p = rng.uniform(min_p * 1.1, max_p * 0.9)
        in_len = rng.randint(max_p * 2 + 128, max_p * 4 + 256)
        ch = rng.choice([1, 2, 2, 3])
        ps = round(rng.uniform(0.65, 1.75), 3)
        ts = round(rng.uniform(0.65, 1.55), 3)
        gn = round(rng.uniform(0.5, 2.8), 3)
        out_off = rng.choice([0, 4, 16])
        prim_len = rng.randint(400, 2200)
        ovf_extra = rng.choice([0, 128, 512])
        wm = rng.choice([-1, 0, 17, 64, 500])
        in_pos = rng.randint(0, 64)
        out_pos = rng.choice([0, 0, 4, -2])
        wave = gen_voiced_wave(in_len * 2, true_p, rng.choice([4000, 14000, 26000]), rng,
                               harmonics=rng.randint(1, 4), noise=rng.choice([0, 100, 800]))
        run_synth_case(
            f"e2e_rand_{idx:02d}_sr{sr}_ch{ch}",
            wave, in_len, sr, ch, 2 * ch, in_pos, max_f, min_f,
            ps, ts, gn, out_off + prim_len + ovf_extra, out_off, out_pos, prim_len, wm,
            phase_accum_init=rng.choice([0, 10, 40]),
            prev_period_init=rng.randint(min_p, max_p),
            stable_cnt_init=rng.choice([0, 1, 3, 5]),
            stub_pitch_fn=None,
        )

    return h.passed - start_passed


# ============================================================================
# 3. Differential Tests for 0x02011170 / 0x020112d0 / 0x02013290 / 0x02013410
# ============================================================================
def test_voice_dsp_modulators(h: Harness) -> tuple[int, int, int, int]:
    rng = random.Random(0x2011170)
    self_va = HEAP_BASE + 0x1000
    arg_va  = HEAP_BASE + 0x2000

    special_f32_bits = [
        0x00000000, 0x80000000, 0x3F800000, 0xBF800000,
        0x3EAAAAAB, 0x41200000, 0xC2C80000, 0x00000001,
        0x7F7FFFFF, 0xFF7FFFFF, 0x3DCCCCCD, 0x437F0000,
    ]

    # --- 3a. 0x02011170 (decay/release envelope modulator step)
    p0 = h.passed
    def mk_rng_stub(ret_seq: list[int]):
        idx = [0]
        def _stub(ctx: StubCtx, _sa: int):
            i = idx[0]
            idx[0] += 1
            ctx.log.append(("rng", ctx.get_x(0), ctx.get_s0_u32()))
            ctx.set_s0_u32(ret_seq[i % len(ret_seq)])
        return _stub

    # Deterministic edge matrix: active={0,1}, trigger={0,1}, cnt in {-1,0,1,2,3}, w14/w2c in {-3,0,1,2,5,32}
    edge_cases_1170 = [
        # (active, trigger, cnt38, w10, w14, w28, w2c)
        (0, 0, -1, 10, 5, 10, 5),
        (0, 0,  0, 10, 5, 10, 5),
        (0, 0,  1, 10, 5, 10, 5),
        (0, 0,  2, 10, 5, 10, 5),
        (0, 0,  3, 10, 5, 10, 5),
        (1, 0,  2, 16, -3, 16, -2),
        (1, 0,  2, 16,  0, 16,  0),
        (1, 0,  2, 16,  1, 16,  1),
        (1, 0,  2, 16,  2, 16,  2),
        (1, 0,  2, 16,  1, 16,  4),
        (1, 0,  2, 16,  4, 16,  1),
        (1, 0,  2, 16,  0, 16,  3),
        (1, 0,  2, 16,  3, 16,  0),
        (1, 1,  2, -2,  9, -1,  9),
        (1, 1,  2,  0,  9,  0,  9),
        (1, 1,  2,  1,  9,  1,  9),
        (1, 1,  2,  2,  9,  1,  9),
        (1, 1,  2,  1,  9,  2,  9),
        (1, 1,  2, 12,  0,  8,  0),
    ]
    for ci, (act, trig, cnt38, w10, w14, w28, w2c) in enumerate(edge_cases_1170):
        buf = bytearray(rng.getrandbits(8) for _ in range(0x80))
        struct.pack_into("<I", buf, 0x08, rng.choice(special_f32_bits))
        struct.pack_into("<I", buf, 0x0C, rng.choice(special_f32_bits))
        struct.pack_into("<i", buf, 0x10, w10)
        struct.pack_into("<i", buf, 0x14, w14)
        struct.pack_into("<I", buf, 0x1C, rng.choice(special_f32_bits))
        struct.pack_into("<I", buf, 0x20, rng.choice(special_f32_bits))
        struct.pack_into("<I", buf, 0x24, rng.choice(special_f32_bits))
        struct.pack_into("<i", buf, 0x28, w28)
        struct.pack_into("<i", buf, 0x2C, w2c)
        struct.pack_into("<I", buf, 0x34, rng.choice(special_f32_bits))
        struct.pack_into("<i", buf, 0x38, cnt38)
        arg = bytes([act, trig, 0, 0, 0, 0, 0, 0])
        ret_seq = [rng.choice(special_f32_bits), rng.choice(special_f32_bits)]
        # Need fresh stub closures for UC and C, so construct statelessly via ctx.log len
        def _rng_stub(ctx: StubCtx, _sa: int, seq=ret_seq):
            i = len(ctx.log)
            ctx.log.append(("rng", ctx.get_x(0), ctx.get_s0_u32()))
            ctx.set_s0_u32(seq[i % len(seq)])
        h.run_both(
            PC_DECAY_ENV_STEP,
            x_in={0: self_va, 1: arg_va},
            mem_init={self_va: bytes(buf), arg_va: arg},
            check_ranges=[(self_va, 0x80)],
            stubs={PC_GAUSS_RNG: _rng_stub},
            label=f"1170_edge_{ci}",
        )

    for ci in range(40):
        buf = bytearray(rng.getrandbits(8) for _ in range(0x80))
        for off in (0x08, 0x0C, 0x1C, 0x20, 0x24, 0x34):
            struct.pack_into("<f", buf, off, rng.uniform(-100.0, 100.0))
        struct.pack_into("<i", buf, 0x10, rng.choice([-3, 0, 1, 2, 4, 15, 64]))
        struct.pack_into("<i", buf, 0x14, rng.choice([-2, 0, 1, 2, 3, 10, 48]))
        struct.pack_into("<i", buf, 0x28, rng.choice([-3, 0, 1, 2, 5, 24, 96]))
        struct.pack_into("<i", buf, 0x2C, rng.choice([-2, 0, 1, 2, 4, 12, 60]))
        struct.pack_into("<i", buf, 0x38, rng.choice([-1, 0, 1, 2, 3, 7]))
        arg = bytes([rng.choice([0, 1, 1, 1]), rng.choice([0, 0, 1]), 0, 0, 0, 0, 0, 0])
        ret_seq = [
            struct.unpack("<I", struct.pack("<f", rng.uniform(-50.0, 50.0)))[0],
            struct.unpack("<I", struct.pack("<f", rng.uniform(-50.0, 50.0)))[0],
        ]
        def _rng_stub_r(ctx: StubCtx, _sa: int, seq=ret_seq):
            i = len(ctx.log)
            ctx.log.append(("rng", ctx.get_x(0), ctx.get_s0_u32()))
            ctx.set_s0_u32(seq[i % len(seq)])
        h.run_both(
            PC_DECAY_ENV_STEP,
            x_in={0: self_va, 1: arg_va},
            mem_init={self_va: bytes(buf), arg_va: arg},
            check_ranges=[(self_va, 0x80)],
            stubs={PC_GAUSS_RNG: _rng_stub_r},
            label=f"1170_rand_{ci}",
        )
    n_1170 = h.passed - p0

    # --- 3b. 0x020112d0 (decay/release envelope getter)
    p1 = h.passed
    for ci, bits in enumerate(special_f32_bits + [0x7FC00001, 0x7F800000, 0xFF800000, 0xDEADBEEF]):
        buf = bytearray(0x20)
        struct.pack_into("<I", buf, 0x0C, bits)
        h.run_both(
            PC_DECAY_ENV_GET,
            x_in={0: self_va},
            mem_init={self_va: bytes(buf)},
            check_ranges=[(self_va, 0x20)],
            check_q0=True,
            label=f"12d0_{ci}",
        )
    n_12d0 = h.passed - p1

    # --- 3c. 0x02013290 (pitch/glissando linear ramp step)
    p2 = h.passed
    edge_cases_3290 = [
        # (active, trig, flags8, cnt34, step24, dur28, arg_dur)
        (0, 0, 0x03, -1, 2, 10, 8),
        (0, 0, 0x03,  0, 2, 10, 8),
        (0, 0, 0x03,  1, 2, 10, 8),
        (0, 0, 0x03,  2, 2, 10, 8),
        (0, 0, 0xFF,  5, 2, 10, 8),
        (1, 0, 0x00,  2, 0, 10, 8),
        (1, 0, 0x00,  2, 5, 10, 8),
        (1, 0, 0x00,  2, 9, 10, 8),
        (1, 0, 0x00,  2, 10, 10, 8),
        (1, 0, 0x00,  2, 15, 10, 8),
        (1, 0, 0x00,  2, -3, 10, 8),
        (1, 0, 0x00,  2,  0,  0, 8),
        (1, 1, 0x00,  2, 5, 10, 12),
        (1, 1, 0x00,  2, 5, 10,  0),
        (1, 1, 0x00,  2, 5, 10,  1),
        (1, 1, 0x01,  2, 4, 10, 12),  # flag bit0 already set -> skip trigger
        (1, 1, 0xFE,  2, 4, 10, 12),  # flag bit0 clear -> trigger & preserve upper bits
    ]
    for ci, (act, trig, flg8, cnt34, step24, dur28, arg_dur) in enumerate(edge_cases_3290):
        buf = bytearray(rng.getrandbits(8) for _ in range(0x60))
        buf[0x08] = flg8
        struct.pack_into("<I", buf, 0x0C, rng.choice(special_f32_bits))
        struct.pack_into("<I", buf, 0x14, rng.choice(special_f32_bits))
        struct.pack_into("<I", buf, 0x18, rng.choice(special_f32_bits))
        struct.pack_into("<I", buf, 0x1C, rng.choice(special_f32_bits))
        struct.pack_into("<i", buf, 0x20, rng.randint(1, 30))
        struct.pack_into("<i", buf, 0x24, step24)
        struct.pack_into("<i", buf, 0x28, dur28)
        struct.pack_into("<i", buf, 0x2C, rng.randint(-5, 50))
        struct.pack_into("<I", buf, 0x30, rng.choice(special_f32_bits))
        struct.pack_into("<i", buf, 0x34, cnt34)
        arg = struct.pack("<BBHi", act, trig, 0, arg_dur)
        ret_bits = rng.choice(special_f32_bits)
        def _rng_stub32(ctx: StubCtx, _sa: int, rb=ret_bits):
            ctx.log.append(("rng", ctx.get_x(0), ctx.get_s0_u32()))
            ctx.set_s0_u32(rb)
        h.run_both(
            PC_PITCH_RAMP_STEP,
            x_in={0: self_va, 1: arg_va},
            mem_init={self_va: bytes(buf), arg_va: arg},
            check_ranges=[(self_va, 0x60)],
            stubs={PC_GAUSS_RNG: _rng_stub32},
            label=f"3290_edge_{ci}",
        )

    for ci in range(40):
        buf = bytearray(rng.getrandbits(8) for _ in range(0x60))
        buf[0x08] = rng.choice([0, 1, 2, 3, 0x80, 0x81])
        for off in (0x0C, 0x14, 0x18, 0x1C, 0x30):
            struct.pack_into("<f", buf, off, rng.uniform(-200.0, 200.0))
        struct.pack_into("<i", buf, 0x20, rng.choice([0, 1, 5, 20, 64]))
        struct.pack_into("<i", buf, 0x24, rng.choice([-2, 0, 1, 3, 8, 16, 30]))
        struct.pack_into("<i", buf, 0x28, rng.choice([-1, 0, 1, 4, 12, 24]))
        struct.pack_into("<i", buf, 0x2C, rng.randint(0, 100))
        struct.pack_into("<i", buf, 0x34, rng.choice([-1, 0, 1, 2, 3]))
        arg = struct.pack("<BBHi", rng.choice([0, 1, 1, 1]), rng.choice([0, 1]), 0, rng.choice([0, 1, 8, 32]))
        ret_bits = struct.unpack("<I", struct.pack("<f", rng.uniform(-50.0, 50.0)))[0]
        def _rng_stub32_r(ctx: StubCtx, _sa: int, rb=ret_bits):
            ctx.log.append(("rng", ctx.get_x(0), ctx.get_s0_u32()))
            ctx.set_s0_u32(rb)
        h.run_both(
            PC_PITCH_RAMP_STEP,
            x_in={0: self_va, 1: arg_va},
            mem_init={self_va: bytes(buf), arg_va: arg},
            check_ranges=[(self_va, 0x60)],
            stubs={PC_GAUSS_RNG: _rng_stub32_r},
            label=f"3290_rand_{ci}",
        )
    n_3290 = h.passed - p2

    # --- 3d. 0x02013410 (pitch/glissando linear ramp getter)
    p3 = h.passed
    for ci, bits in enumerate(special_f32_bits + [0x7FC00001, 0x7F800000, 0xFF800000, 0xCAFEBABE]):
        buf = bytearray(0x20)
        struct.pack_into("<I", buf, 0x18, bits)
        h.run_both(
            PC_PITCH_RAMP_GET,
            x_in={0: self_va},
            mem_init={self_va: bytes(buf)},
            check_ranges=[(self_va, 0x20)],
            check_q0=True,
            label=f"3410_{ci}",
        )
    n_3410 = h.passed - p3

    return n_1170, n_12d0, n_3290, n_3410


def _stub_cosf(ctx: StubCtx, _sa: int):
    x = struct.unpack("<f", struct.pack("<I", ctx.get_s0_u32()))[0]
    ctx.log.append(("cosf", ctx.get_s0_u32()))
    y = math.cos(x) if math.isfinite(x) else float("nan")
    ctx.set_s0_u32(struct.unpack("<I", struct.pack("<f", y))[0])


def _stub_sqrtf(ctx: StubCtx, _sa: int):
    x = struct.unpack("<f", struct.pack("<I", ctx.get_s0_u32()))[0]
    ctx.log.append(("sqrtf", ctx.get_s0_u32()))
    y = math.sqrt(x) if (math.isfinite(x) and x >= 0.0) else float("nan")
    ctx.set_s0_u32(struct.unpack("<I", struct.pack("<f", y))[0])


def _stub_exp2f(ctx: StubCtx, _sa: int):
    x = struct.unpack("<f", struct.pack("<I", ctx.get_s0_u32()))[0]
    ctx.log.append(("exp2f", ctx.get_s0_u32()))
    if math.isnan(x):
        y = float("nan")
    elif x > 128.0:
        y = float("inf")
    elif x < -150.0:
        y = 0.0
    else:
        y = math.ldexp(1.0, int(math.floor(x))) * (2.0 ** (x - math.floor(x)))
    try:
        bits = struct.unpack("<I", struct.pack("<f", y))[0]
    except OverflowError:
        bits = 0x7F800000
    ctx.set_s0_u32(bits)


def _stub_memset(ctx: StubCtx, _sa: int):
    dst = ctx.get_x(0)
    val = ctx.get_x(1) & 0xFF
    n = ctx.get_x(2)
    ctx.log.append(("memset", dst, val, n))
    ctx.wr(dst, bytes([val]) * n)
    ctx.set_x(0, dst)


def test_0202f9a0(h: Harness) -> int:
    """0x0202f9a0: Doubutsugo 1-pole IIR low-pass filter (0-ULP non-FMA)."""
    rng = random.Random(0x0202F9A0)
    p0 = h.passed
    self_va  = HEAP_BASE + 0x1000
    param_va = HEAP_BASE + 0x1100
    desc_va  = HEAP_BASE + 0x1200
    buf_va   = HEAP_BASE + 0x2000

    # 1. Edge cases: empty, len < idx, mono, stereo, 3-ch, non-zero start_idx, FMA-sensitive, saturation/NaN/Inf
    edge_cases = [
        ("empty_eq",       2, 16, 16, 0.25, 0.75, 0.0,    [1000] * 16),
        ("empty_gt",       2, 20, 16, 0.25, 0.75, 0.0,    [1000] * 24),
        ("mono_basic",     1,  0, 32, 0.3123456, 0.6876544, -123.5, [((i * 1973) % 65536) - 32768 for i in range(32)]),
        ("stereo_basic",   2,  0, 64, 0.4189231, 0.5810769,  456.25, [((i * 4111) % 65536) - 32768 for i in range(64)]),
        ("stereo_off",     2,  6, 40, -0.35, -0.65, 100.0, [((i * 3571) % 65536) - 32768 for i in range(40)]),
        ("ch3_general",    3,  0, 30, 0.5, 0.5, -10.0,     [((i * 2311) % 65536) - 32768 for i in range(30)]),
        ("ch4_general",    4,  4, 28, 0.2, 0.8,  55.5,     [((i * 1237) % 65536) - 32768 for i in range(28)]),
        ("extremes",       2,  0, 16, 1.0, 0.9999, 32767.0, [-32768, 32767, 32767, -32768] * 4),
        ("overflow_wrap",  2,  0, 12, 100000.0, 10.0, 1e9, [32767, 0, -32768, 0, 32767, 0, -32768, 0, 1, 0, -1, 0]),
        ("nan_state",      2,  0,  8, 0.5, 0.5, float("nan"), [100, 100, -200, -200, 300, 300, -400, -400]),
        ("inf_state",      1,  0,  8, 0.5, 0.5, float("inf"), [100, -200, 300, -400, 500, -600, 700, -800]),
        ("ninf_state",     1,  0,  8, 0.5, 0.5, float("-inf"), [100, -200, 300, -400, 500, -600, 700, -800]),
        # Specifically FMA-sensitive coefficients where fmul+fmul+fadd != fma(a, smp, b*st)
        ("non_fma_trap",   2,  0, 48, struct.unpack("<f", u32(0x3EAAAAAA))[0],
                           struct.unpack("<f", u32(0x3F2AAAAA))[0],
                           struct.unpack("<f", u32(0x453B8001))[0],
                           [32767 if (i & 2) == 0 else -32767 for i in range(48)]),
    ]
    for name, ch, start_idx, length, a, b, st, samples in edge_cases:
        self_mem = u64(0) + f32(a) + f32(b) + f32(st)
        param_mem = i32(ch) + u32(0) + u32(start_idx) + u32(0) + u64(desc_va)
        desc_mem = u32(length) + u32(0) + u64(buf_va)
        buf_mem = pack_s16(samples)
        h.run_both(
            PC_IIR_LPF,
            x_in={0: self_va, 1: param_va},
            mem_init={self_va: self_mem, param_va: param_mem, desc_va: desc_mem, buf_va: buf_mem},
            check_ranges=[(self_va, 0x18), (buf_va, len(buf_mem))],
            label=f"f9a0_{name}",
        )

    # 2. Aliasing test: buf overlaps self+0x10 (st) to force general path!
    alias_base = HEAP_BASE + 0x3000
    # self at alias_base (uses +8..+16), buf at alias_base+0x0c (overlaps b and st!)
    alias_mem = bytearray(0x40)
    struct.pack_into("<fff", alias_mem, 0x08, 0.25, 0.75, 100.0)
    param_mem = i32(1) + u32(0) + u32(0) + u32(0) + u64(desc_va)
    desc_mem = u32(8) + u32(0) + u64(alias_base + 0x0C)
    h.run_both(
        PC_IIR_LPF,
        x_in={0: alias_base, 1: param_va},
        mem_init={alias_base: bytes(alias_mem), param_va: param_mem, desc_va: desc_mem},
        check_ranges=[(alias_base, 0x40)],
        label="f9a0_alias_self",
    )

    # 3. 40 randomized Animalese-style stereo/mono waveforms
    for ci in range(40):
        ch = rng.choice([1, 2, 2, 2, 3])
        n_frames = rng.randint(1, 200)
        start_f = rng.randint(0, 10)
        total_len = (start_f + n_frames) * ch
        a = rng.uniform(-1.5, 1.5)
        b = rng.uniform(-0.99, 0.99)
        st = rng.uniform(-20000.0, 20000.0)
        samples = [rng.randint(-32768, 32767) for _ in range(total_len)]
        self_mem = u64(0) + f32(a) + f32(b) + f32(st)
        param_mem = i32(ch) + u32(0) + u32(start_f * ch) + u32(0) + u64(desc_va)
        desc_mem = u32(total_len) + u32(0) + u64(buf_va)
        buf_mem = pack_s16(samples)
        h.run_both(
            PC_IIR_LPF,
            x_in={0: self_va, 1: param_va},
            mem_init={self_va: self_mem, param_va: param_mem, desc_va: desc_mem, buf_va: buf_mem},
            check_ranges=[(self_va, 0x18), (buf_va, len(buf_mem))],
            label=f"f9a0_rand_{ci}",
        )
    return h.passed - p0


def test_0202f8c0(h: Harness) -> int:
    """0x0202f8c0: Doubutsugo 1-pole IIR coefficient init."""
    rng = random.Random(0x0202F8C0)
    p0 = h.passed
    self_va  = HEAP_BASE + 0x1000
    param_va = HEAP_BASE + 0x1100
    stubs = {PC_PLT_COSF: _stub_cosf, PC_PLT_SQRTF: _stub_sqrtf}

    cases = [
        ("m0_1000_32k", 0, 1000.0, 32000.0),
        ("m0_4000_48k", 0, 4000.0, 48000.0),
        ("m0_0_32k",    0, 0.0,    32000.0),
        ("m0_nyq",      0, 16000.0, 32000.0),
        ("m1_1000_32k", 1, 1000.0, 32000.0),
        ("m1_4000_48k", 1, 4000.0, 48000.0),
        ("m1_0_32k",    1, 0.0,    32000.0),
        ("m1_nyq",      1, 16000.0, 32000.0),
        ("m2_noop",     2, 1000.0, 32000.0),
        ("m99_noop",   99, 1000.0, 32000.0),
        ("m0_sr0_nan",  0, 1000.0, 0.0),
        ("m1_sr0_nan",  1, 1000.0, 0.0),
    ]
    for name, mode, cutoff, sr in cases:
        self_mem = u64(0x11223344) + u32(0xDEAD0001) + u32(0xDEAD0002) + u32(0xDEAD0003)
        param_mem = u32(mode) + f32(cutoff) + f32(sr)
        h.run_both(
            PC_IIR_INIT,
            x_in={0: self_va, 1: param_va},
            mem_init={self_va: self_mem, param_va: param_mem},
            check_ranges=[(self_va, 0x18)],
            stubs=stubs,
            check_x0=True,
            label=f"f8c0_{name}",
        )

    # Also test custom cosf stub returning -1.5 (forces s8^2 - 1 < 0 -> sqrtf NaN fallback!)
    def _stub_cosf_neg_oob(ctx: StubCtx, _sa: int):
        ctx.log.append(("cosf_oob", ctx.get_s0_u32()))
        ctx.set_s0_u32(struct.unpack("<I", struct.pack("<f", -1.5))[0])

    for mode in (0, 1):
        h.run_both(
            PC_IIR_INIT,
            x_in={0: self_va, 1: param_va},
            mem_init={self_va: b"\xAA" * 0x18, param_va: u32(mode) + f32(1000.0) + f32(32000.0)},
            check_ranges=[(self_va, 0x18)],
            stubs={PC_PLT_COSF: _stub_cosf_neg_oob, PC_PLT_SQRTF: _stub_sqrtf},
            check_x0=True,
            label=f"f8c0_sqrt_nan_m{mode}",
        )

    for ci in range(24):
        mode = rng.choice([0, 1, 2])
        cutoff = rng.uniform(50.0, 22000.0)
        sr = rng.choice([16000.0, 24000.0, 32000.0, 44100.0, 48000.0])
        h.run_both(
            PC_IIR_INIT,
            x_in={0: self_va, 1: param_va},
            mem_init={self_va: b"\x55" * 0x18, param_va: u32(mode) + f32(cutoff) + f32(sr)},
            check_ranges=[(self_va, 0x18)],
            stubs=stubs,
            check_x0=True,
            label=f"f8c0_rand_{ci}",
        )
    return h.passed - p0


def _build_bwav(magic=0x56415742, bom=0xFEFF, ver=1, ch_infos=None):
    """Build a synthetic BWAV header with variable-sized channel entries."""
    if ch_infos is None:
        ch_infos = [(32000, 0)]
    buf = bytearray(0x10)
    struct.pack_into("<IHHH", buf, 0x00, magic, bom, ver, 0)
    struct.pack_into("<H", buf, 0x0E, len(ch_infos))
    for sr, extra_cnt in ch_infos:
        entry = bytearray(0x40 + extra_cnt * 12)
        struct.pack_into("<I", entry, 0x04, sr)
        struct.pack_into("<H", entry, 0x38, extra_cnt)
        buf.extend(entry)
    return bytes(buf)


def test_02bf8880(h: Harness) -> int:
    """0x02bf8880: BWAV sample rate getter."""
    p0 = h.passed
    reader_va = HEAP_BASE + 0x1000
    meta_va   = HEAP_BASE + 0x1100
    hdr_va    = HEAP_BASE + 0x2000
    endian_va = HEAP_BASE + 0x1200

    # GOT slot at 0x04314598 points to expected endian u32
    got_endian = 0x04314598

    def run_sr(label, hdr_ptr, meta_ptr, track_cnt, track_idx, ch_idx, bwav_bytes, exp_endian=1, trk_stub=None):
        mem = {
            got_endian: u64(endian_va),
            endian_va: u32(exp_endian),
            reader_va: u64(hdr_ptr) + u64(meta_ptr),
        }
        if meta_ptr:
            mb = bytearray(0x40)
            mb[0x30] = track_cnt & 0xFF
            mem[meta_ptr] = bytes(mb)
        if hdr_ptr and bwav_bytes:
            mem[hdr_ptr] = bwav_bytes
        stubs = {}
        if trk_stub is not None:
            stubs[PC_BWAV_GET_TRK] = trk_stub
        h.run_both(
            PC_BWAV_GET_SR,
            x_in={0: reader_va, 1: track_idx & 0xFFFFFFFF, 2: ch_idx & 0xFFFFFFFF},
            mem_init=mem,
            check_ranges=[(reader_va, 0x10)],
            stubs=stubs,
            check_x0=True,
            label=f"8880_{label}",
        )

    bwav5 = _build_bwav(ch_infos=[(16000, 0), (22050, 2), (32000, 1), (44100, 3), (48000, 0)])

    # Hot path (track=0, ch=0) and multi-channel skipping (ch=1,2,3,4, out-of-range)
    for ch in (0, 1, 2, 3, 4, 5, -1):
        run_sr(f"ch_{ch}", hdr_va, meta_va, 4, 0, ch, bwav5)

    # Error / header validation paths
    run_sr("null_meta",  hdr_va, 0,       4, 0, 0, bwav5)
    run_sr("null_hdr",   0,      meta_va, 4, 0, 0, b"")
    run_sr("trk_oob_eq", hdr_va, meta_va, 2, 2, 0, bwav5)
    run_sr("trk_oob_hi", hdr_va, meta_va, 2, 5, 0, bwav5)
    run_sr("trk_neg",    hdr_va, meta_va, 2, -1, 0, bwav5)
    run_sr("bad_magic",  hdr_va, meta_va, 2, 0, 0, _build_bwav(magic=0x12345678))
    run_sr("bad_ver",    hdr_va, meta_va, 2, 0, 0, _build_bwav(ver=2))
    run_sr("bom_feff_e0", hdr_va, meta_va, 2, 0, 0, _build_bwav(bom=0xFEFF), exp_endian=0)
    run_sr("bom_fffe_e0", hdr_va, meta_va, 2, 0, 0, _build_bwav(bom=0xFFFE), exp_endian=0)
    run_sr("bom_fffe_e1", hdr_va, meta_va, 2, 0, 0, _build_bwav(bom=0xFFFE), exp_endian=1)
    run_sr("bom_other_e1", hdr_va, meta_va, 2, 0, 0, _build_bwav(bom=0x1234), exp_endian=1)
    run_sr("bom_other_e0", hdr_va, meta_va, 2, 0, 0, _build_bwav(bom=0x1234), exp_endian=0)

    # Multi-track path calling 0x02bf9680 (mix of ok=1 and ok=0 returns)
    def _trk_stub(ctx: StubCtx, _sa: int):
        idx = ctx.get_x(2)
        out_p = ctx.get_x(1)
        ctx.log.append(("trk", ctx.get_x(0), idx, ctx.rd(out_p, 14)))
        if idx == 1:
            ctx.wr(out_p, u32(99))
            ctx.set_x(0, 0)  # failed -> contributes 0!
        else:
            ctx.wr(out_p, u32(1 + (idx & 1)))
            ctx.set_x(0, 1)

    run_sr("multi_trk1_ch0", hdr_va, meta_va, 4, 1, 0, bwav5, trk_stub=_trk_stub)
    run_sr("multi_trk2_ch1", hdr_va, meta_va, 4, 2, 1, bwav5, trk_stub=_trk_stub)
    run_sr("multi_trk3_ch2", hdr_va, meta_va, 4, 3, 2, bwav5, trk_stub=_trk_stub)
    run_sr("multi_trk_null_hdr", 0,  meta_va, 4, 2, 0, b"",   trk_stub=_trk_stub)
    return h.passed - p0


def test_0201f4c0(h: Harness) -> int:
    """0x0201f4c0: Doubutsugo chunk modulator step + exp2f pitch/gain calc."""
    rng = random.Random(0x0201F4C0)
    p0 = h.passed
    self_va  = HEAP_BASE + 0x1000
    decay_va = HEAP_BASE + 0x4000
    ramp_va  = HEAP_BASE + 0x4200
    state_va = HEAP_BASE + 0x4400
    cnt_va   = HEAP_BASE + 0x4500

    # 1. With stubbed modulators (exact arg struct verification)
    def _mk_mod_stubs(d_p, r_p, d_g, r_g):
        def _st_1170(ctx: StubCtx, _sa: int):
            ctx.log.append(("1170", ctx.get_x(0), ctx.rd(ctx.get_x(1), 12)))
        def _st_3290(ctx: StubCtx, _sa: int):
            ctx.log.append(("3290", ctx.get_x(0), ctx.rd(ctx.get_x(1), 20)))
        def _st_get(tag, val_bits):
            def _fn(ctx: StubCtx, _sa: int):
                ctx.log.append((tag, ctx.get_x(0)))
                ctx.set_s0_u32(val_bits)
            return _fn
        return {
            PC_DECAY_ENV_STEP:  _st_1170,
            PC_PITCH_RAMP_STEP: _st_3290,
            PC_DECAY_ENV_GET:   _st_get("12d0", d_p),
            PC_PITCH_RAMP_GET:  _st_get("3410", r_p),
            PC_DECAY_ENV_GET2:  _st_get("12c0", d_g),
            PC_PITCH_RAMP_GET2: _st_get("3400", r_g),
            PC_PLT_EXP2F:       _stub_exp2f,
        }

    f2u = lambda v: struct.unpack("<I", struct.pack("<f", v))[0]
    cases = [
        ("cnt0_fl1_mid",    0, 1, 16, f2u(0.25), f2u(0.8),  f2u(0.1), f2u(-0.05), f2u(-0.2), f2u(0.0)),
        ("cnt1_fl0_hi",     1, 0,  8, f2u(0.5),  f2u(1.5),  f2u(0.2), f2u(0.3),   f2u(0.5),  f2u(0.0)),
        ("cnt2_fl2_lo",     2, 2, 12, f2u(-0.5), f2u(-0.8), f2u(-0.2), f2u(-0.1), f2u(-2.0), f2u(0.0)),
        ("cntneg_negzero", -1, 1,  4, f2u(0.0),  0x80000000, f2u(0.0), f2u(0.0),  f2u(0.0),  f2u(0.0)),
        ("nan_gain",        1, 0,  0, f2u(0.1),  0x7FC00001, f2u(0.0), f2u(0.0),  f2u(0.0),  f2u(0.0)),
    ]
    for name, cnt, st_fl, st_dur, s0_b, s1_b, dp, rp, dg, rg in cases:
        mem = {
            self_va + 0x2070: u32(0xDEADBEEF) + u32(0xCAFEBABE),
            state_va: struct.pack("<BBHI", st_fl, 0, 0, st_dur),
            cnt_va: struct.pack("<b", cnt),
        }
        h.run_both(
            PC_MOD_STEP_EXP2,
            x_in={0: self_va, 1: decay_va, 2: ramp_va, 3: state_va, 4: cnt_va},
            v_in={0: s0_b, 1: s1_b},
            mem_init=mem,
            check_ranges=[(self_va + 0x2070, 8), (state_va, 8), (cnt_va, 4)],
            stubs=_mk_mod_stubs(dp, rp, dg, rg),
            label=f"f4c0_{name}",
        )

    # 2. End-to-end with REAL HLEs 0x02011170/0x020112d0/0x02013290/0x02013410 + real 0x020112c0/0x02013400!
    def _rng_stub(ctx: StubCtx, _sa: int):
        ctx.log.append(("rng", ctx.get_x(0), ctx.get_s0_u32()))
        ctx.set_s0_u32(f2u(0.15))

    def _real_12c0(ctx: StubCtx, _sa: int):
        ctx.set_s0_u32(struct.unpack("<I", ctx.rd(ctx.get_x(0) + 0x24, 4))[0])

    def _real_3400(ctx: StubCtx, _sa: int):
        ctx.set_s0_u32(0)

    for ci in range(12):
        dbuf = bytearray(0x60)
        struct.pack_into("<fiiiffiif", dbuf, 0x08, 0.2, 8, rng.randint(0, 8), 0, 0.1, 0.1, 0, 6, 0.05)
        struct.pack_into("<fii", dbuf, 0x24, rng.uniform(-0.5, 0.5), 6, rng.randint(0, 6))
        rbuf = bytearray(0x60)
        rbuf[0x08] = rng.choice([0, 1])
        struct.pack_into("<fff", rbuf, 0x14, 0.2, rng.uniform(-0.3, 0.3), rng.uniform(-0.3, 0.3))
        struct.pack_into("<ii", rbuf, 0x24, rng.randint(0, 8), 8)
        mem = {
            self_va + 0x2070: b"\x00" * 8,
            decay_va: bytes(dbuf),
            ramp_va: bytes(rbuf),
            state_va: struct.pack("<BBHI", rng.choice([0, 1]), 0, 0, rng.choice([4, 10])),
            cnt_va: struct.pack("<b", rng.choice([0, 1, 2])),
        }
        h.run_both(
            PC_MOD_STEP_EXP2,
            x_in={0: self_va, 1: decay_va, 2: ramp_va, 3: state_va, 4: cnt_va},
            v_in={0: f2u(rng.uniform(-0.5, 0.5)), 1: f2u(rng.uniform(0.2, 1.1))},
            mem_init=mem,
            check_ranges=[(self_va + 0x2070, 8), (decay_va, 0x60), (ramp_va, 0x60), (state_va, 8), (cnt_va, 4)],
            stubs={
                PC_GAUSS_RNG:       _rng_stub,
                PC_PLT_EXP2F:       _stub_exp2f,
                PC_DECAY_ENV_GET2:  _real_12c0,
                PC_PITCH_RAMP_GET2: _real_3400,
            },
            dispatch_hle={PC_DECAY_ENV_STEP, PC_DECAY_ENV_GET, PC_PITCH_RAMP_STEP, PC_PITCH_RAMP_GET},
            label=f"f4c0_e2e_{ci}",
        )
    return h.passed - p0


def test_0201f350(h: Harness) -> int:
    """0x0201f350: Doubutsugo chunk TD-PSOLA driver."""
    p0 = h.passed
    self_va   = HEAP_BASE + 0x1000
    req_va    = HEAP_BASE + 0x4000
    outoff_va = HEAP_BASE + 0x4200
    totb_va   = HEAP_BASE + 0x4210
    tbl_va    = HEAP_BASE + 0x4300

    def _st_c9d0(ctx: StubCtx, _sa: int):
        out_p = ctx.get_x(1)
        ctx.log.append(("c9d0", ctx.get_x(0), ctx.get_x(2), ctx.get_x(3), ctx.rd(out_p, 12)))
        ctx.wr(out_p + 8, f32(1.125))

    def _st_ca10(ctx: StubCtx, _sa: int):
        out_p = ctx.get_x(1)
        ctx.log.append(("ca10", ctx.get_x(0), ctx.get_x(2), ctx.get_x(3), ctx.rd(out_p, 24)))
        ctx.wr(out_p + 0, u32(120) + u32(480))  # min_freq=120, max_freq=480 (swapped by 0x0201f350!)

    def _st_psola(ctx: StubCtx, _sa: int):
        out_p = ctx.get_x(1)
        par_p = ctx.get_x(2)
        ctx.log.append(("psola", ctx.get_x(0), ctx.rd(par_p, 0x60)))
        ctx.wr(out_p + 0x08, u64(512))
        ctx.wr(out_p + 0x10, u64(3200))
        ctx.wr(out_p + 0x20, u64(160))
        ctx.wr(out_p + 0x28, i64(159))

    for name, out_off, buf_len, chunk in [
        ("skip_eq",   1600, 1600, 0x640),
        ("skip_gt",   2000, 1600, 0x640),
        ("run_0258",     0, 8000, 0x258),
        ("run_0640",  0x258, 8000, 0x640),
    ]:
        s_tail = (
            f32(1.05) + f32(0.85) +   # +0x2070 tempo_scale, +0x2074 gain
            u64(123) + u64(45) + i64(44) + u64(tbl_va)  # +0x2078 in_pos, +0x2080 out_pos, +0x2088 wm, +0x2090 tbl
        )
        mem = {
            self_va + 0x08: u32(2) + u32(0) + u64(2),  # ch=2, stride=2
            self_va + 0x2070: s_tail,
            req_va + 0x38: i32(buf_len) + u32(0) + u64(HEAP_BASE + 0x8000),
            outoff_va: i32(out_off),
            totb_va: u64(1000),
            0x042D0668: u64(HEAP_BASE + 0x5000),
            0x042D0660: u64(HEAP_BASE + 0x5100),
        }
        h.run_both(
            PC_CHUNK_PSOLA,
            x_in={
                0: self_va, 1: 0xDEADBEEF00000007, 2: 0xCAFEBABE00000003,
                3: chunk, 4: req_va, 5: outoff_va, 6: totb_va,
            },
            mem_init=mem,
            check_ranges=[(self_va + 0x2070, 0x28), (outoff_va, 4), (totb_va, 8)],
            stubs={0x0201C9D0: _st_c9d0, 0x0201CA10: _st_ca10, PC_TDPSOLA_SYNTH: _st_psola},
            label=f"f350_{name}",
        )
    return h.passed - p0


def test_0201ef00(h: Harness) -> int:
    """0x0201ef00: Doubutsugo syllable synthesizer orchestrator."""
    p0 = h.passed
    self_va   = HEAP_BASE + 0x1000
    args_va   = HEAP_BASE + 0x4000
    req_va    = HEAP_BASE + 0x4100
    decay_va  = HEAP_BASE + 0x4200
    ramp_va   = HEAP_BASE + 0x4300
    loader_va = HEAP_BASE + 0x4400
    lvtbl_va  = HEAP_BASE + 0x4420
    dict_va   = HEAP_BASE + 0x4500
    tbl_va    = HEAP_BASE + 0x4600
    bwav_va   = HEAP_BASE + 0x5000
    pcm_dst   = HEAP_BASE + 0x10000
    lfn_stub  = STUB_BASE + 0x200

    # Prepare a valid BWAV + PCM payload at bwav_va
    pcm_samples = [((i * 1009) % 65536) - 32768 for i in range(64)]
    bwav_raw = bytearray(0x60)
    struct.pack_into("<I", bwav_raw, 0x18, len(pcm_samples))
    struct.pack_into("<I", bwav_raw, 0x40, 0x60)
    bwav_raw.extend(pack_s16(pcm_samples))

    def run_ef00(label, flags, num_chunks, cd_init, char_id, key_ret, load_ret, dst_len=4000):
        req = bytearray(0x50)
        req[0x08] = flags
        struct.pack_into("<bB", req, 0x0C, num_chunks, cd_init)
        struct.pack_into("<I", req, 0x10, char_id)
        struct.pack_into("<Q", req, 0x20, HEAP_BASE + 0x4800)
        struct.pack_into("<Q", req, 0x30, 0x11112222)
        struct.pack_into("<i", req, 0x38, dst_len)
        struct.pack_into("<Q", req, 0x40, pcm_dst)

        args = (
            u64(req_va) + f32(0.15) + f32(0.85) +
            u64(decay_va) + u64(ramp_va) +
            u32(11) + u32(22) + u64(loader_va) + u64(dict_va)
        )
        mem = {
            self_va + 0x08: u32(2) + u32(0) + u64(2),
            self_va + 0x2090: u64(tbl_va),
            args_va: args,
            req_va: bytes(req),
            loader_va: u64(lvtbl_va),
            lvtbl_va: u64(lfn_stub),
            bwav_va: bytes(bwav_raw),
            pcm_dst: b"\xCC" * 0x4000,
            0x042D0668: u64(HEAP_BASE + 0x4900),
            0x042D0660: u64(HEAP_BASE + 0x4920),
            0x043006A0: u64(HEAP_BASE + 0x4940),
        }

        def _st_void(tag):
            def _fn(ctx: StubCtx, _sa: int):
                ctx.log.append((tag, ctx.get_x(0)))
            return _fn

        def _st_3390(ctx: StubCtx, _sa: int):
            ctx.log.append(("3390", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))

        def _st_c760(ctx: StubCtx, _sa: int):
            ctx.log.append(("c760", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, key_ret)

        def _st_1de0(ctx: StubCtx, _sa: int):
            ctx.log.append(("1de0", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, HEAP_BASE + 0x4A00)

        def _st_04f0(ctx: StubCtx, _sa: int):
            ctx.log.append(("04f0", ctx.rd(ctx.get_x(0), 16), ctx.rd(ctx.get_x(1), 16)))

        def _st_loader(ctx: StubCtx, _sa: int):
            out_bwav = ctx.get_x(1)
            ctx.log.append(("loader", ctx.get_x(0), load_ret))
            if load_ret:
                ctx.wr(out_bwav, u64(bwav_va) + u64(HEAP_BASE + 0x4B00) + u64(0x11) + u64(0x22) + u64(0x33) + u64(0x44))
            ctx.set_x(0, load_ret)

        def _st_f4c0(ctx: StubCtx, _sa: int):
            cnt_p = ctx.get_x(4)
            cd = struct.unpack("<b", ctx.rd(cnt_p, 1))[0]
            ctx.log.append(("f4c0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), cd, ctx.get_s0_u32(), ctx.get_s1_u32()))
            if cd >= 1:
                ctx.wr(cnt_p, struct.pack("<b", cd - 1))

        def _st_f350(ctx: StubCtx, _sa: int):
            off_p = ctx.get_x(5)
            tot_p = ctx.get_x(6)
            off = struct.unpack("<i", ctx.rd(off_p, 4))[0]
            tot = struct.unpack("<Q", ctx.rd(tot_p, 8))[0]
            ch_sz = ctx.get_x(3) & 0xFFFFFFFF
            ctx.log.append(("f350", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ch_sz, ctx.get_x(4), off))
            ctx.wr(off_p, i32(off + ch_sz))
            ctx.wr(tot_p, u64(tot + ch_sz * 2))

        def _st_ca10(ctx: StubCtx, _sa: int):
            out_p = ctx.get_x(1)
            ctx.log.append(("ca10", ctx.get_x(0), ctx.get_x(2), ctx.get_x(3)))
            ctx.wr(out_p + 8, u32(3500))  # cutoff Hz

        def _st_sr(ctx: StubCtx, _sa: int):
            ctx.log.append(("8880", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            ctx.set_x(0, 32000)

        def _st_f8c0(ctx: StubCtx, _sa: int):
            p = ctx.get_x(1)
            ctx.log.append(("f8c0", ctx.rd(p, 12)))
            ctx.set_x(0, 1)

        def _st_f9a0(ctx: StubCtx, _sa: int):
            p = ctx.get_x(1)
            ctx.log.append(("f9a0", ctx.rd(p, 24)))

        stubs = {
            0x020719B0:       _st_void("719b0"),
            0x020112A0:       _st_void("112a0"),
            0x02013390:       _st_3390,
            0x02C4C760:       _st_c760,
            0x02C41DE0:       _st_1de0,
            0x029904F0:       _st_04f0,
            0x02BF85E0:       _st_void("bf85e0"),
            lfn_stub:         _st_loader,
            PC_PLT_MEMSET:    _stub_memset,
            PC_MOD_STEP_EXP2: _st_f4c0,
            PC_CHUNK_PSOLA:   _st_f350,
            0x0201CA10:       _st_ca10,
            PC_BWAV_GET_SR:   _st_sr,
            PC_IIR_CTOR:      _st_void("f880"),
            PC_IIR_INIT:      _st_f8c0,
            PC_IIR_LPF:       _st_f9a0,
            PC_IIR_DTOR:      _st_void("f8a0"),
        }
        h.run_both(
            PC_SYNTH_SYLLABLE,
            x_in={0: self_va, 1: args_va},
            mem_init=mem,
            check_ranges=[(self_va + 0x2040, 0x50), (req_va, 0x50), (pcm_dst, 0x4000)],
            stubs=stubs,
            label=f"ef00_{label}",
        )

    run_ef00("nokey_sil",    0x00, 3, 2, 0x050, 0, 1)
    run_ef00("nokey_nosil",  0x04, 0, 2, 0x050, 0, 1)
    run_ef00("loadfail_sil", 0x08, 2, 1, 0x050, HEAP_BASE + 0x4700, 0)
    run_ef00("raw_1ab_full", 0x00, 1, 0, 0x1AB, HEAP_BASE + 0x4700, 1, dst_len=128)
    run_ef00("raw_1ac_clip", 0x0C, 1, 0, 0x1AC, HEAP_BASE + 0x4700, 1, dst_len=20)
    run_ef00("raw_1ab_zero", 0x00, 1, 0, 0x1AB, HEAP_BASE + 0x4700, 1, dst_len=0)
    run_ef00("norm_pre_c3",  0x04, 3, 2, 0x120, HEAP_BASE + 0x4700, 1)
    run_ef00("norm_nopre_c5", 0x00, 5, 3, 0x050, HEAP_BASE + 0x4700, 1)
    run_ef00("norm_c0",      0x00, 0, 0, 0x174, HEAP_BASE + 0x4700, 1)
    run_ef00("norm_c1",      0x08, 1, 1, 0x10C, HEAP_BASE + 0x4700, 1)

    # Full end-to-end syllable synthesis dispatching ALL T31 HLEs together vs real ARM64!
    f2u = lambda v: struct.unpack("<I", struct.pack("<f", v))[0]
    e2e_samples = [
        int(14000.0 * math.sin(2.0 * math.pi * i / 64.0) + 4000.0 * math.sin(4.0 * math.pi * i / 64.0))
        for i in range(600)
    ]
    e2e_bwav = bytearray(_build_bwav(ch_infos=[(32000, 0)]))
    struct.pack_into("<I", e2e_bwav, 0x18, len(e2e_samples))
    struct.pack_into("<I", e2e_bwav, 0x40, len(e2e_bwav))
    e2e_bwav.extend(pack_s16(e2e_samples))

    e2e_meta = bytearray(0x40)
    e2e_meta[0x30] = 1
    meta_e2e_va = HEAP_BASE + 0x4B00
    endian_va   = HEAP_BASE + 0x4C00

    req = bytearray(0x50)
    req[0x08] = 0x00
    struct.pack_into("<bB", req, 0x0C, 3, 1)
    struct.pack_into("<I", req, 0x10, 0x120)
    struct.pack_into("<Q", req, 0x20, HEAP_BASE + 0x4800)
    struct.pack_into("<i", req, 0x38, 8000)
    struct.pack_into("<Q", req, 0x40, pcm_dst)

    dbuf = bytearray(0x60)
    struct.pack_into("<fiiiffiif", dbuf, 0x08, 0.15, 6, 3, 0, 0.08, 0.08, 0, 6, 0.05)
    struct.pack_into("<fii", dbuf, 0x24, 0.05, 6, 3)
    rbuf = bytearray(0x60)
    rbuf[0x08] = 0
    struct.pack_into("<fff", rbuf, 0x14, 0.1, 0.05, 0.15)
    struct.pack_into("<ii", rbuf, 0x24, 1, 6)

    args = (
        u64(req_va) + f32(0.1) + f32(0.9) +
        u64(decay_va) + u64(ramp_va) +
        u32(1) + u32(2) + u64(loader_va) + u64(dict_va)
    )
    mem_e2e = {
        self_va + 0x08: u32(2) + u32(0) + u64(2),
        self_va + 0x18 + 0x1C: make_hann_lut(2048),
        self_va + 0x2090: u64(tbl_va),
        args_va: args,
        req_va: bytes(req),
        decay_va: bytes(dbuf),
        ramp_va: bytes(rbuf),
        loader_va: u64(lvtbl_va),
        lvtbl_va: u64(lfn_stub),
        bwav_va: bytes(e2e_bwav),
        meta_e2e_va: bytes(e2e_meta),
        endian_va: u32(1),
        pcm_dst: b"\x00" * 0x4000,
        0x042D0668: u64(HEAP_BASE + 0x4900),
        0x042D0660: u64(HEAP_BASE + 0x4920),
        0x043006A0: u64(HEAP_BASE + 0x4940),
        0x04314598: u64(endian_va),
    }

    def _e2e_loader(ctx: StubCtx, _sa: int):
        ctx.wr(ctx.get_x(1), u64(bwav_va) + u64(meta_e2e_va) + b"\x00" * 32)
        ctx.set_x(0, 1)

    def _e2e_c9d0(ctx: StubCtx, _sa: int):
        ctx.wr(ctx.get_x(1) + 8, f32(1.1))

    def _e2e_ca10(ctx: StubCtx, _sa: int):
        ctx.wr(ctx.get_x(1) + 0, u32(200) + u32(600) + u32(3000))

    def _e2e_rng(ctx: StubCtx, _sa: int):
        ctx.set_s0_u32(f2u(0.05))

    def _e2e_12c0(ctx: StubCtx, _sa: int):
        ctx.set_s0_u32(struct.unpack("<I", ctx.rd(ctx.get_x(0) + 0x24, 4))[0])

    def _e2e_3400(ctx: StubCtx, _sa: int):
        ctx.set_s0_u32(0)

    def _e2e_f880(ctx: StubCtx, _sa: int):
        p = ctx.get_x(0)
        ctx.wr(p, u64(HEAP_BASE + 0x4950) + u64(0) + u32(0))

    h.run_both(
        PC_SYNTH_SYLLABLE,
        x_in={0: self_va, 1: args_va},
        mem_init=mem_e2e,
        check_ranges=[(self_va + 0x2040, 0x50), (req_va, 0x50), (pcm_dst, 0x4000)],
        stubs={
            0x020719B0:         lambda ctx, _sa: ctx.wr(ctx.get_x(0) + 0x08, u64(0) + u64(0)),
            0x02C4C760:         lambda ctx, _sa: ctx.set_x(0, HEAP_BASE + 0x4700),
            0x02C41DE0:         lambda ctx, _sa: ctx.set_x(0, HEAP_BASE + 0x4A00),
            0x029904F0:         lambda ctx, _sa: None,
            0x02BF85E0:         lambda ctx, _sa: None,
            lfn_stub:           _e2e_loader,
            0x0201C9D0:         _e2e_c9d0,
            0x0201CA10:         _e2e_ca10,
            PC_GAUSS_RNG:       _e2e_rng,
            PC_DECAY_ENV_GET2:  _e2e_12c0,
            PC_PITCH_RAMP_GET2: _e2e_3400,
            PC_IIR_CTOR:        _e2e_f880,
            PC_IIR_DTOR:        lambda ctx, _sa: None,
            PC_PLT_COSF:        _stub_cosf,
            PC_PLT_SQRTF:       _stub_sqrtf,
            PC_PLT_EXP2F:       _stub_exp2f,
            PC_PLT_MEMSET:      _stub_memset,
        },
        dispatch_hle={
            PC_MOD_STEP_EXP2, PC_CHUNK_PSOLA, PC_TDPSOLA_SYNTH, PC_PITCH_AUTOCORR,
            PC_BWAV_GET_SR, PC_IIR_INIT, PC_IIR_LPF,
            PC_DECAY_ENV_STEP, PC_DECAY_ENV_GET, PC_PITCH_RAMP_STEP, PC_PITCH_RAMP_GET,
        },
        label="ef00_full_e2e_syllable",
    )
    return h.passed - p0


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    if not main_nso.exists():
        print(f"ERROR: main NSO not found at {DEFAULT_MAIN_NSO} or {FALLBACK_MAIN_NSO}")
        sys.exit(1)

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        count = lib.test_t31_count()
        pcs = [lib.test_t31_pc(i) for i in range(count)]
        expected = {
            PC_TDPSOLA_SYNTH, PC_PITCH_AUTOCORR,
            PC_DECAY_ENV_STEP, PC_DECAY_ENV_GET,
            PC_PITCH_RAMP_STEP, PC_PITCH_RAMP_GET,
            PC_IIR_LPF, PC_IIR_INIT, PC_BWAV_GET_SR,
            PC_MOD_STEP_EXP2, PC_CHUNK_PSOLA, PC_SYNTH_SYLLABLE,
        }
        assert count == 12 and set(pcs) == expected, (
            f"Unexpected registered PCs: {[hex(p) for p in pcs]}"
        )
        print(f"Loaded T31 Audio DSP HLE library: {count} PCs ({', '.join(f'0x{p:08x}' for p in pcs)})")

        h = Harness(main_nso, lib)
        n1 = test_0204f540(h)
        print(f"  [PASS] 0x0204f540 (pitch autocorrelation): {n1} differential cases, 0 mismatches")
        n2 = test_020713c0(h)
        print(f"  [PASS] 0x020713c0 (TD-PSOLA synthesis):    {n2} differential cases, 0 mismatches")
        n3, n4, n5, n6 = test_voice_dsp_modulators(h)
        print(f"  [PASS] 0x02011170 (decay env step):        {n3} differential cases, 0 mismatches")
        print(f"  [PASS] 0x020112d0 (decay env get):         {n4} differential cases, 0 mismatches")
        print(f"  [PASS] 0x02013290 (pitch ramp step):       {n5} differential cases, 0 mismatches")
        print(f"  [PASS] 0x02013410 (pitch ramp get):        {n6} differential cases, 0 mismatches")
        n7 = test_0202f9a0(h)
        print(f"  [PASS] 0x0202f9a0 (1-pole IIR LPF):        {n7} differential cases, 0 mismatches")
        n8 = test_0202f8c0(h)
        print(f"  [PASS] 0x0202f8c0 (1-pole IIR init):       {n8} differential cases, 0 mismatches")
        n9 = test_02bf8880(h)
        print(f"  [PASS] 0x02bf8880 (BWAV sample rate):      {n9} differential cases, 0 mismatches")
        n10 = test_0201f4c0(h)
        print(f"  [PASS] 0x0201f4c0 (mod step + exp2f):      {n10} differential cases, 0 mismatches")
        n11 = test_0201f350(h)
        print(f"  [PASS] 0x0201f350 (chunk PSOLA driver):    {n11} differential cases, 0 mismatches")
        n12 = test_0201ef00(h)
        print(f"  [PASS] 0x0201ef00 (syllable synth orch):   {n12} differential cases, 0 mismatches")
        print(f"ALL PASS: {h.passed} / {h.passed} tests passed (0 mismatches, 0 ULP bit-exact)!")


if __name__ == "__main__":
    main()
