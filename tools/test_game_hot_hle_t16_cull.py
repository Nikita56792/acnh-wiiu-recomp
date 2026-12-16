#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t16_cull.c:
    1. 0x01045300: ModelComponent::setVisibilityMask (COLD 183L)
    2. 0x02ab8640: gsys::Model::submitDraw           (HOT 28L)
    3. 0x017a0f10: SysWorldAoSphere                  (COLD 58L)
    4. 0x010455a0: ModelComponent::calcCull          (COLD 131L)
    5. 0x01619530: Pure no-op leaf                   (COLD 17L)
    6. 0x02650550: Single-insn ret leaf              (COLD 8L)
    7. 0x01050110: Pointer offset +0x24 leaf         (COLD 8L)
    8. 0x01186a30: (*(u32*)x0 == 5) ? 1 : 0 leaf     (COLD 8L)
    9. 0x0102e380: BodyComponent::calcPhase2         (COLD 51L)

Unicorn executes the REAL unstubbed ARM64 instructions from ACNH v1.0.0 `main` NSO
for all 9 target functions AND their internal callees 0x0175e230 and 0x02b2ae80!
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
    UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
    UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
    UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
    UC_ARM64_REG_SP, UC_ARM64_REG_V0, UC_ARM64_REG_CPACR_EL1,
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

# Virtual-call & external-callee stub VAs
STUB_VTBL_B8    = STUB_BASE + 0x000  # ModelUnit::getShapeNum [*(x23)+0xb8]
STUB_VTBL_218   = STUB_BASE + 0x010  # ModelUnit::getViewNum  [*(x23)+0x218]
STUB_VTBL_F0    = STUB_BASE + 0x020  # WorldAoMap::getScalePtr [*(sub)+0xf0]
STUB_VTBL_F8    = STUB_BASE + 0x030  # ModelComponent::isEnabled [*(mc)+0xf8]
STUB_VTBL_1C8   = STUB_BASE + 0x040  # ModelComponent::calcCullingAndVisibility [*(mc)+0x1c8]

ADDR_01761420   = 0x01761420         # External HLE in t3.c (stubbed to verify exact args)
ADDR_02AB81E0   = 0x02ab81e0         # External Model::calcCenter (stubbed)
ADDR_SQRTF_PLT  = 0x0320e570         # sqrtf PLT (only hit on NaN!)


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
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"
#include "game_hot_hle_t16_cull.h"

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
"""


def build_c_lib():
    tmp = tempfile.TemporaryDirectory(prefix="t16_cull_test_")
    harness_c = Path(tmp.name) / "harness.c"
    harness_c.write_text(HARNESS_C)
    so_path = Path(tmp.name) / "libt16cull.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-Wall", "-Wextra",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(harness_c),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t16_cull.c"),
        "-lm",
        "-o", str(so_path),
    ]
    subprocess.run(cmd, check=True)
    lib = ctypes.CDLL(str(so_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    for fn_name in (
        "hle_game_010455a0",
        "hle_game_01045300",
        "hle_game_02ab8640",
        "hle_game_017a0f10",
        "hle_game_01619530",
        "hle_game_02650550",
        "hle_game_01050110",
        "hle_game_01186a30",
        "hle_game_0102e380",
    ):
        fn = getattr(lib, fn_name)
        fn.argtypes = [ctypes.POINTER(Cpu)]
        fn.restype = None
    return tmp, lib


def load_main_image():
    path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    nso = Nso(path)
    img = bytearray(nso.image)
    for off, rtype, sym, addend in nso.relocs:
        if rtype == R_AARCH64_RELATIVE and 0 <= off <= len(img) - 8:
            struct.pack_into("<Q", img, off, (MAIN_BASE + addend) & 0xFFFFFFFFFFFFFFFF)
    return bytes(img)


class DualRunner:
    """Runs identical initial guest state on real ARM64 Unicorn and our C HLE."""

    def __init__(self, main_img: bytes, lib):
        self.main_img = main_img
        self.lib = lib

        self.c_arena = (ctypes.c_uint8 * ARENA_SIZE)()
        self.c_arena_ptr = ctypes.addressof(self.c_arena)
        ctypes.memmove(self.c_arena_ptr + MAIN_BASE, main_img, len(main_img))

        self.uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.uc.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
        self.uc.mem_write(RET_LR, ARM64_RET_INSN)
        for s in (STUB_VTBL_B8, STUB_VTBL_218, STUB_VTBL_F0, STUB_VTBL_F8, STUB_VTBL_1C8):
            self.uc.mem_write(s, ARM64_RET_INSN)

        main_map_sz = (len(main_img) + 0xFFF) & ~0xFFF
        self.uc.mem_map(MAIN_BASE, main_map_sz, UC_PROT_ALL)
        self.uc.mem_write(MAIN_BASE, main_img)

        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        # Patch external callees in Unicorn to RET so hook captures them cleanly
        for a in (ADDR_01761420, ADDR_02AB81E0, ADDR_SQRTF_PLT):
            self.uc.mem_write(a, ARM64_RET_INSN)

        self.stub_addrs = {
            STUB_VTBL_B8, STUB_VTBL_218, STUB_VTBL_F0, STUB_VTBL_F8, STUB_VTBL_1C8,
            ADDR_01761420, ADDR_02AB81E0, ADDR_SQRTF_PLT,
        }

        self.uc_log = []
        self.c_log = []
        self.behavior = {}

        self._uc_hook = self.uc.hook_add(UC_HOOK_CODE, self._on_uc_code)
        self._c_cb = GUEST_CALL_CB(self._on_c_call)
        self.lib.test_set_guest_callback(self._c_cb)

    def _read_u32(self, is_uc, addr):
        if is_uc:
            return struct.unpack("<I", self.uc.mem_read(addr, 4))[0]
        raw = ctypes.string_at(self.c_arena_ptr + addr, 4)
        return struct.unpack("<I", raw)[0]

    def _read_bytes(self, is_uc, addr, n):
        if is_uc:
            return bytes(self.uc.mem_read(addr, n))
        return ctypes.string_at(self.c_arena_ptr + addr, n)

    def _write_bytes(self, is_uc, addr, data):
        if is_uc:
            self.uc.mem_write(addr, data)
        else:
            ctypes.memmove(self.c_arena_ptr + addr, data, len(data))

    def _handle_stub(self, is_uc, addr, get_x, set_x, get_v0_f32, set_v0_f32):
        log = self.uc_log if is_uc else self.c_log
        if addr == STUB_VTBL_B8:
            x0 = get_x(0)
            ret = self.behavior["b8_map"].get(x0, 0)
            log.append(("b8", x0, ret))
            set_x(0, ret & 0xFFFFFFFFFFFFFFFF)
        elif addr == STUB_VTBL_218:
            x0 = get_x(0)
            ret = self.behavior["218_map"].get(x0, 1)
            log.append(("218", x0, ret))
            set_x(0, ret & 0xFFFFFFFFFFFFFFFF)
        elif addr == STUB_VTBL_F0:
            x0 = get_x(0)
            ret = self.behavior["f0_ptr"]
            log.append(("f0", x0, ret))
            set_x(0, ret)
        elif addr == STUB_VTBL_F8:
            x0 = get_x(0)
            ret = self.behavior["f8_ret"]
            log.append(("f8", x0, ret))
            set_x(0, ret)
        elif addr == STUB_VTBL_1C8:
            x0 = get_x(0)
            ret = self.behavior["1c8_ret"]
            log.append(("1c8", x0, ret))
            set_x(0, ret)
        elif addr == ADDR_02AB81E0:
            x0 = get_x(0)
            x1 = get_x(1)
            in_vec = self._read_bytes(is_uc, x1, 16)
            out_vec = self.behavior["center_out"]
            self._write_bytes(is_uc, x1, out_vec)
            log.append(("02ab81e0", x0, in_vec, out_vec))
        elif addr == ADDR_01761420:
            x0 = get_x(0)
            x1 = get_x(1)
            x2 = get_x(2)
            x3 = get_x(3)
            x4 = get_x(4)
            x5 = get_x(5)
            x6 = get_x(6) & 0xFFFFFFFF
            sstr  = self._read_bytes(is_uc, x1, 16)
            mtx34 = self._read_bytes(is_uc, x2, 48)
            scale = self._read_bytes(is_uc, x3, 12)
            color = self._read_bytes(is_uc, x4, 16)
            log.append(("01761420", x0, sstr, mtx34, scale, color, x5, x6))
            ret = self.behavior.get("01761420_ret", 1)
            set_x(0, ret)
        elif addr == ADDR_SQRTF_PLT:
            in_bits = struct.unpack("<I", struct.pack("<f", get_v0_f32()))[0]
            log.append(("sqrtf_plt", in_bits))
            # Return canonical NaN or custom sentinel float to verify propagation
            out_f = struct.unpack("<f", struct.pack("<I", 0x7FC00001))[0]
            set_v0_f32(out_f)

    def _on_uc_code(self, uc, address, size, user_data):
        if address not in self.stub_addrs:
            return
        x_regs = [
            UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
            UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
        ]
        def get_x(i): return uc.reg_read(x_regs[i])
        def set_x(i, v): uc.reg_write(x_regs[i], v & 0xFFFFFFFFFFFFFFFF)
        def get_v0_f32():
            val = uc.reg_read(UC_ARM64_REG_V0)
            return struct.unpack("<f", struct.pack("<I", val & 0xFFFFFFFF))[0]
        def set_v0_f32(f):
            u = struct.unpack("<I", struct.pack("<f", f))[0]
            uc.reg_write(UC_ARM64_REG_V0, u)
        self._handle_stub(True, address, get_x, set_x, get_v0_f32, set_v0_f32)

    def _on_c_call(self, cpu_ptr, addr):
        c = cpu_ptr.contents
        def get_x(i): return int(c.x[i])
        def set_x(i, v): c.x[i] = v & 0xFFFFFFFFFFFFFFFF
        def get_v0_f32():
            return struct.unpack("<f", bytes(c.v[0].b[:4]))[0]
        def set_v0_f32(f):
            raw = struct.pack("<f", f)
            for k in range(16):
                c.v[0].b[k] = raw[k] if k < 4 else 0
        self._handle_stub(False, int(addr), get_x, set_x, get_v0_f32, set_v0_f32)

    def run_and_compare(self, fn_addr, c_fn_name, init_x, heap_bytes, got_patches=None,
                        behavior=None, check_x0=True, heap_compare_len=None, label=""):
        self.uc_log.clear()
        self.c_log.clear()
        self.behavior = behavior or {}

        # Reset heap
        full_heap = bytearray(HEAP_SIZE)
        full_heap[:len(heap_bytes)] = heap_bytes
        self.uc.mem_write(HEAP_BASE, bytes(full_heap))
        ctypes.memmove(self.c_arena_ptr + HEAP_BASE, bytes(full_heap), HEAP_SIZE)

        # Reset stack
        zero_stack = bytes(STACK_SIZE)
        self.uc.mem_write(STACK_BASE, zero_stack)
        ctypes.memmove(self.c_arena_ptr + STACK_BASE, zero_stack, STACK_SIZE)

        # Apply any GOT / global patches to both Unicorn & C arena
        saved_patches = []
        if got_patches:
            for gaddr, gdata in got_patches.items():
                orig_uc = bytes(self.uc.mem_read(gaddr, len(gdata)))
                saved_patches.append((gaddr, orig_uc))
                self.uc.mem_write(gaddr, gdata)
                ctypes.memmove(self.c_arena_ptr + gaddr, gdata, len(gdata))

        try:
            sp_init = STACK_BASE + STACK_SIZE - 0x400
            callee_saved = [
                (UC_ARM64_REG_X19, 19, 0x1111111119191919),
                (UC_ARM64_REG_X20, 20, 0x2222222220202020),
                (UC_ARM64_REG_X21, 21, 0x3333333321212121),
                (UC_ARM64_REG_X22, 22, 0x4444444422222222),
                (UC_ARM64_REG_X23, 23, 0x5555555523232323),
                (UC_ARM64_REG_X24, 24, 0x6666666624242424),
                (UC_ARM64_REG_X25, 25, 0x7777777725252525),
                (UC_ARM64_REG_X26, 26, 0x8888888826262626),
                (UC_ARM64_REG_X27, 27, 0x9999999927272727),
                (UC_ARM64_REG_X28, 28, 0xAAAAAAAA28282828),
                (UC_ARM64_REG_X29, 29, 0xBBBBBBBB29292929),
            ]
            x_uc_regs = [
                UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
                UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
            ]

            # Setup Unicorn
            self.uc.reg_write(UC_ARM64_REG_SP, sp_init)
            self.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
            for idx in range(8):
                self.uc.reg_write(x_uc_regs[idx], init_x.get(idx, 0) & 0xFFFFFFFFFFFFFFFF)
            for uc_r, _, val in callee_saved:
                self.uc.reg_write(uc_r, val)

            self.uc.emu_start(fn_addr, RET_LR, timeout=5_000_000)

            # Setup C Cpu
            cpu = Cpu()
            cpu.mem = self.c_arena_ptr
            cpu.sp = sp_init
            cpu.x[30] = RET_LR
            for idx in range(8):
                cpu.x[idx] = init_x.get(idx, 0) & 0xFFFFFFFFFFFFFFFF
            for _, idx, val in callee_saved:
                cpu.x[idx] = val

            getattr(self.lib, c_fn_name)(ctypes.byref(cpu))

            # Compare callee-saved regs + sp + lr
            assert cpu.sp == sp_init, f"[{label}] C SP clobbered: 0x{cpu.sp:x} vs 0x{sp_init:x}"
            assert self.uc.reg_read(UC_ARM64_REG_SP) == sp_init, f"[{label}] UC SP mismatch"
            assert cpu.x[30] == RET_LR, f"[{label}] C LR clobbered: 0x{cpu.x[30]:x}"
            for uc_r, idx, val in callee_saved:
                assert cpu.x[idx] == val, f"[{label}] C x[{idx}] clobbered"
                assert self.uc.reg_read(uc_r) == val, f"[{label}] UC x[{idx}] clobbered"

            # Compare x0
            if check_x0:
                uc_x0 = self.uc.reg_read(UC_ARM64_REG_X0)
                c_x0 = int(cpu.x[0])
                assert uc_x0 == c_x0, (
                    f"[{label}] x0 mismatch: UC=0x{uc_x0:016x} vs C=0x{c_x0:016x}"
                )

            # Compare external call logs
            assert self.uc_log == self.c_log, (
                f"[{label}] Call log mismatch:\n  UC ({len(self.uc_log)}): {self.uc_log[:6]}\n"
                f"  C  ({len(self.c_log)}): {self.c_log[:6]}"
            )

            # Compare heap memory byte-for-byte
            cmp_len = heap_compare_len if heap_compare_len is not None else len(heap_bytes)
            uc_mem = bytes(self.uc.mem_read(HEAP_BASE, cmp_len))
            c_mem = ctypes.string_at(self.c_arena_ptr + HEAP_BASE, cmp_len)
            if uc_mem != c_mem:
                for off in range(cmp_len):
                    if uc_mem[off] != c_mem[off]:
                        raise AssertionError(
                            f"[{label}] Heap mismatch at +0x{off:x}: "
                            f"UC={uc_mem[off:off+16].hex()} vs C={c_mem[off:off+16].hex()}"
                        )
        finally:
            for gaddr, orig in saved_patches:
                self.uc.mem_write(gaddr, orig)
                ctypes.memmove(self.c_arena_ptr + gaddr, orig, len(orig))


def f32_bytes(v):
    return struct.pack("<f", v)


def run_all_tests():
    main_img = load_main_image()
    tmp, lib = build_c_lib()
    try:
        r = DualRunner(main_img, lib)
        rng = random.Random(20261129)
        counts = {}

        # ------------------------------------------------------------------
        # 1. 0x01619530 (pure no-op leaf, COLD 17L)
        # ------------------------------------------------------------------
        n = 0
        for i in range(16):
            heap = bytes(rng.getrandbits(8) for _ in range(256))
            init_x = {k: rng.getrandbits(64) for k in range(8)}
            r.run_and_compare(0x01619530, "hle_game_01619530", init_x, heap,
                              check_x0=True, label=f"01619530#{i}")
            n += 1
        counts["0x01619530"] = n

        # ------------------------------------------------------------------
        # 2. 0x02650550 (single-insn ret leaf, COLD 8L)
        # ------------------------------------------------------------------
        n = 0
        for i in range(16):
            heap = bytes(rng.getrandbits(8) for _ in range(256))
            init_x = {k: rng.getrandbits(64) for k in range(8)}
            r.run_and_compare(0x02650550, "hle_game_02650550", init_x, heap,
                              check_x0=True, label=f"02650550#{i}")
            n += 1
        counts["0x02650550"] = n

        # ------------------------------------------------------------------
        # 3. 0x01050110 (x0 += 0x24 leaf, COLD 8L)
        # ------------------------------------------------------------------
        n = 0
        edge_x0 = [0, 1, 0x24, 0xFFFFFFFFFFFFFFDC, 0xFFFFFFFFFFFFFFFF,
                   0x06400000, 0x0123456789ABCDEF]
        for _ in range(13):
            edge_x0.append(rng.getrandbits(64))
        for i, v in enumerate(edge_x0):
            r.run_and_compare(0x01050110, "hle_game_01050110", {0: v}, bytes(64),
                              check_x0=True, label=f"01050110#{i}")
            n += 1
        counts["0x01050110"] = n

        # ------------------------------------------------------------------
        # 4. 0x01186a30 ((*(u32*)x0 == 5) ? 1 : 0, COLD 8L)
        # ------------------------------------------------------------------
        n = 0
        vals = [0, 1, 4, 5, 6, 0xFFFFFFFF, 0x80000005, 5, 0x00000005]
        for _ in range(11):
            vals.append(rng.getrandbits(32))
        for i, v in enumerate(vals):
            heap = bytearray(64)
            struct.pack_into("<I", heap, 0x10, v)
            struct.pack_into("<I", heap, 0x14, rng.getrandbits(32))
            r.run_and_compare(0x01186a30, "hle_game_01186a30", {0: HEAP_BASE + 0x10},
                              bytes(heap), check_x0=True, label=f"01186a30#{i}")
            n += 1
        counts["0x01186a30"] = n

        # ------------------------------------------------------------------
        # 5. 0x0102e380 (BodyComponent::calcPhase2, COLD 51L)
        # ------------------------------------------------------------------
        n = 0
        test_cases_phase2 = [
            # (p_x, p_y, p_z, prev_x, prev_z, add_x, add_y, add_z, flag)
            (0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 2.0, 3.0, 0),
            (0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 2.0, 3.0, 1),
            (3.0, -1.5, 4.0, 0.0, 0.0, 0.25, -0.5, 0.75, 1),
            (-12.5, 3.25, 8.75, -12.5, 8.75, -4.0, 2.0, 1.0, 0),
            (1e-20, 0.0, 1e-20, 0.0, 0.0, 1.0, 1.0, 1.0, 1),
            (float("nan"), 1.0, 2.0, 0.0, 0.0, 0.5, 0.5, 0.5, 1),  # NaN -> sqrtf PLT
            (1.0, 1.0, float("nan"), 0.0, 0.0, 0.5, 0.5, 0.5, 0),  # NaN -> sqrtf PLT
        ]
        for _ in range(33):
            test_cases_phase2.append((
                rng.uniform(-500.0, 500.0), rng.uniform(-500.0, 500.0), rng.uniform(-500.0, 500.0),
                rng.uniform(-500.0, 500.0), rng.uniform(-500.0, 500.0),
                rng.uniform(-50.0, 50.0), rng.uniform(-50.0, 50.0), rng.uniform(-50.0, 50.0),
                rng.choice([0, 1, 2, 0xFF]),
            ))
        for i, (px, py, pz, qx, qz, ax, ay, az, fl) in enumerate(test_cases_phase2):
            heap = bytearray(0x400)
            obj = 0x40
            struct.pack_into("<f", heap, obj + 0x278, px)
            struct.pack_into("<f", heap, obj + 0x27c, py)
            struct.pack_into("<f", heap, obj + 0x280, pz)
            struct.pack_into("<f", heap, obj + 0x284, qx)
            struct.pack_into("<f", heap, obj + 0x28c, qz)
            struct.pack_into("<I", heap, obj + 0x290, 0xDEADBEEF)
            struct.pack_into("<f", heap, obj + 0x294, ax)
            struct.pack_into("<f", heap, obj + 0x298, ay)
            struct.pack_into("<f", heap, obj + 0x29c, az)
            heap[obj + 0x2c8] = fl
            r.run_and_compare(0x0102e380, "hle_game_0102e380", {0: HEAP_BASE + obj},
                              bytes(heap), check_x0=False, label=f"0102e380#{i}")
            n += 1
        counts["0x0102e380"] = n

        # ------------------------------------------------------------------
        # 6. 0x02ab8640 (gsys::Model::submitDraw, HOT 28L)
        # ------------------------------------------------------------------
        n = 0
        for i in range(40):
            heap = bytearray(0x8000)
            mdl_off = 0x100
            scn_off = 0x1000
            arr_off = 0x7000
            mdl_va = HEAP_BASE + mdl_off
            scn_va = HEAP_BASE + scn_off
            arr_va = HEAP_BASE + arr_off

            if i < 8:
                f281 = [0x00, 0x01, 0x02, 0x03, 0x04, 0xFC, 0xFD, 0xFE][i]
                f55e1 = 1 if (i % 2 == 0) else 0
                cnt = i
            else:
                f281 = rng.choice([0x00, 0x04, 0x80, 0x01, 0x02, 0x03, 0xFC])
                f55e1 = rng.choice([0, 1, 2, 3, 0xFE, 0xFF])
                cnt = rng.randint(0, 60)

            heap[mdl_off + 0x281] = f281
            struct.pack_into("<Q", heap, mdl_off + 0x70, scn_va)
            heap[scn_off + 0x55e1] = f55e1
            struct.pack_into("<I", heap, scn_off + 0x4ea0, cnt)
            struct.pack_into("<Q", heap, scn_off + 0x4ea8, arr_va)
            r.run_and_compare(0x02ab8640, "hle_game_02ab8640", {0: mdl_va},
                              bytes(heap), check_x0=False, label=f"02ab8640#{i}")
            n += 1
        counts["0x02ab8640"] = n

        # ------------------------------------------------------------------
        # 7. 0x017a0f10 (SysWorldAoSphere, COLD 58L)
        # ------------------------------------------------------------------
        n = 0
        for i in range(30):
            heap = bytearray(0x2000)
            ao_off     = 0x100
            p280_off   = 0x900
            p8_off     = 0xa00
            svt_off    = 0xf00
            scale_off  = 0x1000
            sphere_off = 0x1020
            bmtx_off   = 0x1040

            ao_va     = HEAP_BASE + ao_off
            p280_va   = HEAP_BASE + p280_off
            p8_va     = HEAP_BASE + p8_off
            svt_va    = HEAP_BASE + svt_off
            scale_va  = HEAP_BASE + scale_off
            sphere_va = HEAP_BASE + sphere_off
            bmtx_va   = HEAP_BASE + bmtx_off

            struct.pack_into("<Q", heap, ao_off + 0x280, p280_va)
            struct.pack_into("<Q", heap, p280_off + 8, p8_va)
            struct.pack_into("<Q", heap, p8_off + 0x3e0, svt_va)
            struct.pack_into("<Q", heap, svt_off + 0xf0, STUB_VTBL_F0)

            sx, sy, sz = rng.uniform(-200, 200), rng.uniform(-50, 50), rng.uniform(-200, 200)
            srad = rng.uniform(0.0, 25.0)
            factor = rng.uniform(0.1, 4.0)
            struct.pack_into("<ffff", heap, sphere_off, sx, sy, sz, srad)
            struct.pack_into("<f", heap, scale_off, factor)

            for k in range(12):
                struct.pack_into("<f", heap, bmtx_off + k * 4, rng.uniform(-2.0, 2.0))

            got_patches = {
                0x042d17b0: struct.pack("<Q", bmtx_va),
                0x042d0668: struct.pack("<Q", HEAP_BASE + 0x1200),
            }
            beh = {"f0_ptr": scale_va, "01761420_ret": i & 1}
            r.run_and_compare(0x017a0f10, "hle_game_017a0f10",
                              {0: ao_va, 1: sphere_va}, bytes(heap),
                              got_patches=got_patches, behavior=beh,
                              check_x0=True, label=f"017a0f10#{i}")
            n += 1
        counts["0x017a0f10"] = n

        # ------------------------------------------------------------------
        # 8. 0x01045300 (ModelComponent::setVisibilityMask, COLD 183L)
        #    Exercises REAL unstubbed 0x01045300 + 0x0175e230 + 0x02b2ae80!
        # ------------------------------------------------------------------
        def build_model_component_heap(rng_obj, has_mdl_list=True, mdl_count=2,
                                       null_x23_idx=-1, null_x24_idx=-1,
                                       nshapes_list=None, view_nums=None,
                                       flags_override=None):
            heap = bytearray(0x8000)
            mc_off = 0x100
            mc_vtbl_off = 0x1000
            mdl_list_off = 0x1200
            arr_off = 0x1600
            cur_off = 0x1800

            mc_va = HEAP_BASE + mc_off
            mc_vtbl_va = HEAP_BASE + mc_vtbl_off
            struct.pack_into("<Q", heap, mc_off, mc_vtbl_va)
            struct.pack_into("<Q", heap, mc_vtbl_off + 0xf8, STUB_VTBL_F8)
            struct.pack_into("<Q", heap, mc_vtbl_off + 0x1c8, STUB_VTBL_1C8)

            f8f8 = rng_obj.getrandbits(32) if flags_override is None else flags_override
            struct.pack_into("<I", heap, mc_off + 0x8f8, f8f8)

            b8_map = {}
            v218_map = {}

            if has_mdl_list:
                mdl_list_va = HEAP_BASE + mdl_list_off
                struct.pack_into("<Q", heap, mc_off + 0x8a8, mdl_list_va)
                struct.pack_into("<i", heap, mdl_list_off + 0x30, mdl_count)
                struct.pack_into("<Q", heap, mdl_list_off + 0x38, HEAP_BASE + arr_off)

                for m_i in range(max(0, mdl_count)):
                    entry_off = cur_off
                    cur_off += 0x10
                    struct.pack_into("<Q", heap, arr_off + m_i * 8, HEAP_BASE + entry_off)

                    if m_i == null_x23_idx:
                        struct.pack_into("<Q", heap, entry_off, 0)
                        continue

                    x23_off = cur_off
                    cur_off += 0x100
                    x23_va = HEAP_BASE + x23_off
                    struct.pack_into("<Q", heap, entry_off, x23_va)

                    u_vtbl_off = cur_off
                    cur_off += 0x240
                    u_vtbl_va = HEAP_BASE + u_vtbl_off
                    struct.pack_into("<Q", heap, x23_off, u_vtbl_va)
                    struct.pack_into("<Q", heap, u_vtbl_off + 0xb8, STUB_VTBL_B8)
                    struct.pack_into("<Q", heap, u_vtbl_off + 0x218, STUB_VTBL_218)

                    nsh = nshapes_list[m_i] if (nshapes_list and m_i < len(nshapes_list)) else rng_obj.randint(0, 4)
                    nvw = view_nums[m_i] if (view_nums and m_i < len(view_nums)) else rng_obj.randint(1, 3)
                    b8_map[x23_va] = nsh
                    v218_map[x23_va] = nvw

                    p40_off = cur_off
                    cur_off += max(1, max(0, nsh) * max(1, nvw)) * 12 + 0x20
                    p50_off = cur_off
                    cur_off += max(1, max(0, nsh)) * 12 + 0x20
                    struct.pack_into("<Q", heap, x23_off + 0x40, HEAP_BASE + p40_off)
                    struct.pack_into("<Q", heap, x23_off + 0x50, HEAP_BASE + p50_off)
                    heap[x23_off + 0xae] = rng_obj.getrandbits(8) & ~1

                    # Seed p40 & p50 with random pre-existing visibility/dirty bits
                    for k in range(0, max(1, max(0, nsh) * max(1, nvw)) * 12, 2):
                        struct.pack_into("<H", heap, p40_off + k, rng_obj.getrandbits(16))
                    for k in range(0, max(1, max(0, nsh)) * 12, 4):
                        struct.pack_into("<I", heap, p50_off + k, rng_obj.getrandbits(32))

                    if m_i == null_x24_idx:
                        struct.pack_into("<Q", heap, x23_off + 0x70, 0)
                        continue

                    x24_off = cur_off
                    cur_off += 0x40
                    x24_va = HEAP_BASE + x24_off
                    struct.pack_into("<Q", heap, x23_off + 0x70, x24_va)
                    struct.pack_into("<I", heap, x24_off, rng_obj.getrandbits(32))

                    fl_arr_off = cur_off
                    cur_off += max(1, max(0, nsh)) * 4 + 0x10
                    struct.pack_into("<Q", heap, x24_off + 0x10, HEAP_BASE + fl_arr_off)
                    for s_i in range(max(0, nsh)):
                        fl = 0
                        if rng_obj.random() < 0.5: fl |= (1 << 6)
                        if rng_obj.random() < 0.5: fl |= (1 << 7)
                        if rng_obj.random() < 0.5: fl |= (1 << 8)
                        if rng_obj.random() < 0.5: fl |= 0x8000
                        if rng_obj.random() < 0.25: fl |= 0x80000
                        struct.pack_into("<I", heap, fl_arr_off + s_i * 4, fl)

            return heap, mc_va, mdl_list_off, b8_map, v218_map

        n = 0
        # Edge cases: mdl_list == NULL across all (w1, w2, w3) combinations including high bits
        for w1 in (0, 1, 2, 0xFF):
            for w2 in (0, 1, 2, 0xFE, 0xFF):
                for w3 in (0, 1):
                    heap, mc_va, _, b8_map, v218_map = build_model_component_heap(
                        rng, has_mdl_list=False
                    )
                    r.run_and_compare(
                        0x01045300, "hle_game_01045300",
                        {0: mc_va, 1: w1, 2: w2, 3: w3}, bytes(heap),
                        behavior={"b8_map": b8_map, "218_map": v218_map},
                        check_x0=True, label=f"01045300_null#{n}",
                    )
                    n += 1

        # Edge cases: count = 0, count = -1, null x23, null x24, nshapes = 0 / -1
        for case_idx, kwargs in enumerate([
            dict(mdl_count=0),
            dict(mdl_count=-1),
            dict(mdl_count=2, null_x23_idx=0, nshapes_list=[2, 2]),
            dict(mdl_count=2, null_x24_idx=1, nshapes_list=[2, 2]),
            dict(mdl_count=2, nshapes_list=[0, -2]),
            dict(mdl_count=3, nshapes_list=[1, 3, 2], view_nums=[1, 2, 3]),
        ]):
            for w1 in (0, 1):
                for w2 in (0, 1):
                    heap, mc_va, _, b8_map, v218_map = build_model_component_heap(rng, **kwargs)
                    r.run_and_compare(
                        0x01045300, "hle_game_01045300",
                        {0: mc_va, 1: w1, 2: w2, 3: rng.choice([0, 1, 0xFE, 0xFF])},
                        bytes(heap),
                        behavior={"b8_map": b8_map, "218_map": v218_map},
                        check_x0=True, label=f"01045300_edge{case_idx}_{w1}{w2}",
                    )
                    n += 1

        # Randomized fuzz tests
        for i in range(40):
            mcnt = rng.randint(1, 3)
            heap, mc_va, _, b8_map, v218_map = build_model_component_heap(rng, mdl_count=mcnt)
            r.run_and_compare(
                0x01045300, "hle_game_01045300",
                {
                    0: mc_va,
                    1: rng.choice([0, 1, 2, 3]),
                    2: rng.choice([0, 1, 2, 3]),
                    3: rng.choice([0, 1, 2, 3]),
                },
                bytes(heap),
                behavior={"b8_map": b8_map, "218_map": v218_map},
                check_x0=True, label=f"01045300_fuzz#{i}",
            )
            n += 1
        counts["0x01045300"] = n

        # ------------------------------------------------------------------
        # 9. 0x010455a0 (ModelComponent::calcCull, COLD 131L)
        #    Exercises REAL unstubbed 0x010455a0 + 0x01045300 + 0x0175e230 +
        #    0x02b2ae80 + 0x02ab8640 + 0x017a0f10 ALL END-TO-END!
        # ------------------------------------------------------------------
        n = 0
        scenarios = [
            # (has_mdl, f8_ret, bit8, bit2, c1c8_ret, has_ao, ao_en, use_calc_center, nan_aabb, zero_aabb)
            (False, 1, 1, 0, 1, True,  1, 0, False, False),  # mdl_list == NULL
            (True,  0, 1, 0, 1, True,  1, 0, False, False),  # vtable[0xf8] == 0
            (True,  1, 0, 0, 1, True,  1, 0, False, False),  # bit 8 == 0
            (True,  1, 1, 1, 0, True,  1, 0, False, False),  # culled (vtable[0x1c8] == 0)
            (True,  1, 1, 0, 0, False, 1, 0, False, False),  # unculled, ao_map == NULL
            (True,  1, 1, 0, 0, True,  0, 0, False, False),  # unculled, ao_en == 0
            (True,  1, 1, 0, 0, True,  1, 0, False, False),  # unculled + WorldAO direct pos
            (True,  1, 1, 0, 0, True,  1, 1, False, False),  # unculled + WorldAO via 0x02ab81e0
            (True,  1, 1, 1, 1, True,  1, 0, False, False),  # culled=vis + WorldAO direct pos
            (True,  1, 1, 1, 1, True,  1, 1, False, False),  # culled=vis + WorldAO via 0x02ab81e0
            (True,  1, 1, 1, 1, True,  1, 0, False, True),   # zero-extent AABB (r2 == 0.0f)
            (True,  1, 1, 1, 1, True,  1, 0, True,  False),  # NaN AABB -> sqrtf PLT
        ]
        # Plus 38 randomized end-to-end scenarios
        for _ in range(38):
            scenarios.append((
                rng.random() < 0.9,
                rng.choice([0, 1, 2, 3]),
                rng.choice([0, 1]),
                rng.choice([0, 1]),
                rng.choice([0, 1, 2, 3]),
                rng.random() < 0.85,
                rng.choice([0, 1]),
                rng.choice([0, 1]),
                False,
                rng.random() < 0.15,
            ))

        for i, sc in enumerate(scenarios):
            (has_mdl, f8_ret, bit8, bit2, c1c8_ret, has_ao, ao_en, use_cc, nan_aabb, zero_aabb) = sc
            f8f8 = (rng.getrandbits(32) & ~(0x104 | 0x2)) | (0x100 if bit8 else 0) | (0x4 if bit2 else 0) | (rng.choice([0, 2]))
            heap, mc_va, mdl_list_off, b8_map, v218_map = build_model_component_heap(
                rng, has_mdl_list=has_mdl, mdl_count=rng.randint(1, 2), flags_override=f8f8
            )
            # Extend heap to hold scene (for 0x02ab8640), mgr/p50/ao_map (for WorldAO)
            heap.extend(bytes(0x10000 - len(heap)))

            mc_off = 0x100
            scn_off = 0x8000
            arr_off = 0xe000
            mgr_slot_off = 0xe400
            mgr_off = 0xe500
            p50_off = 0xe600
            ao_off = 0xe800
            p280_off = 0xf200
            p8_off = 0xf300
            svt_off = 0xf800
            scale_off = 0xf900
            bmtx_off = 0xf940
            defv_off = 0xf980

            # Wire gsys::Model fields on mdl_list (0x010455a0 passes [mc+0x8a8] to 0x02ab8640 & reads +0x244/+0x254/+0x264)
            if has_mdl:
                heap[mdl_list_off + 0x281] = rng.choice([0x00, 0x00, 0x00, 0x01, 0x02, 0x04])
                struct.pack_into("<Q", heap, mdl_list_off + 0x70, HEAP_BASE + scn_off)
                struct.pack_into("<f", heap, mdl_list_off + 0x244, rng.uniform(-300, 300))
                struct.pack_into("<f", heap, mdl_list_off + 0x254, rng.uniform(-50, 50))
                struct.pack_into("<f", heap, mdl_list_off + 0x264, rng.uniform(-300, 300))

            # Wire scene for 0x02ab8640
            heap[scn_off + 0x55e1] = rng.choice([1, 1, 1, 0])
            struct.pack_into("<I", heap, scn_off + 0x4ea0, rng.randint(0, 16))
            struct.pack_into("<Q", heap, scn_off + 0x4ea8, HEAP_BASE + arr_off)

            # Wire WorldAO manager chain: *(0x042d0780) -> mgr_slot -> mgr -> p50 -> [p50+0xa8] = ao_map
            struct.pack_into("<Q", heap, mgr_slot_off, HEAP_BASE + mgr_off)
            struct.pack_into("<Q", heap, mgr_off + 0x50, HEAP_BASE + p50_off)
            struct.pack_into("<Q", heap, p50_off + 0xa8, (HEAP_BASE + ao_off) if has_ao else 0)

            # Wire ao_map for 0x017a0f10
            struct.pack_into("<Q", heap, ao_off + 0x280, HEAP_BASE + p280_off)
            struct.pack_into("<Q", heap, p280_off + 8, HEAP_BASE + p8_off)
            struct.pack_into("<Q", heap, p8_off + 0x3e0, HEAP_BASE + svt_off)
            struct.pack_into("<Q", heap, svt_off + 0xf0, STUB_VTBL_F0)
            struct.pack_into("<f", heap, scale_off, rng.uniform(0.25, 3.0))
            for k in range(12):
                struct.pack_into("<f", heap, bmtx_off + k * 4, rng.uniform(-1.5, 1.5))
            struct.pack_into("<fff", heap, defv_off, 1.25, 2.5, 3.75)

            # Wire ModelComponent WorldAO fields (+0x918..+0x933)
            heap[mc_off + 0x918] = ao_en
            heap[mc_off + 0x91a] = use_cc
            if zero_aabb:
                minx = maxx = 4.5
                miny = maxy = 1.25
                minz = maxz = -3.0
            elif nan_aabb:
                minx, maxx = float("nan"), 2.0
                miny, maxy = -1.0, 1.0
                minz, maxz = -2.0, 2.0
            else:
                minx, maxx = rng.uniform(-20, 0), rng.uniform(0, 20)
                miny, maxy = rng.uniform(-5, 0), rng.uniform(0, 15)
                minz, maxz = rng.uniform(-20, 0), rng.uniform(0, 20)
            struct.pack_into("<ffffff", heap, mc_off + 0x91c, minx, miny, minz, maxx, maxy, maxz)

            got_patches = {
                0x042d0780: struct.pack("<Q", HEAP_BASE + mgr_slot_off),
                0x042d06b0: struct.pack("<Q", HEAP_BASE + defv_off),
                0x042d17b0: struct.pack("<Q", HEAP_BASE + bmtx_off),
                0x042d0668: struct.pack("<Q", HEAP_BASE + 0xf9c0),
            }
            beh = {
                "b8_map": b8_map,
                "218_map": v218_map,
                "f0_ptr": HEAP_BASE + scale_off,
                "f8_ret": f8_ret,
                "1c8_ret": c1c8_ret,
                "center_out": struct.pack("<fff", rng.uniform(-100, 100), rng.uniform(-20, 20), rng.uniform(-100, 100)),
                "01761420_ret": 1,
            }
            r.run_and_compare(
                0x010455a0, "hle_game_010455a0", {0: mc_va}, bytes(heap),
                got_patches=got_patches, behavior=beh,
                check_x0=False, label=f"010455a0#{i}",
            )
            n += 1
        counts["0x010455a0"] = n

        total = sum(counts.values())
        print("ALL TIER-16 CULL/SUBMIT/LEAF DIFFERENTIAL TESTS PASSED (0-ULP BIT-EXACT)!")
        for k, v in counts.items():
            print(f"  {k}: {v} / {v} PASS")
        print(f"  TOTAL: {total} / {total} PASS across {len(counts)} functions")
    finally:
        tmp.cleanup()


if __name__ == "__main__":
    run_all_tests()
