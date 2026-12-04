/* The in-game menu: pages, navigation, settings changes, key rebinding, name entry, the actions it
   asks of the game window, closing and quitting, and drawing every page without crashing. */
#include "test.h"

#include "launcher/choice_page.h"
#include "launcher/overlay.h"

#include <string.h>

static const char *name_of(int key) { return key == 27 ? "X" : "some key"; }

int main(void)
{
    overlay o;
    overlay_settings s;
    canvas c;
    int rows;

    memset(&s, 0, sizeof s);
    s.vsync = s.smooth = s.native = s.docked = true;
    s.volume = 100;
    s.scale = 1;
    s.language = 1;
    for (int i = 0; i < OVERLAY_KEYS; i++) s.keys[i] = 100 + i;
    strcpy(s.player, "Player");

    overlay_open(&o, &s, "Prinny", "prinny1-west-1.0.3");
    o.key_name = name_of;
    CHECK(o.page == OV_PAGE_VIDEO && o.sel == overlay_rows(OV_PAGE_VIDEO));   /* opens on Resume */
    CHECK(overlay_input(&o, OV_OK) == OV_CLOSE);
    CHECK(overlay_input(&o, OV_BACK) == OV_CLOSE);

    /* video: toggles */
    o.sel = 0;
    CHECK(overlay_input(&o, OV_OK) == OV_CHANGED && o.s.fullscreen);
    CHECK(overlay_input(&o, OV_LEFT) == OV_CHANGED && !o.s.fullscreen);
    CHECK(overlay_input(&o, OV_LEFT) == OV_NOTHING && !o.s.fullscreen);   /* Off is the left end */
    CHECK(overlay_input(&o, OV_DOWN) == OV_NOTHING && o.sel == 1);
    CHECK(overlay_input(&o, OV_RIGHT) == OV_NOTHING && o.s.vsync);         /* On is the right end */
    CHECK(overlay_input(&o, OV_LEFT) == OV_CHANGED && !o.s.vsync);

    /* video: internal resolution Original (1x) or High (2x), Left stops at Original, OK cycles back */
    o.sel = 3;
    CHECK(overlay_input(&o, OV_OK) == OV_CHANGED && o.s.scale == 2 && !o.notice[0]);
    CHECK(overlay_input(&o, OV_LEFT) == OV_CHANGED && o.s.scale == 1);
    CHECK(overlay_input(&o, OV_LEFT) == OV_NOTHING && o.s.scale == 1);
    CHECK(overlay_input(&o, OV_RIGHT) == OV_CHANGED && o.s.scale == 2);
    CHECK(overlay_input(&o, OV_RIGHT) == OV_NOTHING && o.s.scale == 2);
    CHECK(overlay_input(&o, OV_OK) == OV_CHANGED && o.s.scale == 1);

    /* video: improved fonts and the sprite filter: passed over and fixed at 1x, chosen above it */
    o.sel = 3;
    CHECK(overlay_input(&o, OV_DOWN) == OV_NOTHING && o.sel == 6);
    CHECK(overlay_input(&o, OV_UP) == OV_NOTHING && o.sel == 3);
    o.sel = 4;
    CHECK(overlay_input(&o, OV_OK) == OV_NOTHING && !o.s.improved_fonts);
    o.s.scale = 2;
    CHECK(overlay_input(&o, OV_OK) == OV_CHANGED && o.s.improved_fonts && !o.notice[0]);
    CHECK(overlay_input(&o, OV_LEFT) == OV_CHANGED && !o.s.improved_fonts);
    CHECK(overlay_input(&o, OV_DOWN) == OV_NOTHING && o.sel == 5);
    CHECK(overlay_input(&o, OV_RIGHT) == OV_CHANGED && o.s.sharp_sprites && !o.notice[0]);
    CHECK(overlay_input(&o, OV_OK) == OV_CHANGED && !o.s.sharp_sprites);
    o.s.scale = 1;

    /* video: frame rate; a game at 60 gets Original / 120 / 240 / 360, a slower one 60 as well */
    o.sel = 6;
    o.game_fps = 60;
    o.display_hz = 144;
    CHECK(overlay_input(&o, OV_RIGHT) == OV_CHANGED && o.s.frame_rate == 120 && !o.notice[0]);
    CHECK(overlay_input(&o, OV_RIGHT) == OV_CHANGED && o.s.frame_rate == 240 && !o.notice[0]);
    CHECK(overlay_input(&o, OV_RIGHT) == OV_CHANGED && o.s.frame_rate == 360);
    CHECK(overlay_input(&o, OV_RIGHT) == OV_NOTHING && o.s.frame_rate == 360);
    CHECK(overlay_input(&o, OV_OK) == OV_CHANGED && o.s.frame_rate == 0);
    o.game_fps = 30;
    o.display_hz = 60;
    CHECK(overlay_input(&o, OV_RIGHT) == OV_CHANGED && o.s.frame_rate == 60);
    CHECK(overlay_input(&o, OV_RIGHT) == OV_CHANGED && o.s.frame_rate == 120);
    CHECK(overlay_input(&o, OV_LEFT) == OV_CHANGED && o.s.frame_rate == 60);
    CHECK(overlay_input(&o, OV_LEFT) == OV_CHANGED && o.s.frame_rate == 0);
    CHECK(overlay_input(&o, OV_LEFT) == OV_NOTHING);

    /* video: aspect ratio, the last row; arrows stop at the ends, OK cycles; it applies at once */
    CHECK(overlay_input(&o, OV_DOWN) == OV_NOTHING && o.sel == 7 && overlay_rows(OV_PAGE_VIDEO) == 8);
    CHECK(overlay_input(&o, OV_LEFT) == OV_NOTHING && o.s.aspect == OVERLAY_ASPECT_16_9);
    CHECK(overlay_input(&o, OV_RIGHT) == OV_CHANGED && o.s.aspect == OVERLAY_ASPECT_21_9 && !o.notice[0]);
    CHECK(overlay_input(&o, OV_RIGHT) == OV_CHANGED && o.s.aspect == OVERLAY_ASPECT_32_9);
    CHECK(overlay_input(&o, OV_RIGHT) == OV_NOTHING && o.s.aspect == OVERLAY_ASPECT_32_9);
    CHECK(overlay_input(&o, OV_OK) == OV_CHANGED && o.s.aspect == OVERLAY_ASPECT_16_9);
    CHECK(strcmp(overlay_aspect_names[OVERLAY_ASPECT_21_9], "21:9") == 0);
    o.sel = 1;

    /* pages turn and wrap; the buttons at the bottom are a row: Left/Right move along it, Up leaves it
       for the last row, Down from the last row comes back to Resume; a page turn keeps the button */
    CHECK(overlay_input(&o, OV_PAGE_PREV) == OV_NOTHING && o.page == OV_PAGE_RECOMPILE && o.sel == 0);
    CHECK(overlay_input(&o, OV_PAGE_NEXT) == OV_NOTHING && o.page == OV_PAGE_VIDEO);
    o.sel = overlay_rows(OV_PAGE_VIDEO) + 2;   /* Quit Game */
    CHECK(overlay_input(&o, OV_RIGHT) == OV_NOTHING && o.page == OV_PAGE_VIDEO && o.sel == overlay_rows(OV_PAGE_VIDEO) + 2);
    CHECK(overlay_input(&o, OV_OK) == OV_QUIT);
    CHECK(overlay_input(&o, OV_LEFT) == OV_NOTHING && o.sel == overlay_rows(OV_PAGE_VIDEO) + 1);
    CHECK(overlay_input(&o, OV_OK) == OV_LAUNCHER);
    CHECK(overlay_input(&o, OV_UP) == OV_NOTHING && o.sel == overlay_rows(OV_PAGE_VIDEO) - 1);
    CHECK(overlay_input(&o, OV_DOWN) == OV_NOTHING && o.sel == overlay_rows(OV_PAGE_VIDEO));
    o.sel = overlay_rows(OV_PAGE_VIDEO) + 2;
    CHECK(overlay_input(&o, OV_PAGE_NEXT) == OV_NOTHING && o.page == OV_PAGE_AUDIO && o.sel == overlay_rows(OV_PAGE_AUDIO) + 2);

    /* audio: volume in tens, from 0 to 100 */
    o.sel = 0;
    CHECK(overlay_input(&o, OV_LEFT) == OV_CHANGED && o.s.volume == 90);
    CHECK(overlay_input(&o, OV_RIGHT) == OV_CHANGED && o.s.volume == 100);
    CHECK(overlay_input(&o, OV_RIGHT) == OV_NOTHING && o.s.volume == 100);
    for (int i = 0; i < 12; i++) overlay_input(&o, OV_LEFT);
    CHECK(o.s.volume == 0);

    /* controls: the layout, rebinding (a key does one thing), cancelling, reset */
    overlay_input(&o, OV_PAGE_NEXT);
    CHECK(o.page == OV_PAGE_CONTROLS && o.sel == 0);   /* button style: Switch, Xbox, PlayStation; stops at the ends */
    CHECK(overlay_input(&o, OV_LEFT) == OV_NOTHING && o.s.button_style == 0);
    CHECK(overlay_input(&o, OV_RIGHT) == OV_CHANGED && o.s.button_style == 1);
    CHECK(overlay_input(&o, OV_OK) == OV_CHANGED && o.s.button_style == 2);
    CHECK(overlay_input(&o, OV_RIGHT) == OV_NOTHING && o.s.button_style == 2);
    CHECK(overlay_input(&o, OV_OK) == OV_CHANGED && o.s.button_style == 0);
    o.sel = 1 + 4;   /* A */
    CHECK(overlay_input(&o, OV_OK) == OV_REBIND && o.rebinding == 4);
    CHECK(overlay_input(&o, OV_DOWN) == OV_NOTHING && o.sel == 5);   /* ignored while waiting */
    overlay_set_key(&o, o.rebinding, 105);   /* B's key */
    CHECK(o.rebinding < 0 && o.s.keys[4] == 105 && o.s.keys[5] == 104);
    o.sel = 1;
    CHECK(overlay_input(&o, OV_OK) == OV_REBIND);
    overlay_set_key(&o, o.rebinding, 27);
    CHECK(o.s.keys[0] == 27 && strstr(o.notice, "Up is now X"));
    CHECK(overlay_input(&o, OV_OK) == OV_REBIND);
    overlay_set_key(&o, o.rebinding, -1);   /* cancelled */
    CHECK(o.rebinding < 0 && o.s.keys[0] == 27);
    o.sel = 1 + OVERLAY_KEYS;
    CHECK(overlay_input(&o, OV_OK) == OV_RESET_KEYS);
    CHECK(overlay_input(&o, OV_LEFT) == OV_NOTHING && o.page == OV_PAGE_AUDIO);   /* rows without a value turn the page */

    /* game: language stops at the ends, OK cycles; docked, the name */
    o.page = OV_PAGE_GAME;
    o.sel = 0;
    CHECK(overlay_input(&o, OV_LEFT) == OV_CHANGED && o.s.language == 0);
    CHECK(overlay_input(&o, OV_LEFT) == OV_NOTHING && o.s.language == 0);
    o.s.language = OVERLAY_LANGUAGES - 1;
    CHECK(overlay_input(&o, OV_OK) == OV_CHANGED && o.s.language == 0);
    /* a version with English (US), French and English (UK) offers only those */
    o.languages = 1u << 1 | 1u << 2 | 1u << 12;
    o.s.language = 1;
    CHECK(overlay_input(&o, OV_RIGHT) == OV_CHANGED && o.s.language == 2);
    CHECK(overlay_input(&o, OV_RIGHT) == OV_CHANGED && o.s.language == 12);
    CHECK(overlay_input(&o, OV_RIGHT) == OV_NOTHING && o.s.language == 12);
    CHECK(overlay_input(&o, OV_OK) == OV_CHANGED && o.s.language == 1);
    CHECK(overlay_input(&o, OV_LEFT) == OV_NOTHING && o.s.language == 1);
    o.s.language = 4;   /* Italian, set for another game: this one shows and starts in English (US) */
    CHECK(overlay_language_pick(o.s.language, o.languages) == 1);
    CHECK(overlay_input(&o, OV_LEFT) == OV_NOTHING && o.s.language == 4);   /* already the first */
    CHECK(overlay_input(&o, OV_RIGHT) == OV_CHANGED && o.s.language == 2);  /* the next after English (US) */
    CHECK(overlay_language_pick(4, 1u << 2 | 1u << 3) == 2);   /* no English (US): its first */
    CHECK(overlay_language_pick(4, 0) == 4 && overlay_language_pick(99, 0) == 1);   /* unknown: as set */
    o.languages = 0;
    o.sel = 1;
    CHECK(overlay_input(&o, OV_OK) == OV_CHANGED && !o.s.docked);
    o.sel = 2;
    CHECK(overlay_input(&o, OV_OK) == OV_EDIT_PLAYER && o.editing);
    for (int i = 0; i < 10; i++) overlay_backspace(&o);
    overlay_type(&o, "Ka\x01z\xC3\xA9");   /* control and non-ASCII bytes are left out */
    CHECK(strcmp(o.s.player, "Kaz") == 0);
    overlay_type(&o, "0123456789012345678901234567890123456789");
    CHECK(strlen(o.s.player) == sizeof o.s.player - 1);
    CHECK(overlay_end_edit(&o, true) == OV_CHANGED && !o.editing);
    CHECK(overlay_input(&o, OV_OK) == OV_EDIT_PLAYER);
    for (int i = 0; i < 40; i++) overlay_backspace(&o);
    CHECK(overlay_end_edit(&o, true) == OV_CHANGED && strcmp(o.s.player, "Player") == 0);   /* never empty */

    /* saves and recompiler: actions */
    o.page = OV_PAGE_SAVES;
    for (int i = 0; i < 3; i++) {
        o.sel = i;
        CHECK(overlay_input(&o, OV_OK) == (i == 0 ? OV_OPEN_SAVES : i == 1 ? OV_EXPORT_SAVES : OV_IMPORT_SAVES));
    }
    o.page = OV_PAGE_RECOMPILE;
    o.sel = 0;
    CHECK(overlay_input(&o, OV_OK) == OV_CHANGED && !o.s.native);
    o.sel = 1;
    CHECK(overlay_input(&o, OV_OK) == OV_RECOMPILE_NEXT);

    /* the original settings aren't touched until the caller takes o.s */
    CHECK(s.volume == 100 && !s.fullscreen && s.vsync && s.docked && s.native && strcmp(s.player, "Player") == 0);

    /* drawing every page: the launcher's purple panel, from edge to edge */
    CHECK(canvas_init(&c, OVERLAY_W, OVERLAY_H));
    snprintf(o.recompile, sizeof o.recompile, "Native code: 5 of 5 modules");
    snprintf(o.save_dir, sizeof o.save_dir, "C:/somewhere/saves/prinny1-west-1.0.3");
    for (int p = 0; p < OV_PAGES; p++) {
        o.page = p;
        rows = overlay_rows(p);
        CHECK(rows > 0);
        o.sel = rows;
        overlay_draw(&o, &c);
        {
            const uint8_t *mid = c.px + ((size_t)(OVERLAY_H / 2) * OVERLAY_W + 4) * 4;
            const uint8_t *top = c.px + ((size_t)3 * OVERLAY_W + 3) * 4;
            CHECK(mid[2] > mid[0] && mid[2] > mid[1] && mid[2] > 30);
            CHECK(top[2] > top[0] && top[2] > top[1] && top[2] > 60);
        }
    }
    {   /* the game's page of choices (its save slots): moving, scrolling, choosing, closing */
        static web_choices wc;
        static choice_page p;
        wc.count = 12;
        for (int k = 0; k < wc.count; k++) {
            snprintf(wc.title[k], sizeof wc.title[k], "Slot %d", k + 1);
            snprintf(wc.text[k], sizeof wc.text[k], "Stage %d\nScore %d\n\n\n", k, k * 100);
        }
        choice_page_open(&p, &wc);
        CHECK(choice_page_input(&p, OV_UP) == CHOICE_NONE && p.sel == 0 && p.scroll == 0);
        for (int k = 0; k < 20; k++) choice_page_input(&p, OV_DOWN);
        CHECK(p.sel == 11 && p.scroll > 0);   /* the last card scrolled into view */
        choice_page_draw(&p, &c);
        CHECK(choice_page_input(&p, OV_OK) == 11);
        CHECK(choice_page_input(&p, OV_BACK) == CHOICE_CLOSED);
        for (int k = 0; k < 20; k++) choice_page_input(&p, OV_UP);
        CHECK(p.sel == 0 && p.scroll == 0);
        choice_page_draw(&p, &c);
    }
    canvas_free(&c);
    TEST_DONE();
}
