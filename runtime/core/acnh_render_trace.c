#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "acnh_render_trace.h"
#include "wiiu_platform.h"
#include "rt.h"

#ifndef ACNH_RENDER_TRACE_CONFIG
#define ACNH_RENDER_TRACE_CONFIG "/vol/external01/acnh_render_trace.txt"
#endif
#ifndef ACNH_RENDER_TRACE_OUTPUT
#define ACNH_RENDER_TRACE_OUTPUT "/vol/external01/acnh_render_trace.bin"
#endif
uint32_t g_acnh_render_trace_active;
static bool s_trace_enabled, s_trace_checked;
static uint32_t s_trace_delay, s_trace_duration;
static uint64_t s_trace_begin, s_trace_end;
static int s_trace_fd = -1;
static uint32_t s_trace_seq, s_trace_bytes;

void acnh_render_trace_init(void) {
    if (s_trace_checked) return;
    s_trace_checked = true;
    char config[64] = {0};
#ifndef __WIIU__
    const char *env = getenv("ACNH_RENDER_TRACE");
    if (!env || env[0] != '1') return;
    snprintf(config, sizeof config, "%s", env);
#else
    int fd = open(ACNH_RENDER_TRACE_CONFIG, O_RDONLY);
    if (fd < 0) return;
    int n = read(fd, config, sizeof config - 1u); close(fd);
    if (n <= 0 || config[0] != '1') return;
#endif
    unsigned delay = 35u, duration = 1000u;
    sscanf(config + 1, "%u %u", &delay, &duration);
    if (delay > 3600u) delay = 3600u;
    if (duration > 5000u) duration = 5000u;
    if (!duration) duration = 1000u;
    s_trace_delay = delay; s_trace_duration = duration;
    __atomic_store_n(&s_trace_enabled,true,__ATOMIC_RELEASE);
    LOG("[render-trace] armed delay=%us duration=%ums cap=16MiB payload<=4096B\n", delay, duration);
}

bool acnh_render_trace_armed(void) { return __atomic_load_n(&s_trace_enabled,__ATOMIC_RELAXED); }

bool acnh_render_trace_active_slow(void) {
    if (!__atomic_load_n(&s_trace_enabled,__ATOMIC_RELAXED) || !s_trace_begin) return false;
    uint64_t now = wiiu_time_ns();
    if (now >= s_trace_end) {
        wiiu_atomic_lock(61u);
        if (s_trace_fd >= 0) { close(s_trace_fd); s_trace_fd = -1; }
        __atomic_store_n(&s_trace_enabled,false,__ATOMIC_RELEASE);
        __atomic_store_n(&g_acnh_render_trace_active,0u,__ATOMIC_RELEASE);
        wiiu_atomic_unlock(61u);
        return false;
    }
    return now >= s_trace_begin;
}

void acnh_render_trace_frame(uint32_t draws) {
    if (!__atomic_load_n(&s_trace_enabled,__ATOMIC_RELAXED) || s_trace_begin || draws < 15u || draws >= 60u) return;
    s_trace_begin = wiiu_time_ns() + (uint64_t)s_trace_delay * 1000000000ull;
    s_trace_end = s_trace_begin + (uint64_t)s_trace_duration * 1000000ull;
    __atomic_store_n(&g_acnh_render_trace_active,1u,__ATOMIC_RELEASE);
    LOG("[render-trace] triggered at low-draw UI frame; capture begins after %us\n", s_trace_delay);
}

static void trace_be32(uint8_t *p, uint32_t v) {
    p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v;
}

static bool trace_write_all(const void *data, uint32_t size) {
    const uint8_t *p = data;
    while (size) {
        int n = write(s_trace_fd, p, size);
        if (n <= 0) return false;
        p += n; size -= (uint32_t)n;
    }
    return true;
}

void acnh_render_trace_emit(uint32_t stage, uint32_t object, uint32_t aux,
                            uint32_t slot, uint32_t address,
                            const void *data, uint32_t size) {
    if (!acnh_render_trace_active()) return;
    if (size > 4096u) size = 4096u;
    if (!data) size = 0u;
    wiiu_atomic_lock(61u);
    // Another producer may have ended/capped the capture after our active()
    // check. Never reopen O_TRUNC after the writer has been sealed.
    if (!__atomic_load_n(&s_trace_enabled,__ATOMIC_RELAXED)) {
        wiiu_atomic_unlock(61u); return;
    }
    if (s_trace_bytes + 48u + size > 16u * 1024u * 1024u) {
        if (s_trace_fd >= 0) { close(s_trace_fd); s_trace_fd = -1; }
        __atomic_store_n(&s_trace_enabled,false,__ATOMIC_RELEASE);
        __atomic_store_n(&g_acnh_render_trace_active,0u,__ATOMIC_RELEASE);
        wiiu_atomic_unlock(61u); return;
    }
    if (s_trace_fd < 0) {
#ifndef __WIIU__
        const char *out_path = getenv("ACNH_RENDER_TRACE_OUT");
        if (!out_path || !out_path[0]) out_path = "./acnh_render_trace.bin";
        s_trace_fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
#else
        s_trace_fd = open(ACNH_RENDER_TRACE_OUTPUT, O_WRONLY | O_CREAT | O_TRUNC, 0666);
#endif
    }
    if (s_trace_fd >= 0) {
        uint64_t us = wiiu_time_ns() / 1000ull;
        uint32_t fields[12] = {0x41545231u, stage, ++s_trace_seq,
            (uint32_t)(us >> 32), (uint32_t)us, object, aux, slot, address, size, 0u, 0u};
        uint8_t header[48];
        for (unsigned i = 0; i < 12u; i++) trace_be32(header + 4u*i, fields[i]);
        // One record owns the writer lock through its payload. No guest writes.
        if (trace_write_all(header, sizeof header) && trace_write_all(data, size)) s_trace_bytes += 48u + size;
        else { close(s_trace_fd); s_trace_fd = -1; __atomic_store_n(&s_trace_enabled,false,__ATOMIC_RELEASE); __atomic_store_n(&g_acnh_render_trace_active,0u,__ATOMIC_RELEASE); }
    }
    wiiu_atomic_unlock(61u);
}
