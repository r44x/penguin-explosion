/* The launcher window (docs/LAUNCHER.md): launcher_ui.c's shelf of versions, details and actions in an
   SDL window, its settings kept by the overlay host (whose F1 overlay opens only in the game), and
   the work it asks for, none of it on the UI thread:
     scan       the provider's scan on a worker thread (at start, after a recompilation, and when the
                window comes back to the front: dumps may have been added)
     recompile  a child process, "<self> [--data <data>] --cli prepare <id> --status <file>", waited for by a
                worker thread; its progress comes through the status file ("0.42<TAB>what it does")
     play       "<self> [--data <data>] --play <id> --from-launcher" started on its own (the game then
                offers Back to Launcher), then the launcher quits
   Development switches: PEN_LAUNCHER_SHOT=<file.bmp> saves the first frame and quits;
   PEN_LAUNCHER_DEMO=<switch|psp|saturn|recompiling> shows the demo provider's made-up versions. */
#include "launcher/launcher.h"

#include "core/fs.h"
#include "core/log.h"
#include "core/paths.h"
#include "core/proc.h"
#include "core/thread.h"
#include "launcher/launcher_ui.h"
#include "platform/overlay_host.h"
#include "platform/window.h"
#include "ui/ui_prompts.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const char pen_overlay_json[];
extern const size_t pen_overlay_json_len;

static struct {
    lnc ui;
    ov_def def;                 /* a copy of the overlay's definition (a demo changes its header) */
    const launcher_provider *prov;
    char games_dir[PEN_PATH_MAX];
    pen_mutex lock;

    pen_thread scan_thread;
    bool scan_running, scan_done, scan_again;
    float scan_progress;        /* the worker's progress, under lock */
    char scan_text[160];
    lv_entry scanned[LV_MAX_ENTRIES];
    int nscanned;

    pen_thread prep_thread;
    bool prep_running, prep_done;
    int prep_rc;
    char prep_id[48];
    char status_path[PEN_PATH_MAX], prep_log[PEN_PATH_MAX];
    uint64_t status_at;

    int16_t stick_x, stick_y;   /* the left stick's last direction, for its edges */
} G;

/* ---- the workers ---------------------------------------------------------------------------- */

static void scan_progress(void *ctx, float done, const char *what)
{
    (void)ctx;
    pen_mutex_lock(&G.lock);
    G.scan_progress = done;
    snprintf(G.scan_text, sizeof G.scan_text, "%s", what ? what : "");
    pen_mutex_unlock(&G.lock);
}

static void scan_worker(void *arg)
{
    static lv_entry out[LV_MAX_ENTRIES];
    int n;
    (void)arg;
    n = G.prov->scan ? G.prov->scan(G.prov->user, G.games_dir, scan_progress, NULL, out, LV_MAX_ENTRIES) : 0;
    pen_mutex_lock(&G.lock);
    memcpy(G.scanned, out, (size_t)n * sizeof out[0]);
    G.nscanned = n;
    G.scan_done = true;
    pen_mutex_unlock(&G.lock);
}

static void start_scan(void)
{
    if (G.scan_running) { G.scan_again = true; return; }
    G.scan_running = true;
    G.scan_done = false;
    G.scan_progress = 0;
    G.scan_text[0] = 0;
    if (!pen_thread_start(&G.scan_thread, scan_worker, NULL, "scan")) {
        LOGE(SUB_LAUNCHER, "could not start the scan");
        G.scan_running = false;
    }
}

static void poll_scan(void)
{
    bool done;
    float progress;
    char text[160];
    if (!G.scan_running) return;
    pen_mutex_lock(&G.lock);
    done = G.scan_done;
    progress = G.scan_progress;
    snprintf(text, sizeof text, "%s", G.scan_text);
    pen_mutex_unlock(&G.lock);
    if (!done) {
        lnc_set_scan_progress(&G.ui, progress, text);
        return;
    }
    pen_thread_join(G.scan_thread);
    G.scan_running = false;
    lnc_set_entries(&G.ui, G.scanned, G.nscanned);
    LOGI(SUB_LAUNCHER, "scan: %d version(s) in %s", G.nscanned, G.games_dir);
    if (G.scan_again) {
        G.scan_again = false;
        start_scan();
    }
}

/* The program itself with the options it was started with, as the overlay's Restart does. Never
 * "--data <paths_data_dir()>": in the repository layout that would move the built games to
 * recompiled/generated, and the game would find no recompiled copy (RECOMPLAUNCHER_DATA is inherited). */
static int self_args(const char **argv)
{
    int n = 0;
    argv[n++] = launcher_argv()[0];
    if (paths_data_arg()) {
        argv[n++] = "--data";
        argv[n++] = paths_data_arg();
    } else if (paths_is_portable()) {
        argv[n++] = "--portable";
    }
    return n;
}

static void prepare_worker(void *arg)
{
    const char *argv[10];
    int rc, n = self_args(argv);
    (void)arg;
    argv[n++] = "--cli";
    argv[n++] = "prepare";
    argv[n++] = G.prep_id;
    argv[n++] = "--status";
    argv[n++] = G.status_path;
    argv[n] = NULL;
    rc = proc_run(argv, G.prep_log);
    pen_mutex_lock(&G.lock);
    G.prep_rc = rc;
    G.prep_done = true;
    pen_mutex_unlock(&G.lock);
}

static void start_prepare(const char *id)
{
    if (G.prep_running) return;
    snprintf(G.prep_id, sizeof G.prep_id, "%s", id);
    fs_join(G.status_path, paths_log_dir(), "prepare-status.txt");
    fs_join(G.prep_log, paths_log_dir(), "prepare.log");
    fs_remove(G.status_path);
    G.prep_done = false;
    G.prep_running = true;
    lnc_set_note(&G.ui, NULL, NULL);
    lnc_set_busy(&G.ui, id, 0, "Starting");
    LOGI(SUB_LAUNCHER, "recompiling %s", id);
    if (!pen_thread_start(&G.prep_thread, prepare_worker, NULL, "prepare")) {
        LOGE(SUB_LAUNCHER, "could not start the recompilation");
        G.prep_running = false;
        lnc_set_busy(&G.ui, NULL, 0, NULL);
    }
}

/* The child's progress: one line, "<0..1><TAB><what>", rewritten as it goes. */
static void read_status(void)
{
    char line[256];
    FILE *f = fs_open(G.status_path, "rb");
    size_t n;
    if (!f) return;
    n = fread(line, 1, sizeof line - 1, f);
    fclose(f);
    line[n] = 0;
    if (n > 0) {
        char *tab = strchr(line, '\t'), *end;
        float p = (float)strtod(line, &end);
        if (end == line) return;
        if (tab) {
            char *nl = strpbrk(tab + 1, "\r\n");
            if (nl) *nl = 0;
        }
        lnc_set_busy(&G.ui, G.prep_id, p, tab ? tab + 1 : "");
    }
}

static void poll_prepare(void)
{
    bool done;
    uint64_t now = pen_now_ns();
    if (!G.prep_running) return;
    pen_mutex_lock(&G.lock);
    done = G.prep_done;
    pen_mutex_unlock(&G.lock);
    if (!done) {
        if (now - G.status_at > 150000000ull) {   /* a few times a second is plenty for a bar */
            G.status_at = now;
            read_status();
        }
        return;
    }
    pen_thread_join(G.prep_thread);
    G.prep_running = false;
    lnc_set_busy(&G.ui, NULL, 0, NULL);
    if (G.prep_rc != 0) {
        char note[192];
        LOGW(SUB_LAUNCHER, "recompiling %s failed (exit %d), see %s", G.prep_id, G.prep_rc, G.prep_log);
        const lv_entry *e = lnc_find(&G.ui, G.prep_id);
        snprintf(note, sizeof note, "%s failed (exit code %d). The details are in logs/prepare.log.",
                 e && e->addon ? "Importing" : "Recompiling", G.prep_rc);
        lnc_set_note(&G.ui, G.prep_id, note);
    } else {
        LOGI(SUB_LAUNCHER, "recompiled %s", G.prep_id);
    }
    fs_remove(G.status_path);
    start_scan();
}

static bool start_play(const char *id)
{
    const char *argv[10];
    int n = self_args(argv);
    argv[n++] = "--play";
    argv[n++] = id;
    argv[n++] = "--from-launcher";
    argv[n] = NULL;
    LOGI(SUB_LAUNCHER, "playing %s", id);
    if (proc_spawn(argv)) return true;
    LOGE(SUB_LAUNCHER, "could not start %s", argv[0]);
    lnc_set_note(&G.ui, id, "The game could not be started. The details are in the logs.");
    return false;
}

/* ---- input ---------------------------------------------------------------------------------- */

static int key_nav(SDL_Scancode s)
{
    switch (s) {
    case SDL_SCANCODE_UP: return LNN_UP;
    case SDL_SCANCODE_DOWN: return LNN_DOWN;
    case SDL_SCANCODE_LEFT: return LNN_LEFT;
    case SDL_SCANCODE_RIGHT: return LNN_RIGHT;
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_SPACE: return LNN_OK;
    case SDL_SCANCODE_ESCAPE: return LNN_BACK;
    default: return -1;
    }
}

static int pad_nav(Uint8 b)
{
    switch (b) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return LNN_UP;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return LNN_DOWN;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return LNN_LEFT;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return LNN_RIGHT;
    case SDL_GAMEPAD_BUTTON_SOUTH: return LNN_OK;
    case SDL_GAMEPAD_BUTTON_EAST: return LNN_BACK;
    default: return -1;
    }
}

static void pad_device(SDL_JoystickID which)
{
    lnc_input_device(&G.ui, ovh_pad_family_of_type((int)SDL_GetGamepadTypeForID(which)));
}

/* Every event: the overlay's first, then the launcher's while the overlay is closed. */
static bool on_event(void *sdl_event)
{
    SDL_Event *e = sdl_event;
    float d = win_pixel_density();
    /* The overlay opens only in the game window (the user, 2026-12-09): here F1 and L3+R3 do nothing.
       The sticks' presses never reach the overlay host, so it never sees the combination. */
    if ((e->type == SDL_EVENT_KEY_DOWN && e->key.scancode == SDL_SCANCODE_F1) ||
        ((e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e->type == SDL_EVENT_GAMEPAD_BUTTON_UP) &&
         (e->gbutton.button == SDL_GAMEPAD_BUTTON_LEFT_STICK || e->gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_STICK)))
        return true;
    if (ovh_event(sdl_event)) return true;
    if (e->type == SDL_EVENT_QUIT || e->type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
        lnc_ask_quit(&G.ui);   /* as Esc: asked first */
        G.ui.ring = false;   /* mostly the title bar's close button, a click */
        return true;
    }
    if (e->type == SDL_EVENT_WINDOW_FOCUS_GAINED) {
        start_scan();
        return false;
    }
    if (e->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED || e->type == SDL_EVENT_WINDOW_EXPOSED) {
        G.ui.dirty = true;
        return false;
    }
    if (ovh_is_open()) return false;
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN: {
        int n = key_nav(e->key.scancode);
        if (n < 0 || (e->key.repeat && (n == LNN_OK || n == LNN_BACK))) return false;
        lnc_input_device(&G.ui, UIP_FAMILY_KEYBOARD);
        lnc_nav(&G.ui, n);
        return true;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
        int n = pad_nav(e->gbutton.button);
        if (n < 0) return false;
        pad_device(e->gbutton.which);
        lnc_nav(&G.ui, n);
        return true;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        /* the left stick as a D-pad: one step each time it is pushed past half way */
        int16_t v = e->gaxis.value, *last;
        int dir;
        if (e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX) last = &G.stick_x;
        else if (e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) last = &G.stick_y;
        else return false;
        dir = v > 16000 ? 1 : v < -16000 ? -1 : 0;
        if (dir != 0 && dir != *last) {
            pad_device(e->gaxis.which);
            if (last == &G.stick_x) lnc_nav(&G.ui, dir > 0 ? LNN_RIGHT : LNN_LEFT);
            else lnc_nav(&G.ui, dir > 0 ? LNN_DOWN : LNN_UP);
        }
        if (dir != 0 || (v > -8000 && v < 8000)) *last = (int16_t)dir;
        return true;
    }
    case SDL_EVENT_MOUSE_MOTION:
        lnc_mouse_move(&G.ui, e->motion.x * d, e->motion.y * d);
        return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e->button.button != SDL_BUTTON_LEFT) return false;
        lnc_input_device(&G.ui, UIP_FAMILY_KEYBOARD);
        lnc_mouse_click(&G.ui, e->button.x * d, e->button.y * d);
        return true;
    case SDL_EVENT_MOUSE_WHEEL:
        lnc_mouse_wheel(&G.ui, e->wheel.y != 0 ? e->wheel.y : -e->wheel.x);
        return true;
    default:
        return false;
    }
}

/* ---- the window ----------------------------------------------------------------------------- */

int launcher_gui(void)
{
    char msg[256], saves[PEN_PATH_MAX], id[48];
    const char *shot = getenv("PEN_LAUNCHER_SHOT"), *demo = getenv("PEN_LAUNCHER_DEMO");
    canvas ui;
    ovh_config cfg;
    const ov_row *wm;
    bool running = true, was_full;
    int rc = 0;
    float scale;

    memset(&G, 0, sizeof G);
    pen_mutex_init(&G.lock);
    G.prov = launcher_provider_active();
    launcher_games_dir(NULL, G.games_dir, sizeof G.games_dir);
    fs_join(saves, paths_data_dir(), "saves");
    memset(&cfg, 0, sizeof cfg);
    cfg.json = pen_overlay_json;
    cfg.json_len = pen_overlay_json_len;
    cfg.ini_path = launcher_config_path();
    cfg.save_dir = saves;
    cfg.restart_argv = launcher_argv();   /* Restart starts the launcher again; no Back to Launcher here */
    if (!ov_def_load(&G.def, pen_overlay_json, pen_overlay_json_len, msg, sizeof msg)) {
        LOGE(SUB_LAUNCHER, "overlay.json: %s", msg);
        return 1;
    }
    if (demo && launcher_demo(demo)) launcher_demo_header(demo, &G.def);
    if (!win_open_canvas(G.def.title, (int)LNC_W, (int)LNC_H, msg, sizeof msg)) {
        LOGE(SUB_LAUNCHER, "%s", msg);
        fprintf(stderr, "%s\n", msg);
        ov_def_free(&G.def);
        return 1;
    }
    {
        /* 850 x 594 at 100%, bigger on a display that scales; never smaller than that */
        float s = win_display_scale() / win_pixel_density();
        win_set_size((int)(LNC_W * s), (int)(LNC_H * s), (int)(LNC_W * s), (int)(LNC_H * s));
    }
    if (!canvas_init(&ui, (int)LNC_W, (int)LNC_H) || !ovh_init(&cfg, msg, sizeof msg)) {
        LOGE(SUB_LAUNCHER, "overlay: %s", msg);
        win_close();
        ov_def_free(&G.def);
        return 1;
    }
    lnc_init(&G.ui, &G.def, ovh_settings(), G.prov);
    win_set_event_hook(on_event);
    wm = ov_def_window_mode(&G.def);   /* where the project keeps Window mode */
    was_full = win_fullscreen();
    G.ui.fullscreen = was_full;
    start_scan();
    if (shot)   /* the screenshot shows the scan's result */
        while (G.scan_running) {
            pen_sleep_ns(5000000ull);
            poll_scan();
        }

    while (running && win_pump() && ovh_request() != OVH_QUIT) {
        int pw, ph, req;
        poll_scan();
        poll_prepare();
        ovh_tick();

        /* F11 (in win_pump) is the overlay's Window mode: keep the ini in step */
        if (win_fullscreen() != was_full) {
            was_full = win_fullscreen();
            G.ui.fullscreen = was_full;   /* the header's close button comes and goes with it */
            G.ui.dirty = true;
            if (wm) config_set(ovh_settings(), wm->ini, wm->choices[was_full ? wm->nchoices - 1 : 0].value);
            ovh_save();
        }

        req = lnc_take_request(&G.ui, id, sizeof id);
        if (req == LNR_QUIT) {
            running = false;
        } else if (req == LNR_PREPARE) {
            start_prepare(id);
        } else if (req == LNR_PLAY) {
            if (start_play(id)) running = false;
        } else if (req == LNR_OPEN_GAMES) {
            fs_mkdirs(G.games_dir);
            if (!win_open_folder(G.games_dir)) LOGW(SUB_LAUNCHER, "could not open %s", G.games_dir);
        } else if (req == LNR_EXTRA && G.prov->extra_action) {
            const lv_entry *e = lnc_current(&G.ui);
            if (e && G.prov->extra_action(G.prov->user, e)) start_prepare(e->id);
        }
        if (G.ui.save) {
            G.ui.save = false;
            ovh_save();
        }

        win_pixel_size(&pw, &ph);
        scale = win_display_scale();
        if (pw > 0 && ph > 0 && (pw != ui.w || ph != ui.h)) {
            canvas_resize(&ui, pw, ph);
            G.ui.dirty = true;
        }
        if (G.ui.dirty || scale != G.ui.scale) lnc_draw(&G.ui, &ui, scale);
        if (shot) win_capture_next(shot);
        ovh_present(ui.px, ui.w, ui.h, false);
        if (shot) {
            if (!win_capture_ok()) LOGW(SUB_LAUNCHER, "could not save %s", shot);
            running = false;
        }
    }
    /* a recompilation still running goes on in its own process; its stamp is written last */
    ovh_save();
    ovh_shutdown();
    lnc_free(&G.ui);
    canvas_free(&ui);
    win_close();
    ov_def_free(&G.def);
    return rc;
}
