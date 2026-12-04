/* zstd decoder and XXH64: published XXH64 values and hand-built frames (no game data). */
#include "test.h"

#include "formats/zstd.h"

#include <stdint.h>

static long run(const uint8_t *frame, size_t n, uint8_t *out, size_t cap) { return zstd_decompress(frame, n, out, cap); }

int main(void)
{
    uint8_t out[64];

    /* XXH64, seed 0 */
    CHECK(xxh64("", 0, 0) == 0xEF46DB3751D8E999ull);
    CHECK(xxh64("a", 1, 0) == 0xD24EC4F1A98C6E5Bull);
    CHECK(xxh64("abc", 3, 0) == 0x44BC2CF5AD770999ull);
    CHECK(xxh64("Nobody inspects the spammish repetition", 39, 0) == 0xFBCEA83C8A378BF1ull);

    {   /* single segment, content size 5, one raw block */
        static const uint8_t f[] = {0x28, 0xB5, 0x2F, 0xFD, 0x20, 5, 0x29, 0, 0, 'h', 'e', 'l', 'l', 'o'};
        CHECK(run(f, sizeof f, out, sizeof out) == 5 && memcmp(out, "hello", 5) == 0);
        CHECK(run(f, sizeof f, out, 4) == -1);   /* doesn't fit */
    }
    {   /* an RLE block: ten 'x' */
        static const uint8_t f[] = {0x28, 0xB5, 0x2F, 0xFD, 0x20, 10, 0x53, 0, 0, 'x'};
        CHECK(run(f, sizeof f, out, sizeof out) == 10 && memcmp(out, "xxxxxxxxxx", 10) == 0);
    }
    {   /* a compressed block with raw literals and no sequences */
        static const uint8_t f[] = {0x28, 0xB5, 0x2F, 0xFD, 0x20, 3, 0x2D, 0, 0, 0x18, 'h', 'e', 'y', 0};
        CHECK(run(f, sizeof f, out, sizeof out) == 3 && memcmp(out, "hey", 3) == 0);
    }
    {   /* a content checksum: right, then wrong */
        uint8_t f[] = {0x28, 0xB5, 0x2F, 0xFD, 0x24, 5, 0x29, 0, 0, 'h', 'e', 'l', 'l', 'o', 0, 0, 0, 0};
        uint32_t sum = (uint32_t)xxh64("hello", 5, 0);
        f[14] = (uint8_t)sum;
        f[15] = (uint8_t)(sum >> 8);
        f[16] = (uint8_t)(sum >> 16);
        f[17] = (uint8_t)(sum >> 24);
        CHECK(run(f, sizeof f, out, sizeof out) == 5);
        f[17] ^= 1;
        CHECK(run(f, sizeof f, out, sizeof out) == -1);
    }
    {   /* not zstd */
        static const uint8_t f[] = {1, 2, 3, 4, 5, 6, 7, 8};
        CHECK(run(f, sizeof f, out, sizeof out) == -1);
    }
    TEST_DONE();
}
