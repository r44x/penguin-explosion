#include "launcher/choice_page.h"
#include "launcher/overlay.h"
#include "launcher/ui_theme.h"

#include <stdio.h>
#include <string.h>

static const ui_color PANEL_TOP = UI_PANEL_TOP;
static const ui_color PANEL_BOTTOM = UI_PANEL_BOTTOM;
static const ui_color TEXT = UI_TEXT;
static const ui_color MUTED = UI_MUTED;
static const ui_color ACCENT = UI_ACCENT;
static const ui_color ACCENT_INK = UI_ACCENT_INK;
static const ui_color KEYCAP = UI_KEYCAP;
#define CARD_FILL ui_rgba(255, 255, 255, 7)
#define CARD_EDGE ui_rgba(255, 255, 255, 26)

#define LIST_TOP 120.0f
#define LIST_BOTTOM ((float)OVERLAY_H - 78)
#define CARD_GAP 12.0f
#define LINE_H 22.0f
#define MAX_LINES 6

/* The text's lines (at most MAX_LINES; empty lines at the end don't count). */
static int text_lines(const char *s, char lines[MAX_LINES][128])
{
    int n = 0, shown = 0;
    while (n < MAX_LINES) {
        const char *e = strchr(s, '\n');
        size_t len = e ? (size_t)(e - s) : strlen(s);
        if (len > 127) len = 127;
        memcpy(lines[n], s, len);
        lines[n][len] = 0;
        n++;
        if (len) shown = n;
        if (!e) break;
        s = e + 1;
    }
    return shown;
}

static float card_height(const web_choices *c, int i)
{
    char lines[MAX_LINES][128];
    return 58 + (float)text_lines(c->text[i], lines) * LINE_H;
}

/* Scrolls so the chosen card shows whole. */
static void follow(choice_page *p)
{
    float top = 0, h;
    for (int i = 0; i < p->sel; i++) top += card_height(&p->c, i) + CARD_GAP;
    h = card_height(&p->c, p->sel);
    if (top < p->scroll) p->scroll = top;
    if (top + h > p->scroll + (LIST_BOTTOM - LIST_TOP)) p->scroll = top + h - (LIST_BOTTOM - LIST_TOP);
}

void choice_page_open(choice_page *p, const web_choices *c)
{
    memset(p, 0, sizeof *p);
    p->c = *c;
}

int choice_page_input(choice_page *p, int input)
{
    switch (input) {
    case OV_UP:
        if (p->sel > 0) p->sel--;
        break;
    case OV_DOWN:
        if (p->sel + 1 < p->c.count) p->sel++;
        break;
    case OV_OK:
        return p->c.count ? p->sel : CHOICE_CLOSED;
    case OV_BACK:
        return CHOICE_CLOSED;
    default:
        break;
    }
    follow(p);
    return CHOICE_NONE;
}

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

void choice_page_draw(const choice_page *p, canvas *c)
{
    const char *keys[3], *whats[3];
    float y = LIST_TOP - p->scroll, total = 0, x;
    int n = 0;
    canvas_round_rect(c, 0, 0, OVERLAY_W, OVERLAY_H, 0, PANEL_TOP, PANEL_BOTTOM);
    canvas_round_rect_outline(c, 0, 0, OVERLAY_W, OVERLAY_H, 0, 1.0f, ui_rgba(255, 255, 255, 40));
    canvas_text(c, 24, 32, 46, "Save Data", TEXT);
    canvas_text(c, 14, 32, 68, "The game asks which entry to use.", MUTED);
    canvas_round_rect(c, 32, 96, OVERLAY_W - 64, 1, 0, ui_rgba(255, 255, 255, 22), ui_rgba(255, 255, 255, 22));

    for (int i = 0; i < p->c.count; i++) {   /* the cards: those wholly in the list's area */
        char lines[MAX_LINES][128], num[12];
        int nl = text_lines(p->c.text[i], lines);
        float h = card_height(&p->c, i), nw;
        bool sel = i == p->sel;
        if (y >= LIST_TOP - 0.5f && y + h <= LIST_BOTTOM + 0.5f) {
            if (sel) {
                canvas_round_rect(c, 28, y, OVERLAY_W - 56, h, 10, KEYCAP, KEYCAP);
                canvas_round_rect_outline(c, 28, y, OVERLAY_W - 56, h, 10, 2.0f, ui_rgb(255, 255, 255));
            } else {
                canvas_round_rect(c, 28, y, OVERLAY_W - 56, h, 10, CARD_FILL, CARD_FILL);
                canvas_round_rect_outline(c, 28, y, OVERLAY_W - 56, h, 10, 1.0f, CARD_EDGE);
            }
            snprintf(num, sizeof num, "%d", i + 1);   /* the page's own button: the entry's number */
            nw = (float)canvas_text_width(18, num) + 24;
            if (nw < 40) nw = 40;
            canvas_round_rect(c, OVERLAY_W - 46 - nw, y + 14, nw, 32, 8, sel ? ACCENT : KEYCAP, sel ? ACCENT : KEYCAP);
            canvas_text(c, 18, OVERLAY_W - 46 - nw + (nw - (float)canvas_text_width(18, num)) / 2, y + 36, num,
                        sel ? ACCENT_INK : TEXT);
            canvas_text_fit(c, 24, 48, y + 38, OVERLAY_W - 120 - nw, p->c.title[i], TEXT);
            for (int l = 0; l < nl; l++)
                canvas_text_fit(c, 18, 48, y + 64 + (float)l * LINE_H, OVERLAY_W - 96, lines[l], MUTED);
        } else if (y < LIST_TOP && y + h > LIST_TOP - CARD_GAP) {   /* more above */
            canvas_triangle(c, OVERLAY_W / 2.0f - 8, LIST_TOP - 6, OVERLAY_W / 2.0f + 8, LIST_TOP - 6, OVERLAY_W / 2.0f,
                            LIST_TOP - 14, MUTED);
        } else if (y < LIST_BOTTOM && y + h > LIST_BOTTOM) {   /* more below */
            canvas_triangle(c, OVERLAY_W / 2.0f - 8, LIST_BOTTOM + 4, OVERLAY_W / 2.0f + 8, LIST_BOTTOM + 4,
                            OVERLAY_W / 2.0f, LIST_BOTTOM + 12, MUTED);
        }
        y += h + CARD_GAP;
    }

    canvas_round_rect(c, 32, OVERLAY_H - 62, OVERLAY_W - 64, 1, 0, ui_rgba(255, 255, 255, 22), ui_rgba(255, 255, 255, 22));
    keys[n] = p->pad_mode ? "D-pad" : "Up/Down"; whats[n++] = "Move";
    keys[n] = p->pad_mode ? p->pad_ok : "Enter"; whats[n++] = "Choose";
    keys[n] = p->pad_mode ? p->pad_back : "Esc"; whats[n++] = "Back";
    for (int i = 0; i < n; i++) total += shortcut(c, 0, 0, keys[i], whats[i], false) + (i ? 20 : 0);
    x = (OVERLAY_W - total) / 2;
    for (int i = 0; i < n; i++) x += shortcut(c, x, OVERLAY_H - 46, keys[i], whats[i], true) + 20;
}
