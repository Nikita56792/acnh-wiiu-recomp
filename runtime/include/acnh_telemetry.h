// High-Assurance Lock-Free Flight Data Recorder (FDR), Anomaly Counters,
// 4-Clock Logical Progress Heartbeats, and ACNH_STRICT_DEV Dual-Mode Switch.
//
// Zero-allocation (64 KiB static BSS ring buffer), zero-mutex (C11/PPC32 rA==0
// lock-free atomics), safe to call from any Espresso core, IRQ/exception landing,
// or crash handler.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// ── Flight Data Recorder (FDR) Event Taxonomy ───────────────────────────────
typedef enum AcnhFdrKind {
    FDR_NONE                  = 0,
    FDR_BOOT                  = 1,
    // GPU / GX2 events (10..29)
    FDR_GPU_TS_TIMEOUT        = 10,
    FDR_GPU_FIFO_TIMEOUT      = 11,
    FDR_GPU_FAULT             = 12,
    FDR_GPU_RECOVERY_OK       = 13,
    FDR_GPU_RECOVERY_FAIL     = 14,
    FDR_GPU_SAFEMODE_ENTER    = 15,
    FDR_GPU_SAFEMODE_RECOVER  = 16,
    FDR_GPU_FALLBACK_TEX      = 17,
    FDR_GPU_VBO_MISS          = 18,
    FDR_GPU_PENDING_COPY_FLUSH= 19,
    FDR_GPU_LATTE_STRICT_ERR  = 20,
    // Memory / Heap / Resource events (30..49)
    FDR_MEM_PRESSURE_YELLOW   = 30,
    FDR_MEM_PRESSURE_ORANGE   = 31,
    FDR_MEM_PRESSURE_RED      = 32,
    FDR_MEM_RECLAIM_OK        = 33,
    FDR_MEM_SPILL_FALLBACK    = 34,
    FDR_MEM_DECOMP_SCRATCH    = 35,
    FDR_MEM_PBC_EVICT         = 36,
    FDR_MEM_OOM_CRITICAL      = 37,
    // Kernel / Watchdog / Concurrency events (50..69)
    FDR_WDG_RENDER_STALL      = 50,
    FDR_WDG_MAIN_STALL        = 51,
    FDR_WDG_LOGIC_SOFTLOCK    = 52,
    FDR_WDG_GPU_RETIRE_STALL  = 53,
    FDR_KERN_JOIN_TIMEOUT     = 54,
    FDR_KERN_DEAD_LOCK_OWNER  = 55,
    // FS / Decomp / Movie / Audio events (70..89)
    FDR_FS_POOL_TIMEOUT       = 70,
    FDR_FS_READ_RETRY         = 71,
    FDR_FS_READ_REOPEN        = 72,
    FDR_FS_LZ4_SCRATCH_FB     = 73,
    FDR_MOVIE_OOM_EOS         = 74,
    FDR_MOVIE_H264_CIRCUIT    = 75,
    FDR_MOVIE_BOUNDS_DROP     = 76,
    FDR_AUDIO_NAN_SANITIZED   = 77,
    FDR_AUDIO_DSP_WATCHDOG    = 78,
    // Fatal / Strict-Dev (90..99)
    FDR_STRICT_DEV_TRIP       = 90,
    FDR_FATAL_TRACE           = 91,
    FDR_CRASH_RECOVERY        = 92,
} AcnhFdrKind;

// Severity levels for FDR entries
typedef enum AcnhFdrSev {
    FDR_SEV_INFO  = 0,
    FDR_SEV_WARN  = 1,
    FDR_SEV_ERROR = 2,
    FDR_SEV_FATAL = 3,
} AcnhFdrSev;

// Exact 32-byte lock-free Flight Recorder entry (2048 entries = 64 KiB static BSS)
typedef struct AcnhFdrEntry {
    uint64_t ts_us;      // monotonic microseconds since boot (0..2^64-1)
    uint32_t seq;        // monotonic entry sequence number (written last with release)
    uint16_t kind;       // AcnhFdrKind
    uint8_t  sev;        // AcnhFdrSev
    uint8_t  core_id;    // 0, 1, 2 (or 0xFF unknown)
    uint32_t site;       // caller-defined site/tag ID or guest PC low32
    uint32_t arg0;       // payload word 0
    uint64_t arg1;       // payload word 1 (e.g. timestamp, size, guest VA)
} AcnhFdrEntry;

_Static_assert(sizeof(AcnhFdrEntry) == 32, "AcnhFdrEntry must be exactly 32 bytes");

#define ACNH_FDR_CAPACITY   2048u
#define ACNH_FDR_MASK       (ACNH_FDR_CAPACITY - 1u)

// ── Anomaly Counter IDs (atomic uint32_t array) ─────────────────────────────
typedef enum AcnhAnomalyId {
    ANOM_GPU_TS_TIMEOUT = 0,
    ANOM_GPU_FIFO_TIMEOUT,
    ANOM_GPU_FAULT,
    ANOM_GPU_SAFEMODE_UP,
    ANOM_GPU_FALLBACK_TEX,
    ANOM_GPU_VBO_MISS,
    ANOM_GPU_PENDING_FLUSH,
    ANOM_MEM_PRESSURE_EVENTS,
    ANOM_MEM_RECLAIM_BYTES_KB,
    ANOM_MEM_DECOMP_SCRATCH,
    ANOM_MEM_OOM_CRITICAL,
    ANOM_WDG_LOGIC_SOFTLOCK,
    ANOM_WDG_GPU_STALL,
    ANOM_KERN_JOIN_TIMEOUT,
    ANOM_KERN_DEAD_OWNER,
    ANOM_FS_POOL_TIMEOUT,
    ANOM_FS_READ_RETRY,
    ANOM_FS_LZ4_SCRATCH_FB,
    ANOM_MOVIE_FALLBACK_EOS,
    ANOM_MOVIE_H264_CIRCUIT,
    ANOM_AUDIO_NAN_FIXED,
    ANOM_STRICT_DEV_TRIPS,
    ANOM_COUNT
} AcnhAnomalyId;

// ── 4-Clock Logical Progress Heartbeats ─────────────────────────────────────
typedef enum AcnhClockId {
    ACNH_CLK_RENDER     = 0,  // Incremented on gx2_present / frame swap
    ACNH_CLK_MAIN       = 1,  // Incremented on main-thread tick / AppCalc
    ACNH_CLK_PROGRESS   = 2,  // Incremented on RomFS read, ares res load, scene/UI change
    ACNH_CLK_GPU_RETIRE = 3,  // Incremented when GX2 retired timestamp advances
    ACNH_CLK_COUNT      = 4
} AcnhClockId;

// ── GPU Safe-Mode Levels (0 = Normal .. 3 = Serial Draw Safe) ───────────────
typedef enum AcnhGpuSafeLevel {
    GPU_SAFE_L0_NORMAL        = 0,
    GPU_SAFE_L1_SNAPSHOT_SAFE = 1,
    GPU_SAFE_L2_SERIAL_SUBMIT = 2,
    GPU_SAFE_L3_SERIAL_DRAW   = 3,
} AcnhGpuSafeLevel;

// ── Memory Pressure Tiers ───────────────────────────────────────────────────
typedef enum AcnhMemPressure {
    MEM_PRESSURE_GREEN  = 0,
    MEM_PRESSURE_YELLOW = 1,
    MEM_PRESSURE_ORANGE = 2,
    MEM_PRESSURE_RED    = 3,
} AcnhMemPressure;

// ── Lifecycle & Dual-Mode Strict Dev Switch ─────────────────────────────────
// Initializes FDR boot epoch and checks ACNH_STRICT_DEV (compile-time, host env,
// or Wii U SD flag /vol/external01/acnh_strict.cfg). Idempotent.
void     acnh_telemetry_init(void);

// Returns true iff strict-dev fail-fast mode is active (CI / host tests / opt-in Wii U).
bool     acnh_strict_dev_enabled(void);

// Programmatic override for unit tests.
void     acnh_strict_dev_set(bool enabled);

// Called at recovery sites where retail Wii U self-heals, but dev/CI should fail fast
// (or record a strict trip). If `abort_in_strict` is true AND `acnh_strict_dev_enabled()`,
// flushes FDR tail and triggers a deterministic abort/fatal. Otherwise records FDR + returns.
void     acnh_anomaly_report(AcnhFdrKind kind, AcnhFdrSev sev, AcnhAnomalyId anom_id,
                             uint32_t site, uint32_t arg0, uint64_t arg1,
                             bool abort_in_strict);

// ── Lock-Free FDR Recording & Inspection ────────────────────────────────────
void     acnh_fdr_record(AcnhFdrKind kind, AcnhFdrSev sev, uint32_t site,
                         uint32_t arg0, uint64_t arg1);
uint32_t acnh_fdr_total_written(void);
const char *acnh_fdr_kind_name(AcnhFdrKind kind);
const char *acnh_anomaly_name(AcnhAnomalyId id);

// Zero-alloc FDR tail dump to wiiu_log/OSReport (safe in crash/watchdog handlers).
void     acnh_fdr_dump_tail(int max_entries);

// ── Atomic Anomaly Counters ─────────────────────────────────────────────────
void     acnh_anom_add(AcnhAnomalyId id, uint32_t delta);
uint32_t acnh_anom_get(AcnhAnomalyId id);
// Logs non-zero deltas since last call (designed for [ACNH/5S] periodic line).
// Returns total delta across all anomaly counters.
uint32_t acnh_telemetry_log_deltas(const char *prefix);

// ── 4-Clock Logical Progress Heartbeats ─────────────────────────────────────
void     acnh_clock_tick(AcnhClockId clk);
void     acnh_clock_set(AcnhClockId clk, uint64_t val);
uint64_t acnh_clock_get(AcnhClockId clk);
uint64_t acnh_clock_last_ns(AcnhClockId clk);

// Snapshot all 4 clocks + their last-advance timestamps (ns).
typedef struct AcnhClockSnapshot {
    uint64_t count[ACNH_CLK_COUNT];
    uint64_t last_ns[ACNH_CLK_COUNT];
    uint64_t now_ns;
} AcnhClockSnapshot;

void     acnh_clock_snapshot(AcnhClockSnapshot *out);

// Safe-mode / pressure state visibility for telemetry & diagnostics
void     acnh_telemetry_set_gpu_safe_level(uint32_t level);
uint32_t acnh_telemetry_get_gpu_safe_level(void);
void     acnh_telemetry_set_mem_pressure(uint32_t tier);
uint32_t acnh_telemetry_get_mem_pressure(void);
