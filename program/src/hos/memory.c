#ifndef _WIN32
#define _DEFAULT_SOURCE   /* MAP_ANONYMOUS, MAP_NORESERVE, madvise */
#endif
#include "hos/memory.h"

#include "core/log.h"

#include <stdlib.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/mman.h>
#endif

uint8_t *g_mem;
uint8_t g_mem_perm[1u << 20];

/* 4 GiB plus a guard so an access that starts just below 4 GiB stays inside the reservation. */
#define RESERVE ((size_t)1 << 32 | 0x10000)
#define MAX_REGIONS 4096

static mem_region regions[MAX_REGIONS];   /* mapped regions, sorted by base, never overlapping */
static int nregions;

bool mem_init(void)
{
    if (g_mem)
        return true;
#ifdef _WIN32
    g_mem = VirtualAlloc(NULL, RESERVE, MEM_RESERVE, PAGE_NOACCESS);
#else
    g_mem = mmap(NULL, RESERVE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (g_mem == MAP_FAILED)
        g_mem = NULL;
#endif
    if (!g_mem) {
        LOGE(SUB_HOS, "can't reserve the game's 4 GiB address space");
        return false;
    }
    memset(g_mem_perm, 0, sizeof g_mem_perm);
    nregions = 0;
    return true;
}

void mem_shutdown(void)
{
    if (!g_mem)
        return;
#ifdef _WIN32
    VirtualFree(g_mem, 0, MEM_RELEASE);
#else
    munmap(g_mem, RESERVE);
#endif
    g_mem = NULL;
    nregions = 0;
}

static bool host_commit(uint32_t addr, uint32_t size)
{
#ifdef _WIN32
    return VirtualAlloc(g_mem + addr, size, MEM_COMMIT, PAGE_READWRITE) != NULL;
#else
    return mprotect(g_mem + addr, size, PROT_READ | PROT_WRITE) == 0;
#endif
}

static void host_release(uint32_t addr, uint32_t size)
{
#ifdef _WIN32
    VirtualFree(g_mem + addr, size, MEM_DECOMMIT);
#else
    madvise(g_mem + addr, size, MADV_DONTNEED);
    mprotect(g_mem + addr, size, PROT_NONE);
#endif
}

static void set_perm(uint32_t addr, uint32_t size, uint32_t perm)
{
    memset(g_mem_perm + (addr >> 12), (int)perm, size >> 12);
}

/* Splits regions so that addr is a region boundary. */
static bool split_at(uint32_t addr)
{
    for (int i = 0; i < nregions; i++) {
        mem_region *r = &regions[i];
        if (addr > r->base && addr - r->base < r->size) {
            if (nregions == MAX_REGIONS)
                return false;
            memmove(&regions[i + 1], &regions[i], (size_t)(nregions - i) * sizeof *r);
            nregions++;
            regions[i + 1].base = addr;
            regions[i + 1].size = r->size - (addr - r->base);
            r->size = addr - r->base;
            return true;
        }
    }
    return true;
}

static void merge(void)
{
    for (int i = 0; i + 1 < nregions;) {
        mem_region *a = &regions[i], *b = &regions[i + 1];
        if (a->base + a->size == b->base && a->perm == b->perm && a->state == b->state) {
            a->size += b->size;
            memmove(b, b + 1, (size_t)(nregions - i - 2) * sizeof *b);
            nregions--;
        } else {
            i++;
        }
    }
}

static bool range_ok(uint32_t addr, uint32_t size)
{
    return size && !(addr & (MEM_PAGE - 1)) && !(size & (MEM_PAGE - 1)) && (uint64_t)addr + size <= ((uint64_t)1 << 32);
}

bool mem_map(uint32_t addr, uint32_t size, uint32_t perm, uint32_t state)
{
    int i;
    if (!range_ok(addr, size) || nregions == MAX_REGIONS)
        return false;
    for (i = 0; i < nregions; i++)
        if (regions[i].base < addr + (uint64_t)size && addr < regions[i].base + (uint64_t)regions[i].size)
            return false;
    if (!host_commit(addr, size))
        return false;
    for (i = 0; i < nregions && regions[i].base < addr; i++) {}
    memmove(&regions[i + 1], &regions[i], (size_t)(nregions - i) * sizeof *regions);
    regions[i] = (mem_region){addr, size, perm, state};
    nregions++;
    set_perm(addr, size, perm);
    merge();
    return true;
}

bool mem_unmap(uint32_t addr, uint32_t size)
{
    if (!range_ok(addr, size) || !split_at(addr) || !split_at(addr + size))
        return false;
    for (int i = 0; i < nregions;) {
        if (regions[i].base >= addr && regions[i].base < addr + (uint64_t)size) {
            memmove(&regions[i], &regions[i + 1], (size_t)(nregions - i - 1) * sizeof *regions);
            nregions--;
        } else {
            i++;
        }
    }
    host_release(addr, size);
    set_perm(addr, size, 0);
    return true;
}

bool mem_protect(uint32_t addr, uint32_t size, uint32_t perm)
{
    if (!range_ok(addr, size) || !split_at(addr) || !split_at(addr + size))
        return false;
    for (int i = 0; i < nregions; i++)
        if (regions[i].base >= addr && regions[i].base < addr + (uint64_t)size)
            regions[i].perm = perm;
    set_perm(addr, size, perm);
    merge();
    return true;
}

void mem_query(uint32_t addr, mem_region *out)
{
    uint32_t gap_start = 0;
    for (int i = 0; i < nregions; i++) {
        const mem_region *r = &regions[i];
        if (addr >= r->base && addr - r->base < r->size) {
            *out = *r;
            return;
        }
        if (r->base > addr) {
            *out = (mem_region){gap_start, r->base - gap_start, 0, MS_FREE};
            return;
        }
        gap_start = r->base + r->size;
    }
    /* the last gap runs to the end of the address space; its size wraps to 0 at exactly 4 GiB */
    *out = (mem_region){gap_start, (uint32_t)(((uint64_t)1 << 32) - gap_start), 0, MS_FREE};
}

uint32_t mem_find_free(uint32_t lo, uint32_t hi, uint32_t size)
{
    uint64_t cand = lo;
    for (int i = 0; i < nregions; i++) {
        const mem_region *r = &regions[i];
        if (r->base + (uint64_t)r->size <= cand)
            continue;
        if (r->base >= cand + size)
            break;
        cand = (r->base + (uint64_t)r->size + MEM_PAGE - 1) & ~(uint64_t)(MEM_PAGE - 1);
    }
    return cand + size <= hi ? (uint32_t)cand : 0;
}

bool mem_cas32(uint32_t a, uint32_t expect, uint32_t val)
{
#ifdef _WIN32
    return (uint32_t)InterlockedCompareExchange((volatile LONG *)(g_mem + a), (LONG)val, (LONG)expect) == expect;
#else
    return __atomic_compare_exchange_n((uint32_t *)(g_mem + a), &expect, val, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
#endif
}
