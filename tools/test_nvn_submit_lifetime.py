#!/usr/bin/env python3
"""Exercise the real command-graph submit/trim and FIFO publication code on the host.

No game data or GPU needed. Extracts the production functions into a small C harness;
retains their control flow while substituting only platform locks, counters and FIFO I/O.
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CMD = (ROOT / 'runtime/nvn/cmdbuf.c').read_text()
DEV = (ROOT / 'runtime/nvn/gx2/gx2_device.c').read_text()
HDR = (ROOT / 'runtime/nvn/nvn.h').read_text()


def between(text, start, end):
    return text[text.index(start):text.index(end, text.index(start))]


PRE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#define LOG(...) do { if (0) printf(__VA_ARGS__); } while (0)
#define FATAL(...) do { fprintf(stderr, __VA_ARGS__); abort(); } while (0)
#define OVERFLOW_SLOTS 3
#define OVERFLOW_BUCKETS 1024u
#define OVERFLOW_TRIM_ARR_CAP 8192u
#define CMD_NOP 1000u
#define CMD_END 1u
#define CMD_JUMP 2u
#define CMD_CALL 3u
#define CMD_FENCE_SYNC 4u
#define CMD_DRAW_ARRAYS 5u
#define GX2_FIFO_CAP 64u
#define GX2_JOB_BATCH 1u
static uint32_t g_nvn_presents, g_nvn_frame_draws;
static uint64_t done_seq, submit_seq = 9;
static uint64_t backend_batch_submit_seq(void) { return submit_seq; }
static uint64_t backend_batch_done_seq(void) { return done_seq; }
static uint64_t observed_fences[16], observed_fence_seqs[16];
static int observed_fence_count;
static uint64_t observed_fence, observed_fence_seq;
static void nvn_sync_set_batch_seq(uint64_t guest, uint64_t seq) {
    observed_fence = guest;
    observed_fence_seq = seq;
    if (observed_fence_count < 16) {
        observed_fences[observed_fence_count] = guest;
        observed_fence_seqs[observed_fence_count] = seq;
        observed_fence_count++;
    }
}
static void ppc_atomic_add_u32(volatile uint32_t *p, uint32_t n) { *p += n; }
static int rpc_mtx_held = 0;
static int ovf_lock_checks = 0;
static bool overflow_lock_ready(void) { return true; }
static void overflow_lock(void) {
    // Prove g_gx2.rpc_mtx and s_overflow_lock are never held simultaneously!
    assert(rpc_mtx_held == 0);
    ovf_lock_checks++;
}
static void overflow_unlock(void) {}
typedef struct { uint32_t vused; int overflow_slot; uint8_t *start; bool recording; } FakeBase;
#define CBX_INLINE_CALLS  16u
#define CBX_INLINE_JUMPS   8u
#define CBX_INLINE_FENCES  8u
'''

TYPES = between(HDR, 'typedef struct CmdRec {', '// Fixed payload structs')
TYPES += between(CMD, 'typedef struct OvfRef {', '// Private extended command buffer struct')
TYPES += between(CMD, 'typedef struct Overflow {', '#define OVERFLOW_BUCKETS')
TYPES += r'''
typedef struct NvnCmdBufEx {
    FakeBase base;
    uint32_t rec_draws;
    uint64_t active_origin;
    uint32_t prev_vused;
    uint64_t start_origin;
    uint32_t start_slot;
    uint64_t pinned_start_origin;
    uint32_t pinned_start_slot;
    uint32_t rec_calls_n,  rec_calls_cap;
    uint32_t rec_jumps_n,  rec_jumps_cap;
    uint32_t rec_fences_n, rec_fences_cap;
    uint8_t  rec_meta_oom;
    uint64_t *rec_calls_ext;
    OvfRef   *rec_jumps_ext;
    uint64_t *rec_fences_ext;
    uint64_t  rec_calls_inline[CBX_INLINE_CALLS];
    OvfRef    rec_jumps_inline[CBX_INLINE_JUMPS];
    uint64_t  rec_fences_inline[CBX_INLINE_FENCES];
    struct NvnCmdBufEx *live_next;
} NvnCmdBufEx;
static Overflow *s_overflow_tab[OVERFLOW_BUCKETS], *s_trim_arr[OVERFLOW_TRIM_ARR_CAP];
static NvnCmdBufEx *s_live_cbs;
static uint32_t s_overflow_total_bytes, s_overflow_gen;
static uint64_t s_overflow_cur_frame, s_submit_stamp_gen;
'''
FUNC = between(CMD, 'static inline uint64_t overflow_cur_frame_locked', 'void nvn_cmdbuf_reset_overflow')
FUNC += between(CMD, 'static int ov_ptr_cmp_origin', 'static __attribute__((noinline)) void overflow_seg')
FUNC += between(CMD, 'static __attribute__((noinline)) void finalize_rec_meta_slow', 'static __attribute__((noinline)) void end_rec_slow')

FIFO_STUB = r'''
static struct {
    bool initialized, rpc_shutdown;
    void *owner_thread, *rpc_mtx, *rpc_done_cv;
    uint32_t fifo_tail;
    uint32_t batch_submit_hi_pre, batch_submit_lo, batch_submit_hi_post;
} g_gx2;
typedef struct { int kind; union { struct { uint64_t handles[32]; int count; uint64_t seq; } batch; } u; } Gx2FifoJob;
static Gx2FifoJob s_fifo[GX2_FIFO_CAP];
static uint64_t s_batch_pub_seq = 0ull;
static bool s_batch_pub_inited = false;
static void *current_thread=(void *)2;
static void *OSGetCurrentThread(void) { return current_thread; }
static void wiiu_mutex_lock(void *p) { (void)p; rpc_mtx_held++; }
static void wiiu_mutex_unlock(void *p) { (void)p; assert(rpc_mtx_held > 0); rpc_mtx_held--; }
static void wiiu_cond_wait(void *cv, void *m) { (void)cv; (void)m; assert(0 && "unexpected wait in single-threaded test"); }
static void wiiu_cond_broadcast(void *cv) { (void)cv; }
static bool s_gfx_submit_serial;
static void backend_wait_batch_seq(uint64_t s) { (void)s; }
static void fifo_wait_space_locked(void) { assert(rpc_mtx_held == 1); }
static uint64_t seq64_load(const volatile uint32_t *a,const volatile uint32_t *b,const volatile uint32_t *c) {
    (void)a;(void)b;(void)c;return submit_seq;
}
static void seq64_store(volatile uint32_t *a,volatile uint32_t *b,volatile uint32_t *c,uint64_t s) {
    (void)a;(void)b;(void)c;submit_seq=s;
}
static Overflow *watched_child;
static int publishes, direct_runs;
static void fifo_publish_tail_locked(void) {
    assert(rpc_mtx_held == 1);
    assert(watched_child->slot_busy_seq[0] == submit_seq);
    publishes++;g_gx2.fifo_tail++;
}
static void gx2_replay_execute_batch_direct(const uint64_t *h,int n) {
    (void)h;(void)n;
    assert(watched_child->slot_busy_seq[0] >= submit_seq);
    direct_runs++;
}
'''
FIFO = between(DEV, 'void gx2_enqueue_batch(', '\nuint64_t backend_batch_submit_seq(')

TEST = r'''
static Overflow *node(uint64_t origin, size_t size) {
    Overflow *o=calloc(1,sizeof *o);o->origin=origin;o->slot=1;
    o->n[0]=o->cap[0]=1;o->segs[0]=malloc(sizeof(void *));o->sizes[0]=malloc(sizeof(uint32_t));
    o->segs[0][0]=calloc(1,size);o->sizes[0][0]=(uint32_t)size;o->slot_bytes[0]=(uint32_t)size;
    o->ever_submitted=1;o->last_used_frame=1;s_overflow_total_bytes+=(uint32_t)size;
    unsigned bucket=(origin>>4)&(OVERFLOW_BUCKETS-1);o->next=s_overflow_tab[bucket];s_overflow_tab[bucket]=o;
    return o;
}
static CmdRec *record(uint8_t *p,uint32_t op,uint32_t extra) {
    CmdRec *r=(CmdRec *)p;memset(r,0,sizeof *r+extra);r->op=op;r->size=sizeof *r+extra;return r;
}
static CmdRec *header(Overflow *o) {
    CmdRec *r=record(o->segs[0][0],CMD_NOP,0);r->x[0]=o->origin;r->x[1]=0;return r;
}
static void poison_stream_after_header(CmdRec *hdr) {
    // Write a malformed record (size=0) immediately after CMD_NOP so any accidental
    // full-stream command scan would immediately FATAL!
    CmdRec *bad = (CmdRec *)((uint8_t *)hdr + sizeof(CmdRec));
    memset(bad, 0, sizeof *bad);
    bad->op = CMD_DRAW_ARRAYS;
    bad->size = 0u;
}
static void init_rec(NvnCmdBufEx *cbx, Overflow *o, CmdRec *hdr, uint32_t draws) {
    memset(cbx, 0, sizeof *cbx);
    cbx->base.start = (uint8_t *)hdr;
    cbx->base.recording = true;
    cbx->rec_draws = draws;
    cbx->start_origin = o->origin;
    cbx->start_slot = 0u;
}
static void cleanup_rec(NvnCmdBufEx *cbx) {
    free(cbx->rec_calls_ext);
    free(cbx->rec_jumps_ext);
    free(cbx->rec_fences_ext);
}
static bool saw_fence(uint64_t guest, uint64_t seq) {
    for (int i = 0; i < observed_fence_count; i++) {
        if (observed_fences[i] == guest && observed_fence_seqs[i] == seq) return true;
    }
    return false;
}
static void test_sidecar_nested_call_jump_o1(void) {
    // Build a deep nested CALL + cross-origin JUMP + multi-FENCE graph using the REAL
    // record-time sidecar helpers (both inline <=4 and external >4 arena modes).
    // Every list has a poison (size=0) CmdRec right after CMD_NOP so any fallback stream
    // walk would immediately abort, proving 100% O(1) sidecar traversal!
    Overflow *root_o = node(0x100000, 1024);
    Overflow *mid_o  = node(0x200000, 1024);
    Overflow *jump_o = node(0x300000, 5 * 1024 * 1024);
    Overflow *leaf_a = node(0x400000, 1024);
    Overflow *leaf_b = node(0x500000, 1024);
    Overflow *leaf_c = node(0x600000, 1024);
    Overflow *leaf_d = node(0x700000, 1024);
    Overflow *root_j = node(0x800000, 1024);

    CmdRec *rh = header(root_o), *mh = header(mid_o);
    CmdRec *la = header(leaf_a), *lb = header(leaf_b), *lc = header(leaf_c), *ld = header(leaf_d);
    poison_stream_after_header(rh);
    poison_stream_after_header(mh);
    poison_stream_after_header(la);
    poison_stream_after_header(lb);
    poison_stream_after_header(lc);
    poison_stream_after_header(ld);

    NvnCmdBufEx cbx;
    // Leaf lists: 0 CALL/JUMP/FENCE (inline fast exit), except leaf_d has 1 fence (inline)
    init_rec(&cbx, leaf_a, la, 10); finalize_rec_header(&cbx); cleanup_rec(&cbx);
    init_rec(&cbx, leaf_b, lb, 20); finalize_rec_header(&cbx); cleanup_rec(&cbx);
    init_rec(&cbx, leaf_c, lc, 30); finalize_rec_header(&cbx); cleanup_rec(&cbx);
    init_rec(&cbx, leaf_d, ld, 40);
    rec_note_fence(&cbx, 0xF00D1ull);
    finalize_rec_header(&cbx); cleanup_rec(&cbx);

    // Mid list (depth 1): inline mode (1 CALL -> leaf_d, 1 cross-origin JUMP -> jump_o, 1 FENCE)
    init_rec(&cbx, mid_o, mh, 50);
    rec_note_call(&cbx, (uint64_t)(uintptr_t)ld);
    rec_note_jump(&cbx, jump_o->origin, 0u);
    rec_note_fence(&cbx, 0xF00D2ull);
    finalize_rec_header(&cbx); cleanup_rec(&cbx);

    // Root list (depth 0): EXTERNAL arena mode (>4 entries: 5 CALLs incl. DAG duplicate + 1 cross-origin JUMP + 1 FENCE)
    init_rec(&cbx, root_o, rh, 150);
    rec_note_call(&cbx, (uint64_t)(uintptr_t)mh);
    rec_note_call(&cbx, (uint64_t)(uintptr_t)la);
    rec_note_call(&cbx, (uint64_t)(uintptr_t)lb);
    rec_note_call(&cbx, (uint64_t)(uintptr_t)lc);
    rec_note_call(&cbx, (uint64_t)(uintptr_t)mh); // repeated DAG call to mid_o
    rec_note_jump(&cbx, root_j->origin, 0u);
    rec_note_fence(&cbx, 0xF00D3ull);
    finalize_rec_header(&cbx); cleanup_rec(&cbx);

    // Verify tag modes
    uint32_t rtag = 0u, mtag = 0u, latag = 0u;
    memcpy(&rtag, &rh->f[1], 4u);
    memcpy(&mtag, &mh->f[1], 4u);
    memcpy(&latag, &la->f[1], 4u);
    assert((rtag & CMD_META_MAGIC_MASK) == CMD_META_EXT_MAGIC);
    assert((mtag & CMD_META_MAGIC_MASK) == CMD_META_INLINE_MAGIC);
    assert(latag == CMD_META_INLINE_MAGIC);

    // Submit via gx2_enqueue_batch on producer thread (asserts rpc_mtx_held == 0 during submit!)
    current_thread = (void *)2;
    g_nvn_presents = 200;
    done_seq = submit_seq;
    observed_fence_count = 0;
    watched_child = jump_o;
    int prev_publishes = publishes;
    int prev_ovf_checks = ovf_lock_checks;
    uint64_t root_h = (uint64_t)(uintptr_t)rh;
    gx2_enqueue_batch(&root_h, 1);
    assert(publishes == prev_publishes + 1);
    assert(ovf_lock_checks > prev_ovf_checks);
    assert(rpc_mtx_held == 0);
    uint64_t expected_seq = submit_seq;
    assert(root_o->slot_busy_seq[0] == expected_seq);
    assert(root_j->slot_busy_seq[0] == expected_seq);
    assert(mid_o->slot_busy_seq[0]  == expected_seq);
    assert(jump_o->slot_busy_seq[0] == expected_seq);
    assert(leaf_a->slot_busy_seq[0] == expected_seq);
    assert(leaf_b->slot_busy_seq[0] == expected_seq);
    assert(leaf_c->slot_busy_seq[0] == expected_seq);
    assert(leaf_d->slot_busy_seq[0] == expected_seq);
    assert(saw_fence(0xF00D1ull, expected_seq));
    assert(saw_fence(0xF00D2ull, expected_seq));
    assert(saw_fence(0xF00D3ull, expected_seq));

    // Trim while in-flight must retain every node in the nested CALL+JUMP chain
    nvn_cmdbuf_trim_overflow(done_seq, 200);
    assert(root_o->segs[0] && mid_o->segs[0] && jump_o->segs[0] && leaf_d->segs[0]);
    printf("PASS: O(1) inline+external sidecar stamps nested CALL+JUMP+FENCE without scanning commands and outside rpc_mtx\n");

    // Mutual CALL cycle on O(1) sidecar path (root_o <-> cyc_o) must terminate in O(1)
    Overflow *cyc_a = node(0x900000, 1024), *cyc_b = node(0xA00000, 1024);
    CmdRec *cah = header(cyc_a), *cbh = header(cyc_b);
    poison_stream_after_header(cah);
    poison_stream_after_header(cbh);
    init_rec(&cbx, cyc_a, cah, 1); rec_note_call(&cbx, (uint64_t)(uintptr_t)cbh); finalize_rec_header(&cbx); cleanup_rec(&cbx);
    init_rec(&cbx, cyc_b, cbh, 1); rec_note_call(&cbx, (uint64_t)(uintptr_t)cah); finalize_rec_header(&cbx); cleanup_rec(&cbx);
    uint64_t cyc_h = (uint64_t)(uintptr_t)cah;
    nvn_cmdbuf_on_submit(&cyc_h, 1, expected_seq + 1ull);
    assert(cyc_a->slot_busy_seq[0] == expected_seq + 1ull && cyc_b->slot_busy_seq[0] == expected_seq + 1ull);
    printf("PASS: O(1) mutual CALL cycle terminates cleanly\n");

    // Depth-cutoff re-visit: shared_o visited at depth 8 first (child_o at depth 9 skipped),
    // then visited at depth 1 in the SAME submit MUST still stamp child_o!
    Overflow *chain[10];
    CmdRec *chdr[10];
    for (int i = 0; i < 10; i++) {
        chain[i] = node(0xB00000ull + (uint64_t)i * 0x10000ull, 1024);
        chdr[i] = header(chain[i]);
        poison_stream_after_header(chdr[i]);
    }
    // chain[9] = deep child (leaf)
    init_rec(&cbx, chain[9], chdr[9], 1); finalize_rec_header(&cbx); cleanup_rec(&cbx);
    // chain[8] -> calls chain[9]; chain[7] -> chain[8]; ...; chain[1] -> chain[2]
    for (int i = 8; i >= 1; i--) {
        init_rec(&cbx, chain[i], chdr[i], 1);
        rec_note_call(&cbx, (uint64_t)(uintptr_t)chdr[i + 1]);
        finalize_rec_header(&cbx); cleanup_rec(&cbx);
    }
    // chain[0] calls chain[1] (reaching chain[8] at depth 8 -> chain[9] cutoff!) AND THEN calls chain[8] directly at depth 1!
    init_rec(&cbx, chain[0], chdr[0], 1);
    rec_note_call(&cbx, (uint64_t)(uintptr_t)chdr[1]);
    rec_note_call(&cbx, (uint64_t)(uintptr_t)chdr[8]);
    finalize_rec_header(&cbx); cleanup_rec(&cbx);
    uint64_t top_h = (uint64_t)(uintptr_t)chdr[0];
    uint64_t dseq = expected_seq + 2ull;
    nvn_cmdbuf_on_submit(&top_h, 1, dseq);
    assert(chain[8]->slot_busy_seq[0] == dseq);
    assert(chain[9]->slot_busy_seq[0] == dseq);
    printf("PASS: depth-cutoff re-visit at shallower depth still stamps deep children\n");

    // Reclaim all nodes + external sidecar arenas once overwritten & retired
    Overflow *all_nodes[] = { root_o, mid_o, jump_o, leaf_a, leaf_b, leaf_c, leaf_d, root_j, cyc_a, cyc_b };
    for (size_t i = 0; i < sizeof(all_nodes) / sizeof(all_nodes[0]); i++) {
        all_nodes[i]->overwritten = 1;
        all_nodes[i]->overwritten_seq = dseq;
    }
    for (int i = 0; i < 10; i++) {
        chain[i]->overwritten = 1;
        chain[i]->overwritten_seq = dseq;
    }
    nvn_cmdbuf_trim_overflow(dseq, 210);
    assert(s_overflow_total_bytes == 0);
    printf("PASS: O(1) sidecar nodes and external arenas reclaim cleanly on trim\n");
}
int main(void) {
    // Parent CALLs reusable child; child JUMPs into a different AddCommandMemory origin.
    // Both were last used long ago and are otherwise candidates for immediate slot trim.
    Overflow *parent=node(0x10000,1024),*child=node(0x20000,1024),*tail=node(0x30000,5*1024*1024);
    CmdRec *ph=header(parent),*ch=header(child);
    CmdRec *call=record((uint8_t *)ph+sizeof *ph,CMD_CALL,8);call->x[0]=1;
    uint64_t handle=(uint64_t)(uintptr_t)ch;memcpy(call->extra,&handle,8);
    record((uint8_t *)call+call->size,CMD_END,0);
    CmdRec *jump=record((uint8_t *)ch+sizeof *ch,CMD_JUMP,0);jump->x[0]=(uint64_t)(uintptr_t)tail->segs[0][0];
    CmdRec *fence=record(tail->segs[0][0],CMD_FENCE_SYNC,0);fence->x[0]=0xCAFE;
    record((uint8_t *)fence+fence->size,CMD_END,0);
    g_nvn_presents=100;done_seq=9;uint64_t root=(uint64_t)(uintptr_t)ph;
    watched_child=child;g_gx2.initialized=true;g_gx2.owner_thread=(void *)1;
    gx2_enqueue_batch(&root,1);
    assert(publishes==1 && submit_seq==10);
    assert(parent->slot_busy_seq[0]==10 && child->slot_busy_seq[0]==10 && tail->slot_busy_seq[0]==10);
    assert(observed_fence==0xCAFE && observed_fence_seq==10);
    nvn_cmdbuf_trim_overflow(backend_batch_done_seq(),100);
    assert(child->segs[0] && tail->segs[0]); // would be freed before the fix
    printf("PASS: nested reusable CALL and cross-origin JUMP retained until exact batch retirement\n");
    current_thread=(void *)1;gx2_enqueue_batch(&root,1);assert(direct_runs==1);
    printf("PASS: immediate-owner execution stamps the command graph\n");
    // A recursive CALL graph is bounded; do not recursively walk forever.
    jump->op=CMD_CALL;jump->size=sizeof(CmdRec)+8;jump->x[0]=1;memcpy(jump->extra,&handle,8);
    record((uint8_t *)jump+jump->size,CMD_END,0);
    nvn_cmdbuf_on_submit(&root,1,11);
    printf("PASS: recursive CALL cycle is bounded\n");
    nvn_cmdbuf_trim_overflow(11,107);
    assert(child->segs[0] && tail->segs[0]);
    nvn_cmdbuf_on_submit(&root,1,12); // static handle remains valid after >4 idle frames
    assert(child->slot_busy_seq[0]==12);
    printf("PASS: reusable static lists survive retirement and an idle interval\n");
    // Once guest command memory is actually overwritten, retired storage can be reaped.
    parent->overwritten=child->overwritten=tail->overwritten=1;
    parent->overwritten_seq=child->overwritten_seq=tail->overwritten_seq=12;
    nvn_cmdbuf_trim_overflow(12,113);assert(s_overflow_total_bytes==0);
    printf("PASS: overwritten retired command storage remains reclaimable\n");
    test_sidecar_nested_call_jump_o1();
    return 0;
}
'''


def main():
    with tempfile.TemporaryDirectory(prefix='acnh-submit-lifetime-') as td:
        td=Path(td)
        src=td/'test.c';exe=td/'test'
        src.write_text(PRE+TYPES+FUNC+FIFO_STUB+FIFO+TEST)
        subprocess.run(['clang','-std=c11','-O1','-Wall','-Wextra','-Werror',str(src),'-o',str(exe)],check=True)
        subprocess.run([str(exe)],check=True)


if __name__=='__main__':
    main()
