#!/usr/bin/env python3
"""Compile the actual UI probe include; verify opt-in, bounds and callback transparency."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
HARNESS = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "cpu.h"
#include "guest_mem.h"
#define GUEST_LO 0x1000ull
#define GUEST_HI 0x20000ull
static uint64_t now_ns = 1000000000ull;
static int locks, overrides, lines, anim_calls, matrix_calls;
static GuestFn anim_hook, matrix_hook, material_hook;
static bool pipeline;
static unsigned pipeline_records;
static void test_log(const char *fmt, ...) { (void)fmt; lines++; }
#define LOG(...) test_log(__VA_ARGS__)
uint64_t wiiu_time_ns(void) { return now_ns; }
void wiiu_atomic_lock(uint32_t b) { assert(b == 62u && locks == 0); locks++; }
void wiiu_atomic_unlock(uint32_t b) { assert(b == 62u && locks == 1); locks--; }
static void animate_original(Cpu *c) {
    assert(!locks);
    anim_calls++;
    le_st32(c->mem + (uint32_t)c->x[1] + 0x30u,
            le_ld32(c->mem + (uint32_t)c->x[0] + 0x20u));
    c->x[0] = 0x12345678u; c->x[30] = 0x11112222u;
    c->nzcv ^= 0xf0000000u; c->v[0].b[0] ^= 0x55u;
}
GuestFn dispatch_lookup(uint64_t a) { assert(a == 0x02910cb0ull || a == 0x029116a0ull); return animate_original; }
void hle_game_0292f060(Cpu *c) {
    assert(!locks);
    matrix_calls++;
    le_st32(c->mem + (uint32_t)c->x[0] + 0x7cu,
            le_ld32(c->mem + (uint32_t)c->x[0] + 0x30u));
    c->x[0] = 0x87654321u; c->x[30] = 0x33334444u;
    c->nzcv ^= 0x10000000u; c->v[1].b[0] ^= 0x33u;
}
void hle_override(uint64_t a, GuestFn f, const char *name) {
    (void)name; overrides++;
    if (a == 0x02910cb0ull) anim_hook = f;
    else if (a == 0x029116a0ull) material_hook = f;
    else { assert(a == 0x0292f060ull); matrix_hook = f; }
}
uint32_t g_acnh_render_trace_active;
void acnh_render_trace_init(void) {}
bool acnh_render_trace_active_slow(void) { return pipeline; }
bool acnh_render_trace_armed(void) { return pipeline; }
void acnh_render_trace_emit(uint32_t s,uint32_t o,uint32_t a,uint32_t sl,uint32_t ad,const void*d,uint32_t n) {(void)s;(void)o;(void)a;(void)sl;(void)ad;(void)d;(void)n; pipeline_records++;}
#include "acnh_ui_trace.inc"
static void marker(const char *mode) {
    remove(ACNH_UI_TRACE_PATH);
    unsetenv("ACNH_UI_TRACE");
    unsetenv("ACNH_RENDER_TRACE");
    if (!strcmp(mode, "missing")) return;
    FILE *f = fopen(ACNH_UI_TRACE_PATH, "wb"); assert(f);
    if (!strcmp(mode, "on")) { fputc('1', f); setenv("ACNH_UI_TRACE", "1", 1); }
    if (!strcmp(mode, "pipeline")) { fputc('1', f); setenv("ACNH_UI_TRACE", "1", 1); setenv("ACNH_RENDER_TRACE", "1", 1); }
    if (!strcmp(mode, "delay")) { fputs("1 35", f); setenv("ACNH_UI_TRACE", "1 35", 1); }
    if (!strcmp(mode, "zero")) { fputc('0', f); setenv("ACNH_UI_TRACE", "0", 1); }
    if (!strcmp(mode, "empty")) { setenv("ACNH_UI_TRACE", "", 1); }
    if (!strcmp(mode, "nul")) { fputc(0, f); setenv("ACNH_UI_TRACE", "", 1); }
    fclose(f);
}
int main(int argc, char **argv) {
    assert(argc == 2); pipeline = !strcmp(argv[1], "pipeline"); g_acnh_render_trace_active = pipeline ? 1u : 0u; marker(argv[1]);
    ui_trace_register();
    int delayed = !strcmp(argv[1], "delay");
    int on = !strcmp(argv[1], "on") || delayed || pipeline;
    assert(overrides == (on ? (pipeline ? 3 : 2) : 0));
    marker(on ? "zero" : "on"); ui_trace_register(); // Read once, including failure/empty.
    assert(overrides == (on ? (pipeline ? 3 : 2) : 0));
    if (!on) { assert(!lines && !anim_calls && !matrix_calls && !locks); return 0; }
    uint8_t *mem = calloc(1, GUEST_HI), *expected_mem = calloc(1, GUEST_HI);
    assert(mem && expected_mem);
    Cpu c = {0}, expected;
    c.mem = mem; c.sp = 0x10000u; c.x[2] = 0x5000u;
    le_st32(mem + 0x1018u, 0x6000u);
    le_stf32(mem + 0x1020u, 1.25f);
    if (delayed) {
        assert(s_ui_trace.not_before_ns == now_ns + 35000000000ull);
        c.x[0] = 0x1000u; c.x[1] = 0x2000u; anim_hook(&c);
        assert(!s_ui_trace.start_ns && !s_ui_trace.pane[0].pane && !s_ui_trace.lines);
        now_ns = s_ui_trace.not_before_ns - 1ull;
        c.x[0] = 0x1000u; c.x[1] = 0x3000u; anim_hook(&c);
        assert(!s_ui_trace.start_ns && !s_ui_trace.pane[0].pane && !s_ui_trace.lines);
        now_ns++;
        le_stf32(mem + 0x2030u, 0.0f); // A moving pane at the exact arm deadline.
        le_stf32(mem + 0x3030u, 0.0f);
    } else assert(s_ui_trace.not_before_ns == now_ns); // Plain '1': no delay.
    c.x[0] = 0x1000u; c.x[1] = 0x2000u;
    expected = c; expected.mem = expected_mem; memcpy(expected_mem, mem, GUEST_HI);
    animate_original(&expected); anim_hook(&c);
    expected.mem = mem; assert(!memcmp(&expected, &c, sizeof c));
    assert(!memcmp(mem, expected_mem, GUEST_HI));
    assert(s_ui_trace.pane[0].pane == 0x2000u && s_ui_trace.start_ns == now_ns);
    c.x[0] = 0x2000u; expected = c; expected.mem = expected_mem;
    memcpy(expected_mem, mem, GUEST_HI); hle_game_0292f060(&expected); matrix_hook(&c);
    expected.mem = mem; assert(!memcmp(&expected, &c, sizeof c));
    assert(!memcmp(mem, expected_mem, GUEST_HI));
    for (uint32_t pane = 0x3000u; pane <= 0x4000u; pane += 0x1000u) {
        c.x[0] = 0x1000u; c.x[1] = pane; anim_hook(&c);
    }
    assert(s_ui_trace.pane[1].pane == 0x3000u); // Third identity is never selected.
    uint32_t old = s_ui_trace.lines;
    c.x[0] = 0x1000u; c.x[1] = 0x4000u; anim_hook(&c); assert(s_ui_trace.lines == old);
    for (unsigned i = 0; i < UI_TRACE_LIMIT + 20u; i++) {
        c.x[0] = 0x1000u; c.x[1] = 0x2000u; anim_hook(&c);
    }
    assert(s_ui_trace.lines == UI_TRACE_LIMIT && s_ui_trace.done);
    // A separate window expiration check must stop even when the line cap is not reached.
    s_ui_trace.done = 0; s_ui_trace.lines = 5;
    now_ns += UI_TRACE_NS;
    c.x[0] = 0x1000u; c.x[1] = 0x2000u; anim_hook(&c);
    assert(s_ui_trace.lines == 5 && s_ui_trace.done && !locks);
    assert((unsigned)anim_calls > UI_TRACE_LIMIT); // Originals continue after the probe ends.
    if (pipeline) {
        assert(material_hook);
        c.x[0] = 0x1000u; c.x[1] = 0x2000u; c.x[2] = 0x5000u;
        le_st32(mem + 0x2018u, 0x7000u);
        expected = c; expected.mem = expected_mem; memcpy(expected_mem,mem,GUEST_HI);
        animate_original(&expected); material_hook(&c);
        expected.mem=mem;
        assert(!memcmp(&expected,&c,sizeof c) && !memcmp(mem,expected_mem,GUEST_HI));
    }
    assert(pipeline_records > 0u || !pipeline);
    free(mem); free(expected_mem);
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="acnh-ui-trace-") as tmp:
    tmp = Path(tmp)
    src = tmp / "test.c"
    src.write_text(HARNESS)
    exe = tmp / "test"
    subprocess.run([
        "cc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror",
        f'-DACNH_UI_TRACE_PATH="{tmp / "marker.txt"}"',
        f"-I{ROOT / 'runtime/include'}", f"-I{ROOT / 'runtime/hle'}",
        str(src), "-o", str(exe),
    ], check=True)
    for mode in ("missing", "empty", "zero", "nul", "on", "delay", "pipeline"):
        subprocess.run([str(exe), mode], check=True)
        print(f"PASS UI trace {mode}: opt-in/read-once, no disabled hooks, bounded transparent callbacks")
