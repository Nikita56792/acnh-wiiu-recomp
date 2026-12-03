// Cafe OS / WUT platform abstraction: Core 0/1/2 threading, MEM1/MEM2 allocators,
// zero-stall Core 0 async SD/UDP logger, and OSGetSystemTime hardware profiler.
// Also provides a clean POSIX host implementation when compiled without __WIIU__ (for macOS unit tests).
#pragma once
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Espresso core assignments
#define WIIU_CORE_AUX   0   // 512 KiB L2: Cafe OS + telemetry + compute/culling workers
#define WIIU_CORE_MAIN  1   // 2 MiB L2:   Main ACNH thread + AppCalc/AppDraw + GX2 submit
#define WIIU_CORE_IO    2   // 512 KiB L2: Audio DSP feeder + async LZ4 RomFS I/O + atomic saves

// Platform lifecycle
bool     wiiu_platform_init(void);
void     wiiu_platform_shutdown(void);
bool     wiiu_platform_proc_running(void);

// Zero-stall async logger (writes to OSReport + Core 0 SD ring buffer + crash dump)
void     wiiu_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void     wiiu_log_flush(void);
void     wiiu_log_flush_sync(void);
void     wiiu_log_set_gpu_diag(uint64_t frame_count, uint32_t frame_draws, uint32_t in_render_pass,
                               uint64_t last_vs_hash, uint64_t last_fs_hash,
                               uint64_t gx2_submitted, uint64_t gx2_retired,
                               uint32_t mem1_fallbacks, uint32_t shader_misses);
void     wiiu_log_set_perf_counters(uint32_t gx2_drains, uint32_t gx2_flushes,
                                    uint32_t rom_reads, uint32_t lz4_misses);
void     wiiu_register_stall_cb(void (*cb)(void));
void     wiiu_log_get_stats(uint32_t *out_dropped, const char **out_path);

// High-resolution monotonic clock (nanoseconds & Switch 19.2 MHz ticks)
uint64_t wiiu_time_ns(void);
uint64_t wiiu_switch_ticks(void);  // 19,200,000 Hz
int64_t  wiiu_get_tb_to_systime_delta(void);
void     wiiu_sleep_ns(uint64_t ns);

// Memory allocation & cache maintenance
void    *wiiu_mem2_alloc(size_t size, size_t align);
void     wiiu_mem2_free(void *ptr);
size_t   wiiu_mem2_free_bytes(void);
uint32_t wiiu_platform_mem2_total_mb(void);

void    *wiiu_mem1_alloc(size_t size, size_t align);
void     wiiu_mem1_free(void *ptr);
size_t   wiiu_mem1_free_bytes(void);
size_t   wiiu_mem1_max_alloc_bytes(size_t align);

void     wiiu_dcache_flush(const void *ptr, size_t size);
void     wiiu_dcache_invalidate(void *ptr, size_t size);

// Native threading & sync primitives (backed by coreinit OSThread/OSMutex/OSCondition on Wii U, pthread on host)
typedef struct WiiuMutex WiiuMutex;
typedef struct WiiuCond  WiiuCond;
typedef struct WiiuThread WiiuThread;

// Lightweight zero-scheduler-spinlock fast mutex (64-byte aligned value type:
// OSFastMutex [44 B] on Wii U Cafe OS, pthread_mutex_t [<=64 B] on POSIX host).
typedef struct __attribute__((aligned(64))) WiiuFastMutex {
    uint64_t opaque[8];
} WiiuFastMutex;

void        wiiu_fast_mutex_init(WiiuFastMutex *m, const char *name);
void        wiiu_fast_mutex_lock(WiiuFastMutex *m);
bool        wiiu_fast_mutex_trylock(WiiuFastMutex *m);
void        wiiu_fast_mutex_unlock(WiiuFastMutex *m);

WiiuMutex  *wiiu_mutex_create(void);
void        wiiu_mutex_destroy(WiiuMutex *m);
void        wiiu_mutex_lock(WiiuMutex *m);
bool        wiiu_mutex_trylock(WiiuMutex *m);
void        wiiu_mutex_unlock(WiiuMutex *m);

WiiuCond   *wiiu_cond_create(void);
void        wiiu_cond_destroy(WiiuCond *cv);
void        wiiu_cond_wait(WiiuCond *cv, WiiuMutex *m);
bool        wiiu_cond_timedwait_ns(WiiuCond *cv, WiiuMutex *m, uint64_t timeout_ns);
void        wiiu_cond_signal(WiiuCond *cv);
void        wiiu_cond_broadcast(WiiuCond *cv);

typedef void (*WiiuThreadFn)(void *arg);
WiiuThread *wiiu_thread_create(const char *name, WiiuThreadFn fn, void *arg,
                               size_t stack_size, int priority, int core_affinity);
void        wiiu_thread_set_affinity_mask(WiiuThread *t, uint32_t switch_core_mask);
void        wiiu_thread_set_priority(WiiuThread *t, int priority);
void        wiiu_thread_join(WiiuThread *t);
void        wiiu_thread_yield(void);
int         wiiu_current_core(void);

// Per-frame hardware phase profiler
void        wiiu_prof_frame_begin(void);
void        wiiu_prof_mark(const char *phase);
void        wiiu_prof_frame_end(void);

// 64-bucket striped OSFastMutex locks for guest LL/SC & kernel atomics (zero lwarx/stwcx. hazards)
void        wiiu_atomic_lock(uint32_t bucket);
void        wiiu_atomic_unlock(uint32_t bucket);
