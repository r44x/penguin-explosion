#include "gpu/gl.h"

#define PEN_GL_DEFINE(name, ret, params) pfn_##name pen_##name;
PEN_GL_FUNCS(PEN_GL_DEFINE)
#undef PEN_GL_DEFINE

const char *gl_load(gl_proc (*resolve)(const char *name))
{
#define PEN_GL_LOAD(name, ret, params)                           if (!(pen_##name = (pfn_##name)resolve(#name))) return #name;
    PEN_GL_FUNCS(PEN_GL_LOAD)
#undef PEN_GL_LOAD
    return NULL;
}
