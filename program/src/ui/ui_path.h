/* Fills outlines (straight and quadratic segments) into an anti-aliased coverage mask, with the
   non-zero rule. Used for the fonts (ui_text.c) and the button prompts (ui_prompts.c), so both stay
   sharp at any size. The method accumulates, for every pixel a segment crosses, the signed area it
   covers, then sums each row from the left. */
#ifndef PEN_UI_PATH_H
#define PEN_UI_PATH_H

#include <stdint.h>

typedef struct {
    int w, h;
    float *acc;           /* (w + 2) * h accumulated areas */
    float sx, sy, cx, cy; /* the contour's start and the pen */
    int open;
} ui_path;

/* A path filling a w x h mask. Points are in mask pixels (y down). */
int ui_path_begin(ui_path *p, int w, int h);
void ui_path_move(ui_path *p, float x, float y);
void ui_path_line(ui_path *p, float x, float y);
void ui_path_quad(ui_path *p, float cx, float cy, float x, float y);
/* Closes the last contour and writes the coverage (0..255) into mask (w * h bytes, which it
   overwrites or, with add, raises to the max of both). Frees the path. */
void ui_path_end(ui_path *p, uint8_t *mask, int add);

#endif
