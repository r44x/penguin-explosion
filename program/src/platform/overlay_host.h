/* The overlay in the game window (SDL3): opens it with F1 or L3+R3, turns keys, gamepad buttons,
   sticks and the mouse into its navigation, switches the prompts to the device used last, waits for
   a binding's input, and answers its questions (display modes, refresh rates, controllers, the save
   folder) with the template's default actions:
     restart / launcher   start the program again (relaunch argv) and quit this one
     quit                 ovh_request() says so; the program quits
     open_saves           the save folder in the file manager
     export_saves         a native save dialog, then an uncompressed .zip of the save folder
     import_saves         a native open dialog (a .zip, or a folder through the import_dir hook);
                          the saves go to saves.bak-<date> first
     reset_recompilation  removes the build stamp, so the next start recompiles
   A project adds its own actions, lists, texts and settings through ovh_project; one that returns
   true from its action hook replaces the default. One overlay per program (the window is one). */
#ifndef PEN_PLATFORM_OVERLAY_HOST_H
#define PEN_PLATFORM_OVERLAY_HOST_H

#include "ui/overlay.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    void *user;
    /* true when the project carried the action out (or replaces the default) */
    bool (*action)(void *user, const char *action, int player);
    /* 1 the project handles it, 0 it doesn't, -1 ask the defaults */
    int (*has_action)(void *user, const char *action);
    int (*list)(void *user, const char *source, int player, ov_choice *out, int cap);   /* -1: not mine */
    bool (*text)(void *user, const char *source, char *out, size_t cap);
    /* a setting took effect (after the window's own: window mode, resolution, V-Sync) */
    void (*apply)(void *user, const char *key, const char *value);
    /* the prompts to show for a controller of this family (UIP_FAMILY_*): a project whose own setting
       picks the game's button pictures shows the same ones here */
    int (*pad_family)(void *user, int family);
    /* Import saves picked a file that isn't a .zip: the folder of saves it belongs to (an older
       project's export), copied in place of the saves. NULL: only .zip files are offered. */
    bool (*import_dir)(void *user, const char *picked, char *dir, size_t cap);
} ovh_project;

typedef struct {
    const char *json;              /* the overlay's definition (program/overlay.json, embedded) */
    size_t json_len;
    const char *ini_path;          /* where the settings are saved */
    const char *save_dir;          /* the game's saves */
    const char *stamp_path;        /* the recompilation's stamp (NULL: no Reset recompilation) */
    const char *const *restart_argv;    /* NULL-terminated; NULL: no Restart */
    const char *const *launcher_argv;   /* NULL: no Back to Launcher (not started from our launcher) */
    ovh_project project;
} ovh_config;

enum { OVH_NONE, OVH_QUIT };

bool ovh_init(const ovh_config *cfg, char *err, size_t cap);
void ovh_shutdown(void);

/* Every SDL event (an SDL_Event *), before the game sees it: true when the overlay used it. */
bool ovh_event(void *sdl_event);
/* Once a frame: the time, held-direction repeats, file dialog results, saving the ini. */
void ovh_tick(void);
bool ovh_is_open(void);
void ovh_open(void);

/* Shows the game's picture (RGBA at its own size, letterboxed by the GPU; NULL: black) with the
   overlay over it, through the window's SDL renderer (platform/overlay_present.c). The overlay keeps
   only its own part of the window, drawn again only when it changed and freed (with the text and
   prompt caches) while it is closed. */
void ovh_present(const uint8_t *game_rgba, int w, int h, bool smooth);

/* The same for a program that draws its frames itself (OpenGL ...): the overlay over a window of
   pw x ph pixels as a dim over the whole window, then an RGBA layer (straight alpha) at x, y, shown
   1:1. changed says the layer's pixels are new since the last call (upload them again). Returns
   false, with nothing to draw, while the overlay is closed: its layer and caches are freed then. */
typedef struct {
    const uint8_t *layer;
    int x, y, w, h;
    uint8_t dim_r, dim_g, dim_b, dim_a;   /* dim_a 0: no dim (the compact layout fills the window) */
    bool changed;
} ovh_layer;
bool ovh_compose(int pw, int ph, ovh_layer *out);

int ovh_request(void);          /* OVH_QUIT once the player chose Quit (or Restart, after relaunching) */
overlay *ovh_overlay(void);
/* What the overlay holds in memory now, in bytes: its layer, the text and prompt caches, its state. */
size_t ovh_memory_bytes(void);
config *ovh_settings(void);     /* the ini the overlay edits */
bool ovh_save(void);            /* writes the ini now */

/* For tests and screenshots without SDL input: the devices offered and the family of a pad. */
int ovh_pad_family_of_type(int sdl_gamepad_type);

#endif
