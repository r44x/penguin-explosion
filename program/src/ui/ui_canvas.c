#include "ui/ui_canvas.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static int mini(int a, int b) { return a < b ? a : b; }
static int maxi(int a, int b) { return a > b ? a : b; }

ui_color ui_hex(uint32_t rgb, float opacity)
{
    return (ui_color){(uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb, (uint8_t)lrintf(clampf(opacity, 0, 1) * 255)};
}

ui_color ui_fade(ui_color c, float opacity)
{
    c.a = (uint8_t)lrintf(c.a * clampf(opacity, 0, 1));
    return c;
}

bool canvas_init(canvas *c, int w, int h)
{
    c->w = w;
    c->h = h;
    c->px = calloc((size_t)(w > 0 ? w : 1) * (h > 0 ? h : 1), 4);
    c->cx0 = c->cy0 = 0;
    c->cx1 = w;
    c->cy1 = h;
    return c->px != NULL;
}

bool canvas_resize(canvas *c, int w, int h)
{
    if (c->px && c->w == w && c->h == h) {
        c->cx0 = c->cy0 = 0;
        c->cx1 = w;
        c->cy1 = h;
        return true;
    }
    canvas_free(c);
    return canvas_init(c, w, h);
}

void canvas_free(canvas *c)
{
    free(c->px);
    c->px = NULL;
    c->w = c->h = 0;
}

void canvas_clear(canvas *c, ui_color col)
{
    size_t row = (size_t)c->w * 4;
    if (!c->px || c->w <= 0 || c->h <= 0) return;
    if (col.r == col.g && col.g == col.b && col.b == col.a) {   /* transparent, black or white */
        memset(c->px, col.r, row * (size_t)c->h);
        return;
    }
    for (int x = 0; x < c->w; x++) memcpy(c->px + (size_t)x * 4, &col, 4);
    for (int y = 1; y < c->h; y++) memcpy(c->px + (size_t)y * row, c->px, row);
}

ui_clip canvas_push_clip(canvas *c, float x, float y, float w, float h)
{
    ui_clip saved = {c->cx0, c->cy0, c->cx1, c->cy1};
    c->cx0 = maxi(c->cx0, (int)floorf(x));
    c->cy0 = maxi(c->cy0, (int)floorf(y));
    c->cx1 = mini(c->cx1, (int)ceilf(x + w));
    c->cy1 = mini(c->cy1, (int)ceilf(y + h));
    if (c->cx1 < c->cx0) c->cx1 = c->cx0;
    if (c->cy1 < c->cy0) c->cy1 = c->cy0;
    return saved;
}

void canvas_pop_clip(canvas *c, ui_clip s)
{
    c->cx0 = s.x0; c->cy0 = s.y0; c->cx1 = s.x1; c->cy1 = s.y1;
}

/* "over" with straight alpha; the common case (an opaque canvas) stays a simple mix */
static inline void blend_px(uint8_t *p, ui_color col, float a)
{
    if (a <= 0.0f) return;
    if (a > 1.0f) a = 1.0f;
    if (p[3] == 0) {   /* nothing under it yet (a layer's first coat) */
        p[0] = col.r; p[1] = col.g; p[2] = col.b;
        p[3] = (uint8_t)(a * 255.0f + 0.5f);
        return;
    }
    if (p[3] == 255) {
        p[0] = (uint8_t)(p[0] + (col.r - p[0]) * a + 0.5f);
        p[1] = (uint8_t)(p[1] + (col.g - p[1]) * a + 0.5f);
        p[2] = (uint8_t)(p[2] + (col.b - p[2]) * a + 0.5f);
    } else {
        float da = p[3] / 255.0f, oa = a + da * (1.0f - a), k = da * (1.0f - a);
        if (oa <= 0.0f) return;
        p[0] = (uint8_t)((col.r * a + p[0] * k) / oa + 0.5f);
        p[1] = (uint8_t)((col.g * a + p[1] * k) / oa + 0.5f);
        p[2] = (uint8_t)((col.b * a + p[2] * k) / oa + 0.5f);
        p[3] = (uint8_t)(oa * 255.0f + 0.5f);
    }
}

void canvas_blend(canvas *c, int x, int y, ui_color col, float cov)
{
    if (x < c->cx0 || y < c->cy0 || x >= c->cx1 || y >= c->cy1 || cov <= 0.0f) return;
    blend_px(c->px + ((size_t)y * c->w + x) * 4, col, cov * col.a / 255.0f);
}

/* Signed distance from (px, py) to a rounded rectangle (negative inside). */
static float rr_sdf(float px, float py, float x, float y, float w, float h, float r)
{
    float cx = x + w * 0.5f, cy = y + h * 0.5f;
    float qx = fabsf(px - cx) - (w * 0.5f - r), qy = fabsf(py - cy) - (h * 0.5f - r);
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    float in = qx > qy ? qx : qy;
    return sqrtf(ox * ox + oy * oy) + (in < 0 ? in : 0) - r;
}

static float fix_radius(float r, float w, float h)
{
    float m = (w < h ? w : h) * 0.5f;
    return clampf(r, 0, m);
}

/* Runs fn over the pixels of a rounded rectangle: the corner zones by distance, the rest by the
   exact area of the row (the straight edges need no square roots). */
typedef void (*span_fn)(canvas *c, int px, int py, float cov, void *ctx);

/* A run of fully covered pixels in one solid colour: a panel's or a dim's inside, most of what is
   filled, done without a call or a coverage sum per pixel. */
static void solid_run(uint8_t *p, int n, ui_color col)
{
    float a = col.a / 255.0f;
    uint8_t first[4] = {col.r, col.g, col.b, col.a};
    for (int i = 0; i < n; i++, p += 4) {
        if (p[3] == 0) memcpy(p, first, 4);
        else blend_px(p, col, a);
    }
}

static void rr_cover(canvas *c, float x, float y, float w, float h, float r, span_fn fn, void *ctx, const ui_color *solid)
{
    int x0 = maxi(c->cx0, (int)floorf(x)), y0 = maxi(c->cy0, (int)floorf(y));
    int x1 = mini(c->cx1, (int)ceilf(x + w)), y1 = mini(c->cy1, (int)ceilf(y + h));
    int rz = (int)ceilf(r) + 1;
    if (w <= 0 || h <= 0) return;
    r = fix_radius(r, w, h);
    for (int py = y0; py < y1; py++) {
        float vy = clampf(fminf((float)py + 1, y + h) - fmaxf((float)py, y), 0, 1);
        bool corner_row = (float)py < y + r + 1 || (float)py + 1 > y + h - r - 1;
        int lz = corner_row ? mini(x1, (int)floorf(x) + rz) : x0;
        int rzs = corner_row ? maxi(lz, (int)ceilf(x + w) - rz) : x1;
        /* the whole pixels between the edges, when the row is whole too, inside the clip: on a corner
           row rzs comes from the shape alone, and a run past the canvas's right edge would wrap into
           the next row (a status pill cut by the window's edge left a bar at the left) */
        int fx0 = maxi(maxi(lz, x0), (int)ceilf(x)), fx1 = mini(mini(rzs, x1), (int)floorf(x + w));
        if (!solid || vy < 1 || fx1 <= fx0) fx0 = fx1 = x1;
        for (int px = x0; px < x1; px++) {
            float cov;
            if (px == fx0) {
                solid_run(c->px + ((size_t)py * c->w + px) * 4, fx1 - fx0, *solid);
                px = fx1 - 1;
                continue;
            }
            if (px >= lz && px < rzs) {
                cov = vy * clampf(fminf((float)px + 1, x + w) - fmaxf((float)px, x), 0, 1);
            } else {
                cov = clampf(0.5f - rr_sdf(px + 0.5f, py + 0.5f, x, y, w, h, r), 0, 1);
            }
            if (cov > 0) fn(c, px, py, cov, ctx);
        }
    }
}

static void fill_solid(canvas *c, int px, int py, float cov, void *ctx)
{
    const ui_color *col = ctx;
    blend_px(c->px + ((size_t)py * c->w + px) * 4, *col, cov * col->a / 255.0f);
}

void canvas_round_rect(canvas *c, float x, float y, float w, float h, float radius, ui_color col)
{
    if (col.a == 0) return;
    rr_cover(c, x, y, w, h, radius, fill_solid, &col, &col);
}

typedef struct { ui_color c0, c1; float ox, oy, dx, dy, inv; } grad_ctx;

static void fill_grad(canvas *c, int px, int py, float cov, void *ctx)
{
    const grad_ctx *g = ctx;
    float t = clampf(((px + 0.5f - g->ox) * g->dx + (py + 0.5f - g->oy) * g->dy) * g->inv, 0, 1);
    ui_color col = {(uint8_t)(g->c0.r + (g->c1.r - g->c0.r) * t), (uint8_t)(g->c0.g + (g->c1.g - g->c0.g) * t),
                    (uint8_t)(g->c0.b + (g->c1.b - g->c0.b) * t), (uint8_t)(g->c0.a + (g->c1.a - g->c0.a) * t)};
    blend_px(c->px + ((size_t)py * c->w + px) * 4, col, cov * col.a / 255.0f);
}

void canvas_round_rect_gradient(canvas *c, float x, float y, float w, float h, float radius, ui_color c0, ui_color c1,
                                float gx0, float gy0, float gx1, float gy1)
{
    grad_ctx g = {c0, c1, x + gx0 * w, y + gy0 * h, (gx1 - gx0) * w, (gy1 - gy0) * h, 0};
    float len2 = g.dx * g.dx + g.dy * g.dy;
    g.inv = len2 > 0 ? 1.0f / len2 : 0;
    rr_cover(c, x, y, w, h, radius, fill_grad, &g, NULL);
}

void canvas_gradient_rect(canvas *c, float x, float y, float w, float h, ui_color c0, ui_color c1, bool horizontal)
{
    canvas_round_rect_gradient(c, x, y, w, h, 0, c0, c1, 0, 0, horizontal ? 1.0f : 0, horizontal ? 0 : 1.0f);
}

/* The band of an outline: only rows and columns near the edge are looked at. */
static void outline_band(canvas *c, float x, float y, float w, float h, float radius, float inner_d, float outer_d,
                         float dash, ui_color col)
{
    /* covers the pixels whose distance d to the rectangle lies in [inner_d, outer_d] */
    float m = fmaxf(fabsf(inner_d), fabsf(outer_d)) + 2;
    int x0 = maxi(c->cx0, (int)floorf(x - m)), y0 = maxi(c->cy0, (int)floorf(y - m));
    int x1 = mini(c->cx1, (int)ceilf(x + w + m)), y1 = mini(c->cy1, (int)ceilf(y + h + m));
    float r = fix_radius(radius, w, h), edge = r + m + 1;
    float per = 2 * (w + h);
    (void)per;
    for (int py = y0; py < y1; py++) {
        bool mid = (float)py > y + edge && (float)py + 1 < y + h - edge;
        for (int px = x0; px < x1; px++) {
            float d, cov;
            if (mid && (float)px > x + edge && (float)px + 1 < x + w - edge) {
                px = (int)(x + w - edge) - 1;
                continue;
            }
            d = rr_sdf(px + 0.5f, py + 0.5f, x, y, w, h, r);
            cov = clampf(0.5f - (d - outer_d), 0, 1) - clampf(0.5f - (d - inner_d), 0, 1);
            if (cov <= 0) continue;
            if (dash > 0) {
                /* position along the nearest straight edge */
                float fx = px + 0.5f - x, fy = py + 0.5f - y;
                bool horiz = fminf(fy, h - fy) < fminf(fx, w - fx);
                float pos = horiz ? fx : fy;
                if (fmodf(pos, dash * 2) >= dash) continue;
            }
            blend_px(c->px + ((size_t)py * c->w + px) * 4, col, cov * col.a / 255.0f);
        }
    }
}

void canvas_round_rect_outline(canvas *c, float x, float y, float w, float h, float radius, float thickness,
                               ui_color col)
{
    if (col.a == 0) return;
    outline_band(c, x, y, w, h, radius, -thickness, 0, 0, col);
}

void canvas_round_rect_outline_dashed(canvas *c, float x, float y, float w, float h, float radius, float thickness,
                                      float dash, ui_color col)
{
    if (col.a == 0) return;
    outline_band(c, x, y, w, h, radius, -thickness, 0, dash, col);
}

void canvas_round_rect_stroke_outer(canvas *c, float x, float y, float w, float h, float radius, float thickness,
                                    ui_color col)
{
    if (col.a == 0) return;
    outline_band(c, x, y, w, h, radius, 0, thickness, 0, col);
}

void canvas_ellipse(canvas *c, float cx, float cy, float rx, float ry, ui_color col)
{
    int x0 = maxi(c->cx0, (int)floorf(cx - rx - 1)), y0 = maxi(c->cy0, (int)floorf(cy - ry - 1));
    int x1 = mini(c->cx1, (int)ceilf(cx + rx + 1)), y1 = mini(c->cy1, (int)ceilf(cy + ry + 1));
    float r = fminf(rx, ry);
    if (rx <= 0 || ry <= 0 || col.a == 0) return;
    for (int py = y0; py < y1; py++)
        for (int px = x0; px < x1; px++) {
            float ux = (px + 0.5f - cx) / rx, uy = (py + 0.5f - cy) / ry;
            float d = (sqrtf(ux * ux + uy * uy) - 1.0f) * r;   /* close enough for near-circles */
            blend_px(c->px + ((size_t)py * c->w + px) * 4, col, clampf(0.5f - d, 0, 1) * col.a / 255.0f);
        }
}

void canvas_ellipse_outline(canvas *c, float cx, float cy, float rx, float ry, float thickness, ui_color col)
{
    int x0 = maxi(c->cx0, (int)floorf(cx - rx - 1)), y0 = maxi(c->cy0, (int)floorf(cy - ry - 1));
    int x1 = mini(c->cx1, (int)ceilf(cx + rx + 1)), y1 = mini(c->cy1, (int)ceilf(cy + ry + 1));
    float r = fminf(rx, ry);
    if (rx <= 0 || ry <= 0 || col.a == 0) return;
    for (int py = y0; py < y1; py++)
        for (int px = x0; px < x1; px++) {
            float ux = (px + 0.5f - cx) / rx, uy = (py + 0.5f - cy) / ry;
            float d = (sqrtf(ux * ux + uy * uy) - 1.0f) * r;
            float cov = clampf(0.5f - d, 0, 1) - clampf(0.5f - (d + thickness), 0, 1);
            blend_px(c->px + ((size_t)py * c->w + px) * 4, col, cov * col.a / 255.0f);
        }
}

void canvas_line(canvas *c, float ax, float ay, float bx, float by, float width, ui_color col)
{
    float hw = width * 0.5f, dx = bx - ax, dy = by - ay, len2 = dx * dx + dy * dy;
    int x0 = maxi(c->cx0, (int)floorf(fminf(ax, bx) - hw - 1)), y0 = maxi(c->cy0, (int)floorf(fminf(ay, by) - hw - 1));
    int x1 = mini(c->cx1, (int)ceilf(fmaxf(ax, bx) + hw + 1)), y1 = mini(c->cy1, (int)ceilf(fmaxf(ay, by) + hw + 1));
    if (col.a == 0) return;
    for (int py = y0; py < y1; py++)
        for (int px = x0; px < x1; px++) {
            float fx = px + 0.5f - ax, fy = py + 0.5f - ay;
            float t = len2 > 0 ? clampf((fx * dx + fy * dy) / len2, 0, 1) : 0;
            float ex = fx - dx * t, ey = fy - dy * t;
            float d = sqrtf(ex * ex + ey * ey) - hw;
            blend_px(c->px + ((size_t)py * c->w + px) * 4, col, clampf(0.5f - d, 0, 1) * col.a / 255.0f);
        }
}

static float edge_fn(float ax, float ay, float bx, float by, float px, float py)
{
    float dx = bx - ax, dy = by - ay, len = sqrtf(dx * dx + dy * dy);
    return len > 0 ? ((px - ax) * dy - (py - ay) * dx) / len : 0;
}

void canvas_triangle(canvas *c, float x0, float y0, float x1, float y1, float x2, float y2, ui_color col)
{
    int bx0 = maxi(c->cx0, (int)floorf(fminf(x0, fminf(x1, x2)))), bx1 = mini(c->cx1, (int)ceilf(fmaxf(x0, fmaxf(x1, x2))));
    int by0 = maxi(c->cy0, (int)floorf(fminf(y0, fminf(y1, y2)))), by1 = mini(c->cy1, (int)ceilf(fmaxf(y0, fmaxf(y1, y2))));
    float s = edge_fn(x0, y0, x1, y1, x2, y2) > 0 ? 1.0f : -1.0f;   /* winding */
    for (int py = by0; py < by1; py++)
        for (int px = bx0; px < bx1; px++) {
            float fx = px + 0.5f, fy = py + 0.5f;
            float d = fminf(s * edge_fn(x0, y0, x1, y1, fx, fy),
                            fminf(s * edge_fn(x1, y1, x2, y2, fx, fy), s * edge_fn(x2, y2, x0, y0, fx, fy)));
            blend_px(c->px + ((size_t)py * c->w + px) * 4, col, clampf(d + 0.5f, 0, 1) * col.a / 255.0f);
        }
}

void canvas_image(canvas *c, const uint8_t *img, int iw, int ih, float x, float y, float w, float h, float radius,
                  float alpha)
{
    int x0 = maxi(c->cx0, (int)floorf(x)), y0 = maxi(c->cy0, (int)floorf(y));
    int x1 = mini(c->cx1, (int)ceilf(x + w)), y1 = mini(c->cy1, (int)ceilf(y + h));
    if (!img || iw <= 0 || ih <= 0 || w <= 0 || h <= 0) return;
    for (int py = y0; py < y1; py++)
        for (int px = x0; px < x1; px++) {
            float cov = clampf(0.5f - rr_sdf(px + 0.5f, py + 0.5f, x, y, w, h, radius), 0, 1);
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
            blend_px(c->px + ((size_t)py * c->w + px) * 4,
                     (ui_color){(uint8_t)rgb[0], (uint8_t)rgb[1], (uint8_t)rgb[2], 255}, cov * alpha * rgb[3] / 255.0f);
        }
}

void canvas_mask(canvas *c, const uint8_t *mask, int mw, int mh, int x, int y, ui_color col)
{
    int x0 = maxi(c->cx0, x), y0 = maxi(c->cy0, y), x1 = mini(c->cx1, x + mw), y1 = mini(c->cy1, y + mh);
    float a = col.a / (255.0f * 255.0f);
    if (!mask || col.a == 0) return;
    for (int py = y0; py < y1; py++) {
        const uint8_t *m = mask + (size_t)(py - y) * mw + (x0 - x);
        uint8_t *p = c->px + ((size_t)py * c->w + x0) * 4;
        for (int px = x0; px < x1; px++, m++, p += 4)
            if (*m) blend_px(p, col, *m * a);
    }
}

void canvas_blit_scaled(canvas *c, const uint8_t *rgba, int w, int h, bool smooth)
{
    if (!rgba || w <= 0 || h <= 0) return;
    for (int py = 0; py < c->h; py++) {
        uint8_t *d = c->px + (size_t)py * c->w * 4;
        float v = (py + 0.5f) * h / c->h - 0.5f;
        for (int px = 0; px < c->w; px++, d += 4) {
            float u = (px + 0.5f) * w / c->w - 0.5f;
            if (!smooth) {
                int sx = mini(w - 1, maxi(0, (int)lrintf(u))), sy = mini(h - 1, maxi(0, (int)lrintf(v)));
                memcpy(d, rgba + ((size_t)sy * w + sx) * 4, 4);
            } else {
                int ix = (int)floorf(u), iy = (int)floorf(v);
                float fx = u - ix, fy = v - iy, acc[4] = {0};
                for (int k = 0; k < 4; k++) {
                    int sx = mini(w - 1, maxi(0, ix + (k & 1))), sy = mini(h - 1, maxi(0, iy + (k >> 1)));
                    float wgt = ((k & 1) ? fx : 1 - fx) * ((k >> 1) ? fy : 1 - fy);
                    const uint8_t *s = rgba + ((size_t)sy * w + sx) * 4;
                    for (int ch = 0; ch < 4; ch++) acc[ch] += s[ch] * wgt;
                }
                for (int ch = 0; ch < 4; ch++) d[ch] = (uint8_t)(acc[ch] + 0.5f);
            }
        }
    }
}

bool canvas_save_bmp(const canvas *c, const char *path)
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
