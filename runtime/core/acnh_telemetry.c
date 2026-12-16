// High-Assurance Lock-Free Flight Data Recorder (FDR), Anomaly Counters,
// 4-Clock Logical Progress Heartbeats, and ACNH_STRICT_DEV Dual-Mode Switch.
//
// Zero-allocation (64 KiB static BSS ring buffer), zero-mutex (C11 / Espresso PPC32
// rA==0 lock-free atomics with base-register "=&b" constraints), zero TLS (R_PPC_TLS=0),
// safe to call from any Espresso core, crash recovery landing, or watchdog handler.
#include "acnh_telemetry.h"
#include "wiiu_platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __WIIU__
#include <coreinit/debug.h>
#endif

// ============================================================================
// Espresso PPC32 / Host C11 Lock-Free Atomic Primitives
// - Guaranteed rA == 0 on all lwarx / stwcx. instructions (0 BAD_LWARX)
// - Uses "=&b" (r1..r31, excludes r0) and `add` (never `addi`) (0 LWARX_ADDI_R0)
// - Uses lwsync / isync (never forbidden eieio / dcbt / dcbi)
// ============================================================================

static inline uint32_t fdr_atomic_fetch_add32(volatile uint32_t *ptr, uint32_t delta) {
#ifdef __WIIU__
    uint32_t old, tmp;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %3\n\t"
        "   add    %1, %0, %4\n\t"
        "   stwcx. %1, 0, %3\n\t"
        "   bne-   1b\n\t"
        "   isync"
        : "=&b"(old), "=&b"(tmp), "+m"(*ptr)
        : "b"(ptr), "r"(delta)
        : "cc", "memory"
    );
    return old;
#else
    return __atomic_fetch_add(ptr, delta, __ATOMIC_ACQ_REL);
#endif
}

static inline uint32_t fdr_atomic_exchange32(volatile uint32_t *ptr, uint32_t val) {
#ifdef __WIIU__
    uint32_t old;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %2\n\t"
        "   stwcx. %3, 0, %2\n\t"
        "   bne-   1b\n\t"
        "   isync"
        : "=&b"(old), "+m"(*ptr)
        : "b"(ptr), "r"(val)
        : "cc", "memory"
    );
    return old;
#else
    return __atomic_exchange_n(ptr, val, __ATOMIC_ACQ_REL);
#endif
}

static inline bool fdr_atomic_cas32(volatile uint32_t *ptr, uint32_t expected, uint32_t desired) {
#ifdef __WIIU__
    uint32_t old;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %2\n\t"
        "   cmpw   %0, %3\n\t"
        "   bne-   2f\n\t"
        "   stwcx. %4, 0, %2\n\t"
        "   bne-   1b\n\t"
        "2: isync"
        : "=&b"(old), "+m"(*ptr)
        : "b"(ptr), "r"(expected), "r"(desired)
        : "cc", "memory"
    );
    return old == expected;
#else
    uint32_t exp = expected;
    return __atomic_compare_exchange_n(ptr, &exp, desired, false,
                                       __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
#endif
}

static inline uint32_t fdr_atomic_load32_acq(const volatile uint32_t *ptr) {
#ifdef __WIIU__
    uint32_t v;
    __asm__ __volatile__(
        "lwz   %0, 0(%1)\n\t"
        "cmpw  %0, %0\n\t"
        "bne-  1f\n\t"
        "1: isync"
        : "=&b"(v)
        : "b"(ptr)
        : "cc", "memory"
    );
    return v;
#else
    return __atomic_load_n(ptr, __ATOMIC_ACQUIRE);
#endif
}

static inline void fdr_atomic_store32_rel(volatile uint32_t *ptr, uint32_t val) {
#ifdef __WIIU__
    __asm__ __volatile__(
        "lwsync\n\t"
        "stw   %1, 0(%2)"
        : "=m"(*ptr)
        : "r"(val), "b"(ptr)
        : "memory"
    );
#else
    __atomic_store_n(ptr, val, __ATOMIC_RELEASE);
#endif
}

static inline void fdr_fence_release(void) {
#ifdef __WIIU__
    __asm__ __volatile__("lwsync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
}

static inline void fdr_fence_acquire(void) {
#ifdef __WIIU__
    __asm__ __volatile__("isync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
}

// ============================================================================
// Static BSS Storage (Zero malloc, Zero Mutexes, Zero TLS)
// ============================================================================

static AcnhFdrEntry      s_fdr_ring[ACNH_FDR_CAPACITY];
static volatile uint32_t s_fdr_write_seq     = 0u;

static volatile uint32_t s_anom[ANOM_COUNT];
static uint32_t          s_anom_prev[ANOM_COUNT];

static volatile uint32_t s_inited            = 0u;
static volatile uint32_t s_strict_dev        = 0u;
static volatile uint32_t s_strict_overridden = 0u;
static volatile uint64_t s_boot_ns           = 0ull;

static volatile uint32_t s_gpu_safe_level    = GPU_SAFE_L0_NORMAL;
static volatile uint32_t s_mem_pressure      = MEM_PRESSURE_GREEN;

typedef struct __attribute__((aligned(64))) AcnhClockSlot {
    volatile uint32_t seq;      // even = quiescent, odd = writer active
    uint32_t          _pad;
    volatile uint64_t count;
    volatile uint64_t last_ns;
} AcnhClockSlot;

static AcnhClockSlot s_clocks[ACNH_CLK_COUNT];

// ============================================================================
// Per-Clock Lock-Free Seqlock Helpers (bounded spin, crash-handler safe)
// ============================================================================

static inline uint32_t clock_write_begin(AcnhClockSlot *s) {
    for (uint32_t spin = 0u; spin < 65536u; spin++) {
        uint32_t seq = fdr_atomic_load32_acq(&s->seq);
        if ((seq & 1u) == 0u) {
            if (fdr_atomic_cas32(&s->seq, seq, seq + 1u)) {
                return seq + 1u;
            }
        }
    }
    return 0u;
}

static inline void clock_write_end(AcnhClockSlot *s, uint32_t odd_seq) {
    if (odd_seq != 0u) {
        fdr_atomic_store32_rel(&s->seq, odd_seq + 1u);
    }
}

static void clock_read_pair(const AcnhClockSlot *s, uint64_t *out_count, uint64_t *out_last_ns) {
    for (uint32_t tries = 0u; tries < 64u; tries++) {
        uint32_t s1 = fdr_atomic_load32_acq(&s->seq);
        if ((s1 & 1u) != 0u) {
            continue;
        }
        uint64_t c = s->count;
        uint64_t t = s->last_ns;
        fdr_fence_acquire();
        uint32_t s2 = fdr_atomic_load32_acq(&s->seq);
        if (s1 == s2) {
            if (out_count)   *out_count   = c;
            if (out_last_ns) *out_last_ns = t;
            return;
        }
    }
    // Bounded fallback if a core crashed mid-update
    if (out_count)   *out_count   = s->count;
    if (out_last_ns) *out_last_ns = s->last_ns;
}

// ============================================================================
// Lifecycle & ACNH_STRICT_DEV Dual-Mode Switch
// ============================================================================

void acnh_telemetry_init(void) {
    if (fdr_atomic_exchange32(&s_inited, 1u) != 0u) {
        return;
    }

    uint64_t now_ns = wiiu_time_ns();
    s_boot_ns = now_ns;
    fdr_fence_release();

    bool strict = false;
#if defined(ACNH_STRICT_DEV) && (ACNH_STRICT_DEV != 0)
    strict = true;
#elif !defined(__WIIU__)
    const char *env = getenv("ACNH_STRICT_DEV");
    if (env && strcmp(env, "1") == 0) {
        strict = true;
    }
#else
    FILE *f = fopen("/vol/external01/acnh_strict.cfg", "rb");
    if (f) {
        fclose(f);
        strict = true;
    }
#endif

    if (fdr_atomic_load32_acq(&s_strict_overridden) == 0u) {
        fdr_atomic_store32_rel(&s_strict_dev, strict ? 1u : 0u);
    }

    // Initialize all 4 clock last_ns to boot epoch if not yet ticked
    for (int i = 0; i < ACNH_CLK_COUNT; i++) {
        uint32_t tok = clock_write_begin(&s_clocks[i]);
        if (s_clocks[i].last_ns == 0ull) {
            s_clocks[i].last_ns = now_ns;
        }
        clock_write_end(&s_clocks[i], tok);
    }

    acnh_fdr_record(FDR_BOOT, FDR_SEV_INFO, 0u,
                    acnh_strict_dev_enabled() ? 1u : 0u, now_ns);
}

bool acnh_strict_dev_enabled(void) {
    return fdr_atomic_load32_acq(&s_strict_dev) != 0u;
}

void acnh_strict_dev_set(bool enabled) {
    fdr_atomic_store32_rel(&s_strict_overridden, 1u);
    fdr_atomic_store32_rel(&s_strict_dev, enabled ? 1u : 0u);
}

// ============================================================================
// String Name Lookups (zero jump tables)
// ============================================================================

const char *acnh_fdr_kind_name(AcnhFdrKind kind) {
    switch (kind) {
    case FDR_NONE:                   return "NONE";
    case FDR_BOOT:                   return "BOOT";
    case FDR_GPU_TS_TIMEOUT:         return "GPU_TS_TIMEOUT";
    case FDR_GPU_FIFO_TIMEOUT:       return "GPU_FIFO_TIMEOUT";
    case FDR_GPU_FAULT:              return "GPU_FAULT";
    case FDR_GPU_RECOVERY_OK:        return "GPU_RECOVERY_OK";
    case FDR_GPU_RECOVERY_FAIL:      return "GPU_RECOVERY_FAIL";
    case FDR_GPU_SAFEMODE_ENTER:     return "GPU_SAFEMODE_ENTER";
    case FDR_GPU_SAFEMODE_RECOVER:   return "GPU_SAFEMODE_RECOVER";
    case FDR_GPU_FALLBACK_TEX:       return "GPU_FALLBACK_TEX";
    case FDR_GPU_VBO_MISS:           return "GPU_VBO_MISS";
    case FDR_GPU_PENDING_COPY_FLUSH: return "GPU_PENDING_COPY_FLUSH";
    case FDR_GPU_LATTE_STRICT_ERR:   return "GPU_LATTE_STRICT_ERR";
    case FDR_MEM_PRESSURE_YELLOW:    return "MEM_PRESSURE_YELLOW";
    case FDR_MEM_PRESSURE_ORANGE:    return "MEM_PRESSURE_ORANGE";
    case FDR_MEM_PRESSURE_RED:       return "MEM_PRESSURE_RED";
    case FDR_MEM_RECLAIM_OK:         return "MEM_RECLAIM_OK";
    case FDR_MEM_SPILL_FALLBACK:     return "MEM_SPILL_FALLBACK";
    case FDR_MEM_DECOMP_SCRATCH:     return "MEM_DECOMP_SCRATCH";
    case FDR_MEM_PBC_EVICT:          return "MEM_PBC_EVICT";
    case FDR_MEM_OOM_CRITICAL:       return "MEM_OOM_CRITICAL";
    case FDR_WDG_RENDER_STALL:       return "WDG_RENDER_STALL";
    case FDR_WDG_MAIN_STALL:         return "WDG_MAIN_STALL";
    case FDR_WDG_LOGIC_SOFTLOCK:     return "WDG_LOGIC_SOFTLOCK";
    case FDR_WDG_GPU_RETIRE_STALL:   return "WDG_GPU_RETIRE_STALL";
    case FDR_KERN_JOIN_TIMEOUT:      return "KERN_JOIN_TIMEOUT";
    case FDR_KERN_DEAD_LOCK_OWNER:   return "KERN_DEAD_LOCK_OWNER";
    case FDR_FS_POOL_TIMEOUT:        return "FS_POOL_TIMEOUT";
    case FDR_FS_READ_RETRY:          return "FS_READ_RETRY";
    case FDR_FS_READ_REOPEN:         return "FS_READ_REOPEN";
    case FDR_FS_LZ4_SCRATCH_FB:      return "FS_LZ4_SCRATCH_FB";
    case FDR_MOVIE_OOM_EOS:          return "MOVIE_OOM_EOS";
    case FDR_MOVIE_H264_CIRCUIT:     return "MOVIE_H264_CIRCUIT";
    case FDR_MOVIE_BOUNDS_DROP:      return "MOVIE_BOUNDS_DROP";
    case FDR_AUDIO_NAN_SANITIZED:    return "AUDIO_NAN_SANITIZED";
    case FDR_AUDIO_DSP_WATCHDOG:     return "AUDIO_DSP_WATCHDOG";
    case FDR_STRICT_DEV_TRIP:        return "STRICT_DEV_TRIP";
    case FDR_FATAL_TRACE:            return "FATAL_TRACE";
    case FDR_CRASH_RECOVERY:         return "CRASH_RECOVERY";
    default:                         return "UNKNOWN";
    }
}

const char *acnh_anomaly_name(AcnhAnomalyId id) {
    switch (id) {
    case ANOM_GPU_TS_TIMEOUT:       return "gpu_ts_to";
    case ANOM_GPU_FIFO_TIMEOUT:     return "gpu_fifo_to";
    case ANOM_GPU_FAULT:            return "gpu_fault";
    case ANOM_GPU_SAFEMODE_UP:      return "gpu_safe_up";
    case ANOM_GPU_FALLBACK_TEX:     return "gpu_fb_tex";
    case ANOM_GPU_VBO_MISS:         return "gpu_vbo_miss";
    case ANOM_GPU_PENDING_FLUSH:    return "gpu_pflush";
    case ANOM_MEM_PRESSURE_EVENTS:  return "mem_press";
    case ANOM_MEM_RECLAIM_BYTES_KB: return "mem_recl_kb";
    case ANOM_MEM_DECOMP_SCRATCH:   return "mem_dscratch";
    case ANOM_MEM_OOM_CRITICAL:     return "mem_oom";
    case ANOM_WDG_LOGIC_SOFTLOCK:   return "wdg_softlock";
    case ANOM_WDG_GPU_STALL:        return "wdg_gpu_stall";
    case ANOM_KERN_JOIN_TIMEOUT:    return "kern_join_to";
    case ANOM_KERN_DEAD_OWNER:      return "kern_dead_own";
    case ANOM_FS_POOL_TIMEOUT:      return "fs_pool_to";
    case ANOM_FS_READ_RETRY:        return "fs_retry";
    case ANOM_FS_LZ4_SCRATCH_FB:    return "fs_lz4_fb";
    case ANOM_MOVIE_FALLBACK_EOS:   return "mov_eos";
    case ANOM_MOVIE_H264_CIRCUIT:   return "mov_h264_cb";
    case ANOM_AUDIO_NAN_FIXED:      return "aud_nan";
    case ANOM_STRICT_DEV_TRIPS:     return "strict_trips";
    default:                        return "unknown";
    }
}

static const char *fdr_sev_tag(uint8_t sev) {
    switch (sev) {
    case FDR_SEV_INFO:  return "INFO";
    case FDR_SEV_WARN:  return "WARN";
    case FDR_SEV_ERROR: return "ERR";
    case FDR_SEV_FATAL: return "FATAL";
    default:            return "?";
    }
}

// ============================================================================
// Lock-Free Flight Data Recorder (FDR)
// ============================================================================

void acnh_fdr_record(AcnhFdrKind kind, AcnhFdrSev sev, uint32_t site,
                     uint32_t arg0, uint64_t arg1) {
    uint32_t seq = fdr_atomic_fetch_add32(&s_fdr_write_seq, 1u) + 1u;
    if (__builtin_expect(seq == 0u, 0)) {
        seq = fdr_atomic_fetch_add32(&s_fdr_write_seq, 1u) + 1u;
    }

    uint32_t idx = (seq - 1u) & ACNH_FDR_MASK;
    AcnhFdrEntry *e = &s_fdr_ring[idx];

    uint64_t now_ns = wiiu_time_ns();
    uint64_t boot_ns = s_boot_ns;
    uint64_t ts_us = (boot_ns != 0ull && now_ns >= boot_ns)
                   ? ((now_ns - boot_ns) / 1000ull)
                   : (now_ns / 1000ull);

    int core = wiiu_current_core();
    uint8_t core_id = (core >= 0 && core <= 254) ? (uint8_t)core : 0xFFu;

    // Mark slot in-progress (seq=0) before overwriting payload fields
    fdr_atomic_store32_rel(&e->seq, 0u);
    fdr_fence_release();

    e->ts_us   = ts_us;
    e->kind    = (uint16_t)kind;
    e->sev     = (uint8_t)sev;
    e->core_id = core_id;
    e->site    = site;
    e->arg0    = arg0;
    e->arg1    = arg1;

    // Publish seq LAST with release semantics
    fdr_atomic_store32_rel(&e->seq, seq);
}

uint32_t acnh_fdr_total_written(void) {
    return fdr_atomic_load32_acq(&s_fdr_write_seq);
}

static bool fdr_read_entry_consistent(uint32_t want_seq, AcnhFdrEntry *out) {
    uint32_t idx = (want_seq - 1u) & ACNH_FDR_MASK;
    const AcnhFdrEntry *e = &s_fdr_ring[idx];

    for (uint32_t tries = 0u; tries < 4u; tries++) {
        uint32_t seq1 = fdr_atomic_load32_acq(&e->seq);
        if (seq1 != want_seq || seq1 == 0u) {
            continue;
        }
        AcnhFdrEntry tmp;
        tmp.ts_us   = e->ts_us;
        tmp.seq     = seq1;
        tmp.kind    = e->kind;
        tmp.sev     = e->sev;
        tmp.core_id = e->core_id;
        tmp.site    = e->site;
        tmp.arg0    = e->arg0;
        tmp.arg1    = e->arg1;
        fdr_fence_acquire();
        uint32_t seq2 = fdr_atomic_load32_acq(&e->seq);
        if (seq2 == seq1) {
            *out = tmp;
            return true;
        }
    }
    return false;
}

void acnh_fdr_dump_tail(int max_entries) {
    if (max_entries < 1)  max_entries = 1;
    if (max_entries > 64) max_entries = 64;

    uint32_t total = fdr_atomic_load32_acq(&s_fdr_write_seq);
    if (total == 0u) {
        wiiu_log("[FDR] (empty, 0 entries)\n");
        return;
    }

    uint32_t want = (uint32_t)max_entries;
    if (want > total) want = total;
    if (want > ACNH_FDR_CAPACITY) want = ACNH_FDR_CAPACITY;

    uint32_t start_seq = total - want + 1u;
    wiiu_log("[FDR] dump tail=%u total=%u gpu_safe=L%u mem_tier=%u strict=%u\n",
             (unsigned)want, (unsigned)total,
             (unsigned)acnh_telemetry_get_gpu_safe_level(),
             (unsigned)acnh_telemetry_get_mem_pressure(),
             acnh_strict_dev_enabled() ? 1u : 0u);

    char line[256];
    for (uint32_t i = 0u; i < want; i++) {
        uint32_t seq = start_seq + i;
        AcnhFdrEntry e;
        if (!fdr_read_entry_consistent(seq, &e)) {
            continue;
        }
        uint64_t sec = e.ts_us / 1000000ull;
        uint64_t ms  = (e.ts_us % 1000000ull) / 1000ull;
        int n = snprintf(line, sizeof(line),
                         "[FDR] #%u +%llu.%03llus C%u %s %s site=0x%08x a0=0x%x a1=0x%llx",
                         (unsigned)e.seq,
                         (unsigned long long)sec,
                         (unsigned long long)ms,
                         (unsigned)e.core_id,
                         fdr_sev_tag(e.sev),
                         acnh_fdr_kind_name((AcnhFdrKind)e.kind),
                         (unsigned)e.site,
                         (unsigned)e.arg0,
                         (unsigned long long)e.arg1);
        if (n > 0) {
            wiiu_log("%s\n", line);
        }
    }
}

// ============================================================================
// Atomic Anomaly Counters & Dual-Mode Strict Dev Reporting
// ============================================================================

void acnh_anom_add(AcnhAnomalyId id, uint32_t delta) {
    if ((uint32_t)id >= (uint32_t)ANOM_COUNT || delta == 0u) {
        return;
    }
    fdr_atomic_fetch_add32(&s_anom[id], delta);
}

uint32_t acnh_anom_get(AcnhAnomalyId id) {
    if ((uint32_t)id >= (uint32_t)ANOM_COUNT) {
        return 0u;
    }
    return fdr_atomic_load32_acq(&s_anom[id]);
}

void acnh_anomaly_report(AcnhFdrKind kind, AcnhFdrSev sev, AcnhAnomalyId anom_id,
                         uint32_t site, uint32_t arg0, uint64_t arg1,
                         bool abort_in_strict) {
    acnh_fdr_record(kind, sev, site, arg0, arg1);
    if ((uint32_t)anom_id < (uint32_t)ANOM_COUNT) {
        acnh_anom_add(anom_id, 1u);
    }

    if (abort_in_strict && acnh_strict_dev_enabled()) {
        acnh_anom_add(ANOM_STRICT_DEV_TRIPS, 1u);
        acnh_fdr_record(FDR_STRICT_DEV_TRIP, FDR_SEV_FATAL, site, (uint32_t)kind, arg1);
        wiiu_log("[STRICT_DEV] TRIP kind=%s(%u) anom=%s(%u) site=0x%08x arg0=0x%x arg1=0x%llx\n",
                 acnh_fdr_kind_name(kind), (unsigned)kind,
                 acnh_anomaly_name(anom_id), (unsigned)anom_id,
                 (unsigned)site, (unsigned)arg0, (unsigned long long)arg1);
        acnh_fdr_dump_tail(32);
        wiiu_log_flush_sync();
#ifndef ACNH_TELEMETRY_NO_ABORT
#ifdef __WIIU__
        OSFatal("ACNH_STRICT_DEV trip triggered.\nSee SD:/acnh_wiiu.log for FDR tail.");
        for (;;) {
            wiiu_sleep_ns(1000000000ull);
        }
#else
        abort();
#endif
#endif
    }
}

uint32_t acnh_telemetry_log_deltas(const char *prefix) {
    uint32_t deltas[ANOM_COUNT];
    uint32_t total_delta = 0u;

    for (int i = 0; i < (int)ANOM_COUNT; i++) {
        uint32_t cur = fdr_atomic_load32_acq(&s_anom[i]);
        uint32_t d = cur - s_anom_prev[i];
        s_anom_prev[i] = cur;
        deltas[i] = d;
        total_delta += d;
    }

    if (total_delta == 0u) {
        return 0u;
    }

    char buf[384];
    const char *pfx = prefix ? prefix : "[ACNH/ANOM]";
    int off = snprintf(buf, sizeof(buf), "%s gpu_safe=%u mem_tier=%u fdr=%u",
                       pfx,
                       (unsigned)acnh_telemetry_get_gpu_safe_level(),
                       (unsigned)acnh_telemetry_get_mem_pressure(),
                       (unsigned)acnh_fdr_total_written());
    if (off < 0) off = 0;
    if ((size_t)off >= sizeof(buf)) off = (int)sizeof(buf) - 1;

    for (int i = 0; i < (int)ANOM_COUNT && off < (int)sizeof(buf) - 24; i++) {
        if (deltas[i] == 0u) continue;
        int n = snprintf(buf + off, sizeof(buf) - (size_t)off, " %s=+%u",
                         acnh_anomaly_name((AcnhAnomalyId)i), (unsigned)deltas[i]);
        if (n > 0) {
            off += n;
            if ((size_t)off >= sizeof(buf)) {
                off = (int)sizeof(buf) - 1;
                break;
            }
        }
    }

    wiiu_log("%s\n", buf);
    return total_delta;
}

// ============================================================================
// 4-Clock Logical Progress Heartbeats
// ============================================================================

void acnh_clock_tick(AcnhClockId clk) {
    if ((uint32_t)clk >= (uint32_t)ACNH_CLK_COUNT) {
        return;
    }
    uint64_t now_ns = wiiu_time_ns();
    AcnhClockSlot *s = &s_clocks[clk];
    uint32_t tok = clock_write_begin(s);
    s->count += 1ull;
    s->last_ns = now_ns;
    clock_write_end(s, tok);
}

void acnh_clock_set(AcnhClockId clk, uint64_t val) {
    if ((uint32_t)clk >= (uint32_t)ACNH_CLK_COUNT) {
        return;
    }
    AcnhClockSlot *s = &s_clocks[clk];
    uint32_t tok = clock_write_begin(s);
    if (s->count != val) {
        s->count = val;
        s->last_ns = wiiu_time_ns();
    }
    clock_write_end(s, tok);
}

uint64_t acnh_clock_get(AcnhClockId clk) {
    if ((uint32_t)clk >= (uint32_t)ACNH_CLK_COUNT) {
        return 0ull;
    }
    uint64_t c = 0ull;
    clock_read_pair(&s_clocks[clk], &c, NULL);
    return c;
}

uint64_t acnh_clock_last_ns(AcnhClockId clk) {
    if ((uint32_t)clk >= (uint32_t)ACNH_CLK_COUNT) {
        return 0ull;
    }
    uint64_t t = 0ull;
    clock_read_pair(&s_clocks[clk], NULL, &t);
    return t;
}

void acnh_clock_snapshot(AcnhClockSnapshot *out) {
    if (!out) {
        return;
    }
    for (int i = 0; i < ACNH_CLK_COUNT; i++) {
        clock_read_pair(&s_clocks[i], &out->count[i], &out->last_ns[i]);
    }
    out->now_ns = wiiu_time_ns();
}

// ============================================================================
// GPU Safe-Mode & Memory Pressure Visibility
// ============================================================================

void acnh_telemetry_set_gpu_safe_level(uint32_t level) {
    fdr_atomic_store32_rel(&s_gpu_safe_level, level);
}

uint32_t acnh_telemetry_get_gpu_safe_level(void) {
    return fdr_atomic_load32_acq(&s_gpu_safe_level);
}

void acnh_telemetry_set_mem_pressure(uint32_t tier) {
    fdr_atomic_store32_rel(&s_mem_pressure, tier);
}

uint32_t acnh_telemetry_get_mem_pressure(void) {
    return fdr_atomic_load32_acq(&s_mem_pressure);
}
