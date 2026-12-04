/* NSO: the Switch's executable format (main, rtld, sdk, subsdk*), segments optionally LZ4-compressed. */
#ifndef PEN_NX_NSO_H
#define PEN_NX_NSO_H

#include "nx/storage.h"

typedef struct {
    uint32_t mem_off, size;
} nso_segment;

typedef struct {
    uint8_t build_id[32];
    nso_segment text, ro, data;
    uint32_t bss_size;
    uint32_t image_size;    /* text..data + bss, page-aligned */
    uint8_t *image;         /* the loaded module (NULL if only the header was read) */
} nso;

/* Reads the header only. */
bool nso_read_header(nso *m, storage *s);
/* Reads, decompresses and checks the segments' hashes when the NSO asks for it. */
bool nso_load(nso *m, storage *s, char *msg, size_t cap);
void nso_free(nso *m);
/* The build ID as hex (the first 20 bytes, the GNU build ID: how builds are told apart). */
void nso_build_id_hex(const nso *m, char out[41]);

/* LZ4 block format. Returns the decompressed size, or -1 if the data is damaged or doesn't fit. */
long lz4_decompress(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap);

#endif
