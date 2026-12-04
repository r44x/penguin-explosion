/* JPEG decoder: a picture made for this test (no game data) and malformed inputs. */
#include "test.h"

#include "formats/jpeg.h"
#include "jpeg_sample.h"

#include <stdint.h>

/* The picture jpeg_sample.h was encoded from: a red-to-blue gradient over the top 8 rows, then a
   flat red left half and a flat blue right half. */
static void expected(int x, int y, int rgb[3])
{
    if (y < 8) { rgb[0] = x * 8; rgb[1] = 64; rgb[2] = 255 - x * 8; }
    else if (x < 16) { rgb[0] = 200; rgb[1] = 40; rgb[2] = 40; }
    else { rgb[0] = 30; rgb[1] = 120; rgb[2] = 220; }
}

int main(void)
{
    char err[128] = "";
    int w = 0, h = 0;
    uint8_t *px = jpeg_decode(jpeg_sample, sizeof jpeg_sample, &w, &h, err, sizeof err);
    CHECK(px != NULL);
    if (!px) fprintf(stderr, "decode: %s\n", err);
    CHECK(w == 32 && h == 24);
    if (px && w == 32 && h == 24) {
        long total = 0, worst = 0;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int e[3];
                expected(x, y, e);
                for (int c = 0; c < 3; c++) {
                    long d = labs((long)px[(y * w + x) * 4 + c] - e[c]);
                    total += d;
                    /* away from the colour edges (chroma is half resolution), every sample is close */
                    if ((y < 6 || y > 9) && (x < 14 || x > 17) && d > worst) worst = d;
                }
                CHECK(px[(y * w + x) * 4 + 3] == 255);
            }
        CHECK(total / (w * h * 3) <= 4);   /* lossy, quality 95: a few levels on average */
        CHECK(worst <= 24);
        if (total / (w * h * 3) > 4 || worst > 24) fprintf(stderr, "mean error %ld, worst %ld\n", total / (w * h * 3), worst);
    }
    free(px);

    /* refusals, not crashes */
    {
        static const uint8_t not_jpeg[] = {0x89, 'P', 'N', 'G'};
        uint8_t cut[200];
        CHECK(jpeg_decode(not_jpeg, sizeof not_jpeg, &w, &h, err, sizeof err) == NULL);
        memcpy(cut, jpeg_sample, sizeof cut);
        CHECK(jpeg_decode(cut, sizeof cut, &w, &h, err, sizeof err) == NULL);
        for (size_t n = 4; n < sizeof jpeg_sample; n += 37) {   /* every truncation point fails cleanly or decodes */
            uint8_t *p = jpeg_decode(jpeg_sample, n, &w, &h, err, sizeof err);
            free(p);
        }
    }
    TEST_DONE();
}
