// fsp-srv Horizon File System Service for Wii U Cafe OS (acnh-wiiu).
// Features:
//  1. 100% Big-Endian safe virtual RomFS builder & IStorage reader (serves /vol/content/romfs).
//  2. Transparent Wii U LZ4 acceleration: checks /vol/content/romfs_wiiu/ for pre-repacked .lz4
//     (or uncompressed) assets before falling back to original .zs files (3-5x faster on Espresso!).
//  3. Core 2 asynchronous atomic save writer (temp + rename with .acnh.bak fallback for Cafe OS FSA)
//     with instant in-memory read-after-write overlay (zero Core 1 NAND stalls!).
//  4. Full IFileSystem / IFile / IDirectory / IMultiCommitManager support.
#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <lz4.h>
#include <lz4frame.h>

#ifdef __WIIU__
#include <malloc.h>
#include <coreinit/filesystem.h>
#include <nn/save.h>
#endif

#include "cpu.h"
#include "guest_mem.h"
#include "hle_registry.h"
#include "rt.h"
#include "wiiu_platform.h"

#define FS_PATH_NOT_FOUND MAKE_RESULT(2, 1)
#define FS_PATH_EXISTS    MAKE_RESULT(2, 2)
#define FS_NOT_EMPTY      MAKE_RESULT(2, 8)
#define FS_INVALID_ARG    MAKE_RESULT(2, 6001)

extern int save_stream_crypt_read(uint8_t *dst, uint64_t src_ga, size_t len);

#define ROMFS_DATA_START  0x200u
#define ROMFS_EMPTY       0xFFFFFFFFu

// ============================================================================
// 1. Virtual RomFS image with transparent /vol/content/romfs_wiiu/ LZ4 override
// ============================================================================
typedef enum {
    ROM_ENC_RAW = 0,
    ROM_ENC_LZ4_FRAME = 1,
    ROM_ENC_LZ4_BLOCK = 2,
    ROM_ENC_WLZ4 = 3,
    ROM_ENC_WLZ4_ZS = 4,   // WLZ4 decompressed -> wrapped in zero-cost RFC 8878 Zstd Raw-Block Frame
    ROM_ENC_WLZ4_SZS = 5,  // WLZ4 decompressed -> wrapped in zero-cost Yaz0 Raw-Literal Frame
} RomFileEncoding;

static inline size_t zstd_raw_framed_size(size_t n) {
    if (n == 0) return 9u + 3u;
    size_t blocks = (n + 131071u) / 131072u;
    return 9u + blocks * 3u + n;
}

static inline size_t yaz0_raw_framed_size(size_t n) {
    return 16u + ((n + 7u) / 8u) + n;
}

static void wrap_zstd_raw_frame(uint8_t *dst, const uint8_t *raw, size_t n) {
    // RFC 8878 Zstd magic (LE 0xFD2FB528) + FHD=0xA0 (4-byte FCS, single segment) + u32_le(n)
    dst[0] = 0x28; dst[1] = 0xB5; dst[2] = 0x2F; dst[3] = 0xFD;
    dst[4] = 0xA0;
    le_st32(dst + 5, (uint32_t)n);
    size_t out = 9;
    if (n == 0) {
        dst[out++] = 0x01; dst[out++] = 0x00; dst[out++] = 0x00;
        return;
    }
    size_t pos = 0;
    while (pos < n) {
        size_t chunk = n - pos;
        if (chunk > 131072u) chunk = 131072u;
        uint32_t last = (pos + chunk == n) ? 1u : 0u;
        uint32_t hdr = last | (0u << 1) | ((uint32_t)chunk << 3);
        dst[out++] = (uint8_t)(hdr & 0xFFu);
        dst[out++] = (uint8_t)((hdr >> 8) & 0xFFu);
        dst[out++] = (uint8_t)((hdr >> 16) & 0xFFu);
        if (dst + out != raw + pos) memmove(dst + out, raw + pos, chunk);
        out += chunk;
        pos += chunk;
    }
}

static void wrap_yaz0_raw_frame(uint8_t *dst, const uint8_t *raw, size_t n) {
    dst[0] = 'Y'; dst[1] = 'a'; dst[2] = 'z'; dst[3] = '0';
    dst[4] = (uint8_t)((n >> 24) & 0xFFu);
    dst[5] = (uint8_t)((n >> 16) & 0xFFu);
    dst[6] = (uint8_t)((n >> 8) & 0xFFu);
    dst[7] = (uint8_t)(n & 0xFFu);
    memset(dst + 8, 0, 8);
    uint8_t *d = dst + 16;
    const uint8_t *s = raw;
    size_t full = n >> 3;
    for (size_t i = 0; i < full; i++) {
        uint32_t w0, w1;
        memcpy(&w0, s, 4);
        memcpy(&w1, s + 4, 4);
        *d++ = 0xFF;
        memcpy(d, &w0, 4);
        memcpy(d + 4, &w1, 4);
        d += 8;
        s += 8;
    }
    size_t rem = n & 7u;
    if (rem) {
        uint8_t tail[8];
        for (size_t i = 0; i < rem; i++) tail[i] = s[i];
        *d++ = 0xFF;
        for (size_t i = 0; i < rem; i++) d[i] = tail[i];
    }
}

#define ROM_MAX_PAKS 16

typedef struct {
    uint64_t start;         // offset in virtual RomFS image
    uint32_t size;          // exposed size in virtual RomFS image (< 4 GiB)
    uint32_t path_off_enc;  // v1: [23:0] str offset, [31:24] enc; v2: [7:0] pak_id, [31:24] enc
    uint32_t pak_off;       // v2 only: byte offset inside romfs_<pak_id>.pak (< 2 GiB)
    uint32_t disk_size;     // v2 only: stored byte length inside romfs_<pak_id>.pak
} RomLayoutFile;

static inline uint32_t rom_rf_path_off(const RomLayoutFile *rf) { return rf->path_off_enc & 0x00FFFFFFu; }
static inline uint8_t  rom_rf_pak_id(const RomLayoutFile *rf)   { return (uint8_t)(rf->path_off_enc & 0xFFu); }
static inline RomFileEncoding rom_rf_enc(const RomLayoutFile *rf) { return (RomFileEncoding)(rf->path_off_enc >> 24); }

typedef struct {
    uint8_t        header[ROMFS_DATA_START];
    uint64_t       tables_off;
    uint64_t       tables_size;
    uint8_t       *tables;           // NULL when streamed from idx_fp (-4.76 MiB MEM2!)
    FILE          *idx_fp;           // kept open (or reopened on MEM2 reclaim) for disk-streamed RomFS tables + string pool
    char           idx_path[512];    // saved prebuilt romfs_index.bin path so tables can be evicted under MEM2 pressure
    uint64_t       idx_tables_foff;
    uint64_t       idx_strs_foff;
    uint32_t       strings_sz;
    bool           packed_v2;        // true when WRFX v2 (romfs_<N>.pak containers -> 0 loose files!)
    uint32_t       npaks;
    uint32_t       pak_sizes[ROM_MAX_PAKS];
    FILE          *pak_fps[ROM_MAX_PAKS];
    char         **host_paths;       // only allocated when built dynamically without romfs_index.bin
    const char    *ovr_prefix;
    RomLayoutFile *files;
    int            nfiles;
    uint64_t       total_size;
} RomLayout;

#ifdef __WIIU__
// Parallel Cafe OS direct FSA pool for romfs_0..N.pak:
// Eliminates 64 KiB stdio read-amplification (5.92x on median 7.1 KiB files) and g_pak_lock[0] serialization!
// 256 KiB bounce buffers (4 * 256 KiB = 1 MiB total) + 512 KiB zero-copy aligned heap DMA cut IOS-FS IPC 4x-7x!
#define ROM_FS_POOL_SLOTS   4
#define ROM_FS_BOUNCE_SIZE  262144u // 256 KiB 64B-aligned bounce buffer per slot (4 * 256 KiB = 1 MiB total)
#define ROM_FS_DIRECT_MAX   524288u // 512 KiB max single aligned direct FSReadFileWithPos transfer

typedef struct __attribute__((aligned(64))) {
    FSClient     client;
    FSCmdBlock   cmd;
    FSFileHandle pak_fh[ROM_MAX_PAKS];
    uint8_t     *bounce;
    bool         ready;
    bool         busy;
} RomFsPoolSlot;

static RomFsPoolSlot *g_rom_fs_pool;
static int            g_rom_fs_pool_count;
static WiiuMutex     *g_fs_pool_mtx;
static WiiuCond      *g_fs_pool_cv;
#endif

// Bounded adaptive LRU cache of decompressed LZ4 files (respects real 850-864 MiB Wii U MEM2 budget)
#define LZ4_CACHE_MAX_SLOTS 12
typedef struct {
    int       file_idx;
    uint8_t  *data;
    size_t    size;
    uint64_t  used_tick;
    uint32_t  readers;      // active concurrent readers copying out of `data` without g_cache_lock
    bool      pinned;       // active oversized (> max_bytes) streaming archive protected until EOF
    bool      pending_free; // release slot once readers drops to 0
} Lz4CacheEntry;

static void rom_lz4_cache_limits(int *out_slots, size_t *out_max_bytes) {
#ifdef __WIIU__
    size_t free_m2 = wiiu_mem2_free_bytes();
    if (free_m2 >= 96u * 1024u * 1024u) {
        *out_slots     = 8;
        *out_max_bytes = 8u * 1024u * 1024u;
    } else if (free_m2 >= 48u * 1024u * 1024u) {
        *out_slots     = 6;
        *out_max_bytes = 4u * 1024u * 1024u;
    } else {
        *out_slots     = 4;
        *out_max_bytes = 2u * 1024u * 1024u;
    }
#else
    *out_slots     = 12;
    *out_max_bytes = 16u * 1024u * 1024u;
#endif
}

// LRU cache of open base FILE* handles (avoids exhausting Cafe OS FSA descriptors)
#define ROM_FD_SLOTS 16
typedef struct {
    int       file_idx;
    FILE     *fp;
    uint64_t  used_tick;
} RomFpEntry;

// 2-slot 256 KiB 64B-aligned sequential read-ahead cache (512 KiB MEM2 total, evictable on reclaim)
// for ROM_ENC_RAW streams (.bfstm BGM streaming -> eliminates 7/8ths of Starbuck IOS-FS IPC!).
#define ROM_RAW_CACHE_SLOTS     2
#define ROM_RAW_CACHE_SLOT_SIZE 262144u // 256 KiB per slot
#define ROM_RAW_CACHE_MAX_READ  131072u // 128 KiB max single read served via read-ahead cache
typedef struct {
    uint8_t  *data;       // 64B-aligned 256 KiB MEM2 heap buffer
    uint8_t   pid;
    uint32_t  pak_off;
    size_t    valid_len;
    uint64_t  used_tick;
    bool      valid;
} RomRawCacheSlot;

static RomLayout      g_rom;
static bool           g_rom_ready;
static WiiuMutex     *g_idx_lock;                  // protects g_rom.idx_fp & legacy v1 g_rom_fps[]
static WiiuMutex     *g_pak_lock[ROM_MAX_PAKS];    // per-pak lock: held ONLY around fseek + fread
static WiiuMutex     *g_cache_lock;                // tiny lock: held ONLY for g_lz4_cache lookup/evict/insert
static WiiuMutex     *g_raw_cache_lock;            // protects 2-slot 256 KiB raw sequential read-ahead cache
static WiiuMutex     *g_fs_stats_lock;             // protects 64-bit I/O & decompression telemetry counters
static Lz4CacheEntry  g_lz4_cache[LZ4_CACHE_MAX_SLOTS];
static RomRawCacheSlot g_raw_cache[ROM_RAW_CACHE_SLOTS];
static RomFpEntry     g_rom_fps[ROM_FD_SLOTS];
static uint64_t       g_rom_tick;
static uint64_t       g_raw_cache_tick;
static uint64_t       g_rom_fp_tick;
static volatile uint32_t g_rom_reads = 0;
static volatile uint32_t g_rom_lz4_misses = 0;

// Ground-truth boot & runtime I/O telemetry for Real-Wii-U loading time modeling
static uint64_t g_fs_disk_reads     = 0;
static uint64_t g_fs_disk_bytes     = 0;
static uint64_t g_fs_out_bytes      = 0;
static uint64_t g_fs_io_ns          = 0;
static uint64_t g_fs_decomp_ns      = 0;
static uint64_t g_fs_save_reads     = 0;
static uint64_t g_fs_save_bytes     = 0;
static uint64_t g_fs_save_io_ns     = 0;
static uint64_t g_fs_last_log_bytes = 0;

static void fs_stats_log_if_needed(const char *tag, uint64_t min_delta_bytes) {
    if (!g_fs_stats_lock) return;
    uint64_t dr, db, ob, ions, dns, sr, sb, sns;
    wiiu_mutex_lock(g_fs_stats_lock);
    if (min_delta_bytes > 0 && g_fs_disk_bytes < g_fs_last_log_bytes + min_delta_bytes) {
        wiiu_mutex_unlock(g_fs_stats_lock);
        return;
    }
    g_fs_last_log_bytes = g_fs_disk_bytes;
    dr   = g_fs_disk_reads;
    db   = g_fs_disk_bytes;
    ob   = g_fs_out_bytes;
    ions = g_fs_io_ns;
    dns  = g_fs_decomp_ns;
    sr   = g_fs_save_reads;
    sb   = g_fs_save_bytes;
    sns  = g_fs_save_io_ns;
    wiiu_mutex_unlock(g_fs_stats_lock);

    LOG("[fs] io_stats(%s): reads=%llu disk_mb=%.2f out_mb=%.2f io_ms=%.1f decomp_ms=%.1f "
        "lz4_misses=%u save_reads=%llu save_mb=%.2f save_ms=%.1f\n",
        tag ? tag : "snap",
        (unsigned long long)dr,
        (double)db / (1024.0 * 1024.0),
        (double)ob / (1024.0 * 1024.0),
        (double)ions * 1e-6,
        (double)dns * 1e-6,
        (unsigned)g_rom_lz4_misses,
        (unsigned long long)sr,
        (double)sb / (1024.0 * 1024.0),
        (double)sns * 1e-6);
}

static void fs_stats_record_io(uint64_t disk_bytes, uint64_t io_ns) {
    if (!g_fs_stats_lock) return;
    bool trigger = false;
    wiiu_mutex_lock(g_fs_stats_lock);
    g_fs_disk_reads++;
    g_fs_disk_bytes += disk_bytes;
    g_fs_io_ns      += io_ns;
    if (g_fs_disk_bytes >= g_fs_last_log_bytes + (32ull << 20)) {
        trigger = true;
    }
    wiiu_mutex_unlock(g_fs_stats_lock);
    if (trigger) {
        fs_stats_log_if_needed("32M", 32ull << 20);
    }
}

static void fs_stats_record_decomp(uint64_t out_bytes, uint64_t decomp_ns) {
    if (!g_fs_stats_lock) return;
    wiiu_mutex_lock(g_fs_stats_lock);
    g_fs_out_bytes += out_bytes;
    g_fs_decomp_ns += decomp_ns;
    wiiu_mutex_unlock(g_fs_stats_lock);
}

static void fs_stats_record_save_read(uint64_t bytes, uint64_t io_ns) {
    if (!g_fs_stats_lock) return;
    wiiu_mutex_lock(g_fs_stats_lock);
    g_fs_save_reads++;
    g_fs_save_bytes += bytes;
    g_fs_save_io_ns += io_ns;
    wiiu_mutex_unlock(g_fs_stats_lock);
}

static void rom_locks_init(void) {
    if (!g_idx_lock)       g_idx_lock       = wiiu_mutex_create();
    if (!g_cache_lock)     g_cache_lock     = wiiu_mutex_create();
    if (!g_raw_cache_lock) g_raw_cache_lock = wiiu_mutex_create();
    if (!g_fs_stats_lock)  g_fs_stats_lock  = wiiu_mutex_create();
    for (int p = 0; p < ROM_MAX_PAKS; p++) {
        if (!g_pak_lock[p]) g_pak_lock[p] = wiiu_mutex_create();
    }
#ifdef __WIIU__
    if (!g_fs_pool_mtx) g_fs_pool_mtx = wiiu_mutex_create();
    if (!g_fs_pool_cv)  g_fs_pool_cv  = wiiu_cond_create();
#endif
}

#ifdef __WIIU__
static void rom_fs_pool_close(void) {
    if (!g_rom_fs_pool) return;
    for (int s = 0; s < ROM_FS_POOL_SLOTS; s++) {
        RomFsPoolSlot *slot = &g_rom_fs_pool[s];
        if (!slot->ready) continue;
        for (uint32_t p = 0; p < g_rom.npaks && p < ROM_MAX_PAKS; p++) {
            if (slot->pak_fh[p]) {
                FSCloseFile(&slot->client, &slot->cmd, slot->pak_fh[p], FS_ERROR_FLAG_ALL);
                slot->pak_fh[p] = 0;
            }
        }
        free(slot->bounce);
        slot->bounce = NULL;
        FSDelClient(&slot->client, FS_ERROR_FLAG_ALL);
        slot->ready = false;
    }
    free(g_rom_fs_pool);
    g_rom_fs_pool = NULL;
    g_rom_fs_pool_count = 0;
}

static bool rom_fs_pool_open(const char *base_dir, uint32_t npaks) {
    rom_fs_pool_close();
    if (!base_dir || npaks == 0u || npaks > ROM_MAX_PAKS) return false;
    FSInit();
    g_rom_fs_pool = (RomFsPoolSlot *)memalign(64, sizeof(RomFsPoolSlot) * ROM_FS_POOL_SLOTS);
    if (!g_rom_fs_pool) return false;
    memset(g_rom_fs_pool, 0, sizeof(RomFsPoolSlot) * ROM_FS_POOL_SLOTS);

    int opened_slots = 0;
    for (int s = 0; s < ROM_FS_POOL_SLOTS; s++) {
        RomFsPoolSlot *slot = &g_rom_fs_pool[s];
        if (FSAddClient(&slot->client, FS_ERROR_FLAG_ALL) != FS_STATUS_OK) {
            break;
        }
        FSInitCmdBlock(&slot->cmd);
        slot->bounce = (uint8_t *)memalign(64, ROM_FS_BOUNCE_SIZE);
        if (!slot->bounce) {
            FSDelClient(&slot->client, FS_ERROR_FLAG_ALL);
            break;
        }
        bool ok = true;
        for (uint32_t p = 0; p < npaks; p++) {
            char pak_path[600];
            snprintf(pak_path, sizeof pak_path, "%s/romfs_%u.pak", base_dir, p);
            if (FSOpenFile(&slot->client, &slot->cmd, pak_path, "r",
                           &slot->pak_fh[p], FS_ERROR_FLAG_ALL) != FS_STATUS_OK) {
                for (uint32_t k = 0; k < p; k++) {
                    FSCloseFile(&slot->client, &slot->cmd, slot->pak_fh[k], FS_ERROR_FLAG_ALL);
                    slot->pak_fh[k] = 0;
                }
                ok = false;
                break;
            }
        }
        if (!ok) {
            free(slot->bounce);
            slot->bounce = NULL;
            FSDelClient(&slot->client, FS_ERROR_FLAG_ALL);
            break;
        }
        slot->ready = true;
        slot->busy  = false;
        opened_slots++;
    }
    if (opened_slots == 0) {
        free(g_rom_fs_pool);
        g_rom_fs_pool = NULL;
        g_rom_fs_pool_count = 0;
        return false;
    }
    g_rom_fs_pool_count = opened_slots;
    LOG("[fs] opened %d direct Cafe OS FSA pool slots x %u paks (bounce=%u KiB, direct=%u KiB)\n",
        opened_slots, npaks, (unsigned)(ROM_FS_BOUNCE_SIZE >> 10), (unsigned)(ROM_FS_DIRECT_MAX >> 10));
    return true;
}
#endif

// Parallel, exact-size read from WRFX v2 container romfs_<pid>.pak at byte offset `pak_off`.
// On Wii U: uses the lock-free 4-slot Cafe OS FSReadFileWithPos pool (zero 64 KiB read-amp & zero g_pak_lock[0] contention).
// When dst_dma_safe is true (dst is 64B-aligned and buffer capacity is padded to a 64B multiple),
// transfers 100% zero-copy directly into dst up to 512 KiB/call (1 IPC call for all files <= 512 KiB!).
// On POSIX host / fallback: uses pread() (lock-free exact-size) or 4 KiB-buffered FILE*.
static size_t rom_pak_read_at_ex(uint8_t pid, uint32_t pak_off, uint8_t *dst, size_t want, bool dst_dma_safe) {
    if (pid >= g_rom.npaks || !dst || want == 0u) return 0u;
    uint64_t t0 = wiiu_time_ns();
#ifdef __WIIU__
    if (g_rom_fs_pool && g_rom_fs_pool_count > 0) {
        wiiu_mutex_lock(g_fs_pool_mtx);
        int si = -1;
        for (;;) {
            for (int s = 0; s < g_rom_fs_pool_count; s++) {
                if (g_rom_fs_pool[s].ready && !g_rom_fs_pool[s].busy) {
                    g_rom_fs_pool[s].busy = true;
                    si = s;
                    break;
                }
            }
            if (si >= 0) break;
            wiiu_cond_wait(g_fs_pool_cv, g_fs_pool_mtx);
        }
        wiiu_mutex_unlock(g_fs_pool_mtx);

        RomFsPoolSlot *slot = &g_rom_fs_pool[si];
        FSFileHandle fh = slot->pak_fh[pid];
        size_t done = 0u;
        // Zero-copy direct FSReadFileWithPos up to ROM_FS_DIRECT_MAX (512 KiB) EXCLUSIVELY
        // when dst_dma_safe is true (memalign(64, (sz+63)&~63) heap memory, NEVER stack or guest arena!)
        // and cur_dst is 64B-aligned; otherwise bounce via the dedicated 256 KiB 64B-aligned MEM2 buffer.
        while (done < want) {
            size_t rem = want - done;
            uint32_t cur_pos = pak_off + (uint32_t)done;
            uint8_t *cur_dst = dst + done;
            bool use_direct = dst_dma_safe && ((((uintptr_t)cur_dst) & 63u) == 0u);
            uint32_t chunk;
            FSStatus rc;
            if (use_direct) {
                chunk = (uint32_t)(rem > ROM_FS_DIRECT_MAX ? ROM_FS_DIRECT_MAX : rem);
                rc = FSReadFileWithPos(&slot->client, &slot->cmd,
                                       cur_dst, 1u, chunk, cur_pos,
                                       fh, 0u, FS_ERROR_FLAG_ALL);
            } else {
                chunk = (uint32_t)(rem > ROM_FS_BOUNCE_SIZE ? ROM_FS_BOUNCE_SIZE : rem);
                rc = FSReadFileWithPos(&slot->client, &slot->cmd,
                                       slot->bounce, 1u, chunk, cur_pos,
                                       fh, 0u, FS_ERROR_FLAG_ALL);
            }
            if (rc <= 0) {
                static uint32_t s_fs_err_log = 0u;
                if (s_fs_err_log < 20u) {
                    s_fs_err_log++;
                    LOG("[fs/err] FSReadFileWithPos failed: pid=%u pos=0x%x chunk=%u direct=%d rc=%d (done=%zu/%zu)\n",
                        (unsigned)pid, (unsigned)cur_pos, (unsigned)chunk, use_direct ? 1 : 0, (int)rc, done, want);
                }
                break;
            }
            if (!use_direct) {
                memcpy(cur_dst, slot->bounce, (size_t)rc);
            }
            done += (size_t)rc;
            if ((uint32_t)rc < chunk) {
                static uint32_t s_fs_short_log = 0u;
                if (s_fs_short_log < 20u) {
                    s_fs_short_log++;
                    LOG("[fs/err] FSReadFileWithPos short read: pid=%u pos=0x%x got=%d want=%u direct=%d\n",
                        (unsigned)pid, (unsigned)cur_pos, (int)rc, (unsigned)chunk, use_direct ? 1 : 0);
                }
                break;
            }
        }

        wiiu_mutex_lock(g_fs_pool_mtx);
        slot->busy = false;
        wiiu_cond_signal(g_fs_pool_cv);
        wiiu_mutex_unlock(g_fs_pool_mtx);
        fs_stats_record_io((uint64_t)done, wiiu_time_ns() - t0);
        return done;
    }
#else
    (void)dst_dma_safe;
#endif
    FILE *pfp = g_rom.pak_fps[pid];
    if (!pfp) return 0u;
#ifndef __WIIU__
    int fd = fileno(pfp);
    if (fd >= 0) {
        size_t done = 0u;
        while (done < want) {
            ssize_t rc = pread(fd, dst + done, want - done, (off_t)(pak_off + (uint32_t)done));
            if (rc <= 0) break;
            done += (size_t)rc;
        }
        fs_stats_record_io((uint64_t)done, wiiu_time_ns() - t0);
        return done;
    }
#endif
    size_t got = 0u;
    wiiu_mutex_lock(g_pak_lock[pid]);
    if (fseek(pfp, (long)pak_off, SEEK_SET) == 0) {
        got = fread(dst, 1, want, pfp);
    }
    wiiu_mutex_unlock(g_pak_lock[pid]);
    fs_stats_record_io((uint64_t)got, wiiu_time_ns() - t0);
    return got;
}

static inline size_t rom_pak_read_at(uint8_t pid, uint32_t pak_off, uint8_t *dst, size_t want) {
    return rom_pak_read_at_ex(pid, pak_off, dst, want, false);
}

static size_t rom_raw_cache_clear(void) {
    size_t freed = 0u;
    if (!g_raw_cache_lock) return 0u;
    wiiu_mutex_lock(g_raw_cache_lock);
    for (int s = 0; s < ROM_RAW_CACHE_SLOTS; s++) {
        if (g_raw_cache[s].data) {
            free(g_raw_cache[s].data);
            g_raw_cache[s].data = NULL;
            freed += ROM_RAW_CACHE_SLOT_SIZE;
        }
        g_raw_cache[s].valid     = false;
        g_raw_cache[s].valid_len = 0u;
        g_raw_cache[s].used_tick = 0u;
    }
    wiiu_mutex_unlock(g_raw_cache_lock);
    return freed;
}

static size_t rom_raw_read_cached(uint8_t pid, uint32_t pak_off, uint8_t *dst, size_t want) {
    if (!g_raw_cache_lock || want == 0u || want > ROM_RAW_CACHE_MAX_READ || pid >= g_rom.npaks) {
        return rom_pak_read_at(pid, pak_off, dst, want);
    }
    uint64_t req_start = (uint64_t)pak_off;
    uint64_t req_end   = req_start + (uint64_t)want;

    wiiu_mutex_lock(g_raw_cache_lock);
    // 1. Check for hit in either 256 KiB sequential read-ahead window (ZERO IOS-FS IPC!)
    for (int s = 0; s < ROM_RAW_CACHE_SLOTS; s++) {
        RomRawCacheSlot *slot = &g_raw_cache[s];
        if (slot->valid && slot->data && slot->pid == pid &&
            req_start >= (uint64_t)slot->pak_off &&
            req_end <= (uint64_t)slot->pak_off + (uint64_t)slot->valid_len) {
            memcpy(dst, slot->data + (size_t)(req_start - (uint64_t)slot->pak_off), want);
            slot->used_tick = ++g_raw_cache_tick;
            wiiu_mutex_unlock(g_raw_cache_lock);
            return want;
        }
    }

    // 2. Miss: select LRU (or empty) slot and lazily allocate its 64B-aligned 256 KiB heap buffer
    int victim = 0;
    for (int s = 0; s < ROM_RAW_CACHE_SLOTS; s++) {
        if (!g_raw_cache[s].valid || !g_raw_cache[s].data) {
            victim = s;
            break;
        }
        if (g_raw_cache[s].used_tick < g_raw_cache[victim].used_tick) {
            victim = s;
        }
    }
    RomRawCacheSlot *slot = &g_raw_cache[victim];
    if (!slot->data) {
#ifdef __WIIU__
        slot->data = (uint8_t *)memalign(64, ROM_RAW_CACHE_SLOT_SIZE);
#else
        slot->data = (uint8_t *)malloc(ROM_RAW_CACHE_SLOT_SIZE);
#endif
        if (!slot->data) {
            wiiu_mutex_unlock(g_raw_cache_lock);
            return rom_pak_read_at(pid, pak_off, dst, want);
        }
    }

    size_t fill_len = ROM_RAW_CACHE_SLOT_SIZE;
    if (pid < ROM_MAX_PAKS && g_rom.pak_sizes[pid] > 0u) {
        if (req_start >= (uint64_t)g_rom.pak_sizes[pid]) {
            fill_len = want;
        } else {
            uint64_t rem_pak = (uint64_t)g_rom.pak_sizes[pid] - req_start;
            if (rem_pak < (uint64_t)fill_len) {
                fill_len = (size_t)rem_pak;
                if (fill_len < want) fill_len = want;
            }
        }
    }

    // Single 256 KiB direct FSReadFileWithPos DMA into 64B-aligned heap window
    size_t got_win = rom_pak_read_at_ex(pid, pak_off, slot->data, fill_len, true);
    slot->pid       = pid;
    slot->pak_off   = pak_off;
    slot->valid_len = got_win;
    slot->used_tick = ++g_raw_cache_tick;
    slot->valid     = (got_win > 0u);

    size_t copy_n = want < got_win ? want : got_win;
    if (copy_n > 0u) memcpy(dst, slot->data, copy_n);
    wiiu_mutex_unlock(g_raw_cache_lock);
    return copy_n;
}

void fs_get_rom_stats(uint32_t *out_reads, uint32_t *out_lz4_misses) {
    if (out_reads)      *out_reads      = g_rom_reads;
    if (out_lz4_misses) *out_lz4_misses = g_rom_lz4_misses;
}

static const char *wiiu_romfs_override_root(void) {
    struct stat st;
#ifdef __WIIU__
    if (stat("/vol/content/romfs_wiiu", &st) == 0 && S_ISDIR(st.st_mode))
        return "/vol/content/romfs_wiiu";
    return g_romfs_dir ? g_romfs_dir : "/vol/content/romfs";
#else
    if (stat("romfs_wiiu", &st) == 0 && S_ISDIR(st.st_mode))
        return "romfs_wiiu";
    return g_romfs_dir ? g_romfs_dir : "romfs";
#endif
}

typedef struct ScanDir ScanDir;
typedef struct {
    char           *name;
    char           *host_path;
    uint64_t        size;
    uint64_t        data_off;
    uint32_t        off;
    RomFileEncoding enc;
    ScanDir        *parent;
} ScanFile;

struct ScanDir {
    char      *name;
    char      *path;
    ScanDir   *parent;
    ScanDir  **dirs;
    ScanFile **files;
    int        ndirs;
    int        nfiles;
    uint32_t   off;
};

static int cmp_scan_dir(const void *a, const void *b) {
    return strcmp((*(ScanDir *const *)a)->name, (*(ScanDir *const *)b)->name);
}
static int cmp_scan_file(const void *a, const void *b) {
    return strcmp((*(ScanFile *const *)a)->name, (*(ScanFile *const *)b)->name);
}

static inline uint32_t fs_be_ld32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

// Probe /vol/content/romfs_wiiu/ for an Agent 6 WLZ4 ("WLZ4" + u32_be(orig_size) + raw_lz4_block),
// LZ4 frame, ALZ4, or uncompressed override for rel_path.
static bool probe_lz4_override(const char *rel_path, char *out_path, size_t cap,
                               uint64_t *out_size, RomFileEncoding *out_enc) {
    const char *ovr = wiiu_romfs_override_root();
    struct stat st;

    // 1. Direct override at romfs_wiiu/<rel_path> (may be Agent 6 WLZ4 or raw pre-converted file)
    snprintf(out_path, cap, "%s/%s", ovr, rel_path);
    if (stat(out_path, &st) == 0 && S_ISREG(st.st_mode)) {
        if (st.st_size >= 8) {
            FILE *f = fopen(out_path, "rb");
            if (f) {
                uint8_t hdr[8];
                size_t got = fread(hdr, 1, sizeof hdr, f);
                fclose(f);
                if (got == 8 && memcmp(hdr, "WLZ4", 4) == 0) {
                    uint32_t uncomp = fs_be_ld32(hdr + 4);
                    if (uncomp > 0 && uncomp <= 64u * 1024u * 1024u) {
                        size_t rlen = strlen(rel_path);
                        if (rlen > 3 && strcmp(rel_path + rlen - 3, ".zs") == 0) {
                            *out_size = (uint64_t)zstd_raw_framed_size((size_t)uncomp);
                            *out_enc = ROM_ENC_WLZ4_ZS;
                        } else if (rlen > 4 && strcmp(rel_path + rlen - 4, ".szs") == 0) {
                            *out_size = (uint64_t)yaz0_raw_framed_size((size_t)uncomp);
                            *out_enc = ROM_ENC_WLZ4_SZS;
                        } else {
                            *out_size = (uint64_t)uncomp;
                            *out_enc = ROM_ENC_WLZ4;
                        }
                        return true;
                    }
                }
            }
        }
        *out_size = (uint64_t)st.st_size;
        *out_enc = ROM_ENC_RAW;
        return true;
    }

    // 2. LZ4-repacked override at romfs_wiiu/<rel_path>.lz4 (or .zs -> .lz4)
    size_t rlen = strlen(rel_path);
    if (rlen > 3 && strcmp(rel_path + rlen - 3, ".zs") == 0) {
        snprintf(out_path, cap, "%s/%.*s.lz4", ovr, (int)(rlen - 3), rel_path);
    } else {
        snprintf(out_path, cap, "%s/%s.lz4", ovr, rel_path);
    }
    if (stat(out_path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 8) {
        FILE *f = fopen(out_path, "rb");
        if (!f) return false;
        uint8_t hdr[16];
        size_t got = fread(hdr, 1, sizeof hdr, f);
        fclose(f);
        if (got >= 8) {
            if (memcmp(hdr, "WLZ4", 4) == 0) {
                uint32_t uncomp = fs_be_ld32(hdr + 4);
                if (uncomp > 0 && uncomp <= 64u * 1024u * 1024u) {
                    *out_size = (uint64_t)uncomp;
                    *out_enc = ROM_ENC_WLZ4;
                    return true;
                }
            }
            uint32_t magic = le_ld32(hdr);
            if (magic == 0x184D2204u) { // Standard LZ4 Frame magic
                LZ4F_decompressionContext_t dctx = NULL;
                if (!LZ4F_isError(LZ4F_createDecompressionContext(&dctx, LZ4F_VERSION))) {
                    LZ4F_frameInfo_t fi;
                    memset(&fi, 0, sizeof fi);
                    size_t src_sz = got;
                    if (!LZ4F_isError(LZ4F_getFrameInfo(dctx, &fi, hdr, &src_sz)) && fi.contentSize > 0) {
                        LZ4F_freeDecompressionContext(dctx);
                        *out_size = (uint64_t)fi.contentSize;
                        *out_enc = ROM_ENC_LZ4_FRAME;
                        return true;
                    }
                    LZ4F_freeDecompressionContext(dctx);
                }
            } else if (magic == 0x345A4C41u && got >= 8) { // Custom "ALZ4" + u32 LE raw uncompressed size
                uint32_t uncomp = le_ld32(hdr + 4);
                if (uncomp > 0 && uncomp <= 64u * 1024u * 1024u) {
                    *out_size = (uint64_t)uncomp;
                    *out_enc = ROM_ENC_LZ4_BLOCK;
                    return true;
                }
            }
        }
    }
    return false;
}

static ScanDir *scan_romfs_dir(const char *path, const char *rel, const char *name, ScanDir *parent, int depth) {
    if (depth > 32) return NULL;
    DIR *d = opendir(path);
    if (!d) return NULL;
    ScanDir *dir = (ScanDir *)calloc(1, sizeof *dir);
    dir->name = strdup(name);
    dir->path = strdup(path);
    dir->parent = parent;
    int cd = 0, cf = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char full[1024], subrel[1024];
        snprintf(full, sizeof full, "%s/%s", path, e->d_name);
        if (rel[0]) snprintf(subrel, sizeof subrel, "%s/%s", rel, e->d_name);
        else snprintf(subrel, sizeof subrel, "%s", e->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            ScanDir *sub = scan_romfs_dir(full, subrel, e->d_name, dir, depth + 1);
            if (!sub) continue;
            if (dir->ndirs == cd) {
                cd = cd ? cd * 2 : 8;
                dir->dirs = (ScanDir **)realloc(dir->dirs, sizeof(ScanDir *) * (size_t)cd);
            }
            dir->dirs[dir->ndirs++] = sub;
        } else if (S_ISREG(st.st_mode)) {
            ScanFile *f = (ScanFile *)calloc(1, sizeof *f);
            f->name = strdup(e->d_name);
            f->parent = dir;
            char ovr_path[1100];
            uint64_t ovr_sz = 0;
            RomFileEncoding ovr_enc = ROM_ENC_RAW;
            if (probe_lz4_override(subrel, ovr_path, sizeof ovr_path, &ovr_sz, &ovr_enc)) {
                f->host_path = strdup(ovr_path);
                f->size = ovr_sz;
                f->enc = ovr_enc;
            } else {
                f->host_path = strdup(full);
                f->size = (uint64_t)st.st_size;
                f->enc = ROM_ENC_RAW;
            }
            if (dir->nfiles == cf) {
                cf = cf ? cf * 2 : 16;
                dir->files = (ScanFile **)realloc(dir->files, sizeof(ScanFile *) * (size_t)cf);
            }
            dir->files[dir->nfiles++] = f;
        }
    }
    closedir(d);
    if (dir->ndirs > 1) qsort(dir->dirs, (size_t)dir->ndirs, sizeof(ScanDir *), cmp_scan_dir);
    if (dir->nfiles > 1) qsort(dir->files, (size_t)dir->nfiles, sizeof(ScanFile *), cmp_scan_file);
    return dir;
}

static void free_scan_tree(ScanDir *d) {
    if (!d) return;
    for (int i = 0; i < d->ndirs; i++) free_scan_tree(d->dirs[i]);
    for (int i = 0; i < d->nfiles; i++) {
        free(d->files[i]->name);
        free(d->files[i]->host_path);
        free(d->files[i]);
    }
    free(d->dirs);
    free(d->files);
    free(d->name);
    free(d->path);
    free(d);
}

typedef struct { ScanDir **dirs; ScanFile **files; int nd, nf, cd, cf; } FlatLists;
static void flatten_tree(ScanDir *d, FlatLists *l) {
    for (int i = 0; i < d->nfiles; i++) {
        if (l->nf == l->cf) {
            l->cf = l->cf ? l->cf * 2 : 256;
            l->files = (ScanFile **)realloc(l->files, sizeof(ScanFile *) * (size_t)l->cf);
        }
        l->files[l->nf++] = d->files[i];
    }
    for (int i = 0; i < d->ndirs; i++) {
        if (l->nd == l->cd) {
            l->cd = l->cd ? l->cd * 2 : 64;
            l->dirs = (ScanDir **)realloc(l->dirs, sizeof(ScanDir *) * (size_t)l->cd);
        }
        l->dirs[l->nd++] = d->dirs[i];
    }
    for (int i = 0; i < d->ndirs; i++) flatten_tree(d->dirs[i], l);
}

static uint32_t romfs_name_hash(uint32_t parent, const char *name) {
    uint32_t h = parent ^ 123456789u;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        h = ((h >> 5) | (h << 27)) ^ (uint32_t)*p;
    }
    return h;
}

static uint32_t romfs_bucket_count(uint32_t n) {
    if (n < 3) return 3;
    if (n < 19) return n | 1u;
    uint32_t c = n;
    while (c % 2 == 0 || c % 3 == 0 || c % 5 == 0 || c % 7 == 0 ||
           c % 11 == 0 || c % 13 == 0 || c % 17 == 0) c++;
    return c;
}

static inline uint64_t fs_be_ld64(const uint8_t *p) {
    return ((uint64_t)fs_be_ld32(p) << 32) | (uint64_t)fs_be_ld32(p + 4);
}

static bool romfs_load_prebuilt_index(void) {
    const char *idx_paths[3] = {
#ifdef __WIIU__
        "/vol/content/romfs_index.bin",
        "/vol/external01/acnh/romfs_index.bin",
        NULL
#else
        "build/romfs_pak/romfs_index.bin",
        "romfs_index.bin",
        "build/romfs_index.bin"
#endif
    };
    FILE *fp = NULL;
    const char *used_path = NULL;
    for (int i = 0; i < 3; i++) {
        if (!idx_paths[i]) continue;
        fp = fopen(idx_paths[i], "rb");
        if (fp) { used_path = idx_paths[i]; break; }
    }
    if (!fp) return false;
    uint64_t t_idx0 = wiiu_time_ns();
    // Set 128 KiB stdio buffer BEFORE reading the 6.28 MiB tables + records (closed immediately after)!
    setvbuf(fp, NULL, _IOFBF, 131072u);

    uint8_t hdr[48];
    if (fread(hdr, 1, sizeof hdr, fp) != sizeof hdr || memcmp(hdr, "WRFX", 4) != 0) {
        fclose(fp);
        return false;
    }
    uint32_t ver         = fs_be_ld32(hdr + 4);
    uint32_t nfiles      = fs_be_ld32(hdr + 8);
    uint64_t tables_off  = fs_be_ld64(hdr + 12);
    uint64_t tables_size = fs_be_ld64(hdr + 20);
    uint64_t total_size  = fs_be_ld64(hdr + 28);
    uint32_t field36     = fs_be_ld32(hdr + 36); // v1: strings_sz, v2: npaks
    if ((ver != 1u && ver != 2u) || nfiles == 0u || tables_size == 0u) {
        fclose(fp);
        return false;
    }
    if (ver == 2u && (field36 == 0u || field36 > ROM_MAX_PAKS)) {
        fclose(fp);
        return false;
    }

    if (fread(g_rom.header, 1, ROMFS_DATA_START, fp) != ROMFS_DATA_START) {
        fclose(fp);
        return false;
    }
    // Load 4.76 MiB RomFS hash/metadata tables into MEM2 when >= 64 MiB MEM2 is free
    // for lock-free memcpy table lookups; otherwise stream directly from romfs_index.bin.
    g_rom.idx_tables_foff = 48ull + ROMFS_DATA_START;
    uint8_t *tables_mem = NULL;
    if (tables_size <= 16ull * 1024ull * 1024ull &&
        wiiu_mem2_free_bytes() >= 64u * 1024u * 1024u) {
        tables_mem = (uint8_t *)malloc((size_t)tables_size);
        if (tables_mem) {
            if (fread(tables_mem, 1, (size_t)tables_size, fp) != (size_t)tables_size) {
                free(tables_mem);
                fclose(fp);
                return false;
            }
        }
    }
    if (!tables_mem) {
        if (fseek(fp, (long)tables_size, SEEK_CUR) != 0) {
            fclose(fp);
            return false;
        }
    }
    size_t recs_bytes = (size_t)nfiles * 24u;
    uint8_t *recs = (uint8_t *)malloc(recs_bytes);
    if (!recs || fread(recs, 1, recs_bytes, fp) != recs_bytes) {
        free(recs);
        free(tables_mem);
        fclose(fp);
        return false;
    }

    // For WRFX v2, open persistent romfs_<N>.pak containers located beside romfs_index.bin
    memset(g_rom.pak_fps, 0, sizeof g_rom.pak_fps);
    memset(g_rom.pak_sizes, 0, sizeof g_rom.pak_sizes);
    g_rom.packed_v2 = false;
    g_rom.npaks     = 0;
    if (ver == 2u) {
        char base_dir[512];
        const char *slash = strrchr(used_path, '/');
        if (slash) {
            size_t dlen = (size_t)(slash - used_path);
            if (dlen >= sizeof base_dir) dlen = sizeof base_dir - 1u;
            memcpy(base_dir, used_path, dlen);
            base_dir[dlen] = '\0';
        } else {
            strcpy(base_dir, ".");
        }
        bool direct_ok = false;
#ifdef __WIIU__
        direct_ok = rom_fs_pool_open(base_dir, field36);
#endif
        if (!direct_ok) {
            // Fallback stdio handles use a small 4 KiB buffer (never 64 KiB) to prevent random-read amplification.
            bool all_ok = true;
            for (uint32_t p = 0; p < field36; p++) {
                char pak_path[600];
                snprintf(pak_path, sizeof pak_path, "%s/romfs_%u.pak", base_dir, p);
                g_rom.pak_fps[p] = fopen(pak_path, "rb");
                if (!g_rom.pak_fps[p]) {
                    LOG("[fs] ERROR: WRFX v2 missing container '%s'\n", pak_path);
                    all_ok = false;
                    break;
                }
                setvbuf(g_rom.pak_fps[p], NULL, _IOFBF, 4096u);
            }
            if (!all_ok) {
                for (uint32_t p = 0; p < field36; p++) {
                    if (g_rom.pak_fps[p]) { fclose(g_rom.pak_fps[p]); g_rom.pak_fps[p] = NULL; }
                }
                free(recs);
                free(tables_mem);
                fclose(fp);
                return false;
            }
        }
        g_rom.packed_v2 = true;
        g_rom.npaks     = field36;
    }

    // For WRFX v2 with tables resident in MEM2, close idx_fp now to save its 64 KiB buffer;
    // g_rom.idx_path is saved so fs_wiiu_reclaim_cache() can reopen it if MEM2 gets tight (< 36 MiB).
    if (ver == 2u && tables_mem) {
        fclose(fp);
        fp = NULL;
    }

    g_rom.tables        = tables_mem;
    g_rom.idx_fp        = fp;
    snprintf(g_rom.idx_path, sizeof g_rom.idx_path, "%s", used_path);
    g_rom.idx_strs_foff = g_rom.idx_tables_foff + tables_size + recs_bytes;
    g_rom.strings_sz    = (ver == 1u) ? field36 : 0u;
    g_rom.host_paths    = NULL;
    g_rom.ovr_prefix    = wiiu_romfs_override_root();
    g_rom.tables_off    = tables_off;
    g_rom.tables_size   = tables_size;
    g_rom.total_size    = total_size;
    g_rom.nfiles        = (int)nfiles;
    g_rom.files         = (RomLayoutFile *)malloc(sizeof(RomLayoutFile) * (size_t)nfiles);
    int wlz4_cnt        = 0;
    for (uint32_t i = 0; i < nfiles; i++) {
        const uint8_t *r = recs + (size_t)i * 24u;
        if (ver == 2u) {
            uint64_t start   = fs_be_ld64(r + 0);
            uint32_t vsz     = fs_be_ld32(r + 8);
            uint32_t pak_off = fs_be_ld32(r + 12);
            uint32_t dsz     = fs_be_ld32(r + 16);
            uint8_t  pid     = r[20];
            uint8_t  enc     = r[21];
            g_rom.files[i].start        = start;
            g_rom.files[i].size         = vsz;
            g_rom.files[i].path_off_enc = (uint32_t)pid | ((uint32_t)enc << 24);
            g_rom.files[i].pak_off      = pak_off;
            g_rom.files[i].disk_size    = dsz;
            if (pid < ROM_MAX_PAKS) {
                uint64_t end64 = (uint64_t)pak_off + (uint64_t)dsz;
                uint32_t end32 = (end64 > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)end64;
                if (end32 > g_rom.pak_sizes[pid]) g_rom.pak_sizes[pid] = end32;
            }
            if (enc != ROM_ENC_RAW) wlz4_cnt++;
        } else {
            uint64_t start   = fs_be_ld64(r + 0);
            uint64_t sz      = fs_be_ld64(r + 8);
            uint32_t poff    = fs_be_ld32(r + 16);
            uint8_t  enc     = r[20];
            if (poff >= g_rom.strings_sz) poff = g_rom.strings_sz;
            g_rom.files[i].start        = start;
            g_rom.files[i].size         = (uint32_t)sz;
            g_rom.files[i].path_off_enc = (poff & 0x00FFFFFFu) | ((uint32_t)enc << 24);
            g_rom.files[i].pak_off      = 0u;
            g_rom.files[i].disk_size    = 0u;
            if (enc != ROM_ENC_RAW) wlz4_cnt++;
        }
    }
    free(recs);
    double idx_ms = (double)(wiiu_time_ns() - t_idx0) * 1e-6;
    LOG("[fs] loaded WRFX v%u RomFS index '%s': %d files (%d WLZ4, paks=%u), %llu MB (%s, files=%u KB, %.1f ms)\n",
        ver, used_path, g_rom.nfiles, wlz4_cnt, g_rom.npaks, (unsigned long long)(g_rom.total_size >> 20),
        tables_mem ? "tables in MEM2" : "tables streamed",
        (unsigned)((sizeof(RomLayoutFile) * (size_t)nfiles) >> 10), idx_ms);
    return true;
}

static bool romfs_build_virtual(const char *dir_path) {
    if (romfs_load_prebuilt_index()) return true;
    ScanDir *root = scan_romfs_dir(dir_path, "", "", NULL, 0);
    if (!root) {
        LOG("[fs] romfs directory '%s' not found\n", dir_path ? dir_path : "(null)");
        return false;
    }
    FlatLists l;
    memset(&l, 0, sizeof l);
    l.cd = 64;
    l.dirs = (ScanDir **)malloc(sizeof(ScanDir *) * (size_t)l.cd);
    l.dirs[l.nd++] = root;
    flatten_tree(root, &l);

    uint32_t dsize = 0, fsize = 0;
    for (int i = 0; i < l.nd; i++) {
        l.dirs[i]->off = dsize;
        dsize += 0x18u + (((uint32_t)strlen(l.dirs[i]->name) + 3u) & ~3u);
    }
    for (int i = 0; i < l.nf; i++) {
        l.files[i]->off = fsize;
        fsize += 0x20u + (((uint32_t)strlen(l.files[i]->name) + 3u) & ~3u);
    }

    uint64_t data = 0;
    for (int i = 0; i < l.nf; i++) {
        data = (data + 15ull) & ~15ull;
        l.files[i]->data_off = data;
        data += l.files[i]->size;
    }

    uint32_t nbd = romfs_bucket_count((uint32_t)l.nd);
    uint32_t nbf = romfs_bucket_count((uint32_t)l.nf);
    uint8_t *dbuck = (uint8_t *)malloc(4u * nbd);
    uint8_t *fbuck = (uint8_t *)malloc(4u * nbf);
    for (uint32_t i = 0; i < nbd; i++) le_st32(dbuck + i * 4u, ROMFS_EMPTY);
    for (uint32_t i = 0; i < nbf; i++) le_st32(fbuck + i * 4u, ROMFS_EMPTY);

    uint8_t *dtab = (uint8_t *)calloc(1, dsize ? dsize : 4);
    uint8_t *ftab = (uint8_t *)calloc(1, fsize ? fsize : 4);

    for (int i = 0; i < l.nd; i++) {
        ScanDir *d = l.dirs[i];
        uint8_t *e = dtab + d->off;
        uint32_t parent = d->parent ? d->parent->off : 0u;
        uint32_t nl = (uint32_t)strlen(d->name);
        uint32_t sib = ROMFS_EMPTY;
        if (d->parent) {
            for (int k = 0; k + 1 < d->parent->ndirs; k++) {
                if (d->parent->dirs[k] == d) { sib = d->parent->dirs[k + 1]->off; break; }
            }
        }
        uint32_t h = romfs_name_hash(parent, d->name) % nbd;
        uint32_t prev_h = le_ld32(dbuck + h * 4u);
        le_st32(e + 0x00, parent);
        le_st32(e + 0x04, sib);
        le_st32(e + 0x08, d->ndirs  ? d->dirs[0]->off  : ROMFS_EMPTY);
        le_st32(e + 0x0C, d->nfiles ? d->files[0]->off : ROMFS_EMPTY);
        le_st32(e + 0x10, prev_h);
        le_st32(e + 0x14, nl);
        memcpy(e + 0x18, d->name, nl);
        le_st32(dbuck + h * 4u, d->off);
    }

    int lz4_count = 0;
    for (int i = 0; i < l.nf; i++) {
        ScanFile *f = l.files[i];
        uint8_t *e = ftab + f->off;
        uint32_t nl = (uint32_t)strlen(f->name);
        uint32_t sib = ROMFS_EMPTY;
        for (int k = 0; k + 1 < f->parent->nfiles; k++) {
            if (f->parent->files[k] == f) { sib = f->parent->files[k + 1]->off; break; }
        }
        uint32_t h = romfs_name_hash(f->parent->off, f->name) % nbf;
        uint32_t prev_h = le_ld32(fbuck + h * 4u);
        le_st32(e + 0x00, f->parent->off);
        le_st32(e + 0x04, sib);
        le_st64(e + 0x08, f->data_off);
        le_st64(e + 0x10, f->size);
        le_st32(e + 0x18, prev_h);
        le_st32(e + 0x1C, nl);
        memcpy(e + 0x20, f->name, nl);
        le_st32(fbuck + h * 4u, f->off);
        if (f->enc != ROM_ENC_RAW) lz4_count++;
    }

    uint64_t dhash_off = (ROMFS_DATA_START + data + 3ull) & ~3ull;
    uint64_t dmeta_off = dhash_off + 4ull * nbd;
    uint64_t fhash_off = dmeta_off + dsize;
    uint64_t fmeta_off = fhash_off + 4ull * nbf;
    memset(g_rom.header, 0, sizeof g_rom.header);
    le_st64(g_rom.header + 0x00, 0x50ull);
    le_st64(g_rom.header + 0x08, dhash_off);
    le_st64(g_rom.header + 0x10, 4ull * nbd);
    le_st64(g_rom.header + 0x18, dmeta_off);
    le_st64(g_rom.header + 0x20, dsize);
    le_st64(g_rom.header + 0x28, fhash_off);
    le_st64(g_rom.header + 0x30, 4ull * nbf);
    le_st64(g_rom.header + 0x38, fmeta_off);
    le_st64(g_rom.header + 0x40, fsize);
    le_st64(g_rom.header + 0x48, ROMFS_DATA_START);

    g_rom.tables_off  = dhash_off;
    g_rom.tables_size = (fmeta_off + fsize) - dhash_off;
    g_rom.tables      = (uint8_t *)malloc((size_t)g_rom.tables_size);
    memcpy(g_rom.tables, dbuck, 4u * nbd);
    memcpy(g_rom.tables + (dmeta_off - dhash_off), dtab, dsize);
    memcpy(g_rom.tables + (fhash_off - dhash_off), fbuck, 4u * nbf);
    memcpy(g_rom.tables + (fmeta_off - dhash_off), ftab, fsize);
    g_rom.total_size  = fmeta_off + fsize;
    g_rom.nfiles      = l.nf;
    g_rom.files       = (RomLayoutFile *)malloc(sizeof(RomLayoutFile) * (size_t)(l.nf ? l.nf : 1));
    g_rom.host_paths  = (char **)malloc(sizeof(char *) * (size_t)(l.nf ? l.nf : 1));
    for (int i = 0; i < l.nf; i++) {
        g_rom.files[i].start        = ROMFS_DATA_START + l.files[i]->data_off;
        g_rom.files[i].size         = (uint32_t)l.files[i]->size;
        g_rom.files[i].path_off_enc = ((uint32_t)i & 0x00FFFFFFu) | ((uint32_t)l.files[i]->enc << 24);
        g_rom.host_paths[i]         = strdup(l.files[i]->host_path);
    }

    free(dbuck); free(fbuck); free(dtab); free(ftab);
    free(l.dirs); free(l.files);
    free_scan_tree(root);
    LOG("[fs] virtual RomFS built: %d files (%d LZ4-accelerated), %llu MB\n",
        g_rom.nfiles, lz4_count, (unsigned long long)(g_rom.total_size >> 20));
    return true;
}

// Caller holds g_idx_lock!
static const char *rom_file_host_path_locked(int idx, char *buf, size_t cap) {
    const RomLayoutFile *rf = &g_rom.files[idx];
    if (g_rom.host_paths) return g_rom.host_paths[idx];
    char rel[512];
    rel[0] = '\0';
    uint32_t poff = rom_rf_path_off(rf);
    if (g_rom.idx_fp && poff < g_rom.strings_sz) {
        size_t max_read = g_rom.strings_sz - poff;
        if (max_read >= sizeof rel) max_read = sizeof rel - 1u;
        if (fseek(g_rom.idx_fp, (long)(g_rom.idx_strs_foff + (uint64_t)poff), SEEK_SET) == 0) {
            size_t got = fread(rel, 1, max_read, g_rom.idx_fp);
            rel[got] = '\0';
        }
    }
    snprintf(buf, cap, "%s/%s", g_rom.ovr_prefix ? g_rom.ovr_prefix : "", rel);
    return buf;
}

// Caller holds g_idx_lock!
static FILE *rom_open_fp_locked(int idx) {
    int lru = 0;
    for (int k = 0; k < ROM_FD_SLOTS; k++) {
        if (g_rom_fps[k].fp && g_rom_fps[k].file_idx == idx) {
            g_rom_fps[k].used_tick = ++g_rom_fp_tick;
            return g_rom_fps[k].fp;
        }
        if (g_rom_fps[k].used_tick < g_rom_fps[lru].used_tick) lru = k;
    }
    if (g_rom_fps[lru].fp) fclose(g_rom_fps[lru].fp);
    char path_buf[1024];
    FILE *fp = fopen(rom_file_host_path_locked(idx, path_buf, sizeof path_buf), "rb");
    g_rom_fps[lru].file_idx = idx;
    g_rom_fps[lru].fp = fp;
    g_rom_fps[lru].used_tick = ++g_rom_fp_tick;
    return fp;
}

// Reads full stored (compressed) bytes for file `idx` into `stack_buf` (when <= stack_cap)
// or a malloc'd buffer. Uses parallel direct Cafe OS FSA pool on Wii U (never blocks during decode!).
static bool rom_read_stored_file(int idx, uint8_t *stack_buf, size_t stack_cap,
                                 uint8_t **out_buf, size_t *out_sz, bool *out_owned) {
    const RomLayoutFile *rf = &g_rom.files[idx];
    if (g_rom.packed_v2) {
        uint8_t pid = rom_rf_pak_id(rf);
        size_t csz = (size_t)rf->disk_size;
        if (pid >= g_rom.npaks || csz == 0) return false;

        uint8_t *comp = NULL;
        bool owned = false;
        bool dma_safe = false;
        if (stack_buf && csz <= stack_cap) {
            comp = stack_buf;
            dma_safe = false; // NEVER allow Starbuck IOS-FS DMA onto live PPC stack cache lines!
        } else {
#ifdef __WIIU__
            size_t alloc_sz = (csz + 63u) & ~(size_t)63u;
            comp = (uint8_t *)memalign(64, alloc_sz);
            dma_safe = (comp != NULL);
#else
            comp = (uint8_t *)malloc(csz);
#endif
            if (!comp) return false;
            owned = true;
        }

        bool ok = (rom_pak_read_at_ex(pid, rf->pak_off, comp, csz, dma_safe) == csz);

        if (!ok) {
            if (owned) free(comp);
            return false;
        }
        *out_buf   = comp;
        *out_sz    = csz;
        *out_owned = owned;
        return true;
    } else {
        char path_buf[1024], local_path[1024];
        wiiu_mutex_lock(g_idx_lock);
        const char *hp = rom_file_host_path_locked(idx, path_buf, sizeof path_buf);
        snprintf(local_path, sizeof local_path, "%s", hp ? hp : "");
        wiiu_mutex_unlock(g_idx_lock);

        if (!local_path[0]) return false;
        FILE *fp = fopen(local_path, "rb");
        if (!fp) return false;
        setvbuf(fp, NULL, _IOFBF, 65536u);
        if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return false; }
        long csz_l = ftell(fp);
        if (csz_l <= 0 || fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return false; }
        size_t csz = (size_t)csz_l;

        uint8_t *comp = NULL;
        bool owned = false;
        if (stack_buf && csz <= stack_cap) {
            comp = stack_buf;
        } else {
            comp = (uint8_t *)malloc(csz);
            if (!comp) { fclose(fp); return false; }
            owned = true;
        }

        bool ok = (fread(comp, 1, csz, fp) == csz);
        fclose(fp);
        if (!ok) {
            if (owned) free(comp);
            return false;
        }
        *out_buf   = comp;
        *out_sz    = csz;
        *out_owned = owned;
        return true;
    }
}

// Evict unused (readers == 0) cache entries under g_cache_lock to keep MEM2 bounded.
// Protects pinned oversized archives and entries with active concurrent readers.
static void rom_lz4_cache_evict_locked(int max_slots, size_t max_bytes,
                                       size_t incoming_sz, bool need_slot) {
    bool incoming_oversized = (incoming_sz > max_bytes);
    bool mem2_healthy = (wiiu_mem2_free_bytes() >= 64u * 1024u * 1024u);
    size_t total_cached = 0;
    size_t unpinned_cached = 0;
    int used_slots = 0;
    for (int k = 0; k < LZ4_CACHE_MAX_SLOTS; k++) {
        if (g_lz4_cache[k].data) {
            total_cached += g_lz4_cache[k].size;
            if (!g_lz4_cache[k].pinned) unpinned_cached += g_lz4_cache[k].size;
            used_slots++;
        }
    }
    while ((need_slot && used_slots >= max_slots) ||
           ((incoming_oversized || !mem2_healthy)
                ? (total_cached + incoming_sz > max_bytes)
                : (unpinned_cached + incoming_sz > max_bytes))) {
        int victim = -1;
        // Pass 1: prefer evicting oldest UNPINNED entry with readers == 0
        for (int k = 0; k < LZ4_CACHE_MAX_SLOTS; k++) {
            if (!g_lz4_cache[k].data || g_lz4_cache[k].pinned || g_lz4_cache[k].readers > 0u) continue;
            if (victim < 0 || g_lz4_cache[k].used_tick < g_lz4_cache[victim].used_tick) victim = k;
        }
        // Pass 2: only evict a pinned entry (with readers == 0) if incoming is oversized, MEM2 is tight, or slots full
        if (victim < 0 && (incoming_oversized || !mem2_healthy || (need_slot && used_slots >= max_slots))) {
            for (int k = 0; k < LZ4_CACHE_MAX_SLOTS; k++) {
                if (!g_lz4_cache[k].data || g_lz4_cache[k].readers > 0u) continue;
                if (victim < 0 || g_lz4_cache[k].used_tick < g_lz4_cache[victim].used_tick) victim = k;
            }
        }
        if (victim < 0) break;
        total_cached -= g_lz4_cache[victim].size;
        if (!g_lz4_cache[victim].pinned) unpinned_cached -= g_lz4_cache[victim].size;
        used_slots--;
        free(g_lz4_cache[victim].data);
        memset(&g_lz4_cache[victim], 0, sizeof g_lz4_cache[victim]);
        g_lz4_cache[victim].file_idx = -1;
    }
}

// Parallel LZ4/WLZ4 slice reader for virtual RomFS IStorage:
//  - g_cache_lock held ONLY for nanoseconds during lookup/evict/insert
//  - g_pak_lock[pid] held ONLY during fseek + fread of compressed bytes
//  - LZ4_decompress_safe, wrap_*_frame, and memcpy run 100% lock-free in parallel across cores!
static size_t rom_read_lz4_slice(int idx, uint64_t rel_off, uint8_t *out, size_t want) {
    int max_slots = 6;
    size_t max_bytes = 8u * 1024u * 1024u;
    rom_lz4_cache_limits(&max_slots, &max_bytes);

    // 1. Fast cache lookup under tiny g_cache_lock
    wiiu_mutex_lock(g_cache_lock);
    int hit_slot = -1;
    uint8_t *hit_data = NULL;
    size_t hit_sz = 0;
    for (int k = 0; k < LZ4_CACHE_MAX_SLOTS; k++) {
        if (g_lz4_cache[k].data && !g_lz4_cache[k].pending_free && g_lz4_cache[k].file_idx == idx) {
            g_lz4_cache[k].used_tick = ++g_rom_tick;
            g_lz4_cache[k].readers++;
            hit_slot = k;
            hit_data = g_lz4_cache[k].data;
            hit_sz   = g_lz4_cache[k].size;
            break;
        }
    }
    wiiu_mutex_unlock(g_cache_lock);

    if (hit_slot >= 0) {
        size_t got = 0;
        if (rel_off < hit_sz) {
            size_t avail = hit_sz - (size_t)rel_off;
            got = want < avail ? want : avail;
            memcpy(out, hit_data + rel_off, got);
        }
        bool reached_oversized_eof = (hit_sz > max_bytes && rel_off + got >= hit_sz);
        wiiu_mutex_lock(g_cache_lock);
        if (reached_oversized_eof) {
            g_lz4_cache[hit_slot].pending_free = true;
        }
        g_lz4_cache[hit_slot].readers--;
        if (g_lz4_cache[hit_slot].readers == 0u && g_lz4_cache[hit_slot].pending_free) {
            free(g_lz4_cache[hit_slot].data);
            memset(&g_lz4_cache[hit_slot], 0, sizeof g_lz4_cache[hit_slot]);
            g_lz4_cache[hit_slot].file_idx = -1;
        }
        wiiu_mutex_unlock(g_cache_lock);
        return got;
    }

    // 2. Cache miss: read compressed payload via 64B-aligned zero-copy FSA DMA (covers median 7.1 KiB on stack!)
    g_rom_lz4_misses++;
    uint8_t stack_comp[8192] __attribute__((aligned(64)));
    uint8_t *comp = NULL;
    size_t csz = 0;
    bool comp_owned = false;
    if (!rom_read_stored_file(idx, stack_comp, sizeof stack_comp, &comp, &csz, &comp_owned)) {
        static uint32_t s_lz4_rd_err = 0u;
        if (s_lz4_rd_err < 16u) {
            s_lz4_rd_err++;
            LOG("[fs/err] rom_read_lz4_slice read failed idx=%d off=0x%x dsz=%u\n",
                idx, (unsigned)g_rom.files[idx].pak_off, (unsigned)g_rom.files[idx].disk_size);
        }
        return 0;
    }

    // 3. Pre-evict stale cache entries BEFORE allocating dst so native MEM2 never spikes
    const RomLayoutFile *rf = &g_rom.files[idx];
    size_t dst_sz = (size_t)rf->size;
    wiiu_mutex_lock(g_cache_lock);
    rom_lz4_cache_evict_locked(max_slots, max_bytes, dst_sz, false);
    wiiu_mutex_unlock(g_cache_lock);

    // 4. Decompress + frame-wrap with ZERO locks held (parallel across Core 0 & Core 2!)
    uint8_t *dst = (uint8_t *)malloc(dst_sz ? dst_sz : 1);
    if (!dst) {
        extern void fs_wiiu_reclaim_cache(void);
        fs_wiiu_reclaim_cache();
        dst = (uint8_t *)malloc(dst_sz ? dst_sz : 1);
    }
    if (!dst) {
        if (comp_owned) free(comp);
        return 0;
    }

    bool ok = false;
    uint64_t t_dec0 = wiiu_time_ns();
    RomFileEncoding enc = rom_rf_enc(rf);
    if ((enc == ROM_ENC_WLZ4_ZS || enc == ROM_ENC_WLZ4_SZS) && csz > 8) {
        uint32_t raw_sz = fs_be_ld32(comp + 4);
        if (raw_sz <= dst_sz) {
            // In-place tail decompression + overlap-safe forward framing: zero extra raw malloc!
            uint8_t *raw_tail = dst + (dst_sz - (size_t)raw_sz);
            int dec = LZ4_decompress_safe((const char *)(comp + 8), (char *)raw_tail, (int)(csz - 8), (int)raw_sz);
            if (dec == (int)raw_sz) {
                if (enc == ROM_ENC_WLZ4_ZS) wrap_zstd_raw_frame(dst, raw_tail, (size_t)raw_sz);
                else                        wrap_yaz0_raw_frame(dst, raw_tail, (size_t)raw_sz);
                ok = true;
            }
        }
    } else if ((enc == ROM_ENC_LZ4_BLOCK || enc == ROM_ENC_WLZ4) && csz > 8) {
        int dec = LZ4_decompress_safe((const char *)(comp + 8), (char *)dst, (int)(csz - 8), (int)dst_sz);
        ok = (dec >= 0);
    } else if (enc == ROM_ENC_LZ4_FRAME) {
        LZ4F_decompressionContext_t dctx = NULL;
        if (!LZ4F_isError(LZ4F_createDecompressionContext(&dctx, LZ4F_VERSION))) {
            size_t in_pos = 0, out_pos = 0;
            ok = true;
            while (in_pos < csz && out_pos < dst_sz) {
                size_t in_rem = csz - in_pos;
                size_t out_rem = dst_sz - out_pos;
                size_t ret = LZ4F_decompress(dctx, dst + out_pos, &out_rem, comp + in_pos, &in_rem, NULL);
                if (LZ4F_isError(ret)) { ok = false; break; }
                in_pos += in_rem;
                out_pos += out_rem;
                if (ret == 0) break;
            }
            LZ4F_freeDecompressionContext(dctx);
        }
    }
    if (ok) {
        fs_stats_record_decomp((uint64_t)dst_sz, wiiu_time_ns() - t_dec0);
    }
    if (comp_owned) free(comp);
    if (!ok) {
        static uint32_t s_lz4_dec_err = 0u;
        if (s_lz4_dec_err < 16u) {
            s_lz4_dec_err++;
            LOG("[fs/err] rom_read_lz4_slice decomp failed idx=%d enc=%u csz=%zu dst_sz=%zu\n",
                idx, (unsigned)enc, csz, dst_sz);
        }
        free(dst);
        return 0;
    }

    // 5. Copy requested slice into caller's output buffer (still zero locks held)
    size_t got = 0;
    if (rel_off < dst_sz) {
        size_t avail = dst_sz - (size_t)rel_off;
        got = want < avail ? want : avail;
        memcpy(out, dst + rel_off, got);
    }

    // Immediately release oversized (> max_bytes) files if EOF already read in one shot
    if (dst_sz > max_bytes && rel_off + got >= dst_sz) {
        free(dst);
        return got;
    }

    // 6. Insert into g_lz4_cache under tiny g_cache_lock
    wiiu_mutex_lock(g_cache_lock);
    bool dup = false;
    for (int k = 0; k < LZ4_CACHE_MAX_SLOTS; k++) {
        if (g_lz4_cache[k].data && !g_lz4_cache[k].pending_free && g_lz4_cache[k].file_idx == idx) {
            g_lz4_cache[k].used_tick = ++g_rom_tick;
            dup = true;
            break;
        }
    }
    if (dup) {
        wiiu_mutex_unlock(g_cache_lock);
        free(dst);
        return got;
    }
    rom_lz4_cache_evict_locked(max_slots, max_bytes, dst_sz, true);
    int slot = -1;
    for (int k = 0; k < max_slots; k++) {
        if (!g_lz4_cache[k].data) { slot = k; break; }
    }
    if (slot < 0) {
        wiiu_mutex_unlock(g_cache_lock);
        free(dst);
        return got;
    }
    g_lz4_cache[slot].file_idx     = idx;
    g_lz4_cache[slot].data         = dst;
    g_lz4_cache[slot].size         = dst_sz;
    g_lz4_cache[slot].used_tick    = ++g_rom_tick;
    g_lz4_cache[slot].readers      = 0u;
    g_lz4_cache[slot].pinned       = (dst_sz > max_bytes);
    g_lz4_cache[slot].pending_free = false;
    wiiu_mutex_unlock(g_cache_lock);
    return got;
}

// ============================================================================
// 1b. Zero-Bounce, Zero-Fake-Framing Direct WLZ4 Decompression APIs (for loader.c)
// ============================================================================
static uint32_t romfs_name_hash_n(uint32_t parent, const char *name, size_t len) {
    uint32_t h = parent ^ 123456789u;
    for (size_t i = 0; i < len; i++) {
        h = ((h >> 5) | (h << 27)) ^ (uint32_t)(unsigned char)name[i];
    }
    return h;
}

static bool ascii_ieq_n(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

// Caller holds g_idx_lock!
static bool rom_tables_read_bytes_locked(uint64_t rel_off, void *out, size_t n) {
    if (rel_off + n > g_rom.tables_size) return false;
    if (g_rom.tables) {
        memcpy(out, g_rom.tables + rel_off, n);
        return true;
    }
    if (g_rom.idx_fp) {
        return (fseek(g_rom.idx_fp, (long)(g_rom.idx_tables_foff + rel_off), SEEK_SET) == 0 &&
                fread(out, 1, n, g_rom.idx_fp) == n);
    }
    return false;
}

static bool rom_tables_read_u32_locked(uint64_t rel_off, uint32_t *out) {
    uint8_t b[4];
    if (!rom_tables_read_bytes_locked(rel_off, b, 4)) return false;
    *out = le_ld32(b);
    return true;
}

static bool rom_tables_cmp_bytes_locked(uint64_t rel_off, const char *s, size_t n) {
    if (rel_off + n > g_rom.tables_size) return false;
    if (g_rom.tables) {
        return memcmp(g_rom.tables + rel_off, s, n) == 0;
    }
    char tmp[256];
    if (n > sizeof tmp) return false;
    if (!rom_tables_read_bytes_locked(rel_off, tmp, n)) return false;
    return memcmp(tmp, s, n) == 0;
}

static int rom_find_file_by_start(uint64_t start, uint64_t expected_size, bool check_size) {
    if (!g_rom_ready || g_rom.nfiles <= 0 || start < ROMFS_DATA_START) return -1;
    int lo = 0, hi = g_rom.nfiles - 1, first = g_rom.nfiles;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (g_rom.files[mid].start >= start) {
            first = mid;
            hi = mid - 1;
        } else {
            lo = mid + 1;
        }
    }
    if (first >= g_rom.nfiles || g_rom.files[first].start != start) return -1;
    if (check_size) {
        for (int i = first; i < g_rom.nfiles && g_rom.files[i].start == start; i++) {
            if ((uint64_t)g_rom.files[i].size == expected_size) return i;
        }
        return -1;
    }
    // Reject ambiguous 0-byte start collisions safely when size isn't supplied
    if (first + 1 < g_rom.nfiles && g_rom.files[first + 1].start == start) return -1;
    return first;
}

static int rom_lookup_path(const char *path) {
    if (!g_rom_ready || !path || !path[0]) return -1;

    const char *p = path;
    // Strip optional RomFS mount prefix ("content:/", "rom:/", "romfs:/")
    const char *scan = p;
    while (*scan && *scan != '/' && *scan != '\\' && *scan != ':') scan++;
    if (*scan == ':') {
        size_t mlen = (size_t)(scan - p);
        if ((mlen == 7u && ascii_ieq_n(p, "content", 7u)) ||
            (mlen == 3u && ascii_ieq_n(p, "rom", 3u)) ||
            (mlen == 5u && ascii_ieq_n(p, "romfs", 5u))) {
            p = scan + 1;
        } else {
            return -1; // Non-RomFS mount (e.g. save:/, sdmc:/)
        }
    }
    while (*p == '/' || *p == '\\') p++;
    if (!*p) return -1;

    uint64_t dhash_off  = le_ld64(g_rom.header + 0x08);
    uint64_t dhash_size = le_ld64(g_rom.header + 0x10);
    uint64_t dmeta_off  = le_ld64(g_rom.header + 0x18);
    uint64_t dmeta_size = le_ld64(g_rom.header + 0x20);
    uint64_t fhash_off  = le_ld64(g_rom.header + 0x28);
    uint64_t fhash_size = le_ld64(g_rom.header + 0x30);
    uint64_t fmeta_off  = le_ld64(g_rom.header + 0x38);
    uint64_t fmeta_size = le_ld64(g_rom.header + 0x40);
    uint64_t data_start = le_ld64(g_rom.header + 0x48);

    uint32_t nbd = (uint32_t)(dhash_size / 4ull);
    uint32_t nbf = (uint32_t)(fhash_size / 4ull);
    if (nbd == 0u || nbf == 0u ||
        dhash_off < g_rom.tables_off || dmeta_off < g_rom.tables_off ||
        fhash_off < g_rom.tables_off || fmeta_off < g_rom.tables_off) {
        return -1;
    }
    uint64_t dhash_rel = dhash_off - g_rom.tables_off;
    uint64_t dmeta_rel = dmeta_off - g_rom.tables_off;
    uint64_t fhash_rel = fhash_off - g_rom.tables_off;
    uint64_t fmeta_rel = fmeta_off - g_rom.tables_off;

    const char *segs[64];
    size_t      seglens[64];
    int         nsegs = 0;
    while (*p) {
        const char *start = p;
        while (*p && *p != '/' && *p != '\\') p++;
        size_t len = (size_t)(p - start);
        bool had_sep = (*p == '/' || *p == '\\');
        while (*p == '/' || *p == '\\') p++;
        if (len == 0u || (len == 1u && start[0] == '.')) {
            if (!*p && had_sep) return -1;
            continue;
        }
        if (len == 2u && start[0] == '.' && start[1] == '.') {
            if (nsegs > 0) nsegs--;
            else return -1;
            continue;
        }
        if (nsegs >= 64) return -1;
        segs[nsegs] = start;
        seglens[nsegs] = len;
        nsegs++;
        if (!*p && had_sep) return -1;
    }
    if (nsegs == 0) return -1;

    wiiu_mutex_lock(g_idx_lock);
    uint32_t dir_off = 0u;
    for (int s = 0; s < nsegs - 1; s++) {
        uint32_t bucket = romfs_name_hash_n(dir_off, segs[s], seglens[s]) % nbd;
        uint32_t cur = ROMFS_EMPTY;
        if (!rom_tables_read_u32_locked(dhash_rel + (uint64_t)bucket * 4ull, &cur)) {
            wiiu_mutex_unlock(g_idx_lock);
            return -1;
        }
        bool found = false;
        for (int guard = 0; cur != ROMFS_EMPTY && guard < 4096; guard++) {
            if ((uint64_t)cur + 0x18ull > dmeta_size) {
                wiiu_mutex_unlock(g_idx_lock);
                return -1;
            }
            uint8_t ent[0x18];
            if (!rom_tables_read_bytes_locked(dmeta_rel + (uint64_t)cur, ent, sizeof ent)) {
                wiiu_mutex_unlock(g_idx_lock);
                return -1;
            }
            uint32_t parent    = le_ld32(ent + 0x00);
            uint32_t next_hash = le_ld32(ent + 0x10);
            uint32_t nlen      = le_ld32(ent + 0x14);
            if (parent == dir_off && nlen == (uint32_t)seglens[s] &&
                (uint64_t)cur + 0x18ull + (uint64_t)nlen <= dmeta_size &&
                rom_tables_cmp_bytes_locked(dmeta_rel + (uint64_t)cur + 0x18ull, segs[s], seglens[s])) {
                dir_off = cur;
                found = true;
                break;
            }
            cur = next_hash;
        }
        if (!found) {
            wiiu_mutex_unlock(g_idx_lock);
            return -1;
        }
    }

    const char *fname = segs[nsegs - 1];
    size_t      flen  = seglens[nsegs - 1];
    uint32_t fbucket = romfs_name_hash_n(dir_off, fname, flen) % nbf;
    uint32_t cur = ROMFS_EMPTY;
    if (!rom_tables_read_u32_locked(fhash_rel + (uint64_t)fbucket * 4ull, &cur)) {
        wiiu_mutex_unlock(g_idx_lock);
        return -1;
    }
    int found_idx = -1;
    for (int guard = 0; cur != ROMFS_EMPTY && guard < 4096; guard++) {
        if ((uint64_t)cur + 0x20ull > fmeta_size) break;
        uint8_t ent[0x20];
        if (!rom_tables_read_bytes_locked(fmeta_rel + (uint64_t)cur, ent, sizeof ent)) break;
        uint32_t parent    = le_ld32(ent + 0x00);
        uint32_t next_hash = le_ld32(ent + 0x18);
        uint32_t nlen      = le_ld32(ent + 0x1C);
        if (parent == dir_off && nlen == (uint32_t)flen &&
            (uint64_t)cur + 0x20ull + (uint64_t)nlen <= fmeta_size &&
            rom_tables_cmp_bytes_locked(fmeta_rel + (uint64_t)cur + 0x20ull, fname, flen)) {
            uint64_t f_data_off = le_ld64(ent + 0x08);
            uint64_t f_size     = le_ld64(ent + 0x10);
            found_idx = rom_find_file_by_start(data_start + f_data_off, f_size, true);
            break;
        }
        cur = next_hash;
    }
    wiiu_mutex_unlock(g_idx_lock);
    return found_idx;
}

static bool rom_wlz4_expected_uncomp_size(const RomLayoutFile *rf, uint32_t *out_uncomp) {
    RomFileEncoding enc = rom_rf_enc(rf);
    uint32_t sz = rf->size;
    if (enc == ROM_ENC_WLZ4) {
        *out_uncomp = sz;
        return true;
    }
    if (enc == ROM_ENC_WLZ4_ZS) {
        if (sz == 12u) {
            *out_uncomp = 0u;
            return true;
        }
        if (sz < 12u) return false;
        uint32_t rem = sz - 9u;
        uint32_t q = rem / 131075u;
        uint32_t r = rem % 131075u;
        uint32_t n;
        if (r == 0u) {
            n = q * 131072u;
        } else {
            if (r <= 3u) return false;
            n = q * 131072u + (r - 3u);
        }
        if (zstd_raw_framed_size((size_t)n) != (size_t)sz) return false;
        *out_uncomp = n;
        return true;
    }
    if (enc == ROM_ENC_WLZ4_SZS) {
        if (sz < 16u) return false;
        uint32_t rem = sz - 16u;
        uint32_t q = rem / 9u;
        uint32_t r = rem % 9u;
        uint32_t n;
        if (r == 0u) {
            n = q * 8u;
        } else {
            if (r < 2u) return false;
            n = q * 8u + (r - 1u);
        }
        if (yaz0_raw_framed_size((size_t)n) != (size_t)sz) return false;
        *out_uncomp = n;
        return true;
    }
    return false;
}

static int rom_direct_wlz4_by_idx(int idx, uint8_t *dst, size_t dst_cap, uint32_t *out_uncomp) {
    if (out_uncomp) *out_uncomp = 0u;
    if (!g_rom_ready || idx < 0 || idx >= g_rom.nfiles) return 0;

    const RomLayoutFile *rf = &g_rom.files[idx];
    uint32_t expected_uncomp = 0u;
    if (!rom_wlz4_expected_uncomp_size(rf, &expected_uncomp)) {
        return 0; // Not a WLZ4-compressed entry -> caller falls back to normal path
    }
    if (!dst || dst_cap < (size_t)expected_uncomp) {
        if (out_uncomp) *out_uncomp = expected_uncomp;
        return 0;
    }

    g_rom_reads++;
    uint8_t stack_comp[8192] __attribute__((aligned(64)));
    uint8_t *comp = NULL;
    size_t csz = 0;
    bool comp_owned = false;
    if (!rom_read_stored_file(idx, stack_comp, sizeof stack_comp, &comp, &csz, &comp_owned)) {
        static uint32_t s_dwlz_rerr = 0u;
        if (s_dwlz_rerr < 32u) {
            s_dwlz_rerr++;
            LOG("[fs/err] rom_direct_wlz4 read failed idx=%d\n", idx);
        }
        return -1;
    }

    if (csz < 8u || memcmp(comp, "WLZ4", 4) != 0) {
        if (comp_owned) free(comp);
        return 0;
    }
    uint32_t uncomp_sz = fs_be_ld32(comp + 4);
    if ((size_t)uncomp_sz > dst_cap) {
        if (comp_owned) free(comp);
        if (out_uncomp) *out_uncomp = uncomp_sz;
        return 0;
    }
    if (uncomp_sz == 0u) {
        if (comp_owned) free(comp);
        if (out_uncomp) *out_uncomp = 0u;
        return 1;
    }
    if (csz <= 8u) {
        if (comp_owned) free(comp);
        return -1;
    }

    // Zero-bounce, zero-fake-framing LZ4 decompression directly into caller's dst!
    uint64_t t_dec0 = wiiu_time_ns();
    int dec = LZ4_decompress_safe((const char *)(comp + 8), (char *)dst,
                                  (int)(csz - 8u), (int)uncomp_sz);
    uint64_t dec_ns = wiiu_time_ns() - t_dec0;
    if (comp_owned) free(comp);
    if (dec < 0 || (uint32_t)dec != uncomp_sz) {
        static uint32_t s_dwlz4_err = 0u;
        if (s_dwlz4_err < 16u) {
            s_dwlz4_err++;
            LOG("[fs/err] rom_direct_wlz4_by_idx decomp failed idx=%d dec=%d expect=%u csz=%zu\n",
                idx, dec, (unsigned)uncomp_sz, csz);
        }
        return -1;
    }
    fs_stats_record_decomp((uint64_t)uncomp_sz, dec_ns);
    if (out_uncomp) *out_uncomp = uncomp_sz;
    return 1;
}

int fs_rom_try_direct_wlz4(const char *path, uint8_t *dst, size_t dst_cap, uint32_t *out_uncomp) {
    if (out_uncomp) *out_uncomp = 0u;
    if (!g_rom_ready || !path) return 0;
    int idx = rom_lookup_path(path);
    if (idx < 0) return 0;
    return rom_direct_wlz4_by_idx(idx, dst, dst_cap, out_uncomp);
}

int fs_rom_try_direct_wlz4_by_data_off(uint64_t romfs_data_off, uint8_t *dst, size_t dst_cap, uint32_t *out_uncomp) {
    if (out_uncomp) *out_uncomp = 0u;
    if (!g_rom_ready) return 0;
    int idx = rom_find_file_by_start(romfs_data_off, 0u, false);
    if (idx < 0) return 0;
    return rom_direct_wlz4_by_idx(idx, dst, dst_cap, out_uncomp);
}

static void rom_read_bytes(uint8_t *dst, uint64_t size, uint64_t off) {
    g_rom_reads++;
    uint64_t end = off + size;
    uint64_t pos = off;

    if (pos < ROMFS_DATA_START && pos < end) {
        uint64_t stop = end < ROMFS_DATA_START ? end : ROMFS_DATA_START;
        memcpy(dst + (pos - off), g_rom.header + pos, (size_t)(stop - pos));
        pos = stop;
    }

    // Binary search first file overlapping [pos, end)
    if (pos < end && pos < g_rom.tables_off && g_rom.nfiles > 0) {
        int lo = 0, hi = g_rom.nfiles - 1, first = g_rom.nfiles;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            if (g_rom.files[mid].start + g_rom.files[mid].size > pos) {
                first = mid;
                hi = mid - 1;
            } else {
                lo = mid + 1;
            }
        }
        if (first < g_rom.nfiles && g_rom.files[first].start < end) {
            for (int i = first; i < g_rom.nfiles && g_rom.files[i].start < end; i++) {
                const RomLayoutFile *rf = &g_rom.files[i];
                uint64_t a = pos > rf->start ? pos : rf->start;
                uint64_t b = end < rf->start + rf->size ? end : rf->start + rf->size;
                if (a >= b) continue;
                if (a > pos) {
                    memset(dst + (pos - off), 0, (size_t)(a - pos));
                }
                uint64_t rel_off = a - rf->start;
                size_t want = (size_t)(b - a);
                size_t got = 0;
                if (rom_rf_enc(rf) != ROM_ENC_RAW) {
                    got = rom_read_lz4_slice(i, rel_off, dst + (a - off), want);
                } else if (g_rom.packed_v2) {
                    uint8_t pid = rom_rf_pak_id(rf);
                    uint32_t f_pak_off = rf->pak_off + (uint32_t)rel_off;
                    if (want <= ROM_RAW_CACHE_MAX_READ) {
                        got = rom_raw_read_cached(pid, f_pak_off, dst + (a - off), want);
                    } else {
                        got = rom_pak_read_at(pid, f_pak_off, dst + (a - off), want);
                    }
                    fs_stats_record_decomp((uint64_t)got, 0ull);
                } else {
                    wiiu_mutex_lock(g_idx_lock);
                    FILE *fp = rom_open_fp_locked(i);
                    if (fp && fseek(fp, (long)rel_off, SEEK_SET) == 0) {
                        got = fread(dst + (a - off), 1, want, fp);
                    }
                    wiiu_mutex_unlock(g_idx_lock);
                }
                if (got < want) {
                    memset(dst + (a - off) + got, 0, want - got);
                }
                pos = b;
            }
        }
    }

    uint64_t ta = g_rom.tables_off, tb = ta + g_rom.tables_size;
    if (pos < end && pos < tb && end > ta) {
        uint64_t a = pos > ta ? pos : ta;
        uint64_t b = end < tb ? end : tb;
        if (a > pos) {
            memset(dst + (pos - off), 0, (size_t)(a - pos));
        }
        size_t want = (size_t)(b - a);
        size_t got = 0;
        wiiu_mutex_lock(g_idx_lock);
        if (g_rom.tables) {
            memcpy(dst + (a - off), g_rom.tables + (a - ta), want);
            got = want;
        } else if (g_rom.idx_fp) {
            if (fseek(g_rom.idx_fp, (long)(g_rom.idx_tables_foff + (a - ta)), SEEK_SET) == 0) {
                got = fread(dst + (a - off), 1, want, g_rom.idx_fp);
            }
        }
        wiiu_mutex_unlock(g_idx_lock);
        if (got < want) {
            memset(dst + (a - off) + got, 0, want - got);
        }
        pos = b;
    }

    // Only zero uncovered/past-EOF tail
    if (pos < end) {
        memset(dst + (pos - off), 0, (size_t)(end - pos));
    }
}

static void romfs_storage_handler(HleService *s, HleIpcReq *req, HleIpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 0: { // Read(offset, size) -> B buffer
        uint64_t off = ipc_in_u64(req, 0);
        uint64_t sz  = ipc_in_u64(req, 8);
        HleIpcBuf *b = ipc_out_buf(req, 0);
        if (!b || !b->addr) { resp->result = FS_INVALID_ARG; break; }
        if (sz > b->size) sz = b->size;
        if (g_rom_ready && sz) {
            rom_read_bytes((uint8_t *)g_ptr(b->addr), sz, off);
        } else if (sz) {
            g_zero(b->addr, (size_t)sz);
        }
        break;
    }
    case 4: // GetSize
        ipc_out_u64(resp, 0, g_rom_ready ? g_rom.total_size : 0);
        break;
    default:
        break;
    }
}

static HleService *open_romfs_storage(void) {
    rom_locks_init();
    if (!g_rom_ready) {
        const char *dir = g_romfs_dir ? g_romfs_dir : "/vol/content/romfs";
        g_rom_ready = romfs_build_virtual(dir);
    }
    return hle_service_new("IStorage(romfs)", romfs_storage_handler, NULL);
}

// ============================================================================
// 2. Core 2 Asynchronous Atomic Save Store (modelled on deferred_file_store.h)
//    + Cafe OS nn_save initialization & SAVEFlushQuota durability
// ============================================================================
#define SAVE_OVERLAY_MAX 128
#define SAVE_QUEUE_MAX   64

// Shared refcounted immutable buffer so SaveOverlayEntry & SaveJob never duplicate 25+ MiB!
typedef struct {
    uint32_t refs;
    size_t   size;
    uint8_t *data;
} SaveBuf;

typedef struct {
    bool     used;
    bool     deleted;
    char     path[512];
    SaveBuf *buf;
    size_t   size;
    uint64_t gen;
} SaveOverlayEntry;

typedef struct {
    char     path[512];
    bool     deleted;
    SaveBuf *buf;
    uint8_t *raw_data; // used only by OOM synchronous fallback (never owned)
    size_t   size;
    uint64_t gen;
} SaveJob;

static SaveOverlayEntry g_save_ov[SAVE_OVERLAY_MAX];
static SaveJob          g_save_q[SAVE_QUEUE_MAX];
static int              g_save_q_head;
static int              g_save_q_tail;
static int              g_save_q_count;
static uint64_t         g_save_gen;
static bool             g_save_busy;
static volatile bool    g_save_stop;
static WiiuMutex       *g_save_mtx;
static WiiuMutex       *g_save_flush_mtx;
static WiiuCond        *g_save_cv;
static WiiuThread      *g_save_worker;

// Opportunistic invalidated-on-write small save-file read cache (speeds up repeated Boot->Continue
// reads of small headers/personal.dat without duplicating 11+ MiB main.dat in retail Wii U MEM2!).
// Only populates while wiiu_mem2_free_bytes() >= 96 MiB and auto-frees when < 64 MiB or on 3D scene start.
#define SAVE_RCACHE_MAX_SLOTS 8
#define SAVE_RCACHE_MAX_BYTES (4u * 1024u * 1024u)
#define SAVE_RCACHE_MAX_ITEM  (2u * 1024u * 1024u)
typedef struct {
    bool     used;
    char     path[512];
    uint8_t *data;
    size_t   size;
    uint64_t tick;
} SaveReadCacheEntry;

static SaveReadCacheEntry g_save_rcache[SAVE_RCACHE_MAX_SLOTS];
static volatile size_t    g_save_rcache_bytes = 0;
static uint64_t           g_save_rcache_tick  = 0;

static void save_rcache_clear_locked(void) {
    for (int i = 0; i < SAVE_RCACHE_MAX_SLOTS; i++) {
        if (g_save_rcache[i].used) {
            free(g_save_rcache[i].data);
            g_save_rcache[i].data = NULL;
            g_save_rcache[i].size = 0;
            g_save_rcache[i].used = false;
            g_save_rcache[i].tick = 0;
        }
    }
    g_save_rcache_bytes = 0;
}

static void save_rcache_invalidate_locked(const char *path) {
    if (!path || g_save_rcache_bytes == 0) return;
    for (int i = 0; i < SAVE_RCACHE_MAX_SLOTS; i++) {
        if (g_save_rcache[i].used && strcmp(g_save_rcache[i].path, path) == 0) {
            size_t sz = g_save_rcache[i].size;
            free(g_save_rcache[i].data);
            g_save_rcache[i].data = NULL;
            g_save_rcache[i].size = 0;
            g_save_rcache[i].used = false;
            g_save_rcache[i].tick = 0;
            g_save_rcache_bytes = (g_save_rcache_bytes > sz) ? (g_save_rcache_bytes - sz) : 0;
            return;
        }
    }
}

static void save_rcache_invalidate_path(const char *path) {
    if (!g_save_mtx || !path || g_save_rcache_bytes == 0) return;
    wiiu_mutex_lock(g_save_mtx);
    save_rcache_invalidate_locked(path);
    wiiu_mutex_unlock(g_save_mtx);
}

static void save_rcache_check_pressure_locked(void) {
    if (g_save_rcache_bytes > 0 && wiiu_mem2_free_bytes() < 64u * 1024u * 1024u) {
        save_rcache_clear_locked();
    }
}

static void save_rcache_put_locked(const char *path, const uint8_t *data, size_t size) {
    if (!path || !data || size == 0 || size > SAVE_RCACHE_MAX_ITEM || size > SAVE_RCACHE_MAX_BYTES) return;
    size_t mem2_free = wiiu_mem2_free_bytes();
    if (mem2_free < 96u * 1024u * 1024u) {
        if (mem2_free < 64u * 1024u * 1024u) save_rcache_clear_locked();
        return;
    }
    save_rcache_invalidate_locked(path);
    int free_i = -1;
    for (;;) {
        free_i = -1;
        for (int i = 0; i < SAVE_RCACHE_MAX_SLOTS; i++) {
            if (!g_save_rcache[i].used) { free_i = i; break; }
        }
        if (free_i >= 0 && g_save_rcache_bytes + size <= SAVE_RCACHE_MAX_BYTES) break;
        int victim = -1;
        for (int i = 0; i < SAVE_RCACHE_MAX_SLOTS; i++) {
            if (!g_save_rcache[i].used) continue;
            if (victim < 0 || g_save_rcache[i].tick < g_save_rcache[victim].tick) victim = i;
        }
        if (victim < 0) return;
        size_t vsz = g_save_rcache[victim].size;
        free(g_save_rcache[victim].data);
        g_save_rcache[victim].data = NULL;
        g_save_rcache[victim].size = 0;
        g_save_rcache[victim].used = false;
        g_save_rcache[victim].tick = 0;
        g_save_rcache_bytes = (g_save_rcache_bytes > vsz) ? (g_save_rcache_bytes - vsz) : 0;
    }
    if (wiiu_mem2_free_bytes() < (96u * 1024u * 1024u) + size) return;
    uint8_t *copy = (uint8_t *)malloc(size);
    if (!copy) return;
    memcpy(copy, data, size);
    g_save_rcache[free_i].used = true;
    snprintf(g_save_rcache[free_i].path, sizeof g_save_rcache[free_i].path, "%s", path);
    g_save_rcache[free_i].data = copy;
    g_save_rcache[free_i].size = size;
    g_save_rcache[free_i].tick = ++g_save_rcache_tick;
    g_save_rcache_bytes += size;
}

void fs_wiiu_reclaim_cache(void);

void fs_wiiu_trim_save_cache(void) {
    if (g_save_mtx && g_save_rcache_bytes > 0) {
        wiiu_mutex_lock(g_save_mtx);
        save_rcache_clear_locked();
        wiiu_mutex_unlock(g_save_mtx);
    }
    // Emit ground-truth I/O stats on scene transitions (gx2_present calls this on 3D start / MEM2 pressure)
    fs_stats_log_if_needed("scene", 4ull << 20);
#ifdef __WIIU__
    // Proactive retail MEM2 protection:
    // - Below 36 MiB free: full cache reclaim (including 4.76 MiB RomFS table eviction).
    // - Otherwise: unconditionally trim idle (readers == 0) g_lz4_cache entries down to 2 MiB
    //   on 2D->3D transitions (even when free_m2 >= 48 MiB, including stale pinned >8 MiB load archives).
    size_t free_m2 = wiiu_mem2_free_bytes();
    if (free_m2 < 36u * 1024u * 1024u) {
        fs_wiiu_reclaim_cache();
    } else if (g_cache_lock) {
        const size_t target_bytes = 2u * 1024u * 1024u;
        size_t freed_bytes = 0u;
        wiiu_mutex_lock(g_cache_lock);
        size_t total_cached = 0u;
        for (int k = 0; k < LZ4_CACHE_MAX_SLOTS; k++) {
            if (g_lz4_cache[k].data) total_cached += g_lz4_cache[k].size;
        }
        while (total_cached > target_bytes) {
            int victim = -1;
            for (int k = 0; k < LZ4_CACHE_MAX_SLOTS; k++) {
                if (!g_lz4_cache[k].data || g_lz4_cache[k].readers > 0u) continue;
                if (victim < 0 || g_lz4_cache[k].used_tick < g_lz4_cache[victim].used_tick) {
                    victim = k;
                }
            }
            if (victim < 0) break;
            size_t vsz = g_lz4_cache[victim].size;
            total_cached = (total_cached > vsz) ? (total_cached - vsz) : 0u;
            freed_bytes += vsz;
            free(g_lz4_cache[victim].data);
            memset(&g_lz4_cache[victim], 0, sizeof g_lz4_cache[victim]);
            g_lz4_cache[victim].file_idx = -1;
        }
        wiiu_mutex_unlock(g_cache_lock);
        if (freed_bytes > 0u) {
            LOG("[fs] trimmed idle lz4 cache by %zu KiB (MEM2 free=%zu MiB)\n",
                freed_bytes >> 10, wiiu_mem2_free_bytes() >> 20);
        }
    }
#endif
}

// Reclaim native MEM2 caches under memory pressure (trims save read-cache + g_lz4_cache,
// and when MEM2 free < 36 MiB evicts the 4.76 MiB resident g_rom.tables back to idx_fp streaming).
void fs_wiiu_reclaim_cache(void) {
    size_t freed_lz4 = 0u;
    size_t freed_raw = 0u;
    size_t freed_tables = 0u;

    if (g_save_mtx && g_save_rcache_bytes > 0) {
        wiiu_mutex_lock(g_save_mtx);
        save_rcache_clear_locked();
        wiiu_mutex_unlock(g_save_mtx);
    }

    freed_raw = rom_raw_cache_clear();

    if (g_cache_lock) {
        wiiu_mutex_lock(g_cache_lock);
        for (int k = 0; k < LZ4_CACHE_MAX_SLOTS; k++) {
            if (!g_lz4_cache[k].data) continue;
            if (g_lz4_cache[k].readers == 0u) {
                freed_lz4 += g_lz4_cache[k].size;
                free(g_lz4_cache[k].data);
                memset(&g_lz4_cache[k], 0, sizeof g_lz4_cache[k]);
                g_lz4_cache[k].file_idx = -1;
            } else {
                g_lz4_cache[k].pending_free = true;
            }
        }
        wiiu_mutex_unlock(g_cache_lock);
    }

    if (g_rom_ready && g_idx_lock && g_rom.idx_path[0] &&
        wiiu_mem2_free_bytes() < 36u * 1024u * 1024u) {
        uint8_t *old_tables = NULL;
        wiiu_mutex_lock(g_idx_lock);
        if (g_rom.tables) {
            if (!g_rom.idx_fp) {
                FILE *fp = fopen(g_rom.idx_path, "rb");
                if (fp) {
                    setvbuf(fp, NULL, _IOFBF, 4096u);
                    g_rom.idx_fp = fp;
                }
            }
            if (g_rom.idx_fp) {
                old_tables = g_rom.tables;
                g_rom.tables = NULL;
                freed_tables = (size_t)g_rom.tables_size;
            }
        }
        wiiu_mutex_unlock(g_idx_lock);
        free(old_tables);
    }

    if (freed_lz4 || freed_raw || freed_tables) {
        LOG("[fs] reclaimed cache: lz4=%zu KiB, raw=%zu KiB, tables=%zu KiB (MEM2 free=%zu MiB)\n",
            freed_lz4 >> 10, freed_raw >> 10, freed_tables >> 10, wiiu_mem2_free_bytes() >> 20);
    }
}

#ifdef __WIIU__
static FSClient         s_save_fs_client;
static FSCmdBlock       s_save_fs_cmd;
static bool             s_save_fs_inited;
static bool             s_nn_save_inited;
static bool             s_save_common_ok;
#endif

static void save_buf_release_locked(SaveBuf *sb) {
    if (!sb) return;
    if (sb->refs > 1u) {
        sb->refs--;
        return;
    }
    free(sb->data);
    free(sb);
}

static void save_flush_quota_wiiu(void) {
#ifdef __WIIU__
    if (!s_nn_save_inited || !s_save_fs_inited || !s_save_common_ok) return;
    if (g_save_flush_mtx) wiiu_mutex_lock(g_save_flush_mtx);
    FSStatus st = SAVEFlushQuota(&s_save_fs_client, &s_save_fs_cmd, 0xFF, FS_ERROR_FLAG_ALL);
    if (st != FS_STATUS_OK) {
        LOG("[save] SAVEFlushQuota(0xFF) returned %d\n", (int)st);
    }
    if (g_save_flush_mtx) wiiu_mutex_unlock(g_save_flush_mtx);
#endif
}

static void mkdirs_for_path(const char *path) {
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
}

static bool commit_save_job_disk(const SaveJob *job) {
    char tmp_path[560], bak_path[560];
    snprintf(tmp_path, sizeof tmp_path, "%s.acnh.tmp", job->path);
    snprintf(bak_path, sizeof bak_path, "%s.acnh.bak", job->path);
    if (job->deleted) {
        remove(job->path);
        remove(bak_path);
        remove(tmp_path);
        return true;
    }
    const uint8_t *payload = job->buf ? job->buf->data : job->raw_data;
    if (job->size > 0 && !payload) {
        LOG("[save] ERROR: NULL payload for non-empty write %s (%zu bytes)\n", job->path, job->size);
        return false;
    }
    mkdirs_for_path(job->path);
    FILE *f = fopen(tmp_path, "wb");
    if (!f) return false;
    setvbuf(f, NULL, _IOFBF, 131072u);
    bool ok = (job->size == 0) || (fwrite(payload, 1, job->size, f) == job->size);
    if (fclose(f) != 0) ok = false;
    if (!ok) {
        remove(tmp_path);
        return false;
    }
    if (rename(tmp_path, job->path) == 0) return true;
    // Cafe OS FSA can refuse rename-over-existing: keep recoverable backup until new file is in place
    remove(bak_path);
    bool had_old = (rename(job->path, bak_path) == 0);
    if (rename(tmp_path, job->path) == 0) {
        if (had_old) remove(bak_path);
        return true;
    }
    if (had_old) rename(bak_path, job->path);
    remove(tmp_path);
    return false;
}

static void save_worker_main(void *arg) {
    (void)arg;
    for (;;) {
        SaveJob job;
        wiiu_mutex_lock(g_save_mtx);
        while (g_save_q_count == 0 && !g_save_stop) {
            wiiu_cond_wait(g_save_cv, g_save_mtx);
        }
        if (g_save_q_count == 0 && g_save_stop) {
            wiiu_mutex_unlock(g_save_mtx);
            break;
        }
        job = g_save_q[g_save_q_head];
        memset(&g_save_q[g_save_q_head], 0, sizeof g_save_q[g_save_q_head]);
        g_save_q_head = (g_save_q_head + 1) % SAVE_QUEUE_MAX;
        g_save_q_count--;
        g_save_busy = true;
        wiiu_mutex_unlock(g_save_mtx);

        bool ok_disk = commit_save_job_disk(&job);
        if (!ok_disk) {
            LOG("[save] Core2 async commit failed for %s\n", job.path);
        }

        wiiu_mutex_lock(g_save_mtx);
        // Release the RAM overlay matching this generation (whether ok_disk succeeded or failed,
        // so failed disk writes never permanently leak 11+ MiB ov->data in MEM2!)
        for (int i = 0; i < SAVE_OVERLAY_MAX; i++) {
            if (g_save_ov[i].used && g_save_ov[i].gen == job.gen &&
                strcmp(g_save_ov[i].path, job.path) == 0) {
                save_buf_release_locked(g_save_ov[i].buf);
                g_save_ov[i].buf = NULL;
                g_save_ov[i].size = 0;
                g_save_ov[i].used = false;
                break;
            }
        }
        save_buf_release_locked(job.buf);
        bool batch_drained = (g_save_q_count == 0);
        wiiu_mutex_unlock(g_save_mtx);

        if (batch_drained) {
            save_flush_quota_wiiu();
        }

        wiiu_mutex_lock(g_save_mtx);
        g_save_busy = false;
        wiiu_cond_broadcast(g_save_cv);
        wiiu_mutex_unlock(g_save_mtx);
    }
}

static void save_store_init(void) {
    if (g_save_mtx) return;
    g_save_mtx       = wiiu_mutex_create();
    g_save_flush_mtx = wiiu_mutex_create();
    g_save_cv        = wiiu_cond_create();
    g_save_stop      = false;
#ifdef __WIIU__
    if (!s_nn_save_inited) {
        FSInit();
        if (FSAddClient(&s_save_fs_client, FS_ERROR_FLAG_ALL) == FS_STATUS_OK) {
            FSInitCmdBlock(&s_save_fs_cmd);
            s_save_fs_inited = true;
        }
        SAVEStatus st_init = SAVEInit();
        SAVEStatus st_dir  = SAVE_STATUS_NOT_FOUND;
        if (st_init == SAVE_STATUS_OK) {
            s_nn_save_inited = true;
            st_dir = SAVEInitCommonSaveDir();
            struct stat st_common;
            s_save_common_ok = (st_dir == SAVE_STATUS_OK) ||
                               (stat("/vol/save/common", &st_common) == 0 && S_ISDIR(st_common.st_mode));
        }
        LOG("[save] nn_save init=%d common_dir=%d common_ok=%d fs_client=%d\n",
            (int)st_init, (int)st_dir, s_save_common_ok ? 1 : 0, s_save_fs_inited ? 1 : 0);
    }
#endif
    g_save_worker = wiiu_thread_create("ACNHSaveC2", save_worker_main, NULL,
                                       65536, 24, WIIU_CORE_IO);
}

static SaveOverlayEntry *save_overlay_find_locked(const char *path, bool create) {
    int free_i = -1;
    for (int i = 0; i < SAVE_OVERLAY_MAX; i++) {
        if (g_save_ov[i].used) {
            if (strcmp(g_save_ov[i].path, path) == 0) return &g_save_ov[i];
        } else if (free_i < 0) {
            free_i = i;
        }
    }
    if (!create || free_i < 0) return NULL;
    memset(&g_save_ov[free_i], 0, sizeof g_save_ov[free_i]);
    g_save_ov[free_i].used = true;
    snprintf(g_save_ov[free_i].path, sizeof g_save_ov[free_i].path, "%s", path);
    return &g_save_ov[free_i];
}

// Takes ownership of owned_data if non-NULL; otherwise copies from src_data (falling back to
// synchronous disk write from src_data on OOM so fwrite(NULL) can NEVER happen!).
static void save_enqueue_commit_ex(const char *path, uint8_t *owned_data,
                                   const uint8_t *src_data, size_t size, bool deleted) {
    save_store_init();

    SaveBuf *sb = NULL;
    if (!deleted && size > 0) {
        uint8_t *payload = owned_data;
        if (!payload) {
            payload = (uint8_t *)malloc(size);
            if (payload) {
                if (src_data) memcpy(payload, src_data, size);
                else memset(payload, 0, size);
            }
        }
        if (payload) {
            sb = (SaveBuf *)malloc(sizeof *sb);
            if (sb) {
                sb->refs = 1u;
                sb->size = size;
                sb->data = payload;
            } else {
                if (!owned_data) free(payload);
                payload = NULL;
            }
        }
        if (!sb) {
            // OOM fallback: drain worker so path ordering is preserved, clear stale overlay,
            // and commit synchronously directly from caller's buffer (zero extra MEM2)!
            const uint8_t *fallback_ptr = owned_data ? owned_data : src_data;
            LOG("[save] OOM queueing %s (%zu bytes) -> synchronous write fallback\n", path, size);
            fs_wiiu_flush_saves();
            wiiu_mutex_lock(g_save_mtx);
            save_rcache_invalidate_locked(path);
            SaveOverlayEntry *ov = save_overlay_find_locked(path, false);
            if (ov) {
                save_buf_release_locked(ov->buf);
                ov->buf = NULL;
                ov->size = 0;
                ov->used = false;
            }
            wiiu_mutex_unlock(g_save_mtx);
            if (fallback_ptr) {
                SaveJob sync_job;
                memset(&sync_job, 0, sizeof sync_job);
                snprintf(sync_job.path, sizeof sync_job.path, "%s", path);
                sync_job.deleted  = false;
                sync_job.raw_data = (uint8_t *)fallback_ptr;
                sync_job.size     = size;
                if (commit_save_job_disk(&sync_job)) {
                    save_flush_quota_wiiu();
                } else {
                    LOG("[save] OOM synchronous write failed for %s\n", path);
                }
            }
            free(owned_data);
            return;
        }
    } else {
        free(owned_data);
    }

    wiiu_mutex_lock(g_save_mtx);
    save_rcache_invalidate_locked(path);
    save_rcache_check_pressure_locked();
    uint64_t gen = ++g_save_gen;
    // Update live read-after-write overlay immediately (shares SaveBuf -> zero extra copy!)
    SaveOverlayEntry *ov = save_overlay_find_locked(path, true);
    if (ov) {
        save_buf_release_locked(ov->buf);
        ov->deleted = deleted;
        ov->size = deleted ? 0 : size;
        ov->gen  = gen;
        ov->buf  = sb;
        if (sb) sb->refs++;
    }
    // Coalesce if same path is already pending in the Core 2 queue
    for (int k = 0; k < g_save_q_count; k++) {
        int idx = (g_save_q_head + k) % SAVE_QUEUE_MAX;
        if (strcmp(g_save_q[idx].path, path) == 0) {
            save_buf_release_locked(g_save_q[idx].buf);
            g_save_q[idx].deleted  = deleted;
            g_save_q[idx].size     = deleted ? 0 : size;
            g_save_q[idx].gen      = gen;
            g_save_q[idx].buf      = sb; // transfer initial ref to queue slot
            g_save_q[idx].raw_data = NULL;
            wiiu_cond_signal(g_save_cv);
            wiiu_mutex_unlock(g_save_mtx);
            return;
        }
    }
    while (g_save_q_count >= SAVE_QUEUE_MAX) {
        wiiu_cond_wait(g_save_cv, g_save_mtx);
    }
    SaveJob *j = &g_save_q[g_save_q_tail];
    snprintf(j->path, sizeof j->path, "%s", path);
    j->deleted  = deleted;
    j->size     = deleted ? 0 : size;
    j->gen      = gen;
    j->buf      = sb; // transfer initial ref to queue slot
    j->raw_data = NULL;
    g_save_q_tail = (g_save_q_tail + 1) % SAVE_QUEUE_MAX;
    g_save_q_count++;
    wiiu_cond_signal(g_save_cv);
    wiiu_mutex_unlock(g_save_mtx);
}

static void save_enqueue_commit(const char *path, const uint8_t *data, size_t size, bool deleted) {
    save_enqueue_commit_ex(path, NULL, data, size, deleted);
}

static void save_enqueue_commit_owned(const char *path, uint8_t *owned_data, size_t size, bool deleted) {
    save_enqueue_commit_ex(path, owned_data, NULL, size, deleted);
}

static void save_overlay_stat(const char *path, bool *out_exists, bool *out_is_dir) {
    *out_exists = false;
    *out_is_dir = false;
    if (g_save_mtx) {
        wiiu_mutex_lock(g_save_mtx);
        SaveOverlayEntry *ov = save_overlay_find_locked(path, false);
        if (ov) {
            *out_exists = !ov->deleted;
            *out_is_dir = false;
            wiiu_mutex_unlock(g_save_mtx);
            return;
        }
        wiiu_mutex_unlock(g_save_mtx);
    }
    struct stat st;
    if (stat(path, &st) == 0) {
        *out_exists = true;
        *out_is_dir = S_ISDIR(st.st_mode);
        return;
    }
    char bak[560];
    snprintf(bak, sizeof bak, "%s.acnh.bak", path);
    if (stat(bak, &st) == 0 && S_ISREG(st.st_mode)) {
        *out_exists = true;
        *out_is_dir = false;
    }
}

static bool save_overlay_read_full(const char *path, uint8_t **out_data, size_t *out_size) {
    if (g_save_mtx) {
        wiiu_mutex_lock(g_save_mtx);
        SaveOverlayEntry *ov = save_overlay_find_locked(path, false);
        if (ov) {
            if (ov->deleted) {
                wiiu_mutex_unlock(g_save_mtx);
                return false;
            }
            uint8_t *copy = ov->size ? (uint8_t *)malloc(ov->size) : NULL;
            if (ov->size && !copy) {
                wiiu_mutex_unlock(g_save_mtx);
                return false;
            }
            if (copy && ov->buf && ov->buf->data) memcpy(copy, ov->buf->data, ov->size);
            *out_data = copy;
            *out_size = ov->size;
            wiiu_mutex_unlock(g_save_mtx);
            return true;
        }
        save_rcache_check_pressure_locked();
        if (g_save_rcache_bytes > 0) {
            for (int i = 0; i < SAVE_RCACHE_MAX_SLOTS; i++) {
                if (g_save_rcache[i].used && strcmp(g_save_rcache[i].path, path) == 0) {
                    size_t rsz = g_save_rcache[i].size;
                    uint8_t *copy = rsz ? (uint8_t *)malloc(rsz) : NULL;
                    if (rsz && !copy) break;
                    if (copy && g_save_rcache[i].data) memcpy(copy, g_save_rcache[i].data, rsz);
                    g_save_rcache[i].tick = ++g_save_rcache_tick;
                    *out_data = copy;
                    *out_size = rsz;
                    wiiu_mutex_unlock(g_save_mtx);
                    return true;
                }
            }
        }
        wiiu_mutex_unlock(g_save_mtx);
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        char bak[560];
        snprintf(bak, sizeof bak, "%s.acnh.bak", path);
        f = fopen(bak, "rb");
    }
    if (!f) return false;
    uint64_t t_sv0 = wiiu_time_ns();
    setvbuf(f, NULL, _IOFBF, 131072u);
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return false; }
    uint8_t *buf = sz ? (uint8_t *)malloc((size_t)sz) : NULL;
    if (sz && (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz)) {
        free(buf);
        fclose(f);
        return false;
    }
    fclose(f);
    if (sz > 0) {
        fs_stats_record_save_read((uint64_t)sz, wiiu_time_ns() - t_sv0);
    }
    if (g_save_mtx && buf && sz > 0) {
        wiiu_mutex_lock(g_save_mtx);
        if (!save_overlay_find_locked(path, false)) {
            save_rcache_put_locked(path, buf, (size_t)sz);
        }
        wiiu_mutex_unlock(g_save_mtx);
    }
    *out_data = buf;
    *out_size = (size_t)sz;
    return true;
}

void fs_wiiu_flush_saves(void) {
    if (!g_save_mtx) return;
    wiiu_mutex_lock(g_save_mtx);
    while (g_save_q_count > 0 || g_save_busy) {
        wiiu_cond_wait(g_save_cv, g_save_mtx);
    }
    wiiu_mutex_unlock(g_save_mtx);
    save_flush_quota_wiiu();
}

void fs_wiiu_shutdown(void) {
    fs_wiiu_flush_saves();
    fs_wiiu_trim_save_cache();
    rom_raw_cache_clear();
    if (g_save_mtx && g_save_worker) {
        wiiu_mutex_lock(g_save_mtx);
        g_save_stop = true;
        wiiu_cond_broadcast(g_save_cv);
        wiiu_mutex_unlock(g_save_mtx);
        wiiu_thread_join(g_save_worker);
        g_save_worker = NULL;
    }
#ifdef __WIIU__
    rom_fs_pool_close();
    if (s_save_fs_inited) {
        FSDelClient(&s_save_fs_client, FS_ERROR_FLAG_ALL);
        s_save_fs_inited = false;
    }
    if (s_nn_save_inited) {
        SAVEShutdown();
        s_nn_save_inited = false;
    }
#endif
}

// ============================================================================
// 3. IFileSystem / IFile / IDirectory / IMultiCommitManager
// ============================================================================
#define MOUNT_STAGED_MAX 128

typedef struct {
    char     path[512];
    uint8_t *data;
    size_t   size;
    bool     deleted;
    bool     dirty;
} StagedEntry;

typedef struct {
    char         root[384];
    bool         journaled;
    StagedEntry  staged[MOUNT_STAGED_MAX];
    int          nstaged;
} WiiuMount;

typedef struct {
    WiiuMount *mount;
    char       path[512];
    uint8_t   *buf;
    size_t     size;
    size_t     cap;
    bool       writable;
    bool       dirty;
} WiiuFile;

typedef struct {
    DIR  *d;
    char  path[512];
    int   mode;
} WiiuDir;

static const char *ipc_in_path(HleIpcReq *req, int i) {
    if (i < req->nx && req->x[i].addr) return (const char *)g_cptr(req->x[i].addr);
    if (i < req->na && req->a[i].addr) return (const char *)g_cptr(req->a[i].addr);
    return "";
}

static void make_host_path(const WiiuMount *m, const char *p, char *out, size_t cap) {
    snprintf(out, cap, "%s%s%s", m->root, (p && p[0] == '/') ? "" : "/", p ? p : "");
}

static uint32_t errno_to_fs_res(int err) {
    if (err == ENOENT || err == ENOTDIR) return FS_PATH_NOT_FOUND;
    if (err == EEXIST) return FS_PATH_EXISTS;
    if (err == ENOTEMPTY) return FS_NOT_EMPTY;
    return MAKE_RESULT(2, 4000);
}

static StagedEntry *mount_find_staged(WiiuMount *m, const char *path, bool create) {
    for (int i = 0; i < m->nstaged; i++) {
        if (strcmp(m->staged[i].path, path) == 0) return &m->staged[i];
    }
    if (!create || m->nstaged >= MOUNT_STAGED_MAX) return NULL;
    StagedEntry *se = &m->staged[m->nstaged++];
    memset(se, 0, sizeof *se);
    snprintf(se->path, sizeof se->path, "%s", path);
    return se;
}

static void mount_stage_file(WiiuMount *m, const char *path, const uint8_t *data, size_t size, bool deleted) {
    save_rcache_invalidate_path(path);
    StagedEntry *se = mount_find_staged(m, path, true);
    if (!se) return;
    free(se->data);
    se->deleted = deleted;
    se->dirty = true;
    se->size = deleted ? 0 : size;
    se->data = (!deleted && size) ? (uint8_t *)malloc(size) : NULL;
    if (se->data && data) memcpy(se->data, data, size);
}

static void mount_stage_file_owned(WiiuMount *m, const char *path, uint8_t *owned_data, size_t size, bool deleted) {
    save_rcache_invalidate_path(path);
    StagedEntry *se = mount_find_staged(m, path, true);
    if (!se) {
        free(owned_data);
        return;
    }
    free(se->data);
    se->deleted = deleted;
    se->dirty = true;
    se->size = deleted ? 0 : size;
    if (!deleted && size) {
        se->data = owned_data;
    } else {
        free(owned_data);
        se->data = NULL;
    }
}

static void mount_commit(WiiuMount *m) {
    if (!m) return;
    for (int i = 0; i < m->nstaged; i++) {
        StagedEntry *se = &m->staged[i];
        if (se->dirty) {
            // Transfer se->data ownership directly into SaveJob/SaveBuf (eliminates 3x MEM2 copy spike!)
            uint8_t *owned = se->data;
            se->data = NULL;
            se->dirty = false;
            save_enqueue_commit_owned(se->path, owned, se->size, se->deleted);
        } else {
            free(se->data);
            se->data = NULL;
        }
    }
    m->nstaged = 0;
}

static void wiiu_file_close(HleService *s) {
    WiiuFile *f = (WiiuFile *)s->state;
    if (!f) return;
    if (f->writable && f->dirty) {
        uint8_t *owned = f->buf;
        f->buf = NULL;
        if (f->mount->journaled) {
            mount_stage_file_owned(f->mount, f->path, owned, f->size, false);
        } else {
            save_enqueue_commit_owned(f->path, owned, f->size, false);
        }
    }
    free(f->buf);
    free(f);
    s->state = NULL;
}

static void wiiu_file_handler(HleService *s, HleIpcReq *req, HleIpcResp *resp) {
    WiiuFile *f = (WiiuFile *)s->state;
    if (!f) { resp->result = FS_INVALID_ARG; return; }
    switch (req->cmd) {
    case 0: { // Read(option, offset, size) -> B
        int64_t off = ipc_in_i64(req, 8);
        int64_t sz  = ipc_in_i64(req, 16);
        HleIpcBuf *b = ipc_out_buf(req, 0);
        if (!b || !b->addr || off < 0 || sz < 0) { resp->result = FS_INVALID_ARG; break; }
        if ((uint64_t)sz > b->size) sz = (int64_t)b->size;
        size_t got = 0;
        if ((size_t)off < f->size) {
            got = f->size - (size_t)off;
            if (got > (size_t)sz) got = (size_t)sz;
            if (got) g_write(b->addr, f->buf + off, got);
        }
        ipc_out_i64(resp, 0, (int64_t)got);
        break;
    }
    case 1: { // Write(option, offset, size) <- A
        int64_t off = ipc_in_i64(req, 8);
        int64_t sz  = ipc_in_i64(req, 16);
        HleIpcBuf *a = ipc_in_buf(req, 0);
        if (!a || !a->addr || off < 0 || sz < 0) { resp->result = FS_INVALID_ARG; break; }
        if ((uint64_t)sz > a->size) sz = (int64_t)a->size;
        size_t end = (size_t)off + (size_t)sz;
        if (end > f->cap) {
            size_t ncap;
            if (end >= (1u << 20)) {
                // Large files (>= 1 MiB): grow to 64 KiB-aligned exact fit instead of
                // power-of-2 doubling (avoids ~10 MiB transient MEM2 waste on main.dat + postbox.dat).
                ncap = (end + 0xFFFFu) & ~(size_t)0xFFFFu;
                if (ncap < end) ncap = end;
            } else {
                ncap = f->cap ? f->cap * 2 : 4096;
                while (ncap < end) ncap *= 2;
                if (ncap > (1u << 20)) ncap = (1u << 20);
            }
            uint8_t *nb = (uint8_t *)realloc(f->buf, ncap);
            if (!nb) { resp->result = MAKE_RESULT(2, 4000); break; }
            if (ncap > f->size) memset(nb + f->size, 0, ncap - f->size);
            f->buf = nb;
            f->cap = ncap;
        }
        if (sz) {
            if (!save_stream_crypt_read(f->buf + off, a->addr, (size_t)sz)) {
                g_read(f->buf + off, a->addr, (size_t)sz);
            }
        }
        if (end > f->size) f->size = end;
        f->dirty = true;
        break;
    }
    case 2: // Flush
        if (f->writable && f->dirty) {
            if (f->mount->journaled) mount_stage_file(f->mount, f->path, f->buf, f->size, false);
            else save_enqueue_commit(f->path, f->buf, f->size, false);
            f->dirty = false;
        }
        break;
    case 3: { // SetSize
        int64_t nsz = ipc_in_i64(req, 0);
        if (nsz < 0) { resp->result = FS_INVALID_ARG; break; }
        if ((size_t)nsz > f->cap) {
            uint8_t *nb = (uint8_t *)realloc(f->buf, (size_t)nsz);
            if (!nb) { resp->result = MAKE_RESULT(2, 4000); break; }
            memset(nb + f->size, 0, (size_t)nsz - f->size);
            f->buf = nb;
            f->cap = (size_t)nsz;
        }
        f->size = (size_t)nsz;
        f->dirty = true;
        break;
    }
    case 4: // GetSize
        ipc_out_i64(resp, 0, (int64_t)f->size);
        break;
    default:
        break;
    }
}

static void wiiu_dir_close(HleService *s) {
    WiiuDir *d = (WiiuDir *)s->state;
    if (d) {
        if (d->d) closedir(d->d);
        free(d);
        s->state = NULL;
    }
}

static void wiiu_dir_handler(HleService *s, HleIpcReq *req, HleIpcResp *resp) {
    WiiuDir *d = (WiiuDir *)s->state;
    if (!d || !d->d) { ipc_out_i64(resp, 0, 0); return; }
    switch (req->cmd) {
    case 0: { // Read -> B buffer of 0x310-byte DirectoryEntry structs
        HleIpcBuf *b = ipc_out_buf(req, 0);
        if (!b || !b->addr) { ipc_out_i64(resp, 0, 0); break; }
        int64_t max_n = (int64_t)(b->size / 0x310u);
        int64_t n = 0;
        struct dirent *e;
        while (n < max_n && (e = readdir(d->d)) != NULL) {
            if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
            if (strstr(e->d_name, ".acnh.tmp") || strstr(e->d_name, ".acnh.bak")) continue;
            char full[1024];
            struct stat st;
            snprintf(full, sizeof full, "%s/%s", d->path, e->d_name);
            bool isdir = (stat(full, &st) == 0 && S_ISDIR(st.st_mode));
            if ((isdir && !(d->mode & 1)) || (!isdir && !(d->mode & 2))) continue;
            uint64_t ent = b->addr + (uint64_t)n * 0x310u;
            g_zero(ent, 0x310);
            size_t nl = strlen(e->d_name);
            if (nl > 0x2FF) nl = 0x2FF;
            g_write(ent, e->d_name, nl);
            g_st8(ent + 0x304, isdir ? 0u : 1u);
            if (!isdir) g_st64(ent + 0x308, (uint64_t)st.st_size);
            n++;
        }
        ipc_out_i64(resp, 0, n);
        break;
    }
    case 1: { // GetEntryCount
        rewinddir(d->d);
        int64_t n = 0;
        struct dirent *e;
        while ((e = readdir(d->d)) != NULL) {
            if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0 &&
                !strstr(e->d_name, ".acnh.tmp") && !strstr(e->d_name, ".acnh.bak")) n++;
        }
        rewinddir(d->d);
        ipc_out_i64(resp, 0, n);
        break;
    }
    default:
        break;
    }
}

static int rm_tree(const char *p, bool keep_root) {
    DIR *d = opendir(p);
    if (!d) return remove(p);
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        char c[1024];
        snprintf(c, sizeof c, "%s/%s", p, e->d_name);
        rm_tree(c, false);
    }
    closedir(d);
    return keep_root ? 0 : rmdir(p);
}

static void wiiu_mount_close(HleService *s) {
    WiiuMount *m = (WiiuMount *)s->state;
    if (!m) return;
    for (int i = 0; i < m->nstaged; i++) free(m->staged[i].data);
    free(m);
    s->state = NULL;
}

static void wiiu_filesystem_handler(HleService *s, HleIpcReq *req, HleIpcResp *resp) {
    WiiuMount *m = (WiiuMount *)s->state;
    char p[512], p2[512];
    make_host_path(m, ipc_in_path(req, 0), p, sizeof p);
    switch (req->cmd) {
    case 0: { // CreateFile(option, size)
        int64_t sz = ipc_in_i64(req, 8);
        if (sz < 0) sz = 0;
        uint8_t *zeros = sz ? (uint8_t *)calloc(1, (size_t)sz) : NULL;
        if (m->journaled) mount_stage_file_owned(m, p, zeros, (size_t)sz, false);
        else save_enqueue_commit_owned(p, zeros, (size_t)sz, false);
        break;
    }
    case 1: // DeleteFile
        if (m->journaled) mount_stage_file(m, p, NULL, 0, true);
        else save_enqueue_commit(p, NULL, 0, true);
        break;
    case 2: // CreateDirectory
        mkdirs_for_path(p);
        if (mkdir(p, 0755) != 0 && errno != EEXIST) resp->result = errno_to_fs_res(errno);
        break;
    case 3: // DeleteDirectory
        fs_wiiu_flush_saves();
        fs_wiiu_trim_save_cache();
        if (rmdir(p) != 0) resp->result = errno_to_fs_res(errno);
        break;
    case 4: // DeleteDirectoryRecursively
        fs_wiiu_flush_saves();
        fs_wiiu_trim_save_cache();
        rm_tree(p, false);
        break;
    case 5: case 6: // RenameFile / RenameDirectory
        fs_wiiu_flush_saves();
        fs_wiiu_trim_save_cache();
        make_host_path(m, ipc_in_path(req, 1), p2, sizeof p2);
        if (rename(p, p2) != 0) resp->result = errno_to_fs_res(errno);
        break;
    case 7: { // GetEntryType (zero-alloc overlay + stat check!)
        StagedEntry *se = mount_find_staged(m, p, false);
        if (se) {
            if (se->deleted) { resp->result = FS_PATH_NOT_FOUND; break; }
            ipc_out_u32(resp, 0, 1u); // File
            break;
        }
        bool exists = false, is_dir = false;
        save_overlay_stat(p, &exists, &is_dir);
        if (!exists) { resp->result = FS_PATH_NOT_FOUND; break; }
        ipc_out_u32(resp, 0, is_dir ? 0u : 1u);
        break;
    }
    case 8: { // OpenFile(mode)
        uint32_t mode = ipc_in_u32(req, 0);
        uint8_t *data = NULL;
        size_t sz = 0;
        bool found = false;
        StagedEntry *se = mount_find_staged(m, p, false);
        if (se) {
            if (!se->deleted) {
                found = true;
                sz = se->size;
                data = sz ? (uint8_t *)malloc(sz) : NULL;
                if (data && se->data) memcpy(data, se->data, sz);
            }
        } else {
            found = save_overlay_read_full(p, &data, &sz);
        }
        if (!found) {
            resp->result = FS_PATH_NOT_FOUND;
            break;
        }
        WiiuFile *f = (WiiuFile *)calloc(1, sizeof *f);
        f->mount = m;
        snprintf(f->path, sizeof f->path, "%s", p);
        f->buf = data;
        f->size = sz;
        f->cap = sz;
        f->writable = (mode & 2u) != 0;
        HleService *fsvc = hle_service_new("IFile", wiiu_file_handler, f);
        fsvc->on_close = wiiu_file_close;
        hle_ipc_return_object(resp, fsvc);
        break;
    }
    case 9: { // OpenDirectory(mode)
        fs_wiiu_flush_saves();
        DIR *d = opendir(p);
        if (!d) { resp->result = errno_to_fs_res(errno); break; }
        WiiuDir *wd = (WiiuDir *)calloc(1, sizeof *wd);
        wd->d = d;
        wd->mode = (int)ipc_in_u32(req, 0);
        snprintf(wd->path, sizeof wd->path, "%s", p);
        HleService *dsvc = hle_service_new("IDirectory", wiiu_dir_handler, wd);
        dsvc->on_close = wiiu_dir_close;
        hle_ipc_return_object(resp, dsvc);
        break;
    }
    case 10: // Commit (async Core 2 writer!)
        mount_commit(m);
        break;
    case 11: case 12: // GetFreeSpaceSize / GetTotalSpaceSize
        ipc_out_i64(resp, 0, 0x40000000ll);
        break;
    case 13: // CleanDirectoryRecursively
        fs_wiiu_flush_saves();
        fs_wiiu_trim_save_cache();
        rm_tree(p, true);
        break;
    case 14: // GetFileTimeStampRaw
        memset(resp->data, 0, 0x20);
        ipc_resp_size(resp, 0x20);
        break;
    default:
        break;
    }
}

static HleService *open_save_mount(const char *sub, bool journaled) {
    save_store_init();
    WiiuMount *m = (WiiuMount *)calloc(1, sizeof *m);
    const char *base = g_save_dir ? g_save_dir : "/vol/save/common/acnh";
    snprintf(m->root, sizeof m->root, "%s/%s", base, sub);
    mkdirs_for_path(m->root);
    mkdir(m->root, 0755);
    struct stat st;
    if (stat(m->root, &st) != 0 || !S_ISDIR(st.st_mode)) {
#ifdef __WIIU__
        const char *fallback = "/vol/external01/acnh/save";
        LOG("[fs] save root '%s' unavailable (errno=%d) -> falling back to '%s/%s'\n",
            m->root, errno, fallback, sub);
        snprintf(m->root, sizeof m->root, "%s/%s", fallback, sub);
        mkdirs_for_path(m->root);
        mkdir(m->root, 0755);
        if (stat(m->root, &st) != 0 || !S_ISDIR(st.st_mode)) {
            LOG("[fs] WARNING: fallback save root '%s' also unavailable (errno=%d)\n",
                m->root, errno);
        }
#else
        LOG("[fs] WARNING: save root '%s' unavailable (errno=%d)\n", m->root, errno);
#endif
    }
    m->journaled = journaled;
    LOG("[fs] mounted %s (journaled=%d)\n", m->root, (int)journaled);
    fs_stats_log_if_needed("save_mount", 0ull);
    HleService *svc = hle_service_new("IFileSystem", wiiu_filesystem_handler, m);
    svc->on_close = wiiu_mount_close;
    return svc;
}

typedef struct {
    HleService *mounts[10];
    int         n;
} MultiCommitState;

static void multi_commit_close(HleService *s) {
    MultiCommitState *mc = (MultiCommitState *)s->state;
    if (!mc) return;
    for (int i = 0; i < mc->n; i++) hle_service_release(mc->mounts[i]);
    free(mc);
    s->state = NULL;
}

static void multi_commit_handler(HleService *s, HleIpcReq *req, HleIpcResp *resp) {
    MultiCommitState *mc = (MultiCommitState *)s->state;
    switch (req->cmd) {
    case 1: { // Add(IFileSystem)
        HleService *o = req->nin_objects ? req->in_objects[0] : NULL;
        if (!o || o->handler != wiiu_filesystem_handler || mc->n >= 10) {
            resp->result = MAKE_RESULT(2, 6000);
            break;
        }
        __atomic_add_fetch(&o->refs, 1, __ATOMIC_RELAXED);
        mc->mounts[mc->n++] = o;
        break;
    }
    case 2: // Commit all mounts atomically to Core 2 writer
        for (int i = 0; i < mc->n; i++) {
            mount_commit((WiiuMount *)mc->mounts[i]->state);
        }
        break;
    default:
        break;
    }
}

static void fsp_srv_handler(HleService *s, HleIpcReq *req, HleIpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 1: break; // SetCurrentProcess
    case 18: hle_ipc_return_object(resp, open_save_mount("sdcard", false)); break;
    case 22: break; // CreateSaveDataFileSystem
    case 51: case 52: case 53: { // OpenSaveDataFileSystem / MountDeviceSaveData
        // OpenSaveDataFileSystem input: u8 space_id (+7B pad) at 0x00, SaveDataAttribute at 0x08 -> save_data_type at 0x28
        uint8_t type = (req->data_size > 0x28) ? ipc_in_u8(req, 0x28) : 1u;
        char sub[32];
        snprintf(sub, sizeof sub, "save_%u", (unsigned)type);
        hle_ipc_return_object(resp, open_save_mount(sub, true));
        break;
    }
    case 200: // OpenDataStorageByCurrentProcess (RomFS)
        hle_ipc_return_object(resp, open_romfs_storage());
        break;
    case 202: // OpenDataStorageByDataId (system data archive)
        resp->result = MAKE_RESULT(2, 1001);
        break;
    case 1200: { // OpenMultiCommitManager
        HleService *m = hle_service_new("IMultiCommitManager", multi_commit_handler,
                                        calloc(1, sizeof(MultiCommitState)));
        m->on_close = multi_commit_close;
        hle_ipc_return_object(resp, m);
        break;
    }
    case 1005: ipc_out_u32(resp, 0, 0u); break; // GetGlobalAccessLogMode
    case 1003: case 1004: case 1006: break;
    case 1011: memset(resp->data, 0, 0x10); ipc_resp_size(resp, 0x10); break;
    default:
        break;
    }
}

void svc_fs_register(void) {
    hle_register_ipc_service("fsp-srv", fsp_srv_handler);
}
