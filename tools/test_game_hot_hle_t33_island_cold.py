#!/usr/bin/env python3
"""Unicorn ARM64 vs host-compiled C 0-ULP bit-exact differential test suite for:
  runtime/hle/game_hot_hle_t33_island_cold.c:

  18 registered PCs:
    1. 0x0104b9d0: ModelBindLightComponent::calcPhase3      ( 59i)
    2. 0x01759810: ModelBindLight handle lookup             ( 25i)
    3. 0x015fcab0: PutItem/FieldItem::calcPhase1            ( 12i)
    4. 0x015fcae0: PutItem/FieldItem::calcPhase2            ( 56i)
    5. 0x01653e60: PutItem/FieldItem surface-child updater  (243i)
    6. 0x017f1220: HumanModelComp::calcPhase2 EyeWink       ( 63i)
    7. 0x017f91c0: HumanModelComp::calcPhase2 TalkMouth     (129i)
    8. 0x017d4130: HumanBase anim-event query (01047060)    ( 27i)
    9. 0x017d57f0: HumanBase anim-event check (01047060)    ( 12i)
   10. 0x017d14f0: HumanBase anim-slot name -> 01046e10     (  5i)
   11. 0x017d04a0: HumanBase anim-param thunk -> 01047080   (  1i)
   12. 0x0207f8b0: p1 2/f trigger dispatcher                ( 17i)
   13. 0x0207ea20: p1 2/f actor ref checker                 ( 16i)
   14. 0x0207f900: p1 2/f rotated-AABB trigger check        ( 78i)
   15. 0x017d3f60: HumanBase anim-event query (01047040)    ( 27i)
   16. 0x01047080: ModelComponent anim-param -> 02662e60    (  4i)
   17. 0x02662e60: ModelComponent anim-param vtable call    (  8i)
   18. 0x01110dd0: CameraActor::calcPhase2 name/mode parser (582i)

  3 exported acnh_perf_hooks `orig` functions (NOT in table!):
    A. hle_game_0166b970: FieldUnitModelMgr::calc           (381i)
    B. hle_game_01044e20: ModelComponent::calcCulling       (312i)
    C. hle_game_02055e70: SoundMgr::calc                    (446i)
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

extern const GameHotHleEntry *game_hot_hle_t33_island_cold_entries(uint32_t *out_count);
extern void hle_game_0166b970(Cpu *c);
extern void hle_game_01044e20(Cpu *c);
extern void hle_game_02055e70(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_t33_count(void) {
    uint32_t n = 0;
    game_hot_hle_t33_island_cold_entries(&n);
    return n;
}

uint32_t test_t33_pc(uint32_t i) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t33_island_cold_entries(&n);
    return (i < n) ? e[i].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    g_guest_base = c->mem;
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t33_island_cold_entries(&n);
    for (uint32_t i = 0; i < n; i++) {
        if (e[i].guest_pc == pc) {
            e[i].fn(c);
            return 1;
        }
    }
    // Exported acnh_perf_hooks `orig` functions (explicitly NOT in table!)
    if (pc == 0x0166b970u) { hle_game_0166b970(c); return 2; }
    if (pc == 0x01044e20u) { hle_game_01044e20(c); return 2; }
    if (pc == 0x02055e70u) { hle_game_02055e70(c); return 2; }
    return 0;
}
"""


def compile_host_lib(tmpdir: Path) -> ctypes.CDLL:
    harness_c = tmpdir / "harness_t33.c"
    harness_c.write_text(HARNESS_C)
    lib_path = tmpdir / "libgame_hot_hle_t33_test.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t33_island_cold.c"),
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
    lib.test_t33_count.restype = ctypes.c_uint32
    lib.test_t33_pc.argtypes = [ctypes.c_uint32]
    lib.test_t33_pc.restype = ctypes.c_uint32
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
UC_QREGS = [UC_ARM64_REG_Q0, UC_ARM64_REG_Q1, UC_ARM64_REG_Q2, UC_ARM64_REG_Q3]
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


def u8(v: int) -> bytes: return struct.pack("<B", v & 0xFF)
def u16(v: int) -> bytes: return struct.pack("<H", v & 0xFFFF)
def u32(v: int) -> bytes: return struct.pack("<I", v & 0xFFFFFFFF)
def i32(v: int) -> bytes: return struct.pack("<i", v)
def u64(v: int) -> bytes: return struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF)
def f32(v: float) -> bytes: return struct.pack("<f", v)


class StubCtx:
    def __init__(self, get_x, set_x, get_s, set_s, get_s_bits, set_s_bits, get_sp, get_lr, rd, wr, log):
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
        return struct.unpack_from("<Q", self.main_img_clean, va - MAIN_BASE)[0]

    def run_both(
        self,
        pc: int,
        x_in: dict[int, int] = None,
        mem_init: dict[int, bytes] = None,
        check_ranges: list[tuple[int, int]] = None,
        stubs: dict[int, callable] = None,
        check_x0: bool = False,
        label: str = "",
        expect_exported_only: bool = False,
    ):
        x_in = x_in or {}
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

        uc_log = []

        def uc_get_x(r): return self.mu.reg_read(UC_XREGS[r])
        def uc_set_x(r, v): self.mu.reg_write(UC_XREGS[r], v & 0xFFFFFFFFFFFFFFFF)
        def uc_get_s_bits(r): return self.mu.reg_read(UC_QREGS[r]) & 0xFFFFFFFF
        def uc_set_s_bits(r, u): self.mu.reg_write(UC_QREGS[r], u & 0xFFFFFFFF)
        def uc_get_s(r): return bits_f32(uc_get_s_bits(r))
        def uc_set_s(r, val): uc_set_s_bits(r, f32_bits(val))
        def uc_get_sp(): return self.mu.reg_read(UC_ARM64_REG_SP)
        def uc_get_lr(): return self.mu.reg_read(UC_ARM64_REG_X30)
        def uc_rd(a, sz): return bytes(self.mu.mem_read(a, sz))
        def uc_wr(a, b): self.mu.mem_write(a, b)

        uc_ctx = StubCtx(uc_get_x, uc_set_x, uc_get_s, uc_set_s, uc_get_s_bits, uc_set_s_bits,
                         uc_get_sp, uc_get_lr, uc_rd, uc_wr, uc_log)

        hooks = []
        for s_addr, s_fn in stubs.items():
            self.mu.ctl_remove_cache(s_addr, s_addr + 4)
            def _make_hook(fn, sa):
                def _hook(uc, address, size, user_data):
                    fn(uc_ctx, sa)
                    lr = uc.reg_read(UC_ARM64_REG_X30)
                    uc.reg_write(UC_ARM64_REG_PC, lr)
                return _hook
            hooks.append(self.mu.hook_add(UC_HOOK_CODE, _make_hook(s_fn, s_addr), begin=s_addr, end=s_addr))

        self.mu.ctl_remove_cache(pc, pc + 4)
        for r in range(9):
            self.mu.reg_write(UC_XREGS[r], x_in.get(r, 0) & 0xFFFFFFFFFFFFFFFF)
        for r in range(4):
            self.mu.reg_write(UC_QREGS[r], 0)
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
            for s_addr in stubs:
                self.mu.ctl_remove_cache(s_addr, s_addr + 4)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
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

        c_cpu = Cpu()
        c_cpu.mem = base_ptr
        c_cpu.sp = sp_init
        for r in range(9):
            c_cpu.x[r] = x_in.get(r, 0) & 0xFFFFFFFFFFFFFFFF
        for idx, val in enumerate(callee_x_sentinels):
            c_cpu.x[19 + idx] = val
        for idx, val in enumerate(callee_v_sentinels):
            lo = val & 0xFFFFFFFFFFFFFFFF
            hi = (val >> 64) & 0xFFFFFFFFFFFFFFFF
            struct.pack_into("<QQ", c_cpu.v[8 + idx].b, 0, lo, hi)

        c_log = []

        def _guest_cb(cp, addr):
            cpu_obj = cp.contents
            def c_get_x(r): return cpu_obj.x[r]
            def c_set_x(r, v): cpu_obj.x[r] = v & 0xFFFFFFFFFFFFFFFF
            def c_get_s_bits(r): return struct.unpack_from("<I", bytes(cpu_obj.v[r].b), 0)[0]
            def c_set_s_bits(r, u):
                buf = struct.pack("<I", u & 0xFFFFFFFF) + b"\x00" * 12
                for k in range(16):
                    cpu_obj.v[r].b[k] = buf[k]
            def c_get_s(r): return bits_f32(c_get_s_bits(r))
            def c_set_s(r, val): c_set_s_bits(r, f32_bits(val))
            def c_get_sp(): return cpu_obj.sp
            def c_get_lr(): return cpu_obj.x[30]
            def c_rd(a, sz): return ctypes.string_at(base_ptr + a, sz)
            def c_wr(a, b): ctypes.memmove(base_ptr + a, b, len(b))
            ctx = StubCtx(c_get_x, c_set_x, c_get_s, c_set_s, c_get_s_bits, c_set_s_bits,
                          c_get_sp, c_get_lr, c_rd, c_wr, c_log)
            fn = stubs.get(addr)
            if fn is None:
                raise AssertionError(f"[0x{pc:08x} {label}] Unstubbed guest_call to 0x{addr:08x}")
            fn(ctx, addr)

        self._cb_ref = GUEST_CALL_CB(_guest_cb)
        self.lib.test_set_guest_callback(self._cb_ref)

        rc = self.lib.test_invoke(pc, ctypes.byref(c_cpu))
        expected_rc = 2 if expect_exported_only else 1
        assert rc == expected_rc, f"PC 0x{pc:08x} invoke rc={rc} expected {expected_rc}"

        c_x0 = c_cpu.x[0]
        c_sp = c_cpu.sp
        c_mem = {a: ctypes.string_at(base_ptr + a, sz) for a, sz in check_ranges}

        for addr, orig in main_patches:
            ctypes.memmove(base_ptr + addr, orig, len(orig))

        # ---- 3. Bit-exact assertions ----
        tag = f"0x{pc:08x} ({label})"
        assert uc_sp == sp_init and c_sp == sp_init, f"{tag}: SP mismatch uc=0x{uc_sp:x} c=0x{c_sp:x} init=0x{sp_init:x}"
        for idx, val in enumerate(callee_x_sentinels):
            assert c_cpu.x[19 + idx] == val, f"{tag}: callee-saved x{19 + idx} clobbered"
        for idx, val in enumerate(callee_v_sentinels):
            got = int.from_bytes(bytes(c_cpu.v[8 + idx].b), "little")
            assert got == val, f"{tag}: callee-saved v{8 + idx} clobbered"
        if check_x0:
            assert c_x0 == uc_x0, f"{tag}: x0 mismatch uc=0x{uc_x0:016x} c=0x{c_x0:016x}"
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
# 1 & 2. 0x0104b9d0 & 0x01759810: ModelBindLightComponent::calcPhase3 + lookup
# ============================================================================
def test_0104b9d0_and_01759810(h: Harness):
    # 0x01759810
    obj = HEAP_BASE + 0x1000
    arr = HEAP_BASE + 0x2000
    h.run_both(0x01759810, x_in={0: obj, 1: 0}, mem_init={obj + 0x20: u64(0)}, check_x0=True, label="arr_null")
    h.run_both(0x01759810, x_in={0: obj, 1: 0}, mem_init={obj: u64(0), obj + 0x20: u64(arr)}, check_x0=True, label="p0_null")
    h.run_both(0x01759810, x_in={0: obj, 1: 2},
               mem_init={obj: u64(1), obj + 0x18: u32(5), obj + 0x20: u64(arr),
                         arr: u64(0x1111222233334444), arr + 16: u64(0xAABBCCDD11223344)},
               check_x0=True, label="in_bounds")
    h.run_both(0x01759810, x_in={0: obj, 1: 5},
               mem_init={obj: u64(1), obj + 0x18: u32(5), obj + 0x20: u64(arr),
                         arr: u64(0x1111222233334444)},
               check_x0=True, label="oob_clamps_to_0")
    print("  [PASS] 0x01759810 (ModelBindLight handle lookup): 4/4")

    # 0x0104b9d0
    comp  = HEAP_BASE + 0x1000
    actor = HEAP_BASE + 0x1400
    mcomp = HEAP_BASE + 0x1800
    munit = HEAP_BASE + 0x2400
    marr  = HEAP_BASE + 0x2600
    ment  = HEAP_BASE + 0x2700
    mobj  = HEAP_BASE + 0x2800
    mvtbl = HEAP_BASE + 0x2900
    larr  = HEAP_BASE + 0x3000
    bind0 = HEAP_BASE + 0x3400
    lobj0 = HEAP_BASE + 0x3600
    lvtbl = HEAP_BASE + 0x3a00
    src16 = HEAP_BASE + 0x3c00
    dst16 = HEAP_BASE + 0x3d00
    fn150 = STUB_BASE + 0x0100
    fnf0  = STUB_BASE + 0x0110

    # Early exits
    h.run_both(0x0104b9d0, x_in={0: comp}, mem_init={comp + 0x48: u64(actor), actor + 0x60: u64(0)}, label="mcomp_null")
    h.run_both(0x0104b9d0, x_in={0: comp}, mem_init={comp + 0x48: u64(actor), actor + 0x60: u64(mcomp), comp + 0x278: u32(0)}, label="cnt_0")
    h.run_both(0x0104b9d0, x_in={0: comp}, mem_init={comp + 0x48: u64(actor), actor + 0x60: u64(mcomp), comp + 0x278: u32(1), mcomp + 0x8a8: u64(0)}, label="x22_null")

    # 3 entries: entry0 null bind, entry1 invalid handle (0xffff), entry2 valid handle!
    mem = {
        comp + 0x48: u64(actor),
        comp + 0x278: u32(3),
        comp + 0x280: u64(larr),
        actor + 0x60: u64(mcomp),
        mcomp + 0x8a8: u64(munit),
        munit + 0x38: u64(marr),
        marr + 8: u64(ment),
        ment: u64(mobj),
        mobj: u64(mvtbl),
        mvtbl + 0x150: u64(fn150),
        # entry 0: [larr + 0x10] == 0 (skip)
        larr + 0x10: u64(0),
        # entry 1: [larr + 0x50 + 0x10] != 0, handle has 0xffff
        larr + 0x60: u64(bind0),
        # entry 2: [larr + 0xa0 + 0x10] != 0, valid handle (lo=1, mid=2, hi=3)
        larr + 0xb0: u64(bind0),
        bind0 + 0x10: u64(lobj0),
        lobj0 + 0x210: u64(lvtbl),
        lobj0 + 0x230: u32(0x123),
        lvtbl + 0xf0: u64(fnf0),
        src16: b"\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0A\x0B\x0C\x0D\x0E\x0F\x10",
    }

    def st_9810(ctx, addr):
        x0 = ctx.get_x(0)
        ctx.log.append(("9810", ctx.get_lr(), x0, ctx.get_x(1)))
        if x0 == larr + 0x68:
            ctx.set_x(0, 0x0000FFFF00020001)  # hi == 0xffff -> skip
        else:
            ctx.set_x(0, 0x0000000300020001)  # lo=1, mid=2, hi=3

    def st_150(ctx, addr):
        ctx.log.append(("150", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))
        ctx.set_x(0, src16)

    def st_f0(ctx, addr):
        ctx.log.append(("f0", ctx.get_lr(), ctx.get_x(0)))
        ctx.set_x(0, dst16)

    h.run_both(0x0104b9d0, x_in={0: comp}, mem_init=mem,
               check_ranges=[(dst16, 16), (lobj0 + 0x230, 4)],
               stubs={0x01759810: st_9810, fn150: st_150, fnf0: st_f0},
               label="loop_3_entries")
    print("  [PASS] 0x0104b9d0 (ModelBindLightComponent::calcPhase3): 4/4")


# ============================================================================
# 3, 4, 5. 0x015fcab0, 0x015fcae0, 0x01653e60: PutItem/FieldItem p1/p2/children
# ============================================================================
def test_putitem_pack(h: Harness):
    item  = HEAP_BASE + 0x1000
    sub   = HEAP_BASE + 0x2000
    vtbl  = HEAP_BASE + 0x2400
    fn100 = STUB_BASE + 0x0120

    # 3. 0x015fcab0
    h.run_both(0x015fcab0, x_in={0: item},
               mem_init={item + 0xa10: u64(sub), sub: u64(vtbl), vtbl + 0x100: u64(fn100)},
               stubs={
                   0x02f06900: lambda ctx, a: ctx.log.append(("sm", ctx.get_lr(), ctx.get_x(0))),
                   fn100: lambda ctx, a: ctx.log.append(("v100", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1))),
               }, label="p1_wrapper")
    print("  [PASS] 0x015fcab0 (PutItem/FieldItem::calcPhase1): 1/1")

    # 4. 0x015fcae0
    p68   = HEAP_BASE + 0x3000
    vt68  = HEAP_BASE + 0x3400
    fnf8  = STUB_BASE + 0x0130
    for desc, ret_cbf0 in [("mode_5", 5), ("mode_6", 6), ("mode_0", 0)]:
        mem = {
            item + 0x68: u64(p68),
            item + 0x8b0: f32(12.5),
            item + 0x8b8: f32(-4.25),
            p68: u64(vt68),
            p68 + 0x278: f32(2.0),
            p68 + 0x280: f32(1.5),
            p68 + 0x2a0: u32(0x111),
            p68 + 0x2a4: u32(0x222),
            p68 + 0x2a8: u32(0x333),
            p68 + 0x2b4: u32(0x444),
            vt68 + 0xf8: u64(fnf8),
        }
        def st_f8(ctx, a):
            ctx.log.append(("f8", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, 0xCAFEBABE)
        def st_cd10(ctx, a):
            ctx.log.append(("cd10", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, 0x77)
        def st_cbc0(ctx, a):
            ctx.log.append(("cbc0", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_s(0, 1.25); ctx.set_s(1, -2.5); ctx.set_s(2, 3.75); ctx.set_s(3, 0.5)
        def st_cbf0(ctx, a):
            ctx.log.append(("cbf0", ctx.get_lr(), ctx.get_x(0)))
            ctx.set_x(0, ret_cbf0)
        def st_cee0(ctx, a):
            ctx.log.append(("cee0", ctx.get_lr(), ctx.rd(ctx.get_x(0), 4)))
            ctx.set_x(0, 0x999)
        def st_ccf0(ctx, a):
            ctx.log.append(("ccf0", ctx.get_lr(), ctx.get_x(0)))
        h.run_both(0x015fcae0, x_in={0: item}, mem_init=mem,
                   check_ranges=[(item + 0x980, 0x70)],
                   stubs={fnf8: st_f8, 0x0161cd10: st_cd10, 0x015fcbc0: st_cbc0,
                          0x0161cbf0: st_cbf0, 0x0101cee0: st_cee0, 0x015fccf0: st_ccf0},
                   label=desc)
    print("  [PASS] 0x015fcae0 (PutItem/FieldItem::calcPhase2): 3/3")

    # 5. 0x01653e60
    owner = HEAP_BASE + 0x1000
    p290  = HEAP_BASE + 0x1400
    ch_act = HEAP_BASE + 0x2000
    ch_vt  = HEAP_BASE + 0x2200
    ch_sub = HEAP_BASE + 0x2400
    ch_svt = HEAP_BASE + 0x2600
    ch_p68 = HEAP_BASE + 0x2800
    ch_6vt = HEAP_BASE + 0x2a00
    pos_b  = HEAP_BASE + 0x2c00
    rot_a  = HEAP_BASE + 0x2d00
    rot_b  = HEAP_BASE + 0x2d10
    fn_rtti = STUB_BASE + 0x0140
    fn_108  = STUB_BASE + 0x0150
    fn_pos  = STUB_BASE + 0x0160
    fn_rot  = STUB_BASE + 0x0170
    fn_f8_2 = STUB_BASE + 0x0180
    got_grd = h.rd_clean64(0x042d6e08)
    got_dst = h.rd_clean64(0x042d6e10)

    h.run_both(0x01653e60, x_in={0: owner}, mem_init={owner + 0x290: u64(0)}, label="p290_null")

    # Full run: branch 1 (bit3 + d0==1 + valid) + 1 child item + RTTI guard init!
    mtx_child = b"".join(f32(v) for v in [
        1.0, 2.0, 3.0, 10.5,
        -0.5, 1.5, 0.25, -2.0,
        0.0, -1.0, 2.5, 4.75,
    ])
    mem_full = {
        owner + 0x290: u64(p290),
        p290 + 0x68: u64(ch_p68),
        p290 + 0x248: u32(8),
        p290 + 0x2d0: u32(1),
        p290 + 0x300: u32(1),
        ch_act: u64(ch_vt),
        ch_act + 0x68: u64(ch_p68),
        ch_act + 0xa10: u64(ch_sub),
        ch_vt + 0x20: u64(fn_rtti),
        ch_sub: u64(ch_svt),
        ch_svt + 0x108: u64(fn_108),
        ch_p68: u64(ch_6vt),
        ch_6vt + 0xf8: u64(fn_f8_2),
        ch_6vt + 0x100: u64(fn_pos),
        ch_6vt + 0x158: u64(fn_rot),
        rot_a: u32(0x10000000),
        rot_b: u32(0x20000000),
        got_grd: u8(0),
        got_dst: u64(0),
    }

    def st_3600(ctx, a):
        lst = ctx.get_x(0)
        ctx.log.append(("3600", ctx.get_lr(), lst, ctx.get_x(1)))
        # Populate 1 item: set count = 1 at [lst + 0x10], leave node links clean
        ctx.wr(lst + 0x10, u32(1))

    def st_7d30(ctx, a):
        ctx.log.append(("7d30", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))
        node = HEAP_BASE + 0x3800
        ctx.wr(node, u32(0x12345))
        ctx.set_x(0, node + 8)

    def st_fa40(ctx, a):
        out = ctx.get_x(0)
        ctx.log.append(("fa40", ctx.get_lr(), out, ctx.rd(ctx.get_x(1), 4), ctx.get_x(2)))
        ctx.wr(out, u64(ch_act))
        ctx.wr(out + 9, u8(1))

    def st_108(ctx, a):
        ctx.log.append(("108", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4)))
        ctx.wr(ctx.get_x(1), mtx_child)

    h.run_both(0x01653e60, x_in={0: owner}, mem_init=mem_full,
               check_ranges=[(pos_b, 8), (got_dst, 8)],
               stubs={
                   0x01a13760: lambda ctx, a: ctx.log.append(("3760", ctx.get_lr(), ctx.get_x(0))),
                   0x01a13fe0: lambda ctx, a: ctx.log.append(("3fe0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(2), ctx.get_x(8))),
                   0x01f59470: lambda ctx, a: (ctx.log.append(("9470", ctx.get_lr())), ctx.set_x(0, 1)),
                   0x01a9c290: lambda ctx, a: ctx.log.append(("c290", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1))),
                   fn_f8_2:    lambda ctx, a: (ctx.log.append(("f8_2", ctx.get_lr())), ctx.set_x(0, pos_b)),
                   0x01aa94b0: lambda ctx, a: (ctx.log.append(("94b0", ctx.get_lr())), ctx.set_s(0, 5.25)),
                   0x01a13820: lambda ctx, a: ctx.log.append(("3820", ctx.get_lr())),
                   0x01603600: st_3600,
                   0x02967d30: st_7d30,
                   0x0103fa40: st_fa40,
                   0x0320e3e0: lambda ctx, a: (ctx.log.append(("g_acq", ctx.get_lr(), ctx.get_x(0))), ctx.set_x(0, 1)),
                   0x0320e3f0: lambda ctx, a: (ctx.log.append(("g_rel", ctx.get_lr(), ctx.get_x(0))), ctx.wr(ctx.get_x(0), u8(1))),
                   fn_rtti:    lambda ctx, a: (ctx.log.append(("rtti", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, 1)),
                   fn_108:     st_108,
                   fn_pos:     lambda ctx, a: ctx.log.append(("pos", ctx.get_lr(), ctx.get_x(0), ctx.rd(ctx.get_x(1), 12))),
                   0x015fdd20: lambda ctx, a: (ctx.log.append(("dd20", ctx.get_lr())), ctx.set_x(0, rot_a)),
                   0x016027e0: lambda ctx, a: (ctx.log.append(("27e0", ctx.get_lr())), ctx.set_x(0, rot_b)),
                   fn_rot:     lambda ctx, a: ctx.log.append(("rot", ctx.get_lr(), ctx.get_x(0), ctx.rd(ctx.get_x(1), 4))),
                   0x0103fcc0: lambda ctx, a: ctx.log.append(("fcc0", ctx.get_lr(), ctx.get_x(0))),
               }, label="full_child_and_rtti_init")
    print("  [PASS] 0x01653e60 (PutItem/FieldItem surface-child updater): 2/2")


# ============================================================================
# 6-11, 15-17. HumanModelComp EyeWink / TalkMouth & HumanBase/ModelComp helpers
# ============================================================================
def test_human_model_pack(h: Harness):
    hb  = HEAP_BASE + 0x1000
    sub = HEAP_BASE + 0x2000
    s70 = HEAP_BASE + 0x2400
    s48 = HEAP_BASE + 0x2800
    vt  = HEAP_BASE + 0x2c00
    fn28 = STUB_BASE + 0x0200

    # 8 & 15. 0x017d4130 & 0x017d3f60
    for pc, callee in [(0x017d4130, 0x01047060), (0x017d3f60, 0x01047040)]:
        for desc, p890, dc0, retv in [
            ("null_890", 0, 2, 3),
            ("bit1_0", sub, 0, 2),
            ("bit1_1", sub, 2, 1),
        ]:
            def st_c(ctx, a, rv=retv):
                ctx.log.append(("c", ctx.get_lr(), ctx.get_x(0), ctx.rd(ctx.get_x(1), 4), ctx.get_x(2), ctx.get_x(3)))
                ctx.set_x(0, rv)
            h.run_both(pc, x_in={0: hb, 1: 7, 2: HEAP_BASE + 0x3000},
                       mem_init={hb + 0x890: u64(p890), hb + 0xdc0: u32(dc0)},
                       check_x0=True, stubs={callee: st_c}, label=desc)
    print("  [PASS] 0x017d4130 & 0x017d3f60 (HumanBase anim-event queries): 6/6")

    # 9. 0x017d57f0
    h.run_both(0x017d57f0, x_in={0: hb, 1: 7, 2: 6}, check_x0=True,
               stubs={0x01047060: lambda ctx, a: (ctx.log.append(("7060", ctx.get_lr(), ctx.get_x(0), ctx.rd(ctx.get_x(1), 4), ctx.get_x(2), ctx.get_x(3))), ctx.set_x(0, 5))},
               label="basic")
    print("  [PASS] 0x017d57f0 (HumanBase anim-event check): 1/1")

    # 10. 0x017d14f0
    h.run_both(0x017d14f0, x_in={0: hb, 1: 0x100000005},
               stubs={0x01046e10: lambda ctx, a: ctx.log.append(("6e10", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1)))},
               label="tailcall")
    print("  [PASS] 0x017d14f0 (HumanBase anim-slot name): 1/1")

    # 11, 16, 17. 0x017d04a0, 0x01047080, 0x02662e60
    h.run_both(0x017d04a0, x_in={0: hb, 1: 11, 2: 22},
               stubs={0x01047080: lambda ctx, a: ctx.log.append(("7080", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))},
               label="thunk")
    h.run_both(0x01047080, x_in={0: hb}, mem_init={hb + 0x890: u64(0)}, check_x0=True, label="null")
    h.run_both(0x01047080, x_in={0: hb, 1: 11, 2: 22}, mem_init={hb + 0x890: u64(sub)},
               stubs={0x02662e60: lambda ctx, a: ctx.log.append(("2e60", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)))},
               label="nonnull")
    h.run_both(0x02662e60, x_in={0: sub}, mem_init={sub + 0x70: u64(0)}, label="p70_null")
    h.run_both(0x02662e60, x_in={0: sub}, mem_init={sub + 0x70: u64(s70), s70 + 0x48: u64(0)}, check_x0=True, label="p48_null")
    h.run_both(0x02662e60, x_in={0: sub, 1: 11, 2: 22},
               mem_init={sub + 0x70: u64(s70), s70 + 0x48: u64(s48), s48: u64(vt), vt + 0x28: u64(fn28)},
               stubs={fn28: lambda ctx, a: ctx.log.append(("fn28", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))},
               label="dispatch")
    print("  [PASS] 0x017d04a0 / 0x01047080 / 0x02662e60 (ModelComp anim-param): 6/6")

    # 6. 0x017f1220: EyeWink
    eye = HEAP_BASE + 0x1000
    ss_ret = HEAP_BASE + 0x3000
    str_buf = HEAP_BASE + 0x3100
    for desc, r_4130, r_57f0, w21, st10, ch0 in [
        ("stop_from_4130_nonempty", 1, 0, 0, 1, ord("A")),
        ("stop_from_4130_empty",    1, 0, 0, 0, 0),
        ("stop_from_w21",           0, 0, 1, 1, ord("E")),
        ("stop_from_57f0",          0, 1, 0, 1, ord("E")),
        ("start_wink",              0, 0, 0, 0, 0),
        ("already_winking",         0, 0, 0, 1, 0),
    ]:
        mem = {
            eye: u64(hb),
            eye + 0x10: u32(st10),
            eye + 0x14: u8(w21),
            ss_ret + 8: u64(str_buf),
            str_buf: u8(ch0),
        }
        stubs = {
            0x017d4130: lambda ctx, a, r=r_4130: (ctx.log.append(("4130", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, r)),
            0x017d57f0: lambda ctx, a, r=r_57f0: (ctx.log.append(("57f0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))), ctx.set_x(0, r)),
            0x017d14f0: lambda ctx, a: (ctx.log.append(("14f0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, ss_ret)),
            0x017d1580: lambda ctx, a: ctx.log.append(("1580", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
            0x017d1510: lambda ctx, a: ctx.log.append(("1510", ctx.get_lr(), ctx.get_x(0), ctx.rd(ctx.get_x(1), 16), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4))),
        }
        h.run_both(0x017f1220, x_in={0: eye}, mem_init=mem,
                   check_ranges=[(eye, 0x20)], check_x0=True, stubs=stubs, label=desc)
    print("  [PASS] 0x017f1220 (HumanModelComp::calcPhase2 EyeWink): 6/6")

    # 7. 0x017f91c0: TalkMouth
    tm = HEAP_BASE + 0x1000
    cases_tm = [
        # (desc, f30, st24, st28, r26, p48, r9d90, rb, p28, r9c70, r6900)
        ("disabled",            1, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        ("talk_start_w22_2",    0, 1, 0, 1, HEAP_BASE+0x4000, 2, 0, 0, 0, 0),
        ("talk_start_w22_3",    0, 1, 0, 1, HEAP_BASE+0x4000, 3, 0, 0, 0, 0),
        ("talk_cont_6900_1",    0, 1, 1, 1, 0,                0, 0, 0, 0, 1),
        ("talk_cont_6900_0",    0, 1, 1, 0, 0,                0, 0, 0, 0, 0),
        ("ev0b_with_p28",       0, 0, 0, 0, 0,                0, 1, HEAP_BASE+0x4100, HEAP_BASE+0x4200, 0),
        ("ev0b_null_p28",       0, 0, 0, 0, 0,                0, 1, 0,                0,                0),
        ("no_ev_st28_0",        0, 0, 0, 0, 0,                0, 0, 0,                0,                0),
        ("no_ev_st28_1_done",   0, 0, 1, 0, 0,                0, 0, 0,                0,                1),
        ("no_ev_st28_1_busy",   0, 0, 1, 0, 0,                0, 0, 0,                0,                0),
    ]
    for desc, f30, st24, st28, r26, p48, r9d90, rb, p28, r9c70, r6900 in cases_tm:
        mem = {tm: u64(hb), tm + 0x24: u32(st24), tm + 0x28: u32(st28), tm + 0x30: u8(f30)}
        def st_4130(ctx, a, _r26=r26, _p48=p48, _rb=rb, _p28=p28):
            ev, out = ctx.get_x(1), ctx.get_x(2)
            ctx.log.append(("4130", ctx.get_lr(), ctx.get_x(0), ev))
            if ev == 0x26:
                ctx.wr(out + 0x10, u64(HEAP_BASE + 0x4500))
                ctx.wr(out + 0x18, u64(_p48))
                ctx.set_x(0, _r26)
            else:
                ctx.wr(out + 0x10, u64(HEAP_BASE + 0x4600))
                ctx.wr(out + 0x18, u64(_p28))
                ctx.set_x(0, _rb)
        stubs = {
            0x017d4130: st_4130,
            0x02f29d90: lambda ctx, a, r=r9d90: (ctx.log.append(("9d90", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))), ctx.set_x(0, r)),
            0x02f29c70: lambda ctx, a, r=r9c70: (ctx.log.append(("9c70", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))), ctx.set_x(0, r)),
            0x017d04a0: lambda ctx, a: ctx.log.append(("04a0", ctx.get_lr(), ctx.get_x(0), ctx.rd(ctx.get_x(1), 16), ctx.get_x(2))),
            0x017d6900: lambda ctx, a, r=r6900: (ctx.log.append(("6900", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, r)),
            0x017d1510: lambda ctx, a: ctx.log.append(("1510", ctx.get_lr(), ctx.get_x(0), ctx.rd(ctx.get_x(1), 16), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4))),
            0x017d4f50: lambda ctx, a: ctx.log.append(("4f50", ctx.get_lr(), ctx.get_x(0), ctx.rd(ctx.get_x(1), 16), ctx.get_x(2), ctx.get_x(3), ctx.get_x(4))),
            0x017d1580: lambda ctx, a: ctx.log.append(("1580", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))),
        }
        h.run_both(0x017f91c0, x_in={0: tm}, mem_init=mem,
                   check_ranges=[(tm, 0x38)], check_x0=True, stubs=stubs, label=desc)
    print(f"  [PASS] 0x017f91c0 (HumanModelComp::calcPhase2 TalkMouth): {len(cases_tm)}/{len(cases_tm)}")


# ============================================================================
# 12, 13, 14. 0x0207f8b0, 0x0207ea20, 0x0207f900: p1 2/f triggers
# ============================================================================
def test_p1_triggers(h: Harness):
    obj = HEAP_BASE + 0x1000
    act = HEAP_BASE + 0x2000
    pos = HEAP_BASE + 0x3000

    # 12. 0x0207f8b0
    for st in [4, 6, 5]:
        h.run_both(0x0207f8b0, x_in={0: obj}, mem_init={obj + 0x2a0: u32(st)},
                   stubs={
                       0x0207ea20: lambda ctx, a: ctx.log.append(("ea20", ctx.get_lr(), ctx.get_x(0))),
                       0x014654e0: lambda ctx, a: ctx.log.append(("54e0", ctx.get_lr(), ctx.get_x(0))),
                       0x0207f900: lambda ctx, a: ctx.log.append(("f900", ctx.get_lr(), ctx.get_x(0))),
                   }, label=f"st_{st}")
    print("  [PASS] 0x0207f8b0 (p1 2/f trigger dispatcher): 3/3")

    # 13. 0x0207ea20
    for r in [0, 1]:
        h.run_both(0x0207ea20, x_in={0: obj}, mem_init={obj + 0x48: u64(act)},
                   stubs={
                       0x01da4020: lambda ctx, a, rv=r: (ctx.log.append(("4020", ctx.get_lr(), ctx.get_x(0))), ctx.set_x(0, rv)),
                       0x011ef650: lambda ctx, a: ctx.log.append(("f650", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1))),
                   }, label=f"ref_{r}")
    print("  [PASS] 0x0207ea20 (p1 2/f actor ref checker): 2/2")

    # 14. 0x0207f900
    cases_f900 = [
        ("disabled",     0, 0,   (0, 0, 0),     0,          0),
        ("pos_null",     1, 0,   (0, 0, 0),     0,          0),
        ("x_too_low",    1, pos, (-50.0, 0, 0), 0x20000000, 0),
        ("x_too_high",   1, pos, (50.0, 0, 0),  0x20000000, 0),
        ("z_out",        1, pos, (10.0, 0, 99), 0x10000000, 0),
        ("inside_nohit", 1, pos, (10.5, 2, 20), 0x40000000, 0),
        ("inside_hit",   1, pos, (10.5, 2, 20), 0x40000000, 1),
        ("nan_pos",      1, pos, (float("nan"), 0, 20), 0,  1),
    ]
    for desc, en, pptr, xyz, ang, hit in cases_f900:
        mem = {
            obj + 0x380: u8(en),
            obj + 0x384: f32(5.0),  obj + 0x388: f32(15.0),
            obj + 0x38c: f32(15.0), obj + 0x390: f32(25.0),
            obj + 0x3ac: f32(10.0), obj + 0x3b0: f32(0.0), obj + 0x3b4: f32(20.0),
            obj + 0x3b8: u32(ang),
            pos: struct.pack("<fff", *xyz),
        }
        stubs = {
            0x01e712f0: lambda ctx, a: ctx.log.append(("12f0", ctx.get_lr(), ctx.get_x(8))),
            0x01e6f860: lambda ctx, a, p=pptr: (ctx.log.append(("f860", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, p)),
            0x0320e580: lambda ctx, a: ctx.set_s(0, math.sin(ctx.get_s(0))),
            0x0320e590: lambda ctx, a: ctx.set_s(0, math.cos(ctx.get_s(0))),
            0x02080080: lambda ctx, a, rv=hit: (ctx.log.append(("0080", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, rv)),
            0x0207ea10: lambda ctx, a: ctx.log.append(("ea10", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1))),
        }
        h.run_both(0x0207f900, x_in={0: obj}, mem_init=mem, stubs=stubs, label=desc)
    print(f"  [PASS] 0x0207f900 (p1 2/f rotated-AABB trigger check): {len(cases_f900)}/{len(cases_f900)}")


# ============================================================================
# 18. 0x01110dd0: CameraActor::calcPhase2 name/mode parser (582 insns)
# ============================================================================
def test_01110dd0(h: Harness):
    cam    = HEAP_BASE + 0x1000
    ss_arg = HEAP_BASE + 0x2000
    s_buf  = HEAP_BASE + 0x2100
    dst_nm = HEAP_BASE + 0x2200
    mgr_de = HEAP_BASE + 0x2400
    sub_c0 = HEAP_BASE + 0x2600
    mgr_e1 = HEAP_BASE + 0x2800
    fn_ter = STUB_BASE + 0x0300
    vt_arg = HEAP_BASE + 0x2a00

    # SafeString vtables in main NSO point to assureTerminationImpl_ at [+0x18]; stub all 4!
    vt_ss  = h.rd_clean64(0x042d0668) + 0x10
    vt_f32 = h.rd_clean64(0x042d0680) + 0x10
    vt_fb  = h.rd_clean64(0x042d0678) + 0x10
    fn_ss_18  = h.rd_clean64(vt_ss + 0x18)
    fn_f32_18 = h.rd_clean64(vt_f32 + 0x18)
    fn_fb_18  = h.rd_clean64(vt_fb + 0x18)
    got_de0 = h.rd_clean64(0x042d0de0)
    got_e18 = h.rd_clean64(0x042d3e18)

    cases = [
        ("talk_amiibo_ok",    b"Talk:AmiiboCall\x00", 0, 101, 202),
        ("talk_other_ok",     b"Talk:NpcFoo\x00",     0, 303, 404),
        ("talk_other_zero",   b"Talk:NpcFoo\x00",     0, 0,   404),
        ("normal_birdview",   b"Normal:BirdView\x00", 0, 0,   0),
        ("normal_bv_blocked", b"Normal:BirdView\x00", 1, 0,   0),
        ("normal_other",      b"Normal:Free\x00",     0, 0,   0),
        ("unknown_mode",      b"Photo:Zoom\x00",      0, 0,   0),
        ("single_token",      b"Talk\x00",            0, 11,  22),
        ("empty_str",         b"\x00",                0, 0,   0),
        ("trailing_colon",    b"Normal:\x00",         0, 0,   0),
    ]

    for desc, raw, fl408, npc_id, pl_id in cases:
        mem = {
            cam + 0x408: u32(fl408),
            cam + 0x1de92: u8(0xAA),
            cam + 0x1deb0: u64(dst_nm),
            cam + 0x1deb8: u32(32),
            dst_nm: b"\xCC" * 32,
            ss_arg: u64(vt_arg),
            ss_arg + 8: u64(s_buf),
            vt_arg + 0x18: u64(fn_ter),
            s_buf: raw,
            got_de0: u64(mgr_de),
            mgr_de + 0x1c0: u64(sub_c0),
            sub_c0 + 8: u64(0x556677),
            got_e18: u64(mgr_e1),
        }

        def st_7470(ctx, a):
            # TokenIterator::get(it, out_ss): extract token from [it] at pos [it+8] up to ':' or NUL
            it, out = ctx.get_x(0), ctx.get_x(1)
            src_ss = struct.unpack("<Q", ctx.rd(it, 8))[0]
            pos    = struct.unpack("<i", ctx.rd(it + 8, 4))[0]
            src_p  = struct.unpack("<Q", ctx.rd(src_ss + 8, 8))[0]
            dst_p  = struct.unpack("<Q", ctx.rd(out + 8, 8))[0]
            chunk  = ctx.rd(src_p + pos, 32)
            out_b  = bytearray()
            for b in chunk:
                if b == 0 or b == ord(":"):
                    break
                out_b.append(b)
            out_b.append(0)
            ctx.wr(dst_p, bytes(out_b))
            ctx.log.append(("7470", ctx.get_lr(), pos, bytes(out_b)))

        def st_memcpy(ctx, a):
            d, s, n = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
            ctx.log.append(("memcpy", ctx.get_lr(), d, s, n))
            if n:
                ctx.wr(d, ctx.rd(s, n))

        stubs = {
            0x02990780: lambda ctx, a: ctx.log.append(("0780", ctx.get_lr(), ctx.get_x(0))),
            fn_ter:     lambda ctx, a: ctx.log.append(("ter_a", ctx.get_lr(), ctx.get_x(0))),
            fn_ss_18:   lambda ctx, a: ctx.log.append(("ter_s", ctx.get_lr(), ctx.get_x(0))),
            fn_f32_18:  lambda ctx, a: ctx.log.append(("ter_f", ctx.get_lr(), ctx.get_x(0))),
            fn_fb_18:   lambda ctx, a: ctx.log.append(("ter_b", ctx.get_lr(), ctx.get_x(0))),
            0x01117470: st_7470,
            0x0320e430: st_memcpy,
            0x0104aa60: lambda ctx, a, r=npc_id: (ctx.log.append(("aa60", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2))), ctx.set_x(0, r)),
            0x01c9c920: lambda ctx, a, r=npc_id: (ctx.log.append(("c920", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3))), ctx.set_x(0, r)),
            0x01e712f0: lambda ctx, a: ctx.log.append(("12f0", ctx.get_lr(), ctx.get_x(8))),
            0x01e6f120: lambda ctx, a, r=pl_id: (ctx.log.append(("f120", ctx.get_lr(), ctx.get_x(0))), ctx.set_x(0, r)),
            0x01117740: lambda ctx, a: ctx.log.append(("7740", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3))),
            0x011116f0: lambda ctx, a: ctx.log.append(("16f0", ctx.get_lr(), ctx.get_x(0), ctx.rd(ctx.get_x(1), 16), ctx.rd(ctx.get_x(2), 16), ctx.get_x(3))),
        }
        h.run_both(0x01110dd0, x_in={0: cam, 1: ss_arg}, mem_init=mem,
                   check_ranges=[(cam + 0x1de92, 4), (dst_nm, 32)],
                   check_x0=True, stubs=stubs, label=desc)
    print(f"  [PASS] 0x01110dd0 (CameraActor::calcPhase2 name/mode parser): {len(cases)}/{len(cases)}")


# ============================================================================
# Exported orig A: 0x0166b970 (FieldUnitModelMgr::calc, 381 insns)
# ============================================================================
def test_0166b970(h: Harness):
    mgr   = HEAP_BASE + 0x1000
    p8    = HEAP_BASE + 0x3000
    p8_8  = HEAP_BASE + 0x3100
    p40   = HEAP_BASE + 0x3400
    env   = HEAP_BASE + 0x4000
    g780  = HEAP_BASE + 0x5000
    g70   = HEAP_BASE + 0x5200
    g78   = HEAP_BASE + 0x5400
    act   = HEAP_BASE + 0x5600
    act_v = HEAP_BASE + 0x5700
    vt_pp = HEAP_BASE + 0x5800
    vt_f0 = HEAP_BASE + 0x5900
    val_b = HEAP_BASE + 0x6000
    fn_20   = STUB_BASE + 0x0400
    fn_f0   = STUB_BASE + 0x0410
    fn_gpu  = STUB_BASE + 0x0420
    fn_rtti = STUB_BASE + 0x0430

    got_e7 = h.rd_clean64(0x042e7060)
    got_d6 = h.rd_clean64(0x042d3d68)
    got_78 = h.rd_clean64(0x042d0780)
    got_ba = h.rd_clean64(0x042d1ba8)
    got_a3 = h.rd_clean64(0x042d1a38)
    got_cd = h.rd_clean64(0x042d1cd0)
    got_gr = h.rd_clean64(0x042d1d70)
    got_ds = h.rd_clean64(0x042d1d78)

    # Populate distinct parameter payloads at val_b + offset
    param_map = {
        0x2d8: (0x00, u64(0x1111222233334444) + u64(0x5555666677778888)),
        0x158: (0x10, u64(0xAAAABBBBCCCCDDDD) + u64(0xEEEEFFFF00001111)),
        0x198: (0x20, u64(0x123456789ABCDEF0) + u64(0x0FEDCBA987654321)),
        0x318: (0x30, struct.pack("<IIII", 1, 2, 3, 4)),
        0x358: (0x40, struct.pack("<IIII", 5, 6, 7, 8)),
        0x508: (0x50, struct.pack("<II", 9, 10)),
        0x398: (0x60, struct.pack("<II", 11, 12)),
        0x3d0: (0x70, u32(10)),
        0x400: (0x74, u32(20)),
        0x430: (0x78, u32(30)),
        0x460: (0x80, struct.pack("<ii", 3, -5)),
        0x498: (0x88, struct.pack("<ii", -7, 11)),
        0x4d0: (0x90, struct.pack("<ii", 13, -17)),
    }

    cases = [
        ("sakura_reset_guard", 0, 1, 0, 0, 1.5, 0.0, 0),
        ("mist_no_reset",      1, 0, 0, 0, 0.0, 0.75, 1),
        ("foam_default",       0, 0, 0, 0, 0.0, 0.0, 1),
        ("c8_skip_scene",      1, 0, 1, 0, 0.0, 0.0, 1),
        ("cf_skip_weather",    0, 0, 0, 1, 1.0, 1.0, 1),
        ("nan_sakura_mist",    0, 0, 0, 0, float("nan"), float("nan"), 1),
    ]
    for desc, b521, rst_f, c8_f, cf_f, sak, mst, grd_init in cases:
        mem = {
            mgr + 0x08: u64(p8),
            mgr + 0x40: u64(p40),
            mgr + 0x4e8: u64(vt_pp),
            mgr + 0x500: u32(0x100),
            mgr + 0x508: u64(HEAP_BASE + 0x7000),
            mgr + 0x518: u32(0x123),
            mgr + 0x521: u8(b521),
            mgr + 0x522: u16(3),
            mgr + 0x4e0: u32(99),
            mgr + 0x9f0: u32(88),
            mgr + 0x1994: u32(77),
            p8 + 8: u64(p8_8),
            p8_8 + 0x158: u64(vt_f0),
            vt_pp + 0x20: u64(fn_20),
            vt_f0 + 0xf0: u64(fn_f0),
            got_e7: u64(fn_gpu),
            got_d6: u64(HEAP_BASE + 0x7400),
            got_78: u64(g780),
            got_ba: u64(HEAP_BASE + 0x7500),
            got_a3: u64(HEAP_BASE + 0x7600),
            got_cd: u64(HEAP_BASE + 0x7700),
            got_gr: u8(grd_init),
            got_ds: u64(0x4343290 if grd_init else 0),
            g780 + 0x70: u64(g70),
            g780 + 0x78: u64(g78),
            g780 + 0x140: u32(12345),
            g70 + 0xc8: u8(c8_f),
            g70 + 0xcf: u8(cf_f),
            g78 + 0x50: struct.pack("<fff", 1.0, 2.0, 3.0),
            act: u64(act_v),
            act_v + 0x20: u64(fn_rtti),
            val_b + 0x100: u8(rst_f),
        }
        for off, (voff, payload) in param_map.items():
            mem[p40 + off] = u64(vt_f0)
            mem[val_b + voff] = payload

        def st_f0(ctx, a):
            x0 = ctx.get_x(0)
            ctx.log.append(("f0", ctx.get_lr(), x0))
            if x0 == p8_8 + 0x158:
                ctx.set_x(0, val_b + 0x100)
            else:
                voff = param_map[x0 - p40][0]
                ctx.set_x(0, val_b + voff)

        def st_fe00(ctx, a):
            out = ctx.get_x(0)
            ctx.log.append(("fe00", ctx.get_lr(), out, ctx.get_x(1), ctx.get_x(2)))
            ctx.wr(out, u64(act))
            ctx.wr(out + 10, u8(1))

        def st_cbd0(ctx, a):
            ctx.log.append(("cbd0", ctx.get_lr(), ctx.rd(ctx.get_x(0), 12)))
            ctx.set_s(0, 10.0); ctx.set_s(1, 20.0); ctx.set_s(2, 30.0)

        def st_cd10(ctx, a):
            ctx.log.append(("cd10", ctx.get_lr(), ctx.rd(ctx.get_x(0), 12)))
            ctx.set_s(0, 1.0); ctx.set_s(1, 2.0); ctx.set_s(2, 3.5)

        stubs = {
            0x029eeaf0: lambda ctx, a: ctx.log.append(("eaf0", ctx.get_lr(), ctx.get_x(0))),
            fn_20:      lambda ctx, a: (ctx.log.append(("v20", ctx.get_lr())), ctx.set_x(0, 0x40)),
            fn_gpu:     lambda ctx, a: (ctx.log.append(("gpu", ctx.get_lr(), ctx.get_x(0))), ctx.set_x(0, 0x80000000)),
            fn_f0:      st_f0,
            0x010c29b0: lambda ctx, a: ctx.log.append(("29b0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1))),
            0x010c2a10: lambda ctx, a: ctx.log.append(("2a10", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1))),
            0x010c2a90: lambda ctx, a: ctx.log.append(("2a90", ctx.get_lr(), ctx.get_x(0))),
            0x0103fe00: st_fe00,
            0x0320e3e0: lambda ctx, a: (ctx.log.append(("g_acq", ctx.get_lr(), ctx.get_x(0))), ctx.set_x(0, 1)),
            0x0320e3f0: lambda ctx, a: (ctx.log.append(("g_rel", ctx.get_lr(), ctx.get_x(0))), ctx.wr(ctx.get_x(0), u8(1))),
            fn_rtti:    lambda ctx, a: (ctx.log.append(("rtti", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, 1)),
            0x01565070: lambda ctx, a: (ctx.log.append(("5070", ctx.get_lr())), ctx.set_x(0, HEAP_BASE + 0x7800)),
            0x0152c270: lambda ctx, a: ctx.log.append(("c270", ctx.get_lr(), ctx.get_x(0))),
            0x0173cbd0: st_cbd0,
            0x01133c80: lambda ctx, a: (ctx.log.append(("3c80", ctx.get_lr())), ctx.set_x(0, HEAP_BASE + 0x7900)),
            0x0152bd40: lambda ctx, a: ctx.log.append(("bd40", ctx.get_lr(), ctx.get_x(2), ctx.get_x(3))),
            0x0152c400: lambda ctx, a: ctx.log.append(("c400", ctx.get_lr(), ctx.rd(ctx.get_x(1), 16))),
            0x0156bed0: lambda ctx, a: ctx.log.append(("bed0", ctx.get_lr(), ctx.get_x(0))),
            0x0152c0e0: lambda ctx, a: ctx.log.append(("c0e0", ctx.get_lr())),
            0x0152b420: lambda ctx, a: (ctx.log.append(("b420", ctx.get_lr())), ctx.set_s(0, 2.25)),
            0x0173cd10: st_cd10,
            0x01795ae0: lambda ctx, a: (ctx.log.append(("5ae0", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1))), ctx.set_x(0, env)),
            0x011fd800: lambda ctx, a: (ctx.log.append(("d800", ctx.get_lr())), ctx.set_x(0, 0x20260405)),
            0x01203820: lambda ctx, a, s=sak: (ctx.log.append(("3820", ctx.get_lr())), ctx.set_s(0, s)),
            0x01206a30: lambda ctx, a, s=mst: (ctx.log.append(("6a30", ctx.get_lr())), ctx.set_s(0, s)),
            0x0166bf70: lambda ctx, a: ctx.log.append(("bf70", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.rd(ctx.get_x(2), 16), ctx.get_s_bits(0))),
            0x0166c110: lambda ctx, a: ctx.log.append(("c110", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1))),
            0x01040040: lambda ctx, a: ctx.log.append(("0040", ctx.get_lr())),
        }
        h.run_both(0x0166b970, x_in={0: mgr}, mem_init=mem,
                   check_ranges=[(mgr + 0x4e0, 0x50), (env + 0x4f0, 0x1d0)],
                   stubs=stubs, label=desc, expect_exported_only=True)
    print(f"  [PASS] hle_game_0166b970 (FieldUnitModelMgr::calc, exported orig): {len(cases)}/{len(cases)}")


# ============================================================================
# Exported orig B: 0x01044e20 (ModelComponent::calcCulling, 312 insns)
# ============================================================================
def test_01044e20(h: Harness):
    mc    = HEAP_BASE + 0x1000
    act   = HEAP_BASE + 0x1c00
    pact  = HEAP_BASE + 0x1f00
    pmc   = HEAP_BASE + 0x2200
    g780  = HEAP_BASE + 0x3000
    g50   = HEAP_BASE + 0x3200
    wao   = HEAP_BASE + 0x3a00
    shmgr = HEAP_BASE + 0x4400
    sharr = HEAP_BASE + 0x6000
    frust = HEAP_BASE + 0x8000
    cull  = HEAP_BASE + 0x9000
    cvt   = HEAP_BASE + 0x9100
    sph   = HEAP_BASE + 0x9200
    fn_cu = STUB_BASE + 0x0500

    got_78 = h.rd_clean64(0x042d0780)
    got_98 = h.rd_clean64(0x042d2098)
    got_a0 = h.rd_clean64(0x042d20a0)

    cases = [
        # (desc, f8f8, f8f9, w24, pid, r_frust, r_sh_rad, pl_cut)
        ("parent_inherit_vis",    0x0000, 0x10, 0, 42, 1, 5.0,  0),
        ("main_vis_and_ao",       0x4000, 0x00, 0, 0,  1, 5.0,  0),
        ("main_culled_sh_vis",    0x0000, 0x00, 0, 0,  0, 5.0,  0),
        ("main_culled_sh_cull",   0x0000, 0x00, 0, 0,  0, -1.0, 0),
        ("world_curve_plane_cut", 0x0008, 0x00, 0, 0,  1, 5.0,  1),
        ("secondary_scene_w24_1", 0x4000, 0x02, 1, 0,  1, 5.0,  0),
        ("sh_plane_reject",       0x0000, 0x00, 0, 0,  0, 0.1,  0),
        ("world_curve_parent_ok", 0x0008, 0x00, 0, 99, 1, 5.0,  1),
        ("world_curve_bit9",      0x0208, 0x00, 0, 0,  1, 5.0,  1),
        ("cull_off_shadow_skip",  0x0000, 0x00, 1, 0,  0, 5.0,  0),
    ]
    for desc, f8f8, f8f9, w24, pid, r_frust, r_sh_rad, pl_cut in cases:
        mem = {
            mc + 0x48: u64(act),
            mc + 0x8a8: u64(HEAP_BASE + 0x9500),
            mc + 0x8b0: u32(w24),
            mc + 0x8f8: u32(f8f8),
            mc + 0x8f9: u8(f8f9),
            mc + 0x938: u64(cull),
            act + 0x230: u32(1),
            act + 0x234: u32(pid),
            pact + 0x60: u64(pmc),
            pmc + 0x8f9: u8(0x02),
            cull: u64(cvt),
            cvt: u64(fn_cu),
            got_78: u64(g780),
            g780 + 0x50: u64(g50),
            g780 + 0x78: u64(HEAP_BASE + 0x9600),
            g50 + 0x38 + 0x70: u64(wao),
            g50 + 0x38 + 0x348 + 0x70: u64(wao),
            wao + 0x740: struct.pack("<QQQ", 1, 2, 3),
            shmgr + 0x1a70: u32(2),
            shmgr + 0x1a78: u64(sharr),
            sharr + 0x378: u64(frust),
            frust + 0x438: u32(2),
            frust + 0x43c: struct.pack("<ffff", 1.0, 0.0, 0.0, 2.0),
            frust + 0x44c: struct.pack("<ffff", 0.0, 1.0, 0.0, 0.5),
            sph: struct.pack("<ffff", 1.0, 2.0, 3.0, 4.0),
            got_98: u8(pl_cut),
            got_a0: struct.pack("<ffff", 0.0, 0.0, 1.0, 1.0),
        }

        def st_81e0(ctx, a, rad=r_sh_rad):
            ctx.log.append(("81e0", ctx.get_lr()))
            ctx.wr(ctx.get_x(1), struct.pack("<ffff", 1.5, 2.5, 3.5, rad))

        def st_fef0(ctx, a):
            out = ctx.get_x(0)
            ctx.log.append(("fef0", ctx.get_lr()))
            ctx.wr(out, u64(pact))
            ctx.wr(out + 8, u8(1))
            ctx.wr(out + 10, u8(1))

        def st_ca90(ctx, a):
            ctx.log.append(("ca90", ctx.get_lr()))
            ctx.set_s(0, 1.0); ctx.set_s(1, 2.0); ctx.set_s(2, 3.0)

        def st_cd10(ctx, a):
            ctx.log.append(("cd10", ctx.get_lr()))
            ctx.set_s(0, 0.5); ctx.set_s(1, 1.5); ctx.set_s(2, 2.5)

        stubs = {
            0x01795640: lambda ctx, a: (ctx.log.append(("5640", ctx.get_lr(), ctx.get_x(1))), ctx.set_x(0, HEAP_BASE + 0x9700)),
            0x02ab81e0: st_81e0,
            0x0103fef0: st_fef0,
            0x01040040: lambda ctx, a: ctx.log.append(("0040", ctx.get_lr())),
            fn_cu:      lambda ctx, a: (ctx.log.append(("cull", ctx.get_lr())), ctx.set_x(0, 1)),
            0x017956e0: lambda ctx, a: (ctx.log.append(("56e0", ctx.get_lr())), ctx.set_x(0, 1)),
            0x0173ca90: st_ca90,
            0x01047660: lambda ctx, a, r=r_frust: (ctx.log.append(("7660", ctx.get_lr(), ctx.get_s_bits(0))), ctx.set_x(0, r)),
            0x01795700: lambda ctx, a: (ctx.log.append(("5700", ctx.get_lr())), ctx.set_x(0, sph)),
            0x029aaa00: lambda ctx, a: (ctx.log.append(("aa00", ctx.get_lr(), ctx.rd(ctx.get_x(1), 16))), ctx.set_x(0, 0)),
            0x0173ca00: lambda ctx, a: (ctx.log.append(("ca00", ctx.get_lr())), ctx.set_x(0, 1)),
            0x0173cd10: st_cd10,
            0x01794f30: lambda ctx, a: (ctx.log.append(("4f30", ctx.get_lr())), ctx.set_x(0, shmgr)),
            0x01795740: lambda ctx, a: (ctx.log.append(("5740", ctx.get_lr())), ctx.set_x(0, 0)),
            0x029aa980: lambda ctx, a: (ctx.log.append(("a980", ctx.get_lr())), ctx.set_x(0, 1)),
            0x01045300: lambda ctx, a: (ctx.log.append(("5300", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1), ctx.get_x(2), ctx.get_x(3))), ctx.set_x(0, ctx.get_x(1))),
            0x01032310: lambda ctx, a: (ctx.log.append(("2310", ctx.get_lr())), ctx.set_x(0, 0)),
            0x011037a0: lambda ctx, a: (ctx.log.append(("37a0", ctx.get_lr())), ctx.set_s(0, 1.25)),
        }
        h.run_both(0x01044e20, x_in={0: mc}, mem_init=mem, check_x0=True,
                   stubs=stubs, label=desc, expect_exported_only=True)
    print(f"  [PASS] hle_game_01044e20 (ModelComponent::calcCulling, exported orig): {len(cases)}/{len(cases)}")


# ============================================================================
# Exported orig C: 0x02055e70 (SoundMgr::calc, 446 insns)
# ============================================================================
def test_02055e70(h: Harness):
    sm    = HEAP_BASE + 0x10000
    arg1  = HEAP_BASE + 0x1000
    g_c88 = HEAP_BASE + 0x2000
    g_388 = HEAP_BASE + 0x2400
    p50   = HEAP_BASE + 0x2600
    vt50  = HEAP_BASE + 0x2700
    s_ret = HEAP_BASE + 0x2800
    s_vt  = HEAP_BASE + 0x2900
    s_txt = HEAP_BASE + 0x2a00
    fn_58 = STUB_BASE + 0x0600
    fn_tr = STUB_BASE + 0x0610

    got_d60 = h.rd_clean64(0x042ffd60)
    got_c88 = h.rd_clean64(0x042d0c88)
    got_388 = h.rd_clean64(0x04300388)
    got_c90 = h.rd_clean64(0x042d3c90)

    cases = [
        # (desc, b0, b1, old_e8, old_ea, scene_id, g344, g33c, r_a6a0, d4, d8)
        ("steady_active_dispatch", 1, 1, 0x02, 0x00, 0xFFFF, 1, 5,  0, 0, 0),
        ("rising_edge_scene_chg",  1, 1, 0x00, 0x13, 0x0007, 0, -1, 1, 0, 0),
        ("falling_edge_lpt",       0, 1, 0x02, 0x01, 0xFFFF, 1, -2, 0, 0, 0),
        ("skip_flag_d8_set",       1, 1, 0x02, 0x02, 0xFFFF, 0, 0,  0, 0, 1),
        ("both_zero_inactive",     0, 0, 0x00, 0x10, 0xFFFF, 0, 0,  0, 0, 0),
        ("d4_busy_skip_dispatch",  1, 1, 0x02, 0x00, 0xFFFF, 1, 0,  0, 1, 0),
    ]
    for desc, b0, b1, oe8, oea, sid, g344, g33c, ra6, d4, d8 in cases:
        mem = {
            arg1: u8(b0) + u8(b1),
            sm + 0x215e8: u8(oe8),
            sm + 0x215ea: u8(oea),
            sm + 0x215eb: u8(0),
            sm + 0x221b0: u8(1),
            sm + 0x221b4: u32(2),
            sm + 0x221bc: u16(0x0003),
            sm + 0x1a96d0: u8(1),
            sm + 0x1a96d4: u32(d4),
            sm + 0x1a96d8: u32(d8),
            sm + 0x1a9718: u64(0xABCDEF),
            got_d60: u16(sid),
            got_c88: u64(g_c88),
            g_c88 + 0x33c: i32(g33c),
            g_c88 + 0x344: u8(g344),
            got_388: u64(g_388),
            g_388 + 0x50: u64(p50),
            p50: u64(vt50),
            vt50 + 0x58: u64(fn_58),
            got_c90: u64(HEAP_BASE + 0x2c00),
            s_ret: u64(s_vt),
            s_ret + 8: u64(s_txt),
            s_ret + 0x38: u32(77),
            s_vt + 0x18: u64(fn_tr),
            s_txt: b"IslandMain\x00",
        }

        def st_memcpy(ctx, a):
            d, s, n = ctx.get_x(0), ctx.get_x(1), ctx.get_x(2)
            ctx.log.append(("memcpy", ctx.get_lr(), d, s, n))
            if n:
                ctx.wr(d, ctx.rd(s, n))

        def st_9510(ctx, a):
            ctx.log.append(("9510", ctx.get_lr(), ctx.get_x(1)))
            ctx.wr(ctx.get_x(0), u32(9))
            ctx.set_x(0, 1)

        stubs = {
            0x029a25a0: lambda ctx, a: ctx.log.append(("lock", ctx.get_lr(), ctx.get_x(0))),
            0x029a25c0: lambda ctx, a: ctx.log.append(("unlk", ctx.get_lr(), ctx.get_x(0))),
            0x01f44d90: lambda ctx, a: (ctx.log.append(("4d90", ctx.get_lr(), ctx.rd(ctx.get_x(0), 16))), ctx.set_x(0, 1)),
            0x01f44ad0: lambda ctx, a: (ctx.log.append(("4ad0", ctx.get_lr(), ctx.rd(ctx.get_x(0), 16))), ctx.set_x(0, 4)),
            0x01ee9640: lambda ctx, a: (ctx.log.append(("9640", ctx.get_lr())), ctx.set_x(0, 1)),
            0x01fef420: lambda ctx, a: (ctx.log.append(("f420", ctx.get_lr())), ctx.set_x(0, s_ret)),
            0x02990780: lambda ctx, a: ctx.log.append(("0780", ctx.get_lr(), ctx.get_x(0))),
            fn_tr:      lambda ctx, a: ctx.log.append(("ter", ctx.get_lr(), ctx.get_x(0))),
            0x0320e430: st_memcpy,
            0x02109510: st_9510,
            0x0257a6a0: lambda ctx, a, r=ra6: (ctx.log.append(("a6a0", ctx.get_lr())), ctx.set_x(0, r)),
            0x02056570: lambda ctx, a: ctx.log.append(("6570", ctx.get_lr(), ctx.get_x(0))),
            0x0171d710: lambda ctx, a: (ctx.log.append(("d710", ctx.get_lr())), ctx.set_x(0, 0)),
            0x0203ca40: lambda ctx, a: ctx.log.append(("ca40", ctx.get_lr(), ctx.get_x(0))),
            0x02056a10: lambda ctx, a: ctx.log.append(("6a10", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1))),
            0x0201d4d0: lambda ctx, a: ctx.log.append(("d4d0", ctx.get_lr(), ctx.get_x(0))),
            0x0201d510: lambda ctx, a: ctx.log.append(("d510", ctx.get_lr(), ctx.get_x(0))),
            0x029a3d20: lambda ctx, a: (ctx.log.append(("3d20", ctx.get_lr(), ctx.get_x(0))), ctx.set_x(0, ctx.get_x(0) + 10)),
            fn_58:      lambda ctx, a: ctx.log.append(("fn58", ctx.get_lr(), ctx.get_x(0), ctx.get_x(1))),
            0x029904f0: lambda ctx, a: ctx.log.append(("04f0", ctx.get_lr(), ctx.rd(ctx.get_x(1), 16))),
            0x03200b70: lambda ctx, a: ctx.log.append(("0b70", ctx.get_lr(), ctx.get_x(0), ctx.rd(ctx.get_x(1), 0x50))),
            0x03200f50: lambda ctx, a: ctx.log.append(("0f50", ctx.get_lr(), ctx.get_x(0))),
            0x010d1e00: lambda ctx, a: ctx.log.append(("1e00", ctx.get_lr(), ctx.get_x(0), ctx.rd(ctx.get_x(1), 0x48))),
        }
        h.run_both(0x02055e70, x_in={0: sm, 1: arg1}, mem_init=mem,
                   check_ranges=[
                       (sm + 0x215e8, 8),
                       (sm + 0x221b0, 16),
                       (sm + 0x1a96d0, 16),
                       (sm + 0x1a9818, 12),
                   ],
                   stubs=stubs, label=desc, expect_exported_only=True)
    print(f"  [PASS] hle_game_02055e70 (SoundMgr::calc, exported orig): {len(cases)}/{len(cases)}")


# ============================================================================
# Wave W.3 Bug A regression tests (non-standalone builds with real perf hooks)
#   1. hle_game_01044e20: clean_shd_off && (w22 & 1) != 0 -> shadow_vis == 1
#      (both wao_skip and do_ao paths), and clean_shd_off && (w22 & 1) == 0
#      -> shadow_vis == 0 (both fast-skip and do_ao paths).
#   2. hle_game_01045300: defense-in-depth clears flag_ent+2 bit 4 when
#      b8 != 0 && (shadow_vis & 1) == 0 even if a caller passes (1, 0).
# ============================================================================
def test_01044e20_clean_shadow_off(h: Harness, tmpdir: Path):
    wrap_c = tmpdir / "t33_nonstandalone_wrap.c"
    wrap_c.write_text(
        '#include "rt.h"\n'
        '#undef ACNH_HOT\n'
        '#define ACNH_HOT\n'
        f'#include "{ROOT / "runtime" / "hle" / "game_hot_hle_t33_island_cold.c"}"\n'
    )
    harness_c = tmpdir / "t33_nonstandalone_harness.c"
    harness_c.write_text(r"""
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cpu.h"
#include "game_hot_hle.h"

extern void hle_game_01044e20(Cpu *c);

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;
static int g_mock_clean_shd_off = 0;
static int g_mock_wao_skip      = 0;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }
void test_set_perf_flags(int clean_shd_off, int wao_skip) {
    g_mock_clean_shd_off = clean_shd_off;
    g_mock_wao_skip      = wao_skip;
}

bool acnh_perf_depth_shadow_clean_off_active(void) { return g_mock_clean_shd_off != 0; }
bool acnh_perf_is_worldao_skipped(void)            { return g_mock_wao_skip != 0; }

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}
void rt_dispatch(Cpu *c) {
    if (g_cb) g_cb(c, c->pc);
}
void hle_override(uint64_t guest_addr, void (*fn)(Cpu *), const char *name) {
    (void)guest_addr; (void)fn; (void)name;
}
void test_invoke_01044e20(Cpu *c) {
    g_guest_base = c->mem;
    hle_game_01044e20(c);
}
""")
    lib_path = tmpdir / "libt33_nonstandalone.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(wrap_c), str(harness_c),
        "-lm", "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"Non-standalone t33 compile failed:\n{res.stdout}\n{res.stderr}")

    nslib = ctypes.CDLL(str(lib_path))
    nslib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    nslib.test_set_perf_flags.argtypes = [ctypes.c_int, ctypes.c_int]
    nslib.test_invoke_01044e20.argtypes = [ctypes.POINTER(Cpu)]

    mc    = HEAP_BASE + 0x1000
    act   = HEAP_BASE + 0x1c00
    g780  = HEAP_BASE + 0x3000
    g50   = HEAP_BASE + 0x3200
    g58   = HEAP_BASE + 0x4000
    h78   = HEAP_BASE + 0x5200
    wao   = HEAP_BASE + 0x5600
    shmgr = HEAP_BASE + 0x6000
    sharr = HEAP_BASE + 0x8000
    frust = HEAP_BASE + 0xa000

    got_78 = h.rd_clean64(0x042d0780)
    got_98 = h.rd_clean64(0x042d2098)

    cases = [
        # (desc, clean_shd_off, wao_skip, r_frust, r_sh_rad, exp_main, exp_shd, exp_ao)
        ("clean_off_wao_skip_main_vis",      1, 1, 1,  5.0, 1, 1, 2),
        ("clean_off_do_ao_main_vis",         1, 0, 1,  5.0, 1, 1, 1),
        ("clean_off_wao_skip_main_culled",   1, 1, 0,  5.0, 0, 0, 2),
        ("clean_off_do_ao_main_culled_insh", 1, 0, 0,  5.0, 0, 0, 1),
        ("clean_off_do_ao_main_culled_out",  1, 0, 0, -1.0, 0, 0, 0),
        ("clean_on_wao_skip_main_vis",       0, 1, 1,  5.0, 1, 1, 2),
        ("clean_on_do_ao_main_vis",          0, 0, 1,  5.0, 1, 1, 1),
        ("clean_on_do_ao_main_culled_insh",  0, 0, 0,  5.0, 0, 1, 1),
        ("clean_on_wao_skip_main_culled",    0, 1, 0,  5.0, 0, 1, 2),
    ]

    arena = (ctypes.c_uint8 * ARENA_SIZE)()
    base_ptr = ctypes.addressof(arena)
    ctypes.memmove(base_ptr + MAIN_BASE, h.main_img_clean, h.main_img_size)
    sp_init = STACK_BASE + STACK_SIZE - 0x4000

    for desc, shd_off, wao_skip, r_frust, r_sh_rad, exp_main, exp_shd, exp_ao in cases:
        ctypes.memset(base_ptr + HEAP_BASE, 0, 0x20000)
        ctypes.memset(base_ptr + STACK_BASE, 0, STACK_SIZE)
        mem = {
            mc + 0x48: u64(act),
            mc + 0x8a8: u64(HEAP_BASE + 0xb000),
            mc + 0x8b0: u32(0),
            mc + 0x8f8: u32(0),
            mc + 0x8f9: u8(0),
            mc + 0x938: u64(0),
            got_78: u64(g780),
            got_98: u8(0),
            g780 + 0x50: u64(g50),
            g780 + 0x58: u64(g58),  # p58 != 0 -> x21 = g58 + 0x138 (non-null), box slot = 0 -> aabb_ok = 1
            g780 + 0x78: u64(h78),  # h78 + 0x3c = 0.0f -> t33_inline_0173ca00 returns 1
            g50 + 0x38 + 0x70: u64(wao),
            wao + 0x740: struct.pack("<QQQ", 1, 2, 3),
            shmgr + 0x1a70: u32(2),
            shmgr + 0x1a78: u64(sharr),
            sharr + 0x378: u64(frust),
            frust + 0x438: u32(2),
            frust + 0x43c: struct.pack("<ffff", 1.0, 0.0, 0.0, 2.0),
            frust + 0x44c: struct.pack("<ffff", 0.0, 1.0, 0.0, 0.5),
        }
        for addr, data in mem.items():
            ctypes.memmove(base_ptr + addr, data, len(data))

        calls_5300 = []

        def _cb(cp, addr):
            cpu_obj = cp.contents
            if addr == 0x02ab81e0:
                ctypes.memmove(base_ptr + cpu_obj.x[1], struct.pack("<ffff", 1.5, 2.5, 3.5, r_sh_rad), 16)
            elif addr == 0x0173ca90:
                for idx, val in enumerate((1.0, 2.0, 3.0)):
                    buf = struct.pack("<f", val) + b"\x00" * 12
                    for k in range(16):
                        cpu_obj.v[idx].b[k] = buf[k]
            elif addr == 0x01047660:
                cpu_obj.x[0] = r_frust
            elif addr == 0x01794f30:
                cpu_obj.x[0] = shmgr
            elif addr == 0x01795740:
                cpu_obj.x[0] = 0
            elif addr == 0x029aa980:
                cpu_obj.x[0] = 1
            elif addr == 0x01045300:
                calls_5300.append((cpu_obj.x[0], cpu_obj.x[1], cpu_obj.x[2], cpu_obj.x[3]))
                cpu_obj.x[0] = 1 if (cpu_obj.x[1] & 1) or (cpu_obj.x[2] & 1) else 0
            else:
                raise AssertionError(f"[{desc}] Unexpected guest call to 0x{addr:08x}")

        cb_ref = GUEST_CALL_CB(_cb)
        nslib.test_set_guest_callback(cb_ref)
        nslib.test_set_perf_flags(shd_off, wao_skip)

        c_cpu = Cpu()
        c_cpu.mem = base_ptr
        c_cpu.sp = sp_init
        c_cpu.x[0] = mc
        c_cpu.x[30] = RET_LR
        nslib.test_invoke_01044e20(ctypes.byref(c_cpu))

        assert c_cpu.sp == sp_init, f"[{desc}] SP mismatch"
        assert c_cpu.x[30] == RET_LR, f"[{desc}] LR mismatch"
        assert len(calls_5300) == 1, f"[{desc}] expected 1 call to 0x01045300, got {calls_5300}"
        got_mc, got_main, got_shd, got_ao = calls_5300[0]
        assert (got_mc, got_main, got_shd, got_ao) == (mc, exp_main, exp_shd, exp_ao), (
            f"[{desc}] 0x01045300 args mismatch: got=({got_mc:#x}, main={got_main}, shd={got_shd}, ao={got_ao}) "
            f"expected=({mc:#x}, main={exp_main}, shd={exp_shd}, ao={exp_ao})"
        )
        exp_ret = 1 if (exp_main or exp_shd) else 0
        assert c_cpu.x[0] == exp_ret, f"[{desc}] ret={c_cpu.x[0]} expected {exp_ret}"

    print(f"  [PASS] hle_game_01044e20 (Wave W.3 Bug A clean_shd_off non-standalone): {len(cases)}/{len(cases)}")


def test_01045300_shadow_only_defense_in_depth(tmpdir: Path):
    wrap_c = tmpdir / "t16_nonstandalone_wrap.c"
    wrap_c.write_text(
        '#include "rt.h"\n'
        '#undef ACNH_HOT\n'
        '#define ACNH_HOT\n'
        f'#include "{ROOT / "runtime" / "hle" / "game_hot_hle_t16_cull.c"}"\n'
    )
    harness_c = tmpdir / "t16_nonstandalone_harness.c"
    harness_c.write_text(r"""
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "cpu.h"
#include "game_hot_hle_t16_cull.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

void test_set_guest_callback(GuestCallCb cb) { g_cb = cb; }
bool acnh_perf_is_shadow_skipped(void)  { return false; }
bool acnh_perf_is_worldao_skipped(void) { return false; }
void hle_game_01761420(Cpu *c)          { (void)c; }

void rt_dispatch(Cpu *c) {
    if (g_cb) g_cb(c, c->pc);
}
void hle_override(uint64_t guest_addr, void (*fn)(Cpu *), const char *name) {
    (void)guest_addr; (void)fn; (void)name;
}
uint64_t ldx32(Cpu *c, uint64_t addr) {
    uint32_t v = 0u;
    memcpy(&v, c->mem + (uint32_t)addr, 4u);
    return (uint64_t)v;
}
uint32_t stx32(Cpu *c, uint64_t addr, uint64_t val) {
    uint32_t v = (uint32_t)val;
    memcpy(c->mem + (uint32_t)addr, &v, 4u);
    return 0u;
}
void test_invoke_01045300(Cpu *c) {
    g_guest_base = c->mem;
    hle_game_01045300(c);
}
""")
    lib_path = tmpdir / "libt16_nonstandalone.dylib"
    cmd = [
        "cc", "-O2", "-ffp-contract=off", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        f"-I{ROOT / 'runtime' / 'include'}",
        f"-I{ROOT / 'runtime' / 'hle'}",
        str(wrap_c), str(harness_c),
        "-lm", "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"Non-standalone t16 compile failed:\n{res.stdout}\n{res.stderr}")

    t16lib = ctypes.CDLL(str(lib_path))
    t16lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    t16lib.test_invoke_01045300.argtypes = [ctypes.POINTER(Cpu)]

    arena = (ctypes.c_uint8 * 0x06500000)()
    base_ptr = ctypes.addressof(arena)
    sp_init = STACK_BASE + STACK_SIZE - 0x4000

    mc      = HEAP_BASE + 0x1000
    mlist   = HEAP_BASE + 0x2000
    marr    = HEAP_BASE + 0x2100
    ment    = HEAP_BASE + 0x2200
    x23     = HEAP_BASE + 0x2300
    vtbl    = HEAP_BASE + 0x2500
    p40     = HEAP_BASE + 0x2800
    p50     = HEAP_BASE + 0x2900
    x24     = HEAP_BASE + 0x2a00
    fl_arr  = HEAP_BASE + 0x2b00
    fn_b8   = STUB_BASE + 0x100
    fn_218  = STUB_BASE + 0x110

    def _run(main_vis, shadow_vis, ao_vis, init_slot0=0, init_slot1=0, init_ao_word=1):
        ctypes.memset(base_ptr + HEAP_BASE, 0, 0x4000)
        mem = {
            mc + 0x8a8: u64(mlist),
            mlist + 0x30: u32(1),
            mlist + 0x38: u64(marr),
            marr: u64(ment),
            ment: u64(x23),
            x23: u64(vtbl),
            x23 + 0x40: u64(p40),
            x23 + 0x50: u64(p50),
            x23 + 0x70: u64(x24),
            vtbl + 0xb8: u64(fn_b8),
            vtbl + 0x218: u64(fn_218),
            x24: u32(init_ao_word),
            x24 + 0x10: u64(fl_arr),
            # Shape 0: gsys_dynamic_depth_shadow_only proxy (b6=1, b7=0, b8=1)
            fl_arr + 0: u32((1 << 6) | (1 << 8)),
            # Shape 1: normal visible mesh (b6=1, b7=1, b8=0)
            fl_arr + 4: u32((1 << 6) | (1 << 7)),
            p40 + 0 * 12 + 2: u16(init_slot0),
            p40 + 1 * 12 + 2: u16(init_slot1),
        }
        for addr, data in mem.items():
            ctypes.memmove(base_ptr + addr, data, len(data))

        def _cb(cp, addr):
            cpu_obj = cp.contents
            if addr == fn_b8:
                cpu_obj.x[0] = 2  # 2 shapes
            elif addr == fn_218:
                cpu_obj.x[0] = 1  # 1 view
            else:
                raise AssertionError(f"Unexpected t16 call to 0x{addr:08x}")

        cb_ref = GUEST_CALL_CB(_cb)
        t16lib.test_set_guest_callback(cb_ref)

        c_cpu = Cpu()
        c_cpu.mem = base_ptr
        c_cpu.sp = sp_init
        c_cpu.x[0] = mc
        c_cpu.x[1] = main_vis
        c_cpu.x[2] = shadow_vis
        c_cpu.x[3] = ao_vis
        c_cpu.x[30] = RET_LR
        t16lib.test_invoke_01045300(ctypes.byref(c_cpu))

        s0 = struct.unpack_from("<H", ctypes.string_at(base_ptr + p40 + 0 * 12 + 2, 2), 0)[0]
        s1 = struct.unpack_from("<H", ctypes.string_at(base_ptr + p40 + 1 * 12 + 2, 2), 0)[0]
        ao_w = struct.unpack_from("<I", ctypes.string_at(base_ptr + x24, 4), 0)[0]
        return s0, s1, ao_w

    # Case 1: Defense-in-depth on (main_vis=1, shadow_vis=0, ao_vis=2) with pre-set bit4=1 on shape 0
    s0, s1, ao_w = _run(1, 0, 2, init_slot0=0x12, init_slot1=0x00, init_ao_word=1)
    assert (s0 & 0x10) == 0 and (s0 & 0x02) == 0, f"Shadow-only proxy leaked bit4! s0=0x{s0:04x}"
    assert (s1 & 0x10) == 0x10 and (s1 & 0x03) == 0, f"Normal visible mesh broken! s1=0x{s1:04x}"
    assert (ao_w & 1) == 1, f"ao_vis=2 sentinel clobbered cached AO bit! ao_w=0x{ao_w:08x}"

    # Case 2: Normal (main_vis=1, shadow_vis=1, ao_vis=2) preserves bit4=1 & bit1=1 on proxy
    s0, s1, ao_w = _run(1, 1, 2, init_slot0=0x00, init_slot1=0x00, init_ao_word=1)
    assert (s0 & 0x13) == 0x12, f"Proxy (1,1) expected bit4|bit1 (0x12), got 0x{s0:04x}"
    assert (s1 & 0x13) == 0x11, f"Normal (1,1) expected bit4|bit0 (0x11), got 0x{s1:04x}"
    assert (ao_w & 1) == 1

    # Case 3: Off-screen (main_vis=0, shadow_vis=0, ao_vis=0) clears everything
    s0, s1, ao_w = _run(0, 0, 0, init_slot0=0x13, init_slot1=0x13, init_ao_word=1)
    assert (s0 & 0x13) == 0 and (s1 & 0x13) == 0 and (ao_w & 1) == 0

    print("  [PASS] hle_game_01045300 (Wave W.3 Bug A shadow-only defense-in-depth): 3/3")


def main():
    main_nso = DEFAULT_MAIN_NSO if DEFAULT_MAIN_NSO.exists() else FALLBACK_MAIN_NSO
    assert main_nso.exists(), f"main NSO not found at {main_nso}"

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        n = lib.test_t33_count()
        pcs = [lib.test_t33_pc(i) for i in range(n)]
        expected = [
            0x0104b9d0, 0x01759810, 0x015fcab0, 0x015fcae0,
            0x01653e60, 0x017f1220, 0x017f91c0, 0x017d4130,
            0x017d57f0, 0x017d14f0, 0x017d04a0, 0x0207f8b0,
            0x0207ea20, 0x0207f900, 0x017d3f60, 0x01047080,
            0x02662e60, 0x01110dd0,
        ]
        assert pcs == expected, f"Registered PC list mismatch:\n  got:      {[hex(p) for p in pcs]}\n  expected: {[hex(p) for p in expected]}"
        for forbidden in (0x0166b970, 0x01044e20, 0x02055e70):
            assert forbidden not in pcs, f"acnh_perf_hooks-wrapped PC 0x{forbidden:08x} MUST NOT be in t33 table!"
        print(f"=== Tier-33 Wave C+ Island COLD HLE Unicorn Bit-Exact Diff Suite ({n} table PCs + 3 perf-hook origs) ===")

        h = Harness(main_nso, lib)
        test_0104b9d0_and_01759810(h)
        test_putitem_pack(h)
        test_human_model_pack(h)
        test_p1_triggers(h)
        test_01110dd0(h)
        test_0166b970(h)
        test_01044e20(h)
        test_02055e70(h)
        test_01044e20_clean_shadow_off(h, Path(td))
        test_01045300_shadow_only_defense_in_depth(Path(td))

        print(f"=== ALL {h.passed} UNICORN DIFFERENTIAL TESTS + 12 WAVE W.3 BUG A TESTS PASSED (0 mismatches / 0 ULP, {n} table PCs + 3 origs) ===")


if __name__ == "__main__":
    main()
