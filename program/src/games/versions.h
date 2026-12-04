/* The releases Penguin Explosion knows: titles per region family, and builds per version.
 * Only IDs and hashes live here, never game data. */
#ifndef PEN_GAMES_VERSIONS_H
#define PEN_GAMES_VERSIONS_H

#include <stdbool.h>
#include <stdint.h>

enum { GAME_PRINNY1 = 1, GAME_PRINNY2 = 2 };

/* How far a build is meant to be supported (see program/docs/DESIGN.md, "Supported versions"). */
enum {
    BUILD_TARGET = 1,          /* a build we recompile: first release, common updates and the final patch */
    BUILD_UPDATE_RECOMMENDED,  /* detected, but we ask the user to update (can be tried from the CLI) */
    BUILD_UNTESTED,            /* recompiled and played like a target, but never run here (no dump seen): may not work */
};

typedef struct {
    uint64_t title_id;
    int game;
    const char *slug;          /* folder name: prinny1, prinny2 */
    const char *family;        /* "Western" (North America + Europe/Australia, one build) or "Japan" */
    const char *family_id;     /* west, jpn */
    const char *name;          /* short English name */
} known_title;

typedef struct {
    uint64_t title_id;
    uint32_t version;          /* the title version (v196608 ...) */
    const char *display;       /* 1.0.3 */
    const char *build_id;      /* main's GNU build ID (40 hex digits), NULL when not yet seen */
    int support;
} known_build;

const known_title *versions_find_title(uint64_t title_id);
const known_build *versions_find_build(uint64_t title_id, uint32_t version);
const known_build *versions_find_build_id(const char *build_id_hex);
const known_title *versions_title(int index);   /* NULL past the end */
const known_build *versions_build(int index);
const char *versions_game_name(int game);
/* True when a build can be installed, recompiled and played (a target, tested or not). */
bool versions_playable(const known_build *b);
/* The build of an installed or found copy: by title and version, else by build ID; NULL if unknown. */
const known_build *versions_find(uint64_t title_id, uint32_t version, const char *build_id_hex);

#endif
