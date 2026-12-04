/* Deflate (RFC 1951) and zlib (RFC 1950) decompression, from the RFCs. Canonical Huffman codes are
   decoded bit by bit against per-length counts (RFC 1951 3.2.2): slow, but the inputs here are small. */
#include "formats/inflate.h"

#include <string.h>

typedef struct {
    const uint8_t *src;
    size_t len, pos;     /* byte position */
    uint32_t bits;       /* bit buffer, least significant first */
    int nbits;
    uint8_t *dst;
    size_t cap, out;
    int bad;
} inflater;

typedef struct {
    uint16_t count[16];  /* codes of each length */
    uint16_t symbol[288];/* symbols in code order */
} huffman;

static uint32_t take(inflater *s, int n)
{
    uint32_t v;
    while (s->nbits < n) {
        if (s->pos >= s->len) {
            s->bad = 1;
            return 0;
        }
        s->bits |= (uint32_t)s->src[s->pos++] << s->nbits;
        s->nbits += 8;
    }
    v = s->bits & ((1u << n) - 1);
    s->bits >>= n;
    s->nbits -= n;
    return v;
}

/* Builds the decoding table from code lengths. Returns 0, or -1 when the lengths over-subscribe. */
static int build(huffman *h, const uint8_t *lengths, int n)
{
    uint16_t offs[16];
    int left = 1;
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++) h->count[lengths[i]]++;
    h->count[0] = 0;
    for (int len = 1; len < 16; len++) {
        left = left * 2 - h->count[len];
        if (left < 0) return -1;
    }
    offs[1] = 0;
    for (int len = 1; len < 15; len++) offs[len + 1] = (uint16_t)(offs[len] + h->count[len]);
    for (int i = 0; i < n; i++)
        if (lengths[i]) h->symbol[offs[lengths[i]]++] = (uint16_t)i;
    return 0;
}

static int decode(inflater *s, const huffman *h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        code |= (int)take(s, 1);
        if (s->bad) return -1;
        if (code - first < h->count[len]) return h->symbol[index + code - first];
        index += h->count[len];
        first = (first + h->count[len]) << 1;
        code <<= 1;
    }
    s->bad = 1;   /* no such code */
    return -1;
}

static const uint16_t len_base[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                      35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t len_extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t dist_base[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
                                       257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t dist_extra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static int codes(inflater *s, const huffman *lit, const huffman *dist)
{
    for (;;) {
        int sym = decode(s, lit);
        if (sym < 0) return -1;
        if (sym < 256) {
            if (s->out >= s->cap) return -1;
            s->dst[s->out++] = (uint8_t)sym;
        } else if (sym == 256) {
            return 0;
        } else {
            size_t len, d;
            sym -= 257;
            if (sym >= 29) return -1;
            len = len_base[sym] + take(s, len_extra[sym]);
            sym = decode(s, dist);
            if (sym < 0 || sym >= 30) return -1;
            d = dist_base[sym] + take(s, dist_extra[sym]);
            if (s->bad || d > s->out || len > s->cap - s->out) return -1;
            for (size_t i = 0; i < len; i++, s->out++) s->dst[s->out] = s->dst[s->out - d];   /* may overlap */
        }
    }
}

static int stored(inflater *s)
{
    unsigned len, nlen;
    s->bits = 0;   /* to the byte boundary */
    s->nbits = 0;
    if (s->len - s->pos < 4) return -1;
    len = s->src[s->pos] | (unsigned)s->src[s->pos + 1] << 8;
    nlen = s->src[s->pos + 2] | (unsigned)s->src[s->pos + 3] << 8;
    s->pos += 4;
    if (len != (~nlen & 0xFFFF) || len > s->len - s->pos || len > s->cap - s->out) return -1;
    memcpy(s->dst + s->out, s->src + s->pos, len);
    s->pos += len;
    s->out += len;
    return 0;
}

static int fixed(inflater *s)
{
    uint8_t lengths[288 + 30];
    huffman lit, dist;
    int i = 0;
    for (; i < 144; i++) lengths[i] = 8;
    for (; i < 256; i++) lengths[i] = 9;
    for (; i < 280; i++) lengths[i] = 7;
    for (; i < 288; i++) lengths[i] = 8;
    for (; i < 288 + 30; i++) lengths[i] = 5;
    build(&lit, lengths, 288);
    build(&dist, lengths + 288, 30);
    return codes(s, &lit, &dist);
}

static int dynamic(inflater *s)
{
    static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    uint8_t lengths[320] = {0};
    huffman lencode, lit, dist;
    int nlen = (int)take(s, 5) + 257, ndist = (int)take(s, 5) + 1, ncode = (int)take(s, 4) + 4, i = 0;
    if (s->bad || nlen > 286 || ndist > 30) return -1;
    for (int k = 0; k < ncode; k++) lengths[order[k]] = (uint8_t)take(s, 3);
    if (s->bad || build(&lencode, lengths, 19) < 0) return -1;
    memset(lengths, 0, sizeof lengths);
    while (i < nlen + ndist) {
        int sym = decode(s, &lencode), rep;
        uint8_t v = 0;
        if (sym < 0) return -1;
        if (sym < 16) {
            lengths[i++] = (uint8_t)sym;
            continue;
        }
        if (sym == 16) {
            if (!i) return -1;
            v = lengths[i - 1];
            rep = 3 + (int)take(s, 2);
        } else if (sym == 17) {
            rep = 3 + (int)take(s, 3);
        } else {
            rep = 11 + (int)take(s, 7);
        }
        if (s->bad || i + rep > nlen + ndist) return -1;
        while (rep--) lengths[i++] = v;
    }
    if (!lengths[256]) return -1;   /* no end-of-block code */
    if (build(&lit, lengths, nlen) < 0 || build(&dist, lengths + nlen, ndist) < 0) return -1;
    return codes(s, &lit, &dist);
}

long inflate_raw(const uint8_t *src, size_t src_len, uint8_t *dst, size_t cap)
{
    inflater s = {.src = src, .len = src_len, .dst = dst, .cap = cap};
    int last;
    do {
        int type, r;
        last = (int)take(&s, 1);
        type = (int)take(&s, 2);
        if (s.bad) return -1;
        r = type == 0 ? stored(&s) : type == 1 ? fixed(&s) : type == 2 ? dynamic(&s) : -1;
        if (r < 0 || s.bad) return -1;
    } while (!last);
    return (long)s.out;
}

uint32_t adler32(const void *data, size_t len)
{
    const uint8_t *p = data;
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < len; i++) {
        a = (a + p[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return b << 16 | a;
}

long zlib_decompress(const uint8_t *src, size_t src_len, uint8_t *dst, size_t cap)
{
    long n;
    const uint8_t *end;
    /* CMF: method 8 (deflate), window up to 32 KiB; the header as a u16 is a multiple of 31; no preset dictionary */
    if (src_len < 6 || (src[0] & 15) != 8 || (src[0] >> 4) > 7 || ((src[0] << 8) | src[1]) % 31 || (src[1] & 0x20))
        return -1;
    n = inflate_raw(src + 2, src_len - 6, dst, cap);
    if (n < 0) return -1;
    end = src + src_len - 4;   /* the Adler-32 ends the stream, big-endian */
    if (((uint32_t)end[0] << 24 | (uint32_t)end[1] << 16 | (uint32_t)end[2] << 8 | end[3]) != adler32(dst, (size_t)n))
        return -1;
    return n;
}
