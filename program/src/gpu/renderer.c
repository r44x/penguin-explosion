/* The OpenGL 4.5 renderer. The game's thread hands over an NVN command list and waits; the main
   thread (which owns the GL context) replays it. Replaying while the game waits keeps memory in
   the same order the GPU would see it, so no extra synchronisation is needed.

   NVN state values below are inferred from the game's use (see DESIGN.md, "NVN, written here"):
   compare functions NEVER = 1 .. ALWAYS = 8, blend factors in Direct3D order from ZERO = 1 with
   the constant-colour ones at 0x61, faces NONE 0 / FRONT 1 / BACK 2 / BOTH 3. */
#include "gpu/renderer.h"

#include "core/log.h"
#include "core/thread.h"
#include "gpu/buttons.h"
#include "gpu/gl.h"
#include "formats/zstd.h"
#include "gpu/glsl.h"
#include "gpu/nvn.h"
#include "hos/kernel.h"
#include "hos/memory.h"
#include "nx/storage.h"
#include "platform/window.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GL_MIRROR_CLAMP_TO_EDGE 0x8743
#define GL_STENCIL_INDEX8 0x8D48
#define GL_RGB8 0x8051
#define GL_RGB8UI 0x8D7D
#define GL_RGB_INTEGER 0x8D98
#define GL_COLOR_WRITEMASK 0x0C23

#define RING_SIZE (64u << 20)
#define STAGES 5

/* ---- the mailbox between the game's thread and the main thread ---- */

enum { REQ_NONE, REQ_SUBMIT, REQ_PRESENT };

static struct {
    pen_mutex m;
    pen_cond cv;
    int req;
    bool done, closing;
    const nvn_cmd_list *list;
    uint32_t texture;
    pen_mutex *klock;   /* the kernel lock the requester let go (NULL: it kept it, deterministic mode) */
    uint32_t dirty[512];
    int ndirty;
    bool all_dirty;
} mb;
static pen_mutex *service_klock;   /* main thread: the kernel lock it holds while it serves a request */

/* Called by a guest thread inside an NVN call, so with the kernel lock held. It used to keep it
   while the main thread replayed and showed the frame, vsync included: 5-20 ms a frame in which no
   other guest thread could make a call, and the sound mixer's clock (hos/services/audio.c) fell
   behind (heard as crackling at 21:9 and with in-between frames). Now it lets the lock go while it
   waits; the main thread takes it back for the work that reads NVN's objects (replay, present)
   and lets it go for the swap. Never taken while holding mb.m, so the order can't deadlock. */
static void request(int type, const nvn_cmd_list *list, uint32_t texture)
{
    pen_mutex *klock = kernel_host_wait_lock();
    if (klock) pen_mutex_unlock(klock);
    pen_mutex_lock(&mb.m);
    while (mb.req != REQ_NONE && !mb.closing)
        pen_cond_wait(&mb.cv, &mb.m);
    if (!mb.closing) {
        mb.req = type;
        mb.list = list;
        mb.texture = texture;
        mb.klock = klock;
        mb.done = false;
        pen_cond_broadcast(&mb.cv);
        while (!mb.done && !mb.closing)
            pen_cond_wait(&mb.cv, &mb.m);
        mb.req = REQ_NONE;
        pen_cond_broadcast(&mb.cv);
    }
    pen_mutex_unlock(&mb.m);
    if (klock) pen_mutex_lock(klock);
}

static void be_submit(void *self, const nvn_cmd_list *list) { (void)self; request(REQ_SUBMIT, list, 0); }
static void be_present(void *self, uint32_t texture) { (void)self; request(REQ_PRESENT, NULL, texture); }

static void be_texture_written(void *self, uint32_t texture)
{
    (void)self;
    pen_mutex_lock(&mb.m);
    if (mb.ndirty < (int)(sizeof mb.dirty / sizeof *mb.dirty)) mb.dirty[mb.ndirty++] = texture;
    else mb.all_dirty = true;
    pen_mutex_unlock(&mb.m);
}

/* ---- a small map from guest addresses to host objects ---- */

typedef struct {
    uint32_t *keys;
    void **vals;
    uint32_t cap, n;
} amap;

static void *amap_get(const amap *m, uint32_t key)
{
    if (!m->cap) return NULL;
    for (uint32_t i = (key * 2654435761u) & (m->cap - 1);; i = (i + 1) & (m->cap - 1)) {
        if (!m->vals[i]) return NULL;
        if (m->keys[i] == key) return m->vals[i];
    }
}

static void amap_put(amap *m, uint32_t key, void *val)
{
    if ((m->n + 1) * 2 > m->cap) {
        amap old = *m;
        uint32_t cap = old.cap ? old.cap * 2 : 256;
        m->keys = calloc(cap, sizeof *m->keys);
        m->vals = calloc(cap, sizeof *m->vals);
        m->cap = cap;
        m->n = 0;
        for (uint32_t i = 0; i < old.cap; i++)
            if (old.vals[i]) amap_put(m, old.keys[i], old.vals[i]);
        free(old.keys);
        free(old.vals);
    }
    for (uint32_t i = (key * 2654435761u) & (m->cap - 1);; i = (i + 1) & (m->cap - 1)) {
        if (!m->vals[i] || m->keys[i] == key) {
            if (!m->vals[i]) m->n++;
            m->keys[i] = key;
            m->vals[i] = val;
            return;
        }
    }
}

/* ---- formats ---- */

typedef struct {
    GLenum internal, format, type;
    bool integer, depth;
} gl_format;

/* NVNformat 1..48: R, RG, RGB, RGBA groups of 12 (8, 8SN, 8UI, 8I, 16F, 16, 16SN, 16UI, 16I, 32F, 32UI, 32I). */
static bool texture_format(uint32_t f, gl_format *g)
{
    static const GLenum unorm8[4] = {GL_R8, GL_RG8, GL_RGB8, GL_RGBA8};
    static const GLenum uint8[4] = {GL_R8UI, GL_RG8UI, GL_RGB8UI, GL_RGBA8UI};
    static const GLenum f16[4] = {GL_R16F, GL_RG16F, GL_RGB16F, GL_RGBA16F};
    static const GLenum f32[4] = {GL_R32F, GL_RG32F, GL_RGB32F, GL_RGBA32F};
    static const GLenum fmt[4] = {GL_RED, GL_RG, GL_RGB, GL_RGBA};
    static const GLenum ifmt[4] = {GL_RED_INTEGER, GL_RG_INTEGER, GL_RGB_INTEGER, GL_RGBA_INTEGER};
    memset(g, 0, sizeof *g);
    if (f >= 1 && f <= 48) {
        uint32_t c = (f - 1) / 12, v = (f - 1) % 12;
        switch (v) {
        case 0: *g = (gl_format){unorm8[c], fmt[c], GL_UNSIGNED_BYTE, false, false}; return true;
        case 2: *g = (gl_format){uint8[c], ifmt[c], GL_UNSIGNED_BYTE, true, false}; return true;
        case 4: *g = (gl_format){f16[c], fmt[c], GL_HALF_FLOAT, false, false}; return true;
        case 9: *g = (gl_format){f32[c], fmt[c], GL_FLOAT, false, false}; return true;
        default: return false;
        }
    }
    switch (f) {
    case 49: *g = (gl_format){GL_STENCIL_INDEX8, GL_STENCIL, GL_UNSIGNED_BYTE, false, true}; return true;
    case 50: *g = (gl_format){GL_DEPTH_COMPONENT16, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, false, true}; return true;
    case 51: *g = (gl_format){GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, false, true}; return true;
    case 52: *g = (gl_format){GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, false, true}; return true;
    case 53: *g = (gl_format){GL_DEPTH24_STENCIL8, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, false, true}; return true;
    case 54: *g = (gl_format){GL_DEPTH32F_STENCIL8, GL_DEPTH_STENCIL, GL_FLOAT_32_UNSIGNED_INT_24_8_REV, false, true}; return true;
    case 55: case 56: *g = (gl_format){GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_BYTE, false, false}; return true;
    case 57: *g = (gl_format){GL_RGBA4, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, false, false}; return true;
    case 59: *g = (gl_format){GL_RGB5_A1, GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1, false, false}; return true;
    case 60: *g = (gl_format){GL_RGB565, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, false, false}; return true;
    case 61: *g = (gl_format){GL_RGB10_A2, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, false, false}; return true;
    case 63: *g = (gl_format){GL_R11F_G11F_B10F, GL_RGB, GL_UNSIGNED_INT_10F_11F_11F_REV, false, false}; return true;
    default: return false;
    }
}

/* Vertex attribute formats: the same 1..48 grouping. */
static bool vertex_format(uint32_t f, GLint *size, GLenum *type, GLboolean *norm, bool *integer)
{
    static const GLenum types[12] = {GL_UNSIGNED_BYTE, GL_BYTE, GL_UNSIGNED_BYTE, GL_BYTE, GL_HALF_FLOAT, GL_UNSIGNED_SHORT,
                                     GL_SHORT, GL_UNSIGNED_SHORT, GL_SHORT, GL_FLOAT, GL_UNSIGNED_INT, GL_INT};
    static const bool norms[12] = {1, 1, 0, 0, 0, 1, 1, 0, 0, 0, 0, 0};
    static const bool ints[12] = {0, 0, 1, 1, 0, 0, 0, 1, 1, 0, 1, 1};
    uint32_t c, v;
    if (f < 1 || f > 48) return false;
    c = (f - 1) / 12;
    v = (f - 1) % 12;
    *size = (GLint)c + 1;
    *type = types[v];
    *norm = norms[v];
    *integer = ints[v];
    return true;
}

static uint32_t format_warned[2];   /* bit sets for the first 64 formats */

static void warn_format(uint32_t f, const char *what)
{
    if (f < 64 && !(format_warned[f / 32] & (1u << (f % 32)))) {
        format_warned[f / 32] |= 1u << (f % 32);
        LOGW(SUB_GPU, "%s format %u (%s) isn't supported yet", what, f, nvn_format_name(f));
    }
}

/* ---- textures ---- */

typedef struct {
    GLuint tex;
    GLenum target;
    nvn_tex_info info;
    gl_format fmt;
    bool block_linear;  /* packaged texture data: the GPU's tiled layout */
    uint64_t hash;      /* of the guest storage at the last upload */
    unsigned checked;   /* frame of the last change check */
    bool rendered;      /* drawn into by the GPU: its guest copy is stale, never re-upload */
    int scale;          /* render targets: the storage is this many times the game's size (0 = 1) */
    int sheet;          /* holds a sheet in colours: SHEET_FONT or SHEET_OTHER (Sharp Text draws them texel for texel) */
    bool wide;          /* a 16:9 screen target made wide_x times wider (the Aspect Ratio setting) */
    GLuint read_fbo;    /* for presenting */
} gtex;

/* The internal resolution: render targets are drawn this many times larger than the game made them. */
static int res_scale = 1, scale_want = 1;   /* a change is applied between game frames (remake_targets) */

/* The Sharp Text setting (SHARP_OFF, SHARP_TEXT, SHARP_ALL): only at a higher internal resolution. */
static int sharp_mode = SHARP_TEXT;
enum { SHEET_NONE, SHEET_OTHER, SHEET_FONT };

static int tex_scale(const gtex *t) { return t && t->scale > 1 ? t->scale : 1; }

/* The Aspect Ratio setting: the game's 16:9 screen targets drawn this much wider, projections narrowed to match */
static float wide_x = 1.0f, wide_want = 1.0f;   /* a change is applied between game frames (remake_targets) */
static int tex_w(const gtex *t) { return (int)((float)(t->info.w * (uint32_t)tex_scale(t)) * (t->wide ? wide_x : 1.0f) + 0.5f); }

static amap textures, samplers, programs;

/* Maxwell block-linear: 64-byte x 8-row GOBs (swizzled inside), stacked block_height GOBs tall
   into blocks, blocks in rows. Returns the byte offset of (x_bytes, y). */
static uint32_t gob_block_height(uint32_t h)
{
    uint32_t gobs = (h + 7) / 8, bh = 1;
    while (bh < 16 && bh < gobs) bh <<= 1;
    return bh;
}

static uint32_t block_linear_offset(uint32_t xb, uint32_t y, uint32_t width_bytes, uint32_t bh)
{
    uint32_t blocks_per_row = (width_bytes + 63) / 64;
    uint32_t gob_x = xb / 64, gob_y = y / 8, block_y = gob_y / bh, gob_in_block = gob_y % bh;
    uint32_t xi = xb % 64, yi = y % 8;
    uint32_t swz = (xi / 32) * 256 + (yi / 2) * 64 + ((xi % 32) / 16) * 32 + (yi % 2) * 16 + (xi % 16);
    return (block_y * blocks_per_row + gob_x) * (512 * bh) + gob_in_block * 512 + swz;
}

static uint32_t storage_bytes(const gtex *t)
{
    uint32_t wb = t->info.w * t->info.bpp, h = t->target == GL_TEXTURE_1D ? 1 : t->info.h;
    if (t->block_linear) {
        uint32_t bh = gob_block_height(h);
        return ((wb + 63) & ~63u) * ((h + 8 * bh - 1) / (8 * bh) * (8 * bh));
    }
    return wb * h * t->info.d;
}

static void upload_texture(gtex *t)
{
    uint32_t addr = t->info.addr, w = t->info.w, h = t->info.h, d = t->info.d;
    if (t->fmt.depth || t->rendered || !addr) return;
    if (t->block_linear) {   /* level 0 of a 1D/2D texture, untiled on the way */
        uint32_t wb = w * t->info.bpp, hh = t->target == GL_TEXTURE_1D ? 1 : h, bh = gob_block_height(hh);
        uint8_t *lin = malloc((size_t)wb * hh);
        if (!lin || !mem_ok(addr, storage_bytes(t), MEM_R)) { free(lin); return; }
        for (uint32_t y = 0; y < hh; y++)
            for (uint32_t x = 0; x < wb; x++)
                lin[(size_t)y * wb + x] = *(const uint8_t *)mem_ptr(addr + block_linear_offset(x, y, wb, bh));
        pen_glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        if (t->target == GL_TEXTURE_1D) pen_glTextureSubImage1D(t->tex, 0, 0, (GLsizei)w, t->fmt.format, t->fmt.type, lin);
        else pen_glTextureSubImage2D(t->tex, 0, 0, 0, (GLsizei)w, (GLsizei)h, t->fmt.format, t->fmt.type, lin);
        free(lin);
        return;
    }
    pen_glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (uint32_t l = 0; l < t->info.levels; l++) {
        uint32_t lw = w >> l ? w >> l : 1, lh = h >> l ? h >> l : 1;
        uint32_t size = lw * (t->target == GL_TEXTURE_1D ? 1 : lh) * (t->target == GL_TEXTURE_3D || t->target == GL_TEXTURE_2D_ARRAY ? d : 1) * t->info.bpp;
        if (!mem_ok(addr, size, MEM_R)) break;
        if (t->target == GL_TEXTURE_1D)
            pen_glTextureSubImage1D(t->tex, (GLint)l, 0, (GLsizei)lw, t->fmt.format, t->fmt.type, mem_ptr(addr));
        else if (t->target == GL_TEXTURE_2D) {
            /* an 8-bit sheet may hold button prompts: the Button Style redraws them in a copy */
            uint8_t *copy = l == 0 && t->fmt.internal == GL_R8UI && buttons_active() ? malloc(size) : NULL;
            if (copy) {
                memcpy(copy, mem_ptr(addr), size);
                if (!buttons_patch(copy, (int)lw, (int)lh, (int)lw)) {
                    free(copy);
                    copy = NULL;
                }
                if (buttons_take_relearn()) renderer_reload_sheets();
            }
            pen_glTextureSubImage2D(t->tex, (GLint)l, 0, 0, (GLsizei)lw, (GLsizei)lh, t->fmt.format, t->fmt.type, copy ? copy : mem_ptr(addr));
            free(copy);
        }
        else
            pen_glTextureSubImage3D(t->tex, (GLint)l, 0, 0, 0, (GLsizei)lw, (GLsizei)lh, (GLsizei)d, t->fmt.format, t->fmt.type, mem_ptr(addr));
        addr += size;
    }
}

static gtex *texture_get(uint32_t addr)
{
    gtex *t;
    if (!addr) return NULL;
    addr = nvn_resolve(addr);   /* a copy of a texture structure is the same texture */
    if ((t = amap_get(&textures, addr)) != NULL) return t;
    if (!(t = calloc(1, sizeof *t))) return NULL;
    if (!nvn_texture_info(addr, &t->info))
        LOGW(SUB_GPU, "texture 0x%08X has no storage", addr);
    if (!texture_format(t->info.format, &t->fmt)) {
        warn_format(t->info.format, "texture");
        texture_format(37, &t->fmt);
        t->info.bpp = 4;
    }
    /* NVNtextureTarget: 1D 0, 2D 1, 3D 2, 1D array 3, 2D array 4 */
    switch (t->info.target) {
    case 0: t->target = GL_TEXTURE_1D; break;
    case 2: t->target = GL_TEXTURE_3D; break;
    case 4: t->target = GL_TEXTURE_2D_ARRAY; break;
    default: t->target = GL_TEXTURE_2D; break;
    }
    pen_glCreateTextures(t->target, 1, &t->tex);
    if (t->target == GL_TEXTURE_1D)
        pen_glTextureStorage1D(t->tex, (GLsizei)t->info.levels, t->fmt.internal, (GLsizei)t->info.w);
    else if (t->target == GL_TEXTURE_2D)
        pen_glTextureStorage2D(t->tex, (GLsizei)t->info.levels, t->fmt.internal, (GLsizei)t->info.w, (GLsizei)t->info.h);
    else
        pen_glTextureStorage3D(t->tex, (GLsizei)t->info.levels, t->fmt.internal, (GLsizei)t->info.w, (GLsizei)t->info.h, (GLsizei)t->info.d);
    pen_glTextureParameteri(t->tex, GL_TEXTURE_MAX_LEVEL, (GLint)t->info.levels - 1);
    /* Prinny writes its "packaged" textures through nvnTextureWriteTexels, which keeps texels linear,
       so the tiled path is only taken on request until a game copies pre-tiled data itself. */
    t->block_linear = getenv("PEN_TILED_PACKAGED") && nvn_has_prop(nvn_resolve(addr), "PackagedTextureData");
    LOGD(SUB_GPU, "texture 0x%08X: %ux%ux%u %s, %u levels", addr, t->info.w, t->info.h, t->info.d, nvn_format_name(t->info.format),
         t->info.levels);
    upload_texture(t);
    amap_put(&textures, addr, t);
    return t;
}

/* ---- samplers ---- */

static GLenum compare_func(uint32_t v) { return v >= 1 && v <= 8 ? GL_NEVER + (v - 1) : GL_ALWAYS; }

static GLint wrap_mode(uint32_t v)
{
    switch (v) {
    case 1: return GL_REPEAT;
    case 2: case 6: return GL_MIRRORED_REPEAT;
    case 3: case 4: return GL_MIRROR_CLAMP_TO_EDGE;
    case 5: return GL_CLAMP_TO_BORDER;
    default: return GL_CLAMP_TO_EDGE;
    }
}

static GLuint sampler_get(uint32_t addr)
{
    addr = nvn_resolve(addr);
    static const GLint min_filters[6] = {GL_NEAREST, GL_LINEAR, GL_NEAREST_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_NEAREST,
                                         GL_NEAREST_MIPMAP_LINEAR, GL_LINEAR_MIPMAP_LINEAR};
    GLuint *s;
    uint32_t minf, magf;
    if (!addr) return 0;
    if ((s = amap_get(&samplers, addr)) != NULL) return *s;
    if (!(s = malloc(sizeof *s))) return 0;
    pen_glCreateSamplers(1, s);
    minf = nvn_prop_u32(addr, "MinMagFilter", 1, 0);
    magf = nvn_prop_u32(addr, "MinMagFilter", 1, 1);
    pen_glSamplerParameteri(*s, GL_TEXTURE_MIN_FILTER, minf < 6 ? min_filters[minf] : GL_LINEAR);
    pen_glSamplerParameteri(*s, GL_TEXTURE_MAG_FILTER, magf ? GL_LINEAR : GL_NEAREST);
    pen_glSamplerParameteri(*s, GL_TEXTURE_WRAP_S, wrap_mode(nvn_prop_u32(addr, "WrapMode", 7, 0)));
    pen_glSamplerParameteri(*s, GL_TEXTURE_WRAP_T, wrap_mode(nvn_prop_u32(addr, "WrapMode", 7, 1)));
    pen_glSamplerParameteri(*s, GL_TEXTURE_WRAP_R, wrap_mode(nvn_prop_u32(addr, "WrapMode", 7, 2)));
    if (nvn_has_prop(addr, "MaxAnisotropy")) {
        float a = nvn_prop_f32(addr, "MaxAnisotropy", 1.0f, 0);
        pen_glSamplerParameterf(*s, GL_TEXTURE_MAX_ANISOTROPY, a >= 1.0f ? a : 1.0f);
    }
    amap_put(&samplers, addr, s);
    return *s;
}

/* ---- programs ---- */

typedef struct {
    GLuint prog;
    int stage;
    bool failed;
    bool sharp_hook;    /* has the pen_sharp switch (see sharp_sampling) */
    int sharp_val;      /* its value now */
} gprog;

#define SHARP_UNIFORM 120   /* pen_sharp's location */

/* Sharp Text. Prinny's text and sprites are sheets of 8-bit palette indices; the game turns a sheet
   into colours by drawing it through its palette, one quad of the sheet's size, into an RGBA8 target,
   and draws from that. Its sprite shader then filters that target itself: a bicubic of 16 taps one
   native texel apart (textureSize.zw), the PSP original's soft look, which at a higher internal
   resolution blurs the font. Such a shader gets a switch, pen_sharp, set per draw while a font sheet
   is bound: one nearest sample instead, so the font's own pixels come out as they are, only larger.
   NULL when the shader isn't that one. */
static char *sharp_sampling(const char *src)
{
    /* the shader's own uniform textureSize (the sheet's native size, and its inverse) hides the
       built-in; the sheet in colours is a render target, so res_scale times that */
    static const char cond[] = "if (linearTextureFilter)", single[] = "texColor = SampleWithClamp(texCoord);", main_fn[] = "void main()";
    static const char defs[] =
        "layout(location = 120) uniform int pen_sharp;\n"
        "vec4 pen_nearest(vec2 uv)\n"
        "{\n"
        "    uv = clamp(uv, inTexCoordClamp.xy, inTexCoordClamp.zw);\n"
        "    ivec2 n = ivec2(textureSize.xy * float(PEN_RES_SCALE) + 0.5);\n"
        "    return texelFetch(baseTex, clamp(ivec2(floor(uv * vec2(n))), ivec2(0), n - 1), 0);\n"
        "}\n";
    static const char cond_new[] = "if (linearTextureFilter && pen_sharp == 0)";
    static const char single_new[] = "texColor = pen_sharp != 0 ? pen_nearest(texCoord) : SampleWithClamp(texCoord);";
    const char *c = strstr(src, cond), *t = strstr(src, single), *m = strstr(src, main_fn);
    char scale[40], *out, *o;
    size_t sn = (size_t)snprintf(scale, sizeof scale, "#define PEN_RES_SCALE %d", res_scale);
    if (!c || !t || !m || m > c || c > t || !strstr(src, "CubicFilter(") || !strstr(src, "inTexCoordClamp") ||
        !strstr(src, "uniform sampler2D baseTex") || strstr(c + 1, cond) || strstr(t + 1, single))
        return NULL;
    if (!(out = malloc(strlen(src) + sn + 1 + sizeof defs + sizeof cond_new + sizeof single_new))) return NULL;
    o = out;
    memcpy(o, src, (size_t)(m - src));
    o += m - src;
    memcpy(o, scale, sn);
    o += sn;
    *o++ = 10;
    memcpy(o, defs, sizeof defs - 1);
    o += sizeof defs - 1;
    memcpy(o, m, (size_t)(c - m));
    o += c - m;
    memcpy(o, cond_new, sizeof cond_new - 1);
    o += sizeof cond_new - 1;
    c += sizeof cond - 1;
    memcpy(o, c, (size_t)(t - c));
    o += t - c;
    memcpy(o, single_new, sizeof single_new - 1);
    o += sizeof single_new - 1;
    strcpy(o, t + sizeof single - 1);
    return out;
}

static const GLenum stage_types[STAGES] = {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER, GL_GEOMETRY_SHADER, GL_TESS_CONTROL_SHADER,
                                           GL_TESS_EVALUATION_SHADER};
static const GLbitfield stage_bits[STAGES] = {GL_VERTEX_SHADER_BIT, GL_FRAGMENT_SHADER_BIT, GL_GEOMETRY_SHADER_BIT,
                                              GL_TESS_CONTROL_SHADER_BIT, GL_TESS_EVALUATION_SHADER_BIT};

/* At a higher internal resolution a fragment shader still sees gl_FragCoord in the game's pixels
   (screen-space effects divide it by the game's sizes): every use reads pen_FragCoord, defined after
   the #version line. A redeclaration of gl_FragCoord ("vec4 gl_FragCoord") is left alone. */
static char *frag_coord_scaled(const char *src)
{
    static const char name[] = "gl_FragCoord";
    char def[128];
    const char *eol = strchr(src, '\n'), *p;
    size_t n = 0, len = strlen(src), dn;
    char *out, *o;
    if (!eol) return NULL;
    snprintf(def, sizeof def, "#define pen_FragCoord vec4(gl_FragCoord.xy * %.9g, gl_FragCoord.zw)\n", 1.0 / res_scale);
    dn = strlen(def);
    for (p = src; (p = strstr(p, name)) != NULL; p += sizeof name - 1) n++;
    if (!(out = malloc(len + dn + n + 1))) return NULL;   /* "pen_" is one byte longer than "gl_" */
    memcpy(out, src, (size_t)(eol + 1 - src));
    o = out + (eol + 1 - src);
    memcpy(o, def, dn);
    o += dn;
    for (p = eol + 1; *p;) {
        const char *q = strstr(p, name);
        bool decl = q && q - p >= 5 && memcmp(q - 5, "vec4 ", 5) == 0;
        if (!q) q = p + strlen(p);
        memcpy(o, p, (size_t)(q - p));
        o += q - p;
        if (!*q) break;
        if (decl) { memcpy(o, name, sizeof name - 1); o += sizeof name - 1; }
        else { memcpy(o, "pen_FragCoord", 13); o += 13; }
        p = q + sizeof name - 1;
    }
    *o = 0;
    return out;
}

static gprog *program_get(uint32_t addr, int stage)
{
    gprog *p = amap_get(&programs, addr);
    const char *src;
    if (p && p->stage == stage) return p;
    if (!p) {
        if (!(p = calloc(1, sizeof *p))) return NULL;
        amap_put(&programs, addr, p);
    } else if (p->prog) {
        pen_glDeleteProgram(p->prog);
    }
    p->stage = stage;
    p->prog = 0;
    p->failed = true;
    if (!(src = nvn_program_source(addr))) {
        LOGW(SUB_GPU, "program 0x%08X (stage %d) has no GLSL source (precompiled): its draws are skipped", addr, stage);
        return p;
    }
    {
        /* the translator's output is already in OpenGL's terms; the game's own GLSL gets rewritten */
        char *gl = strstr(src, "// translated from Maxwell code") ? malloc(strlen(src) + 1) : glsl_for_opengl(src, stage);
        if (gl && strstr(src, "// translated from Maxwell code")) strcpy(gl, src);
        GLint ok = 0;
        const GLchar *strings[1];
        if (!gl) return p;
        if (stage == 1 && getenv("PEN_DEBUG_SOLID")) {   /* development: every pixel magenta */
            static const char solid[] = "#version 450\nlayout(location = 0) out vec4 o;\nvoid main() { o = vec4(1.0, 0.0, 1.0, 1.0); }\n";
            free(gl);
            gl = malloc(sizeof solid);
            if (!gl) return p;
            memcpy(gl, solid, sizeof solid);
        }
        if (stage == 0 && getenv("PEN_DEBUG_FULLSCREEN")) {   /* development: one triangle over everything */
            static const char full[] = "#version 450\nout gl_PerVertex { vec4 gl_Position; };\n"
                                       "void main() { gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.5, 1.0); }\n";
            free(gl);
            gl = malloc(sizeof full);
            if (!gl) return p;
            memcpy(gl, full, sizeof full);
        }
        if (getenv("PEN_DRAW_SHOTS")) {   /* development: the GLSL given to OpenGL, next to the draw snapshots */
            char path[512];
            FILE *f;
            snprintf(path, sizeof path, "%s/prog_%08X_%d.glsl", getenv("PEN_DRAW_SHOTS"), addr, stage);
            if ((f = fopen(path, "wb")) != NULL) { fputs(gl, f); fclose(f); }
        }
        if (stage == 1 && res_scale > 1) {   /* the switch is set per draw, so Sharp Text can change in play */
            char *patched = sharp_sampling(gl);
            if (patched) { free(gl); gl = patched; }
        }
        if (stage == 1 && res_scale > 1 && strstr(gl, "gl_FragCoord")) {
            char *scaled = frag_coord_scaled(gl);
            if (scaled) { free(gl); gl = scaled; }
        }
        strings[0] = gl;
        p->prog = pen_glCreateShaderProgramv(stage_types[stage], 1, strings);
        pen_glGetProgramiv(p->prog, GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[2048] = "";
            pen_glGetProgramInfoLog(p->prog, sizeof log, NULL, log);
            LOGW(SUB_GPU, "program 0x%08X (stage %d) doesn't compile for OpenGL: %s", addr, stage, log);
        } else {
            p->failed = false;
            p->sharp_hook = strstr(gl, "pen_sharp") != NULL;
            p->sharp_val = 0;
            LOGD(SUB_GPU, "program 0x%08X: stage %d compiled", addr, stage);
        }
        free(gl);
    }
    return p;
}


/* ---- in-between frames (the Frame Rate setting) ----
   The game keeps its own pace; between two of its frames the renderer shows frames of its own.
   Each game frame is recorded as it's replayed: copies of its command lists, every byte uploaded
   from guest memory (in order), and for each draw the uniform buffers bound to it. An in-between
   frame replays the same lists from that record, with each draw's uniform buffers blended toward the
   matching draw of the previous frame. Prinny places its meshes and camera through uniform matrices,
   so that moves everything; vertex data (sprite texture coordinates) is never blended. */

typedef struct { uint32_t addr, size; size_t off; } rec_upload;
typedef struct { uint32_t slot, size; size_t off; } rec_ubo;
typedef struct { uint64_t exact, loose; int ubo_first, nubo; } rec_draw;

typedef struct {
    nvn_cmd_list *lists;
    int nlists, caplists;
    rec_upload *up;
    int nup, capup;
    rec_draw *draws;
    int ndraws, capdraws;
    rec_ubo *ubos;
    int nubos, capubos;
    uint8_t *blob;
    size_t len, cap;
    bool valid, broken;   /* a whole frame recorded / something didn't fit */
} frame_rec;

#define REC_MAX_BYTES (96u << 20)
#define MAX_MIDS 5   /* 360 fps from a 60 fps game */

typedef struct { GLuint tex, fbo; int w, h; } image;

/* Frames are now shown between the game's commands (an in-between or held frame comes due in the
   middle of the next game frame): what showing one changes is put back as the game had it. */
typedef struct { GLboolean scissor, mask[4]; } gl_kept;

static void keep_state(gl_kept *k)
{
    k->scissor = pen_glIsEnabled(GL_SCISSOR_TEST);
    pen_glGetBooleani_v(GL_COLOR_WRITEMASK, 0, k->mask);
}

static void restore_state(const gl_kept *k)
{
    if (k->scissor) pen_glEnable(GL_SCISSOR_TEST); else pen_glDisable(GL_SCISSOR_TEST);
    pen_glColorMaski(0, k->mask[0], k->mask[1], k->mask[2], k->mask[3]);
}

static frame_rec recs[2];
static int rec_cur;                  /* recs[rec_cur] is being recorded; the other is the frame before */
static unsigned rec_serial;          /* changes with rec_cur */
static int target_fps;               /* the Frame Rate setting: 0 = the game's own */
static bool mid_pass;                /* replaying an in-between frame from the record */
static float mid_f;                  /* how far from the previous frame (0..1) */
static int mid_up;                   /* the next recorded upload to serve */
static uint64_t frame_ns = 16666667; /* the game's frame time, measured */
static uint64_t last_present_ns;
static int display_hz;
static image held, mids[MAX_MIDS];   /* the real frame, the in-between ones */
static struct { const image *im; uint64_t due; } queue[MAX_MIDS + 1];
static int nqueue;
static const image *last_image;      /* what's on screen, for redraws */
static uint32_t last_texture;        /* the game's newest frame (renderer_refresh draws it again) */
static struct { unsigned exact, loose, none, blended, rejected; uint64_t replay_ns, swap_ns, real_ns, wrap_ns; unsigned wraps; uint64_t uploaded; } istats;

static bool rec_grow(void **p, int *cap, int need, size_t size)
{
    void *n;
    int c = *cap ? *cap : 64;
    if (need <= *cap) return true;
    while (c < need) c *= 2;
    if (!(n = realloc(*p, (size_t)c * size))) return false;
    *p = n;
    *cap = c;
    return true;
}

static size_t rec_bytes(frame_rec *r, const void *src, size_t n)
{
    size_t off = r->len;
    if (r->len + n > REC_MAX_BYTES) { r->broken = true; return 0; }
    if (r->len + n > r->cap) {
        size_t c = r->cap ? r->cap : (1u << 20);
        uint8_t *b;
        while (c < r->len + n) c *= 2;
        if (!(b = realloc(r->blob, c))) { r->broken = true; return 0; }
        r->blob = b;
        r->cap = c;
    }
    if (src) memcpy(r->blob + off, src, n);
    else memset(r->blob + off, 0, n);
    r->len += n;
    return off;
}

static void rec_clear(frame_rec *r)
{
    for (int i = 0; i < r->nlists; i++) {
        for (int k = 0; k < r->lists[i].n; k++) free(r->lists[i].cmds[k].extra);
        free(r->lists[i].cmds);
    }
    r->nlists = r->nup = r->ndraws = r->nubos = 0;
    r->len = 0;
    r->valid = r->broken = false;
}

static void rec_free(frame_rec *r)
{
    rec_clear(r);
    free(r->lists); free(r->up); free(r->draws); free(r->ubos); free(r->blob);
    memset(r, 0, sizeof *r);
}

/* Every game frame is recorded, at any Frame Rate: in-between frames blend from the record, and a
   setting changed while the menu has the game paused redraws its last frame from it (renderer_refresh). */
static bool recording(void) { return !mid_pass; }

/* A copy of a list as replayed (the game reuses its command memory). */
static void rec_list(const nvn_cmd_list *l)
{
    frame_rec *r = &recs[rec_cur];
    nvn_cmd_list *c;
    if (r->broken) return;
    if (!rec_grow((void **)&r->lists, &r->caplists, r->nlists + 1, sizeof *r->lists)) { r->broken = true; return; }
    c = &r->lists[r->nlists];
    memset(c, 0, sizeof *c);
    if (l->n && !(c->cmds = malloc((size_t)l->n * sizeof *c->cmds))) { r->broken = true; return; }
    r->nlists++;
    for (int i = 0; i < l->n; i++) {
        c->cmds[i] = l->cmds[i];
        c->cmds[i].extra = NULL;
        if (l->cmds[i].extra && l->cmds[i].extra_len) {
            if (!(c->cmds[i].extra = malloc(l->cmds[i].extra_len))) { r->broken = true; c->n = i; return; }
            memcpy(c->cmds[i].extra, l->cmds[i].extra, l->cmds[i].extra_len);
        }
        c->n = i + 1;
    }
    c->cap = c->n;
}

/* A small map from 64-bit keys to draw numbers, for matching draws between frames. */
typedef struct { uint64_t *keys; int *vals; uint32_t cap; } dmap;

static void dmap_reset(dmap *m, int n)
{
    uint32_t c = 64;
    while (c < (uint32_t)n * 2) c *= 2;
    if (c > m->cap) {
        free(m->keys); free(m->vals);
        m->keys = malloc(c * sizeof *m->keys);
        m->vals = malloc(c * sizeof *m->vals);
        m->cap = m->keys && m->vals ? c : 0;
    }
    if (m->cap) memset(m->vals, 0xFF, m->cap * sizeof *m->vals);
}

static uint64_t mix64(uint64_t h)
{
    h ^= h >> 33; h *= 0xFF51AFD7ED558CCDull; h ^= h >> 33; h *= 0xC4CEB9FE1A85EC53ull; h ^= h >> 33;
    return h;
}

/* -1 when absent; with put >= 0, adds (key -> put) unless present, and returns the old value */
static int dmap_find(dmap *m, uint64_t key, int put)
{
    if (!m->cap) return -1;
    for (uint32_t i = (uint32_t)mix64(key) & (m->cap - 1);; i = (i + 1) & (m->cap - 1)) {
        if (m->vals[i] < 0) {
            if (put >= 0) { m->keys[i] = key; m->vals[i] = put; }
            return -1;
        }
        if (m->keys[i] == key) return m->vals[i];
    }
}

/* the n-th draw with the same signature: the key a draw is matched by */
static uint64_t occurrence(dmap *count, uint64_t sig)
{
    int n = dmap_find(count, sig, 0);
    if (n >= 0) {   /* bump the count in place */
        for (uint32_t i = (uint32_t)mix64(sig) & (count->cap - 1);; i = (i + 1) & (count->cap - 1))
            if (count->keys[i] == sig) { count->vals[i] = n + 1; break; }
    }
    return mix64(sig ^ ((uint64_t)(n + 1) * 0x9E3779B97F4A7C15ull));
}

static dmap prev_exact, prev_loose, cnt_exact, cnt_loose;

static void match_prepare(void)
{
    const frame_rec *p = &recs[rec_cur ^ 1];
    dmap_reset(&prev_exact, p->ndraws);
    dmap_reset(&prev_loose, p->ndraws);
    dmap_reset(&cnt_exact, p->ndraws);
    dmap_reset(&cnt_loose, p->ndraws);
    for (int i = 0; i < p->ndraws; i++) {
        dmap_find(&prev_exact, occurrence(&cnt_exact, p->draws[i].exact), i);
        dmap_find(&prev_loose, occurrence(&cnt_loose, p->draws[i].loose), i);
    }
}

static uint64_t hash_words(const uint32_t *w, int n)
{
    uint64_t h = 0x84222325CBF29CE4ull;
    for (int i = 0; i < n; i++) h = mix64(h ^ w[i]) + (uint64_t)i;
    return h;
}

/* A uniform block blended between two frames: only words that are ordinary floats in both
   (integers and flags stored in the block stay as they are now). False when the two are too far
   apart to be the same thing moving (a different object, a camera cut). */
static bool blend_block(uint8_t *out, const uint8_t *prev, const uint8_t *cur, uint32_t size, float f)
{
    for (uint32_t i = 0; i + 4 <= size; i += 4) {
        uint32_t ua, ub;
        float a, b, m;
        memcpy(&ua, prev + i, 4);
        memcpy(&ub, cur + i, 4);
        if (ua == ub) continue;
        if (((ua >> 23) & 0xFF) == 0 || ((ua >> 23) & 0xFF) == 0xFF || ((ub >> 23) & 0xFF) == 0 || ((ub >> 23) & 0xFF) == 0xFF) continue;
        memcpy(&a, &ua, 4);
        memcpy(&b, &ub, 4);
        m = fabsf(a) > fabsf(b) ? fabsf(a) : fabsf(b);
        if (fabsf(a - b) > 64.0f + 0.05f * m) return false;
    }
    for (uint32_t i = 0; i + 4 <= size; i += 4) {
        uint32_t ua, ub;
        float a, b, v;
        memcpy(&ua, prev + i, 4);
        memcpy(&ub, cur + i, 4);
        if (ua == ub || ((ua >> 23) & 0xFF) == 0 || ((ua >> 23) & 0xFF) == 0xFF || ((ub >> 23) & 0xFF) == 0 || ((ub >> 23) & 0xFF) == 0xFF) {
            memcpy(out + i, &ub, 4);   /* (out is write-only memory: never read) */
            continue;
        }
        memcpy(&a, &ua, 4);
        memcpy(&b, &ub, 4);
        v = a + (b - a) * f;
        memcpy(out + i, &v, 4);
    }
    memcpy(out + (size & ~3u), cur + (size & ~3u), size & 3u);
    return true;
}

/* ---- the streaming buffer: vertex, index and uniform data copied from guest memory ---- */

static GLuint ring;
static uint8_t *ring_ptr;      /* write-only: mapped memory is uncached, reading it back is very slow */
static uint32_t ring_off;
static const uint8_t *ring_src;   /* where the last upload came from (guest memory or the record; NULL: zeros) */
static size_t ring_rec;           /* and its place in the frame record (NO_REC: none) */
#define NO_REC ((size_t)-1)

/* The ring is used in four quarters, each with a fence. It used to wait for the GPU to finish
   everything (glFinish) each time it wrapped: 3 times a second at 21:9 with in-between frames, a
   3-4 ms stall each (2026-12-09). Now, entering a quarter waits only for the fence set when the
   quarter two after it was entered a lap ago, by which time every draw that read it had been issued
   (one draw's data never spans more than two quarters); that work is long done, so it rarely waits. */
#define RING_QUARTERS 4
#define RING_QUARTER (RING_SIZE / RING_QUARTERS)
static GLsync ring_fence[RING_QUARTERS];
static int ring_quarter = -1;   /* the quarter written last */

static void ring_enter(int q)
{
    int behind = (q + 2) % RING_QUARTERS;
    if (ring_fence[q]) {
        uint64_t t0 = pen_now_ns();
        while (pen_glClientWaitSync(ring_fence[q], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000u) == GL_TIMEOUT_EXPIRED) {}
        pen_glDeleteSync(ring_fence[q]);
        ring_fence[q] = NULL;
        istats.wrap_ns += pen_now_ns() - t0;
    }
    if (ring_fence[behind]) pen_glDeleteSync(ring_fence[behind]);
    ring_fence[behind] = pen_glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    ring_quarter = q;
}

/* Where the next size bytes go (aligned), waiting for the GPU only if it may still read them. */
static uint32_t ring_place(uint32_t size, uint32_t align)
{
    uint32_t off = (ring_off + align - 1) & ~(align - 1);
    int first, last;
    if (off + size > RING_SIZE) {
        off = 0;
        istats.wraps++;
    }
    first = (int)(off / RING_QUARTER);
    last = (int)((off + (size ? size - 1 : 0)) / RING_QUARTER);
    for (int q = first; q <= last; q++)
        if (q != ring_quarter) ring_enter(q);
    return off;
}

static uint32_t ring_upload(uint32_t addr, uint32_t size, uint32_t align)
{
    uint32_t off;
    if (size > RING_SIZE) size = RING_SIZE;
    off = ring_place(size, align);
    ring_src = NULL;
    ring_rec = NO_REC;
    if (mid_pass && mid_up < recs[rec_cur].nup && recs[rec_cur].up[mid_up].addr == addr && recs[rec_cur].up[mid_up].size == size) {
        ring_rec = recs[rec_cur].up[mid_up].off;   /* as the game frame had it */
        ring_src = recs[rec_cur].blob + ring_rec;
    } else if (size && mem_ok(addr, size, MEM_R)) {
        ring_src = mem_ptr(addr);
    }
    if (ring_src) memcpy(ring_ptr + off, ring_src, size);
    else if (size) memset(ring_ptr + off, 0, size);
    istats.uploaded += size;
    if (mid_pass) mid_up++;
    else if (recording()) {
        frame_rec *r = &recs[rec_cur];
        if (!r->broken && rec_grow((void **)&r->up, &r->capup, r->nup + 1, sizeof *r->up)) {
            r->up[r->nup].addr = addr;
            r->up[r->nup].size = size;
            r->up[r->nup].off = ring_rec = rec_bytes(r, ring_src, size);
            if (r->broken) ring_rec = NO_REC;
            r->nup++;
        } else {
            r->broken = true;
        }
    }
    ring_off = off + size;
    return off;
}

/* Space in the ring for data written here. */
static uint32_t ring_alloc(uint32_t size, uint32_t align)
{
    uint32_t off = ring_place(size, align);
    ring_off = off + size;
    return off;
}

/* ---- replay state ---- */

typedef struct {
    uint32_t format, offset, stream;
} vattr;

static struct {
    GLuint vao, pipeline;
    uint32_t texture_pool, sampler_pool;
    uint32_t stage_program[STAGES];
    vattr attr[16];
    int nattr;
    uint32_t stream_stride[16];
    uint32_t vbuf_addr[16], vbuf_size[16];
    bool restart;
    uint32_t restart_index;
    GLuint fbo;
    int scale;              /* of the bound render targets */
    float wx;               /* their extra width (the Aspect Ratio setting) */
    uint32_t colors[8], depth; /* the bound targets, as the game set them */
    int ncolors;
    float viewport[4];      /* as the game set them, before scaling */
    int32_t scissor[4];
    bool warned_missing;
} st;

/* The game's viewport and scissor, in the bound targets' pixels. */
static void apply_viewport(void)
{
    float s = (float)(st.scale > 1 ? st.scale : 1), x = st.wx > 1.0f ? s * st.wx : s;
    pen_glViewportIndexedf(0, st.viewport[0] * x, st.viewport[1] * s, st.viewport[2] * x, st.viewport[3] * s);
}

static void apply_scissor(void)
{
    int32_t s = st.scale > 1 ? st.scale : 1, w = st.scissor[2] > 16384 ? 16384 : st.scissor[2], h = st.scissor[3] > 16384 ? 16384 : st.scissor[3];
    float x = st.wx > 1.0f ? st.wx : 1.0f;
    pen_glScissorIndexed(0, (GLint)((float)(st.scissor[0] * s) * x), st.scissor[1] * s, (GLsizei)((float)(w * s) * x + 0.5f), h * s);
}

/* A texture the GPU draws into. At a higher internal resolution its storage is made res_scale times
   larger, once, before it's first attached: its guest copy is never read back, so only the renderer
   sees the difference (viewports, scissors and gl_FragCoord are scaled to match). */
static void make_target(gtex *t)
{
    t->rendered = true;
    if (t->scale) return;
    t->scale = 1;
    t->wide = wide_x > 1.0f && t->target == GL_TEXTURE_2D && t->info.w >= 1280 && t->info.w * 9 == t->info.h * 16;
    if ((res_scale == 1 && !t->wide) || t->target != GL_TEXTURE_2D) return;
    pen_glDeleteTextures(1, &t->tex);
    if (t->read_fbo) {
        pen_glDeleteFramebuffers(1, &t->read_fbo);
        t->read_fbo = 0;
    }
    pen_glCreateTextures(GL_TEXTURE_2D, 1, &t->tex);
    t->scale = res_scale;
    pen_glTextureStorage2D(t->tex, (GLsizei)t->info.levels, t->fmt.internal, (GLsizei)tex_w(t),
                           (GLsizei)(t->info.h * (uint32_t)res_scale));
    pen_glTextureParameteri(t->tex, GL_TEXTURE_MAX_LEVEL, (GLint)t->info.levels - 1);
}

static GLuint fbo_for(const uint32_t *colors, int n, uint32_t depth);

/* The game's targets (st.colors, st.depth) as the draw framebuffer; the viewport and scissor follow their scale. */
static void bind_targets(void)
{
    gtex *t0 = texture_get(st.colors[0] ? st.colors[0] : st.depth);
    int s;
    float wx;
    st.fbo = fbo_for(st.colors, st.ncolors, st.depth);   /* first: a target's first use makes it larger (make_target) */
    s = tex_scale(t0);
    wx = t0 && t0->wide ? wide_x : 1.0f;
    if (s != st.scale || wx != st.wx) {
        st.scale = s;
        st.wx = wx;
        apply_viewport();
        apply_scissor();
    }
}

/* diagnostics: what the last frames did */
static struct {
    unsigned draws, no_program, bad_program, no_vertex;
    const char *command;
    bool trace_frame;       /* log this frame's targets and draws */
    uint32_t target, busiest, busiest_last;   /* the colour target with the most draws (screenshots) */
    unsigned target_draws, busiest_draws;
    unsigned trace_draws;
    unsigned frame;
} stats;

typedef struct {
    uint32_t colors[8], depth;
    int n;
    GLuint fbo;
} fbo_entry;

static fbo_entry fbos[64];
static int nfbos;

static GLuint fbo_for(const uint32_t *colors, int n, uint32_t depth)
{
    fbo_entry *e;
    GLenum bufs[8];
    for (int i = 0; i < nfbos; i++)
        if (fbos[i].n == n && fbos[i].depth == depth && memcmp(fbos[i].colors, colors, (size_t)n * 4) == 0)
            return fbos[i].fbo;
    e = &fbos[nfbos < 64 ? nfbos++ : 63];
    if (nfbos == 64 && e->fbo) pen_glDeleteFramebuffers(1, &e->fbo);
    memset(e, 0, sizeof *e);
    memcpy(e->colors, colors, (size_t)n * 4);
    e->n = n;
    e->depth = depth;
    pen_glCreateFramebuffers(1, &e->fbo);
    for (int i = 0; i < n; i++) {
        gtex *t = texture_get(colors[i]);
        bufs[i] = t ? GL_COLOR_ATTACHMENT0 + (GLenum)i : GL_NONE;
        if (t) {
            make_target(t);
            pen_glNamedFramebufferTexture(e->fbo, GL_COLOR_ATTACHMENT0 + (GLenum)i, t->tex, 0);
        }
    }
    pen_glNamedFramebufferDrawBuffers(e->fbo, n, bufs);
    if (depth) {
        gtex *t = texture_get(depth);
        if (t) {
            make_target(t);
            pen_glNamedFramebufferTexture(e->fbo, t->fmt.format == GL_DEPTH_STENCIL ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT, t->tex, 0);
        }
    }
    if (pen_glCheckNamedFramebufferStatus(e->fbo, GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        LOGW(SUB_GPU, "render targets (%d colours, depth 0x%08X) aren't a complete framebuffer", n, depth);
    return e->fbo;
}

static GLenum blend_factor(uint32_t v)
{
    static const GLenum d3d[12] = {GL_ZERO, GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA,
                                   GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_DST_COLOR,
                                   GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA_SATURATE};
    if (v >= 1 && v <= 11) return d3d[v];
    switch (v) {
    case 0x61: return GL_CONSTANT_COLOR;
    case 0x62: return GL_ONE_MINUS_CONSTANT_COLOR;
    case 0x63: return GL_CONSTANT_ALPHA;
    case 0x64: return GL_ONE_MINUS_CONSTANT_ALPHA;
    default: return GL_ONE;
    }
}

static GLenum blend_equation(uint32_t v)
{
    static const GLenum eq[6] = {GL_FUNC_ADD, GL_FUNC_ADD, GL_FUNC_SUBTRACT, GL_FUNC_REVERSE_SUBTRACT, GL_MIN, GL_MAX};
    return v < 6 ? eq[v] : GL_FUNC_ADD;
}

static GLenum stencil_op(uint32_t v)
{
    static const GLenum ops[9] = {GL_KEEP, GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR, GL_DECR, GL_INVERT, GL_INCR_WRAP, GL_DECR_WRAP};
    return v < 9 ? ops[v] : GL_KEEP;
}

static GLenum face(uint32_t v) { return v == 1 ? GL_FRONT : v == 2 ? GL_BACK : GL_FRONT_AND_BACK; }

static uint32_t pool_entry(uint32_t pool, uint32_t id, int word) { return nvn_pool_entry(pool, id, word); }

static unsigned frame_number;
static gtex *unit_texture[STAGES * GLSL_BINDINGS_PER_STAGE];   /* what each texture unit holds */

/* The game may rewrite a texture's storage with plain CPU writes (loading data, packaged textures):
   check its contents once per frame before use, and upload again when they changed. */
static void refresh_texture(gtex *t)
{
    uint32_t n;
    uint64_t hsh;
    if (!t || mid_pass || t->rendered || t->fmt.depth || t->checked == frame_number || !t->info.addr) return;
    t->checked = frame_number;
    n = storage_bytes(t);
    if (!n || !mem_ok(t->info.addr, n, MEM_R)) return;
    hsh = xxh64(mem_ptr(t->info.addr), n, 0);
    if (hsh != t->hash) {
        t->hash = hsh;
        upload_texture(t);
        {   /* development: PEN_DUMP_TEXTURES=<folder> writes each texture's guest storage once it has data */
            const char *dir = getenv("PEN_DUMP_TEXTURES");
            const char *max = getenv("PEN_DUMP_TEXTURES_MAX");   /* how many (40 by default) */
            static int dumped;
            if (dir && dumped < (max ? atoi(max) : 40) && t->info.w >= 32 && t->info.h >= 32) {
                char path[600];
                FILE *f;
                snprintf(path, sizeof path, "%s/tex_%08X_%ux%u_f%u_%s.bin", dir, t->info.addr, t->info.w, t->info.h, t->info.format,
                         t->block_linear ? "bl" : "lin");
                if ((f = fopen(path, "wb")) != NULL) {
                    fwrite(mem_ptr(t->info.addr), 1, n, f);
                    fclose(f);
                    dumped++;
                }
            }
        }
    }
}

static void bind_texture(uint32_t stage, uint32_t index, uint32_t tex_id, bool with_sampler, uint32_t smp_id)
{
    GLuint unit = stage * GLSL_BINDINGS_PER_STAGE + index;
    gtex *t = texture_get(pool_entry(st.texture_pool, tex_id, 0));
    refresh_texture(t);
    if (stats.trace_frame && t) {
        uint32_t n = storage_bytes(t), nz = 0;
        for (uint32_t k = 0; k < n && mem_ok(t->info.addr + k, 1, MEM_R); k++) nz += *(const uint8_t *)mem_ptr(t->info.addr + k) != 0;
        LOGI(SUB_GPU, "    texture stage %u index %u: id %u = 0x%08X %ux%u %s%s%s, guest storage 0x%08X: %u of %u bytes non-zero", stage, index,
             tex_id, pool_entry(st.texture_pool, tex_id, 0), t->info.w, t->info.h, nvn_format_name(t->info.format),
             t->block_linear ? " block-linear" : "", t->rendered ? " (render target)" : "", t->info.addr, nz, n);
    }
    pen_glBindTextureUnit(unit, t ? t->tex : 0);
    if (unit < STAGES * GLSL_BINDINGS_PER_STAGE) unit_texture[unit] = t;
    if (with_sampler) pen_glBindSampler(unit, sampler_get(pool_entry(st.sampler_pool, smp_id, 0)));
}


/* development: PEN_PROFILE_REPLAY=1 logs, every 60 frames, where replay time goes by command */
static struct { const char *name; uint64_t ns; unsigned n; } prof[64];
static bool prof_on;
static int nprof;

static void prof_add(const char *name, uint64_t ns)
{
    int i = 0;
    while (i < nprof && prof[i].name != name) i++;
    if (i == nprof) {
        if (nprof == 64) return;
        prof[nprof].ns = 0;
        prof[nprof].n = 0;
        prof[nprof++].name = name;
    }
    prof[i].ns += ns;
    prof[i].n++;
}

static void prof_log(void)
{
    for (int k = 0; k < 10 && nprof; k++) {
        int best = 0;
        for (int i = 1; i < nprof; i++)
            if (prof[i].ns > prof[best].ns) best = i;
        if (!prof[best].ns) break;
        LOGI(SUB_GPU, "  replay: %-24s %8.2f ms in 60 frames, %u commands", prof[best].name, prof[best].ns / 1e6, prof[best].n);
        prof[best].ns = 0;
    }
    nprof = 0;
}

#define UBO_SLOTS (STAGES * GLSL_BINDINGS_PER_STAGE)
static uint32_t ubo_off[UBO_SLOTS], ubo_size[UBO_SLOTS];
static uint32_t ubo0_drawn;   /* where the draw's slot 0 block is read from (an in-between frame's blend) */
/* The same blocks in cached memory: the ring is write-combined, slow to read back (the aspect-ratio
   check read every draw's block and vertices from it: 11% of the main thread at 21:9, 2026-12-09). */
static const uint8_t *ubo_src[UBO_SLOTS];
static const uint8_t *ubo0_src;
static uint8_t ubo0_blend[0x1000];
static size_t ubo_rec[UBO_SLOTS];   /* the bound data's place in the frame record (NO_REC: none) */
static unsigned ubo_gen[UBO_SLOTS];  /* ... in the record of frame rec_serial */

/* Just before a draw: record its uniform buffers, or (in an in-between frame) bind them blended
   with the same draw's in the previous frame. A draw is matched by what it draws (programs, texture,
   the contents of its vertex and index data: the game re-uploads meshes to new addresses every
   frame) and how many such draws came before it; failing that, by its programs, texture and vertex
   count (a sprite whose texture coordinates changed). Matching by address paired neighbouring
   objects and pulled them toward each other (seen 2026-12-02). */
static void draw_uniforms(uint64_t data_hash, uint32_t count, uint32_t mode)
{
    const gtex *tex0 = unit_texture[GLSL_BINDINGS_PER_STAGE];   /* the fragment stage's first texture */
    uint32_t w[10] = {st.stage_program[0], st.stage_program[1], st.stage_program[2], st.stage_program[3], st.stage_program[4],
                      count, mode, tex0 ? tex0->info.addr : 0, (uint32_t)data_hash, (uint32_t)(data_hash >> 32)};
    uint32_t lw[5] = {st.stage_program[0], st.stage_program[1], mode, tex0 ? tex0->info.addr : 0, count};
    uint64_t exact = hash_words(w, 10), loose = hash_words(lw, 5);
    if (recording()) {
        frame_rec *r = &recs[rec_cur];
        rec_draw *d;
        if (r->broken || !rec_grow((void **)&r->draws, &r->capdraws, r->ndraws + 1, sizeof *r->draws)) { r->broken = true; return; }
        d = &r->draws[r->ndraws++];
        d->exact = exact;
        d->loose = loose;
        d->ubo_first = r->nubos;
        d->nubo = 0;
        for (uint32_t s = 0; s < UBO_SLOTS; s++) {
            rec_ubo *u;
            if (!ubo_size[s] || ubo_rec[s] == NO_REC || ubo_gen[s] != rec_serial) continue;
            if (!rec_grow((void **)&r->ubos, &r->capubos, r->nubos + 1, sizeof *r->ubos)) { r->broken = true; return; }
            u = &r->ubos[r->nubos++];
            u->slot = s;
            u->size = ubo_size[s];
            u->off = ubo_rec[s];   /* already in the record, from its upload */
            d->nubo++;
        }
    } else if (mid_pass) {
        const frame_rec *p = &recs[rec_cur ^ 1];
        int j = dmap_find(&prev_exact, occurrence(&cnt_exact, exact), -1);
        uint64_t lk = occurrence(&cnt_loose, loose);
        if (j >= 0) istats.exact++;
        else if ((j = dmap_find(&prev_loose, lk, -1)) >= 0) istats.loose++;
        else istats.none++;
        for (uint32_t s = 0; s < UBO_SLOTS; s++) {
            const rec_ubo *pu = NULL;
            uint32_t off;
            if (!ubo_size[s]) continue;
            for (int k = 0; j >= 0 && k < p->draws[j].nubo; k++)
                if (p->ubos[p->draws[j].ubo_first + k].slot == s && p->ubos[p->draws[j].ubo_first + k].size == ubo_size[s])
                    pu = &p->ubos[p->draws[j].ubo_first + k];
            off = ubo_off[s];
            if (pu && ubo_rec[s] != NO_REC && ubo_gen[s] == rec_serial && memcmp(p->blob + pu->off, recs[rec_cur].blob + ubo_rec[s], ubo_size[s]) != 0) {
                uint32_t o = ring_alloc(ubo_size[s], 256);
                bool cpu = s == 0 && ubo_size[s] <= sizeof ubo0_blend;   /* slot 0: blended in cached memory, then copied */
                if (blend_block(cpu ? ubo0_blend : ring_ptr + o, p->blob + pu->off, recs[rec_cur].blob + ubo_rec[s], ubo_size[s], mid_f)) {
                    if (cpu) {
                        memcpy(ring_ptr + o, ubo0_blend, ubo_size[s]);
                        ubo0_src = ubo0_blend;
                    } else if (s == 0) {
                        ubo0_src = NULL;   /* only in the ring */
                    }
                    off = o;
                    istats.blended++;
                } else {
                    istats.rejected++;
                }
            }
            pen_glBindBufferRange(GL_UNIFORM_BUFFER, s, ring, off, ubo_size[s]);
            if (s == 0) ubo0_drawn = off;
            if (s == 0 && off == ubo_off[0]) ubo0_src = ubo_src[0];
        }
    }
}

static void save_bmp(const gtex *t, const char *path);

/* ---- Sharp Text (see sharp_sampling) ---- */

/* The game's font sheets, by the hash of their indices (xxh64 of the guest storage, seed 0). See
   DESIGN.md, "Sharp Text". */
static const uint64_t font_sheets[] = {
    0xAE7551682BB89D5Aull,   /* Prinny 1 (1.0.0, 1.0.3): 256x256, 16 colours, at 0x250A0000 */
    0x9B820E9C6BBBECEFull,   /* Prinny 2 (1.0.0, 1.0.3): 512x512, at 0x24B40000 */
};

static bool is_font_sheet(uint64_t hash)
{
    for (size_t i = 0; i < sizeof font_sheets / sizeof font_sheets[0]; i++)
        if (font_sheets[i] == hash) return true;
    return false;
}

/* After a draw: a target drawn into is no longer a font sheet, unless the draw was the game turning
   one into colours (one quad, the sheet's size, from an R8UI sheet into a larger RGBA8 target). */
static void mark_font_target(bool indexed, uint32_t mode, uint32_t count)
{
    gtex *dst, *src = NULL;
    bool font;
    if (!stats.target) return;
    dst = texture_get(stats.target);
    if (!dst) return;
    dst->sheet = SHEET_NONE;
    if (indexed || mode != 5 || count != 4 || dst->fmt.internal != GL_RGBA8 || dst->target != GL_TEXTURE_2D) return;
    for (int u = GLSL_BINDINGS_PER_STAGE; u < 2 * GLSL_BINDINGS_PER_STAGE && !src; u++) {
        gtex *t = unit_texture[u];
        if (t && !t->rendered && t->fmt.internal == GL_R8UI && t->info.w == dst->info.w && t->info.h == dst->info.h) src = t;
    }
    if (!src) return;
    font = is_font_sheet(src->hash);
    if (getenv("PEN_SHARPEN_LOG")) {   /* development: the sheets turned into colours, to find the fonts */
        static uint64_t seen[256];
        static int nseen;
        bool known = false;
        for (int i = 0; i < nseen; i++) known |= seen[i] == src->hash;
        if (!known && nseen < 256) {
            seen[nseen++] = src->hash;
            LOGI(SUB_GPU, "sharp text: sheet 0x%08X %ux%u, hash %016llX%s", src->info.addr, src->info.w, src->info.h,
                 (unsigned long long)src->hash, font ? " (a font)" : "");
        }
    }
    dst->sheet = font ? SHEET_FONT : SHEET_OTHER;
}

/* (Aspect Ratio) Whether a flat draw covers the screen from edge to edge: a backdrop, a menu's
   background, a fade. Positions (3 floats at attribute 0) go through Prinny's object, view and
   projection rows (3x4, 3x4, 4x4 at 0x00, 0x30, 0x60). Its shapes (triangles, quads) have to join up
   across the whole width: a backdrop is often tiles side by side (Prinny 1's title and village: 8
   quads), but a batch of sprites spread over the screen with gaps between them (Prinny 1's intro row
   of Prinnies under the spotlight, the "Now loading" letters) is not one. A shape whose vertices all
   have an RGBA8 colour of alpha 0 doesn't count: Prinny 1's title batches its "TM" with an invisible
   full-screen quad. A band of text isn't one either: the game writes a caption or a tips page into a
   512-wide canvas and draws it 1:1, centred, so it reaches past both edges of the 480-wide screen
   (Prinny 1's story narration, x -17..495, 24 high; Prinny 2's tips text, x -16..496, 72 high). */
static int span_cmp(const void *a, const void *b)
{
    float x = ((const float *)a)[0], y = ((const float *)b)[0];
    return x < y ? -1 : x > y;
}

static bool spans_width(const float *b, const uint8_t *pos, const uint8_t *rgba, uint32_t stride, uint32_t n,
                        uint32_t mode, uint32_t count, const uint8_t *isrc, uint32_t isize, uint32_t vmin)
{
    static float xs[4096], ys[4096], spans[4096][2];
    static bool seen[4096];
    uint32_t per, step, prims, ns = 0;
    float reach, xlo = 1e30f, xhi = -1e30f, ylo = 1e30f, yhi = -1e30f;
    if (!pos || n > 4096 || strcmp(nvn_format_name(st.attr[0].format), "RGB32F") != 0) return false;
    /* NVN primitives: triangles 4, a strip 5, a fan 6, quads 7 (lines and points never fill a screen) */
    if (mode == 4) { per = 3; step = 3; }
    else if (mode == 5 || mode == 6) { per = 3; step = 1; }
    else if (mode == 7) { per = 4; step = 4; }
    else return false;
    if (count < per) return false;
    prims = (count - per) / step + 1;
    for (uint32_t v = 0; v < n; v++) {
        float p[3], a[3], c0, c1, c3;
        memcpy(p, pos + (size_t)v * stride, sizeof p);
        for (int r = 0; r < 3; r++) a[r] = b[r * 4] * p[0] + b[r * 4 + 1] * p[1] + b[r * 4 + 2] * p[2] + b[r * 4 + 3];
        for (int r = 0; r < 3; r++) p[r] = b[12 + r * 4] * a[0] + b[12 + r * 4 + 1] * a[1] + b[12 + r * 4 + 2] * a[2] + b[12 + r * 4 + 3];
        c0 = b[24] * p[0] + b[25] * p[1] + b[26] * p[2] + b[27];
        c1 = b[28] * p[0] + b[29] * p[1] + b[30] * p[2] + b[31];
        c3 = b[36] * p[0] + b[37] * p[1] + b[38] * p[2] + b[39];
        xs[v] = c3 > 0.0f ? c0 / c3 : 0.0f;
        ys[v] = c3 > 0.0f ? c1 / c3 : 0.0f;
        seen[v] = c3 > 0.0f && !(rgba && rgba[(size_t)v * stride + 3] == 0);
    }
    for (uint32_t k = 0; k < prims && ns < 4096; k++) {
        float lo = 1e30f, hi = -1e30f;
        bool shown = false, ok = true;
        for (uint32_t m = 0; m < per; m++) {
            uint32_t at = mode == 6 && m == 0 ? 0 : k * step + m, v;   /* a fan's first vertex is shared */
            if (isrc) {
                const uint8_t *q = isrc + (size_t)at * isize;
                v = (isize == 1 ? q[0] : isize == 2 ? (uint32_t)(q[0] | q[1] << 8) : rd32(q)) - vmin;
            } else {
                v = at;
            }
            if (v >= n) { ok = false; break; }
            shown |= seen[v];
            if (seen[v]) {
                if (xs[v] < xlo) xlo = xs[v];
                if (xs[v] > xhi) xhi = xs[v];
                if (ys[v] < ylo) ylo = ys[v];
                if (ys[v] > yhi) yhi = ys[v];
            }
            if (xs[v] < lo) lo = xs[v];
            if (xs[v] > hi) hi = xs[v];
        }
        if (ok && shown && hi > lo) { spans[ns][0] = lo; spans[ns][1] = hi; ns++; }
    }
    if (!ns) return false;
    if (xlo < -1.01f && xhi > 1.01f && fabsf(xlo + xhi) < 0.02f && yhi - ylo < 1.0f) return false;   /* a band of text */
    qsort(spans, ns, sizeof spans[0], span_cmp);
    if (spans[0][0] > -0.98f) return false;   /* nothing at the left edge */
    reach = spans[0][1];
    for (uint32_t k = 1; k < ns && spans[k][0] <= reach + 0.01f; k++)   /* a gap: 0.01, under 3 of the game's pixels */
        if (spans[k][1] > reach) reach = spans[k][1];
    return reach >= 0.98f;
}

static void draw(bool indexed, uint32_t mode, uint32_t index_type, uint32_t first, uint32_t count, uint32_t index_addr)
{
    static const GLenum modes[11] = {GL_POINTS, GL_LINES, GL_LINE_LOOP, GL_LINE_STRIP, GL_TRIANGLES, GL_TRIANGLE_STRIP,
                                     GL_TRIANGLE_FAN, GL_QUADS, GL_QUADS, GL_POINTS, GL_LINES_ADJACENCY};
    uint32_t vmin = first, vmax = first + count - 1, isize = 0, ioff = 0;
    GLbitfield have = 0;
    const uint8_t *isrc = NULL;   /* the index data, readable */
    uint64_t data_hash = 0;       /* of the index and vertex data (for in-between frames) */
    const uint8_t *pos = NULL, *rgba = NULL;   /* attribute 0, the positions, and an RGBA8 colour beside them, as uploaded */
    uint32_t pos_stride = 0, pos_n = 0;
    uint64_t prof_t1 = 0;
    uint64_t pt = prof_on ? pen_now_ns() : 0;
    if (!count) return;
    for (int s = 0; s < STAGES; s++) {
        gprog *p;
        if (!st.stage_program[s]) continue;
        p = program_get(st.stage_program[s], s);
        if (!p || p->failed) {   /* no usable shader for this stage: skip the draw */
            if (stats.trace_frame)
                LOGI(SUB_GPU, "    draw skipped: program 0x%08X (stage %d) %s", st.stage_program[s], s,
                     nvn_program_source(st.stage_program[s]) ? "failed" : "precompiled");
            if (p && !nvn_program_source(st.stage_program[s])) stats.no_program++;
            else stats.bad_program++;
            return;
        }
        pen_glUseProgramStages(st.pipeline, stage_bits[s], p->prog);
        have |= stage_bits[s];
        if (p->sharp_hook) {
            gtex *base = unit_texture[s * GLSL_BINDINGS_PER_STAGE];
            int v = base && tex_scale(base) > 1 && (base->sheet == SHEET_FONT ? sharp_mode != SHARP_OFF : base->sheet == SHEET_OTHER && sharp_mode == SHARP_ALL);
            if (v != p->sharp_val) {
                pen_glProgramUniform1i(p->prog, SHARP_UNIFORM, v);
                p->sharp_val = v;
            }
        }
    }
    if (prof_on) { prof_add("(draw: programs)", pen_now_ns() - pt); pt = pen_now_ns(); }
    /* textures bound in earlier frames may have been rewritten by the CPU since */
    {
        uint64_t t0 = prof_on ? pen_now_ns() : 0;
        for (int u = 0; u < STAGES * GLSL_BINDINGS_PER_STAGE; u++)
            if (unit_texture[u]) refresh_texture(unit_texture[u]);
        if (prof_on) prof_add("(draw: texture checks)", pen_now_ns() - t0);
    }
    if (stats.trace_frame && (stats.trace_draws < 3 || getenv("PEN_TRACE_ALL"))) {
        for (int u = 0; u < STAGES * GLSL_BINDINGS_PER_STAGE; u++) {
            gtex *t = unit_texture[u];
            uint32_t n, nz = 0;
            uint8_t px[64] = {0};
            if (!t) continue;
            n = storage_bytes(t);
            for (uint32_t k = 0; k < n && mem_ok(t->info.addr + k, 1, MEM_R); k++) nz += *(const uint8_t *)mem_ptr(t->info.addr + k) != 0;
            if (!t->fmt.depth && t->info.bpp <= 16)
                pen_glGetTextureSubImage(t->tex, 0, (GLint)t->info.w / 2, t->target == GL_TEXTURE_1D ? 0 : (GLint)t->info.h / 2, 0, 1, 1, 1,
                                         t->fmt.format, t->fmt.type, sizeof px, px);
            LOGI(SUB_GPU, "      unit %d: %ux%u %s%s%s, guest 0x%08X %u/%u non-zero, GL centre %02X %02X %02X %02X", u, t->info.w, t->info.h,
                 nvn_format_name(t->info.format), t->block_linear ? " block-linear" : "", t->rendered ? " target" : "", t->info.addr, nz, n,
                 px[0], px[1], px[2], px[3]);
        }
    }
    if (!(have & GL_VERTEX_SHADER_BIT)) {
        stats.no_vertex++;
        return;
    }
    if (!mid_pass) stats.draws++;
    if (++stats.target_draws > stats.busiest_draws) {
        stats.busiest_draws = stats.target_draws;
        stats.busiest = stats.target;
    }
    if (stats.trace_frame) stats.trace_draws++;
    if (stats.trace_frame)
        LOGI(SUB_GPU, "    draw: %s mode %u count %u, programs %08X/%08X", indexed ? "elements" : "arrays", mode, count,
             st.stage_program[0], st.stage_program[1]);
    for (int s = 0; s < STAGES; s++)
        if (!(have & stage_bits[s])) pen_glUseProgramStages(st.pipeline, stage_bits[s], 0);
    if (prof_on) pt = pen_now_ns();
    if (indexed) {
        /* NVNindexType: unsigned byte 0, short 1, int 2 */
        isize = index_type == 0 ? 1 : index_type == 1 ? 2 : 4;
        ioff = ring_upload(index_addr, count * isize, 4);
        isrc = ring_src;
        if (target_fps > 0 && isrc) data_hash = xxh64(isrc, count * isize, 1);
        vmin = 0xFFFFFFFFu;
        vmax = 0;
        for (uint32_t i = 0; i < count; i++) {
            const uint8_t *p = isrc ? isrc + i * isize : (const uint8_t *)"\0\0\0";
            uint32_t v = isize == 1 ? p[0] : isize == 2 ? (uint32_t)(p[0] | p[1] << 8) : rd32(p);
            if (st.restart && v == st.restart_index) continue;
            if (v < vmin) vmin = v;
            if (v > vmax) vmax = v;
        }
        if (vmin > vmax) return;
    }
    if (prof_on) { prof_add("(draw: indices)", pen_now_ns() - pt); pt = pen_now_ns(); }
    /* vertex attributes and the vertex range each stream needs */
    for (int i = 0; i < 16; i++) {
        GLint size;
        GLenum type;
        GLboolean norm;
        bool integer;
        if (i >= st.nattr || !vertex_format(st.attr[i].format, &size, &type, &norm, &integer)) {
            if (i < st.nattr && st.attr[i].format) warn_format(st.attr[i].format, "vertex");
            pen_glDisableVertexArrayAttrib(st.vao, (GLuint)i);
            continue;
        }
        pen_glEnableVertexArrayAttrib(st.vao, (GLuint)i);
        if (integer) pen_glVertexArrayAttribIFormat(st.vao, (GLuint)i, size, type, st.attr[i].offset);
        else pen_glVertexArrayAttribFormat(st.vao, (GLuint)i, size, type, norm, st.attr[i].offset);
        pen_glVertexArrayAttribBinding(st.vao, (GLuint)i, st.attr[i].stream);
    }
    if (prof_on) { prof_add("(draw: attributes)", pen_now_ns() - pt); pt = pen_now_ns(); }
    for (int s = 0; s < 16; s++) {
        uint32_t stride = st.stream_stride[s], start, len, off;
        bool used = false;
        for (int i = 0; i < st.nattr; i++) used |= st.attr[i].stream == (uint32_t)s && st.attr[i].format;
        if (!used || !st.vbuf_addr[s]) continue;
        start = vmin * stride;
        len = (vmax - vmin + 1) * stride;
        if (!stride) len = 64;
        if (start > st.vbuf_size[s]) continue;
        if (len > st.vbuf_size[s] - start) len = st.vbuf_size[s] - start;
        off = ring_upload(st.vbuf_addr[s] + start, len, 16);
        if (st.nattr && st.attr[0].stream == (uint32_t)s && stride && len / stride) {   /* (Aspect Ratio) the positions */
            const uint8_t *vsrc = ring_src ? ring_src : ring_ptr + off;   /* cached memory, not the ring, when there is a source */
            pos = vsrc + st.attr[0].offset;
            pos_stride = stride;
            pos_n = (len - st.attr[0].offset) / stride;
            for (int i = 1; i < st.nattr && !rgba; i++)
                if (st.attr[i].stream == (uint32_t)s && st.attr[i].offset + 4 <= stride && st.wx > 1.0f &&
                    strcmp(nvn_format_name(st.attr[i].format), "RGBA8") == 0)
                    rgba = vsrc + st.attr[i].offset;
            if (pos_n && rgba && (size_t)(rgba - vsrc) + (size_t)(pos_n - 1) * stride + 4 > (size_t)len) pos_n--;
        }
        if (target_fps > 0 && ring_src) data_hash = mix64(data_hash ^ xxh64(ring_src, len, (uint64_t)s));
        if (stats.trace_frame && (stats.trace_draws < 3 || getenv("PEN_TRACE_ALL"))) {
            for (int i = 0; i < st.nattr; i++) {
                const float *v = (const float *)(ring_ptr + off + st.attr[i].offset);
                if (st.attr[i].stream != (uint32_t)s) continue;
                LOGI(SUB_GPU, "      stream %d stride %u attr %d fmt %s off %u: %g %g %g %g | next %g %g %g", s, stride, i,
                     nvn_format_name(st.attr[i].format), st.attr[i].offset, v[0], v[1], v[2], v[3],
                     stride >= 12 ? ((const float *)((const uint8_t *)v + stride))[0] : 0.0,
                     stride >= 12 ? ((const float *)((const uint8_t *)v + stride))[1] : 0.0,
                     stride >= 12 ? ((const float *)((const uint8_t *)v + stride))[2] : 0.0);
            }
        }
        pen_glVertexArrayVertexBuffer(st.vao, (GLuint)s, ring, off, (GLsizei)stride);
    }
    if (prof_on) { prof_add("(draw: vertex uploads)", pen_now_ns() - pt); pt = pen_now_ns(); }
    ubo0_drawn = ubo_off[0];
    ubo0_src = ubo_src[0];
    if (target_fps > 0) draw_uniforms(data_hash, count, mode);
    if (prof_on) { prof_add("(draw: in-between matching)", pen_now_ns() - pt); pt = pen_now_ns(); }
    bool samples_wide = false;   /* a pass over a whole screen target (a copy, an effect): stretched, not narrowed */
    for (int k = 0; k < STAGES * GLSL_BINDINGS_PER_STAGE; k++)
        if (unit_texture[k] && unit_texture[k]->wide) samples_wide = true;
    if (st.wx > 1.0f && ubo_size[0] == 0x2F0 && !samples_wide) {
        /* Prinny's per-draw block: the projection's first row at 0x60 narrowed, so more of the world fits the wider
           target and flat things (the HUD, menus, text) keep their shape, centred. A flat draw across the whole
           width (a backdrop, a menu's background, a fade) is left alone: stretched to the edges. */
        const float *b = (const float *)(ubo0_src ? ubo0_src : ring_ptr + ubo0_drawn);
        bool narrow = b[38] == -1.0f || !spans_width(b, pos, rgba, pos_stride, pos_n, mode, count, indexed ? isrc : NULL, isize, vmin);
        if (stats.trace_frame)
            LOGI(SUB_GPU, "      aspect: %s, %s", b[38] == -1.0f ? "perspective" : "flat", narrow ? "narrowed" : "across the width: stretched");
        if (narrow) {
            uint32_t o = ring_alloc(0x2F0, 256);
            float *u = (float *)(ring_ptr + o);
            memcpy(u, b, 0x2F0);
            for (int k = 0; k < 4; k++) u[24 + k] /= st.wx;
            pen_glBindBufferRange(GL_UNIFORM_BUFFER, 0, ring, o, 0x2F0);
        }
    }
    if (prof_on) prof_t1 = pen_now_ns();
    if (prof_on) { prof_add("(draw: aspect ratio)", pen_now_ns() - pt); pt = pen_now_ns(); }
    if (getenv("PEN_DEBUG_NOTESTS")) { pen_glDisable(GL_DEPTH_TEST); pen_glDisable(GL_STENCIL_TEST); pen_glDisable(GL_SCISSOR_TEST); pen_glEnable(GL_DEPTH_CLAMP); pen_glDisablei(GL_BLEND, 0); pen_glColorMaski(0, 1, 1, 1, 1); }
    if (mode == 7 && count >= 4) {
        /* quads (core OpenGL has none): two triangles each, as 32-bit indices relative to vmin */
        uint32_t quads = count / 4, off = ring_place(quads * 24, 4);
        uint32_t *idx;
        idx = (uint32_t *)(ring_ptr + off);
        for (uint32_t q = 0; q < quads; q++) {
            uint32_t v[4];
            for (int k = 0; k < 4; k++) {
                uint32_t n = q * 4 + (uint32_t)k;
                if (indexed) {
                    const uint8_t *src = isrc ? isrc + n * isize : (const uint8_t *)"\0\0\0";
                    v[k] = (isize == 1 ? src[0] : isize == 2 ? (uint32_t)(src[0] | src[1] << 8) : rd32(src)) - vmin;
                } else {
                    v[k] = n;   /* the vertices were uploaded from `first` */
                }
            }
            idx[q * 6 + 0] = v[0]; idx[q * 6 + 1] = v[1]; idx[q * 6 + 2] = v[2];
            idx[q * 6 + 3] = v[0]; idx[q * 6 + 4] = v[2]; idx[q * 6 + 5] = v[3];
        }
        ring_off = off + quads * 24;
        pen_glDrawElementsInstancedBaseVertexBaseInstance(GL_TRIANGLES, (GLsizei)(quads * 6), GL_UNSIGNED_INT, (const void *)(uintptr_t)off, 1, 0, 0);
    } else if (indexed) {
        static const GLenum itypes[3] = {GL_UNSIGNED_BYTE, GL_UNSIGNED_SHORT, GL_UNSIGNED_INT};
        pen_glDrawElementsInstancedBaseVertexBaseInstance(mode < 11 ? modes[mode] : GL_TRIANGLES, (GLsizei)count,
                                                          itypes[index_type < 3 ? index_type : 2], (const void *)(uintptr_t)ioff, 1,
                                                          -(GLint)vmin, 0);
    } else {
        pen_glDrawArraysInstancedBaseInstance(mode < 11 ? modes[mode] : GL_TRIANGLES, 0, (GLsizei)count, 1, 0);
    }
    if (prof_on) prof_add("(draw: the GL draw call)", pen_now_ns() - prof_t1);
    mark_font_target(indexed, mode, count);
    if (stats.trace_frame && stats.target) {
        gtex *t = texture_get(stats.target);
        uint8_t px[4][4] = {{0}};
        if (t && t->fmt.internal == GL_RGBA8) {
            pen_glGetTextureSubImage(t->tex, 0, (GLint)t->info.w / 2, (GLint)t->info.h / 2, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, 4, px[0]);
            pen_glGetTextureSubImage(t->tex, 0, (GLint)t->info.w / 4, (GLint)t->info.h / 4, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, 4, px[1]);
            LOGI(SUB_GPU, "      after draw: centre %u,%u,%u,%u quarter %u,%u,%u,%u", px[0][0], px[0][1], px[0][2], px[0][3], px[1][0], px[1][1], px[1][2], px[1][3]);
        }
        if (t && getenv("PEN_DRAW_SHOTS")) {   /* development: the target after each draw of the traced frame */
            char path[512];
            snprintf(path, sizeof path, "%s/draw%03u_%08X.bmp", getenv("PEN_DRAW_SHOTS"), stats.trace_draws, stats.target);
            save_bmp(t, path);
        }
    }
}

static float snap_float(const nvn_cmd *c, int i)
{
    float f = 0;
    if (c->extra && c->extra_len >= (uint32_t)(i + 1) * 4) memcpy(&f, c->extra + i * 4, 4);
    return f;
}

static void replay(const nvn_cmd_list *l)
{
    static int profile = -1;
    if (profile < 0) profile = prof_on = getenv("PEN_PROFILE_REPLAY") != NULL;
    if (recording()) rec_list(l);
    pen_glBindVertexArray(st.vao);
    pen_glBindProgramPipeline(st.pipeline);
    for (int i = 0; i < l->n; i++) {
        const nvn_cmd *c = &l->cmds[i];
        const char *n = c->name;
        const uint32_t *a = c->a;
        uint64_t prof_t0 = profile ? pen_now_ns() : 0;
        stats.command = n;
        if (stats.trace_frame && (strcmp(n, "SetDepthRange") == 0 || strcmp(n, "ClearDepthStencil") == 0 || strcmp(n, "SetViewport") == 0 || strcmp(n, "ClearColor") == 0))
            LOGI(SUB_GPU, "    %s a %08X %08X %08X %08X f %g %g %g %g", n, a[0], a[1], a[2], a[3], c->f[0], c->f[1], c->f[2], c->f[3]);
        if (strcmp(n, "DrawElements") == 0) draw(true, a[0], a[1], 0, a[2], a[3]);
        else if (strcmp(n, "DrawArrays") == 0) draw(false, a[0], 0, a[1], a[2], 0);
        else if (strcmp(n, "BindProgram") == 0) {
            for (int s = 0; s < STAGES; s++)
                if (a[1] & (1u << s)) st.stage_program[s] = a[0];
        } else if (strcmp(n, "BindUniformBuffer") == 0) {
            /* (stage, index, u64 address, size): the address is 8-aligned on the stack */
            uint32_t size = a[5] ? a[5] : 0x100;
            uint32_t off = ring_upload(a[3], size, 256);
            pen_glBindBufferRange(GL_UNIFORM_BUFFER, a[0] * GLSL_BINDINGS_PER_STAGE + a[1], ring, off, size);
            if (a[0] * GLSL_BINDINGS_PER_STAGE + a[1] < UBO_SLOTS) {
                ubo_off[a[0] * GLSL_BINDINGS_PER_STAGE + a[1]] = off;
                ubo_src[a[0] * GLSL_BINDINGS_PER_STAGE + a[1]] = ring_src;
                ubo_size[a[0] * GLSL_BINDINGS_PER_STAGE + a[1]] = size;
                ubo_rec[a[0] * GLSL_BINDINGS_PER_STAGE + a[1]] = ring_rec;
                ubo_gen[a[0] * GLSL_BINDINGS_PER_STAGE + a[1]] = rec_serial;
            }
            if (stats.trace_frame && (stats.trace_draws < 3 || getenv("PEN_TRACE_ALL"))) {
                const float *u = (const float *)(ring_ptr + off);
                LOGI(SUB_GPU, "      ubo stage %u index %u size 0x%X @%08X: %g %g %g %g / %g %g %g %g / %g %g %g %g", a[0], a[1], size, a[3],
                     u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11]);
                for (uint32_t k = 12; getenv("PEN_TRACE_UBO_FULL") && k + 4 <= size / 4; k += 4)   /* development: the rest */
                    LOGI(SUB_GPU, "        +%03X: %g %g %g %g", k * 4, u[k], u[k + 1], u[k + 2], u[k + 3]);
            }
        } else if (strcmp(n, "BindVertexBuffer") == 0) {
            /* (index, u64 address in r2:r3, size) */
            if (a[0] < 16) { st.vbuf_addr[a[0]] = a[1]; st.vbuf_size[a[0]] = a[3]; }
        } else if (strcmp(n, "BindVertexAttribState") == 0) {
            st.nattr = a[0] < 16 ? (int)a[0] : 16;
            for (int k = 0; k < st.nattr; k++) {
                st.attr[k].format = nvn_snap_u32(c, k, "Format", 0, 0);
                st.attr[k].offset = nvn_snap_u32(c, k, "Format", 0, 1);
                st.attr[k].stream = nvn_snap_u32(c, k, "StreamIndex", 0, 0);
            }
        } else if (strcmp(n, "BindVertexStreamState") == 0) {
            for (uint32_t k = 0; k < a[0] && k < 16; k++) {
                st.stream_stride[k] = nvn_snap_u32(c, (int)k, "Stride", 0, 0);
                pen_glVertexArrayBindingDivisor(st.vao, k, nvn_snap_u32(c, (int)k, "Divisor", 0, 0));
            }
        } else if (strcmp(n, "BindSeparateTexture") == 0) {
            bind_texture(a[0], a[1], a[3] & 0xFFFFF, false, 0);
        } else if (strcmp(n, "BindSeparateSampler") == 0) {
            GLuint unit = a[0] * GLSL_BINDINGS_PER_STAGE + a[1];
            pen_glBindSampler(unit, sampler_get(pool_entry(st.sampler_pool, a[3] >> 20, 0)));
        } else if (strcmp(n, "BindTexture") == 0) {
            bind_texture(a[0], a[1], a[3] & 0xFFFFF, true, a[3] >> 20);
        } else if (strcmp(n, "SetTexturePool") == 0) st.texture_pool = a[0];
        else if (strcmp(n, "SetSamplerPool") == 0) st.sampler_pool = a[0];
        else if (strcmp(n, "SetRenderTargets") == 0) {
            uint32_t colors[8] = {0};
            int count = a[0] < 8 ? (int)a[0] : 8;
            for (int k = 0; k < count && c->extra && (uint32_t)(k + 1) * 4 <= c->extra_len; k++)
                memcpy(&colors[k], c->extra + k * 4, 4);
            memcpy(st.colors, colors, sizeof colors);
            st.ncolors = count;
            st.depth = a[3];
            bind_targets();
            stats.target = colors[0];
            if (getenv("PEN_DEBUG_CLEAR")) {
                static const float red[4] = {0.4f, 0.0f, 0.0f, 1.0f};
                pen_glColorMaski(0, 1, 1, 1, 1);
                pen_glClearNamedFramebufferfv(st.fbo, GL_COLOR, 0, red);
            }
            stats.target_draws = 0;
            if (stats.trace_frame) {
                gtex *t0 = texture_get(colors[0]);
                LOGI(SUB_GPU, "  render targets: %d colours, first 0x%08X (%ux%u %s), depth 0x%08X", count, colors[0],
                     t0 ? t0->info.w : 0, t0 ? t0->info.h : 0, t0 ? nvn_format_name(t0->info.format) : "-", a[3]);
            }
            pen_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, st.fbo);
        } else if (strcmp(n, "SetViewport") == 0) {
            for (int k = 0; k < 4; k++) st.viewport[k] = (float)(int32_t)a[k];
            apply_viewport();
        } else if (strcmp(n, "SetScissor") == 0) {
            for (int k = 0; k < 4; k++) st.scissor[k] = (int32_t)a[k];
            pen_glEnable(GL_SCISSOR_TEST);
            apply_scissor();
        } else if (strcmp(n, "SetDepthRange") == 0) {
            pen_glDepthRangeIndexed(0, c->f[0], c->f[1]);
        } else if (strcmp(n, "SetBlendColor") == 0) {
            pen_glBlendColor(snap_float(c, 0), snap_float(c, 1), snap_float(c, 2), snap_float(c, 3));
        } else if (strcmp(n, "SetPrimitiveRestart") == 0) {
            st.restart = a[0] != 0;
            st.restart_index = a[1];
            if (st.restart) { pen_glEnable(GL_PRIMITIVE_RESTART); pen_glPrimitiveRestartIndex(a[1]); }
            else pen_glDisable(GL_PRIMITIVE_RESTART);
        } else if (strcmp(n, "SetDepthClamp") == 0) {
            if (a[0]) pen_glEnable(GL_DEPTH_CLAMP); else pen_glDisable(GL_DEPTH_CLAMP);
        } else if (strcmp(n, "SetStencilRef") == 0 || strcmp(n, "SetStencilValueMask") == 0 || strcmp(n, "SetStencilMask") == 0) {
            if (strcmp(n, "SetStencilMask") == 0) pen_glStencilMaskSeparate(face(a[0]), a[1]);
            /* reference and compare mask are applied with the stencil function (BindDepthStencilState) */
        } else if (strcmp(n, "BindBlendState") == 0) {
            uint32_t t = nvn_snap_u32(c, 0, "BlendTarget", 0, 0);
            if (stats.trace_frame)
                LOGI(SUB_GPU, "    blend target %u: func %u %u %u %u, equation %u %u", t, nvn_snap_u32(c, 0, "BlendFunc", 2, 0),
                     nvn_snap_u32(c, 0, "BlendFunc", 1, 1), nvn_snap_u32(c, 0, "BlendFunc", 2, 2), nvn_snap_u32(c, 0, "BlendFunc", 1, 3),
                     nvn_snap_u32(c, 0, "BlendEquation", 1, 0), nvn_snap_u32(c, 0, "BlendEquation", 1, 1));
            pen_glBlendFuncSeparatei(t, blend_factor(nvn_snap_u32(c, 0, "BlendFunc", 2, 0)), blend_factor(nvn_snap_u32(c, 0, "BlendFunc", 1, 1)),
                                     blend_factor(nvn_snap_u32(c, 0, "BlendFunc", 2, 2)), blend_factor(nvn_snap_u32(c, 0, "BlendFunc", 1, 3)));
            pen_glBlendEquationSeparatei(t, blend_equation(nvn_snap_u32(c, 0, "BlendEquation", 1, 0)),
                                         blend_equation(nvn_snap_u32(c, 0, "BlendEquation", 1, 1)));
        } else if (strcmp(n, "BindColorState") == 0) {
            static const char *const keys[8] = {"BlendEnable#0", "BlendEnable#1", "BlendEnable#2", "BlendEnable#3",
                                                "BlendEnable#4", "BlendEnable#5", "BlendEnable#6", "BlendEnable#7"};
            if (stats.trace_frame) LOGI(SUB_GPU, "    blend enable #0: %u", nvn_snap_u32(c, 0, keys[0], 0, 1));
            for (GLuint t = 0; t < 8; t++) {
                if (nvn_snap_u32(c, 0, keys[t], 0, 1)) pen_glEnablei(GL_BLEND, t);
                else pen_glDisablei(GL_BLEND, t);
            }
        } else if (strcmp(n, "BindChannelMaskState") == 0) {
            static const char *const keys[8] = {"ChannelMask#0", "ChannelMask#1", "ChannelMask#2", "ChannelMask#3",
                                                "ChannelMask#4", "ChannelMask#5", "ChannelMask#6", "ChannelMask#7"};
            for (GLuint t = 0; t < 8; t++) {
                bool set = nvn_snap_has(c, 0, keys[t]);
                pen_glColorMaski(t, !set || nvn_snap_u32(c, 0, keys[t], 1, 1), !set || nvn_snap_u32(c, 0, keys[t], 1, 2),
                                 !set || nvn_snap_u32(c, 0, keys[t], 1, 3), !set || nvn_snap_u32(c, 0, keys[t], 1, 4));
            }
        } else if (strcmp(n, "BindDepthStencilState") == 0) {
            if (nvn_snap_u32(c, 0, "DepthTestEnable", 0, 0)) pen_glEnable(GL_DEPTH_TEST); else pen_glDisable(GL_DEPTH_TEST);
            pen_glDepthMask(nvn_snap_u32(c, 0, "DepthWriteEnable", 0, 0) ? GL_TRUE : GL_FALSE);
            pen_glDepthFunc(compare_func(nvn_snap_u32(c, 0, "DepthFunc", 2, 0)));
            if (nvn_snap_u32(c, 0, "StencilTestEnable", 0, 0)) pen_glEnable(GL_STENCIL_TEST); else pen_glDisable(GL_STENCIL_TEST);
            for (uint32_t fc = 1; fc <= 2; fc++) {
                const char *fk = fc == 1 ? "StencilFunc#1" : "StencilFunc#2", *ok = fc == 1 ? "StencilOp#1" : "StencilOp#2";
                pen_glStencilFuncSeparate(face(fc), compare_func(nvn_snap_u32(c, 0, fk, 8, 1)), 0, 0xFF);
                pen_glStencilOpSeparate(face(fc), stencil_op(nvn_snap_u32(c, 0, ok, 1, 1)), stencil_op(nvn_snap_u32(c, 0, ok, 1, 2)),
                                        stencil_op(nvn_snap_u32(c, 0, ok, 1, 3)));
            }
        } else if (strcmp(n, "BindPolygonState") == 0) {
            /* culling stays off until the winding under the upper-left origin is checked on screen */
            pen_glDisable(GL_CULL_FACE);
        } else if (strcmp(n, "ClearColor") == 0) {
            float col[4] = {snap_float(c, 0), snap_float(c, 1), snap_float(c, 2), snap_float(c, 3)};
            if (stats.trace_frame) LOGI(SUB_GPU, "    clear colour %g %g %g %g", col[0], col[1], col[2], col[3]);
            pen_glColorMaski(a[0], (a[2] & 1) != 0, (a[2] & 2) != 0, (a[2] & 4) != 0, (a[2] & 8) != 0);
            pen_glClearNamedFramebufferfv(st.fbo, GL_COLOR, (GLint)a[0], col);
            pen_glColorMaski(a[0], 1, 1, 1, 1);
        } else if (strcmp(n, "ClearDepthStencil") == 0) {
            /* (float depth in s0, depth mask, stencil, stencil mask) */
            pen_glDepthMask(a[0] ? GL_TRUE : GL_FALSE);
            pen_glStencilMaskSeparate(GL_FRONT_AND_BACK, a[2]);
            pen_glClearNamedFramebufferfi(st.fbo, GL_DEPTH_STENCIL, 0, c->f[0], (GLint)a[1]);
        } else if (strcmp(n, "CopyBufferToTexture") == 0) {
            /* (-, u64 source in r2:r3, texture, view, region, flags) */
            gtex *t = texture_get(a[3]);
            int32_t r[6] = {0};
            if (c->extra && c->extra_len >= 24) memcpy(r, c->extra, 24);
            {
                static int logged;
                if (t && logged++ < 3)
                    LOGI(SUB_GPU, "copy to texture 0x%08X (%ux%u %s): region %d,%d,%d %dx%dx%d from 0x%08X", a[3], t->info.w, t->info.h,
                         nvn_format_name(t->info.format), r[0], r[1], r[2], r[3], r[4], r[5], a[1]);
            }
            if (t && tex_scale(t) > 1) {
                static int warned;
                if (!warned++) LOGW(SUB_GPU, "a copy into render target 0x%08X at a higher internal resolution is skipped", a[3]);
            } else if (t && r[3] > 0 && r[4] > 0) {
                uint32_t size = (uint32_t)r[3] * (uint32_t)r[4] * (uint32_t)(r[5] > 0 ? r[5] : 1) * t->info.bpp;
                /* through the ring, so an in-between frame makes the same copies (from the record) */
                if (size <= RING_SIZE / 4 && (mid_pass || mem_ok(a[1], size, MEM_R))) {
                    const uint8_t *src;
                    ring_upload(a[1], size, 4);   /* (recorded, or served from the record) */
                    src = ring_src;
                    pen_glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                    if (!src) {
                        /* unreadable source: nothing to copy */
                    } else if (t->target == GL_TEXTURE_1D)
                        pen_glTextureSubImage1D(t->tex, 0, r[0], r[3], t->fmt.format, t->fmt.type, src);
                    else
                        pen_glTextureSubImage2D(t->tex, 0, r[0], r[1], r[3], r[4], t->fmt.format, t->fmt.type, src);
                }
            }
        }
        /* Barrier, SetShaderScratchMemory, SetDepthBounds, SetLineWidth, ...: nothing to do in OpenGL */
        if (profile) prof_add(n, pen_now_ns() - prof_t0);
    }
}

static void save_tex_bmp(GLuint tex, uint32_t w, uint32_t h, const char *path);

/* Development: PEN_SCREENSHOT=<file.bmp> saves presented frame PEN_SCREENSHOT_FRAME (default 300). */
static void save_bmp(const gtex *t, const char *path)
{
    save_tex_bmp(t->tex, (uint32_t)tex_w(t), t->info.h * (uint32_t)tex_scale(t), path);
}

static void save_image_bmp(const image *im, const char *path) { save_tex_bmp(im->tex, (uint32_t)im->w, (uint32_t)im->h, path); }

unsigned renderer_frames(void) { return frame_number; }


/* RGBA pixels to a 24-bit BMP; bottom_up: the rows come as OpenGL reads a window, bottom first. Frees px. */
static void save_rgba_bmp(uint8_t *px, uint32_t w, uint32_t h, bool bottom_up, const char *path);

static void save_tex_bmp(GLuint tex, uint32_t w, uint32_t h, const char *path)
{
    uint8_t *px = malloc((size_t)w * h * 4);
    if (!px) { LOGW(SUB_GPU, "screenshot not saved (no memory for %ux%u): %s", w, h, path); return; }
    pen_glGetTextureImage(tex, 0, GL_RGBA, GL_UNSIGNED_BYTE, (GLsizei)(w * h * 4), px);
    save_rgba_bmp(px, w, h, false, path);
}

static void save_rgba_bmp(uint8_t *px, uint32_t w, uint32_t h, bool bottom_up, const char *path)
{
    uint32_t row = w * 3, pad = (4 - row % 4) % 4, size = (row + pad) * h;
    uint8_t hdr[54] = {'B', 'M'};
    FILE *f;
    if (!(f = fopen(path, "wb"))) { LOGW(SUB_GPU, "screenshot not saved (can't write): %s", path); free(px); return; }
    *(uint32_t *)(hdr + 2) = 54 + size;
    hdr[10] = 54;
    hdr[14] = 40;
    *(int32_t *)(hdr + 18) = (int32_t)w;
    *(int32_t *)(hdr + 22) = (int32_t)h;
    hdr[26] = 1;
    hdr[28] = 24;
    *(uint32_t *)(hdr + 34) = size;
    fwrite(hdr, 1, sizeof hdr, f);
    for (uint32_t i = 0; i < h; i++) {   /* BMP rows go bottom-up; the game's go top-down */
        uint32_t y = bottom_up ? i : h - 1 - i;
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t *p = px + ((size_t)y * w + x) * 4;
            uint8_t bgr[3] = {p[2], p[1], p[0]};
            fwrite(bgr, 1, 3, f);
        }
        fwrite("\0\0\0", 1, pad, f);
    }
    fclose(f);
    free(px);
    LOGI(SUB_GPU, "screenshot saved: %s", path);
}

static void show_frame(uint32_t texture);
static void show_image(const image *im);

static void image_fit(image *im, int w, int h)
{
    if (im->tex && im->w == w && im->h == h) return;
    if (im->fbo) pen_glDeleteFramebuffers(1, &im->fbo);
    if (im->tex) pen_glDeleteTextures(1, &im->tex);
    pen_glCreateTextures(GL_TEXTURE_2D, 1, &im->tex);
    pen_glTextureStorage2D(im->tex, 1, GL_RGBA8, w, h);
    pen_glCreateFramebuffers(1, &im->fbo);
    pen_glNamedFramebufferTexture(im->fbo, GL_COLOR_ATTACHMENT0, im->tex, 0);
    im->w = w;
    im->h = h;
}

static void image_take(image *im, gtex *t)
{
    int s = tex_scale(t), w = tex_w(t), h = (int)t->info.h * s;
    gl_kept kept;
    keep_state(&kept);
    pen_glDisable(GL_SCISSOR_TEST);   /* blits are clipped by it */
    image_fit(im, w, h);
    if (!t->read_fbo) {
        pen_glCreateFramebuffers(1, &t->read_fbo);
        pen_glNamedFramebufferTexture(t->read_fbo, GL_COLOR_ATTACHMENT0, t->tex, 0);
    }
    pen_glBlitNamedFramebuffer(t->read_fbo, im->fbo, 0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    restore_state(&kept);
}

/* How many in-between frames each game frame gets (0: the game's own rate). */
/* development: PEN_SCREENSHOT_EVERY=<n> saves every n-th frame; with PEN_SCREENSHOT_FROM=<frame>,
   only PEN_SCREENSHOT_COUNT of them (default 4) from there */
static bool shot_due(unsigned frame)
{
    const char *every = getenv("PEN_SCREENSHOT_EVERY"), *from = getenv("PEN_SCREENSHOT_FROM"), *count = getenv("PEN_SCREENSHOT_COUNT");
    unsigned e = every ? (unsigned)atoi(every) : 0, f = from ? (unsigned)atoi(from) : 0, c = count ? (unsigned)atoi(count) : 4;
    if (!e || frame % e) return false;
    return !from || (frame >= f && frame < f + c * e);
}

/* The in-between frames are drawn while the game waits for its frame to be presented, so they take
   time from it: as many as the setting asks only while the game keeps its own pace. mid_cap drops by
   one when the game falls behind and comes back, more and more slowly, when it has kept its pace. */
static int mid_cap = MAX_MIDS;
static unsigned mid_slow, mid_steady, mid_hold, mid_patience = 120;   /* mid_hold: frames the measure needs to settle */

static double game_nominal_fps(void)
{
    double measured = 1e9 / (double)frame_ns;
    /* its nominal rate: a game that slows down mustn't be given more frames to draw */
    return measured > 45 ? 60 : measured > 25 ? 30 : 20;
}

/* The game's rate for the overlay ("Original (60 fps)"): its nominal rate, taken only once the game has
   kept to another one for 2 seconds, so a moment's slowdown never shows as 59. */
static int game_rate, game_rate_next, game_rate_frames;

static void game_rate_update(void)
{
    int r = (int)game_nominal_fps();
    if (!game_rate) game_rate = r;
    if (r == game_rate) { game_rate_frames = 0; return; }
    if (r != game_rate_next) { game_rate_next = r; game_rate_frames = 0; }
    if (++game_rate_frames >= 2 * r) { game_rate = r; game_rate_frames = 0; }
}

static int mids_asked(void)
{
    int target = target_fps, k;
    if (!target) return 0;
    if (display_hz > 0 && target > display_hz + 2) target = display_hz;   /* the screen can't show more */
    k = (int)((double)target / game_nominal_fps() + 0.5) - 1;
    return k < 0 ? 0 : k > MAX_MIDS ? MAX_MIDS : k;
}

static int mids_wanted(void)
{
    int k = mids_asked();
    return k < mid_cap ? k : mid_cap;
}

/* Once per game frame: is the game keeping its pace with this many in-between frames? */
static void mids_pace(void)
{
    int asked = mids_asked();
    if (!asked) return;
    if (mid_hold) { mid_hold--; return; }
    if (1e9 / (double)frame_ns < game_nominal_fps() * 0.96) {
        mid_steady = 0;
        if (++mid_slow >= 20 && mid_cap > 0 && mids_wanted() > 0) {
            mid_cap = mids_wanted() - 1;
            mid_slow = 0;
            mid_hold = 48;   /* frame_ns averages 16 frames */
            mid_patience = mid_patience < 1920 ? mid_patience * 2 : 3840;   /* each step back, tried again later */
            LOGI(SUB_GPU, "in-between frames: the game falls behind, %d per frame now", mid_cap);
        }
    } else {
        mid_slow = 0;
        if (++mid_steady >= mid_patience && mid_cap < asked) {
            mid_cap++;
            mid_steady = 0;
            mid_hold = 48;
            LOGI(SUB_GPU, "in-between frames: the game keeps its pace, trying %d per frame", mid_cap);
        }
    }
}

/* After the game's frame is drawn: the in-between frames, replayed from the record, then the
   frame itself; the first is shown now, the rest spread over the game's frame time. False when
   there's nothing to blend from (the game frame is shown as usual). */
static bool present_with_mids(uint32_t texture)
{
    frame_rec *cur = &recs[rec_cur], *prev = &recs[rec_cur ^ 1];
    gtex *t = texture_get(texture);
    int k = mids_wanted();
    uint64_t now = pen_now_ns();
    bool trace = stats.trace_frame;
    if (!k || !t || cur->broken || !prev->valid || prev->broken || !cur->nlists) return false;
    image_take(&held, t);
    match_prepare();
    now = pen_now_ns();
    stats.trace_frame = false;
    for (int i = 0; i < k; i++) {
        mid_pass = true;
        mid_f = (float)(i + 1) / (float)(k + 1);
        mid_up = 0;
        dmap_reset(&cnt_exact, cur->ndraws > prev->ndraws ? cur->ndraws : prev->ndraws);
        dmap_reset(&cnt_loose, cur->ndraws > prev->ndraws ? cur->ndraws : prev->ndraws);
        for (int l = 0; l < cur->nlists; l++) replay(&cur->lists[l]);
        mid_pass = false;
        image_take(&mids[i], t);
    }
    stats.trace_frame = trace;
    istats.replay_ns += pen_now_ns() - now;
    {   /* development: PEN_SCREENSHOT_MID=<file.bmp> saves the first in-between frame with the frame's screenshots */
        const char *path = getenv("PEN_SCREENSHOT_MID");
        if (path && shot_due(frame_number)) {
            char numbered[600];
            snprintf(numbered, sizeof numbered, "%.*s_%05u.bmp", (int)(strlen(path) > 4 ? strlen(path) - 4 : strlen(path)), path,
                     frame_number);
            save_image_bmp(&mids[0], numbered);
        }
    }
    nqueue = 0;
    now = pen_now_ns();
    for (int i = 1; i <= k; i++) {
        queue[nqueue].im = i < k ? &mids[i] : &held;
        queue[nqueue].due = now + frame_ns * (uint64_t)i / (uint64_t)(k + 1);
        nqueue++;
    }
    show_image(&mids[0]);
    return true;
}

/* Shows the queued frames that are due; returns how long until the next one (0: none queued). */
static uint64_t show_due(uint64_t now)
{
    while (nqueue && queue[0].due <= now) {
        gl_kept kept;
        keep_state(&kept);
        show_image(queue[0].im);
        restore_state(&kept);
        memmove(queue, queue + 1, (size_t)--nqueue * sizeof *queue);
    }
    return nqueue ? queue[0].due - now : 0;
}

static void rec_reset(void);

/* The Aspect Ratio or Internal Resolution setting changed in play: every render target made again at
   its new size, its picture copied across (some, like the font sheets in colours, are drawn once);
   the framebuffers that held them rebuilt, the shaders compiled again for the new scale. Between
   game frames, so no frame mixes two sizes. */
static void remake_targets(void)
{
    int n = 0;
    bool rescale = scale_want != res_scale;
    wide_x = wide_want;
    res_scale = scale_want;
    for (uint32_t i = 0; i < textures.cap; i++) {
        gtex *t = textures.vals[i];
        GLuint old, from, to;
        int ow, oh;
        bool w;
        if (!t || !t->scale || t->target != GL_TEXTURE_2D) continue;   /* not (yet) a render target */
        w = wide_x > 1.0f && t->info.w >= 1280 && t->info.w * 9 == t->info.h * 16;
        if (!rescale && !w && !t->wide) continue;
        ow = tex_w(t);
        oh = (int)t->info.h * tex_scale(t);
        old = t->tex;
        t->wide = w;
        t->scale = res_scale;
        if (t->read_fbo) pen_glDeleteFramebuffers(1, &t->read_fbo);
        t->read_fbo = 0;
        pen_glCreateTextures(GL_TEXTURE_2D, 1, &t->tex);
        pen_glTextureStorage2D(t->tex, (GLsizei)t->info.levels, t->fmt.internal, (GLsizei)tex_w(t), (GLsizei)(t->info.h * (uint32_t)tex_scale(t)));
        pen_glTextureParameteri(t->tex, GL_TEXTURE_MAX_LEVEL, (GLint)t->info.levels - 1);
        if (t->fmt.format != GL_DEPTH_STENCIL && t->fmt.format != GL_DEPTH_COMPONENT) {
            pen_glCreateFramebuffers(1, &from);
            pen_glCreateFramebuffers(1, &to);
            pen_glNamedFramebufferTexture(from, GL_COLOR_ATTACHMENT0, old, 0);
            pen_glNamedFramebufferTexture(to, GL_COLOR_ATTACHMENT0, t->tex, 0);
            pen_glBlitNamedFramebuffer(from, to, 0, 0, ow, oh, 0, 0, tex_w(t), (GLint)t->info.h * tex_scale(t), GL_COLOR_BUFFER_BIT, GL_NEAREST);
            pen_glDeleteFramebuffers(1, &from);
            pen_glDeleteFramebuffers(1, &to);
        }
        pen_glDeleteTextures(1, &old);
        n++;
    }
    for (int i = 0; i < nfbos; i++) pen_glDeleteFramebuffers(1, &fbos[i].fbo);
    nfbos = 0;
    for (int k = 0; k < STAGES * GLSL_BINDINGS_PER_STAGE; k++)   /* still bound under their old names */
        if (unit_texture[k]) pen_glBindTextureUnit((GLuint)k, unit_texture[k]->tex);
    if (rescale)   /* compiled again at their next use (PEN_RES_SCALE, pen_FragCoord, Sharp Text) */
        for (uint32_t i = 0; i < programs.cap; i++)
            if (programs.vals[i]) ((gprog *)programs.vals[i])->stage = -1;
    nqueue = 0;   /* in-between frames made at the old size; the records hold no pictures, so they stay */
    st.scale = 0;   /* the viewport and scissor follow */
    bind_targets();
    pen_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, st.fbo);
    LOGI(SUB_GPU, "render targets made again: %d, at %dx and %.4f times 16:9", n, res_scale, (double)wide_x);
}

static void present(uint32_t texture)
{
    static unsigned frame;
    uint64_t now = pen_now_ns();
    if (wide_want != wide_x || scale_want != res_scale) remake_targets();
    if (nqueue) show_image(queue[nqueue - 1].im);   /* the game is early: its last frame, now */
    nqueue = 0;
    if (last_present_ns && now - last_present_ns < 100000000u)   /* (a pause isn't a frame time) */
        frame_ns = (frame_ns * 15 + (now - last_present_ns)) / 16;
    last_present_ns = now;
    if (frame_ns) game_rate_update();
    frame++;
    frame_number = frame;
    stats.command = "present";
    stats.busiest_last = stats.busiest;
    stats.busiest_draws = 0;
    if (stats.trace_frame) LOGI(SUB_GPU, "  present texture 0x%08X", texture);
    stats.trace_frame = frame + 1 == (getenv("PEN_TRACE_FRAME") ? (unsigned)atoi(getenv("PEN_TRACE_FRAME")) : 120u);   /* trace the frame after this one */
    if (frame % 60 == 0) {
        LOGI(SUB_GPU, "frames %u-%u: %u draws, skipped %u (precompiled program), %u (program failed), %u (no vertex program)",
             frame - 59, frame, stats.draws, stats.no_program, stats.bad_program, stats.no_vertex);
        stats.draws = stats.no_program = stats.bad_program = stats.no_vertex = 0;
        display_hz = win_refresh_rate();
        if (getenv("PEN_PROFILE_REPLAY")) prof_log();
        if (target_fps)
            LOGI(SUB_GPU, "in-between frames: game at %.1f fps, display %d Hz, %d per frame; draws matched %u (+%u by program), %u not; "
                 "uniform blocks blended %u, too far apart %u; replaying %.2f ms (the game's own %.2f), showing %.2f ms a frame; %u ring laps (%.1f ms waiting for the GPU), %.1f MB uploaded", 1e9 / (double)frame_ns, display_hz,
                 mids_wanted(), istats.exact, istats.loose, istats.none, istats.blended, istats.rejected, istats.replay_ns / 60e6,
                 istats.real_ns / 60e6, istats.swap_ns / 60e6, istats.wraps, istats.wrap_ns / 1e6, istats.uploaded / 1e6);
        memset(&istats, 0, sizeof istats);
    }
    {
        const char *path = getenv("PEN_SCREENSHOT"), *want = getenv("PEN_SCREENSHOT_FRAME");
        const char *which = getenv("PEN_SCREENSHOT_TEXTURE");   /* another texture, by guest address (hex) */
        uint32_t pick = !which ? texture : strcmp(which, "scene") == 0 ? stats.busiest_last : (uint32_t)strtoul(which, NULL, 16);
        gtex *st_tex = path ? amap_get(&textures, pick) : NULL;
        const char *every = getenv("PEN_SCREENSHOT_EVERY");   /* or every n frames: <file>_<frame>.bmp */
        if (st_tex && every && shot_due(frame)) {
            char numbered[600];
            snprintf(numbered, sizeof numbered, "%.*s_%05u.bmp", (int)(strlen(path) > 4 ? strlen(path) - 4 : strlen(path)), path, frame);
            save_bmp(st_tex, numbered);
        } else if (st_tex && !every && frame == (want ? (unsigned)atoi(want) : 300u)) {
            save_bmp(st_tex, path);
        }
    }
    if (target_fps && !getenv("PEN_DETERMINISTIC")) mids_pace();   /* (a fixed clock: runs can't depend on the machine's speed) */
    last_texture = texture;   /* the game's newest frame, also when it's shown through in-between frames (renderer_refresh) */
    if (!present_with_mids(texture)) show_frame(texture);
    {   /* this frame becomes the one the next in-between frames blend from */
        recs[rec_cur].valid = true;
        rec_cur ^= 1;
        rec_serial++;
        rec_clear(&recs[rec_cur]);
    }
}

/* ---- the in-game menu over the picture ---- */

static GLuint overlay_tex, overlay_fbo;
static int overlay_w, overlay_h;
static bool overlay_on, smooth = true;

void renderer_set_overlay(const uint8_t *rgba, int w, int h)
{
    if (!rgba || w <= 0 || h <= 0) {
        overlay_on = false;
        return;
    }
    if (!overlay_tex || w != overlay_w || h != overlay_h) {
        if (overlay_fbo) pen_glDeleteFramebuffers(1, &overlay_fbo);
        if (overlay_tex) pen_glDeleteTextures(1, &overlay_tex);
        pen_glCreateTextures(GL_TEXTURE_2D, 1, &overlay_tex);
        pen_glTextureStorage2D(overlay_tex, 1, GL_RGBA8, w, h);
        pen_glCreateFramebuffers(1, &overlay_fbo);
        pen_glNamedFramebufferTexture(overlay_fbo, GL_COLOR_ATTACHMENT0, overlay_tex, 0);
        overlay_w = w;
        overlay_h = h;
    }
    pen_glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    pen_glTextureSubImage2D(overlay_tex, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    overlay_on = true;
}

/* The in-game overlay (ui/overlay.h): a dim over the whole window, then its panel, a straight-alpha
   layer shown 1:1. Drawn with a program of its own after the game's picture; the state it changes that
   the game's commands rely on is put back. */
static GLuint layer_tex, layer_vs, layer_fs, layer_pipe, layer_vao, layer_sampler;
static int layer_tw, layer_th;
static struct { bool on; int x, y, w, h; float dim[4]; } layer;
static char capture_path[1024];   /* save the next frame shown, as shown (renderer_capture_next) */

static bool layer_programs(void)
{
    static const char vs[] =
        "#version 450\n"
        "out gl_PerVertex { vec4 gl_Position; };\n"
        "layout(location = 0) uniform vec4 rect;   /* left, top, right, bottom in clip space */\n"
        "layout(location = 0) out vec2 uv;\n"
        "void main() {\n"
        "    vec2 t = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));\n"
        "    uv = t;\n"
        "    gl_Position = vec4(mix(rect.x, rect.z, t.x), mix(rect.y, rect.w, t.y), 0.0, 1.0);\n"
        "}\n";
    static const char fs[] =
        "#version 450\n"
        "layout(location = 0) in vec2 uv;\n"
        "layout(location = 0) out vec4 o;\n"
        "layout(location = 0) uniform vec4 color;   /* alpha below 0: the layer instead */\n"
        "layout(binding = 0) uniform sampler2D layer;\n"
        "void main() { o = color.a >= 0.0 ? color : texture(layer, uv); }\n";
    const GLchar *s[1];
    GLint ok = 0, ok2 = 0;
    if (layer_pipe) return true;
    s[0] = vs;
    layer_vs = pen_glCreateShaderProgramv(GL_VERTEX_SHADER, 1, s);
    s[0] = fs;
    layer_fs = pen_glCreateShaderProgramv(GL_FRAGMENT_SHADER, 1, s);
    pen_glGetProgramiv(layer_vs, GL_LINK_STATUS, &ok);
    pen_glGetProgramiv(layer_fs, GL_LINK_STATUS, &ok2);
    if (!ok || !ok2) {
        char log[1024] = "";
        pen_glGetProgramInfoLog(ok ? layer_fs : layer_vs, sizeof log, NULL, log);
        LOGW(SUB_GPU, "the overlay's program doesn't compile: %s", log);
        return false;
    }
    pen_glCreateProgramPipelines(1, &layer_pipe);
    pen_glUseProgramStages(layer_pipe, GL_VERTEX_SHADER_BIT, layer_vs);
    pen_glUseProgramStages(layer_pipe, GL_FRAGMENT_SHADER_BIT, layer_fs);
    pen_glCreateVertexArrays(1, &layer_vao);
    pen_glCreateSamplers(1, &layer_sampler);
    pen_glSamplerParameteri(layer_sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    pen_glSamplerParameteri(layer_sampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    pen_glSamplerParameteri(layer_sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    pen_glSamplerParameteri(layer_sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return true;
}

void renderer_set_overlay_layer(const uint8_t *rgba, int x, int y, int w, int h, const uint8_t dim[4], bool changed)
{
    if (!rgba || w <= 0 || h <= 0) {
        /* closed: the texture goes too, so a closed overlay holds no video memory */
        layer.on = false;
        if (layer_tex) pen_glDeleteTextures(1, &layer_tex);
        layer_tex = 0;
        return;
    }
    if (!layer_tex || w != layer_tw || h != layer_th) {
        if (layer_tex) pen_glDeleteTextures(1, &layer_tex);
        pen_glCreateTextures(GL_TEXTURE_2D, 1, &layer_tex);
        pen_glTextureStorage2D(layer_tex, 1, GL_RGBA8, w, h);
        layer_tw = w;
        layer_th = h;
        changed = true;
    }
    if (changed) {
        pen_glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        pen_glTextureSubImage2D(layer_tex, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    }
    layer.on = true;
    layer.x = x;
    layer.y = y;
    layer.w = w;
    layer.h = h;
    for (int i = 0; i < 4; i++) layer.dim[i] = dim ? dim[i] / 255.0f : 0;
}

/* On the window's framebuffer (bound), w x h pixels. The clip space has its origin at the upper left
   (glClipControl in renderer_init), so y = -1 is the window's top row. */
static void draw_layer(int w, int h)
{
    GLboolean blend = pen_glIsEnabled(GL_BLEND), depth = pen_glIsEnabled(GL_DEPTH_TEST),
              stencil = pen_glIsEnabled(GL_STENCIL_TEST), cull = pen_glIsEnabled(GL_CULL_FACE);
    float l = -1 + 2.0f * (float)layer.x / (float)w, t = -1 + 2.0f * (float)layer.y / (float)h;
    float r = -1 + 2.0f * (float)(layer.x + layer.w) / (float)w, b = -1 + 2.0f * (float)(layer.y + layer.h) / (float)h;
    if (!layer_programs()) return;
    pen_glDisable(GL_DEPTH_TEST);
    pen_glDisable(GL_STENCIL_TEST);
    pen_glDisable(GL_CULL_FACE);
    pen_glEnablei(GL_BLEND, 0);
    pen_glBlendFuncSeparatei(0, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    pen_glBlendEquationSeparatei(0, GL_FUNC_ADD, GL_FUNC_ADD);
    pen_glViewportIndexedf(0, 0, 0, (float)w, (float)h);
    pen_glBindVertexArray(layer_vao);
    pen_glBindProgramPipeline(layer_pipe);
    if (layer.dim[3] > 0) {
        pen_glProgramUniform4f(layer_vs, 0, -1, -1, 1, 1);
        pen_glProgramUniform4f(layer_fs, 0, layer.dim[0], layer.dim[1], layer.dim[2], layer.dim[3]);
        pen_glDrawArraysInstancedBaseInstance(GL_TRIANGLE_STRIP, 0, 4, 1, 0);
    }
    pen_glBindTextureUnit(0, layer_tex);
    pen_glBindSampler(0, layer_sampler);
    pen_glProgramUniform4f(layer_vs, 0, l, t, r, b);
    pen_glProgramUniform4f(layer_fs, 0, 0, 0, 0, -1);
    pen_glDrawArraysInstancedBaseInstance(GL_TRIANGLE_STRIP, 0, 4, 1, 0);
    /* back as the game had them */
    if (!blend) pen_glDisablei(GL_BLEND, 0);
    if (depth) pen_glEnable(GL_DEPTH_TEST);
    if (stencil) pen_glEnable(GL_STENCIL_TEST);
    if (cull) pen_glEnable(GL_CULL_FACE);
    pen_glBindTextureUnit(0, 0);
    pen_glBindSampler(0, 0);
    pen_glBindVertexArray(st.vao);
    pen_glBindProgramPipeline(st.pipeline);
    apply_viewport();
}

void renderer_capture_next(const char *path)
{
    snprintf(capture_path, sizeof capture_path, "%s", path ? path : "");
}

/* The window as shown, before the swap (development screenshots of the overlay over the game). */
static void capture_window(int w, int h)
{
    uint8_t *px = malloc((size_t)w * h * 4);
    if (!px) return;
    pen_glPixelStorei(GL_PACK_ALIGNMENT, 4);
    pen_glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    pen_glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    save_rgba_bmp(px, (uint32_t)w, (uint32_t)h, true, capture_path);
    capture_path[0] = 0;
}

void renderer_set_smooth(bool on) { smooth = on; }

void renderer_set_sharp(int mode)
{
    sharp_mode = mode == SHARP_OFF || mode == SHARP_ALL ? mode : SHARP_TEXT;
    if (getenv("PEN_SHARPEN")) sharp_mode = atoi(getenv("PEN_SHARPEN"));   /* development: 0, 1 text, 2 every sheet */
}

void renderer_reload_sheets(void)
{
    for (uint32_t i = 0; i < textures.cap; i++) {
        gtex *t = textures.vals[i];
        if (t && !t->rendered && t->fmt.internal == GL_R8UI) t->hash = 0;   /* refresh_texture uploads it again */
    }
}

void renderer_set_scale(int scale)
{
    scale_want = scale < 1 ? 1 : scale > 2 ? 2 : scale;
    if (!textures.n) res_scale = scale_want;   /* before the game made anything */
}

void renderer_set_aspect(int w, int h)
{
    wide_want = w > 0 && h > 0 && w * 9 > h * 16 ? (float)w * 9.0f / ((float)h * 16.0f) : 1.0f;
    if (!textures.n) wide_x = wide_want;   /* before the game made anything */
}

/* A picture setting changed while the game is paused (the menu is open): its last frame drawn again
   from the record, with the new settings, as an in-between frame with nothing to blend. */
static bool refresh(void);

/* The game is held (the menu): its other threads still run and may make NVN calls, and the replay
   reads NVN's objects, so it takes the kernel lock as renderer_service does (not for the swap). */
bool renderer_refresh(void)
{
    pen_mutex *klock = kernel_host_wait_lock();
    bool ok;
    if (klock) pen_mutex_lock(klock);
    service_klock = klock;
    ok = refresh();
    service_klock = NULL;
    if (klock) pen_mutex_unlock(klock);
    return ok;
}

static bool refresh(void)
{
    frame_rec *last = &recs[rec_cur ^ 1];
    gl_kept kept;
    if (wide_want != wide_x || scale_want != res_scale) remake_targets();
    if (!last_texture || !last->valid || last->broken || !last->nlists) {
        LOGD(SUB_GPU, "refresh: no frame to draw again (texture %u, valid %d, broken %d, lists %d)", last_texture,
             last->valid, last->broken, last->nlists);
        renderer_redraw();
        return false;
    }
    keep_state(&kept);
    rec_cur ^= 1;   /* the last frame as the one replayed (mid_f 1: nothing of the other is blended in) */
    match_prepare();
    dmap_reset(&cnt_exact, last->ndraws);
    dmap_reset(&cnt_loose, last->ndraws);
    mid_pass = true;
    mid_f = 1.0f;
    mid_up = 0;
    for (int l = 0; l < last->nlists; l++) replay(&last->lists[l]);
    mid_pass = false;
    rec_cur ^= 1;
    restore_state(&kept);
    nqueue = 0;
    if (getenv("PEN_SCREENSHOT_REFRESH")) {   /* development: the frame as drawn again */
        gtex *t = texture_get(last_texture);
        if (t) save_bmp(t, getenv("PEN_SCREENSHOT_REFRESH"));
    }
    show_frame(last_texture);
    return true;
}

void renderer_redraw(void)
{
    pen_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    if (last_image) show_image(last_image);
    else show_frame(last_texture);
}

static void rec_reset(void)
{
    rec_free(&recs[0]);
    rec_free(&recs[1]);
    rec_cur = 0;
    rec_serial++;
    nqueue = 0;
}

void renderer_set_frame_rate(int fps)
{
    if (fps == target_fps) return;
    target_fps = fps < 0 ? 0 : fps;
    mid_cap = MAX_MIDS;
    mid_slow = mid_steady = mid_hold = 0;
    mid_patience = 120;
    rec_reset();
    LOGI(SUB_GPU, "frame rate: %s", fps ? "in-between frames on" : "the game's own");
}

int renderer_game_fps(void) { return game_rate; }

static void blit_and_swap(GLuint read_fbo, int src_w, int src_h);

/* Shows a frame the renderer made (in-between, or held back). */
static void show_image(const image *im)
{
    uint64_t t0 = pen_now_ns();
    last_image = im;
    blit_and_swap(im->fbo, im->w, im->h);
    istats.swap_ns += pen_now_ns() - t0;
}

/* Shows a game frame: its picture fitted to the window, then the menu if it's open. */
static void show_frame(uint32_t texture)
{
    gtex *t = texture_get(texture);
    int ts = tex_scale(t);
    last_texture = texture;
    last_image = NULL;
    if (t && !t->read_fbo) {
        pen_glCreateFramebuffers(1, &t->read_fbo);
        pen_glNamedFramebufferTexture(t->read_fbo, GL_COLOR_ATTACHMENT0, t->tex, 0);
    }
    blit_and_swap(t ? t->read_fbo : 0, t ? tex_w(t) : 0, t ? (int)t->info.h * ts : 0);
}

static void blit_and_swap(GLuint read_fbo, int src_w, int src_h)
{
    int w, h, dx, dy, dw, dh;
    static const float black[4] = {0, 0, 0, 1};
    win_drawable_size(&w, &h);
    pen_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    pen_glDisable(GL_SCISSOR_TEST);
    pen_glColorMaski(0, 1, 1, 1, 1);
    pen_glClearNamedFramebufferfv(0, GL_COLOR, 0, black);
    if (read_fbo && src_w > 0 && src_h > 0 && w > 0 && h > 0) {
        /* fit, keeping the aspect ratio; the game's rows run top-down, so flip */
        if ((int64_t)w * src_h > (int64_t)h * src_w) { dh = h; dw = (int)((int64_t)h * src_w / src_h); }
        else { dw = w; dh = (int)((int64_t)w * src_h / src_w); }
        dx = (w - dw) / 2;
        dy = (h - dh) / 2;
        pen_glBlitNamedFramebuffer(read_fbo, 0, 0, src_h, src_w, 0, dx, dy, dx + dw, dy + dh, GL_COLOR_BUFFER_BIT,
                                   smooth ? GL_LINEAR : GL_NEAREST);
    }
    if (overlay_on && w > 0 && h > 0) {
        /* centred, as large as fits in 90% of the window; the canvas rows run top-down */
        double s = 0.9 * w / overlay_w < 0.9 * h / overlay_h ? 0.9 * w / overlay_w : 0.9 * h / overlay_h;
        int ow = (int)(overlay_w * s), oh = (int)(overlay_h * s), ox = (w - ow) / 2, oy = (h - oh) / 2;
        pen_glBlitNamedFramebuffer(overlay_fbo, 0, 0, overlay_h, overlay_w, 0, ox, oy, ox + ow, oy + oh, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    }
    if (layer.on && w > 0 && h > 0) draw_layer(w, h);
    if (capture_path[0] && w > 0 && h > 0) capture_window(w, h);
    if (service_klock) pen_mutex_unlock(service_klock);   /* the swap waits for vsync: no guest calls wait on it */
    win_swap();
    if (service_klock) pen_mutex_lock(service_klock);
    pen_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, st.fbo);
}

static void PEN_GLAPI gl_debug(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const GLchar *message,
                               const void *user)
{
    (void)source; (void)type; (void)id; (void)length; (void)user;
    if (severity == GL_DEBUG_SEVERITY_HIGH) {
        static unsigned count;
        if (++count <= 20)
            LOGW(SUB_GPU, "OpenGL (during %s): %s", stats.command ? stats.command : "present", message);
    }
}

bool renderer_init(char *msg, size_t cap)
{
    const char *missing = gl_load((gl_proc(*)(const char *))win_gl_proc);
    static const nvn_backend be = {NULL, be_submit, be_present, be_texture_written};
    if (missing) {
        snprintf(msg, cap, "OpenGL 4.5 function %s is missing", missing);
        return false;
    }
    LOGI(SUB_GPU, "OpenGL: %s / %s / %s", (const char *)pen_glGetString(GL_VENDOR), (const char *)pen_glGetString(GL_RENDERER),
         (const char *)pen_glGetString(GL_VERSION));
    pen_glDebugMessageCallback(gl_debug, NULL);
    pen_glEnable(GL_DEBUG_OUTPUT);
    if (!getenv("PEN_GL_ASYNC")) pen_glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    /* the game uses an upper-left window origin and a 0..1 depth range (nvnDeviceSetWindowOriginMode(1),
       nvnDeviceSetDepthMode(1)) */
    pen_glClipControl(GL_UPPER_LEFT, GL_ZERO_TO_ONE);
    pen_glCreateVertexArrays(1, &st.vao);
    pen_glCreateProgramPipelines(1, &st.pipeline);
    pen_glCreateBuffers(1, &ring);
    pen_glNamedBufferStorage(ring, RING_SIZE, NULL, GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT);
    ring_ptr = pen_glMapNamedBufferRange(ring, 0, RING_SIZE, GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT);
    if (!ring_ptr) {
        snprintf(msg, cap, "can't map the streaming buffer");
        return false;
    }
    pen_glVertexArrayElementBuffer(st.vao, ring);
    pen_mutex_init(&mb.m);
    pen_cond_init(&mb.cv);
    nvn_set_backend(&be);
    return true;
}

void renderer_service(int timeout_ms)
{
    pen_mutex *klock;
    int req;
    uint32_t dirty[512];
    int ndirty;
    bool all;
    uint64_t wait = (uint64_t)timeout_ms * 1000000u, next = nqueue ? show_due(pen_now_ns()) : 0;
    if (next && next < wait) wait = next;
    pen_mutex_lock(&mb.m);
    if (mb.req == REQ_NONE || mb.done)
        pen_cond_wait_ns(&mb.cv, &mb.m, wait);
    if (mb.req == REQ_NONE || mb.done) {
        pen_mutex_unlock(&mb.m);
        if (nqueue) show_due(pen_now_ns());
        return;
    }
    req = mb.req;
    klock = mb.klock;
    ndirty = mb.ndirty;
    memcpy(dirty, mb.dirty, (size_t)ndirty * sizeof *dirty);
    all = mb.all_dirty;
    mb.ndirty = 0;
    mb.all_dirty = false;
    pen_mutex_unlock(&mb.m);
    if (klock) pen_mutex_lock(klock);   /* NVN's objects and guest memory, as the requester had them */
    service_klock = klock;

    /* textures the CPU wrote since the last request */
    for (int i = 0; i < ndirty; i++) {
        gtex *t = amap_get(&textures, dirty[i]);
        if (t) upload_texture(t);
    }
    if (all)
        for (uint32_t i = 0; i < textures.cap; i++)
            if (textures.vals[i]) upload_texture(textures.vals[i]);

    if (req == REQ_SUBMIT) {
        uint64_t t0 = pen_now_ns();
        replay(mb.list);
        istats.real_ns += pen_now_ns() - t0;
    }
    else if (req == REQ_PRESENT) present(mb.texture);
    service_klock = NULL;
    if (klock) pen_mutex_unlock(klock);

    pen_mutex_lock(&mb.m);
    mb.done = true;
    pen_cond_broadcast(&mb.cv);
    pen_mutex_unlock(&mb.m);
}

void renderer_shutdown(void)
{
    nvn_set_backend(NULL);
    pen_mutex_lock(&mb.m);
    mb.closing = true;
    pen_cond_broadcast(&mb.cv);
    pen_mutex_unlock(&mb.m);
}

bool renderer_save_screen(const char *path)
{
    gtex *t = last_image ? NULL : amap_get(&textures, last_texture);
    if (last_image) save_image_bmp(last_image, path);   /* in-between frames on: the image shown */
    else if (t) save_bmp(t, path);                      /* else the game's texture itself */
    return last_image || t;
}
