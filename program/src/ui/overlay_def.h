/* The overlay's definition: what a project writes in program/overlay.json (see docs/OVERLAY.md).
   The header, the players, the about text and the rows of each tab. A row either starts from one of
   the template's built-in rows ("builtin": "window_mode", then any field overrides it) or is written
   in full. No SDL here. */
#ifndef PEN_UI_OVERLAY_DEF_H
#define PEN_UI_OVERLAY_DEF_H

#include <stdbool.h>
#include <stddef.h>

enum { OV_TAB_VIDEO, OV_TAB_AUDIO, OV_TAB_CONTROLS, OV_TAB_GAME, OV_TAB_SAVES, OV_TAB_RECOMPILATION, OV_TAB_SYSTEM,
       OV_TABS };

enum { OVR_TOGGLE, OVR_SEGMENTED, OVR_DROPDOWN, OVR_SLIDER, OVR_BINDING, OVR_ACTION, OVR_INFO, OVR_SEPARATOR,
       OVR_TEXT, OVR_TYPES };

enum { OVS_NORMAL, OVS_PRIMARY, OVS_DANGER };                         /* action button styles */
enum { OVI_TEXT, OVI_STATS, OVI_ABOUT };                              /* info row kinds */

#define OV_MAX_PLAYERS 16
#define OV_LNC_FACTS 6
#define OV_LNC_ACTIONS 4

typedef struct {
    char label[64];
    char value[96];
} ov_choice;

typedef struct {
    int type, tab;
    char id[48];
    char builtin[24];          /* the built-in row it starts from ("window_mode"), "" for the project's own */
    char label[96];
    char sub[192];             /* the grey second line */
    char sub_source[32];       /* or a runtime text for it ("save_folder") */
    char ini[64];              /* the setting's key (per-player rows add "p<N>_") */
    char def[96];              /* its default value */
    char help[256];            /* RecompLauncher's help line */
    bool live;                 /* takes effect at once (else waits for Apply) */
    bool launcher;             /* listed in recomplauncher.json's settings */
    bool advanced;             /* RecompLauncher's "advanced" flag */
    bool per_player;           /* one value per player (the Controls tab) */
    bool danger;               /* the label in red (Quit game) */
    ov_choice *choices;        /* segmented, dropdown, toggle (off, on) */
    int nchoices;
    char source[32];           /* a dropdown's choices (its own choices when the host has none, and
                                  for RecompLauncher), or an info row's text, at runtime */
    float min, max, step;      /* slider; a text row's max is its length in bytes (32 by default) */
    bool ascii;                /* text: printable ASCII only (a game font without the rest) */
    char unit[8];              /* slider read-out suffix ("%") */
    char key_def[64], pad_def[32];   /* binding defaults: "Space" / "W,S,A,D", "south" / "stick_l" */
    bool stick;                /* binding: four keys, a whole stick */
    char action[48], button[48];
    int style;
    bool confirm;
    char confirm_title[96], confirm_body[256], confirm_button[48];
    char text[512];            /* info: the text (OVI_TEXT) */
    int info;
    char vis_key[64], vis_value[96];   /* shown only while setting vis_key equals vis_value */
} ov_row;

typedef struct {
    char initials[4];
    char game[128];
    char title[96];
    bool pauses;
    int max_players;
    bool per_player_prompts;
    char version[128], licences[512], disclaimer[1024];
    /* the launcher section (docs/LAUNCHER.md): the facts a version's details show, and the overlay rows
       (dropdown or segmented) offered next to Play, which share the overlay's settings */
    char lnc_facts[OV_LNC_FACTS][24];
    int lnc_nfacts;
    char lnc_actions[OV_LNC_ACTIONS][48];
    int lnc_nactions;
    char lnc_console[48];      /* the console's name, on the launcher's drawn picture tiles */
    char lnc_title[128];       /* the game's full title on the generic cartridge ("" : header.game) */
    ov_row *rows;              /* in tab order, then the order written */
    int nrows;
    int tab_first[OV_TABS], tab_count[OV_TABS];
} ov_def;

extern const char *const ov_tab_names[OV_TABS];   /* "Video" ... (labels) */
extern const char *const ov_tab_ids[OV_TABS];     /* "video" ... (the JSON keys) */

/* Reads a definition. false with "line N: what" in err. */
bool ov_def_load(ov_def *d, const char *json, size_t len, char *err, size_t cap);
void ov_def_free(ov_def *d);

const ov_row *ov_def_row(const ov_def *d, int tab, int i);   /* the tab's i-th row */
const ov_row *ov_def_find_id(const ov_def *d, const char *id);   /* a row by its id, or NULL */
/* The Window mode row (builtin "window_mode"), whatever key and values the project keeps it under:
   its first choice is windowed, its last full screen. NULL when the project has none. */
const ov_row *ov_def_window_mode(const ov_def *d);
/* The row behind a setting key (per-player keys "p<N>_..." too), or NULL. */
const ov_row *ov_def_find_ini(const ov_def *d, const char *ini, int *player);

/* Writes RecompLauncher's "settings" array for the definition (JSON text, indented by indent
   spaces) into out. Rows with launcher: false, per-player rows, text rows and runtime lists without
   choices of their own are left out. */
bool ov_def_manifest_settings(const ov_def *d, char *out, size_t cap, int indent);

#endif
