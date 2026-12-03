#!/usr/bin/env python3
"""Compile production VBO/IBO cache code with GPU/allocation stubs; no game needed."""
from pathlib import Path
import subprocess
import tempfile
from test_replay_buffer_cache import function

ROOT = Path(__file__).resolve().parents[1]
s = (ROOT / 'runtime/nvn/gx2/gx2_replay.c').read_text()
structs = s[s.index('typedef struct SwappedVboEntry'):s.index('// Hardware-fenced Zero-Copy Coherent UBO tracker')]
code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#define GX2_ENDIAN_SWAP_8_IN_32 2
#define GX2_ENDIAN_SWAP_8_IN_16 1
#define GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER 1
#define GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER 1
#define GX2_VERTEX_BUFFER_ALIGNMENT 64
#define GX2_INDEX_BUFFER_ALIGNMENT 32
typedef uint64_t OSTime;
typedef struct { uint64_t address, size; } NvnBufRange;
typedef struct { unsigned off, nbytes; uint8_t swap; } SwapField;
typedef struct { unsigned num_fields, max_end; SwapField fields[16]; } StreamSwapInfo;
static struct { uint64_t frame_count; bool initialized; } g_gx2;
static struct { struct { const void *ptr; } last_vbo[16]; unsigned dirty_vbo_mask, ubo_ring_half_cap; } s_st;
#define GUEST_LO 0x10000000ull
#define GUEST_HI (GUEST_LO + 0x20000ull)
#define GX2_DIRTY_PAGES 2u
static uint32_t g_gx2_page_dirty_gen[GX2_DIRTY_PAGES] = { 1u, 1u };
static uint32_t s_coh_sub_gen=1, dirty_gen=1, hashes, allocations, dgen_calls;
static bool coherent=true;
static uint8_t guest[0x20000];
static uint32_t gx2_guest_dirty_gen_at(uint64_t a,uint64_t n,bool *c) {
    dgen_calls++; *c=coherent;
    if (n && a >= GUEST_LO && a < GUEST_HI && n <= (GUEST_HI - a)) {
        uint32_t p0 = (uint32_t)((a - GUEST_LO) >> 16);
        uint32_t p1 = (uint32_t)(((a + n - 1ull) - GUEST_LO) >> 16);
        uint32_t mg = 0u;
        for (uint32_t p = p0; p <= p1 && p < GX2_DIRTY_PAGES; p++) {
            if (g_gx2_page_dirty_gen[p] > mg) mg = g_gx2_page_dirty_gen[p];
        }
        return mg;
    }
    return dirty_gen;
}
static const void *g_cptr(uint64_t a) { return guest + ((a >= GUEST_LO) ? (a - GUEST_LO) : a); }
static void *wiiu_mem2_alloc(unsigned n,unsigned a) {(void)a;allocations++;return malloc(n?n:1);}
static void gx2_defer_free_mem2(void *p,OSTime t) {(void)t;free(p);}
static OSTime GX2GetLastSubmittedTimeStamp(void) {return 0;}
static void GX2Invalidate(int m,void *p,unsigned n) {(void)m;(void)p;(void)n;}
static void *ubo_ring_alloc(unsigned n,unsigned a) {(void)n;(void)a;return NULL;}
static void ubo_ring_mark_dirty(const uint8_t *p,unsigned n,int m) {(void)p;(void)n;(void)m;}
static void gx2_flush_guest_buffer(uint64_t a,uint64_t n,int m) {(void)a;(void)n;(void)m;}
static uint32_t le_ld32(const void *p) {uint32_t x;memcpy(&x,p,4);return x;}
'''
code += structs
code += function(s, 'ubo_content_hash')
code += function(s, 'ubo_quick_hash').replace('return ubo_content_hash', 'hashes++; return ubo_content_hash')
names = ['swapped_buffer_submit_stamp', 'vbo_swap_fields', 'vbo_cache_bucket', 'vbo_cache_evict_slot',
         'vbo_cache_find_lru', 'resolve_swapped_vbo', 'ibo_cache_evict_slot', 'ibo_cache_find_lru',
         'resolve_swapped_u32_ibo']
code += '\n'.join(function(s, n) for n in names)
code += r'''
int main(void) {
    for(unsigned i=0;i<sizeof guest;i++) guest[i]=(uint8_t)(i*37+i/31);
    for(unsigned i=0;i<VBO_CACHE_HT_BUCKETS;i++) s_vbo_ht[i]=-1;
    StreamSwapInfo si={.num_fields=1,.max_end=4,.fields={{0,4,GX2_ENDIAN_SWAP_8_IN_32}}};
    NvnBufRange vb={0,1024}; unsigned size;
    const uint8_t *p=resolve_swapped_vbo(vb,&si,4,1,&size);
    assert(p && hashes==1); unsigned a=allocations;
    for(unsigned i=0;i<12;i++) assert(resolve_swapped_vbo(vb,&si,4,1,&size)==p);
    assert(hashes==1 && allocations==a);
    // Offset128 is outside the old 96-byte head/middle/tail fingerprint.
    uint8_t before=p[131]; guest[128]^=1; s_coh_sub_gen++;
    p=resolve_swapped_vbo(vb,&si,4,1,&size);
    assert(p[131]==(uint8_t)(before^1) && allocations==a+1);
    unsigned h=hashes; a=allocations; s_coh_sub_gen++;
    assert(resolve_swapped_vbo(vb,&si,4,1,&size)==p);
    assert(hashes==h+1 && allocations==a);
    guest[129]^=2; dirty_gen++;
    p=resolve_swapped_vbo(vb,&si,4,1,&size); assert(p[130]==guest[129]);
    puts("PASS: production VBO rejects interior writes on same-frame next submit; repeated draws hash once");
    uint32_t *ip=resolve_swapped_u32_ibo(2048,256); a=allocations; h=hashes;
    for(unsigned i=0;i<12;i++) assert(resolve_swapped_u32_ibo(2048,256)==ip);
    assert(hashes==h && allocations==a);
    uint32_t old=ip[32]; guest[2048+128]^=1; s_coh_sub_gen++;
    ip=resolve_swapped_u32_ibo(2048,256);
    assert(ip[32]==(old^1) && allocations==a+1);
    puts("PASS: production IBO rejects interior writes on same-frame next submit; repeated draws hash once");
    coherent=false; dirty_gen++;
    p=resolve_swapped_vbo(vb,&si,4,1,&size); ip=resolve_swapped_u32_ibo(2048,256);
    h=hashes; s_coh_sub_gen++;
    assert(resolve_swapped_vbo(vb,&si,4,1,&size)==p);
    assert(resolve_swapped_u32_ibo(2048,256)==ip); assert(hashes==h);
    guest[128]^=1; guest[2048+128]^=1; dirty_gen++;
    a=allocations; resolve_swapped_vbo(vb,&si,4,1,&size); resolve_swapped_u32_ibo(2048,256);
    assert(allocations==a+2 && hashes==h);
    puts("PASS: static noncoherent buffers retain dirty-generation fast path without content scans");
    // Verify single-page relaxed g_gx2_page_dirty_gen fast path: 0 gx2_guest_dirty_gen_at calls on hit!
    NvnBufRange gvb={GUEST_LO, 1024};
    coherent=false; g_gx2_page_dirty_gen[0]=10u;
    p=resolve_swapped_vbo(gvb,&si,4,1,&size);
    uint32_t dc=dgen_calls; a=allocations; h=hashes;
    for(unsigned i=0;i<12;i++) assert(resolve_swapped_vbo(gvb,&si,4,1,&size)==p);
    s_coh_sub_gen++;
    assert(resolve_swapped_vbo(gvb,&si,4,1,&size)==p);
    assert(dgen_calls==dc && allocations==a && hashes==h);
    guest[64]^=0x55; g_gx2_page_dirty_gen[0]++;
    p=resolve_swapped_vbo(gvb,&si,4,1,&size);
    assert(dgen_calls==dc+1 && allocations==a+1 && p[67]==guest[64]);
    // Verify multi-page straddling static non-coherent VBO (pages 0..1) hits with 0 external calls and invalidates on page 1 bump!
    NvnBufRange mvb={GUEST_LO + 0xF800u, 0x1000u};
    coherent=false; g_gx2_page_dirty_gen[0]=11u; g_gx2_page_dirty_gen[1]=12u;
    p=resolve_swapped_vbo(mvb,&si,4,1,&size);
    dc=dgen_calls; a=allocations; h=hashes;
    for(unsigned i=0;i<8;i++) assert(resolve_swapped_vbo(mvb,&si,4,1,&size)==p);
    assert(dgen_calls==dc && allocations==a && hashes==h);
    guest[0x10000 + 8]^=0x33; g_gx2_page_dirty_gen[1]=13u;
    p=resolve_swapped_vbo(mvb,&si,4,1,&size);
    assert(dgen_calls==dc+1 && allocations==a+1 && p[0x800 + 11]==guest[0x10000 + 8]);
    puts("PASS: single-page and multi-page relaxed dirty_gen fast paths hit with 0 external calls and invalidate on bump");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='acnh-swapped-cache-') as tmp:
    c=Path(tmp)/'test.c'; exe=Path(tmp)/'test'; c.write_text(code)
    subprocess.run(['cc','-O2','-std=c11','-Wall','-Wextra','-Werror',str(c),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
