/* Maxwell shader code -> GLSL 4.50 for the OpenGL renderer: precompiled NVN programs (those the
   game doesn't compile from GLSL at run time) go through this. */
#ifndef PEN_GPU_MAXWELL_GLSL_H
#define PEN_GPU_MAXWELL_GLSL_H

#include "gpu/maxwell.h"

/* Inputs beyond the code itself: the program's constant pool (c[1]), from glslc's control section. */
typedef struct {
    const uint32_t *const_pool;
    uint32_t const_pool_words;
} mx_extra;

/* Bindings used by the generated GLSL (and by the renderer when it binds resources):
   constant buffer slot s (s >= 3, the game's binding s - 3) of stage t -> uniform block binding
   t * 16 + (s - 3); texture binding i of stage t -> sampler unit t * 16 + i. */
char *mx_to_glsl(const mx_program *p, const mx_extra *x, char *err, size_t cap);

/* Where glslc's control section keeps the code and constant-pool layout. */
typedef struct {
    uint32_t code_size, pool_size, pool_offset, code_offset;
} mx_control;

bool mx_read_control(const uint8_t *control, size_t len, mx_control *out);

#endif
