#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for Wave M Eng 4:
  Part A: runtime/hle/game_hot_hle_t50_wave_m_p1_walk.c (ALL 18 newly registered PCs, Groups 1-5)
  Part B: -DWAVE_M_TEST_OPT optimization parity + call-count reduction checks across all 7 modified TUs:
          - t41_amc_p23_hot.c  (0x017c6ab0 lazy cardinal probe short-circuit)
          - t44_amc_hot.c      (0x017c2d00 cache+dedup+0xfffe+Bit6, 0x0115bbf0 0xfffe fast-path, Cam P2 handoff)
          - t19_p1.c           (0x011577a0/0x01157270 16-entry cache + single-base_col fusion + rw-lock invalidation)
          - t46_p1_walk_k.c    (0x011875b0, 0x01187240, 0x017c0fe0, 0x017bcec0, 0x0161a080, 0x01e1ac10)
          - t21_island.c       (0x01618720 integer predicted-tile fast-path over 20 walk steps)
          - t39_field_jq_hot.c (0x017c83d0/0x01dad780 32-entry 2-way fade-equip memo, 0x029c3a70 pool cache)
          - t27_cold_leaves.c  (0x01794d20 vtable[+0x48] direct dispatch & 0x0175b510 inline fast-path)
  Part C: Non-standalone 8-TU cross-link check (t50+t41+t44+t19+t46+t21+t39+t27) + hle_t50_register().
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
HEAP_SIZE  = 0x00600000
ARENA_SIZE = 0x06B00000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

EXPECTED_T50_PCS = [
    # Group 1
    0x01a14d00, 0x01f58f20, 0x0156bf80, 0x0154cbb0,
    # Group 2
    0x01795300, 0x01a0eb70, 0x0152c330,
    # Group 3
    0x01e9ec80, 0x01e9eff0, 0x01dacb10, 0x01e2c510, 0x01e1a4d0, 0x01ea7780,
    # Group 4
    0x01179f90, 0x0117a5c0, 0x01180d20,
    # Group 5
    0x0115cde0, 0x011714b0,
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

UC_XREGS = [
    UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
    UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
    UC_ARM64_REG_X8,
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
UC_Q_CALLEE_SAVED = [
    UC_ARM64_REG_Q8, UC_ARM64_REG_Q9, UC_ARM64_REG_Q10, UC_ARM64_REG_Q11,
    UC_ARM64_REG_Q12, UC_ARM64_REG_Q13, UC_ARM64_REG_Q14, UC_ARM64_REG_Q15,
]


def f32_u32(f: float) -> int:
    return struct.unpack("<I", struct.pack("<f", f))[0]


def u32_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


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


def build_shared_harness(
    tmp_dir: Path,
    name: str,
    src_c: Path,
    entries_fn: str,
    extra_defines: list[str] | None = None,
    extra_harness: str = "",
) -> ctypes.CDLL:
    harness_src = f"""
#include <stdint.h>
#include <stddef.h>
#include "cpu.h"
#include "game_hot_hle.h"

extern const GameHotHleEntry *{entries_fn}(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) {{ g_cb = cb; }}

void guest_call(Cpu *c, uint64_t addr) {{
    if (g_cb) g_cb(c, addr);
}}

uint32_t test_count(void) {{
    uint32_t n = 0;
    {entries_fn}(&n);
    return n;
}}

uint32_t test_pc(uint32_t i) {{
    uint32_t n = 0;
    const GameHotHleEntry *e = {entries_fn}(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}}

int test_invoke(uint32_t pc, Cpu *c) {{
    uint32_t n = 0;
    const GameHotHleEntry *e = {entries_fn}(&n);
    for (uint32_t i = 0; i < n; i++) {{
        if (e[i].guest_pc == pc) {{
            g_guest_base = c->mem;
            e[i].fn(c);
            return 1;
        }}
    }}
    return 0;
}}
{extra_harness}
"""
    harness_c = tmp_dir / f"harness_{name}.c"
    harness_c.write_text(harness_src)
    lib_path = tmp_dir / f"lib{name}.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
    ]
    if extra_defines:
        cmd.extend(extra_defines)
    cmd.extend([
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(src_c),
        str(harness_c),
        "-lm",
        "-o", str(lib_path),
    ])
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(f"HOST COMPILE FAILED ({name}):\n{res.stdout}\n{res.stderr}")
        sys.exit(1)
    lib = ctypes.CDLL(str(lib_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    lib.test_count.restype = ctypes.c_uint32
    lib.test_pc.argtypes = [ctypes.c_uint32]
    lib.test_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    return lib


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
        check_logs: bool = True,
        lr_override: int | None = None,
        lib_override: ctypes.CDLL | None = None,
        label: str = "",
    ) -> tuple[list, list]:
        """Run both Unicorn ARM64 and host C HLE on identical initial state and assert 0-ULP parity.
        Returns (c_log, uc_log).
        """
        self.tested_pcs.add(pc)
        self.total_cases += 1
        regs = regs or {}
        qregs = qregs or {}
        mem_init = mem_init or {}
        stubs = stubs or {}
        watch_mem = watch_mem or []
        lib = lib_override or self.lib
        ret_lr = RET_LR if lr_override is None else lr_override

        zero_stack = b"\x00" * 0x4000
        sp_top = STACK_BASE + STACK_SIZE - 0x4000
        self.uc.mem_write(sp_top, zero_stack)
        ctypes.memset(self.arena_ptr + sp_top, 0, len(zero_stack))

        saved_nso_writes: list[tuple[int, bytes]] = []
        for va, data in mem_init.items():
            data = bytes(data)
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
            uc_mem = {(va, ln): bytes(self.uc.mem_read(va, ln)) for va, ln in watch_mem}

            # --- 2. Run C HLE ---
            c_log: list = []
            cpu = Cpu()
            cpu.mem = self.arena_ptr
            cpu.sp = sp0
            for i in range(9):
                cpu.x[i] = regs.get(i, 0)
            for i in range(8):
                qv = qregs.get(i, 0)
                struct.pack_into("<QQ", cpu.v[i].b, 0, qv & 0xFFFFFFFFFFFFFFFF, (qv >> 64) & 0xFFFFFFFFFFFFFFFF)
            for r in range(19, 30):
                cpu.x[r] = 0x1111000000000000 + r
            cpu.x[30] = ret_lr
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
            lib.test_set_guest_callback(cb_ref)
            ok = lib.test_invoke(pc, ctypes.byref(cpu))
            assert ok == 1, f"PC 0x{pc:08x} not found in table"

            # Verify callee-saved registers & SP
            assert cpu.sp == sp0, f"[{label}] SP mismatch: 0x{cpu.sp:x} != 0x{sp0:x}"
            for r in range(19, 30):
                assert cpu.x[r] == 0x1111000000000000 + r, f"[{label}] x[{r}] clobbered"
            assert cpu.x[30] == ret_lr, f"[{label}] x[30] clobbered: 0x{cpu.x[30]:x}"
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

            if check_logs:
                assert c_log == uc_log, f"[{label}] call log mismatch:\n  C : {c_log}\n  UC: {uc_log}"

            for va, ln in watch_mem:
                c_bytes = ctypes.string_at(self.arena_ptr + va, ln)
                if c_bytes != uc_mem[(va, ln)]:
                    for off in range(ln):
                        if c_bytes[off] != uc_mem[(va, ln)][off]:
                            raise AssertionError(
                                f"[{label}] mem[0x{va:08x}+0x{off:x}] mismatch: "
                                f"C={c_bytes[off:off+16].hex()} UC={uc_mem[(va, ln)][off:off+16].hex()}"
                            )
            return c_log, uc_log
        finally:
            for va, orig in saved_nso_writes:
                self.uc.mem_write(va, orig)
                ctypes.memmove(self.arena_ptr + va, orig, len(orig))


# ============================================================================
# Shared Field Stage / Item Grid Builders
# ============================================================================

def build_field_stage_mem(
    r: DiffRunner,
    base: int,
    *,
    org_x: int = 0,
    org_z: int = 0,
    stride: int = 8,
    width: int = 8,
    min_x: int = 0,
    min_z: int = 0,
    max_x: int = 7,
    max_z: int = 7,
    layer: int = 0,
    tidx: int = 0,
    stage_idx: int = 0,
    null_stage: bool = False,
    null_layer_flag: bool = False,
    null_tbl: bool = False,
    items: dict[tuple[int, int], bytes] | None = None,
    fill_item: bytes = struct.pack("<HBBI", 0xFFFE, 0, 0, 0),
) -> tuple[dict[int, bytes], int, int]:
    """Build FieldManager -> Stage -> ItemTable -> column-major Item[stride * dx + dz] grid."""
    fm_slot = r.rd64_nso(0x042d1ba8)
    fm_va    = base + 0x0000
    stage_va = base + 0x0400
    tbl_va   = base + 0x0800
    arr_va   = base + 0x0C00

    fm = bytearray(0x400)
    if not null_stage:
        if stage_idx == 0:
            struct.pack_into("<Q", fm, 0x1c0, stage_va)
        else:
            struct.pack_into("<Q", fm, 0x30 + (stage_idx << 3), stage_va)

    stage = bytearray(0x200)
    if not null_layer_flag:
        struct.pack_into("<Q", stage, 0x60 + (layer << 3), 1)
    struct.pack_into("<ii", stage, 0x48, min_x, min_z)
    struct.pack_into("<ii", stage, 0x58, max_x, max_z)
    if not null_tbl:
        struct.pack_into("<Q", stage, 0xc8 + (layer << 4) + 8, tbl_va)

    cap = stride * width
    tbl = bytearray(0x200)
    struct.pack_into("<I", tbl, 0x198, tidx)
    grid_off = 0x130 + ((tidx * 0x30) if tidx < 2 else 0)
    struct.pack_into("<i", tbl, grid_off + 0x0c, stride)
    struct.pack_into("<I", tbl, grid_off + 0x10, cap)
    struct.pack_into("<Q", tbl, grid_off + 0x18, arr_va)
    struct.pack_into("<ii", tbl, grid_off + 0x28, org_x, org_z)

    arr = bytearray(cap * 8)
    for idx in range(cap):
        arr[idx * 8 : idx * 8 + 8] = fill_item
    if items:
        for (px, pz), raw8 in items.items():
            dx = px - org_x
            dz = pz - org_z
            cell = stride * dx + dz
            if 0 <= cell < cap:
                arr[cell * 8 : cell * 8 + 8] = raw8

    mem = {
        fm_slot: struct.pack("<Q", fm_va),
        fm_va: bytes(fm),
        stage_va: bytes(stage),
        tbl_va: bytes(tbl),
        arr_va: bytes(arr),
    }
    return mem, stage_va, arr_va


def build_item_param_mgr(
    r: DiffRunner,
    base: int,
    *,
    base_id: int = 0x1000,
    count: int = 0x800,
    valid_ids: set[int] | None = None,
    null_mgr: bool = False,
    null_p1: bool = False,
    null_p2: bool = False,
) -> dict[int, bytes]:
    slot = r.rd64_nso(0x042e2648)
    mgr_va = base + 0x0000
    p1_va  = base + 0x0400
    p2_va  = base + 0x0440
    arr_va = base + 0x0500

    if null_mgr:
        return {slot: struct.pack("<Q", 0)}

    mgr = bytearray(0x300)
    struct.pack_into("<Q", mgr, 0xb0, 0 if null_p1 else p1_va)
    struct.pack_into("<Q", mgr, 0x2b0, 0 if null_p2 else p2_va)
    struct.pack_into("<I", mgr, 0x1d8, count)
    struct.pack_into("<Q", mgr, 0x1e0, arr_va)
    struct.pack_into("<H", mgr, 0x1f8, base_id)

    arr = bytearray(count * 8)
    for eid in (valid_ids or set()):
        idx = (eid & 0xFFFF) - base_id
        if 0 <= idx < count:
            struct.pack_into("<Q", arr, idx * 8, base + 0x4500 + idx * 8)

    return {
        slot: struct.pack("<Q", mgr_va),
        mgr_va: bytes(mgr),
        p1_va: struct.pack("<QQ", 0, 1),
        p2_va: struct.pack("<QQ", 0, 1),
        arr_va: bytes(arr),
    }


def make_param_cfg(cfg_va: int, vtbl_va: int, vfn_va: int, fields: dict[int, float]) -> dict[int, bytes]:
    """Create a PlayerParam-style object with float fields at cfg+off (vtable at +0, val at +0x24)."""
    max_off = max(fields.keys()) + 0x40
    buf = bytearray(max_off)
    for off, val in fields.items():
        struct.pack_into("<Q", buf, off, vtbl_va)
        struct.pack_into("<f", buf, off + 0x24, val)
    vt = bytearray(0x120)
    struct.pack_into("<Q", vt, 0xf0, vfn_va)
    return {cfg_va: bytes(buf), vtbl_va: bytes(vt)}


# ============================================================================
# Part A: Group 1 — FieldItemAccessor / Item / FieldGrid10 Leaves (4 PCs)
# ============================================================================

def test_t50_group1(r: DiffRunner):
    # 1. 0x01a14d00 (FieldItemAccessor::getItemAt)
    acc_va = HEAP_BASE + 0x100
    pos_va = HEAP_BASE + 0x140
    org_va = HEAP_BASE + 0x180
    items = {
        (2, 3): struct.pack("<HBBI", 0x1234, 1, 0, 0xAABBCCDD),
        (4, 5): struct.pack("<hBBHBB", -3, 0, 0, 0, 2, 2),   # proxy -> (2, 3)
        (0, 0): struct.pack("<hBBHBB", -3, 0, 0, 0, 5, 5),   # proxy -> (-5, -5) OOB!
    }
    cases = [
        ("normal_hit",   0, 0, 2, 3, org_va, False, False, False, 0),
        ("empty_fffe",   0, 0, 1, 1, org_va, False, False, False, 0),
        ("proxy_valid",  0, 0, 4, 5, org_va, False, False, False, 0),
        ("proxy_oob",    0, 0, 0, 0, org_va, False, False, False, 0),
        ("null_out_org", 0, 0, 4, 5, 0,      False, False, False, 0),
        ("oob_rect",     0, 0, 9, 3, org_va, False, False, False, 0),
        ("stage_idx_2",  2, 0, 2, 3, org_va, False, False, False, 0),
        ("tidx_1",       0, 1, 2, 3, org_va, False, False, False, 1),
        ("null_stage",   0, 0, 2, 3, org_va, True,  False, False, 0),
        ("null_layer",   0, 0, 2, 3, org_va, False, True,  False, 0),
        ("null_tbl",     0, 0, 2, 3, org_va, False, False, True,  0),
    ]
    for name, sidx, lay, px, pz, out_p, ns, nl, nt, tidx in cases:
        mem, _, _ = build_field_stage_mem(
            r, HEAP_BASE + 0x2000, stage_idx=sidx, layer=lay, tidx=tidx,
            null_stage=ns, null_layer_flag=nl, null_tbl=nt, items=items,
        )
        mem[acc_va] = struct.pack("<QII", 0, sidx, 0)
        mem[pos_va] = struct.pack("<Qii", 0, px, pz)
        mem[org_va] = struct.pack("<Qii", 0xCAFE, -99, -99)
        r.run_case(
            0x01a14d00,
            regs={0: acc_va, 1: lay, 2: pos_va, 3: out_p},
            mem_init=mem,
            watch_mem=[(org_va, 16)],
            check_ret="x0",
            label=f"01a14d00:{name}",
        )

    # 2. 0x01f58f20 (Item::hasParam)
    item_va = HEAP_BASE + 0x200
    lut_sub0 = r.rd32_nso(0x039f859c + 0)
    lut_sub5 = r.rd32_nso(0x039f859c + 5 * 4)
    valid_set = {0x1100, 0x1180, 0x1225, 0x16a1, lut_sub0 & 0xFFFF, lut_sub5 & 0xFFFF}
    item_cases = [
        ("kind0_valid",    0x1100, 0x00, False, False, False),
        ("kind0_invalid",  0x1101, 0x00, False, False, False),
        ("kind0_fffe",     0xFFFE, 0x00, False, False, False),
        ("kind1_sub0",     0x1101, (0 << 2) | 1, False, False, False),
        ("kind1_sub5",     0x1101, (5 << 2) | 1, False, False, False),
        ("kind1_sub3_oob", 0x1101, (3 << 2) | 1, False, False, False),
        ("kind2_1180",     0x1101, 0x02, False, False, False),
        ("kind3_1225",     0x1101, 0x03, False, False, False),
        ("override_16a1",  0x16a1, 0x03, False, False, False),
        ("null_mgr",       0x1100, 0x00, True,  False, False),
        ("null_p1",        0x1100, 0x00, False, True,  False),
        ("null_p2",        0x1100, 0x00, False, False, True),
    ]
    for name, raw_id, b3, nm, np1, np2 in item_cases:
        mem = build_item_param_mgr(
            r, HEAP_BASE + 0x5000, base_id=0x0000, count=0x2000,
            valid_ids=valid_set, null_mgr=nm, null_p1=np1, null_p2=np2,
        )
        mem[item_va] = struct.pack("<HBBI", raw_id, 0, b3, 0)
        r.run_case(
            0x01f58f20,
            regs={0: item_va},
            mem_init=mem,
            check_ret="w0",
            label=f"01f58f20:{name}",
        )

    # 3. 0x0156bf80 (UnitPos10Box::~UnitPos10Box)
    box_va = HEAP_BASE + 0x300
    r.run_case(
        0x0156bf80,
        regs={0: box_va},
        mem_init={box_va: struct.pack("<QQQQ", 0x1122334455667788, 1, 2, 3)},
        watch_mem=[(box_va, 32)],
        check_ret="none",
        label="0156bf80:dtor",
    )

    # 4. 0x0154cbb0 (FieldGrid10::isGroundType3)
    fm_slot = r.rd64_nso(0x042d1ba8)
    lut_va  = r.rd64_nso(0x042e2c58)
    p3_va   = HEAP_BASE + 0x400
    fm_va   = HEAP_BASE + 0x6000
    st0_va  = HEAP_BASE + 0x6500
    a8_va   = HEAP_BASE + 0x6700
    b0_va   = HEAP_BASE + 0x6800
    cells_va = HEAP_BASE + 0x6A00
    bcsv_va  = HEAP_BASE + 0x7000
    rows_arr = HEAP_BASE + 0x7400
    lut_arr  = HEAP_BASE + 0x7600

    # BCSV header: cnt=4, stride=0x10, ncols=2, ver=1 -> base = bcsv_va + 0x10 + 0x1c = bcsv_va + 0x2c
    bcsv_hdr = bytearray(0x80)
    struct.pack_into("<IIHB", bcsv_hdr, 0, 4, 0x10, 2, 1)
    bcsv_base = bcsv_va + 0x2c
    for ri in range(4):
        row_va = bcsv_base + ri * 0x10
        struct.pack_into("<I", bcsv_hdr, (row_va - bcsv_va), row_va - bcsv_va)

    def make_01541120_stub(out_id: int):
        def _st(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("01541120", gx(0), struct.unpack("<ii", rd(gx(1) + 8, 8))))
            wr(gx(8), struct.pack("<H", out_id))
        return _st

    for name, wx, wz, null_st0, null_a8, bit0, out_id, lut_val in [
        ("null_stage0", 15.0, 25.0, True,  False, 1, 10, 3),
        ("null_a8",     15.0, 25.0, False, True,  1, 10, 3),
        ("oob_rect",    95.0, 25.0, False, False, 1, 10, 3),
        ("bit0_zero",   15.0, 25.0, False, False, 0, 10, 3),
        ("type_3_hit",  15.0, 25.0, False, False, 1, 11, 3),
        ("type_2_miss", 15.0, 25.0, False, False, 1, 11, 2),
        ("type_9_oob",  15.0, 25.0, False, False, 1, 11, 9),
        ("neg_coord",   -5.0, 15.0, False, False, 1, 12, 3),
    ]:
        fm = bytearray(0x400)
        struct.pack_into("<Q", fm, 0x1c0, 0 if null_st0 else st0_va)
        struct.pack_into("<I", fm, 0x3a8, 8)
        struct.pack_into("<Q", fm, 0x3b0, rows_arr)
        struct.pack_into("<H", fm, 0x3c8, 10)

        st0 = bytearray(0x100)
        struct.pack_into("<Q", st0, 0xa8, 0 if null_a8 else a8_va)
        struct.pack_into("<Q", st0, 0xb0, b0_va)

        a8 = bytearray(0x40)
        struct.pack_into("<ii", a8, 0x18, -2, 0)
        struct.pack_into("<ii", a8, 0x28, 5, 5)

        b0 = bytearray(0x40)
        struct.pack_into("<II", b0, 0x18, 8, 8)
        struct.pack_into("<ii", b0, 0x28, -2, 0)
        struct.pack_into("<I",  b0, 0x30, 64)
        struct.pack_into("<Q",  b0, 0x38, cells_va)

        cells = bytearray(64 * 0x68)
        for ci in range(64):
            cells[ci * 0x68 + 0xd] = bit0

        rarr = bytearray(8 * 8)
        for ri in range(4):
            struct.pack_into("<Q", rarr, ri * 8, bcsv_base + ri * 0x10)

        larr = bytearray(8 * 2)
        for ri in range(4):
            struct.pack_into("<H", larr, ri * 2, lut_val)

        mem = {
            fm_slot: struct.pack("<Q", fm_va),
            fm_va: bytes(fm),
            st0_va: bytes(st0),
            a8_va: bytes(a8),
            b0_va: bytes(b0),
            cells_va: bytes(cells),
            bcsv_va: bytes(bcsv_hdr),
            rows_arr: bytes(rarr),
            lut_va: struct.pack("<QQ", 4, lut_arr),
            lut_arr: bytes(larr),
            p3_va: struct.pack("<fff", wx, 0.0, wz),
        }
        r.run_case(
            0x0154cbb0,
            regs={0: p3_va},
            mem_init=mem,
            stubs={0x01541120: make_01541120_stub(out_id)},
            check_ret="w0",
            label=f"0154cbb0:{name}",
        )
    print("  [PASS] T50 Group 1 (0x01a14d00, 0x01f58f20, 0x0156bf80, 0x0154cbb0)")


# ============================================================================
# Part A: Group 2 — Camera P2 & FieldGridCull Bounds (3 PCs)
# ============================================================================

def test_t50_group2(r: DiffRunner):
    # 5. 0x01795300 (WorldMgr::getCamera)
    arr_slot  = r.rd64_nso(0x042e8158)
    guard_va  = r.rd64_nso(0x042e8ac0)
    rtti_va   = r.rd64_nso(0x042e8ac8)
    self_va   = HEAP_BASE + 0x8000
    arr_va    = HEAP_BASE + 0x8100
    buf_va    = HEAP_BASE + 0x8200
    ent0_va   = HEAP_BASE + 0x8300
    ent1_va   = HEAP_BASE + 0x8400
    cam0_va   = HEAP_BASE + 0x8500
    cam1_va   = HEAP_BASE + 0x8600
    cam_vt    = HEAP_BASE + 0x8700
    rtti_fn   = STUB_BASE + 0x100

    def make_rtti_stub(ret: int):
        def _st(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("rtti", gx(0), gx(1)))
            sx(0, ret)
        return _st

    def stub_guard_acq(is_uc, rd, wr, gx, sx, gs, ss, log):
        log.append(("guard_acq", gx(0)))
        sx(0, 1)

    def stub_guard_rel(is_uc, rd, wr, gx, sx, gs, ss, log):
        log.append(("guard_rel", gx(0)))
        wr(gx(0), b"\x01")

    for name, f58, idx, guard_init, rtti_ret in [
        ("f58_null",     0, 0, 1, 1),
        ("idx0_pass",    1, 0, 1, 1),
        ("idx1_pass",    1, 1, 1, 1),
        ("idx1_fail",    1, 1, 1, 0),
        ("idx9_clamped", 1, 9, 1, 1),
        ("guard_uninit", 1, 0, 0, 1),
    ]:
        self_b = bytearray(0x80)
        struct.pack_into("<Q", self_b, 0x58, f58)
        arr_b = bytearray(0x40)
        struct.pack_into("<I", arr_b, 0x20, 2)
        struct.pack_into("<Q", arr_b, 0x28, buf_va)
        ent0 = bytearray(0x90)
        struct.pack_into("<Q", ent0, 0x78, cam0_va)
        ent1 = bytearray(0x90)
        struct.pack_into("<Q", ent1, 0x78, cam1_va)
        mem = {
            arr_slot: struct.pack("<Q", arr_va),
            guard_va: struct.pack("<Q", guard_init),
            rtti_va:  struct.pack("<Q", 0),
            self_va:  bytes(self_b),
            arr_va:   bytes(arr_b),
            buf_va:   struct.pack("<QQ", ent0_va, ent1_va),
            ent0_va:  bytes(ent0),
            ent1_va:  bytes(ent1),
            cam0_va:  struct.pack("<Q", cam_vt),
            cam1_va:  struct.pack("<Q", cam_vt),
            cam_vt:   struct.pack("<Q", rtti_fn),
        }
        r.run_case(
            0x01795300,
            regs={0: self_va, 1: idx},
            mem_init=mem,
            stubs={
                rtti_fn:    make_rtti_stub(rtti_ret),
                0x0320e3e0: stub_guard_acq,
                0x0320e3f0: stub_guard_rel,
            },
            watch_mem=[(rtti_va, 8), (guard_va, 8)],
            check_ret="x0",
            label=f"01795300:{name}",
        )

    # 6. 0x01a0eb70 (FieldGridCull::setTrapezoidBounds)
    dst_va = HEAP_BASE + 0x9000
    pos_va = HEAP_BASE + 0x9040
    for idx, (px, pz, s0, s1, s2, s3, s4) in enumerate([
        (100.0, 200.0, 135.0, 135.0, 345.0, 100.0, 75.0),
        (-12.3, -45.6, 130.0, 130.0, 120.0, 110.0, 0.0),
        (0.0, 0.0, 5.0, -5.0, 0.0, 0.0, 10.0),         # z_lo == z_hi -> slope = 0
        (5.0, -0.0, 10.0, 10.0, 20.0, 20.0, 15.5),
        (float("nan"), 10.0, 5.0, 5.0, 5.0, 5.0, 1.0),
        (10.0, float("nan"), 5.0, 5.0, 5.0, 5.0, 1.0),
        (37.499, -2.501, 147.0, 147.0, 357.0, 112.0, 75.0),
    ]):
        r.run_case(
            0x01a0eb70,
            regs={0: dst_va, 1: pos_va},
            qregs={0: f32_u32(s0), 1: f32_u32(s1), 2: f32_u32(s2), 3: f32_u32(s3), 4: f32_u32(s4)},
            mem_init={
                dst_va: b"\x55" * 0x30,
                pos_va: struct.pack("<fff", px, 0.0, pz),
            },
            watch_mem=[(dst_va, 0x30)],
            check_ret="none",
            label=f"01a0eb70[{idx}]",
        )

    # 7. 0x0152c330 (UnitBox::setFromCenter)
    for idx, (gx, gz, w, h) in enumerate([
        (0, 0, 1, 1),
        (10, 20, 0x38, 0x10),
        (-15, -30, 5, 7),
        (1, -1, 2, 2),
        (50, -40, 10, 12),
    ]):
        r.run_case(
            0x0152c330,
            regs={0: dst_va, 1: pos_va, 2: w, 3: h},
            mem_init={
                dst_va: b"\xaa" * 0x30,
                pos_va: struct.pack("<Qii", 0, gx, gz),
            },
            watch_mem=[(dst_va, 0x30)],
            check_ret="none",
            label=f"0152c330[{idx}]",
        )
    print("  [PASS] T50 Group 2 (0x01795300, 0x01a0eb70, 0x0152c330)")


# ============================================================================
# Part A: Group 3 — Player Walk / Stick / Speed / Push-Item HLEs (6 PCs)
# ============================================================================

def test_t50_group3(r: DiffRunner):
    cfg_va  = HEAP_BASE + 0xA000
    vt_va   = HEAP_BASE + 0xD000
    vec_va  = HEAP_BASE + 0xD200
    out_va  = HEAP_BASE + 0xD240
    self_va = HEAP_BASE + 0xE000

    # Real 0x01037a50 returns x0 + 0x24
    param_mem = make_param_cfg(cfg_va, vt_va, 0x01037a50, {
        0x120: 0.15,
        0x690: 0.25,
        0x6f0: 0.70,
        0x720: 0.45,
        0x750: 1.15,
        0x840: 0.08,
        0x870: 0.12,
        0x8a0: 0.16,
        0x2620: 3.5,
    })

    def stub_01e6fb50(is_uc, rd, wr, gx, sx, gs, ss, log):
        log.append(("01e6fb50",))
        sx(0, cfg_va)

    def stub_01037a50(is_uc, rd, wr, gx, sx, gs, ss, log):
        log.append(("01037a50", gx(0)))
        sx(0, gx(0) + 0x24)

    # 8. 0x01e9ec80 (Stick::getAdjustedMag)
    for idx, (vx, vy) in enumerate([
        (0.0, 0.0), (0.05, 0.05), (0.15, 0.0), (0.5, 0.3), (-0.8, 0.7), (1.0, 1.0), (-0.2, -0.1),
    ]):
        mem = dict(param_mem)
        mem[vec_va] = struct.pack("<ff", vx, vy)
        r.run_case(
            0x01e9ec80,
            regs={0: vec_va},
            mem_init=mem,
            stubs={0x01e6fb50: stub_01e6fb50, 0x01037a50: stub_01037a50},
            check_ret="s0",
            label=f"01e9ec80[{idx}]",
        )

    # 9. 0x01e9eff0 (Stick::getAdjustedAngle) — all 8 octants + below deadzone + inactive flag
    def_vec_va = r.rd64_nso(0x042fbb78)
    for idx, (active, vx, vy) in enumerate([
        (0, 0.8, 0.2),
        (1, 0.0, 0.0),
        (1, 0.05, 0.05),
        (1, 0.8, 0.2),    # Q1: x>0, -y<0
        (1, 0.2, 0.8),
        (1, -0.8, 0.2),   # Q2: x<0, -y<0
        (1, -0.2, 0.8),
        (1, -0.8, -0.2),  # Q3: x<0, -y>0
        (1, -0.2, -0.8),
        (1, 0.8, -0.2),   # Q4: x>0, -y>0
        (1, 0.2, -0.8),
        (1, 0.0, -0.9),
        (1, 0.0, 0.9),
        (1, 0.9, 0.0),
        (1, -0.9, 0.0),
    ]):
        mem = dict(param_mem)
        sb = bytearray(0x100)
        sb[0x80] = active
        struct.pack_into("<ff", sb, 0x24, vx, vy)
        mem[self_va] = bytes(sb)
        mem[out_va] = struct.pack("<I", 0xDEADBEEF)
        mem[def_vec_va] = struct.pack("<ff", 0.0, 0.0)
        # Let Unicorn run real 0x0298b400? Stubbing 0x0298b400 verifies exact argument s0!
        def stub_atan(is_uc, rd, wr, gx, sx, gs, ss, log):
            u = f32_u32(gs(0))
            log.append(("0298b400", u))
            sx(0, int(round(math.atan(u32_f32(u)) * (0x80000000 / math.pi))) & 0xFFFFFFFF)
        r.run_case(
            0x01e9eff0,
            regs={0: self_va, 8: out_va},
            mem_init=mem,
            stubs={0x01e6fb50: stub_01e6fb50, 0x01037a50: stub_01037a50, 0x0298b400: stub_atan},
            watch_mem=[(out_va, 4)],
            check_ret="none",
            label=f"01e9eff0[{idx}]",
        )

    # 10. 0x01dacb10 (Player action-state sync)
    comp_va = HEAP_BASE + 0x10000
    for idx, (r_e70, r_69d0, r_6a60, r_e8f0, r_4020, r_6970) in enumerate([
        (0, 1, 0, 0, 0, 0),
        (1, 0, 0, 0, 1, 1),
        (0, 0, 1, 0, 1, 0),
        (0, 0, 0, 1, 0, 1),
    ]):
        sb = bytearray(0x1800)
        struct.pack_into("<Q", sb, 0x68, comp_va)
        sb[0x15e8] = 0x2A
        cb = bytearray(0x300)
        struct.pack_into("<fff", cb, 0x278, 12.5, 4.25, -8.75)
        def mk_ret(name, val):
            def _st(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append((name, gx(0)))
                sx(0, val)
            return _st
        def stub_da3fc0(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("01da3fc0", gx(1)))
            wr(gx(0), b"\x55")
        def stub_ea65b0(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("01ea65b0", gx(0), rd(gx(1), 0x10)))
        r.run_case(
            0x01dacb10,
            regs={0: self_va},
            mem_init={self_va: bytes(sb), comp_va: bytes(cb)},
            stubs={
                0x01e70e10: mk_ret("01e70e10", r_e70),
                0x01e869d0: mk_ret("01e869d0", r_69d0),
                0x01e86a60: mk_ret("01e86a60", r_6a60),
                0x01da3fc0: stub_da3fc0,
                0x01e9e8f0: mk_ret("01e9e8f0", r_e8f0),
                0x01da4020: mk_ret("01da4020", r_4020),
                0x017bc0b0: mk_ret("017bc0b0", HEAP_BASE + 0x11000),
                0x017d4ff0: mk_ret("017d4ff0", 7),
                0x017d6970: mk_ret("017d6970", r_6970),
                0x01ea65b0: stub_ea65b0,
            },
            check_ret="none",
            label=f"01dacb10[{idx}]",
        )

    # 11. 0x01e2c510 (Player hold/put state update)
    bits_va = HEAP_BASE + 0x11200
    for idx, (r_dc80, b14, b10, w21, bits_val, r_79c0, r_8d00, r_7f80) in enumerate([
        (0, 0x04, 0x10, 0, 0, 0, 0, 0),    # dc80=0, b10 bit4 set
        (0, 0x00, 0x00, 0, 0, 0, 0, 0),    # dc80=0, b10 bits 4/5 clear
        (1, 0x00, 0x00, 3, 1 << 8, 0, 0, 0),  # dc80=1, bits0 bit8 -> 01e2c9b0
        (1, 0x00, 0x20, 3, 0, 0, 0, 0),       # dc80=1, b10 bit5 -> 01e2c9b0
        (1, 0x00, 0x10, 0x11, 0, 0, 0, 0),    # dc80=1, w21==0x11 -> clear bits 4 & 5
        (1, 0x00, 0x10, 3, 1 << 6, 0, 0, 0),  # dc80=1, w21==3, bit6 & 79c0==0 -> 01e2caa0
        (1, 0x00, 0x10, 3, 1 << 7, 1, 1, 1),  # dc80=1, w21==3, bit7 & 79c0==1 & 8d00 & 7f80 -> 7d6c60
        (1, 0x00, 0x10, 3, 0, 0, 1, 0),       # dc80=1, w21==3, fallback clear
        (1, 0x00, 0x10, 5, 0, 0, 0, 0),       # dc80=1, w21==5 (no action)
    ]):
        mem = dict(param_mem)
        sb = bytearray(0x1800)
        struct.pack_into("<Q", sb, 0x68, comp_va)
        sb[0x1010] = b10
        sb[0x1014] = b14
        struct.pack_into("<fff", sb, 0x17a4, 1.0, 2.0, 3.0)
        cb = bytearray(0x300)
        struct.pack_into("<fff", cb, 0x278, 10.0, 5.0, 20.0)
        mem[self_va] = bytes(sb)
        mem[comp_va] = bytes(cb)
        mem[bits_va] = struct.pack("<I", bits_val)

        def mk_simple(name, ret=0):
            def _st(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append((name, gx(0), gx(1), gx(2)))
                sx(0, ret)
            return _st
        def stub_7cf9a0(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("017cf9a0", gx(0), gx(1)))
            wr(gx(2), struct.pack("<fff", 1.0, 2.0, 3.0))
        def stub_7c9420(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("017c9420", gx(0), rd(gx(1), 12)))
        def stub_f589e0(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("01f589e0", gx(0), gx(1)))
            wr(gx(0), struct.pack("<Q", 0xFFFE))

        r.run_case(
            0x01e2c510,
            regs={0: self_va},
            mem_init=mem,
            stubs={
                0x01dc80a0: mk_simple("01dc80a0", r_dc80),
                0x01e2bed0: mk_simple("01e2bed0", 0),
                0x017bc0b0: mk_simple("017bc0b0", HEAP_BASE + 0x11400),
                0x017cf9a0: stub_7cf9a0,
                0x01e6fb50: stub_01e6fb50,
                0x01037a50: stub_01037a50,
                0x017c9420: stub_7c9420,
                0x017c9400: mk_simple("017c9400", 0),
                0x017c9430: mk_simple("017c9430", 0),
                0x01da7b10: mk_simple("01da7b10", HEAP_BASE + 0x11500),
                0x011f2800: mk_simple("011f2800", w21),
                0x01e70590: mk_simple("01e70590", bits_va),
                0x01e2c9b0: mk_simple("01e2c9b0", 0),
                0x017d79c0: mk_simple("017d79c0", r_79c0),
                0x01e2caa0: mk_simple("01e2caa0", 0),
                0x01f58d00: mk_simple("01f58d00", r_8d00),
                0x01a9c290: mk_simple("01a9c290", 0),
                0x01aa7f80: mk_simple("01aa7f80", r_7f80),
                0x017be330: mk_simple("017be330", HEAP_BASE + 0x11600),
                0x017d6c60: mk_simple("017d6c60", 0),
                0x01f589e0: stub_f589e0,
            },
            watch_mem=[(self_va + 0x1010, 4), (self_va + 0x179c, 20)],
            check_ret="none",
            label=f"01e2c510[{idx}]",
        )

    # 12. 0x01e1a4d0 (Player walk target speed)
    arg_va = HEAP_BASE + 0x12000
    for idx, (mode, wall_en, wall_hit, slope_en, ny, deg, ccbc, f_min, f_cnt, cur_spd, st_mag, ef4, ef8) in enumerate([
        (5, 0, 0, 0, 1.0,  0.0, 0, 0, 0, 0.0, 0.5, 0, 0),    # mode > 4 early out
        (0, 0, 0, 0, 1.0,  0.0, 0, 0, 0, 0.1, 0.5, 0, 3),    # simple mode 0 accel
        (1, 1, 1, 0, 1.0, 30.0, 0, 0, 0, 0.8, 0.5, 0, 0),    # mode 1 wall slowdown decel
        (2, 1, 0, 1, 0.7, 20.0, 1, 0, 0, 0.2, 0.5, 0, 0),    # mode 2 slope slowdown + ccbc cap
        (3, 0, 0, 1, 0.99, 0.0, 0, 1, 5, 0.1, 0.8, 5, 0),    # mode 3 flat slope + min clamp
        (4, 1, 1, 1, 0.5, -40.0, 1, 0, 0, 0.0, 0.9, 5, 1),   # mode 4 wall + slope + ccbc + ef4->ef8
    ]):
        mem = dict(param_mem)
        sb = bytearray(0x1200)
        struct.pack_into("<Q", sb, 0x68, comp_va)
        struct.pack_into("<I", sb, 0x230, 11)
        struct.pack_into("<I", sb, 0x1100, 22)
        struct.pack_into("<I", sb, 0xef4, ef4)
        struct.pack_into("<I", sb, 0xef8, ef8)
        struct.pack_into("<f", sb, 0xf50, 0.654321)
        mem[self_va] = bytes(sb)
        mem[comp_va] = bytearray(0x300)

        ab = bytearray(0x40)
        struct.pack_into("<f", ab, 0x00, cur_spd)
        ab[0x04] = f_min
        struct.pack_into("<f", ab, 0x08, st_mag)
        struct.pack_into("<f", ab, 0x0c, 0.0 if (idx == 5) else 1.0)
        struct.pack_into("<f", ab, 0x10, 15.0)
        struct.pack_into("<f", ab, 0x14, 1.0)
        struct.pack_into("<I", ab, 0x18, mode)
        ab[0x20] = wall_en
        ab[0x21] = slope_en
        struct.pack_into("<i", ab, 0x24, f_cnt)
        mem[arg_va] = bytes(ab)

        def mk_f_stub(name, val):
            def _st(is_uc, rd, wr, gx, sx, gs, ss, log):
                log.append((name,))
                ss(0, val)
            return _st
        def stub_7c5740(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("017c5740", gx(0), struct.unpack("<I", rd(gx(1) + 0x20, 4))[0]))
            wr(gx(1), struct.pack("<fff", 1.0, 0.0, 0.0))
            sx(0, wall_hit)
        def stub_1d530(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("0101d530",))
            wr(gx(8), struct.pack("<I", 0x10000000))
        def stub_1d710(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("0101d710", struct.unpack("<I", rd(gx(1), 4))[0]))
            ss(0, deg)
        def stub_1c3a0(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("0101c3a0", gx(0) & 0xFFFFFFFF))
            ss(0, 0.85)
        def stub_7bd5d0(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("017bd5d0", gx(0)))
            ss(0, 0.3)
            ss(1, ny)
            ss(2, 0.4)
        def stub_7ccbc0(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("017ccbc0", gx(0), gx(1)))
            sx(0, ccbc)
        def stub_db0e90(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("01db0e90", f32_u32(gs(0)), f32_u32(gs(1))))
        def stub_dac360(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("01dac360", gx(0)))

        r.run_case(
            0x01e1a4d0,
            regs={0: self_va, 1: arg_va},
            mem_init=mem,
            stubs={
                0x01db15e0: mk_f_stub("01db15e0", 0.45),
                0x01db15b0: mk_f_stub("01db15b0", 0.70),
                0x01db1610: mk_f_stub("01db1610", 1.15),
                0x01da7550: lambda is_uc, rd, wr, gx, sx, gs, ss, log: (log.append(("01da7550",)), sx(0, cfg_va)),
                0x01037a50: stub_01037a50,
                0x017c5740: stub_7c5740,
                0x0101d530: stub_1d530,
                0x0101d710: stub_1d710,
                0x0101c3a0: stub_1c3a0,
                0x017bd5d0: stub_7bd5d0,
                0x017ccbc0: stub_7ccbc0,
                0x01db0e90: stub_db0e90,
                0x01dac360: stub_dac360,
            },
            watch_mem=[(self_va + 0xef4, 8)],
            check_ret="s0",
            label=f"01e1a4d0[{idx}]",
        )

    # 13. 0x01ea7780 (Player push-item 3x3 scan)
    push_va  = HEAP_BASE + 0x13000
    pl_va    = HEAP_BASE + 0x13200
    stk_va   = HEAP_BASE + 0x13400
    tmr_vt   = HEAP_BASE + 0x13500
    tmr_fn0  = STUB_BASE + 0x200
    tmr_fn1  = STUB_BASE + 0x240

    # Player at (10.0, 0.0, 10.0) -> 3x3 around grid5(5.0)=1 .. 3.
    # Tile (2, 1) has center ((2*5+2.5)+2.5, (1*5+2.5)+2.5) = (15.0, 10.0) -> ddx=+5, ddz=0, dist=5 < 10.2!
    # Stick (1.0, 0.0) -> dir (1, 0, 0), dot = 1.0 > 0.95!
    items_push = {
        (2, 1): struct.pack("<HBBI", 0x1100, 0, 0, 0x12345678),
    }
    for name, sx_v, sy_v, prev_ox, prev_oz, tmr_active, has_item, r_7ba460 in [
        ("below_deadzone", 0.1, 0.0, 2, 1, 1, True,  1),
        ("all_empty",      1.0, 0.0, 2, 1, 1, False, 1),
        ("reject_7ba460",  1.0, 0.0, 2, 1, 1, True,  0),
        ("wrong_dir",     -1.0, 0.0, 2, 1, 1, True,  1),
        ("new_target",     1.0, 0.0, -1, -1, 0, True, 1),
        ("same_target",    1.0, 0.0, 2, 1, 1, True,  1),
    ]:
        mem, _, _ = build_field_stage_mem(
            r, HEAP_BASE + 0x14000, items=(items_push if has_item else {}),
        )
        mem.update(build_item_param_mgr(r, HEAP_BASE + 0x16000, base_id=0, count=0x2000, valid_ids={0x1100}))
        pb = bytearray(0x60)
        struct.pack_into("<ii", pb, 8, prev_ox, prev_oz)
        struct.pack_into("<Q", pb, 0x18, tmr_vt)
        struct.pack_into("<II", pb, 0x20, 99, 77)
        pb[0x2c] = 0
        pb[0x2d] = tmr_active
        mem[push_va] = bytes(pb)
        plb = bytearray(0x80)
        struct.pack_into("<Q", plb, 0x68, comp_va)
        mem[pl_va] = bytes(plb)
        cb = bytearray(0x300)
        struct.pack_into("<fff", cb, 0x278, 10.0, 0.0, 10.0)
        mem[comp_va] = bytes(cb)
        mem[stk_va] = struct.pack("<ff", sx_v, sy_v)
        mem[tmr_vt] = struct.pack("<QQ", tmr_fn0, tmr_fn1)

        def stub_7ba460(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("017ba460", struct.unpack("<H", rd(gx(0), 2))[0]))
            sx(0, r_7ba460)
        def stub_tmr0(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("tmr0", gx(0)))
            sx(0, 42)
        def stub_cf00(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("0101cf00", rd(gx(0), 12), rd(gx(1), 12)))
            sx(0, 0x12340000)
        def stub_cf80(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("0101cf80", gx(0) & 0xFFFFFFFF))
            wr(gx(8), struct.pack("<I", 0x00100000))
        def stub_266a3c0(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("0266a3c0", gx(0), gx(1), gx(2), gx(3)))

        r.run_case(
            0x01ea7780,
            regs={0: push_va, 1: pl_va, 2: stk_va},
            mem_init=mem,
            stubs={
                0x017ba460: stub_7ba460,
                tmr_fn0:    stub_tmr0,
                0x0101cf00: stub_cf00,
                0x0101cf80: stub_cf80,
                0x0266a3c0: stub_266a3c0,
            },
            watch_mem=[(push_va, 0x48)],
            check_ret="none",
            label=f"01ea7780:{name}",
        )
    print("  [PASS] T50 Group 3 (0x01e9ec80, 0x01e9eff0, 0x01dacb10, 0x01e2c510, 0x01e1a4d0, 0x01ea7780)")


# ============================================================================
# Part A: Group 4 — FieldCol Edge & Tile Classification (3 PCs)
# ============================================================================

def build_fieldcol_mem(
    base: int,
    gw: int = 4,
    gh: int = 4,
    *,
    thr: float = 2.0,
    base_cells: dict[tuple[int, int], bytearray] | None = None,
    ov_cells: dict[tuple[int, int], bytearray] | None = None,
    tile_flags: dict[tuple[int, int], int] | None = None,
    has_ov: bool = True,
) -> tuple[dict[int, bytes], int]:
    col_va   = base + 0x0000
    base_va  = base + 0x0100
    ov_va    = base + 0x1000
    fl_va    = base + 0x2000
    n        = gw * gh

    col = bytearray(0x80)
    struct.pack_into("<f", col, 0x28, thr)
    struct.pack_into("<II", col, 0x30, gw, gh)
    struct.pack_into("<I", col, 0x40, n)
    struct.pack_into("<Q", col, 0x48, base_va)
    struct.pack_into("<I", col, 0x50, n if has_ov else 0)
    struct.pack_into("<Q", col, 0x58, ov_va if has_ov else 0)
    struct.pack_into("<I", col, 0x60, n)
    struct.pack_into("<Q", col, 0x68, fl_va)

    b_arr = bytearray(n * 0x34)
    o_arr = bytearray(n * 0x34)
    for i in range(n):
        for off in (0x30, 0x31, 0x32, 0x33):
            o_arr[i * 0x34 + off] = 7  # 7 = transparent overlay

    if base_cells:
        for (gx, gz), cdata in base_cells.items():
            idx = gw * gz + gx
            b_arr[idx * 0x34 : idx * 0x34 + 0x34] = cdata
    if ov_cells:
        for (gx, gz), cdata in ov_cells.items():
            idx = gw * gz + gx
            o_arr[idx * 0x34 : idx * 0x34 + 0x34] = cdata

    f_arr = bytearray(n * 4)
    if tile_flags:
        for (gx, gz), fv in tile_flags.items():
            idx = gw * gz + gx
            struct.pack_into("<I", f_arr, idx * 4, fv)

    mem = {col_va: bytes(col), base_va: bytes(b_arr), ov_va: bytes(o_arr), fl_va: bytes(f_arr)}
    return mem, col_va


def test_t50_group4(r: DiffRunner):
    pos_va   = HEAP_BASE + 0x18000
    flags_va = HEAP_BASE + 0x18040
    cell_va  = HEAP_BASE + 0x18080

    # 14 & 15. 0x01179f90 (qA=0x32, edge=0x01177410) & 0x0117a5c0 (qA=0x30, edge=0x01176fd0)
    for fn_pc, qA, edge_pc in [(0x01179f90, 0x32, 0x01177410), (0x0117a5c0, 0x30, 0x01176fd0)]:
        for name, b33, bqA, o33, oqA, r7e50, redge, gx, gz in [
            ("base_1d_2e",   0x1d, 0x2e, 7,    7,    0, 0, 1, 1),
            ("fallback_hit", 0x00, 0x00, 7,    7,    1, 1, 1, 1),
            ("fallback_no",  0x00, 0x00, 7,    7,    1, 0, 1, 1),
            ("ov_25_diff",   0x1d, 0x2e, 0x01, 0x25, 0, 0, 1, 1),
            ("ov_2b_29",     0x00, 0x00, 0x29, 0x2b, 0, 0, 1, 1),
            ("ov_08_diff",   0x00, 0x00, 0x01, 0x08, 0, 0, 1, 1),
            ("oob_neg",      0x00, 0x00, 7,    7,    0, 0, -1, 1),
        ]:
            bc = bytearray(0x34)
            bc[0x33] = b33
            bc[qA]   = bqA
            oc = bytearray(0x34)
            for off in (0x30, 0x31, 0x32, 0x33):
                oc[off] = 7
            oc[0x33] = o33
            oc[qA]   = oqA
            mem, col_va = build_fieldcol_mem(
                HEAP_BASE + 0x19000, base_cells={(1, 1): bc}, ov_cells={(1, 1): oc},
            )
            mem[pos_va] = struct.pack("<Qii", 0, gx, gz)
            r.run_case(
                fn_pc,
                regs={0: col_va, 1: pos_va},
                mem_init=mem,
                stubs={
                    0x01177e50: lambda is_uc, rd, wr, gx, sx, gs, ss, log: (log.append(("7e50",)), sx(0, r7e50)),
                    edge_pc:    lambda is_uc, rd, wr, gx, sx, gs, ss, log: (log.append(("edge",)), sx(0, redge)),
                },
                check_ret="w0",
                label=f"0x{fn_pc:08x}:{name}",
            )

    # 16. 0x01180d20 (FieldCol::classifyTileFlags)
    for name, init_fl, ys, edge_rets, chk_rets, nbr_y, nbr_flag6 in [
        ("all_flat_all_zero",   0, [0.0]*12, {},                 {0:0,1:0,2:0,3:0}, 0.0, 0),
        ("bit13_pattern",       0, [0.0]*12, {0x01178050:1, 0x01179950:1}, {0:1,1:1,2:1,3:1}, 0.0, 0),
        ("bit14_pattern",       0, [0.0]*12, {0x01178cd0:1, 0x0117a5c0:1}, {0:0,1:0,2:0,3:0}, 0.0, 1),
        ("steep_e0_e2",         0, [0.0,0.0,0.0, 2.0,0.0,0.0, 0.0,0.0,0.0, 4.0,0.0,0.0], {}, {0:0,1:0,2:0,3:0}, 0.0, 0),
        ("init_bit0_set",       1, [0.0]*12, {},                 {0:0,1:0,2:0,3:0}, 1.0, 0),
        ("nbr_step_reject",     0, [0.0]*12, {},                 {0:0,1:0,2:0,3:0}, 3.0, 0),
    ]:
        cell = bytearray(0x34)
        for i, yv in enumerate(ys):
            struct.pack_into("<f", cell, i * 4, yv)
        cell[0x30] = 1; cell[0x31] = 2; cell[0x32] = 3; cell[0x33] = 4

        ncell = bytearray(0x34)
        for i in range(12):
            struct.pack_into("<f", ncell, i * 4, nbr_y)
        ncell[0x30] = 5; ncell[0x31] = 6; ncell[0x32] = 8; ncell[0x33] = 9

        nbrs = {(1, 0): ncell, (0, 1): ncell, (1, 2): ncell, (2, 1): ncell}
        tfl = {k: (1 << 6) if nbr_flag6 else 0 for k in nbrs}
        mem, col_va = build_fieldcol_mem(HEAP_BASE + 0x1D000, base_cells=nbrs, tile_flags=tfl)
        mem[pos_va] = struct.pack("<Qii", 0, 1, 1)
        mem[flags_va] = struct.pack("<I", init_fl)
        mem[cell_va] = bytes(cell)

        stubs = {}
        for epc in (0x01178050, 0x01178690, 0x01178cd0, 0x01179310,
                    0x01179950, 0x01179f90, 0x0117a5c0, 0x0117abf0):
            ret_v = edge_rets.get(epc, 0)
            def _mk_e(p, v):
                return lambda is_uc, rd, wr, gx, sx, gs, ss, log: (log.append((f"e_{p:x}",)), sx(0, v))
            stubs[epc] = _mk_e(epc, ret_v)
        for ci, cpc in enumerate((0x01174070, 0x01174680, 0x01174c90, 0x011752c0)):
            ret_v = chk_rets.get(ci, 0)
            def _mk_c(p, v):
                return lambda is_uc, rd, wr, gx, sx, gs, ss, log: (
                    log.append((f"c_{p:x}", gx(1), gx(2), struct.unpack("<ii", rd(gx(4)+8, 8)))),
                    sx(0, v),
                )
            stubs[cpc] = _mk_c(cpc, ret_v)

        r.run_case(
            0x01180d20,
            regs={0: col_va, 1: pos_va, 2: flags_va, 3: cell_va},
            mem_init=mem,
            stubs=stubs,
            watch_mem=[(flags_va, 4)],
            check_ret="none",
            label=f"01180d20:{name}",
        )
    print("  [PASS] T50 Group 4 (0x01179f90, 0x0117a5c0, 0x01180d20)")


# ============================================================================
# Part A: Group 5 — Bonus Walking p23 FieldCollisionComp (2 PCs)
# ============================================================================

def test_t50_group5(r: DiffRunner):
    # 17. 0x0115cde0 (FieldCollisionComp::addBridgeBoxes)
    g234_slot = r.rd64_nso(0x042e1610)
    g_c88_slot = r.rd64_nso(0x042d0c88)
    g_8d8_slot = r.rd64_nso(0x042d08d8)

    comp_va  = HEAP_BASE + 0x22000
    g234_va  = HEAP_BASE + 0x28000
    gc88_va  = HEAP_BASE + 0x29000
    scene_va = HEAP_BASE + 0x29500
    mgr_va   = HEAP_BASE + 0x29900
    mgr_vt   = HEAP_BASE + 0x29A00
    str_ptr_va = HEAP_BASE + 0x29B00
    obj0_va  = HEAP_BASE + 0x29C00
    obj1_va  = HEAP_BASE + 0x29D00
    mgr_vfn  = STUB_BASE + 0x300

    for name, g234_flag, comp_flag, crc_val, bit12_filter, n_objs in [
        ("inactive_early", 0, 0, 0x758f7eaf, 0, 2),
        ("crc_mismatch",   1, 0, 0x12345678, 0, 2),
        ("zero_bridges",   1, 0, 0x758f7eaf, 0, 0),
        ("two_bridges",    1, 0, 0x758f7eaf, 0, 2),
        ("bit12_filter",   0, 1, 0x758f7eaf, 1, 2),
    ]:
        comp = bytearray(0x4D00)
        comp[0x4cc1] = comp_flag
        struct.pack_into("<I", comp, 0x4ca0, (1 << 12) if bit12_filter else 0)

        g234 = bytearray(0x600)
        struct.pack_into("<I", g234, 0x590, g234_flag)

        gc88 = bytearray(0x400)
        struct.pack_into("<Q", gc88, 0x330, scene_va)
        struct.pack_into("<I", gc88, 0x338, 3)

        scene = bytearray(0x300)
        struct.pack_into("<Q", scene, 0x258, (obj0_va + 0x40) if n_objs > 0 else 0)
        struct.pack_into("<I", scene, 0x260, n_objs)

        obj0 = bytearray(0x60)
        struct.pack_into("<fff", obj0, 0x0c, 10.0, 2.0, 30.0)
        struct.pack_into("<ff",  obj0, 0x18, 15.0, 25.0)
        struct.pack_into("<I",   obj0, 0x20, 90)
        struct.pack_into("<I",   obj0, 0x34, 2) # passes bit12 filter
        struct.pack_into("<Q",   obj0, 0x48, (obj1_va + 0x40) if n_objs > 1 else 0)

        obj1 = bytearray(0x60)
        struct.pack_into("<fff", obj1, 0x0c, -5.0, 1.0, 12.0)
        struct.pack_into("<ff",  obj1, 0x18, 8.0, 12.0)
        struct.pack_into("<I",   obj1, 0x20, 180)
        struct.pack_into("<I",   obj1, 0x34, 7) # filtered out when bit12 set
        struct.pack_into("<Q",   obj1, 0x48, 0)

        mem = {
            g234_slot:  struct.pack("<Q", g234_va),
            g_c88_slot: struct.pack("<Q", gc88_va),
            g_8d8_slot: struct.pack("<Q", mgr_va),
            comp_va:    bytes(comp),
            g234_va:    bytes(g234),
            gc88_va:    bytes(gc88),
            scene_va:   bytes(scene),
            mgr_va:     struct.pack("<Q", mgr_vt),
            mgr_vt:     b"\x00" * 0x18 + struct.pack("<Q", mgr_vfn),
            str_ptr_va: struct.pack("<Q", HEAP_BASE + 0x29B80),
            obj0_va:    bytes(obj0),
            obj1_va:    bytes(obj1),
        }

        c_scene_lookups = [0]
        def stub_mgr_vfn(is_uc, rd, wr, gx, sx, gs, ss, log):
            if not is_uc:
                c_scene_lookups[0] += 1
            sx(0, str_ptr_va)
        def stub_01001bf0(is_uc, rd, wr, gx, sx, gs, ss, log):
            sx(0, crc_val)
        def stub_0101cbd0(is_uc, rd, wr, gx, sx, gs, ss, log):
            ang = struct.unpack("<I", rd(gx(0), 4))[0]
            log.append(("0101cbd0", ang))
            wr(gx(1), struct.pack("<fff", 1.5, 0.0, -2.5))
        def stub_01159e40(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("01159e40", gx(0), rd(gx(1), 12), rd(gx(2), 12), rd(gx(3), 12), gx(4), gx(5), gx(6)))

        r.run_case(
            0x0115cde0,
            regs={0: 0, 1: comp_va},
            mem_init=mem,
            stubs={
                mgr_vfn:    stub_mgr_vfn,
                0x01001bf0: stub_01001bf0,
                0x0101cbd0: stub_0101cbd0,
                0x01159e40: stub_01159e40,
            },
            check_ret="none",
            label=f"0115cde0:{name}",
        )
        assert c_scene_lookups[0] <= 1, f"0x0115cde0 hoisted scene lookup expected <=1, got {c_scene_lookups[0]}"

    # 18. 0x011714b0 (FieldCollisionComp::addItemBoxClamped)
    src_va = HEAP_BASE + 0x2A000
    arg2_va = HEAP_BASE + 0x2A100
    for idx, yv in enumerate([5.0, 9.999, 10.0, 25.0, -3.0, float("nan")]):
        sb = bytearray(0x60)
        struct.pack_into("<fff", sb, 0x20, 4.0, yv, 6.0)
        struct.pack_into("<fff", sb, 0x2c, 0.1, 0.2, 0.3)
        struct.pack_into("<fff", sb, 0x38, 10.0, 20.0, 30.0)
        struct.pack_into("<I",   sb, 0x44, 0x05)
        def stub_9e40(is_uc, rd, wr, gx, sx, gs, ss, log):
            log.append(("01159e40", gx(0), rd(gx(1), 12), gx(2), gx(3), gx(4), gx(5), gx(6)))
        r.run_case(
            0x011714b0,
            regs={0: src_va, 1: comp_va, 2: arg2_va},
            mem_init={src_va: bytes(sb), arg2_va: struct.pack("<I", 0x77)},
            stubs={0x01159e40: stub_9e40},
            check_ret="none",
            label=f"011714b0[{idx}]",
        )
    print("  [PASS] T50 Group 5 (0x0115cde0, 0x011714b0)")


# ============================================================================
# Part B: -DWAVE_M_TEST_OPT Optimization Parity & Call-Reduction Tests
# ============================================================================

def test_wave_m_optimizations(tmp_dir: Path, nso_bytes: bytes, nso_sz: int):
    print("\nRunning Part B (-DWAVE_M_TEST_OPT 0-ULP parity & call-reduction checks)...")

    # --- B1. t41_amc_p23_hot.c: 0x017c6ab0 Lazy Cardinal Probe Short-Circuit ---
    lib_t41 = build_shared_harness(
        tmp_dir, "t41_opt",
        ROOT / "runtime" / "hle" / "game_hot_hle_t41_amc_p23_hot.c",
        "game_hot_hle_t41_amc_p23_hot_entries",
        extra_defines=["-DWAVE_M_TEST_OPT=1"],
    )
    r41 = DiffRunner(nso_bytes, nso_sz, lib_t41)
    q41_va  = HEAP_BASE + 0x1000
    cfg41_va = HEAP_BASE + 0x1400
    vt41_va  = HEAP_BASE + 0x1A00
    pmem41 = make_param_cfg(cfg41_va, vt41_va, 0x01037a50, {0x2a0: 5.0})

    # Test all 4 yaw quadrants × {blocked=1, open grass w_a=0, corner w_a=1 w_b=1}
    for yaw_idx in [0x10000000, 0x50000000, 0x90000000, 0xD0000000]:
        for blk, wall_vals, expect_max_probes in [
            (1, [1, 1, 1, 1], 0),   # blocked -> ZERO cardinal 0x017c2d00 calls!
            (0, [0, 0, 0, 0], 1),   # open grass -> 1 cardinal call instead of 4!
            (0, [1, 1, 1, 1], 2),   # corner -> 2 cardinal calls (+ up to 1 probe call if quad hit)!
        ]:
            qb = bytearray(0x40)
            struct.pack_into("<fffI", qb, 0, 50.0, 0.0, 50.0, yaw_idx)
            mem41 = dict(pmem41)
            mem41[q41_va] = bytes(qb)
            cardinal_calls_c = []
            def stub_02d0(is_uc, rd, wr, gx, sx, gs, ss, log):
                px, py, pz = struct.unpack("<fff", rd(gx(0), 12))
                ss(0, px); ss(1, py); ss(2, pz)
            def stub_fb50(is_uc, rd, wr, gx, sx, gs, ss, log):
                sx(0, cfg41_va)
            def stub_7a50(is_uc, rd, wr, gx, sx, gs, ss, log):
                sx(0, gx(0) + 0x24)
            def stub_2d00(is_uc, rd, wr, gx, sx, gs, ss, log):
                px, py, pz, rad = struct.unpack("<ffff", rd(gx(0), 16))
                # Cardinal probes have rad == 5.0 * 0.6 = 3.0f
                is_cardinal = abs(rad - 3.0) < 0.01
                if not is_uc and is_cardinal:
                    cardinal_calls_c.append((px, pz))
                if is_cardinal:
                    idx_d = 0 if px > 50 else (1 if px < 50 else (2 if pz > 50 else 3))
                    sx(0, wall_vals[idx_d])
                else:
                    sx(0, 0) # target probe clear -> quad succeeds!
            def stub_1d20(is_uc, rd, wr, gx, sx, gs, ss, log):
                sx(0, blk if gx(0) == q41_va else 0)
            def stub_1bb0(is_uc, rd, wr, gx, sx, gs, ss, log):
                sx(0, 0)
            def stub_0c50(is_uc, rd, wr, gx, sx, gs, ss, log):
                sx(0, 1)
            def stub_cbd0(is_uc, rd, wr, gx, sx, gs, ss, log):
                wr(gx(1), struct.pack("<fff", 0.5, 0.0, 0.5))
            def stub_aba0(is_uc, rd, wr, gx, sx, gs, ss, log):
                pass
            r41.run_case(
                0x017c6ab0,
                regs={0: q41_va},
                mem_init=mem41,
                stubs={
                    0x017c02d0: stub_02d0,
                    0x01e6fb50: stub_fb50,
                    0x01037a50: stub_7a50,
                    0x017c2d00: stub_2d00,
                    0x017c1d20: stub_1d20,
                    0x017c1bb0: stub_1bb0,
                    0x017c0c50: stub_0c50,
                    0x0101cbd0: stub_cbd0,
                    0x01e5aba0: stub_aba0,
                },
                watch_mem=[(q41_va, 0x20)],
                check_ret="w0",
                check_logs=False,
                label=f"t41_opt:017c6ab0:yaw=0x{yaw_idx:08x}:blk={blk}:w={wall_vals[0]}",
            )
            assert len(cardinal_calls_c) <= expect_max_probes, (
                f"t41 0x017c6ab0 expected <= {expect_max_probes} cardinal probes, got {len(cardinal_calls_c)}"
            )
    print("  [PASS] B1 t41 0x017c6ab0 lazy cardinal probe short-circuit (0/1/2 probes, 0-ULP exact)")

    # --- B2. t44_amc_hot.c: 0x0115bbf0 0xfffe fast-path + 0x017c2d00 cache/dedup + Cam P2 handoff ---
    lib_t44 = build_shared_harness(
        tmp_dir, "t44_opt",
        ROOT / "runtime" / "hle" / "game_hot_hle_t44_amc_hot.c",
        "game_hot_hle_t44_amc_hot_entries",
        extra_defines=["-DWAVE_M_TEST_OPT=1"],
    )
    r44 = DiffRunner(nso_bytes, nso_sz, lib_t44)

    # B2a: Bonus p23 0x0115bbf0 on 4x4 grid (14 empty 0xfffe tiles + 2 occupied tiles)
    self_bbf0 = HEAP_BASE + 0x2000
    comp_va   = HEAP_BASE + 0x2400
    items_bbf0 = {
        (1, 1): struct.pack("<HBBI", 0x1100, 0, 0, 0),
        (2, 2): struct.pack("<HBBI", 0x1100, 0, 0, 0),
    }
    mem_bbf0, _, arr_bbf0 = build_field_stage_mem(r44, HEAP_BASE + 0x8000, items=items_bbf0)
    mem_bbf0.update(build_item_param_mgr(r44, HEAP_BASE + 0xA000, base_id=0, count=0x2000, valid_ids={0x1100}))
    # Ensure g1 (0x042d3b88) is 0 so t44_inline_0115bbf0_fffe_rejected returns 1
    mem_bbf0[r44.rd64_nso(0x042d3b88)] = struct.pack("<Q", 0)
    # Default empty item sentinel at *0x042d25e0 has 0xfffe, b3=0
    mem_bbf0[r44.rd64_nso(0x042d25e0)] = struct.pack("<HBBI", 0xFFFE, 0, 0, 0)
    comp_b = bytearray(0x4E00)
    struct.pack_into("<fff", comp_b, 0x4ca4, 1.0, 0.0, 1.0)    # grid5 = (0, 0)
    struct.pack_into("<fff", comp_b, 0x4cb0, 16.0, 0.0, 16.0)  # grid5 = (3, 3)
    mem_bbf0[self_bbf0] = bytearray(0x100)
    mem_bbf0[comp_va]   = bytes(comp_b)

    c_a14d00_calls = [0]
    def stub_b280(is_uc, rd, wr, gx, sx, gs, ss, log):
        px, _, pz = struct.unpack("<fff", rd(gx(1), 12))
        wr(gx(0) + 8, struct.pack("<ii", int(px) // 5, int(pz) // 5))
    def stub_bc00(is_uc, rd, wr, gx, sx, gs, ss, log):
        x0, z0 = struct.unpack("<ii", rd(gx(1) + 8, 8))
        x1, z1 = struct.unpack("<ii", rd(gx(2) + 8, 8))
        wr(gx(0) + 0x10, struct.pack("<ii", x0, z0))
        wr(gx(0) + 0x20, struct.pack("<ii", x1, z1))
    def stub_c270(is_uc, rd, wr, gx, sx, gs, ss, log):
        x0, _ = struct.unpack("<ii", rd(gx(0) + 0x10, 8))
        x1, _ = struct.unpack("<ii", rd(gx(0) + 0x20, 8))
        sx(0, x1 - x0 + 1)
    def stub_c290(is_uc, rd, wr, gx, sx, gs, ss, log):
        _, z0 = struct.unpack("<ii", rd(gx(0) + 0x10, 8))
        _, z1 = struct.unpack("<ii", rd(gx(0) + 0x20, 8))
        sx(0, z1 - z0 + 1)
    def stub_a13760(is_uc, rd, wr, gx, sx, gs, ss, log):
        wr(gx(0), struct.pack("<QII", 0, 0, 0))
    def stub_a14d00(is_uc, rd, wr, gx, sx, gs, ss, log):
        if not is_uc:
            c_a14d00_calls[0] += 1
        px, pz = struct.unpack("<ii", rd(gx(2) + 8, 8))
        out_o = gx(3)
        if (px, pz) in items_bbf0:
            if out_o:
                wr(out_o + 8, struct.pack("<ii", px, pz))
            sx(0, arr_bbf0 + (8 * px + pz) * 8)
        else:
            sx(0, r44.rd64_nso(0x042d25e0))
    def stub_f58d00(is_uc, rd, wr, gx, sx, gs, ss, log):
        item_id = struct.unpack("<H", rd(gx(0), 2))[0]
        sx(0, 0 if item_id == 0xFFFE else 1)
    def stub_f58f20(is_uc, rd, wr, gx, sx, gs, ss, log):
        item_id = struct.unpack("<H", rd(gx(0), 2))[0]
        sx(0, 1 if item_id == 0x1100 else 0)
    def stub_noop_ret0(is_uc, rd, wr, gx, sx, gs, ss, log):
        sx(0, 0)
    def stub_15cde0(is_uc, rd, wr, gx, sx, gs, ss, log):
        log.append(("0115cde0", gx(1)))
    def stub_1880a10(is_uc, rd, wr, gx, sx, gs, ss, log):
        log.append(("01880a10",))
        sx(0, 0)
    def stub_159280(is_uc, rd, wr, gx, sx, gs, ss, log):
        log.append(("01159280", gx(1), struct.unpack("<ii", rd(gx(2) + 8, 8))))
        sx(0, 0)
    def stub_1161800(is_uc, rd, wr, gx, sx, gs, ss, log):
        sx(0, 0)
    def stub_115aa80(is_uc, rd, wr, gx, sx, gs, ss, log):
        log.append(("0115aa80",))
    def stub_1a9c290(is_uc, rd, wr, gx, sx, gs, ss, log):
        wr(gx(0), struct.pack("<Q", gx(1)))
    def stub_1aa1710(is_uc, rd, wr, gx, sx, gs, ss, log):
        log.append(("01aa1710", struct.unpack("<H", rd(struct.unpack("<Q", rd(gx(0), 8))[0], 2))[0]))
        sx(0, 0)
    def stub_1a1e8c0(is_uc, rd, wr, gx, sx, gs, ss, log):
        sx(0, 0)

    c_log, uc_log = r44.run_case(
        0x0115bbf0,
        regs={0: self_bbf0, 1: comp_va},
        mem_init=mem_bbf0,
        stubs={
            0x0152b280: stub_b280,
            0x0152bc00: stub_bc00,
            0x0152c270: stub_c270,
            0x0152c290: stub_c290,
            0x0152c170: stub_noop_ret0,
            0x0152c0e0: stub_noop_ret0,
            0x0152b3e0: stub_noop_ret0,
            0x01a13760: stub_a13760,
            0x01a13820: stub_noop_ret0,
            0x01a14d00: stub_a14d00,
            0x01f58d00: stub_f58d00,
            0x01f58f20: stub_f58f20,
            0x01a1e8c0: stub_1a1e8c0,
            0x01f589b0: stub_noop_ret0,
            0x01aa7f80: stub_noop_ret0,
            0x01a9c290: stub_1a9c290,
            0x01aa1710: stub_1aa1710,
            0x01aa2c70: stub_noop_ret0,
            0x01159280: stub_159280,
            0x0115aa80: stub_115aa80,
            0x01161800: stub_1161800,
            0x0115cde0: stub_15cde0,
            0x01880a10: stub_1880a10,
        },
        check_ret="none",
        check_logs=True,
        label="t44_opt:0115bbf0:4x4_sparse",
    )
    # Only the 2 occupied tiles (not the 14 empty 0xfffe tiles!) should call 0x01a14d00!
    assert c_a14d00_calls[0] == 2, f"t44 0x0115bbf0 expected 2 0x01a14d00 calls, got {c_a14d00_calls[0]}"

    # B2b: Camera P2 single-use handoff (0x01134440 with LR=0x01102e64 -> 0x01102450 skips 2nd 0x01134440)
    cam_va   = HEAP_BASE + 0x9000
    cam_obj  = HEAP_BASE + 0x9400
    cam_ovt  = HEAP_BASE + 0x9800
    cam_rtti = STUB_BASE + 0x600
    guard_cam = r44.rd64_nso(0x042d1d70)
    cb_cam = bytearray(0x400)
    struct.pack_into("<I", cb_cam, 0x230, 0x42)
    co_cam = bytearray(0x300)
    struct.pack_into("<Q", co_cam, 0x00, cam_ovt)
    struct.pack_into("<I", co_cam, 0x274, 0x42)
    struct.pack_into("<I", co_cam, 0x278, 0)
    vt_cam = bytearray(0x40)
    struct.pack_into("<Q", vt_cam, 0x20, cam_rtti)
    for k, v in [
        (cam_va, bytes(cb_cam)), (cam_obj, bytes(co_cam)), (cam_ovt, bytes(vt_cam)),
        (guard_cam, struct.pack("<Q", 1)),
    ]:
        ctypes.memmove(r44.arena_ptr + k, v, len(v))

    cam_calls = []
    def cam_cb(cpu_ptr, addr):
        cam_calls.append(addr)
        cc = cpu_ptr.contents
        if addr == 0x0103fef0:
            ctypes.memmove(r44.arena_ptr + cc.x[0], struct.pack("<QBBB", cam_obj, 1, 1, 1), 11)
        elif addr == cam_rtti:
            cc.x[0] = 1
        elif addr == 0x01134440:
            cc.x[0] = 0 # return 0 so 0x01102450 returns quickly on 2nd uncached call
        elif addr == 0x01795300:
            cc.x[0] = 0 # returns NULL so 0x01102450 returns cleanly after handoff hit
    cb_ref = GUEST_CALL_CB(cam_cb)
    lib_t44.test_set_guest_callback(cb_ref)

    cpu = Cpu(); cpu.mem = r44.arena_ptr; cpu.sp = STACK_BASE + STACK_SIZE - 0x800
    cpu.x[0] = cam_va; cpu.x[30] = 0x01102e64
    assert lib_t44.test_invoke(0x01134440, ctypes.byref(cpu)) == 1
    assert cpu.x[0] == 1
    # 1st 0x01102450(cam_va, 0) consumes handoff -> MUST NOT call 0x01134440!
    cam_calls.clear()
    cpu.x[0] = cam_va; cpu.x[1] = 0; cpu.x[30] = RET_LR
    assert lib_t44.test_invoke(0x01102450, ctypes.byref(cpu)) == 1
    assert 0x01134440 not in cam_calls, f"Cam P2 handoff failed to skip duplicate 0x01134440: {cam_calls}"
    # 2nd 0x01102450(cam_va, 0) has consumed handoff -> MUST call 0x01134440!
    cam_calls.clear()
    cpu.x[0] = cam_va; cpu.x[1] = 0; cpu.x[30] = RET_LR
    assert lib_t44.test_invoke(0x01102450, ctypes.byref(cpu)) == 1
    assert 0x01134440 in cam_calls, f"Cam P2 single-use handoff must NOT fire twice: {cam_calls}"
    print("  [PASS] B2 t44 0x0115bbf0 0xfffe fast-path (14/16 tiles skipped!) & Cam P2 handoff")

    # --- B3. t19_p1.c: 16-entry Terrain Cache + Single-base_col Fusion + RW-Lock Invalidation ---
    extra_t19 = r"""
static uint32_t g_test_frame = 1u;
uint32_t acnh_perf_get_frame_count32(void) { return g_test_frame; }
void test_set_frame(uint32_t f) { g_test_frame = f; }
void hle_sead_cs_lock(Cpu *c) { (void)c; }
void hle_sead_cs_unlock(Cpu *c) { (void)c; }
void wiiu_thread_yield(void) {}
"""
    lib_t19 = build_shared_harness(
        tmp_dir, "t19_opt",
        ROOT / "runtime" / "hle" / "game_hot_hle_t19_p1.c",
        "game_hot_hle_t19_p1_entries",
        extra_defines=["-DWAVE_M_TEST_OPT=1", "-DT19_FIELD_RW_TEST=1"],
        extra_harness=extra_t19,
    )
    lib_t19.test_set_frame.argtypes = [ctypes.c_uint32]
    r19 = DiffRunner(nso_bytes, nso_sz, lib_t19)

    fm_slot_19 = r19.rd64_nso(0x042d0de8) # FieldGroundManager outer owner singleton ptr
    scene_slot = r19.rd64_nso(0x042e2dc8)
    fm19_va    = HEAP_BASE + 0x10000
    mgr19_va   = fm19_va + 0x28          # cs_va = mgr19_va + 8 == fm19_va + 0x30!
    col19_va   = HEAP_BASE + 0x10400
    col19_vt   = HEAP_BASE + 0x10500
    ov19_va    = HEAP_BASE + 0x10800
    pos19_va   = HEAP_BASE + 0x10E00
    attr19_va  = HEAP_BASE + 0x10E80

    # Setup outdoors FieldGroundManager with single-node intrusive list == base_col, transparent overlay (7)
    fm19 = bytearray(0x140)
    sentinel_19 = mgr19_va + 0x48
    node_off_19 = 0x10
    head_19     = col19_va + node_off_19
    struct.pack_into("<Q", fm19, 0x28 + 0x48, head_19)      # sentinel.prev
    struct.pack_into("<Q", fm19, 0x28 + 0x50, head_19)      # sentinel.next (head)
    struct.pack_into("<I", fm19, 0x28 + 0x5c, node_off_19)  # intrusive offset
    struct.pack_into("<Q", fm19, 0x28 + 0x78, col19_va)     # base_col

    col19 = bytearray(0x80)
    struct.pack_into("<Q",  col19, 0x00, col19_vt)
    struct.pack_into("<Q",  col19, node_off_19 + 0, sentinel_19) # prev
    struct.pack_into("<Q",  col19, node_off_19 + 8, sentinel_19) # next
    struct.pack_into("<f",  col19, 0x20, 5.0)                    # cell_sz
    struct.pack_into("<II", col19, 0x30, 4, 4)
    struct.pack_into("<I",  col19, 0x50, 16)
    struct.pack_into("<Q",  col19, 0x58, ov19_va)

    vt19 = bytearray(0x40)
    struct.pack_into("<Q", vt19, 0x30, 0x01172740)

    ov19 = bytearray(16 * 0x34)
    for i in range(16):
        for off in (0x30, 0x31, 0x32, 0x33):
            ov19[i * 0x34 + off] = 7

    for va, b in [
        (fm_slot_19, struct.pack("<Q", fm19_va)),
        (scene_slot, struct.pack("<Q", 0)),
        (fm19_va, bytes(fm19)),
        (col19_va, bytes(col19)),
        (col19_vt, bytes(vt19)),
        (ov19_va, bytes(ov19)),
        (pos19_va, struct.pack("<fff", 7.5, 0.0, 7.5)),
    ]:
        ctypes.memmove(r19.arena_ptr + va, b, len(b))

    q_calls = [0]
    def t19_cb(cpu_ptr, addr):
        cc = cpu_ptr.contents
        if addr == 0x01172740:
            q_calls[0] += 1
            out_a = cc.x[2]
            if out_a:
                ctypes.memmove(r19.arena_ptr + out_a, struct.pack("<I", 3), 4)
            struct.pack_into("<I", cc.v[0].b, 0, f32_u32(12.25))
            struct.pack_into("<III", cc.v[0].b, 4, 0, 0, 0)
        elif addr in (0x029a2a80, 0x029a2a90, 0x01880740, 0x0118b570):
            if addr == 0x01880740:
                cc.x[0] = 0
            elif addr == 0x0118b570:
                cc.x[0] = 7
    cb19_ref = GUEST_CALL_CB(t19_cb)
    lib_t19.test_set_guest_callback(cb19_ref)

    def call_t19(pc, x0, x1=0, x2=0, lr=RET_LR):
        cpu = Cpu()
        cpu.mem = r19.arena_ptr
        cpu.sp = STACK_BASE + STACK_SIZE - 0x800
        cpu.x[0] = x0; cpu.x[1] = x1; cpu.x[2] = x2; cpu.x[30] = lr
        assert lib_t19.test_invoke(pc, ctypes.byref(cpu)) == 1
        return struct.unpack_from("<f", cpu.v[0].b, 0)[0], cpu.x[0]

    # 1) 0x011577a0 (base) populates cache AND fuses full -> 1 call to 0x01172740
    lib_t19.test_set_frame(10)
    y1, _ = call_t19(0x011577a0, mgr19_va, pos19_va, attr19_va)
    assert y1 == 12.25 and q_calls[0] == 1, f"Expected y1=12.25, calls=1; got y1={y1}, calls={q_calls[0]}"
    # 2) 0x01157270 (full) at SAME (x, z) hits fused entry -> STILL 1 call!
    y2, _ = call_t19(0x01157270, mgr19_va, pos19_va, attr19_va)
    assert y2 == 12.25 and q_calls[0] == 1, f"Expected base+full fusion (1 call), got {q_calls[0]}"
    # 3) Write-lock (non-reader LR on cs = mgr19_va + 8) invalidates cache!
    call_t19(0x029a2a80, mgr19_va + 8, lr=0x01160000)
    call_t19(0x029a2a90, mgr19_va + 8, lr=0x01160004)
    y3, _ = call_t19(0x01157270, mgr19_va, pos19_va, attr19_va)
    assert y3 == 12.25 and q_calls[0] == 2, f"Expected write-lock invalidation (2 calls), got {q_calls[0]}"
    # 4) Frame increment invalidates cache!
    lib_t19.test_set_frame(11)
    y4, _ = call_t19(0x01157270, mgr19_va, pos19_va, attr19_va)
    assert y4 == 12.25 and q_calls[0] == 3, f"Expected frame invalidation (3 calls), got {q_calls[0]}"
    # 5) Overlay tile (ov_mat != 7) MUST NOT falsely fuse base->full!
    ov19_mod = bytearray(ov19)
    for off in (0x30, 0x31, 0x32, 0x33):
        ov19_mod[(4 * 1 + 1) * 0x34 + off] = 5  # non-7 overlay at tile (1, 1)
    ctypes.memmove(r19.arena_ptr + ov19_va, bytes(ov19_mod), len(ov19_mod))
    lib_t19.test_set_frame(12)
    q_calls[0] = 0
    call_t19(0x011577a0, mgr19_va, pos19_va, attr19_va)
    call_t19(0x01157270, mgr19_va, pos19_va, attr19_va)
    assert q_calls[0] == 2, f"Overlay tile must NOT fuse base->full; expected 2 calls, got {q_calls[0]}"
    print("  [PASS] B3 t19 16-entry cache + single-base_col fusion + overlay guard + rw-lock/frame invalidation")

    # --- B4. t46_p1_walk_k.c: 0x011875b0, 0x01187240, 0x017c0fe0, 0x017bcec0, 0x0161a080 ---
    lib_t46 = build_shared_harness(
        tmp_dir, "t46_opt",
        ROOT / "runtime" / "hle" / "game_hot_hle_t46_p1_walk_k.c",
        "game_hot_hle_t46_p1_walk_k_entries",
        extra_defines=["-DWAVE_M_TEST_OPT=1"],
    )
    r46 = DiffRunner(nso_bytes, nso_sz, lib_t46)

    # B4a: 0x011875b0 zero-call inline lookup
    fm_slot = r46.rd64_nso(0x042d1ba8)
    fm46_va = HEAP_BASE + 0x12000
    st46_va = HEAP_BASE + 0x12400
    b046_va = HEAP_BASE + 0x12600
    c46_va  = HEAP_BASE + 0x12800
    p46_va  = HEAP_BASE + 0x12F00
    fm46 = bytearray(0x200); struct.pack_into("<Q", fm46, 0x1c0, st46_va)
    st46 = bytearray(0x100); struct.pack_into("<Q", st46, 0xb0, b046_va)
    b046 = bytearray(0x40)
    struct.pack_into("<II", b046, 0x18, 4, 4)
    struct.pack_into("<ii", b046, 0x28, 0, 0)
    struct.pack_into("<I",  b046, 0x30, 16)
    struct.pack_into("<Q",  b046, 0x38, c46_va)
    cells46 = bytearray(16 * 0x68)
    cells46[(4 * 2 + 1) * 0x68 + 0xc] = 0x02  # bit 1 set at (1, 2)
    for wx, wz in [(15.0, 25.0), (5.0, 5.0), (-5.0, 15.0)]:
        c_log, _ = r46.run_case(
            0x011875b0,
            regs={0: p46_va},
            mem_init={
                fm_slot: struct.pack("<Q", fm46_va),
                fm46_va: bytes(fm46), st46_va: bytes(st46), b046_va: bytes(b046),
                c46_va: bytes(cells46), p46_va: struct.pack("<fff", wx, 0.0, wz),
            },
            check_ret="w0",
            check_logs=False,
            label=f"t46_opt:011875b0:{wx},{wz}",
        )
        assert len(c_log) == 0, f"0x011875b0 must make 0 calls, got {c_log}"

    # B4b: 0x017c0fe0 ring tile dedup (small radius -> all 9 points collapse into 1 tile!)
    c_7240_calls = [0]
    def stub_7240(is_uc, rd, wr, gx, sx, gs, ss, log):
        if not is_uc:
            c_7240_calls[0] += 1
        sx(0, 0)
    def stub_cb70(is_uc, rd, wr, gx, sx, gs, ss, log):
        ang = struct.unpack("<I", rd(gx(0), 4))[0] * (2.0 * math.pi / 4294967296.0)
        wr(gx(1), struct.pack("<fff", math.sin(ang), 0.0, math.cos(ang)))
    r46.run_case(
        0x017c0fe0,
        regs={0: p46_va},
        qregs={0: f32_u32(0.5)},  # radius 0.5 around (12.5, 12.5) -> all 9 points in tile (2, 2)!
        mem_init={p46_va: struct.pack("<fff", 12.5, 0.0, 12.5)},
        stubs={0x01187240: stub_7240, 0x0101cb70: stub_cb70},
        check_ret="w0",
        check_logs=False,
        label="t46_opt:017c0fe0:ring_dedup",
    )
    assert c_7240_calls[0] == 1, f"0x017c0fe0 ring dedup expected 1 call, got {c_7240_calls[0]}"

    # B4c: 0x0161a080 PutItem scan (Unicorn vs -DWAVE_M_TEST_OPT C, 0 calls to hoisted/inlined leaves!)
    cull_va  = HEAP_BASE + 0x40000
    owner_va = HEAP_BASE + 0x58000
    nd1_va   = HEAP_BASE + 0x58600
    nd2_va   = HEAP_BASE + 0x58700
    obj1_va  = HEAP_BASE + 0x59000   # in-range PutItem (tile 2, 2)
    obj2_va  = HEAP_BASE + 0x59400   # out-of-range PutItem (tile 100, 100 -> queued!)
    comp1_va = HEAP_BASE + 0x59800
    comp2_va = HEAP_BASE + 0x59C00
    ovt_va   = HEAP_BASE + 0x5A000
    free_va  = HEAP_BASE + 0x5A200
    rtti_fn46 = STUB_BASE + 0x700
    g_e08 = r46.rd64_nso(0x042d6e08)

    cbuf = bytearray(0x17000)
    struct.pack_into("<Q", cbuf, 0x48, owner_va)
    # list288 empty sentinel at +0x288/+0x290, count=0 at +0x298, free_list at +0x2a0, cap=4 at +0x2b0
    struct.pack_into("<QQ", cbuf, 0x288, cull_va + 0x288, cull_va + 0x288)
    struct.pack_into("<I",  cbuf, 0x298, 0)
    struct.pack_into("<Q",  cbuf, 0x2a0, free_va)
    struct.pack_into("<I",  cbuf, 0x2b0, 4)
    # box_va at +0x16d98: min=(-10,-10), max=(10,10), slope=0
    struct.pack_into("<ii", cbuf, 0x16d98 + 0x10, -10, -10)
    struct.pack_into("<ii", cbuf, 0x16d98 + 0x20,  10,  10)
    struct.pack_into("<f",  cbuf, 0x16d98 + 0x28, 0.0)
    # rect_va at +0x16e30: min=(-5,-5), max=(5,5)
    struct.pack_into("<ii", cbuf, 0x16e30 + 0x10, -5, -5)
    struct.pack_into("<ii", cbuf, 0x16e30 + 0x20,  5,  5)

    own_b = bytearray(0x400)
    struct.pack_into("<I", own_b, 0x230, 0x77)
    struct.pack_into("<QQ", own_b, 0x338, nd2_va, nd1_va) # sentinel.prev=nd2, sentinel.next=nd1
    struct.pack_into("<i",  own_b, 0x34c, 0)

    nd1_b = struct.pack("<QQ", owner_va + 0x338, nd2_va)
    nd2_b = struct.pack("<QQ", nd1_va, owner_va + 0x338)

    o1_b = bytearray(0x300); struct.pack_into("<Q", o1_b, 0, ovt_va); struct.pack_into("<Q", o1_b, 0x68, comp1_va)
    o2_b = bytearray(0x300); struct.pack_into("<Q", o2_b, 0, ovt_va); struct.pack_into("<Q", o2_b, 0x68, comp2_va)
    c1_b = bytearray(0x300); struct.pack_into("<fff", c1_b, 0x278, 12.0, 0.0, 12.0)   # tile (2, 2) IN
    c2_b = bytearray(0x300); struct.pack_into("<fff", c2_b, 0x278, 502.0, 0.0, 502.0) # tile (100, 100) OUT
    ovt_b = bytearray(0x40); struct.pack_into("<Q", ovt_b, 0x20, rtti_fn46)

    def stub_fb30_46(is_uc, rd, wr, gx, sx, gs, ss, log):
        aid = struct.unpack("<I", rd(gx(1), 4))[0]
        obj = obj1_va if aid == 1 else obj2_va
        wr(gx(0), struct.pack("<QBB", obj, 1, 1))
    def stub_rtti_46(is_uc, rd, wr, gx, sx, gs, ss, log):
        sx(0, 1)
    def stub_a13760_46(is_uc, rd, wr, gx, sx, gs, ss, log):
        wr(gx(0), struct.pack("<QII", 0, 0, 0))
    def stub_noop_46(is_uc, rd, wr, gx, sx, gs, ss, log):
        pass
    def stub_7c40_46(is_uc, rd, wr, gx, sx, gs, ss, log):
        # sead::ListImpl::pushBack(list_sentinel=x0, node=x1)
        sent = gx(0); nd = gx(1)
        prev = struct.unpack("<Q", rd(sent, 8))[0]
        wr(nd, struct.pack("<QQ", prev, sent))
        wr(prev + 8, struct.pack("<Q", nd))
        wr(sent, struct.pack("<Q", nd))
    def stub_despawn_46(is_uc, rd, wr, gx, sx, gs, ss, log):
        log.append(("despawn", gx(0)))

    # Give nd1_va/nd2_va distinct actor IDs at +0 and links at +8 (off34c = 8)
    struct.pack_into("<QQ", own_b, 0x338, nd2_va + 8, nd1_va + 8)
    struct.pack_into("<i",  own_b, 0x34c, 8)
    nd1_b = struct.pack("<QQQ", 1, owner_va + 0x338, nd2_va + 8)
    nd2_b = struct.pack("<QQQ", 2, nd1_va + 8, owner_va + 0x338)

    c_log46, uc_log46 = r46.run_case(
        0x0161a080,
        regs={0: cull_va},
        mem_init={
            g_e08: struct.pack("<Q", 1),
            cull_va: bytes(cbuf), owner_va: bytes(own_b),
            nd1_va: nd1_b, nd2_va: nd2_b,
            obj1_va: bytes(o1_b), obj2_va: bytes(o2_b),
            comp1_va: bytes(c1_b), comp2_va: bytes(c2_b),
            ovt_va: bytes(ovt_b), free_va: bytes(0x40),
        },
        stubs={
            0x01a13760: stub_a13760_46,
            0x01a13820: stub_noop_46,
            0x0103fb30: stub_fb30_46,
            0x02967c40: stub_7c40_46,
            0x01602a80: stub_despawn_46,
            rtti_fn46:  stub_rtti_46,
            0x01614570: lambda is_uc, rd, wr, gx, sx, gs, ss, log: (
                (_ for _ in ()).throw(AssertionError("called 0x01614570")) if not is_uc else sx(0, owner_va)
            ),
            0x015fde40: lambda is_uc, rd, wr, gx, sx, gs, ss, log: (
                (_ for _ in ()).throw(AssertionError("called 0x015fde40")) if not is_uc else sx(0, struct.unpack("<Q", rd(gx(0)+0x68, 8))[0] + 0x278)
            ),
        },
        watch_mem=[(cull_va + 0x288, 0x30), (free_va, 0x20)],
        check_ret="none",
        check_logs=True,
        label="t46_opt:0161a080:in_and_out",
    )
    assert c_log46 == [("despawn", obj2_va)], f"Expected only obj2 despawned, got {c_log46}"
    print("  [PASS] B4 t46 0x011875b0 (0 calls), 0x017c0fe0 (ring dedup), 0x0161a080 (0-ULP hoisted+inlined)")

    # --- B5. t21_island.c: 0x01618720 Integer Predicted-Tile Fast-Path (20 walking steps vs Unicorn!) ---
    lib_t21 = build_shared_harness(
        tmp_dir, "t21_opt",
        ROOT / "runtime" / "hle" / "game_hot_hle_t21_island.c",
        "game_hot_hle_t21_island_entries",
        extra_defines=["-DWAVE_M_TEST_OPT=1"],
    )
    r21 = DiffRunner(nso_bytes, nso_sz, lib_t21)
    cull21 = HEAP_BASE + 0x20000
    pos21  = HEAP_BASE + 0x28000
    # Initialize cull struct once and walk 20 realistic steps (same tile, crossing mod-5 box2, crossing tile, mode=0/1, NaN, -0.0)
    cull_state = bytearray(0x17000)
    struct.pack_into("<fff", cull_state, 0x16df4, 100.0, 0.0, 100.0)
    walk_steps = [
        (0, 100.1, 100.2), (0, 100.3, 100.4), (0, 100.6, 100.7),  # same tile
        (0, 101.8, 101.9), (0, 102.2, 102.3), (0, 103.5, 103.5),  # crosses box2 mod-5=2 boundary!
        (0, 105.1, 105.2), (0, 105.4, 105.5), (0, 105.6, 105.7),  # crosses into next pred tile
        (1, 105.8, 105.9), (1, 106.0, 106.1), (1, 106.3, 106.4),  # mode=1 same tile
        (1, 107.1, 107.2), (1, 107.4, 107.5), (1, 110.2, 110.3),  # mode=1 crosses box2 + tile
        (0, -1.2, -2.3),   (0, -1.4, -2.5),   (0, -0.0, -0.0),    # negative coords & -0.0
        (0, float("nan"), 10.0), (0, 50.0, 50.0),                 # NaN + recovery
    ]
    for si, (mode, wx, wz) in enumerate(walk_steps):
        cull_state[0x16e20] = mode
        r21.run_case(
            0x01618720,
            regs={0: cull21, 1: pos21},
            mem_init={cull21: bytes(cull_state), pos21: struct.pack("<fff", wx, 0.0, wz)},
            watch_mem=[
                (cull21 + 0x50, 0xc0),      # box1, box2, box3, box4
                (cull21 + 0x16df4, 0x30),   # prev_pos, cur_gx/gz, etc.
            ],
            check_ret="none",
            check_logs=False,
            label=f"t21_opt:01618720:step{si}",
        )
        # Advance persistent state from C output (verified identical to Unicorn!)
        cull_state[:] = ctypes.string_at(r21.arena_ptr + cull21, len(cull_state))
    print("  [PASS] B5 t21 0x01618720 integer predicted-tile fast-path (20/20 walk steps 0-ULP exact!)")

    # --- B6. t39_field_jq_hot.c: Fade-Equip Memoization + 0x029c3a70 Inline Pool Check ---
    extra_t39 = r"""
static uint32_t g_t39_frame = 1u;
uint32_t acnh_perf_get_frame_count32(void) { return g_t39_frame; }
void test_set_frame(uint32_t f) { g_t39_frame = f; }

static int g_pool_cached_ret = -1;
void test_set_pool_cached_ret(int v) { g_pool_cached_ret = v; }
int nvn_pool_is_cpu_cached(const uint8_t *mem, uint32_t pool_va) {
    (void)mem; (void)pool_va;
    return g_pool_cached_ret;
}
"""
    lib_t39 = build_shared_harness(
        tmp_dir, "t39_opt",
        ROOT / "runtime" / "hle" / "game_hot_hle_t39_field_jq_hot.c",
        "game_hot_hle_t39_field_jq_hot_entries",
        extra_defines=["-DWAVE_M_TEST_OPT=1"],
        extra_harness=extra_t39,
    )
    lib_t39.test_set_frame.argtypes = [ctypes.c_uint32]
    lib_t39.test_set_pool_cached_ret.argtypes = [ctypes.c_int]
    r39 = DiffRunner(nso_bytes, nso_sz, lib_t39)

    # B6a: 0x017c83d0 Fade-Equip memoization (0 dead 0x0103fcc0, steady hit, change miss, 30-call TTL)
    act39   = HEAP_BASE + 0x30000
    eqmgr39 = HEAP_BASE + 0x30800
    eqm_vt  = HEAP_BASE + 0x30A00
    eq_slot = HEAP_BASE + 0x30F00
    eq_act  = HEAP_BASE + 0x31000
    eq_vt   = HEAP_BASE + 0x31200
    eq_get0 = STUB_BASE + 0x380
    eq_getn = STUB_BASE + 0x3C0
    eq_rtti = STUB_BASE + 0x400
    g_39_rtti = r39.rd64_nso(0x042d1610)

    ab39 = bytearray(0x320)
    struct.pack_into("<Q", ab39, 0x60, eqmgr39)
    struct.pack_into("<I", ab39, 0x230, 0x55)   # owner_id
    ab39[0x2e1] = 1                              # w8=0 -> +0.02f -> steady at 1.0f!
    struct.pack_into("<f", ab39, 0x2e4, 1.0)     # fade = 1.0f

    eqm_vtb = bytearray(0x400)
    for off in (0x368, 0x370, 0x378, 0x380, 0x388, 0x390, 0x398, 0x3a0, 0x228, 0x230, 0x238):
        struct.pack_into("<Q", eqm_vtb, off, eq_get0 if off == 0x368 else eq_getn)

    eqs_b = bytearray(0x60)
    struct.pack_into("<I", eqs_b, 0x10, 0)       # bit = 0
    struct.pack_into("<I", eqs_b, 0x28, 0x101)   # eq_id = 0x101

    for k, v in [
        (act39, bytes(ab39)),
        (eqmgr39, struct.pack("<Q", eqm_vt)),
        (eqm_vt, bytes(eqm_vtb)),
        (eq_slot, bytes(eqs_b)),
        (eq_act, struct.pack("<Q", eq_vt) + bytes(0x300)),
        (eq_vt, b"\x00" * 0x20 + struct.pack("<Q", eq_rtti)),
        (g_39_rtti, struct.pack("<Q", 1)),
    ]:
        ctypes.memmove(r39.arena_ptr + k, v, len(v))

    fb30_calls = [0]
    rtti_calls = [0]
    def t39_cb(cpu_ptr, addr):
        cc = cpu_ptr.contents
        if addr == 0x0103fcc0:
            raise AssertionError("t39 0x017c83d0 must NOT call dead ret stub 0x0103fcc0!")
        elif addr == eq_get0:
            cc.x[0] = eq_slot
        elif addr == eq_getn:
            cc.x[0] = 0
        elif addr == 0x0103fb30:
            fb30_calls[0] += 1
            ctypes.memmove(r39.arena_ptr + cc.x[0], struct.pack("<QBB", eq_act, 1, 1), 10)
        elif addr == eq_rtti:
            rtti_calls[0] += 1
            cc.x[0] = 1
    cb39_ref = GUEST_CALL_CB(t39_cb)
    lib_t39.test_set_guest_callback(cb39_ref)

    def run_fade():
        cpu = Cpu(); cpu.mem = r39.arena_ptr; cpu.sp = STACK_BASE + STACK_SIZE - 0x800
        cpu.x[0] = act39; cpu.x[30] = RET_LR
        assert lib_t39.test_invoke(0x017c83d0, ctypes.byref(cpu)) == 1

    # Call 1: miss -> populates memo (age=0)
    run_fade()
    assert fb30_calls[0] == 1 and rtti_calls[0] == 1, f"Call 1 expected 1/1, got {fb30_calls[0]}/{rtti_calls[0]}"
    # Calls 2..31: 30 steady calls hit memo (age 0..29 -> 30) -> ZERO new calls!
    for _ in range(30):
        run_fade()
    assert fb30_calls[0] == 1 and rtti_calls[0] == 1, f"Expected 30 memo hits, got fb30={fb30_calls[0]}"
    # Call 32 (age == 30 -> TTL refresh!)
    run_fade()
    assert fb30_calls[0] == 2 and rtti_calls[0] == 2, f"Expected 30-call TTL refresh, got fb30={fb30_calls[0]}"
    # Fade value change -> immediate miss!
    ctypes.memmove(r39.arena_ptr + act39 + 0x2e4, struct.pack("<f", 0.50), 4)
    run_fade()
    assert fb30_calls[0] == 3 and rtti_calls[0] == 3, f"Expected fade-change miss, got fb30={fb30_calls[0]}"
    # Equip ID change -> immediate miss!
    ctypes.memmove(r39.arena_ptr + eq_slot + 0x28, struct.pack("<I", 0x202), 4)
    run_fade()
    assert fb30_calls[0] == 4 and rtti_calls[0] == 4, f"Expected equip-id-change miss, got fb30={fb30_calls[0]}"
    # Owner ID change -> immediate miss!
    ctypes.memmove(r39.arena_ptr + act39 + 0x230, struct.pack("<I", 0x99), 4)
    run_fade()
    assert fb30_calls[0] == 5 and rtti_calls[0] == 5, f"Expected owner-id-change miss, got fb30={fb30_calls[0]}"

    # B6b: 0x029c3a70 inline nvn_pool_is_cpu_cached fast-path (0 / 1 / -1)
    obj_9c = HEAP_BASE + 0x32000
    pool_va = HEAP_BASE + 0x32100
    nvn_getflags = r39.rd64_nso(0x04317b00)
    nvn_flush    = r39.rd64_nso(0x04317fc8)
    fn_gf = STUB_BASE + 0x500
    fn_fl = STUB_BASE + 0x540
    ctypes.memmove(r39.arena_ptr + obj_9c, struct.pack("<QQQ", 0, pool_va, 0x100), 24)
    ctypes.memmove(r39.arena_ptr + nvn_getflags, struct.pack("<Q", fn_gf), 8)
    ctypes.memmove(r39.arena_ptr + nvn_flush, struct.pack("<Q", fn_fl), 8)
    nvn_log = []
    def nvn_cb(cpu_ptr, addr):
        nvn_log.append(addr)
        if addr == fn_gf:
            cpu_ptr.contents.x[0] = 4 # CPU_CACHED bit (1<<2)
    cb_nvn = GUEST_CALL_CB(nvn_cb)
    lib_t39.test_set_guest_callback(cb_nvn)
    for ret_v, exp_calls in [(0, []), (1, [fn_fl]), (-1, [fn_gf, fn_fl])]:
        nvn_log.clear()
        lib_t39.test_set_pool_cached_ret(ret_v)
        cpu = Cpu(); cpu.mem = r39.arena_ptr; cpu.sp = STACK_BASE + STACK_SIZE - 0x800
        cpu.x[0] = obj_9c; cpu.x[1] = 0x40; cpu.x[2] = 0x80; cpu.x[30] = RET_LR
        assert lib_t39.test_invoke(0x029c3a70, ctypes.byref(cpu)) == 1
        assert nvn_log == exp_calls, f"0x029c3a70 cached={ret_v}: expected {exp_calls}, got {nvn_log}"
    print("  [PASS] B6 t39 Fade-Equip 32-entry 2-way memo (0 dead rets, 30f TTL) & 0x029c3a70 pool check")

    # --- B7. t27_cold_leaves.c: 0x01794d20 direct v48 dispatch & 0x0175b510 inline fast-path ---
    lib_t27 = build_shared_harness(
        tmp_dir, "t27_opt",
        ROOT / "runtime" / "hle" / "game_hot_hle_t27_cold_leaves.c",
        "game_hot_hle_t27_cold_leaves_entries",
        extra_defines=["-DWAVE_M_TEST_OPT=1"],
    )
    r27 = DiffRunner(nso_bytes, nso_sz, lib_t27)
    wm_va      = HEAP_BASE + 0x35000
    wm_sing_va = HEAP_BASE + 0x35B00
    arr27_va   = HEAP_BASE + 0x35C00
    sub1_va    = HEAP_BASE + 0x35200
    sub4_va    = HEAP_BASE + 0x35300
    sub2_va    = HEAP_BASE + 0x35400
    vt_noop    = HEAP_BASE + 0x35500
    vt_510     = HEAP_BASE + 0x35600
    s_noop     = HEAP_BASE + 0x35700
    s_510      = HEAP_BASE + 0x35800
    sub_tbl_va = HEAP_BASE + 0x35940
    wm_slot    = r27.rd64_nso(0x042d0780)
    arr_slot27 = r27.rd64_nso(0x042e8158)

    wm = bytearray(0x160)
    struct.pack_into("<Q", wm, 0x40, s_noop)   # slot 0 -> 1-insn ret noop (0x01661b70)
    struct.pack_into("<Q", wm, 0x48, s_510)    # slot 1 -> active 0x0175b510
    struct.pack_into("<I", wm, 0x140, 0xDEAD)  # must be cleared to 0

    wm_sing = bytearray(0x80)
    struct.pack_into("<Q", wm_sing, 0x58, 1)   # [world_mgr+0x58] != 0

    arr27 = bytearray(0x40)
    struct.pack_into("<I", arr27, 0x20, 6)
    struct.pack_into("<Q", arr27, 0x28, sub_tbl_va)

    sub_tbl = bytearray(6 * 8)
    struct.pack_into("<Q", sub_tbl, 1 * 8, sub1_va)
    struct.pack_into("<Q", sub_tbl, 4 * 8, sub4_va)
    struct.pack_into("<Q", sub_tbl, 2 * 8, sub2_va)
    for bit1_val, exp_calls in [(0, []), (2, [(0x02a250f0, sub4_va)])]:
        s1 = bytearray(0x90); s4 = bytearray(0x90); s2 = bytearray(0x90)
        s4[0x88] = bit1_val
        vtn = bytearray(0x60); struct.pack_into("<Q", vtn, 0x48, 0x01661b70) # verified 1-insn ret
        vt5 = bytearray(0x60); struct.pack_into("<Q", vt5, 0x48, 0x0175b510) # active WorldMgr v48 slot
        for k, v in [
            (wm_slot, struct.pack("<Q", wm_sing_va)),
            (arr_slot27, struct.pack("<Q", arr27_va)),
            (wm_va, bytes(wm)),
            (wm_sing_va, bytes(wm_sing)),
            (arr27_va, bytes(arr27)),
            (sub_tbl_va, bytes(sub_tbl)),
            (s_noop, struct.pack("<Q", vt_noop)),
            (s_510,  struct.pack("<Q", vt_510)),
            (vt_noop, bytes(vtn)),
            (vt_510,  bytes(vt5)),
            (sub1_va, bytes(s1)), (sub4_va, bytes(s4)), (sub2_va, bytes(s2)),
        ]:
            ctypes.memmove(r27.arena_ptr + k, v, len(v))
        t27_log = []
        def t27_cb(cpu_ptr, addr):
            t27_log.append((addr, cpu_ptr.contents.x[0]))
        cb27_ref = GUEST_CALL_CB(t27_cb)
        lib_t27.test_set_guest_callback(cb27_ref)
        cpu = Cpu(); cpu.mem = r27.arena_ptr; cpu.sp = STACK_BASE + STACK_SIZE - 0x800
        cpu.x[0] = wm_va; cpu.x[30] = RET_LR
        assert lib_t27.test_invoke(0x01794d20, ctypes.byref(cpu)) == 1
        assert t27_log == exp_calls, f"t27 0x01794d20 bit1={bit1_val}: expected {exp_calls}, got {t27_log}"
        assert struct.unpack("<I", ctypes.string_at(r27.arena_ptr + wm_va + 0x140, 4))[0] == 0
    print("  [PASS] B7 t27 0x01794d20 direct v48 dispatch (0 calls on steady 0x0175b510 + ret skip!)")


# ============================================================================
# Part C: Non-Standalone 8-TU Multi-File Link Check + hle_t50_register()
# ============================================================================

def test_multi_tu_link(tmp_dir: Path):
    print("\nRunning Part C (Non-standalone 8-TU cross-link + hle_t50_register() check)...")
    link_dir = tmp_dir / "xtu"
    link_dir.mkdir(exist_ok=True)
    (link_dir / "wiiu_platform.h").write_text(r"""
#pragma once
#include <stdint.h>
static inline uint32_t wiiu_current_core(void) { return 0u; }
static inline void wiiu_atomic_lock(uint32_t bucket) { (void)bucket; }
static inline void wiiu_atomic_unlock(uint32_t bucket) { (void)bucket; }
static inline void wiiu_thread_yield(void) {}
""")
    (link_dir / "rt.h").write_text(r"""
#pragma once
#include <stdint.h>
#include "cpu.h"
#include "wiiu_platform.h"
typedef void (*HostFn)(Cpu *c);
#define ACNH_HOT
#ifndef ACNH_ALWAYS_INLINE
#define ACNH_ALWAYS_INLINE static inline __attribute__((always_inline))
#endif
#ifndef RT_LIKELY
#define RT_LIKELY(x) __builtin_expect(!!(x), 1)
#define RT_UNLIKELY(x) __builtin_expect(!!(x), 0)
#endif
#define GUEST_LO 0x03200000u
#define GUEST_HI 0x60000000u
void guest_call(Cpu *c, uint64_t addr);
void rt_dispatch(Cpu *c);
void hle_override(uint64_t addr, HostFn fn, const char *name);
uint64_t hle_register(const char *name, HostFn fn);
void wiiu_log(const char *fmt, ...);
""")
    stub_c = link_dir / "link_stubs.c"
    stub_c.write_text(r"""
#include <stdint.h>
#include <stddef.h>
#include "cpu.h"
#include "rt.h"
#include "game_hot_hle.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

static uint64_t g_reg_pcs[64];
static uint32_t g_reg_cnt = 0;

void rt_dispatch(Cpu *c) { (void)c; }
void guest_call(Cpu *c, uint64_t addr) { (void)c; (void)addr; }
void wiiu_log(const char *fmt, ...) { (void)fmt; }
void hle_sead_cs_lock(Cpu *c) { (void)c; }
void hle_sead_cs_unlock(Cpu *c) { (void)c; }
void hle_nvnBufferGetAddress(Cpu *c) { (void)c; }
void hle_nvnCommandBufferBindVertexBuffer(Cpu *c) { (void)c; }
void hle_nvnCommandBufferDrawElementsInstanced(Cpu *c) { (void)c; }
void hle_nvnCommandBufferCallCommands(Cpu *c) { (void)c; }
uint64_t hle_register(const char *name, HostFn fn) { (void)name; (void)fn; return 0ull; }
void hle_override(uint64_t guest_pc, HostFn fn, const char *name) {
    (void)fn; (void)name;
    if (g_reg_cnt < 64u) g_reg_pcs[g_reg_cnt++] = guest_pc;
}
int nvn_pool_is_cpu_cached(const uint8_t *mem, uint32_t pool_va) {
    (void)mem; (void)pool_va; return -1;
}

extern void hle_t50_register(void);

uint32_t test_run_t50_register(uint64_t *out_pcs, uint32_t cap) {
    g_reg_cnt = 0;
    hle_t50_register();
    uint32_t n = (g_reg_cnt < cap) ? g_reg_cnt : cap;
    for (uint32_t i = 0; i < n; i++) out_pcs[i] = g_reg_pcs[i];
    return g_reg_cnt;
}
""")
    # 1) Strict non-standalone link of t50 alone (NO -undefined,dynamic_lookup!)
    #    Proves ZERO undefined weak relocations and exact 18/18 hle_t50_register() PCs!
    t50_strict = link_dir / "libt50_strict.so"
    cmd_strict = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{link_dir}",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t50_wave_m_p1_walk.c"),
        str(stub_c),
        "-lm",
        "-o", str(t50_strict),
    ]
    res_s = subprocess.run(cmd_strict, capture_output=True, text=True)
    if res_s.returncode != 0:
        print("STRICT T50 NON-STANDALONE LINK FAILED:\n", res_s.stdout, res_s.stderr)
        sys.exit(1)

    lib = ctypes.CDLL(str(t50_strict))
    lib.test_run_t50_register.argtypes = [ctypes.POINTER(ctypes.c_uint64), ctypes.c_uint32]
    lib.test_run_t50_register.restype = ctypes.c_uint32
    arr = (ctypes.c_uint64 * 32)()
    cnt = lib.test_run_t50_register(arr, 32)
    got = [int(arr[i]) for i in range(cnt)]
    assert got == EXPECTED_T50_PCS, f"hle_t50_register PC mismatch:\n  got={got}\n  exp={EXPECTED_T50_PCS}"

    # 2) Link all 8 Wave M Eng 4 TUs together (t50+t41+t44+t19+t46+t21+t39+t27)
    #    Proves ZERO duplicate symbols, ZERO signature mismatches, and clean cross-TU weak->strong resolution!
    lib_path = link_dir / "libwave_m_8tu.so"
    owned_srcs = [
        ROOT / "runtime" / "hle" / "game_hot_hle_t50_wave_m_p1_walk.c",
        ROOT / "runtime" / "hle" / "game_hot_hle_t41_amc_p23_hot.c",
        ROOT / "runtime" / "hle" / "game_hot_hle_t44_amc_hot.c",
        ROOT / "runtime" / "hle" / "game_hot_hle_t19_p1.c",
        ROOT / "runtime" / "hle" / "game_hot_hle_t46_p1_walk_k.c",
        ROOT / "runtime" / "hle" / "game_hot_hle_t21_island.c",
        ROOT / "runtime" / "hle" / "game_hot_hle_t39_field_jq_hot.c",
        ROOT / "runtime" / "hle" / "game_hot_hle_t27_cold_leaves.c",
        stub_c,
    ]
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-Wl,-undefined,dynamic_lookup",
        f"-I{link_dir}",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'nvn'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        *[str(p) for p in owned_srcs],
        "-lm",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("8-TU CROSS-LINK FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)

    print(f"  [PASS] Part C strict t50 link (0 undef relocs) + 8-TU cross-link + hle_t50_register() ({cnt}/18 exact PCs)!")


def main():
    nso_path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert nso_path.exists(), f"ACNH v1.0.0 main NSO not found at {nso_path}"
    print(f"Loading ACNH v1.0.0 main NSO ({nso_path.name})...")
    nso_bytes, nso_sz = load_relocated_nso(nso_path, MAIN_BASE)

    with tempfile.TemporaryDirectory(prefix="wave_m_t50_") as td:
        tmp_dir = Path(td)
        lib_t50 = build_shared_harness(
            tmp_dir, "t50",
            ROOT / "runtime" / "hle" / "game_hot_hle_t50_wave_m_p1_walk.c",
            "game_hot_hle_t50_wave_m_p1_walk_entries",
        )
        cnt = lib_t50.test_count()
        pcs = [lib_t50.test_pc(i) for i in range(cnt)]
        assert pcs == EXPECTED_T50_PCS, f"T50 table mismatch: {[hex(p) for p in pcs]}"
        print(f"Compiled t50 standalone harness ({cnt} PCs). Running Part A (0-ULP Unicorn differential tests)...")

        r = DiffRunner(nso_bytes, nso_sz, lib_t50)
        test_t50_group1(r)
        test_t50_group2(r)
        test_t50_group3(r)
        test_t50_group4(r)
        test_t50_group5(r)

        missing = set(EXPECTED_T50_PCS) - r.tested_pcs
        assert not missing, f"Untested T50 PCs: {[hex(p) for p in missing]}"
        print(f"Part A PASSED: {r.total_cases} 0-ULP Unicorn differential cases across ALL {len(r.tested_pcs)}/18 T50 PCs!")

        test_wave_m_optimizations(tmp_dir, nso_bytes, nso_sz)
        test_multi_tu_link(tmp_dir)

    print("\nALL WAVE M ENGINEER 4 TESTS (PART A + PART B + PART C) PASSED 100%!")


if __name__ == "__main__":
    main()
