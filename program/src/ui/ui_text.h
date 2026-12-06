/* Text in the overlay's three fonts (libs/fonts/ui_fonts.h, SIL OFL): Inter Tight for the text,
   Space Grotesk for titles, JetBrains Mono for keycaps and numbers. Glyphs are rasterised from
   their outlines at the size asked for (any size, with quarter-pixel positioning) and cached.
   Strings are UTF-8; characters the fonts lack show as '?'. Main thread only (the cache). */
#ifndef PEN_UI_TEXT_H
#define PEN_UI_TEXT_H

#include "ui/ui_canvas.h"

#include <stdbool.h>
#include <stddef.h>

enum {
    UI_FONT_400, UI_FONT_500, UI_FONT_600,    /* Inter Tight */
    UI_TITLE_600, UI_TITLE_700,               /* Space Grotesk */
    UI_MONO_400, UI_MONO_500,                 /* JetBrains Mono */
    UI_FONTS
};

typedef struct {
    int font;
    float size;        /* pixels per em */
    float spacing;     /* extra pixels after every character (the design's letter spacing) */
    bool upper;        /* upper-case the text (the design's text transform) */
    float line;        /* line height as a multiple of size (the design's 1.2, 1.5 ...) */
} ui_type;

static inline ui_type ui_type_of(int font, float size, float line)
{
    ui_type t = {font, size, 0, false, line};
    return t;
}

float ui_text_width(const ui_type *t, const char *s);
/* Draws one line. top is the top of the line box (the design's text frame), as tall as
   size * line; the glyphs sit in it the way the design tool places them. Returns the width. */
float ui_text(canvas *c, const ui_type *t, float x, float top, const char *s, ui_color col);
/* The same, cut with an ellipsis to fit max_w. */
float ui_text_fit(canvas *c, const ui_type *t, float x, float top, float max_w, const char *s, ui_color col);
/* Word-wrapped to max_w; returns the number of lines (draws nothing when c is NULL). */
int ui_text_wrap(canvas *c, const ui_type *t, float x, float top, float max_w, const char *s, ui_color col);

/* Drops the glyph cache (a lot of sizes were used, or before exit). */
void ui_text_flush(void);
/* What the glyph cache holds now, in bytes (its table and the rendered glyphs). */
size_t ui_text_cache_bytes(void);

#endif
