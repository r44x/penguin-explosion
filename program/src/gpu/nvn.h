/* NVN, the Switch's graphics API, written here: the game gets every NVN function through
   nvnBootstrapLoader / nvnDeviceGetProcAddress, and each one lands in nvn.c. Command buffers are
   recorded as lists of calls; a backend (the OpenGL renderer, or none when headless) replays them. */
#ifndef PEN_GPU_NVN_H
#define PEN_GPU_NVN_H

#include "hos/hle.h"

/* A recorded property: the setter's core-register arguments r1..r6, then s0..s3 (floats travel
   in VFP registers: the Switch uses the hard-float calling convention). */
#define NVN_CORE_ARGS 6
#define NVN_ARGS (NVN_CORE_ARGS + 4)

typedef struct {
    const char *key;
    uint32_t v[NVN_ARGS];
} nvn_prop;

/* A recorded command: arguments a[i] = argument i+1 (r1.., then the stack), f = s0..s3, and
   snapshots of memory it points to (see nvn.c for each command's layout). */
typedef struct {
    const char *name;   /* without the "nvnCommandBuffer" prefix */
    uint32_t a[8];
    float f[4];
    uint8_t *extra;
    uint32_t extra_len;
} nvn_cmd;

typedef struct {
    nvn_cmd *cmds;
    int n, cap;
} nvn_cmd_list;

/* The guest address of the named NVN function (a thunk). Unwritten ones stop the game with their name. */
uint32_t nvn_proc_address(kernel *k, const char *name);
void nvn_reset(void);

/* Object state (by the object's guest address). */
uint32_t nvn_prop_u32(uint32_t obj, const char *key, uint32_t def, int word);
float nvn_prop_f32(uint32_t obj, const char *key, float def, int which);
bool nvn_has_prop(uint32_t obj, const char *key);
/* A property from a command's snapshot of the objects it bound (object index i). */
uint32_t nvn_snap_u32(const nvn_cmd *c, int obj, const char *key, uint32_t def, int word);
bool nvn_snap_has(const nvn_cmd *c, int obj, const char *key);

/* The backend that replays command lists and shows frames. Calls come from the game's thread
   with the kernel lock held; submit returns when the list has been replayed. */
typedef struct {
    void *self;
    void (*submit)(void *self, const nvn_cmd_list *list);
    void (*present)(void *self, uint32_t texture);
    void (*texture_written)(void *self, uint32_t texture);   /* the CPU wrote texels */
} nvn_backend;

void nvn_set_backend(const nvn_backend *b);

/* GLSL sources captured at glslcCompile, in order; nvnProgramSetShaders takes them. */
void nvn_queue_source(char *glsl);   /* takes ownership */
/* A program's GLSL (NULL if it came precompiled), and which NVN stage bits it was bound to. */
const char *nvn_program_source(uint32_t program);
/* The window's textures (copied when the window was initialised). */
uint32_t nvn_window_texture(uint32_t window, uint32_t index);

/* Texture storage: our NVN keeps texels linear (row after row, layer after layer, level after level). */
typedef struct {
    uint32_t addr, w, h, d, levels, format, bpp, target;
} nvn_tex_info;

bool nvn_texture_info(uint32_t tex, nvn_tex_info *t);
/* The object an NVN structure was copied from (or the address itself). */
uint32_t nvn_resolve(uint32_t addr);
/* A texture or sampler pool entry: word 0 the object, word 1 the texture view (0 if none). */
uint32_t nvn_pool_entry(uint32_t pool, uint32_t id, int word);
/* NVNformat -> bytes per pixel (0 if unknown); and a name for logs. */
uint32_t nvn_format_bpp(uint32_t f);
const char *nvn_format_name(uint32_t f);

#endif
