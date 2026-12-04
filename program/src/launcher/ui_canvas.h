/* The launcher's drawing: a software RGBA canvas with anti-aliased rounded rectangles, triangles,
   scaled images and Lato Bold text. No SDL here (the window only uploads the finished canvas). */
#ifndef PEN_LAUNCHER_UI_CANVAS_H
#define PEN_LAUNCHER_UI_CANVAS_H

#include <stdbool.h>
#include <stdint.h>

typedef struct { uint8_t r, g, b, a; } ui_color;

typedef struct {
    int w, h;
    uint8_t *px;   /* w*h RGBA, opaque */
    int clip_y0, clip_y1;   /* drawing reaches only these rows (canvas_clip) */
} canvas;

static inline ui_color ui_rgb(uint8_t r, uint8_t g, uint8_t b) { return (ui_color){r, g, b, 255}; }
static inline ui_color ui_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) { return (ui_color){r, g, b, a}; }

bool canvas_init(canvas *c, int w, int h);
void canvas_free(canvas *c);
void canvas_clear(canvas *c, ui_color col);
/* Limits drawing to rows y0..y1-1 (a scrolled list); canvas_clip(c, 0, c->h) lifts it. */
void canvas_clip(canvas *c, int y0, int y1);

/* A rounded rectangle filled with a vertical gradient from top to bottom. */
void canvas_round_rect(canvas *c, float x, float y, float w, float h, float radius, ui_color top, ui_color bottom);
/* Its outline, thickness pixels wide, inside the rectangle. */
void canvas_round_rect_outline(canvas *c, float x, float y, float w, float h, float radius, float thickness, ui_color col);
void canvas_triangle(canvas *c, float x0, float y0, float x1, float y1, float x2, float y2, ui_color col);
/* An RGBA image scaled (bilinear) into the rectangle, clipped to rounded corners, faded by alpha (0..1). */
void canvas_image(canvas *c, const uint8_t *img, int iw, int ih, float x, float y, float w, float h, float radius, float alpha);
/* Darkens or tints a rectangle: dst = dst * (1 - amount) + col * amount. */
void canvas_shade(canvas *c, int x, int y, int w, int h, ui_color col, float amount);

/* Text in Lato Bold at the nearest baked size to px (12, 14, 16, 18, 24 or 32). y is the baseline. */
int canvas_text_width(int px, const char *s);
int canvas_text_ascent(int px);
void canvas_text(canvas *c, int px, float x, float y, const char *s, ui_color col);
/* Draws as much of s as fits in max_w, ending with "..." when cut. */
void canvas_text_fit(canvas *c, int px, float x, float y, float max_w, const char *s, ui_color col);

/* Saves the canvas as a 24-bit BMP (development screenshots). */
bool canvas_save_bmp(const canvas *c, const char *path);

#endif
