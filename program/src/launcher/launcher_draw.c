/* The launcher's layout and drawing, measured from the PCUP Launcher boards (Penpot, "Launcher / ...",
   docs/LAUNCHER.md): an 850 x 594 window at 1x that stretches with the window (the shelf grows, the
   details card fills the width, the room left goes above the footer) and scales with the display's
   pixel density. Positions are the design's, in design units; d->s turns them into pixels. Colours
   and type are the overlay's (ui/overlay_internal.h). Drawing records hit rectangles for the mouse. */
#include "launcher/launcher_ui.h"

#include "ui/overlay_internal.h"
#include "ui/ui_image.h"
#include "ui/ui_prompts.h"
#include "ui/ui_text.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BG 0x0B0E14
#define PAD 14.0f            /* the window's outer gap: header, shelf, details and footer share it */
#define HEADER_H 94.0f       /* 14 + the 64 tile + 16 */
#define FOOTER_H 60.0f
#define PIC_MAX_W 180.0f     /* a picture fits in 180 x 116 */
#define PIC_MAX_H 116.0f
#define NAME_ROW 36.8f       /* 10 + Inter Tight 14 (line 1.2) + 10 */
#define BTN_H 48.0f
#define PLAY_W 220.0f
#define DD_W 280.0f
#define SHELF_FADE 56.0f   /* how far a shelf end fades where cartridges go on past it */
#define SCAN_BAR_W 360.0f  /* the scan's progress line and bar */

typedef struct {
    lnc *l;
    canvas *c;
    float s, pw, ph;
} dctx;

#define X(v) ((v) * d->s)
#define S(v) ((v) * d->s)

static ui_color hexa(uint32_t rgb, float a) { return ui_hex(rgb, a); }

static ui_type ty(const dctx *d, int font, float size)
{
    return ui_type_of(font, size * d->s, 1.2f);
}

static float tw(const dctx *d, int font, float size, const char *str)
{
    ui_type t = ty(d, font, size);
    return ui_text_width(&t, str) / d->s;
}

static float tx(dctx *d, int font, float size, float x, float top, const char *str, ui_color col)
{
    ui_type t = ty(d, font, size);
    return ui_text(d->c, &t, X(x), X(top), str, col) / d->s;
}

static float tx_fit(dctx *d, int font, float size, float x, float top, float max_w, const char *str, ui_color col)
{
    ui_type t = ty(d, font, size);
    if (max_w <= 0) return 0;
    return ui_text_fit(d->c, &t, X(x), X(top), S(max_w), str, col) / d->s;
}

static void rr(dctx *d, float x, float y, float w, float h, float r, ui_color col)
{
    canvas_round_rect(d->c, X(x), X(y), S(w), S(h), S(r), col);
}

static void rr_in(dctx *d, float x, float y, float w, float h, float r, float t, ui_color col)
{
    canvas_round_rect_outline(d->c, X(x), X(y), S(w), S(h), S(r), S(t), col);
}

static void hit(dctx *d, int kind, int a, float x, float y, float w, float h)
{
    lnc_add_hit(d->l, kind, a, X(x), X(y), S(w), S(h));
}

/* Focus: a 2 px ring 4 px out from the element, its radius 4 more (the boards' "Focus Ring"). */
static void focus_ring(dctx *d, float x, float y, float w, float h, float r)
{
    if (!d->l->ring) return;   /* only after a key or a pad */
    rr_in(d, x - 4, y - 4, w + 8, h + 8, r + 4, 2, hexa(OVC_ACCENT, 1));
}

static void chevron(dctx *d, float cx, float cy, bool up, ui_color col)
{
    float a = up ? 3.5f : 0, b = up ? 0 : 3.5f;
    canvas_line(d->c, X(cx), X(cy + a), X(cx + 3.5f), X(cy + b), S(1.6f), col);
    canvas_line(d->c, X(cx + 3.5f), X(cy + b), X(cx + 7), X(cy + a), S(1.6f), col);
}

/* ---- the background ------------------------------------------------------------------------ */

/* The board's fill and its "Accent Light": a 900-wide ellipse of the accent at 12%, blurred by 200,
   centred on the top right corner. Drawn as its radial falloff. */
static void draw_background(dctx *d)
{
    canvas *c = d->c;
    float cx = X(d->pw), cy = X(-70), r0 = S(450 - 200), r1 = S(450 + 200);
    ui_color bg = hexa(BG, 1);
    canvas_clear(c, bg);
    for (int y = 0; y < c->h; y++) {
        float dy = (float)y + 0.5f - cy;
        uint8_t *p = c->px + (size_t)y * (size_t)c->w * 4;
        if (dy > r1) break;
        for (int x = c->w - 1; x >= 0; x--) {
            float dx = (float)x + 0.5f - cx, dist = sqrtf(dx * dx + dy * dy), t;
            if (dist >= r1) break;
            t = dist <= r0 ? 1 : (r1 - dist) / (r1 - r0);
            t = t * t * (3 - 2 * t) * 0.12f;
            p[x * 4 + 0] = (uint8_t)(bg.r + (0x5B - bg.r) * t + 0.5f);
            p[x * 4 + 1] = (uint8_t)(bg.g + (0x3F - bg.g) * t + 0.5f);
            p[x * 4 + 2] = (uint8_t)(bg.b + (0xE0 - bg.b) * t + 0.5f);
        }
    }
}

/* ---- the header (the overlay's, without its game status) ------------------------------------ */

static void draw_header(dctx *d)
{
    const ov_def *def = d->l->def;
    ui_type name = ty(d, UI_MONO_500, 12);
    /* the close button only in full screen; in a window the system's own close button does it */
    bool close = d->l->fullscreen;
    float cx = close ? d->pw - 54 : d->pw - 14 + 16, cy = 14, cs = 40;
    canvas_round_rect_gradient(d->c, X(14), X(14), S(64), S(64), S(16), ui_hex(0x7B63F0, 1), ui_hex(0x3F25C4, 1), 0, 0, 1, 1);
    {
        float iw = tw(d, UI_TITLE_700, 22, def->initials);
        tx(d, UI_TITLE_700, 22, 14 + (64 - iw) / 2, 14 + (64 - 22 * 1.2f) / 2, def->initials, ui_hex(0xFFFFFF, 1));
    }
    name.spacing = 2 * d->s;
    name.upper = true;
    ui_text_fit(d->c, &name, X(96), X(19.5f), S(cx - 16 - 96), def->game, hexa(OVC_ACCENT_SOFT, 1));
    tx_fit(d, UI_TITLE_600, 28, 96, 40, cx - 16 - 96, def->title, hexa(OVC_TEXT, 1));
    /* close: the mouse's only (the keyboard and pads quit with Esc / B) */
    if (close) {
        bool hover = lnc_hovered(d->l, LNH_CLOSE, 0);
        float mx = cx + cs / 2, my = cy + cs / 2, h = 4.2f;
        ui_color xc = hexa(hover ? OVC_TEXT : OVC_MUTED, 1);
        rr(d, cx, cy, cs, cs, 10, hexa(0xFFFFFF, hover ? 0.12f : 0.06f));
        canvas_line(d->c, X(mx - h), X(my - h), X(mx + h), X(my + h), S(1.6f), xc);
        canvas_line(d->c, X(mx - h), X(my + h), X(mx + h), X(my - h), S(1.6f), xc);
        hit(d, LNH_CLOSE, 0, cx, cy, cs, cs);
    }
    rr(d, 0, HEADER_H, d->pw, 1, 0, hexa(0xFFFFFF, 0.08f));
}

/* ---- pictures ------------------------------------------------------------------------------ */

/* The picture's box: its shape fitted into 180 x 116. */
static void pic_box(const lv_entry *e, float *w, float *h)
{
    float pw = e->pic_w > 0 ? (float)e->pic_w : 1, ph = e->pic_h > 0 ? (float)e->pic_h : 1;
    float s = PIC_MAX_W / pw < PIC_MAX_H / ph ? PIC_MAX_W / pw : PIC_MAX_H / ph;
    *w = roundf(pw * s);
    *h = roundf(ph * s);
}

static const lnc_pic *picture(lnc *l, int i)
{
    lnc_pic *p = &l->pics[i];
    if (!p->tried) {
        p->tried = true;
        const launcher_provider *pv = l->prov;
        if (lnc_is_generic(l, &l->entries[i])) return p;   /* the drawn tile: the game's title and the console */
        if (pv && pv->picture && pv->picture(pv->user, &l->entries[i], &p->rgba, &p->w, &p->h)) return p;
        if (p->path[0] && !ui_image_load_bmp(p->path, &p->rgba, &p->w, &p->h)) p->rgba = NULL;
    }
    return p;
}

/* Greedy wrap at spaces into up to max lines of at most max_w (design units). With last_takes_rest,
   the last line takes what is left (cut with an ellipsis when drawn); a word wider than max_w stays
   whole on its own line. Returns the number of lines. */
static int wrap_words(const dctx *d, const ui_type *t, const char *p, float max_w, char lines[][128], int max, bool last_takes_rest)
{
    int nl = 0;
    while (*p == ' ') p++;
    while (*p && nl < max) {
        size_t fit = 0, end = 0;
        for (;;) {
            char probe[128];
            while (p[end] && p[end] != ' ') end++;
            snprintf(probe, sizeof probe, "%.*s", (int)end, p);
            if (fit > 0 && ui_text_width(t, probe) / d->s > max_w) break;
            fit = end;
            if (!p[end]) break;
            end++;
        }
        if (nl == max - 1 && last_takes_rest) fit = strlen(p);
        snprintf(lines[nl++], 128, "%.*s", (int)fit, p);
        p += fit;
        while (*p == ' ') p++;
    }
    return nl;
}

/* No picture yet (the "Fallback Tile" of the Saturn board): a quiet purple tile with the game's
   name (up to three centred lines) and the console's, on as many lines as it needs (never cut). */
static void draw_tile(dctx *d, const lv_entry *e, float x, float y, float w, float h, float r, float a)
{
    const char *console = d->l->def->lnc_console;
    ui_type nt = ty(d, UI_TITLE_600, h < 100 ? 13.0f : 15.0f), ct = ty(d, UI_MONO_500, 10);
    float lh = nt.size * 1.2f / d->s, clh = 12, max_w = w - 20, th, ly;
    char lines[3][128], clines[4][128];
    int nl, ncl = 0;
    canvas_round_rect_gradient(d->c, X(x), X(y), S(w), S(h), S(r), hexa(0x7B63F0, 0.35f * a), hexa(0x3F25C4, 0.25f * a), 0, 0,
                               1, 1);
    rr_in(d, x, y, w, h, r, 1, hexa(0xFFFFFF, 0.08f * a));
    ct.spacing = 2 * d->s;
    ct.upper = true;
    nl = wrap_words(d, &nt, e->name, max_w, lines, 3, true);
    if (console[0]) ncl = wrap_words(d, &ct, console, max_w, clines, 4, false);
    th = (float)nl * lh + (ncl ? 4 + (float)ncl * clh : 0);
    ly = y + (h - th) / 2;
    for (int i = 0; i < nl; i++, ly += lh) {
        float lw = ui_text_width(&nt, lines[i]) / d->s;
        if (lw > max_w) lw = max_w;
        ui_text_fit(d->c, &nt, X(x + (w - lw) / 2), X(ly), S(max_w), lines[i], hexa(OVC_TEXT, a));
    }
    ly += 4;
    for (int i = 0; i < ncl; i++, ly += clh) {
        float cw = ui_text_width(&ct, clines[i]) / d->s;
        ui_text(d->c, &ct, X(x + (w - cw) / 2), X(ly), clines[i], hexa(OVC_ACCENT_SOFT, a));
    }
}

static void draw_picture(dctx *d, int i, float x, float y, float w, float h, float a)
{
    const lnc_pic *p = picture(d->l, i);
    float r = d->l->entries[i].pic_w == d->l->entries[i].pic_h ? 8.0f : 6.0f;
    if (p->rgba) canvas_image(d->c, p->rgba, p->w, p->h, X(x), X(y), S(w), S(h), S(r), a);
    else draw_tile(d, &d->l->entries[i], x, y, w, h, r, a);
}

/* ---- the status pill ----------------------------------------------------------------------- */

static float pill_w(const dctx *d, const lv_entry *e, int state)
{
    return 8 + 6 + 6 + tw(d, UI_FONT_500, 12, lnc_entry_state_label(e, state)) + 10;
}

static float draw_pill(dctx *d, const lv_entry *e, int state, float x, float y, float a)
{
    uint32_t col = lnc_state_color(state);
    float w = pill_w(d, e, state), h = 20.4f;
    rr(d, x, y, w, h, h / 2, hexa(col, 0.1f * a));
    canvas_ellipse(d->c, X(x + 11), X(y + h / 2), S(3), S(3), hexa(col, a));
    tx(d, UI_FONT_500, 12, x + 20, y + 3, lnc_entry_state_label(e, state), hexa(col, a));
    return w;
}

/* ---- the shelf ----------------------------------------------------------------------------- */

typedef struct { const char *label; char value[96]; bool muted; } info_line;

static int card_lines(const lv_entry *e, info_line *out)
{
    int n = 0;
    const char *dash = "\xE2\x80\x94";   /* an add-on imported from a disc no longer there has no format */
    out[n].label = "Version";
    snprintf(out[n++].value, sizeof out[0].value, "%s", e->version[0] ? e->version : dash);
    out[n].label = "Format";
    snprintf(out[n++].value, sizeof out[0].value, "%s", e->format[0] ? e->format : dash);
    out[n].label = "Region";
    snprintf(out[n++].value, sizeof out[0].value, "%s", e->region[0] ? e->region : dash);
    if (e->untested) {
        out[n].label = NULL;
        snprintf(out[n++].value, sizeof out[0].value, "%s", "Untested");
    }
    return n;
}

static float line_w(const dctx *d, const info_line *li)
{
    char buf[128];
    if (!li->label) return tw(d, UI_FONT_500, 12, li->value);
    snprintf(buf, sizeof buf, "%s: %s", li->label, li->value);
    return tw(d, UI_FONT_500, 12, buf);
}

/* The generic cartridge's info: "Accepted regions: ..." and "Accepted formats: ...", each wrapped at
   spaces in a column GEN_INFO_W wide (the user, 2026-12-06: never cut). Each line knows its fact
   (for the gap between facts) and how many of its first bytes are the label (drawn muted). */
#define GEN_INFO_W 150.0f
#define GEN_MAX_LINES 8

typedef struct { char text[128]; int fact, label; } gen_line;

static int generic_lines(const dctx *d, const lv_entry *e, gen_line *out)
{
    static const char *const labels[2] = {"Accepted regions: ", "Accepted formats: "};
    ui_type t = ty(d, UI_FONT_500, 12);
    int n = 0;
    for (int f = 0; f < 2; f++) {
        char full[160], lines[4][128];
        int nl, pos = 0, lab = (int)strlen(labels[f]);
        snprintf(full, sizeof full, "%s%s", labels[f], f ? e->format : e->region);
        nl = wrap_words(d, &t, full, GEN_INFO_W, lines, 4, true);
        for (int i = 0; i < nl && n < GEN_MAX_LINES; i++, n++) {
            const char *at = strstr(full + pos, lines[i]);
            int start = at ? (int)(at - full) : pos, len = (int)strlen(lines[i]);
            {   /* cut to fit (a wrapped line is shorter anyway) */
                size_t k = strlen(lines[i]);
                if (k >= sizeof out[n].text) k = sizeof out[n].text - 1;
                memcpy(out[n].text, lines[i], k);
                out[n].text[k] = 0;
            }
            out[n].fact = f;
            out[n].label = lab - start < 0 ? 0 : lab - start > len ? len : lab - start;
            pos = start + len;
        }
    }
    return n;
}

/* The info column's width for an entry: its lines and its pill. */
static float info_w(const dctx *d, const lv_entry *e)
{
    info_line li[5];
    gen_line gl[GEN_MAX_LINES];
    int n;
    float w = 0;
    if (lnc_is_generic(d->l, e)) {
        n = generic_lines(d, e, gl);
        for (int i = 0; i < n; i++)
            if (tw(d, UI_FONT_500, 12, gl[i].text) > w) w = tw(d, UI_FONT_500, 12, gl[i].text);
        return w < GEN_INFO_W ? w : GEN_INFO_W;
    }
    n = card_lines(e, li);
    w = pill_w(d, e, lnc_state(d->l, e));
    for (int i = 0; i < n; i++)
        if (line_w(d, &li[i]) > w) w = line_w(d, &li[i]);
    return w;
}

/* The info column's height: its lines, then the status pill; on the generic cartridge, its wrapped
   lines with a gap between the two facts and no pill. */
static float info_h(const dctx *d, const lv_entry *e)
{
    info_line li[5];
    gen_line gl[GEN_MAX_LINES];
    int n;
    if (lnc_is_generic(d->l, e)) {
        n = generic_lines(d, e, gl);
        return (float)n * 14.4f + (n > 0 && gl[n - 1].fact > gl[0].fact ? 6 : 0);
    }
    n = card_lines(e, li);
    return (float)n * 14.4f + (float)n * 6 + 20.4f;
}

static void draw_card(dctx *d, int ci, float x, float y, float cw, float ch, float iw)
{
    lnc *l = d->l;
    int ei = l->carts[ci].shown;
    const lv_entry *e = &l->entries[ei];
    bool sel = ci == l->sel, focused = sel && l->zone == 0 && !l->dlg;
    bool hover = lnc_hovered(l, LNH_CART, ci);
    float a = sel ? 1.0f : hover ? 0.85f : 0.6f, pw, ph, top_h, iy, ix;   /* hover: brighter, never the ring */
    info_line li[5];
    int n = lnc_is_generic(l, e) ? 0 : card_lines(e, li);
    (void)iw;
    pic_box(e, &pw, &ph);
    top_h = 8 + ph + 8;
    if (top_h < info_h(d, e) + 16) top_h = info_h(d, e) + 16;   /* the info taller than a wide picture */
    /* selected: a dark purple tint, no outline (the outline is focus) */
    rr(d, x, y, cw, ch, 14, sel ? hexa(OVC_ACCENT, hover ? 0.24f : 0.16f) : hexa(0xFFFFFF, (hover ? 0.06f : 0.03f) * a));
    rr_in(d, x, y, cw, ch, 14, 1, hexa(0xFFFFFF, 0.08f * a));
    draw_picture(d, ei, x + 8, y + 8, pw, ph, a);
    ix = x + 8 + pw + 14;
    iy = y + (top_h - info_h(d, e)) / 2;
    if (lnc_is_generic(l, e)) {
        gen_line gl[GEN_MAX_LINES];
        int ng = generic_lines(d, e, gl);
        for (int i = 0; i < ng; i++) {
            char lab[128];
            float lw = 0;
            if (i > 0 && gl[i].fact != gl[i - 1].fact) iy += 6;
            if (gl[i].label > 0) {
                snprintf(lab, sizeof lab, "%.*s", gl[i].label, gl[i].text);
                lw = tx(d, UI_FONT_500, 12, ix, iy, lab, hexa(OVC_MUTED, a));
            }
            tx(d, UI_FONT_500, 12, ix + lw, iy, gl[i].text + gl[i].label, hexa(OVC_HINT, a));
            iy += 14.4f;
        }
    }
    for (int i = 0; i < n; i++, iy += 14.4f + 6) {
        float room = x + cw - 14 - ix;
        if (!li[i].label) {
            tx_fit(d, UI_FONT_500, 12, ix, iy, room, li[i].value, hexa(OVC_MUTED, a));
        } else {
            char lab[48];
            float lw;
            snprintf(lab, sizeof lab, "%s: ", li[i].label);
            lw = tx_fit(d, UI_FONT_500, 12, ix, iy, room, lab, hexa(OVC_MUTED, a));
            tx_fit(d, UI_FONT_500, 12, ix + lw, iy, room - lw, li[i].value, hexa(OVC_HINT, a));
        }
    }
    if (!lnc_is_generic(l, e)) draw_pill(d, e, lnc_state(l, e), ix, iy, a);
    rr(d, x, y + top_h, cw, 1, 0, hexa(0xFFFFFF, 0.08f * a));
    tx_fit(d, UI_FONT_600, 14, x + 12, y + top_h + 1 + 10, cw - 24, e->name, hexa(OVC_TEXT, a));
    if (focused) focus_ring(d, x, y, cw, ch, 14);
    hit(d, LNH_CART, ci, x, y, cw, ch);
}

/* A copy of the canvas's pixels in [x0, x1) x [y0, y1) (clamped to the canvas), or NULL. */
static uint8_t *strip_save(const canvas *c, int x0, int x1, int y0, int y1)
{
    uint8_t *bg;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > c->w) x1 = c->w;
    if (y1 > c->h) y1 = c->h;
    if (x1 <= x0 || y1 <= y0 || !(bg = malloc((size_t)(x1 - x0) * (size_t)(y1 - y0) * 4))) return NULL;
    for (int y = y0; y < y1; y++)
        memcpy(bg + (size_t)(y - y0) * (size_t)(x1 - x0) * 4, c->px + ((size_t)y * (size_t)c->w + (size_t)x0) * 4, (size_t)(x1 - x0) * 4);
    return bg;
}

/* Mixes the saved background back in across the strip: what was drawn stays whole at the strip's inner
   side and is gone at its outer side (the right one at x1, else x0). */
static void strip_fade(canvas *c, const uint8_t *bg, int x0, int x1, int y0, int y1, bool right)
{
    int w = x1 - x0, cx0 = x0 < 0 ? 0 : x0, cy0 = y0 < 0 ? 0 : y0;
    int cx1 = x1 > c->w ? c->w : x1, cy1 = y1 > c->h ? c->h : y1;
    if (w <= 0) return;
    for (int x = cx0; x < cx1; x++) {
        float t = right ? ((float)(x1 - x) - 0.5f) / (float)w : ((float)(x - x0) + 0.5f) / (float)w;
        int k = (int)(t * t * (3 - 2 * t) * 256 + 0.5f);   /* smoothstep: no hard line where it starts */
        for (int y = cy0; y < cy1; y++) {
            uint8_t *p = c->px + ((size_t)y * (size_t)c->w + (size_t)x) * 4;
            const uint8_t *b = bg + ((size_t)(y - cy0) * (size_t)(cx1 - cx0) + (size_t)(x - cx0)) * 4;
            for (int ch = 0; ch < 4; ch++) p[ch] = (uint8_t)(b[ch] + (((int)p[ch] - (int)b[ch]) * k / 256));
        }
    }
}

/* Returns the shelf's bottom. */
static float draw_shelf(dctx *d)
{
    lnc *l = d->l;
    float top = HEADER_H + 1, cw = 0, chmax = 0, x, total, view = d->pw - 2 * PAD, maxs;
    float iw = 0;
    if (l->ncarts == 0) {
        const char *msg = l->scanning ? "Looking for games\xE2\x80\xA6" : "No supported version.";
        float y = top + PAD + 8;
        tx(d, UI_FONT_500, 13, PAD + 8, y, msg, hexa(OVC_MUTED, 1));
        if (l->scanning && l->scan_text[0]) {   /* what the scan checks now, and how far it is (the user, 2026-12-06) */
            float bw = SCAN_BAR_W < view - 16 ? SCAN_BAR_W : view - 16;
            tx_fit(d, UI_FONT_500, 15, PAD + 8, y + 22, bw, l->scan_text, hexa(OVC_TEXT, 1));
            rr(d, PAD + 8, y + 50, bw, 4, 2, hexa(0xFFFFFF, 0.08f));
            if (l->scan_progress > 0) rr(d, PAD + 8, y + 50, bw * l->scan_progress, 4, 2, hexa(lnc_state_color(LV_RECOMPILING), 1));
            return top + PAD + 80;
        }
        return top + PAD + 40;
    }
    /* every card of the shelf is as wide as the widest needs, each as tall as its picture */
    for (int i = 0; i < l->ncarts; i++) {
        const lv_entry *e = &l->entries[l->carts[i].shown];
        float pw, ph, w;
        pic_box(e, &pw, &ph);
        w = info_w(d, e);
        if (w > iw) iw = w;
        if (8 + pw + 14 + w + 14 > cw) cw = 8 + pw + 14 + w + 14;
        if (8 + ph + 8 < info_h(d, e) + 16) ph = info_h(d, e);
        if (8 + ph + 8 + 1 + NAME_ROW > chmax) chmax = 8 + ph + 8 + 1 + NAME_ROW;
    }
    if (cw > view) cw = view;
    total = (float)l->ncarts * cw + (float)(l->ncarts - 1) * 16;
    maxs = total - view > 0 ? total - view : 0;
    if (l->follow) {   /* the selected cartridge in view, clear of a faded end */
        float sx = (float)l->sel * (cw + 16);
        float lm = l->sel > 0 ? SHELF_FADE : 0, rm = l->sel < l->ncarts - 1 ? SHELF_FADE : 0;
        if (sx - lm < l->shelf_scroll) l->shelf_scroll = sx - lm;
        if (sx + cw + rm > l->shelf_scroll + view) l->shelf_scroll = sx + cw + rm - view;
        l->follow = false;
    }
    if (l->shelf_scroll > maxs) l->shelf_scroll = maxs;
    if (l->shelf_scroll < 0) l->shelf_scroll = 0;
    {
        /* the focus ring may stand out of the shelf's padding, not out of the window */
        ui_clip saved = canvas_push_clip(d->c, X(PAD - 6), X(top), S(view + 12), S(chmax + 2 * PAD));
        /* where cartridges go on past an end, they fade out there instead of being cut (the user,
           2026-12-06): the background under each end is kept, and mixed back in after the cards */
        int fy0 = (int)X(top), fy1 = (int)(X(top) + S(chmax + 2 * PAD));
        int lx0 = (int)X(PAD - 6), lx1 = (int)(X(PAD - 6) + S(SHELF_FADE));
        int rx1 = (int)(X(PAD - 6) + S(view + 12)), rx0 = (int)(X(PAD - 6) + S(view + 12) - S(SHELF_FADE));
        uint8_t *lbg = l->shelf_scroll > 0.5f ? strip_save(d->c, lx0, lx1, fy0, fy1) : NULL;
        uint8_t *rbg = l->shelf_scroll < maxs - 0.5f ? strip_save(d->c, rx0, rx1, fy0, fy1) : NULL;
        x = PAD - l->shelf_scroll;
        for (int i = 0; i < l->ncarts; i++, x += cw + 16) {
            const lv_entry *e = &l->entries[l->carts[i].shown];
            float pw, ph, ch;
            pic_box(e, &pw, &ph);
            if (8 + ph + 8 < info_h(d, e) + 16) ph = info_h(d, e);
            ch = 8 + ph + 8 + 1 + NAME_ROW;
            if (x + cw < 0 || x > d->pw) continue;
            draw_card(d, i, x, top + PAD + (chmax - ch) / 2, cw, ch, iw);
        }
        if (lbg) strip_fade(d->c, lbg, lx0, lx1, fy0, fy1, false);
        if (rbg) strip_fade(d->c, rbg, rx0, rx1, fy0, fy1, true);
        free(lbg);
        free(rbg);
        canvas_pop_clip(d->c, saved);
    }
    return top + PAD + chmax + PAD;
}

/* ---- the details --------------------------------------------------------------------------- */

static const char *fact_label(const char *id)
{
    if (strcmp(id, "product_code") == 0) return "Product code";
    if (strcmp(id, "format") == 0) return "Format";
    if (strcmp(id, "version") == 0) return "Version";
    if (strcmp(id, "region") == 0) return "Region";
    return "Native code";
}

static const char *fact_value(const lnc *l, const lv_entry *e, const char *id)
{
    if (strcmp(id, "product_code") == 0) return e->product_code[0] ? e->product_code : "\xE2\x80\x94";
    if (strcmp(id, "format") == 0) return e->format;
    if (strcmp(id, "version") == 0) return e->version;
    if (strcmp(id, "region") == 0) return e->region;
    if (e->addon) return "None";   /* content for the games, no code of its own */
    switch (lnc_state(l, e)) {
    case LV_READY: return "Recompiled";
    case LV_RECOMPILING: return "Recompiling";
    default: return "Not yet";
    }
}

/* The status line under the facts. */
static void status_text(const lnc *l, const lv_entry *e, char *out, size_t cap)
{
    const char *what;
    char pct[160];
    if (l->note_id[0] && strcmp(l->note_id, e->id) == 0 && lnc_state(l, e) != LV_RECOMPILING) {
        snprintf(out, cap, "%s", l->note);
        return;
    }
    if (e->addon && e->about[0] && lnc_state(l, e) != LV_RECOMPILING) {
        snprintf(out, cap, "%s", e->about);
        return;
    }
    switch (lnc_state(l, e)) {
    case LV_READY: what = e->addon ? "Imported." : "Recompiled and ready to play."; break;
    case LV_NOT_RECOMPILED:
        what = e->addon ? "Found. Import it once." : "Found. Recompile it once to play (this can take a few minutes).";
        break;
    case LV_RECOMPILING:
        snprintf(pct, sizeof pct, "%s (%d%%)", l->progress_text[0] ? l->progress_text : e->addon ? "Importing" : "Recompiling",
                 (int)(l->progress * 100 + 0.5f));
        what = pct;
        break;
    case LV_CANT_RECOMPILE: what = e->problem[0] ? e->problem : "Something this version needs is missing."; break;
    default: what = e->problem[0] ? e->problem : "Put a dump of this version in the games folder."; break;
    }
    snprintf(out, cap, "%s%s", e->untested ? "This version hasn't been tested and may not work. " : "", what);
}

static const char *button_label(const lnc *l, int kind)
{
    const lv_entry *e = lnc_current(l);
    switch (kind) {
    case LNA_PLAY: return "Play";
    case LNA_RECOMPILE: return e && e->addon ? "Import" : "Recompile";
    case LNA_BUSY: return e && e->addon ? "Importing\xE2\x80\xA6" : "Recompiling\xE2\x80\xA6";
    case LNA_OPEN_GAMES: return "Open games folder";
    case LNA_EXTRA: return e && l->prov && l->prov->extra_label ? l->prov->extra_label(l->prov->user, e) : "";
    default: return "";
    }
}

static float action_w(const dctx *d, int i)
{
    const lnc *l = d->l;
    int k = l->acts[i].kind;
    if (k == LNA_VERSION || k == LNA_OPTION) {
        const ov_row *r = l->acts[i].row;
        if (k == LNA_OPTION && r->type == OVR_SEGMENTED) {
            float w = 16 + tw(d, UI_FONT_500, 13, r->label) + 12;
            for (int j = 0; j < r->nchoices; j++) w += tw(d, UI_FONT_500, 14, r->choices[j].label) + 24;
            return w + 4;
        }
        if (k == LNA_VERSION) {
            /* as wide as its longest version needs: the row keeps room for Play and the options */
            const lnc_cart *c = &l->carts[l->sel];
            float vw = 0;
            for (int j = c->first; j < c->first + c->count; j++)
                if (tw(d, UI_FONT_500, 15, l->entries[j].version) > vw) vw = tw(d, UI_FONT_500, 15, l->entries[j].version);
            vw += 14 + tw(d, UI_FONT_500, 13, "Version") + 10 + 40;
            return vw < 160 ? 160 : vw;
        }
        return DD_W;
    }
    {
        float w = tw(d, UI_FONT_600, 17, button_label(l, k)) + 48;
        return w < PLAY_W ? PLAY_W : w;
    }
}

static void draw_action(dctx *d, int i, float x, float y)
{
    lnc *l = d->l;
    int k = l->acts[i].kind;
    float w = action_w(d, i), alpha = lnc_action_enabled(l, i) ? 1.0f : 0.45f;
    bool focused = l->zone == 1 && l->act == i && !l->dlg;
    /* hover: a lighter layer over the background, under the text */
    ui_color hov = hexa(0xFFFFFF, lnc_hovered(l, LNH_ACTION, i) && lnc_action_enabled(l, i) ? 0.07f : 0);
    l->acts[i].x = x;
    l->acts[i].w = w;
    if (k == LNA_VERSION || (k == LNA_OPTION && l->acts[i].row->type == OVR_DROPDOWN)) {
        char value[96];
        const char *label = k == LNA_VERSION ? "Version" : l->acts[i].row->label;
        bool open = l->dd_open && l->dd_act == i;
        float lw;
        lnc_action_value(l, i, value, sizeof value);
        rr(d, x, y, w, BTN_H, 10, hexa(0xFFFFFF, 0.05f));
        rr(d, x, y, w, BTN_H, 10, hov);
        rr_in(d, x, y, w, BTN_H, 10, 1, open ? hexa(OVC_ACCENT, 0.9f) : hexa(0xFFFFFF, 0.08f));
        lw = tx(d, UI_FONT_500, 13, x + 14, y + 16, label, hexa(OVC_MUTED, 1));
        tx_fit(d, UI_FONT_500, 15, x + 14 + lw + 10, y + 15, w - 14 - lw - 10 - 40, value, hexa(OVC_TEXT, 1));
        chevron(d, x + w - 23.5f, y + BTN_H / 2 - 1.75f, open, hexa(OVC_MUTED, 1));
    } else if (k == LNA_OPTION) {
        /* a segmented choice: the label, then each value, the current one in the accent */
        const ov_row *r = l->acts[i].row;
        const char *v = config_get(l->cfg, r->ini, r->def);
        float sx = x + 16 + tw(d, UI_FONT_500, 13, r->label) + 12;
        rr(d, x, y, w, BTN_H, 10, hexa(0xFFFFFF, 0.05f));
        rr(d, x, y, w, BTN_H, 10, hov);
        rr_in(d, x, y, w, BTN_H, 10, 1, hexa(0xFFFFFF, 0.08f));
        tx(d, UI_FONT_500, 13, x + 16, y + (BTN_H - 15.6f) / 2, r->label, hexa(OVC_MUTED, 1));
        for (int j = 0; j < r->nchoices; j++) {
            float cw = tw(d, UI_FONT_500, 14, r->choices[j].label) + 24;
            bool on = strcmp(r->choices[j].value, v) == 0;
            if (on) rr(d, sx, y + 8, cw, BTN_H - 16, 7, hexa(OVC_ACCENT, 1));
            tx(d, UI_FONT_500, 14, sx + 12, y + (BTN_H - 16.8f) / 2, r->choices[j].label, hexa(on ? 0xFFFFFF : OVC_HINT, 1));
            sx += cw;
        }
    } else {
        const char *label = button_label(l, k);
        bool primary = k == LNA_PLAY || k == LNA_RECOMPILE || k == LNA_BUSY;
        float lw = tw(d, UI_FONT_600, 17, label);
        rr(d, x, y, w, BTN_H, 10, primary ? hexa(OVC_ACCENT, alpha) : hexa(0xFFFFFF, 0.06f));
        rr(d, x, y, w, BTN_H, 10, hov);
        tx(d, UI_FONT_600, 17, x + (w - lw) / 2, y + (BTN_H - 20.4f) / 2, label, hexa(primary ? 0xFFFFFF : OVC_TEXT, alpha));
    }
    if (focused) focus_ring(d, x, y, w, BTN_H, 10);
    hit(d, LNH_ACTION, i, x, y, w, BTN_H);
}

/* Returns where the open dropdown's box is (for its list), through ddx/ddy. */
static void draw_details(dctx *d, float top, float *ddx, float *ddy, float *ddw)
{
    lnc *l = d->l;
    const lv_entry *e = lnc_current(l);
    float x0 = PAD, w = d->pw - 2 * PAD, x = x0 + 24, y = top + 18, h, pwid, fx;
    char status[512];
    int st;
    bool busy, gen;
    if (!e) return;
    st = lnc_state(l, e);
    busy = st == LV_RECOMPILING;
    gen = lnc_is_generic(l, e);
    lnc_build_actions(l);
    /* the card's height first, with the board's text boxes (whole pixels): title 29 + 4 + region 16,
       facts 14 + 6 + 20, status 16 (+ the progress bar), actions 4 + 48, gaps 12, padding 18 */
    h = 18 + (gen ? 29 : 49) + 12 + 40 + 12 + 16 + (busy ? 10 : 0) + 12 + 4 + BTN_H + 18;
    rr(d, x0, top, w, h, 16, hexa(0xFFFFFF, 0.03f));
    rr_in(d, x0, top, w, h, 16, 1, hexa(0xFFFFFF, 0.08f));

    pwid = gen ? -16 : pill_w(d, e, st);
    tx_fit(d, UI_TITLE_600, 24, x, y, w - 48 - pwid - 16, e->name, hexa(OVC_TEXT, 1));
    if (!gen) {   /* the generic cartridge: the title alone, no region, no pill */
        tx_fit(d, UI_FONT_500, 13, x, y + 29 + 4, w - 48 - pwid - 16, e->region, hexa(OVC_MUTED, 1));
        draw_pill(d, e, st, x0 + w - 24 - pwid, y, 1);
    }
    y += (gen ? 29 : 49) + 12;   /* no region line on the generic cartridge */

    fx = x;
    for (int i = 0; i < (gen ? 2 : l->def->lnc_nfacts); i++) {
        const char *id = gen ? "" : l->def->lnc_facts[i];
        const char *label = gen ? (i ? "Accepted formats" : "Accepted regions") : fact_label(id);
        const char *value = gen ? (i ? e->format : e->region) : fact_value(l, e, id);
        ui_type lt = ty(d, UI_MONO_500, 11);
        float lw, vw;
        lt.spacing = 2 * d->s;
        lt.upper = true;
        lw = ui_text(d->c, &lt, X(fx), X(y), label, hexa(OVC_MUTED, 1)) / d->s;
        vw = tx(d, UI_FONT_500, 16, fx, y + 14 + 6, value[0] ? value : "\xE2\x80\x94", hexa(OVC_TEXT, 1));
        fx += (lw > vw ? lw : vw) + 56;
    }
    y += 40 + 12;

    status_text(l, e, status, sizeof status);
    tx_fit(d, UI_FONT_500, 13, x, y, w - 48, status, hexa(OVC_MUTED, 1));
    y += 16;
    if (busy) {
        rr(d, x, y + 6, w - 48, 4, 2, hexa(0xFFFFFF, 0.08f));
        if (l->progress > 0) rr(d, x, y + 6, (w - 48) * l->progress, 4, 2, hexa(lnc_state_color(LV_RECOMPILING), 1));
        y += 10;
    }
    y += 12 + 4;

    {
        ui_clip saved = canvas_push_clip(d->c, X(x0), X(top), S(w), S(h + 8));
        float ax = x;
        for (int i = 0; i < l->nacts; i++) {
            draw_action(d, i, ax, y);
            if (l->dd_open && l->dd_act == i) {
                *ddx = ax;
                *ddy = y;
                *ddw = l->acts[i].w;
            }
            ax += l->acts[i].w + 12;
        }
        canvas_pop_clip(d->c, saved);
    }
}

/* ---- the footer ---------------------------------------------------------------------------- */

static float hint(dctx *d, float x, float y, const int *icons, int n, const char *label)
{
    for (int j = 0; j < n; j++) {
        if (icons[j] >= 0) uip_draw(d->c, icons[j], X(x), X(y), S(24), hexa(OVC_HINT, 1), hexa(OVC_ACCENT_SOFT, 1));
        x += 24 + 2;
    }
    x += 2;
    return x + tx(d, UI_FONT_500, 12, x, y + 4.5f, label, hexa(OVC_HINT, 1)) + 16;
}

static void draw_footer(dctx *d)
{
    lnc *l = d->l;
    float fy = d->ph - FOOTER_H, x = PAD, y = fy + 18;
    int ic[2], n;
    const char *main_label = "Select";
    rr(d, 0, fy, d->pw, FOOTER_H, 0, hexa(OVC_SCRIM, 0.35f));
    rr(d, 0, fy, d->pw, 1, 0, hexa(0xFFFFFF, 0.08f));
    n = uip_hint_icons(l->family, UIP_HINT_CHANGE, ic);   /* left and right */
    x = hint(d, x, y, ic, n, "Move");
    if (l->zone == 0 && l->nacts > 0) {
        main_label = button_label(l, l->acts[0].kind);
    } else if (l->zone == 1 && l->act < l->nacts) {
        int k = l->acts[l->act].kind;
        main_label = k == LNA_VERSION || k == LNA_OPTION ? "Change" : button_label(l, k);
    }
    if (l->nacts > 0 && l->acts[l->zone == 1 ? l->act : 0].kind == LNA_BUSY) main_label = "Select";
    n = uip_hint_icons(l->family, UIP_HINT_SELECT, ic);
    x = hint(d, x, y, ic, n, main_label);
    if (l->family == UIP_FAMILY_KEYBOARD) {
        /* F11 has no prompt picture: a key cap in the prompts' colour */
        rr(d, x + 2, y + 3, 22, 18, 3, hexa(OVC_HINT, 1));
        {
            float kw = tw(d, UI_FONT_600, 8, "F11");
            tx(d, UI_FONT_600, 8, x + 13 - kw / 2, y + 12 - 4.8f, "F11", hexa(OVC_PANEL, 1));
        }
        x += 24 + 4;
        x += tx(d, UI_FONT_500, 12, x, y + 4.5f, "Fullscreen", hexa(OVC_HINT, 1)) + 18;
    }
    n = uip_hint_icons(l->family, UIP_HINT_CLOSE, ic);
    hint(d, x, y, ic, n, "Quit");
}

/* ---- the open dropdown and the confirmation ------------------------------------------------- */

static void draw_dropdown_list(dctx *d, float bx, float by, float bw)
{
    lnc *l = d->l;
    int n = l->dd_count, shown = n < 6 ? n : 6;
    float ih = 36, lh = (float)shown * ih + 8, ly = by + BTN_H + 4, cur_y;
    char cur[96];
    int k = l->acts[l->dd_act].kind;
    if (ly + lh > d->ph - FOOTER_H - 4) ly = by - 4 - lh;   /* no room under it: above */
    if (k == LNA_VERSION) snprintf(cur, sizeof cur, "%s", lnc_current(l) ? lnc_current(l)->id : "");
    else snprintf(cur, sizeof cur, "%s", config_get(l->cfg, l->acts[l->dd_act].row->ini, l->acts[l->dd_act].row->def));
    rr(d, bx, ly, bw, lh, 10, hexa(OVC_DIALOG, 1));
    rr_in(d, bx, ly, bw, lh, 10, 1, hexa(0xFFFFFF, 0.16f));
    hit(d, LNH_DD_LIST, 0, bx, ly, bw, lh);
    if (l->dd_scroll < 0 || l->dd_sel < (int)l->dd_scroll) l->dd_scroll = (float)l->dd_sel;
    if (l->dd_sel >= (int)l->dd_scroll + shown) l->dd_scroll = (float)(l->dd_sel - shown + 1);
    if (l->dd_scroll > (float)(n - shown)) l->dd_scroll = (float)(n - shown);
    cur_y = ly + 4;
    for (int j = (int)l->dd_scroll; j < n && j < (int)l->dd_scroll + shown; j++, cur_y += ih) {
        bool is_cur = strcmp(l->dd_items[j].value, cur) == 0;
        if (j == l->dd_sel) rr(d, bx + 4, cur_y, bw - 8, ih, 7, hexa(OVC_ACCENT, 0.16f));
        if (is_cur) rr(d, bx + 10, cur_y + 12, 3, 12, 1.5f, hexa(OVC_ACCENT_SOFT, 1));
        tx_fit(d, is_cur ? UI_FONT_600 : UI_FONT_500, 14, bx + 18, cur_y + 9.6f, bw - 36, l->dd_items[j].label,
               hexa(j == l->dd_sel || is_cur ? OVC_TEXT : OVC_HINT, 1));
        hit(d, LNH_DD_ITEM, j, bx + 4, cur_y, bw - 8, ih);
    }
}

static void draw_dialog(dctx *d)
{
    lnc *l = d->l;
    char title[128];
    const char *body = l->busy_id[0] ? "The launcher will close. The recompilation goes on and finishes on its own."
                                     : "The launcher will close.";
    float dw = 400, dh, dx, dy, by, cw, kw, cx, kx;
    ui_type bt = ui_type_of(UI_FONT_400, 13 * d->s, 1.5f);
    snprintf(title, sizeof title, "Quit %s?", l->def->title);
    by = 47 + 19.5f * (float)ui_text_wrap(NULL, &bt, 0, 0, S(dw - 40), body, hexa(0, 0)) + 16;
    dh = by + 40 + 20;
    dx = (d->pw - dw) / 2;
    dy = (d->ph - dh) / 2;
    rr(d, 0, 0, d->pw, d->ph, 0, hexa(0x05070A, 0.72f));
    hit(d, LNH_PANEL, 0, 0, 0, d->pw, d->ph);
    rr(d, dx, dy, dw, dh, 14, hexa(OVC_DIALOG, 1));
    rr_in(d, dx, dy, dw, dh, 14, 1, hexa(0xFFFFFF, 0.16f));
    hit(d, LNH_DIALOG, 0, dx, dy, dw, dh);
    tx_fit(d, UI_FONT_600, 17, dx + 20, dy + 20, dw - 40, title, hexa(OVC_TEXT, 1));
    ui_text_wrap(d->c, &bt, X(dx + 20), X(dy + 47), S(dw - 40), body, hexa(OVC_MUTED, 1));
    kw = tw(d, UI_FONT_600, 13, "Quit") + 28;
    cw = tw(d, UI_FONT_600, 13, "Cancel") + 28;
    kx = dx + dw - 20 - kw;
    cx = kx - 8 - cw;
    rr(d, cx, dy + by, cw, 40, 8, hexa(0xFFFFFF, lnc_hovered(l, LNH_DIALOG_BUTTON, 0) ? 0.13f : 0.06f));
    tx(d, UI_FONT_600, 13, cx + 14, dy + by + (40 - 15.6f) / 2, "Cancel", hexa(OVC_TEXT, 1));
    rr(d, kx, dy + by, kw, 40, 8, hexa(OVC_DANGER, lnc_hovered(l, LNH_DIALOG_BUTTON, 1) ? 0.26f : 0.14f));
    tx(d, UI_FONT_600, 13, kx + 14, dy + by + (40 - 15.6f) / 2, "Quit", hexa(OVC_DANGER_TEXT, 1));
    /* as the overlay's confirmations: a ring 2 px out from the focused button */
    if (l->ring)
        canvas_round_rect_stroke_outer(d->c, X((l->dlg_focus ? kx : cx) - 2), X(dy + by - 2), S((l->dlg_focus ? kw : cw) + 4),
                                       S(44), S(10), S(2), hexa(OVC_ACCENT_SOFT, 1));
    hit(d, LNH_DIALOG_BUTTON, 0, cx, dy + by, cw, 40);
    hit(d, LNH_DIALOG_BUTTON, 1, kx, dy + by, kw, 40);
}

/* ---- the whole launcher -------------------------------------------------------------------- */

void lnc_draw(lnc *l, canvas *c, float scale)
{
    dctx dd, *d = &dd;
    float shelf_bottom, ddx = 0, ddy = 0, ddw = 0;
    memset(d, 0, sizeof *d);
    d->l = l;
    d->c = c;
    d->s = scale > 0 ? scale : 1;
    d->pw = (float)c->w / d->s;
    d->ph = (float)c->h / d->s;
    l->scale = d->s;
    l->pw = d->pw;
    l->ph = d->ph;
    l->nhits = 0;
    draw_background(d);
    hit(d, LNH_PANEL, 0, 0, 0, d->pw, d->ph);
    draw_header(d);
    shelf_bottom = draw_shelf(d);
    draw_details(d, shelf_bottom, &ddx, &ddy, &ddw);
    draw_footer(d);
    if (l->dd_open && ddw > 0) draw_dropdown_list(d, ddx, ddy, ddw);
    else l->dd_open = false;
    if (l->dlg) draw_dialog(d);
    l->dirty = false;
}
