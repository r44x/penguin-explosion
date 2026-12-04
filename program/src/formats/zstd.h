/* Zstandard decompression (RFC 8878), written here: the games' VFS3 archives use it. */
#ifndef PEN_FORMATS_ZSTD_H
#define PEN_FORMATS_ZSTD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Decompresses every frame in src into dst. Returns the decompressed size, or -1 on damaged
   input, a size over cap, or a content checksum that doesn't match. */
long zstd_decompress(const uint8_t *src, size_t src_len, uint8_t *dst, size_t cap);

/* XXH64 (the checksum zstd frames carry). */
uint64_t xxh64(const void *data, size_t len, uint64_t seed);

#endif
