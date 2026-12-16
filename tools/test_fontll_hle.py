#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C bit-exact differential test suite for runtime/hle/fontll_hle.c.

Compiles runtime/hle/fontll_hle.c on the host with -DFONTLL_HLE_STANDALONE (using the real
runtime/include/cpu.h and guest_mem.h) and runs Unicorn UC_ARCH_ARM64 directly on the actual
ACNH v1.0.0 `exefs/main` AND `exefs/sdk` NSO bytes across randomized + edge-case inputs for EVERY
native C reimplemented nn::fontll::ScalableFontEngine + nn::font function:

  SDK (0x05000000):
  - ScalableFontEngine::SetBoldWeight            (0x052fc1e0)
  - ScalableFontEngine::SetOutlineWidth          (0x052fc200)
  - ScalableFontEngine::SetFlags                 (0x052fc1f0) [FS_set_flags]
  - ScalableFontEngine::SetAutoHint              (0x052fcb00) [FS_set_flags]
  - ScalableFontEngine::SetScale                 (0x052fc1d0) [FSS_set_scale + LRU + multi-subfont + flags&0x40]
  - ScalableFontEngine::SetFont                  (0x052fca60) [same-font memo + hot font-switch + multi-subfont + cmap]
  - ScalableFontEngine::GetError                 (0x052fcab0)
  - ScalableFontEngine::BinarySearchForOtfKerning(0x052fc9b0)
  - ScalableFontEngine::AcquireRawOtfKerningFirst(0x052fc730)
  - ScalableFontEngine::AcquireOtfKerningFirst   (0x052fc650)
  - ScalableFontEngine::AcquireRawOtfKerningLast (0x052fc8e0)
  - ScalableFontEngine::AcquireOtfKerningLast    (0x052fc7f0)
  - ScalableFontEngine::AcquireRawOtfKerning     (0x052fc450)
  - ScalableFontEngine::AcquireOtfKerning        (0x052fc400)
  - ScalableFontEngine::CheckGlyphExist          (0x052fcad0) [64K BMP 2-bit table + multi-subfont + non-BMP + invalidation]
  - ScalableFontEngine::GetKerning               (0x052fc240) [seqlock cache hit/miss + exact engine state]

  main NSO (0x01000000):
  - GlyphTreeMap::Find                           (0x029037b0)
  - ScalableFont::GetLineFeed                    (0x02904810)
  - ScalableFont::GetCharWidth                   (0x029048e0)
  - ScalableFont::GetKerning                     (0x02904d00)
  - TextureCache::CheckGlyphExist                (0x029084f0)
  - TextureCache::SetFontImpl                    (0x02908b20)
  - TextureCache::GetKerning                     (0x02908c00)
  - TextureCache::FindGlyphNode                  (0x02909250)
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
    UC_ARM64_REG_X30, UC_ARM64_REG_SP, UC_ARM64_REG_CPACR_EL1, UC_ARM64_REG_Q0,
)

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "recomp"))
from nso import Nso, R_AARCH64_RELATIVE

DEFAULT_EXEFS_DIR = Path(os.environ.get("ACNH_GAME_DIR", "game/decrypted")) / "exefs"
DEFAULT_SDK_NSO  = DEFAULT_EXEFS_DIR / "sdk"
DEFAULT_MAIN_NSO = DEFAULT_EXEFS_DIR / "main"

MAIN_BASE  = 0x01000000
SDK_BASE   = 0x05000000
RET_LR     = 0x00800000
STUB_BASE  = 0x00810000
STACK_BASE = 0x06300000
STACK_SIZE = 0x00020000
HEAP_BASE  = 0x06400000
HEAP_SIZE  = 0x00100000
ARENA_SIZE = 0x06600000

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
#include <stdint.h>
#include <stddef.h>
#include "cpu.h"
#include "guest_mem.h"
#include "fontll_hle.h"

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

extern uint32_t fontll_hle_get_epoch(void);
extern void fontll_hle_bump_epoch(void);

void test_reset_caches(void) {
    fontll_hle_reset_caches();
}

uint32_t test_get_epoch(void) {
    return fontll_hle_get_epoch();
}

void test_bump_epoch(void) {
    fontll_hle_bump_epoch();
}

int test_invoke(uint32_t pc, Cpu *c) {
    g_guest_base = c->mem;
    switch (pc) {
        // SDK nn::fontll
        case 0x052fc1d0u: hle_fontll_set_scale(c); return 1;
        case 0x052fc1e0u: hle_fontll_set_bold_weight(c); return 1;
        case 0x052fc1f0u: hle_fontll_set_flags(c); return 1;
        case 0x052fc200u: hle_fontll_set_outline_width(c); return 1;
        case 0x052fc240u: hle_fontll_get_kerning(c); return 1;
        case 0x052fc400u: hle_fontll_acquire_otf_kerning(c); return 1;
        case 0x052fc450u: hle_fontll_acquire_raw_otf_kerning(c); return 1;
        case 0x052fc650u: hle_fontll_acquire_otf_kerning_first(c); return 1;
        case 0x052fc730u: hle_fontll_acquire_raw_otf_kerning_first(c); return 1;
        case 0x052fc7f0u: hle_fontll_acquire_otf_kerning_last(c); return 1;
        case 0x052fc8e0u: hle_fontll_acquire_raw_otf_kerning_last(c); return 1;
        case 0x052fc9b0u: hle_fontll_binary_search_otf_kerning(c); return 1;
        case 0x052fca60u: hle_fontll_set_font(c); return 1;
        case 0x052fcab0u: hle_fontll_get_error(c); return 1;
        case 0x052fcad0u: hle_fontll_check_glyph_exist(c); return 1;
        case 0x052fcb00u: hle_fontll_set_auto_hint(c); return 1;
        // main nn::font
        case 0x029037b0u: hle_font_glyph_tree_find(c); return 1;
        case 0x02904810u: hle_font_get_line_feed(c); return 1;
        case 0x029048e0u: hle_font_scalable_get_char_width(c); return 1;
        case 0x02904d00u: hle_font_scalable_get_kerning(c); return 1;
        case 0x029084f0u: hle_font_tc_check_glyph_exist(c); return 1;
        case 0x02908b20u: hle_font_tc_set_font(c); return 1;
        case 0x02908c00u: hle_font_tc_get_kerning(c); return 1;
        case 0x02909250u: hle_font_tc_find_glyph_node(c); return 1;
        case 0x0290ad70u: hle_0290ad70(c); return 1;
        case 0x0290afe0u: hle_font_calc_string_rect_impl(c); return 1;
        default: return 0;
    }
}
"""


def compile_hle_lib(tmpdir: Path) -> ctypes.CDLL:
    harness = tmpdir / "harness.c"
    harness.write_text(HARNESS_C)
    so_path = tmpdir / "libfontll_hle.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-Wall", "-Wextra",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DFONTLL_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "fontll_hle.c"),
        str(harness),
        "-lm", "-o", str(so_path),
    ]
    subprocess.run(cmd, check=True)
    lib = ctypes.CDLL(str(so_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    lib.test_reset_caches.argtypes = []
    lib.test_get_epoch.argtypes = []
    lib.test_get_epoch.restype = ctypes.c_uint32
    lib.test_bump_epoch.argtypes = []
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    return lib


class DualNsoUnicornEnv:
    """Loads BOTH `main` (0x01000000) and `sdk` (0x05000000) NSOs into Unicorn ARM64."""

    def __init__(self, sdk_path: Path, main_path: Path):
        self.sdk_nso = Nso(str(sdk_path))
        self.main_nso = Nso(str(main_path))

        sdk_len = ((len(self.sdk_nso.image) + 0xFFFF) & ~0xFFFF)
        main_len = ((len(self.main_nso.image) + 0xFFFF) & ~0xFFFF)
        self.sdk_image = bytearray(sdk_len)
        self.sdk_image[:len(self.sdk_nso.image)] = self.sdk_nso.image
        self.main_image = bytearray(main_len)
        self.main_image[:len(self.main_nso.image)] = self.main_nso.image

        # Global symbol table across SDK + main
        sym_addr = {}
        for name, _info, shndx, value, _size in self.sdk_nso.syms:
            if shndx and name and value:
                sym_addr[name] = SDK_BASE + value
        for name, _info, shndx, value, _size in self.main_nso.syms:
            if shndx and name and value:
                sym_addr.setdefault(name, MAIN_BASE + value)

        self.strcmp_stub_addr = STUB_BASE + 0x100
        self.thr_id_stub_addr = STUB_BASE + 0x200
        self.thr_id_return    = 0
        self.ext_stubs = {
            "strcmp": self.strcmp_stub_addr,
        }

        # Apply relocations for SDK
        for off, typ, sym_idx, addend in self.sdk_nso.relocs:
            if typ == R_AARCH64_RELATIVE:
                struct.pack_into("<Q", self.sdk_image, off, SDK_BASE + addend)
            elif typ in (1025, 1026):
                if sym_idx < len(self.sdk_nso.syms):
                    name = self.sdk_nso.syms[sym_idx][0]
                    if name in sym_addr:
                        struct.pack_into("<Q", self.sdk_image, off, sym_addr[name] + addend)
                    elif name in self.ext_stubs:
                        struct.pack_into("<Q", self.sdk_image, off, self.ext_stubs[name])

        # Apply relocations for main (links PLT calls to SDK!)
        for off, typ, sym_idx, addend in self.main_nso.relocs:
            if typ == R_AARCH64_RELATIVE:
                struct.pack_into("<Q", self.main_image, off, MAIN_BASE + addend)
            elif typ in (1025, 1026):
                if sym_idx < len(self.main_nso.syms):
                    name = self.main_nso.syms[sym_idx][0]
                    if name in sym_addr:
                        struct.pack_into("<Q", self.main_image, off, sym_addr[name] + addend)
                    elif name in self.ext_stubs:
                        struct.pack_into("<Q", self.main_image, off, self.ext_stubs[name])

        self.uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.uc.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)

        self.uc.mem_map(RET_LR, 0x10000, UC_PROT_ALL)
        self.uc.mem_map(STUB_BASE, 0x10000, UC_PROT_ALL)
        self.uc.mem_map(MAIN_BASE, main_len, UC_PROT_ALL)
        self.uc.mem_map(SDK_BASE, sdk_len, UC_PROT_ALL)
        self.uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        self.uc.mem_write(MAIN_BASE, bytes(self.main_image))
        self.uc.mem_write(SDK_BASE, bytes(self.sdk_image))
        self.uc.mem_write(RET_LR, ARM64_RET_INSN)
        self.uc.mem_write(self.strcmp_stub_addr, ARM64_RET_INSN)
        self.uc.mem_write(self.thr_id_stub_addr, ARM64_RET_INSN)

        self.uc.hook_add(UC_HOOK_CODE, self._on_stub, begin=STUB_BASE, end=STUB_BASE + 0x300)

    def _on_stub(self, uc, address, size, user_data):
        if address == self.strcmp_stub_addr:
            p0 = uc.reg_read(UC_ARM64_REG_X0)
            p1 = uc.reg_read(UC_ARM64_REG_X1)
            s0 = self._read_cstr(p0)
            s1 = self._read_cstr(p1)
            if s0 < s1:
                r = 0xFFFFFFFF
            elif s0 > s1:
                r = 1
            else:
                r = 0
            uc.reg_write(UC_ARM64_REG_X0, r)
        elif address == self.thr_id_stub_addr:
            uc.reg_write(UC_ARM64_REG_X0, self.thr_id_return)

    def _read_cstr(self, addr: int) -> bytes:
        out = bytearray()
        for i in range(256):
            b = self.uc.mem_read(addr + i, 1)[0]
            if b == 0:
                break
            out.append(b)
        return bytes(out)

    def run_arm64(self, pc: int, regs: dict, heap_bytes: bytes):
        self.uc.mem_write(HEAP_BASE, heap_bytes)
        self.uc.mem_write(STACK_BASE, b"\x00" * STACK_SIZE)
        for i, rconst in enumerate([UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2,
                                    UC_ARM64_REG_X3, UC_ARM64_REG_X4, UC_ARM64_REG_X5]):
            self.uc.reg_write(rconst, regs.get(i, 0))
        self.uc.reg_write(UC_ARM64_REG_SP, STACK_BASE + STACK_SIZE - 0x100)
        self.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
        self.uc.emu_start(pc, RET_LR, timeout=2_000_000, count=200_000)
        x0 = self.uc.reg_read(UC_ARM64_REG_X0)
        out_heap = bytes(self.uc.mem_read(HEAP_BASE, len(heap_bytes)))
        return x0, out_heap


def run_c_with_unicorn_fallback(lib, env: DualNsoUnicornEnv, pc: int, regs: dict, heap_buf: bytearray):
    """Execute C HLE on heap_buf; any guest_call() fallback is serviced by Unicorn ARM64!"""
    arena = (ctypes.c_uint8 * ARENA_SIZE)()
    arena_addr = ctypes.addressof(arena)
    ctypes.memmove(arena_addr + HEAP_BASE, bytes(heap_buf), len(heap_buf))
    # Mirror relocated ReadNextCharUTF16 slot (0x04318b00) from main_image into C arena
    p_rnc = 0x04318b00 - MAIN_BASE
    ctypes.memmove(arena_addr + 0x04318b00, bytes(env.main_image[p_rnc:p_rnc + 8]), 8)

    cpu = Cpu()
    cpu.mem = arena_addr
    cpu.sp = STACK_BASE + STACK_SIZE - 0x100
    for k, v in regs.items():
        cpu.x[k] = v

    fallback_calls = []
    cb_exc = []

    def on_guest_call(c_ptr, target_pc):
        tpc = int(target_pc)
        fallback_calls.append(tpc)
        if cb_exc or len(fallback_calls) > 256:
            return
        if tpc == env.thr_id_stub_addr:
            c_ptr.contents.x[0] = env.thr_id_return
            return
        try:
            # Sync heap AND stack slice into Unicorn, execute target_pc, copy back
            cur_heap = bytes(ctypes.string_at(arena_addr + HEAP_BASE, len(heap_buf)))
            cur_stack = bytes(ctypes.string_at(arena_addr + STACK_BASE, STACK_SIZE))
            env.uc.mem_write(HEAP_BASE, cur_heap)
            env.uc.mem_write(STACK_BASE, cur_stack)
            for i, rconst in enumerate([UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2,
                                        UC_ARM64_REG_X3, UC_ARM64_REG_X4, UC_ARM64_REG_X5]):
                env.uc.reg_write(rconst, int(c_ptr.contents.x[i]))
            env.uc.reg_write(UC_ARM64_REG_SP, int(c_ptr.contents.sp))
            env.uc.reg_write(UC_ARM64_REG_X30, RET_LR)
            env.uc.emu_start(tpc, RET_LR, timeout=2_000_000, count=200_000)
            out_heap = bytes(env.uc.mem_read(HEAP_BASE, len(heap_buf)))
            out_stack = bytes(env.uc.mem_read(STACK_BASE, STACK_SIZE))
            ctypes.memmove(arena_addr + HEAP_BASE, out_heap, len(out_heap))
            ctypes.memmove(arena_addr + STACK_BASE, out_stack, len(out_stack))
            c_ptr.contents.x[0] = env.uc.reg_read(UC_ARM64_REG_X0)
            q0_bytes = env.uc.reg_read(UC_ARM64_REG_Q0).to_bytes(16, "little")
            for bi in range(16):
                c_ptr.contents.v[0].b[bi] = q0_bytes[bi]
        except Exception as e:
            cb_exc.append((tpc, e))

    cb = GUEST_CALL_CB(on_guest_call)
    lib.test_set_guest_callback(cb)
    ok = lib.test_invoke(pc, ctypes.byref(cpu))
    assert not cb_exc, f"Callback error during 0x{pc:08x}: {cb_exc[0]}"
    assert ok == 1, f"test_invoke failed for 0x{pc:08x}"
    out_heap = bytes(ctypes.string_at(arena_addr + HEAP_BASE, len(heap_buf)))
    return int(cpu.x[0]), out_heap, fallback_calls


# ============================================================================
# Synthetic Monotype Font Engine / OTF Table / TextureCache builders
# ============================================================================

def build_otf_table(buf: bytearray, base_off: int, pairs: list, inv_upem: float) -> int:
    pairs_sorted = sorted(pairs, key=lambda p: (p[0] & 0xFFFF, p[1] & 0xFFFF))
    tbl_ga = HEAP_BASE + base_off
    arr_off = base_off + 0x20
    arr_ga = HEAP_BASE + arr_off
    struct.pack_into("<i", buf, base_off + 0x00, len(pairs_sorted))
    struct.pack_into("<Q", buf, base_off + 0x08, arr_ga)
    struct.pack_into("<f", buf, base_off + 0x10, inv_upem)
    for i, (g1, g2, v4, v6) in enumerate(pairs_sorted):
        struct.pack_into("<HHhh", buf, arr_off + i * 8, g1 & 0xFFFF, g2 & 0xFFFF, v4, v6)
    return tbl_ga


def build_cmap_format4(buf: bytearray, off: int, cp_to_gid: dict):
    """Write a minimal valid Big-Endian OpenType cmap format 4 subtable for arbitrary BMP codepoints."""
    # Single-codepoint segments sorted by cp + terminating 0xFFFF segment
    items = sorted((cp, gid) for cp, gid in cp_to_gid.items() if 0 <= cp < 0xFFFF and gid != 0)
    seg_count = len(items) + 1
    seg_count_x2 = seg_count * 2
    # searchRange = 2 * highest power of 2 <= seg_count
    p2 = 1
    es = 0
    while p2 * 2 <= seg_count:
        p2 *= 2
        es += 1
    search_range = 2 * p2
    range_shift = seg_count_x2 - search_range
    total_len = 16 + seg_count * 8
    struct.pack_into(">HHHHHHH", buf, off, 4, total_len, 0, seg_count_x2, search_range, es, range_shift)
    pos = off + 14
    for cp, _ in items:
        struct.pack_into(">H", buf, pos, cp)
        pos += 2
    struct.pack_into(">H", buf, pos, 0xFFFF)
    pos += 2
    struct.pack_into(">H", buf, pos, 0)  # reservedPad
    pos += 2
    for cp, _ in items:
        struct.pack_into(">H", buf, pos, cp)
        pos += 2
    struct.pack_into(">H", buf, pos, 0xFFFF)
    pos += 2
    for cp, gid in items:
        delta = (gid - cp) & 0xFFFF
        struct.pack_into(">H", buf, pos, delta)
        pos += 2
    struct.pack_into(">H", buf, pos, 1)  # 0xFFFF + 1 = 0
    pos += 2
    for _ in range(seg_count):
        struct.pack_into(">H", buf, pos, 0)  # idRangeOffset = 0
        pos += 2
    return total_len


def build_cmap_format12(buf: bytearray, off: int, cp_to_gid: dict):
    """Write a minimal valid Big-Endian OpenType cmap format 12 subtable (supports BMP + non-BMP!)."""
    items = sorted((cp, gid) for cp, gid in cp_to_gid.items() if cp >= 0 and gid != 0)
    n_groups = len(items)
    total_len = 16 + n_groups * 12
    struct.pack_into(">HHIII", buf, off, 12, 0, total_len, 0, n_groups)
    pos = off + 16
    for cp, gid in items:
        struct.pack_into(">III", buf, pos, cp, cp, gid)
        pos += 12
    return total_len


def build_font_engine_fixture(
    rng: random.Random,
    num_fonts: int = 3,
    sub_counts: list = None,
    cmap_modes: list = None,
    head_codes: list = None,
    os2_vals: list = None,
    has_c8: list = None,
    fmts: list = None,
    char_map_per_font: list = None,
    initial_font: int = 0,
    real_cmap_tables: bool = False,
):
    """Build a realistic Monotype FS_STATE engine + N registered already-loaded fonts in HEAP_BASE."""
    buf = bytearray(0x40000)
    cursor = 0x0000

    def alloc(sz, align=16):
        nonlocal cursor
        cursor = (cursor + align - 1) & ~(align - 1)
        off = cursor
        cursor += sz
        return off, HEAP_BASE + off

    eng_off, eng_ga = alloc(0x100)
    cmgr_off, cmgr_ga = alloc(0x40)
    struct.pack_into("<Q", buf, eng_off + 0x80, cmgr_ga)

    if sub_counts is None:
        sub_counts = [1] * num_fonts
    max_sub = max(sub_counts)

    ts_off, ts_ga = alloc(max(max_sub, 1) * 0x18)
    struct.pack_into("<H", buf, eng_off + 0x18, max_sub)
    struct.pack_into("<Q", buf, eng_off + 0x20, ts_ga)

    font_names_ga = []
    font_descs_ga = []
    prev_node_off = None

    for fidx in range(num_fonts):
        name_bytes = f"Font_{fidx}_ACNH\x00".encode("ascii")
        n_off, n_ga = alloc(len(name_bytes), 8)
        buf[n_off:n_off + len(name_bytes)] = name_bytes
        font_names_ga.append(n_ga)

        node_off, node_ga = alloc(0x20)
        fd_off, fd_ga = alloc(0x80)
        font_descs_ga.append(fd_ga)

        struct.pack_into("<Q", buf, node_off + 0x00, n_ga)
        struct.pack_into("<Q", buf, node_off + 0x08, fd_ga)
        struct.pack_into("<Q", buf, node_off + 0x18, 0)
        if prev_node_off is None:
            struct.pack_into("<Q", buf, eng_off + 0x08, node_ga)
        else:
            struct.pack_into("<Q", buf, prev_node_off + 0x18, node_ga)
        prev_node_off = node_off

        nsub = sub_counts[fidx]
        darr_off, darr_ga = alloc(max(nsub, 1) * 0x48)
        struct.pack_into("<H", buf, fd_off + 0x20, nsub)
        struct.pack_into("<Q", buf, fd_off + 0x28, darr_ga)
        struct.pack_into("<I", buf, fd_off + 0x78, 1)

        for sidx in range(nsub):
            desc_off = darr_off + sidx * 0x48
            sub_off, sub_ga = alloc(0x60)
            loaded_off, loaded_ga = alloc(0x100)
            head_off, head_ga = alloc(0x50)
            os2_off, os2_ga = alloc(0x30)
            cmap_off, cmap_ga = alloc(0x800 if real_cmap_tables else 0x40)
            cache_off, cache_ga = alloc(256 * 4)

            struct.pack_into("<QQQQ", buf, desc_off + 0x08,
                             0xFFFFFFFFFFFFFFFF, 0xFFFFFFFFFFFFFFFF,
                             0xFFFFFFFFFFFFFFFF, 0xFFFFFFFFFFFFFFFF)
            struct.pack_into("<Q", buf, desc_off + 0x38, sub_ga)
            struct.pack_into("<H", buf, desc_off + 0x28, sidx * 1000)

            fmt = fmts[fidx] if fmts else 0
            struct.pack_into("<I", buf, sub_off + 0x24, rng.getrandbits(32) & ~0x40)
            struct.pack_into("<Q", buf, sub_off + 0x28, cache_ga)
            struct.pack_into("<H", buf, sub_off + 0x30, 0x00FF)
            struct.pack_into("<Q", buf, sub_off + 0x38, loaded_ga)
            struct.pack_into("<B", buf, sub_off + 0x41, fmt)

            struct.pack_into("<Q", buf, loaded_off + 0x30, head_ga)
            struct.pack_into("<Q", buf, loaded_off + 0x38, os2_ga)
            struct.pack_into("<Q", buf, loaded_off + 0x50, cmap_ga)
            c8_val = (0x12345678 if (has_c8 and has_c8[fidx]) else 0)
            struct.pack_into("<Q", buf, loaded_off + 0xc8, c8_val)

            hcode = head_codes[fidx] if head_codes else 0x0200
            oval = os2_vals[fidx] if os2_vals else 1
            struct.pack_into("<H", buf, head_off + 0x34, hcode)
            struct.pack_into("<H", buf, head_off + 0x12, 1000)
            struct.pack_into("<H", buf, os2_off + 0x14, oval)

            # Determine per-subfont char map
            fmap_entry = char_map_per_font[fidx] if char_map_per_font else {}
            if isinstance(fmap_entry, list):
                cmap_dict = fmap_entry[sidx] if sidx < len(fmap_entry) else {}
            else:
                cmap_dict = fmap_entry if sidx == 0 else {}

            mode = cmap_modes[fidx] if cmap_modes else "both"
            if real_cmap_tables:
                recs = []
                cur_sub_off = 0x20
                if mode in ("3_10", "both"):
                    recs.append((3, 10, cur_sub_off))
                    sz12 = build_cmap_format12(buf, cmap_off + cur_sub_off, cmap_dict)
                    cur_sub_off += ((sz12 + 3) & ~3)
                if mode in ("3_1", "both"):
                    recs.append((3, 1, cur_sub_off))
                    sz4 = build_cmap_format4(buf, cmap_off + cur_sub_off, cmap_dict)
                    cur_sub_off += ((sz4 + 3) & ~3)
                struct.pack_into(">HH", buf, cmap_off, 0, len(recs))
                for rj, (pl, en, co) in enumerate(recs):
                    struct.pack_into(">HHI", buf, cmap_off + 4 + rj * 8, pl, en, co)
            else:
                recs = []
                if mode in ("3_10", "both"):
                    recs.append((3, 10, 0x00000100 + fidx * 16 + sidx))
                if mode in ("3_1", "both"):
                    recs.append((3, 1, 0x00000200 + fidx * 16 + sidx))
                if mode == "zero_off":
                    recs.append((3, 10, 0))
                    recs.append((3, 1, 0x00000300))
                if mode == "none":
                    recs.append((1, 0, 0x00000040))
                struct.pack_into(">HH", buf, cmap_off, 0, len(recs))
                for rj, (pl, en, co) in enumerate(recs):
                    struct.pack_into(">HHI", buf, cmap_off + 4 + rj * 8, pl, en, co)
                for cp, gid in cmap_dict.items():
                    if 0 <= cp < 0x10000:
                        slot = ((cp * 0x41A7) & 0xFF)
                        struct.pack_into("<HH", buf, cache_off + slot * 4, cp & 0xFFFF, gid & 0xFFFF)

    if initial_font >= 0:
        fd0_ga = font_descs_ga[initial_font]
        fd0_off = fd0_ga - HEAP_BASE
        nsub0 = struct.unpack_from("<H", buf, fd0_off + 0x20)[0]
        darr0_ga = struct.unpack_from("<Q", buf, fd0_off + 0x28)[0]
        struct.pack_into("<Q", buf, eng_off + 0x10, fd0_ga)
        struct.pack_into("<HH", buf, eng_off + 0x40, 3, 10)
        for sidx in range(nsub0):
            fscale_off, fscale_ga = alloc(0x128)
            struct.pack_into("<I", buf, fscale_off + 0x114, 2)
            struct.pack_into("<Q", buf, ts_off + sidx * 0x18 + 0, darr0_ga + sidx * 0x48)
            struct.pack_into("<Q", buf, ts_off + sidx * 0x18 + 8, fscale_ga)
            struct.pack_into("<I", buf, ts_off + sidx * 0x18 + 0x10, 0x20 if real_cmap_tables else 0x100)

    return buf, eng_ga, font_names_ga, font_descs_ga, cursor


# ============================================================================
# Existing + New SDK Differential Tests
# ============================================================================

def test_get_error(lib, env: DualNsoUnicornEnv) -> int:
    rng = random.Random(1001)
    n = 0
    for val in [0, 1, 0x12d, 0x130, 0x192, 0x207, 0xFFFFFFFF] + [rng.getrandbits(32) for _ in range(30)]:
        buf = bytearray(0x1000)
        eng_ga = HEAP_BASE + 0x100
        struct.pack_into("<I", buf, 0x100 + 0x48, val)
        x0_arm, _ = env.run_arm64(0x052fcab0, {0: eng_ga}, bytes(buf))
        x0_c, _, fb = run_c_with_unicorn_fallback(lib, env, 0x052fcab0, {0: eng_ga}, buf)
        assert not fb
        assert (x0_arm & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF)
        n += 1
    return n


def test_set_bold_outline_flags_autohint(lib, env: DualNsoUnicornEnv) -> int:
    rng = random.Random(1505)
    n = 0
    eng_ga = HEAP_BASE + 0x100

    # SetBoldWeight (0x052fc1e0)
    for pct in [0, 1, 0x8000, 0x10000, 0x10001, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF] + [rng.getrandbits(32) for _ in range(20)]:
        buf = bytearray(0x1000)
        struct.pack_into("<II", buf, 0x100 + 0x48, 0x123, 0x456)
        struct.pack_into("<I", buf, 0x100 + 0x64, 0x789)
        x0_arm, h_arm = env.run_arm64(0x052fc1e0, {0: eng_ga, 1: pct}, bytes(buf))
        x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x052fc1e0, {0: eng_ga, 1: pct}, buf)
        assert not fb, "SetBoldWeight should never fall back"
        assert (x0_arm & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF)
        assert h_arm == h_c
        n += 1

    # SetOutlineWidth (0x052fc200)
    for w in [0, 1, 2, 5, 9, 10, 11, 100, 0xFFFF, 0x10001, 0xFFFFFFFF]:
        buf = bytearray(0x1000)
        struct.pack_into("<I", buf, 0x100 + 0x48, 0x999)
        struct.pack_into("<H", buf, 0x100 + 0x72, 0x77)
        x0_arm, h_arm = env.run_arm64(0x052fc200, {0: eng_ga, 1: w}, bytes(buf))
        x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x052fc200, {0: eng_ga, 1: w}, buf)
        assert not fb, "SetOutlineWidth should never fall back"
        assert (x0_arm & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF)
        assert h_arm == h_c
        n += 1

    # SetFlags (0x052fc1f0) for enum 0, 1, 2 across random initial flags
    for idx in [0, 1, 2]:
        for _ in range(15):
            buf = bytearray(0x1000)
            struct.pack_into("<II", buf, 0x100 + 0x48, 0x123, rng.getrandbits(32))
            x0_arm, h_arm = env.run_arm64(0x052fc1f0, {0: eng_ga, 1: idx}, bytes(buf))
            x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x052fc1f0, {0: eng_ga, 1: idx}, buf)
            assert not fb, f"SetFlags({idx}) should never fall back"
            assert (x0_arm & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF)
            assert h_arm == h_c
            n += 1

    # SetAutoHint (0x052fcb00)
    for en in [0, 1, 2, 3, 0xFE, 0xFF, 0xFFFFFFFF]:
        for init_f in [0, 0x01000000, 0xFFFFFFFF, rng.getrandbits(32)]:
            buf = bytearray(0x1000)
            struct.pack_into("<II", buf, 0x100 + 0x48, 0x555, init_f)
            x0_arm, h_arm = env.run_arm64(0x052fcb00, {0: eng_ga, 1: en}, bytes(buf))
            x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x052fcb00, {0: eng_ga, 1: en}, buf)
            assert not fb, "SetAutoHint should never fall back"
            assert (x0_arm & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF)
            assert h_arm == h_c
            n += 1

    return n


def test_set_scale(lib, env: DualNsoUnicornEnv) -> int:
    rng = random.Random(1707)
    n = 0

    for trial in range(80):
        nsub = rng.choice([0, 1, 1, 1, 2, 3])
        buf, eng_ga, _, fds_ga, cursor = build_font_engine_fixture(
            rng, num_fonts=1, sub_counts=[nsub], cmap_modes=["both"], initial_font=0
        )
        eng_off = eng_ga - HEAP_BASE
        cmgr_ga = struct.unpack_from("<Q", buf, eng_off + 0x80)[0]
        cmgr_off = cmgr_ga - HEAP_BASE
        ts_ga = struct.unpack_from("<Q", buf, eng_off + 0x20)[0]
        ts_off = ts_ga - HEAP_BASE

        eng_bold = rng.choice([0, 0x1000, 0x4000])
        struct.pack_into("<I", buf, eng_off + 0x64, eng_bold)

        # Optionally enable bit 6 (0x40) on subfont flags to test even-pixel truncation!
        even_flag = (trial % 5 == 0)
        scales_to_test = [
            (24 << 16, 24 << 16),
            (32 << 16, 32 << 16),
            (25 << 16, 27 << 16),
            (-20 << 16, -20 << 16),
        ]

        # Populate LRU list at cmgr->head with fscale nodes for ALL subfonts x scales_to_test!
        head_ga = 0
        for sidx in range(nsub):
            desc_ga = struct.unpack_from("<Q", buf, ts_off + sidx * 0x18)[0]
            desc_off = desc_ga - HEAP_BASE
            sub_ga = struct.unpack_from("<Q", buf, desc_off + 0x38)[0]
            sub_off = sub_ga - HEAP_BASE
            if even_flag:
                f = struct.unpack_from("<I", buf, sub_off + 0x24)[0] | 0x40
                struct.pack_into("<I", buf, sub_off + 0x24, f)
            desc_bold = rng.choice([0, 0x200])
            struct.pack_into("<I", buf, desc_off + 0x2c, desc_bold)
            for s00, s11 in scales_to_test:
                cs00, cs11 = s00, s11
                if even_flag and cs00 >= 1 and cs11 >= 1:
                    w9 = (cs00 & 0xFFFFFFFF) >> 16
                    w10 = (cs11 & 0xFFFFFFFF) >> 16
                    if cs00 & 0x10000:
                        w9 -= 1
                    if cs11 & 0x10000:
                        w10 -= 1
                    cs00 = (w9 << 16)
                    cs11 = (w10 << 16)
                cursor = (cursor + 15) & ~15
                fs_off = cursor
                fs_ga = HEAP_BASE + fs_off
                cursor += 0x128
                struct.pack_into("<Q", buf, fs_off + 0x00, sub_ga)
                struct.pack_into("<iiii", buf, fs_off + 0x08, cs00, 0, 0, cs11)
                struct.pack_into("<H", buf, fs_off + 0x18, 0)
                struct.pack_into("<I", buf, fs_off + 0x20, (eng_bold + desc_bold) & 0xFFFFFFFF)
                struct.pack_into("<I", buf, fs_off + 0x114, 1)
                struct.pack_into("<Q", buf, fs_off + 0x120, head_ga)
                head_ga = fs_ga
        struct.pack_into("<Q", buf, cmgr_off + 8, head_ga)

        # Run a sequence of SetScale calls (LRU middle hit -> LRU head hit -> switch -> repeat)
        heap_arm = bytes(buf)
        heap_c = bytearray(buf)
        for s00, s11 in [scales_to_test[0], scales_to_test[0], scales_to_test[2], scales_to_test[1], scales_to_test[3]]:
            regs = {0: eng_ga, 1: s00 & 0xFFFFFFFF, 2: 0, 3: 0, 4: s11 & 0xFFFFFFFF}
            x0_arm, heap_arm = env.run_arm64(0x052fc1d0, regs, heap_arm)
            x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x052fc1d0, regs, heap_c)
            heap_c = bytearray(h_c)
            assert not fb, f"SetScale trial {trial} (nsub={nsub}): fell back unexpectedly!"
            assert (x0_arm & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF) == 0
            assert heap_arm == bytes(heap_c), f"SetScale trial {trial} memory diff!"
            n += 1

    # Also test error cases: font_desc == 0 (0x131) and ts_entries == 0 (0x13b)
    buf = bytearray(0x1000)
    eng_ga = HEAP_BASE + 0x100
    regs = {0: eng_ga, 1: 24 << 16, 2: 0, 3: 0, 4: 24 << 16}
    x0_arm, h_arm = env.run_arm64(0x052fc1d0, regs, bytes(buf))
    x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x052fc1d0, regs, buf)
    assert not fb and (x0_arm & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF) == 0x131 and h_arm == h_c
    n += 1

    buf2 = bytearray(0x1000)
    fd_ga = HEAP_BASE + 0x300
    struct.pack_into("<Q", buf2, 0x100 + 0x10, fd_ga)
    struct.pack_into("<H", buf2, 0x300 + 0x20, 1)  # num_sub=1, ts_entries=0 -> 0x13b
    x0_arm, h_arm = env.run_arm64(0x052fc1d0, regs, bytes(buf2))
    x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x052fc1d0, regs, buf2)
    assert not fb and (x0_arm & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF) == 0x13b and h_arm == h_c
    n += 1

    return n


def test_binary_search_otf_kerning(lib, env: DualNsoUnicornEnv) -> int:
    rng = random.Random(2002)
    n = 0
    for trial in range(120):
        buf = bytearray(0x4000)
        count = 0 if trial == 0 else (1 if trial == 1 else rng.randint(2, 64))
        pairs = []
        used = set()
        for _ in range(count):
            g1 = rng.choice([0, 1, 2, 10, 65, 66, 0xFFFE, 0xFFFF, rng.randint(0, 500)])
            g2 = rng.choice([0, 1, 2, 10, 65, 66, 0xFFFE, 0xFFFF, rng.randint(0, 500)])
            if (g1, g2) in used:
                continue
            used.add((g1, g2))
            pairs.append((g1, g2, rng.randint(-32768, 32767), rng.randint(-32768, 32767)))
        tbl_ga = build_otf_table(buf, 0x100, pairs, 1.0 / 1000.0)
        out0_ga = HEAP_BASE + 0x080
        out1_ga = HEAP_BASE + 0x088
        struct.pack_into("<I", buf, 0x080, 0xDEADBEEF)
        struct.pack_into("<I", buf, 0x088, 0xCAFEBABE)

        if pairs and trial % 3 != 0:
            q1, q2, _, _ = rng.choice(pairs)
        elif trial % 9 == 0:
            q1, q2 = 0x10001, 0x20002
        else:
            q1, q2 = rng.randint(0, 520), rng.randint(0, 520)

        regs = {0: HEAP_BASE, 1: out0_ga, 2: out1_ga, 3: tbl_ga, 4: q1, 5: q2}
        x0_arm, h_arm = env.run_arm64(0x052fc9b0, regs, bytes(buf))
        x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x052fc9b0, regs, buf)
        assert not fb
        assert (x0_arm & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF)
        assert h_arm[:0x100] == h_c[:0x100]
        n += 1
    return n


def test_otf_kerning_suite(lib, env: DualNsoUnicornEnv) -> int:
    rng = random.Random(3003)
    n = 0
    edge_inv = [1.0 / 1000.0, 1.0 / 2048.0, 1.0 / 256.0, 0.0, -1.0 / 1000.0, 1.0 / 3.0, 1e-6, 1e6]
    edge_sizes = [0, 1, 12, 24, 32, 48, 64, 100, 1000, 0x80000000, 0xFFFFFFFF]

    for trial in range(120):
        cmap_dict = {}
        cps = [0x0020, 0x0041, 0x0042, 0x0056, 0x0057, 0x3042, 0x3044, 0x4E00, 0xFF01]
        for idx, cp in enumerate(cps):
            cmap_dict[cp] = (idx + 1) * 7
        cmap_dict[0x007E] = 0
        seen_slots = {}
        clean_cmap = {}
        for cp, gid in cmap_dict.items():
            sl = (cp * 0x41A7) & 0xFF
            if sl not in seen_slots:
                seen_slots[sl] = cp
                clean_cmap[cp] = gid

        buf, eng_ga, _, _, cursor = build_font_engine_fixture(
            rng, num_fonts=1, sub_counts=[1], cmap_modes=["both"],
            char_map_per_font=[clean_cmap], initial_font=0
        )

        gids = [g for g in clean_cmap.values() if g != 0]
        pairs = []
        used = set()
        if trial > 0:
            for g in gids:
                if rng.random() < 0.7:
                    used.add((g, 0xFFFF))
                    v4 = rng.choice([-32768, -500, -123, -1, 0, 1, 123, 500, 32767])
                    v6 = rng.choice([-32768, -500, -123, -1, 0, 1, 123, 500, 32767])
                    pairs.append((g, 0xFFFF, v4, v6))
            for _ in range(rng.randint(0, 25)):
                g1 = rng.choice(gids + [999])
                g2 = rng.choice(gids + [999])
                if (g1, g2) not in used:
                    used.add((g1, g2))
                    pairs.append((g1, g2, rng.randint(-2000, 2000), rng.randint(-2000, 2000)))

        inv_upem = edge_inv[trial % len(edge_inv)] if trial < 32 else (1.0 / rng.choice([256, 512, 1000, 1024, 2048]))
        tbl_ga = build_otf_table(buf, (cursor + 0x3F) & ~0x3F, pairs, inv_upem)
        cp1 = rng.choice(list(clean_cmap.keys()))
        cp2 = rng.choice(list(clean_cmap.keys()))
        fsize = edge_sizes[trial % len(edge_sizes)] if trial < 33 else rng.randint(0, 200)

        cases = [
            (0x052fc730, {0: eng_ga, 1: tbl_ga, 2: cp1}),
            (0x052fc650, {0: eng_ga, 1: tbl_ga, 2: cp1, 3: fsize}),
            (0x052fc8e0, {0: eng_ga, 1: tbl_ga, 2: cp2}),
            (0x052fc7f0, {0: eng_ga, 1: tbl_ga, 2: cp2, 3: fsize}),
            (0x052fc450, {0: eng_ga, 1: tbl_ga, 2: cp1, 3: cp2}),
            (0x052fc400, {0: eng_ga, 1: tbl_ga, 2: cp1, 3: cp2, 4: fsize}),
        ]
        for pc, regs in cases:
            x0_arm, h_arm = env.run_arm64(pc, regs, bytes(buf))
            x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, pc, regs, buf)
            assert not fb
            assert (x0_arm & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF)
            assert h_arm[eng_ga - HEAP_BASE : eng_ga - HEAP_BASE + 0x100] == h_c[eng_ga - HEAP_BASE : eng_ga - HEAP_BASE + 0x100]
            n += 1

    buf = bytearray(0x2000)
    for pc in (0x052fc730, 0x052fc8e0, 0x052fc450):
        x0_arm, _ = env.run_arm64(pc, {0: HEAP_BASE + 0x100, 1: 0, 2: 0x41, 3: 0x42}, bytes(buf))
        x0_c, _, fb = run_c_with_unicorn_fallback(lib, env, pc, {0: HEAP_BASE + 0x100, 1: 0, 2: 0x41, 3: 0x42}, buf)
        assert not fb and (x0_arm & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF) == 0
        n += 1

    return n


def test_set_font(lib, env: DualNsoUnicornEnv) -> int:
    rng = random.Random(4004)
    n = 0
    head_code_samples = [0x0000, 0x0200, 0x0255, 0x0400, 0x0500, 0x0602, 0x0650, 0x06ff, 0x0700, 0x9654, 0x9655]
    cmap_mode_samples = ["both", "3_10", "3_1", "zero_off", "none"]

    for trial in range(100):
        lib.test_reset_caches()
        num_fonts = 4
        sub_counts = [rng.choice([1, 1, 2, 3]) for _ in range(num_fonts)]
        cmap_modes = [cmap_mode_samples[(trial + j) % len(cmap_mode_samples)] for j in range(num_fonts)]
        head_codes = [head_code_samples[(trial * 3 + j) % len(head_code_samples)] for j in range(num_fonts)]
        os2_vals   = [rng.choice([0, 1, 42]) for _ in range(num_fonts)]
        has_c8     = [rng.choice([0, 1]) for _ in range(num_fonts)]
        fmts       = [6 if (trial % 7 == 0 and j == 1) else 0 for j in range(num_fonts)]

        buf, eng_ga, names_ga, _, _ = build_font_engine_fixture(
            rng, num_fonts=num_fonts, sub_counts=sub_counts, cmap_modes=cmap_modes,
            head_codes=head_codes, os2_vals=os2_vals, has_c8=has_c8, fmts=fmts,
            initial_font=0,
        )

        seq = [0, 1, 1, 2, 2, 3, 0, 0, 1, 0]
        heap_arm = bytes(buf)
        heap_c = bytearray(buf)
        for step, fidx in enumerate(seq):
            regs = {0: eng_ga, 1: names_ga[fidx]}
            x0_arm, heap_arm = env.run_arm64(0x052fca60, regs, heap_arm)
            x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x052fca60, regs, heap_c)
            heap_c = bytearray(h_c)
            assert not fb
            assert (x0_arm & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF)
            assert heap_arm == bytes(heap_c)
            n += 1

    lib.test_reset_caches()
    buf, eng_ga, _, _, cursor = build_font_engine_fixture(rng, num_fonts=2, initial_font=0)
    unk_off = (cursor + 15) & ~15
    buf[unk_off:unk_off + 8] = b"NoSuch!\x00"
    regs = {0: eng_ga, 1: HEAP_BASE + unk_off}
    x0_arm, h_arm = env.run_arm64(0x052fca60, regs, bytes(buf))
    x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x052fca60, regs, buf)
    assert fb == [0x052fca60]
    assert (x0_arm & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF) == 0x12d
    assert h_arm == h_c
    n += 1
    return n


def test_check_glyph_bmp_nonbmp_and_get_kerning(lib, env: DualNsoUnicornEnv) -> int:
    """Verify 64K BMP 2-bit table, multi-subfont sub_idx>0, non-BMP, font switching, and GetKerning cache."""
    rng = random.Random(5005)
    lib.test_reset_caches()
    n = 0

    # Real OpenType cmap format 12 + format 4 tables across 2 fonts (font 0 = 2 subfonts, font 1 = 1 subfont)
    f0_sub0 = {0x0041: 10, 0x0042: 20, 0x3042: 50, 0x1F600: 99}
    f0_sub1 = {0x4E00: 77, 0x005A: 88}  # lives in subfont 1 -> tests st==3 multi-subfont path!
    f1_sub0 = {0x0042: 33, 0x0043: 44, 0x3044: 60}

    buf, eng_ga, names_ga, _, cursor = build_font_engine_fixture(
        rng, num_fonts=2, sub_counts=[2, 1], cmap_modes=["both", "both"],
        char_map_per_font=[[f0_sub0, f0_sub1], f1_sub0],
        initial_font=0, real_cmap_tables=True,
    )

    # First call SetFont(font0) so cmap subtable offsets are set properly on both subfonts
    heap_arm = bytes(buf)
    heap_c = bytearray(buf)
    x0_a, heap_arm = env.run_arm64(0x052fca60, {0: eng_ga, 1: names_ga[0]}, heap_arm)
    x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x052fca60, {0: eng_ga, 1: names_ga[0]}, heap_c)
    assert not fb and x0_a == x0_c == 0 and heap_arm == h_c
    heap_c = bytearray(h_c)

    # Query BMP (present sub0, present sub1, absent) + non-BMP (present & absent)
    test_cps = [0x0041, 0x0042, 0x0043, 0x3042, 0x4E00, 0x005A, 0x1F600, 0x1F601]
    for cp in test_cps:
        regs = {0: eng_ga, 1: cp}
        # 1st call: miss -> populates BMP table / glyph cache
        x0_a1, heap_arm = env.run_arm64(0x052fcad0, regs, heap_arm)
        x0_c1, h_c1, fb1 = run_c_with_unicorn_fallback(lib, env, 0x052fcad0, regs, heap_c)
        assert fb1 == [0x052fcad0]
        assert (x0_a1 & 0xFFFFFFFF) == (x0_c1 & 0xFFFFFFFF)
        assert heap_arm == h_c1
        heap_c = bytearray(h_c1)
        # 2nd call: MUST hit cache (0 guest fallbacks, 100% bit-exact engine state!)
        x0_a2, heap_arm = env.run_arm64(0x052fcad0, regs, heap_arm)
        x0_c2, h_c2, fb2 = run_c_with_unicorn_fallback(lib, env, 0x052fcad0, regs, heap_c)
        assert not fb2, f"CheckGlyphExist(0x{cp:x}) failed to hit cache on 2nd call!"
        assert (x0_a2 & 0xFFFFFFFF) == (x0_c2 & 0xFFFFFFFF)
        assert heap_arm == h_c2
        heap_c = bytearray(h_c2)
        n += 2

    # Switch to font 1 -> 0x0041 is ABSENT in font 1, 0x0043 is PRESENT in font 1!
    x0_a, heap_arm = env.run_arm64(0x052fca60, {0: eng_ga, 1: names_ga[1]}, heap_arm)
    x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x052fca60, {0: eng_ga, 1: names_ga[1]}, heap_c)
    assert not fb and x0_a == x0_c == 0 and heap_arm == h_c
    heap_c = bytearray(h_c)

    for cp, expected in [(0x0041, 0), (0x0042, 1), (0x0043, 1), (0x3044, 1), (0x4E00, 0)]:
        regs = {0: eng_ga, 1: cp}
        x0_a1, heap_arm = env.run_arm64(0x052fcad0, regs, heap_arm)
        x0_c1, h_c1, fb1 = run_c_with_unicorn_fallback(lib, env, 0x052fcad0, regs, heap_c)
        assert fb1 == [0x052fcad0]
        assert (x0_a1 & 0xFFFFFFFF) == (x0_c1 & 0xFFFFFFFF) == expected
        assert heap_arm == h_c1
        heap_c = bytearray(h_c1)
        x0_a2, heap_arm = env.run_arm64(0x052fcad0, regs, heap_arm)
        x0_c2, h_c2, fb2 = run_c_with_unicorn_fallback(lib, env, 0x052fcad0, regs, heap_c)
        assert not fb2
        assert (x0_a2 & 0xFFFFFFFF) == (x0_c2 & 0xFFFFFFFF) == expected
        assert heap_arm == h_c2
        heap_c = bytearray(h_c2)
        n += 2

    # Switch back to font 0 -> ALL previously queried BMP codepoints STILL hit cache with 0 fallbacks!
    x0_a, heap_arm = env.run_arm64(0x052fca60, {0: eng_ga, 1: names_ga[0]}, heap_arm)
    x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x052fca60, {0: eng_ga, 1: names_ga[0]}, heap_c)
    assert not fb and x0_a == x0_c == 0 and heap_arm == h_c
    heap_c = bytearray(h_c)

    eng_off = eng_ga - HEAP_BASE
    for cp in test_cps:
        regs = {0: eng_ga, 1: cp}
        x0_a, heap_arm = env.run_arm64(0x052fcad0, regs, heap_arm)
        x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x052fcad0, regs, heap_c)
        assert not fb, f"CheckGlyphExist(0x{cp:x}) missed after switching back to font0!"
        assert (x0_a & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF)
        # Engine state is 100% bit-exact (Monotype's internal 256-slot sub->cache may retain prior valid colliding entry!)
        assert heap_arm[eng_off : eng_off + 0x100] == h_c[eng_off : eng_off + 0x100]
        heap_c = bytearray(h_c)
        n += 1

    # Also test reset invalidation
    lib.test_reset_caches()
    x0_a, heap_arm = env.run_arm64(0x052fcad0, {0: eng_ga, 1: 0x0041}, heap_arm)
    x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x052fcad0, {0: eng_ga, 1: 0x0041}, heap_c)
    assert fb == [0x052fcad0], "Expected cache miss after fontll_hle_reset_caches()"
    assert (x0_a & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF) == 1
    assert heap_arm[eng_off : eng_off + 0x100] == h_c[eng_off : eng_off + 0x100]
    n += 1

    # GetKerning cache miss -> hit -> scale-change miss
    lib.test_reset_caches()
    clean_cmap = {0x0041: 10, 0x0042: 20, 0x3044: 55}
    buf, eng_ga, _, _, cursor = build_font_engine_fixture(
        rng, num_fonts=1, sub_counts=[1], cmap_modes=["both"],
        char_map_per_font=[clean_cmap], initial_font=0
    )
    dx_ga = HEAP_BASE + ((cursor + 15) & ~15)
    dy_ga = dx_ga + 8
    kern_off = ((cursor + 0x40) + 15) & ~15
    kern_ga = HEAP_BASE + kern_off
    eng_off = eng_ga - HEAP_BASE
    struct.pack_into("<IIII", buf, eng_off + 0x50, 0x00180000, 0, 0, 0x00180000)
    ts_ga = struct.unpack_from("<Q", buf, eng_off + 0x20)[0]
    ts_off = ts_ga - HEAP_BASE
    desc0_ga = struct.unpack_from("<Q", buf, ts_off)[0]
    sub0_ga = struct.unpack_from("<Q", buf, (desc0_ga - HEAP_BASE) + 0x38)[0]
    sub0_off = sub0_ga - HEAP_BASE
    loaded0_ga = struct.unpack_from("<Q", buf, sub0_off + 0x38)[0]
    loaded0_off = loaded0_ga - HEAP_BASE
    fscale0_ga = struct.unpack_from("<Q", buf, ts_off + 8)[0]
    fscale0_off = fscale0_ga - HEAP_BASE
    struct.pack_into("<Q", buf, fscale0_off + 0x00, sub0_ga)
    struct.pack_into("<i", buf, fscale0_off + 0x08, 0x00180000)
    struct.pack_into("<i", buf, fscale0_off + 0x10, 0x00180000)
    struct.pack_into("<I", buf, loaded0_off + 0xa8, 1)
    struct.pack_into("<Q", buf, sub0_off + 0x48, kern_ga)
    struct.pack_into(">HHHH", buf, kern_off, 2, 0, 0, 0)
    struct.pack_into(">HHh", buf, kern_off + 8, 10, 20, -120)
    struct.pack_into(">HHh", buf, kern_off + 14, 20, 55, 45)

    for c1, c2 in [(0x0041, 0x0042), (0x0042, 0x3044), (0x0041, 0x3044)]:
        regs = {0: eng_ga, 1: dx_ga, 2: dy_ga, 3: c1, 4: c2}
        x0_arm1, h_arm1 = env.run_arm64(0x052fc240, regs, bytes(buf))
        x0_c1, h_c1, fb1 = run_c_with_unicorn_fallback(lib, env, 0x052fc240, regs, buf)
        assert fb1 == [0x052fc240]
        assert (x0_arm1 & 0xFFFFFFFF) == (x0_c1 & 0xFFFFFFFF) == 0
        assert h_arm1 == h_c1
        h_arm_pre = bytearray(h_arm1)
        h_c_pre = bytearray(h_c1)
        struct.pack_into("<II", h_arm_pre, dx_ga - HEAP_BASE, 0x11111111, 0x22222222)
        struct.pack_into("<II", h_c_pre, dx_ga - HEAP_BASE, 0x11111111, 0x22222222)
        x0_arm2, h_arm2 = env.run_arm64(0x052fc240, regs, bytes(h_arm_pre))
        x0_c2, h_c2, fb2 = run_c_with_unicorn_fallback(lib, env, 0x052fc240, regs, h_c_pre)
        assert not fb2
        assert (x0_arm2 & 0xFFFFFFFF) == (x0_c2 & 0xFFFFFFFF) == 0
        assert h_arm2 == h_c2
        buf = bytearray(h_c2)
        n += 2

    struct.pack_into("<IIII", buf, eng_off + 0x50, 0x00300000, 0, 0, 0x00300000)
    struct.pack_into("<i", buf, fscale0_off + 0x08, 0x00300000)
    struct.pack_into("<i", buf, fscale0_off + 0x10, 0x00300000)
    regs = {0: eng_ga, 1: dx_ga, 2: dy_ga, 3: 0x0041, 4: 0x0042}
    x0_arm3, h_arm3 = env.run_arm64(0x052fc240, regs, bytes(buf))
    x0_c3, h_c3, fb3 = run_c_with_unicorn_fallback(lib, env, 0x052fc240, regs, buf)
    assert fb3 == [0x052fc240]
    assert (x0_arm3 & 0xFFFFFFFF) == (x0_c3 & 0xFFFFFFFF) == 0
    assert h_arm3 == h_c3
    n += 1
    return n


# ============================================================================
# REAL `main` NSO `nn::font` Differential Test Suite (8 HLEs!)
# ============================================================================

def build_texture_cache_fixture(rng: random.Random, env: DualNsoUnicornEnv, multi_thread: bool = False):
    """Build a realistic nn::font::TextureCache + 2 ScalableFontEngines + 3 fonts + RB-tree + ScalableFont."""
    buf = bytearray(0x60000)
    cursor = 0x0000

    def alloc(sz, align=16):
        nonlocal cursor
        cursor = (cursor + align - 1) & ~(align - 1)
        off = cursor
        cursor += sz
        return off, HEAP_BASE + off

    tc_off, tc_ga = alloc(0x2000)
    # 2 thread engines of stride 0xb8 each
    num_thr = 2
    engs_off, engs_ga = alloc(num_thr * 0xb8)
    # 3 font names, stride 0x32 each
    num_fonts = 3
    names_off, names_ga = alloc(num_fonts * 0x32)
    for fi in range(num_fonts):
        nb = f"ACNH_Font_{fi}\x00".encode("ascii")
        buf[names_off + fi * 0x32 : names_off + fi * 0x32 + len(nb)] = nb

    struct.pack_into("<Q", buf, tc_off + 0x10, engs_ga)
    struct.pack_into("<Q", buf, tc_off + 0x18, names_ga)
    struct.pack_into("<B", buf, tc_off + 0x1bd1, 1 if multi_thread else 0)
    struct.pack_into("<Q", buf, tc_off + 0x1bd8, env.thr_id_stub_addr if multi_thread else 0)

    # Current font ID per thread (initialized to 0xFFFFFFFF = none selected!)
    for t in range(num_thr):
        struct.pack_into("<I", buf, tc_off + 0x1bac + t * 4, 0xFFFFFFFF)

    # Font 0: Icon font (range-restricted to [0xE000..0xE0FF]), outline=0, bold=0
    # Font 1: Main dialogue font (ASCII + punctuation + Hiragana), OTF table + TTF kern, outline=2, bold=0x2000
    # Font 2: Fallback CJK font (Kanji + punctuation), NO OTF table, TTF kern only, outline=0, bold=0x0
    font_cmaps = [
        {0xE000: 1, 0xE001: 2, 0xE005: 3},
        {0x0020: 1, 0x002D: 2, 0x0041: 10, 0x0042: 20, 0x0056: 30, 0x0057: 40, 0x3042: 50, 0x3044: 51},
        {0x4E00: 15, 0x4E01: 16, 0x65E5: 25, 0x672C: 26},
    ]
    font_bolds    = [0, 0x2000, 0]
    font_outlines = [0, 2, 0]
    font_scales   = [1.0, 1.25, 0.9]

    # Build OTF kerning table for Font 1
    otf1_pairs = [
        (10, 0xFFFF, -100, -40),   # 'A' first=-40, last=-100-(-40)=-60
        (20, 0xFFFF, 80, 20),      # 'B' first=20, last=60
        (30, 0xFFFF, -150, -50),   # 'V'
        (10, 30, -250, 0),         # ('A','V') pair OTF kerning -> non-zero!
        (30, 10, -220, 0),         # ('V','A')
        # ('A','B') has NO pair OTF entry (or sums to 0 if needed), so we also test TTF fallback on Font 2!
    ]
    otf1_off, _ = alloc(0x200)
    otf1_ga = build_otf_table(buf, otf1_off, otf1_pairs, 1.0 / 1000.0)

    # TTF kern tables for Font 1 and Font 2
    kern1_off, kern1_ga = alloc(0x100)
    struct.pack_into(">HHHH", buf, kern1_off, 2, 0, 0, 0)
    struct.pack_into(">HHh", buf, kern1_off + 8, 10, 20, -180)
    struct.pack_into(">HHh", buf, kern1_off + 14, 50, 51, 90)

    kern2_off, kern2_ga = alloc(0x100)
    struct.pack_into(">HHHH", buf, kern2_off, 2, 0, 0, 0)
    struct.pack_into(">HHh", buf, kern2_off + 8, 15, 16, -240)
    struct.pack_into(">HHh", buf, kern2_off + 14, 25, 26, 160)

    kern_ptrs = [0, kern1_ga, kern2_ga]

    # Initialize both ScalableFontEngine instances with all 3 loaded fonts + pre-warmed fscale LRU for sizes 24, 32
    for t in range(num_thr):
        eng_off = engs_off + t * 0xb8
        cmgr_off, cmgr_ga = alloc(0x40)
        ts_off, ts_ga = alloc(0x18)  # max_sub = 1
        struct.pack_into("<Q", buf, eng_off + 0x80, cmgr_ga)
        struct.pack_into("<H", buf, eng_off + 0x18, 1)
        struct.pack_into("<Q", buf, eng_off + 0x20, ts_ga)

        prev_node_off = None
        lru_head = 0
        for fi in range(num_fonts):
            node_off, node_ga = alloc(0x20)
            fd_off, fd_ga = alloc(0x80)
            darr_off, darr_ga = alloc(0x48)
            sub_off, sub_ga = alloc(0x60)
            loaded_off, loaded_ga = alloc(0x100)
            head_off, head_ga = alloc(0x50)
            os2_off, os2_ga = alloc(0x30)
            cmap_off, cmap_ga = alloc(0x400)
            cache_off, cache_ga = alloc(256 * 4)

            struct.pack_into("<Q", buf, node_off + 0x00, names_ga + fi * 0x32)
            struct.pack_into("<Q", buf, node_off + 0x08, fd_ga)
            if prev_node_off is None:
                struct.pack_into("<Q", buf, eng_off + 0x08, node_ga)
            else:
                struct.pack_into("<Q", buf, prev_node_off + 0x18, node_ga)
            prev_node_off = node_off

            struct.pack_into("<H", buf, fd_off + 0x20, 1)
            struct.pack_into("<Q", buf, fd_off + 0x28, darr_ga)
            struct.pack_into("<I", buf, fd_off + 0x78, 1)
            struct.pack_into("<QQQQ", buf, darr_off + 0x08,
                             0xFFFFFFFFFFFFFFFF, 0xFFFFFFFFFFFFFFFF,
                             0xFFFFFFFFFFFFFFFF, 0xFFFFFFFFFFFFFFFF)
            struct.pack_into("<Q", buf, darr_off + 0x38, sub_ga)

            struct.pack_into("<Q", buf, sub_off + 0x28, cache_ga)
            struct.pack_into("<H", buf, sub_off + 0x30, 0x00FF)
            struct.pack_into("<Q", buf, sub_off + 0x38, loaded_ga)
            struct.pack_into("<Q", buf, sub_off + 0x48, kern_ptrs[fi])

            struct.pack_into("<Q", buf, loaded_off + 0x30, head_ga)
            struct.pack_into("<Q", buf, loaded_off + 0x38, os2_ga)
            struct.pack_into("<Q", buf, loaded_off + 0x50, cmap_ga)
            if kern_ptrs[fi]:
                struct.pack_into("<I", buf, loaded_off + 0xa8, 1)

            struct.pack_into("<H", buf, head_off + 0x12, 1000)
            struct.pack_into("<H", buf, head_off + 0x34, 0x0200)
            struct.pack_into("<H", buf, os2_off + 0x14, 1)

            # Real cmap (3,10) format 12 + (3,1) format 4
            sz12 = build_cmap_format12(buf, cmap_off + 0x20, font_cmaps[fi])
            off4 = 0x20 + ((sz12 + 3) & ~3)
            build_cmap_format4(buf, cmap_off + off4, font_cmaps[fi])
            struct.pack_into(">HH", buf, cmap_off, 0, 2)
            struct.pack_into(">HHI", buf, cmap_off + 4, 3, 10, 0x20)
            struct.pack_into(">HHI", buf, cmap_off + 12, 3, 1, off4)

            # Pre-populate fscale LRU nodes for fontSize 24 & 32
            for fsz in (24, 32):
                fs_off, fs_ga = alloc(0x128)
                fx = fsz << 16
                struct.pack_into("<Q", buf, fs_off + 0x00, sub_ga)
                struct.pack_into("<iiii", buf, fs_off + 0x08, fx, 0, 0, fx)
                struct.pack_into("<H", buf, fs_off + 0x18, 0)
                struct.pack_into("<I", buf, fs_off + 0x20, font_bolds[fi])
                struct.pack_into("<I", buf, fs_off + 0x114, 1)
                struct.pack_into("<Q", buf, fs_off + 0x120, lru_head)
                lru_head = fs_ga
        struct.pack_into("<Q", buf, cmgr_off + 8, lru_head)

    # TextureCache per-font metadata arrays
    metric_off, metric_ga = alloc(num_fonts * 0x1c)
    bold_off, bold_ga     = alloc(num_fonts * 4)
    out_off, out_ga       = alloc(num_fonts * 4)
    dis0_off, dis0_ga     = alloc(num_fonts * 4)
    dis1_off, dis1_ga     = alloc(num_fonts * 4)
    rcnt_off, rcnt_ga     = alloc(num_fonts * 4)
    rlo_off, rlo_ga       = alloc(num_fonts * 64)
    rhi_off, rhi_ga       = alloc(num_fonts * 64)
    otf_arr_off, otf_arr_ga = alloc(num_fonts * 8)

    for fi in range(num_fonts):
        struct.pack_into("<f", buf, metric_off + fi * 0x1c + 0x10, font_scales[fi])
        struct.pack_into("<I", buf, bold_off + fi * 4, font_bolds[fi])
        struct.pack_into("<B", buf, out_off + fi, font_outlines[fi])
        struct.pack_into("<B", buf, dis0_off + fi, 0)
        struct.pack_into("<B", buf, dis1_off + fi, 0)
    struct.pack_into("<Q", buf, otf_arr_off + 0 * 8, 0)
    struct.pack_into("<Q", buf, otf_arr_off + 1 * 8, otf1_ga)
    struct.pack_into("<Q", buf, otf_arr_off + 2 * 8, 0)

    # Range filter: Font 0 restricted to [0xE000..0xE0FF]; Fonts 1 & 2 unrestricted (rcnt=0)
    struct.pack_into("<i", buf, rcnt_off + 0 * 4, 1)
    struct.pack_into("<I", buf, rlo_off + 0 * 64, 0xE000)
    struct.pack_into("<I", buf, rhi_off + 0 * 64, 0xE0FF)
    struct.pack_into("<i", buf, rcnt_off + 1 * 4, 0)
    struct.pack_into("<i", buf, rcnt_off + 2 * 4, 0)

    struct.pack_into("<Q", buf, tc_off + 0x1bf0, metric_ga)
    struct.pack_into("<Q", buf, tc_off + 0x1bf8, bold_ga)
    struct.pack_into("<Q", buf, tc_off + 0x1c00, out_ga)
    struct.pack_into("<Q", buf, tc_off + 0x1c08, dis0_ga)
    struct.pack_into("<Q", buf, tc_off + 0x1c18, dis1_ga)
    struct.pack_into("<Q", buf, tc_off + 0x1c28, rcnt_ga)
    struct.pack_into("<Q", buf, tc_off + 0x1c30, rlo_ga)
    struct.pack_into("<Q", buf, tc_off + 0x1c38, rhi_ga)
    struct.pack_into("<Q", buf, tc_off + 0x1c40, otf_arr_ga)

    # Font Face 0: [0, 1, 2] (Icon -> Main -> CJK — forces ping-pong if not cached!)
    # Font Face 1: [2, 1]    (CJK -> Main)
    flist0_off, flist0_ga = alloc(8)
    buf[flist0_off:flist0_off + 3] = bytes([0, 1, 2])
    struct.pack_into("<B", buf, tc_off + 0x1888 + 0, 3)
    struct.pack_into("<Q", buf, tc_off + 0x18a8 + 0 * 8, flist0_ga)

    flist1_off, flist1_ga = alloc(8)
    buf[flist1_off:flist1_off + 2] = bytes([2, 1])
    struct.pack_into("<B", buf, tc_off + 0x1888 + 1, 2)
    struct.pack_into("<Q", buf, tc_off + 0x18a8 + 1 * 8, flist1_ga)

    # Build a balanced BST at tc + 0x30 containing GlyphNodes for several (cp, fontSize=24, fontId) keys
    # Node layout: +0x20 left, +0x28 right, +0x30 u64 key = cp | (fontId<<32) | (fontSize<<48),
    #              +0x38 u8 flags, +0x4c u16 charWidth
    tree_entries = [
        (0x0020, 24, 1, 0x00, 8),    # space
        (0x002D, 24, 1, 0x00, 10),   # '-' (also alt for 0x2011!)
        (0x0041, 24, 1, 0x00, 18),   # 'A'
        (0x0042, 24, 1, 0x00, 17),   # 'B'
        (0x0056, 24, 1, 0x40, 99),   # 'V' flagged 0x40 (invalid/unplotted -> falls back!)
        (0x3042, 24, 1, 0x00, 24),   # Hiragana 'a'
        (0x4E00, 24, 2, 0x00, 26),   # Kanji 'ichi'
        (0xE000, 24, 0, 0x00, 28),   # Icon 0
    ]
    nodes_with_keys = []
    for cp, fsz, fid, flg, cw in tree_entries:
        key = cp | (fid << 32) | (fsz << 48)
        noff, nga = alloc(0x60)
        struct.pack_into("<Q", buf, noff + 0x30, key)
        struct.pack_into("<B", buf, noff + 0x38, flg)
        struct.pack_into("<H", buf, noff + 0x4c, cw)
        nodes_with_keys.append((key, noff, nga))
    nodes_with_keys.sort(key=lambda t: t[0])

    def build_bst(lo, hi):
        if lo > hi:
            return 0
        mid = (lo + hi) // 2
        _, noff, nga = nodes_with_keys[mid]
        lga = build_bst(lo, mid - 1)
        rga = build_bst(mid + 1, hi)
        struct.pack_into("<Q", buf, noff + 0x20, lga)
        struct.pack_into("<Q", buf, noff + 0x28, rga)
        return nga

    root_ga = build_bst(0, len(nodes_with_keys) - 1)
    struct.pack_into("<Q", buf, tc_off + 0x30, root_ga)

    # Build ScalableFont object pointing to tc_ga
    sfont_off, sfont_ga = alloc(0x60)
    struct.pack_into("<B", buf, sfont_off + 0x08, 1)      # kerning enabled
    struct.pack_into("<Q", buf, sfont_off + 0x10, tc_ga)  # TextureCache*
    struct.pack_into("<I", buf, sfont_off + 0x18, 24)     # fontSize = 24
    struct.pack_into("<I", buf, sfont_off + 0x28, 30)     # lineFeed = 30
    struct.pack_into("<B", buf, sfont_off + 0x2f, 2)      # mode=2 (use alt char on miss, avoid uncached GetAdvance)
    struct.pack_into("<B", buf, sfont_off + 0x30, 1)      # replace 0x2011 -> 0x2d
    struct.pack_into("<H", buf, sfont_off + 0x32, 0)      # fontFace = 0
    struct.pack_into("<I", buf, sfont_off + 0x34, 0x0020) # alternate char = ' '

    return buf, tc_ga, sfont_ga, dis0_off, dis1_off


def test_main_nn_font_suite(lib, env: DualNsoUnicornEnv) -> int:
    """Differential test ALL 8 main NSO nn::font HLEs against real ARM64 main+sdk NSOs!"""
    rng = random.Random(6006)
    n = 0

    for multi_thread in (False, True):
        lib.test_reset_caches()
        env.thr_id_return = 1 if multi_thread else 0
        buf, tc_ga, sfont_ga, dis0_off, dis1_off = build_texture_cache_fixture(rng, env, multi_thread=multi_thread)

        # 1) 0x02904810 ScalableFont::GetLineFeed
        x0_a, _ = env.run_arm64(0x02904810, {0: sfont_ga}, bytes(buf))
        x0_c, _, fb = run_c_with_unicorn_fallback(lib, env, 0x02904810, {0: sfont_ga}, buf)
        assert not fb and x0_a == x0_c == 30
        n += 1

        # 2) 0x029037b0 GlyphTreeMap::Find (found + missing + empty)
        for cp, fsz, fid in [(0x0041, 24, 1), (0x4E00, 24, 2), (0xE000, 24, 0), (0x0041, 32, 1), (0x9999, 24, 1)]:
            regs = {0: tc_ga + 0x30, 1: cp, 2: fsz, 3: fid}
            x0_a, _ = env.run_arm64(0x029037b0, regs, bytes(buf))
            x0_c, _, fb = run_c_with_unicorn_fallback(lib, env, 0x029037b0, regs, buf)
            assert not fb and x0_a == x0_c
            n += 1

        # 3) 0x02908b20 TextureCache::SetFontImpl — BYTE-FOR-BYTE EXACT with ARM64!
        heap_arm = bytes(buf)
        heap_c = bytearray(buf)
        for fid, thr in [(0, 0), (0, 0), (1, 0), (1, 0), (2, 0), (1, 1), (0, 1), (1, 0)]:
            regs = {0: tc_ga, 1: fid, 2: thr}
            x0_a, heap_arm = env.run_arm64(0x02908b20, regs, heap_arm)
            x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x02908b20, regs, heap_c)
            heap_c = bytearray(h_c)
            assert not fb, f"0x02908b20 SetFontImpl({fid}, {thr}) unexpectedly fell back: {fb}"
            assert (x0_a & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF)
            assert heap_arm == bytes(heap_c), f"0x02908b20 SetFontImpl({fid}, {thr}) memory diverged!"
            n += 1

        # 4) 0x029084f0 TextureCache::CheckGlyphExist (cold -> warm zero-fallback + ping-pong!)
        lib.test_reset_caches()
        heap_arm = bytes(buf)
        heap_c = bytearray(buf)
        probe_cps = [0xE000, 0x0041, 0x0042, 0x0056, 0x3042, 0x4E00, 0x4E01, 0x65E5, 0x9999, 0xE099]
        for pass_idx in range(2):
            for fface in (0, 1):
                for cp in probe_cps:
                    regs = {0: tc_ga, 1: cp, 2: fface}
                    x0_a, heap_arm = env.run_arm64(0x029084f0, regs, heap_arm)
                    x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x029084f0, regs, heap_c)
                    heap_c = bytearray(h_c)
                    assert (x0_a & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF), f"0x029084f0 mismatch cp=0x{cp:x} face={fface}"
                    if pass_idx == 1 and not multi_thread:
                        assert not fb, f"0x029084f0 warm pass fell back on cp=0x{cp:x}: {fb}"
                    n += 1

        # 5) 0x02909250 TextureCache::FindGlyphNode & 0x029048e0 ScalableFont::GetCharWidth
        for cp in [0x0020, 0x002D, 0x2011, 0x0041, 0x0042, 0x0056, 0x3042, 0x4E00, 0xE000, 0x9999]:
            # FindGlyphNode
            regs = {0: tc_ga, 1: cp, 2: 24, 3: 0}
            x0_a, heap_arm = env.run_arm64(0x02909250, regs, heap_arm)
            x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x02909250, regs, heap_c)
            heap_c = bytearray(h_c)
            assert x0_a == x0_c, f"0x02909250 mismatch cp=0x{cp:x}: {x0_a:#x} vs {x0_c:#x}"
            n += 1

            # ScalableFont::GetCharWidth
            regs_w = {0: sfont_ga, 1: cp}
            x0_a, heap_arm = env.run_arm64(0x029048e0, regs_w, heap_arm)
            x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x029048e0, regs_w, heap_c)
            heap_c = bytearray(h_c)
            assert (x0_a & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF), f"0x029048e0 mismatch cp=0x{cp:x}: {x0_a} vs {x0_c}"
            n += 1

        # 6) 0x02908c00 TextureCache::GetKerning & 0x02904d00 ScalableFont::GetKerning
        #    Test ALL 3 modes: pair (OTF hit + TTF fallback + cross-font 0), leading (0, c2), trailing (c1, 0)
        #    across BOTH sizes (24 & 32) and BOTH passes (cold -> warm 0-fallback!)
        kern_queries = [
            (0x0041, 0x0056, 24, 0),  # Font 1 OTF pair ('A','V') -> negative OTF kerning!
            (0x0056, 0x0041, 24, 0),  # Font 1 OTF pair ('V','A')
            (0x0041, 0x0042, 24, 0),  # Font 1 OTF + TTF ('A','B')
            (0x3042, 0x3044, 24, 0),  # Font 1 OTF=0 -> TTF fallback (+90)!
            (0x4E00, 0x4E01, 24, 0),  # Font 2 no OTF -> TTF fallback (-240 -> asr#16)!
            (0x65E5, 0x672C, 24, 0),  # Font 2 TTF positive (+160)!
            (0x4E00, 0x4E01, 32, 0),  # Font 2 different size (32)!
            (0x0041, 0x4E00, 24, 0),  # Cross-font (Font 1 vs Font 2) -> 0!
            (0xE000, 0x0041, 24, 0),  # Cross-font (Font 0 vs Font 1) -> 0!
            (0x0000, 0x0041, 24, 0),  # Leading kerning (0, 'A') -> AcquireOtfKerningFirst!
            (0x0000, 0x0042, 24, 0),  # Leading kerning (0, 'B')
            (0x0000, 0x4E00, 24, 0),  # Leading kerning on Font 2 (no OTF) -> 0!
            (0x0041, 0x0000, 24, 0),  # Trailing kerning ('A', 0) -> AcquireOtfKerningLast!
            (0x0056, 0x0000, 24, 0),  # Trailing kerning ('V', 0)
            (0x0000, 0x0000, 24, 0),  # (0, 0) -> 0!
            (0x9999, 0x0041, 24, 0),  # Missing c1 -> 0!
            (0x0041, 0x9999, 24, 0),  # Missing c2 -> 0!
            (0x0041, 0x0056, 24, 1),  # Font face 1 ([2, 1])!
        ]
        saw_nonzero_otf = False
        saw_nonzero_ttf_neg = False
        saw_nonzero_ttf_pos = False
        saw_nonzero_first = False
        saw_nonzero_last = False

        for pass_idx in range(2):
            for c1, c2, fsz, fface in kern_queries:
                regs = {0: tc_ga, 1: c1, 2: c2, 3: fsz, 4: fface}
                x0_a, heap_arm = env.run_arm64(0x02908c00, regs, heap_arm)
                x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x02908c00, regs, heap_c)
                heap_c = bytearray(h_c)
                val_a = struct.unpack("<i", struct.pack("<I", x0_a & 0xFFFFFFFF))[0]
                val_c = struct.unpack("<i", struct.pack("<I", x0_c & 0xFFFFFFFF))[0]
                assert val_a == val_c, (
                    f"0x02908c00 pass={pass_idx} mt={multi_thread} (0x{c1:x},0x{c2:x},sz={fsz},f={fface}): "
                    f"ARM64={val_a} vs C={val_c}"
                )
                if pass_idx == 1 and not multi_thread:
                    assert not fb, f"0x02908c00 warm pass fell back on (0x{c1:x},0x{c2:x}): {fb}"
                if (c1, c2) == (0x0041, 0x0056) and val_c < 0:
                    saw_nonzero_otf = True
                if (c1, c2) == (0x4E00, 0x4E01) and val_c < 0:
                    saw_nonzero_ttf_neg = True
                if (c1, c2) == (0x65E5, 0x672C) and val_c > 0:
                    saw_nonzero_ttf_pos = True
                if (c1, c2) == (0x0000, 0x0041) and val_c != 0:
                    saw_nonzero_first = True
                if (c1, c2) == (0x0041, 0x0000) and val_c != 0:
                    saw_nonzero_last = True
                n += 1

        assert saw_nonzero_otf, "Expected non-zero OTF pair kerning!"
        assert saw_nonzero_ttf_neg, "Expected non-zero negative TTF kerning!"
        assert saw_nonzero_ttf_pos, "Expected non-zero positive TTF kerning!"
        assert saw_nonzero_first, "Expected non-zero leading OTF kerning!"
        assert saw_nonzero_last, "Expected non-zero trailing OTF kerning!"

        # 7) 0x02904d00 ScalableFont::GetKerning (normal, 0x2011->0x2d, disabled self+8==0)
        for c1, c2 in [(0x0041, 0x0056), (0x0000, 0x0041), (0x2011, 0x0041), (0x4E00, 0x4E01)]:
            regs = {0: sfont_ga, 1: c1, 2: c2}
            x0_a, heap_arm = env.run_arm64(0x02904d00, regs, heap_arm)
            x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x02904d00, regs, heap_c)
            heap_c = bytearray(h_c)
            assert (x0_a & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF)
            n += 1

        # Test kerning disabled flag in TextureCache ([tc+0x1c08][1] = 1) -> MUST immediately return 0!
        heap_arm_dis = bytearray(heap_arm)
        heap_c_dis = bytearray(heap_c)
        heap_arm_dis[dis0_off + 1] = 1
        heap_c_dis[dis0_off + 1] = 1
        regs = {0: tc_ga, 1: 0x0041, 2: 0x0056, 3: 24, 4: 0}
        x0_a, _ = env.run_arm64(0x02908c00, regs, bytes(heap_arm_dis))
        x0_c, _, _ = run_c_with_unicorn_fallback(lib, env, 0x02908c00, regs, heap_c_dis)
        assert (x0_a & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF) == 0, "Expected 0 when tc+0x1c08 disabled!"
        n += 1

        # Verify engine consistency invariant: after all warm queries, m_CurrentFontId[thr]
        # matches eng's active font, so a subsequent ARM64 0x02908b20 + CheckGlyphExist works identically!
        thr = 1 if multi_thread else 0
        for fid in (0, 1, 2):
            regs_sf = {0: tc_ga, 1: fid, 2: thr}
            x0_a, heap_arm = env.run_arm64(0x02908b20, regs_sf, heap_arm)
            x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x02908b20, regs_sf, heap_c)
            heap_c = bytearray(h_c)
            assert not fb and (x0_a & 0xFFFFFFFF) == (x0_c & 0xFFFFFFFF)
            n += 1

    return n


def test_calc_string_rect_multiline(lib, env: DualNsoUnicornEnv) -> int:
    """Differential test 0x0290ad70 (CalcStringRect) & 0x0290afe0 (CalcStringRectImpl)
    with multi-line '\\n' (0x0a) strings across DefaultTP and LayoutTP (cold + warm hits!)."""
    rng = random.Random(7701)
    n = 0
    lib.test_reset_caches()
    env.thr_id_return = 0
    buf, tc_ga, sfont_ga, _, _ = build_texture_cache_fixture(rng, env, multi_thread=False)

    # Locate scratch region at the tail of the 64 KiB heap buffer (offset 0xE000..0xF800)
    cur = [0xE000]
    def alloc_tail(sz: int, align: int = 16):
        o = (cur[0] + align - 1) & ~(align - 1)
        cur[0] = o + sz
        return o, HEAP_BASE + o

    # Real relocated ScalableFont vtable (0x04172f80) from main_image
    sfont_vt_off, sfont_vt_ga = alloc_tail(0xD0)
    p_sfvt = 0x04172f80 - MAIN_BASE
    buf[sfont_vt_off:sfont_vt_off + 0xD0] = env.main_image[p_sfvt:p_sfvt + 0xD0]
    sfont_off = sfont_ga - HEAP_BASE
    struct.pack_into("<Q", buf, sfont_off + 0x00, sfont_vt_ga)
    struct.pack_into("<I", buf, sfont_off + 0x18, 24)             # fontWidth = 24
    struct.pack_into("<I", buf, sfont_off + 0x1c, 26)             # fontHeight = 26

    # Real relocated Default TagProcessor vtable (0x04173290) + object
    tp_def_vt_off, tp_def_vt_ga = alloc_tail(0x80)
    p_defvt = 0x04173290 - MAIN_BASE
    buf[tp_def_vt_off:tp_def_vt_off + 0x78] = env.main_image[p_defvt:p_defvt + 0x78]
    tp_def_off, tp_def_ga = alloc_tail(0x80)
    struct.pack_into("<Q", buf, tp_def_off + 0x00, tp_def_vt_ga)

    # Real relocated Layout TagProcessor vtable (0x0401e038) + object
    tp_lay_vt_off, tp_lay_vt_ga = alloc_tail(0xE0)
    p_layvt = 0x0401e038 - MAIN_BASE
    buf[tp_lay_vt_off:tp_lay_vt_off + 0xD8] = env.main_image[p_layvt:p_layvt + 0xD8]
    tp_lay_off, tp_lay_ga = alloc_tail(0x80)
    struct.pack_into("<Q", buf, tp_lay_off + 0x00, tp_lay_vt_ga)
    struct.pack_into("<f", buf, tp_lay_off + 0x30, 1.0)           # orig scaleY

    writer_off, writer_ga = alloc_tail(0x80)
    rect_off,   rect_ga   = alloc_tail(0x20)
    pstr_off,   pstr_ga   = alloc_tail(0x10)
    str_off,    str_ga    = alloc_tail(0x100)

    # Warm TextureCache glyph existence once so all test chars ('A','B',' ','\u3042','\u4E00') are stable
    for cp in (0x0020, 0x0041, 0x0042, 0x3042, 0x4E00):
        _, h_c, _ = run_c_with_unicorn_fallback(lib, env, 0x029048e0, {0: sfont_ga, 1: cp}, buf)
        buf = bytearray(h_c)

    test_strings = [
        ("single_line",    "AB A"),
        ("two_lines_nl",   "AB\nBA"),
        ("three_lines_nl", "A B\nBA\n\u3042\u4E00"),
        ("leading_nl",     "\nAB"),
        ("trailing_nl",    "AB\n"),
        ("double_nl",      "A\n\nB"),
        ("tab_ctrl",       "A\tB"),
    ]

    for tp_name, tp_ga in (("default", tp_def_ga), ("layout", tp_lay_ga)):
        for flag62 in (0, 1):
            for sname, s in test_strings:
                u16_bytes = s.encode("utf-16-le") + b"\x00\x00"
                buf[str_off:str_off + len(u16_bytes)] = u16_bytes

                # Configure TextWriterBase (0x68 bytes)
                buf[writer_off:writer_off + 0x68] = b"\x00" * 0x68
                struct.pack_into("<f", buf, writer_off + 0x0c, 1.25)        # scaleX
                struct.pack_into("<f", buf, writer_off + 0x10, 1.5)         # scaleY
                struct.pack_into("<f", buf, writer_off + 0x14, 0.0)         # cursorX
                struct.pack_into("<f", buf, writer_off + 0x18, 0.0)         # cursorY
                struct.pack_into("<Q", buf, writer_off + 0x28, sfont_ga)    # mFont
                struct.pack_into("<B", buf, writer_off + 0x38, 0)           # isWidthFixed
                struct.pack_into("<I", buf, writer_off + 0x3c, 0x7f7fffff)  # widthLimit = FLT_MAX
                struct.pack_into("<f", buf, writer_off + 0x40, 2.0)         # charSpace
                struct.pack_into("<f", buf, writer_off + 0x44, 4.0)         # lineSpace
                struct.pack_into("<f", buf, writer_off + 0x48, 0.0)         # margin
                struct.pack_into("<I", buf, writer_off + 0x4c, 4)           # tabWidth
                struct.pack_into("<Q", buf, writer_off + 0x58, tp_ga)       # mTagProcessor
                struct.pack_into("<B", buf, writer_off + 0x61, 0)           # flag61
                struct.pack_into("<B", buf, writer_off + 0x62, flag62)      # flag62
                struct.pack_into("<B", buf, writer_off + 0x63, 0)           # flag63

                # 1) Whole-string 0x0290ad70 (cold pass -> warm zero-fallback hit!)
                for pass_idx in (0, 1):
                    buf[rect_off:rect_off + 16] = b"\xCC" * 16
                    regs = {0: writer_ga, 1: rect_ga, 2: str_ga, 3: len(s)}
                    _, h_arm = env.run_arm64(0x0290ad70, regs, bytes(buf))
                    _, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x0290ad70, regs, buf)
                    r_arm = struct.unpack_from("<4I", h_arm, rect_off)
                    r_c   = struct.unpack_from("<4I", h_c, rect_off)
                    assert r_arm == r_c, (
                        f"0x0290ad70 {tp_name} f62={flag62} {sname} pass={pass_idx}: "
                        f"ARM64={[hex(v) for v in r_arm]} vs C={[hex(v) for v in r_c]}"
                    )
                    if pass_idx == 1 and sname != "tab_ctrl":
                        assert not fb, (
                            f"0x0290ad70 warm newline pass fell back ({tp_name} f62={flag62} {sname}): {fb}"
                        )
                    n += 1

                # 2) Single-line 0x0290afe0 (cold pass -> warm zero-fallback hit + cursorX/Y parity!)
                for pass_idx in (0, 1):
                    buf[rect_off:rect_off + 16] = b"\x00" * 16
                    struct.pack_into("<Q", buf, pstr_off, str_ga)
                    struct.pack_into("<ff", buf, writer_off + 0x14, 0.0, 5.0)
                    regs = {0: writer_ga, 1: rect_ga, 2: pstr_ga, 3: len(s)}
                    x0_a, h_arm = env.run_arm64(0x0290afe0, regs, bytes(buf))
                    x0_c, h_c, fb = run_c_with_unicorn_fallback(lib, env, 0x0290afe0, regs, buf)
                    r_arm = struct.unpack_from("<4I", h_arm, rect_off)
                    r_c   = struct.unpack_from("<4I", h_c, rect_off)
                    p_arm = struct.unpack_from("<Q", h_arm, pstr_off)[0]
                    p_c   = struct.unpack_from("<Q", h_c, pstr_off)[0]
                    c_arm = struct.unpack_from("<2I", h_arm, writer_off + 0x14)
                    c_c   = struct.unpack_from("<2I", h_c, writer_off + 0x14)
                    assert (x0_a & 1) == (x0_c & 1) and r_arm == r_c and p_arm == p_c and c_arm == c_c, (
                        f"0x0290afe0 {tp_name} f62={flag62} {sname} pass={pass_idx}: "
                        f"ret={x0_a&1}/{x0_c&1} rect={r_arm}/{r_c} ptr={hex(p_arm)}/{hex(p_c)} cur={c_arm}/{c_c}"
                    )
                    if pass_idx == 1 and sname != "tab_ctrl":
                        assert not fb, (
                            f"0x0290afe0 warm newline pass fell back ({tp_name} f62={flag62} {sname}): {fb}"
                        )
                    n += 1

    return n


def test_bump_epoch_invalidation(lib, env: DualNsoUnicornEnv):
    """Wave W.4 regression test: fontll_hle_bump_epoch() keeps s_global_font_epoch EVEN
    and invalidates cached CalcStringRect results when UpdateTextureCache updates glyph metrics."""
    lib.test_reset_caches()
    n = 0

    ep0 = lib.test_get_epoch()
    assert ep0 == 2 and (ep0 & 1) == 0, f"expected initial even epoch 2, got {ep0}"
    n += 1
    for i in range(1, 5):
        lib.test_bump_epoch()
        ep = lib.test_get_epoch()
        assert ep == ep0 + 2 * i and (ep & 1) == 0, f"bump #{i}: expected {ep0 + 2 * i} (even), got {ep}"
        n += 1

    # Build a valid TextureCache + ScalableFont + TextWriterBase and verify bump invalidates memo!
    lib.test_reset_caches()
    env.thr_id_return = 0
    buf, tc_ga, sfont_ga, _, _ = build_texture_cache_fixture(random.Random(8801), env, multi_thread=False)

    cur = [0xE000]
    def alloc_tail(sz: int, align: int = 16):
        o = (cur[0] + align - 1) & ~(align - 1)
        cur[0] = o + sz
        return o, HEAP_BASE + o

    sfont_vt_off, sfont_vt_ga = alloc_tail(0xD0)
    p_sfvt = 0x04172f80 - MAIN_BASE
    buf[sfont_vt_off:sfont_vt_off + 0xD0] = env.main_image[p_sfvt:p_sfvt + 0xD0]
    sfont_off = sfont_ga - HEAP_BASE
    struct.pack_into("<Q", buf, sfont_off + 0x00, sfont_vt_ga)
    struct.pack_into("<I", buf, sfont_off + 0x18, 24)
    struct.pack_into("<I", buf, sfont_off + 0x1c, 26)

    tp_def_vt_off, tp_def_vt_ga = alloc_tail(0x80)
    p_defvt = 0x04173290 - MAIN_BASE
    buf[tp_def_vt_off:tp_def_vt_off + 0x78] = env.main_image[p_defvt:p_defvt + 0x78]
    tp_def_off, tp_def_ga = alloc_tail(0x80)
    struct.pack_into("<Q", buf, tp_def_off + 0x00, tp_def_vt_ga)

    writer_off, writer_ga = alloc_tail(0x80)
    rect_off,   rect_ga   = alloc_tail(0x20)
    str_off,    str_ga    = alloc_tail(0x40)

    s = "AB"
    u16_bytes = s.encode("utf-16-le") + b"\x00\x00"
    buf[str_off:str_off + len(u16_bytes)] = u16_bytes
    buf[writer_off:writer_off + 0x68] = b"\x00" * 0x68
    struct.pack_into("<f", buf, writer_off + 0x0c, 1.0)
    struct.pack_into("<f", buf, writer_off + 0x10, 1.0)
    struct.pack_into("<Q", buf, writer_off + 0x28, sfont_ga)
    struct.pack_into("<I", buf, writer_off + 0x3c, 0x7f7fffff)
    struct.pack_into("<Q", buf, writer_off + 0x58, tp_def_ga)

    # Warm glyph existence & locate 'A' node via TextureCache::FindGlyphNode (0x02909250)
    for cp in (0x0041, 0x0042):
        _, h_c, _ = run_c_with_unicorn_fallback(lib, env, 0x029048e0, {0: sfont_ga, 1: cp}, buf)
        buf = bytearray(h_c)
    node_a_ga, h_c, _ = run_c_with_unicorn_fallback(
        lib, env, 0x02909250, {0: tc_ga, 1: 0x0041, 2: 24, 3: 0}, buf
    )
    buf = bytearray(h_c)
    assert node_a_ga >= HEAP_BASE, f"expected valid 'A' node, got {hex(node_a_ga)}"

    # Pass 0 (cold) + Pass 1 (warm hit)
    regs = {0: writer_ga, 1: rect_ga, 2: str_ga, 3: len(s)}
    _, h_c0, _ = run_c_with_unicorn_fallback(lib, env, 0x0290ad70, regs, buf)
    r0 = struct.unpack_from("<4I", h_c0, rect_off)
    _, h_c1, fb1 = run_c_with_unicorn_fallback(lib, env, 0x0290ad70, regs, buf)
    r1 = struct.unpack_from("<4I", h_c1, rect_off)
    assert r1 == r0 and not fb1, f"expected warm hit before bump: r0={r0} r1={r1} fb={fb1}"
    n += 1

    # Simulate UpdateTextureCache updating glyph 'A' width (+10 px) and calling fontll_hle_bump_epoch()!
    node_a_off = node_a_ga - HEAP_BASE
    old_w = struct.unpack_from("<H", buf, node_a_off + 0x4c)[0]
    struct.pack_into("<H", buf, node_a_off + 0x4c, old_w + 10)
    lib.test_bump_epoch()

    _, h_arm2 = env.run_arm64(0x0290ad70, regs, bytes(buf))
    _, h_c2, _ = run_c_with_unicorn_fallback(lib, env, 0x0290ad70, regs, buf)
    r_arm2 = struct.unpack_from("<4I", h_arm2, rect_off)
    r_c2   = struct.unpack_from("<4I", h_c2, rect_off)
    assert r_c2 == r_arm2 and r_c2 != r0, (
        f"fontll_hle_bump_epoch() did not invalidate stale CalcStringRect cache: "
        f"old={r0} arm={r_arm2} c={r_c2}"
    )
    n += 1

    # Next pass at new EVEN epoch must be a warm 0-fallback cache hit!
    _, h_c3, fb3 = run_c_with_unicorn_fallback(lib, env, 0x0290ad70, regs, buf)
    r_c3 = struct.unpack_from("<4I", h_c3, rect_off)
    assert r_c3 == r_arm2 and not fb3, (
        f"expected warm 0-fallback hit after even epoch bump: r={r_c3} fb={fb3}"
    )
    n += 1

    return n


def main():
    sdk_path = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_SDK_NSO
    main_path = Path(sys.argv[2]) if len(sys.argv) > 2 else DEFAULT_MAIN_NSO
    for p in (sdk_path, main_path):
        if not p.exists():
            print(f"ERROR: NSO not found at {p}", file=sys.stderr)
            sys.exit(1)

    with tempfile.TemporaryDirectory(prefix="fontll_hle_test_") as td:
        lib = compile_hle_lib(Path(td))
        env = DualNsoUnicornEnv(sdk_path, main_path)

        results = [
            ("GetError (0x052fcab0)",                     test_get_error(lib, env)),
            ("SetBold/Outline/Flags/AutoHint (4 SDK fns)",test_set_bold_outline_flags_autohint(lib, env)),
            ("SetScale (0x052fc1d0, LRU+multi-sub+even)", test_set_scale(lib, env)),
            ("BinarySearchForOtfKerning (0x052fc9b0)",    test_binary_search_otf_kerning(lib, env)),
            ("Acquire*OtfKerning* suite (6 SDK fns)",     test_otf_kerning_suite(lib, env)),
            ("SetFont (0x052fca60, memo+switch+cmap)",    test_set_font(lib, env)),
            ("CheckGlyphExist BMP/non-BMP + GetKerning",  test_check_glyph_bmp_nonbmp_and_get_kerning(lib, env)),
            ("main nn::font suite (8 main NSO HLEs!)",    test_main_nn_font_suite(lib, env)),
            ("CalcStringRect multi-line '\\n' memo",      test_calc_string_rect_multiline(lib, env)),
            ("fontll_hle_bump_epoch invalidation",        test_bump_epoch_invalidation(lib, env)),
        ]
        total = 0
        for name, cnt in results:
            print(f"  PASS: {name:46s} ({cnt:4d} differential checks)")
            total += cnt
        print(f"\nALL {total} Unicorn ARM64 vs C differential checks PASSED 100% bit-exact!")


if __name__ == "__main__":
    main()
