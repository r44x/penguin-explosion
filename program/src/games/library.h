/* The user's dumps: every NSP/XCI found, the titles inside (from their content meta, never their file names)
 * and the playable combinations: a base game, optionally with one of its updates, possibly from different files. */
#ifndef PEN_GAMES_LIBRARY_H
#define PEN_GAMES_LIBRARY_H

#include "core/fs.h"
#include "crypto/keys.h"
#include "games/versions.h"
#include "nx/container.h"
#include "nx/meta.h"
#include "nx/nca.h"

#define LIB_MAX_FILES 64
#define LIB_MAX_METAS 128
#define LIB_MAX_GAMES 64

typedef struct {
    char path[PEN_PATH_MAX];
    bool ok;
    char error[256];
    container c;
    int personalized_tickets;
} lib_file;

typedef struct {
    cnmt meta;
    int file;
} lib_meta;

typedef struct {
    uint64_t app_id;
    int base, patch;               /* lib_meta indices, -1 if none */
    uint32_t version;              /* the patch's version, or the base's */
    const known_title *title;      /* NULL: not a Prinny title */
    const known_build *build;      /* NULL: a version we don't know */
    char build_id[41];             /* main's build ID, "" if it couldn't be read */
    bool build_id_unexpected;      /* differs from the one in the version table */
    char name[0x201];              /* from control.nacp */
    char display_version[0x11];
    uint32_t languages;
    char problem[256];             /* "" when it can be installed */
} lib_game;

typedef struct {
    keys_set *keys;
    int nfiles, nmetas, ngames;
    lib_file files[LIB_MAX_FILES];
    lib_meta metas[LIB_MAX_METAS];
    lib_game games[LIB_MAX_GAMES];
} library;

library *library_new(keys_set *keys);
void library_free(library *lib);
/* A dump file, or a folder (searched with its subfolders). Returns how many dump files were added. */
int library_add_path(library *lib, const char *path);
/* Pairs bases with updates and identifies each combination. Call after adding paths. */
void library_resolve(library *lib);

/* "prinny1-west-1.0.3": stable id for the command line and folder names. */
void library_game_id(const lib_game *g, char *out, size_t cap);
const lib_game *library_find_game(const library *lib, const char *id);

/* A file from the combination's control data (its RomFS: control.nacp, icon_<Language>.dat ...),
   malloc'd into *data. False if it isn't there or can't be read. */
bool library_read_control(library *lib, const lib_game *g, const char *path, uint8_t **data, size_t *size);
/* The game's icon (a JPEG): American English first, then British English, Japanese and the others. */
bool library_read_icon(library *lib, const lib_game *g, uint8_t **data, size_t *size);
/* "NSP", "XCI", or "XCI + NSP" when the update comes from another kind of file. */
void library_game_format(const library *lib, const lib_game *g, char *out, size_t cap);

/* Open NCAs of one combination, to read its ExeFS and RomFS. */
typedef struct {
    nca base, patch;
    bool have_base, have_patch;
    storage *base_raw, *patch_raw;
} game_handle;

bool library_open_game(library *lib, const lib_game *g, game_handle *h, char *msg, size_t cap);
/* The same for another content of the game (CONTENT_HTML, ...: nx/meta.h): the base game's, patched by
 * the update's when the update has one. game_romfs then reads its RomFS. */
bool library_open_content(library *lib, const lib_game *g, int type, game_handle *h, char *msg, size_t cap);
void game_close(game_handle *h);
/* The ExeFS (a PFS0 storage) and the RomFS of the combination. Callers close them. */
storage *game_exefs(game_handle *h, char *msg, size_t cap);
storage *game_romfs(game_handle *h, char *msg, size_t cap);
/* Checks the ExeFS and RomFS against the dump's hash tables (update applied). progress may be NULL. */
bool game_verify(game_handle *h, void (*progress)(const char *what, uint64_t done, uint64_t total, void *user),
                 void *user, char *msg, size_t cap);

#endif
