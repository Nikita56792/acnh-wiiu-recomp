// Indirect call dispatcher (multi-part split-RPL compact 32-bit tables + per-thread 2048-entry cache),
// explicit HLE function registry (zero linker-section fragility on PPC32), and guest memory helpers.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __WIIU__
#include <coreinit/debug.h>
#endif

#include "guest_mem.h"
#include "kernel.h"
#include "rpl_hooks.h"
#include "rt.h"

// ============================================================================
// Split-RPL GameLib registry (up to MAX_GAMELIB_PARTS = 16 parts)
// ============================================================================

typedef struct FnTable {
    const uint32_t *addrs;
    const GuestFn  *fns;
    uint32_t        count;
    uint32_t        lo;
    uint32_t        hi;
} FnTable;

static GameLibModule g_parts[MAX_GAMELIB_PARTS];
static uint32_t      g_nparts = 0;

static FnTable g_tables[MAX_GAMELIB_PARTS];
static uint32_t g_ntables = 0;

static FnTable g_overlap_tables[MAX_GAMELIB_PARTS];
static uint32_t g_noverlap_tables = 0;

void gamelib_register_part(const GameLibModule *part) {
    if (!part || !part->fn_addrs || !part->fn_ptrs || part->fn_count == 0) return;
    for (uint32_t i = 0; i < g_nparts; i++) {
        if (g_parts[i].base == part->base && g_parts[i].fn_addrs == part->fn_addrs) {
            return;  // already registered
        }
    }
    if (g_nparts >= MAX_GAMELIB_PARTS) {
        FATAL("gamelib_register_part: exceeded MAX_GAMELIB_PARTS (%d)", MAX_GAMELIB_PARTS);
    }
    g_parts[g_nparts++] = *part;
    LOG("[dispatch] registered gamelib part '%s' (base=0x%08llx, %u fns: 0x%08x..0x%08x)\n",
        part->name ? part->name : "?",
        (unsigned long long)part->base,
        part->fn_count,
        part->fn_addrs[0],
        part->fn_addrs[part->fn_count - 1]);
}

const GameLibModule *gamelib_get_parts(uint32_t *out_count) {
    if (out_count) *out_count = g_nparts;
    return g_parts;
}

static inline GuestFn fntable_bsearch(const FnTable *ft, uint32_t a32) {
    uint32_t lo = 0, hi = ft->count;
    const uint32_t *addrs = ft->addrs;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (addrs[mid] < a32) lo = mid + 1;
        else hi = mid;
    }
    if (lo < ft->count && addrs[lo] == a32) {
        return ft->fns[lo];
    }
    return NULL;
}

void dispatch_init(void) {
    FnTable tmp[MAX_GAMELIB_PARTS];
    uint32_t ntmp = 0;
    uint32_t total_fns = 0;
    for (uint32_t i = 0; i < g_nparts && ntmp < MAX_GAMELIB_PARTS; i++) {
        const GameLibModule *p = &g_parts[i];
        if (!p->fn_count || !p->fn_addrs || !p->fn_ptrs) continue;
        FnTable *ft = &tmp[ntmp++];
        ft->addrs = p->fn_addrs;
        ft->fns   = p->fn_ptrs;
        ft->count = p->fn_count;
        ft->lo    = p->fn_addrs[0];
        ft->hi    = p->fn_addrs[p->fn_count - 1];
        total_fns += p->fn_count;
    }
    // Sort by (lo asc, span asc) so narrow contiguous split-RPL ranges precede wide spanning tables (e.g. acnh_hot)
    for (uint32_t i = 1; i < ntmp; i++) {
        FnTable key = tmp[i];
        uint32_t key_span = key.hi - key.lo;
        uint32_t j = i;
        while (j > 0) {
            uint32_t prev_span = tmp[j - 1].hi - tmp[j - 1].lo;
            if (tmp[j - 1].lo > key.lo || (tmp[j - 1].lo == key.lo && prev_span > key_span)) {
                tmp[j] = tmp[j - 1];
                j--;
            } else {
                break;
            }
        }
        tmp[j] = key;
    }
    // Partition into strictly disjoint sorted g_tables[] (O(log N) binary search) + g_overlap_tables[] (e.g. acnh_hot)
    g_ntables = 0;
    g_noverlap_tables = 0;
    for (uint32_t i = 0; i < ntmp; i++) {
        FnTable cur = tmp[i];
        bool placed_overlap = false;
        while (g_ntables > 0 && cur.lo <= g_tables[g_ntables - 1].hi) {
            uint32_t cur_span  = cur.hi - cur.lo;
            uint32_t prev_span = g_tables[g_ntables - 1].hi - g_tables[g_ntables - 1].lo;
            if (cur_span < prev_span) {
                g_overlap_tables[g_noverlap_tables++] = g_tables[--g_ntables];
            } else {
                g_overlap_tables[g_noverlap_tables++] = cur;
                placed_overlap = true;
                break;
            }
        }
        if (!placed_overlap) {
            g_tables[g_ntables++] = cur;
        }
    }
    LOG("[dispatch] initialized %u sorted disjoint + %u overlap tables (%u recompiled functions)\n",
        g_ntables, g_noverlap_tables, total_fns);
}

GuestFn dispatch_lookup(uint64_t addr) {
    if (__builtin_expect((uint32_t)(addr >> 32) != 0u, 0)) return NULL;
    uint32_t a32 = (uint32_t)addr;
    // Check spanning hot-function tables first (0..2 entries, e.g. acnh_hot)
    for (uint32_t t = 0; t < g_noverlap_tables; t++) {
        const FnTable *ft = &g_overlap_tables[t];
        if (a32 >= ft->lo && a32 <= ft->hi) {
            GuestFn f = fntable_bsearch(ft, a32);
            if (f) return f;
        }
    }
    // O(log N) binary search over strictly disjoint sorted g_tables[]
    uint32_t tlo = 0, thi = g_ntables;
    while (tlo < thi) {
        uint32_t mid = tlo + ((thi - tlo) >> 1);
        if (g_tables[mid].hi < a32) tlo = mid + 1;
        else thi = mid;
    }
    if (tlo < g_ntables) {
        const FnTable *ft = &g_tables[tlo];
        if (a32 >= ft->lo && a32 <= ft->hi) {
            return fntable_bsearch(ft, a32);
        }
    }
    return NULL;
}

// ============================================================================
// Explicit HLE implementation registry & HLE stub table (HLE_BASE + 16*i)
// ============================================================================

#define MAX_HLE_IMPLS    1024
#define MAX_HLE_SLOTS    4096
#define OVERRIDE_HT_SIZE 1024u
#define OVERRIDE_HT_MASK (OVERRIDE_HT_SIZE - 1u)
#define MAX_HOOKS        256

typedef struct HleSlot {
    const char *name;
    HostFn      fn;
    bool        fast_cacheable;
} HleSlot;

// Non-blocking hot HLEs safe to cache directly in per-thread dcache (bypasses dispatch_slow + unwind/sched check)
static bool hle_is_fast_cacheable(const char *name) {
    if (!name) return false;
    if (strncmp(name, "nvn", 3) == 0) {
        // Keep rare blocking/frame-boundary NVN calls going through unwind/sched points
        if (strcmp(name, "nvnSyncWait") == 0 ||
            strcmp(name, "nvnQueueFinish") == 0 ||
            strcmp(name, "nvnQueuePresentTexture") == 0 ||
            strcmp(name, "nvnWindowAcquireTexture") == 0) {
            return false;
        }
        return true;
    }
    // Fast libc / math / zlib / crypto HLEs (all strictly non-blocking)
    if (strcmp(name, "memcpy")  == 0 || strcmp(name, "memmove") == 0 ||
        strcmp(name, "memset")  == 0 || strcmp(name, "memcmp")  == 0 ||
        strcmp(name, "bcmp")    == 0 || strcmp(name, "strlen")  == 0 ||
        strcmp(name, "strnlen") == 0 || strcmp(name, "strcmp")  == 0 ||
        strcmp(name, "strncmp") == 0 || strcmp(name, "memchr")  == 0 ||
        strcmp(name, "strchr")  == 0 || strcmp(name, "strrchr") == 0 ||
        strcmp(name, "strstr")  == 0 || strcmp(name, "strcpy")  == 0 ||
        strcmp(name, "strncpy") == 0 || strcmp(name, "qsort")   == 0 ||
        strcmp(name, "bsearch") == 0 ||
        strcmp(name, "sinf")    == 0 || strcmp(name, "cosf")    == 0 ||
        strcmp(name, "sincosf") == 0 || strcmp(name, "tanf")    == 0 ||
        strcmp(name, "asinf")   == 0 || strcmp(name, "acosf")   == 0 ||
        strcmp(name, "atanf")   == 0 || strcmp(name, "atan2f")  == 0 ||
        strcmp(name, "sqrtf")   == 0 || strcmp(name, "powf")    == 0 ||
        strcmp(name, "expf")    == 0 || strcmp(name, "logf")    == 0 ||
        strcmp(name, "fmodf")   == 0 || strcmp(name, "floorf")  == 0 ||
        strcmp(name, "ceilf")   == 0 || strcmp(name, "fabsf")   == 0 ||
        strcmp(name, "roundf")  == 0 || strcmp(name, "truncf")  == 0 ||
        strcmp(name, "rintf")   == 0 || strcmp(name, "fmaf")    == 0 ||
        strcmp(name, "sin")     == 0 || strcmp(name, "cos")     == 0 ||
        strcmp(name, "tan")     == 0 || strcmp(name, "asin")    == 0 ||
        strcmp(name, "acos")    == 0 || strcmp(name, "atan")    == 0 ||
        strcmp(name, "atan2")   == 0 || strcmp(name, "sqrt")    == 0 ||
        strcmp(name, "pow")     == 0 || strcmp(name, "exp")     == 0 ||
        strcmp(name, "log")     == 0 || strcmp(name, "fmod")    == 0 ||
        strcmp(name, "floor")   == 0 || strcmp(name, "ceil")    == 0 ||
        strcmp(name, "fabs")    == 0 || strcmp(name, "fma")     == 0 ||
        strcmp(name, "crc32")   == 0 || strcmp(name, "adler32") == 0 ||
        strcmp(name, "inflate") == 0 || strcmp(name, "inflateEnd") == 0 ||
        strcmp(name, "inflateInit_")  == 0 || strcmp(name, "inflateInit2_") == 0) {
        return true;
    }
    if (strncmp(name, "nnutilZlib_", 11) == 0 ||
        strncmp(name, "nncrypto", 8) == 0 ||
        strstr(name, "6crypto") != NULL) {
        return true;
    }
    // Non-blocking nn::os getters / TLS / atomics / try-ops, nn::time, nn::hid, nn::pl, fontll, game_hot_hle
    if (strstr(name, "GetSystemTick") != NULL ||
        strstr(name, "ConvertToTimeSpan") != NULL ||
        strstr(name, "GetCurrentThread") != NULL ||
        strstr(name, "GetTlsValue") != NULL ||
        strstr(name, "SetTlsValue") != NULL ||
        strstr(name, "IsLockedByCurrentThread") != NULL ||
        strstr(name, "GetThreadPriority") != NULL ||
        strstr(name, "GetCurrentCoreNumber") != NULL ||
        strstr(name, "TryLock") != NULL ||
        strstr(name, "TryEnter") != NULL ||
        strstr(name, "TryWait") != NULL ||
        strstr(name, "ClearEvent") != NULL ||
        strstr(name, "ClearLightEvent") != NULL ||
        strstr(name, "TrySendMessageQueue") != NULL ||
        strstr(name, "TryReceiveMessageQueue") != NULL ||
        strstr(name, "TryPeekMessageQueue") != NULL ||
        strstr(name, "GetCurrentTime") != NULL ||
        strstr(name, "ToCalendarTime") != NULL ||
        strstr(name, "ToPosixTime") != NULL ||
        strstr(name, "GetNpad") != NULL ||
        strstr(name, "GetTouchScreenStates") != NULL ||
        strstr(name, "GetSixAxisSensorStates") != NULL ||
        strstr(name, "GetSharedFont") != NULL ||
        strstr(name, "ScalableFont") != NULL ||
        strstr(name, "GlyphTreeMap") != NULL ||
        strstr(name, "TextureCache::") != NULL) {
        return true;
    }
    return false;
}

static HleSlot g_hle_impls[MAX_HLE_IMPLS];
static int     g_hle_impl_count = 0;

static HleSlot g_hle_slots[MAX_HLE_SLOTS];
static int     g_hle_slot_count = 0;
static int     g_unimpl_counts[MAX_HLE_SLOTS];

typedef struct OverrideSlot {
    uint64_t    addr;   // 0 = empty slot
    HostFn      fn;
    const char *name;
} OverrideSlot;

static OverrideSlot g_override_ht[OVERRIDE_HT_SIZE];
static uint32_t     g_override_count = 0u;

static inline uint32_t override_hash(uint64_t addr) {
    uint32_t x = (uint32_t)(addr >> 2) ^ (uint32_t)(addr >> 32);
    return (x * 2654435761u) >> 22; // top 10 bits -> 0..1023 (OVERRIDE_HT_SIZE = 1024)
}

static inline HostFn override_ht_find(uint64_t pc) {
    if (__builtin_expect(__atomic_load_n(&g_override_count, __ATOMIC_RELAXED) == 0u || pc == 0ull, 0)) return NULL;
    uint32_t idx = override_hash(pc);
    for (uint32_t probe = 0u; probe < OVERRIDE_HT_SIZE; probe++) {
        uint64_t a = g_override_ht[idx].addr;
        if (a == pc)   return g_override_ht[idx].fn;
        if (a == 0ull) return NULL;
        idx = (idx + 1u) & OVERRIDE_HT_MASK;
    }
    return NULL;
}

uint32_t dispatch_enclosing_fn(uint32_t addr) {
    if (addr >= (uint32_t)HLE_BASE && addr < (uint32_t)(HLE_BASE + HLE_SIZE)) return addr;
    // Lock-free read-only check of g_override_ht[] FIRST: HLE overrides excluded from hot_0
    // are not in g_tables[], so without this exact check they would snap backwards to a
    // preceding unrelated recompiled function in Core 2's 500 Hz [cpuprof] sampler.
    if (override_ht_find((uint64_t)addr) != NULL) return addr;
    uint32_t best = 0u;
    for (uint32_t t = 0; t < g_noverlap_tables; t++) {
        const FnTable *ft = &g_overlap_tables[t];
        if (addr < ft->lo || addr > ft->hi + 0x10000u) continue;
        uint32_t lo = 0, hi = ft->count;
        while (lo < hi) {
            uint32_t mid = lo + ((hi - lo) >> 1);
            if (ft->addrs[mid] <= addr) lo = mid + 1;
            else hi = mid;
        }
        if (lo > 0 && ft->addrs[lo - 1] > best) best = ft->addrs[lo - 1];
    }
    for (uint32_t t = 0; t < g_ntables; t++) {
        const FnTable *ft = &g_tables[t];
        if (addr < ft->lo || addr > ft->hi + 0x10000u) continue;
        uint32_t lo = 0, hi = ft->count;
        while (lo < hi) {
            uint32_t mid = lo + ((hi - lo) >> 1);
            if (ft->addrs[mid] <= addr) lo = mid + 1;
            else hi = mid;
        }
        if (lo > 0 && ft->addrs[lo - 1] > best) best = ft->addrs[lo - 1];
    }
    return best ? best : addr;
}

static struct {
    uint64_t site;
    RtHookFn fn;
} g_hooks[MAX_HOOKS];
static int g_hook_count = 0;

// Registered explicitly by Agent 3's HLE files (no fragile linker sections across PPC32 RPLs)
void hle_register_impl(const char *name, HostFn fn) {
    if (!name || !fn) return;
    for (int i = 0; i < g_hle_impl_count; i++) {
        if (strcmp(g_hle_impls[i].name, name) == 0) {
            g_hle_impls[i].fn = fn;
            return;
        }
    }
    if (g_hle_impl_count >= MAX_HLE_IMPLS) {
        FATAL("hle_register_impl: exceeded MAX_HLE_IMPLS (%d)", MAX_HLE_IMPLS);
    }
    g_hle_impls[g_hle_impl_count].name = name;
    g_hle_impls[g_hle_impl_count].fn   = fn;
    g_hle_impl_count++;
}

HostFn hle_lookup_impl(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < g_hle_impl_count; i++) {
        if (strcmp(g_hle_impls[i].name, name) == 0) {
            return g_hle_impls[i].fn;
        }
    }
    for (int i = 0; i < g_hle_slot_count; i++) {
        if (g_hle_slots[i].fn && strcmp(g_hle_slots[i].name, name) == 0) {
            return g_hle_slots[i].fn;
        }
    }
    return NULL;
}

uint64_t hle_register(const char *name, HostFn fn) {
    if (!name) name = "<anon>";
    for (int i = 0; i < g_hle_slot_count; i++) {
        if (strcmp(g_hle_slots[i].name, name) == 0) {
            if (fn && !g_hle_slots[i].fn) {
                g_hle_slots[i].fn             = fn;
                g_hle_slots[i].fast_cacheable = hle_is_fast_cacheable(name);
            }
            return HLE_BASE + 16ull * (uint64_t)i;
        }
    }
    if (g_hle_slot_count >= MAX_HLE_SLOTS) {
        FATAL("hle_register: exceeded MAX_HLE_SLOTS (%d)", MAX_HLE_SLOTS);
    }
    int idx = g_hle_slot_count++;
    size_t nlen = strlen(name) + 1;
    char *copy = (char *)wiiu_mem2_alloc(nlen, 4);
    if (copy) memcpy(copy, name, nlen);
    g_hle_slots[idx].name           = copy ? copy : name;
    g_hle_slots[idx].fn             = fn;
    g_hle_slots[idx].fast_cacheable = fn ? hle_is_fast_cacheable(name) : false;
    return HLE_BASE + 16ull * (uint64_t)idx;
}

const char *hle_name_at(uint64_t pc) {
    if (pc < HLE_BASE || pc >= HLE_BASE + HLE_SIZE) return NULL;
    int idx = (int)((pc - HLE_BASE) / 16ull);
    return (idx >= 0 && idx < g_hle_slot_count) ? g_hle_slots[idx].name : NULL;
}

static DispatchCacheEntry g_fallback_dcache[DISPATCH_CACHE_SIZE];

static inline void fallback_dcache_invalidate(uint32_t a32) {
    uint32_t h = dcache_hash(a32, DISPATCH_CACHE_MASK);
    if (g_fallback_dcache[h].addr == a32) {
        g_fallback_dcache[h].addr = 0u;
        g_fallback_dcache[h].fn   = NULL;
    }
    if (g_fallback_dcache[h + 1u].addr == a32) {
        g_fallback_dcache[h + 1u].addr = 0u;
        g_fallback_dcache[h + 1u].fn   = NULL;
    }
}

void hle_override(uint64_t guest_addr, HostFn fn, const char *name) {
    if (!fn || !guest_addr) return;
    uint32_t a32 = (uint32_t)guest_addr;
    fallback_dcache_invalidate(a32);
    uint32_t idx = override_hash(guest_addr);
    for (uint32_t probe = 0u; probe < OVERRIDE_HT_SIZE; probe++) {
        uint64_t a = g_override_ht[idx].addr;
        if (a == guest_addr) {
            g_override_ht[idx].fn   = fn;
            g_override_ht[idx].name = name;
            kernel_invalidate_dcache_addr(a32);
            return;
        }
        if (a == 0ull) {
            if (g_override_count >= OVERRIDE_HT_SIZE - 1u) {
                FATAL("hle_override: exceeded OVERRIDE_HT_SIZE (%u)", OVERRIDE_HT_SIZE - 1u);
            }
            // Publish fn/name before addr so concurrent dispatch_slow readers never see NULL fn
            g_override_ht[idx].fn   = fn;
            g_override_ht[idx].name = name;
            __atomic_thread_fence(__ATOMIC_RELEASE);
            g_override_ht[idx].addr = guest_addr;
            g_override_count++;
            kernel_invalidate_dcache_addr(a32);
            return;
        }
        idx = (idx + 1u) & OVERRIDE_HT_MASK;
    }
    FATAL("hle_override: override hash table full (%u)", OVERRIDE_HT_SIZE);
}

void hle_unoverride(uint64_t guest_addr) {
    if (guest_addr) {
        uint32_t idx = override_hash(guest_addr);
        for (uint32_t probe = 0u; probe < OVERRIDE_HT_SIZE; probe++) {
            uint64_t a = g_override_ht[idx].addr;
            if (a == 0ull) break;
            if (a == guest_addr) {
                // Backward-shift deletion preserves open-addressing probe invariants with zero tombstones
                uint32_t hole = idx;
                uint32_t cur  = (hole + 1u) & OVERRIDE_HT_MASK;
                while (g_override_ht[cur].addr != 0ull) {
                    uint32_t home   = override_hash(g_override_ht[cur].addr);
                    uint32_t d_hole = (hole - home) & OVERRIDE_HT_MASK;
                    uint32_t d_cur  = (cur  - home) & OVERRIDE_HT_MASK;
                    if (d_hole < d_cur) {
                        g_override_ht[hole] = g_override_ht[cur];
                        hole = cur;
                    }
                    cur = (cur + 1u) & OVERRIDE_HT_MASK;
                }
                g_override_ht[hole].addr = 0ull;
                g_override_ht[hole].fn   = NULL;
                g_override_ht[hole].name = NULL;
                g_override_count--;
                break;
            }
            idx = (idx + 1u) & OVERRIDE_HT_MASK;
        }
    }
    uint32_t a32 = (uint32_t)guest_addr;
    fallback_dcache_invalidate(a32);
    kernel_invalidate_dcache_addr(a32);
}

void rt_register_hook(uint64_t site, RtHookFn fn) {
    if (!fn) return;
    for (int i = 0; i < g_hook_count; i++) {
        if (g_hooks[i].site == site) {
            g_hooks[i].fn = fn;
            return;
        }
    }
    if (g_hook_count >= MAX_HOOKS) {
        FATAL("rt_register_hook: exceeded MAX_HOOKS (%d)", MAX_HOOKS);
    }
    g_hooks[g_hook_count].site = site;
    g_hooks[g_hook_count].fn   = fn;
    g_hook_count++;
}

int rt_hook(Cpu *c, uint64_t site) {
    for (int i = 0; i < g_hook_count; i++) {
        if (g_hooks[i].site == site) {
            return g_hooks[i].fn(c);
        }
    }
    return 0;
}

static void diag_sdk_mutex_lock(Cpu *c) {
    uint64_t m = c->x[0];
    GuestFn orig = dispatch_lookup(0x050CCA20ull);
    orig(c);
    if (m >= GUEST_LO && m + 4 <= GUEST_HI && g_ld32(m) == 0) {
        LOG("[diag-mtx] ANOMALY Lock(0x%llx) thr=0x%x left 0! lr=0x%llx\n",
            (unsigned long long)m, kernel_current_thread_handle(), (unsigned long long)c->x[30]);
    }
}

static void diag_sdk_mutex_unlock(Cpu *c) {
    uint64_t m = c->x[0];
    if (m >= GUEST_LO && m + 4 <= GUEST_HI && g_ld32(m) == 0) {
        LOG("[diag-mtx] ANOMALY Unlock(0x%llx) thr=0x%x saw 0! lr=0x%llx\n",
            (unsigned long long)m, kernel_current_thread_handle(), (unsigned long long)c->x[30]);
    }
    GuestFn orig = dispatch_lookup(0x050CCAA0ull);
    orig(c);
}

void acnh_install_diag_overrides(void) {
    hle_override(0x050CCA20ull, diag_sdk_mutex_lock, "diag_SdkMutexType::Lock");
    hle_override(0x050CCAA0ull, diag_sdk_mutex_unlock, "diag_SdkMutexType::Unlock");
}

// Weak default so standalone builds link even before Agent 3's HLE files are linked.
__attribute__((weak)) void hle_register_all(void) {}

// Thread-safe unimplemented stub (reads stub index directly from c->pc, zero TLS needed!)
static void hle_unimplemented(Cpu *c) {
    uint64_t pc = c->pc;
    if (pc >= HLE_BASE && pc < HLE_BASE + HLE_SIZE) {
        int idx = (int)((pc - HLE_BASE) / 16ull);
        if (idx >= 0 && idx < g_hle_slot_count && g_unimpl_counts[idx]++ < 3) {
            LOG("[hle] UNIMPLEMENTED %s (x0=0x%llx x1=0x%llx lr=0x%llx) -> 0\n",
                g_hle_slots[idx].name,
                (unsigned long long)c->x[0],
                (unsigned long long)c->x[1],
                (unsigned long long)c->x[30]);
        }
    }
    c->x[0] = 0;
}

// ============================================================================
// Indirect dispatch (per-thread cache + GCC sibling tail call)
// ============================================================================

static inline DispatchCacheEntry *get_dcache(Cpu *c, uint32_t *out_mask) {
    KThread *kt = (KThread *)c->thread;
    if (kt && kt->dcache) {
        *out_mask = kt->dcache_mask;
        return kt->dcache;
    }
    *out_mask = DISPATCH_CACHE_MASK;
    return g_fallback_dcache;
}

// Populate 2-way set-associative per-thread dcache (always writes fn before addr; never caches addr==0).
static inline void dcache_insert(Cpu *c, uint32_t a32, GuestFn fn) {
    if (__builtin_expect(a32 == 0u || fn == NULL, 0)) return;
    uint32_t mask = 0u;
    DispatchCacheEntry *dc = get_dcache(c, &mask);
    uint32_t h = dcache_hash(a32, mask);
    DispatchCacheEntry *e = &dc[h];
    if (e[0].addr == 0u || e[0].addr == a32) {
        e[0].fn = fn;
        __asm__ volatile("" ::: "memory");
        e[0].addr = a32;
    } else if (e[1].addr == 0u || e[1].addr == a32) {
        e[1].fn = fn;
        __asm__ volatile("" ::: "memory");
        e[1].addr = a32;
    } else {
        // Move prior way-0 to way-1 and place newest target in way-0 (hits first check on repeat calls)
        e[1].fn = e[0].fn;
        __asm__ volatile("" ::: "memory");
        e[1].addr = e[0].addr;
        e[0].fn = fn;
        __asm__ volatile("" ::: "memory");
        e[0].addr = a32;
    }
}

__attribute__((noinline)) static GuestFn dispatch_slow(Cpu *c) {
    uint64_t pc = c->pc;
    if (pc >= HLE_BASE && pc < HLE_BASE + HLE_SIZE) {
        int idx = (int)((pc - HLE_BASE) / 16ull);
        if (idx >= 0 && idx < g_hle_slot_count && g_hle_slots[idx].fn) {
            if (g_hle_slots[idx].fast_cacheable) {
                dcache_insert(c, (uint32_t)pc, g_hle_slots[idx].fn);
                return g_hle_slots[idx].fn;
            }
            rt_unwind_point();
            kernel_sched_point();
            return g_hle_slots[idx].fn;
        }
        rt_unwind_point();
        kernel_sched_point();
        if (idx >= 0 && idx < g_hle_slot_count) {
            return hle_unimplemented;
        }
    }
    HostFn ov = override_ht_find(pc);
    if (ov) {
        dcache_insert(c, (uint32_t)pc, ov);
        return ov;
    }
    GuestFn f = dispatch_lookup(pc);
    if (!f) {
        uint64_t off = 0;
        const char *sym = loader_symbol_at(c->x[30], &off);
        FATAL("no function at 0x%llx (lr=0x%llx %s+0x%llx)",
              (unsigned long long)pc, (unsigned long long)c->x[30],
              sym ? sym : "?", (unsigned long long)off);
    }
    dcache_insert(c, (uint32_t)pc, f);
    return f;
}

__attribute__((noinline)) static void dispatch_miss(Cpu *c) {
    GuestFn f = dispatch_slow(c);
    TAIL_CALL(f(c));
}

// Direct miss-path entrypoint for acnh_rt.rpl (eliminates redundant 2nd/3rd dcache probe!)
ACNH_HOT void rt_dispatch_miss(Cpu *c) {
    TAIL_CALL(dispatch_miss(c));
}

// Static call-cache resolver for hot_0 direct function pointer cache.
// Returns NULL for dynamically unoverridden sites (0x02967710, 0x02967940) and non-fast-cacheable
// HLE stub slots so those continue routing through dispatch_slow (unwind/sched points).
GuestFn dispatch_resolve_static(uint32_t pc) {
    if (pc == 0u || pc == 0x02967710u || pc == 0x02967940u) {
        return NULL;
    }
    if (pc >= (uint32_t)HLE_BASE && pc < (uint32_t)(HLE_BASE + HLE_SIZE)) {
        int idx = (int)((pc - (uint32_t)HLE_BASE) / 16u);
        if (idx >= 0 && idx < g_hle_slot_count && g_hle_slots[idx].fn && g_hle_slots[idx].fast_cacheable) {
            return g_hle_slots[idx].fn;
        }
        return NULL;
    }
    HostFn ov = override_ht_find((uint64_t)pc);
    if (ov) return ov;
    return dispatch_lookup((uint64_t)pc);
}

GuestFn rt_resolve_fn(Cpu *c, uint32_t pc) {
    (void)c;
    return dispatch_resolve_static(pc);
}

ACNH_HOT void rt_dispatch(Cpu *c) {
    uint64_t pc = c->pc;
    uint32_t a32 = (uint32_t)pc;
    if (__builtin_expect((uint32_t)(pc >> 32) == 0u && a32 != 0u, 1)) {
        uint32_t mask = 0u;
        DispatchCacheEntry *dc = get_dcache(c, &mask);
        uint32_t h = dcache_hash(a32, mask);
        DispatchCacheEntry *e = &dc[h];
        if (__builtin_expect(e[0].addr == a32, 1)) {
            TAIL_CALL(e[0].fn(c));
        }
        if (__builtin_expect(e[1].addr == a32, 1)) {
            TAIL_CALL(e[1].fn(c));
        }
    }
    TAIL_CALL(dispatch_miss(c));
}

void guest_call(Cpu *c, uint64_t addr) {
    uint64_t saved_lr = c->x[30];
    c->x[30] = 0;
    c->pc = addr;
    rt_dispatch(c);
    c->x[30] = saved_lr;
}

// ============================================================================
// Guest symbol cache & HLE guest-visible bump allocator
// ============================================================================

static WiiuMutex *g_sym_mtx = NULL;
static WiiuMutex *g_hle_heap_mtx = NULL;
static uint64_t   g_hle_heap_next = HLE_HEAP;

static void ensure_dispatch_locks(void) {
    if (!g_sym_mtx)      g_sym_mtx      = wiiu_mutex_create();
    if (!g_hle_heap_mtx) g_hle_heap_mtx = wiiu_mutex_create();
}

uint64_t guest_sym(const char *name) {
    static struct {
        const char *name;
        uint64_t    addr;
    } cache[64];

    ensure_dispatch_locks();
    wiiu_mutex_lock(g_sym_mtx);
    for (int i = 0; i < 64 && cache[i].name; i++) {
        if (cache[i].name == name || strcmp(cache[i].name, name) == 0) {
            uint64_t a = cache[i].addr;
            wiiu_mutex_unlock(g_sym_mtx);
            return a;
        }
    }
    wiiu_mutex_unlock(g_sym_mtx);

    uint64_t a = loader_find_symbol(name);
    if (!a) FATAL("guest symbol '%s' not found", name);

    wiiu_mutex_lock(g_sym_mtx);
    for (int i = 0; i < 64; i++) {
        if (!cache[i].name) {
            cache[i].name = name;
            cache[i].addr = a;
            break;
        }
    }
    wiiu_mutex_unlock(g_sym_mtx);
    return a;
}

uint64_t hle_try_alloc_guest(uint64_t size, uint64_t min_reserve) {
    ensure_dispatch_locks();
    wiiu_mutex_lock(g_hle_heap_mtx);
    uint64_t a = g_hle_heap_next;
    uint64_t aligned = (size + 63ull) & ~63ull;
    if (aligned == 0) aligned = 64ull;
    uint64_t limit = (min_reserve < HLE_HEAP_SIZE) ? (HLE_HEAP + HLE_HEAP_SIZE - min_reserve) : HLE_HEAP;
    if (aligned > limit || g_hle_heap_next > limit - aligned) {
        wiiu_mutex_unlock(g_hle_heap_mtx);
        return 0ull;
    }
    g_hle_heap_next += aligned;
    wiiu_mutex_unlock(g_hle_heap_mtx);
    g_zero(a, (size_t)aligned);
    return a;
}

uint64_t hle_alloc_guest(uint64_t size) {
    uint64_t a = hle_try_alloc_guest(size, 0ull);
    if (!a) {
        FATAL("HLE_HEAP exhausted (requested 0x%llx)", (unsigned long long)size);
    }
    return a;
}

void *hle_alloc(uint64_t size) {
    return g_ptr(hle_alloc_guest(size));
}

// ============================================================================
// Fatal diagnostics & traps
// ============================================================================

void rt_fatal_trace(void) {
    Cpu *c = kernel_current_cpu();
    if (c) {
        LOG("[fatal] guest pc=0x%llx sp=0x%llx lr=0x%llx core=%d\n",
            (unsigned long long)c->pc, (unsigned long long)c->sp,
            (unsigned long long)c->x[30], wiiu_current_core());
        for (int i = 0; i < 28; i += 4) {
            LOG("  x%-2d %016llx  x%-2d %016llx  x%-2d %016llx  x%-2d %016llx\n",
                i,     (unsigned long long)c->x[i],
                i + 1, (unsigned long long)c->x[i + 1],
                i + 2, (unsigned long long)c->x[i + 2],
                i + 3, (unsigned long long)c->x[i + 3]);
        }
        LOG("  x28 %016llx  x29 %016llx  x30 %016llx\n",
            (unsigned long long)c->x[28], (unsigned long long)c->x[29],
            (unsigned long long)c->x[30]);
        // Walk AArch64 frame pointer chain (x29 -> [fp]=prev_fp, [fp+8]=saved_lr)
        uint64_t fp = c->x[29];
        LOG("[fatal] backtrace:\n");
        for (int depth = 0; depth < 32 && fp >= GUEST_LO && fp + 16 <= GUEST_HI && (fp & 7ull) == 0; depth++) {
            uint64_t next_fp = g_ld64(fp);
            uint64_t lr      = g_ld64(fp + 8);
            uint64_t off     = 0;
            const char *sym  = loader_symbol_at(lr, &off);
            LOG("  #%d lr=0x%08llx (%s+0x%llx) fp=0x%08llx\n",
                depth, (unsigned long long)lr, sym ? sym : "?",
                (unsigned long long)off, (unsigned long long)fp);
            if (next_fp <= fp || next_fp - fp > 0x100000ull) break;
            fp = next_fp;
        }
        // Dump caller frame saved x19 and heap table 0x47178c8..0x4717a00
        if (c->x[29] >= GUEST_LO + 0x20 && c->x[29] + 0x20 <= GUEST_HI) {
            uint64_t f0 = c->x[29];
            uint64_t saved_x20 = g_ld64(f0 - 0x10);
            uint64_t saved_x19 = g_ld64(f0 - 0x08);
            LOG("[fatal] caller saved_x20=0x%08llx saved_x19=0x%08llx\n",
                (unsigned long long)saved_x20, (unsigned long long)saved_x19);
            if (saved_x19 >= GUEST_LO && saved_x19 + 0x60 <= GUEST_HI) {
                LOG("[fatal] [saved_x19+0..0x58]:\n");
                for (uint64_t o = 0; o < 0x60; o += 16) {
                    LOG("  +0x%02llx: %016llx %016llx\n",
                        (unsigned long long)o,
                        (unsigned long long)g_ld64(saved_x19 + o),
                        (unsigned long long)g_ld64(saved_x19 + o + 8));
                }
            }
        }
    }
    wiiu_log_flush_sync();
#ifdef __WIIU__
    OSFatal("ACNH Wii U fatal error.\nFull trace saved to SD:/acnh_wiiu.log");
    for (;;) wiiu_sleep_ns(1000000000ull);
#else
    abort();
#endif
}

void rt_udf(Cpu *c, uint64_t pc) {
    (void)c;
    FATAL("undefined instruction / trap at 0x%llx", (unsigned long long)pc);
}

void rt_brk(Cpu *c, uint32_t imm, uint64_t pc) {
    (void)c;
    FATAL("brk #%u at 0x%llx", imm, (unsigned long long)pc);
}
