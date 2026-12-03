// 100% Big-Endian safe NSO0 loader, MOD0/ELF64 dynamic linker, and ACNH v1.0.0 MEM2 heap budget patcher.
// Uses ppc-lz4 (LZ4_decompress_safe) and loads only `main` + `sdk` (subsdk0 is replaced by movie_wiiu.c HLE).
#include <lz4.h>
#include <zstd.h>
#include <zstd_errors.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "acnh_bot.h"
#include "acnh_perf_hooks.h"
#include "fontll_hle.h"
#include "game_hot_hle.h"
#include "game_hot_hle_t2.h"
#include "game_hot_hle_t3.h"
#include "game_hot_hle_t4.h"
#include "game_hot_hle_t5.h"
#include "game_hot_hle_t6.h"
#include "game_hot_hle_t7.h"
#include "game_hot_hle_t9.h"
#include "game_hot_hle_t10.h"
#include "game_hot_hle_t11.h"
#include "game_hot_hle_t11_wk.h"
#include "game_hot_hle_t12_mdl.h"
#include "game_hot_hle_t12_nvn.h"
#include "game_hot_hle_t12_sys.h"
#include "game_hot_hle_t13_hk.h"
#include "game_hot_hle_t13_fld.h"
#include "game_hot_hle_t14_wait.h"
#include "game_hot_hle_t14_gfx.h"
#include "game_hot_hle_t15_draw.h"
#include "game_hot_hle_t15_ui_hk.h"
#include "game_hot_hle_t16_cull.h"
#include "game_hot_hle_t16_misc.h"
extern void game_hot_hle_t17_cloth_register(void);
extern void game_hot_hle_t18_phive_register(void);
extern void game_hot_hle_t19_p1_register(void);
extern void game_hot_hle_t18_p1_register(void);
extern void game_hot_hle_t20_cloth_sub_register(void);
extern void game_hot_hle_t20_cloth2_register(void);
extern void game_hot_hle_t20_hot_register(void);
extern void game_hot_hle_t21_island_register(void);
extern void game_hot_hle_t22_render_smp_register(void);
extern void game_hot_hle_t23_gsys_register(void);
extern void game_hot_hle_t23_world_register(void);
extern void game_hot_hle_t23_p1_register(void);
extern void game_hot_hle_t23_phive_register(void);
extern void game_hot_hle_t24_p1_hot_register(void);
extern void game_hot_hle_t25_phive_grp_register(void);
extern void game_hot_hle_t26_island_hot_register(void);
extern void game_hot_hle_t27_cold_leaves_register(void);
extern void game_hot_hle_t28_world_hot_register(void);
extern void game_hot_hle_t29_final_hot_register(void);
extern void hle_game_0311eda0(Cpu *c);
extern void hle_game_02ab7c60(Cpu *c);
#include "nn_os_hot_hle.h"
#include "hle_registry.h"
#include "guest_mem.h"
#include "kernel.h"
#include "rt.h"

Module g_modules[MAX_MODULES];
int    g_nmodules = 0;
static uint64_t g_mod_hash[MAX_MODULES];

enum {
    DT_NULL         = 0,
    DT_PLTRELSZ     = 2,
    DT_HASH         = 4,
    DT_STRTAB       = 5,
    DT_SYMTAB       = 6,
    DT_RELA         = 7,
    DT_RELASZ       = 8,
    DT_INIT         = 12,
    DT_FINI         = 13,
    DT_JMPREL       = 23,
    DT_INIT_ARRAY   = 25,
    DT_FINI_ARRAY   = 26,
    DT_INIT_ARRAYSZ = 27,
    DT_FINI_ARRAYSZ = 28,
};

enum {
    R_AARCH64_ABS64     = 257,
    R_AARCH64_GLOB_DAT  = 1025,
    R_AARCH64_JUMP_SLOT = 1026,
    R_AARCH64_RELATIVE  = 1027,
};

typedef struct Elf64Sym {
    uint32_t name;
    uint8_t  info;
    uint8_t  other;
    uint16_t shndx;
    uint64_t value;
    uint64_t size;
} Elf64Sym;

typedef struct Elf64Rela {
    uint64_t off;
    uint64_t info;
    int64_t  addend;
} Elf64Rela;

// Compatibility LZ4 block decompression wrapper for any runtime callers
size_t rt_lz4_decompress(const uint8_t *src, size_t srclen, uint8_t *dst, size_t dstlen) {
    int r = LZ4_decompress_safe((const char *)src, (char *)dst, (int)srclen, (int)dstlen);
    return r >= 0 ? (size_t)r : 0;
}

static void free_nso_buf(uint8_t *buf, size_t len, bool from_arena) {
    if (!buf) return;
    if (from_arena) {
        memset(buf, 0, len);
    } else {
        wiiu_mem2_free(buf);
    }
}

static uint8_t *alloc_nso_stage(size_t ulen, bool *out_from_arena) {
    *out_from_arena = false;
    if (ulen == 0) return NULL;
    size_t aligned_sz = (ulen + 63u) & ~(size_t)63u;
    // Before any guest code runs, stage compressed NSO segments in the unused top tail of g_guest_arena
    // to eliminate MEM2 peak spikes on real 849 MiB Wii U hardware.
    if (g_guest_arena != NULL &&
        g_heap_max >= (4ull << 20) &&
        aligned_sz <= (size_t)(g_heap_max / 2ull) &&
        aligned_sz <= g_guest_arena_size &&
        (GUEST_LO + (uint64_t)(g_guest_arena_size - aligned_sz)) >= HEAP_BASE) {
        *out_from_arena = true;
        return g_guest_arena + g_guest_arena_size - aligned_sz;
    }
    return (uint8_t *)wiiu_mem2_alloc(ulen, 64);
}

static Elf64Sym read_sym(const Module *m, uint64_t idx) {
    uint64_t a = m->symtab + idx * 24ull;
    Elf64Sym s;
    s.name  = g_ld32(a + 0);
    s.info  = g_ld8(a + 4);
    s.other = g_ld8(a + 5);
    s.shndx = g_ld16(a + 6);
    s.value = g_ld64(a + 8);
    s.size  = g_ld64(a + 16);
    return s;
}

static Elf64Rela read_rela(uint64_t base_addr, uint64_t idx) {
    uint64_t a = base_addr + idx * 24ull;
    Elf64Rela r;
    r.off    = g_ld64(a + 0);
    r.info   = g_ld64(a + 8);
    r.addend = (int64_t)g_ld64(a + 16);
    return r;
}

static const char *sym_name(const Module *m, uint32_t name_off) {
    return (const char *)g_cptr(m->strtab + (uint64_t)name_off);
}

static void load_nso(Module *m, const char *path, uint64_t base, uint64_t slot_limit) {
    FILE *f = fopen(path, "rb");
    if (!f) FATAL("cannot open NSO0 module: %s", path);
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); FATAL("cannot seek NSO0 module: %s", path); }
    long fsz_l = ftell(f);
    if (fsz_l < 0x100) { fclose(f); FATAL("truncated NSO0 module: %s", path); }
    size_t len = (size_t)fsz_l;
    fseek(f, 0, SEEK_SET);

    uint8_t nso_hdr[0x100];
    if (fread(nso_hdr, 1, sizeof(nso_hdr), f) != sizeof(nso_hdr) || memcmp(nso_hdr, "NSO0", 4) != 0) {
        fclose(f);
        FATAL("cannot load NSO0 module: %s", path);
    }

    uint32_t flags = le_ld32(nso_hdr + 0x0C);
    uint32_t seg_file[3], seg_mem[3], seg_size[3], seg_csize[3];
    for (int i = 0; i < 3; i++) {
        seg_file[i]  = le_ld32(nso_hdr + 0x10 + (size_t)i * 0x10 + 0);
        seg_mem[i]   = le_ld32(nso_hdr + 0x10 + (size_t)i * 0x10 + 4);
        seg_size[i]  = le_ld32(nso_hdr + 0x10 + (size_t)i * 0x10 + 8);
        seg_csize[i] = le_ld32(nso_hdr + 0x60 + (size_t)i * 4);
    }
    uint32_t bss = le_ld32(nso_hdr + 0x3C);

    // Log 32-byte build ID (at nso_hdr + 0x40)
    char bid[65];
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        uint8_t b = nso_hdr[0x40 + i];
        bid[i * 2]     = hex[b >> 4];
        bid[i * 2 + 1] = hex[b & 0xF];
    }
    bid[64] = '\0';

    uint64_t size = ((uint64_t)seg_mem[2] + (uint64_t)seg_size[2] + (uint64_t)bss + 0x3FFFull) & ~0x3FFFull;
    if (size > slot_limit) {
        fclose(f);
        FATAL("%s size 0x%llx exceeds slot limit 0x%llx", m->name,
              (unsigned long long)size, (unsigned long long)slot_limit);
    }
    bool skip_text = (base + (uint64_t)seg_mem[0] < GUEST_LO);
    uint64_t mapped_lo = (base < GUEST_LO) ? GUEST_LO : base;
    if (skip_text && base + (uint64_t)seg_mem[1] < GUEST_LO) {
        fclose(f);
        FATAL("%s .rodata at 0x%llx is below GUEST_LO 0x%llx", m->name,
              (unsigned long long)(base + (uint64_t)seg_mem[1]), (unsigned long long)GUEST_LO);
    }
    if (base + size < mapped_lo || (base + size - GUEST_LO) > g_guest_arena_size) {
        fclose(f);
        FATAL("%s at 0x%llx..0x%llx outside guest arena (0x%zx)", m->name,
              (unsigned long long)base, (unsigned long long)(base + size), g_guest_arena_size);
    }

    // If .text is below GUEST_LO (reclaimed main .text), seek directly to seg 0 and read ONLY
    // the first <= 4 KiB to partially decompress MOD0 — skipping ~17.6 MiB of dead .text SD I/O!
    uint32_t mod0_off = 0, magic = 0;
    int32_t  dyn_rel = 0;
    bool     have_mod0 = false;
    if (skip_text && seg_size[0] >= 16) {
        uint8_t hdr[256];
        size_t want = seg_size[0] < sizeof(hdr) ? seg_size[0] : sizeof(hdr);
        int got = 0;
        if (flags & 1u) {
            if ((size_t)seg_file[0] + (size_t)seg_csize[0] > len) {
                fclose(f);
                FATAL("%s seg 0 truncated compressed data", m->name);
            }
            uint8_t head_buf[4096];
            size_t head_sz = (seg_csize[0] < sizeof(head_buf)) ? (size_t)seg_csize[0] : sizeof(head_buf);
            if (fseek(f, (long)seg_file[0], SEEK_SET) != 0 || fread(head_buf, 1, head_sz, f) != head_sz) {
                fclose(f);
                FATAL("%s seg 0 head read failed", m->name);
            }
            int target = want < 64 ? (int)want : 64;
            got = LZ4_decompress_safe_partial((const char *)head_buf, (char *)hdr,
                                              (int)head_sz, target, (int)sizeof(hdr));
        } else {
            if ((size_t)seg_file[0] + want > len) {
                fclose(f);
                FATAL("%s seg 0 truncated raw data", m->name);
            }
            if (fseek(f, (long)seg_file[0], SEEK_SET) != 0 || fread(hdr, 1, want, f) != want) {
                fclose(f);
                FATAL("%s seg 0 raw head read failed", m->name);
            }
            got = (int)want;
        }
        if (got < 16) {
            fclose(f);
            FATAL("%s: partial text decompress failed (%d)", m->name, got);
        }
        mod0_off = le_ld32(hdr + 4);
        if ((uint64_t)mod0_off + 8ull <= (uint64_t)got) {
            magic   = le_ld32(hdr + mod0_off);
            dyn_rel = (int32_t)le_ld32(hdr + mod0_off + 4);
            have_mod0 = true;
        }
    }

    g_zero(mapped_lo, (size_t)(base + size - mapped_lo));

    bool raw_from_arena = false;
    for (int i = 0; i < 3; i++) {
        if (seg_size[i] == 0) continue;
        if (i == 0 && skip_text) {
            LOG("[loader] %-5s skipping .text seg 0 (0x%08llx..0x%08llx, %llu.%02llu MiB reclaimed, %llu.%02llu MiB SD read skipped)\n",
                m->name, (unsigned long long)(base + (uint64_t)seg_mem[0]),
                (unsigned long long)(base + (uint64_t)seg_mem[0] + (uint64_t)seg_size[0]),
                (unsigned long long)((uint64_t)seg_size[0] >> 20),
                (unsigned long long)((((uint64_t)seg_size[0] & 0xFFFFFull) * 100ull) >> 20),
                (unsigned long long)((uint64_t)seg_csize[0] >> 20),
                (unsigned long long)((((uint64_t)seg_csize[0] & 0xFFFFFull) * 100ull) >> 20));
            continue;
        }
        if ((uint64_t)seg_mem[i] + (uint64_t)seg_size[i] > size) {
            fclose(f);
            FATAL("%s seg %d overflows image size", m->name, i);
        }
        uint8_t *dst = (uint8_t *)g_ptr(base + (uint64_t)seg_mem[i]);
        if (flags & (1u << i)) {
            if ((size_t)seg_file[i] + (size_t)seg_csize[i] > len) {
                fclose(f);
                FATAL("%s seg %d truncated compressed data", m->name, i);
            }
            bool seg_from_arena = false;
            uint8_t *cbuf = alloc_nso_stage((size_t)seg_csize[i], &seg_from_arena);
            if (!cbuf) {
                fclose(f);
                FATAL("%s seg %d OOM staging %u bytes", m->name, i, seg_csize[i]);
            }
            if (seg_from_arena) raw_from_arena = true;
            if (fseek(f, (long)seg_file[i], SEEK_SET) != 0 ||
                fread(cbuf, 1, (size_t)seg_csize[i], f) != (size_t)seg_csize[i]) {
                free_nso_buf(cbuf, (size_t)seg_csize[i], seg_from_arena);
                fclose(f);
                FATAL("%s seg %d read failed", m->name, i);
            }
            int got = LZ4_decompress_safe((const char *)cbuf, (char *)dst,
                                          (int)seg_csize[i], (int)seg_size[i]);
            free_nso_buf(cbuf, (size_t)seg_csize[i], seg_from_arena);
            if (got != (int)seg_size[i]) {
                fclose(f);
                FATAL("LZ4_decompress_safe %s seg %d failed: got %d != %u", m->name, i, got, seg_size[i]);
            }
        } else {
            if ((size_t)seg_file[i] + (size_t)seg_size[i] > len) {
                fclose(f);
                FATAL("%s seg %d truncated raw data", m->name, i);
            }
            if (fseek(f, (long)seg_file[i], SEEK_SET) != 0 ||
                fread(dst, 1, (size_t)seg_size[i], f) != (size_t)seg_size[i]) {
                fclose(f);
                FATAL("%s seg %d raw read failed", m->name, i);
            }
        }
    }
    fclose(f);

    m->base      = base;
    m->size      = size;
    m->text_off  = seg_mem[0];
    m->text_size = seg_size[0];
    m->ro_off    = seg_mem[1];
    m->ro_size   = seg_size[1];
    m->data_off  = seg_mem[2];
    m->data_size = (uint64_t)seg_size[2] + (uint64_t)bss;

    // Parse MOD0 header (endian-safe via g_ld32 or pre-extracted partial text header)
    if (!have_mod0) {
        if (!skip_text) mod0_off = g_ld32(base + 4);
        uint64_t mod_addr = base + (uint64_t)mod0_off;
        if (mod_addr < GUEST_LO) {
            FATAL("%s: MOD0 at 0x%llx below GUEST_LO", m->name, (unsigned long long)mod_addr);
        }
        magic   = g_ld32(mod_addr);
        dyn_rel = (int32_t)g_ld32(mod_addr + 4);
    }
    uint64_t mod = base + (uint64_t)mod0_off;
    if (magic != 0x30444F4Du) {  // "MOD0" in little-endian
        FATAL("%s: bad MOD0 magic 0x%08x at 0x%llx", m->name, magic, (unsigned long long)mod);
    }
    m->dynamic = (uint64_t)((int64_t)mod + (int64_t)dyn_rel);

    ptrdiff_t mod_idx = m - g_modules;
    if (mod_idx >= 0 && mod_idx < MAX_MODULES) g_mod_hash[mod_idx] = 0;

    for (uint64_t dp = m->dynamic; ; dp += 16) {
        uint64_t tag = g_ld64(dp);
        uint64_t val = g_ld64(dp + 8);
        if (tag == DT_NULL) break;
        switch (tag) {
        case DT_SYMTAB:       m->symtab        = base + val; break;
        case DT_STRTAB:       m->strtab        = base + val; break;
        case DT_HASH:
            if (mod_idx >= 0 && mod_idx < MAX_MODULES) g_mod_hash[mod_idx] = base + val;
            m->nsyms = g_ld32(base + val + 4);
            break;
        case DT_INIT:         m->init          = base + val; break;
        case DT_FINI:         m->fini          = base + val; break;
        case DT_INIT_ARRAY:   m->init_array    = base + val; break;
        case DT_INIT_ARRAYSZ: m->init_array_sz = val; break;
        case DT_FINI_ARRAY:   m->fini_array    = base + val; break;
        case DT_FINI_ARRAYSZ: m->fini_array_sz = val; break;
        default: break;
        }
    }

    LOG("[loader] %-5s base=0x%08llx size=0x%07llx (text=0x%llx ro=0x%llx data+bss=0x%llx) syms=%llu%s\n",
        m->name, (unsigned long long)base, (unsigned long long)size,
        (unsigned long long)m->text_size, (unsigned long long)m->ro_size,
        (unsigned long long)m->data_size, (unsigned long long)m->nsyms,
        raw_from_arena ? " [arena-tail]" : "");
    LOG("[loader] %-5s build_id=%s\n", m->name, bid);
}

static uint32_t elf_hash(const char *name) {
    uint32_t h = 0;
    const unsigned char *p = (const unsigned char *)name;
    while (*p) {
        h = (h << 4) + (uint32_t)(*p++);
        uint32_t g = h & 0xF0000000u;
        if (g) h ^= g >> 24;
        h &= ~g;
    }
    return h;
}

uint64_t loader_find_symbol(const char *name) {
    if (!name) return 0;
    uint32_t hv = elf_hash(name);
    for (int mi = 0; mi < g_nmodules; mi++) {
        const Module *m = &g_modules[mi];
        if (!m->symtab || !m->strtab) continue;
        uint64_t htab = g_mod_hash[mi];
        if (htab != 0) {
            uint32_t nbuckets = g_ld32(htab + 0ull);
            uint32_t nchains  = g_ld32(htab + 4ull);
            if (nbuckets > 0u && nchains > 0u) {
                uint64_t buckets = htab + 8ull;
                uint64_t chains  = buckets + (uint64_t)nbuckets * 4ull;
                uint32_t idx = g_ld32(buckets + (uint64_t)(hv % nbuckets) * 4ull);
                uint32_t steps = 0;
                while (idx != 0u && idx < nchains && steps < nchains) {
                    Elf64Sym s = read_sym(m, idx);
                    if (s.shndx != 0 && strcmp(sym_name(m, s.name), name) == 0) {
                        return m->base + s.value;
                    }
                    idx = g_ld32(chains + (uint64_t)idx * 4ull);
                    steps++;
                }
                continue;
            }
        }
        for (uint64_t i = 1; i < m->nsyms; i++) {
            Elf64Sym s = read_sym(m, i);
            if (s.shndx != 0 && strcmp(sym_name(m, s.name), name) == 0) {
                return m->base + s.value;
            }
        }
    }
    return 0;
}

const char *loader_symbol_at(uint64_t addr, uint64_t *offset) {
    const char *best = NULL;
    uint64_t best_addr = 0;
    for (int mi = 0; mi < g_nmodules; mi++) {
        const Module *m = &g_modules[mi];
        if (addr < m->base || addr >= m->base + m->size) continue;
        if (!m->symtab || !m->strtab) continue;
        for (uint64_t i = 1; i < m->nsyms; i++) {
            Elf64Sym s = read_sym(m, i);
            uint64_t a = m->base + s.value;
            if (s.shndx != 0 && (s.info & 0xFu) == 2u && a <= addr && a > best_addr) {
                best = sym_name(m, s.name);
                best_addr = a;
            }
        }
    }
    if (offset) *offset = best ? (addr - best_addr) : 0;
    return best;
}

static uint64_t resolve_sym(const Module *m, uint32_t symidx, int *out_hle_kind) {
    Elf64Sym s = read_sym(m, symidx);
    const char *name = sym_name(m, s.name);
    // Host HLE implementation wins over guest SDK / weak symbols
    if (s.shndx != 0) {
        if (out_hle_kind) *out_hle_kind = 0;
        return m->base + s.value;
    }
    HostFn impl = hle_lookup_impl(name);
    if (impl) {
        if (out_hle_kind) *out_hle_kind = 1;
        return hle_register(name, impl);
    }
    uint64_t a = loader_find_symbol(name);
    if (a) {
        if (out_hle_kind) *out_hle_kind = 0;
        return a;
    }
    if ((s.info >> 4) == 2u) {
        if (out_hle_kind) *out_hle_kind = 0;
        return 0;  // STB_WEAK undefined -> NULL
    }
    if (out_hle_kind) *out_hle_kind = 2;
    return hle_register(name, NULL);    // bind to logging HLE stub
}

static void relocate_module(Module *m) {
    uint64_t rela = 0, relasz = 0, jmprel = 0, pltsz = 0;
    for (uint64_t dp = m->dynamic; ; dp += 16) {
        uint64_t tag = g_ld64(dp);
        uint64_t val = g_ld64(dp + 8);
        if (tag == DT_NULL) break;
        if (tag == DT_RELA)     rela   = m->base + val;
        if (tag == DT_RELASZ)   relasz = val;
        if (tag == DT_JMPREL)   jmprel = m->base + val;
        if (tag == DT_PLTRELSZ) pltsz  = val;
    }

    int unresolved = 0;
    int hle_bound = 0;
    for (int pass = 0; pass < 2; pass++) {
        uint64_t rbase = pass ? jmprel : rela;
        uint64_t n     = (pass ? pltsz : relasz) / 24ull;
        if (!rbase || !n) continue;
        for (uint64_t i = 0; i < n; i++) {
            Elf64Rela r = read_rela(rbase, i);
            uint64_t where = m->base + r.off;
            uint32_t type  = (uint32_t)(r.info & 0xFFFFFFFFull);
            uint32_t si    = (uint32_t)(r.info >> 32);
            switch (type) {
            case R_AARCH64_RELATIVE:
                g_st64(where, (uint64_t)((int64_t)m->base + r.addend));
                break;
            case R_AARCH64_ABS64:
            case R_AARCH64_GLOB_DAT:
            case R_AARCH64_JUMP_SLOT: {
                int hle_kind = 0;
                uint64_t target = resolve_sym(m, si, &hle_kind);
                g_st64(where, target ? (uint64_t)((int64_t)target + r.addend) : 0ull);
                if (hle_kind == 1) hle_bound++;
                else if (hle_kind == 2) unresolved++;
                break;
            }
            default:
                FATAL("%s: unsupported AArch64 relocation type %u at 0x%llx",
                      m->name, type, (unsigned long long)where);
            }
        }
    }
    LOG("[loader] relocated %-5s (%d HLE imports, %d host stubs)\n", m->name, hle_bound, unresolved);
}

// ============================================================================
// ACNH v1.0.0 Heap Budget Table Patch (MAIN_BASE + 0x029D4DE0)
// ============================================================================

static void apply_mem_cfg_overrides(uint64_t budgets[6]) {
    static const char *const cfg_paths[] = {
        "/vol/external01/acnh_mem.cfg",
        "acnh_mem.cfg",
    };
    static const char *const keys[6] = {
        "cSys", "cGfx", "cRes", "cSnd", "cScene", "cOthers"
    };
    FILE *f = NULL;
    const char *used_path = NULL;
    for (size_t i = 0; i < sizeof(cfg_paths) / sizeof(cfg_paths[0]); i++) {
        f = fopen(cfg_paths[i], "r");
        if (f) { used_path = cfg_paths[i]; break; }
    }
    if (!f) return;

    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = line;
        while (*k == ' ' || *k == '\t') k++;
        char *v = eq + 1;
        unsigned long mb = strtoul(v, NULL, 0);
        if (mb == 0 || mb > 480) continue;
        for (int i = 0; i < 6; i++) {
            if (strncmp(k, keys[i], strlen(keys[i])) == 0) {
                budgets[i] = (uint64_t)mb << 20;
            }
        }
    }
    fclose(f);
    LOG("[loader] applied heap budget overrides from %s\n", used_path);
}

// Retail Wii U (~864 MiB MEM2, heap_max ~660-664 MiB) vs Cemu/devkit (heap_max >= 750 MiB).
// Keeps generous Cemu margins untouched while applying watermark-backed trims on retail hardware
// so cOthers / AppStaticHeap never starves on 850-864 MiB consoles.
static inline bool is_retail_mem_mode(void) {
    return g_heap_max < (750ull << 20);
}

static void patch_acnh_v100_heap_budgets(const Module *main_mod) {
    if (!main_mod) return;
    uint64_t off = ACNH_V100_HEAP_BUDGET_OFF;
    if (off + 48ull > main_mod->size) {
        LOG("[loader] main too small for v1.0.0 budget table (size=0x%llx)\n",
            (unsigned long long)main_mod->size);
        return;
    }

    static const uint64_t expected_v100[6] = {
        0x0C0DF000ull,  // cSys    (~192.9 MiB)
        0x0A000000ull,  // cGfx    (160 MiB)
        0x042271F8ull,  // cRes    (~66.2 MiB)
        0x08100000ull,  // cSnd    (129 MiB)
        0x22C00000ull,  // cScene  (556 MiB)
        0x607B2000ull,  // cOthers (~1543.7 MiB)
    };
    uint64_t tbl = main_mod->base + off;
    bool matches = true;
    for (int i = 0; i < 6; i++) {
        if (g_ld64(tbl + (uint64_t)i * 8ull) != expected_v100[i]) {
            matches = false;
            break;
        }
    }
    if (!matches) {
        LOG("[loader] note: main+0x%llx does not match ACNH v1.0.0 vanilla budget table; skipping patch\n",
            (unsigned long long)off);
        return;
    }

    const bool retail = is_retail_mem_mode();
    // Reserve headroom for compact malloc arena (6M Cemu / 4M retail) + sead::SystemManagers (~5.86M measured [wm]):
    //   - Cemu (heap_max=786M): max_total=778M (preserves generous Cemu budgets)
    //   - Retail 864M (heap_max=664M): 4M malloc + 6M SystemManagers -> max_total=654M -> cOthers=307M (AppStatic=306.75M)
    //   - Aroma  850M (heap_max=660M): 4M malloc + 6M SystemManagers -> max_total=650M -> cOthers=303M (AppStatic=302.75M)
    const uint64_t root_overhead = retail ? (10ull << 20) : (8ull << 20);
    uint64_t max_total = (g_heap_max > root_overhead) ? (g_heap_max - root_overhead) : g_heap_max;

    uint64_t budgets[6];
    if (retail) {
        // Watermark-backed retail Wii U budgets (728 MiB arena -> 676M heap_max -> 666M max_total; fixed5 = 352 MiB):
        //   cSys   95M (-22M: measured retail peak 94.75M -> 94.50M w/ offline enl trims -> 509K free)
        //   cGfx   59M (-43M: DynTex pool0=23.5M + work=512K for cCharaMake 3D preview + icons -> 1.0M free)
        //   cRes   65M (ResMgr_Static 25.25M + ResMgr_CompWeak 39.75M incl. 12.25M CharAnimArena)
        //   cSnd   19M (full Cemu audio budget: ForXLinkAsset 16M + SoundResource 18.7M)
        //   cScene 114M (+6M for ALL 20 beach actors + 10 flower species + 4 tents + 13.50M UIStageHeap -> 127.5M combined)
        //   cOthers: remainder of max_total (314M on 728M retail/Aroma; AppStaticHeap holds 20.625M ResUnitMgr + 31.75M StaticResUnitMgr + 4.75M XLink!)
        const uint64_t fixed5 = (95ull + 59ull + 65ull + 19ull + 114ull) << 20;
        budgets[0] = 95ull  << 20;
        budgets[1] = 59ull  << 20;
        budgets[2] = 65ull  << 20;
        budgets[3] = 19ull  << 20;
        budgets[4] = 114ull << 20;
        budgets[5] = (max_total > fixed5) ? (max_total - fixed5) : (314ull << 20);
    } else {
        // Generous Cemu / 2 GiB devkit defaults (sum = 778 MiB inside 786 MiB heap_max):
        budgets[0] = 117ull << 20;  // cSys
        budgets[1] = 92ull  << 20;  // cGfx (still +33M over retail 59M)
        budgets[2] = 68ull  << 20;  // cRes
        budgets[3] = 19ull  << 20;  // cSnd
        budgets[4] = 122ull << 20;  // cScene
        budgets[5] = 360ull << 20;  // cOthers (+10M so non-retail MsgHeap 17M + WideRoadSearch + PlayReportMgr fit cleanly)
    }
    apply_mem_cfg_overrides(budgets);

    uint64_t total = 0;
    for (int i = 0; i < 6; i++) total += budgets[i];
    if (total > max_total && max_total > 0) {
        // Absorb any residual shortfall (e.g. from custom acnh_mem.cfg) out of cOthers down to floor first.
        uint64_t shortfall = total - max_total;
        const uint64_t cothers_floor = retail ? (294ull << 20) : (256ull << 20);
        if (budgets[5] > cothers_floor) {
            uint64_t avail = budgets[5] - cothers_floor;
            uint64_t cut = (shortfall < avail) ? shortfall : avail;
            cut = (cut + ((1ull << 20) - 1ull)) & ~((1ull << 20) - 1ull);
            if (cut > avail) cut = avail;
            budgets[5] -= cut;
            total -= cut;
        }
        if (total > max_total) {
            for (int i = 0; i < 6; i++) {
                budgets[i] = ((budgets[i] >> 20) * (max_total >> 20) / (total >> 20)) << 20;
            }
            total = 0;
            for (int i = 0; i < 6; i++) total += budgets[i];
        }
    }

    for (int i = 0; i < 6; i++) {
        g_st64(tbl + (uint64_t)i * 8ull, budgets[i]);
    }
    extern uint64_t g_patched_cothers_bytes;
    g_patched_cothers_bytes = budgets[5];
    // Also patch the 3 ResUnitMgr resource-pool sizes at 0x039d4e10[0..2] (allocated from AppStaticHeap):
    //   Cemu:   [24.5, 50.0, 0.5] MiB (generous margins)
    //   Retail: [28.375, 31.75, 0.375] MiB (W27: +7.75M ResUnitMgr + 0.25M UIIconResMgr funded by 736M arena (+8M cOthers=322M) + ForXLinkAsset CompWeak leak fix -> 0 non-sound OOMs!)
    uint64_t res_tbl = tbl + 48ull;
    if (g_ld64(res_tbl + 0) == 0x46000000ull &&
        g_ld64(res_tbl + 8) == 0x0b400000ull &&
        g_ld64(res_tbl + 16) == 0x00d00000ull) {
        if (retail) {
            g_st64(res_tbl + 0,  (28ull << 20) + (256ull << 10));
            g_st64(res_tbl + 8,  (31ull << 20) + (768ull << 10));
            g_st64(res_tbl + 16, 512ull << 10);
            LOG("[loader] patched ACNH v1.0.0 resource pool table (retail) at 0x%08llx: [28.25, 31.75, 0.50] MiB\n",
                (unsigned long long)res_tbl);
        } else {
            g_st64(res_tbl + 0,  (24ull << 20) + (512ull << 10));
            g_st64(res_tbl + 8,  50ull << 20);
            g_st64(res_tbl + 16, 512ull << 10);
            LOG("[loader] patched ACNH v1.0.0 resource pool table at 0x%08llx: [24.5, 50.0, 0.5] MiB\n",
                (unsigned long long)res_tbl);
        }
    }
    LOG("[loader] patched ACNH v1.0.0 heap budgets (%s) at 0x%08llx (total %llu MiB / %llu MiB heap): "
        "cSys=%llu cGfx=%llu cRes=%llu cSnd=%llu cScene=%llu cOthers=%llu MiB\n",
        retail ? "retail-adaptive" : "cemu",
        (unsigned long long)tbl,
        (unsigned long long)(total >> 20), (unsigned long long)(g_heap_max >> 20),
        (unsigned long long)(budgets[0] >> 20), (unsigned long long)(budgets[1] >> 20),
        (unsigned long long)(budgets[2] >> 20), (unsigned long long)(budgets[3] >> 20),
        (unsigned long long)(budgets[4] >> 20), (unsigned long long)(budgets[5] >> 20));
}

// Direct-stack override for nn::os::detail::ThreadManager::CreateAliasStackUnsafe / DestroyAliasStackUnsafe:
// Worker threads already have heap-allocated 4 KiB-aligned stacks; running directly on original_stack
// eliminates duplicate 24 MiB stack alias copies and prevents random ASLR fragmentation across 60+ threads.
static void hle_create_alias_stack_direct(Cpu *c) {
    uint64_t t = c->x[1];
    if (t >= GUEST_LO && t + 0x60 <= GUEST_HI) {
        g_st8(t + 0x41, 0u);               // stack_is_aliased = false
        g_st64(t + 0x50, g_ld64(t + 0x48)); // current_stack = original_stack
    }
    c->x[0] = 1u;  // return true
}

static void hle_destroy_alias_stack_direct(Cpu *c) {
    uint64_t t = c->x[1];
    if (t >= GUEST_LO && t + 0x60 <= GUEST_HI) {
        g_st8(t + 0x41, 0u);
        g_st64(t + 0x50, g_ld64(t + 0x48));
    }
}

// Compact nninitStartup (replaces 0x01002510 -> 0x02c710a0): shrinks C malloc arena from 32 MiB -> 6 MiB (4 MiB retail),
// reclaiming +26..28 MiB directly into sead::SystemManagers root heap without growing GUEST_SIZE!
static void hle_nninitStartup_compact(Cpu *c) {
    const uint64_t malloc_sz = is_retail_mem_mode() ? (4ull << 20) : (6ull << 20); // 2 MiB aligned; ACNH uses sead::Heap for 99.9%
    uint64_t saved_sp = c->sp;
    c->sp -= 0x60ull;
    uint64_t info_ga = c->sp + 0x08ull;
    uint64_t addr_ga = c->sp + 0x48ull;
    g_zero(info_ga, 0x48u);

    // 1. nn::os::QueryMemoryInfo(&info)
    c->x[0] = info_ga;
    guest_call(c, 0x03211450ull);
    uint64_t total_avail = g_ld64(info_ga + 0);
    uint64_t total_used  = g_ld64(info_ga + 8);
    uint64_t heap_sz     = (total_avail - total_used) & ~0x1FFFFFull;

    // 2. nn::os::SetMemoryHeapSize(heap_sz)
    c->x[0] = heap_sz;
    guest_call(c, 0x03211460ull);

    // 3. Store >4 GiB flag at *(uint8_t*)g_ld64(0x0431d1f0) (matches 0x02c710cc..0x02c710e8)
    uint64_t flag_ptr = g_ld64(0x0431d1f0ull);
    if (flag_ptr >= GUEST_LO && flag_ptr < GUEST_HI) {
        g_st8(flag_ptr, (heap_sz > 0x100000000ull) ? 1u : 0u);
    }

    // 4. nn::os::AllocateMemoryBlock(&addr, 12 MiB) + InitializeAllocator(addr, 12 MiB)
    c->x[0] = addr_ga;
    c->x[1] = malloc_sz;
    guest_call(c, 0x03210550ull);
    uint64_t blk_addr = g_ld64(addr_ga);
    LOG("[loader] nninitStartup compact: heap=%llu MiB, malloc_arena=%llu MiB @ 0x%08llx (+20 MiB to sead)\n",
        (unsigned long long)(heap_sz >> 20), (unsigned long long)(malloc_sz >> 20),
        (unsigned long long)blk_addr);
    c->x[0] = blk_addr;
    c->x[1] = malloc_sz;
    guest_call(c, 0x028f9bf0ull);

    c->sp = saved_sp;
}

// Native C Yaz0 streaming decompressor matching sead::SZSDecompressor::streamDecomp (0x0299b4a0).
// Accelerates both genuine Yaz0 and WLZ4-backed 0xFF literal frames by ~50-100x on Wii U & Cemu.
static int32_t native_szs_stream_decomp(uint64_t ctx_ga, uint64_t src_ga, uint32_t len) {
    uint64_t destp_ga  = g_ld64(ctx_ga + 0x00);
    int32_t  destCount = (int32_t)g_ld32(ctx_ga + 0x08);
    int32_t  forceCnt  = (int32_t)g_ld32(ctx_ga + 0x0c);
    uint8_t  flagMask  = g_ld8(ctx_ga + 0x10);
    uint8_t  flags     = g_ld8(ctx_ga + 0x11);
    uint8_t  packHigh  = g_ld8(ctx_ga + 0x12);
    int32_t  step      = (int32_t)g_ld32(ctx_ga + 0x14);
    uint16_t lzOffset  = g_ld16(ctx_ga + 0x18);
    uint8_t  hdrSize   = g_ld8(ctx_ga + 0x1a);

    const uint8_t *src = (const uint8_t *)g_cptr(src_ga);
    uint8_t       *dst = (uint8_t *)g_ptr(destp_ga);

    while (hdrSize > 0 && len > 0) {
        uint8_t b = *src++;
        len--;
        hdrSize--;
        if (hdrSize == 15) { if (b != 'Y') { g_st8(ctx_ga + 0x1a, hdrSize); return -1; } }
        else if (hdrSize == 14) { if (b != 'a') { g_st8(ctx_ga + 0x1a, hdrSize); return -1; } }
        else if (hdrSize == 13) { if (b != 'z') { g_st8(ctx_ga + 0x1a, hdrSize); return -1; } }
        else if (hdrSize == 12) { if (b != '0') { g_st8(ctx_ga + 0x1a, hdrSize); return -1; } }
        else if (hdrSize >= 8 && hdrSize <= 11) {
            uint32_t sh = (uint32_t)(hdrSize - 8u) * 8u;
            destCount = (int32_t)((uint32_t)destCount | ((uint32_t)b << sh));
        }
        if (hdrSize == 0) {
            if (forceCnt > 0 && forceCnt < destCount) destCount = forceCnt;
            break;
        }
    }

    int32_t err = 0;
    if (hdrSize == 0) {
        while (destCount > 0 && len > 0) {
            if (step == 1) {
                uint8_t b2 = *src++;
                len--;
                lzOffset = (uint16_t)((((uint32_t)(packHigh & 0x0Fu) << 8) | b2) + 1u);
                uint32_t n = (uint32_t)(packHigh >> 4);
                if (n == 0) {
                    step = 2;
                    continue;
                }
                uint32_t cnt = n + 2u;
                if ((int32_t)cnt > destCount) {
                    if (forceCnt == 0) { err = -2; break; }
                    cnt = (uint32_t)destCount;
                }
                const uint8_t *ref = dst - lzOffset;
                for (uint32_t i = 0; i < cnt; i++) dst[i] = ref[i];
                dst += cnt;
                destCount -= (int32_t)cnt;
                step = 0;
            } else if (step == 2) {
                uint8_t b3 = *src++;
                len--;
                uint32_t cnt = (uint32_t)b3 + 0x12u;
                if ((int32_t)cnt > destCount) {
                    if (forceCnt == 0) { err = -2; break; }
                    cnt = (uint32_t)destCount;
                }
                const uint8_t *ref = dst - lzOffset;
                for (uint32_t i = 0; i < cnt; i++) dst[i] = ref[i];
                dst += cnt;
                destCount -= (int32_t)cnt;
                step = 0;
            } else {
                if (flagMask == 0) {
                    // Bulk fast path for 0xFF raw-literal runs (WLZ4-wrapped .szs archives)
                    while (len >= 9 && destCount >= 8 && src[0] == 0xFFu) {
                        memcpy(dst, src + 1, 8);
                        dst += 8;
                        src += 9;
                        len -= 9;
                        destCount -= 8;
                    }
                    if (destCount == 0 || len == 0) break;
                    flags = *src++;
                    len--;
                    flagMask = 0x80u;
                    if (len == 0) break;
                }
                if (flags & flagMask) {
                    *dst++ = *src++;
                    len--;
                    destCount--;
                } else {
                    packHigh = *src++;
                    len--;
                    step = 1;
                }
                flagMask >>= 1;
            }
        }
    }

    uint64_t new_destp = destp_ga + (uint64_t)(dst - (uint8_t *)g_ptr(destp_ga));
    g_st64(ctx_ga + 0x00, new_destp);
    g_st32(ctx_ga + 0x08, (uint32_t)destCount);
    g_st8(ctx_ga + 0x10, flagMask);
    g_st8(ctx_ga + 0x11, flags);
    g_st8(ctx_ga + 0x12, packHigh);
    g_st32(ctx_ga + 0x14, (uint32_t)step);
    g_st16(ctx_ga + 0x18, lzOffset);
    g_st8(ctx_ga + 0x1a, hdrSize);
    return err ? err : destCount;
}

// Native override for sead::SZSDecompressor::decompFunc_ (0x02998600, invoked via delegate rt_blr)
static void hle_szs_decomp_func(Cpu *c) {
    uint64_t self = c->x[0];
    uint32_t msg  = (uint32_t)c->x[1];
    if ((int32_t)g_ld32(self + 0x198) < 0) return;

    uint64_t buf_base = g_ld64(self + 0x188);
    uint32_t chunk_sz = g_ld32(self + 0x194);
    uint32_t total_sz = g_ld32(self + 0x190);
    uint32_t idx      = msg - 1u;
    uint64_t src_ga   = (idx & 1u) ? (buf_base + chunk_sz) : buf_base;
    uint32_t rem      = total_sz - chunk_sz * idx;
    uint32_t len      = (chunk_sz < rem) ? chunk_sz : rem;

    int32_t ret = native_szs_stream_decomp(self + 0x108, src_ga, len);
    if (ret < 0) {
        g_st32(self + 0x198, (uint32_t)ret);
    }
    if (ret <= 0) {
        c->x[0] = self + 0x128;
        guest_call(c, 0x029a2810ull);
    }
    c->x[0] = self + 0x158;
    guest_call(c, 0x029a2810ull);
}

// Native override for sead::SZSDecompressor::decomp (0x0299b890): x0=dst, w1=dst_size, x2=src
static void hle_szs_decomp_oneshot(Cpu *c) {
    uint64_t dst_ga   = c->x[0];
    uint32_t dst_size = (uint32_t)c->x[1];
    uint64_t src_ga   = c->x[2];
    const uint8_t *src = (const uint8_t *)g_cptr(src_ga);
    if (src[0] != 'Y' || src[1] != 'a' || src[2] != 'z' || src[3] != '0') {
        c->x[0] = (uint32_t)-1;
        return;
    }
    uint32_t uncomp = ((uint32_t)src[4] << 24) | ((uint32_t)src[5] << 16) |
                      ((uint32_t)src[6] << 8)  | (uint32_t)src[7];
    if (uncomp > dst_size) {
        c->x[0] = (uint32_t)-2;
        return;
    }
    uint8_t *dst = (uint8_t *)g_ptr(dst_ga);
    const uint8_t *p = src + 16;
    uint32_t rem = uncomp;
    while (rem > 0) {
        if (rem >= 8 && *p == 0xFFu) {
            memcpy(dst, p + 1, 8);
            dst += 8; p += 9; rem -= 8;
            continue;
        }
        uint8_t flags = *p++;
        for (uint8_t mask = 0x80u; mask != 0 && rem > 0; mask >>= 1) {
            if (flags & mask) {
                *dst++ = *p++;
                rem--;
            } else {
                uint8_t b1 = *p++;
                uint8_t b2 = *p++;
                uint32_t dist = ((((uint32_t)(b1 & 0x0Fu)) << 8) | b2) + 1u;
                uint32_t cnt  = (uint32_t)(b1 >> 4);
                cnt = (cnt == 0) ? ((uint32_t)(*p++) + 0x12u) : (cnt + 2u);
                if (cnt > rem) cnt = rem;
                const uint8_t *ref = dst - dist;
                for (uint32_t i = 0; i < cnt; i++) dst[i] = ref[i];
                dst += cnt;
                rem -= cnt;
            }
        }
    }
    c->x[0] = uncomp;
}

// ============================================================================
// Native Big-Endian-safe nn::util::RelocationTable::Relocate / Unrelocate
// Replaces sdk 0x05048460 & 0x050485c0 (320,827 relocs in Park_UBER_All alone!)
// ============================================================================
static void native_rlt_apply(uint64_t rlt_ga, bool unrelocate) {
    if (rlt_ga < GUEST_LO || rlt_ga + 0x10ull > GUEST_HI) return;
    uint32_t pos     = g_ld32(rlt_ga + 4ull);
    int32_t  sec_cnt = (int32_t)g_ld32(rlt_ga + 8ull);
    uint64_t base_ga = rlt_ga - (uint64_t)pos;
    if (base_ga < GUEST_LO || base_ga + 0x18ull > GUEST_HI) return;

    if (sec_cnt >= 1) {
        uint64_t ent_tbl = rlt_ga + 0x10ull + (uint64_t)sec_cnt * 0x18ull;
        for (int32_t s = 0; s < sec_cnt; s++) {
            uint64_t sec_ga   = rlt_ga + 0x10ull + (uint64_t)s * 0x18ull;
            uint64_t sec_ptr  = g_ld64(sec_ga + 0x00ull);
            uint32_t sec_pos  = g_ld32(sec_ga + 0x08ull);
            int32_t  base_idx = (int32_t)g_ld32(sec_ga + 0x10ull);
            int32_t  ent_cnt  = (int32_t)g_ld32(sec_ga + 0x14ull);
            uint64_t sec_base = sec_ptr ? (sec_ptr - (uint64_t)sec_pos) : base_ga;
            if (unrelocate) g_st64(sec_ga + 0x00ull, 0ull);
            if (ent_cnt < 1) continue;

            for (int32_t e = base_idx; e < base_idx + ent_cnt; e++) {
                uint64_t ent_ga  = ent_tbl + (uint64_t)(int64_t)e * 8ull;
                uint32_t ent_pos = g_ld32(ent_ga + 0ull);
                uint16_t arr_cnt = g_ld16(ent_ga + 4ull);
                uint8_t  ptr_cnt = g_ld8(ent_ga + 6ull);
                uint8_t  pad_cnt = g_ld8(ent_ga + 7ull);
                if (arr_cnt == 0 || ptr_cnt == 0) continue;

                uint8_t *p = (uint8_t *)g_ptr(base_ga + (uint64_t)ent_pos);
                size_t pad_bytes = (size_t)pad_cnt * 8u;
                if (!unrelocate) {
                    for (uint32_t a = 0; a < arr_cnt; a++) {
                        for (uint32_t k = 0; k < ptr_cnt; k++, p += 8) {
                            uint64_t v = le_ld64(p);
                            if (v != 0) le_st64(p, v + sec_base);
                        }
                        p += pad_bytes;
                    }
                } else {
                    for (uint32_t a = 0; a < arr_cnt; a++) {
                        for (uint32_t k = 0; k < ptr_cnt; k++, p += 8) {
                            uint64_t v = le_ld64(p);
                            if (v != 0) le_st64(p, v - sec_base);
                        }
                        p += pad_bytes;
                    }
                }
            }
        }
    }
    uint16_t fl = g_ld16(base_ga + 0x14ull);
    g_st16(base_ga + 0x14ull, unrelocate ? (uint16_t)(fl & ~1u) : (uint16_t)(fl | 1u));
}

static void hle_rlt_relocate(Cpu *c)   { native_rlt_apply(c->x[0], false); }
static void hle_rlt_unrelocate(Cpu *c) { native_rlt_apply(c->x[0], true);  }

// ============================================================================
// O(N) Native C override for BFSHA ShaderArchive init (0x02b29570 -> 0x02b292b0)
// Eliminates 20,425,912 PLT memcmp(48B) calls on Park_UBER_All.Nin_NX_NVN.bfsha!
// ============================================================================
typedef struct {
    uint64_t k[6];  // {vs.code, vs.ctrl, fs.code, fs.ctrl, gs.code, gs.ctrl}
} BfshaVarKey;

static inline uint64_t bfsha_key_hash(const BfshaVarKey *key) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (int i = 0; i < 6; i++) {
        uint64_t x = key->k[i];
        x ^= x >> 30;
        x *= 0xbf58476d1ce4e5b9ull;
        x ^= x >> 27;
        h ^= x;
        h *= 0x100000001b3ull;
    }
    return h;
}

static inline void bfsha_extract_key(uint64_t var_ga, uint64_t bnsh_prog_off, BfshaVarKey *out) {
    uint64_t bnsh_var = g_ld64(var_ga + 0x20ull);
    uint64_t prog     = g_ld64(bnsh_var + bnsh_prog_off);
    uint64_t vs = g_ld64(prog + 0x08ull);
    uint64_t fs = g_ld64(prog + 0x28ull);
    uint64_t gs = g_ld64(prog + 0x20ull);
    out->k[0] = vs ? g_ld64(vs + 0x08ull) : 0ull;
    out->k[1] = vs ? g_ld64(vs + 0x10ull) : 0ull;
    out->k[2] = fs ? g_ld64(fs + 0x08ull) : 0ull;
    out->k[3] = fs ? g_ld64(fs + 0x10ull) : 0ull;
    out->k[4] = gs ? g_ld64(gs + 0x08ull) : 0ull;
    out->k[5] = gs ? g_ld64(gs + 0x10ull) : 0ull;
}

static void hle_bfsha_init_fast(Cpu *c) {
    uint64_t self      = c->x[0];
    uint64_t bfsha_raw = c->x[1];
    uint64_t heap      = c->x[2];
    uint64_t arg3      = c->x[3];

    g_st64(self + 0x20ull, bfsha_raw);
    c->x[0] = bfsha_raw;
    guest_call(c, 0x02952a80ull);
    uint64_t res_file    = c->x[0];
    uint64_t res_archive = g_ld64(res_file + 0x20ull);
    g_st64(self + 0x28ull, res_archive);

    uint64_t gfx_mgr = g_ld64(g_ld64(0x0430dda0ull));
    uint64_t device  = g_ld64(gfx_mgr + 0x30ull);
    c->x[0] = res_archive;
    c->x[1] = device;
    c->x[2] = 0;
    c->x[3] = 0;
    guest_call(c, 0x029525f0ull);

    res_archive = g_ld64(self + 0x28ull);
    uint16_t num_models = g_ld16(res_archive + 0x40ull);
    uint64_t bnsh_prog_off = g_ld64(g_ld64(0x04318ad0ull));

    for (uint32_t m = 0; m < num_models; m++) {
        uint64_t models_base = g_ld64(res_archive + 0x10ull);
        uint64_t model_ga    = models_base + (uint64_t)m * 0x100ull;
        uint16_t nvar        = g_ld16(model_ga + 0xe8ull);

        c->x[0] = 0x48ull; c->x[1] = heap; c->x[2] = 8ull;
        guest_call(c, 0x02967710ull);
        uint64_t holder = c->x[0];
        g_zero(holder, 0x48u);
        c->x[0] = holder;
        guest_call(c, 0x029a2460ull);

        c->x[0] = (uint64_t)nvar * 8ull; c->x[1] = heap; c->x[2] = 8ull;
        guest_call(c, 0x02967780ull);
        uint64_t prog_arr = c->x[0];
        g_st64(holder + 0x40ull, prog_arr);
        g_st64(model_ga + 0xc8ull, holder);

        c->x[0] = 0xecull; c->x[1] = heap; c->x[2] = 8ull;
        guest_call(c, 0x02967710ull);
        uint64_t cand = c->x[0];
        c->x[0] = cand;
        guest_call(c, 0x02ac83c0ull);

        if (nvar > 0) {
            uint64_t var_arr = g_ld64(model_ga + 0x88ull);
            uint32_t cap = 64u;
            while (cap < (uint32_t)nvar * 2u) cap <<= 1;
            uint32_t mask = cap - 1u;
            uint32_t *buckets = (uint32_t *)malloc(cap * sizeof(uint32_t));
            uint32_t *next    = (uint32_t *)malloc((size_t)nvar * sizeof(uint32_t));
            BfshaVarKey *keys = (BfshaVarKey *)malloc((size_t)nvar * sizeof(BfshaVarKey));
            if (buckets) memset(buckets, 0xFF, cap * sizeof(uint32_t));

            for (uint32_t v = 0; v < nvar; v++) {
                uint64_t var_ga = var_arr + (uint64_t)v * 0x40ull;
                g_st64(prog_arr + (uint64_t)v * 8ull, 0ull);

                BfshaVarKey cur;
                bfsha_extract_key(var_ga, bnsh_prog_off, &cur);
                if (keys) keys[v] = cur;

                uint64_t found_prog = 0;
                uint32_t b = (uint32_t)bfsha_key_hash(&cur) & mask;
                if (buckets && next && keys) {
                    for (uint32_t prev = buckets[b]; prev != 0xFFFFFFFFu; prev = next[prev]) {
                        if (memcmp(&keys[prev], &cur, sizeof(BfshaVarKey)) == 0) {
                            uint64_t prev_prog = g_ld64(prog_arr + (uint64_t)prev * 8ull);
                            uint64_t prev_var  = var_arr + (uint64_t)prev * 0x40ull;
                            c->x[0] = prev_prog;
                            c->x[1] = model_ga;
                            c->x[2] = prev_var;
                            c->x[3] = var_ga;
                            guest_call(c, 0x02ac8940ull);
                            if (c->x[0] & 1u) {
                                found_prog = prev_prog;
                                break;
                            }
                        }
                    }
                }

                if (found_prog) {
                    g_st64(prog_arr + (uint64_t)v * 8ull, found_prog);
                } else {
                    c->x[0] = cand;
                    c->x[1] = model_ga;
                    c->x[2] = var_ga;
                    guest_call(c, 0x02ac8430ull);
                    g_st64(prog_arr + (uint64_t)v * 8ull, cand);

                    if (buckets && next) {
                        next[v]    = buckets[b];
                        buckets[b] = v;
                    }

                    c->x[0] = 0xecull; c->x[1] = heap; c->x[2] = 8ull;
                    guest_call(c, 0x02967710ull);
                    cand = c->x[0];
                    c->x[0] = cand;
                    guest_call(c, 0x02ac83c0ull);

                    g_st32(self + 0x48ull, g_ld32(self + 0x48ull) + 1u);
                }
            }
            free(buckets);
            free(next);
            free(keys);
        }

        if (cand) {
            c->x[0] = cand;
            guest_call(c, 0x02ac8410ull);
            c->x[0] = cand;
            guest_call(c, 0x029679b0ull);
        }
        res_archive = g_ld64(self + 0x28ull);
    }

    uint64_t saved_sp = c->sp;
    c->sp -= 0x20ull;
    uint64_t sstr = c->sp;
    g_st64(sstr + 0ull, g_ld64(0x042d0668ull) + 0x10ull);
    g_st64(sstr + 8ull, g_ld64(res_archive) + 2ull);
    c->x[0] = self + 0x38ull;
    c->x[1] = sstr;
    guest_call(c, 0x029904f0ull);
    c->sp = saved_sp;

    c->x[0] = self;
    c->x[1] = 43ull;
    c->x[2] = arg3;
    guest_call(c, 0x02ab4420ull);
}

// ============================================================================
// Native C Zstd + SZS Decompressors (RFC 8878 raw-block zero-copy + -lzstd)
// ============================================================================
static int32_t decomp_compute_align(Cpu *c, uint64_t arg, uint64_t factory, uint32_t hdr_align) {
    uint64_t guard = g_ld64(0x042d0e20ull);
    if ((g_ld8(guard) & 1u) == 0) {
        c->x[0] = guard;
        guest_call(c, 0x0320e3e0ull);
        if ((uint32_t)c->x[0] != 0) {
            uint64_t rtti_obj = g_ld64(0x042d0e28ull);
            g_st64(rtti_obj, g_ld64(0x042d0e60ull) + 0x10ull);
            c->x[0] = guard;
            guest_call(c, 0x0320e3f0ull);
        }
    }
    if (factory != 0) {
        uint64_t check_fn = g_ld64(g_ld64(factory));
        c->x[0] = factory;
        c->x[1] = g_ld64(0x042d0e28ull);
        guest_call(c, check_fn);
        if (c->x[0] & 1u) {
            int32_t a24 = (int32_t)g_ld32(arg + 0x24ull);
            if (a24 != 0) return (a24 > 32) ? a24 : 32;
            uint32_t a = hdr_align;
            if (a == 0) {
                uint64_t get_align_fn = g_ld64(g_ld64(factory) + 0x20ull);
                c->x[0] = factory;
                guest_call(c, get_align_fn);
                a = (uint32_t)c->x[0];
            }
            int32_t sgn = ((int32_t)g_ld32(arg + 0x20ull) < 0) ? -1 : 1;
            int32_t mag = ((int32_t)a > 32) ? (int32_t)a : 32;
            return sgn * mag;
        }
    }
    return ((int32_t)g_ld32(arg + 0x20ull) < 0) ? 32 : -32;
}

static int32_t zstd_try_unpack_raw_oneshot(const uint8_t *src, size_t src_sz,
                                           uint8_t *dst, size_t dst_cap) {
    if (src_sz < 12 || le_ld32(src) != 0xFD2FB528u || src[4] != 0xA0u) return -1;
    uint32_t fcs = le_ld32(src + 5);
    if (fcs > dst_cap) return -2;
    size_t sp = 9, dp = 0;
    for (;;) {
        if (sp + 3 > src_sz) return -1;
        uint32_t bh   = (uint32_t)src[sp] | ((uint32_t)src[sp + 1] << 8) | ((uint32_t)src[sp + 2] << 16);
        sp += 3;
        uint32_t last = bh & 1u;
        uint32_t type = (bh >> 1) & 3u;
        uint32_t bsz  = bh >> 3;
        if (dp + bsz > fcs) return -1;
        if (type == 0u) {
            if (sp + bsz > src_sz) return -1;
            if (bsz) memcpy(dst + dp, src + sp, bsz);
            sp += bsz;
            dp += bsz;
        } else if (type == 1u) {
            if (sp + 1 > src_sz) return -1;
            if (bsz) memset(dst + dp, src[sp], bsz);
            sp += 1;
            dp += bsz;
        } else {
            return -1;
        }
        if (last) return (dp == fcs) ? (int32_t)fcs : -1;
    }
}

static void hle_zstd_decomp_oneshot(Cpu *c) {
    uint64_t dst_ga  = c->x[0];
    uint32_t dst_sz  = (uint32_t)c->x[1];
    uint64_t src_ga  = c->x[2];
    uint32_t src_sz  = (uint32_t)c->x[3];
    uint64_t work_ga = c->x[4];
    if (work_ga & 7ull) { c->x[0] = (uint32_t)-1; return; }

    const uint8_t *src = (const uint8_t *)g_cptr(src_ga);
    uint8_t       *dst = (uint8_t *)g_ptr(dst_ga);

    int32_t fast = zstd_try_unpack_raw_oneshot(src, src_sz, dst, dst_sz);
    if (fast >= 0 || fast == -2) {
        c->x[0] = (uint32_t)fast;
        return;
    }
    size_t r = ZSTD_decompress(dst, dst_sz, src, src_sz);
    if (ZSTD_isError(r)) {
        c->x[0] = (uint32_t)-1;
        return;
    }
    c->x[0] = (uint32_t)r;
}

typedef struct {
    uint8_t  bh[3];
    uint8_t  bh_len;
    uint8_t  blk_type;
    uint8_t  blk_last;
    uint8_t  done;
    uint32_t blk_rem;
    size_t   out_pos;
    size_t   out_end;
} ZstdRawStream;

static int zstd_raw_stream_feed(ZstdRawStream *st, uint8_t *dst, const uint8_t *src, size_t n) {
    size_t p = 0;
    while (p < n && !st->done) {
        if (st->blk_rem > 0) {
            if (st->blk_type == 0u) {
                size_t take = n - p;
                if (take > st->blk_rem) take = st->blk_rem;
                if (st->out_pos + take > st->out_end) return -2;
                memcpy(dst + st->out_pos, src + p, take);
                st->out_pos += take;
                p           += take;
                st->blk_rem -= (uint32_t)take;
            } else {
                if (st->out_pos + st->blk_rem > st->out_end) return -2;
                memset(dst + st->out_pos, src[p], st->blk_rem);
                st->out_pos += st->blk_rem;
                p           += 1;
                st->blk_rem  = 0;
            }
            if (st->blk_rem == 0 && st->blk_last) {
                st->done = 1;
                return 1;
            }
            continue;
        }
        while (st->bh_len < 3 && p < n) st->bh[st->bh_len++] = src[p++];
        if (st->bh_len < 3) break;
        uint32_t h = (uint32_t)st->bh[0] | ((uint32_t)st->bh[1] << 8) | ((uint32_t)st->bh[2] << 16);
        st->bh_len   = 0;
        st->blk_last = (uint8_t)(h & 1u);
        st->blk_type = (uint8_t)((h >> 1) & 3u);
        st->blk_rem  = h >> 3;
        if (st->blk_type > 1u) return -1;
        if (st->blk_rem == 0 && st->blk_last) {
            st->done = 1;
            return 1;
        }
    }
    return st->done ? 1 : 0;
}

// Shared-work-buffer mutex for ZstdDecompressor & SZSDecompressor (boot-initialized in loader_load).
// ares::ResourceMgr shares one 2 MiB work_ga across concurrent Core 0/1/2 resource loads;
// locking whenever !own_work && work_ga != 0 prevents concurrent reads from corrupting work_ga mid-decompress!
static WiiuMutex *s_decomp_work_lock = NULL;

// Direct WLZ4 bypass into guest destination buffer (implemented in fs_wiiu.c).
// Eliminates s_decomp_work_lock contention, 1.5 MiB bounce reads, and fake Zstd/Yaz0 wrapping.
extern int fs_rom_try_direct_wlz4(const char *path, uint8_t *dst, size_t dst_cap, uint32_t *out_uncomp);
extern int fs_rom_try_direct_wlz4_by_data_off(uint64_t romfs_data_off, uint8_t *dst, size_t dst_cap, uint32_t *out_uncomp);

static const char *decomp_arg_path(uint64_t arg) {
    if (arg >= GUEST_LO && arg + 0x10ull <= GUEST_HI) {
        uint64_t sp = g_ld64(arg + 0x08ull);
        if (sp >= GUEST_LO && sp < GUEST_HI) {
            return (const char *)g_cptr(sp);
        }
    }
    return "?";
}

// Extract the virtual RomFS IStorage start offset (>= 0x200) from an opened sead::FileHandle
// if and only if it is backed by nn::fs::RomFsFile (vtable 0x05b8be18).
// Returns 0 for non-RomFS devices (e.g. ArchiveFileDevice / SaveFileDevice) so nested archive
// or save reads never bypass into RomFS!
static uint64_t decomp_fh_romfs_start(uint64_t fh_ga) {
    uint64_t accessor = g_ld64(fh_ga + 0x18ull);
    if (accessor < GUEST_LO || accessor + 0x18ull > GUEST_HI) return 0;
    uint64_t ifile = g_ld64(accessor + 0x10ull);
    if (ifile < GUEST_LO || ifile + 0x20ull > GUEST_HI) return 0;
    if (g_ld64(ifile) != 0x05b8be18ull) return 0;
    uint64_t start = g_ld64(ifile + 0x10ull);
    return (start >= 0x200ull) ? start : 0;
}

static void hle_zstd_try_decomp_from_device(Cpu *c) {
    uint64_t self            = c->x[0];
    uint64_t arg             = c->x[1];
    uint64_t factory         = c->x[2];
    uint64_t out_size_ga     = c->x[3];
    uint64_t out_alloc_ga    = c->x[4];
    uint64_t out_need_del_ga = c->x[5];

    uint64_t heap = g_ld64(arg + 0x18ull);
    if (!heap) {
        c->x[0] = g_ld64(g_ld64(0x042d08a8ull));
        guest_call(c, 0x02989270ull);
        heap = c->x[0];
    }
    uint32_t div_size = g_ld32(arg + 0x34ull);
    if ((div_size & 0x1Fu) != 0) { c->x[0] = 0; return; }

    uint64_t saved_sp = c->sp;
    c->sp -= 0x60ull;
    uint64_t fh_ga       = c->sp + 0x10ull;
    uint64_t read_cnt_ga = c->sp + 0x08ull;
    g_zero(fh_ga, 0x40u);
    g_st64(fh_ga, g_ld64(0x042d3c20ull) + 0x10ull);

    uint64_t dev       = g_ld64(arg + 0x40ull);
    uint32_t open_flag = g_ld32(arg + 0x48ull);
    if (dev) {
        c->x[0] = dev; c->x[1] = fh_ga; c->x[2] = arg; c->x[3] = 0; c->x[4] = open_flag;
        guest_call(c, 0x02971f80ull);
    } else {
        c->x[0] = g_ld64(g_ld64(0x042d08e8ull));
        c->x[1] = fh_ga; c->x[2] = arg; c->x[3] = 0; c->x[4] = open_flag;
        guest_call(c, 0x02974570ull);
    }
    if (c->x[0] == 0) goto fail_close;

    const char *fail_reason = "unknown";
    uint32_t uncomp_sz = 0;
    uint32_t alloc_sz  = 0;
    uint32_t first_read = 0;

    // Fast-path BEFORE acquiring s_decomp_work_lock: decompress RomFS WLZ4 directly into guest dst_ga!
    {
        uint64_t romfs_start = decomp_fh_romfs_start(fh_ga);
        if (romfs_start != 0) {
            uint32_t probe_uncomp = 0;
            bool     use_path     = false;
            const char *rel_path  = NULL;
            (void)fs_rom_try_direct_wlz4_by_data_off(romfs_start, NULL, 0, &probe_uncomp);
            if (probe_uncomp == 0) {
                rel_path = decomp_arg_path(arg);
                if (rel_path && rel_path[0] && rel_path[0] != '?') {
                    (void)fs_rom_try_direct_wlz4(rel_path, NULL, 0, &probe_uncomp);
                    if (probe_uncomp > 0) use_path = true;
                }
            }
            uint32_t max_sz = g_ld32(arg + 0x30ull);
            if (probe_uncomp > 0 && (max_sz == 0 || probe_uncomp <= max_sz)) {
                uint32_t direct_alloc_sz = div_size
                    ? (((probe_uncomp + div_size - 1u) / div_size) * div_size)
                    : ((probe_uncomp + 31u) & ~31u);
                uint64_t direct_dst_ga   = g_ld64(arg + 0x28ull);
                uint8_t  direct_need_del = 0;
                size_t   direct_cap      = (size_t)direct_alloc_sz;
                if (direct_dst_ga) {
                    if (max_sz != 0 && max_sz < direct_alloc_sz) direct_cap = (size_t)max_sz;
                } else {
                    int32_t align = decomp_compute_align(c, arg, factory, 0u);
                    c->x[0] = direct_alloc_sz; c->x[1] = heap; c->x[2] = (uint32_t)align; c->x[3] = g_ld64(0x042d1060ull);
                    guest_call(c, 0x02967940ull);
                    direct_dst_ga = c->x[0];
                    if (direct_dst_ga) direct_need_del = 1;
                }
                if (direct_dst_ga) {
                    uint32_t got_uncomp = 0;
                    int dr = use_path
                        ? fs_rom_try_direct_wlz4(rel_path, (uint8_t *)g_ptr(direct_dst_ga), direct_cap, &got_uncomp)
                        : fs_rom_try_direct_wlz4_by_data_off(romfs_start, (uint8_t *)g_ptr(direct_dst_ga), direct_cap, &got_uncomp);
                    if (dr == 1) {
                        if (out_size_ga)     g_st32(out_size_ga, got_uncomp);
                        if (out_alloc_ga)    g_st32(out_alloc_ga, direct_alloc_sz);
                        if (out_need_del_ga) g_st8(out_need_del_ga, direct_need_del);
                        uint64_t fh_dev = g_ld64(fh_ga + 0x10ull);
                        if (fh_dev) {
                            g_st64(fh_ga, g_ld64(0x042d3c20ull) + 0x10ull);
                            c->x[0] = fh_dev; c->x[1] = fh_ga;
                            guest_call(c, 0x029721b0ull);
                        }
                        c->sp = saved_sp;
                        c->x[0] = direct_dst_ga;
                        return;
                    }
                    if (direct_need_del) {
                        c->x[0] = direct_dst_ga;
                        guest_call(c, 0x02967a20ull);
                    }
                }
            }
        }
    }

    uint32_t chunk_sz  = g_ld32(self + 0x78ull);
    if (chunk_sz < 0x1000u) chunk_sz = 0x10000u;
    uint64_t work_ga   = g_ld64(self + 0x80ull);
    bool     own_work  = false;
    bool     locked_work = false;
    uint32_t read_cap  = chunk_sz;
    if (work_ga) {
        if (chunk_sz == 0xd0000u) read_cap = 0x180000u;
        if (s_decomp_work_lock) {
            wiiu_mutex_lock(s_decomp_work_lock);
            locked_work = true;
        }
    } else {
        c->x[0] = read_cap; c->x[1] = heap; c->x[2] = (uint32_t)-8; c->x[3] = g_ld64(0x042d1060ull);
        guest_call(c, 0x02967940ull);
        work_ga = c->x[0];
        if (!work_ga) { fail_reason = "work_alloc_oom"; goto fail_free_work; }
        own_work = true;
    }

    g_st32(read_cnt_ga, 0u);
    c->x[0] = fh_ga; c->x[1] = read_cnt_ga; c->x[2] = work_ga; c->x[3] = read_cap;
    guest_call(c, 0x02972730ull);
    first_read = g_ld32(read_cnt_ga);
    if (!(c->x[0] & 1u) || first_read < 9u) { fail_reason = "first_read"; goto fail_free_work; }

    const uint8_t *first_buf = (const uint8_t *)g_cptr(work_ga);
    bool is_raw_frame = (le_ld32(first_buf) == 0xFD2FB528u && first_buf[4] == 0xA0u &&
                         first_read >= 12u && (((first_buf[9] >> 1) & 3u) <= 1u));
    if (is_raw_frame) {
        uncomp_sz = le_ld32(first_buf + 5);
    } else {
        unsigned long long fcs = ZSTD_getFrameContentSize(first_buf, first_read);
        if (fcs == ZSTD_CONTENTSIZE_UNKNOWN || fcs == ZSTD_CONTENTSIZE_ERROR || fcs > 0xFFFFFFFFull) {
            fail_reason = "bad_fcs";
            goto fail_free_work;
        }
        uncomp_sz = (uint32_t)fcs;
    }

    uint32_t max_sz = g_ld32(arg + 0x30ull);
    if (max_sz != 0 && uncomp_sz > max_sz) { fail_reason = "exceeds_max_sz"; goto fail_free_work; }

    alloc_sz = div_size
        ? (((uncomp_sz + div_size - 1u) / div_size) * div_size)
        : ((uncomp_sz + 31u) & ~31u);

    uint64_t dst_ga   = g_ld64(arg + 0x28ull);
    uint8_t  need_del = 0;
    if (!dst_ga) {
        int32_t align = decomp_compute_align(c, arg, factory, 0u);
        c->x[0] = alloc_sz; c->x[1] = heap; c->x[2] = (uint32_t)align; c->x[3] = g_ld64(0x042d1060ull);
        guest_call(c, 0x02967940ull);
        dst_ga = c->x[0];
        if (!dst_ga) { fail_reason = "dst_alloc_oom"; goto fail_free_work; }
        need_del = 1;
    }

    uint8_t *dst = (uint8_t *)g_ptr(dst_ga);
    bool ok = false;

    if (first_read < read_cap) {
        int32_t fast = zstd_try_unpack_raw_oneshot(first_buf, first_read, dst, alloc_sz);
        if (fast >= 0) {
            ok = true;
        } else if (fast == -1) {
            size_t r = ZSTD_decompress(dst, alloc_sz, first_buf, first_read);
            ok = !ZSTD_isError(r);
        }
    } else {
        c->x[0] = fh_ga;
        guest_call(c, 0x02973d40ull);
        uint32_t file_sz    = (uint32_t)c->x[0];
        uint32_t total_read = first_read;

        if (is_raw_frame) {
            ZstdRawStream rst;
            memset(&rst, 0, sizeof(rst));
            rst.out_end = uncomp_sz;
            int sr = zstd_raw_stream_feed(&rst, dst, first_buf + 9, first_read - 9);
            while (sr == 0 && total_read < file_sz) {
                uint32_t want = file_sz - total_read;
                if (want > read_cap) want = read_cap;
                g_st32(read_cnt_ga, 0u);
                c->x[0] = fh_ga; c->x[1] = read_cnt_ga; c->x[2] = work_ga; c->x[3] = want;
                guest_call(c, 0x02972730ull);
                uint32_t got = g_ld32(read_cnt_ga);
                if (!(c->x[0] & 1u) || got == 0) { sr = -2; break; }
                total_read += got;
                sr = zstd_raw_stream_feed(&rst, dst, (const uint8_t *)g_cptr(work_ga), got);
            }
            ok = (sr == 1 && rst.out_pos == uncomp_sz);
        } else {
            ZSTD_DStream *ds = ZSTD_createDStream();
            if (ds) {
                ZSTD_initDStream(ds);
                ZSTD_outBuffer ob = { dst, alloc_sz, 0 };
                ZSTD_inBuffer  ib = { first_buf, first_read, 0 };
                size_t zret = 1;
                ok = true;
                for (;;) {
                    while (ib.pos < ib.size) {
                        zret = ZSTD_decompressStream(ds, &ob, &ib);
                        if (ZSTD_isError(zret)) { ok = false; break; }
                        if (zret == 0) break;
                    }
                    if (!ok || zret == 0 || total_read >= file_sz) break;
                    uint32_t want = file_sz - total_read;
                    if (want > read_cap) want = read_cap;
                    g_st32(read_cnt_ga, 0u);
                    c->x[0] = fh_ga; c->x[1] = read_cnt_ga; c->x[2] = work_ga; c->x[3] = want;
                    guest_call(c, 0x02972730ull);
                    uint32_t got = g_ld32(read_cnt_ga);
                    if (!(c->x[0] & 1u) || got == 0) { ok = false; break; }
                    total_read += got;
                    ib.src  = g_cptr(work_ga);
                    ib.size = got;
                    ib.pos  = 0;
                }
                if (zret != 0) ok = false;
                ZSTD_freeDStream(ds);
            }
        }
    }

    if (locked_work) {
        wiiu_mutex_unlock(s_decomp_work_lock);
        locked_work = false;
    }

    if (!ok) {
        if (need_del && dst_ga) {
            c->x[0] = dst_ga;
            guest_call(c, 0x02967a20ull);
        }
        fail_reason = "decompress_err";
        goto fail_free_work;
    }

    if (out_size_ga)     g_st32(out_size_ga, uncomp_sz);
    if (out_alloc_ga)    g_st32(out_alloc_ga, alloc_sz);
    if (out_need_del_ga) g_st8(out_need_del_ga, need_del);

    if (own_work) {
        c->x[0] = work_ga;
        guest_call(c, 0x02967a20ull);
    }
    uint64_t fh_dev = g_ld64(fh_ga + 0x10ull);
    if (fh_dev) {
        g_st64(fh_ga, g_ld64(0x042d3c20ull) + 0x10ull);
        c->x[0] = fh_dev; c->x[1] = fh_ga;
        guest_call(c, 0x029721b0ull);
    }
    c->sp = saved_sp;
    c->x[0] = dst_ga;
    return;

fail_free_work:
    if (locked_work) {
        wiiu_mutex_unlock(s_decomp_work_lock);
        locked_work = false;
    }
    LOG("[decomp] ZSTD FAIL (%s): path='%s' uncomp=%u alloc=%u read=%u heap=0x%08llx\n",
        fail_reason, decomp_arg_path(arg), (unsigned)uncomp_sz, (unsigned)alloc_sz,
        (unsigned)first_read, (unsigned long long)heap);
    if (own_work && work_ga) {
        c->x[0] = work_ga;
        guest_call(c, 0x02967a20ull);
    }
fail_close:
    {
        uint64_t fh_dev = g_ld64(fh_ga + 0x10ull);
        if (fh_dev) {
            g_st64(fh_ga, g_ld64(0x042d3c20ull) + 0x10ull);
            c->x[0] = fh_dev; c->x[1] = fh_ga;
            guest_call(c, 0x029721b0ull);
        }
    }
    c->sp = saved_sp;
    c->x[0] = 0;
}

static void hle_szs_try_decomp_from_device(Cpu *c) {
    uint64_t self            = c->x[0];
    uint64_t arg             = c->x[1];
    uint64_t factory         = c->x[2];
    uint64_t out_size_ga     = c->x[3];
    uint64_t out_alloc_ga    = c->x[4];
    uint64_t out_need_del_ga = c->x[5];

    uint64_t heap = g_ld64(arg + 0x18ull);
    if (!heap) {
        c->x[0] = g_ld64(g_ld64(0x042d08a8ull));
        guest_call(c, 0x02989270ull);
        heap = c->x[0];
    }
    uint32_t div_size = g_ld32(arg + 0x34ull);
    if ((div_size & 0x1Fu) != 0) { c->x[0] = 0; return; }

    uint64_t saved_sp = c->sp;
    c->sp -= 0x80ull;
    uint64_t fh_ga       = c->sp + 0x30ull;
    uint64_t ctx_ga      = c->sp + 0x10ull;
    uint64_t read_cnt_ga = c->sp + 0x08ull;
    g_zero(fh_ga, 0x40u);
    g_st64(fh_ga, g_ld64(0x042d3c20ull) + 0x10ull);

    uint64_t dev       = g_ld64(arg + 0x40ull);
    uint32_t open_flag = g_ld32(arg + 0x48ull);
    if (dev) {
        c->x[0] = dev; c->x[1] = fh_ga; c->x[2] = arg; c->x[3] = 0; c->x[4] = open_flag;
        guest_call(c, 0x02971f80ull);
    } else {
        c->x[0] = g_ld64(g_ld64(0x042d08e8ull));
        c->x[1] = fh_ga; c->x[2] = arg; c->x[3] = 0; c->x[4] = open_flag;
        guest_call(c, 0x02974570ull);
    }
    if (c->x[0] == 0) goto szs_fail_close;

    const char *fail_reason = "unknown";
    uint32_t uncomp_sz  = 0;
    uint32_t alloc_sz   = 0;
    uint32_t first_read = 0;

    // Fast-path BEFORE acquiring s_decomp_work_lock: decompress RomFS WLZ4 directly into guest dst_ga!
    // (wrap_yaz0_raw_frame sets hdr_align=0; skip bypass if force_sz truncates below full uncomp_sz.)
    {
        uint64_t romfs_start = decomp_fh_romfs_start(fh_ga);
        if (romfs_start != 0) {
            uint32_t probe_uncomp = 0;
            bool     use_path     = false;
            const char *rel_path  = NULL;
            (void)fs_rom_try_direct_wlz4_by_data_off(romfs_start, NULL, 0, &probe_uncomp);
            if (probe_uncomp == 0) {
                rel_path = decomp_arg_path(arg);
                if (rel_path && rel_path[0] && rel_path[0] != '?') {
                    (void)fs_rom_try_direct_wlz4(rel_path, NULL, 0, &probe_uncomp);
                    if (probe_uncomp > 0) use_path = true;
                }
            }
            uint32_t force_sz = g_ld32(arg + 0x30ull);
            if (probe_uncomp > 0 && (force_sz == 0 || force_sz >= probe_uncomp)) {
                uint32_t direct_alloc_sz = div_size
                    ? (((probe_uncomp + div_size - 1u) / div_size) * div_size)
                    : ((probe_uncomp + 31u) & ~31u);
                uint64_t direct_dst_ga   = g_ld64(arg + 0x28ull);
                uint8_t  direct_need_del = 0;
                size_t   direct_cap      = (size_t)direct_alloc_sz;
                if (direct_dst_ga) {
                    if (force_sz != 0 && force_sz < direct_alloc_sz) direct_cap = (size_t)force_sz;
                } else {
                    int32_t align = decomp_compute_align(c, arg, factory, 0u);
                    c->x[0] = direct_alloc_sz; c->x[1] = heap; c->x[2] = (uint32_t)align; c->x[3] = g_ld64(0x042d1060ull);
                    guest_call(c, 0x02967940ull);
                    direct_dst_ga = c->x[0];
                    if (direct_dst_ga) direct_need_del = 1;
                }
                if (direct_dst_ga) {
                    uint32_t got_uncomp = 0;
                    int dr = use_path
                        ? fs_rom_try_direct_wlz4(rel_path, (uint8_t *)g_ptr(direct_dst_ga), direct_cap, &got_uncomp)
                        : fs_rom_try_direct_wlz4_by_data_off(romfs_start, (uint8_t *)g_ptr(direct_dst_ga), direct_cap, &got_uncomp);
                    if (dr == 1) {
                        if (out_size_ga)     g_st32(out_size_ga, got_uncomp);
                        if (out_alloc_ga)    g_st32(out_alloc_ga, direct_alloc_sz);
                        if (out_need_del_ga) g_st8(out_need_del_ga, direct_need_del);
                        uint64_t fh_dev = g_ld64(fh_ga + 0x10ull);
                        if (fh_dev) {
                            g_st64(fh_ga, g_ld64(0x042d3c20ull) + 0x10ull);
                            c->x[0] = fh_dev; c->x[1] = fh_ga;
                            guest_call(c, 0x029721b0ull);
                        }
                        c->sp = saved_sp;
                        c->x[0] = direct_dst_ga;
                        return;
                    }
                    if (direct_need_del) {
                        c->x[0] = direct_dst_ga;
                        guest_call(c, 0x02967a20ull);
                    }
                }
            }
        }
    }

    uint32_t chunk_sz = g_ld32(self + 0x78ull);
    if (chunk_sz < 0x1000u) chunk_sz = 0x10000u;
    uint64_t work_ga  = g_ld64(self + 0x80ull);
    bool     own_work = false;
    bool     locked_work = false;
    uint32_t read_cap = work_ga ? (chunk_sz * 2u) : chunk_sz;
    if (work_ga) {
        if (s_decomp_work_lock) {
            wiiu_mutex_lock(s_decomp_work_lock);
            locked_work = true;
        }
    } else {
        c->x[0] = read_cap; c->x[1] = heap; c->x[2] = (uint32_t)-32; c->x[3] = g_ld64(0x042d1060ull);
        guest_call(c, 0x02967940ull);
        work_ga = c->x[0];
        if (!work_ga) { fail_reason = "work_alloc_oom"; goto szs_fail_work; }
        own_work = true;
    }

    g_st32(read_cnt_ga, 0u);
    c->x[0] = fh_ga; c->x[1] = read_cnt_ga; c->x[2] = work_ga; c->x[3] = read_cap;
    guest_call(c, 0x02972730ull);
    first_read = g_ld32(read_cnt_ga);
    if (!(c->x[0] & 1u) || first_read <= 15u) { fail_reason = "first_read"; goto szs_fail_work; }

    const uint8_t *hdr = (const uint8_t *)g_cptr(work_ga);
    if (hdr[0] != 'Y' || hdr[1] != 'a' || hdr[2] != 'z' || hdr[3] != '0') {
        fail_reason = "bad_magic";
        goto szs_fail_work;
    }
    uncomp_sz = ((uint32_t)hdr[4] << 24) | ((uint32_t)hdr[5] << 16) |
                ((uint32_t)hdr[6] << 8)  |  (uint32_t)hdr[7];
    uint32_t hdr_align = ((uint32_t)hdr[8] << 24) | ((uint32_t)hdr[9] << 16) |
                         ((uint32_t)hdr[10] << 8) |  (uint32_t)hdr[11];

    uint32_t force_sz = g_ld32(arg + 0x30ull);
    if (force_sz != 0 && force_sz < uncomp_sz) uncomp_sz = force_sz;

    alloc_sz = div_size
        ? (((uncomp_sz + div_size - 1u) / div_size) * div_size)
        : ((uncomp_sz + 31u) & ~31u);

    uint64_t dst_ga   = g_ld64(arg + 0x28ull);
    uint8_t  need_del = 0;
    if (!dst_ga) {
        int32_t align = decomp_compute_align(c, arg, factory, hdr_align);
        c->x[0] = alloc_sz; c->x[1] = heap; c->x[2] = (uint32_t)align; c->x[3] = g_ld64(0x042d1060ull);
        guest_call(c, 0x02967940ull);
        dst_ga = c->x[0];
        if (!dst_ga) { fail_reason = "dst_alloc_oom"; goto szs_fail_work; }
        need_del = 1;
    }

    g_zero(ctx_ga, 0x20u);
    g_st64(ctx_ga + 0x00ull, dst_ga);
    g_st32(ctx_ga + 0x0cull, force_sz);
    g_st8(ctx_ga + 0x1aull, 16u);

    int32_t ret = native_szs_stream_decomp(ctx_ga, work_ga, first_read);
    if (ret > 0 && first_read >= read_cap) {
        c->x[0] = fh_ga;
        guest_call(c, 0x02973d40ull);
        uint32_t file_sz    = (uint32_t)c->x[0];
        uint32_t total_read = first_read;
        while (ret > 0 && total_read < file_sz) {
            uint32_t want = file_sz - total_read;
            if (want > read_cap) want = read_cap;
            g_st32(read_cnt_ga, 0u);
            c->x[0] = fh_ga; c->x[1] = read_cnt_ga; c->x[2] = work_ga; c->x[3] = want;
            guest_call(c, 0x02972730ull);
            uint32_t got = g_ld32(read_cnt_ga);
            if (!(c->x[0] & 1u) || got == 0) { ret = -1; break; }
            total_read += got;
            ret = native_szs_stream_decomp(ctx_ga, work_ga, got);
        }
    }

    if (locked_work) {
        wiiu_mutex_unlock(s_decomp_work_lock);
        locked_work = false;
    }

    if (ret != 0) {
        if (need_del && dst_ga) {
            c->x[0] = dst_ga;
            guest_call(c, 0x02967a20ull);
        }
        fail_reason = "decompress_err";
        goto szs_fail_work;
    }

    if (out_size_ga)     g_st32(out_size_ga, uncomp_sz);
    if (out_alloc_ga)    g_st32(out_alloc_ga, alloc_sz);
    if (out_need_del_ga) g_st8(out_need_del_ga, need_del);

    if (own_work) {
        c->x[0] = work_ga;
        guest_call(c, 0x02967a20ull);
    }
    uint64_t fh_dev = g_ld64(fh_ga + 0x10ull);
    if (fh_dev) {
        g_st64(fh_ga, g_ld64(0x042d3c20ull) + 0x10ull);
        c->x[0] = fh_dev; c->x[1] = fh_ga;
        guest_call(c, 0x029721b0ull);
    }
    c->sp = saved_sp;
    c->x[0] = dst_ga;
    return;

szs_fail_work:
    if (locked_work) {
        wiiu_mutex_unlock(s_decomp_work_lock);
        locked_work = false;
    }
    LOG("[decomp] SZS FAIL (%s): path='%s' uncomp=%u alloc=%u read=%u heap=0x%08llx\n",
        fail_reason, decomp_arg_path(arg), (unsigned)uncomp_sz, (unsigned)alloc_sz,
        (unsigned)first_read, (unsigned long long)heap);
    if (own_work && work_ga) {
        c->x[0] = work_ga;
        guest_call(c, 0x02967a20ull);
    }
szs_fail_close:
    {
        uint64_t fh_dev = g_ld64(fh_ga + 0x10ull);
        if (fh_dev) {
            g_st64(fh_ga, g_ld64(0x042d3c20ull) + 0x10ull);
            c->x[0] = fh_dev; c->x[1] = fh_ga;
            guest_call(c, 0x029721b0ull);
        }
    }
    c->sp = saved_sp;
    c->x[0] = 0;
}

// ============================================================================
// Live sead::ExpHeap Watermark Dumper (called at frame 1 to size every heap!)
// ============================================================================
#define MAX_TRACKED_HEAPS 256
static uint64_t   g_tracked_heaps[MAX_TRACKED_HEAPS];
static int        g_tracked_heap_cnt = 0;
static uint64_t   g_exp_heap_vt = 0;
static WiiuMutex *g_actor_heap_lock = NULL;

// Heap lifetime evidence for scene-transition resource loads. Keep the initial root/sub-heaps
// as well as a bounded recent tail; never repair a bad pointer by allocating from another heap.
typedef struct {
    uint32_t heap, start, size, parent, vt, lr, seq;
    uint8_t destroyed;
    char name[35];
} HeapLifetimeDiag;
#define HEAP_DIAG_BOOT 128u
#define HEAP_DIAG_RECENT 256u
static HeapLifetimeDiag s_heap_diag[HEAP_DIAG_BOOT + HEAP_DIAG_RECENT];
static uint32_t s_heap_diag_seq;

static bool heap_diag_va(uint64_t p, uint64_t n) {
    return p >= GUEST_LO && n <= g_guest_arena_size &&
           p - GUEST_LO <= g_guest_arena_size - n;
}

static void heap_diag_created(uint64_t heap, uint64_t parent, uint64_t lr, const char *name) {
    if (!heap_diag_va(heap, 0x40u)) return;
    // The thousands of tiny ActorHeap fallbacks do not explain persistent resource heaps.
    if (lr == 0x01040860ull) return;
    HeapLifetimeDiag d;
    memset(&d, 0, sizeof d);
    d.heap = (uint32_t)heap;
    d.parent = (uint32_t)parent;
    d.lr = (uint32_t)lr;
    d.vt = (uint32_t)g_ld64(heap);
    d.start = (uint32_t)g_ld64(heap + 0x30u);
    d.size = (uint32_t)g_ld64(heap + 0x38u);
    if (name) {
        size_t n = strlen(name);
        if (n >= sizeof d.name) n = sizeof d.name - 1u;
        memcpy(d.name, name, n);
    }
    if (g_actor_heap_lock) wiiu_mutex_lock(g_actor_heap_lock);
    uint32_t seq = s_heap_diag_seq++;
    d.seq = seq + 1u;
    uint32_t idx = seq < HEAP_DIAG_BOOT ? seq : HEAP_DIAG_BOOT + (seq - HEAP_DIAG_BOOT) % HEAP_DIAG_RECENT;
    s_heap_diag[idx] = d;
    if (g_actor_heap_lock) wiiu_mutex_unlock(g_actor_heap_lock);
}

static void heap_diag_destroying(uint64_t heap, uint64_t start, uint64_t end) {
    if (g_actor_heap_lock) wiiu_mutex_lock(g_actor_heap_lock);
    for (uint32_t i = 0u; i < HEAP_DIAG_BOOT + HEAP_DIAG_RECENT; i++) {
        HeapLifetimeDiag *d = &s_heap_diag[i];
        if (d->heap && (d->heap == heap || (start && d->heap >= start && d->heap < end))) d->destroyed = 1u;
    }
    if (g_actor_heap_lock) wiiu_mutex_unlock(g_actor_heap_lock);
}

static bool heap_diag_valid_alloc(uint64_t heap, uint64_t *vt_out, uint64_t *fn_out) {
    uint64_t vt = heap_diag_va(heap, 8u) ? g_ld64(heap) : 0ull;
    uint64_t fn = heap_diag_va(vt, 0x38u) ? g_ld64(vt + 0x30u) : 0ull;
    *vt_out = vt;
    *fn_out = fn;
    return fn != 0ull && dispatch_lookup(fn) != NULL;
}

static void heap_diag_bad(Cpu *c, const char *where, uint64_t heap, uint64_t size,
                          uint64_t arg, uint64_t vt, uint64_t fn) {
    static uint32_t s_reports;
    if (s_reports++ >= 16u) return;
    LOG("[heap-invalid] %s heap=%08llx vt=%08llx alloc=%08llx size=%llx arg=%08llx lr=%08llx\n",
        where, (unsigned long long)heap, (unsigned long long)vt, (unsigned long long)fn,
        (unsigned long long)size, (unsigned long long)arg, (unsigned long long)c->x[30]);
    HeapLifetimeDiag exact = {0}, enclosing = {0};
    if (g_actor_heap_lock) wiiu_mutex_lock(g_actor_heap_lock);
    for (uint32_t i = 0u; i < HEAP_DIAG_BOOT + HEAP_DIAG_RECENT; i++) {
        const HeapLifetimeDiag *d = &s_heap_diag[i];
        if (d->heap == heap && d->seq > exact.seq) exact = *d;
        if (d->start && heap >= d->start && heap - d->start < d->size &&
            (!enclosing.seq || d->size < enclosing.size)) enclosing = *d;
    }
    if (g_actor_heap_lock) wiiu_mutex_unlock(g_actor_heap_lock);
    const HeapLifetimeDiag *ds[2] = { &exact, &enclosing };
    for (uint32_t i = 0u; i < 2u; i++) {
        const HeapLifetimeDiag *d = ds[i];
        if (d->seq) LOG("[heap-invalid] %s '%s' heap=%08x parent=%08x range=%08x+%x born_vt=%08x lr=%08x dead=%u seq=%u\n",
            i ? "enclosing" : "exact", d->name, d->heap, d->parent, d->start, d->size,
            d->vt, d->lr, (unsigned)d->destroyed, d->seq);
    }
    if (heap_diag_va(heap, 0x40u)) {
        LOG("[heap-invalid] words=%016llx %016llx %016llx %016llx\n",
            (unsigned long long)g_ld64(heap), (unsigned long long)g_ld64(heap + 8u),
            (unsigned long long)g_ld64(heap + 16u), (unsigned long long)g_ld64(heap + 24u));
    }
}

static void hle_resource_factory_heap_diag(Cpu *c) {
    static GuestFn s_orig;
    if (!s_orig) s_orig = dispatch_lookup(0x02998820ull);
    uint64_t arg = c->x[1];
    if (heap_diag_va(arg, 0x28u)) {
        uint64_t heap = g_ld64(arg + 0x10u), vt, fn;
        if (heap && !heap_diag_valid_alloc(heap, &vt, &fn)) {
            heap_diag_bad(c, "ResourceFactory::create", heap, 0ull, arg, vt, fn);
        }
    }
    s_orig(c);
}

static void hle_explicit_new_heap_diag(Cpu *c) {
    static GuestFn s_orig;
    if (!s_orig) s_orig = dispatch_lookup(0x029678d0ull);
    uint64_t heap = c->x[1], vt, fn;
    if (heap && !heap_diag_valid_alloc(heap, &vt, &fn)) {
        heap_diag_bad(c, "operator_new", heap, c->x[0], 0ull, vt, fn);
    }
    s_orig(c);
}

static void track_heap_ptr(uint64_t h) {
    if (h < GUEST_LO || h + 0x40ull > GUEST_HI) return;
    if (!g_exp_heap_vt) {
        uint64_t vt = g_ld64(h);
        if (vt >= MAIN_BASE && vt < SDK_BASE) g_exp_heap_vt = vt;
    }
    if (g_actor_heap_lock) wiiu_mutex_lock(g_actor_heap_lock);
    for (int i = 0; i < g_tracked_heap_cnt; i++) {
        if (g_tracked_heaps[i] == h) {
            if (g_actor_heap_lock) wiiu_mutex_unlock(g_actor_heap_lock);
            return;
        }
    }
    if (g_tracked_heap_cnt < MAX_TRACKED_HEAPS) {
        g_tracked_heaps[g_tracked_heap_cnt++] = h;
    }
    if (g_actor_heap_lock) wiiu_mutex_unlock(g_actor_heap_lock);
}

static void untrack_heap_ptr(uint64_t h, uint64_t o_start, uint64_t o_end) {
    if (!h) return;
    if (g_actor_heap_lock) wiiu_mutex_lock(g_actor_heap_lock);
    int i = 0;
    while (i < g_tracked_heap_cnt) {
        uint64_t th = g_tracked_heaps[i];
        if (th == h || (o_start && th >= o_start && th < o_end)) {
            g_tracked_heaps[i] = g_tracked_heaps[--g_tracked_heap_cnt];
        } else {
            i++;
        }
    }
    if (g_actor_heap_lock) wiiu_mutex_unlock(g_actor_heap_lock);
}

void acnh_dump_heap_watermarks(Cpu *c) {
    static int s_dump_cnt = 0;
    int max_dumps = acnh_bot_enabled() ? 16 : 1;
    if (s_dump_cnt >= max_dumps || !c || g_tracked_heap_cnt == 0) return;
    s_dump_cnt++;
    uint64_t snap[MAX_TRACKED_HEAPS];
    int snap_cnt = 0;
    if (g_actor_heap_lock) wiiu_mutex_lock(g_actor_heap_lock);
    snap_cnt = g_tracked_heap_cnt;
    if (snap_cnt > MAX_TRACKED_HEAPS) snap_cnt = MAX_TRACKED_HEAPS;
    if (snap_cnt > 0) memcpy(snap, g_tracked_heaps, (size_t)snap_cnt * sizeof(uint64_t));
    if (g_actor_heap_lock) wiiu_mutex_unlock(g_actor_heap_lock);
    // Preserve ALL volatile AArch64 registers (x0..x18, sp, nzcv) so calling from inside hooks never clobbers caller args!
    uint64_t saved_x[19];
    memcpy(saved_x, c->x, sizeof saved_x);
    uint64_t saved_sp = c->sp;
    uint32_t saved_nzcv = c->nzcv;
    LOG("=== [heap-watermark] %d tracked parent heaps (MEM2_free=%zu MiB) ===\n",
        snap_cnt, wiiu_mem2_free_bytes() >> 20);
    for (int i = 0; i < snap_cnt; i++) {
        uint64_t h = snap[i];
        if (h < GUEST_LO || h + 0x40ull > GUEST_HI) continue;
        uint64_t vt = g_ld64(h);
        if (vt < MAIN_BASE || vt >= SDK_BASE) continue;
        uint64_t sz = g_ld64(h + 0x38ull);
        uint64_t free_sz = 0, max_alloc = 0;
        if (g_exp_heap_vt && vt == g_exp_heap_vt) {
            c->x[0] = h; guest_call(c, 0x02985c70ull); sz = c->x[0];
            c->x[0] = h; guest_call(c, 0x02985c80ull); free_sz = c->x[0];
            c->x[0] = h; c->x[1] = 8ull; guest_call(c, 0x02985d30ull); max_alloc = c->x[0];
        }
        const char *nm = "?";
        uint64_t np = g_ld64(h + 0x28ull);
        if (np >= GUEST_LO && np < GUEST_HI) nm = (const char *)g_cptr(np);
        uint64_t used = (sz >= free_sz) ? (sz - free_sz) : 0;
        LOG("[wm] %-28s @0x%08llx total=%6lluK used=%6lluK free=%6lluK maxAlloc=%6lluK\n",
            nm, (unsigned long long)h,
            (unsigned long long)(sz >> 10), (unsigned long long)(used >> 10),
            (unsigned long long)(free_sz >> 10), (unsigned long long)(max_alloc >> 10));
    }
    memcpy(c->x, saved_x, sizeof saved_x);
    c->sp = saved_sp;
    c->nzcv = saved_nzcv;
    wiiu_log_flush();
}

uint64_t g_patched_cothers_bytes = 375ull << 20;

// Wii U RAM budget hooks for ACNH v1.0.0 hardcoded Switch sub-heap getters
static int hook_app_static_heap_size(Cpu *c) {
    // [wm] verified cOthers uses 0K outside AppStaticHeap (only ExpHeap header); reserve 256 KiB on retail vs 4 MiB on Cemu.
    const uint64_t reserve = is_retail_mem_mode() ? (256ull << 10) : (4ull << 20);
    uint64_t max_app = (g_patched_cothers_bytes > reserve)
                     ? (g_patched_cothers_bytes - reserve) : (308ull << 20);
    c->x[0] = max_app;
    return 1;
}

static int hook_ui_heap_size(Cpu *c) {
    if (is_retail_mem_mode()) {
        // Retail 63.00 MiB (W26 -0.75M into AppStaticHeap for ResUnitMgr/StaticResUnitMgr):
        // Layout 2.50 (LCursor + 2002K PocketMenu safe!) + Swkb 2.00 + SwkbForm 0.25 + Font 6.75 + UISwkb 16.50 + UIStatic 21.50 + UIStage 13.50
        c->x[0] = 63ull << 20;
    } else {
        c->x[0] = (67ull << 20) + (256ull << 10); // 67.25 MiB: Layout 3 + Swkb 4 + SwkbForm 0.75 + Font 6.75 + UISwkb 17.6 + UIStatic 21.5 + UIStage 13.65!
    }
    return 1;
}

static int hook_save_heap_size(Cpu *c) {
    if (is_retail_mem_mode()) {
        c->x[0] = (55ull << 20) + (512ull << 10); // 55.50 MiB (static 56467K -> +364K safety, verified on real_wiiu_boot7)
    } else {
        c->x[0] = 56ull << 20;   // Save shadow-buffer aliasing (-25.4 MiB) -> 56 MiB (with safety headroom)
    }
    return 1;
}

static int hook_res_mgr_static_size(Cpu *c) {
    c->x[0] = (25ull << 20) + (256ull << 10); // vanilla 34 MiB -> 25.25 MiB (+768K to ResMgr_CompWeak; watermark used 25673K)
    return 1;
}

// Native C HLE: sead::Matrix34f::setInverse (0x01058f00, 2.6-6.7% AcnhMain CPU)
static int hook_matrix34_set_inverse(Cpu *c) {
    const uint8_t *src = c->mem + (uint32_t)c->x[1];
    uint8_t       *dst = c->mem + (uint32_t)c->x[0];
    float m00 = le_ldf32(src + 0x00), m01 = le_ldf32(src + 0x04), m02 = le_ldf32(src + 0x08), m03 = le_ldf32(src + 0x0c);
    float m10 = le_ldf32(src + 0x10), m11 = le_ldf32(src + 0x14), m12 = le_ldf32(src + 0x18), m13 = le_ldf32(src + 0x1c);
    float m20 = le_ldf32(src + 0x20), m21 = le_ldf32(src + 0x24), m22 = le_ldf32(src + 0x28), m23 = le_ldf32(src + 0x2c);

    float c00 = m11 * m22 - m21 * m12;
    float c10 = m12 * m20 - m22 * m10;
    float c20 = m21 * m10 - m11 * m20;
    float det = m02 * c20 + (m00 * c00 + m01 * c10);
    if (det == 0.0f) {
        c->x[0] = 0ull;
        return 1;
    }
    float inv = 1.0f / det;
    float a01 = (m22 * m01 - m21 * m02) * inv;
    float a10 = (m22 * m10 - m12 * m20) * inv;
    float a12 = (m00 * m12 - m10 * m02) * inv;
    float a21 = (m00 * m21 - m01 * m20) * inv;
    float r00 = c00 * inv;
    float r01 = -a01;
    float r02 = (m12 * m01 - m11 * m02) * inv;
    float r10 = -a10;
    float r11 = (m00 * m22 - m20 * m02) * inv;
    float r12 = -a12;
    float r20 = c20 * inv;
    float r21 = -a21;
    float r22 = (m00 * m11 - m01 * m10) * inv;

    float r03 = (m13 * a01 - r00 * m03) - r02 * m23;
    float r13 = (a10 * m03 - r11 * m13) + a12 * m23;
    float r23 = (a21 * m13 - r20 * m03) - r22 * m23;

    le_stf32(dst + 0x00, r00); le_stf32(dst + 0x04, r01); le_stf32(dst + 0x08, r02); le_stf32(dst + 0x0c, r03);
    le_stf32(dst + 0x10, r10); le_stf32(dst + 0x14, r11); le_stf32(dst + 0x18, r12); le_stf32(dst + 0x1c, r13);
    le_stf32(dst + 0x20, r20); le_stf32(dst + 0x24, r21); le_stf32(dst + 0x28, r22); le_stf32(dst + 0x2c, r23);
    c->x[0] = 1ull;
    return 1;
}

// Native C HLE: sead::Matrix44f::setInverse (0x029a8a10; replaces 4,328 PPC insns with ~60 PPC insns)
// Verified from main disassembly: x0=dst, x1=src (in-place dst==src safe), returns w0=1 on success or w0=0 if det==0.0f.
static int hook_matrix44_set_inverse(Cpu *c) {
    const uint8_t *src = c->mem + (uint32_t)c->x[1];
    uint8_t       *dst = c->mem + (uint32_t)c->x[0];
    float a00 = le_ldf32(src + 0x00), a01 = le_ldf32(src + 0x04), a02 = le_ldf32(src + 0x08), a03 = le_ldf32(src + 0x0c);
    float a10 = le_ldf32(src + 0x10), a11 = le_ldf32(src + 0x14), a12 = le_ldf32(src + 0x18), a13 = le_ldf32(src + 0x1c);
    float a20 = le_ldf32(src + 0x20), a21 = le_ldf32(src + 0x24), a22 = le_ldf32(src + 0x28), a23 = le_ldf32(src + 0x2c);
    float a30 = le_ldf32(src + 0x30), a31 = le_ldf32(src + 0x34), a32 = le_ldf32(src + 0x38), a33 = le_ldf32(src + 0x3c);

    float s0 = a00 * a11 - a10 * a01;
    float s1 = a00 * a12 - a10 * a02;
    float s2 = a00 * a13 - a10 * a03;
    float s3 = a01 * a12 - a11 * a02;
    float s4 = a01 * a13 - a11 * a03;
    float s5 = a02 * a13 - a12 * a03;

    float c5 = a22 * a33 - a32 * a23;
    float c4 = a21 * a33 - a31 * a23;
    float c3 = a21 * a32 - a31 * a22;
    float c2 = a20 * a33 - a30 * a23;
    float c1 = a20 * a32 - a30 * a22;
    float c0 = a20 * a31 - a30 * a21;

    float det = s0 * c5 - s1 * c4 + s2 * c3 + s3 * c2 - s4 * c1 + s5 * c0;
    if (det == 0.0f) {
        c->x[0] = 0ull;
        return 1;
    }
    float inv = 1.0f / det;

    float r00 = ( a11 * c5 - a12 * c4 + a13 * c3) * inv;
    float r01 = (-a01 * c5 + a02 * c4 - a03 * c3) * inv;
    float r02 = ( a31 * s5 - a32 * s4 + a33 * s3) * inv;
    float r03 = (-a21 * s5 + a22 * s4 - a23 * s3) * inv;

    float r10 = (-a10 * c5 + a12 * c2 - a13 * c1) * inv;
    float r11 = ( a00 * c5 - a02 * c2 + a03 * c1) * inv;
    float r12 = (-a30 * s5 + a32 * s2 - a33 * s1) * inv;
    float r13 = ( a20 * s5 - a22 * s2 + a23 * s1) * inv;

    float r20 = ( a10 * c4 - a11 * c2 + a13 * c0) * inv;
    float r21 = (-a00 * c4 + a01 * c2 - a03 * c0) * inv;
    float r22 = ( a30 * s4 - a31 * s2 + a33 * s0) * inv;
    float r23 = (-a20 * s4 + a21 * s2 - a23 * s0) * inv;

    float r30 = (-a10 * c3 + a11 * c1 - a12 * c0) * inv;
    float r31 = ( a00 * c3 - a01 * c1 + a02 * c0) * inv;
    float r32 = (-a30 * s3 + a31 * s1 - a32 * s0) * inv;
    float r33 = ( a20 * s3 - a21 * s1 + a22 * s0) * inv;

    le_stf32(dst + 0x00, r00); le_stf32(dst + 0x04, r01); le_stf32(dst + 0x08, r02); le_stf32(dst + 0x0c, r03);
    le_stf32(dst + 0x10, r10); le_stf32(dst + 0x14, r11); le_stf32(dst + 0x18, r12); le_stf32(dst + 0x1c, r13);
    le_stf32(dst + 0x20, r20); le_stf32(dst + 0x24, r21); le_stf32(dst + 0x28, r22); le_stf32(dst + 0x2c, r23);
    le_stf32(dst + 0x30, r30); le_stf32(dst + 0x34, r31); le_stf32(dst + 0x38, r32); le_stf32(dst + 0x3c, r33);
    c->x[0] = 1ull;
    return 1;
}

// Native C HLE: Frustum::isInSphere (0x01047660, 2.7-3.3% AcnhMain CPU)
static int hook_frustum_is_in_sphere(Cpu *c) {
    const uint8_t *fr = c->mem + (uint32_t)c->x[0];
    const uint8_t *pt = c->mem + (uint32_t)c->x[1];
    float rad = v_getf32(&c->v[0], 0);
    float px = le_ldf32(pt + 0x00), py = le_ldf32(pt + 0x04), pz = le_ldf32(pt + 0x08);

    float vz = le_ldf32(fr + 0x2c) + (le_ldf32(fr + 0x20) * px + le_ldf32(fr + 0x24) * py + le_ldf32(fr + 0x28) * pz);
    float nvz = -vz;
    if ((le_ldf32(fr + 0xe0) - rad) > nvz) { c->x[0] = 0ull; return 1; }
    if (le_ldf32(fr + 0xe4) < (nvz - rad)) { c->x[0] = 0ull; return 1; }

    float vx = le_ldf32(fr + 0x0c) + (le_ldf32(fr + 0x00) * px + le_ldf32(fr + 0x04) * py + le_ldf32(fr + 0x08) * pz);
    float vy = le_ldf32(fr + 0x1c) + (le_ldf32(fr + 0x10) * px + le_ldf32(fr + 0x14) * py + le_ldf32(fr + 0x18) * pz);

    if ((vx * le_ldf32(fr + 0x104) + vy * le_ldf32(fr + 0x108) + vz * le_ldf32(fr + 0x10c) - le_ldf32(fr + 0x134)) >= rad) { c->x[0] = 0ull; return 1; }
    if ((vx * le_ldf32(fr + 0x110) + vy * le_ldf32(fr + 0x114) + vz * le_ldf32(fr + 0x118) - le_ldf32(fr + 0x138)) >= rad) { c->x[0] = 0ull; return 1; }
    if ((vx * le_ldf32(fr + 0x11c) + vy * le_ldf32(fr + 0x120) + vz * le_ldf32(fr + 0x124) - le_ldf32(fr + 0x13c)) >= rad) { c->x[0] = 0ull; return 1; }
    if ((vx * le_ldf32(fr + 0x128) + vy * le_ldf32(fr + 0x12c) + vz * le_ldf32(fr + 0x130) - le_ldf32(fr + 0x140)) >= rad) { c->x[0] = 0ull; return 1; }
    c->x[0] = 1ull;
    return 1;
}

// Native C HLE: agl::UniformBlock::setUniform (0x029daa30, 5-9% AcnhMain CPU incl. vcall vt[+0x18])
// Disassembly (0x029daa30..0x029dab8c):
//   x0 = self, x1 = dst_base, w2 = midx, x3 = src_ga, w4 = eoff, w5 = cnt
//   Calls vt[+0x18](self, u_type) -> returns stride_w (masked & 0xff) in w0.
//   Base class uses 0x029da180 (table lookup [0x03a57180 + (u_type << 2) + 2]);
//   subclasses invoke guest_call(c, stride_fn) directly so 0% falls back to -Os cold f_29daa30.
static int hook_agl_set_uniform(Cpu *c) {
    uint32_t self     = (uint32_t)c->x[0];
    uint32_t dst_base = (uint32_t)c->x[1];
    int32_t  midx     = (int32_t)(uint32_t)c->x[2];
    uint32_t src_ga   = (uint32_t)c->x[3];
    int32_t  eoff     = (int32_t)(uint32_t)c->x[4];
    int32_t  cnt      = (int32_t)(uint32_t)c->x[5];

    uint32_t vt        = (uint32_t)le_ld64(c->mem + self);
    uint64_t stride_fn = le_ld64(c->mem + vt + 0x18u);
    uint32_t arr_ptr   = (uint32_t)le_ld64(c->mem + self + 8u);
    uint32_t arr       = (uint32_t)le_ld64(c->mem + arr_ptr);
    uint32_t m_off     = arr + (uint32_t)(midx * 12);
    uint32_t u_type    = c->mem[m_off + 8u];

    uint32_t stride_w;
    if ((uint32_t)stride_fn == 0x029da180u) {
        if (cnt <= 0) return 1;
        stride_w = c->mem[0x03a57180u + (u_type << 2) + 2u];
    } else {
        if (stride_fn == 0ull) return 0;
        uint64_t saved_lr = c->x[30];
        c->x[0] = (uint64_t)self;
        c->x[1] = (uint64_t)u_type;
        guest_call(c, stride_fn);
        c->x[30] = saved_lr;
        if (cnt <= 0) return 1;
        stride_w = (uint32_t)c->x[0] & 0xffu;
    }

    uint32_t byte_off = le_ld16(c->mem + m_off + 4u);
    uint32_t t_entry  = 0x03a57180u + (u_type << 2);
    uint32_t words    = c->mem[t_entry + 0u];
    uint32_t elem_b   = words << 2;
    uint32_t stride_b = stride_w << 2;
    uint32_t dst_off  = dst_base + byte_off + (uint32_t)((int32_t)(stride_w * (uint32_t)eoff) * 4);
    uint8_t       *dst = c->mem + dst_off;
    const uint8_t *src = c->mem + src_ga;

    if (elem_b == stride_b) {
        memcpy(dst, src, (size_t)elem_b * (size_t)cnt);
    } else {
        for (int32_t i = 0; i < cnt; i++) {
            memcpy(dst, src, elem_b);
            dst += stride_b;
            src += elem_b;
        }
    }
    return 1;
}

static void hle_matrix34_set_inverse(Cpu *c) { (void)hook_matrix34_set_inverse(c); }
static void hle_matrix44_set_inverse(Cpu *c) { (void)hook_matrix44_set_inverse(c); }
static void hle_frustum_is_in_sphere(Cpu *c) { (void)hook_frustum_is_in_sphere(c); }
static void hle_agl_set_uniform(Cpu *c) {
    if (hook_agl_set_uniform(c)) return;
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x029daa30ull);
    if (s_orig) s_orig(c);
}

static uint64_t g_res_mgr_comp_weak   = 0;
static uint64_t g_static_res_unit_mgr = 0;
static uint64_t g_res_unit_mgr        = 0;
static uint64_t g_char_anim_arena     = 0;

static int hook_exp_heap_try_create(Cpu *c) {
    uint64_t req    = c->x[0];
    uint64_t name_s = c->x[1];
    uint64_t parent = c->x[2];
    const char *nm  = "?";
    if (name_s >= GUEST_LO && name_s + 16 <= GUEST_HI) {
        uint64_t p = g_ld64(name_s + 8);
        if (p >= GUEST_LO && p < GUEST_HI) nm = (const char *)g_cptr(p);
    }
    if (parent) track_heap_ptr(parent);
    const bool retail = is_retail_mem_mode();
    // Trim offline-unused / generously over-provisioned Switch sub-heaps for Wii U MEM2 fit.
    // On retail Wii U (heap_max < 750 MiB), apply tighter watermark-backed limits across cSys/cGfx/cSnd/cScene/AppStaticHeap.
    if (strcmp(nm, "AresMemoryMgrLayoutHeap") == 0) {
        uint64_t tgt = retail ? ((2ull << 20) + (512ull << 10)) : (3ull << 20);
        if (req < tgt) {
            LOG("[heap] boosting '%s' (%llu KiB -> %llu KiB for BC3 layouts)\n", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "AresMemoryMgrSwkbHeap") == 0) {
        uint64_t tgt = retail ? (2ull << 20) : (4ull << 20); // watermark used 1626K -> 422K free
        if (req != 0 && req != tgt) {
            LOG("[heap] %s '%s' (%llu KiB -> %llu KiB; watermark used 1626K)\n",
                (req > tgt) ? "trimming" : "boosting", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "AresMemoryMgrSwkbFormHeap") == 0) {
        uint64_t tgt = retail ? (256ull << 10) : (768ull << 10);
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu KiB -> %llu KiB; watermark used 139K)\n", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "UIStaticHeap") == 0 && req > (22016ull << 10)) {
        LOG("[heap] trimming '%s' (%llu KiB -> 21.5 MiB; watermark used 21.28M)\n", nm, (unsigned long long)(req >> 10));
        req = 22016ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "agl::WorkHeap") == 0 && retail && req > (512ull << 10)) {
        LOG("[heap] trimming retail '%s' (%llu KiB -> 512 KiB)\n", nm, (unsigned long long)(req >> 10));
        req = 512ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "VfxDynamicHeap") == 0) {
        uint64_t tgt = retail ? ((4ull << 20) + (512ull << 10)) : (5ull << 20);
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu KiB -> %llu KiB; watermark used 4121K)\n", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "JpegEncodingWorkHeap") == 0 && req > (768ull << 10)) {
        LOG("[heap] trimming '%s' (%llu KiB -> 768 KiB)\n", nm, (unsigned long long)(req >> 10));
        req = 768ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "FieldHeap") == 0) {
        uint64_t tgt = retail ? ((9ull << 20) + (512ull << 10)) : (11264ull << 10);
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu KiB -> %llu KiB; Static 8.44M + NonStatic %s)\n",
                nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10), retail ? "256K" : "1.5M");
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "NonStaticFieldHeap") == 0 && retail && req > (256ull << 10)) {
        LOG("[heap] trimming retail '%s' (%llu KiB -> 256 KiB; watermark used 1K)\n", nm, (unsigned long long)(req >> 10));
        req = 256ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "Game::XLink::System") == 0) {
        // Retail 4.75 MiB (holds 2.50 MiB XLink::Objects for ALL 20 FieldOutsideObject beaches + ObjectMgr)
        uint64_t tgt = retail ? (4864ull << 10) : (5632ull << 10);
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu MiB -> %llu KiB)\n", nm, (unsigned long long)(req >> 20), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "XLink::Objects") == 0) {
        // 2.50 MiB covers all FieldOutsideObject beach actors with zero XLink OOM!
        uint64_t tgt = retail ? (2560ull << 10) : (3328ull << 10);
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu MiB -> %llu KiB; Airport/Island XLink headroom)\n", nm, (unsigned long long)(req >> 20), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "UISwkbHeap") == 0) {
        uint64_t tgt = retail ? ((16ull << 20) + (512ull << 10)) : (18022ull << 10); // w/ 1.0M LytAllocator: 16.50M -> +403K free
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu KiB -> %llu KiB)\n", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "LytAllocator") == 0) {
        uint64_t tgt = retail ? (1024ull << 10) : (1792ull << 10); // watermark used 597K -> 427K free (cSwkbdInput safe)
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu KiB -> %llu KiB; watermark used 597K, cSwkbdInput safe)\n", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "iWnn") == 0) {
        uint64_t tgt = retail ? (128ull << 10) : (256ull << 10);
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu KiB -> %llu KiB; watermark used 0K in USen)\n", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "Game::Sound::System") == 0) {
        uint64_t tgt = retail ? (17ull << 20) : (17920ull << 10);
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu MiB -> %llu KiB; watermark used 16957K)\n", nm, (unsigned long long)(req >> 20), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "NetworkUse") == 0) {
        uint64_t tgt = retail ? (4ull << 20) : (6ull << 20);
        if (req > tgt) {
            LOG("[heap] trimming offline '%s' (%llu MiB -> %llu KiB)\n", nm, (unsigned long long)(req >> 20), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "enl::MultiUnitHeapReserved") == 0 && retail && req > (128ull << 10)) {
        LOG("[heap] trimming offline retail '%s' (%llu KiB -> 128 KiB; watermark used 0K)\n", nm, (unsigned long long)(req >> 10));
        req = 128ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "ForAResSystem") == 0 && retail && req > (512ull << 10)) {
        LOG("[heap] trimming retail '%s' (%llu KiB -> 512 KiB; watermark used 349K)\n", nm, (unsigned long long)(req >> 10));
        req = 512ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "LibHeapMemory") == 0) {
        uint64_t tgt = retail ? (512ull << 10) : (1ull << 20);
        if (req > tgt) {
            LOG("[heap] trimming offline '%s' (%llu KiB -> %llu KiB)\n", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "ParamMgr_Clear") == 0 && req > (1536ull << 10)) {
        LOG("[heap] trimming '%s' (%llu KiB -> 1.5 MiB; watermark used 1222K)\n", nm, (unsigned long long)(req >> 10));
        req = 1536ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "enl::SDKLibraryUse") == 0) {
        uint64_t tgt = retail ? (128ull << 10) : (512ull << 10);
        if (req > tgt) {
            LOG("[heap] trimming offline '%s' (%llu KiB -> %llu KiB)\n", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "enl::HttpLibraryUse") == 0) {
        uint64_t tgt = retail ? (128ull << 10) : (256ull << 10);
        if (req > tgt) {
            LOG("[heap] trimming offline '%s' (%llu KiB -> %llu KiB)\n", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "ResMgr_Static") == 0 && req > ((25ull << 20) + (256ull << 10))) {
        LOG("[heap] trimming '%s' (%llu MiB -> 25.25 MiB)\n", nm, (unsigned long long)(req >> 20));
        req = (25ull << 20) + (256ull << 10);
        c->x[0] = req;
    } else if (strcmp(nm, "BcatFileCache") == 0 && req > (128ull << 10)) {
        LOG("[heap] trimming offline '%s' (%llu KiB -> 128 KiB)\n", nm, (unsigned long long)(req >> 10));
        req = 128ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "AresMemoryMgrFontHeap") == 0 && req > (6912ull << 10)) {
        LOG("[heap] trimming '%s' (%llu KiB -> 6912 KiB; watermark used 6718K)\n", nm, (unsigned long long)(req >> 10));
        req = 6912ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "phive::MemoryAllocator") == 0) {
        uint64_t tgt = 1ull << 20; // MainField physics needs >512K (FtrCampfire/rigid bodies)
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu MiB -> %llu KiB; MainField physics safe)\n", nm, (unsigned long long)(req >> 20), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "PhiveSystemHeap") == 0) {
        uint64_t tgt = retail ? (256ull << 10) : (512ull << 10);
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu KiB -> %llu KiB; watermark used 60K)\n", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "BcsvMgr::Overwrite") == 0 && req > (8192ull << 10)) {
        LOG("[heap] trimming '%s' (%llu KiB -> 8 MiB; watermark used 8079K)\n", nm, (unsigned long long)(req >> 10));
        req = 8192ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "ItemMgrHeap") == 0) {
        uint64_t tgt = retail ? (256ull << 10) : (512ull << 10);
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu KiB -> %llu KiB; watermark used 144K)\n", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "ForEventFlowResource") == 0 && req > (768ull << 10)) {
        LOG("[heap] trimming '%s' (%llu KiB -> 768 KiB; watermark used 251K)\n", nm, (unsigned long long)(req >> 10));
        req = 768ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "ForHumanMgr") == 0) {
        uint64_t tgt = retail ? (128ull << 10) : (256ull << 10);
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu KiB -> %llu KiB; watermark used 3K)\n", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "ForBgmStatic") == 0 && req > (1024ull << 10)) {
        LOG("[heap] trimming '%s' (%llu KiB -> 1 MiB; watermark used 624K)\n", nm, (unsigned long long)(req >> 10));
        req = 1024ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "MsgVoice") == 0) {
        uint64_t tgt = retail ? (256ull << 10) : (512ull << 10);
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu KiB -> %llu KiB; watermark used 23K)\n", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "MsgHeapVoiceRes") == 0 && retail && req > (256ull << 10)) {
        LOG("[heap] trimming retail '%s' (%llu KiB -> 256 KiB; watermark MsgVoice used 23K)\n", nm, (unsigned long long)(req >> 10));
        req = 256ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "AsMgrHeap") == 0) {
        uint64_t tgt = retail ? (2ull << 20) : (2304ull << 10);
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu KiB -> %llu KiB; watermark used 1725K)\n", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "StructureHeap") == 0 && retail && req > (768ull << 10)) {
        LOG("[heap] trimming retail '%s' (%llu KiB -> 768 KiB; watermark used 530K)\n", nm, (unsigned long long)(req >> 10));
        req = 768ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "FieldActionHeap") == 0 && req > (1ull << 20)) {
        LOG("[heap] trimming '%s' (%llu KiB -> 1 MiB; watermark used 884K)\n", nm, (unsigned long long)(req >> 10));
        req = 1ull << 20;
        c->x[0] = req;
    } else if (strcmp(nm, "FtrMgrHeap") == 0) {
        uint64_t tgt = retail ? (128ull << 10) : (256ull << 10);
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu KiB -> %llu KiB; watermark used 0K)\n", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "NetHeapRoot") == 0) {
        uint64_t tgt = retail ? ((3ull << 20) + (512ull << 10)) : (4ull << 20);
        if (req > tgt) {
            LOG("[heap] trimming offline '%s' (%llu MiB -> %llu KiB)\n", nm, (unsigned long long)(req >> 20), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "NetTransportMgr") == 0) {
        uint64_t tgt = retail ? (128ull << 10) : (512ull << 10);
        if (req > tgt) {
            LOG("[heap] trimming offline '%s' (%llu KiB -> %llu KiB)\n", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "NetSystemMgr") == 0 && req > (512ull << 10)) {
        LOG("[heap] trimming offline '%s' (%llu KiB -> 512 KiB)\n", nm, (unsigned long long)(req >> 10));
        req = 512ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "NetStatusMgr") == 0 && (req == 0 || req > (128ull << 10))) {
        LOG("[heap] capping offline '%s' (auto -> 128 KiB so NetHeapRoot siblings fit)\n", nm);
        req = 128ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "EventFlowHeap") == 0) {
        uint64_t tgt = retail ? (1536ull << 10) : (1792ull << 10);
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu KiB -> %llu KiB; Day 1 SNPC_rco ~1.4M)\n", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "WideRoadSearch") == 0) {
        uint64_t tgt = 4736ull << 10; // MainField cFrontOfAirPort BG collision copy peak = 4080K + 288K = 4368K (+368K safety; fits inside AppStaticHeap 736K free!)
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu KiB -> %llu KiB; MainField BG collision peak 4368K)\n", nm, (unsigned long long)(req >> 10), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "MovieMgr_GeneralHeap") == 0 && req > (1ull << 20)) {
        LOG("[heap] trimming HW-decoded '%s' (%llu MiB -> 1 MiB; h264.rpl handles decode)\n", nm, (unsigned long long)(req >> 20));
        req = 1ull << 20;
        c->x[0] = req;
    } else if (strcmp(nm, "GfxDrawArrayHeap") == 0) {
        uint64_t tgt = retail ? (5ull << 20) : (5632ull << 10);
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu MiB -> %llu KiB; MainField watermark used 4974K)\n", nm, (unsigned long long)(req >> 20), (unsigned long long)(tgt >> 10));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "FieldPresetParamsLandMakingHeap") == 0 && req > (2ull << 20)) {
        LOG("[heap] trimming '%s' (%llu MiB -> 2 MiB; BYML=150K)\n", nm, (unsigned long long)(req >> 20));
        req = 2ull << 20;
        c->x[0] = req;
    } else if (strcmp(nm, "FieldPresetParamsEventPlazaHeap") == 0 && req > (128ull << 10)) {
        req = 128ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "FieldPresetParamsOutsidePartsHeap") == 0 && req > (256ull << 10)) {
        req = 256ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "EffectStaticResInstance") == 0 && req > (8704ull << 10)) {
        LOG("[heap] trimming '%s' (%llu KiB -> 8.5 MiB; watermark used 8451K)\n", nm, (unsigned long long)(req >> 10));
        req = 8704ull << 10;
        c->x[0] = req;
    } else if (strcmp(nm, "EffectStaticResHeap") == 0 && req > (24ull << 20)) {
        LOG("[heap] trimming '%s' (%llu MiB -> 24 MiB; watermark used 24441K)\n", nm, (unsigned long long)(req >> 20));
        req = 24ull << 20;
        c->x[0] = req;
    } else if (strcmp(nm, "GfxStaticModelShader") == 0 && req > (22ull << 20)) {
        LOG("[heap] trimming '%s' (%llu MiB -> 22 MiB)\n", nm, (unsigned long long)(req >> 20));
        req = 22ull << 20;
        c->x[0] = req;
    } else if (strcmp(nm, "ForXLinkAsset") == 0) {
        uint64_t tgt = 16ull << 20; // Keep full 16 MiB on retail too so Bgm_Base.bars (5.03M) + Env/SFX/voices load!
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu MiB -> %llu MiB)\n", nm, (unsigned long long)(req >> 20), (unsigned long long)(tgt >> 20));
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "MsgHeap") == 0) {
        const char *dlang = svc_get_desired_language_code();
        uint64_t lang_extra = 0ull;
        if (dlang && (strcmp(dlang, "fr") == 0 || strcmp(dlang, "fr-CA") == 0 || strcmp(dlang, "de") == 0)) {
            lang_extra = 1536ull << 10; // EUfr/EUde/USfr Message/* +1.35M vs USen
        } else if (dlang && (strcmp(dlang, "es") == 0 || strcmp(dlang, "es-419") == 0 || strcmp(dlang, "it") == 0 || strcmp(dlang, "nl") == 0)) {
            lang_extra = 768ull << 10;  // EUes/EUit/EUnl/USes Message/* +0.43..0.75M vs USen
        }
        uint64_t tgt = (retail ? ((15ull << 20) + (512ull << 10)) : (17ull << 20)) + lang_extra;
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu MiB -> %llu KiB; lang=%s)\n", nm, (unsigned long long)(req >> 20), (unsigned long long)(tgt >> 10), dlang ? dlang : "en-US");
            req = tgt;
            c->x[0] = req;
        }
    } else if (strcmp(nm, "MsgHeapTextRes") == 0) {
        const char *dlang = svc_get_desired_language_code();
        uint64_t lang_extra = 0ull;
        if (dlang && (strcmp(dlang, "fr") == 0 || strcmp(dlang, "fr-CA") == 0 || strcmp(dlang, "de") == 0)) {
            lang_extra = 1536ull << 10;
        } else if (dlang && (strcmp(dlang, "es") == 0 || strcmp(dlang, "es-419") == 0 || strcmp(dlang, "it") == 0 || strcmp(dlang, "nl") == 0)) {
            lang_extra = 768ull << 10;
        }
        uint64_t tgt = (13696ull << 10) + lang_extra;
        if (req > tgt) {
            LOG("[heap] trimming '%s' (%llu MiB -> %llu KiB; lang=%s)\n", nm, (unsigned long long)(req >> 20), (unsigned long long)(tgt >> 10), dlang ? dlang : "en-US");
            req = tgt;
            c->x[0] = req;
        }
    }
    if (acnh_bot_enabled()) {
        acnh_bot_on_heap_create(nm, req);
    }
    if ((c->x[30] == 0x02c8abdcull || c->x[30] == 0x02c8ad08ull) &&
        parent >= GUEST_LO && parent < GUEST_HI) {
        g_res_mgr_comp_weak = parent;
    }
    if (req >= (512ull << 10) || (req == 0 && parent >= 0x18000000ull && parent < 0x22000000ull) ||
        (parent != 0 && parent < 0x05000000ull)) {
        uint64_t mb_whole = req >> 20;
        uint64_t mb_frac  = ((req & 0xFFFFFull) * 100ull) >> 20;
        LOG("[heap] ExpHeap::tryCreate('%s', %llu.%02llu MiB, parent=0x%08llx, lr=0x%08llx)\n",
            nm, (unsigned long long)mb_whole, (unsigned long long)mb_frac,
            (unsigned long long)parent, (unsigned long long)c->x[30]);
    }
    // Safety clamp: if any unpatched Switch sub-heap asks for > 100 MiB (excluding top-level cSys/AppStaticHeap),
    // pass size=0 so sead::ExpHeap::tryCreate takes parent->getMaxAllocatableSize().
    if (req > (100ull << 20) &&
        nm[0] != '\0' &&
        strcmp(nm, "cSys") != 0 &&
        strcmp(nm, "cGfx") != 0 &&
        strcmp(nm, "cScene") != 0 &&
        strcmp(nm, "cOthers") != 0 &&
        strcmp(nm, "AppStaticHeap") != 0) {
        LOG("[heap] CLAMPING oversized Switch request '%s' (%llu MiB -> auto-max)\n",
            nm, (unsigned long long)(req >> 20));
        c->x[0] = 0;
    }
    return 0;  // continue into f_2983e10
}

// Wii U MyDesign texture compaction overrides (reclaims ~62+ MiB in cScene!):
// MyDesign patterns are native 32x32 pixel art upscaled on Switch to 256x256/128x128 RGBA8
// across 818 pre-allocated slots in SceneBoot (f_168d3f0 -> f_168b860). Capping to 64x64
// (2x supersampled over 32x32) keeps crisp visuals on Wii U 720p while shrinking all 818 slots
// from ~82 MiB -> ~13.6 MiB!
// Wii U MyDesign 1x copy override for f_1690fc0 (4x CPU xBRZ-style pattern upscaler):
// Since MyDesign GPUMemBlocks are compacted to 32x32 (4 KiB) to save ~78 MiB of cScene,
// writing 4x-upscaled 128x128/256x256 pixels would overflow adjacent GPUMemBlockMgr headers!
// Copying native 32x32 (or 2x-downsampling 64x64 pro-designs) keeps every pixel inside 4 KiB.
static int hook_mydesign_copy_1x(Cpu *c) {
    uint64_t dst_ga = c->x[1];
    uint64_t src_ga = c->x[3];
    uint32_t src_w  = (uint32_t)c->x[5];
    uint32_t src_h  = (uint32_t)c->x[6];
    if (dst_ga >= GUEST_LO && dst_ga + 4096ull <= GUEST_HI &&
        src_ga >= GUEST_LO && src_w > 0u && src_h > 0u && src_w <= 256u && src_h <= 256u) {
        uint64_t src_bytes = (uint64_t)src_w * (uint64_t)src_h * 4ull;
        if (src_ga + src_bytes <= GUEST_HI) {
            uint32_t dst_w = (src_w > 32u) ? 32u : src_w;
            uint32_t dst_h = (src_h > 32u) ? 32u : src_h;
            for (uint32_t y = 0; y < dst_h; y++) {
                uint32_t sy = (src_h > 32u) ? ((y * src_h) / dst_h) : y;
                for (uint32_t x = 0; x < dst_w; x++) {
                    uint32_t sx = (src_w > 32u) ? ((x * src_w) / dst_w) : x;
                    uint32_t px = g_ld32(src_ga + ((uint64_t)sy * src_w + sx) * 4ull);
                    g_st32(dst_ga + ((uint64_t)y * dst_w + x) * 4ull, px);
                }
            }
        }
    }
    return 1;
}

static void hle_texdata_init_wrap(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x029d7540ull);
    if (c->x[30] == 0x0168b8bcull || c->x[30] == 0x0168ba00ull || c->x[30] == 0x0168bb30ull) {
        if ((uint32_t)c->x[3] > 32u) c->x[3] = 32u;
        if ((uint32_t)c->x[4] > 32u) c->x[4] = 32u;
    } else if (c->x[30] == 0x0167cc70ull || c->x[30] == 0x0167cd64ull) {
        if ((uint32_t)c->x[3] > 320u) c->x[3] = 320u;
        if ((uint32_t)c->x[4] > 180u) c->x[4] = 180u;
    } else if (c->x[30] == 0x0176b854ull &&
               (uint32_t)c->x[2] == 0x2bu && ((uint32_t)c->x[3] >= 512u || (uint32_t)c->x[4] >= 512u)) {
        // Halve ONLY GPU-only RGBA16F (fmt=0x2b) dynamic sky/env RTs (-8.72 MiB cScene!).
        // Never halve RGBA8/R8 textures at 0x0176b854 (e.g. CPU-uploaded terrain/grass maps & SysWorldAoSphere),
        // because CPU writes full unscaled dimensions and would overflow adjacent GPUMemBlock headers!
        c->x[3] = (uint32_t)c->x[3] >> 1;
        c->x[4] = (uint32_t)c->x[4] >> 1;
    } else if (c->x[30] == 0x02aade4cull || c->x[30] == 0x02aadef0ull) {
        if ((uint32_t)c->x[3] > 512u || (uint32_t)c->x[4] > 512u) {
            LOG("[gfx] capping Wii U shadow/depth map fmt=0x%x %ux%ux%u -> 512x512 (lr=0x%08llx)\n",
                (unsigned)c->x[2], (unsigned)c->x[3], (unsigned)c->x[4], (unsigned)c->x[5],
                (unsigned long long)c->x[30]);
            if ((uint32_t)c->x[3] > 512u) c->x[3] = 512u;
            if ((uint32_t)c->x[4] > 512u) c->x[4] = 512u;
        }
    } else if ((uint32_t)c->x[2] == 0x26u && (uint32_t)c->x[3] == 1536u && (uint32_t)c->x[4] == 1536u) {
        LOG("[gfx] capping Wii U D16 shadow map fmt=0x26 1536x1536 -> 768x768 (lr=0x%08llx)\n",
            (unsigned long long)c->x[30]);
        c->x[3] = 768u;
        c->x[4] = 768u;
    } else if ((uint32_t)c->x[3] >= 512u || (uint32_t)c->x[4] >= 512u) {
        static int s_big_tex_log = 0;
        if (s_big_tex_log < 30) {
            LOG("[gfx] big tex fmt=0x%x %ux%ux%u mips=%u (lr=0x%08llx)\n",
                (unsigned)c->x[2], (unsigned)c->x[3], (unsigned)c->x[4], (unsigned)c->x[5],
                (unsigned)c->x[6], (unsigned long long)c->x[30]);
            s_big_tex_log++;
        }
    }
    s_orig(c);
}

// Safe HLE for nn::hid::VibrationNode::Update (0x0535cec0):
// Wii U has no Switch HD Rumble motor nodes; skip walking the vibration node tree and hammering
// SDK mutexes / g_klock at 200 Hz while still advancing the global sample counter at 0x0625cf58.
static void hle_hid_vibration_node_update(Cpu *c) {
    (void)c;
    g_st8(0x0625cf58ull, (uint8_t)(g_ld8(0x0625cf58ull) + 1u));
}

// Reclaim 31.5 MiB in cSys: cap Framework swapchain 1920x1080 -> 1024x576,
// shrink dead nv::InitializeGraphics buffer 16 MiB -> 4 KiB (-16 MiB), and trim cmdbuf 4M -> 2M (1M retail).
static void hle_configure_framework_create_arg(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x0100bf50ull);
    uint64_t arg = c->x[1];
    s_orig(c);
    if (arg >= GUEST_LO && arg + 0x40ull <= GUEST_HI) {
        uint32_t orig_w = g_ld32(arg + 0x14ull);
        uint32_t orig_h = g_ld32(arg + 0x18ull);
        uint32_t orig_cb = g_ld32(arg + 0x28ull);
        uint32_t orig_nv = g_ld32(arg + 0x30ull);
        uint32_t cb_cap = is_retail_mem_mode() ? (1u << 20) : (2u << 20);
        if (orig_w > 1024u) g_st32(arg + 0x14ull, 1024u);
        if (orig_h > 576u)  g_st32(arg + 0x18ull, 576u);
        if (orig_cb > cb_cap) g_st32(arg + 0x28ull, cb_cap);
        if (orig_nv > 0x1000u)    g_st32(arg + 0x30ull, 0x1000u);
        LOG("[loader] configureFrameworkCreateArg: %ux%u->%ux%u cmdbuf=%uK->%uK nv_gfx=%uK->%uK\n",
            orig_w, orig_h, g_ld32(arg + 0x14ull), g_ld32(arg + 0x18ull),
            orig_cb >> 10, g_ld32(arg + 0x28ull) >> 10,
            orig_nv >> 10, g_ld32(arg + 0x30ull) >> 10);
    }
}

// Retail-only trim of ares::System decomp work buffer in AppPreSysHeap (0x0109ad60, virtual via vtable):
// Vanilla allocates 20 MiB (0x1400000) via operator new[] (lr=0x0109ada0); RomFS .szs/.zs decompression
// is already handled by our native C streaming decompressors (256 KiB scratch), so shrinking to 2 MiB
// (and updating mSize at [self+0x10]) safely reclaims +18 MiB inside cSys on retail 864 MiB hardware.
static volatile bool s_retail_shrink_ares_workbuf = false;

static void hle_ares_workbuf_init_wrap(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x0109ad60ull);
    uint64_t self = c->x[0];
    bool retail = is_retail_mem_mode();
    if (retail) s_retail_shrink_ares_workbuf = true;
    s_orig(c);
    if (retail) {
        s_retail_shrink_ares_workbuf = false;
        if (self >= GUEST_LO && self + 0x20ull <= GUEST_HI &&
            g_ld32(self + 0x10ull) == 0x1400000u) {
            g_st32(self + 0x10ull, 2u << 20);
            LOG("[heap] retail ares workbuf (0x0109ad60): 20 MiB -> 2 MiB (-18 MiB cSys, ptr=0x%08llx)\n",
                (unsigned long long)g_ld64(self + 0x18ull));
        }
    }
}

// Alias SaveMgr::init (0x01f30220) write-back shadow copies to their primary POD buffers (-25.4 MiB!).
// Copy #2 is strictly a memcpy snapshot for async SaveProc serialization; libc_hle memcpy short-circuits dst==src.
static uint64_t s_save_main_ptr = 0;
static uint64_t s_save_arch_ptr = 0;
static uint64_t s_save_pers_ptr = 0;

static void hle_op_new_save_alias(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x02967710ull);
    uint64_t lr = c->x[30];
    if (lr == 0x01f30290ull && s_save_main_ptr) {
        LOG("[heap] SaveMgr: aliasing main.dat shadow copy (-10.75 MiB) -> 0x%08llx\n", (unsigned long long)s_save_main_ptr);
        c->x[0] = s_save_main_ptr;
        return;
    }
    if (lr == 0x01f30438ull && s_save_arch_ptr) {
        LOG("[heap] SaveMgr: aliasing archive shadow copy (-11.27 MiB) -> 0x%08llx\n",
            (unsigned long long)s_save_arch_ptr);
        c->x[0] = s_save_arch_ptr;
        if (!acnh_bot_enabled()) {
            hle_unoverride(0x02967710ull);
            hle_unoverride(0x02967940ull);
        }
        return;
    }
    s_orig(c);
    if (lr == 0x01f30274ull) {
        s_save_main_ptr = c->x[0];
        if (acnh_bot_enabled()) acnh_bot_set_save_ptrs(s_save_main_ptr, s_save_pers_ptr);
    } else if (lr == 0x01f3041cull) s_save_arch_ptr = c->x[0];
}

static void hle_op_new_arr_save_alias(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x02967940ull);
    uint64_t lr = c->x[30];
    if (lr == 0x0109ada0ull && s_retail_shrink_ares_workbuf && c->x[0] == 0x1400000ull) {
        c->x[0] = 2ull << 20;
    }
    if (lr == 0x01f30368ull && s_save_pers_ptr) {
        LOG("[heap] SaveMgr: aliasing personal[8] shadow copy (-3.37 MiB) -> 0x%08llx\n", (unsigned long long)s_save_pers_ptr);
        c->x[0] = s_save_pers_ptr;
        return;
    }
    s_orig(c);
    if (lr == 0x01f302b4ull) {
        s_save_pers_ptr = c->x[0];
        if (acnh_bot_enabled()) acnh_bot_set_save_ptrs(s_save_main_ptr, s_save_pers_ptr);
    }
}

// W23: Synchronous Save-Write Dispatch on AcnhMain to eliminate TOCTOU main.dat Region #2 hash
// corruption when SaveMgr shadow buffers are aliased (shadow == live). Save-loads (bits [2:0])
// remain async on SaveProcThread, while save-writes (bits [5:3]) run SaveProc::executeSave
// (0x01fb3010) synchronously on AcnhMain (fs_wiiu.c already commits writes asynchronously on Core 2).
static void hle_save_thread_push_job(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x010d45c0ull);
    if (__builtin_expect(c->x[30] != 0x01faf278ull, 1)) {
        if (s_orig) s_orig(c);
        return;
    }
    uint64_t job_ga = c->x[1];
    if (job_ga >= GUEST_LO && job_ga + 0x10ull <= GUEST_HI) {
        uint64_t del_ga = g_ld64(job_ga + 0x08ull);
        if (del_ga >= GUEST_LO && del_ga + 0x18ull <= GUEST_HI) {
            uint64_t save_proc_ga = g_ld64(del_ga + 0x08ull);
            uint64_t method_ga    = g_ld64(del_ga + 0x10ull);
            if (method_ga == 0x01fb2f10ull &&
                save_proc_ga >= GUEST_LO && save_proc_ga + 0x10ull <= GUEST_HI) {
                uint64_t req_ga = g_ld64(save_proc_ga + 0x08ull);
                if (req_ga >= GUEST_LO && req_ga + 0x08ull <= GUEST_HI) {
                    uint64_t req_flags = g_ld64(req_ga);
                    if ((req_flags & 0x38ull) != 0ull) {
                        static GuestFn s_exec_save = NULL;
                        if (!s_exec_save) s_exec_save = dispatch_lookup(0x01fb3010ull);
                        if (s_exec_save) {
                            LOG("[save] sync write on AcnhMain req_flags=0x%llx\n",
                                (unsigned long long)req_flags);
                            uint64_t saved_lr = c->x[30];
                            uint64_t saved_x0 = c->x[0];
                            c->x[0] = save_proc_ga;
                            s_exec_save(c);
                            c->x[0]  = saved_x0;
                            c->x[30] = saved_lr;
                            return;
                        }
                    }
                }
            }
        }
    }
    if (s_orig) s_orig(c);
}
static void hle_sead_thread_ctor_wrap(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x029a2aa0ull);
    uint32_t stack_sz = (uint32_t)c->x[6];
    uint64_t lr = c->x[30];
    // Never clamp core sead::TaskMgr / DelegateThread stacks inside cSys (lr=0x029a3404 / 0x029b7220):
    // clamping those 1 MiB -> 256 KiB overflows into adjacent heap/malloc_arena during boot!
    // Still clamp oversized (> 512 KiB) non-cSys worker stacks (e.g. ares workers lr=0x031ffac8 in AppStaticHeap, saving 1.5 MiB).
    if (lr != 0x029a3404ull && lr != 0x029b7220ull && stack_sz > 0x80000u && stack_sz <= 0x400000u) {
        uint32_t cap = (lr == 0x02ca7284ull) ? 0x80000u : 0x40000u;
        LOG("[heap] clamping sead::Thread stack %u KiB -> %u KiB (heap=0x%08llx, lr=0x%08llx)\n",
            stack_sz >> 10, cap >> 10, (unsigned long long)c->x[2], (unsigned long long)lr);
        c->x[6] = cap;
    }
    s_orig(c);
}

static void hle_gpumemblock_alloc_wrap(Cpu *c) {
    static GuestFn s_orig = NULL;
    static int s_logged = 0;
    static int s_big_logged = 0;
    if (!s_orig) s_orig = dispatch_lookup(0x029c3d10ull);
    if (c->x[30] == 0x0168b928ull && s_logged < 2) {
        LOG("[gpu-mem] MyDesign GPUMemBlock::alloc size=0x%llx heap=0x%llx align=0x%llx attr=0x%llx\n",
            (unsigned long long)c->x[1], (unsigned long long)c->x[2],
            (unsigned long long)c->x[3], (unsigned long long)c->x[4]);
        s_logged++;
    } else if (c->x[1] >= (512ull << 10) && s_big_logged < 40) {
        LOG("[gpu-mem] BIG alloc size=%llu KiB (0x%llx) heap=0x%llx align=0x%llx attr=0x%llx lr=0x%08llx\n",
            (unsigned long long)(c->x[1] >> 10), (unsigned long long)c->x[1],
            (unsigned long long)c->x[2], (unsigned long long)c->x[3],
            (unsigned long long)c->x[4], (unsigned long long)c->x[30]);
        s_big_logged++;
    }
    s_orig(c);
}

// ============================================================================
// O(15000) cached override for ItemFilterSet::applyPredicate (0x011af3a0)
// Eliminates 120x redundant recomputation of ItemInfo + ItemKind in f_1a1bb10
// (1,800,000 -> 15,000 item evaluations; ~31s saved on Cemu 2.6 / Wii U).
// ============================================================================
static void hle_item_filter_apply_fast(Cpu *c) {
    uint64_t set_ga  = c->x[0];
    uint64_t pred_ga = c->x[1];

    // Fast-path only for standard ItemBitFlagSet (vtable 0x040c61e8) +
    // ItemKindPredicate (vtable 0x040c62a8 -> f_1a10170). Fallback otherwise.
    if (set_ga < GUEST_LO || pred_ga < GUEST_LO ||
        g_ld64(set_ga)  != 0x040c61e8ull ||
        g_ld64(pred_ga) != 0x040c62a8ull) {
        GuestFn orig = dispatch_lookup(0x011af3a0ull);
        orig(c);
        return;
    }

    static int16_t  s_kind_cache[15000];
    static bool     s_kind_ready      = false;
    static uint64_t s_cached_param    = 0;
    static uint64_t s_cached_kind_arr = 0;
    static uint32_t s_cached_kind_cnt = 0;

    uint64_t item_param = g_ld64(g_ld64(0x042f3f40ull)); // *(u64*)0x0454cdc8
    uint64_t kind_tbl   = g_ld64(0x042f0a60ull);         // 0x0450a1a0
    uint32_t kind_cnt   = kind_tbl ? g_ld32(kind_tbl) : 0u;
    uint64_t kind_arr   = kind_tbl ? g_ld64(kind_tbl + 8ull) : 0ull;

    if (!s_kind_ready ||
        item_param != s_cached_param ||
        kind_arr   != s_cached_kind_arr ||
        kind_cnt   != s_cached_kind_cnt) {
        uint64_t saved_sp = c->sp;
        c->sp = (saved_sp - 0x40ull) & ~0xFull;
        uint64_t ref_ga  = c->sp + 0x00ull; // 8-byte ItemRef
        uint64_t info_ga = c->sp + 0x10ull; // 24-byte ItemInfo

        for (uint32_t i = 0; i < 15000u; i++) {
            c->x[0] = set_ga;
            c->x[1] = i;
            c->x[8] = ref_ga;
            guest_call(c, 0x01a0f5e0ull);

            c->x[0] = ref_ga;
            guest_call(c, 0x01f58d00ull);
            if ((c->x[0] & 1ull) == 0) {
                s_kind_cache[i] = -1;
                continue;
            }

            c->x[0] = info_ga;
            c->x[1] = ref_ga;
            guest_call(c, 0x01a9c290ull);

            uint64_t row = g_ld64(info_ga + 0x10ull);
            uint16_t k;
            if (!row) {
                k = 0x71u;
            } else {
                c->x[0] = row;
                guest_call(c, 0x02665ea0ull);
                uint32_t row_idx = (uint32_t)c->x[0];
                if (row_idx < kind_cnt && kind_arr) {
                    uint16_t raw_k = g_ld16(kind_arr + (uint64_t)row_idx * 2ull);
                    k = (raw_k <= 0x77u) ? raw_k : 0u;
                } else {
                    k = 0u;
                }
            }
            s_kind_cache[i] = (int16_t)k;
        }

        c->sp             = saved_sp;
        s_cached_param    = item_param;
        s_cached_kind_arr = kind_arr;
        s_cached_kind_cnt = kind_cnt;
        s_kind_ready      = true;
    }

    uint32_t target_kind = g_ld32(pred_ga + 8ull);
    uint64_t bits_ga     = set_ga + 8ull;
    for (uint32_t w = 0; w < 15000u; w += 32u) {
        uint32_t end = (w + 32u <= 15000u) ? (w + 32u) : 15000u;
        uint32_t clr_mask = 0u, set_mask = 0u;
        for (uint32_t i = w; i < end; i++) {
            int16_t k = s_kind_cache[i];
            uint32_t bit = 1u << (i & 31u);
            if (k < 0) clr_mask |= bit;
            else if ((uint32_t)k == target_kind) set_mask |= bit;
        }
        if (clr_mask | set_mask) {
            uint64_t word_ga = bits_ga + ((uint64_t)(w >> 5) << 2);
            g_st32(word_ga, (g_ld32(word_ga) & ~clr_mask) | set_mask);
        }
    }
}

// ============================================================================
// Wii U 720p GsysCreateArg wrapper for App::System::configureGsysCreateArg
// (0x01009540, called virtually via vtable+0xe0 from f_2c74760).
// 1) Caps Docked/max display size from 1920x1080 -> 1280x720 (Wii U native TV),
//    saving ~13.8 MiB on the 3 swapchain buffers + 2.25x on all dynamic RTs.
// 2) Clamps DynamicTextureAllocator pool 0 (76 MiB -> 24 MiB) and pool 1
//    (32 MiB -> 8 MiB) so pool 0 ACTUALLY SUCCEEDS inside cGfx (fixing the 100%
//    NULL agl::RenderDisplay(color) dereference at guest_va=0x84!).
// ============================================================================
static void dyn_tex_scale_dims_to_wiiu(uint32_t fmt, uint32_t *w_io, uint32_t *h_io,
                                     uint64_t lr, const char *tag) {
    uint32_t w = *w_io;
    uint32_t h = *h_io;
    uint32_t nw = w;
    uint32_t nh = h;
    if (w == 1280u && h == 720u) {
        nw = 1024u;
        nh = 576u;
    } else if (w == 640u && h == 360u) {
        nw = 512u;
        nh = 288u;
    } else if (w == 320u && h == 180u) {
        nw = 256u;
        nh = 144u;
    } else if (w == 1536u && h == 1536u && fmt == 0x26u) {
        // Halve 1536x1536 D16 shadow map -> 768x768 (4x less Latte fillrate & fits in MEM1 eDRAM)
        nw = 768u;
        nh = 768u;
    } else if (w > 1024u && h > 576u && (w * 9u == h * 16u)) {
        // Scale any larger 16:9 RT (e.g. 1920x1080) consistently to 1024x576;
        // leave square shadow maps, UI atlases, and non-16:9 textures untouched.
        nw = 1024u;
        nh = 576u;
    }
    if (nw != w || nh != h) {
        static int s_log = 0;
        if (s_log < 24) {
            LOG("[gfx] %s: scaling %ux%u -> %ux%u (fmt=%u lr=0x%08llx)\n",
                tag, (unsigned)w, (unsigned)h, (unsigned)nw, (unsigned)nh,
                (unsigned)fmt, (unsigned long long)lr);
            s_log++;
        }
        *w_io = nw;
        *h_io = nh;
    }
}

static void dyn_tex_check_pool_oom(const Cpu *c, const char *tag,
                                   uint32_t w, uint32_t h, uint32_t fmt, uint32_t type, uint64_t lr) {
    uint64_t tex = c->x[0];
    bool oom = (tex == 0ull) ||
               (tex >= GUEST_LO && tex + 0xa8ull <= GUEST_HI && g_ld64(tex + 0xa0ull) == 0ull);
    if (oom) {
        static int s_fail = 0;
        if (s_fail < 24) {
            LOG("[gfx] %s POOL0 OOM! tex=0x%08llx w=%u h=%u fmt=%u type=%u lr=0x%08llx\n",
                tag, (unsigned long long)tex, (unsigned)w, (unsigned)h,
                (unsigned)fmt, (unsigned)type, (unsigned long long)lr);
            s_fail++;
        }
    }
}

static void hle_dyn_tex_alloc_wrap(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x02a08280ull);
    uint32_t w = (uint32_t)c->x[4], h = (uint32_t)c->x[5], fmt = (uint32_t)c->x[3];
    uint64_t lr = c->x[30];
    dyn_tex_scale_dims_to_wiiu(fmt, &w, &h, lr, "DynTexAlloc");
    c->x[4] = w;
    c->x[5] = h;
    s_orig(c);
    dyn_tex_check_pool_oom(c, "DynTexAlloc", w, h, fmt, 1u, lr);
}

// Intercepts DynamicTextureAllocator::allocImpl (0x02a08370), called cross-RPL by ALL 6 overloads
// (0x02a087e0, 0x02a088d0, 0x02a089b0, 0x02a08a20, 0x02a08a90, 0x02a08b00):
// x4 = fmt, w5 = tex_type, w6 = width, w7 = height -> returns TextureData* with mBlock at +0xa0.
static void hle_dyn_tex_alloc_impl_wrap(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x02a08370ull);
    uint32_t fmt = (uint32_t)c->x[4], type = (uint32_t)c->x[5];
    uint32_t w   = (uint32_t)c->x[6], h    = (uint32_t)c->x[7];
    uint64_t lr  = c->x[30];
    dyn_tex_scale_dims_to_wiiu(fmt, &w, &h, lr, "DynTexAllocImpl");
    c->x[6] = w;
    c->x[7] = h;
    s_orig(c);
    dyn_tex_check_pool_oom(c, "DynTexAllocImpl", w, h, fmt, type, lr);
}

// Defensive guard on agl::detail::MemoryPool::free (0x02a23130), called cross-RPL by
// DynamicTextureAllocator::free (0x02a08b90 -> lr=0x02a08c64): if Pool0 OOM left tex->mBlock == 0,
// passing x1 == 0 into f_2a23130 inserts bogus node 0x68 into mFreeList and hangs forever (or DSI on Wii U).
static void hle_agl_mempool_free_wrap(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x02a23130ull);
    uint64_t blk = c->x[1];
    if (blk < GUEST_LO || blk >= GUEST_HI) {
        static int s_guard_log = 0;
        if (s_guard_log < 16) {
            LOG("[gfx] GUARD: MemoryPool::free(bad_blk=0x%08llx) skipped (pool=0x%08llx lr=0x%08llx)\n",
                (unsigned long long)blk, (unsigned long long)c->x[0], (unsigned long long)c->x[30]);
            s_guard_log++;
        }
        return;
    }
    s_orig(c);
}

// Intercepts cross-RPL shadow map DynamicTextureAllocator wrapper at 0x02a6dbc0
// (called from acnh_main_7:0x02b26150 -> 0x02aa11d0 -> 0x02a6dbc0, which otherwise
// calls 0x02a08280 directly inside acnh_main_6 bypassing hle_override(0x02a08280)).
// Scales 1536x1536 D16 shadow map -> 768x768 (4,608 KiB -> 1,152 KiB: fits in MEM1 eDRAM!).
static void hle_shadow_dyntex_wrap(Cpu *c) {
    static GuestFn s_orig = NULL;
    static int s_logged = 0;
    if (!s_orig) s_orig = dispatch_lookup(0x02a6dbc0ull);
    uint64_t obj = c->x[0];
    if (obj >= GUEST_LO && obj + 0x100ull <= GUEST_HI) {
        uint32_t w = g_ld32(obj + 0x68ull);
        uint32_t h = g_ld32(obj + 0x88ull);
        if (w == 1536u && h == 1536u) {
            g_st32(obj + 0x68ull, 768u);
            g_st32(obj + 0x88ull, 768u);
            if (s_logged < 4) {
                LOG("[gfx] DepthShadow(0x02a6dbc0): scaled 1536x1536 -> 768x768 (obj=0x%08llx lr=0x%08llx)\n",
                    (unsigned long long)obj, (unsigned long long)c->x[30]);
                s_logged++;
            }
        }
    }
    s_orig(c);
}

// Retail-only trim of agl::lyr::Renderer::initialize (0x02a2a130, cross-RPL from 0x02b4dc04):
// Vanilla CreateArg requests cmd_size=4 MiB ([arg+0x98], x2 displays x3 buffers = 24 MiB) and
// ctrl_size=1 MiB ([arg+0xa0], x3 = 3 MiB) = 27 MiB inside cGfx. Peak NVN command memory per frame
// is ~330 KiB, so capping to 1 MiB cmd (6 MiB total) + 256 KiB ctrl (0.75 MiB total) safely reclaims
// +20.25 MiB in cGfx on retail 864 MiB hardware while preserving 2 MiB/frame command headroom.
static void hle_agl_renderer_init_wrap(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x02a2a130ull);
    uint64_t arg = c->x[1];
    if (is_retail_mem_mode() && arg >= GUEST_LO && arg + 0xb0ull <= GUEST_HI) {
        uint64_t orig_cmd  = g_ld64(arg + 0x98ull);
        uint64_t orig_ctrl = g_ld64(arg + 0xa0ull);
        if (orig_cmd > (1ull << 20))     g_st64(arg + 0x98ull, 1ull << 20);
        if (orig_ctrl > (256ull << 10))  g_st64(arg + 0xa0ull, 256ull << 10);
        LOG("[gfx] retail agl::lyr::Renderer::init: cmd=%lluK->%lluK ctrl=%lluK->%lluK (-20.25 MiB cGfx)\n",
            (unsigned long long)(orig_cmd >> 10), (unsigned long long)(g_ld64(arg + 0x98ull) >> 10),
            (unsigned long long)(orig_ctrl >> 10), (unsigned long long)(g_ld64(arg + 0xa0ull) >> 10));
    }
    s_orig(c);
}

static void hle_configure_gsys_create_arg(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x01009540ull);
    uint64_t arg = c->x[1];
    s_orig(c);
    if (arg >= GUEST_LO && arg + 0x100ull <= GUEST_HI) {
        const bool retail = is_retail_mem_mode();
        uint32_t w0 = g_ld32(arg + 0x20ull), h0 = g_ld32(arg + 0x24ull);
        uint32_t w1 = g_ld32(arg + 0x60ull), h1 = g_ld32(arg + 0x64ull);
        uint64_t p_work = g_ld64(arg + 0xa0ull);
        uint64_t p0     = g_ld64(arg + 0xa8ull);
        uint64_t p1     = g_ld64(arg + 0xb0ull);
        LOG("[gfx] configureGsysCreateArg vanilla: disp0=%ux%u disp1=%ux%u work=%lluM pool0=%lluM pool1=%lluM\n",
            w0, h0, w1, h1,
            (unsigned long long)(p_work >> 20),
            (unsigned long long)(p0 >> 20),
            (unsigned long long)(p1 >> 20));
        if (w1 > 1024u) g_st32(arg + 0x60ull, 1024u);
        if (h1 > 576u)  g_st32(arg + 0x64ull, 576u);
        if (w0 > 1024u) g_st32(arg + 0x20ull, 1024u);
        if (h0 > 576u)  g_st32(arg + 0x24ull, 576u);
        // Retail: agl::WorkHeap watermark used = 0K (8M -> 512K, -7.5M); DynTex pool0=23.5M (+4.5M so cCharaMake 3D preview+icons NEVER exhaust pool0!).
        uint64_t work_cap = retail ? (512ull << 10) : (8ull << 20);
        uint64_t p0_cap   = retail ? ((23ull << 20) + (512ull << 10)) : (30ull << 20);
        if (p_work > work_cap) g_st64(arg + 0xa0ull, work_cap);
        if (p0 > p0_cap)       g_st64(arg + 0xa8ull, p0_cap);
        if (p1 > (6ull << 20)) g_st64(arg + 0xb0ull, 6ull << 20);
        LOG("[gfx] configureGsysCreateArg Wii U 576p+CAS (%s): disp0=%ux%u disp1=%ux%u work=%lluM pool0=%lluM pool1=%lluM\n",
            retail ? "retail" : "cemu",
            g_ld32(arg + 0x20ull), g_ld32(arg + 0x24ull),
            g_ld32(arg + 0x60ull), g_ld32(arg + 0x64ull),
            (unsigned long long)(g_ld64(arg + 0xa0ull) >> 20),
            (unsigned long long)(g_ld64(arg + 0xa8ull) >> 20),
            (unsigned long long)(g_ld64(arg + 0xb0ull) >> 20));
    }
}

// ============================================================================
// Wii U UnitHeap clamp for sead::UnitHeap::tryCreateWithBlockNum (0x0298a750,
// called cross-RPL via rt_call from ActorHeapMgr::init f_1040390 in main_p0).
// Vanilla Switch reserves 640*384K (240M) + 64*128K (8M) + 56*1M (56M) = 304M
// inside cScene! Clamping to 32/16/8 blocks (22M total) lets EventFlowSystemActorMgr
// and all scene actors spawn cleanly inside Wii U cScene (62 MiB).
// ============================================================================
static uint64_t g_current_scene_heap   = 0;
static uint64_t g_ui_stage_heap        = 0;
static uint64_t g_ui_stage_parent_heap = 0; // UIStageHeap (~12.8 MiB idle on MainField!)
static uint64_t g_large_unit_heap      = 0;

static void hle_unit_heap_try_create_wrap(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x0298a750ull);

    uint32_t block_size = (uint32_t)c->x[0];
    uint32_t block_num  = (uint32_t)c->x[1];
    uint64_t name_ss    = c->x[2];
    uint64_t parent     = c->x[4];

    char nm[64];
    nm[0] = '\0';
    if (name_ss >= GUEST_LO && name_ss + 16ull <= GUEST_HI) {
        uint64_t sptr = g_ld64(name_ss + 8ull);
        if (sptr >= GUEST_LO && sptr + 64ull <= GUEST_HI) {
            const char *src = (const char *)g_cptr(sptr);
            size_t n = 0;
            while (n < sizeof(nm) - 1 && src[n]) { nm[n] = src[n]; n++; }
            nm[n] = '\0';
        }
    }

    uint32_t orig_size = block_size;
    uint32_t orig_num  = block_num;
    if (strcmp(nm, "Main") == 0 && block_size == 0x60000u && block_num > 4u) {
        if (parent >= GUEST_LO && parent < GUEST_HI) g_current_scene_heap = parent;
        block_num = 4u;
    } else if (strcmp(nm, "Small") == 0 && block_size == 0x20000u && block_num > 2u) {
        block_num = 2u;
    } else if (strcmp(nm, "Large") == 0 && block_size == 0x100000u && block_num > 1u) {
        block_num = 1u;
    } else if (is_retail_mem_mode() && nm[0] == '\0' && parent == 0) {
        // Offline enl::NetworkUse multiplayer packet UnitHeaps (3.85 MiB -> ~1.3 MiB on retail, letting NetworkUse fit in 4.5M with 1M reserved)
        if (block_num == 700u && block_size >= 1024u && block_size <= 2048u)      block_num = 128u;
        else if (block_num == 70u && block_size >= 8192u && block_size <= 12288u) block_num = 24u;
        else if (block_num == 10u && block_size >= 65536u && block_size <= 81920u) block_num = 4u;
        else if (block_num == 5u && block_size >= 300000u && block_size <= 360000u) block_num = 2u;
    } else if ((uint64_t)block_size * (uint64_t)block_num > (32ull << 20) && block_size > 0) {
        block_num = (uint32_t)((16ull << 20) / block_size);
        if (block_num < 4u) block_num = 4u;
    }

    if (block_num != orig_num || block_size != orig_size) {
        LOG("[heap] clamping UnitHeap '%s' (%u x %u KiB = %llu MiB -> %u x %u KiB = %llu.%02llu MiB, parent=0x%08llx)\n",
            nm, orig_num, orig_size >> 10,
            (unsigned long long)(((uint64_t)orig_size * orig_num) >> 20),
            block_num, block_size >> 10,
            (unsigned long long)(((uint64_t)block_size * block_num) >> 20),
            (unsigned long long)((((uint64_t)block_size * block_num) & 0xFFFFFull) * 100ull >> 20),
            (unsigned long long)parent);
        c->x[0] = block_size;
        c->x[1] = block_num;
    } else if ((uint64_t)block_size * (uint64_t)block_num >= (512ull << 10)) {
        LOG("[heap] UnitHeap::tryCreateWithBlockNum('%s', %u x %u KiB = %llu.%02llu MiB, parent=0x%08llx)\n",
            nm, block_num, block_size >> 10,
            (unsigned long long)(((uint64_t)block_size * block_num) >> 20),
            (unsigned long long)((((uint64_t)block_size * block_num) & 0xFFFFFull) * 100ull >> 20),
            (unsigned long long)parent);
    }

    s_orig(c);
    if (strcmp(nm, "Large") == 0 && c->x[0] >= GUEST_LO && c->x[0] < GUEST_HI) {
        g_large_unit_heap = c->x[0];
    }
}

// Track ActorHeap sub-heaps created by ActorHeapMgr (lr=0x01040860) in the active Scene
// so compact Wii U actor sub-heaps (e.g. 64 KiB FieldActor) never waste 15+ MiB of empty space
// yet transparently spill any oversized allocation (e.g. 10-submesh river/cliff tiles) into Scene!
#define MAX_ACTOR_HEAPS 4096
static uint64_t g_actor_heaps[MAX_ACTOR_HEAPS];
static uint32_t g_actor_heap_cnt = 0;

// Track every ActorAlloc block that spilled into g_current_scene_heap or g_ui_stage_parent_heap
// using a compact dense array (12B/entry = 384 KiB) + O(1) open-addressed 65536-slot hash index
// (128 KiB, backward-shift deletion -> zero tombstones, O(1) free() lookup, 256 KiB less RAM!).
#define MAX_SCENE_SPILLS    32768u
#define SCENE_SPILL_HT_CAP  65536u
#define SCENE_SPILL_HT_MASK (SCENE_SPILL_HT_CAP - 1u)

typedef struct {
    uint32_t scene_heap;
    uint32_t owner_heap;
    uint32_t ptr;
} SceneSpillEntry;

static SceneSpillEntry g_scene_spills[MAX_SCENE_SPILLS];
static uint16_t        g_spill_ht[SCENE_SPILL_HT_CAP]; // 0 = empty, else dense_idx + 1
static uint32_t        g_scene_spill_cnt = 0;
static uint32_t        g_scene_spill_freed_total = 0;
static uint32_t        g_spill_min_ga = ~0u;
static uint32_t        g_spill_max_ga = 0u;

static inline uint32_t spill_hash(uint32_t ptr) {
    uint32_t h = (ptr >> 4) ^ (ptr >> 15);
    return (h * 2654435761u) & SCENE_SPILL_HT_MASK;
}

// Caller holds g_actor_heap_lock. Removes hash slot `hole` via Knuth backward-shift deletion.
static void spill_ht_delete_slot_locked(uint32_t hole) {
    uint32_t cur = (hole + 1u) & SCENE_SPILL_HT_MASK;
    while (g_spill_ht[cur] != 0u) {
        uint32_t cur_ptr = g_scene_spills[g_spill_ht[cur] - 1u].ptr;
        uint32_t home = spill_hash(cur_ptr);
        if (((cur - home) & SCENE_SPILL_HT_MASK) >= ((cur - hole) & SCENE_SPILL_HT_MASK)) {
            g_spill_ht[hole] = g_spill_ht[cur];
            hole = cur;
        }
        cur = (cur + 1u) & SCENE_SPILL_HT_MASK;
    }
    g_spill_ht[hole] = 0u;
}

// Caller holds g_actor_heap_lock. Removes dense index `idx` (whose hash slot is `ht_slot`).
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
    // Publish with release so concurrent free() acquire preserves prior min/max bounds.
    __atomic_store_n(&g_scene_spill_cnt, last, __ATOMIC_RELEASE);
    if (last == 0u) {
        __atomic_store_n(&g_spill_min_ga, ~0u, __ATOMIC_RELAXED);
        __atomic_store_n(&g_spill_max_ga, 0u, __ATOMIC_RELAXED);
    }
}

// Caller holds g_actor_heap_lock. Finds hash slot for dense index `idx` and erases it.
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
    if (!scene_heap || !owner_heap || !ptr || !g_actor_heap_lock) return;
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
        g_spill_ht[slot] = (uint16_t)(idx + 1u);
        // Expand [g_spill_min_ga, g_spill_max_ga] BEFORE release-publishing incremented count
        // so lock-free fast-path in hle_exp_heap_free_wrap can never miss a freshly spilled ptr.
        if (p32 < g_spill_min_ga) __atomic_store_n(&g_spill_min_ga, p32, __ATOMIC_RELAXED);
        if (p32 > g_spill_max_ga) __atomic_store_n(&g_spill_max_ga, p32, __ATOMIC_RELAXED);
        __atomic_store_n(&g_scene_spill_cnt, idx + 1u, __ATOMIC_RELEASE);
    }
    wiiu_mutex_unlock(g_actor_heap_lock);
}

static void scene_spill_remove_ptr(uint64_t ptr) {
    if (!ptr || !g_actor_heap_lock) return;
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

static void actor_heap_reset(void) {
    if (!g_actor_heap_lock) return;
    wiiu_mutex_lock(g_actor_heap_lock);
    g_actor_heap_cnt = 0;
    __atomic_store_n(&g_scene_spill_cnt, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_spill_min_ga, ~0u, __ATOMIC_RELAXED);
    __atomic_store_n(&g_spill_max_ga, 0u, __ATOMIC_RELAXED);
    memset(g_spill_ht, 0, sizeof(g_spill_ht));
    wiiu_mutex_unlock(g_actor_heap_lock);
}

static void actor_heap_register(uint64_t h) {
    if (!h || !g_actor_heap_lock) return;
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
    if (!h || !g_actor_heap_lock) return;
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

static bool actor_heap_is_tracked(uint64_t h) {
    if (!h || !g_actor_heap_lock) return false;
    wiiu_mutex_lock(g_actor_heap_lock);
    bool found = false;
    for (uint32_t i = 0; i < g_actor_heap_cnt; i++) {
        if (g_actor_heaps[i] == h) { found = true; break; }
    }
    wiiu_mutex_unlock(g_actor_heap_lock);
    return found;
}

static bool heap_contains_ptr(uint64_t h, uint64_t p) {
    if (!h || !p || h < GUEST_LO || h + 0x40ull > GUEST_HI) return false;
    uint64_t s = g_ld64(h + 0x30ull);
    uint64_t z = g_ld64(h + 0x38ull);
    return (p >= s && p < s + z);
}

// Drain and free all spill records whose `scene_heap == target_heap` using stack-local 128-entry
// batches, NEVER holding `g_actor_heap_lock` while invoking guest `sead::ExpHeap::free`!
static void scene_spill_drain_target_heap(Cpu *c, GuestFn orig_free, uint64_t target_heap) {
    if (!target_heap || !orig_free || !g_actor_heap_lock || g_scene_spill_cnt == 0u) return;
    uint32_t target32 = (uint32_t)target_heap;
    uint64_t batch_p[128];
    for (;;) {
        uint32_t nfree = 0;
        wiiu_mutex_lock(g_actor_heap_lock);
        uint32_t i = 0;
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
                c->x[0] = target_heap;
                c->x[1] = batch_p[k];
                orig_free(c);
            }
        }
    }
}

static void hle_exp_heap_try_alloc_wrap(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x029847e0ull);
    uint64_t heap  = c->x[0];
    uint64_t sz    = c->x[1];
    uint64_t align = c->x[2];
    s_orig(c);
    if (c->x[0] != 0) return;
    // Spill StageUI child sub-heaps ONLY into StageUI itself (keeps nn::ui2d isInclude() valid!).
    if (g_ui_stage_heap != 0 && heap != g_ui_stage_heap && heap_contains_ptr(g_ui_stage_heap, heap)) {
        c->x[0] = g_ui_stage_heap;
        c->x[1] = sz;
        c->x[2] = align;
        s_orig(c);
        return;
    }
    // Check O(1) lock-free heap_contains_ptr() BEFORE actor_heap_is_tracked()!
    if (g_current_scene_heap != 0 &&
        (heap == g_current_scene_heap || heap_contains_ptr(g_current_scene_heap, heap) || actor_heap_is_tracked(heap))) {
        static uint32_t s_spill_cnt = 0;
        static uint64_t s_spill_bytes = 0;
        uint64_t dst_heap = 0;
        if (heap != g_current_scene_heap) {
            c->x[0] = g_current_scene_heap;
            c->x[1] = sz;
            c->x[2] = align;
            s_orig(c);
            if (c->x[0] != 0) dst_heap = g_current_scene_heap;
        }
        // On MainField, UIStageHeap has ~12.8 MiB completely idle (only CharaMake uses it!).
        // If Scene itself fills up (e.g. building 3 Tents + Campfire + 600+ island actors),
        // transparently borrow from idle UIStageHeap and return cleanly on free()/destroy()!
        if (c->x[0] == 0 && g_ui_stage_parent_heap != 0 && heap != g_ui_stage_parent_heap) {
            c->x[0] = g_ui_stage_parent_heap;
            c->x[1] = sz;
            c->x[2] = align;
            s_orig(c);
            if (c->x[0] != 0) dst_heap = g_ui_stage_parent_heap;
        }
        if (c->x[0] != 0 && dst_heap != 0) {
            if (dst_heap != heap) {
                scene_spill_record(dst_heap, heap, c->x[0]);
            }
            s_spill_cnt++;
            s_spill_bytes += sz;
            if (s_spill_cnt <= 8u || (s_spill_cnt % 2000u) == 0u) {
                LOG("[heap] ActorAlloc spill #%u (active=%u freed=%u total=%llu.%02lluM -> %s)\n",
                    (unsigned)s_spill_cnt, (unsigned)g_scene_spill_cnt,
                    (unsigned)g_scene_spill_freed_total,
                    (unsigned long long)(s_spill_bytes >> 20),
                    (unsigned long long)((s_spill_bytes & 0xFFFFFull) * 100ull >> 20),
                    (dst_heap == g_ui_stage_parent_heap) ? "UIStageHeap" : "Scene");
            }
        }
    }
}

// Event-driven font atlas sync: nn::font::TextureCache writes glyph bitmaps directly into the
// 2-8 MiB linear atlas in UpdateTextureCache (0x029076f0) & commits them in CompleteTextureCache
// (0x02908200) without calling nvnMemoryPoolFlushMappedRange. gx2_tex_notify_font_atlas_updated()
// flushes Core 2's D-cache (DCFlushRange) on the atlas before bumping s_font_atlas_write_gen,
// eliminating 100% of per-frame hashing (lsync: 4.7ms -> 0.00ms Cemu / 32.1ms -> 0.00ms Wii U)
// and preventing stale Core 2 cache lines from leaving newly plotted Cyrillic glyphs blank!
extern void gx2_tex_notify_font_atlas_updated(void);

// PowerPC Espresso & Cemu-2.6-safe 32-bit atomic inc/dec (rA=0 hardcoded, "=&b" excludes r0 for addi).
static inline uint32_t loader_atomic_inc_u32(volatile uint32_t *ptr) {
#ifdef __WIIU__
    uint32_t tmp;
    __asm__ __volatile__(
        "lwsync\n"
        "1: lwarx  %0, 0, %2\n"
        "   addi   %0, %0, 1\n"
        "   stwcx. %0, 0, %2\n"
        "   bne-   1b\n"
        "   isync\n"
        : "=&b"(tmp), "+m"(*ptr)
        : "b"(ptr)
        : "cc", "memory");
    return tmp;
#else
    return __atomic_add_fetch(ptr, 1u, __ATOMIC_ACQ_REL);
#endif
}

static inline uint32_t loader_atomic_dec_u32(volatile uint32_t *ptr) {
#ifdef __WIIU__
    uint32_t tmp;
    __asm__ __volatile__(
        "lwsync\n"
        "1: lwarx  %0, 0, %2\n"
        "   addi   %0, %0, -1\n"
        "   stwcx. %0, 0, %2\n"
        "   bne-   1b\n"
        "   isync\n"
        : "=&b"(tmp), "+m"(*ptr)
        : "b"(ptr)
        : "cc", "memory");
    return tmp;
#else
    return __atomic_sub_fetch(ptr, 1u, __ATOMIC_ACQ_REL);
#endif
}

// Track active UpdateTextureCache batches so GetGlyph & CompleteTextureCache NEVER clear
// FlagMask_Plotting (0x02) after charWidth (+0x4c) is written but BEFORE leftBearing (+0x4e),
// ascent (+0x50), atlas pixels, and DCFlushRange/gx2_tex_notify_font_atlas_updated() finish!
static volatile uint32_t s_font_update_in_flight = 0u;
static volatile uint32_t s_font_update_epoch     = 0u;

static bool font_node_in_need_plot_list(uint64_t tc, uint64_t nd) {
    if (nd < GUEST_LO || nd + 0x10ull > GUEST_HI) return false;
    // nn::util::IntrusiveList unlink self-links node->prev = node->next = node (O(1) fast path).
    if (g_ld64(nd) == nd && g_ld64(nd + 8ull) == nd) return false;
    if (tc < GUEST_LO || tc + 0x60ull > GUEST_HI) return false;
    uint64_t sent = tc + 0x50ull;
    uint64_t cur  = g_ld64(sent + 8ull);
    for (uint32_t g = 0u; cur != sent && cur >= GUEST_LO && cur + 0x10ull <= GUEST_HI && g < 8192u; g++) {
        if (cur == nd) return true;
        cur = g_ld64(cur + 8ull);
    }
    return false;
}

static bool font_node_plot_done(uint64_t tc, uint64_t nd) {
    if (__atomic_load_n(&s_font_update_in_flight, __ATOMIC_ACQUIRE) != 0u) return false;
    if (g_ld16(nd + 0x4cu) == 0u) return false;
    if (font_node_in_need_plot_list(tc, nd)) return false;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    // Re-check in_flight after reading node state to close the TOCTOU window where
    // UpdateTextureCache started mid-check and wrote charWidth before bearing/ascent/pixels.
    if (__atomic_load_n(&s_font_update_in_flight, __ATOMIC_ACQUIRE) != 0u) return false;
    return true;
}

static void font_wait_update_in_flight_bounded(uint64_t timeout_ns) {
    if (__atomic_load_n(&s_font_update_in_flight, __ATOMIC_ACQUIRE) == 0u) return;
    uint64_t t0 = wiiu_time_ns();
    kernel_block_begin();
    while (__atomic_load_n(&s_font_update_in_flight, __ATOMIC_ACQUIRE) != 0u &&
           (wiiu_time_ns() - t0) < timeout_ns) {
        wiiu_sleep_ns(200000ull);
    }
    kernel_sched_point();
}

static void hle_font_update_tex_cache_wrap(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x029076f0ull);
    loader_atomic_inc_u32(&s_font_update_in_flight);
    s_orig(c);
    gx2_tex_notify_font_atlas_updated();
    __atomic_thread_fence(__ATOMIC_RELEASE);
    loader_atomic_inc_u32(&s_font_update_epoch);
    loader_atomic_dec_u32(&s_font_update_in_flight);
}

// W22/W23: CompleteTextureCache's tail 0x02904170 clears FlagMask_Plotting (0x02) on EVERY
// glyph node, including nodes still queued on the need-plot list (tc+0x50) OR already unlinked
// by an in-flight UpdateTextureCache. Wait briefly for any active UpdateTextureCache batch to
// finish rasterizing & flushing before completing, then re-mark still-queued nodes as Plotting.
static void hle_font_complete_tex_cache_wrap(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x02908200ull);
    uint64_t tc = c->x[0];
    font_wait_update_in_flight_bounded(50000000ull);
    s_orig(c);
    font_wait_update_in_flight_bounded(50000000ull);
    if (tc >= GUEST_LO && tc + 0x80u <= GUEST_HI) {
        uint64_t sent = tc + 0x50u;
        uint64_t n    = g_ld64(sent + 8u);
        for (uint32_t g = 0u; n != sent && n >= GUEST_LO && n + 0x40u <= GUEST_HI && g < 8192u; g++) {
            uint8_t *f = (uint8_t *)g_cptr(n + 0x38u);
            *f = (uint8_t)(*f | 0x02u);
            n = g_ld64(n + 8u);
        }
    }
    gx2_tex_notify_font_atlas_updated();
}


// W22/W23: ScalableFont::GetGlyph (0x02904a70) substitutes SPACE (returns 1) for any glyph node still
// flagged Plotting (0x02). On Wii U the Core-2 rasterizer lags the Switch by frames, and nn::font never
// retries, so whole pages lost letters. Wait until s_font_update_in_flight == 0 AND the node is fully
// rasterized & atlas-flushed (never clearing 0x02 merely because charWidth +0x4c became non-zero while
// UpdateTextureCache is still writing leftBearing/ascent/pixels/DCFlushRange), then clear 0x02 & retry.
static void hle_font_get_glyph_w22(Cpu *c) {
    static GuestFn s_orig = NULL;
    static uint32_t s_fixed = 0u, s_waited = 0u, s_failed = 0u;
    static uint64_t s_budget_win_ns = 0ull, s_budget_used_ns = 0ull;
    if (!s_orig) s_orig = dispatch_lookup(0x02904a70ull);
    uint64_t a0 = c->x[0], a1 = c->x[1], a2 = c->x[2], a3 = c->x[3], lr = c->x[30];
    s_orig(c);
    uint64_t ret = c->x[0];
    uint32_t cp  = (uint32_t)a2;
    if (__builtin_expect(ret == 0u || cp <= 0x20u, 1)) {
        return;
    }
    uint64_t self = a0;
    uint64_t tc = (self >= GUEST_LO && self + 0x34ull <= GUEST_HI) ? g_ld64(self + 0x10ull) : 0ull;
    uint32_t nd = 0u;
    if (tc >= GUEST_LO && tc + 0x80ull <= GUEST_HI) {
        c->x[0] = tc; c->x[1] = cp; c->x[2] = g_ld32(self + 0x18ull); c->x[3] = g_ld16(self + 0x32ull);
        hle_font_tc_find_glyph_node(c);
        nd = (uint32_t)c->x[0];
    }
    bool retried = false;
    uint32_t epoch0 = __atomic_load_n(&s_font_update_epoch, __ATOMIC_ACQUIRE);
    if (nd >= GUEST_LO && nd + 0x52u <= GUEST_HI) {
        volatile uint8_t *fl = (volatile uint8_t *)g_cptr(nd + 0x38u);
        if ((*fl & 0x40u) == 0u && (*fl & 0x02u) != 0u) {
            if (!font_node_plot_done(tc, (uint64_t)nd)) {
                uint64_t now = wiiu_time_ns();
                if (now - s_budget_win_ns > 33000000ull) { s_budget_win_ns = now; s_budget_used_ns = 0ull; }
                uint32_t infl0 = __atomic_load_n(&s_font_update_in_flight, __ATOMIC_ACQUIRE);
                if (infl0 != 0u || s_budget_used_ns < 24000000ull) {
                    uint64_t t0 = now;
                    kernel_block_begin();
                    while ((*fl & 0x40u) == 0u) {
                        if (font_node_plot_done(tc, (uint64_t)nd)) break;
                        uint32_t infl = __atomic_load_n(&s_font_update_in_flight, __ATOMIC_ACQUIRE);
                        if ((*fl & 0x02u) == 0u && infl == 0u) break;
                        uint64_t elapsed = wiiu_time_ns() - t0;
                        // Give an actively running UpdateTextureCache up to 50 ms to finish completely;
                        // if no batch has started yet, bound idle wait to 12 ms so we never stall/deadlock.
                        if (infl != 0u) {
                            if (elapsed >= 50000000ull) break;
                        } else {
                            if (elapsed >= 12000000ull) break;
                        }
                        wiiu_sleep_ns(200000ull);
                    }
                    kernel_sched_point();
                    s_budget_used_ns += wiiu_time_ns() - t0;
                    s_waited++;
                }
            }
            bool ready = ((*fl & 0x40u) == 0u) &&
                         (font_node_plot_done(tc, (uint64_t)nd) ||
                          ((*fl & 0x02u) == 0u &&
                           __atomic_load_n(&s_font_update_in_flight, __ATOMIC_ACQUIRE) == 0u));
            if (ready) {
                __atomic_thread_fence(__ATOMIC_ACQUIRE);
                if ((*fl & 0x02u) != 0u) {
                    *fl = (uint8_t)(*fl & ~0x02u);
                }
                c->x[0] = a0; c->x[1] = a1; c->x[2] = a2; c->x[3] = a3; c->x[30] = lr;
                s_orig(c);
                ret = c->x[0];
                retried = true;
                if (ret == 0u) s_fixed++; else s_failed++;
            } else {
                s_failed++;
            }
        }
    }
    if ((s_fixed + s_failed) <= 8u || ((s_fixed + s_failed) % 200u) == 0u) {
        uint32_t epoch1 = __atomic_load_n(&s_font_update_epoch, __ATOMIC_ACQUIRE);
        LOG("[font] W23 glyph U+%04X retried=%u ret=%u node=%08x fl=%02x nw=%u ep=%u->%u infl=%u fixed=%u waited=%u failed=%u\n", cp,
            (unsigned)retried, (unsigned)ret, nd, (nd >= GUEST_LO && nd + 0x50u <= GUEST_HI) ? (unsigned)g_ld8(nd + 0x38u) : 0xffu,
            (nd >= GUEST_LO && nd + 0x50u <= GUEST_HI) ? (unsigned)g_ld16(nd + 0x4cu) : 0u,
            (unsigned)epoch0, (unsigned)epoch1,
            (unsigned)__atomic_load_n(&s_font_update_in_flight, __ATOMIC_RELAXED),
            (unsigned)s_fixed, (unsigned)s_waited, (unsigned)s_failed);
    }
    c->x[0] = ret; c->x[1] = a1; c->x[2] = a2; c->x[3] = a3; c->x[30] = lr;
}

static void hle_exp_heap_free_wrap(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x02985370ull);
    uint64_t heap = c->x[0];
    uint64_t ptr  = c->x[1];
    if (ptr && heap >= GUEST_LO && heap + 0x40ull <= GUEST_HI && !heap_contains_ptr(heap, ptr)) {
        if (g_current_scene_heap != 0 && heap != g_current_scene_heap && heap_contains_ptr(g_current_scene_heap, ptr)) {
            heap = g_current_scene_heap;
            c->x[0] = heap;
        } else if (g_ui_stage_heap != 0 && heap != g_ui_stage_heap && heap_contains_ptr(g_ui_stage_heap, ptr)) {
            heap = g_ui_stage_heap;
            c->x[0] = heap;
        } else if (g_ui_stage_parent_heap != 0 && heap != g_ui_stage_parent_heap && heap_contains_ptr(g_ui_stage_parent_heap, ptr)) {
            heap = g_ui_stage_parent_heap;
            c->x[0] = heap;
        }
    }
    // Lock-free fast-path: only acquire g_actor_heap_lock if freeing from a spill destination
    // heap AND ptr falls inside the active spilled address envelope [g_spill_min_ga, g_spill_max_ga].
    if (ptr &&
        ((g_current_scene_heap != 0 && heap == g_current_scene_heap) ||
         (g_ui_stage_parent_heap != 0 && heap == g_ui_stage_parent_heap)) &&
        __atomic_load_n(&g_scene_spill_cnt, __ATOMIC_RELAXED) > 0u) {
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t p32 = (uint32_t)ptr;
        uint32_t lo  = __atomic_load_n(&g_spill_min_ga, __ATOMIC_RELAXED);
        uint32_t hi  = __atomic_load_n(&g_spill_max_ga, __ATOMIC_RELAXED);
        if (p32 >= lo && p32 <= hi) {
            scene_spill_remove_ptr(ptr);
        }
    }
    s_orig(c);
}

static void hle_exp_heap_destroy_wrap(Cpu *c) {
    static GuestFn s_orig_destroy = NULL;
    static GuestFn s_orig_free    = NULL;
    if (!s_orig_destroy) s_orig_destroy = dispatch_lookup(0x02984220ull);
    if (!s_orig_free)    s_orig_free    = dispatch_lookup(0x02985370ull);
    uint64_t owner     = c->x[0];
    uint64_t cur_scene = g_current_scene_heap;
    uint64_t cur_ui    = g_ui_stage_parent_heap;
    uint64_t o_start = 0, o_end = 0;
    if (owner >= GUEST_LO && owner + 0x40ull <= GUEST_HI) {
        o_start = g_ld64(owner + 0x30ull);
        o_end   = o_start + g_ld64(owner + 0x38ull);
    }
    bool is_scene_destroy = (owner != 0 && owner == cur_scene);
    bool track_cleanup    = (owner != 0 && !is_scene_destroy && cur_scene != 0 &&
                             g_actor_heap_lock != NULL && g_scene_spill_cnt > 0u &&
                             o_start != 0);

    heap_diag_destroying(owner, o_start, o_end);

    // Run ~ExpHeap() & IDisposer destructors FIRST while all spilled blocks are still valid!
    s_orig_destroy(c);
    uint64_t ret = c->x[0];

    // Remove destroyed heap (and any sub-heaps in [o_start, o_end)) from tracking tables immediately!
    if (owner) {
        actor_heap_unregister(owner, o_start, o_end);
        untrack_heap_ptr(owner, o_start, o_end);
        if (owner == g_ui_stage_heap)        g_ui_stage_heap = 0;
        if (owner == g_ui_stage_parent_heap) g_ui_stage_parent_heap = 0;
        if (owner == g_char_anim_arena)      g_char_anim_arena = 0;
    }

    if (is_scene_destroy) {
        // Scene is destroyed: free ALL spills that borrowed from persistent UIStageHeap so it NEVER leaks!
        if (cur_ui != 0 && cur_ui != owner && g_scene_spill_cnt > 0u) {
            scene_spill_drain_target_heap(c, s_orig_free, cur_ui);
        }
        if (g_current_scene_heap == owner) {
            g_current_scene_heap = 0;
        }
        actor_heap_reset();
    } else if (track_cleanup && cur_scene == g_current_scene_heap && g_scene_spill_cnt > 0u) {
        // Collect matching spill pointers into a stack-local batch and UNLOCK g_actor_heap_lock
        // BEFORE invoking guest s_orig_free(c) (prevents AB-BA deadlock with ExpHeap's CS!).
        uint64_t batch_h[128];
        uint64_t batch_p[128];
        uint32_t cur_scene32 = (uint32_t)cur_scene;
        uint32_t cur_ui32    = (uint32_t)cur_ui;
        uint32_t owner32     = (uint32_t)owner;
        uint32_t os32        = (uint32_t)o_start;
        uint32_t oe32        = (uint32_t)o_end;
        for (;;) {
            uint32_t nfree = 0;
            wiiu_mutex_lock(g_actor_heap_lock);
            uint32_t i = 0;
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
                    c->x[0] = batch_h[k];
                    c->x[1] = batch_p[k];
                    s_orig_free(c);
                }
            }
        }
    }
    c->x[0] = ret;
}

static uint64_t g_for_xlink_asset   = 0;
static uint64_t g_for_xlink_ares_hm = 0;

// Allow ares::ResourceMgr::destroyHeap (lr=0x031f3d08) to recognize ResourceUnit ExpHeaps that spilled
// from StaticResUnitMgr/ResUnitMgr/ForXLinkAsset into ResMgr_CompWeak (or StaticResUnitMgr -> ResUnitMgr)
// so they are properly destroyed on unload instead of leaking 7..12+ MiB across scenes!
static void hle_exp_heap_is_include_wrap(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x02984520ull);
    uint64_t self = c->x[0];
    uint64_t ptr  = c->x[1];
    uint64_t lr   = c->x[30];
    s_orig(c);
    if ((c->x[0] & 1ull) == 0 && lr == 0x031f3d08ull &&
        ((g_res_mgr_comp_weak != 0 &&
          (self == g_static_res_unit_mgr || self == g_res_unit_mgr ||
           (g_for_xlink_asset != 0 && self == g_for_xlink_asset)) &&
          heap_contains_ptr(g_res_mgr_comp_weak, ptr)) ||
         (g_res_unit_mgr != 0 && self == g_static_res_unit_mgr &&
          heap_contains_ptr(g_res_unit_mgr, ptr)))) {
        c->x[0] = 1ull;
    }
}

static uint64_t g_res_mgr          = 0;
static uint64_t g_static_ares_hm   = 0;
static uint64_t g_res_unit_ares_hm = 0;

// W23: Invoke ares::HeapMgr::tryEvictUnused (0x031eb230) on a target ares::HeapMgr while
// preserving complete guest Cpu state across nested calls. When try_lock is true (used for
// cross-manager sibling eviction while the caller holds its own ares_hm+0x70 CS), acquire
// hm+0x70 via non-blocking tryLock (0x029a25b0) so AB-BA deadlock is impossible.
static bool ares_hm_evict_unused_once(Cpu *c, uint64_t hm, uint64_t req_bytes, bool try_lock) {
    if (hm < GUEST_LO || hm + 0xc0ull > GUEST_HI) return false;
    if (g_ld32(hm + 0x68ull) == 0u) return false; // unused list empty
    Cpu saved_cpu = *c;
    if (try_lock) {
        c->x[0] = hm + 0x70ull;
        guest_call(c, 0x029a25b0ull); // sead::CriticalSection::tryLock
        if ((c->x[0] & 1ull) == 0ull) {
            *c = saved_cpu;
            return false;
        }
    }
    c->x[0] = hm;
    c->x[1] = req_bytes;
    guest_call(c, 0x031eb230ull);
    if (try_lock) {
        c->x[0] = hm + 0x70ull;
        guest_call(c, 0x029a25c0ull); // sead::CriticalSection::unlock
    }
    *c = saved_cpu;
    return true;
}

static uint32_t ares_hm_drain_unused(Cpu *c, uint64_t hm, uint32_t max_iters) {
    if (hm < GUEST_LO || hm + 0xc0ull > GUEST_HI) return 0u;
    uint32_t evicted = 0u;
    for (uint32_t it = 0u; it < max_iters; it++) {
        uint32_t before_cnt = g_ld32(hm + 0x68ull);
        if (before_cnt == 0u) break;
        if (!ares_hm_evict_unused_once(c, hm, 0x10000000ull, false)) break;
        uint32_t after_cnt = g_ld32(hm + 0x68ull);
        if (after_cnt >= before_cnt) break; // remaining entries are still referenced
        evicted += (before_cnt - after_cnt);
    }
    return evicted;
}

// The unpacked shader archive owns live reflection/member tables, even when its cache entry
// looks weak. Only the compressed source copy may be discarded by this memory-pressure path.
static bool res_mgr_weak_name_evictable(const char *name) {
    if (!name || !name[0]) return false;
    if (strncmp(name, "Shader/", 7u) != 0) return true;
    size_t n = strlen(name);
    return (n >= 4u && strcmp(name + n - 4u, ".szs") == 0) ||
           (n >= 3u && strcmp(name + n - 3u, ".zs") == 0);
}

// Invoke ResMgr::clearCache(res_mgr, table_idx=2 [ResMgr_CompWeak], &SafeString(target_name), NULL)
// at 0x02c8b740 (acquires/releases ResMgr+0x23e0 CriticalSection natively in guest code).
static void res_mgr_evict_comp_weak_name(Cpu *c, uint64_t res_mgr, uint64_t nm_ss, const char *target_name) {
    if (!res_mgr || !res_mgr_weak_name_evictable(target_name)) return;
    if (nm_ss < GUEST_LO || nm_ss + 8ull > GUEST_HI) return;
    uint64_t saved_sp = c->sp;
    uint64_t ss_addr  = (saved_sp - 128ull) & ~15ull;
    if (ss_addr < GUEST_LO || saved_sp > GUEST_HI) return;

    uint64_t ss_vtable = g_ld64(nm_ss);
    if (ss_vtable < GUEST_LO || ss_vtable >= GUEST_HI) return;

    // This is a C-side utility, not a guest function call: its only output is the cache mutation.
    // Preserve the interrupted allocation's result and all registers across nested guest calls.
    Cpu saved_cpu = *c;

    memset(g_ptr(ss_addr), 0, 128u);
    g_st64(ss_addr + 0x00ull, ss_vtable);
    g_st64(ss_addr + 0x08ull, ss_addr + 0x18ull);
    g_st32(ss_addr + 0x10ull, 96u); // mBufferSize for BufferedSafeString/FixedSafeString vtables
    char *dst = (char *)g_ptr(ss_addr + 0x18ull);
    size_t n = 0;
    while (n < 95u && target_name[n]) {
        dst[n] = target_name[n];
        n++;
    }
    dst[n] = '\0';

    c->sp   = ss_addr;
    c->x[0] = res_mgr;
    c->x[1] = 2ull; // ResMgr_CompWeak hash table
    c->x[2] = ss_addr;
    c->x[3] = 0ull;
    guest_call(c, 0x02c8b740ull);
    *c = saved_cpu;
}

// Scan ResMgr's 100-bucket CompWeak hash table (res_mgr + 0x1608, 0x18B/bucket) under its native
// CriticalSection (res_mgr + 0x23e0) to pick a stale cached archive name to evict.
static bool res_mgr_find_comp_weak_victim(Cpu *c, uint64_t res_mgr, const char *skip_nm,
                                          const char *prev_cand, char out_name[96]) {
    out_name[0] = '\0';
    if (!res_mgr || res_mgr < GUEST_LO || res_mgr + 0x2420ull > GUEST_HI) return false;
    Cpu saved_cpu = *c;
    c->x[0] = res_mgr + 0x23e0ull;
    guest_call(c, 0x029a25a0ull); // sead::CriticalSection::lock

    int best_prio = -1;
    for (uint32_t b = 0u; b < 100u; b++) {
        uint64_t bucket = res_mgr + 0x1608ull + (uint64_t)b * 0x18ull;
        uint64_t node   = g_ld64(bucket + 0x08ull);
        uint32_t guard  = 0u;
        while (node != bucket && node >= GUEST_LO && node + 0x18ull <= GUEST_HI && guard++ < 64u) {
            uint64_t entry = g_ld64(node + 0x10ull);
            node = g_ld64(node + 0x08ull);
            if (entry < GUEST_LO || entry + 0x1b8ull > GUEST_HI) continue;
            uint64_t sp = g_ld64(entry + 0x68ull);
            if (sp < GUEST_LO || sp + 96ull > GUEST_HI) continue;
            const char *src = (const char *)g_cptr(sp);
            if (!src[0]) continue;
            char tmp[96];
            size_t n = 0;
            while (n < sizeof(tmp) - 1u && src[n]) { tmp[n] = src[n]; n++; }
            tmp[n] = '\0';
            if (!res_mgr_weak_name_evictable(tmp)) continue;
            if ((skip_nm && strcmp(tmp, skip_nm) == 0) ||
                (prev_cand && prev_cand[0] && strcmp(tmp, prev_cand) == 0)) {
                continue;
            }
            int prio = 0;
            if (strncmp(tmp, "Shader/", 7) == 0)      prio = 3; // Park_UBER_All.Nin_NX_NVN.szs (23.15 MiB!)
            else if (strncmp(tmp, "Effect/", 7) == 0) prio = 2;
            else                                      prio = 1;
            if (prio > best_prio) {
                best_prio = prio;
                memcpy(out_name, tmp, n + 1u);
                if (best_prio == 3) break;
            }
        }
        if (best_prio == 3) break;
    }

    c->x[0] = res_mgr + 0x23e0ull;
    guest_call(c, 0x029a25c0ull); // sead::CriticalSection::unlock
    bool found = (out_name[0] != '\0');
    // In particular, unlock leaves x0 = res_mgr + 0x2400 (nn::os::Mutex flags at that address
    // begin with 0x101). Returning that as a failed allocation's x0 fabricated a non-null heap,
    // which later ResourceFactory::create tried to allocate through and branched to address 0.
    *c = saved_cpu;
    if (!found) {
        static uint32_t s_no_victim;
        uint32_t n = ++s_no_victim;
        if (n <= 8u || (n % 100u) == 0u) {
            LOG("[heap] CompWeak no-victim #%u: preserved allocation result=%08llx lr=%08llx request='%s'\n",
                (unsigned)n, (unsigned long long)c->x[0], (unsigned long long)c->x[30],
                skip_nm ? skip_nm : "?");
        }
    }
    return found;
}

// Always-on ExpHeap::tryCreate wrapper (0x02983e10):
//  1. Tracks StaticResUnitMgr, ResUnitMgr, and active Scene ExpHeap pointers.
//  2. When ActorHeapMgr::alloc (lr=0x01040860) exhausts our compact Wii U UnitHeaps (e.g. NpcPartsTops / 52+ FieldActors),
//     cleanly falls back to a compact ExpHeap from the active Scene heap (with dynamic overflow into Scene!).
//  3. When ares::ResourceMgr (lr=0x031eb174) overflows StaticResUnitMgr/ResUnitMgr (e.g. seasonal trees + UnitIcon* +
//     CharactorAnimation), cleanly spills into idle post-boot ResMgr_CompWeak (~22 MiB free, zero extra MEM2!).
static void hle_exp_heap_try_create_wrap(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x02983e10ull);
    uint64_t req    = c->x[0];
    uint64_t nm_ss  = c->x[1];
    uint64_t parent = c->x[2];
    uint64_t arg3   = c->x[3];
    uint64_t arg4   = c->x[4];
    uint64_t arg5   = c->x[5];
    uint64_t lr     = c->x[30];
    char nm[96];
    nm[0] = '\0';
    if (nm_ss >= GUEST_LO && nm_ss + 16ull <= GUEST_HI) {
        uint64_t sp = g_ld64(nm_ss + 8ull);
        if (sp >= GUEST_LO && sp + 96ull <= GUEST_HI) {
            const char *src = (const char *)g_cptr(sp);
            size_t n = 0;
            while (n < sizeof(nm) - 1 && src[n]) { nm[n] = src[n]; n++; }
            nm[n] = '\0';
        }
    }
    if ((lr == 0x02c8abdcull || lr == 0x02c8ad08ull) &&
        g_res_mgr == 0 && g_res_mgr_comp_weak != 0 && parent == g_res_mgr_comp_weak &&
        c->x[19] >= GUEST_LO && c->x[19] + 0x2420ull <= GUEST_HI &&
        g_ld64(c->x[19] + 0x338ull) == parent) {
        g_res_mgr = c->x[19];
    }
    // Prevent low-priority bulk preloads (35 MiB of UnitIcon* + 13 MiB of Fence*) from filling
    // StaticResUnitMgr, and keep distant outer-horizon FldOutSea* tiles out of ResUnitMgr so
    // Player/NPC/Building/Furniture models always fit cleanly inside Wii U RAM.
    if (lr == 0x031eb174ull) {
        uint64_t ares_hm_cap = c->x[20];
        if (ares_hm_cap >= GUEST_LO && ares_hm_cap + 0xc0ull <= GUEST_HI &&
            g_ld64(ares_hm_cap + 0x20ull) == parent) {
            if (g_static_res_unit_mgr != 0 && parent == g_static_res_unit_mgr) {
                g_static_ares_hm = ares_hm_cap;
            } else if (g_res_unit_mgr != 0 && parent == g_res_unit_mgr) {
                g_res_unit_ares_hm = ares_hm_cap;
            } else if (g_for_xlink_asset != 0 && parent == g_for_xlink_asset) {
                g_for_xlink_ares_hm = ares_hm_cap;
            }
        }
        if (g_static_res_unit_mgr != 0 && parent == g_static_res_unit_mgr) {
            // On retail Wii U (29 MiB StaticResUnitMgr), also skip bulk boot-preload of the 8 FldUnitRoad*
            // terraforming path overlays (-11.61 MiB) so core island terrain (26.1M) + trees/flowers fit cleanly.
            if ((strncmp(nm, "Model/UnitIcon", 14) == 0 && strstr(nm, "Tent") == NULL) ||
                strncmp(nm, "Model/Fence", 11) == 0 ||
                (is_retail_mem_mode() && strncmp(nm, "Model/FldUnitRoad", 17) == 0)) {
                c->x[0] = 0;
                return;
            }
        } else if (g_res_unit_mgr != 0 && parent == g_res_unit_mgr) {
            // W26: Block distant outer-horizon sea-floor tiles (Model/FldOutSea*, 52 files) AND
            // boot-preloaded Park Bg Collision variants (Model/FldOut*_pbc, 84 files = 4.48 MiB across all map templates),
            // while keeping ALL 20 visual beach/rock/airport/river strips (Model/FldOutS*/E*/W*/N*.Nin_NX_NVN)!
            if (strncmp(nm, "Model/FldOutSea", 15) == 0 ||
                (strncmp(nm, "Model/FldOut", 12) == 0 && strstr(nm, "_pbc") != NULL)) {
                c->x[0] = 0;
                return;
            }
        }
    }
    s_orig(c);

    // Fallback when ActorHeapMgr::alloc (lr=0x01040860) hits UnitHeap exhaustion:
    // allocate a compact ExpHeap from g_current_scene_heap (any oversized actor alloc transparently spills into Scene!).
    // Never spill ActorHeaps into ResUnitMgr so 3D island models (Airport, Resident Services Tent, NPCs) stay uncontended!
    if (c->x[0] == 0 && lr == 0x01040860ull && g_current_scene_heap != 0) {
        static uint32_t s_fb_cnt = 0;
        uint64_t fb_sz = 0x4000ull; // 16 KiB default (transparently spills overflow into Scene!)
        if (strcmp(nm, "FieldActor") == 0 ||
            strcmp(nm, "FtrActor") == 0 ||
            strcmp(nm, "InsectFieldActor") == 0 ||
            strcmp(nm, "ShellfishFieldActor") == 0 ||
            strcmp(nm, "FishFieldActor") == 0 ||
            strcmp(nm, "StructureDoorActor") == 0)          fb_sz = 0x2000ull;  // 8 KiB (500+ actors spill overflow directly to Scene -> saves ~8 MiB!)
        else if (strncmp(nm, "NpcParts", 8) == 0)          fb_sz = 0x4000ull;  // 16 KiB
        else if (strncmp(nm, "PlayerParts", 11) == 0)      fb_sz = 0x4000ull;  // 16 KiB
        else if (strcmp(nm, "NpcActorMgr") == 0)           fb_sz = 0x8000ull;  // 32 KiB
        else if (strcmp(nm, "FtrActorMgr") == 0)           fb_sz = 0x20000ull; // 128 KiB
        else if (strcmp(nm, "EventFlowSystemActor") == 0)  fb_sz = 0x4000ull;  // 16 KiB
        else if (strncmp(nm, "Camera", 6) == 0)            fb_sz = 0x4000ull;  // 16 KiB
        else if (strncmp(nm, "Object", 6) == 0)            fb_sz = 0x4000ull;  // 16 KiB
        else if (strcmp(nm, "FgActorMulti") == 0)          fb_sz = 0x108000ull; // 1056 KiB (1000 KiB UniformBlock)
        else if (parent == g_large_unit_heap)              fb_sz = 0x10000ull; // 64 KiB for Large actors (spills to Scene + ChildHeap fallback!)
        uint64_t dst_parent = g_current_scene_heap;
        c->x[0] = fb_sz;
        c->x[1] = nm_ss;
        c->x[2] = dst_parent;
        c->x[3] = arg3;
        c->x[4] = arg4;
        c->x[5] = arg5;
        s_orig(c);
        if (c->x[0] == 0 && g_ui_stage_parent_heap != 0 && g_ui_stage_parent_heap != dst_parent) {
            dst_parent = g_ui_stage_parent_heap;
            c->x[0] = fb_sz;
            c->x[1] = nm_ss;
            c->x[2] = dst_parent;
            c->x[3] = arg3;
            c->x[4] = arg4;
            c->x[5] = arg5;
            s_orig(c);
        }
        if (c->x[0] != 0) {
            s_fb_cnt++;
            if (s_fb_cnt <= 12u || (s_fb_cnt % 50u) == 0u) {
                LOG("[heap] ActorHeap fallback #%u '%s' (%llu KiB from 0x%08llx) -> 0x%08llx\n",
                    (unsigned)s_fb_cnt, nm, (unsigned long long)(fb_sz >> 10),
                    (unsigned long long)dst_parent, (unsigned long long)c->x[0]);
            }
        }
    }

    // Fallback when a sub-heap (e.g. ActorHelperBone lr=0x01040df0, ActorCloth(ReplaceCollidable) lr=0x01031464)
    // tries to create a size=0 child inside a full ActorHeap: create it in g_current_scene_heap (or UIStageHeap)!
    if (c->x[0] == 0 && req == 0 && g_current_scene_heap != 0 &&
        (parent == 0 || (parent != g_current_scene_heap &&
         (heap_contains_ptr(g_current_scene_heap, parent) ||
          (g_ui_stage_parent_heap != 0 && heap_contains_ptr(g_ui_stage_parent_heap, parent)))))) {
        uint64_t child_parent = g_current_scene_heap;
        c->x[0] = 0x4000ull; // 16 KiB (spills into Scene/UIStageHeap if needed)
        c->x[1] = nm_ss;
        c->x[2] = child_parent;
        c->x[3] = arg3;
        c->x[4] = arg4;
        c->x[5] = arg5;
        s_orig(c);
        if (c->x[0] == 0 && g_ui_stage_parent_heap != 0 && g_ui_stage_parent_heap != child_parent) {
            child_parent = g_ui_stage_parent_heap;
            c->x[0] = 0x4000ull;
            c->x[1] = nm_ss;
            c->x[2] = child_parent;
            c->x[3] = arg3;
            c->x[4] = arg4;
            c->x[5] = arg5;
            s_orig(c);
        }
        if (c->x[0] != 0) {
            actor_heap_register(c->x[0]);
            LOG("[heap] ChildHeap fallback '%s' (16 KiB from %s) -> 0x%08llx\n",
                nm, (child_parent == g_ui_stage_parent_heap) ? "UIStageHeap" : "Scene",
                (unsigned long long)c->x[0]);
        }
    }

    // When ares::HeapMgr::tryCreateHeap (lr=0x031eb174) fails on StaticResUnitMgr/ResUnitMgr:
    //   1. FIRST run ares's own native LRU eviction (f_31eb230) so unused cached heaps in BOTH
    //      mHeap and any previously spilled ResMgr_CompWeak heaps are properly destroyed!
    //      (Decoupled from allow_spill so flowers/roads/fences/insects also trigger LRU eviction!)
    //   2. Retry parent mHeap so evicted space in StaticResUnitMgr/ResUnitMgr is reused first.
    //   3. ONLY if parent STILL cannot fit req after full LRU eviction, spill into idle post-boot
    //      ResMgr_CompWeak (~16.6+ MiB free inside cRes=70M budget!).
    if (c->x[0] == 0 && lr == 0x031eb174ull && g_res_mgr_comp_weak != 0 &&
        parent >= GUEST_LO && parent + 0x30ull <= GUEST_HI) {
        uint64_t pnp = g_ld64(parent + 0x28ull);
        const char *pnm = (pnp >= GUEST_LO && pnp < GUEST_HI) ? (const char *)g_cptr(pnp) : "";
        if (strcmp(pnm, "StaticResUnitMgr") == 0 || strcmp(pnm, "ResUnitMgr") == 0 ||
            strcmp(pnm, "ForXLinkAsset") == 0 || strncmp(nm, "EventFlow/", 10) == 0) {
            static uint32_t s_res_evict_ok = 0;
            static uint32_t s_res_spill = 0;
            static uint64_t s_res_spill_bytes = 0;
            bool is_xlink_asset = (strcmp(pnm, "ForXLinkAsset") == 0);
            bool is_uniticon  = (strncmp(nm, "Model/UnitIcon", 14) == 0 && strstr(nm, "Tent") == NULL);
            bool is_fence     = (strncmp(nm, "Model/Fence", 11) == 0 &&
                                 strcmp(nm, "Model/FenceShareTexture.Nin_NX_NVN") != 0);
            bool is_road      = (strncmp(nm, "Model/FldUnitRoad", 17) == 0);
            // W26: Allow ALL visual beaches (FldOutS*/E*/W*/N*), flowers (PltFlw*), FenceShareTexture,
            // and UnitIconTentSet to spill cleanly into ResMgr_CompWeak if ever needed; only block FldOutSea*.
            bool is_fldout    = (strncmp(nm, "Model/FldOutSea", 15) == 0);
            bool is_insect    = (strncmp(nm, "Model/Insect", 12) == 0);
            bool is_char_anim = (strcmp(nm, "Model/CharactorAnimation.Nin_NX_NVN") == 0);
            // For ForXLinkAsset: always run LRU eviction, and only spill small (<= 256 KiB) event/stage .bars
            // (e.g. Event_Tutorials_Prologue1_Charactermaking.bars) so SoundEventLoader can never deadlock on OOM!
            // Allow Model/InsectShareTexture (49 KiB) and small Model/Insect* (<= 320 KiB) to spill into
            // ResMgr_CompWeak so insect loads never OOM ResUnitMgr while keeping large models evicted cleanly.
            bool allow_spill  = is_xlink_asset
                              ? (req <= (256ull << 10))
                              : (!is_uniticon && !is_fence && !is_road && !is_fldout &&
                                 (!is_insect || req <= (320ull << 10)));

            // Step 1 & 2: Invoke ares::HeapMgr::tryEvictUnused (0x031eb230) and retry parent first!
            // Always run LRU eviction (independent of allow_spill) so stale models are reclaimed cleanly.
            uint64_t ares_hm = c->x[20];
            if (ares_hm >= GUEST_LO && ares_hm + 0xc0ull <= GUEST_HI &&
                g_ld64(ares_hm + 0x20ull) == parent) {
                for (int tries = 0; tries < 64 && c->x[0] == 0; tries++) {
                    if (g_ld32(ares_hm + 0x68ull) == 0u) break; // unused list empty
                    c->x[0] = ares_hm;
                    c->x[1] = req;
                    guest_call(c, 0x031eb230ull);
                    c->x[0] = req;
                    c->x[1] = nm_ss;
                    c->x[2] = parent;
                    c->x[3] = arg3;
                    c->x[4] = arg4;
                    c->x[5] = arg5;
                    s_orig(c);
                    if (c->x[0] != 0) {
                        s_res_evict_ok++;
                        if (s_res_evict_ok <= 12u || is_char_anim || (s_res_evict_ok % 25u) == 0u) {
                            LOG("[heap] ResUnit LRU-evict fit #%u '%s' (%lluK in %s)\n",
                                (unsigned)s_res_evict_ok, nm, (unsigned long long)(req >> 10), pnm);
                        }
                        break;
                    }
                    // Also retry ResMgr_CompWeak periodically during eviction in case evicted heaps lived there!
                    if (allow_spill && !is_char_anim && (tries & 3) == 3) {
                        c->x[0] = req;
                        c->x[1] = nm_ss;
                        c->x[2] = g_res_mgr_comp_weak;
                        c->x[3] = arg3;
                        c->x[4] = arg4;
                        c->x[5] = arg5;
                        s_orig(c);
                        if (c->x[0] != 0) break;
                    }
                }
            }

            // Step 3: Post-eviction spill into ResMgr_CompWeak if parent is genuinely full of live models.
            // Reserve a dedicated 12.25 MiB arena at the TAIL of ResMgr_CompWeak on first CharactorAnimation
            // spill so small dynamic spills can never fragment its 11.89 MiB contiguous slot across scenes!
            if (c->x[0] == 0 && allow_spill) {
                if (is_char_anim) {
                    if (g_char_anim_arena == 0) {
                        c->x[0] = 0xc40000ull; // 12.25 MiB reserved slot for 11.89 MiB CharactorAnimation
                        c->x[1] = nm_ss;
                        c->x[2] = g_res_mgr_comp_weak;
                        c->x[3] = 8ull;
                        c->x[4] = 1ull; // Reverse (tail)
                        c->x[5] = 0ull;
                        s_orig(c);
                        if (c->x[0] != 0) {
                            g_char_anim_arena = c->x[0];
                            LOG("[heap] reserved 12.25 MiB CharactorAnimation arena @0x%08llx in ResMgr_CompWeak\n",
                                (unsigned long long)g_char_anim_arena);
                        }
                    }
                    c->x[0] = req;
                    c->x[1] = nm_ss;
                    c->x[2] = g_char_anim_arena ? g_char_anim_arena : g_res_mgr_comp_weak;
                    c->x[3] = arg3;
                    c->x[4] = arg4;
                    c->x[5] = arg5;
                    s_orig(c);
                } else {
                    c->x[0] = req;
                    c->x[1] = nm_ss;
                    c->x[2] = g_res_mgr_comp_weak;
                    c->x[3] = arg3;
                    c->x[4] = arg4;
                    c->x[5] = arg5;
                    s_orig(c);

                    // Stage #3 fix: if ResMgr_CompWeak is still holding stale boot weak caches
                    // (e.g. Shader/Park_UBER_All.Nin_NX_NVN.szs = 23.15 MiB!), evict them cleanly
                    // through ResMgr::clearCache (0x02c8b740) and retry ResMgr_CompWeak so PltTree* /
                    // PltWeed* / Strc* NEVER hit OOM-NULL while using ZERO extra MEM2!
                    if (c->x[0] == 0 && g_res_mgr != 0 &&
                        g_res_mgr >= GUEST_LO && g_res_mgr + 0x2420ull <= GUEST_HI &&
                        g_ld64(g_res_mgr + 0x338ull) == g_res_mgr_comp_weak) {
                        // W22: ONLY the compressed .szs weak cache entry may be evicted. The decompressed
                        // "Shader/Park_UBER_All.Nin_NX_NVN" archive backs live shader reflection / UBO member
                        // tables used every frame by Park_UBER materials (trees/weeds) -> never evict it.
                        static const char *const k_boot_weak_names[1] = {
                            "Shader/Park_UBER_All.Nin_NX_NVN.szs",
                        };
                        for (uint32_t k = 0u; k < 1u && c->x[0] == 0; k++) {
                            res_mgr_evict_comp_weak_name(c, g_res_mgr, nm_ss, k_boot_weak_names[k]);
                            c->x[0] = req;
                            c->x[1] = nm_ss;
                            c->x[2] = g_res_mgr_comp_weak;
                            c->x[3] = arg3;
                            c->x[4] = arg4;
                            c->x[5] = arg5;
                            s_orig(c);
                            if (c->x[0] != 0) {
                                LOG("[heap] CompWeak boot-evict '%s' freed room for '%s' (%lluK)\n",
                                    k_boot_weak_names[k], nm, (unsigned long long)(req >> 10));
                            }
                        }
                        char prev_cand[96];
                        prev_cand[0] = '\0';
                        for (uint32_t ev = 0u; ev < 6u && c->x[0] == 0; ev++) {
                            char cand[96];
                            if (!res_mgr_find_comp_weak_victim(c, g_res_mgr, nm, prev_cand, cand)) break;
                            res_mgr_evict_comp_weak_name(c, g_res_mgr, nm_ss, cand);
                            memcpy(prev_cand, cand, sizeof(prev_cand));
                            c->x[0] = req;
                            c->x[1] = nm_ss;
                            c->x[2] = g_res_mgr_comp_weak;
                            c->x[3] = arg3;
                            c->x[4] = arg4;
                            c->x[5] = arg5;
                            s_orig(c);
                            if (c->x[0] != 0) {
                                LOG("[heap] CompWeak victim-evict '%s' freed room for '%s' (%lluK)\n",
                                    cand, nm, (unsigned long long)(req >> 10));
                            }
                        }
                    }

                    // W23: Cross-scene sibling eviction in ResMgr_CompWeak: if ResUnitMgr failed to
                    // spill because StaticResUnitMgr's unused spilled heaps (e.g. 7.33 MiB PltTree*)
                    // still fragment ResMgr_CompWeak (or vice versa), evict unused LRU entries from
                    // the sibling ares::HeapMgr (via non-blocking tryLock) and retry ResMgr_CompWeak!
                    if (c->x[0] == 0) {
                        uint64_t sib_hm = 0;
                        if (parent == g_res_unit_mgr && g_static_ares_hm != 0 && g_static_ares_hm != ares_hm) {
                            sib_hm = g_static_ares_hm;
                        } else if (parent == g_static_res_unit_mgr && g_res_unit_ares_hm != 0 && g_res_unit_ares_hm != ares_hm) {
                            sib_hm = g_res_unit_ares_hm;
                        }
                        if (sib_hm >= GUEST_LO && sib_hm + 0xc0ull <= GUEST_HI) {
                            uint32_t sib_evicted = 0u;
                            for (uint32_t tries = 0u; tries < 32u && c->x[0] == 0; tries++) {
                                uint32_t before_cnt = g_ld32(sib_hm + 0x68ull);
                                if (before_cnt == 0u) break;
                                if (!ares_hm_evict_unused_once(c, sib_hm, req, true)) break;
                                uint32_t after_cnt = g_ld32(sib_hm + 0x68ull);
                                if (after_cnt < before_cnt) sib_evicted += (before_cnt - after_cnt);
                                c->x[0] = req;
                                c->x[1] = nm_ss;
                                c->x[2] = g_res_mgr_comp_weak;
                                c->x[3] = arg3;
                                c->x[4] = arg4;
                                c->x[5] = arg5;
                                s_orig(c);
                                if (c->x[0] != 0) {
                                    LOG("[heap] CompWeak sibling-evict (%s, -%u unused) freed room for '%s' (%lluK)\n",
                                        (sib_hm == g_static_ares_hm) ? "StaticResUnitMgr" : "ResUnitMgr",
                                        (unsigned)sib_evicted, nm, (unsigned long long)(req >> 10));
                                    break;
                                }
                                if (after_cnt >= before_cnt) break;
                            }
                        }
                    }

                    // Final persistent-heap safety net for core island trees/weeds (PltTree*/PltWeed*)
                    // if ResMgr_CompWeak is still full: spill into persistent ResUnitMgr (zero extra MEM2!).
                    if (c->x[0] == 0 && parent == g_static_res_unit_mgr && g_res_unit_mgr != 0 &&
                        (strncmp(nm, "Model/PltTree", 13) == 0 || strncmp(nm, "Model/PltWeed", 13) == 0)) {
                        c->x[0] = req;
                        c->x[1] = nm_ss;
                        c->x[2] = g_res_unit_mgr;
                        c->x[3] = arg3;
                        c->x[4] = arg4;
                        c->x[5] = arg5;
                        s_orig(c);
                        if (c->x[0] != 0) {
                            LOG("[heap] StaticResUnitMgr tree/weed fallback '%s' (%lluK -> ResUnitMgr 0x%08llx)\n",
                                nm, (unsigned long long)(req >> 10), (unsigned long long)g_res_unit_mgr);
                        }
                    }
                }
                if (c->x[0] == 0 && is_char_anim && g_res_unit_mgr != 0) {
                    c->x[0] = req;
                    c->x[1] = nm_ss;
                    c->x[2] = g_res_unit_mgr;
                    c->x[3] = arg3;
                    c->x[4] = arg4;
                    c->x[5] = arg5;
                    s_orig(c);
                }
                if (c->x[0] != 0) {
                    s_res_spill++;
                    s_res_spill_bytes += req;
                    if (s_res_spill <= 12u || is_char_anim || (s_res_spill % 25u) == 0u) {
                        LOG("[heap] ResUnit spill #%u '%s' (%lluK, total=%llu.%02lluM -> ResMgr_CompWeak 0x%08llx)\n",
                            (unsigned)s_res_spill, nm, (unsigned long long)(req >> 10),
                            (unsigned long long)(s_res_spill_bytes >> 20),
                            (unsigned long long)((s_res_spill_bytes & 0xFFFFFull) * 100ull >> 20),
                            (unsigned long long)g_res_mgr_comp_weak);
                    }
                }
            }

            if (c->x[0] == 0 && (strncmp(nm, "Model/", 6) == 0 || is_char_anim || req > (1ull << 20))) {
                LOG("[heap] CRITICAL OOM: '%s' (%llu KiB, parent='%s' @0x%08llx, CompWeak=0x%08llx, CharAnimArena=0x%08llx, allow_spill=%d)\n",
                    nm, (unsigned long long)(req >> 10), pnm, (unsigned long long)parent,
                    (unsigned long long)g_res_mgr_comp_weak, (unsigned long long)g_char_anim_arena,
                    allow_spill ? 1 : 0);
            }
        }
    }

    if (c->x[0] == 0 && lr != 0x02c8abdcull && lr != 0x02c8ad08ull) {
        static uint32_t s_oom_null_log = 0u;
        bool is_model_oom = (strncmp(nm, "Model/", 6) == 0);
        if (s_oom_null_log < 40u || is_model_oom) {
            s_oom_null_log++;
            const char *pnm_d = "?";
            if (parent >= GUEST_LO && parent + 0x30ull <= GUEST_HI) {
                uint64_t pnp_d = g_ld64(parent + 0x28ull);
                if (pnp_d >= GUEST_LO && pnp_d < GUEST_HI) pnm_d = (const char *)g_cptr(pnp_d);
            }
            LOG("[heap] OOM-NULL #%u '%s' (%llu KiB, parent='%s' @0x%08llx, lr=0x%08llx)\n",
                (unsigned)s_oom_null_log, nm, (unsigned long long)(req >> 10),
                pnm_d, (unsigned long long)parent, (unsigned long long)lr);
        }
    }

    if (c->x[0] != 0) {
        if (strcmp(nm, "Scene") == 0) {
            uint64_t new_scene = c->x[0];
            if (g_ui_stage_parent_heap != 0 && g_scene_spill_cnt > 0u) {
                static GuestFn s_orig_free_sc = NULL;
                if (!s_orig_free_sc) s_orig_free_sc = dispatch_lookup(0x02985370ull);
                scene_spill_drain_target_heap(c, s_orig_free_sc, g_ui_stage_parent_heap);
                c->x[0] = new_scene;
            }
            // W23/W27: Drain stale unused LRU entries from ResUnitMgr, StaticResUnitMgr & ForXLinkAsset
            // at scene boundary so spilled heaps from the previous scene cannot leak/fragment ResMgr_CompWeak!
            uint32_t dr_res    = ares_hm_drain_unused(c, g_res_unit_ares_hm,  64u);
            uint32_t dr_static = ares_hm_drain_unused(c, g_static_ares_hm,    64u);
            uint32_t dr_xlink  = ares_hm_drain_unused(c, g_for_xlink_ares_hm, 64u);
            if (dr_res > 0u || dr_static > 0u || dr_xlink > 0u) {
                LOG("[heap] Scene boundary LRU drain: ResUnitMgr=-%u StaticResUnitMgr=-%u ForXLinkAsset=-%u\n",
                    (unsigned)dr_res, (unsigned)dr_static, (unsigned)dr_xlink);
            }
            c->x[0] = new_scene;
            g_current_scene_heap = new_scene;
            actor_heap_reset();
        } else if (strcmp(nm, "StageUI") == 0) {
            g_ui_stage_heap = c->x[0];
        } else if (strcmp(nm, "UIStageHeap") == 0) {
            g_ui_stage_parent_heap = c->x[0];
        } else if (lr == 0x01040860ull) {
            actor_heap_register(c->x[0]);
            if (acnh_bot_enabled()) {
                if (strcmp(nm, "Player") == 0) {
                    acnh_bot_on_player_heap(c->x[0]);
                } else if (strcmp(nm, "Npc") == 0) {
                    acnh_bot_on_npc_heap(c->x[0]);
                }
            }
        } else if (strcmp(nm, "StaticResUnitMgr") == 0) {
            g_static_res_unit_mgr = c->x[0];
        } else if (strcmp(nm, "ResUnitMgr") == 0) {
            g_res_unit_mgr = c->x[0];
        } else if (strcmp(nm, "ForXLinkAsset") == 0) {
            g_for_xlink_asset = c->x[0];
        } else if (strcmp(nm, "ResMgr_CompWeak") == 0) {
            uint64_t comp_weak = c->x[0];
            g_res_mgr_comp_weak = comp_weak;
            if (g_char_anim_arena == 0) {
                // Eagerly reserve a dedicated 12.25 MiB tail arena while ResMgr_CompWeak is 100% empty
                // so Park_UBER_All + weak cache can never fragment CharactorAnimation (11.89 MiB)!
                c->x[0] = 0xc40000ull;
                c->x[1] = nm_ss;
                c->x[2] = comp_weak;
                c->x[3] = 8ull;
                c->x[4] = 1ull; // Reverse (tail)
                c->x[5] = 0ull;
                s_orig(c);
                if (c->x[0] != 0) {
                    g_char_anim_arena = c->x[0];
                    heap_diag_created(c->x[0], comp_weak, lr, "CharactorAnimation arena");
                    LOG("[heap] eagerly reserved 12.25 MiB CharactorAnimation arena @0x%08llx in ResMgr_CompWeak\n",
                        (unsigned long long)g_char_anim_arena);
                }
                c->x[0] = comp_weak;
            }
        }
        if (req >= (1ull << 20)) {
            track_heap_ptr(c->x[0]);
        }
        heap_diag_created(c->x[0], parent, lr, nm);
    }
}

static void hle_ares_defrag_skip(Cpu *c) {
    // Skip ares in-place ExpHeap defragmentation (f_31eb900) which crashes when sorting
    // NULL-mHeap OOM'd units or spilled ResMgr_CompWeak blocks; still invoke start/end callbacks.
    uint64_t self = c->x[0];
    guest_call(c, 0x0320e420ull);
    uint64_t cb = (self >= GUEST_LO && self + 0x130ull <= GUEST_HI) ? g_ld64(self + 0x128ull) : 0ull;
    if (cb >= GUEST_LO && cb < GUEST_HI) {
        c->x[0] = cb;
        guest_call(c, 0x031ea360ull);
        if (c->x[0] != 0) {
            if (self + 0x484ull <= GUEST_HI) g_st32(self + 0x480ull, 0u);
            c->x[0] = cb;
            guest_call(c, 0x031ea370ull);
        }
    }
    c->x[0] = 1ull;
}

static void hle_ares_mem_watchdog_ok(Cpu *c) {
    // ares::HeapMgr::isShortage (0x031ead60) & isFragmented (0x031ead70) — ONLY called by
    // f_10b3c90 to trigger ReserveMemErrorReenter (TownNewsReserve -> Demo_PublicAnnouncement
    // reboot loop) when ResUnitMgr free space is below Switch-sized 4 GiB RAM thresholds.
    // Normal LRU eviction (f_31eb230) is completely independent and remains fully active.
    c->x[0] = 0ull;
}

static void hle_actor_as_anim_guard(Cpu *c) {
    // Guard f_1046b40 (Actor AS animation lookup -> f_26623f0) against NULL animation slot array
    // when a low-priority ambient actor (e.g. InsectFieldActor) skipped model load under tight Wii U RAM.
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x01046b40ull);
    uint64_t self = c->x[0];
    if (self >= GUEST_LO && self + 0x898ull <= GUEST_HI) {
        uint64_t as_obj = g_ld64(self + 0x890ull);
        if (as_obj >= GUEST_LO && as_obj + 0x88ull <= GUEST_HI) {
            if (g_ld64(as_obj + 0x80ull) < GUEST_LO) {
                c->x[0] = 0ull;
                return;
            }
        }
    }
    s_orig(c);
}

static void hle_exp_heap_try_create_wrap_00(Cpu *c) {
    c->x[5] = (uint32_t)((uint32_t)c->x[5] & 0x1ull);
    hle_exp_heap_try_create_wrap(c);
}

static void hle_eventflow_request_diag(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x01465450ull);
    uint64_t lr = c->x[30];
    uint64_t req_p = c->x[1];
    const char *ev_nm = "?";
    const char *ent_nm = "";
    if (req_p >= GUEST_LO && req_p + 0x20ull <= GUEST_HI) {
        uint64_t sp = g_ld64(req_p + 8ull);
        if (sp >= GUEST_LO && sp < GUEST_HI) ev_nm = (const char *)g_cptr(sp);
        uint64_t ep = g_ld64(req_p + 0x18ull);
        if (ep >= GUEST_LO && ep < GUEST_HI) ent_nm = (const char *)g_cptr(ep);
    }
    if (acnh_bot_enabled()) {
        LOG("[bot-ev-detail] ev='%s' entry='%s' lr=0x%08llx\n",
            ev_nm, ent_nm, (unsigned long long)lr);
        acnh_bot_on_eventflow(ev_nm);
    }
    s_orig(c);
    if (!acnh_bot_enabled()) {
        static uint32_t s_ev_log = 0u;
        if (s_ev_log < 30u) {
            s_ev_log++;
            LOG("[evflow] 0x1465450('%s' entry='%s', lr=0x%08llx) -> ret=%llu\n",
                ev_nm, ent_nm, (unsigned long long)lr, (unsigned long long)(c->x[0] & 0xFFull));
        }
    }
}

static void hle_bot_change_stage_diag(Cpu *c) {
    static GuestFn s_orig = NULL;
    static char s_last_tgt[64] = "";
    static uint32_t s_stage_log = 0u;
    if (!s_orig) s_orig = dispatch_lookup(0x01304f80ull);
    uint64_t self = c->x[0];
    const char *tgt = "?";
    if (self >= GUEST_LO && self + 0xf0ull <= GUEST_HI) {
        uint64_t sp = g_ld64(self + 0xe0ull);
        if (sp >= GUEST_LO && sp < GUEST_HI) tgt = (const char *)g_cptr(sp);
    }
    if (strcmp(s_last_tgt, tgt) != 0) {
        snprintf(s_last_tgt, sizeof(s_last_tgt), "%s", tgt);
        if (acnh_bot_enabled() || s_stage_log < 15u) {
            s_stage_log++;
            LOG("[stage] RequestChangeStage TargetStage='%s' (phase=%s)\n",
                tgt, acnh_bot_phase_name());
        }
    }
    s_orig(c);
}

static void hle_bot_res_load_ev_diag(Cpu *c) {
    static GuestFn s_orig = NULL;
    if (!s_orig) s_orig = dispatch_lookup(0x031ed6d0ull);
    uint64_t ss = c->x[1];
    const char *ev_path = NULL;
    if (ss >= GUEST_LO && ss + 16ull <= GUEST_HI) {
        uint64_t sp = g_ld64(ss + 8ull);
        if (sp >= GUEST_LO && sp + 12ull <= GUEST_HI) {
            const char *p = (const char *)g_cptr(sp);
            if (strncmp(p, "EventFlow/", 10) == 0) {
                ev_path = p;
                if (acnh_bot_enabled()) acnh_bot_on_eventflow(p + 10);
            }
        }
    }
    s_orig(c);
    if (ev_path) {
        static uint32_t s_ev_res_log = 0u;
        if (s_ev_res_log < 25u) {
            s_ev_res_log++;
            LOG("[evflow-res] load '%s' -> ret=0x%08llx\n",
                ev_path, (unsigned long long)c->x[0]);
        }
    }
}

static void hle_xlink_ev_poll_diag(Cpu *c) {
    static GuestFn s_orig = NULL;
    static uint32_t s_cnt = 0;
    static uint32_t s_last_ret = 0xFFFFFFFFu;
    if (!s_orig) s_orig = dispatch_lookup(0x0265ff60ull);
    s_orig(c);
    uint32_t ret = (uint32_t)(c->x[0] & 0xFFu);
    uint32_t n = ++s_cnt;
    if (ret != s_last_ret || n <= 6u || (n <= 600u && (n % 120u) == 0u)) {
        s_last_ret = ret;
        uint64_t snd_slot = g_ld64(0x042d3cb8ull);
        uint64_t snd_mgr  = (snd_slot >= GUEST_LO && snd_slot + 8ull <= GUEST_HI) ? g_ld64(snd_slot) : 0ull;
        uint64_t res_ptr = 0, ldr_obj = 0, obj_res = 0;
        uint32_t ldr_f = 0, ldr_w = 0, obj_f = 0, pend = 0;
        if (snd_mgr >= GUEST_LO && snd_mgr + 0x2860ull <= GUEST_HI) {
            uint64_t sev = snd_mgr + 0x2770ull;
            res_ptr = g_ld64(sev + 0x40ull);
            ldr_f   = g_ld8(sev + 0x10ull);
            ldr_w   = g_ld32(sev + 0x28ull);
            ldr_obj = g_ld64(sev + 0x18ull);
            pend    = g_ld32(sev + 0xe0ull);
            if (ldr_obj >= GUEST_LO && ldr_obj + 0x30ull <= GUEST_HI) {
                obj_f   = g_ld8(ldr_obj + 0x18ull);
                obj_res = g_ld64(ldr_obj + 0x28ull);
            }
        }
        LOG("[evflow] xlink_poll #%u -> ret=%u (sev: res=0x%08llx lf=0x%x lw=%u obj=0x%08llx of=0x%x ores=0x%08llx pend=%u)\n",
            n, (unsigned)ret, (unsigned long long)res_ptr, (unsigned)ldr_f, (unsigned)ldr_w,
            (unsigned long long)ldr_obj, (unsigned)obj_f, (unsigned long long)obj_res, (unsigned)pend);
    }
}

static void hle_evflow_res_poll_diag(Cpu *c) {
    static GuestFn s_orig = NULL;
    static uint32_t s_cnt = 0;
    static uint32_t s_last_ret = 0xFFFFFFFFu;
    if (!s_orig) s_orig = dispatch_lookup(0x014661e0ull);
    uint64_t self = c->x[0];
    s_orig(c);
    uint32_t ret = (uint32_t)(c->x[0] & 0xFFu);
    uint32_t n = ++s_cnt;
    if (ret != s_last_ret || n <= 6u || (n <= 600u && (n % 120u) == 0u)) {
        s_last_ret = ret;
        uint32_t nres = (self >= GUEST_LO && self + 0x1c50ull <= GUEST_HI) ? g_ld32(self + 0x1c48ull) : 0xFFFFu;
        LOG("[evflow] res_poll #%u -> ret=%u (nres=%u)\n", n, (unsigned)ret, (unsigned)nres);
    }
}

static void hle_evflow_mgr_calc_diag(Cpu *c) {
    static GuestFn s_orig = NULL;
    static uint64_t s_last_sig = ~0ull;
    static uint32_t s_ticks = 0u;
    static uint32_t s_logs = 0u;
    if (!s_orig) s_orig = dispatch_lookup(0x014616d0ull);
    uint64_t mgr = c->x[0];
    s_orig(c);
    s_ticks++;
    if (mgr < GUEST_LO || mgr + 0xdf48ull > GUEST_HI) return;
    uint32_t paused = g_ld8(mgr + 0xdf40ull);
    uint32_t q_cnt  = g_ld32(mgr + 0x170ull);
    uint64_t active = g_ld64(mgr + 0x1d90ull);
    uint32_t ev_st = 0xFFu, ev_step = 0u, hdl_st = 0xFFu;
    const char *ev_nm = "";
    if (active >= GUEST_LO && active + 0x2ec0ull <= GUEST_HI) {
        ev_st   = g_ld32(active + 8ull);
        ev_step = g_ld32(active + 0xcull);
        uint64_t np = g_ld64(active + 0x2df8ull);
        if (np >= GUEST_LO && np < GUEST_HI) ev_nm = (const char *)g_cptr(np);
        uint64_t hdl = g_ld64(active + 0x2eb0ull);
        if (hdl >= GUEST_LO && hdl + 0x10ull <= GUEST_HI) hdl_st = g_ld32(hdl + 8ull);
    }
    uint64_t sig = ((uint64_t)paused << 48) | ((uint64_t)(q_cnt & 0xFFu) << 40) |
                   ((uint64_t)(active != 0) << 32) | ((uint64_t)(ev_st & 0xFFu) << 16) |
                   ((uint64_t)(hdl_st & 0xFFu) << 8) | (uint64_t)(ev_nm[0] ? (uint8_t)ev_nm[0] : 0u);
    if ((sig != s_last_sig || ((active || q_cnt) && (s_ticks % 180u) == 0u)) && s_logs < 60u) {
        s_last_sig = sig;
        s_logs++;
        uint64_t sm_slot = g_ld64(0x042d0de0ull);
        uint64_t sm = (sm_slot >= GUEST_LO && sm_slot + 8ull <= GUEST_HI) ? g_ld64(sm_slot) : 0ull;
        uint32_t s5d0 = (sm >= GUEST_LO && sm + 0x5d4ull <= GUEST_HI) ? g_ld32(sm + 0x5d0ull) : 0xFFFFu;
        LOG("[evflow-mgr] t=%u q=%u paused=0x%x s5d0=%u active=0x%08llx '%s' st=%u step=%u hdl_st=%u\n",
            (unsigned)s_ticks, (unsigned)q_cnt, (unsigned)paused, (unsigned)s5d0,
            (unsigned long long)active, ev_nm, (unsigned)ev_st, (unsigned)ev_step, (unsigned)hdl_st);
    }
}

static void hle_stage_wait_evflow_diag(Cpu *c) {
    static GuestFn s_orig = NULL;
    static uint32_t s_last_pair = 0xFFFFFFFFu;
    static uint32_t s_logs = 0u;
    if (!s_orig) s_orig = dispatch_lookup(0x01c24c10ull);
    uint64_t stg = c->x[0];
    if (stg >= GUEST_LO && stg + 0xad10ull <= GUEST_HI) {
        uint32_t w = g_ld8(stg + 0xad08ull);
        uint32_t s = g_ld32(stg + 0x8078ull);
        uint32_t pair = (w << 16) | (s & 0xFFFFu);
        if (pair != s_last_pair && s_logs < 30u) {
            s_last_pair = pair;
            s_logs++;
            LOG("[stage-fade] Stage::waitStartEvFlow waiting=%u hdl_status=%u\n",
                (unsigned)w, (unsigned)s);
        }
    }
    s_orig(c);
}

static void hle_boot_q_ctrl_diag(Cpu *c) {
    static GuestFn s_orig = NULL;
    static int s_n = 0;
    if (!s_orig) s_orig = dispatch_lookup(0x013f4cd0ull);
    s_orig(c);
    if (s_n < 5) {
        uint64_t cm = g_ld64(0x042d2910ull);
        uint32_t f = (cm >= GUEST_LO && cm + 0x4f0d0 <= GUEST_HI) ? g_ld16(cm + 0x4f0c8ull) : 0xFFFFu;
        LOG("[evflow-cemu] Ev1 ControllerIsConnected -> ret=%u (cm=0x%08llx +4f0c8=0x%x)\n",
            (unsigned)c->x[0], (unsigned long long)cm, (unsigned)f);
        s_n++;
    }
}

static void hle_boot_q_time_diag(Cpu *c) {

    static GuestFn s_orig = NULL;
    static int s_n = 0;
    if (!s_orig) s_orig = dispatch_lookup(0x01411a20ull);
    s_orig(c);
    uint64_t tm_slot = g_ld64(0x042d1cd0ull);
    uint64_t tm_ptr  = (tm_slot >= GUEST_LO && tm_slot + 8ull <= GUEST_HI) ? g_ld64(tm_slot) : 0ull;
    uint64_t packed  = (tm_ptr >= GUEST_LO && tm_ptr + 0x4068ull <= GUEST_HI) ? g_ld64(tm_ptr + 0x4060ull) : 0ull;
    uint32_t yr = (uint32_t)(packed & 0xFFFFu);
    uint32_t mo = (uint32_t)((packed >> 16) & 0xFFu);
    uint32_t dy = (uint32_t)((packed >> 24) & 0xFFu);
    if (s_n < 5) {
        LOG("[evflow-cemu] Ev17 IsGamePlayTime -> orig_ret=%u (cal=%u-%02u-%02u)\n",
            (unsigned)c->x[0], (unsigned)yr, (unsigned)mo, (unsigned)dy);
        s_n++;
    }
    // Guard against async TimeMgr init race (year==0) or out-of-range host clock
    // so boot never stalls on "The system is set to a date outside the supported range."
    if (c->x[0] != 0ull) {
        c->x[0] = 0ull;
    }
}

static void hle_boot_a_saveload_enter_diag(Cpu *c) {
    static GuestFn s_orig = NULL;
    static int s_n = 0;
    if (!s_orig) s_orig = dispatch_lookup(0x013370e0ull);
    if (s_n < 5) {
        LOG("[evflow-cemu] Ev0 SaveSimpleLoad::enter (this=0x%08llx)\n", (unsigned long long)c->x[0]);
        s_n++;
    }
    s_orig(c);
}

static void hle_boot_a_saveload_work_diag(Cpu *c) {
    static GuestFn s_orig = NULL;
    static int s_n = 0;
    if (!s_orig) s_orig = dispatch_lookup(0x01336ff0ull);
    if (s_n < 5) {
        LOG("[evflow-cemu] Ev0 SaveSimpleLoad WORKER running! (arg=0x%08llx)\n", (unsigned long long)c->x[0]);
        s_n++;
    }
    s_orig(c);
}

// ============================================================================
// Native C O(N) FIFO-BFS override for FieldReachableArea::calc (f_151cc30) and
// its sole intra-RPL caller f_156d640 (all 7 external callers enter via rt_call).
// Replaces O(N * passes * 8) fixed-point full-grid rescanning (~1,200x redundant
// f_118c7e0 border tests) with single-pass FIFO-BFS + tested bitset (zero
// persistent RAM; bit-for-bit identical 0x2400 bitset + min/max GridPos outputs).
// ============================================================================
static void hle_island_bfs_fast(Cpu *c) {
    static GuestFn s_orig = NULL;
    uint64_t self_ga = c->x[0];
    if (self_ga < GUEST_LO || self_ga + 0x2448ull > GUEST_HI) {
        if (!s_orig) s_orig = dispatch_lookup(0x0151cc30ull);
        if (s_orig) s_orig(c);
        return;
    }

    uint64_t saved_sp = c->sp;
    c->sp = (saved_sp - 0x40ull) & ~0xFull;
    uint64_t flag_str_ga = c->sp + 0x00ull; // 16B SafeString for f_1f44d90
    uint64_t seed_pos_ga = c->sp + 0x10ull; // 16B GridPos from f_152b280
    uint64_t nbr_pos_ga  = c->sp + 0x20ull; // 16B GridPos for f_118c7e0
    uint64_t mask_ga     = c->sp + 0x30ull; // 8B uint64_t = 0x1022

    // 1. Feature/flag guard (f_151cc30 lines 3841-3848)
    g_st64(flag_str_ga + 0ull, g_ld64(0x042d0668ull) + 0x10ull);
    g_st64(flag_str_ga + 8ull, 0x0397574eull);
    c->x[0] = flag_str_ga;
    guest_call(c, 0x01f44d90ull);
    if ((c->x[0] & 1ull) != 0) {
        c->sp = saved_sp;
        return;
    }

    // 2. Fetch active island area rect via f_1565080(*(u64*)0x42d1ba8, 1) (lines 3849-3854)
    c->x[0] = g_ld64(g_ld64(0x042d1ba8ull));
    c->x[1] = 1u;
    guest_call(c, 0x01565080ull);
    uint64_t area_ga = c->x[0];
    if (area_ga == 0) {
        c->sp = saved_sp;
        return;
    }

    int32_t rect_min_x = (int32_t)g_ld32(area_ga + 0x20ull);
    int32_t rect_min_y = (int32_t)g_ld32(area_ga + 0x24ull);
    int32_t rect_max_x = (int32_t)g_ld32(area_ga + 0x30ull);
    int32_t rect_max_y = (int32_t)g_ld32(area_ga + 0x34ull);

    if (rect_min_x > rect_max_x || rect_min_y > rect_max_y ||
        rect_min_x < 0 || rect_max_x >= 288 ||
        rect_min_y < 0 || rect_max_y >= 256) {
        c->sp = saved_sp;
        c->x[0] = self_ga;
        if (!s_orig) s_orig = dispatch_lookup(0x0151cc30ull);
        if (s_orig) s_orig(c);
        return;
    }

    // 3. Compute exact seed GridPos via f_1469680 + f_152b280 (lines 3855-3858)
    guest_call(c, 0x01469680ull);
    c->x[1] = c->x[0];
    c->x[0] = seed_pos_ga;
    guest_call(c, 0x0152b280ull);
    int32_t seed_x = (int32_t)g_ld32(seed_pos_ga + 0x08ull);
    int32_t seed_y = (int32_t)g_ld32(seed_pos_ga + 0x0cull);

    uint32_t rect_w = (uint32_t)(rect_max_x - rect_min_x + 1);
    uint32_t rect_h = (uint32_t)(rect_max_y - rect_min_y + 1);
    uint32_t qcap   = rect_w * rect_h;
    size_t alloc_sz = 0x2400u + 0x2400u + (size_t)qcap * sizeof(uint32_t);
    uint8_t *scratch = (uint8_t *)wiiu_mem2_alloc(alloc_sz, 64);
    if (!scratch) {
        c->sp = saved_sp;
        c->x[0] = self_ga;
        if (!s_orig) s_orig = dispatch_lookup(0x0151cc30ull);
        if (s_orig) s_orig(c);
        return;
    }

    uint32_t *reached = (uint32_t *)scratch;
    uint32_t *tested  = (uint32_t *)(scratch + 0x2400u);
    uint32_t *queue   = (uint32_t *)(scratch + 0x4800u);
    memset(reached, 0, 0x2400u);
    memset(tested,  0, 0x2400u);

    int32_t max_x_px = seed_x, max_x_py = seed_y; // this + 0x2408
    int32_t min_x_px = seed_x, min_x_py = seed_y; // this + 0x2418
    int32_t max_y_px = seed_x, max_y_py = seed_y; // this + 0x2428
    int32_t min_y_px = seed_x, min_y_py = seed_y; // this + 0x2438

    uint32_t qhead = 0, qtail = 0, tests = 0;
    if (seed_x >= rect_min_x && seed_x <= rect_max_x &&
        seed_y >= rect_min_y && seed_y <= rect_max_y) {
        uint64_t pos_vt = g_ld64(0x042e4368ull) + 0x10ull;
        g_st64(nbr_pos_ga + 0x00ull, pos_vt);
        g_st64(mask_ga, 0x1022ull);

        uint32_t sidx = (uint32_t)seed_x + (uint32_t)seed_y * 288u;
        reached[sidx >> 5] |= (1u << (sidx & 31u));
        tested[sidx >> 5]  |= (1u << (sidx & 31u));
        queue[qtail++] = ((uint32_t)seed_x << 16) | (uint32_t)seed_y;

        // Exact 8-connected neighbor order from f_151cc30 static table (0x4457458)
        static const int8_t kDx[8] = {  0,  0, -1,  1, -1,  1,  1, -1 };
        static const int8_t kDy[8] = { -1,  1,  0,  0, -1, -1,  1,  1 };

        while (qhead < qtail) {
            uint32_t cur = queue[qhead++];
            int32_t cx = (int32_t)(cur >> 16);
            int32_t cy = (int32_t)(cur & 0xFFFFu);
            for (int d = 0; d < 8; d++) {
                int32_t nx = cx + kDx[d];
                int32_t ny = cy + kDy[d];
                if (nx < rect_min_x || nx > rect_max_x ||
                    ny < rect_min_y || ny > rect_max_y) {
                    continue;
                }
                uint32_t nidx = (uint32_t)nx + (uint32_t)ny * 288u;
                uint32_t nw = nidx >> 5;
                uint32_t nb = 1u << (nidx & 31u);
                if (tested[nw] & nb) continue;
                tested[nw] |= nb;
                tests++;

                g_st32(nbr_pos_ga + 0x08ull, (uint32_t)nx);
                g_st32(nbr_pos_ga + 0x0cull, (uint32_t)ny);
                c->x[0] = nbr_pos_ga;
                c->x[1] = mask_ga;
                guest_call(c, 0x0118c7e0ull);
                if ((c->x[0] & 1ull) != 0) continue;

                reached[nw] |= nb;
                if (nx > max_x_px) { max_x_px = nx; max_x_py = ny; }
                if (nx < min_x_px) { min_x_px = nx; min_x_py = ny; }
                if (ny > max_y_py) { max_y_px = nx; max_y_py = ny; }
                if (ny < min_y_py) { min_y_px = nx; min_y_py = ny; }
                queue[qtail++] = ((uint32_t)nx << 16) | (uint32_t)ny;
            }
        }
    }

    // 4. Write 4 extreme GridPos outputs (+8=x, +12=y, preserving vtables at +0) & endian-safe bitset
    g_st32(self_ga + 0x2410ull, (uint32_t)max_x_px);
    g_st32(self_ga + 0x2414ull, (uint32_t)max_x_py);
    g_st32(self_ga + 0x2420ull, (uint32_t)min_x_px);
    g_st32(self_ga + 0x2424ull, (uint32_t)min_x_py);
    g_st32(self_ga + 0x2430ull, (uint32_t)max_y_px);
    g_st32(self_ga + 0x2434ull, (uint32_t)max_y_py);
    g_st32(self_ga + 0x2440ull, (uint32_t)min_y_px);
    g_st32(self_ga + 0x2444ull, (uint32_t)min_y_py);

    for (uint32_t w = 0; w < 2304u; w++) {
        g_st32(self_ga + 8ull + (uint64_t)w * 4ull, reached[w]);
    }

    wiiu_mem2_free(scratch);
    c->sp = saved_sp;
    LOG("[bfs] FieldReachableArea fast FIFO-BFS: seed=(%d,%d) rect=(%d..%d,%d..%d) reached=%u tested=%u bbox=[%d..%d,%d..%d]\n",
        seed_x, seed_y, rect_min_x, rect_max_x, rect_min_y, rect_max_y,
        (unsigned)qtail, (unsigned)tests, min_x_px, max_x_px, min_y_py, max_y_py);
}

// Exact native mirror of f_156d640 (all 7 callers enter cross-RPL via rt_call/rt_tail;
// f_156d640 is the sole direct intra-RPL caller of f_151cc30 inside main_p1).
static void hle_field_area_update_fast(Cpu *c) {
    uint32_t flag = (uint32_t)c->x[0] & 1u;
    uint64_t mgr_slot = g_ld64(0x042d1ba8ull);

    c->x[0] = g_ld64(mgr_slot);
    guest_call(c, 0x015653f0ull);

    c->x[0] = g_ld64(mgr_slot);
    guest_call(c, 0x015653c0ull);

    c->x[0] = g_ld64(g_ld64(0x042d0de8ull)) + 0x28ull;
    c->x[1] = 1u;
    guest_call(c, 0x01160940ull);

    c->x[0] = g_ld64(g_ld64(0x042d6f98ull)) + 0x928ull;
    guest_call(c, 0x01487e20ull);
    guest_call(c, 0x0148cb50ull);

    c->x[0] = g_ld64(g_ld64(0x042d5028ull)) + 0x1bb0ull;
    guest_call(c, 0x020f0ca0ull);

    c->x[0] = g_ld64(mgr_slot) + 0x1608ull;
    hle_island_bfs_fast(c);

    c->x[0] = g_ld64(mgr_slot) + 0x45b8ull;
    guest_call(c, 0x01550610ull);

    for (uint32_t i = 0; i < 0x32u; i++) {
        c->x[0] = g_ld64(mgr_slot);
        c->x[1] = i;
        guest_call(c, 0x01565080ull);
        if (c->x[0] != 0) {
            uint64_t sub = g_ld64(c->x[0] + 0xb0ull);
            if (sub != 0) {
                c->x[0] = sub;
                c->x[1] = flag;
                guest_call(c, 0x0156b560ull);
            }
        }
    }
}

void loader_load(const char *exefs_dir) {
    if (!exefs_dir) FATAL("loader_load: exefs_dir is NULL");
    // Boot-initialize loader mutexes ONCE before any guest threads exist (zero lazy-init race!).
    if (!g_actor_heap_lock)  g_actor_heap_lock  = wiiu_mutex_create();
    if (!s_decomp_work_lock) s_decomp_work_lock = wiiu_mutex_create();
    g_nmodules = 0;
    memset(g_mod_hash, 0, sizeof(g_mod_hash));

    // Load `main` at MAIN_BASE (.text skipped, .rodata..bss ends before HLE_BASE) and `sdk` at SDK_BASE (before STACK_BASE).
    // `subsdk0` (nn::movie) is intentionally skipped and replaced by movie_wiiu.c HLE.
    struct {
        const char *name;
        uint64_t    base;
        uint64_t    limit;
    } specs[2] = {
        { "main", MAIN_BASE, HLE_BASE - MAIN_BASE  },
        { "sdk",  SDK_BASE,  STACK_BASE - SDK_BASE },
    };

    char path[512];
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof(path), "%s/%s", exefs_dir, specs[i].name);
        Module *m = &g_modules[g_nmodules++];
        memset(m, 0, sizeof(*m));
        m->name = specs[i].name;
        load_nso(m, path, specs[i].base, specs[i].limit);
    }

    for (int i = 0; i < g_nmodules; i++) {
        relocate_module(&g_modules[i]);
    }

    patch_acnh_v100_heap_budgets(loader_module("main"));
    // Scale OekakiDrawerMap (1230x780 -> 512x320, -9.12 MiB in cScene); verified only 11 Oekaki functions read these globals.
    if (g_ld32(0x04122a60ull) == 1230u && g_ld32(0x04122a64ull) == 780u) {
        g_st32(0x04122a60ull, 512u);
        g_st32(0x04122a64ull, 320u);
        LOG("[loader] scaled OekakiDrawerMap 1230x780 -> 512x320 (-9.12 MiB cScene)\n");
    }
    uint64_t startup_sym = loader_find_symbol("nninitStartup");
    if (startup_sym == 0x01002510ull) {
        hle_override(startup_sym, hle_nninitStartup_compact, "nninitStartup");
    }
    uint64_t alias_create = loader_find_symbol("_ZN2nn2os6detail13ThreadManager22CreateAliasStackUnsafeEPNS0_10ThreadTypeE");
    uint64_t alias_destroy = loader_find_symbol("_ZN2nn2os6detail13ThreadManager23DestroyAliasStackUnsafeEPNS0_10ThreadTypeE");
    if (alias_create)  hle_override(alias_create,  hle_create_alias_stack_direct,  "CreateAliasStackUnsafe");
    if (alias_destroy) hle_override(alias_destroy, hle_destroy_alias_stack_direct, "DestroyAliasStackUnsafe");
    hle_override(0x05048460ull, hle_rlt_relocate,                "RelocationTable::Relocate");
    hle_override(0x050485c0ull, hle_rlt_unrelocate,              "RelocationTable::Unrelocate");
    hle_override(0x02b29570ull, hle_bfsha_init_fast,             "ShaderArchive::init");
    hle_override(0x02998110ull, hle_szs_try_decomp_from_device,  "SZSDecompressor::tryDecompFromDevice");
    hle_override(0x02998600ull, hle_szs_decomp_func,             "SZSDecompressor::decompFunc_");
    hle_override(0x0299b890ull, hle_szs_decomp_oneshot,          "SZSDecompressor::decomp");
    hle_override(0x029c2d50ull, hle_zstd_try_decomp_from_device, "ZstdDecompressor::tryDecompFromDevice");
    hle_override(0x029bb570ull, hle_zstd_decomp_oneshot,         "ZstdDecompressor::decomp");
    hle_override(0x029d7540ull, hle_texdata_init_wrap,           "agl::TextureData::initialize");
    hle_override(0x029c3d10ull, hle_gpumemblock_alloc_wrap,      "agl::GPUMemBlockBase::alloc");
    hle_override(0x011af3a0ull, hle_item_filter_apply_fast,      "ItemFilterSet::applyPredicate");
    hle_override(0x0151cc30ull, hle_island_bfs_fast,             "FieldReachableArea::calc");
    hle_override(0x0156d640ull, hle_field_area_update_fast,      "FieldAreaMgr::updateReachableArea");
    hle_override(0x01009540ull, hle_configure_gsys_create_arg,      "App::System::configureGsysCreateArg");
    hle_override(0x02a2a130ull, hle_agl_renderer_init_wrap,         "agl::lyr::Renderer::initialize");
    hle_override(0x0109ad60ull, hle_ares_workbuf_init_wrap,         "App::ResMgr::initWorkBuf");
    hle_override(0x02a08280ull, hle_dyn_tex_alloc_wrap,             "agl::DynamicTextureAllocator::alloc");
    hle_override(0x02a08370ull, hle_dyn_tex_alloc_impl_wrap,        "agl::DynamicTextureAllocator::allocImpl");
    hle_override(0x02a23130ull, hle_agl_mempool_free_wrap,          "agl::detail::MemoryPool::free");
    hle_override(0x02a6dbc0ull, hle_shadow_dyntex_wrap,             "agl::DepthShadow::allocTex");
    // Native HLE overrides for hot Horizon SDK TLS, Core, Mutex, CriticalSection & C++ guard functions
    extern void hle_nn_os_get_tls_value(Cpu *c);
    extern void hle_nn_os_set_tls_value(Cpu *c);
    extern void hle_nn_os_cs_enter(Cpu *c);
    extern void hle_nn_os_cs_try_enter(Cpu *c);
    extern void hle_nn_os_cs_leave(Cpu *c);
    extern void hle_nn_os_get_current_core_number(Cpu *c);
    extern void hle_nn_os_lock_mutex(Cpu *c);
    extern void hle_nn_os_try_lock_mutex(Cpu *c);
    extern void hle_nn_os_unlock_mutex(Cpu *c);
    extern void hle_sead_cs_lock(Cpu *c);
    extern void hle_sead_cs_try_lock(Cpu *c);
    extern void hle_sead_cs_unlock(Cpu *c);
    extern void hle_cxa_guard_acquire(Cpu *c);
    extern void hle_cxa_guard_release(Cpu *c);
    extern void hle_cxa_guard_abort(Cpu *c);
    hle_override(0x050cd5f0ull, hle_nn_os_get_tls_value,            "nn::os::GetTlsValue");
    hle_override(0x050cd610ull, hle_nn_os_set_tls_value,            "nn::os::SetTlsValue");
    hle_override(0x050d58c0ull, hle_nn_os_cs_enter,                 "InternalCriticalSection::Enter");
    hle_override(0x050d5980ull, hle_nn_os_cs_try_enter,             "InternalCriticalSection::TryEnter");
    hle_override(0x050d59b0ull, hle_nn_os_cs_leave,                 "InternalCriticalSection::Leave");
    hle_override(0x050cd3f0ull, hle_nn_os_get_current_core_number,  "nn::os::GetCurrentCoreNumber");
    hle_override(0x050ced60ull, hle_nn_os_get_current_core_number,  "nnosGetCurrentCoreNumber");
    hle_override(0x050d4780ull, hle_nn_os_get_current_core_number,  "ThreadManagerImplByHorizon::GetCurrentCoreNumber");
    hle_override(0x050cc4c0ull, hle_nn_os_lock_mutex,               "nn::os::LockMutex");
    hle_override(0x050cef00ull, hle_nn_os_lock_mutex,               "nnosLockMutex");
    hle_override(0x050cc510ull, hle_nn_os_try_lock_mutex,           "nn::os::TryLockMutex");
    hle_override(0x050cef10ull, hle_nn_os_try_lock_mutex,           "nnosTryLockMutex");
    hle_override(0x050cc5a0ull, hle_nn_os_unlock_mutex,             "nn::os::UnlockMutex");
    hle_override(0x050cef20ull, hle_nn_os_unlock_mutex,             "nnosUnlockMutex");
    hle_override(0x029a25a0ull, hle_sead_cs_lock,                   "sead::CriticalSection::lock");
    hle_override(0x029a25b0ull, hle_sead_cs_try_lock,               "sead::CriticalSection::tryLock");
    hle_override(0x029a25c0ull, hle_sead_cs_unlock,                 "sead::CriticalSection::unlock");
    hle_override(0x054c5f30ull, hle_cxa_guard_acquire,              "__cxa_guard_acquire");
    hle_override(0x054c5fe8ull, hle_cxa_guard_release,              "__cxa_guard_release");
    hle_override(0x054c6068ull, hle_cxa_guard_abort,                "__cxa_guard_abort");
    // Also override sdk <math.h> entrypoints directly in case any call resolves by guest VA
    static const char *const k_math_syms[] = {
        "sinf", "cosf", "sincosf", "tanf", "asinf", "acosf", "atanf", "atan2f",
        "sqrtf", "powf", "expf", "logf", "fmodf", "floorf", "ceilf",
        "sin", "cos", "tan", "asin", "acos", "atan", "atan2",
        "sqrt", "pow", "exp", "log", "fmod", "floor", "ceil",
    };
    for (size_t mi = 0; mi < sizeof(k_math_syms) / sizeof(k_math_syms[0]); mi++) {
        uint64_t ma = loader_find_symbol(k_math_syms[mi]);
        HostFn   mf = hle_lookup_impl(k_math_syms[mi]);
        if (ma && mf) hle_override(ma, mf, k_math_syms[mi]);
    }
    hle_override(0x0100bf50ull, hle_configure_framework_create_arg, "AppStarter::configureFrameworkCreateArg");
    hle_override(0x0298a750ull, hle_unit_heap_try_create_wrap,      "sead::UnitHeap::tryCreateWithBlockNum");
    hle_override(0x029a2aa0ull, hle_sead_thread_ctor_wrap,          "sead::Thread::Thread");
    extern void hle_cbcmac_aes128_update(Cpu *c);
    extern void hle_cbcmac_aes128_process_blocks(Cpu *c);
    extern void hle_aes128_ctr_update(Cpu *c);
    extern void hle_aes128_ctr_process_blocks(Cpu *c);
    extern void hle_aes128_ctr_oneshot(Cpu *c);
    extern void hle_aes128_ctr_partial(Cpu *c);
    extern void hle_murmur3_32_seed0(Cpu *c);
    extern void hle_murmur3_32(Cpu *c);
    hle_override(0x0500d810ull, hle_cbcmac_aes128_update,           "nn::crypto::CbcMacImpl::Update<Aes16>");
    hle_override(0x0500d990ull, hle_cbcmac_aes128_process_blocks,   "nn::crypto::CbcMacImpl::ProcessBlocks<Aes16>");
    hle_override(0x05000d00ull, hle_aes128_ctr_update,              "nn::crypto::CtrModeImpl<Aes16>::Update");
    hle_override(0x0500dd10ull, hle_aes128_ctr_process_blocks,      "nn::crypto::CtrModeImpl<Aes16>::ProcessBlocks");
    hle_override(0x05001220ull, hle_aes128_ctr_oneshot,             "nn::crypto::DecryptAes128Ctr");
    hle_override(0x05001630ull, hle_aes128_ctr_oneshot,             "nn::crypto::EncryptAes128Ctr");
    hle_override(0x05003400ull, hle_aes128_ctr_oneshot,             "nncryptoEncryptAes128Ctr");
    hle_override(0x05003410ull, hle_aes128_ctr_oneshot,             "nncryptoDecryptAes128Ctr");
    hle_override(0x050012f0ull, hle_aes128_ctr_partial,             "nn::crypto::DecryptAes128CtrPartial");
    hle_override(0x05001700ull, hle_aes128_ctr_partial,             "nn::crypto::EncryptAes128CtrPartial");
    hle_override(0x05003460ull, hle_aes128_ctr_partial,             "nncryptoEncryptAes128CtrPartial");
    hle_override(0x05003470ull, hle_aes128_ctr_partial,             "nncryptoDecryptAes128CtrPartial");
    hle_override(0x01025220ull, hle_murmur3_32_seed0,               "MurmurHash3_32_seed0");
    hle_override(0x01025230ull, hle_murmur3_32,                     "MurmurHash3_32");
    hle_override(0x010d45c0ull, hle_save_thread_push_job,           "SaveProcThread::pushJob");
    hle_override(0x0535cec0ull, hle_hid_vibration_node_update,      "nn::hid::VibrationNode::Update");
    hle_override(0x02967710ull, hle_op_new_save_alias,              "sead::operator_new");
    hle_override(0x029678d0ull, hle_explicit_new_heap_diag,          "sead::operator_new (heap lifetime diag)");
    hle_override(0x02998820ull, hle_resource_factory_heap_diag,      "sead::ResourceFactory::create (heap lifetime diag)");
    hle_override(0x02967940ull, hle_op_new_arr_save_alias,          "sead::operator_new_array");
    hle_override(0x02983e00ull, hle_exp_heap_try_create_wrap_00,    "sead::ExpHeap::tryCreate_00");
    hle_override(0x02983e10ull, hle_exp_heap_try_create_wrap,       "sead::ExpHeap::tryCreate");
    hle_override(0x029847e0ull, hle_exp_heap_try_alloc_wrap,        "sead::ExpHeap::tryAlloc");
    hle_override(0x02985370ull, hle_exp_heap_free_wrap,             "sead::ExpHeap::free");
    hle_override(0x029076f0ull, hle_font_update_tex_cache_wrap,     "TextureCache::UpdateTextureCache");
    hle_override(0x02908200ull, hle_font_complete_tex_cache_wrap,   "TextureCache::CompleteTextureCache");
    hle_override(0x02904a70ull, hle_font_get_glyph_w22,             "ScalableFont::GetGlyph (W22 plotting retry)");
    hle_override(0x02984220ull, hle_exp_heap_destroy_wrap,          "sead::ExpHeap::destroyAndGetAllocatableSize");
    hle_override(0x02984520ull, hle_exp_heap_is_include_wrap,       "sead::ExpHeap::isInclude");
    hle_override(0x031f03a0ull, hle_ares_defrag_skip,               "ares::ResourceMgr::defragmentJob");
    hle_override(0x031ead60ull, hle_ares_mem_watchdog_ok,           "ares::HeapMgr::isShortage");
    hle_override(0x031ead70ull, hle_ares_mem_watchdog_ok,           "ares::HeapMgr::isFragmented");
    hle_override(0x01046b40ull, hle_actor_as_anim_guard,            "Actor::asAnimGuard");
    hle_override(0x01411a20ull, hle_boot_q_time_diag,               "EventFlowQueryIsGamePlayTime");
    hle_override(0x013f4cd0ull, hle_boot_q_ctrl_diag,               "EventFlowQueryControllerIsConnected");
    hle_override(0x01465450ull, hle_eventflow_request_diag,         "EventFlowObserver");
    hle_override(0x01304f80ull, hle_bot_change_stage_diag,          "ChangeStageObserver");
    hle_override(0x031ed6d0ull, hle_bot_res_load_ev_diag,           "BotResLoadEvDiag");
    hle_override(0x014616d0ull, hle_evflow_mgr_calc_diag,           "EventFlowMgrCalcDiag");
    hle_override(0x014661e0ull, hle_evflow_res_poll_diag,           "EventFlowResPollDiag");
    hle_override(0x0265ff60ull, hle_xlink_ev_poll_diag,             "XLinkEvPollDiag");
    hle_override(0x01c24c10ull, hle_stage_wait_evflow_diag,         "StageWaitEvFlowDiag");
    rt_register_hook(0x01001620ull, hook_app_static_heap_size);
    rt_register_hook(0x01001630ull, hook_ui_heap_size);
    rt_register_hook(0x01001640ull, hook_save_heap_size);
    rt_register_hook(0x01005740ull, hook_res_mgr_static_size);
    rt_register_hook(0x01047660ull, hook_frustum_is_in_sphere);
    rt_register_hook(0x01058f00ull, hook_matrix34_set_inverse);
    rt_register_hook(0x029a8a10ull, hook_matrix44_set_inverse);
    rt_register_hook(0x01690fc0ull, hook_mydesign_copy_1x);
    rt_register_hook(0x02983e10ull, hook_exp_heap_try_create);
    rt_register_hook(0x029daa30ull, hook_agl_set_uniform);
    hle_override(0x01047660ull, hle_frustum_is_in_sphere, "Frustum::isInSphere");
    hle_override(0x01058f00ull, hle_matrix34_set_inverse, "sead::Matrix34f::setInverse");
    hle_override(0x029a8a10ull, hle_matrix44_set_inverse, "sead::Matrix44f::setInverse");
    hle_override(0x029daa30ull, hle_agl_set_uniform,      "agl::UniformBlock::setUniform");
    game_hot_hle_register();
    game_hot_hle_t2_register();
    game_hot_hle_t3_register();
    game_hot_hle_t4_register();
    game_hot_hle_t5_register();
    game_hot_hle_t6_register();
    game_hot_hle_t7_register();
    game_hot_hle_t8_register();
    game_hot_hle_t9_register();
    game_hot_hle_t10_register();
    game_hot_hle_t11_register();
    game_hot_hle_t11_wk_register();
    game_hot_hle_t12_mdl_register();
    game_hot_hle_t12_nvn_register();
    game_hot_hle_t12_sys_register();
    game_hot_hle_t13_hk_register();
    game_hot_hle_t13_fld_register();
    game_hot_hle_t14_wait_register();
    game_hot_hle_t14_gfx_register();
    game_hot_hle_t15_draw_register();
    game_hot_hle_t15_ui_hk_register();
    game_hot_hle_t16_cull_register();
    game_hot_hle_t16_misc_register();
    game_hot_hle_t17_cloth_register();
    game_hot_hle_t18_phive_register();
    game_hot_hle_t19_p1_register();
    game_hot_hle_t18_p1_register();
    game_hot_hle_t20_cloth_sub_register();
    game_hot_hle_t20_cloth2_register();
    game_hot_hle_t20_hot_register();
    game_hot_hle_t21_island_register();
    game_hot_hle_t22_render_smp_register();
    game_hot_hle_t23_gsys_register();
    game_hot_hle_t23_world_register();
    game_hot_hle_t23_p1_register();
    game_hot_hle_t23_phive_register();
    game_hot_hle_t24_p1_hot_register();
    game_hot_hle_t25_phive_grp_register();
    game_hot_hle_t26_island_hot_register();
    game_hot_hle_t27_cold_leaves_register();
    game_hot_hle_t28_world_hot_register();
    game_hot_hle_t29_final_hot_register();
    nn_os_hot_hle_register();
    fontll_hle_register();
    acnh_perf_register();
    // W25: acnh_perf_register() overrides 0x0311ed90 & 0x0311eda0 with a pass-through wrapper that
    // calls dispatch_lookup(0x0311eda0) (the slow recompiled f_311eda0, bypassing t17's native C HLE!).
    // Disassembly proof (main_p8_071.c:1961): f_311ed90 is a 1-insn tail-branch thunk `b 0x0311eda0`.
    // Re-bind both 0x0311ed90 & 0x0311eda0 to t17's 0-ULP bit-exact native C hle_game_0311eda0!
    hle_override(0x0311ed90ull, hle_game_0311eda0, "hclSimulateOperator_thunk");
    hle_override(0x0311eda0ull, hle_game_0311eda0, "game_0311eda0_hcl_simulate_op");
    // W26: 0x02ab7c50 is a 1-insn tail-branch thunk `b 0x02ab7c60` in hot_0; bind it directly to t23_gsys's hle_game_02ab7c60!
    hle_override(0x02ab7c50ull, hle_game_02ab7c60, "gsys_Model_calcMtx_thunk");
    wiiu_dcache_flush(g_ptr(GUEST_LO), (size_t)(HEAP_BASE - GUEST_LO));
}

Module *loader_module(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < g_nmodules; i++) {
        if (g_modules[i].name && strcmp(g_modules[i].name, name) == 0) {
            return &g_modules[i];
        }
    }
    return NULL;
}
