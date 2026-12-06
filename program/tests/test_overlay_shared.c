/* The PCUP template's overlay tests, unchanged, on the template's fixture (tests/overlay_demo.json):
   values, bindings, players, text rows and drawing. Penguin Explosion's own overlay.json, settings
   and save page are test_overlay.c's. */
/* The overlay (no SDL): its definition and the manifest settings written from it, values (live,
   pending, Apply, discard), confirmations, dropdowns, rebinding (conflicts, sticks, the countdown),
   players (add, remove, device swaps), prompts, the mouse, and drawing every tab at every size. */
#include "test.h"

#include "core/json.h"
#include "ui/overlay.h"
#include "ui/overlay_internal.h"
#include "ui/ui_prompts.h"

#include <math.h>

extern const char pen_overlay_demo_json[];
extern const size_t pen_overlay_demo_json_len;

static char last_action[64], last_apply[160];
static int applies;

static int t_list(void *user, const char *source, int player, ov_choice *out, int cap)
{
    (void)user;
    (void)player;
    (void)cap;
    if (strcmp(source, "input_devices") == 0) {
        static const char *const v[][2] = {{"Keyboard", "keyboard"}, {"Pad A", "pad:a"}, {"Pad B", "pad:b"}, {"None", "none"}};
        for (int i = 0; i < 4; i++) {
            snprintf(out[i].label, sizeof out[i].label, "%s", v[i][0]);
            snprintf(out[i].value, sizeof out[i].value, "%s", v[i][1]);
        }
        return 4;
    }
    snprintf(out[0].label, sizeof out[0].label, "Desktop");
    snprintf(out[0].value, sizeof out[0].value, strcmp(source, "display_modes") == 0 ? "desktop" : "display");
    snprintf(out[1].label, sizeof out[1].label, "Other");
    snprintf(out[1].value, sizeof out[1].value, "other");
    return 2;
}

static bool t_has_action(void *user, const char *action)
{
    (void)user;
    return strcmp(action, "launcher") != 0;   /* not started from the launcher */
}

static void t_action(void *user, const char *action, int player)
{
    (void)user;
    (void)player;
    snprintf(last_action, sizeof last_action, "%s", action);
}

static void t_apply(void *user, const char *key, const char *value)
{
    (void)user;
    snprintf(last_apply, sizeof last_apply, "%s=%s", key, value);
    applies++;
}

static int visible_index(const overlay *o, const char *id)
{
    for (int i = 0; i < o->nvis; i++) {
        const ov_row *r = ov_vis_row(o, i);
        if (r && strcmp(r->id, id) == 0) return i;
    }
    return -1;
}

static const ov_row *focused(const overlay *o) { return ov_vis_row(o, o->focus); }

static void test_definition(void)
{
    ov_def d;
    char err[256], out[8192];
    static const char *const bad[][2] = {
        {"{\"header\": {\"title\": \"T\"}, \"tabs\": {\"video\": [{\"builtin\": \"nope\"}]}}", "unknown builtin \"nope\""},
        {"{\"header\": {\"title\": \"T\"}, \"tabs\": {\"sound\": []}}", "unknown tab \"sound\""},
        {"{\"header\": {\"title\": \"T\"}, \"tabs\": {\"video\": [{\"type\": \"toggle\", \"label\": \"A\", \"ini\": \"k\"},"
         " {\"type\": \"toggle\", \"label\": \"B\", \"ini\": \"k\"}]}}", "the ini key \"k\" is used by two rows"},
        {"{\"header\": {\"title\": \"T\"}, \"tabs\": {\"video\": [{\"type\": \"slider\", \"label\": \"A\", \"ini\": \"k\"}]}}", "a slider needs"},
        {"{\"header\": {\"title\": \"T\"}, \"players\": {\"max\": 40}, \"tabs\": {}}", "players.max"},
        {"{\"tabs\": {}}", "header.title is missing"},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        CHECK(!ov_def_load(&d, bad[i][0], strlen(bad[i][0]), err, sizeof err));
        if (!strstr(err, bad[i][1])) fprintf(stderr, "error was: %s\n", err);
        CHECK(strstr(err, bad[i][1]) != NULL);
    }

    CHECK(ov_def_load(&d, pen_overlay_demo_json, pen_overlay_demo_json_len, err, sizeof err));
    CHECK_STR(d.initials, "NS");
    CHECK(d.max_players == 10 && d.pauses && !d.per_player_prompts);
    CHECK(d.tab_count[OV_TAB_VIDEO] == 7 && d.tab_count[OV_TAB_CONTROLS] == 13 && d.tab_count[OV_TAB_SYSTEM] == 4);
    {
        int p = -1;
        const ov_row *r = ov_def_find_ini(&d, "p3_key_stick", &p);
        CHECK(r && strcmp(r->id, "stick") == 0 && p == 3 && r->stick);
        r = ov_def_find_ini(&d, "video_window", &p);
        CHECK(r && strcmp(r->def, "borderless") == 0 && p == 0 && r->type == OVR_SEGMENTED);
        r = ov_def_find_ini(&d, "p1_prompts", &p);
        CHECK(r && r->per_player && r->live);
        r = ov_def_find_ini(&d, "video_resolution", NULL);
        CHECK(r && !r->vis_key[0]);   /* the demo drops the built-in's visible_if */
        CHECK(ov_def_find_ini(&d, "nothing", NULL) == NULL);
    }
    /* RecompLauncher's settings: the launcher's own rows, not per-player rows or runtime lists */
    CHECK(ov_def_manifest_settings(&d, out, sizeof out, 2));
    CHECK(strstr(out, "\"id\": \"window_mode\"") != NULL);
    CHECK(strstr(out, "{\"label\": \"Borderless\", \"set\": {\"video_window\": \"borderless\"}}") != NULL);
    CHECK(strstr(out, "\"slider\": {\"key\": \"audio_volume\", \"min\": 0, \"max\": 100, \"step\": 5, \"format\": \"%g%\"}") != NULL);
    CHECK(strstr(out, "\"defaults\": {\"audio_volume\": \"80\"}") != NULL);
    CHECK(strstr(out, "\"group\": \"Game\"") != NULL);
    CHECK(strstr(out, "video_resolution") == NULL && strstr(out, "prompts") == NULL && strstr(out, "key_") == NULL);
    {
        char err2[128];
        json_value *v = json_parse(out, strlen(out), err2, sizeof err2);
        CHECK(v && v->type == JSON_ARRAY && v->count == 11);   /* 5 video (resolution and frame rate are runtime lists), 4 audio, 2 game */
        if (v) { json_free(v); free(v); }
    }
    ov_def_free(&d);
}

static void open_overlay(overlay *o, ov_def *d, config *c)
{
    char err[256];
    ov_host h;
    memset(&h, 0, sizeof h);
    h.list = t_list;
    h.has_action = t_has_action;
    h.action = t_action;
    h.apply = t_apply;
    config_init(c);
    CHECK(ov_def_load(d, pen_overlay_demo_json, pen_overlay_demo_json_len, err, sizeof err));
    overlay_init(o, d, &h, c);
    overlay_open(o);
}

static void test_values(void)
{
    ov_def d;
    config c;
    overlay o;
    open_overlay(&o, &d, &c);
    CHECK(o.open && o.tab == OV_TAB_VIDEO && strcmp(focused(&o)->id, "window_mode") == 0);
    CHECK(visible_index(&o, "resolution") == 1);

    /* a change that waits for Apply: pending, marked on its tab, not saved */
    overlay_nav(&o, OVN_LEFT);   /* Windowed */
    CHECK_STR(overlay_value(&o, "video_window"), "windowed");
    CHECK(o.npending == 1 && ov_tab_pending(&o, OV_TAB_VIDEO) && !ov_tab_pending(&o, OV_TAB_AUDIO));
    CHECK_STR(config_get(&c, "video_window", "unset"), "unset");
    overlay_nav(&o, OVN_RIGHT);  /* back to what is in effect: nothing pending */
    CHECK(o.npending == 0);
    overlay_nav(&o, OVN_LEFT);
    applies = 0;
    overlay_nav(&o, OVN_APPLY);
    CHECK(o.npending == 0 && applies == 1 && o.save);
    CHECK_STR(last_apply, "video_window=windowed");
    CHECK_STR(config_get(&c, "video_window", "?"), "windowed");

    /* dropdowns: Left/Right step without wrapping, Enter opens the list */
    overlay_nav(&o, OVN_DOWN);
    overlay_nav(&o, OVN_DOWN);
    CHECK_STR(focused(&o)->id, "aspect");
    overlay_nav(&o, OVN_RIGHT);
    CHECK_STR(overlay_value(&o, "video_aspect"), "stretch");
    overlay_nav(&o, OVN_RIGHT);
    CHECK_STR(overlay_value(&o, "video_aspect"), "stretch");
    overlay_nav(&o, OVN_OK);
    CHECK(o.dd_open && o.dd_count == 3 && o.dd_sel == 2);
    overlay_nav(&o, OVN_UP);
    overlay_nav(&o, OVN_UP);
    overlay_nav(&o, OVN_OK);
    CHECK(!o.dd_open);
    CHECK_STR(overlay_value(&o, "video_aspect"), "original");
    overlay_nav(&o, OVN_OK);
    overlay_nav(&o, OVN_DOWN);
    overlay_nav(&o, OVN_BACK);   /* Esc closes the list, not the overlay */
    CHECK(!o.dd_open && o.open);
    CHECK_STR(overlay_value(&o, "video_aspect"), "original");

    /* rows don't wrap */
    for (int i = 0; i < 20; i++) overlay_nav(&o, OVN_DOWN);
    CHECK_STR(focused(&o)->id, "vsync");
    overlay_nav(&o, OVN_OK);
    CHECK_STR(overlay_value(&o, "video_vsync"), "0");

    /* closing with changes asks first; Cancel is focused and Esc cancels */
    overlay_nav(&o, OVN_BACK);
    CHECK(o.dlg == OVD_DISCARD && o.dlg_focus == 0 && o.open && o.ring);
    overlay_nav(&o, OVN_OK);
    CHECK(o.dlg == OVD_NONE && o.open && o.npending == 2);
    overlay_nav(&o, OVN_BACK);
    overlay_nav(&o, OVN_BACK);
    CHECK(o.dlg == OVD_NONE && o.open);
    overlay_nav(&o, OVN_BACK);
    overlay_nav(&o, OVN_RIGHT);
    overlay_nav(&o, OVN_OK);
    CHECK(!o.open && o.npending == 0);
    CHECK_STR(overlay_value(&o, "video_aspect"), "expand");

    /* the overlay comes back where it was; tabs wrap */
    overlay_open(&o);
    CHECK(o.tab == OV_TAB_VIDEO && strcmp(focused(&o)->id, "vsync") == 0);
    overlay_nav(&o, OVN_TAB_PREV);
    CHECK(o.tab == OV_TAB_SYSTEM);
    overlay_nav(&o, OVN_TAB_NEXT);
    overlay_nav(&o, OVN_TAB_NEXT);
    CHECK(o.tab == OV_TAB_AUDIO);

    /* a live setting is committed at once */
    applies = 0;
    overlay_nav(&o, OVN_LEFT);
    CHECK_STR(config_get(&c, "audio_volume", "?"), "75");
    CHECK(applies == 1 && o.npending == 0);
    for (int i = 0; i < 30; i++) overlay_nav(&o, OVN_LEFT);
    CHECK_STR(config_get(&c, "audio_volume", "?"), "0");

    /* Reset to defaults asks, then resets this tab */
    overlay_nav(&o, OVN_RESET);
    CHECK(o.dlg == OVD_RESET);
    overlay_nav(&o, OVN_RIGHT);
    overlay_nav(&o, OVN_OK);
    CHECK_STR(overlay_value(&o, "audio_volume"), "80");

    /* the System tab: Back to Launcher is hidden without a launcher; Quit confirms */
    overlay_goto(&o, OV_TAB_SYSTEM, 0, "quit");
    CHECK(visible_index(&o, "back_to_launcher") < 0 && visible_index(&o, "restart") == 1);
    CHECK_STR(focused(&o)->id, "quit");
    last_action[0] = 0;
    overlay_nav(&o, OVN_OK);
    CHECK(o.dlg == OVD_ACTION && o.dlg_danger);
    CHECK_STR(o.dlg_title, "Quit to desktop?");
    CHECK_STR(o.dlg_button, "Quit game");
    overlay_nav(&o, OVN_OK);   /* Enter on Cancel cancels */
    CHECK(o.dlg == OVD_NONE && last_action[0] == 0);
    overlay_nav(&o, OVN_OK);
    overlay_nav(&o, OVN_RIGHT);
    overlay_nav(&o, OVN_OK);
    CHECK_STR(last_action, "quit");
    /* Resume closes */
    overlay_goto(&o, OV_TAB_SYSTEM, 0, "resume");
    overlay_nav(&o, OVN_OK);
    CHECK(!o.open);

    overlay_free(&o);
    ov_def_free(&d);
    config_free(&c);
}

static void test_bindings(void)
{
    ov_def d;
    config c;
    overlay o;
    char label[64];
    open_overlay(&o, &d, &c);
    overlay_tick(&o, 1000);
    overlay_goto(&o, OV_TAB_CONTROLS, 0, "a");
    CHECK_STR(overlay_value(&o, "p1_key_a"), "Space");
    CHECK_STR(overlay_value(&o, "p2_key_a"), "");        /* keyboard defaults are player 1's */
    CHECK_STR(overlay_value(&o, "p2_pad_a"), "south");

    /* a key: the cell waits, takes the next key */
    overlay_nav(&o, OVN_OK);
    CHECK(overlay_capturing(&o) == 1);
    overlay_nav(&o, OVN_DOWN);   /* navigation is ignored while it waits */
    CHECK(overlay_capturing(&o) == 1 && strcmp(focused(&o)->id, "a") == 0);
    overlay_capture(&o, "Q");
    CHECK(!overlay_capturing(&o));
    CHECK_STR(config_get(&c, "p1_key_a", "?"), "Q");

    /* already used: confirm, and the other action is left unbound */
    overlay_nav(&o, OVN_DOWN);
    overlay_nav(&o, OVN_OK);
    overlay_capture(&o, "Q");
    CHECK(o.dlg == OVD_CONFLICT && strstr(o.dlg_body, "\"A button\"") != NULL);
    overlay_nav(&o, OVN_BACK);   /* cancelled: nothing moves */
    CHECK_STR(overlay_value(&o, "p1_key_b"), "Left Shift");
    overlay_nav(&o, OVN_OK);
    overlay_capture(&o, "Q");
    overlay_nav(&o, OVN_RIGHT);
    overlay_nav(&o, OVN_OK);
    CHECK_STR(overlay_value(&o, "p1_key_b"), "Q");
    CHECK_STR(overlay_value(&o, "p1_key_a"), "");
    overlay_key_label(overlay_value(&o, "p1_key_a"), label, sizeof label);
    CHECK_STR(label, "\xE2\x80\x94");

    /* the countdown is the only way out */
    overlay_nav(&o, OVN_OK);
    overlay_tick(&o, 1000 + OV_REBIND_MS - 1);
    CHECK(overlay_capturing(&o) == 1);
    overlay_tick(&o, 1000 + OV_REBIND_MS + 10);
    CHECK(!overlay_capturing(&o));
    CHECK_STR(overlay_value(&o, "p1_key_b"), "Q");

    /* the pad column takes pad inputs; a stick row takes a whole stick */
    overlay_nav(&o, OVN_RIGHT);
    CHECK(o.col == 1);
    overlay_nav(&o, OVN_OK);
    CHECK(overlay_capturing(&o) == 2);
    overlay_capture(&o, "north");
    CHECK_STR(overlay_value(&o, "p1_pad_b"), "north");
    overlay_goto(&o, OV_TAB_CONTROLS, 0, "stick");
    o.col = 0;
    overlay_nav(&o, OVN_OK);
    overlay_capture(&o, "Up");
    overlay_capture(&o, "Up");   /* the same key twice is ignored */
    CHECK(o.rb_step == 1);
    overlay_capture(&o, "Down");
    overlay_capture(&o, "Left");
    overlay_capture(&o, "Right");
    CHECK_STR(overlay_value(&o, "p1_key_stick"), "Up,Down,Left,Right");
    overlay_key_label(overlay_value(&o, "p1_key_stick"), label, sizeof label);
    CHECK_STR(label, "\xE2\x86\x91\xE2\x86\x90\xE2\x86\x93\xE2\x86\x92");   /* shown up, left, down, right */
    o.col = 1;
    overlay_nav(&o, OVN_OK);
    overlay_capture(&o, "south");   /* not a stick: still waiting */
    CHECK(overlay_capturing(&o) == 2);
    overlay_capture(&o, "stick_r_left");
    /* stick_r is used by C-Up..C-Right: confirming leaves the first of them unbound */
    CHECK(o.dlg == OVD_CONFLICT);
    overlay_nav(&o, OVN_RIGHT);
    overlay_nav(&o, OVN_OK);
    CHECK_STR(overlay_value(&o, "p1_pad_stick"), "stick_r");
    CHECK_STR(overlay_value(&o, "p1_pad_c_up"), "");

    overlay_key_label("W,S,A,D", label, sizeof label);
    CHECK_STR(label, "WASD");
    overlay_key_label("Left Shift", label, sizeof label);
    CHECK_STR(label, "Shift");
    overlay_key_label("Return", label, sizeof label);
    CHECK_STR(label, "Enter");

    overlay_free(&o);
    ov_def_free(&d);
    config_free(&c);
}

static void test_players(void)
{
    ov_def d;
    config c;
    overlay o;
    open_overlay(&o, &d, &c);
    overlay_goto(&o, OV_TAB_CONTROLS, 0, NULL);
    CHECK(ov_strip_shown(&o) && o.players == 1);
    /* the chips can be focused directly, for screenshots */
    overlay_goto(&o, -1, -1, "add_player");
    CHECK(o.zone == 1 && o.strip_focus == 1);
    overlay_goto(&o, -1, -1, "player_chips");
    CHECK(o.zone == 1 && o.strip_focus == 0);
    overlay_goto(&o, -1, -1, NULL);
    CHECK(o.zone == 0);
    /* Up from the first row goes to the chips; Left/Right move along them */
    overlay_nav(&o, OVN_UP);
    CHECK(o.zone == 1 && o.strip_focus == 0);
    overlay_nav(&o, OVN_RIGHT);   /* "Add player" */
    CHECK(o.strip_focus == 1 && o.player == 0);
    overlay_nav(&o, OVN_OK);
    CHECK(o.players == 2 && o.player == 1);
    CHECK_STR(config_get(&c, "players", "?"), "2");
    /* players 2+ have Remove player; Button prompts follow player 1 here */
    overlay_nav(&o, OVN_DOWN);
    CHECK(o.zone == 0);
    CHECK(o.vis[o.nvis - 1].kind == 1);
    {
        int i = visible_index(&o, "button_prompts");
        char label[96];
        CHECK(i >= 0 && ov_vis_disabled(&o, i) && !ov_vis_focusable(&o, i));
        ov_row_value_label(&o, ov_vis_row(&o, i), 1, label, sizeof label);
        CHECK_STR(label, "Same as Player 1");
    }
    /* a new player starts with no device ("auto" is player 1's alone) */
    CHECK_STR(overlay_value(&o, "p2_device"), "none");
    /* choosing a device another player has swaps the two; player 1 is never left with none */
    config_set(&c, "p1_device", "pad:a");
    o.focus = visible_index(&o, "input_device");
    overlay_nav(&o, OVN_OK);
    CHECK(o.dd_open);
    o.dd_sel = 1;   /* Pad A */
    overlay_nav(&o, OVN_OK);
    CHECK_STR(overlay_value(&o, "p2_device"), "pad:a");
    CHECK_STR(overlay_value(&o, "p1_device"), "auto");
    /* player 1 on "auto" taking player 2's pad leaves player 2 with none, not "auto" */
    config_set(&c, "p1_device", "auto");
    overlay_goto(&o, OV_TAB_CONTROLS, 0, "input_device");
    overlay_nav(&o, OVN_OK);
    o.dd_sel = 1;
    overlay_nav(&o, OVN_OK);
    CHECK_STR(overlay_value(&o, "p1_device"), "pad:a");
    CHECK_STR(overlay_value(&o, "p2_device"), "none");
    config_set(&c, "p1_device", "auto");
    config_set(&c, "p2_device", "pad:a");
    overlay_goto(&o, OV_TAB_CONTROLS, 1, "input_device");

    /* three players; removing player 2 moves player 3 up */
    overlay_nav(&o, OVN_UP);
    overlay_nav(&o, OVN_UP);
    CHECK(o.zone == 1);
    overlay_nav(&o, OVN_RIGHT);
    overlay_nav(&o, OVN_OK);
    CHECK(o.players == 3 && o.player == 2);
    config_set(&c, "p3_key_a", "M");
    config_set(&c, "p3_device", "pad:b");
    overlay_goto(&o, OV_TAB_CONTROLS, 1, NULL);
    CHECK(o.player == 1);
    o.focus = o.nvis - 1;
    overlay_nav(&o, OVN_OK);
    CHECK(o.dlg == OVD_REMOVE_PLAYER && o.dlg_danger);
    overlay_nav(&o, OVN_RIGHT);
    overlay_nav(&o, OVN_OK);
    CHECK(o.players == 2 && o.player == 1);
    CHECK_STR(overlay_value(&o, "p2_key_a"), "M");
    CHECK_STR(overlay_value(&o, "p2_device"), "pad:b");
    CHECK_STR(config_get(&c, "p3_key_a", "gone"), "gone");

    /* prompts: the keyboard, then a pad of the family played last, unless forced */
    config_set(&c, "p1_prompts", "xbox");
    overlay_input_device(&o, false, UIP_FAMILY_PLAYSTATION);
    CHECK(o.family == UIP_FAMILY_XBOX);   /* Button prompts set to Xbox forces them */
    config_set(&c, "p1_prompts", "auto");
    overlay_input_device(&o, false, UIP_FAMILY_PLAYSTATION);
    CHECK(o.family == UIP_FAMILY_PLAYSTATION);
    overlay_input_device(&o, true, 0);
    CHECK(o.family == UIP_FAMILY_KEYBOARD);
    CHECK(ov_binding_family(&o, 0) == UIP_FAMILY_PLAYSTATION);

    overlay_free(&o);
    ov_def_free(&d);
    config_free(&c);
}

static void click(overlay *o, int kind, int a)
{
    for (int i = 0; i < o->nhits; i++)
        if (o->hits[i].kind == kind && o->hits[i].a == a) {
            overlay_mouse_button(o, o->hits[i].x + o->hits[i].w / 2, o->hits[i].y + o->hits[i].h / 2, true);
            overlay_mouse_button(o, o->hits[i].x + o->hits[i].w / 2, o->hits[i].y + o->hits[i].h / 2, false);
            return;
        }
    fprintf(stderr, "no hit %d/%d\n", kind, a);
    g_failures++;
}

static void test_drawing(void)
{
    static const int sizes[][2] = {{1920, 1080}, {3840, 2160}, {480, 272}, {945, 661}, {944, 661}, {1280, 720}, {320, 200}};
    ov_def d;
    config c;
    overlay o;
    canvas cv;
    open_overlay(&o, &d, &c);
    config_set(&c, "players", "3");
    overlay_free(&o);
    {
        ov_host h;
        memset(&h, 0, sizeof h);
        h.list = t_list;
        h.has_action = t_has_action;
        h.action = t_action;
        overlay_init(&o, &d, &h, &c);
    }
    overlay_open(&o);
    for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++) {
        CHECK(canvas_init(&cv, sizes[s][0], sizes[s][1]));
        for (int t = 0; t < OV_TABS; t++) {
            overlay_goto(&o, t, t == OV_TAB_CONTROLS ? 1 : 0, NULL);
            canvas_clear(&cv, ui_rgb(255, 0, 255));
            overlay_draw(&o, &cv);
            CHECK(o.nhits > 4);
            /* the full panel down to 945 x 661, then the compact one */
            CHECK(o.compact == (sizes[s][0] < 945 || sizes[s][1] < 661));
            CHECK(sizes[s][0] != 3840 || o.scale == 2.0f);
        }
        /* the open states draw too: a dropdown, a confirmation, a binding waiting */
        overlay_goto(&o, OV_TAB_VIDEO, 0, "aspect");
        overlay_nav(&o, OVN_OK);
        overlay_draw(&o, &cv);
        CHECK(o.dd_open);
        overlay_nav(&o, OVN_BACK);
        overlay_goto(&o, OV_TAB_SYSTEM, 0, "quit");
        overlay_nav(&o, OVN_OK);
        overlay_draw(&o, &cv);
        overlay_nav(&o, OVN_BACK);
        overlay_goto(&o, OV_TAB_CONTROLS, 0, "stick");
        overlay_nav(&o, OVN_OK);
        overlay_draw(&o, &cv);
        overlay_tick(&o, o.now + OV_REBIND_MS + 1);
        canvas_free(&cv);
    }

    /* as a layer (what the window shows): the same hits, and the same picture once laid over the
       dim, to within rounding; only the panel's part of the window is kept */
    for (size_t s = 0; s < 3; s++) {
        static const int lsizes[][2] = {{1920, 1080}, {2560, 1440}, {480, 272}};
        int W = lsizes[s][0], H = lsizes[s][1], worst = 0, nhits;
        ov_hit hits[OV_MAX_HITS];
        ov_layer at;
        canvas full, layer;
        overlay_goto(&o, OV_TAB_CONTROLS, 0, NULL);
        CHECK(canvas_init(&full, W, H));
        canvas_clear(&full, ui_rgb(255, 0, 255));
        overlay_draw(&o, &full);
        nhits = o.nhits;
        memcpy(hits, o.hits, sizeof hits);
        overlay_layer(&o, W, H, &at);
        CHECK(at.x >= 0 && at.y >= 0 && at.x + at.w <= W && at.y + at.h <= H);
        if (W == 1920) CHECK((size_t)at.w * at.h * 10 < (size_t)W * H * 3);   /* the panel only: about 24% at 1080p */
        CHECK(canvas_init(&layer, at.w, at.h));
        overlay_draw_layer(&o, &layer, W, H, at.x, at.y);
        CHECK(o.nhits == nhits);
        for (int i = 0; i < nhits && i < o.nhits; i++)
            CHECK(o.hits[i].kind == hits[i].kind && o.hits[i].a == hits[i].a && fabsf(o.hits[i].x - hits[i].x) < 0.01f &&
                  fabsf(o.hits[i].y - hits[i].y) < 0.01f && fabsf(o.hits[i].w - hits[i].w) < 0.01f);
        /* the window's frame: magenta, the dim, then the layer */
        {
            canvas win;
            CHECK(canvas_init(&win, W, H));
            canvas_clear(&win, ui_rgb(255, 0, 255));
            if (at.dim_a) canvas_round_rect(&win, 0, 0, (float)W, (float)H, 0, ui_rgba(at.dim_r, at.dim_g, at.dim_b, at.dim_a));
            for (int y = 0; y < at.h; y++)
                for (int x = 0; x < at.w; x++) {
                    const uint8_t *p = layer.px + ((size_t)y * at.w + x) * 4;
                    canvas_blend(&win, at.x + x, at.y + y, ui_rgb(p[0], p[1], p[2]), p[3] / 255.0f);
                }
            for (size_t i = 0; i < (size_t)W * H * 4; i++) {
                int dv = abs(win.px[i] - full.px[i]);
                if (dv > worst) worst = dv;
            }
            canvas_free(&win);
        }
        CHECK(worst <= 3);
        canvas_free(&layer);
        canvas_free(&full);
    }

    /* the mouse: a tab, a segment, the close button */
    CHECK(canvas_init(&cv, 1920, 1080));
    overlay_goto(&o, OV_TAB_VIDEO, 0, NULL);
    overlay_draw(&o, &cv);
    click(&o, HIT_TAB, OV_TAB_GAME);
    CHECK(o.tab == OV_TAB_GAME);
    overlay_draw(&o, &cv);
    click(&o, HIT_SEGMENT, visible_index(&o, "invert_camera"));
    CHECK_STR(overlay_value(&o, "game_invert_camera"), "off");
    CHECK(!o.ring);   /* a click hides the focus ring */
    overlay_draw(&o, &cv);
    /* hover brightens a row and never moves the focus (the ring) */
    {
        int f = o.focus;
        for (int k = 0; k < o.nhits; k++)
            if (o.hits[k].kind == HIT_ROW && o.hits[k].a != f && ov_vis_focusable(&o, o.hits[k].a)) {
                overlay_mouse_move(&o, o.hits[k].x + 2, o.hits[k].y + 2);
                CHECK(o.focus == f && ov_hovered(&o, HIT_ROW, o.hits[k].a));
                break;
            }
    }
    {
        int i = visible_index(&o, "invert_camera");
        for (int k = o.nhits - 1; k >= 0; k--)
            if (o.hits[k].kind == HIT_SEGMENT && o.hits[k].a == i && o.hits[k].b == 3) {
                overlay_mouse_button(&o, o.hits[k].x + 2, o.hits[k].y + 2, true);
                break;
            }
        CHECK_STR(overlay_value(&o, "game_invert_camera"), "both");
    }
    overlay_draw(&o, &cv);
    click(&o, HIT_CLOSE, 0);
    CHECK(o.dlg == OVD_DISCARD && !o.ring);   /* a change waits; a click opened it: no ring */
    overlay_nav(&o, OVN_RIGHT);
    CHECK(o.ring && o.dlg_focus == 0);   /* the first arrow shows it, on Cancel */
    overlay_draw(&o, &cv);
    click(&o, HIT_DIALOG_BUTTON, 1);
    CHECK(!o.open);
    canvas_free(&cv);

    overlay_free(&o);
    ov_def_free(&d);
    config_free(&c);
}

/* A text row (typing, Backspace by whole characters, ASCII only, Enter keeps, Esc drops, empty is
   the default) and a dropdown with both a runtime list and choices of its own (the list in the
   overlay, its own choices when the host has none and in RecompLauncher's settings). */
static int t_rates(void *user, const char *source, int player, ov_choice *out, int cap)
{
    (void)user;
    (void)player;
    (void)cap;
    if (strcmp(source, "rates") != 0) return 0;
    snprintf(out[0].label, sizeof out[0].label, "Original (30 FPS)");
    snprintf(out[0].value, sizeof out[0].value, "0");
    snprintf(out[1].label, sizeof out[1].label, "60 FPS");
    snprintf(out[1].value, sizeof out[1].value, "60");
    return 2;
}

static void test_text_rows(void)
{
    static const char json[] =
        "{\"header\": {\"title\": \"T\"}, \"tabs\": {\"game\": ["
        " {\"type\": \"text\", \"id\": \"name\", \"label\": \"Player name\", \"ini\": \"player_name\","
        "  \"default\": \"Player\", \"max\": 8, \"ascii\": true},"
        " {\"type\": \"dropdown\", \"id\": \"rate\", \"label\": \"Frame rate\", \"ini\": \"rate\", \"default\": \"0\","
        "  \"source\": \"rates\", \"choices\": [{\"label\": \"Original\", \"value\": \"0\"}, {\"label\": \"120 FPS\", \"value\": \"120\"}]}]}}";
    ov_def d;
    config c;
    overlay o;
    ov_host h;
    ov_choice ch[OV_MAX_LIST];
    char err[256], out[4096], label[96];
    CHECK(ov_def_load(&d, json, sizeof json - 1, err, sizeof err));
    CHECK(d.rows[0].type == OVR_TEXT && d.rows[0].ascii && (int)d.rows[0].max == 8 && !d.rows[0].launcher);
    CHECK(ov_def_manifest_settings(&d, out, sizeof out, 0));
    CHECK(strstr(out, "player_name") == NULL && strstr(out, "{\"label\": \"120 FPS\", \"set\": {\"rate\": \"120\"}}") != NULL);

    memset(&h, 0, sizeof h);
    config_init(&c);
    overlay_init(&o, &d, &h, &c);
    overlay_open(&o);
    CHECK(ov_row_choices(&o, &d.rows[1], 0, ch, OV_MAX_LIST) == 2 && strcmp(ch[1].value, "120") == 0);   /* no host list */
    h.list = t_rates;
    overlay_init(&o, &d, &h, &c);
    overlay_open(&o);
    CHECK(ov_row_choices(&o, &d.rows[1], 0, ch, OV_MAX_LIST) == 2 && strcmp(ch[1].value, "60") == 0);
    ov_row_value_label(&o, &d.rows[1], 0, label, sizeof label);
    CHECK_STR(label, "Original (30 FPS)");

    CHECK(strcmp(focused(&o)->id, "name") == 0 && !overlay_editing(&o));
    overlay_nav(&o, OVN_OK);
    CHECK(overlay_editing(&o) && strcmp(o.ed_buf, "Player") == 0);
    for (int i = 0; i < 6; i++) overlay_text_backspace(&o);
    overlay_text(&o, "Abé" "cdefghij");   /* the accented letter isn't ASCII; 8 bytes at most */
    CHECK_STR(o.ed_buf, "Abcdefgh");
    overlay_nav(&o, OVN_DOWN);                  /* ignored while typing */
    CHECK(overlay_editing(&o));
    overlay_nav(&o, OVN_BACK);                  /* Esc drops it */
    CHECK(!overlay_editing(&o) && strcmp(overlay_value(&o, "player_name"), "Player") == 0);
    overlay_nav(&o, OVN_OK);
    overlay_text_backspace(&o);
    overlay_text(&o, "s");
    overlay_nav(&o, OVN_OK);                    /* Enter keeps it, waiting for Apply */
    CHECK(!overlay_editing(&o) && strcmp(overlay_value(&o, "player_name"), "Playes") == 0 && o.npending == 1);
    overlay_nav(&o, OVN_OK);
    while (o.ed_buf[0]) overlay_text_backspace(&o);
    overlay_nav(&o, OVN_OK);                    /* empty: the default again, nothing pending */
    CHECK(strcmp(overlay_value(&o, "player_name"), "Player") == 0 && o.npending == 0);

    /* UTF-8 rows keep whole characters */
    d.rows[0].ascii = false;
    overlay_nav(&o, OVN_OK);
    overlay_text(&o, "é");
    CHECK_STR(o.ed_buf, "Playeré");
    overlay_text(&o, "é");               /* would pass 8 bytes */
    CHECK_STR(o.ed_buf, "Playeré");
    overlay_text_backspace(&o);
    CHECK_STR(o.ed_buf, "Player");
    overlay_close(&o);
    CHECK(!overlay_editing(&o));
    overlay_free(&o);
    config_free(&c);
    ov_def_free(&d);
}

int main(void)
{
    test_definition();
    test_text_rows();
    test_values();
    test_bindings();
    test_players();
    test_drawing();
    TEST_DONE();
}
