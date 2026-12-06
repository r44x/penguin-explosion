/* Launcher entry points. */
#ifndef PEN_LAUNCHER_LAUNCHER_H
#define PEN_LAUNCHER_LAUNCHER_H

#include <stdbool.h>
#include <stddef.h>

#include "crypto/keys.h"
#include "nx/storage.h"

#include <stdint.h>

typedef struct {
    unsigned long long steps;   /* 0: no limit */
    bool verbose, trace_svc, trace_ipc;
    bool windowed;              /* false: headless (boot), with a report of where it stopped */
    bool recompile;             /* build the recompiled code (penguin-tcc) instead of running */
    uint32_t languages;         /* the game's control.nacp languages (bit per nacp index), 0 if unknown */
} launcher_play_opts;

/* Runs a game from its ExeFS (PFS0) and RomFS until it stops or its window closes; prints where
   and why it stopped. id names its save folder. Returns 0 when the game exited by itself. */
int launcher_play(storage *exefs, storage *romfs, uint64_t title_id, const char *id, const launcher_play_opts *po);

/* Plays the game RecompLauncher's setup step prepared ("prinny1" or "prinny2"; --play): 3 when it isn't set up. */
int launcher_play_title(const char *which);

/* The launcher window. Returns the process exit code. */
int launcher_gui(void);

/* main() hands over its --data / --portable options, so "Back to Launcher" can start a new
   launcher with the same data folder. */
void launcher_remember_args(bool portable, const char *data_dir);
/* The game was started from our launcher (or a Restart from it): the overlay offers Back to Launcher. */
void launcher_set_from_launcher(bool on);
/* Starts a new launcher process (the game window closes right after). */
bool launcher_spawn_self(void);
/* Runs this program's command line in a child process ("--cli" then args, with the same data
   folder), its output in log_path, and waits. Returns its exit code (-1 if it couldn't start). */
int launcher_run_cli(const char *const *args, int nargs, const char *log_path);

/* The command line the program started with (NULL-terminated): the template launcher starts itself
   again with it (Restart, recompiling in a child process, playing). */
void launcher_remember_argv(int argc, char **argv);
const char *const *launcher_argv(void);
/* Recompiles an installed version (penguin-tcc), as "recompile <id>" does. Returns the exit code. */
int launcher_recompile(const char *id);
/* penguin --cli launcher-shot: a picture of the launcher without a window (launcher_shot.c). */
int launcher_shot(int argc, char **argv);

/* argv here starts after "--cli". Returns the process exit code. */
int launcher_cli(int argc, char **argv);

/* Path of penguin.ini in the data folder. */
const char *launcher_config_path(void);
/* The console language the game starts with (nn::settings::Language, the game_language setting;
   the in-game menu changes it too), and setting it (saved at once). */
int launcher_language(void);
void launcher_set_language(int lang);
/* control.nacp's languages (a bit per nacp index) as a bit per nn::settings::Language; 0 stays 0 (unknown). */
uint32_t launcher_setting_languages(uint32_t nacp_languages);

/* The games folder: --games, else the setting, else Penguin-Explosion/games (or <data>/games outside it). */
void launcher_games_dir(const char *override, char *out, size_t cap);

/* Loads the keys: an explicit file, else the setting, else prod.keys in the games folder or the data folder.
 * Never looks anywhere else. */
bool launcher_load_keys(keys_set *k, const char *explicit_path, const char *games_dir, char *msg, size_t cap);

#endif
