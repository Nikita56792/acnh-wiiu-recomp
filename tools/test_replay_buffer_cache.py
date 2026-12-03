#!/usr/bin/env python3
"""Regression for interior coherent-buffer writes missed by sampled cache hashes.

Compiles actual replay helpers. No GPU or game files are required.
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def function(source, name):
    pos = source.index(name + '(')
    start = source.rfind('\n', 0, pos) + 1
    brace = source.index('{', pos)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


HARNESS = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
// HELPERS
static void swapped_copy(uint8_t *dst, const uint8_t *src, unsigned n) {
    unsigned i = 0;
    for (; i + 4 <= n; i += 4) {
        uint32_t v; memcpy(&v, src+i, 4); v = __builtin_bswap32(v); memcpy(dst+i, &v, 4);
    }
    memcpy(dst+i, src+i, n-i);
}
int main(void) {
    static uint8_t src[65536], snapshot[65536], swapped[65536];
    for (unsigned i=0;i<sizeof src;i++) src[i]=(uint8_t)(i*37u+i/31u);
    const unsigned sizes[] = {1, 3, 4, 63, 64, 65, 128, 512, 4096, 65536};
    for (unsigned k=0;k<sizeof sizes/sizeof sizes[0];k++) {
        unsigned n=sizes[k];
        swapped_copy(swapped,src,n);
        uint64_t h=ubo_quick_hash(src,n);
        assert(h==ubo_quick_hash_bswap32(swapped,n));
        assert(buf_eq_bswap32(src,swapped,n));
        // Every byte in small/medium blocks, scattered positions across the full 64 KiB block.
        for (unsigned i=0;i<n;i+=(n>4096?127:1)) {
            src[i]^=0x40;
            assert(ubo_quick_hash(src,n)!=h);
            assert(!buf_eq_bswap32(src,swapped,n));
            src[i]^=0x40;
        }
    }
    puts("PASS: complete payload, interior transforms and partial words affect cache validation");
    memcpy(snapshot,src,512);
    RingUboCacheEntry *e=&s_ring_ubo_cache[0];
    *e=(RingUboCacheEntry){.gen=1,.sub_gen=1,.src=src,.src_size=512,.sz=512,.dst=snapshot};
    int reuse=-1;
    assert(ring_ubo_cache_lookup(src,512,0,&reuse)==e);
    e->sub_gen=1;
    // Offset 128 lies outside all four old 16-byte samples for a 512-byte payload.
    src[128]^=1;
    assert(ring_ubo_cache_lookup(src,512,0,&reuse)==NULL);
    assert(e->gen==0 && reuse==0);
    puts("PASS: cross-submit interior write rejects a stale UBO snapshot");
    return 0;
}
'''


def make_program(source):
    a = source.index('typedef struct RingUboCacheEntry')
    b = source.index('} RingUboCacheEntry;', a) + len('} RingUboCacheEntry;')
    helpers = function(source, 'ubo_content_hash') + '\n' + function(source, 'ubo_quick_hash')
    helpers += '\n' + function(source, 'ubo_quick_hash_bswap32') + '\n' + function(source, 'buf_eq_bswap32') + '\n' + source[a:b]
    helpers += '''
#define RING_UBO_WAYS 4u
static RingUboCacheEntry s_ring_ubo_cache[RING_UBO_WAYS];
static uint32_t s_ring_cache_gen=1, s_coh_sub_gen=2;
static uint16_t s_cur_mut_gen=1;
static bool mut_gen_pages_clean(uint32_t a,uint32_t b,uint16_t g) {(void)a;(void)b;(void)g;return true;}
'''
    helpers += function(source, 'ring_ubo_cache_lookup')
    return HARNESS.replace('// HELPERS', helpers)


if __name__ == '__main__':
    source = (ROOT / 'runtime/nvn/gx2/gx2_replay.c').read_text()
    with tempfile.TemporaryDirectory(prefix='acnh-replay-cache-') as tmp:
        c = Path(tmp) / 'test.c'
        exe = Path(tmp) / 'test'
        c.write_text(make_program(source))
        subprocess.run(['cc', '-O2', '-std=c11', '-Wall', '-Wextra', '-Werror',
                        str(c), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
