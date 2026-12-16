#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  - runtime/hle/game_hot_hle_t13_hk.c:
      1. 0x02fb7d70: hkMonitorStream::timerBegin (disabled/full fast-out, active, hooks, alignment)
      2. 0x02fb7de0: hkMonitorStream::timerEnd   (disabled/full fast-out, active, tail-call hook)
      3. 0x02f56d70: Havok Quat->3x4 Matrix + Bone Transform (all 4 rot/trans modes, signed/unsigned idx)
      4. 0x0318a380: hclMeshBoneDeformOperator   (exact frsqrte+frsqrts, degenerate triangles, monitor active/off)
      5. 0x030a3dd0: hclBoneSpaceSkinPOperator   (4 outer modes x all 4 chunk types + skip + LIFO fast/slow + usedBones)
      6. 0x030b2120: hclObjectSpaceSkinPOperator (4 outer modes x all 9+ chunk types + REAL unstubbed 0x030a0a50 & 0x0309fa40!)
"""
import os
import ctypes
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
HEAP_SIZE  = 0x00900000
ARENA_SIZE = 0x06E00000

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
#include "game_hot_hle_t13_hk.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;
static uint32_t    g_c_guest_call_count = 0;

void test_set_guest_callback(GuestCallCb cb) {
    g_cb = cb;
}

void test_reset_guest_call_count(void) {
    g_c_guest_call_count = 0;
}

uint32_t test_get_guest_call_count(void) {
    return g_c_guest_call_count;
}

void guest_call(Cpu *c, uint64_t addr) {
    g_c_guest_call_count++;
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t13_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_t13_hk_entries(&n);
    return n;
}

uint32_t test_t13_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t13_hk_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t13_hk_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t13_hk_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t13_hk.c"),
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
    lib.test_t13_count.restype = ctypes.c_uint32
    lib.test_t13_pc.argtypes = [ctypes.c_uint32]
    lib.test_t13_pc.restype = ctypes.c_uint32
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


def rand_f32(rng: random.Random, scale: float = 5.0) -> float:
    if rng.random() < 0.08:
        return rng.choice([0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 1e-4, -1e-4, 2.0, -2.0])
    return rng.uniform(-scale, scale)


def pack_mat4(rng: random.Random, scale: float = 3.0) -> bytes:
    vals = [rand_f32(rng, scale) for _ in range(16)]
    return struct.pack("<16f", *vals)


def pack_packed_pos(rng: random.Random) -> bytes:
    # 4 x u16: h0, h1, h2 signed int16 coords, h3 bf16 scale (exponent in 0x3b80..0x4080, non-NaN)
    h0 = rng.randint(0, 0xFFFF)
    h1 = rng.randint(0, 0xFFFF)
    h2 = rng.randint(0, 0xFFFF)
    # Pick well-formed positive/negative finite bf16 scale (e.g. 2^-10 .. 2^2)
    exp = rng.randint(115, 130)
    mant = rng.randint(0, 0x7F)
    sign = rng.choice([0, 0x8000]) if rng.random() < 0.2 else 0
    h3 = sign | (exp << 7) | mant
    return struct.pack("<4H", h0, h1, h2, h3)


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


class Harness:
    def __init__(self, main_nso: Path, lib: ctypes.CDLL):
        self.lib = lib
        self.main_img_clean, self.main_img_size = load_relocated_nso(main_nso, MAIN_BASE)

        # Persistent Unicorn instance for speed (maps main once, resets heap/stack/globals per run)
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

        # C-side arena
        self.arena = (ctypes.c_uint8 * ARENA_SIZE)()
        ctypes.memmove(ctypes.addressof(self.arena) + MAIN_BASE, self.main_img_clean, self.main_img_size)

        # Track active stubs & real-ARM64 passthrough targets
        self.stubs = {}          # addr -> fn(side, regs_getter, regs_setter, mem_rd, mem_wr)
        self.uc_stub_addrs = set()
        self.real_callees = set()
        self._uc_hook = None
        self._cb_ref = None

    def _run_unicorn_leaf(self, addr: int, cpu_ptr):
        """Execute a REAL unstubbed ARM64 guest callee inside Unicorn and sync back to C Cpu + arena."""
        c = cpu_ptr.contents
        # Sync relevant heap + stack into Unicorn before running leaf
        # (We only need stack below c.sp + 0x200 and the active heap slice)
        stack_lo = STACK_BASE
        stack_raw = bytes(self.arena[stack_lo:STACK_BASE + STACK_SIZE])
        self.mu.mem_write(stack_lo, stack_raw)
        heap_raw = bytes(self.arena[HEAP_BASE:HEAP_BASE + self._active_heap_len])
        self.mu.mem_write(HEAP_BASE, heap_raw)

        for i in range(9):
            self.mu.reg_write(UC_XREGS[i], c.x[i])
        self.mu.reg_write(UC_ARM64_REG_SP, c.sp)
        self.mu.reg_write(UC_ARM64_REG_X30, RET_LR)

        self.mu.emu_start(addr, RET_LR)

        for i in range(9):
            c.x[i] = self.mu.reg_read(UC_XREGS[i])
        # Copy modified heap back to C arena
        heap_out = bytes(self.mu.mem_read(HEAP_BASE, self._active_heap_len))
        ctypes.memmove(ctypes.addressof(self.arena) + HEAP_BASE, heap_out, self._active_heap_len)

    def run_pair(
        self,
        pc: int,
        x_in: list[int],
        mem_writes: list[tuple[int, bytes]],
        stubs: dict,
        check_ranges: list[tuple[int, int]],
        real_callees: set[int] | None = None,
        heap_len: int = 0x40000,
    ):
        """Run pc on both Unicorn ARM64 and C HLE with identical initial memory & stubs; verify 0-ULP."""
        self._active_heap_len = heap_len
        real_callees = real_callees or set()

        # Prepare clean initial memory regions (stack, heap, and patched globals)
        zero_stack = b"\x00" * STACK_SIZE
        zero_heap = b"\x00" * heap_len

        # Helper to restore touched globals from clean NSO
        touched_globals = [(va, len(data)) for va, data in mem_writes if MAIN_BASE <= va < MAIN_BASE + self.main_img_size]

        # ---- 1. Run Unicorn ARM64 ----
        self.mu.mem_write(STACK_BASE, zero_stack)
        self.mu.mem_write(HEAP_BASE, zero_heap)
        for va, data in mem_writes:
            self.mu.mem_write(va, data)

        # Install RET stub for any stub address inside MAIN or STUB_BASE
        saved_code = {}
        for s_addr in stubs:
            if MAIN_BASE <= s_addr < MAIN_BASE + self.main_img_size:
                saved_code[s_addr] = bytes(self.mu.mem_read(s_addr, 4))
                self.mu.mem_write(s_addr, ARM64_RET_INSN)

        uc_log = []
        if self._uc_hook is not None:
            self.mu.hook_del(self._uc_hook)
            self._uc_hook = None

        if stubs:
            def uc_code_cb(uc, address, size, user_data):
                fn = stubs.get(address)
                if fn is not None:
                    def rd(a, n): return bytes(uc.mem_read(a, n))
                    def wr(a, b): uc.mem_write(a, b)
                    def gx(i): return uc.reg_read(UC_XREGS[i])
                    def sx(i, v): uc.reg_write(UC_XREGS[i], v & 0xFFFFFFFFFFFFFFFF)
                    fn("uc", uc_log, gx, sx, rd, wr)
            self._uc_hook = self.mu.hook_add(UC_HOOK_CODE, uc_code_cb)

        sp0 = STACK_BASE + STACK_SIZE - 0x400
        for i in range(9):
            self.mu.reg_write(UC_XREGS[i], x_in[i] if i < len(x_in) else 0)
        for idx, reg in enumerate(UC_CALLEE_SAVED):
            self.mu.reg_write(reg, 0xCAFE0000 + idx)
        self.mu.reg_write(UC_ARM64_REG_SP, sp0)
        self.mu.reg_write(UC_ARM64_REG_X30, RET_LR)

        self.mu.emu_start(pc, RET_LR)

        uc_sp_after = self.mu.reg_read(UC_ARM64_REG_SP)
        uc_saved_after = [self.mu.reg_read(r) for r in UC_CALLEE_SAVED]
        uc_mem_after = [bytes(self.mu.mem_read(a, n)) for a, n in check_ranges]

        # Restore patched instructions & globals in Unicorn
        for s_addr, orig in saved_code.items():
            self.mu.mem_write(s_addr, orig)
        if self._uc_hook is not None:
            self.mu.hook_del(self._uc_hook)
            self._uc_hook = None
        for va, n in touched_globals:
            off = va - MAIN_BASE
            self.mu.mem_write(va, self.main_img_clean[off:off + n])

        # ---- 2. Run Host C HLE ----
        ctypes.memset(ctypes.addressof(self.arena) + STACK_BASE, 0, STACK_SIZE)
        ctypes.memset(ctypes.addressof(self.arena) + HEAP_BASE, 0, heap_len)
        for va, data in mem_writes:
            ctypes.memmove(ctypes.addressof(self.arena) + va, data, len(data))

        c_log = []
        base_ptr = ctypes.addressof(self.arena)

        def c_guest_cb(cpu_ptr, target):
            fn = stubs.get(target)
            if fn is not None:
                c = cpu_ptr.contents
                def rd(a, n): return ctypes.string_at(base_ptr + a, n)
                def wr(a, b): ctypes.memmove(base_ptr + a, b, len(b))
                def gx(i): return c.x[i]
                def sx(i, v): c.x[i] = v & 0xFFFFFFFFFFFFFFFF
                fn("c", c_log, gx, sx, rd, wr)
            elif target in real_callees:
                self._run_unicorn_leaf(target, cpu_ptr)
            else:
                raise AssertionError(f"Unexpected C guest_call to 0x{target:08x}")

        self._cb_ref = GUEST_CALL_CB(c_guest_cb)
        self.lib.test_set_guest_callback(self._cb_ref)
        self.lib.test_reset_guest_call_count()

        cpu = Cpu()
        for i in range(9):
            cpu.x[i] = x_in[i] if i < len(x_in) else 0
        for i in range(19, 30):
            cpu.x[i] = 0xCAFE0000 + (i - 19)
        cpu.x[30] = RET_LR
        cpu.sp = sp0
        cpu.mem = base_ptr

        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"0x{pc:08x} not registered"

        c_mem_after = [ctypes.string_at(base_ptr + a, n) for a, n in check_ranges]

        # Restore globals in C arena
        for va, n in touched_globals:
            off = va - MAIN_BASE
            ctypes.memmove(base_ptr + va, self.main_img_clean[off:off + n], n)

        # Verify SP & callee-saved registers
        assert uc_sp_after == sp0, f"Unicorn SP drift: 0x{uc_sp_after:x} != 0x{sp0:x}"
        assert cpu.sp == sp0, f"C SP drift: 0x{cpu.sp:x} != 0x{sp0:x}"
        assert cpu.x[30] == RET_LR, f"C LR drift: 0x{cpu.x[30]:x} != 0x{RET_LR:x}"
        for i in range(19, 30):
            assert cpu.x[i] == 0xCAFE0000 + (i - 19), f"C clobbered x{i}"
            assert uc_saved_after[i - 19] == 0xCAFE0000 + (i - 19)

        # Compare call logs
        if uc_log != c_log:
            raise AssertionError(f"Call log mismatch for 0x{pc:08x}:\n  UC={uc_log}\n  C ={c_log}")

        # Compare memory ranges bit-for-bit!
        for idx, ((a, n), um, cm) in enumerate(zip(check_ranges, uc_mem_after, c_mem_after)):
            if um != cm:
                for off in range(0, n, 4):
                    if um[off:off+4] != cm[off:off+4]:
                        u32 = struct.unpack_from("<I", um, off)[0] if off+4 <= n else 0
                        c32 = struct.unpack_from("<I", cm, off)[0] if off+4 <= n else 0
                        uf = struct.unpack_from("<f", um, off)[0] if off+4 <= n else 0.0
                        cf = struct.unpack_from("<f", cm, off)[0] if off+4 <= n else 0.0
                        raise AssertionError(
                            f"Memory mismatch for 0x{pc:08x} range[{idx}] @ 0x{a+off:08x} (off +0x{off:x}):\n"
                            f"  UC = 0x{u32:08x} ({uf})\n"
                            f"  C  = 0x{c32:08x} ({cf})"
                        )
                raise AssertionError(f"Byte mismatch in range[{idx}] @ 0x{a:08x}")

        return self.lib.test_get_guest_call_count()


# ============================================================================
# Test 1 & 2: hkMonitorStream::timerBegin (0x02fb7d70) & timerEnd (0x02fb7de0)
# ============================================================================

def test_timer_begin_end(h: Harness, rng: random.Random):
    print("[1/6] Testing 0x02fb7d70 (hkMonitorStream::timerBegin) & 0x02fb7de0 (timerEnd)...")
    HOOK_BEGIN = STUB_BASE + 0x100
    HOOK_END   = STUB_BASE + 0x200
    TICK_PLT   = 0x0320E420

    tick_val = [0x1122334455667788]
    def tick_stub(side, log, gx, sx, rd, wr):
        log.append(("tick", tick_val[0]))
        sx(0, tick_val[0])

    def begin_hook_stub(side, log, gx, sx, rd, wr):
        log.append(("begin_hook", gx(0), gx(1)))

    def end_hook_stub(side, log, gx, sx, rd, wr):
        log.append(("end_hook", gx(0), gx(1)))

    stubs = {
        TICK_PLT: tick_stub,
        HOOK_BEGIN: begin_hook_stub,
        HOOK_END: end_hook_stub,
    }

    ms_va = HEAP_BASE + 0x100
    buf_va = HEAP_BASE + 0x1000
    name_va = 0x039553CD

    cases_begin = 0
    cases_end = 0

    # Test disabled/full (cur==end, 0==0, boundary alignments cur+0..7), active, cur==0/end>=0x10, hooks on/off
    configs = [
        # (cur, end, begin_hook, end_hook, desc)
        (0, 0, 0, 0, "disabled_zero"),
        (buf_va, buf_va, 0, 0, "full_equal"),
        (buf_va, buf_va + 0x0F, 0, 0, "almost_full_15"),
        (buf_va, buf_va + 0x10, 0, 0, "exact_fit_16"),
        (buf_va + 1, buf_va + 0x17, 0, 0, "unaligned1_short"),
        (buf_va + 1, buf_va + 0x18, 0, 0, "unaligned1_fit"),
        (buf_va + 7, buf_va + 0x17, 0, 0, "unaligned7_short"),
        (buf_va + 7, buf_va + 0x18, 0, 0, "unaligned7_fit"),
        (0, 0x10, 0, 0, "cur_zero_end_16"),
        (buf_va + 0x40, buf_va + 0x200, 0, 0, "active_room"),
        (buf_va, buf_va, HOOK_BEGIN, HOOK_END, "full_with_hooks"),
        (buf_va + 0x20, buf_va + 0x200, HOOK_BEGIN, HOOK_END, "active_with_hooks"),
    ]
    # Add 20 random configs
    for _ in range(20):
        off = rng.randint(0, 0x100)
        delta = rng.randint(0, 0x30)
        bh = HOOK_BEGIN if rng.random() < 0.3 else 0
        eh = HOOK_END if rng.random() < 0.3 else 0
        configs.append((buf_va + off, buf_va + off + delta, bh, eh, "rand"))

    for cur, end, bh, eh, desc in configs:
        tick_val[0] = rng.getrandbits(64)
        user_data = rng.getrandbits(64)
        writes = [
            (ms_va, struct.pack("<QQQ", buf_va, cur, end)),
            (0x04AA4F98, struct.pack("<QQQ", bh, eh, user_data)),
        ]
        # timerBegin
        c_calls = h.run_pair(
            0x02FB7D70,
            [ms_va, name_va],
            writes,
            stubs,
            [(ms_va, 0x18), (buf_va, 0x240)],
        )
        if desc in ("disabled_zero", "full_equal"):
            assert c_calls == 0, f"timerBegin fast path should make 0 guest calls, got {c_calls}"
        cases_begin += 1

        # timerEnd
        c_calls = h.run_pair(
            0x02FB7DE0,
            [ms_va, 0x0396DC87],
            writes,
            stubs,
            [(ms_va, 0x18), (buf_va, 0x240)],
        )
        if desc in ("disabled_zero", "full_equal"):
            assert c_calls == 0, f"timerEnd fast path should make 0 guest calls, got {c_calls}"
        cases_end += 1

    print(f"      PASS: timerBegin ({cases_begin} cases) & timerEnd ({cases_end} cases) — 100% bit-exact (0 calls on disabled/full)!")


# ============================================================================
# Test 3: Havok Quat->3x4 Matrix + Bone Transform (0x02f56d70)
# ============================================================================

def test_quat_mat_bone(h: Harness, rng: random.Random):
    print("[2/6] Testing 0x02f56d70 (Havok Quat->3x4 Matrix + Bone Transform)...")
    VFN_60 = STUB_BASE + 0x300
    TAIL_FN = 0x02AB6B50

    self_va  = HEAP_BASE + 0x100
    src_va   = HEAP_BASE + 0x200
    map_va   = HEAP_BASE + 0x300
    mdl_va   = HEAP_BASE + 0x400
    arr_va   = HEAP_BASE + 0x500
    slot_va  = HEAP_BASE + 0x600
    obj_va   = HEAP_BASE + 0x700
    vtbl_va  = HEAP_BASE + 0x800

    init_mat = [b""]

    def vfn60_stub(side, log, gx, sx, rd, wr):
        # x0=obj, x1=sp+0x10 (3x4 mat), x2=sp, x3=mapped_bone
        log.append(("vfn60", gx(0), gx(3)))
        wr(gx(1), init_mat[0])
        wr(gx(2), b"\xAA" * 16)

    def tail_stub(side, log, gx, sx, rd, wr):
        # x0=mdl, x1=sp (u16 skel, u16 bone, +8 bytes), x2=sp+0x10 (48-byte 3x4 mat), x3=[0x042d17a8]
        log.append(("tail", gx(0), rd(gx(1), 12), rd(gx(2), 48), gx(3)))

    stubs = {VFN_60: vfn60_stub, TAIL_FN: tail_stub}

    total = 0
    for wr_rot in (0, 1):
        for wr_trans in (0, 1):
            for trial in range(15):
                # Randomized noisy upper bits on flags
                w3 = (rng.randint(0, 0x7FFFFFFF) << 1) | wr_rot
                w4 = (rng.randint(0, 0x7FFFFFFF) << 1) | wr_trans
                cnt = rng.randint(1, 16)
                if trial % 4 == 0:
                    bone_idx = rng.randint(0, cnt - 1)
                elif trial % 4 == 1:
                    bone_idx = cnt + rng.randint(0, 5)  # out of range -> clamps to idx 0
                elif trial % 4 == 2:
                    bone_idx = 0xFFFFFFFF  # negative signed / huge unsigned -> unsigned > fails -> idx 0
                else:
                    bone_idx = 0

                skel_idx = rng.choice([0, 1, 2, -1])
                map_entries = [rng.randint(-300, 300) & 0xFFFF for _ in range(cnt + 2)]
                q = [rand_f32(rng, 2.0) for _ in range(4)]
                t = [rand_f32(rng, 100.0) for _ in range(3)]
                init_mat[0] = struct.pack("<12f", *[rand_f32(rng, 10.0) for _ in range(12)])

                # Self layout: +0x08=cnt(u32), +0x10=map_va(u64), +0x28=mdl_va(u64), +0x30=skel_idx(i16)
                self_buf = bytearray(0x40)
                struct.pack_into("<I", self_buf, 0x08, cnt)
                struct.pack_into("<Q", self_buf, 0x10, map_va)
                struct.pack_into("<Q", self_buf, 0x28, mdl_va)
                struct.pack_into("<h", self_buf, 0x30, skel_idx)

                mdl_buf = bytearray(0x48)
                struct.pack_into("<Q", mdl_buf, 0x38, arr_va + 0x40)  # offset so skel_idx=-1 stays in heap!

                arr_buf = bytearray(0x80)
                struct.pack_into("<Q", arr_buf, 0x40 + skel_idx * 8, slot_va)

                vtbl_buf = bytearray(0x70)
                struct.pack_into("<Q", vtbl_buf, 0x60, VFN_60)

                writes = [
                    (self_va, bytes(self_buf)),
                    (src_va, struct.pack("<7f", *(q + t))),
                    (map_va, struct.pack(f"<{len(map_entries)}H", *map_entries)),
                    (mdl_va, bytes(mdl_buf)),
                    (arr_va, bytes(arr_buf)),
                    (slot_va, struct.pack("<Q", obj_va)),
                    (obj_va, struct.pack("<Q", vtbl_va)),
                    (vtbl_va, bytes(vtbl_buf)),
                ]
                h.run_pair(0x02F56D70, [self_va, src_va, bone_idx, w3, w4], writes, stubs, [])
                total += 1

    print(f"      PASS: 0x02f56d70 ({total} cases across all 4 rot/trans modes) — 0-ULP bit-exact!")


# ============================================================================
# Test 4: hclMeshBoneDeformOperator (0x0318a380)
# ============================================================================

def test_mesh_bone_deform(h: Harness, rng: random.Random):
    print("[3/6] Testing 0x0318a380 (hclMeshBoneDeformOperator)...")
    TLS_GET = 0x02F86E40
    TICK_PLT = 0x0320E420

    ms_ptr = [0]
    tick_ctr = [0x1000]
    def tls_stub(side, log, gx, sx, rd, wr):
        sx(0, ms_ptr[0])

    def tick_stub(side, log, gx, sx, rd, wr):
        tick_ctr[0] += 7
        sx(0, tick_ctr[0])

    stubs = {TLS_GET: tls_stub, TICK_PLT: tick_stub}

    self_va  = HEAP_BASE + 0x100
    mesh_va  = HEAP_BASE + 0x200
    xform_va = HEAP_BASE + 0x300
    ms_va    = HEAP_BASE + 0x400
    ms_buf   = HEAP_BASE + 0x500
    tri_va   = HEAP_BASE + 0x1000
    pos_va   = HEAP_BASE + 0x2000
    rest_va  = HEAP_BASE + 0x4000
    pair_va  = HEAP_BASE + 0x6000
    out_va   = HEAP_BASE + 0x8000

    total = 0
    for mode in ("early_zero_mesh38", "zero_count", "neg_count", "ms_null", "ms_disabled", "ms_active", "degenerate"):
        trials = 1 if mode in ("early_zero_mesh38", "zero_count", "neg_count") else 10
        for _ in range(trials):
            tick_ctr[0] = 0x55550000
            n_verts = 32
            n_tris = 24
            if mode == "zero_count":
                n_bones = 0
            elif mode == "neg_count":
                n_bones = -3
            else:
                n_bones = rng.randint(1, 20)

            mesh38 = 0 if mode == "early_zero_mesh38" else n_tris
            ms_ptr[0] = 0 if mode == "ms_null" else ms_va
            ms_end = (ms_buf + 0x200) if mode == "ms_active" else ms_buf

            # Vertices (vec4)
            verts = bytearray()
            for v in range(n_verts):
                if mode == "degenerate" and v < 6:
                    # Collinear / identical vertices to trigger dot <= 0.0f
                    verts += struct.pack("<4f", 1.0, 2.0, 3.0, 1.0)
                else:
                    verts += struct.pack("<4f", rand_f32(rng, 10.0), rand_f32(rng, 10.0), rand_f32(rng, 10.0), rand_f32(rng, 2.0))

            # Triangles (3 x u16 each = 6 bytes)
            tris = bytearray()
            for t in range(n_tris):
                if mode == "degenerate" and t < 4:
                    tris += struct.pack("<3H", 0, 1, 2)
                else:
                    tris += struct.pack("<3H", rng.randint(0, n_verts - 1), rng.randint(0, n_verts - 1), rng.randint(0, n_verts - 1))

            # Pairs (u16 bone_byte_off, u16 tri_byte_off) and rest frames (64 bytes each)
            pairs = bytearray()
            rests = bytearray()
            for b in range(max(0, n_bones)):
                pairs += struct.pack("<HH", b * 64, rng.randint(0, n_tris - 1) * 6)
                rests += pack_mat4(rng, 2.0)

            self_buf = bytearray(0x70)
            struct.pack_into("<Q", self_buf, 0x50, pair_va)
            struct.pack_into("<i", self_buf, 0x58, n_bones)
            struct.pack_into("<Q", self_buf, 0x60, rest_va)

            mesh_buf = bytearray(0x40)
            struct.pack_into("<Q", mesh_buf, 0x18, pos_va)
            struct.pack_into("<Q", mesh_buf, 0x30, tri_va)
            struct.pack_into("<I", mesh_buf, 0x38, mesh38)

            xform_buf = bytearray(0x28)
            struct.pack_into("<Q", xform_buf, 0x18, out_va)

            writes = [
                (self_va, bytes(self_buf)),
                (mesh_va, bytes(mesh_buf)),
                (xform_va, bytes(xform_buf)),
                (ms_va, struct.pack("<QQQ", ms_buf, ms_buf, ms_end)),
                (tri_va, bytes(tris)),
                (pos_va, bytes(verts)),
                (pair_va, bytes(pairs)),
                (rest_va, bytes(rests)),
                (out_va, b"\xCD" * (max(1, n_bones) * 64)),
                (0x04AA4F98, struct.pack("<QQQ", 0, 0, 0)),
            ]
            # Note: reset tick_ctr cleanly on both runs by using side-independent counter!
            tick_by_side = {"uc": 0x55550000, "c": 0x55550000}
            def tick_stub_sync(side, log, gx, sx, rd, wr):
                tick_by_side[side] += 7
                sx(0, tick_by_side[side])
            stubs[TICK_PLT] = tick_stub_sync

            h.run_pair(
                0x0318A380,
                [self_va, mesh_va, xform_va],
                writes,
                stubs,
                [(out_va, max(1, n_bones) * 64), (ms_va, 0x18), (ms_buf, 0x100)],
            )
            total += 1

    print(f"      PASS: 0x0318a380 ({total} cases incl. degenerate triangles & active monitor) — 0-ULP bit-exact!")


# ============================================================================
# Test 5: hclBoneSpaceSkinPOperator (0x030a3dd0)
# ============================================================================

def test_bone_space_skin_p(h: Harness, rng: random.Random):
    print("[4/6] Testing 0x030a3dd0 (hclBoneSpaceSkinPOperator)...")
    TLS_GET    = 0x02F86E40
    LIFO_ALLOC = 0x02F84270
    LIFO_FREE  = 0x02F846E0
    TICK_PLT   = 0x0320E420

    self_va   = HEAP_BASE + 0x100
    xform_va  = HEAP_BASE + 0x200
    mesh_va   = HEAP_BASE + 0x300
    lifo_va   = HEAP_BASE + 0x500
    ms_va     = HEAP_BASE + 0x600
    ms_buf    = HEAP_BASE + 0x700
    slab_va   = HEAP_BASE + 0x1000
    slow_va   = HEAP_BASE + 0x5000
    bones_va  = HEAP_BASE + 0x8000
    used_va   = HEAP_BASE + 0xA000
    c4_va     = HEAP_BASE + 0xB000
    c3_va     = HEAP_BASE + 0xC000
    c2_va     = HEAP_BASE + 0xD000
    c1_va     = HEAP_BASE + 0xE000
    types_va  = HEAP_BASE + 0xF000
    lp_va     = HEAP_BASE + 0x10000
    out_va    = HEAP_BASE + 0x18000

    total = 0
    # Cover ALL 4 outer modes (has_primary x write_vec4) x bone modes x LIFO fast/slow/tls-fallback x monitor
    configs = [
        # (has_primary, write_vec4, used_bones_mode, lifo_mode, ms_mode, num_chunks)
        (1, 1, "used",   "fast",     "null",     10),
        (1, 0, "used",   "fast",     "null",     10),
        (0, 1, "used",   "fast",     "null",     10),
        (0, 0, "used",   "fast",     "null",     10),
        (1, 1, "linear", "fast",     "active",   12),
        (1, 0, "linear", "slow_max", "disabled", 12),
        (0, 1, "neg",    "slow_end", "null",     10),
        (0, 0, "linear", "first_eq", "null",     10),
        (1, 1, "used",   "tls_fb",   "null",     8),
        (1, 1, "zero",   "fast",     "active",   0),
        (0, 0, "used",   "fast",     "null",     0),
    ]

    for has_primary, write_vec4, bone_mode, lifo_mode, ms_mode, num_chunks in configs:
        for trial in range(3 if num_chunks > 0 else 1):
            n_src_bones = 20
            if bone_mode == "used":
                used_cnt = rng.randint(6, 14)
                n_active_bones = used_cnt
            elif bone_mode == "linear":
                used_cnt = 0
                n_active_bones = n_src_bones
            elif bone_mode == "neg":
                used_cnt = -1
                n_active_bones = n_src_bones
            else:
                used_cnt = 0
                n_src_bones = 0
                n_active_bones = 0

            n_verts = 256
            stride = 16 if write_vec4 else rng.choice([12, 16, 20, 24])

            # Build chunks covering ALL types 0, 1, 2, 3 plus invalid skip types 4 & 99!
            ctypes_list = []
            if num_chunks > 0:
                base_seq = [0, 1, 2, 3, 4, 0, 1, 2, 3, 99]
                ctypes_list = (base_seq + [rng.randint(0, 3) for _ in range(max(0, num_chunks - len(base_seq)))])[:num_chunks]

            c4_data = bytearray()
            c3_data = bytearray()
            c2_data = bytearray()
            c1_data = bytearray()
            lp_data = bytearray()

            for ct in ctypes_list:
                if ct == 0:  # 4 verts x 4 bones, stride 0x30
                    vs = [rng.randint(0, n_verts - 1) for _ in range(4)]
                    bs = [rng.randint(0, n_active_bones - 1) for _ in range(16)]
                    c4_data += struct.pack("<4H16H4H", *(vs + bs + [0, 0, 0, 0]))
                    lp_data += struct.pack("<64f", *[rand_f32(rng, 2.0) for _ in range(64)])
                elif ct == 1:  # 5 verts x 3 bones, stride 0x30
                    vs = [rng.randint(0, n_verts - 1) for _ in range(5)]
                    bs = [rng.randint(0, n_active_bones - 1) for _ in range(15)]
                    c3_data += struct.pack("<5H15H4H", *(vs + bs + [0, 0, 0, 0]))
                    # 15 vec4s + 1 padding vec4 = 0x100
                    lp_data += struct.pack("<64f", *[rand_f32(rng, 2.0) for _ in range(64)])
                elif ct == 2:  # 8 verts x 2 bones, stride 0x30
                    vs = [rng.randint(0, n_verts - 1) for _ in range(8)]
                    bs = [rng.randint(0, n_active_bones - 1) for _ in range(16)]
                    c2_data += struct.pack("<8H16H", *(vs + bs))
                    lp_data += struct.pack("<64f", *[rand_f32(rng, 2.0) for _ in range(64)])
                elif ct == 3:  # 16 verts x 1 bone, stride 0x40
                    vs = [rng.randint(0, n_verts - 1) for _ in range(16)]
                    bs = [rng.randint(0, n_active_bones - 1) for _ in range(16)]
                    c1_data += struct.pack("<16H16H", *(vs + bs))
                    lp_data += struct.pack("<64f", *[rand_f32(rng, 2.0) for _ in range(64)])
                # ct > 3: skip!

            # Bone transforms & used indices
            src_bones = b"".join(pack_mat4(rng, 2.0) for _ in range(max(1, n_src_bones)))
            used_indices = struct.pack(f"<{max(1, used_cnt)}H", *[rng.randint(0, n_src_bones - 1) for _ in range(max(1, used_cnt))]) if used_cnt > 0 else b"\x00\x00"

            # LIFO allocator state
            slab_cur = slab_va + 0x80
            slab_max = 0x40 if lifo_mode == "slow_max" else 0x4000
            slab_end = (slab_cur + 0x40) if lifo_mode == "slow_end" else (slab_va + 0x3800)
            slab_first = slab_cur if lifo_mode == "first_eq" else slab_va
            lifo_buf = bytearray(0x40)
            struct.pack_into("<QQQQ", lifo_buf, 0x10, slab_max, slab_cur, slab_end, slab_first)

            # self struct
            self_buf = bytearray(0xE0)
            struct.pack_into("<Q", self_buf, 0x48, used_va)
            struct.pack_into("<i", self_buf, 0x50, used_cnt)
            struct.pack_into("<Q", self_buf, 0x60, c4_va)
            struct.pack_into("<Q", self_buf, 0x70, c3_va)
            struct.pack_into("<Q", self_buf, 0x80, c2_va)
            struct.pack_into("<Q", self_buf, 0x90, c1_va)
            struct.pack_into("<Q", self_buf, 0xA0, types_va)
            struct.pack_into("<i", self_buf, 0xA8, num_chunks)
            struct.pack_into("<Q", self_buf, 0xB8, lp_va if has_primary else 0)
            struct.pack_into("<i", self_buf, 0xC0, 1 if has_primary else 0)
            struct.pack_into("<Q", self_buf, 0xC8, 0 if has_primary else lp_va)

            xform_buf = bytearray(0x30)
            struct.pack_into("<Q", xform_buf, 0x18, bones_va)
            struct.pack_into("<I", xform_buf, 0x20, n_src_bones)

            mesh_buf = bytearray(0x120)
            struct.pack_into("<Q", mesh_buf, 0x18, out_va)
            mesh_buf[0x24] = stride
            struct.pack_into("<I", mesh_buf, 0x28, write_vec4 | (rng.randint(0, 0xFF) << 1))
            mesh_buf[0xD0:0x110] = pack_mat4(rng, 2.0)

            ms_end = (ms_buf + 0x300) if ms_mode == "active" else ms_buf
            tick_by_side = {"uc": 0x90000000, "c": 0x90000000}

            def tls_stub(side, log, gx, sx, rd, wr):
                key = gx(0) & 0xFFFF
                if key == 0x11:  # monitor stream key
                    sx(0, 0 if ms_mode == "null" else ms_va)
                elif key == 0x22:  # lifo key
                    sx(0, 0 if lifo_mode == "tls_fb" else lifo_va)
                else:
                    sx(0, 0)

            def lifo_alloc_stub(side, log, gx, sx, rd, wr):
                log.append(("lifo_alloc", gx(0), gx(1)))
                sx(0, slow_va)

            def lifo_free_stub(side, log, gx, sx, rd, wr):
                log.append(("lifo_free", gx(0), gx(1), gx(2)))

            def tick_stub(side, log, gx, sx, rd, wr):
                tick_by_side[side] += 13
                sx(0, tick_by_side[side])

            stubs = {
                TLS_GET: tls_stub,
                LIFO_ALLOC: lifo_alloc_stub,
                LIFO_FREE: lifo_free_stub,
                TICK_PLT: tick_stub,
            }

            writes = [
                (0x04AA4F90, struct.pack("<H", 0x11)),  # monitor stream TLS key
                (0x04AA3F40, struct.pack("<H", 0x22)),  # LIFO TLS key
                (0x04AA3F48, struct.pack("<Q", lifo_va)),  # LIFO fallback ptr
                (0x04AA4F98, struct.pack("<QQQ", 0, 0, 0)),
                (self_va, bytes(self_buf)),
                (xform_va, bytes(xform_buf)),
                (mesh_va, bytes(mesh_buf)),
                (lifo_va, bytes(lifo_buf)),
                (ms_va, struct.pack("<QQQ", ms_buf, ms_buf, ms_end)),
                (bones_va, src_bones),
                (used_va, used_indices),
                (c4_va, bytes(c4_data)),
                (c3_va, bytes(c3_data)),
                (c2_va, bytes(c2_data)),
                (c1_va, bytes(c1_data)),
                (types_va, bytes(ctypes_list)),
                (lp_va, bytes(lp_data)),
                (out_va, b"\xEE" * (n_verts * stride + 32)),
            ]

            h.run_pair(
                0x030A3DD0,
                [self_va, xform_va, mesh_va],
                writes,
                stubs,
                [(out_va, n_verts * stride + 32), (lifo_va, 0x30), (ms_va, 0x18), (ms_buf, 0x100)],
                heap_len=0x28000,
            )
            total += 1

    print(f"      PASS: 0x030a3dd0 ({total} cases across all 4 modes, all chunk types & LIFO paths) — 0-ULP bit-exact!")


# ============================================================================
# Test 6: hclObjectSpaceSkinPOperator (0x030b2120) — runs REAL 0x030a0a50 & 0x0309fa40!
# ============================================================================

def test_object_space_skin_p(h: Harness, rng: random.Random):
    print("[5/6] Testing 0x030b2120 (hclObjectSpaceSkinPOperator, REAL 0x030a0a50 & 0x0309fa40)...")
    TLS_GET    = 0x02F86E40
    LIFO_ALLOC = 0x02F84270
    LIFO_FREE  = 0x02F846E0
    TICK_PLT   = 0x0320E420
    REAL_PREP  = {0x030A0A50, 0x0309FA40}

    self_va   = HEAP_BASE + 0x100
    xform_va  = HEAP_BASE + 0x300
    mesh_va   = HEAP_BASE + 0x400
    lifo_va   = HEAP_BASE + 0x600
    ms_va     = HEAP_BASE + 0x700
    ms_buf    = HEAP_BASE + 0x800
    slab_va   = HEAP_BASE + 0x1000
    slow_va   = HEAP_BASE + 0x5000
    bones_va  = HEAP_BASE + 0x8000
    invb_va   = HEAP_BASE + 0xA000
    used_va   = HEAP_BASE + 0xC000
    c8_va     = HEAP_BASE + 0xD000
    c7_va     = HEAP_BASE + 0xE000
    c6_va     = HEAP_BASE + 0xF000
    c5_va     = HEAP_BASE + 0x10000
    c4_va     = HEAP_BASE + 0x11000
    c3_va     = HEAP_BASE + 0x12000
    c2_va     = HEAP_BASE + 0x13000
    c1_va     = HEAP_BASE + 0x14000
    types_va  = HEAP_BASE + 0x15000
    lp_va     = HEAP_BASE + 0x16000
    out_va    = HEAP_BASE + 0x20000

    total = 0
    # Cover ALL 4 outer modes (packed/unpacked x vec4/vec3) x usedBones/allBones x <16 / >=16 bones x LIFO x monitor
    configs = [
        # (is_packed, write_vec4, bone_mode, n_bones, lifo_mode, ms_mode, include_all_chunks)
        (1, 1, "used",   20, "fast",     "null",   True),
        (1, 0, "used",   19, "fast",     "null",   True),
        (0, 1, "used",   17, "fast",     "null",   True),
        (0, 0, "used",   16, "fast",     "null",   True),
        (1, 1, "linear", 20, "fast",     "active", True),
        (1, 0, "linear", 12, "slow_max", "null",   True),
        (0, 1, "linear", 18, "slow_end", "null",   True),
        (0, 0, "linear",  9, "first_eq", "null",   True),
        (1, 1, "used",   10, "tls_fb",   "null",   True),
        (1, 1, "zero",    0, "fast",     "active", False),
        (0, 0, "used",    8, "fast",     "null",   False),
    ]

    for is_packed, write_vec4, bone_mode, n_bones_cfg, lifo_mode, ms_mode, include_all in configs:
        for trial in range(2 if include_all else 1):
            n_src_bones = max(n_bones_cfg, 24) if bone_mode != "zero" else 0
            if bone_mode == "used":
                used_cnt = n_bones_cfg
                n_active_bones = used_cnt
            elif bone_mode == "linear":
                used_cnt = 0
                n_src_bones = n_bones_cfg
                n_active_bones = n_src_bones
            else:
                used_cnt = 0
                n_src_bones = 0
                n_active_bones = 0

            n_verts = 320
            stride = 16 if write_vec4 else rng.choice([12, 16, 20, 24])

            # Cover ALL 9+ chunk types: 0,1,2,3,4(skip),5,6,7,8,9(skip),255(skip)!
            if include_all:
                ctypes_list = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 255, 5, 0, 3]
            else:
                ctypes_list = []

            c8_data, c7_data, c6_data, c5_data = bytearray(), bytearray(), bytearray(), bytearray()
            c4_data, c3_data, c2_data, c1_data = bytearray(), bytearray(), bytearray(), bytearray()
            lp_data = bytearray()

            for ct in ctypes_list:
                if ct in (0, 1, 2, 3, 5, 6, 7, 8):
                    # 16 positions (packed: 8B each = 0x80; unpacked: 16B each = 0x100)
                    for _ in range(16):
                        if is_packed:
                            lp_data += pack_packed_pos(rng)
                        else:
                            lp_data += struct.pack("<4f", rand_f32(rng, 3.0), rand_f32(rng, 3.0), rand_f32(rng, 3.0), 1.0)
                    vs = [rng.randint(0, n_verts - 1) for _ in range(16)]
                    if ct == 0:  # 4 bones, u8 w, stride 0xe0
                        bs = [rng.randint(0, n_active_bones - 1) for _ in range(16 * 4)]
                        ws = [rng.randint(0, 255) for _ in range(16 * 4)]
                        c4_data += struct.pack("<16H64H64B", *(vs + bs + ws))
                    elif ct == 1:  # 3 bones, u8 w, stride 0xb0
                        bs = [rng.randint(0, n_active_bones - 1) for _ in range(16 * 3)]
                        ws = [rng.randint(0, 255) for _ in range(16 * 3)]
                        c3_data += struct.pack("<16H48H48B", *(vs + bs + ws))
                    elif ct == 2:  # 2 bones, u8 w, stride 0x80
                        bs = [rng.randint(0, n_active_bones - 1) for _ in range(16 * 2)]
                        ws = [rng.randint(0, 255) for _ in range(16 * 2)]
                        c2_data += struct.pack("<16H32H32B", *(vs + bs + ws))
                    elif ct == 3:  # 1 bone, no w, stride 0x40
                        bs = [rng.randint(0, n_active_bones - 1) for _ in range(16)]
                        c1_data += struct.pack("<16H16H", *(vs + bs))
                    elif ct == 5:  # 8 bones, u16 w, stride 0x220
                        bs = [rng.randint(0, n_active_bones - 1) for _ in range(16 * 8)]
                        ws = [rng.randint(0, 65535) for _ in range(16 * 8)]
                        c8_data += struct.pack("<16H128H128H", *(vs + bs + ws))
                    elif ct == 6:  # 7 bones, u16 w, stride 0x1e0
                        bs = [rng.randint(0, n_active_bones - 1) for _ in range(16 * 7)]
                        ws = [rng.randint(0, 65535) for _ in range(16 * 7)]
                        c7_data += struct.pack("<16H112H112H", *(vs + bs + ws))
                    elif ct == 7:  # 6 bones, u16 w, stride 0x1a0
                        bs = [rng.randint(0, n_active_bones - 1) for _ in range(16 * 6)]
                        ws = [rng.randint(0, 65535) for _ in range(16 * 6)]
                        c6_data += struct.pack("<16H96H96H", *(vs + bs + ws))
                    elif ct == 8:  # 5 bones, u16 w, stride 0x160
                        bs = [rng.randint(0, n_active_bones - 1) for _ in range(16 * 5)]
                        ws = [rng.randint(0, 65535) for _ in range(16 * 5)]
                        c5_data += struct.pack("<16H80H80H", *(vs + bs + ws))

            src_bones = b"".join(pack_mat4(rng, 2.0) for _ in range(max(1, n_src_bones)))
            inv_binds = b"".join(pack_mat4(rng, 2.0) for _ in range(max(1, n_active_bones)))
            used_indices = struct.pack(f"<{max(1, used_cnt)}H", *[rng.randint(0, n_src_bones - 1) for _ in range(max(1, used_cnt))]) if used_cnt > 0 else b"\x00\x00"

            slab_cur = slab_va + 0x80
            slab_max = 0x40 if lifo_mode == "slow_max" else 0x4000
            slab_end = (slab_cur + 0x40) if lifo_mode == "slow_end" else (slab_va + 0x3800)
            slab_first = slab_cur if lifo_mode == "first_eq" else slab_va
            lifo_buf = bytearray(0x40)
            struct.pack_into("<QQQQ", lifo_buf, 0x10, slab_max, slab_cur, slab_end, slab_first)

            self_buf = bytearray(0x130)
            struct.pack_into("<Q", self_buf, 0x48, invb_va)
            struct.pack_into("<Q", self_buf, 0x58, used_va)
            struct.pack_into("<i", self_buf, 0x60, used_cnt)
            struct.pack_into("<Q", self_buf, 0x70, c8_va)
            struct.pack_into("<Q", self_buf, 0x80, c7_va)
            struct.pack_into("<Q", self_buf, 0x90, c6_va)
            struct.pack_into("<Q", self_buf, 0xA0, c5_va)
            struct.pack_into("<Q", self_buf, 0xB0, c4_va)
            struct.pack_into("<Q", self_buf, 0xC0, c3_va)
            struct.pack_into("<Q", self_buf, 0xD0, c2_va)
            struct.pack_into("<Q", self_buf, 0xE0, c1_va)
            struct.pack_into("<Q", self_buf, 0xF0, types_va)
            struct.pack_into("<i", self_buf, 0xF8, len(ctypes_list))
            struct.pack_into("<Q", self_buf, 0x108, lp_va if is_packed else 0)
            struct.pack_into("<i", self_buf, 0x110, 1 if is_packed else 0)
            struct.pack_into("<Q", self_buf, 0x118, 0 if is_packed else lp_va)

            xform_buf = bytearray(0x30)
            struct.pack_into("<Q", xform_buf, 0x18, bones_va)
            struct.pack_into("<I", xform_buf, 0x20, n_src_bones)

            mesh_buf = bytearray(0x120)
            struct.pack_into("<Q", mesh_buf, 0x18, out_va)
            mesh_buf[0x24] = stride
            struct.pack_into("<I", mesh_buf, 0x28, write_vec4 | (rng.randint(0, 0xFF) << 1))
            mesh_buf[0xD0:0x110] = pack_mat4(rng, 2.0)

            ms_end = (ms_buf + 0x300) if ms_mode == "active" else ms_buf
            tick_by_side = {"uc": 0xA0000000, "c": 0xA0000000}

            def tls_stub(side, log, gx, sx, rd, wr):
                key = gx(0) & 0xFFFF
                if key == 0x11:
                    sx(0, 0 if ms_mode == "null" else ms_va)
                elif key == 0x22:
                    sx(0, 0 if lifo_mode == "tls_fb" else lifo_va)
                else:
                    sx(0, 0)

            def lifo_alloc_stub(side, log, gx, sx, rd, wr):
                log.append(("lifo_alloc", gx(0), gx(1)))
                sx(0, slow_va)

            def lifo_free_stub(side, log, gx, sx, rd, wr):
                log.append(("lifo_free", gx(0), gx(1), gx(2)))

            def tick_stub(side, log, gx, sx, rd, wr):
                tick_by_side[side] += 19
                sx(0, tick_by_side[side])

            stubs = {
                TLS_GET: tls_stub,
                LIFO_ALLOC: lifo_alloc_stub,
                LIFO_FREE: lifo_free_stub,
                TICK_PLT: tick_stub,
            }

            writes = [
                (0x04AA4F90, struct.pack("<H", 0x11)),
                (0x04AA3F40, struct.pack("<H", 0x22)),
                (0x04AA3F48, struct.pack("<Q", lifo_va)),
                (0x04AA4F98, struct.pack("<QQQ", 0, 0, 0)),
                (self_va, bytes(self_buf)),
                (xform_va, bytes(xform_buf)),
                (mesh_va, bytes(mesh_buf)),
                (lifo_va, bytes(lifo_buf)),
                (ms_va, struct.pack("<QQQ", ms_buf, ms_buf, ms_end)),
                (bones_va, src_bones),
                (invb_va, inv_binds),
                (used_va, used_indices),
                (c8_va, bytes(c8_data)),
                (c7_va, bytes(c7_data)),
                (c6_va, bytes(c6_data)),
                (c5_va, bytes(c5_data)),
                (c4_va, bytes(c4_data)),
                (c3_va, bytes(c3_data)),
                (c2_va, bytes(c2_data)),
                (c1_va, bytes(c1_data)),
                (types_va, bytes(ctypes_list)),
                (lp_va, bytes(lp_data)),
                (out_va, b"\xDD" * (n_verts * stride + 32)),
            ]

            h.run_pair(
                0x030B2120,
                [self_va, xform_va, mesh_va],
                writes,
                stubs,
                [(out_va, n_verts * stride + 32), (lifo_va, 0x30), (ms_va, 0x18), (ms_buf, 0x100)],
                real_callees=REAL_PREP,
                heap_len=0x30000,
            )
            total += 1

    print(f"      PASS: 0x030b2120 ({total} cases across all 4 modes, all 9+ chunk types & REAL 30a0a50/309fa40) — 0-ULP bit-exact!")


def test_registration(lib: ctypes.CDLL):
    print("[6/6] Checking registration table entries...")
    expected = [
        0x02FB7D70,
        0x02FB7DE0,
        0x02F56D70,
        0x0318A380,
        0x030A3DD0,
        0x030B2120,
    ]
    n = lib.test_t13_count()
    got = [lib.test_t13_pc(i) for i in range(n)]
    assert got == expected, f"Registration mismatch: got {[hex(x) for x in got]}, expected {[hex(x) for x in expected]}"
    print(f"      PASS: {n} entries registered: {', '.join(f'0x{x:08x}' for x in got)}")


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert main_nso.exists(), f"main NSO not found at {main_nso}"

    with tempfile.TemporaryDirectory(prefix="t13_hk_test_") as td:
        lib = compile_host_lib(Path(td))
        h = Harness(main_nso, lib)
        rng = random.Random(20261129)

        test_timer_begin_end(h, rng)
        test_quat_mat_bone(h, rng)
        test_mesh_bone_deform(h, rng)
        test_bone_space_skin_p(h, rng)
        test_object_space_skin_p(h, rng)
        test_registration(lib)

    print("\nALL TIER-13 HAVOK CLOTH & hkMonitorStream TESTS PASSED (100% 0-ULP BIT-EXACT)!")


if __name__ == "__main__":
    main()
