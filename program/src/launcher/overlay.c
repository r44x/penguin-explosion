#include "launcher/overlay.h"
#include "launcher/ui_theme.h"

#include <stdio.h>
#include <string.h>

/* the launcher's look (launcher/ui_theme.h) */
static const ui_color PANEL_TOP = UI_PANEL_TOP;
static const ui_color PANEL_BOTTOM = UI_PANEL_BOTTOM;
static const ui_color TEXT = UI_TEXT;
static const ui_color MUTED = UI_MUTED;
static const ui_color ACCENT = UI_ACCENT;
static const ui_color ACCENT_INK = UI_ACCENT_INK;
static const ui_color KEYCAP = UI_KEYCAP;

const char *const overlay_key_actions[OVERLAY_KEYS] = {"Up", "Down", "Left", "Right", "A", "B", "X", "Y",
                                                       "L", "R", "ZL", "ZR", "Plus", "Minus"};
const char *const overlay_language_names[OVERLAY_LANGUAGES] = {
    "Japanese", "English (US)", "French", "German", "Italian", "Spanish", "Chinese", "Korean", "Dutch",
    "Portuguese", "Russian", "Taiwanese", "English (UK)", "French (Canada)", "Spanish (Latin America)",
    "Chinese (Simplified)", "Chinese (Traditional)", "Portuguese (Brazil)"};
const char *const overlay_aspect_names[OVERLAY_ASPECTS] = {"16:9", "21:9", "32:9"};
static const char *const page_names[OV_PAGES] = {"Video", "Audio", "Controls", "Game", "Saves", "Recompile"};

enum { CONTROLS_STYLE = 0, CONTROLS_KEY0 = 1, CONTROLS_RESET = 1 + OVERLAY_KEYS };
static const char *const style_names[3] = {"Switch", "Xbox", "PlayStation"};

int overlay_rows(int page)
{
    static const int rows[OV_PAGES] = {8, 1, 2 + OVERLAY_KEYS, 3, 3, 2};
    return page >= 0 && page < OV_PAGES ? rows[page] : 0;
}

void overlay_open(overlay *o, const overlay_settings *s, const char *game, const char *version)
{
    memset(o, 0, sizeof *o);
    o->s = *s;
    o->rebinding = -1;
    o->sel = overlay_rows(0);   /* Resume */
    snprintf(o->game, sizeof o->game, "%s", game ? game : "");
    snprintf(o->version, sizeof o->version, "%s", version ? version : "");
}

static void turn_page(overlay *o, int step)
{
    int bottom = o->sel - overlay_rows(o->page);   /* >= 0: on Resume / Back to Launcher / Quit */
    o->page = (o->page + step + OV_PAGES) % OV_PAGES;
    o->sel = bottom >= 0 ? overlay_rows(o->page) + bottom : 0;
    o->notice[0] = 0;
}

/* Improved fonts and the sprite filter only do something above 1x: they can't be chosen at 1x. */
static bool row_enabled(const overlay *o, int page, int row)
{
    return !(page == OV_PAGE_VIDEO && (row == 4 || row == 5) && o->s.scale <= 1);
}

/* An On/Off value: Left is the first (false), Right the second (true), OK switches. */
static int set_bool(bool *v, int step)
{
    bool n = step < 0 ? false : step > 0 ? true : !*v;
    if (n == *v) return OV_NOTHING;
    *v = n;
    return OV_CHANGED;
}

int overlay_language_pick(int lang, uint32_t languages)
{
    if (lang < 0 || lang >= OVERLAY_LANGUAGES) lang = 1;
    if (!languages || (languages >> lang & 1)) return lang;
    if (languages >> 1 & 1) return 1;   /* American English */
    for (int l = 0; l < OVERLAY_LANGUAGES; l++)
        if (languages >> l & 1) return l;
    return lang;
}

/* A value from 0 to n - 1 (or lo to hi): arrows step and stop at the ends, OK cycles. */
static int set_index(int *v, int step, int lo, int hi)
{
    int n = *v + (step ? step : 1);
    if (!step && n > hi) n = lo;
    n = n < lo ? lo : n > hi ? hi : n;
    if (n == *v) return OV_NOTHING;
    *v = n;
    return OV_CHANGED;
}

/* A row's value changes by step (-1, +1, or 0 for OK). Returns OV_CHANGED, OV_NOTHING (at an end), an
   action, or -1 when the row has no value (Left/Right then turn the page). The rows' descriptions
   don't change with it: only actions leave a notice. */
static int change(overlay *o, int step)
{
    if (!row_enabled(o, o->page, o->sel)) return OV_NOTHING;
    switch (o->page) {
    case OV_PAGE_VIDEO:
        if (o->sel == 0) return set_bool(&o->s.fullscreen, step);
        if (o->sel == 1) return set_bool(&o->s.vsync, step);
        if (o->sel == 2) return set_bool(&o->s.smooth, step);
        if (o->sel == 3) return set_index(&o->s.scale, step, 1, 2);
        if (o->sel == 4) return set_bool(&o->s.improved_fonts, step);
        if (o->sel == 5) return set_bool(&o->s.sharp_sprites, step);
        if (o->sel == 6) {
            /* Original, 60, 120, 240, 360; 60 only for a game that runs slower than that */
            static const int rates[5] = {0, 60, 120, 240, 360};
            int n = 0, i = 0, opts[5];
            for (int k = 0; k < 5; k++)
                if (rates[k] != 60 || !o->game_fps || o->game_fps < 55) opts[n++] = rates[k];
            while (i < n - 1 && opts[i] != o->s.frame_rate) i++;
            if (set_index(&i, step, 0, n - 1) != OV_CHANGED) return OV_NOTHING;
            o->s.frame_rate = opts[i];
            return OV_CHANGED;
        }
        return set_index(&o->s.aspect, step, 0, OVERLAY_ASPECTS - 1);
    case OV_PAGE_AUDIO: {
        int v = o->s.volume / 10, r = set_index(&v, step, 0, 10);
        if (r == OV_CHANGED) o->s.volume = v * 10;
        return r;
    }
    case OV_PAGE_CONTROLS:
        if (o->sel == CONTROLS_STYLE) return set_index(&o->s.button_style, step, 0, 2);   /* Switch, Xbox, PlayStation */
        if (step) return -1;
        if (o->sel == CONTROLS_RESET) { snprintf(o->notice, sizeof o->notice, "The keys are back to their defaults."); return OV_RESET_KEYS; }
        o->rebinding = o->sel - CONTROLS_KEY0;
        snprintf(o->notice, sizeof o->notice, "Press the key for %s. Esc keeps the old one.", overlay_key_actions[o->rebinding]);
        return OV_REBIND;
    case OV_PAGE_GAME:
        if (o->sel == 0) {   /* only the languages this version of the game has */
            int n = 0, i = 0, opts[OVERLAY_LANGUAGES], cur = overlay_language_pick(o->s.language, o->languages);
            for (int l = 0; l < OVERLAY_LANGUAGES; l++)
                if (!o->languages || (o->languages >> l & 1)) opts[n++] = l;
            while (i < n && opts[i] != cur) i++;
            if (set_index(&i, step, 0, n - 1) != OV_CHANGED) return OV_NOTHING;
            o->s.language = opts[i];
            return OV_CHANGED;
        }
        if (o->sel == 1) return set_bool(&o->s.docked, step);
        if (step) return -1;
        o->editing = true;
        snprintf(o->notice, sizeof o->notice, "Type the name. Enter keeps it, Esc cancels.");
        return OV_EDIT_PLAYER;
    case OV_PAGE_SAVES:
        if (step) return -1;
        return o->sel == 0 ? OV_OPEN_SAVES : o->sel == 1 ? OV_EXPORT_SAVES : OV_IMPORT_SAVES;
    case OV_PAGE_RECOMPILE:
        if (o->sel == 0) return set_bool(&o->s.native, step);
        if (step) return -1;
        snprintf(o->notice, sizeof o->notice, "Done. The launcher will ask you to recompile the game before you play again.");
        return OV_RECOMPILE_NEXT;
    default:
        return -1;
    }
}

/* Whether Left / Right would change the selected row (its arrows are greyed out when not). */
static bool can_step(const overlay *o, int step)
{
    overlay t = *o;
    return change(&t, step) == OV_CHANGED;
}

int overlay_input(overlay *o, int in)
{
    int rows = overlay_rows(o->page), total = rows + 3, r;
    if (o->rebinding >= 0 || o->editing) return OV_NOTHING;   /* the caller finishes those first */
    switch (in) {
    /* Up from the buttons goes to the last row, Down from the last row to Resume */
    /* (rows that can't be chosen now are passed over) */
    case OV_UP:
        o->notice[0] = 0;
        do o->sel = o->sel > rows ? rows - 1 : o->sel == 0 ? rows : o->sel - 1;
        while (o->sel < rows && !row_enabled(o, o->page, o->sel));
        return OV_NOTHING;
    case OV_DOWN:
        o->notice[0] = 0;
        do o->sel = o->sel >= rows ? 0 : o->sel + 1;
        while (o->sel < rows && !row_enabled(o, o->page, o->sel));
        return OV_NOTHING;
    case OV_PAGE_PREV: turn_page(o, -1); return OV_NOTHING;
    case OV_PAGE_NEXT: turn_page(o, 1); return OV_NOTHING;
    case OV_BACK: return OV_CLOSE;
    case OV_LEFT: case OV_RIGHT: case OV_OK:
        if (o->sel >= rows) {   /* the buttons: Resume, Back to Launcher, Quit Game; Left/Right move along them */
            if (in == OV_LEFT) { if (o->sel > rows) o->sel--; return OV_NOTHING; }
            if (in == OV_RIGHT) { if (o->sel < total - 1) o->sel++; return OV_NOTHING; }
            return o->sel == rows ? OV_CLOSE : o->sel == rows + 1 ? OV_LAUNCHER : OV_QUIT;
        }
        r = change(o, in == OV_OK ? 0 : in == OV_LEFT ? -1 : 1);
        if (r < 0) { turn_page(o, in == OV_LEFT ? -1 : 1); return OV_NOTHING; }
        return r;
    default:
        return OV_NOTHING;
    }
}

void overlay_set_key(overlay *o, int action, int key)
{
    if (action >= 0 && action < OVERLAY_KEYS && key >= 0) {
        for (int k = 0; k < OVERLAY_KEYS; k++)   /* a key does one thing: the old holder takes this one's */
            if (k != action && o->s.keys[k] == key) o->s.keys[k] = o->s.keys[action];
        o->s.keys[action] = key;
        snprintf(o->notice, sizeof o->notice, "%s is now %s.", overlay_key_actions[action], o->key_name ? o->key_name(key) : "set");
    } else {
        o->notice[0] = 0;
    }
    o->rebinding = -1;
}

void overlay_type(overlay *o, const char *s)
{
    size_t n = strlen(o->s.player);
    for (; *s && n + 1 < sizeof o->s.player; s++)
        if ((unsigned char)*s >= 32 && (unsigned char)*s < 127) o->s.player[n++] = *s;   /* the font has ASCII */
    o->s.player[n] = 0;
}

void overlay_backspace(overlay *o)
{
    size_t n = strlen(o->s.player);
    if (n) o->s.player[n - 1] = 0;
}

int overlay_end_edit(overlay *o, bool keep)
{
    o->editing = false;
    if (!o->s.player[0]) snprintf(o->s.player, sizeof o->s.player, "Player");
    o->notice[0] = 0;
    return keep ? OV_CHANGED : OV_NOTHING;
}

/* ---- drawing ---- */

/* An option: the label on the left, the value on the right, its description under them in small
   muted text (it never changes with the value); the selected one on a field with the focus outline
   around both, its value between Left/Right arrows when it has one, an arrow greyed out where there's
   nothing further that way. A row that can't be chosen now is drawn greyed out. Each sits on a faint
   card of its own, so options stay apart. Returns the height it takes, the gap to the next one included. */
#define ITEM_H 48       /* with a description */
#define ITEM_H_BARE 38  /* without */
#define ITEM_GAP 6
#define LABEL_PX 16
#define DESC_PX 12
#define LIST_TOP 140                    /* the rows scroll between these */
#define LIST_BOTTOM (OVERLAY_H - 156)
#define CARD_FILL ui_rgba(255, 255, 255, 7)
#define CARD_EDGE ui_rgba(255, 255, 255, 26)

static float item(canvas *c, overlay *o, int index, float top, const char *label, const char *value, const char *desc)
{
    bool sel = o->sel == index, on = row_enabled(o, o->page, index);
    ui_color ink = on ? TEXT : ui_rgba(255, 255, 255, 70), quiet = on ? MUTED : ui_rgba(255, 255, 255, 50);
    float h = desc ? (float)ITEM_H : (float)ITEM_H_BARE, y = top + (desc ? 22 : 24);
    if (sel) { o->sel_top = top; o->sel_bottom = top + h; }
    if (top + h > o->list_end) o->list_end = top + h;
    if (sel) {
        canvas_round_rect(c, 28, top, OVERLAY_W - 56, h, 10, KEYCAP, KEYCAP);
        canvas_round_rect_outline(c, 28, top, OVERLAY_W - 56, h, 10, 2.0f, ui_rgb(255, 255, 255));
    } else {
        canvas_round_rect(c, 28, top, OVERLAY_W - 56, h, 10, CARD_FILL, CARD_FILL);
        canvas_round_rect_outline(c, 28, top, OVERLAY_W - 56, h, 10, 1.0f, CARD_EDGE);
    }
    canvas_text(c, LABEL_PX, 46, y, label, ink);
    if (value) {
        float w = (float)canvas_text_width(LABEL_PX, value), x = OVERLAY_W - 46 - (sel ? 18 : 0) - (w < 360 ? w : 360);
        canvas_text_fit(c, LABEL_PX, x, y, 360, value, ink);
        if (sel) {
            ui_color dim = ui_rgba(255, 255, 255, 40);
            canvas_triangle(c, x - 18, y - 6, x - 10, y - 11, x - 10, y - 1, can_step(o, -1) ? TEXT : dim);
            canvas_triangle(c, OVERLAY_W - 56, y - 11, OVERLAY_W - 48, y - 6, OVERLAY_W - 56, y - 1, can_step(o, 1) ? TEXT : dim);
        }
    }
    if (desc) canvas_text_fit(c, DESC_PX, 46, top + 39, OVERLAY_W - 92, desc, quiet);
    return h + ITEM_GAP;
}

static void note(canvas *c, float y, const char *s)
{
    canvas_text_fit(c, DESC_PX, 46, y, OVERLAY_W - 92, s, MUTED);
}

/* One shortcut: a keycap and what it does (as in the launcher); returns its width. */
static float shortcut(canvas *c, float x, float y, const char *key, const char *what, bool draw)
{
    float kw = (float)canvas_text_width(14, key) + 18, w = kw + 8 + (float)canvas_text_width(14, what);
    if (draw) {
        canvas_round_rect(c, x, y, kw, 26, 6, KEYCAP, KEYCAP);
        canvas_round_rect_outline(c, x, y, kw, 26, 6, 1.0f, ui_rgba(255, 255, 255, 30));
        canvas_text(c, 14, x + 9, y + 18, key, TEXT);
        canvas_text(c, 14, x + kw + 8, y + 18, what, MUTED);
    }
    return w;
}

static void draw_shortcuts(const overlay *o, canvas *c, float y)
{
    const char *keys[5], *whats[5];
    bool buttons = o->sel >= overlay_rows(o->page);
    int n = 0;
    float total = 0, x;
    if (o->rebinding >= 0) {
        keys[n] = o->pad_mode ? o->pad_back : "Esc"; whats[n++] = "Keep the old key";
    } else if (o->editing) {
        keys[n] = "Enter"; whats[n++] = "Keep";
        keys[n] = "Esc"; whats[n++] = "Cancel";
    } else if (o->pad_mode) {
        keys[n] = "D-pad"; whats[n++] = buttons ? "Move" : "Move, change";
        keys[n] = o->pad_pages; whats[n++] = "Page";
        keys[n] = o->pad_ok; whats[n++] = "Select";
        keys[n] = o->pad_back; whats[n++] = "Close";
    } else {
        keys[n] = "Up/Down"; whats[n++] = "Move";
        keys[n] = "Left/Right"; whats[n++] = buttons ? "Move" : "Change";
        keys[n] = "Tab"; whats[n++] = "Page";
        keys[n] = "Enter"; whats[n++] = "Select";
        keys[n] = "Esc"; whats[n++] = "Close";
    }
    for (int i = 0; i < n; i++) total += shortcut(c, 0, y, keys[i], whats[i], false) + (i ? 20 : 0);
    x = (OVERLAY_W - total) / 2;
    for (int i = 0; i < n; i++) x += shortcut(c, x, y, keys[i], whats[i], true) + 20;
}

/* The page's rows, from y down (scrolled: y may start above the list). */
static void draw_page(overlay *o, canvas *c, float y)
{
    char v[96];
    switch (o->page) {
    case OV_PAGE_VIDEO: {
        static const char *const labels[8] = {"Full screen", "V-Sync", "Scaling", "Internal resolution", "Improved fonts",
                                              "Sprite filter", "Frame rate", "Aspect ratio"};
        static const char *const descs[8] = {
            "F11 also switches full screen.",
            "Waits for the display, so the picture doesn't tear.",
            "How the picture is stretched to the window: smooth, or sharp pixels.",
            "Smooths edges and turning sprites. The sprites keep their own detail.",
            "The game's font drawn pixel for pixel instead of blurred.",
            "Sharp draws sprites and backgrounds pixel for pixel. Original stays soft.",
            NULL,
            "Wider than 16:9, stages show more at the sides. The HUD and menus keep their shape.",
        };
        char values[8][48], rate[128];
        if (o->display_hz)
            snprintf(rate, sizeof rate, "Extra frames drawn in between, up to your display's %d Hz. The game keeps its own pace.", o->display_hz);
        else
            snprintf(rate, sizeof rate, "Extra frames drawn in between. The game keeps its own pace.");
        snprintf(values[0], sizeof values[0], "%s", o->s.fullscreen ? "On" : "Off");
        snprintf(values[1], sizeof values[1], "%s", o->s.vsync ? "On" : "Off");
        snprintf(values[2], sizeof values[2], "%s", o->s.smooth ? "Smooth" : "Sharp");
        snprintf(values[3], sizeof values[3], "%s", o->s.scale > 1 ? "High" : "Original");   /* High is 2x (the user, 2026-12-04) */
        snprintf(values[4], sizeof values[4], "%s", o->s.improved_fonts ? "On" : "Off");
        snprintf(values[5], sizeof values[5], "%s", o->s.sharp_sprites ? "Sharp" : "Original");
        if (!o->s.frame_rate && o->game_fps) snprintf(values[6], sizeof values[6], "Original (%d FPS)", o->game_fps);
        else if (!o->s.frame_rate) snprintf(values[6], sizeof values[6], "Original");
        else snprintf(values[6], sizeof values[6], "%d FPS", o->s.frame_rate);
        snprintf(values[7], sizeof values[7], o->s.aspect ? "%s" : "%s (original)", overlay_aspect_names[o->s.aspect % OVERLAY_ASPECTS]);
        for (int r = 0; r < 8; r++) y += item(c, o, r, y, labels[r], values[r], descs[r] ? descs[r] : rate);
        break;
    }
    case OV_PAGE_AUDIO:
        snprintf(v, sizeof v, "%d%%", o->s.volume);
        item(c, o, 0, y, "Volume", v, "The game's sound and music, from 0 to 100%.");
        break;
    case OV_PAGE_CONTROLS:
        y += item(c, o, CONTROLS_STYLE, y, "Button style", style_names[o->s.button_style % 3],
                  "The button icons in the game. A gamepad works as a Switch's: its right button is A, its bottom one B.");
        canvas_text(c, 12, 46, y + 14, "KEYBOARD", MUTED);
        for (int k = 0; k < OVERLAY_KEYS; k++) {   /* two columns of small cards */
            float kx = k < 7 ? 28.0f : (float)OVERLAY_W / 2 + 4, ky = y + 26 + (float)(k % 7) * 32, kw = (float)OVERLAY_W / 2 - 32;
            bool sel = o->sel == CONTROLS_KEY0 + k;
            const char *name = o->rebinding == k ? "Press a key..." : o->key_name ? o->key_name(o->s.keys[k]) : "?";
            if (sel) { o->sel_top = ky; o->sel_bottom = ky + 28; }
            if (sel) {
                canvas_round_rect(c, kx, ky, kw, 28, 8, KEYCAP, KEYCAP);
                canvas_round_rect_outline(c, kx, ky, kw, 28, 8, 2.0f, ui_rgb(255, 255, 255));
            } else {
                canvas_round_rect(c, kx, ky, kw, 28, 8, CARD_FILL, CARD_FILL);
                canvas_round_rect_outline(c, kx, ky, kw, 28, 8, 1.0f, CARD_EDGE);
            }
            canvas_text(c, 14, kx + 16, ky + 19, overlay_key_actions[k], MUTED);
            canvas_text_fit(c, 14, kx + 116, ky + 19, kw - 128, name, TEXT);
        }
        item(c, o, CONTROLS_RESET, y + 26 + 7 * 32 + 6, "Reset keys to defaults", NULL, "Puts every keyboard key back to its default.");
        break;
    case OV_PAGE_GAME:
        y += item(c, o, 0, y, "Language", overlay_language_names[overlay_language_pick(o->s.language, o->languages)],
                  "The languages this version of the game has. Used from the next start. Voices are set in the game's own menu.");
        y += item(c, o, 1, y, "Console mode", o->s.docked ? "Docked (TV)" : "Handheld",
                  "Docked, as on a TV, or handheld, as on the console's own screen. Changes at once.");
        snprintf(v, sizeof v, "%s%s", o->s.player, o->editing ? "_" : "");
        y += item(c, o, 2, y, "Player name", v, "The name the game sees for your profile, at the next start.");
        note(c, y + 14, o->version);
        break;
    case OV_PAGE_SAVES:
        y += item(c, o, 0, y, "Open the save folder", NULL, o->save_dir);
        y += item(c, o, 1, y, "Export Saves...", NULL, "Copies the saves to a folder you pick.");
        item(c, o, 2, y, "Import Saves...", NULL, "Imported saves are used the next time the game starts.");
        break;
    default:
        y += item(c, o, 0, y, "Native code", o->s.native ? "On (recompiled)" : "Off (interpreter, slower)", o->recompile);
        item(c, o, 1, y, "Recompile before next play", NULL, "The launcher recompiles the game's code before it starts again.");
        break;
    }

}

void overlay_draw(overlay *o, canvas *c)
{
    static const char *const buttons[3] = {"Resume", "Back to launcher", "Quit game"};
    static const float bw[3] = {150, 200, 150};
    int rows = overlay_rows(o->page);
    float x = 32;
    canvas_round_rect(c, 0, 0, OVERLAY_W, OVERLAY_H, 0, PANEL_TOP, PANEL_BOTTOM);
    canvas_round_rect_outline(c, 0, 0, OVERLAY_W, OVERLAY_H, 0, 1.0f, ui_rgba(255, 255, 255, 40));
    canvas_text_fit(c, 24, 32, 46, OVERLAY_W - 64, o->game[0] ? o->game : "Penguin Explosion", TEXT);
    canvas_text(c, 14, 32, 68, "Penguin Explosion", MUTED);

    for (int p = 0; p < OV_PAGES; p++) {   /* the page tabs, as pills */
        float w = (float)canvas_text_width(14, page_names[p]) + 28;
        if (p == o->page) canvas_round_rect(c, x, 86, w, 28, 14, ACCENT, ACCENT);
        canvas_text(c, 14, x + 14, 105, page_names[p], p == o->page ? ACCENT_INK : MUTED);
        x += w + 6;
    }
    canvas_round_rect(c, 32, 128, OVERLAY_W - 64, 1, 0, ui_rgba(255, 255, 255, 22), ui_rgba(255, 255, 255, 22));

    /* the rows, scrolled so the selected one shows: drawn again when the scroll has to move */
    if (o->scroll_page != o->page) { o->scroll = 0; o->scroll_page = o->page; }
    for (int pass = 0; pass < 3; pass++) {
        float want = o->scroll, room = (float)(LIST_BOTTOM - LIST_TOP);
        canvas_clip(c, LIST_TOP - 2, LIST_BOTTOM);
        canvas_round_rect(c, 0, 0, OVERLAY_W, OVERLAY_H, 0, PANEL_TOP, PANEL_BOTTOM);   /* the list's background again */
        o->sel_top = o->sel_bottom = -1;
        o->list_end = 0;
        draw_page(o, c, LIST_TOP - o->scroll);
        if (o->sel_top >= 0 && o->sel_top < LIST_TOP) want -= LIST_TOP - o->sel_top;
        else if (o->sel_bottom > LIST_BOTTOM) want += o->sel_bottom - LIST_BOTTOM;
        if (want > o->list_end + o->scroll - LIST_TOP - room) want = o->list_end + o->scroll - LIST_TOP - room;
        if (want < 0) want = 0;
        if (want == o->scroll) break;
        o->scroll = want;
    }
    canvas_clip(c, 0, c->h);
    {   /* a scroll bar when the rows don't fit */
        float content = o->list_end + o->scroll - LIST_TOP, room = (float)(LIST_BOTTOM - LIST_TOP);
        if (content > room + 1) {
            float th = room * room / content, ty = LIST_TOP + (room - th) * o->scroll / (content - room);
            canvas_round_rect(c, OVERLAY_W - 18, LIST_TOP, 4, room, 2, ui_rgba(255, 255, 255, 18), ui_rgba(255, 255, 255, 18));
            canvas_round_rect(c, OVERLAY_W - 18, ty, 4, th, 2, ui_rgba(255, 255, 255, 90), ui_rgba(255, 255, 255, 90));
        }
    }

    if (o->notice[0]) canvas_text_fit(c, 14, 32, OVERLAY_H - 140, OVERLAY_W - 64, o->notice, TEXT);
    x = 32;
    for (int b = 0; b < 3; b++) {   /* Resume, Back to Launcher, Quit Game: a row of buttons */
        float by = OVERLAY_H - 124;
        if (b == 0) canvas_round_rect(c, x, by, bw[b], 44, 10, ACCENT, ACCENT);
        else canvas_round_rect(c, x, by, bw[b], 44, 10, KEYCAP, KEYCAP);
        canvas_text(c, 18, x + (bw[b] - (float)canvas_text_width(18, buttons[b])) / 2, by + 29, buttons[b], b == 0 ? ACCENT_INK : TEXT);
        if (o->sel == rows + b)
            canvas_round_rect_outline(c, x - UI_RING_GAP, by - UI_RING_GAP, bw[b] + 2 * UI_RING_GAP, 44 + 2 * UI_RING_GAP,
                                      10 + UI_RING_GAP, 2.0f, ui_rgb(255, 255, 255));
        x += bw[b] + 14;
    }
    canvas_round_rect(c, 32, OVERLAY_H - 62, OVERLAY_W - 64, 1, 0, ui_rgba(255, 255, 255, 22), ui_rgba(255, 255, 255, 22));
    draw_shortcuts(o, c, OVERLAY_H - 46);
}
