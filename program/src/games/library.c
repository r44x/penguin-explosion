#include "games/library.h"
#include "core/log.h"
#include "nx/nso.h"
#include "nx/romfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

library *library_new(keys_set *keys)
{
    library *lib = calloc(1, sizeof *lib);
    if (lib)
        lib->keys = keys;
    return lib;
}

void library_free(library *lib)
{
    if (!lib)
        return;
    for (int i = 0; i < lib->nfiles; i++)
        if (lib->files[i].ok)
            container_close(&lib->files[i].c);
    free(lib);
}

static bool ends_with(const char *s, const char *suffix)
{
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && strcmp(s + n - m, suffix) == 0;
}

static void content_name(const uint8_t id[16], const char *ext, char *out)
{
    for (int i = 0; i < 16; i++)
        sprintf(out + 2 * i, "%02x", id[i]);
    strcpy(out + 32, ext);
}

/* Reads the content meta out of a .cnmt.nca */
static bool read_meta(library *lib, lib_file *f, const pfs_entry *e, cnmt *out)
{
    storage *raw = pfs_entry_storage(f->c.part, e), *fs;
    nca n;
    pfs p;
    char msg[256];
    bool ok = false;

    if (!raw)
        return false;
    if (!nca_open(&n, raw, lib->keys, msg, sizeof msg)) {
        snprintf(f->error, sizeof f->error, "%s: %s", e->name, msg);
        storage_close(raw);
        return false;
    }
    if (!n.have_key) {
        snprintf(f->error, sizeof f->error, "%s", n.key_problem);
    } else if ((fs = nca_fs(&n, 0)) != NULL) {
        if (pfs_open(&p, fs, 0)) {
            for (int i = 0; i < p.count && !ok; i++) {
                if (ends_with(p.entries[i].name, ".cnmt")) {
                    uint8_t *d = p.entries[i].size < (1u << 20) ? storage_read_alloc(fs, p.entries[i].offset, (size_t)p.entries[i].size) : NULL;
                    ok = d && cnmt_parse(out, d, (size_t)p.entries[i].size);
                    free(d);
                }
            }
            pfs_free(&p);
        }
        storage_close(fs);
        if (!ok)
            snprintf(f->error, sizeof f->error, "%s: content meta doesn't decrypt (wrong keys?)", e->name);
    }
    nca_close(&n);
    storage_close(raw);
    return ok;
}

static void add_file(library *lib, const char *path)
{
    lib_file *f;
    if (lib->nfiles >= LIB_MAX_FILES)
        return;
    f = &lib->files[lib->nfiles++];
    memset(f, 0, sizeof *f);
    snprintf(f->path, sizeof f->path, "%s", path);
    if (!container_open(&f->c, path, f->error, sizeof f->error)) {
        LOGW(SUB_FILES, "%s: %s", path, f->error);
        return;
    }
    f->ok = true;

    /* tickets first: eShop content needs their titlekeys */
    for (int i = 0; i < f->c.entries.count; i++) {
        const pfs_entry *e = &f->c.entries.entries[i];
        if (ends_with(e->name, ".tik") && e->size <= 0x1000) {
            uint8_t *d = storage_read_alloc(f->c.part, e->offset, (size_t)e->size);
            ticket t;
            if (d && ticket_parse(&t, d, (size_t)e->size)) {
                if (t.personalized)
                    f->personalized_tickets++;
                else
                    keys_add_titlekey(lib->keys, t.rights_id, t.titlekey);
            }
            free(d);
        }
    }
    for (int i = 0; i < f->c.entries.count && lib->nmetas < LIB_MAX_METAS; i++) {
        const pfs_entry *e = &f->c.entries.entries[i];
        lib_meta *m = &lib->metas[lib->nmetas];
        if (!ends_with(e->name, ".cnmt.nca"))
            continue;
        if (read_meta(lib, f, e, &m->meta)) {
            m->file = lib->nfiles - 1;
            lib->nmetas++;
            LOGI(SUB_FILES, "%s: %s %016llX v%u", fs_basename(path), cnmt_type_name(m->meta.type),
                 (unsigned long long)m->meta.title_id, m->meta.version);
        }
    }
    if (f->personalized_tickets && !f->error[0])
        snprintf(f->error, sizeof f->error,
                 "%d personalized ticket(s): re-dump without console-specific data, or add title.keys",
                 f->personalized_tickets);
}

typedef struct {
    library *lib;
    int depth;
    int added;
    char dir[PEN_PATH_MAX];
} scan_ctx;

static bool scan_cb(const char *name, bool is_dir, void *user)
{
    scan_ctx *s = user;
    char full[PEN_PATH_MAX];
    if (name[0] == '.' || !fs_join(full, s->dir, name))
        return true;
    if (is_dir) {
        if (s->depth < 4) {
            scan_ctx sub = *s;
            sub.depth++;
            sub.added = 0;
            strcpy(sub.dir, full);
            fs_list_dir(full, scan_cb, &sub);
            s->added += sub.added;
        }
    } else if (container_is_candidate(full)) {
        add_file(s->lib, full);
        s->added++;
    }
    return true;
}

int library_add_path(library *lib, const char *path)
{
    if (fs_is_dir(path)) {
        scan_ctx *s = calloc(1, sizeof *s);
        int added;
        if (!s)
            return 0;
        s->lib = lib;
        snprintf(s->dir, sizeof s->dir, "%s", path);
        fs_list_dir(path, scan_cb, s);
        added = s->added;
        free(s);
        return added;
    }
    if (fs_is_file(path)) {
        add_file(lib, path);
        return 1;
    }
    return 0;
}

/* ---- pairing and identification -------------------------------------------------------- */

static const pfs_entry *find_content(library *lib, int meta, int type, char *problem, size_t cap)
{
    const lib_meta *m = &lib->metas[meta];
    const lib_file *f = &lib->files[m->file];
    for (int i = 0; i < m->meta.content_count; i++) {
        char name[48];
        const pfs_entry *e;
        if (m->meta.contents[i].type != type)
            continue;
        content_name(m->meta.contents[i].id, ".nca", name);
        if ((e = pfs_find(&f->c.entries, name)) != NULL)
            return e;
        content_name(m->meta.contents[i].id, ".ncz", name);
        if (pfs_find(&f->c.entries, name))
            snprintf(problem, cap, "%s holds compressed (NCZ) content: decompress it first", fs_basename(f->path));
        else
            snprintf(problem, cap, "%s is missing content %s", fs_basename(f->path), name);
        return NULL;
    }
    snprintf(problem, cap, "no %s content in %s", type == CONTENT_PROGRAM ? "program" : "control",
             fs_basename(f->path));
    return NULL;
}

static bool open_content(library *lib, int meta, int type, nca *n, storage **raw, char *msg, size_t cap)
{
    const pfs_entry *e = find_content(lib, meta, type, msg, cap);
    lib_file *f;
    *raw = NULL;
    if (!e)
        return false;
    f = &lib->files[lib->metas[meta].file];
    *raw = pfs_entry_storage(f->c.part, e);
    if (!*raw || !nca_open(n, *raw, lib->keys, msg, cap)) {
        storage_close(*raw);
        *raw = NULL;
        return false;
    }
    if (!n->have_key) {
        snprintf(msg, cap, "%s", n->key_problem);
        nca_close(n);
        storage_close(*raw);
        *raw = NULL;
        return false;
    }
    return true;
}

static void identify(library *lib, lib_game *g)
{
    int src = g->patch >= 0 ? g->patch : g->base;
    nca n;
    storage *raw, *fs;
    char msg[256];

    /* main's build ID tells builds apart, whatever the file is called */
    if (open_content(lib, src, CONTENT_PROGRAM, &n, &raw, msg, sizeof msg)) {
        int idx = nca_find_fs(&n, NCA_FS_PFS0);
        if (idx >= 0 && (fs = nca_fs(&n, idx)) != NULL) {
            pfs p;
            if (pfs_open(&p, fs, 0)) {
                const pfs_entry *e = pfs_find(&p, "main");
                storage *ms = e ? pfs_entry_storage(fs, e) : NULL;
                nso m;
                if (ms && nso_read_header(&m, ms))
                    nso_build_id_hex(&m, g->build_id);
                storage_close(ms);
                pfs_free(&p);
            }
            storage_close(fs);
        }
        nca_close(&n);
        storage_close(raw);
        if (!g->build_id[0] && !g->problem[0])
            snprintf(g->problem, sizeof g->problem, "The game's code can't be read. The dump may be damaged, or the keys may be wrong.");
    } else if (!g->problem[0]) {
        snprintf(g->problem, sizeof g->problem, "%s", msg);
    }

    /* name and display version from control.nacp (an update carries a complete one) */
    if (open_content(lib, src, CONTENT_CONTROL, &n, &raw, msg, sizeof msg)) {
        int idx = nca_find_fs(&n, NCA_FS_ROMFS);
        if (idx >= 0 && (fs = nca_fs(&n, idx)) != NULL) {
            romfs r;
            uint64_t off, size;
            if (romfs_open(&r, fs)) {
                if (romfs_find(&r, "/control.nacp", &off, &size) && size >= 0x3070 && size <= 0x10000) {
                    uint8_t *d = storage_read_alloc(fs, off, (size_t)size);
                    nacp *nc = malloc(sizeof *nc);
                    if (d && nc && nacp_parse(nc, d, (size_t)size)) {
                        snprintf(g->name, sizeof g->name, "%s", nacp_best_name(nc));
                        snprintf(g->display_version, sizeof g->display_version, "%s", nc->display_version);
                        g->languages = nc->supported_languages;
                    }
                    free(nc);
                    free(d);
                }
                romfs_close(&r);
            }
            storage_close(fs);
        }
        nca_close(&n);
        storage_close(raw);
    }

    if (g->build && g->build->build_id && g->build_id[0] && strcmp(g->build->build_id, g->build_id) != 0) {
        g->build_id_unexpected = true;
        LOGW(SUB_FILES, "%016llX v%u: build ID %s, expected %s", (unsigned long long)g->app_id, g->version,
             g->build_id, g->build->build_id);
    }
    if (!g->build && g->build_id[0]) {
        /* an unexpected version number with a build we know (or not) */
        const known_build *b = versions_find_build_id(g->build_id);
        if (b && b->title_id == g->app_id)
            g->build = b;
    }
}

static bool have_game(const library *lib, uint64_t app, uint32_t version, bool with_base)
{
    for (int i = 0; i < lib->ngames; i++)
        if (lib->games[i].app_id == app && lib->games[i].version == version && (lib->games[i].base >= 0) == with_base)
            return true;
    return false;
}

static lib_game *new_game(library *lib, uint64_t app, int base, int patch, uint32_t version)
{
    lib_game *g;
    if (lib->ngames >= LIB_MAX_GAMES || have_game(lib, app, version, base >= 0))
        return NULL;
    g = &lib->games[lib->ngames++];
    memset(g, 0, sizeof *g);
    g->app_id = app;
    g->base = base;
    g->patch = patch;
    g->version = version;
    g->title = versions_find_title(app);
    g->build = versions_find_build(app, version);
    return g;
}

static int game_order(const void *a, const void *b)
{
    const lib_game *x = a, *y = b;
    int gx = x->title ? x->title->game : 99, gy = y->title ? y->title->game : 99;
    if (gx != gy) return gx < gy ? -1 : 1;
    if (x->app_id != y->app_id) return x->app_id < y->app_id ? -1 : 1;
    if (x->version != y->version) return x->version > y->version ? -1 : 1;
    return 0;
}

void library_resolve(library *lib)
{
    lib->ngames = 0;
    for (int b = 0; b < lib->nmetas; b++) {
        const cnmt *bm = &lib->metas[b].meta;
        if (bm->type != CNMT_APPLICATION)
            continue;
        new_game(lib, bm->title_id, b, -1, bm->version);
        for (int p = 0; p < lib->nmetas; p++) {
            const cnmt *pm = &lib->metas[p].meta;
            if (pm->type == CNMT_PATCH && pm->application_id == bm->title_id)
                new_game(lib, bm->title_id, b, p, pm->version);
        }
    }
    for (int p = 0; p < lib->nmetas; p++) {
        const cnmt *pm = &lib->metas[p].meta;
        lib_game *g;
        if (pm->type != CNMT_PATCH || have_game(lib, pm->application_id, pm->version, true))
            continue;
        g = new_game(lib, pm->application_id, -1, p, pm->version);
        if (g)
            snprintf(g->problem, sizeof g->problem, "Update v%u was found, but not its base game. Add the base game to your games folder.", pm->version);
    }
    for (int i = 0; i < lib->ngames; i++) {
        lib_game *g = &lib->games[i];
        if (!g->title)
            continue;          /* other titles are listed but not identified further */
        identify(lib, g);
        if (!g->problem[0] && !g->build)
            snprintf(g->problem, sizeof g->problem, "This version (v%u, build %s) isn't known yet.", g->version,
                     g->build_id[0] ? g->build_id : "?");
    }
    qsort(lib->games, (size_t)lib->ngames, sizeof lib->games[0], game_order);
}

void library_game_id(const lib_game *g, char *out, size_t cap)
{
    if (g->title)
        snprintf(out, cap, "%s-%s-%s", g->title->slug, g->title->family_id,
                 g->build ? g->build->display : g->display_version[0] ? g->display_version : "unknown");
    else
        snprintf(out, cap, "%016llX-v%u", (unsigned long long)g->app_id, g->version);
}

const lib_game *library_find_game(const library *lib, const char *id)
{
    char gid[96];
    for (int i = 0; i < lib->ngames; i++) {
        library_game_id(&lib->games[i], gid, sizeof gid);
        if (strcmp(gid, id) == 0)
            return &lib->games[i];
    }
    return NULL;
}

bool library_read_control(library *lib, const lib_game *g, const char *path, uint8_t **data, size_t *size)
{
    int src = g->patch >= 0 ? g->patch : g->base;
    nca n;
    storage *raw, *fs;
    char msg[256];
    bool ok = false;
    *data = NULL;
    *size = 0;
    if (src < 0 || !open_content(lib, src, CONTENT_CONTROL, &n, &raw, msg, sizeof msg))
        return false;
    {
        int idx = nca_find_fs(&n, NCA_FS_ROMFS);
        if (idx >= 0 && (fs = nca_fs(&n, idx)) != NULL) {
            romfs r;
            uint64_t off, sz;
            if (romfs_open(&r, fs)) {
                if (romfs_find(&r, path, &off, &sz) && sz <= (16u << 20) && (*data = storage_read_alloc(fs, off, (size_t)sz)) != NULL) {
                    *size = (size_t)sz;
                    ok = true;
                }
                romfs_close(&r);
            }
            storage_close(fs);
        }
    }
    nca_close(&n);
    storage_close(raw);
    return ok;
}

bool library_read_icon(library *lib, const lib_game *g, uint8_t **data, size_t *size)
{
    static const char *const langs[] = {"AmericanEnglish", "BritishEnglish", "Japanese", "French", "German",
                                        "LatinAmericanSpanish", "Spanish", "Italian", "Dutch", "CanadianFrench",
                                        "Portuguese", "Russian", "Korean", "TraditionalChinese", "SimplifiedChinese",
                                        "BrazilianPortuguese"};
    for (size_t i = 0; i < sizeof langs / sizeof *langs; i++) {
        char path[64];
        snprintf(path, sizeof path, "/icon_%s.dat", langs[i]);
        if (library_read_control(lib, g, path, data, size))
            return true;
    }
    return false;
}

static const char *file_kind(const char *path)
{
    return fs_has_ext(path, ".xci") ? "XCI" : "NSP";
}

void library_game_format(const library *lib, const lib_game *g, char *out, size_t cap)
{
    const char *base = g->base >= 0 ? file_kind(lib->files[lib->metas[g->base].file].path) : NULL;
    const char *patch = g->patch >= 0 ? file_kind(lib->files[lib->metas[g->patch].file].path) : NULL;
    if (base && patch && strcmp(base, patch) != 0) snprintf(out, cap, "%s + %s", base, patch);
    else snprintf(out, cap, "%s", base ? base : patch ? patch : "?");
}

/* ---- reading a combination ------------------------------------------------------------- */

bool library_open_game(library *lib, const lib_game *g, game_handle *h, char *msg, size_t cap)
{
    return library_open_content(lib, g, CONTENT_PROGRAM, h, msg, cap);
}

bool library_open_content(library *lib, const lib_game *g, int type, game_handle *h, char *msg, size_t cap)
{
    memset(h, 0, sizeof *h);
    if (g->base < 0) {
        snprintf(msg, cap, "the base game is missing");
        return false;
    }
    if (!open_content(lib, g->base, type, &h->base, &h->base_raw, msg, cap))
        return false;
    h->have_base = true;
    if (g->patch >= 0) {
        if (!open_content(lib, g->patch, type, &h->patch, &h->patch_raw, msg, cap)) {
            if (type == CONTENT_PROGRAM) {
                game_close(h);
                return false;
            }
            return true;   /* an update needn't carry every content: the base game's is the one */
        }
        h->have_patch = true;
    }
    return true;
}

void game_close(game_handle *h)
{
    if (h->have_patch)
        nca_close(&h->patch);
    if (h->have_base)
        nca_close(&h->base);
    storage_close(h->patch_raw);
    storage_close(h->base_raw);
    memset(h, 0, sizeof *h);
}

storage *game_exefs(game_handle *h, char *msg, size_t cap)
{
    nca *n = h->have_patch ? &h->patch : &h->base;
    int idx = nca_find_fs(n, NCA_FS_PFS0);
    storage *s = idx >= 0 ? nca_fs(n, idx) : NULL;
    if (!s)
        snprintf(msg, cap, "the program has no ExeFS");
    return s;
}

storage *game_romfs(game_handle *h, char *msg, size_t cap)
{
    storage *s;
    if (h->have_patch) {
        int idx = nca_find_fs(&h->patch, NCA_FS_ROMFS);
        if (idx < 0) {
            snprintf(msg, cap, "the update has no RomFS");
            return NULL;
        }
        if (h->patch.sec[idx].enc_type == NCA_ENC_BKTR)
            return nca_patched_romfs(&h->patch, &h->base, msg, cap);
        s = nca_fs(&h->patch, idx);         /* an update with a complete RomFS of its own */
    } else {
        int idx = nca_find_fs(&h->base, NCA_FS_ROMFS);
        s = idx >= 0 ? nca_fs(&h->base, idx) : NULL;
    }
    if (!s)
        snprintf(msg, cap, "can't open the RomFS");
    return s;
}

typedef struct {
    void (*cb)(const char *, uint64_t, uint64_t, void *);
    void *user;
    const char *what;
} verify_ctx;

static void verify_progress(uint64_t done, uint64_t total, void *user)
{
    verify_ctx *v = user;
    if (v->cb)
        v->cb(v->what, done, total, v->user);
}

bool game_verify(game_handle *h, void (*progress)(const char *what, uint64_t done, uint64_t total, void *user),
                 void *user, char *msg, size_t cap)
{
    nca *prog = h->have_patch ? &h->patch : &h->base;
    int ei = nca_find_fs(prog, NCA_FS_PFS0), ri;
    verify_ctx v = {progress, user, "exefs"};
    storage *sec;
    uint64_t bad = 0;
    bool ok;

    sec = ei >= 0 ? nca_section_storage(prog, ei) : NULL;
    if (!sec || !nca_verify_section(sec, &prog->sec[ei], verify_progress, &v, &bad)) {
        snprintf(msg, cap, "ExeFS doesn't match its hashes (block %llu): damaged dump or wrong keys",
                 (unsigned long long)bad);
        return false;
    }
    v.what = "romfs";
    if (h->have_patch && (ri = nca_find_fs(&h->patch, NCA_FS_ROMFS)) >= 0 &&
        h->patch.sec[ri].enc_type == NCA_ENC_BKTR) {
        sec = nca_patched_section(&h->patch, &h->base, msg, cap);
        if (!sec)
            return false;
        ok = nca_verify_section(sec, &h->patch.sec[ri], verify_progress, &v, &bad);
        storage_close(sec);
    } else {
        nca *n = h->have_patch ? &h->patch : &h->base;
        ri = nca_find_fs(n, NCA_FS_ROMFS);
        sec = ri >= 0 ? nca_section_storage(n, ri) : NULL;
        ok = sec && nca_verify_section(sec, &n->sec[ri], verify_progress, &v, &bad);
    }
    if (!ok)
        snprintf(msg, cap, "RomFS doesn't match its hashes (block %llu): damaged dump or wrong keys",
                 (unsigned long long)bad);
    return ok;
}
