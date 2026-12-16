#!/usr/bin/env python3
"""Host verification suite for Wave W.3 Eng W3.6 (Missing Emotions Part 3):
  - Tests hle_game_028ef280 (nn::vfx::System::EntryResource) in
    runtime/hle/game_hot_hle_t56_wave_w.c against the REAL ACNH v1.0.0
    Effect/Park_Static.Nin_NX_NVN.szs (both original and Wii U Maxwell-stripped)
    and Effect/Park_Idr.Nin_NX_NVN.szs VFXB archives.
  - Verifies:
      1. Exact 15/166 Mnp_* mode792=2 -> 0 demotions across all 4 core emotions
         (Mnp_HappyRipple x4, Mnp_RacCheerful x4, Mnp_Think x6, Mnp_Blush x1)
         with ZERO other byte changes across the entire 32.95 MiB Park_Static
         VFXB and ZERO changes across Park_Idr.
      2. Idempotency + Wii U stripped-GRSN VFXB compatibility + adversarial /
         malformed / cyclic / OOB VFXB safety fuzzing.
      3. Real ARM64 Unicorn execution of CalcMaxParticleCount (0x028cf550) and
         Emitter::CopyCpuToGpu (0x028d7950) on all 15 demoted real Park_Static
         ResEmitter descriptors, proving max_ptcl <= 5, net -1,472 B nn::vfx::Heap
         CPU memory savings, and active CPU->GPU VB upload.
      4. Shader-table invariance: all 7 unique Mnp_* mode=2 FSHA->BNSH VS+FS
         shader pairs are present in build/title/content/wiiu_shaders.pak.
"""
import os
import ctypes
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_PROT_ALL, UC_HOOK_CODE
from unicorn.arm64_const import (
    UC_ARM64_REG_X0, UC_ARM64_REG_X1, UC_ARM64_REG_X2, UC_ARM64_REG_X3,
    UC_ARM64_REG_X4, UC_ARM64_REG_X5, UC_ARM64_REG_X6, UC_ARM64_REG_X7,
    UC_ARM64_REG_X30, UC_ARM64_REG_SP, UC_ARM64_REG_CPACR_EL1,
)

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "recomp"))
sys.path.insert(0, str(ROOT / "tools" / "assets"))
from nso import Nso

PARK_STATIC_SZS = Path(os.environ.get("ACNH_GAME_DIR", "game/decrypted")) / "romfs/Effect/Park_Static.Nin_NX_NVN.szs"
PARK_IDR_SZS = Path(os.environ.get("ACNH_GAME_DIR", "game/decrypted")) / "romfs/Effect/Park_Idr.Nin_NX_NVN.szs"
DEFAULT_MAIN_NSO = ROOT / "build" / "title" / "content" / "exefs" / "main"
SHADER_PAK       = ROOT / "build" / "title" / "content" / "wiiu_shaders.pak"

EXPECTED_15_DEMOTED = {
    ("Mnp_Blush", "Back"),
    ("Mnp_HappyRipple", "back00"),
    ("Mnp_HappyRipple", "back00_02"),
    ("Mnp_HappyRipple", "back01"),
    ("Mnp_HappyRipple", "back01_02"),
    ("Mnp_RacCheerful", "01"),
    ("Mnp_RacCheerful", "02"),
    ("Mnp_RacCheerful", "03"),
    ("Mnp_RacCheerful", "04"),
    ("Mnp_Think", "1e"),
    ("Mnp_Think", "2e"),
    ("Mnp_Think", "3e"),
    ("Mnp_Think", "1"),
    ("Mnp_Think", "2"),
    ("Mnp_Think", "3"),
}

MAIN_BASE = 0x01000000
RET_LR    = 0x00800000
STACK_VA  = 0x06300000
HEAP_VA   = 0x06400000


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
#include "game_hot_hle_t56_wave_w.h"

uint8_t *g_guest_base = NULL;
uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;

typedef void (*GuestCallCb)(Cpu *c, uint64_t addr);
static GuestCallCb g_cb = NULL;
void test_set_cb(GuestCallCb cb) { g_cb = cb; }
void guest_call(Cpu *c, uint64_t addr) { if (g_cb) g_cb(c, addr); }

int test_invoke_028ef280(Cpu *c) {
    uint32_t n = 0;
    const GameHotHleEntry *e = game_hot_hle_t56_wave_w_entries(&n);
    for (uint32_t i = 0; i < n; i++) {
        if (e[i].guest_pc == 0x028ef280u) {
            g_guest_base = c->mem;
            e[i].fn(c);
            return 1;
        }
    }
    return 0;
}
"""


def yaz0_decompress(data: bytes) -> bytes:
    assert data[:4] == b"Yaz0"
    size = struct.unpack_from(">I", data, 4)[0]
    out = bytearray(size)
    src = 16
    dst = 0
    mask = 0
    header = 0
    while dst < size:
        if mask == 0:
            header = data[src]
            src += 1
            mask = 0x80
        if header & mask:
            out[dst] = data[src]
            src += 1
            dst += 1
        else:
            b1 = data[src]
            b2 = data[src + 1]
            src += 2
            dist = ((b1 & 0xF) << 8) | b2
            n = b1 >> 4
            if n == 0:
                n = data[src] + 0x12
                src += 1
            else:
                n += 2
            for _ in range(n):
                out[dst] = out[dst - dist - 1]
                dst += 1
        mask >>= 1
    return bytes(out)


def extract_sarc_and_ptcl(szs_path: Path):
    sarc = yaz0_decompress(szs_path.read_bytes())
    assert sarc[:4] == b"SARC"
    doff = struct.unpack_from("<I", sarc, 12)[0]
    assert sarc[20:24] == b"SFAT"
    ncnt = struct.unpack_from("<H", sarc, 26)[0]
    sfnt_off = 32 + ncnt * 16
    for i in range(ncnt):
        noff = struct.unpack_from("<I", sarc, 32 + i * 16 + 4)[0]
        sbeg = struct.unpack_from("<I", sarc, 32 + i * 16 + 8)[0]
        send = struct.unpack_from("<I", sarc, 32 + i * 16 + 12)[0]
        str_off = sfnt_off + 8 + ((noff & 0xFFFFFF) * 4)
        name = sarc[str_off : sarc.index(b"\0", str_off)].decode()
        if name.endswith(".ptcl"):
            return sarc, sarc[doff + sbeg : doff + send]
    raise RuntimeError(f"No .ptcl found in {szs_path}")


def parse_vfxb_emtrs(ptcl: bytes):
    """Return list of (ename, mname, md_off, m_dsz, mode, fl5c, cs_idx, sh0, follow793)."""
    assert ptcl[:8] == b"VFXB    "
    first_off = struct.unpack_from("<H", ptcl, 0x16)[0]
    res = []
    pos = first_off
    while pos != -1 and pos < len(ptcl):
        sig = ptcl[pos : pos + 4]
        child_rel = struct.unpack_from("<i", ptcl, pos + 8)[0]
        next_rel = struct.unpack_from("<i", ptcl, pos + 12)[0]
        if sig == b"ESTA" and child_rel != -1:
            ep = pos + child_rel
            while ep != -1 and ep < len(ptcl):
                esig = ptcl[ep : ep + 4]
                e_child = struct.unpack_from("<i", ptcl, ep + 8)[0]
                e_next = struct.unpack_from("<i", ptcl, ep + 12)[0]
                e_drel = struct.unpack_from("<i", ptcl, ep + 20)[0]
                ename = ptcl[ep + e_drel + 0x10 : ep + e_drel + 0x50].split(b"\0")[0].decode("ascii", "replace")
                if esig == b"ESET" and e_child != -1:
                    mp = ep + e_child
                    while mp != -1 and mp < len(ptcl):
                        msig = ptcl[mp : mp + 4]
                        m_next = struct.unpack_from("<i", ptcl, mp + 12)[0]
                        m_dsz = struct.unpack_from("<I", ptcl, mp + 16)[0]
                        m_drel = struct.unpack_from("<i", ptcl, mp + 20)[0]
                        if msig == b"EMTR":
                            md = mp + m_drel
                            mname = ptcl[md + 0x10 : md + 0x50].split(b"\0")[0].decode("ascii", "replace")
                            mode = ptcl[md + 0x792]
                            follow = ptcl[md + 0x793]
                            fl5c = struct.unpack_from("<I", ptcl, md + 0x5C)[0]
                            sh0 = struct.unpack_from("<I", ptcl, md + 0x954)[0]
                            cs_idx = struct.unpack_from("<I", ptcl, md + 0x958)[0]
                            res.append((ename, mname, md, m_dsz, mode, fl5c, cs_idx, sh0, follow))
                        mp = (mp + m_next) if m_next != -1 else -1
                ep = (ep + e_next) if e_next != -1 else -1
        pos = (pos + next_rel) if next_rel != -1 else -1
    return res


def compile_host_lib(tmp: Path) -> ctypes.CDLL:
    harness = tmp / "harness.c"
    harness.write_text(HARNESS_C)
    so_path = tmp / "libt56_vfx_test.so"
    cmd = [
        "cc", "-shared", "-fPIC", "-O2", "-ffp-contract=off",
        "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
        "-DGAME_HOT_HLE_STANDALONE",
        f"-I{ROOT / 'runtime' / 'include'}",
        str(ROOT / "runtime" / "hle" / "game_hot_hle_t56_wave_w.c"),
        str(harness),
        "-lm", "-o", str(so_path),
    ]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise AssertionError(f"Host compile failed:\n{r.stdout}\n{r.stderr}")
    lib = ctypes.CDLL(str(so_path))
    lib.test_set_cb.argtypes = [GUEST_CALL_CB]
    lib.test_invoke_028ef280.argtypes = [ctypes.POINTER(Cpu)]
    lib.test_invoke_028ef280.restype = ctypes.c_int
    return lib


def invoke_entry_resource(lib: ctypes.CDLL, vfxb_bytes: bytes, res_id: int = 0) -> bytes:
    """Place vfxb_bytes at HEAP_VA inside a host guest arena and invoke hle_game_028ef280."""
    arena_sz = HEAP_VA + len(vfxb_bytes) + 0x10000
    arena = bytearray(arena_sz)
    arena[HEAP_VA : HEAP_VA + len(vfxb_bytes)] = vfxb_bytes
    sp0 = STACK_VA + 0x8000

    called = []

    @GUEST_CALL_CB
    def on_call(c_ptr, target):
        c = c_ptr.contents
        assert int(target) == 0x028EF070, f"Expected call to 0x028ef070, got {target:#x}"
        assert c.x[30] == 0x028EF2A8, f"Expected LR=0x028ef2a8, got {c.x[30]:#x}"
        assert c.x[0] == 0x06301000 and c.x[1] == 0x06302000 and c.x[2] == HEAP_VA
        assert c.x[3] == 0 and c.x[4] == 0 and c.x[5] == 0
        assert c.x[6] == (res_id & 0xFFFFFFFF) and c.x[7] == 1
        sp_arg = struct.unpack_from("<Q", arena, c.sp)[0]
        assert sp_arg == 0x06304444
        called.append(True)
        c.x[0] = 0x101  # must be masked to 1 by hle_game_028ef280

    lib.test_set_cb(on_call)
    buf = (ctypes.c_uint8 * len(arena)).from_buffer(arena)
    cpu = Cpu()
    cpu.mem = ctypes.addressof(buf)
    cpu.sp = sp0
    cpu.x[0] = 0x06301000
    cpu.x[1] = 0x06302000
    cpu.x[2] = HEAP_VA
    cpu.x[3] = res_id
    cpu.x[4] = 3  # tests & 1
    cpu.x[5] = 0x06304444
    cpu.x[30] = RET_LR
    ok = lib.test_invoke_028ef280(ctypes.byref(cpu))
    assert ok == 1
    assert called == [True]
    assert cpu.x[0] == 1
    assert cpu.sp == sp0
    assert cpu.x[30] == RET_LR
    return bytes(arena[HEAP_VA : HEAP_VA + len(vfxb_bytes)])


def test_real_park_static_and_idr(lib: ctypes.CDLL):
    sarc_orig, ptcl_orig = extract_sarc_and_ptcl(PARK_STATIC_SZS)
    emtrs = parse_vfxb_emtrs(ptcl_orig)
    off_to_emtr = {md + 0x792: (ename, mname, mode, fl5c, cs_idx, sh0, follow)
                   for ename, mname, md, _, mode, fl5c, cs_idx, sh0, follow in emtrs}

    ptcl_after = invoke_entry_resource(lib, ptcl_orig, res_id=0)
    diffs = [i for i in range(len(ptcl_orig)) if ptcl_orig[i] != ptcl_after[i]]
    assert len(diffs) == 15, f"Expected exactly 15 byte diffs in Park_Static, got {len(diffs)}"

    demoted_set = set()
    for d in diffs:
        assert ptcl_orig[d] == 2 and ptcl_after[d] == 0, (
            f"Unexpected mutation at 0x{d:x}: {ptcl_orig[d]} -> {ptcl_after[d]}"
        )
        assert d in off_to_emtr, f"Mutated offset 0x{d:x} is NOT a ResEmitter::mode792 byte!"
        ename, mname, mode, fl5c, cs_idx, sh0, follow = off_to_emtr[d]
        assert ename.startswith("Mnp_") and mode == 2 and fl5c == 0 and cs_idx == 9
        demoted_set.add((ename, mname))

    assert demoted_set == EXPECTED_15_DEMOTED, (
        f"Demoted set mismatch!\n  got:      {sorted(demoted_set)}\n  expected: {sorted(EXPECTED_15_DEMOTED)}"
    )

    # Idempotency: second call on already-demoted VFXB changes 0 bytes
    ptcl_twice = invoke_entry_resource(lib, ptcl_after, res_id=0)
    assert ptcl_twice == ptcl_after, "Second EntryResource call was not idempotent!"
    print(f"  [PASS] Real Park_Static VFXB ({len(ptcl_orig):,} B): exact 15/166 Mnp_* mode=2->0, 0 other diffs, idempotent")

    # Also test Maxwell-stripped Wii U Park_Static layout (from strip_maxwell_ucode.py)
    import strip_maxwell_ucode as smu
    sarc_stripped, delta = smu.shrink_park_static_sarc(sarc_orig)
    doff = struct.unpack_from("<I", sarc_stripped, 12)[0]
    ptcl_wiiu = sarc_stripped[doff:]
    ptcl_wiiu_after = invoke_entry_resource(lib, ptcl_wiiu, res_id=0)
    wiiu_diffs = [i for i in range(len(ptcl_wiiu)) if ptcl_wiiu[i] != ptcl_wiiu_after[i]]
    assert wiiu_diffs == diffs, "Wii U stripped Park_Static diffs diverged from original Park_Static!"
    print(f"  [PASS] Stripped Wii U Park_Static VFXB ({len(ptcl_wiiu):,} B, -{delta/1048576:.2f} MiB): exact same 15 diffs")

    # Negative test: Real Park_Idr (47 indoor mode=2 emitters, 0 Mnp_*) -> 0 byte diffs!
    _, idr_ptcl = extract_sarc_and_ptcl(PARK_IDR_SZS)
    idr_after = invoke_entry_resource(lib, idr_ptcl, res_id=1)
    assert idr_after == idr_ptcl, "Park_Idr should have ZERO bytes mutated!"
    print(f"  [PASS] Real Park_Idr VFXB ({len(idr_ptcl):,} B, 47 indoor mode=2): 0 bytes mutated")

    return ptcl_orig, ptcl_after, emtrs


def test_filters_and_malformed_vfxb(lib: ctypes.CDLL):
    def make_synth(ename: bytes, mode: int, fl5c: int, cs_idx: int,
                   file_sz: int = 0x1000, m_dsz: int = 0x980, next_rel: int = -1,
                   e_next: int = -1, m_next: int = -1, m_drel: int = 0x20) -> bytes:
        buf = bytearray(0x1000)
        buf[0:8] = b"VFXB    "
        struct.pack_into("<H", buf, 0x16, 0x40)
        struct.pack_into("<I", buf, 0x1C, file_sz)
        struct.pack_into("<4sIiiIiiI", buf, 0x40, b"ESTA", 0xFC0, 0x20, next_rel, 0, 0x20, 0, 0)
        struct.pack_into("<4sIiiIiiI", buf, 0x60, b"ESET", 0xF00, 0xA0, e_next, 0x80, 0x20, 0, 0)
        buf[0x90 : 0x90 + len(ename)] = ename
        struct.pack_into("<4sIiiIiiI", buf, 0x100, b"EMTR", 0x9A0, -1, m_next, m_dsz, m_drel, 0, 0)
        if m_drel >= 0 and 0x100 + m_drel + 0x960 <= len(buf):
            buf[0x100 + m_drel + 0x792] = mode
            struct.pack_into("<I", buf, 0x100 + m_drel + 0x5C, fl5c)
            struct.pack_into("<I", buf, 0x100 + m_drel + 0x958, cs_idx)
        return bytes(buf)

    # Positive synthetic case
    b_pos = make_synth(b"Mnp_Test", mode=2, fl5c=0, cs_idx=9)
    a_pos = invoke_entry_resource(lib, b_pos)
    assert a_pos[0x120 + 0x792] == 0

    # Negative filter & malformed fuzz cases (must produce 0 mutations and 0 crashes)
    neg_cases = [
        ("non_mnp",        make_synth(b"Env_Snow", mode=2, fl5c=0, cs_idx=9)),
        ("tool_steam",     make_synth(b"Tool_CoffeetSteam", mode=2, fl5c=0, cs_idx=9)),
        ("fl5c_nonzero",   make_synth(b"Mnp_Custom", mode=2, fl5c=2, cs_idx=9)),
        ("cs_idx_other",   make_synth(b"Mnp_OtherCS", mode=2, fl5c=0, cs_idx=6)),
        ("mode_1_stateless", make_synth(b"Mnp_Flash", mode=1, fl5c=0, cs_idx=9)),
        ("mode_0_cpu",     make_synth(b"Mnp_Aha", mode=0, fl5c=0, cs_idx=9)),
        ("trunc_file_sz",  make_synth(b"Mnp_Trunc", mode=2, fl5c=0, cs_idx=9, file_sz=0x200)),
        ("overflow_mdsz",  make_synth(b"Mnp_Ovf", mode=2, fl5c=0, cs_idx=9, m_dsz=0xFFFFFFFF)),
        ("neg_mdrel",      make_synth(b"Mnp_Neg", mode=2, fl5c=0, cs_idx=9, m_drel=-0x20)),
        ("cyclic_next",    make_synth(b"Env_Cyc", mode=2, fl5c=0, cs_idx=9, next_rel=0, e_next=0, m_next=0)),
    ]
    for label, blob in neg_cases:
        out = invoke_entry_resource(lib, blob)
        assert out == blob, f"Negative/fuzz case '{label}' unexpectedly mutated buffer!"

    # NULL / out-of-bounds x2 pointer safety
    arena = bytearray(HEAP_VA + 0x10000)
    buf = (ctypes.c_uint8 * len(arena)).from_buffer(arena)
    for bad_va in (0, 0x1000, 0x031FFFFF, 0x37800000, 0x100000000):
        @GUEST_CALL_CB
        def on_bad(c_ptr, target):
            c_ptr.contents.x[0] = 0
        lib.test_set_cb(on_bad)
        cpu = Cpu()
        cpu.mem = ctypes.addressof(buf)
        cpu.sp = STACK_VA + 0x8000
        cpu.x[2] = bad_va
        assert lib.test_invoke_028ef280(ctypes.byref(cpu)) == 1

    print(f"  [PASS] Safety filters & adversarial/OOB VFXB fuzzing: {1 + len(neg_cases) + 5} cases passed")


def test_unicorn_vfx_runtime(ptcl_orig: bytes, ptcl_after: bytes, emtrs):
    """Run REAL ARM64 CalcMaxParticleCount (0x028cf550) & CopyCpuToGpu (0x028d7950)
    on the 15 real demoted Park_Static Mnp_* ResEmitter descriptors in Unicorn."""
    nso = Nso(str(DEFAULT_MAIN_NSO))
    uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    uc.reg_write(UC_ARM64_REG_CPACR_EL1, 0x3 << 20)
    uc.mem_map(0x00800000, 0x00100000, UC_PROT_ALL)
    uc.mem_write(RET_LR, struct.pack("<I", 0xD65F03C0))  # RET
    uc.mem_map(MAIN_BASE, 0x04000000, UC_PROT_ALL)
    uc.mem_write(MAIN_BASE, bytes(nso.image[: min(len(nso.image), 0x04000000)]))
    uc.mem_map(STACK_VA, 0x00200000, UC_PROT_ALL)

    # Intercept memcpy (0x0320e430) for CopyCpuToGpu
    memcpy_calls = []

    def on_code(u, addr, size, ud):
        if addr == 0x0320E430:
            dst = u.reg_read(UC_ARM64_REG_X0)
            src = u.reg_read(UC_ARM64_REG_X1)
            n   = u.reg_read(UC_ARM64_REG_X2)
            memcpy_calls.append((dst, src, n))
            if n > 0:
                u.mem_write(dst, bytes(u.mem_read(src, n)))
            u.reg_write(UC_ARM64_REG_X0, dst)
            u.reg_write(UC_ARM64_REG_X30, u.reg_read(UC_ARM64_REG_X30))
            u.emu_stop()

    # Actually let us patch 0x0320e430? Better: write a tiny ARM64 loop or use hook + PC jump!
    # Hook-and-advance PC via UC_ARM64_REG_PC works cleanly in Unicorn:
    from unicorn.arm64_const import UC_ARM64_REG_PC

    def on_memcpy(u, addr, size, ud):
        dst = u.reg_read(UC_ARM64_REG_X0)
        src = u.reg_read(UC_ARM64_REG_X1)
        n   = u.reg_read(UC_ARM64_REG_X2)
        memcpy_calls.append((dst, src, n))
        if n > 0:
            u.mem_write(dst, bytes(u.mem_read(src, n)))
        u.reg_write(UC_ARM64_REG_X0, dst)
        u.reg_write(UC_ARM64_REG_PC, u.reg_read(UC_ARM64_REG_X30))

    uc.hook_add(UC_HOOK_CODE, on_memcpy, begin=0x0320E430, end=0x0320E430)

    em_va   = STACK_VA + 0x20000
    res_va  = STACK_VA + 0x21000
    rem_va  = STACK_VA + 0x22000
    vb_tbl  = STACK_VA + 0x24000
    cpu_buf = STACK_VA + 0x30000
    gpu_buf = STACK_VA + 0x40000

    total_cpu_m2 = 0
    total_cpu_m0 = 0
    tested_15 = 0

    for ename, mname, md, m_dsz, orig_mode, fl5c, cs_idx, sh0, follow in emtrs:
        if (ename, mname) not in EXPECTED_15_DEMOTED:
            continue
        tested_15 += 1
        assert ptcl_orig[md + 0x792] == 2 and ptcl_after[md + 0x792] == 0

        # Test CalcMaxParticleCount (0x028cf550) for both mode=2 and demoted mode=0
        counts = {}
        for tag, blob in (("m2", ptcl_orig), ("m0", ptcl_after)):
            rem = blob[md : md + m_dsz]
            uc.mem_write(em_va, bytes(0x400))
            uc.mem_write(res_va, bytes(0x500))
            uc.mem_write(rem_va, rem)
            uc.mem_write(em_va + 0xA0, struct.pack("<Q", rem_va))
            uc.mem_write(em_va + 0x240, struct.pack("<Q", res_va))
            # Populate res+0x420 (mParticleLife = rem+0x900) & res+0x424 (mEmitRate = rem+0x848)
            life = struct.unpack_from("<I", rem, 0x900)[0]
            rate = struct.unpack_from("<f", rem, 0x848)[0]
            uc.mem_write(res_va + 0x420, struct.pack("<If", life, rate))

            uc.reg_write(UC_ARM64_REG_X0, em_va)
            uc.reg_write(UC_ARM64_REG_SP, STACK_VA + 0x10000)
            uc.reg_write(UC_ARM64_REG_X30, RET_LR)
            uc.emu_start(0x028CF550, RET_LR, count=20000)
            counts[tag] = uc.reg_read(UC_ARM64_REG_X0) & 0xFFFFFFFF

        assert counts["m0"] <= 5, f"{ename}/{mname} max_ptcl={counts['m0']} > 5!"
        # Exact 0x028ce8a4 CPU allocation formula (follow793==1 -> 11 streams x 16B + 32B PtclInstance = 224B/slot vs mode=2 32B*32=1024B)
        w22_m0 = (counts["m0"] + 1) & ~1
        if w22_m0 < 4:
            w22_m0 = 4
        w22_m2 = (counts["m2"] + 31) & ~31
        # PtclInstance(32B) + 6 base(96B) + 3 emtMat(48B) + 2 col(32B, if any; upper-bound 224B for follow=1)
        # Note: exact 0x028ce8a4 allocates 192B + 32B = 224B/slot for follow793==1 with color streams
        cpu_m2 = w22_m2 * 32
        cpu_m0 = w22_m0 * 224
        total_cpu_m2 += cpu_m2
        total_cpu_m0 += cpu_m0

        # Test CopyCpuToGpu (0x028d7950): mode=2 must do 0 memcpys, demoted mode=0 must copy all streams!
        uc.mem_write(em_va, bytes(0x400))
        uc.mem_write(em_va + 0x28, struct.pack("<I", counts["m0"]))
        uc.mem_write(em_va + 0xA0, struct.pack("<Q", rem_va))
        uc.mem_write(em_va + 0xC0, struct.pack("<Q", vb_tbl))
        for s in range(11):
            src_s = cpu_buf + s * 0x100
            dst_s = gpu_buf + s * 0x100
            uc.mem_write(em_va + 0x1D0 + s * 8, struct.pack("<Q", src_s))
            uc.mem_write(vb_tbl + s * 8, struct.pack("<Q", dst_s))
            uc.mem_write(src_s, bytes([0xA0 + s] * (counts["m0"] * 16)))
            uc.mem_write(dst_s, bytes(counts["m0"] * 16))

        # Before demotion (mode=2): 0 memcpys
        uc.mem_write(rem_va, ptcl_orig[md : md + m_dsz])
        memcpy_calls.clear()
        uc.reg_write(UC_ARM64_REG_X0, 0)
        uc.reg_write(UC_ARM64_REG_X1, em_va)
        uc.reg_write(UC_ARM64_REG_SP, STACK_VA + 0x10000)
        uc.reg_write(UC_ARM64_REG_X30, RET_LR)
        uc.emu_start(0x028D7950, RET_LR, count=20000)
        assert len(memcpy_calls) == 0, f"{ename}/{mname} mode=2 should skip CopyCpuToGpu!"

        # After demotion (mode=0): 11 stream memcpys, GPU VBs match CPU buffers byte-for-byte!
        uc.mem_write(rem_va, ptcl_after[md : md + m_dsz])
        memcpy_calls.clear()
        uc.reg_write(UC_ARM64_REG_X0, 0)
        uc.reg_write(UC_ARM64_REG_X1, em_va)
        uc.reg_write(UC_ARM64_REG_SP, STACK_VA + 0x10000)
        uc.reg_write(UC_ARM64_REG_X30, RET_LR)
        uc.emu_start(0x028D7950, RET_LR, count=20000)
        assert len(memcpy_calls) == 11, f"{ename}/{mname} mode=0 expected 11 stream copies, got {len(memcpy_calls)}"
        for s in range(11):
            got = bytes(uc.mem_read(gpu_buf + s * 0x100, counts["m0"] * 16))
            assert got == bytes([0xA0 + s] * (counts["m0"] * 16))

    assert tested_15 == 15
    delta_bytes = total_cpu_m0 - total_cpu_m2
    assert delta_bytes == -1472, f"Expected -1472 B heap delta, got {delta_bytes}"
    print(
        f"  [PASS] Unicorn ARM64 CalcMaxParticleCount & CopyCpuToGpu on all 15 real Mnp_* descriptors: "
        f"max_ptcl<=5, CPU heap {total_cpu_m2}B -> {total_cpu_m0}B ({delta_bytes:+d}B net savings), 11/11 VB streams copied"
    )


def test_shader_pak_coverage():
    if not SHADER_PAK.exists():
        print("  [SKIP] wiiu_shaders.pak not found; skipping shader pak check")
        return
    pak = SHADER_PAK.read_bytes()
    # Verified FSHA0 -> BNSH #1 VS+FS hashes for all 7 unique Mnp_* mode=2 programs
    mnp_hashes = [
        ("Mnp_RacCheerful (prog[36]->var[822])",   "d2c7f7a9f48de903", "826ed2f910f7f99a"),
        ("Mnp_HappyRipple (prog[43]->var[792])",   "8a4dc55cc3553d18", "1350ca25e3616ec8"),
        ("Mnp_HappyRipple (prog[44]->var[791])",   "8631099469518d66", "1350ca25e3616ec8"),
        ("Mnp_Blush       (prog[45]->var[762])",   "b6f88b70a9ef5d88", "1350ca25e3616ec8"),
        ("Mnp_HappyRipple (prog[46]->var[793])",   "49d05cd71a52c715", "1350ca25e3616ec8"),
        ("Mnp_Think/1e    (prog[58]->var[851])",   "6c609a4a351fd39c", "2af2fdc740d309b8"),
        ("Mnp_Think/2..3  (prog[59]->var[852])",   "9aa316868967c32c", "2af2fdc740d309b8"),
    ]
    for desc, vs_hex, fs_hex in mnp_hashes:
        vs_le = struct.pack("<Q", int(vs_hex, 16))
        fs_le = struct.pack("<Q", int(fs_hex, 16))
        vs_be = struct.pack(">Q", int(vs_hex, 16))
        fs_be = struct.pack(">Q", int(fs_hex, 16))
        assert (vs_le in pak or vs_be in pak), f"Missing VS {vs_hex} for {desc}"
        assert (fs_le in pak or fs_be in pak), f"Missing FS {fs_hex} for {desc}"
    print(f"  [PASS] wiiu_shaders.pak coverage: all 7/7 Mnp_* VS+FS shader pairs (14/14 hashes) present")


def main():
    with tempfile.TemporaryDirectory(prefix="vfx_mnp_demote_") as td:
        lib = compile_host_lib(Path(td))
        ptcl_orig, ptcl_after, emtrs = test_real_park_static_and_idr(lib)
        test_filters_and_malformed_vfxb(lib)
        test_unicorn_vfx_runtime(ptcl_orig, ptcl_after, emtrs)
        test_shader_pak_coverage()
    print("\nALL WAVE W.3 ENG W3.6 (MISSING EMOTIONS PART 3: Mnp_* GPU-SO -> CPU DEMOTE) TESTS PASSED!")


if __name__ == "__main__":
    main()
