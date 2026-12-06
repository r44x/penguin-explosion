/* What a project plugs into the template's launcher (docs/LAUNCHER.md): the versions it supports
   and their state, how one is recompiled (prepared) and how one is played. The launcher itself, its
   look, navigation, cartridges, Version dropdown, progress and quit confirmation are the template's.
   No SDL here.

   A project writes its provider in launcher_project.c (launcher_project()); the template's lists one
   version that is never found, and launcher_demo.c recreates the design boards with made-up entries. */
#ifndef PEN_LAUNCHER_PROVIDER_H
#define PEN_LAUNCHER_PROVIDER_H

#include "core/fs.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A version's state, as the launcher shows it (status pill colour in brackets). */
enum {
    LV_READY,            /* recompiled: Play (green) */
    LV_NOT_RECOMPILED,   /* found, not recompiled yet (or out of date): Recompile (amber) */
    LV_RECOMPILING,      /* set by the launcher while prepare runs (blue, with a progress bar) */
    LV_CANT_RECOMPILE,   /* found, but something is missing (keys, an update): problem says what (red) */
    LV_NOT_FOUND,        /* no dump of it in the games folder (red) */
    LV_STATES
};

#define LV_MAX_ENTRIES 64

typedef struct {
    char id[48];             /* the version's folder in the built dir, unique: "ulus10500-v1.01" */
    char release[48];        /* versions with the same release key share one cartridge */
    char name[128];          /* the game's name: "Final Fantasy IV: The Complete Collection" */
    char version[32];        /* "1.0.3" */
    char format[32];         /* "XCI", "ISO (PSN)" */
    char region[64];         /* "America, Europe" */
    char product_code[32];   /* from the dump, or the project's table: "ULES-01521", "HAC-P-AY9QA" */
    int order;               /* newer versions of a release are higher: the cartridge shows the newest */
    int state;               /* LV_* */
    bool untested;           /* recognised but never played through: a muted "Untested" line */
    char problem[192];       /* LV_CANT_RECOMPILE / LV_NOT_FOUND: why, in plain words */
    char picture[PEN_PATH_MAX];   /* the cached picture (ui_image.h BMP), "" or missing: a drawn tile */
    int pic_w, pic_h;        /* the console's picture shape (1:1, 144:80, 4:3), for the tile too */
    /* An add-on: not a game but a disc the project imports content from for its games (SBPC's demo
       disc with two extra characters). Its own cartridge after the games, its states read as an
       import's: Not imported (an Import button, which runs prepare), Importing, Imported (no button),
       Can't import, Not found. No Play, no options, no project button, "None" for native code. */
    bool addon;
    char about[192];         /* an add-on: the status line, what it adds and where it stands ("" for the default) */
} lv_entry;

typedef struct {
    void *user;
    /* Every supported version with its state, found or not (a missing one is LV_NOT_FOUND). Runs on a
       worker thread: no UI, no SDL. Returns how many were written to out (at most cap). progress (may
       be NULL) takes 0..1 and what it checks now, in plain words ("Checking <file> (3 of 10)"): the
       launcher shows it under "Looking for games" while the shelf is empty. */
    int (*scan)(void *user, const char *games_dir, void (*progress)(void *ctx, float done, const char *what), void *ctx,
                lv_entry *out, int cap);
    /* Recompiles one version, in the child process "--cli prepare <id>": calls progress (0..1, what it
       does now) as it goes, and writes its stamp last. false with a reason in err. */
    bool (*prepare)(void *user, const lv_entry *e, void (*progress)(void *ctx, float done, const char *what),
                    void *ctx, char *err, size_t cap);
    /* Plays a version ("--play <id>"): the game window. Returns the exit code. */
    int (*play)(void *user, const lv_entry *e);
    /* Optional: a picture that isn't a file (malloc'd RGBA, the launcher frees it); false: the
       entry's picture file, else the drawn tile. The demo's made-up pictures. */
    bool (*picture)(void *user, const lv_entry *e, uint8_t **rgba, int *w, int *h);
    /* Optional: a button of the project's own after the others (NULL or "" for none), and what it does
       (runs on the UI thread: start a worker or a child process for anything slow). Returning true has
       the launcher recompile the version, as its Recompile button does (prepare, with the progress
       bar), for a button such as "Recompile" on a version that is Ready but could be better. */
    const char *(*extra_label)(void *user, const lv_entry *e);
    bool (*extra_action)(void *user, const lv_entry *e);
} launcher_provider;

/* The project's provider (launcher_project.c). */
const launcher_provider *launcher_project(void);
/* The demo provider, made-up entries that recreate the design boards: "switch", "psp", "saturn",
   "recompiling" (NULL when the name is unknown). Its prepare only pretends, slowly. */
const launcher_provider *launcher_demo(const char *name);
/* The provider in use: the demo named by PEN_LAUNCHER_DEMO (a development switch), else the project's. */
const launcher_provider *launcher_provider_active(void);

/* Where a version's picture is cached: <built dir>/<id>/picture.bmp. */
void launcher_picture_path(const char *id, char *out, size_t cap);
/* For prepare: saves the picture (RGBA) the project made from its console's icon, or from a frame
   of the game run headless for a few frames with scripted input. A failure is only logged: the
   launcher then draws its tile, and prepare goes on. */
bool launcher_save_picture(const char *id, const uint8_t *rgba, int w, int h);

#endif
