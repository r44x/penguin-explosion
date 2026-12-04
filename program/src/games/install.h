/* Installed games: the extracted, update-applied ExeFS and RomFS of one version, kept in
   <built dir>/<game>/<region>-<version>/ (recompiled/prinny1/west-1.0.3/ in the repository layout),
   so the dump and the keys aren't needed again. The folder holds:
     exefs.pfs0     the ExeFS as a PFS0 image (main, rtld, sdk, subsdk*, main.npdm)
     romfs.bin      the RomFS image, update applied
     control.nacp   the game's properties (name, version)
     icon.jpg       the game's icon, if the dump has one
     install.ini    written last: what was installed (its presence means the install finished)
   All of it is the user's own game data: it stays on their machine. */
#ifndef PEN_GAMES_INSTALL_H
#define PEN_GAMES_INSTALL_H

#include "core/fs.h"
#include "games/library.h"
#include "nx/storage.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char id[64];                 /* prinny1-west-1.0.3 */
    char dir[PEN_PATH_MAX];
    char name[0x201];
    char display_version[0x11];
    char format[16];             /* the dump it came from: NSP, XCI, XCI + NSP */
    char build_id[41];
    uint64_t title_id;
    uint32_t version;
} installed_game;

typedef void (*install_progress)(uint64_t done, uint64_t total, void *user);

/* The folder for a game id. */
bool install_dir_for(const char *id, char *out, size_t cap);

/* Copies one combination out of the dump. progress may be NULL; *cancel (may be NULL) stops it. */
bool install_game(library *lib, const lib_game *g, install_progress progress, void *user, volatile bool *cancel,
                  char *msg, size_t cap);

/* Every finished install under the built dir; returns how many were written to out. */
int install_list(installed_game *out, int max);
bool install_find(const char *id, installed_game *out);

/* The installed images, as storages to boot from (callers close them). */
storage *install_exefs(const installed_game *g);
storage *install_romfs(const installed_game *g);
/* The languages its control.nacp declares (a bit per nacp language index), 0 if unknown. */
uint32_t install_languages(const installed_game *g);

#endif
