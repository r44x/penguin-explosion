/* Uncompressed (stored) .zip archives, for exporting and importing saves: a folder in, a folder out.
   Written from the published ZIP format (PKWARE APPNOTE.TXT): local headers, the central directory
   and its end record, CRC-32. Reading takes stored entries only, which is what zip_write_dir makes;
   an archive another tool compressed is refused with a message. */
#ifndef PEN_CORE_ZIP_H
#define PEN_CORE_ZIP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

uint32_t zip_crc32(uint32_t crc, const void *data, size_t len);

/* Writes every file under dir (folders included, paths relative to dir) into a new archive. */
bool zip_write_dir(const char *zip_path, const char *dir, char *err, size_t cap);
/* Extracts an archive into dir (created if needed). Entries that would land outside dir are refused. */
bool zip_extract(const char *zip_path, const char *dir, char *err, size_t cap);

#endif
