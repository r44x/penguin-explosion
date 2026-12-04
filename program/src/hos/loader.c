#include "hos/loader.h"

#include "core/log.h"
#include "hos/memory.h"
#include "nx/nso.h"
#include "nx/pfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ALIGN_UP(x) (((x) + MEM_PAGE - 1) & ~(MEM_PAGE - 1))

/* ELF32 dynamic tags */
#define DT_HASH 4
#define DT_STRTAB 5
#define DT_SYMTAB 6
#define DT_STRSZ 10

static int sym_cmp(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

/* Reads the module's exported symbols through MOD0 -> .dynamic -> .dynsym (before relocation,
   symbol values are offsets from the module base). */
static void read_symbols(loaded_module *m, const uint8_t *img, uint32_t img_size)
{
    uint32_t mod0, dyn, strtab = 0, symtab = 0, hash = 0, strsz = 0, nchain, n = 0;
    struct { uint32_t addr; uint32_t name; uint32_t size; } *tmp;
    if (img_size < 8 || (mod0 = rd32(img + 4)) > img_size - 0x1C || memcmp(img + mod0, "MOD0", 4) != 0)
        return;
    dyn = mod0 + rd32(img + mod0 + 4);
    for (uint32_t p = dyn; p + 8 <= img_size; p += 8) {
        uint32_t tag = rd32(img + p), val = rd32(img + p + 4);
        if (tag == 0) break;
        if (tag == DT_HASH) hash = val;
        else if (tag == DT_STRTAB) strtab = val;
        else if (tag == DT_SYMTAB) symtab = val;
        else if (tag == DT_STRSZ) strsz = val;
    }
    if (!hash || !strtab || !symtab || hash + 8 > img_size || strtab + strsz > img_size)
        return;
    nchain = rd32(img + hash + 4);
    if (nchain > 1000000 || symtab + (uint64_t)nchain * 16 > img_size)
        return;
    tmp = malloc(nchain * sizeof *tmp + 1);
    if (!tmp)
        return;
    for (uint32_t k = 1; k < nchain; k++) {
        const uint8_t *s = img + symtab + k * 16;
        uint32_t name = rd32(s), value = rd32(s + 4), shndx = rd16(s + 14);
        if (shndx == 0 || value == 0 || name >= strsz)
            continue;
        tmp[n].addr = m->base + value;
        tmp[n].name = name;
        tmp[n].size = rd32(s + 8);
        n++;
    }
    qsort(tmp, n, sizeof *tmp, sym_cmp);
    m->sym_addr = malloc(n * sizeof *m->sym_addr + 1);
    m->sym_name = malloc(n * sizeof *m->sym_name + 1);
    m->sym_size = malloc(n * sizeof *m->sym_size + 1);
    if (m->sym_addr && m->sym_name && m->sym_size) {
        for (uint32_t k = 0; k < n; k++) {
            const char *s = (const char *)img + strtab + tmp[k].name;
            size_t len = strnlen(s, strsz - tmp[k].name);
            char *copy = malloc(len + 1);
            if (!copy) break;
            memcpy(copy, s, len);
            copy[len] = 0;
            m->sym_addr[k] = tmp[k].addr;
            m->sym_name[k] = copy;
            m->sym_size[k] = tmp[k].size;
            m->nsyms = k + 1;
        }
    }
    free(tmp);
}

static bool map_module(loaded_module *m, const nso *n)
{
    uint32_t text_end = ALIGN_UP(n->text.mem_off + n->text.size);
    uint32_t ro_end = ALIGN_UP(n->ro.mem_off + n->ro.size);
    uint32_t end = ALIGN_UP(n->data.mem_off + n->data.size + n->bss_size);
    if (n->text.mem_off != 0 || n->ro.mem_off < text_end || n->data.mem_off < ro_end ||
        (n->ro.mem_off & (MEM_PAGE - 1)) || (n->data.mem_off & (MEM_PAGE - 1)))
        return false;
    if (!mem_map(m->base, text_end, MEM_R | MEM_X, MS_CODE) ||
        !mem_map(m->base + n->ro.mem_off, ro_end - n->ro.mem_off, MEM_R, MS_CODE) ||
        !mem_map(m->base + n->data.mem_off, end - n->data.mem_off, MEM_R | MEM_W, MS_CODE_DATA))
        return false;
    memcpy(mem_ptr(m->base), n->image, n->image_size < end ? n->image_size : end);
    m->size = end;
    m->text = m->base;
    m->text_size = n->text.size;
    m->ro = m->base + n->ro.mem_off;
    m->ro_size = n->ro.size;
    m->data = m->base + n->data.mem_off;
    m->data_size = n->data.size;
    m->bss_size = n->bss_size;
    return true;
}

bool loader_load(game_image *img, storage *exefs, uint32_t base, char *msg, size_t cap)
{
    /* the Switch's order: rtld first (it runs first), then main, subsdk0-9, sdk last */
    static const char *order[] = {"rtld", "main", "subsdk0", "subsdk1", "subsdk2", "subsdk3", "subsdk4",
                                  "subsdk5", "subsdk6", "subsdk7", "subsdk8", "subsdk9", "sdk"};
    pfs p;
    const pfs_entry *e;
    uint32_t addr = base;
    memset(img, 0, sizeof *img);
    if (!pfs_open(&p, exefs, 0)) {
        snprintf(msg, cap, "the ExeFS isn't readable");
        return false;
    }
    if ((e = pfs_find(&p, "main.npdm")) != NULL && e->size >= 0x80) {
        uint8_t h[0x80];
        if (storage_read(exefs, e->offset, h, sizeof h) && memcmp(h, "META", 4) == 0) {
            img->is_64bit = h[0xC] & 1;
            img->address_space = (h[0xC] >> 1) & 7;
            img->main_prio = h[0xE];
            img->main_core = h[0xF];
            img->main_stack = rd32(h + 0x1C);
        }
    }
    if (img->is_64bit) {
        snprintf(msg, cap, "this is a 64-bit program; only 32-bit games are handled");
        pfs_free(&p);
        return false;
    }
    for (size_t k = 0; k < sizeof order / sizeof *order; k++) {
        nso n;
        storage *s;
        loaded_module *m;
        char err[128];
        if ((e = pfs_find(&p, order[k])) == NULL)
            continue;
        s = pfs_entry_storage(exefs, e);
        memset(&n, 0, sizeof n);
        if (!s || !nso_load(&n, s, err, sizeof err)) {
            snprintf(msg, cap, "%s: %s", order[k], s ? err : "can't open");
            storage_close(s);
            goto fail;
        }
        storage_close(s);
        m = &img->mods[img->count];
        snprintf(m->name, sizeof m->name, "%s", order[k]);
        nso_build_id_hex(&n, m->build_id);
        m->base = addr;
        if (!map_module(m, &n)) {
            snprintf(msg, cap, "%s: can't map its segments at 0x%08X", order[k], addr);
            nso_free(&n);
            goto fail;
        }
        read_symbols(m, n.image, n.image_size);
        nso_free(&n);
        LOGI(SUB_HOS, "loaded %-8s at 0x%08X-0x%08X (text 0x%X, %u symbols)", m->name, m->base, m->base + m->size,
             m->text_size, m->nsyms);
        img->count++;
        addr = ALIGN_UP(addr + m->size);
    }
    pfs_free(&p);
    if (img->count == 0 || strcmp(img->mods[0].name, "rtld") != 0) {
        snprintf(msg, cap, "no rtld module in the ExeFS");
        loader_free(img);
        return false;
    }
    img->entry = img->mods[0].base;
    return true;
fail:
    pfs_free(&p);
    loader_free(img);
    return false;
}

void loader_free(game_image *img)
{
    for (int k = 0; k < img->count; k++) {
        loaded_module *m = &img->mods[k];
        for (uint32_t j = 0; j < m->nsyms; j++)
            free(m->sym_name[j]);
        free(m->sym_name);
        free(m->sym_addr);
        free(m->sym_size);
    }
    memset(img, 0, sizeof *img);
}

void loader_describe(const game_image *img, uint32_t addr, char *out, size_t cap)
{
    for (int k = 0; k < img->count; k++) {
        const loaded_module *m = &img->mods[k];
        uint32_t lo = 0, hi = m->nsyms;
        if (addr < m->base || addr - m->base >= m->size)
            continue;
        while (lo < hi) {   /* last symbol at or below addr */
            uint32_t mid = (lo + hi) / 2;
            if (m->sym_addr[mid] <= addr) lo = mid + 1;
            else hi = mid;
        }
        if (lo > 0 && addr - m->sym_addr[lo - 1] < (m->sym_size[lo - 1] ? m->sym_size[lo - 1] : 4))
            snprintf(out, cap, "%s!%s+0x%X", m->name, m->sym_name[lo - 1], addr - m->sym_addr[lo - 1]);
        else
            snprintf(out, cap, "%s+0x%X", m->name, addr - m->base);
        return;
    }
    snprintf(out, cap, "0x%08X", addr);
}

uint32_t loader_find_symbol(const game_image *img, const char *name)
{
    for (int k = 0; k < img->count; k++)
        for (uint32_t j = 0; j < img->mods[k].nsyms; j++)
            if (strcmp(img->mods[k].sym_name[j], name) == 0)
                return img->mods[k].sym_addr[j];
    return 0;
}
