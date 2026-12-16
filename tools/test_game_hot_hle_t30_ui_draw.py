#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t30_ui_draw.c (60 registered PCs):

   1. 0x02a27e80: agl::lyr::RenderDisplay::draw (88i)
   2. 0x01fe5d70: MainScene::calc entry wrapper (18i)
   3. 0x02c805d0: UI RenderStep draw callback (56i)
   4. 0x02dd44c0: eui::Draw (38i)
   5. 0x02dd4560: eui::Draw inner (10i)
   6. 0x02da4db0: eui::ScreenMgr::draw (41i)
   7. 0x02b58190: eui::TextBox::DrawSelf (5i)
   8. 0x0293c550: nn::ui2d::TextBox::DrawSelf (39i)
   9. 0x0292d2b0: nn::ui2d::Material::SetupGX (49i)
  10. 0x0290f010: nn::font::RectDrawer::Draw (72i)
  11. 0x0290f130: nn::font::RectDrawer::DrawImpl (167i)
  12. 0x029369e0: nn::ui2d::Picture::DrawSelf inner helper (80i)
  13. 0x0294bee0: nn::ui2d::Window::DrawSelf (10i)
  14. 0x0294baf0: nn::ui2d::Window::DrawSelf batched/split path (166i)
  15. 0x0294bd90: nn::ui2d::Window::DrawSelf per-frame path (84i)
  16. 0x02b57f30: eui::TextBox::Calculate (51i)
  17. 0x0293bc60: nn::ui2d::TextBox::Calculate (126i)
  18. 0x0292fb20: nn::ui2d::Pane::Draw (63i)
  19. 0x02d9f660: eui::Calc callee #1 (30i)
  20. 0x02dd3b00: eui::Calc callee #2 (21i)
  21. 0x02b78c00: eui::Calc callee #2 frame-rate/delta step (47i pure FP leaf)
  22. 0x02b73f80: eui::Calc callee #3 (27i)
  23. 0x02b73ff0: eui::Calc callee #8 (1i leaf no-op)
  24. 0x02da4cd0: eui::Calc callee #4 recursive tree walk (54i)
  25. 0x02da6790: eui::Calc callee #4 list append helper (14i)
  26. 0x02da6600: eui::Calc callee #5 refcount + flush (53i)
  27. 0x02da66e0: eui::Calc callee #5 recursive refcount walk (42i)
  28. 0x02a27dd0: agl::lyr::RenderDisplay::clear helper (44i)
  29. 0x02a2b790: agl::lyr::RenderDisplay draw-info init (12i pure leaf)
  30. 0x0292f4c0: nn::ui2d::Pane ext-userdata updater (120i)
  31. 0x0293b810: nn::ui2d::TextBox::Calculate tail (175i)
  32. 0x0290b720: nn::font::TextWriterBase::CalcStringRectImpl flags wrapper (33i)
  33. 0x0290b690: nn::font::TextWriterBase::CalcStringRectImpl default wrapper (36i)
  34. 0x02da6870: eui::Job::beginRun (64i)
  35. 0x02da6970: eui::Job::run (39i)
  36. 0x02da6a10: eui::Job::endRun (80i)
  37. 0x02da6b50: eui::Job::isReady (64i)
  38. 0x02da7430: eui::JobMgr::pushJob thunk -> 0x02da7440 (1i)
  39. 0x02da7440: eui::JobMgr::pushJob impl (88i)
  40. 0x02da75a0: eui::JobMgr::wakeWorkers (33i)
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
HEAP_SIZE  = 0x00400000
ARENA_SIZE = 0x06900000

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
#include "game_hot_hle.h"

extern const GameHotHleEntry *game_hot_hle_t30_ui_draw_entries(uint32_t *out_count);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t30_count(void) {
    uint32_t n = 0;
    game_hot_hle_t30_ui_draw_entries(&n);
    return n;
}

uint32_t test_t30_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t30_ui_draw_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t30_ui_draw_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t30_ui_draw_test.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t30_ui_draw.c"),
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
    lib.test_t30_count.restype = ctypes.c_uint32
    lib.test_t30_pc.argtypes = [ctypes.c_uint32]
    lib.test_t30_pc.restype = ctypes.c_uint32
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
UC_QREGS = [
    UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2, UC_ARM64_REG_Q3,
    UC_ARM64_REG_Q4, UC_ARM64_REG_Q5, UC_ARM64_REG_Q6, UC_ARM64_REG_Q7,
]
UC_CALLEE_SAVED = [
    UC_ARM64_REG_X19, UC_ARM64_REG_X20, UC_ARM64_REG_X21, UC_ARM64_REG_X22,
    UC_ARM64_REG_X23, UC_ARM64_REG_X24, UC_ARM64_REG_X25, UC_ARM64_REG_X26,
    UC_ARM64_REG_X27, UC_ARM64_REG_X28, UC_ARM64_REG_X29, UC_ARM64_REG_X30,
]
UC_V_CALLEE = [
    UC_ARM64_REG_Q8, UC_ARM64_REG_Q9, UC_ARM64_REG_Q10, UC_ARM64_REG_Q11,
    UC_ARM64_REG_Q12, UC_ARM64_REG_Q13, UC_ARM64_REG_Q14, UC_ARM64_REG_Q15,
]


def f32_bits(v: float) -> int:
    return struct.unpack("<I", struct.pack("<f", v))[0]


def bits_f32(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


def u8(v: int) -> bytes:
    return struct.pack("<B", v & 0xFF)


def i8(v: int) -> bytes:
    return struct.pack("<b", v)


def u16(v: int) -> bytes:
    return struct.pack("<H", v & 0xFFFF)


def i16(v: int) -> bytes:
    return struct.pack("<h", v)


def f32(v: float) -> bytes:
    return struct.pack("<f", v)


def u32(v: int) -> bytes:
    return struct.pack("<I", v & 0xFFFFFFFF)


def i32(v: int) -> bytes:
    return struct.pack("<i", v)


def u64(v: int) -> bytes:
    return struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF)


class StubCtx:
    def __init__(self, get_x, set_x, get_s, set_s, get_s_bits, set_s_bits, get_sp, get_lr, rd, wr, log,
                 get_d_bits=None, set_d_bits=None):
        self.get_x = get_x
        self.set_x = set_x
        self.get_s = get_s
        self.set_s = set_s
        self.get_s_bits = get_s_bits
        self.set_s_bits = set_s_bits
        self.get_sp = get_sp
        self.get_lr = get_lr
        self.rd = rd
        self.wr = wr
        self.log = log
        self.get_d_bits = get_d_bits
        self.set_d_bits = set_d_bits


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

    def rd_clean64(self, va: int) -> int:
        off = va - MAIN_BASE
        return struct.unpack_from("<Q", self.main_img_clean, off)[0]

    def run_both(
        self,
        pc: int,
        x_in: dict[int, int] = None,
        s_in: dict[int, int] = None,
        stack_args: dict[int, bytes] = None,
        mem_init: dict[int, bytes] = None,
        check_ranges: list[tuple[int, int]] = None,
        stubs: dict[int, callable] = None,
        check_x0: bool = False,
        check_v0: bool = False,
        label: str = "",
        recursive_stub: bool = False,
    ):
        x_in = x_in or {}
        s_in = s_in or {}
        stack_args = stack_args or {}
        mem_init = mem_init or {}
        check_ranges = check_ranges or []
        stubs = stubs or {}

        sp_init = STACK_BASE + STACK_SIZE - 0x4000

        main_patches = []
        for addr, data in mem_init.items():
            if MAIN_BASE <= addr < MAIN_BASE + self.main_img_size:
                off = addr - MAIN_BASE
                main_patches.append((addr, bytes(self.main_img_clean[off:off + len(data)])))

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
        for off, data in stack_args.items():
            self.mu.mem_write(sp_init + off, data)

        uc_log = []

        def uc_get_x(r): return self.mu.reg_read(UC_XREGS[r])
        def uc_set_x(r, v): self.mu.reg_write(UC_XREGS[r], v & 0xFFFFFFFFFFFFFFFF)
        def uc_get_s_bits(r): return self.mu.reg_read(UC_QREGS[r]) & 0xFFFFFFFF
        def uc_set_s_bits(r, u): self.mu.reg_write(UC_QREGS[r], u & 0xFFFFFFFF)
        def uc_get_d_bits(r): return self.mu.reg_read(UC_QREGS[r]) & 0xFFFFFFFFFFFFFFFF
        def uc_set_d_bits(r, u): self.mu.reg_write(UC_QREGS[r], u & 0xFFFFFFFFFFFFFFFF)
        def uc_get_s(r): return bits_f32(uc_get_s_bits(r))
        def uc_set_s(r, val): uc_set_s_bits(r, f32_bits(val))
        def uc_get_sp(): return self.mu.reg_read(UC_ARM64_REG_SP)
        def uc_get_lr(): return self.mu.reg_read(UC_ARM64_REG_X30)
        def uc_rd(a, sz): return bytes(self.mu.mem_read(a, sz))
        def uc_wr(a, b): self.mu.mem_write(a, b)

        uc_ctx = StubCtx(uc_get_x, uc_set_x, uc_get_s, uc_set_s, uc_get_s_bits, uc_set_s_bits,
                         uc_get_sp, uc_get_lr, uc_rd, uc_wr, uc_log, uc_get_d_bits, uc_set_d_bits)

        hooks = []
        hooked_addrs = []
        for s_addr, s_fn in stubs.items():
            if recursive_stub and s_addr == pc:
                continue
            def _make_hook(fn, sa):
                def _hook(uc, address, size, user_data):
                    fn(uc_ctx, sa)
                    lr = uc.reg_read(UC_ARM64_REG_X30)
                    uc.reg_write(UC_ARM64_REG_PC, lr)
                return _hook
            hooks.append(self.mu.hook_add(UC_HOOK_CODE, _make_hook(s_fn, s_addr), begin=s_addr, end=s_addr))
            self.mu.ctl_remove_cache(s_addr, s_addr + 4)
            hooked_addrs.append(s_addr)

        for r in range(9):
            self.mu.reg_write(UC_XREGS[r], x_in.get(r, 0) & 0xFFFFFFFFFFFFFFFF)
        for r in range(4):
            self.mu.reg_write(UC_QREGS[r], s_in.get(r, 0) & 0xFFFFFFFF)
        for reg, val in zip(UC_CALLEE_SAVED, callee_x_sentinels):
            self.mu.reg_write(reg, val)
        for reg, val in zip(UC_V_CALLEE, callee_v_sentinels):
            self.mu.reg_write(reg, val)
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)

        try:
            self.mu.emu_start(pc, RET_LR, timeout=5_000_000, count=200_000)
        finally:
            for h in hooks:
                self.mu.hook_del(h)
            for s_addr in hooked_addrs:
                self.mu.ctl_remove_cache(s_addr, s_addr + 4)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_v0 = self.mu.reg_read(UC_ARM64_REG_Q0)
        uc_sp = self.mu.reg_read(UC_ARM64_REG_SP)
        uc_mem = {a: bytes(self.mu.mem_read(a, sz)) for a, sz in check_ranges}

        for addr, orig in main_patches:
            self.mu.mem_write(addr, orig)

        # ---- 2. Host C HLE ----
        base_ptr = ctypes.addressof(self.arena)
        ctypes.memset(base_ptr + HEAP_BASE, 0, zero_len)
        ctypes.memset(base_ptr + STACK_BASE, 0, STACK_SIZE)
        for addr, data in mem_init.items():
            ctypes.memmove(base_ptr + addr, data, len(data))
        for off, data in stack_args.items():
            ctypes.memmove(base_ptr + sp_init + off, data, len(data))

        c_cpu = Cpu()
        c_cpu.mem = base_ptr
        c_cpu.sp = sp_init
        for r in range(9):
            c_cpu.x[r] = x_in.get(r, 0) & 0xFFFFFFFFFFFFFFFF
        for r in range(4):
            sb = s_in.get(r, 0) & 0xFFFFFFFF
            if sb:
                struct.pack_into("<I", c_cpu.v[r].b, 0, sb)
        for idx, val in enumerate(callee_x_sentinels):
            c_cpu.x[19 + idx] = val
        for idx, val in enumerate(callee_v_sentinels):
            lo = val & 0xFFFFFFFFFFFFFFFF
            hi = (val >> 64) & 0xFFFFFFFFFFFFFFFF
            struct.pack_into("<QQ", c_cpu.v[8 + idx].b, 0, lo, hi)

        c_log = []

        def _guest_cb(cp, addr):
            if recursive_stub and addr == pc:
                self.lib.test_invoke(pc, cp)
                return
            cpu_obj = cp.contents
            def c_get_x(r): return cpu_obj.x[r]
            def c_set_x(r, v): cpu_obj.x[r] = v & 0xFFFFFFFFFFFFFFFF
            def c_get_s_bits(r): return struct.unpack_from("<I", bytes(cpu_obj.v[r].b), 0)[0]
            def c_set_s_bits(r, u):
                buf = struct.pack("<I", u & 0xFFFFFFFF) + b"\x00" * 12
                for k in range(16):
                    cpu_obj.v[r].b[k] = buf[k]
            def c_get_d_bits(r): return struct.unpack_from("<Q", bytes(cpu_obj.v[r].b), 0)[0]
            def c_set_d_bits(r, u):
                buf = struct.pack("<Q", u & 0xFFFFFFFFFFFFFFFF) + b"\x00" * 8
                for k in range(16):
                    cpu_obj.v[r].b[k] = buf[k]
            def c_get_s(r): return bits_f32(c_get_s_bits(r))
            def c_set_s(r, val): c_set_s_bits(r, f32_bits(val))
            def c_get_sp(): return cpu_obj.sp
            def c_get_lr(): return cpu_obj.x[30]
            def c_rd(a, sz): return ctypes.string_at(base_ptr + a, sz)
            def c_wr(a, b): ctypes.memmove(base_ptr + a, b, len(b))
            ctx = StubCtx(c_get_x, c_set_x, c_get_s, c_set_s, c_get_s_bits, c_set_s_bits,
                          c_get_sp, c_get_lr, c_rd, c_wr, c_log, c_get_d_bits, c_set_d_bits)
            fn = stubs.get(addr)
            if fn is None:
                raise AssertionError(f"[{label}] Unstubbed guest_call to 0x{addr:08x}")
            fn(ctx, addr)

        self._cb_ref = GUEST_CALL_CB(_guest_cb)
        self.lib.test_set_guest_callback(self._cb_ref)

        ok = self.lib.test_invoke(pc, ctypes.byref(c_cpu))
        assert ok == 1, f"PC 0x{pc:08x} not registered in table!"

        c_x0 = c_cpu.x[0]
        c_v0 = int.from_bytes(bytes(c_cpu.v[0].b), "little")
        c_sp = c_cpu.sp
        c_mem = {a: ctypes.string_at(base_ptr + a, sz) for a, sz in check_ranges}

        for addr, orig in main_patches:
            ctypes.memmove(base_ptr + addr, orig, len(orig))

        # ---- 3. Bit-exact assertions ----
        tag = f"0x{pc:08x} ({label})"
        assert uc_sp == sp_init and c_sp == sp_init, f"{tag}: SP mismatch uc=0x{uc_sp:x} c=0x{c_sp:x} init=0x{sp_init:x}"
        for idx, val in enumerate(callee_x_sentinels):
            assert c_cpu.x[19 + idx] == val, f"{tag}: callee-saved x{19 + idx} clobbered: 0x{c_cpu.x[19 + idx]:x} != 0x{val:x}"
        for idx, val in enumerate(callee_v_sentinels):
            got = int.from_bytes(bytes(c_cpu.v[8 + idx].b), "little")
            assert got == val, f"{tag}: callee-saved v{8 + idx} clobbered"
        if check_x0:
            assert c_x0 == uc_x0, f"{tag}: x0 mismatch uc=0x{uc_x0:016x} c=0x{c_x0:016x}"
        if check_v0:
            assert c_v0 == uc_v0, f"{tag}: v0 mismatch uc=0x{uc_v0:032x} c=0x{c_v0:032x}"
        assert c_log == uc_log, f"{tag}: call log mismatch!\n  UC ({len(uc_log)}): {uc_log}\n  C  ({len(c_log)}): {c_log}"
        for a, sz in check_ranges:
            if c_mem[a] != uc_mem[a]:
                raise AssertionError(
                    f"{tag}: mem[0x{a:08x}:+0x{sz:x}] mismatch!\n"
                    f"  UC: {uc_mem[a].hex()}\n"
                    f"  C : {c_mem[a].hex()}"
                )
        self.passed += 1


# ============================================================================
# 1. 0x02a27e80: agl::lyr::RenderDisplay::draw
# ============================================================================
def test_02a27e80(h: Harness):
    this_p  = HEAP_BASE + 0x1000
    ctx_p   = HEAP_BASE + 0x2000
    layer_p = HEAP_BASE + 0x3000
    vtbl_p  = HEAP_BASE + 0x4000

    fn_48 = STUB_BASE + 0x0100
    fn_20 = STUB_BASE + 0x0110
    fn_80 = STUB_BASE + 0x0120
    fn_70 = STUB_BASE + 0x0130

    cases = [
        ("steps=-1, flags=0x00", -1, 0x00, 0x05, 0x1234000000000007),
        ("steps=0,  flags=0x08",  0, 0x08, 0x01, 0x0000000000000000),
        ("steps=0,  flags=0x20",  0, 0x20, 0x02, 0x0000000000000003),
        ("steps=1,  flags=0x28",  1, 0x28, 0x09, 0xABCD000000000001),
        ("steps=4,  flags=0x38",  4, 0x38, 0xFF, 0x0000000000000002),
    ]
    for desc, steps, flags, b8, x3_val in cases:
        mem = {
            this_p + 0x8: u8(b8),
            this_p + 0x710: u32(flags),
            layer_p: u64(vtbl_p),
            vtbl_p + 0x20: u64(fn_20),
            vtbl_p + 0x48: u64(fn_48),
            vtbl_p + 0x70: u64(fn_70),
            vtbl_p + 0x80: u64(fn_80),
        }

        def st_b710(ctx, addr):
            # Mark [x0] so we verify w25 overwrite before 0x2a26100
            ctx.wr(ctx.get_x(0), u32(0xDEAD0000))
            ctx.log.append(("b710", ctx.get_lr(), tuple(ctx.get_x(i) for i in range(7))))

        def st_9960(ctx, addr):
            ctx.log.append(("9960", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))

        def st_v48(ctx, addr):
            ctx.log.append(("v48", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        def st_6080(ctx, addr):
            ctx.log.append(("6080", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        def st_v20(ctx, addr):
            ctx.log.append(("v20", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, steps & 0xFFFFFFFF)

        def st_v80(ctx, addr):
            ctx.log.append(("v80", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        def st_6100(ctx, addr):
            step_field = struct.unpack("<I", ctx.rd(ctx.get_x(1), 4))[0]
            ctx.log.append(("6100", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), step_field))

        def st_61f0(ctx, addr):
            ctx.log.append(("61f0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        def st_v70(ctx, addr):
            ctx.log.append(("v70", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        stubs = {
            0x02a2b710: st_b710,
            0x029a9960: st_9960,
            fn_48: st_v48,
            0x02a26080: st_6080,
            fn_20: st_v20,
            fn_80: st_v80,
            0x02a26100: st_6100,
            0x02a261f0: st_61f0,
            fn_70: st_v70,
        }
        h.run_both(0x02a27e80, x_in={0: this_p, 1: ctx_p, 2: layer_p, 3: x3_val},
                   mem_init=mem, stubs=stubs, label=desc)
    print(f"  [PASS] 0x02a27e80 (agl::lyr::RenderDisplay::draw): {len(cases)}/{len(cases)}")


# ============================================================================
# 2. 0x01fe5d70: MainScene::calc entry wrapper
# ============================================================================
def test_01fe5d70(h: Harness):
    this_p = HEAP_BASE + 0x1000
    vtbl_p = HEAP_BASE + 0x1200
    g1_obj = HEAP_BASE + 0x2000
    g2_obj = HEAP_BASE + 0x3000
    fn_90  = STUB_BASE + 0x0200

    g1_slot = h.rd_clean64(0x042d0780)
    g2_slot = h.rd_clean64(0x042d0f28)

    mem = {
        g1_slot: u64(g1_obj),
        g2_slot: u64(g2_obj),
        this_p: u64(vtbl_p),
        vtbl_p + 0x90: u64(fn_90),
    }

    def st_1(ctx, addr):
        ctx.log.append(("1794d20", ctx.get_lr(), ctx.get_x(0)))

    def st_2(ctx, addr):
        ctx.log.append(("1b12d20", ctx.get_lr(), ctx.get_x(0)))

    def st_tail(ctx, addr):
        ctx.log.append(("v90", ctx.get_lr(), ctx.get_x(0)))

    stubs = {0x01794d20: st_1, 0x01b12d20: st_2, fn_90: st_tail}
    h.run_both(0x01fe5d70, x_in={0: this_p}, mem_init=mem, stubs=stubs, label="mainscene_entry")
    print("  [PASS] 0x01fe5d70 (MainScene::calc entry wrapper): 1/1")


# ============================================================================
# 3. 0x02c805d0: UI RenderStep draw callback
# ============================================================================
def test_02c805d0(h: Harness):
    this_p = HEAP_BASE + 0x1000
    info_p = HEAP_BASE + 0x2000
    alt_p  = HEAP_BASE + 0x3000
    eui_p  = HEAP_BASE + 0x4000
    ctx50  = HEAP_BASE + 0x5000

    flag_slot = h.rd_clean64(0x0431d460)
    eui_slot  = h.rd_clean64(0x042d0c80)

    cases = [
        ("disabled=1",      1, 1, 0),
        ("state=0_tail",    0, 0, 0),
        ("state=3_tail",    0, 3, alt_p),
        ("state=1_p220=0",  0, 1, 0),
        ("state=2_p220!=0", 0, 2, alt_p),
    ]
    for desc, dis, state, p220 in cases:
        mem = {
            flag_slot: u8(dis),
            eui_slot: u64(eui_p),
            this_p + 0x202: u8(state),
            this_p + 0x220: u64(p220),
            info_p + 0x50: u64(ctx50),
        }

        def st_62e0(ctx, addr):
            # Poison bytes at +0 and +0x65 to verify zero stores
            ctx.wr(ctx.get_x(0), b"\xFF" * 0x70)
            ctx.log.append(("62e0", ctx.get_lr(), ctx.get_x(0)))

        def st_6380(ctx, addr):
            x0 = ctx.get_x(0)
            ctx.log.append(("6380", ctx.get_lr(), x0, ctx.get_x(1),
                            ctx.rd(x0, 2), ctx.rd(x0 + 0x65, 1)))

        def st_9880(ctx, addr):
            ctx.log.append(("9880", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        def st_4560(ctx, addr):
            sp_28 = ctx.get_x(2)
            # Read full struct [sp+0x28 .. sp+0x51] (41 bytes)
            ctx.log.append(("4560", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), sp_28,
                            ctx.rd(sp_28, 0x29)))

        def st_44c0(ctx, addr):
            ctx.log.append(("44c0_tail", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))

        stubs = {
            0x029a62e0: st_62e0,
            0x029a6380: st_6380,
            0x029a9880: st_9880,
            0x02dd4560: st_4560,
            0x02dd44c0: st_44c0,
        }
        h.run_both(0x02c805d0, x_in={0: this_p, 1: info_p}, mem_init=mem, stubs=stubs, label=desc)
    print(f"  [PASS] 0x02c805d0 (UI RenderStep draw callback): {len(cases)}/{len(cases)}")


# ============================================================================
# 4. 0x02dd44c0: eui::Draw
# ============================================================================
def test_02dd44c0(h: Harness):
    this_p = HEAP_BASE + 0x1000
    info_p = HEAP_BASE + 0x2000
    gctx_p = HEAP_BASE + 0x3000
    mgr_p  = HEAP_BASE + 0x4000

    cases = [
        ("x2=0, p18=0",     0,      HEAP_BASE + 0x5100, 0),
        ("x2=0, p18!=0",    0,      HEAP_BASE + 0x5100, HEAP_BASE + 0x5200),
        ("x2!=0, p18=0",    gctx_p, HEAP_BASE + 0x5100, 0),
        ("x2!=0, p18!=0",   gctx_p, HEAP_BASE + 0x5100, HEAP_BASE + 0x5200),
    ]
    for desc, x2_in, p10, p18 in cases:
        mem = {
            this_p + 0x448: u64(mgr_p),
            info_p + 0x10: u64(p10),
            info_p + 0x18: u64(p18),
            info_p + 0x20: u64(HEAP_BASE + 0x5300),
            info_p + 0x50: u64(HEAP_BASE + 0x5400),
        }

        def st_62e0(ctx, addr):
            ctx.wr(ctx.get_x(0), b"\xEE" * 0x70)
            ctx.log.append(("62e0", ctx.get_lr(), ctx.get_x(0)))

        def st_6380(ctx, addr):
            x0 = ctx.get_x(0)
            ctx.log.append(("6380", ctx.get_lr(), x0, ctx.get_x(1),
                            ctx.rd(x0, 2), ctx.rd(x0 + 0x65, 1)))

        def st_4db0(ctx, addr):
            x1 = ctx.get_x(1)
            pair = struct.unpack("<QQ", ctx.rd(x1, 16))
            inner = ctx.rd(pair[1], 0x29)
            ctx.log.append(("4db0", ctx.get_lr(), ctx.get_x(0), x1, pair, inner))

        stubs = {0x029a62e0: st_62e0, 0x029a6380: st_6380, 0x02da4db0: st_4db0}
        h.run_both(0x02dd44c0, x_in={0: this_p, 1: info_p, 2: x2_in}, mem_init=mem, stubs=stubs, label=desc)
    print(f"  [PASS] 0x02dd44c0 (eui::Draw): {len(cases)}/{len(cases)}")


# ============================================================================
# 5. 0x02dd4560: eui::Draw inner
# ============================================================================
def test_02dd4560(h: Harness):
    this_p = HEAP_BASE + 0x1000
    mgr_p  = HEAP_BASE + 0x2000
    a1     = HEAP_BASE + 0x3000
    a2     = HEAP_BASE + 0x4000

    mem = {this_p + 0x448: u64(mgr_p)}

    def st_4db0(ctx, addr):
        x1 = ctx.get_x(1)
        ctx.log.append(("4db0", ctx.get_lr(), ctx.get_x(0), x1, ctx.rd(x1, 16)))

    h.run_both(0x02dd4560, x_in={0: this_p, 1: a1, 2: a2}, mem_init=mem,
               stubs={0x02da4db0: st_4db0}, label="inner_draw")
    print("  [PASS] 0x02dd4560 (eui::Draw inner): 1/1")


# ============================================================================
# 6. 0x02da4db0: eui::ScreenMgr::draw
# ============================================================================
def test_02da4db0(h: Harness):
    mgr_p  = HEAP_BASE + 0x1000
    arg_p  = HEAP_BASE + 0x2000
    vtbl_p = HEAP_BASE + 0x2400
    fn_78  = STUB_BASE + 0x0300

    # Case 1: state == 3 -> immediate return
    h.run_both(0x02da4db0, x_in={0: mgr_p, 1: arg_p},
               mem_init={mgr_p + 0x48: u32(3)}, stubs={}, label="state=3_skip")

    # Case 2: empty list (node == head)
    head = mgr_p + 0x60
    mem = {
        mgr_p: u64(vtbl_p),
        mgr_p + 0x48: u32(1),
        mgr_p + 0x68: u64(head),
        vtbl_p + 0x78: u64(fn_78),
    }

    def st_lock(ctx, addr):
        ctx.log.append(("lock", ctx.get_lr(), ctx.get_x(0)))

    def st_v78(ctx, addr):
        ctx.log.append(("v78", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

    def st_unlock(ctx, addr):
        ctx.log.append(("unlock", ctx.get_lr(), ctx.get_x(0)))

    def st_rec(ctx, addr):
        ctx.log.append(("rec_4db0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

    stubs = {0x029a3520: st_lock, fn_78: st_v78, 0x029a35d0: st_unlock, 0x02da4db0: st_rec}
    h.run_both(0x02da4db0, x_in={0: mgr_p, 1: arg_p}, mem_init=mem, stubs=stubs,
               label="empty_list", recursive_stub=True)

    # Case 3 & 4: 3 children (incl. state=3 skip + nested grandchild) with positive (+0x20) and negative (-0x10) offset
    for desc, off_val in [("3_children_pos_off", 0x20), ("3_children_neg_off", -0x10)]:
        c0 = HEAP_BASE + 0x3100
        c1 = HEAP_BASE + 0x3300
        c2 = HEAP_BASE + 0x3500
        gc = HEAP_BASE + 0x3700
        n0 = c0 + off_val
        n1 = c1 + off_val
        n2 = c2 + off_val
        gn = gc + off_val
        mem = {
            mgr_p: u64(vtbl_p),
            mgr_p + 0x48: u32(2),
            mgr_p + 0x68: u64(n0),
            mgr_p + 0x74: i32(off_val),
            vtbl_p + 0x78: u64(fn_78),
            # c0: active, no children
            c0: u64(vtbl_p),
            c0 + 0x48: u32(1),
            c0 + 0x68: u64(c0 + 0x60),
            n0 + 8: u64(n1),
            # c1: state=3 (skipped!)
            c1 + 0x48: u32(3),
            n1 + 8: u64(n2),
            # c2: active, 1 grandchild gc
            c2: u64(vtbl_p),
            c2 + 0x48: u32(0),
            c2 + 0x68: u64(gn),
            c2 + 0x74: i32(off_val),
            n2 + 8: u64(head),
            # gc: active, no children
            gc: u64(vtbl_p),
            gc + 0x48: u32(2),
            gc + 0x68: u64(gc + 0x60),
            gn + 8: u64(c2 + 0x60),
        }
        h.run_both(0x02da4db0, x_in={0: mgr_p, 1: arg_p}, mem_init=mem, stubs=stubs,
                   label=desc, recursive_stub=True)
    print("  [PASS] 0x02da4db0 (eui::ScreenMgr::draw): 4/4")


# ============================================================================
# 7. 0x02b58190: eui::TextBox::DrawSelf
# ============================================================================
def test_02b58190(h: Harness):
    tb = HEAP_BASE + 0x1000
    for st in (0, 1, 2, 3):
        def st_tail(ctx, addr):
            ctx.log.append(("293c550", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
        h.run_both(0x02b58190, x_in={0: tb, 1: 0x6402000, 2: 0x6403000},
                   mem_init={tb + 0x15c: u8(st)}, stubs={0x0293c550: st_tail},
                   label=f"state={st}")
    print("  [PASS] 0x02b58190 (eui::TextBox::DrawSelf): 4/4")


# ============================================================================
# 8. 0x0293c550: nn::ui2d::TextBox::DrawSelf
# ============================================================================
def test_0293c550(h: Harness):
    tb     = HEAP_BASE + 0x1000
    dinfo  = HEAP_BASE + 0x2000
    cmdbuf = HEAP_BASE + 0x3000
    mat    = HEAP_BASE + 0x4000
    fnt    = HEAP_BASE + 0x4400
    disp   = HEAP_BASE + 0x4800
    res    = HEAP_BASE + 0x5000
    drawer = HEAP_BASE + 0x5400
    vtbl   = HEAP_BASE + 0x5800
    fn_20  = STUB_BASE + 0x0400

    cases = [
        ("len=0",    0, fnt, mat, 0),
        ("fnt=0",    5, 0,   mat, 0),
        ("mat=0",    5, fnt, 0,   0),
        ("flag62=0", 5, fnt, mat, 0),
        ("flag62=2", 5, fnt, mat, 2),
    ]
    for desc, slen, p_f0, p_140, f62 in cases:
        mem = {
            tb + 0x112: u16(slen),
            tb + 0xf0: u64(p_f0),
            tb + 0x140: u64(p_140),
            tb + 0x148: u64(disp),
            tb + 0x62: u8(f62),
            dinfo + 0xb8: u64(res),
            res + 0x80: u64(drawer),
            drawer: u64(vtbl),
            vtbl + 0x20: u64(fn_20),
        }

        def st_d2b0(ctx, addr):
            ctx.log.append(("d2b0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        def st_7f90(ctx, addr):
            ctx.log.append(("7f90", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, HEAP_BASE + 0x6000)

        def st_a490(ctx, addr):
            ctx.log.append(("a490", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        def st_6c60(ctx, addr):
            ctx.log.append(("6c60", ctx.get_lr(), ctx.get_x(0)))

        def st_v20(ctx, addr):
            ctx.log.append(("v20", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))

        stubs = {
            0x0292d2b0: st_d2b0,
            0x02917f90: st_7f90,
            0x028fa490: st_a490,
            0x02916c60: st_6c60,
            fn_20: st_v20,
        }
        h.run_both(0x0293c550, x_in={0: tb, 1: dinfo, 2: cmdbuf}, mem_init=mem,
                   check_ranges=[(dinfo + 0x18c, 4)], stubs=stubs, label=desc)
    print(f"  [PASS] 0x0293c550 (nn::ui2d::TextBox::DrawSelf): {len(cases)}/{len(cases)}")


# ============================================================================
# 9. 0x0292d2b0: nn::ui2d::Material::SetupGX
# ============================================================================
def test_0292d2b0(h: Harness):
    mat    = HEAP_BASE + 0x1000
    cmdbuf = HEAP_BASE + 0x2000
    blend  = HEAP_BASE + 0x3000
    buf18  = HEAP_BASE + 0x4000
    cmd_b8 = HEAP_BASE + 0x5000

    fn1_addr = STUB_BASE + 0x0500
    fn2_addr = STUB_BASE + 0x0510

    got_4e8 = h.rd_clean64(0x043184e8)
    got_858 = h.rd_clean64(0x04318858)

    cases = [
        ("bit9=0",              0x000, 0, 0x3F800000),
        ("bit9=1_w8=0x200",     0x200, 0, 0x3F000000),
        ("bit9=1_w8=0x23F",     0x23F, 3, 0x80000000),
        ("bit9=1_w8=0x215",     0x215, 5, 0x7FC01234),
        ("bit9=1_w8=0x22A",     0x22A, 7, 0xBF400000),
    ]
    for desc, w8_val, tbl_idx, ref_bits in cases:
        off = (((w8_val >> 2) & 3) * 0x14) + (((w8_val & 3) << 4) + (w8_val & 0x30))
        mem = {
            mat + 0x10: u32(w8_val),
            mat + 0x18: u64(buf18),
            mat + 0x40: u64(blend),
            buf18 + off: u8(tbl_idx) + b"\x00\x00\x00" + u32(ref_bits),
            cmdbuf + 0xb8: u64(cmd_b8),
            got_4e8: u64(fn1_addr),
            got_858: u64(fn2_addr),
        }

        def st_fn1(ctx, addr):
            ctx.log.append(("fn1", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        def st_fn2(ctx, addr):
            ctx.log.append(("fn2", ctx.get_lr(), ctx.get_x(0), ctx.get_s_bits(0)))

        def st_a490(ctx, addr):
            ctx.log.append(("a490", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        stubs = {fn1_addr: st_fn1, fn2_addr: st_fn2, 0x028fa490: st_a490}
        h.run_both(0x0292d2b0, x_in={0: mat, 1: cmdbuf}, mem_init=mem, stubs=stubs, label=desc)
    print(f"  [PASS] 0x0292d2b0 (nn::ui2d::Material::SetupGX): {len(cases)}/{len(cases)}")


# ============================================================================
# 10. 0x0290f010: nn::font::RectDrawer::Draw
# ============================================================================
def test_0290f010(h: Harness):
    drawer = HEAP_BASE + 0x1000
    cmdbuf = HEAP_BASE + 0x2000
    disp   = HEAP_BASE + 0x3000
    pool   = HEAP_BASE + 0x4000
    arr10  = HEAP_BASE + 0x5000

    cases = [
        ("cnt=0_skip",         0,  0, 10, 5,  0, 0, 0x100, 0x3),
        ("cnt=-2_skip",       -2,  0, 10, 5,  0, 0, 0x100, 0x3),
        ("pool_flag2_skip",    3,  2, 10, 5,  0, 0, 0x100, 0x3),
        ("cap_lt_skip",        3,  0,  4, 5,  0, 0, 0x100, 0x3),
        ("single_pass_idx0",   3,  0, 10, 5,  0, 0, 0x100, 0x6),
        ("single_pass_idx2",   3,  0, 10, 5,  2, 0, 0x100, 0x5),
        ("dual_pass_align100", 3,  0, 10, 5,  1, 1, 0x100, 0x7),
        ("dual_pass_align40",  3,  0, 10, 5,  0, 1, 0x40,  0x2),
        ("dual_pass_neg_idx",  3,  0, 10, 5, -1, 1, 0x80,  0x4),
    ]
    for desc, cnt, pflag, cap, req, idx30, dual, align, w23 in cases:
        entry_addr = arr10 + (idx30 << 4)
        mem = {
            drawer + 0x8c: i32(cap),
            disp + 0x0: u32(0x120),
            disp + 0x4: u32(0x340),
            disp + 0x8: u32(w23),
            disp + 0x98: i32(cnt),
            disp + 0x9c: i32(req),
            disp + 0xb0: u64(pool),
            disp + 0xb9: u8(dual),
            pool + 0x0: u8(pflag),
            pool + 0x10: u64(arr10),
            pool + 0x20: u64(align),
            pool + 0x30: i32(idx30),
            entry_addr: u64(0x100000000) + u64(0xCAFEBABE11223344),
        }

        def st_f130(ctx, addr):
            x4 = ctx.get_x(4)
            x5 = ctx.get_x(5)
            ctx.log.append(("f130", ctx.get_lr(),
                            ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3),
                            x4, x5, ctx.rd(x4, 16), ctx.rd(x5, 16)))

        h.run_both(0x0290f010, x_in={0: drawer, 1: cmdbuf, 2: disp}, mem_init=mem,
                   stubs={0x0290f130: st_f130}, label=desc)
    print(f"  [PASS] 0x0290f010 (nn::font::RectDrawer::Draw): {len(cases)}/{len(cases)}")


# ============================================================================
# 11. 0x0290f130: nn::font::RectDrawer::DrawImpl
# ============================================================================
def test_0290f130(h: Harness):
    drawer = HEAP_BASE + 0x1000
    cmdbuf = HEAP_BASE + 0x2000
    batch  = HEAP_BASE + 0x3000
    x4_gpu = HEAP_BASE + 0x4000
    x5_gpu = HEAP_BASE + 0x4020
    sh_res = HEAP_BASE + 0x5000
    sh_b20 = HEAP_BASE + 0x5200
    sh_obj = HEAP_BASE + 0x5800
    sh_tbl = h.rd_clean64(0x04318ad0)

    # Set up shader object lookup table for all 6 shader indices (w27 = 0..5)
    base_mem = {
        drawer + 0x8: u64(HEAP_BASE + 0x4800),
        drawer + 0x10: u32(1),  # idx_10
        x5_gpu: u64(0x200000000) + u64(0xAABBCCDD),
        sh_res + 0x20: u64(sh_b20),
        sh_tbl + 8: u64(0x10),
    }
    for s in range(6):
        obj_p = sh_obj + s * 0x80
        base_mem[sh_b20 + (s << 6) + 0x10] = u64(obj_p)
        base_mem[obj_p + 0x68] = u64(0x770000 + s)
        base_mem[drawer + 0x14 + s * 4] = u32(10 + s)
        base_mem[drawer + 0x2c + s * 4] = u32(20 + s)
        base_mem[drawer + 0x44 + s * 4] = u32(30 + s)
        base_mem[drawer + 0x5c + s * 4] = u32(40 + s)
        base_mem[drawer + 0x74 + s * 4] = u32(50 + s)

    # Case 0: cnt == 0
    h.run_both(0x0290f130, x_in={0: drawer, 1: cmdbuf, 2: batch, 3: 0, 4: x4_gpu, 5: x5_gpu},
               mem_init={**base_mem, batch + 0x80: u32(0)}, stubs={}, label="cnt=0")

    # Test all 8 values of w20 & 7 with 5 mixed batches (including w8==0 skip, same shader cache hit, shader switch, flag bit0=0/1)
    batches = [
        (HEAP_BASE + 0x6000, 3, 0x0),
        (HEAP_BASE + 0x6100, 0, 0x3),  # skipped (w8==0)
        (HEAP_BASE + 0x6200, 2, 0x1),  # same w28 as batch 0 -> shader cache HIT!
        (HEAP_BASE + 0x6300, 4, 0x2),  # flag bit 1 set -> shader switch!
        (HEAP_BASE + 0x6400, 5, 0x3),  # same w28 as batch 3 -> shader cache HIT + bit0=1!
    ]
    for w20 in range(8):
        mem = dict(base_mem)
        mem[batch + 0x80] = u32(len(batches))
        for i, (tex, w8, fl) in enumerate(batches):
            off = batch + i * 0x10
            mem[off] = u64(tex)
            mem[off + 8] = u32(w8)
            mem[off + 12] = u32(fl)

        def st_01b0(ctx, addr):
            ctx.log.append(("01b0", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, sh_res)

        def st_a680(ctx, addr):
            ctx.log.append(("a680", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))

        def st_a620(ctx, addr):
            ctx.log.append(("a620", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        def st_a0e0(ctx, addr):
            dst = ctx.get_x(1)
            src = ctx.get_x(0)
            ctx.log.append(("a0e0", ctx.get_lr(), src, dst, ctx.rd(dst, 16)))
            ctx.wr(dst, u64(src + 0x9000) + u64(0x1122))

        def st_a790(ctx, addr):
            ctx.log.append(("a790", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1),
                            ctx.rd(ctx.get_x(2), 16), ctx.get_x(3), ctx.get_x(4)))

        def st_b070(ctx, addr):
            ctx.log.append(("b070", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
                            ctx.get_x(3), ctx.rd(ctx.get_x(3), 16), ctx.get_x(4)))

        def st_b0e0(ctx, addr):
            ctx.log.append(("b0e0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
                            ctx.rd(ctx.get_x(3), 16), ctx.get_x(4)))

        def st_aff0(ctx, addr):
            ctx.log.append(("aff0", ctx.get_lr(), tuple(ctx.get_x(i) for i in range(5))))

        def st_a2f0(ctx, addr):
            ctx.log.append(("a2f0", ctx.get_lr(),
                            ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
                            ctx.rd(ctx.get_x(3), 16),
                            ctx.get_x(4), ctx.get_x(5), ctx.get_x(6), ctx.get_x(7)))

        stubs = {
            0x032101b0: st_01b0,
            0x028fa680: st_a680,
            0x028fa620: st_a620,
            0x028fa0e0: st_a0e0,
            0x028fa790: st_a790,
            0x028fb070: st_b070,
            0x028fb0e0: st_b0e0,
            0x028faff0: st_aff0,
            0x028fa2f0: st_a2f0,
        }
        h.run_both(0x0290f130, x_in={0: drawer, 1: cmdbuf, 2: batch, 3: w20, 4: x4_gpu, 5: x5_gpu},
                   mem_init=mem, stubs=stubs, label=f"w20={w20}")
    print("  [PASS] 0x0290f130 (nn::font::RectDrawer::DrawImpl): 9/9")


# ============================================================================
# 12. 0x029369e0: nn::ui2d::Picture::DrawSelf inner helper
# ============================================================================
def test_029369e0(h: Harness):
    pic    = HEAP_BASE + 0x1000
    dinfo  = HEAP_BASE + 0x2000
    cmdbuf = HEAP_BASE + 0x3000
    x3_obj = HEAP_BASE + 0x3400
    x4_obj = HEAP_BASE + 0x3800
    mat    = HEAP_BASE + 0x4000
    sh     = HEAP_BASE + 0x4400
    arr18  = HEAP_BASE + 0x4800
    pool   = HEAP_BASE + 0x5000
    arr10  = HEAP_BASE + 0x5400

    for b_val, off_c, off_10 in [(0, 0x10, 0x20), (1, 0x100, -0x40), (2, -0x20, 0x80), (3, 0, 0x400), (4, 0x50, 0x60)]:
        mem = {
            x3_obj + 0xa: u8(b_val),
            x4_obj + 0x4: u32(7),
            x4_obj + 0xc: i32(off_c),
            x4_obj + 0x10: i32(off_10),
            dinfo + 0xb8: u64(HEAP_BASE + 0x6000),
            dinfo + 0xc8: u64(pool),
            pool + 0x10: u64(arr10),
            pool + 0x30: i32(1),
            arr10 + 0x10: u64(0x300000000) + u64(0x55667788),
            mat + 0x20: u64(sh),
            mat + 0x4a: u16(2),
            sh + 0x18: u64(arr18),
            arr18 + 8: u32(0x19),
        }

        def st_7f90(ctx, addr):
            ctx.log.append(("7f90", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, HEAP_BASE + 0x6200)

        def st_a490(ctx, addr):
            ctx.log.append(("a490", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        def st_ff10(ctx, addr):
            ctx.log.append(("ff10", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, mat)

        def st_b070(ctx, addr):
            ctx.log.append(("b070", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
                            ctx.rd(ctx.get_x(3), 16), ctx.get_x(4)))

        def st_6840(ctx, addr):
            ctx.log.append(("6840", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        def st_d2b0(ctx, addr):
            ctx.log.append(("d2b0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        def st_cf10(ctx, addr):
            ctx.log.append(("cf10", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))

        stubs = {
            0x02917f90: st_7f90,
            0x028fa490: st_a490,
            0x0292ff10: st_ff10,
            0x028fb070: st_b070,
            0x02916840: st_6840,
            0x0292d2b0: st_d2b0,
            0x0292cf10: st_cf10,
        }
        h.run_both(0x029369e0, x_in={0: pic, 1: dinfo, 2: cmdbuf, 3: x3_obj, 4: x4_obj},
                   mem_init=mem, stubs=stubs, label=f"b={b_val}")
    print("  [PASS] 0x029369e0 (nn::ui2d::Picture::DrawSelf inner): 5/5")


# ============================================================================
# 13. 0x0294bee0: nn::ui2d::Window::DrawSelf
# ============================================================================
def test_0294bee0(h: Harness):
    win    = HEAP_BASE + 0x1000
    dinfo  = HEAP_BASE + 0x2000
    cmdbuf = HEAP_BASE + 0x3000
    pool   = HEAP_BASE + 0x4000

    cases = [
        ("pool_bit1_skip", 2, 0, 0),
        ("flag10a_bit1",   0, 2, 0),
        ("cnt128_nonzero", 0, 0, 4),
        ("per_frame_bd90", 0, 0, 0),
    ]
    for desc, pflag, f10a, cnt128 in cases:
        mem = {
            dinfo + 0xc8: u64(pool),
            pool: u8(pflag),
            win + 0x10a: u8(f10a),
            win + 0x128: u32(cnt128),
        }

        def st_baf0(ctx, addr):
            ctx.log.append(("baf0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))

        def st_bd90(ctx, addr):
            ctx.log.append(("bd90", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))

        h.run_both(0x0294bee0, x_in={0: win, 1: dinfo, 2: cmdbuf}, mem_init=mem,
                   stubs={0x0294baf0: st_baf0, 0x0294bd90: st_bd90}, label=desc)
    print(f"  [PASS] 0x0294bee0 (nn::ui2d::Window::DrawSelf): {len(cases)}/{len(cases)}")


# ============================================================================
# 14. 0x0294baf0: nn::ui2d::Window::DrawSelf (batched/split path)
# ============================================================================
def test_0294baf0(h: Harness):
    win    = HEAP_BASE + 0x1000
    dinfo  = HEAP_BASE + 0x2000
    cmdbuf = HEAP_BASE + 0x3000
    frames = HEAP_BASE + 0x4000
    cmat   = HEAP_BASE + 0x4400
    sh     = HEAP_BASE + 0x4800
    arr18  = HEAP_BASE + 0x4c00
    offs   = HEAP_BASE + 0x5000
    pool   = HEAP_BASE + 0x5400
    arr10  = HEAP_BASE + 0x5800
    res_b8 = HEAP_BASE + 0x5c00

    fmats = [HEAP_BASE + 0x6000 + i * 0x100 for i in range(4)]

    cases = [
        ("f0_inactive_c_skip",   0, 0, 0, 0, 0, 4, 0),
        ("batched_3_d90=1_c0",   1, 1, 2, 3, 0, 0, 0),
        ("batched_2_d90=0_c1",   2, 0, 0, 2, 0, 0, 1),
        ("frames_4_mixed_c0_f2", 3, 1, 2, 0, 4, 0, 0),
        ("frames_0_c2_skip",     1, 0, 0, 0, 0, 0, 2),
        ("frames_neg1_c1",       1, 0, 0, 0, -1, 0, 1),
    ]
    for desc, f0_bits, d90_ret, f62, cnt128, fcnt, f10a, mode in cases:
        mem = {
            win + 0x62: u8(f62),
            win + 0x108: u8(mode),
            win + 0x109: i8(fcnt),
            win + 0x10a: u8(f10a),
            win + 0x110: u64(frames),
            win + 0x118: u64(cmat),
            win + 0x120: u64(offs),
            win + 0x128: u32(cnt128),
            dinfo + 0xb8: u64(res_b8),
            dinfo + 0xc8: u64(pool),
            pool + 0x10: u64(arr10),
            pool + 0x30: i32(0),
            arr10: u64(0x400000000) + u64(0x99887766),
            sh + 0x18: u64(arr18),
            arr18 + 12: u32(0x2A),
            offs + 0: u32(0x10),
            offs + 4: u32(0x20),
            offs + 8: u32(0x30),
        }
        for i, fm in enumerate(fmats):
            mem[frames + i * 0x10 + 8] = u64(fm)
            bits = f0_bits if i == 0 else (0 if i == 1 else (i & 3))
            mem[fm + 0x14] = u8(bits)
            mem[fm + 0x20] = u64(sh)
            mem[fm + 0x4a] = u16(3)

        def make_log(name, ret=None):
            def _fn(ctx, addr):
                ctx.log.append((name, ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
                if ret is not None:
                    ctx.set_x(0, ret)
            return _fn

        def st_b070(ctx, addr):
            ctx.log.append(("b070", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
                            ctx.rd(ctx.get_x(3), 16), ctx.get_x(4)))

        def st_a270(ctx, addr):
            ctx.log.append(("a270", ctx.get_lr(), tuple(ctx.get_x(i) for i in range(6))))

        stubs = {
            0x02916d90: make_log("6d90", d90_ret),
            0x0292d380: make_log("d380"),
            0x02916d70: make_log("6d70"),
            0x0292d010: make_log("d010"),
            0x0292d2b0: make_log("d2b0"),
            0x02930690: make_log("0690"),
            0x0292b810: make_log("b810"),
            0x0292cf10: make_log("cf10"),
            0x0292cf90: make_log("cf90"),
            0x02916840: make_log("6840"),
            0x029167d0: make_log("67d0"),
            0x028fb070: st_b070,
            0x028fa270: st_a270,
        }
        h.run_both(0x0294baf0, x_in={0: win, 1: dinfo, 2: cmdbuf}, mem_init=mem, stubs=stubs, label=desc)
    print(f"  [PASS] 0x0294baf0 (nn::ui2d::Window::DrawSelf batched): {len(cases)}/{len(cases)}")


# ============================================================================
# 15. 0x0294bd90: nn::ui2d::Window::DrawSelf (per-frame path)
# ============================================================================
def test_0294bd90(h: Harness):
    win    = HEAP_BASE + 0x1000
    dinfo  = HEAP_BASE + 0x2000
    cmdbuf = HEAP_BASE + 0x3000
    frames = HEAP_BASE + 0x4000
    cmat   = HEAP_BASE + 0x4400
    sh     = HEAP_BASE + 0x4800
    res_b8 = HEAP_BASE + 0x5c00
    fmats  = [HEAP_BASE + 0x6000 + i * 0x100 for i in range(4)]

    cases = [
        ("fcnt=-1_skip_c",   -1, 0, 0, 4),
        ("fcnt=0_draw_c_f0",  0, 0, 0, 0),
        ("fcnt=4_d90=1_f2",   4, 1, 2, 0),
        ("fcnt=4_d90=0_f0_s", 4, 0, 0, 4),
    ]
    for desc, fcnt, d90_ret, f62, f10a in cases:
        mem = {
            win + 0x62: u8(f62),
            win + 0x109: i8(fcnt),
            win + 0x10a: u8(f10a),
            win + 0x110: u64(frames),
            win + 0x118: u64(cmat),
            dinfo + 0xb8: u64(res_b8),
        }
        for i, fm in enumerate(fmats):
            mem[frames + i * 0x10 + 8] = u64(fm)
            mem[fm + 0x14] = u8(0 if i == 1 else (i + 1))
            mem[fm + 0x20] = u64(sh)
            mem[fm + 0x4a] = u16(i)

        def make_log(name, ret=None):
            def _fn(ctx, addr):
                ctx.log.append((name, ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
                if ret is not None:
                    ctx.set_x(0, ret)
            return _fn

        stubs = {
            0x0292b810: make_log("b810"),
            0x02916d90: make_log("6d90", d90_ret),
            0x0292d380: make_log("d380"),
            0x02916d70: make_log("6d70"),
            0x0292cd70: make_log("cd70"),
            0x02917f90: make_log("7f90", HEAP_BASE + 0x7000),
            0x028fa490: make_log("a490"),
            0x02916840: make_log("6840"),
            0x029167d0: make_log("67d0"),
            0x02930690: make_log("0690"),
        }
        h.run_both(0x0294bd90, x_in={0: win, 1: dinfo, 2: cmdbuf}, mem_init=mem, stubs=stubs, label=desc)
    print(f"  [PASS] 0x0294bd90 (nn::ui2d::Window::DrawSelf frames): {len(cases)}/{len(cases)}")


# ============================================================================
# 16. 0x02b57f30: eui::TextBox::Calculate
# ============================================================================
def test_02b57f30(h: Harness):
    tb  = HEAP_BASE + 0x1000
    x1  = HEAP_BASE + 0x2000
    x2  = HEAP_BASE + 0x3000
    p1  = HEAP_BASE + 0x4000
    p2  = HEAP_BASE + 0x4200
    p3  = HEAP_BASE + 0x4400
    mgr = HEAP_BASE + 0x4600

    cases = [
        ("st=0_stays0",     0, 0,  10, 0, 0xFF),
        ("st=0_becomes2",   0, 0,  10, 2, 0xFE),
        ("st=1_w8>=w9",     1, 10, 10, None, 1),
        ("st=1_w8+1<w9",    1, 5,  10, 1, 0),
        ("st=1_w8+1==w9",   1, 9,  10, None, 3),
        ("st=2_w8>=w9",     2, 10, 10, None, 0),
        ("st=2_w8<w9",      2, 5,  10, 2, 1),
        ("st=3_w8<w9",      3, 5,  10, 3, 1),
    ]
    for desc, st, w8, w9, new_st, w3_in in cases:
        mem = {
            x2 + 0x20: u64(p1),
            p1 + 0x40: u64(p2),
            p2 + 0x10: u64(p3),
            p3 + 0x38: u64(mgr),
            mgr + 0x38: u32(w9),
            tb + 0x15c: u8(st),
            tb + 0x160: u32(w8),
            tb + 0x114: u16(0x81),
            x2 + 0x28: u8(0),
        }

        def st_8000(ctx, addr):
            ctx.log.append(("8000", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
            if new_st is not None:
                ctx.wr(tb + 0x15c, u8(new_st))

        def st_bc60(ctx, addr):
            ctx.log.append(("bc60_tail", ctx.get_lr(),
                            ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))

        h.run_both(0x02b57f30, x_in={0: tb, 1: x1, 2: x2, 3: w3_in}, mem_init=mem,
                   check_ranges=[(tb + 0x114, 4), (tb + 0x15c, 8), (x2 + 0x28, 4)],
                   stubs={0x02b58000: st_8000, 0x0293bc60: st_bc60}, label=desc)
    print(f"  [PASS] 0x02b57f30 (eui::TextBox::Calculate): {len(cases)}/{len(cases)}")


# ============================================================================
# 17. 0x0293bc60: nn::ui2d::TextBox::Calculate
# ============================================================================
def test_0293bc60(h: Harness):
    tb    = HEAP_BASE + 0x1000
    dinfo = HEAP_BASE + 0x2000
    x2    = HEAP_BASE + 0x3000
    vtbl  = HEAP_BASE + 0x3400
    p138  = HEAP_BASE + 0x3800
    strp  = HEAP_BASE + 0x3c00
    fn128 = STUB_BASE + 0x0600
    fn130 = STUB_BASE + 0x0610

    cases = [
        ("early_len0",            0, 1, 1, 0, 0x00, 0, 0),
        ("early_f0_0",            4, 0, 1, 0, 0x00, 0, 0),
        ("early_140_0",           4, 1, 0, 0, 0x00, 0, 0),
        ("early_0240_ret1",       4, 1, 1, 1, 0x00, 0, 0),
        ("clean_tail_b810",       4, 1, 1, 0, 0x00, 0, 0),
        ("dirty_utf8_p138_bit7",  4, 1, 1, 0, 0x84, 1, p138),
        ("dirty_utf8_null_nob7",  4, 1, 1, 0, 0x04, 1, 0),
        ("dirty_utf16_p138_nob7", 4, 1, 1, 0, 0x04, 0, p138),
        ("dirty_utf16_null_bit7", 4, 1, 1, 0, 0x84, 0, 0),
    ]
    for desc, slen, has_f0, has_140, ret_0240, f114, utf8, p138_v in cases:
        mem = {
            tb: u64(vtbl),
            vtbl + 0x128: u64(fn128),
            vtbl + 0x130: u64(fn130),
            tb + 0x5c: u8(0x3F),
            tb + 0xd8: u64(strp),
            tb + 0xf0: u64(HEAP_BASE + 0x4000 if has_f0 else 0),
            tb + 0x112: u16(slen),
            tb + 0x114: u16(f114),
            tb + 0x115: u8(0xFD),
            tb + 0x117: u8(utf8),
            tb + 0x138: u64(p138_v),
            tb + 0x140: u64(HEAP_BASE + 0x4200 if has_140 else 0),
            tb + 0x148: u64(HEAP_BASE + 0x4400),
            dinfo + 0xd0: u64(HEAP_BASE + 0x4600),
            p138: u64(0x1111222233334444) + u64(0x5555666677778888),
        }

        def st_edc0(ctx, addr):
            ctx.log.append(("edc0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))

        def st_0240(ctx, addr):
            ctx.log.append(("0240", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, ret_0240)

        def make_log(name, n=2):
            def _fn(ctx, addr):
                ctx.log.append((name, ctx.get_lr(), tuple(ctx.get_x(i) for i in range(n))))
            return _fn

        def st_v130_128(name):
            def _fn(ctx, addr):
                w = ctx.get_x(1)
                ctx.log.append((name, ctx.get_lr(), ctx.get_x(0), w, ctx.rd(w + 0x60, 1)))
                # Write a sentinel at [sp+0x60] (w + 0x58) so bit-7 callback reads it!
                ctx.wr(w + 0x58, u64(0xCAFE000012345678))
            return _fn

        def st_26e0(ctx, addr):
            w = ctx.get_x(0)
            ctx.log.append(("26e0", ctx.get_lr(), w, ctx.rd(w + 0x30, 8)))

        stubs = {
            0x0292edc0: st_edc0,
            0x02930240: st_0240,
            0x029028c0: make_log("28c0", 2),
            0x029288f0: make_log("88f0", 2),
            0x0293b810: make_log("b810", 2),
            0x02909490: make_log("9490", 1),
            0x0290ac80: make_log("ac80", 1),
            fn130: st_v130_128("v130"),
            fn128: st_v130_128("v128"),
            0x029026e0: st_26e0,
            0x02909e00: make_log("9e00", 6),
            0x02909d70: make_log("9d70", 3),
            0x0290b720: make_log("b720", 6),
            0x0290b690: make_log("b690", 3),
            0x029026f0: make_log("26f0", 1),
            0x0293be60: make_log("be60", 2),
            0x0293c1e0: make_log("c1e0", 2),
            0x029094e0: make_log("94e0", 1),
            0x0290acd0: make_log("acd0", 1),
        }
        h.run_both(0x0293bc60, x_in={0: tb, 1: dinfo, 2: x2, 3: 0xFD}, mem_init=mem,
                   check_ranges=[(tb + 0x5c, 4), (tb + 0x114, 4)], stubs=stubs, label=desc)
    print(f"  [PASS] 0x0293bc60 (nn::ui2d::TextBox::Calculate): {len(cases)}/{len(cases)}")


# ============================================================================
# 18. 0x0292fb20: nn::ui2d::Pane::Draw
# ============================================================================
def test_0292fb20(h: Harness):
    pane   = HEAP_BASE + 0x1000
    dinfo  = HEAP_BASE + 0x2000
    cmdbuf = HEAP_BASE + 0x3000
    vtbl   = HEAP_BASE + 0x3400
    cvtbl  = HEAP_BASE + 0x3800
    fn_a8  = STUB_BASE + 0x0700
    fn_a0  = STUB_BASE + 0x0710

    # Capture structure for [x21 + 0x62] & 2 != 0
    cap_base = HEAP_BASE + 0x5000

    cases = [
        ("vis_00_skip",           0x00, 0x10, 0xFF, 0x00, 0,  0),
        ("vis_01_skip",           0x01, 0x10, 0xFF, 0x00, 0,  0),
        ("vis_80_skip",           0x80, 0x10, 0xFF, 0x00, 0,  0),
        ("self_and_3children",    0x81, 0x10, 0xFF, 0x00, 3,  0),
        ("skip_self_draw_kids",   0x81, 0x00, 0xFF, 0x00, 2,  0),
        ("alpha0_skip_kids_83",   0x83, 0x10, 0x00, 0x00, 2,  0),
        ("alpha0_draw_kids_81",   0x81, 0x10, 0x00, 0x00, 2,  0),
        ("capture_pos_s8",        0x81, 0x10, 0xFF, 0x02, 1,  2),
        ("capture_neg_s8",        0x83, 0x10, 0x80, 0x02, 1, -1),
    ]
    for desc, f58, f5c, f5a, f62, nkids, s8_delta in cases:
        mem = {
            pane: u64(vtbl),
            vtbl + 0xa8: u64(fn_a8),
            cvtbl + 0xa0: u64(fn_a0),
            pane + 0x58: u8(f58),
            pane + 0x5a: u8(f5a),
            pane + 0x5c: u8(f5c),
            pane + 0x62: u8(f62),
            pane + 0xa8: u64(cap_base),
        }
        # Capture lookup structure:
        #   x9 = cap_base + 0xc
        #   w8 = [cap_base + 0x10] = 0x20
        #   x10 = w8 + 4 = 0x24
        #   w11 = [x9 + 0x24] + w8 = 0x40 + 0x20 = 0x60
        #   s11 = int8([x9 + 0x60 + 0xc]) = s8_delta
        #   x10' = 0x24 + (s11 << 2)
        #   w8_2 = [x9 + x10'] + w8 = 0x80 + 0x20 = 0xa0
        #   result = [x9 + 0xa0 + 8]
        x9 = cap_base + 0xc
        mem[cap_base + 0x10] = u32(0x20)
        mem[x9 + 0x24] = u32(0x40)
        mem[x9 + 0x60 + 0xc] = i8(s8_delta)
        mem[x9 + 0x24 + (s8_delta << 2)] = u32(0x80)
        mem[x9 + 0xa0 + 8] = u64(HEAP_BASE + 0x7770 + (s8_delta & 0xF))

        head = pane + 0x20
        if nkids == 0:
            mem[pane + 0x28] = u64(head)
        else:
            kids = [HEAP_BASE + 0x6000 + i * 0x100 for i in range(nkids)]
            mem[pane + 0x28] = u64(kids[0] + 8)
            for i, k in enumerate(kids):
                mem[k] = u64(cvtbl)
                nxt = (kids[i + 1] + 8) if (i + 1 < nkids) else head
                mem[k + 0x10] = u64(nxt)

        def make_log(name):
            def _fn(ctx, addr):
                ctx.log.append((name, ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
            return _fn

        stubs = {
            fn_a8: make_log("drawself"),
            fn_a0: make_log("child_draw"),
            0x029324a0: make_log("capture_24a0"),
        }
        h.run_both(0x0292fb20, x_in={0: pane, 1: dinfo, 2: cmdbuf}, mem_init=mem, stubs=stubs, label=desc)
    print(f"  [PASS] 0x0292fb20 (nn::ui2d::Pane::Draw): {len(cases)}/{len(cases)}")


# ============================================================================
# 19. 0x02d9f660: eui::Calc callee #1
# ============================================================================
def test_02d9f660(h: Harness):
    this_p = HEAP_BASE + 0x1000
    sub_p  = HEAP_BASE + 0x2000
    g_obj  = HEAP_BASE + 0x3000
    g_vtbl = HEAP_BASE + 0x3400
    fn_b0  = STUB_BASE + 0x0800
    got_a60 = h.rd_clean64(0x042d0a60)

    cases = [
        ("sub_null",       0,     0),
        ("sub_w22=0",      sub_p, 0),
        ("sub_w22=1",      sub_p, 1),
        ("sub_w22=0xFF",   sub_p, 0xFF),
    ]
    for desc, sub_ptr, fl3e in cases:
        mem = {
            this_p + 0x10: u64(sub_ptr),
            sub_p + 0x3e: u8(fl3e),
            got_a60: u64(g_obj),
            g_obj: u64(g_vtbl),
            g_vtbl + 0xb0: u64(fn_b0),
        }

        def st_lock(ctx, addr):
            ctx.log.append(("lock", ctx.get_lr(), ctx.get_x(0)))

        def st_unlock(ctx, addr):
            ctx.log.append(("unlock", ctx.get_lr(), ctx.get_x(0)))

        def st_74a0(ctx, addr):
            ctx.log.append(("74a0", ctx.get_lr(), ctx.get_x(0)))

        def st_vb0(ctx, addr):
            ctx.log.append(("vb0", ctx.get_lr(), ctx.get_x(0)))

        stubs = {
            0x029a25a0: st_lock,
            0x029a25c0: st_unlock,
            0x02b574a0: st_74a0,
            fn_b0: st_vb0,
        }
        h.run_both(0x02d9f660, x_in={0: this_p}, mem_init=mem, stubs=stubs, label=desc)
    print(f"  [PASS] 0x02d9f660 (eui::Calc callee #1): {len(cases)}/{len(cases)}")


# ============================================================================
# 20. 0x02dd3b00: eui::Calc callee #2
# ============================================================================
def test_02dd3b00(h: Harness):
    this_p  = HEAP_BASE + 0x1000
    step_p  = HEAP_BASE + 0x2000
    step_p2 = HEAP_BASE + 0x2400
    cb_p    = HEAP_BASE + 0x3000
    cb_vtbl = HEAP_BASE + 0x3400
    fn_cb0  = STUB_BASE + 0x0820

    cases = [
        ("p8_null",             0,      0,    False),
        ("p8_no_cb",            step_p, 0,    False),
        ("p8_with_cb_same",     step_p, cb_p, False),
        ("p8_with_cb_mutates8", step_p, cb_p, True),
    ]
    for desc, p8, p20, mutate_p8 in cases:
        mem = {
            this_p + 0x08: u64(p8),
            this_p + 0x20: u64(p20),
            cb_p: u64(cb_vtbl),
            cb_vtbl: u64(fn_cb0),
        }

        def st_cb0(ctx, addr, mut=mutate_p8):
            ctx.log.append(("cb0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
            if mut:
                ctx.wr(this_p + 0x08, u64(step_p2))

        def st_8c00(ctx, addr):
            ctx.log.append(("8c00_tail", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        stubs = {fn_cb0: st_cb0, 0x02b78c00: st_8c00}
        h.run_both(0x02dd3b00, x_in={0: this_p}, mem_init=mem, stubs=stubs, label=desc)
    print(f"  [PASS] 0x02dd3b00 (eui::Calc callee #2): {len(cases)}/{len(cases)}")


# ============================================================================
# 21. 0x02b78c00: eui::Calc callee #2 frame-rate/delta step (pure FP leaf)
# ============================================================================
def test_02b78c00(h: Harness):
    obj = HEAP_BASE + 0x1000
    arg = HEAP_BASE + 0x1100
    rng = random.Random(3021)

    cases = [
        # (desc, x0_i32, x0_f4, x0_f8, x0_fc, x0_f14, x1_f0, x1_f4, x1_f8)
        ("s0=0_normal",      2, 30.0, 60.0, 30.0, 0.25,  0.0, 0.5, 0.1),
        ("s0=-0.0_mi_wrap",  1, 60.0, 60.0, 60.0, 0.9,  -0.0, 0.5, 5.0),
        ("s0=0_ge_0999",     2, 30.0, 60.0, 30.0, 0.0,   0.0, 0.0, 0.0),
        ("s0_lt_s2",         2, 30.0, 60.0, 45.0, 0.5,  30.0, 0.5, 0.2),
        ("s0_eq_s2_nz",      2, 30.0, 60.0, 45.0, 0.5,  60.0, 1.0, 0.2),
        ("s0_gt_s2_s2=0",    2, 30.0,  0.0, 30.0, 0.4,  15.0, 0.5, 0.3),
        ("s0_gt_s2_s2=30",   1, 30.0, 30.0, 60.0, 0.2,  45.0, 0.25, 0.1),
        ("s0_nan_s2_30",     2, 30.0, 30.0, 45.0, 0.5,  float("nan"), 0.5, 0.2),
        ("s0_30_s2_nan",     2, 30.0, float("nan"), 45.0, 0.5, 30.0, 0.5, 0.2),
        ("s0_0_f14_nan",     2, 30.0, 60.0, 30.0, float("nan"), 0.0, 0.5, 0.2),
        ("s0_30_x1f4_nan",   2, 30.0, 60.0, 30.0, 0.5,  30.0, float("nan"), 0.2),
        ("exact_lim_0999",   1, 60.0, 60.0, 60.0, 0.0,  60.0, 0.001, 0.0),
        ("below_lim_0999",   1, 60.0, 60.0, 60.0, 0.0,  60.0, 0.002, 0.0),
        ("above_lim_0999",   1, 60.0, 60.0, 60.0, 0.0,  60.0, 0.0005, 0.0),
        ("neg_int_x0",      -2, 30.0, 60.0, 30.0, 0.3,   0.0, 0.5, 0.2),
    ]
    for k in range(35):
        s0_v = rng.choice([0.0, -0.0, rng.uniform(1.0, 120.0)])
        s2_v = rng.choice([0.0, rng.uniform(1.0, 120.0)])
        cases.append((
            f"fuzz_{k}",
            rng.choice([1, 2, 3, 4, -1]),
            rng.uniform(5.0, 120.0),
            s2_v,
            rng.uniform(5.0, 120.0),
            rng.uniform(-0.5, 1.5),
            s0_v,
            rng.uniform(-2.0, 5.0),
            rng.uniform(-2.0, 5.0),
        ))

    for desc, i0, f4, f8, fc, f14, a0, a4, a8 in cases:
        mem = {
            obj: struct.pack("<iffff", i0, f4, f8, fc, 0.0) + struct.pack("<f", f14),
            arg: struct.pack("<fff", a0, a4, a8),
        }
        h.run_both(0x02b78c00, x_in={0: obj, 1: arg}, mem_init=mem,
                   check_ranges=[(obj, 0x18)], stubs={}, label=desc)
    print(f"  [PASS] 0x02b78c00 (eui::Calc callee #2 FP step): {len(cases)}/{len(cases)}")


# ============================================================================
# 22. 0x02b73f80: eui::Calc callee #3
# ============================================================================
def test_02b73f80(h: Harness):
    this_p = HEAP_BASE + 0x1000
    cases = [
        ("both_0",      0, 0,  0),
        ("only_1c9",    1, 0,  7),
        ("only_1ca",    0, 1, -3),
        ("both_1_pos",  1, 1, 12),
        ("both_1_neg",  1, 1, -1),
    ]
    for desc, b1c9, b1ca, sb1c8 in cases:
        mem = {
            this_p + 0x150: u32(0xDEAD1111),
            this_p + 0x1a0: u32(0xDEAD2222),
            this_p + 0x1c8: i8(sb1c8) + u8(b1c9) + u8(b1ca),
        }

        def st_44b0(ctx, addr):
            ctx.log.append(("44b0", ctx.get_lr(), ctx.get_x(0)))

        def st_4430(ctx, addr):
            ctx.log.append(("4430", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        stubs = {0x029044b0: st_44b0, 0x02904430: st_4430}
        h.run_both(0x02b73f80, x_in={0: this_p}, mem_init=mem,
                   check_ranges=[(this_p + 0x150, 4), (this_p + 0x1a0, 4)],
                   stubs=stubs, label=desc)
    print(f"  [PASS] 0x02b73f80 (eui::Calc callee #3): {len(cases)}/{len(cases)}")


# ============================================================================
# 23. 0x02b73ff0: eui::Calc callee #8 (1i leaf no-op)
# ============================================================================
def test_02b73ff0(h: Harness):
    h.run_both(0x02b73ff0, x_in={0: HEAP_BASE + 0x1000, 1: 0x1234},
               check_x0=True, stubs={}, label="noop")
    print("  [PASS] 0x02b73ff0 (eui::Calc callee #8 no-op): 1/1")


# ============================================================================
# 24. 0x02da4cd0: eui::Calc callee #4 recursive tree walk
# ============================================================================
def test_02da4cd0(h: Harness):
    root_p  = HEAP_BASE + 0x1000
    arg1_p  = HEAP_BASE + 0x1800
    slot2_p = HEAP_BASE + 0x1900
    init_p  = HEAP_BASE + 0x1a00
    vtbl_p  = HEAP_BASE + 0x2000
    fn_70   = STUB_BASE + 0x0840

    def st_lock(ctx, addr):
        ctx.log.append(("lock", ctx.get_lr(), ctx.get_x(0)))

    def st_unlock(ctx, addr):
        ctx.log.append(("unlock", ctx.get_lr(), ctx.get_x(0)))

    def st_6790(ctx, addr):
        ctx.log.append(("6790", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

    def st_v70(ctx, addr):
        ctx.log.append(("v70", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))

    stubs = {
        0x029a3520: st_lock,
        0x029a35d0: st_unlock,
        0x02da6790: st_6790,
        fn_70: st_v70,
        0x02da4cd0: lambda ctx, a: None,
    }

    # Case 1 & 2: empty list, flag50=0 and flag50=3
    for fl50 in (0, 3):
        head = root_p + 0x60
        mem = {
            root_p: u64(vtbl_p),
            root_p + 0x50: u8(fl50),
            root_p + 0x60: u64(head),
            slot2_p: u64(init_p),
            vtbl_p + 0x70: u64(fn_70),
        }
        h.run_both(0x02da4cd0, x_in={0: root_p, 1: arg1_p, 2: slot2_p}, mem_init=mem,
                   check_ranges=[(slot2_p, 8)], stubs=stubs,
                   label=f"empty_fl50={fl50}", recursive_stub=True)

    # Case 3 & 4: 2 children + 1 grandchild (reverse walk via [head+0] / [node+0]), pos & neg off
    for desc, off_val in [("tree_pos_off", 0x20), ("tree_neg_off", -0x10)]:
        c0 = HEAP_BASE + 0x3100
        c1 = HEAP_BASE + 0x3300
        gc = HEAP_BASE + 0x3500
        head = root_p + 0x60
        n0 = c0 + off_val
        n1 = c1 + off_val
        gn = gc + off_val
        mem = {
            root_p: u64(vtbl_p),
            root_p + 0x50: u8(1),
            root_p + 0x60: u64(n0),
            root_p + 0x74: i32(off_val),
            slot2_p: u64(init_p),
            vtbl_p + 0x70: u64(fn_70),
            # c0: flag50=0, has grandchild gc
            c0: u64(vtbl_p),
            c0 + 0x50: u8(0),
            c0 + 0x60: u64(gn),
            c0 + 0x74: i32(off_val),
            n0: u64(n1),
            # gc: flag50=2, no children
            gc: u64(vtbl_p),
            gc + 0x50: u8(2),
            gc + 0x60: u64(gc + 0x60),
            gn: u64(c0 + 0x60),
            # c1: flag50=1, no children
            c1: u64(vtbl_p),
            c1 + 0x50: u8(1),
            c1 + 0x60: u64(c1 + 0x60),
            n1: u64(head),
        }
        h.run_both(0x02da4cd0, x_in={0: root_p, 1: arg1_p, 2: slot2_p}, mem_init=mem,
                   check_ranges=[(slot2_p, 8)], stubs=stubs,
                   label=desc, recursive_stub=True)
    print("  [PASS] 0x02da4cd0 (eui::Calc callee #4 recursive tree): 4/4")


# ============================================================================
# 25. 0x02da6790: eui::Calc callee #4 list append helper
# ============================================================================
def test_02da6790(h: Harness):
    lst_p = HEAP_BASE + 0x1000
    itm_p = HEAP_BASE + 0x2000
    for desc, off_val, cnt_in in [("pos_off", 0x18, 0), ("neg_off", -0x10, 41)]:
        mem = {
            lst_p + 0x28: u32(cnt_in),
            lst_p + 0x2c: i32(off_val),
        }

        def st_7c40(ctx, addr):
            ctx.log.append(("7c40", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        h.run_both(0x02da6790, x_in={0: lst_p, 1: itm_p}, mem_init=mem,
                   check_ranges=[(lst_p + 0x28, 4)], stubs={0x02967c40: st_7c40}, label=desc)
    print("  [PASS] 0x02da6790 (eui::Calc callee #4 append): 2/2")


# ============================================================================
# 26 & 27. 0x02da6600 & 0x02da66e0: eui::Calc callee #5 refcount + flush
# ============================================================================
def test_02da6600_and_02da66e0(h: Harness):
    root_p  = HEAP_BASE + 0x1000
    eui_mgr = HEAP_BASE + 0x1800
    x19_sub = HEAP_BASE + 0x1c00
    got_c80 = h.rd_clean64(0x042d0c80)

    def st_66e0(ctx, addr):
        ctx.log.append(("66e0", ctx.get_lr(), ctx.get_x(0)))

    def st_7430(ctx, addr):
        ctx.log.append(("7430", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

    def st_75a0(ctx, addr):
        ctx.log.append(("75a0_tail", ctx.get_lr(), ctx.get_x(0)))

    # 26. 0x02da6600
    # Case 1: both lists empty
    mem_empty = {
        got_c80: u64(eui_mgr),
        eui_mgr + 0x420: u64(x19_sub),
        root_p + 0x20: u64(root_p + 0x18),
        root_p + 0x38: u64(root_p + 0x30),
    }
    stubs_6600 = {0x02da66e0: st_66e0, 0x02da7430: st_7430, 0x02da75a0: st_75a0}
    h.run_both(0x02da6600, x_in={0: root_p}, mem_init=mem_empty,
               stubs=stubs_6600, label="empty_lists")

    # Case 2 & 3: 2 ref items + 2 child nodes with positive and negative offsets
    for desc, off30, off18 in [("pos_offs", 0x20, 0x10), ("neg_offs", -0x10, -0x8)]:
        r0 = HEAP_BASE + 0x2100
        r1 = HEAP_BASE + 0x2200
        rc0 = HEAP_BASE + 0x2400
        rc1 = HEAP_BASE + 0x2420
        ch0 = HEAP_BASE + 0x2600
        ch1 = HEAP_BASE + 0x2700
        mem = {
            got_c80: u64(eui_mgr),
            eui_mgr + 0x420: u64(x19_sub),
            # list30 (refcounts)
            root_p + 0x38: u64(r0 + off30),
            root_p + 0x44: i32(off30),
            r0 + 0x10: u64(rc0),
            r0 + off30 + 8: u64(r1 + off30),
            r1 + 0x10: u64(rc1),
            r1 + off30 + 8: u64(root_p + 0x30),
            rc0 + 8: u32(5),
            rc1 + 8: u32(0xFFFFFFFF),
            # list18 (children)
            root_p + 0x20: u64(ch0 + off18),
            root_p + 0x2c: i32(off18),
            ch0 + off18 + 8: u64(ch1 + off18),
            ch1 + off18 + 8: u64(root_p + 0x18),
        }
        h.run_both(0x02da6600, x_in={0: root_p}, mem_init=mem,
                   check_ranges=[(rc0 + 8, 4), (rc1 + 8, 4)],
                   stubs=stubs_6600, label=desc)
    print("  [PASS] 0x02da6600 (eui::Calc callee #5 refcount + flush): 3/3")

    # 27. 0x02da66e0 (recursive refcount walk)
    stubs_66e0 = {0x02da66e0: lambda ctx, a: None}
    h.run_both(0x02da66e0, x_in={0: root_p},
               mem_init={root_p + 0x20: u64(root_p + 0x18), root_p + 0x38: u64(root_p + 0x30)},
               stubs=stubs_66e0, label="empty", recursive_stub=True)

    # 2-level tree: root -> [ch0 (with rc2 + gc with rc3), ch1 (no refs)]
    r0 = HEAP_BASE + 0x3100
    r1 = HEAP_BASE + 0x3200
    r2 = HEAP_BASE + 0x3300
    rc0 = HEAP_BASE + 0x3500
    rc1 = HEAP_BASE + 0x3520
    rc2 = HEAP_BASE + 0x3540
    ch0 = HEAP_BASE + 0x3600
    ch1 = HEAP_BASE + 0x3700
    gc  = HEAP_BASE + 0x3800
    off30, off18 = 0x18, 0x08
    mem_tree = {
        root_p + 0x38: u64(r0 + off30),
        root_p + 0x44: i32(off30),
        r0 + 0x10: u64(rc0),
        r0 + off30 + 8: u64(root_p + 0x30),
        root_p + 0x20: u64(ch0 + off18),
        root_p + 0x2c: i32(off18),
        # ch0: 1 ref (r1->rc1) + 1 child (gc)
        ch0 + 0x38: u64(r1 + off30),
        ch0 + 0x44: i32(off30),
        r1 + 0x10: u64(rc1),
        r1 + off30 + 8: u64(ch0 + 0x30),
        ch0 + 0x20: u64(gc + off18),
        ch0 + 0x2c: i32(off18),
        ch0 + off18 + 8: u64(ch1 + off18),
        # gc: 1 ref (r2->rc2) + 0 children
        gc + 0x38: u64(r2 + off30),
        gc + 0x44: i32(off30),
        r2 + 0x10: u64(rc2),
        r2 + off30 + 8: u64(gc + 0x30),
        gc + 0x20: u64(gc + 0x18),
        gc + off18 + 8: u64(ch0 + 0x18),
        # ch1: 0 refs + 0 children
        ch1 + 0x38: u64(ch1 + 0x30),
        ch1 + 0x20: u64(ch1 + 0x18),
        ch1 + off18 + 8: u64(root_p + 0x18),
        rc0 + 8: u32(10),
        rc1 + 8: u32(20),
        rc2 + 8: u32(30),
    }
    h.run_both(0x02da66e0, x_in={0: root_p}, mem_init=mem_tree,
               check_ranges=[(rc0 + 8, 4), (rc1 + 8, 4), (rc2 + 8, 4)],
               stubs=stubs_66e0, label="nested_tree", recursive_stub=True)
    print("  [PASS] 0x02da66e0 (eui::Calc callee #5 recursive refwalk): 2/2")


# ============================================================================
# 28. 0x02a27dd0: agl::lyr::RenderDisplay::clear helper
# ============================================================================
def test_02a27dd0(h: Harness):
    this_p = HEAP_BASE + 0x1000
    ctx_p  = HEAP_BASE + 0x2000
    cb_p   = HEAP_BASE + 0x3000
    vtbl_p = HEAP_BASE + 0x3400
    fn_cb  = STUB_BASE + 0x0860

    cases = [
        ("cb=0, p70=0",        0,    0, 0,           0xFF, 0x3F800000),
        ("cb=0, p70!=0",       0,    0, HEAP_BASE+1, 0xFF, 0x3F000000),
        ("cb!=0, fl38=0",      cb_p, 0, HEAP_BASE+1, 0x07, 0x00000000),
        ("cb!=0, fl38=1",      cb_p, 1, 0,           0x0F, 0xBF800000),
        ("cb!=0, fl38=3,p70",  cb_p, 3, HEAP_BASE+9, 0x03, 0x40400000),
    ]
    for desc, cb_ptr, fl38, p70, f738, s0_bits in cases:
        mem = {
            this_p + 0x08: u8(0x05),
            this_p + 0x70: u64(p70),
            this_p + 0x738: u32(f738),
            this_p + 0x74c: u32(s0_bits),
            this_p + 0x750: u32(0x12345),
            this_p + 0xc58: u64(cb_ptr),
            cb_p + 0x38: u8(fl38),
            cb_p + 0x3c: u64(vtbl_p),
            vtbl_p: u64(fn_cb),
        }

        def st_b790(ctx, addr):
            ctx.wr(ctx.get_x(0), u32(0xDEADBEEF))
            ctx.log.append(("b790", ctx.get_lr(), tuple(ctx.get_x(i) for i in range(4))))

        def st_cb(ctx, addr):
            ctx.log.append(("cb", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1),
                            ctx.rd(ctx.get_x(1), 4)))

        def st_6140(ctx, addr):
            ctx.log.append(("6140", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

        def st_0c00(ctx, addr):
            ctx.log.append(("0c00", ctx.get_lr(), tuple(ctx.get_x(i) for i in range(8)),
                            ctx.get_s_bits(0)))

        stubs = {
            0x02a2b790: st_b790,
            fn_cb: st_cb,
            0x029a6140: st_6140,
            0x029d0c00: st_0c00,
        }
        h.run_both(0x02a27dd0, x_in={0: this_p, 1: ctx_p}, mem_init=mem, stubs=stubs, label=desc)
    print(f"  [PASS] 0x02a27dd0 (agl::lyr::RenderDisplay::clear): {len(cases)}/{len(cases)}")


# ============================================================================
# 29. 0x02a2b790: agl::lyr::RenderDisplay draw-info init
# ============================================================================
def test_02a2b790(h: Harness):
    dst = HEAP_BASE + 0x1000
    for idx, (x1, x2, x3) in enumerate([
        (0x6500100, 0x00, 0x6600200),
        (0x6500200, 0xAB, 0x6600400),
        (0x0,       0x1FF, 0x0),
    ]):
        h.run_both(0x02a2b790, x_in={0: dst, 1: x1, 2: x2, 3: x3},
                   mem_init={dst: b"\xCC" * 0x60},
                   check_ranges=[(dst, 0x60)], stubs={}, label=f"case_{idx}")
    print("  [PASS] 0x02a2b790 (agl::lyr::RenderDisplay draw-info init): 3/3")


# ============================================================================
# 30. 0x0292f4c0: nn::ui2d::Pane ext-userdata updater
# ============================================================================
def test_0292f4c0(h: Harness):
    pane = HEAP_BASE + 0x1000
    src  = HEAP_BASE + 0x2000
    buf_new = HEAP_BASE + 0x3000
    buf_old = HEAP_BASE + 0x4000

    # Helper to build a valid usd1 block at base with count entries and optional 0x15 lookup table
    def make_usd1(base, tag_magic=0x15, keys=(1, 16, 20), lookup_init=None):
        # Layout:
        #   +0x10: w16 = 0x10 (offset from +0xc -> +0x1c)
        #   +0x16: byte 3
        #   +0x1c (= +0xc + 0x10): +0x1e u16 count = len(keys), +0x20 u32 rel_to_x11 = 0x40
        #   entries array at +0x10 + w16 = +0x20: Wait! Look at 0x0292f614:
        #     x9 = x8 + 0xc, x13 = x8 + 0x10, x11_base = x9 + w16 = x8 + 0xc + w16
        #     [x11_base + 2] = cnt, [x11_base + 4] = w11_rel (so x11 = x9 + w16 + w11_rel)
        #     index table for i=0..cnt-1 at [x13 + w16 + i*4] = [x8 + 0x10 + w16 + i*4] = [x11_base + 4 + i*4]!
        #   Notice i=0 reads [x11_base + 4] which IS w11_rel! That's intentional in nn::ui2d usd1 format!
        w16 = 0x10
        x11_rel = 0x40
        m = {
            base + 0x10: u32(w16),
            base + 0x16: u8(3),
            base + 0x0c + w16 + 2: u16(len(keys)),
            base + 0x0c + w16 + 4: u32(x11_rel),
        }
        # First entry offset = x11_rel (at +0x0c+w16+4), subsequent entries at +0x0c+w16+4+4*i
        # Wait: let's place item i's key word at x9 + w16 + rel_i.
        # For i=0, rel_0 = x11_rel -> x9 + w16 + x11_rel IS x11, whose first word is tag_magic (e.g. 0x15)!
        # For i>=1, rel_i = 0x80 + 4*i
        for i, k in enumerate(keys):
            if i == 0:
                m[base + 0x0c + w16 + x11_rel] = u32(tag_magic)
            else:
                rel_i = 0x80 + 4 * i
                m[base + 0x10 + w16 + 4 * i] = u32(rel_i)
                m[base + 0x0c + w16 + rel_i] = u32(k)
        if lookup_init is not None:
            for slot, val in lookup_init.items():
                m[base + 0x0c + w16 + x11_rel + 4 + slot] = struct.pack("<b", val)
        return m

    # Case 1: x21 == 0 (fresh allocation + memcpy + usd1 scan)
    mem1 = {
        pane + 0x5c: u8(0x01),
        pane + 0x60: u32(0),
        pane + 0xa8: u64(0),
        src: bytes(range(32)),
    }
    def st_alloc(ctx, addr):
        ctx.log.append(("alloc", ctx.get_lr(), ctx.get_x(0)))
        ctx.set_x(0, buf_new)
    def st_memcpy(ctx, addr):
        dst, s, n = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
        ctx.log.append(("memcpy", ctx.get_lr(), dst, s, n))
        if n:
            ctx.wr(dst, ctx.rd(s, n))
    h.run_both(0x0292f4c0, x_in={0: pane, 1: 5, 2: src, 3: 0x20, 4: 0},
               mem_init=mem1, check_ranges=[(pane, 0xb0), (buf_new, 0x40)],
               stubs={0x02919600: st_alloc, 0x0320e430: st_memcpy}, label="x21_null_alloc")

    # Case 2: x21 != 0, fl & 0x40 set, [pane+0x60]!=0, tag==0x15, lookup >= 0 -> early return!
    for idx_val, slot in [(5, 5), (0x12, 0x12 - 9)]:
        mem2 = {
            pane + 0x5c: u8(0x40),
            pane + 0x60: u32(1),
            pane + 0xa8: u64(buf_old),
        }
        mem2.update(make_usd1(buf_old, tag_magic=0x15, keys=(0x15, 3, 18), lookup_init={slot: 2}))
        h.run_both(0x0292f4c0, x_in={0: pane, 1: idx_val, 2: src, 3: 0x10, 4: 1},
                   mem_init=mem2, check_ranges=[(pane, 0xb0), (buf_old, 0xc0)],
                   stubs={}, label=f"early_ret_w1_{idx_val}")

    # Case 3: x21 != 0, fl & 0x40 set, [pane+0x60]!=0, tag==0x15, lookup < 0 -> calls 0x0292f810 + free + scan!
    mem3 = {
        pane + 0x5c: u8(0x40),
        pane + 0x60: u32(0x10),
        pane + 0xa8: u64(buf_old),
    }
    mem3.update(make_usd1(buf_old, tag_magic=0x15, keys=(0x15, 2, 17), lookup_init={17 - 9: -1}))
    mem3.update(make_usd1(buf_new, tag_magic=0x15, keys=(0x15, 4, 19), lookup_init={}))
    def st_f810(ctx, addr):
        ctx.log.append(("f810", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))
        ctx.wr(pane + 0xa8, u64(buf_new))
    def st_free(ctx, addr):
        ctx.log.append(("free", ctx.get_lr(), ctx.get_x(0)))
    h.run_both(0x0292f4c0, x_in={0: pane, 1: 17, 2: src, 3: 0x24, 4: 3},
               mem_init=mem3, check_ranges=[(pane, 0xb0), (buf_new, 0xc0)],
               stubs={0x0292f810: st_f810, 0x02919620: st_free}, label="f810_free_and_scan")

    # Case 4: x21 != 0, fl & 0x44 == 0 (x21 cleared -> no free!), [pane+0x60]==0 -> calls 0x0292f6a0!
    mem4 = {
        pane + 0x5c: u8(0x01),
        pane + 0x60: u32(0),
        pane + 0xa8: u64(buf_old),
    }
    mem4.update(make_usd1(buf_new, tag_magic=0x10, keys=(0x10, 7, 25), lookup_init={}))
    def st_f6a0(ctx, addr):
        ctx.log.append(("f6a0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
        ctx.wr(pane + 0xa8, u64(buf_new))
    h.run_both(0x0292f4c0, x_in={0: pane, 1: 1, 2: src, 3: 0x18, 4: 0},
               mem_init=mem4, check_ranges=[(pane, 0xb0), (buf_new, 0xc0)],
               stubs={0x0292f6a0: st_f6a0, 0x02919620: st_free}, label="f6a0_nofree_non15")

    # Case 5: x21 != 0, fl == 0x04 (bit 2 set, bit 6 clear -> x21 kept -> frees!), [pane+0x60]==0 -> 0x0292f6a0 + free!
    mem5 = {
        pane + 0x5c: u8(0x04),
        pane + 0x60: u32(0),
        pane + 0xa8: u64(buf_old),
    }
    mem5.update(make_usd1(buf_new, tag_magic=0x15, keys=(0x15, 0, 15, 16), lookup_init={}))
    h.run_both(0x0292f4c0, x_in={0: pane, 1: 15, 2: src, 3: 0x18, 4: 1},
               mem_init=mem5, check_ranges=[(pane, 0xb0), (buf_new, 0xc0)],
               stubs={0x0292f6a0: st_f6a0, 0x02919620: st_free}, label="f6a0_with_free")

    print("  [PASS] 0x0292f4c0 (nn::ui2d::Pane ext-userdata updater): 6/6")


# ============================================================================
# 31. 0x0293b810: nn::ui2d::TextBox::Calculate tail
# ============================================================================
def test_0293b810(h: Harness):
    tb  = HEAP_BASE + 0x1000
    di  = HEAP_BASE + 0x2000
    fnt = HEAP_BASE + 0x3000

    # Matrix with negative zero / varied values to verify exact bit-level fneg & fadd/fmul order
    mtx_vals = [
        1.5, -2.25, 0.25, 10.5,
        -0.5, 0.0, 1.0, -3.75,
        0.125, -0.0, 2.0, 7.125,
    ]
    mtx_bytes = b"".join(struct.pack("<f", v) for v in mtx_vals)

    cases = [
        # (desc, f62, p138, b116, h114, ed20_ret)
        ("std_ha0_va0_noshad",   0x00, 0,        0x00, 0x0000, 0),
        ("std_ha2_va2_shad",     0x00, 0,        0x0A, 0x0808, 0),
        ("std_ha1_va1_bit12",    0x00, 0,        0x05, 0x1008, 0),
        ("std_p138_nonnull",     0x00, HEAP_BASE + 0x4000, 0x0A, 0x1808, 0),
        ("part_ed20_0",          0x02, 0,        0x00, 0x0800, 0),
        ("part_ed20_1_shad",     0x02, 0,        0x08, 0x1808, 1),
    ]

    for desc, f62, p138, b116, h114, ed20_ret in cases:
        mem = {
            tb + 0x50: struct.pack("<ff", 120.25, 44.75),
            tb + 0x62: u8(f62),
            tb + 0x70: mtx_bytes,
            tb + 0xf8: struct.pack("<f", 0.75),
            tb + 0x114: u16(h114),
            tb + 0x116: u8(b116),
            tb + 0x11c: u64(0x1122334455667788),
            tb + 0x124: u64(0x99AABBCCDDEEFF00),
            tb + 0x12c: u32(0x3f000000),
            tb + 0x130: u32(0xbf800000),
            tb + 0x134: struct.pack("<f", 2.5),
            tb + 0x138: u64(p138),
            tb + 0x148: u64(fnt),
        }

        def st_e990(ctx, addr):
            ctx.log.append(("e990", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_s(0, -13.125)
            ctx.set_s(1, 7.625)

        def st_f010(ctx, addr):
            ctx.log.append(("f010", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
            ctx.wr(ctx.get_x(0), mtx_bytes)

        def st_b610(ctx, addr):
            p_st = ctx.get_x(1)
            # Dump local struct [p_st .. p_st+0x74], mat0 [sp+0x90..+0xc0], mat1 [sp+0x60..+0x90], shadow [sp+0x40..+0x5c]
            sp = ctx.get_sp()
            ctx.log.append((
                "b610", ctx.get_lr(), ctx.get_x(0), p_st,
                ctx.rd(p_st, 0x74),
                ctx.rd(sp + 0x60, 0x60),
                ctx.rd(sp + 0x40, 0x1c),
            ))
            # Mutate [p_st + 0x48] (= [sp + 0x110]) to test whether ed20 restores 0xff
            ctx.wr(p_st + 0x48, u8(0x42))

        def st_0350(ctx, addr):
            ctx.log.append(("0350", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
            ctx.wr(ctx.get_x(1), b"\x5A" * 0x30)

        def st_ed20(ctx, addr):
            ctx.log.append(("ed20", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, ed20_ret)

        def st_28d0(ctx, addr):
            ctx.log.append((
                "28d0", ctx.get_lr(),
                ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4),
                ctx.rd(ctx.get_x(2), 0x74),
            ))

        stubs = {
            0x0292e990: st_e990,
            0x0293f010: st_f010,
            0x0293b610: st_b610,
            0x02930350: st_0350,
            0x0292ed20: st_ed20,
            0x029028d0: st_28d0,
        }
        h.run_both(0x0293b810, x_in={0: tb, 1: di}, mem_init=mem, stubs=stubs, label=desc)
    print(f"  [PASS] 0x0293b810 (nn::ui2d::TextBox::Calculate tail): {len(cases)}/{len(cases)}")


# ============================================================================
# 32 & 33. 0x0290b720 & 0x0290b690: CalcStringRectImpl wrappers
# ============================================================================
def test_0290b720_and_0290b690(h: Harness):
    tw = HEAP_BASE + 0x1000
    s_ptr = HEAP_BASE + 0x2000

    for pc, name in [(0x0290b720, "flags"), (0x0290b690, "default")]:
        mem = {tw: bytes([(i * 13 + 7) & 0xFF for i in range(0x68)])}

        def st_b7b0(ctx, addr):
            buf = ctx.get_x(0)
            ctx.log.append((
                "b7b0", ctx.get_lr(),
                buf, ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4), ctx.get_x(5),
                ctx.rd(buf, 0x68),
            ))
            ctx.wr(buf + 0x14, u32(0x11223344) + u32(0x55667788))
            ctx.set_s_bits(0, 0x42C80000)

        def st_2200(ctx, addr):
            ctx.log.append(("2200", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_s_bits(0, 0xDEADBEEF)  # clobber v0 to prove wrapper restores saved v0!

        h.run_both(
            pc,
            x_in={0: tw, 1: s_ptr, 2: 12, 3: 0x10, 4: 0xAAAA, 5: 0xBBBB},
            mem_init=mem,
            check_ranges=[(tw, 0x68)],
            check_v0=True,
            stubs={0x0290b7b0: st_b7b0, 0x02902200: st_2200},
            label=name,
        )
    print("  [PASS] 0x0290b720 & 0x0290b690 (CalcStringRectImpl wrappers): 2/2")


# ============================================================================
# 34-40. eui::Job & eui::JobMgr dispatchers
# ============================================================================
def test_eui_jobmgr_pack(h: Harness):
    job = HEAP_BASE + 0x1000
    n0  = HEAP_BASE + 0x2000
    n1  = HEAP_BASE + 0x2100
    n2  = HEAP_BASE + 0x2200
    n3  = HEAP_BASE + 0x2300
    r0  = HEAP_BASE + 0x2800
    r1  = HEAP_BASE + 0x2820
    r2  = HEAP_BASE + 0x2840
    r3  = HEAP_BASE + 0x2860

    def build_job_lists(off30=0x18, off48=0x20, off60=0x00,
                        r0_vals=(1, 0, 5), r1_vals=(0, 2, 1), r2_vals=(0, 3, 2), r3_vals=(0, 0, 1),
                        lim3=1):
        m = {
            # List 30: [n0]
            job + 0x38: u64(n0 + off30),
            job + 0x44: i32(off30),
            n0 + 0x10: u64(r0),
            n0 + off30 + 8: u64(job + 0x30),
            # List 48: [n1, n2]
            job + 0x50: u64(n1 + off48),
            job + 0x5c: i32(off48),
            n1 + 0x10: u64(r1),
            n1 + off48 + 8: u64(n2 + off48),
            n2 + 0x10: u64(r2),
            n2 + off48 + 8: u64(job + 0x48),
            # List 60: [n3]
            job + 0x68: u64(n3 + off60),
            job + 0x74: i32(off60),
            n3 + 0x10: u64(r3),
            n3 + 0x18: u8(lim3),
            n3 + off60 + 8: u64(job + 0x60),
            # Refcount structs
            r0: struct.pack("<III", *r0_vals),
            r1: struct.pack("<III", *r1_vals),
            r2: struct.pack("<III", *r2_vals),
            r3: struct.pack("<III", *r3_vals),
        }
        return m

    # 34. 0x02da6870: eui::Job::beginRun
    h.run_both(0x02da6870, x_in={0: job},
               mem_init={job + 0x38: u64(job + 0x30), job + 0x50: u64(job + 0x48), job + 0x68: u64(job + 0x60)},
               stubs={}, label="empty")
    h.run_both(0x02da6870, x_in={0: job},
               mem_init=build_job_lists(),
               check_ranges=[(r0, 12), (r1, 12), (r2, 12), (r3, 12)],
               stubs={}, label="populated")
    print("  [PASS] 0x02da6870 (eui::Job::beginRun): 2/2")

    # 35. 0x02da6970: eui::Job::run
    vtbl   = HEAP_BASE + 0x3000
    fn_exe = STUB_BASE + 0x0900
    got_c80 = h.rd_clean64(0x042d0c80)
    eui_mgr = HEAP_BASE + 0x3200
    jmgr    = HEAP_BASE + 0x3400
    # Case A: count == 0
    def st_exe(ctx, addr):
        ctx.log.append(("exe", ctx.get_lr(), ctx.get_x(0)))
    h.run_both(0x02da6970, x_in={0: job},
               mem_init={job: u64(vtbl), vtbl + 0x10: u64(fn_exe), job + 0x28: u32(0)},
               stubs={fn_exe: st_exe}, label="no_children")
    # Case B: count == 2 (pop returns non-null, then null)
    pop_seq = [HEAP_BASE + 0x4020, 0]
    pop_idx = [0]
    def st_pop(ctx, addr):
        i = pop_idx[0]
        pop_idx[0] += 1
        rem = 1 if i == 0 else 0
        ctx.wr(job + 0x28, u32(rem))
        ctx.log.append(("pop", ctx.get_lr(), ctx.get_x(0)))
        ctx.set_x(0, pop_seq[i])
    def st_push(ctx, addr):
        ctx.log.append(("push", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
    def st_wake(ctx, addr):
        ctx.log.append(("wake", ctx.get_lr(), ctx.get_x(0)))
    # Reset pop_idx between UC and C by wrapping st_pop? Wait: run_both runs UC then C, so stateful stub needs reset!
    # Instead derive from current [job+0x28] in memory!
    def st_pop_stateless(ctx, addr):
        cur = struct.unpack("<I", ctx.rd(job + 0x28, 4))[0]
        ctx.wr(job + 0x28, u32(cur - 1))
        ctx.log.append(("pop", ctx.get_lr(), ctx.get_x(0), cur))
        ctx.set_x(0, (HEAP_BASE + 0x4020) if cur == 2 else 0)
    h.run_both(0x02da6970, x_in={0: job},
               mem_init={
                   job: u64(vtbl), vtbl + 0x10: u64(fn_exe),
                   job + 0x28: u32(2), job + 0x2c: i32(0x10),
                   got_c80: u64(eui_mgr), eui_mgr + 0x420: u64(jmgr),
               },
               stubs={fn_exe: st_exe, 0x02967ce0: st_pop_stateless, 0x02da7430: st_push, 0x02da75a0: st_wake},
               label="two_children_nonnull_and_null")
    print("  [PASS] 0x02da6970 (eui::Job::run): 2/2")

    # 36. 0x02da6a10: eui::Job::endRun
    h.run_both(0x02da6a10, x_in={0: job},
               mem_init={job + 0x38: u64(job + 0x30), job + 0x50: u64(job + 0x48), job + 0x68: u64(job + 0x60)},
               check_x0=True, stubs={}, label="empty")
    h.run_both(0x02da6a10, x_in={0: job},
               mem_init=build_job_lists(r0_vals=(2, 0, 0), r1_vals=(0, 3, 0), r2_vals=(0, 2, 0), r3_vals=(0, 4, 0)),
               check_ranges=[(r0, 12), (r1, 12), (r2, 12), (r3, 12)],
               check_x0=True, stubs={}, label="none_zero")
    h.run_both(0x02da6a10, x_in={0: job},
               mem_init=build_job_lists(r0_vals=(1, 0, 0), r1_vals=(0, 3, 0), r2_vals=(0, 2, 0), r3_vals=(0, 4, 0)),
               check_ranges=[(r0, 12), (r1, 12), (r2, 12), (r3, 12)],
               check_x0=True, stubs={}, label="list30_hits_zero")
    h.run_both(0x02da6a10, x_in={0: job},
               mem_init=build_job_lists(r0_vals=(2, 0, 0), r1_vals=(0, 2, 0), r2_vals=(0, 1, 0), r3_vals=(0, 4, 0)),
               check_ranges=[(r0, 12), (r1, 12), (r2, 12), (r3, 12)],
               check_x0=True, stubs={}, label="list48_hits_zero")
    h.run_both(0x02da6a10, x_in={0: job},
               mem_init=build_job_lists(r0_vals=(2, 0, 0), r1_vals=(0, 2, 0), r2_vals=(0, 2, 0), r3_vals=(0, 1, 0)),
               check_ranges=[(r0, 12), (r1, 12), (r2, 12), (r3, 12)],
               check_x0=True, stubs={}, label="list60_hits_zero")
    print("  [PASS] 0x02da6a10 (eui::Job::endRun): 5/5")

    # 37. 0x02da6b50: eui::Job::isReady
    ready_cases = [
        ("all_ready",      (0, 0, 0), (0, 0, 0), (0, 0, 0), (0, 0, 1), 1),
        ("list30_blocked", (0, 1, 0), (0, 0, 0), (0, 0, 0), (0, 0, 0), 1),
        ("list48_blocked", (0, 0, 0), (0, 0, 0), (1, 0, 0), (0, 0, 0), 1),
        ("list60_hi_blk",  (0, 0, 0), (0, 0, 0), (0, 0, 0), (0, 0, 2), 1),
        ("list60_w0_blk",  (0, 0, 0), (0, 0, 0), (0, 0, 0), (1, 0, 1), 1),
    ]
    for desc, rv0, rv1, rv2, rv3, lim3 in ready_cases:
        h.run_both(0x02da6b50, x_in={0: job},
                   mem_init=build_job_lists(r0_vals=rv0, r1_vals=rv1, r2_vals=rv2, r3_vals=rv3, lim3=lim3),
                   check_x0=True, stubs={}, label=desc)
    print(f"  [PASS] 0x02da6b50 (eui::Job::isReady): {len(ready_cases)}/{len(ready_cases)}")

    # 38. 0x02da7430: thunk -> 0x02da7440
    h.run_both(0x02da7430, x_in={0: jmgr, 1: job},
               stubs={0x02da7440: lambda ctx, a: ctx.log.append(("7440", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))},
               label="thunk")
    print("  [PASS] 0x02da7430 (eui::JobMgr::pushJob thunk): 1/1")

    # 39. 0x02da7440: eui::JobMgr::pushJob impl
    got_tls  = h.rd_clean64(0x042d2198)
    got_freq = h.rd_clean64(0x042d1150)
    def st_tls_nz(ctx, addr):
        ctx.log.append(("tls", ctx.get_lr(), ctx.get_x(0)))
        ctx.set_x(0, 3)  # core_id = 3 - 1 = 2
    def st_tls_z(ctx, addr):
        ctx.log.append(("tls", ctx.get_lr(), ctx.get_x(0)))
        ctx.set_x(0, 0)
    def st_core(ctx, addr):
        ctx.log.append(("core", ctx.get_lr()))
        ctx.set_x(0, 1)  # core_id = 1
    # Fast uncontended push (TLS non-zero & TLS zero fallback)
    for desc, tls_fn, qstate0 in [
        ("tls_nz_uncontended", st_tls_nz, 0x005f030a),
        ("tls_z_wrap_slot",    st_tls_z,  0xfffFfe05),
    ]:
        mem_q = {
            got_tls: u32(7),
            got_freq: u64(19_200_000),
            jmgr + 0x850: u32(qstate0),
        }
        slot = ((qstate0 & 0xFF) + ((qstate0 >> 8) & 0xFF)) & 0xFF
        h.run_both(0x02da7440, x_in={0: jmgr, 1: job},
                   mem_init=mem_q,
                   check_ranges=[(jmgr + 0x850, 4), (jmgr + 0x50 + slot * 8, 8)],
                   stubs={0x0320e5c0: tls_fn, 0x0320e5e0: st_core},
                   label=desc)
    # Contended same-core push -> triggers guard init + sleep -> unlocks on sleep stub!
    def st_guard_acq(ctx, addr):
        ctx.log.append(("g_acq", ctx.get_lr(), ctx.get_x(0)))
        ctx.set_x(0, 1)
    def st_guard_rel(ctx, addr):
        ctx.log.append(("g_rel", ctx.get_lr(), ctx.get_x(0)))
        ctx.wr(ctx.get_x(0), u8(1))
    def st_sleep_unlock(ctx, addr):
        ctx.log.append(("sleep", ctx.get_lr(), ctx.get_x(0)))
        # Release spinlock to 0xf so loop succeeds next iteration
        ctx.wr(jmgr + 0x850, u32(0x012f0204))
    h.run_both(0x02da7440, x_in={0: jmgr, 1: job},
               mem_init={
                   got_tls: u32(7),
                   got_freq: u64(19_200_000),
                   0x04a90e38: u8(0),
                   0x04a90e30: u64(0),
                   jmgr + 0x850: u32(0x01220204),  # owner=2 == core_id=2!
               },
               check_ranges=[(jmgr + 0x850, 4), (jmgr + 0x50 + 6 * 8, 8), (0x04a90e30, 16)],
               stubs={
                   0x0320e5c0: st_tls_nz,
                   0x0320e3e0: st_guard_acq,
                   0x0320e3f0: st_guard_rel,
                   0x029a2f90: st_sleep_unlock,
               },
               label="same_core_contention_guard_init")
    print("  [PASS] 0x02da7440 (eui::JobMgr::pushJob impl): 3/3")

    # 40. 0x02da75a0: eui::JobMgr::wakeWorkers
    w0 = HEAP_BASE + 0x5000
    w1 = HEAP_BASE + 0x5400
    w2 = HEAP_BASE + 0x5800
    def st_sig(ctx, addr):
        ctx.log.append(("sig", ctx.get_lr(), ctx.get_x(0)))
    wake_cases = [
        ("state_inactive", 1, 0x000f0100, 0x7),
        ("queue_empty",    2, 0x000f0000, 0x7),
        ("mask_0",         3, 0x000f0200, 0x0),
        ("mask_1",         2, 0x000f0200, 0x1),
        ("mask_2",         3, 0x000f0200, 0x2),
        ("mask_4",         2, 0x000f0200, 0x4),
        ("mask_5",         2, 0x000f0200, 0x5),
        ("mask_7",         3, 0x000f0200, 0x7),
    ]
    for desc, st48, q850, mask in wake_cases:
        mem_w = {
            jmgr + 0x00: u64(w0),
            jmgr + 0x08: u64(w1),
            jmgr + 0x10: u64(w2),
            jmgr + 0x48: u32(st48),
            jmgr + 0x850: u32(q850),
            jmgr + 0x854: u32(mask),
            jmgr + 0x858: u32(0xDEAD),
        }
        h.run_both(0x02da75a0, x_in={0: jmgr}, mem_init=mem_w,
                   check_ranges=[(jmgr + 0x858, 4)],
                   stubs={0x029a2810: st_sig}, label=desc)
    print(f"  [PASS] 0x02da75a0 (eui::JobMgr::wakeWorkers): {len(wake_cases)}/{len(wake_cases)}")


# ============================================================================
# Wave F2 (20 new PCs: 41..60)
# ============================================================================

def test_wave_f2_rwlock_and_eui_layout(h: Harness):
    # 41. 0x029a3520: sead::ReadWriteLock::readLock
    rw = HEAP_BASE + 0x1000
    def st_sem_wait(ctx, addr):
        ctx.log.append(("wait", ctx.get_lr(), ctx.get_x(0)))
    def st_sem_sig(ctx, addr):
        ctx.log.append(("sig", ctx.get_lr(), ctx.get_x(0)))

    rl_cases = [
        ("uncontended_first",   0, 0, 0),
        ("uncontended_nested",  2, 0, 1),
        ("contended_rgate",     0, 1, 0),
        ("contended_wgate",     0, 0, 1),
        ("contended_rgate_hi",  3, 2, 1),
    ]
    for desc, rc, rg, wg in rl_cases:
        mem = {
            rw + 0x00: u32(rc),
            rw + 0x50: u32(rg),
            rw + 0xa0: u32(wg),
        }
        h.run_both(0x029a3520, x_in={0: rw}, mem_init=mem,
                   check_ranges=[(rw, 0x08), (rw + 0x50, 4), (rw + 0xa0, 4)],
                   stubs={0x029a3860: st_sem_wait, 0x029a3870: st_sem_sig},
                   label=desc)
    print(f"  [PASS] 0x029a3520 (sead::ReadWriteLock::readLock): {len(rl_cases)}/{len(rl_cases)}")

    # 42. 0x029a35d0: sead::ReadWriteLock::readUnlock
    ru_cases = [
        ("nested_dec",           3, 1),
        ("last_uncontended",     1, 1),
        ("last_contended_w",     1, 2),
        ("last_wgate_zero",      1, 0),
    ]
    for desc, rc, wg in ru_cases:
        mem = {rw + 0x00: u32(rc), rw + 0xa0: u32(wg)}
        h.run_both(0x029a35d0, x_in={0: rw}, mem_init=mem,
                   check_ranges=[(rw, 4), (rw + 0xa0, 4)],
                   stubs={0x029a3870: st_sem_sig},
                   label=desc)
    print(f"  [PASS] 0x029a35d0 (sead::ReadWriteLock::readUnlock): {len(ru_cases)}/{len(ru_cases)}")

    # 43. 0x02da5680: eui::Screen::buildJobDag
    scr = HEAP_BASE + 0x2000
    root_job = HEAP_BASE + 0x2800
    def st_append(ctx, addr):
        ctx.log.append(("append", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
    dag_cases = [
        ("w2_bit0_1",      1, 0),
        ("w2_bit0_hi",     0x101, 1),
        ("w2_0_b21e_1",    0, 1),
        ("w2_2_b21e_0",    2, 0),
    ]
    for desc, w2, b21e in dag_cases:
        h.run_both(0x02da5680, x_in={0: scr, 1: root_job, 2: w2},
                   mem_init={scr + 0x21e: u8(b21e)},
                   stubs={0x02da6790: st_append},
                   label=desc)
    print(f"  [PASS] 0x02da5680 (eui::Screen::buildJobDag): {len(dag_cases)}/{len(dag_cases)}")

    # 44. 0x02da5780: eui::Screen::draw
    ctx_p = HEAP_BASE + 0x3000
    a0_p  = HEAP_BASE + 0x3100
    a0_p2 = HEAP_BASE + 0x3180
    a2_p  = HEAP_BASE + 0x3200
    obj0  = HEAP_BASE + 0x3400
    obj1  = HEAP_BASE + 0x3500
    obj2  = HEAP_BASE + 0x3600
    off3d = 0x20
    off2d = 0x18

    def st_3d(ctx, addr):
        ctx.log.append(("draw3d", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
    def st_2d(ctx, addr):
        ctx.log.append(("draw2d", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
        # Mutate [ctx_p] on first call to prove exact reload semantics on iterations 1+
        ctx.wr(ctx_p, u64(a0_p2))

    # Case 1: b21e == 0
    h.run_both(0x02da5780, x_in={0: scr, 1: ctx_p},
               mem_init={scr + 0x21e: u8(0), ctx_p: u64(a0_p)},
               stubs={0x02cb0900: st_3d, 0x02cf1740: st_2d}, label="disabled")
    # Case 2: id mismatch
    h.run_both(0x02da5780, x_in={0: scr, 1: ctx_p},
               mem_init={scr + 0x21e: u8(1), scr + 0x218: u32(7),
                         ctx_p: u64(a0_p), a0_p + 0x28: u32(9)},
               stubs={0x02cb0900: st_3d, 0x02cf1740: st_2d}, label="id_mismatch")
    # Case 3: 3D empty
    h.run_both(0x02da5780, x_in={0: scr, 1: ctx_p},
               mem_init={scr + 0x21e: u8(1), scr + 0x21c: u8(1), scr + 0x218: u32(5),
                         scr + 0x1d0: u64(scr + 0x1c8), scr + 0x1dc: u32(off3d),
                         ctx_p: u64(a0_p), a0_p + 0x28: u32(5)},
               stubs={0x02cb0900: st_3d, 0x02cf1740: st_2d}, label="3d_empty")
    # Case 4: 3D 2 items
    h.run_both(0x02da5780, x_in={0: scr, 1: ctx_p},
               mem_init={scr + 0x21e: u8(1), scr + 0x21c: u8(1), scr + 0x218: u32(5),
                         scr + 0x1d0: u64(obj0 + off3d), scr + 0x1dc: u32(off3d),
                         obj0 + off3d + 8: u64(obj1 + off3d),
                         obj1 + off3d + 8: u64(scr + 0x1c8),
                         ctx_p: u64(a0_p), a0_p + 0x28: u32(5)},
               stubs={0x02cb0900: st_3d, 0x02cf1740: st_2d}, label="3d_two")
    # Case 5: 2D empty
    h.run_both(0x02da5780, x_in={0: scr, 1: ctx_p},
               mem_init={scr + 0x21e: u8(1), scr + 0x21c: u8(0), scr + 0x218: u32(5),
                         scr + 0x1e8: u64(scr + 0x1e0), scr + 0x1f4: u32(off2d),
                         ctx_p: u64(a0_p), ctx_p + 8: u64(a2_p), a0_p + 0x28: u32(5)},
               stubs={0x02cb0900: st_3d, 0x02cf1740: st_2d}, label="2d_empty")
    # Case 6: 2D 3 items (verifying reload of [x1] after first call)
    h.run_both(0x02da5780, x_in={0: scr, 1: ctx_p},
               mem_init={scr + 0x21e: u8(1), scr + 0x21c: u8(0), scr + 0x218: u32(5),
                         scr + 0x1e8: u64(obj0 + off2d), scr + 0x1f4: u32(off2d),
                         obj0 + off2d + 8: u64(obj1 + off2d),
                         obj1 + off2d + 8: u64(obj2 + off2d),
                         obj2 + off2d + 8: u64(scr + 0x1e0),
                         ctx_p: u64(a0_p), ctx_p + 8: u64(a2_p), a0_p + 0x28: u32(5)},
               stubs={0x02cb0900: st_3d, 0x02cf1740: st_2d}, label="2d_three_reload")
    print("  [PASS] 0x02da5780 (eui::Screen::draw): 6/6")

    # 45. 0x02cf1740: eui::LayoutEx::draw
    lex   = HEAP_BASE + 0x4000
    dinfo = HEAP_BASE + 0x4200
    x1_p  = HEAP_BASE + 0x4500
    cmd_b = HEAP_BASE + 0x4600
    lay0  = HEAP_BASE + 0x4700
    lay1  = HEAP_BASE + 0x4780
    vt0   = HEAP_BASE + 0x4800
    vt1   = HEAP_BASE + 0x4900
    fn_l0 = STUB_BASE + 0x0200
    fn_l1 = STUB_BASE + 0x0210

    def st_lay_draw(ctx, addr):
        d1a0 = struct.unpack("<Q", ctx.rd(dinfo + 0x1a0, 8))[0]
        ctx.log.append(("lay_draw", addr, ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), d1a0))
    def st_post(ctx, addr):
        d1a0 = struct.unpack("<Q", ctx.rd(dinfo + 0x1a0, 8))[0]
        ctx.log.append(("post", ctx.get_lr(), ctx.get_x(0), d1a0))

    h.run_both(0x02cf1740, x_in={0: lex, 1: x1_p, 2: 0xDEAD1234},
               mem_init={lex + 0x28: u64(dinfo), lex + 0x68: u64(lex + 0x60), lex + 0x74: u32(0x10),
                         dinfo + 0x1a0: u64(0x9999), x1_p + 0x50: u64(cmd_b)},
               check_ranges=[(dinfo + 0x1a0, 8)],
               stubs={0x02b61fe0: st_post}, label="empty")
    h.run_both(0x02cf1740, x_in={0: lex, 1: x1_p, 2: 0xCAFE5678},
               mem_init={lex + 0x28: u64(dinfo), lex + 0x68: u64(obj0 + 0x20), lex + 0x74: u32(0x20),
                         obj0 + 0x18: u64(lay0), obj0 + 0x20 + 8: u64(obj1 + 0x20),
                         obj1 + 0x18: u64(lay1), obj1 + 0x20 + 8: u64(lex + 0x60),
                         lay0: u64(vt0), vt0 + 0x60: u64(fn_l0),
                         lay1: u64(vt1), vt1 + 0x60: u64(fn_l1),
                         x1_p + 0x50: u64(cmd_b)},
               check_ranges=[(dinfo + 0x1a0, 8)],
               stubs={fn_l0: st_lay_draw, fn_l1: st_lay_draw, 0x02b61fe0: st_post},
               label="two_layouts")
    print("  [PASS] 0x02cf1740 (eui::LayoutEx::draw): 2/2")

    # 46. 0x0291c2e0: nn::ui2d::Layout::Calculate
    lay  = HEAP_BASE + 0x5000
    root = HEAP_BASE + 0x5200
    vt_l = HEAP_BASE + 0x5400
    vt_r = HEAP_BASE + 0x5600
    fn_r_calc = STUB_BASE + 0x0220
    fn_l_post = STUB_BASE + 0x0230

    def st_ctx_ctor(ctx, addr):
        ctx.log.append(("ctor", ctx.get_lr(), ctx.get_x(0) - ctx.get_sp(), ctx.get_x(1), ctx.get_x(2)))
        ctx.wr(ctx.get_x(0), u64(0x1122334455667788))
    def st_r_calc(ctx, addr):
        c0 = struct.unpack("<Q", ctx.rd(dinfo + 0xc0, 8))[0]
        ctx.log.append(("r_calc", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1),
                        ctx.get_x(2) - ctx.get_sp(), ctx.get_x(3), c0))
    def st_l_post(ctx, addr):
        c0 = struct.unpack("<Q", ctx.rd(dinfo + 0xc0, 8))[0]
        ctx.log.append(("l_post", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), c0))

    h.run_both(0x0291c2e0, x_in={0: lay, 1: dinfo, 2: 1},
               mem_init={lay + 0x18: u64(0), dinfo + 0xc0: u64(0xABCD)},
               check_ranges=[(dinfo + 0xc0, 8)],
               stubs={}, label="root_null")
    for w2_v in (0, 1, 3):
        h.run_both(0x0291c2e0, x_in={0: lay, 1: dinfo, 2: w2_v},
                   mem_init={lay: u64(vt_l), lay + 0x18: u64(root),
                             vt_l + 0xb8: u64(fn_l_post),
                             root: u64(vt_r), vt_r + 0x98: u64(fn_r_calc),
                             dinfo + 0xc0: u64(0x5555)},
                   check_ranges=[(dinfo + 0xc0, 8)],
                   stubs={0x029306c0: st_ctx_ctor, fn_r_calc: st_r_calc, fn_l_post: st_l_post},
                   label=f"root_w2_{w2_v}")
    print("  [PASS] 0x0291c2e0 (nn::ui2d::Layout::Calculate): 4/4")

    # 47. 0x0291c360: nn::ui2d::Layout::Draw
    fn_r_draw = STUB_BASE + 0x0240
    def st_beg(ctx, addr):
        ctx.log.append(("beg", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
    def st_r_drw(ctx, addr):
        ctx.log.append(("r_draw", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
    def st_end(ctx, addr):
        ctx.log.append(("end", ctx.get_lr(), ctx.get_x(0)))

    h.run_both(0x0291c360, x_in={0: lay, 1: dinfo, 2: cmd_b},
               mem_init={lay + 0x18: u64(0)}, stubs={}, label="root_null")
    h.run_both(0x0291c360, x_in={0: lay, 1: dinfo, 2: cmd_b},
               mem_init={lay + 0x18: u64(root), root: u64(vt_r), vt_r + 0xa0: u64(fn_r_draw)},
               stubs={0x02916c10: st_beg, fn_r_draw: st_r_drw, 0x02916c50: st_end},
               label="root_nonnull")
    print("  [PASS] 0x0291c360 (nn::ui2d::Layout::Draw): 2/2")

    # 48. 0x0291b2b0: nn::ui2d::Layout::postCalc
    sub0   = HEAP_BASE + 0x6000
    sub1   = HEAP_BASE + 0x6080
    n0     = HEAP_BASE + 0x6100
    n1     = HEAP_BASE + 0x6140
    mlist  = HEAP_BASE + 0x6200
    marr   = HEAP_BASE + 0x6240
    mats   = [HEAP_BASE + 0x6300 + i * 0x40 for i in range(4)]
    vt_sub = HEAP_BASE + 0x6500
    vt_mat = HEAP_BASE + 0x6600
    fn_sub = STUB_BASE + 0x0250
    fn_mat = STUB_BASE + 0x0260

    def st_sub_pc(ctx, addr):
        ctx.log.append(("sub_pc", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
    def st_mat_pc(ctx, addr):
        ctx.log.append(("mat_pc", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))

    # Empty sub-list, list == NULL
    h.run_both(0x0291b2b0, x_in={0: lay, 1: dinfo},
               mem_init={lay + 0x50: u64(lay + 0x48), lay + 0x58: u64(0)},
               stubs={}, label="all_empty")
    # arr == NULL, count == 5
    h.run_both(0x0291b2b0, x_in={0: lay, 1: dinfo},
               mem_init={lay + 0x50: u64(lay + 0x48), lay + 0x58: u64(mlist),
                         mlist + 4: u32(5), mlist + 8: u64(0)},
               stubs={}, label="arr_null")
    for mcnt in (0, 1, 4):
        mem_pc = {
            lay + 0x50: u64(n0),
            n0 + 8: u64(n1), n0 + 0x10: u64(sub0),
            n1 + 8: u64(lay + 0x48), n1 + 0x10: u64(sub1),
            sub0: u64(vt_sub), sub1: u64(vt_sub), vt_sub + 0xb8: u64(fn_sub),
            lay + 0x58: u64(mlist), mlist + 4: u32(mcnt), mlist + 8: u64(marr),
            vt_mat + 0x20: u64(fn_mat),
        }
        for i in range(mcnt):
            mem_pc[marr + i * 8] = u64(mats[i])
            mem_pc[mats[i]] = u64(vt_mat)
        h.run_both(0x0291b2b0, x_in={0: lay, 1: dinfo}, mem_init=mem_pc,
                   stubs={fn_sub: st_sub_pc, fn_mat: st_mat_pc},
                   label=f"2sub_{mcnt}mat")
    print("  [PASS] 0x0291b2b0 (nn::ui2d::Layout::postCalc): 5/5")

    # 49. 0x02930240: nn::ui2d::Pane::IsHiddenForCalc
    pane = HEAP_BASE + 0x7000
    base = HEAP_BASE + 0x7200
    obj  = HEAP_BASE + 0x7400
    p58  = HEAP_BASE + 0x7500
    p8   = HEAP_BASE + 0x7580

    simple_cases = [
        ("vis_a255",      0x81, 0xff, 0xff, 0),
        ("invis_b1_0",    0x80, 0xff, 0xff, 0),
        ("invis_b1_1",    0x82, 0xff, 0xff, 0),
        ("vis_a0_b1_1",   0x83, 0x00, 0xff, 0),
        ("vis_a0_b1_0",   0x81, 0x00, 0xff, 0),
    ]
    for desc, b58, b5a, b5c, b62 in simple_cases:
        mem_p = {pane + 0x58: u8(b58), pane + 0x5a: u8(b5a),
                 pane + 0x5c: u8(b5c), pane + 0x62: u8(b62)}
        h.run_both(0x02930240, x_in={0: pane}, mem_init=mem_p,
                   check_ranges=[(pane + 0x58, 8)], check_x0=True, label=desc)

    clip_cases = [
        ("clip_none",       0x80, 0x00,  2, 0,   0x00, 1, 0,  0x00, 1),
        ("clip_p58_hit",    0x80, 0x00,  2, p58, 0x20, 0, 0,  0x00, 1),
        ("clip_p58_miss",   0x80, 0x00,  2, p58, 0x20, 1, 0,  0x00, 1),
        ("clip_p8_hit",     0x80, 0x00,  2, p58, 0x00, 1, p8, 0x02, 0),
        ("clip_neg_s14",    0x80, 0x00, -1, p58, 0x20, 0, p8, 0x02, 0),
    ]
    for desc, b58, b5a, s14_val, p58_v, p58_b8, o98, p8_v, p8_b4, o54 in clip_cases:
        w11_o = 0x20
        x12_b = base + 0xc
        # x13 = w11_o + 4 = 0x24; w14 = [x12_b + 0x24] + w11_o
        # x13_2 = x13 + (s14 << 2); w11_2 = [x12_b + x13_2] + w11_o
        w14_raw = 0x40
        w14 = w14_raw + w11_o
        x13_2 = (w11_o + 4) + (s14_val << 2)
        w11_2_raw = 0x80
        w11_2 = w11_2_raw + w11_o
        mem_c = {
            pane + 0x58: u8(b58), pane + 0x5a: u8(b5a), pane + 0x5c: u8(0xff),
            pane + 0x62: u8(2), pane + 0xa8: u64(base),
            base + 0x10: u32(w11_o),
            x12_b + (w11_o + 4): u32(w14_raw),
            x12_b + w14 + 0xc: i8(s14_val),
            x12_b + x13_2: u32(w11_2_raw),
            x12_b + w11_2 + 8: u64(obj),
            obj + 0x58: u64(p58_v), obj + 0x98: u8(o98),
            obj + 0x08: u64(p8_v),  obj + 0x54: u8(o54),
        }
        if p58_v:
            mem_c[p58_v + 8] = u8(p58_b8)
        if p8_v:
            mem_c[p8_v + 4] = u8(p8_b4)
        h.run_both(0x02930240, x_in={0: pane}, mem_init=mem_c,
                   check_ranges=[(pane + 0x58, 8)], check_x0=True, label=desc)
    print(f"  [PASS] 0x02930240 (nn::ui2d::Pane::IsHiddenForCalc): {len(simple_cases) + len(clip_cases)}/{len(simple_cases) + len(clip_cases)}")


def test_wave_f2_textbox_and_dispstring(h: Harness):
    rng = random.Random(0xF2123456)

    # 50. 0x0293b610: nn::ui2d::TextBox::FillDispStringColors
    tb   = HEAP_BASE + 0x1000
    out  = HEAP_BASE + 0x1400
    mat  = HEAP_BASE + 0x1800
    ext  = HEAP_BASE + 0x1900
    buf  = HEAP_BASE + 0x1a00
    p150 = HEAP_BASE + 0x1e00

    n50 = 0
    for b114 in (0x00, 0x10, 0x80, 0x90):
        for fl49 in (0x00, 0x08, 0x10, 0x18):
            w8 = 0x8000 | rng.randint(0, 0x7fff) if (n50 % 2 == 1) else rng.randint(0, 0x7fff)
            mem = {
                tb + 0x5a: u8(rng.randint(0, 255)),
                tb + 0x114: u8(b114),
                tb + 0x140: u64(mat),
                tb + 0x150: u64(p150),
                p150 + 0x08: u64(rng.getrandbits(64)),
                p150 + 0x11: u8(rng.randint(0, 255)),
                p150 + 0x14: u32(rng.getrandbits(32)),
                mat + 0x10: u32(w8),
                mat + 0x18: u64(buf),
                mat + 0x49: u8(fl49),
                out + 0x70: u32(0x100),
            }
            if (fl49 & 0x18) != 0:
                mem[mat + 0x08] = u64(ext)
                for k in range(8):
                    mem[ext + k * 4] = f32(rng.uniform(-2.0, 2.0))
            else:
                for k in range(8):
                    mem[mat + 0x08 + k] = u8(rng.randint(0, 255))
            # Fill buf with 0x200 random bytes so any bitfield offset reads valid colors
            mem[buf] = bytes(rng.randint(0, 255) for _ in range(0x200))
            h.run_both(0x0293b610, x_in={0: tb, 1: out}, mem_init=mem,
                       check_ranges=[(out, 0x78)], label=f"b114_{b114:x}_fl49_{fl49:x}_w8_{w8:x}")
            n50 += 1
    print(f"  [PASS] 0x0293b610 (nn::ui2d::TextBox::FillDispStringColors): {n50}/{n50}")

    # 51. 0x029028d0: nn::font::DispStringBuffer::BuildConstantBuffer
    dsb   = HEAP_BASE + 0x2000
    mtx   = HEAP_BASE + 0x2200
    prm   = HEAP_BASE + 0x2300
    pool  = HEAP_BASE + 0x2400
    pbase = HEAP_BASE + 0x2600
    atom_off = HEAP_BASE + 0x2500
    guard_va = 0x04a72e78

    def st_ga_1(ctx, addr):
        ctx.log.append(("ga1", ctx.get_lr(), ctx.get_x(0)))
        ctx.set_x(0, 1)
    def st_ga_0(ctx, addr):
        ctx.log.append(("ga0", ctx.get_lr(), ctx.get_x(0)))
        ctx.set_x(0, 0)
    def st_gr(ctx, addr):
        ctx.log.append(("gr", ctx.get_lr(), ctx.get_x(0)))
        ctx.wr(ctx.get_x(0), u8(1))
    def st_wcb(ctx, addr):
        # Capture 0x70-byte param struct passed at x3 (verifies shadow copy on stack!)
        p_bytes = ctx.rd(ctx.get_x(3), 0x70)
        ctx.log.append(("wcb", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), p_bytes))
    def st_rbin(ctx, addr):
        ctx.log.append(("rbin", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))

    # Case 1: guard init (acquire=1), pool=NULL
    h.run_both(0x029028d0, x_in={0: dsb, 1: mtx, 2: 0, 3: 0, 4: 0},
               mem_init={guard_va: b"\x00" * 0x80, dsb + 0xb0: u64(0)},
               check_ranges=[(guard_va, 0x80)],
               stubs={0x0320e3e0: st_ga_1, 0x0320e3f0: st_gr},
               label="guard_init_pool_null")
    # Case 2: guard acquire=0, count=0
    h.run_both(0x029028d0, x_in={0: dsb, 1: mtx, 2: prm, 3: 0, 4: 0},
               mem_init={guard_va: u8(0), dsb + 0xb0: u64(pool), dsb + 0x98: u32(0)},
               stubs={0x0320e3e0: st_ga_0},
               label="guard0_cnt0")
    # Case 3: default x2=NULL, non-atomic pool, b9=0
    h.run_both(0x029028d0, x_in={0: dsb, 1: mtx, 2: 0, 3: 3, 4: 2},
               mem_init={guard_va: u8(1), guard_va + 8: bytes(range(0x74)),
                         dsb + 0xb0: u64(pool), dsb + 0x98: u32(5), dsb + 0xb9: u8(0),
                         pool + 0x00: u8(0), pool + 0x20: u64(0x100),
                         pool + 0x38: u64(pbase), pool + 0x40: u64(0x200)},
               check_ranges=[(dsb, 0x10), (pool + 0x40, 8)],
               stubs={0x02902b10: st_wcb, 0x02902c90: st_rbin},
               label="default_prm_nonatom_b9_0")
    # Case 4: custom prm with shadow+anim ptrs, atomic pool, b9=1 (2x WriteConstBufEntry)
    prm_bytes = bytearray(rng.randint(0, 255) for _ in range(0x74))
    struct.pack_into("<QQ", prm_bytes, 0, 0x123400, 0x567800)
    struct.pack_into("<I", prm_bytes, 0x70, 0x10)
    h.run_both(0x029028d0, x_in={0: dsb, 1: mtx, 2: prm, 3: 0, 4: 1},
               mem_init={guard_va: u8(1), prm: bytes(prm_bytes),
                         dsb + 0xb0: u64(pool), dsb + 0x98: u32(8), dsb + 0xb9: u8(1),
                         pool + 0x00: u8(1), pool + 0x20: u64(0x100),
                         pool + 0x38: u64(pbase), pool + 0x40: u64(atom_off),
                         atom_off: u64(0x400)},
               check_ranges=[(dsb, 0x10), (atom_off, 8)],
               stubs={0x02902b10: st_wcb, 0x02902c90: st_rbin},
               label="custom_prm_atom_b9_1")
    # Case 5: pool_base == 0 (skips WriteConstBufEntry)
    h.run_both(0x029028d0, x_in={0: dsb, 1: mtx, 2: prm, 3: 1, 4: 1},
               mem_init={guard_va: u8(1), prm: bytes(prm_bytes),
                         dsb + 0xb0: u64(pool), dsb + 0x98: u32(2), dsb + 0xb9: u8(1),
                         pool + 0x00: u8(0), pool + 0x20: u64(0x40),
                         pool + 0x38: u64(0), pool + 0x40: u64(0x80)},
               check_ranges=[(dsb, 0x10), (pool + 0x40, 8)],
               stubs={0x02902b10: st_wcb, 0x02902c90: st_rbin},
               label="pool_base_null")
    print("  [PASS] 0x029028d0 (nn::font::DispStringBuffer::BuildConstantBuffer): 5/5")

    # 52. 0x02902b10: nn::font::DispStringBuffer::WriteConstBufEntry
    dst_cb = HEAP_BASE + 0x3000
    mat_a  = HEAP_BASE + 0x3200
    mat_b  = HEAP_BASE + 0x3300

    # Early exit count == 0
    h.run_both(0x02902b10, x_in={0: dsb, 1: dst_cb, 2: mtx, 3: prm},
               mem_init={dsb + 0x98: u32(0), dst_cb: b"\xAA" * 0x80},
               check_ranges=[(dst_cb, 0x80)], label="cnt0")

    n52 = 1
    combos = [(0, 0), (mat_a, 0), (0, mat_b)] + [(mat_a, mat_b)] * 10
    for idx_c, (pa, pb) in enumerate(combos):
        mem = {
            dsb + 0x98: u32(4),
            mtx: b"".join(f32(rng.uniform(-50.0, 50.0)) for _ in range(16)),
            mat_a: b"".join(f32(rng.uniform(-5.0, 5.0)) for _ in range(12)),
            mat_b: b"".join(f32(rng.uniform(-5.0, 5.0)) for _ in range(12)),
            prm + 0x18: u64(pa),
            prm + 0x20: u64(pb),
            prm + 0x28: b"".join(f32(rng.uniform(-2.0, 2.0)) for _ in range(8)),
            prm + 0x48: u8(rng.randint(0, 255)),
            prm + 0x4c: b"".join(f32(rng.uniform(-2.0, 2.0)) for _ in range(8)),
            prm + 0x6c: u8(rng.randint(0, 255)),
            dst_cb: b"\xCC" * 0x80,
        }
        if idx_c == 3:
            # Corner case: -0.0f and 0.0f
            mem[mtx] = b"".join(u32(0x80000000 if k % 2 else 0) for k in range(16))
        h.run_both(0x02902b10, x_in={0: dsb, 1: dst_cb, 2: mtx, 3: prm},
                   mem_init=mem, check_ranges=[(dst_cb, 0x80)],
                   label=f"matmul_{idx_c}_a{int(pa!=0)}_b{int(pb!=0)}")
        n52 += 1
    print(f"  [PASS] 0x02902b10 (nn::font::DispStringBuffer::WriteConstBufEntry): {n52}/{n52}")

    # 53. 0x02902c90: nn::font::DispStringBuffer::ReserveAndBinGlyphs
    glyphs = HEAP_BASE + 0x4000
    sidx_p = HEAP_BASE + 0x4800
    texs   = [HEAP_BASE + 0x4a00 + i * 0x40 for i in range(10)]

    def st_bvb(ctx, addr):
        ctx.log.append(("bvb", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
                        ctx.get_x(3), ctx.get_x(4), ctx.get_x(5), ctx.get_x(6),
                        ctx.get_s_bits(0)))

    # Case 1: gcnt == 0, non-atomic, b_ba=0
    h.run_both(0x02902c90, x_in={0: dsb, 1: prm, 2: 1, 3: 0},
               mem_init={dsb + 0x9c: u32(0), dsb + 0xb0: u64(pool), dsb + 0xba: u8(0),
                         pool + 0x00: u8(0), pool + 0x20: u64(0x100), pool + 0x40: u64(0x300),
                         prm + 0x00: u64(0), prm + 0x08: u64(0x9999),
                         prm + 0x10: u32(2), prm + 0x14: f32(-7.25)},
               check_ranges=[(dsb, 0x98), (pool + 0x40, 8)],
               stubs={0x02902e20: st_bvb}, label="gcnt0")
    # Case 2: 6 glyphs, 3 sheets (with tex|1 bit), atomic pool, sh_ptr != 0, b_ba = 1
    mem_rb2 = {
        dsb + 0x9c: u32(6), dsb + 0xa0: u64(glyphs), dsb + 0xa8: u64(sidx_p),
        dsb + 0xb0: u64(pool), dsb + 0xba: u8(1),
        pool + 0x00: u8(1), pool + 0x20: u64(0x80), pool + 0x40: u64(atom_off),
        atom_off: u64(0x500),
        prm + 0x00: u64(0x111100), prm + 0x08: u64(0x222200),
        prm + 0x10: u32(1), prm + 0x14: f32(14.5),
        sidx_p: b"\xEE" * 16,
    }
    seq2 = [texs[0], texs[1] | 1, texs[0], texs[2], texs[1], texs[2] | 1]
    for i, t in enumerate(seq2):
        mem_rb2[glyphs + i * 0x38 + 0x28] = u64(t)
    for i in range(3):
        mem_rb2[texs[i] + 0x17] = u8(0x10 + i)
    h.run_both(0x02902c90, x_in={0: dsb, 1: prm, 2: 3, 3: 5},
               mem_init=mem_rb2,
               check_ranges=[(dsb, 0x98), (atom_off, 8), (sidx_p, 16)],
               stubs={0x02902e20: st_bvb}, label="6glyphs_3sheets_atom")
    # Case 3: 10 glyphs, 9 distinct sheets (hits sheets > 7 early break!)
    mem_rb3 = {
        dsb + 0x9c: u32(10), dsb + 0xa0: u64(glyphs), dsb + 0xa8: u64(sidx_p),
        dsb + 0xb0: u64(pool), dsb + 0xba: u8(0),
        pool + 0x00: u8(0), pool + 0x20: u64(0x40), pool + 0x40: u64(0x100),
        prm + 0x00: u64(0), prm + 0x08: u64(0),
        prm + 0x10: u32(0), prm + 0x14: f32(0.0),
        sidx_p: b"\xDD" * 16,
    }
    for i in range(10):
        mem_rb3[glyphs + i * 0x38 + 0x28] = u64(texs[i % 9] | (i & 1))
    for i in range(9):
        mem_rb3[texs[i] + 0x17] = u8(i * 4)
    h.run_both(0x02902c90, x_in={0: dsb, 1: prm, 2: 0, 3: 1},
               mem_init=mem_rb3,
               check_ranges=[(dsb, 0x98), (pool + 0x40, 8), (sidx_p, 16)],
               stubs={0x02902e20: st_bvb}, label="9sheets_overflow_break")
    print("  [PASS] 0x02902c90 (nn::font::DispStringBuffer::ReserveAndBinGlyphs): 3/3")

    # 54. 0x02902e20: nn::font::DispStringBuffer::BuildVertexBuffer
    sh_p = HEAP_BASE + 0x5000
    an_p = HEAP_BASE + 0x5100
    def st_emit_sh(ctx, addr):
        sp = ctx.get_sp()
        cur_va = struct.unpack("<Q", ctx.rd(sp, 8))[0]
        gidx = struct.unpack("<I", ctx.rd(sp + 8, 4))[0]
        fc = ctx.rd(sp + 0x10, 1)[0]
        prefs = ctx.rd(ctx.get_x(5), 0x20)
        ctx.log.append(("sh", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
                        ctx.get_x(3), ctx.get_x(4), ctx.get_x(6), ctx.get_x(7),
                        cur_va - sp, gidx, fc, ctx.get_s_bits(0), prefs))
    def st_emit_mn(ctx, addr):
        sp = ctx.get_sp()
        gidx = struct.unpack("<I", ctx.rd(sp, 4))[0]
        fc = ctx.rd(sp + 8, 1)[0]
        prefs = ctx.rd(ctx.get_x(4), 0x20)
        ctx.log.append(("mn", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
                        ctx.get_x(3), ctx.get_x(5), ctx.get_x(6),
                        ctx.get_x(7) - sp, gidx, fc, ctx.get_s_bits(0), prefs))

    h.run_both(0x02902e20, x_in={0: dsb, 1: 0x100, 2: 0, 3: 0, 4: 0, 5: 0, 6: 0},
               mem_init={dsb + 0xb0: u64(pool), pool + 0x38: u64(0), dsb + 0x9c: u32(3)},
               stubs={}, label="pool_base_null")
    h.run_both(0x02902e20, x_in={0: dsb, 1: 0x100, 2: 0, 3: 0, 4: 0, 5: 0, 6: 0},
               mem_init={dsb + 0xb0: u64(pool), pool + 0x38: u64(pbase), dsb + 0x9c: u32(0)},
               stubs={}, label="gcnt0")
    bvb_cases = [
        ("fwd_nosh",   0, 0, 0, 3, 4, 12.5),
        ("rev_sh",     an_p, sh_p, 1, 2, 5, -3.75),
        ("fwd_sh_8s",  an_p, sh_p, 0, 8, 3, 0.0),
    ]
    for desc, an, sh, rev, scnt, gcnt, s0v in bvb_cases:
        mem_b = {
            dsb + 0xb0: u64(pool), pool + 0x38: u64(pbase),
            dsb + 0x90: u32(scnt), dsb + 0x9c: u32(gcnt),
        }
        for k in range(scnt):
            mem_b[dsb + 0x18 + k * 0x10] = u32(k + 1)
        h.run_both(0x02902e20,
                   x_in={0: dsb, 1: 0x200, 2: an, 3: 1, 4: sh, 5: rev, 6: rev ^ 1},
                   s_in={0: f32_bits(s0v)},
                   mem_init=mem_b,
                   stubs={0x029030b0: st_emit_sh, 0x02903340: st_emit_mn},
                   label=desc)
    print(f"  [PASS] 0x02902e20 (nn::font::DispStringBuffer::BuildVertexBuffer): {2 + len(bvb_cases)}/{2 + len(bvb_cases)}")

    # 55. 0x029030b0: nn::font::DispStringBuffer::EmitShadowGlyph
    # 56. 0x02903340: nn::font::DispStringBuffer::EmitMainGlyph
    pref_p = HEAP_BASE + 0x6000
    cur_p  = HEAP_BASE + 0x6100
    vbuf   = HEAP_BASE + 0x6400
    anim_b = HEAP_BASE + 0x6c00

    def build_glyph_anim_mem(gidx: int, sh_i: int, b_bb: int):
        g = glyphs + gidx * 0x38
        an = anim_b + gidx * 0x34
        mem = {
            dsb + 0xa0: u64(glyphs),
            dsb + 0xa8: u64(sidx_p),
            dsb + 0xbb: u8(b_bb),
            dsb + 0xbc: f32(rng.uniform(12.0, 48.0)),
            sidx_p + gidx: u8(sh_i),
            pref_p + sh_i * 4: u32(rng.randint(0, 3)),
            cur_p + sh_i * 4: u32(rng.randint(0, 2)),
            # glyph struct (0x38 bytes)
            g + 0x00: f32(rng.uniform(1.0, 40.0)),
            g + 0x04: f32(rng.uniform(1.0, 40.0)),
            g + 0x08: f32(rng.uniform(-200.0, 200.0)),
            g + 0x0c: f32(rng.uniform(-200.0, 200.0)),
            g + 0x10: u32(rng.getrandbits(32)),
            g + 0x14: u32(rng.getrandbits(32)),
            g + 0x18: u64(rng.getrandbits(64)),
            g + 0x20: u64(rng.getrandbits(64)),
            g + 0x30: i16(rng.randint(-30, 30)),
            g + 0x32: u8(rng.randint(0, 255)),
            g + 0x33: u8(rng.randint(0, 255)),
            # shadow param (0x1c bytes)
            sh_p + 0x00: u32(rng.getrandbits(32)),
            sh_p + 0x04: u32(rng.getrandbits(32)),
            sh_p + 0x08: f32(rng.uniform(-10.0, 10.0)),
            sh_p + 0x0c: f32(rng.uniform(-10.0, 10.0)),
            sh_p + 0x10: f32(rng.uniform(0.5, 2.0)),
            sh_p + 0x14: f32(rng.uniform(0.5, 2.0)),
            sh_p + 0x18: f32(rng.uniform(-5.0, 5.0)),
            # anim entry (0x34 bytes)
            an + 0x00: b"".join(f32(rng.uniform(-3.0, 3.0)) for _ in range(11)),
            an + 0x2c: u32(rng.getrandbits(32)),
            an + 0x30: u32(rng.getrandbits(32)),
            vbuf: b"\x55" * 0x600,
        }
        return mem

    emit_cases = [
        # (use_anim, align_mode, fixed_center, b_bb, s0_bits, gidx, sh_i)
        (False, 0, 0, 0, 0,                   0, 0),
        (False, 0, 1, 0, 0,                   2, 3),
        (True,  0, 0, 0, f32_bits(0.0),       0, 0),
        (True,  1, 0, 1, f32_bits(17.25),     1, 2),
        (True,  2, 0, 1, f32_bits(-42.5),     3, 1),
        (True,  2, 0, 0, 0x80000000,          1, 0),  # -0.0f
        (True,  0, 1, 1, f32_bits(9.5),       2, 4),
        (True,  1, 1, 0, 0x80000000,          0, 5),
    ]
    for k in range(12):
        emit_cases.append((
            True, k % 3, (k >> 1) & 1, (k >> 2) & 1,
            f32_bits(rng.uniform(-50.0, 50.0)),
            rng.randint(0, 5), rng.randint(0, 7),
        ))

    for i, (use_anim, am, fc, b_bb, s0b, gidx, sh_i) in enumerate(emit_cases):
        mem_s = build_glyph_anim_mem(gidx, sh_i, b_bb)
        h.run_both(0x029030b0,
                   x_in={0: dsb, 1: 0x40, 2: anim_b if use_anim else 0,
                         3: am, 4: sh_p, 5: pref_p, 6: vbuf, 7: 2},
                   s_in={0: s0b},
                   stack_args={0x00: u64(cur_p), 0x08: u32(gidx), 0x10: u8(fc)},
                   mem_init=mem_s,
                   check_ranges=[(cur_p, 0x20), (vbuf, 0x600)],
                   label=f"sh_{i}_an{int(use_anim)}_am{am}_fc{fc}_bb{b_bb}")
    print(f"  [PASS] 0x029030b0 (nn::font::DispStringBuffer::EmitShadowGlyph): {len(emit_cases)}/{len(emit_cases)}")

    for i, (use_anim, am, fc, b_bb, s0b, gidx, sh_i) in enumerate(emit_cases):
        mem_m = build_glyph_anim_mem(gidx, sh_i, b_bb)
        h.run_both(0x02903340,
                   x_in={0: dsb, 1: 0x40, 2: anim_b if use_anim else 0,
                         3: am, 4: pref_p, 5: vbuf, 6: 2, 7: cur_p},
                   s_in={0: s0b},
                   stack_args={0x00: u32(gidx), 0x08: u8(fc)},
                   mem_init=mem_m,
                   check_ranges=[(cur_p, 0x20), (vbuf, 0x600)],
                   label=f"mn_{i}_an{int(use_anim)}_am{am}_fc{fc}")
    print(f"  [PASS] 0x02903340 (nn::font::DispStringBuffer::EmitMainGlyph): {len(emit_cases)}/{len(emit_cases)}")


def test_wave_f2_picture_and_material(h: Harness):
    # 57. 0x02936b20: nn::ui2d::Picture::DrawSelf
    pic   = HEAP_BASE + 0x1000
    dinfo = HEAP_BASE + 0x1200
    cmd   = HEAP_BASE + 0x1500
    mat   = HEAP_BASE + 0x1600
    c8    = HEAP_BASE + 0x1700
    arr10 = HEAP_BASE + 0x1800
    x22_p = HEAP_BASE + 0x1900
    x23_p = HEAP_BASE + 0x1a00
    mesh  = HEAP_BASE + 0x1b00
    shdr  = HEAP_BASE + 0x1c00

    def mk_log(name, nregs=3):
        def _fn(ctx, addr):
            ctx.log.append((name, ctx.get_lr()) + tuple(ctx.get_x(r) for r in range(nregs)))
        return _fn
    def st_ub_cap(ctx, addr):
        sp_data = ctx.rd(ctx.get_x(3), 16)
        ctx.log.append(("ub", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(4), sp_data))
    def st_vb_cap(ctx, addr):
        sp_data = ctx.rd(ctx.get_x(2), 16)
        ctx.log.append(("vb", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(3), ctx.get_x(4), sp_data))
    def st_idx_cap(ctx, addr):
        sp_data = ctx.rd(ctx.get_x(3), 16)
        ctx.log.append(("idx", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(4), ctx.get_x(5), sp_data))

    base_stubs = {
        0x0292b810: mk_log("bind", 3),
        0x029167d0: mk_log("setmat", 3),
        0x029369e0: mk_log("pic_inner", 5),
        0x028fb070: st_ub_cap,
        0x02930690: mk_log("clip", 3),
        0x02916840: mk_log("quad", 2),
        0x0292d380: mk_log("setsh", 2),
        0x028fa790: st_vb_cap,
        0x0292cd70: mk_log("setgx", 3),
        0x028fa270: st_idx_cap,
        0x02966fe0: lambda ctx, a: (ctx.log.append(("m_stride", ctx.get_x(0))), ctx.set_x(0, 0x20)),
        0x02967010: lambda ctx, a: (ctx.log.append(("m_vsz", ctx.get_x(0))), ctx.set_x(0, 0x400)),
        0x02967040: lambda ctx, a: (ctx.log.append(("m_ifmt", ctx.get_x(0))), ctx.set_x(0, 1)),
        0x02967060: lambda ctx, a: (ctx.log.append(("m_icnt", ctx.get_x(0))), ctx.set_x(0, 18)),
    }

    # Case 1: mat == NULL
    h.run_both(0x02936b20, x_in={0: pic, 1: dinfo, 2: cmd},
               mem_init={pic + 0xd8: u64(0)}, stubs=base_stubs, label="mat_null")
    # Case 2: skip flag [c8] & 2 != 0
    h.run_both(0x02936b20, x_in={0: pic, 1: dinfo, 2: cmd},
               mem_init={pic + 0xd8: u64(mat), dinfo + 0xc8: u64(c8), c8: u8(2)},
               stubs=base_stubs, label="skip_flag")
    # Case 3: shape=0 plain
    h.run_both(0x02936b20, x_in={0: pic, 1: dinfo, 2: cmd},
               mem_init={pic + 0xd8: u64(mat), pic + 0xf0: u8(0), pic + 0x60: u32(0),
                         dinfo + 0xc8: u64(c8), c8: u8(0)},
               stubs=base_stubs, label="shape0_plain")
    # Case 4: shape=3 bit17
    h.run_both(0x02936b20, x_in={0: pic, 1: dinfo, 2: cmd},
               mem_init={pic + 0xd8: u64(mat), pic + 0xf0: u8(3), pic + 0x60: u32(1 << 17),
                         dinfo + 0xc8: u64(c8), c8: u8(0)},
               stubs=base_stubs, label="shape3_bit17")
    # Case 5: bit18 with x23 == NULL
    s5 = dict(base_stubs)
    s5[0x0292e210] = lambda ctx, a: (ctx.log.append(("e210", ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, 0))
    h.run_both(0x02936b20, x_in={0: pic, 1: dinfo, 2: cmd},
               mem_init={pic + 0xd8: u64(mat), pic + 0xf0: u8(2), pic + 0x60: u32(1 << 18),
                         dinfo + 0xc8: u64(c8), c8: u8(0)},
               stubs=s5, label="bit18_x23_null")
    # Cases 6..9: bit18 with x23 != NULL (s0>0, s0==0, s0==NaN, clip+skip_quad+neg_slot)
    s6 = dict(base_stubs)
    s6[0x0292e210] = lambda ctx, a: (ctx.log.append(("e210", ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, x23_p))
    s6[0x0292df90] = lambda ctx, a: (ctx.log.append(("df90", ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, x22_p))
    bit18_sub = [
        ("bit18_full",     0, 0x10, f32_bits(1.5),  3),
        ("bit18_s0_zero",  0, 0x10, f32_bits(0.0),  2),
        ("bit18_s0_nan",   0, 0x10, 0x7fc00000,     0),
        ("bit18_clip_skp", 2, 0x90, f32_bits(2.0),  0xffffffff),
    ]
    for desc, b62, b22_4, s0b, slot_v in bit18_sub:
        mem_b18 = {
            pic + 0xd8: u64(mat), pic + 0xf0: u8(1), pic + 0x60: u32((1 << 18) | (b62 << 16)),
            dinfo + 0xc8: u64(c8), c8: u8(0), c8 + 0x10: u64(arr10), c8 + 0x30: u32(1),
            arr10 + 0x10: u64(0x80000000), arr10 + 0x18: u64(0x11223344),
            x23_p + 4: u32(slot_v), x23_p + 8: u32(0x120),
            x22_p + 4: u8(b22_4), x22_p + 0xdc: u32(s0b),
        }
        h.run_both(0x02936b20, x_in={0: pic, 1: dinfo, 2: cmd}, mem_init=mem_b18,
                   stubs=s6, label=desc)
    # Cases 10..11: shape > 3 custom mesh (shader hit=1+clip vs hit=0)
    for sh_hit, b62 in ((1, 2), (0, 0)):
        sm = dict(base_stubs)
        sm[0x02916d90] = lambda ctx, a, _h=sh_hit: (ctx.log.append(("chksh", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))), ctx.set_x(0, _h))
        mem_m = {
            pic + 0xd8: u64(mat), pic + 0xf0: u8(4), pic + 0x62: u8(b62), pic + 0xf8: u64(mesh),
            mat + 0x20: u64(shdr), mat + 0x4a: u16(7),
            dinfo + 0xc8: u64(c8), dinfo + 0x18c: u8(0),
            c8: u8(0), c8 + 0x10: u64(arr10), c8 + 0x30: u32(2),
            arr10 + 0x20: u64(0x90000000), arr10 + 0x28: u64(0xAABBCCDD),
            mesh + 0x08: u64(0x300), mesh + 0x10: u64(0x500), mesh + 0x18: u64(0xCAFE00),
        }
        h.run_both(0x02936b20, x_in={0: pic, 1: dinfo, 2: cmd}, mem_init=mem_m,
                   check_ranges=[(dinfo + 0x18c, 1)], stubs=sm,
                   label=f"mesh_hit{sh_hit}_b62_{b62}")
    print("  [PASS] 0x02936b20 (nn::ui2d::Picture::DrawSelf): 11/11")

    # 58. 0x0292b810: nn::ui2d::Material::Bind
    tex_arr = HEAP_BASE + 0x2000
    slot_ar = HEAP_BASE + 0x2200
    smp_ar  = HEAP_BASE + 0x2300
    gfx_res = HEAP_BASE + 0x2400

    def st_38300(ctx, addr):
        ctx.log.append(("shcnt", ctx.get_x(0)))
        ctx.set_x(0, 4)
    def st_19030(ctx, addr):
        ctx.log.append(("smp", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4)))
        ctx.set_x(0, smp_ar + (ctx.get_x(1) * 8))
    def st_bind_tex(ctx, addr):
        smp_val = struct.unpack("<Q", ctx.rd(ctx.get_x(4), 8))[0]
        ctx.log.append(("btex", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), smp_val))
    def st_37df0(ctx, addr):
        ctx.log.append(("37df0", ctx.get_x(0), ctx.get_x(1)))
        ctx.set_x(0, 0x777700)
    def st_16eb0(ctx, addr):
        ctx.log.append(("16eb0", ctx.get_x(0)))
        ctx.set_x(0, 0x888800)
    def st_16ec0(ctx, addr):
        ctx.log.append(("16ec0", ctx.get_x(0)))
        ctx.set_x(0, smp_ar + 0x20)

    bind_cases = [
        ("0tex_no17",        0,          0x03, 0),
        ("2tex_clamped",     3,          0x02, 0),
        ("signed_neg_b48",   2,          0x0f, 0),
        ("3tex_bit17_ok",    3 | (1<<17), 0x03, 5),
        ("1tex_bit17_neg",   1 | (1<<17), 0x01, 0xffffffff),
    ]
    for desc, w8, b48, u3_slot in bind_cases:
        mem_b = {
            mat + 0x14: u32(w8), mat + 0x18: u64(tex_arr), mat + 0x20: u64(shdr),
            mat + 0x48: u8(b48), mat + 0x4a: u16(2),
            shdr + 0x30: u64(slot_ar),
            dinfo + 0xb8: u64(gfx_res),
        }
        for i in range(4):
            mem_b[slot_ar + (4 * 2 + i) * 4] = u32(10 + i)
            mem_b[tex_arr + i * 0x10] = u16(0x00A5 ^ (i * 0x37))
            mem_b[tex_arr + i * 0x10 + 8] = u64(0x660000 + i * 0x100)
            mem_b[smp_ar + i * 8] = u64(0xABCD0000 + i)
        sb = {
            0x02938300: st_38300,
            0x02919030: st_19030,
            0x028faff0: st_bind_tex,
            0x02937df0: st_37df0,
            0x02900370: lambda ctx, a, _s=u3_slot: (
                ctx.log.append(("loc", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3))),
                ctx.set_x(0, _s)),
            0x02916eb0: st_16eb0,
            0x02916ec0: st_16ec0,
        }
        h.run_both(0x0292b810, x_in={0: mat, 1: dinfo, 2: cmd}, mem_init=mem_b,
                   stubs=sb, label=desc)
    print(f"  [PASS] 0x0292b810 (nn::ui2d::Material::Bind): {len(bind_cases)}/{len(bind_cases)}")

    # 59. 0x0292cd70: nn::ui2d::Material::SetupGX_full
    p38   = HEAP_BASE + 0x3000
    p40   = HEAP_BASE + 0x3100
    arr18 = HEAP_BASE + 0x3200
    arr20 = HEAP_BASE + 0x3300
    dat18 = HEAP_BASE + 0x3400
    fn_a1 = STUB_BASE + 0x0300
    fn_a2 = STUB_BASE + 0x0310

    gx_stubs = {
        0x028fa490: mk_log("setblend_st", 2),
        0x028fb070: st_ub_cap,
        0x0292d010: mk_log("setup_blend", 3),
        fn_a1: lambda ctx, a: ctx.log.append(("a1", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1))),
        fn_a2: lambda ctx, a: ctx.log.append(("a2", ctx.get_lr(), ctx.get_x(0), ctx.get_s_bits(0))),
    }
    gx_cases = [
        ("at_off_p38_null", 0x0000, 0,   0, 0),
        ("at_off_offc_0",   0x0000, p38, 0x40, 0),
        ("at_off_offc_nz",  0x0000, p38, 0x40, 0x180),
        ("at_on_full",      0x023f, p38, 0x60, 0x200),
    ]
    for desc, w8, p38_v, sz0, offc in gx_cases:
        mem_g = {
            mat + 0x10: u32(w8), mat + 0x18: u64(dat18), mat + 0x20: u64(shdr),
            mat + 0x30: u32(0x440), mat + 0x38: u64(p38_v), mat + 0x40: u64(p40),
            mat + 0x4a: u16(3),
            shdr + 0x18: u64(arr18), shdr + 0x20: u64(arr20),
            arr18 + 12: u32(7), arr20 + 12: u32(9),
            dinfo + 0xc8: u64(c8), c8 + 0x10: u64(arr10), c8 + 0x30: u32(1),
            arr10 + 0x10: u64(0x70000000), arr10 + 0x18: u64(0x13572468),
            cmd + 0xb8: u64(0x555500),
            0x043184e8: u64(HEAP_BASE + 0x3500), HEAP_BASE + 0x3500: u64(fn_a1),
            0x04318858: u64(HEAP_BASE + 0x3510), HEAP_BASE + 0x3510: u64(fn_a2),
        }
        if p38_v:
            mem_g[p38_v + 0] = u32(sz0)
            mem_g[p38_v + 8] = u32(0x90)
            mem_g[p38_v + 0xc] = u32(offc)
        if (w8 & (1 << 9)) != 0:
            off_at = ((w8 >> 2) & 3) * 0x14 + ((w8 & 3) << 4) + (w8 & 0x30)
            mem_g[dat18 + off_at] = u8(3)
            mem_g[dat18 + off_at + 4] = f32(0.375)
        h.run_both(0x0292cd70, x_in={0: mat, 1: cmd, 2: dinfo}, mem_init=mem_g,
                   stubs=gx_stubs, label=desc)
    print(f"  [PASS] 0x0292cd70 (nn::ui2d::Material::SetupGX_full): {len(gx_cases)}/{len(gx_cases)}")

    # 60. 0x0292d010: nn::ui2d::Material::SetupBlend
    arr28 = HEAP_BASE + 0x3600
    sb_stubs = {
        0x0292d0f0: mk_log("d0f0", 3),
        0x028fb070: st_ub_cap,
    }
    for w8 in (0x00000, 0x10000, 0x20000, 0x30000):
        mem_sb = {
            mat + 0x10: u32(w8), mat + 0x20: u64(shdr), mat + 0x34: u32(0x280), mat + 0x4a: u16(4),
            shdr + 0x28: u64(arr28), arr28 + 16: u32(11),
            dinfo + 0xc8: u64(c8), c8 + 0x10: u64(arr10), c8 + 0x30: u32(0),
            arr10 + 0x00: u64(0x60000000), arr10 + 0x08: u64(0xFEDCBA98),
        }
        h.run_both(0x0292d010, x_in={0: mat, 1: cmd, 2: dinfo}, mem_init=mem_sb,
                   stubs=sb_stubs, label=f"w8_{w8:x}")
    print("  [PASS] 0x0292d010 (nn::ui2d::Material::SetupBlend): 4/4")


def test_wave_f_part1_and_draw_cold(h: Harness):
    def mk_log(tag, nargs=1, ret=None):
        def fn(ctx, addr):
            vals = tuple(ctx.get_x(i) for i in range(nargs))
            ctx.log.append((tag, ctx.get_lr(), *vals))
            if ret is not None:
                ctx.set_x(0, ret)
        return fn

    # 61. 0x02da50f0: eui::Screen::calcAnim
    scr  = HEAP_BASE + 0x1000
    vt   = HEAP_BASE + 0x1800
    o1   = HEAP_BASE + 0x1900
    o2   = HEAP_BASE + 0x1a00
    v_b0 = STUB_BASE + 0x0400
    for n_items in (0, 2):
        mem = {scr + 0x0: u64(vt), vt + 0xb0: u64(v_b0), scr + 0x21e: u8(0), scr + 0x1f4: u32(0x10)}
        head = scr + 0x1e0
        if n_items == 0:
            mem[scr + 0x1e8] = u64(head)
        else:
            mem[scr + 0x1e8] = u64(o1 + 0x10)
            mem[o1 + 0x18]   = u64(o2 + 0x10)
            mem[o2 + 0x18]   = u64(head)
        h.run_both(0x02da50f0, x_in={0: scr}, mem_init=mem,
                   check_ranges=[(scr, 0x240)],
                   stubs={0x02cf1590: mk_log("cf1590", 1), v_b0: mk_log("vb0", 1)},
                   label=f"02da50f0_n{n_items}")
    print("  [PASS] 0x02da50f0 (eui::Screen::calcAnim): 2/2")

    # 62. 0x02cf1590: eui::LayoutEx::calcAnim
    lay  = HEAP_BASE + 0x2000
    sub1 = HEAP_BASE + 0x2200
    sub2 = HEAP_BASE + 0x2300
    vt1  = HEAP_BASE + 0x2400
    v210 = STUB_BASE + 0x0410
    for n_items in (0, 2):
        mem = {lay + 0x74: u32(0x20), sub1: u64(vt1), sub2: u64(vt1), vt1 + 0x210: u64(v210)}
        head = lay + 0x60
        if n_items == 0:
            mem[lay + 0x68] = u64(head)
        else:
            e1, e2 = HEAP_BASE + 0x2700, HEAP_BASE + 0x2800
            mem[lay + 0x68] = u64(e1 + 0x20)
            mem[e1 + 0x10]  = u64(sub1)
            mem[e1 + 0x28]  = u64(e2 + 0x20)
            mem[e2 + 0x10]  = u64(sub2)
            mem[e2 + 0x28]  = u64(head)
        h.run_both(0x02cf1590, x_in={0: lay}, mem_init=mem,
                   stubs={v210: mk_log("v210", 1)}, label=f"02cf1590_n{n_items}")
    print("  [PASS] 0x02cf1590 (eui::LayoutEx::calcAnim): 2/2")

    # 63. 0x02b6b600: eui::LayoutEx::Animate
    obj    = HEAP_BASE + 0x3000
    vt_o   = HEAP_BASE + 0x3100
    vt_a   = HEAP_BASE + 0x3200
    vt_own = HEAP_BASE + 0x3300
    own    = HEAP_BASE + 0x3400
    a1     = HEAP_BASE + 0x3500
    a2     = HEAP_BASE + 0x3600
    v128   = STUB_BASE + 0x0420
    v28    = STUB_BASE + 0x0430
    v18    = STUB_BASE + 0x0440
    vc0    = STUB_BASE + 0x0450

    def st_v128(ctx, addr):
        ctx.log.append(("v128", ctx.get_lr(), ctx.get_x(0)))
        ctx.set_s_bits(0, struct.unpack("<I", struct.pack("<f", 1.5))[0])

    def st_v18(ctx, addr):
        ctx.log.append(("v18", ctx.get_lr(), ctx.get_x(0), ctx.get_s_bits(0)))

    b6_stubs = {
        v128: st_v128, v28: mk_log("v28", 1), v18: st_v18, vc0: mk_log("vc0", 2),
        0x0290fc30: mk_log("fc30", 2),
    }
    head = obj + 0x70
    b6_cases = [
        ("empty", 0, 0.0, 0, 0),
        ("active_step", 1, 1.0, 1, 0x00),
        ("stop_unlink_bit1_set", 1, 0.0, 1, 0x42),
        ("stop_bit0_set_defer", 1, 0.0, 1, 0x81),
        ("stop_bit0_clr_unlink", 1, 0.0, 0, 0x30),
        ("two_nodes_mix", 2, 1.0, 1, 0x22),
    ]
    for desc, cnt, spd1, en1, b57_1 in b6_cases:
        mem = {
            obj: u64(vt_o), vt_o + 0x128: u64(v128),
            vt_a + 0x28: u64(v28), vt_a + 0x18: u64(v18),
            own: u64(vt_own), vt_own + 0xc0: u64(vc0),
        }
        if cnt == 0:
            mem[head] = u64(head)
            mem[head + 8] = u64(head)
        elif cnt == 1:
            n1 = a1 + 0x40
            mem[head] = u64(n1); mem[head + 8] = u64(n1)
            mem[a1] = u64(vt_a); mem[a1 + 0x24] = u8(en1); mem[a1 + 0x50] = f32(spd1)
            mem[a1 + 0x57] = u8(b57_1); mem[a1 + 0x58] = u64(own)
            mem[n1] = u64(head); mem[n1 + 8] = u64(head)
        else:
            n1, n2 = a1 + 0x40, a2 + 0x40
            mem[head] = u64(n2); mem[head + 8] = u64(n1)
            mem[a1] = u64(vt_a); mem[a1 + 0x24] = u8(en1); mem[a1 + 0x50] = f32(spd1)
            mem[a1 + 0x57] = u8(0x00); mem[a1 + 0x58] = u64(own)
            mem[n1] = u64(head); mem[n1 + 8] = u64(n2)
            mem[a2] = u64(vt_a); mem[a2 + 0x24] = u8(0); mem[a2 + 0x50] = f32(0.0)
            mem[a2 + 0x57] = u8(b57_1); mem[a2 + 0x58] = u64(own)
            mem[n2] = u64(n1); mem[n2 + 8] = u64(head)
        h.run_both(0x02b6b600, x_in={0: obj}, mem_init=mem,
                   check_ranges=[(obj, 0x100), (a1, 0x80), (a2, 0x80)],
                   stubs=b6_stubs, label=desc)
    print(f"  [PASS] 0x02b6b600 (eui::LayoutEx::Animate): {len(b6_cases)}/{len(b6_cases)}")

    # 64. 0x02cf1860: eui::LayoutEx::getAnimStep
    p20 = HEAP_BASE + 0x3800
    for a, b in ((1.0, 2.0), (-0.5, 3.25), (0.0, -0.0), (1e-20, 1e20)):
        mem = {obj + 0x20: u64(p20), p20 + 0x408: f32(a), obj + 0x100: f32(b)}
        h.run_both(0x02cf1860, x_in={0: obj}, mem_init=mem, check_v0=True, label=f"step_{a}_{b}")
    print("  [PASS] 0x02cf1860 (eui::LayoutEx::getAnimStep): 4/4")

    # 65. 0x02910ad0: nn::ui2d::AnimTransformBasic::Animate
    at   = HEAP_BASE + 0x4000
    vt_t = HEAP_BASE + 0x4100
    arr  = HEAP_BASE + 0x4200
    v98, va0, va8, vb0 = STUB_BASE + 0x0460, STUB_BASE + 0x0470, STUB_BASE + 0x0480, STUB_BASE + 0x0490
    at_stubs = {v98: mk_log("v98", 3), va0: mk_log("va0", 3), va8: mk_log("va8", 3), vb0: mk_log("vb0", 3)}
    for en, kinds in ((0, [0]), (1, []), (1, [0, 1, 2, 3, 4, 5, 255])):
        mem = {
            at: u64(vt_t), at + 0x24: u8(en), at + 0x30: u64(arr), at + 0x38: u16(len(kinds)),
            vt_t + 0x98: u64(v98), vt_t + 0xa0: u64(va0), vt_t + 0xa8: u64(va8), vt_t + 0xb0: u64(vb0),
        }
        for i, k in enumerate(kinds):
            tgt = HEAP_BASE + 0x4400 + i * 0x40
            mem[arr + i * 16]     = u64(0x6600000 + i * 0x10)
            mem[arr + i * 16 + 8] = u64(tgt)
            mem[tgt + 0x1d]       = u8(k)
        h.run_both(0x02910ad0, x_in={0: at}, mem_init=mem, stubs=at_stubs, label=f"en{en}_n{len(kinds)}")
    print("  [PASS] 0x02910ad0 (nn::ui2d::AnimTransformBasic::Animate): 3/3")

    # 66. 0x02b69d50: eui::Animator::updateFrame
    anim   = HEAP_BASE + 0x5000
    p58    = HEAP_BASE + 0x5100
    p88    = HEAP_BASE + 0x5200
    vt_88  = HEAP_BASE + 0x5300
    p20_88 = HEAP_BASE + 0x5400
    p60    = HEAP_BASE + 0x5500
    res60  = HEAP_BASE + 0x5600
    v60    = STUB_BASE + 0x04a0
    v90    = STUB_BASE + 0x04b0

    def mk_fc10(val):
        def fn(ctx, addr):
            ctx.log.append(("fc10", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, val)
        return fn

    def st_cb_d00(ctx, addr):
        f_ptr = ctx.get_x(1)
        fv = struct.unpack("<f", ctx.rd(f_ptr, 4))[0]
        ctx.log.append(("d00", ctx.get_lr(), ctx.get_x(0), struct.unpack("<I", struct.pack("<f", fv))[0],
                        ctx.get_x(2), ctx.get_x(3)))
        ctx.wr(f_ptr, f32(fv + 0.25))

    upd_cases = [
        ("spd_zero",       0.0,  1.0,  5.0, 0, 0x45, 30, 0, 0),
        ("pos_mid",        1.0,  1.5, 10.0, 0, 0x03, 30, 0, 0),
        ("pos_m0_nocmd",   2.0,  5.0, 25.0, 0, 0x00, 30, 0, 0),
        ("pos_m0_cmd_hit", 2.0,  5.0, 25.0, 0, 0x40, 30, res60, 0),
        ("pos_m0_cmd_skp", 2.0,  5.0, 25.0, 0, 0x40, 30, res60, 1),
        ("pos_m1_loop",    2.0,  5.0, 25.0, 1, 0x00, 30, 0, 0),
        ("pos_m1_cb",      2.0,  5.0, 25.0, 1, 0x80, 30, 0, 0),
        ("pos_m2_ping",    2.0,  5.0, 25.0, 2, 0x00, 30, 0, 0),
        ("pos_m3_other",   2.0,  5.0, 25.0, 3, 0x00, 30, 0, 0),
        ("neg_mid",       -1.0,  1.5, 10.0, 0, 0x00, 30, 0, 0),
        ("neg_m0_nocmd",  -2.0,  5.0,  5.0, 0, 0x00, 30, 0, 0),
        ("neg_m0_cmd",    -2.0,  5.0,  5.0, 0, 0x40, 30, res60, 0),
        ("neg_m1_loop",   -2.0,  5.0,  5.0, 1, 0x00, 30, 0, 0),
        ("neg_m2_ping",   -2.0,  5.0,  5.0, 2, 0x20, 30, 0, 0),
    ]
    for desc, spd, delta, cur_f, mode, b57, maxf, res_p, res_a in upd_cases:
        mem = {
            anim + 0x20: f32(cur_f), anim + 0x50: f32(spd), anim + 0x56: u8(mode),
            anim + 0x57: u8(b57), anim + 0x58: u64(p58), anim + 0x60: u64(p60),
            p58 + 0x88: u64(p88), p88: u64(vt_88), p88 + 0x20: u64(p20_88),
            p20_88 + 0x400: u64(HEAP_BASE + 0x5700),
            vt_88 + 0x60: u64(v60), vt_88 + 0x90: u64(v90),
            p60 + 0x14: u32(0x100 if res_p else 0),
            res60 + 4: u32(0x20), res60 + 8: u16(7), res60 + 0xa: u8(res_a),
        }
        stubs = {
            0x0290fc10: mk_fc10(maxf),
            0x02b5cd70: mk_log("cd70", 2, ret=res_p),
            0x02b78d00: st_cb_d00,
            v60: mk_log("v60", 3),
            v90: mk_log("v90", 5),
        }
        h.run_both(0x02b69d50, x_in={0: anim}, s_in={0: struct.unpack("<I", struct.pack("<f", delta))[0]},
                   mem_init=mem, check_ranges=[(anim, 0x80)], stubs=stubs, label=desc)
    print(f"  [PASS] 0x02b69d50 (eui::Animator::updateFrame): {len(upd_cases)}/{len(upd_cases)}")

    # 67. 0x0266ed00: vt[+0x118] tail thunk
    v118 = STUB_BASE + 0x04c0
    h.run_both(0x0266ed00, x_in={0: scr},
               mem_init={scr: u64(vt), vt + 0x118: u64(v118)},
               stubs={v118: mk_log("v118", 1)}, label="thunk")
    print("  [PASS] 0x0266ed00 (vt[+0x118] tail thunk): 1/1")

    # 68. 0x02145260: Screen RTTI check + tailcall 0x02308160
    s_obj   = HEAP_BASE + 0x6000
    s_3f8   = HEAP_BASE + 0x6800
    s_tgt   = HEAP_BASE + 0x6900
    s_tvt   = HEAP_BASE + 0x6a00
    g_guard = HEAP_BASE + 0x6b00
    g_dst   = HEAP_BASE + 0x6b20
    v_rtti  = STUB_BASE + 0x04d0
    for desc, f569, gval, acq, tgt_p, rtti_ret in (
        ("flag0",          0, 1, 0, s_tgt, 1),
        ("guard1_null",    1, 1, 0, 0,     1),
        ("guard1_rtti0",   1, 1, 0, s_tgt, 0),
        ("guard1_rtti1",   1, 1, 0, s_tgt, 1),
        ("guard0_acq1",    1, 0, 1, s_tgt, 1),
        ("guard0_acq0",    1, 0, 0, s_tgt, 0),
    ):
        mem = {
            s_obj + 0x569: u8(f569), s_obj + 0x3f8: u64(s_3f8), s_3f8: u64(tgt_p),
            s_tgt: u64(s_tvt), s_tvt: u64(v_rtti),
            0x04303708: u64(g_guard), g_guard: u8(gval),
            0x04303628: u64(0x04100000), 0x04303710: u64(g_dst),
        }
        stubs = {
            0x0320e3e0: mk_log("ga", 1, ret=acq),
            0x0320e3f0: mk_log("gr", 1),
            v_rtti:     mk_log("rtti", 2, ret=rtti_ret),
            0x02308160: mk_log("308160", 1),
        }
        h.run_both(0x02145260, x_in={0: s_obj}, mem_init=mem,
                   check_ranges=[(g_dst, 16)], stubs=stubs, label=desc)
    print("  [PASS] 0x02145260 (Screen RTTI + tailcall 0x02308160): 6/6")

    # 69. 0x02308160: Screen sound/state update
    o240  = HEAP_BASE + 0x7000
    vt240 = HEAP_BASE + 0x7100
    vt18  = HEAP_BASE + 0x7200
    v_20  = STUB_BASE + 0x04e0
    v_2b0 = STUB_BASE + 0x04f0

    def st_v2b0(ctx, addr):
        sp_p = ctx.get_x(0)
        ctx.log.append(("v2b0", ctx.get_lr(), ctx.get_x(1),
                        struct.unpack("<QI", ctx.rd(sp_p, 12))))
        ctx.wr(sp_p, struct.pack("<II", 0x11223344, 0x55667788))

    def st_2566b30(ctx, addr):
        p2 = ctx.get_x(2)
        ctx.log.append(("b30", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1),
                        struct.unpack("<II", ctx.rd(p2, 8))))

    for desc, p240_v, p8_v, r1, r2 in (
        ("null_240", 0,    0,       0, 0),
        ("null_p8",  o240, 0,       0, 0),
        ("r1_true",  o240, 0x65000, 1, 0),
        ("r2_true",  o240, 0x65000, 0, 1),
        ("full",     o240, 0x65000, 0, 0),
    ):
        mem = {
            s_obj + 0x240: u64(p240_v),
            o240: u64(vt240), o240 + 8: u64(p8_v), o240 + 0x18: u64(vt18),
            vt240 + 0x20: u64(v_20), vt18 + 0x2b0: u64(v_2b0),
            0x042f51d8: u64(0x04200000),
        }
        stubs = {
            0x02db07b0: mk_log("7b0", 1, ret=r1),
            0x02db07d0: mk_log("7d0", 1, ret=r2),
            v_20:       mk_log("v20", 2),
            v_2b0:      st_v2b0,
            0x02565eb0: mk_log("eb0", 0, ret=0x06550000),
            0x02566b30: st_2566b30,
        }
        h.run_both(0x02308160, x_in={0: s_obj}, mem_init=mem, stubs=stubs, label=desc)
    print("  [PASS] 0x02308160 (Screen sound/state update): 5/5")

    # 70. 0x02da51f0: eui::Screen::calcParts
    for n_items in (0, 2):
        mem = {scr + 0x1dc: u32(0x18)}
        head = scr + 0x1c8
        if n_items == 0:
            mem[scr + 0x1d0] = u64(head)
        else:
            mem[scr + 0x1d0] = u64(o1 + 0x18)
            mem[o1 + 0x20]   = u64(o2 + 0x18)
            mem[o2 + 0x20]   = u64(head)
        h.run_both(0x02da51f0, x_in={0: scr}, mem_init=mem,
                   stubs={0x02cb0850: mk_log("cb0850", 1)}, label=f"n{n_items}")
    print("  [PASS] 0x02da51f0 (eui::Screen::calcParts): 2/2")

    # 71. 0x02cb0850: eui::Parts::calcRecursive (real recursive execution, no self-stub!)
    pts = HEAP_BASE + 0x8000
    c1  = HEAP_BASE + 0x8300
    c2  = HEAP_BASE + 0x8500
    c3  = HEAP_BASE + 0x8800
    mem_p = {
        pts + 0x198: u64(c1 + 0x10), pts + 0x1a4: u32(0x10),
        c1 + 0x18:   u64(pts + 0x190),
        pts + 0x40:  u64(c2 + 0x20), pts + 0x4c:  u32(0x20),
        c2 + 0x28:   u64(pts + 0x38),
        c2 + 0x198:  u64(c3 + 0x10), c2 + 0x1a4:  u32(0x10),
        c3 + 0x18:   u64(c2 + 0x190),
        c2 + 0x40:   u64(c2 + 0x38),
    }
    h.run_both(0x02cb0850, x_in={0: pts}, mem_init=mem_p,
               stubs={0x02ef3270: mk_log("ef3270", 1),
                      0x02cb0850: lambda ctx, addr: None},
               recursive_stub=True, label="both_lists")
    h.run_both(0x02cb0850, x_in={0: pts},
               mem_init={pts + 0x198: u64(pts + 0x190), pts + 0x40: u64(pts + 0x38)},
               stubs={0x02ef3270: mk_log("ef3270", 1),
                      0x02cb0850: lambda ctx, addr: None},
               recursive_stub=True, label="empty")
    print("  [PASS] 0x02cb0850 (eui::Parts::calcRecursive): 2/2")

    # 72. 0x0292d0f0: nn::ui2d::Material::SetupBlend tail
    mat   = HEAP_BASE + 0x9000
    cmd   = HEAP_BASE + 0x9100
    dinfo = HEAP_BASE + 0x9200
    c8    = HEAP_BASE + 0x9300
    arr10 = HEAP_BASE + 0x9400
    shdr  = HEAP_BASE + 0x9500
    arr28 = HEAP_BASE + 0x9600
    p38   = HEAP_BASE + 0x9700
    dat18 = HEAP_BASE + 0x9800

    def st_ub_cap(ctx, addr):
        p3 = ctx.get_x(3)
        q0, q1 = struct.unpack("<QQ", ctx.rd(p3, 16))
        ctx.log.append(("ub", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), q0, q1, ctx.get_x(4)))

    d0f0_cases = [
        ("ntex0_p38null", 0, 0, 0x00000, -1),
        ("ntex1_nohit",   p38, 1, 0x00000, -1),
        ("ntex1_hit0",    p38, 1, 0x33fff, 0),
        ("ntex2_hit1",    p38, 2, 0x15555, 1),
        ("ntex3_hit2",    p38, 3, 0x2aaaa, 2),
        ("ntex3_nohit",   p38, 3, 0x3ffff, -1),
    ]
    for desc, p38_v, ntex, w10, hit_idx in d0f0_cases:
        mem = {
            mat + 0x10: u32(w10), mat + 0x14: u32(ntex), mat + 0x18: u64(dat18),
            mat + 0x20: u64(shdr), mat + 0x34: u32(0x280), mat + 0x38: u64(p38_v), mat + 0x4a: u16(2),
            shdr + 0x28: u64(arr28), arr28 + 8: u32(5),
            dinfo + 0xc8: u64(c8), c8 + 0x10: u64(arr10), c8 + 0x30: u32(1),
            arr10 + 0x10: u64(0x61000000), arr10 + 0x18: u64(0xCAFEBABE),
        }
        if p38_v:
            mem[p38_v + 4] = u32(0x30)
        x12 = (w10 & 3) << 4
        x11 = (w10 >> 2) & 3
        x13 = dat18 + x11 * 0x14 + x12
        for k in range(3):
            mem[x13 + 0x01 + k * 0x10] = u8(7 if k == hit_idx else 2)
        if hit_idx >= 0:
            w12 = (x12 + (w10 & 0x30)) | ((w10 >> 6) & 8)
            w13 = ((w10 >> 4) & 0x1c) + ((w10 >> 8) & 0xc) + ((w10 >> 12) & 8) + ((w10 >> 13) & 0x60)
            w13 += ((w10 >> 12) & 1) * 0xc + ((w10 >> 16) & 1) * 0x1c + ((w10 >> 12) & 0x10) * ((w10 >> 6) & 7)
            w10_r = ((w10 >> 17) & 1) * 0x74 + w13 + w12
            w11_r = ((w10 >> 13) & 3) + x11
            off9 = (w11_r * 0x14 + w10_r) & 0xffffffff
            mem[dat18 + off9]     = u64(0x500)
            mem[dat18 + off9 + 8] = u32(13)
        h.run_both(0x0292d0f0, x_in={0: mat, 1: cmd, 2: dinfo}, mem_init=mem,
                   stubs={0x028fb070: st_ub_cap}, label=desc)
    print(f"  [PASS] 0x0292d0f0 (nn::ui2d::Material::SetupBlend tail): {len(d0f0_cases)}/{len(d0f0_cases)}")

    # 73 & 74. 0x02916eb0 & 0x02916ec0
    h.run_both(0x02916eb0, x_in={0: dinfo}, mem_init={dinfo + 0xe8: u64(0x06543210)}, check_x0=True, label="eb0")
    h.run_both(0x02916ec0, x_in={0: dinfo}, mem_init={dinfo + 0xf0: u64(0x06543220)}, check_x0=True, label="ec0")
    print("  [PASS] 0x02916eb0 & 0x02916ec0 (Capture tex/sampler getters): 2/2")

    # 75. 0x02b61fe0: eui::LayoutEx::draw end cleanup
    di2 = HEAP_BASE + 0xa000
    n1  = HEAP_BASE + 0xa300
    n2  = HEAP_BASE + 0xa500
    hd2 = di2 + 0x1a8
    h.run_both(0x02b61fe0, x_in={0: di2}, mem_init={hd2: u64(hd2), hd2 + 8: u64(hd2)},
               check_ranges=[(hd2, 16)],
               stubs={0x02b62820: mk_log("2820", 1)}, label="empty")
    h.run_both(0x02b61fe0, x_in={0: di2},
               mem_init={hd2: u64(n2), hd2 + 8: u64(n1), n1: u64(hd2), n1 + 8: u64(n2), n2: u64(n1), n2 + 8: u64(hd2)},
               check_ranges=[(hd2, 16), (n1, 16), (n2, 16)],
               stubs={0x02b62820: mk_log("2820", 1)}, label="two_nodes")
    print("  [PASS] 0x02b61fe0 (eui::LayoutEx::draw end cleanup): 2/2")

    # 76. 0x02b62820: eui::LayoutEx::draw end item release
    it  = HEAP_BASE + 0xb000
    f8  = HEAP_BASE + 0xb200
    mgr = HEAP_BASE + 0xb800
    for desc, f8_v, f570_v in (("null_f8", 0, 0), ("f570_zero", f8, 0), ("f570_nz", f8, 0x06600000)):
        mem = {
            it + 0xf8: u64(f8_v), it + 0x118: u64(0x06612340),
            f8 + 0x570: u64(f570_v),
            0x042e70c0: u64(mgr), mgr: u64(0x06700000),
        }
        h.run_both(0x02b62820, x_in={0: it}, mem_init=mem,
                   check_ranges=[(it + 0x110, 16)],
                   stubs={0x02a44cc0: mk_log("cc0", 1), 0x02a08b80: mk_log("b80", 2)}, label=desc)
    print("  [PASS] 0x02b62820 (eui::LayoutEx::draw end item release): 3/3")


def test_wave_f_part2_layout_pic_win(h: Harness):
    rng = random.Random(0xF5B2026)

    def mk_log(tag, nargs=1, ret=None, ret_s0=None, ret_s1=None):
        def fn(ctx, addr):
            vals = tuple(ctx.get_x(i) for i in range(nargs))
            ctx.log.append((tag, ctx.get_lr(), *vals))
            if ret is not None:
                ctx.set_x(0, ret)
            if ret_s0 is not None:
                ctx.set_s_bits(0, f32_bits(ret_s0))
            if ret_s1 is not None:
                ctx.set_s_bits(1, f32_bits(ret_s1))
        return fn

    # 77. 0x02da5170: eui::Screen::calcLayout
    scr = HEAP_BASE + 0x1000
    o1  = HEAP_BASE + 0x1400
    o2  = HEAP_BASE + 0x1500
    for n_items in (0, 2):
        mem = {scr + 0x218: u32(7), scr + 0x21d: u8(1), scr + 0x1f4: u32(0x18)}
        head = scr + 0x1e0
        if n_items == 0:
            mem[scr + 0x1e8] = u64(head)
        else:
            mem[scr + 0x1e8] = u64(o1 + 0x18)
            mem[o1 + 0x20]   = u64(o2 + 0x18)
            mem[o2 + 0x20]   = u64(head)
        h.run_both(0x02da5170, x_in={0: scr}, mem_init=mem,
                   check_ranges=[(scr + 0x218, 16)],
                   stubs={0x02cf1600: mk_log("cf1600", 3)},
                   label=f"n{n_items}")
    print("  [PASS] 0x02da5170 (eui::Screen::calcLayout): 2/2")

    # 78. 0x02cf1600: eui::LayoutEx::calcLayout
    lex     = HEAP_BASE + 0x1800
    di      = HEAP_BASE + 0x1900
    mgr     = HEAP_BASE + 0x1c00
    vt_mgr  = HEAP_BASE + 0x1d00
    eui_p   = HEAP_BASE + 0x1e00
    glob_b  = HEAP_BASE + 0x2300
    mtx64   = HEAP_BASE + 0x2600
    mtx48   = HEAP_BASE + 0x2680
    lay1    = HEAP_BASE + 0x2700
    lay2    = HEAP_BASE + 0x2780
    vt_lay  = HEAP_BASE + 0x2800
    e1, e2  = HEAP_BASE + 0x2900, HEAP_BASE + 0x2980
    v108    = STUB_BASE + 0x0500
    v110    = STUB_BASE + 0x0510
    va8     = STUB_BASE + 0x0520
    got_a60 = h.rd_clean64(0x042d0a60)
    got_9d8 = h.rd_clean64(0x042e79d8)
    got_c80 = h.rd_clean64(0x042d0c80)

    for desc, x21_ret, b242, n_lay, w2_in in (
        ("null_x21_empty", 0,                 0, 0, 0),
        ("b242_3_two",     HEAP_BASE + 0x2a00, 3, 2, 0),
        ("b242_1_one_f1",  HEAP_BASE + 0x2a00, 1, 1, 1),
    ):
        mem = {
            lex + 0x28: u64(di), lex + 0x74: u32(0x20),
            got_a60: u64(mgr), mgr: u64(vt_mgr),
            vt_mgr + 0x108: u64(v108), vt_mgr + 0x110: u64(v110),
            got_9d8: u64(glob_b), glob_b + 0x242: u8(b242),
            got_c80: u64(eui_p), eui_p + 0x430: u64(HEAP_BASE + 0x2b00),
            mtx64: bytes(range(64)),
            mtx48: bytes(range(100, 148)),
            lay1: u64(vt_lay), lay2: u64(vt_lay), vt_lay + 0xa8: u64(va8),
        }
        head = lex + 0x60
        if n_lay == 0:
            mem[lex + 0x68] = u64(head)
        elif n_lay == 1:
            mem[lex + 0x68] = u64(e1 + 0x20)
            mem[e1 + 0x18]  = u64(lay1)
            mem[e1 + 0x28]  = u64(head)
        else:
            mem[lex + 0x68] = u64(e1 + 0x20)
            mem[e1 + 0x18]  = u64(lay1)
            mem[e1 + 0x28]  = u64(e2 + 0x20)
            mem[e2 + 0x18]  = u64(lay2)
            mem[e2 + 0x28]  = u64(head)
        stubs = {
            0x02efde80: mk_log("fde80", 1, ret=x21_ret),
            v108:       mk_log("v108", 2, ret=mtx64),
            v110:       mk_log("v110", 2, ret=mtx48),
            0x02916d20: mk_log("16d20", 2),
            0x02dd44a0: mk_log("d44a0", 1, ret=HEAP_BASE + 0x2b80),
            0x02b74000: mk_log("74000", 2),
            va8:        mk_log("va8", 3),
        }
        h.run_both(0x02cf1600, x_in={0: lex, 1: 4, 2: w2_in}, mem_init=mem,
                   check_ranges=[(di, 0x100)], stubs=stubs, label=desc)
    print("  [PASS] 0x02cf1600 (eui::LayoutEx::calcLayout): 3/3")

    # 79. 0x0292ca00: nn::ui2d::Material::ReserveConstantBuffer
    mat   = HEAP_BASE + 0x3000
    gr    = HEAP_BASE + 0x3100
    c8    = HEAP_BASE + 0x3200
    atom  = HEAP_BASE + 0x3300
    p38   = HEAP_BASE + 0x3400
    dat18 = HEAP_BASE + 0x3500
    ca00_cases = [
        ("nonatom_p38null_b16",  0, 0x10000, 0,   0, 0,    -1),
        ("atom_p38null_b17",     1, 0x20000, 0,   0, 0,    -1),
        ("nonatom_p38_ext0",     0, 0x00000, p38, 0, 1,    -1),
        ("atom_p38_extnz_hit0",  1, 0x33fff, p38, 0x50, 1,  0),
        ("nonatom_ntex2_hit1",   0, 0x15555, p38, 0x30, 2,  1),
        ("atom_ntex3_hit2",      1, 0x2aaaa, 0,   0,    3,  2),
        ("nonatom_ntex3_miss",   0, 0x00000, p38, 0x10, 3, -1),
    ]
    for desc, is_at, w10, p38_v, ext_sz, ntex, hit_i in ca00_cases:
        mem = {
            mat + 0x10: u32(w10), mat + 0x14: u32(ntex), mat + 0x18: u64(dat18),
            mat + 0x30: u32(0), mat + 0x34: u32(0), mat + 0x38: u64(p38_v),
            di + 0xb8: u64(gr), di + 0xc8: u64(c8),
            gr + 0x68: u64(0x100),
            c8 + 0x00: u8(is_at),
            c8 + 0x40: u64(atom if is_at else 0x400),
            atom: u64(0x800),
            dat18: b"\x00" * 0x400,
        }
        if p38_v:
            mem[p38_v + 0] = u32(0x40)
            mem[p38_v + 4] = u32(0x60)
            mem[p38_v + 8] = u32(ext_sz)
            mem[p38_v + 0xc] = u32(0)
        x13 = (w10 & 3) << 4
        x14 = (w10 >> 2) & 3
        ptr = dat18 + x14 * 0x14 + x13
        for k in range(3):
            mem[ptr + 0x01 + k * 0x10] = u8(7 if k == hit_i else 2)
        h.run_both(0x0292ca00, x_in={0: mat, 1: di}, mem_init=mem,
                   check_ranges=[(mat, 0x48), (c8 + 0x40, 8), (atom, 8), (p38, 0x10), (dat18, 0x400)],
                   label=desc)
    print(f"  [PASS] 0x0292ca00 (nn::ui2d::Material::ReserveConstantBuffer): {len(ca00_cases)}/{len(ca00_cases)}")

    # 80. 0x029288f0: nn::ui2d::Material::SetupBlendStateCache
    got_e58 = h.rd_clean64(0x04318e58)
    for desc, p40_v, w9 in (
        ("cached",   0x06540000, 0),
        ("default",  0,          0x0000),
        ("w8_400",   0,          0x043f),
        ("w8_800",   0,          0x082a),
    ):
        mem = {
            mat + 0x10: u32(w9), mat + 0x18: u64(dat18), mat + 0x40: u64(p40_v),
            di + 0xb8: u64(gr), got_e58: u32(13),
        }
        stubs = {
            0x02917fa0: mk_log("17fa0", 2, ret=7),
            0x02917f90: mk_log("17f90", 2, ret=0x06677880),
        }
        h.run_both(0x029288f0, x_in={0: mat, 1: di}, mem_init=mem,
                   check_ranges=[(mat + 0x40, 8)], stubs=stubs, label=desc)
    print("  [PASS] 0x029288f0 (nn::ui2d::Material::SetupBlendStateCache): 4/4")

    # 81. 0x02930350: nn::ui2d::Pane::CalcCaptureOrthoMtx
    pane = HEAP_BASE + 0x4000
    dst  = HEAP_BASE + 0x4200
    n81 = 0
    for hx in range(4):
        for vy_s in range(4):
            b5b = hx | (vy_s << 2)
            mem = {
                pane + 0x50: f32(rng.uniform(10.0, 500.0)),
                pane + 0x54: f32(rng.uniform(10.0, 500.0)),
                pane + 0x5b: u8(b5b),
                dst: b"\xAA" * 0x40,
            }
            h.run_both(0x02930350, x_in={0: pane, 1: dst}, mem_init=mem,
                       check_ranges=[(dst, 0x40)], label=f"b5b_{b5b:x}")
            n81 += 1
    print(f"  [PASS] 0x02930350 (nn::ui2d::Pane::CalcCaptureOrthoMtx): {n81}/{n81}")

    # 82. 0x02930430: nn::ui2d::Pane::SetupCaptureConstantBuffers
    vt_p  = HEAP_BASE + 0x4300
    v50   = STUB_BASE + 0x0530
    v58   = STUB_BASE + 0x0540
    cb0   = HEAP_BASE + 0x4400
    cb1   = HEAP_BASE + 0x4600
    base8 = HEAP_BASE + 0x4800
    cap_o = HEAP_BASE + 0x4a00
    cp58  = HEAP_BASE + 0x4b00
    cp8   = HEAP_BASE + 0x4b80

    def st_3f010(ctx, addr):
        ctx.log.append(("3f010", ctx.get_lr(), ctx.get_x(1)))
        ctx.wr(ctx.get_x(0), bytes(range(0x30, 0x60)))

    for desc, w22_r, b5b, b62, p58_v, p58_b8, o98, p8_v, p8_b4, o54 in (
        ("zero_mats",  0, 0x00, 0, 0,    0,    1, 0,   0, 1),
        ("2mats_nocl", 2, 0x0a, 0, 0,    0,    1, 0,   0, 1),
        ("2mats_fa",   2, 0x00, 2, cp58, 0x20, 0, 0,   0, 1),
        ("2mats_fb",   2, 0x05, 2, cp58, 0x00, 1, cp8, 2, 0),
        ("2mats_none", 2, 0x08, 2, cp58, 0x20, 1, cp8, 2, 1),
    ):
        w10_o = 0x20
        x12_b = base8 + 0xc
        w12_raw = 0x40
        w9_raw  = 0x80
        mem = {
            pane: u64(vt_p), vt_p + 0x50: u64(v50), vt_p + 0x58: u64(v58),
            pane + 0x50: f32(128.0), pane + 0x54: f32(64.0),
            pane + 0x5b: u8(b5b), pane + 0x62: u8(b62), pane + 0xa8: u64(base8),
            base8 + 0x10: u32(w10_o),
            x12_b + (w10_o + 4): u32(w12_raw),
            base8 + (w12_raw + w10_o) + 0x18: i8(2),
            x12_b + (w10_o + 4) + 8: u32(w9_raw),
            base8 + (w9_raw + w10_o) + 0x14: u64(cap_o),
            cap_o + 0x58: u64(p58_v), cap_o + 0x98: u8(o98),
            cap_o + 0x08: u64(p8_v),  cap_o + 0x54: u8(o54),
            cp58 + 8: u8(p58_b8), cp8 + 4: u8(p8_b4),
            cb0: b"\x00" * 0x100, cb1: b"\x00" * 0x100,
        }
        stubs = {
            0x0293f010: st_3f010,
            v50: mk_log("v50", 1, ret=w22_r),
            v58: lambda ctx, a: (ctx.log.append(("v58", ctx.get_x(0), ctx.get_x(1))),
                                 ctx.set_x(0, mat + ctx.get_x(1) * 0x40)),
            0x0292a1a0: lambda ctx, a: (ctx.log.append(("a1a0", ctx.get_x(0), ctx.get_x(1))),
                                        ctx.set_x(0, cb0 if ctx.get_x(0) == mat else cb1)),
        }
        h.run_both(0x02930430, x_in={0: pane, 1: di}, mem_init=mem,
                   check_ranges=[(cb0, 0x100), (cb1, 0x100)], stubs=stubs, label=desc)
    print("  [PASS] 0x02930430 (nn::ui2d::Pane::SetupCaptureConstantBuffers): 5/5")

    # 83. 0x02935c10: nn::ui2d::Picture::UploadShapeBuffers
    mesh = HEAP_BASE + 0x5000
    shp  = HEAP_BASE + 0x5100
    for desc, is_at, base38 in (
        ("nonatom_null", 0, 0),
        ("nonatom_copy", 0, HEAP_BASE + 0x5400),
        ("atom_copy",    1, HEAP_BASE + 0x5400),
    ):
        mem = {
            pane + 0xf8: u64(mesh), mesh + 0x18: u64(shp),
            di + 0xb8: u64(gr), di + 0xc8: u64(c8),
            gr + 0x70: u64(0x40), gr + 0x78: u64(0x20),
            c8 + 0x00: u8(is_at), c8 + 0x18: u64(0x2000), c8 + 0x38: u64(base38),
            c8 + 0x48: u64(atom if is_at else 0x100),
            atom: u64(0x200),
        }
        stubs = {
            0x02967010: mk_log("7010", 1, ret=0x54),
            0x02966fd0: mk_log("6fd0", 1, ret=HEAP_BASE + 0x5200),
            0x02967020: mk_log("7020", 1, ret=0x28),
            0x02966fc0: mk_log("6fc0", 1, ret=HEAP_BASE + 0x5300),
            0x0320e430: mk_log("memcpy", 3),
        }
        h.run_both(0x02935c10, x_in={0: pane, 1: di}, mem_init=mem,
                   check_ranges=[(mesh, 0x20), (c8 + 0x48, 8), (atom, 8)],
                   stubs=stubs, label=desc)
    print("  [PASS] 0x02935c10 (nn::ui2d::Picture::UploadShapeBuffers): 3/3")

    # 84. 0x02935d90: nn::ui2d::Picture::SetupDropShadowShader
    x21_d = HEAP_BASE + 0x5800
    x22_d = HEAP_BASE + 0x5a00
    cb_b  = HEAP_BASE + 0x5c00
    pi_va  = HEAP_BASE + 0x5e00
    deg_va = HEAP_BASE + 0x5e08

    def st_3f290(ctx, addr):
        p = ctx.get_x(0)
        v = struct.unpack("<f", ctx.rd(p, 4))[0]
        lo = struct.unpack("<f", struct.pack("<I", ctx.get_s_bits(0)))[0]
        hi = struct.unpack("<f", struct.pack("<I", ctx.get_s_bits(1)))[0]
        ctx.log.append(("3f290", ctx.get_lr(), f32_bits(v), f32_bits(lo), f32_bits(hi)))
        v = max(lo, min(hi, v))
        ctx.wr(p, f32(v))

    for desc, x22_r, base38, flg4, zero_mtx in (
        ("x22_null",    0,     cb_b, 0x17, True),
        ("base_null",   x22_d, 0,    0x10, True),
        ("all_off",     x22_d, cb_b, 0x00, True),
        ("b0_zero_mtx", x22_d, cb_b, 0x01, True),
        ("b0_nz_mtx",   x22_d, cb_b, 0x01, False),
        ("b1_only",     x22_d, cb_b, 0x02, True),
        ("all_on",      x22_d, cb_b, 0x17, False),
    ):
        mem = {
            pane + 0x50: f32(200.0), pane + 0x54: f32(100.0),
            pane + 0x74: f32(0.0 if zero_mtx else 0.5),
            pane + 0x78: f32(0.0), pane + 0x80: f32(0.0),
            pane + 0x88: f32(0.0), pane + 0x90: f32(0.0), pane + 0x94: f32(0.0),
            di + 0xc8: u64(c8), c8 + 0x38: u64(base38),
            x22_d + 8: u32(0x20),
            x21_d + 4: u8(flg4), x21_d + 5: u8(2), x21_d + 6: u8(1), x21_d + 7: u8(2), x21_d + 8: u8(3),
            x21_d + 0x3c: f32(4.0),
            x21_d + 0x40: b"".join(f32(v) for v in (255.0, 128.0, 64.0, 200.0)),
            x21_d + 0x50: b"".join(f32(v) for v in (10.0, 20.0, 30.0, 255.0)),
            x21_d + 0x60: f32(45.0), x21_d + 0x64: f32(12.5), x21_d + 0x68: f32(8.0),
            x21_d + 0x6c: b"".join(f32(v) for v in (50.0, 100.0, 150.0, 220.0)),
            0x04317890: u64(pi_va), 0x043178e0: u64(deg_va),
            pi_va: f32(3.14159265), deg_va: f32(180.0),
            cb_b: b"\xCC" * 0x120,
        }
        stubs = {
            0x0292df90: mk_log("df90", 2, ret=x21_d),
            0x0292e210: mk_log("e210", 2, ret=x22_r),
            0x029360c0: mk_log("60c0", 3, ret_s0=2.5),
            0x0293f290: st_3f290,
            0x0320e590: lambda ctx, a: (ctx.log.append(("cos", ctx.get_s_bits(0))), ctx.set_s_bits(0, f32_bits(0.70710677))),
            0x0320e580: lambda ctx, a: (ctx.log.append(("sin", ctx.get_s_bits(0))), ctx.set_s_bits(0, f32_bits(0.70710677))),
            0x029365e0: mk_log("65e0", 3),
            0x02936830: mk_log("6830", 4),
        }
        h.run_both(0x02935d90, x_in={0: pane, 1: di}, mem_init=mem,
                   check_ranges=[(cb_b, 0x120)], stubs=stubs, label=desc)
    print("  [PASS] 0x02935d90 (nn::ui2d::Picture::SetupDropShadowShader): 7/7")

    # 85. 0x02935620: nn::ui2d::Picture::Calculate
    pic   = HEAP_BASE + 0x6000
    vt_pc = HEAP_BASE + 0x6100
    vt_m  = HEAP_BASE + 0x6180
    ext21 = HEAP_BASE + 0x6200
    cb_v  = HEAP_BASE + 0x6400
    vb8   = STUB_BASE + 0x0550
    vm20  = STUB_BASE + 0x0560
    hook  = STUB_BASE + 0x0570

    def st_vm20(ctx, addr):
        sp_u16 = struct.unpack("<H", ctx.rd(ctx.get_sp(), 2))[0]
        ctx.log.append(("vm20", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2),
                        ctx.get_x(3), ctx.get_x(4), ctx.get_x(5), ctx.get_x(6), ctx.get_x(7), sp_u16))
    def st_165e0(ctx, addr):
        p2 = ctx.rd(ctx.get_x(2), 8)
        p3 = ctx.rd(ctx.get_x(3), 8)
        ctx.log.append(("165e0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), p2, p3, ctx.get_x(4), ctx.get_x(5)))

    pic_cases = [
        ("mat_null",       0,   0, 0,    0,  0, 0,    0,    True,  0,     0, 0),
        ("hidden",         mat, 1, 0,    0,  0, 0,    0,    True,  0,     0, 0),
        ("vtx_cb_null",    mat, 0, 0,    0,  0, 0,    0,    True,  0,     0, 0),
        ("shape4_mesh",    mat, 0, 0,    4,  2, hook, 0,    True,  cb_v,  0, 0),
        ("shape0_allff",   mat, 0, 0,    0,  0, 0,    0,    True,  cb_v,  0, 0),
        ("shape1_col_ext", mat, 0, 1,    1,  2, hook, 0,    False, cb_v,  1, 0),
        ("shape2_ext_fb",  mat, 0, 2,    2,  0, 0,    0,    False, cb_v,  2, 0),
        ("bit18_atom_b10", mat, 0, 1<<18,0,  0, 0,    1,    True,  cb_v,  0, 0x10),
        ("bit18_no_b10",   mat, 0, 1<<18,0,  0, 0,    0,    True,  cb_v,  0, 0x00),
    ]
    for desc, mat_v, hid, w60, sh_t, b62, hk, is_at, all_ff, vcb, ext_mode, b21_4 in pic_cases:
        mem = {
            pic: u64(vt_pc), vt_pc + 0xb8: u64(vb8),
            pic + 0x50: f32(100.0), pic + 0x54: f32(50.0),
            pic + 0x58: u8(0x81), pic + 0x5a: u8(0xff if all_ff else 0x80),
            pic + 0x60: u32(w60 | (b62 << 16)), pic + 0xd8: u64(mat_v),
            pic + 0xe0: bytes([0xff] * 16 if all_ff else list(range(16))),
            pic + 0xf0: u8(sh_t), pic + 0xf1: u8(2), pic + 0xf8: u64(0x06123400),
            mat: u64(vt_m), vt_m + 0x20: u64(vm20), mat + 0x12: u8(0),
            di + 0xb8: u64(gr), di + 0xc8: u64(c8), di + 0x168: u64(hk), di + 0x170: u64(0x7777),
            gr + 0x68: u64(0x100),
            c8 + 0x00: u8(is_at), c8 + 0x40: u64(atom if is_at else 0x400),
            atom: u64(0x800),
            x21_d + 4: u8(b21_4),
            ext21 + 4: f32(0.5), ext21 + 8: f32(0.25), ext21 + 0xc: f32(0.1), ext21 + 0x10: f32(0.2),
            cb_v: b"\x00" * 0x240,
            x22_d: b"\x00" * 0x20,
        }
        def st_df90(ctx, a, _em=ext_mode):
            ctx.log.append(("df90", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
            if ctx.get_x(1) == 6:
                ctx.set_x(0, x21_d)
            elif ctx.get_x(1) == 0:
                ctx.set_x(0, ext21 if _em == 1 else 0)
            else:
                ctx.set_x(0, ext21)
        stubs = {
            0x0292edc0: mk_log("edc0", 4),
            vb8:        mk_log("vb8", 2),
            0x02930240: mk_log("0240", 1, ret=hid),
            0x0292ca00: mk_log("ca00", 2),
            0x029288f0: mk_log("88f0", 2),
            0x0292df90: st_df90,
            0x0292e210: mk_log("e210", 2, ret=x22_d),
            0x0292a1a0: mk_log("a1a0", 2, ret=vcb),
            0x0292ac90: mk_log("ac90", 2, ret=vcb),
            0x0292ffc0: mk_log("ffc0", 1, ret=0x06880000),
            0x0292ff90: mk_log("ff90", 1, ret=3),
            vm20:       st_vm20,
            0x02935c10: mk_log("5c10", 2),
            0x02916e80: mk_log("16e80", 2),
            0x0292e990: mk_log("e990", 1, ret_s0=-50.0, ret_s1=25.0),
            0x029165e0: st_165e0,
            0x02930430: mk_log("0430", 2),
            0x02935d90: mk_log("5d90", 2),
            hook:       mk_log("hook", 3),
        }
        h.run_both(0x02935620, x_in={0: pic, 1: di, 2: HEAP_BASE + 0x6f00, 3: 1},
                   mem_init=mem,
                   check_ranges=[(pic + 0x58, 4), (cb_v, 0x240), (x22_d, 0x20), (c8 + 0x40, 8), (atom, 8)],
                   stubs=stubs, label=desc)
    print(f"  [PASS] 0x02935620 (nn::ui2d::Picture::Calculate): {len(pic_cases)}/{len(pic_cases)}")

    # 86. 0x0294b020: nn::ui2d::Window::Calculate
    win   = HEAP_BASE + 0x7000
    farr  = HEAP_BASE + 0x7200
    arr20 = HEAP_BASE + 0x7300
    cb_w  = HEAP_BASE + 0x7400
    cb_f0 = HEAP_BASE + 0x7600
    cb_f1 = HEAP_BASE + 0x7700

    def st_0350_fill(ctx, addr):
        ctx.log.append(("0350", ctx.get_lr(), ctx.get_x(0)))
        ctx.wr(ctx.get_x(1), bytes(range(0x10, 0x50)))

    win_cases = [
        ("hidden",           1, 0, 0, 0, 0, 0, 0,    0),
        ("nullcb_k0_nonat",  0, 0, 1, 2, 0, 0, 0,    0),
        ("nullcb_k1_atom",   0, 1, 1, 3, 0, 0, 0,    0),
        ("nullcb_k3_oob",    0, 3, 1, 2, 0, 0, 0,    0),
        ("kind0_clip_2f",    0, 0, 2, 0, 2, 2, cb_w, hook),
        ("kind1_noclip",     0, 1, 1, 0, 0, 0, cb_w, 0),
        ("kind2_noclip",     0, 2, 0, 0, 0, 0, cb_w, 0),
    ]
    for desc, hid, kind, fcnt, c8_fl, b62, cnt128, vcb, hk in win_cases:
        is_at = c8_fl & 1
        mem = {
            win: u64(vt_pc), vt_pc + 0xb8: u64(vb8),
            win + 0x62: u8(b62), win + 0x108: u8(kind), win + 0x109: u8(fcnt),
            win + 0x110: u64(farr), win + 0x118: u64(mat),
            win + 0x120: u64(arr20), win + 0x128: u32(cnt128),
            farr + 0x08: u64(mat + 0x40), farr + 0x18: u64(mat + 0x80),
            arr20 + 0: u32(0x100), arr20 + 4: u32(0x200),
            di + 0xb8: u64(gr), di + 0xc8: u64(c8), di + 0x168: u64(hk), di + 0x170: u64(0x9999),
            gr + 0x68: u64(0x100),
            c8 + 0x00: u32(c8_fl), c8 + 0x38: u64(cb_w),
            c8 + 0x40: u64(atom if is_at else 0x400), atom: u64(0x800),
            cb_w: b"\x00" * 0x300, cb_f0: b"\x00" * 0x100, cb_f1: b"\x00" * 0x100,
        }
        def st_a1a0_w(ctx, a, _v=vcb):
            ctx.log.append(("a1a0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
            if _v == 0:
                ctx.set_x(0, 0)
            elif ctx.get_x(0) == mat + 0x40:
                ctx.set_x(0, cb_f0)
            elif ctx.get_x(0) == mat + 0x80:
                ctx.set_x(0, cb_f1)
            else:
                ctx.set_x(0, _v)
        stubs = {
            0x0292edc0: mk_log("edc0", 4),
            vb8:        mk_log("vb8", 2),
            0x02930240: mk_log("0240", 1, ret=hid),
            0x0292ca00: mk_log("ca00", 2),
            0x029288f0: mk_log("88f0", 2),
            0x0292a1a0: st_a1a0_w,
            0x0292ac90: mk_log("ac90", 2, ret=vcb),
            0x0294b310: mk_log("b310", 2),
            0x0294b6e0: mk_log("b6e0", 2),
            0x0294ba20: mk_log("ba20", 2),
            0x02930430: mk_log("0430", 2),
            0x02930350: st_0350_fill,
            hook:       mk_log("hook", 3),
        }
        h.run_both(0x0294b020, x_in={0: win, 1: di, 2: HEAP_BASE + 0x7f00, 3: 1},
                   mem_init=mem,
                   check_ranges=[(cb_w, 0x300), (cb_f0, 0x100), (cb_f1, 0x100), (c8 + 0x40, 8), (atom, 8)],
                   stubs=stubs, label=desc)
    print(f"  [PASS] 0x0294b020 (nn::ui2d::Window::Calculate): {len(win_cases)}/{len(win_cases)}")

    # 87. 0x0294b310: nn::ui2d::Window::CalculateAround
    def st_wframe(tag):
        def fn(ctx, addr):
            p2 = ctx.rd(ctx.get_x(2), 8)
            p4 = ctx.rd(ctx.get_x(4), 16)
            ctx.log.append((tag, ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), p2, ctx.get_x(3), p4, ctx.get_x(5)))
        return fn
    def st_cea0(ctx, addr):
        p2 = ctx.rd(ctx.get_x(2), 8)
        p3 = ctx.rd(ctx.get_x(3), 16)
        ctx.log.append(("cea0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), p2, p3))

    for desc, fcnt, b10a, all_ff in (
        ("f1_skip",    1, 4, True),
        ("f4_allff",   4, 0, True),
        ("f8_col_f0",  8, 0, False),
        ("f0_col_f1",  0, 1, False),
    ):
        mem = {
            win + 0x50: f32(160.0), win + 0x54: f32(90.0), win + 0x5a: u8(0xff if all_ff else 0x7f),
            win + 0xda: u16(8), win + 0xdc: u16(10), win + 0xde: u16(12), win + 0xe0: u16(14),
            win + 0xe8: bytes([0xff] * 16 if all_ff else list(range(16))),
            win + 0x109: u8(fcnt), win + 0x10a: u8(b10a),
            win + 0x110: u64(farr), win + 0x118: u64(mat),
            mat: u64(vt_m), vt_m + 0x20: u64(vm20), mat + 0x12: u8(0),
            cb_v: b"\x00" * 0x240,
        }
        stubs = {
            0x0292e990: mk_log("e990", 1, ret_s0=-80.0, ret_s1=45.0),
            0x0294bf10: st_wframe("bf10"),
            0x0294c530: st_wframe("c530"),
            0x0294c9d0: st_wframe("c9d0"),
            0x0292ffc0: mk_log("ffc0", 1, ret=0x06990000),
            0x0292ff90: mk_log("ff90", 1, ret=2),
            vm20:       st_vm20,
            0x0292a1a0: mk_log("a1a0", 2, ret=cb_v),
            0x0294cea0: st_cea0,
        }
        h.run_both(0x0294b310, x_in={0: win, 1: di}, mem_init=mem,
                   check_ranges=[(cb_v, 0x240)], stubs=stubs, label=desc)
    print("  [PASS] 0x0294b310 (nn::ui2d::Window::CalculateAround): 4/4")

    # 88. 0x0294b6e0: nn::ui2d::Window::CalculateHorizontal
    for desc, fcnt, b10a, all_ff in (
        ("f1_skip",    1, 4, True),
        ("f2_allff_0", 2, 0, True),
        ("f1_allff_1", 1, 1, True),
        ("f0_col_1",   0, 1, False),
    ):
        mem = {
            win + 0x50: f32(200.0), win + 0x54: f32(40.0), win + 0x58: u8(0x01),
            win + 0x5a: u8(0xff if all_ff else 0xaa),
            win + 0xda: u16(16), win + 0xdc: u16(18), win + 0xde: u16(32),
            win + 0xe8: bytes([0xff] * 16 if all_ff else list(range(16))),
            win + 0x109: u8(fcnt), win + 0x10a: u8(b10a),
            win + 0x110: u64(farr), win + 0x118: u64(mat),
            mat: u64(vt_m), vt_m + 0x20: u64(vm20), mat + 0x12: u8(0),
            cb_v: b"\x00" * 0x240,
        }
        stubs = {
            0x0292e990: mk_log("e990", 1, ret_s0=-100.0, ret_s1=16.0),
            0x0294cfa0: st_wframe("cfa0"),
            0x0294d3d0: st_wframe("d3d0"),
            0x0292ffc0: mk_log("ffc0", 1, ret=0x06990000),
            0x0292ff90: mk_log("ff90", 1, ret=1),
            vm20:       st_vm20,
            0x0292a1a0: mk_log("a1a0", 2, ret=cb_v),
            0x0294cea0: st_cea0,
        }
        h.run_both(0x0294b6e0, x_in={0: win, 1: di}, mem_init=mem,
                   check_ranges=[(win + 0x50, 0x10), (cb_v, 0x240)], stubs=stubs, label=desc)
    print("  [PASS] 0x0294b6e0 (nn::ui2d::Window::CalculateHorizontal): 4/4")

    # 89. 0x0294ba20: nn::ui2d::Window::CalculateHorizontalNoContent
    for fcnt in (0, 1, 2):
        mem = {
            win + 0x50: f32(180.0), win + 0x54: f32(20.0), win + 0x58: u8(0x01), win + 0x5a: u8(0xcc),
            win + 0xdc: u16(24), win + 0xde: u16(36),
            win + 0x109: u8(fcnt), win + 0x110: u64(farr),
        }
        stubs = {
            0x0292e990: mk_log("e990", 1, ret_s0=-90.0, ret_s1=18.0),
            0x0294d850: st_wframe("d850"),
            0x0294dc80: st_wframe("dc80"),
        }
        h.run_both(0x0294ba20, x_in={0: win, 1: di}, mem_init=mem,
                   check_ranges=[(win + 0x50, 0x10)], stubs=stubs, label=f"f{fcnt}")
    print("  [PASS] 0x0294ba20 (nn::ui2d::Window::CalculateHorizontalNoContent): 3/3")

    # 90. 0x029235f0: nn::ui2d::Alignment::Calculate
    aln = HEAP_BASE + 0x8000
    for desc, bdd, mode in (
        ("clean",         0x00, 0),
        ("dirty_f0_m0",   0x01, 0),
        ("dirty_f0_m1",   0x01, 1),
        ("dirty_f0_m2",   0x01, 2),
        ("dirty_f2_m1",   0x03, 1),
        ("dirty_f2_m3",   0x03, 3),
    ):
        mem = {
            aln: u64(vt_pc), vt_pc + 0xb8: u64(vb8),
            aln + 0xd4: u32(mode), aln + 0xdd: u8(bdd),
        }
        stubs = {
            0x0292fe30: mk_log("fe30", 3),
            0x029236a0: mk_log("36a0", 1),
            0x02924130: mk_log("4130", 1),
            0x029242e0: mk_log("42e0", 1),
            0x02924da0: mk_log("4da0", 1),
            0x0292edc0: mk_log("edc0", 4),
            vb8:        mk_log("vb8", 2),
        }
        h.run_both(0x029235f0, x_in={0: aln, 1: di, 2: HEAP_BASE + 0x8200, 3: 3},
                   mem_init=mem, check_ranges=[(aln + 0xdc, 4)], stubs=stubs, label=desc)
    print("  [PASS] 0x029235f0 (nn::ui2d::Alignment::Calculate): 6/6")


def test_wave_f_part2b_dialogue_textbox(h: Harness):
    def mk_log(tag, nargs=1, ret=None, ret_s0=None):
        def fn(ctx, addr):
            vals = tuple(ctx.get_x(i) for i in range(nargs))
            ctx.log.append((tag, ctx.get_lr(), *vals))
            if ret is not None:
                ctx.set_x(0, ret)
            if ret_s0 is not None:
                ctx.set_s_bits(0, f32_bits(ret_s0))
        return fn

    # 91. 0x02b58000: eui::TextBox::updateTag
    tb   = HEAP_BASE + 0x1000
    mgr  = HEAP_BASE + 0x1200
    tp0  = HEAP_BASE + 0x1300
    vt_t = HEAP_BASE + 0x1380
    g1   = HEAP_BASE + 0x1400
    g2   = HEAP_BASE + 0x1410
    r_tgt = HEAP_BASE + 0x1420
    r_par = HEAP_BASE + 0x1430
    r_ch  = HEAP_BASE + 0x1440
    r_oth = HEAP_BASE + 0x1450
    v_rtti = STUB_BASE + 0x0600

    for desc, g1v, g2v, acq1, acq2, tp_v, rtti_ret, f6e0_ret, b3d in (
        ("g1_init_match_hit",  0, 0, 1, 1, tp0, r_ch,  1, 0),
        ("g1_init_acq0_miss",  0, 0, 0, 0, tp0, r_oth, 0, 0),
        ("ready_null_tp_b3d1", 1, 1, 0, 0, 0,   0,     0, 1),
        ("ready_direct_rtti",  1, 1, 0, 0, tp0, r_tgt, 0, 0),
    ):
        mem = {
            tb + 0xd8: u64(HEAP_BASE + 0x1500), tb + 0x112: u16(12),
            tb + 0x114: u16(0x10), tb + 0x15c: u8(0), tb + 0x160: u32(0), tb + 0x168: u64(0),
            mgr + 0x38: u32(99), mgr + 0x3d: u8(b3d),
            tp0: u64(vt_t), vt_t: u64(v_rtti),
            0x042f48b8: u64(g1), 0x042f48c8: u64(g2),
            0x042f48c0: u64(r_tgt), 0x042f48d0: u64(r_par),
            g1: u8(g1v), g2: u8(g2v),
            r_tgt: u64(r_par), r_par: u64(0), r_ch: u64(r_tgt), r_oth: u64(0),
        }
        def st_ga(ctx, a, _a1=acq1, _a2=acq2):
            ctx.log.append(("ga", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, _a1 if ctx.get_x(0) == g1 else _a2)
        def st_gr(ctx, a):
            ctx.log.append(("gr", ctx.get_lr(), ctx.get_x(0)))
            ctx.wr(ctx.get_x(0), u8(1))
        stubs = {
            0x0293cb70: mk_log("cb70", 1, ret=tp_v),
            0x0320e3e0: st_ga,
            0x0320e3f0: st_gr,
            v_rtti:     mk_log("rtti", 1, ret=rtti_ret),
            0x02b576e0: mk_log("76e0", 4, ret=f6e0_ret),
            0x02b57990: mk_log("7990", 2, ret=0x06543210),
        }
        h.run_both(0x02b58000, x_in={0: tb, 1: mgr}, mem_init=mem,
                   check_ranges=[(tb + 0x110, 0x60), (r_tgt, 16), (r_par, 16)],
                   stubs=stubs, label=desc)
    print("  [PASS] 0x02b58000 (eui::TextBox::updateTag): 4/4")

    # Shared fixtures for 0x029096c0, 0x0290a7d0, 0x0290c0f0, 0x02909e90, 0x0290b7b0
    tw     = HEAP_BASE + 0x2000
    font   = HEAP_BASE + 0x2100
    vt_f   = HEAP_BASE + 0x2200
    tp     = HEAP_BASE + 0x2400
    vt_tp  = HEAP_BASE + 0x2500
    rect_p = HEAP_BASE + 0x2700
    strp_p = HEAP_BASE + 0x2720
    sbuf   = HEAP_BASE + 0x2800
    lx_buf = HEAP_BASE + 0x2a00
    lw_buf = HEAP_BASE + 0x2a40
    px_p   = HEAP_BASE + 0x2a80
    py_p   = HEAP_BASE + 0x2a84

    fn_read_u8  = STUB_BASE + 0x0610
    fn_read_u16 = STUB_BASE + 0x0620
    fn_f_cw     = STUB_BASE + 0x0630
    fn_f_glyph  = STUB_BASE + 0x0640
    fn_f_kern   = STUB_BASE + 0x0650
    fn_f_base   = STUB_BASE + 0x0660
    fn_tp_proc  = STUB_BASE + 0x0670
    fn_tp_crect = STUB_BASE + 0x0680
    fn_tp_nline = STUB_BASE + 0x0690
    fn_tp_bpr   = STUB_BASE + 0x06a0
    fn_tp_epr   = STUB_BASE + 0x06b0
    fn_tp_bcr   = STUB_BASE + 0x06c0
    fn_tp_ecr   = STUB_BASE + 0x06d0
    fn_tp_bwh   = STUB_BASE + 0x06e0
    fn_tp_ewh   = STUB_BASE + 0x06f0

    def st_rd_u8(ctx, a):
        r = ctx.get_x(0)
        p = struct.unpack("<Q", ctx.rd(r, 8))[0]
        ch = ctx.rd(p, 1)[0]
        ctx.wr(r, u64(p + 1))
        ctx.set_x(0, ch)

    def st_rd_u16(ctx, a):
        r = ctx.get_x(0)
        p = struct.unpack("<Q", ctx.rd(r, 8))[0]
        ch = struct.unpack("<H", ctx.rd(p, 2))[0]
        ctx.wr(r, u64(p + 2))
        ctx.set_x(0, ch)

    def st_init_rdr_u8(ctx, a):
        sret = ctx.get_x(8)
        ctx.log.append(("rdr8", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
        ctx.wr(sret, u64(0) + u64(fn_read_u8) + u64(0))

    def st_init_rdr_u16(ctx, a):
        sret = ctx.get_x(8)
        ctx.log.append(("rdr16", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
        ctx.wr(sret, u64(0) + u64(fn_read_u16) + u64(0))

    def st_kern(ctx, a):
        c1, c2 = ctx.get_x(1), ctx.get_x(2)
        ctx.log.append(("kern", ctx.get_lr(), c1, c2))
        ctx.set_x(0, (1 if c1 and c2 else (-1 if c1 and not c2 else 0)) & 0xffffffff)

    def st_cw(ctx, a):
        ch = ctx.get_x(1)
        ctx.log.append(("cw", ctx.get_lr(), ch))
        ctx.set_x(0, 10 + (ch & 7))

    def mk_tw_mem(scale_x=1.5, scale_y=1.25, cx=0.0, cy=0.0, fixed=0, fw=12.0,
                  wlim=3.4028234663852886e+38, cspc=2.0, pad=1.0, dflags=0,
                  b60=0, b61=0, b62=0, b63=0):
        return {
            tw + 0x0c: f32(scale_x), tw + 0x10: f32(scale_y),
            tw + 0x14: f32(cx), tw + 0x18: f32(cy),
            tw + 0x20: f32(fw), tw + 0x28: u64(font),
            tw + 0x38: u8(fixed), tw + 0x3c: f32(wlim),
            tw + 0x40: f32(cspc), tw + 0x48: f32(pad),
            tw + 0x50: u32(dflags), tw + 0x58: u64(tp),
            tw + 0x60: u8(b60), tw + 0x61: u8(b61), tw + 0x62: u8(b62), tw + 0x63: u8(b63),
            font: u64(vt_f),
            vt_f + 0x80: u64(fn_f_cw), vt_f + 0x90: u64(fn_f_glyph),
            vt_f + 0xb0: u64(fn_f_kern), vt_f + 0xc0: u64(fn_f_base),
            tp: u64(vt_tp),
            vt_tp + 0x18: u64(fn_tp_proc),  vt_tp + 0x20: u64(fn_tp_crect),
            vt_tp + 0x28: u64(fn_tp_nline), vt_tp + 0x30: u64(fn_tp_bpr),
            vt_tp + 0x38: u64(fn_tp_epr),   vt_tp + 0x40: u64(fn_tp_bcr),
            vt_tp + 0x48: u64(fn_tp_ecr),   vt_tp + 0x50: u64(fn_tp_bwh),
            vt_tp + 0x58: u64(fn_tp_ewh),
        }

    # 92. 0x029096c0: nn::font::TextWriterBase<char>::CalcStringRectImpl
    def mk_tp_crect(tag_ret_map):
        def fn(ctx, a):
            r_p = ctx.get_x(1)
            c_p = ctx.get_x(2)
            ch  = ctx.get_x(3)
            w_p = struct.unpack("<Q", ctx.rd(c_p, 8))[0]
            wcx = struct.unpack("<f", ctx.rd(w_p + 0x14, 4))[0]
            ctx.log.append(("tp_cr", ctx.get_lr(), ch, f32_bits(wcx)))
            if ch == 0x0a:
                # newline: advance cursor_y, reset cursor_x=0, return 3
                ctx.wr(w_p + 0x14, f32(0.0))
                ctx.wr(w_p + 0x18, f32(10.0))
                ctx.wr(r_p, f32(0.0) + f32(0.0) + f32(wcx) + f32(18.0))
                ctx.set_x(0, tag_ret_map.get(ch, 3))
            elif ch == 0x0e:
                # tag with width +25
                ctx.wr(w_p + 0x14, f32(wcx + 25.0))
                ctx.wr(r_p, f32(wcx) + f32(0.0) + f32(wcx + 25.0) + f32(12.0))
                ctx.set_x(0, tag_ret_map.get(ch, 2))
            else:
                ctx.wr(r_p, f32(wcx) + f32(-2.0) + f32(wcx + 4.0) + f32(16.0))
                ctx.set_x(0, tag_ret_map.get(ch, 1))
        return fn

    c92_cases = [
        ("empty_sk0",       b"",              0, 0, 0, 3.4e38, 0, 0, 14.0,  {}),
        ("empty_neg_h",     b"",              0, 1, 1, 3.4e38, 0, 0, -8.0,  {}),
        ("ascii_kern_b62",  b"AB\x0eC",       4, 0, 0, 3.4e38, 0, 1, 16.0,  {0x0e: 2}),
        ("fixed_sk1",       b"XYZ\n",         4, 1, 1, 3.4e38, 0, 1, 16.0,  {}),
        ("newline_b61",     b"A\nB",          3, 0, 0, 3.4e38, 1, 0, 16.0,  {0x0a: 1}),
        ("wrap_normal",     b"ABCDE",         5, 0, 0, 35.0,   0, 0, 16.0,  {}),
        ("wrap_tag_probe",  b"AB\x0eC",       4, 0, 0, 45.0,   0, 0, 16.0,  {0x0e: 2}),
        ("nowrap_tag_prb",  b"A\x0eB",        3, 0, 0, 80.0,   0, 0, 16.0,  {0x0e: 0}),
        ("tp_ret4_abort",   b"A\x01BC",       4, 0, 0, 3.4e38, 0, 0, 16.0,  {0x01: 4}),
        ("nondrawable",     b"A\x7fB",        3, 0, 0, 3.4e38, 0, 0, 16.0,  {}),
    ]
    for desc, sdata, slen, fix, b63, wlim, b61, b62, h0v, tmap in c92_cases:
        mem = mk_tw_mem(fixed=fix, b63=b63, wlim=wlim, b61=b61, b62=b62)
        mem[sbuf]   = sdata + b"\x00\x00"
        mem[strp_p] = u64(sbuf)
        mem[rect_p] = b"\xAA" * 16
        stubs = {
            0x02905140: st_init_rdr_u8,
            fn_read_u8: st_rd_u8,
            0x029022b0: mk_log("22b0", 1, ret_s0=h0v),
            0x02902200: mk_log("dtor", 1),
            0x0290a760: lambda ctx, a: (ctx.log.append(("draw?", ctx.get_x(0))),
                                        ctx.set_x(0, 0 if ctx.get_x(0) == 0x7f else 1)),
            fn_f_cw:     st_cw,
            fn_f_kern:   st_kern,
            fn_tp_bcr:   mk_log("bcr", 2),
            fn_tp_ecr:   mk_log("ecr", 2),
            fn_tp_crect: mk_tp_crect(tmap),
            fn_tp_nline: mk_log("nline", 2, ret_s0=20.0),
        }
        h.run_both(0x029096c0, x_in={0: tw, 1: rect_p, 2: strp_p, 3: slen},
                   mem_init=mem,
                   check_ranges=[(rect_p, 16), (strp_p, 8), (tw, 0x68)],
                   check_x0=True, stubs=stubs, label=desc)
    print(f"  [PASS] 0x029096c0 (TextWriterBase<char>::CalcStringRectImpl): {len(c92_cases)}/{len(c92_cases)}")

    # 93 & 94. 0x0290a7d0 (AdjustCursor<char>) & 0x0290c0f0 (AdjustCursor<u16>)
    for pc_ac, is_u16, tag_ac in (
        (0x0290a7d0, False, "AdjustCursor<char>"),
        (0x0290c0f0, True,  "AdjustCursor<u16>"),
    ):
        cr_pc = 0x0290afe0 if is_u16 else 0x029096c0
        stride = 2 if is_u16 else 1
        ac_cases = [
            ("skip_0",        0x000, sbuf, 4, 0, 0),
            ("skip_300",      0x300, sbuf, 4, 0, 0),
            ("null_str",      0x111, 0,    4, 0, 0),
            ("h10_v100_a1_0", 0x111, sbuf, 4, 0, 0),
            ("h10_v100_a1_1", 0x111, sbuf, 4, 1, 1),
            ("h20_v200_a2",   0x222, sbuf, 4, 0, 1),
            ("h00_v300_a0",   0x301, sbuf, 2, 0, 0),
        ]
        for desc, dfl, sptr, slen, b60, b62 in ac_cases:
            mem = mk_tw_mem(dflags=dfl, b60=b60, b62=b62)
            mem[px_p] = f32(50.0)
            mem[py_p] = f32(80.0)
            def st_cr_adv(ctx, a, _st=stride):
                r_p = ctx.get_x(1)
                sp_p = ctx.get_x(2)
                rem = ctx.get_x(3)
                cur = struct.unpack("<Q", ctx.rd(sp_p, 8))[0]
                step = min(rem, 2) if rem > 0 else 0
                ctx.log.append(("cr", ctx.get_lr(), rem, cur))
                ctx.wr(sp_p, u64(cur + step * _st))
                # Return distinct rects for first vs second chunk
                if cur == sbuf:
                    ctx.wr(r_p, f32(-1.5) + f32(0.0) + f32(31.25) + f32(15.5))
                else:
                    ctx.wr(r_p, f32(0.0) + f32(-2.0) + f32(43.75) + f32(28.25))
                ctx.set_x(0, 0)
            stubs = {
                cr_pc:       st_cr_adv,
                0x02902200:  mk_log("dtor", 1),
                0x029022f0:  mk_log("ascent", 1, ret_s0=12.5),
                fn_tp_nline: mk_log("nline", 2, ret_s0=18.0),
            }
            h.run_both(pc_ac, x_in={0: tw, 1: px_p, 2: py_p, 3: sptr, 4: slen},
                       mem_init=mem,
                       check_ranges=[(px_p, 8), (tw, 0x68)],
                       check_v0=True, stubs=stubs, label=desc)
        print(f"  [PASS] 0x{pc_ac:08x} ({tag_ac}): {len(ac_cases)}/{len(ac_cases)}")

    # 95 & 96. 0x02909e90 (PrintImpl<char>) & 0x0290b7b0 (PrintImpl<u16>)
    for pc_pr, is_u16, tag_pr in (
        (0x02909e90, False, "PrintImpl<char>"),
        (0x0290b7b0, True,  "PrintImpl<u16>"),
    ):
        cr_pc  = 0x0290afe0 if is_u16 else 0x029096c0
        ac_pc  = 0x0290c0f0 if is_u16 else 0x0290a7d0
        rdr_pc = 0x029051b0 if is_u16 else 0x02905140
        rd_fn  = fn_read_u16 if is_u16 else fn_read_u8

        def mk_sbytes(s):
            if is_u16:
                return b"".join(u16(c) for c in s) + u16(0)
            return bytes(s) + b"\x00"

        def st_glyph(ctx, a):
            gp = ctx.get_x(1)
            ch = ctx.get_x(2)
            ctx.log.append(("glyph", ctx.get_lr(), ch))
            # glyph+0x0c (u16 cw), +0x10 (u16 w), +0x16 (u16 max_w), +0x28 (i16 dy)
            ctx.wr(gp, b"\x00" * 0x30)
            ctx.wr(gp + 0x0c, u16(12))
            ctx.wr(gp + 0x10, u16(99 if ch == 0x5a else 8))  # 'Z' triggers g_w > g_m skip!
            ctx.wr(gp + 0x16, u16(16))
            ctx.wr(gp + 0x28, i16(-3))

        def st_print_glyph(ctx, a):
            w_p = ctx.get_x(0)
            cx = struct.unpack("<f", ctx.rd(w_p + 0x14, 4))[0]
            cy = struct.unpack("<f", ctx.rd(w_p + 0x18, 4))[0]
            ctx.log.append(("pglyph", ctx.get_lr(), f32_bits(cx), f32_bits(cy)))
            ctx.wr(w_p + 0x14, f32(cx + 15.0))

        def mk_tp_proc(ret_map):
            def fn(ctx, a):
                ch = ctx.get_x(1)
                c_p = ctx.get_x(2)
                w_p = struct.unpack("<Q", ctx.rd(c_p, 8))[0]
                cx = struct.unpack("<f", ctx.rd(w_p + 0x14, 4))[0]
                ctx.log.append(("tp_pr", ctx.get_lr(), ch, f32_bits(cx)))
                if ch == 0x0a:
                    ctx.wr(w_p + 0x18, f32(struct.unpack("<f", ctx.rd(w_p + 0x18, 4))[0] + 20.0))
                    ctx.set_x(0, ret_map.get(ch, 3))
                else:
                    ctx.wr(w_p + 0x14, f32(cx + 6.0))
                    ctx.set_x(0, ret_map.get(ch, 1))
            return fn

        def st_cr_pr(ctx, a):
            r_p = ctx.get_x(1)
            rem = ctx.get_x(3)
            ctx.log.append(("cr_pr", ctx.get_lr(), rem))
            ctx.wr(r_p, f32(0.0) + f32(0.0) + f32(23.5) + f32(22.0))
            ctx.set_x(0, 0)

        pr_cases = [
            ("empty_l0",        [],                       0, 0, 0, 0, 3.4e38, 0x000, 0, 0, {}),
            ("basic_kern",      [0x41, 0x42, 0x5a, 0x43], 4, 0, 0, 0, 3.4e38, 0x000, 0, 0, {}),
            ("fixed_sk1_v100",  [0x41, 0x42],             2, 2, 1, 1, 3.4e38, 0x100, 0, 0, {}),
            ("nl_al0_b62",      [0x41, 0x0a, 0x42],       3, 2, 0, 0, 3.4e38, 0x000, 0, 1, {}),
            ("nl_al1_ceil",     [0x41, 0x0a, 0x42],       3, 1, 0, 0, 3.4e38, 0x001, 1, 0, {}),
            ("nl_al2_v200",     [0x41, 0x0a, 0x42],       3, 2, 0, 0, 3.4e38, 0x202, 0, 0, {}),
            ("wrap_normal",     [0x41, 0x42, 0x43],       3, 1, 0, 0, 22.0,   0x000, 0, 0, {}),
            ("wrap_tag_probe",  [0x41, 0x0e, 0x42],       3, 1, 0, 0, 28.0,   0x000, 0, 0, {0x0e: 2}),
            ("nowrap_tag_prb",  [0x41, 0x0e, 0x42],       3, 1, 0, 0, 100.0,  0x000, 0, 0, {0x0e: 2}),
            ("tp_ret4_break",   [0x41, 0x01, 0x42],       3, 0, 0, 0, 3.4e38, 0x000, 0, 0, {0x01: 4}),
            ("nondrawable",     [0x41, 0x7f, 0x42],       3, 0, 0, 0, 3.4e38, 0x000, 0, 0, {}),
        ]
        for desc, chars, slen, lcnt, fix, b63, wlim, dfl, b60, b62, rmap in pr_cases:
            mem = mk_tw_mem(cx=10.0, cy=20.0, fixed=fix, b63=b63, wlim=wlim, dflags=dfl, b60=b60, b62=b62)
            mem[sbuf]   = mk_sbytes(chars)
            mem[lx_buf] = f32(4.0) + f32(8.0)
            mem[lw_buf] = f32(2.0) + f32(5.0)
            stubs = {
                rdr_pc:      st_init_rdr_u16 if is_u16 else st_init_rdr_u8,
                rd_fn:       st_rd_u16 if is_u16 else st_rd_u8,
                ac_pc:       mk_log("adj", 5, ret_s0=60.0),
                cr_pc:       st_cr_pr,
                0x02902200:  mk_log("dtor", 1),
                0x02902330:  st_print_glyph,
                0x0290a760:  lambda ctx, a: (ctx.log.append(("draw?", ctx.get_x(0))),
                                             ctx.set_x(0, 0 if ctx.get_x(0) == 0x7f else 1)),
                fn_f_kern:   st_kern,
                fn_f_glyph:  st_glyph,
                fn_f_base:   mk_log("base", 1, ret=14),
                fn_tp_bwh:   mk_log("bwh", 4),
                fn_tp_ewh:   mk_log("ewh", 4),
                fn_tp_bpr:   mk_log("bpr", 2),
                fn_tp_epr:   mk_log("epr", 2),
                fn_tp_crect: mk_tp_crect({}),
                fn_tp_proc:  mk_tp_proc(rmap),
                fn_tp_nline: mk_log("nline", 2, ret_s0=18.0),
            }
            h.run_both(pc_pr, x_in={0: tw, 1: sbuf, 2: slen, 3: lcnt, 4: lx_buf, 5: lw_buf},
                       mem_init=mem, check_ranges=[(tw, 0x68)],
                       check_v0=True, stubs=stubs, label=desc)
        print(f"  [PASS] 0x{pc_pr:08x} ({tag_pr}): {len(pr_cases)}/{len(pr_cases)}")


def test_wave_g_eng3_group1_anim(h: Harness):
    """Wave G Eng 3 Group 1: 0x0292df90, 0x0292e210, 0x0293d030, 0x0293d070,
    0x0293e610, 0x0293e7a0, 0x02910cb0, 0x02911eb0."""
    import math
    rng = random.Random(20261206)

    # 1 & 2. 0x0292df90 & 0x0292e210: Pane::FindExtData (const & mut)
    for pc, tag in [(0x0292df90, "Pane::FindExtData_const"), (0x0292e210, "Pane::FindExtData_mut")]:
        pane = HEAP_BASE + 0x1000
        res  = HEAP_BASE + 0x1400
        # base = res + 0xc; off0 = [res+0x10] = 0x20 -> ptr0 = base + 0x20
        # off1 = [ptr0+4] = 0x40 -> tbl = base + 0x60; [tbl] = 0x15
        # tbl+4+idx = slot (i8); slot_ptr = base + off0 + slot*4 + 4 -> off2
        # result = base + (off2 + off0)
        cnt = 0
        for flg60, magic, kind, slot in [
            (0, 0x15, 3, 1),
            (1, 0x14, 3, 1),
            (1, 0x15, 3, -1),
            (1, 0x15, 0, 0),
            (1, 0x15, 6, 2),
            (1, 0x15, 15, 4),
            (1, 0x15, 18, 3),  # kind > 15 -> kind - 9 = 9
            (1, 0x15, 19, 5),  # kind > 15 -> kind - 9 = 10
        ]:
            idx = (kind - 9) if kind > 15 else kind
            mem = {
                pane + 0x60: u32(flg60),
                pane + 0xa8: u64(res),
                res + 0x10: u32(0x20),
                res + 0x0c + 0x20 + 4: u32(0x40),
                res + 0x0c + 0x60: u32(magic),
                res + 0x0c + 0x60 + 4 + idx: i8(slot),
            }
            if slot >= 0:
                mem[res + 0x0c + 0x20 + slot * 4 + 4] = u32(0x120 + slot * 0x10)
            h.run_both(pc, x_in={0: pane, 1: kind}, mem_init=mem, check_x0=True, label=f"{tag}#{cnt}")
            cnt += 1
        print(f"  [PASS] 0x{pc:08x} ({tag}): {cnt}/{cnt}")

    # 3 & 4. 0x0293d030 & 0x0293d070: TextBox PerCharTransformParam Set/Get
    tb = HEAP_BASE + 0x1000
    arr = HEAP_BASE + 0x1400
    cnt30 = cnt70 = 0
    for idx in (0, 1, 2):
        for fv in (0.0, 1.5, -42.25):
            mem = {tb + 0x150: u64(arr), tb + 0x114: u16(0x0010), arr: f32(3.25) + f32(-7.5)}
            h.run_both(0x0293d030, x_in={0: tb, 1: idx}, s_in={0: f32_bits(fv)},
                       mem_init=mem, check_ranges=[(tb + 0x110, 8), (arr, 16)], label=f"d030#{cnt30}")
            cnt30 += 1
        mem = {tb + 0x150: u64(arr), arr: f32(3.25) + f32(-7.5)}
        h.run_both(0x0293d070, x_in={0: tb, 1: idx}, mem_init=mem, check_v0=True, label=f"d070#{cnt70}")
        cnt70 += 1
    print(f"  [PASS] 0x0293d030 (TextBox::SetPerCharParam): {cnt30}/{cnt30}")
    print(f"  [PASS] 0x0293d070 (TextBox::GetPerCharParam): {cnt70}/{cnt70}")

    # 5. 0x0293e610: HermiteCurveEval (98i pure FP leaf)
    kbuf = HEAP_BASE + 0x2000
    cnt_h = 0
    keysets = [
        [(0.0, 1.25, 0.0)],
        [(0.0, 1.0, 0.5), (10.0, 5.0, -0.5)],
        [(0.0, 0.0, 1.0), (5.0, 2.0, -0.25), (10.0, 10.0, 0.5), (20.0, -3.0, 2.0)],
        [(0.0, 1.0, 0.0), (5.0, 2.0, 0.0), (5.0, 9.0, 0.0), (10.0, 3.0, 0.0)],  # duplicate key frame!
        [(0.0, -1.0, 0.3), (3.0, 2.5, -0.7), (7.0, 4.0, 1.1), (12.0, -2.0, 0.2), (18.0, 8.0, -1.5)],
    ]
    for ks in keysets:
        raw = b"".join(struct.pack("<fff", f, v, s) for f, v, s in ks)
        frames = [-1.0, 0.0, 0.0005, 2.5, 4.9995, 5.0, 5.0005, 7.5, 9.9999, 10.0, 15.3, 25.0]
        for fr in frames:
            h.run_both(0x0293e610, x_in={0: kbuf, 1: len(ks)}, s_in={0: f32_bits(fr)},
                       mem_init={kbuf: raw}, check_v0=True, label=f"e610#{cnt_h}")
            cnt_h += 1
    print(f"  [PASS] 0x0293e610 (HermiteCurveEval): {cnt_h}/{cnt_h}")

    # 6. 0x0293e7a0: EasingCurveEval (all 19 easing modes + no-match + invalid mode)
    cbuf = HEAP_BASE + 0x3000
    pi_va = HEAP_BASE + 0x3800
    def st_cosf(ctx, a):
        x = ctx.get_s(0)
        ctx.log.append(("cosf", ctx.get_s_bits(0)))
        ctx.set_s(0, math.cos(x))
    def st_sinf(ctx, a):
        x = ctx.get_s(0)
        ctx.log.append(("sinf", ctx.get_s_bits(0)))
        ctx.set_s(0, math.sin(x))
    def st_exp2(ctx, a):
        db = ctx.get_d_bits(0)
        d = struct.unpack("<d", struct.pack("<Q", db))[0]
        ctx.log.append(("exp2", db))
        res = math.pow(2.0, d)
        ctx.set_d_bits(0, struct.unpack("<Q", struct.pack("<d", res))[0])
    def st_sin(ctx, a):
        db = ctx.get_d_bits(0)
        d = struct.unpack("<d", struct.pack("<Q", db))[0]
        ctx.log.append(("sin", db))
        res = math.sin(d)
        ctx.set_d_bits(0, struct.unpack("<Q", struct.pack("<d", res))[0])
    def st_unexp(ctx, a):
        ctx.log.append(("unexp", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
    e_stubs = {
        0x0320e590: st_cosf,
        0x0320e580: st_sinf,
        0x032101d0: st_exp2,
        0x032101e0: st_sin,
        0x0320ff00: st_unexp,
    }
    cnt_e = 0
    # Empty & no-match cases
    for cnt_seg, fr in [(0, 5.0), (1, 0.5), (1, 25.0)]:
        mem = {
            0x04317900: u64(pi_va), pi_va: f32(3.14159265),
            cbuf: u16(cnt_seg) + u16(0) + u32(0x10),
            cbuf + 0x10: u8(0) + bytes(7) + f32(1.0) + f32(5.0) + f32(2.0) + f32(10.0),
        }
        h.run_both(0x0293e7a0, x_in={0: cbuf}, s_in={0: f32_bits(fr), 1: f32_bits(99.5)},
                   mem_init=mem, check_v0=True, stubs=e_stubs, label=f"e7a0#nomatch{cnt_e}")
        cnt_e += 1
    # All 19 modes (0..18) across multiple normalized times + invalid mode 19
    for mode in range(19):
        test_ts = [2.0, 4.5, 7.0, 9.5, 12.0] if mode in (6, 9, 12, 13, 14, 15) else [2.0, 6.25, 12.0]
        for fr in test_ts:
            mem = {
                0x04317900: u64(pi_va), pi_va: f32(3.14159265),
                cbuf: u16(1) + u16(0) + u32(0x10),
                cbuf + 0x10: u8(mode) + bytes(7) + f32(-3.5) + f32(14.25) + f32(2.0) + f32(10.0),
            }
            h.run_both(0x0293e7a0, x_in={0: cbuf}, s_in={0: f32_bits(fr), 1: f32_bits(7.0)},
                       mem_init=mem, check_v0=True, stubs=e_stubs, label=f"e7a0#m{mode}_{fr}")
            cnt_e += 1
    print(f"  [PASS] 0x0293e7a0 (EasingCurveEval, modes 0..18): {cnt_e}/{cnt_e}")

    # 7. 0x02910cb0: AnimTransformBasic::AnimatePaneImpl (all 8 FourCC tags!)
    at_va   = HEAP_BASE + 0x4000
    pane_va = HEAP_BASE + 0x4200
    par_va  = HEAP_BASE + 0x4400
    vt_va   = HEAP_BASE + 0x4600
    cont_va = HEAP_BASE + 0x5000
    ext_va  = HEAP_BASE + 0x6000
    sm_va   = HEAP_BASE + 0x6400
    node_va = HEAP_BASE + 0x6600
    pay_va  = HEAP_BASE + 0x6800
    rtti_va = HEAP_BASE + 0x6a00
    grd_va  = HEAP_BASE + 0x6b00
    g2_va   = HEAP_BASE + 0x6b10
    r2_va   = HEAP_BASE + 0x6b20
    pe8_va  = HEAP_BASE + 0x6c00

    v10_va = STUB_BASE + 0x2100
    v30_va = STUB_BASE + 0x2120
    v38_va = STUB_BASE + 0x2140

    def read_cstr(ctx, va):
        if va == 0:
            return b""
        b = ctx.rd(va, 32)
        i = b.find(b"\x00")
        return b[:i] if i >= 0 else b

    def mk_anim_stubs(ext_ret=ext_va, rtti_ret=rtti_va):
        def st_strcmp(ctx, a):
            sa = read_cstr(ctx, ctx.get_x(0))
            sb = read_cstr(ctx, ctx.get_x(1))
            ctx.log.append(("strcmp", sa, sb))
            ctx.set_x(0, 0 if sa == sb else 1)
        def st_df90(ctx, a):
            ctx.log.append(("df90", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, ext_va if (ctx.get_x(1) == 3 and ext_ret == 0) else ext_ret)
        def st_e210(ctx, a):
            ctx.log.append(("e210", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, ext_ret)
        def st_d030(ctx, a):
            ctx.log.append(("d030", ctx.get_x(0), ctx.get_x(1), ctx.get_s_bits(0)))
        def st_d070(ctx, a):
            ctx.log.append(("d070", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_s(0, 12.5)
        def st_e610(ctx, a):
            ctx.log.append(("e610", ctx.get_x(0), ctx.get_x(1), ctx.get_s_bits(0)))
            ctx.set_s(0, 123.75)
        def st_e7a0(ctx, a):
            ctx.log.append(("e7a0", ctx.get_x(0), ctx.get_s_bits(0), ctx.get_s_bits(1)))
            ctx.set_s(0, -5.25)
        def st_v10(ctx, a):
            ctx.log.append(("v10", ctx.get_x(0)))
            ctx.set_x(0, rtti_ret)
        def st_v30(ctx, a):
            ctx.log.append(("v30", ctx.get_x(0), ctx.get_x(1)))
            ctx.set_x(0, 200)
        def st_v38(ctx, a):
            ctx.log.append(("v38", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
        def st_acq(ctx, a):
            ctx.log.append(("acq", ctx.get_x(0)))
            ctx.set_x(0, 1)
        def st_rel(ctx, a):
            ctx.log.append(("rel", ctx.get_x(0)))
            ctx.wr(ctx.get_x(0), u8(1))
        return {
            0x0320f030: st_strcmp,
            0x0292df90: st_df90,
            0x0292e210: st_e210,
            0x0293d030: st_d030,
            0x0293d070: st_d070,
            0x0293e610: st_e610,
            0x0293e7a0: st_e7a0,
            v10_va: st_v10,
            v30_va: st_v30,
            v38_va: st_v38,
            0x0320e3e0: st_acq,
            0x0320e3f0: st_rel,
            0x0320ff00: st_unexp,
        }

    def build_tag_block(fourcc: int, subs: list[bytes]) -> bytes:
        hdr = struct.pack("<IBBBB", fourcc, len(subs), 0, 0, 0)
        off_cur = 8 + len(subs) * 4
        offs = []
        body = bytearray()
        for sb in subs:
            offs.append(off_cur)
            body += sb
            pad = (-len(sb)) & 3
            body += b"\x00" * pad
            off_cur += len(sb) + pad
        return hdr + b"".join(u32(o) for o in offs) + bytes(body)

    def build_sub(idx: int, curve_type: int, nkey: int, payload: bytes = b"") -> bytes:
        return struct.pack("<BBBBHHI", 0, idx, curve_type, 0, nkey, 0, 12) + payload

    cnt_cb0 = 0
    # Case 0: n_tags == 0
    for kind in (0, 2, 4):
        mem = {at_va + 0x20: f32(5.0), cont_va + 0x1c: u8(0) + u8(kind), cont_va + 0x20: u32(0x28)}
        h.run_both(0x02910cb0, x_in={0: at_va, 1: pane_va, 2: cont_va}, mem_init=mem,
                   stubs=mk_anim_stubs(), label=f"cb0#empty_{kind}")
        cnt_cb0 += 1

    # Cases 1..7: FLPA, FLVI (multi-key + eps snap), FLVC, FLMT, FLPS, FLCT, FLWN, FLDS
    flvi_keys = (
        struct.pack("<fHH", 0.0, 1, 0)
        + struct.pack("<fHH", 5.0, 0, 0)
        + struct.pack("<fHH", 10.0, 1, 0)
    )
    tags_data = [
        build_tag_block(0x41504c46, [build_sub(0, 2, 3), build_sub(2, 3, 1)]),      # FLPA
        build_tag_block(0x49564c46, [build_sub(0, 1, 3, flvi_keys)]),               # FLVI
        build_tag_block(0x43564c46, [build_sub(1, 2, 2), build_sub(3, 3, 1)]),      # FLVC
        build_tag_block(0x544d4c46, [build_sub(0, 2, 2), build_sub(1, 3, 1)]),      # FLMT
        build_tag_block(0x53504c46, [build_sub(0, 2, 2), build_sub(2, 3, 1)]),      # FLPS
        build_tag_block(0x54434c46, [build_sub(0, 2, 2), build_sub(1, 3, 1)]),      # FLCT
        build_tag_block(0x4e574c46, [build_sub(0, 2, 1), build_sub(1, 2, 1), build_sub(2, 2, 1), build_sub(3, 2, 1), build_sub(4, 2, 1)]), # FLWN
        build_tag_block(0x53444c46, [build_sub(1, 2, 2)]),                          # FLDS
    ]
    for fr in (0.0, 4.9995, 5.0, 7.5, 10.0, 15.0):
        off_cur = 0x20 + len(tags_data) * 4
        tag_offs = []
        blob = bytearray()
        for td in tags_data:
            tag_offs.append(off_cur)
            blob += td
            pad = (-len(td)) & 3
            blob += b"\x00" * pad
            off_cur += len(td) + pad
        content = bytearray(0x20)
        content[0x1c] = len(tags_data)
        content[0x1d] = 0
        content += b"".join(u32(o) for o in tag_offs) + blob
        mem = {
            at_va + 0x20: f32(fr),
            pane_va: u64(vt_va),
            pane_va + 0x30: f32(1.0) + f32(2.0) + f32(3.0) + f32(4.0),
            pane_va + 0x58: u8(0x03),
            vt_va + 0x10: u64(v10_va), vt_va + 0x30: u64(v30_va), vt_va + 0x38: u64(v38_va),
            cont_va: bytes(content),
            ext_va + 0x18: f32(11.0) + f32(22.0) + f32(33.0) + f32(44.0),
            0x0430e180: u64(grd_va), 0x0430e188: u64(rtti_va),
            0x0430e060: u64(g2_va),  0x0430e068: u64(r2_va),
        }
        h.run_both(0x02910cb0, x_in={0: at_va, 1: pane_va, 2: cont_va},
                   mem_init=mem, check_ranges=[(pane_va, 0x100), (ext_va, 0x40)],
                   stubs=mk_anim_stubs(ext_ret=ext_va if fr != 15.0 else 0),
                   label=f"cb0#alltags_{fr}")
        cnt_cb0 += 1

    # Case 8: FSMA ("body" parent walk AND non-"body" Parts RTTI walk + list relink + guard init)
    for is_body in (False, True):
        for grd_init in (1, 0):
            act_entry = struct.pack("<B7xQf", 0x11, pay_va, 5.0)
            ev_list = struct.pack("<HHI", 1, 0, 8) + act_entry
            fsma_sub = build_sub(0, 0, 1, ev_list)
            fsma_tag = build_tag_block(0x414d5346, [fsma_sub])
            content = bytearray(0x20)
            content[0x1c] = 1
            content[0x1d] = 4  # kind == 4 -> uses offset at +0x20
            content += u32(0x28) + u32(0) + u32(0x2c) + fsma_tag
            # Setup intrusive lists in sm_va: free list at sm+0x90 (has node_va), active list at sm+0x80 (empty)
            mem = {
                at_va + 0x20: f32(5.05),
                pane_va: u64(vt_va),
                pane_va + 0x18: u64(par_va),
                pane_va + 0xb0: b"ChildPane\x00",
                pane_va + 0xe8: u64(pe8_va),
                par_va: u64(vt_va),
                par_va + 0x18: u64(0),
                par_va + 0xb0: b"RootPane\x00",
                pe8_va + 0x18: u64(par_va),
                vt_va + 0x10: u64(v10_va),
                cont_va: bytes(content),
                ext_va + 8: u64(sm_va),
                sm_va + 0x80: u64(sm_va + 0x80) + u64(sm_va + 0x80),
                sm_va + 0x90: u64(node_va) + u64(node_va),
                node_va: u64(sm_va + 0x90) + u64(sm_va + 0x90),
                pay_va: u64(HEAP_BASE + 0x6900) + u64(0x11223344) + u64(0x55667788),
                HEAP_BASE + 0x6900: (b"body\x00" if is_body else b"partA\x00"),
                0x0430e180: u64(grd_va), 0x0430e188: u64(rtti_va),
                0x0430e060: u64(g2_va),  0x0430e068: u64(r2_va),
                grd_va: u8(grd_init), g2_va: u8(grd_init),
            }
            h.run_both(0x02910cb0, x_in={0: at_va, 1: pane_va, 2: cont_va},
                       mem_init=mem, check_ranges=[(sm_va + 0x80, 0x20), (node_va, 0x40), (rtti_va, 8)],
                       stubs=mk_anim_stubs(), label=f"cb0#fsma_b{int(is_body)}_g{grd_init}")
            cnt_cb0 += 1
    print(f"  [PASS] 0x02910cb0 (AnimTransformBasic::AnimatePaneImpl): {cnt_cb0}/{cnt_cb0}")

    # 8. 0x02911eb0: AnimTransformBasic::AnimateExtUserDataImpl (77i)
    eud_va = HEAP_BASE + 0x7000
    cnt_eb = 0
    for ty in (0, 1, 2):
        sub0 = struct.pack("<BBBBHHI", 1, 0, 2, 0, 3, 0, 12)
        tag0 = build_tag_block(0x55444c46, [sub0])
        content = bytearray(0x20)
        content[0x1c] = 1
        content[0x1d] = 2  # uses offset at +0x20
        content += u32(0x28) + u32(0) + u32(0x2c) + tag0
        mem = {
            at_va + 0x20: f32(3.5),
            eud_va + 4: u32(0x20),
            eud_va + 0x0a: u8(ty),
            cont_va: bytes(content),
        }
        h.run_both(0x02911eb0, x_in={0: at_va, 1: eud_va, 2: cont_va},
                   mem_init=mem, check_ranges=[(eud_va, 0x40)],
                   stubs=mk_anim_stubs(), label=f"1eb0#ty{ty}")
        cnt_eb += 1
    print(f"  [PASS] 0x02911eb0 (AnimTransformBasic::AnimateExtUserData): {cnt_eb}/{cnt_eb}")


def test_wave_g_eng3_group3_4_5(h: Harness):
    """Wave G Eng 3 Groups 3, 4, 5: 0x029165e0/f0, 0x02da6c70/4000/5620/5710/cb0660/cb0710/cd51a0/cd51e0/cd5680,
    0x0292acb0, 0x02935010, 0x02b58da0, 0x02b581b0, 0x02902330, 0x029023e0."""
    rng = random.Random(20261207)

    # Group 3: 0x029165e0 & 0x029165f0
    di_va = HEAP_BASE + 0x1000
    cb_va = HEAP_BASE + 0x1400
    pos_va = HEAP_BASE + 0x1800
    sz_va = HEAP_BASE + 0x1810
    tc_va = HEAP_BASE + 0x1900
    cnt65 = 0
    for pc in (0x029165e0, 0x029165f0):
        for w4, has_tc, ch_idxs, f18b in [
            (0, True, (0, 1, 2), 0),
            (2, False, (0, 1, 2), 1),
            (3, True, (0, 1, 2), 0),
            (2, True, (2, 0, -1), 0),
            (3, True, (-1, 0, 1), 1),
        ]:
            tc_raw = b"".join(f32(rng.uniform(-2.0, 2.0)) for _ in range(3 * 8))
            m80 = b"".join(f32(rng.uniform(-5.0, 5.0)) for _ in range(12))
            mem = {
                di_va + 0x80: m80,
                di_va + 0x188: i8(ch_idxs[0]) + i8(ch_idxs[1]) + i8(ch_idxs[2]) + u8(f18b),
                pos_va: f32(12.5) + f32(-34.25),
                sz_va: f32(100.0) + f32(200.0),
                tc_va: tc_raw,
            }
            s_in = {0: f32_bits(0.125), 1: f32_bits(-0.25)} if pc == 0x029165f0 else {}
            h.run_both(pc, x_in={0: di_va, 1: cb_va, 2: pos_va, 3: sz_va, 4: w4, 5: tc_va if has_tc else 0},
                       s_in=s_in, mem_init=mem, check_ranges=[(cb_va, 0x230), (di_va + 0x188, 8)],
                       label=f"{pc:x}#{cnt65}")
            cnt65 += 1
    print(f"  [PASS] 0x029165e0 & 0x029165f0 (DrawInfo::SetupShapeCB): {cnt65}/{cnt65}")

    # Group 4: 0x02da6c70, 0x02da4000, 0x02da5620, 0x02da5710, 0x02cb0660, 0x02cb0710, 0x02cd51a0, 0x02cd51e0, 0x02cd5680
    def mk_log(tag, nargs=1, ret=None):
        def _fn(ctx, a):
            ctx.log.append((tag,) + tuple(ctx.get_x(k) for k in range(nargs)))
            if ret is not None:
                ctx.set_x(0, ret)
        return _fn

    # 0x02da6c70
    job_va = HEAP_BASE + 0x2000
    dvt_va = HEAP_BASE + 0x2100
    dfn_va = STUB_BASE + 0x2200
    h.run_both(0x02da6c70, x_in={0: job_va},
               mem_init={job_va + 0x78: u64(dvt_va), dvt_va: u64(dfn_va)},
               stubs={dfn_va: mk_log("del_invoke", 1)}, label="da6c70")
    print("  [PASS] 0x02da6c70 (eui::DelegateJob::run): 1/1")

    # 0x02da4000
    scr_va = HEAP_BASE + 0x2200
    svt_va = HEAP_BASE + 0x2500
    v60, va8, v68 = STUB_BASE + 0x2220, STUB_BASE + 0x2240, STUB_BASE + 0x2260
    h.run_both(0x02da4000, x_in={0: scr_va},
               mem_init={scr_va: u64(svt_va), svt_va + 0x60: u64(v60), svt_va + 0xa8: u64(va8), svt_va + 0x68: u64(v68)},
               stubs={v60: mk_log("v60", 1), va8: mk_log("va8", 1), v68: mk_log("v68", 1)}, label="da4000")
    print("  [PASS] 0x02da4000 (eui::ScreenBase::calcJob): 1/1")

    # 0x02da5620 (reverse list) & 0x02da5710 (forward list)
    p1, p2, p3 = HEAP_BASE + 0x2600, HEAP_BASE + 0x2700, HEAP_BASE + 0x2800
    off_node = 0x10
    def link_list(head, objs, off):
        m = {head + 0x14: i32(off)}
        if not objs:
            m[head] = u64(head) + u64(head)
            return m
        nodes = [o + off for o in objs]
        m[head] = u64(nodes[-1]) + u64(nodes[0])
        for i, n in enumerate(nodes):
            prv = head if i == 0 else nodes[i - 1]
            nxt = head if i == len(nodes) - 1 else nodes[i + 1]
            m[n] = u64(prv) + u64(nxt)
        return m

    for pc, callee, tag in [(0x02da5620, 0x02cb0660, "Screen::calcPartsState"), (0x02da5710, 0x02cb0710, "Screen::calcPartsPost")]:
        for objs in ([], [p1, p2, p3]):
            mem = link_list(scr_va + 0x1c8, objs, off_node)
            h.run_both(pc, x_in={0: scr_va}, mem_init=mem,
                       stubs={callee: mk_log(tag, 1)}, label=f"{tag}_{len(objs)}")
        print(f"  [PASS] 0x{pc:08x} ({tag}): 2/2")

    # 0x02cb0660 (Parts::calcStateRecursive — recursive!)
    sm1, sm2 = HEAP_BASE + 0x2900, HEAP_BASE + 0x2980
    pvt = HEAP_BASE + 0x2a00
    v58 = STUB_BASE + 0x2280
    mem660 = {p1: u64(pvt), p2: u64(pvt), pvt + 0x58: u64(v58)}
    mem660.update(link_list(p1 + 0x60, [sm1, sm2], 8))
    mem660.update(link_list(p1 + 0x38, [p2], 0x10))
    mem660.update(link_list(p2 + 0x60, [], 8))
    mem660.update(link_list(p2 + 0x38, [], 0x10))
    h.run_both(0x02cb0660, x_in={0: p1}, mem_init=mem660,
               stubs={0x02cd51a0: mk_log("sm_calc", 1), v58: mk_log("v58", 1)},
               recursive_stub=True, label="cb0660_tree")
    print("  [PASS] 0x02cb0660 (eui::Parts::calcStateRecursive): 1/1")

    # 0x02cb0710 (Parts::calcPostRecursive — recursive!)
    l2_hdr, l3_hdr = HEAP_BASE + 0x2b00, HEAP_BASE + 0x2b40
    i1, i2, i3 = HEAP_BASE + 0x2c00, HEAP_BASE + 0x2c40, HEAP_BASE + 0x2c80
    ivt = HEAP_BASE + 0x2d00
    v20 = STUB_BASE + 0x22a0
    mem710 = {
        i1: u64(ivt), i2: u64(ivt), i3: u64(ivt), ivt + 0x20: u64(v20),
        p1 + 0x168: u64(l2_hdr), p1 + 0x170: u64(l3_hdr),
        p2 + 0x168: u64(0), p2 + 0x170: u64(0),
    }
    mem710.update(link_list(p1 + 0x150, [i1], 8))
    mem710.update(link_list(l2_hdr, [i2], 8))
    mem710.update(link_list(l3_hdr, [i3], 8))
    mem710.update(link_list(p1 + 0x38, [p2], 0x10))
    mem710.update(link_list(p2 + 0x150, [], 8))
    mem710.update(link_list(p2 + 0x38, [], 0x10))
    h.run_both(0x02cb0710, x_in={0: p1}, mem_init=mem710,
               stubs={v20: mk_log("item_v20", 1)}, recursive_stub=True, label="cb0710_tree")
    print("  [PASS] 0x02cb0710 (eui::Parts::calcPostRecursive): 1/1")

    # 0x02cd51a0, 0x02cd51e0, 0x02cd5680 (StateMachine)
    sm_obj = HEAP_BASE + 0x3000
    sm_vt  = HEAP_BASE + 0x3100
    lis1   = HEAP_BASE + 0x3200
    lis_vt = HEAP_BASE + 0x3240
    sv30, sv38, sv40, sv50, sv60, sv68 = [STUB_BASE + 0x2300 + i * 0x20 for i in range(6)]
    lv08, lv10 = STUB_BASE + 0x2400, STUB_BASE + 0x2420

    # 0x02cd5680 cases (same state vs diff state, pending clear, v60 returns 0x80000000 vs 7)
    cnt680 = 0
    for cur_st, nxt_st, pend, v60_ret in [
        (1, 2, 2, 0x80000000),
        (3, 3, 5, 7),
        (1, 4, 9, 8),
    ]:
        mem = {
            sm_obj: u64(sm_vt),
            sm_obj + 0x20: u8(0) + u8(1) + u16(0) + u32(cur_st) + u32(nxt_st) + u32(pend) + u32(10) + u32(5),
            sm_vt + 0x38: u64(sv38), sm_vt + 0x40: u64(sv40), sm_vt + 0x60: u64(sv60),
            lis1: u64(lis_vt), lis_vt + 8: u64(lv08), lis_vt + 0x10: u64(lv10),
        }
        mem.update(link_list(sm_obj + 0x48, [lis1], 0x10))
        h.run_both(0x02cd5680, x_in={0: sm_obj, 1: 1}, mem_init=mem, check_ranges=[(sm_obj, 0x50)],
                   stubs={sv38: mk_log("v38", 3), sv40: mk_log("v40", 4), sv60: mk_log("v60", 4, ret=v60_ret),
                          lv08: mk_log("lv08", 3), lv10: mk_log("lv10", 4)},
                   label=f"cd5680#{cnt680}")
        cnt680 += 1
    print(f"  [PASS] 0x02cd5680 (eui::StateMachine::changeState): {cnt680}/{cnt680}")

    # 0x02cd51e0 & 0x02cd51a0 cases
    cnt51 = 0
    for pc_sm, nm in [(0x02cd51e0, "calcLoop"), (0x02cd51a0, "calc")]:
        for flag20, pend, v50_ret in [(0, 0x80000000, 0), (0, 0x80000000, 1), (1, 0x80000000, 0), (1, 9, 0)]:
            def mk_chg():
                def _fn(ctx, a):
                    step = sum(1 for e in ctx.log if e[0] == "chg") + 1
                    ctx.log.append(("chg", ctx.get_x(0), ctx.get_x(1), step))
                    # On 1st changeState, transition cur_st from 1 -> 2, on 2nd back to 1 (triggers ring cycle break!)
                    st = 2 if step == 1 else 1
                    ctx.wr(sm_obj + 0x24, u32(st))
                    ctx.wr(sm_obj + 0x20, u8(0))
                return _fn
            mem = {
                sm_obj: u64(sm_vt),
                sm_obj + 0x20: u8(flag20) + u8(0) + u16(0) + u32(1) + u32(2) + u32(pend) + u32(10) + u32(5),
                sm_vt + 0x30: u64(sv30), sm_vt + 0x38: u64(sv38), sm_vt + 0x50: u64(sv50), sm_vt + 0x68: u64(sv68),
                lis1: u64(lis_vt), lis_vt + 8: u64(lv08),
            }
            mem.update(link_list(sm_obj + 0x48, [lis1], 0x10))
            def mk_v68():
                def _fn(ctx, a):
                    ctx.log.append(("v68", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
                    ctx.set_x(0, 7)
                return _fn
            h.run_both(pc_sm, x_in={0: sm_obj}, mem_init=mem, check_ranges=[(sm_obj, 0x50)],
                       stubs={sv30: mk_log("v30", 1), sv38: mk_log("v38", 3),
                              sv50: mk_log("v50", 3, ret=v50_ret), sv68: mk_v68(),
                              lv08: mk_log("lv08", 3), 0x02cd5680: mk_chg()},
                       label=f"{nm}#{cnt51}")
            cnt51 += 1
    print(f"  [PASS] 0x02cd51a0 & 0x02cd51e0 (eui::StateMachine::calc): {cnt51}/{cnt51}")

    # Group 5a: 0x0292acb0 (Material::SetupProjectionTexGen — all 4 modes + all 3 size modes + singular/inv)
    mat_va = HEAP_BASE + 0x4000
    blob_va = HEAP_BASE + 0x4100
    di2_va = HEAP_BASE + 0x4400
    c0_va = HEAP_BASE + 0x4600
    c8_va = HEAP_BASE + 0x4680
    cb2_va = HEAP_BASE + 0x4800
    gm_va = HEAP_BASE + 0x4c00
    psz_va = HEAP_BASE + 0x4d00
    prp_va = HEAP_BASE + 0x4d40
    tex2_va = HEAP_BASE + 0x4e00
    tvt2_va = HEAP_BASE + 0x4e40
    tv20_va = STUB_BASE + 0x2500
    ang_half_va = HEAP_BASE + 0x5000
    deg180_va = HEAP_BASE + 0x5010
    sctab_va = HEAP_BASE + 0x5200

    # Build real 256-entry SinCosSampleTable on heap
    import math
    sc_raw = bytearray()
    for i in range(256):
        a0 = i * (2.0 * math.pi / 256.0)
        a1 = (i + 1) * (2.0 * math.pi / 256.0)
        s0, c0 = math.sin(a0), math.cos(a0)
        sc_raw += struct.pack("<ffff", s0, c0, math.sin(a1) - s0, math.cos(a1) - c0)

    def st_tv20(ctx, a):
        sret = ctx.get_x(8)
        ctx.log.append(("tv20", ctx.get_x(0)))
        ctx.wr(sret, u16(512) + u16(256))

    acb_stubs = {
        tv20_va: st_tv20,
        0x02939900: mk_log("9900", 1),
        0x02939980: mk_log("9980", 1),
    }
    cnt_acb = 0
    for gen_ty in (3, 4, 5, 6):
        for w27, w21, singular in [(1, 0, False), (2, 1, False), (0, 2, False), (5, 0, False), (5, 1, True), (1, 3, False)]:
            # m10: texMapCnt=3 (bits 0..1), texSrtCnt=3 (bits 2..3)
            m10 = (3) | (3 << 2)
            # TexMap array at blob+0 (3*16=0x30), TexSRT at blob+0x30 (3*20=0x3c), TexGen at blob+0x6c (3*16)
            blob = bytearray(0x100)
            for ti in range(3):
                struct.pack_into("<Q", blob, ti * 16 + 8, tex2_va if (ti != 2 or gen_ty != 3) else 0)
                struct.pack_into("<5f", blob, 0x30 + ti * 0x14,
                                 rng.uniform(-1.0, 1.0), rng.uniform(-1.0, 1.0),
                                 rng.uniform(-180.0, 180.0), rng.uniform(0.5, 2.0), rng.uniform(0.5, 2.0))
                blob[0x6c + ti * 16 + 1] = gen_ty
            gm = [0.0] * 12 if singular else [rng.uniform(-2.0, 2.0) for _ in range(12)]
            proj = [rng.uniform(-2.0, 2.0) for _ in range(16)]
            mv   = [rng.uniform(-2.0, 2.0) for _ in range(12)]
            mem = {
                mat_va + 0x10: u32(m10), mat_va + 0x18: u64(blob_va), mat_va + 0x30: u32(0x10),
                blob_va: bytes(blob),
                di2_va + 0x10: b"".join(f32(x) for x in proj),
                di2_va + 0x80: b"".join(f32(x) for x in mv),
                di2_va + 0xc0: u64(c0_va), di2_va + 0xc8: u64(c8_va),
                di2_va + 0x108: f32(1280.0) + f32(720.0),
                c0_va + 0x28: f32(640.0) + f32(360.0),
                c8_va + 0x38: u64(cb2_va),
                gm_va: b"".join(f32(x) for x in gm),
                psz_va: f32(320.0) + f32(180.0),
                prp_va: f32(10.0) + f32(-20.0) + f32(1.5) + f32(0.75) + u8(w27),
                tex2_va: u64(tvt2_va), tvt2_va + 0x20: u64(tv20_va),
                0x043179e0: u64(ang_half_va), ang_half_va: u32(0x80000000),
                0x043178e0: u64(deg180_va), deg180_va: f32(180.0),
                0x043179e8: u64(sctab_va), sctab_va: bytes(sc_raw),
            }
            h.run_both(0x0292acb0, x_in={0: mat_va, 1: di2_va, 2: gm_va, 3: psz_va, 4: prp_va, 5: w21},
                       mem_init=mem, check_ranges=[(cb2_va, 0x200)], stubs=acb_stubs,
                       label=f"acb0#g{gen_ty}_w{w27}_i{w21}_s{int(singular)}")
            cnt_acb += 1
    print(f"  [PASS] 0x0292acb0 (Material::SetupProjectionTexGen): {cnt_acb}/{cnt_acb}")

    # Group 5b: 0x02935010 (Parts::HasLayout, 4i leaf)
    for v_d8 in (0, 0x06401234):
        h.run_both(0x02935010, x_in={0: HEAP_BASE + 0x6000},
                   mem_init={HEAP_BASE + 0x60d8: u64(v_d8)}, check_x0=True, label=f"35010_{v_d8:#x}")
    print("  [PASS] 0x02935010 (nn::ui2d::Parts::HasLayout): 2/2")

    # Group 5c: 0x02b58da0 & 0x02b581b0 (eui::TextBox::BuildTextImpl / BuildText)
    tbx = HEAP_BASE + 0x7000
    tvt = HEAP_BASE + 0x7200
    fnt = HEAP_BASE + 0x7300
    fvt = HEAP_BASE + 0x7340
    x24_str = HEAP_BASE + 0x7400
    x24_vt = HEAP_BASE + 0x7440
    x22_obj = HEAP_BASE + 0x7500
    x22_vt = HEAP_BASE + 0x7540
    svt27_va = HEAP_BASE + 0x7600
    svt21_va = HEAP_BASE + 0x7680
    ch_va = HEAP_BASE + 0x7700

    fn_f58, fn_f28, fn_t178, fn_s18, fn_x22_78 = [STUB_BASE + 0x2600 + i * 0x20 for i in range(5)]

    cnt_8da0 = 0
    for has_font, s8_h, ruby_ret, v178_ret, w6_in in [
        (False, 50.0, 0, 0, 10),
        (True, 10.0, 1, 0, 5),      # s1 < 0 -> lines=1
        (True, 120.0, 0, 0, 5),     # s1 >= 0 -> lines > 1
        (True, 100.0, 1, 1, -1),    # v178 == 1, w6 < 0
        (True, 100.0, 0, 1, 12),    # v178 == 1, w6 >= 0
    ]:
        def mk_x22_78():
            def _fn(ctx, a):
                sp = ctx.get_sp()
                a8 = struct.unpack("<I", ctx.rd(sp, 4))[0]
                a9 = struct.unpack("<Q", ctx.rd(sp + 8, 8))[0]
                a10 = struct.unpack("<Q", ctx.rd(sp + 16, 8))[0]
                b_a9 = ctx.rd(a9, 3)
                ctx.log.append(("x22_78", ctx.get_x(0), ctx.get_x(3), ctx.get_x(4), ctx.get_x(6), ctx.get_x(7), a8, b_a9, a10))
                ctx.set_x(0, 77)
            return _fn
        def mk_9907a0():
            def _fn(ctx, a):
                ctx.log.append(("9907a0", ctx.get_x(0)))
        def mk_s18():
            def _fn(ctx, a):
                ctx.log.append(("s18", ctx.get_x(0)))
        stubs_8d = {
            0x0293cb70: mk_log("cb70", 1, ret=(fnt if has_font else 0)),
            fn_f58: mk_log("f58", 1, ret=24),
            fn_f28: mk_log("f28", 1, ret=20),
            0x02930000: mk_log("30000", 2, ret=ruby_ret),
            fn_t178: mk_log("t178", 1, ret=v178_ret),
            fn_s18: mk_log("s18", 1),
            fn_x22_78: mk_x22_78(),
            0x029907a0: mk_log("9907a0", 1),
            0x02b56ee0: mk_log("6ee0", 3),
            0x02b5fdf0: mk_log("fdf0", 7),
        }
        mem = {
            tbx: u64(tvt), tbx + 0x54: f32(s8_h), tbx + 0xfc: f32(28.0) + f32(4.0), tbx + 0x108: u64(x22_obj),
            tvt + 0x178: u64(fn_t178),
            fnt: u64(fvt), fvt + 0x28: u64(fn_f28), fvt + 0x58: u64(fn_f58),
            x24_str: u64(x24_vt), x24_str + 8: u64(HEAP_BASE + 0x7800), x24_str + 0x10: u32(0x100),
            x24_vt + 0x18: u64(fn_s18),
            x22_obj: u64(x22_vt), x22_vt + 0x78: u64(fn_x22_78),
            0x042d5c88: u64(svt21_va), 0x0431b168: u64(svt27_va),
            svt27_va + 0x10 + 0x18: u64(fn_s18),
            0x042d14d0: u64(ch_va), ch_va: u16(0),
        }
        h.run_both(0x02b58da0,
                   x_in={0: tbx, 1: x24_str, 2: HEAP_BASE + 0x7900, 3: HEAP_BASE + 0x7980,
                         4: HEAP_BASE + 0x7a00, 5: 15, 6: w6_in & 0xFFFFFFFF, 7: 3},
                   stack_args={0: u64(0x12345678)},
                   mem_init=mem, check_x0=True, stubs=stubs_8d, label=f"8da0#{cnt_8da0}")
        cnt_8da0 += 1
    print(f"  [PASS] 0x02b58da0 (eui::TextBox::BuildTextImpl): {cnt_8da0}/{cnt_8da0}")

    # 0x02b581b0 wrapper
    def st_8da0_wrap(ctx, a):
        a9 = struct.unpack("<Q", ctx.rd(ctx.get_sp(), 8))[0]
        ctx.log.append(("8da0", ctx.get_x(0), ctx.get_x(7), a9))
        ctx.set_x(0, 42)
    h.run_both(0x02b581b0, x_in={0: tbx, 1: 1, 2: 2, 3: 3, 4: 4, 5: 5, 6: 6, 7: 0xff},
               stack_args={0: u64(0xdeadbeef)},
               mem_init={tbx + 0x15c: u8(0x7f)}, check_ranges=[(tbx + 0x15c, 4)],
               check_x0=True, stubs={0x02b58da0: st_8da0_wrap}, label="81b0_wrap")
    print("  [PASS] 0x02b581b0 (eui::TextBox::BuildText): 1/1")

    # Group 5d: 0x02902330 & 0x029023e0 (CharWriter::PrintGlyph / PrintGlyphImpl)
    cw_va = HEAP_BASE + 0x8000
    gl_va = HEAP_BASE + 0x8100
    fn_va = HEAP_BASE + 0x8200
    fn_vt = HEAP_BASE + 0x8240
    db_va = HEAP_BASE + 0x8300
    ga_va = HEAP_BASE + 0x8500
    fv20, fv28, fv110 = STUB_BASE + 0x2700, STUB_BASE + 0x2720, STUB_BASE + 0x2740

    # 0x02902330
    cnt330 = 0
    for fixed_w in (0, 1):
        for lb in (-3, 0, 4):
            def st_23e0(ctx, a):
                ctx.log.append(("23e0", ctx.get_x(0), ctx.get_x(1), ctx.get_s_bits(0)))
            mem = {
                cw_va + 0x0c: f32(1.25), cw_va + 0x14: f32(42.5),
                cw_va + 0x20: f32(18.0), cw_va + 0x38: u8(fixed_w),
                gl_va + 8: i16(lb), gl_va + 0x0c: u16(14),
            }
            h.run_both(0x02902330, x_in={0: cw_va, 1: gl_va}, mem_init=mem,
                       check_ranges=[(cw_va + 0x14, 4)], check_v0=True,
                       stubs={0x029023e0: st_23e0}, label=f"2330#fw{fixed_w}_lb{lb}")
            cnt330 += 1
    print(f"  [PASS] 0x02902330 (CharWriter::PrintGlyph): {cnt330}/{cnt330}")

    # 0x029023e0
    cnt3e0 = 0
    for lin in (0, 1):
        for cap, cur_cnt in [(4, 4), (4, 1)]:
            def st_3620(ctx, a):
                ctx.log.append(("3620", ctx.get_x(0), ctx.get_s_bits(0)))
            mem = {
                cw_va + 0x00: u32(0x11223344) + u32(0x55667788),
                cw_va + 0x0c: f32(1.5) + f32(2.0) + f32(10.0) + f32(25.0),
                cw_va + 0x24: f32(0.75),
                cw_va + 0x28: u64(fn_va) + u64(db_va),
                cw_va + 0x39: u8(0x05),
                fn_va: u64(fn_vt), fn_va + 9: u8(lin),
                fn_vt + 0x20: u64(fv20), fn_vt + 0x28: u64(fv28), fn_vt + 0x110: u64(fv110),
                db_va + 0x98: u32(cap) + u32(cur_cnt) + u64(ga_va),
                gl_va + 0x0a: u16(12) + u16(14) + u16(10) + u16(16) + u16(18) + u16(256) + u16(128) + u16(32) + u16(48),
                gl_va + 0x1f: u8(0x03),
                gl_va + 0x20: u64(0x0640abc0),
            }
            h.run_both(0x029023e0, x_in={0: cw_va, 1: gl_va}, s_in={0: f32_bits(15.25)},
                       mem_init=mem, check_ranges=[(db_va + 0x98, 0x10), (ga_va, 0x100)],
                       stubs={fv20: mk_log("fv20", 1, ret=16), fv28: mk_log("fv28", 1, ret=24),
                              fv110: mk_log("fv110", 1, ret=lin), 0x02903620: st_3620},
                       label=f"23e0#lin{lin}_cnt{cur_cnt}")
            cnt3e0 += 1
    print(f"  [PASS] 0x029023e0 (CharWriter::PrintGlyphImpl): {cnt3e0}/{cnt3e0}")


def test_wave_h_eng3_pack(h: Harness):
    """Wave H Eng 3: 30 new EUI / Pane subclass vfn_98 / TextBox COLD callee PCs (0-ULP bit-exact)."""
    rng = random.Random(0x57415648)

    def mk_log(name, nargs=1, ret=None):
        def fn(ctx, a):
            ctx.log.append((name, *[ctx.get_x(i) for i in range(nargs)]))
            if ret is not None:
                ctx.set_x(0, ret)
        return fn

    # ---- 1. 0x02dd44a0 (eui::System::getAltDrawContext, 5i) ----
    sys_ptr = HEAP_BASE + 0x1000
    sys_obj = HEAP_BASE + 0x1100
    for val in (0, 0x06412340, 0x0655aa00):
        h.run_both(0x02dd44a0,
                   mem_init={0x0431b518: u64(sys_ptr), sys_ptr: u64(sys_obj), sys_obj + 0x438: u64(val)},
                   check_x0=True, label=f"2dd44a0#{val:#x}")
    print("  [PASS] 0x02dd44a0 (eui::System::getAltDrawContext): 3/3")

    # ---- 2. 0x02b74000 (eui::DrawInfo::bindContextBuffers, 4i) ----
    di_va = HEAP_BASE + 0x1800
    for ctx_va in (HEAP_BASE + 0x2000, HEAP_BASE + 0x3450):
        h.run_both(0x02b74000, x_in={0: ctx_va, 1: di_va},
                   check_ranges=[(di_va + 0xc8, 16)], label=f"2b74000#{ctx_va:#x}")
    print("  [PASS] 0x02b74000 (eui::DrawInfo::bindContextBuffers): 2/2")

    # ---- 3. 0x02efde80 (gsys::LayerMgr::getLayerChecked, 46i) ----
    mgr_slot = HEAP_BASE + 0x2000
    mgr_obj  = HEAP_BASE + 0x2100
    arr_va   = HEAP_BASE + 0x2200
    lyr0     = HEAP_BASE + 0x2300
    lyr1     = HEAP_BASE + 0x2400
    lvt      = HEAP_BASE + 0x2500
    gva      = HEAP_BASE + 0x2600
    rtti_obj = HEAP_BASE + 0x2620
    rtti_vt  = HEAP_BASE + 0x2640
    fn_rtti  = STUB_BASE + 0x3000
    cnt_ef = 0
    for guard_init in (1, 0):
        for acq_ret in ((0,) if guard_init else (0, 1)):
            for idx_in in (0, 1, 5, -1):
                for rtti_ok in (0, 1):
                    def st_acq(ctx, a, ar=acq_ret):
                        ctx.log.append(("acq", ctx.get_x(0)))
                        ctx.set_x(0, ar)
                    mem = {
                        0x042e8158: u64(mgr_slot), mgr_slot: u64(mgr_obj),
                        mgr_obj + 0x20: u32(3), mgr_obj + 0x28: u64(arr_va),
                        arr_va + 0: u64(lyr0), arr_va + 8: u64(lyr1), arr_va + 16: u64(0),
                        lyr0: u64(lvt), lyr1: u64(lvt), lvt + 0x10: u64(fn_rtti),
                        0x042e8160: u64(gva), gva: u8(guard_init),
                        0x042e8168: u64(rtti_obj), 0x042e8170: u64(rtti_vt),
                    }
                    stubs = {
                        0x0320e3e0: st_acq,
                        0x0320e3f0: mk_log("rel", 1),
                        fn_rtti: mk_log("rtti", 2, ret=rtti_ok),
                    }
                    h.run_both(0x02efde80, x_in={0: idx_in & 0xFFFFFFFF}, mem_init=mem,
                               check_ranges=[(rtti_obj, 8)], check_x0=True, stubs=stubs,
                               label=f"2efde80#{cnt_ef}")
                    cnt_ef += 1
    print(f"  [PASS] 0x02efde80 (gsys::LayerMgr::getLayerChecked): {cnt_ef}/{cnt_ef}")

    # ---- 4. 0x02931f70 (nn::ui2d::PaneCaptureEffect::Calculate, 139i) ----
    cap_eff = HEAP_BASE + 0x3000
    pane_p  = HEAP_BASE + 0x3200
    di_p    = HEAP_BASE + 0x3400
    obj18   = HEAP_BASE + 0x3600
    vt18    = HEAP_BASE + 0x3640
    res21   = HEAP_BASE + 0x3700
    vt21    = HEAP_BASE + 0x3740
    rn_a    = HEAP_BASE + 0x3800
    rn_b    = HEAP_BASE + 0x3820
    g1_va   = HEAP_BASE + 0x3840
    g2_va   = HEAP_BASE + 0x3850
    t_va    = HEAP_BASE + 0x3860
    t_par   = HEAP_BASE + 0x3870
    fn_v48  = STUB_BASE + 0x3040
    fn_v0   = STUB_BASE + 0x3060
    cnt_1f70 = 0
    for has_f8 in (0, HEAP_BASE + 0x3900):
        for has_f58 in (0, HEAP_BASE + 0x3940):
            for guard1 in (1, 0):
                for rtti_hit in (0, 1):
                    def st_df90(ctx, a):
                        kind = ctx.get_x(1)
                        ctx.log.append(("df90", ctx.get_x(0), kind))
                        ctx.set_x(0, (HEAP_BASE + 0x3900) if kind == 3 else (HEAP_BASE + 0x3940))
                    def st_21a0(ctx, a):
                        ctx.log.append(("21a0", ctx.get_x(0), ctx.get_x(1), ctx.rd(di_p + 0x80, 48), ctx.rd(di_p + 0x18b, 1)))
                    def st_2360(ctx, a):
                        ctx.log.append(("2360", ctx.get_x(0), ctx.get_x(1), ctx.rd(di_p + 0x80, 48), ctx.rd(di_p + 0x18b, 1)))
                    mem = {
                        cap_eff + 0: u64(pane_p), cap_eff + 8: u64(has_f8),
                        cap_eff + 0x18: u64(obj18 if rtti_hit or guard1 == 0 else 0),
                        cap_eff + 0x58: u64(has_f58),
                        pane_p + 0x70: bytes(range(0x10, 0x40)),
                        di_p + 0x18b: u8(1),
                        obj18: u64(vt18), vt18 + 0x48: u64(fn_v48),
                        res21: u64(vt21), res21 + 0x158: u8(0x04), vt21: u64(fn_v0),
                        rn_a: u64(t_va if rtti_hit else rn_b), rn_b: u64(0),
                        0x04318e68: u64(g1_va), g1_va: u8(guard1),
                        0x04318cb0: u64(g2_va), g2_va: u8(0),
                        0x04318e60: u64(t_va), 0x04318cb8: u64(t_par),
                    }
                    stubs = {
                        0x0292df90: st_df90,
                        0x029321a0: st_21a0,
                        0x02932360: st_2360,
                        fn_v48: mk_log("v48", 1, ret=res21),
                        fn_v0: mk_log("v0", 1, ret=rn_a),
                        0x0320e3e0: mk_log("acq", 1, ret=1),
                        0x0320e3f0: mk_log("rel", 1),
                    }
                    h.run_both(0x02931f70, x_in={0: cap_eff, 1: di_p}, mem_init=mem,
                               check_ranges=[(cap_eff, 0x60), (di_p + 0x80, 0x34), (di_p + 0x188, 8),
                                             (res21 + 0x158, 4), (t_va, 8), (t_par, 8)],
                               stubs=stubs, label=f"2931f70#{cnt_1f70}")
                    cnt_1f70 += 1
    print(f"  [PASS] 0x02931f70 (nn::ui2d::PaneCaptureEffect::Calculate): {cnt_1f70}/{cnt_1f70}")

    # ---- 5. 0x029a34f0 (sead::ReadWriteLock::~ReadWriteLock, 10i) ----
    rw_va = HEAP_BASE + 0x4000
    h.run_both(0x029a34f0, x_in={0: rw_va}, stubs={0x029a37e0: mk_log("37e0", 1)}, label="29a34f0")
    print("  [PASS] 0x029a34f0 (sead::ReadWriteLock::~ReadWriteLock): 1/1")

    # ---- 6. 0x02967c90 (sead::ListImpl::popBack, 20i) ----
    lst_va = HEAP_BASE + 0x4200
    n1, n2 = HEAP_BASE + 0x4240, HEAP_BASE + 0x4280
    for cnt_in in (0, -1, 1, 2):
        mem = {
            lst_va + 0: u64(n1), lst_va + 8: u64(n2), lst_va + 0x10: i32(cnt_in),
            n1 + 0: u64(n2 if cnt_in == 2 else 0), n1 + 8: u64(lst_va),
            n2 + 0: u64(0), n2 + 8: u64(n1),
        }
        h.run_both(0x02967c90, x_in={0: lst_va}, mem_init=mem,
                   check_ranges=[(lst_va, 0x18), (n1, 0x18), (n2, 0x18)],
                   check_x0=True, label=f"2967c90#{cnt_in}")
    print("  [PASS] 0x02967c90 (sead::ListImpl::popBack): 4/4")

    # ---- 7 & 8. 0x029679b0 & 0x02967a20 (sead::operator delete / delete[], 25i) ----
    hm_slot = HEAP_BASE + 0x4400
    hm_obj  = HEAP_BASE + 0x4420
    hp_obj  = HEAP_BASE + 0x4460
    hp_vt   = HEAP_BASE + 0x44a0
    fn_hfr  = STUB_BASE + 0x3080
    for pc_del in (0x029679b0, 0x02967a20):
        cnt_d = 0
        for mgr_v in (0, hm_obj):
            for ptr_v in (0, HEAP_BASE + 0x4500):
                for found_hp in (0, hp_obj):
                    mem = {
                        0x042d08a8: u64(hm_slot), hm_slot: u64(mgr_v),
                        hp_obj: u64(hp_vt), hp_vt + 0x38: u64(fn_hfr),
                    }
                    stubs = {
                        0x028f9ca0: mk_log("raw_free", 1),
                        0x02988e90: mk_log("find_hp", 2, ret=found_hp),
                        fn_hfr: mk_log("hp_free", 2),
                    }
                    h.run_both(pc_del, x_in={0: ptr_v}, mem_init=mem, stubs=stubs,
                               label=f"{pc_del:#x}#{cnt_d}")
                    cnt_d += 1
        print(f"  [PASS] 0x{pc_del:08x} (sead::operator delete): {cnt_d}/{cnt_d}")

    # ---- 9. 0x02da6c80 (eui::Job::~Job, 47i) ----
    job_va = HEAP_BASE + 0x4600
    jvt_va = HEAP_BASE + 0x4700
    pop_seq = {}
    def st_pop(ctx, a):
        lst = ctx.get_x(0)
        ctx.log.append(("pop", lst))
        cnt_off = lst + 0x10
        cur_c = struct.unpack("<I", ctx.rd(cnt_off, 4))[0]
        ctx.wr(cnt_off, u32(max(0, cur_c - 1)))
        ctx.set_x(0, (lst + 0x200 + cur_c * 0x10) if cur_c > 0 else 0)
    for c0, c1, c2 in [(0, 0, 0), (2, 1, 2)]:
        mem = {
            0x04321f30: u64(jvt_va),
            job_va + 0x70: u32(c0) + i32(0x10),
            job_va + 0x58: u32(c1) + i32(0x18),
            job_va + 0x40: u32(c2) + i32(0x20),
        }
        h.run_both(0x02da6c80, x_in={0: job_va}, mem_init=mem,
                   check_ranges=[(job_va, 0x80)],
                   stubs={0x02967c90: st_pop, 0x029679b0: mk_log("del", 1)},
                   label=f"2da6c80#{c0}_{c1}_{c2}")
    print("  [PASS] 0x02da6c80 (eui::Job::~Job): 2/2")

    # ---- 10. 0x02cac6a0 (eui::PartsBuffer::finalize, 16i) ----
    pb_va = HEAP_BASE + 0x4900
    pb_vt = HEAP_BASE + 0x4940
    fn_p18 = STUB_BASE + 0x30a0
    cnt_ca = 0
    for active in (0, 1):
        for buf8 in (0, HEAP_BASE + 0x4a00):
            mem = {pb_va: u64(pb_vt), pb_va + 8: u64(buf8), pb_va + 0x16: u8(active), pb_vt + 0x18: u64(fn_p18)}
            h.run_both(0x02cac6a0, x_in={0: pb_va}, mem_init=mem, check_ranges=[(pb_va, 0x20)],
                       stubs={fn_p18: mk_log("p18", 1), 0x02967a20: mk_log("del_arr", 1)},
                       label=f"2cac6a0#{cnt_ca}")
            cnt_ca += 1
    print(f"  [PASS] 0x02cac6a0 (eui::PartsBuffer::finalize): {cnt_ca}/{cnt_ca}")

    # ---- 11-13. 0x0294b010, 0x0292a1a0, 0x0292ac90 ----
    win_va = HEAP_BASE + 0x5000
    wvt_va = HEAP_BASE + 0x5040
    fn_w70 = STUB_BASE + 0x30c0
    for w2_in in (0, 1, 2, 0xff):
        mem = {win_va: u64(wvt_va), wvt_va + 0x70: u64(fn_w70)}
        h.run_both(0x0294b010, x_in={0: win_va, 1: 0x1234, 2: w2_in}, mem_init=mem,
                   stubs={fn_w70: mk_log("w70", 3)}, label=f"294b010#{w2_in}")
    print("  [PASS] 0x0294b010 (nn::ui2d::Window::vt[+0x78] thunk): 4/4")

    mat_va = HEAP_BASE + 0x5100
    di_cb  = HEAP_BASE + 0x5180
    cb_hdr = HEAP_BASE + 0x5280
    for pc_cb, off in ((0x0292a1a0, 0x30), (0x0292ac90, 0x34)):
        for base_v in (0, 0x06440000):
            mem = {mat_va + off: u32(0x180), di_cb + 0xc8: u64(cb_hdr), cb_hdr + 0x38: u64(base_v)}
            h.run_both(pc_cb, x_in={0: mat_va, 1: di_cb}, mem_init=mem, check_x0=True,
                       label=f"{pc_cb:#x}#{base_v:#x}")
    print("  [PASS] 0x0292a1a0 & 0x0292ac90 (Material GetVtxCB/GetPixCB): 4/4")

    # ---- 14. 0x02cd6480 (eui::TextBoxEx::Calculate, 74i) ----
    tbx = HEAP_BASE + 0x6000
    tvt = HEAP_BASE + 0x6200
    di6 = HEAP_BASE + 0x6300
    eui_slot = HEAP_BASE + 0x6400
    eui_obj  = HEAP_BASE + 0x6500
    eui_400  = HEAP_BASE + 0x6950
    eui_10   = HEAP_BASE + 0x6980
    p188_va  = HEAP_BASE + 0x6a00
    fn_t58   = STUB_BASE + 0x3100
    cnt_cd = 0
    for len112, fnt_r, m58_r, mode178, fl114, b3d, cnt38, p188_en, b1c in [
        (0, 1, 1, 0, 0, 0, 10, 0, 0),
        (5, 0, 1, 0, 0, 0, 10, 0, 0),
        (5, 1, 0, 0, 0, 0, 10, 0, 0),
        (5, 1, 1, 0, 0, 0, 10, 0, 0),
        (5, 1, 1, 0, 4, 0, 10, 0, 0),
        (5, 1, 1, 1, 0, 0, 10, 0, 0),
        (5, 1, 1, 1, 0, 1, 10, 0, 0),
        (5, 1, 1, 2, 0, 0, 10, 0, 0),
        (5, 1, 1, 2, 0, 0, 2,  0, 0),
        (5, 1, 1, 2, 0, 1, 10, 1, 1),
        (5, 1, 1, 0, 0, 0, 10, 1, 0),
    ]:
        mem = {
            tbx: u64(tvt), tbx + 0x112: u16(len112), tbx + 0x114: u16(fl114),
            tbx + 0x148: u64(HEAP_BASE + 0x6b00),
            tbx + 0x178: u32(mode178), tbx + 0x17c: u32(5),
            tbx + 0x188: u64(p188_va if p188_en else 0),
            p188_va + 0x1c: u8(b1c),
            tvt + 0x58: u64(fn_t58),
            di6 + 0xd0: u64(0x06499000),
            0x042d0c80: u64(eui_slot), eui_slot: u64(eui_obj),
            eui_obj + 0x400: u64(eui_400), eui_400 + 0x10: u64(eui_10),
            eui_10 + 0x38: u32(cnt38), eui_10 + 0x3d: u8(b3d),
        }
        stubs = {
            0x0292edc0: mk_log("edc0", 4),
            0x0293cb70: mk_log("cb70", 1, ret=(HEAP_BASE + 0x6c00 if fnt_r else 0)),
            fn_t58: mk_log("t58", 2, ret=(HEAP_BASE + 0x6c40 if m58_r else 0)),
            0x02cd65b0: mk_log("65b0", 1),
            0x029028c0: mk_log("28c0", 2),
            0x0292ff10: mk_log("ff10", 1, ret=HEAP_BASE + 0x6c80),
            0x029288f0: mk_log("88f0", 2),
            0x02cd6300: mk_log("6300", 2),
        }
        h.run_both(0x02cd6480, x_in={0: tbx, 1: di6, 2: HEAP_BASE + 0x6d00, 3: 3},
                   mem_init=mem, stubs=stubs, label=f"2cd6480#{cnt_cd}")
        cnt_cd += 1
    print(f"  [PASS] 0x02cd6480 (eui::TextBoxEx::Calculate): {cnt_cd}/{cnt_cd}")

    # ---- 15 & 16. 0x02b61410 & 0x02b62470 (CapturePane::Calculate, 93i & 79i) ----
    cp_va  = HEAP_BASE + 0x7000
    cp_di  = HEAP_BASE + 0x7200
    cp_ctx = HEAP_BASE + 0x7400
    proj_r = HEAP_BASE + 0x7500
    cnt_14 = 0
    for d3, d4, b58, b59, w50, h54, b28_after in [
        (0, 0, 1, 255, 100.0, 50.0, 0),
        (1, 0, 0, 255, 100.0, 50.0, 0),
        (1, 0, 1, 0,   100.0, 50.0, 0),
        (1, 0, 1, 255, 0.0,   50.0, 0),
        (0, 1, 1, 255, 100.0, 0.0,  1),
        (1, 0, 1, 255, 128.0, 64.0, 1),
        (0, 1, 1, 128, -40.0, 80.0, 0),
    ]:
        def st_75a0(ctx, a):
            ctx.log.append(("75a0", ctx.get_x(0), *[ctx.get_s_bits(i) for i in range(6)]))
        def st_6ce0(ctx, a):
            ctx.log.append(("6ce0", ctx.get_x(0)))
            ctx.set_x(0, proj_r)
        def st_6d20(ctx, a):
            ctx.log.append(("6d20", ctx.get_x(0), ctx.rd(ctx.get_x(1), 64)))
        def st_edc0_set28(ctx, a, v28=b28_after):
            ctx.log.append(("edc0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))
            ctx.wr(cp_ctx + 0x28, u8(v28))
        mem = {
            cp_va + 0x50: f32(w50) + f32(h54),
            cp_va + 0x58: u8(b58) + u8(b59),
            cp_va + 0xd2: u8(0x41) + u8(d3) + u8(d4) + u8(0),
            cp_di + 0x10: bytes(range(0x20, 0x60)),
            cp_ctx + 0x1f: u8(0x01), cp_ctx + 0x28: u8(0x01),
            proj_r: bytes(range(0x80, 0xc0)),
        }
        stubs = {
            0x029a75a0: st_75a0, 0x029a6ce0: st_6ce0, 0x029a6c50: mk_log("6c50", 1),
            0x02916d20: st_6d20, 0x0292edc0: st_edc0_set28,
        }
        h.run_both(0x02b61410, x_in={0: cp_va, 1: cp_di, 2: cp_ctx, 3: 5}, mem_init=mem,
                   check_ranges=[(cp_va + 0xd0, 8), (cp_ctx + 0x1c, 0x10)], stubs=stubs,
                   label=f"2b61410#{cnt_14}")
        h.run_both(0x02b62470, x_in={0: cp_va, 1: cp_di, 2: cp_ctx, 3: 5}, mem_init=mem,
                   check_ranges=[(cp_ctx + 0x1c, 0x10)], stubs=stubs,
                   label=f"2b62470#{cnt_14}")
        cnt_14 += 1
    print(f"  [PASS] 0x02b61410 & 0x02b62470 (CapturePane::Calculate): {cnt_14 * 2}/{cnt_14 * 2}")

    # ---- 17. 0x02b67fd0 (eui::BlurPicture::Calculate, 58i) ----
    bp_va   = HEAP_BASE + 0x8000
    bp_mat  = HEAP_BASE + 0x8500
    bp_blob = HEAP_BASE + 0x8600
    cnt_7fd = 0
    for trial in range(16):
        w10 = rng.randint(0, 0x3ffff)
        idx_378 = trial % 4
        # Compute safe random blob big enough for max possible offset (~0x400)
        blob = bytes(rng.getrandbits(8) for _ in range(0x600))
        def st_9600(ctx, a):
            ctx.log.append(("9600", ctx.get_x(0), ctx.get_x(1), ctx.get_s_bits(0)))
        mem = {
            bp_va + 0x100: u64(HEAP_BASE + 0x8e00), bp_va + 0x378: u8(idx_378),
            bp_mat + 0x10: u32(w10), bp_mat + 0x18: u64(bp_blob),
            bp_blob: blob,
        }
        stubs = {
            0x0292ff10: mk_log("ff10", 1, ret=bp_mat),
            0x02949600: st_9600,
            0x02935620: mk_log("pic_calc", 4),
        }
        h.run_both(0x02b67fd0, x_in={0: bp_va, 1: HEAP_BASE + 0x8f00, 2: HEAP_BASE + 0x8f40, 3: trial},
                   mem_init=mem, stubs=stubs, label=f"2b67fd0#{trial}")
        cnt_7fd += 1
    print(f"  [PASS] 0x02b67fd0 (eui::BlurPicture::Calculate): {cnt_7fd}/{cnt_7fd}")

    # ---- 18. 0x02b79630 (eui::ScrollListPane::Calculate, 70i) ----
    sl_va = HEAP_BASE + 0x9000
    ch_a  = HEAP_BASE + 0x9200
    ch_b  = HEAP_BASE + 0x9300
    cnt_96 = 0
    for bdd, b58, b59, bdf, cb_ret, d4, d8 in [
        (0, 1, 255, 0, 0, 10.0, 10.0),
        (1, 0, 255, 0, 1, 10.0, 10.0),
        (1, 1, 0,   0, 1, 10.0, 10.0),
        (1, 5, 255, 0, 1, 12.5, 4.25),
        (1, 1, 255, 0, 0, 12.5, 4.25),
        (1, 5, 255, 1, 1, -3.5, 8.75),
        (1, 1, 255, 1, 0, float("nan"), 1.0),
    ]:
        mem = {
            sl_va + 0x20: u64(ch_b) + u64(ch_a),
            sl_va + 0x58: u8(b58) + u8(b59),
            sl_va + 0xd4: f32(d4) + f32(d8),
            sl_va + 0xdd: u8(bdd) + u8(0) + u8(bdf),
            ch_a + 0: u64(sl_va + 0x20) + u64(ch_b),
            ch_a + 0x28: f32(100.0) + f32(200.0), ch_a + 0x50: u8(0x01),
            ch_b + 0: u64(ch_a) + u64(sl_va + 0x20),
            ch_b + 0x28: f32(-50.5) + f32(75.25), ch_b + 0x50: u8(0x02),
        }
        stubs = {
            0x02b79d20: mk_log("9d20", 1, ret=cb_ret),
            0x02b797e0: mk_log("97e0", 1, ret=cb_ret),
            0x02b7a260: mk_log("a260", 1),
            0x0292edc0: mk_log("edc0", 4),
        }
        h.run_both(0x02b79630, x_in={0: sl_va, 1: HEAP_BASE + 0x9400, 2: HEAP_BASE + 0x9480, 3: 3},
                   mem_init=mem, check_ranges=[(sl_va + 0xd4, 0x10), (ch_a, 0x60), (ch_b, 0x60)],
                   stubs=stubs, label=f"2b79630#{cnt_96}")
        cnt_96 += 1
    print(f"  [PASS] 0x02b79630 (eui::ScrollListPane::Calculate): {cnt_96}/{cnt_96}")

    # ---- 19. 0x02920500 (nn::ui2d::CapturePane::Calculate, 92i) ----
    c20_p  = HEAP_BASE + 0xa000
    c20_di = HEAP_BASE + 0xa200
    fn_cb  = STUB_BASE + 0x3140
    cnt_20 = 0
    for w50, h54, has_cb in [(128.0, 64.0, 0), (256.5, -120.25, 1), (0.0, 64.0, 0), (128.0, 0.0, 1)]:
        def st_6d20_log(ctx, a):
            ctx.log.append(("6d20", ctx.get_x(0), ctx.rd(ctx.get_x(1), 64)))
        def st_f010(ctx, a):
            ctx.log.append(("f010", ctx.get_x(1)))
            ctx.wr(ctx.get_x(0), bytes(range(0x30, 0x60)))
        mem = {
            c20_p + 0x50: f32(w50) + f32(h54),
            c20_p + 0x58: u8(0x03),
            c20_di + 0x10: bytes(range(0x10, 0x50)),
            c20_di + 0x168: u64(fn_cb if has_cb else 0) + u64(0x0640abcd),
        }
        stubs = {
            0x02916d20: st_6d20_log, 0x0293f010: st_f010,
            0x0292edc0: mk_log("edc0", 4), fn_cb: mk_log("cb", 3),
        }
        h.run_both(0x02920500, x_in={0: c20_p, 1: c20_di, 2: HEAP_BASE + 0xa500, 3: 3},
                   mem_init=mem, check_ranges=[(c20_p + 0x58, 0x50)], stubs=stubs,
                   label=f"2920500#{cnt_20}")
        cnt_20 += 1
    print(f"  [PASS] 0x02920500 (nn::ui2d::CapturePane::Calculate): {cnt_20}/{cnt_20}")

    # ---- 20. 0x0249bd80 (App::CustomPane::Calculate, 36i) ----
    ap_va = HEAP_BASE + 0xb000
    ap_d8 = HEAP_BASE + 0xb200
    cnt_bd = 0
    for has_d8 in (0, 1):
        def st_7f70(ctx, a):
            p_x8 = struct.unpack("<Q", ctx.rd(ctx.get_x(0), 8))[0]
            ctx.log.append(("7f70", p_x8, ctx.rd(ctx.get_x(1), 12)))
            ctx.wr(ctx.get_x(1), f32(77.25))
        def st_be10(ctx, a):
            ctx.log.append(("be10", ctx.get_x(0), ctx.get_x(1), ctx.get_s_bits(0), ctx.get_s_bits(1)))
        mem = {
            ap_va + 0xd8: u64(ap_d8 if has_d8 else 0),
            ap_d8 + 0x50: f32(33.5), ap_d8 + 0x5a: u8(0xc8),
        }
        stubs = {0x024c7f70: st_7f70, 0x0249be10: st_be10, 0x0292edc0: mk_log("edc0", 4)}
        h.run_both(0x0249bd80, x_in={0: ap_va, 1: HEAP_BASE + 0xb400, 2: HEAP_BASE + 0xb480, 3: 7},
                   mem_init=mem, stubs=stubs, label=f"249bd80#{cnt_bd}")
        cnt_bd += 1
    print(f"  [PASS] 0x0249bd80 (App::CustomPane::Calculate): {cnt_bd}/{cnt_bd}")

    # ---- 21 & 22. 0x024c2740 & 0x024c28b0 (App::BalloonTextPane::Calculate / Impl) ----
    bp2   = HEAP_BASE + 0xc000
    bp2vt = HEAP_BASE + 0xc200
    ch2   = HEAP_BASE + 0xc300
    ch2vt = HEAP_BASE + 0xc450
    e0_va = HEAP_BASE + 0xc500
    mgr2s = HEAP_BASE + 0xc600
    mgr2o = HEAP_BASE + 0xc620
    mgr2v = HEAP_BASE + 0xc660
    g60   = HEAP_BASE + 0xc700
    g70   = HEAP_BASE + 0xc710
    rt68  = HEAP_BASE + 0xc720
    rt78  = HEAP_BASE + 0xc730
    fn_e0 = STUB_BASE + 0x3180
    fn_50 = STUB_BASE + 0x31a0
    fn_48 = STUB_BASE + 0x31c0
    fn_c10 = STUB_BASE + 0x31e0
    cnt_27 = 0
    for w24_r, w0_r, d2, d4, e0_en, g60_v, w3_in in [
        (1, 1, 0, 1, 0, 1, 1),
        (1, 0, 1, 0, 1, 1, 0),
        (0, 1, 0, 0, 0, 0, 1),
        (1, 1, 1, 1, 0, 1, 0),
    ]:
        mem = {
            0x0430e2d8: u64(mgr2s), mgr2s: u64(0x06401111),
            bp2: u64(bp2vt), bp2 + 0x28: u64(ch2 + 8),
            bp2 + 0x58: u8(0x81), bp2 + 0xd2: u8(d2), bp2 + 0xd4: u8(d4),
            bp2 + 0xe0: u64(e0_va if e0_en else 0),
            bp2vt + 0xe0: u64(fn_e0),
            mgr2o: u64(mgr2v), mgr2v + 0x50: u64(fn_50), mgr2v + 0x48: u64(fn_48),
            ch2: u64(ch2vt), ch2vt + 0x10: u64(fn_c10),
            0x0430e060: u64(g60), g60: u8(g60_v), 0x0430e068: u64(rt68),
        }
        stubs = {
            0x024c4550: mk_log("4550", 1, ret=mgr2o),
            fn_e0: mk_log("fe0", 1, ret=w24_r),
            fn_50: mk_log("f50", 1, ret=w0_r),
            fn_48: mk_log("f48", 1),
            fn_c10: mk_log("fc10", 1),
            0x0320e3e0: mk_log("acq", 1, ret=1),
            0x0320e3f0: mk_log("rel", 1),
            0x024c28b0: mk_log("28b0", 4),
            0x0292edc0: mk_log("edc0", 4),
        }
        h.run_both(0x024c2740, x_in={0: bp2, 1: HEAP_BASE + 0xc800, 2: HEAP_BASE + 0xc900, 3: w3_in},
                   mem_init=mem, check_ranges=[(bp2 + 0x58, 4), (rt68, 8)], stubs=stubs,
                   label=f"24c2740#{cnt_27}")
        cnt_27 += 1
    print(f"  [PASS] 0x024c2740 (App::BalloonTextPane::Calculate): {cnt_27}/{cnt_27}")

    # 0x024c28b0
    di_b2  = HEAP_BASE + 0xd000
    tbl_s  = HEAP_BASE + 0xd200
    tbl_o  = HEAP_BASE + 0xd300
    ud1_va = HEAP_BASE + 0xd100
    ud2_va = HEAP_BASE + 0xd140
    cnt_28 = 0
    for g70_v, ud1_mode, top_eq, bot_eq in [
        (1, 1, 0, 0),
        (1, 2, 1, 0),
        (1, 0, 1, 1),
        (0, 1, 0, 1),
    ]:
        # ud1_mode: 1 => ud1 returns valid idx=3; 2 => ud1 idx=0x90 (>=0x75); 0 => ud1 returns NULL -> uses ud2
        def st_3000(ctx, a, um=ud1_mode):
            key = ctx.get_x(1)
            ctx.log.append(("3000", ctx.get_x(0), key))
            if key == 0x03976f9d:
                ctx.set_x(0, ud1_va if um != 0 else 0)
            else:
                ctx.set_x(0, ud2_va)
        def st_6d20_b2(ctx, a):
            ctx.log.append(("6d20", ctx.get_x(0), ctx.rd(ctx.get_x(1), 64)))
        col_bytes = bytes([0x44, 0x33, 0x22, 0x11]) # [e0+0x90..0x93]=0x11,0x22,0x33,0x44 -> c0=44,c1=33,c2=22,c3=11
        mem = {
            bp2: u64(bp2vt), bp2 + 0x28: u64(ch2 + 8), bp2 + 0xe0: u64(e0_va),
            e0_va + 0x80: u64(0x0640aa00),
            ch2: u64(ch2vt), ch2vt + 0x10: u64(fn_c10),
            ch2 + 0xe8: (col_bytes if top_eq else b"\x01\x02\x03\x04"),
            ch2 + 0xec: (col_bytes if bot_eq else b"\x05\x06\x07\x08"),
            ch2 + 0x114: u16(0x0001),
            di_b2 + 0x10: bytes(range(0x10, 0x50)),
            0x0430e070: u64(g70), g70: u8(g70_v), 0x0430e078: u64(rt78),
            0x0430e060: u64(g60), g60: u8(0), 0x0430e068: u64(rt68),
            0x0430ecf8: u64(tbl_s), tbl_s: u64(tbl_o),
            tbl_o + 0x3e18 + 0: u32(0x44332211),
            tbl_o + 0x3e18 + 12: u32(0x44332211),
            ud1_va + 4: u32(8), ud1_va + 8: i32(3 if ud1_mode == 1 else 0x90),
            ud2_va + 4: u32(8), ud2_va + 8: u32(0x44) + u32(0x33) + u32(0x22) + u32(0x11),
            0x042e8bf8: u64(0x03a3e2c4),
        }
        stubs = {
            fn_c10: mk_log("fc10", 1, ret=rt78),
            0x0320e3e0: mk_log("acq", 1, ret=1),
            0x0320e3f0: mk_log("rel", 1),
            0x02930000: st_3000,
            0x029a5400: mk_log("5400", 1),
            0x029a7520: mk_log("7520", 1),
            0x0247d0a0: mk_log("d0a0", 0, ret=3),
            0x024ce590: mk_log("e590", 5),
            0x029a6c70: mk_log("6c70", 1, ret=proj_r),
            0x02916d20: st_6d20_b2,
            0x0292edc0: mk_log("edc0", 4),
            0x029a6c50: mk_log("6c50", 1),
            0x029a4dd0: mk_log("4dd0", 1),
        }
        h.run_both(0x024c28b0, x_in={0: bp2, 1: di_b2, 2: HEAP_BASE + 0xd080, 3: 3},
                   mem_init=mem, check_ranges=[(e0_va + 0x90, 4), (ch2 + 0xe8, 8), (ch2 + 0x114, 2), (rt68, 8), (rt78, 8)],
                   stubs=stubs, label=f"24c28b0#{cnt_28}")
        cnt_28 += 1
    print(f"  [PASS] 0x024c28b0 (App::BalloonTextPane::CalcImpl): {cnt_28}/{cnt_28}")

    # ---- 23. 0x02930000 (nn::ui2d::Pane::FindUserData, 39i) ----
    ud_pane = HEAP_BASE + 0x12000
    ud_blk  = HEAP_BASE + 0x12100
    key_va  = HEAP_BASE + 0x12200
    def st_strcmp(ctx, a):
        s0 = ctx.get_x(0)
        s1 = ctx.get_x(1)
        ctx.log.append(("strcmp", s0, s1))
        if s0 == 0 or s1 == 0:
            ctx.set_x(0, 1)
            return
        b0 = ctx.rd(s0, 16).split(b"\x00", 1)[0]
        b1 = ctx.rd(s1, 16).split(b"\x00", 1)[0]
        ctx.set_x(0, 0 if b0 == b1 else (1 if b0 > b1 else 0xffffffff))
    cnt_3000 = 0
    for has_a8, f60, n_ent, target_s in [
        (0, 0, 0, b"RubyOff\x00"),
        (1, 1, 1, b"RubyOff\x00"),
        (1, 0, 0, b"RubyOff\x00"),
        (1, 0, 3, b"RubyOff\x00"),
        (1, 1, 3, b"HitMe\x00"),
        (1, 0, 3, b"Missing\x00"),
    ]:
        base_e = ud_blk + (0x18 if f60 else 0xc)
        mem = {
            ud_pane + 0xa8: u64(ud_blk if has_a8 else 0),
            ud_pane + 0x60: u32(f60),
            ud_blk + 8: u16(n_ent),
            key_va: target_s,
            base_e + 0x00: u32(0),
            base_e + 0x0c: u32(0x40), base_e + 0x4c: b"HitMe\x00",
            base_e + 0x18: u32(0x50), base_e + 0x68: b"RubyOff\x00",
        }
        h.run_both(0x02930000, x_in={0: ud_pane, 1: key_va}, mem_init=mem,
                   check_x0=True, stubs={0x0320f030: st_strcmp}, label=f"2930000#{cnt_3000}")
        cnt_3000 += 1
    print(f"  [PASS] 0x02930000 (nn::ui2d::Pane::FindUserData): {cnt_3000}/{cnt_3000}")

    # ---- 24 & 25. 0x029907a0 & 0x02b56ee0 ----
    sw_va = HEAP_BASE + 0x12400
    sb_va = HEAP_BASE + 0x12500
    for slen in (1, 16, 0x800):
        mem = {sw_va + 8: u64(sb_va), sw_va + 0x10: i32(slen), sb_va + slen * 2 - 2: u16(0xbeef)}
        h.run_both(0x029907a0, x_in={0: sw_va}, mem_init=mem,
                   check_ranges=[(sb_va + slen * 2 - 2, 2)], label=f"29907a0#{slen}")
    print("  [PASS] 0x029907a0 (BufferedSafeStringW::assureTerminationImpl): 3/3")

    sp_va = HEAP_BASE + 0x12480
    h.run_both(0x02b56ee0, x_in={0: sp_va, 1: 42, 2: 0x06412340},
               check_ranges=[(sp_va, 16)], label="2b56ee0")
    print("  [PASS] 0x02b56ee0 (eui::TextSpan::init): 1/1")

    # ---- 26 & 27. 0x0290ac80 & 0x0290acd0 ----
    tw_va = HEAP_BASE + 0x13000
    h.run_both(0x0290ac80, x_in={0: tw_va},
               mem_init={0x042f4d68: u64(0x06488800)},
               check_ranges=[(tw_va, 0x70)],
               stubs={0x029021d0: mk_log("21d0", 1)}, label="290ac80")
    h.run_both(0x0290acd0, x_in={0: tw_va},
               stubs={0x02902200: mk_log("2200", 1)}, label="290acd0")
    print("  [PASS] 0x0290ac80 & 0x0290acd0 (TextWriterBase ctor/dtor): 2/2")

    # ---- 28. 0x02b58870 (eui::TextBox::CalcMaxLineCount, 44i) ----
    tb_mc  = HEAP_BASE + 0x13200
    fn_mc  = HEAP_BASE + 0x13400
    fvt_mc = HEAP_BASE + 0x13440
    f58_mc = STUB_BASE + 0x3200
    f28_mc = STUB_BASE + 0x3220
    cnt_88 = 0
    for has_f, h54, fsz, spc, lh_r, fh_r in [
        (0, 100.0, 24.0, 4.0, 24, 24),
        (1, 10.0,  24.0, 4.0, 24, 24),
        (1, 100.0, 24.0, 4.0, 24, 24),
        (1, 100.0, 24.0, -30.0, 24, 24),
        (1, 100.0, 24.0, -24.0, 24, 24), # div by 0 -> +Inf
        (1, float("nan"), 24.0, 4.0, 24, 24),
    ]:
        mem = {
            tb_mc + 0x54: f32(h54), tb_mc + 0xfc: f32(fsz), tb_mc + 0x100: f32(spc),
            fn_mc: u64(fvt_mc), fvt_mc + 0x58: u64(f58_mc), fvt_mc + 0x28: u64(f28_mc),
        }
        stubs = {
            0x0293cb70: mk_log("cb70", 1, ret=(fn_mc if has_f else 0)),
            f58_mc: mk_log("f58", 1, ret=lh_r),
            f28_mc: mk_log("f28", 1, ret=fh_r),
        }
        h.run_both(0x02b58870, x_in={0: tb_mc}, mem_init=mem, check_x0=True,
                   stubs=stubs, label=f"2b58870#{cnt_88}")
        cnt_88 += 1
    print(f"  [PASS] 0x02b58870 (eui::TextBox::CalcMaxLineCount): {cnt_88}/{cnt_88}")

    # ---- 29. 0x0290d4d0 (nn::font::WordWrapping::CalculateWordWrapping, 171i) ----
    ww_out = HEAP_BASE + 0x14000
    ww_dst = HEAP_BASE + 0x14100
    ww_src = HEAP_BASE + 0x14200
    ww_cb  = HEAP_BASE + 0x14400
    ww_cfg = HEAP_BASE + 0x14480
    def st_memcpy(ctx, a):
        d, s, n = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
        ctx.log.append(("memcpy", d, s, n))
        if n:
            ctx.wr(d, ctx.rd(s, n))
    cnt_ww = 0
    for cap, text_u16, max_l, trim_sp, brk_step in [
        (0,  "Hello", 0, 0, 3),
        (16, "",      0, 0, 3),
        (32, "Hello World", 0, 1, 5),       # wraps at space (class 0x27!)
        (32, "Line1\nLine2", 0, 0, 5),      # explicit newline
        (32, "AA   ", 0, 1, 2),             # trailing spaces skipped to src_end
        (5,  "ABCDEFGHIJ", 0, 0, 8),        # dst capacity overflow
        (32, "Line1 Line2 Line3", 1, 1, 5), # max_lines reached
        (32, "AB CD", 3, 1, 2),             # multi-line clean end
    ]:
        def st_cee0(ctx, a, step=brk_step):
            cur, end = ctx.get_x(0), ctx.get_x(1)
            ctx.log.append(("cee0", cur, end, ctx.get_x(2), ctx.get_x(3)))
            # Advance up to step chars or until \n or end-2
            p = cur
            lim = min(end - 2, cur + step * 2)
            while p < lim:
                ch = struct.unpack("<H", ctx.rd(p, 2))[0]
                if ch == 0x0a:
                    break
                p += 2
            ctx.set_x(0, p)
        enc = text_u16.encode("utf-16-le") + b"\x00\x00"
        mem = {
            ww_src: enc,
            ww_cfg + 0: i32(max_l), ww_cfg + 4: u8(trim_sp),
        }
        h.run_both(0x0290d4d0,
                   x_in={0: ww_out, 1: ww_dst, 2: cap, 3: ww_src, 4: len(text_u16), 5: ww_cb, 6: ww_cfg},
                   mem_init=mem, check_ranges=[(ww_out, 4), (ww_dst, 0x60)],
                   check_x0=True, stubs={0x0290cee0: st_cee0, 0x0320e430: st_memcpy},
                   label=f"290d4d0#{cnt_ww}")
        cnt_ww += 1
    print(f"  [PASS] 0x0290d4d0 (nn::font::WordWrapping::CalculateWordWrapping): {cnt_ww}/{cnt_ww}")

    # ---- 30. 0x02b5fdf0 (eui::TextBox::FormatWrappedText, 93i) ----
    ft_out = HEAP_BASE + 0x15000
    ft_dst = HEAP_BASE + 0x15040
    ft_spn = HEAP_BASE + 0x15100
    ft_tbx = HEAP_BASE + 0x15200
    ft_tvt = HEAP_BASE + 0x15400
    ft_p60 = HEAP_BASE + 0x15500
    ft_pvt = HEAP_BASE + 0x15540
    fn_128 = STUB_BASE + 0x3260
    fn_o60 = STUB_BASE + 0x3280
    fn_o68 = STUB_BASE + 0x32a0
    cnt_fd = 0
    for w5_lim, w6_fl, ww_ret in [(0, 0, 1), (1, 1, 0), (1, 0, 3)]:
        def st_ac80(ctx, a):
            ctx.log.append(("ac80", ctx.get_x(0)))
            ctx.wr(ctx.get_x(0) + 0x58, u64(ft_p60))
        def st_128(ctx, a):
            ctx.log.append(("v128", ctx.get_x(0), ctx.get_x(1)))
            ctx.wr(ctx.get_x(1) + 0x00, bytes(range(0x10, 0x68)))
            ctx.wr(ctx.get_x(1) + 0x58, u64(ft_p60))
        def st_d4d0(ctx, a, ret=ww_ret):
            cfg_b = ctx.rd(ctx.get_x(6), 8)
            ctx.log.append(("d4d0", ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4), cfg_b))
            ctx.set_x(0, ret)
        mem = {
            ft_spn + 0: u64(HEAP_BASE + 0x15600), ft_spn + 8: u32(12),
            ft_tbx: u64(ft_tvt), ft_tbx + 0x50: f32(320.0),
            ft_tvt + 0x128: u64(fn_128),
            ft_p60: u64(ft_pvt), ft_pvt + 0x60: u64(fn_o60), ft_pvt + 0x68: u64(fn_o68),
            0x0431b2a8: u64(HEAP_BASE + 0x15700),
        }
        stubs = {
            0x0290ac80: st_ac80, fn_128: st_128,
            fn_o60: mk_log("o60", 4), fn_o68: mk_log("o68", 4),
            0x02b58870: mk_log("8870", 1, ret=4),
            0x0290d4d0: st_d4d0, 0x0290acd0: mk_log("acd0", 1),
        }
        h.run_both(0x02b5fdf0,
                   x_in={0: ft_out, 1: ft_dst, 2: 256, 3: ft_spn, 4: ft_tbx, 5: w5_lim, 6: w6_fl},
                   mem_init=mem, check_x0=True, stubs=stubs, label=f"2b5fdf0#{cnt_fd}")
        cnt_fd += 1
    print(f"  [PASS] 0x02b5fdf0 (eui::TextBox::FormatWrappedText): {cnt_fd}/{cnt_fd}")


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert main_nso.exists(), f"main NSO not found at {main_nso}"

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        n = lib.test_t30_count()
        pcs = [lib.test_t30_pc(i) for i in range(n)]
        expected = [
            0x02a27e80, 0x01fe5d70, 0x02c805d0, 0x02dd44c0,
            0x02dd4560, 0x02da4db0, 0x02b58190, 0x0293c550,
            0x0292d2b0, 0x0290f010, 0x0290f130, 0x029369e0,
            0x0294bee0, 0x0294baf0, 0x0294bd90, 0x02b57f30,
            0x0293bc60, 0x0292fb20,
            0x02d9f660, 0x02dd3b00, 0x02b78c00, 0x02b73f80,
            0x02b73ff0, 0x02da4cd0, 0x02da6790, 0x02da6600,
            0x02da66e0, 0x02a27dd0, 0x02a2b790,
            0x0292f4c0, 0x0293b810, 0x0290b720, 0x0290b690,
            0x02da6870, 0x02da6970, 0x02da6a10, 0x02da6b50,
            0x02da7430, 0x02da7440, 0x02da75a0,
            # Wave F2 (20 new PCs)
            0x029a3520, 0x029a35d0, 0x02da5680, 0x02da5780,
            0x02cf1740, 0x0291c2e0, 0x0291c360, 0x0291b2b0,
            0x02930240, 0x0293b610, 0x029028d0, 0x02902b10,
            0x02902c90, 0x02902e20, 0x029030b0, 0x02903340,
            0x02936b20, 0x0292b810, 0x0292cd70, 0x0292d010,
            # Wave F Eng 5 Part 1 & 3 (16 new PCs)
            0x02da50f0, 0x02cf1590, 0x02b6b600, 0x02cf1860,
            0x02910ad0, 0x02b69d50, 0x0266ed00, 0x02145260,
            0x02308160, 0x02da51f0, 0x02cb0850, 0x0292d0f0,
            0x02916eb0, 0x02916ec0, 0x02b61fe0, 0x02b62820,
            # Wave F Eng 5 Part 2 (14 new PCs)
            0x02da5170, 0x02cf1600, 0x02935620, 0x0292ca00,
            0x02930430, 0x02935c10, 0x02935d90, 0x029288f0,
            0x0294b020, 0x0294b310, 0x0294b6e0, 0x0294ba20,
            0x02930350, 0x029235f0,
            # Wave F Eng 5 Part 2b (6 new PCs)
            0x02b58000, 0x029096c0, 0x0290a7d0, 0x0290c0f0,
            0x02909e90, 0x0290b7b0,
            # Wave G Eng 3 (25 new PCs)
            0x0292df90, 0x0292e210, 0x0293d030, 0x0293d070,
            0x0293e610, 0x0293e7a0, 0x02910cb0, 0x02911eb0,
            0x029165e0, 0x029165f0,
            0x02da6c70, 0x02da4000, 0x02da5620, 0x02da5710,
            0x02cb0660, 0x02cb0710, 0x02cd51a0, 0x02cd51e0,
            0x02cd5680,
            0x0292acb0, 0x02935010, 0x02b58da0, 0x02b581b0,
            0x02902330, 0x029023e0,
            # Wave H Eng 3 (30 new PCs)
            0x02dd44a0, 0x02b74000, 0x02efde80, 0x02931f70,
            0x029a34f0, 0x02967c90, 0x029679b0, 0x02967a20,
            0x02da6c80, 0x02cac6a0,
            0x0294b010, 0x0292a1a0, 0x0292ac90, 0x02cd6480,
            0x02b61410, 0x02b62470, 0x02b67fd0, 0x02b79630,
            0x02920500, 0x0249bd80, 0x024c28b0, 0x024c2740,
            0x02930000, 0x029907a0, 0x02b56ee0, 0x0290ac80,
            0x0290acd0, 0x02b58870, 0x0290d4d0, 0x02b5fdf0,
        ]
        assert pcs == expected, f"Registered PC list mismatch:\n  got:      {[hex(p) for p in pcs]}\n  expected: {[hex(p) for p in expected]}"
        print(f"=== Tier-30 UI Draw GAP + Wave C2/C+/F2 HLE Unicorn Bit-Exact Diff Suite ({n} PCs) ===")

        h = Harness(main_nso, lib)
        test_02a27e80(h)
        test_01fe5d70(h)
        test_02c805d0(h)
        test_02dd44c0(h)
        test_02dd4560(h)
        test_02da4db0(h)
        test_02b58190(h)
        test_0293c550(h)
        test_0292d2b0(h)
        test_0290f010(h)
        test_0290f130(h)
        test_029369e0(h)
        test_0294bee0(h)
        test_0294baf0(h)
        test_0294bd90(h)
        test_02b57f30(h)
        test_0293bc60(h)
        test_0292fb20(h)
        test_02d9f660(h)
        test_02dd3b00(h)
        test_02b78c00(h)
        test_02b73f80(h)
        test_02b73ff0(h)
        test_02da4cd0(h)
        test_02da6790(h)
        test_02da6600_and_02da66e0(h)
        test_02a27dd0(h)
        test_02a2b790(h)
        test_0292f4c0(h)
        test_0293b810(h)
        test_0290b720_and_0290b690(h)
        test_eui_jobmgr_pack(h)
        test_wave_f2_rwlock_and_eui_layout(h)
        test_wave_f2_textbox_and_dispstring(h)
        test_wave_f2_picture_and_material(h)
        test_wave_f_part1_and_draw_cold(h)
        test_wave_f_part2_layout_pic_win(h)
        test_wave_f_part2b_dialogue_textbox(h)
        test_wave_g_eng3_group1_anim(h)
        test_wave_g_eng3_group3_4_5(h)
        test_wave_h_eng3_pack(h)

        # Wave I Fix 1C: Verify non-standalone 0x02da75a0 GX2-gated atomic OR & weak fallback wake
        test_wave_i_02da75a0_non_standalone(Path(td))
        print("  [PASS] Wave I 0x02da75a0 GX2-gated atomic OR + weak t12_eui_wake_workers: 4/4")

        # Wave W.4 Eng W4.4: Verify Frame-1 SPACE substitution is NEVER cached in s_t30_tb_print_cache
        # and fontll_hle_bump_epoch / loader_font_update_epoch / x1_mgr+0x38 invalidate stale entries!
        test_wave_w4_tb_print_cache_space_sub_and_epoch(Path(td))
        print("  [PASS] Wave W.4 s_t30_tb_print_cache SPACE-sub guard + epoch invalidation: 6/6")

        print(f"=== ALL {h.passed} UNICORN DIFFERENTIAL TESTS + 10 NON-STANDALONE TESTS PASSED (0 mismatches / 0 ULP, {n} PCs) ===")


def test_wave_i_02da75a0_non_standalone(tmpdir: Path):
    """Verify non-standalone hle_game_02da75a0 strips bit 0, gates bit 1 on !g_gx2_replaying,
    atomically ORs [mgr+0x858] without clobbering existing bits, and wakes only newly set bits."""
    harness_c = tmpdir / "t30_wave_i_75a0.c"
    harness_c.write_text(r"""
#include <stdint.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"
#include "acnh_perf_hooks.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;
AcnhPhaseTimers g_acnh_phase_timers;
volatile uint32_t g_gx2_replaying = 0u;
volatile uint32_t g_acnh_render_trace_active = 0u;
bool acnh_render_trace_active_slow(void) { return false; }

static uint32_t s_sig_log[16];
static uint32_t s_sig_n = 0u;

void rt_dispatch(Cpu *c) { (void)c; }
void guest_call(Cpu *c, uint64_t addr) { (void)c; (void)addr; }
uint32_t rt_current_core(Cpu *c) { (void)c; return 0u; }
void wiiu_thread_yield(void) {}
void hle_override(uint64_t a, void (*fn)(Cpu *), const char *n) { (void)a; (void)fn; (void)n; }
uint64_t wiiu_time_ns(void) { return 0ull; }
void wiiu_log(const char *fmt, ...) { (void)fmt; }
void hle_sead_cs_lock(Cpu *c) { (void)c; }
void hle_sead_cs_unlock(Cpu *c) { (void)c; }
void hle_nn_os_wait_light_event(Cpu *c) { (void)c; }
void hle_nn_os_clear_light_event(Cpu *c) { (void)c; }
void hle_nn_os_lock_mutex(Cpu *c) { (void)c; }
void hle_nn_os_unlock_mutex(Cpu *c) { (void)c; }
void hle_nn_os_signal_light_event(Cpu *c) {
    if (s_sig_n < 16u) s_sig_log[s_sig_n++] = (uint32_t)c->x[0];
}
uint64_t ldx32(Cpu *c, uint64_t a) {
    uint32_t v = le_ld32(c->mem + (uint32_t)a);
    c->excl_addr = a; c->excl_val = v;
    return v;
}
uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) {
    if (c->excl_addr != a) return 1u;
    c->excl_addr = ~0ull;
    if (le_ld32(c->mem + (uint32_t)a) == (uint32_t)c->excl_val) {
        le_st32(c->mem + (uint32_t)a, (uint32_t)v);
        return 0u;
    }
    return 1u;
}
uint64_t ldx64(Cpu *c, uint64_t a) { return le_ld64(c->mem + (uint32_t)a); }
uint32_t stx64(Cpu *c, uint64_t a, uint64_t v) { le_st64(c->mem + (uint32_t)a, v); return 0u; }
uint64_t lda8(Cpu *c, uint64_t a) { return c->mem[(uint32_t)a]; }
void stl32(Cpu *c, uint64_t a, uint64_t v) { le_st32(c->mem + (uint32_t)a, (uint32_t)v); }
uint64_t smulh64(uint64_t a, uint64_t b) { return (uint64_t)(((__int128)(int64_t)a * (__int128)(int64_t)b) >> 64); }

extern void hle_game_02da75a0(Cpu *c);

int test_75a0_non_standalone(void) {
    static uint8_t mem[0x40000u];
    const uint32_t mgr = 0x10000u;
    const uint32_t w0  = 0x12000u;
    const uint32_t w1  = 0x13000u;
    const uint32_t w2  = 0x14000u;
    memset(mem, 0, sizeof(mem));
    le_st64(mem + mgr + 0x00u, w0);
    le_st64(mem + mgr + 0x08u, w1);
    le_st64(mem + mgr + 0x10u, w2);
    le_st32(mem + mgr + 0x48u, 2u);
    le_st32(mem + mgr + 0x850u, 3u << 8);
    le_st32(mem + mgr + 0x854u, 7u);

    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = mem;

    // 1. GX2=0, busy=0, active=7 -> strips bit 0, sets busy=6, wakes w1 & w2 ONLY!
    g_gx2_replaying = 0u;
    le_st32(mem + mgr + 0x858u, 0u);
    s_sig_n = 0u;
    c.x[0] = mgr; hle_game_02da75a0(&c);
    if (le_ld32(mem + mgr + 0x858u) != 6u || s_sig_n != 2u ||
        s_sig_log[0] != (w1 + 0x160u) || s_sig_log[1] != (w2 + 0x160u)) return 1;

    // 2. Repeated call while busy==6 -> wakes ZERO workers (to_wake = 6 & ~6 = 0)!
    s_sig_n = 0u;
    c.x[0] = mgr; hle_game_02da75a0(&c);
    if (le_ld32(mem + mgr + 0x858u) != 6u || s_sig_n != 0u) return 2;

    // 3. GX2=1, busy=0, active=7 -> gates bit 1 (Core 0 protected!), sets busy=4, wakes w2 ONLY!
    g_gx2_replaying = 1u;
    le_st32(mem + mgr + 0x858u, 0u);
    s_sig_n = 0u;
    c.x[0] = mgr; hle_game_02da75a0(&c);
    if (le_ld32(mem + mgr + 0x858u) != 4u || s_sig_n != 1u || s_sig_log[0] != (w2 + 0x160u)) return 3;

    // 4. GX2=1, busy=2 (w1 already running), active=7 -> atomic OR preserves bit 1 (busy=6), wakes w2 ONLY!
    g_gx2_replaying = 1u;
    le_st32(mem + mgr + 0x858u, 2u);
    s_sig_n = 0u;
    c.x[0] = mgr; hle_game_02da75a0(&c);
    if (le_ld32(mem + mgr + 0x858u) != 6u || s_sig_n != 1u || s_sig_log[0] != (w2 + 0x160u)) return 4;

    return 0;
}
""")
    wrap_c = tmpdir / "t30_wrap_ns.c"
    wrap_c.write_text(
        '#include "rt.h"\n'
        '#ifdef __APPLE__\n#undef ACNH_HOT\n#define ACNH_HOT\n#endif\n'
        f'#include "{ROOT / "runtime" / "hle" / "game_hot_hle_t30_ui_draw.c"}"\n'
    )
    lib_path = tmpdir / "libt30_wave_i_ns.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(wrap_c), str(harness_c),
        "-lm", "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"Wave I t30 non-standalone compile failed:\n{res.stdout}\n{res.stderr}")
    ns_lib = ctypes.CDLL(str(lib_path))
    ns_lib.test_75a0_non_standalone.restype = ctypes.c_int
    rc = ns_lib.test_75a0_non_standalone()
    assert rc == 0, f"Wave I t30 non-standalone 0x02da75a0 test failed rc={rc}!"


def test_wave_w4_tb_print_cache_space_sub_and_epoch(tmpdir: Path):
    """Wave W.4 regression test (non-standalone t30_ui_draw.c + real fontll_hle.c):
    1. Frame-1 SPACE substitution for 'О' (U+041E) in "ПАСПОРТ" is NEVER cached into s_t30_tb_print_cache,
       so Frame 2 re-prints real 'О' even without an epoch change!
    2. Frame-3 repeats cleanly HIT s_t30_tb_print_cache once all glyphs succeed.
    3. Real fontll_hle_bump_epoch() (UpdateTextureCache/CompleteTextureCache) keeps epoch EVEN and
       invalidates s_t30_tb_print_cache; subsequent frame hits cleanly again.
    4. loader_font_update_epoch() bump (odd & even) invalidates s_t30_tb_print_cache without disabling it.
    5. eui::TextBox::Calculate (0x02b57f30) x1_mgr+0x38 bump invalidates s_t30_tb_print_cache.
    6. Mid-PrintImpl epoch bump refuses to cache stale output.
    """
    harness_c = tmpdir / "t30_wave_w4_tb_print.c"
    harness_c.write_text(r"""
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "cpu.h"
#include "guest_mem.h"
#include "acnh_perf_hooks.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;
AcnhPhaseTimers g_acnh_phase_timers;
volatile uint32_t g_gx2_replaying = 0u;
volatile uint32_t g_acnh_render_trace_active = 0u;
bool acnh_render_trace_active_slow(void) { return false; }

extern void     fontll_hle_reset_caches(void);
extern uint32_t fontll_hle_get_epoch(void);
extern void     fontll_hle_bump_epoch(void);
extern void     hle_game_02b57f30(Cpu *c);
extern void     hle_game_0293bc60(Cpu *c);

// Strong overrides matching loader.c's exact Wave W.4 exports
static volatile uint32_t g_mock_font_update_epoch = 0u;
static volatile uint32_t g_mock_space_sub[3]      = { 0u, 0u, 0u };

uint32_t loader_font_update_epoch(void) {
    return __atomic_load_n(&g_mock_font_update_epoch, __ATOMIC_ACQUIRE);
}
void loader_font_space_sub_reset(uint32_t core) {
    uint32_t slot = (core < 3u) ? core : 0u;
    __atomic_store_n(&g_mock_space_sub[slot], 0u, __ATOMIC_RELEASE);
}
bool loader_font_space_sub_occurred(uint32_t core) {
    uint32_t slot = (core < 3u) ? core : 0u;
    return __atomic_load_n(&g_mock_space_sub[slot], __ATOMIC_ACQUIRE) != 0u;
}

static uint32_t g_get_glyph_calls      = 0u;
static int      g_sim_space_sub_o      = 0;
static int      g_sim_mid_print_bump   = 0;
static uint32_t g_fixture_font_va      = 0u;
static uint32_t g_fixture_tp_va        = 0u;

void rt_dispatch(Cpu *c) {
    uint8_t *m = c->mem;
    uint64_t pc = c->pc;
    if (pc == 0x0293cdf0ull) {
        // TextBox::SetupTextWriter(tb, writer)
        uint32_t wr = (uint32_t)c->x[1];
        le_st32(m + wr + 0x0cu, 0x3f800000u); // scaleX = 1.0f
        le_st32(m + wr + 0x10u, 0x3f800000u); // scaleY = 1.0f
        le_st32(m + wr + 0x14u, 0u);          // cursorX = 0.0f
        le_st32(m + wr + 0x18u, 0u);          // cursorY = 0.0f
        le_st64(m + wr + 0x28u, (uint64_t)g_fixture_font_va);
        le_st32(m + wr + 0x3cu, 0x7f7fffffu); // widthLimit = FLT_MAX
        le_st32(m + wr + 0x50u, 0u);          // flags = 0 (left/top)
        le_st64(m + wr + 0x58u, (uint64_t)g_fixture_tp_va);
        return;
    }
    if (pc == 0x02904d60ull) {
        // ScalableFont::GetCharCode() -> 1 (UTF-16 -> mfp = [0x04318b00] = 0x029052c0)
        c->x[0] = 1ull;
        return;
    }
    if (pc == 0x029047b0ull) {
        // ScalableFont::GetHeight() -> 32
        c->x[0] = 32ull;
        return;
    }
    if (pc == 0x02904a70ull) {
        // ScalableFont::GetGlyph(font, out_glyph, cp)
        g_get_glyph_calls++;
        uint32_t g  = (uint32_t)c->x[1];
        uint32_t cp = (uint32_t)c->x[2];
        memset(m + g, 0, 0x38u);
        if (g_sim_mid_print_bump && cp == 0x041eu) {
            g_sim_mid_print_bump = 0;
            __atomic_add_fetch(&g_mock_font_update_epoch, 1u, __ATOMIC_RELEASE);
        }
        if (g_sim_space_sub_o && cp == 0x041eu) {
            // Frame-1 SPACE substitution for Cyrillic 'О' (U+041E):
            // loader.c's hle_font_get_glyph_w22 returns ret=1 and flags s_loader_font_space_sub[core]=1.
            __atomic_store_n(&g_mock_space_sub[0], 1u, __ATOMIC_RELEASE);
            le_st16(m + g + 0x08u, 0u);      // leftBearing
            le_st16(m + g + 0x0au, 4u);      // glyphWidth
            le_st16(m + g + 0x0cu, 6u);      // charWidth (SPACE)
            le_st16(m + g + 0x10u, 0u);      // g_w <= g_m
            le_st16(m + g + 0x16u, 100u);
            le_st16(m + g + 0x28u, 0x0020u); // marker = SPACE
            c->x[0] = 1ull;
            return;
        }
        le_st16(m + g + 0x08u, 1u);
        le_st16(m + g + 0x0au, 12u);
        le_st16(m + g + 0x0cu, 14u);
        le_st16(m + g + 0x10u, 12u);
        le_st16(m + g + 0x16u, 100u);
        le_st16(m + g + 0x28u, (uint16_t)cp); // distinct marker per glyph
        c->x[0] = 0ull;
        return;
    }
    if (pc == 0x029047c0ull) {
        // ScalableFont::GetBaselinePos
        c->x[0] = 16ull;
        return;
    }
    if (pc == 0x02904d00ull) {
        // ScalableFont::GetKerning
        c->x[0] = 0ull;
        return;
    }
    if (pc == 0x02905a40ull || pc == 0x02905a50ull ||
        pc == 0x02905a80ull || pc == 0x02905a90ull ||
        pc == 0x02b58000ull) {
        // TagProcessor no-ops & eui::TextBox::registerGlyphs stub
        c->x[0] = 0ull;
        return;
    }
    c->x[0] = 0ull;
}

void guest_call(Cpu *c, uint64_t addr) { c->pc = addr; rt_dispatch(c); }
uint32_t rt_current_core(Cpu *c) { (void)c; return 0u; }
void wiiu_thread_yield(void) {}
void hle_override(uint64_t a, void (*fn)(Cpu *), const char *n) { (void)a; (void)fn; (void)n; }
uint64_t wiiu_time_ns(void) { return 0ull; }
void wiiu_log(const char *fmt, ...) { (void)fmt; }
void hle_sead_cs_lock(Cpu *c) { (void)c; }
void hle_sead_cs_unlock(Cpu *c) { (void)c; }
void hle_nn_os_wait_light_event(Cpu *c) { (void)c; }
void hle_nn_os_clear_light_event(Cpu *c) { (void)c; }
void hle_nn_os_lock_mutex(Cpu *c) { (void)c; }
void hle_nn_os_unlock_mutex(Cpu *c) { (void)c; }
void hle_nn_os_signal_light_event(Cpu *c) { (void)c; }
uint64_t ldx32(Cpu *c, uint64_t a) { return le_ld32(c->mem + (uint32_t)a); }
uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) { le_st32(c->mem + (uint32_t)a, (uint32_t)v); return 0u; }
uint64_t ldx64(Cpu *c, uint64_t a) { return le_ld64(c->mem + (uint32_t)a); }
uint32_t stx64(Cpu *c, uint64_t a, uint64_t v) { le_st64(c->mem + (uint32_t)a, v); return 0u; }
uint64_t lda8(Cpu *c, uint64_t a) { return c->mem[(uint32_t)a]; }
void stl32(Cpu *c, uint64_t a, uint64_t v) { le_st32(c->mem + (uint32_t)a, (uint32_t)v); }
uint64_t smulh64(uint64_t a, uint64_t b) { return (uint64_t)(((__int128)(int64_t)a * (__int128)(int64_t)b) >> 64); }

int test_w4_tb_print_cache(void) {
    const size_t arena_sz = 0x04c00000u;
    uint8_t *mem = (uint8_t *)calloc(1u, arena_sz);
    if (!mem) return 99;
    g_guest_base       = mem;
    g_guest_arena      = mem;
    g_guest_arena_size = arena_sz;

    fontll_hle_reset_caches();
    g_mock_font_update_epoch = 0u;
    g_mock_space_sub[0] = g_mock_space_sub[1] = g_mock_space_sub[2] = 0u;

    // Guest addresses (all >= GUEST_LO = 0x03200000)
    const uint32_t stack_top = 0x04b80000u;
    const uint32_t tb_va     = 0x03301000u;
    const uint32_t tb_vt     = 0x03302000u;
    const uint32_t disp_va   = 0x03303000u;
    const uint32_t glyphs_va = 0x03304000u;
    const uint32_t font_va   = 0x03308000u;
    const uint32_t font_vt   = 0x03309000u;
    const uint32_t tp_va     = 0x0330a000u;
    const uint32_t tp_vt     = 0x0330b000u;
    const uint32_t str_va    = 0x0330c000u;
    const uint32_t mat_va    = 0x0330d000u;
    const uint32_t di_va     = 0x0330e000u;
    const uint32_t ctx_va    = 0x0330f000u;
    const uint32_t p1_va     = 0x03310000u;
    const uint32_t p2_va     = 0x03311000u;
    const uint32_t p3_va     = 0x03312000u;
    const uint32_t x1_mgr    = 0x03313000u;

    g_fixture_font_va = font_va;
    g_fixture_tp_va   = tp_va;

    // Static guards expected by t30_ui_draw.c
    le_st64(mem + 0x04318b00u, 0x029052c0ull); // UTF-16 ReadNextChar check
    mem[0x04a72e78u] = 1u;                     // BuildConstantBuffer static init guard

    // UTF-16 "ПАСПОРТ" (7 chars; index 4 is 'О' = U+041E)
    const uint16_t passport[7] = { 0x041fu, 0x0410u, 0x0421u, 0x041fu, 0x041eu, 0x0420u, 0x0422u };
    for (uint32_t i = 0u; i < 7u; i++) {
        le_st16(mem + str_va + i * 2u, passport[i]);
    }

    // ScalableFont vtable + object
    le_st64(mem + font_vt + 0x28u, 0x029047b0ull);
    le_st64(mem + font_vt + 0x58u, 0x02904810ull);
    le_st64(mem + font_vt + 0x80u, 0x029048e0ull);
    le_st64(mem + font_vt + 0x90u, 0x02904a70ull);
    le_st64(mem + font_vt + 0xb0u, 0x02904d00ull);
    le_st64(mem + font_vt + 0xb8u, 0x02904d60ull);
    le_st64(mem + font_vt + 0xc0u, 0x029047c0ull);
    le_st64(mem + font_va + 0x00u, font_vt);
    le_st32(mem + font_va + 0x18u, 32u); // font size
    le_st32(mem + font_va + 0x1cu, 32u); // font height
    le_st32(mem + font_va + 0x28u, 36u); // line feed

    // Noop TagProcessor vtable + object
    le_st64(mem + tp_vt + 0x18u, 0x029057a0ull);
    le_st64(mem + tp_vt + 0x28u, 0x02905a30ull);
    le_st64(mem + tp_vt + 0x30u, 0x02905a40ull);
    le_st64(mem + tp_vt + 0x38u, 0x02905a50ull);
    le_st64(mem + tp_vt + 0x50u, 0x02905a80ull);
    le_st64(mem + tp_vt + 0x58u, 0x02905a90ull);
    le_st64(mem + tp_va + 0x00u, tp_vt);

    // DispStringBuffer (pool at +0xb0 left 0 so BuildConstantBuffer exits cleanly)
    le_st32(mem + disp_va + 0x98u, 32u);       // capacity
    le_st64(mem + disp_va + 0xa0u, glyphs_va); // glyph buffer ptr

    // Material with non-null +0x40 so 0x029288f0 is skipped
    le_st64(mem + mat_va + 0x40u, 1ull);

    // TextBox vtable + object (clean visible leaf)
    le_st64(mem + tb_vt + 0x128u, 0x0293cdf0ull);
    le_st64(mem + tb_va + 0x00u, tb_vt);
    le_st64(mem + tb_va + 0x28u, tb_va + 0x20u); // empty child list -> inline leaf Pane::Calculate
    mem[tb_va + 0x58u] = 0x01u;                  // visible
    mem[tb_va + 0x59u] = 0xffu;                  // alpha = 255
    le_st32(mem + tb_va + 0x70u, 0x3f800000u);   // identity global mtx
    le_st32(mem + tb_va + 0x84u, 0x3f800000u);
    le_st32(mem + tb_va + 0x98u, 0x3f800000u);
    le_st64(mem + tb_va + 0xd8u, str_va);
    le_st64(mem + tb_va + 0xf0u, font_va);
    le_st32(mem + tb_va + 0xf8u, 0x42000000u);   // font size X = 32.0f
    le_st32(mem + tb_va + 0xfcu, 0x42000000u);   // font size Y = 32.0f
    le_st64(mem + tb_va + 0x108u, tp_va);
    le_st16(mem + tb_va + 0x112u, 7u);           // len = 7
    le_st64(mem + tb_va + 0x140u, mat_va);
    le_st64(mem + tb_va + 0x148u, disp_va);

    // eui::CalculateContext pointer chain for 0x02b57f30 -> x1_mgr+0x38
    le_st64(mem + ctx_va + 0x20u, p1_va);
    le_st64(mem + p1_va  + 0x40u, p2_va);
    le_st64(mem + p2_va  + 0x10u, p3_va);
    le_st64(mem + p3_va  + 0x38u, x1_mgr);
    le_st32(mem + x1_mgr + 0x38u, 10u);

    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = mem;

    // 1. Frame 1: 'О' triggers SPACE substitution -> PrintImpl runs (7 GetGlyph calls) and MUST NOT cache!
    g_sim_space_sub_o = 1;
    g_get_glyph_calls = 0u;
    le_st16(mem + tb_va + 0x114u, 4u);
    c.sp = stack_top; c.x[0] = tb_va; c.x[1] = di_va; c.x[2] = ctx_va; c.x[3] = 0u;
    hle_game_0293bc60(&c);
    if (g_get_glyph_calls != 7u || le_ld32(mem + disp_va + 0x9cu) != 7u) { free(mem); return 1; }

    // 2. Frame 2: 'О' is now rasterized (NO epoch bump yet!) -> MUST MISS cache & re-print all 7 glyphs!
    g_sim_space_sub_o = 0;
    g_get_glyph_calls = 0u;
    le_st16(mem + tb_va + 0x114u, 4u);
    c.sp = stack_top; c.x[0] = tb_va; c.x[1] = di_va; c.x[2] = ctx_va; c.x[3] = 0u;
    hle_game_0293bc60(&c);
    if (g_get_glyph_calls != 7u) { free(mem); return 2; }

    // 3. Frame 3: All glyphs succeeded on Frame 2 -> MUST HIT s_t30_tb_print_cache (0 GetGlyph calls)!
    g_get_glyph_calls = 0u;
    le_st16(mem + tb_va + 0x114u, 4u);
    c.sp = stack_top; c.x[0] = tb_va; c.x[1] = di_va; c.x[2] = ctx_va; c.x[3] = 0u;
    hle_game_0293bc60(&c);
    if (g_get_glyph_calls != 0u) { free(mem); return 3; }

    // 4. Real fontll_hle_bump_epoch() (UpdateTextureCache/CompleteTextureCache) -> invalidates cache
    //    AND keeps epoch EVEN so the subsequent call hits cleanly again!
    uint32_t ep_before = fontll_hle_get_epoch();
    fontll_hle_bump_epoch();
    uint32_t ep_after  = fontll_hle_get_epoch();
    if (ep_after == ep_before || (ep_after & 1u) != 0u) { free(mem); return 4; }
    g_get_glyph_calls = 0u;
    le_st16(mem + tb_va + 0x114u, 4u);
    c.sp = stack_top; c.x[0] = tb_va; c.x[1] = di_va; c.x[2] = ctx_va; c.x[3] = 0u;
    hle_game_0293bc60(&c);
    if (g_get_glyph_calls != 7u) { free(mem); return 5; }
    g_get_glyph_calls = 0u;
    le_st16(mem + tb_va + 0x114u, 4u);
    c.sp = stack_top; c.x[0] = tb_va; c.x[1] = di_va; c.x[2] = ctx_va; c.x[3] = 0u;
    hle_game_0293bc60(&c);
    if (g_get_glyph_calls != 0u) { free(mem); return 6; }

    // 5. loader_font_update_epoch() bump alone (to odd value 1!) -> invalidates cache, then hits!
    __atomic_add_fetch(&g_mock_font_update_epoch, 1u, __ATOMIC_RELEASE);
    g_get_glyph_calls = 0u;
    le_st16(mem + tb_va + 0x114u, 4u);
    c.sp = stack_top; c.x[0] = tb_va; c.x[1] = di_va; c.x[2] = ctx_va; c.x[3] = 0u;
    hle_game_0293bc60(&c);
    if (g_get_glyph_calls != 7u) { free(mem); return 7; }
    g_get_glyph_calls = 0u;
    le_st16(mem + tb_va + 0x114u, 4u);
    c.sp = stack_top; c.x[0] = tb_va; c.x[1] = di_va; c.x[2] = ctx_va; c.x[3] = 0u;
    hle_game_0293bc60(&c);
    if (g_get_glyph_calls != 0u) { free(mem); return 8; }

    // 6. eui::TextBox::Calculate (0x02b57f30) x1_mgr+0x38 bump (10 -> 11) -> invalidates cache!
    mem[tb_va + 0x15cu] = 2u;
    le_st32(mem + tb_va + 0x160u, 10u);
    le_st32(mem + x1_mgr + 0x38u, 10u);
    g_get_glyph_calls = 0u;
    le_st16(mem + tb_va + 0x114u, 4u);
    c.sp = stack_top; c.x[0] = tb_va; c.x[1] = di_va; c.x[2] = ctx_va; c.x[3] = 0u;
    hle_game_02b57f30(&c); // caches with mgr_ep=10
    if (g_get_glyph_calls != 7u) { free(mem); return 9; }
    g_get_glyph_calls = 0u;
    le_st16(mem + tb_va + 0x114u, 4u);
    c.sp = stack_top; c.x[0] = tb_va; c.x[1] = di_va; c.x[2] = ctx_va; c.x[3] = 0u;
    hle_game_02b57f30(&c); // hits with mgr_ep=10
    if (g_get_glyph_calls != 0u) { free(mem); return 10; }
    // Now simulate Core 2 completing glyph batch: x1_mgr+0x38 bumps 10 -> 11, state=1 triggers f114|=4!
    mem[tb_va + 0x15cu] = 1u;
    le_st32(mem + tb_va + 0x160u, 10u);
    le_st32(mem + x1_mgr + 0x38u, 11u);
    le_st16(mem + tb_va + 0x114u, 0u);
    g_get_glyph_calls = 0u;
    c.sp = stack_top; c.x[0] = tb_va; c.x[1] = di_va; c.x[2] = ctx_va; c.x[3] = 0u;
    hle_game_02b57f30(&c); // MUST MISS cache and re-print!
    if (g_get_glyph_calls != 7u) { free(mem); return 11; }

    // 7. Mid-PrintImpl epoch bump MUST refuse to publish into s_t30_tb_print_cache!
    __atomic_add_fetch(&g_mock_font_update_epoch, 1u, __ATOMIC_RELEASE);
    g_sim_mid_print_bump = 1;
    g_get_glyph_calls = 0u;
    le_st16(mem + tb_va + 0x114u, 4u);
    c.sp = stack_top; c.x[0] = tb_va; c.x[1] = di_va; c.x[2] = ctx_va; c.x[3] = 0u;
    hle_game_0293bc60(&c);
    if (g_get_glyph_calls != 7u) { free(mem); return 12; }
    // Next call at the post-bump epoch MUST MISS (because mid-print run was NOT cached)!
    g_get_glyph_calls = 0u;
    le_st16(mem + tb_va + 0x114u, 4u);
    c.sp = stack_top; c.x[0] = tb_va; c.x[1] = di_va; c.x[2] = ctx_va; c.x[3] = 0u;
    hle_game_0293bc60(&c);
    if (g_get_glyph_calls != 7u) { free(mem); return 13; }

    free(mem);
    return 0;
}
""")
    wrap_c = tmpdir / "t30_wrap_w4_ns.c"
    wrap_c.write_text(
        '#include "rt.h"\n'
        '#ifdef __APPLE__\n#undef ACNH_HOT\n#define ACNH_HOT\n#endif\n'
        f'#include "{ROOT / "runtime" / "hle" / "game_hot_hle_t30_ui_draw.c"}"\n'
    )
    fontll_wrap_c = tmpdir / "fontll_wrap_w4.c"
    fontll_wrap_c.write_text(
        '#define FONTLL_HLE_STANDALONE\n'
        f'#include "{ROOT / "runtime" / "hle" / "fontll_hle.c"}"\n'
    )
    lib_path = tmpdir / "libt30_wave_w4_ns.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(wrap_c), str(fontll_wrap_c), str(harness_c),
        "-lm", "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"Wave W.4 t30 non-standalone compile failed:\n{res.stdout}\n{res.stderr}")
    ns_lib = ctypes.CDLL(str(lib_path))
    ns_lib.test_w4_tb_print_cache.restype = ctypes.c_int
    rc = ns_lib.test_w4_tb_print_cache()
    assert rc == 0, f"Wave W.4 s_t30_tb_print_cache SPACE-sub/epoch test failed rc={rc}!"


if __name__ == "__main__":
    main()
