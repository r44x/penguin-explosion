/* The Button Style setting: the games draw Switch button prompts (a letter in a circle, shoulder
   buttons in their own frames) as palette-index pixel art inside ordinary sprite sheets. Before such a
   sheet is uploaded, each prompt is found by its shape, recognised by the hash of its label's pixel
   mask, and its label redrawn in the same palette indices: an Xbox or PlayStation prompt in the
   game's own colours, at every internal resolution and with every filter. No game art here: the
   shapes are outlines, the labels are recognised by hashes and the new ones are drawn by this file. */
#ifndef PEN_GPU_BUTTONS_H
#define PEN_GPU_BUTTONS_H

#include <stdbool.h>
#include <stdint.h>

enum { BUTTONS_SWITCH, BUTTONS_XBOX, BUTTONS_PLAYSTATION, BUTTONS_STYLES };

/* The game's own prompts, as the sheets show them. */
enum { BTN_A, BTN_B, BTN_X, BTN_Y, BTN_L, BTN_R, BTN_ZL, BTN_ZR, BTN_COUNT };

/* The gamepad acts by position, as a Switch controller (the button where a Switch has A is A), so a
   prompt shows the style's button in that place. */
void buttons_set_style(int style);
/* True when a style other than the game's own is chosen (sheets need patching). */
bool buttons_active(void);
/* Rewrites the prompts found in an 8-bit index sheet, w x h, rows of `stride` bytes. Returns how many
   were rewritten (0: the sheet is unchanged). */
int buttons_patch(uint8_t *idx, int w, int h, int stride);
/* True once after buttons_patch learned one of the game's letters from its icons: sheets patched
   before may have used a drawn letter where the game's own now exists, so they are uploaded again. */
bool buttons_take_relearn(void);

/* For tests and development: how many prompt shapes the sheet has, recognised or not (each one's label
   hash is logged at trace level). */
int buttons_count_shapes(const uint8_t *idx, int w, int h, int stride);
/* The label a style shows for one of the game's prompts: "B", "LB", "cross", ... or NULL for the
   game's own. */
const char *buttons_label(int style, int btn);

#endif
