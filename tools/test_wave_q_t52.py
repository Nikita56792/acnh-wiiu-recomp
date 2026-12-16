#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for Wave Q3 Eng F:
  - runtime/hle/game_hot_hle_t52_wave_q.c (all 8 registered PCs):
      1. 0x0299aa10: sead::SharcArchiveRes::convertPathToEntryIDImpl_
         (explicit [oob-guard] null-SFAT / null-FAT / entry_num<=0 proofs + full Unicorn diff)
      2. 0x02ad7750: NEON 3x4 -> 4x4 transposed matrix store leaf
      3. 0x029c33b0: hot pointer unlink/relink leaf (2.3% PC)
      4. 0x0159bd70: field spawn area / actor slot grid picker (232i)
      5. 0x01f2c350: lock-guarded resource dispatch helper (52i)
      6. 0x02664520: mode-indexed u32 getter leaf (20i)
      7. 0x02c45c40: aal intrusive list reset & walk + tail-call (76i)
      8. 0x029edd40: sead::RuntimeTypeInfo isDerivedFrom check (64i)
  - Constructor self-registration & non-standalone link check (0 undef weak relocs).
  - Real Wii U PPC32 Espresso cross-compile asm & hardware contract verification
    (0 lwarx/stwcx., 0 eieio/dcbt/dcbtst/dcbi, 0 TLS, 0 unintended FMA, .ctors present).
"""
import ctypes
import random
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

from unicorn import Uc, UcError, UC_ARCH_ARM64, UC_MODE_ARM, UC_PROT_ALL, UC_HOOK_CODE
from unicorn.arm64_const import (
    UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
    UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
    UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
    UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
    UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
    UC_ARM64_REG_SP, UC_ARM64_REG_PC,
    UC_ARM64_REG_Q8, UC_ARM64_REG_Q9, UC_ARM64_REG_Q10, UC_ARM64_REG_Q11,
    UC_ARM64_REG_Q12, UC_ARM64_REG_Q13, UC_ARM64_REG_Q14, UC_ARM64_REG_Q15,
    UC_ARM64_REG_CPACR_EL1,
)

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "recomp"))
from nso import Nso, R_AARCH64_RELATIVE

DEFAULT_MAIN_NSO = ROOT / "build" / "title" / "content" / "exefs" / "main"
PPC_GCC = Path("/opt/devkitpro/devkitPPC/bin/powerpc-eabi-gcc")
PPC_NM  = Path("/opt/devkitpro/devkitPPC/bin/powerpc-eabi-nm")
PPC_READELF = Path("/opt/devkitpro/devkitPPC/bin/powerpc-eabi-readelf")

MAIN_BASE  = 0x01000000
RET_LR     = 0x00800000
STUB_BASE  = 0x00810000
STACK_BASE = 0x06300000
STACK_SIZE = 0x00020000
HEAP_BASE  = 0x06400000
HEAP_SIZE  = 0x00500000
ARENA_SIZE = 0x06A00000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

EXPECTED_PCS = {
    0x0299aa10,
    0x02ad7750,
    0x029c33b0,
    0x0159bd70,
    0x01f2c350,
    0x02664520,
    0x02c45c40,
    0x029edd40,
}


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

extern const GameHotHleEntry *game_hot_hle_t52_wave_q_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_count(void) {
    uint32_t n = 0;
    game_hot_hle_t52_wave_q_entries(&n);
    return n;
}

uint32_t test_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t52_wave_q_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    g_guest_base = c->mem;
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t52_wave_q_entries(&n);
    for (uint32_t i = 0; i < n; i++) {
        if (e[i].guest_pc == pc) {
            e[i].fn(c);
            return 1;
        }
    }
    return 0;
}
"""


def compile_standalone_lib(tmp_dir: Path) -> ctypes.CDLL:
    harness_c = tmp_dir / "harness_t52q.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmp_dir / "libt52q_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t52_wave_q.c"),
        str(harness_c),
        "-lm",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("HOST COMPILE (t52_wave_q) FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    lib = ctypes.CDLL(str(lib_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    lib.test_count.restype = ctypes.c_uint32
    lib.test_pc.argtypes = [ctypes.c_uint32]
    lib.test_pc.restype = ctypes.c_uint32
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
UC_CALLEE_Q = [
    (8, UC_ARM64_REG_Q8), (9, UC_ARM64_REG_Q9), (10, UC_ARM64_REG_Q10),
    (11, UC_ARM64_REG_Q11), (12, UC_ARM64_REG_Q12), (13, UC_ARM64_REG_Q13),
    (14, UC_ARM64_REG_Q14), (15, UC_ARM64_REG_Q15),
]


def mem_rd(mode, uc, ap, addr, sz) -> bytes:
    if mode == "uc":
        return bytes(uc.mem_read(addr, sz))
    return ctypes.string_at(ap + addr, sz)


def mem_wr(mode, uc, ap, addr, data: bytes):
    if mode == "uc":
        uc.mem_write(addr, data)
    else:
        ctypes.memmove(ap + addr, data, len(data))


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
        mem_writes: list[tuple[int, bytes]] = None,
        stubs: dict[int, callable] = None,
        check_ranges: list[tuple[int, int]] = None,
        check_x0: bool = False,
        check_w0: bool = False,
        check_log: bool = True,
    ):
        regs = regs or {}
        mem_writes = mem_writes or []
        stubs = stubs or {}
        check_ranges = check_ranges or []

        self.clear_hooks()

        sp_init = STACK_BASE + STACK_SIZE - 0x1000
        zero_stack = b"\x00" * 0x2000
        self.uc.mem_write(sp_init - 0x1800, zero_stack)
        ctypes.memset(self.arena_ptr + sp_init - 0x1800, 0, len(zero_stack))

        saved_orig = []
        for addr, data in mem_writes:
            if self.base <= addr < self.base + self.nso_sz:
                orig = bytes(self.uc.mem_read(addr, len(data)))
                saved_orig.append((addr, orig))
            self.uc.mem_write(addr, data)
            ctypes.memmove(self.arena_ptr + addr, data, len(data))

        for s_addr in stubs:
            if STUB_BASE <= s_addr < STUB_BASE + 0x10000:
                self.uc.mem_write(s_addr, ARM64_RET_INSN)

        uc_log = []
        c_log = []

        def uc_hook_fn(uc, address, size, user_data):
            if address in stubs:
                fn = stubs[address]
                args = [uc.reg_read(r) for r in UC_ARG_X]
                res = fn("uc", address, args, uc, None, uc_log)
                if res is not None:
                    uc.reg_write(UC_ARM64_REG_X0, res & 0xFFFFFFFFFFFFFFFF)
                uc.reg_write(UC_ARM64_REG_PC, uc.reg_read(UC_ARM64_REG_X30))

        for s_addr in stubs:
            h = self.uc.hook_add(UC_HOOK_CODE, uc_hook_fn, begin=s_addr, end=s_addr)
            self._uc_hooks.append(h)

        for i, r in enumerate(UC_ARG_X):
            self.uc.reg_write(r, regs.get(i, 0))
        sentinels_x = {}
        for idx, r in UC_CALLEE_X:
            val = RET_LR if idx == 30 else regs.get(idx, 0xCAFE000000000000 | (idx << 16) | 0x1234)
            sentinels_x[idx] = val
            self.uc.reg_write(r, val)
        self.uc.reg_write(UC_ARM64_REG_SP, sp_init)
        sentinels_q = {}
        for idx, r in UC_CALLEE_Q:
            qv = (0xBEEF0000 + idx) | ((0xDEAD0000 + idx) << 32)
            sentinels_q[idx] = qv
            self.uc.reg_write(r, qv)

        self.uc.emu_start(pc, RET_LR, count=200000)

        uc_x0 = self.uc.reg_read(UC_ARM64_REG_X0)
        uc_sp = self.uc.reg_read(UC_ARM64_REG_SP)
        uc_mems = [(a, bytes(self.uc.mem_read(a, sz))) for a, sz in check_ranges]

        cpu = Cpu()
        cpu.mem = self.arena_ptr
        cpu.sp = sp_init
        for i in range(8):
            cpu.x[i] = regs.get(i, 0)
        for idx, _ in UC_CALLEE_X:
            cpu.x[idx] = sentinels_x[idx]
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
            res = fn("c", addr, args, None, self.arena_ptr, c_log)
            if res is not None:
                c.x[0] = res & 0xFFFFFFFFFFFFFFFF

        self.lib.test_set_guest_callback(c_guest_cb)
        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"test_invoke(0x{pc:08x}) returned 0"
        c_mems = [(a, ctypes.string_at(self.arena_ptr + a, sz)) for a, sz in check_ranges]

        for addr, orig in saved_orig:
            self.uc.mem_write(addr, orig)
            ctypes.memmove(self.arena_ptr + addr, orig, len(orig))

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
        if check_log:
            assert c_log == uc_log, f"[{label}] call log mismatch:\n  UC: {uc_log}\n  C : {c_log}"
        for (a, uc_b), (_, c_b) in zip(uc_mems, c_mems):
            if c_b != uc_b:
                for off in range(len(uc_b)):
                    if c_b[off] != uc_b[off]:
                        raise AssertionError(
                            f"[{label}] RAM diff at 0x{a+off:08x} (+0x{off:x}): "
                            f"uc=0x{uc_b[off]:02x} c=0x{c_b[off]:02x}"
                        )
        return uc_x0


def sarc_hash(name: bytes, key: int = 0x65) -> int:
    h = 0
    for b in name:
        sb = b - 256 if b >= 128 else b
        h = (h * key + sb) & 0xFFFFFFFF
    return h


# ============================================================================
# 1. 0x0299aa10: sead::SharcArchiveRes::convertPathToEntryIDImpl_
# ============================================================================
def test_0299aa10(h: DiffHarness) -> int:
    cases = 0
    SS_VT_DEFAULT = 0x0401c1c0  # standard sead::SafeString vtable (vt+0x18 == 0x010019c0 ret)

    # --- A. Explicit [oob-guard] null-header / empty-SFAT proof tests ---
    sp_init = STACK_BASE + STACK_SIZE - 0x1000
    obj_va  = HEAP_BASE + 0x1000
    path_va = HEAP_BASE + 0x1100
    str_va  = HEAP_BASE + 0x1200
    sfat_va = HEAP_BASE + 0x1300
    fat_va  = HEAP_BASE + 0x1400

    for label, x0_val, x1_val, sfat_ptr, entry_num, fat_ptr, expect_uc_trap in [
        ("null_mSFATHeader_ea0x8", obj_va, path_va, 0,       4,  fat_va, True),
        ("null_mFATEntrys_ea0x0",  obj_va, path_va, sfat_va, 4,  0,      True),
        ("zero_mEntryNum_nullFAT", obj_va, path_va, sfat_va, 0,  0,      True),
        ("zero_mEntryNum_nonnull", obj_va, path_va, sfat_va, 0,  fat_va, False),
        ("neg_mEntryNum",          obj_va, path_va, sfat_va, -5, fat_va, False),
        ("null_this",              0,      path_va, 0,       0,  0,      True),
        ("null_path",              obj_va, 0,       sfat_va, 4,  fat_va, True),
    ]:
        obj_buf = bytearray(0x60)
        struct.pack_into("<Q", obj_buf, 0x28, sfat_ptr)
        struct.pack_into("<Q", obj_buf, 0x30, HEAP_BASE + 0x2000)
        struct.pack_into("<i", obj_buf, 0x38, entry_num)
        struct.pack_into("<Q", obj_buf, 0x40, fat_ptr)
        struct.pack_into("<Q", obj_buf, 0x48, HEAP_BASE + 0x3000)
        struct.pack_into("<I", obj_buf, 0x50, 1)  # little-endian
        path_buf = struct.pack("<QQ", SS_VT_DEFAULT, str_va)
        sfat_buf = struct.pack("<III", 0x54414653, 0x0000000c, 0x65)

        for a, b in [(obj_va, bytes(obj_buf)), (path_va, path_buf), (str_va, b"test.bfres\x00"), (sfat_va, sfat_buf)]:
            h.uc.mem_write(a, b)
            ctypes.memmove(h.arena_ptr + a, b, len(b))

        # Verify ARM64 actually traps on null mSFATHeader (ea=0x8) / null mFATEntrys (ea=0x0)
        if expect_uc_trap:
            h.clear_hooks()
            h.uc.reg_write(UC_ARM64_REG_X0, x0_val)
            h.uc.reg_write(UC_ARM64_REG_X1, x1_val)
            h.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
            h.uc.reg_write(UC_ARM64_REG_SP, sp_init)
            trapped = False
            try:
                h.uc.emu_start(0x0299aa10, RET_LR, count=5000)
            except UcError:
                trapped = True
            assert trapped, f"[0299aa10:{label}] Expected raw ARM64 to fault on null pointer!"

        # Verify HLE returns 0xffffffff cleanly with ZERO memory fault!
        cpu = Cpu()
        cpu.mem = h.arena_ptr
        cpu.sp = sp_init
        cpu.x[0] = x0_val
        cpu.x[1] = x1_val
        cpu.x[30] = RET_LR
        for idx, _ in UC_CALLEE_X:
            if idx != 30:
                cpu.x[idx] = 0xABCD0000 | idx
        h.lib.test_set_guest_callback(GUEST_CALL_CB(lambda c, a: None))
        assert h.lib.test_invoke(0x0299aa10, ctypes.byref(cpu)) == 1
        assert cpu.x[0] == 0xFFFFFFFF, f"[0299aa10:{label}] expected 0xffffffff, got 0x{cpu.x[0]:x}"
        assert cpu.sp == sp_init and cpu.x[30] == RET_LR
        for idx, _ in UC_CALLEE_X:
            if idx != 30:
                assert cpu.x[idx] == (0xABCD0000 | idx)
        cases += 1

    # --- B. Helper to build SARC memory layout & diff against Unicorn ---
    def build_sarc_and_test(
        tag: str,
        entries: list[tuple[int, int, bytes | None]],
        query: bytes,
        endian_type: int = 1,
        hash_key: int = 0x65,
        custom_vt: bool = False,
        alias_ptr_idx: int | None = None,
        truncate_data_blk: bool = False,
    ):
        nonlocal cases
        pack_u32 = "<I" if endian_type == 1 else ">I"
        obj_va   = HEAP_BASE + 0x10000
        sfat_va  = HEAP_BASE + 0x10100
        fat_va   = HEAP_BASE + 0x10200
        fnt_va   = HEAP_BASE + 0x12000
        path_va  = HEAP_BASE + 0x18000
        qstr_va  = HEAP_BASE + 0x18100

        fnt_buf = bytearray()
        fat_buf = bytearray()
        entry_str_vas = []
        for h_val, col_idx, name_b in entries:
            if name_b is None:
                attr = 0
                entry_str_vas.append(None)
            else:
                while len(fnt_buf) % 4 != 0:
                    fnt_buf.append(0)
                off_words = len(fnt_buf) // 4
                entry_str_vas.append(fnt_va + len(fnt_buf))
                fnt_buf.extend(name_b + b"\x00")
                attr = ((col_idx & 0xFF) << 24) | (off_words & 0x00FFFFFF)
            fat_buf.extend(struct.pack(pack_u32, h_val))
            fat_buf.extend(struct.pack(pack_u32, attr))
            fat_buf.extend(struct.pack("<II", 0, 0))

        data_blk = (fnt_va + 1) if truncate_data_blk else (fnt_va + len(fnt_buf) + 0x100)
        sfat_buf = struct.pack("<II", 0x54414653, 0x0000000c) + struct.pack(pack_u32, hash_key)

        obj_buf = bytearray(0x60)
        struct.pack_into("<Q", obj_buf, 0x28, sfat_va)
        struct.pack_into("<Q", obj_buf, 0x30, fnt_va)
        struct.pack_into("<i", obj_buf, 0x38, len(entries))
        struct.pack_into("<Q", obj_buf, 0x40, fat_va)
        struct.pack_into("<Q", obj_buf, 0x48, data_blk)
        struct.pack_into("<I", obj_buf, 0x50, endian_type)

        use_qstr_va = entry_str_vas[alias_ptr_idx] if alias_ptr_idx is not None else qstr_va
        stubs = {}
        writes = [
            (obj_va, bytes(obj_buf)),
            (sfat_va, sfat_buf),
            (fat_va, bytes(fat_buf)),
            (fnt_va, bytes(fnt_buf) + b"\x00" * 16),
            (qstr_va, query + b"\x00" * 8),
        ]
        if custom_vt:
            vt_va = HEAP_BASE + 0x19000
            fn_va = STUB_BASE + 0x100
            vt_buf = struct.pack("<QQQQ", 0, 0, 0, fn_va)
            writes.append((vt_va, vt_buf))
            writes.append((path_va, struct.pack("<QQ", vt_va, use_qstr_va)))
            def custom_assure(mode, addr, args, uc, ap, log):
                log.append(("assure", hex(args[0])))
                return None
            stubs[fn_va] = custom_assure
        else:
            writes.append((path_va, struct.pack("<QQ", SS_VT_DEFAULT, use_qstr_va)))

        h.run_diff(
            0x0299aa10, f"0299aa10:{tag}",
            regs={0: obj_va, 1: path_va},
            mem_writes=writes,
            stubs=stubs,
            check_x0=True,
            check_log=True,
        )
        cases += 1

    # Single entry (hit, miss <, miss >) in both LE & BE
    for end_t, end_name in [(1, "le"), (0, "be")]:
        e1 = [(sarc_hash(b"Model/Tree.bfres"), 1, b"Model/Tree.bfres")]
        build_sarc_and_test(f"single_hit_{end_name}", e1, b"Model/Tree.bfres", endian_type=end_t)
        build_sarc_and_test(f"single_miss_lo_{end_name}", e1, b"a", endian_type=end_t)
        build_sarc_and_test(f"single_miss_hi_{end_name}", e1, b"zzzzzzzzz", endian_type=end_t)

    # Multi-entry archive (n=15) with varied string lengths (1..64) + UTF-8 high-bit bytes (sxtb!)
    names = [
        b"", b"a", b"ab", b"abc", b"abcd", b"abcde", b"abcdef", b"abcdefg",
        b"Layout/Common.bflyt", b"Model/NpcCat00.bfres", b"Shader/World.bfsha",
        b"Sound/Bgm_01.bars", b"\x80\xff\xfe/utf8_signed.bin",
        b"a" * 31, b"long_path_0123456789_abcdefghijklmnopqrstuvwxyz_end.bgyml",
    ]
    raw_entries = sorted([(sarc_hash(n), 1, n) for n in names], key=lambda t: t[0])
    for i, (_, _, n) in enumerate(raw_entries):
        build_sarc_and_test(f"multi15_hit_{i}", raw_entries, n, endian_type=1 if (i % 2 == 0) else 0)
    build_sarc_and_test("multi15_miss_mid", raw_entries, b"NonExistent/File.dat", endian_type=1)
    build_sarc_and_test("multi15_miss_be",  raw_entries, b"NonExistent/File.dat", endian_type=0)
    build_sarc_and_test("multi15_alias_ptr", raw_entries, raw_entries[7][2], alias_ptr_idx=7)
    build_sarc_and_test("multi15_custom_vt", raw_entries, raw_entries[3][2], custom_vt=True)
    build_sarc_and_test("multi15_trunc_data", raw_entries, raw_entries[5][2], truncate_data_blk=True)

    # Hash collision run (3 entries sharing the exact same hash!)
    col_h = sarc_hash(b"col_two")
    col_entries = [
        (0x00000001, 1, b"before"),
        (col_h, 1, b"col_one"),
        (col_h, 2, b"col_two"),
        (col_h, 3, b"col_three"),
        (0xFFFFFFFE, 1, b"after"),
    ]
    build_sarc_and_test("col_hit_1", col_entries, b"col_two")
    # Force hash to match col_h for col_one/col_three via custom hash_key=0 (every non-empty string hashes to last char!)
    # With key=0, hash("xa") == hash("ya") == hash("za") == ord('a')!
    k0_entries = [
        (ord("a") - 1, 1, b"prev"),
        (ord("a"), 1, b"xa"),
        (ord("a"), 2, b"ya"),
        (ord("a"), 3, b"za"),
        (ord("a") + 1, 1, b"next"),
    ]
    for q in [b"xa", b"ya", b"za", b"wa"]:
        build_sarc_and_test(f"col_k0_{q.decode()}", k0_entries, q, hash_key=0)
    # Collision run reaching end of archive without match (tests idx64 == end64 exit!)
    k0_end = [(ord("a"), 1, b"xa"), (ord("a"), 2, b"ya")]
    build_sarc_and_test("col_k0_end_miss", k0_end, b"wa", hash_key=0)

    # Hash-only entry (name_attr == 0) + degenerate col_idx == 0 on last entry
    build_sarc_and_test("hash_only", [(sarc_hash(b"only"), 0, None)], b"only")
    build_sarc_and_test("col_idx_zero_last", [(sarc_hash(b"last"), 0, b"last")], b"last")

    print(f"  [0x0299aa10] SharcArchiveRes::convertPathToEntryIDImpl_ PASSED ({cases} cases incl. 7 oob-guard proofs)")
    return cases


# ============================================================================
# 2. 0x02ad7750: NEON 3x4 -> 4x4 transposed matrix store leaf
# ============================================================================
def test_02ad7750(h: DiffHarness) -> int:
    rng = random.Random(0x2AD7750)
    cases = 0
    obj_va  = HEAP_BASE + 0x20000
    sub_va  = HEAP_BASE + 0x20400
    arr_va  = HEAP_BASE + 0x21000  # enough room before & after for negative idx!
    src_va  = HEAP_BASE + 0x24000

    special_words = [
        0x3F800000, 0xBF800000, 0x00000000, 0x80000000,
        0x7F800001, 0x7FC00000, 0x00000001, 0xFFFFFFFF,
        0x40490FDB, 0xC2C80000, 0x12345678, 0xDEADBEEF,
    ]
    for ci, (idx, init_flag, init_hdr, alias) in enumerate([
        (0,  0x00, 0xFFFFFFFF, False),
        (1,  0xDF, 0xA5B6C7D8, False),
        (5,  0x20, 0x0F000000, False),
        (-1, 0x01, 0xF0FFFFFF, False),
        (3,  0x80, 0x5A5A5A5A, True),   # in-place aliasing src == dst + 0x20!
        (12, 0x11, 0x99887766, False),
    ]):
        words = special_words if ci == 0 else [rng.getrandbits(32) for _ in range(12)]
        src_bytes = struct.pack("<12I", *words)
        dst_va = arr_va + idx * 0x60
        use_src = (dst_va + 0x20) if alias else src_va

        obj_buf = bytearray(0x300)
        struct.pack_into("<Q", obj_buf, 0x110, sub_va)
        obj_buf[0x2e0] = init_flag
        sub_buf = bytearray(0x40)
        struct.pack_into("<Q", sub_buf, 0x18, arr_va)
        dst_init = bytearray(0x60)
        struct.pack_into("<I", dst_init, 0, init_hdr)
        for o in range(4, 0x60, 4):
            struct.pack_into("<I", dst_init, o, 0xA5A5A5A5)
        if alias:
            dst_init[0x20:0x50] = src_bytes

        writes = [
            (obj_va, bytes(obj_buf)),
            (sub_va, bytes(sub_buf)),
            (dst_va, bytes(dst_init)),
        ]
        if not alias:
            writes.append((use_src, src_bytes))

        h.run_diff(
            0x02ad7750, f"02ad7750:case{ci}",
            regs={0: obj_va, 1: use_src, 2: idx & 0xFFFFFFFF},
            mem_writes=writes,
            check_ranges=[(obj_va + 0x2e0, 4), (dst_va, 0x60)],
        )
        cases += 1

    print(f"  [0x02ad7750] NEON 3x4->4x4 transpose leaf PASSED ({cases} cases incl. NaN/subnormal/alias)")
    return cases


# ============================================================================
# 3. 0x029c33b0: Hot pointer unlink/relink leaf (2.3% PC)
# ============================================================================
def test_029c33b0(h: DiffHarness) -> int:
    cases = 0
    obj_va  = HEAP_BASE + 0x30000
    prev_va = HEAP_BASE + 0x30200
    new_va  = HEAP_BASE + 0x30400
    g1_va   = HEAP_BASE + 0x30600
    g0_va   = struct.unpack_from("<Q", h.nso_img, 0x042e7ad8 - MAIN_BASE)[0]

    for prev in (0, prev_va):
        for newp in (0, new_va):
            obj_buf  = bytearray(0x100)
            struct.pack_into("<Q", obj_buf, 0xc0, 0x1111222233334444)
            struct.pack_into("<Q", obj_buf, 0xf0, prev)
            prev_buf = bytearray(0x40)
            struct.pack_into("<Q", prev_buf, 0x30, 0x5555666677778888)
            new_buf  = bytearray(0x40)
            struct.pack_into("<Q", new_buf, 0x30, 0x9999AAAABBBBCCCC)
            g1_buf   = bytearray(0x50)
            struct.pack_into("<Q", g1_buf, 0x40, 0xFEEDFACECAFEBABE)

            h.run_diff(
                0x029c33b0, f"029c33b0:prev={bool(prev)}_new={bool(newp)}",
                regs={0: obj_va, 1: newp},
                mem_writes=[
                    (obj_va, bytes(obj_buf)),
                    (prev_va, bytes(prev_buf)),
                    (new_va, bytes(new_buf)),
                    (g1_va, bytes(g1_buf)),
                    (g0_va, struct.pack("<Q", g1_va)),
                ],
                check_ranges=[(obj_va, 0x100), (prev_va, 0x40), (new_va, 0x40)],
            )
            cases += 1

    print(f"  [0x029c33b0] Pointer unlink/relink leaf PASSED ({cases} cases)")
    return cases


# ============================================================================
# 4. 0x0159bd70: Field spawn area / actor slot grid picker (232i)
# ============================================================================
def test_0159bd70(h: DiffHarness) -> int:
    cases = 0
    obj_va   = HEAP_BASE + 0x40000  # size >= 0x1400
    mgr_va   = HEAP_BASE + 0x42000
    arg1_va  = HEAP_BASE + 0x42100
    arg2_va  = HEAP_BASE + 0x42200
    arg3_va  = HEAP_BASE + 0x42300
    actor_va = HEAP_BASE + 0x42400
    act68_va = HEAP_BASE + 0x42600
    actvt_va = HEAP_BASE + 0x42800
    rng_va   = HEAP_BASE + 0x42900

    mgr_slot_va   = struct.unpack_from("<Q", h.nso_img, 0x042d3cd0 - MAIN_BASE)[0]
    guard_va      = struct.unpack_from("<Q", h.nso_img, 0x042e4cb8 - MAIN_BASE)[0]
    rtti_va       = struct.unpack_from("<Q", h.nso_img, 0x042e4cc0 - MAIN_BASE)[0]
    tls_slot_va   = struct.unpack_from("<Q", h.nso_img, 0x042d2b68 - MAIN_BASE)[0]
    act_vfn_va    = STUB_BASE + 0x200

    def run_case(
        tag: str,
        *,
        mgr_flag18: int = 1,
        bb80_ret: int = 1,
        active_slots: dict[int, int] = None,  # idx -> slot_id
        fa40_mode: str = "valid",  # "valid", "null_actor", "flag48_0", "flag49_0"
        guard_init: int = 1,
        guard_acq_ret: int = 1,
        rtti_ret: int = 1,
        skip_13e1: int = 0,
        kind: int = 0,
        arg2_flag: int = 0,
        c050_ret: int = 1,
        rand_seq: list[int] = None,
    ):
        nonlocal cases
        active_slots = active_slots or {}
        rand_seq = rand_seq or [0x80000000, 0x40000000]
        obj_buf = bytearray(0x1400)
        for idx, sid in active_slots.items():
            obj_buf[idx * 32 + 0x291] = 1
            struct.pack_into("<I", obj_buf, 0x4f8 + idx * 4, sid)
        obj_buf[0x13e1] = skip_13e1

        mgr_buf = bytearray(0x40)
        mgr_buf[0x18] = mgr_flag18
        act_buf = bytearray(0x80)
        struct.pack_into("<Q", act_buf, 0x00, actvt_va)
        struct.pack_into("<Q", act_buf, 0x68, act68_va)
        vt_buf = bytearray(0x40)
        struct.pack_into("<Q", vt_buf, 0x20, act_vfn_va)

        rng_idx = {"uc": 0, "c": 0}

        def st_119bb80(mode, addr, args, uc, ap, log):
            log.append(("119bb80", hex(args[0])))
            return bb80_ret

        def st_119bdf0(mode, addr, args, uc, ap, log):
            log.append(("119bdf0", hex(args[0]), hex(args[1])))
            return None

        def st_103fa40(mode, addr, args, uc, ap, log):
            log.append(("103fa40", hex(args[1]), args[2]))
            a_ptr = 0 if fa40_mode == "null_actor" else actor_va
            f48 = 0 if fa40_mode == "flag48_0" else 1
            f49 = 0 if fa40_mode == "flag49_0" else 1
            mem_wr(mode, uc, ap, args[0], struct.pack("<QBB", a_ptr, f48, f49))
            return None

        def st_103fcc0(mode, addr, args, uc, ap, log):
            log.append(("103fcc0",))
            return None

        def st_guard_acq(mode, addr, args, uc, ap, log):
            log.append(("guard_acq", hex(args[0])))
            return guard_acq_ret

        def st_guard_rel(mode, addr, args, uc, ap, log):
            log.append(("guard_rel", hex(args[0])))
            mem_wr(mode, uc, ap, args[0], b"\x01")
            return None

        def st_act_rtti(mode, addr, args, uc, ap, log):
            log.append(("act_rtti", hex(args[0]), hex(args[1])))
            return rtti_ret

        def st_152b280(mode, addr, args, uc, ap, log):
            log.append(("152b280", hex(args[1])))
            mem_wr(mode, uc, ap, args[0], struct.pack("<QQ", 0x11, 0x22))
            return None

        def st_119bea0(mode, addr, args, uc, ap, log):
            log.append(("119bea0", hex(args[0])))
            return None

        def st_152b3e0(mode, addr, args, uc, ap, log):
            log.append(("152b3e0",))
            return None

        def st_152ba70(mode, addr, args, uc, ap, log):
            log.append(("152ba70",))
            mem_wr(mode, uc, ap, args[0], b"\x00" * 0x28)
            return None

        def st_119c050(mode, addr, args, uc, ap, log):
            flags_b = mem_rd(mode, uc, ap, args[3], 1)[0]
            log.append(("119c050", hex(args[0]), args[2], flags_b))
            # Populate area bounds at [sp+0x48] and [sp+0x58]
            mem_wr(mode, uc, ap, args[1] + 0x08, struct.pack("<II", 10, 20))
            mem_wr(mode, uc, ap, args[1] + 0x18, struct.pack("<II", 50, 90))
            return c050_ret

        def st_15680b0(mode, addr, args, uc, ap, log):
            v0, v1 = struct.unpack("<II", mem_rd(mode, uc, ap, args[1], 8))
            log.append(("15680b0", v0, v1))
            mem_wr(mode, uc, ap, args[0] + 8, struct.pack("<II", v0, v1))
            return None

        def st_320e5c0(mode, addr, args, uc, ap, log):
            log.append(("tls", args[0]))
            return rng_va

        def st_29aa0e0(mode, addr, args, uc, ap, log):
            i = rng_idx[mode]
            rng_idx[mode] = i + 1
            val = rand_seq[i % len(rand_seq)]
            log.append(("rng", hex(args[0]), hex(val)))
            return val

        def st_152c0e0(mode, addr, args, uc, ap, log):
            log.append(("152c0e0",))
            return None

        stubs = {
            0x0119bb80: st_119bb80,
            0x0119bdf0: st_119bdf0,
            0x0103fa40: st_103fa40,
            0x0103fcc0: st_103fcc0,
            0x0320e3e0: st_guard_acq,
            0x0320e3f0: st_guard_rel,
            act_vfn_va: st_act_rtti,
            0x0152b280: st_152b280,
            0x0119bea0: st_119bea0,
            0x0152b3e0: st_152b3e0,
            0x0152ba70: st_152ba70,
            0x0119c050: st_119c050,
            0x015680b0: st_15680b0,
            0x0320e5c0: st_320e5c0,
            0x029aa0e0: st_29aa0e0,
            0x0152c0e0: st_152c0e0,
        }
        # Note: when mgr_flag18 == 0, C calls 0x0119bb40 which isn't stubbed in Unicorn;
        # let's ALSO stub 0x0119bb40 ONLY when mgr_flag18 == 0? Even better: in Unicorn 0x0119bb40
        # executes its real 16 insns and calls 0x0119bb80, while in C standalone guest_call(0x0119bb40)
        # triggers stub 0x0119bb40! So emulate 0x0119bb40 identically via stub when mgr_flag18 == 0!
        if mgr_flag18 == 0:
            def st_119bb40(mode, addr, args, uc, ap, log):
                log.append(("119bb40", hex(args[0])))
                mem_wr(mode, uc, ap, args[0] + 0x18, bytes([bb80_ret & 1]))
                return bb80_ret & 1
            stubs[0x0119bb40] = st_119bb40

        h.run_diff(
            0x0159bd70, f"0159bd70:{tag}",
            regs={0: obj_va, 1: arg1_va, 2: arg2_va, 3: arg3_va},
            mem_writes=[
                (obj_va, bytes(obj_buf)),
                (mgr_va, bytes(mgr_buf)),
                (mgr_slot_va, struct.pack("<Q", mgr_va)),
                (guard_va, bytes([guard_init])),
                (rtti_va, struct.pack("<Q", 0)),
                (tls_slot_va, struct.pack("<I", 7)),
                (arg1_va, b"\x00" * 0x10),
                (arg2_va, bytes([arg2_flag])),
                (arg3_va, struct.pack("<I", kind)),
                (actor_va, bytes(act_buf)),
                (actvt_va, bytes(vt_buf)),
            ],
            stubs=stubs,
            check_ranges=[(arg1_va, 0x10), (mgr_va + 0x18, 1), (guard_va, 1), (rtti_va, 8)],
            check_x0=True,
            check_log=True,
        )
        cases += 1

    # All jump table kinds (0..7, 99) + arg2_flag 0/1 for kind 5
    for k in (0, 1, 2, 3, 4, 6, 7, 99):
        run_case(f"kind_{k}", kind=k, active_slots={0: 101, 5: 202})
    run_case("kind_5_f0", kind=5, arg2_flag=0)
    run_case("kind_5_f1", kind=5, arg2_flag=1)
    run_case("c050_fail", kind=2, c050_ret=0)
    run_case("mgr_init_0_ret1", mgr_flag18=0, bb80_ret=1, kind=0)
    run_case("mgr_init_0_ret0", mgr_flag18=0, bb80_ret=0, kind=0)
    run_case("slot_id_zero_early", active_slots={3: 0}, kind=0)
    run_case("null_actor_early", active_slots={1: 9}, fa40_mode="null_actor")
    run_case("flag48_zero_early", active_slots={1: 9}, fa40_mode="flag48_0")
    run_case("flag49_zero_early", active_slots={1: 9}, fa40_mode="flag49_0")
    run_case("rtti_fail_early", active_slots={2: 7}, rtti_ret=0)
    run_case("guard_uninit_acq1", active_slots={4: 3}, guard_init=0, guard_acq_ret=1)
    run_case("guard_uninit_acq0", active_slots={4: 3}, guard_init=0, guard_acq_ret=0)
    run_case("skip_13e1", active_slots={0: 11, 19: 22}, skip_13e1=1, rand_seq=[0xFFFFFFFF, 0x12345678])

    print(f"  [0x0159bd70] FieldSpawn_pickGridCoord PASSED ({cases} cases)")
    return cases


# ============================================================================
# 5. 0x01f2c350: Lock-guarded resource dispatch helper (52i)
# ============================================================================
def test_01f2c350(h: DiffHarness) -> int:
    cases = 0
    obj_va  = HEAP_BASE + 0x50000  # size 0x27000
    flag_va = HEAP_BASE + 0x78000

    for (f31_mode, p0, p8, w23, w22, trylock_ret, w21) in [
        ("nonzero", 1, 1, 1, 1, 1, 1),
        ("null",    0, 1, 1, 1, 1, 1),
        ("zero",    1, 0, 1, 1, 1, 2),
        ("null",    1, 1, 0, 0, 0, 0),
        ("null",    1, 1, 0, 0, 0, 1),
        ("zero",    1, 1, 0, 0, 0, 2),
        ("null",    1, 1, 1, 1, 0, 1),
        ("null",    1, 1, 1, 1, 0, 2),
        ("null",    1, 1, 1, 1, 0, 3),
        ("null",    1, 1, 1, 0, 0, 1),
        ("null",    1, 1, 1, 0, 1, 1),
        ("null",    1, 1, 1, 0, 1, 2),
    ]:
        def st_1f31a90(mode, addr, args, uc, ap, log, _m=f31_mode):
            log.append(("1f31a90", hex(args[0])))
            if _m == "null":
                return 0
            return flag_va

        def st_lock(mode, addr, args, uc, ap, log):
            log.append(("lock", hex(args[0])))
            return None

        def st_trylock(mode, addr, args, uc, ap, log, _r=trylock_ret):
            log.append(("trylock", hex(args[0])))
            return _r

        def st_1f41b20(mode, addr, args, uc, ap, log):
            log.append(("1f41b20", hex(args[0])))
            return None

        def st_1f41bc0(mode, addr, args, uc, ap, log):
            log.append(("1f41bc0", hex(args[0])))
            return None

        writes = [
            (obj_va + 0x710, struct.pack("<QQ", 0x1000 if p0 else 0, 0x2000 if p8 else 0)),
            (obj_va + 0x26a40, struct.pack("<IBBB", w21, w23, 0, w22)),
            (flag_va, bytes([1 if f31_mode == "nonzero" else 0])),
        ]
        h.run_diff(
            0x01f2c350, f"01f2c350:{f31_mode}_{p0}{p8}_{w23}{w22}{trylock_ret}_{w21}",
            regs={0: obj_va},
            mem_writes=writes,
            stubs={
                0x01f31a90: st_1f31a90,
                0x029a25a0: st_lock,
                0x029a25b0: st_trylock,
                0x01f41b20: st_1f41b20,
                0x01f41bc0: st_1f41bc0,
            },
            check_x0=True,
            check_log=True,
        )
        cases += 1

    print(f"  [0x01f2c350] ResLock_dispatch PASSED ({cases} cases)")
    return cases


# ============================================================================
# 6. 0x02664520: Pure leaf mode-indexed u32 getter (20i)
# ============================================================================
def test_02664520(h: DiffHarness) -> int:
    cases = 0
    obj_va = HEAP_BASE + 0x80000
    p1_va  = HEAP_BASE + 0x80100
    p2_va  = HEAP_BASE + 0x80200

    p2_buf = bytearray(0x60)
    struct.pack_into("<I", p2_buf, 0x38, 0x11223344)
    struct.pack_into("<I", p2_buf, 0x48, 0x55667788)
    struct.pack_into("<I", p2_buf, 0x58, 0x99AABBCC)

    for has_p2 in (False, True):
        p1_buf = bytearray(0x60)
        struct.pack_into("<Q", p1_buf, 0x50, p2_va if has_p2 else 0)
        obj_buf = struct.pack("<QQ", 0, p1_va)
        for w1 in (0, 1, 2, 3, 4, 0xFFFFFFFF):
            h.run_diff(
                0x02664520, f"02664520:p2={int(has_p2)}_w1={w1}",
                regs={0: obj_va, 1: w1},
                mem_writes=[(obj_va, obj_buf), (p1_va, bytes(p1_buf)), (p2_va, bytes(p2_buf))],
                check_x0=True,
            )
            cases += 1

    print(f"  [0x02664520] ModelComp_getModeProp PASSED ({cases} cases)")
    return cases


# ============================================================================
# 7. 0x02c45c40: aal intrusive list reset & walk + tail-call 0x02c460a0 (76i)
# ============================================================================
def test_02c45c40(h: DiffHarness) -> int:
    cases = 0
    obj_va  = HEAP_BASE + 0x90000
    lst_va  = HEAP_BASE + 0x90400
    arr_va  = HEAP_BASE + 0x91000
    p30_va  = HEAP_BASE + 0x92000
    p18_va  = HEAP_BASE + 0x92100
    n0_va   = HEAP_BASE + 0x93000
    n1_va   = HEAP_BASE + 0x93200
    n2_va   = HEAP_BASE + 0x93400

    for (slot_bit, has_lst, cnt, node_off, nodes_ret) in [
        (0, False, 0,  0x20, []),
        (1, True,  0,  0x20, []),
        (0, True,  -1, 0x20, []),
        (1, True,  4,  0x20, [1, 0, 1]),
        (0, False, 0,  0x10, [0, 1]),
        (1, True,  2,  0x40, [0, 0, 0]),
    ]:
        obj_buf = bytearray(0x140)
        obj_buf[0xd8] = slot_bit
        struct.pack_into("<Q", obj_buf, 0x30, p30_va)
        struct.pack_into("<i", obj_buf, 0x1c, node_off)
        sentinel = obj_va + 8
        node_vas = [n0_va, n1_va, n2_va][:len(nodes_ret)]
        if not node_vas:
            struct.pack_into("<Q", obj_buf, 0x10, sentinel)
        else:
            struct.pack_into("<Q", obj_buf, 0x10, node_vas[0] + node_off)
        struct.pack_into("<Q", obj_buf, 0x120 + (slot_bit * 8), lst_va if has_lst else 0)

        lst_buf = bytearray(0x20)
        struct.pack_into("<i", lst_buf, 8, cnt)
        struct.pack_into("<Q", lst_buf, 0x10, arr_va)
        arr_buf = bytearray(0xa8 * 5)
        for i in range(5):
            struct.pack_into("<I", arr_buf, i * 0xa8, 0xDEAD0000 + i)
        p30_buf = bytearray(0x40)
        struct.pack_into("<Q", p30_buf, 0x18, p18_va)

        writes = [
            (obj_va, bytes(obj_buf)),
            (lst_va, bytes(lst_buf)),
            (arr_va, bytes(arr_buf)),
            (p30_va, bytes(p30_buf)),
        ]
        check_ranges = [(arr_va, len(arr_buf))]
        ret_by_obj = {}
        for i, nva in enumerate(node_vas):
            nb = bytearray(0x100)
            nxt = (node_vas[i + 1] + node_off) if (i + 1 < len(node_vas)) else sentinel
            struct.pack_into("<Q", nb, node_off + 8, nxt)
            struct.pack_into("<H", nb, 0x9a, 0xBEEF)
            writes.append((nva, bytes(nb)))
            check_ranges.append((nva + 0x9a, 2))
            ret_by_obj[nva] = nodes_ret[i]

        def st_2c4a900(mode, addr, args, uc, ap, log, _m=ret_by_obj):
            r = _m[args[0]]
            log.append(("2c4a900", hex(args[0]), r))
            return r

        def st_2c56a80(mode, addr, args, uc, ap, log):
            log.append(("2c56a80", hex(args[0])))
            return 0x77770000

        def st_2c502b0(mode, addr, args, uc, ap, log):
            log.append(("2c502b0", hex(args[0]), hex(args[1]), hex(args[2])))
            return None

        def st_2c45d70(mode, addr, args, uc, ap, log):
            log.append(("2c45d70", hex(args[0]), hex(args[1]), hex(args[2]), hex(args[3])))
            return None

        def st_2c460a0(mode, addr, args, uc, ap, log):
            log.append(("2c460a0", hex(args[0])))
            return None

        h.run_diff(
            0x02c45c40, f"02c45c40:s={slot_bit}_l={int(has_lst)}_c={cnt}_n={len(nodes_ret)}",
            regs={0: obj_va},
            mem_writes=writes,
            stubs={
                0x02c4a900: st_2c4a900,
                0x02c56a80: st_2c56a80,
                0x02c502b0: st_2c502b0,
                0x02c45d70: st_2c45d70,
                0x02c460a0: st_2c460a0,
            },
            check_ranges=check_ranges,
            check_log=True,
        )
        cases += 1

    print(f"  [0x02c45c40] aal_List_resetAndWalk PASSED ({cases} cases)")
    return cases


# ============================================================================
# 8. 0x029edd40: sead::RuntimeTypeInfo isDerivedFrom check (64i)
# ============================================================================
def test_029edd40(h: DiffHarness) -> int:
    cases = 0
    g1_va = struct.unpack_from("<Q", h.nso_img, 0x042e7dc8 - MAIN_BASE)[0]
    s1_va = struct.unpack_from("<Q", h.nso_img, 0x042e7dd0 - MAIN_BASE)[0]
    g2_va = struct.unpack_from("<Q", h.nso_img, 0x042e7e28 - MAIN_BASE)[0]
    s2_va = struct.unpack_from("<Q", h.nso_img, 0x042e7e30 - MAIN_BASE)[0]

    for g1_init in (0, 1):
        for g2_init in (0, 1):
            for acq_ret in (0, 1):
                if g1_init == 1 and g2_init == 1 and acq_ret == 0:
                    continue
                for x1_label, x1_val in [("s1", s1_va), ("s2", s2_va), ("other", 0x06555550)]:
                    def st_acq(mode, addr, args, uc, ap, log, _r=acq_ret):
                        log.append(("acq", hex(args[0])))
                        return _r

                    def st_rel(mode, addr, args, uc, ap, log):
                        log.append(("rel", hex(args[0])))
                        mem_wr(mode, uc, ap, args[0], b"\x01")
                        return None

                    h.run_diff(
                        0x029edd40, f"029edd40:g1={g1_init}_g2={g2_init}_a={acq_ret}_{x1_label}",
                        regs={0: HEAP_BASE + 0x100, 1: x1_val},
                        mem_writes=[
                            (g1_va, bytes([g1_init])),
                            (s1_va, struct.pack("<Q", 0)),
                            (g2_va, bytes([g2_init])),
                            (s2_va, struct.pack("<Q", 0)),
                        ],
                        stubs={0x0320e3e0: st_acq, 0x0320e3f0: st_rel},
                        check_ranges=[(g1_va, 1), (s1_va, 8), (g2_va, 1), (s2_va, 8)],
                        check_x0=True,
                        check_log=True,
                    )
                    cases += 1

    print(f"  [0x029edd40] RuntimeTypeInfo_isDerivedFrom PASSED ({cases} cases)")
    return cases


# ============================================================================
# Constructor self-registration + non-standalone link + PPC32 HW contract audit
# ============================================================================
def run_contract_and_ppc_checks(tmp_dir: Path):
    # 1. Host non-standalone link + constructor self-registration check
    stub_c = tmp_dir / "link_ctor_test.c"
    stub_c.write_text(r"""
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include "cpu.h"
#include "rt.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

static uint64_t g_reg_pcs[64];
static uint32_t g_reg_cnt = 0;

void rt_dispatch(Cpu *c) { (void)c; }
void hle_override(uint64_t a, HostFn fn, const char *n) {
    (void)fn; (void)n;
    if (g_reg_cnt < 64) g_reg_pcs[g_reg_cnt++] = a;
}

int main(void) {
    // Do NOT manually call register_game_hot_hle_t52_wave_q() — verify __attribute__((constructor)) ran!
    if (g_reg_cnt != 10u) {
        fprintf(stderr, "Expected 10 auto-registered PCs via constructor, got %u\n", g_reg_cnt);
        return 1;
    }
    return 0;
}
""")
    bin_path = tmp_dir / "wave_q_ctor_test"
    res = subprocess.run(
        [
            "cc", "-O2", "-ffp-contract=off",
            "-Wall", "-Wextra", "-Werror",
            "-Wno-unused-parameter", "-Wno-unused-function",
            f"-I{ROOT / 'runtime' / 'include'}",
            str(ROOT / "runtime" / "hle" / "game_hot_hle_t52_wave_q.c"),
            str(stub_c),
            "-lm",
            "-o", str(bin_path),
        ],
        capture_output=True, text=True,
    )
    assert res.returncode == 0, f"Non-standalone link check FAILED:\n{res.stdout}\n{res.stderr}"
    run_res = subprocess.run([str(bin_path)], capture_output=True, text=True)
    assert run_res.returncode == 0, f"Constructor self-registration check FAILED:\n{run_res.stdout}\n{run_res.stderr}"

    # 2. Source-level Wii U contract check
    src = (ROOT / "runtime" / "hle" / "game_hot_hle_t52_wave_q.c").read_text()
    code = re.sub(r"//.*|/\*.*?\*/", "", src, flags=re.S)
    assert "FP_CONTRACT OFF" in src, "Missing #pragma STDC FP_CONTRACT OFF"
    for forbidden, desc in [
        (r"\blwarx\b|\bstwcx\b", "inline lwarx/stwcx."),
        (r"\beieio\b|\bdcbt\b|\bdcbtst\b|\bdcbi\b", "forbidden PPC cache/barrier"),
        (r"__thread|_Thread_local", "TLS variable"),
    ]:
        assert not re.search(forbidden, code), f"Source violated Wii U contract: {desc}"

    # 3. Real Wii U PPC32 Espresso cross-compile asm & ELF check (no `make`!)
    if PPC_GCC.exists():
        ppc_s = tmp_dir / "t52_wave_q.s"
        ppc_o = tmp_dir / "t52_wave_q.o"
        ppc_flags = [
            "-DESPRESSO", "-D__WIIU__", "-mcpu=750", "-meabi", "-mhard-float",
            "-mpowerpc-gfxopt", "-Wa,-m750cl", "-O2", "-ffp-contract=off",
            "-fomit-frame-pointer", "-ffunction-sections", "-fdata-sections",
            "-fno-exceptions", "-fno-jump-tables", "-fno-math-errno", "-fno-trapping-math",
            "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-Wno-unused-function",
            f"-I{ROOT / 'runtime' / 'include'}",
            "-I/opt/devkitpro/wut/include",
        ]
        r_s = subprocess.run(
            [str(PPC_GCC), *ppc_flags, "-S", str(ROOT / "runtime" / "hle" / "game_hot_hle_t52_wave_q.c"), "-o", str(ppc_s)],
            capture_output=True, text=True,
        )
        assert r_s.returncode == 0, f"PPC32 asm compile FAILED:\n{r_s.stdout}\n{r_s.stderr}"
        asm_txt = ppc_s.read_text()
        for pat, desc in [
            (r"^\s+lwarx\b", "lwarx"),
            (r"^\s+stwcx\.", "stwcx."),
            (r"^\s+eieio\b", "eieio"),
            (r"^\s+dcbt\b", "dcbt"),
            (r"^\s+dcbtst\b", "dcbtst"),
            (r"^\s+dcbi\b", "dcbi"),
            (r"^\s+fn?m(add|sub)s?\b", "unintended FMA"),
        ]:
            assert not re.search(pat, asm_txt, re.M), f"PPC32 asm emitted forbidden {desc}!"
        assert ".ctors" in asm_txt or ".init_array" in asm_txt, "PPC32 asm missing .ctors/.init_array constructor!"

        r_o = subprocess.run(
            [str(PPC_GCC), *ppc_flags, "-c", str(ROOT / "runtime" / "hle" / "game_hot_hle_t52_wave_q.c"), "-o", str(ppc_o)],
            capture_output=True, text=True,
        )
        assert r_o.returncode == 0, f"PPC32 object compile FAILED:\n{r_o.stdout}\n{r_o.stderr}"
        r_nm = subprocess.run([str(PPC_NM), str(ppc_o)], capture_output=True, text=True)
        assert r_nm.returncode == 0
        undef_weaks = [ln for ln in r_nm.stdout.splitlines() if re.search(r"^\s+w\s+", ln)]
        assert not undef_weaks, f"PPC32 object has undefined weak symbols: {undef_weaks}"

        print("  [contracts] Host ctor self-reg + real PPC32 Espresso cross-compile audit PASSED (0 lwarx/eieio/dcbt/FMA/TLS/undef-weak, .ctors OK)")
    else:
        print("  [contracts] Host ctor self-reg + source HW contract PASSED (devkitPPC not found, skipped PPC32 asm check)")


def main():
    assert DEFAULT_MAIN_NSO.exists(), f"Missing {DEFAULT_MAIN_NSO}"
    print("Wave Q3 Eng F Unicorn 0-ULP Differential & Contract Test Suite")
    with tempfile.TemporaryDirectory(prefix="wave_q_t52_") as td:
        tmp = Path(td)
        main_img, main_sz = load_relocated_nso(DEFAULT_MAIN_NSO, MAIN_BASE)
        lib = compile_standalone_lib(tmp)

        cnt = lib.test_count()
        pcs = {lib.test_pc(i) for i in range(cnt)}
        assert pcs == EXPECTED_PCS, f"Registered PC mismatch: got {sorted(hex(p) for p in pcs)}"

        h = DiffHarness(main_img, main_sz, lib, MAIN_BASE)
        total = 0
        total += test_0299aa10(h)
        total += test_02ad7750(h)
        total += test_029c33b0(h)
        total += test_0159bd70(h)
        total += test_01f2c350(h)
        total += test_02664520(h)
        total += test_02c45c40(h)
        total += test_029edd40(h)
        run_contract_and_ppc_checks(tmp)

    print(f"ALL WAVE Q3 ENG F TESTS PASSED ({cnt} PCs, {total} Unicorn 0-ULP + oob-guard cases, 0 RAM diffs)!")


if __name__ == "__main__":
    main()
