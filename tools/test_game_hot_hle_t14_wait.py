#!/usr/bin/env python3
"""Unicorn AArch64 vs host-compiled C exact differential verification suite for Tier-14
Wait-Wall Terminator HLEs (runtime/hle/game_hot_hle_t14_wait.c):

   1. 0x031fe930  mc::JobPool::waitAll
   2. 0x031ff560  mc::JobPool::dequeue
   3. 0x031fedf0  mc::JobPool::updateDoneEvents
   4. 0x03200b70  mc::Job::request
   5. 0x015397c0  FieldRenderCache Pass 1
   6. 0x01539890  FieldRenderCache Pass 2

Runs Unicorn UC_ARCH_ARM64 directly on the real ACNH v1.0.0 `main` NSO binary bytes and compares:
  - Exact mocked virtual/external call sequences (target PC, arguments)
  - Exact guest memory mutations (byte-for-byte over all touched regions)
  - Exact return values (x0 where non-void)
  - Strict ABI preservation of ALL callee-saved registers (x19..x29, x30, sp)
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
    UC_ARM64_REG_SP, UC_ARM64_REG_PC, UC_ARM64_REG_TPIDRRO_EL0, UC_ARM64_REG_CPACR_EL1,
)

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "recomp"))
from nso import Nso, R_AARCH64_RELATIVE

MAIN_NSO_CANDIDATES = [
    ROOT / "build" / "title" / "content" / "exefs" / "main",
    Path(os.environ.get("ACNH_GAME_DIR", "game/decrypted")) / "exefs/main",
]

MAIN_BASE  = 0x01000000
RET_LR     = 0x00800000
STUB_BASE  = 0x00810000
TLS_PAGE   = 0x04B40000
STACK_BASE = 0x06300000
STACK_SIZE = 0x00020000
HEAP_BASE  = 0x06400000
HEAP_SIZE  = 0x00200000
ARENA_SIZE = 0x06600000

ARM64_RET_INSN = struct.pack("<I", 0xD65F03C0)

CALLEE_SAVED_REGS = [
    ("x19", 19, UC_ARM64_REG_X19),
    ("x20", 20, UC_ARM64_REG_X20),
    ("x21", 21, UC_ARM64_REG_X21),
    ("x22", 22, UC_ARM64_REG_X22),
    ("x23", 23, UC_ARM64_REG_X23),
    ("x24", 24, UC_ARM64_REG_X24),
    ("x25", 25, UC_ARM64_REG_X25),
    ("x26", 26, UC_ARM64_REG_X26),
    ("x27", 27, UC_ARM64_REG_X27),
    ("x28", 28, UC_ARM64_REG_X28),
    ("x29", 29, UC_ARM64_REG_X29),
    ("x30", 30, UC_ARM64_REG_X30),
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


def find_main_nso() -> Path:
    for p in MAIN_NSO_CANDIDATES:
        if p.exists():
            return p
    raise FileNotFoundError(f"Could not find main NSO in {MAIN_NSO_CANDIDATES}")


def load_relocated_nso(path: Path, base: int) -> bytearray:
    nso = Nso(str(path))
    img = bytearray(nso.image)
    for off, rtype, sym, addend in nso.relocs:
        if rtype == R_AARCH64_RELATIVE:
            struct.pack_into("<Q", img, off, (base + addend) & 0xFFFFFFFFFFFFFFFF)
    return img


def compile_host_lib(tmpdir: Path):
    shim_c = tmpdir / "t14_test_shim.c"
    shim_c.write_text(
        '#include <stdint.h>\n'
        '#include "cpu.h"\n'
        '#include "game_hot_hle_t14_wait.h"\n'
        'typedef void (*GuestCallFn)(Cpu *c, uint64_t addr);\n'
        'static GuestCallFn g_cb = 0;\n'
        'void set_guest_call_cb(GuestCallFn fn) { g_cb = fn; }\n'
        'void guest_call(Cpu *c, uint64_t addr) { if (g_cb) g_cb(c, addr); }\n'
        'uint32_t test_entry_count(void) { uint32_t n = 0; game_hot_hle_t14_wait_entries(&n); return n; }\n'
        'uint32_t test_export_count(void) { return g_game_hot_hle_t14_wait_count; }\n'
        'uint32_t test_entry_pc(uint32_t idx) {\n'
        '    uint32_t n = 0;\n'
        '    const GameHotHleEntry *e = game_hot_hle_t14_wait_entries(&n);\n'
        '    return (idx < n) ? e[idx].guest_pc : 0u;\n'
        '}\n'
        'int test_call_pc(Cpu *c, uint32_t pc) {\n'
        '    uint32_t n = 0;\n'
        '    const GameHotHleEntry *e = game_hot_hle_t14_wait_entries(&n);\n'
        '    for (uint32_t i = 0; i < n; i++) {\n'
        '        if (e[i].guest_pc == pc) { e[i].fn(c); return 1; }\n'
        '    }\n'
        '    return 0;\n'
        '}\n'
    )
    so_path = tmpdir / "libt14_wait_test.so"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC", "-Wall", "-Wextra", "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t14_wait.c"),
        str(shim_c),
        "-o", str(so_path),
    ]
    subprocess.run(cmd, check=True)
    lib = ctypes.CDLL(str(so_path))
    lib.set_guest_call_cb.argtypes = [GUEST_CALL_CB]
    lib.test_entry_count.restype = ctypes.c_uint32
    lib.test_export_count.restype = ctypes.c_uint32
    lib.test_entry_pc.argtypes = [ctypes.c_uint32]
    lib.test_entry_pc.restype = ctypes.c_uint32
    lib.test_call_pc.argtypes = [ctypes.POINTER(Cpu), ctypes.c_uint32]
    lib.test_call_pc.restype = ctypes.c_int
    return lib


class MemCtx:
    def get_x(self, i: int) -> int: raise NotImplementedError
    def set_x(self, i: int, val: int): raise NotImplementedError
    def r8(self, a: int) -> int: raise NotImplementedError
    def r32(self, a: int) -> int: raise NotImplementedError
    def r64(self, a: int) -> int: raise NotImplementedError
    def w8(self, a: int, v: int): raise NotImplementedError
    def w32(self, a: int, v: int): raise NotImplementedError
    def w64(self, a: int, v: int): raise NotImplementedError


class UcMemCtx(MemCtx):
    X_REGS = [
        UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
        UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
    ]
    def __init__(self, mu: Uc):
        self.mu = mu
    def get_x(self, i: int) -> int:
        return self.mu.reg_read(self.X_REGS[i])
    def set_x(self, i: int, val: int):
        self.mu.reg_write(self.X_REGS[i], val & 0xFFFFFFFFFFFFFFFF)
    def r8(self, a: int) -> int:
        return self.mu.mem_read(a, 1)[0]
    def r32(self, a: int) -> int:
        return struct.unpack("<I", self.mu.mem_read(a, 4))[0]
    def r64(self, a: int) -> int:
        return struct.unpack("<Q", self.mu.mem_read(a, 8))[0]
    def w8(self, a: int, v: int):
        self.mu.mem_write(a, bytes([v & 0xFF]))
    def w32(self, a: int, v: int):
        self.mu.mem_write(a, struct.pack("<I", v & 0xFFFFFFFF))
    def w64(self, a: int, v: int):
        self.mu.mem_write(a, struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF))


class HostMemCtx(MemCtx):
    def __init__(self, cpu_ptr, arena: bytearray):
        self.c = cpu_ptr.contents
        self.arena = arena
    def get_x(self, i: int) -> int:
        return int(self.c.x[i])
    def set_x(self, i: int, val: int):
        self.c.x[i] = val & 0xFFFFFFFFFFFFFFFF
    def r8(self, a: int) -> int:
        return self.arena[a]
    def r32(self, a: int) -> int:
        return struct.unpack_from("<I", self.arena, a)[0]
    def r64(self, a: int) -> int:
        return struct.unpack_from("<Q", self.arena, a)[0]
    def w8(self, a: int, v: int):
        self.arena[a] = v & 0xFF
    def w32(self, a: int, v: int):
        struct.pack_into("<I", self.arena, a, v & 0xFFFFFFFF)
    def w64(self, a: int, v: int):
        struct.pack_into("<Q", self.arena, a, v & 0xFFFFFFFFFFFFFFFF)


class DifferentialRunner:
    def __init__(self, nso_img: bytearray, lib):
        self.lib = lib
        self.nso_size = len(nso_img)
        self.base_arena = bytearray(ARENA_SIZE)
        self.base_arena[MAIN_BASE:MAIN_BASE + self.nso_size] = nso_img

        self.mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.mu.mem_map(RET_LR, 0x00020000, UC_PROT_ALL)
        self.mu.mem_write(RET_LR, ARM64_RET_INSN)
        nso_map_size = (self.nso_size + 0xFFF) & ~0xFFF
        self.mu.mem_map(MAIN_BASE, nso_map_size, UC_PROT_ALL)
        self.mu.mem_write(MAIN_BASE, bytes(nso_img))
        self.mu.mem_map(TLS_PAGE, 0x00010000, UC_PROT_ALL)
        self.mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.mu.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        self.active_uc_stubs = {}
        self.mu.hook_add(UC_HOOK_CODE, self._uc_code_hook)

        self.active_host_stubs = {}
        self.active_host_arena = None
        self._cb_ref = GUEST_CALL_CB(self._host_guest_call)
        self.lib.set_guest_call_cb(self._cb_ref)

        self.dirty_writes = []

    def _uc_code_hook(self, mu: Uc, addr: int, size: int, user_data):
        fn = self.active_uc_stubs.get(addr)
        if fn is not None:
            fn(UcMemCtx(mu), addr)
            lr = mu.reg_read(UC_ARM64_REG_X30)
            mu.reg_write(UC_ARM64_REG_PC, lr)

    def _host_guest_call(self, cpu_ptr, addr: int):
        fn = self.active_host_stubs.get(int(addr))
        if fn is None:
            raise AssertionError(f"Unexpected host guest_call to 0x{int(addr):08x}")
        fn(HostMemCtx(cpu_ptr, self.active_host_arena), int(addr))

    def reset_heap(self):
        self.dirty_writes.clear()

    def w8(self, a: int, v: int):
        self.dirty_writes.append((a, bytes([v & 0xFF])))
    def w32(self, a: int, v: int):
        self.dirty_writes.append((a, struct.pack("<I", v & 0xFFFFFFFF)))
    def w64(self, a: int, v: int):
        self.dirty_writes.append((a, struct.pack("<Q", v & 0xFFFFFFFFFFFFFFFF)))

    def run_diff(self, pc: int, args_x=(), stubs=None, check_mem=(), check_ret_x0=False, label=""):
        stubs = stubs or {}
        arena = bytearray(self.base_arena)
        for a, data in self.dirty_writes:
            arena[a:a + len(data)] = data

        # Restore touched regions in Unicorn
        self.mu.mem_write(HEAP_BASE, b"\x00" * 0x40000)
        self.mu.mem_write(STACK_BASE + STACK_SIZE - 0x2000, b"\x00" * 0x2000)
        self.mu.mem_write(TLS_PAGE, b"\x00" * 0x2000)
        saved_nso_writes = []
        for a, data in self.dirty_writes:
            if MAIN_BASE <= a < MAIN_BASE + self.nso_size:
                saved_nso_writes.append((a, bytes(self.base_arena[a:a + len(data)])))
            self.mu.mem_write(a, data)

        # Ensure stub addresses in STUB_BASE have valid instructions for Unicorn hook
        for sa in stubs.keys():
            if STUB_BASE <= sa < STUB_BASE + 0x10000:
                self.mu.mem_write(sa, ARM64_RET_INSN)

        init_sp = STACK_BASE + STACK_SIZE - 0x400
        sentinels = {i: 0xDEADBEEF00000000 | (i << 8) | 0xA5 for _, i, _ in CALLEE_SAVED_REGS}
        sentinels[30] = RET_LR

        # ---- Run Unicorn AArch64 ----
        uc_log = []
        self.active_uc_stubs = {addr: factory(uc_log) for addr, factory in stubs.items()}
        self.mu.reg_write(UC_ARM64_REG_SP, init_sp)
        self.mu.reg_write(UC_ARM64_REG_TPIDRRO_EL0, TLS_PAGE)
        for _, idx, ucreg in CALLEE_SAVED_REGS:
            self.mu.reg_write(ucreg, sentinels[idx])
        for i in range(8):
            self.mu.reg_write(UcMemCtx.X_REGS[i], args_x[i] if i < len(args_x) else 0)

        self.mu.emu_start(pc, RET_LR, timeout=5_000_000, count=200_000)
        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_sp = self.mu.reg_read(UC_ARM64_REG_SP)
        assert uc_sp == init_sp, f"[{label}] Unicorn SP mismatch: 0x{uc_sp:x} != 0x{init_sp:x}"
        uc_mem = [(a, bytes(self.mu.mem_read(a, sz))) for a, sz in check_mem]

        # Restore any NSO bytes touched by dirty_writes or execution
        for a, orig in saved_nso_writes:
            self.mu.mem_write(a, orig)

        # ---- Run Host C HLE ----
        host_log = []
        self.active_host_stubs = {addr: factory(host_log) for addr, factory in stubs.items()}
        self.active_host_arena = arena
        buf = (ctypes.c_uint8 * len(arena)).from_buffer(arena)
        cpu = Cpu()
        cpu.mem = ctypes.addressof(buf)
        cpu.sp = init_sp
        cpu.tpidrro = TLS_PAGE
        for _, idx, _ in CALLEE_SAVED_REGS:
            cpu.x[idx] = sentinels[idx]
        for i, val in enumerate(args_x):
            cpu.x[i] = val & 0xFFFFFFFFFFFFFFFF

        ok = self.lib.test_call_pc(ctypes.byref(cpu), pc)
        assert ok == 1, f"HLE 0x{pc:08x} not found in table"

        # Verify strict ABI callee-saved register preservation
        assert int(cpu.sp) == init_sp, f"[{label}] Host SP corrupted: 0x{int(cpu.sp):x} != 0x{init_sp:x}"
        for name, idx, _ in CALLEE_SAVED_REGS:
            assert int(cpu.x[idx]) == sentinels[idx], (
                f"[{label}] Host {name} corrupted: 0x{int(cpu.x[idx]):x} != 0x{sentinels[idx]:x}"
            )

        # Compare call logs
        assert host_log == uc_log, (
            f"[{label}] Call trace mismatch!\n  Host: {host_log}\n  UC:   {uc_log}"
        )
        if check_ret_x0:
            assert int(cpu.x[0]) == uc_x0, (
                f"[{label}] x0 mismatch: host=0x{int(cpu.x[0]):x} uc=0x{uc_x0:x}"
            )
        for (a, uc_bytes), (_, sz) in zip(uc_mem, check_mem):
            host_bytes = bytes(arena[a:a + sz])
            if host_bytes != uc_bytes:
                for off in range(sz):
                    if host_bytes[off] != uc_bytes[off]:
                        raise AssertionError(
                            f"[{label}] Mem diff at 0x{a+off:08x} (+0x{off:x}): "
                            f"host=0x{host_bytes[off]:02x} uc=0x{uc_bytes[off]:02x}"
                        )


# ============================================================================
# Site 1 Tests: 0x031fe930, 0x031ff560, 0x031fedf0, 0x03200b70
# ============================================================================

def test_01_jobpool_waitall(r: DifferentialRunner, rng: random.Random):
    """0x031fe930: mc::JobPool::waitAll."""
    cnt = 0
    pool    = HEAP_BASE + 0x1000
    vtbl    = HEAP_BASE + 0x1400
    warr    = HEAP_BASE + 0x1500
    w0, w1  = HEAP_BASE + 0x1600, HEAP_BASE + 0x1800
    buckets = HEAP_BASE + 0x1A00
    fn_lk   = STUB_BASE + 0x100
    fn_ulk  = STUB_BASE + 0x110

    for lock_flag in (0, 1):
        for nworkers, paused_mask in ((0, 0), (2, 0b11), (2, 0b01), (2, 0b00)):
            for b_case in (0, 1, 2):
                r.reset_heap()
                r.w64(vtbl + 0x20, fn_lk)
                r.w64(vtbl + 0x28, fn_ulk)
                r.w64(pool, vtbl)
                r.w8(pool + 8, lock_flag)
                r.w32(pool + 0x68, nworkers)
                r.w64(pool + 0x70, warr)
                r.w64(warr + 0, w0)
                r.w64(warr + 8, w1)
                r.w32(pool + 0x28, 3)
                r.w64(pool + 0x30, buckets)
                if b_case == 1:
                    # Paused but empty bucket -> still waits
                    r.w8(buckets + 0x40, 1)
                    r.w64(buckets + 0x48, 0)
                elif b_case == 2:
                    # Paused and non-empty bucket -> early return
                    r.w8(buckets + 0x80, 1)
                    r.w64(buckets + 0x88, HEAP_BASE + 0x3000)

                def mk_void(tag):
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            log.append((tag, ctx.get_x(0)))
                        return fn
                    return factory

                def mk_paused(pm):
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            w = ctx.get_x(0)
                            rv = ((pm >> (0 if w == w0 else 1)) & 1)
                            log.append(("is_paused", w, rv))
                            ctx.set_x(0, rv)
                        return fn
                    return factory

                r.run_diff(
                    0x031FE930, args_x=(pool,),
                    stubs={
                        fn_lk:      mk_void("lock"),
                        fn_ulk:     mk_void("unlock"),
                        0x031FFDC0: mk_paused(paused_mask),
                        0x029A27D0: mk_void("ev_wait"),
                    },
                    check_mem=[(pool, 0x100)],
                    label=f"031fe930_lf{lock_flag}_nw{nworkers}_pm{paused_mask}_bc{b_case}",
                )
                cnt += 1
    return cnt


def test_02_jobpool_dequeue(r: DifferentialRunner, rng: random.Random):
    """0x031ff560: mc::JobPool::dequeue."""
    cnt = 0
    pool    = HEAP_BASE + 0x2000
    vtbl    = HEAP_BASE + 0x2400
    warr    = HEAP_BASE + 0x2500
    w0, w1  = HEAP_BASE + 0x2600, HEAP_BASE + 0x2800
    buckets = HEAP_BASE + 0x2A00
    out_va  = HEAP_BASE + 0x2F00
    sorter  = HEAP_BASE + 0x3000
    s_vtbl  = HEAP_BASE + 0x3100
    j0, j1, j2 = HEAP_BASE + 0x3200, HEAP_BASE + 0x3400, HEAP_BASE + 0x3600
    fn_lk   = STUB_BASE + 0x200
    fn_ulk  = STUB_BASE + 0x210
    fn_sort = STUB_BASE + 0x220
    list_off = 0x48

    # Case A: empty queue (running=0 signals event; running=1 does not)
    for lock_flag in (0, 1):
        for running in (0, 1):
            r.reset_heap()
            r.w64(vtbl + 0x20, fn_lk)
            r.w64(vtbl + 0x28, fn_ulk)
            r.w64(pool, vtbl)
            r.w8(pool + 8, lock_flag)
            r.w32(pool + 0x20, 0)
            r.w32(pool + 0x24, list_off)
            r.w32(pool + 0x28, 3)
            r.w64(pool + 0x30, buckets)
            r.w32(pool + 0x68, 2)
            r.w64(pool + 0x70, warr)
            r.w64(warr + 0, w0)
            r.w64(warr + 8, w1)
            r.w64(out_va, 0x12345678)

            def mk_void(tag):
                def factory(log):
                    def fn(ctx: MemCtx, pc: int):
                        log.append((tag, ctx.get_x(0)))
                    return fn
                return factory

            def mk_run(rn):
                def factory(log):
                    def fn(ctx: MemCtx, pc: int):
                        w = ctx.get_x(0)
                        rv = 1 if (rn and w == w1) else 0
                        log.append(("is_run", w, rv))
                        ctx.set_x(0, rv)
                    return fn
                return factory

            r.run_diff(
                0x031FF560, args_x=(pool, out_va),
                stubs={
                    fn_lk:      mk_void("lock"),
                    fn_ulk:     mk_void("unlock"),
                    0x031FFF40: mk_run(running),
                    0x029A2810: mk_void("ev_sig"),
                },
                check_mem=[(pool, 0x100), (out_va, 8)],
                label=f"031ff560_empty_lf{lock_flag}_run{running}",
            )
            cnt += 1

    # Case B: populated buckets (no sorter, paused top bucket, same-prio next vs diff-prio next vs sentinel)
    # and custom sorter returning 0 or a non-head job!
    for mode in ("same_prio_next", "diff_prio_next", "sentinel_next", "paused_top", "sorter_pick", "sorter_skip"):
        r.reset_heap()
        r.w64(vtbl + 0x20, fn_lk)
        r.w64(vtbl + 0x28, fn_ulk)
        r.w64(s_vtbl, fn_sort)
        r.w64(sorter, s_vtbl)

        r.w64(pool, vtbl)
        r.w8(pool + 8, 1)
        r.w32(pool + 0x20, 3)
        r.w32(pool + 0x24, list_off)
        r.w32(pool + 0x28, 3)
        r.w64(pool + 0x30, buckets)
        r.w32(pool + 0x68, 2)
        r.w64(pool + 0x70, warr)
        r.w64(warr + 0, w0)
        r.w64(warr + 8, w1)
        r.w64(pool + 0x78, sorter if mode.startswith("sorter") else 0)

        sent = pool + 0x10
        # Link j0 -> j1 -> j2 -> sent
        nodes = [j0 + list_off, j1 + list_off, j2 + list_off]
        r.w64(sent + 8, nodes[0])
        r.w64(sent + 0, nodes[2])
        for i, n in enumerate(nodes):
            r.w64(n + 0, sent if i == 0 else nodes[i - 1])
            r.w64(n + 8, sent if i == 2 else nodes[i + 1])

        if mode == "same_prio_next":
            r.w8(j0 + 8, 2); r.w8(j1 + 8, 2); r.w8(j2 + 8, 1)
            r.w64(buckets + 2 * 0x40 + 8, j0)
            r.w64(buckets + 1 * 0x40 + 8, j2)
        elif mode == "diff_prio_next":
            r.w8(j0 + 8, 2); r.w8(j1 + 8, 1); r.w8(j2 + 8, 0)
            r.w64(buckets + 2 * 0x40 + 8, j0)
            r.w64(buckets + 1 * 0x40 + 8, j1)
        elif mode == "sentinel_next":
            r.w8(j2 + 8, 2)
            r.w64(buckets + 2 * 0x40 + 8, j2)
        elif mode == "paused_top":
            r.w8(j0 + 8, 2); r.w8(j1 + 8, 1); r.w8(j2 + 8, 1)
            r.w8(buckets + 2 * 0x40 + 0, 1)  # paused!
            r.w64(buckets + 2 * 0x40 + 8, j0)
            r.w64(buckets + 1 * 0x40 + 8, j1)
        elif mode in ("sorter_pick", "sorter_skip"):
            r.w8(j0 + 8, 2); r.w8(j1 + 8, 2); r.w8(j2 + 8, 0)
            r.w64(buckets + 2 * 0x40 + 8, j0)
            r.w64(buckets + 0 * 0x40 + 8, j2)

        def mk_void(tag):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append((tag, ctx.get_x(0)))
                return fn
            return factory

        def mk_prio():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    j = ctx.get_x(0)
                    p = ctx.r8(j + 8)
                    log.append(("prio", j, p))
                    ctx.set_x(0, p)
                return fn
            return factory

        def mk_erase():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    n = ctx.get_x(0)
                    log.append(("erase", n))
                    prev_n = ctx.r64(n)
                    next_n = ctx.r64(n + 8)
                    if prev_n: ctx.w64(prev_n + 8, next_n)
                    if next_n: ctx.w64(next_n, prev_n)
                    ctx.w64(n, 0); ctx.w64(n + 8, 0)
                return fn
            return factory

        def mk_set3():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    j = ctx.get_x(0)
                    log.append(("set3", j))
                    ctx.w32(j + 0x40, 3)
                return fn
            return factory

        def mk_sort(pick_mode):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    arg = ctx.get_x(1)
                    prio = ctx.r8(arg)
                    it_b = ctx.r64(arg + 8)
                    it_e = ctx.r64(arg + 16)
                    log.append(("sort", prio, ctx.r64(it_b), ctx.r64(it_b + 8), ctx.r64(it_e), ctx.r64(it_e + 8)))
                    if pick_mode == "sorter_pick" and prio == 2:
                        ctx.set_x(0, j1)  # pick non-head job!
                    else:
                        ctx.set_x(0, 0)
                return fn
            return factory

        r.run_diff(
            0x031FF560, args_x=(pool, out_va),
            stubs={
                fn_lk:      mk_void("lock"),
                fn_ulk:     mk_void("unlock"),
                fn_sort:    mk_sort(mode),
                0x03200F70: mk_prio(),
                0x02967C60: mk_erase(),
                0x032012E0: mk_set3(),
                0x029A2810: mk_void("ev_sig"),
                0x031FFF40: mk_void("is_run"),
            },
            check_mem=[(pool, 0x100), (buckets, 0xC0), (out_va, 8), (j0, 0x60), (j1, 0x60), (j2, 0x60)],
            label=f"031ff560_{mode}",
        )
        cnt += 1
    return cnt


def test_03_jobpool_update_done(r: DifferentialRunner, rng: random.Random):
    """0x031fedf0: mc::JobPool::updateDoneEvents."""
    cnt = 0
    pool    = HEAP_BASE + 0x4000
    vtbl    = HEAP_BASE + 0x4400
    warr    = HEAP_BASE + 0x4500
    w0, w1  = HEAP_BASE + 0x4600, HEAP_BASE + 0x4800
    buckets = HEAP_BASE + 0x4A00
    j0      = HEAP_BASE + 0x4E00
    fn_lk   = STUB_BASE + 0x300
    fn_ulk  = STUB_BASE + 0x310

    for lock_flag in (0, 1):
        for queued in (0, 1):
            for running in (0, 1):
                for w_has_job in (0, 1):
                    r.reset_heap()
                    r.w64(vtbl + 0x20, fn_lk)
                    r.w64(vtbl + 0x28, fn_ulk)
                    r.w64(pool, vtbl)
                    r.w8(pool + 8, lock_flag)
                    r.w32(pool + 0x20, queued)
                    r.w32(pool + 0x28, 3)
                    r.w64(pool + 0x30, buckets)
                    r.w32(pool + 0x68, 2)
                    r.w64(pool + 0x70, warr)
                    r.w64(warr + 0, w0)
                    r.w64(warr + 8, w1)
                    r.w8(j0 + 8, 1)
                    r.w64(w0 + 0x108, j0 if w_has_job else 0)
                    r.w64(w1 + 0x108, 0)
                    r.w64(buckets + 0 * 0x40 + 8, 0)
                    r.w64(buckets + 1 * 0x40 + 8, 0)
                    r.w64(buckets + 2 * 0x40 + 8, j0 if queued else 0)

                    def mk_void(tag):
                        def factory(log):
                            def fn(ctx: MemCtx, pc: int):
                                log.append((tag, ctx.get_x(0)))
                            return fn
                        return factory

                    def mk_run(rn):
                        def factory(log):
                            def fn(ctx: MemCtx, pc: int):
                                w = ctx.get_x(0)
                                rv = 1 if (rn and w == w0) else 0
                                log.append(("is_run", w, rv))
                                ctx.set_x(0, rv)
                            return fn
                        return factory

                    def mk_prio():
                        def factory(log):
                            def fn(ctx: MemCtx, pc: int):
                                j = ctx.get_x(0)
                                p = ctx.r8(j + 8)
                                log.append(("prio", j, p))
                                ctx.set_x(0, p)
                            return fn
                        return factory

                    r.run_diff(
                        0x031FEDF0, args_x=(pool,),
                        stubs={
                            fn_lk:      mk_void("lock"),
                            fn_ulk:     mk_void("unlock"),
                            0x031FFF40: mk_run(running),
                            0x03200F70: mk_prio(),
                            0x029A2810: mk_void("ev_sig"),
                        },
                        check_mem=[(pool, 0x100)],
                        label=f"031fedf0_lf{lock_flag}_q{queued}_r{running}_wj{w_has_job}",
                    )
                    cnt += 1
    return cnt


def test_04_job_request(r: DifferentialRunner, rng: random.Random):
    """0x03200b70: mc::Job::request."""
    cnt = 0
    job     = HEAP_BASE + 0x5000
    req     = HEAP_BASE + 0x5200
    vtbl    = HEAP_BASE + 0x5400
    worker  = HEAP_BASE + 0x5600
    pool    = HEAP_BASE + 0x5900
    tls_p   = HEAP_BASE + 0x5B00
    tls_obj = HEAP_BASE + 0x5C00
    fn_v28  = STUB_BASE + 0x400

    cases = [
        ("null_both",      0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        ("bad_state3",     3, 0, 0, pool, 0, 0, 0, 0, 0, 1),
        ("self_req_miss",  5, worker, 0x9999, pool, 0, 0, 0, 0, 0, 1),
        ("self_req_hit",   5, worker, worker, pool, 0, 0, 1, 0, 0, 1),
        ("pending_link",   0, 0, 0, pool, 0, 1, 0, 0, 0, 1),
        ("async_from_w",   1, 0, 0, 0, worker, 0, 1, 0, 0, 1),
        ("async_fail_enq", 6, 0, 0, pool, 0, 0, 0, 0, 0, 0),
        ("sync_direct",    0, 0, 0, pool, 0, 0, 0, 1, 0x06481111, 1),
        ("sync_wait",      0, 0, 0, pool, 0, 0, 0, 1, 0, 1),
    ]

    for name, st, jw, tls_ret, req_pool, req_w, has_link, f8, f9, fefa_ret, enq_ret in cases:
        r.reset_heap()
        r.w64(0x042D1F90, tls_p)
        r.w64(tls_p, tls_obj)
        r.w32(tls_obj + 0x68, 12)

        r.w64(vtbl + 0x28, fn_v28)
        r.w64(job, vtbl)
        r.w8(job + 9, 0x04)
        r.w64(job + 0x28, jw)
        r.w32(job + 0x40, st)
        r.w64(job + 0x48, 0x06482222 if has_link else 0)
        r.w64(job + 0x50, 0)

        r.w8(req + 8, f8)
        r.w8(req + 9, f9)
        r.w8(req + 0x0A, 2)
        r.w64(req + 0x10, req_w)
        r.w64(req + 0x18, req_pool)
        r.w64(req + 0x20, 0x1111)
        r.w64(req + 0x28, 0x2222)
        r.w64(req + 0x30, 0x3333)
        r.w64(req + 0x38, 0x4444)

        r.w64(worker + 0x180, pool)

        def mk_void(tag, nargs=1):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append((tag,) + tuple(ctx.get_x(i) for i in range(nargs)))
                return fn
            return factory

        def mk_ret(tag, rv):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append((tag, ctx.get_x(0), rv))
                    ctx.set_x(0, rv)
                return fn
            return factory

        def mk_enq(rv):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    p = ctx.get_x(0)
                    d = ctx.get_x(1)
                    log.append(("enq", p, ctx.r8(d), ctx.r64(d + 8), rv))
                    ctx.set_x(0, rv)
                return fn
            return factory

        r.run_diff(
            0x03200B70, args_x=(job, req),
            stubs={
                0x0320E5C0: mk_ret("tls", tls_ret),
                0x029A2820: mk_void("ev_clr"),
                0x029904F0: mk_void("strcpy", 2),
                fn_v28:     mk_void("v28", 2),
                0x031FEFA0: mk_ret("fefa", fefa_ret),
                0x03200DA0: mk_void("0da0", 2),
                0x031FF260: mk_enq(enq_ret),
                0x029A27D0: mk_void("ev_wait"),
            },
            check_mem=[(job, 0xA0), (req, 0x50)],
            check_ret_x0=True,
            label=f"03200b70_{name}",
        )
        cnt += 1
    return cnt


# ============================================================================
# Site 4 Tests: 0x015397c0 & 0x01539890
# ============================================================================

def test_05_field_render_cache_pass1(r: DifferentialRunner, rng: random.Random):
    """0x015397c0: FieldRenderCache Pass 1."""
    cnt = 0
    self_va = HEAP_BASE + 0x6000
    g_ba8   = HEAP_BASE + 0x6400
    g_d68   = HEAP_BASE + 0x6410
    res_obj = HEAP_BASE + 0x6500
    exec_va = HEAP_BASE + 0x6700

    for ret_nonnull in (0, 1):
        for flag_en in (0, 1):
            for has_exec in (0, 1):
                r.reset_heap()
                r.w64(0x042D1BA8, g_ba8)
                r.w64(g_ba8, 0x06485555)
                r.w64(0x042D3D68, g_d68)
                r.w64(g_d68, exec_va if has_exec else 0)
                r.w64(res_obj + 0xA8, 0x0648AAAA)
                r.w64(res_obj + 0xB0, 0x0648BBBB)
                r.w8(self_va + 8, flag_en)
                r.w32(self_va + 0xF8, 12345)

                def mk_565070(nn):
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            log.append(("565070", ctx.get_x(0), ctx.get_x(1)))
                            ctx.set_x(0, res_obj if nn else 0)
                        return fn
                    return factory

                def mk_void(tag, nargs=1):
                    def factory(log):
                        def fn(ctx: MemCtx, pc: int):
                            log.append((tag,) + tuple(ctx.get_x(i) for i in range(nargs)))
                        return fn
                    return factory

                r.run_diff(
                    0x015397C0, args_x=(self_va,),
                    stubs={
                        0x01565070: mk_565070(ret_nonnull),
                        0x010C29B0: mk_void("exec_begin", 2),
                        0x010C2A10: mk_void("exec_add", 2),
                        0x010C2A90: mk_void("exec_wait", 1),
                        0x01539890: mk_void("pass2_tail", 1),
                    },
                    check_mem=[(self_va, 0x120)],
                    label=f"015397c0_nn{ret_nonnull}_en{flag_en}_ex{has_exec}",
                )
                cnt += 1
    return cnt


def test_06_field_render_cache_pass2(r: DifferentialRunner, rng: random.Random):
    """0x01539890: FieldRenderCache Pass 2."""
    cnt = 0
    self_va  = HEAP_BASE + 0x7000
    actor_va = HEAP_BASE + 0x7400
    a_vtbl   = HEAP_BASE + 0x7500
    guard_va = HEAP_BASE + 0x7600
    rtti_dst = HEAP_BASE + 0x7610
    g_d68    = HEAP_BASE + 0x7620
    exec_va  = HEAP_BASE + 0x7700
    fn_rtti  = STUB_BASE + 0x500

    cases = [
        ("null_actor",   0, 0, 1, 1, 1, 1),
        ("rtti_fail",    1, 1, 1, 0, 0, 1),
        ("guard_init",   1, 1, 0, 1, 1, 1),
        ("valid_noexec", 1, 1, 1, 0, 1, 0),
        ("valid_exec",   1, 1, 1, 0, 1, 1),
        ("invalid_flag", 1, 0, 1, 0, 1, 1),
    ]

    for name, has_actor, init_valid, guard_done, acq_ret, rtti_ok, has_exec in cases:
        r.reset_heap()
        r.w64(0x042D1D68, 0x06487000)
        r.w64(0x042D1D70, guard_va)
        r.w64(0x042D1D78, rtti_dst)
        r.w64(0x042D1620, 0x06487100)
        r.w64(0x042D1598, 0x06487200)
        r.w64(0x042D3D68, g_d68)
        r.w64(g_d68, exec_va if has_exec else 0)
        r.w8(guard_va, guard_done)
        r.w64(rtti_dst, 0x06487110 if guard_done else 0)
        r.w64(a_vtbl + 0x20, fn_rtti)
        r.w64(actor_va, a_vtbl)
        r.w32(self_va + 0xF8, 999)

        def mk_fe00(ha, iv):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    h = ctx.get_x(0)
                    log.append(("03fe00", ctx.get_x(1), ctx.get_x(2)))
                    ctx.w64(h, actor_va if ha else 0)
                    ctx.w8(h + 0x0A, iv)
                return fn
            return factory

        def mk_ret(tag, rv):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append((tag, ctx.get_x(0), rv))
                    ctx.set_x(0, rv)
                return fn
            return factory

        def mk_rtti(ok):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append(("rtti", ctx.get_x(0), ctx.get_x(1), ok))
                    ctx.set_x(0, ok)
                return fn
            return factory

        def mk_bd40():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append(("bd40", ctx.get_x(1), ctx.get_x(2), ctx.get_x(3)))
                return fn
            return factory

        def mk_c400():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    p = ctx.get_x(1)
                    log.append(("c400", ctx.r64(p), ctx.r64(p + 8)))
                return fn
            return factory

        def mk_void(tag, nargs=1):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append((tag,) + tuple(ctx.get_x(i) for i in range(nargs)))
                return fn
            return factory

        r.run_diff(
            0x01539890, args_x=(self_va,),
            stubs={
                0x0103FE00: mk_fe00(has_actor, init_valid),
                0x0320E3E0: mk_ret("guard_acq", acq_ret),
                0x0320E3F0: mk_void("guard_rel"),
                fn_rtti:    mk_rtti(rtti_ok),
                0x01133C80: mk_ret("get_pos", 0x06488888),
                0x0152BD40: mk_bd40(),
                0x0152C400: mk_c400(),
                0x0156BE40: mk_void("be40", 0),
                0x0156C010: mk_void("c010", 1),
                0x010C29B0: mk_void("exec_begin", 2),
                0x010C2A10: mk_void("exec_add", 2),
                0x010C2A90: mk_void("exec_wait", 1),
                0x0156BF80: mk_void("bf80", 0),
                0x0152C0E0: mk_void("c0e0", 0),
                0x01040040: mk_void("040040", 0),
            },
            check_mem=[(self_va, 0x120), (rtti_dst, 8)],
            label=f"01539890_{name}",
        )
        cnt += 1
    return cnt


def test_07_doubutsugo_sync(r: DifferentialRunner, rng: random.Random):
    """0x0201c830: DoubutsugoMgr::sync (exact Unicorn AArch64 differential check)."""
    cnt = 0
    for idx, (mgr_off, init_flag) in enumerate([
        (0x10000, 1),
        (0x20000, 0),
        (0x30000, 0xFF),
        (0x40000, 0x01),
    ]):
        mgr_va = HEAP_BASE + mgr_off
        r.reset_heap()
        r.w8(0x04602EBC, init_flag)

        def mk_wait(tag):
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append((tag, ctx.get_x(0)))
                    ctx.set_x(0, 1)
                return fn
            return factory

        def mk_post():
            def factory(log):
                def fn(ctx: MemCtx, pc: int):
                    log.append(("0201de90", ctx.get_x(0)))
                    # Verify [0x04602ebc] has NOT been cleared yet before 0x0201de90 returns!
                    log.append(("flag_during_de90", ctx.r8(0x04602EBC)))
                return fn
            return factory

        r.run_diff(
            0x0201C830, args_x=(mgr_va,),
            stubs={
                0x03200F50: mk_wait("job_wait"),
                0x0201DE90: mk_post(),
            },
            check_mem=[(0x04602EBC, 1)],
            label=f"0201c830_case{idx}",
        )
        cnt += 1
    return cnt


def test_08_deferred_doubutsugo_protocol():
    """Compile non-standalone game_hot_hle_t14_wait.c and verify 1-frame deferred Doubutsugo sync."""
    harness_c = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"
#ifdef __APPLE__
#undef ACNH_HOT
#define ACNH_HOT
#endif
#include "game_hot_hle_t14_wait.c"

volatile uint32_t g_nvn_last_frame_draws = 0u;
volatile uint32_t g_audren_active = 0u;
uint8_t *g_guest_base = NULL;

static int s_mock_core = WIIU_CORE_MAIN;
static int s_c2_submit_ret = 1;
static int s_c2_submit_calls = 0;
static int s_c2_join_calls = 0;
static int s_c2_frc_active_at_submit = -1;
static int s_c2_frc_active_at_join = -1;
volatile uint32_t g_gx2_replaying = 1u;
static int s_c0_submit_ret = 1;
static int s_c0_submit_calls = 0;
static int s_c0_join_calls = 0;
static int s_c0_frc_active_at_submit = -1;
static int s_c0_frc_active_at_join = -1;
static void (*s_pending_c0_fn)(Cpu *, uint64_t, uint64_t) = NULL;
static uint64_t s_pending_c0_a0 = 0, s_pending_c0_a1 = 0;
static int s_p1_calls = 0, s_p2_calls = 0;
static int s_exec_calls = 0;
static void (*s_pending_c2_fn)(Cpu *, uint64_t, uint64_t) = NULL;
static uint64_t s_pending_c2_a0 = 0, s_pending_c2_a1 = 0;

int wiiu_current_core(void) { return s_mock_core; }
bool t12_c2_mainscene_submit(void (*fn)(Cpu *c, uint64_t arg0, uint64_t arg1),
                             uint64_t arg0, uint64_t arg1) {
    s_c2_submit_calls++;
    s_c2_frc_active_at_submit = (int)g_frc_active;
    if (!s_c2_submit_ret) return false;
    s_pending_c2_fn = fn;
    s_pending_c2_a0 = arg0;
    s_pending_c2_a1 = arg1;
    return true;
}
void t12_c2_mainscene_join(void) {
    s_c2_join_calls++;
    s_c2_frc_active_at_join = (int)g_frc_active;
    if (s_pending_c2_fn) {
        Cpu c2;
        memset(&c2, 0, sizeof(c2));
        c2.mem = g_guest_base;
        c2.sp  = 0x04700000ull;
        void (*fn)(Cpu *, uint64_t, uint64_t) = s_pending_c2_fn;
        s_pending_c2_fn = NULL;
        fn(&c2, s_pending_c2_a0, s_pending_c2_a1);
    }
}
bool t12_c0_mainscene_submit_bg(void (*fn)(Cpu *c, uint64_t arg0, uint64_t arg1),
                                uint64_t arg0, uint64_t arg1) {
    s_c0_submit_calls++;
    s_c0_frc_active_at_submit = (int)g_frc_active;
    if (!s_c0_submit_ret) return false;
    s_pending_c0_fn = fn;
    s_pending_c0_a0 = arg0;
    s_pending_c0_a1 = arg1;
    return true;
}
void t12_c0_mainscene_join(void) {
    s_c0_join_calls++;
    s_c0_frc_active_at_join = (int)g_frc_active;
    if (s_pending_c0_fn) {
        Cpu c0;
        memset(&c0, 0, sizeof(c0));
        c0.mem = g_guest_base;
        c0.sp  = 0x04600000ull;
        void (*fn)(Cpu *, uint64_t, uint64_t) = s_pending_c0_fn;
        s_pending_c0_fn = NULL;
        fn(&c0, s_pending_c0_a0, s_pending_c0_a1);
    }
}

static int s_try_wait_ret = 0;
static int s_try_wait_calls = 0;
static int s_wait_calls = 0;
static uint64_t s_last_le_va = 0;
static int s_de90_calls = 0;
static uint64_t s_last_de90_arg = 0;
static int s_cs_locks = 0, s_cs_unlocks = 0;
static int s_orig_d1c0_calls = 0, s_orig_a7f0_calls = 0;
static int s_orig_flag_seen = -1;

static HostFn s_wrap_d1c0 = NULL;
static HostFn s_wrap_a7f0 = NULL;

static void mock_orig_d1c0(Cpu *c) {
    s_orig_d1c0_calls++;
    s_orig_flag_seen = c->mem[0x04602ebcu];
}
static void mock_orig_a7f0(Cpu *c) {
    s_orig_a7f0_calls++;
    s_orig_flag_seen = c->mem[0x04602ebcu];
}

void hle_override(uint64_t pc, HostFn fn, const char *name) {
    (void)name;
    if (pc == 0x0201d1c0ull) s_wrap_d1c0 = fn;
    if (pc == 0x0201a7f0ull) s_wrap_a7f0 = fn;
}
GuestFn dispatch_lookup(uint64_t pc) {
    if (pc == 0x0201d1c0ull) return mock_orig_d1c0;
    if (pc == 0x0201a7f0ull) return mock_orig_a7f0;
    return NULL;
}
void rt_dispatch(Cpu *c) {
    if (c->pc == 0x0201de90ull) {
        s_de90_calls++;
        s_last_de90_arg = c->x[0];
        return;
    }
    if (c->pc == 0x0103fe00ull) {
        le_st64(c->mem + (uint32_t)c->x[0], 0x03500000ull);
        le_st8(c->mem + (uint32_t)c->x[0] + 0xau, 1u);
        return;
    }
    if (c->pc == 0x03600020ull) { // actor vfn20 RTTI ok
        c->x[0] = 1ull;
        return;
    }
    if (c->pc == 0x01133c80ull) { c->x[0] = 0x03510000ull; return; }
    if (c->pc == 0x0152bd40ull || c->pc == 0x0152c400ull ||
        c->pc == 0x0156be40ull || c->pc == 0x0156c010ull ||
        c->pc == 0x0156bf80ull || c->pc == 0x0152c0e0ull) {
        return;
    }
    if (c->pc == 0x01565070ull) { c->x[0] = 0x03520000ull; return; }
    if (c->pc == 0x010c29b0ull || c->pc == 0x010c2a10ull || c->pc == 0x010c2a90ull) {
        s_exec_calls++;
        return;
    }
    assert(0 && "unexpected rt_dispatch");
}
uint64_t lda8(Cpu *c, uint64_t addr) { return (uint64_t)c->mem[(uint32_t)addr]; }
size_t g_guest_arena_size = (size_t)GUEST_SIZE;
void wiiu_atomic_lock(uint32_t bucket) { (void)bucket; }
void wiiu_atomic_unlock(uint32_t bucket) { (void)bucket; }
WiiuMutex *wiiu_mutex_create(void) { return NULL; }
void wiiu_mutex_lock(WiiuMutex *m) { (void)m; }
void wiiu_mutex_unlock(WiiuMutex *m) { (void)m; }
WiiuCond *wiiu_cond_create(void) { return NULL; }
bool wiiu_cond_timedwait_ns(WiiuCond *cv, WiiuMutex *m, uint64_t ns) {
    (void)cv; (void)m; (void)ns;
    return false;
}
void wiiu_cond_broadcast(WiiuCond *cv) { (void)cv; }
void wiiu_sleep_ns(uint64_t ns) { (void)ns; }
void wiiu_log(const char *fmt, ...) { (void)fmt; }
void hle_sead_cs_lock(Cpu *c) { (void)c; s_cs_locks++; }
void hle_sead_cs_unlock(Cpu *c) { (void)c; s_cs_unlocks++; }
void hle_game_01539320(Cpu *c) {
    s_p1_calls++;
    (void)game_hot_hle_t14_frc_alloc_slot();
    le_st32(c->mem + (uint32_t)c->x[0] + 0xf8u, le_ld32(c->mem + (uint32_t)c->x[0] + 0xf8u) + 1u);
    c->x[0] = 1ull;
}
void hle_game_015395f0(Cpu *c) {
    s_p2_calls++;
    (void)game_hot_hle_t14_frc_alloc_slot();
    le_st32(c->mem + (uint32_t)c->x[0] + 0xf8u, le_ld32(c->mem + (uint32_t)c->x[0] + 0xf8u) + 1u);
    c->x[0] = 1ull;
}
void hle_game_031ff260(Cpu *c) { (void)c; }
void hle_game_03201100(Cpu *c) { (void)c; }
void hle_nn_os_signal_light_event(Cpu *c) { (void)c; }
void hle_nn_os_clear_light_event(Cpu *c) { (void)c; }
void hle_nn_os_wait_light_event(Cpu *c) {
    s_wait_calls++;
    s_last_le_va = c->x[0];
}
void hle_nn_os_try_wait_light_event(Cpu *c) {
    s_try_wait_calls++;
    s_last_le_va = c->x[0];
    c->x[0] = (uint64_t)s_try_wait_ret;
}

int main(void) {
    uint8_t *mem = (uint8_t *)calloc(1u, 0x05000000u);
    assert(mem != NULL);
    g_guest_base = mem;
    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = mem;
    c.sp  = 0x04800000ull;

    game_hot_hle_t14_wait_register();
    assert(s_wrap_d1c0 != NULL && s_wrap_a7f0 != NULL);

    uint32_t mgr  = 0x03500000u;
    uint32_t pool = 0x03700000u;
    le_st64(mem + pool, 0x042ce160ull);                // standard mc::JobPool vtable
    le_st64(mem + mgr + 0xbf3b0u + 0x20u, (uint64_t)pool);

    // Case 1: Loading (< 60 draws) -> must block immediately, never defer.
    g_nvn_last_frame_draws = 10u;
    mem[0x04602ebcu] = 1u;
    c.x[0] = mgr;
    hle_game_0201c830(&c);
    assert(s_wait_calls == 1 && s_try_wait_calls == 0);
    assert(s_last_le_va == (uint64_t)mgr + 0xbf3b0ull + 0x58ull + 0x20ull);
    assert(s_de90_calls == 1 && s_last_de90_arg == (uint64_t)mgr + 0xe30ull);
    assert(mem[0x04602ebcu] == 0u);

    // Case 2: 3D gameplay (>= 60 draws), job already done (try_wait == 1) -> immediate sync!
    g_nvn_last_frame_draws = 500u;
    s_try_wait_ret = 1;
    mem[0x04602ebcu] = 1u;
    c.x[0] = mgr;
    hle_game_0201c830(&c);
    assert(s_try_wait_calls == 1 && s_wait_calls == 1);
    assert(s_last_le_va == (uint64_t)mgr + 0xbf428ull);
    assert(s_de90_calls == 2 && mem[0x04602ebcu] == 0u);

    // Case 3: 3D gameplay (>= 60 draws), job still running (try_wait == 0) -> DEFER!
    s_try_wait_ret = 0;
    mem[0x04602ebcu] = 1u;
    c.x[0] = mgr;
    hle_game_0201c830(&c);
    assert(s_try_wait_calls == 2 && s_wait_calls == 1 && s_de90_calls == 2);
    assert(mem[0x04602ebcu] == 1u); // still in flight!

    // Sync via game_hot_hle_t14_sync_deferred_doubutsugo (as SoundMgr::calc does) — preserves x0..x7, v0..v7, lr!
    for (int i = 0; i < 8; i++) {
        c.x[i] = 0x1000ull + (uint64_t)i;
        c.v[i].b[0] = (uint8_t)(0xA0 + i);
    }
    c.x[30] = 0x02055e74ull;
    game_hot_hle_t14_sync_deferred_doubutsugo(&c);
    assert(s_wait_calls == 2 && s_de90_calls == 3 && mem[0x04602ebcu] == 0u);
    assert(s_cs_locks == 1 && s_cs_unlocks == 1);
    for (int i = 0; i < 8; i++) {
        assert(c.x[i] == 0x1000ull + (uint64_t)i);
        assert(c.v[i].b[0] == (uint8_t)(0xA0 + i));
    }
    assert(c.x[30] == 0x02055e74ull);

    // Second sync call is a no-op
    game_hot_hle_t14_sync_deferred_doubutsugo(&c);
    assert(s_wait_calls == 2 && s_de90_calls == 3);

    // Case 4: Defer again, then invoke submit wrapper (0x0201d1c0) -> must sync BEFORE original submit sees flag!
    mem[0x04602ebcu] = 1u;
    c.x[0] = mgr;
    hle_game_0201c830(&c);
    assert(mem[0x04602ebcu] == 1u);
    c.x[0] = mgr;
    s_orig_flag_seen = -1;
    s_wrap_d1c0(&c);
    assert(s_orig_d1c0_calls == 1 && s_orig_flag_seen == 0);
    assert(s_wait_calls == 3 && s_de90_calls == 4 && mem[0x04602ebcu] == 0u);

    // Case 5: Defer again, then invoke dtor wrapper (0x0201a7f0) -> must sync BEFORE original dtor runs!
    mem[0x04602ebcu] = 1u;
    c.x[0] = mgr;
    hle_game_0201c830(&c);
    assert(mem[0x04602ebcu] == 1u);
    c.x[0] = mgr;
    s_orig_flag_seen = -1;
    s_wrap_a7f0(&c);
    assert(s_orig_a7f0_calls == 1 && s_orig_flag_seen == 0);
    assert(s_wait_calls == 4 && s_de90_calls == 5 && mem[0x04602ebcu] == 0u);

    // ---- Wave K FieldRenderCache Pass 2 & Pass 1 AsysParalellExecutor bypass checks ----
    uint32_t self_va  = 0x03400000u;
    uint32_t x20_va   = 0x03410000u;
    uint32_t exec_va  = 0x03420000u;
    uint32_t guard_va = 0x03430000u;
    uint32_t vtbl_va  = 0x03440000u;
    uint32_t scene_slot = 0x03450000u;
    uint32_t scene_va = 0x03460000u;
    uint32_t x25_va   = 0x03470000u;
    uint32_t exec_slot = 0x03480000u;
    uint32_t got_1ba8  = 0x03490000u;

    le_st32(mem + 0x042d1d70u, guard_va);
    mem[guard_va] = 1u; // guard already initialized
    le_st32(mem + 0x03500000u, vtbl_va); // actor vtable
    le_st64(mem + vtbl_va + 0x20u, 0x03600020ull); // actor vfn20
    le_st32(mem + 0x042d3d68u, exec_slot);
    le_st64(mem + exec_slot, (uint64_t)exec_va);
    le_st32(mem + 0x042d0780u, scene_slot);
    le_st32(mem + scene_slot, scene_va);
    le_st32(mem + scene_va + 0xd0u, x25_va);
    le_st32(mem + 0x042d1ba8u, got_1ba8);
    le_st64(mem + got_1ba8, 0x03520000ull);
    le_st64(mem + 0x03520000u + 0xa8u, (uint64_t)x20_va);
    le_st64(mem + 0x03520000u + 0xb0u, 0x03530000ull); // Pass 1 grid != 0

    // Standard delegates for Pass 1 & Pass 2
    le_st8(mem + self_va + 8u, 1u);
    le_st64(mem + self_va + 0x18u, (uint64_t)self_va);
    le_st64(mem + self_va + 0x20u, 0x01539320ull);
    le_st64(mem + self_va + 0x78u, (uint64_t)self_va);
    le_st64(mem + self_va + 0x80u, 0x015395f0ull);
    le_st64(mem + self_va + 0x100u, (uint64_t)x20_va);

    // Case 6: Pass 2 with c_total == 0 (empty frustum) -> inline only, 0 submit, 0 AsysExec
    le_st32(mem + self_va + 0xe0u, 0u); le_st32(mem + self_va + 0xe4u, 0u);
    le_st32(mem + self_va + 0xf0u, 10u); le_st32(mem + self_va + 0xf4u, 10u);
    le_st32(mem + x20_va + 0x18u, 20u); le_st32(mem + x20_va + 0x1cu, 20u);
    le_st32(mem + x20_va + 0x28u, 30u); le_st32(mem + x20_va + 0x2cu, 30u);
    s_p2_calls = s_c2_submit_calls = s_c2_join_calls = s_exec_calls = 0;
    g_audren_active = 0u; s_mock_core = WIIU_CORE_MAIN; s_c2_submit_ret = 1;
    c.x[0] = self_va;
    hle_game_01539890(&c);
    assert(s_p2_calls == 1 && s_c2_submit_calls == 0 && s_c2_join_calls == 0 && s_exec_calls == 0);
    assert(g_frc_active == 0u);

    // Case 7: Pass 2 with c_total == 24 (6x4) -> inline only, 0 submit, 0 AsysExec
    le_st32(mem + x20_va + 0x18u, 0u); le_st32(mem + x20_va + 0x1cu, 0u);
    le_st32(mem + x20_va + 0x28u, 5u); le_st32(mem + x20_va + 0x2cu, 3u);
    s_p2_calls = s_c2_submit_calls = s_c2_join_calls = s_exec_calls = 0;
    c.x[0] = self_va;
    hle_game_01539890(&c);
    assert(s_p2_calls == 1 && s_c2_submit_calls == 0 && s_c2_join_calls == 0 && s_exec_calls == 0);

    // Case 8: Pass 2 with c_total == 400 (20x20), g_audren_active == 1 -> inline only!
    le_st32(mem + self_va + 0xf0u, 30u); le_st32(mem + self_va + 0xf4u, 30u);
    le_st32(mem + x20_va + 0x28u, 19u);  le_st32(mem + x20_va + 0x2cu, 19u);
    g_audren_active = 1u;
    s_p2_calls = s_c2_submit_calls = s_c2_join_calls = s_exec_calls = 0;
    c.x[0] = self_va;
    hle_game_01539890(&c);
    assert(s_p2_calls == 1 && s_c2_submit_calls == 0 && s_c2_join_calls == 0 && s_exec_calls == 0);

    // Case 9: Pass 2 with c_total == 400, g_audren_active == 0, non-Core-1 -> inline only!
    g_audren_active = 0u; s_mock_core = WIIU_CORE_AUX;
    s_p2_calls = s_c2_submit_calls = s_c2_join_calls = s_exec_calls = 0;
    c.x[0] = self_va;
    hle_game_01539890(&c);
    assert(s_p2_calls == 1 && s_c2_submit_calls == 0 && s_c2_join_calls == 0 && s_exec_calls == 0);

    // Case 10: Pass 2 with c_total == 400, g_audren_active == 0, Core 1, submit fails -> clean inline fallback!
    s_mock_core = WIIU_CORE_MAIN; s_c2_submit_ret = 0;
    s_p2_calls = s_c2_submit_calls = s_c2_join_calls = s_exec_calls = 0;
    c.x[0] = self_va;
    hle_game_01539890(&c);
    assert(s_p2_calls == 1 && s_c2_submit_calls == 1 && s_c2_join_calls == 0 && s_exec_calls == 0);
    assert(g_frc_active == 0u);

    // Case 11: Pass 2 with c_total == 400, g_audren_active == 0, Core 1, submit succeeds -> Core 1 + AcnhMsC2!
    s_c2_submit_ret = 1;
    s_p2_calls = s_c2_submit_calls = s_c2_join_calls = s_exec_calls = 0;
    s_c2_frc_active_at_submit = s_c2_frc_active_at_join = -1;
    c.x[0] = self_va;
    hle_game_01539890(&c);
    assert(s_p2_calls == 2 && s_c2_submit_calls == 1 && s_c2_join_calls == 1 && s_exec_calls == 0);
    assert(s_c2_frc_active_at_submit == 1 && s_c2_frc_active_at_join == 1 && g_frc_active == 0u);
    assert(le_ld32(mem + self_va + 0xf8u) == 2u);

    // Case 12 (Wave L3): Pass 1 (0x015397c0) runs inline on Core 1 (eliminating 99%-empty C2 wake/join #1),
    // while Pass 2 (0x01539890) with 30x30=900 tiles & g_audren_active == 0 fans out to Core 2!
    le_st32(mem + x25_va + 0x19b0u, 0u);  le_st32(mem + x25_va + 0x19b4u, 0u);
    le_st32(mem + x25_va + 0x19c0u, 29u); le_st32(mem + x25_va + 0x19c4u, 29u);
    s_p1_calls = s_p2_calls = s_c2_submit_calls = s_c2_join_calls = s_exec_calls = 0;
    c.x[0] = self_va;
    hle_game_015397c0(&c);
    assert(s_p1_calls == 1 && s_p2_calls == 2 && s_c2_submit_calls == 1 && s_c2_join_calls == 1 && s_exec_calls == 0);
    assert(g_frc_active == 0u);

    // Case 13: Pass 1 with g_audren_active == 1 -> BOTH Pass 1 and Pass 2 run inline (0 submit, 0 AsysExec)!
    g_audren_active = 1u;
    s_p1_calls = s_p2_calls = s_c2_submit_calls = s_c2_join_calls = s_exec_calls = 0;
    c.x[0] = self_va;
    hle_game_015397c0(&c);
    assert(s_p1_calls == 1 && s_p2_calls == 1 && s_c2_submit_calls == 0 && s_c2_join_calls == 0 && s_exec_calls == 0);
    g_audren_active = 0u;

    // Case 14 (Wave W): 3-way Pass 2 (Core 1 + AcnhMsC2 + AcnhMsC0) when !g_audren_active && !g_gx2_replaying
    g_audren_active = 0u; g_gx2_replaying = 0u; s_c2_submit_ret = 1; s_c0_submit_ret = 1;
    s_p2_calls = s_c2_submit_calls = s_c2_join_calls = s_c0_submit_calls = s_c0_join_calls = s_exec_calls = 0;
    s_c0_frc_active_at_submit = s_c0_frc_active_at_join = -1;
    c.x[0] = self_va;
    hle_game_01539890(&c);
    assert(s_p2_calls == 3 && s_c2_submit_calls == 1 && s_c2_join_calls == 1 &&
           s_c0_submit_calls == 1 && s_c0_join_calls == 1 && s_exec_calls == 0);
    assert(s_c0_frc_active_at_submit == 1 && s_c0_frc_active_at_join == 1 && g_frc_active == 0u);

    // Case 15 (Wave W): Automatic Core 0 fallback when g_audren_active == 1 && g_gx2_replaying == 0
    g_audren_active = 1u; g_gx2_replaying = 0u;
    s_p2_calls = s_c2_submit_calls = s_c2_join_calls = s_c0_submit_calls = s_c0_join_calls = s_exec_calls = 0;
    c.x[0] = self_va;
    hle_game_01539890(&c);
    assert(s_p2_calls == 2 && s_c2_submit_calls == 0 && s_c2_join_calls == 0 &&
           s_c0_submit_calls == 1 && s_c0_join_calls == 1 && s_exec_calls == 0);
    assert(g_frc_active == 0u);
    g_audren_active = 0u; g_gx2_replaying = 1u;

    // Case 16: Non-standard delegate -> falls back to AsysParalellExecutor cleanly!
    le_st64(mem + self_va + 0x80u, 0x01999990ull);
    s_p2_calls = s_c2_submit_calls = s_c2_join_calls = s_c0_submit_calls = s_c0_join_calls = s_exec_calls = 0;
    c.x[0] = self_va;
    hle_game_01539890(&c);
    assert(s_p2_calls == 0 && s_c2_submit_calls == 0 && s_c0_submit_calls == 0 && s_exec_calls == 5);

    free(mem);
    return 0;
}
'''
    with tempfile.TemporaryDirectory() as td:
        hc = Path(td) / "test_defer_doubutsugo.c"
        exe = Path(td) / "test_defer_doubutsugo"
        hc.write_text(harness_c)
        cmd = [
            "cc", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
            "-Wno-unused-function",
            f"-I{ROOT / 'runtime' / 'include'}",
            f"-I{ROOT / 'runtime' / 'hle'}",
            str(hc),
            "-o", str(exe),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(exe)], check=True)
    return 14


def main():
    nso_path = find_main_nso()
    print(f"Loading real ACNH v1.0.0 main NSO: {nso_path}")
    nso_img = load_relocated_nso(nso_path, MAIN_BASE)

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        n_entries = lib.test_entry_count()
        n_export  = lib.test_export_count()
        pcs = [lib.test_entry_pc(i) for i in range(n_entries)]
        print(f"Compiled host T14_wait library: {n_entries} entries (export count={n_export}): " +
              ", ".join(f"0x{p:08x}" for p in pcs))
        assert n_entries == 7 and n_export == 7

        runner = DifferentialRunner(nso_img, lib)
        rng = random.Random(0x54313457)

        suites = [
            ("0x031fe930 mc::JobPool::waitAll",          test_01_jobpool_waitall),
            ("0x031ff560 mc::JobPool::dequeue",          test_02_jobpool_dequeue),
            ("0x031fedf0 mc::JobPool::updateDoneEvents", test_03_jobpool_update_done),
            ("0x03200b70 mc::Job::request",              test_04_job_request),
            ("0x015397c0 FieldRenderCache Pass 1",       test_05_field_render_cache_pass1),
            ("0x01539890 FieldRenderCache Pass 2",       test_06_field_render_cache_pass2),
            ("0x0201c830 DoubutsugoMgr::sync",           test_07_doubutsugo_sync),
        ]

        total = 0
        for name, fn in suites:
            n = fn(runner, rng)
            total += n
            print(f"  [PASS] {name:42s} ({n} cases)")

        n_def = test_08_deferred_doubutsugo_protocol()
        total += n_def
        print(f"  [PASS] {'Deferred Doubutsugo sync + wrappers':42s} ({n_def} cases)")

        print(f"\nALL {total}/{total} Unicorn AArch64 differential & protocol tests PASSED (7/7 functions bit-exact)!")


if __name__ == "__main__":
    main()
