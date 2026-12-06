/* The software canvas the launcher and the overlay draw on: RGBA pixels, anti-aliased rounded
   rectangles, ellipses, lines, gradients, coverage masks (text and icons, ui_text.h
   and ui_prompts.h) and a clip rectangle. No SDL here: the window only uploads the finished canvas.
   Pixels are straight (not premultiplied) RGBA; drawing blends "over", so a canvas can start
   transparent (a GPU project draws the overlay on its own layer) or hold a picture of the game. */
#ifndef PEN_UI_CANVAS_H
#define PEN_UI_CANVAS_H

#include <stdbool.h>
#include <stdint.h>

typedef struct { uint8_t r, g, b, a; } ui_color;

typedef struct {
    int w, h;
    uint8_t *px;               /* w*h RGBA */
    int cx0, cy0, cx1, cy1;    /* the clip rectangle: x in [cx0, cx1), y in [cy0, cy1) */
} canvas;

static inline ui_color ui_rgb(uint8_t r, uint8_t g, uint8_t b) { return (ui_color){r, g, b, 255}; }
static inline ui_color ui_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) { return (ui_color){r, g, b, a}; }
/* 0xRRGGBB with an opacity of 0..1, as the design gives its colours. */
ui_color ui_hex(uint32_t rgb, float opacity);
ui_color ui_fade(ui_color c, float opacity);   /* c with its alpha multiplied */

bool canvas_init(canvas *c, int w, int h);
bool canvas_resize(canvas *c, int w, int h);   /* keeps nothing */
void canvas_free(canvas *c);
void canvas_clear(canvas *c, ui_color col);    /* replaces every pixel (alpha included) */

/* The clip rectangle (intersected with the current one) and its reset. */
typedef struct { int x0, y0, x1, y1; } ui_clip;
ui_clip canvas_push_clip(canvas *c, float x, float y, float w, float h);
void canvas_pop_clip(canvas *c, ui_clip saved);

/* Blends col over one pixel with coverage cov (0..1), inside the clip. */
void canvas_blend(canvas *c, int x, int y, ui_color col, float cov);

/* Filled rounded rectangle (radius clamped to half the shorter side). */
void canvas_round_rect(canvas *c, float x, float y, float w, float h, float radius, ui_color col);
/* The same filled with a linear gradient: from c0 at (x0, y0) to c1 at (x1, y1), the points given
   as fractions of the rectangle (0, 0 top left; 1, 1 bottom right). */
void canvas_round_rect_gradient(canvas *c, float x, float y, float w, float h, float radius, ui_color c0, ui_color c1,
                                float gx0, float gy0, float gx1, float gy1);
/* An outline thickness pixels wide inside the rectangle (the design's "inner" strokes), the same
   dashed (dash pixels on, dash pixels off along the edges), and one outside it ("outer"). */
void canvas_round_rect_outline(canvas *c, float x, float y, float w, float h, float radius, float thickness,
                               ui_color col);
void canvas_round_rect_outline_dashed(canvas *c, float x, float y, float w, float h, float radius, float thickness,
                                      float dash, ui_color col);
void canvas_round_rect_stroke_outer(canvas *c, float x, float y, float w, float h, float radius, float thickness,
                                    ui_color col);
void canvas_ellipse(canvas *c, float cx, float cy, float rx, float ry, ui_color col);
void canvas_ellipse_outline(canvas *c, float cx, float cy, float rx, float ry, float thickness, ui_color col);
/* A straight line width pixels wide with round ends. */
void canvas_line(canvas *c, float x0, float y0, float x1, float y1, float width, ui_color col);
void canvas_triangle(canvas *c, float x0, float y0, float x1, float y1, float x2, float y2, ui_color col);
/* A rectangle with a vertical (or horizontal) gradient from c0 to c1 (the design's scroll fades). */
void canvas_gradient_rect(canvas *c, float x, float y, float w, float h, ui_color c0, ui_color c1, bool horizontal);
/* An RGBA image scaled (bilinear) into the rectangle, clipped to rounded corners, faded by alpha. */
void canvas_image(canvas *c, const uint8_t *img, int iw, int ih, float x, float y, float w, float h, float radius,
                  float alpha);
/* A coverage mask (mw x mh bytes) drawn with its top left at (x, y) in col. */
void canvas_mask(canvas *c, const uint8_t *mask, int mw, int mh, int x, int y, ui_color col);
/* Copies an RGBA picture into the canvas, scaled to fill it (nearest or bilinear). */
void canvas_blit_scaled(canvas *c, const uint8_t *rgba, int w, int h, bool smooth);

/* Saves the canvas as a 24-bit BMP (development screenshots without SDL). */
bool canvas_save_bmp(const canvas *c, const char *path);

#endif
