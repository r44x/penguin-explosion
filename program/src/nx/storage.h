/* A readable byte range: a file, part of another storage, a decrypted NCA section, a patched RomFS...
 * Containers nest (XCI -> HFS0 -> NCA -> section -> RomFS), and each level is a storage over the one below. */
#ifndef PEN_NX_STORAGE_H
#define PEN_NX_STORAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct storage storage;
struct storage {
    uint64_t size;
    bool (*read)(storage *s, uint64_t off, void *buf, size_t n);   /* false on I/O error or past the end */
    void (*close)(storage *s);                                     /* frees s itself */
};

static inline bool storage_read(storage *s, uint64_t off, void *buf, size_t n) { return s->read(s, off, buf, n); }
void storage_close(storage *s);   /* NULL-safe */

/* The whole file. */
storage *storage_open_file(const char *path);
/* [off, off + size) of parent. The parent must outlive it (it is not closed with it). */
storage *storage_sub(storage *parent, uint64_t off, uint64_t size);
/* Reads through view; closing it closes view and then owner (which view reads from). */
storage *storage_chain(storage *view, storage *owner);
/* A buffer the storage takes ownership of (freed on close). */
storage *storage_mem(void *data, uint64_t size);

/* Reads n bytes at off into a new buffer (NULL on failure). */
void *storage_read_alloc(storage *s, uint64_t off, size_t n);
/* Copies [off, off+n) into a file. */
bool storage_save(storage *s, uint64_t off, uint64_t n, const char *path);

static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static inline uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }

#endif
