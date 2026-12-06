/* pen --cli launcher-shot: the launcher drawn without a window, saved as PNG, for the docs, the
   screenshots a visual change shows and comparing with the Penpot boards. The settings are empty (not
   the user's ini), so a picture is the same on every machine; --demo picks the made-up versions. */
#include "launcher/launcher.h"

#include "core/fs.h"
#include "launcher/launcher_ui.h"
#include "ui/ui_prompts.h"
#include "ui/ui_text.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const char pen_overlay_json[];
extern const size_t pen_overlay_json_len;

static void usage(void)
{
    printf("launcher-shot [options] --out <file.png>\n"
           "  --demo <name>       made-up versions: switch, psp, saturn, recompiling (default: the project's)\n"
           "  --scanning <what>   the first scan under way, checking <what> (\"\": no progress line yet)\n"
           "  --size <w>x<h>      the window in design units (default 850x594)\n"
           "  --scale <s>         pixels per design unit (default 1)\n"
           "  --focus <c>[:<a>]   select cartridge c (0-based) and focus its action a (default: the shelf)\n"
           "  --open              open the focused action's dropdown\n"
           "  --quit              show the quit confirmation (--quit-click: as opened by a click, no ring)\n"
           "  --mouse <x>,<y>     the mouse over that point, in design units (hover)\n"
           "  --fullscreen        as in full screen (the header's close button shows)\n"
           "  --prompts <family>  keyboard, xbox, playstation, switch, steamdeck\n");
}

int launcher_shot(int argc, char **argv)
{
    const char *out = NULL, *demo = NULL, *scanning = NULL;
    int w = (int)LNC_W, h = (int)LNC_H, cart = 0, action = -1, family = UIP_FAMILY_KEYBOARD;
    float scale = 1, mx = -1, my = -1;
    bool open = false, quit = false, quit_click = false, full = false, ok;
    static lv_entry e[LV_MAX_ENTRIES];
    static lnc l;
    const launcher_provider *p;
    char err[256], games[PEN_PATH_MAX];
    ov_def def;
    config cfg;
    canvas c;
    int n;

    for (int i = 0; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (strcmp(a, "--help") == 0) { usage(); return 0; }
        if (strcmp(a, "--open") == 0) { open = true; continue; }
        if (strcmp(a, "--quit") == 0) { quit = true; continue; }
        if (strcmp(a, "--quit-click") == 0) { quit = quit_click = true; continue; }
        if (strcmp(a, "--fullscreen") == 0) { full = true; continue; }
        if (!v) { fprintf(stderr, "launcher-shot: %s needs a value (launcher-shot --help)\n", a); return 2; }
        i++;
        if (strcmp(a, "--out") == 0) out = v;
        else if (strcmp(a, "--demo") == 0) demo = v;
        else if (strcmp(a, "--scanning") == 0) scanning = v;
        else if (strcmp(a, "--size") == 0 && sscanf(v, "%dx%d", &w, &h) == 2) {}
        else if (strcmp(a, "--scale") == 0) scale = (float)atof(v);
        else if (strcmp(a, "--mouse") == 0 && sscanf(v, "%f,%f", &mx, &my) == 2) {}
        else if (strcmp(a, "--focus") == 0) {
            if (sscanf(v, "%d:%d", &cart, &action) < 1) cart = 0;
        } else if (strcmp(a, "--prompts") == 0) family = uip_family_from_id(v);
        else { fprintf(stderr, "launcher-shot: unknown option %s (launcher-shot --help)\n", a); return 2; }
    }
    if (!out) { usage(); return 2; }
    if (scale <= 0 || w < 100 || h < 100 || family < 0) { fprintf(stderr, "launcher-shot: bad size, scale or prompts\n"); return 2; }
    p = demo ? launcher_demo(demo) : launcher_project();
    if (!p) { fprintf(stderr, "launcher-shot: no demo \"%s\"\n", demo); return 2; }
    if (!ov_def_load(&def, pen_overlay_json, pen_overlay_json_len, err, sizeof err)) {
        fprintf(stderr, "overlay.json: %s\n", err);
        return 1;
    }
    if (demo) launcher_demo_header(demo, &def);
    config_init(&cfg);
    launcher_games_dir(NULL, games, sizeof games);
    n = scanning || !p->scan ? 0 : p->scan(p->user, games, NULL, NULL, e, LV_MAX_ENTRIES);
    lnc_init(&l, &def, &cfg, p);
    if (scanning) lnc_set_scan_progress(&l, scanning[0] ? 0.3f : 0, scanning);   /* the first scan, under way */
    else lnc_set_entries(&l, e, n);
    lnc_input_device(&l, family);
    l.fullscreen = full;
    for (int i = 0; i < n; i++)
        if (e[i].state == LV_RECOMPILING) lnc_set_busy(&l, e[i].id, 0.42f, "Compiling module 3 of 8");
    lnc_focus(&l, cart, action);
    if (open) lnc_nav(&l, LNN_OK);
    if (quit) lnc_ask_quit(&l);
    if (quit_click) l.ring = false;
    ok = canvas_init(&c, (int)((float)w * scale + 0.5f), (int)((float)h * scale + 0.5f));
    if (ok) {
        SDL_Surface *s;
        lnc_draw(&l, &c, scale);
        if (mx >= 0) {   /* the hit areas come from a first drawing */
            lnc_mouse_move(&l, mx * scale, my * scale);
            lnc_draw(&l, &c, scale);
        }
        s = SDL_CreateSurfaceFrom(c.w, c.h, SDL_PIXELFORMAT_ABGR8888, c.px, c.w * 4);
        ok = s && SDL_SavePNG(s, out);
        if (s) SDL_DestroySurface(s);
        canvas_free(&c);
    }
    if (ok) printf("%s (%dx%d)\n", out, (int)((float)w * scale + 0.5f), (int)((float)h * scale + 0.5f));
    else fprintf(stderr, "launcher-shot: could not save %s\n", out);
    lnc_free(&l);
    config_free(&cfg);
    ov_def_free(&def);
    ui_text_flush();
    uip_flush();
    return ok ? 0 : 1;
}
