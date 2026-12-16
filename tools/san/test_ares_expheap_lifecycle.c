// Stage 3 TSan / ASan / UBSan Concurrency Verification:
// Exercises the exact Stage-1 protocols from acnh-wiiu/runtime/core/loader.c:
//   1. s_ares_lc[64] + g_ares_lifecycle_lock between hle_ares_heap_mgr_finalize_safe()
//      and hle_ares_release_unit_heap_guard(), where finalize actually free()s the mock
//      mHeap under ASan so any TOCTOU window immediately triggers an ASan UAF crash!
//   2. g_actor_heap_lock + Knuth backward-shift spill hash table + lock-ordering-safe
//      scene/actor ExpHeap destroy & batch spill drain (unlocking g_actor_heap_lock
//      strictly BEFORE acquiring ExpHeap->cs to prove zero AB-BA deadlock under TSan!).
#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <wut_mock_pthread.h>

// ---- Minimal WiiuMutex wrapper
typedef struct WiiuMutex {
    pthread_mutex_t m;
} WiiuMutex;

static WiiuMutex *wiiu_mutex_create(void) {
    WiiuMutex *m = (WiiuMutex *)calloc(1, sizeof(*m));
    assert(m != NULL);
    pthread_mutex_init(&m->m, NULL);
    return m;
}
static void wiiu_mutex_destroy(WiiuMutex *m) {
    if (!m) return;
    pthread_mutex_destroy(&m->m);
    free(m);
}
static void wiiu_mutex_lock(WiiuMutex *m)   { pthread_mutex_lock(&m->m); }
static void wiiu_mutex_unlock(WiiuMutex *m) { pthread_mutex_unlock(&m->m); }

static uint64_t wiiu_time_ns(void) { return wut_mock_now_ns(); }
static void wiiu_sleep_ns(uint64_t ns) {
    struct timespec req;
    req.tv_sec  = (time_t)(ns / 1000000000ull);
    req.tv_nsec = (long)(ns % 1000000000ull);
    nanosleep(&req, NULL);
}

// ============================================================================
// Part 1: Exact Stage-1 s_ares_lc[64] + g_ares_lifecycle_lock protocol
// (acnh-wiiu/runtime/core/loader.c:4950-5159)
// ============================================================================
#define ARES_LC_MAX     64u
#define HEAP_MAGIC_LIVE 0x4152455348454150ull
#define HEAP_MAGIC_DEAD 0xDEAD41524553DEADull

typedef struct MockExpHeap MockExpHeap;
typedef struct MockExpHeapVt {
    void (*dtor)(MockExpHeap *h);
    bool (*is_include)(MockExpHeap *h, uint32_t ptr);
} MockExpHeapVt;

struct MockExpHeap {
    const MockExpHeapVt *vt;
    uint64_t             magic;
    uint32_t             start_ga;
    uint32_t             size;
    volatile uint32_t    use_list_count; // [h + 0x100] mUseList.mCount
    uint32_t             is_include_hits;
};

typedef struct MockAresHeapMgr {
    uint64_t       guest_id;
    MockExpHeap   *mHeap; // [self + 0x20]
} MockAresHeapMgr;

typedef struct {
    uint64_t hm;
    uint32_t inflight;
    bool     finalizing;
} AresLifecycleEntry;

static WiiuMutex         *g_ares_lifecycle_lock = NULL;
static AresLifecycleEntry s_ares_lc[ARES_LC_MAX];

static uint64_t s_ares_finalize_freed    = 0ull;
static uint64_t s_ares_release_completed = 0ull;
static uint64_t s_ares_release_aborted   = 0ull;

static void mock_expheap_dtor(MockExpHeap *h) {
    assert(h != NULL);
    assert(h->magic == HEAP_MAGIC_LIVE);
    assert(__atomic_load_n(&h->use_list_count, __ATOMIC_ACQUIRE) == 0u);
    h->magic = HEAP_MAGIC_DEAD;
    free(h); // Real heap free under ASan -> any TOCTOU UAF crashes immediately!
    __atomic_add_fetch(&s_ares_finalize_freed, 1ull, __ATOMIC_RELAXED);
}

static bool mock_expheap_is_include(MockExpHeap *h, uint32_t ptr) {
    assert(h != NULL);
    assert(h->magic == HEAP_MAGIC_LIVE);
    __atomic_add_fetch(&h->is_include_hits, 1u, __ATOMIC_RELAXED);
    return (ptr >= h->start_ga && ptr < h->start_ga + h->size);
}

static const MockExpHeapVt s_mock_expheap_vt = {
    .dtor       = mock_expheap_dtor,
    .is_include = mock_expheap_is_include,
};

static MockExpHeap *alloc_mock_expheap(uint32_t start_ga, uint32_t size) {
    MockExpHeap *h = (MockExpHeap *)calloc(1, sizeof(*h));
    assert(h != NULL);
    h->vt       = &s_mock_expheap_vt;
    h->magic    = HEAP_MAGIC_LIVE;
    h->start_ga = start_ga;
    h->size     = size;
    return h;
}

// Mirrors loader.c:4959-5102 hle_ares_heap_mgr_finalize_safe()
static void hle_ares_heap_mgr_finalize_safe(MockAresHeapMgr *mgr) {
    uint64_t self = mgr->guest_id;
    if (__atomic_load_n(&mgr->mHeap, __ATOMIC_ACQUIRE) == NULL) return;

    int lc_idx = -1;
    bool already_finalizing = false;
    uint32_t cur_inflight = 0u;
    wiiu_mutex_lock(g_ares_lifecycle_lock);
    for (uint32_t i = 0u; i < ARES_LC_MAX; i++) {
        if (s_ares_lc[i].hm == self) {
            lc_idx = (int)i;
            break;
        }
    }
    if (lc_idx < 0) {
        for (uint32_t i = 0u; i < ARES_LC_MAX; i++) {
            if (s_ares_lc[i].hm == 0ull) {
                lc_idx = (int)i;
                s_ares_lc[i].hm         = self;
                s_ares_lc[i].inflight   = 0u;
                s_ares_lc[i].finalizing = false;
                break;
            }
        }
    }
    if (lc_idx >= 0) {
        if (s_ares_lc[lc_idx].finalizing) {
            already_finalizing = true;
        } else {
            s_ares_lc[lc_idx].finalizing = true;
            cur_inflight = s_ares_lc[lc_idx].inflight;
        }
    }
    wiiu_mutex_unlock(g_ares_lifecycle_lock);
    if (already_finalizing) return;

    {
        MockExpHeap *hchk = __atomic_load_n(&mgr->mHeap, __ATOMIC_ACQUIRE);
        bool has_use = (hchk != NULL && __atomic_load_n(&hchk->use_list_count, __ATOMIC_ACQUIRE) != 0u);
        if (cur_inflight != 0u || has_use) {
            uint64_t t0 = wiiu_time_ns();
            for (;;) {
                if (lc_idx >= 0) {
                    wiiu_mutex_lock(g_ares_lifecycle_lock);
                    cur_inflight = (s_ares_lc[lc_idx].hm == self) ? s_ares_lc[lc_idx].inflight : 0u;
                    wiiu_mutex_unlock(g_ares_lifecycle_lock);
                } else {
                    cur_inflight = 0u;
                }
                MockExpHeap *hnow = __atomic_load_n(&mgr->mHeap, __ATOMIC_ACQUIRE);
                bool use_busy = (hnow != NULL &&
                                 __atomic_load_n(&hnow->use_list_count, __ATOMIC_ACQUIRE) != 0u);
                if (cur_inflight == 0u && !use_busy) break;
                if (wiiu_time_ns() - t0 >= 250000000ull) break;
                wiiu_sleep_ns(10000ull);
            }
        }
    }

    MockExpHeap *h = __atomic_load_n(&mgr->mHeap, __ATOMIC_ACQUIRE);
    if (h != NULL) {
        const MockExpHeapVt *vt = h->vt;
        __atomic_store_n(&mgr->mHeap, NULL, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        if (vt && vt->dtor) {
            vt->dtor(h);
        }
    }

    if (lc_idx >= 0) {
        wiiu_mutex_lock(g_ares_lifecycle_lock);
        if (s_ares_lc[lc_idx].hm == self) {
            s_ares_lc[lc_idx].finalizing = false;
            if (s_ares_lc[lc_idx].inflight == 0u) {
                s_ares_lc[lc_idx].hm = 0ull;
            }
        }
        wiiu_mutex_unlock(g_ares_lifecycle_lock);
    }
}

// Mirrors loader.c:5104-5159 hle_ares_release_unit_heap_guard()
static uint64_t hle_ares_release_unit_heap_guard(MockAresHeapMgr *mgr, uint64_t *out_ph, uint32_t probe_ptr) {
    uint64_t hm = mgr->guest_id;
    int lc_idx = -1;
    bool abort_release = false;

    wiiu_mutex_lock(g_ares_lifecycle_lock);
    for (uint32_t i = 0u; i < ARES_LC_MAX; i++) {
        if (s_ares_lc[i].hm == hm) {
            lc_idx = (int)i;
            break;
        }
    }
    if ((lc_idx >= 0 && s_ares_lc[lc_idx].finalizing) ||
        __atomic_load_n(&mgr->mHeap, __ATOMIC_ACQUIRE) == NULL) {
        abort_release = true;
    } else {
        if (lc_idx < 0) {
            for (uint32_t i = 0u; i < ARES_LC_MAX; i++) {
                if (s_ares_lc[i].hm == 0ull) {
                    lc_idx = (int)i;
                    s_ares_lc[i].hm         = hm;
                    s_ares_lc[i].inflight   = 0u;
                    s_ares_lc[i].finalizing = false;
                    break;
                }
            }
        }
        if (lc_idx >= 0) s_ares_lc[lc_idx].inflight++;
    }
    wiiu_mutex_unlock(g_ares_lifecycle_lock);

    if (abort_release) {
        if (out_ph) *out_ph = 0ull;
        __atomic_add_fetch(&s_ares_release_aborted, 1ull, __ATOMIC_RELAXED);
        return 0ull;
    }

    // Simulated guest ares::ResourceSystem::releaseUnitHeap (s_orig):
    // Dereferences mHeap and invokes vt->is_include() + mutates mUseList.mCount.
    // Any TOCTOU with finalize's free(h) immediately triggers ASan heap-use-after-free!
    MockExpHeap *h = __atomic_load_n(&mgr->mHeap, __ATOMIC_ACQUIRE);
    assert(h != NULL);
    assert(h->magic == HEAP_MAGIC_LIVE);
    __atomic_add_fetch(&h->use_list_count, 1u, __ATOMIC_ACQ_REL);
    bool inc = h->vt->is_include(h, probe_ptr);
    (void)inc;
    __atomic_sub_fetch(&h->use_list_count, 1u, __ATOMIC_ACQ_REL);
    __atomic_add_fetch(&s_ares_release_completed, 1ull, __ATOMIC_RELAXED);

    if (lc_idx >= 0) {
        wiiu_mutex_lock(g_ares_lifecycle_lock);
        if (s_ares_lc[lc_idx].hm == hm && s_ares_lc[lc_idx].inflight > 0u) {
            s_ares_lc[lc_idx].inflight--;
            if (s_ares_lc[lc_idx].inflight == 0u && !s_ares_lc[lc_idx].finalizing) {
                s_ares_lc[lc_idx].hm = 0ull;
            }
        }
        wiiu_mutex_unlock(g_ares_lifecycle_lock);
    }
    return 1ull;
}

// ============================================================================
// Part 2: Exact Stage-1 g_actor_heap_lock + spill hash table + scene destroy ordering
// (acnh-wiiu/runtime/core/loader.c:3395-3560, 3650-3679, 3987-4091)
// ============================================================================
#define MAX_ACTOR_HEAPS     256u
#define MAX_SCENE_SPILLS    512u
#define SCENE_SPILL_HT_SIZE 1024u
#define SCENE_SPILL_HT_MASK (SCENE_SPILL_HT_SIZE - 1u)

typedef struct {
    uint32_t scene_heap;
    uint32_t owner_heap;
    uint32_t ptr;
} SceneSpill;

static WiiuMutex  *g_actor_heap_lock = NULL;
static uint64_t    g_actor_heaps[MAX_ACTOR_HEAPS];
static uint32_t    g_actor_heap_cnt = 0u;
static SceneSpill  g_scene_spills[MAX_SCENE_SPILLS];
static uint16_t    g_spill_ht[SCENE_SPILL_HT_SIZE];
static uint32_t    g_scene_spill_cnt = 0u;
static uint32_t    g_scene_spill_freed_total = 0u;
static uint32_t    g_spill_min_ga = ~0u;
static uint32_t    g_spill_max_ga = 0u;

static uint64_t    g_current_scene_heap   = 0ull;
static uint64_t    g_ui_stage_parent_heap = 0ull;
static uint64_t    g_char_anim_arena      = 0ull;

// Mock sead::ExpHeap::mCS lock to prove zero AB-BA lock-order inversion between
// g_actor_heap_lock and ExpHeap::mCS under TSan detect_deadlocks=1!
typedef struct MockGuestHeap {
    uint32_t        ga;
    uint32_t        start;
    uint32_t        size;
    pthread_mutex_t cs; // models sead::ExpHeap::mCS
    uint64_t        free_calls;
    uint64_t        destroy_calls;
} MockGuestHeap;

static MockGuestHeap s_scene_heap_obj;
static MockGuestHeap s_ui_heap_obj;
static MockGuestHeap s_actor_heap_objs[8];

static MockGuestHeap *find_mock_heap(uint64_t ga) {
    if (ga == s_scene_heap_obj.ga) return &s_scene_heap_obj;
    if (ga == s_ui_heap_obj.ga)    return &s_ui_heap_obj;
    for (int i = 0; i < 8; i++) {
        if (ga == s_actor_heap_objs[i].ga) return &s_actor_heap_objs[i];
    }
    return NULL;
}

static bool heap_contains_ptr(uint64_t h, uint64_t p) {
    MockGuestHeap *mh = find_mock_heap(h);
    if (!mh) return false;
    return (p >= mh->start && p < (uint64_t)mh->start + mh->size);
}

static inline uint32_t spill_hash(uint32_t ptr) {
    uint32_t h = (ptr >> 4) ^ (ptr >> 15);
    return (h * 2654435761u) & SCENE_SPILL_HT_MASK;
}

static void spill_ht_delete_slot_locked(uint32_t hole) {
    uint32_t cur = (hole + 1u) & SCENE_SPILL_HT_MASK;
    while (g_spill_ht[cur] != 0u) {
        uint32_t cur_ptr = g_scene_spills[g_spill_ht[cur] - 1u].ptr;
        uint32_t home    = spill_hash(cur_ptr);
        if (((cur - home) & SCENE_SPILL_HT_MASK) >= ((cur - hole) & SCENE_SPILL_HT_MASK)) {
            g_spill_ht[hole] = g_spill_ht[cur];
            hole = cur;
        }
        cur = (cur + 1u) & SCENE_SPILL_HT_MASK;
    }
    g_spill_ht[hole] = 0u;
}

static void scene_spill_erase_idx_locked(uint32_t idx, uint32_t ht_slot) {
    uint32_t last = g_scene_spill_cnt - 1u;
    spill_ht_delete_slot_locked(ht_slot);
    if (idx != last) {
        uint32_t moved_ptr = g_scene_spills[last].ptr;
        g_scene_spills[idx] = g_scene_spills[last];
        uint32_t p = spill_hash(moved_ptr);
        while (g_spill_ht[p] != 0u) {
            if (g_spill_ht[p] == (uint16_t)(last + 1u)) {
                g_spill_ht[p] = (uint16_t)(idx + 1u);
                break;
            }
            p = (p + 1u) & SCENE_SPILL_HT_MASK;
        }
    }
    __atomic_store_n(&g_scene_spill_cnt, last, __ATOMIC_RELEASE);
    if (last == 0u) {
        __atomic_store_n(&g_spill_min_ga, ~0u, __ATOMIC_RELAXED);
        __atomic_store_n(&g_spill_max_ga, 0u, __ATOMIC_RELAXED);
    }
}

static void scene_spill_erase_dense_locked(uint32_t idx) {
    uint32_t ptr = g_scene_spills[idx].ptr;
    uint32_t p = spill_hash(ptr);
    while (g_spill_ht[p] != 0u) {
        if (g_spill_ht[p] == (uint16_t)(idx + 1u)) {
            scene_spill_erase_idx_locked(idx, p);
            return;
        }
        p = (p + 1u) & SCENE_SPILL_HT_MASK;
    }
}

static void scene_spill_record(uint64_t scene_heap, uint64_t owner_heap, uint64_t ptr) {
    if (!scene_heap || !owner_heap || !ptr) return;
    uint32_t sh32 = (uint32_t)scene_heap;
    uint32_t oh32 = (uint32_t)owner_heap;
    uint32_t p32  = (uint32_t)ptr;
    wiiu_mutex_lock(g_actor_heap_lock);
    uint32_t slot = spill_hash(p32);
    while (g_spill_ht[slot] != 0u) {
        uint32_t existing = (uint32_t)g_spill_ht[slot] - 1u;
        if (g_scene_spills[existing].ptr == p32) {
            g_scene_spills[existing].scene_heap = sh32;
            g_scene_spills[existing].owner_heap = oh32;
            wiiu_mutex_unlock(g_actor_heap_lock);
            return;
        }
        slot = (slot + 1u) & SCENE_SPILL_HT_MASK;
    }
    if (g_scene_spill_cnt < MAX_SCENE_SPILLS) {
        uint32_t idx = g_scene_spill_cnt;
        g_scene_spills[idx].scene_heap = sh32;
        g_scene_spills[idx].owner_heap = oh32;
        g_scene_spills[idx].ptr        = p32;
        g_spill_ht[slot]               = (uint16_t)(idx + 1u);
        if (p32 < g_spill_min_ga) __atomic_store_n(&g_spill_min_ga, p32, __ATOMIC_RELAXED);
        if (p32 > g_spill_max_ga) __atomic_store_n(&g_spill_max_ga, p32, __ATOMIC_RELAXED);
        __atomic_store_n(&g_scene_spill_cnt, idx + 1u, __ATOMIC_RELEASE);
    }
    wiiu_mutex_unlock(g_actor_heap_lock);
}

static void scene_spill_remove_ptr(uint64_t ptr) {
    if (!ptr) return;
    uint32_t p32 = (uint32_t)ptr;
    wiiu_mutex_lock(g_actor_heap_lock);
    uint32_t slot = spill_hash(p32);
    while (g_spill_ht[slot] != 0u) {
        uint32_t idx = (uint32_t)g_spill_ht[slot] - 1u;
        if (g_scene_spills[idx].ptr == p32) {
            scene_spill_erase_idx_locked(idx, slot);
            break;
        }
        slot = (slot + 1u) & SCENE_SPILL_HT_MASK;
    }
    wiiu_mutex_unlock(g_actor_heap_lock);
}

static void actor_heap_register(uint64_t h) {
    wiiu_mutex_lock(g_actor_heap_lock);
    for (uint32_t i = 0; i < g_actor_heap_cnt; i++) {
        if (g_actor_heaps[i] == h) {
            wiiu_mutex_unlock(g_actor_heap_lock);
            return;
        }
    }
    if (g_actor_heap_cnt < MAX_ACTOR_HEAPS) {
        g_actor_heaps[g_actor_heap_cnt++] = h;
    }
    wiiu_mutex_unlock(g_actor_heap_lock);
}

static void actor_heap_unregister(uint64_t h, uint64_t o_start, uint64_t o_end) {
    wiiu_mutex_lock(g_actor_heap_lock);
    uint32_t i = 0;
    while (i < g_actor_heap_cnt) {
        uint64_t ah = g_actor_heaps[i];
        if (ah == h || (o_start && ah >= o_start && ah < o_end)) {
            g_actor_heaps[i] = g_actor_heaps[--g_actor_heap_cnt];
        } else {
            i++;
        }
    }
    wiiu_mutex_unlock(g_actor_heap_lock);
}

static void actor_heap_reset(void) {
    wiiu_mutex_lock(g_actor_heap_lock);
    g_actor_heap_cnt = 0u;
    __atomic_store_n(&g_scene_spill_cnt, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_spill_min_ga, ~0u, __ATOMIC_RELAXED);
    __atomic_store_n(&g_spill_max_ga, 0u, __ATOMIC_RELAXED);
    memset(g_spill_ht, 0, sizeof(g_spill_ht));
    wiiu_mutex_unlock(g_actor_heap_lock);
}

static void mock_orig_free(uint64_t heap_ga, uint64_t ptr) {
    (void)ptr;
    MockGuestHeap *mh = find_mock_heap(heap_ga);
    if (!mh) return;
    // Simulates guest sead::ExpHeap::free acquiring ExpHeap::mCS.
    // Crucially, g_actor_heap_lock MUST NOT be held here!
    pthread_mutex_lock(&mh->cs);
    mh->free_calls++;
    pthread_mutex_unlock(&mh->cs);
}

static void mock_orig_destroy(uint64_t heap_ga) {
    MockGuestHeap *mh = find_mock_heap(heap_ga);
    if (!mh) return;
    // Simulates ~ExpHeap() acquiring ExpHeap::mCS and calling free on child disposers
    pthread_mutex_lock(&mh->cs);
    mh->destroy_calls++;
    pthread_mutex_unlock(&mh->cs);
}

static void scene_spill_drain_target_heap(uint64_t target_heap) {
    if (!target_heap || __atomic_load_n(&g_scene_spill_cnt, __ATOMIC_ACQUIRE) == 0u) return;
    uint32_t target32 = (uint32_t)target_heap;
    uint64_t batch_p[128];
    for (;;) {
        uint32_t nfree = 0u;
        wiiu_mutex_lock(g_actor_heap_lock);
        uint32_t i = 0u;
        while (i < g_scene_spill_cnt && nfree < 128u) {
            if (g_scene_spills[i].scene_heap == target32) {
                batch_p[nfree++] = (uint64_t)g_scene_spills[i].ptr;
                scene_spill_erase_dense_locked(i);
            } else {
                i++;
            }
        }
        g_scene_spill_freed_total += nfree;
        wiiu_mutex_unlock(g_actor_heap_lock);
        if (nfree == 0u) break;
        for (uint32_t k = 0; k < nfree; k++) {
            if (heap_contains_ptr(target_heap, batch_p[k])) {
                mock_orig_free(target_heap, batch_p[k]);
            }
        }
    }
}

static void hle_exp_heap_free_wrap(uint64_t heap, uint64_t ptr) {
    uint64_t cur_scene = __atomic_load_n(&g_current_scene_heap, __ATOMIC_ACQUIRE);
    uint64_t cur_ui    = __atomic_load_n(&g_ui_stage_parent_heap, __ATOMIC_ACQUIRE);
    if (ptr &&
        ((cur_scene != 0 && heap == cur_scene) ||
         (cur_ui != 0 && heap == cur_ui)) &&
        __atomic_load_n(&g_scene_spill_cnt, __ATOMIC_RELAXED) > 0u) {
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t p32 = (uint32_t)ptr;
        uint32_t lo  = __atomic_load_n(&g_spill_min_ga, __ATOMIC_RELAXED);
        uint32_t hi  = __atomic_load_n(&g_spill_max_ga, __ATOMIC_RELAXED);
        if (p32 >= lo && p32 <= hi) {
            scene_spill_remove_ptr(ptr);
        }
    }
    mock_orig_free(heap, ptr);
}

static void hle_exp_heap_destroy_wrap(uint64_t owner) {
    uint64_t cur_scene = __atomic_load_n(&g_current_scene_heap, __ATOMIC_ACQUIRE);
    uint64_t cur_ui    = __atomic_load_n(&g_ui_stage_parent_heap, __ATOMIC_ACQUIRE);
    MockGuestHeap *mh  = find_mock_heap(owner);
    uint64_t o_start   = mh ? (uint64_t)mh->start : 0ull;
    uint64_t o_end     = mh ? (uint64_t)mh->start + mh->size : 0ull;

    bool is_scene_destroy = (owner != 0 && owner == cur_scene);
    bool track_cleanup    = (owner != 0 && !is_scene_destroy && cur_scene != 0 &&
                             __atomic_load_n(&g_scene_spill_cnt, __ATOMIC_ACQUIRE) > 0u &&
                             o_start != 0);

    // Clear global heap pointers BEFORE destroying the heap
    if (owner) {
        if (owner == __atomic_load_n(&g_current_scene_heap, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&g_current_scene_heap, 0ull, __ATOMIC_RELEASE);
        }
        wiiu_mutex_lock(g_actor_heap_lock);
        if (owner == g_char_anim_arena) g_char_anim_arena = 0ull;
        wiiu_mutex_unlock(g_actor_heap_lock);
    }

    // Run ~ExpHeap() FIRST while spilled blocks are still valid
    mock_orig_destroy(owner);

    if (owner) {
        actor_heap_unregister(owner, o_start, o_end);
    }

    if (is_scene_destroy) {
        if (cur_ui != 0 && cur_ui != owner &&
            __atomic_load_n(&g_scene_spill_cnt, __ATOMIC_ACQUIRE) > 0u) {
            scene_spill_drain_target_heap(cur_ui);
        }
        actor_heap_reset();
    } else if (track_cleanup &&
               cur_scene == __atomic_load_n(&g_current_scene_heap, __ATOMIC_ACQUIRE) &&
               __atomic_load_n(&g_scene_spill_cnt, __ATOMIC_ACQUIRE) > 0u) {
        // Stack-local batch collect + UNLOCK g_actor_heap_lock BEFORE mock_orig_free!
        uint64_t batch_h[128];
        uint64_t batch_p[128];
        uint32_t cur_scene32 = (uint32_t)cur_scene;
        uint32_t cur_ui32    = (uint32_t)cur_ui;
        uint32_t owner32     = (uint32_t)owner;
        uint32_t os32        = (uint32_t)o_start;
        uint32_t oe32        = (uint32_t)o_end;
        for (;;) {
            uint32_t nfree = 0u;
            wiiu_mutex_lock(g_actor_heap_lock);
            uint32_t i = 0u;
            while (i < g_scene_spill_cnt && nfree < 128u) {
                uint32_t oh = g_scene_spills[i].owner_heap;
                uint32_t sh = g_scene_spills[i].scene_heap;
                if ((sh == cur_scene32 || (cur_ui32 != 0u && sh == cur_ui32)) &&
                    (oh == owner32 || (os32 != 0u && oh >= os32 && oh < oe32))) {
                    batch_h[nfree] = (uint64_t)sh;
                    batch_p[nfree] = (uint64_t)g_scene_spills[i].ptr;
                    nfree++;
                    scene_spill_erase_dense_locked(i);
                } else {
                    i++;
                }
            }
            g_scene_spill_freed_total += nfree;
            wiiu_mutex_unlock(g_actor_heap_lock);
            if (nfree == 0u) break;
            for (uint32_t k = 0; k < nfree; k++) {
                if (heap_contains_ptr(batch_h[k], batch_p[k])) {
                    mock_orig_free(batch_h[k], batch_p[k]);
                }
            }
        }
    }
}

// ============================================================================
// 3-thread concurrent driver (6,000 cycles)
// ============================================================================
#define NUM_ARES_MGRS 4
#define NUM_CYCLES    6000u

static MockAresHeapMgr s_mgrs[NUM_ARES_MGRS];
static volatile int    s_stop_workers = 0;

static void *worker_release_and_spill(void *arg) {
    uint32_t tid = *(uint32_t *)arg;
    uint32_t iter = 0u;
    while (!__atomic_load_n(&s_stop_workers, __ATOMIC_ACQUIRE)) {
        // Hammer releaseUnitHeap on all 4 AresHeapMgrs concurrently with finalizer!
        MockAresHeapMgr *m = &s_mgrs[(iter + tid) % NUM_ARES_MGRS];
        uint64_t out_ph = 0x1234ull;
        uint32_t probe = 0x10000000u + (iter & 0xFFFu);
        (void)hle_ares_release_unit_heap_guard(m, &out_ph, probe);

        // Hammer spill record + lock-free fast-path free + ExpHeap::mCS lock
        uint64_t scene = __atomic_load_n(&g_current_scene_heap, __ATOMIC_ACQUIRE);
        uint64_t ui    = __atomic_load_n(&g_ui_stage_parent_heap, __ATOMIC_ACQUIRE);
        uint32_t aidx  = (iter + tid) & 7u;
        uint64_t owner = s_actor_heap_objs[aidx].ga;
        if (scene != 0ull) {
            uint64_t dst = ((iter & 3u) == 0u) ? ui : scene;
            uint64_t ptr = (dst == ui)
                ? (s_ui_heap_obj.start + ((tid * 1024u + (iter & 255u)) << 4))
                : (s_scene_heap_obj.start + ((tid * 1024u + (iter & 255u)) << 4));
            actor_heap_register(owner);
            scene_spill_record(dst, owner, ptr);
            if ((iter & 1u) == 0u) {
                hle_exp_heap_free_wrap(dst, ptr);
            }
        }
        iter++;
    }
    return NULL;
}

int main(void) {
    g_ares_lifecycle_lock = wiiu_mutex_create();
    g_actor_heap_lock     = wiiu_mutex_create();

    // Initialize mock guest heaps
    s_scene_heap_obj = (MockGuestHeap){ .ga = 0x20000000u, .start = 0x20000000u, .size = 0x01000000u };
    s_ui_heap_obj    = (MockGuestHeap){ .ga = 0x22000000u, .start = 0x22000000u, .size = 0x01000000u };
    pthread_mutex_init(&s_scene_heap_obj.cs, NULL);
    pthread_mutex_init(&s_ui_heap_obj.cs, NULL);
    for (int i = 0; i < 8; i++) {
        s_actor_heap_objs[i] = (MockGuestHeap){
            .ga    = 0x20100000u + (uint32_t)i * 0x40000u,
            .start = 0x20100000u + (uint32_t)i * 0x40000u,
            .size  = 0x40000u,
        };
        pthread_mutex_init(&s_actor_heap_objs[i].cs, NULL);
    }
    __atomic_store_n(&g_current_scene_heap, s_scene_heap_obj.ga, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ui_stage_parent_heap, s_ui_heap_obj.ga, __ATOMIC_RELEASE);

    for (int i = 0; i < NUM_ARES_MGRS; i++) {
        s_mgrs[i].guest_id = 0x10000000ull + (uint64_t)i * 0x1000ull;
        __atomic_store_n(&s_mgrs[i].mHeap, alloc_mock_expheap(0x10000000u, 0x100000u), __ATOMIC_RELEASE);
    }

    // Spawn 2 concurrent worker threads (total 3 threads with main)
    uint32_t tid1 = 1u, tid2 = 2u;
    pthread_t w1, w2;
    assert(pthread_create(&w1, NULL, worker_release_and_spill, &tid1) == 0);
    assert(pthread_create(&w2, NULL, worker_release_and_spill, &tid2) == 0);

    // Main thread drives 6,000+ finalize/re-init cycles + actor/scene destroy cycles
    for (uint32_t cyc = 0; cyc < NUM_CYCLES; cyc++) {
        int m_idx = (int)(cyc % NUM_ARES_MGRS);
        // 1. Finalize -> waits for in-flight releaseUnitHeap -> clears mHeap -> free()s mHeap!
        hle_ares_heap_mgr_finalize_safe(&s_mgrs[m_idx]);
        // Double-finalize on already-finalized mgr must be a safe no-op
        hle_ares_heap_mgr_finalize_safe(&s_mgrs[m_idx]);

        // Re-populate with a brand-new malloc()'d MockExpHeap under lifecycle lock
        MockExpHeap *fresh = alloc_mock_expheap(0x10000000u, 0x100000u);
        wiiu_mutex_lock(g_ares_lifecycle_lock);
        __atomic_store_n(&s_mgrs[m_idx].mHeap, fresh, __ATOMIC_RELEASE);
        wiiu_mutex_unlock(g_ares_lifecycle_lock);

        // 2. Periodically destroy actor sub-heaps and full scene heap!
        if ((cyc & 7u) == 3u) {
            uint32_t aidx = (cyc >> 3) & 7u;
            hle_exp_heap_destroy_wrap(s_actor_heap_objs[aidx].ga);
        }
        if ((cyc & 63u) == 63u) {
            hle_exp_heap_destroy_wrap(s_scene_heap_obj.ga);
            __atomic_store_n(&g_current_scene_heap, s_scene_heap_obj.ga, __ATOMIC_RELEASE);
        }
    }

    __atomic_store_n(&s_stop_workers, 1, __ATOMIC_RELEASE);
    pthread_join(w1, NULL);
    pthread_join(w2, NULL);

    // Final cleanup: finalize all remaining mock heaps so ASan leak checker sees zero leaks
    for (int i = 0; i < NUM_ARES_MGRS; i++) {
        hle_ares_heap_mgr_finalize_safe(&s_mgrs[i]);
        assert(s_mgrs[i].mHeap == NULL);
    }
    hle_exp_heap_destroy_wrap(s_scene_heap_obj.ga);

    // Verify all s_ares_lc slots returned to clean idle state
    for (uint32_t i = 0; i < ARES_LC_MAX; i++) {
        assert(s_ares_lc[i].hm == 0ull);
        assert(s_ares_lc[i].inflight == 0u);
        assert(!s_ares_lc[i].finalizing);
    }
    assert(s_ares_finalize_freed == NUM_CYCLES + NUM_ARES_MGRS);

    pthread_mutex_destroy(&s_scene_heap_obj.cs);
    pthread_mutex_destroy(&s_ui_heap_obj.cs);
    for (int i = 0; i < 8; i++) pthread_mutex_destroy(&s_actor_heap_objs[i].cs);
    wiiu_mutex_destroy(g_ares_lifecycle_lock);
    wiiu_mutex_destroy(g_actor_heap_lock);

    printf("PASS test_ares_expheap_lifecycle: cycles=%u freed=%llu rel_ok=%llu rel_abort=%llu spills_drained=%u\n",
           NUM_CYCLES,
           (unsigned long long)s_ares_finalize_freed,
           (unsigned long long)s_ares_release_completed,
           (unsigned long long)s_ares_release_aborted,
           (unsigned)g_scene_spill_freed_total);
    return 0;
}
