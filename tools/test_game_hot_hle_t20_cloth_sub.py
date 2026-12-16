#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C bit-exact (0-ULP, 0-RAM-diff) differential test suite for:
  runtime/hle/game_hot_hle_t20_cloth_sub.c:
    1. 0x03124910: Havok Cloth Constraint + Collision Solver Loop (203 insns)
    2. 0x02f5fa00: PhiveCloth Per-Instance Update Loop (86 insns)
    3. 0x02f61700: PhiveCloth Bone Transform Writeback & Skinning (1616 insns)
    4. 0x02f49e80: Phive Skeleton Bone Driver Cache Update (199 insns)
    5. 0x02f69ee0: Phive Cloth Wind Force Applicator + inlined 0x02f6ac50 (329 + 151 insns)
    6. 0x031877e0: Havok Cloth Verlet Particle Integrator (273 insns)

Unicorn executes the REAL unstubbed ARM64 code from ACNH v1.0.0 `main` NSO
(including all inlined callees: 0x0311e6d0, 0x0311e6e0, 0x03085de0, 0x03124e70,
0x02a01070, 0x02ab6bb0, 0x01058f00, 0x02f5df70, 0x02f63730, 0x02f6ac50, 0x030840c0),
with only libm PLTs (sqrtf/sinf/cosf/memset/ReferSymbol) and external/virtual
callbacks stubbed identically on both sides.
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
    UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X8,
    UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
    UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
    UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
    UC_ARM64_REG_SP, UC_ARM64_REG_CPACR_EL1,
    UC_ARM64_REG_Q0,
    UC_ARM64_REG_Q8, UC_ARM64_REG_Q9, UC_ARM64_REG_Q10, UC_ARM64_REG_Q11,
    UC_ARM64_REG_Q12, UC_ARM64_REG_Q13, UC_ARM64_REG_Q14, UC_ARM64_REG_Q15,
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
HEAP_SIZE  = 0x00100000
ARENA_SIZE = 0x06600000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

# Target HLE addresses
ADDR_03124910 = 0x03124910
ADDR_02F5FA00 = 0x02f5fa00
ADDR_02F61700 = 0x02f61700
ADDR_02F49E80 = 0x02f49e80
ADDR_02F69EE0 = 0x02f69ee0
ADDR_031877E0 = 0x031877e0

# PLT GOT entries patched to stubs
GOT_MEMSET    = 0x042ce7e8
GOT_SQRTF     = 0x042ce880
GOT_SINF      = 0x042ce888
GOT_COSF      = 0x042ce890
GOT_REFERSYM  = 0x042cee90

STUB_MEMSET   = STUB_BASE + 0x000
STUB_SQRTF    = STUB_BASE + 0x010
STUB_SINF     = STUB_BASE + 0x020
STUB_COSF     = STUB_BASE + 0x030
STUB_REFERSYM = STUB_BASE + 0x040

# Virtual/callback stub addresses in STUB_BASE
STUB_VFN_GET_MAT   = STUB_BASE + 0x060  # vtable+0x70: get bone mat34
STUB_VFN_SET_MAT   = STUB_BASE + 0x070  # vtable+0x68: set bone mat34
STUB_VFN_ERR_DTOR  = STUB_BASE + 0x080  # mat_d0 vtable+0x18
STUB_VFN_SOLVER    = STUB_BASE + 0x090  # 0x03085de0 jump-table fn
STUB_VFN_CSET      = STUB_BASE + 0x0a0  # cset vtable+0x38
STUB_VFN_ACTION    = STUB_BASE + 0x0b0  # sim action vtable+0x20

# External game functions stubbed identically on both sides
EXT_TLS_GET      = 0x02f86e40
EXT_MON_BEGIN    = 0x02fb7d70
EXT_MON_END      = 0x02fb7de0
EXT_03126070     = 0x03126070
EXT_02F614B0     = 0x02f614b0
EXT_02F64320     = 0x02f64320
EXT_02F645E0     = 0x02f645e0
EXT_02F64280     = 0x02f64280
EXT_02990820     = 0x02990820
EXT_02B2C160     = 0x02b2c160
EXT_02F577F0     = 0x02f577f0
EXT_02F57AC0     = 0x02f57ac0
EXT_02F4A330     = 0x02f4a330
EXT_02F6A410     = 0x02f6a410
EXT_02F60B50     = 0x02f60b50
EXT_02F84270     = 0x02f84270
EXT_02F846E0     = 0x02f846e0

ALL_EXT_HOOKS = [
    EXT_TLS_GET, EXT_MON_BEGIN, EXT_MON_END, EXT_03126070,
    EXT_02F614B0, EXT_02F64320, EXT_02F645E0,
    EXT_02F64280, EXT_02990820, EXT_02B2C160,
    EXT_02F577F0, EXT_02F57AC0, EXT_02F4A330,
    EXT_02F6A410, EXT_02F60B50,
    EXT_02F84270, EXT_02F846E0,
]

_libm_name = ctypes.util.find_library("m") or "libSystem.B.dylib"
LIBM = ctypes.CDLL(_libm_name)
for _fn in ("sqrtf", "sinf", "cosf"):
    _f = getattr(LIBM, _fn)
    _f.argtypes = [ctypes.c_float]
    _f.restype = ctypes.c_float


def f32_to_u32(v: float) -> int:
    return struct.unpack("<I", struct.pack("<f", v))[0]


def u32_to_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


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

const GameHotHleEntry *game_hot_hle_t20_cloth_sub_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) {
    g_cb = cb;
}

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) {
        g_cb(c, addr);
    }
}

int test_call_hle(Cpu *c, uint32_t pc) {
    uint32_t n = 0;
    const GameHotHleEntry *tbl = game_hot_hle_t20_cloth_sub_entries(&n);
    for (uint32_t i = 0; i < n; i++) {
        if (tbl[i].guest_pc == pc) {
            tbl[i].fn(c);
            return 1;
        }
    }
    return 0;
}
"""


def build_c_lib():
    tmp = tempfile.TemporaryDirectory(prefix="t20_cloth_sub_test_")
    harness_c = Path(tmp.name) / "harness.c"
    harness_c.write_text(HARNESS_C)
    so_path = Path(tmp.name) / "libt20clothsub.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O3", "-Wall", "-Wextra",
        "-fno-builtin-sinf", "-fno-builtin-cosf",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(harness_c),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t20_cloth_sub.c"),
        "-lm",
        "-o", str(so_path),
    ]
    subprocess.run(cmd, check=True)
    lib = ctypes.CDLL(str(so_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    lib.test_call_hle.argtypes = [ctypes.POINTER(Cpu), ctypes.c_uint32]
    lib.test_call_hle.restype = ctypes.c_int
    return tmp, lib


class DiffHarness:
    def __init__(self, nso_path: Path, lib):
        self.lib = lib
        self.nso = Nso(str(nso_path))
        img = bytearray(self.nso.image)
        for off, rtype, sym, addend in self.nso.relocs:
            if rtype == R_AARCH64_RELATIVE and off + 8 <= len(img):
                struct.pack_into("<Q", img, off, MAIN_BASE + addend)

        for got_va, stub_va in [
            (GOT_MEMSET,   STUB_MEMSET),
            (GOT_SQRTF,    STUB_SQRTF),
            (GOT_SINF,     STUB_SINF),
            (GOT_COSF,     STUB_COSF),
            (GOT_REFERSYM, STUB_REFERSYM),
        ]:
            struct.pack_into("<Q", img, got_va - MAIN_BASE, stub_va)

        self.base_img = bytes(img)
        self.img_len = len(self.base_img)

        self.arena = (ctypes.c_uint8 * ARENA_SIZE)()
        ctypes.memmove(ctypes.addressof(self.arena) + MAIN_BASE, self.base_img, self.img_len)

        self.mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)

        self.mu.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
        self.mu.mem_write(RET_LR, ARM64_RET_INSN)
        for off in range(0, 0x100, 0x10):
            self.mu.mem_write(STUB_BASE + off, ARM64_RET_INSN)

        map_len = (self.img_len + 0xFFF) & ~0xFFF
        self.mu.mem_map(MAIN_BASE, map_len, UC_PROT_ALL)
        self.mu.mem_write(MAIN_BASE, self.base_img)

        self.mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.mu.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        self.uc_handlers = {}
        self.c_handlers = {}
        self.ext_intercept = set()  # extra addresses to intercept in Unicorn (e.g. 0x02f61700 when testing 0x02f5fa00)
        self.uc_log = []
        self.c_log = []

        self._install_builtin_stubs()
        self.mu.hook_add(UC_HOOK_CODE, self._uc_stub_hook, begin=STUB_BASE, end=STUB_BASE + 0x100)
        for addr in ALL_EXT_HOOKS + [ADDR_02F61700]:
            self.mu.hook_add(UC_HOOK_CODE, self._uc_ext_hook, begin=addr, end=addr + 4)

        self._c_cb_ref = GUEST_CALL_CB(self._c_guest_call)
        self.lib.test_set_guest_callback(self._c_cb_ref)

    def _install_builtin_stubs(self):
        def make_uc_math(fn):
            def h(mu):
                q0 = mu.reg_read(UC_ARM64_REG_Q0)
                r = fn(u32_to_f32(q0 & 0xFFFFFFFF))
                mu.reg_write(UC_ARM64_REG_Q0, f32_to_u32(r))
            return h

        self.uc_handlers[STUB_SQRTF] = make_uc_math(LIBM.sqrtf)
        self.uc_handlers[STUB_SINF]  = make_uc_math(LIBM.sinf)
        self.uc_handlers[STUB_COSF]  = make_uc_math(LIBM.cosf)
        self.uc_handlers[STUB_REFERSYM] = lambda mu: None

        def uc_memset(mu):
            dst = mu.reg_read(UC_ARM64_REG_X0)
            val = mu.reg_read(UC_ARM64_REG_X1) & 0xFF
            n   = mu.reg_read(UC_ARM64_REG_X2)
            if n:
                mu.mem_write(dst, bytes([val]) * n)
            mu.reg_write(UC_ARM64_REG_X0, dst)
        self.uc_handlers[STUB_MEMSET] = uc_memset

    def _uc_stub_hook(self, uc, address, size, user_data):
        fn = self.uc_handlers.get(address)
        if fn is not None:
            fn(uc)

    def _uc_ext_hook(self, uc, address, size, user_data):
        if address in self.ext_intercept:
            fn = self.uc_handlers.get(address)
            if fn is not None:
                fn(uc)
            uc.reg_write(UC_ARM64_REG_PC_SAFE, uc.reg_read(UC_ARM64_REG_X30))

    def _c_guest_call(self, cpu_ptr, addr):
        fn = self.c_handlers.get(addr)
        if fn is not None:
            fn(cpu_ptr.contents)
            return
        # If addr is a real NSO function (like 0x01058f00 or 0x02f6ac50), run it in Unicorn
        # using the C arena memory so C and Unicorn share the exact same sub-callee!
        self._run_uc_subcall_for_c(cpu_ptr.contents, addr)

    def _run_uc_subcall_for_c(self, cpu, addr):
        # Sync heap + stack from C arena -> Unicorn, run addr, sync back!
        base = ctypes.addressof(self.arena)
        self.mu.mem_write(HEAP_BASE, ctypes.string_at(base + HEAP_BASE, HEAP_SIZE))
        self.mu.mem_write(STACK_BASE, ctypes.string_at(base + STACK_BASE, STACK_SIZE))
        saved_pc_regs = {}
        for r_i, ureg in enumerate([UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2,
                                    UC_ARM64_REG_X3, UC_ARM64_REG_X4, UC_ARM64_REG_X5,
                                    UC_ARM64_REG_X6, UC_ARM64_REG_X8]):
            xi = 8 if r_i == 7 else r_i
            self.mu.reg_write(ureg, cpu.x[xi])
        self.mu.reg_write(UC_ARM64_REG_SP, cpu.sp)
        self.mu.reg_write(UC_ARM64_REG_X30, RET_LR)
        q0_val = int.from_bytes(bytes(cpu.v[0].b), "little")
        self.mu.reg_write(UC_ARM64_REG_Q0, q0_val)
        # Swap logs temporarily so any nested ext hooks log to c_log
        saved_uc_log = self.uc_log
        self.uc_log = self.c_log
        try:
            self.mu.emu_start(addr, RET_LR, timeout=5_000_000)
        finally:
            self.uc_log = saved_uc_log
        cpu.x[0] = self.mu.reg_read(UC_ARM64_REG_X0)
        q0_out = self.mu.reg_read(UC_ARM64_REG_Q0).to_bytes(16, "little")
        for i in range(16):
            cpu.v[0].b[i] = q0_out[i]
        ctypes.memmove(base + HEAP_BASE, bytes(self.mu.mem_read(HEAP_BASE, HEAP_SIZE)), HEAP_SIZE)
        ctypes.memmove(base + STACK_BASE, bytes(self.mu.mem_read(STACK_BASE, STACK_SIZE)), STACK_SIZE)

    def reset_memory(self, globals_patch=None):
        base = ctypes.addressof(self.arena)
        ctypes.memmove(base + MAIN_BASE, self.base_img, self.img_len)
        ctypes.memset(base + HEAP_BASE, 0, HEAP_SIZE)
        ctypes.memset(base + STACK_BASE, 0, STACK_SIZE)
        if globals_patch:
            for va, data in globals_patch.items():
                ctypes.memmove(base + va, data, len(data))
                self.mu.mem_write(va, data)

    def write_mem(self, va: int, data: bytes):
        base = ctypes.addressof(self.arena)
        ctypes.memmove(base + va, data, len(data))

    def read_heap(self, start: int, length: int) -> bytes:
        base = ctypes.addressof(self.arena)
        return ctypes.string_at(base + start, length)

    def run_and_compare(self, fn_addr: int, regs: dict, s0: float = 0.0,
                        heap_check_len: int = 0x8000, check_x0: bool = False,
                        ext_intercept=(), handlers=None, globals_patch=None,
                        label: str = ""):
        # Configure handlers
        self.ext_intercept = set(ext_intercept)
        self.uc_log = []
        self.c_log = []
        for k in list(self.uc_handlers.keys()):
            if k not in (STUB_MEMSET, STUB_SQRTF, STUB_SINF, STUB_COSF, STUB_REFERSYM):
                del self.uc_handlers[k]
        self.c_handlers.clear()
        if handlers:
            for addr, (uh, ch) in handlers.items():
                if uh is not None:
                    self.uc_handlers[addr] = uh
                if ch is not None:
                    self.c_handlers[addr] = ch

        base = ctypes.addressof(self.arena)
        if globals_patch:
            for va, data in globals_patch.items():
                ctypes.memmove(base + va, data, len(data))

        init_heap = ctypes.string_at(base + HEAP_BASE, heap_check_len)
        sp_init = STACK_BASE + STACK_SIZE - 0x400

        # 1) Run Unicorn on REAL ARM64 NSO code
        self.mu.mem_write(MAIN_BASE, ctypes.string_at(base + MAIN_BASE, self.img_len))
        self.mu.mem_write(HEAP_BASE, init_heap + b"\x00" * (HEAP_SIZE - heap_check_len))
        self.mu.mem_write(STACK_BASE, b"\x00" * STACK_SIZE)

        # Sentinel callee-saved regs
        callee_x = [UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
                    UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
                    UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29]
        callee_q = [UC_ARM64_REG_Q8, UC_ARM64_REG_Q9, UC_ARM64_REG_Q10, UC_ARM64_REG_Q11,
                    UC_ARM64_REG_Q12, UC_ARM64_REG_Q13, UC_ARM64_REG_Q14, UC_ARM64_REG_Q15]

        for i, ureg in enumerate([UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2,
                                  UC_ARM64_REG_X3, UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6]):
            self.mu.reg_write(ureg, regs.get(i, 0))
        for i, ureg in enumerate(callee_x):
            self.mu.reg_write(ureg, 0xCAFE0000 + i)
        for i, ureg in enumerate(callee_q):
            self.mu.reg_write(ureg, 0x1122334455667700 + i)
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)
        self.mu.reg_write(UC_ARM64_REG_X30, RET_LR)
        self.mu.reg_write(UC_ARM64_REG_Q0, f32_to_u32(s0))

        self.mu.emu_start(fn_addr, RET_LR, timeout=5_000_000)
        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_heap = bytes(self.mu.mem_read(HEAP_BASE, heap_check_len))
        uc_log = list(self.uc_log)

        # 2) Run host-compiled C HLE
        ctypes.memmove(base + HEAP_BASE, init_heap, heap_check_len)
        ctypes.memset(base + HEAP_BASE + heap_check_len, 0, HEAP_SIZE - heap_check_len)
        ctypes.memset(base + STACK_BASE, 0, STACK_SIZE)
        # Re-sync globals in case Unicorn mutated any writable data
        if globals_patch:
            for va, data in globals_patch.items():
                ctypes.memmove(base + va, data, len(data))

        cpu = Cpu()
        cpu.mem = base
        cpu.sp = sp_init
        cpu.x[30] = RET_LR
        for k, v in regs.items():
            cpu.x[k] = v
        for i in range(19, 30):
            cpu.x[i] = 0xCAFE0000 + (i - 19)
        for i in range(8, 16):
            val = (0x1122334455667700 + (i - 8)).to_bytes(16, "little")
            for b_i in range(16):
                cpu.v[i].b[b_i] = val[b_i]
        s0_bytes = struct.pack("<I", f32_to_u32(s0)) + b"\x00" * 12
        for b_i in range(16):
            cpu.v[0].b[b_i] = s0_bytes[b_i]

        self.c_log = []
        ok = self.lib.test_call_hle(ctypes.byref(cpu), fn_addr)
        assert ok == 1, f"HLE 0x{fn_addr:08x} not found in table"

        c_x0 = cpu.x[0]
        c_heap = ctypes.string_at(base + HEAP_BASE, heap_check_len)
        c_log = list(self.c_log)

        # Verify callee-saved registers & SP
        assert cpu.sp == sp_init, f"[{label}] SP clobbered: 0x{cpu.sp:x} != 0x{sp_init:x}"
        assert cpu.x[30] == RET_LR, f"[{label}] LR clobbered: 0x{cpu.x[30]:x}"
        for i in range(19, 30):
            assert cpu.x[i] == 0xCAFE0000 + (i - 19), f"[{label}] x[{i}] clobbered"
        for i in range(8, 16):
            got = int.from_bytes(bytes(cpu.v[i].b), "little")
            exp = 0x1122334455667700 + (i - 8)
            assert got == exp, f"[{label}] q[{i}] clobbered: {got:x} != {exp:x}"

        if check_x0:
            assert (c_x0 & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), (
                f"[{label}] x0 mismatch: C=0x{c_x0:x} UC=0x{uc_x0:x}"
            )
        assert c_log == uc_log, (
            f"[{label}] callback trace mismatch:\n  C ({len(c_log)}):  {c_log[:10]}\n  UC ({len(uc_log)}): {uc_log[:10]}"
        )
        if c_heap != uc_heap:
            diffs = []
            for off in range(0, heap_check_len, 4):
                cu = struct.unpack_from("<I", c_heap, off)[0]
                uu = struct.unpack_from("<I", uc_heap, off)[0]
                if cu != uu:
                    cf = u32_to_f32(cu)
                    uf = u32_to_f32(uu)
                    diffs.append(f"  +0x{off:04x} (0x{HEAP_BASE+off:08x}): C=0x{cu:08x} ({cf!r}) vs UC=0x{uu:08x} ({uf!r})")
                    if len(diffs) >= 12:
                        break
            raise AssertionError(f"[{label}] RAM diff!\n" + "\n".join(diffs))


# Fix Unicorn PC register constant import
from unicorn.arm64_const import UC_ARM64_REG_PC as UC_ARM64_REG_PC_SAFE


def put_u8(buf, off, v):  buf[off] = v & 0xFF
def put_i16(buf, off, v): struct.pack_into("<h", buf, off, v)
def put_u16(buf, off, v): struct.pack_into("<H", buf, off, v)
def put_u32(buf, off, v): struct.pack_into("<I", buf, off, v & 0xFFFFFFFF)
def put_i32(buf, off, v): struct.pack_into("<i", buf, off, v)
def put_u64(buf, off, v): struct.pack_into("<Q", buf, off, v)
def put_f32(buf, off, v): struct.pack_into("<f", buf, off, v)


def make_rand_mat34(rng):
    # Random invertible 3x4 matrix
    ax, ay, az = rng.uniform(-3, 3), rng.uniform(-3, 3), rng.uniform(-3, 3)
    cx, sx = math.cos(ax), math.sin(ax)
    cy, sy = math.cos(ay), math.sin(ay)
    cz, sz = math.cos(az), math.sin(az)
    sc = rng.uniform(0.5, 2.0)
    m = [
        sc * (cy * cz), sc * (-cy * sz), sc * sy, rng.uniform(-10, 10),
        sc * (sx * sy * cz + cx * sz), sc * (-sx * sy * sz + cx * cz), sc * (-sx * cy), rng.uniform(-10, 10),
        sc * (-cx * sy * cz + sx * sz), sc * (cx * sy * sz + sx * cz), sc * (cx * cy), rng.uniform(-10, 10),
    ]
    return [u32_to_f32(f32_to_u32(x)) for x in m]


# ============================================================================
# 1. Tests for 0x03124910 (Havok Cloth Constraint Solver Loop)
# ============================================================================

def test_03124910(h: DiffHarness) -> int:
    rng = random.Random(202501)
    n_cases = 0
    mon_key_va = HEAP_BASE + 0x0010
    globals_patch = {0x0432a848: struct.pack("<Q", mon_key_va)}

    for case in range(24):
        h.reset_memory(globals_patch)
        heap = bytearray(0x4000)
        put_u16(heap, 0x0010, 0x0042)

        op       = HEAP_BASE + 0x0100
        arg1     = HEAP_BASE + 0x0200
        sim_data = HEAP_BASE + 0x0300
        sim_270  = HEAP_BASE + 0x0600
        sd18     = HEAP_BASE + 0x0800
        arr1     = HEAP_BASE + 0x0a00
        map_obj  = HEAP_BASE + 0x0b00
        arr2     = HEAP_BASE + 0x0c00
        x23_obj  = HEAP_BASE + 0x0d00
        cfg_arr  = HEAP_BASE + 0x0e00
        idx_list = HEAP_BASE + 0x1000
        csets    = HEAP_BASE + 0x1100
        disp_obj = HEAP_BASE + 0x1200
        disp_tbl = HEAP_BASE + 0x1300
        cset_vt  = HEAP_BASE + 0x1400
        cset0    = HEAP_BASE + 0x1500
        cset1    = HEAP_BASE + 0x1580
        arr98    = HEAP_BASE + 0x1600
        act_m    = HEAP_BASE + 0x1700
        st_obj   = HEAP_BASE + 0x1800
        st_hdr   = HEAP_BASE + 0x1900
        st_tarr  = HEAP_BASE + 0x1a00
        st_sarr  = HEAP_BASE + 0x1b00
        item0    = HEAP_BASE + 0x1c00
        item1    = HEAP_BASE + 0x1c80

        use_mon = (case % 4 == 0)
        mon_ptr = (HEAP_BASE + 0x2000) if use_mon else 0

        put_u64(heap, sim_data - HEAP_BASE + 0x18, sd18)
        put_u64(heap, sim_data - HEAP_BASE + 0x270, sim_270)
        put_u64(heap, sim_data - HEAP_BASE + 0x278, disp_obj)

        w24_in = case % 3
        put_u32(heap, sim_data - HEAP_BASE + 0x140, w24_in)
        put_f32(heap, sim_data - HEAP_BASE + 0x144, 1.0 if (case % 2 == 0) else 0.75)
        put_f32(heap, sim_data - HEAP_BASE + 0x148, 1.0 if (case % 3 != 1) else 1.25)

        # sim_270 map lookup
        put_u32(heap, sim_270 - HEAP_BASE + 0x90, 2)
        put_u32(heap, sim_270 - HEAP_BASE + 0x134, 77)
        put_u64(heap, sim_270 - HEAP_BASE + 0x88, arr1)
        put_u32(heap, arr1 - HEAP_BASE + 0x00, 11)
        put_u64(heap, arr1 - HEAP_BASE + 0x08, 0)
        put_u32(heap, arr1 - HEAP_BASE + 0x10, 77)
        put_u64(heap, arr1 - HEAP_BASE + 0x18, map_obj)

        # op + map_obj -> x23
        put_u32(heap, op - HEAP_BASE + 0x20, 55)
        put_u64(heap, op - HEAP_BASE + 0x50, cfg_arr)
        put_u32(heap, map_obj - HEAP_BASE + 0x28, 2)
        put_u64(heap, map_obj - HEAP_BASE + 0x20, arr2)
        put_u32(heap, arr2 - HEAP_BASE + 0x00, 55)
        put_u64(heap, arr2 - HEAP_BASE + 0x08, x23_obj)

        # x23 -> cfg_idx = 1, w23 (0 -> fallback to cfg[0x28])
        cfg_idx = 1
        put_u64(heap, x23_obj - HEAP_BASE + 0x18, op)
        put_u32(heap, x23_obj - HEAP_BASE + 0x24, cfg_idx)
        put_u32(heap, x23_obj - HEAP_BASE + 0x28, case % 3)

        cfg_off = cfg_arr - HEAP_BASE + cfg_idx * 0x30
        put_u64(heap, cfg_off + 0x08, idx_list)
        list_cnt = 0 if case == 1 else (1 + (case % 4))
        put_i32(heap, cfg_off + 0x10, list_cnt)
        put_u8(heap, cfg_off + 0x28, 1 + (case % 2))
        put_u8(heap, cfg_off + 0x29, 0 if case == 2 else (1 + (case % 3)))
        put_u8(heap, cfg_off + 0x2b, case & 1)

        for k in range(list_cnt):
            v = -1 if (k == 1 and case % 2 == 1) else (k % 2)
            put_i32(heap, idx_list - HEAP_BASE + k * 4, v)

        # Constraint sets & dispatch table
        put_u64(heap, sd18 - HEAP_BASE + 0x88, csets)
        put_u64(heap, csets - HEAP_BASE + 0, cset0)
        put_u64(heap, csets - HEAP_BASE + 8, cset1)
        put_u64(heap, cset0 - HEAP_BASE, cset_vt)
        put_u64(heap, cset1 - HEAP_BASE, cset_vt)
        put_u64(heap, cset_vt - HEAP_BASE + 0x38, STUB_VFN_CSET)

        put_u64(heap, disp_obj - HEAP_BASE + 0x18, disp_tbl)
        for m_i in range(4):
            put_u64(heap, disp_tbl - HEAP_BASE + m_i * 8, STUB_VFN_SOLVER)

        # Post-loop 0x03124e70 timer update (REAL unstubbed ARM64!)
        enable_post = (case % 2 == 0)
        put_u8(heap, sim_data - HEAP_BASE + 0x269, 1 if enable_post else 0)
        put_u64(heap, sd18 - HEAP_BASE + 0x98, arr98)
        put_i32(heap, sd18 - HEAP_BASE + 0xa0, 2)
        put_u64(heap, arr98 - HEAP_BASE + 0, item0)
        put_u64(heap, arr98 - HEAP_BASE + 8, item1)
        put_u32(heap, item0 - HEAP_BASE + 0x24, 0x05)  # not 0x13
        put_u32(heap, item1 - HEAP_BASE + 0x24, 0x13)  # matches!
        put_u32(heap, item1 - HEAP_BASE + 0x20, 99)

        put_u64(heap, sim_data - HEAP_BASE + 0x200, act_m)
        put_i32(heap, sim_data - HEAP_BASE + 0x208, 1)
        put_u32(heap, act_m - HEAP_BASE + 0, 99)
        put_u64(heap, act_m - HEAP_BASE + 8, st_obj)

        put_u64(heap, st_obj - HEAP_BASE + 0x48, st_hdr)
        put_u64(heap, st_obj - HEAP_BASE + 0x28, st_tarr)
        put_u64(heap, st_obj - HEAP_BASE + 0x38, st_sarr)
        put_i32(heap, st_hdr - HEAP_BASE + 0x30, 5)
        put_f32(heap, st_hdr - HEAP_BASE + 0x38, 0.5)
        put_f32(heap, st_hdr - HEAP_BASE + 0x3c, 0.3)
        states = [0, 1, 2, 3, 2]
        timers = [0.1, 0.2, 0.45, 0.28, 0.1]
        for j in range(5):
            put_u8(heap, st_sarr - HEAP_BASE + j, states[j])
            put_f32(heap, st_tarr - HEAP_BASE + j * 4, timers[j])

        h.write_mem(HEAP_BASE, bytes(heap))

        def uc_tls(mu):
            h.uc_log.append(("tls", mu.reg_read(UC_ARM64_REG_X0) & 0xFFFF))
            mu.reg_write(UC_ARM64_REG_X0, mon_ptr)
        def c_tls(cpu):
            h.c_log.append(("tls", cpu.x[0] & 0xFFFF))
            cpu.x[0] = mon_ptr

        def make_log(tag, nregs, has_s0=False):
            def uh(mu):
                ur = [UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3]
                vals = [mu.reg_read(ur[i]) for i in range(nregs)]
                if has_s0:
                    vals.append(mu.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF)
                h.uc_log.append((tag, tuple(vals)))
            def ch(cpu):
                vals = [cpu.x[i] for i in range(nregs)]
                if has_s0:
                    vals.append(struct.unpack_from("<I", bytes(cpu.v[0].b), 0)[0])
                h.c_log.append((tag, tuple(vals)))
            return uh, ch

        handlers = {
            EXT_TLS_GET:     (uc_tls, c_tls),
            EXT_MON_BEGIN:   make_log("mon_b", 2),
            EXT_MON_END:     make_log("mon_e", 2),
            EXT_03126070:    make_log("03126070", 3, has_s0=True),
            STUB_VFN_SOLVER: make_log("solver", 4),
            STUB_VFN_CSET:   make_log("cset", 3),
        }
        dt = rng.uniform(0.01, 0.1)
        h.run_and_compare(
            ADDR_03124910,
            regs={0: op, 1: arg1, 2: sim_data, 3: case + 7},
            s0=dt,
            heap_check_len=0x2400,
            ext_intercept=[EXT_TLS_GET, EXT_MON_BEGIN, EXT_MON_END, EXT_03126070],
            handlers=handlers,
            globals_patch=globals_patch,
            label=f"0x03124910[{case}]",
        )
        n_cases += 1
    return n_cases


# ============================================================================
# 2. Tests for 0x02f5fa00 (PhiveCloth Per-Instance Update Loop)
# ============================================================================

def test_02f5fa00(h: DiffHarness) -> int:
    rng = random.Random(202502)
    n_cases = 0
    id_va = HEAP_BASE + 0x0040
    globals_patch = {0x042d17b0: struct.pack("<Q", id_va)}

    for case in range(18):
        h.reset_memory(globals_patch)
        heap = bytearray(0x2000)
        # Identity mat34 at id_va
        id_mat = [1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0]
        for k, v in enumerate(id_mat):
            put_f32(heap, 0x0040 + k * 4, float(v))

        self_va = HEAP_BASE + 0x0100
        x22_va  = HEAP_BASE + 0x0200
        arr_va  = HEAP_BASE + 0x0300
        x1_err  = HEAP_BASE + 0x0800
        x3_ref  = HEAP_BASE + 0x0900

        if case == 0:
            put_u64(heap, self_va - HEAP_BASE + 0x50, 0)
        elif case == 1:
            put_u64(heap, self_va - HEAP_BASE + 0x50, x22_va)
            put_u64(heap, x22_va - HEAP_BASE + 0x28, 0)
        else:
            put_u64(heap, self_va - HEAP_BASE + 0x50, x22_va)
            put_u64(heap, x22_va - HEAP_BASE + 0x28, HEAP_BASE + 0x0a00)
            put_u8(heap, self_va - HEAP_BASE + 0x4a, 2 if (case % 2 == 0) else 0)
            cnt = 0 if case == 2 else (1 + (case % 6))
            put_i32(heap, self_va - HEAP_BASE + 0x10, cnt)
            put_u64(heap, self_va - HEAP_BASE + 0x18, arr_va)
            flag_opts = [0x0001, 0x0008, 0x0000, 0x1000, 0x0401, 0x1001, 0x1402]
            for i in range(cnt):
                off = arr_va - HEAP_BASE + i * 0x48
                fl = flag_opts[(case + i) % len(flag_opts)]
                put_u32(heap, off + 0x18, fl)
                put_u32(heap, off + 0x20, 0 if ((case + i) % 5 == 0) else 1)

        h.write_mem(HEAP_BASE, bytes(heap))

        fail_idx = (case % 3) if case in (15, 16, 17) else -1

        def uc_614b0(mu):
            h.uc_log.append(("614b0", mu.reg_read(UC_ARM64_REG_X0), mu.reg_read(UC_ARM64_REG_X2)))
        def c_614b0(cpu):
            h.c_log.append(("614b0", cpu.x[0], cpu.x[2]))

        def uc_61700(mu):
            idx = mu.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF
            mat_va = mu.reg_read(UC_ARM64_REG_X2)
            mat_bytes = bytes(mu.mem_read(mat_va, 48))
            h.uc_log.append(("61700", mu.reg_read(UC_ARM64_REG_X0), idx,
                             mu.reg_read(UC_ARM64_REG_X3), mu.reg_read(UC_ARM64_REG_X4),
                             mu.reg_read(UC_ARM64_REG_X5) & 0xFFFFFFFF,
                             mu.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF, mat_bytes))
            mu.reg_write(UC_ARM64_REG_X0, 0 if idx == fail_idx else 1)
        def c_61700(cpu):
            idx = cpu.x[1] & 0xFFFFFFFF
            mat_va = cpu.x[2]
            mat_bytes = ctypes.string_at(ctypes.addressof(h.arena) + mat_va, 48)
            h.c_log.append(("61700", cpu.x[0], idx, cpu.x[3], cpu.x[4],
                            cpu.x[5] & 0xFFFFFFFF,
                            struct.unpack_from("<I", bytes(cpu.v[0].b), 0)[0], mat_bytes))
            cpu.x[0] = 0 if idx == fail_idx else 1

        def make_2arg(tag):
            def uh(mu):
                h.uc_log.append((tag, mu.reg_read(UC_ARM64_REG_X0), mu.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF))
            def ch(cpu):
                h.c_log.append((tag, cpu.x[0], cpu.x[1] & 0xFFFFFFFF))
            return uh, ch

        handlers = {
            EXT_02F614B0:  (uc_614b0, c_614b0),
            ADDR_02F61700: (uc_61700, c_61700),
            EXT_02F64320:  make_2arg("64320"),
            EXT_02F645E0:  make_2arg("645e0"),
        }
        h.run_and_compare(
            ADDR_02F5FA00,
            regs={0: self_va, 1: x1_err, 2: case & 3, 3: x3_ref},
            s0=rng.uniform(0.01, 0.05),
            heap_check_len=0x1000,
            check_x0=True,
            ext_intercept=[EXT_02F614B0, ADDR_02F61700, EXT_02F64320, EXT_02F645E0],
            handlers=handlers,
            globals_patch=globals_patch,
            label=f"0x02f5fa00[{case}]",
        )
        n_cases += 1
    return n_cases


# ============================================================================
# 3. Tests for 0x02f61700 (PhiveCloth Bone Transform Writeback & Skinning)
# ============================================================================

def test_02f61700(h: DiffHarness) -> int:
    rng = random.Random(202503)
    n_cases = 0
    g_zero_va = HEAP_BASE + 0x0020
    globals_patch = {
        0x042d06b0: struct.pack("<Q", g_zero_va),
        0x041a9980: struct.pack("<f", 10.0),  # sead unit scale for 0x02a01070
    }

    configs = [
        # (name, w5, blend, b1b_flags, b19_flags, b18_flags, self48_bit17, mode34, bf, ax_sel, inject_nan, x3_mode)
        ("basic_direct",       0, 1.0,  0x00, 0x00, 0x00, 0, 0, 1, 0, False, "none"),
        ("blend_zero_early",   0, 0.0,  0x00, 0x00, 0x00, 0, 0, 1, 0, False, "none"),
        ("w5_overrides_zero",  1, 0.0,  0x00, 0x00, 0x00, 0, 0, 1, 0, False, "none"),
        ("zero_vec_aim",       0, 0.5,  0x08, 0x08, 0x00, 0, 0, 1, 0, False, "zero_vec"),
        ("offset_x3_null",     0, 1.0,  0x10, 0x00, 0x00, 0, 0, 1, 0, False, "null"),
        ("offset_x3_valid",    0, 1.0,  0x10, 0x00, 0x00, 0, 0, 1, 0, False, "valid"),
        ("offset_x3_nop50",    0, 1.0,  0x10, 0x00, 0x00, 0, 0, 1, 0, False, "nop50"),
        ("world_matmul_fmla",  0, 1.0,  0x00, 0x00, 0x00, 1, 0, 1, 0, False, "none"),
        ("blend_0.35",         0, 0.35, 0x00, 0x00, 0x00, 0, 0, 1, 0, False, "none"),
        ("w5_rebase_fmla",     1, 0.5,  0x00, 0x00, 0x00, 1, 0, 1, 0, False, "none"),
        ("tilt_ax0",           0, 1.0,  0x08, 0x00, 0x00, 0, 0, 1, 0, False, "none"),
        ("tilt_ax1_blend",     0, 0.6,  0x08, 0x00, 0x00, 1, 0, 1, 1, False, "none"),
        ("debug_draw",         0, 1.0,  0x00, 0x00, 0x20, 0, 0, 1, 0, False, "none"),
        ("abort_bit5",         0, 1.0,  0x00, 0x20, 0x00, 0, 0, 1, 0, False, "none"),
        ("nan_err_null",       0, 1.0,  0x00, 0x00, 0x00, 0, 0, 1, 0, True,  "none"),
        ("nan_err_fmt",        0, 1.0,  0x00, 0x00, 0x00, 0, 0, 1, 0, True,  "err"),
    ]
    # Add all 6 aim orthonormalization modes x (cramer vs direct) x (bf bit2=0/4)
    for mode34 in range(6):
        configs.append((f"aim_cramer_m{mode34}_b0", 0, 1.0, 0x00, 0x08, 0x00, 0, mode34, 1, 0, False, "none"))
        configs.append((f"aim_cramer_m{mode34}_b4", 0, 0.7, 0x00, 0x08, 0x00, 1, mode34, 5, 0, False, "none"))
        configs.append((f"aim_direct_m{mode34}_b2", 0, 1.0, 0x00, 0x08, 0x00, 0, mode34, 3, 0, False, "none"))
        configs.append((f"aim_direct_m{mode34}_b6", 1, 1.0, 0x08, 0x08, 0x00, 0, mode34, 7, 1, False, "none"))

    # Add 12 randomized full-combination stress cases
    for r_i in range(12):
        configs.append((
            f"rand_{r_i}",
            rng.randint(0, 1),
            rng.choice([0.25, 0.5, 0.85, 1.0]),
            rng.choice([0x00, 0x08, 0x10, 0x18]),
            rng.choice([0x00, 0x08]),
            rng.choice([0x00, 0x20]),
            rng.randint(0, 1),
            rng.randint(0, 5),
            rng.choice([1, 3, 5, 7]),
            rng.randint(0, 1),
            False,
            rng.choice(["none", "null", "valid"]),
        ))

    for cname, w5, blend, b1b, b19, b18, bit17, mode34, bf, ax_sel, inj_nan, x3_mode in configs:
        h.reset_memory(globals_patch)
        heap = bytearray(0x6000)

        # g_zero_va: (0.25, -0.5, 0.75) or (0,0,0)
        put_f32(heap, 0x0020, 0.0)
        put_f32(heap, 0x0024, 0.0)
        put_f32(heap, 0x0028, 0.0)

        self_va  = HEAP_BASE + 0x0100
        x22_va   = HEAP_BASE + 0x0200
        x22_28   = HEAP_BASE + 0x0280
        arr38    = HEAP_BASE + 0x0300
        bone_h0  = HEAP_BASE + 0x0340
        bone_obj = HEAP_BASE + 0x0380
        bone_vt  = HEAP_BASE + 0x0400
        ent_arr  = HEAP_BASE + 0x0500
        root_va  = HEAP_BASE + 0x0600
        r18_va   = HEAP_BASE + 0x0680
        mesh_arr = HEAP_BASE + 0x0700
        mesh0    = HEAP_BASE + 0x0740
        bxf_arr  = HEAP_BASE + 0x0800
        lvl1_arr = HEAP_BASE + 0x0b00
        lvl2_arr = HEAP_BASE + 0x0c00
        bcfg_arr = HEAP_BASE + 0x0d00
        sent_arr = HEAP_BASE + 0x1200
        mat_in   = HEAP_BASE + 0x1400
        x3_va    = HEAP_BASE + 0x1500
        x4_err   = (HEAP_BASE + 0x1600) if x3_mode == "err" else 0
        err_vt   = HEAP_BASE + 0x1700
        out_log_buf = HEAP_BASE + 0x2000

        c_idx = 0
        put_u64(heap, self_va - HEAP_BASE + 0x50, x22_va)
        put_u32(heap, self_va - HEAP_BASE + 0x10, 1)
        put_u64(heap, self_va - HEAP_BASE + 0x18, ent_arr)
        put_u32(heap, self_va - HEAP_BASE + 0x48, (1 << 17) if bit17 else 0)

        # Entry[0]
        put_u64(heap, ent_arr - HEAP_BASE + 0x00, root_va)
        put_u8(heap,  ent_arr - HEAP_BASE + 0x18, b18)
        put_u8(heap,  ent_arr - HEAP_BASE + 0x19, b19)
        put_u8(heap,  ent_arr - HEAP_BASE + 0x1b, b1b)
        put_f32(heap, ent_arr - HEAP_BASE + 0x1c, blend)
        put_i32(heap, ent_arr - HEAP_BASE + 0x34, mode34)
        put_f32(heap, ent_arr - HEAP_BASE + 0x38, 1.5)   # gain
        put_f32(heap, ent_arr - HEAP_BASE + 0x3c, 25.0)  # max deg
        put_u32(heap, ent_arr - HEAP_BASE + 0x40, ax_sel)

        # x22
        put_u32(heap, x22_va - HEAP_BASE + 0x08, 1)
        put_u64(heap, x22_va - HEAP_BASE + 0x10, lvl1_arr)
        put_u32(heap, x22_va - HEAP_BASE + 0x18, 1)
        put_u64(heap, x22_va - HEAP_BASE + 0x20, sent_arr)
        put_u64(heap, x22_va - HEAP_BASE + 0x28, x22_28)

        # x22->0x28 -> arr38 -> bone_h0 -> bone_obj -> bone_vt
        put_u64(heap, x22_28 - HEAP_BASE + 0x38, arr38)
        put_u64(heap, arr38 - HEAP_BASE + 0, bone_h0)
        put_u64(heap, bone_h0 - HEAP_BASE, bone_obj)
        put_u64(heap, bone_obj - HEAP_BASE, bone_vt)
        put_u64(heap, bone_vt - HEAP_BASE + 0x68, STUB_VFN_SET_MAT)
        put_u64(heap, bone_vt - HEAP_BASE + 0x70, STUB_VFN_GET_MAT)

        # sent_arr[0] (0x38 bytes): valid invertible mat34 at +0..+0x2c, si0=0, si1=0 at +0x30/+0x34
        s_mat = make_rand_mat34(rng)
        for k in range(12):
            put_f32(heap, sent_arr - HEAP_BASE + k * 4, s_mat[k])
        put_i32(heap, sent_arr - HEAP_BASE + 0x30, 0)
        put_i32(heap, sent_arr - HEAP_BASE + 0x34, 0)

        # mat_in
        m_in = make_rand_mat34(rng)
        for k in range(12):
            put_f32(heap, mat_in - HEAP_BASE + k * 4, m_in[k])

        # x3_ref
        if x3_mode == "valid":
            put_u64(heap, x3_va - HEAP_BASE + 0x50, x22_va)
            x3_arg = x3_va
        elif x3_mode == "nop50":
            put_u64(heap, x3_va - HEAP_BASE + 0x50, 0)
            x3_arg = x3_va
        else:
            x3_arg = 0

        # root -> 1 mesh -> 3 bones (bone 0 active, bone 1 skipped via b0=-1, bone 2 active with parent=0)
        put_u64(heap, root_va - HEAP_BASE + 0x18, r18_va)
        put_u64(heap, r18_va - HEAP_BASE + 0x18, 0x03951235)
        put_u64(heap, root_va - HEAP_BASE + 0x30, mesh_arr)
        put_i32(heap, root_va - HEAP_BASE + 0x38, 1)
        put_u64(heap, mesh_arr - HEAP_BASE + 0, mesh0)
        put_u64(heap, mesh0 - HEAP_BASE + 0x18, bxf_arr)
        put_i32(heap, mesh0 - HEAP_BASE + 0x20, 3)

        put_u32(heap, lvl1_arr - HEAP_BASE + 0, 1)
        put_u64(heap, lvl1_arr - HEAP_BASE + 8, lvl2_arr)
        put_u32(heap, lvl2_arr - HEAP_BASE + 0, 3)
        put_u64(heap, lvl2_arr - HEAP_BASE + 8, bcfg_arr)

        for bi in range(3):
            # Bone transform (4x vec4 = 64B)
            m34 = make_rand_mat34(rng)
            boff = bxf_arr - HEAP_BASE + bi * 0x40
            # Columns c0, c1, c2, pos
            put_f32(heap, boff + 0x00, m34[0]); put_f32(heap, boff + 0x04, m34[4]); put_f32(heap, boff + 0x08, m34[8])
            put_f32(heap, boff + 0x10, m34[1]); put_f32(heap, boff + 0x14, m34[5]); put_f32(heap, boff + 0x18, m34[9])
            put_f32(heap, boff + 0x20, m34[2]); put_f32(heap, boff + 0x24, m34[6]); put_f32(heap, boff + 0x28, m34[10])
            put_f32(heap, boff + 0x30, m34[3]); put_f32(heap, boff + 0x34, m34[7]); put_f32(heap, boff + 0x38, m34[11])
            if x3_mode == "zero_vec" and bi == 2:
                # Zero-length col0 & same pos as parent (bone 0) -> tests len == 0 branches!
                put_f32(heap, boff + 0x00, 0.0); put_f32(heap, boff + 0x04, 0.0); put_f32(heap, boff + 0x08, 0.0)
                put_f32(heap, boff + 0x30, struct.unpack_from("<f", heap, bxf_arr - HEAP_BASE + 0x30)[0])
                put_f32(heap, boff + 0x34, struct.unpack_from("<f", heap, bxf_arr - HEAP_BASE + 0x34)[0])
                put_f32(heap, boff + 0x38, struct.unpack_from("<f", heap, bxf_arr - HEAP_BASE + 0x38)[0])
            if inj_nan and bi == 0:
                put_u32(heap, boff + 0x28, 0x7fc00001)  # NaN in col2.z

            # bone_cfg (0xa8 bytes)
            coff = bcfg_arr - HEAP_BASE + bi * 0xa8
            put_f32(heap, coff + 0x30, rng.uniform(0.8, 1.3))
            put_f32(heap, coff + 0x34, rng.uniform(0.8, 1.3))
            put_f32(heap, coff + 0x38, rng.uniform(0.8, 1.3))
            put_i16(heap, coff + 0x70, -1 if bi == 1 else 0)
            put_i16(heap, coff + 0x72, bi + 2)
            put_i32(heap, coff + 0x78, 0 if bi == 2 else -1)
            put_u32(heap, coff + 0x84, bf)
            # Normalized quat at +0x88
            qx, qy, qz, qw = [rng.uniform(-1, 1) for _ in range(4)]
            qn = math.sqrt(qx*qx + qy*qy + qz*qz + qw*qw)
            put_f32(heap, coff + 0x88, qx/qn); put_f32(heap, coff + 0x8c, qy/qn)
            put_f32(heap, coff + 0x90, qz/qn); put_f32(heap, coff + 0x94, qw/qn)
            # prev pos at +0x98 (test both 0,0,0 and non-zero!)
            if bi == 2:
                put_f32(heap, coff + 0x98, rng.uniform(-2, 2))
                put_f32(heap, coff + 0x9c, rng.uniform(-2, 2))
                put_f32(heap, coff + 0xa0, rng.uniform(-2, 2))
            put_f32(heap, coff + 0xa4, rng.uniform(-5, 5))

        put_u64(heap, err_vt - HEAP_BASE + 0x18, STUB_VFN_ERR_DTOR)
        h.write_mem(HEAP_BASE, bytes(heap))

        # Deterministic matrices returned by STUB_VFN_GET_MAT depending on bone index w2
        get_mats = {i: make_rand_mat34(rng) for i in range(10)}

        def uc_get_mat(mu):
            obj = mu.reg_read(UC_ARM64_REG_X0)
            dst = mu.reg_read(UC_ARM64_REG_X1)
            bidx = mu.reg_read(UC_ARM64_REG_X2) & 0xFFFFFFFF
            mat = get_mats[bidx % 10]
            mu.mem_write(dst, struct.pack("<12f", *mat))
            h.uc_log.append(("get_mat", obj, bidx))
        def c_get_mat(cpu):
            obj = cpu.x[0]
            dst = cpu.x[1]
            bidx = cpu.x[2] & 0xFFFFFFFF
            mat = get_mats[bidx % 10]
            data = struct.pack("<12f", *mat)
            ctypes.memmove(ctypes.addressof(h.arena) + dst, data, 48)
            h.c_log.append(("get_mat", obj, bidx))

        def uc_set_mat(mu):
            obj = mu.reg_read(UC_ARM64_REG_X0)
            src = mu.reg_read(UC_ARM64_REG_X1)
            bidx = mu.reg_read(UC_ARM64_REG_X2) & 0xFFFFFFFF
            mb = bytes(mu.mem_read(src, 48))
            h.uc_log.append(("set_mat", obj, bidx, mb))
        def c_set_mat(cpu):
            obj = cpu.x[0]
            src = cpu.x[1]
            bidx = cpu.x[2] & 0xFFFFFFFF
            mb = ctypes.string_at(ctypes.addressof(h.arena) + src, 48)
            h.c_log.append(("set_mat", obj, bidx, mb))

        def uc_64280(mu):
            sret = mu.reg_read(UC_ARM64_REG_X8)
            mu.mem_write(sret, struct.pack("<QQ", err_vt, 0x0395aaaa))
            h.uc_log.append(("64280", mu.reg_read(UC_ARM64_REG_X0), mu.reg_read(UC_ARM64_REG_X3) & 0xFFFFFFFF))
        def c_64280(cpu):
            sret = cpu.x[8]
            data = struct.pack("<QQ", err_vt, 0x0395aaaa)
            ctypes.memmove(ctypes.addressof(h.arena) + sret, data, 16)
            h.c_log.append(("64280", cpu.x[0], cpu.x[3] & 0xFFFFFFFF))

        def uc_err_dtor(mu):
            h.uc_log.append(("err_dtor",))
        def c_err_dtor(cpu):
            h.c_log.append(("err_dtor",))

        def uc_990820(mu):
            h.uc_log.append(("990820", mu.reg_read(UC_ARM64_REG_X0), mu.reg_read(UC_ARM64_REG_X1),
                             mu.reg_read(UC_ARM64_REG_X2), mu.reg_read(UC_ARM64_REG_X3) & 0xFFFFFFFF,
                             mu.reg_read(UC_ARM64_REG_X4)))
        def c_990820(cpu):
            h.c_log.append(("990820", cpu.x[0], cpu.x[1], cpu.x[2], cpu.x[3] & 0xFFFFFFFF, cpu.x[4]))

        def uc_b2c160(mu):
            src = mu.reg_read(UC_ARM64_REG_X1)
            h.uc_log.append(("b2c160", mu.reg_read(UC_ARM64_REG_X0), bytes(mu.mem_read(src, 48))))
        def c_b2c160(cpu):
            src = cpu.x[1]
            h.c_log.append(("b2c160", cpu.x[0], ctypes.string_at(ctypes.addressof(h.arena) + src, 48)))

        handlers = {
            STUB_VFN_GET_MAT:  (uc_get_mat, c_get_mat),
            STUB_VFN_SET_MAT:  (uc_set_mat, c_set_mat),
            STUB_VFN_ERR_DTOR: (uc_err_dtor, c_err_dtor),
            EXT_02F64280:      (uc_64280, c_64280),
            EXT_02990820:      (uc_990820, c_990820),
            EXT_02B2C160:      (uc_b2c160, c_b2c160),
        }
        dt = rng.uniform(0.015, 0.035)
        h.run_and_compare(
            ADDR_02F61700,
            regs={0: self_va, 1: c_idx, 2: mat_in, 3: x3_arg, 4: x4_err, 5: w5},
            s0=dt,
            heap_check_len=0x1800,
            check_x0=True,
            ext_intercept=[EXT_02F64280, EXT_02990820, EXT_02B2C160],
            handlers=handlers,
            globals_patch=globals_patch,
            label=f"0x02f61700[{cname}]",
        )
        n_cases += 1
    return n_cases


# ============================================================================
# 4. Tests for 0x02f49e80 (Phive Skeleton Bone Driver Cache Update)
# ============================================================================

def test_02f49e80(h: DiffHarness) -> int:
    rng = random.Random(202504)
    n_cases = 0

    for case in range(24):
        h.reset_memory()
        heap = bytearray(0x2000)

        self_va = HEAP_BASE + 0x0100
        skel_va = HEAP_BASE + 0x0200
        obj10   = HEAP_BASE + 0x0300
        arr270  = HEAP_BASE + 0x0600
        map_arr = HEAP_BASE + 0x0a00
        out_arr = HEAP_BASE + 0x0b00
        flg_arr = HEAP_BASE + 0x0c00
        xf_buf0 = HEAP_BASE + 0x0d00
        xf_buf1 = HEAP_BASE + 0x0d40

        put_u64(heap, self_va - HEAP_BASE + 0x08, skel_va)
        put_u64(heap, self_va - HEAP_BASE + 0x10, obj10)
        put_u32(heap, self_va - HEAP_BASE + 0x20, 4)
        put_u64(heap, self_va - HEAP_BASE + 0x28, map_arr)
        put_u32(heap, self_va - HEAP_BASE + 0x40, 3)
        put_u64(heap, self_va - HEAP_BASE + 0x48, out_arr)
        put_u32(heap, self_va - HEAP_BASE + 0x50, 3)
        put_u64(heap, self_va - HEAP_BASE + 0x58, flg_arr)

        put_u32(heap, obj10 - HEAP_BASE + 0x268, 3)
        put_u64(heap, obj10 - HEAP_BASE + 0x270, arr270)

        idx = case % 4  # idx=3 tests bounds clamping!
        clamped_idx = idx if idx < 3 else 0
        eoff = arr270 - HEAP_BASE + clamped_idx * 0x130

        b_slot = 0
        put_i32(heap, eoff + 0x48, b_slot)
        ref_slots = [-2, -1, 1, 2, 1, -2, -1, 1]
        ref_slot = ref_slots[case % len(ref_slots)]
        put_i32(heap, eoff + 0x108, ref_slot)

        # Offset quat at +0x110
        for k in range(4):
            put_f32(heap, eoff + 0x110 + k * 4, rng.uniform(-1.0, 1.0))

        # map entries
        put_i16(heap, map_arr - HEAP_BASE + 0, -1 if case == 0 else 0)
        put_i16(heap, map_arr - HEAP_BASE + 2, -1 if case == 1 else 5)
        put_i16(heap, map_arr - HEAP_BASE + 4, -1 if case == 2 else 0)
        put_i16(heap, map_arr - HEAP_BASE + 6, -1 if case == 3 else 8)
        put_i16(heap, map_arr - HEAP_BASE + 8, 0)
        put_i16(heap, map_arr - HEAP_BASE + 10, 9)

        # Bone quats in xf_buf0 (bone 5) and xf_buf1 (ref bone 8/9)
        for k in range(4):
            put_f32(heap, xf_buf0 - HEAP_BASE + k * 4, rng.uniform(-1.0, 1.0))
        if case == 10:
            # Test norm2 <= eps (tiny quat)
            for k in range(4):
                put_f32(heap, xf_buf1 - HEAP_BASE + k * 4, 1e-5)
        else:
            for k in range(4):
                put_f32(heap, xf_buf1 - HEAP_BASE + k * 4, rng.uniform(-1.0, 1.0))

        h.write_mem(HEAP_BASE, bytes(heap))

        def make_xf_stub(tag):
            def uh(mu):
                b = mu.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF
                h.uc_log.append((tag, mu.reg_read(UC_ARM64_REG_X0), b))
                mu.reg_write(UC_ARM64_REG_X0, xf_buf0 if b == 5 else xf_buf1)
            def ch(cpu):
                b = cpu.x[1] & 0xFFFFFFFF
                h.c_log.append((tag, cpu.x[0], b))
                cpu.x[0] = xf_buf0 if b == 5 else xf_buf1
            return uh, ch

        def uc_a330(mu):
            mat_va = mu.reg_read(UC_ARM64_REG_X1)
            mb = bytes(mu.mem_read(mat_va, 48))
            h.uc_log.append(("a330", mu.reg_read(UC_ARM64_REG_X0), mb,
                             mu.reg_read(UC_ARM64_REG_X2), mu.reg_read(UC_ARM64_REG_X3), mu.reg_read(UC_ARM64_REG_X4)))
        def c_a330(cpu):
            mat_va = cpu.x[1]
            mb = ctypes.string_at(ctypes.addressof(h.arena) + mat_va, 48)
            h.c_log.append(("a330", cpu.x[0], mb, cpu.x[2], cpu.x[3], cpu.x[4]))

        handlers = {
            EXT_02F577F0: make_xf_stub("577f0"),
            EXT_02F57AC0: make_xf_stub("57ac0"),
            EXT_02F4A330: (uc_a330, c_a330),
        }
        h.run_and_compare(
            ADDR_02F49E80,
            regs={0: self_va, 1: idx},
            heap_check_len=0x1000,
            ext_intercept=[EXT_02F577F0, EXT_02F57AC0, EXT_02F4A330],
            handlers=handlers,
            label=f"0x02f49e80[{case}]",
        )
        n_cases += 1
    return n_cases


# ============================================================================
# 5. Tests for 0x02f69ee0 (Phive Cloth Wind Force Applicator + inlined 0x02f6ac50)
# ============================================================================

def test_02f69ee0(h: DiffHarness) -> int:
    rng = random.Random(202505)
    n_cases = 0
    id_va = HEAP_BASE + 0x0040
    g0_va = HEAP_BASE + 0x0080
    globals_patch = {
        0x042d17b0: struct.pack("<Q", id_va),
        0x042d06b0: struct.pack("<Q", g0_va),
        0x041a9980: struct.pack("<f", 10.0),
    }

    for case in range(28):
        h.reset_memory(globals_patch)
        heap = bytearray(0x4000)

        m_id = make_rand_mat34(rng)
        for k in range(12):
            put_f32(heap, 0x0040 + k * 4, m_id[k])
        put_f32(heap, 0x0080, rng.uniform(-3, 3))
        put_f32(heap, 0x0084, rng.uniform(-3, 3))
        put_f32(heap, 0x0088, rng.uniform(-3, 3))

        self_va  = HEAP_BASE + 0x0100
        sim_data = HEAP_BASE + 0x0200
        sd18     = HEAP_BASE + 0x0300
        cfg_va   = HEAP_BASE + 0x0500
        s50_va   = HEAP_BASE + 0x0800
        s50_50   = HEAP_BASE + 0x0880
        s50_28   = HEAP_BASE + 0x0900
        arr38    = HEAP_BASE + 0x0940
        h0       = HEAP_BASE + 0x0960
        vobj     = HEAP_BASE + 0x0980
        vobj_vt  = HEAP_BASE + 0x09c0
        pos_arr  = HEAP_BASE + 0x1000
        prv_arr  = HEAP_BASE + 0x1400
        frc_arr  = HEAP_BASE + 0x1800
        pda_arr  = HEAP_BASE + 0x1c00

        put_u8(heap,  self_va - HEAP_BASE + 0x10, 0 if case == 0 else 1)
        put_u8(heap,  self_va - HEAP_BASE + 0x11, 1 if case == 18 else 0)
        put_f32(heap, self_va - HEAP_BASE + 0x34, 0.0 if case == 3 else rng.uniform(-5, 5))
        put_f32(heap, self_va - HEAP_BASE + 0x38, 0.0 if case == 3 else rng.uniform(-5, 5))
        put_f32(heap, self_va - HEAP_BASE + 0x3c, 0.0 if case == 3 else rng.uniform(-5, 5))
        put_f32(heap, self_va - HEAP_BASE + 0x40, rng.uniform(0.5, 10.0))
        exact_phases = {24: -2.0, 25: -2.3, 26: -0.5, 27: 0.0}
        put_f32(heap, self_va - HEAP_BASE + 0x60, exact_phases.get(case, rng.uniform(-4.0, 4.0)))

        # Test self->0x50 NULL, non-NULL with NULL inner, and valid vcall!
        if case % 3 == 0:
            put_u64(heap, self_va - HEAP_BASE + 0x50, 0)
        elif case % 3 == 1:
            put_u64(heap, self_va - HEAP_BASE + 0x50, s50_va)
            put_u64(heap, s50_va - HEAP_BASE + 0x50, 0)
        else:
            put_u64(heap, self_va - HEAP_BASE + 0x50, s50_va)
            put_u64(heap, s50_va - HEAP_BASE + 0x50, s50_50)
            put_u64(heap, s50_50 - HEAP_BASE + 0x28, s50_28)
            put_u64(heap, s50_28 - HEAP_BASE + 0x38, arr38)
            put_u64(heap, arr38 - HEAP_BASE, h0)
            put_u64(heap, h0 - HEAP_BASE, vobj)
            put_u64(heap, vobj - HEAP_BASE, vobj_vt)
            put_u64(heap, vobj_vt - HEAP_BASE + 0x70, STUB_VFN_GET_MAT)

        put_u64(heap, self_va - HEAP_BASE + 0x58, 0 if case == 2 else cfg_va)

        put_f32(heap, cfg_va - HEAP_BASE + 0xc0, rng.uniform(0.1, 3.0))
        put_f32(heap, cfg_va - HEAP_BASE + 0x100, rng.uniform(0.1, 1.0))
        put_f32(heap, cfg_va - HEAP_BASE + 0x120, rng.uniform(1.0, 3.0))
        put_f32(heap, cfg_va - HEAP_BASE + 0x140, rng.uniform(-2, 2))
        put_f32(heap, cfg_va - HEAP_BASE + 0x144, rng.uniform(-2, 2))
        put_f32(heap, cfg_va - HEAP_BASE + 0x148, rng.uniform(-2, 2))
        put_f32(heap, cfg_va - HEAP_BASE + 0x1f8, 0.0 if case == 5 else rng.uniform(0.2, 5.0))
        put_f32(heap, cfg_va - HEAP_BASE + 0x218, rng.uniform(0.1, 2.0))
        dbg_byte = 0
        if case == 19: dbg_byte = 0x20  # w6=1 debug draw inside particle loop
        if case == 20: dbg_byte = 0x40  # debug grid visualization loop
        put_u8(heap, cfg_va - HEAP_BASE + 0x222, dbg_byte)

        put_u64(heap, sim_data - HEAP_BASE + 0x18, sd18)
        put_u64(heap, sim_data - HEAP_BASE + 0x20, pos_arr)
        put_u64(heap, sim_data - HEAP_BASE + 0x30, prv_arr)
        cnt = 0 if case == 4 else (1 + (case % 10))
        put_i32(heap, sim_data - HEAP_BASE + 0x28, cnt)
        put_f32(heap, sd18 - HEAP_BASE + 0x108, 0.0 if case == 1 else rng.uniform(0.5, 4.0))
        put_u64(heap, sd18 - HEAP_BASE + 0x40, pda_arr)

        for i in range(cnt):
            for k in range(4):
                put_f32(heap, pos_arr - HEAP_BASE + i * 16 + k * 4, rng.uniform(-10, 10))
                put_f32(heap, prv_arr - HEAP_BASE + i * 16 + k * 4, rng.uniform(-10, 10))
                put_f32(heap, frc_arr - HEAP_BASE + i * 16 + k * 4, rng.uniform(-5, 5))
            w = 0.0 if (i == 2) else rng.uniform(0.1, 2.0)
            put_f32(heap, pda_arr - HEAP_BASE + i * 16, w)

        h.write_mem(HEAP_BASE, bytes(heap))

        v50 = [rng.uniform(-2, 2) for _ in range(4)]
        v50_bytes = struct.pack("<4f", *v50)
        v50_int = int.from_bytes(v50_bytes, "little")
        ret_mat = make_rand_mat34(rng)

        def uc_a410(mu):
            h.uc_log.append(("a410", mu.reg_read(UC_ARM64_REG_X0)))
            mu.reg_write(UC_ARM64_REG_Q0, v50_int)
        def c_a410(cpu):
            h.c_log.append(("a410", cpu.x[0]))
            for bi in range(16):
                cpu.v[0].b[bi] = v50_bytes[bi]

        def uc_get_mat(mu):
            dst = mu.reg_read(UC_ARM64_REG_X1)
            mu.mem_write(dst, struct.pack("<12f", *ret_mat))
            h.uc_log.append(("get_mat", mu.reg_read(UC_ARM64_REG_X0)))
        def c_get_mat(cpu):
            dst = cpu.x[1]
            data = struct.pack("<12f", *ret_mat)
            ctypes.memmove(ctypes.addressof(h.arena) + dst, data, 48)
            h.c_log.append(("get_mat", cpu.x[0]))

        def uc_0b50(mu):
            h.uc_log.append(("0b50", mu.reg_read(UC_ARM64_REG_X0), bytes(mu.mem_read(mu.reg_read(UC_ARM64_REG_X1), 12))))
        def c_0b50(cpu):
            h.c_log.append(("0b50", cpu.x[0], ctypes.string_at(ctypes.addressof(h.arena) + cpu.x[1], 12)))

        handlers = {
            EXT_02F6A410:     (uc_a410, c_a410),
            STUB_VFN_GET_MAT: (uc_get_mat, c_get_mat),
            EXT_02F60B50:     (uc_0b50, c_0b50),
        }
        dt = 0.0 if case == 6 else rng.uniform(0.01, 0.05)
        h.run_and_compare(
            ADDR_02F69EE0,
            regs={0: self_va, 1: sim_data, 2: frc_arr},
            s0=dt,
            heap_check_len=0x2400,
            ext_intercept=[EXT_02F6A410, EXT_02F60B50],
            handlers=handlers,
            globals_patch=globals_patch,
            label=f"0x02f69ee0[{case}]",
        )
        n_cases += 1
    return n_cases


# ============================================================================
# 6. Tests for 0x031877e0 (Havok Cloth Verlet Particle Integrator)
# ============================================================================

def test_031877e0(h: DiffHarness) -> int:
    rng = random.Random(202506)
    n_cases = 0
    mon_key_va = HEAP_BASE + 0x0010
    alc_key_va = HEAP_BASE + 0x0018
    alc_def_va = HEAP_BASE + 0x0020
    globals_patch = {
        0x0432a848: struct.pack("<Q", mon_key_va),
        0x043276f8: struct.pack("<Q", alc_key_va),
        0x04329f00: struct.pack("<Q", alc_def_va),
    }

    counts = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 13, 16, 4, 7, 5, 11, 0, 8]
    for case, cnt in enumerate(counts):
        h.reset_memory(globals_patch)
        heap = bytearray(0x6000)

        put_u16(heap, 0x0010, 0x0011)  # monitor TLS key
        put_u16(heap, 0x0018, 0x0022)  # temp-alloc TLS key

        alloc_va = HEAP_BASE + 0x0100
        put_u64(heap, 0x0020, alloc_va)  # default alloc fallback

        op_va    = HEAP_BASE + 0x0200
        sim_data = HEAP_BASE + 0x0300
        sd18     = HEAP_BASE + 0x0600
        grav_ext = HEAP_BASE + 0x0700
        act_arr  = HEAP_BASE + 0x0800
        act0     = HEAP_BASE + 0x0840
        act1     = HEAP_BASE + 0x0880
        act_vt   = HEAP_BASE + 0x08c0
        pos_arr  = HEAP_BASE + 0x1000
        prv_arr  = HEAP_BASE + 0x1400
        pda_arr  = HEAP_BASE + 0x1800
        bump_buf = HEAP_BASE + 0x2000
        slow_buf = HEAP_BASE + 0x3000

        use_mon   = (case % 5 == 0)
        mon_ptr   = (HEAP_BASE + 0x0080) if use_mon else 0
        tls_alloc = 0 if (case % 3 == 0) else alloc_va
        force_slow_alloc = (case in (12, 13))
        force_slow_free  = (case == 14)

        # Temp allocator struct at alloc_va
        put_u64(heap, alloc_va - HEAP_BASE + 0x10, 0x100 if force_slow_alloc else 0x1000)
        put_u64(heap, alloc_va - HEAP_BASE + 0x18, bump_buf)
        put_u64(heap, alloc_va - HEAP_BASE + 0x20, bump_buf if force_slow_alloc else (bump_buf + 0x1000))
        put_u64(heap, alloc_va - HEAP_BASE + 0x28, bump_buf if force_slow_free else (bump_buf - 0x80))

        # Pre-fill bump_buf & slow_buf with non-zero garbage to verify memset(0) works!
        for off in range(0x2000, 0x3800, 4):
            put_u32(heap, off, 0xdeadbeef)

        put_u64(heap, sim_data - HEAP_BASE + 0x18, sd18)
        put_u64(heap, sim_data - HEAP_BASE + 0x20, pos_arr)
        put_i32(heap, sim_data - HEAP_BASE + 0x28, cnt)
        put_u64(heap, sim_data - HEAP_BASE + 0x30, prv_arr)
        put_f32(heap, sim_data - HEAP_BASE + 0x54, rng.uniform(0.85, 0.99))
        put_u64(heap, sim_data - HEAP_BASE + 0x240, grav_ext if (case % 2 == 0) else 0)

        for k in range(4):
            put_f32(heap, grav_ext - HEAP_BASE + k * 4, rng.uniform(-10, 10))
            put_f32(heap, sd18 - HEAP_BASE + 0x20 + k * 4, rng.uniform(-10, 10))
        put_u64(heap, sd18 - HEAP_BASE + 0x40, pda_arr)

        # Actions (0, 1, or 3 with a NULL slot)
        act_cnt = 0 if (case % 4 == 0) else (3 if (case % 4 == 1) else 1)
        put_u64(heap, sim_data - HEAP_BASE + 0xe8, act_arr)
        put_i32(heap, sim_data - HEAP_BASE + 0xf0, act_cnt)
        put_u64(heap, act_arr - HEAP_BASE + 0x00, act0)
        put_u64(heap, act_arr - HEAP_BASE + 0x08, 0)
        put_u64(heap, act_arr - HEAP_BASE + 0x10, act1)
        put_u64(heap, act0 - HEAP_BASE, act_vt)
        put_u64(heap, act1 - HEAP_BASE, act_vt)
        put_u64(heap, act_vt - HEAP_BASE + 0x20, STUB_VFN_ACTION)

        for i in range(cnt):
            for k in range(4):
                put_f32(heap, pos_arr - HEAP_BASE + i * 16 + k * 4, rng.uniform(-20, 20))
                put_f32(heap, prv_arr - HEAP_BASE + i * 16 + k * 4, rng.uniform(-20, 20))
            put_f32(heap, pda_arr - HEAP_BASE + i * 16 + 0, rng.uniform(0.0, 2.0))  # g_scale
            put_f32(heap, pda_arr - HEAP_BASE + i * 16 + 4, rng.uniform(0.0, 3.0))  # inv_mass

        h.write_mem(HEAP_BASE, bytes(heap))

        # Action callback adds deterministic forces to fbuf
        act_forces = [rng.uniform(-5, 5) for _ in range(max(cnt, 1) * 4)]

        def uc_tls(mu):
            key = mu.reg_read(UC_ARM64_REG_X0) & 0xFFFF
            h.uc_log.append(("tls", key))
            mu.reg_write(UC_ARM64_REG_X0, mon_ptr if key == 0x0011 else tls_alloc)
        def c_tls(cpu):
            key = cpu.x[0] & 0xFFFF
            h.c_log.append(("tls", key))
            cpu.x[0] = mon_ptr if key == 0x0011 else tls_alloc

        def uc_act(mu):
            act = mu.reg_read(UC_ARM64_REG_X0)
            fb  = mu.reg_read(UC_ARM64_REG_X2)
            s0b = mu.reg_read(UC_ARM64_REG_Q0) & 0xFFFFFFFF
            h.uc_log.append(("act", act, mu.reg_read(UC_ARM64_REG_X1), fb, s0b))
            if cnt > 0 and fb != 0:
                cur = list(struct.unpack(f"<{cnt*4}f", bytes(mu.mem_read(fb, cnt * 16))))
                nxt = [cur[i] + act_forces[i] for i in range(cnt * 4)]
                mu.mem_write(fb, struct.pack(f"<{cnt*4}f", *nxt))
        def c_act(cpu):
            act = cpu.x[0]
            fb  = cpu.x[2]
            s0b = struct.unpack_from("<I", bytes(cpu.v[0].b), 0)[0]
            h.c_log.append(("act", act, cpu.x[1], fb, s0b))
            if cnt > 0 and fb != 0:
                base = ctypes.addressof(h.arena)
                cur = list(struct.unpack(f"<{cnt*4}f", ctypes.string_at(base + fb, cnt * 16)))
                nxt = [cur[i] + act_forces[i] for i in range(cnt * 4)]
                data = struct.pack(f"<{cnt*4}f", *nxt)
                ctypes.memmove(base + fb, data, len(data))

        def uc_slow_alloc(mu):
            h.uc_log.append(("alloc", mu.reg_read(UC_ARM64_REG_X0), mu.reg_read(UC_ARM64_REG_X1)))
            mu.reg_write(UC_ARM64_REG_X0, slow_buf)
        def c_slow_alloc(cpu):
            h.c_log.append(("alloc", cpu.x[0], cpu.x[1]))
            cpu.x[0] = slow_buf

        def uc_slow_free(mu):
            h.uc_log.append(("free", mu.reg_read(UC_ARM64_REG_X0), mu.reg_read(UC_ARM64_REG_X1), mu.reg_read(UC_ARM64_REG_X2)))
        def c_slow_free(cpu):
            h.c_log.append(("free", cpu.x[0], cpu.x[1], cpu.x[2]))

        def make_mon(tag):
            def uh(mu):
                h.uc_log.append((tag, mu.reg_read(UC_ARM64_REG_X0), mu.reg_read(UC_ARM64_REG_X1)))
            def ch(cpu):
                h.c_log.append((tag, cpu.x[0], cpu.x[1]))
            return uh, ch

        handlers = {
            EXT_TLS_GET:     (uc_tls, c_tls),
            EXT_MON_BEGIN:   make_mon("mon_b"),
            EXT_MON_END:     make_mon("mon_e"),
            STUB_VFN_ACTION: (uc_act, c_act),
            EXT_02F84270:    (uc_slow_alloc, c_slow_alloc),
            EXT_02F846E0:    (uc_slow_free, c_slow_free),
        }
        dt = rng.uniform(0.008, 0.033)
        h.run_and_compare(
            ADDR_031877E0,
            regs={0: op_va, 1: sim_data},
            s0=dt,
            heap_check_len=0x3800,
            ext_intercept=[EXT_TLS_GET, EXT_MON_BEGIN, EXT_MON_END, EXT_02F84270, EXT_02F846E0],
            handlers=handlers,
            globals_patch=globals_patch,
            label=f"0x031877e0[case={case},cnt={cnt}]",
        )
        n_cases += 1
    return n_cases


def main():
    nso_path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert nso_path.exists(), f"Missing main NSO at {nso_path}"

    tmp, lib = build_c_lib()
    try:
        h = DiffHarness(nso_path, lib)
        suites = [
            ("0x03124910 (hcl_solve_constraints)",    test_03124910),
            ("0x02f5fa00 (phive_cloth_update_loop)",  test_02f5fa00),
            ("0x02f61700 (phive_cloth_bone_writeback)", test_02f61700),
            ("0x02f49e80 (phive_bone_driver_cache)",  test_02f49e80),
            ("0x02f69ee0 (phive_cloth_wind_force)",   test_02f69ee0),
            ("0x031877e0 (hcl_verlet_integrate)",     test_031877e0),
        ]
        total = 0
        for name, fn in suites:
            n = fn(h)
            total += n
            print(f"  PASS {name:42s}: {n:3d}/{n:3d} cases (0 ULP, 0 RAM diffs)")
        print(f"\nALL {total}/{total} Unicorn ARM64 vs C differential tests PASSED (0 ULP, 0 RAM diffs)!")
    finally:
        tmp.cleanup()


if __name__ == "__main__":
    main()
