#include "recomp/recomp.h"

#include "core/fs.h"
#include "core/log.h"
#include "core/thread.h"
#include "games/install.h"
#include "hos/memory.h"
#include "recomp/codegen.h"
#include "recomp/pen_rt.h"
#include "recomp/tcc_build.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define MODULE_EXT ".dll"
#else
#include <dlfcn.h>
#define MODULE_EXT ".so"
#endif

bool recomp_dir_for(const char *id, char *out, size_t cap)
{
    char dir[PEN_PATH_MAX];
    return cap >= PEN_PATH_MAX && install_dir_for(id, dir, sizeof dir) && fs_join(out, dir, "recomp");
}

/* ---- the entries the analysis starts from ---- */

typedef struct {
    uint32_t *v;
    size_t n, cap;
} u32_list;

static void add(u32_list *l, uint32_t v)
{
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 1024;
        uint32_t *p = realloc(l->v, cap * sizeof *p);
        if (!p) return;
        l->v = p;
        l->cap = cap;
    }
    l->v[l->n++] = v;
}

#define DT_REL 17
#define DT_RELSZ 18
#define DT_JMPREL 23
#define DT_PLTRELSZ 2
#define R_ARM_RELATIVE 23

/* Exported symbols, the start, and every R_ARM_RELATIVE pointer into the code (vtables, callbacks,
   jump tables of function pointers): before rtld runs they still hold module-relative offsets. */
static void module_entries(const game_image *img, const loaded_module *m, u32_list *out)
{
    uint32_t text_end = m->text + m->text_size, mod0, dyn, rel = 0, relsz = 0, jmprel = 0, pltsz = 0;
    for (uint32_t k = 0; k < m->nsyms; k++)
        if (m->sym_addr[k] >= m->text && m->sym_addr[k] < text_end && !(m->sym_addr[k] & 3)) add(out, m->sym_addr[k]);
    if (img->entry >= m->text && img->entry < text_end) add(out, img->entry);
    add(out, m->text);   /* rtld's start, and harmless elsewhere */
    if (!mem_ok(m->base + 4, 4, MEM_R)) return;
    mod0 = m->base + mem_rd32(m->base + 4);
    if (!mem_ok(mod0, 8, MEM_R) || memcmp(mem_ptr(mod0), "MOD0", 4) != 0) return;
    dyn = mod0 + mem_rd32(mod0 + 4);
    for (uint32_t p = dyn; mem_ok(p, 8, MEM_R); p += 8) {
        uint32_t tag = mem_rd32(p), val = mem_rd32(p + 4);
        if (tag == 0) break;
        if (tag == DT_REL) rel = val;
        else if (tag == DT_RELSZ) relsz = val;
        else if (tag == DT_JMPREL) jmprel = val;
        else if (tag == DT_PLTRELSZ) pltsz = val;
    }
    for (int pass = 0; pass < 2; pass++) {
        uint32_t start = m->base + (pass ? jmprel : rel), size = pass ? pltsz : relsz;
        if (!(pass ? jmprel : rel) || !mem_ok(start, size, MEM_R)) continue;
        for (uint32_t k = 0; k + 8 <= size; k += 8) {
            uint32_t off = mem_rd32(start + k), info = mem_rd32(start + k + 4), at = m->base + off, target;
            if ((info & 0xFF) != R_ARM_RELATIVE || !mem_ok(at, 4, MEM_R)) continue;
            target = m->base + mem_rd32(at);
            if (target >= m->text && target < text_end && !(target & 3)) add(out, target);
        }
    }
}

/* ---- hints: functions found running on the interpreter ---- */

static u32_list hints_now;         /* this session's */
static uint32_t hints_seen[65536]; /* a racy cache in front of the lock (a miss only costs a lock) */
static pen_mutex hints_lock;
static bool hints_lock_ready;

static void uncompiled(uint32_t pc)
{
    uint32_t h = (pc >> 2) & 0xFFFF;
    if (pc - a32_game_lo >= a32_game_hi - a32_game_lo) return;   /* the HLE thunks: never recompiled */
    if (hints_seen[h] == pc) return;
    hints_seen[h] = pc;
    pen_mutex_lock(&hints_lock);
    for (size_t k = 0; k < hints_now.n; k++)
        if (hints_now.v[k] == pc) { pen_mutex_unlock(&hints_lock); return; }
    add(&hints_now, pc);
    pen_mutex_unlock(&hints_lock);
}

static void read_hints(const char *dir, u32_list *out)
{
    char path[PEN_PATH_MAX], line[32];
    FILE *f;
    if (!fs_join(path, dir, "hints.txt") || !(f = fs_open(path, "rb"))) return;
    while (fgets(line, sizeof line, f)) {
        unsigned long v = strtoul(line, NULL, 16);
        if (v) add(out, (uint32_t)v);
    }
    fclose(f);
}

static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

int recomp_save_hints(const char *dir)
{
    u32_list all = {0};
    char path[PEN_PATH_MAX];
    FILE *f;
    size_t before, n = 0;
    if (!hints_now.n) return 0;
    read_hints(dir, &all);
    before = all.n;
    pen_mutex_lock(&hints_lock);
    for (size_t k = 0; k < hints_now.n; k++) add(&all, hints_now.v[k]);
    pen_mutex_unlock(&hints_lock);
    qsort(all.v, all.n, sizeof *all.v, cmp_u32);
    for (size_t k = 0; k < all.n; k++)   /* unique */
        if (!n || all.v[n - 1] != all.v[k]) all.v[n++] = all.v[k];
    if (fs_join(path, dir, "hints.txt") && (f = fs_open(path, "wb")) != NULL) {
        for (size_t k = 0; k < n; k++) fprintf(f, "%08X\n", all.v[k]);
        fclose(f);
    }
    free(all.v);
    LOGI(SUB_CPU, "recompiler hints: %zu functions ran on the interpreter (%zu in hints.txt)", hints_now.n, n);
    return (int)(n > before ? n - before : 0);
}

static size_t count_built_hints(const char *dir)
{
    char path[PEN_PATH_MAX], line[32];
    FILE *f;
    if (!fs_join(path, dir, "hints.built") || !(f = fs_open(path, "rb"))) return 0;
    line[0] = 0;
    if (!fgets(line, sizeof line, f)) line[0] = 0;
    fclose(f);
    return (size_t)strtoul(line, NULL, 10);
}

size_t recomp_hint_count(const char *dir)
{
    u32_list h = {0};
    size_t n;
    read_hints(dir, &h);
    n = h.n;
    free(h.v);
    return n;
}

size_t recomp_new_hint_count(const char *dir)
{
    size_t all = recomp_hint_count(dir), built = count_built_hints(dir);
    return all > built ? all - built : 0;
}

bool recomp_rebuild_requested(const char *dir)
{
    char flag[PEN_PATH_MAX];
    return fs_join(flag, dir, "rebuild") && fs_is_file(flag);
}

bool recomp_hints_pending(const char *dir)
{
    return recomp_rebuild_requested(dir) || recomp_new_hint_count(dir) > 0;
}

bool recomp_request_rebuild(const char *dir)
{
    char flag[PEN_PATH_MAX];
    FILE *f;
    if (!fs_mkdirs(dir) || !fs_join(flag, dir, "rebuild") || !(f = fs_open(flag, "wb"))) return false;
    fputs("asked from the in-game menu\n", f);
    fclose(f);
    return true;
}

bool recomp_build(const game_image *img, const char *dir, recomp_progress progress, void *user, char *msg, size_t cap)
{
    u32_list hints = {0};
    if (!fs_mkdirs(dir)) {
        snprintf(msg, cap, "can't create %s", dir);
        return false;
    }
    read_hints(dir, &hints);
    for (int i = 0; i < img->count; i++) {
        const loaded_module *m = &img->mods[i];
        char mdir[PEN_PATH_MAX], lib[PEN_PATH_MAX], log[PEN_PATH_MAX], file[64];
        u32_list ents = {0};
        cg_module cm;
        cg_stats st;
        char **files = NULL;
        bool ok;
        if (progress) progress(m->name, i, img->count, user);
        module_entries(img, m, &ents);
        for (size_t k = 0; k < hints.n; k++)   /* what earlier sessions ran on the interpreter */
            if (hints.v[k] >= m->text && hints.v[k] < m->text + m->text_size) add(&ents, hints.v[k]);
        memset(&cm, 0, sizeof cm);
        cm.name = m->name;
        cm.build_id = m->build_id;
        cm.text = m->text;
        cm.text_size = m->text_size;
        cm.entries = ents.v;
        cm.nentries = ents.n;
        snprintf(file, sizeof file, "%s%s", m->name, MODULE_EXT);
        if (!fs_join(mdir, dir, m->name) || !fs_join(lib, dir, file) || !fs_join(log, mdir, "build.log")) {
            free(ents.v);
            free(hints.v);
            snprintf(msg, cap, "path too long");
            return false;
        }
        ok = cg_generate(&cm, mdir, &files, &st, msg, cap);
        free(ents.v);
        if (!ok) { free(hints.v); return false; }
        LOGI(SUB_CPU, "recompiler: %s: %d functions, %llu instructions (%llu native, %.1f%%), %llu entries, %d files",
             m->name, st.functions, (unsigned long long)st.instructions, (unsigned long long)st.native,
             st.instructions ? 100.0 * (double)st.native / (double)st.instructions : 0.0, (unsigned long long)st.entries, st.files);
        ok = tcc_build_module((const char *const *)files, st.files, lib, mdir, log, msg, cap);
        for (int k = 0; k < st.files; k++) free(files[k]);
        free(files);
        if (!ok) { free(hints.v); return false; }
    }
    {   /* how many hints these libraries were built with */
        char path[PEN_PATH_MAX];
        FILE *f;
        if (fs_join(path, dir, "hints.built") && (f = fs_open(path, "wb")) != NULL) {
            fprintf(f, "%zu\n", hints.n);
            fclose(f);
        }
        if (fs_join(path, dir, "rebuild") && fs_is_file(path)) fs_remove(path);
    }
    free(hints.v);
    if (progress) progress("done", img->count, img->count, user);
    return true;
}

/* ---- the dispatch table: address -> native function ---- */

typedef struct {
    uint32_t pc;
    a32_native_fn fn;
} slot;

static slot *table;
static uint32_t table_cap, table_n;

static uint32_t hash(uint32_t pc) { return ((pc >> 2) * 2654435761u) & (table_cap - 1); }

static a32_native_fn lookup(uint32_t pc)
{
    for (uint32_t h = hash(pc);; h = (h + 1) & (table_cap - 1)) {
        if (table[h].pc == pc) return table[h].fn;
        if (!table[h].fn) return NULL;
    }
}

static bool table_add(uint32_t pc, a32_native_fn fn)
{
    if ((table_n + 1) * 2 > table_cap) {
        slot *old = table;
        uint32_t old_cap = table_cap;
        table_cap = table_cap ? table_cap * 2 : 1u << 16;
        table = calloc(table_cap, sizeof *table);
        if (!table) { table = old; table_cap = old_cap; return false; }
        table_n = 0;
        for (uint32_t k = 0; k < old_cap; k++)
            if (old[k].fn) table_add(old[k].pc, old[k].fn);
        free(old);
    }
    for (uint32_t h = hash(pc);; h = (h + 1) & (table_cap - 1)) {
        if (!table[h].fn) { table[h].pc = pc; table[h].fn = fn; table_n++; return true; }
        if (table[h].pc == pc) return true;   /* the first module to cover an address keeps it */
    }
}

typedef const pen_module *(*module_fn)(const pen_rt *rt);

/* the same library functions the interpreter calls (VSQRT, VFMA ...) */
static double rt_sqrt(double v) { return sqrt(v); }
static double rt_minmax(double a, double b, uint32_t min) { return min ? fmin(a, b) : fmax(a, b); }
static float rt_minmaxf(float a, float b, uint32_t min) { return min ? fminf(a, b) : fmaxf(a, b); }
static double rt_fma(double a, double b, double c) { return fma(a, b, c); }
static float rt_fmaf(float a, float b, float c) { return fmaf(a, b, c); }

static a32_stop rt_exec(a32_cpu *c, uint32_t ins)
{
    c->single_steps++;   /* statistics: what the recompiled code still leaves to the interpreter */
    return a32_exec(c, ins);
}

static const pen_rt *rt_api(void)
{
    static pen_rt rt;
    rt.mem = g_mem;
    rt.perm = g_mem_perm;
    rt.exec = rt_exec;
    rt.call = a32_call;
    rt.cas = a32_cas;
    rt.fence = a32_fence;
    rt.sqrt = rt_sqrt;
    rt.round_rm = a32_round_rm;
    rt.minmax = rt_minmax;
    rt.minmaxf = rt_minmaxf;
    rt.fma = rt_fma;
    rt.fmaf = rt_fmaf;
    rt.round = a32_round;
    return &rt;
}

bool recomp_load_file(const char *path, const char *name, const char *build_id)
{
    char sym[96];
    module_fn get = NULL;
    const pen_module *pm;
    snprintf(sym, sizeof sym, "pen_module_%s", name);
    if (!fs_is_file(path)) return false;
#ifdef _WIN32
    {
        wchar_t wpath[PEN_PATH_MAX];
        HMODULE h;
        if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, PEN_PATH_MAX)) return false;
        if (!(h = LoadLibraryW(wpath))) {
            LOGW(SUB_CPU, "can't load %s (error %lu)", path, (unsigned long)GetLastError());
            return false;
        }
        get = (module_fn)(void (*)(void))GetProcAddress(h, sym);
    }
#else
    {
        void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            LOGW(SUB_CPU, "can't load %s: %s", path, dlerror());
            return false;
        }
        *(void **)&get = dlsym(h, sym);
    }
#endif
    if (!get || !(pm = get(rt_api()))) {
        LOGW(SUB_CPU, "%s has no %s", path, sym);
        return false;
    }
    if (pm->abi != PEN_MODULE_ABI || strcmp(pm->build_id, build_id) != 0) {
        LOGW(SUB_CPU, "%s was built for other code (ABI %d, build %s): recompile", path, pm->abi, pm->build_id);
        return false;
    }
    for (int k = 0; k < pm->count; k++)
        if (!table_add(pm->entries[k].pc, pm->entries[k].fn)) return false;
    LOGI(SUB_CPU, "recompiled module %s: %d entry points", name, pm->count);
    a32_native_lookup = lookup;
    return true;
}

static bool load_one(const loaded_module *m, const char *dir)
{
    char file[64], path[PEN_PATH_MAX];
    snprintf(file, sizeof file, "%s%s", m->name, MODULE_EXT);
    if (!fs_join(path, dir, file)) return false;
    if (recomp_load_file(path, m->name, m->build_id)) return true;
    /* a library from an older Penguin Explosion (another ABI) or another build of the game: the
       launcher recompiles before the next start instead of playing on the interpreter for good */
    if (fs_is_file(path) && recomp_request_rebuild(dir))
        LOGI(SUB_CPU, "%s will be recompiled before the next start", m->name);
    return false;
}

int recomp_load(const game_image *img, const char *dir)
{
    int n = 0;
    for (int i = 0; i < img->count; i++) {
        const loaded_module *m = &img->mods[i];
        if (!i || m->base < a32_game_lo) a32_game_lo = m->base;
        if (!i || m->base + m->size > a32_game_hi) a32_game_hi = m->base + m->size;
        if (load_one(m, dir)) n++;
    }
    if (n) {   /* note what the libraries don't cover, for next time */
        if (!hints_lock_ready) { pen_mutex_init(&hints_lock); hints_lock_ready = true; }
        a32_uncompiled_hook = uncompiled;
    }
    return n;
}
