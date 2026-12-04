/* Zstandard decoder, from RFC 8878: frames; raw, RLE and compressed blocks; Huffman-coded
   literals (one or four streams, with tree reuse); FSE-coded sequences (predefined, RLE,
   described and repeated tables); repeat offsets; content checksums (XXH64). No dictionaries. */
#include "formats/zstd.h"

#include <stdlib.h>
#include <string.h>

#define MAX_BLOCK (128 * 1024)

/* ---- XXH64 ---- */

#define XP1 0x9E3779B185EBCA87ull
#define XP2 0xC2B2AE3D27D4EB4Full
#define XP3 0x165667B19E3779F9ull
#define XP4 0x85EBCA77C2B2AE63ull
#define XP5 0x27D4EB2F165667C5ull

static uint64_t rotl64(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
static uint64_t le64(const uint8_t *p) { uint64_t v = 0; for (int i = 7; i >= 0; i--) v = v << 8 | p[i]; return v; }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t xround(uint64_t acc, uint64_t in) { return rotl64(acc + in * XP2, 31) * XP1; }
static uint64_t xmerge(uint64_t acc, uint64_t v) { acc ^= xround(0, v); return acc * XP1 + XP4; }

uint64_t xxh64(const void *data, size_t len, uint64_t seed)
{
    const uint8_t *p = data, *end = p + len;
    uint64_t h;
    if (len >= 32) {
        uint64_t v1 = seed + XP1 + XP2, v2 = seed + XP2, v3 = seed, v4 = seed - XP1;
        const uint8_t *limit = end - 32;
        do {
            v1 = xround(v1, le64(p)); p += 8;
            v2 = xround(v2, le64(p)); p += 8;
            v3 = xround(v3, le64(p)); p += 8;
            v4 = xround(v4, le64(p)); p += 8;
        } while (p <= limit);
        h = rotl64(v1, 1) + rotl64(v2, 7) + rotl64(v3, 12) + rotl64(v4, 18);
        h = xmerge(h, v1);
        h = xmerge(h, v2);
        h = xmerge(h, v3);
        h = xmerge(h, v4);
    } else {
        h = seed + XP5;
    }
    h += len;
    for (; p + 8 <= end; p += 8) h = rotl64(h ^ xround(0, le64(p)), 27) * XP1 + XP4;
    if (p + 4 <= end) { h = rotl64(h ^ (uint64_t)le32(p) * XP1, 23) * XP2 + XP3; p += 4; }
    for (; p < end; p++) h = rotl64(h ^ (uint64_t)*p * XP5, 11) * XP1;
    h ^= h >> 33;
    h *= XP2;
    h ^= h >> 29;
    h *= XP3;
    h ^= h >> 32;
    return h;
}

/* ---- bit streams ---- */

static int highbit(uint32_t v)
{
    int n = -1;
    while (v) { v >>= 1; n++; }
    return n;
}

/* bits [pos, pos+n) of a little-endian bit string; bits before 0 read as zero (n <= 56) */
static uint64_t bits_at(const uint8_t *p, size_t len, int64_t pos, int n)
{
    uint64_t w = 0;
    size_t byte;
    if (n <= 0) return 0;
    if (pos < 0) {
        int keep = n + (int)pos;
        return keep > 0 ? bits_at(p, len, 0, keep) << (-pos) : 0;
    }
    byte = (size_t)(pos >> 3);
    for (int i = 7; i >= 0; i--)
        w = w << 8 | (byte + (size_t)i < len ? p[byte + (size_t)i] : 0);
    return (w >> (pos & 7)) & ((1ull << n) - 1);
}

typedef struct {
    const uint8_t *p;
    size_t len;
    int64_t pos;   /* bits not yet read (reading goes towards 0) */
} bwd;

static bool bwd_init(bwd *b, const uint8_t *p, size_t len)
{
    if (!len || !p[len - 1]) return false;
    b->p = p;
    b->len = len;
    b->pos = (int64_t)len * 8 - (8 - highbit(p[len - 1]));
    return true;
}

static uint32_t bwd_read(bwd *b, int n)
{
    b->pos -= n;
    return (uint32_t)bits_at(b->p, b->len, b->pos, n);
}

static uint32_t bwd_peek(const bwd *b, int n) { return (uint32_t)bits_at(b->p, b->len, b->pos - n, n); }

/* ---- FSE ---- */

typedef struct {
    uint8_t sym, nb;
    uint16_t base;
} fse_entry;

typedef struct {
    fse_entry t[512];
    int al;
} fse_table;

static bool fse_build(fse_table *f, const int16_t *norm, int nsym, int al)
{
    int size = 1 << al, high = size - 1, step = (size >> 1) + (size >> 3) + 3, mask = size - 1, pos = 0;
    uint16_t next[256];
    if (al > 9 || nsym > 256) return false;
    for (int s = 0; s < nsym; s++) {
        if (norm[s] == -1) {
            f->t[high--].sym = (uint8_t)s;
            next[s] = 1;
        } else {
            next[s] = (uint16_t)norm[s];
        }
    }
    for (int s = 0; s < nsym; s++)
        for (int i = 0; i < norm[s]; i++) {
            f->t[pos].sym = (uint8_t)s;
            do pos = (pos + step) & mask; while (pos > high);
        }
    if (pos != 0) return false;
    for (int u = 0; u < size; u++) {
        uint8_t s = f->t[u].sym;
        uint16_t ns = next[s]++;
        f->t[u].nb = (uint8_t)(al - highbit(ns));
        f->t[u].base = (uint16_t)((ns << f->t[u].nb) - size);
    }
    f->al = al;
    return true;
}

/* An FSE table description (forward bit stream). Returns bytes used, or -1. */
static long fse_read(fse_table *f, const uint8_t *src, size_t len, int max_al, int max_sym)
{
    int16_t norm[256];
    int64_t pos = 0;
    int al, remaining, threshold, nb, sym = 0;
    if (!len) return -1;
    al = (int)bits_at(src, len, 0, 4) + 5;
    pos = 4;
    if (al > max_al) return -1;
    remaining = (1 << al) + 1;
    threshold = 1 << al;
    nb = al + 1;
    while (remaining > 1 && sym <= max_sym) {
        int max = (2 * threshold - 1) - remaining, count;
        uint32_t low = (uint32_t)bits_at(src, len, pos, nb - 1);
        if ((int)low < max) {
            count = (int)low;
            pos += nb - 1;
        } else {
            count = (int)bits_at(src, len, pos, nb);
            if (count >= threshold) count -= max;
            pos += nb;
        }
        count--;
        norm[sym++] = (int16_t)count;
        remaining -= count < 0 ? -count : count;
        if (count == 0) {
            uint32_t r;
            do {
                r = (uint32_t)bits_at(src, len, pos, 2);
                pos += 2;
                for (uint32_t k = 0; k < r && sym <= max_sym; k++) norm[sym++] = 0;
            } while (r == 3);
        }
        while (remaining < threshold) {
            nb--;
            threshold >>= 1;
        }
        if ((size_t)((pos + 7) >> 3) > len) return -1;
    }
    if (remaining != 1 || sym > max_sym + 1) return -1;
    if (!fse_build(f, norm, sym, al)) return -1;
    return (long)((pos + 7) >> 3);
}

static void fse_rle(fse_table *f, uint8_t sym)
{
    f->t[0].sym = sym;
    f->t[0].nb = 0;
    f->t[0].base = 0;
    f->al = 0;
}

/* ---- the predefined sequence tables and code values ---- */

static const int16_t ll_default[36] = {4, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 2, 2,
                                       2, 2, 2, 2, 2, 2, 2, 3, 2, 1, 1, 1, 1, 1, -1, -1, -1, -1};
static const int16_t ml_default[53] = {1, 4, 3, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                                       1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1, -1, -1};
static const int16_t of_default[29] = {1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1};

static const uint32_t ll_base[36] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 18,
                                     20, 22, 24, 28, 32, 40, 48, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536};
static const uint8_t ll_bits[36] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1,
                                    1, 1, 2, 2, 3, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
static const uint32_t ml_base[53] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20,
                                     21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 37, 39, 41,
                                     43, 47, 51, 59, 67, 83, 99, 131, 259, 515, 1027, 2051, 4099, 8195, 16387, 32771, 65539};
static const uint8_t ml_bits[53] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                    0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 4, 4, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

/* ---- the decoder ---- */

typedef struct {
    uint8_t sym, nb;
} huf_entry;

typedef struct {
    huf_entry huf[1 << 11];
    int huf_bits;
    bool have_huf;
    fse_table ll, of, ml;
    bool have_ll, have_of, have_ml;
    uint32_t rep[3];
    uint8_t lit[MAX_BLOCK + 64];
} zctx;

/* A Huffman tree description. Returns bytes used, or -1. */
static long huf_read(zctx *z, const uint8_t *src, size_t len)
{
    uint8_t w[256];
    int n = 0, maxbits, pos = 0;
    long used;
    uint32_t total = 0, rest;
    if (!len) return -1;
    if (src[0] >= 128) {
        n = src[0] - 127;
        used = 1 + (n + 1) / 2;
        if ((size_t)used > len) return -1;
        for (int i = 0; i < n; i++) {
            uint8_t b = src[1 + i / 2];
            w[i] = (uint8_t)((i & 1) ? b & 15 : b >> 4);
        }
    } else {
        fse_table f;
        bwd b;
        long c;
        uint32_t s1, s2;
        size_t hb = src[0];
        if (1 + hb > len) return -1;
        if ((c = fse_read(&f, src + 1, hb, 6, 255)) < 0 || !bwd_init(&b, src + 1 + c, hb - (size_t)c)) return -1;
        s1 = bwd_read(&b, f.al);
        s2 = bwd_read(&b, f.al);
        for (;;) {
            if (n >= 254) return -1;
            w[n++] = f.t[s1].sym;
            s1 = f.t[s1].base + bwd_read(&b, f.t[s1].nb);
            if (b.pos < 0) { w[n++] = f.t[s2].sym; break; }
            w[n++] = f.t[s2].sym;
            s2 = f.t[s2].base + bwd_read(&b, f.t[s2].nb);
            if (b.pos < 0) { w[n++] = f.t[s1].sym; break; }
        }
        used = 1 + (long)hb;
    }
    for (int i = 0; i < n; i++) {
        if (w[i] > 11) return -1;
        if (w[i]) total += 1u << (w[i] - 1);
    }
    if (!total) return -1;
    maxbits = highbit(total) + 1;
    rest = (1u << maxbits) - total;
    if (rest & (rest - 1) || maxbits > 11 || n >= 256) return -1;
    w[n++] = (uint8_t)(highbit(rest) + 1);
    for (int wt = 1; wt <= maxbits; wt++)
        for (int s = 0; s < n; s++)
            if (w[s] == wt) {
                int count = 1 << (wt - 1);
                for (int k = 0; k < count; k++) {
                    z->huf[pos + k].sym = (uint8_t)s;
                    z->huf[pos + k].nb = (uint8_t)(maxbits + 1 - wt);
                }
                pos += count;
            }
    if (pos != 1 << maxbits) return -1;
    z->huf_bits = maxbits;
    z->have_huf = true;
    return used;
}

static bool huf_stream(const zctx *z, const uint8_t *src, size_t len, uint8_t *out, size_t n)
{
    bwd b;
    if (!bwd_init(&b, src, len)) return false;
    for (size_t i = 0; i < n; i++) {
        const huf_entry *e = &z->huf[bwd_peek(&b, z->huf_bits)];
        out[i] = e->sym;
        b.pos -= e->nb;
    }
    return b.pos == 0;
}

/* The literals section. Returns bytes used, or -1; *nlit gets the literal count. */
static long literals(zctx *z, const uint8_t *src, size_t len, size_t *nlit)
{
    uint32_t type, sf, regen, comp = 0, hdr;
    if (!len) return -1;
    type = src[0] & 3;
    sf = (src[0] >> 2) & 3;
    if (type < 2) {
        switch (sf) {
        case 0: case 2: regen = src[0] >> 3; hdr = 1; break;
        case 1: if (len < 2) return -1; regen = (src[0] >> 4) + ((uint32_t)src[1] << 4); hdr = 2; break;
        default: if (len < 3) return -1; regen = (src[0] >> 4) + ((uint32_t)src[1] << 4) + ((uint32_t)src[2] << 12); hdr = 3; break;
        }
        if (regen > MAX_BLOCK) return -1;
        if (type == 0) {
            if (hdr + regen > len) return -1;
            memcpy(z->lit, src + hdr, regen);
            *nlit = regen;
            return (long)(hdr + regen);
        }
        if (hdr + 1 > len) return -1;
        memset(z->lit, src[hdr], regen);
        *nlit = regen;
        return (long)hdr + 1;
    }
    {
        uint32_t h;
        bool four = sf != 0;
        const uint8_t *p;
        size_t avail;
        if (sf < 2) {
            if (len < 3) return -1;
            h = src[0] | (uint32_t)src[1] << 8 | (uint32_t)src[2] << 16;
            regen = (h >> 4) & 0x3FF;
            comp = (h >> 14) & 0x3FF;
            hdr = 3;
        } else if (sf == 2) {
            if (len < 4) return -1;
            h = le32(src);
            regen = (h >> 4) & 0x3FFF;
            comp = h >> 18;
            hdr = 4;
        } else {
            uint64_t h5;
            if (len < 5) return -1;
            h5 = le32(src) | (uint64_t)src[4] << 32;
            regen = (uint32_t)(h5 >> 4) & 0x3FFFF;
            comp = (uint32_t)(h5 >> 22) & 0x3FFFF;
            hdr = 5;
        }
        if (regen > MAX_BLOCK || hdr + comp > len) return -1;
        p = src + hdr;
        avail = comp;
        if (type == 2) {
            long used = huf_read(z, p, avail);
            if (used < 0) return -1;
            p += used;
            avail -= (size_t)used;
        } else if (!z->have_huf) {
            return -1;
        }
        if (!four) {
            if (!huf_stream(z, p, avail, z->lit, regen)) return -1;
        } else {
            size_t s1, s2, s3, s4, seg = (regen + 3) / 4;
            if (avail < 6) return -1;
            s1 = p[0] | p[1] << 8;
            s2 = p[2] | p[3] << 8;
            s3 = p[4] | p[5] << 8;
            if (6 + s1 + s2 + s3 > avail || 3 * seg > regen) return -1;
            s4 = avail - 6 - s1 - s2 - s3;
            p += 6;
            if (!huf_stream(z, p, s1, z->lit, seg) || !huf_stream(z, p + s1, s2, z->lit + seg, seg) ||
                !huf_stream(z, p + s1 + s2, s3, z->lit + 2 * seg, seg) ||
                !huf_stream(z, p + s1 + s2 + s3, s4, z->lit + 3 * seg, regen - 3 * seg))
                return -1;
        }
        *nlit = regen;
        return (long)(hdr + comp);
    }
}

/* One sequence table, by its compression mode. Returns bytes used, or -1. */
static long seq_table(fse_table *t, bool *have, uint32_t mode, const uint8_t *src, size_t len, const int16_t *def,
                      int ndef, int def_al, int max_al, int max_sym)
{
    long used;
    switch (mode) {
    case 0:
        if (!fse_build(t, def, ndef, def_al)) return -1;
        *have = true;
        return 0;
    case 1:
        if (!len || src[0] > max_sym) return -1;
        fse_rle(t, src[0]);
        *have = true;
        return 1;
    case 2:
        if ((used = fse_read(t, src, len, max_al, max_sym)) < 0) return -1;
        *have = true;
        return used;
    default:
        return *have ? 0 : -1;
    }
}

static long block(zctx *z, const uint8_t *src, size_t len, uint8_t *dst, size_t pos, size_t cap)
{
    size_t nlit = 0, lp = 0;
    long used = literals(z, src, len, &nlit);
    uint32_t nseq;
    const uint8_t *p;
    size_t avail;
    if (used < 0) return -1;
    p = src + used;
    avail = len - (size_t)used;
    if (!avail) return -1;
    if (p[0] < 128) { nseq = p[0]; p += 1; avail -= 1; }
    else if (p[0] < 255) { if (avail < 2) return -1; nseq = ((uint32_t)(p[0] - 128) << 8) + p[1]; p += 2; avail -= 2; }
    else { if (avail < 3) return -1; nseq = p[1] + ((uint32_t)p[2] << 8) + 0x7F00; p += 3; avail -= 3; }
    if (nseq) {
        uint32_t modes;
        long u;
        bwd b;
        uint32_t lls, ofs, mls;
        if (!avail) return -1;
        modes = p[0];
        p++;
        avail--;
        if (modes & 3) return -1;
        if ((u = seq_table(&z->ll, &z->have_ll, modes >> 6, p, avail, ll_default, 36, 6, 9, 35)) < 0) return -1;
        p += u; avail -= (size_t)u;
        if ((u = seq_table(&z->of, &z->have_of, (modes >> 4) & 3, p, avail, of_default, 29, 5, 8, 31)) < 0) return -1;
        p += u; avail -= (size_t)u;
        if ((u = seq_table(&z->ml, &z->have_ml, (modes >> 2) & 3, p, avail, ml_default, 53, 6, 9, 52)) < 0) return -1;
        p += u; avail -= (size_t)u;
        if (!bwd_init(&b, p, avail)) return -1;
        lls = bwd_read(&b, z->ll.al);
        ofs = bwd_read(&b, z->of.al);
        mls = bwd_read(&b, z->ml.al);
        for (uint32_t i = 0; i < nseq; i++) {
            uint32_t ofc = z->of.t[ofs].sym, mlc = z->ml.t[mls].sym, llc = z->ll.t[lls].sym, ofv, ml, ll, off;
            if (ofc > 31 || mlc > 52 || llc > 35) return -1;
            ofv = (uint32_t)((1ull << ofc) + bwd_read(&b, (int)ofc));
            ml = ml_base[mlc] + bwd_read(&b, ml_bits[mlc]);
            ll = ll_base[llc] + bwd_read(&b, ll_bits[llc]);
            if (i + 1 < nseq) {
                lls = z->ll.t[lls].base + bwd_read(&b, z->ll.t[lls].nb);
                mls = z->ml.t[mls].base + bwd_read(&b, z->ml.t[mls].nb);
                ofs = z->of.t[ofs].base + bwd_read(&b, z->of.t[ofs].nb);
            }
            if (ofv > 3) {
                off = ofv - 3;
                z->rep[2] = z->rep[1];
                z->rep[1] = z->rep[0];
                z->rep[0] = off;
            } else {
                uint32_t idx = ofv + (ll == 0 ? 1 : 0);
                if (idx == 1) off = z->rep[0];
                else if (idx == 2) { off = z->rep[1]; z->rep[1] = z->rep[0]; z->rep[0] = off; }
                else if (idx == 3) { off = z->rep[2]; z->rep[2] = z->rep[1]; z->rep[1] = z->rep[0]; z->rep[0] = off; }
                else { off = z->rep[0] - 1; z->rep[2] = z->rep[1]; z->rep[1] = z->rep[0]; z->rep[0] = off; }
            }
            if (ll > nlit - lp || pos + ll + ml > cap || off == 0 || off > pos + ll) return -1;
            memcpy(dst + pos, z->lit + lp, ll);
            pos += ll;
            lp += ll;
            for (uint32_t k = 0; k < ml; k++, pos++) dst[pos] = dst[pos - off];
        }
        if (b.pos != 0) return -1;
    } else if (avail) {
        return -1;
    }
    if (nlit - lp > cap - pos) return -1;
    memcpy(dst + pos, z->lit + lp, nlit - lp);
    return (long)(pos + nlit - lp);
}

long zstd_decompress(const uint8_t *src, size_t src_len, uint8_t *dst, size_t cap)
{
    zctx *z = malloc(sizeof *z);
    size_t in = 0, out = 0;
    if (!z) return -1;
    while (in + 4 <= src_len) {
        uint32_t magic = le32(src + in);
        size_t frame_start;
        uint8_t fhd;
        bool single, checksum;
        int fcs_size, did_size;
        if ((magic & 0xFFFFFFF0u) == 0x184D2A50u) {   /* skippable frame */
            if (in + 8 > src_len) goto fail;
            in += 8 + le32(src + in + 4);
            continue;
        }
        if (magic != 0xFD2FB528u || in + 5 > src_len) goto fail;
        in += 4;
        fhd = src[in++];
        single = (fhd >> 5) & 1;
        checksum = (fhd >> 2) & 1;
        if (fhd & 8) goto fail;   /* reserved bit */
        did_size = (fhd & 3) == 0 ? 0 : (fhd & 3) == 1 ? 1 : (fhd & 3) == 2 ? 2 : 4;
        fcs_size = (fhd >> 6) == 0 ? (single ? 1 : 0) : (fhd >> 6) == 1 ? 2 : (fhd >> 6) == 2 ? 4 : 8;
        if (did_size) goto fail;   /* dictionaries aren't supported */
        in += (single ? 0 : 1) + (size_t)did_size + (size_t)fcs_size;
        if (in > src_len) goto fail;
        memset(z, 0, sizeof *z - sizeof z->lit);
        z->rep[0] = 1;
        z->rep[1] = 4;
        z->rep[2] = 8;
        frame_start = out;
        for (;;) {
            uint32_t bh, bsize, btype;
            bool last;
            if (in + 3 > src_len) goto fail;
            bh = src[in] | (uint32_t)src[in + 1] << 8 | (uint32_t)src[in + 2] << 16;
            in += 3;
            last = bh & 1;
            btype = (bh >> 1) & 3;
            bsize = bh >> 3;
            if (btype == 0) {
                if (in + bsize > src_len || out + bsize > cap) goto fail;
                memcpy(dst + out, src + in, bsize);
                in += bsize;
                out += bsize;
            } else if (btype == 1) {
                if (in + 1 > src_len || out + bsize > cap) goto fail;
                memset(dst + out, src[in], bsize);
                in += 1;
                out += bsize;
            } else if (btype == 2) {
                long r;
                if (in + bsize > src_len || bsize > MAX_BLOCK) goto fail;
                if ((r = block(z, src + in, bsize, dst, out, cap)) < 0) goto fail;
                in += bsize;
                out = (size_t)r;
            } else {
                goto fail;
            }
            if (last) break;
        }
        if (checksum) {
            if (in + 4 > src_len) goto fail;
            if ((uint32_t)xxh64(dst + frame_start, out - frame_start, 0) != le32(src + in)) goto fail;
            in += 4;
        }
    }
    free(z);
    return in == src_len ? (long)out : -1;
fail:
    free(z);
    return -1;
}
