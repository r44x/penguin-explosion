/* The game's 32-bit address space: one 4 GiB host reservation, so guest address a is g_mem + a.
   The guest's own permissions and HOS memory states are tracked here (the host pages are plain
   read/write once mapped). */
#ifndef PEN_HOS_MEMORY_H
#define PEN_HOS_MEMORY_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define MEM_PAGE 0x1000u

enum { MEM_R = 1, MEM_W = 2, MEM_X = 4 };

/* HOS memory states (svcQueryMemory). Only the low byte (the type) is reported for now. */
enum {
    MS_FREE = 0x00,
    MS_IO = 0x01,
    MS_STATIC = 0x02,
    MS_CODE = 0x03,          /* module text and ro */
    MS_CODE_DATA = 0x04,     /* module data and bss */
    MS_NORMAL = 0x05,        /* heap */
    MS_SHARED = 0x06,
    MS_ALIAS = 0x07,
    MS_ALIAS_CODE = 0x08,
    MS_ALIAS_CODE_DATA = 0x09,
    MS_IPC = 0x0A,
    MS_STACK = 0x0B,
    MS_THREAD_LOCAL = 0x0C,
    MS_TRANSFERRED = 0x0D,
    MS_SHARED_TRANSFERRED = 0x0E,
    MS_SHARED_CODE = 0x0F,
    MS_INACCESSIBLE = 0x10,
};

extern uint8_t *g_mem;
extern uint8_t g_mem_perm[1u << 20];   /* one byte per 4 KiB page: MEM_R | MEM_W | MEM_X, 0 = unmapped */

typedef struct {
    uint32_t base, size;
    uint32_t perm, state;
} mem_region;

bool mem_init(void);
void mem_shutdown(void);
/* Maps zeroed pages. addr and size must be page-aligned; the range must be free. */
bool mem_map(uint32_t addr, uint32_t size, uint32_t perm, uint32_t state);
bool mem_unmap(uint32_t addr, uint32_t size);
bool mem_protect(uint32_t addr, uint32_t size, uint32_t perm);
/* The region holding addr (a free gap if nothing is mapped there). */
void mem_query(uint32_t addr, mem_region *out);
/* The first free range of at least size bytes in [lo, hi), or 0. */
uint32_t mem_find_free(uint32_t lo, uint32_t hi, uint32_t size);

/* Atomic compare-and-swap of a guest word (the kernel's side of mutex words). */
bool mem_cas32(uint32_t a, uint32_t expect, uint32_t val);

static inline bool mem_ok(uint32_t a, uint32_t n, uint32_t perm)
{
    uint32_t last = a + n - 1;
    return (g_mem_perm[a >> 12] & perm) == perm && (g_mem_perm[last >> 12] & perm) == perm && last >= a;
}
static inline void *mem_ptr(uint32_t a) { return g_mem + a; }
static inline uint32_t mem_rd32(uint32_t a) { uint32_t v; memcpy(&v, g_mem + a, 4); return v; }
static inline void mem_wr32(uint32_t a, uint32_t v) { memcpy(g_mem + a, &v, 4); }
static inline uint64_t mem_rd64(uint32_t a) { uint64_t v; memcpy(&v, g_mem + a, 8); return v; }
static inline void mem_wr64(uint32_t a, uint64_t v) { memcpy(g_mem + a, &v, 8); }

#endif
