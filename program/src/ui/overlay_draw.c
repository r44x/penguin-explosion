/* The overlay's layout and drawing, measured from the PCUP Overlay design (Penpot): the full
   layout, an 850 x 594 panel scaled with the window's height (1080p is 1x), and the compact one
   (the PSP boards, 480 x 272) that fills the window at 1x when the panel and its 5% margins don't
   fit. All positions below are the design's, in panel units; the d->s scale turns them to pixels.
   Drawing records hit rectangles for the mouse (overlay.c). */
#include "ui/overlay_internal.h"

#include "ui/ui_prompts.h"
#include "ui/ui_text.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const uint32_t ov_player_colors[OV_MAX_PLAYERS] = {
    0xEF4444, 0x22C55E, 0x3B82F6, 0xEC4899, 0xEAB308, 0x06B6D4, 0xF97316, 0xA855F7, 0x000000, 0xFFFFFF,
    0xEF4444, 0x22C55E, 0x3B82F6, 0xEC4899, 0xEAB308, 0x06B6D4,
};

#define FULL_W 850.0f
#define FULL_H 594.0f

typedef struct {
    overlay *o;
    canvas *c;
    float s, ox, oy;          /* scale, and the panel's top left in the window's pixels */
    float bx, by;             /* the canvas's top left in the window (hits are in window pixels) */
    float pw, ph;             /* the panel, in design units */
    bool compact;
    float hx0, hy0, hx1, hy1; /* hits are cut to this (the scrolling list) */
    float ddx, ddy;           /* the open dropdown's box */
    bool dd_seen;
} dctx;

/* window pixels first, then the canvas's corner: a layer lands on exactly the same pixels */
#define X(v) (d->ox + (v) * d->s - d->bx)
#define Y(v) (d->oy + (v) * d->s - d->by)
#define S(v) ((v) * d->s)

static ui_color hexa(uint32_t rgb, float a) { return ui_hex(rgb, a); }

static ui_type ty(const dctx *d, int font, float size, float line)
{
    return ui_type_of(font, size * d->s, line);
}

static float tw(const dctx *d, int font, float size, const char *str)
{
    ui_type t = ty(d, font, size, 1.2f);
    return ui_text_width(&t, str) / d->s;
}

static float tx(dctx *d, int font, float size, float x, float top, const char *str, ui_color col)
{
    ui_type t = ty(d, font, size, 1.2f);
    return ui_text(d->c, &t, X(x), Y(top), str, col) / d->s;
}

static float tx_fit(dctx *d, int font, float size, float x, float top, float max_w, const char *str, ui_color col)
{
    ui_type t = ty(d, font, size, 1.2f);
    if (max_w <= 0) return 0;
    return ui_text_fit(d->c, &t, X(x), Y(top), S(max_w), str, col) / d->s;
}

/* Lines of str wrapped to max_w (drawn when draw is set). */
static int wrap(dctx *d, bool draw, int font, float size, float line, float x, float top, float max_w, const char *str,
                ui_color col)
{
    ui_type t = ty(d, font, size, line);
    return ui_text_wrap(draw ? d->c : NULL, &t, X(x), Y(top), S(max_w), str, col);
}

static void rr(dctx *d, float x, float y, float w, float h, float r, ui_color col)
{
    canvas_round_rect(d->c, X(x), Y(y), S(w), S(h), S(r), col);
}

static void rr_in(dctx *d, float x, float y, float w, float h, float r, float t, ui_color col)
{
    canvas_round_rect_outline(d->c, X(x), Y(y), S(w), S(h), S(r), S(t), col);
}

static void icon(dctx *d, int ic, float x, float y, float size, ui_color shape, ui_color hi)
{
    if (ic >= 0) uip_draw(d->c, ic, X(x), Y(y), S(size), shape, hi);
}

static void hit(dctx *d, int kind, int a, int b, float x, float y, float w, float h)
{
    float x0 = x > d->hx0 ? x : d->hx0, y0 = y > d->hy0 ? y : d->hy0;
    float x1 = x + w < d->hx1 ? x + w : d->hx1, y1 = y + h < d->hy1 ? y + h : d->hy1;
    if (x1 > x0 && y1 > y0) ov_add_hit(d->o, kind, a, b, X(x0) + d->bx, Y(y0) + d->by, S(x1 - x0), S(y1 - y0));
}

static void hit_clip(dctx *d, float x, float y, float w, float h)
{
    d->hx0 = x; d->hy0 = y; d->hx1 = x + w; d->hy1 = y + h;
}

static ui_clip clip(dctx *d, float x, float y, float w, float h)
{
    return canvas_push_clip(d->c, X(x), Y(y), S(w), S(h));
}

/* A button: h tall, the label (Inter Tight 600 13) 14 in from each side. */
enum { BTN_NORMAL, BTN_PRIMARY, BTN_DANGER, BTN_DIALOG_PRIMARY, BTN_DIALOG_DANGER, BTN_HOVER = 0x100 };

static float button_w(const dctx *d, const char *label) { return tw(d, UI_FONT_600, 13, label) + 28; }

static void button(dctx *d, float x, float y, float h, const char *label, int style, float alpha)
{
    float w = button_w(d, label);
    ui_color bg, fg;
    switch (style & ~BTN_HOVER) {
    case BTN_PRIMARY: bg = hexa(OVC_ACCENT, alpha); fg = hexa(0xFFFFFF, alpha); break;
    case BTN_DANGER: bg = hexa(OVC_DANGER, 0.12f * alpha); fg = hexa(OVC_DANGER_TEXT, alpha); break;
    /* a confirmation's purple button is the subdued accent of the chosen player chip, so the
     * focus ring around it stays readable */
    case BTN_DIALOG_PRIMARY: bg = hexa(OVC_ACCENT_DEEP, alpha); fg = hexa(0xFFFFFF, alpha); break;
    case BTN_DIALOG_DANGER: bg = hexa(OVC_DANGER, 0.14f * alpha); fg = hexa(OVC_DANGER_TEXT, alpha); break;
    default: bg = hexa(0xFFFFFF, 0.06f * alpha); fg = hexa(OVC_TEXT, alpha); break;
    }
    rr(d, x, y, w, h, 8, bg);
    if (style & BTN_HOVER) rr(d, x, y, w, h, 8, hexa(0xFFFFFF, 0.07f * alpha));   /* under the label */
    tx(d, UI_FONT_600, 13, x + 14, y + (h - 15.6f) / 2, label, fg);
}

/* ---- header -------------------------------------------------------------------------------- */

static void draw_header(dctx *d)
{
    overlay *o = d->o;
    const ov_def *def = o->def;
    bool cp = d->compact;
    float tile = cp ? 32.0f : 64.0f, tx0 = cp ? 8.0f : 14.0f, ty0 = cp ? 10.0f : 14.0f;
    float nx = cp ? 48.0f : 96.0f, ny = cp ? 10.5f : 19.5f, nsize = cp ? 9.0f : 12.0f;
    float py = cp ? 8.0f : 18.0f, ph = cp ? 16.0f : 18.0f;
    float cs = cp ? 32.0f : 40.0f, cx = cp ? d->pw - 40 : d->pw - 54, cy = cp ? 10.0f : 14.0f;
    const char *status = def->pauses ? "Game is paused" : "Game is playing";
    uint32_t scol = def->pauses ? OVC_PAUSE : 0x4ADE80;
    ui_type name = ty(d, UI_MONO_500, nsize, 1.2f);
    float name_w, pill_w, px;
    char initials[8];

    /* the icon tile and its initials */
    canvas_round_rect_gradient(d->c, X(tx0), Y(ty0), S(tile), S(tile), S(cp ? 8.0f : 16.0f), ui_hex(0x7B63F0, 1),
                               ui_hex(0x3F25C4, 1), 0, 0, 1, 1);
    snprintf(initials, sizeof initials, "%s", def->initials);
    {
        float isz = cp ? 11.0f : 22.0f, iw = tw(d, UI_TITLE_700, isz, initials);
        tx(d, UI_TITLE_700, isz, tx0 + (tile - iw) / 2, ty0 + (tile - isz * 1.2f) / 2, initials, ui_hex(0xFFFFFF, 1));
    }

    /* the game's name (mono, spaced, upper case), then the status pill */
    name.spacing = (cp ? 1.4f : 2) * d->s;
    name.upper = true;
    pill_w = 20 + tw(d, UI_FONT_500, 11, status) + 8;
    name_w = ui_text_width(&name, def->game) / d->s;
    if (cp) {
        float room = (cx - 55) - pill_w - 6 - nx;
        if (name_w > room) name_w = room;
    }
    if (name_w > 0) ui_text_fit(d->c, &name, X(nx), Y(ny), S(name_w + 1), def->game, hexa(OVC_ACCENT_SOFT, 1));
    px = nx + name_w + (cp ? 6.0f : 10.0f);
    rr(d, px, py, pill_w, ph, ph / 2, hexa(scol, 0.1f));
    if (def->pauses) {
        rr(d, px + 8, py + (ph - 7) / 2, 2, 7, 0.6f, hexa(scol, 1));
        rr(d, px + 12, py + (ph - 7) / 2, 2, 7, 0.6f, hexa(scol, 1));
    } else {
        float my = py + ph / 2;
        canvas_triangle(d->c, X(px + 8), Y(my - 3.5f), X(px + 8), Y(my + 3.5f), X(px + 14), Y(my), hexa(scol, 1));
    }
    tx(d, UI_FONT_500, 11, px + 20, py + (ph - 13.2f) / 2, status, hexa(scol, 1));

    /* the project's title */
    if (cp) tx_fit(d, UI_TITLE_600, 16, nx, 24, cx - 8 - nx, def->title, hexa(OVC_TEXT, 1));
    else tx_fit(d, UI_TITLE_600, 28, nx, 40, cx - 16 - nx, def->title, hexa(OVC_TEXT, 1));

    /* close */
    {
        bool hover = ov_hovered(o, HIT_CLOSE, 0);
        float mx = cx + cs / 2, my = cy + cs / 2, h = 4.2f;
        ui_color xc = hexa(hover ? OVC_TEXT : OVC_MUTED, 1);
        rr(d, cx, cy, cs, cs, cp ? 8.0f : 10.0f, hexa(0xFFFFFF, hover ? 0.12f : 0.06f));
        canvas_line(d->c, X(mx - h), Y(my - h), X(mx + h), Y(my + h), S(1.6f), xc);
        canvas_line(d->c, X(mx - h), Y(my + h), X(mx + h), Y(my - h), S(1.6f), xc);
    }
    hit(d, HIT_CLOSE, 0, 0, cx, cy, cs, cs);
}

/* ---- tabs ---------------------------------------------------------------------------------- */

static void hint_icon(dctx *d, int hint, float x, float y, ui_color shape)
{
    int ic[2];
    if (uip_hint_icons(d->o->family, hint, ic) > 0) icon(d, ic[0], x, y, 24, shape, hexa(OVC_ACCENT_SOFT, 1));
}

static void draw_tabs(dctx *d)
{
    overlay *o = d->o;
    bool cp = d->compact;
    float y0 = cp ? 52.0f : 94.0f, th = cp ? 40.0f : 56.0f, ly = cp ? 60.0f : 113.0f, iy = cp ? 89.0f : 147.0f;
    float gap = cp ? 0.0f : 4.0f, sep_gap = cp ? 4.0f : 12.0f, sys_gap = cp ? 5.0f : 13.0f, sep_y = cp ? 61.0f : 112.0f;
    float start = cp ? 36.0f : 48.0f, end_room = cp ? d->pw - 36 : d->pw;
    float xs[OV_TABS], ws[OV_TABS], sep_x = -1, x = 0, off = 0;
    bool any = false;

    for (int t = 0; t < OV_TABS; t++) {
        xs[t] = ws[t] = 0;
        if (!ov_tab_shown(o, t)) continue;
        if (t == OV_TAB_SYSTEM && any) {
            sep_x = x - gap + sep_gap;
            x = sep_x + sys_gap;
        }
        xs[t] = x;
        /* measured in the active weight, so a tab keeps its width when it's selected and the
         * tabs after it don't shift */
        ws[t] = tw(d, UI_FONT_600, 15, ov_tab_names[t]) + 36;
        x += ws[t] + gap;
        any = true;
    }
    x -= gap;   /* the tabs' total width */
    if (cp) {
        float room = end_room - start;
        float a0 = xs[o->tab], a1 = xs[o->tab] + ws[o->tab];
        /* the tab after the active one stays whole, so the way on is always readable */
        for (int t = o->tab + 1; t < OV_TABS; t++)
            if (ov_tab_shown(o, t)) { a1 = xs[t] + ws[t]; break; }
        if (a1 > room) off = a1 - room;
        if (a0 - off < 0) off = a0;
        if (x - off < room) off = x > room ? x - room : 0;
    }

    hint_icon(d, UIP_HINT_TAB_PREV, cp ? 8.0f : 14.0f, cp ? 60.0f : 110.0f, hexa(OVC_HINT, 1));
    hit(d, HIT_TAB_PREV, 0, 0, cp ? 4.0f : 10.0f, y0, 32, th);
    {
        ui_clip saved = clip(d, start, y0, end_room - start, th);
        float hx0 = d->hx0, hx1 = d->hx1;
        d->hx0 = start;
        d->hx1 = end_room;
        for (int t = 0; t < OV_TABS; t++) {
            float tx0 = start + xs[t] - off;
            bool active = o->tab == t;
            float lw, lx;
            if (!ov_tab_shown(o, t)) continue;
            lw = tw(d, active ? UI_FONT_600 : UI_FONT_500, 15, ov_tab_names[t]);
            lx = tx0 + (ws[t] - lw) * 0.5f;   /* centred in the width the bold label needs */
            tx(d, active ? UI_FONT_600 : UI_FONT_500, 15, lx, ly, ov_tab_names[t], hexa(active ? OVC_TEXT : OVC_MUTED, 1));
            if (ov_tab_pending(o, t)) canvas_ellipse(d->c, X(lx + lw + 5), Y(ly + 4), S(3), S(3), hexa(OVC_ACCENT_SOFT, 1));
            if (active) rr(d, tx0, iy, ws[t], 3, 2, hexa(OVC_ACCENT, 1));
            hit(d, HIT_TAB, t, 0, tx0, y0, ws[t], th);
        }
        if (sep_x >= 0) rr(d, start + sep_x - off, sep_y, 1, 20, 0, hexa(0xFFFFFF, 0.12f));
        if (cp && x - off > end_room - start + 0.5f)
            canvas_gradient_rect(d->c, X(end_room - 64), Y(y0), S(64), S(th), hexa(OVC_PANEL, 0), hexa(OVC_PANEL, 1), true);
        canvas_pop_clip(d->c, saved);
        d->hx0 = hx0;
        d->hx1 = hx1;
    }
    {
        float nx = cp ? d->pw - 32 : start + x + 10;
        hint_icon(d, UIP_HINT_TAB_NEXT, nx, cp ? 60.0f : 110.0f, hexa(OVC_HINT, 1));
        hit(d, HIT_TAB_NEXT, 0, 0, nx - 4, y0, 32, th);
    }
    rr(d, 0, y0 + th, d->pw, 1, 0, hexa(0xFFFFFF, 0.08f));
}

/* ---- rows ---------------------------------------------------------------------------------- */

static float item_height(dctx *d, int i, float w)
{
    const overlay *o = d->o;
    const ov_row *r = ov_vis_row(o, i);
    if (!r) return 56;
    if (r->type == OVR_SEPARATOR) return 9;
    if (r->type == OVR_INFO) {
        if (r->info == OVI_STATS) return 34;
        if (r->info == OVI_ABOUT) {
            int nl = o->def->licences[0] ? wrap(d, false, UI_FONT_400, 12, 1.5f, 0, 0, w - 32, o->def->licences, ui_hex(0, 0)) : 0;
            int nd = o->def->disclaimer[0] ? wrap(d, false, UI_FONT_400, 11, 1.5f, 0, 0, w - 32, o->def->disclaimer, ui_hex(0, 0)) : 0;
            return 33 + (float)nl * 18 + 8 + (float)nd * 16.5f + 8;
        }
        return 20 + (float)wrap(d, false, UI_FONT_400, 13, 1.5f, 0, 0, w - 32, r->text, ui_hex(0, 0)) * 19.5f;
    }
    return 56;
}

static const char *host_text(const overlay *o, const char *source, char *out, size_t cap)
{
    out[0] = 0;
    if (o->host.text && source[0]) o->host.text(o->host.user, source, out, cap);
    return out;
}

static float draw_segmented(dctx *d, int i, const ov_row *r, int p, float right, float y, float alpha)
{
    ov_choice c[OV_MAX_LIST];
    int n = ov_row_choices(d->o, r, p, c, OV_MAX_LIST);
    const char *v = ov_row_value(d->o, r, p, 0);
    float ws[OV_MAX_LIST], total = 8, x;
    for (int k = 0; k < n; k++) {
        bool sel = strcmp(c[k].value, v) == 0;
        ws[k] = tw(d, sel ? UI_FONT_600 : UI_FONT_500, 13, c[k].label) + 28;
        total += ws[k] + (k ? 2.0f : 0.0f);
    }
    x = right - total;
    rr(d, x, y + 8, total, 40, 10, hexa(0xFFFFFF, 0.05f * alpha));
    x += 4;
    for (int k = 0; k < n; k++) {
        bool sel = strcmp(c[k].value, v) == 0;
        if (sel) rr(d, x, y + 12, ws[k], 32, 7, hexa(OVC_ACCENT, alpha));
        tx(d, sel ? UI_FONT_600 : UI_FONT_500, 13, x + 14, y + 12 + 8.2f, c[k].label,
           sel ? hexa(0xFFFFFF, alpha) : hexa(OVC_MUTED, alpha));
        hit(d, HIT_SEGMENT, i, k, x, y + 12, ws[k], 32);
        x += ws[k] + 2;
    }
    return right - total;
}

static float draw_dropdown(dctx *d, int i, const ov_row *r, int p, float right, float y, float alpha)
{
    char label[96];
    float x = right - 240;
    bool open = d->o->dd_open && d->o->dd_vis == i;
    ov_row_value_label(d->o, r, p, label, sizeof label);
    rr(d, x, y + 8, 240, 40, 10, hexa(0xFFFFFF, 0.05f * alpha));
    rr_in(d, x, y + 8, 240, 40, 10, 1, open ? hexa(OVC_ACCENT, 0.9f) : hexa(0xFFFFFF, 0.08f * alpha));
    tx_fit(d, UI_FONT_500, 14, x + 14, y + 8 + 11.5f, 240 - 14 - 40, label, hexa(OVC_TEXT, alpha));
    {
        float cx = x + 216.5f, cy = y + 8 + 18.5f;
        if (open) {
            canvas_line(d->c, X(cx), Y(cy + 3.5f), X(cx + 3.5f), Y(cy), S(1.6f), hexa(OVC_MUTED, alpha));
            canvas_line(d->c, X(cx + 3.5f), Y(cy), X(cx + 7), Y(cy + 3.5f), S(1.6f), hexa(OVC_MUTED, alpha));
        } else {
            canvas_line(d->c, X(cx), Y(cy), X(cx + 3.5f), Y(cy + 3.5f), S(1.6f), hexa(OVC_MUTED, alpha));
            canvas_line(d->c, X(cx + 3.5f), Y(cy + 3.5f), X(cx + 7), Y(cy), S(1.6f), hexa(OVC_MUTED, alpha));
        }
    }
    if (open) {
        d->ddx = x;
        d->ddy = y + 8;
        d->dd_seen = true;
    }
    hit(d, HIT_DROPDOWN, i, 0, x, y + 8, 240, 40);
    return x;
}

/* A text field the width of a dropdown: the value, or while typed into, the new text and a caret. */
static float draw_text_field(dctx *d, int i, const ov_row *r, int p, float right, float y, float alpha)
{
    const overlay *o = d->o;
    bool editing = o->editing && o->ed_vis == i;
    const char *v = editing ? o->ed_buf : ov_row_value(o, r, p, 0);
    float x = right - 240, w;
    rr(d, x, y + 8, 240, 40, 10, hexa(0xFFFFFF, (editing ? 0.08f : 0.05f) * alpha));
    rr_in(d, x, y + 8, 240, 40, 10, editing ? 2.0f : 1.0f, editing ? hexa(OVC_ACCENT, 0.9f) : hexa(0xFFFFFF, 0.08f * alpha));
    if (editing) {
        /* the end of a long text stays in view, next to the caret */
        ui_clip saved = clip(d, x + 12, y + 8, 240 - 24, 40);
        float tw0 = tw(d, UI_FONT_500, 14, v), tx0 = tw0 > 240 - 32 ? x + 14 - (tw0 - (240 - 32)) : x + 14;
        w = tx(d, UI_FONT_500, 14, tx0, y + 8 + 11.5f, v, hexa(OVC_TEXT, alpha));
        rr(d, tx0 + w + 1.5f, y + 8 + 10, 1.5f, 20, 0.75f, hexa(OVC_ACCENT_SOFT, 1));
        canvas_pop_clip(d->c, saved);
    } else {
        tx_fit(d, UI_FONT_500, 14, x + 14, y + 8 + 11.5f, 240 - 28, v, hexa(OVC_TEXT, alpha));
    }
    hit(d, HIT_TEXT, i, 0, x, y + 8, 240, 40);
    return x;
}

static float draw_slider(dctx *d, int i, const ov_row *r, float right, float y, float alpha)
{
    char val[32];
    float v = (float)atof(ov_row_value(d->o, r, 0, 0)), t = (v - r->min) / (r->max - r->min), x = right - 240;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    rr(d, x, y + 26, 192, 4, 2, hexa(0xFFFFFF, 0.12f * alpha));
    if (t > 0) rr(d, x, y + 26, 192 * t, 4, 2, hexa(OVC_ACCENT, alpha));
    canvas_ellipse(d->c, X(x + 192 * t), Y(y + 28), S(12), S(12), hexa(OVC_ACCENT, 0.35f * alpha));
    canvas_ellipse(d->c, X(x + 192 * t), Y(y + 28), S(8), S(8), hexa(0xFFFFFF, alpha));
    snprintf(val, sizeof val, "%g%s", v, r->unit);
    tx(d, UI_MONO_500, 13, right - tw(d, UI_MONO_500, 13, val), y + 20, val, hexa(OVC_TEXT, alpha));
    hit(d, HIT_SLIDER, i, 0, x, y + 8, 192, 40);
    return x;
}

static float draw_toggle(dctx *d, int i, const ov_row *r, int p, float right, float y, float alpha)
{
    bool on = r->nchoices > 1 && strcmp(ov_row_value(d->o, r, p, 0), r->choices[1].value) == 0;
    float x = right - 44;
    rr(d, x, y + 16, 44, 24, 12, on ? hexa(OVC_ACCENT, alpha) : hexa(0xFFFFFF, 0.12f * alpha));
    canvas_ellipse(d->c, X(x + (on ? 23.0f : 3.0f) + 9), Y(y + 19 + 9), S(9), S(9), hexa(0xFFFFFF, alpha));
    hit(d, HIT_TOGGLE, i, 0, x, y + 8, 44, 40);
    return x;
}

static const char *const stick_dirs[4] = {"Up", "Down", "Left", "Right"};

static float draw_bindings(dctx *d, int i, const ov_row *r, bool focused, float right, float y)
{
    overlay *o = d->o;
    for (int k = 0; k < 2; k++) {
        float x = right - (k ? 116.0f : 240.0f), cy = y + 8;
        bool waiting = o->rebind && o->rb_vis == i && o->rb_col == k;
        const char *v = ov_row_value(o, r, o->player, k);
        rr(d, x, cy, 116, 40, 8, hexa(0xFFFFFF, 0.05f));
        if (waiting) {
            /* the cell drains as the 5 seconds run out */
            float left = 1 - (float)(o->now - o->rb_start) / (float)OV_REBIND_MS;
            char msg[48];
            ui_clip saved;
            if (left < 0) left = 0;
            saved = clip(d, x, cy, 116 * left, 40);
            rr(d, x, cy, 116, 40, 8, hexa(OVC_ACCENT, 0.28f));
            canvas_pop_clip(d->c, saved);
            rr_in(d, x, cy, 116, 40, 8, 2, hexa(OVC_ACCENT, 0.9f));
            if (k == 0 && r->stick) snprintf(msg, sizeof msg, "Press %s", stick_dirs[o->rb_step < 4 ? o->rb_step : 3]);
            else snprintf(msg, sizeof msg, "%s", k == 0 ? "Press a key" : r->stick ? "Move a stick" : "Press a button");
            {
                float w = tw(d, UI_FONT_500, 12, msg);
                if (w > 104) w = 104;
                tx_fit(d, UI_FONT_500, 12, x + (116 - w) / 2, cy + 12.5f, 104, msg, hexa(OVC_TEXT, 1));
            }
        } else {
            int ic = -1;
            rr_in(d, x, cy, 116, 40, 8, focused && o->col == k && o->zone == 0 ? 2.0f : 1.0f,
                  focused && o->col == k && o->zone == 0 ? hexa(OVC_ACCENT, 0.7f) : hexa(0xFFFFFF, 0.08f));
            if (k == 0) ic = strchr(v, ',') ? -1 : uip_key_icon(v);
            else if (v[0]) {
                int pad = uip_pad_from_name(v);
                ic = pad >= 0 ? uip_pad_icon(ov_binding_family(o, o->player), pad) : -1;
            }
            if (ic >= 0) {
                icon(d, ic, x + 46, cy + 8, 24, hexa(OVC_TEXT, 1), hexa(OVC_ACCENT_SOFT, 1));
            } else {
                char label[64];
                float w;
                if (k == 0 || !v[0]) overlay_key_label(v, label, sizeof label);
                else snprintf(label, sizeof label, "%s", v);
                w = tw(d, UI_MONO_500, 12, label);
                if (w > 104) w = 104;
                tx_fit(d, UI_MONO_500, 12, x + (116 - w) / 2, cy + 12.5f, 104, label,
                       v[0] ? hexa(OVC_TEXT, 1) : hexa(OVC_FAINT, 1));
            }
        }
        hit(d, HIT_BIND, i, k, x, cy, 116, 40);
    }
    return right - 240;
}

static void draw_info(dctx *d, const ov_row *r, float x, float y, float w)
{
    const overlay *o = d->o;
    char buf[512];
    if (r->info == OVI_STATS) {
        char *tab;
        float cw;
        host_text(o, r->source, buf, sizeof buf);
        if (!buf[0]) snprintf(buf, sizeof buf, "No saves found");
        tab = strchr(buf, '\t');
        if (tab) *tab++ = 0;
        cw = tx(d, UI_FONT_500, 13, x + 16, y + 10, buf, hexa(OVC_STATS, 1));
        if (tab) tx_fit(d, UI_FONT_400, 13, x + 16 + cw + 8, y + 10, w - 32 - cw - 8, tab, hexa(OVC_MUTED, 1));
    } else if (r->info == OVI_ABOUT) {
        const char *ver = o->def->version[0] ? o->def->version : host_text(o, "version", buf, sizeof buf);
        float ly = y + 33;
        tx_fit(d, UI_MONO_500, 12, x + 16, y + 10, w - 32, ver, hexa(OVC_MUTED, 1));
        if (o->def->licences[0])
            ly += 18 * (float)wrap(d, true, UI_FONT_400, 12, 1.5f, x + 16, ly, w - 32, o->def->licences, hexa(OVC_MUTED, 1));
        if (o->def->disclaimer[0])
            wrap(d, true, UI_FONT_400, 11, 1.5f, x + 16, ly + 8, w - 32, o->def->disclaimer, hexa(OVC_FAINT, 1));
    } else {
        wrap(d, true, UI_FONT_400, 13, 1.5f, x + 16, y + 10, w - 32, r->text, hexa(OVC_MUTED, 1));
    }
}

static void draw_item(dctx *d, int i, float x, float y, float w, float h)
{
    overlay *o = d->o;
    const ov_row *r = ov_vis_row(o, i);
    bool focused = i == o->focus && o->zone == 0 && ov_vis_focusable(o, i) && o->ring;   /* shown after a key or a pad */
    bool dis = ov_vis_disabled(o, i);
    float alpha = dis ? 0.4f : 1, right = x + w - 8, left;
    int p = r && r->per_player ? o->player : 0;
    const char *label, *sub = "";
    char subbuf[256];
    bool mono_sub = false;
    ui_color lcol;

    if (r && r->type == OVR_SEPARATOR) { rr(d, x, y + 4, w, 1, 0, hexa(0xFFFFFF, 0.08f)); return; }
    if (r && r->type == OVR_INFO) { draw_info(d, r, x, y, w); return; }
    if (focused || (ov_hovered(o, HIT_ROW, i) && ov_vis_focusable(o, i)))
        rr(d, x, y, w, h, 12, hexa(0xFFFFFF, 0.045f));   /* hover: the background only */
    if (focused) rr_in(d, x, y, w, h, 12, 2, hexa(OVC_ACCENT, 0.7f));
    hit(d, HIT_ROW, i, 0, x, y, w, h);

    if (!r) {   /* "Remove player" */
        float bw = button_w(d, "Remove");
        button(d, right - bw, y + 8, 40, "Remove", BTN_DANGER, 1);
        hit(d, HIT_BUTTON, i, 0, right - bw, y + 8, bw, 40);
        tx_fit(d, UI_FONT_500, 15, x + 16, y + 19, right - bw - 16 - x - 16, "Remove player", hexa(OVC_TEXT, 1));
        return;
    }
    switch (r->type) {
    case OVR_TOGGLE: left = draw_toggle(d, i, r, p, right, y, alpha); break;
    case OVR_SEGMENTED: left = draw_segmented(d, i, r, p, right, y, alpha); break;
    case OVR_DROPDOWN: left = draw_dropdown(d, i, r, p, right, y, alpha); break;
    case OVR_SLIDER: left = draw_slider(d, i, r, right, y, alpha); break;
    case OVR_TEXT: left = draw_text_field(d, i, r, p, right, y, alpha); break;
    case OVR_BINDING: left = draw_bindings(d, i, r, focused, right, y); break;
    case OVR_ACTION: {
        int style = r->style == OVS_PRIMARY ? BTN_PRIMARY : r->style == OVS_DANGER ? BTN_DANGER : BTN_NORMAL;
        float bw = button_w(d, r->button);
        left = right - bw;
        button(d, left, y + 8, 40, r->button, style, 1);
        hit(d, HIT_BUTTON, i, 0, left, y + 8, bw, 40);
        break;
    }
    default: left = right; break;
    }

    label = r->label;
    if (r->sub_source[0]) {
        sub = host_text(o, r->sub_source, subbuf, sizeof subbuf);
        mono_sub = true;
    } else if (r->sub[0]) {
        sub = r->sub;
    }
    lcol = hexa(r->danger ? OVC_DANGER_TEXT : OVC_TEXT, alpha);
    if (sub[0]) {
        tx_fit(d, UI_FONT_500, 15, x + 16, y + 10.5f, left - 16 - x - 16, label, lcol);
        if (mono_sub) tx_fit(d, UI_MONO_400, 11, x + 16, y + 31, left - 16 - x - 16, sub, hexa(OVC_MUTED, alpha));
        else tx_fit(d, UI_FONT_400, 12, x + 16, y + 31, left - 16 - x - 16, sub, hexa(OVC_MUTED, alpha));
    } else {
        tx_fit(d, UI_FONT_500, 15, x + 16, y + 19, left - 16 - x - 16, label, lcol);
    }
}

/* ---- the player chips ---------------------------------------------------------------------- */

/* Focus is a ring 2 px out from the chip, so it shows on the filled chip of the player shown too. */
static void chip_focus(dctx *d, float x, float y, float w)
{
    canvas_round_rect_stroke_outer(d->c, X(x - 2), Y(y - 2), S(w + 4), S(36), S(10), S(2), hexa(OVC_ACCENT_SOFT, 1));
}

static void draw_strip(dctx *d, float x0, float y, float w)
{
    overlay *o = d->o;
    float xs[OV_MAX_PLAYERS + 1], ws[OV_MAX_PLAYERS + 1], x = 0, total;
    char label[32];
    bool can_add = o->players < o->def->max_players;
    int n = o->players, want;
    for (int p = 0; p < n; p++) {
        snprintf(label, sizeof label, "Player %d", p + 1);
        xs[p] = x;
        ws[p] = tw(d, p == o->player ? UI_FONT_600 : UI_FONT_500, 13, label) + 38;
        x += ws[p] + 6;
    }
    if (can_add) {
        xs[n] = x - 6 + 8;
        ws[n] = tw(d, UI_FONT_500, 13, "Add player") + 40;
        x = xs[n] + ws[n];
    } else {
        x -= 6;
    }
    total = x;
    /* keep the chip in focus (or the player shown) in view */
    want = o->zone == 1 ? o->strip_focus : o->player;
    if (want > n) want = n;
    if (xs[want] + ws[want] - o->strip_scroll > w) o->strip_scroll = xs[want] + ws[want] - w;
    if (xs[want] - o->strip_scroll < 0) o->strip_scroll = xs[want] > 0 ? xs[want] - 48 : 0;
    if (o->strip_scroll > total - w) o->strip_scroll = total - w;
    if (o->strip_scroll < 0) o->strip_scroll = 0;
    {
        ui_clip saved = clip(d, x0 - 6, y - 6, w + 12, 44);   /* room for the focus ring */
        float hx0 = d->hx0, hx1 = d->hx1;
        d->hx0 = x0;
        d->hx1 = x0 + w;
        for (int p = 0; p <= n; p++) {
            float cx = x0 + xs[p] - o->strip_scroll;
            bool focus = o->zone == 1 && o->strip_focus == p && o->ring;
            if (p == n) {
                if (!can_add) break;
                canvas_round_rect_outline_dashed(d->c, X(cx), Y(y), S(ws[p]), S(32), S(8), S(2), S(4), hexa(0xFFFFFF, 0.14f));
                if (focus) chip_focus(d, cx, y, ws[p]);
                canvas_line(d->c, X(cx + 11), Y(y + 16), X(cx + 21), Y(y + 16), S(1.6f), hexa(OVC_MUTED, 1));
                canvas_line(d->c, X(cx + 16), Y(y + 11), X(cx + 16), Y(y + 21), S(1.6f), hexa(OVC_MUTED, 1));
                tx(d, UI_FONT_500, 13, cx + 28, y + 8, "Add player", hexa(focus ? OVC_TEXT : OVC_MUTED, 1));
                hit(d, HIT_ADD_PLAYER, 0, 0, cx, y, ws[p], 32);
                break;
            }
            {
                bool sel = p == o->player;
                ui_color dot = ui_hex(ov_player_colors[p], 1);
                snprintf(label, sizeof label, "Player %d", p + 1);
                /* the player shown is a filled chip, as a chosen segment is; the outline is only
                   ever focus, so moving along the strip always shows where you are */
                if (sel) {
                    rr(d, cx, y, ws[p], 32, 8, hexa(OVC_ACCENT_DEEP, 1));
                } else {
                    rr(d, cx, y, ws[p], 32, 8, hexa(0xFFFFFF, 0.05f));
                    rr_in(d, cx, y, ws[p], 32, 8, 2, hexa(0xFFFFFF, 0.08f));
                }
                if (focus) chip_focus(d, cx, y, ws[p]);
                canvas_ellipse(d->c, X(cx + 15), Y(y + 16), S(3), S(3), dot);
                /* a ring keeps the dot apart from the purple fill (Player 8's is purple too) */
                if (sel || ov_player_colors[p] == 0x000000)
                    canvas_ellipse_outline(d->c, X(cx + 15), Y(y + 16), S(3), S(3), S(1), hexa(0xFFFFFF, 0.5f));
                tx(d, sel ? UI_FONT_600 : UI_FONT_500, 13, cx + 26, y + 8, label, sel ? hexa(0xFFFFFF, 1) : hexa(OVC_MUTED, 1));
                hit(d, HIT_CHIP, p, 0, cx, y, ws[p], 32);
            }
        }
        if (o->strip_scroll > 0.5f)
            canvas_gradient_rect(d->c, X(x0 - 6), Y(y - 6), S(54), S(44), hexa(OVC_PANEL, 1), hexa(OVC_PANEL, 0), true);
        canvas_pop_clip(d->c, saved);
        d->hx0 = hx0;
        d->hx1 = hx1;
    }
}

/* ---- the list ------------------------------------------------------------------------------ */

static void draw_list(dctx *d, float footer_y)
{
    overlay *o = d->o;
    bool cp = d->compact;
    float top = cp ? 101.0f : 163.0f, rx = cp ? 8.0f : 12.0f, rw = d->pw - 2 * rx;
    float ys[OV_MAX_VISIBLE], hs[OV_MAX_VISIBLE], y = 0, content, view, maxs, *sc = &o->scroll[o->tab];
    if (ov_strip_shown(o)) {
        draw_strip(d, rx, top, rw);
        top += 44;
    }
    view = footer_y - top;
    for (int i = 0; i < o->nvis; i++) {
        ys[i] = y;
        hs[i] = item_height(d, i, rw);
        y += hs[i] + 4;
    }
    content = o->nvis ? y - 4 : 0;
    maxs = content - view + (cp ? 8.0f : 12.0f) > 0 ? content - view + (cp ? 8.0f : 12.0f) : 0;
    if (o->follow && o->focus >= 0 && o->focus < o->nvis) {
        float f0 = ys[o->focus], f1 = f0 + hs[o->focus];
        if (o->zone == 1) *sc = 0;
        else if (f0 - *sc < 0) *sc = f0;
        else if (f1 - *sc > view - (cp ? 8.0f : 12.0f)) *sc = f1 - (view - (cp ? 8.0f : 12.0f));
        {
            bool first = true;   /* nothing to focus above: show the top of the list */
            for (int i = 0; i < o->focus; i++) first = first && !ov_vis_focusable(o, i);
            if (first) *sc = 0;
        }
        o->follow = false;
    }
    if (*sc > maxs) *sc = maxs;
    if (*sc < 0) *sc = 0;
    {
        ui_clip saved = clip(d, 0, top, d->pw, view);
        hit_clip(d, 0, top, d->pw, view);
        for (int i = 0; i < o->nvis; i++) {
            float iy = top + ys[i] - *sc;
            if (iy + hs[i] < top || iy > footer_y) continue;
            draw_item(d, i, rx, iy, rw, hs[i]);
        }
        if (*sc < maxs - 0.5f) {
            float fh = cp ? 32.0f : 40.0f;
            canvas_gradient_rect(d->c, X(0), Y(footer_y - fh), S(d->pw), S(fh), hexa(OVC_PANEL, 0),
                                 hexa(OVC_PANEL, cp ? 1 : 0.94f), false);
        }
        canvas_pop_clip(d->c, saved);
        hit_clip(d, 0, 0, d->pw, d->ph);
    }
    if (maxs > 0) {
        float track = view - (cp ? 8.0f : 12.0f), th = track * view / (content + (cp ? 8.0f : 12.0f));
        float tx0 = cp ? d->pw - 6 : d->pw - 7;
        if (th < 24) th = 24;
        rr(d, tx0, top + (track - th) * (*sc / maxs), 3, th, 1.5f, hexa(0xFFFFFF, 0.12f));
    }
}

/* ---- footer -------------------------------------------------------------------------------- */

static float footer_button(dctx *d, float right, float y, const char *label, int hint, bool primary, bool enabled,
                           int kind)
{
    float alpha = enabled ? 1 : 0.4f, w = 10 + tw(d, UI_FONT_600, 13, label) + 6 + 24 + 4, x = right - w, lw;
    int ic[2];
    ui_color fg = primary ? hexa(0xFFFFFF, alpha) : hexa(OVC_TEXT, alpha);
    rr(d, x, y, w, 32, 8, primary ? hexa(OVC_ACCENT, alpha) : hexa(0xFFFFFF, 0.06f * alpha));
    lw = tx(d, UI_FONT_600, 13, x + 10, y + 8, label, fg);
    if (uip_hint_icons(d->o->family, hint, ic) > 0) icon(d, ic[0], x + 10 + lw + 6, y + 4, 24, fg, fg);
    if (enabled) hit(d, kind, 0, 0, x, y, w, 32);
    return x;
}

static void draw_footer(dctx *d, float fy)
{
    overlay *o = d->o;
    bool cp = d->compact;
    float fh = d->ph - fy, pad = cp ? 8.0f : 14.0f, by = fy + (cp ? 8.0f : 14.0f), hy = fy + (cp ? 12.0f : 18.0f), x, bx;
    static const int full_hints[][2] = {{UIP_HINT_MOVE, -1}, {UIP_HINT_CHANGE, -1}, {UIP_HINT_TAB_PREV, UIP_HINT_TAB_NEXT},
                                        {UIP_HINT_SELECT, -1}, {UIP_HINT_CLOSE, -1}};
    static const char *const full_names[] = {"Move", "Change value", "Switch tab", "Select", "Close"};
    static const char *const edit_names[] = {"", "", "", "Keep", "Cancel"};
    const char *const *names = o->editing ? edit_names : full_names;
    int first = cp || o->editing ? 3 : 0;
    {
        /* the footer's tint, rounded with the panel's bottom corners */
        ui_clip saved = clip(d, 0, fy, d->pw, fh);
        rr(d, 0, fy - 16, d->pw, fh + 16, cp ? 0.0f : 16.0f, hexa(OVC_SCRIM, 0.35f));
        canvas_pop_clip(d->c, saved);
    }
    rr(d, 0, fy, d->pw, 1, 0, hexa(0xFFFFFF, 0.08f));

    bx = footer_button(d, d->pw - pad, by, "Apply", UIP_HINT_APPLY, true, o->npending > 0, HIT_APPLY);
    if (ov_tab_resettable(o)) bx = footer_button(d, bx - 8, by, "Reset to defaults", UIP_HINT_RESET, false, true, HIT_RESET);

    x = pad;
    {
        ui_clip saved = clip(d, 0, fy, bx - 16, fh);
        for (int h = first; h < 5; h++) {
            for (int k = 0; k < 2; k++) {
                int ic[2], n;
                if (full_hints[h][k] < 0) continue;
                n = uip_hint_icons(o->family, full_hints[h][k], ic);
                for (int j = 0; j < n; j++) {
                    icon(d, ic[j], x, hy, 24, hexa(OVC_HINT, 1), hexa(OVC_ACCENT_SOFT, 1));
                    x += 24 + 2;
                }
            }
            x += 2;
            x += tx(d, UI_FONT_500, 12, x, hy + 4.5f, names[h], hexa(OVC_HINT, 1)) + 16;
        }
        canvas_pop_clip(d->c, saved);
    }
}

/* ---- the open dropdown --------------------------------------------------------------------- */

static void draw_dropdown_list(dctx *d, float list_top, float footer_y)
{
    overlay *o = d->o;
    const ov_row *r = ov_vis_row(o, o->dd_vis);
    int n = o->dd_count, shown = n < 6 ? n : 6;
    float ih = 36, lw, lh, lx, ly, first;
    const char *cur;
    if (!r) return;
    cur = ov_row_value(o, r, r->per_player ? o->player : 0, 0);
    if (d->compact) {
        /* a sheet in the middle of the window, over a scrim */
        float room = d->ph - 32 - 44;
        int fit = (int)(room / ih);
        if (fit < 1) fit = 1;
        if (shown > fit) shown = fit;
        lw = d->pw - 32 < 320 ? d->pw - 32 : 320;
        lh = 44 + (float)shown * ih + 4;
        lx = (d->pw - lw) / 2;
        ly = (d->ph - lh) / 2;
        rr(d, 0, 0, d->pw, d->ph, 0, hexa(0x05070A, 0.72f));
        hit(d, HIT_PANEL, 0, 0, 0, 0, d->pw, d->ph);
    } else {
        if (!d->dd_seen) { o->dd_open = false; return; }
        lw = 240;
        lh = (float)shown * ih + 8;
        lx = d->ddx;
        ly = d->ddy + 44;
        if (ly + lh > footer_y - 4 && d->ddy - 4 - lh >= list_top) ly = d->ddy - 4 - lh;
    }
    /* no glow anywhere in the overlay: a lighter border sets the list apart from the panel */
    rr(d, lx, ly, lw, lh, 10, hexa(OVC_DIALOG, 1));
    rr_in(d, lx, ly, lw, lh, 10, 1, hexa(0xFFFFFF, 0.16f));
    hit(d, HIT_DD_LIST, 0, 0, lx, ly, lw, lh);
    first = d->compact ? 44.0f : 4.0f;
    if (d->compact) tx_fit(d, UI_FONT_600, 15, lx + 16, ly + 14, lw - 32, r->label, hexa(OVC_TEXT, 1));
    /* the selection stays in view */
    if (o->dd_scroll < 0 || o->dd_sel < (int)o->dd_scroll) o->dd_scroll = (float)o->dd_sel;
    if (o->dd_sel >= (int)o->dd_scroll + shown) o->dd_scroll = (float)(o->dd_sel - shown + 1);
    if (o->dd_scroll > (float)(n - shown)) o->dd_scroll = (float)(n - shown);
    {
        ui_clip saved = clip(d, lx, ly + first, lw, (float)shown * ih);
        int s0 = (int)o->dd_scroll;
        for (int k = s0; k < n && k < s0 + shown; k++) {
            float iy = ly + first + (float)(k - s0) * ih;
            bool is_cur = strcmp(o->dd_items[k].value, cur) == 0;
            if (k == o->dd_sel) rr(d, lx + 4, iy, lw - 8, ih, 7, hexa(OVC_ACCENT, 0.16f));
            if (is_cur) rr(d, lx + 4 + 6, iy + 12, 3, 12, 1.5f, hexa(OVC_ACCENT_SOFT, 1));
            tx_fit(d, is_cur ? UI_FONT_600 : UI_FONT_500, 14, lx + 18, iy + 9.6f, lw - 36, o->dd_items[k].label,
                   hexa(k == o->dd_sel || is_cur ? OVC_TEXT : OVC_HINT, 1));
            hit(d, HIT_DD_ITEM, k, 0, lx + 4, iy, lw - 8, ih);
        }
        canvas_pop_clip(d->c, saved);
    }
    if (n > shown) {
        float track = (float)shown * ih - 8, th = track * (float)shown / (float)n;
        rr(d, lx + lw - 6, ly + first + 4 + (track - th) * o->dd_scroll / (float)(n - shown), 3, th, 1.5f,
           hexa(0xFFFFFF, 0.12f));
    }
}

/* ---- the confirmation ---------------------------------------------------------------------- */

static void draw_dialog(dctx *d)
{
    overlay *o = d->o;
    float dw = d->pw - 32 < 400 ? d->pw - 32 : 400, dh, dx, dy, by, cw, kw, cx, kx;
    int lines = wrap(d, false, UI_FONT_400, 13, 1.5f, 0, 0, dw - 40, o->dlg_body, ui_hex(0, 0));
    by = 47 + (float)lines * 19.5f + 16;
    dh = by + 40 + 20;
    dx = (d->pw - dw) / 2;
    dy = (d->ph - dh) / 2;
    rr(d, 0, 0, d->pw, d->ph, d->compact ? 0.0f : 16.0f, hexa(0x05070A, 0.72f));
    hit(d, HIT_PANEL, 0, 0, 0, 0, d->pw, d->ph);
    rr(d, dx, dy, dw, dh, 14, hexa(OVC_DIALOG, 1));
    rr_in(d, dx, dy, dw, dh, 14, 1, hexa(0xFFFFFF, 0.16f));
    hit(d, HIT_DIALOG, 0, 0, dx, dy, dw, dh);
    tx_fit(d, UI_FONT_600, 17, dx + 20, dy + 20, dw - 40, o->dlg_title, hexa(OVC_TEXT, 1));
    wrap(d, true, UI_FONT_400, 13, 1.5f, dx + 20, dy + 47, dw - 40, o->dlg_body, hexa(OVC_MUTED, 1));
    kw = button_w(d, o->dlg_button);
    cw = button_w(d, "Cancel");
    kx = dx + dw - 20 - kw;
    cx = kx - 8 - cw;
    button(d, cx, dy + by, 40, "Cancel", BTN_NORMAL | (ov_hovered(o, HIT_DIALOG_BUTTON, 0) ? BTN_HOVER : 0), 1);
    button(d, kx, dy + by, 40, o->dlg_button,
           (o->dlg_danger ? BTN_DIALOG_DANGER : BTN_DIALOG_PRIMARY) | (ov_hovered(o, HIT_DIALOG_BUTTON, 1) ? BTN_HOVER : 0), 1);
    /* focus is a ring 2 px out from the button, as on the player chips */
    if (o->ring)
        canvas_round_rect_stroke_outer(d->c, X((o->dlg_focus ? kx : cx) - 2), Y(dy + by - 2), S((o->dlg_focus ? kw : cw) + 4), S(44),
                                       S(10), S(2), hexa(OVC_ACCENT_SOFT, 1));
    hit(d, HIT_DIALOG_BUTTON, 0, 0, cx, dy + by, cw, 40);
    hit(d, HIT_DIALOG_BUTTON, 1, 0, kx, dy + by, kw, 40);
}

/* ---- the whole overlay --------------------------------------------------------------------- */

/* The full panel scales with the height (1080p is 1x) and keeps a 5% margin on each side; when even
   1x doesn't fit, the compact layout fills the window. */
static bool layout(int win_w, int win_h, float *scale, float *ox, float *oy)
{
    float W = (float)win_w, H = (float)win_h, s = H / 1080.0f;
    if (s < 1) s = 1;
    if (s > W * 0.9f / FULL_W) s = W * 0.9f / FULL_W;
    if (s > H * 0.9f / FULL_H) s = H * 0.9f / FULL_H;
    if (s < 1) {
        *scale = 1;
        *ox = *oy = 0;
        return true;
    }
    *scale = s;
    *ox = floorf((W - FULL_W * s) / 2);
    *oy = floorf((H - FULL_H * s) / 2);
    return false;
}

/* Outside the panel there is only a plain dim, no shadow: the GPU fills it, and the CPU draws
   nothing but the panel. */
void overlay_layer(const overlay *o, int win_w, int win_h, ov_layer *l)
{
    float s, ox, oy;
    (void)o;
    memset(l, 0, sizeof *l);
    if (layout(win_w, win_h, &s, &ox, &oy)) {
        l->w = win_w;
        l->h = win_h;
        return;
    }
    l->x = (int)ox;
    l->y = (int)oy;
    l->w = (int)ceilf(FULL_W * s);
    l->h = (int)ceilf(FULL_H * s);
    l->dim_r = (OVC_SCRIM >> 16) & 0xFF;
    l->dim_g = (OVC_SCRIM >> 8) & 0xFF;
    l->dim_b = OVC_SCRIM & 0xFF;
    l->dim_a = 158;   /* 0.62 */
}

void overlay_draw_layer(overlay *o, canvas *c, int win_w, int win_h, int x, int y)
{
    dctx dd, *d = &dd;
    float fy;
    memset(d, 0, sizeof *d);
    d->o = o;
    d->c = c;
    o->nhits = 0;
    o->win_w = win_w;
    o->win_h = win_h;
    if (!o->open) return;

    d->compact = layout(win_w, win_h, &d->s, &d->ox, &d->oy);
    d->bx = (float)x;
    d->by = (float)y;
    d->pw = d->compact ? (float)win_w : FULL_W;
    d->ph = d->compact ? (float)win_h : FULL_H;
    o->scale = d->s;
    o->compact = d->compact;
    hit_clip(d, 0, 0, d->pw, d->ph);

    if (d->compact) {
        rr(d, 0, 0, d->pw, d->ph, 0, hexa(OVC_PANEL, 1));
    } else {
        rr(d, 0, 0, d->pw, d->ph, 16, hexa(OVC_PANEL, 0.94f));
        rr_in(d, 0, 0, d->pw, d->ph, 16, 1, hexa(0xFFFFFF, 0.08f));
    }
    hit(d, HIT_PANEL, 0, 0, 0, 0, d->pw, d->ph);

    fy = d->ph - (d->compact ? 48.0f : 60.0f);
    draw_header(d);
    draw_tabs(d);
    draw_list(d, fy);
    draw_footer(d, fy);
    if (o->dd_open) draw_dropdown_list(d, d->compact ? 101.0f : 163.0f, fy);
    if (o->dlg) draw_dialog(d);
    o->dirty = false;
}

void overlay_draw(overlay *o, canvas *c)
{
    ov_layer l;
    if (o->open) {
        overlay_layer(o, c->w, c->h, &l);
        if (l.dim_a) canvas_round_rect(c, 0, 0, (float)c->w, (float)c->h, 0, ui_rgba(l.dim_r, l.dim_g, l.dim_b, l.dim_a));
    }
    overlay_draw_layer(o, c, c->w, c->h, 0, 0);
}
