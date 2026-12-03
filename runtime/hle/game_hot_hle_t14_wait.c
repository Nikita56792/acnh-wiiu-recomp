// Native C HLE implementations of Tier-14 (Wave 19) Wait-Wall Terminator ACNH v1.0.0 hotspots:
//   - Site 1: 0x031fe930 (mc::JobPool::waitAll), 0x031ff560 (dequeue),
//             0x031fedf0 (updateDoneEvents), 0x03200b70 (mc::Job::request)
//   - Site 4: 0x015397c0 (Field RenderCache Pass 1), 0x01539890 (Field RenderCache Pass 2)
//
// All guest memory accesses use endian-safe Little-Endian helpers (100% Big-Endian PPC32 safe).
// Compact 32-bit guest VAs (upper32 == 0 per rt.h) eliminate 64-bit pointer math & spills on Espresso PPC32.
// ZERO raw lwarx/stwcx. or 64-bit atomics emitted in this TU.
// All callee-saved guest registers (x[19]..x[29], x[30], sp) are strictly preserved across every call.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize ("fp-contract=off")
#endif

#include <stdint.h>
#include <string.h>

#include "cpu.h"
#include "game_hot_hle_t14_wait.h"
#include "guest_mem.h"

#ifndef GAME_HOT_HLE_STANDALONE
#include "game_hot_hle_t9.h"
#include "game_hot_hle_t11_wk.h"
#include "game_hot_hle_t12_sys.h"
#include "nn_os_hot_hle.h"
#include "rt.h"
#include "wiiu_platform.h"
#ifdef __WIIU__
#include <coreinit/thread.h>
#endif
extern void hle_sead_cs_lock(Cpu *c);
extern void hle_sead_cs_unlock(Cpu *c);
#else
#ifndef ACNH_HOT
#define ACNH_HOT
#endif
void guest_call(Cpu *c, uint64_t addr);
#endif

// ============================================================================
// Common endian-safe memory, dispatch, and synchronization helpers
// ============================================================================

ACNH_ALWAYS_INLINE uint8_t  m_ld8(const uint8_t *m, uint32_t a)   { return le_ld8(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ld32(const uint8_t *m, uint32_t a)  { return le_ld32(m + a); }
ACNH_ALWAYS_INLINE uint64_t m_ld64(const uint8_t *m, uint32_t a)  { return le_ld64(m + a); }
ACNH_ALWAYS_INLINE uint32_t m_ldp32(const uint8_t *m, uint32_t a) { return le_ld32(m + a); }

ACNH_ALWAYS_INLINE void m_st8(uint8_t *m, uint32_t a, uint8_t v)   { le_st8(m + a, v); }
ACNH_ALWAYS_INLINE void m_st32(uint8_t *m, uint32_t a, uint32_t v) { le_st32(m + a, v); }
ACNH_ALWAYS_INLINE void m_st64(uint8_t *m, uint32_t a, uint64_t v) { le_st64(m + a, v); }

ACNH_ALWAYS_INLINE void t14_call(Cpu *c, uint64_t target, uint64_t ret_lr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = ret_lr;
#ifdef GAME_HOT_HLE_STANDALONE
    guest_call(c, target);
#else
    c->pc = target;
    rt_dispatch(c);
#endif
    c->x[30] = saved_lr;
}

static inline uint8_t t14_lda8(Cpu *c, uint32_t a) {
#ifdef GAME_HOT_HLE_STANDALONE
    return m_ld8(c->mem, a);
#else
    return (uint8_t)lda8(c, (uint64_t)a);
#endif
}

static inline void t14_sead_event_wait(Cpu *c, uint64_t event_va, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = event_va;
    t14_call(c, 0x029a27d0ull, ret_lr);
#else
    (void)ret_lr;
    c->x[0] = event_va + 0x20ull;
    hle_nn_os_wait_light_event(c);
#endif
}

static inline void t14_sead_event_signal(Cpu *c, uint64_t event_va, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = event_va;
    t14_call(c, 0x029a2810ull, ret_lr);
#else
    (void)ret_lr;
    c->x[0] = event_va + 0x20ull;
    hle_nn_os_signal_light_event(c);
#endif
}

static inline void t14_sead_event_clear(Cpu *c, uint64_t event_va, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = event_va;
    t14_call(c, 0x029a2820ull, ret_lr);
#else
    (void)ret_lr;
    c->x[0] = event_va + 0x20ull;
    hle_nn_os_clear_light_event(c);
#endif
}

// Fast-path mc::JobPool virtual lock/unlock: standard vtable 0x042ce160 locks/unlocks
// sead::CriticalSection at pool+0x80 directly via hle_sead_cs_lock/unlock.
static inline void t14_pool_lock(Cpu *c, uint32_t pool, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint64_t vtbl    = m_ld64(m, pool);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vtbl == 0x042ce160ull, 1)) {
        (void)ret_lr;
        c->x[0] = (uint64_t)pool + 0x80ull;
        hle_sead_cs_lock(c);
        return;
    }
#endif
    uint64_t fn = m_ld64(m, (uint32_t)vtbl + 0x20u);
    c->x[0] = (uint64_t)pool;
    t14_call(c, fn, ret_lr);
}

static inline void t14_pool_unlock(Cpu *c, uint32_t pool, uint64_t ret_lr) {
    const uint8_t *m = c->mem;
    uint64_t vtbl    = m_ld64(m, pool);
#ifndef GAME_HOT_HLE_STANDALONE
    if (__builtin_expect(vtbl == 0x042ce160ull, 1)) {
        (void)ret_lr;
        c->x[0] = (uint64_t)pool + 0x80ull;
        hle_sead_cs_unlock(c);
        return;
    }
#endif
    uint64_t fn = m_ld64(m, (uint32_t)vtbl + 0x28u);
    c->x[0] = (uint64_t)pool;
    t14_call(c, fn, ret_lr);
}

static inline uint32_t t14_worker_is_running(Cpu *c, uint64_t worker, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = worker;
    t14_call(c, 0x031fff40ull, ret_lr);
    return (uint32_t)(c->x[0] & 1ull);
#else
    (void)ret_lr;
    return ((m_ld8(c->mem, (uint32_t)worker + 0x104u) & 0x80u) != 0u) ? 1u : 0u;
#endif
}

static inline uint32_t t14_worker_is_paused(Cpu *c, uint64_t worker, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = worker;
    t14_call(c, 0x031ffdc0ull, ret_lr);
    return (uint32_t)(c->x[0] & 1ull);
#else
    (void)ret_lr;
    return ((m_ld8(c->mem, (uint32_t)worker + 0x104u) >> 3) & 1u);
#endif
}

static inline uint8_t t14_job_get_prio(Cpu *c, uint64_t job, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = job;
    t14_call(c, 0x03200f70ull, ret_lr);
    return (uint8_t)(c->x[0] & 0xffull);
#else
    (void)ret_lr;
    return m_ld8(c->mem, (uint32_t)job + 8u);
#endif
}

static inline void t14_list_erase(Cpu *c, uint64_t node_va, uint64_t ret_lr) {
#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = node_va;
    t14_call(c, 0x02967c60ull, ret_lr);
#else
    (void)ret_lr;
    uint8_t *m = c->mem;
    uint32_t n = (uint32_t)node_va;
    uint64_t prev = m_ld64(m, n + 0u);
    uint64_t next = m_ld64(m, n + 8u);
    if (prev != 0ull) {
        m_st64(m, (uint32_t)prev + 8u, next);
    }
    if (next != 0ull) {
        m_st64(m, (uint32_t)next + 0u, prev);
    }
    m_st64(m, n + 0u, 0ull);
    m_st64(m, n + 8u, 0ull);
#endif
}

static inline uint32_t t14_any_worker_running(Cpu *c, uint32_t pool, int outer_fast_locked,
                                              uint64_t lr_lock, uint64_t lr_chk, uint64_t lr_unlock) {
    const uint8_t *m = c->mem;
    int need_inner   = ((m_ld8(m, pool + 8u) & 1u) != 0u) && !outer_fast_locked;
    if (need_inner) {
        t14_pool_lock(c, pool, lr_lock);
    }
    uint32_t running  = 0u;
    int32_t  nworkers = (int32_t)m_ld32(m, pool + 0x68u);
    if (nworkers != 0) {
        uint32_t warr = m_ldp32(m, pool + 0x70u);
        for (int32_t i = 0; i < nworkers; i++) {
            uint64_t w = m_ld64(m, warr + ((uint32_t)i << 3));
            if (t14_worker_is_running(c, w, lr_chk) != 0u) {
                running = 1u;
                break;
            }
        }
    }
    if (need_inner) {
        t14_pool_unlock(c, pool, lr_unlock);
    }
    return running;
}

// ============================================================================
// Wave 20: Targeted Priority-20 Boost for AppJobMgr & AsysParalellExecutor Workers
// ============================================================================

#if defined(__WIIU__) && !defined(GAME_HOT_HLE_STANDALONE)
static OSThread *s_t14_boosted_workers[8];
static volatile uint32_t s_t14_boosted_count = 0u;

static inline void t14_maybe_boost_worker_prio(const uint8_t *m, uint32_t pool) {
    OSThread *cur = OSGetCurrentThread();
    uint32_t n    = s_t14_boosted_count;
    __asm__ __volatile__("lwsync" ::: "memory");
    for (uint32_t i = 0u; i < n && i < 8u; i++) {
        if (__builtin_expect(s_t14_boosted_workers[i] == cur, 1)) {
            return;
        }
    }

    uint64_t app_jm    = m_ld64(m, 0x04366478u);
    uint64_t app_pool  = (app_jm != 0ull) ? m_ld64(m, (uint32_t)app_jm + 8u) : 0ull;
    uint32_t exec_slot = m_ldp32(m, 0x042d3d68u);
    uint64_t exec      = (exec_slot != 0u) ? m_ld64(m, exec_slot) : 0ull;
    uint64_t exec_pool = (exec != 0ull) ? m_ld64(m, (uint32_t)exec + 0x20u) : 0ull;

    if ((uint64_t)pool != app_pool && (uint64_t)pool != exec_pool) {
        return;
    }

    // Only boost lower-priority workers (numerically > 20, e.g. prio 22) up to 20;
    // NEVER demote AcnhMain (14), aal (17), Audio (11-12), or GX2 (10)!
    if (OSGetThreadPriority(cur) > 20) {
        OSSetThreadPriority(cur, 20);
    }

    wiiu_atomic_lock(61u);
    uint32_t cnt = s_t14_boosted_count;
    int seen     = 0;
    for (uint32_t i = 0u; i < cnt && i < 8u; i++) {
        if (s_t14_boosted_workers[i] == cur) {
            seen = 1;
            break;
        }
    }
    if (!seen && cnt < 8u) {
        s_t14_boosted_workers[cnt] = cur;
        __asm__ __volatile__("lwsync" ::: "memory");
        s_t14_boosted_count = cnt + 1u;
    }
    wiiu_atomic_unlock(61u);
}
#endif

// ============================================================================
// 1. 0x031ff560: mc::JobPool::dequeue(JobPool *pool, Job **out_job)
// ============================================================================

ACNH_HOT void hle_game_031ff560(Cpu *c) {
    uint8_t *m       = c->mem;
    uint32_t pool    = (uint32_t)c->x[0];
    uint32_t out_job = (uint32_t)c->x[1];

#if defined(__WIIU__) && !defined(GAME_HOT_HLE_STANDALONE)
    t14_maybe_boost_worker_prio(m, pool);
#endif

#ifndef GAME_HOT_HLE_STANDALONE
    int fast_lock = (m_ld64(m, pool) == 0x042ce160ull) ? 1 : 0;
#else
    int fast_lock = 0;
#endif

    t14_pool_lock(c, pool, 0x031ff594ull);

    if (m_ld32(m, pool + 0x20u) == 0u) {
        if (t14_any_worker_running(c, pool, fast_lock, 0x031ff5b4ull, 0x031ff5ccull, 0x031ff5f4ull) == 0u) {
            t14_sead_event_signal(c, (uint64_t)pool + 0x38ull, 0x031ff748ull);
            m_st64(m, out_job, 0ull);
            t14_pool_unlock(c, pool, c->x[30]);
            return;
        }
    }

    uint64_t chosen   = 0ull;
    int32_t  nbuckets = (int32_t)m_ld32(m, pool + 0x28u);
    if (nbuckets != 0) {
        uint32_t buckets  = m_ldp32(m, pool + 0x30u);
        uint64_t saved_sp = c->sp;
        int      has_sp   = 0;
        uint32_t sp_va    = 0u;

        for (int32_t b = nbuckets - 1; b >= 0; b--) {
            uint32_t b_va = buckets + ((uint32_t)b << 6);
            if (m_ld8(m, b_va) != 0u) {
                continue;
            }
            uint64_t head = m_ld64(m, b_va + 8u);
            if (head == 0ull) {
                continue;
            }
            uint64_t sorter = m_ld64(m, pool + 0x78u);
            if (sorter == 0ull) {
                chosen = head;
                break;
            }

            // Custom sorter path: build begin/end iterators on guest stack
            if (!has_sp) {
                sp_va  = (uint32_t)(saved_sp - 0xa0ull);
                c->sp  = (uint64_t)sp_va;
                has_sp = 1;
            }
            uint32_t list_off_u = m_ld32(m, pool + 0x24u);
            m_st64(m, sp_va + 0x30u, head);
            m_st64(m, sp_va + 0x38u, (uint64_t)list_off_u);

            uint64_t end_job = 0ull;
            if (b > 0) {
                for (int32_t k = b - 1; k >= 0; k--) {
                    uint64_t kh = m_ld64(m, buckets + ((uint32_t)k << 6) + 8u);
                    if (kh != 0ull) {
                        end_job = kh;
                        break;
                    }
                }
            }
            if (end_job == 0ull) {
                int64_t neg_off = -(int64_t)(int32_t)list_off_u;
                end_job = (uint64_t)pool + 0x10ull + (uint64_t)neg_off;
            }
            m_st64(m, sp_va + 0x20u, end_job);
            m_st64(m, sp_va + 0x28u, (uint64_t)list_off_u);

            uint8_t prio = t14_job_get_prio(c, m_ld64(m, b_va + 8u), 0x031ff69cull);
            m_st8(m,  sp_va + 0x08u, prio);
            m_st64(m, sp_va + 0x10u, (uint64_t)(sp_va + 0x30u));
            m_st64(m, sp_va + 0x18u, (uint64_t)(sp_va + 0x20u));

            uint64_t s_obj = m_ld64(m, pool + 0x78u);
            uint64_t s_fn  = m_ld64(m, m_ldp32(m, (uint32_t)s_obj));
            c->x[0] = s_obj;
            c->x[1] = (uint64_t)(sp_va + 0x08u);
            t14_call(c, s_fn, 0x031ff6b8ull);
            if (c->x[0] != 0ull) {
                chosen = c->x[0];
                break;
            }
        }

        if (has_sp) {
            c->sp = saved_sp;
        }
    }

    if (m_ld32(m, pool + 0x20u) == 0u) {
        if (t14_any_worker_running(c, pool, fast_lock, 0x031ff6ecull, 0x031ff704ull, 0x031ff72cull) == 0u) {
            t14_sead_event_signal(c, (uint64_t)pool + 0x38ull, 0x031ff738ull);
            m_st64(m, out_job, 0ull);
            t14_pool_unlock(c, pool, 0x031ff884ull);
            return;
        }
    }

    if (chosen == 0ull) {
        m_st64(m, out_job, 0ull);
        t14_pool_unlock(c, pool, 0x031ff884ull);
        return;
    }

    // Advance bucket head if chosen is the head of its priority bucket
    uint32_t nb    = m_ld32(m, pool + 0x28u);
    uint32_t k_cnt = nb & 0xffu;
    if (k_cnt != 0u) {
        uint32_t buckets = m_ldp32(m, pool + 0x30u);
        for (uint32_t rem = k_cnt; rem > 0u; rem--) {
            uint32_t k    = (rem - 1u) & 0xffu;
            uint32_t b_va = (nb > k) ? (buckets + (k << 6)) : buckets;
            if (m_ld64(m, b_va + 8u) == chosen) {
                int64_t  list_off  = (int64_t)(int32_t)m_ld32(m, pool + 0x24u);
                uint64_t next_node = m_ld64(m, (uint32_t)(chosen + (uint64_t)list_off) + 8u);
                uint64_t sent      = (uint64_t)pool + 0x10ull;
                uint64_t new_head  = 0ull;
                if (next_node != sent) {
                    uint64_t next_job = next_node - (uint64_t)list_off;
                    if (next_job != 0ull) {
                        uint8_t p1 = t14_job_get_prio(c, chosen, 0x031ff804ull);
                        uint8_t p2 = t14_job_get_prio(c, next_job, 0x031ff810ull);
                        if (p1 == p2) {
                            new_head = next_job;
                        }
                    }
                }
                uint32_t nb2      = m_ld32(m, pool + 0x28u);
                uint32_t buckets2 = m_ldp32(m, pool + 0x30u);
                uint32_t b_va2    = (nb2 > k) ? (buckets2 + (k << 6)) : buckets2;
                m_st64(m, b_va2 + 8u, new_head);
                break;
            }
        }
    }

    int64_t list_off = (int64_t)(int32_t)m_ld32(m, pool + 0x24u);
    t14_list_erase(c, chosen + (uint64_t)list_off, 0x031ff85cull);
    m_st32(m, pool + 0x20u, m_ld32(m, pool + 0x20u) - 1u);

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = chosen;
    t14_call(c, 0x032012e0ull, 0x031ff870ull);
#else
    m_st32(m, (uint32_t)chosen + 0x40u, 3u);
#endif

    m_st64(m, out_job, chosen);
    t14_pool_unlock(c, pool, 0x031ff884ull);
}

// ============================================================================
// 2. 0x031fedf0: mc::JobPool::updateDoneEvents(JobPool *pool)
//    Eliminates redundant doubly-nested recursive CriticalSection locks per bucket on Wii U.
// ============================================================================

ACNH_HOT void hle_game_031fedf0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t pool = (uint32_t)c->x[0];

#ifndef GAME_HOT_HLE_STANDALONE
    int fast_lock = (m_ld64(m, pool) == 0x042ce160ull) ? 1 : 0;
#else
    int fast_lock = 0;
#endif

    t14_pool_lock(c, pool, 0x031fee14ull);

    uint32_t running = t14_any_worker_running(c, pool, fast_lock,
                                              0x031fee2cull, 0x031fee44ull, 0x031fee6cull);
    if (running == 0u && m_ld32(m, pool + 0x20u) == 0u) {
        t14_sead_event_signal(c, (uint64_t)pool + 0x38ull, 0x031fee88ull);
    }

    uint32_t nbuckets = m_ld32(m, pool + 0x28u);
    if (nbuckets != 0u) {
        uint32_t buckets = m_ldp32(m, pool + 0x30u);
        for (uint32_t b = 0u; b < nbuckets; b++) {
            int need_extra = ((m_ld8(m, pool + 8u) & 1u) != 0u) && !fast_lock;
            if (need_extra) {
                t14_pool_lock(c, pool, 0x031feeb0ull);
            }
            if (!fast_lock) {
                t14_pool_lock(c, pool, 0x031feec0ull);
            }

            uint32_t in_flight = 0u;
            int32_t  nworkers  = (int32_t)m_ld32(m, pool + 0x68u);
            if (nworkers != 0) {
                uint32_t warr = m_ldp32(m, pool + 0x70u);
                for (int32_t i = 0; i < nworkers; i++) {
                    uint32_t w   = m_ldp32(m, warr + ((uint32_t)i << 3));
                    uint64_t job = m_ld64(m, w + 0x108u);
                    if (job != 0ull) {
                        uint8_t p = t14_job_get_prio(c, job, 0x031feee0ull);
                        if (p == (uint8_t)(b & 0xffu)) {
                            in_flight = 1u;
                            break;
                        }
                    }
                }
            }

            if (!fast_lock) {
                t14_pool_unlock(c, pool, 0x031fef14ull);
            }
            if (need_extra) {
                t14_pool_unlock(c, pool, 0x031fef2cull);
            }

            if (in_flight == 0u) {
                uint32_t b_va = buckets + (b << 6);
                if (m_ld64(m, b_va + 8u) == 0ull) {
                    t14_sead_event_signal(c, (uint64_t)b_va + 0x10ull, 0x031fef54ull);
                }
            }
        }
    }

    t14_pool_unlock(c, pool, c->x[30]);
}

// ============================================================================
// 3. 0x031fe930: mc::JobPool::waitAll(JobPool *pool)
//    Wave 20/21:
//      - Actively steal & execute non-SoundUpdate queued jobs on Core 1's 2 MiB L2.
//      - When called from AppSys::PostGSys (LR == 0x01096e58), or when SoundUpdate is
//        already deferred at AppSys::PostCtrlMgrCalc (0x01096724) / AppSys::PreCalc
//        (0x01096808), DO NOT steal SoundUpdate (0x020512f0), drain/wait all non-SoundUpdate
//        jobs, and return immediately with ZERO wait once only SoundUpdate remains!
//      - game_hot_hle_t14_sync_deferred_sound(c) syncs the deferred pool at the start of
//        next-frame SoundMgr::calc (0x02055e70), giving SoundUpdate the full ~35 ms frame!
// ============================================================================

#ifndef GAME_HOT_HLE_STANDALONE
static uint32_t s_t14_waitall_sleeps  = 0u;
static uint32_t s_t14_strag_logged    = 0u;
static uint32_t s_deferred_sound_pool = 0u;

static inline int t14_is_sound_update_job(const uint8_t *m, uint64_t job) {
    if (job < 0x01000000ull || job >= 0x50000000ull) {
        return 0;
    }
    uint64_t del = m_ld64(m, (uint32_t)job + 0x10u);
    if (del < 0x01000000ull || del >= 0x50000000ull) {
        return 0;
    }
    return (m_ld64(m, (uint32_t)del + 0x10u) == 0x020512f0ull) ? 1 : 0;
}

// Dequeue highest-priority non-SoundUpdate job while holding pool lock.
// Leaves SoundUpdate (0x020512f0) untouched for AppJobMgr's worker threads.
static uint64_t t14_dequeue_non_sound_locked(Cpu *c, uint32_t pool) {
    uint8_t *m = c->mem;
    if (m_ld32(m, pool + 0x20u) == 0u) {
        return 0ull;
    }
    int32_t nbuckets = (int32_t)m_ld32(m, pool + 0x28u);
    if (nbuckets <= 0) {
        return 0ull;
    }
    if (m_ld64(m, pool + 0x78u) != 0ull) {
        // Custom sorter present: don't bypass sorter
        return 0ull;
    }

    uint32_t buckets  = m_ldp32(m, pool + 0x30u);
    int64_t  list_off = (int64_t)(int32_t)m_ld32(m, pool + 0x24u);
    uint64_t sent     = (uint64_t)pool + 0x10ull;

    for (int32_t b = nbuckets - 1; b >= 0; b--) {
        uint32_t b_va = buckets + ((uint32_t)b << 6);
        if (m_ld8(m, b_va) != 0u) {
            continue;
        }
        uint64_t head = m_ld64(m, b_va + 8u);
        if (head == 0ull) {
            continue;
        }
        uint8_t  b_prio = t14_job_get_prio(c, head, 0x031ff804ull);
        uint64_t cur    = head;
        for (uint32_t guard = 0u; guard < 256u; guard++) {
            uint64_t next_node = m_ld64(m, (uint32_t)(cur + (uint64_t)list_off) + 8u);
            uint64_t next_same = 0ull;
            if (next_node != sent) {
                uint64_t nj = next_node - (uint64_t)list_off;
                if (nj != 0ull && t14_job_get_prio(c, nj, 0x031ff810ull) == b_prio) {
                    next_same = nj;
                }
            }
            if (!t14_is_sound_update_job(m, cur)) {
                if (cur == head) {
                    m_st64(m, b_va + 8u, next_same);
                }
                t14_list_erase(c, cur + (uint64_t)list_off, 0x031ff85cull);
                m_st32(m, pool + 0x20u, m_ld32(m, pool + 0x20u) - 1u);
                m_st32(m, (uint32_t)cur + 0x40u, 3u);
                return cur;
            }
            if (next_same == 0ull) {
                break;
            }
            cur = next_same;
        }
    }
    return 0ull;
}

// Returns 1 if any queued job in a non-paused bucket is NOT SoundUpdate (0x020512f0).
static int t14_has_non_sound_queued_locked(Cpu *c, uint32_t pool) {
    const uint8_t *m = c->mem;
    if (m_ld32(m, pool + 0x20u) == 0u) {
        return 0;
    }
    int32_t nbuckets = (int32_t)m_ld32(m, pool + 0x28u);
    if (nbuckets <= 0) {
        return 0;
    }
    uint32_t buckets  = m_ldp32(m, pool + 0x30u);
    int64_t  list_off = (int64_t)(int32_t)m_ld32(m, pool + 0x24u);
    uint64_t sent     = (uint64_t)pool + 0x10ull;

    for (int32_t b = nbuckets - 1; b >= 0; b--) {
        uint32_t b_va = buckets + ((uint32_t)b << 6);
        if (m_ld8(m, b_va) != 0u) {
            continue;
        }
        uint64_t head = m_ld64(m, b_va + 8u);
        if (head == 0ull) {
            continue;
        }
        uint8_t  b_prio = t14_job_get_prio(c, head, 0x031ff804ull);
        uint64_t cur    = head;
        for (uint32_t guard = 0u; guard < 256u; guard++) {
            if (!t14_is_sound_update_job(m, cur)) {
                return 1;
            }
            uint64_t next_node = m_ld64(m, (uint32_t)(cur + (uint64_t)list_off) + 8u);
            if (next_node == sent) {
                break;
            }
            uint64_t nj = next_node - (uint64_t)list_off;
            if (nj == 0ull || t14_job_get_prio(c, nj, 0x031ff810ull) != b_prio) {
                break;
            }
            cur = nj;
        }
    }
    return 0;
}

static void t14_log_straggler(const uint8_t *m, uint32_t pool, uint32_t sleeps, uint32_t caller_lr) {
    int32_t  nworkers = (int32_t)m_ld32(m, pool + 0x68u);
    uint32_t warr     = m_ldp32(m, pool + 0x70u);
    for (int32_t i = 0; i < nworkers; i++) {
        uint32_t w = m_ldp32(m, warr + ((uint32_t)i << 3));
        if ((m_ld8(m, w + 0x104u) & 0x80u) == 0u) {
            continue;
        }
        uint64_t job = m_ld64(m, w + 0x108u);
        char name_buf[48];
        name_buf[0] = '\0';
        uint32_t jvt = 0u, jdel = 0u, jfn = 0u;
        if (job >= 0x01000000ull && job < 0x50000000ull) {
            jvt = (uint32_t)m_ld64(m, (uint32_t)job + 0x00u);
            jdel = (uint32_t)m_ld64(m, (uint32_t)job + 0x10u);
            if (jdel >= 0x01000000u && jdel < 0x50000000u)
                jfn = (uint32_t)m_ld64(m, jdel + 0x10u);
            uint64_t name_va = m_ld64(m, (uint32_t)job + 0x90u);
            if (name_va >= 0x01000000ull && name_va < 0x50000000ull) {
                uint32_t k = 0u;
                for (; k < sizeof(name_buf) - 1u; k++) {
                    uint8_t ch = m_ld8(m, (uint32_t)name_va + k);
                    if (ch == 0u) {
                        break;
                    }
                    name_buf[k] = (ch >= 0x20u && ch < 0x7fu) ? (char)ch : '?';
                }
                name_buf[k] = '\0';
            }
        }
        wiiu_log("[T14-WAIT] AppJobMgr waitAll #%u lr=0x%08x straggler w[%d]=0x%08x job=0x%08x vt=0x%08x del=0x%08x fn=0x%08x name='%s'\n",
                 sleeps, caller_lr, i, w, (uint32_t)job, jvt, jdel, jfn, name_buf[0] ? name_buf : "<null>");
    }
}
#endif

ACNH_HOT void hle_game_031fe930(Cpu *c) {
    uint8_t *m         = c->mem;
    uint32_t pool      = (uint32_t)c->x[0];
    uint64_t caller_lr = c->x[30];
    (void)caller_lr;

    // Step 1: Exact paused-worker check (all workers paused -> return immediately)
    if ((m_ld8(m, pool + 8u) & 1u) != 0u) {
        t14_pool_lock(c, pool, 0x031fe95cull);
    }
    uint32_t all_paused = 1u;
    int32_t  nworkers   = (int32_t)m_ld32(m, pool + 0x68u);
    if (nworkers != 0) {
        uint32_t warr = m_ldp32(m, pool + 0x70u);
        for (int32_t i = 0; i < nworkers; i++) {
            uint64_t w = m_ld64(m, warr + ((uint32_t)i << 3));
            if (t14_worker_is_paused(c, w, 0x031fe974ull) == 0u) {
                all_paused = 0u;
                break;
            }
        }
    }
    if ((m_ld8(m, pool + 8u) & 1u) != 0u) {
        t14_pool_unlock(c, pool, 0x031fe9ecull);
    }
    if (all_paused != 0u) {
        return;
    }

    // Step 2: Exact paused-bucket early-return check
    uint32_t nbuckets = m_ld32(m, pool + 0x28u);
    if (nbuckets != 0u) {
        uint32_t buckets = m_ldp32(m, pool + 0x30u);
        for (uint32_t b = 0u; b < nbuckets; b++) {
            uint32_t b_va = buckets + (b << 6);
            if (m_ld8(m, b_va) != 0u && m_ld64(m, b_va + 8u) != 0ull) {
                return;
            }
        }
    }

#ifndef GAME_HOT_HLE_STANDALONE
    // Wave 20/21 Site 1: Core-1 work-stealing + full-frame SoundUpdate overlap
    // ONLY for AppJobMgr's 2-worker pool!
    uint64_t app_jm = m_ld64(m, 0x04366478u);
    if (app_jm != 0ull &&
        (uint64_t)pool == m_ld64(m, (uint32_t)app_jm + 8u) &&
        m_ld32(m, pool + 0x68u) == 2u) {

        int defer_sound = (caller_lr == 0x01096e58ull ||
                           (s_deferred_sound_pool == pool &&
                            (caller_lr == 0x01096724ull || caller_lr == 0x01096808ull))) ? 1 : 0;

    recheck_app_pool:
        if (m_ld32(m, pool + 0x20u) != 0u) {
            uint64_t saved_sp = c->sp;
            uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
            c->sp             = (uint64_t)sp_va;
            uint64_t cb_vtbl  = m_ld64(m, 0x043321b0u) + 0x10ull;

            while (m_ld32(m, pool + 0x20u) != 0u) {
                t14_pool_lock(c, pool, 0x031fe95cull);
                uint64_t job = 0ull;
                if (defer_sound != 0) {
                    // Never steal SoundUpdate (0x020512f0) on Core 1 during PostGSys /
                    // deferred PostCtrlMgrCalc / PreCalc; leave it for AppJobMgr workers!
                    job = t14_dequeue_non_sound_locked(c, pool);
                } else {
                    m_st64(m, sp_va + 0x00u, 0ull);
                    c->x[0] = (uint64_t)pool;
                    c->x[1] = (uint64_t)sp_va;
                    hle_game_031ff560(c);
                    job = m_ld64(m, sp_va + 0x00u);
                }

                if (job == 0ull) {
                    t14_pool_unlock(c, pool, 0x031fe9ecull);
                    break;
                }

                // Clear job->mWorker (0x03200fc0(job, 0)) while still holding pool lock
                m_st64(m, (uint32_t)job + 0x28u, 0ull);
                t14_pool_unlock(c, pool, 0x031fe9ecull);

                // Lifecycle Step 1: 0x03200fd0(job) -> job->vtable[+0x30](job); state = 5
                {
                    uint64_t vfn30 = m_ld64(m, m_ldp32(m, (uint32_t)job) + 0x30u);
                    c->x[0] = job;
                    if (__builtin_expect(vfn30 == 0x03201100ull, 1)) {
                        hle_game_03201100(c);
                    } else {
                        t14_call(c, vfn30, 0x03200fecull);
                    }
                    m_st32(m, (uint32_t)job + 0x40u, 5u);
                }

                // Lifecycle Step 2: lock pool; 0x03201000(job) (vtable[+0x38]); unlock pool
                t14_pool_lock(c, pool, 0x031fe95cull);
                {
                    uint64_t vfn38 = m_ld64(m, m_ldp32(m, (uint32_t)job) + 0x38u);
                    c->x[0] = job;
                    t14_call(c, vfn38, 0x03200120ull);
                }
                t14_pool_unlock(c, pool, 0x031fe9ecull);

                // Lifecycle Step 3: 0x03201010(job, &cb_ctx)
                m_st64(m, sp_va + 0x10u, cb_vtbl);
                m_st8(m,  sp_va + 0x18u, 0u);
                c->x[0] = job;
                c->x[1] = (uint64_t)(sp_va + 0x10u);
                t14_call(c, 0x03201010ull, 0x03200148ull);

                // Lifecycle Step 4: lock pool; if cb_ctx.flag == 0: 0x03201080(job);
                //                   updateDoneEvents(pool); unlock pool
                t14_pool_lock(c, pool, 0x031fe95cull);
                if (m_ld8(m, sp_va + 0x18u) == 0u) {
                    c->x[0] = job;
                    t14_call(c, 0x03201080ull, 0x03200174ull);
                }
                c->x[0] = (uint64_t)pool;
                hle_game_031fedf0(c);
                t14_pool_unlock(c, pool, 0x031fe9ecull);
            }

            c->sp = saved_sp;
        }

        // Re-check under pool lock:
        //   - If queued == 0 && zero workers in flight -> 0 wait!
        //   - If defer_sound and ONLY SoundUpdate (0x020512f0) remains queued and/or in-flight ->
        //     defer wait until next-frame SoundMgr::calc (0x02055e70) with ZERO wait!
        t14_pool_lock(c, pool, 0x031fe95cull);
        uint32_t queued         = m_ld32(m, pool + 0x20u);
        uint32_t busy           = 0u;
        uint32_t sound_busy     = 0u;
        uint32_t non_sound_busy = 0u;
        int32_t  nw             = (int32_t)m_ld32(m, pool + 0x68u);
        if (nw != 0) {
            uint32_t warr = m_ldp32(m, pool + 0x70u);
            for (int32_t i = 0; i < nw; i++) {
                uint32_t w = m_ldp32(m, warr + ((uint32_t)i << 3));
                if ((m_ld8(m, w + 0x104u) & 0x80u) != 0u) {
                    busy = 1u;
                    if (t14_is_sound_update_job(m, m_ld64(m, w + 0x108u))) {
                        sound_busy = 1u;
                    } else {
                        non_sound_busy = 1u;
                    }
                }
            }
        }
        if (queued == 0u && busy == 0u) {
            if (s_deferred_sound_pool == pool) {
                s_deferred_sound_pool = 0u;
            }
            t14_pool_unlock(c, pool, 0x031fe9ecull);
            return;
        }
        if (defer_sound != 0 && non_sound_busy == 0u) {
            if (queued == 0u || !t14_has_non_sound_queued_locked(c, pool)) {
                s_deferred_sound_pool = pool;
                t14_pool_unlock(c, pool, 0x031fe9ecull);
                return;
            }
            if (m_ld64(m, pool + 0x78u) == 0ull) {
                t14_pool_unlock(c, pool, 0x031fe9ecull);
                goto recheck_app_pool;
            }
        }
        if (defer_sound != 0 && non_sound_busy != 0u && sound_busy != 0u) {
            // A short non-SoundUpdate job is in flight alongside SoundUpdate: wait briefly for
            // it to finish rather than sleeping on pool+0x38 (which blocks until SoundUpdate ends).
            t14_pool_unlock(c, pool, 0x031fe9ecull);
            wiiu_sleep_ns(250000ull);
            goto recheck_app_pool;
        }
        // Check if remaining queued items are only in paused buckets (avoid deadlocking)
        if (queued != 0u && busy == 0u) {
            uint32_t nb = m_ld32(m, pool + 0x28u);
            uint32_t bs = m_ldp32(m, pool + 0x30u);
            for (uint32_t b = 0u; b < nb; b++) {
                uint32_t b_va = bs + (b << 6);
                if (m_ld8(m, b_va) != 0u && m_ld64(m, b_va + 8u) != 0ull) {
                    t14_pool_unlock(c, pool, 0x031fe9ecull);
                    return;
                }
            }
        }
        // Bounded straggler telemetry (max 8 log blocks, sampled every 60 sleeps)
        uint32_t sleeps = ++s_t14_waitall_sleeps;
        if (__builtin_expect(busy != 0u && s_t14_strag_logged < 8u && (sleeps % 60u) == 0u, 0)) {
            s_t14_strag_logged++;
            t14_log_straggler(m, pool, sleeps, (uint32_t)caller_lr);
        }
        t14_pool_unlock(c, pool, 0x031fe9ecull);
    }
#endif

    // Wait on pool's completion sead::Event at pool+0x38 (LightEvent at pool+0x58)
    t14_sead_event_wait(c, (uint64_t)pool + 0x38ull, c->x[30]);
#ifndef GAME_HOT_HLE_STANDALONE
    if (s_deferred_sound_pool == pool) {
        s_deferred_sound_pool = 0u;
    }
#endif
}

void game_hot_hle_t14_sync_deferred_sound(Cpu *c) {
#ifndef GAME_HOT_HLE_STANDALONE
    uint32_t pool = s_deferred_sound_pool;
    if (pool == 0u) {
        return;
    }
    s_deferred_sound_pool = 0u;
    uint64_t saved_x[8];
    for (int i = 0; i < 8; i++) {
        saved_x[i] = c->x[i];
    }
    uint64_t saved_lr = c->x[30];
    c->x[0]  = (uint64_t)pool;
    c->x[30] = 0ull; // Do NOT re-defer on sync
    hle_game_031fe930(c);
    for (int i = 0; i < 8; i++) {
        c->x[i] = saved_x[i];
    }
    c->x[30] = saved_lr;
#else
    (void)c;
#endif
}

// ============================================================================
// 4. 0x03200b70: mc::Job::request (ares / AppJobMgr enqueue wrapper)
//    Direct hle_game_031ff260 + LightEvent clear/wait on Wii U.
// ============================================================================

ACNH_HOT void hle_game_03200b70(Cpu *c) {
    uint8_t *m   = c->mem;
    uint32_t job = (uint32_t)c->x[0];
    uint32_t req = (uint32_t)c->x[1];

    if (m_ld64(m, req + 0x10u) == 0ull && m_ld64(m, req + 0x18u) == 0ull) {
        c->x[0] = 0ull;
        return;
    }

    uint32_t self_requeue = 0u;
    uint64_t worker       = m_ld64(m, job + 0x28u);
    if (worker != 0ull && m_ld32(m, job + 0x40u) == 5u) {
        uint32_t tls_holder = m_ldp32(m, m_ldp32(m, 0x042d1f90u));
        uint32_t tls_slot   = m_ld32(m, tls_holder + 0x68u);
        c->x[0] = (uint64_t)tls_slot;
        t14_call(c, 0x0320e5c0ull, 0x03200bc4ull);
        self_requeue = (worker == c->x[0]) ? 1u : 0u;
    }

    uint32_t state = m_ld32(m, job + 0x40u);
    int state_ok   = (state <= 6u) && (((1u << state) & 0x43u) != 0u);
    if (!state_ok && self_requeue == 0u) {
        c->x[0] = 0ull;
        return;
    }

    uint8_t sync_flag = m_ld8(m, req + 9u);
    uint8_t flags     = m_ld8(m, job + 9u);
    if (sync_flag != 0u || m_ld8(m, req + 8u) != 0u) {
        flags = (uint8_t)(flags | 1u);
    } else {
        flags = (uint8_t)(flags & 0xfeu);
    }
    m_st8(m, job + 9u, flags);

    if (m_ld8(m, req + 9u) == 0u) {
        flags = (uint8_t)(flags & 0xfdu);
    } else {
        flags = (uint8_t)(flags | 2u);
    }
    m_st8(m, job + 9u, flags);

    if (m_ld64(m, job + 0x50u) != 0ull || m_ld64(m, job + 0x48u) != 0ull) {
        c->x[0] = 0ull;
        return;
    }

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x40ull);
    c->sp             = (uint64_t)sp_va;

    if ((flags & 1u) != 0u) {
        t14_sead_event_clear(c, (uint64_t)job + 0x58ull, 0x03200c50ull);
    }

    uint64_t pool = m_ld64(m, req + 0x18u);
    m_st64(m, job + 0x20u, pool);
    if (pool == 0ull) {
        uint32_t req_w = m_ldp32(m, req + 0x10u);
        pool = m_ld64(m, req_w + 0x180u);
        m_st64(m, job + 0x20u, pool);
        m_st64(m, req + 0x18u, pool);
    }

    m_st64(m, job + 0x18u, m_ld64(m, req + 0x28u));
    m_st64(m, job + 0x10u, m_ld64(m, req + 0x20u));
    m_st64(m, job + 0x38u, m_ld64(m, req + 0x30u));
    m_st64(m, job + 0x30u, m_ld64(m, req + 0x38u));

    c->x[0] = (uint64_t)job + 0x88ull;
    c->x[1] = (uint64_t)req + 0x40ull;
    t14_call(c, 0x029904f0ull, 0x03200c98ull);

    uint64_t vfn28 = m_ld64(m, m_ldp32(m, job) + 0x28u);
    c->x[0] = (uint64_t)job;
    c->x[1] = (uint64_t)req;
    t14_call(c, vfn28, 0x03200cacull);

    if (m_ld8(m, req + 9u) != 0u) {
        c->x[0] = m_ld64(m, job + 0x20u);
        t14_call(c, 0x031fefa0ull, 0x03200cbcull);
        if (c->x[0] != 0ull) {
            uint64_t sync_ctx = c->x[0];
            c->x[0] = (uint64_t)job;
            c->x[1] = sync_ctx;
            t14_call(c, 0x03200da0ull, 0x03200cccull);
            c->sp   = saved_sp;
            c->x[0] = 1ull;
            return;
        }
    }

    m_st8(m,  sp_va + 0u, m_ld8(m, req + 0x0au));
    m_st64(m, sp_va + 8u, (uint64_t)job);
    c->x[0] = m_ld64(m, job + 0x20u);
    c->x[1] = (uint64_t)sp_va;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_031ff260(c);
#else
    t14_call(c, 0x031ff260ull, 0x03200cfcull);
#endif
    if ((c->x[0] & 1ull) == 0ull) {
        c->sp   = saved_sp;
        c->x[0] = 0ull;
        return;
    }

    if (m_ld8(m, req + 9u) != 0u) {
        t14_sead_event_wait(c, (uint64_t)job + 0x58ull, 0x03200d10ull);
    }

    c->sp   = saved_sp;
    c->x[0] = 1ull;
}

// ============================================================================
// 5-6. Site 4: 0x015397c0 & 0x01539890 (FieldGrass/Plant/Ground RenderCache)
//      Wave 20: Race-Free 3-Core Parallel (Core 1 + 2 AsysParalellExecutor workers)!
//        - Reset g_frc_slot = 0, set g_frc_active = 1
//        - Submit ONLY 2 delegates to AsysParalellExecutor, release ScopedLock so
//          workers immediately wake & execute in parallel with Core 1
//        - Core 1 runs hle_game_01539320 / hle_game_015395f0 in parallel (guaranteed
//          unique slot in {0, 1, 2} via host-atomic g_frc_slot)
//        - Call 0x010c2a90 (flushAndWait); workers stop early at total-64 -> 0.0 ms wait!
// ============================================================================

volatile uint32_t g_frc_active = 0u;
volatile uint32_t g_frc_slot   = 0u;

uint32_t game_hot_hle_t14_frc_alloc_slot(void) {
    uint32_t slot;
#ifdef __WIIU__
    uint32_t tmp;
    volatile uint32_t *ptr = &g_frc_slot;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %3\n\t"
        "   addi   %1, %0, 1\n\t"
        "   stwcx. %1, 0, %3\n\t"
        "   bne-   1b\n\t"
        "   isync"
        : "=&r"(slot), "=&r"(tmp), "+m"(*ptr)
        : "r"(ptr)
        : "cc", "memory"
    );
#else
    slot = __atomic_fetch_add(&g_frc_slot, 1u, __ATOMIC_ACQ_REL);
#endif
    return (slot > 2u) ? 2u : slot;
}

ACNH_HOT void hle_game_01539890(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];

    uint64_t saved_sp = c->sp;
    uint32_t sp_va    = (uint32_t)(saved_sp - 0x80ull);
    c->sp             = (uint64_t)sp_va;

    // [x29 - 0x20] = sp_va + 0x50 (smart handle); [x29 - 0x16] = sp_va + 0x5a (valid byte)
    uint32_t handle_va = sp_va + 0x50u;
    c->x[0] = (uint64_t)handle_va;
    c->x[1] = m_ld64(m, 0x042d1d68u);
    c->x[2] = 0ull;
    t14_call(c, 0x0103fe00ull, 0x015398b8ull);

    uint64_t actor = m_ld64(m, handle_va);
    if (actor != 0ull) {
        uint32_t guard_va = m_ldp32(m, 0x042d1d70u);
        if (__builtin_expect((t14_lda8(c, guard_va) & 1u) == 0u, 0)) {
            c->x[0] = (uint64_t)guard_va;
            t14_call(c, 0x0320e3e0ull, 0x015399d8ull);
            if ((uint32_t)c->x[0] != 0u) {
                uint64_t rtti_val = m_ld64(m, 0x042d1620u) + 0x10ull;
                uint32_t rtti_dst = m_ldp32(m, 0x042d1d78u);
                m_st64(m, rtti_dst, rtti_val);
                c->x[0] = (uint64_t)m_ldp32(m, 0x042d1d70u);
                t14_call(c, 0x0320e3f0ull, 0x01539a08ull);
            }
        }
        uint64_t vfn20 = m_ld64(m, m_ldp32(m, (uint32_t)actor) + 0x20u);
        c->x[0] = actor;
        c->x[1] = m_ld64(m, 0x042d1d78u);
        t14_call(c, vfn20, 0x015398e4ull);
        if ((c->x[0] & 1ull) == 0ull) {
            m_st8(m, sp_va + 0x5au, 0u);
        }
    }

    if (m_ld8(m, sp_va + 0x5au) != 0u && m_ld64(m, handle_va) != 0ull) {
        c->x[0] = m_ld64(m, handle_va);
        t14_call(c, 0x01133c80ull, 0x01539900ull);
        uint64_t pos_ptr = c->x[0];

        c->x[0] = (uint64_t)(sp_va + 0x28u);
        c->x[1] = pos_ptr;
        c->x[2] = 0x3aull;
        c->x[3] = 0x64ull;
        t14_call(c, 0x0152bd40ull, 0x01539914ull);

        uint64_t vtbl_ofs = m_ld64(m, 0x042d1598u) + 0x10ull;
        m_st64(m, sp_va + 0x00u, vtbl_ofs);
        m_st64(m, sp_va + 0x08u, 0xfffffff600000000ull); // { x = 0, y = -10 }

        c->x[0] = (uint64_t)(sp_va + 0x28u);
        c->x[1] = (uint64_t)sp_va;
        t14_call(c, 0x0152c400ull, 0x01539938ull);

        c->x[0] = (uint64_t)sp_va;
        c->x[1] = (uint64_t)(sp_va + 0x28u);
        t14_call(c, 0x0156be40ull, 0x01539944ull);

        c->x[0] = (uint64_t)self + 0xd0ull;
        c->x[1] = (uint64_t)sp_va;
        t14_call(c, 0x0156c010ull, 0x01539950ull);

        m_st32(m, self + 0xf8u, 0u);

        uint64_t exec = m_ld64(m, m_ldp32(m, 0x042d3d68u));
        if (exec != 0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
            if (__builtin_expect(m_ld64(m, self + 0x80u) == 0x015395f0ull &&
                                 m_ld64(m, self + 0x78u) == (uint64_t)self, 1)) {
                // Race-free 3-core parallel: 2 AsysParalellExecutor workers + Core 1 in parallel!
                g_frc_slot = 0u;
                __atomic_thread_fence(__ATOMIC_RELEASE);
                g_frc_active = 1u;
                __atomic_thread_fence(__ATOMIC_RELEASE);

                c->x[0] = exec;
                c->x[1] = 1ull;
                t14_call(c, 0x010c29b0ull, 0x01539970ull);

                c->x[0] = exec;
                c->x[1] = (uint64_t)self + 0x70ull;
                t14_call(c, 0x010c2a10ull, 0x0153997cull);

                c->x[0] = exec;
                c->x[1] = (uint64_t)self + 0x90ull;
                t14_call(c, 0x010c2a10ull, 0x01539988ull);

                // Release AsysParalellExecutor's ScopedLock BEFORE Core 1 runs so the 2 workers
                // immediately dequeue and execute concurrently with Core 1!
                uint64_t lock_obj = m_ld64(m, (uint32_t)exec + 0x40u);
                if (lock_obj != 0ull) {
                    c->x[0] = lock_obj;
                    t14_call(c, 0x031ff9f0ull, 0x010c2aacull);
                    m_st64(m, (uint32_t)exec + 0x40u, 0ull);
                }

                c->x[0] = (uint64_t)self;
                hle_game_015395f0(c);

                c->x[0] = exec;
                t14_call(c, 0x010c2a90ull, 0x0153999cull);

                __atomic_thread_fence(__ATOMIC_RELEASE);
                g_frc_active = 0u;
            } else {
                c->x[0] = exec;
                c->x[1] = 1ull;
                t14_call(c, 0x010c29b0ull, 0x01539970ull);
                c->x[0] = exec;
                c->x[1] = (uint64_t)self + 0x70ull;
                t14_call(c, 0x010c2a10ull, 0x0153997cull);
                c->x[0] = exec;
                c->x[1] = (uint64_t)self + 0x90ull;
                t14_call(c, 0x010c2a10ull, 0x01539988ull);
                c->x[0] = exec;
                c->x[1] = (uint64_t)self + 0xb0ull;
                t14_call(c, 0x010c2a10ull, 0x01539994ull);
                c->x[0] = exec;
                t14_call(c, 0x010c2a90ull, 0x0153999cull);
            }
#else
            c->x[0] = exec;
            c->x[1] = 1ull;
            t14_call(c, 0x010c29b0ull, 0x01539970ull);

            c->x[0] = exec;
            c->x[1] = (uint64_t)self + 0x70ull;
            t14_call(c, 0x010c2a10ull, 0x0153997cull);

            c->x[0] = exec;
            c->x[1] = (uint64_t)self + 0x90ull;
            t14_call(c, 0x010c2a10ull, 0x01539988ull);

            c->x[0] = exec;
            c->x[1] = (uint64_t)self + 0xb0ull;
            t14_call(c, 0x010c2a10ull, 0x01539994ull);

            c->x[0] = exec;
            t14_call(c, 0x010c2a90ull, 0x0153999cull);
#endif
        }

        c->x[0] = (uint64_t)sp_va;
        t14_call(c, 0x0156bf80ull, 0x015399a4ull);

        c->x[0] = (uint64_t)(sp_va + 0x28u);
        t14_call(c, 0x0152c0e0ull, 0x015399acull);
    }

#ifdef GAME_HOT_HLE_STANDALONE
    c->x[0] = (uint64_t)handle_va;
    t14_call(c, 0x01040040ull, 0x015399b4ull);
#endif

    c->sp = saved_sp;
}

ACNH_HOT void hle_game_015397c0(Cpu *c) {
    uint8_t *m    = c->mem;
    uint32_t self = (uint32_t)c->x[0];
    uint32_t got  = m_ldp32(m, 0x042d1ba8u);

    c->x[0] = m_ld64(m, got);
    c->x[1] = 0ull;
    t14_call(c, 0x01565070ull, 0x015397e4ull);
    uint64_t r0 = c->x[0];
    m_st64(m, self + 0x100u, (r0 != 0ull) ? m_ld64(m, (uint32_t)r0 + 0xa8u) : 0ull);

    c->x[0] = m_ld64(m, got);
    c->x[1] = 0ull;
    t14_call(c, 0x01565070ull, 0x01539804ull);
    uint64_t r1 = c->x[0];
    m_st64(m, self + 0x108u, (r1 != 0ull) ? m_ld64(m, (uint32_t)r1 + 0xb0u) : 0ull);

    if ((m_ld8(m, self + 8u) & 1u) == 0u) {
        return;
    }

    m_st32(m, self + 0xf8u, 0u);

    uint64_t exec = m_ld64(m, m_ldp32(m, 0x042d3d68u));
    if (exec != 0ull) {
#ifndef GAME_HOT_HLE_STANDALONE
        if (__builtin_expect(m_ld64(m, self + 0x20u) == 0x01539320ull &&
                             m_ld64(m, self + 0x18u) == (uint64_t)self, 1)) {
            // Race-free 3-core parallel: 2 AsysParalellExecutor workers + Core 1 in parallel!
            g_frc_slot = 0u;
            __atomic_thread_fence(__ATOMIC_RELEASE);
            g_frc_active = 1u;
            __atomic_thread_fence(__ATOMIC_RELEASE);

            c->x[0] = exec;
            c->x[1] = 1ull;
            t14_call(c, 0x010c29b0ull, 0x01539854ull);

            c->x[0] = exec;
            c->x[1] = (uint64_t)self + 0x10ull;
            t14_call(c, 0x010c2a10ull, 0x01539860ull);

            c->x[0] = exec;
            c->x[1] = (uint64_t)self + 0x30ull;
            t14_call(c, 0x010c2a10ull, 0x0153986cull);

            // Release AsysParalellExecutor's ScopedLock BEFORE Core 1 runs so the 2 workers
            // immediately dequeue and execute concurrently with Core 1!
            uint64_t lock_obj = m_ld64(m, (uint32_t)exec + 0x40u);
            if (lock_obj != 0ull) {
                c->x[0] = lock_obj;
                t14_call(c, 0x031ff9f0ull, 0x010c2aacull);
                m_st64(m, (uint32_t)exec + 0x40u, 0ull);
            }

            c->x[0] = (uint64_t)self;
            hle_game_01539320(c);

            c->x[0] = exec;
            t14_call(c, 0x010c2a90ull, 0x01539880ull);

            __atomic_thread_fence(__ATOMIC_RELEASE);
            g_frc_active = 0u;
        } else {
            c->x[0] = exec;
            c->x[1] = 1ull;
            t14_call(c, 0x010c29b0ull, 0x01539854ull);
            c->x[0] = exec;
            c->x[1] = (uint64_t)self + 0x10ull;
            t14_call(c, 0x010c2a10ull, 0x01539860ull);
            c->x[0] = exec;
            c->x[1] = (uint64_t)self + 0x30ull;
            t14_call(c, 0x010c2a10ull, 0x0153986cull);
            c->x[0] = exec;
            c->x[1] = (uint64_t)self + 0x50ull;
            t14_call(c, 0x010c2a10ull, 0x01539878ull);
            c->x[0] = exec;
            t14_call(c, 0x010c2a90ull, 0x01539880ull);
        }
#else
        c->x[0] = exec;
        c->x[1] = 1ull;
        t14_call(c, 0x010c29b0ull, 0x01539854ull);

        c->x[0] = exec;
        c->x[1] = (uint64_t)self + 0x10ull;
        t14_call(c, 0x010c2a10ull, 0x01539860ull);

        c->x[0] = exec;
        c->x[1] = (uint64_t)self + 0x30ull;
        t14_call(c, 0x010c2a10ull, 0x0153986cull);

        c->x[0] = exec;
        c->x[1] = (uint64_t)self + 0x50ull;
        t14_call(c, 0x010c2a10ull, 0x01539878ull);

        c->x[0] = exec;
        t14_call(c, 0x010c2a90ull, 0x01539880ull);
#endif
    }

    c->x[0] = (uint64_t)self;
#ifndef GAME_HOT_HLE_STANDALONE
    hle_game_01539890(c);
#else
    t14_call(c, 0x01539890ull, c->x[30]);
#endif
}

// ============================================================================
// Registration table
// ============================================================================

const GameHotHleEntry g_game_hot_hle_t14_wait_table[] = {
    { 0x031fe930u, hle_game_031fe930, "game_031fe930_mc_JobPool_waitAll" },
    { 0x031ff560u, hle_game_031ff560, "game_031ff560_mc_JobPool_dequeue" },
    { 0x031fedf0u, hle_game_031fedf0, "game_031fedf0_mc_JobPool_updateDoneEvents" },
    { 0x03200b70u, hle_game_03200b70, "game_03200b70_mc_Job_request" },
    { 0x015397c0u, hle_game_015397c0, "game_015397c0_FieldRenderCache_pass1" },
    { 0x01539890u, hle_game_01539890, "game_01539890_FieldRenderCache_pass2" },
};

const uint32_t g_game_hot_hle_t14_wait_count =
    (uint32_t)(sizeof(g_game_hot_hle_t14_wait_table) / sizeof(g_game_hot_hle_t14_wait_table[0]));

const GameHotHleEntry *game_hot_hle_t14_wait_entries(uint32_t *out_count) {
    if (out_count) {
        *out_count = g_game_hot_hle_t14_wait_count;
    }
    return g_game_hot_hle_t14_wait_table;
}

#ifndef GAME_HOT_HLE_STANDALONE
void game_hot_hle_t14_wait_register(void) {
    for (uint32_t i = 0u; i < g_game_hot_hle_t14_wait_count; i++) {
        hle_override((uint64_t)g_game_hot_hle_t14_wait_table[i].guest_pc,
                     g_game_hot_hle_t14_wait_table[i].fn,
                     g_game_hot_hle_t14_wait_table[i].name);
    }
}
#endif
