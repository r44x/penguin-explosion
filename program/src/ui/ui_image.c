#include "ui/ui_image.h"

#include "core/fs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void wr16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

bool ui_image_load_bmp(const char *path, uint8_t **rgba, int *w, int *h)
{
    uint8_t hdr[54], *row = NULL, *out = NULL;
    FILE *f = fs_open(path, "rb");
    int32_t bw = 0, bh = 0;
    unsigned bpp, comp, stride, off;
    bool top_down, ok = false;
    *rgba = NULL;
    *w = *h = 0;
    if (!f) return false;
    if (fread(hdr, 1, sizeof hdr, f) != sizeof hdr || hdr[0] != 'B' || hdr[1] != 'M') goto done;
    off = rd32(hdr + 10);
    bw = (int32_t)rd32(hdr + 18);
    bh = (int32_t)rd32(hdr + 22);
    bpp = rd16(hdr + 28);
    comp = rd32(hdr + 30);
    /* BI_RGB, or BI_BITFIELDS with the usual BGRA masks (what SDL and most tools write) */
    if ((bpp != 24 && bpp != 32) || (comp != 0 && comp != 3)) goto done;
    top_down = bh < 0;
    if (top_down) bh = -bh;
    if (bw <= 0 || bh <= 0 || bw > 4096 || bh > 4096) goto done;
    stride = ((unsigned)bw * (bpp / 8) + 3) & ~3u;
    row = malloc(stride);
    out = malloc((size_t)bw * (size_t)bh * 4);
    if (!row || !out || !fs_seek(f, off)) goto done;
    for (int32_t y = 0; y < bh; y++) {
        uint8_t *d = out + (size_t)(top_down ? y : bh - 1 - y) * (size_t)bw * 4;
        if (fread(row, 1, stride, f) != stride) goto done;
        for (int32_t x = 0; x < bw; x++) {
            const uint8_t *s = row + (size_t)x * (bpp / 8);
            d[x * 4 + 0] = s[2];
            d[x * 4 + 1] = s[1];
            d[x * 4 + 2] = s[0];
            d[x * 4 + 3] = bpp == 32 ? s[3] : 255;
        }
    }
    ok = true;
done:
    fclose(f);
    free(row);
    if (!ok) { free(out); return false; }
    *rgba = out;
    *w = bw;
    *h = bh;
    return true;
}

bool ui_image_save_bmp(const char *path, const uint8_t *rgba, int w, int h)
{
    char tmp[PEN_PATH_MAX + 8];
    uint8_t hdr[54];
    uint8_t *row;
    FILE *f;
    bool ok = true;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) return false;
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    row = malloc((size_t)w * 4);
    f = row ? fs_open(tmp, "wb") : NULL;
    if (!f) { free(row); return false; }
    memset(hdr, 0, sizeof hdr);
    hdr[0] = 'B';
    hdr[1] = 'M';
    wr32(hdr + 2, 54u + (uint32_t)w * (uint32_t)h * 4);
    wr32(hdr + 10, 54);
    wr32(hdr + 14, 40);
    wr32(hdr + 18, (uint32_t)w);
    wr32(hdr + 22, (uint32_t)h);   /* bottom-up */
    wr16(hdr + 26, 1);
    wr16(hdr + 28, 32);
    wr32(hdr + 34, (uint32_t)w * (uint32_t)h * 4);
    ok = fwrite(hdr, 1, sizeof hdr, f) == sizeof hdr;
    for (int y = h - 1; ok && y >= 0; y--) {
        const uint8_t *s = rgba + (size_t)y * (size_t)w * 4;
        for (int x = 0; x < w; x++) {
            row[x * 4 + 0] = s[x * 4 + 2];
            row[x * 4 + 1] = s[x * 4 + 1];
            row[x * 4 + 2] = s[x * 4 + 0];
            row[x * 4 + 3] = s[x * 4 + 3];
        }
        ok = fwrite(row, 1, (size_t)w * 4, f) == (size_t)w * 4;
    }
    free(row);
    if (fclose(f) != 0) ok = false;
    if (ok) ok = fs_rename(tmp, path);
    if (!ok) fs_remove(tmp);
    return ok;
}
