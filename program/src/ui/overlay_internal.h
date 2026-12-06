/* Shared by overlay.c (state and input) and overlay_draw.c (layout and drawing). */
#ifndef PEN_UI_OVERLAY_INTERNAL_H
#define PEN_UI_OVERLAY_INTERNAL_H

#include "ui/overlay.h"

#include <stddef.h>

/* What a hit rectangle (recorded while drawing, used by the mouse) stands for. */
enum {
    HIT_PANEL, HIT_TAB, HIT_TAB_PREV, HIT_TAB_NEXT, HIT_CLOSE, HIT_ROW, HIT_SEGMENT, HIT_DROPDOWN, HIT_SLIDER,
    HIT_TOGGLE, HIT_BIND, HIT_BUTTON, HIT_CHIP, HIT_ADD_PLAYER, HIT_RESET, HIT_APPLY, HIT_DIALOG, HIT_DIALOG_BUTTON,
    HIT_DD_ITEM, HIT_DD_LIST, HIT_LIST, HIT_TEXT
};

/* The design's colours. */
#define OVC_ACCENT 0x5B3FE0
#define OVC_ACCENT_SOFT 0x8F7BF0
#define OVC_ACCENT_DEEP 0x2B2170   /* a subdued accent: the chosen player chip, quiet until focused */
#define OVC_TEXT 0xE8ECF2
#define OVC_MUTED 0x8A93A3
#define OVC_HINT 0xC9CFDA
#define OVC_STATS 0xB4BBC8
#define OVC_FAINT 0x5A6272
#define OVC_PANEL 0x0F131A
#define OVC_DIALOG 0x151A23
#define OVC_SCRIM 0x07090D
#define OVC_DANGER 0xF05252
#define OVC_DANGER_TEXT 0xF87171
#define OVC_PAUSE 0xF5C542

extern const uint32_t ov_player_colors[OV_MAX_PLAYERS];

const ov_row *ov_vis_row(const overlay *o, int i);
bool ov_vis_focusable(const overlay *o, int i);
bool ov_vis_disabled(const overlay *o, int i);   /* shown greyed (Button prompts of players 2+) */
/* Is the mouse over this hit (HIT_*, its index)? For HIT_ROW: anywhere on row i. */
bool ov_hovered(const overlay *o, int kind, int a);
/* The setting key of a row for a player; col picks a binding's keys (0) or pad (1) value. */
void ov_row_key(const overlay *o, const ov_row *r, int player, int col, char *out, size_t cap);
const char *ov_row_value(const overlay *o, const ov_row *r, int player, int col);
/* A row's choices: its own, or a runtime list. */
int ov_row_choices(const overlay *o, const ov_row *r, int player, ov_choice *out, int cap);
/* The label of the row's current value. */
void ov_row_value_label(const overlay *o, const ov_row *r, int player, char *out, size_t cap);
/* The family a player's pad bindings show. */
int ov_binding_family(const overlay *o, int player);
bool ov_tab_shown(const overlay *o, int tab);
bool ov_tab_pending(const overlay *o, int tab);   /* changes there wait for Apply */
bool ov_tab_resettable(const overlay *o);         /* the current tab has settings to reset */
bool ov_strip_shown(const overlay *o);            /* the player chips */
void ov_add_hit(overlay *o, int kind, int a, int b, float x, float y, float w, float h);

#endif
