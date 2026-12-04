#include "nx/nca.h"
#include "crypto/aes.h"
#include "crypto/sha256.h"
#include "core/log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *nca_content_type_name(int type)
{
    static const char *const names[] = {"Program", "Meta", "Control", "Manual", "Data", "PublicData"};
    return type >= 0 && type < 6 ? names[type] : "?";
}

static void parse_section(nca_section *s, const uint8_t *entry, const uint8_t *fsh)
{
    s->offset = (uint64_t)rd32(entry) * 0x200;
    s->size = (uint64_t)rd32(entry + 4) * 0x200 - s->offset;
    s->fs_type = fsh[2];
    s->hash_type = fsh[3];
    s->enc_type = fsh[4];
    for (int j = 0; j < 8; j++)
        s->ctr_hi[j] = fsh[0x140 + 7 - j];
    if (s->hash_type == 2) {            /* HierarchicalSha256: the last layer is the PFS0 */
        uint32_t layers = rd32(fsh + 0x2C);
        if (layers >= 1 && layers <= 5) {
            s->data_off = rd64(fsh + 0x30 + (layers - 1) * 16);
            s->data_size = rd64(fsh + 0x38 + (layers - 1) * 16);
        }
        if (layers == 2) {
            s->hash_off = rd64(fsh + 0x30);
            s->hash_size = rd64(fsh + 0x38);
            s->block_size = rd32(fsh + 0x28);
        }
    } else if (s->hash_type == 3) {     /* HierarchicalIntegrity (IVFC): the last level is the RomFS */
        uint32_t levels = rd32(fsh + 0x14);
        if (memcmp(fsh + 8, "IVFC", 4) == 0 && levels >= 2 && levels <= 7) {
            const uint8_t *lv = fsh + 0x18 + (levels - 2) * 0x18;
            s->data_off = rd64(lv);
            s->data_size = rd64(lv + 8);
            s->hash_off = rd64(lv - 0x18);
            s->hash_size = rd64(lv - 0x18 + 8);
            if (rd32(lv + 0x10) >= 9 && rd32(lv + 0x10) <= 24)
                s->block_size = 1u << rd32(lv + 0x10);
        }
    } else {                            /* no hash layer: the whole section */
        s->data_off = 0;
        s->data_size = s->size;
    }
    s->indirect_off = rd64(fsh + 0x100);
    s->indirect_size = rd64(fsh + 0x108);
    if (memcmp(fsh + 0x110, "BKTR", 4) == 0)
        s->indirect_count = rd32(fsh + 0x118);
    s->ctrex_off = rd64(fsh + 0x120);
    s->ctrex_size = rd64(fsh + 0x128);
    if (memcmp(fsh + 0x130, "BKTR", 4) == 0)
        s->ctrex_count = rd32(fsh + 0x138);
}

static void hex16(const uint8_t *b, char *out)
{
    for (int i = 0; i < 16; i++)
        sprintf(out + 2 * i, "%02x", b[i]);
}

bool nca_open(nca *n, storage *raw, const keys_set *k, char *msg, size_t cap)
{
    uint8_t *h = n->header;
    int mk;

    memset(n, 0, sizeof *n);
    n->raw = raw;
    if (!k->have_header_key) {
        snprintf(msg, cap, "no header_key");
        return false;
    }
    if (raw->size < 0xC00 || !storage_read(raw, 0, h, 0xC00)) {
        snprintf(msg, cap, "too small to be an NCA");
        return false;
    }
    aes128_xts_decrypt(k->header_key, 0, 0x200, h, 0xC00);
    if (memcmp(h + 0x200, "NCA3", 4) != 0) {
        if (memcmp(h + 0x200, "NCA2", 4) == 0 || memcmp(h + 0x200, "NCA0", 4) == 0)
            snprintf(msg, cap, "old NCA format (%.4s) is not supported", (const char *)h + 0x200);
        else
            snprintf(msg, cap, "header doesn't decrypt: wrong header_key in prod.keys?");
        return false;
    }
    n->distribution = h[0x204];
    n->content_type = h[0x205];
    n->key_gen = h[0x206] > h[0x220] ? h[0x206] : h[0x220];
    n->program_id = rd64(h + 0x210);
    n->content_index = rd32(h + 0x218);
    n->sdk_version = rd32(h + 0x21C);
    memcpy(n->rights_id, h + 0x230, 16);
    for (int i = 0; i < 16; i++)
        n->has_rights |= n->rights_id[i] != 0;

    for (int i = 0; i < 4; i++) {
        const uint8_t *entry = h + 0x240 + i * 0x10, *fsh = h + 0x400 + i * 0x200;
        uint8_t digest[32];
        if (rd32(entry) == 0 && rd32(entry + 4) == 0)
            continue;
        sha256(fsh, 0x200, digest);
        if (memcmp(digest, h + 0x280 + i * 0x20, 32) != 0) {
            snprintf(msg, cap, "section %d header hash mismatch (damaged dump?)", i);
            return false;
        }
        n->sec[i].present = true;
        parse_section(&n->sec[i], entry, fsh);
        if (n->sec[i].offset + n->sec[i].size > raw->size) {
            snprintf(msg, cap, "section %d goes past the end of the file (truncated dump?)", i);
            return false;
        }
    }

    mk = n->key_gen ? n->key_gen - 1 : 0;
    if (n->has_rights) {
        const uint8_t *tk = keys_find_titlekey(k, n->rights_id);
        char rid[33];
        hex16(n->rights_id, rid);
        if (!tk)
            snprintf(n->key_problem, sizeof n->key_problem,
                     "The game's ticket is missing (rights ID %s). Dump the game with its ticket, or add title.keys.", rid);
        else if (mk >= KEYS_GENERATIONS || !k->have_titlekek[mk])
            snprintf(n->key_problem, sizeof n->key_problem, "Your prod.keys has no titlekek_%02x. Your keys may be too old for this dump.", mk);
        else {
            aes128_ecb_decrypt(k->titlekek[mk], tk, n->key, 16);
            n->have_key = true;
        }
    } else if (h[0x207] != 0) {
        snprintf(n->key_problem, sizeof n->key_problem, "This file isn't a game's content (key area index %d).", h[0x207]);
    } else if (mk >= KEYS_GENERATIONS || !k->have_kaek[mk]) {
        snprintf(n->key_problem, sizeof n->key_problem,
                 "Your prod.keys has no key_area_key_application_%02x. Your keys may be too old for this dump.", mk);
    } else {
        uint8_t area[16];
        aes128_ecb_decrypt(k->kaek[mk], h + 0x300 + 2 * 0x10, area, 16);
        memcpy(n->key, area, 16);
        n->have_key = true;
    }
    return true;
}

void nca_close(nca *n)
{
    for (int i = 0; i < 4; i++)
        storage_close(n->sec[i].dec);
    memset(n->sec, 0, sizeof n->sec);
}

int nca_find_fs(const nca *n, int fs_type)
{
    for (int i = 0; i < 4; i++)
        if (n->sec[i].present && n->sec[i].fs_type == fs_type)
            return i;
    return -1;
}

/* ---- AES-CTR section --------------------------------------------------------------------- */

enum { CHUNK = 1 << 20 };

typedef struct {
    storage base;
    storage *raw;
    uint64_t sec_off;          /* section start in the NCA (the counter counts from the NCA start) */
    uint8_t ctr_hi[8];
    aes128_ctx aes;
    uint8_t *buf;
} ctr_storage;

static void make_ctr(uint8_t ctr[16], const uint8_t hi[8], uint64_t abs_off)
{
    uint64_t blk = abs_off >> 4;
    memcpy(ctr, hi, 8);
    for (int j = 0; j < 8; j++)
        ctr[15 - j] = (uint8_t)(blk >> (8 * j));
}

/* Decrypts [off, off+n) of the section with the given counter upper half. */
static bool ctr_read_with(ctr_storage *c, const uint8_t hi[8], uint64_t off, uint8_t *out, size_t n)
{
    while (n) {
        uint64_t abs = c->sec_off + off, aligned = abs & ~(uint64_t)15;
        size_t head = (size_t)(abs - aligned), k = n;
        uint8_t ctr[16];
        if (k > CHUNK - head)
            k = CHUNK - head;
        if (!storage_read(c->raw, aligned, c->buf, (head + k + 15) & ~(size_t)15)) {
            /* the very end of the file may not be a whole block */
            if (!storage_read(c->raw, aligned, c->buf, head + k))
                return false;
        }
        make_ctr(ctr, hi, aligned);
        aes128_ctr_crypt(&c->aes, ctr, c->buf, head + k);
        memcpy(out, c->buf + head, k);
        out += k;
        off += k;
        n -= k;
    }
    return true;
}

static bool ctr_read(storage *s, uint64_t off, void *buf, size_t n)
{
    ctr_storage *c = (ctr_storage *)s;
    if (off > s->size || n > s->size - off)
        return false;
    return ctr_read_with(c, c->ctr_hi, off, buf, n);
}

static void ctr_close(storage *s)
{
    free(((ctr_storage *)s)->buf);
    free(s);
}

static ctr_storage *ctr_open(nca *n, const nca_section *sec)
{
    ctr_storage *c = calloc(1, sizeof *c);
    if (!c || !(c->buf = malloc(CHUNK + 16))) {
        free(c);
        return NULL;
    }
    c->base.size = sec->size;
    c->base.read = ctr_read;
    c->base.close = ctr_close;
    c->raw = n->raw;
    c->sec_off = sec->offset;
    memcpy(c->ctr_hi, sec->ctr_hi, 8);
    aes128_init(&c->aes, n->key);
    return c;
}

storage *nca_section_storage(nca *n, int idx)
{
    nca_section *s;
    if (idx < 0 || idx > 3 || !n->sec[idx].present)
        return NULL;
    s = &n->sec[idx];
    if (s->dec)
        return s->dec;
    if (s->enc_type == NCA_ENC_NONE) {
        s->dec = storage_sub(n->raw, s->offset, s->size);
    } else if (s->enc_type == NCA_ENC_CTR || s->enc_type == NCA_ENC_BKTR) {
        /* a BKTR section read as plain CTR is right for its tables, not its patch data */
        if (!n->have_key)
            return NULL;
        s->dec = (storage *)ctr_open(n, s);
    } else {
        LOGW(SUB_FILES, "section %d: encryption type %d not supported", idx, s->enc_type);
    }
    return s->dec;
}

storage *nca_fs(nca *n, int idx)
{
    storage *sec = nca_section_storage(n, idx);
    if (!sec)
        return NULL;
    return storage_sub(sec, n->sec[idx].data_off, n->sec[idx].data_size);
}

/* ---- BKTR: indirect storage over (base RomFS, patch data in AES-CTR-Ex) ------------------ */

typedef struct { uint64_t virt, phys; uint32_t from_patch; } reloc_entry;
typedef struct { uint64_t off; uint32_t gen; } subsec_entry;

typedef struct {
    storage base;
    ctr_storage *patch;        /* the update's section (CTR, with per-subsection generation) */
    storage *base_sec;         /* the base game's decrypted RomFS section */
    reloc_entry *reloc;
    size_t nreloc;
    uint64_t virt_end;
    subsec_entry *sub;
    size_t nsub;
    uint64_t sub_end;
} bktr_storage;

/* A bucket tree: a 0x4000 header node (index, bucket count, end offset, bucket start offsets) followed by
 * 0x4000 buckets (index, entry count, end offset, entries). Calls add() for each entry; returns the end offset. */
static bool read_bucket_tree(const uint8_t *t, uint64_t size, size_t esize, uint32_t expect,
                             void (*add)(void *u, const uint8_t *e), void *u, uint64_t *end)
{
    uint32_t buckets, seen = 0;
    if (size < 0x4000)
        return false;
    buckets = rd32(t + 4);
    *end = rd64(t + 8);
    if ((uint64_t)(buckets + 1) * 0x4000 > size)
        return false;
    for (uint32_t b = 0; b < buckets; b++) {
        const uint8_t *bk = t + 0x4000 * (uint64_t)(b + 1);
        uint32_t count = rd32(bk + 4);
        if (count > (0x4000 - 0x10) / esize)
            return false;
        for (uint32_t i = 0; i < count; i++)
            add(u, bk + 0x10 + i * esize);
        seen += count;
    }
    return expect == 0 || seen == expect;
}

static void add_reloc(void *u, const uint8_t *e)
{
    bktr_storage *b = u;
    b->reloc[b->nreloc].virt = rd64(e);
    b->reloc[b->nreloc].phys = rd64(e + 8);
    b->reloc[b->nreloc].from_patch = rd32(e + 16);
    b->nreloc++;
}

static void add_subsec(void *u, const uint8_t *e)
{
    bktr_storage *b = u;
    b->sub[b->nsub].off = rd64(e);
    b->sub[b->nsub].gen = rd32(e + 12);
    b->nsub++;
}

static bool patch_read(bktr_storage *b, uint64_t off, uint8_t *out, size_t n)
{
    while (n) {
        size_t lo = 0, hi = b->nsub, k = n;
        uint64_t next;
        uint8_t ctr_hi[8];
        if (!b->nsub || off < b->sub[0].off)
            return false;
        while (hi - lo > 1) {
            size_t mid = (lo + hi) / 2;
            if (b->sub[mid].off <= off) lo = mid; else hi = mid;
        }
        next = lo + 1 < b->nsub ? b->sub[lo + 1].off : b->sub_end;
        if (off >= next) {
            /* past the subsection table: the tables themselves, plain CTR */
            return ctr_read_with(b->patch, b->patch->ctr_hi, off, out, n);
        }
        if (k > next - off)
            k = (size_t)(next - off);
        memcpy(ctr_hi, b->patch->ctr_hi, 8);
        for (int j = 0; j < 4; j++)
            ctr_hi[7 - j] = (uint8_t)(b->sub[lo].gen >> (8 * j));
        if (!ctr_read_with(b->patch, ctr_hi, off, out, k))
            return false;
        off += k;
        out += k;
        n -= k;
    }
    return true;
}

static bool bktr_read(storage *s, uint64_t off, void *buf, size_t n)
{
    bktr_storage *b = (bktr_storage *)s;
    uint8_t *out = buf;
    if (off > s->size || n > s->size - off)
        return false;
    while (n) {
        size_t lo = 0, hi = b->nreloc, k = n;
        uint64_t next, delta;
        bool ok;
        while (hi - lo > 1) {
            size_t mid = (lo + hi) / 2;
            if (b->reloc[mid].virt <= off) lo = mid; else hi = mid;
        }
        if (off < b->reloc[lo].virt)
            return false;
        next = lo + 1 < b->nreloc ? b->reloc[lo + 1].virt : b->virt_end;
        if (k > next - off)
            k = (size_t)(next - off);
        delta = off - b->reloc[lo].virt;
        if (b->reloc[lo].from_patch)
            ok = patch_read(b, b->reloc[lo].phys + delta, out, k);
        else
            ok = storage_read(b->base_sec, b->reloc[lo].phys + delta, out, k);
        if (!ok)
            return false;
        off += k;
        out += k;
        n -= k;
    }
    return true;
}

static void bktr_close(storage *s)
{
    bktr_storage *b = (bktr_storage *)s;
    if (b->patch)
        ctr_close(&b->patch->base);
    free(b->reloc);
    free(b->sub);
    free(b);
}

storage *nca_patched_section(nca *update, nca *base, char *msg, size_t cap)
{
    int ui = -1, bi = nca_find_fs(base, NCA_FS_ROMFS);
    nca_section *us;
    bktr_storage *b;
    uint8_t *t;

    for (int i = 0; i < 4; i++)
        if (update->sec[i].present && update->sec[i].enc_type == NCA_ENC_BKTR)
            ui = i;
    if (ui < 0) {
        snprintf(msg, cap, "the update has no patch (BKTR) section");
        return NULL;
    }
    if (bi < 0) {
        snprintf(msg, cap, "the base game has no RomFS");
        return NULL;
    }
    if (!update->have_key || !base->have_key) {
        snprintf(msg, cap, "%s", !update->have_key ? update->key_problem : base->key_problem);
        return NULL;
    }
    us = &update->sec[ui];
    b = calloc(1, sizeof *b);
    if (!b)
        return NULL;
    b->base.read = bktr_read;
    b->base.close = bktr_close;
    b->base_sec = nca_section_storage(base, bi);
    b->patch = ctr_open(update, us);
    if (!b->base_sec || !b->patch) {
        snprintf(msg, cap, "can't open the base or update section");
        bktr_close(&b->base);
        return NULL;
    }

    /* relocation (indirect) table */
    t = malloc(us->indirect_size ? us->indirect_size : 1);
    b->reloc = calloc(us->indirect_size / 0x14 + 1, sizeof *b->reloc);
    if (!t || !b->reloc || !ctr_read_with(b->patch, us->ctr_hi, us->indirect_off, t, us->indirect_size) ||
        !read_bucket_tree(t, us->indirect_size, 0x14, us->indirect_count, add_reloc, b, &b->virt_end) || !b->nreloc) {
        snprintf(msg, cap, "bad relocation table in the update");
        free(t);
        bktr_close(&b->base);
        return NULL;
    }
    free(t);

    /* subsection (AES-CTR-Ex) table */
    t = malloc(us->ctrex_size ? us->ctrex_size : 1);
    b->sub = calloc(us->ctrex_size / 0x10 + 1, sizeof *b->sub);
    if (!t || !b->sub || !ctr_read_with(b->patch, us->ctr_hi, us->ctrex_off, t, us->ctrex_size) ||
        !read_bucket_tree(t, us->ctrex_size, 0x10, us->ctrex_count, add_subsec, b, &b->sub_end) || !b->nsub) {
        snprintf(msg, cap, "bad subsection table in the update");
        free(t);
        bktr_close(&b->base);
        return NULL;
    }
    free(t);

    b->base.size = b->virt_end;
    LOGD(SUB_FILES, "BKTR: %zu relocations, %zu subsections, %llu bytes", b->nreloc, b->nsub,
         (unsigned long long)b->virt_end);
    if (us->data_off + us->data_size > b->virt_end) {
        snprintf(msg, cap, "the update's RomFS is outside its relocation table");
        bktr_close(&b->base);
        return NULL;
    }
    return &b->base;
}

storage *nca_patched_romfs(nca *update, nca *base, char *msg, size_t cap)
{
    storage *virt = nca_patched_section(update, base, msg, cap), *rom;
    const nca_section *us = NULL;
    if (!virt)
        return NULL;
    for (int i = 0; i < 4; i++)
        if (update->sec[i].present && update->sec[i].enc_type == NCA_ENC_BKTR)
            us = &update->sec[i];
    rom = storage_sub(virt, us->data_off, us->data_size);
    if (!rom) {
        storage_close(virt);
        return NULL;
    }
    return storage_chain(rom, virt);   /* closing the RomFS closes the patched section too */
}

bool nca_verify_section(storage *section, const nca_section *s, void (*progress)(uint64_t, uint64_t, void *),
                        void *user, uint64_t *bad)
{
    uint64_t blocks, i;
    uint8_t *hashes, *buf;
    bool ok = true;
    *bad = 0;
    if (!s->block_size || !s->data_size)
        return false;
    blocks = (s->data_size + s->block_size - 1) / s->block_size;
    if (blocks * 32 > s->hash_size || blocks * 32 > (64u << 20))
        return false;
    hashes = storage_read_alloc(section, s->hash_off, (size_t)(blocks * 32));
    buf = malloc(s->block_size);
    if (!hashes || !buf) {
        free(hashes);
        free(buf);
        return false;
    }
    for (i = 0; i < blocks && ok; i++) {
        uint64_t off = i * s->block_size;
        size_t n = s->data_size - off < s->block_size ? (size_t)(s->data_size - off) : s->block_size;
        uint8_t digest[32];
        /* a short last block is hashed padded with zeros (IVFC), or as is (the PFS0 hash table) */
        memset(buf, 0, s->block_size);
        if (!storage_read(section, s->data_off + off, buf, n)) {
            ok = false;
            break;
        }
        sha256(buf, s->hash_type == 3 ? s->block_size : n, digest);
        if (memcmp(digest, hashes + i * 32, 32) != 0)
            ok = false;
        if (progress && (i % 4096 == 0 || i + 1 == blocks))
            progress(i + 1, blocks, user);
    }
    if (!ok)
        *bad = i ? i - 1 : 0;
    free(hashes);
    free(buf);
    return ok;
}
