/* The demo provider: made-up versions that recreate the PCUP Launcher boards (docs/LAUNCHER.md), for
   screenshots (--cli launcher-shot --demo <name>) and to try the launcher (PEN_LAUNCHER_DEMO=<name>).
   No game data: the pictures are gradients, like the boards' placeholders. Prepare only pretends, and
   writes a stamp (<built dir>/<id>/demo.stamp) so the version shows Ready afterwards. */
#include "launcher/launcher_ui.h"

#include "core/log.h"
#include "core/paths.h"
#include "core/thread.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *id, *release, *name, *version, *format, *region, *code;
    int order, state;
    bool untested;
    int pic_w, pic_h;
    uint32_t g0, g1;          /* the picture's gradient; 0, 0: no picture (the drawn tile) */
} demo_entry;

typedef struct {
    const char *name, *initials, *game, *title, *console;
    const demo_entry *entries;
    int count;
} demo_set;

static const demo_entry switch_entries[] = {
    {"prinny1-1.0.3", "prinny1", "Prinny: Can I Really Be the Hero?", "1.0.3", "XCI", "America, Europe", "HAC-P-AY9QA", 3,
     LV_READY, false, 1, 1, 0x7B63F0, 0x3F25C4},
    {"prinny2-1.0.3", "prinny2", "Prinny 2: Dawn of Operation Panties, Dood!", "1.0.3", "XCI", "America, Europe", "", 3,
     LV_NOT_RECOMPILED, false, 1, 1, 0xF5B36B, 0xC2410C},
};

static const demo_entry psp_entries[] = {
    {"ules01521", "ules01521", "Final Fantasy IV: The Complete Collection", "1.00", "ISO", "Europe", "ULES-01521", 1,
     LV_READY, false, 144, 80, 0x3B5BDB, 0x1E2A78},
    {"psn-japan-1.01", "psn-japan", "Final Fantasy IV: The Complete Collection", "1.01", "ISO (PSN)", "Japan", "", 1,
     LV_NOT_RECOMPILED, true, 144, 80, 0x6B7280, 0x1F2937},
};

static const demo_entry saturn_entries[] = {
    {"usa-1.003", "usa", "Saturn Bomberman", "1.003", "DISC", "USA", "MK-81070", 3, LV_READY, false, 4, 3, 0xF5B36B,
     0xB45309},
    {"japan-1.000", "japan", "Saturn Bomberman", "1.000", "CHD", "Japan", "", 1, LV_NOT_RECOMPILED, false, 4, 3, 0, 0},
};

/* Every state at once: Prinny 1 has two versions (the Version dropdown), Prinny 2 is being recompiled,
   the Japanese release isn't there. */
static const demo_entry states_entries[] = {
    {"prinny1-1.0.3", "prinny1", "Prinny: Can I Really Be the Hero?", "1.0.3", "XCI", "America, Europe", "HAC-P-AY9QA", 3,
     LV_READY, false, 1, 1, 0x7B63F0, 0x3F25C4},
    {"prinny1-1.0.0", "prinny1", "Prinny: Can I Really Be the Hero?", "1.0.0", "XCI", "America, Europe", "HAC-P-AY9QA", 0,
     LV_READY, false, 1, 1, 0x7B63F0, 0x3F25C4},
    {"prinny2-1.0.3", "prinny2", "Prinny 2: Dawn of Operation Panties, Dood!", "1.0.3", "XCI", "America, Europe", "", 3,
     LV_RECOMPILING, false, 1, 1, 0xF5B36B, 0xC2410C},
    {"prinny1-jp-1.0.1", "prinny1-jp", "Prinny: Can I Really Be the Hero? (Japan)", "1.0.1", "NSP", "Japan", "", 1,
     LV_NOT_FOUND, true, 1, 1, 0, 0},
};

#define SET(n, i, g, t, c, e) {n, i, g, t, c, e, (int)(sizeof e / sizeof e[0])}
static const demo_set sets[] = {
    SET("switch", "NS", "Prinny 1\xC2\xB7" "2: Exploded and Reloaded", "Penguin Explosion", "Nintendo Switch", switch_entries),
    SET("psp", "RW", "Final Fantasy IV: The Complete Collection", "Red Wings", "Sony PSP", psp_entries),
    SET("saturn", "SB", "Saturn Bomberman", "SBPC", "Sega Saturn", saturn_entries),
    SET("recompiling", "NS", "Prinny 1\xC2\xB7" "2: Exploded and Reloaded", "Penguin Explosion", "Nintendo Switch",
        states_entries),
};

static const demo_set *find_set(const char *name)
{
    for (size_t i = 0; i < sizeof sets / sizeof sets[0]; i++)
        if (name && strcmp(sets[i].name, name) == 0) return &sets[i];
    return NULL;
}

static bool stamp_path(const char *id, char *out)
{
    char dir[PEN_PATH_MAX];
    return fs_join(dir, paths_built_dir(), id) && fs_join(out, dir, "demo.stamp");
}

static int demo_scan(void *user, const char *games_dir, void (*progress)(void *ctx, float done, const char *what), void *ctx,
                     lv_entry *out, int cap)
{
    const demo_set *s = user;
    int n = 0;
    (void)games_dir;
    (void)progress;
    (void)ctx;
    for (int i = 0; i < s->count && n < cap; i++, n++) {
        const demo_entry *d = &s->entries[i];
        lv_entry *e = &out[n];
        char stamp[PEN_PATH_MAX];
        memset(e, 0, sizeof *e);
        snprintf(e->id, sizeof e->id, "%s", d->id);
        snprintf(e->release, sizeof e->release, "%s", d->release);
        snprintf(e->name, sizeof e->name, "%s", d->name);
        snprintf(e->version, sizeof e->version, "%s", d->version);
        snprintf(e->format, sizeof e->format, "%s", d->format);
        snprintf(e->region, sizeof e->region, "%s", d->region);
        snprintf(e->product_code, sizeof e->product_code, "%s", d->code);
        e->order = d->order;
        e->state = d->state;
        e->untested = d->untested;
        e->pic_w = d->pic_w;
        e->pic_h = d->pic_h;
        if (e->state == LV_NOT_RECOMPILED && stamp_path(e->id, stamp) && fs_is_file(stamp)) e->state = LV_READY;
        if (e->state == LV_NOT_FOUND) snprintf(e->problem, sizeof e->problem, "%s", "Put a dump of this version in the games folder.");
    }
    return n;
}

static bool demo_picture(void *user, const lv_entry *e, uint8_t **rgba, int *w, int *h)
{
    const demo_set *s = user;
    for (int i = 0; i < s->count; i++) {
        const demo_entry *d = &s->entries[i];
        int pw, ph;
        uint8_t *px;
        if (strcmp(d->id, e->id) != 0 || (d->g0 == 0 && d->g1 == 0)) continue;
        /* the console's picture size: a 144 x 80 PSP icon, a 4:3 frame, a square Switch icon */
        pw = d->pic_w == d->pic_h ? 128 : d->pic_w > 100 ? d->pic_w : 160;
        ph = d->pic_w == d->pic_h ? 128 : d->pic_w > 100 ? d->pic_h : 120;
        px = malloc((size_t)pw * (size_t)ph * 4);
        if (!px) return false;
        for (int y = 0; y < ph; y++)
            for (int x = 0; x < pw; x++) {
                float t = ((float)x / (float)(pw - 1) + (float)y / (float)(ph - 1)) / 2;
                uint8_t *p = px + ((size_t)y * (size_t)pw + (size_t)x) * 4;
                for (int c = 0; c < 3; c++) {
                    int a = (int)(d->g0 >> (16 - 8 * c)) & 0xFF, b = (int)(d->g1 >> (16 - 8 * c)) & 0xFF;
                    p[c] = (uint8_t)((float)a + (float)(b - a) * t + 0.5f);
                }
                p[3] = 255;
            }
        *rgba = px;
        *w = pw;
        *h = ph;
        return true;
    }
    return false;
}

static bool demo_prepare(void *user, const lv_entry *e, void (*progress)(void *ctx, float done, const char *what),
                         void *ctx, char *err, size_t cap)
{
    char stamp[PEN_PATH_MAX], dir[PEN_PATH_MAX], what[64];
    FILE *f;
    (void)user;
    for (int i = 0; i <= 40; i++) {
        snprintf(what, sizeof what, "Compiling module %d of 8", i * 8 / 40 + (i < 40));
        progress(ctx, (float)i / 40.0f, what);
        pen_sleep_ns(100000000ull);
    }
    if (!stamp_path(e->id, stamp) || !fs_dirname(dir, stamp) || !fs_mkdirs(dir) || (f = fs_open(stamp, "w")) == NULL) {
        snprintf(err, cap, "%s", "could not write the demo's stamp");
        return false;
    }
    fputs("demo\n", f);
    fclose(f);
    return true;
}

static int demo_play(void *user, const lv_entry *e)
{
    (void)user;
    LOGI(SUB_LAUNCHER, "demo: %s would start here", e->id);
    return 0;
}

const launcher_provider *launcher_demo(const char *name)
{
    static launcher_provider p;
    const demo_set *s = find_set(name);
    if (!s) return NULL;
    memset(&p, 0, sizeof p);
    p.user = (void *)s;
    p.scan = demo_scan;
    p.prepare = demo_prepare;
    p.play = demo_play;
    p.picture = demo_picture;
    return &p;
}

void launcher_demo_header(const char *name, ov_def *def)
{
    const demo_set *s = find_set(name);
    if (!s) return;
    snprintf(def->initials, sizeof def->initials, "%s", s->initials);
    snprintf(def->game, sizeof def->game, "%s", s->game);
    snprintf(def->title, sizeof def->title, "%s", s->title);
    snprintf(def->lnc_console, sizeof def->lnc_console, "%s", s->console);
}
