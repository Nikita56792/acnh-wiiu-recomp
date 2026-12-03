#pragma once
#include <stdbool.h>
#include <stdint.h>
// Opt-in bounded diagnostic snapshots; payload retains its source byte order.
extern uint32_t g_acnh_render_trace_active;
void acnh_render_trace_init(void);
bool acnh_render_trace_active_slow(void);
static inline bool acnh_render_trace_active(void) {
    return __builtin_expect(g_acnh_render_trace_active != 0u, 0) &&
           acnh_render_trace_active_slow();
}
bool acnh_render_trace_armed(void);
void acnh_render_trace_frame(uint32_t draws);
void acnh_render_trace_emit(uint32_t stage, uint32_t object, uint32_t aux,
                            uint32_t slot, uint32_t address,
                            const void *data, uint32_t size);
