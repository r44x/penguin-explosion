#include "platform/overlay_host.h"

#include "core/fs.h"
#include "core/log.h"
#include "core/proc.h"
#include "core/zip.h"
#include "platform/sound.h"
#include "platform/window.h"
#include "ui/ui_prompts.h"
#include "ui/ui_text.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PADS 16
#define REPEAT_DELAY 400   /* ms before a held direction repeats */
#define REPEAT_RATE 90
#define STICK_ON 20000     /* a stick past this is a direction, back under STICK_OFF it isn't */
#define STICK_OFF 12000

enum { DLG_NONE, DLG_EXPORT, DLG_IMPORT };

static struct {
    bool ready;
    ovh_config cfg;
    char ini_path[PEN_PATH_MAX], save_dir[PEN_PATH_MAX], stamp[PEN_PATH_MAX];
    ov_def def;
    config ini;
    overlay ov;
    canvas layer;              /* the overlay's part of the window, only while it is open */
    ov_layer at;
    bool layer_valid;
    int request;
    SDL_Gamepad *pads[MAX_PADS];
    int npads;
    bool l3, r3;
    int held_nav;              /* a held D-pad direction or stick (OVN_*), -1 if none */
    int stick_nav;
    uint64_t next_repeat;
    float mouse_dist;
    SDL_Mutex *mutex;          /* file dialogs answer on another thread */
    int dlg_kind;
    bool dlg_ready;
    char stats[160];           /* the Saves tab's summary, read from disk only when it may have changed */
    bool stats_valid;
    char dlg_path[PEN_PATH_MAX];
    bool text_on;              /* SDL's text input is on (a text row is typed into) */
    int raw_family;            /* the family of the controller used last (UIP_FAMILY_*), before the project's choice */
} H;

/* ---- devices ------------------------------------------------------------------------------- */

int ovh_pad_family_of_type(int type)
{
    switch (type) {
    case SDL_GAMEPAD_TYPE_PS3: case SDL_GAMEPAD_TYPE_PS4: case SDL_GAMEPAD_TYPE_PS5:
        return UIP_FAMILY_PLAYSTATION;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
        return UIP_FAMILY_SWITCH;
    case SDL_GAMEPAD_TYPE_STEAM:
        return UIP_FAMILY_STEAMDECK;
    default:
        return UIP_FAMILY_XBOX;   /* Xbox, and every pad without prompts of its own */
    }
}

static int pad_family(SDL_JoystickID id)
{
    return ovh_pad_family_of_type((int)SDL_GetGamepadTypeForID(id));
}

/* The prompts the overlay shows for a controller: its own family, or the project's choice. */
static int shown_family(SDL_JoystickID id)
{
    int f = H.raw_family = pad_family(id);
    return H.cfg.project.pad_family ? H.cfg.project.pad_family(H.cfg.project.user, f) : f;
}

static void pad_value(SDL_JoystickID id, char *out, size_t cap)
{
    char guid[64];
    SDL_GUIDToString(SDL_GetGamepadGUIDForID(id), guid, (int)sizeof guid);
    snprintf(out, cap, "pad:%s", guid);
}

static void add_pad(SDL_JoystickID id)
{
    if (H.npads >= MAX_PADS) return;
    for (int i = 0; i < H.npads; i++)
        if (SDL_GetGamepadID(H.pads[i]) == id) return;
    if ((H.pads[H.npads] = SDL_OpenGamepad(id)) != NULL) H.npads++;
}

static void remove_pad(SDL_JoystickID id)
{
    for (int i = 0; i < H.npads; i++)
        if (SDL_GetGamepadID(H.pads[i]) == id) {
            SDL_CloseGamepad(H.pads[i]);
            H.pads[i] = H.pads[--H.npads];
            return;
        }
}

/* ---- the overlay's questions ---------------------------------------------------------------- */

static void choice(ov_choice *c, const char *label, const char *value)
{
    snprintf(c->label, sizeof c->label, "%s", label);
    snprintf(c->value, sizeof c->value, "%s", value);
}

static int list_display(bool rates, ov_choice *out, int cap)
{
    SDL_DisplayID disp = SDL_GetPrimaryDisplay();
    const SDL_DisplayMode *desk = disp ? SDL_GetDesktopDisplayMode(disp) : NULL;
    SDL_DisplayMode **modes;
    char label[64], value[32];
    int n = 0, count = 0;
    if (rates) {
        if (desk) snprintf(label, sizeof label, "Display (%d Hz)", (int)(desk->refresh_rate + 0.5f));
        else snprintf(label, sizeof label, "Display");
        choice(&out[n++], label, "display");
    } else {
        if (desk) snprintf(label, sizeof label, "Desktop (%d \xC3\x97 %d)", desk->w, desk->h);
        else snprintf(label, sizeof label, "Desktop");
        choice(&out[n++], label, "desktop");
    }
    modes = disp ? SDL_GetFullscreenDisplayModes(disp, &count) : NULL;
    if (rates) {
        static const int fixed[] = {30, 60};
        for (size_t k = 0; k < 2 && n < cap; k++) {
            snprintf(value, sizeof value, "%d", fixed[k]);
            snprintf(label, sizeof label, "%d Hz", fixed[k]);
            choice(&out[n++], label, value);
        }
    }
    for (int i = 0; modes && i < count && n < cap; i++) {
        bool dup = false;
        if (rates) {
            snprintf(value, sizeof value, "%d", (int)(modes[i]->refresh_rate + 0.5f));
            snprintf(label, sizeof label, "%s Hz", value);
        } else {
            snprintf(value, sizeof value, "%dx%d", modes[i]->w, modes[i]->h);
            snprintf(label, sizeof label, "%d \xC3\x97 %d", modes[i]->w, modes[i]->h);
        }
        for (int k = 1; k < n; k++) dup = dup || strcmp(out[k].value, value) == 0;
        if (!dup && strcmp(value, "0") != 0) choice(&out[n++], label, value);
    }
    SDL_free(modes);
    return n;
}

static int host_list(void *user, const char *source, int player, ov_choice *out, int cap)
{
    (void)user;
    if (H.cfg.project.list) {
        int n = H.cfg.project.list(H.cfg.project.user, source, player, out, cap);
        if (n >= 0) return n;
    }
    if (strcmp(source, "display_modes") == 0) return list_display(false, out, cap);
    if (strcmp(source, "refresh_rates") == 0) return list_display(true, out, cap);
    if (strcmp(source, "input_devices") == 0) {
        int n = 0;
        char value[96];
        if (player == 0) choice(&out[n++], "Keyboard and controller", "auto");
        choice(&out[n++], "Keyboard", "keyboard");
        for (int i = 0; i < H.npads && n < cap - 1; i++) {
            const char *name = SDL_GetGamepadName(H.pads[i]);
            pad_value(SDL_GetGamepadID(H.pads[i]), value, sizeof value);
            choice(&out[n++], name ? name : "Controller", value);
        }
        choice(&out[n++], "None", "none");
        return n;
    }
    return 0;
}

typedef struct {
    int files;
    Uint64 bytes;
    SDL_Time newest;
} save_stats;

static SDL_EnumerationResult SDLCALL stat_one(void *user, const char *dir, const char *name)
{
    save_stats *s = user;
    char path[PEN_PATH_MAX];
    SDL_PathInfo info;
    snprintf(path, sizeof path, "%s%s", dir, name);
    if (!SDL_GetPathInfo(path, &info)) return SDL_ENUM_CONTINUE;
    if (info.type == SDL_PATHTYPE_DIRECTORY) {
        SDL_EnumerateDirectory(path, stat_one, s);
    } else if (info.type == SDL_PATHTYPE_FILE) {
        s->files++;
        s->bytes += info.size;
        if (info.modify_time > s->newest) s->newest = info.modify_time;
    }
    return SDL_ENUM_CONTINUE;
}

static void stats_text(char *out, size_t cap)
{
    static const char *const months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    save_stats s = {0, 0, 0};
    char size[32];
    SDL_DateTime dt;
    if (H.save_dir[0] && fs_is_dir(H.save_dir)) SDL_EnumerateDirectory(H.save_dir, stat_one, &s);
    if (s.files == 0) { snprintf(out, cap, "No saves found"); return; }
    if (s.bytes >= 1024 * 1024) snprintf(size, sizeof size, "%.1f MB", (double)s.bytes / (1024.0 * 1024.0));
    else snprintf(size, sizeof size, "%.1f KB", (double)s.bytes / 1024.0);
    if (SDL_TimeToDateTime(s.newest, &dt, true))
        snprintf(out, cap, "%d save%s found\t\xC2\xB7  %s  \xC2\xB7  Last saved %d %s %d, %02d:%02d", s.files,
                 s.files == 1 ? "" : "s", size, dt.day, months[(dt.month - 1) % 12], dt.year, dt.hour, dt.minute);
    else
        snprintf(out, cap, "%d save%s found\t\xC2\xB7  %s", s.files, s.files == 1 ? "" : "s", size);
}

static bool host_text(void *user, const char *source, char *out, size_t cap)
{
    (void)user;
    if (H.cfg.project.text && H.cfg.project.text(H.cfg.project.user, source, out, cap)) return true;
    if (strcmp(source, "save_folder") == 0) { snprintf(out, cap, "%s", H.save_dir); return true; }
    if (strcmp(source, "save_stats") == 0) {
        /* the overlay asks on every redraw: going through the save folder each time would read the
           disk every frame while a direction is held */
        if (!H.stats_valid) {
            stats_text(H.stats, sizeof H.stats);
            H.stats_valid = true;
        }
        snprintf(out, cap, "%s", H.stats);
        return true;
    }
    if (strcmp(source, "version") == 0) { snprintf(out, cap, "v%s", PEN_VERSION_STRING); return true; }
    return false;
}

static bool host_has_action(void *user, const char *action)
{
    (void)user;
    if (H.cfg.project.has_action) {
        int r = H.cfg.project.has_action(H.cfg.project.user, action);
        if (r >= 0) return r == 1;
    }
    if (strcmp(action, "quit") == 0) return true;
    if (strcmp(action, "restart") == 0) return H.cfg.restart_argv != NULL;
    if (strcmp(action, "launcher") == 0) return H.cfg.launcher_argv != NULL;
    if (strcmp(action, "open_saves") == 0 || strcmp(action, "export_saves") == 0 || strcmp(action, "import_saves") == 0)
        return H.save_dir[0] != 0;
    if (strcmp(action, "reset_recompilation") == 0) return H.stamp[0] != 0;
    return false;
}

static void relaunch(const char *const *argv)
{
    ovh_save();
    if (!proc_spawn(argv)) {
        LOGE(SUB_LAUNCHER, "could not start %s again", argv[0]);
        return;
    }
    H.request = OVH_QUIT;
}

static void SDLCALL dialog_done(void *user, const char *const *files, int filter)
{
    (void)filter;
    SDL_LockMutex(H.mutex);
    H.dlg_kind = (int)(intptr_t)user;
    H.dlg_path[0] = 0;
    if (!files) LOGW(SUB_LAUNCHER, "file dialog: %s", SDL_GetError());
    else if (files[0]) snprintf(H.dlg_path, sizeof H.dlg_path, "%s", files[0]);
    H.dlg_ready = true;
    SDL_UnlockMutex(H.mutex);
}

static const SDL_DialogFileFilter zip_filter[] = {{"Zip archive", "zip"}, {"All files", "*"}};

static void host_action(void *user, const char *action, int player)
{
    (void)user;
    if (H.cfg.project.action && H.cfg.project.action(H.cfg.project.user, action, player)) return;
    if (strcmp(action, "quit") == 0) {
        ovh_save();
        H.request = OVH_QUIT;
    } else if (strcmp(action, "restart") == 0 && H.cfg.restart_argv) {
        relaunch(H.cfg.restart_argv);
    } else if (strcmp(action, "launcher") == 0 && H.cfg.launcher_argv) {
        relaunch(H.cfg.launcher_argv);
    } else if (strcmp(action, "open_saves") == 0) {
        fs_mkdirs(H.save_dir);
        if (!win_open_folder(H.save_dir)) LOGW(SUB_LAUNCHER, "could not open %s", H.save_dir);
    } else if (strcmp(action, "export_saves") == 0) {
        SDL_ShowSaveFileDialog(dialog_done, (void *)(intptr_t)DLG_EXPORT, win_sdl_window(), zip_filter, 1, NULL);
    } else if (strcmp(action, "import_saves") == 0) {
        SDL_ShowOpenFileDialog(dialog_done, (void *)(intptr_t)DLG_IMPORT, win_sdl_window(), zip_filter,
                               H.cfg.project.import_dir ? 2 : 1, NULL, false);
    } else if (strcmp(action, "reset_recompilation") == 0 && H.stamp[0]) {
        if (fs_is_file(H.stamp) && !fs_remove(H.stamp)) LOGW(SUB_LAUNCHER, "could not remove %s", H.stamp);
        else LOGI(SUB_LAUNCHER, "recompilation reset: the game recompiles at its next start");
    } else {
        LOGW(SUB_LAUNCHER, "overlay action \"%s\" has no handler", action);
    }
}

static void host_apply(void *user, const char *key, const char *value)
{
    const ov_row *wm = ov_def_window_mode(&H.def);
    (void)user;
    if (wm && strcmp(key, wm->ini) == 0) {   /* its last choice is full screen */
        win_set_fullscreen(strcmp(value, wm->choices[wm->nchoices - 1].value) == 0);
    } else if (strcmp(key, "video_resolution") == 0) {
        int w, h;
        if (sscanf(value, "%dx%d", &w, &h) == 2 && !win_fullscreen()) SDL_SetWindowSize(win_sdl_window(), w, h);
    } else if (strcmp(key, "video_vsync") == 0) {
        win_set_vsync(strcmp(value, "0") != 0);
    } else if (strcmp(key, "audio_volume") == 0) {
        sound_set_volume((float)atof(value) / 100.0f);
    }
    if (H.cfg.project.apply) H.cfg.project.apply(H.cfg.project.user, key, value);
}

static int host_device_family(void *user, int player)
{
    char key[32];
    const char *v;
    (void)user;
    snprintf(key, sizeof key, "p%d_device", player + 1);
    v = overlay_value(&H.ov, key);
    if (strcmp(v, "keyboard") == 0) return UIP_FAMILY_KEYBOARD;
    if (strncmp(v, "pad:", 4) == 0)
        for (int i = 0; i < H.npads; i++) {
            char value[96];
            pad_value(SDL_GetGamepadID(H.pads[i]), value, sizeof value);
            if (strcmp(value, v) == 0) return pad_family(SDL_GetGamepadID(H.pads[i]));
        }
    return -1;
}

/* ---- life ---------------------------------------------------------------------------------- */

bool ovh_init(const ovh_config *cfg, char *err, size_t cap)
{
    ov_host host;
    memset(&H, 0, sizeof H);
    H.cfg = *cfg;
    snprintf(H.ini_path, sizeof H.ini_path, "%s", cfg->ini_path ? cfg->ini_path : "");
    snprintf(H.save_dir, sizeof H.save_dir, "%s", cfg->save_dir ? cfg->save_dir : "");
    snprintf(H.stamp, sizeof H.stamp, "%s", cfg->stamp_path ? cfg->stamp_path : "");
    if (!ov_def_load(&H.def, cfg->json, cfg->json_len, err, cap)) return false;
    config_init(&H.ini);
    if (H.ini_path[0]) config_load(&H.ini, H.ini_path);
    memset(&host, 0, sizeof host);
    host.list = host_list;
    host.text = host_text;
    host.has_action = host_has_action;
    host.action = host_action;
    host.apply = host_apply;
    host.device_family = host_device_family;
    overlay_init(&H.ov, &H.def, &host, &H.ini);
    H.mutex = SDL_CreateMutex();
    H.held_nav = H.stick_nav = -1;
    H.raw_family = UIP_FAMILY_XBOX;
    H.ready = true;
    {
        /* what the window does is set from the start */
        const ov_row *wm = ov_def_window_mode(&H.def);
        const char *keys[] = {wm ? wm->ini : "video_window", "video_vsync", "audio_volume"};
        for (size_t i = 0; i < 3; i++)
            if (ov_def_find_ini(&H.def, keys[i], NULL)) host_apply(NULL, keys[i], overlay_value(&H.ov, keys[i]));
    }
    {
        /* Windows takes about 100 ms to list a display's modes the first time (SDL keeps them after):
           done here, while the window opens, rather than as the overlay first opens on Video */
        SDL_DisplayID disp = SDL_GetPrimaryDisplay();
        int count = 0;
        if (disp) SDL_free(SDL_GetFullscreenDisplayModes(disp, &count));
    }
    return true;
}

void ovh_shutdown(void)
{
    if (!H.ready) return;
    ovh_save();
    for (int i = 0; i < H.npads; i++) SDL_CloseGamepad(H.pads[i]);
    overlay_free(&H.ov);
    ov_def_free(&H.def);
    config_free(&H.ini);
    canvas_free(&H.layer);
    if (H.mutex) SDL_DestroyMutex(H.mutex);
    H.ready = false;
}

bool ovh_save(void)
{
    if (!H.ready || !H.ini_path[0]) return true;
    H.ov.save = false;
    if (config_save(&H.ini, H.ini_path)) return true;
    LOGW(SUB_LAUNCHER, "could not save %s", H.ini_path);
    return false;
}

bool ovh_is_open(void) { return H.ready && H.ov.open; }
int ovh_request(void) { return H.request; }
overlay *ovh_overlay(void) { return &H.ov; }

size_t ovh_memory_bytes(void)
{
    return (H.layer.px ? (size_t)H.layer.w * H.layer.h * 4 : 0) + ui_text_cache_bytes() + uip_cache_bytes() + sizeof H +
           (size_t)H.def.nrows * sizeof *H.def.rows + (size_t)H.ini.count * sizeof *H.ini.e;
}
config *ovh_settings(void) { return &H.ini; }

void ovh_open(void)
{
    if (!H.ready) return;
    overlay_open(&H.ov);
    H.held_nav = H.stick_nav = -1;
    H.mouse_dist = 0;
}

/* ---- input ---------------------------------------------------------------------------------- */

static const char *pad_button_name(int b)
{
    switch (b) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return "south";
    case SDL_GAMEPAD_BUTTON_EAST: return "east";
    case SDL_GAMEPAD_BUTTON_WEST: return "west";
    case SDL_GAMEPAD_BUTTON_NORTH: return "north";
    case SDL_GAMEPAD_BUTTON_BACK: return "back";
    case SDL_GAMEPAD_BUTTON_GUIDE: return "guide";
    case SDL_GAMEPAD_BUTTON_START: return "start";
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: return "l3";
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return "r3";
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return "lb";
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return "rb";
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return "dpad_up";
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return "dpad_down";
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return "dpad_left";
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return "dpad_right";
    default: return NULL;
    }
}

static const char *mouse_button_name(int b)
{
    switch (b) {
    case SDL_BUTTON_LEFT: return "Mouse Left";
    case SDL_BUTTON_RIGHT: return "Mouse Right";
    case SDL_BUTTON_MIDDLE: return "Mouse Middle";
    case SDL_BUTTON_X1: return "Mouse X1";
    case SDL_BUTTON_X2: return "Mouse X2";
    default: return NULL;
    }
}

static void nav(int n)
{
    overlay_nav(&H.ov, n);
}

/* A direction held on the D-pad or a stick: once now, then repeated from ovh_tick. */
static void hold(int n)
{
    H.held_nav = n;
    H.next_repeat = SDL_GetTicks() + REPEAT_DELAY;
    nav(n);
}

static float pixel_density(void)
{
    float d = win_sdl_window() ? SDL_GetWindowPixelDensity(win_sdl_window()) : 1.0f;
    return d > 0 ? d : 1.0f;
}

static bool key_down(const SDL_KeyboardEvent *k)
{
    overlay *o = &H.ov;
    if (!o->open) {
        if (k->scancode == SDL_SCANCODE_F1 && !k->repeat) { ovh_open(); return true; }
        return false;
    }
    overlay_input_device(o, true, 0);
    if (overlay_editing(o)) {
        /* the text itself comes as SDL_EVENT_TEXT_INPUT */
        if (k->scancode == SDL_SCANCODE_BACKSPACE) overlay_text_backspace(o);
        else if (!k->repeat && (k->scancode == SDL_SCANCODE_RETURN || k->scancode == SDL_SCANCODE_KP_ENTER)) nav(OVN_OK);
        else if (!k->repeat && k->scancode == SDL_SCANCODE_ESCAPE) nav(OVN_BACK);
        return true;
    }
    if (overlay_capturing(o)) {
        if (overlay_capturing(o) == 1 && !k->repeat && k->scancode != SDL_SCANCODE_F1)
            overlay_capture(o, SDL_GetScancodeName(k->scancode));
        return true;
    }
    switch (k->scancode) {
    case SDL_SCANCODE_UP: nav(OVN_UP); break;
    case SDL_SCANCODE_DOWN: nav(OVN_DOWN); break;
    case SDL_SCANCODE_LEFT: nav(OVN_LEFT); break;
    case SDL_SCANCODE_RIGHT: nav(OVN_RIGHT); break;
    default:
        if (k->repeat) break;
        switch (k->scancode) {
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: nav(OVN_OK); break;
        case SDL_SCANCODE_ESCAPE: nav(OVN_BACK); break;
        case SDL_SCANCODE_Q: nav(OVN_TAB_PREV); break;
        case SDL_SCANCODE_E: case SDL_SCANCODE_TAB: nav(OVN_TAB_NEXT); break;
        case SDL_SCANCODE_R: nav(OVN_RESET); break;
        case SDL_SCANCODE_SPACE: nav(OVN_APPLY); break;
        case SDL_SCANCODE_F1:
            if (!o->dlg) overlay_request_close(o);
            break;
        default: break;
        }
    }
    return true;
}

static bool pad_button(const SDL_GamepadButtonEvent *b)
{
    overlay *o = &H.ov;
    bool combo;
    if (b->button == SDL_GAMEPAD_BUTTON_LEFT_STICK) H.l3 = b->down;
    if (b->button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) H.r3 = b->down;
    combo = b->down && H.l3 && H.r3 &&
            (b->button == SDL_GAMEPAD_BUTTON_LEFT_STICK || b->button == SDL_GAMEPAD_BUTTON_RIGHT_STICK);
    if (!o->open) {
        if (combo) { ovh_open(); overlay_input_device(o, false, shown_family(b->which)); return true; }
        return false;
    }
    if (!b->down) {
        int n = b->button == SDL_GAMEPAD_BUTTON_DPAD_UP ? OVN_UP : b->button == SDL_GAMEPAD_BUTTON_DPAD_DOWN ? OVN_DOWN
              : b->button == SDL_GAMEPAD_BUTTON_DPAD_LEFT ? OVN_LEFT : b->button == SDL_GAMEPAD_BUTTON_DPAD_RIGHT ? OVN_RIGHT : -1;
        if (n >= 0 && n == H.held_nav) H.held_nav = -1;
        return false;   /* releases always reach the game's input, so nothing stays held */
    }
    overlay_input_device(o, false, shown_family(b->which));
    if (overlay_capturing(o)) {
        const char *name = pad_button_name(b->button);
        if (overlay_capturing(o) == 2 && name) overlay_capture(o, name);
        return true;
    }
    if (combo) {
        if (!o->dlg) overlay_request_close(o);
        return true;
    }
    switch (b->button) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP: hold(OVN_UP); break;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: hold(OVN_DOWN); break;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: hold(OVN_LEFT); break;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: hold(OVN_RIGHT); break;
    case SDL_GAMEPAD_BUTTON_SOUTH: nav(OVN_OK); break;
    case SDL_GAMEPAD_BUTTON_EAST: nav(OVN_BACK); break;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: nav(OVN_TAB_PREV); break;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: nav(OVN_TAB_NEXT); break;
    case SDL_GAMEPAD_BUTTON_WEST: nav(OVN_RESET); break;
    case SDL_GAMEPAD_BUTTON_NORTH: nav(OVN_APPLY); break;
    default: break;
    }
    return true;
}

static bool pad_axis(const SDL_GamepadAxisEvent *a)
{
    overlay *o = &H.ov;
    int v = a->value;
    if (!o->open) return false;
    if (overlay_capturing(o) == 2) {
        static const char *const names[][2] = {
            {"stick_l_left", "stick_l_right"}, {"stick_l_up", "stick_l_down"},
            {"stick_r_left", "stick_r_right"}, {"stick_r_up", "stick_r_down"}};
        if (a->axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER && v > 16000) overlay_capture(o, "lt");
        else if (a->axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER && v > 16000) overlay_capture(o, "rt");
        else if (a->axis <= SDL_GAMEPAD_AXIS_RIGHTY && (v > STICK_ON || v < -STICK_ON))
            overlay_capture(o, names[a->axis][v > 0]);
        return true;
    }
    if (overlay_capturing(o)) return true;
    if (a->axis == SDL_GAMEPAD_AXIS_LEFTX || a->axis == SDL_GAMEPAD_AXIS_LEFTY) {
        bool x = a->axis == SDL_GAMEPAD_AXIS_LEFTX;
        int dir = v > STICK_ON ? (x ? OVN_RIGHT : OVN_DOWN) : v < -STICK_ON ? (x ? OVN_LEFT : OVN_UP) : -1;
        bool mine = H.stick_nav >= 0 && ((x && (H.stick_nav == OVN_LEFT || H.stick_nav == OVN_RIGHT)) ||
                                         (!x && (H.stick_nav == OVN_UP || H.stick_nav == OVN_DOWN)));
        if (dir >= 0 && dir != H.stick_nav) {
            overlay_input_device(o, false, shown_family(a->which));
            H.stick_nav = dir;
            hold(dir);
        } else if (mine && v < STICK_OFF && v > -STICK_OFF) {
            if (H.held_nav == H.stick_nav) H.held_nav = -1;
            H.stick_nav = -1;
        }
    }
    return true;
}

bool ovh_event(void *sdl_event)
{
    SDL_Event *e = sdl_event;
    overlay *o = &H.ov;
    if (!H.ready) return false;
    switch (e->type) {
    case SDL_EVENT_GAMEPAD_ADDED:
        add_pad(e->gdevice.which);
        o->dirty = true;
        return false;
    case SDL_EVENT_GAMEPAD_REMOVED:
        remove_pad(e->gdevice.which);
        o->dirty = true;
        return false;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        /* back from the save folder ("Open saves folder"), where files may have been changed */
        H.stats_valid = false;
        o->dirty = true;
        return false;
    case SDL_EVENT_KEY_DOWN:
        return key_down(&e->key);
    case SDL_EVENT_KEY_UP:
        return false;
    case SDL_EVENT_TEXT_INPUT:
        if (!o->open) return false;
        overlay_text(o, e->text.text);
        return true;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        return pad_button(&e->gbutton);
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        return pad_axis(&e->gaxis);
    case SDL_EVENT_MOUSE_MOTION: {
        float d = pixel_density();
        if (!o->open) return false;
        /* the mouse brings back the keyboard's prompts once it really moves */
        H.mouse_dist += SDL_fabsf(e->motion.xrel) + SDL_fabsf(e->motion.yrel);
        if (H.mouse_dist > 8) { overlay_input_device(o, true, 0); H.mouse_dist = 0; }
        overlay_mouse_move(o, e->motion.x * d, e->motion.y * d);
        return true;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        float d = pixel_density();
        if (!o->open) return false;
        overlay_input_device(o, true, 0);
        if (overlay_capturing(o)) {
            const char *name = mouse_button_name(e->button.button);
            if (overlay_capturing(o) == 1 && e->button.down && name) overlay_capture(o, name);
            return true;
        }
        if (e->button.button == SDL_BUTTON_LEFT) overlay_mouse_button(o, e->button.x * d, e->button.y * d, e->button.down);
        return true;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        if (!o->open) return false;
        overlay_mouse_wheel(o, e->wheel.y);
        return true;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_EXPOSED:
        o->dirty = true;
        return false;
    default:
        return false;
    }
}

/* ---- saves ---------------------------------------------------------------------------------- */

static bool remove_tree_cb(const char *name, bool is_dir, void *user);

static bool remove_tree(const char *dir)
{
    fs_list_dir(dir, remove_tree_cb, (void *)dir);
    return fs_rmdir(dir);
}

static bool remove_tree_cb(const char *name, bool is_dir, void *user)
{
    char path[PEN_PATH_MAX];
    if (!fs_join(path, user, name)) return false;
    if (is_dir) remove_tree(path);
    else fs_remove(path);
    return true;
}

static bool copy_tree(const char *from, const char *to);

typedef struct { const char *from, *to; bool ok; } copy_job;

static bool copy_tree_cb(const char *name, bool is_dir, void *user)
{
    copy_job *j = user;
    char a[PEN_PATH_MAX], b[PEN_PATH_MAX];
    if (!fs_join(a, j->from, name) || !fs_join(b, j->to, name)) return j->ok = false;
    if (is_dir) {
        j->ok = copy_tree(a, b);
    } else {
        FILE *in = fs_open(a, "rb"), *out = in ? fs_open(b, "wb") : NULL;
        char buf[65536];
        size_t n;
        j->ok = in && out;
        while (j->ok && (n = fread(buf, 1, sizeof buf, in)) > 0) j->ok = fwrite(buf, 1, n, out) == n;
        if (in) fclose(in);
        if (out && fclose(out) != 0) j->ok = false;
    }
    return j->ok;
}

static bool copy_tree(const char *from, const char *to)
{
    copy_job j = {from, to, true};
    if (!fs_mkdirs(to) || !fs_list_dir(from, copy_tree_cb, &j)) return false;
    return j.ok;
}

static void date_suffix(char *out, size_t cap)
{
    SDL_Time now;
    SDL_DateTime dt;
    if (SDL_GetCurrentTime(&now) && SDL_TimeToDateTime(now, &dt, true))
        snprintf(out, cap, "%04d%02d%02d-%02d%02d%02d", dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second);
    else
        snprintf(out, cap, "backup");
}

/* The archive (or folder) goes to a fresh folder first: the saves are only swapped once it is whole. */
static void import_saves(const char *zip)
{
    char tmp[PEN_PATH_MAX + 16], bak[PEN_PATH_MAX + 32], date[32], err[256], dir[PEN_PATH_MAX];
    snprintf(tmp, sizeof tmp, "%s.import", H.save_dir);
    if (fs_is_dir(tmp)) remove_tree(tmp);
    if (!fs_has_ext(zip, ".zip") && H.cfg.project.import_dir) {
        if (!H.cfg.project.import_dir(H.cfg.project.user, zip, dir, sizeof dir)) {
            LOGE(SUB_LAUNCHER, "import saves: %s is neither a .zip nor in an exported saves folder", zip);
            return;
        }
        if (!copy_tree(dir, tmp)) {
            LOGE(SUB_LAUNCHER, "import saves: could not copy %s", dir);
            remove_tree(tmp);
            return;
        }
    } else if (!zip_extract(zip, tmp, err, sizeof err)) {
        LOGE(SUB_LAUNCHER, "import saves: %s", err);
        remove_tree(tmp);
        return;
    }
    date_suffix(date, sizeof date);
    {   /* a cut path would move the saves somewhere unexpected: refuse instead */
        int len = snprintf(bak, sizeof bak, "%s.bak-%s", H.save_dir, date);
        if (len < 0 || (size_t)len >= sizeof bak) {
            LOGE(SUB_LAUNCHER, "import saves: the save folder's path is too long");
            remove_tree(tmp);
            return;
        }
    }
    if (fs_is_dir(H.save_dir) && !fs_rename(H.save_dir, bak)) {
        LOGE(SUB_LAUNCHER, "import saves: could not move the current saves to %s", bak);
        remove_tree(tmp);
        return;
    }
    if (!fs_rename(tmp, H.save_dir)) {
        LOGE(SUB_LAUNCHER, "import saves: could not put the imported saves in place");
        if (fs_is_dir(bak)) fs_rename(bak, H.save_dir);
        return;
    }
    LOGI(SUB_LAUNCHER, "imported saves from %s (the previous ones are in %s)", zip, bak);
}

static void dialog_results(void)
{
    char path[PEN_PATH_MAX], err[256];
    int kind;
    if (!H.mutex) return;
    SDL_LockMutex(H.mutex);
    kind = H.dlg_ready ? H.dlg_kind : DLG_NONE;
    snprintf(path, sizeof path, "%s", H.dlg_path);
    H.dlg_ready = false;
    SDL_UnlockMutex(H.mutex);
    if (kind == DLG_NONE || !path[0]) return;
    if (kind == DLG_EXPORT) {
        if (!fs_has_ext(path, ".zip") && strlen(path) + 4 < sizeof path) strcat(path, ".zip");
        if (zip_write_dir(path, H.save_dir, err, sizeof err)) LOGI(SUB_LAUNCHER, "saves exported to %s", path);
        else LOGE(SUB_LAUNCHER, "export saves: %s", err);
    } else {
        import_saves(path);
    }
    H.stats_valid = false;
    H.ov.dirty = true;
}

/* ---- frames --------------------------------------------------------------------------------- */

void ovh_tick(void)
{
    uint64_t now;
    if (!H.ready) return;
    now = SDL_GetTicks();
    overlay_tick(&H.ov, now);
    if (H.ov.open && H.held_nav >= 0 && now >= H.next_repeat && !overlay_capturing(&H.ov)) {
        nav(H.held_nav);
        H.next_repeat = now + REPEAT_RATE;
    }
    dialog_results();
    if (H.cfg.project.pad_family) {
        /* the project's choice shows from the start, and follows its setting (before a
           controller is touched, and while the keyboard is used) */
        int f = H.cfg.project.pad_family(H.cfg.project.user, H.raw_family);
        if (f > UIP_FAMILY_KEYBOARD && f < UIP_FAMILIES && f != H.ov.pad_family) {
            H.ov.pad_family = f;
            if (H.ov.family != UIP_FAMILY_KEYBOARD) H.ov.family = f;
            H.ov.dirty = true;
        }
    }
    if (overlay_editing(&H.ov) != H.text_on && win_sdl_window()) {
        /* the system's text input (and its IME) only while a text row is typed into */
        H.text_on = overlay_editing(&H.ov);
        if (H.text_on) SDL_StartTextInput(win_sdl_window());
        else SDL_StopTextInput(win_sdl_window());
    }
    if (H.ov.save) ovh_save();
}

bool ovh_compose(int pw, int ph, ovh_layer *out)
{
    memset(out, 0, sizeof *out);
    if (!H.ready) return false;
    if (H.ov.open && pw > 0 && ph > 0) {
        ov_layer at;
        overlay_layer(&H.ov, pw, ph, &at);
        if (at.x != H.at.x || at.y != H.at.y || at.w != H.layer.w || at.h != H.layer.h || !H.layer.px) {
            if (!canvas_resize(&H.layer, at.w, at.h)) return false;
            H.layer_valid = false;
        }
        H.at = at;
        /* the overlay is drawn again only when it changed */
        if (H.ov.dirty || !H.layer_valid) {
            canvas_clear(&H.layer, ui_rgba(0, 0, 0, 0));
            overlay_draw_layer(&H.ov, &H.layer, pw, ph, at.x, at.y);
            H.layer_valid = true;
            out->changed = true;
        }
        out->layer = H.layer.px;
        out->x = at.x;
        out->y = at.y;
        out->w = at.w;
        out->h = at.h;
        out->dim_r = at.dim_r;
        out->dim_g = at.dim_g;
        out->dim_b = at.dim_b;
        out->dim_a = at.dim_a;
        return true;
    }
    if (H.layer.px) {
        /* closed: nothing of the overlay is kept while the game runs (the game may save meanwhile) */
        H.stats_valid = false;
        canvas_free(&H.layer);
        H.layer_valid = false;
        ui_text_flush();
        uip_flush();
    }
    return false;
}
