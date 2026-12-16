#!/usr/bin/env python3
"""Unit & integration verification for Wave 23 Save Integrity Fix (Option B1+):
  1. Bit-exact MurmurHash3_x86_32 HLE (0x01025220 seed=0 & 0x01025230 explicit seed)
     from runtime/hle/libc_hle.c vs:
       - Real ARM64 machine code extracted from main NSO (0x01025220..0x0102532c) on arm64 hosts
       - Pure-Python reference verified against ARM64 disassembly
       - Big-endian-simulated byte-load path (ACNH_HOST_BE=1 semantics)
     Covers lengths 0..67, 1024, 0x323384 (main.dat largest region), unaligned guest ptrs,
     high-bit bytes (0x80..0xff), multiple seeds, upper-32 register garbage, and len=0/ptr=0.
  2. Zero-in-place-ciphertext streaming AES-128-CTR (hle_aes128_ctr_partial + save_stream_crypt_read)
     compiled directly from runtime/hle/libc_hle.c vs cryptography AES-128-CTR (and openssl enc):
       - Single-chunk, 512 KiB multi-chunk, and unaligned byte offsets (0,1,7,15,16,17,31,4096,100003)
       - 64-bit / 128-bit counter carry wraparound
       - Live guest RAM remains 100% plaintext throughout Encrypt -> Write -> Decrypt
       - Thread isolation, out-of-range guards, aborted-write overwrite, and fallback on src_off!=0 / dst!=src.
  3. Transient MEM2 growth policy check for fs_wiiu.c IFile::Write (<1 MiB doubling vs >=1 MiB 64 KiB fit).
  4. powerpc-eabi-gcc -fsyntax-only check on runtime/hle/libc_hle.c and runtime/services/fs_wiiu.c
     with exact Makefile flags.
"""
from __future__ import annotations

import ctypes
import os
from pathlib import Path
import platform
import random
import re
import struct
import subprocess
import sys
import tempfile

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

ROOT = Path(__file__).resolve().parents[1]
LIBC_HLE_C = ROOT / "runtime/hle/libc_hle.c"
FS_WIIU_C = ROOT / "runtime/services/fs_wiiu.c"
MAIN_NSO = Path(os.environ.get("ACNH_GAME_DIR", str(ROOT.parent / "game/decrypted"))) / "exefs/main"

MASK32 = 0xFFFFFFFF


def py_murmur3_32(data: bytes, seed: int = 0) -> int:
    """Exact Python model of ARM64 main 0x01025230..0x0102532c."""
    c1 = 0xCC9E2D51
    c2 = 0x1B873593
    h = seed & MASK32
    length = len(data) & MASK32
    nblocks = length >> 2
    mv = memoryview(data)
    for i in range(nblocks):
        k = struct.unpack_from("<I", mv, i * 4)[0]
        k = (k * c1) & MASK32
        k = ((k << 15) | (k >> 17)) & MASK32
        k = (k * c2) & MASK32
        h ^= k
        h = ((h << 13) | (h >> 19)) & MASK32
        h = (h * 5 + 0xE6546B64) & MASK32
    rem = length & 3
    if rem:
        base = nblocks * 4
        k1 = data[base]
        if rem >= 2:
            k1 |= data[base + 1] << 8
        if rem >= 3:
            k1 |= data[base + 2] << 16
        k1 = (k1 * c1) & MASK32
        k1 = ((k1 << 15) | (k1 >> 17)) & MASK32
        k1 = (k1 * c2) & MASK32
        h ^= k1
    h ^= length
    h ^= h >> 16
    h = (h * 0x85EBCA6B) & MASK32
    h ^= h >> 13
    h = (h * 0xC2B2AE35) & MASK32
    h ^= h >> 16
    return h


def ref_aes128_ctr(key: bytes, iv: bytes, data: bytes) -> bytes:
    cipher = Cipher(algorithms.AES(key), modes.CTR(iv))
    enc = cipher.encryptor()
    return enc.update(data) + enc.finalize()


def build_arm64_nso_murmur_lib(tmpdir: Path):
    """If running on arm64 macOS and main NSO is present, extract raw ARM64 code at
    0x01025220..0x0102532c and compile it into a callable shared library."""
    if platform.machine() != "arm64" or not MAIN_NSO.is_file():
        return None
    try:
        import lz4.block
    except ImportError:
        return None
    with MAIN_NSO.open("rb") as f:
        hdr = f.read(0x100)
        assert hdr[:4] == b"NSO0"
        t_foff, _t_moff, t_size = struct.unpack_from("<III", hdr, 0x10)
        t_csize = struct.unpack_from("<I", hdr, 0x60)[0]
        f.seek(t_foff)
        text = lz4.block.decompress(f.read(t_csize), uncompressed_size=t_size)
    # 0x01025220..0x01025330 (offset 0x25220..0x25330 in main .text, 0x110 bytes)
    chunk = text[0x25220:0x25330]
    assert len(chunk) == 0x110
    # Verify prologue/epilogue opcodes match our verified disassembly:
    # +0x00: mov w2, wzr (0x2a1f03e2); +0x04: b +0x10 (0x14000003); +0x10c: ret (0xd65f03c0)
    w0, w1 = struct.unpack_from("<II", chunk, 0)
    w_ret = struct.unpack_from("<I", chunk, 0x10C)[0]
    assert w0 == 0x2A1F03E2 and w1 == 0x14000003 and w_ret == 0xD65F03C0, (
        f"unexpected NSO opcodes: {w0:#x}, {w1:#x}, {w_ret:#x}"
    )

    asm_lines = [
        ".text",
        ".p2align 4",
        ".globl _nso_murmur3_seed0",
        ".globl _nso_murmur3_seeded",
        "_nso_murmur3_seed0:",
    ]
    for off in range(0, len(chunk), 4):
        if off == 0x10:
            asm_lines.append("_nso_murmur3_seeded:")
        word = struct.unpack_from("<I", chunk, off)[0]
        asm_lines.append(f"    .long 0x{word:08x}")
    asm_path = tmpdir / "nso_murmur.S"
    dylib_path = tmpdir / "libnso_murmur.dylib"
    asm_path.write_text("\n".join(asm_lines) + "\n")
    subprocess.run(
        ["clang", "-arch", "arm64", "-shared", str(asm_path), "-o", str(dylib_path)],
        check=True,
    )
    lib = ctypes.CDLL(str(dylib_path))
    lib.nso_murmur3_seed0.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    lib.nso_murmur3_seed0.restype = ctypes.c_uint64
    lib.nso_murmur3_seeded.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32]
    lib.nso_murmur3_seeded.restype = ctypes.c_uint64
    return lib


def build_libc_hle_harness(tmpdir: Path):
    """Compile the REAL runtime/hle/libc_hle.c with a tiny host harness exposing:
      - test_init_arena(size) -> host ptr
      - test_set_tid(uint32_t tid)
      - test_murmur3_seed0(uint64_t data_ga, uint64_t x1_raw) -> uint64_t x0
      - test_murmur3(uint64_t data_ga, uint64_t x1_raw, uint64_t x2_raw) -> uint64_t x0
      - test_murmur3_be_sim(const uint8_t *data, uint32_t len, uint32_t seed) -> uint32_t
      - test_aes_ctr_partial(dst_ga, dst_sz, key_ga, key_sz, iv_ga, iv_sz, src_off, src_ga, src_sz, lr) -> uint64_t x0
      - save_stream_crypt_read(dst, src_ga, len) -> int
    """
    harness_c = tmpdir / "harness.c"
    harness_c.write_text(
        r'''
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "guest_mem.h"
#include "rt.h"

uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;
uint8_t *g_guest_base = NULL;

static uint32_t s_test_tid = 1u;

uint32_t kernel_current_thread_handle(void) { return s_test_tid; }
void wiiu_log(const char *fmt, ...) { (void)fmt; }
void rt_fatal_trace(void) { abort(); }
uint64_t hle_register(const char *name, HostFn fn) { (void)name; (void)fn; return 0; }
void hle_register_impl(const char *name, HostFn fn) { (void)name; (void)fn; }
void hle_override(uint64_t addr, HostFn fn, const char *name) { (void)addr; (void)fn; (void)name; }
HostFn dispatch_lookup(uint64_t addr) { (void)addr; return NULL; }
void rt_dispatch(Cpu *c) { (void)c; }
WiiuMutex *wiiu_mutex_create(void) { return NULL; }
void wiiu_mutex_lock(WiiuMutex *m) { (void)m; }
void wiiu_mutex_unlock(WiiuMutex *m) { (void)m; }

extern void hle_murmur3_32_seed0(Cpu *c);
extern void hle_murmur3_32(Cpu *c);
extern void hle_aes128_ctr_oneshot(Cpu *c);
extern void hle_aes128_ctr_partial(Cpu *c);
extern void hle_aes128_ctr_process_blocks(Cpu *c);
extern void hle_aes128_ctr_update(Cpu *c);
extern void hle_cbcmac_aes128_update(Cpu *c);
extern void hle_cbcmac_aes128_process_blocks(Cpu *c);
extern int  save_stream_crypt_read(uint8_t *dst, uint64_t src_ga, size_t len);

#include "hle_registry.h"

void *test_init_arena(size_t sz) {
    free(g_guest_arena);
    g_guest_arena = (uint8_t *)calloc(1, sz);
    g_guest_arena_size = sz;
    g_guest_base = g_guest_arena - (size_t)GUEST_LO;
    return g_guest_arena;
}

uint64_t test_guest_lo(void) { return GUEST_LO; }

void test_set_tid(uint32_t tid) { s_test_tid = tid; }

uint64_t test_murmur3_seed0(uint64_t data_ga, uint64_t x1_raw) {
    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = g_guest_base;
    c.x[0] = data_ga;
    c.x[1] = x1_raw;
    c.x[2] = 0xDEADBEEFCAFEBABEull; // ensure seed0 ignores x2
    hle_murmur3_32_seed0(&c);
    return c.x[0];
}

uint64_t test_murmur3(uint64_t data_ga, uint64_t x1_raw, uint64_t x2_raw) {
    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = g_guest_base;
    c.x[0] = data_ga;
    c.x[1] = x1_raw;
    c.x[2] = x2_raw;
    hle_murmur3_32(&c);
    return c.x[0];
}

// Big-endian-simulated load path: reads 4-byte words as big-endian host integers
// (byte-swapped relative to LE host), then applies __builtin_bswap32 exactly as
// le_ld32() executes when ACNH_HOST_BE == 1 on Wii U Espresso PowerPC.
static inline uint32_t sim_be_le_ld32(const uint8_t *p) {
    uint32_t be_host_word = ((uint32_t)p[0] << 24) |
                            ((uint32_t)p[1] << 16) |
                            ((uint32_t)p[2] << 8)  |
                            ((uint32_t)p[3]);
    return __builtin_bswap32(be_host_word);
}

static inline uint32_t sim_rotl32(uint32_t x, unsigned r) {
    return (x << r) | (x >> (32u - r));
}

uint32_t test_murmur3_be_sim(const uint8_t *data, uint32_t len, uint32_t seed) {
    const uint32_t c1 = 0xcc9e2d51u;
    const uint32_t c2 = 0x1b873593u;
    uint32_t h = seed;
    uint32_t nblocks = len >> 2;
    const uint8_t *p = data;
    for (uint32_t i = 0; i < nblocks; i++) {
        uint32_t k = sim_be_le_ld32(p);
        p += 4;
        k *= c1;
        k = sim_rotl32(k, 15u);
        k *= c2;
        h ^= k;
        h = sim_rotl32(h, 13u);
        h = h * 5u + 0xe6546b64u;
    }
    uint32_t rem = len & 3u;
    if (rem != 0u) {
        uint32_t k1 = (uint32_t)p[0];
        if (rem >= 2u) k1 |= (uint32_t)p[1] << 8;
        if (rem >= 3u) k1 |= (uint32_t)p[2] << 16;
        k1 *= c1;
        k1 = sim_rotl32(k1, 15u);
        k1 *= c2;
        h ^= k1;
    }
    h ^= len;
    h ^= h >> 16;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    h *= 0xc2b2ae35u;
    h ^= h >> 16;
    return h;
}

uint64_t test_aes_ctr_partial(uint64_t dst_ga, uint64_t dst_sz,
                              uint64_t key_ga, uint64_t key_sz,
                              uint64_t iv_ga,  uint64_t iv_sz,
                              int64_t  src_off,
                              uint64_t src_ga, uint64_t src_sz,
                              uint64_t sp_ga,  uint64_t lr) {
    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = g_guest_base;
    c.x[0] = dst_ga;
    c.x[1] = dst_sz;
    c.x[2] = key_ga;
    c.x[3] = key_sz;
    c.x[4] = iv_ga;
    c.x[5] = iv_sz;
    c.x[6] = (uint64_t)src_off;
    c.x[7] = src_ga;
    c.sp   = sp_ga;
    c.x[30] = lr;
    g_st64(sp_ga, src_sz);
    hle_aes128_ctr_partial(&c);
    return c.x[0];
}

uint64_t test_aes_ctr_oneshot(uint64_t dst_ga, uint64_t dst_sz,
                              uint64_t key_ga, uint64_t key_sz,
                              uint64_t iv_ga,  uint64_t iv_sz,
                              uint64_t src_ga, uint64_t src_sz) {
    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = g_guest_base;
    c.x[0] = dst_ga;
    c.x[1] = dst_sz;
    c.x[2] = key_ga;
    c.x[3] = key_sz;
    c.x[4] = iv_ga;
    c.x[5] = iv_sz;
    c.x[6] = src_ga;
    c.x[7] = src_sz;
    hle_aes128_ctr_oneshot(&c);
    return c.x[0];
}

void test_aes_ctr_process_blocks(uint64_t self_ga, uint64_t dst_ga, uint64_t src_ga, int32_t nblk) {
    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = g_guest_base;
    c.x[0] = self_ga;
    c.x[1] = dst_ga;
    c.x[2] = src_ga;
    c.x[3] = (uint64_t)(uint32_t)nblk;
    hle_aes128_ctr_process_blocks(&c);
}

uint64_t test_aes_ctr_update(uint64_t self_ga, uint64_t dst_ga, uint64_t dst_sz,
                             uint64_t src_ga, uint64_t src_sz) {
    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = g_guest_base;
    c.x[0] = self_ga;
    c.x[1] = dst_ga;
    c.x[2] = dst_sz;
    c.x[3] = src_ga;
    c.x[4] = src_sz;
    hle_aes128_ctr_update(&c);
    return c.x[0];
}

void test_cbcmac_update(uint64_t self_ga, uint64_t data_ga, uint64_t data_sz) {
    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = g_guest_base;
    c.x[0] = self_ga;
    c.x[1] = data_ga;
    c.x[2] = data_sz;
    hle_cbcmac_aes128_update(&c);
}

void test_cbcmac_process_blocks(uint64_t self_ga, uint64_t data_ga, int32_t nblk) {
    Cpu c;
    memset(&c, 0, sizeof(c));
    c.mem = g_guest_base;
    c.x[0] = self_ga;
    c.x[1] = data_ga;
    c.x[2] = (uint64_t)(uint32_t)nblk;
    hle_cbcmac_aes128_process_blocks(&c);
}
'''
    )
    dylib_path = tmpdir / "liblibc_hle_test.dylib"
    subprocess.run(
        [
            "cc",
            "-O3",
            "-shared",
            "-fPIC",
            "-Wall",
            "-Wextra",
            "-Wno-unused-parameter",
            "-Wno-unused-function",
            "-Wno-sign-compare",
            f"-I{ROOT / 'runtime/include'}",
            str(LIBC_HLE_C),
            str(harness_c),
            "-lz",
            "-lm",
            "-o",
            str(dylib_path),
        ],
        check=True,
    )
    lib = ctypes.CDLL(str(dylib_path))
    lib.test_init_arena.argtypes = [ctypes.c_size_t]
    lib.test_init_arena.restype = ctypes.c_void_p
    lib.test_guest_lo.argtypes = []
    lib.test_guest_lo.restype = ctypes.c_uint64
    lib.test_set_tid.argtypes = [ctypes.c_uint32]
    lib.test_set_tid.restype = None
    lib.test_murmur3_seed0.argtypes = [ctypes.c_uint64, ctypes.c_uint64]
    lib.test_murmur3_seed0.restype = ctypes.c_uint64
    lib.test_murmur3.argtypes = [ctypes.c_uint64, ctypes.c_uint64, ctypes.c_uint64]
    lib.test_murmur3.restype = ctypes.c_uint64
    lib.test_murmur3_be_sim.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32]
    lib.test_murmur3_be_sim.restype = ctypes.c_uint32
    lib.test_aes_ctr_partial.argtypes = [
        ctypes.c_uint64, ctypes.c_uint64,
        ctypes.c_uint64, ctypes.c_uint64,
        ctypes.c_uint64, ctypes.c_uint64,
        ctypes.c_int64,
        ctypes.c_uint64, ctypes.c_uint64,
        ctypes.c_uint64, ctypes.c_uint64,
    ]
    lib.test_aes_ctr_partial.restype = ctypes.c_uint64
    lib.test_aes_ctr_oneshot.argtypes = [
        ctypes.c_uint64, ctypes.c_uint64,
        ctypes.c_uint64, ctypes.c_uint64,
        ctypes.c_uint64, ctypes.c_uint64,
        ctypes.c_uint64, ctypes.c_uint64,
    ]
    lib.test_aes_ctr_oneshot.restype = ctypes.c_uint64
    lib.test_aes_ctr_process_blocks.argtypes = [
        ctypes.c_uint64, ctypes.c_uint64, ctypes.c_uint64, ctypes.c_int32
    ]
    lib.test_aes_ctr_process_blocks.restype = None
    lib.test_aes_ctr_update.argtypes = [
        ctypes.c_uint64, ctypes.c_uint64, ctypes.c_uint64, ctypes.c_uint64, ctypes.c_uint64
    ]
    lib.test_aes_ctr_update.restype = ctypes.c_uint64
    lib.test_cbcmac_update.argtypes = [ctypes.c_uint64, ctypes.c_uint64, ctypes.c_uint64]
    lib.test_cbcmac_update.restype = None
    lib.test_cbcmac_process_blocks.argtypes = [ctypes.c_uint64, ctypes.c_uint64, ctypes.c_int32]
    lib.test_cbcmac_process_blocks.restype = None
    lib.save_stream_crypt_read.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.c_size_t]
    lib.save_stream_crypt_read.restype = ctypes.c_int
    lib.save_stream_crypt_query.argtypes = [ctypes.c_uint64, ctypes.c_size_t, ctypes.c_void_p]
    lib.save_stream_crypt_query.restype = ctypes.c_int
    lib.save_stream_crypt_apply.argtypes = [
        ctypes.c_void_p, ctypes.c_uint64, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t
    ]
    lib.save_stream_crypt_apply.restype = None
    return lib


class SaveCryptParamsStruct(ctypes.Structure):
    _fields_ = [
        ("rkw", ctypes.c_uint32 * 44),
        ("iv", ctypes.c_uint8 * 16),
        ("base_byte_off", ctypes.c_uint64),
    ]


def test_murmur3(lib, nso_lib, arena_ptr: int, guest_lo: int) -> None:
    rng = random.Random(0xAC442323)
    seeds = [0, 1, 0x12345678, 0x80000000, 0xDEADBEEF, 0xFFFFFFFF]
    lengths = list(range(0, 68)) + [1024, 0x323384]

    # Reserve offset 0x1000.. inside arena for Murmur3 payloads (4 MiB buffer)
    buf_off = 0x1000
    n_cases = 0

    # Test len == 0 with data_ga == 0 (null pointer safety)
    for seed in seeds:
        py_h = py_murmur3_32(b"", seed)
        c_h = lib.test_murmur3(0, 0xABCD123400000000, 0x9988776600000000 | seed)
        assert c_h == py_h and (c_h >> 32) == 0, f"null/len0 seed={seed:#x}: c={c_h:#x} py={py_h:#x}"
        if nso_lib is not None:
            arm_h = nso_lib.nso_murmur3_seeded(0, 0, seed)
            assert arm_h == c_h, f"null/len0 arm={arm_h:#x} c={c_h:#x}"
        n_cases += 1
    c_h0 = lib.test_murmur3_seed0(0, 0x1122334400000000)
    assert c_h0 == py_murmur3_32(b"", 0) and (c_h0 >> 32) == 0
    if nso_lib is not None:
        assert nso_lib.nso_murmur3_seed0(0, 0) == c_h0

    for length in lengths:
        # Include high-bit bytes (0x80..0xFF) to prove zero-extension on tail bytes
        if length <= 67:
            payload = bytes((0x80 + ((i * 37 + length * 13) & 0x7F)) for i in range(length))
        else:
            payload = rng.randbytes(length)

        # Test unaligned guest offsets (+0, +1, +2, +3) for small lengths; +0 and +1 for huge
        aligns = [0, 1, 2, 3] if length <= 67 else [0, 1]
        for al in aligns:
            off = buf_off + al
            ctypes.memmove(arena_ptr + off, payload, length)
            ga = guest_lo + off
            host_addr = arena_ptr + off

            # seed = 0 entry (0x01025220) with upper-32 garbage in x1
            py_h0 = py_murmur3_32(payload, 0)
            c_h0 = lib.test_murmur3_seed0(ga, 0xCAFEBABE00000000 | length)
            be_h0 = lib.test_murmur3_be_sim(host_addr, length, 0)
            assert c_h0 == py_h0 and (c_h0 >> 32) == 0, (
                f"seed0 len={length} al={al}: c={c_h0:#x} py={py_h0:#x}"
            )
            assert be_h0 == py_h0, f"be_sim seed0 len={length} al={al}: be={be_h0:#x} py={py_h0:#x}"
            if nso_lib is not None:
                arm_h0 = nso_lib.nso_murmur3_seed0(host_addr, length)
                assert arm_h0 == c_h0, f"NSO seed0 len={length} al={al}: arm={arm_h0:#x} c={c_h0:#x}"
            n_cases += 1

            # explicit seed entry (0x01025230)
            test_seeds = seeds if length <= 67 or al == 0 else [0xDEADBEEF]
            for seed in test_seeds:
                py_h = py_murmur3_32(payload, seed)
                c_h = lib.test_murmur3(
                    ga,
                    0x55AA123400000000 | length,
                    0xFEEDFACE00000000 | seed,
                )
                be_h = lib.test_murmur3_be_sim(host_addr, length, seed)
                assert c_h == py_h and (c_h >> 32) == 0, (
                    f"seeded len={length} al={al} seed={seed:#x}: c={c_h:#x} py={py_h:#x}"
                )
                assert be_h == py_h
                if nso_lib is not None:
                    arm_h = nso_lib.nso_murmur3_seeded(host_addr, length, seed)
                    assert arm_h == c_h, (
                        f"NSO seeded len={length} al={al} seed={seed:#x}: arm={arm_h:#x} c={c_h:#x}"
                    )
                n_cases += 1

    via_nso = "REAL ARM64 main NSO 0x01025220/0x01025230 + " if nso_lib is not None else ""
    print(f"[PASS] MurmurHash3_x86_32: {n_cases} cases 100% bit-exact ({via_nso}BE-sim + Python ref)")


def test_save_stream_crypt(lib, arena_ptr: int, guest_lo: int) -> None:
    rng = random.Random(0x5A7E2026)

    # Arena layout for AES-CTR streaming tests:
    #   +0x0100: key (16B)
    #   +0x0120: iv  (16B)
    #   +0x0140: sp  (16B, holds src_sz)
    #   +0x0200: alt_dst (for dst != src fallback)
    #   +0x2000: shadow save buffer (up to 1.2 MiB)
    key_off = 0x0100
    iv_off = 0x0120
    sp_off = 0x0140
    alt_off = 0x0200
    shadow_off = 0x2000

    key_ga = guest_lo + key_off
    iv_ga = guest_lo + iv_off
    sp_ga = guest_lo + sp_off
    alt_ga = guest_lo + alt_off
    shadow_ga = guest_lo + shadow_off

    LR_ENC = 0x01F29744
    LR_DEC = 0x01F297A0

    # Test multiple IVs including counter carry across 64-bit and 128-bit boundaries
    test_vectors = [
        ("standard_1.1MiB", rng.randbytes(16), rng.randbytes(16), 1100003),
        ("carry_low64", bytes.fromhex("2b7e151628aed2a6abf7158809cf4f3c"),
         bytes.fromhex("0001020304050607fffffffffffffffd"), 200007),
        ("carry_128wrap", bytes.fromhex("000102030405060708090a0b0c0d0e0f"),
         bytes.fromhex("fffffffffffffffffffffffffffffffe"), 100513),
    ]

    unaligned_offsets = [0, 1, 7, 15, 16, 17, 31, 4096, 100003]
    total_reads = 0

    for name, key, iv, size in test_vectors:
        plain = rng.randbytes(size)
        expected_ct = ref_aes128_ctr(key, iv, plain)

        # Cross-check first vector with openssl enc -aes-128-ctr as well
        if name == "standard_1.1MiB":
            proc = subprocess.run(
                ["openssl", "enc", "-aes-128-ctr", "-K", key.hex(), "-iv", iv.hex()],
                input=plain,
                capture_output=True,
                check=True,
            )
            assert proc.stdout == expected_ct, "openssl vs cryptography mismatch"

        ctypes.memmove(arena_ptr + key_off, key, 16)
        ctypes.memmove(arena_ptr + iv_off, iv, 16)
        ctypes.memmove(arena_ptr + shadow_off, plain, size)

        lib.test_set_tid(42)

        # 1. Guest calls EncryptAes128CtrPartial at lr=0x01f29744 (in-place, src_off=0)
        ret = lib.test_aes_ctr_partial(
            shadow_ga, size, key_ga, 16, iv_ga, 16, 0, shadow_ga, size, sp_ga, LR_ENC
        )
        assert ret == size, f"{name}: encrypt ret={ret} != {size}"

        # Live guest RAM MUST remain 100% plaintext!
        live = ctypes.string_at(arena_ptr + shadow_off, size)
        assert live == plain, f"{name}: live guest RAM was mutated!"

        # 2a. Single full-buffer read
        out_full = (ctypes.c_uint8 * size)()
        handled = lib.save_stream_crypt_read(out_full, shadow_ga, size)
        assert handled == 1
        assert bytes(out_full) == expected_ct, f"{name}: single-chunk mismatch"
        total_reads += 1

        # 2b. Multi-chunk 512 KiB reads (matching SaveDataFile::write f_1f20400)
        chunked = bytearray(size)
        pos = 0
        while pos < size:
            chunk = min(0x80000, size - pos)
            tmp = (ctypes.c_uint8 * chunk)()
            assert lib.save_stream_crypt_read(tmp, shadow_ga + pos, chunk) == 1
            chunked[pos : pos + chunk] = bytes(tmp)
            pos += chunk
            total_reads += 1
        assert bytes(chunked) == expected_ct, f"{name}: 512 KiB multi-chunk mismatch"

        # 2c. Arbitrary unaligned byte offsets & lengths
        for off in unaligned_offsets:
            if off >= size:
                continue
            for rlen in [0, 1, 2, 7, 15, 16, 17, 31, 35, 512, min(4099, size - off)]:
                if off + rlen > size:
                    continue
                tmp = (ctypes.c_uint8 * max(1, rlen))()
                assert lib.save_stream_crypt_read(tmp, shadow_ga + off, rlen) == 1
                if rlen > 0:
                    got = bytes(tmp[:rlen])
                    exp = expected_ct[off : off + rlen]
                    assert got == exp, f"{name}: unaligned off={off} len={rlen} mismatch"
                total_reads += 1

        # 3. Guards: wrong thread, out-of-range, straddling end
        probe = (ctypes.c_uint8 * 64)()
        lib.test_set_tid(99)
        assert lib.save_stream_crypt_read(probe, shadow_ga, 64) == 0
        lib.test_set_tid(42)
        assert lib.save_stream_crypt_read(probe, shadow_ga - 1, 16) == 0
        assert lib.save_stream_crypt_read(probe, shadow_ga + size, 1) == 0
        assert lib.save_stream_crypt_read(probe, shadow_ga + size - 8, 16) == 0

        # Concurrent different thread calling LR_ENC must NOT clobber tid=42, and must fall back cleanly
        lib.test_set_tid(99)
        alt_plain = b"concurrent-thread-save-payload-1234567890"
        ctypes.memmove(arena_ptr + alt_off, alt_plain, len(alt_plain))
        assert (
            lib.test_aes_ctr_partial(
                alt_ga, len(alt_plain), key_ga, 16, iv_ga, 16, 0, alt_ga, len(alt_plain), sp_ga, LR_ENC
            )
            == len(alt_plain)
        )
        # Thread 99 fell back to real in-place encrypt
        assert ctypes.string_at(arena_ptr + alt_off, len(alt_plain)) == ref_aes128_ctr(key, iv, alt_plain)
        # Thread 99's matching LR_DEC decrypts back to plaintext
        assert (
            lib.test_aes_ctr_partial(
                alt_ga, len(alt_plain), key_ga, 16, iv_ga, 16, 0, alt_ga, len(alt_plain), sp_ga, LR_DEC
            )
            == len(alt_plain)
        )
        assert ctypes.string_at(arena_ptr + alt_off, len(alt_plain)) == alt_plain
        # Thread 42's stream crypt is still active and intact!
        lib.test_set_tid(42)
        assert lib.save_stream_crypt_read(probe, shadow_ga + 17, 64) == 1
        assert bytes(probe) == expected_ct[17 : 17 + 64]

        # 4. Guest calls DecryptAes128CtrPartial at lr=0x01f297a0
        ret = lib.test_aes_ctr_partial(
            shadow_ga, size, key_ga, 16, iv_ga, 16, 0, shadow_ga, size, sp_ga, LR_DEC
        )
        assert ret == size
        # Live guest RAM is STILL untouched plaintext, and stream crypt is now inactive
        assert ctypes.string_at(arena_ptr + shadow_off, size) == plain
        assert lib.save_stream_crypt_read(probe, shadow_ga, 64) == 0

    # 5. Safety guards: aborted write overwrite + fallback on src_off != 0 / dst != src
    lib.test_set_tid(42)
    key1, iv1 = rng.randbytes(16), rng.randbytes(16)
    key2, iv2 = rng.randbytes(16), rng.randbytes(16)
    p1 = rng.randbytes(256)
    ctypes.memmove(arena_ptr + shadow_off, p1, len(p1))
    ctypes.memmove(arena_ptr + key_off, key1, 16)
    ctypes.memmove(arena_ptr + iv_off, iv1, 16)
    lib.test_aes_ctr_partial(shadow_ga, 256, key_ga, 16, iv_ga, 16, 0, shadow_ga, 256, sp_ga, LR_ENC)
    # Aborted write (no LR_DEC), start new LR_ENC on same tid with key2/iv2
    ctypes.memmove(arena_ptr + key_off, key2, 16)
    ctypes.memmove(arena_ptr + iv_off, iv2, 16)
    lib.test_aes_ctr_partial(shadow_ga, 256, key_ga, 16, iv_ga, 16, 0, shadow_ga, 256, sp_ga, LR_ENC)
    out = (ctypes.c_uint8 * 256)()
    assert lib.save_stream_crypt_read(out, shadow_ga, 256) == 1
    assert bytes(out) == ref_aes128_ctr(key2, iv2, p1)

    # LR_ENC with src_off != 0 must clear active and fall back to normal partial encrypt
    lib.test_aes_ctr_partial(shadow_ga + 13, 64, key_ga, 16, iv_ga, 16, 13, shadow_ga + 13, 64, sp_ga, LR_ENC)
    assert lib.save_stream_crypt_read(out, shadow_ga, 64) == 0
    assert ctypes.string_at(arena_ptr + shadow_off + 13, 64) == ref_aes128_ctr(key2, iv2, p1)[13 : 13 + 64]

    # LR_ENC with dst != src must clear active and fall back to normal encrypt
    ctypes.memmove(arena_ptr + shadow_off, p1, len(p1))
    lib.test_aes_ctr_partial(shadow_ga, 256, key_ga, 16, iv_ga, 16, 0, shadow_ga, 256, sp_ga, LR_ENC)
    lib.test_aes_ctr_partial(alt_ga, 64, key_ga, 16, iv_ga, 16, 0, shadow_ga, 64, sp_ga, LR_ENC)
    assert lib.save_stream_crypt_read(out, shadow_ga, 64) == 0
    assert ctypes.string_at(arena_ptr + alt_off, 64) == ref_aes128_ctr(key2, iv2, p1[:64])

    print(
        f"[PASS] Streaming AES-128-CTR: {total_reads} stream reads (single/512KiB/unaligned/carry) "
        f"+ guards 100% bit-exact (live RAM untouched)"
    )


def test_save_stream_crypt_query_apply(lib, arena_ptr: int, guest_lo: int) -> None:
    """Prove save_stream_crypt_query() + save_stream_crypt_apply() (both out-of-place
    and in-place dst == src) are 100% bit-identical to save_stream_crypt_read() and
    cryptography AES-128-CTR across arbitrary offsets, lengths, and 64/128-bit counter carries."""
    assert ctypes.sizeof(SaveCryptParamsStruct) == 200, (
        f"SaveCryptParams size={ctypes.sizeof(SaveCryptParamsStruct)} != 200"
    )
    rng = random.Random(0x5A7E2027)
    key_off = 0x0100
    iv_off = 0x0120
    sp_off = 0x0140
    shadow_off = 0x2000

    key_ga = guest_lo + key_off
    iv_ga = guest_lo + iv_off
    sp_ga = guest_lo + sp_off
    shadow_ga = guest_lo + shadow_off

    LR_ENC = 0x01F29744
    LR_DEC = 0x01F297A0

    vectors = [
        ("std_300k", rng.randbytes(16), rng.randbytes(16), 300117),
        ("carry64", bytes.fromhex("2b7e151628aed2a6abf7158809cf4f3c"),
         bytes.fromhex("0001020304050607fffffffffffffffd"), 150019),
        ("wrap128", bytes.fromhex("000102030405060708090a0b0c0d0e0f"),
         bytes.fromhex("fffffffffffffffffffffffffffffffe"), 140029),
    ]

    total_checks = 0
    for name, key, iv, size in vectors:
        plain = rng.randbytes(size)
        expected_ct = ref_aes128_ctr(key, iv, plain)
        ctypes.memmove(arena_ptr + key_off, key, 16)
        ctypes.memmove(arena_ptr + iv_off, iv, 16)
        ctypes.memmove(arena_ptr + shadow_off, plain, size)

        lib.test_set_tid(7)
        params = SaveCryptParamsStruct()
        # Inactive guard
        assert lib.save_stream_crypt_query(shadow_ga, size, ctypes.byref(params)) == 0

        # Activate streaming crypt
        assert (
            lib.test_aes_ctr_partial(
                shadow_ga, size, key_ga, 16, iv_ga, 16, 0, shadow_ga, size, sp_ga, LR_ENC
            )
            == size
        )

        # Guards: wrong tid, out-of-bounds, straddling end, uint64 wrap
        lib.test_set_tid(8)
        assert lib.save_stream_crypt_query(shadow_ga, 64, ctypes.byref(params)) == 0
        lib.test_set_tid(7)
        assert lib.save_stream_crypt_query(shadow_ga - 1, 16, ctypes.byref(params)) == 0
        assert lib.save_stream_crypt_query(shadow_ga + size, 1, ctypes.byref(params)) == 0
        assert lib.save_stream_crypt_query(shadow_ga + size - 8, 16, ctypes.byref(params)) == 0
        assert lib.save_stream_crypt_query(shadow_ga, size + 1, ctypes.byref(params)) == 0
        # out == NULL probe
        assert lib.save_stream_crypt_query(shadow_ga, size, None) == 1

        # Query at multiple base offsets, then apply at arbitrary rel_off & lengths (separate + in-place)
        for base_off in [0, 1, 15, 16, 17, 65535, 65536]:
            if base_off >= size:
                continue
            qlen = size - base_off
            assert lib.save_stream_crypt_query(shadow_ga + base_off, qlen, ctypes.byref(params)) == 1
            assert params.base_byte_off == base_off

            for rel_off in [0, 1, 7, 15, 16, 17, 31, 4096, 65535, 65536, 65537]:
                if base_off + rel_off >= size:
                    continue
                for rlen in [0, 1, 3, 15, 16, 17, 33, 4099, min(65539, size - base_off - rel_off)]:
                    if base_off + rel_off + rlen > size:
                        continue
                    abs_off = base_off + rel_off
                    src_slice = plain[abs_off : abs_off + rlen]
                    src_buf = (ctypes.c_uint8 * max(1, rlen))()
                    dst_buf = (ctypes.c_uint8 * max(1, rlen))()
                    ref_read_buf = (ctypes.c_uint8 * max(1, rlen))()
                    if rlen > 0:
                        ctypes.memmove(src_buf, src_slice, rlen)

                    # Out-of-place dst != src
                    lib.save_stream_crypt_apply(ctypes.byref(params), rel_off, dst_buf, src_buf, rlen)
                    # Reference save_stream_crypt_read
                    assert lib.save_stream_crypt_read(ref_read_buf, shadow_ga + abs_off, rlen) == 1
                    if rlen > 0:
                        got = bytes(dst_buf[:rlen])
                        exp = expected_ct[abs_off : abs_off + rlen]
                        assert got == exp, f"{name}: out-of-place mismatch base={base_off} rel={rel_off} len={rlen}"
                        assert got == bytes(ref_read_buf[:rlen])

                    # In-place dst == src
                    lib.save_stream_crypt_apply(ctypes.byref(params), rel_off, src_buf, src_buf, rlen)
                    if rlen > 0:
                        assert bytes(src_buf[:rlen]) == expected_ct[abs_off : abs_off + rlen], (
                            f"{name}: in-place mismatch base={base_off} rel={rel_off} len={rlen}"
                        )
                    total_checks += 1

        # Deactivate & verify query returns 0
        assert (
            lib.test_aes_ctr_partial(
                shadow_ga, size, key_ga, 16, iv_ga, 16, 0, shadow_ga, size, sp_ga, LR_DEC
            )
            == size
        )
        assert lib.save_stream_crypt_query(shadow_ga, 16, ctypes.byref(params)) == 0

    print(
        f"[PASS] save_stream_crypt_query/apply: {total_checks} out-of-place & in-place checks "
        f"100% bit-identical to save_stream_crypt_read + AES-128-CTR"
    )


def _find_host_lz4_flags() -> tuple[list[str], list[str]] | None:
    candidates = [
        (Path("/opt/homebrew/opt/lz4/include"), Path("/opt/homebrew/opt/lz4/lib")),
        (Path("/opt/homebrew/include"), Path("/opt/homebrew/lib")),
        (Path("/usr/local/opt/lz4/include"), Path("/usr/local/lib")),
        (Path("/usr/include"), Path("/usr/lib")),
    ]
    for inc, libdir in candidates:
        if (inc / "lz4.h").is_file():
            return ([f"-I{inc}"], [f"-L{libdir}", "-llz4", f"-Wl,-rpath,{libdir}"])
    return None


def test_fs_wiiu_lz4_save_pipeline(tmpdir: Path) -> None:
    """Compile and execute the REAL runtime/services/fs_wiiu.c + runtime/hle/libc_hle.c +
    runtime/core/wiiu_platform.c on host to prove:
      1. SaveLz4Buf (BLK_ZERO / BLK_LZ4 / BLK_RAW) + deferred Core-2 AES-128-CTR bit-exactness
         across 512 KiB chunks, odd non-64 KiB chunk boundaries, and live-RAM mutation (zero TOCTOU).
      2. Read-after-write overlay (shared_sb->is_lz4 + has_crypt) bit-exact without stalling Core 2.
      3. Realistic 23.0 MiB 5-star save compression ratio & slab footprint.
      4. Lazy CoW on OpenFile(Write), SetSize(0), multi-chunk full overwrite, and genuine partial write.
      5. Two-pass atomic batch ordering in mount_commit() (data files strictly before *Header.dat).
      6. g_save_quota_dirty 0 ms idle fast-path & clean shutdown."""
    lz4_flags = _find_host_lz4_flags()
    if lz4_flags is None:
        print("[SKIP] host liblz4 not found; skipping host fs_wiiu.c integration test")
        return
    inc_lz4, ld_lz4 = lz4_flags

    harness_c = tmpdir / "fs_lz4_harness.c"
    harness_c.write_text(
        r'''
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "guest_mem.h"
#include "hle_registry.h"
#include "rt.h"
#include "wiiu_platform.h"
#include "acnh_telemetry.h"

uint8_t    *g_guest_arena = NULL;
size_t      g_guest_arena_size = 0;
uint8_t    *g_guest_base = NULL;
const char *g_romfs_dir = NULL;
const char *g_save_dir = NULL;

static uint32_t s_test_tid = 1u;
uint32_t kernel_current_thread_handle(void) { return s_test_tid; }
void rt_fatal_trace(void) { abort(); }
uint64_t hle_register(const char *name, HostFn fn) { (void)name; (void)fn; return 0; }
void hle_register_impl(const char *name, HostFn fn) { (void)name; (void)fn; }
void hle_override(uint64_t addr, HostFn fn, const char *name) { (void)addr; (void)fn; (void)name; }
HostFn dispatch_lookup(uint64_t addr) { (void)addr; return NULL; }
void rt_dispatch(Cpu *c) { (void)c; }
void hle_register_ipc_service(const char *name, HleServiceHandler fn) { (void)name; (void)fn; }
void acnh_clock_tick(AcnhClockId id) { (void)id; }
void acnh_clock_set(AcnhClockId id, uint64_t v) { (void)id; (void)v; }
uint64_t acnh_clock_get(AcnhClockId id) { (void)id; return 0; }
const char *wiiu_log_last_fatal(void);

HleService *hle_service_new(const char *name, HleServiceHandler fn, void *state) {
    HleService *s = (HleService *)calloc(1, sizeof *s);
    if (!s) return NULL;
    s->name = name;
    s->handler = fn;
    s->state = state;
    s->refs = 1;
    return s;
}

void hle_service_release(HleService *s) {
    if (!s) return;
    if (__atomic_sub_fetch(&s->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        if (s->on_close) s->on_close(s);
        free(s);
    }
}

void hle_ipc_return_object(HleIpcResp *resp, HleService *s) {
    if (resp && resp->nobjects < 8) {
        resp->objects[resp->nobjects++] = s;
    }
}

extern void hle_aes128_ctr_partial(Cpu *c);

// Include the REAL fs_wiiu.c so we exercise production code AND inspect internal invariants!
#include "runtime/services/fs_wiiu.c"

void *fs_test_init(size_t arena_sz, const char *save_dir) {
    free(g_guest_arena);
    g_guest_arena = (uint8_t *)calloc(1, arena_sz);
    g_guest_arena_size = arena_sz;
    g_guest_base = g_guest_arena - (size_t)GUEST_LO;
    g_save_dir = strdup(save_dir);
    return g_guest_arena;
}

uint64_t fs_test_guest_lo(void) { return GUEST_LO; }
void fs_test_set_tid(uint32_t tid) { s_test_tid = tid; }

uint64_t fs_test_aes_ctr_partial(uint64_t dst_ga, uint64_t dst_sz,
                                 uint64_t key_ga, uint64_t key_sz,
                                 uint64_t iv_ga,  uint64_t iv_sz,
                                 int64_t  src_off,
                                 uint64_t src_ga, uint64_t src_sz,
                                 uint64_t sp_ga,  uint64_t lr) {
    Cpu c;
    memset(&c, 0, sizeof c);
    c.mem = g_guest_base;
    c.x[0] = dst_ga;
    c.x[1] = dst_sz;
    c.x[2] = key_ga;
    c.x[3] = key_sz;
    c.x[4] = iv_ga;
    c.x[5] = iv_sz;
    c.x[6] = (uint64_t)src_off;
    c.x[7] = src_ga;
    c.sp   = sp_ga;
    c.x[30] = lr;
    g_st64(sp_ga, src_sz);
    hle_aes128_ctr_partial(&c);
    return c.x[0];
}

void *fs_test_mount(const char *sub, int journaled) {
    return (void *)open_save_mount(sub, journaled != 0);
}

void fs_test_close_svc(void *svc) {
    hle_service_release((HleService *)svc);
}

uint32_t fs_test_create_file(void *mnt_svc, uint64_t path_ga, int64_t sz) {
    HleService *s = (HleService *)mnt_svc;
    uint8_t in[24];
    memset(in, 0, sizeof in);
    le_st64(in + 8, (uint64_t)sz);
    HleIpcReq req;
    HleIpcResp resp;
    memset(&req, 0, sizeof req);
    memset(&resp, 0, sizeof resp);
    req.cmd = 0;
    req.data = in;
    req.data_size = sizeof in;
    req.nx = 1;
    req.x[0].addr = path_ga;
    req.x[0].size = 0x301;
    s->handler(s, &req, &resp);
    return resp.result;
}

void *fs_test_open_file(void *mnt_svc, uint64_t path_ga, uint32_t mode, uint32_t *out_res) {
    HleService *s = (HleService *)mnt_svc;
    uint8_t in[8];
    memset(in, 0, sizeof in);
    le_st32(in + 0, mode);
    HleIpcReq req;
    HleIpcResp resp;
    memset(&req, 0, sizeof req);
    memset(&resp, 0, sizeof resp);
    req.cmd = 8;
    req.data = in;
    req.data_size = sizeof in;
    req.nx = 1;
    req.x[0].addr = path_ga;
    req.x[0].size = 0x301;
    s->handler(s, &req, &resp);
    if (out_res) *out_res = resp.result;
    return (resp.result == 0u && resp.nobjects > 0) ? (void *)resp.objects[0] : NULL;
}

uint32_t fs_test_file_write(void *f_svc, int64_t off, uint64_t buf_ga, int64_t sz) {
    HleService *s = (HleService *)f_svc;
    uint8_t in[24];
    memset(in, 0, sizeof in);
    le_st64(in + 8, (uint64_t)off);
    le_st64(in + 16, (uint64_t)sz);
    HleIpcReq req;
    HleIpcResp resp;
    memset(&req, 0, sizeof req);
    memset(&resp, 0, sizeof resp);
    req.cmd = 1;
    req.data = in;
    req.data_size = sizeof in;
    req.na = 1;
    req.a[0].addr = buf_ga;
    req.a[0].size = (uint64_t)sz;
    s->handler(s, &req, &resp);
    return resp.result;
}

int64_t fs_test_file_read(void *f_svc, int64_t off, uint64_t dst_ga, int64_t sz, uint32_t *out_res) {
    HleService *s = (HleService *)f_svc;
    uint8_t in[24];
    memset(in, 0, sizeof in);
    le_st64(in + 8, (uint64_t)off);
    le_st64(in + 16, (uint64_t)sz);
    HleIpcReq req;
    HleIpcResp resp;
    memset(&req, 0, sizeof req);
    memset(&resp, 0, sizeof resp);
    req.cmd = 0;
    req.data = in;
    req.data_size = sizeof in;
    req.nb = 1;
    req.b[0].addr = dst_ga;
    req.b[0].size = (uint64_t)sz;
    s->handler(s, &req, &resp);
    if (out_res) *out_res = resp.result;
    return (int64_t)le_ld64(resp.data);
}

uint32_t fs_test_file_flush(void *f_svc) {
    HleService *s = (HleService *)f_svc;
    HleIpcReq req;
    HleIpcResp resp;
    memset(&req, 0, sizeof req);
    memset(&resp, 0, sizeof resp);
    req.cmd = 2;
    s->handler(s, &req, &resp);
    return resp.result;
}

uint32_t fs_test_file_set_size(void *f_svc, int64_t nsz) {
    HleService *s = (HleService *)f_svc;
    uint8_t in[8];
    le_st64(in, (uint64_t)nsz);
    HleIpcReq req;
    HleIpcResp resp;
    memset(&req, 0, sizeof req);
    memset(&resp, 0, sizeof resp);
    req.cmd = 3;
    req.data = in;
    req.data_size = sizeof in;
    s->handler(s, &req, &resp);
    return resp.result;
}

int64_t fs_test_file_get_size(void *f_svc) {
    HleService *s = (HleService *)f_svc;
    HleIpcReq req;
    HleIpcResp resp;
    memset(&req, 0, sizeof req);
    memset(&resp, 0, sizeof resp);
    req.cmd = 4;
    s->handler(s, &req, &resp);
    return (int64_t)le_ld64(resp.data);
}

uint32_t fs_test_mount_commit(void *mnt_svc) {
    HleService *s = (HleService *)mnt_svc;
    HleIpcReq req;
    HleIpcResp resp;
    memset(&req, 0, sizeof req);
    memset(&resp, 0, sizeof resp);
    req.cmd = 10;
    s->handler(s, &req, &resp);
    return resp.result;
}

// Inspection helpers for tests
int fs_test_file_lz4_stats(void *f_svc, uint32_t *out_is_lz4, uint32_t *out_has_crypt,
                           uint32_t *out_nblocks, uint32_t *out_nslabs,
                           uint64_t *out_comp_bytes, uint32_t *out_zero_blks,
                           uint32_t *out_lz4_blks, uint32_t *out_raw_blks,
                           uint32_t *out_needs_cow) {
    HleService *s = (HleService *)f_svc;
    WiiuFile *f = (WiiuFile *)s->state;
    if (!f) return 0;
    if (out_needs_cow) *out_needs_cow = f->needs_cow ? 1u : 0u;
    SaveBuf *sb = f->lz4_sb ? f->lz4_sb : f->shared_sb;
    if (!sb) {
        if (out_is_lz4) *out_is_lz4 = 0;
        return 0;
    }
    if (out_is_lz4)    *out_is_lz4    = sb->is_lz4 ? 1u : 0u;
    if (out_has_crypt) *out_has_crypt = sb->has_crypt ? 1u : 0u;
    if (sb->is_lz4) {
        if (out_nblocks)    *out_nblocks    = sb->lz4.nblocks;
        if (out_nslabs)     *out_nslabs     = sb->lz4.nslabs;
        if (out_comp_bytes) *out_comp_bytes = (uint64_t)sb->lz4.comp_bytes;
        uint32_t z = 0, l = 0, r = 0;
        for (uint32_t i = 0; i < sb->lz4.nblocks; i++) {
            if (sb->lz4.blocks[i].kind == SAVE_BLK_ZERO) z++;
            else if (sb->lz4.blocks[i].kind == SAVE_BLK_LZ4) l++;
            else if (sb->lz4.blocks[i].kind == SAVE_BLK_RAW) r++;
        }
        if (out_zero_blks) *out_zero_blks = z;
        if (out_lz4_blks)  *out_lz4_blks  = l;
        if (out_raw_blks)  *out_raw_blks  = r;
    }
    return 1;
}

// Pause/resume Core 2 worker deterministically by holding g_save_io_mtx (for queue-order & overlay tests!)
void fs_test_pause_io(void) {
    save_store_init();
    if (g_save_io_mtx) wiiu_mutex_lock(g_save_io_mtx);
}
void fs_test_resume_io(void) {
    if (g_save_io_mtx) wiiu_mutex_unlock(g_save_io_mtx);
}

int fs_test_snapshot_queue_paths(char *out_buf, size_t cap) {
    if (!g_save_mtx || !out_buf || cap == 0) return 0;
    out_buf[0] = '\0';
    size_t pos = 0;
    wiiu_mutex_lock(g_save_mtx);
    int n = g_save_q_count;
    for (int k = 0; k < n; k++) {
        int idx = (g_save_q_head + k) % SAVE_QUEUE_MAX;
        const char *p = g_save_q[idx].path;
        const char *slash = strrchr(p, '/');
        const char *base = slash ? slash + 1 : p;
        int w = snprintf(out_buf + pos, cap - pos, "%s%s", k ? "," : "", base);
        if (w > 0 && (size_t)w < cap - pos) pos += (size_t)w;
    }
    wiiu_mutex_unlock(g_save_mtx);
    return n;
}

uint32_t fs_test_quota_dirty(void) {
    return __atomic_load_n(&g_save_quota_dirty, __ATOMIC_ACQUIRE);
}

uint32_t fs_test_buf_ram_bytes(void) {
    return fs_atomic_load_u32(&g_save_buf_ram_bytes);
}

int fs_test_staged_entry_info(void *mnt_svc, const char *rel_path,
                              uint32_t *out_has_sb, uint32_t *out_is_lz4,
                              uint32_t *out_has_crypt, uint32_t *out_disk_staged,
                              uint64_t *out_size) {
    HleService *s = (HleService *)mnt_svc;
    WiiuMount *m = (WiiuMount *)s->state;
    if (!m || !rel_path) return 0;
    char full[512];
    make_host_path(m, rel_path, full, sizeof full);
    StagedEntry *se = mount_find_staged(m, full, false);
    if (!se || se->deleted) return 0;
    if (out_has_sb)      *out_has_sb      = se->sb ? 1u : 0u;
    if (out_is_lz4)      *out_is_lz4      = (se->sb && se->sb->is_lz4) ? 1u : 0u;
    if (out_has_crypt)   *out_has_crypt   = (se->sb && se->sb->has_crypt) ? 1u : 0u;
    if (out_disk_staged) *out_disk_staged = se->disk_staged ? 1u : 0u;
    if (out_size)        *out_size        = (uint64_t)se->size;
    return 1;
}

int fs_test_queue_job_info(const char *base_name,
                           uint32_t *out_is_lz4, uint32_t *out_has_crypt,
                           uint32_t *out_has_stage, uint64_t *out_size) {
    if (!g_save_mtx || !base_name) return 0;
    int found = 0;
    wiiu_mutex_lock(g_save_mtx);
    for (int k = 0; k < g_save_q_count; k++) {
        int idx = (g_save_q_head + k) % SAVE_QUEUE_MAX;
        const char *p = g_save_q[idx].path;
        const char *slash = strrchr(p, '/');
        const char *base = slash ? slash + 1 : p;
        if (strcmp(base, base_name) == 0) {
            if (out_is_lz4)    *out_is_lz4    = (g_save_q[idx].buf && g_save_q[idx].buf->is_lz4) ? 1u : 0u;
            if (out_has_crypt) *out_has_crypt = (g_save_q[idx].buf && g_save_q[idx].buf->has_crypt) ? 1u : 0u;
            if (out_has_stage) *out_has_stage = (g_save_q[idx].stage_path[0] != '\0') ? 1u : 0u;
            if (out_size)      *out_size      = (uint64_t)g_save_q[idx].size;
            found = 1;
            break;
        }
    }
    wiiu_mutex_unlock(g_save_mtx);
    return found;
}

// Exercise belt-and-suspenders path: simulate dirty=true on an unmutated cow_sb handle
void fs_test_force_dirty_unmutated(void *f_svc) {
    HleService *s = (HleService *)f_svc;
    WiiuFile *f = (WiiuFile *)s->state;
    if (f) f->dirty = true;
}

void fs_test_flush_saves(void) { fs_wiiu_flush_saves(); }
void fs_test_flush_saves_bounded(uint64_t ns) { fs_wiiu_flush_saves_bounded(ns); }
void fs_test_shutdown(void) { fs_wiiu_shutdown_bounded(2000000000ull); }
'''
    )

    dylib_path = tmpdir / "libfs_lz4_test.dylib"
    subprocess.run(
        [
            "cc",
            "-O2",
            "-shared",
            "-fPIC",
            "-Wall",
            "-Wextra",
            "-Wno-unused-parameter",
            "-Wno-unused-function",
            "-Wno-sign-compare",
            f"-I{ROOT}",
            f"-I{ROOT / 'runtime/include'}",
            *inc_lz4,
            str(LIBC_HLE_C),
            str(ROOT / "runtime/core/wiiu_platform.c"),
            str(harness_c),
            *ld_lz4,
            "-lz",
            "-lm",
            "-lpthread",
            "-o",
            str(dylib_path),
        ],
        check=True,
    )

    lib = ctypes.CDLL(str(dylib_path))
    lib.fs_test_init.argtypes = [ctypes.c_size_t, ctypes.c_char_p]
    lib.fs_test_init.restype = ctypes.c_void_p
    lib.fs_test_guest_lo.argtypes = []
    lib.fs_test_guest_lo.restype = ctypes.c_uint64
    lib.fs_test_set_tid.argtypes = [ctypes.c_uint32]
    lib.fs_test_aes_ctr_partial.argtypes = [
        ctypes.c_uint64, ctypes.c_uint64,
        ctypes.c_uint64, ctypes.c_uint64,
        ctypes.c_uint64, ctypes.c_uint64,
        ctypes.c_int64,
        ctypes.c_uint64, ctypes.c_uint64,
        ctypes.c_uint64, ctypes.c_uint64,
    ]
    lib.fs_test_aes_ctr_partial.restype = ctypes.c_uint64
    lib.fs_test_mount.argtypes = [ctypes.c_char_p, ctypes.c_int]
    lib.fs_test_mount.restype = ctypes.c_void_p
    lib.fs_test_close_svc.argtypes = [ctypes.c_void_p]
    lib.fs_test_create_file.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.c_int64]
    lib.fs_test_create_file.restype = ctypes.c_uint32
    lib.fs_test_open_file.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint32)]
    lib.fs_test_open_file.restype = ctypes.c_void_p
    lib.fs_test_file_write.argtypes = [ctypes.c_void_p, ctypes.c_int64, ctypes.c_uint64, ctypes.c_int64]
    lib.fs_test_file_write.restype = ctypes.c_uint32
    lib.fs_test_file_read.argtypes = [
        ctypes.c_void_p, ctypes.c_int64, ctypes.c_uint64, ctypes.c_int64, ctypes.POINTER(ctypes.c_uint32)
    ]
    lib.fs_test_file_read.restype = ctypes.c_int64
    lib.fs_test_file_flush.argtypes = [ctypes.c_void_p]
    lib.fs_test_file_flush.restype = ctypes.c_uint32
    lib.fs_test_file_set_size.argtypes = [ctypes.c_void_p, ctypes.c_int64]
    lib.fs_test_file_set_size.restype = ctypes.c_uint32
    lib.fs_test_file_get_size.argtypes = [ctypes.c_void_p]
    lib.fs_test_file_get_size.restype = ctypes.c_int64
    lib.fs_test_mount_commit.argtypes = [ctypes.c_void_p]
    lib.fs_test_mount_commit.restype = ctypes.c_uint32
    lib.fs_test_file_lz4_stats.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint64),
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32),
    ]
    lib.fs_test_file_lz4_stats.restype = ctypes.c_int
    lib.fs_test_pause_io.argtypes = []
    lib.fs_test_resume_io.argtypes = []
    lib.fs_test_snapshot_queue_paths.argtypes = [ctypes.c_char_p, ctypes.c_size_t]
    lib.fs_test_snapshot_queue_paths.restype = ctypes.c_int
    lib.fs_test_quota_dirty.argtypes = []
    lib.fs_test_quota_dirty.restype = ctypes.c_uint32
    lib.fs_test_buf_ram_bytes.argtypes = []
    lib.fs_test_buf_ram_bytes.restype = ctypes.c_uint32
    lib.fs_test_staged_entry_info.argtypes = [
        ctypes.c_void_p,
        ctypes.c_char_p,
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint64),
    ]
    lib.fs_test_staged_entry_info.restype = ctypes.c_int
    lib.fs_test_queue_job_info.argtypes = [
        ctypes.c_char_p,
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint64),
    ]
    lib.fs_test_queue_job_info.restype = ctypes.c_int
    lib.fs_test_force_dirty_unmutated.argtypes = [ctypes.c_void_p]
    lib.fs_test_flush_saves.argtypes = []
    lib.fs_test_flush_saves_bounded.argtypes = [ctypes.c_uint64]
    lib.fs_test_shutdown.argtypes = []

    save_root = tmpdir / "save_root"
    save_root.mkdir()
    # 32 MiB guest arena:
    #   +0x0100: key (16B)
    #   +0x0120: iv  (16B)
    #   +0x0140: sp  (16B)
    #   +0x0200: path string (512B)
    #   +0x1000: write buffer (up to 16 MiB)
    #   +0x1100000: readback buffer (up to 14 MiB)
    arena_ptr = lib.fs_test_init(32 * 1024 * 1024, str(save_root).encode())
    guest_lo = lib.fs_test_guest_lo()

    key_off = 0x0100
    iv_off = 0x0120
    sp_off = 0x0140
    path_off = 0x0200
    wr_off = 0x1000
    rd_off = 0x1100000

    key_ga = guest_lo + key_off
    iv_ga = guest_lo + iv_off
    sp_ga = guest_lo + sp_off
    path_ga = guest_lo + path_off
    wr_ga = guest_lo + wr_off
    rd_ga = guest_lo + rd_off

    LR_ENC = 0x01F29744
    LR_DEC = 0x01F297A0
    rng = random.Random(0xAC445555)

    def put_path(name: str) -> None:
        b = name.encode() + b"\x00"
        ctypes.memmove(arena_ptr + path_off, b, len(b))

    def read_file_slice(f_svc, off: int, length: int) -> bytes:
        res = ctypes.c_uint32(0)
        got = lib.fs_test_file_read(f_svc, off, rd_ga, length, ctypes.byref(res))
        assert res.value == 0, f"Read failed res={res.value:#x}"
        assert got == length, f"Read short: got={got} != {length}"
        return ctypes.string_at(arena_ptr + rd_off, length)

    def get_lz4_stats(f_svc):
        is_lz4 = ctypes.c_uint32(0)
        has_crypt = ctypes.c_uint32(0)
        nblocks = ctypes.c_uint32(0)
        nslabs = ctypes.c_uint32(0)
        comp_bytes = ctypes.c_uint64(0)
        z_blks = ctypes.c_uint32(0)
        l_blks = ctypes.c_uint32(0)
        r_blks = ctypes.c_uint32(0)
        needs_cow = ctypes.c_uint32(0)
        lib.fs_test_file_lz4_stats(
            f_svc,
            ctypes.byref(is_lz4), ctypes.byref(has_crypt),
            ctypes.byref(nblocks), ctypes.byref(nslabs), ctypes.byref(comp_bytes),
            ctypes.byref(z_blks), ctypes.byref(l_blks), ctypes.byref(r_blks),
            ctypes.byref(needs_cow),
        )
        return {
            "is_lz4": is_lz4.value,
            "has_crypt": has_crypt.value,
            "nblocks": nblocks.value,
            "nslabs": nslabs.value,
            "comp_bytes": comp_bytes.value,
            "zero": z_blks.value,
            "lz4": l_blks.value,
            "raw": r_blks.value,
            "needs_cow": needs_cow.value,
        }

    lib.fs_test_set_tid(11)
    mnt = lib.fs_test_mount(b"save_1", 1)
    assert mnt

    try:
        # ---- Case 1: Mixed ZERO / LZ4 / RAW blocks + 512 KiB chunks + TOCTOU live mutation
        #              + Read-after-write overlay BEFORE & AFTER Commit (with Core 2 paused)!
        blk_zero = b"\x00" * 65536
        blk_comp = (b"ACNH_ISLAND_TILE_RECORD_V100____" * 2048)[:65536]
        blk_raw = rng.randbytes(65536)
        blk_tail = (b"TAIL_PATTERN_1234" * 200)[:3333] + rng.randbytes(1111)
        plain_mixed = (
            blk_zero + blk_comp + blk_raw + blk_zero + blk_comp + blk_raw + blk_zero + blk_comp + blk_zero + blk_tail
        )
        size_mixed = len(plain_mixed)
        key1 = rng.randbytes(16)
        iv1 = bytes.fromhex("0001020304050607fffffffffffffffd")  # 64-bit carry wrap!
        exp_mixed_ct = ref_aes128_ctr(key1, iv1, plain_mixed)

        ctypes.memmove(arena_ptr + key_off, key1, 16)
        ctypes.memmove(arena_ptr + iv_off, iv1, 16)
        ctypes.memmove(arena_ptr + wr_off, plain_mixed, size_mixed)

        put_path("/mixed.dat")
        assert lib.fs_test_create_file(mnt, path_ga, size_mixed) == 0
        res = ctypes.c_uint32(0)
        f = lib.fs_test_open_file(mnt, path_ga, 3, ctypes.byref(res))
        assert f and res.value == 0

        assert lib.fs_test_aes_ctr_partial(wr_ga, size_mixed, key_ga, 16, iv_ga, 16, 0, wr_ga, size_mixed, sp_ga, LR_ENC) == size_mixed
        # Write in 512 KiB chunks matching SaveDataFile::write!
        pos = 0
        while pos < size_mixed:
            take = min(0x80000, size_mixed - pos)
            assert lib.fs_test_file_write(f, pos, wr_ga + pos, take) == 0
            pos += take

        # Live guest RAM MUST remain 100% plaintext!
        assert ctypes.string_at(arena_ptr + wr_off, size_mixed) == plain_mixed
        st = get_lz4_stats(f)
        assert st["is_lz4"] == 1 and st["has_crypt"] == 1
        assert st["zero"] >= 4 and st["lz4"] >= 3 and st["raw"] >= 2, f"unexpected block mix: {st}"

        assert lib.fs_test_file_flush(f) == 0
        assert lib.fs_test_aes_ctr_partial(wr_ga, size_mixed, key_ga, 16, iv_ga, 16, 0, wr_ga, size_mixed, sp_ga, LR_DEC) == size_mixed
        # Mutate live guest RAM immediately to prove ZERO TOCTOU corruption!
        ctypes.memset(arena_ptr + wr_off, 0xAA, size_mixed)
        lib.fs_test_close_svc(f)

        # Read-after-write BEFORE Commit (from StagedEntry->sb) across block boundaries!
        fr_staged = lib.fs_test_open_file(mnt, path_ga, 1, ctypes.byref(res))
        assert fr_staged and res.value == 0
        assert get_lz4_stats(fr_staged)["is_lz4"] == 1
        for roff, rlen in [
            (0, 17), (15, 33), (65530, 20), (131060, 40), (196600, 30),
            (65536 - 7, 131072 + 19), (size_mixed - 100, 100), (0, size_mixed),
        ]:
            assert read_file_slice(fr_staged, roff, rlen) == exp_mixed_ct[roff : roff + rlen], (
                f"staged RAW overlay mismatch off={roff} len={rlen}"
            )
        lib.fs_test_close_svc(fr_staged)

        # Pause Core 2 I/O -> Commit -> verify live SaveOverlayEntry read-after-write while queued!
        lib.fs_test_pause_io()
        assert lib.fs_test_mount_commit(mnt) == 0
        fr_ov = lib.fs_test_open_file(mnt, path_ga, 1, ctypes.byref(res))
        assert fr_ov and res.value == 0
        assert get_lz4_stats(fr_ov)["is_lz4"] == 1
        for roff, rlen in [
            (0, 1), (1, 15), (65535, 65538), (131071, 65539), (0, size_mixed),
        ]:
            assert read_file_slice(fr_ov, roff, rlen) == exp_mixed_ct[roff : roff + rlen], (
                f"SaveOverlayEntry RAW mismatch off={roff} len={rlen}"
            )
        lib.fs_test_close_svc(fr_ov)
        lib.fs_test_resume_io()
        lib.fs_test_flush_saves()

        # Verify on-disk ciphertext is 100% bit-exact!
        disk_mixed = (save_root / "save_1/mixed.dat").read_bytes()
        assert disk_mixed == exp_mixed_ct, "on-disk mixed.dat ciphertext mismatch!"

        # ---- Case 2: Non-64 KiB odd chunk append boundaries (70000 + 70000 + 70000 + 1234)
        plain_odd = blk_comp + rng.randbytes(65536) + blk_zero + rng.randbytes(14626)
        size_odd = len(plain_odd)
        key2 = rng.randbytes(16)
        iv2 = bytes.fromhex("fffffffffffffffffffffffffffffffe")  # 128-bit wrap!
        exp_odd_ct = ref_aes128_ctr(key2, iv2, plain_odd)
        ctypes.memmove(arena_ptr + key_off, key2, 16)
        ctypes.memmove(arena_ptr + iv_off, iv2, 16)
        ctypes.memmove(arena_ptr + wr_off, plain_odd, size_odd)

        put_path("/odd_chunks.dat")
        assert lib.fs_test_create_file(mnt, path_ga, size_odd) == 0
        f = lib.fs_test_open_file(mnt, path_ga, 3, ctypes.byref(res))
        assert f and res.value == 0
        assert lib.fs_test_aes_ctr_partial(wr_ga, size_odd, key_ga, 16, iv_ga, 16, 0, wr_ga, size_odd, sp_ga, LR_ENC) == size_odd
        pos = 0
        for step in [70000, 70000, 70000, size_odd - 210000]:
            assert lib.fs_test_file_write(f, pos, wr_ga + pos, step) == 0
            pos += step
        assert lib.fs_test_file_flush(f) == 0
        assert lib.fs_test_aes_ctr_partial(wr_ga, size_odd, key_ga, 16, iv_ga, 16, 0, wr_ga, size_odd, sp_ga, LR_DEC) == size_odd
        lib.fs_test_close_svc(f)
        assert lib.fs_test_mount_commit(mnt) == 0
        lib.fs_test_flush_saves()
        assert (save_root / "save_1/odd_chunks.dat").read_bytes() == exp_odd_ct

        # ---- Case 3: Lazy CoW on OpenFile(Write), multi-chunk full overwrite, SetSize(0), partial write
        # 3a: Open existing /mixed.dat (needs_cow=1), overwrite in 64 KiB chunks WITHOUT SetSize(0)
        plain_new = blk_zero * 5 + blk_comp * 4 + blk_tail
        assert len(plain_new) == size_mixed
        exp_new_ct = ref_aes128_ctr(key1, iv1, plain_new)
        ctypes.memmove(arena_ptr + key_off, key1, 16)
        ctypes.memmove(arena_ptr + iv_off, iv1, 16)
        ctypes.memmove(arena_ptr + wr_off, plain_new, size_mixed)

        put_path("/mixed.dat")
        f = lib.fs_test_open_file(mnt, path_ga, 3, ctypes.byref(res))
        assert f and res.value == 0
        assert get_lz4_stats(f)["needs_cow"] == 1, "OpenFile(Write) must use lazy CoW!"
        assert lib.fs_test_aes_ctr_partial(wr_ga, size_mixed, key_ga, 16, iv_ga, 16, 0, wr_ga, size_mixed, sp_ga, LR_ENC) == size_mixed
        pos = 0
        while pos < size_mixed:
            take = min(65536, size_mixed - pos)
            assert lib.fs_test_file_write(f, pos, wr_ga + pos, take) == 0
            pos += take
        assert get_lz4_stats(f)["needs_cow"] == 0, "Full overwrite must clear needs_cow!"
        assert lib.fs_test_file_flush(f) == 0
        assert lib.fs_test_aes_ctr_partial(wr_ga, size_mixed, key_ga, 16, iv_ga, 16, 0, wr_ga, size_mixed, sp_ga, LR_DEC) == size_mixed
        lib.fs_test_close_svc(f)
        assert lib.fs_test_mount_commit(mnt) == 0
        lib.fs_test_flush_saves()
        assert (save_root / "save_1/mixed.dat").read_bytes() == exp_new_ct

        # 3b: SetSize(0) clears needs_cow + write smaller 131,111 B file
        small_new = blk_comp + blk_zero + b"END!" * 10
        small_new = small_new[:131111]
        ctypes.memmove(arena_ptr + wr_off, small_new, len(small_new))
        f = lib.fs_test_open_file(mnt, path_ga, 3, ctypes.byref(res))
        assert f and res.value == 0
        assert get_lz4_stats(f)["needs_cow"] == 1
        assert lib.fs_test_file_set_size(f, 0) == 0
        assert get_lz4_stats(f)["needs_cow"] == 0, "SetSize(0) must clear needs_cow!"
        assert lib.fs_test_file_write(f, 0, wr_ga, len(small_new)) == 0
        assert lib.fs_test_file_flush(f) == 0
        lib.fs_test_close_svc(f)
        assert lib.fs_test_mount_commit(mnt) == 0
        lib.fs_test_flush_saves()
        assert (save_root / "save_1/mixed.dat").read_bytes() == small_new

        # 3c: Genuine partial write at off=100000, len=1234 lazily materializes CoW & preserves prefix+suffix!
        patch = rng.randbytes(1234)
        ctypes.memmove(arena_ptr + wr_off, patch, len(patch))
        f = lib.fs_test_open_file(mnt, path_ga, 3, ctypes.byref(res))
        assert f and res.value == 0
        assert get_lz4_stats(f)["needs_cow"] == 1
        assert lib.fs_test_file_write(f, 100000, wr_ga, len(patch)) == 0
        assert get_lz4_stats(f)["needs_cow"] == 0
        assert lib.fs_test_file_flush(f) == 0
        lib.fs_test_close_svc(f)
        assert lib.fs_test_mount_commit(mnt) == 0
        lib.fs_test_flush_saves()
        exp_patched = small_new[:100000] + patch + small_new[101234:]
        assert (save_root / "save_1/mixed.dat").read_bytes() == exp_patched

        # ---- Case 4: Two-pass atomic batch ordering in mount_commit() (data BEFORE *Header.dat!)
        # Stage headers FIRST, data files SECOND -> assert queue has data files strictly FIRST!
        hdr_bytes = b"HDR!" * 192  # 768 B (< 64 KiB)
        data_bytes = blk_zero + blk_comp  # 128 KiB (SaveLz4Buf)
        for fname, payload in [
            ("/mainHeader.dat", hdr_bytes),
            ("/personalHeader.dat", hdr_bytes),
            ("/main.dat", data_bytes),
            ("/personal.dat", data_bytes),
        ]:
            put_path(fname)
            ctypes.memmove(arena_ptr + wr_off, payload, len(payload))
            assert lib.fs_test_create_file(mnt, path_ga, len(payload)) == 0
            fh = lib.fs_test_open_file(mnt, path_ga, 3, ctypes.byref(res))
            assert fh and res.value == 0
            assert lib.fs_test_file_write(fh, 0, wr_ga, len(payload)) == 0
            assert lib.fs_test_file_flush(fh) == 0
            lib.fs_test_close_svc(fh)

        # Enqueue a barrier job while I/O is paused so ACNHSaveC2 stays blocked on job 0
        # while we inspect the exact FIFO order of our 4 batch jobs in g_save_q!
        lib.fs_test_pause_io()
        put_path("/_barrier.bin")
        ctypes.memmove(arena_ptr + wr_off, b"B", 1)
        mnt_unj = lib.fs_test_mount(b"save_1", 0)
        assert lib.fs_test_create_file(mnt_unj, path_ga, 1) == 0
        lib.fs_test_close_svc(mnt_unj)
        # Wait briefly until worker pops _barrier.bin and blocks on g_save_io_mtx
        import time
        t0 = time.monotonic()
        qbuf = ctypes.create_string_buffer(512)
        while time.monotonic() - t0 < 1.0:
            if lib.fs_test_snapshot_queue_paths(qbuf, 512) == 0:
                break
            time.sleep(0.002)

        assert lib.fs_test_mount_commit(mnt) == 0
        qn = lib.fs_test_snapshot_queue_paths(qbuf, 512)
        order = qbuf.value.decode().split(",") if qn > 0 else []
        assert order == ["main.dat", "personal.dat", "mainHeader.dat", "personalHeader.dat"], (
            f"Atomic batch order violated! Got: {order}"
        )
        lib.fs_test_resume_io()
        lib.fs_test_flush_saves()

        # Verify g_save_quota_dirty == 0 and idle flush is instant
        assert lib.fs_test_quota_dirty() == 0
        assert lib.fs_test_buf_ram_bytes() == 0
        t_idle = time.monotonic()
        lib.fs_test_flush_saves()
        lib.fs_test_flush_saves_bounded(100_000_000)
        idle_ms = (time.monotonic() - t_idle) * 1000.0
        assert idle_ms < 50.0, f"Idle flush took {idle_ms:.1f} ms"

        # ---- Case 5: Synthetic 23.0 MiB 5-star save compression ratio + bit-exact encryption!
        def make_5star_save(total_len: int, seed: int) -> bytes:
            r = random.Random(seed)
            out = bytearray(total_len)
            # ~90% zero blocks + ~10% structured repetitive island/furniture/villager records
            rec = bytearray(256)
            for i in range(0, 256, 8):
                struct.pack_into("<II", rec, i, 0x1000 + (i // 8), seed ^ (i * 17))
            for blk_off in range(0, total_len, 65536):
                if (blk_off // 65536) % 10 == 0:
                    end_off = min(blk_off + 65536, total_len)
                    # Mix structured records with small unique fields
                    pos_b = blk_off
                    while pos_b < end_off:
                        take = min(256, end_off - pos_b)
                        out[pos_b : pos_b + take] = rec[:take]
                        pos_b += take
                    if end_off - blk_off >= 32:
                        out[blk_off : blk_off + 16] = r.randbytes(16)
            return bytes(out)

        total_raw_5star = 0
        total_comp_5star = 0
        total_slabs_5star = 0
        save_specs = [
            ("/main.dat", 0xAC0938, 101),       # 10.75 MiB
            ("/postbox.dat", 0xB44580, 202),    # 11.27 MiB
            ("/personal.dat", 0x100000, 303),   # 1.00 MiB (total = 23.02 MiB)
        ]
        expected_5star = {}
        for fname, flen, fseed in save_specs:
            pbytes = make_5star_save(flen, fseed)
            k = rng.randbytes(16)
            iv = rng.randbytes(16)
            expected_5star[fname] = ref_aes128_ctr(k, iv, pbytes)
            ctypes.memmove(arena_ptr + key_off, k, 16)
            ctypes.memmove(arena_ptr + iv_off, iv, 16)
            ctypes.memmove(arena_ptr + wr_off, pbytes, flen)

            put_path(fname)
            if fname == "/postbox.dat":
                assert lib.fs_test_create_file(mnt, path_ga, flen) == 0
            fh = lib.fs_test_open_file(mnt, path_ga, 3, ctypes.byref(res))
            assert fh and res.value == 0
            assert lib.fs_test_file_set_size(fh, 0) == 0
            assert lib.fs_test_aes_ctr_partial(wr_ga, flen, key_ga, 16, iv_ga, 16, 0, wr_ga, flen, sp_ga, LR_ENC) == flen
            pos = 0
            while pos < flen:
                take = min(0x80000, flen - pos)
                assert lib.fs_test_file_write(fh, pos, wr_ga + pos, take) == 0
                pos += take
            s5 = get_lz4_stats(fh)
            assert s5["is_lz4"] == 1 and s5["has_crypt"] == 1
            total_raw_5star += flen
            total_comp_5star += s5["comp_bytes"]
            total_slabs_5star += s5["nslabs"]
            assert lib.fs_test_file_flush(fh) == 0
            assert lib.fs_test_aes_ctr_partial(wr_ga, flen, key_ga, 16, iv_ga, 16, 0, wr_ga, flen, sp_ga, LR_DEC) == flen
            lib.fs_test_close_svc(fh)

        ratio = total_raw_5star / max(1, total_comp_5star)
        assert ratio >= 20.0, f"5-star LZ4 ratio too low: {ratio:.1f}x"
        assert total_slabs_5star <= 16, f"Too many 64 KiB slabs for 5-star save: {total_slabs_5star}"

        assert lib.fs_test_mount_commit(mnt) == 0
        lib.fs_test_flush_saves()
        for fname, exp_ct in expected_5star.items():
            disk_ct = (save_root / "save_1" / fname.lstrip("/")).read_bytes()
            assert disk_ct == exp_ct, f"5-star {fname} on-disk ciphertext mismatch!"
        assert lib.fs_test_quota_dirty() == 0
        assert lib.fs_test_buf_ram_bytes() == 0

        # ---- Case 6 (Wave W.3): ACNH f_1f21350 SetSize(exact_same_size) + same-size edits + resizes!
        def get_staged_info(rel_path: str):
            has_sb = ctypes.c_uint32(0)
            is_lz4 = ctypes.c_uint32(0)
            has_crypt = ctypes.c_uint32(0)
            disk_staged = ctypes.c_uint32(0)
            sz = ctypes.c_uint64(0)
            ok = lib.fs_test_staged_entry_info(
                mnt, rel_path.encode(),
                ctypes.byref(has_sb), ctypes.byref(is_lz4), ctypes.byref(has_crypt),
                ctypes.byref(disk_staged), ctypes.byref(sz),
            )
            return {
                "found": ok,
                "has_sb": has_sb.value,
                "is_lz4": is_lz4.value,
                "has_crypt": has_crypt.value,
                "disk_staged": disk_staged.value,
                "size": sz.value,
            }

        def get_queue_job_info(base_name: str):
            is_lz4 = ctypes.c_uint32(0)
            has_crypt = ctypes.c_uint32(0)
            has_stage = ctypes.c_uint32(0)
            sz = ctypes.c_uint64(0)
            ok = lib.fs_test_queue_job_info(
                base_name.encode(),
                ctypes.byref(is_lz4), ctypes.byref(has_crypt),
                ctypes.byref(has_stage), ctypes.byref(sz),
            )
            return {
                "found": ok,
                "is_lz4": is_lz4.value,
                "has_crypt": has_crypt.value,
                "has_stage": has_stage.value,
                "size": sz.value,
            }

        def make_murmur_framed_payload(total_len: int, body_seed: int) -> bytes:
            """Construct an ACNH-like payload with embedded Murmur3_x86_32 checksum at [0..4)."""
            r = random.Random(body_seed)
            raw = bytearray(total_len)
            # Mix compressible records + unique random header/tail so LZ4 activates realistically
            rec = (f"W33_SAVE_{body_seed:08x}".encode() * 4096)[:65536]
            for blk_off in range(0, total_len, 65536):
                end_off = min(blk_off + 65536, total_len)
                if (blk_off // 65536) % 2 == 0:
                    raw[blk_off:end_off] = rec[: end_off - blk_off]
                # else leave all-zero block
            raw[4:68] = r.randbytes(64)
            raw[total_len - 32 : total_len] = r.randbytes(32)
            h = py_murmur3_32(bytes(raw[4:]), 0)
            struct.pack_into("<I", raw, 0, h)
            return bytes(raw)

        def verify_murmur_framed(plain_bytes: bytes, tag: str) -> None:
            stored = struct.unpack_from("<I", plain_bytes, 0)[0]
            calc = py_murmur3_32(plain_bytes[4:], 0)
            assert stored == calc, f"{tag}: Murmur3 mismatch stored={stored:#x} calc={calc:#x}"

        # 6a: Write -> Flush -> Close -> OpenFile(Write) -> SetSize(exact_same_size) -> Close -> Commit
        #     Exact ACNH f_1f21350 sequence! SaveLz4Buf MUST stay intact, ZERO .acnh.stage created,
        #     and Core-2 async SaveLz4Buf + deferred AES-CTR job MUST be enqueued!
        w3_size = 262144 + 137  # 256 KiB + odd tail
        w3_plain = make_murmur_framed_payload(w3_size, 0x3301)
        w3_key = rng.randbytes(16)
        w3_iv = rng.randbytes(16)
        w3_exp_ct = ref_aes128_ctr(w3_key, w3_iv, w3_plain)
        ctypes.memmove(arena_ptr + key_off, w3_key, 16)
        ctypes.memmove(arena_ptr + iv_off, w3_iv, 16)
        ctypes.memmove(arena_ptr + wr_off, w3_plain, w3_size)

        put_path("/w3_noop.dat")
        assert lib.fs_test_create_file(mnt, path_ga, w3_size) == 0
        fh = lib.fs_test_open_file(mnt, path_ga, 3, ctypes.byref(res))
        assert fh and res.value == 0
        assert lib.fs_test_aes_ctr_partial(wr_ga, w3_size, key_ga, 16, iv_ga, 16, 0, wr_ga, w3_size, sp_ga, LR_ENC) == w3_size
        assert lib.fs_test_file_write(fh, 0, wr_ga, w3_size) == 0
        assert lib.fs_test_file_flush(fh) == 0
        # Also verify same-handle Flush -> SetSize(exact_same_size) does not materialize!
        assert lib.fs_test_file_set_size(fh, w3_size) == 0
        assert lib.fs_test_aes_ctr_partial(wr_ga, w3_size, key_ga, 16, iv_ga, 16, 0, wr_ga, w3_size, sp_ga, LR_DEC) == w3_size
        lib.fs_test_close_svc(fh)

        # Now run exact ACNH f_1f21350 follow-up: OpenFile(Write) -> SetSize(exact_same_size) -> Close!
        fh2 = lib.fs_test_open_file(mnt, path_ga, 2, ctypes.byref(res))
        assert fh2 and res.value == 0
        assert lib.fs_test_file_get_size(fh2) == w3_size
        assert get_lz4_stats(fh2)["needs_cow"] == 1
        assert lib.fs_test_file_set_size(fh2, w3_size) == 0
        lib.fs_test_close_svc(fh2)

        # Also exercise belt-and-suspenders: OpenFile(Write) -> force dirty without mutation -> Flush & Close!
        fh_bs = lib.fs_test_open_file(mnt, path_ga, 2, ctypes.byref(res))
        assert fh_bs and res.value == 0
        lib.fs_test_force_dirty_unmutated(fh_bs)
        assert lib.fs_test_file_flush(fh_bs) == 0
        lib.fs_test_force_dirty_unmutated(fh_bs)
        lib.fs_test_close_svc(fh_bs)

        # Assert StagedEntry STILL holds SaveLz4Buf + deferred AES-CTR and ZERO .acnh.stage file exists!
        se_info = get_staged_info("/w3_noop.dat")
        assert se_info == {
            "found": 1, "has_sb": 1, "is_lz4": 1, "has_crypt": 1, "disk_staged": 0, "size": w3_size
        }, f"6a StagedEntry corrupted/materialized! Got: {se_info}"
        assert not (save_root / "save_1/w3_noop.dat.acnh.stage").exists(), (
            "6a synchronously materialized .acnh.stage on Core 1!"
        )

        # Pause Core 2 with barrier -> Commit -> prove queued Core-2 job is SaveLz4Buf + crypt, NOT stage!
        lib.fs_test_pause_io()
        put_path("/_w3_bar.bin")
        mnt_bar = lib.fs_test_mount(b"save_1", 0)
        assert lib.fs_test_create_file(mnt_bar, path_ga, 1) == 0
        lib.fs_test_close_svc(mnt_bar)
        t0 = time.monotonic()
        while time.monotonic() - t0 < 1.0:
            if lib.fs_test_snapshot_queue_paths(qbuf, 512) == 0:
                break
            time.sleep(0.002)

        assert lib.fs_test_mount_commit(mnt) == 0
        qinfo = get_queue_job_info("w3_noop.dat")
        assert qinfo == {
            "found": 1, "is_lz4": 1, "has_crypt": 1, "has_stage": 0, "size": w3_size
        }, f"6a Core-2 job did NOT use SaveLz4Buf async path! Got: {qinfo}"

        # Read-after-commit coherence while Core 2 is still paused!
        put_path("/w3_noop.dat")
        fr_rac = lib.fs_test_open_file(mnt, path_ga, 1, ctypes.byref(res))
        assert fr_rac and res.value == 0
        assert read_file_slice(fr_rac, 0, w3_size) == w3_exp_ct
        lib.fs_test_close_svc(fr_rac)

        lib.fs_test_resume_io()
        lib.fs_test_flush_saves()
        disk_w3 = (save_root / "save_1/w3_noop.dat").read_bytes()
        assert disk_w3 == w3_exp_ct, "6a on-disk ciphertext mismatch!"
        dec_w3 = ref_aes128_ctr(w3_key, w3_iv, disk_w3)
        assert dec_w3 == w3_plain
        verify_murmur_framed(dec_w3, "6a")

        # 6b: Write -> Flush -> Close -> OpenFile(Write) -> Write(modified_bytes, exact_same_size) -> Close -> Commit
        #     Subcase 6b-i: Full same-size encrypted overwrite
        w3_plain_v2 = make_murmur_framed_payload(w3_size, 0x3302)
        w3_exp_ct_v2 = ref_aes128_ctr(w3_key, w3_iv, w3_plain_v2)
        ctypes.memmove(arena_ptr + key_off, w3_key, 16)
        ctypes.memmove(arena_ptr + iv_off, w3_iv, 16)
        ctypes.memmove(arena_ptr + wr_off, w3_plain, w3_size)

        put_path("/w3_edit_full.dat")
        assert lib.fs_test_create_file(mnt, path_ga, w3_size) == 0
        fh = lib.fs_test_open_file(mnt, path_ga, 3, ctypes.byref(res))
        assert lib.fs_test_aes_ctr_partial(wr_ga, w3_size, key_ga, 16, iv_ga, 16, 0, wr_ga, w3_size, sp_ga, LR_ENC) == w3_size
        assert lib.fs_test_file_write(fh, 0, wr_ga, w3_size) == 0
        assert lib.fs_test_file_flush(fh) == 0
        assert lib.fs_test_aes_ctr_partial(wr_ga, w3_size, key_ga, 16, iv_ga, 16, 0, wr_ga, w3_size, sp_ga, LR_DEC) == w3_size
        lib.fs_test_close_svc(fh)

        # Re-open staged SaveLz4Buf writable and overwrite exact same size with modified bytes!
        ctypes.memmove(arena_ptr + wr_off, w3_plain_v2, w3_size)
        fh = lib.fs_test_open_file(mnt, path_ga, 2, ctypes.byref(res))
        assert lib.fs_test_aes_ctr_partial(wr_ga, w3_size, key_ga, 16, iv_ga, 16, 0, wr_ga, w3_size, sp_ga, LR_ENC) == w3_size
        assert lib.fs_test_file_write(fh, 0, wr_ga, w3_size) == 0
        assert lib.fs_test_aes_ctr_partial(wr_ga, w3_size, key_ga, 16, iv_ga, 16, 0, wr_ga, w3_size, sp_ga, LR_DEC) == w3_size
        lib.fs_test_close_svc(fh)
        assert lib.fs_test_mount_commit(mnt) == 0
        lib.fs_test_flush_saves()
        disk_v2 = (save_root / "save_1/w3_edit_full.dat").read_bytes()
        assert disk_v2 == w3_exp_ct_v2
        dec_v2 = ref_aes128_ctr(w3_key, w3_iv, disk_v2)
        assert dec_v2 == w3_plain_v2
        verify_murmur_framed(dec_v2, "6b-full")

        #     Subcase 6b-ii: Partial in-place same-size edit (mid-file) on staged SaveLz4Buf!
        put_path("/w3_edit_mid.dat")
        w3_raw_plain = make_murmur_framed_payload(w3_size, 0x3303)
        ctypes.memmove(arena_ptr + wr_off, w3_raw_plain, w3_size)
        assert lib.fs_test_create_file(mnt, path_ga, w3_size) == 0
        fh = lib.fs_test_open_file(mnt, path_ga, 3, ctypes.byref(res))
        assert lib.fs_test_file_write(fh, 0, wr_ga, w3_size) == 0
        assert lib.fs_test_file_flush(fh) == 0
        lib.fs_test_close_svc(fh)
        assert get_staged_info("/w3_edit_mid.dat")["is_lz4"] == 1

        # Re-open staged SaveLz4Buf writable, patch mid-file + update Murmur3 header at off=0, keeping exact same size!
        mid_off = 70000
        mid_patch = rng.randbytes(4096)
        exp_mid = bytearray(w3_raw_plain)
        exp_mid[mid_off : mid_off + len(mid_patch)] = mid_patch
        new_h = py_murmur3_32(bytes(exp_mid[4:]), 0)
        struct.pack_into("<I", exp_mid, 0, new_h)
        exp_mid_bytes = bytes(exp_mid)

        fh = lib.fs_test_open_file(mnt, path_ga, 2, ctypes.byref(res))
        ctypes.memmove(arena_ptr + wr_off, mid_patch, len(mid_patch))
        assert lib.fs_test_file_write(fh, mid_off, wr_ga, len(mid_patch)) == 0
        ctypes.memmove(arena_ptr + wr_off, struct.pack("<I", new_h), 4)
        assert lib.fs_test_file_write(fh, 0, wr_ga, 4) == 0
        assert lib.fs_test_file_get_size(fh) == w3_size
        lib.fs_test_close_svc(fh)
        assert lib.fs_test_mount_commit(mnt) == 0
        lib.fs_test_flush_saves()
        disk_mid = (save_root / "save_1/w3_edit_mid.dat").read_bytes()
        assert disk_mid == exp_mid_bytes, "6b-mid in-place same-size edit lost or corrupted!"
        verify_murmur_framed(disk_mid, "6b-mid")

        #     Subcase 6b-iii: Partial prefix same-size edit (off=0, 65536 B on 256 KiB+137 staged SaveLz4Buf)!
        put_path("/w3_edit_pfx.dat")
        ctypes.memmove(arena_ptr + wr_off, w3_raw_plain, w3_size)
        assert lib.fs_test_create_file(mnt, path_ga, w3_size) == 0
        fh = lib.fs_test_open_file(mnt, path_ga, 3, ctypes.byref(res))
        assert lib.fs_test_file_write(fh, 0, wr_ga, w3_size) == 0
        assert lib.fs_test_file_flush(fh) == 0
        lib.fs_test_close_svc(fh)

        pfx_patch = bytearray(rng.randbytes(65536))
        exp_pfx = bytearray(w3_raw_plain)
        exp_pfx[0:65536] = pfx_patch
        pfx_h = py_murmur3_32(bytes(exp_pfx[4:]), 0)
        struct.pack_into("<I", pfx_patch, 0, pfx_h)
        struct.pack_into("<I", exp_pfx, 0, pfx_h)
        fh = lib.fs_test_open_file(mnt, path_ga, 2, ctypes.byref(res))
        ctypes.memmove(arena_ptr + wr_off, bytes(pfx_patch), 65536)
        assert lib.fs_test_file_write(fh, 0, wr_ga, 65536) == 0
        assert lib.fs_test_file_get_size(fh) == w3_size
        lib.fs_test_close_svc(fh)
        assert lib.fs_test_mount_commit(mnt) == 0
        lib.fs_test_flush_saves()
        disk_pfx = (save_root / "save_1/w3_edit_pfx.dat").read_bytes()
        assert disk_pfx == bytes(exp_pfx), "6b-pfx partial prefix same-size edit mismatch!"
        verify_murmur_framed(disk_pfx, "6b-pfx")

        # 6c: OpenFile(Write) -> SetSize(different_size) -> Close -> Commit
        #     Covers shrink (>=64K), grow (zero-pad), shrink (<64K), AND truncate->re-extend back to orig size!
        rsz_orig = 200000
        rsz_plain = make_murmur_framed_payload(rsz_orig, 0x3304)
        rsz_key = rng.randbytes(16)
        rsz_iv = rng.randbytes(16)
        rsz_ct = ref_aes128_ctr(rsz_key, rsz_iv, rsz_plain)
        ctypes.memmove(arena_ptr + key_off, rsz_key, 16)
        ctypes.memmove(arena_ptr + iv_off, rsz_iv, 16)
        ctypes.memmove(arena_ptr + wr_off, rsz_plain, rsz_orig)

        put_path("/w3_resize.dat")
        assert lib.fs_test_create_file(mnt, path_ga, rsz_orig) == 0
        fh = lib.fs_test_open_file(mnt, path_ga, 3, ctypes.byref(res))
        assert lib.fs_test_aes_ctr_partial(wr_ga, rsz_orig, key_ga, 16, iv_ga, 16, 0, wr_ga, rsz_orig, sp_ga, LR_ENC) == rsz_orig
        assert lib.fs_test_file_write(fh, 0, wr_ga, rsz_orig) == 0
        assert lib.fs_test_file_flush(fh) == 0
        assert lib.fs_test_aes_ctr_partial(wr_ga, rsz_orig, key_ga, 16, iv_ga, 16, 0, wr_ga, rsz_orig, sp_ga, LR_DEC) == rsz_orig
        lib.fs_test_close_svc(fh)

        # 6c-i: Shrink staged SaveLz4Buf 200,000 -> 100,000
        fh = lib.fs_test_open_file(mnt, path_ga, 2, ctypes.byref(res))
        assert lib.fs_test_file_set_size(fh, 100000) == 0
        lib.fs_test_close_svc(fh)
        assert lib.fs_test_mount_commit(mnt) == 0
        lib.fs_test_flush_saves()
        assert (save_root / "save_1/w3_resize.dat").read_bytes() == rsz_ct[:100000]

        # 6c-ii: Grow 100,000 -> 180,000 (zero-padded tail!)
        fh = lib.fs_test_open_file(mnt, path_ga, 2, ctypes.byref(res))
        assert lib.fs_test_file_set_size(fh, 180000) == 0
        lib.fs_test_close_svc(fh)
        assert lib.fs_test_mount_commit(mnt) == 0
        lib.fs_test_flush_saves()
        assert (save_root / "save_1/w3_resize.dat").read_bytes() == rsz_ct[:100000] + (b"\x00" * 80000)

        # 6c-iii: Shrink across SAVE_LARGE_THRESH (180,000 -> 32,000)
        fh = lib.fs_test_open_file(mnt, path_ga, 2, ctypes.byref(res))
        assert lib.fs_test_file_set_size(fh, 32000) == 0
        lib.fs_test_close_svc(fh)
        assert lib.fs_test_mount_commit(mnt) == 0
        lib.fs_test_flush_saves()
        assert (save_root / "save_1/w3_resize.dat").read_bytes() == rsz_ct[:32000]

        # 6c-iv: Truncate-then-re-extend back to original size on a staged SaveLz4Buf (200K -> 70K -> 200K)
        #        Must zero-fill [70K..200K), NEVER resurrect truncated bytes!
        ctypes.memmove(arena_ptr + wr_off, rsz_plain, rsz_orig)
        fh = lib.fs_test_open_file(mnt, path_ga, 3, ctypes.byref(res))
        assert lib.fs_test_aes_ctr_partial(wr_ga, rsz_orig, key_ga, 16, iv_ga, 16, 0, wr_ga, rsz_orig, sp_ga, LR_ENC) == rsz_orig
        assert lib.fs_test_file_write(fh, 0, wr_ga, rsz_orig) == 0
        assert lib.fs_test_file_flush(fh) == 0
        assert lib.fs_test_aes_ctr_partial(wr_ga, rsz_orig, key_ga, 16, iv_ga, 16, 0, wr_ga, rsz_orig, sp_ga, LR_DEC) == rsz_orig
        lib.fs_test_close_svc(fh)

        fh = lib.fs_test_open_file(mnt, path_ga, 2, ctypes.byref(res))
        assert lib.fs_test_file_set_size(fh, 70000) == 0
        assert lib.fs_test_file_set_size(fh, rsz_orig) == 0
        lib.fs_test_close_svc(fh)
        assert lib.fs_test_mount_commit(mnt) == 0
        lib.fs_test_flush_saves()
        assert (save_root / "save_1/w3_resize.dat").read_bytes() == rsz_ct[:70000] + (b"\x00" * (rsz_orig - 70000))

        # 6d: Back-to-back Commit coalescing must NEVER pull *Header.dat ahead of a later data file!
        lib.fs_test_pause_io()
        for fname, payload in [("/b2b.dat", blk_comp + blk_zero), ("/b2bHeader.dat", hdr_bytes)]:
            put_path(fname)
            ctypes.memmove(arena_ptr + wr_off, payload, len(payload))
            assert lib.fs_test_create_file(mnt, path_ga, len(payload)) == 0
            fh = lib.fs_test_open_file(mnt, path_ga, 3, ctypes.byref(res))
            assert lib.fs_test_file_write(fh, 0, wr_ga, len(payload)) == 0
            assert lib.fs_test_file_flush(fh) == 0
            lib.fs_test_close_svc(fh)
        assert lib.fs_test_mount_commit(mnt) == 0
        # Wait until worker pops b2b.dat (B1) and blocks on g_save_io_mtx, leaving b2bHeader.dat (B1) in queue!
        t0 = time.monotonic()
        while time.monotonic() - t0 < 1.0:
            qn = lib.fs_test_snapshot_queue_paths(qbuf, 512)
            if qn == 1 and qbuf.value.decode() == "b2bHeader.dat":
                break
            time.sleep(0.002)
        # Stage and commit Batch 2 while Batch 1 b2b.dat is in-flight!
        b2b_v2 = blk_zero + blk_comp
        hdr_v2 = b"HD2!" * 192
        for fname, payload in [("/b2b.dat", b2b_v2), ("/b2bHeader.dat", hdr_v2)]:
            put_path(fname)
            ctypes.memmove(arena_ptr + wr_off, payload, len(payload))
            fh = lib.fs_test_open_file(mnt, path_ga, 3, ctypes.byref(res))
            assert lib.fs_test_file_write(fh, 0, wr_ga, len(payload)) == 0
            assert lib.fs_test_file_flush(fh) == 0
            lib.fs_test_close_svc(fh)
        assert lib.fs_test_mount_commit(mnt) == 0
        qn = lib.fs_test_snapshot_queue_paths(qbuf, 512)
        b2b_order = qbuf.value.decode().split(",") if qn > 0 else []
        assert b2b_order == ["b2bHeader.dat", "b2b.dat", "b2bHeader.dat"], (
            f"6d back-to-back Header jumped ahead of data! Got: {b2b_order}"
        )
        lib.fs_test_resume_io()
        lib.fs_test_flush_saves()
        assert (save_root / "save_1/b2b.dat").read_bytes() == b2b_v2
        assert (save_root / "save_1/b2bHeader.dat").read_bytes() == hdr_v2
        assert lib.fs_test_quota_dirty() == 0
        assert lib.fs_test_buf_ram_bytes() == 0

        print(
            f"[PASS] fs_wiiu.c SaveLz4Buf + Deferred AES-CTR + Lazy CoW + Atomic Order: "
            f"23.02 MiB 5-star save -> {total_comp_5star / 1024:.1f} KiB ({ratio:.1f}x, "
            f"{total_slabs_5star} x 64 KiB slabs), SetSize no-op/edit/resize & b2b order 100% verified"
        )
    finally:
        lib.fs_test_close_svc(mnt)
        lib.fs_test_shutdown()


def test_fs_wiiu_mem2_growth() -> None:
    src = FS_WIIU_C.read_text()
    assert "extern int save_stream_crypt_read(uint8_t *dst, uint64_t src_ga, size_t len);" in src
    assert "if (!save_stream_crypt_read(f->buf + off, a->addr, (size_t)sz))" in src
    assert "end >= (1u << 20)" in src

    def old_grow(end: int) -> int:
        ncap = 4096
        while ncap < end:
            ncap *= 2
        return ncap

    def new_grow(end: int) -> int:
        if end >= (1 << 20):
            return (end + 0xFFFF) & ~0xFFFF
        ncap = 4096
        while ncap < end:
            ncap *= 2
        return min(ncap, 1 << 20)

    # Small files still double
    assert new_grow(5000) == 8192
    assert new_grow(600000) == (1 << 20)

    # Large save files (main.dat + postbox.dat)
    main_sz = 0xAC0938
    postbox_sz = 0xB44580
    old_total = old_grow(main_sz) + old_grow(postbox_sz)
    new_total = new_grow(main_sz) + new_grow(postbox_sz)
    saved = old_total - new_total
    assert saved > 9 * 1024 * 1024
    print(
        f"[PASS] fs_wiiu.c MEM2 growth policy: main.dat ({old_grow(main_sz)//1024}K -> {new_grow(main_sz)//1024}K) + "
        f"postbox.dat ({old_grow(postbox_sz)//1024}K -> {new_grow(postbox_sz)//1024}K) = "
        f"saves {saved / (1024 * 1024):.2f} MiB transient MEM2"
    )


def test_ppc_syntax_check() -> None:
    devkitpro = os.environ.get("DEVKITPRO", "/opt/devkitpro")
    cc = Path(devkitpro) / "devkitPPC/bin/powerpc-eabi-gcc"
    if not cc.is_file():
        print(f"[SKIP] powerpc-eabi-gcc not found at {cc}")
        return
    cmd = [
        str(cc),
        "-DESPRESSO",
        "-D__WIIU__",
        "-mcpu=750",
        "-meabi",
        "-mhard-float",
        "-Wa,-m750cl",
        "-O2",
        "-ffunction-sections",
        "-fdata-sections",
        "-fno-exceptions",
        "-fno-jump-tables",
        "-fno-math-errno",
        "-fno-trapping-math",
        "-fno-if-conversion",
        "-fno-if-conversion2",
        "-Wall",
        "-Wextra",
        "-Wno-unused-parameter",
        "-Wno-unused-function",
        "-Wno-sign-compare",
        f"-I{ROOT / 'runtime/include'}",
        f"-I{ROOT / 'runtime/nvn'}",
        f"-I{devkitpro}/wut/include",
        f"-I{devkitpro}/portlibs/wiiu/include",
        f"-I{devkitpro}/portlibs/ppc/include",
        "-fsyntax-only",
        str(LIBC_HLE_C),
        str(FS_WIIU_C),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0 or res.stderr.strip():
        print("powerpc-eabi-gcc stderr:\n", res.stderr, file=sys.stderr)
        raise SystemExit(res.returncode or 1)
    print("[PASS] powerpc-eabi-gcc -fsyntax-only: 0 errors, 0 warnings on libc_hle.c & fs_wiiu.c")


def _aes128_expand_key_py(key: bytes) -> bytes:
    """Standard FIPS-197 AES-128 key expansion (16B key -> 176B round keys)."""
    sbox = (
        0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
        0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
        0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
        0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
        0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
        0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
        0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
        0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
        0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
        0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
        0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
        0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
        0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
        0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
        0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
        0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16,
    )
    rcon = (0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36)
    rk = bytearray(176)
    rk[0:16] = key
    for r in range(10):
        p = r * 16
        c = (r + 1) * 16
        rk[c + 0] = rk[p + 0] ^ sbox[rk[p + 13]] ^ rcon[r]
        rk[c + 1] = rk[p + 1] ^ sbox[rk[p + 14]]
        rk[c + 2] = rk[p + 2] ^ sbox[rk[p + 15]]
        rk[c + 3] = rk[p + 3] ^ sbox[rk[p + 12]]
        for i in range(4, 16):
            rk[c + i] = rk[p + i] ^ rk[c + i - 4]
    return bytes(rk)


def ref_aes128_cbcmac_blocks(key: bytes, blocks: bytes) -> bytes:
    """CBC-MAC over a positive multiple of 16 bytes (IV=0)."""
    assert len(blocks) % 16 == 0
    if not blocks:
        return b"\x00" * 16
    cipher = Cipher(algorithms.AES(key), modes.CBC(b"\x00" * 16))
    enc = cipher.encryptor()
    ct = enc.update(blocks) + enc.finalize()
    return ct[-16:]


def test_aes128_ctr_and_cbcmac_edge_cases(lib, arena_ptr: int, guest_lo: int) -> None:
    """Comprehensive edge-case verification for Wave V hoisted AES-128-CTR & AES-128-CBC-MAC:
      - NIST SP 800-38A F.5.1 CTR-AES128 and RFC 3686 Vector #1
      - All 16 (in_align +0..+3) x (out_align +0..+3) pairs + in-place dst==src at +0..+3
      - 32-bit, 64-bit, 96-bit, and 128-bit counter carry wraparound
      - Partial-block streaming (len = 1, 7, 15, 16, 17, 31, 32, 33, 4097) across chunk boundaries
      - AES-128-CBC-MAC Update + ProcessBlocks (aligned & unaligned, single/multi-block/streaming)."""
    rng = random.Random(0xAE512855)
    key_off = 0x0100
    iv_off = 0x0120
    rk_off = 0x0200       # 176B expanded key
    ctx_off = 0x0300      # CtrModeImpl / CbcMacImpl struct (64B, tested at +0..+3)
    src_base = 0x10000    # 64 KiB
    dst_base = 0x30000    # 64 KiB

    key_ga = guest_lo + key_off
    iv_ga = guest_lo + iv_off
    rk_ga = guest_lo + rk_off

    # 1. Known NIST SP 800-38A F.5.1 (CTR-AES128.Encrypt & Decrypt) + RFC 3686 Vector #1
    nist_key = bytes.fromhex("2b7e151628aed2a6abf7158809cf4f3c")
    nist_iv = bytes.fromhex("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff")
    nist_pt = bytes.fromhex(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52ef"
        "f69f2445df4f9b17ad2b417be66c3710"
    )
    nist_ct = bytes.fromhex(
        "874d6191b620e3261bef6864990db6ce"
        "9806f66b7970fdff8617187bb9fffdff"
        "5ae4df3edbd5d35e5b4f09020db03eab"
        "1e031dda2fbe03d1792170a0f3009cee"
    )
    assert ref_aes128_ctr(nist_key, nist_iv, nist_pt) == nist_ct

    rfc_key = bytes.fromhex("ae6852f8121067cc4bf7a5765577f39e")
    rfc_iv = bytes.fromhex("00000030000000000000000000000001")
    rfc_pt = bytes.fromhex("53696e676c6520626c6f636b206d7367")
    rfc_ct = bytes.fromhex("e4095d4fb7a7b3792d6175a3261311b8")
    assert ref_aes128_ctr(rfc_key, rfc_iv, rfc_pt) == rfc_ct

    for vname, vkey, viv, vpt, vct in [
        ("NIST_F51_enc", nist_key, nist_iv, nist_pt, nist_ct),
        ("NIST_F51_dec", nist_key, nist_iv, nist_ct, nist_pt),
        ("RFC3686_v1", rfc_key, rfc_iv, rfc_pt, rfc_ct),
    ]:
        ctypes.memmove(arena_ptr + key_off, vkey, 16)
        ctypes.memmove(arena_ptr + iv_off, viv, 16)
        ctypes.memmove(arena_ptr + src_base, vpt, len(vpt))
        ctypes.memset(arena_ptr + dst_base, 0xCC, len(vpt))
        ret = lib.test_aes_ctr_oneshot(
            guest_lo + dst_base, len(vpt), key_ga, 16, iv_ga, 16, guest_lo + src_base, len(vpt)
        )
        assert ret == len(vpt)
        assert ctypes.string_at(arena_ptr + dst_base, len(vpt)) == vct, f"{vname} oneshot mismatch"

    # 2. All 16 (in_align +0..+3) x (out_align +0..+3) combinations + in-place dst==src at +0..+3
    #    across partial and multi-block lengths: 1, 7, 15, 16, 17, 31, 32, 33, 64, 4097
    test_lens = [1, 7, 15, 16, 17, 31, 32, 33, 64, 4097]
    align_checks = 0
    key_al = rng.randbytes(16)
    iv_al = bytes.fromhex("0123456789abcdef00000000fffffffe")  # also exercises 32-bit carry!
    full_plain = rng.randbytes(max(test_lens))
    full_ct = ref_aes128_ctr(key_al, iv_al, full_plain)
    ctypes.memmove(arena_ptr + key_off, key_al, 16)
    ctypes.memmove(arena_ptr + iv_off, iv_al, 16)

    for length in test_lens:
        pt = full_plain[:length]
        ct = full_ct[:length]
        for in_al in (0, 1, 2, 3):
            for out_al in (0, 1, 2, 3):
                s_off = src_base + in_al
                d_off = dst_base + out_al
                ctypes.memmove(arena_ptr + s_off, pt, length)
                # Guard canary bytes before/after dst
                ctypes.memset(arena_ptr + d_off - 4, 0x5A, 4)
                ctypes.memset(arena_ptr + d_off + length, 0xA5, 4)
                ret = lib.test_aes_ctr_oneshot(
                    guest_lo + d_off, length, key_ga, 16, iv_ga, 16, guest_lo + s_off, length
                )
                assert ret == length
                assert ctypes.string_at(arena_ptr + d_off, length) == ct, (
                    f"oneshot align in=+{in_al} out=+{out_al} len={length} mismatch"
                )
                assert ctypes.string_at(arena_ptr + d_off - 4, 4) == b"\x5a" * 4
                assert ctypes.string_at(arena_ptr + d_off + length, 4) == b"\xa5" * 4
                align_checks += 1
        # In-place dst == src at +0/+1/+2/+3
        for al in (0, 1, 2, 3):
            p_off = dst_base + al
            ctypes.memmove(arena_ptr + p_off, pt, length)
            ret = lib.test_aes_ctr_oneshot(
                guest_lo + p_off, length, key_ga, 16, iv_ga, 16, guest_lo + p_off, length
            )
            assert ret == length
            assert ctypes.string_at(arena_ptr + p_off, length) == ct, (
                f"in-place align +{al} len={length} mismatch"
            )
            align_checks += 1

    # 3. Exact 32-bit, 64-bit, 96-bit, and 128-bit counter carry wraps via oneshot,
    #    CtrModeImpl::Update (partial-block chunked streaming), and CtrModeImpl::ProcessBlocks!
    carry_cases = [
        ("wrap32",  bytes.fromhex("112233445566778800000000fffffffe")),
        ("wrap32_exact", bytes.fromhex("aabbccddeeff001100000000ffffffff")),
        ("wrap64",  bytes.fromhex("0011223344556677fffffffffffffffe")),
        ("wrap96",  bytes.fromhex("00112233fffffffffffffffffffffffe")),
        ("wrap128", bytes.fromhex("fffffffffffffffffffffffffffffffe")),
        ("wrap128_exact", bytes.fromhex("ffffffffffffffffffffffffffffffff")),
    ]
    chunk_plan = [1, 7, 15, 16, 17, 31, 32, 33, 4097, 1, 15, 16, 17, 64]
    total_stream_len = sum(chunk_plan)  # 4362 bytes (> 272 blocks)
    carry_checks = 0

    for cname, civ in carry_cases:
        ckey = rng.randbytes(16)
        crk = _aes128_expand_key_py(ckey)
        cplain = rng.randbytes(total_stream_len)
        cexpect = ref_aes128_ctr(ckey, civ, cplain)

        ctypes.memmove(arena_ptr + key_off, ckey, 16)
        ctypes.memmove(arena_ptr + iv_off, civ, 16)
        ctypes.memmove(arena_ptr + rk_off, crk, 176)

        # 3a. Oneshot full buffer
        ctypes.memmove(arena_ptr + src_base, cplain, total_stream_len)
        assert (
            lib.test_aes_ctr_oneshot(
                guest_lo + dst_base, total_stream_len, key_ga, 16, iv_ga, 16,
                guest_lo + src_base, total_stream_len
            )
            == total_stream_len
        )
        assert ctypes.string_at(arena_ptr + dst_base, total_stream_len) == cexpect, f"{cname} oneshot mismatch"
        carry_checks += 1

        # 3b. CtrModeImpl::Update streaming across partial chunk boundaries + unaligned src/dst!
        for in_al, out_al in [(0, 0), (1, 3), (3, 1), (2, 2)]:
            # Init CtrModeImpl at ctx_off: +0x00 pCipher, +0x08 m_Counter, +0x18 m_CounterBuffer, +0x28 m_BufferedBytes
            ctx_ga = guest_lo + ctx_off
            ctx_init = struct.pack("<Q", rk_ga) + civ + (b"\x00" * 16) + struct.pack("<Q", 0)
            ctypes.memmove(arena_ptr + ctx_off, ctx_init, len(ctx_init))

            pos = 0
            out_acc = bytearray()
            for clen in chunk_plan:
                s_off = src_base + in_al
                d_off = dst_base + out_al
                ctypes.memmove(arena_ptr + s_off, cplain[pos : pos + clen], clen)
                ret = lib.test_aes_ctr_update(ctx_ga, guest_lo + d_off, clen, guest_lo + s_off, clen)
                assert ret == clen
                out_acc.extend(ctypes.string_at(arena_ptr + d_off, clen))
                pos += clen
            assert bytes(out_acc) == cexpect, f"{cname} Update streaming in=+{in_al} out=+{out_al} mismatch"

            # Verify final 128-bit counter value in m_Counter (+0x08)!
            n_blocks_consumed = (total_stream_len + 15) // 16
            exp_final_ctr = ((int.from_bytes(civ, "big") + n_blocks_consumed) & ((1 << 128) - 1)).to_bytes(16, "big")
            got_final_ctr = ctypes.string_at(arena_ptr + ctx_off + 0x08, 16)
            assert got_final_ctr == exp_final_ctr, (
                f"{cname} final m_Counter mismatch: got={got_final_ctr.hex()} exp={exp_final_ctr.hex()}"
            )
            carry_checks += 1

        # 3c. CtrModeImpl::ProcessBlocks across carry boundary (aligned & unaligned)
        nblk = 67
        blen = nblk * 16
        for in_al, out_al in [(0, 0), (1, 2)]:
            ctx_ga = guest_lo + ctx_off
            ctx_init = struct.pack("<Q", rk_ga) + civ + (b"\x00" * 16) + struct.pack("<Q", 0)
            ctypes.memmove(arena_ptr + ctx_off, ctx_init, len(ctx_init))
            s_off = src_base + in_al
            d_off = dst_base + out_al
            ctypes.memmove(arena_ptr + s_off, cplain[:blen], blen)
            lib.test_aes_ctr_process_blocks(ctx_ga, guest_lo + d_off, guest_lo + s_off, nblk)
            assert ctypes.string_at(arena_ptr + d_off, blen) == cexpect[:blen], (
                f"{cname} ProcessBlocks in=+{in_al} out=+{out_al} mismatch"
            )
            exp_ctr = ((int.from_bytes(civ, "big") + nblk) & ((1 << 128) - 1)).to_bytes(16, "big")
            assert ctypes.string_at(arena_ptr + ctx_off + 0x08, 16) == exp_ctr
            carry_checks += 1

    # 4. AES-128-CBC-MAC (hle_cbcmac_aes128_update & hle_cbcmac_aes128_process_blocks)
    #    Aligned & unaligned src (+0..+3) & ctx (+0..+3), single/multi-block & partial streaming!
    cbcmac_checks = 0
    mkey = rng.randbytes(16)
    mrk = _aes128_expand_key_py(mkey)
    ctypes.memmove(arena_ptr + rk_off, mrk, 176)

    def check_cbcmac_state(ctx_byte_off: int, fed_data: bytes, tag: str) -> None:
        got_mac = ctypes.string_at(arena_ptr + ctx_byte_off + 0x00, 16)
        got_buf = ctypes.string_at(arena_ptr + ctx_byte_off + 0x10, 16)
        got_bsz = struct.unpack("<Q", ctypes.string_at(arena_ptr + ctx_byte_off + 0x20, 8))[0]
        if len(fed_data) == 0:
            exp_mac, exp_buf, exp_bsz = b"\x00" * 16, b"", 0
        elif len(fed_data) % 16 == 0:
            exp_mac = ref_aes128_cbcmac_blocks(mkey, fed_data[:-16])
            exp_buf = fed_data[-16:]
            exp_bsz = 16
        else:
            r = len(fed_data) % 16
            exp_mac = ref_aes128_cbcmac_blocks(mkey, fed_data[:-r])
            exp_buf = fed_data[-r:]
            exp_bsz = r
        assert got_bsz == exp_bsz, f"{tag}: bsz={got_bsz} != {exp_bsz}"
        assert got_mac == exp_mac, f"{tag}: mac={got_mac.hex()} != {exp_mac.hex()}"
        assert got_buf[:exp_bsz] == exp_buf, f"{tag}: buf mismatch"

    for ctx_al in (0, 1, 2, 3):
        c_off = ctx_off + ctx_al
        c_ga = guest_lo + c_off
        for src_al in (0, 1, 2, 3):
            # 4a. Single-call Update across lengths 1..4097
            for length in [1, 7, 15, 16, 17, 31, 32, 33, 48, 64, 4096, 4097]:
                msg = rng.randbytes(length)
                # Zero CbcMacImpl, set m_pCipher at +0x28
                init_st = (b"\x00" * 0x28) + struct.pack("<Q", rk_ga) + (b"\x00" * 16)
                ctypes.memmove(arena_ptr + c_off, init_st, len(init_st))
                s_off = src_base + src_al
                ctypes.memmove(arena_ptr + s_off, msg, length)
                lib.test_cbcmac_update(c_ga, guest_lo + s_off, length)
                check_cbcmac_state(c_off, msg, f"cbcmac_one ctx=+{ctx_al} src=+{src_al} len={length}")
                cbcmac_checks += 1

            # 4b. Partial-block chunked streaming Update
            msg_stream = rng.randbytes(total_stream_len)
            init_st = (b"\x00" * 0x28) + struct.pack("<Q", rk_ga) + (b"\x00" * 16)
            ctypes.memmove(arena_ptr + c_off, init_st, len(init_st))
            pos = 0
            for clen in chunk_plan:
                s_off = src_base + src_al
                ctypes.memmove(arena_ptr + s_off, msg_stream[pos : pos + clen], clen)
                lib.test_cbcmac_update(c_ga, guest_lo + s_off, clen)
                pos += clen
                check_cbcmac_state(c_off, msg_stream[:pos], f"cbcmac_stream ctx=+{ctx_al} src=+{src_al} pos={pos}")
            cbcmac_checks += 1

            # 4c. ProcessBlocks (from bsz=0 and chained from bsz=16)
            init_st = (b"\x00" * 0x28) + struct.pack("<Q", rk_ga) + (b"\x00" * 16)
            ctypes.memmove(arena_ptr + c_off, init_st, len(init_st))
            fed = bytearray()
            for nblk in (1, 2, 3, 64):
                blk_data = rng.randbytes(nblk * 16)
                s_off = src_base + src_al
                ctypes.memmove(arena_ptr + s_off, blk_data, len(blk_data))
                lib.test_cbcmac_process_blocks(c_ga, guest_lo + s_off, nblk)
                fed.extend(blk_data)
                check_cbcmac_state(c_off, bytes(fed), f"cbcmac_pblk ctx=+{ctx_al} src=+{src_al} nblk={nblk}")
                cbcmac_checks += 1

    print(
        f"[PASS] AES-128-CTR & CBC-MAC edge cases: NIST/RFC vectors + {align_checks} align/in-place "
        f"+ {carry_checks} 32/64/96/128-bit carry & streaming + {cbcmac_checks} CBC-MAC checks 100% bit-exact"
    )


def test_aes128_tsan_and_ubsan_stress(tmpdir: Path) -> None:
    """Multi-threaded cold-start ThreadSanitizer (-fsanitize=thread) & -O3 UBSan (-fsanitize=undefined)
    stress test against the real runtime/hle/libc_hle.c!
    Spawns 8 concurrent threads synchronized at a barrier before s_aes_tables_state is initialized,
    hammering CTR oneshot, CTR Update, CTR ProcessBlocks, CBC-MAC Update, CBC-MAC ProcessBlocks,
    and save_stream_crypt_apply with aligned/unaligned buffers & 32/128-bit counter wraps."""
    stress_c = tmpdir / "aes_tsan_stress.c"
    stress_c.write_text(
        r'''
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "guest_mem.h"
#include "hle_registry.h"
#include "rt.h"

uint8_t *g_guest_arena = NULL;
size_t   g_guest_arena_size = 0;
uint8_t *g_guest_base = NULL;

uint32_t kernel_current_thread_handle(void) { return 1u; }
void wiiu_log(const char *fmt, ...) { (void)fmt; }
void rt_fatal_trace(void) { abort(); }
uint64_t hle_register(const char *name, HostFn fn) { (void)name; (void)fn; return 0; }
void hle_register_impl(const char *name, HostFn fn) { (void)name; (void)fn; }
void hle_override(uint64_t addr, HostFn fn, const char *name) { (void)addr; (void)fn; (void)name; }
HostFn dispatch_lookup(uint64_t addr) { (void)addr; return NULL; }
void rt_dispatch(Cpu *c) { (void)c; }
WiiuMutex *wiiu_mutex_create(void) { return NULL; }
void wiiu_mutex_lock(WiiuMutex *m) { (void)m; }
void wiiu_mutex_unlock(WiiuMutex *m) { (void)m; }

extern void hle_aes128_ctr_oneshot(Cpu *c);
extern void hle_aes128_ctr_process_blocks(Cpu *c);
extern void hle_aes128_ctr_update(Cpu *c);
extern void hle_cbcmac_aes128_update(Cpu *c);
extern void hle_cbcmac_aes128_process_blocks(Cpu *c);

// NIST SP 800-38A F.5.1 CTR-AES128 reference vector (64 bytes)
static const uint8_t kNistKey[16] = {
    0x2b,0x7e,0x15,0x16,0x28,0xae,0xd2,0xa6,0xab,0xf7,0x15,0x88,0x09,0xcf,0x4f,0x3c
};
static const uint8_t kNistIv[16] = {
    0xf0,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa,0xfb,0xfc,0xfd,0xfe,0xff
};
static const uint8_t kNistPt[64] = {
    0x6b,0xc1,0xbe,0xe2,0x2e,0x40,0x9f,0x96,0xe9,0x3d,0x7e,0x11,0x73,0x93,0x17,0x2a,
    0xae,0x2d,0x8a,0x57,0x1e,0x03,0xac,0x9c,0x9e,0xb7,0x6f,0xac,0x45,0xaf,0x8e,0x51,
    0x30,0xc8,0x1c,0x46,0xa3,0x5c,0xe4,0x11,0xe5,0xfb,0xc1,0x19,0x1a,0x0a,0x52,0xef,
    0xf6,0x9f,0x24,0x45,0xdf,0x4f,0x9b,0x17,0xad,0x2b,0x41,0x7b,0xe6,0x6c,0x37,0x10
};
static const uint8_t kNistCt[64] = {
    0x87,0x4d,0x61,0x91,0xb6,0x20,0xe3,0x26,0x1b,0xef,0x68,0x64,0x99,0x0d,0xb6,0xce,
    0x98,0x06,0xf6,0x6b,0x79,0x70,0xfd,0xff,0x86,0x17,0x18,0x7b,0xb9,0xff,0xfd,0xff,
    0x5a,0xe4,0xdf,0x3e,0xdb,0xd5,0xd3,0x5e,0x5b,0x4f,0x09,0x02,0x0d,0xb0,0x3e,0xab,
    0x1e,0x03,0x1d,0xda,0x2f,0xbe,0x03,0xd1,0x79,0x21,0x70,0xa0,0xf3,0x00,0x9c,0xee
};
// Pre-expanded NIST key (176 bytes) for CtrModeImpl / CbcMacImpl
static const uint8_t kNistRk[176] = {
    0x2b,0x7e,0x15,0x16,0x28,0xae,0xd2,0xa6,0xab,0xf7,0x15,0x88,0x09,0xcf,0x4f,0x3c,
    0xa0,0xfa,0xfe,0x17,0x88,0x54,0x2c,0xb1,0x23,0xa3,0x39,0x39,0x2a,0x6c,0x76,0x05,
    0xf2,0xc2,0x95,0xf2,0x7a,0x96,0xb9,0x43,0x59,0x35,0x80,0x7a,0x73,0x59,0xf6,0x7f,
    0x3d,0x80,0x47,0x7d,0x47,0x16,0xfe,0x3e,0x1e,0x23,0x7e,0x44,0x6d,0x7a,0x88,0x3b,
    0xef,0x44,0xa5,0x41,0xa8,0x52,0x5b,0x7f,0xb6,0x71,0x25,0x3b,0xdb,0x0b,0xad,0x00,
    0xd4,0xd1,0xc6,0xf8,0x7c,0x83,0x9d,0x87,0xca,0xf2,0xb8,0xbc,0x11,0xf9,0x15,0xbc,
    0x6d,0x88,0xa3,0x7a,0x11,0x0b,0x3e,0xfd,0xdb,0xf9,0x86,0x41,0xca,0x00,0x93,0xfd,
    0x4e,0x54,0xf7,0x0e,0x5f,0x5f,0xc9,0xf3,0x84,0xa6,0x4f,0xb2,0x4e,0xa6,0xdc,0x4f,
    0xea,0xd2,0x73,0x21,0xb5,0x8d,0xba,0xd2,0x31,0x2b,0xf5,0x60,0x7f,0x8d,0x29,0x2f,
    0xac,0x77,0x66,0xf3,0x19,0xfa,0xdc,0x21,0x28,0xd1,0x29,0x41,0x57,0x5c,0x00,0x6e,
    0xd0,0x14,0xf9,0xa8,0xc9,0xee,0x25,0x89,0xe1,0x3f,0x0c,0xc8,0xb6,0x63,0x0c,0xa6
};
// CBC-MAC of first 3 blocks of kNistPt with kNistKey (IV=0), verified against cryptography AES-128-CBC
static const uint8_t kNistCbcMac3[16] = {
    0xc9,0x3d,0x11,0xbf,0xaf,0x08,0xc5,0xdc,0x4d,0x90,0xb3,0x7b,0x4d,0xee,0x00,0x2b
};

#define NTHREADS 8
#define SLOT_SIZE 0x10000u

static pthread_mutex_t s_bar_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  s_bar_cv  = PTHREAD_COND_INITIALIZER;
static int             s_bar_cnt = 0;

static void start_barrier(void) {
    pthread_mutex_lock(&s_bar_mtx);
    s_bar_cnt++;
    if (s_bar_cnt == NTHREADS) {
        pthread_cond_broadcast(&s_bar_cv);
    } else {
        while (s_bar_cnt < NTHREADS) {
            pthread_cond_wait(&s_bar_cv, &s_bar_mtx);
        }
    }
    pthread_mutex_unlock(&s_bar_mtx);
}

static uint8_t s_ref_cbcmac[NTHREADS][16];
static uint8_t s_ref_wrap_ct[NTHREADS][4097];

static void *worker(void *arg) {
    int tid = (int)(intptr_t)arg;
    size_t base_off = (size_t)(tid + 1) * SLOT_SIZE;
    uint64_t base_ga = GUEST_LO + base_off;

    uint64_t key_ga = base_ga + 0x0000;
    uint64_t iv_ga  = base_ga + 0x0020;
    uint64_t rk_ga  = base_ga + 0x0100;
    uint64_t ctx_ga = base_ga + 0x0200 + (uint64_t)(tid & 3);
    uint64_t src_ga = base_ga + 0x1000 + (uint64_t)(tid & 3);
    uint64_t dst_ga = base_ga + 0x4000 + (uint64_t)((tid + 1) & 3);

    memcpy(g_guest_arena + base_off + 0x0000, kNistKey, 16);
    memcpy(g_guest_arena + base_off + 0x0020, kNistIv, 16);
    memcpy(g_guest_arena + base_off + 0x0100, kNistRk, 176);

    // Prepare 4097B deterministic payload for wrap + streaming test
    uint8_t big_pt[4097];
    for (size_t i = 0; i < sizeof(big_pt); i++) big_pt[i] = (uint8_t)((i * 37u + 19u) & 0xFFu);

    // Release ALL 8 threads simultaneously on cold s_aes_tables_state == 0!
    start_barrier();

    for (int iter = 0; iter < 64; iter++) {
        // 1. NIST AES-128-CTR oneshot (aligned & unaligned per thread)
        memcpy(g_guest_base + src_ga, kNistPt, 64);
        memset(g_guest_base + dst_ga, 0, 64);
        Cpu c;
        memset(&c, 0, sizeof(c));
        c.mem = g_guest_base;
        c.x[0] = dst_ga; c.x[1] = 64; c.x[2] = key_ga; c.x[3] = 16;
        c.x[4] = iv_ga;  c.x[5] = 16; c.x[6] = src_ga; c.x[7] = 64;
        hle_aes128_ctr_oneshot(&c);
        if (memcmp(g_guest_base + dst_ga, kNistCt, 64) != 0) {
            fprintf(stderr, "FAIL tid=%d iter=%d NIST oneshot\n", tid, iter);
            abort();
        }

        // 2. CtrModeImpl::Update chunked partial streaming (1,7,15,16,17,8 = 64B)
        uint8_t ctr_ctx[0x30];
        memset(ctr_ctx, 0, sizeof(ctr_ctx));
        le_st64(ctr_ctx + 0x00, rk_ga);
        memcpy(ctr_ctx + 0x08, kNistIv, 16);
        memcpy(g_guest_base + ctx_ga, ctr_ctx, sizeof(ctr_ctx));
        static const size_t chunks[6] = {1, 7, 15, 16, 17, 8};
        size_t pos = 0;
        for (int k = 0; k < 6; k++) {
            memset(&c, 0, sizeof(c));
            c.mem = g_guest_base;
            c.x[0] = ctx_ga; c.x[1] = dst_ga + pos; c.x[2] = chunks[k];
            c.x[3] = src_ga + pos; c.x[4] = chunks[k];
            hle_aes128_ctr_update(&c);
            pos += chunks[k];
        }
        if (memcmp(g_guest_base + dst_ga, kNistCt, 64) != 0) {
            fprintf(stderr, "FAIL tid=%d iter=%d NIST Update chunked\n", tid, iter);
            abort();
        }

        // 3. CtrModeImpl::ProcessBlocks
        memcpy(g_guest_base + ctx_ga, ctr_ctx, sizeof(ctr_ctx));
        memset(&c, 0, sizeof(c));
        c.mem = g_guest_base;
        c.x[0] = ctx_ga; c.x[1] = dst_ga; c.x[2] = src_ga; c.x[3] = 4;
        hle_aes128_ctr_process_blocks(&c);
        if (memcmp(g_guest_base + dst_ga, kNistCt, 64) != 0) {
            fprintf(stderr, "FAIL tid=%d iter=%d NIST ProcessBlocks\n", tid, iter);
            abort();
        }

        // 4. 4097B with 128-bit counter wrap (0xFF..FE -> 0xFF..FF -> 0x00..00)
        uint8_t wrap_iv[16];
        memset(wrap_iv, 0xFF, 16);
        wrap_iv[15] = 0xFE;
        memcpy(g_guest_base + iv_ga, wrap_iv, 16);
        memcpy(g_guest_base + src_ga, big_pt, sizeof(big_pt));
        memset(&c, 0, sizeof(c));
        c.mem = g_guest_base;
        c.x[0] = dst_ga; c.x[1] = sizeof(big_pt); c.x[2] = key_ga; c.x[3] = 16;
        c.x[4] = iv_ga;  c.x[5] = 16; c.x[6] = src_ga; c.x[7] = sizeof(big_pt);
        hle_aes128_ctr_oneshot(&c);
        if (iter == 0) {
            memcpy(s_ref_wrap_ct[tid], g_guest_base + dst_ga, sizeof(big_pt));
        } else if (memcmp(s_ref_wrap_ct[tid], g_guest_base + dst_ga, sizeof(big_pt)) != 0) {
            fprintf(stderr, "FAIL tid=%d iter=%d wrap4097 nondeterminism\n", tid, iter);
            abort();
        }
        // Decrypt back in-place -> must recover big_pt!
        memset(&c, 0, sizeof(c));
        c.mem = g_guest_base;
        c.x[0] = dst_ga; c.x[1] = sizeof(big_pt); c.x[2] = key_ga; c.x[3] = 16;
        c.x[4] = iv_ga;  c.x[5] = 16; c.x[6] = dst_ga; c.x[7] = sizeof(big_pt);
        hle_aes128_ctr_oneshot(&c);
        if (memcmp(g_guest_base + dst_ga, big_pt, sizeof(big_pt)) != 0) {
            fprintf(stderr, "FAIL tid=%d iter=%d wrap4097 roundtrip\n", tid, iter);
            abort();
        }
        memcpy(g_guest_base + iv_ga, kNistIv, 16);

        // 5. CBC-MAC Update + ProcessBlocks (4 full blocks -> first 3 MAC'd into m_Mac == kNistCbcMac3)
        uint8_t mac_ctx[0x40];
        memset(mac_ctx, 0, sizeof(mac_ctx));
        le_st64(mac_ctx + 0x28, rk_ga);
        memcpy(g_guest_base + ctx_ga, mac_ctx, sizeof(mac_ctx));
        memcpy(g_guest_base + src_ga, kNistPt, 64);
        memset(&c, 0, sizeof(c));
        c.mem = g_guest_base;
        c.x[0] = ctx_ga; c.x[1] = src_ga; c.x[2] = 64;
        hle_cbcmac_aes128_update(&c);
        if (memcmp(g_guest_base + ctx_ga, kNistCbcMac3, 16) != 0) {
            fprintf(stderr, "FAIL tid=%d iter=%d cbcmac Update != kNistCbcMac3\n", tid, iter);
            abort();
        }
        memcpy(g_guest_base + ctx_ga, mac_ctx, sizeof(mac_ctx));
        memset(&c, 0, sizeof(c));
        c.mem = g_guest_base;
        c.x[0] = ctx_ga; c.x[1] = src_ga; c.x[2] = 4;
        hle_cbcmac_aes128_process_blocks(&c);
        if (memcmp(g_guest_base + ctx_ga, kNistCbcMac3, 16) != 0) {
            fprintf(stderr, "FAIL tid=%d iter=%d cbcmac ProcessBlocks != kNistCbcMac3\n", tid, iter);
            abort();
        }
        if (iter == 0) {
            memcpy(s_ref_cbcmac[tid], g_guest_base + ctx_ga, 16);
        }

        // 6. save_stream_crypt_apply (deferred Core-2 path)
        SaveCryptParams p;
        memset(&p, 0, sizeof(p));
        for (int i = 0; i < 44; i++) {
            p.rkw[i] = ((uint32_t)kNistRk[i*4+0] << 24) | ((uint32_t)kNistRk[i*4+1] << 16) |
                       ((uint32_t)kNistRk[i*4+2] <<  8) |  (uint32_t)kNistRk[i*4+3];
        }
        memcpy(p.iv, kNistIv, 16);
        p.base_byte_off = (uint64_t)(tid & 7);
        uint8_t out_s[64];
        save_stream_crypt_apply(&p, 0, out_s, kNistPt + p.base_byte_off, 64u - p.base_byte_off);
        if (memcmp(out_s, kNistCt + p.base_byte_off, 64u - p.base_byte_off) != 0) {
            fprintf(stderr, "FAIL tid=%d iter=%d save_stream_crypt_apply\n", tid, iter);
            abort();
        }
    }
    return NULL;
}

int main(void) {
    size_t arena_sz = (NTHREADS + 2) * SLOT_SIZE;
    g_guest_arena = (uint8_t *)calloc(1, arena_sz);
    if (!g_guest_arena) abort();
    g_guest_arena_size = arena_sz;
    g_guest_base = g_guest_arena - (size_t)GUEST_LO;

    pthread_t th[NTHREADS];
    for (int i = 0; i < NTHREADS; i++) {
        if (pthread_create(&th[i], NULL, worker, (void *)(intptr_t)i) != 0) abort();
    }
    for (int i = 0; i < NTHREADS; i++) {
        pthread_join(th[i], NULL);
    }
    // Cross-check all threads produced bit-identical outputs (independent of alignment!)
    for (int i = 1; i < NTHREADS; i++) {
        if (memcmp(s_ref_cbcmac[0], s_ref_cbcmac[i], 16) != 0) {
            fprintf(stderr, "FAIL cross-thread cbcmac mismatch tid=%d\n", i);
            abort();
        }
        if (memcmp(s_ref_wrap_ct[0], s_ref_wrap_ct[i], 4097) != 0) {
            fprintf(stderr, "FAIL cross-thread wrap4097 mismatch tid=%d\n", i);
            abort();
        }
    }
    free(g_guest_arena);
    puts("STRESS_OK");
    return 0;
}
'''
    )

    for label, flags in [
        ("TSan (-O2 -fsanitize=thread)", ["-O2", "-g", "-fsanitize=thread"]),
        ("UBSan (-O3 -fsanitize=undefined)", ["-O3", "-g", "-fsanitize=undefined", "-fno-sanitize-recover=all"]),
    ]:
        exe = tmpdir / f"aes_stress_{label.split()[0].lower()}"
        subprocess.run(
            [
                "cc",
                *flags,
                "-Wall",
                "-Wextra",
                "-Wno-unused-parameter",
                "-Wno-unused-function",
                "-Wno-sign-compare",
                f"-I{ROOT / 'runtime/include'}",
                str(LIBC_HLE_C),
                str(stress_c),
                "-lz",
                "-lm",
                "-lpthread",
                "-o",
                str(exe),
            ],
            check=True,
        )
        res = subprocess.run([str(exe)], capture_output=True, text=True)
        if res.returncode != 0 or "STRESS_OK" not in res.stdout or res.stderr.strip():
            print(f"{label} failed (rc={res.returncode}):\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}", file=sys.stderr)
            raise SystemExit(res.returncode or 1)
    print("[PASS] AES-128-CTR & CBC-MAC 8-thread cold-start stress: 0 TSan warnings, 0 -O3 UBSan errors")


def test_ppc_hot_codegen_and_contracts(tmpdir: Path) -> None:
    """Compile runtime/hle/libc_hle.c with exact Makefile HOT_CFLAGS and prove via
    powerpc-eabi-objdump -d & powerpc-eabi-readelf:
      - 0 isync and 0 bl aes128_encrypt_block_rkw in aes128_ctr_xor_stream and aes128_cbcmac_blocks
      - 0 forbidden PPC insns (eieio/dcbt/dcbtst/dcbi/FMA), 0 BAD_LWARX, 0 addi r0,r0, 0 R_PPC_TLS, stack <= 14 KiB."""
    devkitpro = os.environ.get("DEVKITPRO", "/opt/devkitpro")
    cc = Path(devkitpro) / "devkitPPC/bin/powerpc-eabi-gcc"
    objdump = Path(devkitpro) / "devkitPPC/bin/powerpc-eabi-objdump"
    readelf = Path(devkitpro) / "devkitPPC/bin/powerpc-eabi-readelf"
    if not (cc.is_file() and objdump.is_file() and readelf.is_file()):
        print(f"[SKIP] devkitPPC toolchain not found under {devkitpro}")
        return

    obj = tmpdir / "libc_hle_hot_check.o"
    cmd = [
        str(cc),
        "-DESPRESSO", "-D__WIIU__", "-mcpu=750", "-meabi", "-mhard-float", "-mpowerpc-gfxopt", "-Wa,-m750cl",
        "-O3", "-ffp-contract=off", "-fomit-frame-pointer", "-flto=auto", "-ffat-lto-objects",
        "-ffunction-sections", "-fdata-sections",
        "-fno-exceptions", "-fno-asynchronous-unwind-tables", "-fno-unwind-tables",
        "-fno-jump-tables", "-fno-math-errno", "-fno-trapping-math",
        "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-sign-compare",
        f"-I{ROOT / 'runtime/include'}",
        f"-I{ROOT / 'runtime/nvn'}",
        f"-I{devkitpro}/wut/include",
        f"-I{devkitpro}/portlibs/wiiu/include",
        f"-I{devkitpro}/portlibs/ppc/include",
        "-c", str(LIBC_HLE_C),
        "-o", str(obj),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0 or res.stderr.strip():
        print("powerpc-eabi-gcc HOT_CFLAGS stderr:\n", res.stderr, file=sys.stderr)
        raise SystemExit(res.returncode or 1)

    dis = subprocess.check_output([str(objdump), "-d", "-r", str(obj)], text=True)
    rel = subprocess.check_output([str(readelf), "-W", "-r", "-S", str(obj)], text=True)

    fns: dict[str, list[str]] = {}
    cur: str | None = None
    for line in dis.splitlines():
        m = re.match(r"^[0-9a-fA-F]+ <([^>]+)>:", line)
        if m:
            cur = m.group(1)
            fns[cur] = []
        if cur is not None:
            fns[cur].append(line)

    for fn in ("aes128_ctr_xor_stream", "aes128_cbcmac_blocks"):
        assert fn in fns, f"Missing expected function {fn} in libc_hle.o"
        lines = fns[fn]
        isyncs = [l for l in lines if "\tisync" in l]
        bad_bl = [l for l in lines if "aes128_encrypt_block_rkw" in l]
        init_bl = [l for l in lines if "aes128_init_tables" in l]
        assert len(isyncs) == 0, f"{fn} has {len(isyncs)} isync instructions: {isyncs}"
        assert len(bad_bl) == 0, f"{fn} calls aes128_encrypt_block_rkw: {bad_bl}"
        assert len(init_bl) == 1, f"{fn} expected 1 hoisted aes128_init_tables call, got {len(init_bl)}"

    # Binary contract scan across entire libc_hle.o
    forbidden_mnems = {
        "eieio", "dcbt", "dcbtst", "dcbi",
        "fmadd", "fmsub", "fnmadd", "fnmsub", "fmadds", "fmsubs", "fnmadds", "fnmsubs",
    }
    max_frame = 0
    for fn, lines in fns.items():
        for line in lines:
            parts = line.split("\t")
            if len(parts) < 3:
                continue
            toks = parts[2].strip().split(None, 1)
            if not toks:
                continue
            mnem = toks[0]
            ops = toks[1] if len(toks) > 1 else ""
            assert mnem not in forbidden_mnems, f"Forbidden PPC insn in {fn}: {line}"
            if mnem in ("lwarx", "stwcx."):
                args = [a.strip() for a in ops.split(",")]
                assert len(args) < 2 or args[1] == "0", f"BAD_LWARX in {fn}: {line}"
            if mnem == "addi":
                assert not re.match(r"^r0\s*,\s*r0\s*,", ops), f"addi r0,r0 in {fn}: {line}"
            if mnem == "stwu":
                ms = re.match(r"^r1\s*,\s*-(\d+)\(r1\)$", ops)
                if ms:
                    max_frame = max(max_frame, int(ms.group(1)))
            elif mnem == "stwux":
                assert not ops.replace(" ", "").startswith("r1,r1,"), f"stwux r1,r1 in {fn}: {line}"

    assert not re.search(r"\bR_PPC_[A-Z0-9_]*(?:TLS|DTPMOD|DTPREL|TPREL)\b", rel), "R_PPC_TLS found in libc_hle.o"
    assert max_frame <= 14 * 1024, f"Stack frame {max_frame} > 14 KiB"
    print(
        f"[PASS] powerpc-eabi-objdump HOT_CFLAGS proof: 0 isync & 0 bl aes128_encrypt_block_rkw in "
        f"aes128_ctr_xor_stream + aes128_cbcmac_blocks; 0 contract violations (max stack={max_frame} B)"
    )


def main() -> None:
    with tempfile.TemporaryDirectory(prefix="acnh-save-crypto-") as tmp:
        tmpdir = Path(tmp)
        lib = build_libc_hle_harness(tmpdir)
        nso_lib = build_arm64_nso_murmur_lib(tmpdir)
        arena_ptr = lib.test_init_arena(8 * 1024 * 1024)
        guest_lo = lib.test_guest_lo()

        test_murmur3(lib, nso_lib, arena_ptr, guest_lo)
        test_aes128_ctr_and_cbcmac_edge_cases(lib, arena_ptr, guest_lo)
        test_save_stream_crypt(lib, arena_ptr, guest_lo)
        test_save_stream_crypt_query_apply(lib, arena_ptr, guest_lo)
        test_aes128_tsan_and_ubsan_stress(tmpdir)
        test_fs_wiiu_lz4_save_pipeline(tmpdir)
        test_fs_wiiu_mem2_growth()
        test_ppc_syntax_check()
        test_ppc_hot_codegen_and_contracts(tmpdir)
    print("ALL TESTS PASSED")


if __name__ == "__main__":
    main()
