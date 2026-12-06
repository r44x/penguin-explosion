#include "launcher/choice_page.h"

#include "ui/overlay_internal.h"
#include "ui/ui_prompts.h"
#include "ui/ui_text.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* The design's panel, in its units (the overlay's: 1080p is 1x). */
#define PANEL_W 850.0f
#define PANEL_H 594.0f
#define FOOTER_Y 534.0f
#define LIST_TOP 106.0f
#define LIST_PAD 12.0f       /* the space kept under the last card */
#define CARD_X 12.0f
#define CARD_W 826.0f
#define CARD_H 68.0f
#define CARD_GAP 8.0f
#define VIEW_H (FOOTER_Y - LIST_TOP)

typedef struct {
    canvas *c;
    float s, ox, oy;    /* scale, and the panel's top left on the canvas */
} pctx;

#define X(v) (d->ox + (v) * d->s)
#define Y(v) (d->oy + (v) * d->s)
#define S(v) ((v) * d->s)

static ui_type ty(const pctx *d, int font, float size)
{
    return ui_type_of(font, size * d->s, 1.2f);
}

static float tw(const pctx *d, int font, float size, const char *str)
{
    ui_type t = ty(d, font, size);
    return ui_text_width(&t, str) / d->s;
}

static float tx(pctx *d, int font, float size, float x, float top, const char *str, ui_color col)
{
    ui_type t = ty(d, font, size);
    return ui_text(d->c, &t, X(x), Y(top), str, col) / d->s;
}

static void tx_fit(pctx *d, int font, float size, float x, float top, float max_w, const char *str, ui_color col)
{
    ui_type t = ty(d, font, size);
    if (max_w > 0) ui_text_fit(d->c, &t, X(x), Y(top), S(max_w), str, col);
}

static void rr(pctx *d, float x, float y, float w, float h, float r, ui_color col)
{
    canvas_round_rect(d->c, X(x), Y(y), S(w), S(h), S(r), col);
}

static void rr_in(pctx *d, float x, float y, float w, float h, float r, float t, ui_color col)
{
    canvas_round_rect_outline(d->c, X(x), Y(y), S(w), S(h), S(r), S(t), col);
}

static void icon(pctx *d, int ic, float x, float y, ui_color shape)
{
    if (ic >= 0) uip_draw(d->c, ic, X(x), Y(y), S(24), shape, ui_hex(OVC_ACCENT_SOFT, 1));
}

/* The prompt for one of the page's controls: the keyboard's (the overlay's own keys), or the
   controller's buttons the game reads as A and B. */
enum { PH_MOVE, PH_CHOOSE, PH_BACK };

static int prompt(const choice_page *p, int which, int icons[2])
{
    static const int hints[] = {UIP_HINT_MOVE, UIP_HINT_SELECT, UIP_HINT_CLOSE};
    if (p->family == UIP_FAMILY_KEYBOARD) return uip_hint_icons(p->family, hints[which], icons);
    icons[0] = uip_pad_icon(p->family, which == PH_MOVE ? UIP_PAD_DPAD_VERTICAL : which == PH_CHOOSE ? p->pad_ok : p->pad_back);
    icons[1] = -1;
    return 1;
}

/* The entry's text on one line: its lines joined with a middle dot, a line in brackets kept with the
   one before it (Prinny 1: "<chapter> (9 hours left)", then "Remaining Prinnies: 1000", "Play Time ..."). */
static void one_line(const char *s, char *out, size_t cap)
{
    size_t n = 0;
    out[0] = 0;
    while (*s && n + 1 < cap) {
        const char *e = strchr(s, '\n');
        size_t len = e ? (size_t)(e - s) : strlen(s);
        while (len && (s[len - 1] == ' ' || s[len - 1] == '\r')) len--;
        while (len && *s == ' ') { s++; len--; }
        if (len) {
            const char *sep = !n ? "" : *s == '(' ? " " : " \xC2\xB7 ";
            int w = snprintf(out + n, cap - n, "%s%.*s", sep, (int)len, s);
            if (w < 0 || (size_t)w >= cap - n) { n = cap - 1; break; }
            n += (size_t)w;
        }
        if (!e) break;
        s = e + 1;
    }
}

static float max_scroll(const choice_page *p)
{
    float content = p->c.count ? (float)p->c.count * (CARD_H + CARD_GAP) - CARD_GAP : 0;
    return content - (VIEW_H - LIST_PAD) > 0 ? content - (VIEW_H - LIST_PAD) : 0;
}

/* Scrolls so the chosen card shows whole. */
static void follow(choice_page *p)
{
    float top = (float)p->sel * (CARD_H + CARD_GAP), room = VIEW_H - LIST_PAD;
    if (top < p->scroll) p->scroll = top;
    if (top + CARD_H > p->scroll + room) p->scroll = top + CARD_H - room;
    if (p->sel == 0) p->scroll = 0;
}

void choice_page_open(choice_page *p, const web_choices *c)
{
    p->c = *c;
    p->sel = 0;
    p->scroll = 0;
    p->hover_close = false;
    p->dirty = true;
}

int choice_page_input(choice_page *p, int input)
{
    switch (input) {
    case CHOICE_UP:
        if (p->sel > 0) p->sel--;
        break;
    case CHOICE_DOWN:
        if (p->sel + 1 < p->c.count) p->sel++;
        break;
    case CHOICE_OK:
        return p->c.count ? p->sel : CHOICE_CLOSED;
    case CHOICE_BACK:
        return CHOICE_CLOSED;
    default:
        break;
    }
    follow(p);
    p->dirty = true;
    return CHOICE_NONE;
}

static void layout(int win_w, int win_h, float *s, float *ox, float *oy);

int choice_page_mouse(choice_page *p, int win_w, int win_h, float x, float y, bool moved, bool clicked, float wheel)
{
    float s, ox, oy, dx, dy, at;
    bool over_close;
    int card = -1;
    layout(win_w, win_h, &s, &ox, &oy);
    dx = (x - ox) / s;   /* in the design's units */
    dy = (y - oy) / s;
    if (wheel != 0) {   /* the overlay's step: about a card */
        float sc = p->scroll - wheel * 60, maxs = max_scroll(p);
        p->scroll = sc < 0 ? 0 : sc > maxs ? maxs : sc;
        p->dirty = true;
    }
    over_close = dx >= PANEL_W - 54 && dx < PANEL_W - 14 && dy >= 14 && dy < 54;
    if (over_close != p->hover_close) {
        p->hover_close = over_close;
        p->dirty = true;
    }
    at = dy - LIST_TOP + p->scroll;
    if (dx >= CARD_X && dx < CARD_X + CARD_W && dy >= LIST_TOP && dy < FOOTER_Y && at >= 0) {
        int i = (int)(at / (CARD_H + CARD_GAP));
        if (i < p->c.count && at - (float)i * (CARD_H + CARD_GAP) < CARD_H) card = i;
    }
    if ((moved || wheel != 0) && card >= 0 && card != p->sel) {   /* focused without scrolling: it is in view */
        p->sel = card;
        p->dirty = true;
    }
    if (clicked && over_close) return CHOICE_CLOSED;
    if (clicked && card >= 0) return card;
    return CHOICE_NONE;
}

/* ---- layout -------------------------------------------------------------------------------- */

/* The panel scales with the window's height (1080p is 1x) and keeps a 5% margin on each side, as the
   overlay's; a window too small for 1x gets it smaller still. */
static void layout(int win_w, int win_h, float *s, float *ox, float *oy)
{
    float W = (float)win_w, H = (float)win_h, k = H / 1080.0f;
    if (k < 1) k = 1;
    if (k > W * 0.9f / PANEL_W) k = W * 0.9f / PANEL_W;
    if (k > H * 0.9f / PANEL_H) k = H * 0.9f / PANEL_H;
    if (k < 0.05f) k = 0.05f;
    *s = k;
    *ox = floorf((W - PANEL_W * k) / 2);
    *oy = floorf((H - PANEL_H * k) / 2);
}

void choice_page_layer(int win_w, int win_h, ov_layer *l)
{
    float s, ox, oy;
    memset(l, 0, sizeof *l);
    layout(win_w, win_h, &s, &ox, &oy);
    l->x = (int)ox;
    l->y = (int)oy;
    l->w = (int)ceilf(PANEL_W * s);
    l->h = (int)ceilf(PANEL_H * s);
    l->dim_r = (OVC_SCRIM >> 16) & 0xFF;
    l->dim_g = (OVC_SCRIM >> 8) & 0xFF;
    l->dim_b = OVC_SCRIM & 0xFF;
    l->dim_a = 158;   /* 0.62, the overlay's */
}

/* ---- drawing ------------------------------------------------------------------------------- */

/* The overlay's header without its pause pill (the game waits on the page): the icon tile, the
   game's name, the title, close. */
static void draw_header(pctx *d, const choice_page *p)
{
    ui_type name = ty(d, UI_MONO_500, 12);
    float name_w, iw;
    char title[160];

    canvas_round_rect_gradient(d->c, X(14), Y(14), S(64), S(64), S(16), ui_hex(0x7B63F0, 1), ui_hex(0x3F25C4, 1), 0, 0,
                               1, 1);
    iw = tw(d, UI_TITLE_700, 22, p->initials);
    tx(d, UI_TITLE_700, 22, 14 + (64 - iw) / 2, 14 + (64 - 22 * 1.2f) / 2, p->initials, ui_hex(0xFFFFFF, 1));

    name.spacing = 2 * d->s;
    name.upper = true;
    name_w = ui_text_width(&name, p->game) / d->s;
    if (name_w > 0) ui_text_fit(d->c, &name, X(96), Y(19.5f), S(name_w + 1), p->game, ui_hex(OVC_ACCENT_SOFT, 1));

    snprintf(title, sizeof title, "%s / Save Data", p->title);
    tx_fit(d, UI_TITLE_600, 28, 96, 40, PANEL_W - 54 - 16 - 96, title, ui_hex(OVC_TEXT, 1));

    /* close (Back) */
    rr(d, PANEL_W - 54, 14, 40, 40, 10, ui_hex(0xFFFFFF, p->hover_close ? 0.12f : 0.06f));
    {
        float mx = PANEL_W - 34, my = 34, h = 4.2f;
        canvas_line(d->c, X(mx - h), Y(my - h), X(mx + h), Y(my + h), S(1.6f), ui_hex(OVC_MUTED, 1));
        canvas_line(d->c, X(mx - h), Y(my + h), X(mx + h), Y(my - h), S(1.6f), ui_hex(OVC_MUTED, 1));
    }
}

static void draw_card(pctx *d, const choice_page *p, int i, float y)
{
    bool focused = i == p->sel;
    float x = CARD_X, right = CARD_X + CARD_W - 16, nw;
    char num[12], sub[sizeof p->c.text[0]];

    if (focused) {
        rr(d, x, y, CARD_W, CARD_H, 12, ui_hex(0xFFFFFF, 0.045f));
        rr_in(d, x, y, CARD_W, CARD_H, 12, 2, ui_hex(OVC_ACCENT, 0.7f));
    }
    /* the entry's number (the page's own button) */
    if (focused) {
        rr(d, x + 14, y + 14, 40, 40, 10, ui_hex(OVC_ACCENT, 1));
    } else {
        rr(d, x + 14, y + 14, 40, 40, 10, ui_hex(0xFFFFFF, 0.05f));
        rr_in(d, x + 14, y + 14, 40, 40, 10, 1, ui_hex(0xFFFFFF, 0.08f));
    }
    snprintf(num, sizeof num, "%d", i + 1);
    nw = tw(d, UI_TITLE_600, 16, num);
    tx(d, UI_TITLE_600, 16, x + 14 + (40 - nw) / 2, y + 14 + (40 - 19.2f) / 2, num,
       ui_hex(focused ? 0xFFFFFF : OVC_TEXT, 1));

    if (focused) {   /* the Choose hint */
        int ic[2];
        float w = tw(d, UI_FONT_500, 13, "Choose");
        tx(d, UI_FONT_500, 13, right - w, y + (CARD_H - 15.6f) / 2, "Choose", ui_hex(OVC_MUTED, 1));
        right -= w + 6;
        if (prompt(p, PH_CHOOSE, ic) > 0) {
            icon(d, ic[0], right - 24, y + (CARD_H - 24) / 2, ui_hex(OVC_HINT, 1));
            right -= 24;
        }
        right -= 16;
    }

    one_line(p->c.text[i], sub, sizeof sub);
    if (sub[0]) {
        tx_fit(d, UI_FONT_500, 15, x + 70, y + 15, right - x - 70, p->c.title[i], ui_hex(OVC_TEXT, 1));
        tx_fit(d, UI_FONT_500, 13, x + 70, y + 36, right - x - 70, sub, ui_hex(OVC_MUTED, 1));
    } else {
        tx_fit(d, UI_FONT_500, 15, x + 70, y + (CARD_H - 18) / 2, right - x - 70, p->c.title[i], ui_hex(OVC_TEXT, 1));
    }
}

static void draw_list(pctx *d, const choice_page *p)
{
    float content = p->c.count ? (float)p->c.count * (CARD_H + CARD_GAP) - CARD_GAP : 0;
    float maxs = max_scroll(p);
    float sc = p->scroll > maxs ? maxs : p->scroll < 0 ? 0 : p->scroll;
    ui_clip saved = canvas_push_clip(d->c, X(0), Y(LIST_TOP), S(PANEL_W), S(VIEW_H));
    for (int i = 0; i < p->c.count; i++) {
        float y = LIST_TOP + (float)i * (CARD_H + CARD_GAP) - sc;
        if (y + CARD_H < LIST_TOP || y > FOOTER_Y) continue;
        draw_card(d, p, i, y);
    }
    if (sc < maxs - 0.5f)   /* more below: the overlay's fade */
        canvas_gradient_rect(d->c, X(0), Y(FOOTER_Y - 40), S(PANEL_W), S(40), ui_hex(OVC_PANEL, 0),
                             ui_hex(OVC_PANEL, 0.94f), false);
    canvas_pop_clip(d->c, saved);
    if (maxs > 0) {   /* the overlay's scroll bar */
        float track = VIEW_H - LIST_PAD, th = track * VIEW_H / (content + LIST_PAD);
        if (th < 24) th = 24;
        rr(d, PANEL_W - 7, LIST_TOP + (track - th) * (sc / maxs), 3, th, 1.5f, ui_hex(0xFFFFFF, 0.12f));
    }
}

static void draw_footer(pctx *d, const choice_page *p)
{
    static const char *const names[] = {"Move", "Choose", "Back"};
    float x = 14, hy = FOOTER_Y + 18, fh = PANEL_H - FOOTER_Y;
    {
        /* the footer's tint, rounded with the panel's bottom corners */
        ui_clip saved = canvas_push_clip(d->c, X(0), Y(FOOTER_Y), S(PANEL_W), S(fh));
        rr(d, 0, FOOTER_Y - 16, PANEL_W, fh + 16, 16, ui_hex(OVC_SCRIM, 0.35f));
        canvas_pop_clip(d->c, saved);
    }
    rr(d, 0, FOOTER_Y, PANEL_W, 1, 0, ui_hex(0xFFFFFF, 0.08f));
    for (int h = 0; h < 3; h++) {
        int ic[2], n = prompt(p, h, ic);
        for (int j = 0; j < n; j++) {
            icon(d, ic[j], x, hy, ui_hex(OVC_HINT, 1));
            x += 24 + 2;
        }
        x += 2;
        x += tx(d, UI_FONT_500, 12, x, hy + 4.5f, names[h], ui_hex(OVC_HINT, 1)) + 16;
    }
}

void choice_page_draw(choice_page *p, canvas *c, int win_w, int win_h)
{
    pctx dd, *d = &dd;
    ov_layer l;
    choice_page_layer(win_w, win_h, &l);
    d->c = c;
    layout(win_w, win_h, &d->s, &d->ox, &d->oy);
    d->ox -= (float)l.x;   /* drawn on the panel's own canvas */
    d->oy -= (float)l.y;
    rr(d, 0, 0, PANEL_W, PANEL_H, 16, ui_hex(OVC_PANEL, 0.94f));
    rr_in(d, 0, 0, PANEL_W, PANEL_H, 16, 1, ui_hex(0xFFFFFF, 0.08f));
    draw_header(d, p);
    draw_list(d, p);
    draw_footer(d, p);
    p->dirty = false;
}
