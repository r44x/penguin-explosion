/* VFS3: the games' own archives in the RomFS (data0.vfs ...). Layout, found from the dumps:
     "VFS3", u32 data alignment (0x20), u32 directory count
     directories (20 bytes): u32 name hash, u32 index, s32 parent, s32 first child, s32 first file
     u32 file count
     files (40 bytes): u64 offset (from the data start), u64 stored size, u64 size, u32 name hash,
                       u32 index, u32 storage (0 stored, 3 zstd), u32 directory
     u32 offset of the name table; the data starts at the next aligned offset
     name table: u32 count, then (u32 length, bytes) per file; then the same for the directories */
#ifndef PEN_GAMES_VFS_H
#define PEN_GAMES_VFS_H

#include "nx/storage.h"

typedef struct {
    uint64_t offset, stored, size;
    uint32_t hash, storage, dir;
    char *name;
} vfs_entry;

typedef struct {
    storage *s;
    uint64_t data;
    int ndirs, nfiles;
    char **dir_names;
    vfs_entry *files;
} vfs;

bool vfs_open(vfs *v, storage *s, char *msg, size_t cap);
void vfs_close(vfs *v);
/* The entry's contents (decompressed). Returns a malloc'd buffer, or NULL with a message. */
uint8_t *vfs_read(vfs *v, int index, char *msg, size_t cap);
/* "Shaders/color_tex0.ps" */
void vfs_path(const vfs *v, int index, char *out, size_t cap);

#endif
