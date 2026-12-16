// Wave-A Stage-3 TSan / ASan / UBSan 3-Thread SMP Concurrency Verification:
// Exercises the exact t22 fanout_lock + coarse_chunks stack-snapshot + worker
// wakeup/teardown/quarantine protocol from runtime/hle/game_hot_hle_t22_render_smp.c
// across 10,000+ iterations (including simulated timeout quarantine & rapid re-use),
// proving zero data races and zero UAF.
#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <wut_mock_pthread.h>

// ---- Atomic helpers matching game_hot_hle_t22_render_smp.c ----
static inline uint32_t t22_host_load_acq32(const volatile uint32_t *p) {
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}
static inline void t22_host_store_rel32(volatile uint32_t *p, uint32_t v) {
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
}
static inline uint32_t t22_host_cas32(volatile uint32_t *p, uint32_t expected, uint32_t desired) {
    return __atomic_compare_exchange_n(p, &expected, desired, false,
                                       __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) ? 1u : 0u;
}
static inline uint32_t t22_host_fetch_add32(volatile uint32_t *p, uint32_t v) {
    return __atomic_fetch_add(p, v, __ATOMIC_ACQ_REL);
}
static inline uint32_t t22_host_fetch_or32(volatile uint32_t *p, uint32_t v) {
    return __atomic_fetch_or(p, v, __ATOMIC_ACQ_REL);
}
static inline uint32_t t22_host_fetch_and32(volatile uint32_t *p, uint32_t v) {
    return __atomic_fetch_and(p, v, __ATOMIC_ACQ_REL);
}

static void host_sleep_ns(uint64_t ns) {
    struct timespec req;
    req.tv_sec  = (time_t)(ns / 1000000000ull);
    req.tv_nsec = (long)(ns % 1000000000ull);
    nanosleep(&req, NULL);
}

// ---- Exact t22 pool & coarse chunk structs ----
#define T22_HELPER_COUNT      3u
#define T22_MAX_COARSE_CHUNKS 6u

typedef struct T22CoarseChunk {
    uint32_t          sort_key;
    uint32_t          step_cnt;
    uint32_t          step_ids[8];
    uint32_t          dm_lo;
    uint32_t          dm_hi;
    uint64_t          dl_va;
    uint64_t          dirty_tex;
    volatile uint32_t owner_cid;
    volatile uint32_t ran;
} T22CoarseChunk;

// Dynamically heap-allocated per-wave payload so ASan immediately flags any UAF
// if a quarantined helper or post-unlock stack-snapshot path ever dereferences freed state!
typedef struct T22WavePayload {
    uint64_t wave_id;
    uint32_t magic;
    uint32_t chunk_seed[T22_MAX_COARSE_CHUNKS];
} T22WavePayload;

#define T22_WAVE_MAGIC_LIVE 0x54323257u /* "T22W" */
#define T22_WAVE_MAGIC_DEAD 0xDEAD2257u

typedef struct T22ActiveCoarseCtx {
    uintptr_t owner_cpu;
    uint32_t  depth;
} T22ActiveCoarseCtx;

typedef struct __attribute__((aligned(64))) T22HelperSlot {
    OSThread          host;
    OSMutex           mtx;
    OSCondition       cv;
    bool              sync_inited;
    uint32_t          helper_idx;
    uint32_t          sw_core;
    volatile uint32_t work_gen;
    volatile uint32_t done_gen;
    volatile uint32_t sleeping;
    volatile uint32_t started;
    volatile uint32_t in_flight;
    volatile uint32_t in_flight_gen;
    volatile uint32_t inject_stall_gen; // Test hook: simulate timeout on specific work_gen
} T22HelperSlot;

typedef struct __attribute__((aligned(64))) T22RenderSmpPool {
    volatile uint32_t core_active_mask;
    volatile uint32_t quarantined_mask;
    volatile uint32_t fanout_lock;
    volatile uint32_t init_state;
    volatile uint32_t shutdown_flag;
    volatile uint32_t in_layer_fanout;

    // Shared wave descriptor (protected by fanout_lock + quarantined_mask == 0)
    T22WavePayload   *wave_payload;
    uint32_t          coarse_n_chunks;
    volatile uint32_t coarse_next_chunk;
    uint32_t          coarse_step_ptr;
    uint32_t          display_arg2;
    uint32_t          display_arg5;
    T22CoarseChunk    coarse_chunks[T22_MAX_COARSE_CHUNKS];
    T22ActiveCoarseCtx active_coarse[T22_HELPER_COUNT];

    T22HelperSlot     helpers[T22_HELPER_COUNT];

    // Atomic diagnostic counters
    volatile uint32_t stat_waves;
    volatile uint32_t stat_helper_chunks;
    volatile uint32_t stat_snapshot_fastpaths;
    volatile uint32_t stat_timeouts;
    volatile uint32_t stat_reaps;
    volatile uint32_t stat_serial_fallbacks;
    volatile uint32_t stat_lock_contentions;
} T22RenderSmpPool;

static T22RenderSmpPool s_pool;
static volatile uint64_t g_helper_timeout_ns = 300000ull; // 300 us for fast deterministic timeout testing

static void free_wave_payload(T22WavePayload **pp) {
    if (*pp) {
        assert((*pp)->magic == T22_WAVE_MAGIC_LIVE);
        (*pp)->magic = T22_WAVE_MAGIC_DEAD;
        free(*pp);
        *pp = NULL;
    }
}

static uint32_t t22_reap_quarantined_helpers(T22RenderSmpPool *p) {
    uint32_t qmask = t22_host_load_acq32(&p->quarantined_mask);
    if (qmask == 0u) return 0u;
    for (uint32_t cid = 0u; cid < T22_HELPER_COUNT; cid++) {
        if ((qmask & (1u << cid)) == 0u) continue;
        T22HelperSlot *h = &p->helpers[cid];
        if (t22_host_load_acq32(&h->done_gen) == t22_host_load_acq32(&h->in_flight_gen)) {
            t22_host_store_rel32(&h->in_flight, 0u);
            t22_host_fetch_and32(&p->core_active_mask, ~(1u << cid));
            t22_host_fetch_and32(&p->quarantined_mask, ~(1u << cid));
            t22_host_fetch_add32(&p->stat_reaps, 1u);
        }
    }
    uint32_t rem = t22_host_load_acq32(&p->quarantined_mask);
    if (rem == 0u && p->wave_payload != NULL) {
        // Safe to free deferred quarantined wave payload now that ALL quarantined helpers retired!
        free_wave_payload(&p->wave_payload);
    }
    return rem;
}

static void t22_quarantine_helper(T22RenderSmpPool *p, T22HelperSlot *h, uint32_t want_gen) {
    t22_host_store_rel32(&h->in_flight_gen, want_gen);
    t22_host_store_rel32(&h->in_flight, 1u);
    t22_host_fetch_or32(&p->quarantined_mask, 1u << h->helper_idx);
    t22_host_fetch_add32(&p->stat_timeouts, 1u);
}

static int t22_wait_helper_done(T22RenderSmpPool *p, T22HelperSlot *h, uint32_t want) {
    uint32_t spin = 0u;
    uint64_t wait_t0 = 0ull;
    uint64_t timeout_ns = __atomic_load_n(&g_helper_timeout_ns, __ATOMIC_ACQUIRE);
    while (t22_host_load_acq32(&h->done_gen) != want) {
        if (t22_host_load_acq32(&p->shutdown_flag) != 0u) {
            return 0;
        }
        if ((++spin & 63u) == 0u) {
            uint64_t now = wut_mock_now_ns();
            if (wait_t0 == 0ull) {
                wait_t0 = now;
            } else if (now >= wait_t0 && (now - wait_t0) >= timeout_ns) {
                return 0;
            }
            if (spin >= 256u) {
                host_sleep_ns(20000ull);
                spin = 0u;
            }
        }
    }
    return 1;
}

static uint64_t exec_chunk_pure(const T22CoarseChunk *ch, uint32_t seed, uint32_t arg2, uint32_t arg5) {
    uint64_t acc = ((uint64_t)ch->sort_key << 32) ^ (uint64_t)seed ^ ((uint64_t)arg2 << 8) ^ (uint64_t)arg5;
    for (uint32_t i = 0u; i < ch->step_cnt && i < 8u; i++) {
        for (uint32_t rep = 0u; rep < 32u; rep++) {
            acc = (acc * 1315423911ull) ^ (uint64_t)ch->step_ids[i] ^ (uint64_t)(ch->dm_lo + i + rep);
        }
    }
    return acc | 1ull;
}

static int t22_helper_thread_main(int argc, const char **argv) {
    (void)argc;
    T22HelperSlot *h = (T22HelperSlot *)(void *)argv;
    T22RenderSmpPool *p = &s_pool;

    uint32_t seen_gen = 0u;
    t22_host_store_rel32(&h->started, 1u);

    for (;;) {
        uint32_t woke = 0u;
        if (t22_host_load_acq32(&h->work_gen) != seen_gen ||
            t22_host_load_acq32(&p->shutdown_flag) != 0u) {
            woke = 1u;
        } else if (t22_host_load_acq32(&p->in_layer_fanout) != 0u) {
            uint64_t t0 = wut_mock_now_ns();
            for (uint32_t spin = 0u; spin < 64u; spin++) {
                if (t22_host_load_acq32(&h->work_gen) != seen_gen ||
                    t22_host_load_acq32(&p->shutdown_flag) != 0u) {
                    woke = 1u;
                    break;
                }
                if (t22_host_load_acq32(&p->in_layer_fanout) == 0u ||
                    (wut_mock_now_ns() - t0) >= 25000ull) {
                    break;
                }
            }
        }

        if (woke == 0u) {
            OSLockMutex(&h->mtx);
            t22_host_store_rel32(&h->sleeping, 1u);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            while (t22_host_load_acq32(&h->work_gen) == seen_gen &&
                   t22_host_load_acq32(&p->shutdown_flag) == 0u) {
                OSWaitCond(&h->cv, &h->mtx);
            }
            t22_host_store_rel32(&h->sleeping, 0u);
            OSUnlockMutex(&h->mtx);
        }

        if (t22_host_load_acq32(&p->shutdown_flag) != 0u) {
            return 0;
        }

        uint32_t target_gen = t22_host_load_acq32(&h->work_gen);
        if (target_gen == seen_gen) continue;
        seen_gen = target_gen;

        // Deterministic stall injection to exercise quarantine + deferred wave_payload safety!
        if (t22_host_load_acq32(&h->inject_stall_gen) == seen_gen) {
            host_sleep_ns(1200000ull); // 1.2 ms > 300 us timeout -> triggers quarantine!
        }

        // Verify live wave payload (ASan catches UAF if coordinator freed early!)
        const T22WavePayload *wp = p->wave_payload;
        assert(wp != NULL && wp->magic == T22_WAVE_MAGIC_LIVE);

        uint32_t n_chunks = p->coarse_n_chunks;
        uint32_t arg2     = p->display_arg2;
        uint32_t arg5     = p->display_arg5;
        uint32_t ran      = 0u;
        for (;;) {
            uint32_t ci = t22_host_fetch_add32(&p->coarse_next_chunk, 1u);
            if (ci >= n_chunks) break;
            T22CoarseChunk *ch = &p->coarse_chunks[ci];
            ch->dl_va     = 0ull;
            ch->dirty_tex = 0ull;
            t22_host_store_rel32(&ch->owner_cid, h->sw_core);
            t22_host_store_rel32(&ch->ran, 0u);

            uint64_t dl = exec_chunk_pure(ch, wp->chunk_seed[ci], arg2, arg5);
            ch->dirty_tex = (1ull << (ci & 63u)) | (1ull << (h->sw_core + 8u));
            ch->dl_va     = dl;
            t22_host_store_rel32(&ch->ran, 1u);
            ran++;
        }
        if (ran > 0u) {
            t22_host_fetch_add32(&p->stat_helper_chunks, ran);
        }

        // Release-publish completion to coordinator
        t22_host_store_rel32(&h->done_gen, seen_gen);
    }
}

static void t22_pool_init(uint32_t helper_mask) {
    memset(&s_pool, 0, sizeof(s_pool));
    for (uint32_t i = 0u; i < T22_HELPER_COUNT; i++) {
        if ((helper_mask & (1u << i)) == 0u) continue;
        T22HelperSlot *h = &s_pool.helpers[i];
        h->helper_idx = i;
        h->sw_core    = i;
        OSInitMutex(&h->mtx);
        OSInitCond(&h->cv);
        h->sync_inited = true;
        assert(OSCreateThread(&h->host, t22_helper_thread_main, 0, (char *)(void *)h,
                              NULL, 0, 13, (uint16_t)(1u << i)));
        assert(OSResumeThread(&h->host) == 1);
    }
    for (uint32_t i = 0u; i < T22_HELPER_COUNT; i++) {
        if ((helper_mask & (1u << i)) == 0u) continue;
        while (t22_host_load_acq32(&s_pool.helpers[i].started) == 0u) {
            host_sleep_ns(10000ull);
        }
    }
    t22_host_store_rel32(&s_pool.init_state, 2u);
}

static void t22_pool_shutdown(uint32_t helper_mask) {
    if (t22_host_load_acq32(&s_pool.init_state) != 2u) return;
    // Wait out any quarantined helper before tearing down wave payload
    while (t22_reap_quarantined_helpers(&s_pool) != 0u) {
        host_sleep_ns(50000ull);
    }
    t22_host_store_rel32(&s_pool.in_layer_fanout, 0u);
    t22_host_store_rel32(&s_pool.shutdown_flag, 1u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (uint32_t i = 0u; i < T22_HELPER_COUNT; i++) {
        if ((helper_mask & (1u << i)) == 0u) continue;
        T22HelperSlot *h = &s_pool.helpers[i];
        if (h->sync_inited) {
            OSLockMutex(&h->mtx);
            OSSignalCond(&h->cv);
            OSUnlockMutex(&h->mtx);
        }
        OSJoinThread(&h->host, NULL);
        if (h->sync_inited) {
            pthread_cond_destroy(&h->cv.cv);
            pthread_mutex_destroy(&h->mtx.m);
            h->sync_inited = false;
        }
        h->in_flight     = 0u;
        h->in_flight_gen = 0u;
    }
    free_wave_payload(&s_pool.wave_payload);
    t22_host_store_rel32(&s_pool.init_state, 0u);
    s_pool.core_active_mask = 0u;
    s_pool.quarantined_mask = 0u;
    s_pool.fanout_lock      = 0u;
    s_pool.in_layer_fanout  = 0u;
}

static void wake_helper(T22HelperSlot *h, uint32_t *out_wg) {
    uint32_t wg = h->work_gen + 1u;
    *out_wg = wg;
    t22_host_store_rel32(&h->work_gen, wg);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (t22_host_load_acq32(&h->sleeping) != 0u) {
        OSLockMutex(&h->mtx);
        OSSignalCond(&h->cv);
        OSUnlockMutex(&h->mtx);
    }
}

// Run one exact coarse multi-chunk wave (including stack-snapshot zero-helper fastpath,
// late-join helper wakeups, timeout quarantine, and deterministic ordered commit).
static void run_coarse_wave(uint32_t caller_cid, uint32_t available_helper_mask,
                            uint64_t wave_id, uint32_t n_chunks,
                            bool zero_helper_snapshot_mode, bool inject_timeout) {
    T22RenderSmpPool *p = &s_pool;
    assert(n_chunks >= 2u && n_chunks <= T22_MAX_COARSE_CHUNKS);

    bool has_lock = (t22_host_cas32(&p->fanout_lock, 0u, 1u) != 0u);
    if (!has_lock) {
        t22_host_fetch_add32(&p->stat_lock_contentions, 1u);
        t22_host_fetch_add32(&p->stat_serial_fallbacks, 1u);
        return;
    }

    if (t22_reap_quarantined_helpers(p) != 0u) {
        // Quarantined helper still in-flight: NEVER overwrite s_pool wave descriptors!
        t22_host_store_rel32(&p->fanout_lock, 0u);
        t22_host_fetch_add32(&p->stat_serial_fallbacks, 1u);
        return;
    }

    // Allocate fresh heap payload for this wave (ASan guards every access!)
    assert(p->wave_payload == NULL);
    T22WavePayload *wp = (T22WavePayload *)calloc(1, sizeof(*wp));
    assert(wp != NULL);
    wp->wave_id = wave_id;
    wp->magic   = T22_WAVE_MAGIC_LIVE;
    for (uint32_t ci = 0u; ci < n_chunks; ci++) {
        wp->chunk_seed[ci] = (uint32_t)(wave_id * 31u + ci * 17u + caller_cid);
        T22CoarseChunk *ch = &p->coarse_chunks[ci];
        memset(ch, 0, sizeof(*ch));
        ch->sort_key = 100u + ci;
        ch->step_cnt = 4u;
        for (uint32_t k = 0u; k < 4u; k++) {
            ch->step_ids[k] = (uint32_t)(ci * 4u + k);
        }
        ch->dm_lo = ci * 10u;
        ch->dm_hi = ci * 10u + 8u;
    }
    p->wave_payload    = wp;
    p->coarse_n_chunks = n_chunks;
    p->coarse_step_ptr = (uint32_t)(0x02000000u + (wave_id & 0xFFFu));
    p->display_arg2    = 1u;
    p->display_arg5    = (uint32_t)(wave_id & 1u);
    t22_host_store_rel32(&p->coarse_next_chunk, 1u); // Chunk 0 reserved for caller
    t22_host_store_rel32(&p->in_layer_fanout, 1u);

    uint32_t active_helpers_mask = 0u;
    uint32_t helper_want_gen[T22_HELPER_COUNT] = { 0u, 0u, 0u };

    if (!zero_helper_snapshot_mode) {
        // Claim eligible helpers in core_active_mask
        for (uint32_t cid = 0u; cid < T22_HELPER_COUNT; cid++) {
            if (cid == caller_cid || (available_helper_mask & (1u << cid)) == 0u) continue;
            uint32_t bit = 1u << cid;
            if ((t22_host_fetch_or32(&p->core_active_mask, bit) & bit) == 0u) {
                T22HelperSlot *h = &p->helpers[cid];
                uint32_t next_wg = h->work_gen + 1u;
                if (inject_timeout && active_helpers_mask == 0u) {
                    t22_host_store_rel32(&h->inject_stall_gen, next_wg);
                }
                active_helpers_mask |= bit;
                wake_helper(h, &helper_want_gen[cid]);
            }
        }
    }

    // Caller runs Chunk 0 in open dl_all
    uint64_t expected_acc = 0ull;
    expected_acc ^= exec_chunk_pure(&p->coarse_chunks[0], wp->chunk_seed[0], p->display_arg2, p->display_arg5);
    t22_host_store_rel32(&p->coarse_chunks[0].owner_cid, caller_cid);
    t22_host_store_rel32(&p->coarse_chunks[0].ran, 2u);
    if (active_helpers_mask != 0u && (wave_id & 3u) == 0u) {
        sched_yield(); // Give helper threads genuine concurrent overlap on coarse_next_chunk!
    }

    uint32_t caller_dl_all_open = 1u;
    uint32_t caller_prefix_hi   = 1u;

    for (;;) {
        uint32_t ci = t22_host_fetch_add32(&p->coarse_next_chunk, 1u);
        if (ci >= n_chunks) break;

        if (caller_dl_all_open && ci == caller_prefix_hi) {
            // Exact t22 W71 stack-snapshot fast-path:
            // Snapshot final chunk onto stack BEFORE releasing fanout_lock, NEVER touch p after unlock!
            if (active_helpers_mask == 0u && (ci + 1u) >= n_chunks && has_lock) {
                T22CoarseChunk local_ch = p->coarse_chunks[ci];
                uint32_t local_seed     = p->wave_payload->chunk_seed[ci];
                uint32_t local_arg2     = p->display_arg2;
                uint32_t local_arg5     = p->display_arg5;
                free_wave_payload(&p->wave_payload);
                t22_host_store_rel32(&p->in_layer_fanout, 0u);
                t22_host_store_rel32(&p->fanout_lock, 0u);
                has_lock = false;

                // Per-core active_coarse slot (indexed strictly by caller_cid -> zero cross-core race!)
                p->active_coarse[caller_cid].owner_cpu = (uintptr_t)&local_ch;
                uint64_t local_dl = exec_chunk_pure(&local_ch, local_seed, local_arg2, local_arg5);
                assert(local_dl != 0ull);
                p->active_coarse[caller_cid].owner_cpu = 0u;
                caller_prefix_hi = ci + 1u;
                t22_host_fetch_add32(&p->stat_snapshot_fastpaths, 1u);
                break;
            }
            expected_acc ^= exec_chunk_pure(&p->coarse_chunks[ci], wp->chunk_seed[ci], p->display_arg2, p->display_arg5);
            t22_host_store_rel32(&p->coarse_chunks[ci].owner_cid, caller_cid);
            t22_host_store_rel32(&p->coarse_chunks[ci].ran, 2u);
            caller_prefix_hi = ci + 1u;
        } else {
            caller_dl_all_open = 0u;
            T22CoarseChunk *ch = &p->coarse_chunks[ci];
            t22_host_store_rel32(&ch->owner_cid, caller_cid);
            ch->dl_va     = exec_chunk_pure(ch, wp->chunk_seed[ci], p->display_arg2, p->display_arg5);
            ch->dirty_tex = 1ull << (ci & 63u);
            t22_host_store_rel32(&ch->ran, 1u);
        }
    }

    if (has_lock) {
        t22_host_store_rel32(&p->in_layer_fanout, 0u);
    }

    uint32_t timed_out_mask = 0u;
    if (active_helpers_mask != 0u) {
        for (uint32_t cid = 0u; cid < T22_HELPER_COUNT; cid++) {
            if ((active_helpers_mask & (1u << cid)) == 0u) continue;
            T22HelperSlot *h = &p->helpers[cid];
            if (t22_wait_helper_done(p, h, helper_want_gen[cid])) {
                t22_host_fetch_and32(&p->core_active_mask, ~(1u << cid));
            } else {
                t22_quarantine_helper(p, h, helper_want_gen[cid]);
                timed_out_mask |= (1u << cid);
            }
        }
        __atomic_thread_fence(__ATOMIC_ACQUIRE);

        // Deterministic ordered commit of chunks caller_prefix_hi .. n_chunks-1
        uint64_t merged_dirty = 0ull;
        for (uint32_t ci = caller_prefix_hi; ci < n_chunks; ci++) {
            T22CoarseChunk *ch = &p->coarse_chunks[ci];
            uint32_t ocid = t22_host_load_acq32(&ch->owner_cid);
            uint32_t r    = t22_host_load_acq32(&ch->ran);
            if (ocid < T22_HELPER_COUNT && (timed_out_mask & (1u << ocid)) != 0u) {
                t22_host_fetch_add32(&p->stat_serial_fallbacks, 1u);
                continue;
            }
            if (r == 1u) {
                merged_dirty |= ch->dirty_tex;
                assert(ch->dl_va != 0ull);
            } else if (timed_out_mask == 0u) {
                // Clean unrun chunk -> run serially
                ch->dl_va = exec_chunk_pure(ch, wp->chunk_seed[ci], p->display_arg2, p->display_arg5);
                assert(ch->dl_va != 0ull);
            }
        }
        (void)merged_dirty;
    }

    // Free wave_payload ONLY if no helper is still quarantined reading it!
    if (has_lock) {
        if (timed_out_mask == 0u) {
            free_wave_payload(&p->wave_payload);
        }
        t22_host_store_rel32(&p->fanout_lock, 0u);
    }
    t22_host_fetch_add32(&p->stat_waves, 1u);
    (void)expected_acc;
}

// ---- Phase B: 2 Concurrent Coordinators + 1 Shared Helper (3 threads total) ----
typedef struct CoordArg {
    uint32_t caller_cid;
    uint32_t iters;
} CoordArg;

static void *phase_b_coordinator(void *arg) {
    CoordArg *ca = (CoordArg *)arg;
    for (uint32_t i = 0u; i < ca->iters; i++) {
        // Alternate between stack-snapshot zero-helper mode (to hammer post-unlock race window!)
        // and shared-helper fan-out mode (with periodic timeout quarantine).
        bool snap_mode      = ((i & 3u) == 0u);
        bool inject_timeout = (!snap_mode && ca->caller_cid == 0u && (i % 600u) == 300u);
        uint32_t n_chunks   = 2u + (i % (T22_MAX_COARSE_CHUNKS - 1u));
        run_coarse_wave(ca->caller_cid, (1u << 1u), ((uint64_t)ca->caller_cid << 32) | i,
                        n_chunks, snap_mode, inject_timeout);
        if (inject_timeout) {
            host_sleep_ns(1500000ull); // Let stalled helper finish so subsequent waves re-enter SMP mode
        }
    }
    return NULL;
}

int main(void) {
    uint64_t total_iters = 0ull;

    // ------------------------------------------------------------------------
    // Phase A: 1 Coordinator (Core 1) + 2 Persistent Helpers (Core 0 & Core 2)
    //          = 3 concurrent threads, 6,000 iterations incl. timeout quarantine
    // ------------------------------------------------------------------------
    const uint32_t mask_a = (1u << 1u) | (1u << 2u);
    t22_pool_init(mask_a);
    for (uint32_t i = 0u; i < 6000u; i++) {
        bool snap_mode      = ((i % 7u) == 0u);
        bool inject_timeout = (!snap_mode && (i % 400u) == 200u);
        uint32_t n_chunks   = 2u + (i % (T22_MAX_COARSE_CHUNKS - 1u));
        run_coarse_wave(0u, mask_a, (uint64_t)i, n_chunks, snap_mode, inject_timeout);
        if (inject_timeout) {
            // Immediately hit rapid follow-up waves while helper is quarantined,
            // exercising quarantine fallback + reaping + deferred payload free!
            for (uint32_t k = 0u; k < 4u; k++) {
                run_coarse_wave(0u, mask_a, 100000ull + i * 8u + k, 3u, false, false);
            }
            // Wait for stalled helper to finish & be reaped so rapid re-use immediately follows!
            while (t22_reap_quarantined_helpers(&s_pool) != 0u) {
                host_sleep_ns(50000ull);
            }
        }
        total_iters++;
    }
    // Wait until all quarantined helpers finish and reap cleanly
    while (t22_reap_quarantined_helpers(&s_pool) != 0u) {
        host_sleep_ns(50000ull);
    }
    uint32_t phase_a_timeouts  = t22_host_load_acq32(&s_pool.stat_timeouts);
    uint32_t phase_a_reaps     = t22_host_load_acq32(&s_pool.stat_reaps);
    uint32_t phase_a_snapshots = t22_host_load_acq32(&s_pool.stat_snapshot_fastpaths);
    uint32_t phase_a_hchunks   = t22_host_load_acq32(&s_pool.stat_helper_chunks);
    assert(phase_a_timeouts >= 10u);
    assert(phase_a_reaps == phase_a_timeouts);
    assert(phase_a_snapshots >= 500u);
    assert(phase_a_hchunks >= 100u);
    assert(t22_host_load_acq32(&s_pool.core_active_mask) == 0u);
    assert(t22_host_load_acq32(&s_pool.quarantined_mask) == 0u);
    assert(t22_host_load_acq32(&s_pool.fanout_lock) == 0u);
    t22_pool_shutdown(mask_a);

    // ------------------------------------------------------------------------
    // Phase B: 2 Concurrent Coordinators (Core 1 & Core 2) + 1 Shared Helper (Core 0)
    //          = 3 concurrent threads, 4,000 iterations hammering fanout_lock +
    //          stack-snapshot unlock race window
    // ------------------------------------------------------------------------
    const uint32_t mask_b = (1u << 1u);
    t22_pool_init(mask_b);
    CoordArg arg0 = { .caller_cid = 0u, .iters = 2000u };
    CoordArg arg2 = { .caller_cid = 2u, .iters = 2000u };
    pthread_t th0, th2;
    assert(pthread_create(&th0, NULL, phase_b_coordinator, &arg0) == 0);
    assert(pthread_create(&th2, NULL, phase_b_coordinator, &arg2) == 0);
    pthread_join(th0, NULL);
    pthread_join(th2, NULL);
    total_iters += 4000ull;

    while (t22_reap_quarantined_helpers(&s_pool) != 0u) {
        host_sleep_ns(50000ull);
    }
    uint32_t phase_b_timeouts    = t22_host_load_acq32(&s_pool.stat_timeouts);
    uint32_t phase_b_reaps       = t22_host_load_acq32(&s_pool.stat_reaps);
    uint32_t phase_b_snapshots   = t22_host_load_acq32(&s_pool.stat_snapshot_fastpaths);
    uint32_t phase_b_contentions = t22_host_load_acq32(&s_pool.stat_lock_contentions);
    assert(phase_b_reaps == phase_b_timeouts);
    assert(phase_b_snapshots > 0u);
    assert(t22_host_load_acq32(&s_pool.core_active_mask) == 0u);
    assert(t22_host_load_acq32(&s_pool.quarantined_mask) == 0u);
    assert(t22_host_load_acq32(&s_pool.fanout_lock) == 0u);
    t22_pool_shutdown(mask_b);

    // ------------------------------------------------------------------------
    // Phase C: Rapid Pool Teardown & Re-init Cycles (20 x 50 = 1,000 waves)
    // ------------------------------------------------------------------------
    uint32_t phase_c_cycles = 20u;
    for (uint32_t cyc = 0u; cyc < phase_c_cycles; cyc++) {
        t22_pool_init(mask_a);
        for (uint32_t i = 0u; i < 50u; i++) {
            run_coarse_wave(0u, mask_a, 500000ull + cyc * 100u + i, 4u, (i & 3u) == 0u, false);
            total_iters++;
        }
        t22_pool_shutdown(mask_a);
    }

    assert(total_iters >= 10000ull);
    printf("PASS test_t22_fanout_lock_smp: iters=%llu hchunks=%u snaps=%u/%u timeouts=%u/%u contentions=%u teardown_cycles=%u\n",
           (unsigned long long)total_iters,
           (unsigned)phase_a_hchunks,
           (unsigned)phase_a_snapshots,
           (unsigned)phase_b_snapshots,
           (unsigned)phase_a_timeouts,
           (unsigned)phase_b_timeouts,
           (unsigned)phase_b_contentions,
           (unsigned)phase_c_cycles);
    return 0;
}
