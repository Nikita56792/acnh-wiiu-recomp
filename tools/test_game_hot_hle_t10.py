#!/usr/bin/env python3
"""Unicorn AArch64 vs host-compiled C exact differential verification suite for Tier-10 Master Loop
& Dispatch Framework HLEs (runtime/hle/game_hot_hle_t10.c):

  1. 0x01032970  ActorComponentList::exec
  2. 0x01028cb0  Actor::executePhase (including weak acnh_perf_should_skip_actor_phase hook!)
  3. 0x029b6550  sead::FixedSizeJQ::run
  4. 0x029b7460  sead::Worker::proc_
  5. 0x0297a220  sead::MethodTreeNode::callRec
  6. 0x0297a1d0  sead::MethodTreeNode::call
  7. 0x02a26100  agl::lyr::RenderStep::execute
  8. 0x02f06900  lp::Utl::StateMachine::execute

Runs Unicorn UC_ARCH_ARM64 directly on the real ACNH v1.0.0 `main` NSO binary bytes and compares:
  - Exact mocked virtual/external call sequence (target PC, arguments x0..x3)
  - Exact guest memory mutations (byte-for-byte over all touched regions)
  - Exact return values (x0 where non-void)
  - Strict ABI preservation of ALL callee-saved registers (x19..x29, x30, sp)
  - Empty virtual `0x010019c0` skip verification
  - Weak hook override test (`acnh_perf_should_skip_actor_phase` returning true vs false)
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

EMPTY_VIRT = 0x010019C0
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

HARNESS_C = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "cpu.h"
#include "guest_mem.h"
#include "game_hot_hle_t10.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;

static int      g_skip_enable = 0;
static uint64_t g_skip_last_actor = 0;
static uint32_t g_skip_last_phase = 0;

// Strong override verifying link-time override of weak acnh_perf_should_skip_actor_phase()!
bool acnh_perf_should_skip_actor_phase(const uint8_t *mem, uint64_t actor_va, uint32_t phase) {
    (void)mem;
    g_skip_last_actor = actor_va;
    g_skip_last_phase = phase;
    return g_skip_enable != 0;
}

void test_set_actor_skip(int en) {
    g_skip_enable = en;
}

uint64_t test_get_skip_last_actor(void) { return g_skip_last_actor; }
uint32_t test_get_skip_last_phase(void) { return g_skip_last_phase; }

void test_set_guest_callback(GuestCallCb cb) {
    g_cb = cb;
}

void guest_call(Cpu *c, uint64_t addr) {
    if (g_cb) g_cb(c, addr);
}

uint32_t test_entry_count(void) {
    uint32_t n = 0;
    (void)game_hot_hle_t10_entries(&n);
    return n;
}

uint32_t test_entry_pc(uint32_t idx) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t10_entries(&n);
    return (idx < n) ? e[idx].guest_pc : 0u;
}

int test_invoke(uint32_t pc, Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t10_entries(&n);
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
    lib_path = tmpdir / "libgame_hot_hle_t10_test.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t10.c"),
        str(harness_c),
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("HOST COMPILE FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    lib = ctypes.CDLL(str(lib_path))
    lib.test_set_guest_callback.argtypes = [GUEST_CALL_CB]
    lib.test_set_actor_skip.argtypes = [ctypes.c_int]
    lib.test_get_skip_last_actor.restype = ctypes.c_uint64
    lib.test_get_skip_last_phase.restype = ctypes.c_uint32
    lib.test_entry_count.restype = ctypes.c_uint32
    lib.test_entry_pc.argtypes = [ctypes.c_uint32]
    lib.test_entry_pc.restype = ctypes.c_uint32
    lib.test_invoke.argtypes = [ctypes.c_uint32, ctypes.POINTER(Cpu)]
    lib.test_invoke.restype = ctypes.c_int
    return lib


def find_main_nso() -> Path:
    for p in MAIN_NSO_CANDIDATES:
        if p.exists():
            return p
    raise FileNotFoundError("ACNH v1.0.0 main NSO not found")


def load_relocated_nso(path: Path, base: int) -> bytes:
    nso = Nso(str(path))
    img = bytearray(nso.image)
    for off, rtype, _sym, addend in nso.relocs:
        if rtype == R_AARCH64_RELATIVE and 0 <= off <= len(img) - 8:
            struct.pack_into("<Q", img, off, (base + addend) & 0xFFFFFFFFFFFFFFFF)
    return bytes(img)


class DifferentialRunner:
    """Runs identical test fixtures on Unicorn ARM64 (real NSO) and host-compiled C."""

    def __init__(self, nso_img: bytes, lib: ctypes.CDLL):
        self.nso_img = nso_img
        self.nso_len = (len(nso_img) + 0xFFF) & ~0xFFF
        self.lib = lib

        # Allocate one contiguous C arena for host execution
        self.c_arena = (ctypes.c_uint8 * ARENA_SIZE)()
        self.c_arena_ptr = ctypes.addressof(self.c_arena)
        ctypes.memmove(self.c_arena_ptr + MAIN_BASE, nso_img, len(nso_img))

        # Initialize Unicorn once and map segments
        self.mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        self.mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
        self.mu.mem_map(RET_LR, 0x20000, UC_PROT_ALL)  # RET_LR + STUB_BASE
        self.mu.mem_map(MAIN_BASE, self.nso_len, UC_PROT_ALL)
        self.mu.mem_write(MAIN_BASE, nso_img)
        self.mu.mem_map(TLS_PAGE, 0x10000, UC_PROT_ALL)
        self.mu.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        self.mu.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)

        # Populate stub instructions (all `ret`)
        for off in range(0, 0x10000, 4):
            self.mu.mem_write(STUB_BASE + off, ARM64_RET_INSN)

        self.uc_stubs = {}
        self.c_stubs = {}
        self._uc_hook = self.mu.hook_add(UC_HOOK_CODE, self._on_uc_code)
        self._c_cb_ref = GUEST_CALL_CB(self._on_c_call)
        self.lib.test_set_guest_callback(self._c_cb_ref)

    def _on_uc_code(self, uc: Uc, address: int, size: int, user_data):
        fn = self.uc_stubs.get(address)
        if fn is not None:
            fn(uc, address)
            # Simulate immediate `ret` back to X30
            uc.reg_write(UC_ARM64_REG_PC, uc.reg_read(UC_ARM64_REG_X30))

    def _on_c_call(self, cpu_ptr, addr: int):
        fn = self.c_stubs.get(addr)
        if fn is None:
            raise RuntimeError(f"Unmocked C guest_call to {hex(addr)}")
        fn(cpu_ptr.contents, addr)

    def write_both(self, addr: int, data: bytes):
        self.mu.mem_write(addr, data)
        ctypes.memmove(self.c_arena_ptr + addr, data, len(data))

    def zero_both(self, addr: int, size: int):
        z = bytes(size)
        self.write_both(addr, z)

    def read_uc(self, addr: int, size: int) -> bytes:
        return bytes(self.mu.mem_read(addr, size))

    def read_c(self, addr: int, size: int) -> bytes:
        return bytes(ctypes.string_at(self.c_arena_ptr + addr, size))

    def run_both(
        self,
        pc: int,
        args: tuple[int, ...],
        tpidrro: int = TLS_PAGE,
        uc_stubs: dict | None = None,
        c_stubs: dict | None = None,
        check_mem_ranges: list[tuple[int, int]] | None = None,
        check_ret_x0: bool = False,
        label: str = "",
    ):
        self.uc_stubs = uc_stubs or {}
        self.c_stubs = c_stubs or {}

        sp_init = STACK_BASE + STACK_SIZE - 0x200
        sentinels = {idx: (0xCAFE000000000000 | (idx << 16) | 0xBEEF) for _, idx, _ in CALLEE_SAVED_REGS}
        sentinels[30] = RET_LR

        # --- Setup Unicorn ---
        self.mu.reg_write(UC_ARM64_REG_SP, sp_init)
        self.mu.reg_write(UC_ARM64_REG_TPIDRRO_EL0, tpidrro)
        arg_uc_regs = [UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3]
        for i, r in enumerate(arg_uc_regs):
            self.mu.reg_write(r, args[i] if i < len(args) else 0)
        for _, idx, ucreg in CALLEE_SAVED_REGS:
            self.mu.reg_write(ucreg, sentinels[idx])

        self.mu.emu_start(pc, RET_LR, timeout=5_000_000)

        uc_x0 = self.mu.reg_read(UC_ARM64_REG_X0)
        uc_sp = self.mu.reg_read(UC_ARM64_REG_SP)
        assert uc_sp == sp_init, f"[{label}] Unicorn SP mismatch: {hex(uc_sp)} != {hex(sp_init)}"
        for name, idx, ucreg in CALLEE_SAVED_REGS:
            got = self.mu.reg_read(ucreg)
            assert got == sentinels[idx], f"[{label}] Unicorn clobbered {name}: {hex(got)} != {hex(sentinels[idx])}"

        # --- Setup Host C ---
        cpu = Cpu()
        cpu.mem = self.c_arena_ptr
        cpu.sp = sp_init
        cpu.tpidrro = tpidrro
        for i, v in enumerate(args):
            cpu.x[i] = v
        for _, idx, _ in CALLEE_SAVED_REGS:
            cpu.x[idx] = sentinels[idx]

        ok = self.lib.test_invoke(pc, ctypes.byref(cpu))
        assert ok == 1, f"[{label}] test_invoke failed for {hex(pc)}"

        # Verify ABI preservation on C side
        assert cpu.sp == sp_init, f"[{label}] C SP mismatch: {hex(cpu.sp)} != {hex(sp_init)}"
        for name, idx, _ in CALLEE_SAVED_REGS:
            assert cpu.x[idx] == sentinels[idx], (
                f"[{label}] C clobbered {name}: {hex(cpu.x[idx])} != {hex(sentinels[idx])}"
            )

        if check_ret_x0:
            assert (cpu.x[0] & 0xFFFFFFFF) == (uc_x0 & 0xFFFFFFFF), (
                f"[{label}] return w0 mismatch: C={hex(cpu.x[0])} UC={hex(uc_x0)}"
            )

        for addr, sz in (check_mem_ranges or []):
            m_uc = self.read_uc(addr, sz)
            m_c = self.read_c(addr, sz)
            if m_uc != m_c:
                # Find first differing offset
                for off in range(sz):
                    if m_uc[off] != m_c[off]:
                        raise AssertionError(
                            f"[{label}] Memory mismatch at {hex(addr + off)} (+{hex(off)}): "
                            f"C={m_c[off:off+8].hex()} UC={m_uc[off:off+8].hex()}"
                        )
        return uc_x0, cpu.x[0]


# ============================================================================
# Individual test suites for all 8 functions
# ============================================================================

def test_01032970_actor_component_list(r: DifferentialRunner, rng: random.Random) -> int:
    passed = 0
    STUB_A = STUB_BASE + 0x100
    STUB_B = STUB_BASE + 0x140

    for case in range(25):
        n_items = 0 if case == 0 else (1 if case == 1 else rng.randint(1, 10))
        node_off = rng.choice([0x08, 0x10, 0x20, 0x40])
        base = HEAP_BASE
        r.zero_both(base, 0x2000)

        list_va = base + 0x000
        sentinel = list_va + 0x08
        vtbl_a = base + 0x040
        vtbl_b = base + 0x050
        vtbl_empty = base + 0x060
        r.write_both(vtbl_a, struct.pack("<Q", STUB_A))
        r.write_both(vtbl_b, struct.pack("<Q", STUB_B))
        r.write_both(vtbl_empty, struct.pack("<Q", EMPTY_VIRT))

        objs = [base + 0x100 + i * 0x80 for i in range(n_items)]
        r.write_both(list_va + 0x1C, struct.pack("<i", node_off))
        if n_items == 0:
            r.write_both(list_va + 0x10, struct.pack("<Q", sentinel))
        else:
            r.write_both(list_va + 0x10, struct.pack("<Q", objs[0] + node_off))
            for i, obj in enumerate(objs):
                vt = rng.choice([vtbl_a, vtbl_b, vtbl_empty])
                r.write_both(obj, struct.pack("<Q", vt))
                nxt = (objs[i + 1] + node_off) if (i + 1 < n_items) else sentinel
                r.write_both(obj + node_off + 0x08, struct.pack("<Q", nxt))

        uc_log, c_log = [], []
        def mk_uc(tag):
            def fn(uc, addr):
                obj = uc.reg_read(UC_ARM64_REG_X0)
                uc_log.append((tag, obj))
                # Mutate object field to verify side effects
                v = struct.unpack("<I", uc.mem_read(obj + 0x70, 4))[0]
                uc.mem_write(obj + 0x70, struct.pack("<I", v + tag))
            return fn
        def mk_c(tag):
            def fn(cpu, addr):
                obj = cpu.x[0]
                c_log.append((tag, obj))
                v = struct.unpack("<I", r.read_c(obj + 0x70, 4))[0]
                ctypes.memmove(r.c_arena_ptr + obj + 0x70, struct.pack("<I", v + tag), 4)
            return fn

        r.run_both(
            0x01032970, (list_va,),
            uc_stubs={STUB_A: mk_uc(1), STUB_B: mk_uc(2)},
            c_stubs={STUB_A: mk_c(1), STUB_B: mk_c(2)},
            check_mem_ranges=[(base, 0x2000)],
            label=f"01032970_case{case}",
        )
        assert uc_log == c_log, f"01032970 case {case} call log mismatch: C={c_log} UC={uc_log}"
        passed += 1

    # Wave 18 Stage B1: Bit-exact differential verification of devirtualization through real main NSO:
    #   - 0x01032490 (sead::Delegate::invoke: null comp, null mptr, direct PMF +/- madj, virtual PMF)
    #   - 0x010320e0/f0/100/110 (ComponentBase::calcPhase0..3)
    #   - 0x0102a210/220/230/240 (ActorBaseComponent -> actor vtbl +0x68..+0x80)
    #   - 0x0105af40/afa0/b000/b060 (ActorMultiComponent empty & multi-child)
    #   - Real main NSO no-op RET PCs (0x01026110, 0x01026120, 0x010272c0, 0x010264e0, 0x01029ce0, 0x020fa170)
    FN_DELEGATE = 0x01032490
    COMP_PHASES = [0x010320E0, 0x010320F0, 0x01032100, 0x01032110]
    ACT_BASES   = [0x0102A210, 0x0102A220, 0x0102A230, 0x0102A240]
    MULTI_COMPS = [0x0105AF40, 0x0105AFA0, 0x0105B000, 0x0105B060]
    REAL_RETS   = [0x01026110, 0x01026120, 0x010272C0, 0x010264D0, 0x010264E0, 0x010264F0, 0x01029CE0, 0x01071CD0, 0x015E3BF0, 0x015E4E80, 0x01885940, 0x018D9060, 0x020FA170]
    STUB_C1 = STUB_BASE + 0x180
    STUB_C2 = STUB_BASE + 0x1C0

    for case in range(20):
        base = HEAP_BASE
        r.zero_both(base, 0x4000)

        list_va   = base + 0x000
        sentinel  = list_va + 0x08
        node_off  = 0x20
        r.write_both(list_va + 0x1C, struct.pack("<i", node_off))

        # Shared vtable for sead::Delegate::invoke (0x01032490)
        vt_dlg = base + 0x040
        r.write_both(vt_dlg, struct.pack("<Q", FN_DELEGATE))

        # Build 10 diverse delegate entries in the component list
        dlgs = [base + 0x100 + i * 0x60 for i in range(10)]
        r.write_both(list_va + 0x10, struct.pack("<Q", dlgs[0] + node_off))
        for i, d in enumerate(dlgs):
            r.write_both(d, struct.pack("<Q", vt_dlg))
            nxt = (dlgs[i + 1] + node_off) if (i + 1 < len(dlgs)) else sentinel
            r.write_both(d + node_off + 0x08, struct.pack("<Q", nxt))

        phase = case % 4
        # Entry 0: NULL comp -> skip
        r.write_both(dlgs[0] + 0x08, struct.pack("<Q", 0))
        r.write_both(dlgs[0] + 0x10, struct.pack("<Q", STUB_C1))
        r.write_both(dlgs[0] + 0x18, struct.pack("<Q", 0))

        # Entry 1: non-NULL comp, NULL mptr & madj==0 -> skip
        r.write_both(dlgs[1] + 0x08, struct.pack("<Q", base + 0x800))
        r.write_both(dlgs[1] + 0x10, struct.pack("<Q", 0))
        r.write_both(dlgs[1] + 0x18, struct.pack("<Q", 0))

        # Entry 2: direct PMF with positive/negative madj adjustment -> STUB_C1
        comp2 = base + 0x900
        adj2  = rng.choice([0, 0x10, -0x10])
        r.write_both(dlgs[2] + 0x08, struct.pack("<Q", comp2))
        r.write_both(dlgs[2] + 0x10, struct.pack("<Q", STUB_C1))
        r.write_both(dlgs[2] + 0x18, struct.pack("<q", adj2 << 1))

        # Entry 3: virtual PMF (madj & 1 == 1) -> vtable[+0x18] -> STUB_C2
        comp3 = base + 0xA00
        vt3   = base + 0xA80
        r.write_both(comp3 + 0x08, struct.pack("<Q", vt3))
        r.write_both(vt3 + 0x18, struct.pack("<Q", STUB_C2))
        r.write_both(dlgs[3] + 0x08, struct.pack("<Q", comp3))
        r.write_both(dlgs[3] + 0x10, struct.pack("<Q", 0x18))
        r.write_both(dlgs[3] + 0x18, struct.pack("<q", (0x08 << 1) | 1))

        # Entry 4: ComponentBase::calcPhase{phase} -> real component method STUB_C1
        comp4 = base + 0xB00
        vt4   = base + 0xC00
        r.write_both(comp4, struct.pack("<Q", vt4))
        r.write_both(vt4 + 0x68 + phase * 8, struct.pack("<Q", STUB_C1))
        r.write_both(dlgs[4] + 0x08, struct.pack("<Q", comp4))
        r.write_both(dlgs[4] + 0x10, struct.pack("<Q", COMP_PHASES[phase]))
        r.write_both(dlgs[4] + 0x18, struct.pack("<Q", 0))

        # Entry 5: ComponentBase::calcPhase{phase} -> real main NSO no-op RET PC!
        comp5 = base + 0xD00
        vt5   = base + 0xE00
        ret_pc = REAL_RETS[case % len(REAL_RETS)]
        r.write_both(comp5, struct.pack("<Q", vt5))
        r.write_both(vt5 + 0x68 + phase * 8, struct.pack("<Q", ret_pc))
        r.write_both(dlgs[5] + 0x08, struct.pack("<Q", comp5))
        r.write_both(dlgs[5] + 0x10, struct.pack("<Q", COMP_PHASES[phase]))
        r.write_both(dlgs[5] + 0x18, struct.pack("<Q", 0))

        # Entry 6: ActorBaseComponent (0x0102a210..240) -> real actor method STUB_C2
        comp6  = base + 0xF00
        vt6    = base + 0x1000
        act6   = base + 0x1100
        vt_a6  = base + 0x1200
        act_ph = (case + 1) % 4
        r.write_both(comp6, struct.pack("<Q", vt6))
        r.write_both(comp6 + 0x48, struct.pack("<Q", act6))
        r.write_both(vt6 + 0x68 + phase * 8, struct.pack("<Q", ACT_BASES[act_ph]))
        r.write_both(act6, struct.pack("<Q", vt_a6))
        r.write_both(vt_a6 + 0x68 + act_ph * 8, struct.pack("<Q", STUB_C2))
        r.write_both(dlgs[6] + 0x08, struct.pack("<Q", comp6))
        r.write_both(dlgs[6] + 0x10, struct.pack("<Q", COMP_PHASES[phase]))
        r.write_both(dlgs[6] + 0x18, struct.pack("<Q", 0))

        # Entry 7: ActorBaseComponent -> real Actor no-op RET PC (0x010264e0 / 0x01029ce0)
        comp7  = base + 0x1300
        vt7    = base + 0x1400
        act7   = base + 0x1500
        vt_a7  = base + 0x1600
        r.write_both(comp7, struct.pack("<Q", vt7))
        r.write_both(comp7 + 0x48, struct.pack("<Q", act7))
        r.write_both(vt7 + 0x68 + phase * 8, struct.pack("<Q", ACT_BASES[phase]))
        r.write_both(act7, struct.pack("<Q", vt_a7))
        r.write_both(vt_a7 + 0x68 + phase * 8, struct.pack("<Q", REAL_RETS[(case + 3) % len(REAL_RETS)]))
        r.write_both(dlgs[7] + 0x08, struct.pack("<Q", comp7))
        r.write_both(dlgs[7] + 0x10, struct.pack("<Q", COMP_PHASES[phase]))
        r.write_both(dlgs[7] + 0x18, struct.pack("<Q", 0))

        # Entry 8: ActorMultiComponent (empty list)
        mc_empty = base + 0x1800
        vt_mce   = base + 0x1B00
        r.write_both(mc_empty, struct.pack("<Q", vt_mce))
        r.write_both(vt_mce + 0x68 + phase * 8, struct.pack("<Q", MULTI_COMPS[phase]))
        r.write_both(mc_empty + 0x280, struct.pack("<Q", mc_empty + 0x278))  # empty sentinel
        r.write_both(mc_empty + 0x28C, struct.pack("<i", 0x18))
        r.write_both(dlgs[8] + 0x08, struct.pack("<Q", mc_empty))
        r.write_both(dlgs[8] + 0x10, struct.pack("<Q", COMP_PHASES[phase]))
        r.write_both(dlgs[8] + 0x18, struct.pack("<Q", 0))

        # Entry 9: ActorMultiComponent with 3 child components (STUB_C1, real RET, ActorBaseComponent->STUB_C2)
        mc_full = base + 0x1C00
        vt_mcf  = base + 0x1F00
        sub_off = 0x18
        sub0    = base + 0x2000; vt_s0 = base + 0x2100
        sub1    = base + 0x2200; vt_s1 = base + 0x2300
        sub2    = base + 0x2400; vt_s2 = base + 0x2500
        act_s2  = base + 0x2600; vt_as2 = base + 0x2700
        r.write_both(mc_full, struct.pack("<Q", vt_mcf))
        r.write_both(vt_mcf + 0x68 + phase * 8, struct.pack("<Q", MULTI_COMPS[phase]))
        r.write_both(mc_full + 0x280, struct.pack("<Q", sub0 + sub_off))
        r.write_both(mc_full + 0x28C, struct.pack("<i", sub_off))
        r.write_both(sub0, struct.pack("<Q", vt_s0))
        r.write_both(vt_s0 + 0x68 + phase * 8, struct.pack("<Q", STUB_C1))
        r.write_both(sub0 + sub_off + 0x08, struct.pack("<Q", sub1 + sub_off))
        r.write_both(sub1, struct.pack("<Q", vt_s1))
        r.write_both(vt_s1 + 0x68 + phase * 8, struct.pack("<Q", REAL_RETS[(case + 5) % len(REAL_RETS)]))
        r.write_both(sub1 + sub_off + 0x08, struct.pack("<Q", sub2 + sub_off))
        r.write_both(sub2, struct.pack("<Q", vt_s2))
        r.write_both(sub2 + 0x48, struct.pack("<Q", act_s2))
        r.write_both(vt_s2 + 0x68 + phase * 8, struct.pack("<Q", ACT_BASES[phase]))
        r.write_both(act_s2, struct.pack("<Q", vt_as2))
        r.write_both(vt_as2 + 0x68 + phase * 8, struct.pack("<Q", STUB_C2))
        r.write_both(sub2 + sub_off + 0x08, struct.pack("<Q", mc_full + 0x278))
        r.write_both(dlgs[9] + 0x08, struct.pack("<Q", mc_full))
        r.write_both(dlgs[9] + 0x10, struct.pack("<Q", COMP_PHASES[phase]))
        r.write_both(dlgs[9] + 0x18, struct.pack("<Q", 0))

        uc_log, c_log = [], []
        def mk_uc_devirt(tag):
            def fn(uc, addr):
                uc_log.append((tag, uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X30)))
            return fn
        def mk_c_devirt(tag):
            def fn(cpu, addr):
                c_log.append((tag, cpu.x[0], cpu.x[30]))
            return fn

        r.run_both(
            0x01032970, (list_va,),
            uc_stubs={STUB_C1: mk_uc_devirt(1), STUB_C2: mk_uc_devirt(2)},
            c_stubs={STUB_C1: mk_c_devirt(1), STUB_C2: mk_c_devirt(2)},
            check_mem_ranges=[(base, 0x2000)],
            label=f"01032970_devirt_case{case}_p{phase}",
        )
        assert uc_log == c_log and len(c_log) == 6, (
            f"01032970 devirt case {case} mismatch:\n  C ={c_log}\n  UC={uc_log}"
        )
        passed += 1
    return passed


def test_01028cb0_actor_execute_phase(r: DifferentialRunner, rng: random.Random) -> int:
    passed = 0
    STUB_COMP = STUB_BASE + 0x200
    FN_POST1  = 0x01028DA0

    # 1) Exhaustive + randomized differential verification with skip hook OFF
    r.lib.test_set_actor_skip(0)
    flag_combos = [
        0x0, 0x2, 0x80, 0x82, 0x2000, 0x2002, 0x2082, 0x2006, 0x1, 0x84,
    ]
    cases = []
    for phase in [0, 1, 2, 3, 4, 5]:
        for fl in flag_combos:
            cases.append((phase, fl, rng.choice([0, 1]), rng.choice([0, 2, 3])))

    for idx, (phase, flags, b260, n_comp) in enumerate(cases):
        base = HEAP_BASE
        r.zero_both(base, 0x2000)
        actor = base + 0x000
        vtbl_comp = base + 0x800
        vtbl_empty = base + 0x810
        r.write_both(vtbl_comp, struct.pack("<Q", STUB_COMP))
        r.write_both(vtbl_empty, struct.pack("<Q", EMPTY_VIRT))

        r.write_both(actor + 0x248, struct.pack("<I", flags))
        r.write_both(actor + 0x260, struct.pack("<B", b260))

        # Populate all 4 phase component lists (actor + 0xc0 + p*0x20)
        for p in range(4):
            lva = actor + 0xC0 + p * 0x20
            sent = lva + 0x08
            r.write_both(lva + 0x1C, struct.pack("<i", 0x10))
            if n_comp == 0:
                r.write_both(lva + 0x10, struct.pack("<Q", sent))
            else:
                objs = [base + 0x900 + p * 0x200 + j * 0x40 for j in range(n_comp)]
                r.write_both(lva + 0x10, struct.pack("<Q", objs[0] + 0x10))
                for j, o in enumerate(objs):
                    vt = vtbl_empty if (j == 1) else vtbl_comp
                    r.write_both(o, struct.pack("<Q", vt))
                    nxt = (objs[j + 1] + 0x10) if (j + 1 < n_comp) else sent
                    r.write_both(o + 0x18, struct.pack("<Q", nxt))

        # Randomly have a component flip bit 1 or bit 7 of actor flags during exec!
        flip_mask = 0x2 if (idx % 11 == 0) else (0x80 if (idx % 7 == 0) else 0)
        uc_log, c_log = [], []

        def uc_comp(uc, addr):
            o = uc.reg_read(UC_ARM64_REG_X0)
            uc_log.append(("comp", o))
            if flip_mask:
                cur = struct.unpack("<I", uc.mem_read(actor + 0x248, 4))[0]
                uc.mem_write(actor + 0x248, struct.pack("<I", cur | flip_mask))

        def c_comp(cpu, addr):
            o = cpu.x[0]
            c_log.append(("comp", o))
            if flip_mask:
                cur = struct.unpack("<I", r.read_c(actor + 0x248, 4))[0]
                ctypes.memmove(r.c_arena_ptr + actor + 0x248, struct.pack("<I", cur | flip_mask), 4)

        def uc_post1(uc, addr):
            uc_log.append(("01028da0", uc.reg_read(UC_ARM64_REG_X0)))

        def c_post1(cpu, addr):
            c_log.append(("01028da0", cpu.x[0]))

        r.run_both(
            0x01028CB0, (actor, phase),
            uc_stubs={STUB_COMP: uc_comp, FN_POST1: uc_post1},
            c_stubs={STUB_COMP: c_comp, FN_POST1: c_post1},
            check_mem_ranges=[(actor, 0x300)],
            label=f"01028cb0_idx{idx}_p{phase}_f{hex(flags)}",
        )
        assert uc_log == c_log, f"01028cb0 idx {idx} call log mismatch: C={c_log} UC={uc_log}"
        passed += 1

    # 2) Verify weak hook override when returning true skips component execution & preserves ABI regs
    actor_hk = HEAP_BASE
    lva2 = actor_hk + 0xC0 + 2 * 0x20
    obj2 = HEAP_BASE + 0x900
    r.write_both(actor_hk + 0x248, struct.pack("<I", 0))
    r.write_both(lva2 + 0x10, struct.pack("<Q", obj2 + 0x10))
    r.write_both(lva2 + 0x1C, struct.pack("<i", 0x10))
    r.write_both(obj2, struct.pack("<Q", HEAP_BASE + 0x800))
    r.write_both(obj2 + 0x18, struct.pack("<Q", lva2 + 0x08))
    r.write_both(HEAP_BASE + 0x800, struct.pack("<Q", STUB_COMP))
    r.lib.test_set_actor_skip(1)
    c_called = []
    r.c_stubs = {STUB_COMP: lambda cpu, addr: c_called.append(addr)}
    cpu = Cpu()
    cpu.mem = r.c_arena_ptr
    cpu.sp = STACK_BASE + STACK_SIZE - 0x200
    cpu.x[0] = actor_hk
    cpu.x[1] = 2
    for _, idx, _ in CALLEE_SAVED_REGS:
        cpu.x[idx] = 0xDEAD000000000000 | idx
    assert r.lib.test_invoke(0x01028CB0, ctypes.byref(cpu)) == 1
    assert c_called == [], "Actor skip hook did not skip component execution!"
    assert r.lib.test_get_skip_last_actor() == actor_hk
    assert r.lib.test_get_skip_last_phase() == 2
    for name, idx, _ in CALLEE_SAVED_REGS:
        assert cpu.x[idx] == (0xDEAD000000000000 | idx), f"Skip hook clobbered {name}"
    passed += 1

    # 3) Wave I A1: Empty Phase-0 list fast-exit MUST bypass acnh_perf_should_skip_actor_phase()!
    actor_emp = HEAP_BASE + 0x1000
    lva0 = actor_emp + 0xC0
    r.write_both(actor_emp + 0x248, struct.pack("<I", 0))
    r.write_both(lva0 + 0x10, struct.pack("<Q", lva0 + 0x08))  # first_node == sentinel
    cpu.x[0] = actor_emp
    cpu.x[1] = 0
    assert r.lib.test_invoke(0x01028CB0, ctypes.byref(cpu)) == 1
    assert r.lib.test_get_skip_last_actor() == actor_hk, (
        "Wave I A1: Empty Phase-0 list called acnh_perf_should_skip_actor_phase instead of fast-exiting!"
    )
    r.lib.test_set_actor_skip(0)
    passed += 1

    # 4) Wave I A1: Verify pure-ret P0 thunks (0x01032e60, 0x010332e0, 0x010b13a0) are zero-dispatch skipped!
    for noop_pc in (0x01032E60, 0x010332E0, 0x010B13A0):
        vt_np = HEAP_BASE + 0x1400
        nd_np = HEAP_BASE + 0x1440
        ls_np = HEAP_BASE + 0x1480
        r.write_both(vt_np, struct.pack("<Q", noop_pc))
        r.write_both(nd_np, struct.pack("<Q", vt_np))
        r.write_both(nd_np + 0x18, struct.pack("<Q", ls_np + 0x08))
        r.write_both(ls_np + 0x10, struct.pack("<Q", nd_np + 0x10))
        r.write_both(ls_np + 0x1C, struct.pack("<i", 0x10))
        dispatched = []
        r.c_stubs = {noop_pc: lambda cpu, addr: dispatched.append(addr)}
        cpu.x[0] = ls_np
        assert r.lib.test_invoke(0x01032970, ctypes.byref(cpu)) == 1
        assert dispatched == [], f"Wave I A1: pure-ret PC {hex(noop_pc)} was NOT zero-dispatch skipped!"
        passed += 1
    return passed


def test_029b6550_fixed_size_jq_run(r: DifferentialRunner, rng: random.Random) -> int:
    passed = 0
    PLT_GET_TLS  = 0x0320E5C0
    PLT_GET_CORE = 0x0320E5E0
    STUB_JOB1    = STUB_BASE + 0x300
    STUB_JOB2    = STUB_BASE + 0x340

    # Read actual static TlsSlot address from GOT 0x042d2198
    slot_ptr = struct.unpack("<Q", r.read_c(0x042D2198, 8))[0]

    for case in range(30):
        base = HEAP_BASE
        r.zero_both(base, 0x3000)
        r.zero_both(TLS_PAGE, 0x2000)

        jq = base + 0x000
        out_cnt = base + 0x100
        worker = 0 if (case % 4 == 0) else (base + 0x200)
        cnt_arr = base + 0x400
        job_arr = base + 0x500
        vtbl1 = base + 0x600
        vtbl2 = base + 0x640
        vtbl_e = base + 0x680
        r.write_both(vtbl1 + 0x10, struct.pack("<Q", STUB_JOB1))
        r.write_both(vtbl2 + 0x10, struct.pack("<Q", STUB_JOB2))
        r.write_both(vtbl_e + 0x10, struct.pack("<Q", EMPTY_VIRT))

        # Setup TLS: ThreadType* at TLS_PAGE + 0x1f8 -> TLS_PAGE + 0x400
        tp = TLS_PAGE + 0x400
        r.write_both(TLS_PAGE + 0x1F8, struct.pack("<Q", tp))
        tls_slot = rng.randint(0, 15)
        r.write_both(slot_ptr, struct.pack("<I", tls_slot))
        # Half the cases use non-zero TLS core+1, half use TLS==0 -> fallback GetCurrentCoreNumber
        use_tls = (case % 2 == 0)
        core_num = rng.randint(0, 3)
        r.write_both(tp + 0x80 + tls_slot * 8, struct.pack("<Q", (core_num + 1) if use_tls else 0))

        total_jobs = 0 if case == 0 else rng.randint(0, 12)
        cur_idx = rng.randint(0, total_jobs) if total_jobs > 0 else 0
        max_jobs = 0 if case == 1 else rng.randint(1, 8)
        cnt_cap = rng.choice([0, 2, 3, 4])
        job_cap = rng.choice([max(1, total_jobs), max(1, total_jobs - 2)])

        r.write_both(jq + 0x1C, struct.pack("<I", 0))  # unlocked spinlock
        r.write_both(jq + 0x90, struct.pack("<I", cnt_cap))
        r.write_both(jq + 0x98, struct.pack("<Q", cnt_arr))
        for k in range(4):
            r.write_both(cnt_arr + k * 4, struct.pack("<I", rng.choice([0, 7, 8, 9, 100, 0xFFFFFFFE])))
        r.write_both(jq + 0xB0, struct.pack("<I", job_cap))
        r.write_both(jq + 0xB8, struct.pack("<Q", job_arr))
        r.write_both(jq + 0xC0, struct.pack("<I", total_jobs))
        r.write_both(jq + 0xC4, struct.pack("<I", cur_idx))

        for j in range(max(1, total_jobs)):
            job_va = base + 0x800 + j * 0x40
            vt = rng.choice([vtbl1, vtbl2, vtbl_e])
            r.write_both(job_va, struct.pack("<Q", vt))
            r.write_both(job_arr + j * 8, struct.pack("<Q", job_va))

        uc_log, c_log = [], []

        def uc_tls(uc, addr):
            sl = uc.reg_read(UC_ARM64_REG_X0) & 0xFFFFFFFF
            tptr = struct.unpack("<Q", uc.mem_read(TLS_PAGE + 0x1F8, 8))[0]
            val = struct.unpack("<Q", uc.mem_read(tptr + 0x80 + sl * 8, 8))[0]
            uc.reg_write(UC_ARM64_REG_X0, val)

        def uc_core(uc, addr):
            uc.reg_write(UC_ARM64_REG_X0, core_num)

        def c_core(cpu, addr):
            cpu.x[0] = core_num

        def uc_job(tag):
            def fn(uc, addr):
                uc_log.append((tag, uc.reg_read(UC_ARM64_REG_X0)))
            return fn

        def c_job(tag):
            def fn(cpu, addr):
                c_log.append((tag, cpu.x[0]))
            return fn

        check_ranges = [(jq, 0x100), (out_cnt, 8), (cnt_arr, 16)]
        if worker:
            check_ranges.append((worker + 0x100, 0x20))

        r.run_both(
            0x029B6550, (jq, max_jobs, out_cnt, worker),
            tpidrro=TLS_PAGE,
            uc_stubs={PLT_GET_TLS: uc_tls, PLT_GET_CORE: uc_core, STUB_JOB1: uc_job(1), STUB_JOB2: uc_job(2)},
            c_stubs={PLT_GET_CORE: c_core, STUB_JOB1: c_job(1), STUB_JOB2: c_job(2)},
            check_mem_ranges=check_ranges,
            check_ret_x0=True,
            label=f"029b6550_case{case}",
        )
        assert uc_log == c_log, f"029b6550 case {case} job log mismatch: C={c_log} UC={uc_log}"
        passed += 1
    return passed


def test_029b7460_worker_proc(r: DifferentialRunner, rng: random.Random) -> int:
    passed = 0
    PLT_GET_TICK   = 0x0320E420
    FN_EV_SIGNAL   = 0x029A2810
    FN_EV_CLEAR    = 0x029A2820
    FN_EV_WAIT     = 0x029A27D0
    STUB_JQ_RUN    = STUB_BASE + 0x400
    STUB_JQ_NUM    = STUB_BASE + 0x440
    STUB_JQ_ISDONE = STUB_BASE + 0x480
    REAL_JQ_NUM    = 0x029B67C0

    for case in range(25):
        base = HEAP_BASE
        r.zero_both(base, 0x3000)

        worker = base + 0x000
        ring_buf = base + 0x300
        core_idx = rng.choice([0, 1, 2, 3, 4, -1])
        ring_cap = rng.choice([2, 4, 8])
        if case == 1:
            # Explicit edge-case test for head == cap wraparound branch
            n_queues = 1
            ring_head = ring_cap
        else:
            n_queues = 0 if case == 0 else rng.randint(1, min(4, ring_cap))
            ring_head = rng.randint(0, ring_cap - 1)

        r.write_both(worker + 0x104, struct.pack("<i", core_idx))
        r.write_both(worker + 0x118, struct.pack("<Q", ring_buf))
        r.write_both(worker + 0x120, struct.pack("<i", ring_cap))
        r.write_both(worker + 0x124, struct.pack("<i", ring_head))
        r.write_both(worker + 0x128, struct.pack("<i", n_queues))
        r.write_both(worker + 0x130, struct.pack("<I", 0))  # unlocked spinlock
        r.write_both(worker + 0x148, struct.pack("<I", rng.randint(0, 100)))

        jq_params = {}
        cur_h = ring_head
        for q in range(n_queues):
            jq = base + 0x500 + q * 0x200
            vt = base + 0x500 + q * 0x200 + 0x100
            use_real_num = (q % 2 == 0)
            r.write_both(vt + 0x08, struct.pack("<Q", STUB_JQ_RUN))
            r.write_both(vt + 0x10, struct.pack("<Q", REAL_JQ_NUM if use_real_num else STUB_JQ_NUM))
            r.write_both(vt + 0x18, struct.pack("<Q", STUB_JQ_ISDONE))

            r.write_both(jq, struct.pack("<Q", vt))
            mode = rng.choice([0, 1, 2, 3])
            r.write_both(jq + 0x18, struct.pack("<I", mode))
            for k in range(3):
                r.write_both(jq + 0x58 + k * 4, struct.pack("<I", rng.randint(1, 5)))
                r.write_both(jq + 0x64 + k * 4, struct.pack("<I", 0x1111 + k))
            total_jobs = rng.randint(1, 8)
            r.write_both(jq + 0x70, struct.pack("<I", rng.randint(0, 2)))
            r.write_both(jq + 0x78, struct.pack("<Q", 0x12340000 + q))
            r.write_both(jq + 0xC0, struct.pack("<I", total_jobs))

            idx = cur_h - (0 if cur_h < ring_cap else ring_cap)
            r.write_both(ring_buf + idx * 8, struct.pack("<Q", jq))
            cur_h = 0 if (cur_h + 1 >= ring_cap) else (cur_h + 1)

            # Determine multi-batch run plan for this JQ
            batches = [rng.randint(1, 3) for _ in range(rng.randint(1, 3))]
            is_done_ret = rng.choice([0, 1])
            jq_params[jq] = (batches, total_jobs, is_done_ret)

        fake_tick = 0x0000123456789ABC + case
        uc_state = {jq: 0 for jq in jq_params}
        c_state = {jq: 0 for jq in jq_params}
        uc_log, c_log = [], []

        def uc_tick(uc, addr):
            uc.reg_write(UC_ARM64_REG_X0, fake_tick)

        def c_tick(cpu, addr):
            cpu.x[0] = fake_tick

        def uc_ev(tag):
            def fn(uc, addr):
                uc_log.append((tag, uc.reg_read(UC_ARM64_REG_X0)))
            return fn

        def c_ev(tag):
            def fn(cpu, addr):
                c_log.append((tag, cpu.x[0]))
            return fn

        def uc_run(uc, addr):
            jq = uc.reg_read(UC_ARM64_REG_X0)
            batch = uc.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF
            out_va = uc.reg_read(UC_ARM64_REG_X2)
            wk = uc.reg_read(UC_ARM64_REG_X3)
            batches, _, _ = jq_params[jq]
            step = uc_state[jq]
            uc_state[jq] = step + 1
            ran = batches[step]
            uc.mem_write(out_va, struct.pack("<I", ran))
            done = 1 if (step + 1 >= len(batches)) else 0
            uc_log.append(("run", jq, batch, wk, ran, done))
            uc.reg_write(UC_ARM64_REG_X0, done)

        def c_run(cpu, addr):
            jq = cpu.x[0]
            batch = cpu.x[1] & 0xFFFFFFFF
            out_va = cpu.x[2]
            wk = cpu.x[3]
            batches, _, _ = jq_params[jq]
            step = c_state[jq]
            c_state[jq] = step + 1
            ran = batches[step]
            ctypes.memmove(r.c_arena_ptr + out_va, struct.pack("<I", ran), 4)
            done = 1 if (step + 1 >= len(batches)) else 0
            c_log.append(("run", jq, batch, wk, ran, done))
            cpu.x[0] = done

        def uc_num(uc, addr):
            jq = uc.reg_read(UC_ARM64_REG_X0)
            uc_log.append(("num", jq))
            uc.reg_write(UC_ARM64_REG_X0, jq_params[jq][1])

        def c_num(cpu, addr):
            jq = cpu.x[0]
            c_log.append(("num", jq))
            cpu.x[0] = jq_params[jq][1]

        def uc_isdone(uc, addr):
            jq = uc.reg_read(UC_ARM64_REG_X0)
            ret = jq_params[jq][2]
            uc_log.append(("isdone", jq, ret))
            uc.reg_write(UC_ARM64_REG_X0, ret)

        def c_isdone(cpu, addr):
            jq = cpu.x[0]
            ret = jq_params[jq][2]
            c_log.append(("isdone", jq, ret))
            cpu.x[0] = ret

        r.run_both(
            0x029B7460, (worker,),
            uc_stubs={
                PLT_GET_TICK: uc_tick,
                FN_EV_SIGNAL: uc_ev("ev_sig"),
                FN_EV_CLEAR: uc_ev("ev_clr"),
                FN_EV_WAIT: uc_ev("ev_wait"),
                STUB_JQ_RUN: uc_run,
                STUB_JQ_NUM: uc_num,
                STUB_JQ_ISDONE: uc_isdone,
            },
            c_stubs={
                PLT_GET_TICK: c_tick,
                FN_EV_SIGNAL: c_ev("ev_sig"),
                FN_EV_CLEAR: c_ev("ev_clr"),
                FN_EV_WAIT: c_ev("ev_wait"),
                STUB_JQ_RUN: c_run,
                STUB_JQ_NUM: c_num,
                STUB_JQ_ISDONE: c_isdone,
            },
            check_mem_ranges=[(worker, 0x200), (base + 0x500, n_queues * 0x200)],
            label=f"029b7460_case{case}_core{core_idx}_nq{n_queues}",
        )
        assert uc_log == c_log, f"029b7460 case {case} call log mismatch:\n  C ={c_log}\n  UC={uc_log}"
        passed += 1
    return passed


def build_method_tree(r: DifferentialRunner, base: int, rng: random.Random, stub_fn: int):
    """Build a randomized multi-level MethodTreeNode hierarchy."""
    r.zero_both(base, 0x3000)
    vtbl_real = base + 0x000
    vtbl_empty = base + 0x010
    r.write_both(vtbl_real, struct.pack("<Q", stub_fn))
    r.write_both(vtbl_empty, struct.pack("<Q", EMPTY_VIRT))

    n_nodes = rng.randint(1, 12)
    nodes = [base + 0x100 + i * 0x100 for i in range(n_nodes)]
    # Attach each node[i] (i >= 1) as child of some earlier node[parent]
    children = [[] for _ in range(n_nodes)]
    for i in range(1, n_nodes):
        p = rng.randint(0, i - 1)
        children[p].append(i)

    for i, nd in enumerate(nodes):
        pause_flag = rng.choice([0, 0, 0, 1, 2, 3])
        r.write_both(nd + 0x84, struct.pack("<B", pause_flag))
        vt = vtbl_empty if (rng.random() < 0.35) else vtbl_real
        r.write_both(nd + 0x58, struct.pack("<Q", vt))
        # Each node's TreeNode link is stored at nd + 0x00 (with owner ptr at link + 0x20 = nd)
        r.write_both(nd + 0x20, struct.pack("<Q", nd))

    for p, ch_list in enumerate(children):
        if ch_list:
            # parent->child_list_node (+0x28) points to first child's link (child + 0x00)
            r.write_both(nodes[p] + 0x28, struct.pack("<Q", nodes[ch_list[0]]))
            for j in range(len(ch_list) - 1):
                # child->next_sibling_link (+0x30) points to next child's link
                r.write_both(nodes[ch_list[j]] + 0x30, struct.pack("<Q", nodes[ch_list[j + 1]]))
    return nodes[0], nodes


def test_0297a220_and_0297a1d0_method_tree(r: DifferentialRunner, rng: random.Random) -> tuple[int, int]:
    p_rec = 0
    p_call = 0
    STUB_DLG  = STUB_BASE + 0x500
    FN_CS_LCK = 0x029A25A0
    FN_CS_ULK = 0x029A25C0

    # 1) Test 0x0297a220 callRec directly
    for case in range(25):
        root, nodes = build_method_tree(r, HEAP_BASE, rng, STUB_DLG)
        # Optionally have root's delegate dynamically pause its own children!
        dyn_pause = (case % 5 == 0)
        uc_log, c_log = [], []

        def uc_dlg(uc, addr):
            dlg = uc.reg_read(UC_ARM64_REG_X0)
            uc_log.append(("dlg", dlg))
            if dyn_pause and dlg == root + 0x58:
                uc.mem_write(root + 0x84, struct.pack("<B", 2))

        def c_dlg(cpu, addr):
            dlg = cpu.x[0]
            c_log.append(("dlg", dlg))
            if dyn_pause and dlg == root + 0x58:
                ctypes.memmove(r.c_arena_ptr + root + 0x84, struct.pack("<B", 2), 1)

        r.run_both(
            0x0297A220, (root,),
            uc_stubs={STUB_DLG: uc_dlg},
            c_stubs={STUB_DLG: c_dlg},
            check_mem_ranges=[(HEAP_BASE, 0x100 + len(nodes) * 0x100)],
            label=f"0297a220_case{case}",
        )
        assert uc_log == c_log, f"0297a220 case {case} mismatch: C={c_log} UC={uc_log}"
        p_rec += 1

    # 2) Test 0x0297a1d0 call (with NULL CS, non-NULL CS, and delegate modifying CS ptr)
    for case in range(25):
        root, nodes = build_method_tree(r, HEAP_BASE, rng, STUB_DLG)
        cs_va = 0 if (case % 3 == 0) else (HEAP_BASE + 0x2800)
        r.write_both(root + 0x78, struct.pack("<Q", cs_va))
        uc_log, c_log = [], []

        def uc_dlg2(uc, addr):
            uc_log.append(("dlg", uc.reg_read(UC_ARM64_REG_X0)))

        def c_dlg2(cpu, addr):
            c_log.append(("dlg", cpu.x[0]))

        r.run_both(
            0x0297A1D0, (root,),
            uc_stubs={
                STUB_DLG: uc_dlg2,
                FN_CS_LCK: lambda uc, a: uc_log.append(("lock", uc.reg_read(UC_ARM64_REG_X0))),
                FN_CS_ULK: lambda uc, a: uc_log.append(("unlock", uc.reg_read(UC_ARM64_REG_X0))),
            },
            c_stubs={
                STUB_DLG: c_dlg2,
                FN_CS_LCK: lambda cpu, a: c_log.append(("lock", cpu.x[0])),
                FN_CS_ULK: lambda cpu, a: c_log.append(("unlock", cpu.x[0])),
            },
            check_mem_ranges=[(HEAP_BASE, 0x100 + len(nodes) * 0x100)],
            label=f"0297a1d0_case{case}",
        )
        assert uc_log == c_log, f"0297a1d0 case {case} mismatch: C={c_log} UC={uc_log}"
        p_call += 1

    return p_rec, p_call


def test_02a26100_render_step_execute(r: DifferentialRunner, rng: random.Random) -> int:
    passed = 0
    STUB_PRE    = STUB_BASE + 0x600
    STUB_PRE_M  = STUB_BASE + 0x640
    STUB_DLG    = STUB_BASE + 0x680
    STUB_POST_M = STUB_BASE + 0x6C0
    STUB_POST   = STUB_BASE + 0x700

    for case in range(30):
        base = HEAP_BASE
        r.zero_both(base, 0x6000)

        self_va = base + 0x000
        info_va = base + 0x100
        vtbl_va = base + 0x180
        buf_arr = base + 0x300
        dm_arr  = base + 0x3000

        buf_cap = rng.choice([1, 2, 3])
        ctx_idx = rng.choice([0, 1, 2, 3, -1])  # tests both in-bounds and clamped-to-0!
        r.write_both(info_va, struct.pack("<i", ctx_idx))
        r.write_both(self_va, struct.pack("<Q", vtbl_va))
        r.write_both(self_va + 0xB0, struct.pack("<I", buf_cap))
        r.write_both(self_va + 0xB8, struct.pack("<Q", buf_arr))

        # Mix real hooks and 0x010019c0 empty virtuals
        r.write_both(vtbl_va + 0x50, struct.pack("<Q", rng.choice([STUB_PRE, EMPTY_VIRT])))
        r.write_both(vtbl_va + 0x58, struct.pack("<Q", rng.choice([STUB_PRE_M, EMPTY_VIRT])))
        r.write_both(vtbl_va + 0x60, struct.pack("<Q", rng.choice([STUB_POST_M, EMPTY_VIRT])))
        r.write_both(vtbl_va + 0x68, struct.pack("<Q", rng.choice([STUB_POST, EMPTY_VIRT])))

        sel_idx = ctx_idx if (0 <= ctx_idx < buf_cap) else 0
        step_buf = buf_arr + sel_idx * 0x820
        enabled = 0 if case == 0 else (1 if case == 1 else rng.choice([0, 1, 1, 1]))
        n_dm = 0 if case == 1 else rng.randint(0, 6)
        r.write_both(step_buf + 0x818, struct.pack("<B", enabled))
        r.write_both(step_buf + 0x08, struct.pack("<I", n_dm))
        r.write_both(step_buf + 0x10, struct.pack("<Q", dm_arr))

        dm_vtbl_real = base + 0x200
        dm_vtbl_empty = base + 0x210
        r.write_both(dm_vtbl_real, struct.pack("<Q", STUB_DLG))
        r.write_both(dm_vtbl_empty, struct.pack("<Q", EMPTY_VIRT))

        for i in range(n_dm):
            dm = base + 0x3400 + i * 0x80
            r.write_both(dm_arr + i * 8, struct.pack("<Q", dm))
            r.write_both(dm + 0x38, struct.pack("<B", rng.choice([0, 1, 3])))
            # Note: +0x3c is 4-byte aligned (tests unaligned 64-bit load!)
            r.write_both(dm + 0x3C, struct.pack("<Q", rng.choice([dm_vtbl_real, dm_vtbl_empty])))

        uc_log, c_log = [], []

        def mk_uc(tag, nargs):
            regs = [UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2][:nargs]
            def fn(uc, addr):
                uc_log.append((tag,) + tuple(uc.reg_read(rg) for rg in regs))
            return fn

        def mk_c(tag, nargs):
            def fn(cpu, addr):
                c_log.append((tag,) + tuple(cpu.x[k] for k in range(nargs)))
            return fn

        r.run_both(
            0x02A26100, (self_va, info_va),
            uc_stubs={
                STUB_PRE: mk_uc("pre", 2),
                STUB_PRE_M: mk_uc("pre_m", 3),
                STUB_DLG: mk_uc("dlg", 2),
                STUB_POST_M: mk_uc("post_m", 3),
                STUB_POST: mk_uc("post", 2),
            },
            c_stubs={
                STUB_PRE: mk_c("pre", 2),
                STUB_PRE_M: mk_c("pre_m", 3),
                STUB_DLG: mk_c("dlg", 2),
                STUB_POST_M: mk_c("post_m", 3),
                STUB_POST: mk_c("post", 2),
            },
            check_mem_ranges=[(base, 0x400)],
            label=f"02a26100_case{case}",
        )
        assert uc_log == c_log, f"02a26100 case {case} mismatch:\n  C ={c_log}\n  UC={uc_log}"
        passed += 1
    return passed


def test_02f06900_state_machine_execute(r: DifferentialRunner, rng: random.Random) -> int:
    passed = 0
    STUB_ENTER = STUB_BASE + 0x800
    STUB_EXEC  = STUB_BASE + 0x840

    # Cover every possible path through lp::Utl::StateMachine::execute!
    scenarios = [
        # (cur, has_next, next_st, null_vtbl, empty_enter, empty_exec, enter_action, exec_sets_changed)
        (0, 0, -1, False, False, False, "none", False),
        (1, 0, -1, False, False, False, "none", True),       # exec sets changed -> no step inc!
        (2, 0, -1, True,  False, False, "none", False),      # null vtbl -> inc step
        (1, 0, -1, False, False, True,  "none", False),      # empty virtual exec -> skip & inc step
        (9, 0, -1, False, False, False, "none", False),      # out-of-bounds cur -> clamp to slot 0
        (-1, 0, 1, False, False, False, "none", False),      # cur=-1, has_next=0
        (-1, 1, -1, False, False, False, "none", False),     # cur=-1, has_next=1, next=-1
        (-1, 1, 2, False, False, False, "none", False),      # cur=-1 -> enter(2) -> exec(2) -> inc
        (-1, 1, 2, False, False, False, "none", True),       # cur=-1 -> enter(2) -> exec(2) sets changed!
        (-1, 1, 2, False, True,  False, "none", False),      # cur=-1 -> empty enter -> exec(2)
        (-1, 1, 2, False, False, True,  "none", False),      # cur=-1 -> enter(2) -> empty exec
        (-1, 1, 2, True,  False, False, "none", False),      # cur=-1 -> null vtbl -> falls to L_02f0691c -> inc
        (-1, 1, 1, False, False, False, "set_neg1", False),  # enter sets cur=-1 -> skips exec, inc step!
        (-1, 1, 1, False, False, False, "set_st3",  False),  # enter changes cur to 3 -> runs exec(3)!
        (-1, 1, 7, False, False, False, "none", False),      # next out-of-bounds -> clamps to slot 0
    ]
    # Add 15 more randomized cases
    for _ in range(15):
        scenarios.append((
            rng.choice([-1, 0, 1, 2, 3, 5]),
            rng.choice([0, 1]),
            rng.choice([-1, 0, 1, 2, 3, 5]),
            rng.random() < 0.15,
            rng.random() < 0.25,
            rng.random() < 0.25,
            rng.choice(["none", "none", "set_neg1", "set_st3"]),
            rng.choice([False, True]),
        ))

    for idx, (cur, has_next, next_st, null_vtbl, empty_enter, empty_exec, enter_act, exec_changed) in enumerate(scenarios):
        base = HEAP_BASE
        r.zero_both(base, 0x1000)

        sm = base + 0x000
        arr = base + 0x100
        vtbl = base + 0x400
        cap = 4

        r.write_both(sm + 0x08, struct.pack("<i", cur))
        r.write_both(sm + 0x0C, struct.pack("<I", 10 + idx))
        r.write_both(sm + 0x10, struct.pack("<I", 0x55555555))
        r.write_both(sm + 0x14, struct.pack("<I", 0x66666666))
        r.write_both(sm + 0x18, struct.pack("<i", next_st))
        r.write_both(sm + 0x20, struct.pack("<B", has_next))
        r.write_both(sm + 0x21, struct.pack("<B", 0xAB))
        r.write_both(sm + 0x28, struct.pack("<I", cap))
        r.write_both(sm + 0x30, struct.pack("<Q", arr))

        r.write_both(vtbl + 0x00, struct.pack("<Q", EMPTY_VIRT if empty_enter else STUB_ENTER))
        r.write_both(vtbl + 0x08, struct.pack("<Q", EMPTY_VIRT if empty_exec else STUB_EXEC))

        for s in range(cap):
            r.write_both(arr + s * 64, struct.pack("<Q", 0 if null_vtbl else vtbl))

        uc_log, c_log = [], []

        def uc_enter(uc, addr):
            obj = uc.reg_read(UC_ARM64_REG_X0)
            flag21 = uc.mem_read(sm + 0x21, 1)[0]
            uc_log.append(("enter", obj, flag21))
            if enter_act == "set_neg1":
                uc.mem_write(sm + 0x08, struct.pack("<i", -1))
            elif enter_act == "set_st3":
                uc.mem_write(sm + 0x08, struct.pack("<i", 3))

        def c_enter(cpu, addr):
            obj = cpu.x[0]
            flag21 = r.read_c(sm + 0x21, 1)[0]
            c_log.append(("enter", obj, flag21))
            if enter_act == "set_neg1":
                ctypes.memmove(r.c_arena_ptr + sm + 0x08, struct.pack("<i", -1), 4)
            elif enter_act == "set_st3":
                ctypes.memmove(r.c_arena_ptr + sm + 0x08, struct.pack("<i", 3), 4)

        def uc_exec(uc, addr):
            obj = uc.reg_read(UC_ARM64_REG_X0)
            flag21 = uc.mem_read(sm + 0x21, 1)[0]
            uc_log.append(("exec", obj, flag21))
            if exec_changed:
                uc.mem_write(sm + 0x21, struct.pack("<B", 1))

        def c_exec(cpu, addr):
            obj = cpu.x[0]
            flag21 = r.read_c(sm + 0x21, 1)[0]
            c_log.append(("exec", obj, flag21))
            if exec_changed:
                ctypes.memmove(r.c_arena_ptr + sm + 0x21, struct.pack("<B", 1), 1)

        r.run_both(
            0x02F06900, (sm,),
            uc_stubs={STUB_ENTER: uc_enter, STUB_EXEC: uc_exec},
            c_stubs={STUB_ENTER: c_enter, STUB_EXEC: c_exec},
            check_mem_ranges=[(sm, 0x40)],
            label=f"02f06900_idx{idx}",
        )
        assert uc_log == c_log, f"02f06900 idx {idx} mismatch:\n  C ={c_log}\n  UC={uc_log}"
        passed += 1
    return passed


def test_029a3970_thread_run(r: DifferentialRunner, rng: random.Random) -> int:
    """Wave J P1.4c: 0-ULP differential test for 0x029a3970 (sead::Thread::run_)."""
    passed = 0
    PLT_SET_TLS = 0x0320EFE0
    FN_MQ_POP   = 0x029A2900
    STUB_CALC1  = STUB_BASE + 0x900
    STUB_CALC2  = STUB_BASE + 0x940

    slot_ptr = struct.unpack("<Q", r.read_c(0x042D2B68, 8))[0]

    scenarios = [
        # (quit_msg, msgs, block_type, mutate_block, mutate_quit, vfn)
        (0xFFFFFFFF, [0xFFFFFFFF], 1, False, False, STUB_CALC1),
        (0,          [1, 0], 1, False, False, STUB_CALC1),
        (0xDEAD,     [1, 2, 3, 0xDEAD], 0, False, False, STUB_CALC1),
        (99,         [1, 1, 7, 99], 1, True, False, STUB_CALC2),
        (55,         [10, 20, 77], 1, False, True, STUB_CALC1),  # callback mutates quit_msg to 77
    ]
    for _ in range(15):
        qm = rng.choice([0, 0xFFFFFFFF, 0x12345678, 0x7FFFFFFF])
        n_m = rng.randint(0, 5)
        msgs = []
        for _k in range(n_m):
            mval = rng.choice([1, 2, 3, 0x100, 0xABCDEF01])
            if mval != qm:
                msgs.append(mval)
        msgs.append(qm)
        scenarios.append((
            qm, msgs, rng.choice([0, 1]), rng.random() < 0.3, False,
            rng.choice([STUB_CALC1, STUB_CALC2]),
        ))

    for idx, (quit_msg, msgs, block_type, mutate_block, mutate_quit, vfn) in enumerate(scenarios):
        base = HEAP_BASE
        r.zero_both(base, 0x1000)

        thr  = base + 0x000
        vtbl = base + 0x400
        tls_slot = rng.randint(0, 31)
        r.write_both(slot_ptr, struct.pack("<I", tls_slot))

        r.write_both(vtbl + 0x88, struct.pack("<Q", vfn))
        r.write_both(thr + 0x00, struct.pack("<Q", vtbl))
        r.write_both(thr + 0xB8, struct.pack("<I", block_type))
        r.write_both(thr + 0xC0, struct.pack("<Q", quit_msg))
        r.write_both(thr + 0xD4, struct.pack("<I", 0xCAFE0000 + idx))

        uc_log, c_log = [], []
        uc_idx = [0]
        c_idx  = [0]

        def uc_set_tls(uc, addr):
            uc_log.append(("set_tls", uc.reg_read(UC_ARM64_REG_X0) & 0xFFFFFFFF, uc.reg_read(UC_ARM64_REG_X1)))

        def c_set_tls(cpu, addr):
            c_log.append(("set_tls", cpu.x[0] & 0xFFFFFFFF, cpu.x[1]))

        def uc_mq_pop(uc, addr):
            uc_log.append(("pop", uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1) & 0xFFFFFFFF))
            mv = msgs[uc_idx[0]]
            uc_idx[0] += 1
            uc.reg_write(UC_ARM64_REG_X0, mv)

        def c_mq_pop(cpu, addr):
            c_log.append(("pop", cpu.x[0], cpu.x[1] & 0xFFFFFFFF))
            mv = msgs[c_idx[0]]
            c_idx[0] += 1
            cpu.x[0] = mv

        def mk_uc_calc(tag):
            def fn(uc, addr):
                uc_log.append((tag, uc.reg_read(UC_ARM64_REG_X0), uc.reg_read(UC_ARM64_REG_X1)))
                if mutate_block:
                    uc.mem_write(thr + 0xB8, struct.pack("<I", 0))
                if mutate_quit and uc_idx[0] == 2:
                    uc.mem_write(thr + 0xC0, struct.pack("<Q", 77))
            return fn

        def mk_c_calc(tag):
            def fn(cpu, addr):
                c_log.append((tag, cpu.x[0], cpu.x[1]))
                if mutate_block:
                    ctypes.memmove(r.c_arena_ptr + thr + 0xB8, struct.pack("<I", 0), 4)
                if mutate_quit and c_idx[0] == 2:
                    ctypes.memmove(r.c_arena_ptr + thr + 0xC0, struct.pack("<Q", 77), 8)
            return fn

        r.run_both(
            0x029A3970, (thr,),
            uc_stubs={
                PLT_SET_TLS: uc_set_tls,
                FN_MQ_POP:   uc_mq_pop,
                STUB_CALC1:  mk_uc_calc("c1"),
                STUB_CALC2:  mk_uc_calc("c2"),
            },
            c_stubs={
                PLT_SET_TLS: c_set_tls,
                FN_MQ_POP:   c_mq_pop,
                STUB_CALC1:  mk_c_calc("c1"),
                STUB_CALC2:  mk_c_calc("c2"),
            },
            check_mem_ranges=[(thr, 0x100)],
            label=f"029a3970_idx{idx}",
        )
        assert uc_log == c_log, f"029a3970 idx {idx} mismatch:\n  C ={c_log}\n  UC={uc_log}"
        passed += 1
    return passed


SMP_T10_HARNESS_C = r"""
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cpu.h"
#include "guest_mem.h"
#include "acnh_perf_hooks.h"
#include "game_hot_hle_t10.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

AcnhPhaseTimers g_acnh_phase_timers;

extern void acnh_p1_prof_begin(const Cpu *c);
extern void acnh_p1_prof_end(uint64_t p1_total_ns);
extern void hle_game_029a3970(Cpu *c);

static pthread_mutex_t g_atom_locks[64];
static pthread_mutex_t g_ev_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_ev_cv  = PTHREAD_COND_INITIALIZER;
static pthread_once_t  g_atom_once = PTHREAD_ONCE_INIT;
static void init_atom_locks(void) {
    for (int i = 0; i < 64; i++) pthread_mutex_init(&g_atom_locks[i], NULL);
}

static void lock_b(uint64_t a)   { pthread_once(&g_atom_once, init_atom_locks); pthread_mutex_lock(&g_atom_locks[((uint32_t)a >> 3) & 63u]); }
static void unlock_b(uint64_t a) { pthread_mutex_unlock(&g_atom_locks[((uint32_t)a >> 3) & 63u]); }

uint64_t ldx32(Cpu *c, uint64_t a) {
    lock_b(a);
    uint32_t v = le_ld32(c->mem + (uint32_t)a);
    unlock_b(a);
    c->excl_addr = a;
    c->excl_val  = v;
    return v;
}
uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) {
    if (c->excl_addr != a) return 1u;
    c->excl_addr = ~0ull;
    lock_b(a);
    uint32_t fail = 1u;
    if (le_ld32(c->mem + (uint32_t)a) == (uint32_t)c->excl_val) {
        le_st32(c->mem + (uint32_t)a, (uint32_t)v);
        fail = 0u;
    }
    unlock_b(a);
    return fail;
}
void stl32(Cpu *c, uint64_t a, uint64_t v) {
    lock_b(a);
    le_st32(c->mem + (uint32_t)a, (uint32_t)v);
    unlock_b(a);
}

#include "kernel.h"
#include "wiiu_platform.h"

struct WiiuMutex { pthread_mutex_t m; };
struct WiiuCond  { pthread_cond_t  c; };
static pthread_mutex_t g_alocks[64];
static pthread_once_t  g_alocks_once = PTHREAD_ONCE_INIT;
static void init_alocks(void) {
    for (int i = 0; i < 64; i++) pthread_mutex_init(&g_alocks[i], NULL);
}
void wiiu_atomic_lock(uint32_t b)   { pthread_once(&g_alocks_once, init_alocks); pthread_mutex_lock(&g_alocks[b & 63u]); }
void wiiu_atomic_unlock(uint32_t b) { pthread_mutex_unlock(&g_alocks[b & 63u]); }
WiiuMutex *wiiu_mutex_create(void) {
    WiiuMutex *m = (WiiuMutex *)calloc(1, sizeof(WiiuMutex));
    pthread_mutex_init(&m->m, NULL);
    return m;
}
void wiiu_mutex_lock(WiiuMutex *m)   { pthread_mutex_lock(&m->m); }
void wiiu_mutex_unlock(WiiuMutex *m) { pthread_mutex_unlock(&m->m); }
WiiuCond *wiiu_cond_create(void) {
    WiiuCond *cv = (WiiuCond *)calloc(1, sizeof(WiiuCond));
    pthread_cond_init(&cv->c, NULL);
    return cv;
}
void wiiu_cond_signal(WiiuCond *cv)    { pthread_cond_signal(&cv->c); }
void wiiu_cond_broadcast(WiiuCond *cv) { pthread_cond_broadcast(&cv->c); }
bool wiiu_cond_timedwait_ns(WiiuCond *cv, WiiuMutex *m, uint64_t ns) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t tot = (uint64_t)ts.tv_nsec + ns;
    ts.tv_sec  += (time_t)(tot / 1000000000ull);
    ts.tv_nsec  = (long)(tot % 1000000000ull);
    return pthread_cond_timedwait(&cv->c, &m->m, &ts) == 0;
}
KThread *kernel_current_thread(void) { return NULL; }

uint64_t wiiu_time_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
uint64_t rt_ticks(void)          { return wiiu_time_ns(); }
uint32_t rt_current_core(Cpu *c) { return (uint32_t)c->x[28]; }
volatile uint32_t g_gx2_replaying = 0u;
volatile uint32_t g_audren_active = 0u;
static volatile int s_fake_raw_core = 2;
int wiiu_current_core(void)      { return s_fake_raw_core; }
void hle_override(uint64_t pc, void (*fn)(Cpu *), const char *name) { (void)pc; (void)fn; (void)name; }
const char *hle_name_at(uint64_t pc) { (void)pc; return NULL; }
static uint32_t s_p1_log_count = 0u;
void wiiu_log(const char *fmt, ...) {
    if (fmt && strncmp(fmt, "[p1prof]", 8) == 0) s_p1_log_count++;
}

void hle_sead_cs_lock(Cpu *c)   { (void)c; }
void hle_sead_cs_unlock(Cpu *c) { (void)c; }

void hle_nn_os_clear_light_event(Cpu *c) {
    uint32_t ev = (uint32_t)c->x[0];
    pthread_mutex_lock(&g_ev_mtx);
    if (le_ld32(c->mem + ev) == 2u) le_st32(c->mem + ev, 0u);
    pthread_mutex_unlock(&g_ev_mtx);
}
void hle_nn_os_signal_light_event(Cpu *c) {
    uint32_t ev = (uint32_t)c->x[0];
    pthread_mutex_lock(&g_ev_mtx);
    le_st32(c->mem + ev, 2u);
    pthread_cond_broadcast(&g_ev_cv);
    pthread_mutex_unlock(&g_ev_mtx);
}
void hle_nn_os_wait_light_event(Cpu *c) {
    uint32_t ev = (uint32_t)c->x[0];
    pthread_mutex_lock(&g_ev_mtx);
    while (le_ld32(c->mem + ev) != 2u) {
        pthread_cond_wait(&g_ev_cv, &g_ev_mtx);
    }
    pthread_mutex_unlock(&g_ev_mtx);
}

#define MAX_SMP_JOBS 256
static uint8_t s_arena[0x06600000];
static volatile uint32_t s_job_runs[MAX_SMP_JOBS];
static volatile uint32_t s_core_runs[3];
static uint32_t s_job_base_va = 0x06420000u;

static uint32_t s_top5_hits[5];
static uint32_t s_rt_dispatch_hits = 0u;
static uint32_t s_custom_calc_hits = 0u;

void hle_game_02a29050(Cpu *c) { (void)c; s_top5_hits[0]++; }
void hle_game_02af3540(Cpu *c) { (void)c; s_top5_hits[1]++; }
void hle_game_02b4f1a0(Cpu *c) { (void)c; s_top5_hits[2]++; }
void hle_game_02afa720(Cpu *c) { (void)c; s_top5_hits[3]++; }
void hle_game_02c6fea0(Cpu *c) { (void)c; s_top5_hits[4]++; }

static uint32_t s_wl_comp_hits[12];
static uint32_t s_wl_02ab4980_hits = 0u;
static uint64_t s_wl_02ab4980_last_x0 = 0ull;
static uint64_t s_wl_02ab4980_last_x1 = 0ull;
void hle_game_01da95d0(Cpu *c) { (void)c; s_wl_comp_hits[0]++; }
void hle_game_01da9f40(Cpu *c) { (void)c; s_wl_comp_hits[1]++; }
void hle_game_01dbd580(Cpu *c) { (void)c; s_wl_comp_hits[2]++; }
void hle_game_01bec4b0(Cpu *c) { (void)c; s_wl_comp_hits[3]++; }
void hle_game_01bec630(Cpu *c) { (void)c; s_wl_comp_hits[4]++; }
void hle_game_010827a0(Cpu *c) { (void)c; s_wl_comp_hits[5]++; }
void hle_game_01116d90(Cpu *c) { (void)c; s_wl_comp_hits[6]++; }
void hle_game_015fce60(Cpu *c) { (void)c; s_wl_comp_hits[7]++; }
void hle_game_0149e6a0(Cpu *c) { (void)c; s_wl_comp_hits[8]++; }
void hle_game_0149f6e0(Cpu *c) { (void)c; s_wl_comp_hits[9]++; }
void hle_game_01885a70(Cpu *c) { (void)c; s_wl_comp_hits[10]++; }
void hle_game_01885b50(Cpu *c) { (void)c; s_wl_comp_hits[11]++; }
void hle_game_02ab4980(Cpu *c) { s_wl_02ab4980_hits++; s_wl_02ab4980_last_x0 = c->x[0]; s_wl_02ab4980_last_x1 = c->x[1]; }

static uint64_t s_mq_msgs[16];
static uint32_t s_mq_pos = 0u;
static uint32_t s_mq_pop_hits = 0u;
void hle_sead_mq_pop(Cpu *c) {
    s_mq_pop_hits++;
    c->x[0] = s_mq_msgs[s_mq_pos++];
}

void rt_dispatch(Cpu *c) {
    if (c->pc == 0x00810300ull) {
        uint32_t job = (uint32_t)c->x[0];
        uint32_t idx = (job - s_job_base_va) / 0x40u;
        uint32_t cid = (uint32_t)c->x[28];
        for (volatile int s = 0; s < 6000; s++) {}
        if (idx < MAX_SMP_JOBS) __atomic_fetch_add(&s_job_runs[idx], 1u, __ATOMIC_RELAXED);
        if (cid < 3u) __atomic_fetch_add(&s_core_runs[cid], 1u, __ATOMIC_RELAXED);
    } else if (c->pc == 0x00810500ull) {
        s_custom_calc_hits++;
    } else {
        s_rt_dispatch_hits++;
    }
}

typedef struct JqThrArg {
    Cpu      cpu;
    uint32_t worker_va;
} JqThrArg;

static void *jq_thr_fn(void *arg) {
    JqThrArg *a = (JqThrArg *)arg;
    a->cpu.x[0] = (uint64_t)a->worker_va;
    hle_game_029b7460(&a->cpu);
    return NULL;
}

int test_run_jq_smp(uint32_t total_jobs, uint32_t max_jobs,
                    uint32_t *out_c0, uint32_t *out_c1, uint32_t *out_c2,
                    uint32_t *out_jq_done, uint32_t *out_jq_cur) {
    g_guest_base = s_arena;
    uint32_t jq       = 0x06400000u;
    uint32_t jq_vtbl  = 0x06400200u;
    uint32_t cnt_arr  = 0x06400400u;
    uint32_t job_arr  = 0x06401000u;
    uint32_t job_vtbl = 0x06400300u;
    uint32_t slot_va  = 0x06400500u;

    memset(s_arena + jq, 0, 0x30000u);
    le_st64(s_arena + 0x042d2198u, (uint64_t)slot_va);
    le_st32(s_arena + slot_va, 2u);

    le_st64(s_arena + jq_vtbl + 0x08u, 0x029b6550ull);
    le_st64(s_arena + jq_vtbl + 0x10u, 0x029b67c0ull);
    le_st64(s_arena + jq_vtbl + 0x18u, 0x0104ad50ull);
    le_st64(s_arena + job_vtbl + 0x10u, 0x00810300ull);

    le_st64(s_arena + jq, (uint64_t)jq_vtbl);
    le_st32(s_arena + jq + 0x18u, 2u); // sync mode 2
    le_st32(s_arena + jq + 0x1cu, 0u); // unlocked spinlock
    le_st32(s_arena + jq + 0x58u, max_jobs);
    le_st32(s_arena + jq + 0x5cu, max_jobs);
    le_st32(s_arena + jq + 0x60u, max_jobs);
    le_st32(s_arena + jq + 0x64u, 1u);
    le_st32(s_arena + jq + 0x68u, 1u);
    le_st32(s_arena + jq + 0x6cu, 1u);
    le_st32(s_arena + jq + 0x70u, 0u);
    le_st32(s_arena + jq + 0x90u, 3u);
    le_st64(s_arena + jq + 0x98u, (uint64_t)cnt_arr);
    le_st32(s_arena + jq + 0xb0u, total_jobs ? total_jobs : 1u);
    le_st64(s_arena + jq + 0xb8u, (uint64_t)job_arr);
    le_st32(s_arena + jq + 0xc0u, total_jobs);
    le_st32(s_arena + jq + 0xc4u, 0u);

    for (uint32_t i = 0u; i < total_jobs; i++) {
        uint32_t jva = s_job_base_va + i * 0x40u;
        le_st64(s_arena + jva, (uint64_t)job_vtbl);
        le_st64(s_arena + job_arr + i * 8u, (uint64_t)jva);
    }

    memset((void *)s_job_runs, 0, sizeof(s_job_runs));
    memset((void *)s_core_runs, 0, sizeof(s_core_runs));

    JqThrArg args[3];
    pthread_t thrs[3];
    for (uint32_t k = 0u; k < 3u; k++) {
        uint32_t w   = 0x06410000u + k * 0x400u;
        uint32_t rb  = w + 0x200u;
        uint32_t tls = 0x04b40000u + k * 0x1000u;
        uint32_t tp  = tls + 0x400u;
        memset(s_arena + tls, 0, 0x1000u);
        le_st64(s_arena + tls + 0x1f8u, (uint64_t)tp);
        le_st64(s_arena + tp + 0x80u + 2u * 8u, (uint64_t)(k + 1u));

        le_st32(s_arena + w + 0x104u, k);
        le_st64(s_arena + w + 0x118u, (uint64_t)rb);
        le_st32(s_arena + w + 0x120u, 4u);
        le_st32(s_arena + w + 0x124u, 0u);
        le_st32(s_arena + w + 0x128u, 1u);
        le_st32(s_arena + w + 0x130u, 0u);
        le_st64(s_arena + rb, (uint64_t)jq);

        memset(&args[k], 0, sizeof(args[k]));
        args[k].cpu.mem     = s_arena;
        args[k].cpu.sp      = 0x06308000ull + (uint64_t)k * 0x4000ull;
        args[k].cpu.tpidrro = (uint64_t)tls;
        args[k].cpu.x[28]   = (uint64_t)k;
        args[k].worker_va   = w;
    }

    g_acnh_phase_timers.main_cpu = &args[0].cpu;
    for (uint32_t k = 0u; k < 3u; k++) {
        pthread_create(&thrs[k], NULL, jq_thr_fn, &args[k]);
    }
    for (uint32_t k = 0u; k < 3u; k++) {
        pthread_join(thrs[k], NULL);
    }

    for (uint32_t i = 0u; i < total_jobs; i++) {
        if (s_job_runs[i] != 1u) return -((int)(i + 1u));
    }
    *out_c0 = s_core_runs[0];
    *out_c1 = s_core_runs[1];
    *out_c2 = s_core_runs[2];
    *out_jq_done = le_ld32(s_arena + jq + 0x70u);
    *out_jq_cur  = le_ld32(s_arena + jq + 0xc4u);
    return 0;
}

uint32_t test_p1_prof_smoke(void) {
    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = s_arena;
    uint32_t list_va = 0x06430000u;
    uint32_t dlg_va  = 0x06430100u;
    uint32_t vt_va   = 0x06430200u;
    memset(s_arena + list_va, 0, 0x300u);
    le_st64(s_arena + vt_va, 0x00810300ull);
    le_st64(s_arena + dlg_va, (uint64_t)vt_va);
    le_st32(s_arena + list_va + 0x1cu, 0x10u);
    le_st64(s_arena + list_va + 0x10u, (uint64_t)(dlg_va + 0x10u));
    le_st64(s_arena + dlg_va + 0x18u, (uint64_t)(list_va + 0x08u));

    s_p1_log_count = 0u;
    for (uint32_t f = 0u; f < 300u; f++) {
        acnh_p1_prof_begin(&c);
        c.x[0] = (uint64_t)list_va;
        hle_game_01032970(&c);
        acnh_p1_prof_end(50000ull);
    }
    return s_p1_log_count;
}

// ---- Wave 25 + Wave L (L1): Real multi-threaded Worker spin+condvar latch + Core-0 batching ----
extern uint32_t t10_worker_latch_try_wake(uint32_t worker_va);
extern void     t10_worker_latch_wake_mq(uint32_t mq_va);

typedef struct LatchThrArg {
    Cpu      cpu;
    uint32_t worker_va;
    pthread_mutex_t mq_mtx;
    pthread_cond_t  mq_cv;
    volatile uint32_t mq_quit;
    volatile uint32_t waves_done;
} LatchThrArg;

static void *latch_worker_loop(void *arg) {
    LatchThrArg *a = (LatchThrArg *)arg;
    uint32_t w = a->worker_va;
    for (;;) {
        pthread_mutex_lock(&a->mq_mtx);
        while (le_ld32(s_arena + w + 0x5cu) == 0u && !a->mq_quit) {
            pthread_cond_wait(&a->mq_cv, &a->mq_mtx);
        }
        uint32_t cnt = le_ld32(s_arena + w + 0x5cu);
        if (cnt > 0u) {
            le_st32(s_arena + w + 0x5cu, cnt - 1u);
        }
        int quit = (cnt == 0u && a->mq_quit);
        pthread_mutex_unlock(&a->mq_mtx);
        if (quit) break;
        a->cpu.x[0] = (uint64_t)w;
        hle_game_029b7460(&a->cpu);
    }
    return NULL;
}

int test_wave25_worker_latch_and_core0_batch(uint32_t waves,
                                             uint32_t *out_latch_hits,
                                             uint32_t *out_core0_batch,
                                             uint32_t *out_core2_batch) {
    g_guest_base = s_arena;
    uint32_t jq       = 0x06440000u;
    uint32_t jq_vtbl  = 0x06440200u;
    uint32_t cnt_arr  = 0x06440400u;
    uint32_t job_arr  = 0x06441000u;
    uint32_t job_vtbl = 0x06440300u;
    uint32_t slot_va  = 0x06440500u;
    uint32_t w        = 0x06442000u;
    uint32_t w_vtbl   = 0x06442800u;
    uint32_t rb       = 0x06442400u;
    uint32_t tls      = 0x04b50000u;
    uint32_t tp       = tls + 0x400u;

    memset(s_arena + jq, 0, 0x10000u);
    memset(s_arena + tls, 0, 0x1000u);
    le_st64(s_arena + 0x042d2198u, (uint64_t)slot_va);
    le_st32(s_arena + slot_va, 2u);
    le_st64(s_arena + tls + 0x1f8u, (uint64_t)tp);
    le_st64(s_arena + tp + 0x80u + 2u * 8u, 2ull); // sead core_id = 1

    le_st64(s_arena + jq_vtbl + 0x08u, 0x029b6550ull);
    le_st64(s_arena + jq_vtbl + 0x10u, 0x029b67c0ull);
    le_st64(s_arena + jq_vtbl + 0x18u, 0x0104ad50ull);
    le_st64(s_arena + job_vtbl + 0x10u, 0x010019c0ull); // empty virtual

    // Standard sead::Worker vtable so spin-latch engages!
    le_st64(s_arena + w_vtbl + 0x88u, 0x029b7330ull);
    le_st64(s_arena + w_vtbl + 0x98u, 0x029b7460ull);
    le_st64(s_arena + w, (uint64_t)w_vtbl);
    le_st32(s_arena + w + 0x104u, 1u); // background worker (core_init = 1)
    le_st64(s_arena + w + 0x118u, (uint64_t)rb);
    le_st32(s_arena + w + 0x120u, 4u);

    // 1. Verify Core-0 GX2-aware batching (eff_max == 1) vs Core-2 (eff_max == 4)
    le_st64(s_arena + jq, (uint64_t)jq_vtbl);
    le_st32(s_arena + jq + 0x58u, 1u);
    le_st32(s_arena + jq + 0x5cu, 1u);
    le_st32(s_arena + jq + 0x60u, 1u);
    le_st32(s_arena + jq + 0x90u, 3u);
    le_st64(s_arena + jq + 0x98u, (uint64_t)cnt_arr);
    le_st32(s_arena + jq + 0xb0u, 64u);
    le_st64(s_arena + jq + 0xb8u, (uint64_t)job_arr);
    le_st32(s_arena + jq + 0xc0u, 64u);
    for (uint32_t i = 0u; i < 64u; i++) {
        uint32_t jva = 0x06445000u + i * 0x40u;
        le_st64(s_arena + jva, (uint64_t)job_vtbl);
        le_st64(s_arena + job_arr + i * 8u, (uint64_t)jva);
    }
    Cpu c_test;
    memset(&c_test, 0, sizeof(c_test));
    c_test.mem     = s_arena;
    c_test.sp      = 0x06310000ull;
    c_test.tpidrro = (uint64_t)tls;
    c_test.x[28]   = 1ull;
    uint32_t out_va = 0x06440600u;

    s_fake_raw_core = 0;
    g_gx2_replaying = 1u;
    le_st32(s_arena + jq + 0xc4u, 0u);
    c_test.x[0] = (uint64_t)jq; c_test.x[1] = 1ull; c_test.x[2] = (uint64_t)out_va; c_test.x[3] = (uint64_t)w;
    hle_game_029b6550(&c_test);
    *out_core0_batch = le_ld32(s_arena + out_va);

    s_fake_raw_core = 2;
    g_gx2_replaying = 0u;
    le_st32(s_arena + jq + 0xc4u, 0u);
    c_test.x[0] = (uint64_t)jq; c_test.x[1] = 1ull; c_test.x[2] = (uint64_t)out_va; c_test.x[3] = (uint64_t)w;
    hle_game_029b6550(&c_test);
    *out_core2_batch = le_ld32(s_arena + out_va);

    // 2. Multi-threaded spin-latch stress across `waves` consecutive waves + clean quit!
    LatchThrArg larg;
    memset(&larg, 0, sizeof(larg));
    larg.cpu.mem     = s_arena;
    larg.cpu.sp      = 0x06314000ull;
    larg.cpu.tpidrro = (uint64_t)tls;
    larg.cpu.x[28]   = 1ull;
    larg.worker_va   = w;
    pthread_mutex_init(&larg.mq_mtx, NULL);
    pthread_cond_init(&larg.mq_cv, NULL);

    pthread_t thr;
    pthread_create(&thr, NULL, latch_worker_loop, &larg);

    uint32_t latch_hits = 0u;
    uint32_t prev_runs  = le_ld32(s_arena + w + 0x148u);
    for (uint32_t wave = 0u; wave < waves; wave++) {
        // Push 1 JQ with 4 empty jobs to worker ring
        le_st32(s_arena + jq + 0x18u, 0u);
        le_st32(s_arena + jq + 0x70u, 0u);
        le_st32(s_arena + jq + 0xc0u, 4u);
        le_st32(s_arena + jq + 0xc4u, 0u);
        le_st32(s_arena + w + 0x124u, 0u);
        le_st32(s_arena + w + 0x128u, 1u);
        le_st64(s_arena + rb, (uint64_t)jq);

        // Clear worker completion event (w+0x158+0x20 = 0), set state = 1
        Cpu c_ev;
        memset(&c_ev, 0, sizeof(c_ev));
        c_ev.mem  = s_arena;
        c_ev.x[0] = (uint64_t)(w + 0x158u + 0x20u);
        hle_nn_os_clear_light_event(&c_ev);
        le_st32(s_arena + w + 0x108u, 1u);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);

        if (t10_worker_latch_try_wake(w) != 0u) {
            latch_hits++;
        } else {
            pthread_mutex_lock(&larg.mq_mtx);
            le_st32(s_arena + w + 0x5cu, le_ld32(s_arena + w + 0x5cu) + 1u);
            pthread_cond_signal(&larg.mq_cv);
            pthread_mutex_unlock(&larg.mq_mtx);
        }

        // Wait for worker completion event (spin-first matching WorkerMgr::sync!)
        for (uint32_t sp = 0u; sp < 2400u; sp++) {
            if (le_ld32(s_arena + w + 0x158u + 0x20u) == 2u) break;
            __asm__ __volatile__("" ::: "memory");
        }
        c_ev.x[0] = (uint64_t)(w + 0x158u + 0x20u);
        hle_nn_os_wait_light_event(&c_ev);
        if (le_ld32(s_arena + jq + 0x70u) != 4u) {
            return -100 - (int)wave;
        }
    }

    uint32_t final_runs = le_ld32(s_arena + w + 0x148u);

    // Send quit cleanly (wake sleeping host latch via t10_worker_latch_wake_mq!) and join worker thread
    pthread_mutex_lock(&larg.mq_mtx);
    larg.mq_quit = 1u;
    pthread_cond_signal(&larg.mq_cv);
    pthread_mutex_unlock(&larg.mq_mtx);
    t10_worker_latch_wake_mq(w + 0x30u);
    pthread_join(thr, NULL);
    pthread_mutex_destroy(&larg.mq_mtx);
    pthread_cond_destroy(&larg.mq_cv);

    *out_latch_hits = latch_hits;
    if (final_runs - prev_runs != waves) {
        return -200;
    }
    return 0;
}

int test_wavej_t10_fastpaths(void) {
    g_guest_base = s_arena;
    uint32_t base     = 0x06460000u;
    uint32_t jq       = base + 0x0000u;
    uint32_t jq_vtbl  = base + 0x0200u;
    uint32_t cnt_arr  = base + 0x0400u;
    uint32_t job_arr  = base + 0x0500u;
    uint32_t out_va   = base + 0x0600u;
    uint32_t slot_va  = base + 0x0700u;
    uint32_t rng_slot = base + 0x0710u;
    uint32_t w        = base + 0x1000u;
    uint32_t w_vtbl   = base + 0x1800u;
    uint32_t rb       = base + 0x1400u;
    uint32_t tls      = 0x04b60000u;
    uint32_t tp       = tls + 0x400u;

    memset(s_arena + base, 0, 0x4000u);
    memset(s_arena + tls, 0, 0x1000u);
    le_st64(s_arena + 0x042d2198u, (uint64_t)slot_va);
    le_st32(s_arena + slot_va, 2u);
    le_st64(s_arena + 0x042d2b68u, (uint64_t)rng_slot);
    le_st32(s_arena + rng_slot, 5u);
    le_st64(s_arena + tls + 0x1f8u, (uint64_t)tp);
    le_st64(s_arena + tp + 0x80u + 2u * 8u, 1ull); // sead core_id = 0

    static const uint64_t top5_pcs[5] = {
        0x02a29050ull, 0x02af3540ull, 0x02b4f1a0ull, 0x02afa720ull, 0x02c6fea0ull
    };
    for (uint32_t i = 0u; i < 5u; i++) {
        uint32_t vt  = base + 0x2000u + i * 0x40u;
        uint32_t jva = base + 0x2400u + i * 0x40u;
        le_st64(s_arena + vt + 0x10u, top5_pcs[i]);
        le_st64(s_arena + jva, (uint64_t)vt);
        le_st64(s_arena + job_arr + i * 8u, (uint64_t)jva);
    }

    le_st64(s_arena + jq_vtbl + 0x08u, 0x029b6550ull);
    le_st64(s_arena + jq_vtbl + 0x10u, 0x029b67c0ull);
    le_st64(s_arena + jq_vtbl + 0x18u, 0x0104ad50ull);
    le_st64(s_arena + jq, (uint64_t)jq_vtbl);
    le_st32(s_arena + jq + 0x18u, 0u);
    le_st32(s_arena + jq + 0x58u, 8u);
    le_st32(s_arena + jq + 0x5cu, 8u);
    le_st32(s_arena + jq + 0x60u, 8u);
    le_st32(s_arena + jq + 0x90u, 3u);
    le_st64(s_arena + jq + 0x98u, (uint64_t)cnt_arr);
    le_st32(s_arena + jq + 0xb0u, 8u);
    le_st64(s_arena + jq + 0xb8u, (uint64_t)job_arr);
    le_st32(s_arena + jq + 0xc0u, 5u);
    le_st32(s_arena + jq + 0xc4u, 0u);

    // 1) Direct top-5 JQ dispatch via hle_game_029b6550 -> 0 rt_dispatch hits!
    memset(s_top5_hits, 0, sizeof(s_top5_hits));
    s_rt_dispatch_hits = 0u;
    s_fake_raw_core = 1;
    g_gx2_replaying = 0u;
    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem     = s_arena;
    c.sp      = 0x06318000ull;
    c.tpidrro = (uint64_t)tls;
    c.x[0] = (uint64_t)jq; c.x[1] = 8ull; c.x[2] = (uint64_t)out_va; c.x[3] = 0ull;
    hle_game_029b6550(&c);
    if (s_rt_dispatch_hits != 0u) return -1;
    for (uint32_t i = 0u; i < 5u; i++) {
        if (s_top5_hits[i] != 1u) return -10 - (int)i;
    }

    // 2) Verify fast mod-9 (t10_inc_mod9) across boundary values including >= 9 & 0xffffffff
    static const uint32_t mod9_in[]  = { 0u, 1u, 7u, 8u, 9u, 10u, 17u, 18u, 0xffffffffu };
    for (uint32_t k = 0u; k < (uint32_t)(sizeof(mod9_in)/sizeof(mod9_in[0])); k++) {
        uint32_t in_v = mod9_in[k];
        uint32_t nv   = in_v + 1u;
        uint32_t q    = (uint32_t)(((uint64_t)nv * 0x38e38e39ull) >> 33);
        uint32_t exp  = nv - q * 9u;
        le_st32(s_arena + cnt_arr, in_v);
        le_st32(s_arena + jq + 0xc0u, 1u);
        le_st32(s_arena + jq + 0xc4u, 0u);
        c.x[0] = (uint64_t)jq; c.x[1] = 1ull; c.x[2] = (uint64_t)out_va; c.x[3] = 0ull;
        hle_game_029b6550(&c);
        uint32_t got = le_ld32(s_arena + cnt_arr);
        if (got != exp) return -30 - (int)k;
    }

    // 3) Verify hle_game_029a3970 native fast path:
    //    TLS write + direct hle_sead_mq_pop + 0x029b7330 -> hle_game_029b7460 -> top-5 JQ!
    memset(s_top5_hits, 0, sizeof(s_top5_hits));
    s_rt_dispatch_hits = 0u;
    s_mq_pop_hits = 0u;
    s_mq_pos = 0u;
    s_custom_calc_hits = 0u;

    le_st64(s_arena + w_vtbl + 0x88u, 0x029b7330ull);
    le_st64(s_arena + w_vtbl + 0x98u, 0x029b7460ull);
    le_st64(s_arena + w, (uint64_t)w_vtbl);
    le_st32(s_arena + w + 0xb8u, 1u);
    le_st64(s_arena + w + 0xc0u, 0xdeadbeefull); // quit_msg
    le_st32(s_arena + w + 0x104u, 0u);           // core_init = 0 (skip spin-latch wait!)
    le_st64(s_arena + w + 0x118u, (uint64_t)rb);
    le_st32(s_arena + w + 0x120u, 4u);
    le_st32(s_arena + w + 0x124u, 0u);
    le_st32(s_arena + w + 0x128u, 1u);
    le_st64(s_arena + rb, (uint64_t)jq);
    le_st32(s_arena + jq + 0xc0u, 5u);
    le_st32(s_arena + jq + 0xc4u, 0u);
    le_st32(s_arena + jq + 0x70u, 0u);

    s_mq_msgs[0] = 1ull;          // Worker::calc_ -> proc_ -> drains all 5 top-5 jobs!
    s_mq_msgs[1] = 2ull;          // Worker::calc_ ignores msg != 1
    s_mq_msgs[2] = 0xdeadbeefull; // quit!
    c.x[0] = (uint64_t)w;
    hle_game_029a3970(&c);

    if (le_ld64(s_arena + tp + 0x80u + 5u * 8u) != (uint64_t)(w + 0xd4u)) return -50;
    if (s_mq_pop_hits != 3u) return -51;
    if (s_rt_dispatch_hits != 0u) return -52;
    for (uint32_t i = 0u; i < 5u; i++) {
        if (s_top5_hits[i] != 1u) return -60 - (int)i;
    }

    // 4) Custom Thread::calc_ vtable+0x88 fallback via rt_dispatch
    le_st64(s_arena + w_vtbl + 0x88u, 0x00810500ull);
    s_mq_pos = 0u;
    s_mq_msgs[0] = 42ull;
    s_mq_msgs[1] = 0xdeadbeefull;
    c.x[0] = (uint64_t)w;
    hle_game_029a3970(&c);
    if (s_custom_calc_hits != 1u) return -70;
    if (s_rt_dispatch_hits != 0u) return -71;
    return 0;
}

int test_wavel_t10_latch_and_direct_hle(void) {
    g_guest_base = s_arena;
    // 1) WL-P23-3: Verify all 12 new P2/P3 component entrypoints direct-dispatch with 0 rt_dispatch hits!
    memset(s_wl_comp_hits, 0, sizeof(s_wl_comp_hits));
    s_rt_dispatch_hits = 0u;
    uint32_t base = 0x06480000u;
    memset(s_arena + base, 0, 0x8000u);
    static const uint32_t k_pcs[12] = {
        0x01da95d0u, 0x01da9f40u, 0x01dbd580u, 0x01bec4b0u,
        0x01bec630u, 0x010827a0u, 0x01116d90u, 0x015fce60u,
        0x0149e6a0u, 0x0149f6e0u, 0x01885a70u, 0x01885b50u,
    };
    uint32_t list_va = base + 0x0100u;
    le_st32(s_arena + list_va + 0x1cu, 0x20u); // link offset = 0x20
    uint32_t prev_link = list_va + 0x08u;
    for (uint32_t i = 0u; i < 12u; i++) {
        uint32_t dlg  = base + 0x1000u + i * 0x100u;
        uint32_t dvt  = dlg + 0x40u;
        uint32_t comp = dlg + 0x60u;
        uint32_t cvt  = dlg + 0x80u;
        le_st64(s_arena + dvt, 0x01032490ull);
        le_st64(s_arena + dlg + 0x00u, (uint64_t)dvt);
        le_st64(s_arena + dlg + 0x08u, (uint64_t)comp);
        le_st64(s_arena + dlg + 0x10u, 0x01032100ull); // ComponentBase::calcPhase2
        le_st64(s_arena + dlg + 0x18u, 0ull);
        le_st64(s_arena + comp, (uint64_t)cvt);
        le_st64(s_arena + cvt + 0x78u, (uint64_t)k_pcs[i]);
        le_st64(s_arena + prev_link + 0x08u, (uint64_t)(dlg + 0x20u));
        prev_link = dlg + 0x20u;
    }
    le_st64(s_arena + prev_link + 0x08u, (uint64_t)(list_va + 0x08u));
    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem  = s_arena;
    c.sp   = 0x06318000ull;
    c.x[0] = (uint64_t)list_va;
    hle_game_01032970(&c);
    if (s_rt_dispatch_hits != 0u) return -10;
    for (uint32_t i = 0u; i < 12u; i++) {
        if (s_wl_comp_hits[i] != 1u) return -20 - (int)i;
    }

    // 2) WL-P23-3: Verify hle_game_02a26100 skips 0x02ab40d0/e0/f0 & direct-calls hle_game_02ab4980
    //    via 0x02ab4f80 Delegate1::invoke with ZERO rt_dispatch hits!
    s_wl_02ab4980_hits    = 0u;
    s_wl_02ab4980_last_x0 = 0ull;
    s_wl_02ab4980_last_x1 = 0ull;
    s_rt_dispatch_hits    = 0u;
    uint32_t rs    = base + 0x3000u;
    uint32_t rsvt  = base + 0x3200u;
    uint32_t sbuf  = base + 0x3400u;
    uint32_t dmarr = base + 0x3d00u;
    uint32_t dm    = base + 0x3e00u;
    uint32_t dmvt  = base + 0x3f00u;
    uint32_t rinfo = base + 0x3f80u;
    uint32_t layer = base + 0x4000u;
    le_st64(s_arena + rs, (uint64_t)rsvt);
    le_st32(s_arena + rs + 0xb0u, 1u);
    le_st64(s_arena + rs + 0xb8u, (uint64_t)sbuf);
    le_st64(s_arena + rsvt + 0x50u, 0x010019c0ull); // empty pre
    le_st64(s_arena + rsvt + 0x58u, 0x02ab40d0ull); // Layer3D no-op preMethod -> SKIP!
    le_st64(s_arena + rsvt + 0x60u, 0x02ab40e0ull); // Layer3D no-op postMethod -> SKIP!
    le_st64(s_arena + rsvt + 0x68u, 0x02ab40f0ull); // Layer3D no-op postStep -> SKIP!
    le_st8(s_arena + sbuf + 0x818u, 1u);
    le_st32(s_arena + sbuf + 0x08u, 1u);
    le_st64(s_arena + sbuf + 0x10u, (uint64_t)dmarr);
    le_st64(s_arena + dmarr, (uint64_t)dm);
    le_st8(s_arena + dm + 0x38u, 1u);
    le_st64(s_arena + dm + 0x3cu, (uint64_t)dmvt);
    le_st64(s_arena + dm + 0x3cu + 0x08u, (uint64_t)layer);
    le_st64(s_arena + dm + 0x3cu + 0x10u, 0x02ab4980ull);
    le_st64(s_arena + dm + 0x3cu + 0x18u, 0ull);
    le_st64(s_arena + dmvt, 0x02ab4f80ull); // Delegate1<Layer3D, RenderInfo&>::invoke
    le_st32(s_arena + rinfo, 0u);
    c.x[0] = (uint64_t)rs;
    c.x[1] = (uint64_t)rinfo;
    hle_game_02a26100(&c);
    if (s_rt_dispatch_hits != 0u) return -40;
    if (s_wl_02ab4980_hits != 1u) return -41;
    if (s_wl_02ab4980_last_x0 != (uint64_t)layer || s_wl_02ab4980_last_x1 != (uint64_t)rinfo) return -42;

    // 3) L1: Verify SLEEPING_ON_LATCH condvar wake after >2ms idle (past 250us spin!) AND MQ quit wake!
    uint32_t jq       = base + 0x5000u;
    uint32_t jq_vtbl  = base + 0x5200u;
    uint32_t cnt_arr  = base + 0x5300u;
    uint32_t job_arr  = base + 0x5400u;
    uint32_t job_vtbl = base + 0x5500u;
    uint32_t slot_va  = base + 0x5600u;
    uint32_t w        = base + 0x6000u;
    uint32_t w_vtbl   = base + 0x6800u;
    uint32_t rb       = base + 0x6400u;
    uint32_t tls      = 0x04b60000u;
    uint32_t tp       = tls + 0x400u;
    memset(s_arena + tls, 0, 0x1000u);
    le_st64(s_arena + 0x042d2198u, (uint64_t)slot_va);
    le_st32(s_arena + slot_va, 2u);
    le_st64(s_arena + tls + 0x1f8u, (uint64_t)tp);
    le_st64(s_arena + tp + 0x80u + 2u * 8u, 3ull); // Core 2
    le_st64(s_arena + jq_vtbl + 0x08u, 0x029b6550ull);
    le_st64(s_arena + jq_vtbl + 0x10u, 0x029b67c0ull);
    le_st64(s_arena + jq_vtbl + 0x18u, 0x0104ad50ull);
    le_st64(s_arena + job_vtbl + 0x10u, 0x010019c0ull);
    le_st64(s_arena + w_vtbl + 0x88u, 0x029b7330ull);
    le_st64(s_arena + w_vtbl + 0x98u, 0x029b7460ull);
    le_st64(s_arena + w, (uint64_t)w_vtbl);
    le_st32(s_arena + w + 0x104u, 2u);
    le_st64(s_arena + w + 0x118u, (uint64_t)rb);
    le_st32(s_arena + w + 0x120u, 4u);
    le_st64(s_arena + jq, (uint64_t)jq_vtbl);
    le_st32(s_arena + jq + 0x58u, 1u);
    le_st32(s_arena + jq + 0x5cu, 1u);
    le_st32(s_arena + jq + 0x60u, 1u);
    le_st32(s_arena + jq + 0x90u, 3u);
    le_st64(s_arena + jq + 0x98u, (uint64_t)cnt_arr);
    le_st32(s_arena + jq + 0xb0u, 8u);
    le_st64(s_arena + jq + 0xb8u, (uint64_t)job_arr);
    le_st32(s_arena + jq + 0xc0u, 4u);
    for (uint32_t i = 0u; i < 4u; i++) {
        uint32_t jva = base + 0x5700u + i * 0x40u;
        le_st64(s_arena + jva, (uint64_t)job_vtbl);
        le_st64(s_arena + job_arr + i * 8u, (uint64_t)jva);
    }
    s_fake_raw_core = 2;
    g_gx2_replaying = 0u;
    LatchThrArg larg;
    memset(&larg, 0, sizeof(larg));
    larg.cpu.mem     = s_arena;
    larg.cpu.sp      = 0x0631c000ull;
    larg.cpu.tpidrro = (uint64_t)tls;
    larg.cpu.x[28]   = 2ull;
    larg.worker_va   = w;
    pthread_mutex_init(&larg.mq_mtx, NULL);
    pthread_cond_init(&larg.mq_cv, NULL);
    pthread_t thr;
    pthread_create(&thr, NULL, latch_worker_loop, &larg);

    // Wave 0 via MQ to enter proc_ and reach SLEEPING_ON_LATCH
    le_st32(s_arena + jq + 0x70u, 0u);
    le_st32(s_arena + jq + 0xc4u, 0u);
    le_st32(s_arena + w + 0x124u, 0u);
    le_st32(s_arena + w + 0x128u, 1u);
    le_st64(s_arena + rb, (uint64_t)jq);
    Cpu c_ev;
    memset(&c_ev, 0, sizeof(c_ev));
    c_ev.mem  = s_arena;
    c_ev.x[0] = (uint64_t)(w + 0x158u + 0x20u);
    hle_nn_os_clear_light_event(&c_ev);
    pthread_mutex_lock(&larg.mq_mtx);
    le_st32(s_arena + w + 0x5cu, 1u);
    pthread_cond_signal(&larg.mq_cv);
    pthread_mutex_unlock(&larg.mq_mtx);
    c_ev.x[0] = (uint64_t)(w + 0x158u + 0x20u);
    hle_nn_os_wait_light_event(&c_ev);

    // Sleep 3 ms (> 250 us spin) so worker MUST enter SLEEPING_ON_LATCH(3)!
    struct timespec slp = { 0, 3000000L };
    nanosleep(&slp, NULL);

    // Wake directly from SLEEPING_ON_LATCH via t10_worker_latch_try_wake (MUST return 1!)
    le_st32(s_arena + jq + 0x70u, 0u);
    le_st32(s_arena + jq + 0xc4u, 0u);
    le_st32(s_arena + w + 0x124u, 0u);
    le_st32(s_arena + w + 0x128u, 1u);
    le_st64(s_arena + rb, (uint64_t)jq);
    c_ev.x[0] = (uint64_t)(w + 0x158u + 0x20u);
    hle_nn_os_clear_light_event(&c_ev);
    if (t10_worker_latch_try_wake(w) != 1u) {
        return -50; // Failed to wake from SLEEPING_ON_LATCH!
    }
    c_ev.x[0] = (uint64_t)(w + 0x158u + 0x20u);
    hle_nn_os_wait_light_event(&c_ev);
    if (le_ld32(s_arena + jq + 0x70u) != 4u) return -51;

    // Sleep 3 ms again -> enter SLEEPING_ON_LATCH -> wake via t10_worker_latch_wake_mq for clean quit!
    nanosleep(&slp, NULL);
    uint64_t qt0 = wiiu_time_ns();
    pthread_mutex_lock(&larg.mq_mtx);
    larg.mq_quit = 1u;
    pthread_cond_signal(&larg.mq_cv);
    pthread_mutex_unlock(&larg.mq_mtx);
    t10_worker_latch_wake_mq(w + 0x30u);
    pthread_join(thr, NULL);
    uint64_t qdt = wiiu_time_ns() - qt0;
    pthread_mutex_destroy(&larg.mq_mtx);
    pthread_cond_destroy(&larg.mq_cv);
    if (qdt > 30000000ull) return -52; // Must wake immediately (<30ms), not wait 50ms timeout!
    if (le_ld32(s_arena + w + 0x148u) != 2u) return -53;
    return 0;
}
"""


def compile_t10_smp_lib(tmpdir: Path) -> ctypes.CDLL:
    harness_c = tmpdir / "t10_smp_harness.c"
    harness_c.write_text(SMP_T10_HARNESS_C)
    wrap_c = tmpdir / "t10_wrap.c"
    wrap_c.write_text(
        '#include "rt.h"\n'
        '#ifdef __APPLE__\n'
        '#undef ACNH_HOT\n'
        '#define ACNH_HOT\n'
        '#endif\n'
        f'#include "{ROOT / "runtime" / "hle" / "game_hot_hle_t10.c"}"\n'
    )
    lib_path = tmpdir / "libgame_hot_hle_t10_smp.dylib"
    cmd = [
        "cc", "-O2", "-shared", "-fPIC",
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-unused-function",
        "-DACNH_PHASE_TIMERS=1",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(wrap_c),
        str(harness_c),
        "-lpthread",
        "-o", str(lib_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print("T10 SMP COMPILE FAILED:\n", res.stdout, res.stderr)
        sys.exit(1)
    lib = ctypes.CDLL(str(lib_path))
    lib.test_run_jq_smp.argtypes = [
        ctypes.c_uint32, ctypes.c_uint32,
        ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32),
    ]
    lib.test_run_jq_smp.restype = ctypes.c_int
    lib.test_p1_prof_smoke.restype = ctypes.c_uint32
    lib.test_wave25_worker_latch_and_core0_batch.argtypes = [
        ctypes.c_uint32,
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32),
    ]
    lib.test_wave25_worker_latch_and_core0_batch.restype = ctypes.c_int
    lib.test_wavej_t10_fastpaths.argtypes = []
    lib.test_wavej_t10_fastpaths.restype = ctypes.c_int
    lib.test_wavel_t10_latch_and_direct_hle.argtypes = []
    lib.test_wavel_t10_latch_and_direct_hle.restype = ctypes.c_int
    return lib


def test_wave23_jq_3core_smp_and_p1prof(tmpdir: Path) -> int:
    """Wave 23: Real 3-thread FixedSizeJQ/Worker::proc_ drain + opt-in Phase-1 profiler smoke."""
    smp = compile_t10_smp_lib(tmpdir)
    cases = [
        (0, 1), (1, 1), (5, 1), (20, 1), (64, 1), (120, 1), (80, 2), (100, 4),
    ]
    passed = 0
    for total, max_jobs in cases:
        for attempt in range(4):
            c0 = ctypes.c_uint32(0)
            c1 = ctypes.c_uint32(0)
            c2 = ctypes.c_uint32(0)
            jd = ctypes.c_uint32(0)
            jc = ctypes.c_uint32(0)
            rc = smp.test_run_jq_smp(
                total, max_jobs,
                ctypes.byref(c0), ctypes.byref(c1), ctypes.byref(c2),
                ctypes.byref(jd), ctypes.byref(jc),
            )
            assert rc == 0, f"JQ SMP ({total},{max_jobs}) failed rc={rc}"
            assert c0.value + c1.value + c2.value == total, f"JQ SMP count sum mismatch"
            assert jd.value == total and jc.value == total, (
                f"JQ SMP ({total},{max_jobs}): done={jd.value} cur={jc.value} != {total}"
            )
            if total < 64 or (c1.value + c2.value) > 0:
                break
        if total >= 64:
            assert (c1.value + c2.value) > 0, (
                f"JQ SMP ({total},{max_jobs}): workers ran 0 jobs (c0={c0.value})!"
            )
        passed += 1

    # Verify opt-in Phase-1 profiler logs once at 300 frames
    n_logs = smp.test_p1_prof_smoke()
    assert n_logs == 1, f"Expected 1 [p1prof] dump after 300 frames, got {n_logs}"
    passed += 1

    # Wave 25/71: Verify Core-0 GX2-aware batching (batch=1 on Core 0, balanced batch=2 on Core 2 when rem>16)
    # and lock-free spin-first WorkerMgr <-> Worker::proc_ latch across 64 consecutive waves!
    latch_hits = ctypes.c_uint32(0)
    c0_batch   = ctypes.c_uint32(0)
    c2_batch   = ctypes.c_uint32(0)
    rc25 = smp.test_wave25_worker_latch_and_core0_batch(
        64, ctypes.byref(latch_hits), ctypes.byref(c0_batch), ctypes.byref(c2_batch)
    )
    assert rc25 == 0, f"Wave25 worker latch/core0 test failed rc={rc25}"
    assert c0_batch.value == 1, f"Expected Core-0 batch=1, got {c0_batch.value}"
    assert c2_batch.value == 2, f"Expected Core-2 batch=2, got {c2_batch.value}"
    assert latch_hits.value > 0, f"Expected spin-latch hits > 0 across 64 waves, got {latch_hits.value}"
    passed += 1

    # Wave J (P1.3c + J1-E + P1.4c): direct top-5 JQ dispatch + fast mod-9 + Thread::run_ native fast path
    rc_j = smp.test_wavej_t10_fastpaths()
    assert rc_j == 0, f"Wave J t10 fastpaths test failed rc={rc_j}"
    passed += 1

    # Wave L (L1 + WL-P23-3): SLEEPING_ON_LATCH condvar wake + MQ quit wake + 12 direct comp HLEs + Layer3D 02ab4980
    rc_l = smp.test_wavel_t10_latch_and_direct_hle()
    assert rc_l == 0, f"Wave L t10 latch/direct-HLE test failed rc={rc_l}"
    passed += 1
    return passed


def main():
    nso_path = find_main_nso()
    print(f"Loading ACNH v1.0.0 main NSO: {nso_path}")
    nso_img = load_relocated_nso(nso_path, MAIN_BASE)

    with tempfile.TemporaryDirectory() as td:
        lib = compile_host_lib(Path(td))
        n_entries = lib.test_entry_count()
        pcs = [lib.test_entry_pc(i) for i in range(n_entries)]
        print(f"Compiled game_hot_hle_t10.c ({n_entries} HLE entries): {[hex(p) for p in pcs]}")
        assert n_entries == 9, f"Expected 9 entries, got {n_entries}"

        runner = DifferentialRunner(nso_img, lib)
        rng = random.Random(0xAC44710)

        results = []
        results.append(("0x01032970 ActorComponentList::exec",      test_01032970_actor_component_list(runner, rng)))
        results.append(("0x01028cb0 Actor::executePhase (+hook)",  test_01028cb0_actor_execute_phase(runner, rng)))
        results.append(("0x029b6550 sead::FixedSizeJQ::run",       test_029b6550_fixed_size_jq_run(runner, rng)))
        results.append(("0x029b7460 sead::Worker::proc_",          test_029b7460_worker_proc(runner, rng)))
        p_rec, p_call = test_0297a220_and_0297a1d0_method_tree(runner, rng)
        results.append(("0x0297a220 sead::MethodTreeNode::callRec", p_rec))
        results.append(("0x0297a1d0 sead::MethodTreeNode::call",    p_call))
        results.append(("0x02a26100 agl::lyr::RenderStep::execute", test_02a26100_render_step_execute(runner, rng)))
        results.append(("0x02f06900 lp::Utl::StateMachine::execute", test_02f06900_state_machine_execute(runner, rng)))
        results.append(("0x029a3970 sead::Thread::run_",            test_029a3970_thread_run(runner, rng)))
        results.append(("Wave23+J 3-core JQ SMP + fastpaths",       test_wave23_jq_3core_smp_and_p1prof(Path(td))))

        total = 0
        print("\n=== Tier-10 Unicorn AArch64 Differential + SMP Verification Summary ===")
        for name, cnt in results:
            print(f"  PASS  {name:42s} ({cnt} cases)")
            total += cnt
        print(f"ALL {len(results)} SUITES / {total} CASES PASSED 100%!")


if __name__ == "__main__":
    main()
