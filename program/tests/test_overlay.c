/* The in-game overlay (no SDL) with Penguin Explosion's own program/overlay.json: the settings keep
   0.1's ini keys and defaults, the game's lists and texts come from the host, the Player name row
   types, every tab draws at every size; then launcher/settings.c (reading the ini, moving 0.1's key
   bindings, the language pick) and the game's page of choices (its save slots). */
#include "test.h"

#include "launcher/choice_page.h"
#include "launcher/settings.h"
#include "ui/overlay.h"
#include "ui/overlay_internal.h"
#include "ui/ui_prompts.h"

extern const char pen_overlay_json[];
extern const size_t pen_overlay_json_len;

static char last_action[64];

static int t_list(void *user, const char *source, int player, ov_choice *out, int cap)
{
    (void)user;
    (void)player;
    (void)cap;
    if (strcmp(source, "languages") == 0) {   /* a version with English (US) and French */
        snprintf(out[0].label, sizeof out[0].label, "English (US)");
        snprintf(out[0].value, sizeof out[0].value, "1");
        snprintf(out[1].label, sizeof out[1].label, "French");
        snprintf(out[1].value, sizeof out[1].value, "2");
        return 2;
    }
    if (strcmp(source, "frame_rates") == 0) {
        snprintf(out[0].label, sizeof out[0].label, "Original (30 FPS)");
        snprintf(out[0].value, sizeof out[0].value, "0");
        snprintf(out[1].label, sizeof out[1].label, "60 FPS");
        snprintf(out[1].value, sizeof out[1].value, "60");
        return 2;
    }
    return -1;
}

static bool t_text(void *user, const char *source, char *out, size_t cap)
{
    (void)user;
    snprintf(out, cap, "%s", strcmp(source, "recompile_state") == 0 ? "Native code loaded for 1 of 1 modules." : "-");
    return true;
}

static bool t_has_action(void *user, const char *action)
{
    (void)user;
    return strcmp(action, "launcher") != 0;
}

static void t_action(void *user, const char *action, int player)
{
    (void)user;
    (void)player;
    snprintf(last_action, sizeof last_action, "%s", action);
}

static void open_overlay(overlay *o, ov_def *d, config *c)
{
    char err[256] = "";
    ov_host h;
    CHECK(ov_def_load(d, pen_overlay_json, pen_overlay_json_len, err, sizeof err));
    if (err[0]) fprintf(stderr, "overlay.json: %s\n", err);
    memset(&h, 0, sizeof h);
    h.list = t_list;
    h.text = t_text;
    h.has_action = t_has_action;
    h.action = t_action;
    config_init(c);
    overlay_init(o, d, &h, c);
    overlay_open(o);
}

static void test_definition(void)
{
    /* every 0.1 setting, under the same ini key with the same default */
    static const char *const kept[][2] = {
        {"video_fullscreen", "0"}, {"video_vsync", "1"}, {"video_smooth", "1"}, {"video_scale", "1"},
        {"video_improved_fonts", "1"}, {"video_sharp_sprites", "0"}, {"video_frame_rate", "0"}, {"video_aspect", "0"},
        {"audio_volume", "100"}, {"controls_button_style", "0"}, {"game_language", "1"}, {"game_docked", "1"},
        {"player_name", "Player"}, {"recomp_native", "1"},
        /* the keyboard as 0.1 had it, and the pad by position as a Switch controller */
        {"p1_key_up", "Up"}, {"p1_key_a", "X"}, {"p1_key_b", "Z"}, {"p1_key_plus", "Return"}, {"p1_key_minus", "Backspace"},
        {"p1_pad_a", "east"}, {"p1_pad_b", "south"}, {"p1_pad_zl", "lt"}, {"p1_pad_plus", "start"}};
    ov_def d;
    config c;
    overlay o;
    char out[8192];
    open_overlay(&o, &d, &c);
    CHECK_STR(d.initials, "NS");
    CHECK_STR(d.title, "Penguin Explosion");
    CHECK(d.pauses && d.max_players == 1);
    for (size_t i = 0; i < sizeof kept / sizeof kept[0]; i++) {
        CHECK(ov_def_find_ini(&d, kept[i][0], NULL) != NULL);
        CHECK_STR(overlay_value(&o, kept[i][0]), kept[i][1]);
    }
    /* the action ids launcher/settings.c reads the bindings by */
    for (int i = 0; i < 14; i++) {
        char k[32];
        snprintf(k, sizeof k, "p1_key_%s", settings_action_ids[i]);
        CHECK(ov_def_find_ini(&d, k, NULL) != NULL);
    }
    /* no Resolution or Input device row; Back to Launcher only when started from the launcher */
    CHECK(ov_def_find_ini(&d, "video_resolution", NULL) == NULL && ov_def_find_ini(&d, "p1_device", NULL) == NULL);
    /* RecompLauncher: the same keys, and none of the in-game-only rows */
    CHECK(ov_def_manifest_settings(&d, out, sizeof out, 0));
    CHECK(strstr(out, "\"video_aspect\"") && strstr(out, "\"audio_volume\"") && strstr(out, "\"recomp_native\""));
    CHECK(!strstr(out, "player_name") && !strstr(out, "game_language"));
    overlay_free(&o);
    config_free(&c);
    ov_def_free(&d);
}

static void test_rows(void)
{
    ov_def d;
    config c;
    overlay o;
    ov_choice ch[OV_MAX_LIST];
    char label[96];
    open_overlay(&o, &d, &c);
    /* the game's lists: its own languages, its own frame rate */
    overlay_goto(&o, OV_TAB_GAME, 0, "language");
    CHECK(ov_row_choices(&o, ov_vis_row(&o, o.focus), 0, ch, OV_MAX_LIST) == 2 && strcmp(ch[1].label, "French") == 0);
    overlay_goto(&o, OV_TAB_VIDEO, 0, "framerate");
    ov_row_value_label(&o, ov_vis_row(&o, o.focus), 0, label, sizeof label);
    CHECK_STR(label, "Original (30 FPS)");
    /* Improved fonts and Sprite filter show only at High */
    overlay_goto(&o, OV_TAB_VIDEO, 0, "fonts");
    CHECK(strcmp(ov_vis_row(&o, o.focus)->id, "fonts") != 0);
    config_set(&c, "video_scale", "2");
    overlay_close(&o);
    overlay_open(&o);
    overlay_goto(&o, OV_TAB_VIDEO, 0, "fonts");
    CHECK(strcmp(ov_vis_row(&o, o.focus)->id, "fonts") == 0);
    /* the player's name, typed */
    overlay_goto(&o, OV_TAB_GAME, 0, "player");
    overlay_nav(&o, OVN_OK);
    CHECK(overlay_editing(&o));
    overlay_text(&o, "s");
    overlay_nav(&o, OVN_OK);
    overlay_nav(&o, OVN_APPLY);
    CHECK_STR(config_get(&c, "player_name", ""), "Players");
    /* System: Restart is there, Back to Launcher isn't */
    overlay_goto(&o, OV_TAB_SYSTEM, 0, "restart");
    CHECK(strcmp(ov_vis_row(&o, o.focus)->id, "restart") == 0);
    overlay_nav(&o, OVN_OK);   /* its confirmation, on Cancel */
    CHECK(o.dlg == OVD_ACTION);
    overlay_nav(&o, OVN_RIGHT);
    overlay_nav(&o, OVN_OK);
    CHECK_STR(last_action, "restart");
    overlay_free(&o);
    config_free(&c);
    ov_def_free(&d);
}

static void test_drawing(void)
{
    static const int sizes[][2] = {{1280, 720}, {1920, 1080}, {3840, 2160}, {1680, 720}, {1920, 540}, {640, 360}};
    ov_def d;
    config c;
    overlay o;
    canvas cv;
    open_overlay(&o, &d, &c);
    for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++) {
        CHECK(canvas_init(&cv, sizes[s][0], sizes[s][1]));
        for (int t = 0; t < OV_TABS; t++) {
            overlay_goto(&o, t, 0, NULL);
            canvas_clear(&cv, ui_rgb(255, 0, 255));
            overlay_draw(&o, &cv);
            CHECK(o.nhits > 4);
        }
        canvas_free(&cv);
    }
    overlay_free(&o);
    config_free(&c);
    ov_def_free(&d);
}

/* The mouse: hover brightens a row and never moves the focus; a click hides the focus ring, which comes
   back with the first key or pad press. */
static void test_mouse(void)
{
    ov_def d;
    config c;
    overlay o;
    canvas cv;
    int f, hovered = 0;
    open_overlay(&o, &d, &c);
    CHECK(canvas_init(&cv, 1920, 1080));
    overlay_goto(&o, OV_TAB_VIDEO, 0, NULL);
    CHECK(o.ring);
    overlay_draw(&o, &cv);
    f = o.focus;
    for (int k = 0; k < o.nhits; k++)
        if (o.hits[k].kind == HIT_ROW && o.hits[k].a != f && ov_vis_focusable(&o, o.hits[k].a)) {
            overlay_mouse_move(&o, o.hits[k].x + 2, o.hits[k].y + 2);
            CHECK(o.focus == f && ov_hovered(&o, HIT_ROW, o.hits[k].a));
            hovered = 1;
            break;
        }
    CHECK(hovered);
    for (int k = 0; k < o.nhits; k++)
        if (o.hits[k].kind == HIT_TAB && o.hits[k].a == OV_TAB_GAME) {
            overlay_mouse_button(&o, o.hits[k].x + 2, o.hits[k].y + 2, true);
            break;
        }
    CHECK(o.tab == OV_TAB_GAME && !o.ring);
    f = o.focus;
    overlay_nav(&o, OVN_DOWN);
    CHECK(o.ring && o.focus == f);   /* the first press only shows the ring */
    overlay_nav(&o, OVN_DOWN);
    CHECK(o.focus != f);
    canvas_free(&cv);
    overlay_free(&o);
    config_free(&c);
    ov_def_free(&d);
}

static void test_settings(void)
{
    config c;
    game_settings s;
    config_init(&c);
    settings_read(&c, &s);   /* nothing set: the defaults */
    CHECK(!s.fullscreen && s.vsync && s.smooth && s.scale == 1 && s.improved_fonts && !s.sharp_sprites);
    CHECK(s.frame_rate == 0 && s.aspect == 0 && s.volume == 100 && s.button_style == 0 && s.language == 1);
    CHECK(s.docked && strcmp(s.player, "Player") == 0 && s.native);
    config_set(&c, "video_scale", "4");      /* 3x and 4x were dropped: High */
    config_set(&c, "video_frame_rate", "90");
    config_set(&c, "video_aspect", "7");
    config_set(&c, "audio_volume", "130");
    config_set(&c, "player_name", "");
    settings_read(&c, &s);
    CHECK(s.scale == 2 && s.frame_rate == 0 && s.aspect == 0 && s.volume == 100 && strcmp(s.player, "Player") == 0);

    /* 0.1's bindings move to the overlay's keys once; one set since stays */
    config_set(&c, "key_a", "K");
    config_set(&c, "key_b", "(none)");
    config_set(&c, "key_up", "W");
    config_set(&c, "p1_key_up", "I");
    CHECK(settings_migrate_keys(&c));
    CHECK_STR(config_get(&c, "p1_key_a", ""), "K");
    CHECK(config_get(&c, "p1_key_b", NULL) == NULL);
    CHECK_STR(config_get(&c, "p1_key_up", ""), "I");
    CHECK(config_get(&c, "key_a", NULL) == NULL && config_get(&c, "key_up", NULL) == NULL);
    CHECK(!settings_migrate_keys(&c));
    config_free(&c);

    CHECK(settings_language_pick(1, 1u << 1 | 1u << 2) == 1);
    CHECK(settings_language_pick(4, 1u << 2 | 1u << 3) == 2);   /* no English (US): its first */
    CHECK(settings_language_pick(4, 1u << 1 | 1u << 3) == 1);   /* German missing: English (US) */
    CHECK(settings_language_pick(4, 0) == 4 && settings_language_pick(99, 0) == 1);   /* unknown: as set */
}

static void test_choice_page(void)
{
    /* the game's page of choices (its save slots), in the overlay's look: moving, scrolling, choosing,
       closing, the entry's lines on one line, drawn at every size */
    static const int sizes[][2] = {{1280, 720}, {1920, 1080}, {3840, 2160}, {640, 360}, {1920, 540}};
    static web_choices wc;
    static choice_page p;
    canvas c;
    ov_layer l;
    wc.count = 12;
    for (int k = 0; k < wc.count; k++) {
        snprintf(wc.title[k], sizeof wc.title[k], "Slot %d", k + 1);
        snprintf(wc.text[k], sizeof wc.text[k], "Stage %d\n(%d hours left)\nScore %d\n\n\n", k, 10 - k % 10, k * 100);
    }
    memset(&p, 0, sizeof p);
    choice_page_open(&p, &wc);
    snprintf(p.initials, sizeof p.initials, "NS");
    snprintf(p.title, sizeof p.title, "Penguin Explosion");
    CHECK(p.dirty);
    CHECK(choice_page_input(&p, CHOICE_UP) == CHOICE_NONE && p.sel == 0 && p.scroll == 0);
    for (int k = 0; k < 20; k++) choice_page_input(&p, CHOICE_DOWN);
    CHECK(p.sel == 11 && p.scroll > 0);   /* the last card scrolled into view */
    for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; s++) {
        choice_page_layer(sizes[s][0], sizes[s][1], &l);
        CHECK(l.w > 0 && l.h > 0 && l.x >= 0 && l.y >= 0 && l.x + l.w <= sizes[s][0] && l.y + l.h <= sizes[s][1]);
        CHECK(l.dim_a > 0);
        CHECK(canvas_init(&c, l.w, l.h));
        canvas_clear(&c, ui_rgba(0, 0, 0, 0));
        p.family = s % 2 ? UIP_FAMILY_SWITCH : UIP_FAMILY_KEYBOARD;
        p.pad_ok = UIP_PAD_EAST;
        p.pad_back = UIP_PAD_SOUTH;
        choice_page_draw(&p, &c, sizes[s][0], sizes[s][1]);
        CHECK(!p.dirty);
        CHECK(c.px[((size_t)(l.h / 2) * (size_t)l.w + (size_t)(l.w / 2)) * 4 + 3] > 0);   /* the panel is there */
        canvas_free(&c);
    }
    CHECK(choice_page_input(&p, CHOICE_OK) == 11);
    CHECK(choice_page_input(&p, CHOICE_BACK) == CHOICE_CLOSED);
    /* the mouse, at 1080p (the panel at 535, 243, 1x): the wheel scrolls to the top, hovering the
       second card focuses it, a click chooses it; the close button goes back; outside the panel nothing */
    CHECK(choice_page_mouse(&p, 1920, 1080, 10, 10, false, false, 40) == CHOICE_NONE && p.scroll == 0);
    CHECK(choice_page_mouse(&p, 1920, 1080, 535 + 300, 243 + 106 + 76 + 30, true, false, 0) == CHOICE_NONE && p.sel == 1);
    CHECK(choice_page_mouse(&p, 1920, 1080, 535 + 300, 243 + 106 + 76 + 30, false, true, 0) == 1);
    CHECK(choice_page_mouse(&p, 1920, 1080, 535 + 300, 243 + 106 + 70, true, true, 0) == CHOICE_NONE);   /* between cards */
    CHECK(choice_page_mouse(&p, 1920, 1080, 535 + 850 - 34, 243 + 34, true, false, 0) == CHOICE_NONE && p.hover_close);
    CHECK(choice_page_mouse(&p, 1920, 1080, 535 + 850 - 34, 243 + 34, false, true, 0) == CHOICE_CLOSED);
    CHECK(choice_page_mouse(&p, 1920, 1080, 100, 100, true, true, 0) == CHOICE_NONE);
    CHECK(choice_page_mouse(&p, 1920, 1080, 10, 10, false, false, -100) == CHOICE_NONE && p.scroll > 0);   /* down to the end */
    for (int k = 0; k < 20; k++) choice_page_input(&p, CHOICE_UP);
    CHECK(p.sel == 0 && p.scroll == 0);
    wc.count = 0;   /* nothing to choose: OK closes */
    choice_page_open(&p, &wc);
    CHECK(choice_page_input(&p, CHOICE_OK) == CHOICE_CLOSED);
}

int main(void)
{
    test_definition();
    test_rows();
    test_drawing();
    test_mouse();
    test_settings();
    test_choice_page();
    TEST_DONE();
}
