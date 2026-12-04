/* The in-game menu (F1, or L3+R3 on a gamepad): pages of settings that apply at once (or at the next
   start, where the game only reads them at boot), and Resume / Back to Launcher / Quit.
   Logic and drawing only (no SDL): the game window feeds it inputs, shows its canvas, and carries out
   the actions it returns (rebinding a key, typing the player name, the folder dialogs ...). */
#ifndef PEN_LAUNCHER_OVERLAY_H
#define PEN_LAUNCHER_OVERLAY_H

#include "launcher/ui_canvas.h"

#include <stdbool.h>
#include <stdint.h>

#define OVERLAY_W 680
#define OVERLAY_H 740
#define OVERLAY_KEYS 14       /* keyboard actions: Up Down Left Right A B X Y L R ZL ZR Plus Minus */
#define OVERLAY_LANGUAGES 18  /* nn::settings::Language */

typedef struct {
    /* video, audio */
    bool fullscreen, vsync, smooth;
    int scale;                /* internal resolution: 1 (Original) or 2 (High, 2x) (live) */
    bool improved_fonts;      /* above 1x, the game's font drawn pixel for pixel, not blurred (live) */
    bool sharp_sprites;       /* above 1x, every sprite and background too (the Sprite Filter, live) */
    int frame_rate;           /* frames shown per second: 0 = the game's own, 60, 120, 240 or 360 (in-between frames) */
    int aspect;               /* the picture's shape: OVERLAY_ASPECT_16_9 (the game's), _21_9 or _32_9 (live) */
    int volume;               /* 0..100, in steps of 10 */
    /* controls */
    int button_style;         /* the game's button icons: BUTTONS_SWITCH, _XBOX or _PLAYSTATION (gpu/buttons.h), live */
    int keys[OVERLAY_KEYS];   /* keyboard bindings (the window's key codes) */
    /* game */
    int language;             /* nn::settings::Language, next start */
    bool docked;              /* the console mode, live */
    char player[33];          /* the profile's nickname, next start */
    /* recompiler */
    bool native;              /* use the recompiled code (next start) */
} overlay_settings;

enum { OVERLAY_ASPECT_16_9, OVERLAY_ASPECT_21_9, OVERLAY_ASPECT_32_9, OVERLAY_ASPECTS };
extern const char *const overlay_aspect_names[OVERLAY_ASPECTS];

enum { OV_UP, OV_DOWN, OV_LEFT, OV_RIGHT, OV_OK, OV_BACK, OV_PAGE_PREV, OV_PAGE_NEXT };

/* What overlay_input asks of the caller. */
enum {
    OV_NOTHING, OV_CHANGED, OV_CLOSE, OV_QUIT, OV_LAUNCHER,
    OV_REBIND,          /* wait for a key, then overlay_set_key(o, o->rebinding, key) */
    OV_RESET_KEYS,      /* put the default keys in o->s.keys (OV_CHANGED follows from the caller) */
    OV_EDIT_PLAYER,     /* text entry: overlay_type / overlay_backspace / overlay_end_edit */
    OV_OPEN_SAVES, OV_EXPORT_SAVES, OV_IMPORT_SAVES,
    OV_RECOMPILE_NEXT,  /* recompile before the next start */
};

enum { OV_PAGE_VIDEO, OV_PAGE_AUDIO, OV_PAGE_CONTROLS, OV_PAGE_GAME, OV_PAGE_SAVES, OV_PAGE_RECOMPILE, OV_PAGES };

typedef struct {
    overlay_settings s;
    int page, sel;            /* sel 0..: the page's rows, then the buttons Resume, Back to Launcher, Quit Game */
    int rebinding;            /* the key action waiting for a key, -1 if none */
    bool editing;             /* typing the player name */
    char game[160];           /* the game's name */
    char version[160];        /* id and title ID */
    char save_dir[256];       /* shown on the saves page */
    char recompile[200];      /* the recompiler's state, shown on its page */
    char notice[160];         /* a line of feedback (an export done, a key taken ...) */
    int game_fps, display_hz; /* the game's nominal rate and the display's, for the frame rate row (0 = unknown) */
    uint32_t languages;       /* the languages the game's version declares, a bit per nn::settings::Language (0: all) */
    const char *(*key_name)(int key);   /* the window's name for a key code */
    /* the shortcuts follow the last device used, as in the launcher: the keyboard's, or the
       controller's buttons by their own names (filled by the caller) */
    bool pad_mode;
    char pad_ok[16], pad_back[16], pad_pages[16];   /* "A", "B", "L/R" on a Switch pad; "A", "B", "LB/RB" ... */
    /* drawing state: the page's rows scroll to keep the selected one in view */
    float scroll;             /* how far the list is scrolled, in pixels */
    int scroll_page;          /* the page it belongs to */
    float sel_top, sel_bottom, list_end;   /* where the last drawing put the selected row and the list's end */
} overlay;

void overlay_open(overlay *o, const overlay_settings *s, const char *game, const char *version);
int overlay_input(overlay *o, int input);
/* The key the caller captured for OV_REBIND (a negative key cancels). */
void overlay_set_key(overlay *o, int action, int key);
/* Player name editing (after OV_EDIT_PLAYER). overlay_end_edit returns OV_CHANGED when kept. */
void overlay_type(overlay *o, const char *utf8);
void overlay_backspace(overlay *o);
int overlay_end_edit(overlay *o, bool keep);
void overlay_draw(overlay *o, canvas *c);

/* The language a game with these languages (a bit per nn::settings::Language, 0: all) runs in when
   lang is the setting: lang itself if the game has it, else American English, else its first one.
   The setting is shared by both games and their versions, so it may name one this game lacks. */
int overlay_language_pick(int lang, uint32_t languages);

/* The rows of a page (for tests): how many settings and actions before Resume. */
int overlay_rows(int page);

extern const char *const overlay_key_actions[OVERLAY_KEYS];
extern const char *const overlay_language_names[OVERLAY_LANGUAGES];

#endif
