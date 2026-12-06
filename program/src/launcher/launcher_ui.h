/* The launcher's state, navigation and drawing, following the PCUP Launcher design
   (docs/LAUNCHER.md, the Penpot "Launcher / ..." boards): the header shared with the overlay, a shelf
   of cartridges (one per release, its newest or last picked version), the details of the selected
   one with its actions, and the footer. No SDL here: launcher_gui.c feeds it navigation, the mouse
   and the time, runs what it asks for (lnc_take_request) and shows the canvas. */
#ifndef PEN_LAUNCHER_UI_H
#define PEN_LAUNCHER_UI_H

#include "core/config.h"
#include "launcher/launcher_provider.h"
#include "ui/overlay_def.h"
#include "ui/ui_canvas.h"

#include <stdbool.h>
#include <stdint.h>

#define LNC_W 850.0f   /* the design's window, and the smallest the window gets */
#define LNC_H 594.0f
#define LNC_MAX_ACTIONS 8
#define LNC_MAX_HITS 96
#define LNC_MAX_LIST 64

/* Navigation: arrows, Enter, Esc on the keyboard; D-pad or left stick, A, B on a gamepad. */
enum { LNN_UP, LNN_DOWN, LNN_LEFT, LNN_RIGHT, LNN_OK, LNN_BACK };

/* What the launcher asks the window code to do. */
enum { LNR_NONE, LNR_PLAY, LNR_PREPARE, LNR_OPEN_GAMES, LNR_EXTRA, LNR_QUIT };

/* The buttons and options under the details. */
enum { LNA_PLAY, LNA_RECOMPILE, LNA_BUSY, LNA_OPEN_GAMES, LNA_VERSION, LNA_OPTION, LNA_EXTRA };

typedef struct {
    int first, count;        /* its versions in lnc.entries, newest first */
    int shown;               /* the version shown, an index into entries */
} lnc_cart;

typedef struct {
    uint8_t *rgba;           /* the loaded picture (NULL: the drawn tile) */
    int w, h;
    bool tried;
    char path[PEN_PATH_MAX];
} lnc_pic;

typedef struct { float x, y, w, h; int kind, a; } lnc_hit;

typedef struct {
    int kind;                /* LNA_* */
    const ov_row *row;       /* LNA_OPTION: the overlay's row */
    float x, w;              /* where it was drawn last (design units) */
} lnc_action;

typedef struct {
    const ov_def *def;       /* overlay.json: the header, the launcher section, the option rows */
    config *cfg;             /* the ini the overlay edits too (the picked versions, the options) */
    const launcher_provider *prov;

    lv_entry entries[LV_MAX_ENTRIES];
    int nentries;
    lnc_pic pics[LV_MAX_ENTRIES];
    lnc_cart carts[LV_MAX_ENTRIES];
    int ncarts;
    bool scanning;           /* the first scan hasn't come back yet */
    float scan_progress;     /* while scanning: 0..1, and what the scan checks now (lnc_set_scan_progress) */
    char scan_text[160];
    /* No version found: the shelf starts with one generic cartridge, entries[0], made by
       lnc_set_entries (any add-ons found follow it): the game's title (launcher.title, else
       header.game), the console, the accepted regions (its region) and formats (its format), no
       version and no status pill; Open games folder. */
    bool generic;

    int sel;                 /* the selected cartridge */
    int zone;                /* 0 the shelf, 1 the actions */
    int act;                 /* the focused action */
    lnc_action acts[LNC_MAX_ACTIONS];
    int nacts;
    float shelf_scroll;      /* design units */
    bool follow;             /* scroll the selected cartridge into view at the next draw */

    bool dd_open;            /* an open dropdown (Version, or an option) */
    int dd_act, dd_sel, dd_count;
    float dd_scroll;
    ov_choice dd_items[LNC_MAX_LIST];

    bool dlg;                /* the quit confirmation */
    int dlg_focus;           /* 0 Cancel, 1 Quit */

    char busy_id[48];        /* the version being recompiled ("" none), its progress and what it does */
    float progress;
    char progress_text[128];

    char note_id[48];        /* a version's last recompilation failed: why, in its status line */
    char note[192];

    int request;             /* LNR_*, taken by the window code */
    char request_id[48];

    bool save;               /* the ini changed: save it */
    bool dirty;              /* the picture changed: draw again */
    int family;              /* the prompts shown (UIP_FAMILY_*) */
    float mx, my;            /* the mouse, in window pixels */
    int hover_kind, hover_a; /* what the mouse is over (LNH_*, -1 nothing): drawn brighter */
    bool ring;               /* the focus ring shown: after a key or a pad, never after a click */
    bool fullscreen;         /* the window is full screen: the header shows its own close button */

    lnc_hit hits[LNC_MAX_HITS];
    int nhits;
    float scale, pw, ph;     /* last drawn: pixels per design unit, the window in design units */
} lnc;

void lnc_init(lnc *l, const ov_def *def, config *cfg, const launcher_provider *prov);
void lnc_free(lnc *l);

/* A scan came back: the entries, grouped into cartridges (the release key), each showing its last
   picked version (the ini's launcher_pick_<release>) or its newest; the last selected cartridge
   (launcher_selected) is selected again. A version being recompiled stays LV_RECOMPILING.
   Versions not found get no cartridge (most players have one version: the user, 2026-12-06); when
   none is found, the shelf holds the generic cartridge (lnc.generic). */
void lnc_set_entries(lnc *l, const lv_entry *e, int n);

void lnc_nav(lnc *l, int nav);
void lnc_mouse_move(lnc *l, float x, float y);
/* Is the mouse over this hit (LNH_*, its index)? Hover is a brighter background, never the ring. */
bool lnc_hovered(const lnc *l, int kind, int a);
void lnc_mouse_click(lnc *l, float x, float y);   /* a left click, in window pixels */
void lnc_mouse_wheel(lnc *l, float dy);
/* The prompts to show (UIP_FAMILY_*): the device used last. */
void lnc_input_device(lnc *l, int family);

/* Recompiling: which version (NULL or "" when it ended) and how far it got. */
void lnc_set_busy(lnc *l, const char *id, float progress, const char *what);
/* The scan's progress (0..1) and what it checks now, shown while the shelf is still empty. */
void lnc_set_scan_progress(lnc *l, float progress, const char *what);

/* A message in a version's status line in place of its usual one (a failed recompilation); NULL
   or "" clears it. */
void lnc_set_note(lnc *l, const char *id, const char *text);

/* What the window code should do now (LNR_*), and for which version; cleared by the call. */
int lnc_take_request(lnc *l, char *id, size_t cap);

/* The selected cartridge's shown version, or NULL. */
const lv_entry *lnc_current(const lnc *l);
/* Focus, for tests and screenshots: a cartridge (0-based) and an action (-1: the shelf). */
void lnc_focus(lnc *l, int cart, int action);
/* Opens the quit confirmation (Esc, B, the close button, closing the window). */
void lnc_ask_quit(lnc *l);

/* Draws the whole launcher on c (the window's pixels) at scale (pixels per design unit: the display's
   pixel density). The window in design units is c->w / scale by c->h / scale. */
void lnc_draw(lnc *l, canvas *c, float scale);

/* The status pill's words and colour (0xRRGGBB) for a state. */
const char *lnc_state_label(int state);
/* The pill's word for an entry in a state: an add-on's are an import's ("Imported", "Not imported"). */
const char *lnc_entry_state_label(const lv_entry *e, int state);
/* The entry with this id (NULL if none). */
const lv_entry *lnc_find(const lnc *l, const char *id);
/* Is this the generic cartridge (nothing found)? */
bool lnc_is_generic(const lnc *l, const lv_entry *e);
uint32_t lnc_state_color(int state);

/* A demo's header (launcher_demo.c): its project's initials, names and console, in a copy of the
   definition. */
void launcher_demo_header(const char *name, ov_def *def);

/* Shared by launcher_ui.c and launcher_draw.c. */
enum { LNH_PANEL, LNH_CART, LNH_ACTION, LNH_CLOSE, LNH_DD_LIST, LNH_DD_ITEM, LNH_DIALOG, LNH_DIALOG_BUTTON };
int lnc_state(const lnc *l, const lv_entry *e);   /* LV_RECOMPILING while it is the one being built */
void lnc_build_actions(lnc *l);                   /* the buttons for the selected cartridge */
bool lnc_action_enabled(const lnc *l, int i);
/* A dropdown action's choices and the label of its current value. */
int lnc_action_choices(const lnc *l, int i, ov_choice *out, int cap);
void lnc_action_value(const lnc *l, int i, char *out, size_t cap);
void lnc_add_hit(lnc *l, int kind, int a, float x, float y, float w, float h);

#endif
