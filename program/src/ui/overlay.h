/* The in-game overlay (F1, or L3+R3 on a gamepad): its state, navigation, settings, players,
   rebinding, confirmations and drawing, following the PCUP Overlay design (docs/OVERLAY.md).
   No SDL here: the window code (platform/overlay_host.c) feeds it navigation, raw inputs while a
   binding waits, the mouse and the time, and answers its questions through ov_host. Settings live in
   a config (the program's ini); the overlay writes committed values there and says when to save. */
#ifndef PEN_UI_OVERLAY_H
#define PEN_UI_OVERLAY_H

#include "core/config.h"
#include "ui/overlay_def.h"
#include "ui/ui_canvas.h"

#include <stdbool.h>
#include <stdint.h>

/* What the overlay asks of the program. Any callback may be NULL. */
typedef struct {
    void *user;
    /* A dropdown's choices at runtime ("display_modes", "refresh_rates", "input_devices", or a
       project's own): fills out (up to cap), returns how many. */
    int (*list)(void *user, const char *source, int player, ov_choice *out, int cap);
    /* A text at runtime ("save_folder", "save_stats" as "count\tdetails", "version"). */
    bool (*text)(void *user, const char *source, char *out, size_t cap);
    /* Whether the program handles an action; rows whose action it doesn't are hidden. */
    bool (*has_action)(void *user, const char *action);
    /* Carries out an action (after its confirmation): "resume", "restart", "launcher", "quit",
       "open_saves", "export_saves", "import_saves", "reset_recompilation", or a project's own. */
    void (*action)(void *user, const char *action, int player);
    /* A setting took effect (a live change, or Apply): key as in the ini, "p<N>_" included. */
    void (*apply)(void *user, const char *key, const char *value);
    /* The prompt family of a player's controller (UIP_FAMILY_*), -1 when unknown. */
    int (*device_family)(void *user, int player);
} ov_host;

/* Navigation, from the keyboard (arrows, Enter, Esc, Q/E, R, Space) or a gamepad (D-pad or left
   stick, A, B, LB/RB, X, Y), mapped by the window code. */
enum { OVN_UP, OVN_DOWN, OVN_LEFT, OVN_RIGHT, OVN_OK, OVN_BACK, OVN_TAB_PREV, OVN_TAB_NEXT, OVN_RESET, OVN_APPLY,
       OVN_COUNT };

#define OV_REBIND_MS 5000
#define OV_MAX_VISIBLE 160
#define OV_MAX_HITS 320
#define OV_MAX_LIST 64

typedef struct { float x, y, w, h; int kind, a, b; } ov_hit;
typedef struct { char key[64]; char val[96]; } ov_kv;
typedef struct { int row; int kind; } ov_vis;   /* kind 0: a row of the definition, 1: "Remove player" */

enum { OVD_NONE, OVD_ACTION, OVD_RESET, OVD_DISCARD, OVD_CONFLICT, OVD_REMOVE_PLAYER };

typedef struct {
    const ov_def *def;
    ov_host host;
    config *cfg;

    bool open;
    bool dirty;              /* the picture changed: draw again */
    bool save;               /* committed values changed: save the ini */
    uint64_t now;            /* milliseconds, from overlay_tick */

    int tab, focus, col;     /* tab, focused visible row, binding column (0 keys, 1 pad) */
    int zone;                /* 0: the rows, 1: the player chips */
    int strip_focus;         /* the chip with focus: a player, or players for "Add player" */
    int player, players;     /* the player shown on Controls (0-based) and how many */
    int last_focus[OV_TABS];
    float scroll[OV_TABS], strip_scroll;
    bool follow;             /* scroll to the focused row at the next draw */

    ov_kv *pending;          /* changes waiting for Apply */
    int npending, cap_pending;

    ov_vis vis[OV_MAX_VISIBLE];
    int nvis;

    bool dd_open;            /* an open dropdown */
    int dd_vis, dd_sel;
    float dd_scroll;
    ov_choice dd_items[OV_MAX_LIST];
    int dd_count;

    int dlg;                 /* OVD_* */
    int dlg_focus;           /* 0 Cancel, 1 the confirm button */
    int dlg_vis;
    bool dlg_danger;
    char dlg_title[96], dlg_body[320], dlg_button[48];
    char dlg_value[96];      /* the binding a conflict is about */
    int conflict_row, conflict_col;   /* the row (in def->rows) that holds it now */

    bool rebind;             /* a binding cell waits for an input */
    int rb_vis, rb_col, rb_step;
    uint64_t rb_start;
    char rb_keys[4][32];     /* a stick's four keys, collected one by one */

    bool editing;            /* a text row is being typed into */
    int ed_vis;
    char ed_buf[96];

    int family;              /* the prompts shown (UIP_FAMILY_*) */
    int pad_family;          /* the last controller's own family */

    float mx, my;
    bool mdown;
    int hover_kind, hover_a; /* what the mouse is over (a HIT_*, -1 nothing): a brighter background, never the ring */
    bool ring;               /* the focus ring shown: after a key or a pad, never after a click */
    int drag_vis;            /* a slider being dragged, -1 if none */
    float drag_x, drag_w;    /* its rail */

    ov_hit hits[OV_MAX_HITS];
    int nhits;

    int win_w, win_h;
    float scale;
    bool compact;
} overlay;

void overlay_init(overlay *o, const ov_def *def, const ov_host *host, config *cfg);
void overlay_free(overlay *o);
void overlay_open(overlay *o);
/* Closing asks "Discard changes?" first when changes wait for Apply. */
void overlay_request_close(overlay *o);
void overlay_close(overlay *o);

void overlay_tick(overlay *o, uint64_t now_ms);
void overlay_nav(overlay *o, int nav);

/* The device the player used last: the keyboard (or mouse), or a controller of a family. */
void overlay_input_device(overlay *o, bool keyboard, int pad_family);

/* While a binding waits (overlay_capturing): a key or mouse button by name ("Space", "Mouse Left"),
   or a pad input ("south", "stick_l_up"). Inputs of the other kind are ignored. */
int overlay_capturing(const overlay *o);   /* 0 none, 1 keys and mouse, 2 pad */
void overlay_capture(overlay *o, const char *name);

/* While a text row is typed into (overlay_editing): the host turns on the system's text input, passes
   what is typed (UTF-8) and Backspace here, and Enter / Esc (or A / B) as OVN_OK / OVN_BACK, which keep
   or drop the new text. */
bool overlay_editing(const overlay *o);
void overlay_text(overlay *o, const char *utf8);
void overlay_text_backspace(overlay *o);

void overlay_mouse_move(overlay *o, float x, float y);
void overlay_mouse_button(overlay *o, float x, float y, bool down);
void overlay_mouse_wheel(overlay *o, float dy);

/* Draws the overlay over what the canvas holds (the game's picture), at the canvas size. */
void overlay_draw(overlay *o, canvas *c);

/* The overlay as layers over a window of win_w x win_h, so the host only keeps (and uploads) what
   has something on it, and the GPU does the rest: a plain dim over the whole window (dim_a 0: none),
   then the panel, x, y, w, h in window pixels (the whole window in the compact layout), which
   overlay_draw_layer draws on a transparent canvas of its size. */
typedef struct { int x, y, w, h; uint8_t dim_r, dim_g, dim_b, dim_a; } ov_layer;
void overlay_layer(const overlay *o, int win_w, int win_h, ov_layer *l);
void overlay_draw_layer(overlay *o, canvas *c, int win_w, int win_h, int x, int y);

/* Shows a tab (OV_TAB_*), a player (0-based) and focuses a row by its id (NULL: the first), as if
   navigated there: for tests and screenshots. "player_chips" focuses the player shown in the chip
   strip, "add_player" its Add player chip. */
void overlay_goto(overlay *o, int tab, int player, const char *row_id);

/* A setting's current value (a change waiting for Apply included), or its default. */
const char *overlay_value(const overlay *o, const char *key);
int overlay_players(const overlay *o);
bool overlay_has_pending(const overlay *o);

/* Keycap text for a binding value ("Left Shift" -> "Shift", "W,S,A,D" -> "WASD"). */
void overlay_key_label(const char *value, char *out, size_t cap);

#endif
