#include "launcher/lcanvas.h"

#include "lato/lato_bold.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool lcanvas_init(lcanvas *c, int w, int h)
{
    c->w = w;
    c->h = h;
    c->clip_y0 = 0;
    c->clip_y1 = h;
    c->px = calloc((size_t)w * h, 4);
    return c->px != NULL;
}

void lcanvas_free(lcanvas *c)
{
    free(c->px);
    c->px = NULL;
}

void lcanvas_clear(lcanvas *c, ui_color col)
{
    for (int i = 0; i < c->w * c->h; i++) {
        uint8_t *p = c->px + i * 4;
        p[0] = col.r; p[1] = col.g; p[2] = col.b; p[3] = 255;
    }
}

void lcanvas_clip(lcanvas *c, int y0, int y1)
{
    c->clip_y0 = y0 < 0 ? 0 : y0;
    c->clip_y1 = y1 > c->h ? c->h : y1;
}

/* Blends col over the pixel with coverage cov (0..1). */
static void blend(lcanvas *c, int x, int y, ui_color col, float cov)
{
    uint8_t *p;
    float a;
    if (x < 0 || y < c->clip_y0 || x >= c->w || y >= c->clip_y1 || cov <= 0.0f) return;
    p = c->px + ((size_t)y * c->w + x) * 4;
    if (cov >= 1.0f && col.a == 255) {   /* opaque: most of a filled shape */
        p[0] = col.r; p[1] = col.g; p[2] = col.b;
        return;
    }
    a = cov * col.a / 255.0f;
    if (a > 1.0f) a = 1.0f;
    p[0] = (uint8_t)(p[0] + (col.r - p[0]) * a + 0.5f);
    p[1] = (uint8_t)(p[1] + (col.g - p[1]) * a + 0.5f);
    p[2] = (uint8_t)(p[2] + (col.b - p[2]) * a + 0.5f);
}

bool lcanvas_save_bmp(const lcanvas *c, const char *path)
{
    FILE *f = fopen(path, "wb");
    uint8_t hdr[54] = {'B', 'M'};
    int pad = (4 - c->w * 3 % 4) % 4;
    uint32_t size = (uint32_t)((c->w * 3 + pad) * c->h), v;
    if (!f) return false;
    v = 54 + size; memcpy(hdr + 2, &v, 4);
    hdr[10] = 54; hdr[14] = 40;
    memcpy(hdr + 18, &c->w, 4);
    memcpy(hdr + 22, &c->h, 4);
    hdr[26] = 1; hdr[28] = 24;
    memcpy(hdr + 34, &size, 4);
    fwrite(hdr, 1, sizeof hdr, f);
    for (int y = c->h - 1; y >= 0; y--) {   /* BMP rows go bottom-up */
        for (int x = 0; x < c->w; x++) {
            const uint8_t *p = c->px + ((size_t)y * c->w + x) * 4;
            uint8_t bgr[3] = {p[2], p[1], p[0]};
            fwrite(bgr, 1, 3, f);
        }
        fwrite("\0\0\0", 1, (size_t)pad, f);
    }
    return fclose(f) == 0;
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Signed distance from (px, py) to a rounded rectangle (negative inside). */
static float round_rect_sdf(float px, float py, float x, float y, float w, float h, float r)
{
    float cx = x + w * 0.5f, cy = y + h * 0.5f;
    float qx = fabsf(px - cx) - (w * 0.5f - r), qy = fabsf(py - cy) - (h * 0.5f - r);
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    float in = qx > qy ? qx : qy;
    return sqrtf(ox * ox + oy * oy) + (in < 0 ? in : 0) - r;
}

static ui_color lerp_color(ui_color a, ui_color b, float t)
{
    return (ui_color){(uint8_t)(a.r + (b.r - a.r) * t), (uint8_t)(a.g + (b.g - a.g) * t),
                      (uint8_t)(a.b + (b.b - a.b) * t), (uint8_t)(a.a + (b.a - a.a) * t)};
}

/* The pixel box a shape from (x0, y0) to (x1, y1) can touch: inside the canvas and its clip rows. */
static void bound(const lcanvas *c, int *x0, int *y0, int *x1, int *y1)
{
    if (*x0 < 0) *x0 = 0;
    if (*x1 > c->w) *x1 = c->w;
    if (*y0 < c->clip_y0) *y0 = c->clip_y0;
    if (*y1 > c->clip_y1) *y1 = c->clip_y1;
}

void lcanvas_round_rect(lcanvas *c, float x, float y, float w, float h, float radius, ui_color top, ui_color bottom)
{
    int x0 = (int)floorf(x), y0 = (int)floorf(y), x1 = (int)ceilf(x + w), y1 = (int)ceilf(y + h);
    int ix0, ix1;   /* columns fully inside, away from the corners: no distance to work out */
    radius = clampf(radius, 0, (w < h ? w : h) * 0.5f);
    ix0 = (int)ceilf(x + radius + 1), ix1 = (int)floorf(x + w - radius - 1);
    bound(c, &x0, &y0, &x1, &y1);
    for (int py = y0; py < y1; py++) {
        ui_color col = lerp_color(top, bottom, h > 1 ? clampf((py + 0.5f - y) / h, 0, 1) : 0);
        bool mid = py + 0.5f >= y + 1 && py + 0.5f <= y + h - 1;   /* the row is clear of the top and bottom edges */
        for (int px = x0; px < x1; px++) {
            if (mid && px >= ix0 && px < ix1) {
                blend(c, px, py, col, 1.0f);
                continue;
            }
            blend(c, px, py, col, clampf(0.5f - round_rect_sdf(px + 0.5f, py + 0.5f, x, y, w, h, radius), 0, 1));
        }
    }
}

void lcanvas_round_rect_outline(lcanvas *c, float x, float y, float w, float h, float radius, float thickness, ui_color col)
{
    int x0 = (int)floorf(x), y0 = (int)floorf(y), x1 = (int)ceilf(x + w), y1 = (int)ceilf(y + h);
    int ix0, ix1;   /* columns of the hollow middle, which the outline never touches */
    radius = clampf(radius, 0, (w < h ? w : h) * 0.5f);
    ix0 = (int)ceilf(x + radius + thickness + 1), ix1 = (int)floorf(x + w - radius - thickness - 1);
    bound(c, &x0, &y0, &x1, &y1);
    for (int py = y0; py < y1; py++)
        for (int px = x0; px < x1; px++) {
            float d;
            if (px >= ix0 && px < ix1 && py + 0.5f >= y + radius + thickness + 1 && py + 0.5f <= y + h - radius - thickness - 1) {
                px = ix1 - 1;   /* jump the middle */
                continue;
            }
            d = round_rect_sdf(px + 0.5f, py + 0.5f, x, y, w, h, radius);
            float outer = clampf(0.5f - d, 0, 1), inner = clampf(0.5f - (d + thickness), 0, 1);
            blend(c, px, py, col, outer - inner);
        }
}

static float edge(float ax, float ay, float bx, float by, float px, float py)
{
    float dx = bx - ax, dy = by - ay, len = sqrtf(dx * dx + dy * dy);
    return len > 0 ? ((px - ax) * dy - (py - ay) * dx) / len : 0;
}

void lcanvas_triangle(lcanvas *c, float x0, float y0, float x1, float y1, float x2, float y2, ui_color col)
{
    int bx0 = (int)floorf(fminf(x0, fminf(x1, x2))), bx1 = (int)ceilf(fmaxf(x0, fmaxf(x1, x2)));
    int by0 = (int)floorf(fminf(y0, fminf(y1, y2))), by1 = (int)ceilf(fmaxf(y0, fmaxf(y1, y2)));
    float s = edge(x0, y0, x1, y1, x2, y2) > 0 ? 1.0f : -1.0f;   /* winding */
    for (int py = by0; py < by1; py++)
        for (int px = bx0; px < bx1; px++) {
            float fx = px + 0.5f, fy = py + 0.5f;
            float d = fminf(s * edge(x0, y0, x1, y1, fx, fy), fminf(s * edge(x1, y1, x2, y2, fx, fy), s * edge(x2, y2, x0, y0, fx, fy)));
            blend(c, px, py, col, clampf(d + 0.5f, 0, 1));
        }
}

void lcanvas_image(lcanvas *c, const uint8_t *img, int iw, int ih, float x, float y, float w, float h, float radius, float alpha)
{
    int x0 = (int)floorf(x), y0 = (int)floorf(y), x1 = (int)ceilf(x + w), y1 = (int)ceilf(y + h);
    if (!img || iw <= 0 || ih <= 0 || w <= 0 || h <= 0) return;
    for (int py = y0; py < y1; py++)
        for (int px = x0; px < x1; px++) {
            float cov = clampf(0.5f - round_rect_sdf(px + 0.5f, py + 0.5f, x, y, w, h, radius), 0, 1);
            float u = (px + 0.5f - x) / w * iw - 0.5f, v = (py + 0.5f - y) / h * ih - 0.5f;
            int ix = (int)floorf(u), iy = (int)floorf(v);
            float fx = u - ix, fy = v - iy, rgb[4] = {0};
            if (cov <= 0) continue;
            for (int k = 0; k < 4; k++) {
                int sx = ix + (k & 1), sy = iy + (k >> 1);
                float wgt = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
                const uint8_t *s;
                sx = sx < 0 ? 0 : sx >= iw ? iw - 1 : sx;
                sy = sy < 0 ? 0 : sy >= ih ? ih - 1 : sy;
                s = img + ((size_t)sy * iw + sx) * 4;
                for (int ch = 0; ch < 4; ch++) rgb[ch] += s[ch] * wgt;
            }
            blend(c, px, py, (ui_color){(uint8_t)rgb[0], (uint8_t)rgb[1], (uint8_t)rgb[2], (uint8_t)rgb[3]}, cov * alpha);
        }
}

void lcanvas_shade(lcanvas *c, int x, int y, int w, int h, ui_color col, float amount)
{
    for (int py = y; py < y + h; py++)
        for (int px = x; px < x + w; px++)
            blend(c, px, py, col, amount);
}

static const lato_size *font_for(int px)
{
    const lato_size *best = &lato_bold_sizes[0];
    for (int i = 0; i < LATO_BOLD_SIZES; i++)
        if (abs(lato_bold_sizes[i].px - px) < abs(best->px - px)) best = &lato_bold_sizes[i];
    return best;
}

static int kerning(const lato_size *f, char a, char b)
{
    for (int i = 0; i < f->nkern; i++)
        if (f->kern[i].left == (uint8_t)a && f->kern[i].right == (uint8_t)b) return f->kern[i].adjust;
    return 0;
}

static const lato_glyph *glyph(const lato_size *f, char ch)
{
    unsigned char u = (unsigned char)ch;
    return &f->glyphs[(u < 32 || u > 126 ? '?' : u) - 32];
}

int lcanvas_text_width(int px, const char *s)
{
    const lato_size *f = font_for(px);
    int w = 0;
    for (; *s; s++) w += glyph(f, *s)->advance + (s[1] ? kerning(f, s[0], s[1]) : 0);
    return w;
}

int lcanvas_text_ascent(int px) { return font_for(px)->ascent; }

void lcanvas_text(lcanvas *c, int px, float x, float y, const char *s, ui_color col)
{
    const lato_size *f = font_for(px);
    int pen = (int)lrintf(x), base = (int)lrintf(y);
    for (; *s; s++) {
        const lato_glyph *g = glyph(f, *s);
        const uint8_t *a = f->alpha + g->offset;
        for (int gy = 0; gy < g->h; gy++)
            for (int gx = 0; gx < g->w; gx++)
                if (a[gy * g->w + gx]) blend(c, pen + g->x0 + gx, base + g->y0 + gy, col, a[gy * g->w + gx] / 255.0f);
        pen += g->advance + (s[1] ? kerning(f, s[0], s[1]) : 0);
    }
}

void lcanvas_text_fit(lcanvas *c, int px, float x, float y, float max_w, const char *s, ui_color col)
{
    char buf[512];
    size_t n = strlen(s);
    if (lcanvas_text_width(px, s) <= max_w || n >= sizeof buf - 4) {
        lcanvas_text(c, px, x, y, s, col);
        return;
    }
    memcpy(buf, s, n + 1);
    while (n > 0) {
        memcpy(buf + n, "...", 4);
        if (lcanvas_text_width(px, buf) <= max_w) break;
        n--;
    }
    lcanvas_text(c, px, x, y, buf, col);
}
