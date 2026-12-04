/* Puts a game's ExeFS modules (rtld, main, sdk, subsdk*) into the guest address space the way
   the Switch's loader does: one after another, text RX, ro R, data+bss RW. rtld then links them
   itself when the game starts. Symbol names are kept for logs and traces. */
#ifndef PEN_HOS_LOADER_H
#define PEN_HOS_LOADER_H

#include "nx/storage.h"

#define LOADER_MAX_MODULES 13

typedef struct {
    char name[16];
    char build_id[41];
    uint32_t base, size;              /* whole module, page-aligned */
    uint32_t text, text_size, ro, ro_size, data, data_size, bss_size;
    uint32_t nsyms;
    uint32_t *sym_addr;               /* sorted by address */
    uint32_t *sym_size;
    char **sym_name;
} loaded_module;

typedef struct {
    loaded_module mods[LOADER_MAX_MODULES];
    int count;
    uint32_t entry;                   /* the first module's start */
    /* from main.npdm */
    uint8_t main_prio, main_core;
    uint32_t main_stack;
    bool is_64bit;
    uint32_t address_space;           /* 0: 32-bit, 1: 64-bit old, 2: 32-bit no reserved, 3: 64-bit */
} game_image;

/* exefs: the game's ExeFS (a PFS0). Fills g_mem; mem_init must have run. */
bool loader_load(game_image *img, storage *exefs, uint32_t base, char *msg, size_t cap);
void loader_free(game_image *img);
/* "sdk!nn::os::CreateThread+0x10" style name for an address (out needs ~160 bytes). */
void loader_describe(const game_image *img, uint32_t addr, char *out, size_t cap);
/* The address of an exported symbol (mangled name), or 0. */
uint32_t loader_find_symbol(const game_image *img, const char *name);

#endif
