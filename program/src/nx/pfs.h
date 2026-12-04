/* Partition file systems: PFS0 (NSP files, ExeFS, meta sections) and HFS0 (game card partitions). */
#ifndef PEN_NX_PFS_H
#define PEN_NX_PFS_H

#include "nx/storage.h"

typedef struct {
    char name[256];
    uint64_t offset;   /* from the start of the storage the PFS was read from */
    uint64_t size;
} pfs_entry;

typedef struct {
    int count;
    pfs_entry *entries;
} pfs;

/* Reads a PFS0 or HFS0 header at off. false if neither. */
bool pfs_open(pfs *p, storage *s, uint64_t off);
void pfs_free(pfs *p);
const pfs_entry *pfs_find(const pfs *p, const char *name);
/* A storage over one entry (parent must outlive it). */
storage *pfs_entry_storage(storage *parent, const pfs_entry *e);

#endif
