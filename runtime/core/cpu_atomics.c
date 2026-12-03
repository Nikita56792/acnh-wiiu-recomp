// Out-of-line 64-bit/32-bit flag arithmetic, high-multiply, bit-reverse, divide, and
// Big-Endian-safe exclusive monitor / acquire-release atomics for PPC32-BE (Wii U Espresso) and hosts.
// Zero __uint128_t, zero Clang-only builtins, zero libatomic 64-bit runtime dependencies.
#include <stdint.h>

#include "cpu.h"
#include "rt.h"

extern uint32_t g_simd_arena_size;
extern void (*g_simd_oob_log)(uint32_t kind, uint32_t ea, uint64_t pc, uint64_t lr);

static inline int atomic_ea_ok(uint64_t a, uint32_t sz) {
    if (__builtin_expect((uint32_t)(a >> 32) != 0u, 0)) return 0;
    return (uint32_t)((uint32_t)a - (uint32_t)GUEST_LO) <= (g_simd_arena_size - sz);
}

static void __attribute__((noinline, cold)) atomic_oob_report(const Cpu *c, uint32_t kind, uint64_t a) {
    if (g_simd_oob_log) g_simd_oob_log(kind, (uint32_t)a, c ? c->pc : 0ull, c ? c->x[30] : 0ull);
}

// ---- Inline PPC32 rA=0 lwarx/stwcx. 8/16/32-bit lock-free atomics (zero OSFastMutex/RPL overhead).
// HARD INVARIANT: rA == 0 on EVERY lwarx/stwcx. (Cemu 2.6 x64 JIT miscompiles rA != 0).
// Striped 64-bucket OSFastMutex locks are retained ONLY for 64-bit atomics (PPC32 lwarx is 32-bit)
// and unaligned slow-paths / non-Wii U hosts.
extern void rt_atomic_lock(uint32_t bucket);
extern void rt_atomic_unlock(uint32_t bucket);

static inline uint32_t atomic_bucket(uint64_t a) {
    return ((uint32_t)a >> 3) & 63u;
}

#ifdef __WIIU__
static inline uint8_t ppc_ld8_acq(const uint8_t *p) {
    uint8_t v = *(const volatile uint8_t *)p;
    __asm__ __volatile__("lwsync" ::: "memory");
    return v;
}

static inline uint16_t ppc_ld16_le_acq(const uint8_t *p) {
    uint32_t v;
    __asm__ __volatile__(
        "lhbrx %0, 0, %1\n\t"
        "lwsync"
        : "=r"(v)
        : "r"(p), "m"(*(const volatile uint16_t *)p)
        : "memory"
    );
    return (uint16_t)v;
}

static inline uint32_t ppc_ld32_le_acq(const uint8_t *p) {
    uint32_t v;
    __asm__ __volatile__(
        "lwbrx %0, 0, %1\n\t"
        "lwsync"
        : "=r"(v)
        : "r"(p), "m"(*(const volatile uint32_t *)p)
        : "memory"
    );
    return v;
}

static inline void ppc_st8_rel(uint8_t *p, uint8_t v) {
    __asm__ __volatile__("lwsync" ::: "memory");
    *(volatile uint8_t *)p = v;
}

static inline void ppc_st16_le_rel(uint8_t *p, uint16_t v) {
    uint32_t u = (uint32_t)v;
    __asm__ __volatile__(
        "lwsync\n\t"
        "sthbrx %1, 0, %2"
        : "=m"(*(volatile uint16_t *)p)
        : "r"(u), "r"(p)
        : "memory"
    );
}

static inline void ppc_st32_le_rel(uint8_t *p, uint32_t v) {
    __asm__ __volatile__(
        "lwsync\n\t"
        "stwbrx %1, 0, %2"
        : "=m"(*(volatile uint32_t *)p)
        : "r"(v), "r"(p)
        : "memory"
    );
}

// Lock-free 8-bit CAS via aligned 32-bit rA=0 lwarx/stwcx. on containing BE word.
// Returns 0 on success, 1 on value mismatch (matches ARM64 STXRB status).
static inline uint32_t ppc_stx8_le(uint8_t *p, uint8_t exp_val, uint8_t new_val) {
    volatile uint32_t *wptr = (volatile uint32_t *)((uintptr_t)p & ~(uintptr_t)3u);
    uint32_t shift = (3u - (uint32_t)((uintptr_t)p & 3u)) * 8u;
    uint32_t mask  = 0xFFu << shift;
    uint32_t exp_m = (uint32_t)exp_val << shift;
    uint32_t new_m = (uint32_t)new_val << shift;
    uint32_t got, tmp, fail;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %4\n\t"
        "   and    %1, %0, %5\n\t"
        "   cmpw   %1, %6\n\t"
        "   bne-   2f\n\t"
        "   andc   %1, %0, %5\n\t"
        "   or     %1, %1, %7\n\t"
        "   stwcx. %1, 0, %4\n\t"
        "   bne-   1b\n\t"
        "   isync\n\t"
        "   li     %2, 0\n\t"
        "   b      3f\n\t"
        "2: li     %2, 1\n\t"
        "3:"
        : "=&r"(got), "=&r"(tmp), "=&r"(fail), "+m"(*wptr)
        : "r"(wptr), "r"(mask), "r"(exp_m), "r"(new_m)
        : "cc", "memory"
    );
    return fail;
}

// Lock-free 16-bit LE CAS via aligned 32-bit rA=0 lwarx/stwcx. on containing BE word.
// Caller guarantees ((uintptr_t)p & 1u) == 0u. Returns 0 on success, 1 on mismatch.
static inline uint32_t ppc_stx16_le(uint8_t *p, uint16_t exp_le, uint16_t new_le) {
    volatile uint32_t *wptr = (volatile uint32_t *)((uintptr_t)p & ~(uintptr_t)3u);
    uint32_t shift = (2u - (uint32_t)((uintptr_t)p & 2u)) * 8u;
    uint32_t mask  = 0xFFFFu << shift;
    uint32_t exp_m = (uint32_t)__builtin_bswap16(exp_le) << shift;
    uint32_t new_m = (uint32_t)__builtin_bswap16(new_le) << shift;
    uint32_t got, tmp, fail;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %4\n\t"
        "   and    %1, %0, %5\n\t"
        "   cmpw   %1, %6\n\t"
        "   bne-   2f\n\t"
        "   andc   %1, %0, %5\n\t"
        "   or     %1, %1, %7\n\t"
        "   stwcx. %1, 0, %4\n\t"
        "   bne-   1b\n\t"
        "   isync\n\t"
        "   li     %2, 0\n\t"
        "   b      3f\n\t"
        "2: li     %2, 1\n\t"
        "3:"
        : "=&r"(got), "=&r"(tmp), "=&r"(fail), "+m"(*wptr)
        : "r"(wptr), "r"(mask), "r"(exp_m), "r"(new_m)
        : "cc", "memory"
    );
    return fail;
}

// Lock-free 32-bit LE CAS via aligned 32-bit rA=0 lwarx/stwcx.
// Caller guarantees ((uintptr_t)p & 3u) == 0u. Returns 0 on success, 1 on mismatch.
static inline uint32_t ppc_stx32_le(uint8_t *p, uint32_t exp_le, uint32_t new_le) {
    volatile uint32_t *wptr = (volatile uint32_t *)p;
    uint32_t exp_be = __builtin_bswap32(exp_le);
    uint32_t new_be = __builtin_bswap32(new_le);
    uint32_t got, fail;
    __asm__ __volatile__(
        "lwsync\n\t"
        "1: lwarx  %0, 0, %3\n\t"
        "   cmpw   %0, %4\n\t"
        "   bne-   2f\n\t"
        "   stwcx. %5, 0, %3\n\t"
        "   bne-   1b\n\t"
        "   isync\n\t"
        "   li     %1, 0\n\t"
        "   b      3f\n\t"
        "2: li     %1, 1\n\t"
        "3:"
        : "=&r"(got), "=&r"(fail), "+m"(*wptr)
        : "r"(wptr), "r"(exp_be), "r"(new_be)
        : "cc", "memory"
    );
    return fail;
}
#endif

// ---- Exclusive monitor (LDXR/STXR) & acquire-release (LDAR/STLR)

ACNH_HOT uint64_t ldx8(Cpu *c, uint64_t a) {
    if (__builtin_expect(!atomic_ea_ok(a, 1u), 0)) { atomic_oob_report(c, 1u, a); c->excl_addr = ~0ull; return 0ull; }
    uint8_t *p = c->mem + (uint32_t)a;
#ifdef __WIIU__
    uint8_t v = ppc_ld8_acq(p);
#else
    uint32_t b = atomic_bucket(a);
    rt_atomic_lock(b);
    uint8_t v = *(const volatile uint8_t *)p;
    rt_atomic_unlock(b);
#endif
    c->excl_addr = a;
    c->excl_val = v;
    return v;
}

uint64_t ldx16(Cpu *c, uint64_t a) {
    if (__builtin_expect(!atomic_ea_ok(a, 2u), 0)) { atomic_oob_report(c, 2u, a); c->excl_addr = ~0ull; return 0ull; }
    uint8_t *p = c->mem + (uint32_t)a;
    uint16_t v;
#ifdef __WIIU__
    if (__builtin_expect(((uintptr_t)p & 1u) == 0u, 1)) {
        v = ppc_ld16_le_acq(p);
    } else
#endif
    {
        uint32_t b = atomic_bucket(a);
        rt_atomic_lock(b);
        v = le_ld16(p);
        rt_atomic_unlock(b);
    }
    c->excl_addr = a;
    c->excl_val = v;
    return v;
}

ACNH_HOT uint64_t ldx32(Cpu *c, uint64_t a) {
    if (__builtin_expect(!atomic_ea_ok(a, 4u), 0)) { atomic_oob_report(c, 4u, a); c->excl_addr = ~0ull; return 0ull; }
    uint8_t *p = c->mem + (uint32_t)a;
    uint32_t v;
#ifdef __WIIU__
    if (__builtin_expect(((uintptr_t)p & 3u) == 0u, 1)) {
        v = ppc_ld32_le_acq(p);
    } else
#endif
    {
        uint32_t b = atomic_bucket(a);
        rt_atomic_lock(b);
        v = le_ld32(p);
        rt_atomic_unlock(b);
    }
    c->excl_addr = a;
    c->excl_val = v;
    return v;
}

uint64_t ldx64(Cpu *c, uint64_t a) {
    if (__builtin_expect(!atomic_ea_ok(a, 8u), 0)) { atomic_oob_report(c, 8u, a); c->excl_addr = ~0ull; return 0ull; }
    uint32_t b = atomic_bucket(a);
    rt_atomic_lock(b);
    uint64_t v = le_ld64(c->mem + (uint32_t)a);
    rt_atomic_unlock(b);
    c->excl_addr = a;
    c->excl_val = v;
    return v;
}

ACNH_HOT uint32_t stx8(Cpu *c, uint64_t a, uint64_t v) {
    if (c->excl_addr != a) return 1u;
    c->excl_addr = ~0ull;
    if (__builtin_expect(!atomic_ea_ok(a, 1u), 0)) { atomic_oob_report(c, 0x101u, a); return 1u; }
    uint8_t *p = c->mem + (uint32_t)a;
#ifdef __WIIU__
    return ppc_stx8_le(p, (uint8_t)c->excl_val, (uint8_t)v);
#else
    uint32_t b = atomic_bucket(a);
    volatile uint8_t *vp = (volatile uint8_t *)p;
    rt_atomic_lock(b);
    uint32_t fail = 1u;
    if (*vp == (uint8_t)c->excl_val) {
        *vp = (uint8_t)v;
        fail = 0u;
    }
    rt_atomic_unlock(b);
    return fail;
#endif
}

uint32_t stx16(Cpu *c, uint64_t a, uint64_t v) {
    if (c->excl_addr != a) return 1u;
    c->excl_addr = ~0ull;
    if (__builtin_expect(!atomic_ea_ok(a, 2u), 0)) { atomic_oob_report(c, 0x102u, a); return 1u; }
    uint8_t *p = c->mem + (uint32_t)a;
#ifdef __WIIU__
    if (__builtin_expect(((uintptr_t)p & 1u) == 0u, 1)) {
        return ppc_stx16_le(p, (uint16_t)c->excl_val, (uint16_t)v);
    }
#endif
    uint32_t b = atomic_bucket(a);
    rt_atomic_lock(b);
    uint32_t fail = 1u;
    if (le_ld16(p) == (uint16_t)c->excl_val) {
        le_st16(p, (uint16_t)v);
        fail = 0u;
    }
    rt_atomic_unlock(b);
    return fail;
}

ACNH_HOT uint32_t stx32(Cpu *c, uint64_t a, uint64_t v) {
    if (c->excl_addr != a) return 1u;
    c->excl_addr = ~0ull;
    if (__builtin_expect(!atomic_ea_ok(a, 4u), 0)) { atomic_oob_report(c, 0x104u, a); return 1u; }
    uint8_t *p = c->mem + (uint32_t)a;
#ifdef __WIIU__
    if (__builtin_expect(((uintptr_t)p & 3u) == 0u, 1)) {
        return ppc_stx32_le(p, (uint32_t)c->excl_val, (uint32_t)v);
    }
#endif
    uint32_t b = atomic_bucket(a);
    rt_atomic_lock(b);
    uint32_t fail = 1u;
    if (le_ld32(p) == (uint32_t)c->excl_val) {
        le_st32(p, (uint32_t)v);
        fail = 0u;
    }
    rt_atomic_unlock(b);
    return fail;
}

uint32_t stx64(Cpu *c, uint64_t a, uint64_t v) {
    if (c->excl_addr != a) return 1u;
    c->excl_addr = ~0ull;
    if (__builtin_expect(!atomic_ea_ok(a, 8u), 0)) { atomic_oob_report(c, 0x108u, a); return 1u; }
    uint32_t b = atomic_bucket(a);
    uint8_t *p = c->mem + (uint32_t)a;
    rt_atomic_lock(b);
    uint32_t fail = 1u;
    if (le_ld64(p) == c->excl_val) {
        le_st64(p, v);
        fail = 0u;
    }
    rt_atomic_unlock(b);
    return fail;
}

ACNH_HOT uint64_t lda8(Cpu *c, uint64_t a) {
    if (__builtin_expect(!atomic_ea_ok(a, 1u), 0)) { atomic_oob_report(c, 1u, a); return 0ull; }
    const uint8_t *p = c->mem + (uint32_t)a;
#ifdef __WIIU__
    return ppc_ld8_acq(p);
#else
    uint8_t v = *(const volatile uint8_t *)p;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return v;
#endif
}

uint64_t lda16(Cpu *c, uint64_t a) {
    if (__builtin_expect(!atomic_ea_ok(a, 2u), 0)) { atomic_oob_report(c, 2u, a); return 0ull; }
    const uint8_t *p = c->mem + (uint32_t)a;
#ifdef __WIIU__
    if (__builtin_expect(((uintptr_t)p & 1u) == 0u, 1)) {
        return ppc_ld16_le_acq(p);
    }
#endif
    uint16_t v = le_ld16(p);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return v;
}

ACNH_HOT uint64_t lda32(Cpu *c, uint64_t a) {
    if (__builtin_expect(!atomic_ea_ok(a, 4u), 0)) { atomic_oob_report(c, 4u, a); return 0ull; }
    const uint8_t *p = c->mem + (uint32_t)a;
#ifdef __WIIU__
    if (__builtin_expect(((uintptr_t)p & 3u) == 0u, 1)) {
        return ppc_ld32_le_acq(p);
    }
#endif
    uint32_t v = le_ld32(p);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return v;
}

uint64_t lda64(Cpu *c, uint64_t a) {
    if (__builtin_expect(!atomic_ea_ok(a, 8u), 0)) { atomic_oob_report(c, 8u, a); return 0ull; }
    uint32_t b = atomic_bucket(a);
    rt_atomic_lock(b);
    uint64_t v = le_ld64(c->mem + (uint32_t)a);
    rt_atomic_unlock(b);
    return v;
}

ACNH_HOT void stl8(Cpu *c, uint64_t a, uint64_t v) {
    if (__builtin_expect(!atomic_ea_ok(a, 1u), 0)) { atomic_oob_report(c, 0x101u, a); return; }
    uint8_t *p = c->mem + (uint32_t)a;
#ifdef __WIIU__
    ppc_st8_rel(p, (uint8_t)v);
#else
    uint32_t b = atomic_bucket(a);
    rt_atomic_lock(b);
    *(volatile uint8_t *)p = (uint8_t)v;
    rt_atomic_unlock(b);
#endif
}

void stl16(Cpu *c, uint64_t a, uint64_t v) {
    if (__builtin_expect(!atomic_ea_ok(a, 2u), 0)) { atomic_oob_report(c, 0x102u, a); return; }
    uint8_t *p = c->mem + (uint32_t)a;
#ifdef __WIIU__
    if (__builtin_expect(((uintptr_t)p & 1u) == 0u, 1)) {
        ppc_st16_le_rel(p, (uint16_t)v);
        return;
    }
#endif
    uint32_t b = atomic_bucket(a);
    rt_atomic_lock(b);
    le_st16(p, (uint16_t)v);
    rt_atomic_unlock(b);
}

ACNH_HOT void stl32(Cpu *c, uint64_t a, uint64_t v) {
    if (__builtin_expect(!atomic_ea_ok(a, 4u), 0)) { atomic_oob_report(c, 0x104u, a); return; }
    uint8_t *p = c->mem + (uint32_t)a;
#ifdef __WIIU__
    if (__builtin_expect(((uintptr_t)p & 3u) == 0u, 1)) {
        ppc_st32_le_rel(p, (uint32_t)v);
        return;
    }
#endif
    uint32_t b = atomic_bucket(a);
    rt_atomic_lock(b);
    le_st32(p, (uint32_t)v);
    rt_atomic_unlock(b);
}

void stl64(Cpu *c, uint64_t a, uint64_t v) {
    if (__builtin_expect(!atomic_ea_ok(a, 8u), 0)) { atomic_oob_report(c, 0x108u, a); return; }
    uint32_t b = atomic_bucket(a);
    rt_atomic_lock(b);
    le_st64(c->mem + (uint32_t)a, v);
    rt_atomic_unlock(b);
}

// ---- Flag-setting arithmetic

ACNH_HOT uint64_t adds64(Cpu *c, uint64_t a, uint64_t b) {
    uint64_t r = a + b;
    c->nzcv = MKFLAGS((uint32_t)(r >> 63), r == 0ull, r < a, (uint32_t)(((a ^ r) & (b ^ r)) >> 63));
    return r;
}

ACNH_HOT uint64_t subs64(Cpu *c, uint64_t a, uint64_t b) {
    uint64_t r = a - b;
    c->nzcv = MKFLAGS((uint32_t)(r >> 63), r == 0ull, a >= b, (uint32_t)(((a ^ b) & (a ^ r)) >> 63));
    return r;
}

ACNH_HOT uint32_t adds32(Cpu *c, uint32_t a, uint32_t b) {
    uint32_t r = a + b;
    c->nzcv = MKFLAGS(r >> 31, r == 0u, r < a, ((a ^ r) & (b ^ r)) >> 31);
    return r;
}

ACNH_HOT uint32_t subs32(Cpu *c, uint32_t a, uint32_t b) {
    uint32_t r = a - b;
    c->nzcv = MKFLAGS(r >> 31, r == 0u, a >= b, ((a ^ b) & (a ^ r)) >> 31);
    return r;
}

ACNH_HOT uint64_t logic64(Cpu *c, uint64_t r) {
    c->nzcv = MKFLAGS((uint32_t)(r >> 63), r == 0ull, 0u, 0u);
    return r;
}

ACNH_HOT uint32_t logic32(Cpu *c, uint32_t r) {
    c->nzcv = MKFLAGS(r >> 31, r == 0u, 0u, 0u);
    return r;
}

uint64_t adc64(Cpu *c, uint64_t a, uint64_t b) {
    return a + b + (uint64_t)FLAG_C(c);
}

uint64_t sbc64(Cpu *c, uint64_t a, uint64_t b) {
    return a + ~b + (uint64_t)FLAG_C(c);
}

uint64_t adcs64(Cpu *c, uint64_t a, uint64_t b) {
    uint64_t cin = (uint64_t)FLAG_C(c);
    uint64_t r = a + b + cin;
    uint32_t carry = cin ? (r <= a) : (r < a);
    c->nzcv = MKFLAGS((uint32_t)(r >> 63), r == 0ull, carry, (uint32_t)(((a ^ r) & (b ^ r)) >> 63));
    return r;
}

uint64_t sbcs64(Cpu *c, uint64_t a, uint64_t b) {
    return adcs64(c, a, ~b);
}

uint32_t adc32(Cpu *c, uint32_t a, uint32_t b) {
    return a + b + FLAG_C(c);
}

uint32_t sbc32(Cpu *c, uint32_t a, uint32_t b) {
    return a + ~b + FLAG_C(c);
}

uint32_t adcs32(Cpu *c, uint32_t a, uint32_t b) {
    uint32_t cin = FLAG_C(c);
    uint32_t r = a + b + cin;
    uint32_t carry = cin ? (r <= a) : (r < a);
    c->nzcv = MKFLAGS(r >> 31, r == 0u, carry, ((a ^ r) & (b ^ r)) >> 31);
    return r;
}

uint32_t sbcs32(Cpu *c, uint32_t a, uint32_t b) {
    return adcs32(c, a, ~b);
}

// ---- 64x64 -> 128 high-half multiply (portable, zero __int128)

uint64_t umulh64(uint64_t a, uint64_t b) {
    uint64_t a0 = (uint32_t)a, a1 = a >> 32;
    uint64_t b0 = (uint32_t)b, b1 = b >> 32;
    uint64_t p00 = a0 * b0;
    uint64_t p01 = a0 * b1;
    uint64_t p10 = a1 * b0;
    uint64_t p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    return p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
}

uint64_t smulh64(uint64_t a, uint64_t b) {
    uint64_t hi = umulh64(a, b);
    if ((int64_t)a < 0) hi -= b;
    if ((int64_t)b < 0) hi -= a;
    return hi;
}

// ---- Portable bit reversal & ARMv8 integer division

uint32_t rbit32(uint32_t v) {
    v = ((v >> 1) & 0x55555555u) | ((v & 0x55555555u) << 1);
    v = ((v >> 2) & 0x33333333u) | ((v & 0x33333333u) << 2);
    v = ((v >> 4) & 0x0f0f0f0fu) | ((v & 0x0f0f0f0fu) << 4);
    return __builtin_bswap32(v);
}

uint64_t rbit64(uint64_t v) {
    return ((uint64_t)rbit32((uint32_t)v) << 32) | (uint64_t)rbit32((uint32_t)(v >> 32));
}

uint64_t udiv64(uint64_t a, uint64_t b) {
    return b ? (a / b) : 0ull;
}

uint32_t udiv32(uint32_t a, uint32_t b) {
    return b ? (a / b) : 0u;
}

uint64_t sdiv64(uint64_t a, uint64_t b) {
    if (!b) return 0ull;
    if ((int64_t)a == INT64_MIN && (int64_t)b == -1) return a;
    return (uint64_t)((int64_t)a / (int64_t)b);
}

uint32_t sdiv32(uint32_t a, uint32_t b) {
    if (!b) return 0u;
    if ((int32_t)a == INT32_MIN && (int32_t)b == -1) return a;
    return (uint32_t)((int32_t)a / (int32_t)b);
}
