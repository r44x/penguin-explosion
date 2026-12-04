#include "nx/storage.h"
#include "core/fs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void storage_close(storage *s)
{
    if (s)
        s->close(s);
}

/* ---- file -------------------------------------------------------------------------------- */

typedef struct {
    storage base;
    FILE *f;
    uint64_t pos;       /* where the FILE is, to skip redundant seeks */
} file_storage;

static bool file_read(storage *s, uint64_t off, void *buf, size_t n)
{
    file_storage *fs = (file_storage *)s;
    if (off > s->size || n > s->size - off)
        return false;
    if (fs->pos != off && !fs_seek(fs->f, (int64_t)off))
        return false;
    if (n && fread(buf, 1, n, fs->f) != n) {
        fs->pos = UINT64_MAX;
        return false;
    }
    fs->pos = off + n;
    return true;
}

static void file_close(storage *s)
{
    fclose(((file_storage *)s)->f);
    free(s);
}

storage *storage_open_file(const char *path)
{
    int64_t size = fs_size(path);
    file_storage *fs;
    FILE *f;
    if (size < 0 || !(f = fs_open(path, "rb")))
        return NULL;
    fs = calloc(1, sizeof *fs);
    if (!fs) {
        fclose(f);
        return NULL;
    }
    fs->base.size = (uint64_t)size;
    fs->base.read = file_read;
    fs->base.close = file_close;
    fs->f = f;
    fs->pos = 0;
    return &fs->base;
}

/* ---- sub-range --------------------------------------------------------------------------- */

typedef struct {
    storage base;
    storage *parent;
    uint64_t off;
} sub_storage;

static bool sub_read(storage *s, uint64_t off, void *buf, size_t n)
{
    sub_storage *ss = (sub_storage *)s;
    if (off > s->size || n > s->size - off)
        return false;
    return storage_read(ss->parent, ss->off + off, buf, n);
}

static void plain_close(storage *s) { free(s); }

storage *storage_sub(storage *parent, uint64_t off, uint64_t size)
{
    sub_storage *ss;
    if (!parent || off > parent->size || size > parent->size - off)
        return NULL;
    ss = calloc(1, sizeof *ss);
    if (!ss)
        return NULL;
    ss->base.size = size;
    ss->base.read = sub_read;
    ss->base.close = plain_close;
    ss->parent = parent;
    ss->off = off;
    return &ss->base;
}

/* ---- chain: a view that owns what it reads from ----------------------------------------- */

typedef struct {
    storage base;
    storage *view, *owner;
} chain_storage;

static bool chain_read(storage *s, uint64_t off, void *buf, size_t n)
{
    return storage_read(((chain_storage *)s)->view, off, buf, n);
}

static void chain_close(storage *s)
{
    chain_storage *c = (chain_storage *)s;
    storage_close(c->view);
    storage_close(c->owner);
    free(c);
}

storage *storage_chain(storage *view, storage *owner)
{
    chain_storage *c = calloc(1, sizeof *c);
    if (!c) {
        storage_close(view);
        storage_close(owner);
        return NULL;
    }
    c->base.size = view->size;
    c->base.read = chain_read;
    c->base.close = chain_close;
    c->view = view;
    c->owner = owner;
    return &c->base;
}

/* ---- memory ------------------------------------------------------------------------------ */

typedef struct {
    storage base;
    uint8_t *data;
} mem_storage;

static bool mem_read(storage *s, uint64_t off, void *buf, size_t n)
{
    if (off > s->size || n > s->size - off)
        return false;
    memcpy(buf, ((mem_storage *)s)->data + off, n);
    return true;
}

static void mem_close(storage *s)
{
    free(((mem_storage *)s)->data);
    free(s);
}

storage *storage_mem(void *data, uint64_t size)
{
    mem_storage *ms = calloc(1, sizeof *ms);
    if (!ms)
        return NULL;
    ms->base.size = size;
    ms->base.read = mem_read;
    ms->base.close = mem_close;
    ms->data = data;
    return &ms->base;
}

/* ---- helpers ----------------------------------------------------------------------------- */

void *storage_read_alloc(storage *s, uint64_t off, size_t n)
{
    void *p = malloc(n ? n : 1);
    if (p && !storage_read(s, off, p, n)) {
        free(p);
        p = NULL;
    }
    return p;
}

bool storage_save(storage *s, uint64_t off, uint64_t n, const char *path)
{
    enum { CHUNK = 4 << 20 };
    FILE *f = fs_open(path, "wb");
    uint8_t *buf = malloc(CHUNK);
    bool ok = f && buf;
    while (ok && n) {
        size_t k = n < CHUNK ? (size_t)n : CHUNK;
        ok = storage_read(s, off, buf, k) && fwrite(buf, 1, k, f) == k;
        off += k;
        n -= k;
    }
    free(buf);
    if (f && fclose(f) != 0)
        ok = false;
    return ok;
}
