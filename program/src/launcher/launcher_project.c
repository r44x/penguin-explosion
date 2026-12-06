/* Penguin Explosion's launcher provider (launcher_provider.h, the template's docs/LAUNCHER.md).
     scan     every version of Prinny 1 and 2: the copies already taken out of a dump (Ready once
              recompiled), the games in the user's dumps (identified by their title ID and build,
              games/library.c), and one Not found cartridge for each release with neither. A
              release is a game and its family (Western: North America and Europe share one build;
              Japan); its versions share a cartridge.
     prepare  copy the game out of its dump (games/install.c) when it isn't yet, then recompile
              (penguin-tcc), with the picture from the game's own icon
     play     the game window (launcher_play_title)
     extra    "Recompile" on a Ready version whose play found code the last recompilation missed */
#include "launcher/launcher_provider.h"

#include "core/fs.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/thread.h"
#include "formats/jpeg.h"
#include "games/install.h"
#include "games/library.h"
#include "games/versions.h"
#include "launcher/launcher.h"
#include "recomp/recomp.h"
#include "ui/ui_image.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Versions whose play found code the last recompilation missed (the Recompile button). Written by
   the scan (a worker thread), read by the UI thread. */
static struct {
    pen_mutex lock;
    bool ready;
    char ids[LV_MAX_ENTRIES][48];
    int n;
} hints;

static const char *region_of(const known_title *t)
{
    return strcmp(t->family_id, "jpn") == 0 ? "Japan" : "America, Europe";
}

/* The launcher's picture lives in the version's own folder (generated/prinny1/west-1.0.3), which
   install_game fills without clearing it. */
static void picture_path(const char *id, char *out, size_t cap)
{
    char dir[PEN_PATH_MAX];
    if (!install_dir_for(id, dir, sizeof dir) || !fs_join(out, dir, "picture.bmp")) out[0] = 0;
    (void)cap;
}

static lv_entry *find_or_add(lv_entry *out, int *n, int cap, const char *id)
{
    for (int i = 0; i < *n; i++)
        if (strcmp(out[i].id, id) == 0) return &out[i];
    if (*n == cap) return NULL;
    memset(&out[*n], 0, sizeof out[*n]);
    snprintf(out[*n].id, sizeof out[*n].id, "%s", id);
    out[*n].pic_w = out[*n].pic_h = 1;   /* a Switch icon is square */
    picture_path(id, out[*n].picture, sizeof out[*n].picture);
    return &out[(*n)++];
}

static void set_release(lv_entry *e, const known_title *t)
{
    snprintf(e->release, sizeof e->release, "%s-%s", t->slug, t->family_id);
    snprintf(e->region, sizeof e->region, "%s", region_of(t));
}

/* The game's icon (a JPEG) as the launcher's picture, once: it is kept in the version's folder. */
static void save_icon(const char *id, const uint8_t *jpg, size_t size)
{
    char err[128], path[PEN_PATH_MAX], dir[PEN_PATH_MAX];
    int w, h;
    uint8_t *rgba = jpeg_decode(jpg, size, &w, &h, err, sizeof err);
    if (!rgba) {
        LOGW(SUB_LAUNCHER, "%s: icon: %s", id, err);
        return;
    }
    picture_path(id, path, sizeof path);
    if (!path[0] || !fs_dirname(dir, path) || !fs_mkdirs(dir) || !ui_image_save_bmp(path, rgba, w, h))
        LOGW(SUB_LAUNCHER, "%s: could not save the launcher's picture (it draws a tile instead)", id);
    free(rgba);
}

static void icon_from_install(const installed_game *ig)
{
    char path[PEN_PATH_MAX];
    int64_t size;
    uint8_t *d;
    FILE *f;
    if (!fs_join(path, ig->dir, "icon.jpg") || (size = fs_size(path)) <= 0 || size > (4 << 20)) return;
    if (!(d = malloc((size_t)size))) return;
    if ((f = fs_open(path, "rb")) != NULL) {
        if (fread(d, 1, (size_t)size, f) == (size_t)size) save_icon(ig->id, d, (size_t)size);
        fclose(f);
    }
    free(d);
}

/* Native code that is there and up to date with what an earlier session asked for (the in-game
   menu's rebuild). Code found on the interpreter in play doesn't count: it runs meanwhile, and the
   Recompile button offers to take it in. */
static bool has_native_code(const installed_game *ig, size_t *new_hints)
{
    char dir[PEN_PATH_MAX], lib[PEN_PATH_MAX];
#ifdef _WIN32
    const char *name = "main.dll";
#else
    const char *name = "main.so";
#endif
    *new_hints = 0;
    if (!fs_join(dir, ig->dir, "recomp")) return false;
    *new_hints = recomp_new_hint_count(dir);
    return fs_join(lib, dir, name) && fs_is_file(lib) && !recomp_rebuild_requested(dir);
}

typedef struct { int n, depth; char dir[PEN_PATH_MAX]; } count_ctx;

/* Files that look like dumps (two levels of subfolders), only to tell "no dumps" from "no keys":
   what they are is read from them (games/library.c), never from their names. */
static bool count_cb(const char *name, bool is_dir, void *user)
{
    count_ctx *c = user;
    if (!is_dir && (fs_has_ext(name, ".nsp") || fs_has_ext(name, ".xci"))) c->n++;
    else if (is_dir && c->depth < 2 && name[0] != '.') {
        char parent[PEN_PATH_MAX];
        snprintf(parent, sizeof parent, "%s", c->dir);
        if (fs_join(c->dir, parent, name)) {
            c->depth++;
            fs_list_dir(c->dir, count_cb, c);
            c->depth--;
        }
        snprintf(c->dir, sizeof c->dir, "%s", parent);
    }
    return true;
}

static void add_dumps(library *lib, lv_entry *out, int *n, int cap)
{
    for (int i = 0; i < lib->ngames; i++) {
        const lib_game *g = &lib->games[i];
        char id[64];
        lv_entry *e;
        if (!g->title || g->base < 0) continue;   /* an update alone can't be played */
        library_game_id(g, id, sizeof id);
        if (!(e = find_or_add(out, n, cap, id))) continue;
        if (!e->release[0]) {   /* not copied out yet */
            set_release(e, g->title);
            snprintf(e->name, sizeof e->name, "%s", g->name[0] ? g->name : g->title->name);
            snprintf(e->version, sizeof e->version, "%s", g->build ? g->build->display : g->display_version);
            library_game_format(lib, g, e->format, sizeof e->format);
            e->order = (int)(g->version >> 16);
            if (g->problem[0]) {
                e->state = LV_CANT_RECOMPILE;
                snprintf(e->problem, sizeof e->problem, "%s", g->problem);
            } else if (!versions_playable(g->build)) {
                e->state = LV_CANT_RECOMPILE;
                snprintf(e->problem, sizeof e->problem, "%s",
                         "This version isn't supported yet. Add the game's 1.0.3 update to your games folder.");
            } else {
                e->state = LV_NOT_RECOMPILED;
                e->untested = g->build->support == BUILD_UNTESTED;
            }
        }
        if (!fs_is_file(e->picture)) {
            uint8_t *icon;
            size_t size;
            if (library_read_icon(lib, g, &icon, &size)) {
                save_icon(e->id, icon, size);
                free(icon);
            }
        }
    }
}

/* A release with nothing found has no control.nacp to name it: the game's official name, as the
   Western title's table gives it ("Prinny: Can I Really Be the Hero?"), the region saying which. The
   Japanese releases' own names come from their dumps once one is found (none seen yet). */
static const char *official_name(const known_title *kt)
{
    for (int t = 0; versions_title(t); t++)
        if (versions_title(t)->game == kt->game && strcmp(versions_title(t)->family_id, "west") == 0) return versions_title(t)->name;
    return kt->name;
}

static int scan(void *user, const char *games_dir, lv_entry *out, int cap)
{
    static installed_game inst[32];
    char msg[256];
    char hint_ids[LV_MAX_ENTRIES][48];
    int n = 0, ninst = install_list(inst, 32), nhints = 0;
    bool keys_missing = false;
    keys_set *keys = NULL;
    count_ctx c;
    (void)user;

    for (int i = 0; i < ninst; i++) {
        const known_title *t = versions_find_title(inst[i].title_id);
        const known_build *b = versions_find(inst[i].title_id, inst[i].version, inst[i].build_id);
        size_t new_hints;
        lv_entry *e;
        if (!t || !(e = find_or_add(out, &n, cap, inst[i].id))) continue;
        set_release(e, t);
        snprintf(e->name, sizeof e->name, "%s", inst[i].name[0] ? inst[i].name : t->name);
        snprintf(e->version, sizeof e->version, "%s", inst[i].display_version);
        snprintf(e->format, sizeof e->format, "%s", inst[i].format);
        e->order = (int)(inst[i].version >> 16);
        e->untested = b && b->support == BUILD_UNTESTED;
        e->state = has_native_code(&inst[i], &new_hints) ? LV_READY : LV_NOT_RECOMPILED;
        if (e->state == LV_READY && new_hints > 0 && nhints < LV_MAX_ENTRIES)
            snprintf(hint_ids[nhints++], sizeof hint_ids[0], "%s", e->id);
        if (!fs_is_file(e->picture)) icon_from_install(&inst[i]);
    }

    /* a release unpacked anywhere has no games folder yet: make the default one (in the data folder)
       so the player can find it; a folder chosen in the settings is left alone */
    if (!fs_is_dir(games_dir) && strncmp(games_dir, paths_data_dir(), strlen(paths_data_dir())) == 0)
        (void)fs_mkdirs(games_dir);
    memset(&c, 0, sizeof c);
    snprintf(c.dir, sizeof c.dir, "%s", games_dir);
    if (fs_is_dir(games_dir)) fs_list_dir(games_dir, count_cb, &c);
    if (c.n && (keys = malloc(sizeof *keys)) != NULL && !launcher_load_keys(keys, NULL, games_dir, msg, sizeof msg)) {
        LOGW(SUB_LAUNCHER, "keys: %s", msg);
        keys_missing = true;
        free(keys);
        keys = NULL;
    }
    if (keys) {
        library *lib = library_new(keys);
        if (lib) {
            library_add_path(lib, games_dir);
            library_resolve(lib);
            add_dumps(lib, out, &n, cap);
            library_free(lib);
        }
        free(keys);
    }

    /* one cartridge for each release with nothing of it found */
    for (int t = 0; versions_title(t); t++) {
        const known_title *kt = versions_title(t);
        char release[48];
        const char *newest = "";
        bool have = false;
        lv_entry *e;
        snprintf(release, sizeof release, "%s-%s", kt->slug, kt->family_id);
        for (int i = 0; i < n; i++)
            if (strcmp(out[i].release, release) == 0) have = true;
        if (have) continue;
        for (int b = 0; versions_build(b); b++)
            if (versions_build(b)->title_id == kt->title_id && versions_playable(versions_build(b))) newest = versions_build(b)->display;
        if (!(e = find_or_add(out, &n, cap, release))) continue;
        set_release(e, kt);
        snprintf(e->name, sizeof e->name, "%s", official_name(kt));
        snprintf(e->version, sizeof e->version, "%s", newest);
        snprintf(e->format, sizeof e->format, "%s", "XCI, NSP");
        if (keys_missing) {
            e->state = LV_CANT_RECOMPILE;
            snprintf(e->problem, sizeof e->problem, "%s",
                     "Your Switch's prod.keys is needed to read your dumps. Put it in the games folder.");
        } else {
            e->state = LV_NOT_FOUND;
            snprintf(e->problem, sizeof e->problem, "Put your dump of %s (an .xci or .nsp) in the games folder.", e->name);
        }
    }

    pen_mutex_lock(&hints.lock);
    memcpy(hints.ids, hint_ids, sizeof hint_ids);
    hints.n = nhints;
    pen_mutex_unlock(&hints.lock);
    return n;
}

typedef struct {
    void (*progress)(void *ctx, float done, const char *what);
    void *ctx;
    int last;
} copy_ctx;

static void copy_progress(uint64_t done, uint64_t total, void *user)
{
    copy_ctx *c = user;
    int pct = total ? (int)(done * 100 / total) : 100;
    char what[96];
    if (pct == c->last) return;
    c->last = pct;
    snprintf(what, sizeof what, "Copying the game out of your dump (%d%%)", pct);
    c->progress(c->ctx, 0.02f + 0.38f * (float)pct / 100.0f, what);
}

/* Copies the version out of its dump (install_game writes the copy's own stamp last). */
static bool copy_out(const lv_entry *e, copy_ctx *c, installed_game *ig, char *err, size_t cap)
{
    char games[PEN_PATH_MAX], msg[256];
    keys_set *keys = malloc(sizeof *keys);
    library *lib = NULL;
    const lib_game *g;
    bool ok = false;
    launcher_games_dir(NULL, games, sizeof games);
    if (!keys) snprintf(err, cap, "%s", "out of memory");
    else if (!launcher_load_keys(keys, NULL, games, msg, sizeof msg)) snprintf(err, cap, "%s", msg);
    else if (!(lib = library_new(keys))) snprintf(err, cap, "%s", "out of memory");
    else {
        library_add_path(lib, games);
        library_resolve(lib);
        if (!(g = library_find_game(lib, e->id))) snprintf(err, cap, "%s", "The dump is no longer in the games folder.");
        else if (!install_game(lib, g, copy_progress, c, NULL, msg, sizeof msg)) snprintf(err, cap, "Copying the game failed: %s", msg);
        else if (!(ok = install_find(e->id, ig))) snprintf(err, cap, "%s", "The copied game can't be found.");
    }
    library_free(lib);
    free(keys);
    return ok;
}

/* In the child process "--cli prepare <id>". The native code (recomp/main.dll) is what makes a
   version Ready: penguin-tcc writes it last. */
static bool prepare(void *user, const lv_entry *e, void (*progress)(void *ctx, float done, const char *what), void *ctx,
                    char *err, size_t cap)
{
    installed_game ig;
    copy_ctx c = {progress, ctx, -1};
    (void)user;
    progress(ctx, 0.01f, e->name);
    if (!install_find(e->id, &ig) && !copy_out(e, &c, &ig, err, cap)) return false;
    if (!fs_is_file(e->picture)) icon_from_install(&ig);
    progress(ctx, 0.45f, "Recompiling the game's code (a minute or two)");
    if (launcher_recompile(e->id) != 0) {
        snprintf(err, cap, "Recompiling failed: see the log in %s.", paths_log_dir());
        return false;
    }
    progress(ctx, 1.0f, e->untested ? "Ready (an untested version: it may not work)" : "Ready");
    return true;
}

static int play(void *user, const lv_entry *e)
{
    (void)user;
    return launcher_play_title(e->id);
}

static const char *extra_label(void *user, const lv_entry *e)
{
    bool found = false;
    (void)user;
    if (e->state != LV_READY) return NULL;
    pen_mutex_lock(&hints.lock);
    for (int i = 0; i < hints.n && !found; i++) found = strcmp(hints.ids[i], e->id) == 0;
    pen_mutex_unlock(&hints.lock);
    return found ? "Recompile" : NULL;
}

/* Recompile: the launcher runs prepare again, which takes in the code play found. */
static bool extra_action(void *user, const lv_entry *e)
{
    (void)user;
    (void)e;
    return true;
}

const launcher_provider *launcher_project(void)
{
    static const launcher_provider p = {NULL, scan, prepare, play, NULL, extra_label, extra_action};
    if (!hints.ready) {   /* first called on the main thread, before any scan starts */
        pen_mutex_init(&hints.lock);
        hints.ready = true;
    }
    return &p;
}
