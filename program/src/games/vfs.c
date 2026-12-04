#include "games/vfs.h"

#include "formats/zstd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ENTRIES 200000

static char *read_name(const uint8_t *t, size_t len, size_t *pos)
{
    uint32_t n;
    char *s;
    if (*pos + 4 > len) return NULL;
    n = rd32(t + *pos);
    *pos += 4;
    if (n > 4096 || *pos + n > len) return NULL;
    if (!(s = malloc(n + 1))) return NULL;
    memcpy(s, t + *pos, n);
    s[n] = 0;
    *pos += n;
    return s;
}

bool vfs_open(vfs *v, storage *s, char *msg, size_t cap)
{
    uint8_t h[12], *tab = NULL, *names = NULL;
    uint64_t names_off, names_len;
    size_t tab_len, pos = 0;
    memset(v, 0, sizeof *v);
    if (!storage_read(s, 0, h, sizeof h) || memcmp(h, "VFS3", 4) != 0) {
        snprintf(msg, cap, "not a VFS3 archive");
        return false;
    }
    v->ndirs = (int)rd32(h + 8);
    if (v->ndirs < 1 || v->ndirs > 100000) goto bad;
    /* directories, then the file count; read generously and check as we go */
    tab_len = 12 + (size_t)v->ndirs * 20 + 4;
    if (!(tab = storage_read_alloc(s, 0, tab_len))) goto bad;
    v->nfiles = (int)rd32(tab + tab_len - 4);
    free(tab);
    if (v->nfiles < 0 || v->nfiles > MAX_ENTRIES) goto bad;
    tab_len = 12 + (size_t)v->ndirs * 20 + 4 + (size_t)v->nfiles * 40 + 8;
    if (tab_len > s->size || !(tab = storage_read_alloc(s, 0, tab_len))) goto bad;
    pos = 12 + (size_t)v->ndirs * 20 + 4;
    v->files = calloc((size_t)v->nfiles + 1, sizeof *v->files);
    v->dir_names = calloc((size_t)v->ndirs + 1, sizeof *v->dir_names);
    if (!v->files || !v->dir_names) goto bad;
    for (int i = 0; i < v->nfiles; i++, pos += 40) {
        vfs_entry *e = &v->files[i];
        e->offset = rd64(tab + pos);
        e->stored = rd64(tab + pos + 8);
        e->size = rd64(tab + pos + 16);
        e->hash = rd32(tab + pos + 24);
        e->storage = rd32(tab + pos + 32);
        e->dir = rd32(tab + pos + 36);
    }
    names_off = rd32(tab + pos);
    {   /* the data starts after the name-table offset, aligned to the header's alignment (0x20) */
        uint64_t align = rd32(h + 4);
        if (!align || (align & (align - 1)) || align > 0x10000) goto bad;
        v->data = (tab_len - 8 + 4 + align - 1) & ~(align - 1);
    }
    free(tab);
    tab = NULL;
    if (names_off < v->data || names_off >= s->size) goto bad;
    names_len = s->size - names_off;
    if (names_len > (64u << 20) || !(names = storage_read_alloc(s, names_off, (size_t)names_len))) goto bad;
    pos = 0;
    if (rd32(names) != (uint32_t)v->nfiles) goto bad;
    pos = 4;
    for (int i = 0; i < v->nfiles; i++)
        if (!(v->files[i].name = read_name(names, (size_t)names_len, &pos))) goto bad;
    if (pos + 4 <= names_len && rd32(names + pos) == (uint32_t)v->ndirs) {
        pos += 4;
        for (int i = 0; i < v->ndirs; i++)
            if (!(v->dir_names[i] = read_name(names, (size_t)names_len, &pos))) goto bad;
    }
    free(names);
    for (int i = 0; i < v->nfiles; i++)
        if (v->files[i].offset + v->files[i].stored > s->size - v->data) goto bad;
    v->s = s;
    return true;
bad:
    free(tab);
    free(names);
    vfs_close(v);
    snprintf(msg, cap, "damaged VFS3 archive");
    return false;
}

void vfs_close(vfs *v)
{
    for (int i = 0; v->files && i < v->nfiles; i++) free(v->files[i].name);
    for (int i = 0; v->dir_names && i < v->ndirs; i++) free(v->dir_names[i]);
    free(v->files);
    free(v->dir_names);
    memset(v, 0, sizeof *v);
}

void vfs_path(const vfs *v, int index, char *out, size_t cap)
{
    const vfs_entry *e = &v->files[index];
    const char *dir = e->dir < (uint32_t)v->ndirs && v->dir_names[e->dir] ? v->dir_names[e->dir] : "";
    snprintf(out, cap, "%s%s%s", dir, dir[0] ? "/" : "", e->name ? e->name : "?");
}

uint8_t *vfs_read(vfs *v, int index, char *msg, size_t cap)
{
    const vfs_entry *e;
    uint8_t *stored, *out;
    long n;
    if (index < 0 || index >= v->nfiles) {
        snprintf(msg, cap, "no such entry");
        return NULL;
    }
    e = &v->files[index];
    if (e->size > (512u << 20) || e->stored > (512u << 20)) {
        snprintf(msg, cap, "entry too large");
        return NULL;
    }
    if (!(out = malloc((size_t)e->size + 1))) {
        snprintf(msg, cap, "out of memory");
        return NULL;
    }
    if (e->storage == 0) {
        if (e->size != e->stored || (e->size && !storage_read(v->s, v->data + e->offset, out, (size_t)e->size))) {
            snprintf(msg, cap, "can't read the entry");
            free(out);
            return NULL;
        }
        return out;
    }
    if (e->storage != 3) {
        snprintf(msg, cap, "unknown storage type %u", e->storage);
        free(out);
        return NULL;
    }
    if (!(stored = storage_read_alloc(v->s, v->data + e->offset, (size_t)e->stored))) {
        snprintf(msg, cap, "can't read the entry");
        free(out);
        return NULL;
    }
    n = zstd_decompress(stored, (size_t)e->stored, out, (size_t)e->size);
    free(stored);
    if (n != (long)e->size) {
        snprintf(msg, cap, "the entry doesn't decompress (zstd)");
        free(out);
        return NULL;
    }
    return out;
}
