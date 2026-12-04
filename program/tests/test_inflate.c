/* Deflate / zlib decompression and the web applet's choice pages: zlib streams made with the zlib
   library (stored, fixed and dynamic Huffman blocks) and hand-written pages (no game data). */
#include "test.h"

#include "formats/inflate.h"
#include "hos/web_choices.h"

#include <stdint.h>

static const char fox[] =
    "The quick brown fox jumps over the lazy dog. The quick brown fox jumps over the lazy dog. "
    "The quick brown fox jumps over the lazy dog. Pack my box with five dozen liquor jugs! 0123456789 "
    "Pack my box with five dozen liquor jugs! 0123456789 ";

int main(void)
{
    uint8_t out[512];

    CHECK(adler32("", 0) == 1);
    CHECK(adler32("Wikipedia", 9) == 0x11E60398u);   /* the worked example of Adler-32 */

    {   /* a stored block */
        static const uint8_t z[] = {0x78, 0x01, 0x01, 0x07, 0x00, 0xF8, 0xFF, 's', 't', 'o', 'r', 'e', 'd', '!', 0x0B, 0xEF, 0x02, 0xB3};
        CHECK(zlib_decompress(z, sizeof z, out, sizeof out) == 7 && memcmp(out, "stored!", 7) == 0);
        CHECK(zlib_decompress(z, sizeof z, out, 6) == -1);   /* doesn't fit */
    }
    {   /* fixed Huffman codes with a back reference that overlaps its own output */
        uint8_t z[] = {0x78, 0xDA, 0xCB, 0x48, 0xCD, 0xC9, 0xC9, 0x57, 0xC8, 0x40, 0x27, 0x01, 0x68, 0x03, 0x08, 0xB1};
        CHECK(zlib_decompress(z, sizeof z, out, sizeof out) == 23 && memcmp(out, "hello hello hello hello", 23) == 0);
        CHECK(inflate_raw(z + 2, sizeof z - 6, out, sizeof out) == 23);
        z[sizeof z - 1] ^= 1;   /* a wrong checksum */
        CHECK(zlib_decompress(z, sizeof z, out, sizeof out) == -1);
        CHECK(zlib_decompress(z, 8, out, sizeof out) == -1);   /* cut short */
    }
    {   /* dynamic Huffman codes */
        static const uint8_t z[] = {
            0x78, 0xDA, 0xB5, 0xCB, 0xD9, 0x11, 0x40, 0x30, 0x14, 0x46, 0xE1, 0x56, 0x7E, 0x0D, 0x18, 0xFB, 0xD2, 0x85,
            0x07, 0x0D, 0x58, 0x42, 0x62, 0xBB, 0x84, 0x58, 0x52, 0xBD, 0x5B, 0x83, 0x19, 0xCF, 0xE7, 0x3B, 0xA5, 0x14,
            0xD8, 0x8C, 0x6A, 0x46, 0xD4, 0x9A, 0xAE, 0x05, 0x1D, 0xDD, 0x18, 0xCC, 0xBC, 0xEE, 0xA0, 0x53, 0x68, 0x1C,
            0x9C, 0xA7, 0xCA, 0x3E, 0x68, 0xA9, 0x77, 0x51, 0xFE, 0x86, 0x8B, 0x8A, 0xDD, 0xFC, 0xA0, 0x66, 0x74, 0xA9,
            0x43, 0xA2, 0x53, 0xA7, 0xE0, 0x64, 0xC5, 0x82, 0x49, 0x6D, 0x86, 0x34, 0xBF, 0xFD, 0xEE, 0xC0, 0xF3, 0x83,
            0x30, 0x8A, 0x93, 0x34, 0xCB, 0x3F, 0x3D, 0x2F, 0xDE, 0x17, 0x52, 0x24};
        CHECK(zlib_decompress(z, sizeof z, out, sizeof out) == (long)strlen(fox) && memcmp(out, fox, strlen(fox)) == 0);
    }
    {   /* not zlib: a bad header */
        static const uint8_t z[] = {0x78, 0x9D, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01};
        CHECK(zlib_decompress(z, sizeof z, out, sizeof out) == -1);
    }

    {   /* a choice page: [["New Save","Create a new save.\n\n"],["Slot 1 &amp; <b>Bold</b>","Café<br>Stage 2"]] */
        web_choices c;
        char url[64];
        CHECK(web_choices_parse("s.htdocs/s.htm?eNqLjlbySy1XCE4sS1XSUXIuSk0sSVVIVMgDihUDxfRi8mLylGJ1opWCc/JLFAwV1BJzC6wVbJLsnPJzUmz0k+xAuhLTYkoNDFItbZKK7IJLEtNTFYyUYmMBHqkcDQ==", &c));
        CHECK(c.count == 2);
        CHECK(strcmp(c.title[0], "New Save") == 0 && strcmp(c.text[0], "Create a new save.\n\n") == 0);
        CHECK(strcmp(c.title[1], "Slot 1 & Bold") == 0);
        CHECK(strcmp(c.text[1], "Caf\xC3\xA9\nStage 2") == 0);
        web_choices_url(1, url, sizeof url);
        CHECK(strcmp(url, "http://localhost/?id=1") == 0);
        /* the same with its padding percent-escaped, as an address may carry it */
        CHECK(web_choices_parse("s.htm?eNqLjlbySy1XCE4sS1XSUXIuSk0sSVVIVMgDihUDxfRi8mLylGJ1opWCc/JLFAwV1BJzC6wVbJLsnPJzUmz0k+xAuhLTYkoNDFItbZKK7IJLEtNTFYyUYmMBHqkcDQ=%3D", &c) && c.count == 2);
        /* pages that aren't choice lists */
        CHECK(!web_choices_parse("s.htdocs/s.htm", &c) && c.count == 0);
        CHECK(!web_choices_parse("manual/index.htm?page=2", &c));
        CHECK(!web_choices_parse("s.htm?eNqLjlbySy1XCE4sS1XSUXIuSk0s", &c));   /* cut short */
    }
    TEST_DONE();
}
