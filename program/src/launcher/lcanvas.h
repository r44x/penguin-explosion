/* The launcher's drawing: a software RGBA canvas with anti-aliased rounded rectangles, triangles,
   scaled images and Lato Bold text. No SDL here (the window only uploads the finished canvas).
   It is the launcher's own: the in-game overlay draws on ui/ui_canvas.h. */
#ifndef PEN_LAUNCHER_LCANVAS_H
#define PEN_LAUNCHER_LCANVAS_H

#include "ui/ui_canvas.h"   /* ui_color, shared with the overlay's canvas */

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int w, h;
    uint8_t *px;   /* w*h RGBA, opaque */
    int clip_y0, clip_y1;   /* drawing reaches only these rows (lcanvas_clip) */
} lcanvas;

bool lcanvas_init(lcanvas *c, int w, int h);
void lcanvas_free(lcanvas *c);
void lcanvas_clear(lcanvas *c, ui_color col);
/* Limits drawing to rows y0..y1-1 (a scrolled list); lcanvas_clip(c, 0, c->h) lifts it. */
void lcanvas_clip(lcanvas *c, int y0, int y1);

/* A rounded rectangle filled with a vertical gradient from top to bottom. */
void lcanvas_round_rect(lcanvas *c, float x, float y, float w, float h, float radius, ui_color top, ui_color bottom);
/* Its outline, thickness pixels wide, inside the rectangle. */
void lcanvas_round_rect_outline(lcanvas *c, float x, float y, float w, float h, float radius, float thickness, ui_color col);
void lcanvas_triangle(lcanvas *c, float x0, float y0, float x1, float y1, float x2, float y2, ui_color col);
/* An RGBA image scaled (bilinear) into the rectangle, clipped to rounded corners, faded by alpha (0..1). */
void lcanvas_image(lcanvas *c, const uint8_t *img, int iw, int ih, float x, float y, float w, float h, float radius, float alpha);
/* Darkens or tints a rectangle: dst = dst * (1 - amount) + col * amount. */
void lcanvas_shade(lcanvas *c, int x, int y, int w, int h, ui_color col, float amount);

/* Text in Lato Bold at the nearest baked size to px (12, 14, 16, 18, 24 or 32). y is the baseline. */
int lcanvas_text_width(int px, const char *s);
int lcanvas_text_ascent(int px);
void lcanvas_text(lcanvas *c, int px, float x, float y, const char *s, ui_color col);
/* Draws as much of s as fits in max_w, ending with "..." when cut. */
void lcanvas_text_fit(lcanvas *c, int px, float x, float y, float max_w, const char *s, ui_color col);

/* Saves the lcanvas as a 24-bit BMP (development screenshots). */
bool lcanvas_save_bmp(const lcanvas *c, const char *path);

#endif
