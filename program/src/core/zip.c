#include "core/zip.h"

#include "core/fs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

uint32_t zip_crc32(uint32_t crc, const void *data, size_t len)
{
    static uint32_t table[256];
    static bool ready;
    const uint8_t *p = data;
    if (!ready) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    crc = ~crc;
    while (len--) crc = table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v & 0xFFFF); put16(p + 2, v >> 16); }
static unsigned get16(const uint8_t *p) { return (unsigned)p[0] | (unsigned)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return (uint32_t)get16(p) | (uint32_t)get16(p + 2) << 16; }

typedef struct {
    char name[PEN_PATH_MAX];
    uint32_t crc, size, offset;
} zentry;

typedef struct {
    FILE *f;
    zentry *e;
    int n, cap;
    uint32_t pos;
    unsigned dos_time, dos_date;
    char *err;
    size_t errcap;
    bool failed;
} zwriter;

static bool wfail(zwriter *z, const char *what, const char *path)
{
    if (!z->failed) snprintf(z->err, z->errcap, "%s: %s", what, path);
    z->failed = true;
    return false;
}

static bool add_file(zwriter *z, const char *path, const char *name)
{
    FILE *in = fs_open(path, "rb");
    uint8_t hdr[30], buf[65536];
    uint8_t *data = NULL;
    int64_t size = fs_size(path);
    size_t got = 0, nlen = strlen(name);
    zentry *e;
    if (!in) return wfail(z, "could not read", path);
    if (size < 0 || size > 0x7FFFFFFF || (uint64_t)z->pos + (uint64_t)size + nlen + 30 > 0xFFFFFFF0u) {
        fclose(in);
        return wfail(z, "too large for a zip", path);
    }
    data = malloc((size_t)size + 1);
    if (!data) { fclose(in); return wfail(z, "out of memory", path); }
    while (got < (size_t)size) {
        size_t r = fread(buf, 1, sizeof buf, in);
        if (r == 0) break;
        if (got + r > (size_t)size) r = (size_t)size - got;
        memcpy(data + got, buf, r);
        got += r;
    }
    fclose(in);
    if (got != (size_t)size) { free(data); return wfail(z, "could not read", path); }
    if (z->n == z->cap) {
        int cap = z->cap ? z->cap * 2 : 32;
        zentry *ne = realloc(z->e, (size_t)cap * sizeof *ne);
        if (!ne) { free(data); return wfail(z, "out of memory", path); }
        z->e = ne;
        z->cap = cap;
    }
    e = &z->e[z->n++];
    snprintf(e->name, sizeof e->name, "%s", name);
    e->crc = zip_crc32(0, data, got);
    e->size = (uint32_t)got;
    e->offset = z->pos;
    memset(hdr, 0, sizeof hdr);
    put32(hdr, 0x04034B50);
    put16(hdr + 4, 20);                 /* version needed: 2.0 */
    put16(hdr + 6, 0x0800);             /* names are UTF-8 */
    put16(hdr + 8, 0);                  /* stored */
    put16(hdr + 10, z->dos_time);
    put16(hdr + 12, z->dos_date);
    put32(hdr + 14, e->crc);
    put32(hdr + 18, e->size);
    put32(hdr + 22, e->size);
    put16(hdr + 26, (unsigned)nlen);
    if (fwrite(hdr, 1, 30, z->f) != 30 || fwrite(name, 1, nlen, z->f) != nlen || fwrite(data, 1, got, z->f) != got) {
        free(data);
        return wfail(z, "could not write", "the archive");
    }
    free(data);
    z->pos += 30 + (uint32_t)nlen + e->size;
    return true;
}

typedef struct {
    zwriter *z;
    const char *dir;
    const char *rel;
} walk_ctx;

static bool walk(const char *name, bool is_dir, void *user)
{
    walk_ctx *w = user, sub;
    char path[PEN_PATH_MAX], rel[PEN_PATH_MAX];
    if (!fs_join(path, w->dir, name)) return wfail(w->z, "path too long", name);
    if (w->rel[0]) snprintf(rel, sizeof rel, "%s/%s", w->rel, name);
    else snprintf(rel, sizeof rel, "%s", name);
    if (!is_dir) return add_file(w->z, path, rel);
    sub.z = w->z;
    sub.dir = path;
    sub.rel = rel;
    return fs_list_dir(path, walk, &sub) && !w->z->failed;
}

bool zip_write_dir(const char *zip_path, const char *dir, char *err, size_t cap)
{
    zwriter z;
    walk_ctx w;
    uint8_t end[22];
    uint32_t cd_start;
    time_t now = time(NULL);
    struct tm *t = localtime(&now);
    memset(&z, 0, sizeof z);
    z.err = err;
    z.errcap = cap;
    if (t) {
        z.dos_time = (unsigned)(t->tm_hour << 11 | t->tm_min << 5 | t->tm_sec / 2);
        z.dos_date = (unsigned)((t->tm_year - 80) << 9 | (t->tm_mon + 1) << 5 | t->tm_mday);
    }
    z.f = fs_open(zip_path, "wb");
    if (!z.f) { snprintf(err, cap, "could not create %s", zip_path); return false; }
    w.z = &z;
    w.dir = dir;
    w.rel = "";
    if (fs_is_dir(dir)) fs_list_dir(dir, walk, &w);
    cd_start = z.pos;
    for (int i = 0; i < z.n && !z.failed; i++) {
        uint8_t c[46];
        size_t nlen = strlen(z.e[i].name);
        memset(c, 0, sizeof c);
        put32(c, 0x02014B50);
        put16(c + 4, 20);
        put16(c + 6, 20);
        put16(c + 8, 0x0800);
        put16(c + 12, z.dos_time);
        put16(c + 14, z.dos_date);
        put32(c + 16, z.e[i].crc);
        put32(c + 20, z.e[i].size);
        put32(c + 24, z.e[i].size);
        put16(c + 28, (unsigned)nlen);
        put32(c + 42, z.e[i].offset);
        if (fwrite(c, 1, 46, z.f) != 46 || fwrite(z.e[i].name, 1, nlen, z.f) != nlen) wfail(&z, "could not write", zip_path);
        z.pos += 46 + (uint32_t)nlen;
    }
    memset(end, 0, sizeof end);
    put32(end, 0x06054B50);
    put16(end + 8, (unsigned)z.n);
    put16(end + 10, (unsigned)z.n);
    put32(end + 12, z.pos - cd_start);
    put32(end + 16, cd_start);
    if (!z.failed && fwrite(end, 1, 22, z.f) != 22) wfail(&z, "could not write", zip_path);
    if (fclose(z.f) != 0) wfail(&z, "could not write", zip_path);
    free(z.e);
    if (z.failed) fs_remove(zip_path);
    return !z.failed;
}

/* A name may not climb out of the folder or be absolute. */
static bool safe_name(const char *n)
{
    if (!n[0] || n[0] == '/' || n[0] == '\\' || strchr(n, ':')) return false;
    for (const char *p = n; *p;) {
        size_t len = strcspn(p, "/\\");
        if (len == 2 && p[0] == '.' && p[1] == '.') return false;
        p += len;
        if (*p) p++;
    }
    return true;
}

bool zip_extract(const char *zip_path, const char *dir, char *err, size_t cap)
{
    FILE *f = fs_open(zip_path, "rb");
    int64_t size = fs_size(zip_path);
    uint8_t *buf = NULL;
    uint32_t cd, n, pos;
    int64_t e = -1;
    bool ok = false;
    if (!f || size < 22 || size > 0x7FFFFFFF) {
        snprintf(err, cap, "could not read %s", zip_path);
        if (f) fclose(f);
        return false;
    }
    buf = malloc((size_t)size);
    if (!buf || fread(buf, 1, (size_t)size, f) != (size_t)size) {
        snprintf(err, cap, "could not read %s", zip_path);
        goto done;
    }
    for (int64_t i = size - 22; i >= 0 && i >= size - 22 - 65535; i--)
        if (get32(buf + i) == 0x06054B50) { e = i; break; }
    if (e < 0) { snprintf(err, cap, "not a zip archive"); goto done; }
    n = get16(buf + e + 10);
    cd = get32(buf + e + 16);
    pos = cd;
    if (!fs_mkdirs(dir)) { snprintf(err, cap, "could not create %s", dir); goto done; }
    for (uint32_t i = 0; i < n; i++) {
        char name[PEN_PATH_MAX], path[PEN_PATH_MAX], parent[PEN_PATH_MAX];
        uint32_t lh, csize, usize, crc;
        unsigned nlen, method, xlen, clen;
        FILE *out;
        if ((int64_t)pos + 46 > size || get32(buf + pos) != 0x02014B50) { snprintf(err, cap, "damaged archive"); goto done; }
        method = get16(buf + pos + 10);
        crc = get32(buf + pos + 16);
        csize = get32(buf + pos + 20);
        usize = get32(buf + pos + 24);
        nlen = get16(buf + pos + 28);
        xlen = get16(buf + pos + 30);
        clen = get16(buf + pos + 32);
        lh = get32(buf + pos + 42);
        if (nlen >= sizeof name || (int64_t)pos + 46 + nlen > size) { snprintf(err, cap, "damaged archive"); goto done; }
        memcpy(name, buf + pos + 46, nlen);
        name[nlen] = 0;
        pos += 46 + nlen + xlen + clen;
        if (nlen && (name[nlen - 1] == '/' || name[nlen - 1] == '\\')) continue;   /* a folder entry */
        if (!safe_name(name)) { snprintf(err, cap, "unsafe name in the archive: %s", name); goto done; }
        if (method != 0 || csize != usize) {
            snprintf(err, cap, "%s is compressed: only archives made by Export saves can be imported", name);
            goto done;
        }
        if ((int64_t)lh + 30 > size || get32(buf + lh) != 0x04034B50) { snprintf(err, cap, "damaged archive"); goto done; }
        lh += 30 + get16(buf + lh + 26) + get16(buf + lh + 28);
        if ((int64_t)lh + csize > size || zip_crc32(0, buf + lh, csize) != crc) {
            snprintf(err, cap, "%s is damaged (CRC)", name);
            goto done;
        }
        for (char *p = name; *p; p++)
            if (*p == '/' || *p == '\\') *p = PEN_PATH_SEP;
        if (!fs_join(path, dir, name) || !fs_dirname(parent, path) || !fs_mkdirs(parent)) {
            snprintf(err, cap, "could not create the folder for %s", name);
            goto done;
        }
        out = fs_open(path, "wb");
        if (!out || fwrite(buf + lh, 1, csize, out) != csize) {
            if (out) fclose(out);
            snprintf(err, cap, "could not write %s", path);
            goto done;
        }
        if (fclose(out) != 0) { snprintf(err, cap, "could not write %s", path); goto done; }
    }
    ok = true;
done:
    free(buf);
    fclose(f);
    return ok;
}
