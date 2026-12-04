/* The display and graphics-driver set-up the game calls before NVN: nv:: (driver memory) and
   nn::vi (display, layer, native window), replaced at their functions. */
#include "core/fs.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/thread.h"
#include "formats/zstd.h"
#include "gpu/nvn.h"
#include "hos/loader.h"
#include "hos/hle.h"
#include "hos/memory.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t display_obj, layer_obj, window_obj;

static void ret_void(hle_call *h) { (void)h; }
static void ret_ok(hle_call *h) { h->c->r[0] = 0; }

/* nn::vi::OpenDefaultDisplay(Display **out) */
static void vi_open_default_display(hle_call *h)
{
    uint32_t out = hle_arg(h, 0);
    if (!display_obj) display_obj = hle_alloc(0x40);
    if (mem_ok(out, 4, MEM_W)) mem_wr32(out, display_obj);
    h->c->r[0] = 0;
}

/* nn::vi::CreateLayer(Layer **out, Display *) */
static void vi_create_layer(hle_call *h)
{
    uint32_t out = hle_arg(h, 0);
    if (!layer_obj) layer_obj = hle_alloc(0x40);
    if (mem_ok(out, 4, MEM_W)) mem_wr32(out, layer_obj);
    LOGI(SUB_GPU, "display layer created");
    h->c->r[0] = 0;
}

/* nn::vi::GetNativeWindow(void **out, Layer *) */
static void vi_get_native_window(hle_call *h)
{
    uint32_t out = hle_arg(h, 0);
    if (!window_obj) window_obj = hle_alloc(0x100);
    if (mem_ok(out, 4, MEM_W)) mem_wr32(out, window_obj);
    h->c->r[0] = 0;
}

/* nvnBootstrapLoader(const char *name) */
static void nvn_bootstrap_loader(hle_call *h)
{
    char name[128];
    uint32_t p = hle_arg(h, 0), n = 0;
    while (n < sizeof name - 1 && mem_ok(p + n, 1, MEM_R) && *(char *)mem_ptr(p + n))
        n++;
    memcpy(name, mem_ptr(p), n);
    name[n] = 0;
    LOGI(SUB_GPU, "nvnBootstrapLoader(\"%s\")", name);
    h->c->r[0] = n ? nvn_proc_address(h->k, name) : 0;
}

/* ---- glslc: the game compiles GLSL 4.50 at run time; each source is kept for the renderer ----
   The source list is at *(compile object + 0xA8) (its first entry is the whole source of a one-stage
   compile; found from the game's calls, see DESIGN.md). Each successful compile is followed by one
   nvnProgramSetShaders, so sources wait in a queue for it. */

static char *read_guest_string(uint32_t p, uint32_t max)
{
    uint32_t n = 0;
    char *s;
    while (n < max && mem_ok(p + n, 1, MEM_R) && *(const char *)mem_ptr(p + n))
        n++;
    if (!(s = malloc(n + 1)))
        return NULL;
    memcpy(s, mem_ptr(p), n);
    s[n] = 0;
    return s;
}

/* per thread: the source being compiled (glslcCompile isn't re-entered) */
static char *pending[KERNEL_MAX_THREADS];

static int thread_index(const hle_call *h)
{
    for (int i = 0; i < h->k->nthreads; i++)
        if (h->k->threads[i] == h->t) return i;
    return 0;
}

/* ---- the glslc cache ----
   Each run-time compile is 70-150 million interpreted instructions (about a second). The first
   time a source is compiled, glslc runs and its results are saved in <data>/cache/glslc/; after
   that, the same compile is answered from the file without running glslc.

   What glslc leaves (from the dumps of real compiles, see DESIGN.md "Shaders"): the compile object's
   first word points to the results, {status, 0, output, 0} (pointers in 8-byte slots); the status
   is 0x20 bytes {info log, 0, log length, 1, 1, ...}; the output is one block starting with magic
   0x19866891, its size at +0x44. glslc frees the previous results at the next compile and at
   glslcFinalize, so results handed out from here are taken back before glslc can see them. */

#define GLSLC_CACHE_VERSION 1
#define GLSLC_STATUS_SIZE 0x20
#define GLSLC_SLOTS 4
#define GLSLC_SLOT_SIZE 0x40000   /* results + status + log + output, per compile handed out */

static uint32_t glslc_arena;     /* GLSLC_SLOTS slots in the HLE data area, 0 until first used */
static unsigned glslc_next_slot;
static char glslc_build[48];     /* the glslc module's build ID, part of every key */
static int glslc_hits, glslc_misses;
static uint64_t pending_key[KERNEL_MAX_THREADS];

static bool in_arena(uint32_t a) { return glslc_arena && a >= glslc_arena && a < glslc_arena + GLSLC_SLOTS * GLSLC_SLOT_SIZE; }

/* The key: glslc's build, then each stage and source of the compile. */
static uint64_t glslc_key(uint32_t obj, bool *ok)
{
    uint32_t sources = mem_rd32(obj + 0xA8), stages = mem_rd32(obj + 0xB0), count = mem_rd32(obj + 0xB8) & 0xFF;
    uint64_t key = xxh64(glslc_build, strlen(glslc_build), GLSLC_CACHE_VERSION);
    *ok = count >= 1 && count <= 6 && mem_ok(sources, count * 4, MEM_R) && mem_ok(stages, count * 4, MEM_R);
    for (uint32_t i = 0; *ok && i < count; i++) {
        uint32_t src = mem_rd32(sources + i * 4), stage = mem_rd32(stages + i * 4), n = 0;
        while (mem_ok(src + n, 1, MEM_R) && *(const char *)mem_ptr(src + n)) n++;
        if (!n) { *ok = false; break; }
        key = xxh64(&stage, 4, key);
        key = xxh64(mem_ptr(src), n, key);
    }
    return key;
}

static bool glslc_cache_path(uint64_t key, char *out)
{
    char dir[PEN_PATH_MAX], sub[PEN_PATH_MAX], name[32];
    snprintf(name, sizeof name, "%016llx.bin", (unsigned long long)key);
    return fs_join(dir, paths_data_dir(), "cache") && fs_join(sub, dir, "glslc") && fs_mkdirs(sub) && fs_join(out, sub, name);
}

/* File: "PGLC", version, status (0x20), log length + log, output size + output. */
static void glslc_cache_save(uint64_t key, uint32_t obj)
{
    uint32_t res = mem_rd32(obj), status, out, log, log_len, out_size, v = GLSLC_CACHE_VERSION;
    char path[PEN_PATH_MAX];
    FILE *f;
    if (!mem_ok(res, 16, MEM_R)) return;
    status = mem_rd32(res);
    out = mem_rd32(res + 8);
    if (!mem_ok(status, GLSLC_STATUS_SIZE, MEM_R) || !mem_ok(out, 0x50, MEM_R) || mem_rd32(out) != 0x19866891u) return;
    log = mem_rd32(status);
    log_len = log ? mem_rd32(status + 8) : 0;
    out_size = mem_rd32(out + 0x44);
    if (log_len > 0x10000 || (log_len && !mem_ok(log, log_len, MEM_R)) || out_size < 0x50 || out_size > GLSLC_SLOT_SIZE - 0x2000 ||
        !mem_ok(out, out_size, MEM_R) || !glslc_cache_path(key, path) || !(f = fs_open(path, "wb")))
        return;
    fwrite("PGLC", 1, 4, f);
    fwrite(&v, 4, 1, f);
    fwrite(mem_ptr(status), 1, GLSLC_STATUS_SIZE, f);
    fwrite(&log_len, 4, 1, f);
    if (log_len) fwrite(mem_ptr(log), 1, log_len, f);
    fwrite(&out_size, 4, 1, f);
    fwrite(mem_ptr(out), 1, out_size, f);
    fclose(f);
}

/* Puts a cached compile's results in the next slot and points the compile object at them. */
static bool glslc_cache_load(uint64_t key, uint32_t obj)
{
    char path[PEN_PATH_MAX], magic[4];
    uint8_t status[GLSLC_STATUS_SIZE];
    uint32_t v = 0, log_len = 0, out_size = 0, slot, res, st, log, out;
    FILE *f;
    bool ok;
    if (!glslc_cache_path(key, path) || !fs_is_file(path) || !(f = fs_open(path, "rb")))
        return false;
    if (!glslc_arena && !(glslc_arena = hle_alloc(GLSLC_SLOTS * GLSLC_SLOT_SIZE))) {
        fclose(f);
        return false;
    }
    slot = glslc_arena + (glslc_next_slot++ % GLSLC_SLOTS) * GLSLC_SLOT_SIZE;
    res = slot;
    st = slot + 0x40;
    log = slot + 0x80;
    ok = fread(magic, 1, 4, f) == 4 && memcmp(magic, "PGLC", 4) == 0 && fread(&v, 4, 1, f) == 1 && v == GLSLC_CACHE_VERSION &&
         fread(status, 1, sizeof status, f) == sizeof status && fread(&log_len, 4, 1, f) == 1 && log_len <= 0x10000;
    out = (log + log_len + 1 + 0xFFF) & ~0xFFFu;   /* glslc's outputs were page-aligned */
    ok = ok && (!log_len || fread(mem_ptr(log), 1, log_len, f) == log_len) && fread(&out_size, 4, 1, f) == 1 &&
         out_size >= 0x50 && out + out_size <= slot + GLSLC_SLOT_SIZE && fread(mem_ptr(out), 1, out_size, f) == out_size &&
         mem_rd32(out) == 0x19866891u;
    fclose(f);
    if (!ok) {
        LOGW(SUB_GPU, "glslc cache: %s is damaged, compiling again", path);
        return false;
    }
    memset(mem_ptr(res), 0, 16);
    mem_wr32(res, st);
    mem_wr32(res + 8, out);
    memcpy(mem_ptr(st), status, sizeof status);
    mem_wr32(st, log_len ? log : 0);
    mem_wr32(st + 4, 0);
    *(char *)mem_ptr(log + log_len) = 0;
    mem_wr32(obj, res);
    return true;
}

/* per thread: when the compile started (time, instructions), for the debug log */
static uint64_t glslc_t0[KERNEL_MAX_THREADS], glslc_s0[KERNEL_MAX_THREADS];

static void glslc_entry(hle_call *h)
{
    uint32_t obj = h->c->r[0];
    glslc_t0[thread_index(h)] = pen_now_ns();
    glslc_s0[thread_index(h)] = h->c->steps;
    uint32_t list = mem_ok(obj + 0xA8, 4, MEM_R) ? mem_rd32(obj + 0xA8) : 0;
    uint32_t src = list && mem_ok(list, 4, MEM_R) ? mem_rd32(list) : 0;
    int t = thread_index(h);
    bool keyed = false;
    free(pending[t]);
    pending[t] = NULL;
    if (src && mem_ok(src, 9, MEM_R) && memcmp(mem_ptr(src), "#version", 8) == 0)
        pending[t] = read_guest_string(src, 1 << 20);
    else
        LOGW(SUB_GPU, "glslcCompile: no GLSL source found in the compile object");
    if (!mem_ok(obj, 0xC0, MEM_R | MEM_W)) return;
    /* results handed out from the cache aren't glslc's to free */
    if (in_arena(mem_rd32(obj))) mem_wr32(obj, 0);
    pending_key[t] = glslc_build[0] && !getenv("PEN_NO_GLSLC_CACHE") ? glslc_key(obj, &keyed) : 0;
    if (!keyed) pending_key[t] = 0;
    if (pending_key[t] && pending[t] && glslc_cache_load(pending_key[t], obj)) {
        glslc_hits++;
        LOGI(SUB_GPU, "glslcCompile answered from the cache (%d so far, %d compiled)", glslc_hits, glslc_misses);
        nvn_queue_source(pending[t]);   /* takes it */
        pending[t] = NULL;
        h->c->r[0] = 1;
        h->skip = true;
    }
}

static void glslc_return(hle_call *h)
{
    int t = thread_index(h);
    bool ok = (h->c->r[0] & 0xFF) != 0;
    {   /* how long the compile took, and how fast the code ran (the recompiler's best yardstick) */
        double ms = (double)(pen_now_ns() - glslc_t0[t]) / 1e6;
        uint64_t n = h->c->steps - glslc_s0[t];
        LOGD(SUB_GPU, "glslcCompile: %llu instructions in %.0f ms (%.0f MIPS)", (unsigned long long)n, ms, ms > 0 ? (double)n / ms / 1000.0 : 0.0);
    }
    if (ok && pending[t])
        nvn_queue_source(pending[t]);   /* takes it */
    else
        free(pending[t]);
    pending[t] = NULL;
    if (!ok)
        LOGW(SUB_GPU, "glslcCompile failed in the game");
    else if (pending_key[t]) {
        glslc_misses++;
        glslc_cache_save(pending_key[t], hle_hook_arg(h));
        LOGI(SUB_GPU, "glslcCompile ran (%d so far) and was saved to the cache", glslc_misses);
    }
    pending_key[t] = 0;
}

/* glslcFinalize(compile object): results from the cache are taken back first. */
static void glslc_finalize_entry(hle_call *h)
{
    uint32_t obj = h->c->r[0];
    if (mem_ok(obj, 4, MEM_R | MEM_W) && in_arena(mem_rd32(obj))) mem_wr32(obj, 0);
}

void hle_install_graphics(kernel *k)
{
    display_obj = layer_obj = window_obj = 0;
    nvn_reset();
    /* the graphics driver's memory: NVN is ours, so the driver isn't started */
    hle_replace(k, "_ZN2nv20SetGraphicsAllocatorEPFPvjjS0_EPFvS0_S0_EPFS0_S0_jS0_ES0_", "nv::SetGraphicsAllocator", ret_void, NULL);
    hle_replace(k, "_ZN2nv18InitializeGraphicsEPvj", "nv::InitializeGraphics", ret_void, NULL);
    /* the display */
    hle_replace(k, "_ZN2nn2vi10InitializeEv", "nn::vi::Initialize", ret_void, NULL);
    hle_replace(k, "_ZN2nn2vi8FinalizeEv", "nn::vi::Finalize", ret_void, NULL);
    hle_replace(k, "_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE", "nn::vi::OpenDefaultDisplay", vi_open_default_display, NULL);
    hle_replace(k, "_ZN2nn2vi12CloseDisplayEPNS0_7DisplayE", "nn::vi::CloseDisplay", ret_void, NULL);
    hle_replace(k, "_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE", "nn::vi::CreateLayer", vi_create_layer, NULL);
    hle_replace(k, "_ZN2nn2vi12DestroyLayerEPNS0_5LayerE", "nn::vi::DestroyLayer", ret_void, NULL);
    hle_replace(k, "_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE", "nn::vi::GetNativeWindow", vi_get_native_window, NULL);
    /* glslc: keep each source the game compiles, and answer repeated compiles from the cache */
    glslc_arena = 0;
    glslc_next_slot = 0;
    glslc_build[0] = 0;
    {
        uint32_t at = loader_find_symbol(&k->img, "glslcCompile");
        for (int i = 0; i < k->img.count; i++)
            if (at >= k->img.mods[i].base && at < k->img.mods[i].base + k->img.mods[i].size)
                snprintf(glslc_build, sizeof glslc_build, "%s", k->img.mods[i].build_id);
    }
    hle_hook(k, "glslcCompile", "glslcCompile", glslc_entry, glslc_return, NULL);
    if (!hle_hook(k, "glslcFinalize", "glslcFinalize", glslc_finalize_entry, NULL, NULL))
        glslc_build[0] = 0;   /* without it, results from the cache could reach glslc's allocator: no cache */
    /* NVN */
    hle_replace(k, "nvnBootstrapLoader", "nvnBootstrapLoader", nvn_bootstrap_loader, NULL);
    (void)ret_ok;
}
