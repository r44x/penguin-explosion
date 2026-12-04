/* RomFS: the read-only file system holding a game's data files (and a title's control.nacp). */
#ifndef PEN_NX_ROMFS_H
#define PEN_NX_ROMFS_H

#include "nx/storage.h"

typedef struct {
    storage *s;
    uint8_t *dirs, *files;     /* metadata tables */
    uint64_t dirs_size, files_size, data_off;
} romfs;

bool romfs_open(romfs *r, storage *s);    /* s must outlive r */
void romfs_close(romfs *r);

/* path is "/dir/file"; off is from the start of the RomFS storage. Return false to stop. */
typedef bool (*romfs_cb)(const char *path, uint64_t off, uint64_t size, void *user);
bool romfs_walk(const romfs *r, romfs_cb cb, void *user);   /* false if the tables are damaged or cb stopped */
bool romfs_find(const romfs *r, const char *path, uint64_t *off, uint64_t *size);

#endif
