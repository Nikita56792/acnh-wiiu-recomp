#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C bit-exact differential test suite for runtime/hle/game_hot_hle_t12_nvn.c.

Compiles runtime/hle/game_hot_hle_t12_nvn.c on the host (with -DGAME_HOT_HLE_STANDALONE using the real
runtime/include/cpu.h and guest_mem.h) and runs Unicorn UC_ARCH_ARM64 directly on the actual ACNH v1.0.0
`main` NSO bytes across targeted edge-case + randomized fuzz inputs for EVERY Tier-12 NVN bridge HLE:
  1. 0x029d03f0: agl::RenderBuffer::bind (inlined 0x029c3560, 0x029cc5a0, 0x029ca200, 0x029ca240/0x029ca4a0, 0x029ca210)
  2. 0x029ca700: agl::driver::NVNtexture_::activate (GetTextureHandle + 4-stage BindTexture + inlined 0x029c3690/0x029c35e0/0x029ca6e0)
  3. 0x029d9dc0: agl::TextureSampler::activate (early-out, dirty sync, spin-wait, inlined 0x029ca700)
  4. 0x01661000: 4-stage UBO binder (inlined LUT {0,1,2,5}, inlined 0x029dad40 + custom vtable fallback)
  5. 0x0166d670: Field prop/model draw-list submission loop (hoisted 0x029dad00 align + custom vtable fallback, 0x029d9dc0, 0x01661000, CallCommands vs 0x02953320)
  6. 0x029a6380: sead::GraphicsContext::apply (all 36 blr NVN state & cmdbuf calls, exact stack state objects & float bits)
"""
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
    UC_ARM64_REG_SP, UC_ARM64_REG_V0, UC_ARM64_REG_V1, UC_ARM64_REG_V2,
    UC_ARM64_REG_CPACR_EL1,
)

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "recomp"))
from nso import Nso, R_AARCH64_RELATIVE

DEFAULT_MAIN_NSO = ROOT / "build" / "title" / "content" / "exefs" / "main"
FALLBACK_MAIN_NSO = Path(
    "../game/decrypted/"
    "bd68bf29c8500e9c88ca844e1a6f77e8/0/main"
)

MAIN_BASE  = 0x01000000
RET_LR     = 0x00800000
STUB_BASE  = 0x00810000
STACK_BASE = 0x06300000
STACK_SIZE = 0x00020000
HEAP_BASE  = 0x06400000
HEAP_SIZE  = 0x00400000
ARENA_SIZE = 0x06900000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

# Exact relocated BSS addresses for every NVN function pointer slot used by the 6 functions
NVN_SLOTS = {
    "nvnTextureViewSetFormat":                   0x04a723d0,
    "nvnCommandBufferSetRenderTargets":          0x04a72c28,
    "nvnCommandBufferSetRenderEnable":           0x04a72c18,
    "nvnDeviceGetTextureHandle":                 0x04a71e30,
    "nvnCommandBufferBindTexture":               0x04a729f8,
    "nvnCommandBufferBarrier":                   0x04a72c60,
    "nvnCommandBufferBindUniformBuffer":         0x04a729c8,
    "nvnCommandBufferCallCommands":              0x04a72960,
    "nvnBlendStateSetDefaults":                  0x04a72660,
    "nvnColorStateSetDefaults":                  0x04a726d8,
    "nvnBlendStateSetBlendTarget":               0x04a72668,
    "nvnBlendStateSetBlendFunc":                 0x04a72670,
    "nvnBlendStateSetBlendEquation":             0x04a72678,
    "nvnCommandBufferBindBlendState":            0x04a72970,
    "nvnColorStateSetBlendEnable":               0x04a726e0,
    "nvnColorStateSetLogicOp":                   0x04a726e8,
    "nvnCommandBufferBindColorState":            0x04a72980,
    "nvnCommandBufferSetBlendColor":             0x04a72b60,
    "nvnChannelMaskStateSetChannelMask":         0x04a72718,
    "nvnCommandBufferBindChannelMaskState":      0x04a72978,
    "nvnDepthStencilStateSetDepthTestEnable":    0x04a72830,
    "nvnDepthStencilStateSetDepthWriteEnable":   0x04a72838,
    "nvnDepthStencilStateSetDepthFunc":          0x04a72840,
    "nvnDepthStencilStateSetStencilTestEnable":  0x04a72848,
    "nvnDepthStencilStateSetStencilFunc":        0x04a72850,
    "nvnDepthStencilStateSetStencilOp":          0x04a72858,
    "nvnCommandBufferBindDepthStencilState":     0x04a72998,
    "nvnCommandBufferSetStencilValueMask":       0x04a72b48,
    "nvnCommandBufferSetStencilMask":            0x04a72b50,
    "nvnCommandBufferSetStencilRef":             0x04a72b58,
    "nvnPolygonStateSetCullFace":                0x04a727e8,
    "nvnPolygonStateSetFrontFace":               0x04a727f0,
    "nvnPolygonStateSetPolygonMode":             0x04a727f8,
    "nvnPolygonStateSetPolygonOffsetEnables":    0x04a72800,
    "nvnCommandBufferBindPolygonState":          0x04a72990,
    "nvnCommandBufferSetPolygonOffsetClamp":     0x04a72b78,
    "nvnCommandBufferSetDepthClamp":             0x04a72b98,
}

# Global singletons in main BSS
BSS_TICK_FREQ   = 0x04a73800  # GOT 0x042d1150
BSS_AGL_DRIVER  = 0x04a73a00  # GOT 0x0430dda0
BSS_DEV_MGR     = 0x04a73750  # GOT 0x042e7ad8

# Standard agl::UniformBlock vtable
STD_UBO_VTABLE  = 0x041a7eb8  # [+0x20]=0x029dad00, [+0x40]=0x029dad40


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
#include "guest_mem.h"
#include "game_hot_hle_t12_nvn.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) {
    g_cb = cb;
}

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_entry_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_t12_nvn_entries(&n);
    return n;
}

uint32_t test_entry_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t12_nvn_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t12_nvn_entries(&n);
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


def compile_hle_lib(tmpdir: Path) -> ctypes.CDLL:
    harness_c = tmpdir / "harness.c"
    harness_c.write_text(HARNESS_C)
    so_path = tmpdir / "libt12nvn.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t12_nvn.c"),
        str(harness_c),
        "-o", str(so_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"Host compile failed:\n{res.stdout}\n{res.stderr}")
    lib = ctypes.CDLL(str(so_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    lib.test_entry_count.restype = ctypes.c_uint32
    lib.test_entry_pc.argtypes = [ctypes.c_uint32]
    lib.test_entry_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    return lib


def load_main_image() -> bytes:
    path = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    nso = Nso(str(path))
    img = bytearray(nso.image)
    for off, rtype, _sym, addend in nso.relocs:
        if rtype == R_AARCH64_RELATIVE and off + 8 <= len(img):
            struct.pack_into("<Q", img, off, MAIN_BASE + addend)
    return bytes(img)


class DualRunner:
    """Runs identical initial state through Unicorn ARM64 and host C HLE and diffs every detail."""

    def __init__(self, lib: ctypes.CDLL, main_img: bytes):
        self.lib = lib
        self.main_img = main_img
        self.main_size = (len(main_img) + 0xFFF) & ~0xFFF

        # Allocate stable stub addresses for all NVN procs + extra synthetic stubs
        self.nvn_stub_va = {}
        self.stub_va_to_name = {}
        next_va = STUB_BASE
        for name in sorted(NVN_SLOTS.keys()):
            self.nvn_stub_va[name] = next_va
            self.stub_va_to_name[next_va] = name
            next_va += 0x10
        # Extra stubs for synthetic callbacks (vtable methods, custom align, custom bind, etc.)
        self.custom_stub_vas = {}
        for cname in [
            "rt_dirty_cb", "custom_ubo_bind", "custom_ubo_align",
            "sleep_029a2f90", "tex_dirty_029d9eb0", "draw_slow_02953320",
            "rt_color_debug_029ca240", "rt_depth_debug_029ca4a0",
        ]:
            self.custom_stub_vas[cname] = next_va
            self.stub_va_to_name[next_va] = cname
            next_va += 0x10

        # Create Unicorn instance once and map regions
        self.uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.uc.mem_map(RET_LR, 0x20000, UC_PROT_ALL)  # covers RET_LR + STUB_BASE
        self.uc.mem_write(RET_LR, ARM64_RET_INSN)
        for va in range(STUB_BASE, next_va, 0x10):
            self.uc.mem_write(va, ARM64_RET_INSN)

        self.uc.mem_map(MAIN_BASE, self.main_size, UC_PROT_ALL)
        self.uc.mem_write(MAIN_BASE, main_img)
        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        # Host C guest arena
        self.c_arena = (ctypes.c_uint8 * ARENA_SIZE)()
        self.c_base = ctypes.addressof(self.c_arena)
        ctypes.memmove(self.c_base + MAIN_BASE, main_img, len(main_img))

        # Populate NVN proc table in BOTH Unicorn and C arena
        self._init_nvn_table()

        # Active per-run stub state
        self._active_stubs = {}
        self._uc_log = []
        self._c_log = []

        # Hook code execution in Unicorn for stub dispatch
        self._uc_hook = self.uc.hook_add(UC_HOOK_CODE, self._on_uc_code)
        self._c_cb = GUEST_CALL_CB(self._on_c_call)
        self.lib.test_set_guest_callback(self._c_cb)

    def _init_nvn_table(self):
        for name, bss_va in NVN_SLOTS.items():
            va = self.nvn_stub_va[name]
            self.write_u64(bss_va, va)

    def write_bytes(self, va: int, data: bytes):
        self.uc.mem_write(va, data)
        ctypes.memmove(self.c_base + va, data, len(data))

    def write_u8(self, va: int, val: int):
        self.write_bytes(va, struct.pack("<B", val & 0xFF))

    def write_u16(self, va: int, val: int):
        self.write_bytes(va, struct.pack("<H", val & 0xFFFF))

    def write_u32(self, va: int, val: int):
        self.write_bytes(va, struct.pack("<I", val & 0xFFFFFFFF))

    def write_u64(self, va: int, val: int):
        self.write_bytes(va, struct.pack("<Q", val & 0xFFFFFFFFFFFFFFFF))

    def zero_region(self, va: int, size: int):
        self.write_bytes(va, b"\x00" * size)

    def read_uc(self, va: int, size: int) -> bytes:
        return bytes(self.uc.mem_read(va, size))

    def read_c(self, va: int, size: int) -> bytes:
        return ctypes.string_at(self.c_base + va, size)

    def _apply_nvn_side_effect(self, name: str, args, read_fn, write_fn):
        """Simulate real objects.c state mutations + capture payload snapshots so both UC and C match."""
        snap = None
        if name == "nvnDeviceGetTextureHandle":
            ret = (args[1] & 0xFFFFF) | ((args[2] & 0xFFF) << 20)
            return ret, None
        elif name == "nvnTextureViewSetFormat":
            ga = args[0]
            mask = struct.unpack("<I", read_fn(ga, 4))[0] | 4
            write_fn(ga, struct.pack("<I", mask))
            write_fn(ga + 0x0C, struct.pack("<I", args[1] & 0xFFFFFFFF))
            snap = read_fn(ga, 0x28)
        elif name == "nvnCommandBufferSetRenderTargets":
            n = min(args[1], 8)
            cols = [struct.unpack("<Q", read_fn(args[2] + i * 8, 8))[0] for i in range(n)]
            vptrs = [struct.unpack("<Q", read_fn(args[3] + i * 8, 8))[0] for i in range(n)]
            views = [read_fn(vp, 0x28) if vp else b"" for vp in vptrs]
            dview = read_fn(args[5], 0x28) if args[5] else b""
            snap = (n, cols, vptrs, views, args[4], args[5], dview)
        elif name == "nvnBlendStateSetDefaults":
            write_fn(args[0], bytes([0, 2, 1, 2, 1, 1, 1, 0]))
        elif name == "nvnBlendStateSetBlendTarget":
            write_fn(args[0] + 0, bytes([args[1] & 0xFF]))
        elif name == "nvnBlendStateSetBlendFunc":
            write_fn(args[0] + 1, bytes([args[1] & 0xFF, args[2] & 0xFF, args[3] & 0xFF, args[4] & 0xFF]))
        elif name == "nvnBlendStateSetBlendEquation":
            write_fn(args[0] + 5, bytes([args[1] & 0xFF, args[2] & 0xFF]))
        elif name == "nvnColorStateSetDefaults":
            write_fn(args[0], bytes([0, 3, 8, 0]))
        elif name == "nvnColorStateSetBlendEnable":
            m = read_fn(args[0], 1)[0]
            bit = 1 << (args[1] & 7)
            m = (m | bit) if args[2] else (m & ~bit)
            write_fn(args[0], bytes([m]))
        elif name == "nvnColorStateSetLogicOp":
            write_fn(args[0] + 1, bytes([args[1] & 0xFF]))
        elif name == "nvnChannelMaskStateSetChannelMask":
            t = args[1] & 7
            m = ((1 if args[2] else 0) | (2 if args[3] else 0) |
                 (4 if args[4] else 0) | (8 if args[5] else 0))
            v = struct.unpack("<I", read_fn(args[0], 4))[0]
            v = (v & ~(0xF << (t * 4))) | (m << (t * 4))
            write_fn(args[0], struct.pack("<I", v))
        elif name == "nvnDepthStencilStateSetDepthTestEnable":
            write_fn(args[0] + 0, bytes([args[1] & 0xFF]))
        elif name == "nvnDepthStencilStateSetDepthWriteEnable":
            write_fn(args[0] + 1, bytes([args[1] & 0xFF]))
        elif name == "nvnDepthStencilStateSetDepthFunc":
            write_fn(args[0] + 2, bytes([args[1] & 0xFF]))
        elif name == "nvnDepthStencilStateSetStencilTestEnable":
            write_fn(args[0] + 3, bytes([args[1] & 0xFF]))
        elif name == "nvnDepthStencilStateSetStencilFunc":
            d4 = read_fn(args[0] + 4, 1)[0]
            face = args[1]
            if face & 1:
                d4 = (d4 & 0xF0) | (args[2] & 0x0F)
            if face & 2:
                d4 = (d4 & 0x0F) | ((args[2] & 0x0F) << 4)
            write_fn(args[0] + 4, bytes([d4]))
        elif name == "nvnDepthStencilStateSetStencilOp":
            face = args[1]
            ops = (args[2] & 0xF) | ((args[3] & 0xF) << 4) | ((args[4] & 0xF) << 8)
            b = read_fn(args[0] + 5, 3)
            packed = b[0] | (b[1] << 8) | (b[2] << 16)
            if face & 1:
                packed = (packed & ~0xFFF) | ops
            if face & 2:
                packed = (packed & 0xFFF) | (ops << 12)
            write_fn(args[0] + 5, bytes([packed & 0xFF, (packed >> 8) & 0xFF, (packed >> 16) & 0xFF]))
        elif name == "nvnPolygonStateSetCullFace":
            write_fn(args[0] + 0, bytes([args[1] & 0xFF]))
        elif name == "nvnPolygonStateSetFrontFace":
            write_fn(args[0] + 1, bytes([args[1] & 0xFF]))
        elif name == "nvnPolygonStateSetPolygonMode":
            write_fn(args[0] + 2, bytes([args[1] & 0xFF]))
        elif name == "nvnPolygonStateSetPolygonOffsetEnables":
            write_fn(args[0] + 3, bytes([args[1] & 0xFF]))
        elif name == "nvnCommandBufferBindBlendState":
            snap = read_fn(args[1], 8)
        elif name == "nvnCommandBufferBindColorState":
            snap = read_fn(args[1], 4)
        elif name == "nvnCommandBufferBindChannelMaskState":
            snap = read_fn(args[1], 4)
        elif name == "nvnCommandBufferBindDepthStencilState":
            snap = read_fn(args[1], 8)
        elif name == "nvnCommandBufferBindPolygonState":
            snap = read_fn(args[1], 4)
        elif name == "nvnCommandBufferSetBlendColor":
            snap = read_fn(args[1], 16)
        elif name == "nvnCommandBufferCallCommands":
            snap = read_fn(args[2], 8 * min(args[1], 4)) if args[2] else b""
        return None, snap

    def _dispatch_stub(self, addr, args, v_u32, read_fn, write_fn, log_list):
        if addr in self._active_stubs:
            handler = self._active_stubs[addr]
            ret, snap = handler(args, v_u32, read_fn, write_fn)
            log_list.append((addr, args, v_u32, snap))
            return ret
        name = self.stub_va_to_name.get(addr)
        if name is not None:
            ret, snap = self._apply_nvn_side_effect(name, args, read_fn, write_fn)
            log_list.append((name, args, v_u32, snap))
            return ret
        raise RuntimeError(f"Unexpected stub call at 0x{addr:08x}")

    def _on_uc_code(self, uc, address, size, user_data):
        if address in self._active_stubs or address in self.stub_va_to_name:
            args = tuple(uc.reg_read(r) for r in (
                UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2,
                UC_ARM64_REG_X3, UC_ARM64_REG_X4, UC_ARM64_REG_X5,
            ))
            v_u32 = tuple(uc.reg_read(r) & 0xFFFFFFFF for r in (
                UC_ARM64_REG_V0, UC_ARM64_REG_V1, UC_ARM64_REG_V2,
            ))
            ret = self._dispatch_stub(
                address, args, v_u32,
                lambda va, n: bytes(uc.mem_read(va, n)),
                lambda va, b: uc.mem_write(va, b),
                self._uc_log,
            )
            if ret is not None:
                uc.reg_write(UC_ARM64_REG_X0, ret & 0xFFFFFFFFFFFFFFFF)
            # If this stub is a real function address (not a STUB_BASE `ret`), skip body and return to X30!
            if not (STUB_BASE <= address < STUB_BASE + 0x1000):
                lr = uc.reg_read(UC_ARM64_REG_X30)
                uc.reg_write(UC_ARM64_REG_X30, lr)
                # Redirect PC to RET_LR (which holds `ret`, returning to lr? No, jump directly to lr!)
                # Actually setting PC = lr returns immediately to caller!
                from unicorn.arm64_const import UC_ARM64_REG_PC
                uc.reg_write(UC_ARM64_REG_PC, lr)

    def _on_c_call(self, cpu_ptr, addr):
        c = cpu_ptr.contents
        args = tuple(int(c.x[i]) for i in range(6))
        v_u32 = tuple(struct.unpack("<I", bytes(c.v[i].b[:4]))[0] for i in range(3))
        ret = self._dispatch_stub(
            int(addr), args, v_u32,
            lambda va, n: ctypes.string_at(self.c_base + va, n),
            lambda va, b: ctypes.memmove(self.c_base + va, b, len(b)),
            self._c_log,
        )
        if ret is not None:
            c.x[0] = ret & 0xFFFFFFFFFFFFFFFF

    def run_and_compare(self, fn_pc: int, args, check_mem_ranges=(), stubs=None,
                        check_ret_x0=False, label="", init_fn=None):
        """Runs fn_pc in Unicorn and in host C from identical state and asserts bit-exact parity."""
        self._init_nvn_table()
        self.zero_region(STACK_BASE, STACK_SIZE)
        self._active_stubs = dict(stubs) if stubs else {}
        self._uc_log = []
        self._c_log = []

        if init_fn:
            init_fn()

        sp_init = STACK_BASE + STACK_SIZE - 0x1000
        callee_sentinels = {
            19: 0x1111000000000019, 20: 0x2222000000000020, 21: 0x3333000000000021,
            22: 0x4444000000000022, 23: 0x5555000000000023, 24: 0x6666000000000024,
            25: 0x7777000000000025, 26: 0x8888000000000026, 27: 0x9999000000000027,
            28: 0xAAAA000000000028, 29: 0xBBBB000000000029,
        }
        uc_callee_regs = [
            UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
            UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
            UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29,
        ]
        uc_arg_regs = [
            UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2,
            UC_ARM64_REG_X3, UC_ARM64_REG_X4, UC_ARM64_REG_X5,
        ]

        # ---- Run Unicorn
        for i in range(6):
            self.uc.reg_write(uc_arg_regs[i], args[i] if i < len(args) else 0)
        for idx, reg in enumerate(uc_callee_regs, start=19):
            self.uc.reg_write(reg, callee_sentinels[idx])
        self.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
        self.uc.reg_write(UC_ARM64_REG_SP, sp_init)
        self.uc.reg_write(UC_ARM64_REG_V0, 0)
        self.uc.reg_write(UC_ARM64_REG_V1, 0)
        self.uc.reg_write(UC_ARM64_REG_V2, 0)

        self.uc.emu_start(fn_pc, RET_LR)
        uc_x0 = self.uc.reg_read(UC_ARM64_REG_X0)
        uc_sp = self.uc.reg_read(UC_ARM64_REG_SP)
        uc_lr = self.uc.reg_read(UC_ARM64_REG_X30)

        # ---- Reset per-run stateful stubs if init_fn set them up, then run C
        if init_fn:
            # Re-run init_fn only on C side? No, UC already finished and we saved UC state;
            # instead we snapshot check_mem_ranges from UC right now, then run C!
            pass
        uc_mems = [self.read_uc(va, sz) for va, sz in check_mem_ranges]

        cpu = Cpu()
        cpu.mem = self.c_base
        cpu.sp = sp_init
        cpu.x[30] = RET_LR
        for i in range(6):
            cpu.x[i] = args[i] if i < len(args) else 0
        for idx, val in callee_sentinels.items():
            cpu.x[idx] = val

        ok = self.lib.test_invoke(fn_pc, ctypes.byref(cpu))
        assert ok == 1, f"test_invoke failed for 0x{fn_pc:08x}"

        # ---- Verify callee-saved registers & SP & LR
        assert cpu.sp == sp_init and uc_sp == sp_init, f"[{label}] SP mismatch: uc=0x{uc_sp:x} c=0x{cpu.sp:x}"
        assert cpu.x[30] == RET_LR and uc_lr == RET_LR, f"[{label}] LR mismatch: uc=0x{uc_lr:x} c=0x{cpu.x[30]:x}"
        for idx, val in callee_sentinels.items():
            assert cpu.x[idx] == val, f"[{label}] C clobbered x{idx}: got 0x{cpu.x[idx]:x}"

        # ---- Verify return value x0
        if check_ret_x0:
            assert cpu.x[0] == uc_x0, f"[{label}] x0 mismatch: uc=0x{uc_x0:x} c=0x{cpu.x[0]:x}"

        # ---- Verify call trace (exact order, target, args, and memory snapshots!)
        # Note: For NVN calls that don't use all 6 args or v0..v2, compare ONLY ABI-live args!
        def norm_log(entries):
            out = []
            for name, a, v, snap in entries:
                if name == "nvnCommandBufferSetRenderTargets":
                    out.append((name, a[:6], snap))
                elif name == "nvnCommandBufferSetRenderEnable":
                    out.append((name, (a[0], a[1] & 0xFFFFFFFF), snap))
                elif name == "nvnTextureViewSetFormat":
                    out.append((name, (a[0], a[1] & 0xFFFFFFFF), snap))
                elif name == "nvnDeviceGetTextureHandle":
                    out.append((name, (a[0], a[1] & 0xFFFFFFFF, a[2] & 0xFFFFFFFF), snap))
                elif name == "nvnCommandBufferBindTexture":
                    out.append((name, (a[0], a[1] & 0xFFFFFFFF, a[2] & 0xFFFFFFFF, a[3]), snap))
                elif name == "nvnCommandBufferBarrier":
                    out.append((name, (a[0], a[1] & 0xFFFFFFFF), snap))
                elif name == "nvnCommandBufferBindUniformBuffer":
                    out.append((name, (a[0], a[1] & 0xFFFFFFFF, a[2] & 0xFFFFFFFF, a[3], a[4]), snap))
                elif name == "nvnCommandBufferCallCommands":
                    out.append((name, (a[0], a[1] & 0xFFFFFFFF, a[2]), snap))
                elif name in ("nvnBlendStateSetDefaults", "nvnColorStateSetDefaults"):
                    out.append((name, (a[0],), snap))
                elif name in ("nvnBlendStateSetBlendTarget", "nvnColorStateSetLogicOp",
                              "nvnDepthStencilStateSetDepthTestEnable", "nvnDepthStencilStateSetDepthWriteEnable",
                              "nvnDepthStencilStateSetDepthFunc", "nvnDepthStencilStateSetStencilTestEnable",
                              "nvnPolygonStateSetCullFace", "nvnPolygonStateSetFrontFace",
                              "nvnPolygonStateSetPolygonMode", "nvnPolygonStateSetPolygonOffsetEnables",
                              "nvnCommandBufferSetDepthClamp"):
                    out.append((name, (a[0], a[1] & 0xFFFFFFFF), snap))
                elif name in ("nvnColorStateSetBlendEnable", "nvnBlendStateSetBlendEquation",
                              "nvnDepthStencilStateSetStencilFunc",
                              "nvnCommandBufferSetStencilValueMask", "nvnCommandBufferSetStencilMask",
                              "nvnCommandBufferSetStencilRef"):
                    out.append((name, (a[0], a[1] & 0xFFFFFFFF, a[2] & 0xFFFFFFFF), snap))
                elif name in ("nvnBlendStateSetBlendFunc", "nvnDepthStencilStateSetStencilOp"):
                    out.append((name, (a[0], a[1] & 0xFFFFFFFF, a[2] & 0xFFFFFFFF, a[3] & 0xFFFFFFFF, a[4] & 0xFFFFFFFF), snap))
                elif name == "nvnChannelMaskStateSetChannelMask":
                    out.append((name, (a[0], a[1] & 0xFFFFFFFF, a[2] & 0xFFFFFFFF, a[3] & 0xFFFFFFFF, a[4] & 0xFFFFFFFF, a[5] & 0xFFFFFFFF), snap))
                elif name in ("nvnCommandBufferBindBlendState", "nvnCommandBufferBindColorState",
                              "nvnCommandBufferSetBlendColor", "nvnCommandBufferBindChannelMaskState",
                              "nvnCommandBufferBindDepthStencilState", "nvnCommandBufferBindPolygonState"):
                    out.append((name, (a[0], a[1]), snap))
                elif name == "nvnCommandBufferSetPolygonOffsetClamp":
                    out.append((name, (a[0],), v, snap))
                else:
                    # Synthetic / game fallback call (snap carries exact ABI-live args)
                    out.append((name, snap))
            return out

        u_norm = norm_log(self._uc_log)
        c_norm = norm_log(self._c_log)
        if u_norm != c_norm:
            raise AssertionError(
                f"[{label}] Call trace mismatch!\n"
                f"  UC ({len(u_norm)}): {u_norm}\n"
                f"  C  ({len(c_norm)}): {c_norm}"
            )

        # ---- Verify guest memory regions
        for (va, sz), uc_bytes in zip(check_mem_ranges, uc_mems):
            c_bytes = self.read_c(va, sz)
            if uc_bytes != c_bytes:
                raise AssertionError(
                    f"[{label}] Memory mismatch at 0x{va:08x}..0x{va+sz:08x}\n"
                    f"  UC: {uc_bytes.hex()}\n"
                    f"  C : {c_bytes.hex()}"
                )


# ============================================================================
# Per-function differential test suites
# ============================================================================

def test_029d03f0_render_buffer_bind(r: DualRunner) -> int:
    """Test 0x029d03f0 (agl::RenderBuffer::bind)."""
    rng = random.Random(0x29D03F0)
    passed = 0

    driver_va   = HEAP_BASE + 0x1000
    tex_arr_va  = HEAP_BASE + 0x2000  # 32 slots * 0x20 = 0x400
    draw_ctx_va = HEAP_BASE + 0x3000
    rb_va       = HEAP_BASE + 0x4000
    rts_base    = HEAP_BASE + 0x5000  # 9 RT structs * 0x100
    vtbl_va     = HEAP_BASE + 0x6000
    cmdbuf_va   = 0x06550000

    def setup_scene(color_mask, has_depth, flags16, dirty_vals, drv_flags, fmt_1d_mask=0,
                    base_id=10, slot_count=16, custom_slots=None):
        r.zero_region(HEAP_BASE, 0x7000)
        r.write_u64(BSS_TICK_FREQ, 19200000)
        r.write_u64(BSS_AGL_DRIVER, driver_va)
        r.write_u16(driver_va + 0x3da, base_id)
        r.write_u32(driver_va + 0x368, slot_count)
        r.write_u64(driver_va + 0x370, tex_arr_va)
        r.write_u32(driver_va + 0x5c8, drv_flags)

        for s in range(slot_count):
            r.write_u32(tex_arr_va + s * 0x20 + 0x04, rng.getrandbits(32) & ~2)
            r.write_u64(tex_arr_va + s * 0x20 + 0x18, 0x06700000 + s * 0x100)

        r.write_u64(draw_ctx_va + 0xc0, cmdbuf_va)
        r.write_u64(draw_ctx_va + 0xf8, 0xDEADDEADDEADDEAD)
        r.write_u64(vtbl_va + 0x18, r.custom_stub_vas["rt_dirty_cb"])

        for i in range(8):
            if color_mask & (1 << i):
                rt = rts_base + i * 0x100
                r.write_u64(rb_va + 0x20 + i * 8, rt)
                r.write_u64(rt + 0x00, vtbl_va)
                slot_id = custom_slots[i] if (custom_slots and i in custom_slots) else (base_id + i)
                r.write_u32(rt + 0x58, slot_id & 0xFFFFFFFF)
                r.write_u16(rt + 0xa0, 0x1d if (fmt_1d_mask & (1 << i)) else 0x25)
                r.write_bytes(rt + 0xa8, bytes((i * 17 + j) & 0xFF for j in range(0x28)))
                r.write_u32(rt + 0xd0, dirty_vals.get(i, 0))
            else:
                r.write_u64(rb_va + 0x20 + i * 8, 0)

        if has_depth:
            drt = rts_base + 8 * 0x100
            r.write_u64(rb_va + 0x60, drt)
            r.write_u64(drt + 0x00, vtbl_va)
            slot_id = custom_slots[8] if (custom_slots and 8 in custom_slots) else (base_id + 8)
            r.write_u32(drt + 0x58, slot_id & 0xFFFFFFFF)
            r.write_bytes(drt + 0xa8, bytes((0xA0 + j) & 0xFF for j in range(0x28)))
            r.write_u32(drt + 0xd0, dirty_vals.get(8, 0))
        else:
            r.write_u64(rb_va + 0x60, 0)

    mem_checks = [
        (draw_ctx_va + 0xf8, 8),
        (tex_arr_va, 16 * 0x20),
        (rts_base, 9 * 0x100),
    ]

    # Case 1: Empty render buffer (no colors, no depth)
    setup_scene(0, False, 0, {}, 0)
    r.run_and_compare(0x029d03f0, (rb_va, draw_ctx_va, 0), mem_checks, label="rb_empty")
    passed += 1

    # Case 2: Color 0 + Depth, clean retail path (drv_flags == 0)
    setup_scene(0x01, True, 0, {}, 0)
    r.run_and_compare(0x029d03f0, (rb_va, draw_ctx_va, 0), mem_checks, label="rb_c0_depth")
    passed += 1

    # Case 3: Sparse colors (0, 2, 5, 7) + flags16 copy views + format 0x1d on slots 2 & 7
    setup_scene(0xA5, True, 0xFFFF, {}, 0, fmt_1d_mask=0x84)
    r.run_and_compare(0x029d03f0, (rb_va, draw_ctx_va, 0xFFFF), mem_checks, label="rb_sparse_srgb1d")
    passed += 1

    # Case 4: Out-of-bounds slot_id (< base_id and >= base_id + count)
    setup_scene(0x03, True, 0, {}, 0, base_id=10, slot_count=8, custom_slots={0: 5, 1: 99, 8: -3})
    r.run_and_compare(0x029d03f0, (rb_va, draw_ctx_va, 0), mem_checks, label="rb_oob_slots")
    passed += 1

    # Case 5: Dirty flag nonzero without bit 31 (calls vtable[+0x18] on color 1 & depth), and 0x80000000-only on color 0
    def rt_dirty_cb(args, v, rd, wr):
        return None, (args[0], args[1])

    setup_scene(0x03, True, 0, {0: 0x80000000, 1: 0x00000015, 8: 0x00000007}, 0)
    r.run_and_compare(
        0x029d03f0, (rb_va, draw_ctx_va, 0), mem_checks,
        stubs={r.custom_stub_vas["rt_dirty_cb"]: rt_dirty_cb},
        label="rb_dirty_vtbl_and_msb_only",
    )
    passed += 1

    # Case 6: Dirty flag spin-wait (bit 31 + lower bits set on color 0 & depth -> calls 0x029a2f90 twice then clears)
    for target_idx, dirty_map, lbl in [
        (0, {0: 0x80000003}, "rb_spin_color"),
        (8, {8: 0x80000009}, "rb_spin_depth"),
    ]:
        flag_va = rts_base + target_idx * 0x100 + 0xd0
        # Use a per-run counter that resets cleanly when UC finishes and C starts via separate state keyed by rd
        spin_cnt = {}

        def make_sleep_cb(fva):
            def sleep_cb(args, v, rd, wr):
                # Distinguish UC vs C by reading current flag value; decrement a hidden counter at HEAP_BASE+0x6F00
                cnt = struct.unpack("<I", rd(HEAP_BASE + 0x6F00, 4))[0] + 1
                wr(HEAP_BASE + 0x6F00, struct.pack("<I", cnt))
                if cnt >= 2:
                    wr(fva, struct.pack("<I", 0))
                return None, (args[0], cnt)
            return sleep_cb

        setup_scene(0x01, True, 0, dirty_map, 0)
        r.run_and_compare(
            0x029d03f0, (rb_va, draw_ctx_va, 0), mem_checks,
            stubs={0x029a2f90: make_sleep_cb(flag_va)},
            label=lbl,
        )
        passed += 1

    # Case 7: Debug bits 6 and 7 set in driver[+0x5c8] -> fallback to 0x029ca240 / 0x029ca4a0 + 0x029ca210
    for drv_flags, ret_val, lbl in [
        ((1 << 6) | (1 << 7) | 0x100000, 1, "rb_debug_bits67_render_enable"),
        ((1 << 6) | (1 << 7) | 0x200000, 1, "rb_debug_bits67_no_render_enable"),
        ((1 << 6) | (1 << 7) | 0x100000, 0, "rb_debug_bits67_ret0"),
    ]:
        def dbg_c(args, v, rd, wr, rv=ret_val):
            return rv, (args[0], args[1], args[2] & 0xFFFFFFFF, args[3])

        def dbg_d(args, v, rd, wr, rv=ret_val):
            return rv, (args[0], args[1], args[2])

        setup_scene(0x05, True, 0, {}, drv_flags)
        r.run_and_compare(
            0x029d03f0, (rb_va, draw_ctx_va, 0), mem_checks,
            stubs={0x029ca240: dbg_c, 0x029ca4a0: dbg_d},
            label=lbl,
        )
        passed += 1

    # Case 8: 25 randomized fuzz runs
    for i in range(25):
        cm = rng.randint(0, 0xFF)
        hd = rng.choice([False, True])
        fl = rng.randint(0, 0xFFFF)
        f1d = rng.randint(0, 0xFF)
        setup_scene(cm, hd, fl, {}, 0, fmt_1d_mask=f1d)
        r.run_and_compare(0x029d03f0, (rb_va, draw_ctx_va, fl | (rng.randint(0, 0xFFFF) << 16)),
                          mem_checks, label=f"rb_fuzz_{i}")
        passed += 1

    return passed


def test_029ca700_and_029d9dc0_texture_activate(r: DualRunner) -> int:
    """Test 0x029ca700 and 0x029d9dc0 (agl::TextureSampler::activate)."""
    rng = random.Random(0x29D9DC0)
    passed = 0

    driver_va   = HEAP_BASE + 0x1000
    dev_mgr_va  = HEAP_BASE + 0x1800
    draw_ctx_va = HEAP_BASE + 0x2000
    sampler_va  = HEAP_BASE + 0x3000
    loc_va      = HEAP_BASE + 0x3800
    dev_va      = 0x06601000
    cmdbuf_va   = 0x06602000

    def setup(tex_id, smp_id, loc_bytes, drv_flags5c8=0, drv_flags320=0, dirty_108=0, smp_dirty=0):
        r.zero_region(HEAP_BASE, 0x4000)
        r.write_u64(BSS_TICK_FREQ, 19200000)
        r.write_u64(BSS_AGL_DRIVER, driver_va)
        r.write_u64(BSS_DEV_MGR, dev_mgr_va)
        r.write_u64(dev_mgr_va + 0x30, dev_va)
        r.write_u8(driver_va + 0x5c8, drv_flags5c8)
        r.write_u8(driver_va + 0x320, drv_flags320)
        r.write_u64(draw_ctx_va + 0xc0, cmdbuf_va)
        r.write_u64(draw_ctx_va + 0x108, dirty_108)
        r.write_u32(sampler_va + 0x50, tex_id & 0xFFFFFFFF)
        r.write_u32(sampler_va + 0xd4, smp_dirty & 0xFFFFFFFF)
        r.write_u16(sampler_va + 0xda, smp_id & 0xFFFF)
        r.write_bytes(loc_va, bytes(loc_bytes))

    mem_checks = [
        (draw_ctx_va + 0x108, 8),
        (sampler_va + 0xd4, 4),
    ]

    # --- Direct 0x029ca700 tests ---
    # 1. tex_id == -1 and smp_id == -1 early-outs
    setup(-1, 5, [0, 1, 2, 3])
    r.run_and_compare(0x029ca700, (driver_va, draw_ctx_va, loc_va, sampler_va + 0x50, sampler_va + 0xda),
                      mem_checks, label="ca700_tex_neg1")
    passed += 1

    setup(7, -1, [0, 1, 2, 3])
    r.run_and_compare(0x029ca700, (driver_va, draw_ctx_va, loc_va, sampler_va + 0x50, sampler_va + 0xda),
                      mem_checks, label="ca700_smp_neg1")
    passed += 1

    # 2. All 16 stage-active combinations + negative signed-byte slot (-2 = 0xFE)
    for mask in range(16):
        locs = [(i * 3 if (mask & (1 << i)) else 0xFF) for i in range(4)]
        setup(12, 34, locs, drv_flags5c8=0, drv_flags320=0, dirty_108=(1 << 12))
        r.run_and_compare(0x029ca700, (driver_va, draw_ctx_va, loc_va, sampler_va + 0x50, sampler_va + 0xda),
                          mem_checks, label=f"ca700_mask_{mask:x}_barrier10")
        passed += 1

    # 3. Barrier with drv_flags320 bit 1 set (0x110) and suppressed by drv_flags5c8 bit 3, plus tex_id >= 64 shift wrap!
    for f5c8, f320, tid, d108, lbl in [
        (0x00, 0x02, 70, 1 << (70 & 63), "ca700_barrier_110_wrap64"),
        (0x08, 0x02, 70, 1 << (70 & 63), "ca700_barrier_suppressed"),
        (0x00, 0x00, 5,  1 << 6,         "ca700_barrier_miss"),
        (0x00, 0x00, 5,  0,              "ca700_signed_neg2_slot"),
    ]:
        locs = [0xFE, 0x80, 0xFF, 0x03] if "neg2" in lbl else [1, 2, 3, 4]
        setup(tid, 9, locs, drv_flags5c8=f5c8, drv_flags320=f320, dirty_108=d108)
        r.run_and_compare(0x029ca700, (driver_va, draw_ctx_va, loc_va, sampler_va + 0x50, sampler_va + 0xda),
                          mem_checks, label=lbl)
        passed += 1

    # --- 0x029d9dc0 (agl::TextureSampler::activate) tests ---
    # 1. loc == 0xFFFFFFFF early-out (returns 0, leaves dirty flag untouched)
    setup(3, 4, [0xFF, 0xFF, 0xFF, 0xFF], smp_dirty=0x123)
    r.run_and_compare(0x029d9dc0, (sampler_va, draw_ctx_va, loc_va), mem_checks, check_ret_x0=True,
                      label="d9dc0_early_out")
    passed += 1

    # 2. Clean normal path + dirty == 0x80000000-only path
    for sd, lbl in [(0, "d9dc0_clean"), (0x80000000, "d9dc0_msb_only")]:
        setup(11, 22, [2, 0xFF, 5, 1], dirty_108=(1 << 11), smp_dirty=sd)
        r.run_and_compare(0x029d9dc0, (sampler_va, draw_ctx_va, loc_va), mem_checks, check_ret_x0=True,
                          label=lbl)
        passed += 1

    # 3. Dirty without bit 31 -> calls 0x029d9eb0(sampler, old_w1)
    def eb0_stub(args, v, rd, wr):
        wr(args[0] + 0xda, struct.pack("<H", 77))
        return None, (args[0], args[1] & 0xFFFFFFFF)

    setup(11, 22, [0, 1, 0xFF, 0xFF], smp_dirty=0x00000021)
    r.run_and_compare(0x029d9dc0, (sampler_va, draw_ctx_va, loc_va), mem_checks,
                      stubs={0x029d9eb0: eb0_stub}, check_ret_x0=True, label="d9dc0_dirty_eb0")
    passed += 1

    # 4. Dirty spin-wait (bit 31 + lower bits -> calls 0x029a2f90)
    def tex_sleep_stub(args, v, rd, wr):
        cnt = struct.unpack("<I", rd(HEAP_BASE + 0x3F00, 4))[0] + 1
        wr(HEAP_BASE + 0x3F00, struct.pack("<I", cnt))
        if cnt >= 2:
            wr(sampler_va + 0xd4, struct.pack("<I", 0))
        return None, (args[0], cnt)

    setup(11, 22, [0, 0xFF, 0xFF, 3], smp_dirty=0x80000005)
    r.run_and_compare(0x029d9dc0, (sampler_va, draw_ctx_va, loc_va), mem_checks,
                      stubs={0x029a2f90: tex_sleep_stub}, check_ret_x0=True, label="d9dc0_spin_wait")
    passed += 1

    # 5. 20 randomized fuzz cases
    for i in range(20):
        locs = [rng.choice([0xFF, 0, 1, 2, 7, 15, 0x80, 0xFE]) for _ in range(4)]
        tid = rng.choice([-1, 0, 1, 17, 63, 64, 129])
        sid = rng.choice([-1, 0, 1, 42, 4095, -2])
        setup(tid, sid, locs,
              drv_flags5c8=rng.choice([0, 8]),
              drv_flags320=rng.choice([0, 2]),
              dirty_108=rng.getrandbits(64),
              smp_dirty=0)
        r.run_and_compare(0x029d9dc0, (sampler_va, draw_ctx_va, loc_va), mem_checks, check_ret_x0=True,
                          label=f"d9dc0_fuzz_{i}")
        passed += 1

    return passed


def test_01661000_ubo_binder(r: DualRunner) -> int:
    """Test 0x01661000 (4-stage UBO binder)."""
    rng = random.Random(0x1661000)
    passed = 0

    ubo_va      = HEAP_BASE + 0x1000
    draw_ctx_va = HEAP_BASE + 0x1200
    gpu_ptr_va  = HEAP_BASE + 0x1400
    loc_va      = HEAP_BASE + 0x1600
    custom_vt   = HEAP_BASE + 0x1800
    cmdbuf_va   = 0x06610000

    def setup(vt_va, base_gpu, loc_bytes):
        r.zero_region(HEAP_BASE, 0x2000)
        r.write_u64(ubo_va, vt_va)
        r.write_u64(draw_ctx_va + 0xc0, cmdbuf_va)
        r.write_u64(gpu_ptr_va, base_gpu)
        r.write_bytes(loc_va, bytes(loc_bytes))
        r.write_u64(custom_vt + 0x40, r.custom_stub_vas["custom_ubo_bind"])

    # 1. Early out when loc == 0xFFFFFFFF
    setup(STD_UBO_VTABLE, 0x10000000, [0xFF, 0xFF, 0xFF, 0xFF])
    r.run_and_compare(0x01661000, (ubo_va, draw_ctx_va, gpu_ptr_va, loc_va, 0x100, 0x200),
                      check_ret_x0=True, label="ubo_early_out")
    passed += 1

    # 2. All 15 non-empty stage subsets with standard vtable (inlined 0x029dad40!)
    for mask in range(1, 16):
        locs = [(i + 2 if (mask & (1 << i)) else 0xFF) for i in range(4)]
        setup(STD_UBO_VTABLE, 0x12340000, locs)
        r.run_and_compare(0x01661000, (ubo_va, draw_ctx_va, gpu_ptr_va, loc_va, 0x800, 0x140),
                          check_ret_x0=True, label=f"ubo_std_mask_{mask:x}")
        passed += 1

    # 3. Signed negative byte slot (0x80 = -128, 0xFE = -2) & 32-bit offset uxtw zero-extension
    setup(STD_UBO_VTABLE, 0x20000000, [0x80, 0xFE, 0x7F, 0x00])
    r.run_and_compare(0x01661000, (ubo_va, draw_ctx_va, gpu_ptr_va, loc_va, 0xDEADBEEF00000400, 0x300),
                      check_ret_x0=True, label="ubo_std_signed_and_uxtw")
    passed += 1

    # 4. Custom subclass vtable fallback
    def custom_bind(args, v, rd, wr):
        return None, args

    setup(custom_vt, 0x30000000, [0, 0xFF, 3, 0x81])
    r.run_and_compare(0x01661000, (ubo_va, draw_ctx_va, gpu_ptr_va, loc_va, 0x200, 0x400),
                      stubs={r.custom_stub_vas["custom_ubo_bind"]: custom_bind},
                      check_ret_x0=True, label="ubo_custom_vtbl")
    passed += 1

    # 5. 15 randomized fuzz cases
    for i in range(15):
        locs = [rng.choice([0xFF, 0, 1, 2, 5, 14, 0x80, 0xFE]) for _ in range(4)]
        vt = STD_UBO_VTABLE if (i % 3 != 0) else custom_vt
        setup(vt, rng.getrandbits(32) << 8, locs)
        r.run_and_compare(
            0x01661000,
            (ubo_va, draw_ctx_va, gpu_ptr_va, loc_va, rng.getrandbits(32), rng.randint(16, 4096)),
            stubs={r.custom_stub_vas["custom_ubo_bind"]: custom_bind},
            check_ret_x0=True,
            label=f"ubo_fuzz_{i}",
        )
        passed += 1

    return passed


def test_0166d670_draw_list_loop(r: DualRunner) -> int:
    """Test 0x0166d670 (field prop/model draw-list submission loop)."""
    rng = random.Random(0x166D670)
    passed = 0

    driver_va   = HEAP_BASE + 0x1000
    dev_mgr_va  = HEAP_BASE + 0x1800
    self_va     = HEAP_BASE + 0x2000  # needs up to +0x560
    arg_va      = HEAP_BASE + 0x3000
    arg0_va     = HEAP_BASE + 0x3100
    arg1_va     = HEAP_BASE + 0x3200
    arg10_va    = HEAP_BASE + 0x3300
    ubo_loc_base = HEAP_BASE + 0x3400
    draw_ctx_va = HEAP_BASE + 0x3800
    list_va     = HEAP_BASE + 0x4000
    mat_mgr_va  = HEAP_BASE + 0x4200  # needs +0x4a8
    mat_arr_va  = HEAP_BASE + 0x5000  # 4 * 0x108
    tex_locs_va = HEAP_BASE + 0x5800
    last_sp_va  = HEAP_BASE + 0x5900
    shape_mgr   = HEAP_BASE + 0x6000  # needs +0xe18
    dl_arr_va   = HEAP_BASE + 0x7000  # 4 * 0x260
    s8_va       = HEAP_BASE + 0x8000
    mesh_arr_va = HEAP_BASE + 0x8100  # 4 * 0x38
    samplers_va = HEAP_BASE + 0x9000  # 4 * 0x100
    nodes_va    = HEAP_BASE + 0xA000  # 8 * 0x100
    custom_vt   = HEAP_BASE + 0xB000
    cmdbuf_va   = 0x06650000
    dev_va      = 0x06651000

    def custom_align_cb(args, v, rd, wr):
        return 0x40, (args[0],)

    def custom_bind_cb(args, v, rd, wr):
        return None, args

    def slow_draw_cb(args, v, rd, wr):
        return None, (args[0], args[1], args[2] & 0xFFFFFFFF, args[3] & 0xFFFFFFFF, args[4] & 0xFFFFFFFF)

    def setup(nodes, pass_idx=1, mat_idx=1, arr_cnt=4, mat_flag4=0,
              arg0_f36=0x20, dl_flag258=1, shape_idx=1,
              ubo_vt=STD_UBO_VTABLE, list_off=0x40, tex_loc_list=None,
              ubo_size=0x120, b521=2, h522=5, ubo_locs=(0, 1, 0xFF, 0xFF)):
        r.zero_region(HEAP_BASE, 0xC000)
        r.write_u64(BSS_TICK_FREQ, 19200000)
        r.write_u64(BSS_AGL_DRIVER, driver_va)
        r.write_u64(BSS_DEV_MGR, dev_mgr_va)
        r.write_u64(dev_mgr_va + 0x30, dev_va)

        r.write_u64(draw_ctx_va + 0xc0, cmdbuf_va)
        r.write_u64(arg_va + 0x00, arg0_va)
        r.write_u64(arg_va + 0x08, arg1_va)
        r.write_u64(arg_va + 0x10, arg10_va)
        r.write_u32(arg_va + 0x18, shape_idx & 0xFFFFFFFF)

        r.write_u64(arg0_va + 0x18, draw_ctx_va)
        r.write_u8(arg0_va + 0x21, pass_idx)
        r.write_u8(arg0_va + 0x36, arg0_f36)

        r.write_u16(arg1_va + 0x16, mat_idx)
        r.write_u64(arg1_va + 0x20, shape_mgr)

        r.write_u64(arg10_va + 0x08, ubo_loc_base)
        r.write_bytes(ubo_loc_base + 0xa0, bytes(ubo_locs))

        # UBO object at self + 0x4e8
        r.write_u64(self_va + 0x4e8, ubo_vt)
        r.write_u32(self_va + 0x518, ubo_size)
        r.write_u8(self_va + 0x521, b521)
        r.write_u16(self_va + 0x522, h522)
        r.write_u64(self_va + 0x558, 0x18000000)

        r.write_u64(custom_vt + 0x20, r.custom_stub_vas["custom_ubo_align"])
        r.write_u64(custom_vt + 0x40, r.custom_stub_vas["custom_ubo_bind"])

        # Mat manager
        r.write_u32(mat_mgr_va + 0x498, arr_cnt)
        r.write_u64(mat_mgr_va + 0x4a0, mat_arr_va)
        eff_mat = mat_arr_va + (mat_idx * 0x108 if arr_cnt > mat_idx else 0)
        r.write_u8(eff_mat + 4, mat_flag4)
        eff_sub = eff_mat + 8 + ((pass_idx << 4) if pass_idx < 16 else 0)
        if tex_loc_list is not None:
            r.write_u32(eff_sub + 0, len(tex_loc_list))
            r.write_u64(eff_sub + 8, tex_locs_va)
            for idx, lb in enumerate(tex_loc_list):
                r.write_bytes(tex_locs_va + idx * 4, bytes(lb))

        # Shape manager (both CallCommands and 0x02953320 paths)
        r.write_u64(shape_mgr + 0xe10, dl_arr_va)
        r.write_u64(dl_arr_va + shape_idx * 0x260 + 0x250, 0x06666660 + shape_idx)
        r.write_u8(dl_arr_va + shape_idx * 0x260 + 0x258, dl_flag258)
        r.write_u64(shape_mgr + 0x08, s8_va)
        r.write_u64(s8_va + 0x18, mesh_arr_va)
        r.write_u16(mesh_arr_va + shape_idx * 0x38 + 0x34, 0x4321)

        # Samplers
        for s in range(4):
            sva = samplers_va + s * 0x100
            r.write_u32(sva + 0x50, 10 + s)
            r.write_u16(sva + 0xda, 20 + s)
            r.write_u32(sva + 0xd4, 0)

        # Build intrusive OffsetList
        r.write_u32(list_va + 0x14, list_off & 0xFFFFFFFF)
        if not nodes:
            r.write_u64(list_va + 8, list_va)
        else:
            prev_link = list_va
            for idx, nd in enumerate(nodes):
                elem = nodes_va + idx * 0x100
                link = elem + list_off
                r.write_u64(prev_link + 8, link)
                r.write_u32(elem + 0x00, nd["idx"] & 0xFFFFFFFF)
                r.write_u8(elem + 0x18, nd["f18"])
                r.write_u8(elem + 0x2c, nd["f2c"])
                r.write_u64(elem + 0x30, samplers_va + nd["smp"] * 0x100)
                prev_link = link
            r.write_u64(prev_link + 8, list_va)

    stubs = {
        r.custom_stub_vas["custom_ubo_align"]: custom_align_cb,
        r.custom_stub_vas["custom_ubo_bind"]: custom_bind_cb,
        0x02953320: slow_draw_cb,
    }
    mem_checks = [(last_sp_va, 8)]

    # 1. Empty list
    setup([])
    r.run_and_compare(0x0166d670, (self_va, arg_va, list_va, mat_mgr_va, last_sp_va),
                      mem_checks, stubs=stubs, label="dl_empty")
    passed += 1

    # 2. Multi-node fast path (CallCommands + texture dedup + hoisted 0x029dad00 + direct UBO)
    sample_nodes = [
        {"idx": 0,  "f18": 0x40, "f2c": 1, "smp": 0},
        {"idx": 1,  "f18": 0x00, "f2c": 1, "smp": 1},  # skipped by pass_idx<3 bit6
        {"idx": 2,  "f18": 0x40, "f2c": 1, "smp": 0},  # same sampler -> dedup hit!
        {"idx": -1, "f18": 0xC0, "f2c": 0, "smp": 2},  # negative idx, new sampler
        {"idx": 5,  "f18": 0x40, "f2c": 1, "smp": 3},
    ]
    setup(sample_nodes, pass_idx=1, tex_loc_list=[[0, 1, 0xFF, 0xFF], [0xFF, 0xFF, 0xFF, 0xFF], [0xFF, 2, 0xFF, 0xFF]])
    r.run_and_compare(0x0166d670, (self_va, arg_va, list_va, mat_mgr_va, last_sp_va),
                      mem_checks, stubs=stubs, label="dl_multi_fast_callcmd")
    passed += 1

    # 3. pass_idx == 9 (bit 7 check) + mat_flag4 == 1 (f2c check)
    setup(sample_nodes, pass_idx=9, mat_flag4=1, tex_loc_list=[[0, 0xFF, 0xFF, 0xFF]])
    r.run_and_compare(0x0166d670, (self_va, arg_va, list_va, mat_mgr_va, last_sp_va),
                      mem_checks, stubs=stubs, label="dl_pass9_matflag4")
    passed += 1

    # 4. pass_idx >= 16 + mat_idx >= arr_cnt clamping + slow draw 0x02953320 (arg0_f36 == 0)
    setup(sample_nodes, pass_idx=20, mat_idx=9, arr_cnt=4, arg0_f36=0x00, tex_loc_list=[[1, 2, 3, 4]])
    r.run_and_compare(0x0166d670, (self_va, arg_va, list_va, mat_mgr_va, last_sp_va),
                      mem_checks, stubs=stubs, label="dl_clamped_slow_draw")
    passed += 1

    # 5. arg0_f36 bit 5 set, but dl_flag258 == 0 -> falls back to 0x02953320
    setup(sample_nodes[:3], pass_idx=5, arg0_f36=0x20, dl_flag258=0)
    r.run_and_compare(0x0166d670, (self_va, arg_va, list_va, mat_mgr_va, last_sp_va),
                      mem_checks, stubs=stubs, label="dl_dlflag0_slow_draw")
    passed += 1

    # 6. Custom UBO vtable (custom align 0x40 + custom bind)
    setup(sample_nodes[:3], pass_idx=5, ubo_vt=custom_vt, ubo_size=0x55)
    r.run_and_compare(0x0166d670, (self_va, arg_va, list_va, mat_mgr_va, last_sp_va),
                      mem_checks, stubs=stubs, label="dl_custom_ubo_vtbl")
    passed += 1

    # 7. 15 randomized fuzz cases
    for i in range(15):
        n_cnt = rng.randint(1, 6)
        nds = [
            {
                "idx": rng.randint(-4, 20),
                "f18": rng.choice([0x00, 0x40, 0x80, 0xC0]),
                "f2c": rng.choice([0, 1]),
                "smp": rng.randint(0, 3),
            }
            for _ in range(n_cnt)
        ]
        setup(
            nds,
            pass_idx=rng.choice([0, 1, 2, 3, 5, 9, 15, 17]),
            mat_idx=rng.randint(0, 3),
            arr_cnt=rng.choice([2, 4]),
            mat_flag4=rng.choice([0, 1]),
            arg0_f36=rng.choice([0x00, 0x20]),
            dl_flag258=rng.choice([0, 1]),
            shape_idx=rng.randint(0, 2),
            ubo_vt=STD_UBO_VTABLE if (i % 4 != 0) else custom_vt,
            list_off=rng.choice([0x38, 0x40, 0x48]),
            tex_loc_list=None if (i % 3 == 0) else [[rng.choice([0xFF, 0, 1]), 0xFF, 0xFF, 0xFF]],
            ubo_size=rng.randint(16, 1024),
            b521=rng.randint(0, 4),
            h522=rng.randint(0, 8),
        )
        r.run_and_compare(0x0166d670, (self_va, arg_va, list_va, mat_mgr_va, last_sp_va),
                          mem_checks, stubs=stubs, label=f"dl_fuzz_{i}")
        passed += 1

    return passed


def test_029a6380_graphics_context_apply(r: DualRunner) -> int:
    """Test 0x029a6380 (sead::GraphicsContext::apply)."""
    rng = random.Random(0x29A6380)
    passed = 0

    ctx_va      = HEAP_BASE + 0x1000
    draw_ctx_va = HEAP_BASE + 0x2000
    cmdbuf_va   = 0x06680000

    def fill_ctx(blend_mask, stencil_en, poly_off_en, cmask, floats_u32):
        r.zero_region(HEAP_BASE, 0x3000)
        r.write_u64(draw_ctx_va + 0xc0, cmdbuf_va)
        r.write_u8(ctx_va + 0x00, rng.randint(0, 1))       # depthTest
        r.write_u8(ctx_va + 0x01, rng.randint(0, 1))       # depthWrite
        r.write_u8(ctx_va + 0x03, stencil_en)              # stencilTest
        r.write_u32(ctx_va + 0x04, blend_mask)             # blendEnableMask
        for i in range(4):
            r.write_u32(ctx_va + 0x08 + i * 4, rng.getrandbits(32))  # blendColor
        r.write_u32(ctx_va + 0x1c, cmask)                  # channelMask
        r.write_u32(ctx_va + 0x20, rng.randint(0, 255))    # stencilRef
        r.write_u32(ctx_va + 0x24, rng.randint(0, 255))    # stencilValueMask
        for t in range(8):
            b = ctx_va + t * 6
            for off in range(6):
                r.write_u8(b + 0x28 + off, rng.randint(0, 20))
        r.write_u32(ctx_va + 0x58, floats_u32[0])
        r.write_u32(ctx_va + 0x5c, floats_u32[1])
        r.write_u32(ctx_va + 0x60, floats_u32[2])
        r.write_u8(ctx_va + 0x64, rng.randint(1, 8))       # depthFunc
        r.write_u8(ctx_va + 0x65, rng.randint(0, 2))       # cullFace
        r.write_u8(ctx_va + 0x67, rng.randint(0, 7))       # stencil fail
        r.write_u8(ctx_va + 0x68, rng.randint(0, 7))       # stencil zfail
        r.write_u8(ctx_va + 0x69, rng.randint(0, 7))       # stencil zpass
        r.write_u8(ctx_va + 0x6a, rng.randint(1, 8))       # stencilFunc
        r.write_u8(ctx_va + 0x6b, rng.randint(0, 2))       # polygonMode
        r.write_u8(ctx_va + 0x6d, poly_off_en)             # polyOffsetEnables (bit 0)
        r.write_u8(ctx_va + 0x6e, rng.randint(0, 1))       # depthClamp

    # Targeted cases
    targeted = [
        (0x00, 0, 0, 0xFFFFFFFF, (0x00000000, 0x00000000, 0x00000000), "gc_opaque_no_stencil"),
        (0xFF, 1, 1, 0x12345678, (0x3F800000, 0xBF800000, 0x40400000), "gc_all8_stencil_polyoff"),
        (0x55, 1, 2, 0xF0F0A5A5, (0x80000000, 0x7FC01234, 0x7F800000), "gc_sparse_special_floats"),
        (0x100, 0, 3, 0x0000000F, (0x00000001, 0xFF800000, 0xC1200000), "gc_upper_blend_bit_only"),
    ]
    for bm, st, po, cm, flts, lbl in targeted:
        fill_ctx(bm, st, po, cm, flts)
        r.run_and_compare(0x029a6380, (ctx_va, draw_ctx_va), label=lbl)
        passed += 1

    # 25 randomized fuzz cases
    for i in range(25):
        bm = rng.choice([0, 1, 3, 0xFF, rng.randint(0, 0x1FF)])
        st = rng.choice([0, 1])
        po = rng.randint(0, 255)
        cm = rng.getrandbits(32)
        flts = tuple(rng.getrandbits(32) for _ in range(3))
        fill_ctx(bm, st, po, cm, flts)
        r.run_and_compare(0x029a6380, (ctx_va, draw_ctx_va), label=f"gc_fuzz_{i}")
        passed += 1

    return passed


def main():
    with tempfile.TemporaryDirectory(prefix="t12_nvn_test_") as td:
        lib = compile_hle_lib(Path(td))
        n_entries = lib.test_entry_count()
        pcs = [lib.test_entry_pc(i) for i in range(n_entries)]
        expected = [0x029d03f0, 0x029d9dc0, 0x029ca700, 0x01661000, 0x0166d670, 0x029a6380]
        assert pcs == expected, f"Registered PCs mismatch: {[hex(x) for x in pcs]}"
        print(f"Registered {n_entries} Tier-12 NVN HLEs: {[hex(x) for x in pcs]}")

        main_img = load_main_image()
        runner = DualRunner(lib, main_img)

        c1 = test_029d03f0_render_buffer_bind(runner)
        print(f"  [PASS] 0x029d03f0 (agl::RenderBuffer::bind):          {c1} cases")

        c2 = test_029ca700_and_029d9dc0_texture_activate(runner)
        print(f"  [PASS] 0x029ca700 + 0x029d9dc0 (TextureSampler):      {c2} cases")

        c3 = test_01661000_ubo_binder(runner)
        print(f"  [PASS] 0x01661000 (4-stage UBO binder):               {c3} cases")

        c4 = test_0166d670_draw_list_loop(runner)
        print(f"  [PASS] 0x0166d670 (field draw-list loop):             {c4} cases")

        c5 = test_029a6380_graphics_context_apply(runner)
        print(f"  [PASS] 0x029a6380 (sead::GraphicsContext::apply):     {c5} cases")

        total = c1 + c2 + c3 + c4 + c5
        print(f"ALL {total} UNICORN DIFFERENTIAL CASES PASSED (100% BIT-EXACT)!")


if __name__ == "__main__":
    main()
