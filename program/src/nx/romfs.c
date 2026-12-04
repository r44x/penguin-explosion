#include "nx/romfs.h"

#include <stdlib.h>
#include <string.h>

#define NONE 0xFFFFFFFFu

bool romfs_open(romfs *r, storage *s)
{
    uint8_t h[0x50];
    uint64_t dm_off, dm_size, fm_off, fm_size;
    memset(r, 0, sizeof *r);
    if (!storage_read(s, 0, h, sizeof h) || rd64(h) != 0x50)
        return false;
    dm_off = rd64(h + 0x18);
    dm_size = rd64(h + 0x20);
    fm_off = rd64(h + 0x38);
    fm_size = rd64(h + 0x40);
    r->data_off = rd64(h + 0x48);
    /* the walker's bounds checks subtract an entry size from the table sizes */
    if (dm_size < 0x18 || fm_size < 0x20 || dm_size > (256u << 20) || fm_size > (256u << 20))
        return false;
    r->s = s;
    r->dirs = storage_read_alloc(s, dm_off, (size_t)dm_size);
    r->files = storage_read_alloc(s, fm_off, (size_t)fm_size);
    r->dirs_size = dm_size;
    r->files_size = fm_size;
    if (!r->dirs || !r->files) {
        romfs_close(r);
        return false;
    }
    return true;
}

void romfs_close(romfs *r)
{
    free(r->dirs);
    free(r->files);
    memset(r, 0, sizeof *r);
}

typedef struct {
    const romfs *r;
    romfs_cb cb;
    void *user;
    char path[1024];
    int depth;
} walker;

static bool walk_dir(walker *w, uint32_t dir, size_t plen)
{
    const romfs *r = w->r;
    uint32_t child, file;
    if (dir > r->dirs_size - 0x18 || ++w->depth > 64)
        return false;
    file = rd32(r->dirs + dir + 0xC);
    for (int guard = 0; file != NONE; guard++) {
        const uint8_t *e;
        uint32_t nlen;
        if (file > r->files_size - 0x20 || guard > 1000000)
            return false;
        e = r->files + file;
        nlen = rd32(e + 0x1C);
        if (nlen > r->files_size - file - 0x20 || plen + 1 + nlen >= sizeof w->path)
            return false;
        w->path[plen] = '/';
        memcpy(w->path + plen + 1, e + 0x20, nlen);
        w->path[plen + 1 + nlen] = 0;
        if (!w->cb(w->path, r->data_off + rd64(e + 8), rd64(e + 0x10), w->user))
            return false;
        file = rd32(e + 4);
    }
    child = rd32(r->dirs + dir + 8);
    for (int guard = 0; child != NONE; guard++) {
        const uint8_t *e;
        uint32_t nlen;
        if (child > r->dirs_size - 0x18 || guard > 1000000)
            return false;
        e = r->dirs + child;
        nlen = rd32(e + 0x14);
        if (nlen > r->dirs_size - child - 0x18 || plen + 1 + nlen >= sizeof w->path)
            return false;
        w->path[plen] = '/';
        memcpy(w->path + plen + 1, e + 0x18, nlen);
        w->path[plen + 1 + nlen] = 0;
        if (!walk_dir(w, child, plen + 1 + nlen))
            return false;
        child = rd32(e + 4);
    }
    w->depth--;
    return true;
}

bool romfs_walk(const romfs *r, romfs_cb cb, void *user)
{
    walker *w = calloc(1, sizeof *w);
    bool ok;
    if (!w)
        return false;
    w->r = r;
    w->cb = cb;
    w->user = user;
    ok = walk_dir(w, 0, 0);
    free(w);
    return ok;
}

typedef struct {
    const char *want;
    uint64_t off, size;
    bool found;
} finder;

static bool find_cb(const char *path, uint64_t off, uint64_t size, void *user)
{
    finder *f = user;
    if (strcmp(path, f->want) != 0)
        return true;
    f->off = off;
    f->size = size;
    f->found = true;
    return false;
}

bool romfs_find(const romfs *r, const char *path, uint64_t *off, uint64_t *size)
{
    finder f = {path, 0, 0, false};
    romfs_walk(r, find_cb, &f);
    if (f.found) {
        *off = f.off;
        *size = f.size;
    }
    return f.found;
}
