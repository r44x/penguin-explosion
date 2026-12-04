/* NVN, written here. The game treats NVN structures as opaque storage it allocates; their state
   lives on the host, keyed by the structure's guest address. Builders and state objects
   (nvnXBuilderSetY, nvnXStateSetY) are handled generically: a setter records its arguments
   under its property name, SetDefaults clears them, and the Initialize functions read them. */
#include "gpu/nvn.h"

#include "core/log.h"
#include "gpu/maxwell_glsl.h"
#include "hos/hid_input.h"
#include "hos/kernel.h"
#include "hos/memory.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PROCS 1024
#define ARGS NVN_ARGS

typedef struct {
    char *name;
    uint32_t addr;
} proc;

static proc procs[MAX_PROCS];
static int nprocs;

/* ---- objects keyed by guest address ---- */


typedef struct nvn_obj {
    uint32_t addr;
    int nprops, cap;
    nvn_prop *props;
    void *host;             /* the object's own host state, by kind */
    void (*free_host)(void *);
    uint32_t state_id;      /* state objects: the id written into their first word */
} nvn_obj;

#define OBJ_BUCKETS 4096
static nvn_obj **buckets[OBJ_BUCKETS];
static int bucket_len[OBJ_BUCKETS];

static nvn_obj *obj_get(uint32_t addr, bool create)
{
    uint32_t b = (addr >> 3) % OBJ_BUCKETS;
    nvn_obj *o, **nb;
    for (int i = 0; i < bucket_len[b]; i++)
        if (buckets[b][i]->addr == addr)
            return buckets[b][i];
    if (!create || !(o = calloc(1, sizeof *o)))
        return NULL;
    if (!(nb = realloc(buckets[b], (size_t)(bucket_len[b] + 1) * sizeof *nb))) {
        free(o);
        return NULL;
    }
    o->addr = addr;
    buckets[b] = nb;
    buckets[b][bucket_len[b]++] = o;
    return o;
}

static void obj_clear(nvn_obj *o)
{
    if (o) o->nprops = 0;
}

static nvn_prop *prop_find(nvn_obj *o, const char *key)
{
    for (int i = 0; o && i < o->nprops; i++)
        if (strcmp(o->props[i].key, key) == 0)
            return &o->props[i];
    return NULL;
}

static void prop_set(nvn_obj *o, const char *key, const uint32_t *v)
{
    nvn_prop *p = prop_find(o, key);
    if (!p) {
        if (o->nprops == o->cap) {
            int cap = o->cap ? o->cap * 2 : 8;
            nvn_prop *np = realloc(o->props, (size_t)cap * sizeof *np);
            if (!np) return;
            o->props = np;
            o->cap = cap;
        }
        p = &o->props[o->nprops++];
        p->key = key;
    }
    memcpy(p->v, v, sizeof p->v);
}

/* A recorded property's first word (default if unset). Used by the Initialize functions. */
uint32_t nvn_prop_u32(uint32_t obj, const char *key, uint32_t def, int word)
{
    nvn_prop *p = prop_find(obj_get(obj, false), key);
    return p ? p->v[word] : def;
}

float nvn_prop_f32(uint32_t obj, const char *key, float def, int which)
{
    nvn_prop *p = prop_find(obj_get(obj, false), key);
    float f;
    if (!p) return def;
    memcpy(&f, &p->v[NVN_CORE_ARGS + which], 4);
    return f;
}

bool nvn_has_prop(uint32_t obj, const char *key)
{
    return prop_find(obj_get(obj, false), key) != NULL;
}

static nvn_backend backend;

void nvn_set_backend(const nvn_backend *b)
{
    if (b) backend = *b;
    else memset(&backend, 0, sizeof backend);
}

void nvn_reset(void)
{
    for (int i = 0; i < nprocs; i++)
        free(procs[i].name);
    nprocs = 0;
    for (int b = 0; b < OBJ_BUCKETS; b++) {
        for (int i = 0; i < bucket_len[b]; i++) {
            nvn_obj *o = buckets[b][i];
            if (o->free_host) o->free_host(o->host);
            free(o->props);
            free(o);
        }
        free(buckets[b]);
        buckets[b] = NULL;
        bucket_len[b] = 0;
    }
}

/* ---- generic builder and state functions ---- */

static void trace_call(hle_call *h)
{
    LOGT(SUB_GPU, "%s(%08X, %08X, %08X, %08X | %08X %08X)", h->name, h->c->r[0], h->c->r[1], h->c->r[2], h->c->r[3],
         hle_arg(h, 4), hle_arg(h, 5));
}

/* State objects (nvnXState*, 4 bytes and up) are copied by games as plain memory: Prinny 1 builds a
   table of colour and blend states, then copies one into the state it binds. Each state that is set
   here gets an id in its first word, so a copy leads back to the state that was set. */
#define STATE_MAGIC 0x5E000000u

static uint32_t *state_addrs;
static uint32_t state_count, state_cap;

static uint32_t state_original(uint32_t addr)
{
    uint32_t w;
    if (!mem_ok(addr, 4, MEM_R)) return addr;
    w = mem_rd32(addr);
    if ((w & 0xFF000000u) != STATE_MAGIC || (w & 0xFFFFFFu) >= state_count) return addr;
    return state_addrs[w & 0xFFFFFFu];
}

/* Before a setter changes the state at addr: a copy of another state starts from that state's
   properties (its bytes were the whole state); then addr gets its own id. */
static nvn_obj *state_own(uint32_t addr, bool from_copy)
{
    uint32_t orig = from_copy ? state_original(addr) : addr;
    nvn_obj *o = obj_get(addr, true);
    if (!o) return NULL;
    if (orig != addr) {
        nvn_obj *src = obj_get(orig, false);
        o->nprops = 0;
        for (int i = 0; src && i < src->nprops; i++)
            prop_set(o, src->props[i].key, src->props[i].v);
    }
    if (!o->state_id) {
        if (state_count == state_cap) {
            uint32_t cap = state_cap ? state_cap * 2 : 256, *n = realloc(state_addrs, cap * sizeof *n);
            if (!n || cap > 0x1000000u) return o;
            state_addrs = n;
            state_cap = cap;
        }
        state_addrs[state_count] = addr;
        o->state_id = STATE_MAGIC | state_count++;
    }
    if (mem_ok(addr, 4, MEM_W)) mem_wr32(addr, o->state_id);
    return o;
}

/* nvnXBuilderSetDefaults / nvnXStateSetDefaults (builder) */
static void generic_set_defaults(hle_call *h)
{
    trace_call(h);
    if (strstr(h->name, "StateSet")) obj_clear(state_own(h->c->r[0], false));
    else obj_clear(obj_get(h->c->r[0], true));
}

/* Properties whose first argument is an index or a face: kept per index, as "Name#i". */
static const char *indexed_key(const char *key, uint32_t index)
{
    static const char *const names[] = {"BlendEnable", "ChannelMask", "StencilFunc", "StencilOp", "StencilMask",
                                        "StencilValueMask", "StencilRef"};
    static char *interned[sizeof names / sizeof *names][8];
    for (size_t n = 0; n < sizeof names / sizeof *names; n++) {
        if (strcmp(key, names[n]) != 0) continue;
        if (index >= 8) return key;
        if (!interned[n][index]) {
            char *s = malloc(strlen(key) + 4);
            if (!s) return key;
            sprintf(s, "%s#%u", key, index);
            interned[n][index] = s;
        }
        return interned[n][index];
    }
    return key;
}

/* nvnXBuilderSetY / nvnXStateSetY (builder, args...) */
static void generic_set(hle_call *h)
{
    uint32_t v[ARGS];
    nvn_obj *o = strstr(h->name, "StateSet") ? state_own(h->c->r[0], true) : obj_get(h->c->r[0], true);
    trace_call(h);
    for (int i = 0; i < NVN_CORE_ARGS; i++)
        v[i] = hle_arg(h, i + 1);
    for (int i = 0; i < 4; i++)
        v[NVN_CORE_ARGS + i] = h->c->vfp.s[i];
    if (o)
        prop_set(o, indexed_key((const char *)h->user, v[0]), v);
}

/* ---- functions written one by one ---- */

typedef struct {
    const char *name;
    hle_fn fn;
} nvn_impl;

static void nvn_get_proc_address(hle_call *h);

/* Calls nobody has written yet: log the arguments, then stop with the name. */
static void unwritten(hle_call *h)
{
    trace_call(h);
    hle_unwritten(h);
}

static void ret_true(hle_call *h) { trace_call(h); h->c->r[0] = 1; }
static void ret_void(hle_call *h) { trace_call(h); }

/* nvnDeviceInitialize(NVNdevice *, const NVNdeviceBuilder *) -> NVNboolean */
static void device_initialize(hle_call *h)
{
    trace_call(h);
    LOGI(SUB_GPU, "NVN device created (flags 0x%X)", nvn_prop_u32(h->c->r[1], "Flags", 0, 0));
    obj_get(h->c->r[0], true);
    h->c->r[0] = 1;
}

/* Object properties the implementation sets itself (never touched by generic setters). */
static void obj_set(uint32_t addr, const char *key, uint32_t a, uint32_t b)
{
    nvn_obj *o = obj_get(addr, true);
    uint32_t v[ARGS] = {a, b};
    if (o) prop_set(o, key, v);
}

static void ret_u64(hle_call *h, uint64_t v)
{
    h->c->r[0] = (uint32_t)v;
    h->c->r[1] = (uint32_t)(v >> 32);
}

/* nvnDeviceGetInteger(const NVNdevice *, NVNdeviceInfo, int *value): values are added as the
   game's queries are identified; an unknown one stops with its number. */
static void device_get_integer(hle_call *h)
{
    /* Maxwell (GM20B) limits, by NVNdeviceInfo; the order is checked against what the game
       does with each value (see DESIGN.md). */
    static const struct { const char *what; int32_t v; } info_values[] = {
        {"API major version", 53},             /* 0 */
        {"API minor version", 311},            /* 1 */
        {"uniform buffer bindings per stage", 14},
        {"max uniform buffer size", 65536},
        {"uniform buffer alignment", 256},
        {"color buffer bindings", 8},          /* 5 */
        {"vertex buffer bindings", 16},
        {"transform feedback buffer bindings", 4},
        {"shader storage bindings per stage", 16},
        {"texture bindings per stage", 32},
        {"counter alignment", 16},             /* 10 */
        {"transform feedback buffer alignment", 4},
        {"transform feedback control alignment", 4},
        {"indirect draw alignment", 4},
        {"vertex attributes", 16},
        {"texture descriptor size", 32},       /* 15 */
        {"sampler descriptor size", 32},
        {"reserved texture descriptors", 256},
        {"reserved sampler descriptors", 256},
        {"command buffer command alignment", 4},
        {"command buffer control alignment", 8},   /* 20 */
        {"command buffer min command size", 0x10000},
        {"command buffer min control size", 0x400},
        /* 23 on: not yet confirmed by the game's use */
        {"shader scratch scale factor minimum", 1},
        {"shader scratch scale factor recommended", 1},
        {"shader scratch memory alignment", 0x20000},   /* 25 */
        {"shader scratch memory granularity", 0x20000},
        {"max texture anisotropy", 16},
        {"max compute work group size x", 1536},
        {"max compute work group size y", 1024},
        {"max compute work group size z", 64},          /* 30 */
        {"max compute work group threads", 1536},
        {"max compute dispatch x", 65535},
        {"max compute dispatch y", 65535},
        {"max compute dispatch z", 65535},
        {"image bindings per stage", 8},                /* 35 */
        {"max texture pool size", 1048576},
        {"max sampler pool size", 4096},
        {"max viewports", 16},
        {"memory pool texture page alignment", 4096},
        {"supports min/max filtering", 1},              /* 40 */
        {"supports stencil8", 1},
        {"supports ASTC", 1},
        {"L2 size", 262144},
        {"max texture levels", 15},
        {"max texture layers", 2048},                   /* 45 */
        {"glslc max GPU code major version", 1},
        {"glslc min GPU code major version", 1},
        {"glslc max GPU code minor version", 15},
        {"glslc min GPU code minor version", 5},
    };
    uint32_t info = h->c->r[1], out = h->c->r[2];
    trace_call(h);
    if (info >= sizeof info_values / sizeof *info_values) {
        char where[200];
        loader_describe(&h->k->img, h->c->r[14], where, sizeof where);
        h->k->stop_thread = h->t;
        kernel_stop(h->k, KS_UNWRITTEN, "nvnDeviceGetInteger: device info %u isn't identified yet (from %s)", info, where);
        return;
    }
    LOGD(SUB_GPU, "device info %u (%s) = %d", info, info_values[info].what, info_values[info].v);
    if (mem_ok(out, 4, MEM_W))
        mem_wr32(out, (uint32_t)info_values[info].v);
}

/* ---- memory pools: the storage is guest memory; its GPU address is its guest address ---- */

/* nvnMemoryPoolInitialize(pool, builder) -> NVNboolean */
static void pool_initialize(hle_call *h)
{
    uint32_t pool = h->c->r[0], b = h->c->r[1];
    uint32_t mem = nvn_prop_u32(b, "Storage", 0, 0), size = nvn_prop_u32(b, "Storage", 0, 1);
    trace_call(h);
    if (!mem || !size || !mem_ok(mem, size, MEM_R)) {
        LOGW(SUB_GPU, "memory pool with bad storage 0x%08X+0x%X", mem, size);
        h->c->r[0] = 0;
        return;
    }
    obj_set(pool, "PoolStorage", mem, size);
    obj_set(pool, "PoolFlags", nvn_prop_u32(b, "Flags", 0, 0), 0);
    LOGD(SUB_GPU, "memory pool 0x%08X: 0x%08X+0x%X flags 0x%X", pool, mem, size, nvn_prop_u32(b, "Flags", 0, 0));
    h->c->r[0] = 1;
}

static void pool_map(hle_call *h) { trace_call(h); h->c->r[0] = nvn_prop_u32(h->c->r[0], "PoolStorage", 0, 0); }
static void pool_address(hle_call *h) { trace_call(h); ret_u64(h, nvn_prop_u32(h->c->r[0], "PoolStorage", 0, 0)); }
static void pool_size(hle_call *h) { trace_call(h); h->c->r[0] = nvn_prop_u32(h->c->r[0], "PoolStorage", 0, 1); }
static void pool_flags(hle_call *h) { trace_call(h); h->c->r[0] = nvn_prop_u32(h->c->r[0], "PoolFlags", 0, 0); }

/* ---- buffers: a range of a pool ---- */

/* nvnBufferInitialize(buffer, builder) -> NVNboolean; builder Storage = (pool, offset, size) */
static void buffer_initialize(hle_call *h)
{
    uint32_t buf = h->c->r[0], b = h->c->r[1];
    uint32_t pool = nvn_prop_u32(b, "Storage", 0, 0), off = nvn_prop_u32(b, "Storage", 0, 1), size = nvn_prop_u32(b, "Storage", 0, 2);
    uint32_t base = nvn_prop_u32(pool, "PoolStorage", 0, 0);
    trace_call(h);
    if (!base) {
        LOGW(SUB_GPU, "buffer 0x%08X in an unknown memory pool 0x%08X", buf, pool);
        h->c->r[0] = 0;
        return;
    }
    obj_set(buf, "BufStorage", base + off, size);
    obj_set(buf, "BufPool", pool, off);
    h->c->r[0] = 1;
}

static void buffer_map(hle_call *h) { trace_call(h); h->c->r[0] = nvn_prop_u32(h->c->r[0], "BufStorage", 0, 0); }
static void buffer_address(hle_call *h) { trace_call(h); ret_u64(h, nvn_prop_u32(h->c->r[0], "BufStorage", 0, 0)); }
static void buffer_size(hle_call *h) { trace_call(h); h->c->r[0] = nvn_prop_u32(h->c->r[0], "BufStorage", 0, 1); }

/* ---- texture and sampler pools ---- */

/* nvn{Texture,Sampler}PoolInitialize(pool, memoryPool, offset, numDescriptors) -> NVNboolean */
static void desc_pool_initialize(hle_call *h)
{
    trace_call(h);
    obj_set(h->c->r[0], "DescPool", h->c->r[1], h->c->r[2]);
    obj_set(h->c->r[0], "DescCount", h->c->r[3], 0);
    h->c->r[0] = 1;
}

/* Sampler builders handed to nvnSamplerPoolRegisterSamplerBuilder often live on the stack: their
   properties are copied to a synthetic object (NVN_SAMPLER_SNAPSHOT + id). */
#define NVN_SAMPLER_SNAPSHOT 0xFF000000u

static void copy_props(uint32_t from, uint32_t to);

/* Texture and sampler pool entries: (pool, id) -> (object, view). Ids go up to the pool size
   (the game uses ids like 0x100F6). */
typedef struct {
    uint32_t pool, id, obj, view;
} pool_entry_t;

static pool_entry_t *entries;
static uint32_t entries_cap, entries_n;

static uint32_t entry_slot(uint32_t pool, uint32_t id)
{
    return ((pool * 2654435761u) ^ (id * 40503u)) & (entries_cap - 1);
}

static void entry_put(uint32_t pool, uint32_t id, uint32_t obj, uint32_t view)
{
    if ((entries_n + 1) * 2 > entries_cap) {
        pool_entry_t *old = entries;
        uint32_t old_cap = entries_cap;
        entries_cap = entries_cap ? entries_cap * 2 : 1024;
        entries = calloc(entries_cap, sizeof *entries);
        entries_n = 0;
        if (!entries) { entries = old; entries_cap = old_cap; return; }
        for (uint32_t i = 0; i < old_cap; i++)
            if (old[i].pool) entry_put(old[i].pool, old[i].id, old[i].obj, old[i].view);
        free(old);
    }
    for (uint32_t i = entry_slot(pool, id);; i = (i + 1) & (entries_cap - 1)) {
        if (!entries[i].pool || (entries[i].pool == pool && entries[i].id == id)) {
            if (!entries[i].pool) entries_n++;
            entries[i] = (pool_entry_t){pool, id, obj, view};
            return;
        }
    }
}

uint32_t nvn_pool_entry(uint32_t pool, uint32_t id, int word)
{
    if (!entries_cap || !pool) return 0;
    for (uint32_t i = entry_slot(pool, id);; i = (i + 1) & (entries_cap - 1)) {
        if (!entries[i].pool) return 0;
        if (entries[i].pool == pool && entries[i].id == id) return word ? entries[i].view : entries[i].obj;
    }
}

/* nvnTexturePoolRegisterTexture(pool, id, texture, view) / nvnSamplerPoolRegisterSampler(pool, id, sampler) */
static void desc_register(hle_call *h)
{
    if (strstr(h->name, "SamplerBuilder")) {
        uint32_t snap = NVN_SAMPLER_SNAPSHOT | (h->c->r[1] & 0xFFFFF);
        nvn_obj *o = obj_get(snap, true);
        if (o) obj_clear(o);
        copy_props(h->c->r[2], snap);
        h->c->r[2] = snap;   /* register the snapshot instead of the builder */
    }
    char key[24];
    trace_call(h);
    (void)key;
    entry_put(h->c->r[0], h->c->r[1], h->c->r[2], h->c->r[3]);
}

/* nvnDeviceGetTextureHandle(device, textureID, samplerID) -> NVNtextureHandle (u64) */
static void texture_handle(hle_call *h)
{
    trace_call(h);
    ret_u64(h, (uint64_t)h->c->r[2] << 20 | (h->c->r[1] & 0xFFFFF));
}

/* nvnDeviceGetImageHandle(device, imageID) -> u64 */
static void image_handle(hle_call *h)
{
    trace_call(h);
    ret_u64(h, h->c->r[1]);
}

/* nvnDeviceGetSeparate{Texture,Sampler}Handle(device, id) -> a struct holding a u64: on 32-bit ARM
   a struct over 4 bytes comes back through a hidden pointer in r0, so the arguments shift by one. */
static void separate_handle(hle_call *h)
{
    uint32_t out = h->c->r[0], id = h->c->r[2];
    uint64_t v = strstr(h->name, "Sampler") ? (uint64_t)id << 20 : id;
    trace_call(h);
    if (mem_ok(out, 8, MEM_W)) mem_wr64(out, v);
}

/* ---- GLSL sources from glslcCompile, handed to programs in order ---- */

#define MAX_QUEUED 64
static char *queued[MAX_QUEUED];
static int nqueued;

void nvn_queue_source(char *glsl)
{
    if (nqueued == MAX_QUEUED) {
        LOGW(SUB_GPU, "too many compiled shaders waiting for a program");
        free(glsl);
        return;
    }
    queued[nqueued++] = glsl;
}

static void free_source(void *p) { free(p); }

/* A precompiled program (glslc output from the game's files): its Maxwell code goes through the
   translator. data: the code (glslc's code header first); control: glslc's control section. */
static char *translate_precompiled(uint32_t data, uint32_t control, uint32_t program)
{
    mx_control ctl;
    mx_program prog;
    mx_extra x = {0};
    char err[256];
    char *glsl;
    if (!mem_ok(control, 0x710, MEM_R) || !mx_read_control(mem_ptr(control), 0x710, &ctl)) {
        LOGW(SUB_GPU, "program 0x%08X: no glslc control section", program);
        return NULL;
    }
    if (!mem_ok(data, ctl.code_offset + ctl.code_size, MEM_R) || !mx_program_parse(&prog, mem_ptr(data), ctl.code_offset + ctl.code_size)) {
        LOGW(SUB_GPU, "program 0x%08X: unreadable shader code", program);
        return NULL;
    }
    if (ctl.pool_size && mem_ok(data + ctl.pool_offset, ctl.pool_size, MEM_R)) {
        x.const_pool = (const uint32_t *)mem_ptr(data + ctl.pool_offset);
        x.const_pool_words = ctl.pool_size / 4;
    }
    if (!(glsl = mx_to_glsl(&prog, &x, err, sizeof err))) {
        LOGW(SUB_GPU, "program 0x%08X: can't translate its Maxwell code: %s", program, err);
        return NULL;
    }
    LOGI(SUB_GPU, "program 0x%08X: precompiled %s shader translated from Maxwell code (%zu instructions)", program,
         prog.stage == 0 ? "vertex" : prog.stage == 1 ? "pixel" : "other", prog.count - prog.count / 4);
    return glsl;
}

const char *nvn_program_source(uint32_t program)
{
    nvn_obj *o = obj_get(program, false);
    return o ? o->host : NULL;
}

/* nvnProgramSetShaders(program, count, const NVNshaderData *stages) -> NVNboolean.
   NVNshaderData: u64 data (GPU address of the code), const void *control (glslc's control section). */
static void program_set_shaders(hle_call *h)
{
    uint32_t n = h->c->r[1], p = h->c->r[2];
    trace_call(h);
    {
        nvn_obj *o = obj_get(h->c->r[0], true);
        if (o) {
            if (o->free_host) o->free_host(o->host);
            o->host = NULL;
            o->free_host = free_source;
            if (n == 1 && nqueued) {   /* the game's programs have one stage, one compile each */
                o->host = queued[0];
                memmove(queued, queued + 1, (size_t)--nqueued * sizeof *queued);
            } else if (n == 1 && mem_ok(p, 12, MEM_R)) {
                o->host = translate_precompiled((uint32_t)mem_rd64(p), mem_rd32(p + 8), h->c->r[0]);
            } else {
                LOGW(SUB_GPU, "program 0x%08X: %u stages without GLSL: not handled yet", h->c->r[0], n);
            }
        }
    }
    for (uint32_t i = 0; i < n && mem_ok(p + i * 16, 12, MEM_R); i++) {
        uint32_t data = (uint32_t)mem_rd64(p + i * 16), control = mem_rd32(p + i * 16 + 8);
        uint8_t d[16] = {0}, cbytes[16] = {0};
        if (mem_ok(data, 16, MEM_R)) memcpy(d, mem_ptr(data), 16);
        if (mem_ok(control, 16, MEM_R)) memcpy(cbytes, mem_ptr(control), 16);
        LOGD(SUB_GPU, "program 0x%08X stage %u: code 0x%08X [%02X%02X%02X%02X %02X%02X%02X%02X] control 0x%08X [%02X%02X%02X%02X %02X%02X%02X%02X %02X%02X%02X%02X]",
             h->c->r[0], i, data, d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], control, cbytes[0], cbytes[1], cbytes[2],
             cbytes[3], cbytes[4], cbytes[5], cbytes[6], cbytes[7], cbytes[8], cbytes[9], cbytes[10], cbytes[11]);
    }
    h->c->r[0] = 1;
}

/* ---- syncs and the queue ---- */

/* nvnSyncWait(sync, u64 timeout) -> NVNsyncWaitResult: 0 already signaled */
static void sync_wait(hle_call *h) { trace_call(h); h->c->r[0] = 0; }

/* ---- command buffers: commands are recorded on the host, by name and arguments ---- */

/* nvn_cmd and nvn_cmd_list are in nvn.h */
typedef nvn_cmd_list cmd_list;

#define MAX_LISTS 65536
static cmd_list *finished[MAX_LISTS];   /* by command handle - 1 */
static uint32_t next_list;

static void list_free(void *p)
{
    cmd_list *l = p;
    if (l) {
        for (int i = 0; i < l->n; i++) free(l->cmds[i].extra);
        free(l->cmds);
    }
    free(l);
}

static cmd_list *recording(uint32_t cmdbuf)
{
    nvn_obj *o = obj_get(cmdbuf, true);
    if (!o) return NULL;
    if (!o->host) {
        o->host = calloc(1, sizeof(cmd_list));
        o->free_host = list_free;
    }
    return o->host;
}

static void cmd_begin(hle_call *h)
{
    cmd_list *l = recording(h->c->r[0]);
    trace_call(h);
    if (l) {
        for (int i = 0; i < l->n; i++) free(l->cmds[i].extra);
        l->n = 0;
    }
}

/* nvnCommandBufferEndRecording(cmd) -> NVNcommandHandle (u64) */
static void cmd_end(hle_call *h)
{
    nvn_obj *o = obj_get(h->c->r[0], true);
    cmd_list *l = recording(h->c->r[0]);
    uint32_t slot;
    trace_call(h);
    if (!o || !l) { ret_u64(h, 0); return; }
    slot = next_list++ % MAX_LISTS;
    list_free(finished[slot]);
    finished[slot] = l;          /* the list moves to the handle; the buffer starts a new one */
    o->host = NULL;
    ret_u64(h, (uint64_t)slot + 1);
}

/* ---- snapshots: memory a command points to, copied when it's recorded ---- */

typedef struct {
    uint8_t *p;
    uint32_t len, cap;
} blob;

static void blob_add(blob *b, const void *data, uint32_t n)
{
    if (b->len + n > b->cap) {
        uint32_t cap = (b->len + n) * 2 + 64;
        uint8_t *np = realloc(b->p, cap);
        if (!np) return;
        b->p = np;
        b->cap = cap;
    }
    memcpy(b->p + b->len, data, n);
    b->len += n;
}

static void blob_guest(blob *b, uint32_t addr, uint32_t n)
{
    uint8_t zero[64] = {0};
    if (mem_ok(addr, n, MEM_R)) blob_add(b, mem_ptr(addr), n);
    else for (uint32_t i = 0; i < n; i += 64) blob_add(b, zero, n - i < 64 ? n - i : 64);
}

/* Object snapshots: u32 count, then per object u32 nprops and the props (keys are interned). */
static void blob_objects(blob *b, uint32_t base, uint32_t count, uint32_t stride)
{
    blob_add(b, &count, 4);
    for (uint32_t i = 0; i < count; i++) {
        nvn_obj *o = obj_get(state_original(base + i * stride), false);
        uint32_t n = o ? (uint32_t)o->nprops : 0;
        blob_add(b, &n, 4);
        if (n) blob_add(b, o->props, n * (uint32_t)sizeof(nvn_prop));
    }
}

static const nvn_prop *snap_find(const nvn_cmd *c, int obj, const char *key)
{
    const uint8_t *p = c->extra, *end = c->extra + c->extra_len;
    uint32_t count, n;
    if (!p || c->extra_len < 4) return NULL;
    memcpy(&count, p, 4);
    p += 4;
    for (uint32_t i = 0; i < count && p + 4 <= end; i++) {
        memcpy(&n, p, 4);
        p += 4;
        for (uint32_t k = 0; k < n && p + sizeof(nvn_prop) <= end; k++, p += sizeof(nvn_prop)) {
            const nvn_prop *pr = (const nvn_prop *)p;
            if ((int)i == obj && strcmp(pr->key, key) == 0) return pr;
        }
    }
    return NULL;
}

uint32_t nvn_snap_u32(const nvn_cmd *c, int obj, const char *key, uint32_t def, int word)
{
    const nvn_prop *p = snap_find(c, obj, key);
    return p ? p->v[word] : def;
}

bool nvn_snap_has(const nvn_cmd *c, int obj, const char *key)
{
    return snap_find(c, obj, key) != NULL;
}

/* What each command points to (a[i] = argument i+1):
   ClearColor(index, const float *color, mask)          extra: 4 floats
   SetBlendColor(const float *color)                    extra: 4 floats
   SetRenderTargets(n, colors, views, depth, depthView) extra: n texture addresses
   CopyBufferToTexture(-, src lo, src hi, dst, view, region, flags)   extra: the 24-byte region
   Bind{Blend,ChannelMask,Color,DepthStencil,Polygon,Multisample}State(state)   extra: its properties
   BindVertexAttribState / BindVertexStreamState(count, states)        extra: each state's properties
       (the structures are 4 bytes for attributes, as the game lays them out; 8 assumed for streams) */
static void snapshot(const char *name, const uint32_t *a, blob *b)
{
    if (strcmp(name, "ClearColor") == 0) blob_guest(b, a[1], 16);
    else if (strcmp(name, "SetBlendColor") == 0) blob_guest(b, a[0], 16);
    else if (strcmp(name, "SetRenderTargets") == 0) blob_guest(b, a[1], (a[0] < 8 ? a[0] : 8) * 4);
    else if (strcmp(name, "CopyBufferToTexture") == 0 || strcmp(name, "CopyTextureToBuffer") == 0) blob_guest(b, a[5], 24);
    else if (strcmp(name, "BindVertexAttribState") == 0 || strcmp(name, "BindVertexStreamState") == 0)
        blob_objects(b, a[1], a[0] < 32 ? a[0] : 32, strcmp(name, "BindVertexAttribState") == 0 ? 4 : 8);
    else if (strncmp(name, "Bind", 4) == 0 && strstr(name, "State")) blob_objects(b, a[0], 1, 0);
}

/* Any other nvnCommandBuffer* call: appended to the recording. */
static void cmd_record(hle_call *h)
{
    cmd_list *l = recording(h->c->r[0]);
    nvn_cmd *c;
    blob b = {0};
    LOGT(SUB_GPU, "  rec %s(%08X, %08X, %08X | %08X %08X %08X)", h->name, h->c->r[1], h->c->r[2], h->c->r[3],
         hle_arg(h, 4), hle_arg(h, 5), hle_arg(h, 6));
    if (!l) return;
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 64;
        nvn_cmd *nc = realloc(l->cmds, (size_t)cap * sizeof *nc);
        if (!nc) return;
        l->cmds = nc;
        l->cap = cap;
    }
    c = &l->cmds[l->n];
    c->name = h->name + 16;   /* drop "nvnCommandBuffer" */
    for (int i = 0; i < 8; i++) c->a[i] = hle_arg(h, i + 1);
    memcpy(c->f, h->c->vfp.s, sizeof c->f);
    snapshot(c->name, c->a, &b);
    c->extra = b.p;
    c->extra_len = b.len;
    l->n++;
}

static void cmd_memory_free(hle_call *h) { trace_call(h); h->c->r[0] = 0x100000; }   /* plenty, always */

/* ---- the window: textures handed over at initialisation, acquired in turn ---- */

/* nvnWindowAcquireTexture(window, sync, int *index) -> NVNwindowAcquireTextureResult (0 success) */
static void window_acquire(hle_call *h)
{
    uint32_t win = h->c->r[0], out = h->c->r[2];
    uint32_t count = nvn_prop_u32(win, "WinTextures", 2, 0), next = nvn_prop_u32(win, "WinNext", 0, 0);
    trace_call(h);
    if (mem_ok(out, 4, MEM_W)) mem_wr32(out, next);
    obj_set(win, "WinNext", (next + 1) % (count ? count : 1), 0);
    h->c->r[0] = 0;
}

/* nvnWindowInitialize(window, builder) -> NVNboolean; builder Textures = (count, NVNtexture *const *) */
static void window_initialize(hle_call *h)
{
    uint32_t b = h->c->r[1], count = nvn_prop_u32(b, "Textures", 0, 0);
    trace_call(h);
    uint32_t list = nvn_prop_u32(b, "Textures", 0, 1), t[4] = {0, 0, 0, 0};
    LOGI(SUB_GPU, "NVN window: %u textures", count);
    /* the list usually lives on the game's stack: copy it now */
    for (uint32_t i = 0; i < count && i < 4 && mem_ok(list + i * 4, 4, MEM_R); i++)
        t[i] = mem_rd32(list + i * 4);
    obj_set(h->c->r[0], "WinTextures", count, 0);
    obj_set(h->c->r[0], "WinTex01", t[0], t[1]);
    obj_set(h->c->r[0], "WinTex23", t[2], t[3]);
    h->c->r[0] = 1;
}

uint32_t nvn_window_texture(uint32_t window, uint32_t index)
{
    if (index >= 4) return 0;
    return nvn_prop_u32(window, index < 2 ? "WinTex01" : "WinTex23", 0, (int)(index & 1));
}

/* nvnQueuePresentTexture(queue, window, index) */
static void queue_present(hle_call *h)
{
    static uint64_t frames;
    trace_call(h);
    if (++frames % 60 == 1)
        LOGI(SUB_GPU, "frame %llu presented", (unsigned long long)frames);
    hid_frame_presented((unsigned)frames);   /* deterministic mode: the scripted buttons for the next frame */
    kernel_det_trace((unsigned)frames);
    if (backend.present) {
        /* nvnQueuePresentTexture(queue, window, index): the window's texture list was recorded at initialisation */
        uint32_t tex = nvn_window_texture(h->c->r[1], h->c->r[2]);
        if (tex)
            backend.present(backend.self, tex);
    }
}

/* nvnQueueSubmitCommands(queue, count, const NVNcommandHandle *handles) */
static void queue_submit(hle_call *h)
{
    uint32_t n = h->c->r[1], p = h->c->r[2];
    trace_call(h);
    for (uint32_t i = 0; i < n && mem_ok(p + i * 8, 8, MEM_R); i++) {
        uint64_t handle = mem_rd64(p + i * 8);
        cmd_list *l = handle && handle <= MAX_LISTS ? finished[handle - 1] : NULL;
        LOGT(SUB_GPU, "  submit handle %llu: %d commands", (unsigned long long)handle, l ? l->n : -1);
        if (l && backend.submit)
            backend.submit(backend.self, l);
    }
}

/* ---- textures ---- */

/* NVNformat values: the order is inferred and matches what the game uses (37 = RGBA8 for its
   render targets, 34 = RGB32F for vertex positions, 53 = DEPTH24_STENCIL8 for its depth buffer). */
static const struct { const char *name; uint32_t bpp; } formats[] = {
    {"NONE", 0}, {"R8", 1}, {"R8SN", 1}, {"R8UI", 1}, {"R8I", 1}, {"R16F", 2}, {"R16", 2}, {"R16SN", 2},
    {"R16UI", 2}, {"R16I", 2}, {"R32F", 4}, {"R32UI", 4}, {"R32I", 4}, {"RG8", 2}, {"RG8SN", 2}, {"RG8UI", 2},
    {"RG8I", 2}, {"RG16F", 4}, {"RG16", 4}, {"RG16SN", 4}, {"RG16UI", 4}, {"RG16I", 4}, {"RG32F", 8},
    {"RG32UI", 8}, {"RG32I", 8}, {"RGB8", 3}, {"RGB8SN", 3}, {"RGB8UI", 3}, {"RGB8I", 3}, {"RGB16F", 6},
    {"RGB16", 6}, {"RGB16SN", 6}, {"RGB16UI", 6}, {"RGB16I", 6}, {"RGB32F", 12}, {"RGB32UI", 12},
    {"RGB32I", 12}, {"RGBA8", 4}, {"RGBA8SN", 4}, {"RGBA8UI", 4}, {"RGBA8I", 4}, {"RGBA16F", 8},
    {"RGBA16", 8}, {"RGBA16SN", 8}, {"RGBA16UI", 8}, {"RGBA16I", 8}, {"RGBA32F", 16}, {"RGBA32UI", 16},
    {"RGBA32I", 16}, {"STENCIL8", 1}, {"DEPTH16", 2}, {"DEPTH24", 4}, {"DEPTH32F", 4}, {"DEPTH24_STENCIL8", 4},
    {"DEPTH32F_STENCIL8", 8}, {"RGBX8_SRGB", 4}, {"RGBA8_SRGB", 4}, {"RGBA4", 2}, {"RGB5", 2}, {"RGB5A1", 2},
    {"RGB565", 2}, {"RGB10A2", 4}, {"RGB10A2UI", 4}, {"R11G11B10F", 4}, {"RGB9E5F", 4},
};

uint32_t nvn_format_bpp(uint32_t f)
{
    return f < sizeof formats / sizeof *formats ? formats[f].bpp : 0;
}

const char *nvn_format_name(uint32_t f)
{
    return f < sizeof formats / sizeof *formats ? formats[f].name : "?";
}

static uint32_t format_bpp(uint32_t f)
{
    uint32_t b = nvn_format_bpp(f);
    if (!b) LOGW(SUB_GPU, "texture format %u isn't known yet", f);
    return b ? b : 4;
}

static void texture_dims(uint32_t obj, uint32_t *w, uint32_t *h, uint32_t *d);

/* nvnTextureBuilderGetStorageSize(builder) -> size_t */
static void texture_storage_size(hle_call *h)
{
    uint32_t b = h->c->r[0];
    uint32_t w, hh, d, levels = nvn_prop_u32(b, "Levels", 1, 0);
    uint32_t fmt = nvn_prop_u32(b, "Format", 0x25, 0), bpp = format_bpp(fmt);
    uint64_t total = 0;
    trace_call(h);
    texture_dims(b, &w, &hh, &d);
    for (uint32_t l = 0; l < (levels ? levels : 1); l++) {
        uint32_t lw = w >> l ? w >> l : 1, lh = hh >> l ? hh >> l : 1;
        total += (uint64_t)lw * lh * (d ? d : 1) * bpp;
    }
    {   /* at least the block-linear size (packaged data arrives tiled): GOB rows padded to the block height */
        uint32_t wb = w * bpp, gobs = (hh + 7) / 8, bh = 1;
        uint64_t bl;
        while (bh < 16 && bh < gobs) bh <<= 1;
        bl = (uint64_t)((wb + 63) & ~63u) * ((hh + 8 * bh - 1) / (8 * bh) * (8 * bh)) * (d ? d : 1);
        if (bl > total) total = bl;
    }
    total = (total + 0xFFFF) & ~0xFFFFull;   /* block-linear surfaces come in 64 KiB-aligned sizes */
    h->c->r[0] = (uint32_t)total;
}

/* A texture's (or texture builder's) size: SetWidth/SetHeight/SetDepth or SetSize1D/2D/3D. */
static void texture_dims(uint32_t obj, uint32_t *w, uint32_t *h, uint32_t *d)
{
    *w = nvn_prop_u32(obj, "Size2D", nvn_prop_u32(obj, "Size3D", nvn_prop_u32(obj, "Size1D", 1, 0), 0), 0);
    *h = nvn_prop_u32(obj, "Size2D", nvn_prop_u32(obj, "Size3D", 1, 1), 1);
    *d = nvn_prop_u32(obj, "Size3D", 1, 2);
    if (nvn_has_prop(obj, "Width")) *w = nvn_prop_u32(obj, "Width", 1, 0);
    if (nvn_has_prop(obj, "Height")) *h = nvn_prop_u32(obj, "Height", 1, 0);
    if (nvn_has_prop(obj, "Depth")) *d = nvn_prop_u32(obj, "Depth", 1, 0);
    if (!*w) *w = 1;
    if (!*h) *h = 1;
    if (!*d) *d = 1;
}

bool nvn_texture_info(uint32_t tex, nvn_tex_info *t)
{
    tex = nvn_resolve(tex);
    uint32_t pool = nvn_prop_u32(tex, "Storage", 0, 0), off = nvn_prop_u32(tex, "Storage", 0, 1);
    uint32_t base = nvn_prop_u32(pool, "PoolStorage", 0, 0);
    texture_dims(tex, &t->w, &t->h, &t->d);
    t->levels = nvn_prop_u32(tex, "Levels", 1, 0);
    t->format = nvn_prop_u32(tex, "Format", 37, 0);
    t->target = nvn_prop_u32(tex, "Target", 1, 0);
    t->bpp = format_bpp(t->format);
    if (!t->levels) t->levels = 1;
    if (!t->d) t->d = 1;
    t->addr = base ? base + off : 0;
    return t->addr != 0;
}

typedef nvn_tex_info tex_info;
#define texture_info nvn_texture_info

/* nvnTexture{Write,Read}Texels(Strided)(texture, view, const NVNcopyRegion *, data, [rowStride, imageStride]) */
static void texels(hle_call *h, bool write, bool strided)
{
    tex_info t;
    uint32_t region = h->c->r[2], data = h->c->r[3];
    int32_t r[6];
    uint32_t row_stride, image_stride;
    trace_call(h);
    if (!texture_info(h->c->r[0], &t) || !mem_ok(region, 24, MEM_R)) {
        LOGW(SUB_GPU, "%s: unknown texture 0x%08X", h->name, h->c->r[0]);
        return;
    }
    memcpy(r, mem_ptr(region), 24);   /* x, y, z, width, height, depth */
    row_stride = strided ? hle_arg(h, 4) : (uint32_t)r[3] * t.bpp;
    image_stride = strided ? hle_arg(h, 5) : row_stride * (uint32_t)r[4];
    if (!row_stride) row_stride = (uint32_t)r[3] * t.bpp;
    if (!image_stride) image_stride = row_stride * (uint32_t)r[4];
    for (int32_t z = 0; z < r[5]; z++) {
        for (int32_t y = 0; y < r[4]; y++) {
            uint32_t tex_off = (((uint32_t)(r[2] + z) * t.h + (uint32_t)(r[1] + y)) * t.w + (uint32_t)r[0]) * t.bpp;
            uint32_t mem_off = (uint32_t)z * image_stride + (uint32_t)y * row_stride, n = (uint32_t)r[3] * t.bpp;
            uint32_t ta = t.addr + tex_off, ma = data + mem_off;
            if (!mem_ok(ta, n, MEM_R | MEM_W) || !mem_ok(ma, n, write ? MEM_R : MEM_W)) {
                LOGW(SUB_GPU, "%s: region outside memory", h->name);
                return;
            }
            memmove(mem_ptr(write ? ta : ma), mem_ptr(write ? ma : ta), n);
        }
    }
    if (write && backend.texture_written)
        backend.texture_written(backend.self, h->c->r[0]);
}

static void write_texels(hle_call *h) { texels(h, true, false); }
static void write_texels_strided(hle_call *h) { texels(h, true, true); }
static void read_texels(hle_call *h) { texels(h, false, false); }
static void read_texels_strided(hle_call *h) { texels(h, false, true); }

static void texture_storage_alignment(hle_call *h) { trace_call(h); h->c->r[0] = 0x20000; }

/* nvnTextureInitialize(texture, builder) -> NVNboolean: the builder's properties are copied over */
static void copy_props(uint32_t from, uint32_t to)
{
    nvn_obj *src = obj_get(from, false), *dst = obj_get(to, true);
    if (!src || !dst) return;
    for (int i = 0; i < src->nprops; i++)
        prop_set(dst, src->props[i].key, src->props[i].v);
}

/* Games copy NVN structures as plain memory (a texture struct copied into another, then used as a
   render target). Initialised objects get a tag in their guest storage, the marker and their own
   address, so a copy leads back to the original. NVN structures are opaque to the game. */
#define NVN_TAG 0x4E4E4550u   /* "PENN" */

uint32_t nvn_resolve(uint32_t addr)
{
    if (nvn_has_prop(addr, "Storage") || !mem_ok(addr, 8, MEM_R) || mem_rd32(addr) != NVN_TAG)
        return addr;
    return mem_rd32(addr + 4);
}

static void tag(uint32_t addr)
{
    if (mem_ok(addr, 8, MEM_W)) {
        mem_wr32(addr, NVN_TAG);
        mem_wr32(addr + 4, addr);
    }
}

static void initialize_from_builder(hle_call *h)
{
    trace_call(h);
    copy_props(h->c->r[1], h->c->r[0]);
    tag(h->c->r[0]);
    h->c->r[0] = 1;
}

/* nvnXInitialize(obj, device) -> NVNboolean for objects with no builder */
static void initialize_plain(hle_call *h)
{
    trace_call(h);
    obj_get(h->c->r[0], true);
    h->c->r[0] = 1;
}

static const nvn_impl impls[] = {
    {"nvnTexturePoolInitialize", desc_pool_initialize},
    {"nvnSamplerPoolInitialize", desc_pool_initialize},
    {"nvnTexturePoolFinalize", ret_void},
    {"nvnSamplerPoolFinalize", ret_void},
    {"nvnTexturePoolRegisterTexture", desc_register},
    {"nvnTexturePoolRegisterImage", desc_register},
    {"nvnSamplerPoolRegisterSampler", desc_register},
    {"nvnSamplerPoolRegisterSamplerBuilder", desc_register},
    {"nvnDeviceGetTextureHandle", texture_handle},
    {"nvnDeviceGetImageHandle", image_handle},
    {"nvnDeviceGetSeparateTextureHandle", separate_handle},
    {"nvnDeviceGetSeparateSamplerHandle", separate_handle},
    {"nvnSyncInitialize", initialize_plain},
    {"nvnSyncFinalize", ret_void},
    {"nvnSyncWait", sync_wait},
    {"nvnQueueInitialize", initialize_from_builder},
    {"nvnQueueFinalize", ret_void},
    {"nvnQueueSubmitCommands", queue_submit},
    {"nvnQueueFlush", ret_void},
    {"nvnQueueFinish", ret_void},
    {"nvnQueueFenceSync", ret_void},
    {"nvnQueueWaitSync", ret_true},
    {"nvnQueuePresentTexture", queue_present},
    {"nvnCommandBufferInitialize", initialize_plain},
    {"nvnCommandBufferFinalize", ret_void},
    {"nvnCommandBufferAddCommandMemory", ret_void},
    {"nvnCommandBufferAddControlMemory", ret_void},
    {"nvnCommandBufferSetMemoryCallback", ret_void},
    {"nvnCommandBufferSetMemoryCallbackData", ret_void},
    {"nvnCommandBufferBeginRecording", cmd_begin},
    {"nvnCommandBufferEndRecording", cmd_end},
    {"nvnCommandBufferGetCommandMemoryFree", cmd_memory_free},
    {"nvnCommandBufferGetControlMemoryFree", cmd_memory_free},
    {"nvnWindowInitialize", window_initialize},
    {"nvnWindowFinalize", ret_void},
    {"nvnWindowAcquireTexture", window_acquire},
    {"nvnTextureBuilderGetStorageSize", texture_storage_size},
    {"nvnTextureBuilderGetStorageAlignment", texture_storage_alignment},
    {"nvnTextureInitialize", initialize_from_builder},
    {"nvnTextureFinalize", ret_void},
    {"nvnTextureWriteTexels", write_texels},
    {"nvnTextureWriteTexelsStrided", write_texels_strided},
    {"nvnTextureReadTexels", read_texels},
    {"nvnTextureReadTexelsStrided", read_texels_strided},
    {"nvnTextureFlushTexels", ret_void},
    {"nvnTextureInvalidateTexels", ret_void},
    {"nvnSamplerInitialize", initialize_from_builder},
    {"nvnSamplerFinalize", ret_void},
    {"nvnProgramInitialize", initialize_plain},
    {"nvnProgramFinalize", ret_void},
    {"nvnProgramSetShaders", program_set_shaders},
    {"nvnEventInitialize", initialize_from_builder},
    {"nvnEventFinalize", ret_void},
    {"nvnDeviceGetProcAddress", nvn_get_proc_address},
    {"nvnDeviceInitialize", device_initialize},
    {"nvnDeviceFinalize", ret_void},
    {"nvnDeviceGetInteger", device_get_integer},
    {"nvnDeviceRegisterFastClearColor", ret_true},
    {"nvnDeviceRegisterFastClearColori", ret_true},
    {"nvnDeviceRegisterFastClearColorui", ret_true},
    {"nvnDeviceRegisterFastClearDepth", ret_true},
    {"nvnMemoryPoolInitialize", pool_initialize},
    {"nvnMemoryPoolFinalize", ret_void},
    {"nvnMemoryPoolMap", pool_map},
    {"nvnMemoryPoolGetBufferAddress", pool_address},
    {"nvnMemoryPoolGetSize", pool_size},
    {"nvnMemoryPoolGetFlags", pool_flags},
    {"nvnMemoryPoolFlushMappedRange", ret_void},
    {"nvnMemoryPoolInvalidateMappedRange", ret_void},
    {"nvnBufferInitialize", buffer_initialize},
    {"nvnBufferFinalize", ret_void},
    {"nvnBufferMap", buffer_map},
    {"nvnBufferGetAddress", buffer_address},
    {"nvnBufferGetSize", buffer_size},
    {"nvnBufferFlushMappedRange", ret_void},
    {"nvnBufferInvalidateMappedRange", ret_void},
    {NULL, NULL},
};

uint32_t nvn_proc_address(kernel *k, const char *name)
{
    hle_fn fn = unwritten;
    void *user = NULL;
    char *copy;
    const char *set;
    uint32_t addr;
    for (int i = 0; i < nprocs; i++)
        if (strcmp(procs[i].name, name) == 0)
            return procs[i].addr;
    if (nprocs == MAX_PROCS || !(copy = malloc(strlen(name) + 1)))
        return 0;
    strcpy(copy, name);
    for (const nvn_impl *f = impls; f->name; f++)
        if (strcmp(f->name, name) == 0)
            fn = f->fn;
    if (fn == unwritten && strncmp(copy, "nvnCommandBuffer", 16) == 0)
        fn = cmd_record;
    if (fn == unwritten) {
        /* builders, state objects and plain object setters; command-buffer setters are commands */
        if ((set = strstr(copy, "BuilderSet")) != NULL || (set = strstr(copy, "StateSet")) != NULL ||
            (strncmp(copy, "nvnCommandBuffer", 16) != 0 && (set = strstr(copy + 3, "Set")) != NULL)) {
            set = strstr(set, "Set") + 3;
            if (strcmp(set, "Defaults") == 0) {
                fn = generic_set_defaults;
            } else {
                fn = generic_set;
                user = (void *)set;
            }
        }
    }
    if (!(addr = hle_thunk(k, copy, fn, user))) {
        free(copy);
        return 0;
    }
    procs[nprocs].name = copy;
    procs[nprocs].addr = addr;
    nprocs++;
    return addr;
}

/* nvnDeviceGetProcAddress(const NVNdevice *, const char *name) */
static void nvn_get_proc_address(hle_call *h)
{
    char name[128];
    uint32_t p = hle_arg(h, 1), n = 0;
    while (n < sizeof name - 1 && mem_ok(p + n, 1, MEM_R) && *(char *)mem_ptr(p + n))
        n++;
    memcpy(name, mem_ptr(p), n);
    name[n] = 0;
    h->c->r[0] = n ? nvn_proc_address(h->k, name) : 0;
}
