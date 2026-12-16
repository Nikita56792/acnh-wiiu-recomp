#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for Wave L Eng 5:
  - runtime/hle/game_hot_hle_t48_wave_l_nonamc.c (all 18 registered PCs across Groups 1-4)
  - runtime/hle/game_hot_hle_t21_island.c (0x02155650 per-core NSO RTTI cache)
  - runtime/hle/game_hot_hle_t20_hot.c (0x02b59150 LayoutTP/DialogTP grp>=2 tag memoization)
  - runtime/hle/game_hot_hle_t14_wait.c, t11_wk.c, t28_world_hot.c Wave L contracts & SaveMgr guard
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

HARNESS_T48_C = r"""
#include <stdint.h>
#include <stddef.h>
#include "cpu.h"
#include "game_hot_hle.h"

extern const GameHotHleEntry *game_hot_hle_t48_wave_l_nonamc_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t48_count(void) {
    uint32_t n = 0;
    game_hot_hle_t48_wave_l_nonamc_entries(&n);
    return n;
}

uint32_t test_t48_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t48_wave_l_nonamc_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t48_wave_l_nonamc_entries(&n);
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


def compile_t48_lib(tmp_dir: Path) -> ctypes.CDLL:
    harness_c = tmp_dir / "harness_t48.c"
    harness_c.write_text(HARNESS_T48_C)
    lib_path = tmp_dir / "libt48_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t48_wave_l_nonamc.c"),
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
    lib.test_t48_count.restype = ctypes.c_uint32
    lib.test_t48_pc.argtypes = [ctypes.c_uint32]
    lib.test_t48_pc.restype = ctypes.c_uint32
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
    UC_ARM64_REG_X8,
]
UC_QREGS = [UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2, UC_ARM64_REG_Q3]
UC_CALLEE_SAVED = [
    UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
    UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
    UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
]
UC_Q_CALLEE_SAVED = [
    UC_ARM64_REG_Q8, UC_ARM64_REG_Q9, UC_ARM64_REG_Q10, UC_ARM64_REG_Q11,
    UC_ARM64_REG_Q12, UC_ARM64_REG_Q13, UC_ARM64_REG_Q14, UC_ARM64_REG_Q15,
]


def f32_u32(f: float) -> int:
    return struct.unpack("<I", struct.pack("<f", f))[0]


def u32_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


def q_from_f32(f: float) -> int:
    return f32_u32(f)


class DiffRunner:
    def __init__(self, nso_bytes: bytes, nso_sz: int, lib: ctypes.CDLL):
        self.nso_bytes = nso_bytes
        self.nso_sz = nso_sz
        self.lib = lib
        self.arena = (ctypes.c_uint8 * ARENA_SIZE)()
        self.arena_ptr = ctypes.addressof(self.arena)
        ctypes.memmove(self.arena_ptr + MAIN_BASE, nso_bytes, len(nso_bytes))
        self.uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.uc.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
        self.uc.mem_write(RET_LR, ARM64_RET_INSN)
        for off in range(0, 0x10000, 4):
            self.uc.mem_write(STUB_BASE + off, ARM64_RET_INSN)
        self.uc.mem_map(MAIN_BASE, nso_sz, UC_PROT_ALL)
        self.uc.mem_write(MAIN_BASE, nso_bytes)
        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)
        self.tested_pcs: set[int] = set()
        self.total_cases = 0

    def rd64_nso(self, va: int) -> int:
        return struct.unpack_from("<Q", self.nso_bytes, va - MAIN_BASE)[0]

    def rd32_nso(self, va: int) -> int:
        return struct.unpack_from("<I", self.nso_bytes, va - MAIN_BASE)[0]

    def run_case(
        self,
        pc: int,
        regs: dict[int, int] | None = None,
        qregs: dict[int, int] | None = None,
        mem_init: dict[int, bytes] | None = None,
        stubs: dict[int, callable] | None = None,
        watch_mem: list[tuple[int, int]] | None = None,
        check_ret: str = "x0",
        label: str = "",
    ):
        """Run both Unicorn ARM64 and host C HLE on identical initial state and assert 0-ULP parity.
        Each stub callback has signature: stub(is_uc, read_fn, write_fn, get_x, set_x, get_s, set_s, log)
        """
        self.tested_pcs.add(pc)
        self.total_cases += 1
        regs = regs or {}
        qregs = qregs or {}
        mem_init = mem_init or {}
        stubs = stubs or {}
        watch_mem = watch_mem or []

        # Clean stack + active heap ranges
        zero_stack = b"\x00" * 0x4000
        sp_top = STACK_BASE + STACK_SIZE - 0x4000
        self.uc.mem_write(sp_top, zero_stack)
        ctypes.memset(self.arena_ptr + sp_top, 0, len(zero_stack))

        # Apply mem_init to BOTH Unicorn and C arena
        saved_nso_writes: list[tuple[int, bytes]] = []
        for va, data in mem_init.items():
            if MAIN_BASE <= va < MAIN_BASE + self.nso_sz:
                orig = bytes(self.nso_bytes[va - MAIN_BASE : va - MAIN_BASE + len(data)])
                saved_nso_writes.append((va, orig))
            self.uc.mem_write(va, data)
            ctypes.memmove(self.arena_ptr + va, data, len(data))

        try:
            # --- 1. Run Unicorn ---
            uc_log: list = []
            sp0 = STACK_BASE + STACK_SIZE - 0x800
            for i, ur in enumerate(UC_XREGS):
                self.uc.reg_write(ur, regs.get(i, 0))
            for i, qr in enumerate(UC_QREGS):
                self.uc.reg_write(qr, qregs.get(i, 0))
            for idx, ur in enumerate(UC_CALLEE_SAVED):
                self.uc.reg_write(ur, 0x1111000000000000 + (idx + 19))
            self.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
            for idx, qr in enumerate(UC_Q_CALLEE_SAVED):
                self.uc.reg_write(qr, 0x2222000000000000 + (idx + 8))
            self.uc.reg_write(UC_ARM64_REG_SP, sp0)

            hooks = []
            if stubs:
                def make_uc_hook(target_va, fn):
                    def _hk(uc, address, size, user_data):
                        def rd(a, n): return bytes(uc.mem_read(a, n))
                        def wr(a, b): uc.mem_write(a, b)
                        def gx(r):
                            if r == 30: return uc.reg_read(UC_ARM64_REG_X30)
                            return uc.reg_read(UC_XREGS[r])
                        def sx(r, v): uc.reg_write(UC_XREGS[r], v & 0xFFFFFFFFFFFFFFFF)
                        def gs(r): return u32_f32(uc.reg_read(UC_QREGS[r]) & 0xFFFFFFFF)
                        def ss(r, f): uc.reg_write(UC_QREGS[r], f32_u32(f))
                        fn(True, rd, wr, gx, sx, gs, ss, uc_log)
                        uc.reg_write(UC_ARM64_REG_PC, uc.reg_read(UC_ARM64_REG_X30))
                    return _hk
                for tgt, fn in stubs.items():
                    h = self.uc.hook_add(UC_HOOK_CODE, make_uc_hook(tgt, fn), begin=tgt, end=tgt)
                    hooks.append(h)

            try:
                self.uc.emu_start(pc, RET_LR, timeout=5_000_000, count=200_000)
            finally:
                for h in hooks:
                    self.uc.hook_del(h)

            uc_x0 = self.uc.reg_read(UC_ARM64_REG_X0)
            uc_s0 = self.uc.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF
            uc_mem = { (va, ln): bytes(self.uc.mem_read(va, ln)) for va, ln in watch_mem }

            # --- 2. Run C HLE ---
            c_log: list = []
            cpu = Cpu()
            cpu.mem = self.arena_ptr
            cpu.sp = sp0
            for i in range(9):
                cpu.x[i] = regs.get(i, 0)
            for i in range(4):
                struct.pack_into("<QQ", cpu.v[i].b, 0, qregs.get(i, 0) & 0xFFFFFFFFFFFFFFFF, (qregs.get(i, 0) >> 64) & 0xFFFFFFFFFFFFFFFF)
            for r in range(19, 30):
                cpu.x[r] = 0x1111000000000000 + r
            cpu.x[30] = RET_LR
            for r in range(8, 16):
                struct.pack_into("<QQ", cpu.v[r].b, 0, 0x2222000000000000 + r, 0)

            def c_guest_cb(cpu_ptr, addr):
                cc = cpu_ptr.contents
                if addr not in stubs:
                    raise AssertionError(f"[{label}] Unstubbed C guest_call to 0x{addr:08x}")
                def rd(a, n): return ctypes.string_at(self.arena_ptr + a, n)
                def wr(a, b): ctypes.memmove(self.arena_ptr + a, b, len(b))
                def gx(r): return cc.x[r]
                def sx(r, v): cc.x[r] = v & 0xFFFFFFFFFFFFFFFF
                def gs(r): return struct.unpack_from("<f", cc.v[r].b, 0)[0]
                def ss(r, f):
                    struct.pack_into("<I", cc.v[r].b, 0, f32_u32(f))
                    struct.pack_into("<III", cc.v[r].b, 4, 0, 0, 0)
                stubs[addr](False, rd, wr, gx, sx, gs, ss, c_log)

            cb_ref = GUEST_CALL_CB(c_guest_cb)
            self.lib.test_set_guest_callback(cb_ref)
            ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
            assert ok == 1, f"PC 0x{pc:08x} not found in T48 table"

            # Verify callee-saved registers & SP
            assert cpu.sp == sp0, f"[{label}] SP mismatch: 0x{cpu.sp:x} != 0x{sp0:x}"
            for r in range(19, 30):
                assert cpu.x[r] == 0x1111000000000000 + r, f"[{label}] x[{r}] clobbered"
            assert cpu.x[30] == RET_LR, f"[{label}] x[30] clobbered: 0x{cpu.x[30]:x}"
            for r in range(8, 16):
                lo, hi = struct.unpack_from("<QQ", cpu.v[r].b, 0)
                assert lo == 0x2222000000000000 + r and hi == 0, f"[{label}] v[{r}] clobbered"

            # Compare return value
            if check_ret == "x0":
                assert cpu.x[0] == uc_x0, f"[{label}] x0 mismatch: C=0x{cpu.x[0]:x} UC=0x{uc_x0:x}"
            elif check_ret == "w0":
                assert (cpu.x[0] & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), (
                    f"[{label}] w0 mismatch: C=0x{cpu.x[0] & 0xFFFFFFFF:x} UC=0x{uc_x0 & 0xFFFFFFFF:x}"
                )
            elif check_ret == "s0":
                c_s0 = struct.unpack_from("<I", cpu.v[0].b, 0)[0]
                assert c_s0 == uc_s0, f"[{label}] s0 mismatch: C=0x{c_s0:08x} UC=0x{uc_s0:08x}"

            # Compare call logs
            assert c_log == uc_log, f"[{label}] call log mismatch:\n  C : {c_log}\n  UC: {uc_log}"

            # Compare watched memory
            for va, ln in watch_mem:
                c_bytes = ctypes.string_at(self.arena_ptr + va, ln)
                if c_bytes != uc_mem[(va, ln)]:
                    # Find first differing byte
                    for off in range(ln):
                        if c_bytes[off] != uc_mem[(va, ln)][off]:
                            raise AssertionError(
                                f"[{label}] mem[0x{va:08x}+0x{off:x}] mismatch: "
                                f"C={c_bytes[off:off+16].hex()} UC={uc_mem[(va, ln)][off:off+16].hex()}"
                            )
        finally:
            # Restore any modified NSO bytes
            for va, orig in saved_nso_writes:
                self.uc.mem_write(va, orig)
                ctypes.memmove(self.arena_ptr + va, orig, len(orig))


# ============================================================================
# Group 1 — L3 FieldRenderCache Hot Leaves (0x015683a0, 0x0166c710)
# ============================================================================

def test_group1_l3(r: DiffRunner):
    # 1.1: 0x015683a0 (GridCoord10 -> GridCoord5; Unicorn runs REAL 0x0152b420/b430/b2f0!)
    src_va = HEAP_BASE + 0x100
    dst_va = HEAP_BASE + 0x200
    for idx, (tx, ty, null_dst) in enumerate([
        (0, 0, False), (1, 2, False), (-1, -1, False), (-5, 7, False),
        (123, -456, False), (0, -100, False), (10, 20, True),
    ]):
        r.run_case(
            0x015683a0,
            regs={0: src_va, 1: 0 if null_dst else dst_va},
            mem_init={
                src_va: struct.pack("<Qii", 0xdeadbeef, tx, ty),
                dst_va: b"\xaa" * 16,
            },
            watch_mem=[(dst_va, 16)],
            check_ret="none",
            label=f"015683a0[{idx}]",
        )

    # 1.2: 0x0166c710 (FieldRenderCache::calcWaterSplash)
    gmgr_slot = r.rd64_nso(0x042d0780)
    eff_slot  = r.rd64_nso(0x042d0f60)
    opt_slot  = r.rd64_nso(0x042e71b0)
    zvec_va   = r.rd64_nso(0x042d06b0)

    self_va  = HEAP_BASE + 0x1000
    coord_va = HEAP_BASE + 0x3000
    gmgr_va  = HEAP_BASE + 0x3100
    p70_va   = HEAP_BASE + 0x3300
    p50_va   = HEAP_BASE + 0x3500
    p78_va   = HEAP_BASE + 0x3800
    p40_va   = HEAP_BASE + 0x3a00
    vt540_va = HEAP_BASE + 0x4200
    min_f_va = HEAP_BASE + 0x4300
    eff_va   = HEAP_BASE + 0x4400
    opt_va   = HEAP_BASE + 0x5200
    f0_stub  = STUB_BASE + 0x100
    s18_stub = STUB_BASE + 0x120

    def test_c710_case(idx, frame, cf, d780_ret, b_dc, b_d8, pos80, ang78, p78_ptr, s2_ret,
                       p68_pos, h_ret, vx, vz, idx_init, f4_val, eff_found, has_opt):
        mem = {
            gmgr_slot: struct.pack("<Q", gmgr_va),
            eff_slot:  struct.pack("<Q", eff_va),
            opt_slot:  struct.pack("<Q", opt_va if has_opt else 0),
            zvec_va:   struct.pack("<fff", 1.0, 2.0, 3.0),
            gmgr_va + 0x50: struct.pack("<Q", p50_va),
            gmgr_va + 0x70: struct.pack("<Q", p70_va),
            gmgr_va + 0x78: struct.pack("<Q", p78_va if p78_ptr else 0),
            gmgr_va + 0x140: struct.pack("<i", frame),
            p70_va + 0xcf: bytes([cf]),
            p70_va + 0xf4: struct.pack("<f", f4_val),
            p50_va + 0x118: struct.pack("<Q", 0x06409999),
            p78_va + 0x50: struct.pack("<fff", 10.0, 20.0, 30.0),
            self_va: b"\x00" * 0x19a0,
            self_va + 0x40: struct.pack("<Q", p40_va),
            self_va + 0x1994: struct.pack("<i", idx_init),
            p40_va + 0x540: struct.pack("<Q", vt540_va),
            vt540_va + 0xf0: struct.pack("<Q", f0_stub),
            min_f_va: struct.pack("<f", 0.25),
            coord_va: struct.pack("<Qii", 0, 5, -3),
        }

        def st_171d780(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("171d780", gx(0), gx(5)))
            wr(gx(1), bytes([b_dc]))
            wr(gx(2), bytes([b_d8]))
            wr(gx(3), struct.pack("<fff", *pos80))
            wr(gx(4), struct.pack("<I", ang78))
            sx(0, d780_ret)

        def st_173cbd0(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("173cbd0", rd(gx(0), 12)))
            ss(0, 1.0); ss(1, 2.0); ss(2, s2_ret)

        def st_1568360(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("1568360", gx(0)))
            wr(gx(1), struct.pack("<fff", *p68_pos))

        def st_17263f0(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("17263f0", rd(gx(0), 12), gx(1)))
            ss(0, h_ret)

        def st_171dcd0(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("171dcd0", rd(gx(1), 12), gx(2)))
            wr(gx(0), struct.pack("<fff", vx, 0.0, vz))

        def st_sinf(is_uc, rd, wr, gx, sx, gs, ss, log):
            v = gs(0)
            res = float(math.sin(v))
            log.append(("sinf", f32_u32(v)))
            ss(0, res)

        def st_cosf(is_uc, rd, wr, gx, sx, gs, ss, log):
            v = gs(0)
            res = float(math.cos(v))
            log.append(("cosf", f32_u32(v)))
            ss(0, res)

        def st_atanf(is_uc, rd, wr, gx, sx, gs, ss, log):
            v = gs(0)
            res = float(math.atan(v))
            log.append(("atanf", f32_u32(v)))
            ss(0, res)

        f0_call_n = {True: 0, False: 0}
        def st_f0(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("vfn_f0", gx(0), f0_call_n[is_uc]))
            f0_call_n[is_uc] += 1
            sx(0, min_f_va)

        def st_29904f0(is_uc, rd, wr, gx, sx, gs, ss, log):
            s0 = struct.unpack("<Q", rd(gx(0) + 8, 8))[0]
            s1 = struct.unpack("<Q", rd(gx(1) + 8, 8))[0]
            log.append(("29904f0", hex(s0), hex(s1)))
            # Write deterministic string pointer + vtable with s18_stub at +0x18
            wr(gx(0), struct.pack("<QQ", vt540_va, s1))
            wr(vt540_va + 0x18, struct.pack("<Q", s18_stub))

        def st_s18(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("s18",))

        def st_2c39240(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("2c39240", gx(0), hex(gx(1))))
            sx(0, 0x06408888 if eff_found else 0)

        def st_2c38e70(is_uc, rd, wr, gx, sx, gs, ss, log):
            mtx = rd(gx(1), 48)
            scl = rd(gx(3), 12)
            sl  = rd(gx(4), 4)
            log.append(("2c38e70", gx(0), mtx.hex(), gx(2), scl.hex(), sl.hex()))

        def st_26419e0(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("26419e0", gx(0), rd(gx(1), 12).hex()))

        stubs = {
            0x0171d780: st_171d780,
            0x0173cbd0: st_173cbd0,
            0x01568360: st_1568360,
            0x017263f0: st_17263f0,
            0x0171dcd0: st_171dcd0,
            0x0320e580: st_sinf,
            0x0320e590: st_cosf,
            0x0320e5f0: st_atanf,
            f0_stub:    st_f0,
            0x029904f0: st_29904f0,
            s18_stub:   st_s18,
            0x02c39240: st_2c39240,
            0x02c38e70: st_2c38e70,
            0x026419e0: st_26419e0,
        }
        r.run_case(
            0x0166c710,
            regs={0: self_va, 1: coord_va},
            mem_init=mem,
            stubs=stubs,
            watch_mem=[(self_va + 0x9f4, 0x40), (self_va + 0x1994, 4)],
            check_ret="none",
            label=f"0166c710[{idx}]",
        )

    # Early-exit cases
    test_c710_case(0, 1, 0, 1, 0, 0, (10.0, 0.0, 20.0), 0x40000000, True, 5.0, (12.0, 0.0, 22.0), 3.0, 1.0, 2.0, 0, 0.3, True, True)
    test_c710_case(1, 10, 1, 1, 0, 0, (10.0, 0.0, 20.0), 0x40000000, True, 5.0, (12.0, 0.0, 22.0), 3.0, 1.0, 2.0, 0, 0.3, True, True)
    test_c710_case(2, 20, 0, 0, 0, 0, (10.0, 0.0, 20.0), 0x40000000, True, 5.0, (12.0, 0.0, 22.0), 3.0, 1.0, 2.0, 0, 0.3, True, True)
    test_c710_case(3, 30, 0, 1, 0, 0, (10.0, 0.0, 5.0),  0x40000000, True, 6.0, (12.0, 0.0, 22.0), 3.0, 1.0, 2.0, 0, 0.3, True, True)
    test_c710_case(4, 0,  0, 1, 0, 0, (10.0, 0.0, -1.0), 0x40000000, False, 0.0, (12.0, 0.0, 22.0), 3.0, 1.0, 2.0, 0, 0.3, True, True)
    # Full active splash paths across all branches
    test_c710_case(5, 10, 0, 1, 0, 1, (10.0, 0.0, 20.0), 0x10000000, True,  5.0, (12.0, 0.0, 22.0), 3.5, 0.0, 2.0, 3, 0.3, True,  True)
    test_c710_case(6, 20, 0, 1, 0, 1, (10.0, 0.0, 20.0), 0x50000000, False, 0.0, (12.0, 0.0, 22.0), 2.5, 0.0, -2.0, 4, 0.7, False, False)
    test_c710_case(7, 30, 0, 1, 1, 0, (10.0, 0.0, 20.0), 0x90000000, True,  5.0, (15.0, 0.0, 25.0), 1.5, -1.5, 2.5, 5, 0.2, True,  False)
    test_c710_case(8, 40, 0, 1, 1, 1, (10.0, 0.0, 20.0), 0xd0000000, True,  5.0, (8.0,  0.0, 18.0), 4.0, 3.0, -1.0, 6, 0.8, True,  True)
    test_c710_case(9, 50, 0, 1, 0, 0, (10.0, 0.0, 20.0), 0x20000000, True,  5.0, (12.0, 0.0, 22.0), 0.0, 1.0, 1.0, 1000, 0.3, True, True)  # w8_idx > 0x3e7
    print("  [PASS] Group 1 (L3: 0x015683a0, 0x0166c710)")


# ============================================================================
# Group 2 — L4 Window C Step #6 Full Chain (0x017f1570, 0x017f80c0, 0x01ca4370, 0x017f64a0)
# ============================================================================

def test_group2_l4(r: DiffRunner):
    # 2.1: 0x017f1570 (7x 0x014de3a0)
    def st_14de3a0(is_uc, rd, wr, gx, sx, gs, ss, log):
        log.append(("14de3a0", hex(gx(0))))
    r.run_case(0x017f1570, stubs={0x014de3a0: st_14de3a0}, check_ret="none", label="017f1570")

    # 2.2: 0x017f80c0 (COLD item visitor callback)
    guard_va = r.rd64_nso(0x042d26b8)
    ti_dst   = r.rd64_nso(0x042d26c0)
    vis_va   = HEAP_BASE + 0x1000
    hnd_va   = HEAP_BASE + 0x1100
    act_va   = HEAP_BASE + 0x1200
    act_vt   = HEAP_BASE + 0x1300
    sub_va   = HEAP_BASE + 0x1400
    sub_vt   = HEAP_BASE + 0x1500
    v20_stub = STUB_BASE + 0x200
    vf8_stub = STUB_BASE + 0x220

    for idx, (has_act, guard_init, rtti_ok, b8, b9, ba, vis_flag, f8_ok) in enumerate([
        (False, 1, 1, 1, 1, 1, 0, 1),
        (True,  0, 1, 1, 1, 1, 0, 1),
        (True,  1, 0, 1, 1, 1, 0, 1),
        (True,  1, 1, 0, 1, 1, 0, 1),
        (True,  1, 1, 1, 1, 0, 0, 1),
        (True,  1, 1, 1, 1, 1, 1, 0),
        (True,  1, 1, 1, 1, 1, 1, 1),
    ]):
        mem = {
            guard_va: bytes([guard_init]),
            ti_dst:   struct.pack("<Q", 0),
            vis_va:   struct.pack("<QB", 0x0408ad38, vis_flag),
            hnd_va:   struct.pack("<I", 0x1234),
            act_va:   struct.pack("<Q", act_vt),
            act_vt + 0x20: struct.pack("<Q", v20_stub),
            sub_va:   struct.pack("<Q", sub_vt),
            sub_vt + 0xf8: struct.pack("<Q", vf8_stub),
        }
        def mk_stubs(has_act=has_act, rtti_ok=rtti_ok, b8=b8, b9=b9, ba=ba, f8_ok=f8_ok):
            def st_fa40(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("103fa40", gx(1), gx(2)))
                wr(gx(0), struct.pack("<QBBB", act_va if has_act else 0, b8, b9, ba))
            def st_fcc0(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("103fcc0",))
            def st_acq(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("guard_acq", gx(0)))
                sx(0, 1)
            def st_rel(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("guard_rel", gx(0)))
                wr(gx(0), b"\x01")
            def st_v20(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("v20", gx(0), gx(1)))
                sx(0, rtti_ok)
            def st_c0b0(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("17bc0b0", gx(0)))
                sx(0, sub_va)
            def st_vf8(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("vf8", gx(0)))
                sx(0, f8_ok)
            def st_daa0(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("17bdaa0", gx(0), gx(1)))
            return {
                0x0103fa40: st_fa40,
                0x0103fcc0: st_fcc0,
                0x0320e3e0: st_acq,
                0x0320e3f0: st_rel,
                v20_stub:   st_v20,
                0x017bc0b0: st_c0b0,
                vf8_stub:   st_vf8,
                0x017bdaa0: st_daa0,
            }
        r.run_case(
            0x017f80c0,
            regs={0: vis_va, 1: hnd_va},
            mem_init=mem,
            stubs=mk_stubs(),
            watch_mem=[(guard_va, 1), (ti_dst, 8)],
            check_ret="none",
            label=f"017f80c0[{idx}]",
        )

    # 2.3: 0x01ca4370 (item visitor array loop)
    mgr_va = HEAP_BASE + 0x2000
    arr_va = HEAP_BASE + 0x2c00
    v_va   = HEAP_BASE + 0x2d00
    v_vt   = HEAP_BASE + 0x2e00
    cb_st  = STUB_BASE + 0x260
    for cnt in [0, 1, 4]:
        elems = [HEAP_BASE + 0x3000 + i * 16 for i in range(cnt)]
        mem = {
            mgr_va + 0xb70: struct.pack("<I", cnt),
            mgr_va + 0xb78: struct.pack("<Q", arr_va),
            arr_va: b"".join(struct.pack("<Q", e) for e in elems),
            v_va: struct.pack("<Q", v_vt),
            v_vt: struct.pack("<Q", cb_st),
        }
        def st_cb(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("vis_cb", gx(0), gx(1)))
        r.run_case(
            0x01ca4370,
            regs={0: mgr_va, 1: v_va},
            mem_init=mem,
            stubs={cb_st: st_cb},
            check_ret="none",
            label=f"01ca4370[cnt={cnt}]",
        )

    # 2.4: 0x017f64a0 (Step #6 worker loop)
    e18_slot = r.rd64_nso(0x042d3e18)
    for idx, (w19, handles, guard_init) in enumerate([
        (0, [], 1),
        (0, [0, 0x101, 0x102], 0),
        (1, [0x201, 0, 0x202], 0),
        (1, [0x301], 1),
    ]):
        mem = {
            e18_slot: struct.pack("<Q", mgr_va),
            guard_va: bytes([guard_init]),
            ti_dst:   struct.pack("<Q", 0),
            act_va:   struct.pack("<Q", act_vt),
            act_vt + 0x20: struct.pack("<Q", v20_stub),
            sub_va:   struct.pack("<Q", sub_vt),
            sub_vt + 0xf8: struct.pack("<Q", vf8_stub),
        }
        def mk_64a0_stubs(handles=handles):
            pos_uc = [0]
            pos_c  = [0]
            def cur_pos(is_uc): return pos_uc if is_uc else pos_c

            def st_1570(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("17f1570",))
            def st_69c0(is_uc, rd, wr, gx, sx, gs, ss, log):
                dst = gx(8)
                wr(dst, struct.pack("<IIBB", 0, 0x55, 7, 0))
                log.append(("1e669c0",))
            def st_69e0(is_uc, rd, wr, gx, sx, gs, ss, log):
                dst = gx(8)
                wr(dst, struct.pack("<II", len(handles), 0))
                log.append(("1e669e0",))
            def st_3fc0(is_uc, rd, wr, gx, sx, gs, ss, log):
                wr(gx(0), rd(gx(1), 4))
                log.append(("1da3fc0",))
            def st_6950(is_uc, rd, wr, gx, sx, gs, ss, log):
                p = cur_pos(is_uc)[0]
                sx(0, 1 if p < len(handles) else 0)
            def st_66f0(is_uc, rd, wr, gx, sx, gs, ss, log):
                p = cur_pos(is_uc)[0]
                h = handles[p]
                log.append(("1e666f0", p, h))
                sx(0, h)
            def st_6810(is_uc, rd, wr, gx, sx, gs, ss, log):
                cur_pos(is_uc)[0] += 1
                log.append(("1e66810", cur_pos(is_uc)[0]))
            def st_fa40(is_uc, rd, wr, gx, sx, gs, ss, log):
                h = struct.unpack("<I", rd(gx(1), 4))[0]
                log.append(("103fa40", h, gx(2)))
                wr(gx(0), struct.pack("<QBBB", act_va if (h & 1) else 0, 1, 1, 1))
            def st_fcc0(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("103fcc0",))
            def st_acq(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("guard_acq", gx(0)))
                sx(0, 1)
            def st_rel(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("guard_rel", gx(0)))
                wr(gx(0), b"\x01")
            def st_v20(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("v20", gx(0), gx(1)))
                sx(0, 1)
            def st_c0b0(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("17bc0b0", gx(0)))
                sx(0, sub_va)
            def st_vf8(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("vf8", gx(0)))
                sx(0, 1)
            def st_daa0(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("17bdaa0", gx(0), gx(1)))
            def st_ca4370(is_uc, rd, wr, gx, sx, gs, ss, log):
                vis_hdr = rd(gx(1), 9)
                log.append(("1ca4370", gx(0), vis_hdr.hex()))
            return {
                0x017f1570: st_1570,
                0x01e669c0: st_69c0,
                0x01e669e0: st_69e0,
                0x01da3fc0: st_3fc0,
                0x01e66950: st_6950,
                0x01e666f0: st_66f0,
                0x01e66810: st_6810,
                0x0103fa40: st_fa40,
                0x0103fcc0: st_fcc0,
                0x0320e3e0: st_acq,
                0x0320e3f0: st_rel,
                v20_stub:   st_v20,
                0x017bc0b0: st_c0b0,
                vf8_stub:   st_vf8,
                0x017bdaa0: st_daa0,
                0x01ca4370: st_ca4370,
            }
        r.run_case(
            0x017f64a0,
            regs={0: w19},
            mem_init=mem,
            stubs=mk_64a0_stubs(),
            watch_mem=[(guard_va, 1), (ti_dst, 8)],
            check_ret="none",
            label=f"017f64a0[{idx}]",
        )
    print("  [PASS] Group 2 (L4: 0x017f1570, 0x017f80c0, 0x01ca4370, 0x017f64a0)")


# ============================================================================
# Group 3 — L6 Dialogue & nonAmc Hotspots (0x02c3eaf0, 0x02c40cb0, 0x01b27880, 0x02b673a0)
# ============================================================================

def test_group3_l6(r: DiffRunner):
    # 3.1: 0x02c3eaf0 (aal::EmitterTransform::calc)
    self_va = HEAP_BASE + 0x1000
    vt_va   = HEAP_BASE + 0x1400
    pos_va  = HEAP_BASE + 0x1500
    scl_va  = HEAP_BASE + 0x1520
    tgt_va  = HEAP_BASE + 0x1600
    v18_st  = STUB_BASE + 0x300

    for idx, (has_x22, b8_flags, w94_init, a20_ret, v18_ret, cnt18c, fl1c, pos, scl) in enumerate([
        (False, 0x7f, 0,    0, 1, 1, 1, (1.0, 2.0, 3.0),   (1.0, 1.0, 1.0)),
        (True,  0x00, 0,    0, 0, 1, 1, (1.0, 2.0, 3.0),   (1.0, 1.0, 1.0)),
        (True,  0x7f, 0,    0, 1, 0, 1, (1.0, 2.0, 3.0),   (1.0, 1.0, 1.0)),
        (True,  0x7f, 0,    0, 1, 1, 0, (1.0, 2.0, 3.0),   (1.0, 1.0, 1.0)),
        (True,  0x7f, 0,    0, 1, 1, 1, (10.5, -2.25, 3.5), (1.5, -2.0, 0.75)),
        (True,  0x7f, 0xfe, 1, 1, 1, 1, (-4.0, 0.0, 8.0),  (2.0, 3.0, -1.5)),
        (True,  0x55, 0xaa, 1, 1, 2, 1, (0.0, -0.0, 1.25), (-1.0, 0.5, 2.5)),
    ]):
        mem = {
            self_va: b"\x00" * 0x100,
            self_va + 0x00: struct.pack("<Q", vt_va),
            self_va + 0x20: struct.pack("<Q", 0x0640aa00),
            self_va + 0x28: struct.pack("<Q", 0x0640bb00 if has_x22 else 0),
            self_va + 0x54: struct.pack("<7f", 1.1, 2.2, 3.3, 4.4, 0.5, -0.7, 1.2),
            self_va + 0x94: struct.pack("<I", w94_init),
            self_va + 0x98: b"\x03",
            self_va + 0xb8: struct.pack("<HH", b8_flags, 0),
            self_va + 0xbc: struct.pack("<7f", 1.5, -0.5, 0.25, 0.75, 0.3, 0.6, -0.9),
            vt_va + 0x18:   struct.pack("<Q", v18_st),
            pos_va: struct.pack("<fff", *pos),
            scl_va: struct.pack("<fff", *scl),
            tgt_va: b"\x00" * 0x200,
            tgt_va + 0x1c:  bytes([fl1c]),
            tgt_va + 0x18c: struct.pack("<i", cnt18c),
        }
        def mk_eaf0_stubs(a20_ret=a20_ret, v18_ret=v18_ret):
            def st_a20(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("a20", gx(0), gx(1)))
                sx(0, a20_ret)
            def st_c90(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("c90", gx(0)))
                sx(0, gx(0) + 0x100)
            def mk_eval(tag, val):
                def _fn(is_uc, rd, wr, gx, sx, gs, ss, log):
                    log.append((tag, gx(0), gx(1), gx(2)))
                    ss(0, val)
                return _fn
            def st_sinf(is_uc, rd, wr, gx, sx, gs, ss, log):
                v = gs(0); log.append(("sinf", f32_u32(v))); ss(0, float(math.sin(v)))
            def st_cosf(is_uc, rd, wr, gx, sx, gs, ss, log):
                v = gs(0); log.append(("cosf", f32_u32(v))); ss(0, float(math.cos(v)))
            def st_v18(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("v18", gx(0))); sx(0, v18_ret)
            def st_4370(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("4370", gx(0))); sx(0, tgt_va)
            def st_3fd0(is_uc, rd, wr, gx, sx, gs, ss, log):
                mtx = rd(gx(1), 64)
                log.append(("3fd0", gx(0), mtx.hex()))
            return {
                0x02c40a20: st_a20,
                0x02c40c90: st_c90,
                0x02c3be50: mk_eval("e0", 1.25),
                0x02c3bee0: mk_eval("e1", -2.5),
                0x02c3bf70: mk_eval("e2", 3.75),
                0x02c3c000: mk_eval("e3", -0.5),
                0x02c3c090: mk_eval("e4", 0.45),
                0x02c3c120: mk_eval("e5", -1.15),
                0x02c3c1b0: mk_eval("e6", 2.05),
                0x0320e580: st_sinf,
                0x0320e590: st_cosf,
                v18_st:     st_v18,
                0x028d4370: st_4370,
                0x028d3fd0: st_3fd0,
            }
        r.run_case(
            0x02c3eaf0,
            regs={0: self_va, 1: pos_va, 2: scl_va},
            mem_init=mem,
            stubs=mk_eaf0_stubs(),
            watch_mem=[(self_va, 0xe0)],
            check_ret="none",
            label=f"02c3eaf0[{idx}]",
        )

    # 3.2: 0x02c40cb0 (aal::EmitterMgr::calcAll)
    mgr_va = HEAP_BASE + 0x2000
    head   = mgr_va + 8
    off_nd = 0x20
    for n_nodes in [0, 1, 3]:
        nodes = [HEAP_BASE + 0x2200 + i * 0x80 for i in range(n_nodes)]
        mem = {
            mgr_va + 0x10: struct.pack("<Q", (nodes[0] + off_nd) if n_nodes else head),
            mgr_va + 0x1c: struct.pack("<i", off_nd),
            mgr_va + 0x30: struct.pack("<Q", 0x0640cc00),
        }
        for i, nd in enumerate(nodes):
            nxt = (nodes[i + 1] + off_nd) if (i + 1 < n_nodes) else head
            mem[nd + off_nd + 8] = struct.pack("<Q", nxt)
        def st_a900(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("a900", gx(0)))
            sx(0, 1 if ((gx(0) >> 7) & 1) else 0)
        def st_6a80(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("6a80", gx(0)))
            sx(0, 0x0640dd00)
        def st_02b0(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("02b0", gx(0), gx(1), gx(2)))
        r.run_case(
            0x02c40cb0,
            regs={0: mgr_va},
            mem_init=mem,
            stubs={0x02c4a900: st_a900, 0x02c56a80: st_6a80, 0x02c502b0: st_02b0},
            check_ret="none",
            label=f"02c40cb0[n={n_nodes}]",
        )

    # 3.3: 0x01b27880 (COLD main_p2 dialogue tick)
    dlg_va = HEAP_BASE + 0x4000
    for idx, (st2188, ae0_ret) in enumerate([(1, 0), (5, 0), (1, 1), (0, 0), (2, 0), (2, 3)]):
        mem = {
            dlg_va + 0x1480: b"\x77",
            dlg_va + 0x2188: struct.pack("<I", st2188),
        }
        def mk_7880(ae0_ret=ae0_ret):
            def st_e660(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("e660", gx(0)))
            def st_ae0(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("ae0", gx(0), gx(1), gx(2)))
                sx(0, ae0_ret)
            return {0x0101e660: st_e660, 0x01ae4ae0: st_ae0}
        r.run_case(
            0x01b27880,
            regs={0: dlg_va},
            mem_init=mem,
            stubs=mk_7880(),
            watch_mem=[(dlg_va + 0x1480, 1)],
            check_ret="w0",
            label=f"01b27880[{idx}]",
        )

    # 3.4: 0x02b673a0 (recursive UI pane walker with hoisted RTTI guard)
    g20_va = r.rd64_nso(0x0430e180)
    g21_va = r.rd64_nso(0x0430e060)
    ti25   = r.rd64_nso(0x0430e068)
    ti26   = r.rd64_nso(0x0430e188)

    ctx_va   = HEAP_BASE + 0x5000
    root_p   = HEAP_BASE + 0x5100
    c1_p     = HEAP_BASE + 0x5200
    c2_p     = HEAP_BASE + 0x5300  # excluded via RTTI chain
    gc1_p    = HEAP_BASE + 0x5400  # grandchild of c1
    vt_p     = HEAP_BASE + 0x5500
    ti_base  = HEAP_BASE + 0x5600
    ti_der   = HEAP_BASE + 0x5610
    ti_ex_ch = HEAP_BASE + 0x5620
    v10_st   = STUB_BASE + 0x340

    for idx, (g20_init, g21_init) in enumerate([(0, 0), (0, 1), (1, 1)]):
        mem = {
            g20_va: bytes([g20_init]),
            g21_va: bytes([g21_init]),
            ti25:   struct.pack("<Q", 0xdead),
            ti26:   struct.pack("<Q", ti25 if g20_init else 0),
            # root_p children: c1_p (+8 node) -> c2_p (+8 node) -> root_p + 0x20
            root_p + 0x00: struct.pack("<Q", vt_p),
            root_p + 0x28: struct.pack("<Q", c1_p + 8),
            # c1_p has child gc1_p
            c1_p + 0x00:   struct.pack("<Q", vt_p),
            c1_p + 0x10:   struct.pack("<Q", c2_p + 8),
            c1_p + 0x28:   struct.pack("<Q", gc1_p + 8),
            # gc1_p has no children
            gc1_p + 0x00:  struct.pack("<Q", vt_p),
            gc1_p + 0x10:  struct.pack("<Q", c1_p + 0x20),
            gc1_p + 0x28:  struct.pack("<Q", gc1_p + 0x20),
            # c2_p is excluded (has dummy child that MUST NOT be visited)
            c2_p + 0x00:   struct.pack("<Q", vt_p),
            c2_p + 0x10:   struct.pack("<Q", root_p + 0x20),
            c2_p + 0x28:   struct.pack("<Q", c2_p + 0x20),
            vt_p + 0x10:   struct.pack("<Q", v10_st),
            ti_base:       struct.pack("<Q", 0),
            ti_der:        struct.pack("<Q", ti_base),
            ti_ex_ch:      struct.pack("<Q", ti26),
        }
        def st_ce10(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("ce10", gx(0), gx(1)))
        def st_v10(is_uc, rd, wr, gx, sx, gs, ss, log):
            p = gx(0)
            log.append(("v10", p))
            if p == c2_p:
                sx(0, ti_ex_ch)
            else:
                sx(0, ti_der)
        def st_acq(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("acq", gx(0))); sx(0, 1)
        def st_rel(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("rel", gx(0))); wr(gx(0), b"\x01")
        r.run_case(
            0x02b673a0,
            regs={0: ctx_va, 1: root_p},
            mem_init=mem,
            stubs={0x02b5ce10: st_ce10, v10_st: st_v10, 0x0320e3e0: st_acq, 0x0320e3f0: st_rel},
            watch_mem=[(g20_va, 1), (g21_va, 1), (ti25, 8), (ti26, 8)],
            check_ret="none",
            label=f"02b673a0[{idx}]",
        )
    print("  [PASS] Group 3 (L6: 0x02c3eaf0, 0x02c40cb0, 0x01b27880, 0x02b673a0)")


# ============================================================================
# Group 4 — L7 HID + Small Player/Human Leaves (8 PCs)
# ============================================================================

def test_group4_l7(r: DiffRunner):
    # 4.1: 0x029b8e90 (sead::KeyboardMouseDevice::calc)
    dev_va = HEAP_BASE + 0x1000
    for idx, (attr, n_mouse, mouse_btns, kbd_qwords, prev_mask, dirty_rep, mx, my, wheels) in enumerate([
        # Transferable bit set -> early exit
        (1, 1, 0, (0, 0, 0, 0), 0, False, 0, 0, [(10, 120)]),
        # Idle fast path, clean repeat bytes
        (0, 1, 0, (0, 0, 0, 0), 0, False, 640, 360, [(5, 0)]),
        # Idle fast path, dirty repeat bytes (must clear exact 131 indices, preserve non-table indices!)
        (0, 2, 0, (0, 0, 0, 0), 0, True,  1280, 720, [(12, 240), (11, 120)]),
        # Active mouse + keyboard presses, holds, repeats, releases, negative wheels
        (0, 3, 0x15, (0x0000001000000050, 0x0102030405060708, 0x8000000000000001, 0x0000000000000080),
         0x00ff00ff, True, -100, 500, [(20, -360), (15, -120), (8, 999)]),
    ]):
        init_dev = bytearray(0x1e0)
        struct.pack_into("<I", init_dev, 0x1b8, 0x12340004)
        struct.pack_into("<I", init_dev, 0x28, prev_mask)
        struct.pack_into("<i", init_dev, 0x1c0, 60)
        struct.pack_into("<q", init_dev, 0x1c8, 10)
        if dirty_rep:
            for k in range(0xa8, 0x1a8):
                init_dev[k] = 0x1e if (k & 1) else 0x05

        def mk_8e90_stubs(attr=attr, n_mouse=n_mouse, mouse_btns=mouse_btns,
                          kbd_qwords=kbd_qwords, mx=mx, my=my, wheels=wheels):
            def st_mouse(is_uc, rd, wr, gx, sx, gs, ss, log):
                buf = gx(0)
                log.append(("mouse", gx(1)))
                for i in range(max(1, n_mouse)):
                    sn, wh = wheels[i] if i < len(wheels) else (0, 0)
                    ent = struct.pack("<qiiiiiII", sn, mx, my, 0, 0, wh, mouse_btns, attr)
                    wr(buf + i * 0x28, ent)
                sx(0, n_mouse)
            def st_kbd(is_uc, rd, wr, gx, sx, gs, ss, log):
                buf = gx(0)
                log.append(("kbd",))
                wr(buf, struct.pack("<QQQQQQ", 1, 0, *kbd_qwords))
            return {0x03210730: st_mouse, 0x03210740: st_kbd}

        r.run_case(
            0x029b8e90,
            regs={0: dev_va},
            mem_init={dev_va: bytes(init_dev)},
            stubs=mk_8e90_stubs(),
            watch_mem=[(dev_va, 0x1d8)],
            check_ret="none",
            label=f"029b8e90[{idx}]",
        )

    # 4.2: 0x029baa20 (sead::SixAxisSensor::calc — 16-sample gyro ring loop)
    mgr_slot = r.rd64_nso(0x04319810)
    g78_va   = r.rd64_nso(0x04319078)
    ti80_va  = r.rd64_nso(0x04319080)
    g12_va   = r.rd64_nso(0x042d5cb8)
    g13_va   = r.rd64_nso(0x042e5f18)
    g17_va   = r.rd64_nso(0x042d4a50)

    sens_va  = HEAP_BASE + 0x1000
    ctrl_va  = HEAP_BASE + 0x1600
    ctrl_vt  = HEAP_BASE + 0x1800
    cmgr_va  = HEAP_BASE + 0x1900
    dev1_va  = HEAP_BASE + 0x2000
    dev2_va  = HEAP_BASE + 0x2200
    dev_vt   = HEAP_BASE + 0x6000
    v30_st   = STUB_BASE + 0x400
    drtti_st = STUB_BASE + 0x420

    rng = random.Random(42)
    for idx, (w21, b4b7, v30_ret, guard_init, cnt_s, d2c, b4b4, b4b6, zero_sample) in enumerate([
        (5, 5, 1, 1, 1, 0, 0, 0, False),  # w21==5 early exit
        (2, 2, 0, 1, 1, 0, 0, 0, False),  # v30==0 early exit
        (2, 2, 1, 0, 0, 0, 0, 0, False),  # cnt_s==0 early exit
        (2, 2, 1, 0, 1, 0, 0, 0, False),  # mode 0, 16 random samples
        (4, 4, 1, 1, 2, 1, 1, 1, False),  # mode 1, cnt_s==2, x16=0
        (4, 3, 1, 1, 2, 1, 0, 1, True),   # mode 1, w24=1, zero sample -> w9=1 & clear +0x4b0
        (3, 3, 1, 1, 2, 0, 0, 1, True),   # mode 0, ref-match / zero sample
    ]):
        sens_buf = bytearray(0x4c0)
        struct.pack_into("<Q", sens_buf, 0x20, ctrl_va)
        struct.pack_into("<Q", sens_buf, 0x4a8, 100)
        sens_buf[0x4b4] = b4b4
        sens_buf[0x4b6] = b4b6
        sens_buf[0x4b7] = b4b7

        # dev2 has 16 samples starting at dev2 + 0x58 + (s_idx=1)*0xe98 + x16*0x600 + 0x290
        dev2_sz = 0x58 + 2 * 0xe98 + 0x1000
        dev2_buf = bytearray(dev2_sz)
        struct.pack_into("<Q", dev2_buf, 0x00, dev_vt)
        struct.pack_into("<I", dev2_buf, 0x2c, d2c)
        struct.pack_into("<Q", dev2_buf, 0x18, cmgr_va + 0x170)  # list node at off=0x10 -> next at +0x18
        x15_off = 0x58 + 1 * 0xe98
        struct.pack_into("<I", dev2_buf, x15_off + 0x280, cnt_s)
        x16_val = (b4b4 ^ 1) if cnt_s == 2 else 0
        x10_off = x15_off + x16_val * 0x600
        struct.pack_into("<Q", dev2_buf, x10_off + 0x298, 107)
        for s in range(16):
            so = x10_off + 0x290 + s * 0x60
            for k in range(0x10, 0x58, 4):
                v = 0.0 if (zero_sample and s == 7 and k in (0x10, 0x14, 0x18)) else rng.uniform(-5.0, 5.0)
                struct.pack_into("<f", dev2_buf, so + k, v)

        mem = {
            mgr_slot: struct.pack("<Q", cmgr_va),
            g78_va:   bytes([guard_init]),
            ti80_va:  struct.pack("<Q", 0),
            g12_va:   struct.pack("<fff", 1.0, 0.0, 0.0),
            g13_va:   struct.pack("<fff", 0.0, 1.0, 0.0),
            g17_va:   struct.pack("<fff", 0.0, 0.0, 1.0),
            sens_va:  bytes(sens_buf),
            ctrl_va:  struct.pack("<Q", ctrl_vt),
            ctrl_va + 0x178: struct.pack("<i", 1),
            ctrl_va + 0x17d: bytes([w21]),
            ctrl_vt + 0x30:  struct.pack("<Q", v30_st),
            cmgr_va + 0x178: struct.pack("<Q", dev1_va + 0x10),
            cmgr_va + 0x184: struct.pack("<i", 0x10),
            dev1_va + 0x00:  struct.pack("<Q", dev_vt),
            dev1_va + 0x18:  struct.pack("<Q", dev2_va + 0x10),
            dev2_va:         bytes(dev2_buf),
            dev_vt + 0x00:   struct.pack("<Q", drtti_st),
        }
        def mk_aa20_stubs(v30_ret=v30_ret):
            def st_v30(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("v30", gx(0))); sx(0, v30_ret)
            def st_drtti(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("drtti", gx(0), gx(1)))
                sx(0, 1 if gx(0) == dev2_va else 0)
            def st_acq(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("acq", gx(0))); sx(0, 1)
            def st_rel(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append(("rel", gx(0))); wr(gx(0), b"\x01")
            return {v30_st: st_v30, drtti_st: st_drtti, 0x0320e3e0: st_acq, 0x0320e3f0: st_rel}
        r.run_case(
            0x029baa20,
            regs={0: sens_va},
            mem_init=mem,
            stubs=mk_aa20_stubs(),
            watch_mem=[(sens_va, 0x4c0), (g78_va, 1), (ti80_va, 8)],
            check_ret="w0",
            label=f"029baa20[{idx}]",
        )

    # 4.3: 0x026623f0 (pure leaf stride-0xe8 + 0x60)
    obj_va = HEAP_BASE + 0x8000
    p70_va = HEAP_BASE + 0x8100
    arr_va = HEAP_BASE + 0x8200
    for idx, (has_p70, cnt70, cnt78, w1) in enumerate([
        (False, 0, 5, 2), (True, 5, 5, 3), (True, 5, 5, 5), (True, 5, 2, 3), (True, 5, 5, 0),
    ]):
        mem = {
            obj_va + 0x70: struct.pack("<Q", p70_va if has_p70 else 0),
            obj_va + 0x78: struct.pack("<I", cnt78),
            obj_va + 0x80: struct.pack("<Q", arr_va),
            p70_va + 0x18: struct.pack("<I", cnt70),
        }
        r.run_case(0x026623f0, regs={0: obj_va, 1: w1}, mem_init=mem, check_ret="x0", label=f"026623f0[{idx}]")

    # 4.4: 0x02662d70 (COLD stride-0x10 + 0x98 getter)
    ent_va = HEAP_BASE + 0x8400
    p50_va = HEAP_BASE + 0x8600
    p10_va = HEAP_BASE + 0x8640
    p8_va  = HEAP_BASE + 0x8680
    for idx, (has_p70, w1) in enumerate([(False, 0), (True, 0), (True, 2), (True, -1 & 0xFFFFFFFF), (True, 4)]):
        mem = {
            obj_va + 0x70: struct.pack("<Q", p70_va if has_p70 else 0),
            p70_va + 0x18: struct.pack("<I", 4),
            p70_va + 0x20: struct.pack("<Q", arr_va),
            p70_va + 0x50: struct.pack("<Q", p50_va),
            arr_va + 0x00: struct.pack("<Q", ent_va),
            arr_va + 0x20: struct.pack("<Q", ent_va + 0x100),
            ent_va + 0x98: struct.pack("<Q", 0x1122334455667788),
            ent_va + 0x198: struct.pack("<Q", 0xaabbccddeeff0011),
            p50_va + 0x10: struct.pack("<Q", p10_va),
            p10_va + 0x08: struct.pack("<Q", p8_va),
            p8_va + 0x08:  struct.pack("<i", 0x10),
            p8_va + 0x24:  struct.pack("<i", 0x20),
        }
        def st_0780(is_uc, rd, wr, gx, sx, gs, ss, log): log.append(("2990780",))
        def st_0820(is_uc, rd, wr, gx, sx, gs, ss, log): log.append(("2990820", hex(gx(1)), hex(gx(2))))
        r.run_case(
            0x02662d70,
            regs={0: obj_va, 1: w1},
            mem_init=mem,
            stubs={0x02990780: st_0780, 0x02990820: st_0820},
            check_ret="x0",
            label=f"02662d70[{idx}]",
        )

    # 4.5: 0x02f29940 (COLD AS param table stride-0x32 lookup)
    arg1_va = HEAP_BASE + 0x9000
    p_va    = HEAP_BASE + 0x9100
    tbl_va  = HEAP_BASE + 0x9200
    for idx, (has_p, w8_val, cnt80, w2) in enumerate([
        (False, 0, 5, 0),
        (True,  0x5fffffff, 5, 2),
        (True,  0x60000000, 5, 1),
        (True,  0x60000002, 5, 3),
        (True,  0x60000009, 5, 0),  # idx >= cnt -> clamp to arr
    ]):
        tbl_buf = bytearray(0x32 * 5)
        for e in range(5):
            base = e * 0x32
            for k in range(4):
                tbl_buf[base + 0x20 + k] = k * 4
                struct.pack_into("<I", tbl_buf, base + k * 4, 0x1000 * (e + 1) + k)
        mem = {
            obj_va + 0x80:  struct.pack("<I", cnt80),
            obj_va + 0x88:  struct.pack("<Q", tbl_va),
            arg1_va + 0x00: struct.pack("<Q", p_va if has_p else 0),
            arg1_va + 0x10: struct.pack("<Q", p10_va),
            p_va + 0x08:    struct.pack("<i", w8_val),
            p10_va + 0x08:  struct.pack("<Q", p8_va),
            p8_va + 0x08:   struct.pack("<i", 0x10),
            p8_va + 0x24:   struct.pack("<i", 0x20),
            tbl_va:         bytes(tbl_buf),
        }
        def st_0780(is_uc, rd, wr, gx, sx, gs, ss, log): log.append(("2990780",))
        def st_0820(is_uc, rd, wr, gx, sx, gs, ss, log): log.append(("2990820", hex(gx(1)), hex(gx(2))))
        def st_f250(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("2f2f250", gx(0), gx(1), gx(2)))
            sx(0, 0xCAFEBABE)
        r.run_case(
            0x02f29940,
            regs={0: obj_va, 1: arg1_va, 2: w2},
            mem_init=mem,
            stubs={0x02990780: st_0780, 0x02990820: st_0820, 0x02f2f250: st_f250},
            check_ret="w0",
            label=f"02f29940[{idx}]",
        )

    # 4.6..4.8: 0x02665e80, 0x02665e60, 0x02665e50 (BCSV pure leaves)
    bcsv_va = HEAP_BASE + 0x9800
    for off_v in [0, 0x24, 0x100]:
        r.run_case(0x02665e80, regs={0: bcsv_va}, mem_init={bcsv_va: struct.pack("<I", off_v)}, check_ret="x0", label=f"02665e80[{off_v}]")
    for ptr_v, fl_v in [(0, 0), (bcsv_va, 0), (bcsv_va, 1), (bcsv_va, 0xff)]:
        r.run_case(0x02665e60, regs={0: ptr_v}, mem_init={bcsv_va + 0xa: bytes([fl_v])}, check_ret="x0", label=f"02665e60[{ptr_v},{fl_v}]")
    for ptr_v, cnt_v in [(0, 0), (bcsv_va, 0), (bcsv_va, 42), (bcsv_va, 0xffff)]:
        r.run_case(0x02665e50, regs={0: ptr_v}, mem_init={bcsv_va + 8: struct.pack("<H", cnt_v)}, check_ret="x0", label=f"02665e50[{ptr_v},{cnt_v}]")
    print("  [PASS] Group 4 (L7: 0x029b8e90, 0x029baa20, 0x026623f0, 0x02662d70, 0x02f29940, 0x02665e80/60/50)")


# ============================================================================
# Wave L6 Behavioral Tests (t21 0x02155650 RTTI cache & t20 grp>=2 memo tags)
# ============================================================================

def test_wave_l6_t21_rtti_cache(tmp_dir: Path):
    harness_c = tmp_dir / "harness_t21_rtti.c"
    harness_c.write_text(r"""
#include <stdint.h>
#include <stddef.h>
#include "cpu.h"
typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;
static int g_core = 1;
uint8_t *g_guest_base = NULL;
void test_set_cb(GuestCallCb cb) { g_cb = cb; }
void test_set_core(int core) { g_core = core; }
int wiiu_current_core(void) { return g_core; }
void guest_call(Cpu *c, uint64_t addr) { if (g_cb) g_cb(c, addr); }
""")
    lib_path = tmp_dir / "libt21_rtti.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1", "-DGAME_HOT_HLE_T21_RTTI_CACHE_TEST=1",
        f"-I{ROOT / 'runtime' / 'include'}", f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t21_island.c"),
        str(harness_c), "-lm", "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    assert res.returncode == 0, f"t21 compile failed:\n{res.stderr}"
    lib = ctypes.CDLL(str(lib_path))
    lib.test_set_cb.argtypes = [GUEST_CALL_CB]
    lib.test_set_core.argtypes = [ctypes.c_int]
    lib.hle_game_02155650.argtypes = [ctypes.POINTER(Cpu)]
    lib.game_hot_hle_t21_reset_02155650_rtti_cache.argtypes = []

    arena = (ctypes.c_uint8 * 0x05000000)()
    base = ctypes.addressof(arena)
    def w64(va, v): ctypes.memmove(base + va, struct.pack("<Q", v), 8)
    def w32(va, v): ctypes.memmove(base + va, struct.pack("<I", v), 4)
    def w8(va, v):  ctypes.memmove(base + va, bytes([v]), 1)

    guard_va = 0x04400000
    ti_va    = 0x04400010
    w64(0x042db760, guard_va)
    w64(0x042db768, ti_va)
    w8(guard_va, 1)

    # Real NSO-range vtables vs non-NSO heap vtable
    vt_match = 0x04050000
    vt_nomat = 0x04050100
    vt_heap  = 0x04500000
    fn_match = 0x02154c80
    fn_nomat = 0x02155a50
    fn_heap  = 0x02159990
    w64(vt_match, fn_match)
    w64(vt_nomat, fn_nomat)
    w64(vt_heap,  fn_heap)

    obj1 = 0x04600000
    obj2 = 0x04601000
    obj3 = 0x04602000
    for o, vt in [(obj1, vt_match), (obj2, vt_nomat), (obj3, vt_heap)]:
        w64(o, vt)
        w32(o + 0xa8, 4)
        w8(o + 0x164, 1)

    calls = []
    def cb(cpu_ptr, addr):
        c = cpu_ptr.contents
        calls.append(addr)
        if addr == fn_match: c.x[0] = 1
        elif addr == fn_nomat: c.x[0] = 0
        elif addr == fn_heap: c.x[0] = 1
        elif addr == 0x02154c20: pass
    cb_ref = GUEST_CALL_CB(cb)
    lib.test_set_cb(cb_ref)
    lib.test_set_core(1)
    lib.game_hot_hle_t21_reset_02155650_rtti_cache()

    def call_650(obj):
        c = Cpu(); c.mem = base; c.sp = 0x04f00000; c.x[1] = obj
        lib.hle_game_02155650(ctypes.byref(c))

    # Miss #1 on match & nomatch -> invokes RTTI fn once, then caches!
    call_650(obj1)
    call_650(obj1)
    assert calls == [fn_match, 0x02154c20, 0x02154c20], f"Expected cache hit on match, got {[hex(x) for x in calls]}"
    calls.clear()
    call_650(obj2)
    call_650(obj2)
    assert calls == [fn_nomat], f"Expected cache hit on non-match, got {[hex(x) for x in calls]}"
    # Heap vtable MUST NEVER be cached!
    calls.clear()
    call_650(obj3)
    call_650(obj3)
    assert calls == [fn_heap, 0x02154c20, fn_heap, 0x02154c20], f"Heap vtable must bypass cache: {[hex(x) for x in calls]}"
    print("  [PASS] Wave L6 t21_island.c 0x02155650 per-core NSO RTTI cache")


def test_wave_l6_t20_grp2_tags(tmp_dir: Path):
    harness_c = tmp_dir / "harness_t20_l6.c"
    harness_c.write_text(r"""
#include <stdint.h>
#include <stddef.h>
#include "cpu.h"
typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;
uint8_t *g_guest_base = NULL;
void test_set_cb(GuestCallCb cb) { g_cb = cb; }
uint32_t fontll_hle_get_epoch(void) { return 2u; }
int wiiu_current_core(void) { return 1; }
void guest_call(Cpu *c, uint64_t addr) { if (g_cb) g_cb(c, addr); }
""")
    lib_path = tmp_dir / "libt20_l6.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1", "-DGAME_HOT_HLE_T20_MEMO_TEST=1",
        f"-I{ROOT / 'runtime' / 'include'}", f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t20_hot.c"),
        str(harness_c), "-lm", "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    assert res.returncode == 0, f"t20 compile failed:\n{res.stderr}"
    lib = ctypes.CDLL(str(lib_path))
    lib.test_set_cb.argtypes = [GUEST_CALL_CB]
    lib.hle_game_02b59150.argtypes = [ctypes.POINTER(Cpu)]
    lib.game_hot_hle_t20_reset_tb_memo.argtypes = []

    arena = (ctypes.c_uint8 * 0x05000000)()
    base = ctypes.addressof(arena)
    def w64(va, v): ctypes.memmove(base + va, struct.pack("<Q", v), 8)
    def w32(va, v): ctypes.memmove(base + va, struct.pack("<I", v), 4)
    def w16(va, v): ctypes.memmove(base + va, struct.pack("<H", v), 2)
    def wf32(va, v): ctypes.memmove(base + va, struct.pack("<f", v), 4)
    def wu16s(va, arr): ctypes.memmove(base + va, struct.pack(f"<{len(arr)}H", *arr), len(arr) * 2)

    w64(0x04318b00, 0x029052c0)
    tb_vt, font_va, font_vt = 0x04500000, 0x04500400, 0x04500800
    ctrl_va, ctrl_vt, ext_va, str_va, tb_va = 0x04500c00, 0x04501000, 0x04501400, 0x04501800, 0x04502000

    w64(tb_vt + 0x128, 0x0293cdf0); w64(tb_vt + 0x148, 0x02b59f70); w64(tb_vt + 0x170, 0x02b59240)
    w64(font_va, font_vt)
    for off, fn in [(0x28, 0x029047b0), (0x58, 0x02904810), (0x80, 0x029048e0), (0xb0, 0x02904d00), (0xb8, 0x02904d60)]:
        w64(font_vt + off, fn)
    w16(ext_va + 8, 1); w32(ext_va + 0xc, 0x40); w32(ext_va + 0x10, 0x60)
    ctypes.memmove(base + ext_va + 0x4c, b"TextScaleOn\0", 12)
    wf32(ext_va + 0x6c, 0.5)

    calcs = [0]
    def cb(cpu_ptr, addr):
        c = cpu_ptr.contents
        assert addr == 0x02b59f70
        calcs[0] += 1
        struct.pack_into("<f", c.v[0].b, 0, 150.0)
    cb_ref = GUEST_CALL_CB(cb)
    lib.test_set_cb(cb_ref)

    def setup_tp(is_dialog):
        w64(ctrl_va, ctrl_vt)
        w64(ctrl_vt + 0x20, 0x02b5a710)
        w64(ctrl_vt + 0x28, 0x01b1c560 if is_dialog else 0x02b5a820)
        w64(ctrl_vt + 0x40, 0x01b1c8c0 if is_dialog else 0x02905a60)
        w64(ctrl_vt + 0x48, 0x02905a70)
        w64(ctrl_vt + 0x60, 0x02b5a7d0); w64(ctrl_vt + 0x68, 0x02b5a810); w64(ctrl_vt + 0x80, 0x02b5ae10)
        w64(ctrl_vt + 0xc8, 0x02b5b290); w64(ctrl_vt + 0xd0, 0x02b5b450); w64(ctrl_vt + 0xd8, 0x02da27c0)
        w64(ctrl_vt + 0x180, 0x01b1c8d0 if is_dialog else 0x02da2230)
        w32(ctrl_va + 0x34, 0)

    def run_str(units, is_dialog):
        setup_tp(is_dialog)
        w64(tb_va, tb_vt); wf32(tb_va + 0x50, 100.0); wf32(tb_va + 0x54, 40.0)
        w64(tb_va + 0xa8, ext_va); w64(tb_va + 0xd8, str_va); w64(tb_va + 0xf0, font_va)
        wf32(tb_va + 0xf8, 24.0); wf32(tb_va + 0xfc, 24.0); w64(tb_va + 0x108, ctrl_va)
        w16(tb_va + 0x112, len(units)); w16(tb_va + 0x114, 4); wf32(tb_va + 0x158, 0.0)
        wu16s(str_va, units)
        lib.game_hot_hle_t20_reset_tb_memo()
        calcs[0] = 0
        for _ in range(2):
            wf32(tb_va + 0xf8, 24.0)
            c = Cpu(); c.mem = base; c.sp = 0x04f00000; c.x[0] = tb_va; c.x[1] = 1
            lib.hle_game_02b59150(ctypes.byref(c))
        return calcs[0]

    # DialogTP safe grp>=2 tags: wait/voice (grp=5), grp=0xc7 ruby (tid=1), alpha (tid=0), color (tid=2), noop (tid=3..6, 9)
    for label, units, is_dlg, expect_calcs in [
        ("dialog_wait_grp5",     [ord('A'), 0x000e, 5, 1, 2, 30, ord('B')],                True,  1),
        ("dialog_ruby_0xc7_t1",  [0x000e, 0xc7, 1, 4, 2, 0x3042, 0x6f22],                  True,  1),
        ("dialog_alpha_0xc7_t0", [0x000e, 0xc7, 0, 2, 0x80, ord('X'), 0x000f, 0xc7, 0],    True,  1),
        ("dialog_color_0xc7_t2", [0x000e, 0xc7, 2, 4, 0xffff, 0xffff, ord('Y')],           True,  1),
        ("dialog_scale_0xc7_t7", [0x000e, 0xc7, 7, 2, 100, ord('Z')],                      True,  2),  # MUST REJECT!
        ("dialog_reset_0xc7_t8", [0x000e, 0xc7, 8, 0, ord('Z')],                           True,  2),  # MUST REJECT!
        ("layout_grp2_noop",     [0x000e, 2, 0, 0, ord('H'), 0x000f, 2, 0],                False, 1),
    ]:
        got = run_str(units, is_dlg)
        assert got == expect_calcs, f"{label}: expected {expect_calcs} calcs, got {got}"
    print("  [PASS] Wave L6 t20_hot.c LayoutTP & DialogTP grp>=2 tag memoization")


def test_wave_l3_t14_runtime(tmp_dir: Path):
    """Compile production t14_wait.c on host (non-standalone!) to verify Wave L3:
      - Pass 1 (0x015397c0 -> 0x01539320) runs strictly inline on Core 1 (0 Core-2 submit for Pass 1!)
      - Pass 2 (0x01539890 -> 0x015395f0) runs inline when c_total <= 128 (e.g. 100 tiles)
      - Pass 2 fans out to AcnhMsC2 when c_total > 128 && g_audren_active == 0 && core == MAIN
    """
    src = tmp_dir / "test_l3_t14.c"
    exe = tmp_dir / "test_l3_t14"
    src.write_text(f"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"
#include "wiiu_platform.h"

volatile uint32_t g_nvn_last_frame_draws = 0u;
volatile uint32_t g_audren_active = 0u;
volatile uint32_t g_perf_audio_defer = 0u;
uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

static int s_mock_core = WIIU_CORE_MAIN;
static int s_p1_calls = 0, s_p2_calls = 0, s_submit = 0, s_join = 0;
static void (*s_c2_fn)(Cpu *, uint64_t, uint64_t) = NULL;
static uint64_t s_c2_a0 = 0, s_c2_a1 = 0;
static Cpu *s_c2_cpu = NULL;

int wiiu_current_core(void) {{ return s_mock_core; }}
uint64_t wiiu_time_ns(void) {{ return 0ull; }}
void wiiu_yield_thread(void) {{}}
void hle_override(uint64_t pc, void (*fn)(Cpu *), const char *name) {{ (void)pc; (void)fn; (void)name; }}
uint64_t lda8(Cpu *c, uint64_t addr) {{ return le_ld8(c->mem + (uint32_t)addr); }}
void hle_sead_cs_lock(Cpu *c) {{ (void)c; }}
void hle_sead_cs_unlock(Cpu *c) {{ (void)c; }}
void hle_nn_os_wait_light_event(Cpu *c) {{ (void)c; }}
void hle_nn_os_try_wait_light_event(Cpu *c) {{ c->x[0] = 0ull; }}
void hle_nn_os_signal_light_event(Cpu *c) {{ (void)c; }}
void hle_nn_os_clear_light_event(Cpu *c) {{ (void)c; }}
void hle_nn_os_signal_event(Cpu *c) {{ (void)c; }}
void hle_nn_os_clear_event(Cpu *c) {{ (void)c; }}
void hle_game_010d2e40(Cpu *c) {{ (void)c; }}
void hle_game_031ff260(Cpu *c) {{ (void)c; }}
void hle_game_03201100(Cpu *c) {{ (void)c; }}
void wiiu_atomic_lock(uint32_t bucket) {{ (void)bucket; }}
void wiiu_atomic_unlock(uint32_t bucket) {{ (void)bucket; }}
WiiuMutex *wiiu_mutex_create(void) {{ return NULL; }}
void wiiu_mutex_lock(WiiuMutex *m) {{ (void)m; }}
void wiiu_mutex_unlock(WiiuMutex *m) {{ (void)m; }}
WiiuCond *wiiu_cond_create(void) {{ return NULL; }}
bool wiiu_cond_timedwait_ns(WiiuCond *cv, WiiuMutex *m, uint64_t ns) {{ (void)cv; (void)m; (void)ns; return false; }}
void wiiu_cond_broadcast(WiiuCond *cv) {{ (void)cv; }}
void wiiu_sleep_ns(uint64_t ns) {{ (void)ns; }}
void wiiu_log(const char *fmt, ...) {{ (void)fmt; }}
void hle_game_01539320(Cpu *c) {{ (void)c; s_p1_calls++; }}
void hle_game_015395f0(Cpu *c) {{ (void)c; s_p2_calls++; }}

volatile uint32_t g_gx2_replaying = 1u;
bool t12_c0_mainscene_submit_bg(void (*fn)(Cpu *, uint64_t, uint64_t), uint64_t a0, uint64_t a1) {{
    (void)fn; (void)a0; (void)a1;
    return false;
}}
void t12_c0_mainscene_join(void) {{}}
bool t12_c2_mainscene_submit(void (*fn)(Cpu *, uint64_t, uint64_t), uint64_t a0, uint64_t a1) {{
    s_submit++;
    s_c2_fn = fn; s_c2_a0 = a0; s_c2_a1 = a1;
    return true;
}}
void t12_c2_mainscene_join(void) {{
    s_join++;
    if (s_c2_fn) {{
        void (*f)(Cpu *, uint64_t, uint64_t) = s_c2_fn;
        s_c2_fn = NULL;
        f(s_c2_cpu, s_c2_a0, s_c2_a1);
    }}
}}
void rt_dispatch(Cpu *c) {{
    uint64_t pc = c->pc;
    if (pc == 0x01565070ull) {{
        c->x[0] = 0x03520000ull;
    }} else if (pc == 0x0103fe00ull) {{
        le_st64(c->mem + (uint32_t)c->x[0], 0x03540000ull);
        le_st8(c->mem + (uint32_t)c->x[0] + 0xau, 1u);
    }} else if (pc == 0x01133c80ull) {{
        c->x[0] = 0x03540100ull;
    }} else if (pc == 0x01539890ull) {{
        extern void hle_game_01539890(Cpu *);
        hle_game_01539890(c);
    }} else if (pc == 0x01999900ull) {{
        c->x[0] = 1ull;
    }}
}}

#include "rt.h"
#undef ACNH_HOT
#define ACNH_HOT
#include "{ROOT / 'runtime/hle/game_hot_hle_t14_wait.c'}"

int main(void) {{
    uint8_t *mem = (uint8_t *)calloc(1, 0x05000000u);
    assert(mem != NULL);
    g_guest_base = mem;
    Cpu c; memset(&c, 0, sizeof c);
    c.mem = mem; c.sp = 0x04800000ull;
    s_c2_cpu = &c;

    uint32_t self = 0x03500000u, x20 = 0x03510000u, exec_slot = 0x03501000u;
    uint32_t got_1ba8 = 0x03502000u, act = 0x03540000u, act_vt = 0x03541000u, g_va = 0x03542000u;
    le_st32(mem + 0x042d3d68u, exec_slot);
    le_st64(mem + exec_slot, 0x03503000ull);
    le_st32(mem + 0x042d1ba8u, got_1ba8);
    le_st64(mem + got_1ba8, 0x03520000ull);
    le_st64(mem + 0x03520000u + 0xa8u, x20);
    le_st64(mem + 0x03520000u + 0xb0u, 0x03530000ull);
    le_st32(mem + 0x042d1d70u, g_va); le_st8(mem + g_va, 1u);
    le_st64(mem + act, act_vt); le_st64(mem + act_vt + 0x20u, 0x01999900ull);

    le_st8(mem + self + 8u, 1u);
    le_st64(mem + self + 0x18u, self); le_st64(mem + self + 0x20u, 0x01539320ull);
    le_st64(mem + self + 0x78u, self); le_st64(mem + self + 0x80u, 0x015395f0ull);
    le_st64(mem + self + 0x100u, x20);

    // 1) Pass 2 with c_total == 16 (4x4 < T14_FRC_C2_MIN_TILES=24): Wave M MUST run inline (0 submit!)
    le_st32(mem + self + 0xe0u, 0u); le_st32(mem + self + 0xe4u, 0u);
    le_st32(mem + self + 0xf0u, 20u); le_st32(mem + self + 0xf4u, 20u);
    le_st32(mem + x20 + 0x18u, 0u); le_st32(mem + x20 + 0x1cu, 0u);
    le_st32(mem + x20 + 0x28u, 3u); le_st32(mem + x20 + 0x2cu, 3u);
    s_p1_calls = s_p2_calls = s_submit = s_join = 0;
    c.x[0] = self;
    hle_game_01539890(&c);
    assert(s_p2_calls == 1 && s_submit == 0 && s_join == 0);

    // 2) Pass 2 with c_total == 400 (20x20 >= 24): fans out to Core 2!
    le_st32(mem + x20 + 0x28u, 19u); le_st32(mem + x20 + 0x2cu, 19u);
    s_p1_calls = s_p2_calls = s_submit = s_join = 0;
    c.x[0] = self;
    hle_game_01539890(&c);
    assert(s_p2_calls == 2 && s_submit == 1 && s_join == 1 && g_frc_active == 0u);

    // 3) Pass 1 (0x015397c0) with large Pass 2 (400 tiles):
    //    Pass 1 runs STRICTLY INLINE on Core 1 (s_p1_calls==1), Pass 2 fans out (s_p2_calls==2, s_submit==1, s_join==1)!
    s_p1_calls = s_p2_calls = s_submit = s_join = 0;
    c.x[0] = self;
    hle_game_015397c0(&c);
    assert(s_p1_calls == 1 && s_p2_calls == 2 && s_submit == 1 && s_join == 1 && g_frc_active == 0u);

    free(mem);
    return 0;
}}
""")
    cmd = [
        "cc", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{ROOT / 'runtime' / 'include'}", f"-I{ROOT / 'runtime' / 'hle'}",
        str(src), "-o", str(exe),
    ]
    subprocess.run(cmd, check=True)
    subprocess.run([str(exe)], check=True)
    print("  [PASS] Wave L3 t14_wait.c runtime protocol (Pass-1 inline + Pass-2 min-tiles=128)")


def test_wave_q16_b10_native(tmp_dir: Path):
    """Compile game_hot_hle_t48_wave_l_nonamc.c WITHOUT GAME_HOT_HLE_STANDALONE to verify
    Wave Q16 B#10:
      - 0x02c40cb0 per-event 15 Hz steady-state decimation + ALL 9 safety shields (pending emit,
        fade/reap, expired handle, empty event, re-trigger, dirty param, TriggerCtrl, pre-roll,
        UserInstance transient flags, custom callback, Player <=20u, cam_cut, cutscene, gov<3,
        non-dense interior/CharaMake/Airport, mixed skip+reap in same list!)
      - 0x02c3eaf0 inlined 0x02c40b30/0x028d4370 dead-target 0-dispatch fast-out & +0.0f trig fast-path
      - 0x0166c710 calcWaterSplash gov>=3 dense outdoor 20-frame cadence vs 10-frame fallback
    """
    src = tmp_dir / "t48_q16_b10_test.c"
    wrap = tmp_dir / "t48_q16_b10_wrap.c"
    exe = tmp_dir / "t48_q16_b10_test"
    t48_path = (ROOT / "runtime/hle/game_hot_hle_t48_wave_l_nonamc.c").as_posix()
    wrap.write_text(f'#include "rt.h"\n#undef ACNH_HOT\n#define ACNH_HOT\n#include "{t48_path}"\n')
    src.write_text(f"""
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "guest_mem.h"
#include "rt.h"

extern void hle_game_0166c710(Cpu *c);
extern void hle_game_02c3eaf0(Cpu *c);
extern void hle_game_02c40cb0(Cpu *c);

uint8_t *g_guest_base = NULL;

static uint32_t s_gov      = 0u;
static bool     s_dense    = false;
static bool     s_cam_cut  = false;
static uint32_t s_frame32  = 0u;

static int      s_a900_calls   = 0;
static uint32_t s_a900_last_ev = 0u;
static int      s_a900_ret_val = 0;
static int      s_reap_calls   = 0;
static uint32_t s_reap_last_ev = 0u;
static int      s_disp_calls   = 0;
static int      s_setmtx_calls = 0;
static int      s_splash_calls = 0;

uint32_t acnh_perf_cpu_gov_level(void)       {{ return s_gov; }}
bool     acnh_perf_dense_island_active(void) {{ return s_dense; }}
bool     acnh_perf_is_cam_cut_cooldown(void) {{ return s_cam_cut; }}
uint32_t acnh_perf_get_frame_count32(void)   {{ return s_frame32; }}

void hle_override(uint64_t addr, void (*fn)(Cpu *), const char *name) {{
    (void)addr; (void)fn; (void)name;
}}
uint64_t ldx32(Cpu *c, uint64_t a) {{ return (uint64_t)le_ld32(c->mem + (uint32_t)a); }}
uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) {{ le_st32(c->mem + (uint32_t)a, (uint32_t)v); return 0u; }}

void hle_game_02c4a900(Cpu *c) {{
    s_a900_calls++;
    s_a900_last_ev = (uint32_t)c->x[0];
    // Return 1 (dead -> reap) if cnt88 == 0, else s_a900_ret_val
    uint32_t cnt88 = le_ld32(c->mem + s_a900_last_ev + 0x88u);
    c->x[0] = (cnt88 == 0u) ? 1ull : (uint64_t)s_a900_ret_val;
}}
void hle_game_02c56a80(Cpu *c) {{
    c->x[0] = 0x064f0000ull;
}}
void rt_dispatch(Cpu *c) {{
    s_disp_calls++;
    if (c->pc == 0x02c502b0ull) {{
        s_reap_calls++;
        s_reap_last_ev = (uint32_t)c->x[1];
    }} else if (c->pc == 0x028d3fd0ull) {{
        s_setmtx_calls++;
    }} else if (c->pc == 0x0171d780ull) {{
        s_splash_calls++;
        c->x[0] = 0ull; // early exit after verifying frame cadence reached body
    }}
}}

static void init_steady_event(uint8_t *mem, uint32_t ev, uint32_t exec, uint32_t es, float ex) {{
    memset(mem + ev, 0, 0x200u);
    memset(mem + exec, 0, 0x100u);
    memset(mem + es, 0, 0x200u);

    // EventELink intrusive list of 1 AssetExecutorELink (offset 0x10 inside exec, list head at ev+0x78)
    le_st32(mem + ev + 8u, 0u);
    le_st32(mem + ev + 0x184u, 0u);
    le_st64(mem + ev + 0x58u, 0ull);
    le_st32(mem + ev + 0x88u, 1u);     // cnt88 = 1
    le_st32(mem + ev + 0x8cu, 0x10u);  // node offset = 0x10
    le_st64(mem + ev + 0x78u, (uint64_t)(exec + 0x10u));
    le_st64(mem + ev + 0x80u, (uint64_t)(exec + 0x10u));
    le_st64(mem + exec + 0x10u, (uint64_t)(ev + 0x78u));
    le_st64(mem + exec + 0x18u, (uint64_t)(ev + 0x78u));

    // AssetExecutorELink steady-state active (vtable 0x041c0870, state == 3)
    le_st64(mem + exec + 0x00u, 0x041c0870ull);
    le_st32(mem + exec + 0x30u, 3u);
    le_st32(mem + exec + 0x9cu, 0u);
    mem[exec + 0xa0u] = 0u;
    mem[exec + 0x98u] = 1u; // bit 0 Follow flag is OK; bit 3 (0x08) pre-roll is 0
    le_st64(mem + exec + 0xa8u, (uint64_t)es);
    le_st32(mem + exec + 0xb0u, 0x1234u);

    // EmitterSet valid, live, mature (age=5.0f), positioned at (ex, 0, 0)
    le_st32(mem + es + 0x34u, 0x1234u);
    mem[es + 0x1cu] = 1u;
    le_st32(mem + es + 0x18cu, 1u);
    le_stf32(mem + es + 0x58u, 5.0f);
    le_stf32(mem + es + 0xa0u, ex);
    le_stf32(mem + es + 0xa4u, 0.0f);
    le_stf32(mem + es + 0xa8u, 0.0f);
}}

int main(void) {{
    const size_t ARENA = 0x06A00000u;
    uint8_t *mem = (uint8_t *)calloc(1u, ARENA);
    assert(mem != NULL);
    g_guest_base = mem;

    // Setup live camera at (0,0,0) via GOT 0x042e8158 & EventFlow cutscene=0 via GOT 0x042d3d98
    uint32_t r_slot = 0x06410000u, renderer = 0x06410100u, larr = 0x06410200u;
    uint32_t lyr0 = 0x06410300u, cam = 0x06410400u;
    uint32_t efm_slot = 0x06410500u, efm = 0x06411000u;
    le_st64(mem + 0x042e8158u, (uint64_t)r_slot);
    le_st64(mem + r_slot, (uint64_t)renderer);
    le_st32(mem + renderer + 0x20u, 1u);
    le_st64(mem + renderer + 0x28u, (uint64_t)larr);
    le_st64(mem + larr, (uint64_t)lyr0);
    le_st64(mem + lyr0 + 0x78u, (uint64_t)cam);
    le_stf32(mem + cam + 0x44u, 0.0f);
    le_stf32(mem + cam + 0x48u, 0.0f);
    le_stf32(mem + cam + 0x4cu, 0.0f);

    le_st64(mem + 0x042d3d98u, (uint64_t)efm_slot);
    le_st64(mem + efm_slot, (uint64_t)efm);
    le_st64(mem + efm + 0x1da0u, 0ull);

    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = mem;
    c.sp  = 0x06310000ull;

    // UserInstanceELink at 0x06420000 ((x19>>6)&1 == 0 -> odd frames are frame&1 == 1!)
    uint32_t ui   = 0x06420000u;
    uint32_t ev1  = 0x06421000u, ex1 = 0x06422000u, es1 = 0x06423000u;
    uint32_t ev2  = 0x06424000u;
    le_st32(mem + ui + 0x1cu, 0x10u); // event list node offset = 0x10
    le_st64(mem + ui + 0x30u, 0x06420800ull);
    le_st64(mem + ui + 0x08u, (uint64_t)(ev1 + 0x10u));
    le_st64(mem + ui + 0x10u, (uint64_t)(ev1 + 0x10u));

    init_steady_event(mem, ev1, ex1, es1, 35.0f); // dist_at = 35u (> 20u!)
    le_st64(mem + ev1 + 0x10u, (uint64_t)(ui + 8u));
    le_st64(mem + ev1 + 0x18u, (uint64_t)(ui + 8u));

    s_dense = true; s_gov = 3u; s_cam_cut = false;

    // 1. Even frame (0): MUST run; Odd frame (1): MUST skip steady-state distant EventELink!
    s_frame32 = 0u; s_a900_calls = 0;
    c.x[0] = ui; hle_game_02c40cb0(&c);
    assert(s_a900_calls == 1);

    s_frame32 = 1u; s_a900_calls = 0;
    c.x[0] = ui; hle_game_02c40cb0(&c);
    assert(s_a900_calls == 0);

    // 2. Verify ALL safety shields force 30 Hz run on odd frame (1)!
    // 2a. Near Player/hero (dist_at = 10u <= 20u)
    le_stf32(mem + es1 + 0xa0u, 10.0f);
    s_a900_calls = 0; c.x[0] = ui; hle_game_02c40cb0(&c); assert(s_a900_calls == 1);
    le_stf32(mem + es1 + 0xa0u, 35.0f);

    // 2b. Pending emit (state==2), fading (state==4), finished (state==5)
    uint32_t bad_states[3] = {{ 2u, 4u, 5u }};
    for (int i = 0; i < 3; i++) {{
        le_st32(mem + ex1 + 0x30u, bad_states[i]);
        s_a900_calls = 0; c.x[0] = ui; hle_game_02c40cb0(&c); assert(s_a900_calls == 1);
    }}
    le_st32(mem + ex1 + 0x30u, 3u);

    // 2c. Expired EmitterSet handle (es+0x34 != exec+0xb0) -> MUST run to reap!
    le_st32(mem + es1 + 0x34u, 0x9999u);
    s_a900_calls = 0; c.x[0] = ui; hle_game_02c40cb0(&c); assert(s_a900_calls == 1);
    le_st32(mem + es1 + 0x34u, 0x1234u);

    // 2d. Pending re-trigger (ev+8 & 0x40), dirty params (ev+0x184), TriggerCtrl (ev+0x58), pre-roll (ex+0x98 & 8)
    le_st32(mem + ev1 + 8u, 0x40u);
    s_a900_calls = 0; c.x[0] = ui; hle_game_02c40cb0(&c); assert(s_a900_calls == 1);
    le_st32(mem + ev1 + 8u, 0u);

    le_st32(mem + ev1 + 0x184u, 1u);
    s_a900_calls = 0; c.x[0] = ui; hle_game_02c40cb0(&c); assert(s_a900_calls == 1);
    le_st32(mem + ev1 + 0x184u, 0u);

    le_st64(mem + ev1 + 0x58u, 0x06429000ull);
    s_a900_calls = 0; c.x[0] = ui; hle_game_02c40cb0(&c); assert(s_a900_calls == 1);
    le_st64(mem + ev1 + 0x58u, 0ull);

    mem[ex1 + 0x98u] = 0x08u;
    s_a900_calls = 0; c.x[0] = ui; hle_game_02c40cb0(&c); assert(s_a900_calls == 1);
    mem[ex1 + 0x98u] = 0x01u;

    // 2e. UserInstance transient dirty flag (+0xd8 & 4) & per-user callback (+0xf8 != 0)
    mem[ui + 0xd8u] = 4u;
    s_a900_calls = 0; c.x[0] = ui; hle_game_02c40cb0(&c); assert(s_a900_calls == 1);
    mem[ui + 0xd8u] = 0u;

    le_st64(mem + ui + 0xf8u, 0x0642a000ull);
    s_a900_calls = 0; c.x[0] = ui; hle_game_02c40cb0(&c); assert(s_a900_calls == 1);
    le_st64(mem + ui + 0xf8u, 0ull);

    // 2f. Cutscene, cam_cut_cooldown, gov<3, non-dense (CharaMake/Airport/Interiors)
    le_st64(mem + efm + 0x1da0u, 1ull);
    s_a900_calls = 0; c.x[0] = ui; hle_game_02c40cb0(&c); assert(s_a900_calls == 1);
    le_st64(mem + efm + 0x1da0u, 0ull);

    s_cam_cut = true;
    s_a900_calls = 0; c.x[0] = ui; hle_game_02c40cb0(&c); assert(s_a900_calls == 1);
    s_cam_cut = false;

    s_gov = 2u;
    s_a900_calls = 0; c.x[0] = ui; hle_game_02c40cb0(&c); assert(s_a900_calls == 1);
    s_gov = 3u;

    s_dense = false;
    s_a900_calls = 0; c.x[0] = ui; hle_game_02c40cb0(&c); assert(s_a900_calls == 1);
    s_dense = true;

    // 3. Mixed list on odd frame: ev1 (distant steady-state -> SKIP) + ev2 (empty cnt88==0 -> REAP!)
    memset(mem + ev2, 0, 0x200u);
    le_st32(mem + ev2 + 0x88u, 0u); // empty -> dead -> must reap immediately!
    le_st64(mem + ev1 + 0x18u, (uint64_t)(ev2 + 0x10u));
    le_st64(mem + ev2 + 0x10u, (uint64_t)(ev1 + 0x10u));
    le_st64(mem + ev2 + 0x18u, (uint64_t)(ui + 8u));
    s_a900_calls = 0; s_reap_calls = 0; s_reap_last_ev = 0u;
    c.x[0] = ui; hle_game_02c40cb0(&c);
    assert(s_a900_calls == 1 && s_a900_last_ev == ev2);
    assert(s_reap_calls == 1 && s_reap_last_ev == ev2);

    // 4. 0x02c3eaf0 fast-path: dead handle (vfn18 == 0x02c40b30) exits with 0 rt_dispatch!
    uint32_t vt_el = 0x06430000u, pos_va = 0x06430100u, scl_va = 0x06430120u;
    le_st64(mem + vt_el + 0x18u, 0x02c40b30ull);
    le_st64(mem + ex1 + 0x00u, (uint64_t)vt_el);
    le_st64(mem + ex1 + 0x28u, 0x06430200ull);
    le_st16(mem + ex1 + 0xb8u, 0u); // no dirty params
    le_stf32(mem + ex1 + 0xbcu, 1.0f);
    le_stf32(mem + ex1 + 0xccu, 0.0f); // +0.0f Euler angles
    le_stf32(mem + ex1 + 0xd0u, 0.0f);
    le_stf32(mem + ex1 + 0xd4u, 0.0f);
    le_stf32(mem + scl_va + 0u, 1.0f); le_stf32(mem + scl_va + 4u, 1.0f); le_stf32(mem + scl_va + 8u, 1.0f);
    le_stf32(mem + pos_va + 0u, 12.0f); le_stf32(mem + pos_va + 4u, 3.0f); le_stf32(mem + pos_va + 8u, -5.0f);

    // 4a. Expired EmitterSet -> 0 rt_dispatch, clears bit 0 of +0x98
    mem[ex1 + 0x98u] = 0x05u;
    le_st32(mem + es1 + 0x34u, 0x9999u);
    s_disp_calls = 0; s_setmtx_calls = 0;
    c.x[0] = ex1; c.x[1] = pos_va; c.x[2] = scl_va;
    hle_game_02c3eaf0(&c);
    assert(s_disp_calls == 0 && s_setmtx_calls == 0 && mem[ex1 + 0x98u] == 0x04u);

    // 4b. Valid EmitterSet -> calls 0x028d3fd0 directly (only 1 rt_dispatch, skipping 0x02c40b30 & 0x028d4370!)
    le_st32(mem + es1 + 0x34u, 0x1234u);
    mem[ex1 + 0x98u] = 0x01u;
    s_disp_calls = 0; s_setmtx_calls = 0;
    c.x[0] = ex1; c.x[1] = pos_va; c.x[2] = scl_va;
    hle_game_02c3eaf0(&c);
    assert(s_disp_calls == 1 && s_setmtx_calls == 1 && mem[ex1 + 0x98u] == 0x00u);

    // 5. 0x0166c710 calcWaterSplash gov>=3 outdoor 20-frame cadence vs 10-frame fallback
    uint32_t m_slot = 0x06431000u, gmgr = 0x06431100u, p70 = 0x06431200u, p50 = 0x06431300u, v22 = 0x06431400u;
    le_st64(mem + 0x042d0780u, (uint64_t)m_slot);
    le_st64(mem + m_slot, (uint64_t)gmgr);
    le_st64(mem + gmgr + 0x70u, (uint64_t)p70);
    le_st64(mem + gmgr + 0x50u, (uint64_t)p50);
    mem[p70 + 0xcfu] = 0u;
    le_st64(mem + 0x042d06b0u, (uint64_t)v22);

    // frame=10 under gov=3 dense -> skipped (0 calls); frame=20 -> runs (1 call); frame=10 under gov=2 -> runs (1 call)
    le_st32(mem + gmgr + 0x140u, 10u);
    s_dense = true; s_gov = 3u; s_cam_cut = false; s_splash_calls = 0;
    c.x[0] = 0x06432000ull; c.x[1] = 0x06433000ull;
    hle_game_0166c710(&c);
    assert(s_splash_calls == 0);

    le_st32(mem + gmgr + 0x140u, 20u);
    hle_game_0166c710(&c);
    assert(s_splash_calls == 1);

    le_st32(mem + gmgr + 0x140u, 10u);
    s_gov = 2u;
    hle_game_0166c710(&c);
    assert(s_splash_calls == 2);

    free(mem);
    return 0;
}}
""")
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
        f"-I{ROOT / 'runtime' / 'include'}", f"-I{ROOT / 'runtime' / 'hle'}",
        str(wrap), str(src), "-lm", "-o", str(exe),
    ]
    subprocess.run(cmd, check=True)
    subprocess.run([str(exe)], check=True)
    print("  [PASS] Wave Q16 B#10 t48 native checks (0x02c40cb0 15Hz shields + 0x02c3eaf0 fast-path + 0x0166c710 20f)")


def test_wave_l_source_contracts():
    t14 = (ROOT / "runtime/hle/game_hot_hle_t14_wait.c").read_text()
    t11 = (ROOT / "runtime/hle/game_hot_hle_t11_wk.c").read_text()
    t28 = (ROOT / "runtime/hle/game_hot_hle_t28_world_hot.c").read_text()
    t42 = (ROOT / "runtime/hle/game_hot_hle_t42_main_outside.c").read_text()

    # L3 / Wave O Arch 4 C6 contracts (restored T14_FRC_C2_MIN_TILES to 128)
    assert "#define T14_FRC_C2_MIN_TILES 128" in t14
    assert "int32_t worker_stop = c_total - 16;" in t11
    assert "t11_audren_active() != 0u" in t11
    assert "uint32_t maxb = (rem > 64LL) ? 8u : ((rem > 16LL) ? 4u : 2u);" in t11
    assert "hle_game_0166c710(c);" in t11
    # L4 & SaveMgr contracts
    assert "T28_WEAK_FALLBACK(hle_game_017f64a0, 0x017f64a0ull)" in t28
    assert "t28_tailcall_hle(c, hle_game_017f64a0, 0x017f64a0ull);" in t28
    # Verify SaveMgr rule: #16d (0x01ca3460) stays BEFORE Window A submit!
    idx_16d = t28.index("t28_call_hle(c, hle_game_01ca3460")
    idx_wina = t28.index("t12_c2_mainscene_submit_bg(t28_c2_win_a_light")
    assert idx_16d < idx_wina, "CRITICAL SaveMgr rule violated: #16d moved after Window A submit!"
    # L6 contract
    assert "T42_WEAK_FALLBACK(hle_game_01b27880,                0x01b27880ull)" in t42
    assert "t42_call_hle(c, hle_game_01b27880, 0x01b27880ull, 0x01b25a38ull);" in t42
    print("  [PASS] Wave L3 / L4 / L6 / SaveMgr source contracts")


def main():
    nso_path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert nso_path.exists(), f"Main NSO not found at {nso_path}"
    print(f"=== Running Wave L Engineer 5 (T48 + L3/L4/L6/L7) Verification Suite ===")
    nso_bytes, nso_sz = load_relocated_nso(nso_path, MAIN_BASE)

    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        lib = compile_t48_lib(tmp)
        runner = DiffRunner(nso_bytes, nso_sz, lib)

        test_group1_l3(runner)
        test_group2_l4(runner)
        test_group3_l6(runner)
        test_group4_l7(runner)

        # 100% table coverage assertion
        n_tbl = lib.test_t48_count()
        tbl_pcs = {lib.test_t48_pc(i) for i in range(n_tbl)}
        assert tbl_pcs == runner.tested_pcs, (
            f"Coverage mismatch! missing={[hex(x) for x in tbl_pcs - runner.tested_pcs]} "
            f"extra={[hex(x) for x in runner.tested_pcs - tbl_pcs]}"
        )
        print(f"  [PASS] 100% T48 table coverage ({len(tbl_pcs)}/18 PCs, {runner.total_cases} Unicorn differential cases)")

        test_wave_l6_t21_rtti_cache(tmp)
        test_wave_l6_t20_grp2_tags(tmp)
        test_wave_l3_t14_runtime(tmp)
        test_wave_q16_b10_native(tmp)
        test_wave_l_source_contracts()

    print("\nALL WAVE L ENGINEER 5 TESTS PASSED!")


if __name__ == "__main__":
    main()
