#include "ui/ui_path.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

int ui_path_begin(ui_path *p, int w, int h)
{
    memset(p, 0, sizeof *p);
    p->w = w > 0 ? w : 1;
    p->h = h > 0 ? h : 1;
    p->acc = calloc((size_t)(p->w + 2) * p->h, sizeof *p->acc);
    return p->acc != NULL;
}

/* Adds the signed area a line covers in each pixel of the rows it crosses. */
static void line_area(ui_path *p, float x0, float y0, float x1, float y1)
{
    float dir = 1.0f, dxdy, x;
    int ystart, yend, stride = p->w + 2;
    if (y0 == y1 || !p->acc) return;
    if (y0 > y1) {
        float t;
        dir = -1.0f;
        t = x0; x0 = x1; x1 = t;
        t = y0; y0 = y1; y1 = t;
    }
    /* keep x inside the mask; a point left of it still counts for the rows (at column 0) */
    dxdy = (x1 - x0) / (y1 - y0);
    x = x0;
    if (y0 < 0) {
        x -= y0 * dxdy;
        y0 = 0;
    }
    ystart = (int)y0;
    yend = (int)ceilf(y1);
    if (yend > p->h) yend = p->h;
    for (int y = ystart; y < yend; y++) {
        float *row = p->acc + (size_t)y * stride;
        float dy = fminf((float)y + 1, y1) - fmaxf((float)y, y0);
        float xnext = x + dxdy * dy, d = dy * dir;
        float a = x < xnext ? x : xnext, b = x < xnext ? xnext : x;
        if (a < 0) a = 0;
        if (b < 0) b = 0;
        if (a > (float)p->w) a = (float)p->w;
        if (b > (float)p->w) b = (float)p->w;
        {
            float af = floorf(a), bc = ceilf(b);
            int ai = (int)af, bi = (int)bc;
            if (bi <= ai + 1) {
                /* the segment stays in one column: split d by where it crosses on average */
                float xm = 0.5f * (a + b) - af;
                row[ai] += d - d * xm;
                row[ai + 1] += d * xm;
            } else {
                float s = 1.0f / (b - a), a0f = a - af;
                float a0 = 0.5f * s * (1.0f - a0f) * (1.0f - a0f);
                float b1f = b - bc + 1.0f, am = 0.5f * s * b1f * b1f;
                row[ai] += d * a0;
                if (bi == ai + 2) {
                    row[ai + 1] += d * (1.0f - a0 - am);
                } else {
                    float a1 = s * (1.5f - a0f), a2;
                    row[ai + 1] += d * (a1 - a0);
                    for (int xi = ai + 2; xi < bi - 1; xi++) row[xi] += d * s;
                    a2 = a1 + (float)(bi - ai - 3) * s;
                    row[bi - 1] += d * (1.0f - a2 - am);
                }
                row[bi] += d * am;
            }
        }
        x = xnext;
        y0 = (float)y + 1;
    }
}

void ui_path_move(ui_path *p, float x, float y)
{
    if (p->open) line_area(p, p->cx, p->cy, p->sx, p->sy);
    p->sx = p->cx = x;
    p->sy = p->cy = y;
    p->open = 1;
}

void ui_path_line(ui_path *p, float x, float y)
{
    line_area(p, p->cx, p->cy, x, y);
    p->cx = x;
    p->cy = y;
}

void ui_path_quad(ui_path *p, float cx, float cy, float x, float y)
{
    /* enough segments that the chord stays within about a third of a pixel of the curve */
    float ddx = p->cx - 2 * cx + x, ddy = p->cy - 2 * cy + y;
    float dd = sqrtf(ddx * ddx + ddy * ddy);
    int n = 1 + (int)sqrtf(dd * 1.5f);
    float x0 = p->cx, y0 = p->cy;
    if (n > 64) n = 64;
    for (int i = 1; i <= n; i++) {
        float t = (float)i / (float)n, u = 1 - t;
        ui_path_line(p, u * u * x0 + 2 * u * t * cx + t * t * x, u * u * y0 + 2 * u * t * cy + t * t * y);
    }
}

void ui_path_end(ui_path *p, uint8_t *mask, int add)
{
    int stride = p->w + 2;
    if (p->open) line_area(p, p->cx, p->cy, p->sx, p->sy);
    if (p->acc && mask) {
        for (int y = 0; y < p->h; y++) {
            const float *row = p->acc + (size_t)y * stride;
            uint8_t *m = mask + (size_t)y * p->w;
            float sum = 0;
            for (int x = 0; x < p->w; x++) {
                float v;
                int c;
                sum += row[x];
                v = fabsf(sum);
                c = (int)(v >= 1.0f ? 255 : v * 255.0f + 0.5f);
                m[x] = add ? (uint8_t)(m[x] > c ? m[x] : c) : (uint8_t)c;
            }
        }
    }
    free(p->acc);
    p->acc = NULL;
}
