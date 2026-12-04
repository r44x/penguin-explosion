/* The recompiler, end to end: from the game's loaded modules (code in guest memory, before it ran)
   to one library per module built by penguin-tcc, and loading those libraries so the interpreter
   runs their native code wherever it covers an address. */
#ifndef PEN_RECOMP_RECOMP_H
#define PEN_RECOMP_RECOMP_H

#include "hos/loader.h"

#include <stdbool.h>
#include <stddef.h>

typedef void (*recomp_progress)(const char *what, int done, int total, void *user);

/* Generates and builds every module of img into dir (<dir>/<module>.dll or .so, the generated C
   and the compiler's log in <dir>/<module>/). Must run before the game starts: the analysis reads
   the modules' relocations as the loader left them. */
bool recomp_build(const game_image *img, const char *dir, recomp_progress progress, void *user, char *msg, size_t cap);

/* Loads the modules built for img from dir (those missing or built for other code are skipped)
   and turns the native code on. Returns how many were loaded. */
int recomp_load(const game_image *img, const char *dir);

/* Loads one module library (exporting pen_module_<name>, generated for build_id) and turns the
   native code on (tests, and recomp_load). */
bool recomp_load_file(const char *path, const char *name, const char *build_id);

/* Functions that ran on the interpreter this session (since recomp_load): merged into
   <dir>/hints.txt, which the next recomp_build adds as entries. Returns how many were new. */
int recomp_save_hints(const char *dir);
/* True when hints.txt holds addresses the libraries in dir weren't built with: recompiling would
   cover more of the game. Offered, not forced: those functions run on the interpreter meanwhile. */
bool recomp_hints_pending(const char *dir);
/* How many of hints.txt's addresses the libraries in dir weren't built with. */
size_t recomp_new_hint_count(const char *dir);
/* True when the in-game menu asked for a rebuild before the next start. */
bool recomp_rebuild_requested(const char *dir);
/* Asks for a rebuild before the next start (the in-game menu): recomp_hints_pending reports it
   until recomp_build runs. */
bool recomp_request_rebuild(const char *dir);
/* How many addresses hints.txt holds. */
size_t recomp_hint_count(const char *dir);

/* The recompiled code's folder for a game id: <install folder>/recomp. */
bool recomp_dir_for(const char *id, char *out, size_t cap);

#endif
