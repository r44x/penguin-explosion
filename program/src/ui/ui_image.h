/* Pictures as files: 32-bit BMP (BGRA, bottom-up), the launcher's cached game picture
   (<built dir>/<version>/picture.bmp, docs/LAUNCHER.md). The project turns its console's picture
   (an icon, a title-screen frame) into RGBA at prepare time and saves it here; the launcher reads it
   back. No decoders for any other format: a project writes its console's own. No SDL here. */
#ifndef PEN_UI_IMAGE_H
#define PEN_UI_IMAGE_H

#include <stdbool.h>
#include <stdint.h>

/* Reads an uncompressed 24- or 32-bit BMP into RGBA (malloc'd, free it). false when the file is
   missing or not such a BMP, or larger than 4096 x 4096. */
bool ui_image_load_bmp(const char *path, uint8_t **rgba, int *w, int *h);
/* Writes RGBA as a 32-bit BMP: to <path>.tmp first, then renamed, so a half-written picture is
   never taken for a finished one. */
bool ui_image_save_bmp(const char *path, const uint8_t *rgba, int w, int h);

#endif
