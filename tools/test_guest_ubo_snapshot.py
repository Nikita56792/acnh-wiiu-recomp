#!/usr/bin/env python3
"""Production bind_raw_ubo_block A/B regression: aligned guest UBO snapshot routing."""
from pathlib import Path
import subprocess
import tempfile
from test_replay_buffer_cache import function
ROOT=Path(__file__).resolve().parents[1]
s=(ROOT/'runtime/nvn/gx2/gx2_replay.c').read_text()
assert 'read_gfx_snapshot_config();' in function(s[s.index('void gx2_replay_init(void) {'):],'gx2_replay_init')
code=r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#define GX2_PROF 0
#define GX2_PROF_SUBDRAW 0
#define GX2_UNIFORM_BLOCK_ALIGNMENT 256u
#define GX2_INVALIDATE_MODE_UNIFORM_BLOCK 2u
#define RING_UBO_SETS 512u
#define RING_UBO_WAYS 4u
#define COH_PAGE_SHIFT 12u
#define COH_FLUSH_SHIFT 16u
#define COH_MAX_PAGES 8u
#define COH_ENT_PACK(st,fr) (((uint32_t)(st)<<29)|((uint32_t)(fr)&0x1FFFFFFFu))
#define COH_ENT_STATE(e) ((e)>>29)
#define COH_ENT_FRAME(e) ((e)&0x1FFFFFFFu)
static _Alignas(256) uint8_t guest[4096], snapshot[4096];
static uint8_t *g_guest_arena=guest;
static size_t g_guest_arena_size=sizeof guest;
#define GUEST_LO 0x10000000ull
#define GX2_DIRTY_PAGES 8u
static uint32_t g_gx2_page_dirty_gen[GX2_DIRTY_PAGES]={1u,1u,1u,1u,1u,1u,1u,1u};
static volatile uint32_t g_gx2_pool_change_gen=1u;
static uint32_t s_last_pool_change_gen=1u;
static uint32_t s_coh_zc_entry[8],s_coh_zc_flushed_slab[8],s_zc_ubo_pages[1];
static uint32_t s_coh_sub_gen=1,s_ring_cache_gen=1;
static uint16_t s_cur_mut_gen=1;
static bool s_force_guest_ubo_snapshot,coherent;
static unsigned zc_queries,copies;
static const void *bound;
static struct { void *zero_ubo; struct { const void *ptr; uint32_t size; const uint8_t *guest_src; uint64_t guest_sz; uint32_t guest_dgen; bool guest_coh; } last_ubo[2][16]; } s_st;
static uint64_t g_to_guest(const void *p) {return GUEST_LO+(const uint8_t*)p-guest;}
static bool coh_page_range(uint64_t a,uint64_t n,uint32_t *p0,uint32_t *p1) {(void)a;(void)n;*p0=*p1=0;return true;}
static uint32_t coh_cur_frame(void) {return 1;}
static bool gx2_guest_range_is_coherent(uint64_t a,uint64_t n) {(void)a;(void)n;zc_queries++;return coherent;}
static uint32_t gx2_guest_dirty_gen_at(uint64_t a,uint64_t n,bool *c) {(void)a;(void)n;if(c)*c=coherent;return 1u;}
static bool coh_zc_try_bind(uint64_t a,uint32_t n,bool f) {(void)a;(void)n;(void)f;zc_queries++;return true;}
static void gx2_flush_guest_buffer_noncoh(uint64_t a,uint32_t n) {(void)a;(void)n;zc_queries++;}
static void zc_pages_set(uint32_t *p,uint64_t a,uint32_t n) {(void)p;(void)a;(void)n;}
static uint8_t *ubo_ring_alloc(uint32_t n,uint32_t a) {(void)n;(void)a;copies++;return snapshot;}
static void ubo_ring_mark_dirty(uint8_t *p,uint32_t n,unsigned m) {(void)p;(void)n;(void)m;}
static void coh_zc_mark_banned_page(uint32_t p) {s_coh_zc_entry[p]=COH_ENT_PACK(3u,0u);}
static void set_stage_ubo_dedup(int st,uint32_t sl,uint32_t n,const void *p) {bound=p;s_st.last_ubo[st][sl].ptr=p;s_st.last_ubo[st][sl].size=n;s_st.last_ubo[st][sl].guest_src=NULL;s_st.last_ubo[st][sl].guest_sz=0;}
'''
a=s.index('typedef struct RingUboCacheEntry');b=s.index('} RingUboCacheEntry;',a)+len('} RingUboCacheEntry;')
code+=s[a:b]+'\nstatic RingUboCacheEntry s_ring_ubo_cache[RING_UBO_SETS*RING_UBO_WAYS];\nstatic uint8_t s_ring_ubo_rr[RING_UBO_SETS];\n'
na=s.index('#define NC_UBO_CACHE_SETS');nb=s.index('static inline void coh_zc_mark_banned_page',na)
code+=s[na:nb]+'\n'
code+='static RingUboCacheEntry *ring_ubo_cache_lookup(const uint8_t *s,uint32_t n,uint32_t b,int *r) {(void)s;(void)n;(void)b;*r=-1;return NULL;}\n'
for name in ['stage_ubo_into_ring_cached','bind_raw_ubo_block']:
    marker='static __attribute__((noinline)) '+('uint8_t *' if name=='stage_ubo_into_ring_cached' else 'void ')+name+'('
    code+=function(s[s.index(marker):],name)+'\n'
code+=r'''
static void reset_bind(void) {memset(s_st.last_ubo,0,sizeof s_st.last_ubo);memset(s_coh_zc_entry,0,sizeof s_coh_zc_entry);bound=NULL;}
int main(void) {
    for(unsigned i=0;i<sizeof guest;i++) guest[i]=(uint8_t)(i*37+i/31);
    for(unsigned coh=0;coh<2;coh++) {
        coherent=(bool)coh;reset_bind();s_force_guest_ubo_snapshot=false;
        bind_raw_ubo_block(0,0,guest,512,0);
        assert(bound==guest && zc_queries>0 && copies==0);
        reset_bind();s_force_guest_ubo_snapshot=true;zc_queries=0;
        unsigned before=copies;
        bind_raw_ubo_block(0,0,guest,512,0);
        assert(bound==snapshot && bound!=guest && copies==before+1 && zc_queries==0);
        assert(memcmp(snapshot,guest,512)==0);
        guest[128]^=1;assert(snapshot[128]!=guest[128]);
        reset_bind();bind_raw_ubo_block(0,0,guest,512,0);
        assert(bound==snapshot && memcmp(snapshot,guest,512)==0 && zc_queries==0);
        // Account for the next baseline's zero-copy assertion independently.
        copies=0;
    }
    puts("PASS: production aligned coherent and noncoherent guest UBOs use stage-copy only when snapshot switch is enabled");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='acnh-snapshot-ubo-') as tmp:
    c=Path(tmp)/'test.c';exe=Path(tmp)/'test';c.write_text(code)
    subprocess.run(['cc','-O2','-std=c11','-Wall','-Wextra','-Werror',str(c),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
