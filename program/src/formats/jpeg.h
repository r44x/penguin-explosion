/* JPEG decoding (baseline and extended sequential Huffman, 8-bit, greyscale or YCbCr, any
   sampling factors, restart markers), for the games' icons. Written from ITU-T T.81 / JFIF. */
#ifndef PEN_FORMATS_JPEG_H
#define PEN_FORMATS_JPEG_H

#include <stddef.h>
#include <stdint.h>

/* Returns w*h RGBA pixels (malloc'd, alpha 255), or NULL with the reason in err. */
uint8_t *jpeg_decode(const uint8_t *data, size_t size, int *w, int *h, char *err, size_t cap);

#endif
