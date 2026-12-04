#include "nx/nso.h"
#include "crypto/sha256.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

long lz4_decompress(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap)
{
    const uint8_t *ip = src, *iend = src + src_len;
    uint8_t *op = dst, *oend = dst + dst_cap;
    while (ip < iend) {
        unsigned token = *ip++;
        size_t lit = token >> 4, mlen;
        size_t off;
        if (lit == 15) {
            unsigned b;
            do {
                if (ip >= iend) return -1;
                b = *ip++;
                lit += b;
            } while (b == 255);
        }
        if (lit > (size_t)(iend - ip) || lit > (size_t)(oend - op))
            return -1;
        memcpy(op, ip, lit);
        ip += lit;
        op += lit;
        if (ip >= iend)
            break;                     /* the last sequence has literals only */
        if (iend - ip < 2)
            return -1;
        off = (size_t)ip[0] | (size_t)ip[1] << 8;
        ip += 2;
        if (off == 0 || off > (size_t)(op - dst))
            return -1;
        mlen = (token & 15) + 4;
        if ((token & 15) == 15) {
            unsigned b;
            do {
                if (ip >= iend) return -1;
                b = *ip++;
                mlen += b;
            } while (b == 255);
        }
        if (mlen > (size_t)(oend - op))
            return -1;
        for (size_t i = 0; i < mlen; i++)   /* byte by byte: matches may overlap */
            op[i] = op[i - off];
        op += mlen;
    }
    return (long)(op - dst);
}

static void parse_header(nso *m, const uint8_t *h)
{
    memcpy(m->build_id, h + 0x40, 32);
    m->text.mem_off = rd32(h + 0x14);
    m->text.size = rd32(h + 0x18);
    m->ro.mem_off = rd32(h + 0x24);
    m->ro.size = rd32(h + 0x28);
    m->data.mem_off = rd32(h + 0x34);
    m->data.size = rd32(h + 0x38);
    m->bss_size = rd32(h + 0x3C);
    m->image_size = (m->data.mem_off + m->data.size + m->bss_size + 0xFFF) & ~0xFFFu;
}

bool nso_read_header(nso *m, storage *s)
{
    uint8_t h[0x100];
    memset(m, 0, sizeof *m);
    if (!storage_read(s, 0, h, sizeof h) || memcmp(h, "NSO0", 4) != 0)
        return false;
    parse_header(m, h);
    return true;
}

bool nso_load(nso *m, storage *s, char *msg, size_t cap)
{
    static const char *const names[3] = {"text", "ro", "data"};
    uint8_t h[0x100];
    uint32_t flags;
    memset(m, 0, sizeof *m);
    if (!storage_read(s, 0, h, sizeof h) || memcmp(h, "NSO0", 4) != 0) {
        snprintf(msg, cap, "not an NSO");
        return false;
    }
    parse_header(m, h);
    flags = rd32(h + 0xC);
    if (m->image_size == 0 || m->image_size > (512u << 20)) {
        snprintf(msg, cap, "bad NSO size");
        return false;
    }
    m->image = calloc(1, m->image_size);
    if (!m->image) {
        snprintf(msg, cap, "out of memory");
        return false;
    }
    for (int i = 0; i < 3; i++) {
        uint32_t file_off = rd32(h + 0x10 + i * 0x10), mem_off = rd32(h + 0x14 + i * 0x10);
        uint32_t size = rd32(h + 0x18 + i * 0x10), csize = rd32(h + 0x60 + i * 4);
        bool compressed = (flags >> i) & 1, check = (flags >> (3 + i)) & 1;
        uint8_t *dst, digest[32];
        if ((uint64_t)mem_off + size > m->image_size) {
            snprintf(msg, cap, "%s segment outside the image", names[i]);
            nso_free(m);
            return false;
        }
        dst = m->image + mem_off;
        if (compressed) {
            uint8_t *src = storage_read_alloc(s, file_off, csize);
            long got = src ? lz4_decompress(src, csize, dst, size) : -1;
            free(src);
            if (got != (long)size) {
                snprintf(msg, cap, "%s segment doesn't decompress", names[i]);
                nso_free(m);
                return false;
            }
        } else if (!storage_read(s, file_off, dst, size)) {
            snprintf(msg, cap, "can't read the %s segment", names[i]);
            nso_free(m);
            return false;
        }
        if (check) {
            sha256(dst, size, digest);
            if (memcmp(digest, h + 0xA0 + i * 0x20, 32) != 0) {
                snprintf(msg, cap, "%s segment hash mismatch", names[i]);
                nso_free(m);
                return false;
            }
        }
    }
    return true;
}

void nso_free(nso *m)
{
    free(m->image);
    m->image = NULL;
}

void nso_build_id_hex(const nso *m, char out[41])
{
    for (int i = 0; i < 20; i++)
        sprintf(out + 2 * i, "%02X", m->build_id[i]);
}
