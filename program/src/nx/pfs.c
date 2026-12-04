#include "nx/pfs.h"

#include <stdlib.h>
#include <string.h>

bool pfs_open(pfs *p, storage *s, uint64_t off)
{
    uint8_t h[16], *table;
    uint32_t count, strsize, esize;
    uint64_t table_size, data_off;
    bool hfs;

    memset(p, 0, sizeof *p);
    if (!storage_read(s, off, h, 16))
        return false;
    if (memcmp(h, "PFS0", 4) == 0)
        hfs = false;
    else if (memcmp(h, "HFS0", 4) == 0)
        hfs = true;
    else
        return false;
    count = rd32(h + 4);
    strsize = rd32(h + 8);
    esize = hfs ? 0x40 : 0x18;
    if (count > 100000 || strsize > (16u << 20))
        return false;
    table_size = (uint64_t)count * esize + strsize;
    table = storage_read_alloc(s, off + 16, (size_t)table_size);
    if (!table)
        return false;
    p->entries = calloc(count ? count : 1, sizeof *p->entries);
    if (!p->entries) {
        free(table);
        return false;
    }
    data_off = off + 16 + table_size;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = table + (size_t)i * esize;
        uint32_t name_off = rd32(e + 16);
        pfs_entry *pe = &p->entries[i];
        pe->offset = data_off + rd64(e);
        pe->size = rd64(e + 8);
        if (name_off < strsize) {
            const char *nm = (const char *)table + (size_t)count * esize + name_off;
            size_t n = strnlen(nm, strsize - name_off);
            if (n >= sizeof pe->name)
                n = sizeof pe->name - 1;
            memcpy(pe->name, nm, n);
            pe->name[n] = 0;
        }
    }
    p->count = (int)count;
    free(table);
    return true;
}

void pfs_free(pfs *p)
{
    free(p->entries);
    memset(p, 0, sizeof *p);
}

const pfs_entry *pfs_find(const pfs *p, const char *name)
{
    for (int i = 0; i < p->count; i++)
        if (strcmp(p->entries[i].name, name) == 0)
            return &p->entries[i];
    return NULL;
}

storage *pfs_entry_storage(storage *parent, const pfs_entry *e)
{
    return storage_sub(parent, e->offset, e->size);
}
