// Headless null NVN renderer backend for native macOS/POSIX host boot runner (build/acnh_host).
// Wrapped in #ifndef __WIIU__ so Wii U Makefile's $(wildcard runtime/nvn/*.c) ignores it cleanly.
#ifndef __WIIU__

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "acnh_bot.h"
#include "nvn.h"
#include "rt.h"
#include "wiiu_platform.h"

static volatile uint64_t g_host_fence_seq = 1;
static volatile uint32_t g_host_frame_num = 0;
static volatile int      g_host_swap_interval = 1;
static uint64_t          g_host_backend_t0_ns = 0;

void backend_init(void) {
    g_host_backend_t0_ns = wiiu_time_ns();
    g_host_fence_seq = 1;
    g_host_frame_num = 0;
    LOG("[nvn/host] null headless backend initialized\n");
}

void backend_shutdown(void) {
    LOG("[nvn/host] null headless backend shutdown (frames=%u)\n",
        (unsigned)g_host_frame_num);
}

void backend_execute(uint64_t handle) {
    (void)handle;
}

void backend_execute_batch(const uint64_t *handles, int count) {
    (void)handles;
    (void)count;
}

void backend_present(NvnTexture *tex, const int crop[4]) {
    (void)tex;
    (void)crop;
    uint32_t f = __atomic_add_fetch(&g_host_frame_num, 1u, __ATOMIC_RELAXED);
    uint64_t now = wiiu_time_ns();
    double elapsed_s = g_host_backend_t0_ns ? (double)(now - g_host_backend_t0_ns) * 1e-9 : 0.0;
    if (!acnh_bot_enabled() || f <= 5u || (f % 60u) == 0u) {
        LOG("[ACNH] HOST frame=%u draws=%u (+%.3fs)%s%s\n",
            (unsigned)f, (unsigned)g_nvn_last_frame_draws, elapsed_s,
            acnh_bot_enabled() ? " phase=" : "",
            acnh_bot_enabled() ? acnh_bot_phase_name() : "");
    }
    if (f == 1u) {
        Cpu *c = kernel_current_cpu();
        if (c) acnh_dump_heap_watermarks(c);
    }
    wiiu_log_flush();
    wiiu_sleep_ns(1000000ull);
}

void backend_texture_destroyed(NvnTexture *tex) {
    if (tex) {
        tex->backend = NULL;
        tex->tracked = false;
    }
}

void backend_sampler_destroyed(void *sampler_backend) {
    free(sampler_backend);
}

void backend_program_destroyed(NvnProgram *prog) {
    free(prog);
}

void backend_texture_view_format(NvnTexture *tex, uint32_t format) {
    (void)tex;
    (void)format;
}

void backend_pool_written(uint64_t addr, uint64_t size) {
    (void)addr;
    (void)size;
}

void backend_sync(void) {
}

void backend_drain_fifo(void) {
}

void backend_flush(void) {
}

uint64_t backend_fence_seq(void) {
    return __atomic_fetch_add(&g_host_fence_seq, 1ull, __ATOMIC_RELAXED);
}

bool backend_seq_is_done(uint64_t seq) {
    (void)seq;
    return true;
}

void backend_wait_seq(uint64_t seq) {
    (void)seq;
}

uint64_t backend_batch_submit_seq(void) {
    return 0ull;
}

uint64_t backend_batch_done_seq(void) {
    return 0ull;
}

void backend_wait_batch_seq(uint64_t seq) {
    (void)seq;
}

void backend_set_swap_interval(int interval) {
    g_host_swap_interval = interval;
}

#else
typedef int acnh_host_null_backend_wiiu_unused_t;
#endif
