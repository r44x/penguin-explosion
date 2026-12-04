/* A dump file: NSP (a PFS0 of NCAs and tickets) or XCI (a game card image whose "secure" HFS0 partition
 * holds the NCAs). Either may hold several titles: a base game, its update, a second game (bundle carts). */
#ifndef PEN_NX_CONTAINER_H
#define PEN_NX_CONTAINER_H

#include "nx/pfs.h"

enum { CONTAINER_NSP = 1, CONTAINER_XCI = 2 };

typedef struct {
    int kind;
    storage *file;
    storage *part;      /* the storage the entries' offsets are relative to */
    pfs entries;        /* NCAs, tickets, ... */
} container;

/* True for the extensions worth scanning (.nsp, .xci; .nsz/.xcz are recognised to explain they're compressed). */
bool container_is_candidate(const char *path);
bool container_open(container *c, const char *path, char *msg, size_t cap);
void container_close(container *c);

#endif
