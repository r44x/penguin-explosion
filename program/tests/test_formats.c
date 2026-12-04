/* Container and metadata parsers on hand-built images (no game data). */
#include "test.h"
#include "crypto/keys.h"
#include "nx/meta.h"
#include "nx/nso.h"
#include "nx/pfs.h"
#include "nx/romfs.h"

static void w32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void w64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }

static void test_lz4(void)
{
    /* "abcd", then a 8-byte match at distance 4, then the literal-only last sequence "x" */
    static const uint8_t src[] = {0x44, 'a', 'b', 'c', 'd', 4, 0, 0x10, 'x'};
    uint8_t out[32];
    long n = lz4_decompress(src, sizeof src, out, sizeof out);
    CHECK(n == 13);
    CHECK(n == 13 && memcmp(out, "abcdabcdabcdx", 13) == 0);
    CHECK(lz4_decompress(src, sizeof src, out, 12) == -1);          /* doesn't fit */
    {
        static const uint8_t bad[] = {0x44, 'a', 'b', 'c', 'd', 9, 0, 0x10, 'x'};  /* offset past the start */
        CHECK(lz4_decompress(bad, sizeof bad, out, sizeof out) == -1);
    }
    {
        /* long literal run (15 + 255 + 10 = 280) and a long match (19 + 255 + 4 = 278) */
        uint8_t big[600], dec[1024];
        size_t p = 0;
        big[p++] = 0xFF;
        big[p++] = 255;
        big[p++] = 10;
        for (int i = 0; i < 280; i++) big[p++] = (uint8_t)i;
        big[p++] = 1; big[p++] = 0;           /* offset 1: repeats the last byte */
        big[p++] = 255;
        big[p++] = 4;
        big[p++] = 0x00;                      /* final: no literals */
        CHECK(lz4_decompress(big, p, dec, sizeof dec) == 280 + 278);
        CHECK(dec[279] == (279 & 0xFF) && dec[280 + 277] == (279 & 0xFF));
    }
}

static void test_pfs0(void)
{
    /* two files "a" (3 bytes) and "bc" (2 bytes) */
    uint8_t img[0x80] = {0};
    pfs p;
    storage *s;
    memcpy(img, "PFS0", 4);
    w32(img + 4, 2);
    w32(img + 8, 8);              /* string table */
    w64(img + 0x10, 0); w64(img + 0x18, 3); w32(img + 0x20, 0);
    w64(img + 0x28, 3); w64(img + 0x30, 2); w32(img + 0x38, 2);
    memcpy(img + 0x40, "a\0bc\0\0\0\0", 8);
    memcpy(img + 0x48, "xyzuv", 5);
    s = storage_mem(memcpy(malloc(sizeof img), img, sizeof img), sizeof img);
    CHECK(pfs_open(&p, s, 0));
    CHECK(p.count == 2);
    if (p.count == 2) {
        char buf[4] = {0};
        CHECK_STR(p.entries[0].name, "a");
        CHECK_STR(p.entries[1].name, "bc");
        CHECK(p.entries[1].offset == 0x4B && p.entries[1].size == 2);
        CHECK(storage_read(s, p.entries[1].offset, buf, 2) && memcmp(buf, "uv", 2) == 0);
        CHECK(pfs_find(&p, "bc") == &p.entries[1]);
    }
    pfs_free(&p);
    storage_close(s);
}

typedef struct { int n; char paths[4][64]; uint64_t sizes[4]; } seen;
static bool collect(const char *path, uint64_t off, uint64_t size, void *u)
{
    seen *s = u;
    (void)off;
    if (s->n < 4) {
        snprintf(s->paths[s->n], 64, "%s", path);
        s->sizes[s->n] = size;
        s->n++;
    }
    return true;
}

static void test_romfs(void)
{
    /* root { file "f.txt", dir "d" { file "g" } } */
    uint8_t img[0x200] = {0};
    const uint32_t N = 0xFFFFFFFFu;
    uint8_t *dirs = img + 0x50, *files = img + 0x100;
    romfs r;
    seen s = {0};
    uint64_t off, size;
    storage *st;

    w64(img, 0x50);
    w64(img + 0x18, 0x50); w64(img + 0x20, 0x30);   /* dir meta */
    w64(img + 0x38, 0x100); w64(img + 0x40, 0x4C);  /* file meta */
    w64(img + 0x48, 0x180);                         /* file data */
    /* root dir @0: parent 0, sibling N, child dir 0x18, child file 0 */
    w32(dirs + 0, 0); w32(dirs + 4, N); w32(dirs + 8, 0x18); w32(dirs + 0xC, 0); w32(dirs + 0x10, N); w32(dirs + 0x14, 0);
    /* dir "d" @0x18: child file 0x28 */
    w32(dirs + 0x18, 0); w32(dirs + 0x1C, N); w32(dirs + 0x20, N); w32(dirs + 0x24, 0x28); w32(dirs + 0x28, N);
    w32(dirs + 0x2C, 1); dirs[0x30] = 'd';
    /* file "f.txt" @0: data 0, size 5 */
    w32(files + 0, 0); w32(files + 4, N); w64(files + 8, 0); w64(files + 0x10, 5); w32(files + 0x18, N);
    w32(files + 0x1C, 5); memcpy(files + 0x20, "f.txt", 5);
    /* file "g" @0x28: data 8, size 2 */
    w32(files + 0x28, 0x18); w32(files + 0x2C, N); w64(files + 0x30, 8); w64(files + 0x38, 2); w32(files + 0x40, N);
    w32(files + 0x44, 1); files[0x48] = 'g';
    memcpy(img + 0x180, "hello\0\0\0hi", 10);

    /* the dir table is 0x30 bytes but "d"'s entry + name runs to 0x31: grow it */
    w64(img + 0x20, 0x34);
    st = storage_mem(memcpy(malloc(sizeof img), img, sizeof img), sizeof img);
    CHECK(romfs_open(&r, st));
    CHECK(romfs_walk(&r, collect, &s));
    CHECK(s.n == 2);
    CHECK_STR(s.paths[0], "/f.txt");
    CHECK_STR(s.paths[1], "/d/g");
    CHECK(romfs_find(&r, "/d/g", &off, &size) && off == 0x188 && size == 2);
    romfs_close(&r);
    storage_close(st);
}

static void test_cnmt_ticket(void)
{
    uint8_t m[0x20 + 0x10 + 0x38 * 2] = {0}, t[0x2C0] = {0};
    cnmt c;
    ticket tk;
    w64(m, 0x0100000000001800ull);
    w32(m + 8, 196608);
    m[0xC] = CNMT_PATCH;
    m[0xE] = 0x10;
    m[0x10] = 2;
    w64(m + 0x20, 0x0100000000001000ull);
    m[0x30 + 0x20] = 0xAB;
    w32(m + 0x30 + 0x30, 1234);
    m[0x30 + 0x36] = CONTENT_PROGRAM;
    m[0x68 + 0x36] = CONTENT_CONTROL;
    CHECK(cnmt_parse(&c, m, sizeof m));
    CHECK(c.type == CNMT_PATCH && c.version == 196608 && c.application_id == 0x0100000000001000ull);
    CHECK(c.content_count == 2 && c.contents[0].type == CONTENT_PROGRAM && c.contents[0].id[0] == 0xAB);
    CHECK(c.contents[0].size == 1234 && c.contents[1].type == CONTENT_CONTROL);

    w32(t, 0x10004);
    t[0x180] = 0x11;            /* titlekey */
    t[0x2A0] = 0x22;            /* rights id */
    CHECK(ticket_parse(&tk, t, sizeof t));
    CHECK(tk.titlekey[0] == 0x11 && tk.rights_id[0] == 0x22 && !tk.personalized);
    t[0x281] = 1;
    CHECK(ticket_parse(&tk, t, sizeof t) && tk.personalized);
}

static void test_keys(void)
{
    const char *path = "test_keys_tmp.keys";
    keys_set *k = malloc(sizeof *k);
    char msg[256];
    uint8_t b[2];
    static const char text[] =
        "; a comment\n"
        "header_key = 000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f\n"
        "KEY_AREA_KEY_APPLICATION_0a = ffeeddccbbaa99887766554433221100\n"
        "titlekek_00 = 0x\n";
    CHECK(write_file(path, text, sizeof text - 1));
    keys_init(k);
    CHECK(keys_load(k, path, msg, sizeof msg));
    CHECK(k->have_header_key && k->header_key[31] == 0x1f);
    CHECK(k->have_kaek[10] && k->kaek[10][0] == 0xff);
    CHECK(!k->have_titlekek[0]);
    CHECK(keys_parse_hex("0aB1", b, 2) && b[0] == 0x0a && b[1] == 0xb1);
    CHECK(!keys_parse_hex("0aB1c", b, 2));
    remove(path);
    free(k);
}

int main(void)
{
    test_lz4();
    test_pfs0();
    test_romfs();
    test_cnmt_ticket();
    test_keys();
    TEST_DONE();
}
