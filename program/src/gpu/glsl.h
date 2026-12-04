/* The game's GLSL adapted for desktop OpenGL 4.5 (see glsl.c). */
#ifndef PEN_GPU_GLSL_H
#define PEN_GPU_GLSL_H

#include <stdbool.h>

/* Binding points per shader stage: stage s's binding n becomes s * 16 + n. */
#define GLSL_BINDINGS_PER_STAGE 16

/* stage: NVN shader stage (0 vertex, 1 fragment, 2 geometry, 3 tess control, 4 tess evaluation).
   Returns a malloc'd source, or NULL. */
char *glsl_for_opengl(const char *src, int stage);

#endif
