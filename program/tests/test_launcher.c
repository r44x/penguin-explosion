/* The launcher (no SDL): the launcher section of overlay.json, cartridges (release keys, newest first,
   the picked version), the actions of each state, navigation and requests, dropdowns writing the ini,
   the quit confirmation, the mouse, the picture file, drawing at several sizes, and the generic
   cartridge when nothing is found. Made-up entries
   only: no game data. */
#include "test.h"

#include "launcher/launcher_ui.h"
#include "ui/ui_image.h"
#include "ui/ui_text.h"

static const char def_json[] =
    "{\"header\": {\"initials\": \"TG\", \"game\": \"Game\", \"title\": \"Test\"},"
    " \"launcher\": {\"console\": \"Console\", \"title\": \"Full Title\", \"facts\": [\"product_code\", \"version\"], \"actions\": [\"language\", \"mode\"]},"
    " \"tabs\": {\"game\": ["
    "  {\"type\": \"dropdown\", \"id\": \"language\", \"label\": \"Language\", \"ini\": \"game_language\", \"default\": \"en\","
    "   \"choices\": [{\"label\": \"English\", \"value\": \"en\"}, {\"label\": \"Deutsch\", \"value\": \"de\"}]},"
    "  {\"type\": \"segmented\", \"id\": \"mode\", \"label\": \"Mode\", \"ini\": \"game_mode\", \"default\": \"a\","
    "   \"choices\": [{\"label\": \"A\", \"value\": \"a\"}, {\"label\": \"B\", \"value\": \"b\"}]},"
    "  {\"type\": \"toggle\", \"id\": \"flag\", \"label\": \"Flag\", \"ini\": \"game_flag\", \"default\": \"0\"}"
    " ]}}";

static lv_entry make(const char *id, const char *release, const char *version, int order, int state)
{
    lv_entry e;
    memset(&e, 0, sizeof e);
    snprintf(e.id, sizeof e.id, "%s", id);
    snprintf(e.release, sizeof e.release, "%s", release);
    snprintf(e.name, sizeof e.name, "Game %s", release);
    snprintf(e.version, sizeof e.version, "%s", version);
    snprintf(e.format, sizeof e.format, "ISO");
    snprintf(e.region, sizeof e.region, "Europe");
    e.order = order;
    e.state = state;
    e.pic_w = 4;
    e.pic_h = 3;
    return e;
}

static int kinds(const lnc *l, int *out)
{
    for (int i = 0; i < l->nacts; i++) out[i] = l->acts[i].kind;
    return l->nacts;
}

static void test_definition(void)
{
    ov_def d;
    char err[256];
    static const char bad_action[] =
        "{\"header\": {\"title\": \"T\"}, \"launcher\": {\"actions\": [\"flag\"]},"
        " \"tabs\": {\"game\": [{\"type\": \"toggle\", \"id\": \"flag\", \"label\": \"F\", \"ini\": \"f\", \"default\": \"0\"}]}}";
    static const char bad_fact[] = "{\"header\": {\"title\": \"T\"}, \"launcher\": {\"facts\": [\"colour\"]}, \"tabs\": {}}";
    static const char none[] = "{\"header\": {\"title\": \"T\"}, \"tabs\": {}}";
    CHECK(ov_def_load(&d, def_json, sizeof def_json - 1, err, sizeof err));
    CHECK(d.lnc_nfacts == 2);
    CHECK_STR(d.lnc_facts[1], "version");
    CHECK(d.lnc_nactions == 2);
    CHECK_STR(d.lnc_console, "Console");
    CHECK_STR(d.lnc_title, "Full Title");
    CHECK(ov_def_find_id(&d, "mode") != NULL);
    ov_def_free(&d);
    /* only dropdowns and segmented rows fit in the action row */
    CHECK(!ov_def_load(&d, bad_action, sizeof bad_action - 1, err, sizeof err));
    CHECK(strstr(err, "flag") != NULL);
    CHECK(!ov_def_load(&d, bad_fact, sizeof bad_fact - 1, err, sizeof err));
    /* no section: the four facts of the boards, no options */
    CHECK(ov_def_load(&d, none, sizeof none - 1, err, sizeof err));
    CHECK(d.lnc_nfacts == 4 && d.lnc_nactions == 0);
    CHECK_STR(d.lnc_facts[0], "product_code");
    ov_def_free(&d);
}

static void test_cartridges(const ov_def *d)
{
    static lnc l;
    config cfg;
    lv_entry in[6];
    int k[LNC_MAX_ACTIONS];
    char id[48];
    config_init(&cfg);
    in[0] = make("a-1.0", "a", "1.0", 1, LV_READY);
    in[1] = make("b-1.0", "b", "1.0", 1, LV_CANT_RECOMPILE);
    in[2] = make("a-1.2", "a", "1.2", 3, LV_READY);
    in[3] = make("a-1.1", "a", "1.1", 2, LV_NOT_RECOMPILED);
    in[4] = make("c-1.0", "c", "1.0", 1, LV_CANT_RECOMPILE);
    in[5] = make("d-1.0", "d", "1.0", 1, LV_NOT_FOUND);
    lnc_init(&l, d, &cfg, NULL);
    lnc_set_entries(&l, in, 6);
    /* one cartridge per release, in the provider's order, its versions newest first; a version not
       found has none, and no generic cartridge while something is found */
    CHECK(l.ncarts == 3 && !l.generic);
    CHECK(l.carts[0].count == 3);
    CHECK_STR(l.entries[l.carts[0].first].id, "a-1.2");
    CHECK_STR(l.entries[l.carts[0].first + 2].id, "a-1.0");
    CHECK_STR(lnc_current(&l)->id, "a-1.2");

    /* Ready: Play, the Version dropdown (three versions), the two options */
    CHECK(kinds(&l, k) == 4);
    CHECK(k[0] == LNA_PLAY && k[1] == LNA_VERSION && k[2] == LNA_OPTION && k[3] == LNA_OPTION);

    /* Enter on a cartridge does its main action */
    lnc_nav(&l, LNN_OK);
    CHECK(lnc_take_request(&l, id, sizeof id) == LNR_PLAY);
    CHECK_STR(id, "a-1.2");
    CHECK(lnc_take_request(&l, id, sizeof id) == LNR_NONE);

    /* down to the actions, right to Version, pick 1.1: the ini remembers it, and the state follows */
    lnc_nav(&l, LNN_DOWN);
    CHECK(l.zone == 1 && l.act == 0);
    lnc_nav(&l, LNN_RIGHT);
    lnc_nav(&l, LNN_OK);
    CHECK(l.dd_open && l.dd_count == 3 && l.dd_sel == 0);
    lnc_nav(&l, LNN_DOWN);
    lnc_nav(&l, LNN_OK);
    CHECK(!l.dd_open);
    CHECK_STR(lnc_current(&l)->id, "a-1.1");
    CHECK_STR(config_get(&cfg, "launcher_pick_a", ""), "a-1.1");
    CHECK(l.save);
    CHECK(kinds(&l, k) == 2 && k[0] == LNA_RECOMPILE && k[1] == LNA_VERSION);
    CHECK(l.acts[l.act].kind == LNA_VERSION);   /* the focus stays on the dropdown */
    lnc_nav(&l, LNN_LEFT);
    lnc_nav(&l, LNN_OK);
    CHECK(lnc_take_request(&l, id, sizeof id) == LNR_PREPARE);
    CHECK_STR(id, "a-1.1");

    /* while it recompiles: one disabled button, and nothing else starts */
    lnc_set_busy(&l, "a-1.1", 0.5f, "Compiling");
    CHECK(lnc_state(&l, lnc_current(&l)) == LV_RECOMPILING);
    CHECK(kinds(&l, k) == 1 && k[0] == LNA_BUSY);
    CHECK(!lnc_action_enabled(&l, 0));
    lnc_nav(&l, LNN_OK);
    CHECK(lnc_take_request(&l, NULL, 0) == LNR_NONE);
    lnc_set_busy(&l, NULL, 0, NULL);

    /* the other states: Open games folder, no options */
    lnc_nav(&l, LNN_UP);
    lnc_nav(&l, LNN_RIGHT);
    CHECK(l.sel == 1);
    CHECK_STR(config_get(&cfg, "launcher_selected", ""), "b");
    CHECK(kinds(&l, k) == 1 && k[0] == LNA_OPEN_GAMES);
    lnc_nav(&l, LNN_OK);
    CHECK(lnc_take_request(&l, NULL, 0) == LNR_OPEN_GAMES);
    lnc_nav(&l, LNN_RIGHT);
    lnc_nav(&l, LNN_RIGHT);   /* stays on the last */
    CHECK(l.sel == 2);
    CHECK(kinds(&l, k) == 1 && k[0] == LNA_OPEN_GAMES);

    /* a new scan keeps the selection (by release) and the picked versions */
    lnc_set_entries(&l, in, 6);
    CHECK(l.sel == 2);
    CHECK_STR(l.entries[l.carts[0].shown].id, "a-1.1");
    /* ... and so does a new launcher reading the same ini */
    lnc_free(&l);
    lnc_init(&l, d, &cfg, NULL);
    lnc_set_entries(&l, in, 6);
    CHECK(l.sel == 2);
    CHECK_STR(l.entries[l.carts[0].shown].id, "a-1.1");

    /* options write the overlay's settings */
    lnc_focus(&l, 0, 0);
    lnc_nav(&l, LNN_UP);
    lnc_set_entries(&l, in, 6);
    {
        /* pick 1.2 back: Ready again, with its options */
        config_set(&cfg, "launcher_pick_a", "a-1.2");
        lnc_set_entries(&l, in, 6);
        lnc_focus(&l, 0, 2);
        CHECK(l.acts[l.act].kind == LNA_OPTION);
        lnc_nav(&l, LNN_OK);
        CHECK(l.dd_open);
        lnc_nav(&l, LNN_DOWN);
        lnc_nav(&l, LNN_OK);
        CHECK_STR(config_get(&cfg, "game_language", ""), "de");
        lnc_nav(&l, LNN_RIGHT);
        lnc_nav(&l, LNN_OK);   /* segmented: the next value */
        CHECK_STR(config_get(&cfg, "game_mode", ""), "b");
        lnc_nav(&l, LNN_OK);
        CHECK_STR(config_get(&cfg, "game_mode", ""), "a");
    }

    /* Esc asks first; Cancel is focused; Esc again cancels */
    lnc_nav(&l, LNN_BACK);
    CHECK(l.dlg && l.dlg_focus == 0);
    lnc_nav(&l, LNN_OK);
    CHECK(!l.dlg && lnc_take_request(&l, NULL, 0) == LNR_NONE);
    lnc_nav(&l, LNN_BACK);
    lnc_nav(&l, LNN_RIGHT);
    lnc_nav(&l, LNN_OK);
    CHECK(lnc_take_request(&l, NULL, 0) == LNR_QUIT);

    /* a failed recompilation's note replaces the status line until cleared */
    lnc_set_note(&l, "a-1.2", "Recompiling failed.");
    CHECK_STR(l.note_id, "a-1.2");
    lnc_set_note(&l, NULL, NULL);
    CHECK(l.note_id[0] == 0);

    lnc_free(&l);
    config_free(&cfg);
}

static void test_mouse_and_drawing(const ov_def *d)
{
    static lnc l;
    config cfg;
    canvas c;
    lv_entry in[3];
    float cx = -1, cy = -1;
    config_init(&cfg);
    in[0] = make("a-1.0", "a", "1.0", 1, LV_READY);
    in[1] = make("b-1.0", "b", "1.0", 1, LV_NOT_RECOMPILED);
    in[2] = make("c-1.0", "c", "1.0", 1, LV_CANT_RECOMPILE);
    in[2].untested = true;
    in[1].pic_w = in[1].pic_h = 1;
    in[2].pic_w = 144;
    in[2].pic_h = 80;
    lnc_init(&l, d, &cfg, NULL);
    lnc_set_entries(&l, in, 3);
    /* the design's size, a wide window at 1.5x, and the smallest */
    {
        static const int sizes[][2] = {{850, 594}, {1920, 1080}, {850, 594}};
        static const float scales[] = {1, 1.5f, 1};
        for (int i = 0; i < 3; i++) {
            CHECK(canvas_init(&c, sizes[i][0], sizes[i][1]));
            lnc_focus(&l, i, i == 1 ? 0 : -1);
            if (i == 2) lnc_ask_quit(&l);
            lnc_draw(&l, &c, scales[i]);
            CHECK(!l.dirty && l.nhits > 4);
            /* something was drawn over the background */
            CHECK(c.px[(size_t)(40 * c.w + 40) * 4] != c.px[(size_t)(c.h / 2 * c.w + 10) * 4] || i == 2);
            canvas_free(&c);
            if (i == 2) lnc_nav(&l, LNN_BACK);
        }
    }
    /* clicking the second cartridge selects it; its button asks to recompile */
    CHECK(canvas_init(&c, 850, 594));
    lnc_focus(&l, 0, -1);
    lnc_draw(&l, &c, 1);
    for (int i = 0; i < l.nhits; i++)
        if (l.hits[i].kind == LNH_CART && l.hits[i].a == 1) {
            cx = l.hits[i].x + 10;
            cy = l.hits[i].y + 10;
        }
    CHECK(cx >= 0);
    lnc_mouse_click(&l, cx, cy);
    CHECK(l.sel == 1 && l.zone == 0);
    lnc_draw(&l, &c, 1);
    cx = -1;
    for (int i = 0; i < l.nhits; i++)
        if (l.hits[i].kind == LNH_ACTION && l.hits[i].a == 0) {
            cx = l.hits[i].x + 10;
            cy = l.hits[i].y + 10;
        }
    CHECK(cx >= 0);
    /* hover brightens what's under the mouse and never moves the focus or the selection */
    lnc_mouse_move(&l, cx, cy);
    CHECK(l.zone == 0 && lnc_hovered(&l, LNH_ACTION, 0));
    for (int i = 0; i < l.nhits; i++)
        if (l.hits[i].kind == LNH_CART && l.hits[i].a == 0) lnc_mouse_move(&l, l.hits[i].x + 10, l.hits[i].y + 10);
    CHECK(l.sel == 1 && l.zone == 0 && lnc_hovered(&l, LNH_CART, 0) && !lnc_hovered(&l, LNH_ACTION, 0));
    lnc_draw(&l, &c, 1);
    lnc_mouse_click(&l, cx, cy);
    CHECK(lnc_take_request(&l, NULL, 0) == LNR_PREPARE);
    CHECK(!l.ring && l.zone == 1);   /* a click: focus there, no ring */
    /* the header's close button only in full screen (in a window, the system's); it asks first */
    for (int i = 0; i < l.nhits; i++) CHECK(l.hits[i].kind != LNH_CLOSE);
    l.fullscreen = true;
    lnc_draw(&l, &c, 1);
    for (int i = 0; i < l.nhits; i++)
        if (l.hits[i].kind == LNH_CLOSE) lnc_mouse_click(&l, l.hits[i].x + 5, l.hits[i].y + 5);
    CHECK(l.dlg);
    /* opened by a click: no focus ring; the first arrow shows it on Cancel, the next one moves it */
    CHECK(!l.ring && l.dlg_focus == 0);
    lnc_nav(&l, LNN_RIGHT);
    CHECK(l.ring && l.dlg_focus == 0);
    lnc_nav(&l, LNN_RIGHT);
    CHECK(l.ring && l.dlg_focus == 1);
    lnc_nav(&l, LNN_BACK);
    CHECK(!l.dlg);
    lnc_ask_quit(&l);   /* Esc: the ring at once */
    CHECK(l.ring);
    canvas_free(&c);
    lnc_free(&l);
    config_free(&cfg);
}

static void test_picture_file(void)
{
    uint8_t px[3 * 2 * 4], *back = NULL;
    int w = 0, h = 0;
    for (int i = 0; i < 6; i++) {
        px[i * 4 + 0] = (uint8_t)(i * 40);
        px[i * 4 + 1] = (uint8_t)(255 - i * 30);
        px[i * 4 + 2] = (uint8_t)(i * 7);
        px[i * 4 + 3] = 255;
    }
    CHECK(ui_image_save_bmp("test_launcher_picture.bmp", px, 3, 2));
    CHECK(ui_image_load_bmp("test_launcher_picture.bmp", &back, &w, &h));
    CHECK(w == 3 && h == 2);
    CHECK(back && memcmp(back, px, sizeof px) == 0);
    free(back);
    remove("test_launcher_picture.bmp");
    CHECK(!ui_image_load_bmp("no_such_picture.bmp", &back, &w, &h));
    CHECK(!write_file("test_launcher_bad.bmp", "BMnot a picture", 15) || !ui_image_load_bmp("test_launcher_bad.bmp", &back, &w, &h));
    remove("test_launcher_bad.bmp");
}

/* Nothing found: one cartridge for the game (launcher.title), its accepted regions and formats
   gathered from every version, no version and no pill; its one action opens the games folder. */
static void test_generic(const ov_def *d)
{
    static lnc l;
    config cfg;
    canvas c;
    lv_entry in[3];
    int k[LNC_MAX_ACTIONS];
    config_init(&cfg);
    in[0] = make("w-1.0", "w", "1.0", 1, LV_NOT_FOUND);
    in[1] = make("w-1.1", "w", "1.1", 2, LV_NOT_FOUND);
    in[2] = make("j-1.0", "j", "1.0", 1, LV_NOT_FOUND);
    snprintf(in[0].region, sizeof in[0].region, "America, Europe");
    snprintf(in[1].region, sizeof in[1].region, "America, Europe");
    snprintf(in[2].region, sizeof in[2].region, "Japan");
    snprintf(in[0].format, sizeof in[0].format, "XCI, NSP");
    snprintf(in[1].format, sizeof in[1].format, "XCI");
    snprintf(in[2].format, sizeof in[2].format, "NSP, XCI");
    lnc_init(&l, d, &cfg, NULL);
    lnc_set_entries(&l, in, 3);
    CHECK(l.generic && l.ncarts == 1 && l.nentries == 1);
    CHECK_STR(lnc_current(&l)->name, "Full Title");
    CHECK_STR(lnc_current(&l)->region, "America, Europe, Japan");
    CHECK_STR(lnc_current(&l)->format, "XCI, NSP");
    CHECK(strstr(lnc_current(&l)->problem, "Full Title") != NULL);
    CHECK(kinds(&l, k) == 1 && k[0] == LNA_OPEN_GAMES);
    lnc_nav(&l, LNN_OK);
    CHECK(lnc_take_request(&l, NULL, 0) == LNR_OPEN_GAMES);
    CHECK(canvas_init(&c, 850, 594));
    lnc_draw(&l, &c, 1);
    CHECK(!l.dirty && l.nhits > 2);
    canvas_free(&c);
    /* a dump turns up: its cartridge alone */
    in[2].state = LV_NOT_RECOMPILED;
    lnc_set_entries(&l, in, 3);
    CHECK(!l.generic && l.ncarts == 1);
    CHECK_STR(lnc_current(&l)->id, "j-1.0");
    /* no version at all: still the game's cartridge */
    lnc_set_entries(&l, in, 0);
    CHECK(l.generic && l.ncarts == 1);
    lnc_free(&l);
    config_free(&cfg);
}

/* A rounded shape cut by the canvas's right edge stays on its rows: its corner rows' solid runs once
   ran past the edge into the next row's start (a status pill cut by the window left a bar at the
   left of the shelf, 2026-12-06). */
static void test_canvas_edge(void)
{
    canvas c;
    bool clean = true;
    CHECK(canvas_init(&c, 40, 12));
    canvas_clear(&c, ui_hex(0x000000, 1));
    canvas_round_rect(&c, 30, 2, 24, 8, 4, ui_hex(0xFFFFFF, 1));   /* a pill, 14 px past the edge */
    for (int y = 0; y < c.h; y++)
        for (int x = 0; x < 20; x++) clean &= c.px[((size_t)y * (size_t)c.w + (size_t)x) * 4] == 0;
    CHECK(clean);
    CHECK(c.px[((size_t)5 * (size_t)c.w + 35) * 4] == 255);   /* and it is drawn where it is */
    canvas_free(&c);
}

int main(void)
{
    ov_def d;
    char err[256];
    test_definition();
    if (!ov_def_load(&d, def_json, sizeof def_json - 1, err, sizeof err)) {
        fprintf(stderr, "definition: %s\n", err);
        return 1;
    }
    test_cartridges(&d);
    test_mouse_and_drawing(&d);
    test_generic(&d);
    test_canvas_edge();
    test_picture_file();
    ov_def_free(&d);
    ui_text_flush();
    TEST_DONE();
}
