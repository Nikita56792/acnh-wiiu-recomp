#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t15_draw.c:
    1. 0x02adbfb0: gsys::ModelDrawContext::setOcclusionQuery (COLD -Os)
    2. 0x02adc100: gsys::ModelDrawContext::applyRenderMode   (COLD -Os)
    3. 0x02adc220: gsys::ModelDrawContext::applyMaterialState(COLD -Os)
    4. 0x02adea80: gsys::ModelScene::draw + ALL 32 template dispatch kernels
                   at 0x041affc0 [0x02ae1140..0x02ae39e0] (30/32 COLD -Os)

Unicorn runs the REAL unstubbed ARM64 code from ACNH v1.0.0 `main` NSO for
0x02adea80, 0x02adbc10, 0x02adc070, 0x02ade760, 0x02adc0c0, 0x02ac4330,
0x02ac43e0, 0x02adbf40, 0x02adbf60, 0x029ca990, 0x029ca970, 0x02adcfb0,
0x02adbfb0, 0x02adc100, 0x02adc220, and ALL 32 kernels 0x02ae1140..0x02ae39e0!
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

# Stub VAs for external NVN / virtual / OS calls
STUB_NVN_REN_EN   = STUB_BASE + 0x000
STUB_NVN_REN_COND = STUB_BASE + 0x010
STUB_NVN_LINE_W   = STUB_BASE + 0x020
STUB_NVN_POINT_SZ = STUB_BASE + 0x030
STUB_NVN_BUF_ADDR = STUB_BASE + 0x040
STUB_SCENE_CB_EN  = STUB_BASE + 0x050
STUB_SCENE_CB_RUN = STUB_BASE + 0x060
STUB_DRAW_CB_EN   = STUB_BASE + 0x070
STUB_DRAW_CB_RUN  = STUB_BASE + 0x080
STUB_MODEL_DRAW   = STUB_BASE + 0x090

# Game-internal stubs (external to our TU's HLE scope)
ADDR_GFX_APPLY    = 0x029a6380
ADDR_MEMCPY_PLT   = 0x0320e430
ADDR_GET_TLS_PLT  = 0x0320e5c0
ADDR_GET_CORE_PLT = 0x0320e5e0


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
#include "game_hot_hle_t15_draw.h"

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
    tmp = tempfile.TemporaryDirectory(prefix="t15_draw_test_")
    harness_c = Path(tmp.name) / "harness.c"
    harness_c.write_text(HARNESS_C)
    so_path = Path(tmp.name) / "libt15draw.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-Wall", "-Wextra",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(harness_c),
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t15_draw.c"),
        "-o", str(so_path),
    ]
    subprocess.run(cmd, check=True)
    lib = ctypes.CDLL(str(so_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    for fn_name in (
        "hle_game_02adbfb0",
        "hle_game_02adc100",
        "hle_game_02adc220",
        "hle_game_02adea80",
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

        # Host arena for C HLE
        self.c_arena = (ctypes.c_uint8 * ARENA_SIZE)()
        self.c_arena_ptr = ctypes.addressof(self.c_arena)
        ctypes.memmove(self.c_arena_ptr + MAIN_BASE, main_img, len(main_img))

        # Unicorn VM
        self.uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        # Enable FP/SIMD
        self.uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        # Map RET_LR + STUB_BASE page
        self.uc.mem_map(RET_LR, 0x20000, UC_PROT_ALL)
        self.uc.mem_write(RET_LR, ARM64_RET_INSN)
        for s in (
            STUB_NVN_REN_EN, STUB_NVN_REN_COND, STUB_NVN_LINE_W,
            STUB_NVN_POINT_SZ, STUB_NVN_BUF_ADDR, STUB_SCENE_CB_EN,
            STUB_SCENE_CB_RUN, STUB_DRAW_CB_EN, STUB_DRAW_CB_RUN,
            STUB_MODEL_DRAW,
        ):
            self.uc.mem_write(s, ARM64_RET_INSN)

        # Map main NSO
        main_map_sz = (len(main_img) + 0xFFF) & ~0xFFF
        self.uc.mem_map(MAIN_BASE, main_map_sz, UC_PROT_ALL)
        self.uc.mem_write(MAIN_BASE, main_img)

        # Map stack + heap
        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        # Patch external PLTs & 0x029a6380 in Unicorn to RET so hook captures them cleanly
        for a in (ADDR_GFX_APPLY, ADDR_MEMCPY_PLT, ADDR_GET_TLS_PLT, ADDR_GET_CORE_PLT):
            self.uc.mem_write(a, ARM64_RET_INSN)

        self.stub_addrs = {
            STUB_NVN_REN_EN, STUB_NVN_REN_COND, STUB_NVN_LINE_W,
            STUB_NVN_POINT_SZ, STUB_NVN_BUF_ADDR, STUB_SCENE_CB_EN,
            STUB_SCENE_CB_RUN, STUB_DRAW_CB_EN, STUB_DRAW_CB_RUN,
            STUB_MODEL_DRAW, ADDR_GFX_APPLY, ADDR_MEMCPY_PLT,
            ADDR_GET_TLS_PLT, ADDR_GET_CORE_PLT,
        }

        self.uc_log = []
        self.c_log = []
        self.behavior = {}
        self.hit_kernels = set()

        # Install Unicorn hook only on stub addresses (fast!)
        for a in sorted(self.stub_addrs):
            self.uc.hook_add(UC_HOOK_CODE, self._uc_hook, begin=a, end=a)

        # Track real ARM64 execution of all 32 dispatch kernels at 0x041affc0[0..31]
        self.kernel_addrs = [
            struct.unpack_from("<Q", main_img, (0x041affc0 + i * 8) - MAIN_BASE)[0]
            for i in range(32)
        ]
        self.kernel_idx_by_addr = {a: i for i, a in enumerate(self.kernel_addrs)}
        for a in self.kernel_addrs:
            self.uc.hook_add(UC_HOOK_CODE, self._uc_kernel_hit, begin=a, end=a)

        self._c_cb_ref = GUEST_CALL_CB(self._c_hook)
        self.lib.test_set_guest_callback(self._c_cb_ref)

    def _uc_kernel_hit(self, uc, address, size, user_data):
        self.hit_kernels.add(self.kernel_idx_by_addr[address])

    def write_both(self, va: int, data: bytes):
        self.uc.mem_write(va, data)
        ctypes.memmove(self.c_arena_ptr + va, data, len(data))

    def read_uc(self, va: int, n: int) -> bytes:
        return bytes(self.uc.mem_read(va, n))

    def read_c(self, va: int, n: int) -> bytes:
        return ctypes.string_at(self.c_arena_ptr + va, n)

    def _handle_stub(self, is_uc: bool, addr: int, get_x, set_x, get_v0_u32, read_mem, write_mem, log):
        beh = self.behavior
        if addr == ADDR_MEMCPY_PLT:
            dst, src, n = get_x(0), get_x(1), get_x(2)
            write_mem(dst, read_mem(src, n))
            set_x(0, dst)
            return

        if addr == ADDR_GET_TLS_PLT:
            slot = get_x(0) & 0xFFFFFFFF
            ret = beh.get("tls_val", 1)
            log.append(("GetTlsValue", slot, ret))
            set_x(0, ret)
            return

        if addr == ADDR_GET_CORE_PLT:
            ret = beh.get("core_num", 1)
            log.append(("GetCurrentCoreNumber", ret))
            set_x(0, ret)
            return

        if addr == STUB_NVN_REN_EN:
            log.append(("nvnSetRenderEnable", get_x(0), get_x(1) & 0xFFFFFFFF))
            return

        if addr == STUB_NVN_REN_COND:
            log.append(("nvnSetRenderEnableConditional", get_x(0), get_x(1) & 0xFFFFFFFF, get_x(2)))
            return

        if addr == STUB_NVN_LINE_W:
            log.append(("nvnSetLineWidth", get_x(0), get_v0_u32()))
            return

        if addr == STUB_NVN_POINT_SZ:
            log.append(("nvnSetPointSize", get_x(0), get_v0_u32()))
            return

        if addr == STUB_NVN_BUF_ADDR:
            buf_va = get_x(0)
            ret = beh.get("buf_addrs", {}).get(buf_va, 0x80000000 + (buf_va & 0xFFFF))
            log.append(("nvnBufferGetAddress", buf_va, ret))
            set_x(0, ret)
            return

        if addr == ADDR_GFX_APPLY:
            gc_va, dctx_va = get_x(0), get_x(1)
            gc_bytes = read_mem(gc_va, 0x74)
            log.append(("GraphicsContext_apply", gc_va, dctx_va, gc_bytes))
            return

        if addr == STUB_SCENE_CB_EN:
            cb_va = get_x(0)
            en = beh.get("scene_cb_en", 0)
            log.append(("scene_cb_isEnable", cb_va, en))
            set_x(0, en)
            return

        if addr == STUB_SCENE_CB_RUN:
            cb_va, arg_va = get_x(0), get_x(1)
            arg_bytes = read_mem(arg_va, 0x18)
            stage = struct.unpack_from("<I", arg_bytes, 0)[0]
            # Optionally mutate ctx+0x1e0 on stage 1 to verify applyMaterialState picks it up
            if stage == 1 and beh.get("scene_cb_mutate_gc", False):
                gc_va = struct.unpack_from("<Q", arg_bytes, 0x10)[0]
                write_mem(gc_va + 0x02, b"\x01")
            if beh.get("check_exact_scene_cb_va", False):
                log.append(("scene_cb_run", cb_va, arg_va, arg_bytes))
            else:
                log.append(("scene_cb_run", cb_va, arg_bytes))
            return

        if addr == STUB_DRAW_CB_EN:
            cb_va = get_x(0)
            en = beh.get("draw_cb_en", 0)
            log.append(("draw_cb_isEnable", cb_va, en))
            set_x(0, en)
            return

        if addr == STUB_DRAW_CB_RUN:
            cb_va, arg_va = get_x(0), get_x(1)
            arg_bytes = read_mem(arg_va, 0x20)
            log.append(("draw_cb_run", cb_va, arg_bytes))
            return

        if addr == STUB_MODEL_DRAW:
            model_va = get_x(0)
            ctx_va   = get_x(1)
            shape_i  = get_x(2) & 0xFFFFFFFF
            d_flag   = get_x(3) & 0xFFFFFFFF
            ctx_snap = read_mem(ctx_va, 0x270)
            log.append(("model_draw", model_va, ctx_va, shape_i, d_flag, ctx_snap))
            return

        raise RuntimeError(f"Unexpected stub addr 0x{addr:x}")

    def _uc_hook(self, uc, address, size, user_data):
        regs = [UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3]
        def get_x(i): return uc.reg_read(regs[i])
        def set_x(i, v): uc.reg_write(regs[i], v & 0xFFFFFFFFFFFFFFFF)
        def get_v0_u32(): return uc.reg_read(UC_ARM64_REG_V0) & 0xFFFFFFFF
        def read_mem(va, n): return bytes(uc.mem_read(va, n))
        def write_mem(va, b): uc.mem_write(va, b)
        self._handle_stub(True, address, get_x, set_x, get_v0_u32, read_mem, write_mem, self.uc_log)

    def _c_hook(self, cpu_ptr, addr):
        c = cpu_ptr.contents
        def get_x(i): return int(c.x[i])
        def set_x(i, v): c.x[i] = v & 0xFFFFFFFFFFFFFFFF
        def get_v0_u32(): return struct.unpack_from("<I", bytes(c.v[0].b), 0)[0]
        def read_mem(va, n): return ctypes.string_at(self.c_arena_ptr + va, n)
        def write_mem(va, b): ctypes.memmove(self.c_arena_ptr + va, b, len(b))
        self._handle_stub(False, int(addr), get_x, set_x, get_v0_u32, read_mem, write_mem, self.c_log)

    def setup_nvn_globals(self):
        # Populate the global NVN function pointer slots referenced via GOT
        # GOT 0x043188b8 -> 0x04a72c18 = SetRenderEnable
        # GOT 0x043188c0 -> 0x04a72c20 = SetRenderEnableConditional
        # GOT 0x04318850 -> 0x04a72b70 = SetLineWidth
        # GOT 0x04318848 -> 0x04a72b68 = SetPointSize
        # GOT 0x042e7890 -> 0x04a72228 = BufferGetAddress
        for got_va, stub_va in (
            (0x043188b8, STUB_NVN_REN_EN),
            (0x043188c0, STUB_NVN_REN_COND),
            (0x04318850, STUB_NVN_LINE_W),
            (0x04318848, STUB_NVN_POINT_SZ),
            (0x042e7890, STUB_NVN_BUF_ADDR),
        ):
            slot_va = struct.unpack_from("<Q", self.main_img, got_va - MAIN_BASE)[0]
            self.write_both(slot_va, struct.pack("<Q", stub_va))

    def run_and_compare(self, guest_pc: int, c_fn_name: str, args_x: list,
                        mem_check_ranges: list, behavior: dict, label: str):
        self.behavior = behavior
        self.uc_log = []
        self.c_log = []

        # Clean stack region identically in both VMs
        sp_init = STACK_BASE + STACK_SIZE - 0x200
        self.write_both(STACK_BASE, b"\xA5" * STACK_SIZE)

        # Callee-saved canary values
        saved_vals = [0x11110000 + i for i in range(12)]
        saved_uc_regs = [
            UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
            UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
            UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
        ]

        # Init Unicorn
        self.uc.reg_write(UC_ARM64_REG_SP, sp_init)
        for i, r in enumerate([UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2,
                               UC_ARM64_REG_X3, UC_ARM64_REG_X4, UC_ARM64_REG_X5,
                               UC_ARM64_REG_X6, UC_ARM64_REG_X7]):
            self.uc.reg_write(r, args_x[i] if i < len(args_x) else 0)
        for reg, val in zip(saved_uc_regs[:-1], saved_vals[:-1]):
            self.uc.reg_write(reg, val)
        self.uc.reg_write(UC_ARM64_REG_X30, RET_LR)

        self.uc.emu_start(guest_pc, RET_LR)

        # Init C Cpu
        cpu = Cpu()
        cpu.mem = self.c_arena_ptr
        cpu.sp = sp_init
        for i, v in enumerate(args_x):
            cpu.x[i] = v
        for idx, val in zip(range(19, 30), saved_vals[:-1]):
            cpu.x[idx] = val
        cpu.x[30] = RET_LR

        getattr(self.lib, c_fn_name)(ctypes.byref(cpu))

        # 1. Check SP & callee-saved registers
        uc_sp = self.uc.reg_read(UC_ARM64_REG_SP)
        assert uc_sp == sp_init and cpu.sp == sp_init, \
            f"[{label}] SP mismatch: uc=0x{uc_sp:x} c=0x{cpu.sp:x} init=0x{sp_init:x}"
        for idx, reg in zip(range(19, 31), saved_uc_regs):
            uv = self.uc.reg_read(reg)
            cv = int(cpu.x[idx])
            assert uv == cv, f"[{label}] x[{idx}] mismatch: uc=0x{uv:x} c=0x{cv:x}"

        # 2. Check subcall logs
        if self.uc_log != self.c_log:
            print(f"FAIL [{label}] subcall log mismatch! uc_len={len(self.uc_log)} c_len={len(self.c_log)}")
            for i in range(max(len(self.uc_log), len(self.c_log))):
                u = self.uc_log[i] if i < len(self.uc_log) else None
                c = self.c_log[i] if i < len(self.c_log) else None
                if u != c:
                    print(f"  First diff at call #{i}:")
                    if u and c and len(u) == len(c) and u[0] == c[0]:
                        for fi in range(len(u)):
                            if u[fi] != c[fi]:
                                if isinstance(u[fi], bytes):
                                    diffs = [(b, u[fi][b], c[fi][b]) for b in range(len(u[fi])) if u[fi][b] != c[fi][b]]
                                    print(f"    field {fi} ({u[0]}): {len(diffs)} byte diffs, first 12: {[(hex(o), hex(a), hex(b)) for o,a,b in diffs[:12]]}")
                                else:
                                    print(f"    field {fi} ({u[0]}): uc={u[fi]!r} c={c[fi]!r}")
                    else:
                        print(f"    uc={u[:4] if u else None}")
                        print(f"    c ={c[:4] if c else None}")
                    break
            raise AssertionError(f"Subcall log mismatch in {label}")

        # 3. Check memory ranges byte-for-byte
        for va, sz, rname in mem_check_ranges:
            ub = self.read_uc(va, sz)
            cb = self.read_c(va, sz)
            if ub != cb:
                diffs = [(o, ub[o], cb[o]) for o in range(sz) if ub[o] != cb[o]]
                print(f"FAIL [{label}] memory mismatch in {rname} @ 0x{va:x} ({len(diffs)} bytes):")
                for o, a, b in diffs[:16]:
                    print(f"  +0x{o:03x}: uc=0x{a:02x} c=0x{b:02x}")
                raise AssertionError(f"Memory mismatch in {label} ({rname})")


def test_02adbfb0(runner: DualRunner) -> int:
    print("[1/4] Testing 0x02adbfb0 (setOcclusionQuery)...")
    n = 0
    ctx_va  = HEAP_BASE + 0x0000
    dctx_va = HEAP_BASE + 0x1000
    q1_va   = HEAP_BASE + 0x2000
    q2_va   = HEAP_BASE + 0x2100

    rng = random.Random(20260001)
    cases = [
        # (cur_q, new_q, view_idx, q_mask, q_slot)
        (0, 0, 0, 0xFFFF, 0),
        (q1_va, q1_va, 0, 0xFFFF, 0),
        (0, q1_va, 0, 0x0001, 3),
        (0, q1_va, 0, 0xFFFE, 3),
        (q1_va, 0, 5, 0xFFFF, 7),
        (q1_va, q2_va, 7, 1 << 7, 12),
        (q1_va, q2_va, 7, ~(1 << 7) & 0xFFFF, 12),
        (0, q1_va, 15, 0x8000, 255),
        (0, q1_va, 16, 0xFFFF, 1),   # bit 16 exceeds u16 mask -> always 0!
        (0, q1_va, 32, 0x0001, 4),   # shift wraps mod 32 -> bit 0!
    ]
    for _ in range(30):
        cur_q = rng.choice([0, q1_va, q2_va])
        new_q = rng.choice([0, q1_va, q2_va])
        cases.append((cur_q, new_q, rng.randint(0, 40), rng.randint(0, 0xFFFF), rng.randint(0, 255)))

    for idx, (cur_q, new_q, view_idx, q_mask, q_slot) in enumerate(cases):
        ctx = bytearray(0x270)
        struct.pack_into("<Q", ctx, 0x18, dctx_va)
        ctx[0x20] = view_idx & 0xFF
        struct.pack_into("<Q", ctx, 0x1b8, cur_q)
        runner.write_both(ctx_va, bytes(ctx))

        dctx = bytearray(0x100)
        struct.pack_into("<Q", dctx, 0xc0, 0xCAFE0000 + idx)
        runner.write_both(dctx_va, bytes(dctx))

        for qv in (q1_va, q2_va):
            q = bytearray(0x40)
            q[0x08] = q_slot
            struct.pack_into("<H", q, 0x0a, q_mask)
            runner.write_both(qv, bytes(q))

        beh = {"buf_addrs": {q1_va + 0x10: 0x112233440000, q2_va + 0x10: 0x556677880000}}
        runner.run_and_compare(
            0x02adbfb0, "hle_game_02adbfb0", [ctx_va, new_q],
            [(ctx_va, 0x270, "ctx")], beh, f"02adbfb0_case_{idx}"
        )
        n += 1
    print(f"  PASS: {n} cases for 0x02adbfb0")
    return n


def test_02adc100(runner: DualRunner) -> int:
    print("[2/4] Testing 0x02adc100 (applyRenderMode)...")
    n = 0
    ctx_va  = HEAP_BASE + 0x0000
    dctx_va = HEAP_BASE + 0x1000
    rng = random.Random(20260002)

    # Exhaustive sweep over all 64 (flags22 | flags31) values + key flag combos
    for combo in range(64):
        f22 = combo & rng.randint(0, 63)
        f31 = combo ^ f22
        if (f22 | f31) != combo:
            f22, f31 = combo, 0
        for occ in (0, 0x12345678):
            ctx = bytearray(rng.randbytes(0x270))
            ctx[0x02] = combo & 1                  # bit 0 skips GraphicsContext::apply
            struct.pack_into("<Q", ctx, 0x18, dctx_va)
            ctx[0x22] = f22
            ctx[0x31] = f31
            ctx[0x37] = 0x04 if (combo & 2) else 0x00
            struct.pack_into("<Q", ctx, 0x1b8, occ)
            runner.write_both(ctx_va, bytes(ctx))

            dctx = bytearray(0x100)
            struct.pack_into("<Q", dctx, 0xc0, 0xBEEF0000 + combo)
            runner.write_both(dctx_va, bytes(dctx))

            runner.run_and_compare(
                0x02adc100, "hle_game_02adc100", [ctx_va],
                [(ctx_va, 0x270, "ctx")], {}, f"02adc100_c{combo}_occ{int(occ!=0)}"
            )
            n += 1
    print(f"  PASS: {n} cases for 0x02adc100")
    return n


def test_02adc220(runner: DualRunner) -> int:
    print("[3/4] Testing 0x02adc220 (applyMaterialState)...")
    n = 0
    ctx_va   = HEAP_BASE + 0x0000
    dctx_va  = HEAP_BASE + 0x1000
    scene_va = HEAP_BASE + 0x2000
    vtbl_va  = HEAP_BASE + 0x3000
    f_va     = HEAP_BASE + 0x3100

    # Scene callback vtable at vtbl_va: [+0x00] = RUN, [+0x10] = EN
    vt = bytearray(0x20)
    struct.pack_into("<Q", vt, 0x00, STUB_SCENE_CB_RUN)
    struct.pack_into("<Q", vt, 0x10, STUB_SCENE_CB_EN)
    runner.write_both(vtbl_va, bytes(vt))

    rng = random.Random(20260003)

    # Structured matrix covering every branch + 60 random fuzz cases
    configs = []
    for mode in range(8):
        for bit7 in (0, 0x80):
            for pass_t in (0, 4, 5, 9):
                configs.append((
                    mode | bit7 | (0x40 if (mode == 3) else 0),
                    pass_t,
                    rng.choice([0, 2, 0x400, 0x800, 0x1000, 0x20000, 0x40000, 0x400000, 0x461c02]),
                    rng.choice([0, 0xFFFFFFFF]),
                    rng.choice([0, 1, 2]),
                    rng.choice([0, 1]),
                ))
    for _ in range(60):
        configs.append((
            rng.randint(0, 255),
            rng.choice([0, 1, 2, 3, 4, 5, 6, 7, 8, 9]),
            rng.getrandbits(24),
            rng.choice([0, 0x0F0F0F0F, 0xFFFFFFFF]),
            rng.choice([0, 1, 2, 3]),
            rng.choice([0, 1]),
        ))

    for idx, (flag_b, pass_t, ctx_flags, col_1fc, mode33, sc_en) in enumerate(configs):
        scene = bytearray(0x400)
        scene[0x0b] = idx & 3
        for pi in range(8):
            struct.pack_into("<II", scene, 0x2d0 + pi * 8, 0x3f800000 + pi, 0x40000000 + pi)
        struct.pack_into("<Q", scene, 0x360, vtbl_va)
        runner.write_both(scene_va, bytes(scene))

        ctx = bytearray(rng.randbytes(0x270))
        struct.pack_into("<I", ctx, 0x00, ctx_flags)
        ctx[0x02] = (idx & 1) if (idx % 7 == 0) else 0
        struct.pack_into("<Q", ctx, 0x10, scene_va)
        struct.pack_into("<Q", ctx, 0x18, dctx_va)
        ctx[0x21] = pass_t
        ctx[0x30] = rng.choice([0, 1, 2, 3, 4, 5, 8])
        ctx[0x33] = mode33
        ctx[0x35] = 0xAA
        struct.pack_into("<H", ctx, 0x36, rng.choice([0, 0x40, 0x52, 0xFFFF]))
        struct.pack_into("<I", ctx, 0x3c, 0x12345678)
        struct.pack_into("<I", ctx, 0x1a0, 0x99887766)
        struct.pack_into("<I", ctx, 0x1fc, col_1fc)
        runner.write_both(ctx_va, bytes(ctx))

        runner.write_both(f_va, bytes([flag_b]))
        beh = {
            "scene_cb_en": sc_en,
            "scene_cb_mutate_gc": (idx % 5 == 0),
            "check_exact_scene_cb_va": True,
        }
        runner.run_and_compare(
            0x02adc220, "hle_game_02adc220", [ctx_va, f_va],
            [(ctx_va, 0x270, "ctx")], beh, f"02adc220_case_{idx}"
        )
        n += 1
    print(f"  PASS: {n} cases for 0x02adc220")
    return n


def test_02adea80(runner: DualRunner) -> int:
    print("[4/4] Testing 0x02adea80 (ModelScene::draw) across ALL 32 kernel indices (0..31)...")
    n = 0
    rng = random.Random(20260004)

    # Fixed heap layout
    scene_va     = HEAP_BASE + 0x00000
    views_va     = HEAP_BASE + 0x01000   # 4 views * 0x410 = 0x1040
    dctx_va      = HEAP_BASE + 0x03000
    arg_va       = HEAP_BASE + 0x04000
    list_va      = HEAP_BASE + 0x05000
    items_arr_va = HEAP_BASE + 0x05100   # up to 16 item pointers
    items_va     = HEAP_BASE + 0x05200   # 16 items * 0x40
    models_va    = HEAP_BASE + 0x06000   # 16 models * 0x40
    qholders_va  = HEAP_BASE + 0x07000   # 16 qholders * 0x40
    queries_va   = HEAP_BASE + 0x08000   # 4 occlusion queries * 0x40
    ring_va      = HEAP_BASE + 0x09000   # per-core UBO ring (4 cores * 0x30 + 0x40)
    sc_vtbl_va   = HEAP_BASE + 0x0A000
    dr_vtbl_va   = HEAP_BASE + 0x0A100
    mdl_vtbl_va  = HEAP_BASE + 0x0A200

    # Wire global GOT pointers used by 0x02adea80:
    # 0x0431a7b0 -> ring_ptr_slot -> ring_va
    # 0x042d2198 -> tls_slot_va   -> slot = 3
    # 0x0430dda0 -> drv_ptr_slot  -> 0x0640B000
    ring_slot_va = struct.unpack_from("<Q", runner.main_img, 0x0431a7b0 - MAIN_BASE)[0]
    tls_slot_va  = struct.unpack_from("<Q", runner.main_img, 0x042d2198 - MAIN_BASE)[0]
    drv_slot_va  = struct.unpack_from("<Q", runner.main_img, 0x0430dda0 - MAIN_BASE)[0]
    runner.write_both(ring_slot_va, struct.pack("<Q", ring_va))
    runner.write_both(tls_slot_va,  struct.pack("<I", 3))
    runner.write_both(drv_slot_va,  struct.pack("<Q", HEAP_BASE + 0x0B000))

    # Populate per-core ring entries for cores 0..3
    ring = bytearray(0x200)
    for core in range(4):
        base = core * 0x30
        struct.pack_into("<I", ring, base + 0x18, 0x2000 + core * 0x100)
        struct.pack_into("<I", ring, base + 0x20, 0x0400 + core * 0x40)
        struct.pack_into("<Q", ring, base + 0x20, 0x06450000 + core * 0x1000)
        # Note: 0x02ac4330 reads u64 at +0x20; 0x02ac43e0 reads u32 at +0x18, +0x20, +0x28!
        struct.pack_into("<I", ring, base + 0x28, 0x0100 + core * 0x10)
    runner.write_both(ring_va, bytes(ring))

    # Populate vtables
    sc_vt = bytearray(0x20)
    struct.pack_into("<Q", sc_vt, 0x00, STUB_SCENE_CB_RUN)
    struct.pack_into("<Q", sc_vt, 0x10, STUB_SCENE_CB_EN)
    runner.write_both(sc_vtbl_va, bytes(sc_vt))

    dr_vt = bytearray(0x20)
    struct.pack_into("<Q", dr_vt, 0x00, STUB_DRAW_CB_RUN)
    struct.pack_into("<Q", dr_vt, 0x10, STUB_DRAW_CB_EN)
    runner.write_both(dr_vtbl_va, bytes(dr_vt))

    mdl_vt = bytearray(0x80)
    struct.pack_into("<Q", mdl_vt, 0x68, STUB_MODEL_DRAW)
    runner.write_both(mdl_vtbl_va, bytes(mdl_vt))

    # Populate 4 occlusion queries (q0: bit 0 set, q1: bit 1 set, q2: all bits clear, q3: all bits set)
    q_masks = [0x0001, 0x0002, 0x0000, 0xFFFF]
    buf_addrs = {}
    for qi in range(4):
        qv = queries_va + qi * 0x40
        qb = bytearray(0x40)
        qb[0x08] = (qi + 1) * 3
        struct.pack_into("<H", qb, 0x0a, q_masks[qi])
        runner.write_both(qv, bytes(qb))
        buf_addrs[qv + 0x10] = 0x700000000 + qi * 0x10000

    def run_draw_case(label: str, *, count: int, list_mask: int, arg_mask: int,
                      scene_flags_a: int, scene_mode: int, scene_0d: int,
                      view_idx: int, pass_type: int, arg28: int, submesh_filter: int,
                      draw_cb_en: int, scene_cb_en: int, tls_val: int, core_num: int,
                      items_spec: list):
        nonlocal n
        # Setup views (4 * 0x410)
        views = bytearray(4 * 0x410)
        for vi in range(4):
            views[vi * 0x410 + 0x409] = 0x20
        runner.write_both(views_va, bytes(views))

        # Setup scene
        scene = bytearray(0x380)
        scene[0x08] = view_idx & 3   # ctx+0x20 occlusion bit index
        scene[0x09] = scene_mode
        scene[0x0a] = scene_flags_a
        scene[0x0b] = 2
        scene[0x0d] = scene_0d & 0xFF
        struct.pack_into("<I", scene, 0x10, 4)          # view count
        struct.pack_into("<Q", scene, 0x18, views_va)   # view array
        for bi in range(0xe8):
            scene[0x20 + bi] = (bi * 7 + 3) & 0xFF
        for pi in range(8):
            struct.pack_into("<II", scene, 0x2d0 + pi * 8, 0x3f800000 + pi, 0x40400000 + pi)
        struct.pack_into("<ffff", scene, 0x344, 0.75, 0.5, 0.25, 0.8)
        struct.pack_into("<ff", scene, 0x354, 2.5, 4.0)
        struct.pack_into("<Q", scene, 0x360, sc_vtbl_va)
        runner.write_both(scene_va, bytes(scene))

        # Setup draw_ctx
        dctx = bytearray(0x100)
        struct.pack_into("<Q", dctx, 0xc0, 0xDEADBEEF0000 + n)
        runner.write_both(dctx_va, bytes(dctx))

        # Setup items + models + qholders
        items_arr = bytearray(max(len(items_spec), 1) * 8)
        items_mem = bytearray(max(len(items_spec), 1) * 0x40)
        models_mem = bytearray(max(len(items_spec), 1) * 0x40)
        qholders_mem = bytearray(max(len(items_spec), 1) * 0x40)
        for ii, spec in enumerate(items_spec):
            iv = items_va + ii * 0x40
            mv = models_va + ii * 0x40
            qv_h = qholders_va + ii * 0x40
            struct.pack_into("<Q", items_arr, ii * 8, iv)
            struct.pack_into("<Q", items_mem, ii * 0x40 + 0x00, mv)
            struct.pack_into("<I", items_mem, ii * 0x40 + 0x08, spec["mask"])
            items_mem[ii * 0x40 + 0x14] = spec["f14"]
            items_mem[ii * 0x40 + 0x15] = spec["f15"]
            struct.pack_into("<H", items_mem, ii * 0x40 + 0x16, spec["submesh"])
            struct.pack_into("<Q", models_mem, ii * 0x40 + 0x00, mdl_vtbl_va)
            struct.pack_into("<Q", models_mem, ii * 0x40 + 0x08, qv_h)
            q_idx = spec.get("q_idx", -1)
            q_ptr = (queries_va + q_idx * 0x40) if q_idx >= 0 else 0
            struct.pack_into("<Q", qholders_mem, ii * 0x40 + 0x20, q_ptr)
        runner.write_both(items_arr_va, bytes(items_arr))
        runner.write_both(items_va, bytes(items_mem))
        runner.write_both(models_va, bytes(models_mem))
        runner.write_both(qholders_va, bytes(qholders_mem))

        # Setup list
        lst = bytearray(0x50)
        struct.pack_into("<I", lst, 0x1c, list_mask)
        struct.pack_into("<Q", lst, 0x28, items_arr_va)
        struct.pack_into("<i", lst, 0x3c, count)
        runner.write_both(list_va, bytes(lst))

        # Setup DrawArg
        arg = bytearray(0x60)
        struct.pack_into("<Q", arg, 0x10, list_va)
        struct.pack_into("<I", arg, 0x18, arg_mask)
        struct.pack_into("<I", arg, 0x1c, 0x11223344)
        struct.pack_into("<I", arg, 0x20, pass_type)
        struct.pack_into("<I", arg, 0x24, view_idx)
        struct.pack_into("<I", arg, 0x28, arg28)
        struct.pack_into("<I", arg, 0x2c, submesh_filter)
        struct.pack_into("<I", arg, 0x30, 0x0F0F0F0F)
        struct.pack_into("<I", arg, 0x34, 0x55)
        struct.pack_into("<I", arg, 0x38, 0x778899AA)
        struct.pack_into("<I", arg, 0x3c, 0x03)
        struct.pack_into("<I", arg, 0x40, 0x42424242)
        struct.pack_into("<I", arg, 0x44, 0x01)
        struct.pack_into("<Q", arg, 0x48, dr_vtbl_va)
        runner.write_both(arg_va, bytes(arg))

        beh = {
            "buf_addrs": buf_addrs,
            "draw_cb_en": draw_cb_en,
            "scene_cb_en": scene_cb_en,
            "tls_val": tls_val,
            "core_num": core_num,
        }
        mem_checks = [
            (scene_va, 0x380, "scene"),
            (views_va, 4 * 0x410, "views"),
            (items_va, max(len(items_spec), 1) * 0x40, "items"),
        ]
        runner.run_and_compare(
            0x02adea80, "hle_game_02adea80", [scene_va, dctx_va, arg_va],
            mem_checks, beh, label
        )
        n += 1

    # A. Early-out tests
    run_draw_case("early_count0", count=0, list_mask=0xF, arg_mask=0xF, scene_flags_a=1,
                  scene_mode=0, scene_0d=0xff, view_idx=0, pass_type=0, arg28=0,
                  submesh_filter=0xffff, draw_cb_en=1, scene_cb_en=1, tls_val=1, core_num=0,
                  items_spec=[])
    run_draw_case("early_count_neg", count=-3, list_mask=0xF, arg_mask=0xF, scene_flags_a=1,
                  scene_mode=0, scene_0d=0xff, view_idx=0, pass_type=0, arg28=0,
                  submesh_filter=0xffff, draw_cb_en=1, scene_cb_en=1, tls_val=1, core_num=0,
                  items_spec=[])
    run_draw_case("early_mask_zero", count=2, list_mask=0x0F, arg_mask=0xF0, scene_flags_a=1,
                  scene_mode=0, scene_0d=0xff, view_idx=0, pass_type=0, arg28=0,
                  submesh_filter=0xffff, draw_cb_en=1, scene_cb_en=1, tls_val=1, core_num=0,
                  items_spec=[])
    run_draw_case("early_scene_skip_bit1", count=2, list_mask=0xFF, arg_mask=0xFF, scene_flags_a=0x03,
                  scene_mode=0, scene_0d=0xff, view_idx=0, pass_type=0, arg28=0,
                  submesh_filter=0xffff, draw_cb_en=1, scene_cb_en=1, tls_val=1, core_num=0,
                  items_spec=[])

    # B. ALL 32 dispatch table indices (k_idx = 0..31) with rich multi-model lists!
    # Verify mapping:
    #   bit 0: draw_cb_en
    #   bit 1: (arg28 & 0x800000) or ((arg28 & 0x1000000) and view_idx == sxtb(scene_0d))
    #   bit 2: submesh_filter != 0xffff
    #   bit 3: (arg28 & 0x1)
    #   bit 4: (arg28 & 0x40)
    rich_items = [
        {"mask": 0x01, "f14": 0x00, "f15": (0 << 2) | (1 << 4),        "submesh": 7, "q_idx": 0},
        {"mask": 0x00, "f14": 0x02, "f15": (1 << 2) | (2 << 4),        "submesh": 7, "q_idx": 1},  # mask-culled
        {"mask": 0x01, "f14": 0x02, "f15": (0 << 2) | (3 << 4) | 0x80, "submesh": 9, "q_idx": 1},  # submesh-culled when bit2=1
        {"mask": 0x01, "f14": 0x02, "f15": (0 << 2) | (4 << 4),        "submesh": 7, "q_idx": 0},  # same mode, new f14, repeat q0
        {"mask": 0x01, "f14": 0x02, "f15": (0 << 2) | (5 << 4) | 0x80, "submesh": 7, "q_idx": 2},  # repeat mode & f14, q2 (bit clear -> NULL)
        {"mask": 0x01, "f14": 0x46, "f15": (2 << 2) | (6 << 4),        "submesh": 7, "q_idx": 3},  # new mode & f14, q3 (bit set)
        {"mask": 0x01, "f14": 0x84, "f15": (1 << 2) | (7 << 4) | 0x80, "submesh": 7, "q_idx": -1}, # mode=1, q=NULL
        {"mask": 0x01, "f14": 0x03, "f15": (3 << 2) | (0 << 4),        "submesh": 7, "q_idx": 3},  # leaves q3 open -> tests 0x02adbf60!
    ]

    for k_idx in range(32):
        b0 = (k_idx >> 0) & 1
        b1 = (k_idx >> 1) & 1
        b2 = (k_idx >> 2) & 1
        b3 = (k_idx >> 3) & 1
        b4 = (k_idx >> 4) & 1

        view_i = 1 if (k_idx & 1) else 0
        # Build arg28 so exact bits select k_idx
        arg28 = 0
        if b3: arg28 |= 0x1
        if b4: arg28 |= 0x40
        if b1:
            # Alternate between 0x800000 path and 0x1000000+view_match path!
            if (k_idx & 4) == 0:
                arg28 |= 0x800000
                s0d = 0xFF
            else:
                arg28 |= 0x1000000
                s0d = view_i
        else:
            s0d = view_i ^ 2  # mismatch with view_i
        submesh_f = 7 if b2 else 0xFFFF

        # Also vary scene_mode, pass_type, scene_cb_en, tls_val across the 32 indices!
        pass_types = [0, 1, 2, 4, 5, 7, 9]
        extra_flags = [0, 0x200, 0x800, 0x2000, 0x4000, 0x8000, 0x100000, 0x400000]
        arg28 |= extra_flags[k_idx % len(extra_flags)]

        before_hits = set(runner.hit_kernels)
        run_draw_case(
            f"k_{k_idx:02d}_b{k_idx:05b}_multi",
            count=len(rich_items),
            list_mask=0xFF,
            arg_mask=0x01,
            scene_flags_a=0x01 | (0x04 if (k_idx & 2) else 0) | (0x08 if (k_idx & 8) else 0),
            scene_mode=k_idx % 3,
            scene_0d=s0d,
            view_idx=view_i,
            pass_type=pass_types[k_idx % len(pass_types)],
            arg28=arg28,
            submesh_filter=submesh_f,
            draw_cb_en=b0,
            scene_cb_en=(k_idx >> 1) & 1,
            tls_val=0 if (k_idx % 4 == 0) else ((k_idx % 3) + 1),
            core_num=k_idx % 3,
            items_spec=rich_items,
        )
        assert k_idx in (runner.hit_kernels - before_hits), \
            f"Test case for k_idx={k_idx} did not execute real ARM64 kernel {k_idx}!"

    # C. Edge cases: 1 model, all-culled list (count > 0 but 0 drawn), negative sxtb scene_0d, view_idx == 0xff
    run_draw_case("edge_1_model_k31", count=1, list_mask=0x1, arg_mask=0x1, scene_flags_a=0x0D,
                  scene_mode=2, scene_0d=0xFF, view_idx=0, pass_type=7,
                  arg28=0x800041, submesh_filter=7, draw_cb_en=1, scene_cb_en=1,
                  tls_val=2, core_num=0, items_spec=[rich_items[0]])
    run_draw_case("edge_all_culled_k01", count=2, list_mask=0x3, arg_mask=0x2, scene_flags_a=0x01,
                  scene_mode=1, scene_0d=0x00, view_idx=0, pass_type=0,
                  arg28=0x000000, submesh_filter=0xFFFF, draw_cb_en=1, scene_cb_en=1,
                  tls_val=0, core_num=2, items_spec=[rich_items[0], rich_items[1]])
    run_draw_case("edge_sxtb_neg_view", count=2, list_mask=0x1, arg_mask=0x1, scene_flags_a=0x01,
                  scene_mode=0, scene_0d=0xFE, view_idx=0xFFFFFFFE, pass_type=0,
                  arg28=0x1000000, submesh_filter=0xFFFF, draw_cb_en=0, scene_cb_en=0,
                  tls_val=1, core_num=0, items_spec=[rich_items[0], rich_items[3]])
    run_draw_case("edge_view_0xff_skip_02adc070", count=2, list_mask=0x1, arg_mask=0x1, scene_flags_a=0x01,
                  scene_mode=0, scene_0d=0xFF, view_idx=0xFF, pass_type=0,
                  arg28=0x0, submesh_filter=0xFFFF, draw_cb_en=0, scene_cb_en=0,
                  tls_val=1, core_num=0, items_spec=[rich_items[0], rich_items[3]])

    # D. Random fuzzing (32 more randomized cases across all 32 kernel bits!)
    for fi in range(32):
        cnt = rng.randint(1, 10)
        f_items = []
        for _ in range(cnt):
            f_items.append({
                "mask": rng.choice([0, 1, 2, 3, 0xFF]),
                "f14": rng.randint(0, 255),
                "f15": rng.randint(0, 255),
                "submesh": rng.choice([0, 7, 9, 42]),
                "q_idx": rng.choice([-1, 0, 1, 2, 3]),
            })
        run_draw_case(
            f"fuzz_{fi:02d}",
            count=cnt,
            list_mask=0xFF,
            arg_mask=rng.choice([1, 2, 3]),
            scene_flags_a=rng.choice([0, 1, 4, 5, 8, 9, 0xD]),
            scene_mode=rng.randint(0, 2),
            scene_0d=rng.choice([0, 1, 2, 0xFF]),
            view_idx=rng.randint(0, 3),
            pass_type=rng.choice([0, 1, 2, 3, 4, 5, 7, 9]),
            arg28=rng.getrandbits(25),
            submesh_filter=rng.choice([7, 9, 0xFFFF]),
            draw_cb_en=rng.randint(0, 1),
            scene_cb_en=rng.randint(0, 1),
            tls_val=rng.choice([0, 1, 2, 3]),
            core_num=rng.randint(0, 2),
            items_spec=f_items,
        )

    assert len(runner.hit_kernels) == 32, \
        f"Expected all 32 real ARM64 kernels executed, got {len(runner.hit_kernels)}: missing {sorted(set(range(32)) - runner.hit_kernels)}"
    print(f"  PASS: {n} cases for 0x02adea80 (ALL 32/32 real ARM64 kernels 0x02ae1140..0x02ae39e0 executed & verified!)")
    return n


def main():
    tmp, lib = build_c_lib()
    try:
        main_img = load_main_image()
        runner = DualRunner(main_img, lib)
        runner.setup_nvn_globals()

        total = 0
        total += test_02adbfb0(runner)
        total += test_02adc100(runner)
        total += test_02adc220(runner)
        total += test_02adea80(runner)
        print(f"\nALL TESTS PASSED: {total}/{total} Unicorn AArch64 differential cases (0 mismatches!)")
    finally:
        tmp.cleanup()


if __name__ == "__main__":
    main()
