// Cafe OS / WUT platform abstraction for acnh-wiiu:
//   - Core 0/1/2 threading (OSThread, OSFastMutex, OSFastCondition, OSAlarm timed waits)
//   - MEM2 (default expanded heap) & MEM1 (eDRAM expanded heap wrapped over MEM1 frame heap)
//   - Zero-stall Core 0 async SD ring-buffer logger + OSReport (explicit FSGetMountSource(SD) + FSMount)
//   - High-resolution OSGetSystemTime() clock (64-bit overflow-free ns & 19.2 MHz Switch ticks)
//   - Per-frame hardware phase profiler
//   - Clean POSIX/pthreads fallback when built without __WIIU__ (for macOS/Linux host testing)
#include "wiiu_platform.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __WIIU__
#include <malloc.h>
#include <unistd.h>
#include <coreinit/alarm.h>
#include <coreinit/cache.h>
#include <coreinit/condition.h>
#include <coreinit/core.h>
#include <coreinit/debug.h>
#include <coreinit/event.h>
#include <coreinit/exception.h>
#include <coreinit/fastcondition.h>
#include <coreinit/fastmutex.h>
#include <coreinit/filesystem.h>
#include <coreinit/memdefaultheap.h>
#include <coreinit/memexpheap.h>
#include <coreinit/memfrmheap.h>
#include <coreinit/memheap.h>
#include <coreinit/memory.h>
#include <coreinit/mutex.h>
#include <coreinit/systeminfo.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <proc_ui/procui.h>
#include <whb/proc.h>
#else
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>
#endif

// ============================================================================
// Shared lightweight GPU/runtime telemetry snapshot (lock-free, read by Core 0
// watchdog & Espresso exception crash handler)
// ============================================================================
typedef struct WiiuGpuDiag {
    volatile uint64_t frame_count;
    volatile uint32_t frame_draws;
    volatile uint32_t in_render_pass;
    volatile uint64_t last_vs_hash;
    volatile uint64_t last_fs_hash;
    volatile uint64_t gx2_submitted;
    volatile uint64_t gx2_retired;
    volatile uint32_t mem1_fallbacks;
    volatile uint32_t shader_misses;
    volatile uint32_t last_mem2_free_mb;
    volatile uint32_t last_mem1_free_kb;
    volatile uint32_t gx2_drains;
    volatile uint32_t gx2_flushes;
    volatile uint32_t rom_reads;
    volatile uint32_t lz4_misses;
} WiiuGpuDiag;

static WiiuGpuDiag g_gpu_diag;
static uint64_t    g_boot_time_ns = 0;
static void      (*g_stall_cb)(void) = NULL;

void wiiu_register_stall_cb(void (*cb)(void)) {
    g_stall_cb = cb;
}

void wiiu_log_set_perf_counters(uint32_t gx2_drains, uint32_t gx2_flushes,
                                uint32_t rom_reads, uint32_t lz4_misses) {
    g_gpu_diag.gx2_drains  = gx2_drains;
    g_gpu_diag.gx2_flushes = gx2_flushes;
    g_gpu_diag.rom_reads   = rom_reads;
    g_gpu_diag.lz4_misses  = lz4_misses;
}

void wiiu_log_set_gpu_diag(uint64_t frame_count, uint32_t frame_draws, uint32_t in_render_pass,
                           uint64_t last_vs_hash, uint64_t last_fs_hash,
                           uint64_t gx2_submitted, uint64_t gx2_retired,
                           uint32_t mem1_fallbacks, uint32_t shader_misses) {
    g_gpu_diag.frame_count    = frame_count;
    g_gpu_diag.frame_draws    = frame_draws;
    g_gpu_diag.in_render_pass = in_render_pass;
    g_gpu_diag.last_vs_hash   = last_vs_hash;
    g_gpu_diag.last_fs_hash   = last_fs_hash;
    g_gpu_diag.gx2_submitted  = gx2_submitted;
    g_gpu_diag.gx2_retired    = gx2_retired;
    g_gpu_diag.mem1_fallbacks = mem1_fallbacks;
    g_gpu_diag.shader_misses  = shader_misses;
}

// ============================================================================
// Platform state & logger
// ============================================================================

#ifdef __WIIU__

#define LOG_RING_SIZE     131072u
#define LOG_RING_MASK     (LOG_RING_SIZE - 1u)
#define LOG_WRITER_STACK  32768u
#define LOG_DRAIN_CHUNK   4096u

static FSClient    g_fs_client;
static FSCmdBlock  g_fs_cmd;
// Dedicated pre-registered FSClient used ONLY inside CPU exception crash dumps
// so a crash while Core 0 holds g_fs_client can still write acnh_wiiu_crash.log cleanly.
static FSClient    g_crash_fs_client;
static FSCmdBlock  g_crash_fs_cmd;
static int         g_crash_fs_inited = 0;

static OSFastMutex g_log_mtx;
static OSThread    g_log_thread;
static uint8_t __attribute__((aligned(16))) g_log_stack[LOG_WRITER_STACK];
static char    __attribute__((aligned(64))) g_log_ring[LOG_RING_SIZE];
static char    __attribute__((aligned(64))) g_log_drain[LOG_DRAIN_CHUNK];
static char        g_log_path[256]   = "/vol/external01/acnh_wiiu.log";
static char        g_crash_path[256] = "/vol/external01/acnh_wiiu_crash.log";

static volatile uint32_t g_ring_head = 0;
static volatile uint32_t g_ring_tail = 0;
static volatile uint32_t g_ring_dropped = 0;
static volatile int      g_log_flush_req = 0;
static volatile int      g_log_stop = 0;
static volatile int      g_log_inited = 0;
static volatile int      g_in_exception = 0;
static int               g_sd_ready = 0;
static int               g_sd_tried = 0;

// Static buffers & recovery stack for Espresso exception handler (exception stack is only 4 KiB!)
typedef struct CrashInfo {
    const char *kind;
    uint32_t    core;
    char        th_name[64];
    uint32_t    srr0;
    uint32_t    lr;
    uint32_t    ctr;
    uint32_t    cr;
    uint32_t    xer;
    uint32_t    srr1;
    uint32_t    dar;
    uint32_t    dsisr;
    uint32_t    gpr[32];
    uint32_t    bt_sp[16];
    uint32_t    bt_lr[16];
    int         bt_depth;
} CrashInfo;

static CrashInfo g_crash_info;
static uint8_t __attribute__((aligned(16))) g_crash_recovery_stack[16384];
static char    __attribute__((aligned(64))) g_crash_buf[3584];
static char                                 g_crash_fatal_msg[384];
static char    __attribute__((aligned(64))) g_crash_ring_tail[4096];

// MEM1 eDRAM expanded heap wrapped over MEM1 base frame heap
static MEMHeapHandle g_mem1_exp = NULL;
static bool          g_mem1_owns_exp = false;
static bool          g_platform_inited = false;

// 64-bucket striped OSFastMutexes padded to 64-byte boundaries (2x 32B PPC750CL cache lines)
// so ZERO adjacent buckets share a cache line across cores.
typedef struct __attribute__((aligned(64))) AtomicMtxBucket {
    OSFastMutex m;
    uint8_t     pad[64u - sizeof(OSFastMutex)];
} AtomicMtxBucket;
_Static_assert(sizeof(AtomicMtxBucket) == 64u, "AtomicMtxBucket must be 64 bytes");
_Static_assert(sizeof(WiiuFastMutex) >= sizeof(OSFastMutex), "WiiuFastMutex too small for OSFastMutex");

static AtomicMtxBucket g_atomic_mtx[64];
static bool            g_atomic_mtx_inited = false;

static void init_atomic_mutexes(void) {
    if (g_atomic_mtx_inited) return;
    for (int i = 0; i < 64; i++) {
        OSFastMutex_Init(&g_atomic_mtx[i].m, "acnh_at");
    }
    g_atomic_mtx_inited = true;
}

void wiiu_atomic_lock(uint32_t bucket) {
    if (__builtin_expect(!g_atomic_mtx_inited, 0)) init_atomic_mutexes();
    OSFastMutex_Lock(&g_atomic_mtx[bucket & 63u].m);
}

void wiiu_atomic_unlock(uint32_t bucket) {
    OSFastMutex_Unlock(&g_atomic_mtx[bucket & 63u].m);
}

void rt_atomic_lock(uint32_t bucket)   { wiiu_atomic_lock(bucket); }
void rt_atomic_unlock(uint32_t bucket) { wiiu_atomic_unlock(bucket); }

// Persistent SD log file handle (owned exclusively by Core 0 AcnhLogWriter / g_fs_client)
// to eliminate per-4KiB FSOpenFile/FSCloseFile IOSU churn during boot & gameplay.
static FSFileHandle g_log_fh = 0;
static bool         g_log_fh_open = false;
static uint32_t     g_log_unflushed_bytes = 0;
static uint64_t     g_log_last_flush_ns = 0;

static void flush_persistent_sd_log(bool force) {
    if (!g_log_fh_open) return;
    if (!force && g_log_unflushed_bytes == 0u) return;
    uint64_t now = wiiu_time_ns();
    if (!force && g_log_unflushed_bytes < 32768u &&
        (now >= g_log_last_flush_ns) && (now - g_log_last_flush_ns) < 2000000000ull) {
        return;
    }
    FSFlushFile(&g_fs_client, &g_fs_cmd, g_log_fh, FS_ERROR_FLAG_ALL);
    g_log_unflushed_bytes = 0u;
    g_log_last_flush_ns = now;
}

static void close_persistent_sd_log(void) {
    if (!g_log_fh_open) return;
    if (g_log_unflushed_bytes > 0u) {
        FSFlushFile(&g_fs_client, &g_fs_cmd, g_log_fh, FS_ERROR_FLAG_ALL);
    }
    FSCloseFile(&g_fs_client, &g_fs_cmd, g_log_fh, FS_ERROR_FLAG_ALL);
    g_log_fh = 0;
    g_log_fh_open = false;
    g_log_unflushed_bytes = 0u;
}

static int try_create_sd_log(const char *path) {
    FSFileHandle fh = 0;
    if (FSOpenFile(&g_fs_client, &g_fs_cmd, path, "w", &fh, FS_ERROR_FLAG_ALL) == FS_STATUS_OK) {
        static const char hdr[] = "=== ACNH Wii U Runtime Log ===\n";
        uint32_t hlen = (uint32_t)(sizeof(hdr) - 1);
        memcpy(g_log_drain, hdr, hlen);
        DCFlushRange(g_log_drain, hlen);
        FSWriteFile(&g_fs_client, &g_fs_cmd, (uint8_t *)g_log_drain, 1, hlen, fh, 0, FS_ERROR_FLAG_ALL);
        FSCloseFile(&g_fs_client, &g_fs_cmd, fh, FS_ERROR_FLAG_ALL);
        return 1;
    }
    return 0;
}

static void set_crash_path_from_dir(const char *dir) {
    snprintf(g_crash_path, sizeof(g_crash_path), "%s/acnh_wiiu_crash.log", dir);
}

static void init_sd_sync(void) {
    if (g_sd_tried) return;
    g_sd_tried = 1;
    FSAddClient(&g_fs_client, FS_ERROR_FLAG_ALL);
    FSInitCmdBlock(&g_fs_cmd);

    if (try_create_sd_log("/vol/external01/acnh_wiiu.log")) {
        set_crash_path_from_dir("/vol/external01");
        g_sd_ready = 1;
        return;
    }
    // Explicit synchronous SD mount (for titles where /vol/external01 isn't pre-mounted)
    FSMountSource src;
    char mnt[128];
    memset(&src, 0, sizeof(src));
    memset(mnt, 0, sizeof(mnt));
    if (FSGetMountSource(&g_fs_client, &g_fs_cmd, FS_MOUNT_SOURCE_SD, &src, FS_ERROR_FLAG_ALL) == FS_STATUS_OK &&
        FSMount(&g_fs_client, &g_fs_cmd, &src, mnt, sizeof(mnt), FS_ERROR_FLAG_ALL) == FS_STATUS_OK) {
        size_t mlen = strlen(mnt);
        static const char suf[] = "/acnh_wiiu.log";
        if (mlen + sizeof(suf) < sizeof(g_log_path)) {
            memcpy(g_log_path, mnt, mlen);
            memcpy(g_log_path + mlen, suf, sizeof(suf));
            if (try_create_sd_log(g_log_path)) {
                set_crash_path_from_dir(mnt);
                g_sd_ready = 1;
                return;
            }
        }
    }
    // Fallback to common save dir
    static const char fb[] = "/vol/save/common/acnh_wiiu.log";
    memcpy(g_log_path, fb, sizeof(fb));
    set_crash_path_from_dir("/vol/save/common");
    if (try_create_sd_log(g_log_path)) g_sd_ready = 1;
}

static void append_direct_to_sd(const char *path, const char *data, uint32_t len,
                                FSClient *client, FSCmdBlock *cmd, const char *mode) {
    if (!data || !len || !path || !path[0]) return;
    DCFlushRange((void *)(uintptr_t)data, len);
    // Persistent handle fast-path for Core 0 AcnhLogWriter appending to g_log_path
    if (client == &g_fs_client && path == g_log_path && mode && mode[0] == 'a') {
        if (!g_log_fh_open) {
            if (FSOpenFile(client, cmd, path, "a", &g_log_fh, FS_ERROR_FLAG_ALL) == FS_STATUS_OK) {
                g_log_fh_open = true;
                g_log_unflushed_bytes = 0u;
                g_log_last_flush_ns = wiiu_time_ns();
            } else {
                return;
            }
        }
        FSStatus st = FSWriteFile(client, cmd, (uint8_t *)data, 1, len, g_log_fh, 0, FS_ERROR_FLAG_ALL);
        if (st < 0) {
            FSCloseFile(client, cmd, g_log_fh, FS_ERROR_FLAG_ALL);
            g_log_fh = 0;
            g_log_fh_open = false;
            g_log_unflushed_bytes = 0u;
            return;
        }
        g_log_unflushed_bytes += len;
        flush_persistent_sd_log(false);
        return;
    }
    // Direct one-shot path for crash handler (g_crash_fs_client) or alternate files
    FSFileHandle fh = 0;
    if (FSOpenFile(client, cmd, path, mode, &fh, FS_ERROR_FLAG_ALL) == FS_STATUS_OK) {
        FSWriteFile(client, cmd, (uint8_t *)data, 1, len, fh, 0, FS_ERROR_FLAG_ALL);
        FSCloseFile(client, cmd, fh, FS_ERROR_FLAG_ALL);
    }
}

static void drain_ring_to_sd(bool force_flush) {
    if (!g_sd_tried) init_sd_sync();
    if (!g_sd_ready) {
        OSFastMutex_Lock(&g_log_mtx);
        g_ring_tail = g_ring_head;
        OSFastMutex_Unlock(&g_log_mtx);
        return;
    }
    for (;;) {
        OSFastMutex_Lock(&g_log_mtx);
        uint32_t h = g_ring_head;
        uint32_t t = g_ring_tail;
        uint32_t avail = h - t;
        if (avail > LOG_DRAIN_CHUNK) avail = LOG_DRAIN_CHUNK;
        for (uint32_t i = 0; i < avail; i++) {
            g_log_drain[i] = g_log_ring[(t + i) & LOG_RING_MASK];
        }
        g_ring_tail = t + avail;
        OSFastMutex_Unlock(&g_log_mtx);
        if (avail == 0) break;

        append_direct_to_sd(g_log_path, g_log_drain, avail, &g_fs_client, &g_fs_cmd, "a");
        if (avail < LOG_DRAIN_CHUNK) break;
    }
    if (force_flush) {
        flush_persistent_sd_log(true);
    }
}

static int log_writer_main(int argc, const char **argv) {
    (void)argc;
    (void)argv;
    if (!g_sd_tried) init_sd_sync();
    if (g_sd_ready) {
        char info[256];
        uint32_t m1_addr = 0, m1_sz = 0, m2_addr = 0, m2_sz = 0;
        OSGetMemBound(OS_MEM1, &m1_addr, &m1_sz);
        OSGetMemBound(OS_MEM2, &m2_addr, &m2_sz);
        int n = snprintf(info, sizeof(info),
                         "[+0.00s C0] [platform] SD log ready: %s (crash=%s) | MEM1=0x%08x(%uM) MEM2=0x%08x(%uM)\n",
                         g_log_path, g_crash_path,
                         m1_addr, m1_sz >> 20, m2_addr, m2_sz >> 20);
        if (n > 0) {
            uint32_t ulen = (uint32_t)n < sizeof(g_log_drain) ? (uint32_t)n : (uint32_t)sizeof(g_log_drain) - 1u;
            memcpy(g_log_drain, info, ulen);
            append_direct_to_sd(g_log_path, g_log_drain, ulen, &g_fs_client, &g_fs_cmd, "a");
        }
        OSReport("%s", info);
    } else {
        OSReport("[platform] WARNING: SD log unavailable (failed /vol/external01 & /vol/save/common)\n");
    }

    uint64_t last_frame_seen   = 0;
    uint32_t last_head_seen    = g_ring_head;
    uint64_t last_activity_ns  = wiiu_time_ns();
    uint64_t last_watchdog_ns  = last_activity_ns;

    while (!g_log_stop) {
        int slept_ms = 0;
        while (slept_ms < 1000 && !g_log_flush_req && !g_log_stop) {
            OSSleepTicks(OSMillisecondsToTicks(200));
            slept_ms += 200;
        }
        int want_flush = g_log_flush_req;
        g_log_flush_req = 0;
        if (g_ring_head != g_ring_tail) {
            drain_ring_to_sd(want_flush != 0);
        } else if (want_flush) {
            flush_persistent_sd_log(true);
        }

        // Core-0 Stall / GPU Hang Watchdog: detects freezes even if Core 1 is deadlocked!
        // Also refresh cached MEM1/MEM2 snapshot every second so crash handler stays lock-free.
        g_gpu_diag.last_mem2_free_mb = (uint32_t)(wiiu_mem2_free_bytes() >> 20);
        g_gpu_diag.last_mem1_free_kb = (uint32_t)(wiiu_mem1_free_bytes() >> 10);
        uint64_t now = wiiu_time_ns();
        uint64_t cur_frame = g_gpu_diag.frame_count;
        uint32_t cur_head  = g_ring_head;
        if (cur_frame != last_frame_seen || cur_head != last_head_seen) {
            last_frame_seen  = cur_frame;
            last_head_seen   = cur_head;
            last_activity_ns = now;
        } else if (g_sd_ready && now > last_activity_ns && now > last_watchdog_ns) {
            uint64_t stall_s = (now - last_activity_ns) / 1000000000ull;
            uint64_t since_wd_s = (now - last_watchdog_ns) / 1000000000ull;
            uint64_t threshold_s = (cur_frame > 0) ? 8ull : 12ull;
            if (stall_s >= threshold_s && since_wd_s >= 10ull) {
                last_watchdog_ns = now;
                uint64_t up_ms = (g_boot_time_ns && now > g_boot_time_ns)
                               ? ((now - g_boot_time_ns) / 1000000ull) : 0ull;
                int64_t gx2_lag = (int64_t)g_gpu_diag.gx2_submitted - (int64_t)g_gpu_diag.gx2_retired;
                int wn = snprintf(g_log_drain, sizeof(g_log_drain),
                                  "[+%llu.%02llus C0] [watchdog] STALL %llus | frame=%llu draws=%u pass=%u "
                                  "last_sh=%016llx/%016llx gx2_ts(sub=%llu ret=%llu lag=%lld drn=%u fl=%u) "
                                  "rom(r=%u lz4m=%u) MEM2_free=%zuM MEM1_free=%zuK fb=%u sh_miss=%u log_drop=%u\n",
                                  (unsigned long long)(up_ms / 1000ull),
                                  (unsigned long long)((up_ms % 1000ull) / 10ull),
                                  (unsigned long long)stall_s,
                                  (unsigned long long)cur_frame,
                                  (unsigned)g_gpu_diag.frame_draws,
                                  (unsigned)g_gpu_diag.in_render_pass,
                                  (unsigned long long)g_gpu_diag.last_vs_hash,
                                  (unsigned long long)g_gpu_diag.last_fs_hash,
                                  (unsigned long long)g_gpu_diag.gx2_submitted,
                                  (unsigned long long)g_gpu_diag.gx2_retired,
                                  (long long)gx2_lag,
                                  (unsigned)g_gpu_diag.gx2_drains,
                                  (unsigned)g_gpu_diag.gx2_flushes,
                                  (unsigned)g_gpu_diag.rom_reads,
                                  (unsigned)g_gpu_diag.lz4_misses,
                                  wiiu_mem2_free_bytes() >> 20,
                                  wiiu_mem1_free_bytes() >> 10,
                                  (unsigned)g_gpu_diag.mem1_fallbacks,
                                  (unsigned)g_gpu_diag.shader_misses,
                                  (unsigned)g_ring_dropped);
                if (wn > 0) {
                    uint32_t uwn = (uint32_t)wn < sizeof(g_log_drain) ? (uint32_t)wn : (uint32_t)sizeof(g_log_drain) - 1u;
                    OSReport("%s", g_log_drain);
                    append_direct_to_sd(g_log_path, g_log_drain, uwn, &g_fs_client, &g_fs_cmd, "a");
                    flush_persistent_sd_log(true);
                }
                if (g_stall_cb) {
                    g_stall_cb();
                }
            }
        }
    }
    if (g_ring_head != g_ring_tail) {
        drain_ring_to_sd(true);
    }
    close_persistent_sd_log();
    if (g_sd_tried) {
        FSDelClient(&g_fs_client, FS_ERROR_FLAG_ALL);
        g_sd_tried = 0;
        g_sd_ready = 0;
    }
    return 0;
}

// ============================================================================
// Espresso CPU Exception Crash Dumper (DSI / ISI / ALIGNMENT / PROGRAM)
// Callback runs on tiny 4-16 KiB exception stack -> ZERO snprintf/FS/OSFatal!
// Captures registers + bounded backtrace into static g_crash_info, then redirects
// execution context onto a 16 KiB static recovery stack in normal thread context.
// ============================================================================
static int crash_append_fmt(int off, int cap, const char *fmt, ...) {
    if (off >= cap - 1) return cap - 1;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(g_crash_buf + off, (size_t)(cap - off), fmt, ap);
    va_end(ap);
    if (n <= 0) return off;
    off += n;
    if (off >= cap) off = cap - 1;
    return off;
}

static void __attribute__((noreturn, noinline)) crash_recovery_landing(void) {
    uint64_t now = wiiu_time_ns();
    uint64_t up_ms = (g_boot_time_ns && now > g_boot_time_ns)
                   ? ((now - g_boot_time_ns) / 1000000ull) : 0ull;

    const char *kind    = g_crash_info.kind ? g_crash_info.kind : "UNKNOWN";
    const char *th_name = g_crash_info.th_name[0] ? g_crash_info.th_name : "?";

    int off = 0;
    int cap = (int)sizeof(g_crash_buf);
    off = crash_append_fmt(off, cap,
                           "\n================ ACNH WII U CPU EXCEPTION ================\n"
                           "Type: %s | Core: %u | Thread: %s | Uptime: %llu.%02llus\n"
                           "SRR0(PC)=0x%08x  LR=0x%08x  CTR=0x%08x  CR=0x%08x  XER=0x%08x\n"
                           "SRR1=0x%08x      DAR=0x%08x DSISR=0x%08x\n"
                           "ACNH State: frame=%llu draws=%u pass=%u last_sh=%016llx/%016llx\n"
                           "GX2 TS: sub=%llu ret=%llu | MEM2_free=%uM MEM1_free=%uK fb=%u sh_miss=%u\n"
                           "GPRs:\n",
                           kind, (unsigned)g_crash_info.core, th_name,
                           (unsigned long long)(up_ms / 1000ull), (unsigned long long)((up_ms % 1000ull) / 10ull),
                           g_crash_info.srr0, g_crash_info.lr, g_crash_info.ctr,
                           g_crash_info.cr, g_crash_info.xer,
                           g_crash_info.srr1, g_crash_info.dar, g_crash_info.dsisr,
                           (unsigned long long)g_gpu_diag.frame_count,
                           (unsigned)g_gpu_diag.frame_draws,
                           (unsigned)g_gpu_diag.in_render_pass,
                           (unsigned long long)g_gpu_diag.last_vs_hash,
                           (unsigned long long)g_gpu_diag.last_fs_hash,
                           (unsigned long long)g_gpu_diag.gx2_submitted,
                           (unsigned long long)g_gpu_diag.gx2_retired,
                           (unsigned)g_gpu_diag.last_mem2_free_mb,
                           (unsigned)g_gpu_diag.last_mem1_free_kb,
                           (unsigned)g_gpu_diag.mem1_fallbacks,
                           (unsigned)g_gpu_diag.shader_misses);

    for (int i = 0; i < 32 && off < cap - 64; i += 4) {
        off = crash_append_fmt(off, cap,
                               "  r%-2d=%08x  r%-2d=%08x  r%-2d=%08x  r%-2d=%08x\n",
                               i, g_crash_info.gpr[i], i + 1, g_crash_info.gpr[i + 1],
                               i + 2, g_crash_info.gpr[i + 2], i + 3, g_crash_info.gpr[i + 3]);
    }
    off = crash_append_fmt(off, cap, "PPC Backtrace:\n");
    for (int d = 0; d < g_crash_info.bt_depth && off < cap - 48; d++) {
        off = crash_append_fmt(off, cap,
                               "  #%02d sp=0x%08x lr=0x%08x\n",
                               d, g_crash_info.bt_sp[d], g_crash_info.bt_lr[d]);
    }
    {
        extern void *kernel_current_cpu(void);
        typedef struct { uint64_t x[32]; uint64_t sp; uint64_t pc; } CrashCpuView;
        const CrashCpuView *cc = (const CrashCpuView *)kernel_current_cpu();
        if (cc) {
            off = crash_append_fmt(off, cap,
                                   "Guest AArch64: pc=0x%08llx lr=0x%08llx sp=0x%08llx\n"
                                   "  x0=0x%08llx x1=0x%08llx x2=0x%08llx x3=0x%08llx\n",
                                   (unsigned long long)cc->pc, (unsigned long long)cc->x[30],
                                   (unsigned long long)cc->sp, (unsigned long long)cc->x[0],
                                   (unsigned long long)cc->x[1], (unsigned long long)cc->x[2],
                                   (unsigned long long)cc->x[3]);
        }
    }
    off = crash_append_fmt(off, cap,
                           "==========================================================\n");
    g_crash_buf[off] = '\0';

    OSReport("%s", g_crash_buf);

    // Synchronously flush ring buffer tail + crash dump using dedicated pre-registered FSClient
    if (g_crash_fs_inited && g_sd_ready) {
        // Lock-free snapshot of unwritten ring bytes so we never deadlock on g_log_mtx
        uint32_t h = g_ring_head;
        uint32_t t = g_ring_tail;
        uint32_t avail = h - t;
        if (avail > sizeof(g_crash_ring_tail)) {
            t = h - (uint32_t)sizeof(g_crash_ring_tail);
            avail = (uint32_t)sizeof(g_crash_ring_tail);
        }
        for (uint32_t i = 0; i < avail; i++) {
            g_crash_ring_tail[i] = g_log_ring[(t + i) & LOG_RING_MASK];
        }
        DCFlushRange(g_crash_ring_tail, sizeof(g_crash_ring_tail));
        DCFlushRange(g_crash_buf, sizeof(g_crash_buf));
        if (avail > 0) {
            append_direct_to_sd(g_log_path, g_crash_ring_tail, avail,
                                &g_crash_fs_client, &g_crash_fs_cmd, "a");
        }
        append_direct_to_sd(g_log_path, g_crash_buf, (uint32_t)off,
                            &g_crash_fs_client, &g_crash_fs_cmd, "a");
        append_direct_to_sd(g_crash_path, g_crash_buf, (uint32_t)off,
                            &g_crash_fs_client, &g_crash_fs_cmd, "w");
    }

    snprintf(g_crash_fatal_msg, sizeof(g_crash_fatal_msg),
             "ACNH Wii U CPU Exception: %s (Core %u, Thread %s)\n"
             "PC(SRR0)=0x%08X  LR=0x%08X  DAR=0x%08X\n"
             "Frame=%llu  MEM2_free=%uM  MEM1_free=%uK\n"
             "Full dump saved to SD:/acnh_wiiu_crash.log & acnh_wiiu.log",
             kind, (unsigned)g_crash_info.core, th_name,
             g_crash_info.srr0, g_crash_info.lr, g_crash_info.dar,
             (unsigned long long)g_gpu_diag.frame_count,
             (unsigned)g_gpu_diag.last_mem2_free_mb, (unsigned)g_gpu_diag.last_mem1_free_kb);

    OSSleepTicks(OSMillisecondsToTicks(200));
    OSFatal(g_crash_fatal_msg);
    for (;;) {
        OSSleepTicks(OSMillisecondsToTicks(1000));
    }
}

static inline int ppc_xchg32_acqrel(volatile int *ptr, int new_val) {
    int old;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %2\n\t"
        "   stwcx. %3, 0, %2\n\t"
        "   bne-   1b\n\t"
        "   isync"
        : "=&r"(old), "+m"(*ptr)
        : "r"(ptr), "r"(new_val)
        : "cc", "memory"
    );
    return old;
}

static BOOL handle_cpu_exception(const char *kind, OSContext *ctx) {
    if (!ctx) {
        return FALSE;
    }
    if (ppc_xchg32_acqrel(&g_in_exception, 1) != 0) {
        return FALSE;
    }

    g_crash_info.kind  = kind ? kind : "UNKNOWN";
    g_crash_info.core  = OSGetCoreId();
    g_crash_info.srr0  = ctx->srr0;
    g_crash_info.lr    = ctx->lr;
    g_crash_info.ctr   = ctx->ctr;
    g_crash_info.cr    = ctx->cr;
    g_crash_info.xer   = ctx->xer;
    g_crash_info.srr1  = ctx->srr1;
    g_crash_info.dar   = ctx->dar;
    g_crash_info.dsisr = ctx->dsisr;

    OSThread *cur_th = OSGetCurrentThread();
    const char *tn = (cur_th && OSGetThreadName(cur_th)) ? OSGetThreadName(cur_th) : "?";
    size_t ti = 0;
    for (; ti + 1u < sizeof(g_crash_info.th_name) && tn[ti] != '\0'; ti++) {
        g_crash_info.th_name[ti] = tn[ti];
    }
    g_crash_info.th_name[ti] = '\0';

    for (int i = 0; i < 32; i++) {
        g_crash_info.gpr[i] = ctx->gpr[i];
    }

    // Bounded PowerPC EABI stack backtrace walking r1 -> [sp]=prev_sp, [sp+4]=saved_lr
    g_crash_info.bt_depth = 0;
    uint32_t sp = ctx->gpr[1];
    for (int d = 0; d < 16; d++) {
        if (sp < 0x0e000000u || sp >= 0x4FFFFFF0u || (sp & 3u) != 0u) break;
        uint32_t next_sp  = *(const volatile uint32_t *)(uintptr_t)sp;
        uint32_t saved_lr = *(const volatile uint32_t *)(uintptr_t)(sp + 4u);
        g_crash_info.bt_sp[d] = sp;
        g_crash_info.bt_lr[d] = saved_lr;
        g_crash_info.bt_depth = d + 1;
        if (next_sp <= sp || next_sp - sp > 0x00100000u) break;
        sp = next_sp;
    }

    // Redirect faulting thread onto 16 KiB static recovery stack in normal thread context
    uint8_t *rec_sp = g_crash_recovery_stack + sizeof(g_crash_recovery_stack) - 64u;
    *(uint32_t *)(void *)rec_sp = 0u;
    ctx->gpr[1] = (uint32_t)(uintptr_t)rec_sp;
    ctx->srr0   = (uint32_t)(uintptr_t)crash_recovery_landing;
    return TRUE;
}

static BOOL exc_cb_dsi(OSContext *ctx)   { return handle_cpu_exception("DSI (Data Storage / Segfault)", ctx); }
static BOOL exc_cb_isi(OSContext *ctx)   { return handle_cpu_exception("ISI (Instruction Storage)", ctx); }
static BOOL exc_cb_align(OSContext *ctx) { return handle_cpu_exception("ALIGNMENT", ctx); }
static BOOL exc_cb_prog(OSContext *ctx)  { return handle_cpu_exception("PROGRAM (Illegal Insn / Trap)", ctx); }

static void init_crash_handlers(void) {
    if (!g_crash_fs_inited) {
        FSAddClient(&g_crash_fs_client, FS_ERROR_FLAG_ALL);
        FSInitCmdBlock(&g_crash_fs_cmd);
        g_crash_fs_inited = 1;
    }
    OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_DSI,       exc_cb_dsi);
    OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_ISI,       exc_cb_isi);
    OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_ALIGNMENT, exc_cb_align);
    OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_PROGRAM,   exc_cb_prog);
}

static void init_logger_thread(void) {
    if (g_log_inited) return;
    g_log_inited = 1;
    g_log_stop = 0;
    OSFastMutex_Init(&g_log_mtx, "acnh_log");
    // Pin low-priority writer to Core 0 (priority 29): below background workers (20..26) & ACNHSaveC2 (27).
    if (OSCreateThread(&g_log_thread, log_writer_main, 0, NULL,
                       g_log_stack + LOG_WRITER_STACK, LOG_WRITER_STACK,
                       29, OS_THREAD_ATTRIB_AFFINITY_CPU0)) {
        OSSetThreadName(&g_log_thread, "AcnhLogWriter");
        OSResumeThread(&g_log_thread);
    }
}

static void init_mem1_heap(void) {
    MEMHeapHandle base = MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM1);
    if (!base) return;
    if (base->tag == MEM_EXPANDED_HEAP_TAG) {
        g_mem1_exp = base;
        g_mem1_owns_exp = false;
        return;
    }
    if (base->tag == MEM_FRAME_HEAP_TAG) {
        uint32_t avail = MEMGetAllocatableSizeForFrmHeapEx(base, 0x1000);
        if (avail > 0x10000u) {
            void *block = MEMAllocFromFrmHeapEx(base, avail, 0x1000);
            if (block) {
                g_mem1_exp = MEMCreateExpHeapEx(block, avail, MEM_HEAP_FLAG_USE_LOCK);
                g_mem1_owns_exp = (g_mem1_exp != NULL);
            }
        }
    }
}

// Forward declarations for Core-0 AcnhCondTimer (replaces OSAlarm callbacks) & TB calibration
static void init_cond_timer_thread(void);
static void shutdown_cond_timer_thread(void);
static void init_tb_calibration(void);
static volatile uint32_t g_tb_calibrated;

bool wiiu_platform_init(void) {
    if (g_platform_inited) return true;
    init_tb_calibration();
    g_boot_time_ns = wiiu_time_ns();
    init_atomic_mutexes();
    WHBProcInit();
    // Pump ProcUI once immediately to acquire foreground cleanly before MEM1/GX2 init
    if (!WHBProcIsRunning()) {
        WHBProcShutdown();
        return false;
    }
    // Disable HOME menu overlay so pressing HOME cannot wipe MEM1/FG mid-frame
    OSEnableHomeButtonMenu(FALSE);
    FSInit();
    init_mem1_heap();
    // Synchronously mount SD card before spawning AcnhLogWriter or returning to main()
    init_sd_sync();
    init_crash_handlers();
    init_cond_timer_thread();
    init_logger_thread();
    g_platform_inited = true;
    wiiu_log("[platform] Wii U Cafe OS initialized (core=%d, timer=%u Hz, tb_fast=%u, sd=%d, crash_handlers=DSI/ISI/ALIGN/PROG)\n",
             (int)OSGetCoreId(), (unsigned)OSTimerClockSpeed, (unsigned)g_tb_calibrated, g_sd_ready);
    return true;
}

void wiiu_platform_shutdown(void) {
    if (!g_platform_inited) return;
    wiiu_log("[platform] shutting down...\n");
    wiiu_log_flush_sync();
    shutdown_cond_timer_thread();
    if (g_log_inited) {
        g_log_stop = 1;
        g_log_flush_req = 1;
        OSJoinThread(&g_log_thread, NULL);
        g_log_inited = 0;
    }
    if (g_sd_tried) {
        FSDelClient(&g_fs_client, FS_ERROR_FLAG_ALL);
        g_sd_tried = 0;
        g_sd_ready = 0;
    }
    if (g_crash_fs_inited) {
        FSDelClient(&g_crash_fs_client, FS_ERROR_FLAG_ALL);
        g_crash_fs_inited = 0;
    }
    if (g_mem1_owns_exp && g_mem1_exp) {
        MEMDestroyExpHeap(g_mem1_exp);
        MEMHeapHandle base = MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM1);
        if (base && base->tag == MEM_FRAME_HEAP_TAG) {
            MEMFreeToFrmHeap(base, MEM_FRM_HEAP_FREE_ALL);
        }
        g_mem1_exp = NULL;
        g_mem1_owns_exp = false;
    }
    FSShutdown();
    WHBProcShutdown();
    g_platform_inited = false;
}

bool wiiu_platform_proc_running(void) {
    return WHBProcIsRunning() != FALSE;
}

void wiiu_log(const char *fmt, ...) {
    if (!fmt) return;
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    int mn = vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    if (mn <= 0) return;

    // Prepend uptime + Espresso Core ID for real-hardware profiling (skip pure "\n" continuations)
    char buf[560];
    size_t len = 0;
    if (!(mn == 1 && msg[0] == '\n') && g_boot_time_ns != 0) {
        uint64_t now = wiiu_time_ns();
        uint64_t up_ms = (now > g_boot_time_ns) ? ((now - g_boot_time_ns) / 1000000ull) : 0ull;
        int pn = snprintf(buf, sizeof(buf), "[+%llu.%02llus C%d] %s",
                          (unsigned long long)(up_ms / 1000ull),
                          (unsigned long long)((up_ms % 1000ull) / 10ull),
                          (int)OSGetCoreId(), msg);
        len = (pn > 0 && (size_t)pn < sizeof(buf)) ? (size_t)pn : sizeof(buf) - 1u;
    } else {
        len = (size_t)mn < sizeof(msg) ? (size_t)mn : sizeof(msg) - 1u;
        memcpy(buf, msg, len);
        buf[len] = '\0';
    }

    OSReport("%s", buf);

    if (!g_log_inited) return;
    // Non-blocking TryLock: Core 1 main thread NEVER stalls on SD I/O!
    if (!OSFastMutex_TryLock(&g_log_mtx)) {
        g_ring_dropped++;
        return;
    }
    uint32_t used = g_ring_head - g_ring_tail;
    if (LOG_RING_SIZE - used >= (uint32_t)len) {
        uint32_t h = g_ring_head;
        for (size_t i = 0; i < len; i++) {
            g_log_ring[(h + i) & LOG_RING_MASK] = buf[i];
        }
        g_ring_head = h + (uint32_t)len;
    } else {
        g_ring_dropped++;
    }
    OSFastMutex_Unlock(&g_log_mtx);
}

void wiiu_log_flush(void) {
    g_log_flush_req = 1;
}

void wiiu_log_flush_sync(void) {
    g_log_flush_req = 1;
    // Wait up to 800ms for Core 0 AcnhLogWriter to drain the entire ring buffer to SD
    for (int i = 0; i < 32; i++) {
        if (g_ring_head == g_ring_tail) break;
        OSSleepTicks(OSMillisecondsToTicks(25));
    }
}

void wiiu_log_get_stats(uint32_t *out_dropped, const char **out_path) {
    if (out_dropped) *out_dropped = g_ring_dropped;
    if (out_path)    *out_path    = g_log_path;
}

// Exact Wii U Espresso bus/4 timer frequency: 248,625,000 / 4 = 62,156,250 Hz.
//   10^9 / 62,156,250       = 16 + 176/1989 -> M_ns  = ceil((176 << 64) / 1989)  = 0x16a71016a71016a8ull
//   19,200,000 / 62,156,250 = 1024/3315     -> M_sw  = ceil((1024 << 64) / 3315) = 0x4f14004f14004f15ull
//   62,156,250 / 10^9       = 1989/32000    -> M_tks = ceil((1989 << 64) / 32000)= 0x0fe978d4fdf3b646ull
// Zero 64-bit divisions (__udivdi3/__umoddi3), overflow-free to >100 years, < 1 ns error.
#define WIIU_ESPRESSO_TIMER_FREQ 62156250u
#define WIIU_TICKS_TO_NS_FRAC    0x16a71016a71016a8ull
#define WIIU_TICKS_TO_SW_MUL     0x4f14004f14004f15ull
#define WIIU_NS_TO_TICKS_MUL     0x0fe978d4fdf3b646ull

static inline uint64_t wiiu_umulh64(uint64_t a, uint64_t b) {
    uint64_t a0 = (uint32_t)a, a1 = a >> 32;
    uint64_t b0 = (uint32_t)b, b1 = b >> 32;
    uint64_t p00 = a0 * b0;
    uint64_t p01 = a0 * b1;
    uint64_t p10 = a1 * b0;
    uint64_t p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    return p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
}

static uint32_t g_timer_freq_cache = 0u;
static int64_t  g_tb_to_systime_delta = 0;
static volatile uint32_t g_tb_calibrated = 0u;

static inline uint32_t wiiu_get_timer_freq(void) {
    uint32_t f = g_timer_freq_cache;
    if (__builtin_expect(f == 0u, 0)) {
        f = (uint32_t)OSTimerClockSpeed;
        if (f == 0u) f = WIIU_ESPRESSO_TIMER_FREQ;
        g_timer_freq_cache = f;
    }
    return f;
}

static inline uint64_t ppc_read_tb(void) {
    uint32_t hi, lo, hi2;
    do {
        __asm__ volatile("mftbu %0" : "=r"(hi));
        __asm__ volatile("mftb  %0" : "=r"(lo));
        __asm__ volatile("mftbu %0" : "=r"(hi2));
    } while (__builtin_expect(hi != hi2, 0));
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

static void init_tb_calibration(void) {
    if (g_tb_calibrated) return;
    (void)wiiu_get_timer_freq();
    uint64_t tb0  = ppc_read_tb();
    int64_t  sys0 = (int64_t)OSGetSystemTime();
    uint64_t tb1  = ppc_read_tb();
    for (int i = 0; i < 1024 && tb1 == tb0; i++) {
        tb1 = ppc_read_tb();
    }
    if (tb0 != 0ull && tb1 > tb0) {
        int64_t  sys1 = (int64_t)OSGetSystemTime();
        uint64_t tb2  = ppc_read_tb();
        if (tb2 >= tb1) {
            uint64_t tb_mid = tb1 + ((tb2 - tb1) >> 1);
            int64_t  delta  = sys1 - (int64_t)tb_mid;
            int64_t  drift  = sys0 - ((int64_t)tb0 + delta);
            if (drift < 0) drift = -drift;
            // Require lockstep agreement (< 10 ms) and positive adjusted tick count
            if (drift < 621562ll && (int64_t)tb2 + delta > 0) {
                g_tb_to_systime_delta = delta;
                __asm__ __volatile__("lwsync" ::: "memory");
                g_tb_calibrated = 1u;
            }
        }
    }
}

int64_t wiiu_get_tb_to_systime_delta(void) {
    return g_tb_calibrated ? g_tb_to_systime_delta : 0;
}

static inline uint64_t wiiu_read_systime_ticks(void) {
    if (__builtin_expect(g_tb_calibrated != 0u, 1)) {
        int64_t t = (int64_t)ppc_read_tb() + g_tb_to_systime_delta;
        if (__builtin_expect(t >= 0, 1)) return (uint64_t)t;
        g_tb_calibrated = 0u;
    }
    return (uint64_t)OSGetSystemTime();
}

static inline uint64_t wiiu_ns_to_ticks(uint64_t ns, uint32_t freq) {
    if (__builtin_expect(freq == WIIU_ESPRESSO_TIMER_FREQ, 1)) {
        return wiiu_umulh64(ns, WIIU_NS_TO_TICKS_MUL);
    }
    uint64_t f64 = (uint64_t)freq;
    return (ns / 1000000000ull) * f64 + ((ns % 1000000000ull) * f64) / 1000000000ull;
}

__attribute__((noinline))
static uint64_t wiiu_time_ns_slow(void) {
    uint64_t ticks = wiiu_read_systime_ticks();
    uint32_t freq  = wiiu_get_timer_freq();
    if (freq == WIIU_ESPRESSO_TIMER_FREQ) {
        return (ticks << 4) + wiiu_umulh64(ticks, WIIU_TICKS_TO_NS_FRAC);
    }
    uint64_t f64 = (uint64_t)freq;
    uint64_t sec = ticks / f64;
    uint64_t rem = ticks % f64;
    return sec * 1000000000ull + (rem * 1000000000ull) / f64;
}

uint64_t wiiu_time_ns(void) {
    if (__builtin_expect(g_tb_calibrated != 0u && g_timer_freq_cache == WIIU_ESPRESSO_TIMER_FREQ, 1)) {
        int64_t st = (int64_t)ppc_read_tb() + g_tb_to_systime_delta;
        if (__builtin_expect(st >= 0, 1)) {
            uint64_t ticks = (uint64_t)st;
            return (ticks << 4) + wiiu_umulh64(ticks, WIIU_TICKS_TO_NS_FRAC);
        }
        // Cemu TBR can jump backwards on RPL load -> disable mftb fast-path and self-heal to OSGetSystemTime()
        g_tb_calibrated = 0u;
    }
    return wiiu_time_ns_slow();
}

__attribute__((noinline))
static uint64_t wiiu_switch_ticks_slow(void) {
    uint64_t ticks = wiiu_read_systime_ticks();
    uint32_t freq  = wiiu_get_timer_freq();
    if (freq == WIIU_ESPRESSO_TIMER_FREQ) {
        return wiiu_umulh64(ticks, WIIU_TICKS_TO_SW_MUL);
    }
    uint64_t f64 = (uint64_t)freq;
    uint64_t sec = ticks / f64;
    uint64_t rem = ticks % f64;
    return sec * 19200000ull + (rem * 19200000ull) / f64;
}

uint64_t wiiu_switch_ticks(void) {
    if (__builtin_expect(g_tb_calibrated != 0u && g_timer_freq_cache == WIIU_ESPRESSO_TIMER_FREQ, 1)) {
        int64_t st = (int64_t)ppc_read_tb() + g_tb_to_systime_delta;
        if (__builtin_expect(st >= 0, 1)) {
            return wiiu_umulh64((uint64_t)st, WIIU_TICKS_TO_SW_MUL);
        }
        g_tb_calibrated = 0u;
    }
    return wiiu_switch_ticks_slow();
}

void wiiu_sleep_ns(uint64_t ns) {
    if (ns == 0) {
        OSYieldThread();
        return;
    }
    uint64_t ticks = wiiu_ns_to_ticks(ns, wiiu_get_timer_freq());
    if (ticks == 0) ticks = 1;
    OSSleepTicks((OSTime)ticks);
}

// 500 ms TTL cache for wiiu_mem2_free_bytes() (32-bit tear-free on PPC32; bypassed during
// early boot before first frame and invalidated on large >=16 MiB MEM2 allocations).
static volatile uint32_t g_mem2_free_cache_val   = 0u;
static volatile uint32_t g_mem2_free_cache_t20   = 0u;
static volatile uint32_t g_mem2_free_cache_valid = 0u;

void *wiiu_mem2_alloc(size_t size, size_t align) {
    if (size == 0) size = 4;
    if (align < 4) align = 4;
    if (__builtin_expect(size >= (16u << 20), 0)) {
        g_mem2_free_cache_valid = 0u;
    }
    return MEMAllocFromDefaultHeapEx((uint32_t)size, (int32_t)align);
}

void wiiu_mem2_free(void *ptr) {
    if (ptr) MEMFreeToDefaultHeap(ptr);
}

typedef struct SbrkSpanCtx {
    uintptr_t cur_brk;
    uintptr_t span_end;
} SbrkSpanCtx;

static void find_sbrk_span_cb(void *block, MEMHeapHandle heap, void *context) {
    (void)heap;
    SbrkSpanCtx *ctx = (SbrkSpanCtx *)context;
    if (!ctx || !block) return;
    uint32_t sz = MEMGetSizeForMBlockExpHeap(block);
    uintptr_t s = (uintptr_t)block;
    uintptr_t e = s + (uintptr_t)sz;
    if (ctx->cur_brk >= s && ctx->cur_brk <= e) {
        ctx->span_end = e;
    }
}

static size_t wiiu_mem2_free_bytes_uncached(void) {
    // Under WUT 1.9.1, __preinit_user/__init_wut_sbrk_heap reserves 100% of
    // MEM_BASE_HEAP_MEM2 in one contiguous sbrk block and redirects
    // MEMAllocFromDefaultHeapEx/MEMFreeToDefaultHeap to newlib memalign/free.
    // Free MEM2 = uncommitted sbrk tail + newlib mallinfo().fordblks + ExpHeap free.
    size_t exp_free = 0;
    MEMHeapHandle mem2 = MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM2);
    if (mem2) {
        if (mem2->tag == MEM_EXPANDED_HEAP_TAG) {
            uint32_t total = MEMGetTotalFreeSizeForExpHeap(mem2);
            if (total == 0) total = MEMGetAllocatableSizeForExpHeapEx(mem2, 4);
            exp_free = (size_t)total;
        } else if (mem2->tag == MEM_FRAME_HEAP_TAG) {
            exp_free = (size_t)MEMGetAllocatableSizeForFrmHeapEx(mem2, 4);
        }
    }

    uintptr_t cur_brk = (uintptr_t)sbrk(0);
    size_t sbrk_uncommitted = 0;
    if (cur_brk != 0 && cur_brk != (uintptr_t)-1) {
        uintptr_t span_end = 0;
        if (mem2 && mem2->tag == MEM_EXPANDED_HEAP_TAG) {
            SbrkSpanCtx ctx = { cur_brk, 0 };
            MEMVisitAllocatedForExpHeap(mem2, find_sbrk_span_cb, &ctx);
            span_end = ctx.span_end;
            if (span_end == 0 && mem2->dataEnd &&
                cur_brk >= (uintptr_t)mem2->dataStart && cur_brk <= (uintptr_t)mem2->dataEnd) {
                span_end = (uintptr_t)mem2->dataEnd;
            }
        }
        if (span_end == 0) {
            uint32_t mem2_addr = 0, mem2_size = 0;
            if (OSGetMemBound(OS_MEM2, &mem2_addr, &mem2_size) == 0 && mem2_size != 0) {
                uintptr_t b_start = (uintptr_t)mem2_addr;
                uintptr_t b_end   = b_start + (uintptr_t)mem2_size;
                if (cur_brk >= b_start && cur_brk <= b_end) {
                    span_end = b_end;
                }
            }
        }
        if (span_end > cur_brk) {
            sbrk_uncommitted = (size_t)(span_end - cur_brk);
        }
    }

    struct mallinfo mi = mallinfo();
    size_t malloc_free = (size_t)mi.fordblks;
    return sbrk_uncommitted + malloc_free + exp_free;
}

size_t wiiu_mem2_free_bytes(void) {
    // Bypass cache during early boot (before first rendered frame) so arena sizing and
    // boot diagnostics always observe exact live MEM2 free bytes.
    if (__builtin_expect(g_gpu_diag.frame_count == 0ull, 0)) {
        size_t v = wiiu_mem2_free_bytes_uncached();
        g_mem2_free_cache_val = (uint32_t)v;
        __asm__ __volatile__("lwsync" ::: "memory");
        g_mem2_free_cache_valid = 0u;
        return v;
    }
    // 1 << 20 ns = 1.048576 ms -> 477 units ~= 500 ms TTL with zero 64-bit divisions.
    uint32_t now_t20 = (uint32_t)(wiiu_time_ns() >> 20);
    if (__builtin_expect(g_mem2_free_cache_valid != 0u, 1)) {
        uint32_t age = now_t20 - g_mem2_free_cache_t20;
        if (__builtin_expect(age < 477u, 1)) {
            __asm__ __volatile__("lwsync" ::: "memory");
            return (size_t)g_mem2_free_cache_val;
        }
    }
    size_t v = wiiu_mem2_free_bytes_uncached();
    g_mem2_free_cache_val = (uint32_t)v;
    __asm__ __volatile__("lwsync" ::: "memory");
    g_mem2_free_cache_t20 = now_t20;
    g_mem2_free_cache_valid = 1u;
    return v;
}

uint32_t wiiu_platform_mem2_total_mb(void) {
    uint32_t m2_addr = 0, m2_sz = 0;
    if (OSGetMemBound(OS_MEM2, &m2_addr, &m2_sz) == 0 && m2_sz != 0u) {
        return m2_sz >> 20;
    }
    return 0u;
}

void *wiiu_mem1_alloc(size_t size, size_t align) {
    if (!g_mem1_exp) return NULL;
    if (size == 0) size = 4;
    if (align < 4) align = 4;
    return MEMAllocFromExpHeapEx(g_mem1_exp, (uint32_t)size, (int)align);
}

void wiiu_mem1_free(void *ptr) {
    if (ptr && g_mem1_exp) MEMFreeToExpHeap(g_mem1_exp, ptr);
}

size_t wiiu_mem1_free_bytes(void) {
    return g_mem1_exp ? (size_t)MEMGetTotalFreeSizeForExpHeap(g_mem1_exp) : 0;
}

size_t wiiu_mem1_max_alloc_bytes(size_t align) {
    if (!g_mem1_exp) return 0;
    if (align < 4u) align = 4u;
    return (size_t)MEMGetAllocatableSizeForExpHeapEx(g_mem1_exp, (int)align);
}

void wiiu_dcache_flush(const void *ptr, size_t size) {
    if (ptr && size) DCFlushRange((void *)(uintptr_t)ptr, (uint32_t)size);
}

void wiiu_dcache_invalidate(void *ptr, size_t size) {
    if (ptr && size) DCInvalidateRange(ptr, (uint32_t)size);
}

// ---- Fast Mutex (OSFastMutex: zero global scheduler spinlock in Cafe OS)
void wiiu_fast_mutex_init(WiiuFastMutex *m, const char *name) {
    if (!m) return;
    memset(m, 0, sizeof(*m));
    OSFastMutex_Init((OSFastMutex *)m->opaque, name ? name : "acnh_fm");
}

void wiiu_fast_mutex_lock(WiiuFastMutex *m) {
    if (m) OSFastMutex_Lock((OSFastMutex *)m->opaque);
}

bool wiiu_fast_mutex_trylock(WiiuFastMutex *m) {
    return m ? (OSFastMutex_TryLock((OSFastMutex *)m->opaque) != FALSE) : false;
}

void wiiu_fast_mutex_unlock(WiiuFastMutex *m) {
    if (m) OSFastMutex_Unlock((OSFastMutex *)m->opaque);
}

// ---- Synchronization primitives (OSMutex + OSCondition: scheduler-lock atomic across cores)
// Using OSMutex/OSCondition instead of OSFastMutex/OSFastCondition eliminates cross-core
// lost-wakeup races on Cemu 2.6 while providing full priority inheritance on real Wii U!
struct WiiuMutex {
    OSMutex m;
};

struct WiiuCond {
    OSCondition cv;
};

static void cond_timer_detach_mutex(OSMutex *mtx);
static void cond_timer_detach_cond(OSCondition *cv);

WiiuMutex *wiiu_mutex_create(void) {
    WiiuMutex *m = (WiiuMutex *)wiiu_mem2_alloc(sizeof(WiiuMutex), 16);
    if (!m) return NULL;
    memset(m, 0, sizeof(*m));
    OSInitMutex(&m->m);
    return m;
}

void wiiu_mutex_destroy(WiiuMutex *m) {
    if (!m) return;
    cond_timer_detach_mutex(&m->m);
    wiiu_mem2_free(m);
}

void wiiu_mutex_lock(WiiuMutex *m) {
    if (m) OSLockMutex(&m->m);
}

bool wiiu_mutex_trylock(WiiuMutex *m) {
    return m ? (OSTryLockMutex(&m->m) != FALSE) : false;
}

void wiiu_mutex_unlock(WiiuMutex *m) {
    if (m) OSUnlockMutex(&m->m);
}

WiiuCond *wiiu_cond_create(void) {
    WiiuCond *cv = (WiiuCond *)wiiu_mem2_alloc(sizeof(WiiuCond), 16);
    if (!cv) return NULL;
    memset(cv, 0, sizeof(*cv));
    OSInitCond(&cv->cv);
    return cv;
}

void wiiu_cond_destroy(WiiuCond *cv) {
    if (!cv) return;
    cond_timer_detach_cond(&cv->cv);
    wiiu_mem2_free(cv);
}

void wiiu_cond_wait(WiiuCond *cv, WiiuMutex *m) {
    if (cv && m) OSWaitCond(&cv->cv, &m->m);
}

// Lock-safe, OSAlarm-free Core-0 timer thread for wiiu_cond_timedwait_ns().
// Avoids Cafe OS Alarm Thread IRQ-context signal races & protects OSCondition with its OSMutex.
#define COND_TIMER_SLOTS 128u
typedef struct CondTimerSlot {
    OSCondition * volatile cv;
    OSMutex     * volatile mtx;
    volatile uint64_t      deadline_ns;
    volatile uint32_t      gen;
    volatile int           fired;
    volatile int           active;
} CondTimerSlot;

static CondTimerSlot g_ctimer_slots[COND_TIMER_SLOTS];
// Isolate g_ctimer_mtx on its own 32B-aligned cache lines (64 B = 2x 32B PPC750CL lines)
// completely separate from g_ctimer_ev to prevent cross-core false sharing.
// Safe to use OSFastMutex: never paired with OSCondition (eliminates scheduler spinlock!).
static union __attribute__((aligned(32))) {
    OSFastMutex m;
    uint8_t pad[64];
} g_ctimer_mtx_line;
_Static_assert(sizeof(OSFastMutex) <= sizeof(g_ctimer_mtx_line), "OSFastMutex exceeds 64-byte line pad");
#define g_ctimer_mtx (g_ctimer_mtx_line.m)

static OSEvent __attribute__((aligned(32))) g_ctimer_ev;
static OSThread      g_ctimer_thread;
static uint8_t __attribute__((aligned(16))) g_ctimer_stack[16384];
static volatile uint64_t __attribute__((aligned(32))) g_ctimer_next_wake_ns = ~0ull;
static uint32_t      g_ctimer_high_water = 0u;
static volatile int  g_ctimer_stop = 0;
static volatile int  g_ctimer_inited = 0;

static void cond_timer_shrink_high_water_locked(void) {
    while (g_ctimer_high_water > 0u && !g_ctimer_slots[g_ctimer_high_water - 1u].active) {
        g_ctimer_high_water--;
    }
}

static void cond_timer_detach_mutex(OSMutex *mtx) {
    if (!mtx || !g_ctimer_inited) return;
    OSFastMutex_Lock(&g_ctimer_mtx);
    for (uint32_t i = 0; i < g_ctimer_high_water; i++) {
        if (g_ctimer_slots[i].mtx == mtx) {
            g_ctimer_slots[i].active = 0;
            g_ctimer_slots[i].cv     = NULL;
            g_ctimer_slots[i].mtx    = NULL;
            g_ctimer_slots[i].fired  = 1;
        }
    }
    cond_timer_shrink_high_water_locked();
    OSFastMutex_Unlock(&g_ctimer_mtx);
}

static void cond_timer_detach_cond(OSCondition *cv) {
    if (!cv || !g_ctimer_inited) return;
    OSFastMutex_Lock(&g_ctimer_mtx);
    for (uint32_t i = 0; i < g_ctimer_high_water; i++) {
        if (g_ctimer_slots[i].cv == cv) {
            g_ctimer_slots[i].active = 0;
            g_ctimer_slots[i].cv     = NULL;
            g_ctimer_slots[i].mtx    = NULL;
            g_ctimer_slots[i].fired  = 1;
        }
    }
    cond_timer_shrink_high_water_locked();
    OSFastMutex_Unlock(&g_ctimer_mtx);
}

static int cond_timer_main(int argc, const char **argv) {
    (void)argc;
    (void)argv;
    const uint64_t min_sleep_ns = 1000000ull; // 1 ms floor when busy/deferred
    uint32_t freq = (uint32_t)OSTimerClockSpeed;
    if (!freq) freq = WIIU_ESPRESSO_TIMER_FREQ;

    while (!g_ctimer_stop) {
        uint64_t now = wiiu_time_ns();
        uint64_t earliest_ns = ~0ull;
        bool any_deferred = false;

        // Hold g_ctimer_mtx across all active/deadline_ns reads (prevents 64-bit torn reads on PPC32)
        // and across non-blocking OSTryLockMutex + OSSignalCond (eliminates UAF vs destroy).
        OSFastMutex_Lock(&g_ctimer_mtx);
        uint32_t hi = g_ctimer_high_water;
        uint32_t new_hi = 0u;
        for (uint32_t i = 0; i < hi; i++) {
            if (!g_ctimer_slots[i].active) continue;
            new_hi = i + 1u;
            if (g_ctimer_slots[i].fired) continue;
            uint64_t dl = g_ctimer_slots[i].deadline_ns;
            if (now < dl) {
                if (dl < earliest_ns) earliest_ns = dl;
                continue;
            }

            OSCondition *cv  = g_ctimer_slots[i].cv;
            OSMutex     *mtx = g_ctimer_slots[i].mtx;
            if (!cv || !mtx) continue;

            if (OSTryLockMutex(mtx)) {
                g_ctimer_slots[i].fired = 1;
                OSSignalCond(cv);
                OSUnlockMutex(mtx);
            } else {
                any_deferred = true;
            }
        }
        g_ctimer_high_water = new_hi;

        bool sleep_forever = (!any_deferred && earliest_ns == ~0ull);
        uint64_t sleep_ns = 0ull;
        if (sleep_forever) {
            g_ctimer_next_wake_ns = ~0ull;
        } else if (any_deferred) {
            sleep_ns = min_sleep_ns;
            g_ctimer_next_wake_ns = now + sleep_ns;
        } else {
            uint64_t rem = (earliest_ns > now) ? (earliest_ns - now) : 0ull;
            if (rem < min_sleep_ns) rem = min_sleep_ns;
            sleep_ns = rem;
            g_ctimer_next_wake_ns = now + sleep_ns;
        }
        OSFastMutex_Unlock(&g_ctimer_mtx);

        if (g_ctimer_stop) break;
        if (sleep_forever) {
            // Zero active timers: infinite sleep with ZERO idle Core-0 wakeups!
            OSWaitEvent(&g_ctimer_ev);
        } else {
            uint64_t ticks = wiiu_ns_to_ticks(sleep_ns, freq);
            if (ticks == 0ull) ticks = 1ull;
            OSWaitEventWithTimeout(&g_ctimer_ev, (OSTime)ticks);
        }
    }
    return 0;
}

static void init_cond_timer_thread(void) {
    if (g_ctimer_inited) return;
    memset(g_ctimer_slots, 0, sizeof(g_ctimer_slots));
    OSFastMutex_Init(&g_ctimer_mtx, "acnh_ctmr");
    OSInitEvent(&g_ctimer_ev, FALSE, OS_EVENT_MODE_AUTO);
    g_ctimer_next_wake_ns = ~0ull;
    g_ctimer_high_water = 0u;
    g_ctimer_stop = 0;
    g_ctimer_inited = 1;
    // Prio 13 on CPU0: below AcnhGx2Owner (10) and Audio/Vsync (11-12), above AcnhMain (14) and workers (17-23).
    if (OSCreateThread(&g_ctimer_thread, cond_timer_main, 0, NULL,
                       g_ctimer_stack + sizeof(g_ctimer_stack), sizeof(g_ctimer_stack),
                       13, OS_THREAD_ATTRIB_AFFINITY_CPU0)) {
        OSSetThreadName(&g_ctimer_thread, "AcnhCondTimer");
        OSResumeThread(&g_ctimer_thread);
    }
}

static void shutdown_cond_timer_thread(void) {
    if (!g_ctimer_inited) return;
    g_ctimer_stop = 1;
    OSSignalEvent(&g_ctimer_ev);
    OSJoinThread(&g_ctimer_thread, NULL);
    g_ctimer_inited = 0;
}

bool wiiu_cond_timedwait_ns(WiiuCond *cv, WiiuMutex *m, uint64_t timeout_ns) {
    if (!cv || !m) return false;
    if (timeout_ns == 0) return false;
    if (timeout_ns > 3600000000000ull) timeout_ns = 3600000000000ull;

    uint64_t deadline = wiiu_time_ns() + timeout_ns;
    int idx = -1;
    bool wake_timer = false;
    OSFastMutex_Lock(&g_ctimer_mtx);
    for (uint32_t i = 0; i < COND_TIMER_SLOTS; i++) {
        if (!g_ctimer_slots[i].active) {
            g_ctimer_slots[i].gen++;
            g_ctimer_slots[i].cv          = &cv->cv;
            g_ctimer_slots[i].mtx         = &m->m;
            g_ctimer_slots[i].deadline_ns = deadline;
            g_ctimer_slots[i].fired       = 0;
            g_ctimer_slots[i].active      = 1;
            idx = (int)i;
            if (i + 1u > g_ctimer_high_water) {
                g_ctimer_high_water = i + 1u;
            }
            if (deadline < g_ctimer_next_wake_ns) {
                g_ctimer_next_wake_ns = deadline;
                wake_timer = true;
            }
            break;
        }
    }
    OSFastMutex_Unlock(&g_ctimer_mtx);
    if (wake_timer) {
        OSSignalEvent(&g_ctimer_ev);
    }

    if (idx < 0) {
        OSUnlockMutex(&m->m);
        OSSleepTicks((OSTime)OSMillisecondsToTicks(2));
        OSLockMutex(&m->m);
        return false;
    }

    if (!g_ctimer_slots[idx].fired && wiiu_time_ns() < deadline) {
        OSWaitCond(&cv->cv, &m->m);
    } else if (!g_ctimer_slots[idx].fired) {
        g_ctimer_slots[idx].fired = 1;
    }

    OSFastMutex_Lock(&g_ctimer_mtx);
    bool signaled = (g_ctimer_slots[idx].fired == 0);
    g_ctimer_slots[idx].active = 0;
    g_ctimer_slots[idx].cv     = NULL;
    g_ctimer_slots[idx].mtx    = NULL;
    cond_timer_shrink_high_water_locked();
    OSFastMutex_Unlock(&g_ctimer_mtx);
    return signaled;
}

void wiiu_cond_signal(WiiuCond *cv) {
    if (cv) OSSignalCond(&cv->cv);
}

void wiiu_cond_broadcast(WiiuCond *cv) {
    // OSSignalCond wakes all waiters on the OSCondition queue in Cafe OS.
    if (cv) OSSignalCond(&cv->cv);
}

// ---- Native Cafe OS threads
struct WiiuThread {
    OSThread     thread;
    void        *stack;
    size_t       stack_size;
    WiiuThreadFn fn;
    void        *arg;
    char         name[32];
};

static int wiiu_thread_trampoline(int argc, const char **argv) {
    (void)argc;
    WiiuThread *t = (WiiuThread *)(void *)argv;
    if (t && t->fn) t->fn(t->arg);
    return 0;
}

WiiuThread *wiiu_thread_create(const char *name, WiiuThreadFn fn, void *arg,
                               size_t stack_size, int priority, int core_affinity) {
    if (!fn) return NULL;
    if (stack_size < 16384u) stack_size = 16384u;
    stack_size = (stack_size + 15u) & ~15u;

    WiiuThread *t = (WiiuThread *)wiiu_mem2_alloc(sizeof(WiiuThread), 16);
    if (!t) return NULL;
    memset(t, 0, sizeof(*t));
    t->stack = wiiu_mem2_alloc(stack_size, 16);
    if (!t->stack) {
        wiiu_mem2_free(t);
        return NULL;
    }
    t->stack_size = stack_size;
    t->fn = fn;
    t->arg = arg;
    snprintf(t->name, sizeof(t->name), "%s", name ? name : "acnh_thr");

    // Keep ACNHSaveC2 below background guest workers (20..26)
    if (name && strcmp(name, "ACNHSaveC2") == 0 && priority == 24) {
        priority = 27;
    }

    if (priority < 1) priority = 1;
    if (priority > 30) priority = 30;

    OSThreadAttributes attrib;
    switch (core_affinity) {
    case WIIU_CORE_AUX:  attrib = OS_THREAD_ATTRIB_AFFINITY_CPU0; break;
    case WIIU_CORE_MAIN: attrib = OS_THREAD_ATTRIB_AFFINITY_CPU1; break;
    case WIIU_CORE_IO:   attrib = OS_THREAD_ATTRIB_AFFINITY_CPU2; break;
    default:             attrib = OS_THREAD_ATTRIB_AFFINITY_ANY;  break;
    }

    if (!OSCreateThread(&t->thread, wiiu_thread_trampoline, 0, (char *)t,
                        (uint8_t *)t->stack + stack_size, (uint32_t)stack_size,
                        priority, attrib)) {
        wiiu_mem2_free(t->stack);
        wiiu_mem2_free(t);
        return NULL;
    }
    OSSetThreadName(&t->thread, t->name);
    OSResumeThread(&t->thread);
    return t;
}

void wiiu_thread_set_affinity_mask(WiiuThread *t, uint32_t switch_core_mask) {
    if (!t) return;
    uint32_t attr = 0;
    if (switch_core_mask & 1u) attr |= OS_THREAD_ATTRIB_AFFINITY_CPU1; // Switch Core 0 -> Wii U Core 1 (Main, 2 MiB L2)
    if (switch_core_mask & 2u) attr |= OS_THREAD_ATTRIB_AFFINITY_CPU0; // Switch Core 1 -> Wii U Core 0 (Aux)
    if (switch_core_mask & 4u) attr |= OS_THREAD_ATTRIB_AFFINITY_CPU2; // Switch Core 2 -> Wii U Core 2 (IO/Audio)
    if (!attr) attr = OS_THREAD_ATTRIB_AFFINITY_ANY;
    OSSetThreadAffinity(&t->thread, attr);
}

void wiiu_thread_set_priority(WiiuThread *t, int priority) {
    if (!t) return;
    if (priority < 1) priority = 1;
    if (priority > 30) priority = 30;
    OSSetThreadPriority(&t->thread, priority);
}

void wiiu_thread_join(WiiuThread *t) {
    if (!t) return;
    OSJoinThread(&t->thread, NULL);
    wiiu_mem2_free(t->stack);
    wiiu_mem2_free(t);
}

void wiiu_thread_yield(void) {
    OSYieldThread();
}

int wiiu_current_core(void) {
    return (int)OSGetCoreId();
}

#else  // =====================================================================
// POSIX / macOS host fallback implementation
// ============================================================================

static pthread_mutex_t g_host_log_mtx = PTHREAD_MUTEX_INITIALIZER;
static volatile bool   g_host_running = true;

bool wiiu_platform_init(void) {
    g_host_running = true;
    setvbuf(stderr, NULL, _IOLBF, 0);
    wiiu_log("[platform] POSIX host backend initialized\n");
    return true;
}

void wiiu_platform_shutdown(void) {
    g_host_running = false;
    fflush(stderr);
}

bool wiiu_platform_proc_running(void) {
    return g_host_running;
}

void wiiu_log(const char *fmt, ...) {
    if (!fmt) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    pthread_mutex_lock(&g_host_log_mtx);
    fputs(buf, stderr);
    pthread_mutex_unlock(&g_host_log_mtx);
}

void wiiu_log_flush(void) {
    fflush(stderr);
}

void wiiu_log_flush_sync(void) {
    fflush(stderr);
}

void wiiu_log_get_stats(uint32_t *out_dropped, const char **out_path) {
    if (out_dropped) *out_dropped = 0u;
    if (out_path)    *out_path    = "stderr";
}

uint64_t wiiu_time_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

uint64_t wiiu_switch_ticks(void) {
    uint64_t ns = wiiu_time_ns();
    uint64_t sec = ns / 1000000000ull;
    uint64_t rem = ns % 1000000000ull;
    return sec * 19200000ull + (rem * 19200000ull) / 1000000000ull;
}

int64_t wiiu_get_tb_to_systime_delta(void) {
    return 0;
}

void wiiu_sleep_ns(uint64_t ns) {
    if (ns == 0) {
        sched_yield();
        return;
    }
    struct timespec ts;
    ts.tv_sec = (time_t)(ns / 1000000000ull);
    ts.tv_nsec = (long)(ns % 1000000000ull);
    nanosleep(&ts, NULL);
}

void *wiiu_mem2_alloc(size_t size, size_t align) {
    if (size == 0) size = 16;
    if (align < sizeof(void *)) align = sizeof(void *);
    void *p = NULL;
    if (posix_memalign(&p, align, size) != 0) return NULL;
    return p;
}

void wiiu_mem2_free(void *ptr) {
    free(ptr);
}

size_t wiiu_mem2_free_bytes(void) {
    return 1024u * 1024u * 1024u;  // 1 GiB synthetic host budget
}

uint32_t wiiu_platform_mem2_total_mb(void) {
    return 1024u;
}

void *wiiu_mem1_alloc(size_t size, size_t align) {
    return wiiu_mem2_alloc(size, align);
}

void wiiu_mem1_free(void *ptr) {
    free(ptr);
}

size_t wiiu_mem1_free_bytes(void) {
    return 32u * 1024u * 1024u;  // 32 MiB synthetic eDRAM budget
}

size_t wiiu_mem1_max_alloc_bytes(size_t align) {
    (void)align;
    return wiiu_mem1_free_bytes();
}

void wiiu_dcache_flush(const void *ptr, size_t size) {
    (void)ptr;
    (void)size;
}

void wiiu_dcache_invalidate(void *ptr, size_t size) {
    (void)ptr;
    (void)size;
}

_Static_assert(sizeof(WiiuFastMutex) >= sizeof(pthread_mutex_t), "WiiuFastMutex too small for pthread_mutex_t");

void wiiu_fast_mutex_init(WiiuFastMutex *m, const char *name) {
    (void)name;
    if (!m) return;
    memset(m, 0, sizeof(*m));
    pthread_mutex_init((pthread_mutex_t *)m->opaque, NULL);
}

void wiiu_fast_mutex_lock(WiiuFastMutex *m) {
    if (m) pthread_mutex_lock((pthread_mutex_t *)m->opaque);
}

bool wiiu_fast_mutex_trylock(WiiuFastMutex *m) {
    return m ? (pthread_mutex_trylock((pthread_mutex_t *)m->opaque) == 0) : false;
}

void wiiu_fast_mutex_unlock(WiiuFastMutex *m) {
    if (m) pthread_mutex_unlock((pthread_mutex_t *)m->opaque);
}

struct WiiuMutex {
    pthread_mutex_t m;
};

struct WiiuCond {
    pthread_cond_t cv;
};

WiiuMutex *wiiu_mutex_create(void) {
    WiiuMutex *m = (WiiuMutex *)calloc(1, sizeof(*m));
    if (!m) return NULL;
    pthread_mutex_init(&m->m, NULL);
    return m;
}

void wiiu_mutex_destroy(WiiuMutex *m) {
    if (!m) return;
    pthread_mutex_destroy(&m->m);
    free(m);
}

void wiiu_mutex_lock(WiiuMutex *m) {
    if (m) pthread_mutex_lock(&m->m);
}

bool wiiu_mutex_trylock(WiiuMutex *m) {
    return m ? (pthread_mutex_trylock(&m->m) == 0) : false;
}

void wiiu_mutex_unlock(WiiuMutex *m) {
    if (m) pthread_mutex_unlock(&m->m);
}

WiiuCond *wiiu_cond_create(void) {
    WiiuCond *cv = (WiiuCond *)calloc(1, sizeof(*cv));
    if (!cv) return NULL;
    pthread_cond_init(&cv->cv, NULL);
    return cv;
}

void wiiu_cond_destroy(WiiuCond *cv) {
    if (!cv) return;
    pthread_cond_destroy(&cv->cv);
    free(cv);
}

void wiiu_cond_wait(WiiuCond *cv, WiiuMutex *m) {
    if (cv && m) pthread_cond_wait(&cv->cv, &m->m);
}

bool wiiu_cond_timedwait_ns(WiiuCond *cv, WiiuMutex *m, uint64_t timeout_ns) {
    if (!cv || !m) return false;
    if (timeout_ns == 0) return false;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += (time_t)(timeout_ns / 1000000000ull);
    ts.tv_nsec += (long)(timeout_ns % 1000000000ull);
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    return pthread_cond_timedwait(&cv->cv, &m->m, &ts) == 0;
}

void wiiu_cond_signal(WiiuCond *cv) {
    if (cv) pthread_cond_signal(&cv->cv);
}

void wiiu_cond_broadcast(WiiuCond *cv) {
    if (cv) pthread_cond_broadcast(&cv->cv);
}

struct WiiuThread {
    pthread_t    th;
    WiiuThreadFn fn;
    void        *arg;
};

static void *host_thread_trampoline(void *p) {
    WiiuThread *t = (WiiuThread *)p;
    if (t && t->fn) t->fn(t->arg);
    return NULL;
}

WiiuThread *wiiu_thread_create(const char *name, WiiuThreadFn fn, void *arg,
                               size_t stack_size, int priority, int core_affinity) {
    (void)name;
    (void)priority;
    (void)core_affinity;
    if (!fn) return NULL;
    WiiuThread *t = (WiiuThread *)calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->fn = fn;
    t->arg = arg;

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    if (stack_size >= 65536u) {
        pthread_attr_setstacksize(&attr, stack_size);
    }
    int r = pthread_create(&t->th, &attr, host_thread_trampoline, t);
    pthread_attr_destroy(&attr);
    if (r != 0) {
        free(t);
        return NULL;
    }
    return t;
}

void wiiu_thread_set_affinity_mask(WiiuThread *t, uint32_t switch_core_mask) {
    (void)t;
    (void)switch_core_mask;
}

void wiiu_thread_set_priority(WiiuThread *t, int priority) {
    (void)t;
    (void)priority;
}

void wiiu_thread_join(WiiuThread *t) {
    if (!t) return;
    pthread_join(t->th, NULL);
    free(t);
}

void wiiu_thread_yield(void) {
    sched_yield();
}

int wiiu_current_core(void) {
    return WIIU_CORE_MAIN;
}

typedef struct __attribute__((aligned(64))) HostAtomicMtxBucket {
    pthread_mutex_t m;
} HostAtomicMtxBucket;
static HostAtomicMtxBucket g_host_atomic_mtx[64];
static pthread_once_t      g_host_atomic_once = PTHREAD_ONCE_INIT;
static void init_host_atomic_mutexes(void) {
    for (int i = 0; i < 64; i++) pthread_mutex_init(&g_host_atomic_mtx[i].m, NULL);
}
void wiiu_atomic_lock(uint32_t bucket) {
    pthread_once(&g_host_atomic_once, init_host_atomic_mutexes);
    pthread_mutex_lock(&g_host_atomic_mtx[bucket & 63u].m);
}
void wiiu_atomic_unlock(uint32_t bucket) {
    pthread_mutex_unlock(&g_host_atomic_mtx[bucket & 63u].m);
}
void rt_atomic_lock(uint32_t bucket)   { wiiu_atomic_lock(bucket); }
void rt_atomic_unlock(uint32_t bucket) { wiiu_atomic_unlock(bucket); }

#endif  // __WIIU__

// ============================================================================
// Per-frame hardware phase profiler (zero heap allocs, shared across Wii U & host)
// ============================================================================

#define PROF_MAX_PHASES 8

typedef struct ProfPhase {
    const char *name;
    uint64_t    sum_ns;
} ProfPhase;

static ProfPhase g_prof_phases[PROF_MAX_PHASES];
static int       g_prof_nphases = 0;
static uint64_t  g_prof_frame_t0 = 0;
static uint64_t  g_prof_last_mark = 0;
static uint64_t  g_prof_win_t0 = 0;
static uint64_t  g_prof_sum_frame_ns = 0;
static uint64_t  g_prof_max_frame_ns = 0;
static uint32_t  g_prof_frames = 0;

void wiiu_prof_frame_begin(void) {
    uint64_t now = wiiu_time_ns();
    if (g_prof_win_t0 == 0) g_prof_win_t0 = now;
    g_prof_frame_t0 = now;
    g_prof_last_mark = now;
}

void wiiu_prof_mark(const char *phase) {
    uint64_t now = wiiu_time_ns();
    uint64_t dt = (now >= g_prof_last_mark) ? (now - g_prof_last_mark) : 0;
    g_prof_last_mark = now;
    if (!phase) return;

    for (int i = 0; i < g_prof_nphases; i++) {
        if (g_prof_phases[i].name == phase || strcmp(g_prof_phases[i].name, phase) == 0) {
            g_prof_phases[i].sum_ns += dt;
            return;
        }
    }
    if (g_prof_nphases < PROF_MAX_PHASES) {
        g_prof_phases[g_prof_nphases].name = phase;
        g_prof_phases[g_prof_nphases].sum_ns = dt;
        g_prof_nphases++;
    }
}

void wiiu_prof_frame_end(void) {
    uint64_t now = wiiu_time_ns();
    if (g_prof_frame_t0 != 0 && now >= g_prof_frame_t0) {
        uint64_t ft = now - g_prof_frame_t0;
        g_prof_sum_frame_ns += ft;
        if (ft > g_prof_max_frame_ns) g_prof_max_frame_ns = ft;
        g_prof_frames++;
    }
    if (g_prof_frames >= 120u) {
        uint64_t span_ns = (now > g_prof_win_t0) ? (now - g_prof_win_t0) : 1;
        uint32_t fps10 = (uint32_t)(((uint64_t)g_prof_frames * 10000000000ull) / span_ns);
        uint32_t avg_us = (uint32_t)((g_prof_sum_frame_ns / g_prof_frames) / 1000ull);
        uint32_t max_ms = (uint32_t)(g_prof_max_frame_ns / 1000000ull);

        char line[384];
        int off = snprintf(line, sizeof(line), "[prof] fps=%u.%u avg=%u.%ums max=%ums",
                           fps10 / 10u, fps10 % 10u, avg_us / 1000u, (avg_us % 1000u) / 100u, max_ms);
        for (int i = 0; i < g_prof_nphases && off < (int)sizeof(line) - 32; i++) {
            uint32_t pus = (uint32_t)((g_prof_phases[i].sum_ns / g_prof_frames) / 1000ull);
            off += snprintf(line + off, sizeof(line) - (size_t)off, " %s=%u.%u",
                            g_prof_phases[i].name, pus / 1000u, (pus % 1000u) / 100u);
            g_prof_phases[i].sum_ns = 0;
        }
        wiiu_log("%s\n", line);
        g_prof_win_t0 = now;
        g_prof_sum_frame_ns = 0;
        g_prof_max_frame_ns = 0;
        g_prof_frames = 0;
    }
}
