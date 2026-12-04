#include "formats/jpeg.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_COMPONENTS 3

typedef struct {
    uint8_t lookup_len[256];   /* fast path: code length for the next 8 bits (0 = longer) */
    uint8_t lookup_val[256];
    int32_t maxcode[18];       /* largest code of each length, -1 if none */
    int32_t valptr[17];        /* index into vals of the first code of each length */
    int32_t mincode[17];
    uint8_t vals[256];
    bool defined;
} huffman;

typedef struct {
    int id, h, v, tq;          /* sampling factors, quantization table */
    int td, ta;                /* DC and AC tables, from the scan */
    int bw, bh;                /* blocks per line / column, padded to whole MCUs */
    uint8_t *plane;            /* bw*8 x bh*8 samples */
    int dc;
} component;

typedef struct {
    const uint8_t *p, *end;
    uint32_t bits;
    int nbits;
    bool marker;               /* hit a marker: feed zeros */
} bitreader;

typedef struct {
    uint16_t qt[4][64];
    huffman hdc[4], hac[4];
    component c[MAX_COMPONENTS];
    int nc, w, h, hmax, vmax, restart;
    bool have_frame;
} decoder;

static const uint8_t zigzag[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

static bool build_huffman(huffman *t, const uint8_t counts[16], const uint8_t *vals, int nvals)
{
    int code = 0, k = 0;
    memset(t, 0, sizeof *t);
    memcpy(t->vals, vals, (size_t)nvals);
    for (int len = 1; len <= 16; len++) {
        t->valptr[len] = k;
        t->mincode[len] = code;
        code += counts[len - 1];
        k += counts[len - 1];
        t->maxcode[len] = counts[len - 1] ? code - 1 : -1;
        if (code > (1 << len)) return false;   /* over-subscribed */
        /* codes of up to 8 bits go into the lookup table */
        if (len <= 8)
            for (int i = 0; i < counts[len - 1]; i++) {
                int c = t->mincode[len] + i, shift = 8 - len;
                for (int j = 0; j < (1 << shift); j++) {
                    t->lookup_len[(c << shift) | j] = (uint8_t)len;
                    t->lookup_val[(c << shift) | j] = vals[t->valptr[len] + i];
                }
            }
        code <<= 1;
    }
    t->maxcode[17] = 0x7FFFFFFF;
    t->defined = true;
    return true;
}

static void fill(bitreader *b)
{
    while (b->nbits <= 24) {
        uint32_t byte = 0;
        if (!b->marker && b->p < b->end) {
            byte = *b->p;
            if (byte == 0xFF) {
                uint8_t next = b->p + 1 < b->end ? b->p[1] : 0;
                if (next == 0x00) b->p += 2;
                else { b->marker = true; byte = 0; }   /* a marker: stop here, feed zeros */
            } else {
                b->p++;
            }
        }
        b->bits |= byte << (24 - b->nbits);
        b->nbits += 8;
    }
}

static int get_bits(bitreader *b, int n)
{
    int v;
    if (!n) return 0;
    fill(b);
    v = (int)(b->bits >> (32 - n));
    b->bits <<= n;
    b->nbits -= n;
    return v;
}

static int decode_huffman(bitreader *b, const huffman *t)
{
    int code, len;
    fill(b);
    len = t->lookup_len[b->bits >> 24];
    if (len) {
        int v = t->lookup_val[b->bits >> 24];
        b->bits <<= len;
        b->nbits -= len;
        return v;
    }
    code = 0;
    for (len = 1; len <= 16; len++) {
        code = (code << 1) | (int)(b->bits >> 31);
        b->bits <<= 1;
        b->nbits--;
        if (code <= t->maxcode[len]) return t->vals[t->valptr[len] + code - t->mincode[len]];
    }
    return -1;
}

/* The value of an n-bit magnitude category (T.81 F.2.2.1, EXTEND). */
static int extend(int v, int n) { return n && v < (1 << (n - 1)) ? v - (1 << n) + 1 : v; }

static float idct_cos[8][8];   /* [x][u] = C(u)/2 * cos((2x+1)u pi/16) */

static void idct_init(void)
{
    static bool done;
    if (done) return;
    for (int x = 0; x < 8; x++)
        for (int u = 0; u < 8; u++)
            idct_cos[x][u] = (float)((u ? 1.0 : 1.0 / sqrt(2.0)) / 2.0 * cos((2 * x + 1) * u * 3.14159265358979323846 / 16.0));
    done = true;
}

/* Inverse DCT of one block (natural order coefficients) into 8x8 samples, level shifted. */
static void idct_block(const float *in, uint8_t *out, int stride)
{
    float tmp[64];
    for (int v = 0; v < 8; v++)       /* rows: over u */
        for (int x = 0; x < 8; x++) {
            float s = 0;
            for (int u = 0; u < 8; u++) s += idct_cos[x][u] * in[v * 8 + u];
            tmp[v * 8 + x] = s;
        }
    for (int x = 0; x < 8; x++)       /* columns: over v */
        for (int y = 0; y < 8; y++) {
            float s = 0;
            int r;
            for (int v = 0; v < 8; v++) s += idct_cos[y][v] * tmp[v * 8 + x];
            r = (int)lrintf(s + 128.0f);
            out[y * stride + x] = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
        }
}

static bool decode_block(decoder *d, bitreader *b, component *c, uint8_t *out, int stride)
{
    float coef[64] = {0};
    const uint16_t *q = d->qt[c->tq];
    int t = decode_huffman(b, &d->hdc[c->td]), k;
    if (t < 0 || t > 11) return false;
    c->dc += extend(get_bits(b, t), t);
    coef[0] = (float)(c->dc * q[0]);
    for (k = 1; k < 64;) {
        int rs = decode_huffman(b, &d->hac[c->ta]), r, s;
        if (rs < 0) return false;
        r = rs >> 4;
        s = rs & 15;
        if (!s) {
            if (r != 15) break;   /* end of block */
            k += 16;
            continue;
        }
        k += r;
        if (k > 63) return false;
        coef[zigzag[k]] = (float)(extend(get_bits(b, s), s) * q[k]);
        k++;
    }
    idct_block(coef, out, stride);
    return true;
}

static bool decode_scan(decoder *d, const uint8_t *p, const uint8_t *end, const uint8_t **next, char *err, size_t cap)
{
    int mcux = (d->w + 8 * d->hmax - 1) / (8 * d->hmax), mcuy = (d->h + 8 * d->vmax - 1) / (8 * d->vmax);
    int ns = p[0];
    component *sc[MAX_COMPONENTS];
    bitreader b = {0};
    if (ns < 1 || ns > d->nc) { snprintf(err, cap, "scan with %d components", ns); return false; }
    for (int i = 0; i < ns; i++) {
        int id = p[1 + i * 2], tables = p[2 + i * 2];
        sc[i] = NULL;
        for (int j = 0; j < d->nc; j++)
            if (d->c[j].id == id) sc[i] = &d->c[j];
        if (!sc[i]) { snprintf(err, cap, "scan names unknown component %d", id); return false; }
        sc[i]->td = tables >> 4;
        sc[i]->ta = tables & 15;
        if (sc[i]->td > 3 || sc[i]->ta > 3 || !d->hdc[sc[i]->td].defined || !d->hac[sc[i]->ta].defined) {
            snprintf(err, cap, "scan uses a missing Huffman table");
            return false;
        }
        sc[i]->dc = 0;
    }
    if (ns != d->nc) { snprintf(err, cap, "only interleaved sequential scans are supported"); return false; }
    b.p = p + 1 + ns * 2 + 3;
    b.end = end;
    for (int my = 0, n = 0; my < mcuy; my++)
        for (int mx = 0; mx < mcux; mx++, n++) {
            if (d->restart && n && n % d->restart == 0) {
                /* RSTn: realign to the byte, skip the marker, reset the predictions */
                b.bits = 0;
                b.nbits = 0;
                b.marker = false;
                while (b.p + 1 < end && !(b.p[0] == 0xFF && b.p[1] >= 0xD0 && b.p[1] <= 0xD7)) b.p++;
                if (b.p + 1 < end) b.p += 2;
                for (int i = 0; i < ns; i++) sc[i]->dc = 0;
            }
            for (int i = 0; i < ns; i++) {
                component *c = sc[i];
                int stride = c->bw * 8;
                for (int by = 0; by < c->v; by++)
                    for (int bx = 0; bx < c->h; bx++) {
                        int x = (mx * c->h + bx) * 8, y = (my * c->v + by) * 8;
                        if (!decode_block(d, &b, c, c->plane + (size_t)y * stride + x, stride)) {
                            snprintf(err, cap, "corrupt data at MCU %d", n);
                            return false;
                        }
                    }
            }
        }
    /* the next marker */
    while (b.p + 1 < end && !(b.p[0] == 0xFF && b.p[1] != 0 && !(b.p[1] >= 0xD0 && b.p[1] <= 0xD7))) b.p++;
    *next = b.p;
    return true;
}

static uint8_t *to_rgba(const decoder *d)
{
    uint8_t *px = malloc((size_t)d->w * d->h * 4);
    if (!px) return NULL;
    for (int y = 0; y < d->h; y++)
        for (int x = 0; x < d->w; x++) {
            float s[MAX_COMPONENTS] = {0};   /* a two-component image reads s[2] as 0, not garbage */
            uint8_t *o = px + ((size_t)y * d->w + x) * 4;
            for (int i = 0; i < d->nc; i++) {
                const component *c = &d->c[i];
                int cx = x * c->h / d->hmax, cy = y * c->v / d->vmax;
                s[i] = c->plane[(size_t)cy * c->bw * 8 + cx];
            }
            if (d->nc == 1) {
                o[0] = o[1] = o[2] = (uint8_t)s[0];
            } else {   /* JFIF YCbCr */
                float yy = s[0], cb = s[1] - 128.0f, cr = s[2] - 128.0f;
                float rgb[3] = {yy + 1.402f * cr, yy - 0.344136f * cb - 0.714136f * cr, yy + 1.772f * cb};
                for (int k = 0; k < 3; k++) {
                    int v = (int)lrintf(rgb[k]);
                    o[k] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
                }
            }
            o[3] = 255;
        }
    return px;
}

uint8_t *jpeg_decode(const uint8_t *data, size_t size, int *w, int *h, char *err, size_t cap)
{
    decoder *d = calloc(1, sizeof *d);
    const uint8_t *p = data, *end = data + size;
    uint8_t *out = NULL;
    bool done = false;
    idct_init();
    if (!d) { snprintf(err, cap, "out of memory"); return NULL; }
    if (size < 4 || p[0] != 0xFF || p[1] != 0xD8) { snprintf(err, cap, "not a JPEG"); goto out; }
    p += 2;
    while (!done && p + 4 <= end) {
        int marker, len;
        const uint8_t *seg;
        if (p[0] != 0xFF) { p++; continue; }
        marker = p[1];
        if (marker == 0xFF) { p++; continue; }
        if (marker == 0xD9) break;
        len = p[2] << 8 | p[3];
        seg = p + 4;
        if (len < 2 || seg + len - 2 > end) { snprintf(err, cap, "truncated segment 0x%02X", marker); goto out; }
        switch (marker) {
        case 0xDB:   /* quantization tables */
            for (const uint8_t *s = seg; s < seg + len - 2;) {
                int pq = s[0] >> 4, tq = s[0] & 3;
                s++;
                for (int i = 0; i < 64; i++, s += pq ? 2 : 1)
                    d->qt[tq][i] = pq ? (uint16_t)(s[0] << 8 | s[1]) : s[0];
            }
            break;
        case 0xC4:   /* Huffman tables */
            for (const uint8_t *s = seg; s + 17 <= seg + len - 2;) {
                int tc = s[0] >> 4, th = s[0] & 3, n = 0;
                for (int i = 0; i < 16; i++) n += s[1 + i];
                if (n > 256 || s + 17 + n > seg + len - 2 ||
                    !build_huffman(tc ? &d->hac[th] : &d->hdc[th], s + 1, s + 17, n)) {
                    snprintf(err, cap, "bad Huffman table");
                    goto out;
                }
                s += 17 + n;
            }
            break;
        case 0xDD: d->restart = seg[0] << 8 | seg[1]; break;
        case 0xC0: case 0xC1: {   /* baseline / extended sequential, Huffman */
            if (seg[0] != 8) { snprintf(err, cap, "%d-bit samples aren't supported", seg[0]); goto out; }
            d->h = seg[1] << 8 | seg[2];
            d->w = seg[3] << 8 | seg[4];
            d->nc = seg[5];
            if (!d->w || !d->h || d->w > 8192 || d->h > 8192 || (d->nc != 1 && d->nc != 3)) {
                snprintf(err, cap, "unsupported frame (%dx%d, %d components)", d->w, d->h, d->nc);
                goto out;
            }
            for (int i = 0; i < d->nc; i++) {
                component *c = &d->c[i];
                c->id = seg[6 + i * 3];
                c->h = seg[7 + i * 3] >> 4;
                c->v = seg[7 + i * 3] & 15;
                c->tq = seg[8 + i * 3] & 3;
                if (c->h < 1 || c->h > 2 || c->v < 1 || c->v > 2) { snprintf(err, cap, "unsupported sampling"); goto out; }
                if (c->h > d->hmax) d->hmax = c->h;
                if (c->v > d->vmax) d->vmax = c->v;
            }
            for (int i = 0; i < d->nc; i++) {
                component *c = &d->c[i];
                c->bw = (d->w + 8 * d->hmax - 1) / (8 * d->hmax) * c->h;
                c->bh = (d->h + 8 * d->vmax - 1) / (8 * d->vmax) * c->v;
                if (!(c->plane = calloc((size_t)c->bw * c->bh, 64))) { snprintf(err, cap, "out of memory"); goto out; }
            }
            d->have_frame = true;
            break;
        }
        case 0xC2: case 0xC3: case 0xC5: case 0xC6: case 0xC7: case 0xC9: case 0xCA: case 0xCB: case 0xCD: case 0xCE: case 0xCF:
            snprintf(err, cap, "progressive, lossless and arithmetic JPEGs aren't supported");
            goto out;
        case 0xDA: {
            const uint8_t *next;
            if (!d->have_frame) { snprintf(err, cap, "scan before the frame header"); goto out; }
            if (!decode_scan(d, seg, end, &next, err, cap)) goto out;
            p = next;
            done = true;   /* sequential, all components interleaved: one scan holds the image */
            continue;
        }
        default: break;   /* APPn, COM, ... */
        }
        p = seg + len - 2;
    }
    if (!done) { snprintf(err, cap, "no image data"); goto out; }
    if ((out = to_rgba(d)) != NULL) {
        *w = d->w;
        *h = d->h;
    } else {
        snprintf(err, cap, "out of memory");
    }
out:
    for (int i = 0; i < MAX_COMPONENTS; i++) free(d->c[i].plane);
    free(d);
    return out;
}
