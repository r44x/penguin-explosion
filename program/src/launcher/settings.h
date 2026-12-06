/* The game's settings in penguin.ini, as the game window reads them at start (the in-game overlay,
   ui/overlay.c with program/overlay.json, edits them in play), and the console languages. */
#ifndef PEN_LAUNCHER_SETTINGS_H
#define PEN_LAUNCHER_SETTINGS_H

#include "core/config.h"

#include <stdbool.h>
#include <stdint.h>

#define SETTINGS_LANGUAGES 18   /* nn::settings::Language */
#define SETTINGS_ASPECTS 3      /* 16:9 (the game's), 21:9, 32:9 */

typedef struct {
    bool fullscreen, vsync, smooth;
    int scale;                /* internal resolution: 1 (Original) or 2 (High) */
    bool improved_fonts;      /* above 1x, the game's font drawn pixel for pixel, not blurred */
    bool sharp_sprites;       /* above 1x, every sprite and background too (the Sprite filter) */
    int frame_rate;           /* frames shown per second: 0 = the game's own, 60, 120, 240 or 360 */
    int aspect;               /* 0 16:9, 1 21:9, 2 32:9 */
    int volume;               /* 0..100 */
    int button_style;         /* the game's button icons: BUTTONS_SWITCH, _XBOX or _PLAYSTATION */
    int language;             /* nn::settings::Language, next start */
    bool docked;              /* the console mode */
    char player[33];          /* the profile's nickname, next start */
    bool native;              /* use the recompiled code (next start) */
} game_settings;

/* The settings from the ini, each checked and defaulted as the overlay defines it. */
void settings_read(const config *c, game_settings *s);

/* 0.1 kept the keyboard bindings as key_up ... key_minus; the overlay keeps them as p1_key_up ...
   Copies the old ones once (an existing p1_key_ wins). Returns true when something changed. */
bool settings_migrate_keys(config *c);

/* The language a game with these languages (a bit per nn::settings::Language, 0: all) runs in when
   lang is the setting: lang itself if the game has it, else American English, else its first one.
   The setting is shared by both games and their versions, so it may name one this game lacks. */
int settings_language_pick(int lang, uint32_t languages);

extern const char *const settings_language_names[SETTINGS_LANGUAGES];
/* The overlay's binding ids, in the order of the game's buttons (platform/input.h). */
extern const char *const settings_action_ids[14];

#endif
