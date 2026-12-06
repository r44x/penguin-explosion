/* The launcher window (SDL3, 800x600): a row of cartridges, one per version of each game (Prinny 1's,
   then Prinny 2's; the selected one raised), each wearing the game's own icon from the user's dump
   and its name and version; below, a full-width panel with the title, a status badge, format,
   version, console language and native code, the INSTALL or PLAY button, and the shortcuts (the
   keyboard's, or the controller's once one is used).

   Scanning and installing run on a worker thread: the window never waits on them. PLAY closes the
   launcher and runs the installed copy in the game window; quitting the game ends the program. */
#include "launcher/launcher.h"

#include "core/fs.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/thread.h"
#include "formats/jpeg.h"
#include "games/install.h"
#include "games/library.h"
#include "games/versions.h"
#include "launcher/settings.h"
#include "platform/window.h"
#include "launcher/ui_theme.h"
#include "launcher/lcanvas.h"
#include "recomp/recomp.h"
#include "platform/icon_data.h"

#include <SDL3/SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CW 800
#define CH 600
#define MAX_ENTRIES 16

/* colours: the cartridge from the owner's drawing, the panel from the theme the in-game menu shares */
static const ui_color BG = {0, 0, 0, 255};
static const ui_color STRIPE = UI_STRIPE;
static const ui_color LABEL = {244, 244, 244, 255};
static const ui_color PANEL_TOP = UI_PANEL_TOP;
static const ui_color PANEL_BOTTOM = UI_PANEL_BOTTOM;
static const ui_color TEXT = UI_TEXT;
static const ui_color MUTED = UI_MUTED;
static const ui_color ACCENT = UI_ACCENT;
static const ui_color ACCENT_INK = UI_ACCENT_INK;
static const ui_color KEYCAP = UI_KEYCAP;

#define CARD_W 144
#define CARD_H 184
#define CARD_STEP 176      /* from one cartridge to the next */
#define CARD_Y 44
#define PANEL_Y 262
#define MAX_CARDS (2 * MAX_ENTRIES + 2)

typedef struct {
    char id[64];
    char name[0x201], version[0x11], format[16], family[16];
    uint32_t version_num;
    bool installed, in_dumps, installable;
    bool untested;             /* a version no one has played here yet (no dump seen): it may not work */
    installed_game inst;
    char problem[256];         /* why it can't be installed, from the dump */
    uint8_t *icon;
    int iw, ih;
    uint32_t languages;        /* control.nacp's languages (bit per nacp index), 0 if unknown */
    size_t new_hints;          /* functions found running on the interpreter since the last recompile */
} entry;

typedef struct {
    int game;                  /* GAME_PRINNY1 / GAME_PRINNY2 */
    entry e[MAX_ENTRIES];
    int n, sel;
} slot;

enum { JOB_NONE, JOB_SCAN, JOB_INSTALL, JOB_RECOMPILE };

typedef struct {
    slot slots[2];
    int cur;                   /* selected slot (its sel is the selected version) */
    float raise[MAX_CARDS];    /* animated lift of each cartridge, in row order */
    float scroll;              /* animated left edge of the row, when it's wider than the window */
    /* the shortcuts follow the last device used: the keyboard (and mouse) or a controller */
    bool pad_mode;
    SDL_GamepadType pad_type;
    SDL_GamepadButtonLabel pad_ok;   /* what the controller calls its bottom face button */
    /* focus: Up/Down go between the cartridges (0) and the panel's row of buttons (1), the game
       staying selected; Left/Right then go along the row */
    int focus, item;
    bool lang_open;            /* the language dropdown */
    int lang_hi, lang_top;     /* its highlighted option and first one shown */
    /* the worker */
    pen_thread thread;
    bool thread_running;
    volatile int job;
    volatile bool job_done, cancel;
    pen_mutex lock;            /* guards the fields below while a job runs */
    uint64_t progress_done, progress_total;
    char job_msg[256];
    bool job_ok;
    /* scan results */
    keys_set *keys;
    library *lib;
    bool keys_missing, scanned;
    int dump_files;
    slot found[2];             /* the scan's own copy of the slots, taken over by the UI thread when it ends */
    char games_dir[PEN_PATH_MAX];
    char notice[256];
    /* install */
    int install_slot, install_entry;
    bool recompiling;          /* the install's second step */
    bool play_after;           /* unused since Recompile and Play are separate steps */
    uint64_t rec_t0;           /* when the recompiler started (SDL ticks), for the progress bar */
    int language;              /* the console language the game starts with (nn::settings::Language) */
    /* outcome */
    bool play;
    installed_game to_play;
} launcher;

/* ---- scanning ------------------------------------------------------------------------------ */

static int slot_for(int game) { return game == GAME_PRINNY2 ? 1 : 0; }

static void load_icon(entry *e, const uint8_t *jpg, size_t n)
{
    char err[128];
    if (e->icon || !jpg) return;
    e->icon = jpeg_decode(jpg, n, &e->iw, &e->ih, err, sizeof err);
    if (!e->icon) LOGW(SUB_LAUNCHER, "%s: icon: %s", e->id, err);
}

static entry *find_or_add(slot *s, const char *id)
{
    for (int i = 0; i < s->n; i++)
        if (strcmp(s->e[i].id, id) == 0) return &s->e[i];
    if (s->n == MAX_ENTRIES) return NULL;
    memset(&s->e[s->n], 0, sizeof s->e[s->n]);
    snprintf(s->e[s->n].id, sizeof s->e[s->n].id, "%s", id);
    return &s->e[s->n++];
}

typedef struct { int n; int depth; } count_ctx;

static bool count_cb(const char *name, bool is_dir, void *user);

/* How many dump files the games folder holds (two levels of subfolders), to tell "no dumps" from
   "no keys". Runs on the worker only. */
static void count_dumps(const char *dir, count_ctx *c) { fs_list_dir(dir, count_cb, c); }

static const char *count_dir;

static bool count_cb(const char *name, bool is_dir, void *user)
{
    count_ctx *c = user;
    if (!is_dir && (fs_has_ext(name, ".nsp") || fs_has_ext(name, ".xci"))) c->n++;
    else if (is_dir && c->depth < 2 && name[0] != '.') {
        char sub[PEN_PATH_MAX];
        const char *parent = count_dir;
        if (fs_join(sub, parent, name)) {
            count_dir = sub;
            c->depth++;
            count_dumps(sub, c);
            c->depth--;
            count_dir = parent;
        }
    }
    return true;
}

static int entry_cmp(const void *a, const void *b)
{
    const entry *x = a, *y = b;
    int f = strcmp(x->family, y->family);
    if (f) return -f;   /* Western before Japan */
    return x->version_num < y->version_num ? 1 : x->version_num > y->version_num ? -1 : 0;
}

/* One cartridge per release (Western, Japan): its newest version that can be played or installed,
   else its newest one (to say why it can't). A Switch update is applied to the base game alone,
   never on top of an earlier update (BKTR against the base), so the newest has everything the older
   ones had; a version left out stays installed, and its saves move on with the player (carry_saves).
   The slot must be sorted (entry_cmp: by release, newest first). */
static void prune_versions(slot *sl)
{
    int n = 0;
    for (int i = 0; i < sl->n;) {
        int j = i, keep = i;
        while (j < sl->n && !strcmp(sl->e[j].family, sl->e[i].family)) j++;   /* [i, j): one release */
        for (int k = i; k < j; k++)
            if (sl->e[k].installed || sl->e[k].installable) { keep = k; break; }
        for (int k = i; k < j; k++)
            if (k != keep) {
                LOGI(SUB_LAUNCHER, "%s: not shown, %s is newer", sl->e[k].id, sl->e[keep].id);
                free(sl->e[k].icon);
            }
        sl->e[n++] = sl->e[keep];
        i = j;
    }
    sl->n = n;
}

static void scan_job(launcher *L)
{
    static installed_game inst[32];
    char msg[256];
    int n = install_list(inst, 32);

    for (int i = 0; i < n; i++) {
        const known_title *t = versions_find_title(inst[i].title_id);
        char path[PEN_PATH_MAX];
        entry *e;
        if (!t) continue;
        if (!(e = find_or_add(&L->found[slot_for(t->game)], inst[i].id))) continue;
        e->installed = true;
        e->inst = inst[i];
        {
            const known_build *b = versions_find(inst[i].title_id, inst[i].version, inst[i].build_id);
            e->untested = b && b->support == BUILD_UNTESTED;
        }
        e->languages = install_languages(&inst[i]);   /* the copy that's played */
        snprintf(e->name, sizeof e->name, "%s", inst[i].name[0] ? inst[i].name : t->name);
        snprintf(e->version, sizeof e->version, "%s", inst[i].display_version);
        snprintf(e->format, sizeof e->format, "%s", inst[i].format);
        snprintf(e->family, sizeof e->family, "%s", t->family);
        e->version_num = inst[i].version;
        e->new_hints = fs_join(path, inst[i].dir, "recomp") ? recomp_new_hint_count(path) : 0;
        if (fs_join(path, inst[i].dir, "icon.jpg") && fs_is_file(path)) {
            FILE *f = fs_open(path, "rb");
            int64_t size = fs_size(path);
            uint8_t *d = size > 0 && size < (4 << 20) ? malloc((size_t)size) : NULL;
            if (f && d && fread(d, 1, (size_t)size, f) == (size_t)size) load_icon(e, d, (size_t)size);
            free(d);
            if (f) fclose(f);
        }
    }

    launcher_games_dir(NULL, L->games_dir, sizeof L->games_dir);
    /* a release unpacked anywhere has no games folder yet: make the default one (in the data folder) so
       the player can find it; a folder chosen in the settings is left alone */
    if (!fs_is_dir(L->games_dir) && strncmp(L->games_dir, paths_data_dir(), strlen(paths_data_dir())) == 0)
        (void)fs_mkdirs(L->games_dir);
    {
        count_ctx c = {0, 0};
        count_dir = L->games_dir;
        count_dumps(L->games_dir, &c);
        L->dump_files = c.n;
    }
    L->keys = malloc(sizeof *L->keys);
    if (L->keys && !launcher_load_keys(L->keys, NULL, L->games_dir, msg, sizeof msg)) {
        LOGW(SUB_LAUNCHER, "keys: %s", msg);
        L->keys_missing = true;
        free(L->keys);
        L->keys = NULL;
    }
    if (L->keys && (L->lib = library_new(L->keys)) != NULL) {
        library_add_path(L->lib, L->games_dir);
        library_resolve(L->lib);
        for (int i = 0; i < L->lib->ngames; i++) {
            const lib_game *g = &L->lib->games[i];
            char id[64];
            entry *e;
            uint8_t *icon;
            size_t isize;
            if (!g->title || g->base < 0) continue;   /* an update alone can't be played */
            library_game_id(g, id, sizeof id);
            if (!(e = find_or_add(&L->found[slot_for(g->title->game)], id))) continue;
            e->in_dumps = true;
            if (!e->languages) e->languages = g->languages;
            if (!e->installed) {
                snprintf(e->name, sizeof e->name, "%s", g->name[0] ? g->name : g->title->name);
                snprintf(e->version, sizeof e->version, "%s", g->build ? g->build->display : g->display_version);
                library_game_format(L->lib, g, e->format, sizeof e->format);
                snprintf(e->family, sizeof e->family, "%s", g->title->family);
                e->version_num = g->version;
            }
            if (g->problem[0]) snprintf(e->problem, sizeof e->problem, "%s", g->problem);
            else if (!versions_playable(g->build))
                snprintf(e->problem, sizeof e->problem, "This version isn't supported yet. Add the game's 1.0.3 update to your games folder.");
            else {
                e->installable = true;
                if (g->build->support == BUILD_UNTESTED) e->untested = true;
            }
            if (!e->icon && library_read_icon(L->lib, g, &icon, &isize)) {
                load_icon(e, icon, isize);
                free(icon);
            }
        }
    }
    for (int s = 0; s < 2; s++) {
        slot *sl = &L->found[s];
        qsort(sl->e, (size_t)sl->n, sizeof *sl->e, entry_cmp);
        prune_versions(sl);
        sl->sel = 0;
        for (int i = 0; i < sl->n; i++)   /* an installed version first, else one that can be installed */
            if (sl->e[i].installed) { sl->sel = i; break; }
        if (sl->n && !sl->e[sl->sel].installed)
            for (int i = 0; i < sl->n; i++)
                if (sl->e[i].installable) { sl->sel = i; break; }
    }
    L->job_ok = true;
}

/* ---- installing ---------------------------------------------------------------------------- */

static void install_progress_cb(uint64_t done, uint64_t total, void *user)
{
    launcher *L = user;
    pen_mutex_lock(&L->lock);
    L->progress_done = done;
    L->progress_total = total;
    pen_mutex_unlock(&L->lock);
}

static void install_job(launcher *L)
{
    entry *e = &L->slots[L->install_slot].e[L->install_entry];
    const lib_game *g = L->lib ? library_find_game(L->lib, e->id) : NULL;
    char msg[256] = "";
    if (!g) snprintf(msg, sizeof msg, "The dump is no longer in the games folder.");
    else if (install_game(L->lib, g, install_progress_cb, L, &L->cancel, msg, sizeof msg) && install_find(e->id, &e->inst)) {
        /* then the recompiler, in a child process (it boots the game's code to read it) */
        char log[PEN_PATH_MAX];
        const char *args[2] = {"recompile", e->id};
        int rc;
        e->installed = true;
        pen_mutex_lock(&L->lock);
        L->recompiling = true;
        pen_mutex_unlock(&L->lock);
        if (!fs_join(log, e->inst.dir, "recompile.log")) log[0] = 0;
        rc = L->cancel ? -1 : launcher_run_cli(args, 2, log[0] ? log : NULL);
        pen_mutex_lock(&L->lock);
        L->recompiling = false;
        if (rc != 0)   /* the copy stays: Recompile tries the second step again */
            snprintf(L->job_msg, sizeof L->job_msg, "%s", L->cancel ? "Recompiling was cancelled."
                     : "Recompiling failed. The details are in recompile.log, in the game's folder.");
        pen_mutex_unlock(&L->lock);
        LOGI(SUB_LAUNCHER, "recompiling %s: exit code %d", e->id, rc);
        L->job_ok = rc == 0;
        return;
    }
    pen_mutex_lock(&L->lock);
    if (L->cancel) snprintf(L->job_msg, sizeof L->job_msg, "Recompiling was cancelled.");
    else snprintf(L->job_msg, sizeof L->job_msg, "Recompiling failed. %s", msg[0] ? msg : "It didn't finish.");
    pen_mutex_unlock(&L->lock);
    L->job_ok = false;
}

/* An installed game without native code yet (installed before the recompiler existed, or the
   recompiler failed), or whose rebuild the in-game menu asked for: PLAY recompiles it first, then
   plays. Functions found on the interpreter in play don't force one (R offers it): they run on the
   interpreter meanwhile, and a recompile at every start would cost half a minute each time. */
static bool has_native_code(const entry *e)
{
    char dir[PEN_PATH_MAX], lib[PEN_PATH_MAX];
#ifdef _WIN32
    const char *name = "main.dll";
#else
    const char *name = "main.so";
#endif
    /* and up to date with what earlier sessions found running on the interpreter */
    return fs_join(dir, e->inst.dir, "recomp") && fs_join(lib, dir, name) && fs_is_file(lib) && !recomp_rebuild_requested(dir);
}

static void recompile_job(launcher *L)
{
    entry *e = &L->slots[L->install_slot].e[L->install_entry];
    char log[PEN_PATH_MAX];
    const char *args[2] = {"recompile", e->id};
    int rc;
    pen_mutex_lock(&L->lock);
    L->recompiling = true;
    pen_mutex_unlock(&L->lock);
    rc = launcher_run_cli(args, 2, fs_join(log, e->inst.dir, "recompile.log") ? log : NULL);
    pen_mutex_lock(&L->lock);
    L->recompiling = false;
    pen_mutex_unlock(&L->lock);
    LOGI(SUB_LAUNCHER, "recompiling %s: exit code %d", e->id, rc);
    if (rc == 0) e->new_hints = 0;
    L->job_ok = rc == 0;
    if (rc != 0) snprintf(L->job_msg, sizeof L->job_msg, "Recompiling failed. The details are in recompile.log, in the game's folder.");
}

static void worker(void *p)
{
    launcher *L = p;
    if (L->job == JOB_SCAN) scan_job(L);
    else if (L->job == JOB_INSTALL) install_job(L);
    else if (L->job == JOB_RECOMPILE) recompile_job(L);
    L->job_done = true;
}

static void start_job(launcher *L, int job)
{
    if (L->thread_running) return;
    L->job = job;
    L->job_done = false;
    L->cancel = false;
    L->job_ok = false;
    L->progress_done = L->progress_total = 0;
    L->job_msg[0] = 0;
    L->thread_running = pen_thread_start(&L->thread, worker, L, "launcher job");
    if (!L->thread_running) {
        L->job = JOB_NONE;
        snprintf(L->notice, sizeof L->notice, "Recompiling couldn't start. Please try again.");
    }
}

/* Called every frame: takes over a finished job. */
static void poll_job(launcher *L)
{
    if (!L->thread_running || !L->job_done) return;
    pen_thread_join(L->thread);
    L->thread_running = false;
    if (L->job == JOB_SCAN) {
        L->slots[0] = L->found[0];   /* the row was drawn from empty slots while the worker filled these */
        L->slots[1] = L->found[1];
        L->scanned = true;
        if (!L->slots[L->cur].n && L->slots[1 - L->cur].n) L->cur = 1 - L->cur;
        if (getenv("PEN_LAUNCHER_SELECT") && strchr(getenv("PEN_LAUNCHER_SELECT"), ':')) {   /* development: <game>:<version> */
            int k = atoi(strchr(getenv("PEN_LAUNCHER_SELECT"), ':') + 1);
            if (k >= 0 && k < L->slots[L->cur].n) L->slots[L->cur].sel = k;
        }
    } else if (L->job == JOB_INSTALL || L->job == JOB_RECOMPILE) {
        snprintf(L->notice, sizeof L->notice, "%s", L->job_ok ? "Recompiled. Press Play to start." : L->job_msg);
    }
    L->job = JOB_NONE;
    L->rec_t0 = 0;
}

/* ---- drawing ------------------------------------------------------------------------------- */

static const entry *current(const launcher *L, int s)
{
    const slot *sl = &L->slots[s];
    return sl->n ? &sl->e[sl->sel] : NULL;
}

/* The row of cartridges: every version of Prinny 1, then of Prinny 2; a game with none found gets
   one empty cartridge (idx -1), so both games are always there. Returns the count. */
static int cards(const launcher *L, int *slot_of, int *idx_of)
{
    int n = 0;
    for (int s = 0; s < 2; s++) {
        if (!L->slots[s].n) {
            slot_of[n] = s;
            idx_of[n++] = -1;
        }
        for (int i = 0; i < L->slots[s].n; i++) {
            slot_of[n] = s;
            idx_of[n++] = i;
        }
    }
    return n;
}

static int selected_card(const launcher *L, const int *slot_of, const int *idx_of, int n)
{
    for (int k = 0; k < n; k++)
        if (slot_of[k] == L->cur && (idx_of[k] < 0 || idx_of[k] == L->slots[L->cur].sel)) return k;
    return 0;
}

/* Where the row starts so the selected cartridge is in view: centred when it all fits. */
static float row_target(int n, int sel)
{
    float width = (float)(n - 1) * CARD_STEP + CARD_W, x;
    if (width <= CW - 48) return (CW - width) / 2;
    x = CW / 2.0f - CARD_W / 2.0f - (float)sel * CARD_STEP;
    if (x > 24) x = 24;
    if (x < CW - 24 - width) x = CW - 24 - width;
    return x;
}

/* "Prinny 1.0.3", "Prinny 2 1.0.0" (and "JP" for a Japanese build). */
/* The label's two texts: the game ("Prinny", "Prinny 2") and the version ("1.0.3", "1.0.0 JP" for a
   Japanese build; empty on a game's empty cartridge). */
static void card_name(const launcher *L, int s, const entry *e, char *game, size_t gcap, char *ver, size_t vcap)
{
    snprintf(game, gcap, "%s", L->slots[s].game == GAME_PRINNY2 ? "Prinny 2" : "Prinny");
    if (!e) ver[0] = 0;
    else snprintf(ver, vcap, "%s%s", e->version[0] ? e->version : "?", e->family[0] == 'J' ? " JP" : "");
}

/* A cartridge, from the owner's drawing: a grey body, a notch at the top, the label (the game's icon
   over a red band: the game's name on the left, its version in a darker box on the right), an arrow
   below. Sharp edges, no shadow. */
#define BAND_Y 138   /* under the picture, with the same 4 px of white as around it */
#define BAND_H 24
#define VERSION_PAD 8   /* left and right of the version, as above and below it */
#define RING_GAP UI_RING_GAP
static void draw_cartridge(lcanvas *c, float x, float y, const entry *e, const char *name, const char *ver, float dim, ui_color ring)
{
    float cx = x + CARD_W / 2.0f, lx = x + 12, lw = CARD_W - 24;
    lcanvas_round_rect(c, x, y, CARD_W, CARD_H, 12, ui_rgb(112, 117, 124), ui_rgb(74, 79, 86));
    lcanvas_round_rect_outline(c, x, y, CARD_W, CARD_H, 12, 1.0f, ui_rgba(255, 255, 255, 34));
    if (ring.a)   /* the selected one's outline, 6 px out like the buttons' focus ring */
        lcanvas_round_rect_outline(c, x - RING_GAP, y - RING_GAP, CARD_W + 2 * RING_GAP, CARD_H + 2 * RING_GAP, 12 + RING_GAP, 2.0f, ring);
    lcanvas_round_rect(c, cx - 18, y + 6, 36, 5, 2, ui_rgb(48, 52, 58), ui_rgb(48, 52, 58));
    lcanvas_round_rect(c, lx, y + 18, lw, BAND_Y + BAND_H - 18, 6, LABEL, LABEL);
    if (e && e->icon) lcanvas_image(c, e->icon, e->iw, e->ih, lx + 4, y + 22, lw - 8, lw - 8, 3, 1.0f);
    else {
        lcanvas_round_rect(c, lx + 4, y + 22, lw - 8, lw - 8, 3, ui_rgb(226, 226, 226), ui_rgb(204, 204, 204));
        lcanvas_text(c, 32, cx - lcanvas_text_width(32, "?") / 2.0f, y + 90, "?", ui_rgb(160, 160, 160));
    }
    {
        const ui_color dark = ui_rgb(176, 36, 32);
        float by = y + BAND_Y, vw = ver[0] ? (float)lcanvas_text_width(14, ver) + 2 * VERSION_PAD : 0;
        float vx = lx + lw - vw, nw = lw - vw, tw = fminf((float)lcanvas_text_width(14, name), nw - 8);
        lcanvas_round_rect(c, lx, by, lw, BAND_H, 6, STRIPE, STRIPE);
        lcanvas_round_rect(c, lx, by, lw, 8, 0, STRIPE, STRIPE);   /* square top corners */
        if (vw > 0) {   /* the version's box: only its bottom right corner is the label's, rounded */
            lcanvas_round_rect(c, vx, by, vw, BAND_H, 6, dark, dark);
            lcanvas_round_rect(c, vx, by, 8, BAND_H, 0, dark, dark);
            lcanvas_round_rect(c, vx, by, vw, 8, 0, dark, dark);
            lcanvas_text(c, 14, vx + VERSION_PAD, by + 17, ver, ui_rgb(255, 255, 255));
        }
        lcanvas_text_fit(c, 14, lx + (nw - tw) / 2.0f, by + 17, nw - 8, name, ui_rgb(255, 255, 255));
    }
    lcanvas_triangle(c, cx - 7, y + 170, cx + 7, y + 170, cx, y + 177, ui_rgb(42, 45, 50));
    if (dim > 0) lcanvas_shade(c, (int)x - 1, (int)y - 1, CARD_W + 2, CARD_H + 2, BG, dim);
}

/* What the panel's main button does for the selected entry; NULL when there's nothing to do. */
static const char *button_label(const launcher *L)
{
    const entry *e = current(L, L->cur);
    if (!L->scanned || L->job != JOB_NONE || !e) return NULL;
    if (e->installed && has_native_code(e)) return "Play";
    if (e->installed || e->installable) return "Recompile";
    return NULL;
}

/* The row of the panel, left to right: the main button (Play, or Recompile when the game isn't
   recompiled yet or its native code is out of date: a Penguin Explosion update or the in-game menu
   asked for a rebuild) and the language dropdown; empty for a game that can't be started (not
   found, or a version that isn't supported). */
enum { ITEM_MAIN, ITEM_RECOMPILE, ITEM_LANGUAGE };
#define ROW_Y 464
#define ROW_H 48

static int row_items(const launcher *L, int *kind, float *x, float *w)
{
    const entry *e = current(L, L->cur);
    float at = 36;
    int n = 0;
    if (!L->scanned || L->job != JOB_NONE || !e) return 0;
    if (!button_label(L)) return 0;   /* not found, or a version that isn't supported: nothing to start, no language to pick */
    kind[n] = ITEM_MAIN; x[n] = at; w[n] = 168; at += w[n++] + 12;
    kind[n] = ITEM_LANGUAGE; x[n] = at; w[n++] = 260;
    return n;
}

/* The console languages the selected game declares, in nn::settings::Language order (all of them
   when its dump isn't here to say). */
static int lang_options(const launcher *L, int *out)
{
    const entry *e = current(L, L->cur);
    uint32_t langs = e ? launcher_setting_languages(e->languages) : 0;
    int n = 0;
    for (int s = 0; s < SETTINGS_LANGUAGES; s++)
        if (!langs || (langs >> s & 1)) out[n++] = s;
    return n;
}

/* The language the selected game would start in: the setting, if it has it (the setting is shared
   by both games, so it may be one this game lacks; see settings_language_pick). */
static int current_language(const launcher *L)
{
    const entry *e = current(L, L->cur);
    return settings_language_pick(L->language, e ? launcher_setting_languages(e->languages) : 0);
}

#define LANG_ROWS 7          /* options shown at once in the dropdown */
#define LANG_ITEM_H 30

/* The open dropdown, above its field: x, y, width, the options shown. */
static void lang_popup(const launcher *L, int nopt, float *x, float *y, float *w, int *shown)
{
    int kind[3], n;
    float ix[3], iw[3];
    n = row_items(L, kind, ix, iw);
    if (!n) { *x = *y = *w = 0; *shown = 0; return; }
    *shown = nopt < LANG_ROWS ? nopt : LANG_ROWS;
    *w = iw[n - 1];
    *x = ix[n - 1];
    *y = ROW_Y - 8 - (float)*shown * LANG_ITEM_H - 8;
}

static void column(lcanvas *c, float x, float w, const char *label, const char *value)
{
    lcanvas_text(c, 14, x, 374, label, MUTED);
    lcanvas_text_fit(c, 18, x, 398, w - 12, value, TEXT);
}

/* A pill with a word in it (the status badge); returns its width. Drawn right-aligned at right. */
static float badge(lcanvas *c, float right, float y, const char *s, ui_color col)
{
    float w = (float)lcanvas_text_width(14, s) + 24;
    lcanvas_round_rect(c, right - w, y, w, 26, 13, ui_rgba(col.r, col.g, col.b, 46), ui_rgba(col.r, col.g, col.b, 46));
    lcanvas_text(c, 14, right - w + 12, y + 18, s, col);
    return w;
}

/* One shortcut: a keycap and what it does; returns the width it took (draw = false: measure only). */
static float shortcut(lcanvas *c, float x, const char *key, const char *what, bool draw, bool on)
{
    float kw = (float)lcanvas_text_width(14, key) + 18, w = kw + 8 + (float)lcanvas_text_width(14, what);
    if (draw) {   /* a shortcut that does nothing now (during a job) is drawn faint */
        uint8_t a = on ? 255 : 80;
        lcanvas_round_rect(c, x, 556, kw, 26, 6, ui_rgba(KEYCAP.r, KEYCAP.g, KEYCAP.b, a), ui_rgba(KEYCAP.r, KEYCAP.g, KEYCAP.b, a));
        lcanvas_round_rect_outline(c, x, 556, kw, 26, 6, 1.0f, ui_rgba(255, 255, 255, on ? 30 : 12));
        lcanvas_text(c, 14, x + 9, 574, key, ui_rgba(TEXT.r, TEXT.g, TEXT.b, a));
        lcanvas_text(c, 14, x + kw + 8, 574, what, ui_rgba(MUTED.r, MUTED.g, MUTED.b, a));
    }
    return w;
}

/* The controller's name for its select / back button, which quits here. */
static const char *pad_back_name(SDL_GamepadType t)
{
    switch (t) {
    case SDL_GAMEPAD_TYPE_XBOXONE: return "View";
    case SDL_GAMEPAD_TYPE_PS3: return "Select";
    case SDL_GAMEPAD_TYPE_PS4: return "Share";
    case SDL_GAMEPAD_TYPE_PS5: return "Create";
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return "Minus";
    default: return "Back";
    }
}

static const char *pad_button_name(SDL_GamepadButtonLabel l)
{
    switch (l) {
    case SDL_GAMEPAD_BUTTON_LABEL_B: return "B";
    case SDL_GAMEPAD_BUTTON_LABEL_X: return "X";
    case SDL_GAMEPAD_BUTTON_LABEL_Y: return "Y";
    case SDL_GAMEPAD_BUTTON_LABEL_CROSS: return "Cross";
    case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: return "Circle";
    case SDL_GAMEPAD_BUTTON_LABEL_SQUARE: return "Square";
    case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: return "Triangle";
    default: return "A";
    }
}

static const char *item_name(const launcher *L, int kind)
{
    return kind == ITEM_MAIN ? button_label(L) : kind == ITEM_RECOMPILE ? "Recompile" : "Language";
}

/* What the keys do where the focus is: on the cartridges, on the row, in the open dropdown. */
static void draw_shortcuts(launcher *L, lcanvas *c)
{
    int kind[3];
    float ix[3], iw[3];
    int nitems = row_items(L, kind, ix, iw);
    const char *act = NULL, *keys[4], *whats[4];
    /* while installing only Esc (cancel) and F11 work; while recompiling only F11 */
    bool busy = L->job == JOB_INSTALL || L->job == JOB_RECOMPILE, on[4];
    const char *ok = L->pad_mode ? pad_button_name(L->pad_ok) : "Enter";
    const char *back = L->pad_mode ? pad_back_name(L->pad_type) : "Esc";
    int n = 0;
    float total = 0, x;
    if (L->lang_open) {
        on[n] = true; keys[n] = L->pad_mode ? "D-pad" : "Up/Down"; whats[n++] = "Choose";
        on[n] = true; keys[n] = ok; whats[n++] = "Select";
        on[n] = true; keys[n] = back; whats[n++] = "Close";
    } else {
        if (L->focus == 1 && L->item < nitems) act = item_name(L, kind[L->item]);
        else if (L->focus == 0) act = button_label(L);
        on[n] = !busy; keys[n] = L->pad_mode ? "D-pad" : "Left/Right"; whats[n++] = "Move";
        if (act) { on[n] = true; keys[n] = ok; whats[n++] = act; }
        if (!L->pad_mode) { on[n] = true; keys[n] = "F11"; whats[n++] = "Fullscreen"; }
        on[n] = L->job != JOB_RECOMPILE && !(L->job == JOB_INSTALL && L->recompiling);
        keys[n] = back; whats[n++] = L->job == JOB_INSTALL && !L->recompiling ? "Cancel" : "Quit";
    }
    for (int i = 0; i < n; i++) total += shortcut(c, 0, keys[i], whats[i], false, true) + (i ? 28 : 0);
    x = (CW - total) / 2;
    for (int i = 0; i < n; i++) x += shortcut(c, x, keys[i], whats[i], true, on[i]) + 28;
}

static void chevron(lcanvas *c, float x, float y, bool up, ui_color col)
{
    if (up) lcanvas_triangle(c, x, y + 3, x + 10, y + 3, x + 5, y - 3, col);
    else lcanvas_triangle(c, x, y - 3, x + 10, y - 3, x + 5, y + 3, col);
}

static void draw_row(launcher *L, lcanvas *c)
{
    int kind[3];
    float x[3], w[3];
    int n = row_items(L, kind, x, w);
    for (int i = 0; i < n; i++) {
        if (kind[i] == ITEM_MAIN) {
            const char *s = button_label(L);
            lcanvas_round_rect(c, x[i], ROW_Y, w[i], ROW_H, 10, ACCENT, ACCENT);
            lcanvas_text(c, 24, x[i] + (w[i] - (float)lcanvas_text_width(24, s)) / 2, ROW_Y + 33, s, ACCENT_INK);
        } else if (kind[i] == ITEM_RECOMPILE) {
            lcanvas_round_rect_outline(c, x[i], ROW_Y, w[i], ROW_H, 10, 1.5f, ACCENT);
            lcanvas_text(c, 18, x[i] + (w[i] - (float)lcanvas_text_width(18, "Recompile")) / 2, ROW_Y + 31, "Recompile", TEXT);
        } else {
            const char *lang = settings_language_names[current_language(L)];
            float lw = (float)lcanvas_text_width(14, "Language") + 12;
            lcanvas_round_rect(c, x[i], ROW_Y, w[i], ROW_H, 10, KEYCAP, KEYCAP);
            lcanvas_round_rect_outline(c, x[i], ROW_Y, w[i], ROW_H, 10, 1.0f, ui_rgba(255, 255, 255, 30));
            lcanvas_text(c, 14, x[i] + 16, ROW_Y + 30, "Language", MUTED);
            lcanvas_text_fit(c, 18, x[i] + 16 + lw, ROW_Y + 31, w[i] - 16 - lw - 36, lang, TEXT);
            chevron(c, x[i] + w[i] - 28, ROW_Y + ROW_H / 2.0f, L->lang_open, TEXT);
        }
        if (L->focus == 1 && L->item == i)   /* the focus ring */
            lcanvas_round_rect_outline(c, x[i] - RING_GAP, ROW_Y - RING_GAP, w[i] + 2 * RING_GAP, ROW_H + 2 * RING_GAP, 10 + RING_GAP, 2.0f, ui_rgb(255, 255, 255));
    }
}

static void draw_lang_popup(launcher *L, lcanvas *c)
{
    int opt[SETTINGS_LANGUAGES], nopt, shown;
    float x, y, w;
    if (!L->lang_open) return;
    nopt = lang_options(L, opt);
    lang_popup(L, nopt, &x, &y, &w, &shown);
    lcanvas_round_rect(c, x, y, w, (float)shown * LANG_ITEM_H + 16, 10, KEYCAP, PANEL_BOTTOM);
    lcanvas_round_rect_outline(c, x, y, w, (float)shown * LANG_ITEM_H + 16, 10, 1.0f, ui_rgba(255, 255, 255, 60));
    for (int r = 0; r < shown; r++) {
        int k = L->lang_top + r;
        float iy = y + 8 + (float)r * LANG_ITEM_H;
        bool hi = k == L->lang_hi;
        if (hi) lcanvas_round_rect(c, x + 6, iy, w - 12, LANG_ITEM_H, 6, ACCENT, ACCENT);
        lcanvas_text_fit(c, 14, x + 30, iy + 20, w - 48, settings_language_names[opt[k]], hi ? ACCENT_INK : TEXT);
        if (opt[k] == current_language(L))   /* the current one */
            lcanvas_round_rect(c, x + 15, iy + LANG_ITEM_H / 2.0f - 3, 6, 6, 3, hi ? ACCENT_INK : ACCENT, hi ? ACCENT_INK : ACCENT);
    }
    if (L->lang_top > 0) chevron(c, x + w - 24, y + 10, true, MUTED);
    if (L->lang_top + shown < nopt) chevron(c, x + w - 24, y + (float)shown * LANG_ITEM_H + 6, false, MUTED);
}

static void draw(launcher *L, lcanvas *c)
{
    int slot_of[MAX_CARDS], idx_of[MAX_CARDS], n = cards(L, slot_of, idx_of), sel = selected_card(L, slot_of, idx_of, n);
    const entry *e = current(L, L->cur);
    const char *gname = versions_game_name(L->slots[L->cur].game);
    char status[300] = "", badge_text[32] = "", name[64], cver[32];
    ui_color badge_col = ACCENT;
    bool busy_here = (L->job == JOB_INSTALL || L->job == JOB_RECOMPILE) && L->install_slot == L->cur &&
                     L->install_entry == L->slots[L->cur].sel;
    bool newer = false;   /* a newer version of this game (same release) that isn't recompiled yet */
    for (int i = 0; e && i < L->slots[L->cur].n; i++) {
        const entry *o = &L->slots[L->cur].e[i];
        if (o != e && o->in_dumps && !o->installed && o->installable && !strcmp(o->family, e->family) &&
            o->version_num > e->version_num) newer = true;
    }
    float progress = -1;

    lcanvas_clear(c, BG);
    for (int k = 0; k < n; k++) {
        const entry *ce = idx_of[k] >= 0 ? &L->slots[slot_of[k]].e[idx_of[k]] : NULL;
        float x = L->scroll + (float)k * CARD_STEP;
        if (x > CW || x + CARD_W < 0) continue;
        card_name(L, slot_of[k], ce, name, sizeof name, cver, sizeof cver);
        draw_cartridge(c, x, CARD_Y - L->raise[k], ce, name, cver, k == sel ? 0.0f : ce ? 0.5f : 0.65f,
                       /* white while the cartridges have the focus, fainter while the row has it */
                       k != sel ? ui_rgba(0, 0, 0, 0) : L->focus == 0 ? ui_rgb(255, 255, 255) : ui_rgba(255, 255, 255, 90));
    }

    /* the panel: full width, to the bottom */
    lcanvas_round_rect(c, 0, PANEL_Y, CW, CH - PANEL_Y + 20, 18, PANEL_TOP, PANEL_BOTTOM);
    lcanvas_round_rect_outline(c, -2, PANEL_Y, CW + 4, CH - PANEL_Y + 20, 18, 1.0f, ui_rgba(255, 255, 255, 26));

    if (!L->scanned) {
        lcanvas_text(c, 24, 36, 308, "Looking for your games...", TEXT);
        draw_shortcuts(L, c);
        return;
    }
    lcanvas_text_fit(c, 24, 36, 306, 560, e && e->name[0] ? e->name : gname, TEXT);
    if (e) {
        char sub[96], ver[32];
        /* where the release is sold: the Western builds are America and Europe's */
        snprintf(sub, sizeof sub, "%s", !strcmp(e->family, "Western") ? "America, Europe" : e->family);
        lcanvas_text_fit(c, 14, 36, 330, 560, sub, MUTED);
        snprintf(ver, sizeof ver, "%s", e->version[0] ? e->version : "?");
        column(c, 36, 120, "FORMAT", e->format[0] ? e->format : "?");
        column(c, 168, 120, "VERSION", ver);
        if (busy_here) {
            uint64_t done, total;
            bool recompiling;
            pen_mutex_lock(&L->lock);
            done = L->progress_done;
            total = L->progress_total;
            recompiling = L->recompiling;
            pen_mutex_unlock(&L->lock);
            /* one bar for both steps: copying the game fills the first 40%; the recompiler says
               nothing while it runs, so the rest creeps on with time (it takes about half a minute) */
            snprintf(badge_text, sizeof badge_text, "Recompiling");
            badge_col = ui_rgb(127, 178, 229);
            snprintf(status, sizeof status, "Recompiling... This takes about a minute.");
            if (recompiling) {
                float base = L->job == JOB_INSTALL ? 0.4f : 0.0f, s;
                if (!L->rec_t0) L->rec_t0 = SDL_GetTicks();
                s = (float)(SDL_GetTicks() - L->rec_t0) / 1000.0f;
                progress = base + (0.97f - base) * (1.0f - expf(-s / 20.0f));
            } else {
                progress = total ? 0.4f * (float)done / (float)total : 0;
            }
        } else if (e->installed && has_native_code(e)) {
            snprintf(badge_text, sizeof badge_text, "Ready");
            badge_col = ui_rgb(110, 207, 132);   /* green: easier to read than the accent on the panel */
            if (newer) snprintf(status, sizeof status, "A newer version of this game can be recompiled.");
            else snprintf(status, sizeof status, "Recompiled and ready to play.");
        } else if (e->installed) {   /* copied, but no native code, or out of date */
            snprintf(badge_text, sizeof badge_text, "Not recompiled");
            badge_col = ui_rgb(231, 182, 90);
            snprintf(status, sizeof status, "This game needs to be recompiled before you can play it. This takes about half a minute.");
        } else if (e->installable) {
            snprintf(badge_text, sizeof badge_text, "Not recompiled");
            badge_col = ui_rgb(231, 182, 90);
            snprintf(status, sizeof status, "Found in your dumps. Recompiling takes about a minute.");
        } else {
            snprintf(badge_text, sizeof badge_text, "Can't recompile");
            badge_col = ui_rgb(239, 107, 94);
            snprintf(status, sizeof status, "%s", e->problem[0] ? e->problem : "This dump can't be recompiled.");
        }
        if (e->untested && (e->installed || e->installable)) {   /* said before anything else about it */
            char rest[sizeof status];
            snprintf(rest, sizeof rest, "%s", status);
            snprintf(status, sizeof status, "Untested version: it may not work. %s", rest);
        }
        column(c, 300, 440, "NATIVE CODE", busy_here ? "Recompiling..." : !e->installed || !has_native_code(e) ? "Not recompiled"
                                           : newer ? "Recompiled - update available" : "Recompiled");
    } else {
        snprintf(badge_text, sizeof badge_text, "Not found");
        badge_col = ui_rgb(239, 107, 94);
        if (L->keys_missing && L->dump_files)
            snprintf(status, sizeof status, "Your keys are missing. Put your prod.keys file in the games folder shown above.");
        else
            snprintf(status, sizeof status, "Put your game dump (NSP or XCI) in the games folder shown above.");
        lcanvas_text_fit(c, 14, 36, 330, 700, L->games_dir, MUTED);
    }
    badge(c, CW - 36, 288, badge_text, badge_col);
    if (progress >= 0) {
        lcanvas_round_rect(c, 36, 424, CW - 72, 8, 4, KEYCAP, KEYCAP);
        if (progress > 0) lcanvas_round_rect(c, 36, 424, (CW - 72) * progress, 8, 4, ACCENT, ACCENT);
        lcanvas_text_fit(c, 14, 36, 450, CW - 72, L->notice[0] ? L->notice : status, L->notice[0] ? TEXT : MUTED);
    } else {
        /* a notice (an install finished, a recompile failed) takes the status line's place */
        lcanvas_text_fit(c, 14, 36, e ? 440.0f : 374.0f, CW - 72, L->notice[0] ? L->notice : status, L->notice[0] ? TEXT : MUTED);
    }
    draw_row(L, c);
    lcanvas_round_rect(c, 36, 536, CW - 72, 1, 0, ui_rgba(255, 255, 255, 22), ui_rgba(255, 255, 255, 22));
    draw_shortcuts(L, c);
    draw_lang_popup(L, c);
}

/* ---- input --------------------------------------------------------------------------------- */

static void press(launcher *L)
{
    const char *btn = button_label(L);
    entry *e;
    if (!btn) return;
    e = &L->slots[L->cur].e[L->slots[L->cur].sel];
    L->notice[0] = 0;
    if (e->installed && !has_native_code(e)) {   /* copied already: only the second step */
        L->install_slot = L->cur;
        L->install_entry = L->slots[L->cur].sel;
        L->play_after = false;
        start_job(L, JOB_RECOMPILE);
    } else if (e->installed) {
        L->play = true;
        L->to_play = e->inst;
    } else if (e->installable) {
        L->install_slot = L->cur;
        L->install_entry = L->slots[L->cur].sel;
        start_job(L, JOB_INSTALL);
    }
}

/* R: recompile now, with the functions earlier sessions found running on the interpreter. */
static void recompile_now(launcher *L)
{
    entry *e = L->slots[L->cur].n ? &L->slots[L->cur].e[L->slots[L->cur].sel] : NULL;
    if (!e || !e->installed || L->job != JOB_NONE) return;
    L->notice[0] = 0;
    L->install_slot = L->cur;
    L->install_entry = L->slots[L->cur].sel;
    L->play_after = false;
    start_job(L, JOB_RECOMPILE);
}

static void set_language(launcher *L, int lang)
{
    L->language = lang;
    launcher_set_language(lang);   /* the game reads it at start (GetDesiredLanguage); the in-game menu changes it too */
}

/* L (not shown): the next console language the selected game declares. */
static void next_language(launcher *L, int dir)
{
    int opt[SETTINGS_LANGUAGES], n = lang_options(L, opt), k = 0;
    if (!n || L->job != JOB_NONE || !L->scanned || !button_label(L)) return;   /* (the L shortcut too) */
    for (int i = 0; i < n; i++)
        if (opt[i] == current_language(L)) k = i;
    set_language(L, opt[((k + dir) % n + n) % n]);
}

static void lang_scroll(launcher *L, int nopt)
{
    if (L->lang_hi < L->lang_top) L->lang_top = L->lang_hi;
    if (L->lang_hi >= L->lang_top + LANG_ROWS) L->lang_top = L->lang_hi - LANG_ROWS + 1;
    if (L->lang_top > nopt - LANG_ROWS) L->lang_top = nopt > LANG_ROWS ? nopt - LANG_ROWS : 0;
    if (L->lang_top < 0) L->lang_top = 0;
}

static void open_languages(launcher *L)
{
    int opt[SETTINGS_LANGUAGES], n = lang_options(L, opt);
    L->lang_hi = 0;
    for (int i = 0; i < n; i++)
        if (opt[i] == current_language(L)) L->lang_hi = i;
    L->lang_top = L->lang_hi - LANG_ROWS / 2;
    lang_scroll(L, n);
    L->lang_open = n > 0;
}

static void lang_step(launcher *L, int d)
{
    int opt[SETTINGS_LANGUAGES], n = lang_options(L, opt);
    L->lang_hi += d;
    if (L->lang_hi < 0) L->lang_hi = 0;
    if (L->lang_hi >= n) L->lang_hi = n - 1;
    lang_scroll(L, n);
}

static void lang_choose(launcher *L)
{
    int opt[SETTINGS_LANGUAGES], n = lang_options(L, opt);
    if (L->lang_hi >= 0 && L->lang_hi < n) set_language(L, opt[L->lang_hi]);
    L->lang_open = false;
}

/* Enter (or the controller's confirm button): what's in focus. */
static void activate(launcher *L)
{
    int kind[3];
    float x[3], w[3];
    int n = row_items(L, kind, x, w);
    if (L->lang_open) { lang_choose(L); return; }
    if (L->focus == 0 || L->item >= n) { press(L); return; }
    if (kind[L->item] == ITEM_MAIN) press(L);
    else if (kind[L->item] == ITEM_RECOMPILE) recompile_now(L);
    else open_languages(L);
}

/* Up/Down: in the open dropdown, the options; else between the cartridges and the row. */
static void vertical(launcher *L, int dy)
{
    int kind[3];
    float x[3], w[3];
    if (L->lang_open) { lang_step(L, dy); return; }
    if (dy > 0 && row_items(L, kind, x, w) > 0) {
        if (L->focus == 0) L->item = 0;
        L->focus = 1;
    } else if (dy < 0) {
        L->focus = 0;
    }
}

/* Esc (or the controller's back button): closes the dropdown, else cancels an install or quits. */
static bool back(launcher *L)
{
    if (L->lang_open) { L->lang_open = false; return false; }
    if (L->job == JOB_INSTALL && !L->recompiling) { L->cancel = true; return false; }
    if (L->job != JOB_NONE && L->job != JOB_SCAN) return false;   /* the recompiler can't be stopped halfway: wait for it */   /* the recompiler can't be stopped halfway: wait for it */
    return true;
}

/* Left/Right: the previous or next cartridge in the row (every version of both games). */
static void move(launcher *L, int dx)
{
    int slot_of[MAX_CARDS], idx_of[MAX_CARDS], n = cards(L, slot_of, idx_of), k;
    if (L->lang_open) return;
    if (L->focus == 1) {   /* along the row */
        int kind[3];
        float x[3], w[3];
        int ni = row_items(L, kind, x, w);
        L->item += dx < 0 ? -1 : 1;
        if (L->item < 0) L->item = 0;
        if (L->item >= ni) L->item = ni ? ni - 1 : 0;
        return;
    }
    if (L->job == JOB_INSTALL || L->job == JOB_RECOMPILE || !dx || !n) return;
    k = selected_card(L, slot_of, idx_of, n) + (dx < 0 ? -1 : 1);
    if (k < 0 || k >= n) return;
    L->cur = slot_of[k];
    if (idx_of[k] >= 0) L->slots[L->cur].sel = idx_of[k];
    L->notice[0] = 0;
}

static void select_card(launcher *L, int k)
{
    int slot_of[MAX_CARDS], idx_of[MAX_CARDS], n = cards(L, slot_of, idx_of);
    if (L->job == JOB_INSTALL || L->job == JOB_RECOMPILE || k < 0 || k >= n) return;
    L->focus = 0;
    L->cur = slot_of[k];
    if (idx_of[k] >= 0) L->slots[L->cur].sel = idx_of[k];
    L->notice[0] = 0;
}

static void save_bmp(const lcanvas *c, const char *path)
{
    FILE *f = fopen(path, "wb");
    uint8_t hdr[54] = {'B', 'M'};
    uint32_t size = (uint32_t)(c->w * 3 + (4 - c->w * 3 % 4) % 4) * (uint32_t)c->h, v;
    if (!f) return;
    v = 54 + size; memcpy(hdr + 2, &v, 4);
    hdr[10] = 54; hdr[14] = 40;
    memcpy(hdr + 18, &c->w, 4);
    memcpy(hdr + 22, &c->h, 4);
    hdr[26] = 1; hdr[28] = 24;
    memcpy(hdr + 34, &size, 4);
    fwrite(hdr, 1, sizeof hdr, f);
    for (int y = c->h - 1; y >= 0; y--) {
        for (int x = 0; x < c->w; x++) {
            const uint8_t *p = c->px + ((size_t)y * c->w + x) * 4;
            uint8_t bgr[3] = {p[2], p[1], p[0]};
            fwrite(bgr, 1, 3, f);
        }
        fwrite("\0\0\0", 1, (size_t)((4 - c->w * 3 % 4) % 4), f);
    }
    fclose(f);
}

int launcher_gui(void)
{
    static launcher L;
    lcanvas cv;
    SDL_Window *win;
    SDL_Renderer *ren;
    SDL_Texture *tex;
    bool quit = false;
    const char *shot = getenv("PEN_LAUNCHER_SHOT");   /* development: save the canvas once the scan is done, then quit */
    uint64_t shot_at = 0;
    int rc = 0;

    memset(&L, 0, sizeof L);
    L.slots[0].game = GAME_PRINNY1;
    L.slots[1].game = GAME_PRINNY2;
    L.found[0].game = GAME_PRINNY1;
    L.found[1].game = GAME_PRINNY2;
    pen_mutex_init(&L.lock);
    if (getenv("PEN_LAUNCHER_SELECT")) L.cur = atoi(getenv("PEN_LAUNCHER_SELECT")) ? 1 : 0;
    if (getenv("PEN_LAUNCHER_PAD")) L.pad_mode = true;   /* development: the controller's shortcuts */

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        fprintf(stderr, "SDL can't start: %s\n", SDL_GetError());
        return 1;
    }
    if (!SDL_CreateWindowAndRenderer("Penguin Explosion", CW, CH, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY, &win, &ren)) {
        fprintf(stderr, "can't open the launcher window: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    {
        SDL_Surface *icon = SDL_CreateSurfaceFrom(PEN_ICON_SIZE, PEN_ICON_SIZE, SDL_PIXELFORMAT_RGBA32, (void *)pen_icon_rgba, PEN_ICON_SIZE * 4);
        if (icon) { SDL_SetWindowIcon(win, icon); SDL_DestroySurface(icon); }
    }
    SDL_SetRenderVSync(ren, 1);
    SDL_SetRenderLogicalPresentation(ren, CW, CH, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, CW, CH);
    if (tex) SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
    if (!tex || !lcanvas_init(&cv, CW, CH)) {
        fprintf(stderr, "out of memory\n");
        SDL_DestroyRenderer(ren);
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }
    L.language = launcher_language();
    start_job(&L, JOB_SCAN);

    while (!quit && !L.play) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
            case SDL_EVENT_QUIT:
                quit = true;
                break;
            case SDL_EVENT_KEY_DOWN:
                switch (ev.key.key) {
                case SDLK_ESCAPE:
                    L.pad_mode = false;
                    if (back(&L)) quit = true;
                    break;
                case SDLK_LEFT: case SDLK_A: move(&L, -1); break;
                case SDLK_RIGHT: case SDLK_D: move(&L, 1); break;
                case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: case SDLK_X: activate(&L); break;
                case SDLK_UP: case SDLK_W: vertical(&L, -1); break;
                case SDLK_DOWN: case SDLK_S: vertical(&L, 1); break;
                case SDLK_L: next_language(&L, 1); break;
                case SDLK_R: recompile_now(&L); break;
                case SDLK_F11:
                    win_set_borderless(win, !win_is_borderless(win));
                    break;
                default: break;
                }
                if (ev.key.key != SDLK_ESCAPE) L.pad_mode = false;
                break;
            case SDL_EVENT_GAMEPAD_ADDED:
                SDL_OpenGamepad(ev.gdevice.which);
                break;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
                SDL_Gamepad *pad = SDL_GetGamepadFromID(ev.gbutton.which);
                L.pad_mode = true;
                if (pad) {
                    L.pad_type = SDL_GetGamepadType(pad);
                    L.pad_ok = SDL_GetGamepadButtonLabel(pad, SDL_GAMEPAD_BUTTON_SOUTH);
                }
                switch (ev.gbutton.button) {
                case SDL_GAMEPAD_BUTTON_DPAD_LEFT: move(&L, -1); break;
                case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: move(&L, 1); break;
                /* either face button confirms: the Switch's A is on the right, most pads' A at the bottom */
                case SDL_GAMEPAD_BUTTON_SOUTH: case SDL_GAMEPAD_BUTTON_EAST: case SDL_GAMEPAD_BUTTON_START: activate(&L); break;
                case SDL_GAMEPAD_BUTTON_BACK:   /* the controller's Esc */
                    if (back(&L)) quit = true;
                    break;
                case SDL_GAMEPAD_BUTTON_DPAD_UP: vertical(&L, -1); break;
                case SDL_GAMEPAD_BUTTON_DPAD_DOWN: vertical(&L, 1); break;
                case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: next_language(&L, 1); break;
                case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: recompile_now(&L); break;
                default: break;
                }
                break;
            }
            case SDL_EVENT_GAMEPAD_AXIS_MOTION:
                if (ev.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {   /* as the D-pad's up and down */
                    static bool held_y;
                    if (abs(ev.gaxis.value) > 24000 && !held_y) {
                        held_y = true;
                        L.pad_mode = true;
                        vertical(&L, ev.gaxis.value < 0 ? -1 : 1);
                    } else if (abs(ev.gaxis.value) < 12000) {
                        held_y = false;
                    }
                }
                if (ev.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX) {   /* one step per push past the middle */
                    static bool held;
                    if (abs(ev.gaxis.value) > 24000 && !held) {
                        held = true;
                        L.pad_mode = true;
                        move(&L, ev.gaxis.value < 0 ? -1 : 1);
                    } else if (abs(ev.gaxis.value) < 12000) {
                        held = false;
                    }
                }
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    float mx, my, ix[3], iw[3];
                    int kind[3], ni;
                    SDL_ConvertEventToRenderCoordinates(ren, &ev);
                    mx = ev.button.x;
                    my = ev.button.y;
                    L.pad_mode = false;
                    if (L.lang_open) {   /* an option, or anywhere else closes it */
                        int opt[SETTINGS_LANGUAGES], nopt = lang_options(&L, opt), shown;
                        float px, py, pw;
                        lang_popup(&L, nopt, &px, &py, &pw, &shown);
                        if (mx >= px && mx < px + pw && my >= py + 8 && my < py + 8 + (float)shown * LANG_ITEM_H) {
                            L.lang_hi = L.lang_top + (int)((my - py - 8) / LANG_ITEM_H);
                            lang_choose(&L);
                        } else {
                            L.lang_open = false;
                        }
                        break;
                    }
                    if (my < PANEL_Y) {   /* a cartridge */
                        float k = (mx - L.scroll) / CARD_STEP;
                        if (k >= 0 && mx - L.scroll - (float)(int)k * CARD_STEP < CARD_W) select_card(&L, (int)k);
                        break;
                    }
                    ni = row_items(&L, kind, ix, iw);
                    for (int i = 0; i < ni; i++)
                        if (mx >= ix[i] && mx < ix[i] + iw[i] && my >= ROW_Y && my < ROW_Y + ROW_H) {
                            L.focus = 1;
                            L.item = i;
                            activate(&L);
                            break;
                        }
                }
                break;
            case SDL_EVENT_MOUSE_WHEEL:
                if (L.lang_open) lang_step(&L, ev.wheel.y > 0 ? -1 : 1);
                break;
            default: break;
            }
        }
        poll_job(&L);
        {   /* the row changes with the selection and with jobs: keep the focus on something there */
            int kind[3];
            float ix[3], iw[3];
            int ni = row_items(&L, kind, ix, iw);
            if (!ni) { L.focus = 0; L.lang_open = false; }
            else if (L.item >= ni) L.item = ni - 1;
        }
        {   /* the selected cartridge rises; the row slides to keep it in view */
            int slot_of[MAX_CARDS], idx_of[MAX_CARDS], n = cards(&L, slot_of, idx_of), sel = selected_card(&L, slot_of, idx_of, n);
            float target_x = row_target(n, sel);
            static bool placed;
            for (int k = 0; k < n; k++) {
                float target = k == sel ? 16.0f : 0.0f;
                L.raise[k] += (target - L.raise[k]) * 0.2f;
                if (fabsf(target - L.raise[k]) < 0.05f) L.raise[k] = target;
            }
            if (!placed || !L.scanned) L.scroll = target_x;   /* no slide in from nowhere at the start */
            placed = L.scanned;
            L.scroll += (target_x - L.scroll) * 0.2f;
            if (fabsf(target_x - L.scroll) < 0.05f) L.scroll = target_x;
        }
        if (getenv("PEN_LAUNCHER_PRESS") && L.scanned && L.job == JOB_NONE && !L.play) {
            /* development: press the button once the scan is done (INSTALL, then PLAY) */
            press(&L);
        }
        if (getenv("PEN_LAUNCHER_BUSY") && L.scanned && L.job == JOB_NONE && !L.thread_running) {
            /* development: draw the selected game as being recompiled (no job runs), for screenshots
               with PEN_LAUNCHER_SHOT_MS */
            L.install_slot = L.cur;
            L.install_entry = L.slots[L.cur].sel;
            L.recompiling = true;
            L.job = JOB_RECOMPILE;
        }
        if (getenv("PEN_LAUNCHER_FOCUS") && L.scanned && L.job == JOB_NONE && !shot_at) {
            /* development: focus on the row's n-th item (and "o": its dropdown open) */
            L.focus = 1;
            L.item = atoi(getenv("PEN_LAUNCHER_FOCUS"));
            if (strchr(getenv("PEN_LAUNCHER_FOCUS"), 'o') && !L.lang_open) open_languages(&L);
        }
        draw(&L, &cv);
        if (shot && getenv("PEN_LAUNCHER_SHOT_MS")) {   /* or at a set time, on any screen */
            if (SDL_GetTicks() >= (uint64_t)atoi(getenv("PEN_LAUNCHER_SHOT_MS"))) {
                save_bmp(&cv, shot);
                shot = NULL;
                if (getenv("PEN_LAUNCHER_BUSY")) quit = true;
            }
        } else if (shot && L.scanned && L.job == JOB_NONE) {
            if (!shot_at) shot_at = SDL_GetTicks() + 600;
            else if (SDL_GetTicks() >= shot_at) {
                save_bmp(&cv, shot);
                quit = true;
            }
        }
        SDL_UpdateTexture(tex, NULL, cv.px, CW * 4);
        SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
        SDL_RenderClear(ren);
        SDL_RenderTexture(ren, tex, NULL, NULL);
        SDL_RenderPresent(ren);
    }

    if (L.thread_running) {   /* quitting during a job: stop it and wait */
        L.cancel = true;
        pen_thread_join(L.thread);
        L.thread_running = false;
    }
    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    lcanvas_free(&cv);
    for (int s = 0; s < 2; s++)
        for (int i = 0; i < L.slots[s].n; i++) free(L.slots[s].e[i].icon);
    library_free(L.lib);
    free(L.keys);

    if (L.play) {
        storage *exefs = install_exefs(&L.to_play), *romfs = install_romfs(&L.to_play);
        launcher_play_opts po = {0, false, false, false, true, false, 0};
        po.languages = install_languages(&L.to_play);
        LOGI(SUB_LAUNCHER, "playing %s from %s", L.to_play.id, L.to_play.dir);
        launcher_set_from_launcher(true);
        if (exefs && romfs) rc = launcher_play(exefs, romfs, L.to_play.title_id, L.to_play.id, &po);
        else { fprintf(stderr, "can't open the installed copy in %s\n", L.to_play.dir); rc = 1; }
        storage_close(romfs);
        storage_close(exefs);
    }
    return rc;
}
