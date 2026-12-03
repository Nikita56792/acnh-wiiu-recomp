// Horizon OS kernel & SVC emulator for Wii U Cafe OS / WUT (and POSIX host testing).
// Implements all 28+ Horizon SVCs, 100% Big-Endian safe atomic guest memory operations,
// compact 256 KiB Wii U host thread stacks, and 3-core Espresso affinity mapping.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#ifdef __WIIU__
#include <coreinit/thread.h>
#endif

#include "guest_mem.h"
#include "kernel.h"
#include "rt.h"
#include "wiiu_platform.h"

// ============================================================================
// Horizon result codes & constants
// ============================================================================
#undef R_OK
#define R_OK              0u
#define R_TIMEOUT         0xEA01u
#define R_CANCELLED       0xEC01u
#define R_INVALID_HANDLE  0xE401u
#define R_INVALID_STATE   0xFA01u
#define R_INVALID_ADDRESS 0xCC01u
#define R_NOT_FOUND       0xF201u
#define R_INVALID_ENUM    0xF001u
#define R_OUT_OF_RESOURCE 0xD001u

#define PSEUDO_THREAD     0xFFFF8000u
#define PSEUDO_PROCESS    0xFFFF8001u
#define WAITERS_BIT       0x40000000u

#define ACNH_TITLE_ID     0x01006F8002326000ull

#ifdef __WIIU__
#define HOST_MAIN_THREAD_STACK_SZ   (128u * 1024u) // 128 KiB host stack for main thread
#define HOST_WORKER_THREAD_STACK_SZ (64u * 1024u)  // 64 KiB compact stack for ~54 workers (-10.1 MiB MEM2!)
#else
#define HOST_MAIN_THREAD_STACK_SZ   (8u * 1024u * 1024u)
#define HOST_WORKER_THREAD_STACK_SZ (8u * 1024u * 1024u)
#endif

// ============================================================================
// Endian-safe lock-free atomic 32-bit guest memory primitives
// Guest memory always stores Little-Endian 32-bit words; on Wii U (__WIIU__),
// aligned 32-bit ops use inline rA=0 lwarx/stwcx. + lwbrx/stwbrx + lwsync/isync
// matching cpu_atomics.c and nn_os_hot_hle.c with ZERO OSFastMutex overhead!
// HARD INVARIANT: rA == 0 on EVERY lwarx/stwcx. (Cemu 2.6 JIT miscompiles rA != 0).
// ============================================================================
#ifdef __WIIU__
static inline bool k_ppc_cas32_le_acq(volatile uint32_t *wptr, uint32_t *expected_le, uint32_t desired_le) {
    uint32_t exp_be = __builtin_bswap32(*expected_le);
    uint32_t des_be = __builtin_bswap32(desired_le);
    uint32_t got_be;
    __asm__ __volatile__(
        "1: lwarx  %0, 0, %2\n\t"
        "   cmpw   %0, %3\n\t"
        "   bne-   2f\n\t"
        "   stwcx. %4, 0, %2\n\t"
        "   bne-   1b\n\t"
        "   lwsync\n\t"
        "2:"
        : "=&r"(got_be), "+m"(*wptr)
        : "r"(wptr), "r"(exp_be), "r"(des_be)
        : "cc", "memory"
    );
    if (__builtin_expect(got_be == exp_be, 1)) return true;
    *expected_le = __builtin_bswap32(got_be);
    return false;
}

static inline bool k_ppc_cas32_le_rel(volatile uint32_t *wptr, uint32_t *expected_le, uint32_t desired_le) {
    uint32_t exp_be = __builtin_bswap32(*expected_le);
    uint32_t des_be = __builtin_bswap32(desired_le);
    uint32_t got_be;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %2\n\t"
        "   cmpw   %0, %3\n\t"
        "   bne-   2f\n\t"
        "   stwcx. %4, 0, %2\n\t"
        "   bne-   1b\n\t"
        "2:"
        : "=&r"(got_be), "+m"(*wptr)
        : "r"(wptr), "r"(exp_be), "r"(des_be)
        : "cc", "memory"
    );
    if (__builtin_expect(got_be == exp_be, 1)) return true;
    *expected_le = __builtin_bswap32(got_be);
    return false;
}

static inline bool k_ppc_cas32_le_acqrel(volatile uint32_t *wptr, uint32_t *expected_le, uint32_t desired_le) {
    uint32_t exp_be = __builtin_bswap32(*expected_le);
    uint32_t des_be = __builtin_bswap32(desired_le);
    uint32_t got_be;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %2\n\t"
        "   cmpw   %0, %3\n\t"
        "   bne-   2f\n\t"
        "   stwcx. %4, 0, %2\n\t"
        "   bne-   1b\n\t"
        "   lwsync\n\t"
        "2:"
        : "=&r"(got_be), "+m"(*wptr)
        : "r"(wptr), "r"(exp_be), "r"(des_be)
        : "cc", "memory"
    );
    if (__builtin_expect(got_be == exp_be, 1)) return true;
    *expected_le = __builtin_bswap32(got_be);
    return false;
}

// Raw guest-LE word CAS (0 -> desired_le) with acquire barrier: ZERO bswap, rA == 0 always!
static inline uint32_t k_ppc_cas32_raw_zero_to_acq(volatile uint32_t *wptr, uint32_t desired_le) {
    uint32_t got_le;
    __asm__ __volatile__(
        "1: lwarx  %0, 0, %2\n\t"
        "   cmpwi  %0, 0\n\t"
        "   bne-   2f\n\t"
        "   stwcx. %3, 0, %2\n\t"
        "   bne-   1b\n\t"
        "   lwsync\n\t"
        "2:"
        : "=&r"(got_le), "+m"(*wptr)
        : "r"(wptr), "r"(desired_le)
        : "cc", "memory"
    );
    return got_le;
}

// Raw guest-LE word CAS (expected_le -> 0) with release barrier: ZERO bswap, rA == 0 always!
static inline uint32_t k_ppc_cas32_raw_to_zero_rel(volatile uint32_t *wptr, uint32_t expected_le) {
    uint32_t got_le;
    uint32_t zero = 0u;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %2\n\t"
        "   cmpw   %0, %3\n\t"
        "   bne-   2f\n\t"
        "   stwcx. %4, 0, %2\n\t"
        "   bne-   1b\n\t"
        "2:"
        : "=&r"(got_le), "+m"(*wptr)
        : "r"(wptr), "r"(expected_le), "r"(zero)
        : "cc", "memory"
    );
    return got_le;
}
#endif

__attribute__((noinline))
static uint32_t g_atomic_ld32_unaligned(const uint8_t *rawp, uint32_t ga32) {
    uint32_t b = (ga32 >> 3) & 63u;
    wiiu_atomic_lock(b);
    uint32_t v = le_ld32(rawp);
    wiiu_atomic_unlock(b);
    return v;
}

__attribute__((noinline))
static void g_atomic_st32_unaligned(uint8_t *rawp, uint32_t ga32, uint32_t val_le) {
    uint32_t b = (ga32 >> 3) & 63u;
    wiiu_atomic_lock(b);
    le_st32(rawp, val_le);
    wiiu_atomic_unlock(b);
}

__attribute__((noinline))
static bool g_atomic_cas32_unaligned(uint8_t *rawp, uint32_t ga32, uint32_t *expected_le, uint32_t desired_le) {
    uint32_t b = (ga32 >> 3) & 63u;
    wiiu_atomic_lock(b);
    uint32_t cur = le_ld32(rawp);
    bool ok = (cur == *expected_le);
    if (ok) le_st32(rawp, desired_le);
    else    *expected_le = cur;
    wiiu_atomic_unlock(b);
    return ok;
}

static inline uint32_t g_atomic_ld32_ptr(const uint8_t *rawp, uint64_t ga) {
#ifdef __WIIU__
    if (__builtin_expect(((uintptr_t)rawp & 3u) == 0u, 1)) {
        uint32_t v;
        __asm__ __volatile__(
            "lwbrx %0, 0, %1\n\t"
            "lwsync"
            : "=r"(v)
            : "r"(rawp), "m"(*(const volatile uint32_t *)rawp)
            : "memory"
        );
        return v;
    }
#endif
    return g_atomic_ld32_unaligned(rawp, (uint32_t)ga);
}

static inline uint32_t g_atomic_ld32(uint64_t ga) {
    return g_atomic_ld32_ptr((const uint8_t *)g_cptr(ga), ga);
}

static inline void g_atomic_st32(uint64_t ga, uint32_t val_le) {
    uint8_t *rawp = (uint8_t *)g_ptr(ga);
#ifdef __WIIU__
    if (__builtin_expect(((uintptr_t)rawp & 3u) == 0u, 1)) {
        __asm__ __volatile__(
            "lwsync\n\t"
            "stwbrx %1, 0, %2"
            : "=m"(*(volatile uint32_t *)rawp)
            : "r"(val_le), "r"(rawp)
            : "memory"
        );
        return;
    }
#endif
    g_atomic_st32_unaligned(rawp, (uint32_t)ga, val_le);
}

static inline bool g_atomic_cas32_acq_ptr(uint8_t *rawp, uint64_t ga, uint32_t *expected_le, uint32_t desired_le) {
#ifdef __WIIU__
    if (__builtin_expect(((uintptr_t)rawp & 3u) == 0u, 1)) {
        return k_ppc_cas32_le_acq((volatile uint32_t *)rawp, expected_le, desired_le);
    }
#endif
    return g_atomic_cas32_unaligned(rawp, (uint32_t)ga, expected_le, desired_le);
}

static inline bool g_atomic_cas32_rel_ptr(uint8_t *rawp, uint64_t ga, uint32_t *expected_le, uint32_t desired_le) {
#ifdef __WIIU__
    if (__builtin_expect(((uintptr_t)rawp & 3u) == 0u, 1)) {
        return k_ppc_cas32_le_rel((volatile uint32_t *)rawp, expected_le, desired_le);
    }
#endif
    return g_atomic_cas32_unaligned(rawp, (uint32_t)ga, expected_le, desired_le);
}

static inline bool g_atomic_cas32_acqrel_ptr(uint8_t *rawp, uint64_t ga, uint32_t *expected_le, uint32_t desired_le) {
#ifdef __WIIU__
    if (__builtin_expect(((uintptr_t)rawp & 3u) == 0u, 1)) {
        return k_ppc_cas32_le_acqrel((volatile uint32_t *)rawp, expected_le, desired_le);
    }
#endif
    return g_atomic_cas32_unaligned(rawp, (uint32_t)ga, expected_le, desired_le);
}

static inline bool g_atomic_cas32(uint64_t ga, uint32_t *expected_le, uint32_t desired_le) {
    return g_atomic_cas32_acqrel_ptr((uint8_t *)g_ptr(ga), ga, expected_le, desired_le);
}

// ============================================================================
// Thread-local current KThread (OSThreadSpecific on Wii U: zero .tbss TLS issues!)
// ============================================================================
#ifdef __WIIU__
static inline KThread *get_cur_thread(void) {
    return (KThread *)OSGetThreadSpecific(OS_THREAD_SPECIFIC_0);
}
static inline void set_cur_thread(KThread *t) {
    OSSetThreadSpecific(OS_THREAD_SPECIFIC_0, (void *)t);
}
#else
static __thread KThread *t_cur_host = NULL;
static inline KThread *get_cur_thread(void) { return t_cur_host; }
static inline void set_cur_thread(KThread *t) { t_cur_host = t; }
#endif

// ============================================================================
// Private KThread extension (allocated by thread_new, KThread at offset 0).
// Caches up to 16 KObject* handles per WaitSynchronization call so kernel_signal()
// wakes ONLY threads waiting on that exact object (eliminates thundering herd).
// ============================================================================
#define KTHREAD_SYNC_CACHE_MAX 16

typedef struct KThreadEx {
    KThread  base;
    KObject *sync_objs[KTHREAD_SYNC_CACHE_MAX];
    int32_t  sync_obj_count;
    bool     sync_overflow;
    KThread **wait_bucket; // current O(1) hash bucket head when queued, else NULL
} KThreadEx;

_Static_assert(offsetof(KThreadEx, base) == 0, "KThreadEx.base must be at offset 0");

static inline KThreadEx *kthread_ex(KThread *t) {
    return (KThreadEx *)t;
}

// ============================================================================
// Global kernel state (g_gx2_in_rpc isolated on its own 32B cache line away
// from g_klock / g_waitlist to prevent cross-core false sharing)
// ============================================================================
extern volatile uint64_t g_nvn_presents;
extern volatile uint32_t g_nvn_last_frame_draws;

volatile uint32_t __attribute__((aligned(32))) g_gx2_in_rpc = 0u;
uint32_t          __attribute__((aligned(32))) g_rt_prof_cnts[32];
uint32_t         *g_rt_prof_ptr = g_rt_prof_cnts;

#define WAITLIST_BUCKETS 64u
#define WAITLIST_MASK    (WAITLIST_BUCKETS - 1u)

static inline uint32_t waitlist_bucket(uint64_t addr) {
    return ((uint32_t)addr >> 2) & WAITLIST_MASK;
}

WiiuMutex * __attribute__((aligned(32))) g_klock = NULL;
KThread   * __attribute__((aligned(32))) g_waitlist = NULL; // kept for kernel.h ABI compatibility
static KThread *g_waitlist_ht[WAITLIST_BUCKETS] __attribute__((aligned(32)));
volatile int                             g_rt_unwind = 0;

// Dedicated arbiter lock & 64-bucket waitlist for svcWaitForAddress / svcSignalToAddress
// (WaitLightEventImpl / SignalLightEventImpl). Strictly never nested with g_klock
// (100% deadlock-free), eliminating LightEvent contention against mutex/condvar/event SVCs.
static WiiuMutex * __attribute__((aligned(32))) g_arb_lock = NULL;
static KThread   *g_arb_waitlist_ht[WAITLIST_BUCKETS] __attribute__((aligned(32)));
static WiiuCond  *                              g_arb_nothread_cond = NULL;

static WiiuCond  *g_nothread_cond = NULL;
static WiiuMutex *s_cxa_guard_mtx = NULL;
static WiiuCond  *s_cxa_guard_cv  = NULL;
static KThread   * __attribute__((aligned(32))) g_syncwaiters = NULL;
static KThread   *g_threads = NULL;
static KThread   *g_main_thread = NULL;

#define MAX_HANDLES 4096
static KObject *g_handles[MAX_HANDLES];

static void ensure_klock(void) {
    if (!g_klock)             g_klock             = wiiu_mutex_create();
    if (!g_nothread_cond)     g_nothread_cond     = wiiu_cond_create();
    if (!g_arb_lock)          g_arb_lock          = wiiu_mutex_create();
    if (!g_arb_nothread_cond) g_arb_nothread_cond = wiiu_cond_create();
    if (!s_cxa_guard_mtx)     s_cxa_guard_mtx     = wiiu_mutex_create();
    if (!s_cxa_guard_cv)      s_cxa_guard_cv      = wiiu_cond_create();
}

static inline uint32_t kernel_current_switch_core(void) {
    // Always return the thread's assigned Switch logical core (0, 1, or 2), NOT physical
    // OSGetCoreId(): workers float across all 3 physical Espresso cores (affinity 0x7u) for
    // throughput, while ACNH's 3-core scene barriers (e.g. thr 80/136/137 pinned to Switch
    // cores 0/1/2) index per-core slots by nn::os::GetCurrentCoreNumber() and deadlock if
    // two barrier threads ever observe the same core ID!
    KThread *cur = get_cur_thread();
    return cur ? (uint32_t)cur->core : 0u;
}

// ============================================================================
// Handle table
// ============================================================================
static uint32_t handle_alloc(KObject *o) {
    for (int i = 1; i < MAX_HANDLES; i++) {
        if (!g_handles[i]) {
            g_handles[i] = o;
            o->refs++;
            return (uint32_t)(0x100 + i);
        }
    }
    FATAL("kernel: out of handles (%d)", MAX_HANDLES);
}

KObject *handle_get(uint32_t h) {
    if (h == PSEUDO_THREAD) {
        KThread *cur = get_cur_thread();
        return cur ? &cur->obj : NULL;
    }
    if (h < 0x101u || h >= 0x100u + MAX_HANDLES) return NULL;
    return g_handles[h - 0x100u];
}

uint32_t kernel_new_handle(KObject *o) {
    ensure_klock();
    wiiu_mutex_lock(g_klock);
    uint32_t h = handle_alloc(o);
    wiiu_mutex_unlock(g_klock);
    return h;
}

static void handle_close(uint32_t h) {
    KObject *o = handle_get(h);
    if (!o || h == PSEUDO_THREAD) return;
    g_handles[h - 0x100u] = NULL;
    o->refs--;
}

static void wake_thread(KThread *t) {
    if (t && t->cond) wiiu_cond_signal(t->cond);
}

void kernel_signal(KObject *o) {
    // Caller holds g_klock
    if (!o) return;
    o->signaled = true;
    for (KThread *t = g_syncwaiters; t; t = t->snext) {
        KThreadEx *tex = kthread_ex(t);
        if (tex->sync_overflow) {
            wake_thread(t);
            continue;
        }
        for (int32_t i = 0; i < tex->sync_obj_count; i++) {
            if (tex->sync_objs[i] == o) {
                wake_thread(t);
                break;
            }
        }
    }
}

void kernel_signal_locked(KObject *o) {
    ensure_klock();
    wiiu_mutex_lock(g_klock);
    kernel_signal(o);
    wiiu_mutex_unlock(g_klock);
}

// ============================================================================
// Time & Switch 19.2 MHz tick counter
// ============================================================================
uint64_t rt_game_ns(void) {
    return wiiu_time_ns();
}

uint64_t rt_ticks(void) {
    return wiiu_switch_ticks();
}

// ============================================================================
// Per-core cooperative/priority scheduling (mirrors Horizon single-core-at-a-time semantics)
// On Wii U Cafe OS (__WIIU__), OSCreateThread with OS_THREAD_ATTRIB_AFFINITY_CPU0/1/2 and
// Cafe OS fixed priorities (2..26) ALREADY implements hardware preemptive single-core priority
// scheduling! Running a user-space CoreSched mutex on top of Cafe OS causes priority-inversion
// starvation when a lower-priority CPU-bound worker (e.g. island BFS) never enters rt_svc().
// ============================================================================
#ifdef __WIIU__

static void init_core_sched(void) {}
static void sched_acquire(KThread *t) { (void)t; }
static void sched_release(KThread *t) { (void)t; }
void kernel_block_begin(void) {}
void kernel_sched_point(void) {}
void kernel_yield_to_urgent(uint64_t max_ns) {
    (void)max_ns;
    wiiu_thread_yield();
}

#else

typedef struct CoreSched {
    WiiuMutex *m;
    KThread   *owner;
    uint64_t   tickets;
    KThread   *waiters[64];
    int        nw;
} CoreSched;

static CoreSched g_cs[4];

static void init_core_sched(void) {
    for (int i = 0; i < 4; i++) {
        if (!g_cs[i].m) g_cs[i].m = wiiu_mutex_create();
        g_cs[i].owner   = NULL;
        g_cs[i].tickets = 0;
        g_cs[i].nw      = 0;
    }
}

static bool sched_pinned(const KThread *t) {
    return t && t->core >= 0 && t->core < 4 && t->affinity != 0 &&
           (t->affinity & (t->affinity - 1)) == 0;
}

static KThread *sched_best(CoreSched *cs) {
    KThread *b = NULL;
    for (int i = 0; i < cs->nw; i++) {
        KThread *w = cs->waiters[i];
        if (!b || w->prio < b->prio || (w->prio == b->prio && w->sched_ticket < b->sched_ticket)) {
            b = w;
        }
    }
    return b;
}

static void sched_acquire(KThread *t) {
    if (!t || t->sched_core >= 0 || !sched_pinned(t)) return;
    CoreSched *cs = &g_cs[t->core];
    wiiu_mutex_lock(cs->m);
    t->sched_ticket = ++cs->tickets;
    if (cs->nw < 64) cs->waiters[cs->nw++] = t;
    t->sched_waiting = true;
    if (cs->owner && cs->owner->prio > t->prio) cs->owner->sched_preempt = true;

    uint64_t t0 = wiiu_time_ns();
    while (!(cs->owner == NULL && sched_best(cs) == t) && !g_rt_unwind) {
        if (wiiu_time_ns() - t0 > 1000000000ull) break;  // 1s deadlock guard
        wiiu_cond_timedwait_ns(t->sched_cond, cs->m, 20000000ull);
    }
    for (int i = 0; i < cs->nw; i++) {
        if (cs->waiters[i] == t) {
            cs->waiters[i] = cs->waiters[--cs->nw];
            break;
        }
    }
    t->sched_waiting = false;
    if (!cs->owner) {
        cs->owner = t;
        t->sched_core = t->core;
    }
    wiiu_mutex_unlock(cs->m);
}

static void sched_release(KThread *t) {
    if (!t || t->sched_core < 0) return;
    CoreSched *cs = &g_cs[t->sched_core];
    wiiu_mutex_lock(cs->m);
    if (cs->owner == t) cs->owner = NULL;
    t->sched_core = -1;
    KThread *next = cs->owner ? NULL : sched_best(cs);
    if (next && next->sched_cond) wiiu_cond_signal(next->sched_cond);
    wiiu_mutex_unlock(cs->m);
}

void kernel_block_begin(void) {
    KThread *t = get_cur_thread();
    if (t && t->sched_core >= 0) {
        sched_release(t);
        t->sched_resched = true;
    }
}

void kernel_sched_point(void) {
    KThread *t = get_cur_thread();
    if (!t) return;
    if (t->sched_preempt) {
        t->sched_preempt = false;
        sched_release(t);
        sched_acquire(t);
    } else if (t->sched_resched || (t->sched_core < 0 && sched_pinned(t))) {
        t->sched_resched = false;
        sched_acquire(t);
    }
}

void kernel_yield_to_urgent(uint64_t max_ns) {
    (void)max_ns;
    KThread *me = get_cur_thread();
    if (!me) return;
    if (me->sched_core >= 0) {
        sched_release(me);
        sched_acquire(me);
    } else {
        wiiu_thread_yield();
    }
}

#endif  // __WIIU__

// Sleep on current thread's condition while holding `mtx` (either g_klock or g_arb_lock).
// Returns false on timeout.
static bool kwait_until_lock(WiiuMutex *mtx, WiiuCond *fallback_cv, int64_t timeout_ns, uint64_t deadline_ns) {
    KThread *t = get_cur_thread();
    WiiuCond *cv = (t && t->cond) ? t->cond : fallback_cv;
    if (t && t->sched_core >= 0) {
        sched_release(t);
        t->sched_resched = true;
    }
    if (timeout_ns < 0) {
        wiiu_cond_wait(cv, mtx);
        return true;
    }
    uint64_t now = wiiu_time_ns();
    if (now >= deadline_ns) return false;
    return wiiu_cond_timedwait_ns(cv, mtx, deadline_ns - now);
}

static bool kwait_until(int64_t timeout_ns, uint64_t deadline_ns) {
    return kwait_until_lock(g_klock, g_nothread_cond, timeout_ns, deadline_ns);
}

// ============================================================================
// Guest memory region map
// ============================================================================
typedef struct Region {
    uint64_t addr, size;
    uint32_t type, perm;
} Region;

static Region   g_regions[1024];
static int      g_nregions = 0;
static uint64_t g_heap_size = 0;
static uint64_t g_tls_next = TLS_BASE;

uint64_t kernel_heap_size(void) { return g_heap_size; }

static void region_add(uint64_t addr, uint64_t size, uint32_t type, uint32_t perm) {
    if (g_nregions >= 1024) FATAL("kernel: too many memory regions");
    int i = g_nregions++;
    while (i > 0 && g_regions[i - 1].addr > addr) {
        g_regions[i] = g_regions[i - 1];
        i--;
    }
    g_regions[i] = (Region){ addr, size, type, perm };
}

static void region_remove(uint64_t addr) {
    for (int i = 0; i < g_nregions; i++) {
        if (g_regions[i].addr == addr) {
            memmove(&g_regions[i], &g_regions[i + 1],
                    (size_t)(g_nregions - i - 1) * sizeof(Region));
            g_nregions--;
            return;
        }
    }
}

// Endian-safe QueryMemory writer (5 x uint64_t = 0x28 bytes)
static void query_memory(uint64_t addr, uint64_t out_ga) {
    uint64_t prev_end = 0;
    uint64_t info[5] = { 0, 0, 0, 0, 0 };
    for (int i = 0; i < g_nregions; i++) {
        const Region *r = &g_regions[i];
        if (addr >= r->addr && addr < r->addr + r->size) {
            info[0] = r->addr;
            info[1] = r->size;
            info[2] = r->type;
            info[3] = r->perm;
            goto write_out;
        }
        if (addr < r->addr) {
            info[0] = prev_end;
            info[1] = r->addr - prev_end;
            goto write_out;
        }
        prev_end = r->addr + r->size;
    }
    info[0] = prev_end;
    info[1] = (1ull << 39) - prev_end;

write_out:
    for (int i = 0; i < 5; i++) {
        g_st64(out_ga + (uint64_t)i * 8ull, info[i]);
    }
}

// ============================================================================
// Threads & Espresso 3-core affinity mapping
// ============================================================================
static uint64_t g_next_thread_id = 0x50;
static int      g_default_core = 0;

// Map Switch core (0=Main, 1=Aux, 2=IO/Audio) -> Wii U Espresso core
static int switch_core_to_wiiu(int sw_core) {
    switch (sw_core) {
    case 0:  return WIIU_CORE_MAIN;  // Core 1 (2 MiB L2)
    case 1:  return WIIU_CORE_AUX;   // Core 0 (512 KiB L2)
    case 2:  return WIIU_CORE_IO;    // Core 2 (512 KiB L2)
    default: return -1;              // any core
    }
}

// Dynamic worker affinity masks (passed to wiiu_thread_set_affinity_mask, which maps
// Switch bit 0 -> CPU1 [2 MiB L2], bit 1 -> CPU0 [Aux/GX2 512 KiB L2], bit 2 -> CPU2 [IO/Audio]):
//   - Loading screens (draws < 60):  0x7 = CPU0 | CPU1 | CPU2 (all 3 cores chew through boot/loads)
//   - Active 3D gameplay (draws >= 60): full 3-core SMP for barrier workers!
//       * Frame-critical workers (sw_prio <= 48 or PI-boosted: audio/sys 28..32, sead::Worker 42..44,
//         UIJob 45..46, mc::Worker 48): 0x7 (CPU0 | CPU1 | CPU2) at Cafe OS priorities 17..19
//         (strictly below AcnhGx2Owner=10, ACNHAudrenC2/AudoutC2=11..12, AcnhMain=14, and PI=16,
//         so Core 0 + Core 2 run parallel scene/actor/UI barriers while AcnhMain runs on Core 1,
//         Core 1's 2 MiB L2 joins the instant AcnhMain blocks on ANY barrier, and AcnhGx2Owner
//         preempts Core 0 workers instantaneously!)
//       * Background workers (sw_prio >= 49, not boosted: IO/FS/net/async loaders 50..63):
//         0x6 (CPU0 | CPU2) at Cafe OS 22..26, keeping all background/FS/BGM workers 100% off
//         Core 1's 2 MiB L2 and strictly below frame-critical workers while letting idle Core 0
//         absorb background overflow without starving Core 2.
#define WORKER_SW_MASK_LOADING     0x7u
#define WORKER_SW_MASK_3D_CRIT     0x7u
#define WORKER_SW_MASK_3D_BG       0x6u
#define WORKER_FRAME_CRITICAL_PRIO 46

static volatile int s_worker_3d_mode = 0;
static uint32_t     s_worker_mode_streak = 0;

static inline uint32_t kernel_worker_affinity_for_thread(const KThread *t) {
    if (!s_worker_3d_mode) return WORKER_SW_MASK_LOADING;
    if (!t) return WORKER_SW_MASK_3D_BG;
    if (t->prio <= WORKER_FRAME_CRITICAL_PRIO || t->boost_prio != t->prio) {
        return WORKER_SW_MASK_3D_CRIT;
    }
    return WORKER_SW_MASK_3D_BG;
}

// Called once per presented frame from vi_notify_vsync() (Core 0 AcnhGx2Owner).
// Debounces mode switches by 15 consecutive frames so there is zero affinity churn.
void kernel_update_worker_affinity_for_frame(void) {
    uint32_t draws = g_nvn_last_frame_draws;
    int want_3d = (draws >= 60u) ? 1 : 0;
    if (want_3d == s_worker_3d_mode) {
        s_worker_mode_streak = 0u;
        return;
    }
    if (++s_worker_mode_streak < 15u) return;

    s_worker_3d_mode = want_3d;
    s_worker_mode_streak = 0u;

    WiiuThread *hosts[128];
    uint32_t    masks[128];
    int nhosts = 0;
    int ncrit  = 0;
    if (g_klock) {
        wiiu_mutex_lock(g_klock);
        for (KThread *t = g_threads; t && nhosts < 128; t = t->anext) {
            if (!t->is_main && t->started && !t->finished && t->host) {
                uint32_t m = kernel_worker_affinity_for_thread(t);
                hosts[nhosts] = t->host;
                masks[nhosts] = m;
                if (m != WORKER_SW_MASK_3D_BG) ncrit++;
                nhosts++;
            }
        }
        wiiu_mutex_unlock(g_klock);
    }
    for (int i = 0; i < nhosts; i++) {
        wiiu_thread_set_affinity_mask(hosts[i], masks[i]);
    }
    LOG("[kernel] worker affinity -> %s (draws=%u, workers=%d, crit=%d, bg=%d)\n",
        want_3d ? "3D(crit=0x7,bg=0x6)" : "LOAD(all=0x7)",
        (unsigned)draws, nhosts, ncrit, nhosts - ncrit);
}

// Map Switch worker priority (0..63, lower = more urgent) -> Cafe OS priority:
//   - Frame-critical workers (sw_prio <= 46): Cafe OS 17..19 (strictly below AcnhGx2Owner=10,
//     ACNHAudrenC2=11, ACNHAudoutC2=12, AcnhCondTimer=13, AcnhMain=14, AcnhProfSampler=15,
//     PI ceiling=16; allowed on CPU0|CPU1|CPU2 in 3D mode):
//       * sw_prio 37..44 (ActorCalcSub* / ActorMultiCalc / sead::Worker*) -> 17
//       * sw_prio <= 36 (guest audio / system critical, 28..32)           -> 18
//         (strictly below ActorCalcSub*/sead::Worker* so guest audio never preempts physics/model
//         workers during t12_amc_bar / FixedSizeJQ; real-time hardware audio stays at
//         ACNHAudrenC2=11 and ACNHAudoutC2=12 so audio never glitches!)
//       * sw_prio 45..46 (AppJobMgr / UIJob)                              -> 19
//   - Frame-assisting / background loader workers (sw_prio 47..49): Cafe OS 22 (strictly above
//     background polling threads; confined to CPU0|CPU2 in 3D mode):
//       * sw_prio 47..49 (mc::Worker 48 / background loaders)  -> 22
//   - Low-priority background workers (sw_prio >= 50: enl::TaskThread, aal::LowPrioWorkerThread,
//     FS/IO/net/async loaders): Cafe OS 24..27 (strictly below frame-critical 17..19 and
//     frame-assisting 22 workers so background polling NEVER preempts ActorMultiCalc /
//     sead::WorkerMgr / AppJobMgr / UIJob / mc::Worker on Core 2; strictly above AcnhLogWriter=29)
static int worker_prio_to_wiiu(int sw_prio) {
    if (sw_prio < 0)  sw_prio = 0;
    if (sw_prio > 63) sw_prio = 63;
    if (sw_prio <= WORKER_FRAME_CRITICAL_PRIO) {
        if (sw_prio >= 37 && sw_prio <= 44) return 17;
        if (sw_prio <= 36) return 18;
        return 19;
    }
    if (sw_prio <= 49) {
        return 22;
    }
    int p = 24 + ((sw_prio - 50) * 3) / 13;
    if (p < 24) p = 24;
    if (p > 27) p = 27;
    return p;
}

static int thread_base_wiiu_prio(const KThread *t) {
    return t->is_main ? 14 : worker_prio_to_wiiu(t->prio);
}

void rt_unwind_point(void) {
    if (__builtin_expect(g_rt_unwind, 0)) {
        KThread *cur = get_cur_thread();
        if (cur) longjmp(cur->unwind, 1);
    }
}

static void guest_thread_entry(void *arg) {
    KThread *t = (KThread *)arg;
    set_cur_thread(t);
    t->sched_core = -1;
    sched_acquire(t);

    if (!setjmp(t->unwind)) {
        guest_call(&t->cpu, t->entry);
    }

    setjmp_thread_exit(t->id);
    sched_release(t);
    wiiu_mutex_lock(g_klock);
    t->finished = true;
    kernel_signal(&t->obj);
    wiiu_mutex_unlock(g_klock);
    set_cur_thread(NULL);
}

static KThread *thread_new(uint64_t entry, uint64_t arg, uint64_t stack_top, int prio, int core, bool is_main) {
    ensure_klock();
    KThreadEx *tex = (KThreadEx *)wiiu_mem2_alloc(sizeof(KThreadEx), 16);
    if (!tex) FATAL("kernel: out of memory allocating KThread");
    memset(tex, 0, sizeof(*tex));
    KThread *t = &tex->base;

    uint32_t dcsz = is_main ? DISPATCH_CACHE_SIZE : DISPATCH_CACHE_WORKER_SIZE;
    t->dcache = (DispatchCacheEntry *)wiiu_mem2_alloc(
        dcsz * sizeof(DispatchCacheEntry), 64);
    t->dcache_mask = dcsz - 1u;
    if (t->dcache) {
        memset(t->dcache, 0, dcsz * sizeof(DispatchCacheEntry));
    }

    t->sched_core = -1;
    if (core == -2) {
        if (is_main) {
            core = g_default_core;
            t->affinity = (core >= 0 && core < 4) ? (1ull << core) : 0x5ull;
        } else {
            // Unblock all 3 Espresso cores (0x7 = CPU0 | CPU1 | CPU2 = OS_THREAD_ATTRIB_AFFINITY_ANY)
            // for ACNH workers at Cafe OS prio >= 16: AcnhGx2Owner (prio 10 on Core 0) and
            // AcnhMain (prio 15 on Core 1) always preempt workers immediately when ready,
            // while workers utilize Core 0 whenever GX2 is idle/in VSync!
            core = 2;
            t->affinity = 0x7ull;
        }
    } else {
        if (is_main) {
            t->affinity = (core >= 0 && core < 4) ? (1ull << core) : 0x1ull;
        } else {
            if (core < 0 || core > 2) core = 2;
            t->affinity = 0x7ull;
        }
    }
    t->cond       = wiiu_cond_create();
    t->sched_cond = wiiu_cond_create();
    t->obj.type   = KOBJ_THREAD;
    t->entry      = entry;
    t->prio       = prio;
    t->boost_prio = prio;
    t->core       = (core < 0) ? 0 : core;

    t->cpu.x[0]      = arg;
    t->cpu.sp        = stack_top & ~15ull;
    t->cpu.excl_addr = ~0ull;
    t->cpu.mem       = g_guest_base;   // CRITICAL: cached arena base pointer
    t->cpu.thread    = t;
#if CPU_HAS_INLINE_DCACHE
    {
        CpuDcacheSlot *dslot = cpu_dcache_slot(&t->cpu);
        dslot->dcache      = t->dcache;
        dslot->dcache_mask = t->dcache_mask;
    }
#endif

    wiiu_mutex_lock(g_klock);
    t->id  = g_next_thread_id++;
    t->tlr = g_tls_next;
    g_tls_next += 0x200ull;
    if (g_tls_next > TLS_BASE + TLS_SIZE) {
        wiiu_mutex_unlock(g_klock);
        FATAL("kernel: TLS_BASE exhausted");
    }
    g_zero(t->tlr, 0x200);
    t->cpu.tpidrro = t->tlr;
    t->anext = g_threads;
    g_threads = t;
    wiiu_mutex_unlock(g_klock);
    return t;
}

static void thread_start(KThread *t) {
    char name[32];
    snprintf(name, sizeof(name), t->is_main ? "AcnhMain" : "AcnhThr%u", (unsigned)t->id);
    int wcore = t->is_main ? WIIU_CORE_MAIN : WIIU_CORE_IO;
    int wprio = thread_base_wiiu_prio(t);
    uint32_t hstack = t->is_main ? HOST_MAIN_THREAD_STACK_SZ : HOST_WORKER_THREAD_STACK_SZ;
    t->started = true;
    t->host = wiiu_thread_create(name, guest_thread_entry, t,
                                 hstack, wprio, wcore);
    if (!t->host) {
        FATAL("kernel: failed to spawn Wii U thread '%s' (core=%d, prio=%d)", name, wcore, wprio);
    }
    if (!t->is_main) {
        wiiu_thread_set_affinity_mask(t->host, kernel_worker_affinity_for_thread(t));
    }
}

void kernel_invalidate_dcache_addr(uint32_t addr32) {
    if (!g_klock) return;
    wiiu_mutex_lock(g_klock);
    for (KThread *t = g_threads; t; t = t->anext) {
        if (t->dcache) {
            uint32_t h = dcache_hash(addr32, t->dcache_mask);
            if (t->dcache[h].addr == addr32) {
                t->dcache[h].addr = 0;
                t->dcache[h].fn   = NULL;
            }
            if (t->dcache[h + 1u].addr == addr32) {
                t->dcache[h + 1u].addr = 0;
                t->dcache[h + 1u].fn   = NULL;
            }
        }
    }
    wiiu_mutex_unlock(g_klock);
}

KThread *kernel_create_main_thread(uint64_t entry, uint64_t stack_size, int prio, int core) {
    if (stack_size == 0) stack_size = 0x100000ull;
    if (stack_size > STACK_SIZE) stack_size = STACK_SIZE;
    uint64_t aligned = (stack_size + 0xFFFFull) & ~0xFFFFull;
    uint64_t stack = STACK_BASE + STACK_SIZE - aligned;
    g_zero(stack, (size_t)aligned);
    region_add(stack, aligned, 0xB, 3);
    g_default_core = (core >= 0 && core < 4) ? core : 0;

    KThread *t = thread_new(entry, 0, stack + aligned, prio, g_default_core, true);
    t->is_main = true;
    t->handle = kernel_new_handle(&t->obj);
    return t;
}

void kernel_run_main(KThread *t, uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3, uint64_t x4) {
    t->cpu.x[0] = x0;
    t->cpu.x[1] = x1;
    t->cpu.x[2] = x2;
    t->cpu.x[3] = x3;
    t->cpu.x[4] = x4;
    wiiu_mutex_lock(g_klock);
    g_main_thread = t;
    wiiu_mutex_unlock(g_klock);
    thread_start(t);
}

bool kernel_main_finished(void) {
    if (!g_klock || !g_main_thread) return false;
    wiiu_mutex_lock(g_klock);
    bool done = g_main_thread->finished;
    wiiu_mutex_unlock(g_klock);
    return done;
}

uint32_t kernel_current_thread_handle(void) {
    KThread *t = get_cur_thread();
    return t ? t->handle : 0;
}

Cpu *kernel_current_cpu(void) {
    KThread *t = get_cur_thread();
    return t ? &t->cpu : NULL;
}

KThread *kernel_current_thread(void) {
    return get_cur_thread();
}

uint64_t kernel_current_thread_id(void) {
    KThread *t = get_cur_thread();
    return t ? t->id : 0;
}

// ============================================================================
// Horizon Mutex / CondVar / Address Arbiter (100% BE-safe atomics)
// ============================================================================
static bool mutex_acquire_or_mark(uint64_t m_ga, uint32_t tag) {
    for (;;) {
        uint32_t v = g_atomic_ld32(m_ga);
        if (v == 0) {
            if (g_atomic_cas32(m_ga, &v, tag)) return true;
        } else {
            if ((v & WAITERS_BIT) || g_atomic_cas32(m_ga, &v, v | WAITERS_BIT)) {
                return false;
            }
        }
    }
}

static void waitlist_add_bucket(KThread **bucket, KThread *t) {
    KThread **p = bucket;
    while (*p) p = &(*p)->wnext;
    t->wnext = NULL;
    *p = t;
    kthread_ex(t)->wait_bucket = bucket;
}

static void waitlist_remove_cur(KThread *t) {
    KThreadEx *tex = kthread_ex(t);
    KThread **bucket = tex->wait_bucket;
    if (!bucket) return;
    for (KThread **p = bucket; *p; p = &(*p)->wnext) {
        if (*p == t) {
            *p = t->wnext;
            break;
        }
    }
    t->wnext = NULL;
    tex->wait_bucket = NULL;
}

static void waitlist_move_bucket(KThread *t, KThread **new_bucket) {
    waitlist_remove_cur(t);
    waitlist_add_bucket(new_bucket, t);
}

static bool mutex_release(uint64_t addr_ga) {
    KThread *cur = get_cur_thread();
    bool need_restore = (cur && cur->host && cur->boost_prio != cur->prio);
    if (need_restore) cur->boost_prio = cur->prio;
    KThread *next = NULL;
    int count = 0;
    KThread **bucket = &g_waitlist_ht[waitlist_bucket(addr_ga)];
    for (KThread *t = *bucket; t; t = t->wnext) {
        if (t->wait_kind == WAIT_MUTEX && t->wait_addr == addr_ga) {
            if (!next || t->prio < next->prio) next = t;
            count++;
        }
    }
    if (!next) {
        g_atomic_st32(addr_ga, 0);
        return need_restore;
    }
    uint32_t next_tag = next->wait_tag ? next->wait_tag : next->handle;
    g_atomic_st32(addr_ga, next_tag | (count > 1 ? WAITERS_BIT : 0u));
    next->wait_kind = WAIT_NONE;
    next->wait_result = R_OK;
    waitlist_remove_cur(next);
    wake_thread(next);
    return need_restore;
}

static uint32_t block_current_on(WiiuMutex *mtx, WiiuCond *fallback_cv, KThread **bucket, int64_t timeout_ns) {
    KThread *t = get_cur_thread();
    uint64_t deadline_ns = 0ull;
    if (timeout_ns >= 0) {
        uint64_t now = wiiu_time_ns();
        deadline_ns = now + (uint64_t)timeout_ns;
        t->wait_since = now;
    } else {
        t->wait_since = 0ull;
    }
    waitlist_add_bucket(bucket, t);
    while (t->wait_kind != WAIT_NONE) {
        if (g_rt_unwind) {
            t->wait_kind = WAIT_NONE;
            t->wait_result = R_CANCELLED;
            break;
        }
        if (!kwait_until_lock(mtx, fallback_cv, timeout_ns, deadline_ns)) {
            if (t->wait_kind == WAIT_NONE) break;
            t->wait_kind = WAIT_NONE;
            t->wait_result = R_TIMEOUT;
            break;
        }
    }
    waitlist_remove_cur(t);
    return t->wait_result;
}

static uint32_t block_current(int64_t timeout_ns) {
    KThread *t = get_cur_thread();
    return block_current_on(g_klock, g_nothread_cond,
                            &g_waitlist_ht[waitlist_bucket(t->wait_addr)], timeout_ns);
}

static uint32_t svc_arbitrate_lock(uint32_t owner, uint64_t addr, uint32_t tag) {
    wiiu_mutex_lock(g_klock);
    uint32_t v = g_atomic_ld32(addr);
    if (v != (owner | WAITERS_BIT)) {
        wiiu_mutex_unlock(g_klock);
        return R_OK;
    }
    KThread *t = get_cur_thread();
    // Bounded Horizon OS Priority Inheritance: temporarily boost a worker mutex owner to
    // outrun peer workers (17..26), but NEVER boost any guest worker above ceiling prio 16
    // (strictly below AcnhProfSampler=15, AcnhMain=14, AcnhCondTimer=13, Audio/Vsync=11-12, GX2=10).
    // NEVER call wiiu_thread_set_priority/affinity while holding g_klock!
    WiiuThread *boost_host = NULL;
    int         boost_wp   = 0;
    bool        boost_aff  = false;
    uint32_t own_h = owner & ~WAITERS_BIT;
    KObject *own_obj = handle_get(own_h);
    if (own_obj && own_obj->type == KOBJ_THREAD) {
        KThread *own = (KThread *)own_obj;
        if (own->host && !own->is_main && t) {
            int waiter_eff = t->is_main ? -1 : t->boost_prio;
            int waiter_wp  = (waiter_eff < 0) ? 16 : worker_prio_to_wiiu(waiter_eff);
            int own_wp     = (own->boost_prio < 0) ? 16 : worker_prio_to_wiiu(own->boost_prio);
            if (waiter_wp < 16) waiter_wp = 16;
            if (waiter_wp < own_wp) {
                own->boost_prio = waiter_eff;
                boost_host = own->host;
                boost_wp   = waiter_wp;
                boost_aff  = (s_worker_3d_mode != 0 && own->prio > WORKER_FRAME_CRITICAL_PRIO);
            }
        }
    }
    if (boost_host) {
        wiiu_mutex_unlock(g_klock);
        if (!g_rt_unwind) {
            wiiu_thread_set_priority(boost_host, boost_wp);
            if (boost_aff) {
                wiiu_thread_set_affinity_mask(boost_host,
                    s_worker_3d_mode ? WORKER_SW_MASK_3D_CRIT : WORKER_SW_MASK_LOADING);
            }
        }
        wiiu_mutex_lock(g_klock);
        if (g_atomic_ld32(addr) != (owner | WAITERS_BIT)) {
            // Owner already released while g_klock was dropped; undo stale boost if unboosted
            KObject *chk = handle_get(own_h);
            WiiuThread *undo_host = NULL;
            int         undo_wp   = 0;
            uint32_t    undo_aff  = 0;
            if (chk && chk->type == KOBJ_THREAD) {
                KThread *own = (KThread *)chk;
                if (own->host == boost_host && own->boost_prio == own->prio) {
                    undo_host = own->host;
                    undo_wp   = thread_base_wiiu_prio(own);
                    undo_aff  = kernel_worker_affinity_for_thread(own);
                }
            }
            wiiu_mutex_unlock(g_klock);
            if (undo_host && !g_rt_unwind) {
                wiiu_thread_set_priority(undo_host, undo_wp);
                if (boost_aff) {
                    wiiu_thread_set_affinity_mask(undo_host, undo_aff);
                }
            }
            return R_OK;
        }
    }
    t->wait_kind = WAIT_MUTEX;
    t->wait_addr = addr;
    t->wait_tag  = tag;
    uint32_t r = block_current(-1);
    wiiu_mutex_unlock(g_klock);
    return r == R_CANCELLED ? R_OK : r;
}

static uint32_t svc_arbitrate_unlock(uint64_t addr) {
    wiiu_mutex_lock(g_klock);
    bool need_restore = mutex_release(addr);
    KThread *cur = need_restore ? get_cur_thread() : NULL;
    int restore_wp = (cur && cur->host) ? thread_base_wiiu_prio(cur) : 0;
    bool restore_bg_aff = (need_restore && cur && cur->host && !cur->is_main &&
                           s_worker_3d_mode && cur->prio > WORKER_FRAME_CRITICAL_PRIO);
    uint32_t restore_aff = restore_bg_aff ? kernel_worker_affinity_for_thread(cur) : 0u;
    wiiu_mutex_unlock(g_klock);
    // Restore base priority & affinity STRICTLY AFTER releasing g_klock so a lower-prio thread
    // is never preempted while still holding the global kernel mutex!
    if (need_restore && cur && cur->host) {
        wiiu_thread_set_priority(cur->host, restore_wp);
        if (restore_bg_aff) {
            wiiu_thread_set_affinity_mask(cur->host, restore_aff);
        }
    }
    return R_OK;
}

static uint32_t svc_wait_process_wide_key(uint64_t mutex, uint64_t key, uint32_t tag, int64_t timeout) {
    wiiu_mutex_lock(g_klock);
    KThread *t = get_cur_thread();
    t->wait_kind  = WAIT_CONDVAR;
    t->wait_addr  = key;
    t->wait_mutex = mutex;
    t->wait_tag   = tag;
    g_atomic_st32(key, 1u);
    bool need_restore = mutex_release(mutex);
    uint32_t r = block_current(timeout);
    if (r == R_TIMEOUT) {
        bool more = false;
        for (KThread *w = g_waitlist_ht[waitlist_bucket(key)]; w; w = w->wnext) {
            if (w->wait_kind == WAIT_CONDVAR && w->wait_addr == key) { more = true; break; }
        }
        if (!more) g_atomic_st32(key, 0u);
        // Horizon ABI: svcWaitProcessWideKeyAtomic MUST re-acquire mutex before returning R_TIMEOUT!
        if (!mutex_acquire_or_mark(mutex, tag)) {
            t->wait_kind = WAIT_MUTEX;
            t->wait_addr = mutex;
            t->wait_tag  = tag;
            (void)block_current(-1);
        }
    }
    // Restore host base priority STRICTLY AFTER releasing g_klock (and only if not freshly
    // re-boosted after re-acquiring the mutex on wakeup) so workers never leak PI boosts!
    bool do_restore = need_restore && t && t->host && (t->boost_prio == t->prio);
    int  restore_wp = do_restore ? thread_base_wiiu_prio(t) : 0;
    bool restore_bg_aff = (do_restore && !t->is_main &&
                           s_worker_3d_mode && t->prio > WORKER_FRAME_CRITICAL_PRIO);
    uint32_t restore_aff = restore_bg_aff ? kernel_worker_affinity_for_thread(t) : 0u;
    wiiu_mutex_unlock(g_klock);
    if (do_restore) {
        wiiu_thread_set_priority(t->host, restore_wp);
        if (restore_bg_aff) {
            wiiu_thread_set_affinity_mask(t->host, restore_aff);
        }
    }
    return r;
}

static void svc_signal_process_wide_key(uint64_t key, int32_t count) {
    wiiu_mutex_lock(g_klock);
    KThread **key_bucket = &g_waitlist_ht[waitlist_bucket(key)];
    int woken = 0;
    for (;;) {
        if (count > 0 && woken >= count) break;
        KThread *best = NULL;
        for (KThread *t = *key_bucket; t; t = t->wnext) {
            if (t->wait_kind == WAIT_CONDVAR && t->wait_addr == key &&
                (!best || t->prio < best->prio)) {
                best = t;
            }
        }
        if (!best) break;
        woken++;
        uint64_t m = best->wait_mutex;
        best->wait_result = R_OK;
        if (mutex_acquire_or_mark(m, best->wait_tag)) {
            best->wait_kind = WAIT_NONE;
            waitlist_remove_cur(best);
            wake_thread(best);
        } else {
            best->wait_kind = WAIT_MUTEX;
            best->wait_addr = m;
            waitlist_move_bucket(best, &g_waitlist_ht[waitlist_bucket(m)]);
        }
    }
    bool any_left = false;
    for (KThread *t = *key_bucket; t; t = t->wnext) {
        if (t->wait_kind == WAIT_CONDVAR && t->wait_addr == key) {
            any_left = true;
            break;
        }
    }
    if (!any_left) g_atomic_st32(key, 0u);
    wiiu_mutex_unlock(g_klock);
}

enum { ARB_WAIT_LESS = 0, ARB_DEC_WAIT_LESS = 1, ARB_WAIT_EQ = 2 };
enum { ARB_SIGNAL = 0, ARB_SIGNAL_INC_EQ = 1, ARB_SIGNAL_MOD_EQ = 2 };

static uint32_t svc_wait_for_address(uint64_t addr, uint32_t type, int32_t value, int64_t timeout) {
    wiiu_mutex_lock(g_arb_lock);
    int32_t cur = (int32_t)g_atomic_ld32(addr);
    bool wait = false;
    if (type == ARB_WAIT_LESS) {
        wait = cur < value;
    } else if (type == ARB_DEC_WAIT_LESS) {
        uint32_t v = (uint32_t)cur;
        while ((wait = ((int32_t)v < value)) && !g_atomic_cas32(addr, &v, v - 1u)) {}
    } else if (type == ARB_WAIT_EQ) {
        wait = cur == value;
    } else {
        wiiu_mutex_unlock(g_arb_lock);
        return R_INVALID_ENUM;
    }
    if (!wait) {
        wiiu_mutex_unlock(g_arb_lock);
        return R_INVALID_STATE;
    }
    if (timeout == 0) {
        wiiu_mutex_unlock(g_arb_lock);
        return R_TIMEOUT;
    }
    KThread *t = get_cur_thread();
    t->wait_kind = WAIT_ARBITER;
    t->wait_addr = addr;
    uint32_t r = block_current_on(g_arb_lock, g_arb_nothread_cond,
                                  &g_arb_waitlist_ht[waitlist_bucket(addr)], timeout);
    wiiu_mutex_unlock(g_arb_lock);
    return r;
}

static int arbiter_wake(uint64_t addr, int32_t count) {
    KThread **bucket = &g_arb_waitlist_ht[waitlist_bucket(addr)];
    int woken = 0;
    while (count <= 0 || woken < count) {
        KThread *best = NULL;
        for (KThread *t = *bucket; t; t = t->wnext) {
            if (t->wait_kind == WAIT_ARBITER && t->wait_addr == addr &&
                (!best || t->prio < best->prio)) {
                best = t;
            }
        }
        if (!best) break;
        best->wait_kind = WAIT_NONE;
        best->wait_result = R_OK;
        waitlist_remove_cur(best);
        wake_thread(best);
        woken++;
    }
    return woken;
}

static bool arbiter_update(uint64_t addr, int32_t expected, int32_t desired) {
    uint32_t e = (uint32_t)expected;
    return g_atomic_cas32(addr, &e, (uint32_t)desired);
}

static uint32_t svc_signal_to_address(uint64_t addr, uint32_t type, int32_t value, int32_t count) {
    wiiu_mutex_lock(g_arb_lock);
    uint32_t r = R_OK;
    if (type == ARB_SIGNAL) {
        arbiter_wake(addr, count);
    } else if (type == ARB_SIGNAL_INC_EQ) {
        if (!arbiter_update(addr, value, value + 1)) r = R_INVALID_STATE;
        else arbiter_wake(addr, count);
    } else if (type == ARB_SIGNAL_MOD_EQ) {
        int waiting = 0;
        for (KThread *t = g_arb_waitlist_ht[waitlist_bucket(addr)]; t; t = t->wnext) {
            if (t->wait_kind == WAIT_ARBITER && t->wait_addr == addr) waiting++;
        }
        int32_t nv;
        if (count <= 0) nv = waiting > 0 ? value - 2 : value + 1;
        else nv = waiting == 0 ? value + 1 : (waiting <= count ? value - 1 : value);
        if (!arbiter_update(addr, value, nv)) r = R_INVALID_STATE;
        else arbiter_wake(addr, count);
    } else {
        r = R_INVALID_ENUM;
    }
    wiiu_mutex_unlock(g_arb_lock);
    return r;
}

static uint32_t svc_wait_synchronization(uint64_t handles_ptr, int32_t count, int64_t timeout, int32_t *out_index) {
    wiiu_mutex_lock(g_klock);
    uint64_t start_ns = (timeout > 0) ? wiiu_time_ns() : 0ull;
    uint64_t deadline_ns = (timeout > 0) ? (start_ns + (uint64_t)timeout) : 0ull;
    KThread *t = get_cur_thread();
    KThreadEx *tex = kthread_ex(t);
    uint32_t r;
    for (;;) {
        int32_t cached = 0;
        bool overflow = (count > KTHREAD_SYNC_CACHE_MAX);
        for (int i = 0; i < count; i++) {
            uint32_t h = g_ld32(handles_ptr + (uint64_t)i * 4ull);
            KObject *o = handle_get(h);
            if (!o) { r = R_INVALID_HANDLE; goto out; }
            if (o->signaled) { *out_index = i; r = R_OK; goto out; }
            if (cached < KTHREAD_SYNC_CACHE_MAX) {
                tex->sync_objs[cached++] = o;
            }
        }
        if (timeout == 0) { r = R_TIMEOUT; goto out; }
        if (t->cancel) { t->cancel = false; r = R_CANCELLED; goto out; }
        if (g_rt_unwind) { r = R_CANCELLED; goto out; }

        t->in_sync_wait     = true;
        t->wait_since       = start_ns;
        t->sync_handles     = handles_ptr;
        t->sync_count       = count;
        tex->sync_obj_count = cached;
        tex->sync_overflow  = overflow;
        t->snext = g_syncwaiters;
        g_syncwaiters = t;

        bool ok = kwait_until(timeout < 0 ? -1 : timeout, deadline_ns);

        for (KThread **p = &g_syncwaiters; *p; p = &(*p)->snext) {
            if (*p == t) { *p = t->snext; break; }
        }
        t->in_sync_wait     = false;
        tex->sync_obj_count = 0;
        tex->sync_overflow  = false;
        if (!ok) { r = R_TIMEOUT; goto out; }
    }
out:
    wiiu_mutex_unlock(g_klock);
    return r;
}

// ============================================================================
// PRNG for svcGetInfo(11) RandomEntropy (portable across devkitPPC & host)
// ============================================================================
static uint64_t kernel_random_u64(void) {
    static uint64_t s = 0;
    if (!s) s = wiiu_time_ns() ^ 0x9E3779B97F4A7C15ull;
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return s;
}

// Fast cacheable-MEM2 zeroing via PowerPC Espresso 32-byte `dcbz` (avoids read-for-ownership
// on 772 MiB svcSetHeapSize, saving ~0.7-1.0s on real Wii U hardware).
static void espresso_memset_zero(void *dst, size_t len) {
#ifdef __WIIU__
    uint8_t *p = (uint8_t *)dst;
    uintptr_t mis = (uintptr_t)p & 31u;
    if (mis != 0u) {
        size_t head = 32u - mis;
        if (head > len) head = len;
        memset(p, 0, head);
        p   += head;
        len -= head;
    }
    const size_t o32 = 32u, o64 = 64u, o96 = 96u;
    while (len >= 128u) {
        __asm__ volatile(
            "dcbz 0, %0\n\t"
            "dcbz %0, %1\n\t"
            "dcbz %0, %2\n\t"
            "dcbz %0, %3"
            :: "b"(p), "r"(o32), "r"(o64), "r"(o96) : "memory"
        );
        p   += 128u;
        len -= 128u;
    }
    while (len >= 32u) {
        __asm__ volatile("dcbz 0, %0" :: "r"(p) : "memory");
        p   += 32u;
        len -= 32u;
    }
    if (len != 0u) {
        memset(p, 0, len);
    }
#else
    memset(dst, 0, len);
#endif
}

// ============================================================================
// Horizon SVC dispatcher (all 28+ SVCs)
// ============================================================================
static void svc_impl(Cpu *c, uint32_t imm, uint64_t pc) {
    uint64_t *x = c->x;
    switch (imm) {
    case 0x01: {  // SetHeapSize
        uint64_t size = x[1];
        LOG("[kernel] SetHeapSize 0x%llx (%llu MiB / max %llu MiB)\n",
            (unsigned long long)size, (unsigned long long)(size >> 20),
            (unsigned long long)(g_heap_max >> 20));
        if (size > g_heap_max) {
            x[0] = R_OUT_OF_RESOURCE;
            break;
        }
        if (size > g_heap_size) {
            espresso_memset_zero(g_ptr(HEAP_BASE + g_heap_size), (size_t)(size - g_heap_size));
        }
        g_heap_size = size;
        region_remove(HEAP_BASE);
        if (size) region_add(HEAP_BASE, size, 5, 3);
        x[0] = R_OK;
        x[1] = HEAP_BASE;
        break;
    }
    case 0x02:  // SetMemoryPermission
    case 0x03:  // SetMemoryAttribute
        x[0] = R_OK;
        break;
    case 0x04:  // MapMemory(dst, src, size)
        if (x[0] < GUEST_LO || x[0] + x[2] > GUEST_HI || x[1] < GUEST_LO || x[1] + x[2] > GUEST_HI) {
            FATAL("svcMapMemory OOB dst=0x%llx src=0x%llx sz=0x%llx",
                  (unsigned long long)x[0], (unsigned long long)x[1], (unsigned long long)x[2]);
        }
        memcpy(g_ptr(x[0]), g_cptr(x[1]), (size_t)x[2]);
        region_add(x[0], x[2], 0xB, 3);
        x[0] = R_OK;
        break;
    case 0x05:  // UnmapMemory(dst, src, size)
        if (x[0] < GUEST_LO || x[0] + x[2] > GUEST_HI || x[1] < GUEST_LO || x[1] + x[2] > GUEST_HI) {
            FATAL("svcUnmapMemory OOB dst=0x%llx src=0x%llx sz=0x%llx",
                  (unsigned long long)x[0], (unsigned long long)x[1], (unsigned long long)x[2]);
        }
        memcpy(g_ptr(x[1]), g_cptr(x[0]), (size_t)x[2]);
        region_remove(x[0]);
        x[0] = R_OK;
        break;
    case 0x06:  // QueryMemory(out_info, _, addr)
        query_memory(x[2], x[0]);
        x[0] = R_OK;
        x[1] = 0;
        break;
    case 0x07:  // ExitProcess
        LOG("[kernel] ExitProcess\n");
        g_rt_unwind = 1;
        rt_unwind_point();
        break;
    case 0x08: {  // CreateThread(_, entry, arg, stack_top, prio, core)
        KThread *t = thread_new(x[1], x[2], x[3], (int)x[4], (int)(int32_t)x[5], false);
        t->handle = kernel_new_handle(&t->obj);
        LOG("[kernel] CreateThread entry=0x%llx arg=0x%llx stack=0x%llx prio=%d core=%d -> h=0x%x\n",
            (unsigned long long)x[1], (unsigned long long)x[2], (unsigned long long)x[3],
            (int)x[4], (int)(int32_t)x[5], t->handle);
        x[0] = R_OK;
        x[1] = t->handle;
        break;
    }
    case 0x09: {  // StartThread
        KObject *o = handle_get((uint32_t)x[0]);
        if (!o || o->type != KOBJ_THREAD) { x[0] = R_INVALID_HANDLE; break; }
        thread_start((KThread *)o);
        x[0] = R_OK;
        break;
    }
    case 0x0A: {  // ExitThread
        KThread *cur = get_cur_thread();
        if (cur) longjmp(cur->unwind, 1);
        break;
    }
    case 0x0B: {  // SleepThread
        int64_t ns = (int64_t)x[0];
        KThread *cur = get_cur_thread();
        if (ns <= 0) {
            if (cur && cur->sched_core >= 0) {
                sched_release(cur);
                cur->sched_resched = true;
            } else {
                wiiu_thread_yield();
            }
            break;
        }
        if (cur && cur->sched_core >= 0) {
            sched_release(cur);
            cur->sched_resched = true;
        }
        if (cur) cur->sleeping = true;
        uint64_t end = wiiu_time_ns() + (uint64_t)ns;
        while (!g_rt_unwind) {
            uint64_t now = wiiu_time_ns();
            if (now >= end) break;
            uint64_t d = end - now;
            if (d > 50000000ull) d = 50000000ull;
            wiiu_sleep_ns(d);
        }
        if (cur) cur->sleeping = false;
        break;
    }
    case 0x0C: {  // GetThreadPriority(_, handle)
        KObject *o = handle_get((uint32_t)x[1]);
        x[0] = (o && o->type == KOBJ_THREAD) ? R_OK : R_INVALID_HANDLE;
        x[1] = (o && o->type == KOBJ_THREAD) ? (uint64_t)((KThread *)o)->prio : 0;
        break;
    }
    case 0x0D: {  // SetThreadPriority
        KObject *o = handle_get((uint32_t)x[0]);
        if (o && o->type == KOBJ_THREAD) {
            KThread *t = (KThread *)o;
            t->prio = (int)x[1];
            t->boost_prio = t->prio;
            if (t->host) {
                wiiu_thread_set_priority(t->host, thread_base_wiiu_prio(t));
                if (!t->is_main) {
                    wiiu_thread_set_affinity_mask(t->host, kernel_worker_affinity_for_thread(t));
                }
            }
            x[0] = R_OK;
        } else {
            x[0] = R_INVALID_HANDLE;
        }
        break;
    }
    case 0x0E: {  // GetThreadCoreMask(_, _, handle)
        KObject *o = handle_get((uint32_t)x[2]);
        if (o && o->type == KOBJ_THREAD) {
            KThread *t = (KThread *)o;
            x[0] = R_OK;
            x[1] = (uint64_t)t->core;
            x[2] = t->affinity;
        } else {
            x[0] = R_INVALID_HANDLE;
            x[1] = 0;
            x[2] = 0;
        }
        break;
    }
    case 0x0F: {  // SetThreadCoreMask(handle, ideal, mask)
        KObject *o = handle_get((uint32_t)x[0]);
        if (!o || o->type != KOBJ_THREAD) { x[0] = R_INVALID_HANDLE; break; }
        KThread *t = (KThread *)o;
        int ideal = (int)(int32_t)x[1];
        uint64_t mask = x[2] & 0x7ull;
        if (ideal == -2) { ideal = g_default_core; mask = 1ull << ideal; }
        else if (ideal == -3) { ideal = t->core; }
        if (!mask) mask = t->affinity;
        if (ideal == -1 || !((mask >> ideal) & 1ull)) {
            ideal = mask ? __builtin_ctzll(mask) : t->core;
        }
        KThread *cur = get_cur_thread();
        if (t == cur && t->sched_core >= 0 && t->sched_core != ideal) {
            sched_release(t);
            t->sched_resched = true;
        }
        t->core = ideal;
        t->affinity = mask;
        if (t->host && !t->is_main) {
            // Selective 3-core worker affinity: frame-critical (<=48) on 0x7, bg (>=49) on 0x6 in 3D mode.
            wiiu_thread_set_affinity_mask(t->host, kernel_worker_affinity_for_thread(t));
        }
        x[0] = R_OK;
        break;
    }
    case 0x10: {  // GetCurrentProcessorNumber
        x[0] = (uint64_t)kernel_current_switch_core();
        break;
    }
    case 0x11:  // SignalEvent
    case 0x12:  // ClearEvent
    case 0x17: {  // ResetSignal
        wiiu_mutex_lock(g_klock);
        KObject *o = handle_get((uint32_t)x[0]);
        if (!o || o->type != KOBJ_EVENT) {
            x[0] = R_INVALID_HANDLE;
        } else if (imm == 0x11) {
            kernel_signal(o);
            x[0] = R_OK;
        } else if (imm == 0x17 && !o->signaled) {
            x[0] = R_INVALID_STATE;
        } else {
            o->signaled = false;
            x[0] = R_OK;
        }
        wiiu_mutex_unlock(g_klock);
        break;
    }
    case 0x13: {  // MapSharedMemory(handle, addr, size, perm)
        KObject *o = handle_get((uint32_t)x[0]);
        if (!o || o->type != KOBJ_SHMEM) { x[0] = R_INVALID_HANDLE; break; }
        if (x[1] < GUEST_LO || x[1] + x[2] > GUEST_HI) {
            FATAL("svcMapSharedMemory OOB addr=0x%llx sz=0x%llx",
                  (unsigned long long)x[1], (unsigned long long)x[2]);
        }
        KSharedMem *s = (KSharedMem *)o;
        g_zero(x[1], (size_t)x[2]);
        s->guest_addr = x[1];
        region_add(x[1], x[2], 6, 3);
        if (s->on_map) s->on_map(s);
        x[0] = R_OK;
        break;
    }
    case 0x14:  // UnmapSharedMemory
        region_remove(x[1]);
        x[0] = R_OK;
        break;
    case 0x15: {  // CreateTransferMemory(_, addr, size, perm)
        KTransferMem *tm = (KTransferMem *)wiiu_mem2_alloc(sizeof(KTransferMem), 16);
        if (!tm) { x[0] = R_OUT_OF_RESOURCE; break; }
        memset(tm, 0, sizeof(*tm));
        tm->obj.type = KOBJ_TMEM;
        tm->addr     = x[1];
        tm->size     = x[2];
        x[0] = R_OK;
        x[1] = kernel_new_handle(&tm->obj);
        break;
    }
    case 0x16:  // CloseHandle
        wiiu_mutex_lock(g_klock);
        handle_close((uint32_t)x[0]);
        wiiu_mutex_unlock(g_klock);
        x[0] = R_OK;
        break;
    case 0x18: {  // WaitSynchronization(_, handles, count, timeout)
        int32_t idx = -1;
        x[0] = svc_wait_synchronization(x[1], (int32_t)x[2], (int64_t)x[3], &idx);
        x[1] = (uint32_t)idx;
        break;
    }
    case 0x19: {  // CancelSynchronization
        wiiu_mutex_lock(g_klock);
        KObject *o = handle_get((uint32_t)x[0]);
        if (o && o->type == KOBJ_THREAD) {
            KThread *wt = (KThread *)o;
            wt->cancel = true;
            if (wt->in_sync_wait) wake_thread(wt);
            x[0] = R_OK;
        } else {
            x[0] = R_INVALID_HANDLE;
        }
        wiiu_mutex_unlock(g_klock);
        break;
    }
    case 0x1A: x[0] = svc_arbitrate_lock((uint32_t)x[0], x[1], (uint32_t)x[2]); break;
    case 0x1B: x[0] = svc_arbitrate_unlock(x[0]); break;
    case 0x1C: x[0] = svc_wait_process_wide_key(x[0], x[1], (uint32_t)x[2], (int64_t)x[3]); break;
    case 0x1D: svc_signal_process_wide_key(x[0], (int32_t)x[1]); x[0] = R_OK; break;
    case 0x1E: x[0] = rt_ticks(); break;
    case 0x1F: {  // ConnectToNamedPort(_, name_ga)
        const char *name = (const char *)g_cptr(x[1]);
        uint32_t h = ipc_connect_named_port(name);
        x[0] = h ? R_OK : R_NOT_FOUND;
        x[1] = h;
        break;
    }
    case 0x21:  // SendSyncRequest
        kernel_block_begin();
        x[0] = (uint32_t)ipc_handle_request(c, (uint32_t)x[0]);
        break;
    case 0x22: {  // SendSyncRequestWithUserBuffer(buf, size, handle)
        kernel_block_begin();
        uint64_t saved = c->tpidrro;
        c->tpidrro = x[0];
        x[0] = (uint32_t)ipc_handle_request(c, (uint32_t)x[2]);
        c->tpidrro = saved;
        break;
    }
    case 0x24:  // GetProcessId
        x[0] = R_OK;
        x[1] = 0x81;
        break;
    case 0x25: {  // GetThreadId(_, handle)
        KObject *o = handle_get((uint32_t)x[1]);
        x[0] = (o && o->type == KOBJ_THREAD) ? R_OK : R_INVALID_HANDLE;
        x[1] = (o && o->type == KOBJ_THREAD) ? ((KThread *)o)->id : 0;
        break;
    }
    case 0x26:  // Break
        if (x[0] & 0x80000000u) {
            LOG("[kernel] Break notification 0x%llx\n", (unsigned long long)x[0]);
            x[0] = R_OK;
            break;
        }
        {
            KThread *cur_t = get_cur_thread();
            uint64_t ttype = cur_t ? g_ld64(cur_t->tlr + 0x1F8ull) : 0;
            uint32_t t_tag = (ttype >= GUEST_LO && ttype < GUEST_HI) ? g_ld32(ttype + 0x1B0ull) : 0;
            uint32_t fs_mtx = g_ld32(0x061ECE18ull);
            uint32_t info_v = (x[1] >= GUEST_LO && x[1] < GUEST_HI) ? g_ld32(x[1]) : 0;
            LOG("[break-diag] cur_handle=0x%x tlr=0x%llx ttype=0x%llx ttype_tag=0x%x fs_mtx[0x61ece18]=0x%x info_u32=0x%x\n",
                cur_t ? cur_t->handle : 0, (unsigned long long)(cur_t ? cur_t->tlr : 0),
                (unsigned long long)ttype, t_tag, fs_mtx, info_v);
        }
        FATAL("svcBreak(reason=0x%llx, info=0x%llx, size=0x%llx) at 0x%llx",
              (unsigned long long)x[0], (unsigned long long)x[1],
              (unsigned long long)x[2], (unsigned long long)pc);
    case 0x27: {  // OutputDebugString
        const char *str = (const char *)g_cptr(x[0]);
        int slen = (int)(x[1] > 256 ? 256 : x[1]);
        LOG("[guest] %.*s\n", slen, str);
        x[0] = R_OK;
        break;
    }
    case 0x29: {  // GetInfo(_, id0, handle, id1)
        uint32_t id0 = (uint32_t)x[1];
        uint64_t v = 0;
        uint32_t r = R_OK;
        uint64_t mods = 0;
        for (int i = 0; i < g_nmodules; i++) mods += g_modules[i].size;
        const uint64_t used_slack = 0x01000000ull;  // 16 MiB slack
        switch (id0) {
        case 0:  v = 0x7ull; break;                 // CoreMask (3 cores)
        case 1:  v = 0xFFFFFFFFFFFFFFFFull; break;  // PriorityMask
        case 2:  v = ALIAS_BASE; break;
        case 3:  v = ALIAS_SIZE; break;
        case 4:  v = HEAP_BASE; break;
        case 5:  v = g_heap_max; break;
        case 6:  // TotalMemoryAvailable: exact compact Wii U budget (~577 MiB) matching patched budget table!
        case 21: v = g_heap_max + mods + used_slack; break;
        case 7:  // TotalMemoryUsage: Total - Used == g_heap_max - g_heap_size
        case 22: v = g_heap_size + mods + used_slack; break;
        case 8:  v = 0; break;
        case 9:  v = 0; break;
        case 11: v = kernel_random_u64(); break;
        case 12: v = HEAP_BASE + g_heap_max; break;  // Dedicated 2 MiB 100%-free ASLR/Shmem window (eliminates 20% random MapSharedMemory failure!)
        case 13: v = (GUEST_LO + (uint64_t)g_guest_arena_size) - (HEAP_BASE + g_heap_max); break;
        case 14: v = STACK_BASE; break;
        case 15: v = STACK_SIZE; break;
        case 16: case 17: v = 0; break;
        case 18: v = ACNH_TITLE_ID; break;
        case 20: v = 0; break;
        default:
            r = R_INVALID_ENUM;
            LOG("[kernel] GetInfo unknown id0=%u id1=%llu\n", id0, (unsigned long long)x[3]);
            break;
        }
        x[0] = r;
        x[1] = v;
        break;
    }
    case 0x2C:  // MapPhysicalMemory(addr, size)
        if (x[0] < GUEST_LO || x[0] + x[1] > GUEST_HI) {
            FATAL("svcMapPhysicalMemory OOB addr=0x%llx sz=0x%llx",
                  (unsigned long long)x[0], (unsigned long long)x[1]);
        }
        g_zero(x[0], (size_t)x[1]);
        region_add(x[0], x[1], 0x7, 3);
        x[0] = R_OK;
        break;
    case 0x2D:  // UnmapPhysicalMemory
        region_remove(x[0]);
        x[0] = R_OK;
        break;
    case 0x34: x[0] = svc_wait_for_address(x[0], (uint32_t)x[1], (int32_t)x[2], (int64_t)x[3]); break;
    case 0x35: x[0] = svc_signal_to_address(x[0], (uint32_t)x[1], (int32_t)x[2], (int32_t)x[3]); break;
    case 0x45: {  // CreateEvent -> x1 writable, x2 readable
        KObject *ev = (KObject *)wiiu_mem2_alloc(sizeof(KObject), 8);
        if (!ev) { x[0] = R_OUT_OF_RESOURCE; break; }
        memset(ev, 0, sizeof(*ev));
        ev->type = KOBJ_EVENT;
        x[0] = R_OK;
        x[1] = kernel_new_handle(ev);
        x[2] = kernel_new_handle(ev);
        break;
    }
    default:
        FATAL("unimplemented svc 0x%x at 0x%llx (x0=0x%llx x1=0x%llx x2=0x%llx)",
              imm, (unsigned long long)pc, (unsigned long long)x[0],
              (unsigned long long)x[1], (unsigned long long)x[2]);
    }
}

void rt_svc(Cpu *c, uint32_t imm, uint64_t pc) {
    rt_unwind_point();
    kernel_sched_point();
    KThread *cur = get_cur_thread();
    if (cur && (imm == 0x0B || imm == 0x18 || imm == 0x1A || imm == 0x1C || imm == 0x34)) {
        cur->block_seq++;
    }
    svc_impl(c, imm, pc);
    kernel_sched_point();
    rt_unwind_point();
}

// ============================================================================
// Kernel init, teardown, object helpers, diagnostics
// ============================================================================
static void kernel_watchdog_stall_cb(void) {
    kernel_dump_threads("[wd-thr]");
}

void kernel_init(void) {
    ensure_klock();
    init_core_sched();
    wiiu_register_stall_cb(kernel_watchdog_stall_cb);
    g_nregions = 0;
    g_heap_size = 0;
    g_tls_next = TLS_BASE;
    g_rt_unwind = 0;

    region_add(TLS_BASE, TLS_SIZE, 0xC, 3);
    for (int i = 0; i < g_nmodules; i++) {
        const Module *m = &g_modules[i];
        region_add(m->base + m->text_off, m->ro_off - m->text_off, 3, 5);
        region_add(m->base + m->ro_off,   m->data_off - m->ro_off, 3, 1);
        region_add(m->base + m->data_off, m->size - m->data_off,   4, 3);
    }
    LOG("[kernel] initialized (%d modules, heap_max=%llu MiB, host_stack=%u/%u KiB)\n",
        g_nmodules, (unsigned long long)(g_heap_max >> 20),
        (unsigned)(HOST_MAIN_THREAD_STACK_SZ >> 10), (unsigned)(HOST_WORKER_THREAD_STACK_SZ >> 10));
}

// ============================================================================
// Lightweight Core-0 500 Hz Guest CPU Profiler (Phase 0 measurement)
// ============================================================================
#define CPROF_HT_CAP 1024u
#define CPROF_HT_MASK (CPROF_HT_CAP - 1u)

typedef struct CProfSlot {
    uint32_t addr;
    uint32_t self_hits;
    uint32_t pc_hits;
    uint32_t incl_hits;
    uint32_t wk_hits;
    uint32_t wait_hits;
} CProfSlot;

static CProfSlot  *s_cprof_ht = NULL;
static WiiuThread *s_cprof_thr = NULL;
static volatile uint32_t s_cprof_total = 0;
static volatile uint32_t s_cprof_cpu = 0;
static volatile uint32_t s_cprof_wait = 0;
static volatile uint32_t s_cprof_wkind[5] = {0,0,0,0,0}; // mut, cv, arb, sync, sleep
static volatile uint32_t s_cprof_rpc = 0;
static volatile uint32_t s_cprof_wk_sum = 0;
static volatile int      s_cprof_reset = 0;
static uint32_t          s_rt_prof_prev[32];
static uint64_t          s_rt_prof_prev_frame = 0;

static void cprof_add(uint32_t addr, int kind) {
    if (!s_cprof_ht || !addr) return;
    uint32_t h = ((addr >> 2) * 2654435761u) & CPROF_HT_MASK;
    for (uint32_t i = 0; i < 32u; i++) {
        uint32_t idx = (h + i) & CPROF_HT_MASK;
        uint32_t cur = s_cprof_ht[idx].addr;
        if (cur == addr || cur == 0u) {
            if (cur == 0u) s_cprof_ht[idx].addr = addr;
            if      (kind == 0) s_cprof_ht[idx].self_hits++;
            else if (kind == 1) s_cprof_ht[idx].pc_hits++;
            else if (kind == 2) s_cprof_ht[idx].incl_hits++;
            else if (kind == 3) s_cprof_ht[idx].wk_hits++;
            else                s_cprof_ht[idx].wait_hits++;
            return;
        }
    }
}

static void cprof_sampler_main(void *arg) {
    (void)arg;
    while (!g_rt_unwind) {
        wiiu_sleep_ns(2000000ull); // 500 Hz on Core 2 (prio 15)
        if (s_cprof_reset) {
            if (s_cprof_ht) memset(s_cprof_ht, 0, CPROF_HT_CAP * sizeof(CProfSlot));
            s_cprof_total = s_cprof_cpu = s_cprof_wait = s_cprof_rpc = s_cprof_wk_sum = 0;
            for (int k = 0; k < 5; k++) s_cprof_wkind[k] = 0;
            s_cprof_reset = 0;
        }
        if (g_nvn_last_frame_draws < 60u) continue;
        KThread *mt = g_main_thread;
        if (!mt || !mt->started || mt->finished) continue;
        s_cprof_total++;
        if (g_gx2_in_rpc) {
            s_cprof_rpc++;
        } else if (mt->wait_kind != WAIT_NONE || mt->in_sync_wait || mt->sleeping) {
            s_cprof_wait++;
            if      (mt->wait_kind == WAIT_MUTEX)   s_cprof_wkind[0]++;
            else if (mt->wait_kind == WAIT_CONDVAR) s_cprof_wkind[1]++;
            else if (mt->wait_kind == WAIT_ARBITER) s_cprof_wkind[2]++;
            else if (mt->in_sync_wait)              s_cprof_wkind[3]++;
            else                                    s_cprof_wkind[4]++;
            uint32_t wlr = dispatch_enclosing_fn((uint32_t)mt->cpu.x[30]);
            if (wlr) cprof_add(wlr, 4);
            uint64_t fp = mt->cpu.x[29];
            if (fp >= GUEST_LO && fp + 16ull <= GUEST_HI && (fp & 7ull) == 0ull) {
                uint32_t ffn = dispatch_enclosing_fn((uint32_t)g_ld64(fp + 8ull));
                if (ffn && ffn != wlr) cprof_add(ffn, 4);
            }
        } else {
            s_cprof_cpu++;
            uint32_t lr = (uint32_t)mt->cpu.x[30];
            uint32_t pc = (uint32_t)mt->cpu.pc;
            uint32_t lr_fn = dispatch_enclosing_fn(lr);
            uint32_t pc_fn = dispatch_enclosing_fn(pc);
            cprof_add(lr_fn, 0);
            cprof_add(pc_fn, 1);
            cprof_add(lr_fn, 2);
            uint64_t fp = mt->cpu.x[29];
            uint32_t prev_fn = lr_fn;
            for (int d = 0; d < 6 && fp >= GUEST_LO && fp + 16ull <= GUEST_HI && (fp & 7ull) == 0ull; d++) {
                uint64_t nfp = g_ld64(fp);
                uint64_t flr = g_ld64(fp + 8ull);
                uint32_t ffn = dispatch_enclosing_fn((uint32_t)flr);
                if (ffn && ffn != prev_fn) {
                    cprof_add(ffn, 2);
                    prev_fn = ffn;
                }
                if (nfp <= fp || nfp - fp > 0x100000ull) break;
                fp = nfp;
            }
        }
        uint32_t wk_act = 0;
        for (KThread *t = g_threads; t; t = t->anext) {
            if (t == mt || !t->started || t->finished) continue;
            if (t->wait_kind == WAIT_NONE && !t->in_sync_wait && !t->sleeping) {
                wk_act++;
                uint32_t wfn = dispatch_enclosing_fn((uint32_t)t->cpu.x[30]);
                cprof_add(wfn, 3);
            }
        }
        s_cprof_wk_sum += wk_act;
    }
}

static void cprof_dump_top(const char *tag, int kind, int limit, uint32_t denom) {
    if (!s_cprof_ht || denom == 0u) return;
    uint32_t best_addr[64];
    uint32_t best_cnt[64];
    int n = 0;
    if (limit > 64) limit = 64;
    for (uint32_t i = 0; i < CPROF_HT_CAP; i++) {
        uint32_t a = s_cprof_ht[i].addr;
        if (!a) continue;
        uint32_t cnt = (kind == 0) ? s_cprof_ht[i].self_hits
                     : (kind == 1) ? s_cprof_ht[i].pc_hits
                     : (kind == 2) ? s_cprof_ht[i].incl_hits
                     : (kind == 3) ? s_cprof_ht[i].wk_hits
                                   : s_cprof_ht[i].wait_hits;
        if (cnt == 0u) continue;
        int pos = n;
        while (pos > 0 && best_cnt[pos - 1] < cnt) {
            if (pos < limit) {
                best_addr[pos] = best_addr[pos - 1];
                best_cnt[pos]  = best_cnt[pos - 1];
            }
            pos--;
        }
        if (pos < limit) {
            best_addr[pos] = a;
            best_cnt[pos]  = cnt;
            if (n < limit) n++;
        }
    }
    if (n == 0) return;
    char line[512];
    int off = snprintf(line, sizeof(line), "[cpuprof/%s]", tag);
    int chunk = 0;
    for (int i = 0; i < n; i++) {
        const char *hn = hle_name_at((uint64_t)best_addr[i]);
        uint64_t soff = 0;
        const char *sn = hn ? hn : loader_symbol_at((uint64_t)best_addr[i], &soff);
        float pct = (100.0f * (float)best_cnt[i]) / (float)denom;
        if (off >= (int)sizeof(line) - 64) {
            LOG("%s\n", line);
            chunk++;
            off = snprintf(line, sizeof(line), "[cpuprof/%s+%d]", tag, chunk);
        }
        if (sn && (!hn ? (soff == 0) : true)) {
            off += snprintf(line + off, sizeof(line) - (size_t)off, " %s:%.1f%%", sn, pct);
        } else {
            off += snprintf(line + off, sizeof(line) - (size_t)off, " 0x%08x:%.1f%%", best_addr[i], pct);
        }
    }
    LOG("%s\n", line);
}

#ifndef ACNH_CPUPROF
#define ACNH_CPUPROF 0
#endif

static bool cprof_enabled(void) {
#if ACNH_CPUPROF
    return true;
#else
    // Called by the GX2 owner only. Latch once: normal runs never allocate a
    // profiler table/thread or poll the SD card again after this first check.
    static int enabled = -1;
    if (enabled < 0) {
        enabled = 0;
        int fd = open("/vol/external01/acnh_prof.txt", O_RDONLY);
        if (fd >= 0) {
            unsigned char marker = 0;
            if (read(fd, &marker, 1u) == 1 && marker != 0 && marker != '0')
                enabled = 1;
            close(fd);
        }
        if (enabled) LOG("[cpuprof] enabled by acnh_prof.txt (restart to disable)\n");
    }
    return enabled != 0;
#endif
}

void kernel_prof_on_frame(uint64_t frame_count) {
    if (!cprof_enabled()) return;
    if (!s_cprof_ht) {
        s_cprof_ht = (CProfSlot *)calloc(CPROF_HT_CAP, sizeof(CProfSlot));
        if (s_cprof_ht && !s_cprof_thr) {
            s_cprof_thr = wiiu_thread_create("AcnhProfSampler", cprof_sampler_main, NULL, 32768u, 15, WIIU_CORE_IO);
        }
    }
    (void)s_rt_prof_prev;
    s_rt_prof_prev_frame = frame_count;

    uint32_t tot = s_cprof_total;
    if (tot >= 40u) {
        uint32_t cpu = s_cprof_cpu, wt = s_cprof_wait, rpc = s_cprof_rpc, wk = s_cprof_wk_sum;
        LOG("[cpuprof] f=%llu samp=%u (cpu=%u[%.0f%%] wait=%u[%.0f%%:m=%u,cv=%u,arb=%u,sy=%u,sl=%u] rpc=%u[%.0f%%] wk_avg=%.2f)\n",
            (unsigned long long)frame_count, tot,
            cpu, 100.0f * (float)cpu / (float)tot,
            wt,  100.0f * (float)wt  / (float)tot,
            s_cprof_wkind[0], s_cprof_wkind[1], s_cprof_wkind[2], s_cprof_wkind[3], s_cprof_wkind[4],
            rpc, 100.0f * (float)rpc / (float)tot,
            (float)wk / (float)tot);
        cprof_dump_top("self", 0, 64, cpu ? cpu : 1u);
        cprof_dump_top("pc",   1, 32, cpu ? cpu : 1u);
        cprof_dump_top("incl", 2, 24, cpu ? cpu : 1u);
        if (wt > 10u) cprof_dump_top("wait", 4, 10, wt);
        if (wk > 10u) cprof_dump_top("wk", 3, 8, wk);
        s_cprof_reset = 1;
    }
}

void kernel_stop_threads(void) {
    if (!g_klock) return;
    g_rt_unwind = 1;
    for (int tries = 0; tries < 250; tries++) {
        int live = 0;
        wiiu_mutex_lock(g_klock);
        for (KThread *t = g_threads; t; t = t->anext) {
            if (t->started && !t->finished) {
                live++;
                wake_thread(t);
                if (t->sched_cond) wiiu_cond_signal(t->sched_cond);
            }
        }
        wiiu_cond_broadcast(g_nothread_cond);
        wiiu_mutex_unlock(g_klock);
        if (g_arb_lock) {
            wiiu_mutex_lock(g_arb_lock);
            for (uint32_t b = 0; b < WAITLIST_BUCKETS; b++) {
                for (KThread *t = g_arb_waitlist_ht[b]; t; t = t->wnext) {
                    wake_thread(t);
                }
            }
            if (g_arb_nothread_cond) wiiu_cond_broadcast(g_arb_nothread_cond);
            wiiu_mutex_unlock(g_arb_lock);
        }
        if (live == 0) break;
        wiiu_sleep_ns(4000000ull);
    }
    if (s_cprof_thr) {
        wiiu_thread_join(s_cprof_thr);
        s_cprof_thr = NULL;
    }
    for (KThread *t = g_threads; t; t = t->anext) {
        if (t->started && t->host) {
            wiiu_thread_join(t->host);
            t->host = NULL;
        }
    }
}

KEvent *kernel_create_event_pair(uint32_t *writable, uint32_t *readable) {
    KObject *ev = (KObject *)wiiu_mem2_alloc(sizeof(KObject), 8);
    if (!ev) FATAL("kernel_create_event_pair: OOM");
    memset(ev, 0, sizeof(*ev));
    ev->type = KOBJ_EVENT;
    *writable = kernel_new_handle(ev);
    *readable = kernel_new_handle(ev);
    return ev;
}

KSharedMem *kernel_create_shared_memory(uint64_t size, void (*on_map)(KSharedMem *), uint32_t *handle) {
    KSharedMem *s = (KSharedMem *)wiiu_mem2_alloc(sizeof(KSharedMem), 16);
    if (!s) FATAL("kernel_create_shared_memory: OOM");
    memset(s, 0, sizeof(*s));
    s->obj.type = KOBJ_SHMEM;
    s->size     = size;
    s->on_map   = on_map;
    *handle     = kernel_new_handle(&s->obj);
    return s;
}

void kernel_dump_threads(const char *prefix) {
    if (!g_klock) return;
    bool locked = wiiu_mutex_trylock(g_klock);
    static const char *const kinds[] = { "-", "mutex", "condvar", "arbiter" };
    uint64_t now = wiiu_time_ns();
    for (KThread *t = g_threads; t; t = t->anext) {
        if (!t->started || t->finished) continue;
        bool waiting = (t->wait_kind != WAIT_NONE) || t->in_sync_wait;
        uint32_t mval = (t->wait_kind == WAIT_MUTEX && t->wait_addr >= GUEST_LO && t->wait_addr + 4ull <= GUEST_HI)
                      ? g_ld32(t->wait_addr) : 0u;
        LOG("%s thr %llu h=0x%x prio=%d core=%d sc=%d sw=%d pc=0x%llx lr=0x%llx wait=%s addr=0x%llx%s (m=0x%x %llu ms)\n",
            prefix ? prefix : "[thr]",
            (unsigned long long)t->id, t->handle, t->prio, t->core,
            t->sched_core, t->sched_waiting ? 1 : 0,
            (unsigned long long)t->cpu.pc, (unsigned long long)t->cpu.x[30],
            (unsigned)t->wait_kind < 4 ? kinds[t->wait_kind] : "?",
            (unsigned long long)t->wait_addr,
            t->in_sync_wait ? " [WaitSync]" : "",
            (unsigned)mval,
            (waiting && t->wait_since != 0ull && now >= t->wait_since) ? (unsigned long long)((now - t->wait_since) / 1000000ull) : 0ull);
    }
    if (locked) wiiu_mutex_unlock(g_klock);
}

// ============================================================================
// Native C HLE overrides for hot Horizon SDK TLS & CriticalSection routines
// (eliminates ~11-15% of AcnhMain & worker CPU + ~54K ldx32/stx32 calls/frame;
//  uses c->mem + cached KThread nn_tag_le/nn_ttype_le for zero-bswap, zero-frame leaf fast paths!)
// ============================================================================
#define K_ONE_LE (ACNH_HOST_BE ? 0x01000000u : 1u)

static inline void kthread_ensure_nn_cache(KThread *kt, Cpu *c, uint64_t *out_ttype, uint32_t *out_tag) {
    uint8_t *mem   = c->mem;
    uint64_t ttype = le_ld64(mem + (uint32_t)c->tpidrro + 0x1F8u);
    uint32_t tag   = le_ld32(mem + (uint32_t)ttype + 0x1B0u);
    if (kt && ttype >= GUEST_LO && ttype < GUEST_HI && tag != 0u && tag != 0xFFFFFFFFu) {
        kt->nn_ttype_ga = ttype;
        kt->nn_ttype_le = ACNH_HOST_BE ? __builtin_bswap32((uint32_t)ttype) : (uint32_t)ttype;
        kt->nn_tag_le   = ACNH_HOST_BE ? __builtin_bswap32(tag) : tag;
    }
    *out_ttype = ttype;
    *out_tag   = tag;
}

ACNH_HOT void hle_nn_os_get_tls_value(Cpu *c) {
    uint8_t *mem   = c->mem;
    KThread *kt    = (KThread *)c->thread;
    uint32_t ttype = (kt && kt->nn_ttype_ga) ? (uint32_t)kt->nn_ttype_ga
                                             : (uint32_t)le_ld64(mem + (uint32_t)c->tpidrro + 0x1F8u);
    c->x[0] = le_ld64(mem + ttype + 0x80u + ((uint32_t)c->x[0] << 3));
}

ACNH_HOT void hle_nn_os_set_tls_value(Cpu *c) {
    uint8_t *mem   = c->mem;
    KThread *kt    = (KThread *)c->thread;
    uint32_t ttype = (kt && kt->nn_ttype_ga) ? (uint32_t)kt->nn_ttype_ga
                                             : (uint32_t)le_ld64(mem + (uint32_t)c->tpidrro + 0x1F8u);
    le_st64(mem + ttype + 0x80u + ((uint32_t)c->x[0] << 3), c->x[1]);
}

__attribute__((noinline))
static void cs_enter_slow(uint8_t *mem, uint32_t cs_ga32, uint32_t tag, uint32_t v) {
    uint64_t cs_ga = (uint64_t)cs_ga32;
    uint8_t *rawp  = mem + cs_ga32;
    for (;;) {
        while (v != 0u && !(v & WAITERS_BIT)) {
            if (g_atomic_cas32_acqrel_ptr(rawp, cs_ga, &v, v | WAITERS_BIT)) {
                v |= WAITERS_BIT;
                break;
            }
        }
        if (v == 0u) {
            if (g_atomic_cas32_acq_ptr(rawp, cs_ga, &v, tag)) return;
            continue;
        }
        (void)svc_arbitrate_lock(v & ~WAITERS_BIT, cs_ga, tag);
        v = g_atomic_ld32_ptr(rawp, cs_ga);
        if ((v & ~WAITERS_BIT) == tag) return;
    }
}

__attribute__((noinline))
static void cs_leave_slow(uint32_t cs_ga32, uint32_t v) {
    if (v & WAITERS_BIT) {
        (void)svc_arbitrate_unlock((uint64_t)cs_ga32);
    }
}

__attribute__((noinline))
static void sead_cs_unlock_wake(uint32_t cs_ga32, uint32_t got_le) {
    uint32_t v = ACNH_HOST_BE ? __builtin_bswap32(got_le) : got_le;
    if (v & WAITERS_BIT) {
        (void)svc_arbitrate_unlock((uint64_t)cs_ga32);
    }
}

static inline void cs_enter_mem(uint8_t *mem, uint32_t cs_ga32, uint32_t tag) {
    uint8_t *rawp = mem + cs_ga32;
    uint32_t v = 0u;
    if (__builtin_expect(g_atomic_cas32_acq_ptr(rawp, (uint64_t)cs_ga32, &v, tag), 1)) {
        return;
    }
    cs_enter_slow(mem, cs_ga32, tag, v);
}

static inline uint64_t cs_try_enter_mem(uint8_t *mem, uint32_t cs_ga32, uint32_t tag) {
    uint8_t *rawp = mem + cs_ga32;
    uint32_t v = 0u;
    return g_atomic_cas32_acq_ptr(rawp, (uint64_t)cs_ga32, &v, tag) ? 1ull : 0ull;
}

static inline void cs_leave_mem(uint8_t *mem, uint32_t cs_ga32, uint32_t tag) {
    uint8_t *rawp = mem + cs_ga32;
    uint32_t v = tag;
    if (__builtin_expect(g_atomic_cas32_rel_ptr(rawp, (uint64_t)cs_ga32, &v, 0u), 1)) {
        return;
    }
    cs_leave_slow(cs_ga32, v);
}

__attribute__((noinline))
static void cs_enter_slow_c(Cpu *c, uint32_t cs_ga32) {
    uint64_t ttype;
    uint32_t tag;
    kthread_ensure_nn_cache((KThread *)c->thread, c, &ttype, &tag);
    cs_enter_mem(c->mem, cs_ga32, tag);
}

__attribute__((noinline))
static void cs_leave_slow_c(Cpu *c, uint32_t cs_ga32) {
    uint64_t ttype;
    uint32_t tag;
    kthread_ensure_nn_cache((KThread *)c->thread, c, &ttype, &tag);
    cs_leave_mem(c->mem, cs_ga32, tag);
}

ACNH_HOT void hle_nn_os_cs_enter(Cpu *c) {
    uint32_t cs_ga = (uint32_t)c->x[0];
#ifdef __WIIU__
    KThread *kt     = (KThread *)c->thread;
    uint32_t tag_le = kt ? kt->nn_tag_le : 0u;
    uint8_t *rawp   = c->mem + cs_ga;
    if (__builtin_expect(tag_le != 0u && (((uintptr_t)rawp & 3u) == 0u), 1)) {
        if (__builtin_expect(k_ppc_cas32_raw_zero_to_acq((volatile uint32_t *)rawp, tag_le) == 0u, 1)) {
            return;
        }
    }
#endif
    TAIL_CALL(cs_enter_slow_c(c, cs_ga));
}

void hle_nn_os_cs_try_enter(Cpu *c) {
    uint8_t *mem   = c->mem;
    uint32_t cs_ga = (uint32_t)c->x[0];
    uint8_t *rawp  = mem + cs_ga;
#ifdef __WIIU__
    KThread *kt     = (KThread *)c->thread;
    uint32_t tag_le = kt ? kt->nn_tag_le : 0u;
    if (__builtin_expect(tag_le != 0u && (((uintptr_t)rawp & 3u) == 0u), 1)) {
        c->x[0] = (k_ppc_cas32_raw_zero_to_acq((volatile uint32_t *)rawp, tag_le) == 0u) ? 1ull : 0ull;
        return;
    }
#endif
    uint64_t ttype;
    uint32_t tag;
    kthread_ensure_nn_cache((KThread *)c->thread, c, &ttype, &tag);
    c->x[0] = cs_try_enter_mem(mem, cs_ga, tag);
}

ACNH_HOT void hle_nn_os_cs_leave(Cpu *c) {
    uint32_t cs_ga = (uint32_t)c->x[0];
#ifdef __WIIU__
    KThread *kt     = (KThread *)c->thread;
    uint32_t tag_le = kt ? kt->nn_tag_le : 0u;
    uint8_t *rawp   = c->mem + cs_ga;
    if (__builtin_expect(tag_le != 0u && (((uintptr_t)rawp & 3u) == 0u), 1)) {
        uint32_t got_le = k_ppc_cas32_raw_to_zero_rel((volatile uint32_t *)rawp, tag_le);
        if (__builtin_expect(got_le == tag_le, 1)) {
            return;
        }
        TAIL_CALL(sead_cs_unlock_wake(cs_ga, got_le));
    }
#endif
    TAIL_CALL(cs_leave_slow_c(c, cs_ga));
}

// Native C HLE: nn::os::GetCurrentCoreNumber (0x050cd3f0 / 0x050ced60 / 0x050d4780)
void hle_nn_os_get_current_core_number(Cpu *c) {
    c->x[0] = (uint64_t)kernel_current_switch_core();
}

// Native C HLE: nn::os::LockMutex / TryLockMutex / UnlockMutex
// Exact MutexType layout verified from sdk 0x050cc4c0 / 0x050cc510 / 0x050cc5a0:
//   +0x01 (u8):  isRecursive
//   +0x08 (u32): lockLevel
//   +0x10 (u64): owner (ThreadType* from TPIDRRO_EL0 + 0x1F8)
//   +0x18 (u32): InternalCriticalSectionImplByHorizon futex word
__attribute__((noinline))
static void sead_cs_lock_slow(Cpu *c, uint32_t m_ga32) {
    uint8_t *mem = c->mem;
    uint8_t *mp  = mem + m_ga32;
    uint64_t ttype;
    uint32_t tag;
    kthread_ensure_nn_cache((KThread *)c->thread, c, &ttype, &tag);
    if (__builtin_expect(mp[0x01u] == 0u || le_ld64(mp + 0x10u) != ttype, 1)) {
        uint32_t cs_ga = m_ga32 + 0x18u;
        uint32_t v     = 0u;
        if (__builtin_expect(!g_atomic_cas32_acq_ptr(mp + 0x18u, (uint64_t)cs_ga, &v, tag), 0)) {
            cs_enter_slow(mem, cs_ga, tag, v);
        }
    }
    uint32_t lvl = le_ld32(mp + 0x08u);
    le_st32(mp + 0x08u, lvl + 1u);
    le_st64(mp + 0x10u, ttype);
}

__attribute__((noinline))
static void sead_cs_unlock_slow(Cpu *c, uint32_t m_ga32) {
    uint8_t *mem = c->mem;
    uint8_t *mp  = mem + m_ga32;
    uint64_t ttype;
    uint32_t tag;
    kthread_ensure_nn_cache((KThread *)c->thread, c, &ttype, &tag);
    uint32_t lvl = le_ld32(mp + 0x08u) - 1u;
    le_st32(mp + 0x08u, lvl);
    if (__builtin_expect(lvl == 0u, 1)) {
        le_st64(mp + 0x10u, 0ull);
        uint32_t cs_ga = m_ga32 + 0x18u;
        uint32_t v     = tag;
        if (__builtin_expect(g_atomic_cas32_rel_ptr(mp + 0x18u, (uint64_t)cs_ga, &v, 0u), 1)) {
            return;
        }
        cs_leave_slow(cs_ga, v);
    }
}

static inline void lock_mutex_fast(Cpu *c, uint32_t m_ga32) {
#ifdef __WIIU__
    KThread *kt     = (KThread *)c->thread;
    uint32_t tag_le = kt ? kt->nn_tag_le : 0u;
    uint8_t *mp     = c->mem + m_ga32;
    if (__builtin_expect(tag_le != 0u && (((uintptr_t)mp & 3u) == 0u), 1)) {
        uint32_t ttype_le = kt->nn_ttype_le;
        uint32_t owner_lo = *(const acnh_u32u *)(mp + 0x10u);
        if (__builtin_expect(owner_lo != ttype_le, 1)) {
            uint32_t got_le = k_ppc_cas32_raw_zero_to_acq((volatile uint32_t *)(mp + 0x18u), tag_le);
            if (__builtin_expect(got_le == 0u, 1)) {
                *(acnh_u32u *)(mp + 0x08u) = K_ONE_LE;
                *(acnh_u32u *)(mp + 0x10u) = ttype_le;
                *(acnh_u32u *)(mp + 0x14u) = 0u;
                return;
            }
            TAIL_CALL(sead_cs_lock_slow(c, m_ga32));
        }
        if (__builtin_expect(mp[0x01u] != 0u && *(const acnh_u32u *)(mp + 0x14u) == 0u, 1)) {
            le_st32(mp + 0x08u, le_ld32(mp + 0x08u) + 1u);
            return;
        }
    }
#endif
    TAIL_CALL(sead_cs_lock_slow(c, m_ga32));
}

static inline void unlock_mutex_fast(Cpu *c, uint32_t m_ga32) {
#ifdef __WIIU__
    KThread *kt     = (KThread *)c->thread;
    uint32_t tag_le = kt ? kt->nn_tag_le : 0u;
    uint8_t *mp     = c->mem + m_ga32;
    if (__builtin_expect(tag_le != 0u && (((uintptr_t)mp & 3u) == 0u), 1)) {
        uint32_t lvl_le = *(const acnh_u32u *)(mp + 0x08u);
        if (__builtin_expect(lvl_le == K_ONE_LE, 1)) {
            *(acnh_u32u *)(mp + 0x08u) = 0u;
            *(acnh_u32u *)(mp + 0x10u) = 0u;
            *(acnh_u32u *)(mp + 0x14u) = 0u;
            uint32_t got_le = k_ppc_cas32_raw_to_zero_rel((volatile uint32_t *)(mp + 0x18u), tag_le);
            if (__builtin_expect(got_le == tag_le, 1)) {
                return;
            }
            TAIL_CALL(sead_cs_unlock_wake(m_ga32 + 0x18u, got_le));
        }
    }
#endif
    TAIL_CALL(sead_cs_unlock_slow(c, m_ga32));
}

ACNH_HOT void hle_nn_os_lock_mutex(Cpu *c) {
    lock_mutex_fast(c, (uint32_t)c->x[0]);
}

void hle_nn_os_try_lock_mutex(Cpu *c) {
    uint8_t *mem    = c->mem;
    uint64_t m_ga   = c->x[0];
    uint8_t *mp     = mem + (uint32_t)m_ga;
    uint64_t ttype;
    uint32_t tag;
    kthread_ensure_nn_cache((KThread *)c->thread, c, &ttype, &tag);
    if (mp[0x01u] == 0u || le_ld64(mp + 0x10u) != ttype) {
        if (!cs_try_enter_mem(mem, (uint32_t)m_ga + 0x18u, tag)) {
            c->x[0] = 0ull;
            return;
        }
    }
    uint32_t lvl = le_ld32(mp + 0x08u);
    le_st64(mp + 0x10u, ttype);
    le_st32(mp + 0x08u, lvl + 1u);
    c->x[0] = 1ull;
}

ACNH_HOT void hle_nn_os_unlock_mutex(Cpu *c) {
    unlock_mutex_fast(c, (uint32_t)c->x[0]);
}

// Native C HLE: sead::CriticalSection::lock (0x029a25a0) / tryLock (0x029a25b0) / unlock (0x029a25c0)
// Verified from main disassembly: each simply adds 0x20 to x0 and tail-calls nn::os::{Lock,TryLock,Unlock}Mutex.
ACNH_HOT void hle_sead_cs_lock(Cpu *c) {
    uint64_t m_ga = c->x[0] + 0x20ull;
    c->x[0] = m_ga;
    lock_mutex_fast(c, (uint32_t)m_ga);
}

void hle_sead_cs_try_lock(Cpu *c) {
    c->x[0] += 0x20ull;
    hle_nn_os_try_lock_mutex(c);
}

ACNH_HOT void hle_sead_cs_unlock(Cpu *c) {
    uint64_t m_ga = c->x[0] + 0x20ull;
    c->x[0] = m_ga;
    unlock_mutex_fast(c, (uint32_t)m_ga);
}

// Native C HLE: __cxa_guard_acquire (0x054c5f30) / __cxa_guard_release (0x054c5fe8) / __cxa_guard_abort (0x054c6068)
// Verified from sdk disassembly: byte 0 = initialized (1), byte 1 = init-in-progress (0x100).
// Dedicated native mutex+condvar replaces global libc++ shim mutex+condvar + 4-hop PLT dispatch.
__attribute__((noinline))
static void hle_cxa_guard_acquire_slow(Cpu *c, uint32_t guard_ga32) {
    uint8_t *gp = c->mem + guard_ga32;
    ensure_klock();
    wiiu_mutex_lock(s_cxa_guard_mtx);
    while ((le_ld64(gp) & 0xFF00ull) != 0ull) {
        wiiu_cond_wait(s_cxa_guard_cv, s_cxa_guard_mtx);
    }
    if (le_ld8(gp) != 0u) {
        wiiu_mutex_unlock(s_cxa_guard_mtx);
        c->x[0] = 0ull;
        return;
    }
    le_st64(gp, 0x100ull);
    wiiu_mutex_unlock(s_cxa_guard_mtx);
    c->x[0] = 1ull;
}

void hle_cxa_guard_acquire(Cpu *c) {
    uint32_t guard_ga32 = (uint32_t)c->x[0];
    if (__builtin_expect(le_ld8(c->mem + guard_ga32) != 0u, 1)) {
#ifdef __WIIU__
        __asm__ volatile("lwsync" ::: "memory");
#else
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
        c->x[0] = 0ull;
        return;
    }
    hle_cxa_guard_acquire_slow(c, guard_ga32);
}

void hle_cxa_guard_release(Cpu *c) {
    uint8_t *gp = c->mem + (uint32_t)c->x[0];
    ensure_klock();
    wiiu_mutex_lock(s_cxa_guard_mtx);
#ifdef __WIIU__
    __asm__ volatile("lwsync" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
    le_st64(gp, 1ull);
    wiiu_cond_broadcast(s_cxa_guard_cv);
    wiiu_mutex_unlock(s_cxa_guard_mtx);
}

void hle_cxa_guard_abort(Cpu *c) {
    uint8_t *gp = c->mem + (uint32_t)c->x[0];
    ensure_klock();
    wiiu_mutex_lock(s_cxa_guard_mtx);
    le_st64(gp, 0ull);
    wiiu_cond_broadcast(s_cxa_guard_cv);
    wiiu_mutex_unlock(s_cxa_guard_mtx);
}
