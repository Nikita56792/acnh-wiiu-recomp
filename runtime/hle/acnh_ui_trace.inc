// Private Tier-15 opt-in UI cadence probes. No guest writes beyond the original callbacks.
#include "acnh_render_trace.h"
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#include "wiiu_platform.h"

#ifndef ACNH_UI_TRACE_PATH
#define ACNH_UI_TRACE_PATH "/vol/external01/acnh_ui_trace.txt"
#endif

#define UI_TRACE_LIMIT 256u
#define UI_TRACE_NS 2000000000ull

typedef struct UiTracePane {
    uint32_t pane, anim, seq;
} UiTracePane;
static struct {
    int checked, enabled, done;
    uint64_t start_ns, not_before_ns;
    uint32_t lines, seq;
    UiTracePane pane[2];
} s_ui_trace;

static bool ui_trace_va(uint64_t va, uint32_t size) {
    return va >= GUEST_LO && va < GUEST_HI && size <= GUEST_HI - va;
}

static uint32_t ui_trace_hash(const uint8_t *p, uint32_t size) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < size; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

// Caller holds bucket 62. No lock is held while executing a guest callback.
static bool ui_trace_room(uint64_t now) {
    if (!s_ui_trace.enabled || s_ui_trace.done) return false;
    if (now < s_ui_trace.not_before_ns) return false;
    if (s_ui_trace.lines >= UI_TRACE_LIMIT ||
        (s_ui_trace.start_ns && now - s_ui_trace.start_ns >= UI_TRACE_NS)) {
        s_ui_trace.done = 1;
        return false;
    }
    return true;
}

static void ui_trace_animate(Cpu *c) {
    GuestFn orig = dispatch_lookup(0x02910cb0ull);
    if (!orig) return;
    uint32_t anim = (uint32_t)c->x[0], pane = (uint32_t)c->x[1];
    uint32_t content = (uint32_t)c->x[2];
    bool pipeline = acnh_render_trace_active();
    if (pipeline) {
        if (ui_trace_va(anim, 0x60u)) acnh_render_trace_emit(1u, pane, anim, 0u, anim, c->mem + anim, 0x60u);
        if (ui_trace_va(anim, 0x60u)) {
            uint32_t resource = le_ld32(c->mem + anim + 0x18u);
            if (ui_trace_va(resource, 0x100u)) acnh_render_trace_emit(18u, pane, anim, 0u, resource, c->mem + resource, 0x100u);
        }
        if (ui_trace_va(content, 0x100u)) acnh_render_trace_emit(2u, pane, anim, 0u, content, c->mem + content, 0x100u);
        if (ui_trace_va(pane, 0x100u)) acnh_render_trace_emit(3u, pane, anim, 0u, pane, c->mem + pane, 0x100u);
    }
    uint32_t before[8];
    float frame = 0.0f;
    bool capture = false;
    wiiu_atomic_lock(62u);
    capture = ui_trace_room(wiiu_time_ns()) &&
              ui_trace_va(c->x[0], 0x28u) && ui_trace_va(c->x[1], 0xa0u);
    wiiu_atomic_unlock(62u);
    if (capture) {
        memcpy(before, c->mem + pane + 0x30u, sizeof before);
        frame = le_ldf32(c->mem + anim + 0x20u);
    }
    orig(c);
    if (pipeline && ui_trace_va(pane, 0x100u)) acnh_render_trace_emit(4u, pane, anim, 0u, pane, c->mem + pane, 0x100u);
    if (!capture) return;
    uint64_t now = wiiu_time_ns();
    wiiu_atomic_lock(62u);
    if (ui_trace_room(now)) {
        UiTracePane *slot = NULL;
        for (uint32_t i = 0; i < 2u; i++)
            if (s_ui_trace.pane[i].pane == pane) slot = &s_ui_trace.pane[i];
        // Start at actual animation motion, not the first static/fade setup callback.
        if (!slot && memcmp(before, c->mem + pane + 0x30u, sizeof before) != 0) {
            for (uint32_t i = 0; i < 2u; i++) {
                if (!s_ui_trace.pane[i].pane) { slot = &s_ui_trace.pane[i]; break; }
            }
            if (slot) { slot->pane = pane; slot->anim = anim; }
        }
        if (slot) {
            if (!s_ui_trace.start_ns) s_ui_trace.start_ns = now;
            slot->seq = ++s_ui_trace.seq;
            s_ui_trace.lines++;
            LOG("[ui-cadence/anim] us=%llu seq=%u cpu=%p anim=%08x pane=%08x af=%.7g in=%08x out=%08x t=(%.7g,%.7g)->(%.7g,%.7g)\n",
                (unsigned long long)((now - s_ui_trace.start_ns) / 1000ull), slot->seq,
                (void *)c, anim, pane, (double)frame,
                ui_trace_hash((const uint8_t *)before, sizeof before),
                ui_trace_hash(c->mem + pane + 0x30u, sizeof before),
                (double)le_ldf32((uint8_t *)before), (double)le_ldf32((uint8_t *)before + 4u),
                (double)le_ldf32(c->mem + pane + 0x30u), (double)le_ldf32(c->mem + pane + 0x34u));
        }
    }
    wiiu_atomic_unlock(62u);
}

static void ui_trace_matrix(Cpu *c) {
    uint32_t pane = (uint32_t)c->x[0], seq = 0u;
    uint32_t input = 0u, before = 0u;
    bool capture = false;
    wiiu_atomic_lock(62u);
    if (ui_trace_room(wiiu_time_ns()) && ui_trace_va(c->x[0], 0xa0u)) {
        for (uint32_t i = 0; i < 2u; i++) {
            if (s_ui_trace.pane[i].pane == pane) {
                seq = s_ui_trace.pane[i].seq;
                input = ui_trace_hash(c->mem + pane + 0x30u, 32u);
                before = ui_trace_hash(c->mem + pane + 0x70u, 48u);
                capture = true;
            }
        }
    }
    wiiu_atomic_unlock(62u);
    hle_game_0292f060(c);
    if (ui_trace_va(pane, 0x100u)) acnh_render_trace_emit(5u, pane, seq, 0u, pane, c->mem + pane, 0x100u);
    if (!capture) return;
    uint64_t now = wiiu_time_ns();
    wiiu_atomic_lock(62u);
    if (ui_trace_room(now)) {
        s_ui_trace.lines++;
        LOG("[ui-cadence/mtx] us=%llu seq=%u cpu=%p pane=%08x xf=%08x in=%08x out=%08x xy=(%.7g,%.7g)\n",
            (unsigned long long)((now - s_ui_trace.start_ns) / 1000ull), seq, (void *)c, pane, input,
            before, ui_trace_hash(c->mem + pane + 0x70u, 48u),
            (double)le_ldf32(c->mem + pane + 0x7cu), (double)le_ldf32(c->mem + pane + 0x8cu));
    }
    wiiu_atomic_unlock(62u);
}

// Material animations carry FLTS/FLTP/color channels separately from Pane FLPA.
// Preserve the actual original callback; capture both the object and its SRT block.
static void ui_trace_material(Cpu *c) {
    GuestFn orig = dispatch_lookup(0x029116a0ull);
    if (!orig) return;
    uint32_t anim=(uint32_t)c->x[0], mat=(uint32_t)c->x[1], content=(uint32_t)c->x[2];
    bool capture=acnh_render_trace_active();
    if (capture) {
        if (ui_trace_va(anim,0x60u)) acnh_render_trace_emit(25u,mat,anim,0u,anim,c->mem+anim,0x60u);
        if (ui_trace_va(content,0x100u)) acnh_render_trace_emit(24u,mat,anim,0u,content,c->mem+content,0x100u);
        if (ui_trace_va(mat,0x60u)) acnh_render_trace_emit(21u,mat,anim,0u,mat,c->mem+mat,0x60u);
    }
    orig(c);
    if (capture && ui_trace_va(mat,0x60u)) {
        acnh_render_trace_emit(23u,mat,anim,0u,mat,c->mem+mat,0x60u);
        uint32_t params=le_ld32(c->mem+mat+0x18u);
        if (ui_trace_va(params,0x200u)) acnh_render_trace_emit(22u,mat,anim,0u,params,c->mem+params,0x200u);
    }
}

static void ui_trace_register(void) {
    if (s_ui_trace.checked) return;
    s_ui_trace.checked = 1;
    acnh_render_trace_init();
    uint32_t delay_s = 0u;
#ifndef __WIIU__
    const char *env = getenv("ACNH_UI_TRACE");
    if (env && env[0] != '\0' && env[0] != '0') {
        s_ui_trace.enabled = 1;
        if (env[1] == ' ' || env[1] == '\t') {
            unsigned long delay = strtoul(env + 1, NULL, 10);
            delay_s = delay > 3600ul ? 3600u : (uint32_t)delay;
        }
    }
    if (!s_ui_trace.enabled && !acnh_render_trace_armed() && !acnh_render_trace_active()) {
        const char *renv = getenv("ACNH_RENDER_TRACE");
        if (!renv || renv[0] != '1') return;
    }
#else
    int fd = open(ACNH_UI_TRACE_PATH, O_RDONLY);
    if (fd >= 0) {
        char marker[32] = {0};
        s_ui_trace.enabled = read(fd, marker, sizeof marker - 1u) > 0 && marker[0] != 0 && marker[0] != '0';
        if (s_ui_trace.enabled && (marker[1] == ' ' || marker[1] == '\t')) {
            unsigned long delay = strtoul(marker + 1, NULL, 10);
            delay_s = delay > 3600ul ? 3600u : (uint32_t)delay;
        }
        close(fd);
    }
    if (!s_ui_trace.enabled && !acnh_render_trace_active()) {
        // Pipeline may be armed for a future instant. Register transparent hooks
        // when its config exists; the writer enforces the actual time window.
        int pfd = open("/vol/external01/acnh_render_trace.txt", O_RDONLY);
        char on = 0; if (pfd >= 0) { read(pfd, &on, 1); close(pfd); }
        if (on != '1') return;
    }
#endif
    s_ui_trace.not_before_ns = wiiu_time_ns() + (uint64_t)delay_s * 1000000000ull;
    if (acnh_render_trace_armed())
        hle_override(0x029116a0ull, ui_trace_material, "trace::ui2d::AnimateMaterial");
    hle_override(0x02910cb0ull, ui_trace_animate, "trace::ui2d::AnimatePane");
    hle_override(0x0292f060ull, ui_trace_matrix, "trace::ui2d::CalculateMtx");
    LOG("[ui-cadence] armed delay=%us: first two moving panes, 2s / 256 lines; identities are not asset names\n", delay_s);
}
